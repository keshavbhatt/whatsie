#include "platform/linux/activation_token.h"

#include "platform/logging.h"

#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusVariant>
#include <QTimer>
#include <QtEnvironmentVariables>

using namespace Qt::StringLiterals;
using namespace std::chrono_literals;

namespace whatsie::platform::linux_ {

namespace {
constexpr auto kVariable = "XDG_ACTIVATION_TOKEN";
const QString kTokenKey = u"activation-token"_s;

QString tokenIn(const QVariant& value)
{
    QVariant v = value;
    if (v.userType() == qMetaTypeId<QDBusVariant>()) {
        v = v.value<QDBusVariant>().variant();
    }
    QVariantMap map;
    if (v.userType() == qMetaTypeId<QDBusArgument>()) {
        const auto arg = v.value<QDBusArgument>();
        if (arg.currentType() != QDBusArgument::MapType) {
            return {};
        }
        arg >> map;
    } else if (v.typeId() == QMetaType::QVariantMap) {
        map = v.toMap();
    } else {
        return {};
    }
    return map.value(kTokenKey).toString();
}
} // namespace

void offerActivationToken(const QString& token)
{
    if (token.isEmpty()) {
        return;
    }
    const QByteArray value = token.toUtf8();
    qputenv(kVariable, value);
    qCDebug(lcPlatform) << "activation token received with the notification click";
    if (QCoreApplication::instance() == nullptr) {
        return;
    }
    QTimer::singleShot(3s, QCoreApplication::instance(), [value] {
        if (qgetenv(kVariable) == value) {
            qunsetenv(kVariable);
        }
    });
}

QString activationTokenFromPortalParameters(const QVariantList& parameters)
{
    for (const QVariant& parameter : parameters) {
        const QString token = tokenIn(parameter);
        if (!token.isEmpty()) {
            return token;
        }
    }
    return {};
}

} // namespace whatsie::platform::linux_
