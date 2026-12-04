// SPDX-FileCopyrightText: 2026 erastmorgan
// SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL

#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusContext>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QSemaphore>
#include <QTest>
#include <QThread>

#include "PortalRequest_p.h"

using namespace KRdp;
using namespace Qt::StringLiterals;

namespace
{
const QString fakeInterface = u"org.kde.krdp.test.FakePortal"_s;
const QString portalPath = u"/org/freedesktop/portal/desktop"_s;

enum class Mode {
    // Response signal is sent *before* the method reply: the race that left
    // krdp with a black screen.
    ResponseBeforeReply,
    // Normal order: reply first, Response a bit later.
    ResponseAfterReply,
    // Very old portals: the request path ignores handle_token.
    LegacyRandomPath,
    // The method call itself fails.
    Error,
};

// Lives in its own thread with its own bus connection, so the client's
// blocking waitForFinished() cannot deadlock it and messages really travel
// through the bus in the order they are sent.
class FakePortal : public QObject, protected QDBusContext
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.krdp.test.FakePortal")
public:
    explicit FakePortal(QDBusConnection bus)
        : m_bus(bus)
    {
    }

    Mode mode = Mode::ResponseBeforeReply;

public Q_SLOTS:
    QDBusObjectPath Request(const QVariantMap &options)
    {
        QString sender = message().service().mid(1);
        sender.replace(u'.', u'_');
        const QString token = options.value(u"handle_token"_s).toString();
        QString path = u"/org/freedesktop/portal/desktop/request/"_s + sender + u'/' + token;

        switch (mode) {
        case Mode::ResponseBeforeReply:
            sendResponse(path);
            return QDBusObjectPath(path);
        case Mode::ResponseAfterReply:
            setDelayedReply(true);
            m_bus.send(message().createReply(QVariant::fromValue(QDBusObjectPath(path))));
            sendResponse(path);
            return {};
        case Mode::LegacyRandomPath:
            path = u"/org/freedesktop/portal/desktop/request/legacy/r"_s + QString::number(++m_counter);
            setDelayedReply(true);
            m_bus.send(message().createReply(QVariant::fromValue(QDBusObjectPath(path))));
            // Give the client time to re-subscribe, like a real slow dialog.
            QThread::msleep(200);
            sendResponse(path);
            return {};
        case Mode::Error:
            sendErrorReply(QDBusError::AccessDenied, u"denied"_s);
            return {};
        }
        return {};
    }

private:
    void sendResponse(const QString &path)
    {
        auto signal = QDBusMessage::createSignal(path, u"org.freedesktop.portal.Request"_s, u"Response"_s);
        signal << 0u << QVariantMap{{u"answer"_s, 42}};
        m_bus.send(signal);
    }

    QDBusConnection m_bus;
    int m_counter = 0;
};

class PortalThread : public QThread
{
public:
    QString service;
    FakePortal *portal = nullptr;
    QSemaphore ready;

protected:
    void run() override
    {
        auto bus = QDBusConnection::connectToBus(QDBusConnection::SessionBus, u"krdp-fake-portal"_s);
        FakePortal fake(bus);
        bus.registerObject(portalPath, &fake, QDBusConnection::ExportAllSlots);
        portal = &fake;
        service = bus.baseService();
        ready.release();
        exec();
        bus.unregisterObject(portalPath);
        QDBusConnection::disconnectFromBus(u"krdp-fake-portal"_s);
    }
};
}

class PortalRequestTest : public QObject
{
    Q_OBJECT

private:
    PortalThread m_thread;

    struct Outcome {
        bool called = false;
        uint code = 999;
        QVariantMap result;
    };

    void request(Mode mode, Outcome &outcome, const QString &token = u"krdptest"_s)
    {
        m_thread.portal->mode = mode;
        auto bus = QDBusConnection::sessionBus();
        const QString service = m_thread.service;
        new PortalRequest(
            bus,
            token,
            [bus, service, token] {
                auto call = QDBusMessage::createMethodCall(service, portalPath, fakeInterface, u"Request"_s);
                call << QVariantMap{{u"handle_token"_s, token}};
                return bus.asyncCall(call);
            },
            this,
            [&outcome](uint code, const QVariantMap &result) {
                outcome.called = true;
                outcome.code = code;
                outcome.result = result;
            });
    }

private Q_SLOTS:
    void initTestCase()
    {
        if (!QDBusConnection::sessionBus().isConnected()) {
            QSKIP("no D-Bus session bus (run under dbus-run-session)");
        }
        m_thread.start();
        m_thread.ready.acquire();
    }

    void cleanupTestCase()
    {
        m_thread.quit();
        m_thread.wait();
    }

    void requestPath()
    {
        auto bus = QDBusConnection::sessionBus();
        QString expected = bus.baseService().mid(1);
        expected.replace(u'.', u'_');
        QCOMPARE(portalRequestPath(bus, u"tok1"_s), u"/org/freedesktop/portal/desktop/request/"_s + expected + u"/tok1"_s);
        QVERIFY(!portalRequestPath(bus, u"tok1"_s).contains(u':'));
    }

    // Regression for the black screen: Response arrives before the reply.
    // Subscribing only after the reply loses the signal and the callback is
    // never called.
    void responseBeforeReply()
    {
        for (int i = 0; i < 20; ++i) {
            Outcome outcome;
            request(Mode::ResponseBeforeReply, outcome, u"krdprace%1"_s.arg(i));
            QTRY_VERIFY_WITH_TIMEOUT(outcome.called, 3000);
            QCOMPARE(outcome.code, 0u);
            QCOMPARE(outcome.result.value(u"answer"_s).toInt(), 42);
        }
    }

    void responseAfterReply()
    {
        Outcome outcome;
        request(Mode::ResponseAfterReply, outcome, u"krdpafter"_s);
        QTRY_VERIFY_WITH_TIMEOUT(outcome.called, 3000);
        QCOMPARE(outcome.code, 0u);
    }

    void legacyReturnedPath()
    {
        Outcome outcome;
        request(Mode::LegacyRandomPath, outcome, u"krdplegacy"_s);
        QTRY_VERIFY_WITH_TIMEOUT(outcome.called, 3000);
        QCOMPARE(outcome.code, 0u);
    }

    void errorReply()
    {
        Outcome outcome;
        request(Mode::Error, outcome, u"krdperror"_s);
        QTRY_VERIFY_WITH_TIMEOUT(outcome.called, 3000);
        QCOMPARE(outcome.code, uint(-1));
        QVERIFY(outcome.result.value(u"errorMessage"_s).toString().contains(u"denied"_s));
    }

    // The callback must run exactly once even if Response is emitted twice.
    void callbackOnce()
    {
        int calls = 0;
        m_thread.portal->mode = Mode::ResponseBeforeReply;
        auto bus = QDBusConnection::sessionBus();
        const QString service = m_thread.service;
        new PortalRequest(
            bus,
            u"krdponce"_s,
            [bus, service] {
                auto call = QDBusMessage::createMethodCall(service, portalPath, fakeInterface, u"Request"_s);
                call << QVariantMap{{u"handle_token"_s, u"krdponce"_s}};
                return bus.asyncCall(call);
            },
            this,
            [&calls](uint, const QVariantMap &) {
                ++calls;
            });
        QTRY_COMPARE_WITH_TIMEOUT(calls, 1, 3000);
        auto signal = QDBusMessage::createSignal(portalRequestPath(bus, u"krdponce"_s), u"org.freedesktop.portal.Request"_s, u"Response"_s);
        signal << 0u << QVariantMap{};
        QDBusConnection::connectToBus(QDBusConnection::SessionBus, u"krdp-fake-portal-2"_s).send(signal);
        QTest::qWait(200);
        QCOMPARE(calls, 1);
        QDBusConnection::disconnectFromBus(u"krdp-fake-portal-2"_s);
    }
};

QTEST_GUILESS_MAIN(PortalRequestTest)

#include "portalrequesttest.moc"
