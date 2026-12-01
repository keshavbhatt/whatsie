#include "core/app_lock.h"
#include "core/settings/settings.h"

#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;
using whatsie::core::CloseAction;
using whatsie::core::Settings;
using whatsie::core::Theme;

class TestSettings : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void init()
    {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        m_settings = std::make_unique<Settings>(m_dir->filePath(u"test.ini"_s));
    }

    void cleanup()
    {
        m_settings.reset();
        m_dir.reset();
    }

    void defaults()
    {
        QCOMPARE(m_settings->zoomFactor(), 1.0);
        QCOMPARE(m_settings->zoomFactorMaximized(), 1.0);
        QCOMPARE(m_settings->theme(), Theme::System);
        QVERIFY(m_settings->customCss().isEmpty());
        QCOMPARE(m_settings->closeAction(), CloseAction::MinimizeToTray);
        QCOMPARE(m_settings->startMinimized(), false);
        QCOMPARE(m_settings->trayLeftClickToggles(), true);
        QCOMPARE(m_settings->smoothScrolling(), false);
        QCOMPARE(m_settings->hideMetaAi(), true);
        QVERIFY(m_settings->windowGeometry().isEmpty());
        QVERIFY(m_settings->windowState().isEmpty());
        QVERIFY(m_settings->settingsDialogGeometry().isEmpty());
        QCOMPARE(m_settings->showAppsOnLockScreen(), true);
    }

    void showAppsOnLockScreenRoundTrip()
    {
        QSignalSpy spy(m_settings.get(), &Settings::lockConfigChanged);
        m_settings->setShowAppsOnLockScreen(false);
        QCOMPARE(m_settings->showAppsOnLockScreen(), false);
        QCOMPARE(spy.count(), 1);
        m_settings->setShowAppsOnLockScreen(false); // same value: no signal
        QCOMPARE(spy.count(), 1);
        m_settings->setShowAppsOnLockScreen(true);
        QCOMPARE(m_settings->showAppsOnLockScreen(), true);
        QCOMPARE(spy.count(), 2);
    }

    void zoomFactorRoundTripAndSignal()
    {
        QSignalSpy spy(m_settings.get(), &Settings::zoomFactorChanged);
        m_settings->setZoomFactor(1.5);
        QCOMPARE(m_settings->zoomFactor(), 1.5);
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.first().first().toDouble(), 1.5);

        // Same value again: no signal.
        m_settings->setZoomFactor(1.5);
        QCOMPARE(spy.count(), 1);
    }

    void zoomFactorIsClamped()
    {
        m_settings->setZoomFactor(100.0);
        QCOMPARE(m_settings->zoomFactor(), 5.0);
        m_settings->setZoomFactor(0.0);
        QCOMPARE(m_settings->zoomFactor(), 0.25);
    }

    void zoomFactorMaximizedIsIndependent()
    {
        QSignalSpy spy(m_settings.get(), &Settings::zoomFactorMaximizedChanged);
        m_settings->setZoomFactorMaximized(1.25);
        QCOMPARE(m_settings->zoomFactorMaximized(), 1.25);
        QCOMPARE(m_settings->zoomFactor(), 1.0);
        QCOMPARE(spy.count(), 1);
    }

    void themeRoundTripAndSignal()
    {
        QSignalSpy spy(m_settings.get(), &Settings::themeChanged);
        m_settings->setTheme(Theme::Dark);
        QCOMPARE(m_settings->theme(), Theme::Dark);
        QCOMPARE(spy.count(), 1);
        m_settings->setTheme(Theme::Dark);
        QCOMPARE(spy.count(), 1);
    }

    void customCssRoundTripAndSignal()
    {
        QSignalSpy spy(m_settings.get(), &Settings::customCssChanged);
        m_settings->setCustomCss(u" /tmp/catppuccin.css "_s);
        QCOMPARE(m_settings->customCss(), u"/tmp/catppuccin.css"_s);
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.first().first().toString(), u"/tmp/catppuccin.css"_s);
        m_settings->setCustomCss(u"/tmp/catppuccin.css"_s);
        QCOMPARE(spy.count(), 1);
        m_settings->setCustomCss({});
        QCOMPARE(m_settings->customCss(), QString());
        QCOMPARE(spy.count(), 2);
    }

    void boolOptionsEmitOnlyOnChange()
    {
        QSignalSpy start(m_settings.get(), &Settings::startMinimizedChanged);
        QSignalSpy tray(m_settings.get(), &Settings::trayLeftClickTogglesChanged);
        QSignalSpy smooth(m_settings.get(), &Settings::smoothScrollingChanged);

        m_settings->setStartMinimized(false); // default → no signal
        QCOMPARE(start.count(), 0);
        m_settings->setStartMinimized(true);
        QCOMPARE(start.count(), 1);
        QVERIFY(m_settings->startMinimized());

        m_settings->setTrayLeftClickToggles(false);
        QCOMPARE(tray.count(), 1);
        QVERIFY(!m_settings->trayLeftClickToggles());

        m_settings->setSmoothScrolling(true);
        m_settings->setSmoothScrolling(true);
        QCOMPARE(smooth.count(), 1);

        QSignalSpy metaAi(m_settings.get(), &Settings::hideMetaAiChanged);
        m_settings->setHideMetaAi(true); // default → no signal
        QCOMPARE(metaAi.count(), 0);
        m_settings->setHideMetaAi(false);
        m_settings->setHideMetaAi(false);
        QCOMPARE(metaAi.count(), 1);
        QVERIFY(!m_settings->hideMetaAi());
    }

    void closeActionRoundTrip()
    {
        QSignalSpy spy(m_settings.get(), &Settings::closeActionChanged);
        m_settings->setCloseAction(CloseAction::Quit);
        QCOMPARE(m_settings->closeAction(), CloseAction::Quit);
        QCOMPARE(spy.count(), 1);
        m_settings->setCloseAction(CloseAction::Quit);
        QCOMPARE(spy.count(), 1);
    }

    void timeZoneRoundTripAndSignal()
    {
        QSignalSpy spy(m_settings.get(), &Settings::timeZoneChanged);
        QCOMPARE(m_settings->timeZone(), QString());

        m_settings->setTimeZone(u"  America/Edmonton  "_s);
        QCOMPARE(m_settings->timeZone(), u"America/Edmonton"_s); // trimmed
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.first().first().toString(), u"America/Edmonton"_s);

        m_settings->setTimeZone(u"America/Edmonton"_s); // same value: no signal
        QCOMPARE(spy.count(), 1);

        m_settings->setTimeZone(QString()); // back to system
        QCOMPARE(m_settings->timeZone(), QString());
        QCOMPARE(spy.count(), 2);
    }

    void persistsAcrossInstances()
    {
        const QString path = m_settings->fileName();
        m_settings->setZoomFactor(2.0);
        m_settings->setTheme(Theme::Light);
        m_settings->setCustomCss(u"/tmp/theme.css"_s);
        m_settings->setCloseAction(CloseAction::Quit);
        m_settings->setWindowGeometry(QByteArrayLiteral("geom"));
        m_settings->setSettingsDialogGeometry(QByteArrayLiteral("dlg"));
        m_settings.reset();

        Settings reloaded(path);
        QCOMPARE(reloaded.zoomFactor(), 2.0);
        QCOMPARE(reloaded.theme(), Theme::Light);
        QCOMPARE(reloaded.customCss(), u"/tmp/theme.css"_s);
        QCOMPARE(reloaded.closeAction(), CloseAction::Quit);
        QCOMPARE(reloaded.windowGeometry(), QByteArrayLiteral("geom"));
        QCOMPARE(reloaded.settingsDialogGeometry(), QByteArrayLiteral("dlg"));
    }

    void interfaceLanguageAndAutostartPersist()
    {
        // Regression for #171: these once used the reserved "general" INI group,
        // which serialises to a malformed [%General] section that fails to read
        // back — so the choice reset to the default on the next launch.
        const QString path = m_settings->fileName();
        m_settings->setInterfaceLanguage(u"fr"_s);
        m_settings->setAutostart(true);
        QCOMPARE(m_settings->interfaceLanguage(), u"fr"_s);
        QCOMPARE(m_settings->autostart(), true);
        m_settings.reset(); // destroy -> sync

        Settings reloaded(path);
        QCOMPARE(reloaded.interfaceLanguage(), u"fr"_s);
        QCOMPARE(reloaded.autostart(), true);

        // The values must land in a clean group, never the reserved [%General].
        QSettings raw(path, QSettings::IniFormat);
        QVERIFY(raw.childGroups().contains(u"app"_s));
        QVERIFY(!raw.childGroups().contains(u"%General"_s));
    }

    void garbageValuesFallBackToDefaults()
    {
        const QString path = m_settings->fileName();
        m_settings.reset();
        {
            QSettings raw(path, QSettings::IniFormat);
            raw.setValue(u"appearance/theme"_s, 999);
            raw.setValue(u"window/closeAction"_s, -5);
            raw.setValue(u"view/zoomFactor"_s, u"not a number"_s);
        }
        Settings reloaded(path);
        QCOMPARE(reloaded.theme(), Theme::System);
        QCOMPARE(reloaded.closeAction(), CloseAction::MinimizeToTray);
        QCOMPARE(reloaded.zoomFactor(), 0.25); // toDouble() → 0 → clamped to min
    }

    void lockIdleMinutesClampsHugeStoredValue()
    {
        // A corrupted/hand-edited value must not overflow minutes * 60 * 1000.
        const QString path = m_settings->fileName();
        m_settings.reset();
        {
            QSettings raw(path, QSettings::IniFormat);
            raw.setValue(u"lock/idleMinutes"_s, 999999999);
        }
        Settings reloaded(path);
        QVERIFY(reloaded.lockIdleMinutes() >= 0);
        QVERIFY(reloaded.lockIdleMinutes() <= 1440);
    }

    void resetToDefaultsKeepsLockConfiguration()
    {
        using whatsie::core::makePasscode;
        m_settings->setPasscode(makePasscode(u"1234"_s, 1000));
        m_settings->setLockOnStart(true);
        m_settings->setLockIdleMinutes(15);
        m_settings->setZoomFactor(2.0);

        m_settings->resetToDefaults();

        // Security config survives; everything else reverts.
        QVERIFY(m_settings->hasPasscode());
        QVERIFY(whatsie::core::verifyPasscode(u"1234"_s, m_settings->passcodeRecord()));
        QCOMPARE(m_settings->lockOnStart(), true);
        QCOMPARE(m_settings->lockIdleMinutes(), 15);
        QCOMPARE(m_settings->zoomFactor(), 1.0);
    }

private:
    std::unique_ptr<QTemporaryDir> m_dir;
    std::unique_ptr<Settings> m_settings;
};

QTEST_GUILESS_MAIN(TestSettings)
#include "tst_settings.moc"
