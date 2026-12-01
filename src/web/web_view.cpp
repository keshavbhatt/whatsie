#include "web/web_view.h"

#include "core/settings/settings.h"
#include "core/theme/theme_service.h"
#include "core/unread_badge.h"
#include "core/zoom_policy.h"
#include "platform/platform_info.h"
#include "web/bridge.h"
#include "web/clipboard_fix.h"
#include "web/error_page.h"
#include "web/file_drop.h"
#include "web/logging.h"
#include "web/permission_controller.h"
#include "web/popup_window.h"
#include "web/web_page.h"
#include "web/web_profile.h"

#include <QApplication>
#include <QAuthenticator>
#include <QChildEvent>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFont>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QMenu>
#include <QMimeData>
#include <QNetworkInformation>
#include <QTimer>
#include <QUrl>
#include <QWebChannel>
#include <QWebEngineContextMenuRequest>
#include <QWebEngineFullScreenRequest>
#include <QWebEngineLoadingInfo>
#include <QWebEngineScript>
#include <QWebEngineScriptCollection>
#include <QWebEngineSettings>
#include <QWheelEvent>
#include <QtConcurrent>

using namespace Qt::StringLiterals;

namespace whatsie::web {

namespace {
const QUrl kWhatsAppUrl(u"https://web.whatsapp.com/"_s);
} // namespace

WebView::WebView(core::Settings& settings, core::ThemeService& theme, QWidget* parent)
    : QWebEngineView(parent)
    , m_settings(settings)
    , m_theme(theme)
    , m_profile(new WebProfile(settings, theme, this))
    , m_page(new WebPage(*m_profile, this))
    , m_permissions(new PermissionController(this))
{
    m_clock.start();
    m_page->setHostWidget(this);
    setPage(m_page);
    applyZoom();

    // One channel per page exposing the profile's bridge object (ADR-006).
    auto* channel = new QWebChannel(m_page);
    channel->registerObject(u"bridge"_s, &m_profile->bridge());
    m_page->setWebChannel(channel, QWebEngineScript::MainWorld);

    m_permissions->attach(*m_page);
    connect(m_permissions, &PermissionController::promptRequested, this, &WebView::permissionPromptRequested);
    connect(m_page, &QWebEnginePage::desktopMediaRequested, this, &WebView::desktopMediaRequested);
    // Call pop-out windows use a separate page on the same profile; give it the
    // same permission answering and screen-share handling as the main view.
    connect(m_page, &WebPage::popupOpened, this, &WebView::wirePopup);

    connect(&m_settings, &core::Settings::zoomFactorChanged, this, [this](double) { applyZoom(); });
    connect(&m_settings, &core::Settings::zoomFactorMaximizedChanged, this, [this](double) { applyZoom(); });
    connect(&m_settings, &core::Settings::mutedChanged, m_page, &QWebEnginePage::setAudioMuted);
    m_page->setAudioMuted(m_settings.muted());

    connect(m_page, &QWebEnginePage::titleChanged, this, &WebView::handleTitleChanged);
    connect(m_page, &QWebEnginePage::renderProcessTerminated, this, &WebView::handleRenderProcessTerminated);
    connect(m_page, &QWebEnginePage::loadFinished, this, [this](bool ok) {
        if (ok) {
            if (url().scheme() != u"data"_s) {
                m_showingError = false; // a real page loaded; our error page is a data: URL
                handlePageLoaded();
            }
            m_crashPolicy.onLoadSucceeded();
            applyBlurLive();
            applyThemeLive();
            flushPendingInvite();
            flushPendingChannel();
        }
    });
    // Replace Chromium's stock error page (disabled in the profile) with our own.
    connect(m_page, &QWebEnginePage::loadingChanged, this, [this](const QWebEngineLoadingInfo& info) {
        if (info.status() == QWebEngineLoadingInfo::LoadFailedStatus) {
            showLoadError(info);
        }
    });

    // Connection watchdog (FEATURES S13): the injected script reports up/down;
    // a timer drives the reload decision while down.
    m_watchdogTimer = new QTimer(this);
    m_watchdogTimer->setInterval(5000);
    connect(m_watchdogTimer, &QTimer::timeout, this, &WebView::checkWatchdog);
    connect(&m_profile->bridge(), &Bridge::connectionStateChanged, this, &WebView::handleConnectionChanged);
    connect(&m_profile->bridge(), &Bridge::settingsRequested, this, &WebView::settingsRequested);
    // Reload WhatsApp in-app when the custom error page's "Try again" is clicked.
    // Going through C++ (not a page navigation) guarantees it never leaks to the
    // system browser, unlike navigating away from the data: error page.
    connect(&m_profile->bridge(), &Bridge::retryRequested, this, [this] {
        qCInfo(lcWeb) << "reloading WhatsApp after error-page retry";
        load(kWhatsAppUrl);
    });
    connect(m_page, &QWebEnginePage::proxyAuthenticationRequired, this,
            [this](const QUrl&, QAuthenticator* auth, const QString& host) { handleProxyAuth(auth, host); });

    // Network came back (FEATURES S14): force a reload attempt if we are down.
    if (QNetworkInformation::loadDefaultBackend()) {
        connect(QNetworkInformation::instance(), &QNetworkInformation::reachabilityChanged, this,
                [this](QNetworkInformation::Reachability r) {
                    if (r == QNetworkInformation::Reachability::Online) {
                        m_watchdog.networkReturned(std::chrono::milliseconds(m_clock.elapsed()));
                        checkWatchdog();
                    }
                });
    }

    connect(&m_settings, &core::Settings::messageBlurLevelChanged, this, [this](int) { applyBlurLive(); });
    connect(&m_settings, &core::Settings::hideMetaAiChanged, this, [this](bool) { applyHideMetaAiLive(); });
    connect(&m_settings, &core::Settings::themeChanged, this, [this](core::Theme) { applyThemeLive(); });
    connect(m_page, &QWebEnginePage::fullScreenRequested, this, [this](QWebEngineFullScreenRequest request) {
        request.accept();
        Q_EMIT fullScreenRequested(request.toggleOn());
    });
    // Queued so ui::ThemeApplier (a direct listener) has updated QStyleHints first.
    connect(
        &theme, &core::ThemeService::effectiveSchemeChanged, this,
        [this](Qt::ColorScheme) {
            refreshColorScheme();
            applyThemeLive(); // repaint WhatsApp when the OS scheme changes in System mode
            if (m_showingError) {
                // Our error page is static HTML — re-render it in the new theme.
                m_page->setHtml(errorPageHtml(m_theme.isDark(), m_errorTitle, m_errorDetail));
            }
        },
        Qt::QueuedConnection);
}

// Qt WebEngine copies QStyleHints::colorScheme() into Blink's preferences only
// when web settings are applied. Toggling an attribute re-applies them, which
// updates prefers-color-scheme in the running page — WhatsApp then switches
// its theme instantly (ADR-020).
void WebView::refreshColorScheme()
{
    QWebEngineSettings* s = m_page->settings();
    const bool smooth = s->testAttribute(QWebEngineSettings::ScrollAnimatorEnabled);
    s->setAttribute(QWebEngineSettings::ScrollAnimatorEnabled, !smooth);
    s->setAttribute(QWebEngineSettings::ScrollAnimatorEnabled, smooth);
    qCInfo(lcWeb) << "colour scheme pushed to the page";
}

void WebView::closePopups()
{
    for (PopupWindow* popup : findChildren<PopupWindow*>(Qt::FindDirectChildrenOnly)) {
        popup->close();
    }
}

void WebView::exitPageFullScreen()
{
    m_page->runJavaScript(
        u"if (document.fullscreenElement) { document.exitFullscreen(); }"_s,
        QWebEngineScript::MainWorld);
}

void WebView::wirePopup(QWidget* window)
{
    auto* popup = qobject_cast<PopupWindow*>(window);
    if (popup == nullptr) {
        return;
    }
    QWebEnginePage* page = popup->page();
    m_permissions->attach(*page);
    connect(page, &QWebEnginePage::desktopMediaRequested, this, &WebView::desktopMediaRequested);
    qCInfo(lcWeb) << "wired pop-out window for media";
}

WebView::~WebView()
{
    // Qt WebEngine requires the profile to outlive every page created from it.
    // The profile and pages are siblings under this view, and QObject would
    // otherwise destroy the profile first ("Release of profile requested but
    // WebEnginePage still not deleted"). Detach and delete the page (and any
    // open pop-up windows, whose pages also use the profile) up front.
    setPage(nullptr);
    for (PopupWindow* popup : findChildren<PopupWindow*>(Qt::FindDirectChildrenOnly)) {
        delete popup;
    }
    delete m_page;
    m_page = nullptr;
    delete m_permissions;
    m_permissions = nullptr;
    // m_profile (still a child) is destroyed last, by the QObject base dtor.
}

void WebView::handleConnectionChanged(bool up)
{
    Q_EMIT connectionChanged(up);
    m_watchdog.setConnected(up, std::chrono::milliseconds(m_clock.elapsed()));
    if (up) {
        m_watchdogTimer->stop();
    } else {
        m_watchdogTimer->start();
    }
}

// WhatsApp Web loaded, so the network reached it: end the watchdog's "down"
// state here instead of waiting for the page to report its socket open. That
// report can go missing, and the watchdog then reloaded a working page every
// minute until Whatsie was restarted (#423). If the link really is still down,
// the page reports it again and the watchdog carries on.
void WebView::handlePageLoaded()
{
    if (m_watchdog.isConnected()) {
        return;
    }
    qCInfo(lcWeb) << "WhatsApp loaded; treating the connection as up";
    m_watchdog.pageLoaded(std::chrono::milliseconds(m_clock.elapsed()));
    m_watchdogTimer->stop();
    Q_EMIT connectionChanged(true);
}

void WebView::showLoadError(const QWebEngineLoadingInfo& info)
{
    // A superseded/stopped navigation (net::ERR_ABORTED) is not a real failure —
    // e.g. the user hit Try again, or we reloaded — so leave the page alone.
    constexpr int kErrAborted = -3;
    if (info.errorCode() == kErrAborted) {
        return;
    }
    // Only take over genuine http(s) top-frame failures, never our own
    // data/about error page finishing.
    const QString scheme = info.url().scheme();
    if (scheme != u"http"_s && scheme != u"https"_s) {
        return;
    }

    using Domain = QWebEngineLoadingInfo::ErrorDomain;
    QString title;
    QString detail;
    switch (info.errorDomain()) {
    case Domain::ConnectionErrorDomain:
    case Domain::DnsErrorDomain:
        title = tr("You appear to be offline");
        detail = tr("Whatsie couldn't reach WhatsApp. Check your internet connection, then try again.");
        break;
    case Domain::CertificateErrorDomain:
        title = tr("Secure connection failed");
        detail = tr("The connection to WhatsApp couldn't be verified. Please try again in a moment.");
        break;
    case Domain::HttpErrorDomain:
        title = tr("WhatsApp is unavailable");
        detail = tr("WhatsApp Web returned an error. Please try again in a moment.");
        break;
    default:
        title = tr("Couldn't load WhatsApp");
        detail = tr("Something went wrong loading WhatsApp Web. Please try again.");
        break;
    }

    qCInfo(lcWeb) << "load failed:" << info.url().toString() << info.errorString()
                  << "-> showing custom error page";
    m_showingError = true;
    m_errorTitle = title;
    m_errorDetail = detail;
    m_page->setHtml(errorPageHtml(m_theme.isDark(), title, detail));

    // A connection/DNS failure replaces the live page with this data: error page,
    // so the injected watchdog script that would report "down" is gone. Engage the
    // watchdog directly and keep its timer running, so we keep retrying until the
    // link returns instead of sitting on the offline page forever (#370).
    if (info.errorDomain() == Domain::ConnectionErrorDomain
        || info.errorDomain() == Domain::DnsErrorDomain) {
        m_watchdog.setConnected(false, std::chrono::milliseconds(m_clock.elapsed()));
        m_watchdogTimer->start();
    }
}

void WebView::checkWatchdog()
{
    const std::chrono::milliseconds now(m_clock.elapsed());
    if (!m_watchdog.shouldReload(now)) {
        return;
    }
    qCInfo(lcWeb) << "connection down; reloading (attempt" << m_watchdog.reloadsThisEpisode() + 1 << ")";
    m_watchdog.noteReload(now);
    // From our own error page a plain reload() would just re-render the data:
    // URL; navigate back to WhatsApp Web so the retry can actually reconnect
    // once the link returns (#370). Otherwise reload the live page in place.
    if (m_showingError) {
        load(kWhatsAppUrl);
    } else {
        reload();
    }
}

// FEATURES M6: attach files dragged onto the window. We handle the drop
// ourselves and inject real File objects via file-drop.js, which works where
// Chromium's native drop cannot read the paths (Wayland / Flatpak).
bool WebView::maybeHandleDrop(QObject* watched, QEvent* event)
{
    Q_UNUSED(watched)
    const QEvent::Type t = event->type();
    if (t == QEvent::DragLeave) {
        hideDropHintSoon();
        return false;
    }
    if (t != QEvent::DragEnter && t != QEvent::DragMove && t != QEvent::Drop) {
        return false;
    }
    auto* drop = static_cast<QDropEvent*>(event);
    const QMimeData* mime = drop->mimeData();
    if (mime == nullptr || !mime->hasUrls()) {
        return false; // not a file drop — let Chromium handle it
    }
    QStringList paths;
    for (const QUrl& url : mime->urls()) {
        if (url.isLocalFile()) {
            paths << url.toLocalFile();
        }
    }
    if (paths.isEmpty()) {
        return false;
    }
    if (t == QEvent::Drop) {
        setDropHint(false);
        drop->setDropAction(Qt::CopyAction);
        drop->accept();
        handleFileDrop(paths);
    } else {
        setDropHint(true);
        auto* move = static_cast<QDragMoveEvent*>(event);
        move->setDropAction(Qt::CopyAction);
        move->accept();
    }
    return true;
}

void WebView::setDropHint(bool on)
{
    if (m_dropHintHide != nullptr) {
        m_dropHintHide->stop(); // any real activity cancels a pending hide
    }
    if (on == m_dropHintOn) {
        return;
    }
    m_dropHintOn = on;
    m_page->runJavaScript(u"window.__whatsieDropHint && window.__whatsieDropHint(%1)"_s.arg(
                              on ? u"true"_s : u"false"_s),
                          QWebEngineScript::MainWorld);
}

void WebView::hideDropHintSoon()
{
    if (!m_dropHintOn) {
        return;
    }
    if (m_dropHintHide == nullptr) {
        m_dropHintHide = new QTimer(this);
        m_dropHintHide->setSingleShot(true);
        m_dropHintHide->setInterval(80);
        connect(m_dropHintHide, &QTimer::timeout, this, [this] { setDropHint(false); });
    }
    m_dropHintHide->start();
}

void WebView::handleFileDrop(const QStringList& paths)
{
    qCInfo(lcWeb) << "file drop:" << paths.size() << "file(s)";
    auto* watcher = new QFutureWatcher<DropOutcome>(this);
    connect(watcher, &QFutureWatcher<DropOutcome>::finished, this, [this, watcher] {
        const DropOutcome outcome = watcher->result();
        watcher->deleteLater();
        if (!outcome.files.isEmpty()) {
            // A JSON array is valid JavaScript (base64/strings are properly
            // escaped), so pass it straight as the call argument.
            const QString arrayLiteral =
                QString::fromUtf8(QJsonDocument(outcome.files).toJson(QJsonDocument::Compact));
            m_page->runJavaScript(
                u"window.__whatsieDropFiles && window.__whatsieDropFiles(%1)"_s.arg(arrayLiteral),
                QWebEngineScript::MainWorld);
        }
        const QString notice = dropFailureNotice(outcome);
        if (!notice.isEmpty()) {
            const QString arg =
                QString::fromUtf8(QJsonDocument(QJsonArray{notice}).toJson(QJsonDocument::Compact));
            m_page->runJavaScript(
                u"window.__whatsieDropNotice && window.__whatsieDropNotice(%1[0])"_s.arg(arg),
                QWebEngineScript::MainWorld);
        }
    });
    watcher->setFuture(QtConcurrent::run([paths] { return buildDropPayload(paths, kMaxDropBytesPerFile); }));
}

QString WebView::dropFailureNotice(const DropOutcome& outcome) const
{
    QStringList parts;
    if (!outcome.unreadable.isEmpty()) {
        if (platform::isSandboxed()) {
            parts << tr("Couldn't attach %n file(s). In this sandboxed build files must live "
                        "in a shared folder such as Downloads or Pictures — items in /tmp or "
                        "other locations can't be read.",
                        nullptr, static_cast<int>(outcome.unreadable.size()));
        } else {
            parts << tr("Couldn't read %n dropped file(s).", nullptr,
                        static_cast<int>(outcome.unreadable.size()));
        }
    }
    if (!outcome.tooLarge.isEmpty()) {
        parts << tr("%n file(s) skipped — larger than the 64 MB limit.", nullptr,
                    static_cast<int>(outcome.tooLarge.size()));
    }
    return parts.join(u" "_s);
}

void WebView::applyBlurLive()
{
    m_page->runJavaScript(
        u"window.__whatsieSetBlur && window.__whatsieSetBlur(%1)"_s.arg(m_settings.messageBlurLevel()),
        QWebEngineScript::MainWorld);
}

void WebView::applyHideMetaAiLive()
{
    m_page->runJavaScript(u"window.__whatsieSetHideMetaAi && window.__whatsieSetHideMetaAi(%1)"_s.arg(
                              m_settings.hideMetaAi() ? u"true"_s : u"false"_s),
                          QWebEngineScript::MainWorld);
}

void WebView::applyThemeLive()
{
    // WhatsApp is themed at the page level because the platform theme overrides
    // QStyleHints::setColorScheme before it reaches Blink (ADR-026).
    QString mode;
    switch (m_settings.theme()) {
    case core::Theme::Light:
        mode = u"light"_s;
        break;
    case core::Theme::Dark:
        mode = u"dark"_s;
        break;
    case core::Theme::System:
        mode = u"system"_s;
        break;
    }
    // Pass the resolved effective scheme too, so System mode uses our reliable
    // value instead of the page's own prefers-color-scheme (#367, #374).
    const QString effective = m_theme.isDark() ? u"dark"_s : u"light"_s;
    m_page->runJavaScript(
        u"window.__whatsieSetTheme && window.__whatsieSetTheme('%1', '%2')"_s.arg(mode, effective),
        QWebEngineScript::MainWorld);
    qCDebug(lcWeb) << "theme pushed to page:" << mode << "effective:" << effective;
}

void WebView::handleProxyAuth(QAuthenticator* authenticator, const QString& proxyHost)
{
    // Use cached credentials if we have them; otherwise ask the UI to prompt
    // (kept out of this layer). The password is session-only.
    const QString user = m_settings.proxyUser();
    const QString password = m_settings.proxyPassword();
    if (!user.isEmpty() && !password.isEmpty()) {
        authenticator->setUser(user);
        authenticator->setPassword(password);
        return;
    }
    Q_EMIT proxyAuthenticationRequired(proxyHost, authenticator);
}

void WebView::loadWhatsApp()
{
    if (url() == kWhatsAppUrl) {
        return;
    }
    qCInfo(lcWeb) << "loading" << kWhatsAppUrl;
    load(kWhatsAppUrl);
}

void WebView::openChat(const core::NewChatRequest& request)
{
    const QUrl target = core::newChatUrl(request);
    qCInfo(lcWeb) << "open chat" << target.toString(QUrl::RemoveQuery) << "phone=" << request.phone;
    load(target);
}

void WebView::openGroupInvite(const QString& code)
{
    if (code.isEmpty()) {
        return;
    }
    m_pendingInvite = code;
    flushPendingInvite();
}

void WebView::flushPendingInvite()
{
    // Only meaningful once WhatsApp Web itself is loaded — its click handler must
    // exist to turn the synthetic click into a "Join group" preview. Until then
    // the code stays pending and is flushed from loadFinished.
    if (m_pendingInvite.isEmpty() || m_showingError || !core::isWhatsAppWebUrl(url())) {
        return;
    }
    const QString code = m_pendingInvite;
    m_pendingInvite.clear();
    qCInfo(lcWeb) << "opening group invite";
    // WhatsApp Web only opens a group invite when a chat.whatsapp.com link is
    // clicked inside the page; navigating there does nothing. So synthesise a
    // hidden link and click it. The code is validated to [A-Za-z0-9._-] by
    // core::inviteCodeFromUrl, so embedding it in the script is safe.
    static const QString kInviteScript = uR"JS(
(function () {
    function go() {
        if (!document.body) { setTimeout(go, 100); return; }
        var a = document.createElement('a');
        a.href = 'https://chat.whatsapp.com/%1';
        a.rel = 'noopener';
        a.style.display = 'none';
        document.body.appendChild(a);
        a.dispatchEvent(new MouseEvent('click', { bubbles: true, cancelable: true, view: window }));
        setTimeout(function () { a.remove(); }, 0);
    }
    go();
})();
)JS"_s;
    m_page->runJavaScript(kInviteScript.arg(code));
}

void WebView::openChannel(const QString& code)
{
    if (code.isEmpty()) {
        return;
    }
    m_pendingChannel = code;
    flushPendingChannel();
}

void WebView::flushPendingChannel()
{
    // Same deferral as a group invite: WhatsApp Web must be loaded so its own
    // click handler turns the synthetic click into a channel preview.
    if (m_pendingChannel.isEmpty() || m_showingError || !core::isWhatsAppWebUrl(url())) {
        return;
    }
    const QString code = m_pendingChannel;
    m_pendingChannel.clear();
    qCInfo(lcWeb) << "opening channel";
    // The code is validated to [A-Za-z0-9._-] by core::channelCodeFromUrl, so
    // embedding it in the script is safe.
    static const QString kChannelScript = uR"JS(
(function () {
    function go() {
        if (!document.body) { setTimeout(go, 100); return; }
        var a = document.createElement('a');
        a.href = 'https://whatsapp.com/channel/%1';
        a.rel = 'noopener';
        a.style.display = 'none';
        document.body.appendChild(a);
        a.dispatchEvent(new MouseEvent('click', { bubbles: true, cancelable: true, view: window }));
        setTimeout(function () { a.remove(); }, 0);
    }
    go();
})();
)JS"_s;
    m_page->runJavaScript(kChannelScript.arg(code));
}

QString WebView::userAgent() const
{
    return m_profile->httpUserAgent();
}

// ---- zoom ------------------------------------------------------------------

void WebView::setZoomMode(bool maximized)
{
    if (m_maximizedMode == maximized) {
        return;
    }
    m_maximizedMode = maximized;
    applyZoom();
}

void WebView::applyZoom()
{
    setZoomFactor(m_maximizedMode ? m_settings.zoomFactorMaximized() : m_settings.zoomFactor());
}

void WebView::zoomStep(int direction)
{
    const double current = zoomFactor();
    const double next = direction > 0 ? core::zoomIn(current) : core::zoomOut(current);
    if (m_maximizedMode) {
        m_settings.setZoomFactorMaximized(next);
    } else {
        m_settings.setZoomFactor(next);
    }
    applyZoom();
}

void WebView::zoomReset()
{
    if (m_maximizedMode) {
        m_settings.setZoomFactorMaximized(core::kDefaultZoom);
    } else {
        m_settings.setZoomFactor(core::kDefaultZoom);
    }
    applyZoom();
}

// Input arrives at Chromium's child render widget, not at the view, so the
// filter is installed on every child.
void WebView::childEvent(QChildEvent* event)
{
    QWebEngineView::childEvent(event);
    if (event->type() == QEvent::ChildAdded && event->child() != nullptr) {
        event->child()->installEventFilter(this);
    }
}

bool WebView::eventFilter(QObject* watched, QEvent* event)
{
    if (maybeHandleDrop(watched, event)) {
        return true;
    }
    if (event->type() == QEvent::Wheel) {
        auto* wheel = static_cast<QWheelEvent*>(event);
        if (wheel->modifiers().testFlag(Qt::ControlModifier)) {
            const int delta = wheel->angleDelta().y();
            if (delta != 0) {
                zoomStep(delta > 0 ? 1 : -1);
            }
            return true;
        }
    } else if (event->type() == QEvent::KeyPress) {
        // FEATURES M7: make clipboard images pasteable before Chromium reads them.
        auto* key = static_cast<QKeyEvent*>(event);
        if (key->matches(QKeySequence::Paste)) {
            ensureClipboardImageIsPng(*QApplication::clipboard());
        }
    }
    return QWebEngineView::eventFilter(watched, event);
}

// ---- unread ----------------------------------------------------------------

void WebView::handleTitleChanged(const QString& title)
{
    const int count = core::unreadCountFromTitle(title);
    if (count == m_unread) {
        return;
    }
    m_unread = count;
    Q_EMIT unreadCountChanged(count);
}

// ---- crash recovery (FEATURES S12) ----------------------------------------

void WebView::handleRenderProcessTerminated(QWebEnginePage::RenderProcessTerminationStatus status,
                                            int exitCode)
{
    if (status == QWebEnginePage::NormalTerminationStatus) {
        return;
    }
    qCWarning(lcWeb) << "render process terminated, status" << status << "exit code" << exitCode;
    const auto decision = m_crashPolicy.onCrash(std::chrono::milliseconds(m_clock.elapsed()));
    if (!decision.reload) {
        qCCritical(lcWeb) << "render process keeps crashing; asking the user";
        Q_EMIT renderProcessGaveUp();
        return;
    }
    qCInfo(lcWeb) << "reloading in" << decision.delay.count() << "ms";
    QTimer::singleShot(decision.delay, this, [this] { reload(); });
}

// ---- context menu (FEATURES M13) ------------------------------------------

void WebView::contextMenuEvent(QContextMenuEvent* event)
{
    const QWebEngineContextMenuRequest* request = lastContextMenuRequest();
    if (request == nullptr) {
        return;
    }
    const bool editable = request->isContentEditable();
    const bool hasSelection = !request->selectedText().isEmpty();
    const bool onImage = request->mediaType() == QWebEngineContextMenuRequest::MediaTypeImage;
    const bool onLink = !request->linkUrl().isEmpty();
    if (!editable && !hasSelection && !onImage && !onLink) {
        return; // WhatsApp Web has its own menus; nothing useful to add here.
    }

    auto* menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    // Spelling suggestions come first (FEATURES L1). Chromium underlines the
    // misspelled word but only offers corrections through the context menu; our
    // filtered menu has to surface them itself or the red squiggle is a dead end.
    if (editable && !request->misspelledWord().isEmpty()) {
        const QStringList suggestions = request->spellCheckerSuggestions();
        if (suggestions.isEmpty()) {
            QAction* none = menu->addAction(tr("No spelling suggestions"));
            none->setEnabled(false);
        } else {
            for (const QString& suggestion : suggestions) {
                QAction* fix = menu->addAction(suggestion);
                QFont bold = fix->font();
                bold.setBold(true);
                fix->setFont(bold);
                connect(fix, &QAction::triggered, this,
                        [this, suggestion] { m_page->replaceMisspelledWord(suggestion); });
            }
        }
        menu->addSeparator();
    }
    if (editable) {
        menu->addAction(pageAction(QWebEnginePage::Undo));
        menu->addAction(pageAction(QWebEnginePage::Redo));
        menu->addSeparator();
        menu->addAction(pageAction(QWebEnginePage::Cut));
    }
    if (hasSelection || editable) {
        menu->addAction(pageAction(QWebEnginePage::Copy));
    }
    if (editable) {
        menu->addAction(pageAction(QWebEnginePage::Paste));
        menu->addAction(pageAction(QWebEnginePage::SelectAll));
    }
    if (onLink) {
        menu->addAction(pageAction(QWebEnginePage::CopyLinkToClipboard));
    }
    if (onImage) {
        menu->addAction(pageAction(QWebEnginePage::CopyImageToClipboard));
    }
    menu->popup(event->globalPos());
}

} // namespace whatsie::web
