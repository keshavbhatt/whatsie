#include "web/script_bundle.h"

#include "web/logging.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QtEnvironmentVariables>
#include <QWebEngineProfile>
#include <QWebEngineScriptCollection>

using namespace Qt::StringLiterals;

namespace whatsie::web {

namespace {
const QString kBootstrapName = u"bootstrap"_s;
}

ScriptBundle::ScriptBundle(QWebEngineProfile& profile)
    : m_profile(profile)
{}

QString ScriptBundle::scriptName(const QString& name)
{
    return u"whatsie:"_s + name;
}

QString ScriptBundle::readResource(const QString& resourcePath)
{
    QFile file(resourcePath);
    if (!file.open(QIODevice::ReadOnly)) {
        qCCritical(lcWeb) << "missing script resource" << resourcePath;
        return {};
    }
    return QString::fromUtf8(file.readAll());
}

QStringList ScriptBundle::bootstrapResources()
{
    static const QStringList kFeatures{
        u":/scripts/theme-control.js"_s,       u":/scripts/storage-persist.js"_s,
        u":/scripts/connection-watchdog.js"_s, u":/scripts/sw-recovery.js"_s,
        u":/scripts/privacy-blur.js"_s,        u":/scripts/nav-settings.js"_s,
        u":/scripts/file-drop.js"_s,           u":/scripts/chat-list-collapse.js"_s,
        u":/scripts/hide-meta-ai.js"_s,        u":/scripts/sound-sticker.js"_s,
    };
    QStringList resources{u":/qtwebchannel/qwebchannel.js"_s, u":/scripts/bootstrap.js"_s};

    // Diagnostic escape hatch: WHATSIE_DISABLE_WEB_SCRIPTS turns page tweaks off to
    // isolate an interfering feature. "1"/"all" drops every tweak; otherwise it is
    // a comma-separated list of script names to drop (e.g. "privacy-blur").
    const QString disable = qEnvironmentVariable("WHATSIE_DISABLE_WEB_SCRIPTS").trimmed();
    if (disable == u"1"_s || disable.compare(u"all"_s, Qt::CaseInsensitive) == 0) {
        return resources;
    }
    const QStringList drop = disable.isEmpty()
                                 ? QStringList()
                                 : disable.split(u',', Qt::SkipEmptyParts);
    for (const QString& res : kFeatures) {
        const QString name = res.mid(res.lastIndexOf(u'/') + 1).chopped(3); // basename, no ".js"
        if (!drop.contains(name.trimmed())) {
            resources << res;
        }
    }
    return resources;
}

void ScriptBundle::installBootstrap(const QJsonObject& config)
{
    // Config travels as JSON — never string-concatenated user text.
    QString source = u"window.__whatsieConfig = "_s +
                     QString::fromUtf8(QJsonDocument(config).toJson(QJsonDocument::Compact)) + u";\n"_s;
    for (const QString& resource : bootstrapResources()) {
        source += readResource(resource);
        source += u"\n"_s;
    }
    installSource(kBootstrapName, source, QWebEngineScript::DocumentCreation);
}

void ScriptBundle::installResource(const QString& name, const QString& resourcePath,
                                   QWebEngineScript::InjectionPoint point)
{
    installSource(name, readResource(resourcePath), point);
}

QString ScriptBundle::customCssSource(const QString& css)
{
    if (css.isEmpty()) {
        return {};
    }
    const QString literal = QString::fromUtf8(QJsonDocument(QJsonArray{css}).toJson(QJsonDocument::Compact));
    return QStringLiteral(
               "(function(){var css=%1[0];"
               "function add(){var old=document.getElementById('whatsie-custom-css');"
               "if(old){old.remove();}"
               "var style=document.createElement('style');"
               "style.id='whatsie-custom-css';style.textContent=css;"
               "(document.head||document.documentElement).appendChild(style);}"
               "if(document.head){add();}else{document.addEventListener('DOMContentLoaded',add,{once:true});}"
               "})();")
        .arg(literal);
}

void ScriptBundle::installCustomCss(const QString& css)
{
    installSource(u"custom-css"_s, customCssSource(css), QWebEngineScript::DocumentCreation);
}

void ScriptBundle::installSource(const QString& name, const QString& source,
                                 QWebEngineScript::InjectionPoint point)
{
    remove(name);
    if (source.isEmpty()) {
        return;
    }
    QWebEngineScript script;
    script.setName(scriptName(name));
    script.setSourceCode(source);
    script.setInjectionPoint(point);
    script.setWorldId(QWebEngineScript::MainWorld);
    script.setRunsOnSubFrames(false);
    m_profile.scripts()->insert(script);
    qCDebug(lcWeb) << "installed script" << script.name() << "at" << point;
}

void ScriptBundle::remove(const QString& name)
{
    const QList<QWebEngineScript> existing = m_profile.scripts()->find(scriptName(name));
    for (const QWebEngineScript& s : existing) {
        m_profile.scripts()->remove(s);
    }
}

bool ScriptBundle::isInstalled(const QString& name) const
{
    return !m_profile.scripts()->find(scriptName(name)).isEmpty();
}

} // namespace whatsie::web
