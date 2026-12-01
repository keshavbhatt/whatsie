#pragma once

#include <QString>
#include <QVariantList>

namespace whatsie::platform::linux_ {

/// Hands the compositor's activation token for a notification click to Qt, so
/// the window we raise in response is allowed to take focus.
///
/// On Wayland a client cannot focus or un-minimise itself: it needs a token
/// proving the user asked for it. The notification server sends one with the
/// click. Qt's xdg-shell plugin uses XDG_ACTIVATION_TOKEN for the next
/// activation request (and for a window shown from hidden), so the token is put
/// there right before the click is announced. Without it a minimised window
/// stayed minimised when its notification was clicked (#415).
///
/// The variable is removed again shortly after, used or not, so a stale token
/// is never inherited by a process we start later. An empty token is ignored.
void offerActivationToken(const QString& token);

/// The "activation-token" a portal passes in ActionInvoked's parameter list
/// (inside the platform-data dictionary), or an empty string.
[[nodiscard]] QString activationTokenFromPortalParameters(const QVariantList& parameters);

} // namespace whatsie::platform::linux_
