// SPDX-FileCopyrightText: 2026 erastmorgan
// SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL

#pragma once

#include <chrono>

#include <QPoint>
#include <QPointF>
#include <QtGlobal>

namespace KRdp::Detail
{

// Converts a wheel angle delta (120 units per wheel notch, as produced by
// InputHandler from RDP wheel PDUs) into the motion units of the portal's
// continuous NotifyPointerAxis call.
//
// NotifyPointerAxisDiscrete is the "proper" call for wheel notches, but with
// the KDE portal it scrolls far too little per notch, so the continuous call
// is used instead. NotifyPointerAxis follows the touchpad sign convention,
// which is the opposite of wheel steps, hence the negative factor: one notch
// "up" (+120) becomes -15 motion units.
inline constexpr double wheelStepsToMotionUnits = -15.0 / 120.0;

inline QPointF wheelAngleDeltaToAxisMotion(const QPoint &angleDelta)
{
    return QPointF(angleDelta.x() * wheelStepsToMotionUnits, angleDelta.y() * wheelStepsToMotionUnits);
}

// Duplicate-keypress suppression: under a bad/lossy connection some RDP
// clients (or the portal/compositor input path itself) can end up resending
// the exact same key event, which shows up to the user as a single keystroke
// typing the same character several times in a row. A legitimate key repeat
// is not affected by a window this short - even fast autorepeat/typing
// produces successive events tens of milliseconds apart at minimum.
class KeyEventDeduplicator
{
public:
    using Clock = std::chrono::steady_clock;
    static constexpr auto window = std::chrono::milliseconds(20);

    // Returns true when the event should be forwarded, false when it is an
    // exact repeat of the previous event arriving within the window.
    bool accept(bool isScanCode, quint32 code, int state, Clock::time_point now)
    {
        if (m_hasLast && isScanCode == m_lastIsScanCode && code == m_lastCode && state == m_lastState && (now - m_lastTime) < window) {
            return false;
        }

        m_hasLast = true;
        m_lastIsScanCode = isScanCode;
        m_lastCode = code;
        m_lastState = state;
        m_lastTime = now;
        return true;
    }

private:
    bool m_hasLast = false;
    bool m_lastIsScanCode = false;
    quint32 m_lastCode = 0;
    int m_lastState = -1;
    Clock::time_point m_lastTime{};
};

// Caps Lock from Windows App on macOS.
//
// Windows App sends Caps Lock presses of its own: when its window gains focus
// and whenever the Mac's Caps Lock flag changes, which it also does by itself,
// it "presses" Caps Lock in the session to match its guess. These presses are
// indistinguishable from the user's, so Caps Lock kept switching by itself in
// the session. Its SynchronizeEvent lock states are wrong as well.
//
// So the client's Caps Lock key and lock states are ignored, and the session's
// Caps Lock is toggled with F13 instead: on the Mac, Karabiner maps Caps Lock
// to F13 while Windows App is frontmost. F13 is otherwise unused.
inline constexpr quint16 capsLockScanCode = 0x3A;
inline constexpr quint16 f13ScanCode = 0x64;

// Maps an RDP scancode from the client to the one forwarded to the
// compositor. Returns 0 for a key event that must be dropped.
inline quint16 clientScanCode(quint16 code, bool extended)
{
    if (extended) {
        return code;
    }
    if (code == capsLockScanCode) {
        return 0;
    }
    if (code == f13ScanCode) {
        return capsLockScanCode;
    }
    return code;
}
}
