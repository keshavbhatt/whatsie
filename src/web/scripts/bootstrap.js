// name:     bootstrap
// purpose:  create window.__whatsie (config + error reporting) and connect the
//           QWebChannel bridge; every other script relies on this object.
// depends:  qt.webChannelTransport (QWebChannel), nothing from WhatsApp Web
// verified: 2026-08-27 against WhatsApp Web 2.3000.x
// on-fail:  no-op; reports and whenBridge() callbacks are queued until the
//           bridge is ready
//
// The C++ side prepends `window.__whatsieConfig = {...};` and qwebchannel.js
// to this file, so `QWebChannel` and the config exist when it runs.
(function () {
    'use strict';
    if (window.__whatsie) {
        return;
    }
    var pending = [];
    var waiting = [];
    var api = {
        config: window.__whatsieConfig || {},
        bridge: null,
        report: function (name, error) {
            var message = error && error.message ? error.message : String(error);
            if (api.bridge) {
                api.bridge.scriptFailed(name, message);
            } else {
                pending.push([name, message]);
            }
        },
        log: function (message) {
            if (api.bridge) {
                api.bridge.log(String(message));
            }
        },
        // Run fn(bridge) now, or as soon as the bridge connects. The channel
        // connects asynchronously, so a script that has something to tell C++
        // early must not drop it just because the bridge is not there yet (#423).
        whenBridge: function (fn) {
            if (api.bridge) {
                fn(api.bridge);
            } else {
                waiting.push(fn);
            }
        }
    };
    window.__whatsie = api;
    function connect() {
        if (typeof QWebChannel !== 'function' || !window.qt || !window.qt.webChannelTransport) {
            return false;
        }
        new QWebChannel(window.qt.webChannelTransport, function (channel) {
            api.bridge = channel.objects.bridge || null;
            if (!api.bridge) {
                return;
            }
            pending.forEach(function (p) { api.bridge.scriptFailed(p[0], p[1]); });
            pending = [];
            var queued = waiting;
            waiting = [];
            queued.forEach(function (fn) {
                try { fn(api.bridge); } catch (e) { api.report('bootstrap', e); }
            });
        });
        return true;
    }
    try {
        if (!connect()) {
            // The transport is normally there at document creation. If it is
            // late, keep looking for a while instead of staying deaf for the
            // whole life of the page.
            var tries = 0;
            var timer = setInterval(function () {
                var done = false;
                try { done = connect(); } catch (e) { done = true; }
                if (done || ++tries >= 150) {
                    clearInterval(timer);
                }
            }, 200);
        }
    } catch (e) {
        pending.push(['bootstrap', e && e.message ? e.message : String(e)]);
    }
})();
