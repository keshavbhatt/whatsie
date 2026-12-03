#include "web/web_page.h"

#include "core/navigation_policy.h"
#include "core/settings/settings.h"
#include "platform/file_manager.h"
#include "web/logging.h"
#include "web/popup_window.h"
#include "web/web_profile.h"

#include <QCoreApplication>
#include <QFileDialog>
#include <QFileInfo>
#include <QMimeDatabase>
#include <QSet>

using namespace Qt::StringLiterals;

namespace whatsie::web {

namespace {

enum class MediaBucket
{
    Other,
    Image,
    Video,
};

MediaBucket classifyMimeName(const QString& mimeName)
{
    if (mimeName.startsWith(u"image/"_s, Qt::CaseInsensitive)) {
        return MediaBucket::Image;
    }
    if (mimeName.startsWith(u"video/"_s, Qt::CaseInsensitive)) {
        return MediaBucket::Video;
    }
    return MediaBucket::Other;
}

void addMimeGlobs(const QMimeType& type, QSet<QString>& all, QSet<QString>& images, QSet<QString>& videos)
{
    const MediaBucket bucket = classifyMimeName(type.name());
    for (const QString& glob : type.globPatterns()) {
        all.insert(glob);
        if (bucket == MediaBucket::Image) {
            images.insert(glob);
        } else if (bucket == MediaBucket::Video) {
            videos.insert(glob);
        }
    }
}

void collectPatterns(const QStringList& acceptedMimeTypes, const QMimeDatabase& db, QSet<QString>& all,
                     QSet<QString>& images, QSet<QString>& videos)
{
    for (const QString& accepted : acceptedMimeTypes) {
        if (accepted.compare(kSoundStickerAcceptMarker, Qt::CaseInsensitive) == 0) {
            continue;
        }
        if (accepted.startsWith(u'.')) {
            const QString glob = u"*"_s + accepted;
            all.insert(glob);
            const QList<QMimeType> matches = db.mimeTypesForFileName(u"file"_s + accepted);
            for (const QMimeType& match : matches) {
                const MediaBucket bucket = classifyMimeName(match.name());
                if (bucket == MediaBucket::Image) {
                    images.insert(glob);
                    break;
                }
                if (bucket == MediaBucket::Video) {
                    videos.insert(glob);
                    break;
                }
            }
            continue;
        }
        if (accepted.endsWith(u"/*"_s)) {
            const QString prefix = accepted.chopped(1);
            for (const QMimeType& type : db.allMimeTypes()) {
                if (type.name().startsWith(prefix, Qt::CaseInsensitive)) {
                    addMimeGlobs(type, all, images, videos);
                }
            }
            continue;
        }
        addMimeGlobs(db.mimeTypeForName(accepted), all, images, videos);
    }
}

QString joinSorted(const QSet<QString>& patterns)
{
    QStringList sorted(patterns.cbegin(), patterns.cend());
    sorted.sort();
    return sorted.join(u' ');
}

} // namespace

StickerChooserHint parseStickerChooserHint(const QStringList& acceptedMimeTypes)
{
    StickerChooserHint hint;
    hint.cleanedMimeTypes.reserve(acceptedMimeTypes.size());
    for (const QString& accepted : acceptedMimeTypes) {
        if (accepted.compare(kSoundStickerAcceptMarker, Qt::CaseInsensitive) == 0) {
            hint.isStickerPick = true;
        } else {
            hint.cleanedMimeTypes.append(accepted);
        }
    }
    return hint;
}

QString nameFilterFor(const QStringList& acceptedMimeTypes)
{
    const QString all = QCoreApplication::translate("FileChooser", "All files") + u" (*)"_s;
    const StickerChooserHint hint = parseStickerChooserHint(acceptedMimeTypes);
    if (hint.cleanedMimeTypes.isEmpty()) {
        return all;
    }
    QMimeDatabase db;
    QSet<QString> patterns;
    QSet<QString> images;
    QSet<QString> videos;
    collectPatterns(hint.cleanedMimeTypes, db, patterns, images, videos);
    if (patterns.isEmpty()) {
        return all;
    }
    return QCoreApplication::translate("FileChooser", "Supported files") + u" ("_s + joinSorted(patterns) +
           u");;"_s + all;
}

QString stickerNameFilterFor(const QStringList& acceptedMimeTypes)
{
    const StickerChooserHint hint = parseStickerChooserHint(acceptedMimeTypes);
    if (hint.cleanedMimeTypes.isEmpty()) {
        return nameFilterFor(hint.cleanedMimeTypes);
    }
    QMimeDatabase db;
    QSet<QString> allPatterns;
    QSet<QString> imagePatterns;
    QSet<QString> videoPatterns;
    collectPatterns(hint.cleanedMimeTypes, db, allPatterns, imagePatterns, videoPatterns);
    if (imagePatterns.isEmpty() || videoPatterns.isEmpty()) {
        return nameFilterFor(hint.cleanedMimeTypes);
    }
    const QString allFiles = QCoreApplication::translate("FileChooser", "All files") + u" (*)"_s;
    return QCoreApplication::translate("FileChooser", "Sticker media (images & videos)") + u" ("_s +
           joinSorted(allPatterns) + u");;"_s + QCoreApplication::translate("FileChooser", "Images") +
           u" ("_s + joinSorted(imagePatterns) + u");;"_s +
           QCoreApplication::translate("FileChooser", "Videos with sound") + u" ("_s +
           joinSorted(videoPatterns) + u");;"_s + allFiles;
}

WebPage::WebPage(WebProfile& profile, QObject* parent)
    : QWebEnginePage(&profile, parent)
    , m_profile(profile)
{}

bool WebPage::acceptNavigationRequest(const QUrl& url, NavigationType type, bool isMainFrame)
{
    if (isMainFrame && type == NavigationTypeLinkClicked && core::shouldOpenExternally(url)) {
        qCInfo(lcWeb) << "link → system browser:" << url;
        platform::openUrl(url.toString());
        return false;
    }
    return QWebEnginePage::acceptNavigationRequest(url, type, isMainFrame);
}

QWebEnginePage* WebPage::createWindow(WebWindowType type)
{
    Q_UNUSED(type)
    // The window decides on its first navigation whether it stays (call
    // pop-out) or hands the URL to the browser and closes.
    auto* window = new PopupWindow(m_profile, m_host);
    window->show();
    Q_EMIT popupOpened(window);
    return window->page();
}

QStringList WebPage::chooseFiles(FileSelectionMode mode, const QStringList& oldFiles,
                                 const QStringList& acceptedMimeTypes)
{
    core::Settings& settings = m_profile.appSettings();
    const QString startDir =
        oldFiles.isEmpty() ? settings.lastOpenDirectory() : QFileInfo(oldFiles.first()).absolutePath();
    const StickerChooserHint hint = parseStickerChooserHint(acceptedMimeTypes);
    QStringList chosen;
    switch (mode) {
    case FileSelectOpen:
        chosen = {hint.isStickerPick
                      ? QFileDialog::getOpenFileName(m_host, tr("Choose image or video for sticker"),
                                                     startDir, stickerNameFilterFor(hint.cleanedMimeTypes))
                      : QFileDialog::getOpenFileName(m_host, tr("Choose a file"), startDir,
                                                     nameFilterFor(hint.cleanedMimeTypes))};
        break;
    case FileSelectOpenMultiple:
        chosen = QFileDialog::getOpenFileNames(m_host, tr("Choose files"), startDir,
                                               nameFilterFor(hint.cleanedMimeTypes));
        break;
    case FileSelectUploadFolder:
        chosen = {QFileDialog::getExistingDirectory(m_host, tr("Choose a folder"), startDir)};
        break;
    case FileSelectSave:
        chosen = {QFileDialog::getSaveFileName(m_host, tr("Save file"), startDir,
                                               nameFilterFor(hint.cleanedMimeTypes))};
        break;
    }
    chosen.removeAll(QString());
    if (!chosen.isEmpty()) {
        settings.setLastOpenDirectory(QFileInfo(chosen.first()).absolutePath());
    }
    return chosen;
}

void WebPage::javaScriptConsoleMessage(JavaScriptConsoleMessageLevel level, const QString& message,
                                       int lineNumber, const QString& sourceId)
{
    switch (level) {
    case InfoMessageLevel:
        qCDebug(lcWebJs).noquote() << sourceId << lineNumber << message;
        break;
    case WarningMessageLevel:
        qCWarning(lcWebJs).noquote() << sourceId << lineNumber << message;
        break;
    case ErrorMessageLevel:
        qCCritical(lcWebJs).noquote() << sourceId << lineNumber << message;
        break;
    }
}

} // namespace whatsie::web
