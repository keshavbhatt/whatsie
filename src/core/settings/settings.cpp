#include "core/settings/settings.h"

#include "core/logging.h"
#include "core/settings/settings_keys.h"
#include "core/spellcheck.h"
#include "core/zoom_policy.h"

#include <QDir>
#include <QLocale>
#include <QStandardPaths>

#include <algorithm>
#include <utility>

namespace whatsie::core {

namespace {

// ---- Defaults: the single source of truth ---------------------------------
constexpr double kDefaultZoomFactor = 1.0;
constexpr double kDefaultZoomFactorMaximized = 1.0;
constexpr Theme kDefaultTheme = Theme::System;
constexpr CloseAction kDefaultCloseAction = CloseAction::MinimizeToTray;
constexpr bool kDefaultStartMinimized = false;
constexpr bool kDefaultTrayLeftClickToggles = true;
constexpr bool kDefaultTraySymbolicIcon = false;
constexpr bool kDefaultTrayHidden = false;
constexpr bool kDefaultTrayDimWhenDisconnected = true;
constexpr bool kDefaultAutostart = false;
constexpr double kDefaultInterfaceScale = 1.0;
constexpr bool kDefaultSmoothScrolling = false; // FEATURES A14: off by default
constexpr bool kDefaultNotificationsEnabled = true;
constexpr bool kDefaultNotificationSound = true;
constexpr int kDefaultNotificationTimeoutSec = 0; // desktop default
constexpr int kMaxNotificationTimeoutSec = 120;
constexpr bool kDefaultMuted = false;
constexpr bool kDefaultHideMetaAi = false;
constexpr int kDefaultMessageBlurLevel = 0;
constexpr bool kDefaultAskWhereToSave = false;
constexpr bool kDefaultShowDownloadsOnStart = true;
constexpr HardwareAcceleration kDefaultHardwareAcceleration = HardwareAcceleration::Auto;
constexpr int kDefaultJsMemoryLimitMb = 0;
constexpr bool kDefaultUncapFrameRate = false;
constexpr bool kDefaultWebrtcPublicOnly = false;
constexpr bool kDefaultSpellCheckEnabled = true;
constexpr bool kDefaultLockOnStart = false;
constexpr bool kDefaultLockOnHide = false;
constexpr int kDefaultLockIdleMinutes = 0;
constexpr bool kDefaultShowAppsOnLockScreen = true;
// Upper bound (24h) guards the idle-timer arithmetic (minutes * 60 * 1000) in
// the UI against int overflow from a corrupted or hand-edited stored value.
constexpr int kMaxLockIdleMinutes = 1440;
constexpr ProxyMode kDefaultProxyMode = ProxyMode::System;
constexpr ProxyType kDefaultProxyType = ProxyType::Http;
constexpr int kDefaultProxyPort = 8080;

HardwareAcceleration hardwareAccelerationFromInt(int value)
{
    switch (value) {
    case static_cast<int>(HardwareAcceleration::On):
        return HardwareAcceleration::On;
    case static_cast<int>(HardwareAcceleration::Off):
        return HardwareAcceleration::Off;
    default:
        return HardwareAcceleration::Auto;
    }
}

Theme themeFromInt(int value)
{
    switch (value) {
    case static_cast<int>(Theme::Light):
        return Theme::Light;
    case static_cast<int>(Theme::Dark):
        return Theme::Dark;
    default:
        return Theme::System;
    }
}

CloseAction closeActionFromInt(int value)
{
    return value == static_cast<int>(CloseAction::Quit) ? CloseAction::Quit : CloseAction::MinimizeToTray;
}

ProxyMode proxyModeFromInt(int value)
{
    switch (value) {
    case static_cast<int>(ProxyMode::None):
        return ProxyMode::None;
    case static_cast<int>(ProxyMode::Manual):
        return ProxyMode::Manual;
    default:
        return ProxyMode::System;
    }
}

ProxyType proxyTypeFromInt(int value)
{
    return value == static_cast<int>(ProxyType::Socks5) ? ProxyType::Socks5 : ProxyType::Http;
}

} // namespace

Settings::Settings(QObject* parent)
    : QObject(parent)
    , m_store(std::make_unique<QSettings>())
{
    qCDebug(lcSettings) << "settings store:" << m_store->fileName();
    migrateLegacyGeneralKeys();
}

Settings::Settings(const QString& iniFilePath, QObject* parent)
    : QObject(parent)
    , m_store(std::make_unique<QSettings>(iniFilePath, QSettings::IniFormat))
{
    qCDebug(lcSettings) << "settings store (ini):" << m_store->fileName();
    migrateLegacyGeneralKeys();
}

void Settings::migrateLegacyGeneralKeys()
{
    // These keys used the reserved "general" INI group, which serialises to a
    // malformed, unreadable [%General] section on some Qt builds (#171). Move any
    // still-readable value to its new key once, and drop the old key.
    for (const auto& [oldKey, newKey] :
         {std::pair{QLatin1StringView("general/autostart"), keys::kAutostart},
          std::pair{QLatin1StringView("general/interfaceLanguage"), keys::kInterfaceLanguage}}) {
        if (!m_store->contains(newKey) && m_store->contains(oldKey)) {
            m_store->setValue(newKey, m_store->value(oldKey));
        }
        m_store->remove(oldKey);
    }
}

Settings::~Settings()
{
    m_store->sync();
}

// ---- helpers ---------------------------------------------------------------

bool Settings::boolValue(QLatin1StringView key, bool def) const
{
    return m_store->value(key, def).toBool();
}

bool Settings::storeBool(QLatin1StringView key, bool def, bool value)
{
    if (boolValue(key, def) == value) {
        return false;
    }
    m_store->setValue(key, value);
    return true;
}

// ---- window/ ---------------------------------------------------------------

QByteArray Settings::windowGeometry() const
{
    return m_store->value(keys::kWindowGeometry).toByteArray();
}

void Settings::setWindowGeometry(const QByteArray& geometry)
{
    m_store->setValue(keys::kWindowGeometry, geometry);
}

QByteArray Settings::settingsDialogGeometry() const
{
    return m_store->value(keys::kSettingsDialogGeometry).toByteArray();
}

void Settings::setSettingsDialogGeometry(const QByteArray& geometry)
{
    m_store->setValue(keys::kSettingsDialogGeometry, geometry);
}

QByteArray Settings::windowState() const
{
    return m_store->value(keys::kWindowState).toByteArray();
}

void Settings::setWindowState(const QByteArray& state)
{
    m_store->setValue(keys::kWindowState, state);
}

CloseAction Settings::closeAction() const
{
    return closeActionFromInt(
        m_store->value(keys::kCloseAction, static_cast<int>(kDefaultCloseAction)).toInt());
}

void Settings::setCloseAction(CloseAction action)
{
    if (action == closeAction()) {
        return;
    }
    m_store->setValue(keys::kCloseAction, static_cast<int>(action));
    Q_EMIT closeActionChanged(action);
}

bool Settings::startMinimized() const
{
    return boolValue(keys::kStartMinimized, kDefaultStartMinimized);
}

void Settings::setStartMinimized(bool enabled)
{
    if (storeBool(keys::kStartMinimized, kDefaultStartMinimized, enabled)) {
        Q_EMIT startMinimizedChanged(enabled);
    }
}

// ---- tray/ -----------------------------------------------------------------

bool Settings::trayLeftClickToggles() const
{
    return boolValue(keys::kTrayLeftClickToggles, kDefaultTrayLeftClickToggles);
}

void Settings::setTrayLeftClickToggles(bool enabled)
{
    if (storeBool(keys::kTrayLeftClickToggles, kDefaultTrayLeftClickToggles, enabled)) {
        Q_EMIT trayLeftClickTogglesChanged(enabled);
    }
}

bool Settings::traySymbolicIcon() const
{
    return boolValue(keys::kTraySymbolicIcon, kDefaultTraySymbolicIcon);
}

void Settings::setTraySymbolicIcon(bool enabled)
{
    if (storeBool(keys::kTraySymbolicIcon, kDefaultTraySymbolicIcon, enabled)) {
        Q_EMIT traySymbolicIconChanged(enabled);
    }
}

bool Settings::trayHidden() const
{
    return boolValue(keys::kTrayHidden, kDefaultTrayHidden);
}

void Settings::setTrayHidden(bool hidden)
{
    if (storeBool(keys::kTrayHidden, kDefaultTrayHidden, hidden)) {
        Q_EMIT trayHiddenChanged(hidden);
    }
}

bool Settings::trayDimWhenDisconnected() const
{
    return boolValue(keys::kTrayDimWhenDisconnected, kDefaultTrayDimWhenDisconnected);
}

void Settings::setTrayDimWhenDisconnected(bool enabled)
{
    if (storeBool(keys::kTrayDimWhenDisconnected, kDefaultTrayDimWhenDisconnected, enabled)) {
        Q_EMIT trayDimWhenDisconnectedChanged(enabled);
    }
}

bool Settings::autostart() const
{
    return boolValue(keys::kAutostart, kDefaultAutostart);
}

void Settings::setAutostart(bool enabled)
{
    if (storeBool(keys::kAutostart, kDefaultAutostart, enabled)) {
        Q_EMIT autostartChanged(enabled);
    }
}

// ---- view/ -----------------------------------------------------------------

double Settings::zoomFactor() const
{
    return clampZoom(m_store->value(keys::kZoomFactor, kDefaultZoomFactor).toDouble());
}

void Settings::setZoomFactor(double factor)
{
    const double clamped = clampZoom(factor);
    if (qFuzzyCompare(clamped, zoomFactor())) {
        return;
    }
    m_store->setValue(keys::kZoomFactor, clamped);
    Q_EMIT zoomFactorChanged(clamped);
}

double Settings::zoomFactorMaximized() const
{
    return clampZoom(m_store->value(keys::kZoomFactorMaximized, kDefaultZoomFactorMaximized).toDouble());
}

void Settings::setZoomFactorMaximized(double factor)
{
    const double clamped = clampZoom(factor);
    if (qFuzzyCompare(clamped, zoomFactorMaximized())) {
        return;
    }
    m_store->setValue(keys::kZoomFactorMaximized, clamped);
    Q_EMIT zoomFactorMaximizedChanged(clamped);
}

bool Settings::smoothScrolling() const
{
    return boolValue(keys::kSmoothScrolling, kDefaultSmoothScrolling);
}

void Settings::setSmoothScrolling(bool enabled)
{
    if (storeBool(keys::kSmoothScrolling, kDefaultSmoothScrolling, enabled)) {
        Q_EMIT smoothScrollingChanged(enabled);
    }
}

double Settings::interfaceScale() const
{
    const double stored = m_store->value(keys::kInterfaceScale, kDefaultInterfaceScale).toDouble();
    return std::clamp(stored, kMinInterfaceScale, kMaxInterfaceScale);
}

void Settings::setInterfaceScale(double scale)
{
    const double clamped = std::clamp(scale, kMinInterfaceScale, kMaxInterfaceScale);
    if (qFuzzyCompare(clamped, interfaceScale())) {
        return;
    }
    m_store->setValue(keys::kInterfaceScale, clamped);
    Q_EMIT interfaceScaleChanged(clamped);
}

bool Settings::muted() const
{
    return boolValue(keys::kMuted, kDefaultMuted);
}

void Settings::setMuted(bool muted)
{
    if (storeBool(keys::kMuted, kDefaultMuted, muted)) {
        Q_EMIT mutedChanged(muted);
    }
}

bool Settings::hideMetaAi() const
{
    return boolValue(keys::kHideMetaAi, kDefaultHideMetaAi);
}

void Settings::setHideMetaAi(bool hidden)
{
    if (storeBool(keys::kHideMetaAi, kDefaultHideMetaAi, hidden)) {
        Q_EMIT hideMetaAiChanged(hidden);
    }
}

int Settings::messageBlurLevel() const
{
    const int stored = m_store->value(keys::kMessageBlurLevel, kDefaultMessageBlurLevel).toInt();
    return std::clamp(stored, 0, kMaxBlurLevel);
}

void Settings::setMessageBlurLevel(int level)
{
    const int clamped = std::clamp(level, 0, kMaxBlurLevel);
    if (clamped == messageBlurLevel()) {
        return;
    }
    m_store->setValue(keys::kMessageBlurLevel, clamped);
    Q_EMIT messageBlurLevelChanged(clamped);
}

// ---- downloads/ ------------------------------------------------------------

QString Settings::downloadDirectory() const
{
    const QString stored = m_store->value(keys::kDownloadDirectory).toString();
    if (!stored.isEmpty() && QDir(stored).isAbsolute()) {
        return QDir::cleanPath(stored);
    }
    const QString fallback = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    return fallback.isEmpty() ? QDir::homePath() : fallback;
}

void Settings::setDownloadDirectory(const QString& directory)
{
    const QString clean = QDir::cleanPath(directory.trimmed());
    if (clean == downloadDirectory()) {
        return;
    }
    m_store->setValue(keys::kDownloadDirectory, clean);
    Q_EMIT downloadDirectoryChanged(downloadDirectory());
}

bool Settings::askWhereToSave() const
{
    return boolValue(keys::kAskWhereToSave, kDefaultAskWhereToSave);
}

void Settings::setAskWhereToSave(bool ask)
{
    if (storeBool(keys::kAskWhereToSave, kDefaultAskWhereToSave, ask)) {
        Q_EMIT askWhereToSaveChanged(ask);
    }
}

bool Settings::showDownloadsOnStart() const
{
    return boolValue(keys::kShowDownloadsOnStart, kDefaultShowDownloadsOnStart);
}

void Settings::setShowDownloadsOnStart(bool show)
{
    if (storeBool(keys::kShowDownloadsOnStart, kDefaultShowDownloadsOnStart, show)) {
        Q_EMIT showDownloadsOnStartChanged(show);
    }
}

// ---- files/ ----------------------------------------------------------------

QString Settings::lastOpenDirectory() const
{
    const QString stored = m_store->value(keys::kLastOpenDirectory).toString();
    return (!stored.isEmpty() && QDir(stored).exists()) ? stored : QDir::homePath();
}

void Settings::setLastOpenDirectory(const QString& directory)
{
    m_store->setValue(keys::kLastOpenDirectory, directory);
}

// ---- advanced/ -------------------------------------------------------------

HardwareAcceleration Settings::hardwareAcceleration() const
{
    return hardwareAccelerationFromInt(
        m_store->value(keys::kHardwareAcceleration, static_cast<int>(kDefaultHardwareAcceleration)).toInt());
}

void Settings::setHardwareAcceleration(HardwareAcceleration mode)
{
    if (mode == hardwareAcceleration()) {
        return;
    }
    m_store->setValue(keys::kHardwareAcceleration, static_cast<int>(mode));
    // A deliberate choice resets the auto-fallback: picking "Automatic" gives
    // the GPU a fresh trial, On/Off are honoured directly (ADR-032).
    setGpuAutoDisabled(false);
    setGpuProbeStrikes(0);
    Q_EMIT hardwareAccelerationChanged(mode);
}

int Settings::jsMemoryLimitMb() const
{
    const int stored = m_store->value(keys::kJsMemoryLimitMb, kDefaultJsMemoryLimitMb).toInt();
    return stored <= 0 ? 0 : std::clamp(stored, kMinJsMemoryLimitMb, kMaxJsMemoryLimitMb);
}

void Settings::setJsMemoryLimitMb(int mb)
{
    const int clamped = mb <= 0 ? 0 : std::clamp(mb, kMinJsMemoryLimitMb, kMaxJsMemoryLimitMb);
    if (clamped == jsMemoryLimitMb()) {
        return;
    }
    m_store->setValue(keys::kJsMemoryLimitMb, clamped);
    Q_EMIT jsMemoryLimitMbChanged(clamped);
}

bool Settings::uncapFrameRate() const
{
    return boolValue(keys::kUncapFrameRate, kDefaultUncapFrameRate);
}

void Settings::setUncapFrameRate(bool enabled)
{
    if (storeBool(keys::kUncapFrameRate, kDefaultUncapFrameRate, enabled)) {
        Q_EMIT uncapFrameRateChanged(enabled);
    }
}

QString Settings::timeZone() const
{
    return m_store->value(keys::kTimeZone).toString();
}

void Settings::setTimeZone(const QString& id)
{
    const QString trimmed = id.trimmed();
    if (trimmed == timeZone()) {
        return;
    }
    if (trimmed.isEmpty()) {
        m_store->remove(keys::kTimeZone);
    } else {
        m_store->setValue(keys::kTimeZone, trimmed);
    }
    Q_EMIT timeZoneChanged(trimmed);
}

bool Settings::webrtcPublicInterfacesOnly() const
{
    return boolValue(keys::kWebrtcPublicOnly, kDefaultWebrtcPublicOnly);
}

void Settings::setWebrtcPublicInterfacesOnly(bool enabled)
{
    if (storeBool(keys::kWebrtcPublicOnly, kDefaultWebrtcPublicOnly, enabled)) {
        Q_EMIT webrtcPublicInterfacesOnlyChanged(enabled);
    }
}

bool Settings::gpuAutoDisabled() const
{
    return boolValue(keys::kGpuAutoDisabled, false);
}

void Settings::setGpuAutoDisabled(bool disabled)
{
    if (storeBool(keys::kGpuAutoDisabled, false, disabled)) {
        Q_EMIT gpuAutoDisabledChanged(disabled);
    }
}

bool Settings::gpuFallbackNotice() const
{
    return boolValue(keys::kGpuFallbackNotice, false);
}

void Settings::setGpuFallbackNotice(bool pending)
{
    storeBool(keys::kGpuFallbackNotice, false, pending);
}

int Settings::gpuProbeStrikes() const
{
    return std::max(0, m_store->value(keys::kGpuProbeStrikes, 0).toInt());
}

void Settings::setGpuProbeStrikes(int strikes)
{
    m_store->setValue(keys::kGpuProbeStrikes, std::max(0, strikes));
}

// ---- proxy/ (FEATURES P3, M12b) --------------------------------------------

ProxyMode Settings::proxyMode() const
{
    return proxyModeFromInt(m_store->value(keys::kProxyMode, static_cast<int>(kDefaultProxyMode)).toInt());
}

void Settings::setProxyMode(ProxyMode mode)
{
    if (mode == proxyMode()) {
        return;
    }
    m_store->setValue(keys::kProxyMode, static_cast<int>(mode));
    Q_EMIT proxyChanged();
}

ProxyType Settings::proxyType() const
{
    return proxyTypeFromInt(m_store->value(keys::kProxyType, static_cast<int>(kDefaultProxyType)).toInt());
}

void Settings::setProxyType(ProxyType type)
{
    if (type == proxyType()) {
        return;
    }
    m_store->setValue(keys::kProxyType, static_cast<int>(type));
    Q_EMIT proxyChanged();
}

QString Settings::proxyHost() const
{
    return m_store->value(keys::kProxyHost).toString();
}

void Settings::setProxyHost(const QString& host)
{
    if (host == proxyHost()) {
        return;
    }
    m_store->setValue(keys::kProxyHost, host);
    Q_EMIT proxyChanged();
}

int Settings::proxyPort() const
{
    return std::clamp(m_store->value(keys::kProxyPort, kDefaultProxyPort).toInt(), 1, 65535);
}

void Settings::setProxyPort(int port)
{
    const int clamped = std::clamp(port, 1, 65535);
    if (clamped == proxyPort()) {
        return;
    }
    m_store->setValue(keys::kProxyPort, clamped);
    Q_EMIT proxyChanged();
}

QString Settings::proxyUser() const
{
    return m_store->value(keys::kProxyUser).toString();
}

void Settings::setProxyUser(const QString& user)
{
    if (user == proxyUser()) {
        return;
    }
    m_store->setValue(keys::kProxyUser, user);
    Q_EMIT proxyChanged();
}

QString Settings::proxyPassword() const
{
    return m_proxyPassword;
}

void Settings::setProxyPassword(const QString& password)
{
    if (password == m_proxyPassword) {
        return;
    }
    m_proxyPassword = password; // memory only — never written to m_store
    Q_EMIT proxyChanged();
}

ProxyConfig Settings::proxyConfig() const
{
    return ProxyConfig{proxyMode(), proxyType(), proxyHost(), proxyPort(), proxyUser(), m_proxyPassword};
}

bool Settings::spellCheckEnabled() const
{
    return boolValue(keys::kSpellCheckEnabled, kDefaultSpellCheckEnabled);
}

void Settings::setSpellCheckEnabled(bool enabled)
{
    if (storeBool(keys::kSpellCheckEnabled, kDefaultSpellCheckEnabled, enabled)) {
        Q_EMIT spellCheckEnabledChanged(enabled);
    }
}

QStringList Settings::spellCheckLanguages() const
{
    const QVariant stored = m_store->value(keys::kSpellCheckLanguages);
    if (stored.isValid() && !stored.toStringList().isEmpty()) {
        return stored.toStringList();
    }
    return {dictionaryNameForLocale(QLocale::system())};
}

void Settings::setSpellCheckLanguages(const QStringList& languages)
{
    if (languages == spellCheckLanguages()) {
        return;
    }
    m_store->setValue(keys::kSpellCheckLanguages, languages);
    Q_EMIT spellCheckLanguagesChanged(languages);
}

QString Settings::interfaceLanguage() const
{
    return m_store->value(keys::kInterfaceLanguage).toString();
}

void Settings::setInterfaceLanguage(const QString& locale)
{
    m_store->setValue(keys::kInterfaceLanguage, locale);
    m_store->sync(); // flush now so the choice survives even an unclean exit (#171)
}

// ---- lock/ (FEATURES P1) ---------------------------------------------------

bool Settings::hasPasscode() const
{
    return passcodeRecord().isValid();
}

PasscodeRecord Settings::passcodeRecord() const
{
    PasscodeRecord record;
    record.salt = m_store->value(keys::kLockSalt).toByteArray();
    record.hash = m_store->value(keys::kLockHash).toByteArray();
    record.iterations = m_store->value(keys::kLockIterations, 0).toInt();
    return record;
}

void Settings::setPasscode(const PasscodeRecord& record)
{
    if (!record.isValid()) {
        return;
    }
    m_store->setValue(keys::kLockSalt, record.salt);
    m_store->setValue(keys::kLockHash, record.hash);
    m_store->setValue(keys::kLockIterations, record.iterations);
    Q_EMIT lockConfigChanged();
}

void Settings::clearPasscode()
{
    if (!hasPasscode()) {
        return;
    }
    m_store->remove(keys::kLockSalt.data());
    m_store->remove(keys::kLockHash.data());
    m_store->remove(keys::kLockIterations.data());
    Q_EMIT lockConfigChanged();
}

bool Settings::lockOnStart() const
{
    return boolValue(keys::kLockOnStart, kDefaultLockOnStart);
}

void Settings::setLockOnStart(bool enabled)
{
    if (storeBool(keys::kLockOnStart, kDefaultLockOnStart, enabled)) {
        Q_EMIT lockConfigChanged();
    }
}

bool Settings::lockOnHide() const
{
    return boolValue(keys::kLockOnHide, kDefaultLockOnHide);
}

void Settings::setLockOnHide(bool enabled)
{
    if (storeBool(keys::kLockOnHide, kDefaultLockOnHide, enabled)) {
        Q_EMIT lockConfigChanged();
    }
}

int Settings::lockIdleMinutes() const
{
    return std::clamp(m_store->value(keys::kLockIdleMinutes, kDefaultLockIdleMinutes).toInt(), 0,
                      kMaxLockIdleMinutes);
}

void Settings::setLockIdleMinutes(int minutes)
{
    const int clamped = std::clamp(minutes, 0, kMaxLockIdleMinutes);
    if (clamped == lockIdleMinutes()) {
        return;
    }
    m_store->setValue(keys::kLockIdleMinutes, clamped);
    Q_EMIT lockConfigChanged();
}

bool Settings::showAppsOnLockScreen() const
{
    return boolValue(keys::kLockShowOtherApps, kDefaultShowAppsOnLockScreen);
}

void Settings::setShowAppsOnLockScreen(bool enabled)
{
    if (storeBool(keys::kLockShowOtherApps, kDefaultShowAppsOnLockScreen, enabled)) {
        Q_EMIT lockConfigChanged();
    }
}

// ---- appearance/ -----------------------------------------------------------

Theme Settings::theme() const
{
    return themeFromInt(m_store->value(keys::kTheme, static_cast<int>(kDefaultTheme)).toInt());
}

void Settings::setTheme(Theme theme)
{
    if (theme == this->theme()) {
        return;
    }
    m_store->setValue(keys::kTheme, static_cast<int>(theme));
    Q_EMIT themeChanged(theme);
}

QString Settings::customCss() const
{
    return m_store->value(keys::kCustomCss).toString();
}

void Settings::setCustomCss(const QString& path)
{
    const QString clean = path.trimmed();
    if (clean == customCss()) {
        return;
    }
    m_store->setValue(keys::kCustomCss, clean);
    Q_EMIT customCssChanged(clean);
}

// ---- notifications/ --------------------------------------------------------

bool Settings::notificationsEnabled() const
{
    return boolValue(keys::kNotificationsEnabled, kDefaultNotificationsEnabled);
}

void Settings::setNotificationsEnabled(bool enabled)
{
    if (storeBool(keys::kNotificationsEnabled, kDefaultNotificationsEnabled, enabled)) {
        Q_EMIT notificationsEnabledChanged(enabled);
    }
}

bool Settings::notificationSound() const
{
    return boolValue(keys::kNotificationSound, kDefaultNotificationSound);
}

void Settings::setNotificationSound(bool enabled)
{
    if (storeBool(keys::kNotificationSound, kDefaultNotificationSound, enabled)) {
        Q_EMIT notificationSoundChanged(enabled);
    }
}

int Settings::notificationTimeoutSec() const
{
    const int stored = m_store->value(keys::kNotificationTimeoutSec, kDefaultNotificationTimeoutSec).toInt();
    return std::clamp(stored, 0, kMaxNotificationTimeoutSec);
}

void Settings::setNotificationTimeoutSec(int seconds)
{
    const int clamped = std::clamp(seconds, 0, kMaxNotificationTimeoutSec);
    if (clamped == notificationTimeoutSec()) {
        return;
    }
    m_store->setValue(keys::kNotificationTimeoutSec, clamped);
    Q_EMIT notificationTimeoutSecChanged(clamped);
}

// ---- misc ------------------------------------------------------------------

void Settings::sync()
{
    m_store->sync();
}

void Settings::resetToDefaults()
{
    // Preserve the whole screen-lock configuration, not just the passcode:
    // clearing the triggers while keeping the passcode leaves an inconsistent
    // state (a passcode the user believes was wiped, or auto-lock silently
    // switched off). Restore Defaults resets appearance/behaviour, not security.
    const PasscodeRecord passcode = passcodeRecord();
    const bool lockOnStartWas = lockOnStart();
    const bool lockOnHideWas = lockOnHide();
    const int lockIdleWas = lockIdleMinutes();
    m_store->clear();
    if (passcode.isValid()) {
        setPasscode(passcode);
        setLockOnStart(lockOnStartWas);
        setLockOnHide(lockOnHideWas);
        setLockIdleMinutes(lockIdleWas);
    }
    m_store->sync();
}

QString Settings::fileName() const
{
    return m_store->fileName();
}

} // namespace whatsie::core
