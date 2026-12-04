// OpenDisplay session state machine.
//
// Pure C++. Serves one client connection for one wake cycle. Talks to two
// abstract interfaces — transport (network I/O) and renderer (panel I/O) —
// so this code stays free of Arduino / Inkplate dependencies.
//
// Implements the display side of the OpenDisplay standard (SECTION 11.1 of
// opendisplay_protocol.h, protocol 2.9) as third-party firmware: the plain
// full-frame upload, optionally zlib-compressed, plus the read-only
// identity and config commands. See opendisplay.md for what is left out.

#pragma once

#include <stdint.h>
#include <stddef.h>

namespace od {

// Frame formats the session may hand to the renderer.
// All formats are row-major. For multi-pixel-per-byte formats the
// highest bits hold the leftmost pixel (MSB-first).
enum class ImageFormat : uint8_t {
    Monochrome1bppMSB,   // 1 bpp; bit=1 white, bit=0 black
    Grayscale16_4bppMSB, // 4 bpp; nibble 0=black .. 15=white (linear gray)
    Color6_4bppMSB,      // 4 bpp; OpenDisplay BWGBRY codes
                         //   0=black, 1=white, 2=yellow, 3=red,
                         //   5=blue, 6=green (4 reserved/unused)
};

// Renderer interface — implemented in src/opendisplay_panel.cpp.
class IRenderer {
public:
    virtual ~IRenderer() = default;
    // Panel pixel dimensions, in the panel's native orientation.
    virtual uint16_t width() const = 0;
    virtual uint16_t height() const = 0;
    virtual ImageFormat format() const = 0;
    // Exact size of one frame in bytes (width*height*bpp/8). An upload of
    // any other size is refused.
    virtual uint32_t expectedBytes() const = 0;
    // Reported to controllers in the display config packet so they know
    // whether to issue 0x0076 partial updates.
    virtual bool supportsPartialUpdate() const = 0;
    // Render a complete frame + refresh the panel. len == expectedBytes().
    // buf is owned by the session and remains valid until this call returns.
    virtual bool renderImage(const uint8_t *buf, uint32_t len) = 0;
};

// Transport interface — implemented in src/opendisplay_wifi.cpp.
// All methods are blocking with the given timeoutMs (0 = poll).
class ITransport {
public:
    virtual ~ITransport() = default;
    // Read one frame; returns payload length, 0 on timeout, <0 on error.
    // Caller's buffer must be at least LAN_MAX_PAYLOAD bytes.
    virtual int recvFrame(uint8_t *out, size_t outCap, uint32_t timeoutMs) = 0;
    // Send one frame payload (transport adds any length prefix). The
    // session never sends a frame longer than MAX_RESPONSE_DATA_SIZE.
    virtual bool sendFrame(const uint8_t *payload, uint16_t len) = 0;
    virtual bool connected() const = 0;
};

// What this device reports about itself. Filled in by the activity glue.
struct DeviceInfo {
    // HomePlate's own version, reported by CMD_FIRMWARE_VERSION (0x0043) as
    // 3.<fwMinor>.<fwPatch>. The major is fixed at 3: the standard requires
    // third-party firmware to report major >= 3 and to carry its own
    // version in minor.patch and in the text.
    uint8_t fwMinor = 0;
    uint8_t fwPatch = 0;
    // Free-form ASCII version text (git describe output), sent in the
    // version response's SHA field. Truncated to 40 characters; nullptr or
    // empty sends "homeplate".
    const char *fwVersionText = nullptr;
    // SystemConfig.communication_modes: COMM_MODE_* bits for the transports
    // this build serves.
    uint8_t communicationModes = 0;
    // True only when the build meets every display MUST of the standard,
    // which includes the BLE advertisement and GATT service. Selects the
    // READ_IDENT proto_minor: STANDARD_PROTO_MINOR when true, one below it
    // when false. A WiFi-only build must leave this false.
    bool conformsToStandard = false;
    // Seconds until the next wake, reported in the power config packet so
    // controllers know when to come back; 0 if unknown.
    uint32_t deepSleepSec = 0;
};

// Fill info.fwVersionText / fwMinor / fwPatch from a version string such as
// git describe output ("1.2.6", "v1.2.6-3-gabc1234", "abc1234"). The first
// two numeric components become minor and patch — HomePlate 1.2.x reports
// 3.1.2 — and the whole string is the version text, which is where a client
// reads the exact build. A string that does not start with a number leaves
// minor.patch at 0.0. `text` must outlive `info`.
void setFirmwareVersion(DeviceInfo &info, const char *text);

// Logger callback for diagnostics — kept simple so the lib doesn't
// depend on Serial / ESP_LOG.
using LogFn = void (*)(const char *msg);

// Optional override for upload-buffer allocation. The session needs
// allocations large enough to hold a whole compressed-or-raw image
// (up to ~500 KB for the largest Inkplate 4bpp framebuffer), which
// won't fit in ESP32 internal heap. Activity glue passes a function
// that allocates from PSRAM (e.g. ps_malloc). Default (nullptr) uses
// plain malloc — works for small panels, fails for large ones.
using AllocFn = void *(*)(size_t bytes);
using FreeFn  = void  (*)(void *ptr);
void setSessionAllocator(AllocFn alloc, FreeFn free);

// Serve one client until it disconnects, goes quiet for loopTimeoutMs, or
// an image has been rendered. Returns true if an image was received and
// rendered.
bool runSession(ITransport &t, IRenderer &r, LogFn log,
                uint32_t loopTimeoutMs, const DeviceInfo &info);

} // namespace od
