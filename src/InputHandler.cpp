// SPDX-FileCopyrightText: 2023 Arjen Hiemstra <ahiemstra@heimr.nl>
//
// SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL

#include "InputHandler.h"

#include <mutex>

#include <optional>

#include <QDir>
#include <QFile>
#include <QKeyEvent>
#include <QTimer>

#include <freerdp/peer.h>

#include <xkbcommon/xkbcommon.h>

#include "InputFilters_p.h"
#include "PeerContext_p.h"
#include "RdpConnection.h"

#include "krdp_logging.h"

namespace KRdp
{

BOOL inputSynchronizeEvent(rdpInput *input, uint32_t flags)
{
    auto context = reinterpret_cast<PeerContext *>(input->context);

    if (context->inputHandler->synchronizeEvent(flags)) {
        return TRUE;
    }

    return FALSE;
}

BOOL inputMouseEvent(rdpInput *input, uint16_t flags, uint16_t x, uint16_t y)
{
    auto context = reinterpret_cast<PeerContext *>(input->context);

    if (context->inputHandler->mouseEvent(x, y, flags)) {
        return TRUE;
    }

    return FALSE;
}

BOOL inputExtendedMouseEvent(rdpInput *input, uint16_t flags, uint16_t x, uint16_t y)
{
    auto context = reinterpret_cast<PeerContext *>(input->context);

    if (context->inputHandler->extendedMouseEvent(x, y, flags)) {
        return TRUE;
    }

    return FALSE;
}

BOOL inputKeyboardEvent(rdpInput *input, uint16_t flags, uint8_t code)
{
    auto context = reinterpret_cast<PeerContext *>(input->context);

    if (context->inputHandler->keyboardEvent(code, flags)) {
        return TRUE;
    }

    return FALSE;
}

BOOL inputUnicodeKeyboardEvent(rdpInput *input, uint16_t flags, uint16_t code)
{
    auto context = reinterpret_cast<PeerContext *>(input->context);

    if (context->inputHandler->unicodeKeyboardEvent(code, flags)) {
        return TRUE;
    }

    return FALSE;
}

class KRDP_NO_EXPORT InputHandler::Private
{
public:
    RdpConnection *session;
    rdpInput *input;

    // Touched from the FreeRDP peer thread (key events) and from the
    // InputHandler's own thread (sync decisions).
    std::mutex capsLockMutex;
    Detail::CapsLockSync capsLockSync;

    // Lock-key state last sent to the client with SetKeyboardIndicators;
    // empty until sent for the current activation.
    QTimer *indicatorTimer = nullptr;
    std::optional<uint16_t> sentIndicators;
};

namespace
{
// RDP scancode of Caps Lock (not extended).
constexpr uint16_t CapsLockScanCode = 0x3A;

// The compositor's Caps Lock state, as shown on the keyboard LEDs: KWin keeps
// the Caps Lock LED of every keyboard in step with its lock state. Returns
// nullopt when the machine has no keyboard with a readable Caps Lock LED.
//
// KModifierKeyInfo is not used: inside krdpserver it always reported Caps
// Lock off, so every sync from a client with Caps Lock on toggled the server
// again and Caps Lock kept flipping.
std::optional<bool> lockLedState(const QString &led)
{
    QDir leds(QStringLiteral("/sys/class/leds"));
    const auto names = leds.entryList({QStringLiteral("*::") + led}, QDir::AllEntries | QDir::System | QDir::NoDotAndDotDot);
    std::optional<bool> locked;
    for (const auto &name : names) {
        QFile brightness(leds.filePath(name + QStringLiteral("/brightness")));
        if (!brightness.open(QIODevice::ReadOnly)) {
            continue;
        }
        const bool on = brightness.readAll().trimmed().toInt() > 0;
        locked = locked.value_or(false) || on;
    }
    return locked;
}

std::optional<bool> capsLockLedState()
{
    return lockLedState(QStringLiteral("capslock"));
}

// How often the server's lock-key LEDs are checked for changes to report to
// the client. sysfs LED files cannot be watched with inotify.
constexpr auto IndicatorPollInterval = std::chrono::milliseconds(200);
}

InputHandler::InputHandler(KRdp::RdpConnection *session)
    : QObject(nullptr)
    , d(std::make_unique<Private>())
{
    d->session = session;

    // Report the server's lock keys to the client (SetKeyboardIndicators).
    // Without this, Windows App on macOS keeps its own guess of the session's
    // Caps Lock, forces the Mac's Caps Lock to that guess while its window is
    // focused and reports it back in SynchronizeEvent: Caps Lock then kept
    // switching on by itself on both machines.
    d->indicatorTimer = new QTimer(this);
    d->indicatorTimer->setInterval(IndicatorPollInterval);
    connect(d->indicatorTimer, &QTimer::timeout, this, &InputHandler::updateKeyboardIndicators);
    d->indicatorTimer->start();
}

void InputHandler::updateKeyboardIndicators()
{
    auto peer = d->session->rdpPeer();
    if (!peer || !peer->context || !peer->activated) {
        // Resend after every (re)activation.
        d->sentIndicators.reset();
        return;
    }

    const auto caps = lockLedState(QStringLiteral("capslock"));
    if (!caps.has_value()) {
        return;
    }
    const auto num = lockLedState(QStringLiteral("numlock"));
    const auto scroll = lockLedState(QStringLiteral("scrolllock"));

    uint16_t flags = 0;
    if (*caps) {
        flags |= KBD_SYNC_CAPS_LOCK;
    }
    if (num.value_or(false)) {
        flags |= KBD_SYNC_NUM_LOCK;
    }
    if (scroll.value_or(false)) {
        flags |= KBD_SYNC_SCROLL_LOCK;
    }

    if (d->sentIndicators == flags) {
        return;
    }

    auto update = peer->context->update;
    if (!update || !update->SetKeyboardIndicators) {
        return;
    }
    qCInfo(KRDP) << "Keyboard indicators to client: caps" << *caps << "num" << num.value_or(false) << "scroll" << scroll.value_or(false);
    if (update->SetKeyboardIndicators(peer->context, flags)) {
        d->sentIndicators = flags;
    }
}

InputHandler::~InputHandler() noexcept
{
}

void InputHandler::initialize(rdpInput *input)
{
    d->input = input;
    input->SynchronizeEvent = inputSynchronizeEvent;
    input->MouseEvent = inputMouseEvent;
    input->ExtendedMouseEvent = inputExtendedMouseEvent;
    input->KeyboardEvent = inputKeyboardEvent;
    input->UnicodeKeyboardEvent = inputUnicodeKeyboardEvent;
}

bool InputHandler::synchronizeEvent(uint32_t flags)
{
    // Called from the FreeRDP peer thread. The decision runs in this object's
    // thread (the main thread), after the key events queued before it, and is
    // dropped if the connection goes away first.
    const bool clientLocked = flags & KBD_SYNC_CAPS_LOCK;
    QMetaObject::invokeMethod(
        this,
        [this, clientLocked]() {
            applyCapsLockSync(clientLocked);
        },
        Qt::QueuedConnection);
    return true;
}

void InputHandler::applyCapsLockSync(bool clientLocked)
{
    const auto led = capsLockLedState();
    const bool serverKnown = led.has_value();

    bool toggle = false;
    bool serverLocked = false;
    {
        std::lock_guard lock(d->capsLockMutex);
        if (serverKnown) {
            d->capsLockSync.setServerLocked(*led);
        }
        serverLocked = d->capsLockSync.serverLocked();
        toggle = d->capsLockSync.shouldToggle(clientLocked, Detail::CapsLockSync::Clock::now());
    }

    if (!toggle) {
        qCDebug(KRDP) << "Caps Lock sync: client" << clientLocked << "server" << serverLocked << (serverKnown ? "(keyboard LED)" : "(tracked)")
                      << "- no change";
        return;
    }

    qCInfo(KRDP) << "Caps Lock sync: client" << clientLocked << "server" << serverLocked << (serverKnown ? "(keyboard LED)" : "(tracked)")
                 << "- toggling server Caps Lock";
    keyboardEvent(CapsLockScanCode, KBD_FLAGS_DOWN);
    keyboardEvent(CapsLockScanCode, KBD_FLAGS_RELEASE);
}

bool InputHandler::mouseEvent(uint16_t x, uint16_t y, uint16_t flags)
{
    QPointF position = QPointF(x, y);

    Qt::MouseButton button = Qt::NoButton;
    if (flags & PTR_FLAGS_BUTTON1) {
        button = Qt::LeftButton;
    } else if (flags & PTR_FLAGS_BUTTON2) {
        button = Qt::RightButton;
    } else if (flags & PTR_FLAGS_BUTTON3) {
        button = Qt::MiddleButton;
    }

    if (flags & PTR_FLAGS_WHEEL || flags & PTR_FLAGS_HWHEEL) {
        auto axis = flags & WheelRotationMask;
        if (axis & PTR_FLAGS_WHEEL_NEGATIVE) {
            axis = (~axis & WheelRotationMask) + 1;
        }
        axis *= flags & PTR_FLAGS_WHEEL_NEGATIVE ? 1 : -1;
        if (flags & PTR_FLAGS_WHEEL) {
            auto event =
                std::make_shared<QWheelEvent>(position, QPointF{}, QPoint{}, QPoint{0, axis}, Qt::NoButton, Qt::KeyboardModifiers{}, Qt::NoScrollPhase, false);
            Q_EMIT inputEvent(event);
        }
        if (flags & PTR_FLAGS_HWHEEL) {
            auto event =
                std::make_shared<QWheelEvent>(position, QPointF{}, QPoint{}, QPoint{-axis, 0}, Qt::NoButton, Qt::KeyboardModifiers{}, Qt::NoScrollPhase, false);
            Q_EMIT inputEvent(event);
        }
        return true;
    }

    std::shared_ptr<QMouseEvent> event;
    if (flags & PTR_FLAGS_DOWN) {
        event = std::make_shared<QMouseEvent>(QEvent::MouseButtonPress, position, QPointF{}, button, button, Qt::NoModifier);
    } else if (flags & PTR_FLAGS_MOVE) {
        event = std::make_shared<QMouseEvent>(QEvent::MouseMove, position, QPointF{}, button, button, Qt::NoModifier);
    } else {
        event = std::make_shared<QMouseEvent>(QEvent::MouseButtonRelease, position, QPointF{}, button, button, Qt::NoModifier);
    }
    Q_EMIT inputEvent(event);

    return true;
}

bool InputHandler::extendedMouseEvent(uint16_t x, uint16_t y, uint16_t flags)
{
    if (flags & PTR_FLAGS_MOVE) {
        return mouseEvent(x, y, PTR_FLAGS_MOVE);
    }

    Qt::MouseButton button = Qt::NoButton;
    if (flags & PTR_XFLAGS_BUTTON1) {
        button = Qt::BackButton;
    } else if (flags & PTR_XFLAGS_BUTTON2) {
        button = Qt::ForwardButton;
    } else {
        return false;
    }

    std::shared_ptr<QMouseEvent> event;
    if (flags & PTR_XFLAGS_DOWN) {
        event = std::make_shared<QMouseEvent>(QEvent::MouseButtonPress, QPointF(x, y), QPointF{}, button, button, Qt::KeyboardModifiers{});

    } else {
        event = std::make_shared<QMouseEvent>(QEvent::MouseButtonRelease, QPointF(x, y), QPointF{}, button, button, Qt::KeyboardModifiers{});
    }
    Q_EMIT inputEvent(event);

    return true;
}

bool InputHandler::keyboardEvent(uint16_t code, uint16_t flags)
{
    auto virtualCode = GetVirtualKeyCodeFromVirtualScanCode(flags & KBD_FLAGS_EXTENDED ? code | KBDEXT : code, 4);
    virtualCode = flags & KBD_FLAGS_EXTENDED ? virtualCode | KBDEXT : virtualCode;

    quint32 keycode = GetKeycodeFromVirtualKeyCode(virtualCode, WINPR_KEYCODE_TYPE_EVDEV);

    auto type = flags & KBD_FLAGS_RELEASE ? QEvent::KeyRelease : QEvent::KeyPress;

    if (code == CapsLockScanCode && !(flags & KBD_FLAGS_EXTENDED)) {
        std::lock_guard lock(d->capsLockMutex);
        d->capsLockSync.noteCapsLockKey(type == QEvent::KeyPress, Detail::CapsLockSync::Clock::now());
    }

    auto event = std::make_shared<QKeyEvent>(type, 0, Qt::KeyboardModifiers{}, keycode, 0, 0);
    Q_EMIT inputEvent(event);

    return true;
}

bool InputHandler::unicodeKeyboardEvent(uint16_t code, uint16_t flags)
{
    auto text = QString(QChar::fromUcs2(code));
    auto keysym = xkb_utf32_to_keysym(text.toUcs4().first());
    if (!keysym) {
        return true;
    }

    auto type = flags & KBD_FLAGS_RELEASE ? QEvent::KeyRelease : QEvent::KeyPress;

    auto event = std::make_shared<QKeyEvent>(type, 0, Qt::KeyboardModifiers{}, 0, keysym, 0);
    Q_EMIT inputEvent(event);

    return true;
}

}

#include "moc_InputHandler.cpp"
