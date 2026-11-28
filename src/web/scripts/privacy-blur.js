// name:     privacy-blur
// purpose:  blur message text and media until hovered, for over-the-shoulder
//           privacy (FEATURES A8). Level comes from window.__whatsie.config and
//           can be changed live via window.__whatsieSetBlur(level).
// depends:  own <style>; structural anchors #pane-side, #main and ARIA roles
//           (role=row/gridcell) plus data-testid anchors (cell-frame-title,
//           cell-frame-secondary) — WhatsApp's own class names are compiler-
//           generated and change every deploy, so we never key off them
// verified: 2026-11-28 against current WhatsApp Web. WhatsApp replaced the
//           sidebar's role="listitem" rows with role="row"/"gridcell" inside
//           a role="grid" (#pane-side [role="listitem"] now matches ZERO
//           elements — this is why the sidebar stopped blurring, #416).
//           Name and preview text now live in [data-testid="cell-frame-
//           title"]/[data-testid="cell-frame-secondary"] respectively, so we
//           scope to those instead of a bare span[dir] (which would also
//           catch the "you-label"/other spans). Verified live against a real
//           logged-in WhatsApp Web session via QtWebEngine remote debugging
//           (CDP): old selector matched 0 sidebar elements, new one matched
//           18 names / 27 previews / 22 avatars.
// on-fail:  no-op
(function () {
    'use strict';
    var api = window.__whatsie || {};
    var STYLE_ID = 'whatsie-privacy-blur';
    function radius(level) {
        return level <= 0 ? 0 : (level === 1 ? 3 : (level === 2 ? 6 : 10));
    }
    function apply(level) {
        try {
            var el = document.getElementById(STYLE_ID);
            if (level <= 0) {
                if (el) { el.remove(); }
                return;
            }
            if (!el) {
                el = document.createElement('style');
                el.id = STYLE_ID;
                (document.head || document.documentElement).appendChild(el);
            }
            var b = radius(level) + 'px';
            el.textContent =
                '#pane-side [role="row"] [data-testid="cell-frame-title"] span[dir],' +
                '#pane-side [role="row"] [data-testid="cell-frame-secondary"] span[dir],' +
                '#pane-side [role="row"] img,' +
                '#main [role="row"],' +
                '#main img,#main video{filter:blur(' + b + ');transition:filter .12s ease}' +
                '#pane-side [role="row"]:hover [data-testid="cell-frame-title"] span[dir],' +
                '#pane-side [role="row"]:hover [data-testid="cell-frame-secondary"] span[dir],' +
                '#pane-side [role="row"]:hover img,' +
                '#main [role="row"]:hover,' +
                '#main img:hover,#main video:hover{filter:none}';
        } catch (e) {
            api.report && api.report('privacy-blur', e);
        }
    }
    window.__whatsieSetBlur = apply;
    var level = (api.config && api.config.blurLevel) || 0;
    if (document.readyState === 'loading') {
        document.addEventListener('DOMContentLoaded', function () { apply(level); });
    } else {
        apply(level);
    }
})();
