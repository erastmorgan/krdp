// SPDX-FileCopyrightText: 2023 Arjen Hiemstra <ahiemstra@heimr.nl>
// SPDX-FileCopyrightText: 2026 erastmorgan
//
// SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL

#include "PortalRequest_p.h"

#include <QDBusObjectPath>
#include <QDBusPendingReply>

using namespace Qt::StringLiterals;

namespace KRdp
{

static const QString requestInterface = u"org.freedesktop.portal.Request"_s;
static const QString responseSignal = u"Response"_s;

QString portalRequestPath(const QDBusConnection &bus, const QString &handleToken)
{
    QString sender = bus.baseService();
    if (sender.startsWith(u':')) {
        sender.remove(0, 1);
    }
    sender.replace(u'.', u'_');
    return u"/org/freedesktop/portal/desktop/request/"_s + sender + u'/' + handleToken;
}

PortalRequest::~PortalRequest()
{
    unsubscribe();
}

void PortalRequest::start(const QString &handleToken, const CallFunction &call)
{
    // Subscribe first: the portal may emit Response before the call returns.
    subscribe(portalRequestPath(m_bus, handleToken));

    QDBusPendingReply<QDBusObjectPath> reply = call();
    // Blocking here keeps the old behaviour for callers (requests are made one
    // after another from response handlers) and lets us fix up the path.
    reply.waitForFinished();

    if (reply.isError()) {
        unsubscribe();
        if (!m_finished) {
            m_finished = true;
            if (m_context) {
                m_callback(-1, {{u"errorMessage"_s, reply.error().message()}});
            }
        }
        deleteLater();
        return;
    }

    const QString returnedPath = reply.value().path();
    if (returnedPath != m_path && !m_finished) {
        unsubscribe();
        subscribe(returnedPath);
    }
}

bool PortalRequest::subscribe(const QString &path)
{
    m_path = path;
    return m_bus.connect(QString{}, path, requestInterface, responseSignal, this, SLOT(onFinished(uint, QVariantMap)));
}

void PortalRequest::unsubscribe()
{
    if (!m_path.isEmpty()) {
        m_bus.disconnect(QString{}, m_path, requestInterface, responseSignal, this, SLOT(onFinished(uint, QVariantMap)));
    }
}

void PortalRequest::onFinished(uint code, const QVariantMap &result)
{
    if (m_finished) {
        return;
    }
    m_finished = true;
    unsubscribe();
    if (m_context) {
        m_callback(code, result);
    }
    deleteLater();
}

}

#include "moc_PortalRequest_p.cpp"
