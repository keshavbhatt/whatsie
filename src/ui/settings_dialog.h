#pragma once

#include <QDialog>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QSpinBox;
class QTabWidget;
class QWebEngineProfile;

namespace whatsie::core {
class Settings;
}

namespace whatsie::ui {

/// Paths the storage section reports on and the window may clear.
struct StoragePaths
{
    QString cacheDir;
    QString sessionDir;
};

/// Five tabs, ≤ 25 options total (FEATURES "Settings surface target").
/// Widgets write straight to core::Settings; nothing is buffered, no Apply.
/// Destructive or engine-level operations are signalled to the window.
class SettingsDialog : public QDialog
{
    Q_OBJECT
    Q_DISABLE_COPY_MOVE(SettingsDialog)

public:
    SettingsDialog(core::Settings& settings, bool trayAvailable, StoragePaths storage,
                   QWebEngineProfile& profile, QWidget* parent = nullptr);
    ~SettingsDialog() override = default;

protected:
    /// Swallows wheel events on unfocused combo/spin/slider controls (redirected
    /// to the enclosing scroll area) so scrolling the page never changes a value.
    bool eventFilter(QObject* watched, QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

Q_SIGNALS:
    void testNotificationRequested();
    void clearCacheRequested();
    void clearSessionRequested();

private:
    void setupUi();
    void installWheelGuards();
    QWidget* wrapInScroll(QWidget* content);
    QWidget* buildGeneralTab();
    QWidget* buildAppearanceTab();
    QWidget* buildNotificationsTab();
    QWidget* buildPrivacyTab();
    QWidget* buildAdvancedTab();
    void loadValues();
    void refreshStorageSizes();
    QWidget* buildNetworkGroup();
    QWidget* buildLockGroup();
    void updateProxyEnabled();
    void updateLockUi();
    void applySpellLanguageChecks();
    void commitTimeZoneEdit();
    void restoreDefaults();

    core::Settings& m_settings;
    bool m_trayAvailable;
    StoragePaths m_storage;
    QWebEngineProfile& m_profile;

    QTabWidget* m_tabs = nullptr;
    QComboBox* m_interfaceLanguage = nullptr;
    QComboBox* m_closeAction = nullptr;
    QCheckBox* m_startMinimized = nullptr;
    QCheckBox* m_trayLeftClick = nullptr;
    QCheckBox* m_autostart = nullptr;
    QCheckBox* m_traySymbolic = nullptr;
    QCheckBox* m_trayHidden = nullptr;
    QCheckBox* m_trayDim = nullptr;
    QLineEdit* m_downloadDir = nullptr;
    QCheckBox* m_askWhereToSave = nullptr;
    QCheckBox* m_showDownloads = nullptr;
    QComboBox* m_theme = nullptr;
    QLineEdit* m_customCss = nullptr;
    QDoubleSpinBox* m_zoom = nullptr;
    QDoubleSpinBox* m_zoomMaximized = nullptr;
    QCheckBox* m_smoothScrolling = nullptr;
    QDoubleSpinBox* m_interfaceScale = nullptr;
    QComboBox* m_messageBlur = nullptr;
    QCheckBox* m_hideMetaAi = nullptr;
    QCheckBox* m_notificationsEnabled = nullptr;
    QCheckBox* m_notificationSound = nullptr;
    QSpinBox* m_notificationTimeout = nullptr;
    QComboBox* m_hardwareAcceleration = nullptr;
    QSpinBox* m_jsMemoryLimit = nullptr;
    QCheckBox* m_uncapFrameRate = nullptr;
    QComboBox* m_timeZone = nullptr;
    QCheckBox* m_spellCheck = nullptr;
    QListWidget* m_spellLanguages = nullptr;
    QLabel* m_lockStatus = nullptr;
    QPushButton* m_lockSet = nullptr;
    QPushButton* m_lockRemove = nullptr;
    QCheckBox* m_lockOnStart = nullptr;
    QCheckBox* m_lockOnHide = nullptr;
    QSpinBox* m_lockIdle = nullptr;
    QCheckBox* m_lockShowApps = nullptr;
    QCheckBox* m_webrtcPublicOnly = nullptr;
    QComboBox* m_proxyMode = nullptr;
    QComboBox* m_proxyType = nullptr;
    QLineEdit* m_proxyHost = nullptr;
    QSpinBox* m_proxyPort = nullptr;
    QLineEdit* m_proxyUser = nullptr;
    QLineEdit* m_proxyPassword = nullptr;
    QLabel* m_cacheSize = nullptr;
    QLabel* m_sessionSize = nullptr;
};

} // namespace whatsie::ui
