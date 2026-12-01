#pragma once

#include <chrono>

// Decides when to reload WhatsApp Web after the connection drops (FEATURES S13,
// S14). Pure: time is injected so it can be unit-tested. Reloads only — never
// wipes data (contrast with whatsie's destructive watchdog, LESSONS A6).
//
// Model: the page reports connected/disconnected. While disconnected past a
// grace period the watchdog asks for a reload, `maxReloads` times at the fast
// `cooldown` cadence, then indefinitely at the slower `slowRetry` cadence so a
// long outage still recovers on its own; a reconnect ends the episode. A
// network-came-back signal (S14) forces one more fast attempt. The slow tail
// matters because the network-return signal is unreliable on some Linux stacks
// (Wayland / Flatpak), so recovery must not depend on it alone (#370).
namespace whatsie::core {

class ConnectionWatchdogPolicy
{
public:
    using ms = std::chrono::milliseconds;

    ConnectionWatchdogPolicy(ms grace = std::chrono::seconds(20), int maxReloads = 3,
                             ms cooldown = std::chrono::seconds(15),
                             ms slowRetry = std::chrono::seconds(60));

    /// The page's connection state changed (from the injected watchdog script).
    void setConnected(bool connected, ms now);
    /// WhatsApp Web itself finished loading: the network reached it, so the link
    /// is treated as up without waiting for the page to say so. The page's "up"
    /// report can go missing (its socket may open before our bridge is ready, or
    /// not be opened from the page at all), and waiting for it reloaded a working
    /// page forever (#423). Unlike a reported reconnect this keeps the reload
    /// count and cooldown for a while, so a page that loads but drops again
    /// straight away is retried at the slow cadence, not in a tight loop.
    void pageLoaded(ms now);
    /// Reachability returned (QNetworkInformation): allow one more reload even
    /// if the cap was hit, since the cause may now be gone.
    void networkReturned(ms now);

    /// Should a reload happen at time `now`? Call on a timer while disconnected.
    [[nodiscard]] bool shouldReload(ms now) const;
    /// Record that a reload was issued (restarts the grace/cooldown).
    void noteReload(ms now);

    [[nodiscard]] bool isConnected() const { return m_connected; }
    [[nodiscard]] int reloadsThisEpisode() const { return m_reloads; }

private:
    ms m_grace;
    int m_maxReloads;
    ms m_cooldown;
    ms m_slowRetry;

    bool m_connected = true;
    ms m_downSince{-1}; // -1 = not down
    ms m_lastReload{-1};
    ms m_loadedAt{-1}; // -1 = not brought up by a page load
    int m_reloads = 0;
};

} // namespace whatsie::core
