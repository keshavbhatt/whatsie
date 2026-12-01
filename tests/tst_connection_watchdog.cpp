#include "core/connection_watchdog_policy.h"

#include <QTest>

using namespace std::chrono_literals;
using whatsie::core::ConnectionWatchdogPolicy;

class TestConnectionWatchdog : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void noReloadWhileConnected()
    {
        ConnectionWatchdogPolicy p(20s, 3, 15s);
        QVERIFY(p.isConnected());
        QVERIFY(!p.shouldReload(0ms));
        QVERIFY(!p.shouldReload(1h));
    }

    void reloadsAfterGraceThenRespectsCooldownAndCap()
    {
        ConnectionWatchdogPolicy p(20s, 2, 15s);
        p.setConnected(false, 0ms);
        QVERIFY(!p.shouldReload(10s)); // within grace
        QVERIFY(p.shouldReload(20s));  // grace elapsed
        p.noteReload(20s);
        QVERIFY(!p.shouldReload(25s)); // cooldown + new grace
        QVERIFY(!p.shouldReload(35s)); // still within grace after reload
        QVERIFY(p.shouldReload(40s));  // 20s after the reload
        p.noteReload(40s);
        QCOMPARE(p.reloadsThisEpisode(), 2);
        QVERIFY(!p.shouldReload(70s)); // cap reached
    }

    void slowRetryContinuesAfterCap()
    {
        // After the fast cap the watchdog does not give up: it keeps retrying at
        // the slower slowRetry cadence, indefinitely, so a long outage recovers
        // once the link returns even without a network-return signal (#370).
        ConnectionWatchdogPolicy p(20s, 2, 15s, 60s);
        p.setConnected(false, 0ms);
        p.noteReload(20s); // attempt 1
        p.noteReload(40s); // attempt 2 -> fast cap reached
        QCOMPARE(p.reloadsThisEpisode(), 2);
        QVERIFY(!p.shouldReload(70s));  // 30s after last reload: within slowRetry
        QVERIFY(p.shouldReload(100s));  // 60s after last reload: slow retry due
        p.noteReload(100s);
        QVERIFY(!p.shouldReload(130s)); // within the next slow window
        QVERIFY(p.shouldReload(160s));  // and again, never permanently stops
    }

    void reconnectEndsEpisode()
    {
        ConnectionWatchdogPolicy p(20s, 2, 15s);
        p.setConnected(false, 0ms);
        p.noteReload(20s);
        p.noteReload(40s);
        QVERIFY(!p.shouldReload(70s)); // capped
        p.setConnected(true, 80s);     // reconnected
        QVERIFY(p.isConnected());
        p.setConnected(false, 100s); // fresh episode
        QCOMPARE(p.reloadsThisEpisode(), 0);
        QVERIFY(p.shouldReload(120s));
    }

    // Issue #423: the page's "up" report can go missing. A reload that loads
    // WhatsApp must end the reloading on its own.
    void pageLoadEndsTheReloadingWithoutAnUpReport()
    {
        ConnectionWatchdogPolicy p(20s, 3, 15s, 60s);
        p.setConnected(false, 0ms);
        QVERIFY(p.shouldReload(20s));
        p.noteReload(20s);
        p.pageLoaded(23s);
        QVERIFY(p.isConnected());
        QVERIFY(!p.shouldReload(43s));
        QVERIFY(!p.shouldReload(1h)); // never again while nothing reports "down"
    }

    void dropRightAfterPageLoadContinuesTheEpisode()
    {
        // A page that loads but loses the link again at once is not a fresh
        // episode: the reload count and cooldown carry over, so it ends up on
        // the slow cadence instead of reloading every grace period.
        ConnectionWatchdogPolicy p(20s, 2, 15s, 60s);
        p.setConnected(false, 0ms);
        p.noteReload(20s);
        p.pageLoaded(22s);
        p.setConnected(false, 25s);
        QCOMPARE(p.reloadsThisEpisode(), 1);
        QVERIFY(!p.shouldReload(40s)); // grace since the new drop
        QVERIFY(p.shouldReload(45s));
        p.noteReload(45s); // fast cap reached
        p.pageLoaded(47s);
        p.setConnected(false, 50s);
        QCOMPARE(p.reloadsThisEpisode(), 2);
        QVERIFY(!p.shouldReload(75s)); // grace over, but inside the slow window
        QVERIFY(p.shouldReload(105s));
    }

    void dropLongAfterPageLoadIsAFreshEpisode()
    {
        ConnectionWatchdogPolicy p(20s, 2, 15s, 60s);
        p.setConnected(false, 0ms);
        p.noteReload(20s);
        p.noteReload(40s);
        p.pageLoaded(42s);
        p.setConnected(false, 42s + 60s); // stayed up for a slow-retry window
        QCOMPARE(p.reloadsThisEpisode(), 0);
        QVERIFY(p.shouldReload(42s + 80s));
    }

    void pageLoadWhileConnectedChangesNothing()
    {
        ConnectionWatchdogPolicy p(20s, 2, 15s, 60s);
        p.pageLoaded(5s);
        p.setConnected(false, 10s);
        QCOMPARE(p.reloadsThisEpisode(), 0);
        QVERIFY(p.shouldReload(30s));
    }

    void networkReturnGrantsAnotherAttemptAfterCap()
    {
        ConnectionWatchdogPolicy p(20s, 1, 15s);
        p.setConnected(false, 0ms);
        QVERIFY(p.shouldReload(20s));
        p.noteReload(20s);
        QVERIFY(!p.shouldReload(60s)); // cap = 1 reached
        p.networkReturned(100s);
        QVERIFY(p.shouldReload(100s)); // fresh chance on network return
    }

    void networkReturnIgnoredWhenConnected()
    {
        ConnectionWatchdogPolicy p;
        p.networkReturned(10s);
        QVERIFY(!p.shouldReload(1h));
    }

    void flappingNetworkReturnRespectsCooldown()
    {
        // A link that reports Online repeatedly must not reload on every edge —
        // the cooldown bounds it to one reload per cooldown window.
        ConnectionWatchdogPolicy p(20s, 3, 15s);
        p.setConnected(false, 0ms);
        p.networkReturned(20s);
        QVERIFY(p.shouldReload(20s));
        p.noteReload(20s);
        p.networkReturned(22s);        // flap Online again, 2s later
        QVERIFY(!p.shouldReload(22s));  // still within the 15s cooldown
        p.networkReturned(40s);        // flap Online after the cooldown
        QVERIFY(p.shouldReload(40s));   // now eligible again
    }
};

QTEST_GUILESS_MAIN(TestConnectionWatchdog)
#include "tst_connection_watchdog.moc"
