// Sound sticker creation pipeline + add-sticker interception tests.

#include "web/script_bundle.h"
#include "web/web_page.h"

#include <QJSEngine>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTest>
#include <QWebEnginePage>
#include <QWebEngineProfile>
#include <QWebEngineView>

using namespace Qt::StringLiterals;
using namespace whatsie::web;

namespace {

QVariant runJs(QWebEnginePage* page, const QString& js)
{
    QVariant out;
    bool done = false;
    page->runJavaScript(js, [&](const QVariant& v) {
        out = v;
        done = true;
    });
    if (!QTest::qWaitFor([&] { return done; }, 5000)) {
        return u"<timeout>"_s;
    }
    return out;
}

class CapturingPage : public QWebEnginePage
{
public:
    explicit CapturingPage(QWebEngineProfile* profile, QObject* parent = nullptr)
        : QWebEnginePage(profile, parent)
    {}

    QList<QStringList> capturedMimeTypes;

protected:
    QStringList chooseFiles(FileSelectionMode mode, const QStringList& oldFiles,
                            const QStringList& acceptedMimeTypes) override
    {
        Q_UNUSED(mode)
        Q_UNUSED(oldFiles)
        capturedMimeTypes.append(acceptedMimeTypes);
        return {};
    }
};

void setupJsStubs(QJSEngine& engine)
{
    const QJSValue stubs = engine.evaluate(uR"(
        var window = this;
        var document = {
            addEventListener: function () {},
            querySelector: function () { return null; },
            getElementById: function () { return null; }
        };
        window.addEventListener = function () {};
        window.setTimeout = function () { return 1; };
        window.clearTimeout = function () {};
        window.__whatsie = { report: function () {}, config: {} };
    )"_s);
    QVERIFY2(!stubs.isError(), qPrintable(stubs.toString()));

    const QString resource = u":/scripts/sound-sticker.js"_s;
    const QJSValue loaded = engine.evaluate(ScriptBundle::readResource(resource), resource);
    QVERIFY2(!loaded.isError(), qPrintable(loaded.toString()));
}

constexpr auto kStickerPickerFixture =
    "<!doctype html><html><head><style>\n"
    "body { margin: 0; }\n"
    "button { position: fixed; left: 10px; width: 140px; height: 48px; }\n"
    "#create-btn { top: 10px; }\n"
    "#media-btn { top: 70px; }\n"
    "#side #avatar-btn { top: 130px; }\n"
    "</style></head><body>\n"
    "<div id=\"side\">\n"
    "  <button id=\"avatar-btn\" type=\"button\">Change photo</button>\n"
    "  <input id=\"avatar-in\" type=\"file\" accept=\"image/jpeg,image/png\" hidden>\n"
    "</div>\n"
    "<div id=\"main\">\n"
    "  <button id=\"create-btn\" type=\"button\" aria-label=\"Create sticker\">Create</button>\n"
    "  <input id=\"sticker-in\" type=\"file\" accept=\"image/gif,image/jpeg,image/png,image/webp\" hidden>\n"
    "  <button id=\"media-btn\" type=\"button\">Photos &amp; videos</button>\n"
    "  <input id=\"media-in\" type=\"file\" accept=\"image/*,video/mp4\" hidden>\n"
    "</div>\n"
    "<script>\n"
    "window.__nativeStickerChanges = [];\n"
    "document.getElementById('sticker-in').addEventListener('change', function (ev) {\n"
    "    var f = ev.target.files && ev.target.files[0];\n"
    "    window.__nativeStickerChanges.push(f ? f.name : '');\n"
    "});\n"
    "document.getElementById('create-btn').addEventListener('click', function () {\n"
    "    document.getElementById('sticker-in').click();\n"
    "});\n"
    "document.getElementById('media-btn').addEventListener('click', function () {\n"
    "    document.getElementById('media-in').click();\n"
    "});\n"
    "document.getElementById('avatar-btn').addEventListener('click', function () {\n"
    "    document.getElementById('avatar-in').click();\n"
    "});\n"
    "</script>\n"
    "</body></html>";

} // namespace

class TestSoundSticker : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void webpMuxerBuildsValidAnimatedWebpWithExif()
    {
        QJSEngine engine;
        setupJsStubs(engine);

        const QJSValue res = engine.evaluate(uR"((function () {
            function makeStillVp8l(w, h) {
                var vp8l = new Uint8Array([0x2f, (w - 1) & 0xff, (((w - 1) >> 8) & 0x3f) | (((h - 1) & 0x03) << 6), ((h - 1) >> 2) & 0xff, 0x10, 0x00]);
                var buf = new Uint8Array(12 + 8 + vp8l.length);
                buf.set([0x52,0x49,0x46,0x46, 0,0,0,0, 0x57,0x45,0x42,0x50], 0);
                var dv = new DataView(buf.buffer);
                dv.setUint32(4, 4 + 8 + vp8l.length, true);
                buf.set([0x56,0x50,0x38,0x4c], 12);
                dv.setUint32(16, vp8l.length, true);
                buf.set(vp8l, 20);
                return buf;
            }
            var f1 = makeStillVp8l(512, 512);
            var f2 = makeStillVp8l(512, 512);
            var out = window.__whatsieSoundSticker.muxAnimatedWebp(
                [{ webpBytes: f1, durationMs: 100 }, { webpBytes: f2, durationMs: 120 }],
                { width: 512, height: 512, loopCount: 0, exif: { packId: 'p1', packName: 'Whatsie Stickers', publisher: 'Whatsie', emojis: ['🔊'] } }
            );
            var chunks = [];
            var off = 12;
            var dv = new DataView(out.buffer, out.byteOffset, out.byteLength);
            var exifJson = '';
            while (off + 8 <= out.length) {
                var cc = String.fromCharCode(out[off], out[off+1], out[off+2], out[off+3]);
                var sz = dv.getUint32(off + 4, true);
                chunks.push(cc);
                if (cc === 'EXIF') {
                    var bytes = out.subarray(off + 8 + 22, off + 8 + sz);
                    for (var i = 0; i < bytes.length; i++) exifJson += String.fromCharCode(bytes[i]);
                }
                off += 8 + sz + (sz % 2);
            }
            return JSON.stringify({
                animated: window.__whatsieSoundSticker.isAnimatedWebpBytes(out),
                vp8xFlags: out[20],
                chunks: chunks,
                exif: JSON.parse(exifJson)
            });
        })())"_s);
        QVERIFY2(!res.isError(), qPrintable(res.toString()));
        const QJsonObject obj = QJsonDocument::fromJson(res.toString().toUtf8()).object();
        QCOMPARE(obj.value(u"animated"_s).toBool(), true);
        QCOMPARE(obj.value(u"vp8xFlags"_s).toInt(), 0x02 | 0x08 | 0x10);
        const QVariantList chunks = obj.value(u"chunks"_s).toArray().toVariantList();
        QCOMPARE(chunks, (QVariantList{u"VP8X"_s, u"ANIM"_s, u"ANMF"_s, u"ANMF"_s, u"EXIF"_s}));
        const QJsonObject exif = obj.value(u"exif"_s).toObject();
        QCOMPARE(exif.value(u"sticker-pack-publisher"_s).toString(), u"Whatsie"_s);
        QCOMPARE(exif.value(u"animated-sticker-pack"_s).toInt(), 1);
    }

    void oggOpusRemuxerConvertsWebmToValidOggPages()
    {
        QJSEngine engine;
        setupJsStubs(engine);

        const QJSValue res = engine.evaluate(uR"((function () {
            function elem(idBytes, body) {
                var sz = body.length;
                var hdr;
                if (sz < 127) {
                    hdr = [sz | 0x80];
                } else {
                    hdr = [((sz >> 8) & 0x3f) | 0x40, sz & 0xff];
                }
                var out = new Uint8Array(idBytes.length + hdr.length + sz);
                out.set(idBytes, 0);
                out.set(hdr, idBytes.length);
                out.set(body, idBytes.length + hdr.length);
                return out;
            }
            function cat(arr) {
                var total = 0;
                for (var i = 0; i < arr.length; i++) total += arr[i].length;
                var out = new Uint8Array(total);
                var off = 0;
                for (var j = 0; j < arr.length; j++) { out.set(arr[j], off); off += arr[j].length; }
                return out;
            }
            var opusHead = new Uint8Array(19);
            'OpusHead'.split('').forEach(function (c, i) { opusHead[i] = c.charCodeAt(0); });
            opusHead[8] = 1; opusHead[9] = 1;
            new DataView(opusHead.buffer).setUint16(10, 312, true);
            new DataView(opusHead.buffer).setUint32(12, 48000, true);

            var trackEntry = elem([0xae], cat([
                elem([0xd7], new Uint8Array([1])),
                elem([0x86], new Uint8Array([0x41,0x5f,0x4f,0x50,0x55,0x53])),
                elem([0x63,0xa2], opusHead)
            ]));
            var tracks = elem([0x16,0x54,0xae,0x6b], trackEntry);
            var pkt = new Uint8Array([0xf8, 0x01, 0x02, 0x03]); // 20ms mono @ 48kHz = 960 samples
            var sb1 = elem([0xa3], cat([new Uint8Array([0x81, 0x00, 0x00, 0x00]), pkt]));
            var sb2 = elem([0xa3], cat([new Uint8Array([0x81, 0x00, 0x14, 0x00]), pkt]));
            var cluster = elem([0x1f,0x43,0xb6,0x75], cat([sb1, sb2]));
            var seg = elem([0x18,0x53,0x80,0x67], cat([tracks, cluster]));
            var ebml = elem([0x1a,0x45,0xdf,0xa3], new Uint8Array([0x42,0x86,0x81,0x01]));
            var webm = cat([ebml, seg]);

            var ogg = window.__whatsieSoundSticker.remuxWebmOpusToOgg(webm);
            if (!ogg) return JSON.stringify({ ok: false });

            var pages = [];
            var off = 0;
            while (off < ogg.length) {
                var dv = new DataView(ogg.buffer, ogg.byteOffset + off, ogg.length - off);
                var segCount = ogg[off + 26];
                var bodyLen = 0;
                for (var s = 0; s < segCount; s++) bodyLen += ogg[off + 27 + s];
                var pageLen = 27 + segCount + bodyLen;
                var pageSlice = ogg.subarray(off, off + pageLen);
                var embeddedCrc = dv.getUint32(22, true);
                var computedCrc = window.__whatsieSoundSticker.oggCrc32(pageSlice);
                var granLo = dv.getUint32(6, true);
                pages.push({
                    magic: String.fromCharCode(ogg[off], ogg[off+1], ogg[off+2], ogg[off+3]),
                    headerType: ogg[off + 5],
                    granuleLo: granLo,
                    crcMatch: embeddedCrc === computedCrc
                });
                off += pageLen;
            }
            return JSON.stringify({ ok: true, pages: pages });
        })())"_s);
        QVERIFY2(!res.isError(), qPrintable(res.toString()));
        const QJsonObject obj = QJsonDocument::fromJson(res.toString().toUtf8()).object();
        QVERIFY(obj.value(u"ok"_s).toBool());
        const QJsonArray pages = obj.value(u"pages"_s).toArray();
        QCOMPARE(pages.size(), 3);
        QCOMPARE(pages[0].toObject().value(u"magic"_s).toString(), u"OggS"_s);
        QCOMPARE(pages[0].toObject().value(u"headerType"_s).toInt(), 0x02);
        QCOMPARE(pages[0].toObject().value(u"crcMatch"_s).toBool(), true);
        QCOMPARE(pages[1].toObject().value(u"crcMatch"_s).toBool(), true);
        QCOMPARE(pages[2].toObject().value(u"headerType"_s).toInt(), 0x04);
        QCOMPARE(pages[2].toObject().value(u"granuleLo"_s).toInt(), 312 + 960 * 2);
        QCOMPARE(pages[2].toObject().value(u"crcMatch"_s).toBool(), true);
    }

    void audioStickerProtoHelpersWrapAndUnwrap()
    {
        QJSEngine engine;
        setupJsStubs(engine);

        const QJSValue res = engine.evaluate(uR"((function () {
            var ss = window.__whatsieSoundSticker;
            var mod = {
                MessageSpec: { internalSpec: { stickerPayload: [26, 0], soundStickerMsg: [134, 0, { internalSpec: { innerPayload: [1, 0] } }] } },
                Message$StickerMessageSpec: { internalSpec: { premiumFlag: [24, 0], emojiStr: [25, 0], embeddedAudio: [26, 0] } }
            };
            var fields = ss.inspectE2ESpecFieldNames(mod);
            var model = ss.buildNativeStickerAudioModel({
                directPath: '/v/t62.7114-24/123',
                url: 'https://mmg.whatsapp.net/v/123',
                mediaKey: 'mk==',
                mediaKeyTimestamp: 1796309510999,
                filehash: 'fh==',
                encFilehash: 'efh==',
                size: 4096,
                durationSec: 3.6
            });
            var missingThrew = false;
            try { ss.buildNativeStickerAudioModel({ directPath: '', url: '', mediaKey: '', filehash: '', encFilehash: '', size: 1, durationSec: 1 }); }
            catch (e) { missingThrew = true; }

            var normAudio = ss.normalizeNestedAudioProto({ ptt: true, mimetype: 'audio/ogg', directPath: '/a' }, 0.2, 2048);
            var stdFields = ss.inspectE2ESpecFieldNames(null);
            var proto = {
                deviceSentMessage: {
                    message: {
                        ephemeralMessage: {
                            message: { stickerMessage: { url: 'https://mmg.whatsapp.net/s' } }
                        }
                    }
                },
                messageContextInfo: { keep: 1 }
            };
            ss.wrapStickerProtoAsAudioSticker(proto, normAudio, stdFields, '🔊');
            var unwrapped = ss.unwrapAudioStickerProto(proto, stdFields.wrapperField, stdFields.innerMessageField);
            return JSON.stringify({
                fields: fields,
                model: model,
                missingThrew: missingThrew,
                hasPtt: 'ptt' in normAudio,
                normSeconds: normAudio.seconds,
                normMime: normAudio.mimetype,
                hasOuterSticker: 'stickerMessage' in proto.deviceSentMessage.message.ephemeralMessage.message,
                hasContextInfo: proto.messageContextInfo.keep === 1,
                unwrappedUrl: unwrapped && unwrapped.stickerMessage && unwrapped.stickerMessage.url,
                embeddedMime: unwrapped && unwrapped.stickerMessage && unwrapped.stickerMessage.audioMessage && unwrapped.stickerMessage.audioMessage.mimetype
            });
        })())"_s);
        QVERIFY2(!res.isError(), qPrintable(res.toString()));
        const QJsonObject obj = QJsonDocument::fromJson(res.toString().toUtf8()).object();
        QCOMPARE(obj.value(u"fields"_s).toObject().value(u"wrapperField"_s).toString(), u"soundStickerMsg"_s);
        QCOMPARE(obj.value(u"fields"_s).toObject().value(u"audioField"_s).toString(), u"embeddedAudio"_s);
        const QJsonObject model = obj.value(u"model"_s).toObject();
        QCOMPARE(model.keys().size(), 9);
        QCOMPARE(model.value(u"mediaKeyTimestamp"_s).toInt(), 1796309510);
        QCOMPARE(model.value(u"duration"_s).toInt(), 4);
        QCOMPARE(model.value(u"mimetype"_s).toString(), u"audio/ogg; codecs=opus"_s);
        QCOMPARE(obj.value(u"missingThrew"_s).toBool(), true);
        QCOMPARE(obj.value(u"hasPtt"_s).toBool(), false);
        QCOMPARE(obj.value(u"normSeconds"_s).toInt(), 1);
        QCOMPARE(obj.value(u"normMime"_s).toString(), u"audio/ogg; codecs=opus"_s);
        QCOMPARE(obj.value(u"hasOuterSticker"_s).toBool(), false);
        QCOMPARE(obj.value(u"hasContextInfo"_s).toBool(), true);
        QCOMPARE(obj.value(u"unwrappedUrl"_s).toString(), u"https://mmg.whatsapp.net/s"_s);
        QCOMPARE(obj.value(u"embeddedMime"_s).toString(), u"audio/ogg; codecs=opus"_s);
    }

    void createStickerControlDetection()
    {
        QJSEngine engine;
        setupJsStubs(engine);

        const QJSValue res = engine.evaluate(uR"((function () {
            var ss = window.__whatsieSoundSticker;
            return JSON.stringify({
                en: ss.isCreateStickerControl({ text: 'Create', hasSvg: true }),
                es: ss.isCreateStickerControl({ text: 'Crear', hasSvg: true }),
                pt: ss.isCreateStickerControl({ text: 'Criar', iconNames: ['wds-ic-plus'] }),
                aria: ss.isCreateStickerControl({ ariaLabel: 'New sticker' }),
                noSvg: ss.isCreateStickerControl({ text: 'Create', hasSvg: false }),
                group: ss.isCreateStickerControl({ ariaLabel: 'Create group', hasSvg: true }),
                attach: ss.isCreateStickerControl({ ariaLabel: 'Attach', iconNames: ['plus-rounded'] }),
                imgAcceptOk: ss.isImageOnlyAccept('image/gif,image/jpeg,image/png,image/webp'),
                imgAcceptMixed: ss.isImageOnlyAccept('image/*,video/mp4'),
                vidType: ss.isVideoFile({ name: 'a.dat', type: 'video/mp4' }),
                vidExt: ss.isVideoFile({ name: 'clip.webm', type: '' }),
                imgFile: ss.isVideoFile({ name: 'pic.png', type: 'image/png' }),
                audOgg: ss.isVideoFile({ name: 'voice.ogg', type: 'audio/ogg' })
            });
        })())"_s);
        QVERIFY2(!res.isError(), qPrintable(res.toString()));
        const QJsonObject obj = QJsonDocument::fromJson(res.toString().toUtf8()).object();
        QCOMPARE(obj.value(u"en"_s).toBool(), true);
        QCOMPARE(obj.value(u"es"_s).toBool(), true);
        QCOMPARE(obj.value(u"pt"_s).toBool(), true);
        QCOMPARE(obj.value(u"aria"_s).toBool(), true);
        QCOMPARE(obj.value(u"noSvg"_s).toBool(), false);
        QCOMPARE(obj.value(u"group"_s).toBool(), false);
        QCOMPARE(obj.value(u"attach"_s).toBool(), false);
        QCOMPARE(obj.value(u"imgAcceptOk"_s).toBool(), true);
        QCOMPARE(obj.value(u"imgAcceptMixed"_s).toBool(), false);
        QCOMPARE(obj.value(u"vidType"_s).toBool(), true);
        QCOMPARE(obj.value(u"vidExt"_s).toBool(), true);
        QCOMPARE(obj.value(u"imgFile"_s).toBool(), false);
        QCOMPARE(obj.value(u"audOgg"_s).toBool(), false);
    }

    void fileChooserWidensOnlyForStickerCreate()
    {
        QWebEngineProfile profile;
        ScriptBundle bundle(profile);
        bundle.installBootstrap({});

        QWebEngineView view;
        auto* page = new CapturingPage(&profile, &view);
        view.setPage(page);
        view.resize(400, 300);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        QSignalSpy loaded(page, &QWebEnginePage::loadFinished);
        page->setHtml(QString::fromUtf8(kStickerPickerFixture), QUrl(u"https://web.whatsapp.com/"_s));
        QVERIFY(loaded.wait(15000));
        QVERIFY(loaded.first().first().toBool());

        QWidget* target = view.focusProxy() != nullptr ? view.focusProxy() : &view;

        // 1. Clicking "+ Create" sticker button widens acceptedMimeTypes with video + marker.
        QTest::mouseClick(target, Qt::LeftButton, Qt::NoModifier, QPoint(60, 30));
        QTRY_COMPARE_WITH_TIMEOUT(page->capturedMimeTypes.size(), 1, 5000);
        const QStringList stickerMimes = page->capturedMimeTypes.takeFirst();
        QVERIFY(stickerMimes.contains(QString(kSoundStickerAcceptMarker)));
        QVERIFY(stickerMimes.contains(u"video/mp4"_s));
        QVERIFY(stickerMimes.contains(u"image/png"_s));

        // Original accept attribute is restored cleanly after the click.
        QTRY_COMPARE_WITH_TIMEOUT(
            runJs(page, u"document.getElementById('sticker-in').getAttribute('accept')"_s).toString(),
            u"image/gif,image/jpeg,image/png,image/webp"_s, 2000);

        // 2. Clicking "Photos & videos" must NOT inject the sticker marker.
        QTest::mouseClick(target, Qt::LeftButton, Qt::NoModifier, QPoint(60, 90));
        QTRY_COMPARE_WITH_TIMEOUT(page->capturedMimeTypes.size(), 1, 5000);
        const QStringList mediaMimes = page->capturedMimeTypes.takeFirst();
        QVERIFY(!mediaMimes.contains(QString(kSoundStickerAcceptMarker)));

        // 3. Clicking "#side" avatar upload must NOT inject the sticker marker.
        QTest::mouseClick(target, Qt::LeftButton, Qt::NoModifier, QPoint(60, 150));
        QTRY_COMPARE_WITH_TIMEOUT(page->capturedMimeTypes.size(), 1, 5000);
        const QStringList avatarMimes = page->capturedMimeTypes.takeFirst();
        QVERIFY(!avatarMimes.contains(QString(kSoundStickerAcceptMarker)));
        QVERIFY(!avatarMimes.contains(u"video/mp4"_s));
    }

    void videoSelectionInterceptsAndOpensModalWhileImagePassesThrough()
    {
        QWebEngineProfile profile;
        ScriptBundle bundle(profile);
        bundle.installBootstrap({});

        QWebEngineView view;
        auto* page = new QWebEnginePage(&profile, &view);
        view.setPage(page);
        view.resize(600, 500);
        view.show();

        QSignalSpy loaded(page, &QWebEnginePage::loadFinished);
        page->setHtml(QString::fromUtf8(kStickerPickerFixture), QUrl(u"https://web.whatsapp.com/"_s));
        QVERIFY(loaded.wait(15000));
        QVERIFY(loaded.first().first().toBool());

        // Image selection passes through to WhatsApp's own change listener without opening our modal.
        const QString imgOutcome = runJs(page, uR"((function () {
            var inp = document.getElementById('sticker-in');
            var dt = new DataTransfer();
            dt.items.add(new File([new Uint8Array([137,80,78,71])], 'photo.png', { type: 'image/png' }));
            inp.files = dt.files;
            inp.dispatchEvent(new Event('change', { bubbles: true }));
            return JSON.stringify({
                nativeChanges: window.__nativeStickerChanges,
                hasModal: Boolean(document.getElementById('whatsie-sound-sticker-modal'))
            });
        })())"_s)
                                       .toString();
        const QJsonObject imgObj = QJsonDocument::fromJson(imgOutcome.toUtf8()).object();
        QCOMPARE(imgObj.value(u"nativeChanges"_s).toArray().size(), 1);
        QCOMPARE(imgObj.value(u"nativeChanges"_s).toArray().first().toString(), u"photo.png"_s);
        QCOMPARE(imgObj.value(u"hasModal"_s).toBool(), false);

        // Video selection is intercepted: native listener does NOT run, and our modal opens.
        const QString vidOutcome = runJs(page, uR"((function () {
            var inp = document.getElementById('sticker-in');
            var dt = new DataTransfer();
            dt.items.add(new File([new Uint8Array([0,0,0,24])], 'clip.mp4', { type: 'video/mp4' }));
            inp.files = dt.files;
            inp.dispatchEvent(new Event('change', { bubbles: true }));
            return JSON.stringify({
                nativeChanges: window.__nativeStickerChanges,
                hasModal: Boolean(document.getElementById('whatsie-sound-sticker-modal')),
                inpValue: inp.value
            });
        })())"_s)
                                       .toString();
        const QJsonObject vidObj = QJsonDocument::fromJson(vidOutcome.toUtf8()).object();
        QCOMPARE(vidObj.value(u"nativeChanges"_s).toArray().size(), 1);
        QCOMPARE(vidObj.value(u"hasModal"_s).toBool(), true);
        QCOMPARE(vidObj.value(u"inpValue"_s).toString(), QString());

        // Escape closes the modal cleanly.
        runJs(page,
              u"window.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true }))"_s);
        QCOMPARE(runJs(page, u"Boolean(document.getElementById('whatsie-sound-sticker-modal'))"_s).toBool(),
                 false);
    }

    void detachedFileInputInterceptsVideoSelection()
    {
        QWebEngineProfile profile;
        ScriptBundle bundle(profile);
        bundle.installBootstrap({});

        QWebEngineView view;
        auto* page = new CapturingPage(&profile, &view);
        view.setPage(page);
        view.resize(400, 300);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        QSignalSpy loaded(page, &QWebEnginePage::loadFinished);
        page->setHtml(QString::fromUtf8(kStickerPickerFixture), QUrl(u"https://web.whatsapp.com/"_s));
        QVERIFY(loaded.wait(15000));
        QVERIFY(loaded.first().first().toBool());

        // Simulate clicking "+ Create" with a real user gesture, where the click handler
        // creates a detached in-memory <input type="file"> (as React often does) and clicks it.
        runJs(page, uR"((function () {
            var oldBtn = document.getElementById('create-btn');
            var newBtn = oldBtn.cloneNode(true);
            oldBtn.parentNode.replaceChild(newBtn, oldBtn);
            newBtn.addEventListener('click', function () {
                var detached = document.createElement('input');
                detached.type = 'file';
                detached.accept = 'image/gif,image/jpeg,image/png,image/webp';
                window.__detachedChanges = 0;
                detached.addEventListener('change', function () { window.__detachedChanges++; });
                window.__detachedInput = detached;
                detached.click();
            });
        })())"_s);

        QWidget* target = view.focusProxy() != nullptr ? view.focusProxy() : &view;
        QTest::mouseClick(target, Qt::LeftButton, Qt::NoModifier, QPoint(60, 30));

        QTRY_COMPARE_WITH_TIMEOUT(page->capturedMimeTypes.size(), 1, 5000);
        const QStringList mimes = page->capturedMimeTypes.takeFirst();
        QVERIFY(mimes.contains(QString(kSoundStickerAcceptMarker)));
        QVERIFY(mimes.contains(u"video/mp4"_s));

        const QString outcome = runJs(page, uR"((function () {
            var dt = new DataTransfer();
            dt.items.add(new File([new Uint8Array([0,0,0,24])], 'detached.mp4', { type: 'video/mp4' }));
            window.__detachedInput.files = dt.files;
            window.__detachedInput.dispatchEvent(new Event('change', { bubbles: false }));
            return JSON.stringify({
                detachedChanges: window.__detachedChanges,
                hasModal: Boolean(document.getElementById('whatsie-sound-sticker-modal'))
            });
        })())"_s)
                                    .toString();
        const QJsonObject obj = QJsonDocument::fromJson(outcome.toUtf8()).object();
        QCOMPARE(obj.value(u"detachedChanges"_s).toInt(), 0);
        QCOMPARE(obj.value(u"hasModal"_s).toBool(), true);

        runJs(page,
              u"window.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true }))"_s);
        QCOMPARE(runJs(page, u"Boolean(document.getElementById('whatsie-sound-sticker-modal'))"_s).toBool(),
                 false);
    }

    void sendNativeAudioStickerDispatchesWithProtoHooks()
    {
        QWebEngineProfile profile;
        ScriptBundle bundle(profile);
        bundle.installBootstrap({});

        QWebEngineView view;
        auto* page = new QWebEnginePage(&profile, &view);
        view.setPage(page);
        view.resize(400, 300);

        QSignalSpy loaded(page, &QWebEnginePage::loadFinished);
        page->setHtml(u"<!doctype html><html><body></body></html>"_s, QUrl(u"https://web.whatsapp.com/"_s));
        QVERIFY(loaded.wait(15000));
        QVERIFY(loaded.first().first().toBool());

        runJs(page, uR"((function () {
            window.__uploads = [];
            window.__sent = [];
            function MsgKey(opts) {
                this.id = opts.id;
                this._serialized = 'out_' + opts.id;
            }
            MsgKey.newId = function () { return Promise.resolve('MSGID42'); };

            var createProtoMod = {
                createMsgProtobuf: function (msg) {
                    if (msg.type === 'audio') {
                        return { audioMessage: { url: msg.clientUrl, directPath: msg.directPath, mediaKey: msg.mediaKey, mimetype: msg.mimetype, ptt: true } };
                    }
                    return {
                        stickerMessage: { url: msg.clientUrl, directPath: msg.directPath, mimetype: 'image/webp' },
                        messageContextInfo: { deviceListMetadataVersion: 2 }
                    };
                }
            };
            var mediaTypeMod = {
                mediaTypeFromProtobuf: function (p) { return p && p.stickerMessage ? 'sticker' : undefined; }
            };
            var typeAttrMod = {
                typeAttributeFromProtobuf: function (p) { return p && p.stickerMessage ? 'media' : undefined; }
            };

            var modules = {
                WAWebCollections: { Chat: { getActive: function () { return { id: { isGroup: function(){return false;}, isLid: function(){return false;}, isStatus: function(){return false;} } }; } } },
                WAWebUserPrefsMeUser: { getMaybeMePnUser: function () { return 'me@s.whatsapp.net'; } },
                WAWebMsgKey: MsgKey,
                WAWebUploadManager: {
                    encryptAndUpload: function (args) {
                        window.__uploads.push(args.type);
                        return Promise.resolve({
                            url: 'https://mmg.whatsapp.net/' + args.type,
                            directPath: '/v/' + args.type,
                            mediaKey: args.mediaKey,
                            mediaKeyTimestamp: 1796309510,
                            encFilehash: 'enc_' + args.type,
                            filehash: 'hash_' + args.type
                        });
                    }
                },
                WAWebSendMsgChatAction: {
                    addAndSendMsgToChat: function (chat, msg) {
                        var proto = createProtoMod.createMsgProtobuf(msg);
                        window.__sent.push({
                            msg: msg,
                            proto: proto,
                            mediaType: mediaTypeMod.mediaTypeFromProtobuf(proto),
                            typeAttr: typeAttrMod.typeAttributeFromProtobuf(proto)
                        });
                        return [Promise.resolve(), Promise.resolve({ messageSendResult: 'OK' })];
                    }
                },
                WAWebCreateMsgProtobuf: createProtoMod,
                WAWebMediaTypeFromProtobuf: mediaTypeMod,
                WAWebTypeAttributeFromProtobuf: typeAttrMod
            };

            window.require = function (name) {
                if (name === '__debug') return { modulesMap: modules };
                return modules[name];
            };

            var fakeWebp = new Uint8Array([0x52,0x49,0x46,0x46, 20,0,0,0, 0x57,0x45,0x42,0x50, 0x56,0x50,0x38,0x58, 10,0,0,0, 0x02,0,0,0]);
            var fakeOgg = new Uint8Array([0x4f,0x67,0x67,0x53, 1, 2, 3]);
            window.__dispatchDone = false;
            window.__whatsieSoundSticker.sendNativeAudioSticker(fakeWebp, fakeOgg, 3, ['🔊']).then(function (r) {
                window.__dispatchResult = r;
                window.__dispatchDone = true;
            });
        })())"_s);

        QTRY_VERIFY_WITH_TIMEOUT(runJs(page, u"window.__dispatchDone"_s).toBool(), 5000);

        const QString report = runJs(page, uR"(JSON.stringify({
            res: window.__dispatchResult,
            uploads: window.__uploads,
            sentCount: window.__sent.length,
            type: window.__sent[0] && window.__sent[0].msg.type,
            isAnimated: window.__sent[0] && window.__sent[0].msg.isAnimated,
            stickerAudioKeys: window.__sent[0] && window.__sent[0].msg.stickerAudio ? Object.keys(window.__sent[0].msg.stickerAudio) : [],
            hasAudioStickerProto: Boolean(window.__sent[0] && window.__sent[0].proto.audioStickerMessage),
            hasTopSticker: Boolean(window.__sent[0] && window.__sent[0].proto.stickerMessage),
            nestedMime: window.__sent[0] && window.__sent[0].proto.audioStickerMessage &&
                        window.__sent[0].proto.audioStickerMessage.message.stickerMessage.audioMessage.mimetype,
            nestedHasPtt: window.__sent[0] && window.__sent[0].proto.audioStickerMessage &&
                          ('ptt' in window.__sent[0].proto.audioStickerMessage.message.stickerMessage.audioMessage),
            mediaType: window.__sent[0] && window.__sent[0].mediaType,
            typeAttr: window.__sent[0] && window.__sent[0].typeAttr
        }))"_s)
                                   .toString();

        const QJsonObject obj = QJsonDocument::fromJson(report.toUtf8()).object();
        QCOMPARE(obj.value(u"res"_s).toObject().value(u"ok"_s).toBool(), true);
        QCOMPARE(obj.value(u"uploads"_s).toArray().size(), 2);
        QCOMPARE(obj.value(u"sentCount"_s).toInt(), 1);
        QCOMPARE(obj.value(u"type"_s).toString(), u"sticker"_s);
        QCOMPARE(obj.value(u"isAnimated"_s).toBool(), true);
        QCOMPARE(obj.value(u"stickerAudioKeys"_s).toArray().size(), 9);
        QCOMPARE(obj.value(u"hasAudioStickerProto"_s).toBool(), true);
        QCOMPARE(obj.value(u"hasTopSticker"_s).toBool(), false);
        QCOMPARE(obj.value(u"nestedMime"_s).toString(), u"audio/ogg; codecs=opus"_s);
        QCOMPARE(obj.value(u"nestedHasPtt"_s).toBool(), false);
        QCOMPARE(obj.value(u"mediaType"_s).toString(), u"sticker"_s);
        QCOMPARE(obj.value(u"typeAttr"_s).toString(), u"media"_s);
    }
};

QTEST_MAIN(TestSoundSticker)
#include "tst_sound_sticker.moc"
