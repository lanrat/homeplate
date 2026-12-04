#include "opendisplay_session.h"
#include "opendisplay_proto.h"
#include "opendisplay_decompress.h"
#include "opendisplay_config.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

namespace od {

// 1 MB covers the largest Inkplate framebuffer at 4bpp (Inkplate 10:
// 1200*825/2 = 495 KB), with headroom for future panels. A renderer
// reporting a bigger frame than this is treated as broken.
constexpr uint32_t MAX_RAW_IMAGE_BYTES = 1024 * 1024;

static AllocFn s_alloc = nullptr;
static FreeFn  s_free  = nullptr;

void setSessionAllocator(AllocFn alloc, FreeFn freeFn) {
    s_alloc = alloc;
    s_free  = freeFn;
}

void setFirmwareVersion(DeviceInfo &info, const char *text) {
    info.fwVersionText = text;
    info.fwMinor = 0;
    info.fwPatch = 0;
    if (!text) return;
    const char *p = text;
    if (*p == 'v' || *p == 'V') p++;
    uint8_t *parts[2] = {&info.fwMinor, &info.fwPatch};
    for (int i = 0; i < 2; i++) {
        if (*p < '0' || *p > '9') return;
        unsigned v = 0;
        while (*p >= '0' && *p <= '9') {
            v = v * 10 + (unsigned)(*p - '0');
            if (v > 255) v = 255;
            p++;
        }
        *parts[i] = (uint8_t)v;
        if (*p != '.') return;
        p++;
    }
}

namespace {

void *odAlloc(size_t n) { return s_alloc ? s_alloc(n) : malloc(n); }
void  odFree(void *p)   { if (s_free) s_free(p); else free(p); }

struct UploadCtx {
    uint8_t *buf;        // accumulator: zlib stream if compressed, else the frame
    uint32_t bufCap;     // allocation size of buf
    uint32_t bytesIn;    // bytes appended so far
    uint32_t frameBytes; // size of one raw frame for this panel
    bool     active;
    bool     compressed;
};

void resetUpload(UploadCtx &u) {
    if (u.buf) {
        odFree(u.buf);
        u.buf = nullptr;
    }
    u.bufCap = 0;
    u.bytesIn = 0;
    u.frameBytes = 0;
    u.active = false;
    u.compressed = false;
}

bool sendAck(ITransport &t, uint16_t cmd) {
    uint8_t f[2];
    return t.sendFrame(f, (uint16_t)buildAck(f, cmd));
}

bool sendNack(ITransport &t, uint16_t cmd) {
    uint8_t f[2];
    return t.sendFrame(f, (uint16_t)buildNack(f, cmd));
}

bool sendNackErr(ITransport &t, uint16_t cmd, uint8_t err) {
    uint8_t f[4];
    return t.sendFrame(f, (uint16_t)buildNackErr(f, cmd, err));
}

// Upper bound on a zlib stream for `rawBytes` of input. Deflate never
// expands data by more than a few bytes per stored block, so this is
// comfortably above zlib's own deflateBound().
uint32_t compressedCapFor(uint32_t rawBytes) {
    return rawBytes + (rawBytes >> 10) + 64;
}

// CMD_CONFIG_READ: the config container, split into frames of at most
// MAX_RESPONSE_DATA_SIZE bytes:
//   [0x00][0x40][chunk_number:2 LE][total_len:2 LE, chunk 0 only][data...]
// The framing is the same on every transport.
bool sendConfig(ITransport &t, const uint8_t *blob, size_t blobLen) {
    uint8_t f[MAX_RESPONSE_DATA_SIZE];
    size_t offset = 0;
    uint16_t chunk = 0;
    while (offset < blobLen) {
        size_t h = buildAck(f, CMD_CONFIG_READ);
        wrU16LE(f + h, chunk);
        h += 2;
        if (chunk == 0) {
            wrU16LE(f + h, (uint16_t)blobLen);
            h += 2;
        }
        size_t take = blobLen - offset;
        if (take > sizeof(f) - h) take = sizeof(f) - h;
        memcpy(f + h, blob + offset, take);
        if (!t.sendFrame(f, (uint16_t)(h + take))) return false;
        offset += take;
        chunk++;
    }
    return true;
}

// CMD_FIRMWARE_VERSION:
//   [0x00][0x43][major:1][minor:1][shaLen:1][sha:shaLen][patch:1]
bool sendFirmwareVersion(ITransport &t, const DeviceInfo &info) {
    const char *text = (info.fwVersionText && info.fwVersionText[0])
                           ? info.fwVersionText : "homeplate";
    size_t textLen = strlen(text);
    if (textLen > FW_VERSION_SHA_MAX) textLen = FW_VERSION_SHA_MAX;

    uint8_t f[2 + 3 + FW_VERSION_SHA_MAX + 1];
    size_t n = buildAck(f, CMD_FIRMWARE_VERSION);
    f[n++] = 3; // major: fixed, see DeviceInfo
    f[n++] = info.fwMinor;
    f[n++] = (uint8_t)textLen;
    // The field is ASCII; anything else would make clients drop the reply.
    for (size_t i = 0; i < textLen; i++) {
        const char c = text[i];
        f[n++] = (c >= 0x20 && c < 0x7F) ? (uint8_t)c : (uint8_t)'?';
    }
    f[n++] = info.fwPatch;
    return t.sendFrame(f, (uint16_t)n);
}

// CMD_READ_IDENT:
//   [0x00][0x46][proto_minor:1][fw_target:1][display_count:1]
//   per display: [panel_ic_type:2 LE][pixel_width:2 LE][pixel_height:2 LE][color_scheme:1]
//   tail: [flags:1][max_config:2 LE][max_seq_steps:2 LE][escapes:1][board_len:1]
// Third-party firmware answers fw_target 0x80 and board_len 0. HomePlate has
// no extensions that the tail signals, and its config is read-only, so the
// tail is all zero.
bool sendIdent(ITransport &t, const IRenderer &r, const DeviceInfo &info) {
    uint8_t f[5 + 7 + 7];
    size_t n = buildAck(f, CMD_READ_IDENT);
    f[n++] = info.conformsToStandard ? STANDARD_PROTO_MINOR
                                     : (uint8_t)(STANDARD_PROTO_MINOR - 1);
    f[n++] = IDENT_TARGET_THIRD_PARTY;
    f[n++] = 1; // display_count
    wrU16LE(f + n, 0);          n += 2; // panel_ic_type, as in the config
    wrU16LE(f + n, r.width());  n += 2;
    wrU16LE(f + n, r.height()); n += 2;
    f[n++] = colorSchemeFor(r.format());
    f[n++] = 0;                         // flags
    wrU16LE(f + n, 0);          n += 2; // max_config: 0, config is read-only
    wrU16LE(f + n, 0);          n += 2; // max_seq_steps
    f[n++] = 0;                         // escapes
    f[n++] = 0;                         // board_len: not an OpenDisplay release board
    return t.sendFrame(f, (uint16_t)n);
}

// Turn a finished upload into one raw frame in `out` (set to the buffer to
// render; `owned` is set when the caller must free it). Returns false when
// the upload does not amount to exactly one frame.
bool finishFrame(UploadCtx &up, const uint8_t *&out, uint8_t *&owned,
                 LogFn log, char *dbg, size_t dbgCap) {
    owned = nullptr;
    if (!up.compressed) {
        if (up.bytesIn < up.frameBytes) {
            if (log) {
                snprintf(dbg, dbgCap, "[OD] upload incomplete: %u/%u bytes",
                         (unsigned)up.bytesIn, (unsigned)up.frameBytes);
                log(dbg);
            }
            return false;
        }
        out = up.buf;
        return true;
    }

    uint8_t *raw = (uint8_t *)odAlloc(up.frameBytes);
    if (!raw) {
        if (log) log("[OD] alloc failed for decompressed buffer");
        return false;
    }
    size_t produced = 0;
    bool ok = zlibDecompress(up.buf, up.bytesIn, raw, up.frameBytes, &produced);
    // Accept whenever the full frame came out, regardless of uzlib's
    // residual return code — uzlib returns a non-DONE code when the output
    // buffer fills exactly at end-of-stream (the trailing adler32 never gets
    // verified), but the produced bytes are intact. A short output is a
    // truncated or corrupt stream.
    if (produced != up.frameBytes) {
        if (log) {
            snprintf(dbg, dbgCap, "[OD] decompress produced %u/%u bytes",
                     (unsigned)produced, (unsigned)up.frameBytes);
            log(dbg);
        }
        odFree(raw);
        return false;
    }
    if (log) {
        snprintf(dbg, dbgCap, "[OD] decompressed %u -> %u bytes%s",
                 (unsigned)up.bytesIn, (unsigned)produced,
                 ok ? "" : " (adler32 unchecked, full output)");
        log(dbg);
    }
    out = raw;
    owned = raw;
    return true;
}

} // namespace

bool runSession(ITransport &t, IRenderer &r, LogFn log,
                uint32_t loopTimeoutMs, const DeviceInfo &info)
{
    UploadCtx up = {nullptr, 0, 0, 0, false, false};
    uint8_t frame[LAN_MAX_PAYLOAD];

    bool rendered = false;
    char dbg[96];

    while (t.connected()) {
        int n = t.recvFrame(frame, sizeof(frame), loopTimeoutMs);
        if (n == 0) {
            if (log) log("[OD] frame timeout, ending session");
            break;
        }
        if (n < 0) {
            if (log) log("[OD] transport error");
            break;
        }
        if (n < 2) {
            if (log) log("[OD] short frame, ignoring");
            continue;
        }

        uint16_t cmd = rdU16BE(frame);
        const uint8_t *payload = frame + 2;
        uint32_t payloadLen = (uint32_t)n - 2;

        switch (cmd) {
        case CMD_DIRECT_WRITE_START: {
            // A new START is accepted at any time and aborts any transfer
            // in progress. Two forms:
            //   Uncompressed: no payload. The frame follows via 0x71.
            //   Compressed:   [uncompressed_size:4 LE][first zlib bytes],
            //                 more zlib bytes via 0x71, inflated on 0x72.
            // 1-3 payload bytes are neither and are refused.
            resetUpload(up);
            const uint32_t frameBytes = r.expectedBytes();
            if (frameBytes == 0 || frameBytes > MAX_RAW_IMAGE_BYTES) {
                if (log) log("[OD] renderer reports invalid expectedBytes");
                sendNack(t, cmd);
                break;
            }
            const bool compressed = payloadLen >= 4;
            if (payloadLen != 0 && !compressed) {
                if (log) log("[OD] START with a 1-3 byte payload, refusing");
                sendNack(t, cmd);
                break;
            }
            if (compressed && rdU32LE(payload) != frameBytes) {
                if (log) {
                    snprintf(dbg, sizeof(dbg), "[OD] compressed START declares %u bytes, panel frame is %u",
                             (unsigned)rdU32LE(payload), (unsigned)frameBytes);
                    log(dbg);
                }
                sendNack(t, cmd);
                break;
            }
            up.bufCap = compressed ? compressedCapFor(frameBytes) : frameBytes;
            if (compressed && payloadLen - 4 > up.bufCap) {
                if (log) log("[OD] compressed START carries more than one frame can need");
                resetUpload(up);
                sendNack(t, cmd);
                break;
            }
            up.buf = (uint8_t *)odAlloc(up.bufCap);
            if (!up.buf) {
                if (log) log("[OD] alloc failed for upload buffer");
                resetUpload(up);
                sendNack(t, cmd);
                break;
            }
            up.frameBytes = frameBytes;
            up.compressed = compressed;
            up.active = true;
            if (compressed) {
                // Any zlib bytes sent inline with the START.
                up.bytesIn = payloadLen - 4;
                memcpy(up.buf, payload + 4, up.bytesIn);
            }
            if (log) {
                snprintf(dbg, sizeof(dbg), "[OD] direct-write start (%s), frame=%u bytes",
                         compressed ? "compressed" : "uncompressed",
                         (unsigned)frameBytes);
                log(dbg);
            }
            sendAck(t, cmd);
            break;
        }

        case CMD_DIRECT_WRITE_DATA: {
            if (!up.active) {
                if (log) log("[OD] DATA with no upload in progress");
                sendNack(t, cmd);
                break;
            }
            const uint32_t remaining = up.bufCap - up.bytesIn;
            // An empty chunk is refused. So is a zlib stream that outgrows
            // any possible encoding of one frame. Either aborts the upload.
            if (payloadLen == 0 || (up.compressed && payloadLen > remaining)) {
                if (log) log(payloadLen == 0 ? "[OD] empty DATA chunk, aborting upload"
                                             : "[OD] compressed stream too long, aborting upload");
                resetUpload(up);
                sendNack(t, cmd);
                break;
            }
            // Uncompressed bytes beyond the frame size are dropped.
            const uint32_t take = payloadLen > remaining ? remaining : payloadLen;
            memcpy(up.buf + up.bytesIn, payload, take);
            up.bytesIn += take;
            sendAck(t, cmd);
            break;
        }

        case CMD_DIRECT_WRITE_END: {
            // Payload: optional [refresh:1] and [new_etag:4 BE]. Both belong
            // to extensions HomePlate does not have; every image gets a full
            // refresh.
            if (!up.active) {
                if (log) log("[OD] END with no upload in progress");
                sendNack(t, cmd);
                break;
            }
            if (log) {
                snprintf(dbg, sizeof(dbg), "[OD] direct-write end, received %u bytes",
                         (unsigned)up.bytesIn);
                log(dbg);
            }
            const uint8_t *image = nullptr;
            uint8_t *owned = nullptr;
            if (!finishFrame(up, image, owned, log, dbg, sizeof(dbg))) {
                // Too few bytes, or a zlib stream that does not inflate to
                // one frame. Nothing is drawn.
                resetUpload(up);
                sendNack(t, cmd);
                break;
            }
            sendAck(t, cmd);
            const bool ok = r.renderImage(image, up.frameBytes);
            if (owned) odFree(owned);
            resetUpload(up);
            rendered = rendered || ok;
            // Unsolicited refresh result: [0x00][0x73] done, [0x00][0x74]
            // if the panel did not complete the refresh.
            uint8_t done[2] = {RESP_ACK,
                               ok ? RESP_DIRECT_WRITE_REFRESH_SUCCESS
                                  : RESP_DIRECT_WRITE_REFRESH_TIMEOUT};
            t.sendFrame(done, sizeof(done));
            // One image per wake cycle: the caller goes back to sleep.
            return rendered;
        }

        case CMD_CONFIG_READ: {
            uint8_t blob[CONFIG_BLOB_BYTES];
            size_t blobLen = buildConfigBlob(blob, sizeof(blob), r, info);
            if (blobLen == 0) {
                // "No stored config" — cannot happen with a correctly
                // sized buffer, but answer in the defined form.
                if (log) log("[OD] CONFIG_READ: builder produced 0 bytes");
                sendNackErr(t, cmd, 0x00);
                break;
            }
            if (log) {
                snprintf(dbg, sizeof(dbg), "[OD] CONFIG_READ: sending %u-byte config",
                         (unsigned)blobLen);
                log(dbg);
            }
            sendConfig(t, blob, blobLen);
            break;
        }

        case CMD_FIRMWARE_VERSION:
            sendFirmwareVersion(t, info);
            break;

        case CMD_READ_IDENT:
            sendIdent(t, r, info);
            break;

        case CMD_CONFIG_WRITE:
        case CMD_CONFIG_CHUNK:
            // The config is generated by the firmware; it cannot be written.
            if (log) log("[OD] config write refused: read-only");
            sendNackErr(t, cmd, ERR_CONFIG_READ_ONLY);
            break;

        default: {
            // Everything else — CONFIG_CLEAR, ENTER_DFU, POWER_OFF,
            // DEEP_SLEEP, LEDs, partial writes, security, ... — is not
            // implemented and gets the unknown-opcode NACK.
            if (log) {
                snprintf(dbg, sizeof(dbg), "[OD] unsupported cmd 0x%04x, sending NACK", cmd);
                log(dbg);
            }
            sendNack(t, cmd);
            break;
        }
        }
    }

    resetUpload(up);
    return rendered;
}

} // namespace od
