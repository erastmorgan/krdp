// SPDX-FileCopyrightText: 2026 erastmorgan
// SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL

#include <QTest>

#include "InputFilters_p.h"

using namespace KRdp::Detail;
using namespace std::chrono_literals;

class InputFiltersTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    // Regression: the mouse wheel must scroll a meaningful distance per notch.
    // With NotifyPointerAxisDiscrete or a too small factor, scrolling becomes
    // painfully slow (this happened on 2026-12-01 when the unpatched library
    // was loaded).
    void wheelOneNotchMagnitude()
    {
        const auto motion = wheelAngleDeltaToAxisMotion(QPoint(0, 120));
        QCOMPARE(qAbs(motion.y()), 15.0);
        QCOMPARE(motion.x(), 0.0);
    }

    // Wheel "up" (+120) must map to negative motion: NotifyPointerAxis uses the
    // touchpad sign convention. A sign flip would invert scrolling direction.
    void wheelDirection_data()
    {
        QTest::addColumn<QPoint>("angleDelta");
        QTest::addColumn<QPointF>("expected");
        QTest::newRow("up") << QPoint(0, 120) << QPointF(0, -15);
        QTest::newRow("down") << QPoint(0, -120) << QPointF(0, 15);
        QTest::newRow("right") << QPoint(120, 0) << QPointF(-15, 0);
        QTest::newRow("left") << QPoint(-120, 0) << QPointF(15, 0);
        QTest::newRow("three notches") << QPoint(0, 360) << QPointF(0, -45);
        QTest::newRow("hi-res eighth notch") << QPoint(0, 15) << QPointF(0, -1.875);
        QTest::newRow("diagonal") << QPoint(120, -240) << QPointF(-15, 30);
    }
    void wheelDirection()
    {
        QFETCH(QPoint, angleDelta);
        QFETCH(QPointF, expected);
        QCOMPARE(wheelAngleDeltaToAxisMotion(angleDelta), expected);
    }

    void wheelIsLinear()
    {
        const auto one = wheelAngleDeltaToAxisMotion(QPoint(0, 120));
        const auto five = wheelAngleDeltaToAxisMotion(QPoint(0, 600));
        QCOMPARE(five.y(), one.y() * 5);
    }

    void keyFirstEventAccepted()
    {
        KeyEventDeduplicator dedup;
        QVERIFY(dedup.accept(true, 30, 1, KeyEventDeduplicator::Clock::time_point{}));
    }

    void keyExactRepeatInsideWindowDropped()
    {
        KeyEventDeduplicator dedup;
        const auto t = KeyEventDeduplicator::Clock::now();
        QVERIFY(dedup.accept(true, 30, 1, t));
        QVERIFY(!dedup.accept(true, 30, 1, t + 5ms));
        QVERIFY(!dedup.accept(true, 30, 1, t + 19ms));
    }

    // A real fast key repeat must still get through.
    void keyRepeatAfterWindowAccepted()
    {
        KeyEventDeduplicator dedup;
        const auto t = KeyEventDeduplicator::Clock::now();
        QVERIFY(dedup.accept(true, 30, 1, t));
        QVERIFY(dedup.accept(true, 30, 1, t + 20ms));
        QVERIFY(dedup.accept(true, 30, 1, t + 50ms));
    }

    // Press followed by release must never be swallowed, however fast:
    // otherwise keys get stuck.
    void keyPressThenReleaseAccepted()
    {
        KeyEventDeduplicator dedup;
        const auto t = KeyEventDeduplicator::Clock::now();
        QVERIFY(dedup.accept(true, 30, 1, t));
        QVERIFY(dedup.accept(true, 30, 0, t + 1ms));
        QVERIFY(dedup.accept(true, 30, 1, t + 2ms));
    }

    void keyDifferentCodesAccepted()
    {
        KeyEventDeduplicator dedup;
        const auto t = KeyEventDeduplicator::Clock::now();
        QVERIFY(dedup.accept(true, 30, 1, t));
        QVERIFY(dedup.accept(true, 31, 1, t + 1ms));
        QVERIFY(dedup.accept(true, 30, 1, t + 2ms));
    }

    // The same number as a scancode and as a keysym are different keys.
    void keyScanCodeVsKeysymAccepted()
    {
        KeyEventDeduplicator dedup;
        const auto t = KeyEventDeduplicator::Clock::now();
        QVERIFY(dedup.accept(true, 65, 1, t));
        QVERIFY(dedup.accept(false, 65, 1, t + 1ms));
    }

    // Initial state must not match a real "keycode 0, release" event.
    void keyZeroCodeReleaseAcceptedFirst()
    {
        KeyEventDeduplicator dedup;
        QVERIFY(dedup.accept(false, 0, 0, KeyEventDeduplicator::Clock::time_point{}));
    }

    // Regression: Caps Lock switched by itself in sessions from Windows App on
    // macOS, which sends Caps Lock presses of its own. The client's Caps Lock
    // key is dropped; F13 (Caps Lock on the Mac, via Karabiner) toggles it.
    void clientCapsLockDropped()
    {
        QCOMPARE(clientScanCode(capsLockScanCode, false), quint16(0));
    }

    void clientF13IsCapsLock()
    {
        QCOMPARE(clientScanCode(f13ScanCode, false), capsLockScanCode);
    }

    // Extended keys sharing these scancodes, and all other keys, pass through.
    void clientOtherKeysUnchanged_data()
    {
        QTest::addColumn<quint16>("code");
        QTest::addColumn<bool>("extended");
        QTest::newRow("A") << quint16(0x1E) << false;
        QTest::newRow("left shift") << quint16(0x2A) << false;
        QTest::newRow("F12") << quint16(0x58) << false;
        QTest::newRow("extended 0x3A") << capsLockScanCode << true;
        QTest::newRow("extended 0x64") << f13ScanCode << true;
    }
    void clientOtherKeysUnchanged()
    {
        QFETCH(quint16, code);
        QFETCH(bool, extended);
        QCOMPARE(clientScanCode(code, extended), code);
    }
};

QTEST_GUILESS_MAIN(InputFiltersTest)

#include "inputfilterstest.moc"
