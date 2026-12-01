#include "ui/settings_dialog.h"

#include "core/app_lock.h"
#include "core/downloads/file_naming.h"
#include "core/log_sink.h"
#include "core/settings/settings.h"
#include "core/spellcheck.h"
#include "core/storage_policy.h"
#include "core/timezone.h"
#include "core/zoom_policy.h"
#include "platform/file_manager.h"
#include "ui/passcode_dialog.h"
#include "ui/permission_list.h"

#include <QCheckBox>
#include <QCloseEvent>
#include <QAbstractScrollArea>
#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QComboBox>
#include <QCompleter>
#include <QDir>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTimeZone>
#include <QWheelEvent>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QTabWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent>
#include <QtEnvironmentVariables>

using namespace Qt::StringLiterals;
using whatsie::core::CloseAction;
using whatsie::core::HardwareAcceleration;
using whatsie::core::ProxyMode;
using whatsie::core::ProxyType;
using whatsie::core::Theme;

namespace whatsie::ui {

SettingsDialog::SettingsDialog(core::Settings& settings, bool trayAvailable, StoragePaths storage,
                               QWebEngineProfile& profile, QWidget* parent)
    : QDialog(parent)
    , m_settings(settings)
    , m_trayAvailable(trayAvailable)
    , m_storage(std::move(storage))
    , m_profile(profile)
{
    setupUi();
    loadValues();
    refreshStorageSizes();
}

void SettingsDialog::setupUi()
{
    setWindowTitle(tr("Settings"));
    setModal(false);

    m_tabs = new QTabWidget(this);
    m_tabs->addTab(wrapInScroll(buildGeneralTab()), tr("General"));
    m_tabs->addTab(wrapInScroll(buildAppearanceTab()), tr("Appearance"));
    m_tabs->addTab(wrapInScroll(buildNotificationsTab()), tr("Notifications"));
    m_tabs->addTab(wrapInScroll(buildPrivacyTab()), tr("Privacy"));
    m_tabs->addTab(wrapInScroll(buildAdvancedTab()), tr("Advanced"));

    auto* header = new QWidget(this);
    header->setObjectName(u"settingsHeader"_s);
    header->setStyleSheet(u"QWidget#settingsHeader { border-bottom: 2px solid #21c063; }"_s);
    auto* headerRow = new QHBoxLayout(header);
    headerRow->setContentsMargins(14, 12, 14, 12);
    headerRow->setSpacing(10);
    auto* logo = new QLabel(header);
    logo->setPixmap(QIcon(u":/icons/whatsie.svg"_s).pixmap(26, 26));
    auto* headerTitle = new QLabel(tr("Settings"), header);
    QFont headerFont = headerTitle->font();
    headerFont.setPointSizeF(headerFont.pointSizeF() * 1.25);
    headerFont.setBold(true);
    headerTitle->setFont(headerFont);
    headerRow->addWidget(logo);
    headerRow->addWidget(headerTitle);
    headerRow->addStretch();

    auto* buttons =
        new QDialogButtonBox(QDialogButtonBox::Close | QDialogButtonBox::RestoreDefaults, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::close);
    connect(buttons->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, this,
            &SettingsDialog::restoreDefaults);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(header);
    layout->addSpacing(12);
    layout->addWidget(m_tabs, 1);
    auto* buttonRow = new QHBoxLayout;
    buttonRow->setContentsMargins(12, 8, 12, 12);
    buttonRow->addWidget(buttons);
    layout->addLayout(buttonRow);
    // Tall tabs scroll inside a fixed dialog rather than stretching it off-screen.
    resize(580, 560);
    const QByteArray geometry = m_settings.settingsDialogGeometry();
    if (!geometry.isEmpty()) {
        restoreGeometry(geometry);
    }

    installWheelGuards();
}

void SettingsDialog::closeEvent(QCloseEvent* event)
{
    // Commit a half-typed zone: editingFinished may not fire when the dialog is
    // closed from the keyboard while the combo still has focus.
    commitTimeZoneEdit();
    m_settings.setSettingsDialogGeometry(saveGeometry());
    QDialog::closeEvent(event);
}

void SettingsDialog::commitTimeZoneEdit()
{
    if (m_timeZone == nullptr) {
        return;
    }

    const QString text = m_timeZone->currentText().trimmed();
    // The first entry is "System default" (data is an empty string). Compare
    // against its actual label so this also works with translations.
    if (text.isEmpty() || text == m_timeZone->itemText(0)) {
        m_settings.setTimeZone(QString());
        m_timeZone->setCurrentIndex(0);
        return;
    }

    const QTimeZone zone(text.toUtf8());
    if (!zone.isValid()) {
        // An invalid typed value must not be persisted: put the stored choice
        // back so the UI keeps matching what will actually be used.
        const int index = m_timeZone->findData(m_settings.timeZone());
        m_timeZone->setCurrentIndex(index < 0 ? 0 : index);
        return;
    }

    // Store the canonical id, which is what Qt's completer/list exposes.
    const QString id = QString::fromUtf8(zone.id());
    m_settings.setTimeZone(id);
    int index = m_timeZone->findData(id);
    if (index < 0) {
        // Valid but absent from Qt's list (older bundled tzdata): show it.
        m_timeZone->addItem(id, id);
        index = m_timeZone->count() - 1;
    }
    m_timeZone->setCurrentIndex(index);
}

void SettingsDialog::installWheelGuards()
{
    // Controls that change value on wheel are the ones a user scrolling the page
    // can nudge by accident. Give them click/tab focus only and filter their wheel
    // events (see eventFilter).
    const auto guard = [this](QWidget* w) {
        w->setFocusPolicy(Qt::StrongFocus);
        w->installEventFilter(this);
    };
    for (auto* w : findChildren<QComboBox*>()) {
        guard(w);
    }
    for (auto* w : findChildren<QAbstractSpinBox*>()) {
        guard(w);
    }
    for (auto* w : findChildren<QAbstractSlider*>()) {
        guard(w);
    }
}

void SettingsDialog::restoreDefaults()
{
    const auto choice = QMessageBox::question(
        this, tr("Restore defaults"),
        tr("Reset all settings to their defaults?\n\nYour lock passcode is kept. Some changes take "
           "effect after you restart Whatsie."),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (choice != QMessageBox::Yes) {
        return;
    }
    m_settings.resetToDefaults();
    loadValues();
    updateProxyEnabled();
    updateLockUi();
    refreshStorageSizes();
}

bool SettingsDialog::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::Wheel) {
        auto* widget = qobject_cast<QWidget*>(watched);
        if (widget != nullptr && !widget->hasFocus()) {
            // Scroll the enclosing area's scrollbar directly rather than
            // re-dispatching the event: forwarding the same wheel event with
            // sendEvent re-enters this filter and recurses until the stack
            // overflows. Moving the scrollbar keeps the page scrolling with no
            // re-dispatch, and consuming the event stops the control changing.
            for (QWidget* p = widget->parentWidget(); p != nullptr; p = p->parentWidget()) {
                if (auto* area = qobject_cast<QAbstractScrollArea*>(p)) {
                    QScrollBar* bar = area->verticalScrollBar();
                    bar->setValue(bar->value() - static_cast<QWheelEvent*>(event)->angleDelta().y());
                    break;
                }
            }
            return true;
        }
    }
    return QDialog::eventFilter(watched, event);
}

QWidget* SettingsDialog::wrapInScroll(QWidget* content)
{
    auto* area = new QScrollArea(this);
    area->setWidget(content);
    area->setWidgetResizable(true);
    area->setFrameShape(QFrame::NoFrame);
    area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    area->viewport()->setAutoFillBackground(false);
    content->setAutoFillBackground(false);
    return area;
}

QWidget* SettingsDialog::buildGeneralTab()
{
    auto* page = new QWidget(this);
    auto* outer = new QVBoxLayout(page);

    // Interface language (#171). The choices come from the embedded :/i18n/*.qm,
    // so adding a translation needs no change here. Applied at the next start.
    auto* langBox = new QGroupBox(tr("Language"), page);
    auto* langForm = new QFormLayout(langBox);
    m_interfaceLanguage = new QComboBox(langBox);
    m_interfaceLanguage->addItem(tr("Automatic (system)"), QString());
    // English is the source language (no .qm): picking it loads no translator,
    // so it must be offered explicitly or a non-English system could not force it.
    // Self-labeled like the native names below ("American English" reads oddly here).
    m_interfaceLanguage->addItem(u"English"_s, u"en"_s);
    for (const QString& qm : QDir(u":/i18n"_s).entryList({u"*.qm"_s}, QDir::Files, QDir::Name)) {
        const QString code = QFileInfo(qm).completeBaseName(); // "es", "pt_BR"
        const QLocale loc(code);
        QString name = loc.nativeLanguageName();
        name = name.isEmpty() ? code : name.left(1).toUpper() + name.mid(1);
        if (code.contains(u'_') && !loc.nativeTerritoryName().isEmpty()) {
            name += u" (%1)"_s.arg(loc.nativeTerritoryName());
        }
        m_interfaceLanguage->addItem(name, code);
    }
    connect(m_interfaceLanguage, &QComboBox::currentIndexChanged, this, [this](int index) {
        m_settings.setInterfaceLanguage(m_interfaceLanguage->itemData(index).toString());
    });
    langForm->addRow(tr("Interface language:"), m_interfaceLanguage);
    auto* langNote = new QLabel(tr("Applies after restarting Whatsie."), langBox);
    langNote->setWordWrap(true);
    langNote->setStyleSheet(u"color: palette(placeholder-text);"_s);
    langForm->addRow(QString(), langNote);
    outer->addWidget(langBox);

    auto* windowBox = new QGroupBox(tr("Window"), page);
    auto* form = new QFormLayout(windowBox);
    m_closeAction = new QComboBox(windowBox);
    m_closeAction->addItem(tr("Minimize to tray"), static_cast<int>(CloseAction::MinimizeToTray));
    m_closeAction->addItem(tr("Quit"), static_cast<int>(CloseAction::Quit));
    connect(m_closeAction, &QComboBox::currentIndexChanged, this, [this](int index) {
        m_settings.setCloseAction(static_cast<CloseAction>(m_closeAction->itemData(index).toInt()));
    });
    form->addRow(tr("When closing the window:"), m_closeAction);
    m_startMinimized = new QCheckBox(tr("Start hidden in the system tray"), windowBox);
    connect(m_startMinimized, &QCheckBox::toggled, this,
            [this](bool on) { m_settings.setStartMinimized(on); });
    form->addRow(QString(), m_startMinimized);
    m_trayLeftClick = new QCheckBox(tr("Left-clicking the tray icon shows/hides the window"), windowBox);
    connect(m_trayLeftClick, &QCheckBox::toggled, this,
            [this](bool on) { m_settings.setTrayLeftClickToggles(on); });
    form->addRow(QString(), m_trayLeftClick);
    m_autostart = new QCheckBox(tr("Start Whatsie automatically when I log in"), windowBox);
    connect(m_autostart, &QCheckBox::toggled, this, [this](bool on) { m_settings.setAutostart(on); });
    form->addRow(QString(), m_autostart);
    if (!m_trayAvailable) {
        auto* note =
            new QLabel(tr("No system tray was detected: the window will never be hidden."), windowBox);
        note->setWordWrap(true);
        note->setStyleSheet(u"color: palette(placeholder-text);"_s);
        form->addRow(QString(), note);
        m_closeAction->setEnabled(false);
        m_startMinimized->setEnabled(false);
        m_trayLeftClick->setEnabled(false);
    }
    outer->addWidget(windowBox);

    // Tray appearance preferences apply to the window/taskbar icon too, so they
    // stay usable even when no system tray is present (e.g. to un-hide it).
    auto* trayBox = new QGroupBox(tr("System tray"), page);
    auto* trayForm = new QFormLayout(trayBox);
    m_traySymbolic = new QCheckBox(tr("Use a monochrome (symbolic) icon"), trayBox);
    connect(m_traySymbolic, &QCheckBox::toggled, this,
            [this](bool on) { m_settings.setTraySymbolicIcon(on); });
    trayForm->addRow(QString(), m_traySymbolic);
    m_trayHidden = new QCheckBox(tr("Hide the tray icon"), trayBox);
    connect(m_trayHidden, &QCheckBox::toggled, this, [this](bool on) { m_settings.setTrayHidden(on); });
    trayForm->addRow(QString(), m_trayHidden);
    m_trayDim = new QCheckBox(tr("Dim the icon while disconnected"), trayBox);
    connect(m_trayDim, &QCheckBox::toggled, this,
            [this](bool on) { m_settings.setTrayDimWhenDisconnected(on); });
    trayForm->addRow(QString(), m_trayDim);
    outer->addWidget(trayBox);

    auto* downloadsBox = new QGroupBox(tr("Downloads"), page);
    auto* dform = new QFormLayout(downloadsBox);
    m_downloadDir = new QLineEdit(downloadsBox);
    m_downloadDir->setReadOnly(true);
    auto* browse = new QPushButton(tr("Change…"), downloadsBox);
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString dir =
            QFileDialog::getExistingDirectory(this, tr("Download folder"), m_settings.downloadDirectory());
        if (!dir.isEmpty()) {
            m_settings.setDownloadDirectory(dir);
            m_downloadDir->setText(m_settings.downloadDirectory());
        }
    });
    auto* dirRow = new QHBoxLayout;
    dirRow->addWidget(m_downloadDir, 1);
    dirRow->addWidget(browse);
    dform->addRow(tr("Save files to:"), dirRow);
    m_askWhereToSave = new QCheckBox(tr("Always ask where to save"), downloadsBox);
    connect(m_askWhereToSave, &QCheckBox::toggled, this,
            [this](bool on) { m_settings.setAskWhereToSave(on); });
    dform->addRow(QString(), m_askWhereToSave);
    m_showDownloads = new QCheckBox(tr("Show the Downloads window when a download starts"), downloadsBox);
    connect(m_showDownloads, &QCheckBox::toggled, this,
            [this](bool on) { m_settings.setShowDownloadsOnStart(on); });
    dform->addRow(QString(), m_showDownloads);
    outer->addWidget(downloadsBox);
    outer->addStretch();
    return page;
}

QWidget* SettingsDialog::buildAppearanceTab()
{
    auto* page = new QWidget(this);
    auto* form = new QFormLayout(page);

    m_theme = new QComboBox(page);
    m_theme->addItem(tr("Follow system"), static_cast<int>(Theme::System));
    m_theme->addItem(tr("Light"), static_cast<int>(Theme::Light));
    m_theme->addItem(tr("Dark"), static_cast<int>(Theme::Dark));
    connect(m_theme, &QComboBox::currentIndexChanged, this,
            [this](int index) { m_settings.setTheme(static_cast<Theme>(m_theme->itemData(index).toInt())); });
    form->addRow(tr("Theme:"), m_theme);

    m_customCss = new QLineEdit(page);
    m_customCss->setPlaceholderText(tr("Path to a .css file"));
    m_customCss->setClearButtonEnabled(true);
    auto* cssBrowse = new QPushButton(tr("Browse…"), page);
    auto* cssRow = new QHBoxLayout;
    cssRow->addWidget(m_customCss, 1);
    cssRow->addWidget(cssBrowse);
    connect(cssBrowse, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Select custom CSS"), m_customCss->text(),
                                                          tr("CSS files (*.css);;All files (*)"));
        if (!path.isEmpty()) {
            m_customCss->setText(path);
            m_settings.setCustomCss(path);
        }
    });
    connect(m_customCss, &QLineEdit::editingFinished, this,
            [this] { m_settings.setCustomCss(m_customCss->text()); });
    connect(&m_settings, &core::Settings::customCssChanged, this,
            [this](const QString& path) { m_customCss->setText(path); });
    form->addRow(tr("Custom CSS:"), cssRow);
    auto* cssNote = new QLabel(tr("Applies to WhatsApp Web on the next reload. The file must be plain "
                                  "CSS, not a Stylus or LESS userstyle."),
                               page);
    cssNote->setWordWrap(true);
    cssNote->setStyleSheet(u"color: palette(placeholder-text);"_s);
    form->addRow(QString(), cssNote);

    auto makeZoom = [page] {
        auto* spin = new QDoubleSpinBox(page);
        spin->setRange(core::kMinZoom, core::kMaxZoom);
        spin->setSingleStep(core::kZoomStep);
        spin->setDecimals(2);
        spin->setSuffix(u"×"_s);
        return spin;
    };
    m_zoom = makeZoom();
    connect(m_zoom, &QDoubleSpinBox::valueChanged, this, [this](double v) { m_settings.setZoomFactor(v); });
    connect(&m_settings, &core::Settings::zoomFactorChanged, m_zoom, &QDoubleSpinBox::setValue);
    form->addRow(tr("Zoom (normal window):"), m_zoom);

    m_zoomMaximized = makeZoom();
    connect(m_zoomMaximized, &QDoubleSpinBox::valueChanged, this,
            [this](double v) { m_settings.setZoomFactorMaximized(v); });
    connect(&m_settings, &core::Settings::zoomFactorMaximizedChanged, m_zoomMaximized,
            &QDoubleSpinBox::setValue);
    form->addRow(tr("Zoom (maximized / full screen):"), m_zoomMaximized);

    m_smoothScrolling = new QCheckBox(tr("Smooth scrolling"), page);
    connect(m_smoothScrolling, &QCheckBox::toggled, this,
            [this](bool on) { m_settings.setSmoothScrolling(on); });
    form->addRow(QString(), m_smoothScrolling);

    m_interfaceScale = new QDoubleSpinBox(page);
    m_interfaceScale->setRange(core::Settings::kMinInterfaceScale, core::Settings::kMaxInterfaceScale);
    m_interfaceScale->setSingleStep(0.25);
    m_interfaceScale->setDecimals(2);
    m_interfaceScale->setSuffix(u"×"_s);
    m_interfaceScale->setToolTip(tr("Scales the whole interface. Applies after restarting Whatsie."));
    connect(m_interfaceScale, &QDoubleSpinBox::valueChanged, this,
            [this](double v) { m_settings.setInterfaceScale(v); });
    form->addRow(tr("Interface scale:"), m_interfaceScale);

    m_messageBlur = new QComboBox(page);
    m_messageBlur->addItem(tr("Off"), 0);
    m_messageBlur->addItem(tr("Light"), 1);
    m_messageBlur->addItem(tr("Medium"), 2);
    m_messageBlur->addItem(tr("Strong"), 3);
    connect(m_messageBlur, &QComboBox::currentIndexChanged, this,
            [this](int index) { m_settings.setMessageBlurLevel(m_messageBlur->itemData(index).toInt()); });
    connect(&m_settings, &core::Settings::messageBlurLevelChanged, this,
            [this](int level) { m_messageBlur->setCurrentIndex(m_messageBlur->findData(level)); });
    form->addRow(tr("Blur messages until hover:"), m_messageBlur);

    m_hideMetaAi = new QCheckBox(tr("Hide the Meta AI button"), page);
    connect(m_hideMetaAi, &QCheckBox::toggled, this, [this](bool on) { m_settings.setHideMetaAi(on); });
    form->addRow(QString(), m_hideMetaAi);
    return page;
}

QWidget* SettingsDialog::buildNotificationsTab()
{
    auto* page = new QWidget(this);
    auto* form = new QFormLayout(page);

    m_notificationsEnabled = new QCheckBox(tr("Show message notifications"), page);
    connect(m_notificationsEnabled, &QCheckBox::toggled, this,
            [this](bool on) { m_settings.setNotificationsEnabled(on); });
    form->addRow(QString(), m_notificationsEnabled);

    m_notificationSound = new QCheckBox(tr("Play the desktop's message sound"), page);
    connect(m_notificationSound, &QCheckBox::toggled, this,
            [this](bool on) { m_settings.setNotificationSound(on); });
    form->addRow(QString(), m_notificationSound);

    m_notificationTimeout = new QSpinBox(page);
    m_notificationTimeout->setRange(0, 120);
    m_notificationTimeout->setSpecialValueText(tr("Desktop default"));
    m_notificationTimeout->setSuffix(tr(" s"));
    connect(m_notificationTimeout, &QSpinBox::valueChanged, this,
            [this](int v) { m_settings.setNotificationTimeoutSec(v); });
    form->addRow(tr("Hide after:"), m_notificationTimeout);

    auto* test = new QPushButton(tr("Send test notification"), page);
    connect(test, &QPushButton::clicked, this, &SettingsDialog::testNotificationRequested);
    form->addRow(QString(), test);

    auto* note = new QLabel(tr("Temporary Do-not-disturb is in the tray icon menu."), page);
    note->setStyleSheet(u"color: palette(placeholder-text);"_s);
    note->setWordWrap(true);
    form->addRow(QString(), note);

    connect(m_notificationsEnabled, &QCheckBox::toggled, m_notificationSound, &QWidget::setEnabled);
    connect(m_notificationsEnabled, &QCheckBox::toggled, m_notificationTimeout, &QWidget::setEnabled);
    return page;
}

QWidget* SettingsDialog::buildPrivacyTab()
{
    auto* page = new QWidget(this);
    auto* outer = new QVBoxLayout(page);

    auto* permBox = new QGroupBox(tr("What WhatsApp may use"), page);
    auto* pl = new QVBoxLayout(permBox);
    auto* permNote = new QLabel(tr("Camera and microphone are on by default so calls work without a "
                                   "prompt. Turn anything off here."),
                                permBox);
    permNote->setWordWrap(true);
    permNote->setStyleSheet(u"color: palette(placeholder-text);"_s);
    pl->addWidget(permNote);
    pl->addWidget(new PermissionList(m_profile, QUrl(u"https://web.whatsapp.com"_s), permBox));
    outer->addWidget(permBox);

    outer->addWidget(buildLockGroup());
    outer->addStretch();
    return page;
}

QWidget* SettingsDialog::buildAdvancedTab()
{
    auto* page = new QWidget(this);
    auto* outer = new QVBoxLayout(page);

    auto* storageBox = new QGroupBox(tr("Storage"), page);
    auto* sform = new QFormLayout(storageBox);
    m_cacheSize = new QLabel(tr("calculating…"), storageBox);
    m_sessionSize = new QLabel(tr("calculating…"), storageBox);
    sform->addRow(tr("Cache:"), m_cacheSize);
    sform->addRow(tr("Session data:"), m_sessionSize);
    auto* clearCache = new QPushButton(tr("Clear cache"), storageBox);
    clearCache->setToolTip(tr("Removes cached web content. You stay logged in."));
    connect(clearCache, &QPushButton::clicked, this, [this] {
        Q_EMIT clearCacheRequested();
        refreshStorageSizes();
    });
    auto* clearSession = new QPushButton(tr("Log out && clear session…"), storageBox);
    clearSession->setToolTip(
        tr("Removes the WhatsApp session. Whatsie quits and you link your phone again."));
    connect(clearSession, &QPushButton::clicked, this, &SettingsDialog::clearSessionRequested);
    auto* buttons = new QHBoxLayout;
    buttons->addWidget(clearCache);
    buttons->addWidget(clearSession);
    buttons->addStretch();
    sform->addRow(QString(), buttons);
    outer->addWidget(storageBox);

    auto* spellBox = new QGroupBox(tr("Spell check"), page);
    auto* spellLayout = new QVBoxLayout(spellBox);
    m_spellCheck = new QCheckBox(tr("Check spelling as I type"), spellBox);
    connect(m_spellCheck, &QCheckBox::toggled, this, [this](bool on) {
        m_settings.setSpellCheckEnabled(on);
        if (m_spellLanguages != nullptr) {
            m_spellLanguages->setEnabled(on); // no point choosing languages while off
        }
    });
    spellLayout->addWidget(m_spellCheck);

    const QStringList available =
        core::availableDictionaries(qEnvironmentVariable("QTWEBENGINE_DICTIONARIES_PATH"));
    if (available.isEmpty()) {
        auto* none = new QLabel(tr("No dictionaries are bundled, so spell check is inactive."), spellBox);
        none->setWordWrap(true);
        none->setStyleSheet(u"color: palette(placeholder-text);"_s);
        spellLayout->addWidget(none);
    } else {
        // Several languages can be checked at once — WhatsApp Web spell-checks
        // against every selected dictionary (issue #132).
        auto* label = new QLabel(tr("Languages (check every one to spell-check against):"), spellBox);
        label->setWordWrap(true);
        spellLayout->addWidget(label);

        m_spellLanguages = new QListWidget(spellBox);
        // Grow to fit the dictionaries so a large set (e.g. every French variant
        // the snap bundles) is fully visible instead of hidden behind a short,
        // scrolled list that looks like languages are missing (#369). The tab
        // itself scrolls past a generous cap.
        m_spellLanguages->setSizeAdjustPolicy(QAbstractScrollArea::AdjustToContents);
        m_spellLanguages->setMaximumHeight(360);
        for (const QString& code : available) {
            const QLocale loc(code);
            const QString text = loc.language() == QLocale::AnyLanguage
                                     ? code
                                     : tr("%1 (%2) — %3")
                                           .arg(QLocale::languageToString(loc.language()),
                                                QLocale::territoryToString(loc.territory()), code);
            auto* item = new QListWidgetItem(text, m_spellLanguages);
            item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            item->setData(Qt::UserRole, code);
            item->setCheckState(Qt::Unchecked);
        }
        // Connect after the checks are seeded (below) so populating doesn't write back.
        connect(m_spellLanguages, &QListWidget::itemChanged, this, [this] {
            QStringList chosen;
            for (int i = 0; i < m_spellLanguages->count(); ++i) {
                const QListWidgetItem* item = m_spellLanguages->item(i);
                if (item->checkState() == Qt::Checked) {
                    chosen << item->data(Qt::UserRole).toString();
                }
            }
            m_settings.setSpellCheckLanguages(chosen);
        });
        applySpellLanguageChecks();
        spellLayout->addWidget(m_spellLanguages);
    }

    // Let users add languages we don't bundle by dropping .bdic files into the
    // writable dictionaries folder QtWebEngine reads (issue #353).
    const QString dictDir = qEnvironmentVariable("QTWEBENGINE_DICTIONARIES_PATH");
    if (!dictDir.isEmpty()) {
        auto* addRow = new QHBoxLayout;
        auto* hint = new QLabel(tr("Missing a language? Drop its .bdic dictionary file into the "
                                   "dictionaries folder, then reopen this dialog."),
                                spellBox);
        hint->setWordWrap(true);
        hint->setStyleSheet(u"color: palette(placeholder-text);"_s);
        auto* openDir = new QPushButton(tr("Open folder…"), spellBox);
        connect(openDir, &QPushButton::clicked, this,
                [dictDir] { QDesktopServices::openUrl(QUrl::fromLocalFile(dictDir)); });
        addRow->addWidget(hint, 1);
        addRow->addWidget(openDir, 0, Qt::AlignTop);
        spellLayout->addLayout(addRow);
    }
    outer->addWidget(spellBox);

    outer->addWidget(buildNetworkGroup());

    // Notes and buttons live in the QVBoxLayout, not in the QFormLayout: a
    // word-wrapped label placed in a form's field column mis-sizes and overlaps
    // the next row.
    auto* advBox = new QGroupBox(tr("Advanced"), page);
    auto* av = new QVBoxLayout(advBox);
    auto* aform = new QFormLayout;
    m_hardwareAcceleration = new QComboBox(advBox);
    m_hardwareAcceleration->addItem(tr("Automatic"), static_cast<int>(HardwareAcceleration::Auto));
    m_hardwareAcceleration->addItem(tr("Always on (ignore GPU blocklist)"),
                                    static_cast<int>(HardwareAcceleration::On));
    m_hardwareAcceleration->addItem(tr("Off"), static_cast<int>(HardwareAcceleration::Off));
    connect(m_hardwareAcceleration, &QComboBox::currentIndexChanged, this, [this](int index) {
        m_settings.setHardwareAcceleration(
            static_cast<HardwareAcceleration>(m_hardwareAcceleration->itemData(index).toInt()));
    });
    aform->addRow(tr("Hardware acceleration:"), m_hardwareAcceleration);
    m_jsMemoryLimit = new QSpinBox(advBox);
    m_jsMemoryLimit->setRange(0, core::Settings::kMaxJsMemoryLimitMb);
    m_jsMemoryLimit->setSingleStep(256);
    m_jsMemoryLimit->setSpecialValueText(tr("Automatic"));
    m_jsMemoryLimit->setSuffix(tr(" MB"));
    m_jsMemoryLimit->setToolTip(tr("Cap WhatsApp Web's JavaScript memory so a long session cannot "
                                   "grow without bound. 0 = automatic; lower it if the app uses too "
                                   "much RAM."));
    connect(m_jsMemoryLimit, &QSpinBox::valueChanged, this,
            [this](int mb) { m_settings.setJsMemoryLimitMb(mb); });
    aform->addRow(tr("JavaScript memory limit:"), m_jsMemoryLimit);
    m_webrtcPublicOnly = new QCheckBox(tr("Route WebRTC through public interfaces only"), advBox);
    m_webrtcPublicOnly->setToolTip(tr("Hides local network addresses from calls. May break calls "
                                      "on some networks. Takes effect after a reload."));
    connect(m_webrtcPublicOnly, &QCheckBox::toggled, this,
            [this](bool on) { m_settings.setWebrtcPublicInterfacesOnly(on); });
    aform->addRow(QString(), m_webrtcPublicOnly);
    m_uncapFrameRate = new QCheckBox(tr("Render at the display's refresh rate"), advBox);
    m_uncapFrameRate->setToolTip(tr("Removes Chromium's 60 FPS cap so scrolling and animations run at "
                                    "your monitor's refresh rate. Uses more GPU and CPU. Takes effect "
                                    "after restarting Whatsie."));
    connect(m_uncapFrameRate, &QCheckBox::toggled, this,
            [this](bool on) { m_settings.setUncapFrameRate(on); });
    aform->addRow(QString(), m_uncapFrameRate);

#ifndef Q_OS_WIN
    // Chromium reads the time zone once at startup, so this is a
    // restart-to-apply setting (#403). The combo is editable so a zone can be
    // found by typing; the completer filters the full IANA list.
    m_timeZone = new QComboBox(advBox);
    m_timeZone->setEditable(true);
    m_timeZone->setInsertPolicy(QComboBox::NoInsert);
    m_timeZone->setMaxVisibleItems(20);
    m_timeZone->addItem(tr("System default"), QString());
    const QList<QByteArray> zoneIds = QTimeZone::availableTimeZoneIds();
    for (const QByteArray& id : zoneIds) {
        const QString name = QString::fromUtf8(id);
        m_timeZone->addItem(name, name);
    }
    if (QCompleter* completer = m_timeZone->completer(); completer != nullptr) {
        completer->setCaseSensitivity(Qt::CaseInsensitive);
        completer->setFilterMode(Qt::MatchContains);
    }
    m_timeZone->setToolTip(tr("The time zone WhatsApp Web uses for message times. Leave it on "
                              "System default unless the times are wrong."));

    connect(m_timeZone, &QComboBox::textActivated, this, &SettingsDialog::commitTimeZoneEdit);
    connect(m_timeZone->lineEdit(), &QLineEdit::editingFinished, this,
            &SettingsDialog::commitTimeZoneEdit);
    aform->addRow(tr("Time zone:"), m_timeZone);
    auto* tzHint = new QLabel(
        tr("If timestamps appear incorrect after a recent timezone rule change, try selecting "
           "another timezone with the same UTC offset."),
        advBox);
    tzHint->setWordWrap(true);
    tzHint->setStyleSheet(u"color: palette(placeholder-text);"_s);
    aform->addRow(QString(), tzHint);
#endif

    av->addLayout(aform);

#ifndef Q_OS_WIN
    auto* tzNote =
        new QLabel(tr("System: %1. Only change this if message times are wrong; it takes effect "
                      "after restarting Whatsie.")
                       .arg(QString::fromUtf8(core::systemTimeZoneId())),
                   advBox);
    tzNote->setWordWrap(true);
    tzNote->setStyleSheet(u"color: palette(placeholder-text);"_s);
    av->addWidget(tzNote);
#else
    auto* tzNote = new QLabel(
        tr("Time zone: %1 (follows Windows Settings).")
            .arg(QString::fromUtf8(core::systemTimeZoneId())),
        advBox);
    tzNote->setWordWrap(true);
    tzNote->setStyleSheet(u"color: palette(placeholder-text);"_s);
    av->addWidget(tzNote);
#endif

    auto* hwNote =
        new QLabel(tr("Takes effect after restarting Whatsie. Turn off if the window stays blank."), advBox);
    hwNote->setWordWrap(true);
    hwNote->setStyleSheet(u"color: palette(placeholder-text);"_s);
    av->addWidget(hwNote);

    const QString logPath = core::LogSink::logFilePath();
    auto* logLabel = new QLabel(
        tr("Log file: %1").arg(logPath.isEmpty() ? tr("disabled (--no-log-file)") : logPath), advBox);
    logLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    logLabel->setWordWrap(true);
    av->addWidget(logLabel);
    auto* openLog = new QPushButton(QIcon::fromTheme(u"folder-open"_s), tr("Open log folder"), advBox);
    openLog->setEnabled(!logPath.isEmpty());
    connect(openLog, &QPushButton::clicked, this,
            [logPath] { platform::openDirectory(QFileInfo(logPath).absolutePath()); });
    av->addWidget(openLog, 0, Qt::AlignLeft);
    outer->addWidget(advBox);
    outer->addStretch();
    return page;
}

QWidget* SettingsDialog::buildLockGroup()
{
    auto* box = new QGroupBox(tr("Screen lock"), this);
    auto* outer = new QVBoxLayout(box);

    m_lockStatus = new QLabel(box);
    m_lockStatus->setWordWrap(true);
    outer->addWidget(m_lockStatus);

    auto* buttons = new QHBoxLayout;
    m_lockSet = new QPushButton(box);
    connect(m_lockSet, &QPushButton::clicked, this, [this] {
        PasscodeDialog dialog(m_settings.passcodeRecord(), this);
        if (dialog.exec() == QDialog::Accepted) {
            m_settings.setPasscode(core::makePasscode(dialog.newPasscode()));
            updateLockUi();
        }
    });
    m_lockRemove = new QPushButton(tr("Remove…"), box);
    connect(m_lockRemove, &QPushButton::clicked, this, [this] {
        bool ok = false;
        const QString current =
            QInputDialog::getText(this, tr("Remove passcode"), tr("Enter the current passcode:"),
                                  QLineEdit::Password, QString(), &ok);
        if (!ok) {
            return;
        }
        if (!core::verifyPasscode(current, m_settings.passcodeRecord())) {
            QMessageBox::warning(this, tr("Remove passcode"), tr("That passcode is incorrect."));
            return;
        }
        m_settings.clearPasscode();
        updateLockUi();
    });
    buttons->addWidget(m_lockSet);
    buttons->addWidget(m_lockRemove);
    buttons->addStretch();
    outer->addLayout(buttons);

    auto* triggers = new QFormLayout;
    m_lockOnStart = new QCheckBox(tr("Lock on startup"), box);
    connect(m_lockOnStart, &QCheckBox::toggled, this, [this](bool on) { m_settings.setLockOnStart(on); });
    triggers->addRow(QString(), m_lockOnStart);
    m_lockOnHide = new QCheckBox(tr("Lock when minimized to the tray"), box);
    connect(m_lockOnHide, &QCheckBox::toggled, this, [this](bool on) { m_settings.setLockOnHide(on); });
    triggers->addRow(QString(), m_lockOnHide);
    m_lockIdle = new QSpinBox(box);
    m_lockIdle->setRange(0, 120);
    m_lockIdle->setSpecialValueText(tr("Never"));
    m_lockIdle->setSuffix(tr(" min"));
    connect(m_lockIdle, &QSpinBox::valueChanged, this, [this](int v) { m_settings.setLockIdleMinutes(v); });
    triggers->addRow(tr("Lock after idle:"), m_lockIdle);
    m_lockShowApps = new QCheckBox(tr("Show other Ktechpit apps on the lock screen"), box);
    connect(m_lockShowApps, &QCheckBox::toggled, this,
            [this](bool on) { m_settings.setShowAppsOnLockScreen(on); });
    triggers->addRow(QString(), m_lockShowApps);
    outer->addLayout(triggers);

    return box;
}

void SettingsDialog::updateLockUi()
{
    const bool hasPasscode = m_settings.hasPasscode();
    m_lockStatus->setText(hasPasscode ? tr("A passcode is set. The app can be locked below.")
                                      : tr("No passcode set. Set one to enable locking."));
    m_lockSet->setText(hasPasscode ? tr("Change passcode…") : tr("Set passcode…"));
    m_lockRemove->setEnabled(hasPasscode);
    for (QWidget* w : QList<QWidget*>{m_lockOnStart, m_lockOnHide, m_lockIdle, m_lockShowApps}) {
        w->setEnabled(hasPasscode);
    }
}

QWidget* SettingsDialog::buildNetworkGroup()
{
    auto* box = new QGroupBox(tr("Network proxy"), this);
    auto* outer = new QVBoxLayout(box);
    auto* form = new QFormLayout;

    m_proxyMode = new QComboBox(box);
    m_proxyMode->addItem(tr("Use system settings"), static_cast<int>(ProxyMode::System));
    m_proxyMode->addItem(tr("No proxy (direct)"), static_cast<int>(ProxyMode::None));
    m_proxyMode->addItem(tr("Manual"), static_cast<int>(ProxyMode::Manual));
    connect(m_proxyMode, &QComboBox::currentIndexChanged, this, [this](int index) {
        m_settings.setProxyMode(static_cast<ProxyMode>(m_proxyMode->itemData(index).toInt()));
        updateProxyEnabled();
    });
    form->addRow(tr("Proxy:"), m_proxyMode);

    m_proxyType = new QComboBox(box);
    m_proxyType->addItem(tr("HTTP"), static_cast<int>(ProxyType::Http));
    m_proxyType->addItem(tr("SOCKS5"), static_cast<int>(ProxyType::Socks5));
    connect(m_proxyType, &QComboBox::currentIndexChanged, this, [this](int index) {
        m_settings.setProxyType(static_cast<ProxyType>(m_proxyType->itemData(index).toInt()));
    });
    form->addRow(tr("Type:"), m_proxyType);

    auto* hostRow = new QHBoxLayout;
    m_proxyHost = new QLineEdit(box);
    m_proxyHost->setPlaceholderText(tr("host or IP"));
    connect(m_proxyHost, &QLineEdit::editingFinished, this,
            [this] { m_settings.setProxyHost(m_proxyHost->text().trimmed()); });
    m_proxyPort = new QSpinBox(box);
    m_proxyPort->setRange(1, 65535);
    connect(m_proxyPort, &QSpinBox::valueChanged, this, [this](int v) { m_settings.setProxyPort(v); });
    hostRow->addWidget(m_proxyHost, 1);
    hostRow->addWidget(new QLabel(tr("Port:"), box));
    hostRow->addWidget(m_proxyPort);
    form->addRow(tr("Server:"), hostRow);

    m_proxyUser = new QLineEdit(box);
    m_proxyUser->setPlaceholderText(tr("optional"));
    connect(m_proxyUser, &QLineEdit::editingFinished, this,
            [this] { m_settings.setProxyUser(m_proxyUser->text()); });
    form->addRow(tr("Username:"), m_proxyUser);

    m_proxyPassword = new QLineEdit(box);
    m_proxyPassword->setEchoMode(QLineEdit::Password);
    m_proxyPassword->setPlaceholderText(tr("kept for this session only"));
    connect(m_proxyPassword, &QLineEdit::textEdited, this,
            [this](const QString& text) { m_settings.setProxyPassword(text); });
    form->addRow(tr("Password:"), m_proxyPassword);

    outer->addLayout(form);
    auto* note = new QLabel(tr("Reload WhatsApp (F5) for proxy changes to take effect. The password "
                               "is never saved to disk."),
                            box);
    note->setWordWrap(true);
    note->setStyleSheet(u"color: palette(placeholder-text);"_s);
    outer->addWidget(note);
    return box;
}

void SettingsDialog::updateProxyEnabled()
{
    const bool manual = m_settings.proxyMode() == ProxyMode::Manual;
    const QList<QWidget*> fields{m_proxyType, m_proxyHost, m_proxyPort, m_proxyUser, m_proxyPassword};
    for (QWidget* w : fields) {
        w->setEnabled(manual);
    }
}

void SettingsDialog::refreshStorageSizes()
{
    for (const auto& [label, path] :
         {std::pair{m_cacheSize, m_storage.cacheDir}, std::pair{m_sessionSize, m_storage.sessionDir}}) {
        auto* watcher = new QFutureWatcher<qint64>(this);
        connect(watcher, &QFutureWatcher<qint64>::finished, this, [watcher, label] {
            label->setText(core::humanSize(watcher->result()));
            watcher->deleteLater();
        });
        watcher->setFuture(QtConcurrent::run([path] { return core::directorySize(path); }));
    }
}

void SettingsDialog::applySpellLanguageChecks()
{
    if (m_spellLanguages == nullptr) {
        return;
    }
    const QStringList available =
        core::availableDictionaries(qEnvironmentVariable("QTWEBENGINE_DICTIONARIES_PATH"));
    QStringList selected;
    for (const QString& want : m_settings.spellCheckLanguages()) {
        const QString dict = core::resolveDictionary(want, available);
        if (!dict.isEmpty() && !selected.contains(dict)) {
            selected << dict;
        }
    }
    const QSignalBlocker blocker(m_spellLanguages); // seeding checks must not write back
    for (int i = 0; i < m_spellLanguages->count(); ++i) {
        QListWidgetItem* item = m_spellLanguages->item(i);
        item->setCheckState(selected.contains(item->data(Qt::UserRole).toString()) ? Qt::Checked
                                                                                   : Qt::Unchecked);
    }
    m_spellLanguages->setEnabled(m_settings.spellCheckEnabled());
}

void SettingsDialog::loadValues()
{
    m_closeAction->setCurrentIndex(m_closeAction->findData(static_cast<int>(m_settings.closeAction())));
    m_startMinimized->setChecked(m_settings.startMinimized());
    m_trayLeftClick->setChecked(m_settings.trayLeftClickToggles());
    m_autostart->setChecked(m_settings.autostart());
    m_traySymbolic->setChecked(m_settings.traySymbolicIcon());
    m_trayHidden->setChecked(m_settings.trayHidden());
    m_trayDim->setChecked(m_settings.trayDimWhenDisconnected());
    m_downloadDir->setText(m_settings.downloadDirectory());
    m_askWhereToSave->setChecked(m_settings.askWhereToSave());
    m_showDownloads->setChecked(m_settings.showDownloadsOnStart());
    m_theme->setCurrentIndex(m_theme->findData(static_cast<int>(m_settings.theme())));
    m_customCss->setText(m_settings.customCss());
    m_zoom->setValue(m_settings.zoomFactor());
    m_zoomMaximized->setValue(m_settings.zoomFactorMaximized());
    m_smoothScrolling->setChecked(m_settings.smoothScrolling());
    m_interfaceScale->setValue(m_settings.interfaceScale());
    m_messageBlur->setCurrentIndex(m_messageBlur->findData(m_settings.messageBlurLevel()));
    m_hideMetaAi->setChecked(m_settings.hideMetaAi());
    m_notificationsEnabled->setChecked(m_settings.notificationsEnabled());
    m_notificationSound->setChecked(m_settings.notificationSound());
    m_notificationSound->setEnabled(m_settings.notificationsEnabled());
    m_notificationTimeout->setValue(m_settings.notificationTimeoutSec());
    m_notificationTimeout->setEnabled(m_settings.notificationsEnabled());
    m_hardwareAcceleration->setCurrentIndex(
        m_hardwareAcceleration->findData(static_cast<int>(m_settings.hardwareAcceleration())));
    m_jsMemoryLimit->setValue(m_settings.jsMemoryLimitMb());
    m_uncapFrameRate->setChecked(m_settings.uncapFrameRate());
#ifndef Q_OS_WIN
    if (m_timeZone != nullptr) {
        const QSignalBlocker blocker(m_timeZone);
        const QString stored = m_settings.timeZone();
        int index = stored.isEmpty() ? 0 : m_timeZone->findData(stored);
        if (index < 0 && QTimeZone(stored.toUtf8()).isValid()) {
            // Valid, but missing from Qt's list (older bundled tzdata): add it
            // so the user sees the zone that is actually in effect.
            m_timeZone->addItem(stored, stored);
            index = m_timeZone->count() - 1;
        } else if (index < 0) {
            // Hand-edited garbage: drop it rather than show a false selection.
            m_settings.setTimeZone(QString());
            index = 0;
        }
        m_timeZone->setCurrentIndex(index < 0 ? 0 : index);
    }
#endif
    if (m_interfaceLanguage != nullptr) {
        const QSignalBlocker blocker(m_interfaceLanguage);
        const int i = m_interfaceLanguage->findData(m_settings.interfaceLanguage());
        m_interfaceLanguage->setCurrentIndex(i < 0 ? 0 : i);
    }
    m_spellCheck->setChecked(m_settings.spellCheckEnabled());
    applySpellLanguageChecks();
    m_lockOnStart->setChecked(m_settings.lockOnStart());
    m_lockOnHide->setChecked(m_settings.lockOnHide());
    m_lockIdle->setValue(m_settings.lockIdleMinutes());
    m_lockShowApps->setChecked(m_settings.showAppsOnLockScreen());
    updateLockUi();
    m_webrtcPublicOnly->setChecked(m_settings.webrtcPublicInterfacesOnly());
    m_proxyMode->setCurrentIndex(m_proxyMode->findData(static_cast<int>(m_settings.proxyMode())));
    m_proxyType->setCurrentIndex(m_proxyType->findData(static_cast<int>(m_settings.proxyType())));
    m_proxyHost->setText(m_settings.proxyHost());
    m_proxyPort->setValue(m_settings.proxyPort());
    m_proxyUser->setText(m_settings.proxyUser());
    m_proxyPassword->setText(m_settings.proxyPassword());
    updateProxyEnabled();
}

} // namespace whatsie::ui
