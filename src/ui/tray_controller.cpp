#include "ui/tray_controller.h"

#include "core/notifications/dnd_controller.h"
#include "core/settings/settings.h"
#include "core/unread_badge.h"
#include "platform/desktop_theme.h"
#include "ui/actions.h"
#include "ui/logging.h"

#include <QAction>
#include <QActionGroup>
#include <QColor>
#include <QGuiApplication>
#include <QIcon>
#include <QMenu>
#include <QPixmap>
#include <QStyleHints>
#include <QSystemTrayIcon>
#include <QTimer>

using namespace Qt::StringLiterals;
using namespace std::chrono_literals;

namespace whatsie::ui {

namespace {
constexpr auto kTrayPollFast = 1s;
constexpr auto kTrayPollSlow = 30s;
constexpr int kTrayFastPolls = 30;
} // namespace

TrayController::TrayController(core::Settings& settings, core::DndController& dnd, Actions& actions,
                               QObject* parent)
    : QObject(parent)
    , m_settings(settings)
    , m_dnd(dnd)
    , m_actions(actions)
{
    reloadBaseImage();

    if (m_settings.trayHidden()) {
        qCInfo(lcUi) << "tray hidden by setting; window will never auto-hide";
        rebuildIcon();
        watchSettings();
        return;
    }
    if (!QSystemTrayIcon::isSystemTrayAvailable()) {
        // Started at login, Whatsie can beat the panel that hosts the tray. Keep
        // looking instead of running without a tray icon for the whole session
        // (#419).
        qCWarning(lcUi) << "no system tray available yet; will keep looking for one";
        rebuildIcon();
        watchSettings();
        waitForTray();
        return;
    }

    createTray();
    watchSettings();
    qCDebug(lcUi) << "tray icon shown";
}

void TrayController::createTray()
{
    if (m_menu == nullptr) {
        buildMenu();
        connect(&m_dnd, &core::DndController::stateChanged, this, [this](bool active) {
            if (!active && m_dndOff != nullptr) {
                m_dndOff->setChecked(true);
            }
            updateTooltip();
        });
    }
    m_tray = new QSystemTrayIcon(this);
    m_tray->setContextMenu(m_menu);
    connect(m_tray, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
        if (reason != QSystemTrayIcon::Trigger && reason != QSystemTrayIcon::DoubleClick) {
            return;
        }
        if (m_settings.trayLeftClickToggles()) {
            Q_EMIT toggleRequested();
        } else {
            Q_EMIT showRequested();
        }
    });
    rebuildIcon();
    m_tray->show();
    Q_EMIT trayIconCreated(m_tray);
}

void TrayController::waitForTray()
{
    if (m_waitTimer != nullptr) {
        return;
    }
    m_waitTimer = new QTimer(this);
    m_waitTimer->setInterval(kTrayPollFast);
    connect(m_waitTimer, &QTimer::timeout, this, [this] {
        if (m_tray != nullptr || m_settings.trayHidden()) {
            stopWaitingForTray();
            return;
        }
        if (QSystemTrayIcon::isSystemTrayAvailable()) {
            stopWaitingForTray();
            createTray();
            qCInfo(lcUi) << "system tray appeared; tray icon shown";
            Q_EMIT becameAvailable();
            return;
        }
        // The panel normally shows up within seconds of login. After that keep
        // a slow watch, so a panel started (or restarted) later is still found.
        if (++m_waitTicks == kTrayFastPolls) {
            m_waitTimer->setInterval(kTrayPollSlow);
        }
    });
    m_waitTimer->start();
}

void TrayController::stopWaitingForTray()
{
    if (m_waitTimer != nullptr) {
        m_waitTimer->stop();
        m_waitTimer->deleteLater();
        m_waitTimer = nullptr;
    }
}

bool TrayController::isWaitingForTray() const
{
    return m_waitTimer != nullptr;
}

TrayController::~TrayController()
{
    delete m_menu;
}

void TrayController::buildMenu()
{
    m_menu = new QMenu();
    m_menu->addAction(m_actions.showHide);
    m_menu->addAction(m_actions.newChat);
    m_menu->addAction(m_actions.reload);
    m_menu->addAction(m_actions.downloads);
    m_menu->addSeparator();
    m_menu->addAction(m_actions.mute);
    m_menu->addAction(m_actions.blurMessages);
    m_menu->addAction(m_actions.toggleTheme);
    m_menu->addAction(m_actions.lock);
    m_menu->addMenu(buildDndMenu());
    m_menu->addSeparator();
    m_menu->addAction(m_actions.settings);
    m_menu->addAction(m_actions.shortcuts);
    m_menu->addAction(m_actions.about);
    m_menu->addSeparator();
    m_menu->addAction(m_actions.quit);
}

QMenu* TrayController::buildDndMenu()
{
    auto* menu = new QMenu(tr("Do not disturb"), m_menu);
    auto* group = new QActionGroup(menu);
    group->setExclusive(true);

    auto add = [&](const QString& text, auto&& apply) {
        QAction* action = menu->addAction(text);
        action->setCheckable(true);
        group->addAction(action);
        connect(action, &QAction::triggered, this, [apply](bool checked) {
            if (checked) {
                apply();
            }
        });
        return action;
    };
    m_dndOff = add(tr("Off"), [this] { m_dnd.disable(); });
    add(tr("For 1 hour"), [this] { m_dnd.enableFor(60min); });
    add(tr("For 2 hours"), [this] { m_dnd.enableFor(120min); });
    add(tr("Until I turn it off"), [this] { m_dnd.enableIndefinitely(); });
    m_dndOff->setChecked(true);
    return menu;
}

bool TrayController::isAvailable() const
{
    return m_tray != nullptr && QSystemTrayIcon::isSystemTrayAvailable();
}

void TrayController::setUnreadCount(int count)
{
    if (count == m_unread) {
        return;
    }
    m_unread = count;
    rebuildIcon();
}

void TrayController::setWindowVisible(bool visible)
{
    m_actions.showHide->setText(visible ? tr("Hide to tray") : tr("Show window"));
}

bool TrayController::panelIsDark() const
{
    // The panel follows the desktop's colour scheme (Plasma's Breeze style does),
    // not Whatsie's own theme setting — so ask the desktop, not ThemeService.
    if (const std::optional<Qt::ColorScheme> scheme = platform::readDesktopColorScheme()) {
        return *scheme == Qt::ColorScheme::Dark;
    }
    if (QGuiApplication::instance() != nullptr) {
        return QGuiApplication::styleHints()->colorScheme() != Qt::ColorScheme::Light;
    }
    return true; // most panels are dark
}

void TrayController::reloadBaseImage()
{
    if (m_settings.traySymbolicIcon()) {
        // Line-art logo in the style of KDE Breeze panel icons, coloured like the
        // panel's own icons: Breeze's light text on a dark panel, dark text on a
        // light one. Render large, then trim/centre/scale so it fills the icon
        // like the neighbouring panel icons (#356).
        const QImage glyph = QIcon(u":/icons/whatsie-tray-symbolic.svg"_s).pixmap(QSize(256, 256)).toImage();
        const QColor ink = panelIsDark() ? QColor(0xfc, 0xfc, 0xfc) : QColor(0x23, 0x26, 0x29);
        m_baseImage = core::tintImage(core::fitGlyphToIcon(glyph, 128, 0.94), ink);
    } else {
        m_baseImage = QImage(u":/icons/hicolor/128x128/apps/com.ktechpit.whatsie.png"_s);
    }
}

void TrayController::setConnected(bool connected)
{
    if (connected == m_connected) {
        return;
    }
    m_connected = connected;
    if (m_settings.trayDimWhenDisconnected()) {
        rebuildIcon();
    }
}

void TrayController::applyTrayVisibility()
{
    const bool wantHidden = m_settings.trayHidden();
    if (wantHidden && m_tray != nullptr) {
        m_tray->hide();
        m_tray->deleteLater();
        m_tray = nullptr;
        qCInfo(lcUi) << "tray hidden by setting change";
    } else if (!wantHidden && m_tray == nullptr) {
        if (QSystemTrayIcon::isSystemTrayAvailable()) {
            createTray();
            qCInfo(lcUi) << "tray shown by setting change";
        } else {
            waitForTray();
        }
    }
}

void TrayController::watchSettings()
{
    connect(&m_settings, &core::Settings::traySymbolicIconChanged, this, [this] {
        reloadBaseImage();
        rebuildIcon();
    });
    // Re-colour the outline icon when the desktop switches light/dark. The portal
    // watcher covers sandboxes and GNOME; QStyleHints covers a native Plasma.
    const auto onSchemeChanged = [this] {
        if (m_settings.traySymbolicIcon()) {
            reloadBaseImage();
            rebuildIcon();
        }
    };
    auto* themeWatcher = new platform::DesktopThemeWatcher(this);
    connect(themeWatcher, &platform::DesktopThemeWatcher::colorSchemeChanged, this, onSchemeChanged);
    if (QGuiApplication::instance() != nullptr) {
        connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, onSchemeChanged);
    }
    connect(&m_settings, &core::Settings::trayDimWhenDisconnectedChanged, this, [this] { rebuildIcon(); });
    connect(&m_settings, &core::Settings::trayHiddenChanged, this, [this] { applyTrayVisibility(); });
}

void TrayController::rebuildIcon()
{
    // The outline icon marks unread with a small green dot (the exact count is
    // in the tooltip); the colour logo keeps its numbered bubble.
    QImage image = m_settings.traySymbolicIcon()
        ? core::composeUnreadDot(m_baseImage, m_unread, QColor(0x2e, 0xc2, 0x6a))
        : core::composeUnreadBadge(m_baseImage, m_unread);
    if (!m_connected && m_settings.trayDimWhenDisconnected()) {
        image = core::dimImage(image, 0.85);
    }
    m_icon = QIcon(QPixmap::fromImage(image));
    if (m_tray == nullptr) {
        return;
    }
    m_tray->setIcon(m_icon);
    updateTooltip();
}

void TrayController::updateTooltip()
{
    if (m_tray == nullptr) {
        return;
    }
    QStringList parts{u"Whatsie"_s};
    if (m_unread > 0) {
        parts << tr("%n unread", nullptr, m_unread);
    }
    if (m_dnd.isActive()) {
        const auto until = m_dnd.until();
        parts << (until ? tr("Do not disturb until %1").arg(until->toString(u"HH:mm"_s))
                        : tr("Do not disturb"));
    }
    m_tray->setToolTip(parts.join(u" — "_s));
}

} // namespace whatsie::ui
