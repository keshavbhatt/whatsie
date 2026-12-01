// name:     hide-meta-ai
// purpose:  hide WhatsApp's "Meta AI" entry in the left nav rail (with the
//           divider above it) and the "Ask Meta AI" tile on the start screen.
//           WhatsApp Web has no setting to turn them off.
// depends:  the rail's <button> entries, found by shape as in nav-settings.js:
//           the Meta AI entry is the rail button that shows an <img> but is not
//           the bottom-most entry (that one is the profile avatar, also an
//           <img>). No obfuscated classes and no localised labels. The tile
//           is the child of the start screen's action-tile group
//           (data-testid "intro-panel-empty-state-action-tile-group") whose
//           icon <svg> is titled with the Meta AI logo's icon name.
// verified: 2026-11-28 against a live WhatsApp Web session (rail entry,
//           divider and start-screen tile)
// on-fail:  no-op; the entry simply stays visible
// config:   off by default. window.__whatsie.config.hideMetaAi (Settings > Appearance,
//           "Hide the Meta AI button"); window.__whatsieSetHideMetaAi(on)
//           switches it live.
(function () {
    'use strict';
    var api = window.__whatsie || {};
    var enabled = !!(api.config && api.config.hideMetaAi === true);
    var ATTR = 'data-whatsie-hidden';
    var STYLE_ID = 'whatsie-hide-meta-ai';
    // Same limits nav-settings.js uses for a rail entry: an entry is small, so a
    // large wrapper means we climbed into some other container.
    var MAX_W = 72;
    var MAX_H = 120;
    var TILE_GROUP = '[data-testid="intro-panel-empty-state-action-tile-group"]';
    var META_ICON = /logo-meta-ai/i;
    var OVERLAY = '[role="dialog"],[aria-modal="true"],[data-animate-modal-popup],'
        + '[data-animate-modal-backdrop],[data-animate-media-viewer],'
        + '[data-testid="drawer-fullscreen"],[data-testid="media-viewer-modal"]';

    function ensureStyle() {
        if (document.getElementById(STYLE_ID)) { return; }
        var el = document.createElement('style');
        el.id = STYLE_ID;
        el.textContent = '[' + ATTR + '="meta-ai"]{display:none!important}';
        (document.head || document.documentElement).appendChild(el);
    }
    function railButtons() {
        return Array.prototype.slice.call(document.querySelectorAll('button')).filter(function (b) {
            if (b.closest(OVERLAY) || b.closest('[id^="whatsie-"]')) { return false; }
            var r = b.getBoundingClientRect();
            return r.width > 0 && r.width <= MAX_W && r.left < 80;
        });
    }
    // The persistent rail is a stack of icon (svg, no img) buttons near the top.
    function mainRailPresent(rail) {
        var n = 0;
        for (var i = 0; i < rail.length; i++) {
            var b = rail[i];
            if (b.getBoundingClientRect().top < 320 && b.querySelector('svg') && !b.querySelector('img')) {
                n++;
            }
        }
        return n >= 3;
    }
    // Climb from `node` until its parent also contains `other`: the level at
    // which rail entries are siblings.
    function wrapperSharedWith(node, other) {
        while (node.parentElement) {
            if (node.parentElement.contains(other)) { return node; }
            node = node.parentElement;
        }
        return null;
    }
    function showAll() {
        var hidden = document.querySelectorAll('[' + ATTR + '="meta-ai"]');
        for (var i = 0; i < hidden.length; i++) { hidden[i].removeAttribute(ATTR); }
    }
    // The "Ask Meta AI" tile among the start screen's quick actions.
    function hideTile() {
        var group = document.querySelector(TILE_GROUP);
        if (!group) { return; }
        for (var c = group.firstElementChild; c; c = c.nextElementSibling) {
            var title = c.querySelector('svg title');
            if (title && META_ICON.test(title.textContent) && !c.hasAttribute(ATTR)) {
                ensureStyle();
                c.setAttribute(ATTR, 'meta-ai');
            }
        }
    }
    function tick() {
        if (!enabled) { return; }
        try { hideTile(); } catch (e) { api.report && api.report('hide-meta-ai', e); }
        try {
            var rail = railButtons();
            rail.sort(function (a, b) { return a.getBoundingClientRect().top - b.getBoundingClientRect().top; });
            if (!mainRailPresent(rail)) { return; }
            var last = rail[rail.length - 1]; // the profile avatar (or its placeholder)
            for (var i = 0; i < rail.length - 1; i++) {
                var b = rail[i];
                if (!b.querySelector('img')) { continue; }
                // Hide the whole rail entry so no gap is left. Fall back to the
                // button itself if the entry's wrapper looks too big to be one.
                var other = rail[i === 0 ? 1 : i - 1];
                var entry = other ? wrapperSharedWith(b, other) : null;
                var target = b;
                var alone = entry && rail.filter(function (x) { return entry.contains(x); }).length === 1;
                if (alone) {
                    var box = entry.getBoundingClientRect();
                    if (box.width <= MAX_W && box.height <= MAX_H) { target = entry; }
                }
                ensureStyle();
                target.setAttribute(ATTR, 'meta-ai');
                // The divider above the entry only separates it from the rest
                // of the group; hide it too when the entry closes the group.
                var prev = target.previousElementSibling;
                if (target === entry && prev && prev.tagName === 'HR' && !target.nextElementSibling) {
                    prev.setAttribute(ATTR, 'meta-ai');
                }
            }
        } catch (e) {
            api.report && api.report('hide-meta-ai', e);
        }
    }
    // WhatsApp rebuilds the rail at times; re-check once a second, as
    // nav-settings.js does.
    function start() {
        tick();
        setInterval(tick, 1000);
    }
    window.__whatsieSetHideMetaAi = function (on) {
        enabled = !!on;
        if (enabled) { tick(); } else { showAll(); }
    };
    if (document.readyState === 'loading') {
        document.addEventListener('DOMContentLoaded', start);
    } else {
        start();
    }
})();
