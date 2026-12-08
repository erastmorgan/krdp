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

// Caps Lock synchronization for RDP SynchronizeEvent PDUs.
//
// The client sends its lock-key state on connect, whenever its window regains
// focus, and at other points of its choosing. Ignoring these PDUs (as upstream
// krdp does) lets the server's Caps Lock drift away from the client's: a Caps
// Lock pressed while the client window was not focused, or a lock state
// changed by a remapper on the client (Karabiner on macOS), never reaches the
// server, and from then on the server types in the wrong case.
//
// Only Caps Lock is synchronized. macOS clients have no Num Lock and always
// report it off, which would keep switching the server's Num Lock off.
//
// The decision has to tolerate the compositor's lock state lagging behind the
// key events krdp has just forwarded: a client may send a Caps Lock key press
// immediately followed by a SynchronizeEvent carrying the new state, before the
// compositor has applied the press. Toggling then would undo the user's own
// keypress, so no sync toggles within settleWindow of a forwarded Caps Lock
// press.
class CapsLockSync
{
public:
    using Clock = std::chrono::steady_clock;
    static constexpr auto settleWindow = std::chrono::milliseconds(500);

    // Called for every Caps Lock key event forwarded to the compositor,
    // including the ones synthesized for a sync. Autorepeat presses of a held
    // key do not toggle Caps Lock and are ignored.
    void noteCapsLockKey(bool pressed, Clock::time_point now)
    {
        if (pressed && !m_keyDown) {
            m_trackedLocked = !m_trackedLocked;
            m_lastPress = now;
            m_hasPress = true;
        }
        m_keyDown = pressed;
    }

    // The server's real lock state, when the compositor reports it.
    void setServerLocked(bool locked)
    {
        m_trackedLocked = locked;
    }

    // Best known server lock state: the compositor's when it was last
    // reported, otherwise counted from the forwarded key presses (assuming the
    // session started unlocked).
    bool serverLocked() const
    {
        return m_trackedLocked;
    }

    // Returns true when a Caps Lock press/release must be sent to make the
    // server match clientLocked.
    bool shouldToggle(bool clientLocked, Clock::time_point now) const
    {
        if (m_keyDown) {
            return false;
        }
        if (m_hasPress && (now - m_lastPress) < settleWindow) {
            return false;
        }
        // One-way: a sync only ever turns the server's Caps Lock off. Windows
        // App 11.4 on macOS repeatedly reports Caps Lock on while the Mac's is
        // off, and trusting that switched Caps Lock on in the session over and
        // over. A Caps Lock wanted on is still turned on by the key itself.
        return !clientLocked && m_trackedLocked;
    }

private:
    bool m_trackedLocked = false;
    bool m_keyDown = false;
    bool m_hasPress = false;
    Clock::time_point m_lastPress{};
};
}
