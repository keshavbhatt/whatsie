// name:     sound-sticker
// purpose:  allow creating animated stickers with sound when adding a new
//           sticker in WhatsApp Web. Widens the sticker creator's file input to
//           accept video files and, when a video is picked, opens a minimal
//           in-page modal to crop/trim/preview it, encode a 512x512 animated
//           WebP (<= 500 KB) + Ogg Opus audio locally, and dispatch it as a
//           native WhatsApp audioStickerMessage.
// depends:  window.__whatsie; standard Web Audio, Canvas, MediaRecorder, and
//           DataTransfer APIs; lazy access to already-loaded WhatsApp modules
//           only when the user sends a sound sticker.
// verified: 2026-12-03 against WhatsApp Web 2.3000.x
// on-fail:  no-op; image sticker creation continues to work normally
(function () {
    'use strict';

    var api = window.__whatsie || {};
    var MARKER = '.whatsie-sound-sticker';
    var STICKER_SIZE = 512;
    var MAX_STICKER_BYTES = 490 * 1024;
    var MAX_AUDIO_BYTES = 950 * 1024;
    var MODAL_ID = 'whatsie-sound-sticker-modal';
    var STYLE_ID = 'whatsie-sound-sticker-style';
    var VIDEO_EXT_RE = /\.(mp4|webm|mov|mkv|m4v|ogv|avi|3gp)$/i;
    var VIDEO_ACCEPT_ADDON =
        'video/mp4,video/webm,video/quicktime,video/x-matroska,video/ogg,.mp4,.webm,.mov,.mkv,.m4v,.ogv,' + MARKER;

    var QUALITY_PRESETS = [
        { fps: 12, quality: 0.76 },
        { fps: 10, quality: 0.66 },
        { fps: 10, quality: 0.52 },
        { fps: 8, quality: 0.42 },
        { fps: 8, quality: 0.32 },
        { fps: 6, quality: 0.26 },
        { fps: 5, quality: 0.18 }
    ];

    // =========================================================================
    // Section A: Animated WebP Muxer (VP8X + ANIM + ANMF + WhatsApp EXIF)
    // =========================================================================

    function readFourCC(bytes, offset) {
        return String.fromCharCode(
            bytes[offset],
            bytes[offset + 1],
            bytes[offset + 2],
            bytes[offset + 3]
        );
    }

    function writeFourCC(target, offset, fourCC) {
        for (var i = 0; i < 4; i++) {
            target[offset + i] = fourCC.charCodeAt(i);
        }
    }

    function readUint24LE(bytes, offset) {
        return bytes[offset] | (bytes[offset + 1] << 8) | (bytes[offset + 2] << 16);
    }

    function writeUint24LE(target, offset, value) {
        var v = Math.max(0, Math.floor(value));
        target[offset] = v & 0xff;
        target[offset + 1] = (v >>> 8) & 0xff;
        target[offset + 2] = (v >>> 16) & 0xff;
    }

    function readUint32LE(bytes, offset) {
        return (
            (bytes[offset] |
                (bytes[offset + 1] << 8) |
                (bytes[offset + 2] << 16) |
                (bytes[offset + 3] << 24)) >>> 0
        );
    }

    function writeUint32LE(target, offset, value) {
        var v = value >>> 0;
        target[offset] = v & 0xff;
        target[offset + 1] = (v >>> 8) & 0xff;
        target[offset + 2] = (v >>> 16) & 0xff;
        target[offset + 3] = (v >>> 24) & 0xff;
    }

    function writeUint16LE(target, offset, value) {
        var v = value & 0xffff;
        target[offset] = v & 0xff;
        target[offset + 1] = (v >>> 8) & 0xff;
    }

    function utf8Encode(str) {
        if (typeof TextEncoder === 'function') {
            return new TextEncoder().encode(str);
        }
        var utf8 = unescape(encodeURIComponent(str));
        var out = new Uint8Array(utf8.length);
        for (var i = 0; i < utf8.length; i++) {
            out[i] = utf8.charCodeAt(i);
        }
        return out;
    }

    function utf8Decode(bytes) {
        if (typeof TextDecoder === 'function') {
            return new TextDecoder().decode(bytes);
        }
        var s = '';
        for (var i = 0; i < bytes.length; i++) {
            s += String.fromCharCode(bytes[i]);
        }
        try {
            return decodeURIComponent(escape(s));
        } catch (e) {
            return s;
        }
    }

    function concatBytes(parts) {
        var total = 0;
        for (var i = 0; i < parts.length; i++) {
            total += parts[i].length;
        }
        var out = new Uint8Array(total);
        var offset = 0;
        for (var j = 0; j < parts.length; j++) {
            out.set(parts[j], offset);
            offset += parts[j].length;
        }
        return out;
    }

    function buildWebpChunk(fourCC, payload) {
        var pad = payload.length % 2;
        var chunk = new Uint8Array(8 + payload.length + pad);
        writeFourCC(chunk, 0, fourCC);
        writeUint32LE(chunk, 4, payload.length);
        chunk.set(payload, 8);
        return chunk;
    }

    function parseStillWebpPayload(webpBytes) {
        if (!webpBytes || webpBytes.length < 20) {
            throw new Error('Invalid WebP data: file too short');
        }
        if (readFourCC(webpBytes, 0) !== 'RIFF' || readFourCC(webpBytes, 8) !== 'WEBP') {
            throw new Error('Invalid WebP data: missing RIFF/WEBP header');
        }

        var width = 0;
        var height = 0;
        var alphaChunk = null;
        var bitstreamFourCC = null;
        var bitstreamData = null;
        var hasAlpha = false;

        var offset = 12;
        while (offset + 8 <= webpBytes.length) {
            var fourCC = readFourCC(webpBytes, offset);
            var size = readUint32LE(webpBytes, offset + 4);
            var payloadStart = offset + 8;
            var payloadEnd = payloadStart + size;
            if (payloadEnd > webpBytes.length) {
                throw new Error('Invalid WebP chunk "' + fourCC + '": truncated payload');
            }
            var payload = webpBytes.subarray(payloadStart, payloadEnd);

            if (fourCC === 'VP8X' && payload.length >= 10) {
                hasAlpha = (payload[0] & 0x10) !== 0;
                width = readUint24LE(payload, 4) + 1;
                height = readUint24LE(payload, 7) + 1;
            } else if (fourCC === 'ALPH') {
                alphaChunk = payload.slice();
                hasAlpha = true;
            } else if (fourCC === 'VP8 ') {
                bitstreamFourCC = 'VP8 ';
                bitstreamData = payload.slice();
                if (width === 0 && payload.length >= 10) {
                    if (payload[3] === 0x9d && payload[4] === 0x01 && payload[5] === 0x2a) {
                        width = (payload[6] | (payload[7] << 8)) & 0x3fff;
                        height = (payload[8] | (payload[9] << 8)) & 0x3fff;
                    }
                }
            } else if (fourCC === 'VP8L') {
                bitstreamFourCC = 'VP8L';
                bitstreamData = payload.slice();
                if (payload.length >= 5 && payload[0] === 0x2f) {
                    var bits = readUint32LE(payload, 1);
                    if (width === 0) {
                        width = (bits & 0x3fff) + 1;
                        height = ((bits >>> 14) & 0x3fff) + 1;
                    }
                    if ((payload[4] & 0x10) !== 0) {
                        hasAlpha = true;
                    }
                }
            }

            offset = payloadEnd + (size % 2);
        }

        if (!bitstreamFourCC || !bitstreamData || width <= 0 || height <= 0) {
            throw new Error('Invalid WebP data: missing VP8/VP8L bitstream or dimensions');
        }

        return {
            width: width,
            height: height,
            alphaChunk: alphaChunk,
            bitstreamFourCC: bitstreamFourCC,
            bitstreamData: bitstreamData,
            hasAlpha: hasAlpha
        };
    }

    function buildWhatsAppExifPayload(meta) {
        var emojis = (meta && meta.emojis && meta.emojis.length > 0) ? meta.emojis : ['🔊'];
        var jsonPayload = JSON.stringify({
            'sticker-pack-id': (meta && meta.packId) || 'com.ktechpit.whatsie.sound-stickers',
            'sticker-pack-name': (meta && meta.packName) || 'Whatsie Stickers',
            'sticker-pack-publisher': (meta && meta.publisher) || 'Whatsie',
            emojis: emojis,
            'animated-sticker-pack': 1
        });
        var jsonBytes = utf8Encode(jsonPayload);

        var header = new Uint8Array(22);
        header[0] = 0x49;
        header[1] = 0x49;
        writeUint16LE(header, 2, 0x002a);
        writeUint32LE(header, 4, 0x00000008);
        writeUint16LE(header, 8, 0x0001);
        writeUint16LE(header, 10, 0x5741);
        writeUint16LE(header, 12, 0x0007);
        writeUint32LE(header, 14, jsonBytes.length);
        writeUint32LE(header, 18, 0x00000016);

        return concatBytes([header, jsonBytes]);
    }

    function muxAnimatedWebp(frames, options) {
        if (!frames || frames.length === 0) {
            throw new Error('Cannot mux animated WebP with zero frames');
        }
        var opts = options || {};
        var parsedFrames = [];
        var anyAlpha = false;
        for (var i = 0; i < frames.length; i++) {
            var parsed = parseStillWebpPayload(frames[i].webpBytes);
            if (parsed.hasAlpha) {
                anyAlpha = true;
            }
            parsedFrames.push({
                parsed: parsed,
                durationMs: Math.max(8, Math.round(frames[i].durationMs))
            });
        }

        var width = opts.width || parsedFrames[0].parsed.width;
        var height = opts.height || parsedFrames[0].parsed.height;

        var vp8xPayload = new Uint8Array(10);
        var flags = 0x02;
        if (opts.exif) {
            flags |= 0x08;
        }
        if (anyAlpha) {
            flags |= 0x10;
        }
        vp8xPayload[0] = flags;
        writeUint24LE(vp8xPayload, 4, width - 1);
        writeUint24LE(vp8xPayload, 7, height - 1);

        var animPayload = new Uint8Array(6);
        writeUint32LE(animPayload, 0, opts.backgroundColor !== undefined ? opts.backgroundColor : 0x00000000);
        writeUint16LE(animPayload, 4, opts.loopCount !== undefined ? opts.loopCount : 0);

        var chunks = [
            buildWebpChunk('VP8X', vp8xPayload),
            buildWebpChunk('ANIM', animPayload)
        ];

        for (var j = 0; j < parsedFrames.length; j++) {
            var item = parsedFrames[j];
            var p = item.parsed;
            var anmfHeader = new Uint8Array(16);
            writeUint24LE(anmfHeader, 6, p.width - 1);
            writeUint24LE(anmfHeader, 9, p.height - 1);
            writeUint24LE(anmfHeader, 12, item.durationMs);
            anmfHeader[15] = 0x03;

            var subChunks = [anmfHeader];
            if (p.alphaChunk) {
                subChunks.push(buildWebpChunk('ALPH', p.alphaChunk));
            }
            subChunks.push(buildWebpChunk(p.bitstreamFourCC, p.bitstreamData));
            chunks.push(buildWebpChunk('ANMF', concatBytes(subChunks)));
        }

        if (opts.exif) {
            chunks.push(buildWebpChunk('EXIF', buildWhatsAppExifPayload(opts.exif)));
        }

        var body = concatBytes(chunks);
        var riffHeader = new Uint8Array(12);
        writeFourCC(riffHeader, 0, 'RIFF');
        writeUint32LE(riffHeader, 4, 4 + body.length);
        writeFourCC(riffHeader, 8, 'WEBP');

        return concatBytes([riffHeader, body]);
    }

    function isAnimatedWebpBytes(bytes) {
        if (!bytes || bytes.length < 21) {
            return false;
        }
        if (readFourCC(bytes, 0) !== 'RIFF' || readFourCC(bytes, 8) !== 'WEBP') {
            return false;
        }
        var offset = 12;
        while (offset + 8 <= bytes.length) {
            var fourCC = readFourCC(bytes, offset);
            var size = readUint32LE(bytes, offset + 4);
            if (fourCC === 'VP8X' && offset + 9 <= bytes.length) {
                if ((bytes[offset + 8] & 0x02) !== 0) {
                    return true;
                }
            } else if (fourCC === 'ANIM' || fourCC === 'ANMF') {
                return true;
            }
            offset += 8 + size + (size % 2);
        }
        return false;
    }

    function inspectAnimatedWebpInfo(bytes) {
        var info = {
            isAnimated: isAnimatedWebpBytes(bytes),
            firstFrameLength: undefined,
            singleLoopDuration: 0,
            animationDuration: 0
        };
        if (!bytes || bytes.length < 20 ||
            readFourCC(bytes, 0) !== 'RIFF' || readFourCC(bytes, 8) !== 'WEBP') {
            return info;
        }
        var offset = 12;
        var totalDur = 0;
        var frameCount = 0;
        while (offset + 8 <= bytes.length) {
            var fourCC = readFourCC(bytes, offset);
            var size = readUint32LE(bytes, offset + 4);
            var nextOffset = offset + 8 + size + (size % 2);
            if (nextOffset > bytes.length) {
                break;
            }
            if (fourCC === 'ANMF' && size >= 16) {
                frameCount++;
                if (frameCount === 1) {
                    info.firstFrameLength = nextOffset;
                }
                totalDur += Math.max(8, readUint24LE(bytes, offset + 8 + 12));
            }
            offset = nextOffset;
        }
        if (frameCount > 0) {
            info.isAnimated = true;
            info.singleLoopDuration = totalDur;
            info.animationDuration = totalDur;
        }
        return info;
    }

    // =========================================================================
    // Section B: WebM Opus -> RFC 7845 Ogg Opus Remuxer
    // =========================================================================

    var OGG_CRC_TABLE = (function () {
        var table = new Uint32Array(256);
        for (var i = 0; i < 256; i++) {
            var r = i << 24;
            for (var j = 0; j < 8; j++) {
                r = (r & 0x80000000) !== 0 ? ((r << 1) ^ 0x04c11db7) >>> 0 : (r << 1) >>> 0;
            }
            table[i] = r >>> 0;
        }
        return table;
    })();

    var SEGMENT_CHILD_IDS = {
        0x18538067: true,
        0x114d9b74: true,
        0x1549a966: true,
        0x1654ae6b: true,
        0x1f43b675: true,
        0x1c53bb6b: true,
        0x1941a469: true,
        0x1043a770: true,
        0x1254c367: true
    };

    var ID_EBML = 0x1a45dfa3;
    var ID_SEGMENT = 0x18538067;
    var ID_TRACKS = 0x1654ae6b;
    var ID_TRACK_ENTRY = 0xae;
    var ID_TRACK_NUMBER = 0xd7;
    var ID_CODEC_ID = 0x86;
    var ID_CODEC_PRIVATE = 0x63a2;
    var ID_AUDIO = 0xe1;
    var ID_CHANNELS = 0x9f;
    var ID_CLUSTER = 0x1f43b675;
    var ID_BLOCK_GROUP = 0xa0;
    var ID_BLOCK = 0xa1;
    var ID_SIMPLE_BLOCK = 0xa3;

    function oggCrc32(page) {
        var crc = 0;
        for (var i = 0; i < page.length; i++) {
            var b = i >= 22 && i <= 25 ? 0 : page[i];
            crc = ((crc << 8) ^ OGG_CRC_TABLE[((crc >>> 24) ^ b) & 0xff]) >>> 0;
        }
        return crc >>> 0;
    }

    function opusPacketSamples48k(packet) {
        if (!packet || packet.length === 0) {
            return 0;
        }
        var b0 = packet[0];
        var config = (b0 >>> 3) & 0x1f;
        var code = b0 & 0x03;

        var frameSamples;
        if (config < 12) {
            frameSamples = [480, 960, 1920, 2880][config & 0x03];
        } else if (config < 16) {
            frameSamples = [480, 960][config & 0x01];
        } else {
            frameSamples = [120, 240, 480, 960][config & 0x03];
        }

        var frameCount;
        if (code === 0) {
            frameCount = 1;
        } else if (code === 1 || code === 2) {
            frameCount = 2;
        } else {
            frameCount = packet.length >= 2 ? Math.max(1, packet[1] & 0x3f) : 1;
        }

        return frameSamples * frameCount;
    }

    function readEbmlId(bytes, offset) {
        if (offset >= bytes.length) {
            return null;
        }
        var first = bytes[offset];
        if (first === 0) {
            return null;
        }
        var len = 1;
        var mask = 0x80;
        while (len <= 4 && (first & mask) === 0) {
            mask >>>= 1;
            len++;
        }
        if (len > 4 || offset + len > bytes.length) {
            return null;
        }
        var id = 0;
        for (var i = 0; i < len; i++) {
            id = id * 256 + bytes[offset + i];
        }
        return { id: id, nextOffset: offset + len };
    }

    function readEbmlVint(bytes, offset, allowUnknownSize) {
        if (offset >= bytes.length) {
            return null;
        }
        var first = bytes[offset];
        if (first === 0) {
            return null;
        }
        var len = 1;
        var mask = 0x80;
        while (len <= 8 && (first & mask) === 0) {
            mask >>>= 1;
            len++;
        }
        if (len > 8 || offset + len > bytes.length) {
            return null;
        }
        var value = first & (mask - 1);
        var allOnes = value === mask - 1;
        for (var i = 1; i < len; i++) {
            var b = bytes[offset + i];
            if (b !== 0xff) {
                allOnes = false;
            }
            value = value * 256 + b;
        }
        if (allowUnknownSize && allOnes) {
            return { value: -1, unknown: true, nextOffset: offset + len };
        }
        return { value: value, unknown: false, nextOffset: offset + len };
    }

    function readEbmlHeader(bytes, offset, limit) {
        if (offset >= limit) {
            return null;
        }
        var idRes = readEbmlId(bytes, offset);
        if (!idRes || idRes.nextOffset > limit) {
            return null;
        }
        var sizeRes = readEbmlVint(bytes, idRes.nextOffset, true);
        if (!sizeRes || sizeRes.nextOffset > limit) {
            return null;
        }
        return {
            id: idRes.id,
            size: sizeRes.value,
            unknownSize: sizeRes.unknown,
            dataOffset: sizeRes.nextOffset
        };
    }

    function readUnsignedInt(bytes, start, end) {
        var value = 0;
        for (var i = start; i < end; i++) {
            value = value * 256 + bytes[i];
        }
        return value;
    }

    function parseTrackEntry(bytes, start, end) {
        var trackNumber;
        var codecId;
        var codecPrivate;
        var channels = 1;

        var pos = start;
        while (pos < end) {
            var hdr = readEbmlHeader(bytes, pos, end);
            if (!hdr || hdr.unknownSize) {
                break;
            }
            var elemEnd = Math.min(end, hdr.dataOffset + hdr.size);
            if (hdr.id === ID_TRACK_NUMBER) {
                trackNumber = readUnsignedInt(bytes, hdr.dataOffset, elemEnd);
            } else if (hdr.id === ID_CODEC_ID) {
                codecId = utf8Decode(bytes.subarray(hdr.dataOffset, elemEnd)).replace(/\0+$/g, '');
            } else if (hdr.id === ID_CODEC_PRIVATE) {
                codecPrivate = bytes.slice(hdr.dataOffset, elemEnd);
            } else if (hdr.id === ID_AUDIO) {
                var aPos = hdr.dataOffset;
                while (aPos < elemEnd) {
                    var aHdr = readEbmlHeader(bytes, aPos, elemEnd);
                    if (!aHdr || aHdr.unknownSize) {
                        break;
                    }
                    var aEnd = Math.min(elemEnd, aHdr.dataOffset + aHdr.size);
                    if (aHdr.id === ID_CHANNELS) {
                        channels = Math.max(1, readUnsignedInt(bytes, aHdr.dataOffset, aEnd));
                    }
                    aPos = aEnd;
                }
            }
            pos = elemEnd;
        }

        return {
            trackNumber: trackNumber,
            codecId: codecId,
            codecPrivate: codecPrivate,
            channels: channels
        };
    }

    function extractPacketsFromBlock(bytes, start, end, state) {
        var trackVint = readEbmlVint(bytes, start, false);
        if (!trackVint) {
            return;
        }
        var headerEnd = trackVint.nextOffset + 3;
        if (headerEnd > end) {
            return;
        }
        var trackNum = trackVint.value;
        if (state.opusTrack && state.opusTrack.trackNumber !== undefined) {
            if (trackNum !== state.opusTrack.trackNumber) {
                return;
            }
        } else if (state.hasNonOpusTrack || state.trackCount > 1) {
            return;
        }

        var flags = bytes[trackVint.nextOffset + 2];
        var lacing = (flags >>> 1) & 0x03;

        if (lacing === 0) {
            if (headerEnd < end) {
                state.packets.push(bytes.slice(headerEnd, end));
            }
            return;
        }

        if (headerEnd >= end) {
            return;
        }
        var frameCount = bytes[headerEnd] + 1;
        var pos = headerEnd + 1;

        if (lacing === 2) {
            var remaining = end - pos;
            if (remaining <= 0 || frameCount <= 0 || remaining % frameCount !== 0) {
                return;
            }
            var frameSize = remaining / frameCount;
            for (var i = 0; i < frameCount; i++) {
                state.packets.push(bytes.slice(pos, pos + frameSize));
                pos += frameSize;
            }
            return;
        }

        var sizes = [];
        if (lacing === 1) {
            for (var x = 0; x < frameCount - 1; x++) {
                var len = 0;
                while (pos < end) {
                    var b = bytes[pos++];
                    len += b;
                    if (b !== 255) {
                        break;
                    }
                }
                sizes.push(len);
            }
        } else if (lacing === 3) {
            var firstSize = readEbmlVint(bytes, pos, false);
            if (!firstSize) {
                return;
            }
            pos = firstSize.nextOffset;
            var prev = firstSize.value;
            sizes.push(prev);

            for (var e = 1; e < frameCount - 1; e++) {
                var deltaVint = readEbmlVint(bytes, pos, false);
                if (!deltaVint) {
                    return;
                }
                var lenBytes = deltaVint.nextOffset - pos;
                var bias = (1 << (7 * lenBytes - 1)) - 1;
                prev += deltaVint.value - bias;
                sizes.push(prev);
                pos = deltaVint.nextOffset;
            }
        }

        for (var s = 0; s < sizes.length; s++) {
            var sz = sizes[s];
            if (sz < 0 || pos + sz > end) {
                return;
            }
            state.packets.push(bytes.slice(pos, pos + sz));
            pos += sz;
        }
        if (pos < end) {
            state.packets.push(bytes.slice(pos, end));
        }
    }

    function parseCluster(bytes, start, end, unknownSize, state) {
        var pos = start;
        while (pos < end) {
            var hdr = readEbmlHeader(bytes, pos, end);
            if (!hdr) {
                break;
            }
            if (unknownSize && SEGMENT_CHILD_IDS[hdr.id]) {
                return pos;
            }
            if (hdr.unknownSize) {
                break;
            }
            var elemEnd = Math.min(end, hdr.dataOffset + hdr.size);
            if (hdr.id === ID_SIMPLE_BLOCK) {
                extractPacketsFromBlock(bytes, hdr.dataOffset, elemEnd, state);
            } else if (hdr.id === ID_BLOCK_GROUP) {
                var bgPos = hdr.dataOffset;
                while (bgPos < elemEnd) {
                    var bgHdr = readEbmlHeader(bytes, bgPos, elemEnd);
                    if (!bgHdr || bgHdr.unknownSize) {
                        break;
                    }
                    var bgEnd = Math.min(elemEnd, bgHdr.dataOffset + bgHdr.size);
                    if (bgHdr.id === ID_BLOCK) {
                        extractPacketsFromBlock(bytes, bgHdr.dataOffset, bgEnd, state);
                    }
                    bgPos = bgEnd;
                }
            }
            pos = elemEnd;
        }
        return pos;
    }

    function parseWebmOpus(bytes) {
        if (!bytes || bytes.length < 4 || bytes[0] !== 0x1a || bytes[1] !== 0x45 ||
            bytes[2] !== 0xdf || bytes[3] !== 0xa3) {
            return null;
        }

        var state = {
            opusTrack: null,
            trackCount: 0,
            hasNonOpusTrack: false,
            packets: []
        };

        var pos = 0;
        while (pos < bytes.length) {
            var topHdr = readEbmlHeader(bytes, pos, bytes.length);
            if (!topHdr) {
                break;
            }
            var topEnd = topHdr.unknownSize
                ? bytes.length
                : Math.min(bytes.length, topHdr.dataOffset + topHdr.size);

            if (topHdr.id === ID_EBML) {
                pos = topEnd;
                continue;
            }

            if (topHdr.id === ID_SEGMENT) {
                var segPos = topHdr.dataOffset;
                while (segPos < topEnd) {
                    var segHdr = readEbmlHeader(bytes, segPos, topEnd);
                    if (!segHdr) {
                        break;
                    }
                    if (segHdr.id === ID_CLUSTER) {
                        var clusterEnd = segHdr.unknownSize
                            ? topEnd
                            : Math.min(topEnd, segHdr.dataOffset + segHdr.size);
                        var nextPos = parseCluster(bytes, segHdr.dataOffset, clusterEnd, segHdr.unknownSize, state);
                        segPos = segHdr.unknownSize ? nextPos : clusterEnd;
                        continue;
                    }
                    if (segHdr.unknownSize) {
                        break;
                    }
                    var childEnd = Math.min(topEnd, segHdr.dataOffset + segHdr.size);
                    if (segHdr.id === ID_TRACKS) {
                        var tPos = segHdr.dataOffset;
                        while (tPos < childEnd) {
                            var tHdr = readEbmlHeader(bytes, tPos, childEnd);
                            if (!tHdr || tHdr.unknownSize) {
                                break;
                            }
                            var entryEnd = Math.min(childEnd, tHdr.dataOffset + tHdr.size);
                            if (tHdr.id === ID_TRACK_ENTRY) {
                                state.trackCount++;
                                var entry = parseTrackEntry(bytes, tHdr.dataOffset, entryEnd);
                                if (entry.codecId === 'A_OPUS') {
                                    state.opusTrack = {
                                        trackNumber: entry.trackNumber,
                                        codecPrivate: entry.codecPrivate,
                                        channels: entry.channels
                                    };
                                } else if (entry.codecId) {
                                    state.hasNonOpusTrack = true;
                                }
                            }
                            tPos = entryEnd;
                        }
                    }
                    segPos = childEnd;
                }
                pos = topEnd;
                continue;
            }

            if (topHdr.unknownSize) {
                break;
            }
            pos = topEnd;
        }

        return state;
    }

    function buildOggPage(headerType, granulePosition, serialNumber, pageSequence, packets) {
        var segments = [];
        var payloadLength = 0;

        for (var i = 0; i < packets.length; i++) {
            var pkt = packets[i];
            payloadLength += pkt.length;
            var remaining = pkt.length;
            while (remaining >= 255) {
                segments.push(255);
                remaining -= 255;
            }
            segments.push(remaining);
        }

        var headerSize = 27 + segments.length;
        var page = new Uint8Array(headerSize + payloadLength);
        var view = new DataView(page.buffer);

        page[0] = 0x4f;
        page[1] = 0x67;
        page[2] = 0x67;
        page[3] = 0x53;
        page[4] = 0x00;
        page[5] = headerType & 0xff;

        var gLo = granulePosition >>> 0;
        var gHi = Math.floor(granulePosition / 4294967296) >>> 0;
        view.setUint32(6, gLo, true);
        view.setUint32(10, gHi, true);
        view.setUint32(14, serialNumber >>> 0, true);
        view.setUint32(18, pageSequence >>> 0, true);
        view.setUint32(22, 0, true);
        page[26] = segments.length;

        for (var s = 0; s < segments.length; s++) {
            page[27 + s] = segments[s];
        }

        var offset = headerSize;
        for (var p = 0; p < packets.length; p++) {
            page.set(packets[p], offset);
            offset += packets[p].length;
        }

        view.setUint32(22, oggCrc32(page), true);
        return page;
    }

    function buildOpusHead(channels) {
        var head = new Uint8Array(19);
        head.set(utf8Encode('OpusHead'), 0);
        head[8] = 1;
        head[9] = Math.max(1, Math.min(255, channels || 1));
        var view = new DataView(head.buffer);
        view.setUint16(10, 312, true);
        view.setUint32(12, 48000, true);
        view.setInt16(16, 0, true);
        head[18] = 0;
        return head;
    }

    function buildOpusTags() {
        var vendor = utf8Encode('whatsie');
        var tags = new Uint8Array(8 + 4 + vendor.length + 4);
        tags.set(utf8Encode('OpusTags'), 0);
        var view = new DataView(tags.buffer);
        view.setUint32(8, vendor.length, true);
        tags.set(vendor, 12);
        view.setUint32(12 + vendor.length, 0, true);
        return tags;
    }

    function randomSerial() {
        if (typeof crypto !== 'undefined' && typeof crypto.getRandomValues === 'function') {
            var arr = new Uint32Array(1);
            crypto.getRandomValues(arr);
            return arr[0] || 0x57485453;
        }
        return (Math.floor(Math.random() * 0xffffffff) >>> 0) || 0x57485453;
    }

    function countPacketSegments(packetLength) {
        return Math.floor(packetLength / 255) + 1;
    }

    function remuxWebmOpusToOgg(webmBytes) {
        var parsed = parseWebmOpus(webmBytes);
        if (!parsed || parsed.packets.length === 0) {
            return null;
        }

        var opusHead;
        var cp = parsed.opusTrack ? parsed.opusTrack.codecPrivate : null;
        if (cp && cp.length >= 19 && utf8Decode(cp.subarray(0, 8)) === 'OpusHead') {
            opusHead = cp.slice();
        } else {
            opusHead = buildOpusHead((parsed.opusTrack && parsed.opusTrack.channels) || 1);
        }

        var headView = new DataView(opusHead.buffer, opusHead.byteOffset, opusHead.byteLength);
        var preSkip = headView.getUint16(10, true);
        var opusTags = buildOpusTags();
        var serial = randomSerial();

        var pages = [];
        var pageSeq = 0;

        pages.push(buildOggPage(0x02, 0, serial, pageSeq++, [opusHead]));
        pages.push(buildOggPage(0x00, 0, serial, pageSeq++, [opusTags]));

        var runningGranule = preSkip;
        var batch = [];
        var batchSegments = 0;

        for (var i = 0; i < parsed.packets.length; i++) {
            var pkt = parsed.packets[i];
            var pktSegs = countPacketSegments(pkt.length);

            if (batch.length > 0 && (batchSegments + pktSegs > 200 || batch.length >= 20)) {
                pages.push(buildOggPage(0x00, runningGranule, serial, pageSeq++, batch));
                batch = [];
                batchSegments = 0;
            }

            batch.push(pkt);
            batchSegments += pktSegs;
            runningGranule += opusPacketSamples48k(pkt);
        }

        if (batch.length > 0) {
            pages.push(buildOggPage(0x04, runningGranule, serial, pageSeq++, batch));
        }

        return concatBytes(pages);
    }

    // =========================================================================
    // Section C: Video & Audio Sticker Media Processor
    // =========================================================================

    function getDrawableDimensions(source) {
        if (source && typeof source.videoWidth === 'number') {
            return {
                width: source.videoWidth || STICKER_SIZE,
                height: source.videoHeight || STICKER_SIZE
            };
        }
        return {
            width: (source && source.naturalWidth) || STICKER_SIZE,
            height: (source && source.naturalHeight) || STICKER_SIZE
        };
    }

    function drawCroppedFrame(ctx, source, crop, targetSize) {
        var size = targetSize || STICKER_SIZE;
        var dims = getDrawableDimensions(source);
        var srcW = dims.width;
        var srcH = dims.height;
        var zoom = Math.max(1, Math.min(4, (crop && crop.zoom) || 1));
        var baseScale = Math.max(size / srcW, size / srcH);
        var scale = baseScale * zoom;
        var drawW = srcW * scale;
        var drawH = srcH * scale;
        var maxShiftX = Math.max(0, (drawW - size) / 2);
        var maxShiftY = Math.max(0, (drawH - size) / 2);
        var ox = Math.max(-1, Math.min(1, (crop && crop.offsetX) || 0));
        var oy = Math.max(-1, Math.min(1, (crop && crop.offsetY) || 0));

        var dx = (size - drawW) / 2 + ox * maxShiftX;
        var dy = (size - drawH) / 2 + oy * maxShiftY;

        ctx.clearRect(0, 0, size, size);
        ctx.fillStyle = '#000000';
        ctx.fillRect(0, 0, size, size);
        ctx.imageSmoothingEnabled = true;
        ctx.imageSmoothingQuality = 'high';
        ctx.drawImage(source, dx, dy, drawW, drawH);
    }

    function canvasToWebpBytes(canvas, quality) {
        return new Promise(function (resolve, reject) {
            canvas.toBlob(
                function (blob) {
                    if (!blob) {
                        reject(new Error('Could not encode video frame as WebP'));
                        return;
                    }
                    blob.arrayBuffer().then(
                        function (buf) { resolve(new Uint8Array(buf)); },
                        reject
                    );
                },
                'image/webp',
                quality
            );
        });
    }

    function seekVideo(video, timeSec) {
        return new Promise(function (resolve, reject) {
            var target = Math.max(0, Math.min(video.duration || timeSec, timeSec));
            if (Math.abs(video.currentTime - target) < 0.005 && video.readyState >= 2) {
                resolve();
                return;
            }
            function cleanup() {
                video.removeEventListener('seeked', onSeeked);
                video.removeEventListener('error', onError);
            }
            function onSeeked() {
                cleanup();
                resolve();
            }
            function onError() {
                cleanup();
                reject(new Error('Failed seeking video while capturing frames'));
            }
            video.addEventListener('seeked', onSeeked, { once: true });
            video.addEventListener('error', onError, { once: true });
            video.currentTime = target;
        });
    }

    function encodeAnimatedWebpFromVideo(video, startSec, durationSec, crop, onProgress) {
        var canvas = document.createElement('canvas');
        canvas.width = STICKER_SIZE;
        canvas.height = STICKER_SIZE;
        var ctx = canvas.getContext('2d');
        if (!ctx) {
            return Promise.reject(new Error('Canvas 2D context unavailable'));
        }

        var lastMuxed = null;
        var pIdx = 0;

        function runPreset() {
            if (pIdx >= QUALITY_PRESETS.length) {
                if (!lastMuxed) {
                    return Promise.reject(new Error('Could not generate animated WebP frames'));
                }
                return Promise.resolve(lastMuxed);
            }

            var preset = QUALITY_PRESETS[pIdx];
            var frameCount = Math.max(2, Math.min(96, Math.round(durationSec * preset.fps)));
            var frameDurationMs = Math.max(8, Math.round((durationSec * 1000) / frameCount));
            var frames = [];
            var frameIdx = 0;

            function stepFrame() {
                if (frameIdx >= frameCount) {
                    var muxed = muxAnimatedWebp(frames, {
                        width: STICKER_SIZE,
                        height: STICKER_SIZE,
                        loopCount: 0,
                        exif: {
                            packId: 'com.ktechpit.whatsie.sound-stickers',
                            packName: 'Whatsie Stickers',
                            publisher: 'Whatsie',
                            emojis: ['🔊']
                        }
                    });
                    lastMuxed = muxed;
                    if (muxed.length <= MAX_STICKER_BYTES) {
                        return Promise.resolve(muxed);
                    }
                    pIdx++;
                    return runPreset();
                }

                var t = startSec + (frameIdx / frameCount) * durationSec;
                return seekVideo(video, t)
                    .then(function () {
                        drawCroppedFrame(ctx, video, crop, STICKER_SIZE);
                        return canvasToWebpBytes(canvas, preset.quality);
                    })
                    .then(function (webpBytes) {
                        frames.push({ webpBytes: webpBytes, durationMs: frameDurationMs });
                        if (onProgress && (frameIdx % 4 === 0 || frameIdx === frameCount - 1)) {
                            onProgress(
                                'Encoding animated WebP (' + preset.fps + ' fps, pass ' +
                                    (pIdx + 1) + '/' + QUALITY_PRESETS.length + ')...',
                                (frameIdx + 1) / frameCount
                            );
                        }
                        frameIdx++;
                        return stepFrame();
                    });
            }

            return stepFrame();
        }

        return runPreset();
    }

    function createAudioContext(sampleRate) {
        var AudioCtx = window.AudioContext || window.webkitAudioContext;
        if (!AudioCtx) {
            return null;
        }
        if (sampleRate) {
            try {
                return new AudioCtx({ sampleRate: sampleRate });
            } catch (e) {
                return new AudioCtx();
            }
        }
        return new AudioCtx();
    }

    function decodeAndTrimAudioBuffer(audioBlob, startSec, durationSec, volumeGain) {
        var ctx = createAudioContext(48000);
        if (!ctx) {
            return Promise.reject(new Error('Web Audio API unavailable'));
        }

        return audioBlob.arrayBuffer()
            .then(function (arrayBuffer) {
                return ctx.decodeAudioData(arrayBuffer).catch(function () {
                    throw new Error(
                        'No compatible audio track found. Replace the audio file or uncheck "Include sound".'
                    );
                });
            })
            .then(function (decoded) {
                var sr = decoded.sampleRate;
                var clampedStart = Math.max(0, Math.min(decoded.duration, startSec));
                var availableSec = Math.max(0.2, decoded.duration - clampedStart);
                var outDuration = Math.min(durationSec, availableSec);
                var startIdx = Math.floor(clampedStart * sr);
                var outLen = Math.max(1, Math.floor(outDuration * sr));

                var outBuffer = ctx.createBuffer(1, outLen, sr);
                var out = outBuffer.getChannelData(0);
                var chCount = decoded.numberOfChannels;
                var fadeInSamples = Math.min(Math.floor(sr * 0.02), Math.floor(outLen / 6));
                var fadeOutSamples = Math.min(Math.floor(sr * 0.04), Math.floor(outLen / 4));
                var gain = volumeGain !== undefined ? volumeGain : 1.0;

                for (var i = 0; i < outLen; i++) {
                    var sum = 0;
                    for (var ch = 0; ch < chCount; ch++) {
                        var chData = decoded.getChannelData(ch);
                        sum += chData[startIdx + i] || 0;
                    }
                    var sample = (sum / chCount) * gain;
                    if (fadeInSamples > 0 && i < fadeInSamples) {
                        sample *= i / fadeInSamples;
                    }
                    if (fadeOutSamples > 0 && i >= outLen - fadeOutSamples) {
                        sample *= (outLen - 1 - i) / Math.max(1, fadeOutSamples);
                    }
                    if (sample > 0.95 || sample < -0.95) {
                        sample = Math.tanh(sample);
                    }
                    out[i] = sample;
                }

                return outBuffer;
            })
            .finally(function () {
                return ctx.close().catch(function () {});
            });
    }

    function pickSupportedAudioMime() {
        if (typeof MediaRecorder === 'undefined' || typeof MediaRecorder.isTypeSupported !== 'function') {
            return null;
        }
        var candidates = ['audio/ogg;codecs=opus', 'audio/webm;codecs=opus'];
        for (var i = 0; i < candidates.length; i++) {
            if (MediaRecorder.isTypeSupported(candidates[i])) {
                return candidates[i];
            }
        }
        return null;
    }

    function encodeOggOpusFromAudioBuffer(audioBuffer, onProgress) {
        var audioMime = pickSupportedAudioMime();
        if (!audioMime) {
            return Promise.reject(new Error('Opus audio recording is not supported in this browser runtime'));
        }

        var audioCtx = createAudioContext(audioBuffer.sampleRate);
        if (!audioCtx) {
            return Promise.reject(new Error('Web Audio API unavailable'));
        }

        var resumePromise = audioCtx.state === 'suspended' ? audioCtx.resume() : Promise.resolve();
        return resumePromise.then(function () {
            return new Promise(function (resolve, reject) {
                var dest = audioCtx.createMediaStreamDestination();
                var srcNode = audioCtx.createBufferSource();
                srcNode.buffer = audioBuffer;
                srcNode.connect(dest);

                var chunks = [];
                var recorder = new MediaRecorder(dest.stream, {
                    mimeType: audioMime,
                    audioBitsPerSecond: 64000
                });
                var stopped = false;
                var totalMs = Math.max(200, audioBuffer.duration * 1000);
                var startWall = performance.now();

                var progressTimer = window.setInterval(function () {
                    var elapsed = performance.now() - startWall;
                    if (onProgress) {
                        onProgress('Encoding Ogg Opus audio...', Math.min(1, elapsed / totalMs));
                    }
                }, 100);

                function cleanupTimers() {
                    window.clearInterval(progressTimer);
                }

                recorder.ondataavailable = function (e) {
                    if (e.data && e.data.size > 0) {
                        chunks.push(e.data);
                    }
                };

                recorder.onerror = function () {
                    cleanupTimers();
                    audioCtx.close().catch(function () {});
                    reject(new Error('Audio encoder failed'));
                };

                recorder.onstop = function () {
                    cleanupTimers();
                    audioCtx.close().catch(function () {});
                    var rawBlob = new Blob(chunks, { type: audioMime.split(';')[0] });
                    rawBlob.arrayBuffer().then(function (buf) {
                        var bytes = new Uint8Array(buf);
                        if (audioMime.indexOf('ogg') !== -1) {
                            resolve(bytes);
                            return;
                        }
                        var oggBytes = remuxWebmOpusToOgg(bytes);
                        if (!oggBytes) {
                            reject(new Error('Could not remux Opus audio into Ogg container'));
                            return;
                        }
                        resolve(oggBytes);
                    }, reject);
                };

                srcNode.onended = function () {
                    if (!stopped && recorder.state !== 'inactive') {
                        stopped = true;
                        recorder.stop();
                    }
                };

                recorder.start(250);
                srcNode.start();

                window.setTimeout(function () {
                    if (!stopped && recorder.state !== 'inactive') {
                        stopped = true;
                        try { srcNode.stop(); } catch (e) {}
                        recorder.stop();
                    }
                }, Math.ceil(totalMs) + 120);
            });
        });
    }

    function generateAudioWaveform(bytes) {
        var ctx = createAudioContext();
        if (!ctx) {
            return Promise.resolve(undefined);
        }
        var copy = bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength);
        return ctx.decodeAudioData(copy)
            .then(function (audioBuffer) {
                var rawData = audioBuffer.getChannelData(0);
                var samples = 64;
                var blockSize = Math.max(1, Math.floor(rawData.length / samples));
                var filtered = [];
                var maxPeak = 0;

                for (var i = 0; i < samples; i++) {
                    var start = blockSize * i;
                    var sum = 0;
                    var count = 0;
                    for (var j = 0; j < blockSize && start + j < rawData.length; j++) {
                        sum += Math.abs(rawData[start + j]);
                        count++;
                    }
                    var avg = count > 0 ? sum / count : 0;
                    filtered.push(avg);
                    if (avg > maxPeak) {
                        maxPeak = avg;
                    }
                }

                var scale = maxPeak > 0 ? 1 / maxPeak : 0;
                var waveform = new Uint8Array(samples);
                for (var k = 0; k < samples; k++) {
                    waveform[k] = Math.min(100, Math.floor(100 * filtered[k] * scale));
                }

                return {
                    duration: Math.max(1, Math.round(audioBuffer.duration)),
                    waveform: waveform
                };
            })
            .catch(function () {
                return undefined;
            })
            .finally(function () {
                return ctx.close().catch(function () {});
            });
    }

    // =========================================================================
    // Section D: Native WhatsApp Audio Sticker Proto & Dispatcher
    // =========================================================================

    var OUTER_WRAPPER_KEYS = [
        'ephemeralMessage',
        'viewOnceMessage',
        'viewOnceMessageV2',
        'viewOnceMessageV2Extension',
        'deviceSentMessage'
    ];

    var pendingAudioStickers = new Map();

    var hookState = {
        createMsgHooked: false,
        mediaTypeHooked: false,
        typeAttrHooked: false,
        e2eModule: null,
        fieldNames: null,
        origCreateMsgProtobuf: null,
        lastError: null
    };

    function asRecord(val) {
        return val && typeof val === 'object' ? val : null;
    }

    function normalizeUnixSeconds(ts) {
        if (typeof ts === 'number' && isFinite(ts) && ts > 0) {
            return ts > 1e12 ? Math.floor(ts / 1000) : Math.floor(ts);
        }
        return Math.floor(Date.now() / 1000);
    }

    function buildNativeStickerAudioModel(params) {
        var missing = [];
        if (typeof params.directPath !== 'string' || !params.directPath) missing.push('directPath');
        if (typeof params.url !== 'string' || !params.url) missing.push('url');
        if (typeof params.mediaKey !== 'string' || !params.mediaKey) missing.push('mediaKey');
        if (typeof params.filehash !== 'string' || !params.filehash) missing.push('filehash');
        if (typeof params.encFilehash !== 'string' || !params.encFilehash) missing.push('encFilehash');
        if (missing.length > 0) {
            throw new Error('Audio upload missing required fields: ' + missing.join(', '));
        }

        return {
            directPath: params.directPath,
            deprecatedMms3Url: params.url,
            mediaKey: params.mediaKey,
            mediaKeyTimestamp: normalizeUnixSeconds(params.mediaKeyTimestamp),
            filehash: params.filehash,
            encFilehash: params.encFilehash,
            size: params.size,
            mimetype: 'audio/ogg; codecs=opus',
            duration: Math.max(1, Math.round(params.durationSec))
        };
    }

    function getInternalSpec(specObj) {
        var rec = asRecord(specObj);
        return rec ? asRecord(rec.internalSpec) : null;
    }

    function findFieldByTag(spec, targetTag) {
        if (!spec) {
            return null;
        }
        var keys = Object.keys(spec);
        for (var i = 0; i < keys.length; i++) {
            var entry = spec[keys[i]];
            if (Array.isArray(entry) && entry[0] === targetTag) {
                return keys[i];
            }
        }
        return null;
    }

    function getNestedFieldInternalSpec(spec, fieldName) {
        if (!spec) {
            return null;
        }
        var entry = spec[fieldName];
        if (!Array.isArray(entry) || entry.length < 3) {
            return null;
        }
        return getInternalSpec(entry[2]);
    }

    function inspectE2ESpecFieldNames(e2eModule) {
        var root = (e2eModule && !e2eModule.MessageSpec && asRecord(e2eModule.default))
            ? asRecord(e2eModule.default)
            : e2eModule;

        var messageSpec = getInternalSpec(root && root.MessageSpec);
        var discoveredWrapper = findFieldByTag(messageSpec, 134);
        var wrapperField = discoveredWrapper || 'audioStickerMessage';
        var hasWrapperInSpec = discoveredWrapper !== null;

        var stickerField = findFieldByTag(messageSpec, 26) || 'stickerMessage';

        var futureProofSpec =
            getInternalSpec(root && root.FutureProofMessageSpec) ||
            getNestedFieldInternalSpec(messageSpec, wrapperField);
        var innerMessageField = findFieldByTag(futureProofSpec, 1) || 'message';

        var stickerSpec =
            getInternalSpec(root && root.StickerMessageSpec) ||
            getInternalSpec(root && root.Message$StickerMessageSpec) ||
            getNestedFieldInternalSpec(messageSpec, stickerField);

        var discoveredAudio = findFieldByTag(stickerSpec, 26);
        var audioField = discoveredAudio || 'audioMessage';
        var hasAudioInStickerSpec = discoveredAudio !== null;

        var premiumField = findFieldByTag(stickerSpec, 24) || 'premium';
        var emojisField = findFieldByTag(stickerSpec, 25) || 'emojis';

        return {
            wrapperField: wrapperField,
            innerMessageField: innerMessageField,
            stickerField: stickerField,
            audioField: audioField,
            premiumField: premiumField,
            emojisField: emojisField,
            hasWrapperInSpec: hasWrapperInSpec,
            hasAudioInStickerSpec: hasAudioInStickerSpec
        };
    }

    hookState.fieldNames = inspectE2ESpecFieldNames(null);

    function normalizeNestedAudioProto(audioProto, seconds, fileLength, waveform) {
        var out = {};
        var keys = Object.keys(audioProto || {});
        for (var i = 0; i < keys.length; i++) {
            out[keys[i]] = audioProto[keys[i]];
        }
        out.mimetype = 'audio/ogg; codecs=opus';
        out.seconds = Math.max(1, Math.round(seconds));
        out.fileLength = fileLength;
        if (waveform !== undefined && out.waveform === undefined) {
            out.waveform = waveform;
        }
        delete out.ptt;
        return out;
    }

    function descendOuterWrappers(proto) {
        var current = proto;
        var seen = new Set();

        for (var depth = 0; depth < 8; depth++) {
            if (seen.has(current)) {
                break;
            }
            seen.add(current);

            var descended = false;
            for (var i = 0; i < OUTER_WRAPPER_KEYS.length; i++) {
                var wrapper = asRecord(current[OUTER_WRAPPER_KEYS[i]]);
                var inner = asRecord(wrapper && wrapper.message);
                if (inner) {
                    current = inner;
                    descended = true;
                    break;
                }
            }
            if (!descended) {
                break;
            }
        }

        return current;
    }

    function wrapStickerProtoAsAudioSticker(proto, audioMessageProto, fields, emoji) {
        var container = descendOuterWrappers(proto);
        var cleanEmoji = typeof emoji === 'string' ? emoji.trim() : '';

        var existingWrapped = asRecord(container[fields.wrapperField]);
        if (existingWrapped) {
            var innerMsg = asRecord(existingWrapped[fields.innerMessageField]);
            var innerSticker = asRecord(innerMsg && innerMsg[fields.stickerField]);
            if (innerSticker) {
                var existingAudio = asRecord(innerSticker[fields.audioField]);
                if (existingAudio) {
                    existingAudio.mimetype = 'audio/ogg; codecs=opus';
                    delete existingAudio.ptt;
                } else {
                    innerSticker[fields.audioField] = audioMessageProto;
                }
                if (innerSticker[fields.premiumField] === undefined) {
                    innerSticker[fields.premiumField] = 0;
                }
                if (cleanEmoji && innerSticker[fields.emojisField] === undefined) {
                    innerSticker[fields.emojisField] = cleanEmoji;
                }
            }
            return proto;
        }

        var stickerMsg = asRecord(container[fields.stickerField]);
        if (!stickerMsg) {
            return proto;
        }

        stickerMsg[fields.audioField] = audioMessageProto;
        if (stickerMsg[fields.premiumField] === undefined) {
            stickerMsg[fields.premiumField] = 0;
        }
        if (cleanEmoji && stickerMsg[fields.emojisField] === undefined) {
            stickerMsg[fields.emojisField] = cleanEmoji;
        }

        delete container[fields.stickerField];
        var innerWrapper = {};
        innerWrapper[fields.stickerField] = stickerMsg;
        var outerWrapper = {};
        outerWrapper[fields.innerMessageField] = innerWrapper;
        container[fields.wrapperField] = outerWrapper;

        return proto;
    }

    function unwrapAudioStickerProto(proto, wrapperField, innerMessageField) {
        var root = asRecord(proto);
        if (!root) {
            return null;
        }
        var wf = wrapperField || 'audioStickerMessage';
        var imf = innerMessageField || 'message';
        var container = descendOuterWrappers(root);
        var wrapped = asRecord(container[wf]);
        return asRecord(wrapped && wrapped[imf]);
    }

    function getCometRequire() {
        return typeof window.require === 'function' ? window.require : null;
    }

    function getModulesMap(req) {
        if (!req) {
            return null;
        }
        try {
            var dbg = req('__debug');
            if (dbg && dbg.modulesMap && typeof dbg.modulesMap === 'object') {
                return dbg.modulesMap;
            }
        } catch (e) {
            // Non-Comet environment
        }
        return null;
    }

    function safeRequire(req, id, modulesMap) {
        if (!req) {
            return null;
        }
        if (modulesMap && !Object.prototype.hasOwnProperty.call(modulesMap, id)) {
            return null;
        }
        try {
            var mod = req(id);
            if (mod && (typeof mod === 'object' || typeof mod === 'function')) {
                return mod;
            }
        } catch (e) {
            // Fall through to already-initialized modulesMap exports if available
        }
        if (modulesMap) {
            var rec = modulesMap[id];
            if (rec && rec.factoryFinished !== false) {
                var loaded = rec.defaultExport || rec.exports || (rec.publicModule && rec.publicModule.exports);
                if (loaded && typeof loaded === 'object' && loaded.default &&
                    (typeof loaded.default === 'object' || typeof loaded.default === 'function') &&
                    Object.keys(loaded).length === 1) {
                    loaded = loaded.default;
                }
                if (loaded && (typeof loaded === 'object' || typeof loaded === 'function')) {
                    return loaded;
                }
            }
        }
        return null;
    }

    function findModuleWithExport(req, modulesMap, exportName, exactNames, namePattern) {
        for (var i = 0; i < exactNames.length; i++) {
            var name = exactNames[i];
            var mod = safeRequire(req, name, modulesMap);
            if (mod && typeof mod[exportName] === 'function') {
                return { moduleId: name, mod: mod };
            }
        }
        if (!modulesMap) {
            return null;
        }
        var ids = Object.keys(modulesMap);
        for (var j = 0; j < ids.length; j++) {
            var id = ids[j];
            if (!/^(?:use)?WA/.test(id)) {
                continue;
            }
            var entry = modulesMap[id];
            if (entry && entry.factoryFinished === false) {
                continue;
            }
            var exp = entry && (entry.exports || (entry.publicModule && entry.publicModule.exports));
            if (exp && typeof exp[exportName] === 'function') {
                return { moduleId: id, mod: exp };
            }
        }
        for (var k = 0; k < ids.length; k++) {
            var id2 = ids[k];
            if (!namePattern.test(id2)) {
                continue;
            }
            var mod2 = safeRequire(req, id2, modulesMap);
            if (mod2 && typeof mod2[exportName] === 'function') {
                return { moduleId: id2, mod: mod2 };
            }
        }
        return null;
    }

    function isE2EModule(mod) {
        return Boolean(mod && mod.MessageSpec && (mod.StickerMessageSpec || mod.Message$StickerMessageSpec));
    }

    function findProtobufsE2EModule(req, modulesMap) {
        var hints = ['WAWebProtobufsE2E.pb', 'WAWebProtobufsE2E'];
        for (var i = 0; i < hints.length; i++) {
            var mod = safeRequire(req, hints[i], modulesMap);
            if (isE2EModule(mod)) {
                return mod;
            }
        }
        if (!modulesMap) {
            return null;
        }
        var ids = Object.keys(modulesMap);
        for (var j = 0; j < ids.length; j++) {
            if (!/^WAWeb/.test(ids[j])) {
                continue;
            }
            var entry = modulesMap[ids[j]];
            if (entry && entry.factoryFinished === false) {
                continue;
            }
            var exp = entry && (entry.exports || (entry.publicModule && entry.publicModule.exports));
            if (isE2EModule(exp)) {
                return exp;
            }
        }
        for (var k = 0; k < ids.length; k++) {
            if (!/^WAWeb.*Proto.*E2E/i.test(ids[k])) {
                continue;
            }
            var mod2 = safeRequire(req, ids[k], modulesMap);
            if (isE2EModule(mod2)) {
                return mod2;
            }
        }
        return null;
    }

    function resolveOpaqueData(mod) {
        if (!mod) {
            return null;
        }
        var candidate = typeof mod.createFromData === 'function' ? mod : (mod.OpaqueData || mod.default);
        if (candidate && (typeof candidate === 'object' || typeof candidate === 'function') &&
            typeof candidate.createFromData === 'function') {
            return candidate;
        }
        return null;
    }

    function resolveMsgKey(mod) {
        if (!mod) {
            return null;
        }
        var candidate = typeof mod === 'function' ? mod : (mod.MsgKey || mod.default);
        if (typeof candidate === 'function' && typeof candidate.newId === 'function') {
            return candidate;
        }
        return null;
    }

    function resolvePrepRawMedia(req, modulesMap) {
        var prepRawMod = safeRequire(req, 'WAWebPrepRawMedia', modulesMap);
        if (prepRawMod && typeof prepRawMod.prepRawMedia === 'function') {
            return prepRawMod.prepRawMedia;
        }
        var mediaPrepMod = safeRequire(req, 'WAWebMediaPrep', modulesMap);
        if (mediaPrepMod && typeof mediaPrepMod.prepRawMedia === 'function') {
            return mediaPrepMod.prepRawMedia;
        }
        return null;
    }

    function pickActiveFromCollection(col) {
        if (!col || typeof col !== 'object') {
            return null;
        }
        if (typeof col.getActive === 'function') {
            var active = col.getActive();
            if (active) {
                return active;
            }
        }
        if (typeof col.findFirst === 'function') {
            var active2 = col.findFirst(function (m) { return Boolean(m && m.active); });
            if (active2) {
                return active2;
            }
        }
        if (typeof col.getModelsArray === 'function') {
            var models = col.getModelsArray();
            for (var i = 0; i < models.length; i++) {
                if (models[i] && models[i].active) {
                    return models[i];
                }
            }
        }
        return null;
    }

    function findActiveChat(req, modulesMap) {
        var collectionsMod = safeRequire(req, 'WAWebCollections', modulesMap);
        var chatCollectionMod = safeRequire(req, 'WAWebChatCollection', modulesMap);
        var chatModelMod = safeRequire(req, 'WAWebChatModel', modulesMap);

        var candidates = [
            collectionsMod && collectionsMod.Chat,
            chatCollectionMod && chatCollectionMod.ChatCollection,
            chatCollectionMod && chatCollectionMod.default,
            chatModelMod && chatModelMod.ChatCollection,
            collectionsMod && collectionsMod.WAWebNewsletterCollection,
            collectionsMod && collectionsMod.Newsletter
        ];

        for (var i = 0; i < candidates.length; i++) {
            var active = pickActiveFromCollection(candidates[i]);
            if (active) {
                return active;
            }
        }
        return null;
    }

    function uint8ArrayToBase64(bytes) {
        var chunkSize = 0x8000;
        var chunks = [];
        for (var offset = 0; offset < bytes.length; offset += chunkSize) {
            chunks.push(String.fromCharCode.apply(null, bytes.subarray(offset, offset + chunkSize)));
        }
        return btoa(chunks.join(''));
    }

    function base64ToUint8Array(base64) {
        var commaIdx = base64.indexOf(',');
        var clean = commaIdx >= 0 ? base64.slice(commaIdx + 1) : base64;
        var binary = atob(clean);
        var bytes = new Uint8Array(new ArrayBuffer(binary.length));
        for (var i = 0; i < binary.length; i++) {
            bytes[i] = binary.charCodeAt(i);
        }
        return bytes;
    }

    function sha256Base64(bytes) {
        var copy = bytes.slice();
        return crypto.subtle.digest('SHA-256', copy.buffer).then(function (digest) {
            return uint8ArrayToBase64(new Uint8Array(digest));
        });
    }

    function randomMediaKeyBase64() {
        var bytes = new Uint8Array(32);
        crypto.getRandomValues(bytes);
        return uint8ArrayToBase64(bytes);
    }

    function getUploadQpl(req, modulesMap, uploadType, byteLength) {
        var qplMod = safeRequire(req, 'WAWebStartMediaUploadQpl', modulesMap);
        if (!qplMod || typeof qplMod.startMediaUploadQpl !== 'function') {
            return undefined;
        }
        try {
            var opts = { entryPoint: 'MediaUpload' };
            if (uploadType) {
                opts.mediaType = uploadType;
            }
            if (typeof byteLength === 'number') {
                opts.byteLength = byteLength;
            }
            return qplMod.startMediaUploadQpl(opts);
        } catch (e) {
            return undefined;
        }
    }

    function getUploadOrigin(req, modulesMap) {
        var originMod = safeRequire(req, 'WAWebWamEnumUploadOriginType', modulesMap);
        var types = originMod && originMod.UPLOAD_ORIGIN_TYPE;
        if (types && typeof types === 'object') {
            if (types.STICKER_WEB !== undefined) {
                return types.STICKER_WEB;
            }
            if (types.UNKNOWN !== undefined) {
                return types.UNKNOWN;
            }
        }
        return 1;
    }

    function errorMessage(err) {
        return err instanceof Error ? err.message : String(err);
    }

    function uploadViaUploadManager(req, modulesMap, file, bytes, uploadType) {
        var uploadManager = safeRequire(req, 'WAWebUploadManager', modulesMap);
        if (!uploadManager || typeof uploadManager.encryptAndUpload !== 'function') {
            return Promise.reject(new Error('WAWebUploadManager.encryptAndUpload unavailable'));
        }

        return sha256Base64(bytes).then(function (filehash) {
            var mediaKey = randomMediaKeyBase64();
            var uploadQpl = getUploadQpl(req, modulesMap, uploadType, bytes.byteLength);
            var controller = new AbortController();
            var args = {
                blob: file,
                type: uploadType,
                signal: controller.signal,
                mediaKey: mediaKey,
                uploadOrigin: getUploadOrigin(req, modulesMap),
                fileOrigin: null,
                userUploadAttemptCount: 0,
                forwardedFromWeb: false,
                isViewOnce: false
            };
            if (uploadQpl !== undefined) {
                args.uploadQpl = uploadQpl;
            }
            return uploadManager.encryptAndUpload(args).then(function (uploadedInfo) {
                return {
                    url: uploadedInfo.url || uploadedInfo.mmsUrl || uploadedInfo.clientUrl ||
                        uploadedInfo.deprecatedMms3Url,
                    directPath: uploadedInfo.directPath,
                    mediaKey: uploadedInfo.mediaKey || mediaKey,
                    mediaKeyTimestamp: normalizeUnixSeconds(uploadedInfo.mediaKeyTimestamp),
                    encFilehash: uploadedInfo.encFilehash || uploadedInfo.uploadhash || uploadedInfo.uploadHash,
                    filehash: uploadedInfo.filehash || filehash,
                    sidecar: uploadedInfo.sidecar || uploadedInfo.streamingSidecar,
                    rawInfo: uploadedInfo
                };
            });
        });
    }

    function prepareAndUploadAudioViaMmsV4(req, modulesMap, file, mimeType) {
        var OpaqueData = resolveOpaqueData(safeRequire(req, 'WAWebMediaOpaqueData', modulesMap));
        var prepRawMedia = resolvePrepRawMedia(req, modulesMap);
        var mediaStorage = safeRequire(req, 'WAWebMediaStorage', modulesMap);
        var mmsTypes = safeRequire(req, 'WAWebMmsMediaTypes', modulesMap);
        var mmsUpload = safeRequire(req, 'WAWebMediaMmsV4Upload', modulesMap);

        if (!OpaqueData || !prepRawMedia ||
            !mediaStorage || typeof mediaStorage.getOrCreateMediaObject !== 'function' ||
            !mmsTypes || typeof mmsTypes.msgToMediaType !== 'function' ||
            !mmsUpload || typeof mmsUpload.uploadMedia !== 'function') {
            return Promise.reject(new Error('WAWebMediaStorage/MmsV4Upload modules unavailable'));
        }

        return OpaqueData.createFromData(file, mimeType).then(function (opaqueData) {
            var mediaPrep = prepRawMedia(opaqueData, { isAudio: true, isPtt: false });
            return mediaPrep.waitForPrep().then(function (mediaData) {
                var filehash = mediaData.filehash;
                if (!filehash) {
                    throw new Error('mediaData.filehash missing after waitForPrep');
                }
                var mediaObject = mediaStorage.getOrCreateMediaObject(filehash);
                var mediaType = mmsTypes.msgToMediaType({
                    type: mediaData.type,
                    isGif: mediaData.isGif,
                    isNewsletter: false
                });

                var blobObj = mediaData.mediaBlob;
                var ensureBlob = (!blobObj || typeof blobObj.url !== 'function')
                    ? OpaqueData.createFromData(mediaData.mediaBlob || file, (blobObj && blobObj.type) || mimeType)
                        .then(function (b) { mediaData.mediaBlob = b; })
                    : Promise.resolve();

                return ensureBlob.then(function () {
                    var readyBlob = mediaData.mediaBlob;
                    if (readyBlob && typeof readyBlob.url === 'function') {
                        mediaData.renderableUrl = readyBlob.url();
                    }
                    var mediaJson = typeof mediaData.toJSON === 'function'
                        ? mediaData.toJSON()
                        : Object.assign({}, mediaData);
                    if (typeof mediaObject.consolidate === 'function') {
                        mediaObject.consolidate(mediaJson);
                    }
                    if (readyBlob && typeof readyBlob.autorelease === 'function') {
                        readyBlob.autorelease();
                    }

                    return mmsUpload.uploadMedia({
                        mimetype: mediaData.mimetype,
                        mediaObject: mediaObject,
                        mediaType: mediaType
                    }).then(function (uploaded) {
                        var mediaEntry = uploaded && uploaded.mediaEntry;
                        if (!mediaEntry) {
                            throw new Error('uploadMedia returned empty mediaEntry');
                        }
                        return { mediaObject: mediaObject, mediaEntry: mediaEntry };
                    });
                });
            });
        });
    }

    function validateUploadedAudio(res) {
        var missing = [];
        if (typeof res.url !== 'string' || !res.url) missing.push('url');
        if (typeof res.directPath !== 'string' || !res.directPath) missing.push('directPath');
        if (typeof res.mediaKey !== 'string' || !res.mediaKey) missing.push('mediaKey');
        if (typeof res.encFilehash !== 'string' || !res.encFilehash) missing.push('encFilehash');
        if (typeof res.filehash !== 'string' || !res.filehash) missing.push('filehash');
        if (missing.length > 0) {
            throw new Error('Uploaded audio missing required fields: ' + missing.join(', '));
        }
        return res;
    }

    function uploadAudioForSticker(req, modulesMap, oggFile, oggBytes) {
        var errors = [];
        return uploadViaUploadManager(req, modulesMap, oggFile, oggBytes, 'audio')
            .then(validateUploadedAudio)
            .catch(function (err) {
                errors.push('uploadManager: ' + errorMessage(err));
                return sha256Base64(oggBytes).then(function (filehash) {
                    return prepareAndUploadAudioViaMmsV4(req, modulesMap, oggFile, 'audio/ogg; codecs=opus')
                        .then(function (res) {
                            var entry = res.mediaEntry;
                            return validateUploadedAudio({
                                url: entry.mmsUrl || entry.deprecatedMms3Url,
                                directPath: entry.directPath,
                                mediaKey: entry.mediaKey,
                                mediaKeyTimestamp: normalizeUnixSeconds(entry.mediaKeyTimestamp),
                                encFilehash: entry.encFilehash || entry.uploadHash,
                                filehash: res.mediaObject.filehash || filehash,
                                sidecar: entry.sidecar,
                                rawInfo: entry
                            });
                        });
                });
            })
            .catch(function (err2) {
                errors.push('mmsV4: ' + errorMessage(err2));
                throw new Error(errors.join(' | '));
            });
    }

    function wrapExportedFunction(mod, exportName, wrapperFactory) {
        var orig = mod[exportName];
        if (typeof orig !== 'function') {
            return { ok: false };
        }
        var boundOrig = orig.bind(mod);
        var wrapped = wrapperFactory(boundOrig);

        try {
            mod[exportName] = wrapped;
            if (mod[exportName] === wrapped) {
                return { ok: true, orig: boundOrig };
            }
        } catch (e) {
            // Try defineProperty fallback
        }

        try {
            var desc = Object.getOwnPropertyDescriptor(mod, exportName);
            if (!desc || desc.configurable) {
                Object.defineProperty(mod, exportName, {
                    configurable: true,
                    enumerable: desc ? desc.enumerable : true,
                    value: wrapped,
                    writable: true
                });
                if (mod[exportName] === wrapped) {
                    return { ok: true, orig: boundOrig };
                }
            }
        } catch (e2) {
            // Non-configurable property
        }

        return { ok: false };
    }

    function extractMsgIds(msg, proto) {
        var ids = [];
        function pushStr(val) {
            if (typeof val === 'string' && val) {
                ids.push(val);
            }
        }
        function pushKey(key) {
            if (typeof key === 'string' && key) {
                ids.push(key);
                return;
            }
            if (key && typeof key === 'object') {
                pushStr(key.id);
                pushStr(key._serialized);
                pushStr(key.$1);
            }
        }

        if (msg && typeof msg === 'object') {
            pushKey(msg.id);
            pushKey(msg.__x_id);
            pushStr(msg.directPath);
            pushStr(msg.filehash);
            if (msg.data && typeof msg.data === 'object') {
                pushKey(msg.data.id);
                pushStr(msg.data.directPath);
                pushStr(msg.data.filehash);
            }
        }

        if (proto && typeof proto === 'object') {
            var f = hookState.fieldNames;
            var directSticker = proto[f.stickerField] || proto.stickerMessage;
            pushStr(directSticker && directSticker.directPath);

            var wrapped = proto[f.wrapperField] || proto.audioStickerMessage;
            var innerMsg = wrapped && wrapped[f.innerMessageField];
            var innerSticker = innerMsg && (innerMsg[f.stickerField] || innerMsg.stickerMessage);
            pushStr(innerSticker && innerSticker.directPath);
        }

        return ids;
    }

    function findPendingAudioEntry(msg, proto) {
        var ids = extractMsgIds(msg, proto);
        for (var i = 0; i < ids.length; i++) {
            var entry = pendingAudioStickers.get(ids[i]);
            if (entry) {
                return entry;
            }
        }
        return null;
    }

    function toMatchingBinary(bytes, preferArrayBuffer) {
        if (preferArrayBuffer) {
            return bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength);
        }
        return bytes;
    }

    function findAudioSpecFieldByTag(e2eModule, tag, fallback) {
        var root = (e2eModule && !e2eModule.AudioMessageSpec && e2eModule.default && typeof e2eModule.default === 'object')
            ? e2eModule.default
            : e2eModule;
        var audioSpec = root && (root.AudioMessageSpec || root.Message$AudioMessageSpec);
        var specMap = audioSpec && audioSpec.internalSpec;
        if (specMap && typeof specMap === 'object') {
            var names = Object.keys(specMap);
            for (var i = 0; i < names.length; i++) {
                var entry = specMap[names[i]];
                if (Array.isArray(entry) && entry[0] === tag) {
                    return names[i];
                }
            }
        }
        return fallback;
    }

    function findStickerSampleBinaryPref(proto, fields) {
        var wrapped = proto[fields.wrapperField];
        var innerMsg = wrapped && wrapped[fields.innerMessageField];
        var sticker = proto[fields.stickerField] || (innerMsg && innerMsg[fields.stickerField]);
        var sample = sticker && (sticker.fileSha256 || sticker.fileSHA256 || sticker.mediaKey);
        return sample instanceof ArrayBuffer;
    }

    function buildDirectAudioProto(proto, entry) {
        var e2e = hookState.e2eModule;
        var preferArrayBuffer = findStickerSampleBinaryPref(proto, hookState.fieldNames);
        function f(tag, fallback) {
            return findAudioSpecFieldByTag(e2e, tag, fallback);
        }

        var audioProto = {};
        audioProto[f(1, 'url')] = entry.audioUpload.url || '';
        audioProto[f(2, 'mimetype')] = 'audio/ogg; codecs=opus';
        audioProto[f(3, 'fileSha256')] = toMatchingBinary(
            base64ToUint8Array(entry.audioUpload.filehash),
            preferArrayBuffer
        );
        audioProto[f(4, 'fileLength')] = entry.fileLength;
        audioProto[f(5, 'seconds')] = Math.max(1, Math.round(entry.seconds));

        if (entry.audioUpload.mediaKey) {
            audioProto[f(7, 'mediaKey')] = toMatchingBinary(
                base64ToUint8Array(entry.audioUpload.mediaKey),
                preferArrayBuffer
            );
        }
        if (entry.audioUpload.encFilehash) {
            audioProto[f(8, 'fileEncSha256')] = toMatchingBinary(
                base64ToUint8Array(entry.audioUpload.encFilehash),
                preferArrayBuffer
            );
        }
        if (entry.audioUpload.directPath) {
            audioProto[f(9, 'directPath')] = entry.audioUpload.directPath;
        }
        if (entry.audioUpload.mediaKeyTimestamp !== undefined) {
            audioProto[f(10, 'mediaKeyTimestamp')] = entry.audioUpload.mediaKeyTimestamp;
        }
        if (entry.audioUpload.sidecar) {
            var sidecarVal = entry.audioUpload.sidecar;
            if (typeof sidecarVal === 'string') {
                audioProto[f(18, 'streamingSidecar')] = toMatchingBinary(
                    base64ToUint8Array(sidecarVal),
                    preferArrayBuffer
                );
            } else if (sidecarVal instanceof Uint8Array) {
                var copy = new Uint8Array(new ArrayBuffer(sidecarVal.length));
                copy.set(sidecarVal);
                audioProto[f(18, 'streamingSidecar')] = toMatchingBinary(copy, preferArrayBuffer);
            } else {
                audioProto[f(18, 'streamingSidecar')] = sidecarVal;
            }
        }
        if (entry.waveform) {
            var wfCopy = new Uint8Array(new ArrayBuffer(entry.waveform.length));
            wfCopy.set(entry.waveform);
            audioProto[f(19, 'waveform')] = toMatchingBinary(wfCopy, preferArrayBuffer);
        }

        return normalizeNestedAudioProto(audioProto, entry.seconds, entry.fileLength, entry.waveform);
    }

    function installAudioStickerHooks(req, modulesMap) {
        if (!hookState.e2eModule) {
            hookState.e2eModule = findProtobufsE2EModule(req, modulesMap);
            hookState.fieldNames = inspectE2ESpecFieldNames(hookState.e2eModule);
        }

        if (!hookState.createMsgHooked) {
            var createProtoFound = findModuleWithExport(
                req,
                modulesMap,
                'createMsgProtobuf',
                ['WAWebE2EProtoGenerator', 'WAWebCreateMsgProtobuf', 'WAWebMsgProtobuf', 'WAWebProtobufCreateMsg'],
                /^WAWeb.*Proto/i
            );
            if (createProtoFound) {
                var res = wrapExportedFunction(
                    createProtoFound.mod,
                    'createMsgProtobuf',
                    function (orig) {
                        hookState.origCreateMsgProtobuf = orig;
                        return function wrappedCreateMsgProtobuf() {
                            var args = Array.prototype.slice.call(arguments);
                            var proto = orig.apply(null, args);
                            if (!proto || typeof proto !== 'object') {
                                return proto;
                            }

                            var entry = findPendingAudioEntry(args[0], proto);
                            if (!entry) {
                                return proto;
                            }

                            var innerNative = unwrapAudioStickerProto(
                                proto,
                                hookState.fieldNames.wrapperField,
                                hookState.fieldNames.innerMessageField
                            );
                            var nativeSticker = innerNative && innerNative[hookState.fieldNames.stickerField];
                            if (nativeSticker && nativeSticker[hookState.fieldNames.audioField]) {
                                return wrapStickerProtoAsAudioSticker(
                                    proto,
                                    {},
                                    hookState.fieldNames,
                                    entry.emoji
                                );
                            }

                            var audioMessageProto = null;
                            try {
                                var synthProto = orig(entry.syntheticAudioMsg);
                                var rawAudio = synthProto && synthProto.audioMessage;
                                if (rawAudio && (rawAudio.directPath || rawAudio.mediaKey || rawAudio.url || rawAudio.URL)) {
                                    var preferArrayBuffer = findStickerSampleBinaryPref(proto, hookState.fieldNames);
                                    var wfVal;
                                    if (entry.waveform) {
                                        var wfCopy = new Uint8Array(new ArrayBuffer(entry.waveform.length));
                                        wfCopy.set(entry.waveform);
                                        wfVal = toMatchingBinary(wfCopy, preferArrayBuffer);
                                    }
                                    audioMessageProto = normalizeNestedAudioProto(
                                        rawAudio,
                                        entry.seconds,
                                        entry.fileLength,
                                        wfVal
                                    );
                                }
                            } catch (e) {
                                audioMessageProto = null;
                            }

                            if (!audioMessageProto) {
                                audioMessageProto = buildDirectAudioProto(proto, entry);
                            }

                            return wrapStickerProtoAsAudioSticker(
                                proto,
                                audioMessageProto,
                                hookState.fieldNames,
                                entry.emoji
                            );
                        };
                    }
                );
                hookState.createMsgHooked = res.ok;
                if (!res.ok) {
                    hookState.lastError = 'Cannot wrap createMsgProtobuf in ' + createProtoFound.moduleId;
                }
            } else {
                hookState.lastError = 'createMsgProtobuf module not found in Comet store';
            }
        }

        if (!hookState.mediaTypeHooked) {
            var mediaTypeFound = findModuleWithExport(
                req,
                modulesMap,
                'mediaTypeFromProtobuf',
                ['WAWebMediaTypeFromProtobuf'],
                /^WAWeb.*Proto/i
            );
            if (mediaTypeFound) {
                var resMt = wrapExportedFunction(
                    mediaTypeFound.mod,
                    'mediaTypeFromProtobuf',
                    function (orig) {
                        return function wrappedMediaTypeFromProtobuf() {
                            var args = Array.prototype.slice.call(arguments);
                            var inner = unwrapAudioStickerProto(
                                args[0],
                                hookState.fieldNames.wrapperField,
                                hookState.fieldNames.innerMessageField
                            );
                            if (inner) {
                                var out = orig(inner);
                                return out !== undefined && out !== null ? out : 'sticker';
                            }
                            return orig.apply(null, args);
                        };
                    }
                );
                hookState.mediaTypeHooked = resMt.ok;
            }
        }

        if (!hookState.typeAttrHooked) {
            var typeAttrFound = findModuleWithExport(
                req,
                modulesMap,
                'typeAttributeFromProtobuf',
                ['WAWebTypeAttributeFromProtobuf'],
                /^WAWeb.*Proto/i
            );
            if (typeAttrFound) {
                var resTa = wrapExportedFunction(
                    typeAttrFound.mod,
                    'typeAttributeFromProtobuf',
                    function (orig) {
                        return function wrappedTypeAttributeFromProtobuf() {
                            var args = Array.prototype.slice.call(arguments);
                            var inner = unwrapAudioStickerProto(
                                args[0],
                                hookState.fieldNames.wrapperField,
                                hookState.fieldNames.innerMessageField
                            );
                            if (inner) {
                                var out = orig(inner);
                                return out !== undefined && out !== null ? out : 'media';
                            }
                            return orig.apply(null, args);
                        };
                    }
                );
                hookState.typeAttrHooked = resTa.ok;
            }
        }

        return hookState;
    }

    function buildBaseOutgoingMessage(req, modulesMap, chat) {
        var mePrefs = safeRequire(req, 'WAWebUserPrefsMeUser', modulesMap);
        var widFactory = safeRequire(req, 'WAWebWidFactory', modulesMap);
        var MsgKey = resolveMsgKey(safeRequire(req, 'WAWebMsgKey', modulesMap));
        if (!MsgKey) {
            return Promise.reject(new Error('WAWebMsgKey module unavailable'));
        }

        var lidUser = mePrefs && typeof mePrefs.getMaybeMeLidUser === 'function' ? mePrefs.getMaybeMeLidUser() : null;
        var meUser = mePrefs && typeof mePrefs.getMaybeMePnUser === 'function' ? mePrefs.getMaybeMePnUser() : null;

        var chatId = chat.id;
        var isGroup = chatId && typeof chatId.isGroup === 'function' ? chatId.isGroup() : false;
        var isLid = chatId && typeof chatId.isLid === 'function' ? chatId.isLid() : false;
        var isStatus = chatId && typeof chatId.isStatus === 'function' ? chatId.isStatus() : false;

        var groupMeta = chat.groupMetadata;
        var from = isGroup
            ? (groupMeta && groupMeta.isLidAddressingMode ? lidUser : meUser)
            : (isLid ? lidUser : meUser);
        from = from || lidUser || meUser;
        if (!from) {
            return Promise.reject(new Error('Could not resolve active sender WID'));
        }

        var participant;
        if (isGroup || isStatus) {
            participant = (widFactory && typeof widFactory.asUserWidOrThrow === 'function')
                ? widFactory.asUserWidOrThrow(from)
                : from;
        }

        return MsgKey.newId().then(function (newId) {
            var newMsgKey = new MsgKey({
                from: from,
                to: chat.id,
                id: newId,
                participant: participant,
                selfDir: 'out'
            });

            var ephemeralMod = safeRequire(req, 'WAWebGetEphemeralFieldsMsgActionsUtils', modulesMap);
            var ephemeralFields = (ephemeralMod && typeof ephemeralMod.getEphemeralFields === 'function')
                ? (ephemeralMod.getEphemeralFields(chat) || {})
                : {};

            return Object.assign(
                {
                    id: newMsgKey,
                    ack: 0,
                    from: from,
                    to: chat.id,
                    local: true,
                    self: 'out',
                    t: Math.floor(Date.now() / 1000),
                    isNewMsg: true
                },
                ephemeralFields
            );
        });
    }

    function cacheStickerBlobInMemory(req, modulesMap, filehash, webpBlob) {
        if (!filehash || !webpBlob) {
            return false;
        }
        var cacheMod = safeRequire(req, 'WAWebMediaInMemoryBlobCache', modulesMap);
        var cache = cacheMod && (cacheMod.InMemoryMediaBlobCache || cacheMod);
        if (cache && typeof cache.put === 'function') {
            try {
                cache.put(filehash, webpBlob);
                return true;
            } catch (e) {
                // Ignore cache errors
            }
        }
        return false;
    }

    function makeStickerBeforeSend(req, modulesMap, webpFile, filehash, webpInfo, emojis) {
        var info = webpInfo || { isAnimated: false, firstFrameLength: undefined, singleLoopDuration: 0, animationDuration: 0 };
        var emojiList = (emojis && emojis.length) ? emojis : ['🔊'];
        return function beforeSendSticker(msgModel) {
            var cached = cacheStickerBlobInMemory(req, modulesMap, filehash, webpFile);
            if (!msgModel || !msgModel.mediaData || typeof msgModel.mediaData.set !== 'function') {
                return Promise.resolve();
            }
            var patch = {
                type: 'sticker',
                mimetype: 'image/webp',
                filehash: filehash,
                isAnimated: Boolean(info.isAnimated),
                animationDuration: info.animationDuration || 0,
                singleLoopDuration: info.singleLoopDuration || 0,
                fullWidth: STICKER_SIZE,
                fullHeight: STICKER_SIZE,
                size: webpFile.size,
                emojis: emojiList,
                stickerPremiumStatus: 0,
                mediaStage: 'RESOLVED'
            };
            if (info.firstFrameLength) {
                patch.firstFrameLength = info.firstFrameLength;
            }

            var mediaTypes = safeRequire(req, 'WAWebMediaTypes', modulesMap);
            var resolvedMediaStage = mediaTypes && mediaTypes.MediaDataStage && mediaTypes.MediaDataStage.RESOLVED;
            if (resolvedMediaStage !== undefined) {
                patch.mediaStage = resolvedMediaStage;
            }

            var finalize = function () {
                msgModel.mediaData.set(patch);
                if (msgModel.mediaObject && typeof msgModel.mediaObject.consolidate === 'function') {
                    var moPatch = Object.assign({}, patch);
                    var resolvedDownload = mediaTypes && mediaTypes.DownloadStage && mediaTypes.DownloadStage.RESOLVED;
                    var uploadedStage = mediaTypes && mediaTypes.UploadStage && mediaTypes.UploadStage.UPLOADED;
                    if (resolvedDownload !== undefined) {
                        moPatch.downloadStage = resolvedDownload;
                    }
                    if (uploadedStage !== undefined) {
                        moPatch.uploadStage = uploadedStage;
                    }
                    delete moPatch.type;
                    delete moPatch.mediaStage;
                    try {
                        msgModel.mediaObject.consolidate(moPatch);
                    } catch (e) {
                        // Ignore consolidation error; mediaData is already populated
                    }
                }
            };

            if (cached) {
                var gatherMod = safeRequire(req, 'WAWebMediaGatherAndSetMetadataNoOpaque', modulesMap);
                if (msgModel.mediaObject && gatherMod && typeof gatherMod.gatherAndSetMetadataNoOpaque === 'function') {
                    return Promise.resolve(gatherMod.gatherAndSetMetadataNoOpaque(msgModel.mediaObject, webpFile))
                        .catch(function () {})
                        .then(finalize);
                }
                finalize();
                return Promise.resolve();
            }

            var OpaqueData = resolveOpaqueData(safeRequire(req, 'WAWebMediaOpaqueData', modulesMap));
            if (OpaqueData) {
                return OpaqueData.createFromData(webpFile, 'image/webp').then(function (blob) {
                    patch.mediaBlob = blob;
                    if (blob && typeof blob.url === 'function') {
                        patch.renderableUrl = blob.url();
                    }
                    finalize();
                }).catch(function () {
                    finalize();
                });
            }
            finalize();
            return Promise.resolve();
        };
    }

    function dispatchAddAndSend(sendAction, chat, message, onQueued, beforeSend) {
        if (!sendAction || typeof sendAction.addAndSendMsgToChat !== 'function') {
            return Promise.reject(new Error('WAWebSendMsgChatAction.addAndSendMsgToChat unavailable'));
        }
        var rawCall = beforeSend
            ? sendAction.addAndSendMsgToChat(chat, message, beforeSend)
            : sendAction.addAndSendMsgToChat(chat, message);
        return Promise.resolve(rawCall).then(function (rawResult) {
            if (!Array.isArray(rawResult)) {
                return;
            }
            var qPromise = rawResult[0]
                ? Promise.resolve(rawResult[0]).then(function () { if (onQueued) onQueued(); })
                : Promise.resolve();
            return qPromise.then(function () {
                if (!rawResult[1]) {
                    return;
                }
                return Promise.resolve(rawResult[1]).then(function (ackRes) {
                    if (ackRes && typeof ackRes === 'object' &&
                        ackRes.messageSendResult && ackRes.messageSendResult !== 'OK') {
                        throw new Error('Message rejected: ' + String(ackRes.messageSendResult));
                    }
                });
            });
        });
    }

    function sendNativeAudioSticker(webpBytes, oggBytes, durationSec, emojis) {
        var req = getCometRequire();
        var modulesMap = getModulesMap(req);
        if (!req) {
            return Promise.resolve({ ok: false, reason: 'WhatsApp Web module loader unavailable' });
        }
        var chat = findActiveChat(req, modulesMap);
        if (!chat) {
            return Promise.resolve({ ok: false, reason: 'No active chat open' });
        }
        if (chat.isNewsletter) {
            return Promise.resolve({ ok: false, reason: 'WhatsApp Channels do not support stickers with sound' });
        }
        var sendAction = safeRequire(req, 'WAWebSendMsgChatAction', modulesMap);
        if (!sendAction || typeof sendAction.addAndSendMsgToChat !== 'function') {
            return Promise.resolve({ ok: false, reason: 'WAWebSendMsgChatAction.addAndSendMsgToChat unavailable' });
        }

        installAudioStickerHooks(req, modulesMap);

        var webpCopy = webpBytes.slice();
        var oggCopy = oggBytes.slice();
        var webpFile = new File([webpCopy.buffer], 'sticker.webp', { type: 'image/webp' });
        var oggFile = new File([oggCopy.buffer], 'sticker_audio.ogg', { type: 'audio/ogg; codecs=opus' });

        return Promise.all([
            uploadViaUploadManager(req, modulesMap, webpFile, webpCopy, 'sticker'),
            uploadAudioForSticker(req, modulesMap, oggFile, oggCopy),
            generateAudioWaveform(oggCopy)
        ]).then(function (results) {
            var stickerUpload = results[0];
            var audioUpload = results[1];
            var wf = results[2];

            var seconds = Math.max(1, Math.round((wf && wf.duration) || durationSec || 1));
            var stickerAudio = buildNativeStickerAudioModel({
                directPath: audioUpload.directPath,
                url: audioUpload.url,
                mediaKey: audioUpload.mediaKey,
                mediaKeyTimestamp: audioUpload.mediaKeyTimestamp,
                filehash: audioUpload.filehash,
                encFilehash: audioUpload.encFilehash,
                size: oggCopy.length,
                durationSec: seconds
            });

            return buildBaseOutgoingMessage(req, modulesMap, chat).then(function (baseMsg) {
                var msgIds = extractMsgIds(baseMsg);
                if (!msgIds[0]) {
                    throw new Error('Could not resolve outgoing message ID');
                }

                var syntheticAudioMsg = Object.assign({}, baseMsg, {
                    type: 'audio',
                    ptt: false,
                    mimetype: 'audio/ogg; codecs=opus',
                    duration: seconds,
                    seconds: seconds,
                    filehash: audioUpload.filehash,
                    encFilehash: audioUpload.encFilehash,
                    uploadhash: audioUpload.encFilehash,
                    mediaKey: audioUpload.mediaKey,
                    mediaKeyTimestamp: audioUpload.mediaKeyTimestamp,
                    directPath: audioUpload.directPath,
                    clientUrl: audioUpload.url,
                    deprecatedMms3Url: audioUpload.url,
                    size: oggCopy.length,
                    fileLength: oggCopy.length
                });
                if (audioUpload.sidecar) {
                    syntheticAudioMsg.streamingSidecar = audioUpload.sidecar;
                }
                if (wf && wf.waveform) {
                    syntheticAudioMsg.waveform = wf.waveform;
                }

                var cleanupKeys = msgIds.slice();
                if (typeof stickerUpload.directPath === 'string' && stickerUpload.directPath) {
                    cleanupKeys.push(stickerUpload.directPath);
                }
                if (stickerUpload.filehash) {
                    cleanupKeys.push(stickerUpload.filehash);
                }

                var timerId = window.setTimeout(function () {
                    for (var i = 0; i < cleanupKeys.length; i++) {
                        pendingAudioStickers.delete(cleanupKeys[i]);
                    }
                }, 60000);

                var entry = {
                    syntheticAudioMsg: syntheticAudioMsg,
                    audioUpload: audioUpload,
                    seconds: seconds,
                    fileLength: oggCopy.length,
                    waveform: wf && wf.waveform,
                    emoji: emojis && emojis[0],
                    timerId: timerId
                };
                for (var j = 0; j < cleanupKeys.length; j++) {
                    pendingAudioStickers.set(cleanupKeys[j], entry);
                }

                var webpInfo = inspectAnimatedWebpInfo(webpCopy);
                var emojiList = (emojis && emojis.length) ? emojis : ['🔊'];
                cacheStickerBlobInMemory(req, modulesMap, stickerUpload.filehash, webpFile);
                var message = Object.assign({}, baseMsg, stickerUpload.rawInfo, {
                    id: baseMsg.id,
                    clientUrl: stickerUpload.url,
                    deprecatedMms3Url: stickerUpload.url,
                    directPath: stickerUpload.directPath,
                    mediaKey: stickerUpload.mediaKey,
                    mediaKeyTimestamp: stickerUpload.mediaKeyTimestamp,
                    encFilehash: stickerUpload.encFilehash,
                    uploadhash: stickerUpload.encFilehash,
                    size: webpFile.size,
                    type: 'sticker',
                    mimetype: 'image/webp',
                    filehash: stickerUpload.filehash,
                    width: STICKER_SIZE,
                    height: STICKER_SIZE,
                    isAnimated: webpInfo.isAnimated,
                    stickerSentTs: Date.now(),
                    stickerPremiumStatus: 0,
                    emojis: emojiList,
                    stickerAudio: stickerAudio
                });
                if (webpInfo.firstFrameLength) {
                    message.firstFrameLength = webpInfo.firstFrameLength;
                }
                delete message.__x_id;

                var queued = false;
                var beforeSend = makeStickerBeforeSend(
                    req, modulesMap, webpFile, stickerUpload.filehash, webpInfo, emojiList
                );
                return dispatchAddAndSend(sendAction, chat, message, function () { queued = true; }, beforeSend)
                    .then(function () {
                        return { ok: true, method: 'WAWebNativeStickerAudio' };
                    })
                    .catch(function (err) {
                        if (!queued) {
                            window.clearTimeout(timerId);
                            for (var k = 0; k < cleanupKeys.length; k++) {
                                pendingAudioStickers.delete(cleanupKeys[k]);
                            }
                        }
                        return { ok: false, reason: errorMessage(err) };
                    });
            });
        }).catch(function (err) {
            return { ok: false, reason: errorMessage(err) };
        });
    }

    function sendNativeAnimatedSticker(webpBytes) {
        var req = getCometRequire();
        var modulesMap = getModulesMap(req);
        if (!req) {
            return Promise.resolve({ ok: false, reason: 'WhatsApp Web module loader unavailable' });
        }
        var chat = findActiveChat(req, modulesMap);
        if (!chat) {
            return Promise.resolve({ ok: false, reason: 'No active chat open' });
        }

        var copy = webpBytes.slice();
        var animated = isAnimatedWebpBytes(copy);
        var file = new File([copy.buffer], 'sticker.webp', { type: 'image/webp' });
        var errors = [];

        var sendAction = safeRequire(req, 'WAWebSendMsgChatAction', modulesMap);
        var path1 = (!chat.isNewsletter && sendAction && typeof sendAction.addAndSendMsgToChat === 'function')
            ? uploadViaUploadManager(req, modulesMap, file, copy, 'sticker').then(function (uploaded) {
                return buildBaseOutgoingMessage(req, modulesMap, chat).then(function (baseMsg) {
                    var webpInfo = inspectAnimatedWebpInfo(copy);
                    cacheStickerBlobInMemory(req, modulesMap, uploaded.filehash, file);
                    var message = Object.assign({}, baseMsg, uploaded.rawInfo, {
                        id: baseMsg.id,
                        clientUrl: uploaded.url,
                        deprecatedMms3Url: uploaded.url,
                        directPath: uploaded.directPath,
                        mediaKey: uploaded.mediaKey,
                        mediaKeyTimestamp: uploaded.mediaKeyTimestamp,
                        encFilehash: uploaded.encFilehash,
                        uploadhash: uploaded.encFilehash,
                        size: file.size,
                        type: 'sticker',
                        mimetype: 'image/webp',
                        filehash: uploaded.filehash,
                        width: STICKER_SIZE,
                        height: STICKER_SIZE,
                        isAnimated: webpInfo.isAnimated
                    });
                    if (webpInfo.firstFrameLength) {
                        message.firstFrameLength = webpInfo.firstFrameLength;
                    }
                    delete message.__x_id;
                    var beforeSend = makeStickerBeforeSend(req, modulesMap, file, uploaded.filehash, webpInfo, []);
                    return dispatchAddAndSend(sendAction, chat, message, null, beforeSend).then(function () {
                        return { ok: true, method: 'WAWebUploadManager+addAndSendMsgToChat' };
                    });
                });
            }).catch(function (err) {
                errors.push('uploadManager: ' + errorMessage(err));
                return null;
            })
            : Promise.resolve(null);

        return path1.then(function (res1) {
            if (res1 && res1.ok) {
                return res1;
            }
            var OpaqueData = resolveOpaqueData(safeRequire(req, 'WAWebMediaOpaqueData', modulesMap));
            var prepRawMedia = resolvePrepRawMedia(req, modulesMap);
            if (!OpaqueData || !prepRawMedia) {
                errors.push('mediaPrep: WAWebMediaOpaqueData or WAWebPrepRawMedia unavailable');
                return { ok: false, reason: errors.join(' | ') };
            }
            return OpaqueData.createFromData(file, 'image/webp').then(function (opaqueData) {
                var mediaPrep = prepRawMedia(opaqueData, { asSticker: true });
                return mediaPrep.waitForPrep().then(function (mediaData) {
                    var ensureBlob = (animated && mediaData)
                        ? OpaqueData.createFromData(file, 'image/webp').then(function (b) { mediaData.mediaBlob = b; })
                        : Promise.resolve();
                    return ensureBlob.then(function () {
                        var options = { addEvenWhilePreparing: false };
                        var sendPromise = mediaPrep.sendToChat.length === 1
                            ? mediaPrep.sendToChat({ chat: chat, options: options })
                            : mediaPrep.sendToChat(chat, options);
                        return Promise.resolve(sendPromise).then(function (result) {
                            if (result && typeof result === 'object' && result.messageSendResult &&
                                result.messageSendResult !== 'OK') {
                                throw new Error('sendToChat rejected: ' + String(result.messageSendResult));
                            }
                            return { ok: true, method: 'WAWebPrepRawMedia.sendToChat' };
                        });
                    });
                });
            }).catch(function (err2) {
                errors.push('mediaPrep: ' + errorMessage(err2));
                return { ok: false, reason: errors.join(' | ') };
            });
        });
    }

    // =========================================================================
    // Section E: Seamless "Add New Sticker" Interception & Minimal Centered Modal
    // =========================================================================

    var CREATE_STICKER_PHRASE_RE =
        /\b(create|crear|criar|cr[ée]er|erstellen|crea)\b.*\bsticker\b|\bsticker\b.*\b(create|crear|criar|cr[ée]er|erstellen|crea)\b|\b(new|nuevo|nueva)\s+sticker\b/i;
    var CREATE_SHORT_LABEL_RE = /^(create|crear|criar|cr[ée]er|erstellen|crea)$/i;
    var CREATE_ICON_RE = /plus|add|create/i;
    var CREATE_STICKER_ID_RE = /mi-attach-sticker|sticker-plus-create/i;

    function isCreateStickerControl(signals) {
        if (!signals || typeof signals !== 'object') {
            return false;
        }
        var attrs = [signals.ariaLabel, signals.title, signals.testId, signals.svgTitle]
            .filter(function (v) { return typeof v === 'string' && v.trim().length > 0; })
            .join(' ');

        if (CREATE_STICKER_PHRASE_RE.test(attrs) || CREATE_STICKER_ID_RE.test(attrs)) {
            return true;
        }

        var iconNames = signals.iconNames || [];
        if (iconNames.some(function (name) { return CREATE_STICKER_ID_RE.test(name); })) {
            return true;
        }

        var trimmedText = (signals.text || '').trim();
        if (CREATE_STICKER_PHRASE_RE.test(trimmedText)) {
            return true;
        }

        if (CREATE_SHORT_LABEL_RE.test(trimmedText)) {
            var hasPlusIcon = iconNames.some(function (name) { return CREATE_ICON_RE.test(name); });
            if (signals.hasSvg === true || hasPlusIcon) {
                return true;
            }
        }

        return false;
    }

    function extractCreateControlSignals(el) {
        if (!el || typeof el.querySelectorAll !== 'function') {
            return {};
        }
        var iconNodes = el.querySelectorAll('[data-icon]');
        var iconNames = [];
        for (var i = 0; i < iconNodes.length; i++) {
            var n = iconNodes[i].getAttribute('data-icon');
            if (n) {
                iconNames.push(n);
            }
        }
        var selfIcon = el.getAttribute('data-icon');
        if (selfIcon) {
            iconNames.push(selfIcon);
        }
        var svgTitleEl = el.querySelector('svg title');
        return {
            ariaLabel: el.getAttribute('aria-label') || undefined,
            title: el.getAttribute('title') || undefined,
            testId: el.getAttribute('data-testid') || undefined,
            text: el.textContent || undefined,
            iconNames: iconNames,
            svgTitle: svgTitleEl ? svgTitleEl.textContent : undefined,
            hasSvg: Boolean(el.querySelector('svg'))
        };
    }

    function isImageOnlyAccept(accept) {
        if (typeof accept !== 'string') {
            return false;
        }
        var parts = accept.toLowerCase().split(',');
        var hasImage = false;
        for (var i = 0; i < parts.length; i++) {
            var token = parts[i].trim();
            if (!token) {
                continue;
            }
            if (token === '*' || token === '*/*') {
                return false;
            }
            if (token.indexOf('/') !== -1) {
                if (token.indexOf('image/') !== 0) {
                    return false;
                }
                hasImage = true;
                continue;
            }
            if (VIDEO_EXT_RE.test('a' + token)) {
                return false;
            }
        }
        return hasImage;
    }

    function isVideoFile(file) {
        if (!file) {
            return false;
        }
        var type = (file.type || '').toLowerCase();
        if (type.indexOf('video/') === 0) {
            return true;
        }
        if (type.indexOf('audio/') === 0 || type.indexOf('image/') === 0) {
            return false;
        }
        return VIDEO_EXT_RE.test(file.name || '');
    }

    var lastInteraction = {
        at: 0,
        inSide: false,
        isStickerCreate: false,
        stickerFlowUntil: 0
    };

    var armedState = {
        input: null,
        changeListener: null,
        disarmTimer: null,
        acceptRestoreTimer: null
    };

    function disarmInput() {
        if (armedState.input && armedState.changeListener) {
            try {
                armedState.input.removeEventListener('change', armedState.changeListener, true);
            } catch (e) {
                // Ignore if element is gone
            }
        }
        armedState.input = null;
        armedState.changeListener = null;
        if (armedState.disarmTimer !== null) {
            window.clearTimeout(armedState.disarmTimer);
            armedState.disarmTimer = null;
        }
    }

    function handleStickerFileChange(ev) {
        if (!ev || ev.__whatsieHandled) {
            return;
        }
        var target = ev.target;
        if (!target || target.tagName !== 'INPUT' || target.type !== 'file') {
            return;
        }
        if (target.closest && target.closest('#' + MODAL_ID)) {
            return;
        }
        var wasArmed = armedState.input === target;
        if (!wasArmed && !isLikelyStickerCreateInput(target)) {
            return;
        }
        ev.__whatsieHandled = true;
        if (wasArmed) {
            disarmInput();
        }
        var file = target.files && target.files[0];
        if (!file || !isVideoFile(file)) {
            return;
        }
        ev.stopImmediatePropagation();
        ev.preventDefault();
        try {
            target.value = '';
        } catch (e) {
            // Ignore read-only reset error
        }
        openModalForFile(file);
    }

    function isLikelyStickerCreateInput(input) {
        if (!input || input.type !== 'file') {
            return false;
        }
        if (input.closest && input.closest('#' + MODAL_ID)) {
            return false;
        }
        if (!document.querySelector('#main')) {
            return false;
        }
        if (!isImageOnlyAccept(input.accept)) {
            return false;
        }
        var now = Date.now();
        if (lastInteraction.inSide && now - lastInteraction.at < 3000) {
            return false;
        }
        if (now <= lastInteraction.stickerFlowUntil) {
            return true;
        }
        return /image\/webp/i.test(input.accept) && (!input.closest || !input.closest('#side'));
    }

    function widenAndArmInput(input) {
        if (armedState.input && armedState.input !== input) {
            disarmInput();
        }
        if (!Object.prototype.hasOwnProperty.call(input, '__whatsieOrigAccept')) {
            input.__whatsieOrigAccept = input.getAttribute('accept');
        }
        var prevAcceptProp = input.accept;
        if (prevAcceptProp && prevAcceptProp.indexOf(MARKER) === -1) {
            input.accept = prevAcceptProp + ',' + VIDEO_ACCEPT_ADDON;
        }
        if (armedState.input !== input) {
            armedState.input = input;
            armedState.changeListener = handleStickerFileChange;
            input.addEventListener('change', handleStickerFileChange, true);
        }
        if (armedState.disarmTimer !== null) {
            window.clearTimeout(armedState.disarmTimer);
        }
        armedState.disarmTimer = window.setTimeout(disarmInput, 600000);

        if (armedState.acceptRestoreTimer !== null) {
            window.clearTimeout(armedState.acceptRestoreTimer);
        }
        armedState.acceptRestoreTimer = window.setTimeout(function () {
            armedState.acceptRestoreTimer = null;
            try {
                if (Object.prototype.hasOwnProperty.call(input, '__whatsieOrigAccept')) {
                    var origAccept = input.__whatsieOrigAccept;
                    delete input.__whatsieOrigAccept;
                    if (origAccept === null) {
                        input.removeAttribute('accept');
                    } else {
                        input.setAttribute('accept', origAccept);
                    }
                }
            } catch (e) {
                // Element removed
            }
        }, 50);
    }

    function recordInteraction(target) {
        if (!target || typeof target.closest !== 'function') {
            return;
        }
        if (target.closest('#' + MODAL_ID)) {
            return;
        }
        var now = Date.now();
        var inSide = Boolean(target.closest('#side'));
        var control = target.closest('button, [role="button"], [role="menuitem"], li, label');
        var matchedSticker = !inSide && control ? isCreateStickerControl(extractCreateControlSignals(control)) : false;
        lastInteraction.at = now;
        lastInteraction.inSide = inSide;
        lastInteraction.isStickerCreate = matchedSticker;
        if (matchedSticker) {
            lastInteraction.stickerFlowUntil = now + 8000;
        } else if (control || inSide) {
            lastInteraction.stickerFlowUntil = 0;
            if (armedState.input) {
                disarmInput();
            }
        }
    }

    try {
        document.addEventListener('pointerdown', function (ev) {
            recordInteraction(ev.target);
        }, true);

        document.addEventListener('click', function (ev) {
            var target = ev.target;
            recordInteraction(target);
            if (!target || typeof target.closest !== 'function') {
                return;
            }
            var input = target.tagName === 'INPUT' ? target : null;
            if (!input) {
                var lbl = target.closest('label');
                if (lbl) {
                    input = lbl.control || lbl.querySelector('input[type="file"]');
                }
            }
            if (input && isLikelyStickerCreateInput(input)) {
                widenAndArmInput(input);
            }
        }, true);

        if (typeof HTMLInputElement !== 'undefined' && HTMLInputElement.prototype &&
            typeof HTMLInputElement.prototype.click === 'function' &&
            !HTMLInputElement.prototype.__whatsieSoundStickerWrapped) {
            var origInputClick = HTMLInputElement.prototype.click;
            HTMLInputElement.prototype.click = function () {
                try {
                    if (isLikelyStickerCreateInput(this)) {
                        widenAndArmInput(this);
                    }
                } catch (e) {
                    api.report && api.report('sound-sticker', e);
                }
                return origInputClick.apply(this, arguments);
            };
            HTMLInputElement.prototype.__whatsieSoundStickerWrapped = true;
        }

        window.addEventListener('focus', function () {
            if (armedState.input) {
                window.setTimeout(disarmInput, 2500);
            }
        });

        window.addEventListener('change', handleStickerFileChange, true);
    } catch (e) {
        api.report && api.report('sound-sticker', e);
    }

    // =========================================================================
    // Minimal Centered Modal Editor
    // =========================================================================

    function isDarkMode() {
        if (document.body && (document.body.classList.contains('dark') ||
            document.documentElement.classList.contains('dark'))) {
            return true;
        }
        return Boolean(api.config && api.config.effectiveTheme === 'dark');
    }

    function ensureModalStyles() {
        if (document.getElementById(STYLE_ID)) {
            return;
        }
        var style = document.createElement('style');
        style.id = STYLE_ID;
        style.textContent =
            '#' + MODAL_ID + '{' +
            'position:fixed;inset:0;z-index:2147483645;display:flex;align-items:center;justify-content:center;' +
            'background:rgba(11,20,26,0.72);backdrop-filter:blur(4px);font-family:Segoe UI,Helvetica Neue,Helvetica,Arial,sans-serif;' +
            '}' +
            '#' + MODAL_ID + ' .wss-card{' +
            'width:min(440px,92vw);max-height:92vh;overflow-y:auto;border-radius:16px;padding:18px 20px;' +
            'box-shadow:0 20px 60px rgba(0,0,0,0.45);display:flex;flex-direction:column;gap:12px;box-sizing:border-box;' +
            'background:#ffffff;color:#111b21;border:1px solid rgba(11,20,26,0.1);' +
            '}' +
            '#' + MODAL_ID + '[data-theme="dark"] .wss-card{' +
            'background:#202c33;color:#e9edef;border:1px solid rgba(255,255,255,0.08);' +
            '}' +
            '#' + MODAL_ID + ' .wss-head{display:flex;align-items:center;justify-content:space-between;gap:8px;}' +
            '#' + MODAL_ID + ' .wss-title{font-size:16px;font-weight:600;margin:0;}' +
            '#' + MODAL_ID + ' .wss-meta{font-size:12px;opacity:0.72;}' +
            '#' + MODAL_ID + ' .wss-x{border:none;background:transparent;color:inherit;font-size:20px;line-height:1;' +
            'cursor:pointer;padding:4px 8px;border-radius:8px;opacity:0.75;}' +
            '#' + MODAL_ID + ' .wss-x:hover{opacity:1;background:rgba(128,128,128,0.16);}' +
            '#' + MODAL_ID + ' .wss-stage{display:flex;flex-direction:column;align-items:center;gap:10px;}' +
            '#' + MODAL_ID + ' .wss-canvas{width:260px;height:260px;border-radius:14px;background:#0b141a;' +
            'cursor:grab;touch-action:none;box-shadow:inset 0 0 0 1px rgba(255,255,255,0.08);}' +
            '#' + MODAL_ID + ' .wss-canvas:active{cursor:grabbing;}' +
            '#' + MODAL_ID + ' .wss-stage-actions{display:flex;align-items:center;justify-content:center;gap:10px;width:100%;flex-wrap:wrap;}' +
            '#' + MODAL_ID + ' .wss-row{display:flex;align-items:center;gap:10px;width:100%;box-sizing:border-box;}' +
            '#' + MODAL_ID + ' .wss-lbl{font-size:12.5px;min-width:60px;flex-shrink:0;opacity:0.86;}' +
            '#' + MODAL_ID + ' .wss-val{font-size:12px;min-width:42px;flex-shrink:0;text-align:right;font-variant-numeric:tabular-nums;opacity:0.8;}' +
            '#' + MODAL_ID + ' input[type="range"]{flex:1;min-width:0;accent-color:#00a884;cursor:pointer;}' +
            '#' + MODAL_ID + ' .wss-btn{border:1px solid rgba(128,128,128,0.28);background:transparent;color:inherit;' +
            'border-radius:20px;padding:6px 14px;font-size:13px;font-weight:500;cursor:pointer;white-space:nowrap;flex-shrink:0;}' +
            '#' + MODAL_ID + ' .wss-btn:hover:not(:disabled){background:rgba(128,128,128,0.12);}' +
            '#' + MODAL_ID + ' .wss-btn:disabled{opacity:0.5;cursor:not-allowed;}' +
            '#' + MODAL_ID + ' .wss-accent{border-color:rgba(0,168,132,0.55);color:#00a884;}' +
            '#' + MODAL_ID + ' .wss-accent:hover:not(:disabled){background:rgba(0,168,132,0.12);}' +
            '#' + MODAL_ID + ' .wss-primary{background:#00a884;border-color:#00a884;color:#ffffff;font-weight:600;padding:8px 18px;}' +
            '#' + MODAL_ID + ' .wss-primary:hover:not(:disabled){background:#029676;}' +
            '#' + MODAL_ID + ' .wss-check{display:flex;align-items:center;gap:6px;font-size:13px;cursor:pointer;user-select:none;}' +
            '#' + MODAL_ID + ' .wss-check input{accent-color:#00a884;width:15px;height:15px;}' +
            '#' + MODAL_ID + ' .wss-prog{width:100%;height:5px;border-radius:999px;background:rgba(128,128,128,0.22);overflow:hidden;}' +
            '#' + MODAL_ID + ' .wss-prog-bar{height:100%;width:0%;background:#00a884;transition:width 0.12s linear;}' +
            '#' + MODAL_ID + ' .wss-status{font-size:12.5px;min-height:18px;opacity:0.85;}' +
            '#' + MODAL_ID + ' .wss-status[data-tone="error"]{color:#ea4335;opacity:1;}' +
            '#' + MODAL_ID + ' .wss-foot{display:flex;align-items:center;justify-content:flex-end;gap:10px;margin-top:2px;}';
        (document.head || document.documentElement).appendChild(style);
    }

    var modalState = null;

    function stopPreview() {
        if (!modalState) {
            return;
        }
        modalState.previewPlaying = false;
        if (modalState.previewBtn) {
            modalState.previewBtn.textContent = '▶ Preview';
        }
        if (modalState.previewRafId !== null) {
            window.cancelAnimationFrame(modalState.previewRafId);
            modalState.previewRafId = null;
        }
        if (modalState.video) {
            modalState.video.pause();
        }
        if (modalState.previewAudioSrc) {
            try { modalState.previewAudioSrc.stop(); } catch (e) {}
            modalState.previewAudioSrc = null;
        }
        if (modalState.previewAudioCtx) {
            modalState.previewAudioCtx.close().catch(function () {});
            modalState.previewAudioCtx = null;
        }
    }

    function closeModal() {
        if (!modalState) {
            return;
        }
        stopPreview();
        if (modalState.onKeyDown) {
            window.removeEventListener('keydown', modalState.onKeyDown, true);
        }
        if (modalState.videoUrl) {
            URL.revokeObjectURL(modalState.videoUrl);
        }
        if (modalState.backdrop && modalState.backdrop.parentNode) {
            modalState.backdrop.parentNode.removeChild(modalState.backdrop);
        }
        modalState = null;
    }

    function openModalForFile(file) {
        closeModal();
        ensureModalStyles();

        var backdrop = document.createElement('div');
        backdrop.id = MODAL_ID;
        backdrop.setAttribute('role', 'dialog');
        backdrop.setAttribute('aria-modal', 'true');
        backdrop.setAttribute('aria-label', 'New sticker with sound');
        backdrop.dataset.theme = isDarkMode() ? 'dark' : 'light';

        backdrop.innerHTML =
            '<div class="wss-card">' +
            '  <div class="wss-head">' +
            '    <div>' +
            '      <div class="wss-title">New sticker with sound</div>' +
            '      <div class="wss-meta" data-el="meta">Loading video...</div>' +
            '    </div>' +
            '    <button type="button" class="wss-x" data-el="close" aria-label="Close">×</button>' +
            '  </div>' +
            '  <div class="wss-stage">' +
            '    <canvas class="wss-canvas" data-el="canvas" width="512" height="512"></canvas>' +
            '    <div class="wss-stage-actions">' +
            '      <button type="button" class="wss-btn wss-accent" data-el="preview">▶ Preview</button>' +
            '      <button type="button" class="wss-btn" data-el="center">Reset crop</button>' +
            '    </div>' +
            '  </div>' +
            '  <div class="wss-row">' +
            '    <span class="wss-lbl">Zoom</span>' +
            '    <input type="range" data-el="zoom" min="1" max="4" step="0.05" value="1" />' +
            '    <span class="wss-val" data-el="zoom-val">1.0×</span>' +
            '  </div>' +
            '  <div class="wss-row">' +
            '    <span class="wss-lbl">Start</span>' +
            '    <input type="range" data-el="start" min="0" max="0" step="0.1" value="0" />' +
            '    <span class="wss-val" data-el="start-val">0.0s</span>' +
            '  </div>' +
            '  <div class="wss-row">' +
            '    <span class="wss-lbl">Duration</span>' +
            '    <input type="range" data-el="dur" min="0.5" max="10" step="0.1" value="5" />' +
            '    <span class="wss-val" data-el="dur-val">5.0s</span>' +
            '  </div>' +
            '  <div class="wss-row" style="justify-content:space-between;flex-wrap:wrap;">' +
            '    <label class="wss-check">' +
            '      <input type="checkbox" data-el="sound-on" checked />' +
            '      <span>Include sound</span>' +
            '    </label>' +
            '    <div style="display:flex;gap:6px;align-items:center;">' +
            '      <button type="button" class="wss-btn" data-el="audio-btn">Replace audio…</button>' +
            '      <button type="button" class="wss-btn" data-el="audio-reset" style="display:none;">Use video audio</button>' +
            '      <input type="file" accept="audio/*" data-el="audio-in" hidden />' +
            '    </div>' +
            '  </div>' +
            '  <div class="wss-row" data-el="vol-row">' +
            '    <span class="wss-lbl">Volume</span>' +
            '    <input type="range" data-el="vol" min="0.2" max="2" step="0.1" value="1" />' +
            '    <span class="wss-val" data-el="vol-val">100%</span>' +
            '  </div>' +
            '  <div class="wss-prog"><div class="wss-prog-bar" data-el="prog-bar"></div></div>' +
            '  <div class="wss-status" data-el="status">Drag the frame to crop.</div>' +
            '  <div class="wss-foot">' +
            '    <button type="button" class="wss-btn" data-el="cancel">Cancel</button>' +
            '    <button type="button" class="wss-btn wss-primary" data-el="send">Send sticker</button>' +
            '  </div>' +
            '</div>';

        (document.body || document.documentElement).appendChild(backdrop);

        function q(sel) {
            return backdrop.querySelector('[data-el="' + sel + '"]');
        }

        var canvas = q('canvas');
        var ctx = canvas.getContext('2d');
        var metaEl = q('meta');
        var closeBtn = q('close');
        var cancelBtn = q('cancel');
        var sendBtn = q('send');
        sendBtn.disabled = true;
        var zoomIn = q('zoom');
        var zoomVal = q('zoom-val');
        var centerBtn = q('center');
        var previewBtn = q('preview');
        var startIn = q('start');
        var startVal = q('start-val');
        var durIn = q('dur');
        var durVal = q('dur-val');
        var soundCheck = q('sound-on');
        var audioBtn = q('audio-btn');
        var audioResetBtn = q('audio-reset');
        var audioIn = q('audio-in');
        var volRow = q('vol-row');
        var volIn = q('vol');
        var volVal = q('vol-val');
        var progBar = q('prog-bar');
        var statusEl = q('status');

        var videoUrl = URL.createObjectURL(file);
        var video = document.createElement('video');
        video.src = videoUrl;
        video.muted = true;
        video.playsInline = true;
        video.preload = 'auto';

        var state = {
            backdrop: backdrop,
            file: file,
            videoUrl: videoUrl,
            video: video,
            videoReady: false,
            videoDuration: 5,
            startSec: 0,
            durationSec: 5,
            volumeGain: 1,
            includeSound: true,
            customAudioFile: null,
            crop: { zoom: 1, offsetX: 0, offsetY: 0 },
            busy: false,
            previewPlaying: false,
            previewRafId: null,
            previewAudioCtx: null,
            previewAudioSrc: null,
            previewBtn: previewBtn,
            onKeyDown: null
        };
        modalState = state;

        function setStatus(msg, isError) {
            statusEl.textContent = msg;
            statusEl.dataset.tone = isError ? 'error' : 'neutral';
        }

        function setProgress(msg, frac) {
            if (msg) {
                setStatus(msg, false);
            }
            progBar.style.width = Math.round(Math.max(0, Math.min(1, frac)) * 100) + '%';
        }

        function redraw() {
            if (!state.videoReady || !ctx) {
                return;
            }
            drawCroppedFrame(ctx, video, state.crop, STICKER_SIZE);
        }

        function setBusy(busy) {
            state.busy = busy;
            sendBtn.disabled = busy;
            cancelBtn.disabled = busy;
            closeBtn.disabled = busy;
        }

        video.addEventListener('loadeddata', function () {
            if (modalState !== state) {
                return;
            }
            state.videoReady = true;
            sendBtn.disabled = false;
            state.videoDuration = Math.max(0.5, isFinite(video.duration) && video.duration > 0 ? video.duration : 5);
            state.startSec = 0;
            state.durationSec = Math.min(5, state.videoDuration);

            var maxStart = Math.max(0, state.videoDuration - 0.5);
            startIn.max = maxStart.toFixed(1);
            startIn.value = '0';
            startVal.textContent = '0.0s';

            durIn.max = Math.min(10, state.videoDuration).toFixed(1);
            durIn.value = state.durationSec.toFixed(1);
            durVal.textContent = state.durationSec.toFixed(1) + 's';

            metaEl.textContent = video.videoWidth + '×' + video.videoHeight + ' · ' + state.videoDuration.toFixed(1) + 's';
            redraw();
        }, { once: true });

        video.addEventListener('error', function () {
            if (modalState !== state) {
                return;
            }
            metaEl.textContent = file.name;
            setStatus('This video format or codec is not supported by QtWebEngine.', true);
        }, { once: true });

        var dragging = false;
        var lastX = 0;
        var lastY = 0;

        canvas.addEventListener('pointerdown', function (e) {
            if (!state.videoReady) {
                return;
            }
            dragging = true;
            lastX = e.clientX;
            lastY = e.clientY;
            if (canvas.setPointerCapture) {
                try { canvas.setPointerCapture(e.pointerId); } catch (err) {}
            }
        });
        canvas.addEventListener('pointermove', function (e) {
            if (!dragging) {
                return;
            }
            var dx = (e.clientX - lastX) / 90;
            var dy = (e.clientY - lastY) / 90;
            lastX = e.clientX;
            lastY = e.clientY;
            state.crop.offsetX = Math.max(-1, Math.min(1, state.crop.offsetX + dx));
            state.crop.offsetY = Math.max(-1, Math.min(1, state.crop.offsetY + dy));
            redraw();
        });
        function endDrag() {
            dragging = false;
        }
        canvas.addEventListener('pointerup', endDrag);
        canvas.addEventListener('pointercancel', endDrag);
        canvas.addEventListener('wheel', function (e) {
            e.preventDefault();
            var step = e.deltaY < 0 ? 0.1 : -0.1;
            state.crop.zoom = Math.max(1, Math.min(4, state.crop.zoom + step));
            zoomIn.value = state.crop.zoom.toFixed(2);
            zoomVal.textContent = state.crop.zoom.toFixed(1) + '×';
            redraw();
        }, { passive: false });

        zoomIn.addEventListener('input', function () {
            state.crop.zoom = Number(zoomIn.value);
            zoomVal.textContent = state.crop.zoom.toFixed(1) + '×';
            redraw();
        });

        centerBtn.addEventListener('click', function () {
            state.crop.zoom = 1;
            state.crop.offsetX = 0;
            state.crop.offsetY = 0;
            zoomIn.value = '1';
            zoomVal.textContent = '1.0×';
            redraw();
        });

        startIn.addEventListener('input', function () {
            state.startSec = Number(startIn.value);
            startVal.textContent = state.startSec.toFixed(1) + 's';
            var remaining = Math.max(0.5, state.videoDuration - state.startSec);
            var maxDur = Math.min(10, remaining);
            durIn.max = maxDur.toFixed(1);
            if (state.durationSec > maxDur) {
                state.durationSec = maxDur;
                durIn.value = maxDur.toFixed(1);
                durVal.textContent = maxDur.toFixed(1) + 's';
            }
            if (state.videoReady && !state.previewPlaying) {
                video.currentTime = state.startSec;
                video.addEventListener('seeked', redraw, { once: true });
            }
        });

        durIn.addEventListener('input', function () {
            state.durationSec = Number(durIn.value);
            durVal.textContent = state.durationSec.toFixed(1) + 's';
        });

        soundCheck.addEventListener('change', function () {
            state.includeSound = soundCheck.checked;
            volRow.style.display = state.includeSound ? 'flex' : 'none';
            audioBtn.style.display = state.includeSound ? 'inline-block' : 'none';
            audioResetBtn.style.display = (state.includeSound && state.customAudioFile) ? 'inline-block' : 'none';
        });

        audioBtn.addEventListener('click', function () {
            audioIn.click();
        });

        audioIn.addEventListener('change', function () {
            var picked = audioIn.files && audioIn.files[0];
            if (picked) {
                state.customAudioFile = picked;
                audioResetBtn.style.display = 'inline-block';
                setStatus('Using audio: ' + picked.name, false);
            }
        });

        audioResetBtn.addEventListener('click', function () {
            state.customAudioFile = null;
            audioIn.value = '';
            audioResetBtn.style.display = 'none';
            setStatus('Using video audio.', false);
        });

        volIn.addEventListener('input', function () {
            state.volumeGain = Number(volIn.value);
            volVal.textContent = Math.round(state.volumeGain * 100) + '%';
        });

        function togglePreview() {
            if (state.previewPlaying) {
                stopPreview();
                return;
            }
            if (!state.videoReady) {
                return;
            }

            var audioStartPromise = state.includeSound
                ? decodeAndTrimAudioBuffer(
                    state.customAudioFile || state.file,
                    state.customAudioFile ? 0 : state.startSec,
                    state.durationSec,
                    state.volumeGain
                )
                : Promise.resolve(null);

            audioStartPromise.then(function (audioBuf) {
                if (modalState !== state) {
                    return;
                }
                stopPreview();
                state.previewPlaying = true;
                previewBtn.textContent = '⏹ Stop';

                var endMs = state.durationSec * 1000;
                if (audioBuf) {
                    var pCtx = createAudioContext();
                    state.previewAudioCtx = pCtx;
                    var resumeP = pCtx.state === 'suspended' ? pCtx.resume() : Promise.resolve();
                    resumeP.then(function () {
                        if (!state.previewPlaying) {
                            return;
                        }
                        var src = pCtx.createBufferSource();
                        src.buffer = audioBuf;
                        src.connect(pCtx.destination);
                        state.previewAudioSrc = src;
                        src.onended = stopPreview;
                        src.start();
                    });
                    endMs = audioBuf.duration * 1000;
                }

                video.muted = true;
                video.currentTime = state.startSec;
                video.play().catch(function () {});

                var started = performance.now();
                function loop() {
                    if (!state.previewPlaying) {
                        return;
                    }
                    redraw();
                    if (performance.now() - started >= endMs) {
                        stopPreview();
                        return;
                    }
                    state.previewRafId = window.requestAnimationFrame(loop);
                }
                state.previewRafId = window.requestAnimationFrame(loop);
            }).catch(function (err) {
                stopPreview();
                setStatus(errorMessage(err), true);
            });
        }

        previewBtn.addEventListener('click', togglePreview);

        sendBtn.addEventListener('click', function () {
            if (state.busy || !state.videoReady) {
                return;
            }
            stopPreview();
            setBusy(true);
            setProgress('Preparing sticker...', 0.05);

            var audioWork = state.includeSound
                ? decodeAndTrimAudioBuffer(
                    state.customAudioFile || state.file,
                    state.customAudioFile ? 0 : state.startSec,
                    state.durationSec,
                    state.volumeGain
                ).then(function (audioBuf) {
                    return encodeOggOpusFromAudioBuffer(audioBuf, function (lbl, frac) {
                        setProgress(lbl, 0.05 + frac * 0.3);
                    });
                })
                : Promise.resolve(null);

            audioWork.then(function (oggBytes) {
                if (oggBytes && oggBytes.length > MAX_AUDIO_BYTES) {
                    throw new Error('Audio exceeds 950 KB limit; shorten the duration.');
                }
                return encodeAnimatedWebpFromVideo(
                    video,
                    state.startSec,
                    state.durationSec,
                    state.crop,
                    function (lbl, frac) {
                        setProgress(lbl, 0.35 + frac * 0.5);
                    }
                ).then(function (webpBytes) {
                    setProgress('Sending sticker to chat...', 0.92);
                    return oggBytes
                        ? sendNativeAudioSticker(webpBytes, oggBytes, state.durationSec, ['🔊'])
                        : sendNativeAnimatedSticker(webpBytes);
                });
            }).then(function (res) {
                if (!res || !res.ok) {
                    throw new Error((res && res.reason) || 'Could not send sticker to chat');
                }
                setProgress('Sent!', 1);
                closeModal();
            }).catch(function (err) {
                setBusy(false);
                setProgress(null, 0);
                setStatus(errorMessage(err), true);
            });
        });

        closeBtn.addEventListener('click', function () { if (!state.busy) closeModal(); });
        cancelBtn.addEventListener('click', function () { if (!state.busy) closeModal(); });
        backdrop.addEventListener('click', function (e) {
            if (e.target === backdrop && !state.busy) {
                closeModal();
            }
        });

        state.onKeyDown = function (e) {
            if (modalState !== state) {
                return;
            }
            if (e.key === 'Escape' && !state.busy) {
                e.preventDefault();
                e.stopPropagation();
                closeModal();
            } else if (e.key === ' ' && e.target && e.target.tagName !== 'BUTTON' &&
                e.target.tagName !== 'INPUT') {
                e.preventDefault();
                togglePreview();
            }
        };
        window.addEventListener('keydown', state.onKeyDown, true);
    }

    window.__whatsieSoundSticker = {
        MARKER: MARKER,
        parseStillWebpPayload: parseStillWebpPayload,
        buildWhatsAppExifPayload: buildWhatsAppExifPayload,
        muxAnimatedWebp: muxAnimatedWebp,
        isAnimatedWebpBytes: isAnimatedWebpBytes,
        inspectAnimatedWebpInfo: inspectAnimatedWebpInfo,
        oggCrc32: oggCrc32,
        opusPacketSamples48k: opusPacketSamples48k,
        remuxWebmOpusToOgg: remuxWebmOpusToOgg,
        normalizeUnixSeconds: normalizeUnixSeconds,
        buildNativeStickerAudioModel: buildNativeStickerAudioModel,
        inspectE2ESpecFieldNames: inspectE2ESpecFieldNames,
        normalizeNestedAudioProto: normalizeNestedAudioProto,
        wrapStickerProtoAsAudioSticker: wrapStickerProtoAsAudioSticker,
        unwrapAudioStickerProto: unwrapAudioStickerProto,
        isCreateStickerControl: isCreateStickerControl,
        isImageOnlyAccept: isImageOnlyAccept,
        isVideoFile: isVideoFile,
        sendNativeAudioSticker: sendNativeAudioSticker,
        sendNativeAnimatedSticker: sendNativeAnimatedSticker,
        openModalForFile: openModalForFile,
        closeModal: closeModal
    };
})();
