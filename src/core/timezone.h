#pragma once

#include <QByteArray>
#include <QString>

#include <optional>

namespace whatsie::core {

/// Formats a UTC offset in seconds as ±HH:MM, or "unavailable" when absent.
[[nodiscard]] QString formatUtcOffset(std::optional<int> seconds);

/// The IANA id to use for the advanced/timeZone setting, or empty when the
/// setting is unset or does not name a zone Qt knows.
[[nodiscard]] QByteArray timeZoneOverrideId(const QString& setting);

/// Exports TZ so Chromium uses the override (#403); a no-op when the setting
/// gives no valid zone, so an unset TZ stays unset and Chromium keeps following
/// /etc/localtime. Chromium reads TZ once, so call this before the first web
/// profile exists. Returns the id that was applied, or empty.
QByteArray applyTimeZoneOverride(const QString& setting);

/// The desktop's zone: what the process saw before applyTimeZoneOverride()
/// changed TZ, otherwise the current system zone.
[[nodiscard]] QByteArray systemTimeZoneId();

} // namespace whatsie::core
