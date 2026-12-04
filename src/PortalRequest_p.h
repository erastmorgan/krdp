// SPDX-FileCopyrightText: 2023 Arjen Hiemstra <ahiemstra@heimr.nl>
// SPDX-FileCopyrightText: 2026 erastmorgan
//
// SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL

#pragma once

#include <functional>
#include <type_traits>

#include <QDBusConnection>
#include <QDBusPendingCall>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVariantMap>

namespace KRdp
{

/**
 * Object path the portal will use for a request made on @p bus with the
 * "handle_token" option set to @p handleToken:
 * /org/freedesktop/portal/desktop/request/SENDER/TOKEN, where SENDER is the
 * caller's unique bus name without the leading ':' and with '.' replaced by '_'.
 */
QString portalRequestPath(const QDBusConnection &bus, const QString &handleToken);

/**
 * Convenience class to help with making requests to the Desktop portal.
 *
 * A request to the portal returns the object path of a Request object, which
 * later emits a Response signal carrying the actual result.
 *
 * The Response signal can be emitted before the method call returns. Anyone
 * subscribing only after the call returned can miss it, and then waits
 * forever (seen as a black screen with no input: the session is created in the
 * portal, but krdp never learns about it). So, as the portal documentation
 * requires, this subscribes to the predictable request path derived from the
 * handle token *before* the method is called. If the portal returns a
 * different path (very old portals), it re-subscribes to that one.
 */
class PortalRequest : public QObject
{
    Q_OBJECT
public:
    using Callback = std::function<void(uint, const QVariantMap &)>;
    using CallFunction = std::function<QDBusPendingCall()>;

    /**
     * @param handleToken the value passed as "handle_token" in the request options
     * @param call performs the actual method call; it is invoked after subscribing
     */
    template<typename ContextType, typename CallbackType>
    PortalRequest(const QDBusConnection &bus, const QString &handleToken, const CallFunction &call, ContextType *context, CallbackType callback)
        : m_bus(bus)
        , m_context(context)
    {
        if constexpr (std::is_member_function_pointer<CallbackType>::value) {
            m_callback = std::bind(callback, context, std::placeholders::_1, std::placeholders::_2);
        } else {
            m_callback = callback;
        }
        start(handleToken, call);
    }

    ~PortalRequest() override;

    /// The request path this object listens on (empty if the call failed).
    QString path() const
    {
        return m_path;
    }

private:
    void start(const QString &handleToken, const CallFunction &call);
    bool subscribe(const QString &path);
    void unsubscribe();
    Q_SLOT void onFinished(uint code, const QVariantMap &result);

    QDBusConnection m_bus;
    QPointer<QObject> m_context;
    Callback m_callback;
    QString m_path;
    bool m_finished = false;
};

}
