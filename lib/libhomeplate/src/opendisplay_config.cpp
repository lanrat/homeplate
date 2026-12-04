#include "opendisplay_config.h"
#include "opendisplay_proto.h"

#include <string.h>

namespace od {

namespace {

// Config packet ids (ConfigPacketType).
constexpr uint8_t PKT_SYSTEM       = 0x01;
constexpr uint8_t PKT_MANUFACTURER = 0x02;
constexpr uint8_t PKT_POWER        = 0x04;
constexpr uint8_t PKT_DISPLAY      = 0x20;

// Byte offsets inside each packet payload. Every field of the upstream
// packed struct is listed, in wire order with its width, so the layout can
// be checked against opendisplay_structs.h line by line; fields HomePlate
// leaves at zero are listed too. Do not write to a payload by bare number.
namespace sys { // struct SystemConfig, 22 bytes
constexpr size_t IC_TYPE             = 0;  // u16 LE
constexpr size_t COMMUNICATION_MODES = 2;  // u8 bits
constexpr size_t DEVICE_FLAGS        = 3;  // u8 bits
constexpr size_t PWR_PIN             = 4;  // u8
constexpr size_t SLEEP_HOLD_PINS     = 5;  // u8[8]
constexpr size_t SLEEP_HOLD_HIGH     = 13; // u8
constexpr size_t RESERVED            = 14; // u8[6]
constexpr size_t PWR_PIN_2           = 20; // u8
constexpr size_t PWR_PIN_3           = 21; // u8
constexpr size_t SIZE                = 22;
} // namespace sys

namespace mfg { // struct ManufacturerData, 22 bytes
constexpr size_t MANUFACTURER_ID             = 0;  // u16 LE
constexpr size_t BOARD_TYPE                  = 2;  // u8
constexpr size_t BOARD_REVISION              = 3;  // u8
constexpr size_t SIMPLE_CONFIG_DRIVER_INDEX  = 4;  // u16 LE
constexpr size_t SIMPLE_CONFIG_DISPLAY_INDEX = 6;  // u16 LE
constexpr size_t SIMPLE_CONFIG_POWER_INDEX   = 8;  // u16 LE
constexpr size_t SIMPLE_CONFIG_CONFIGURED_AT = 10; // u8[6]
constexpr size_t FIRMWARE_FLAGS              = 16; // u8 bits
constexpr size_t RESERVED                    = 17; // u8[5]
constexpr size_t SIZE                        = 22;
} // namespace mfg

namespace pwr { // struct PowerOption, 30 bytes
constexpr size_t POWER_MODE               = 0;  // u8
constexpr size_t BATTERY_CAPACITY_MAH     = 1;  // u24 LE
constexpr size_t SLEEP_TIMEOUT_MS         = 4;  // u16 LE
constexpr size_t TX_POWER                 = 6;  // u8
constexpr size_t SLEEP_FLAGS              = 7;  // u8 bits
constexpr size_t BATTERY_SENSE_PIN        = 8;  // u8
constexpr size_t BATTERY_SENSE_ENABLE_PIN = 9;  // u8
constexpr size_t BATTERY_SENSE_FLAGS      = 10; // u8 bits
constexpr size_t CAPACITY_ESTIMATOR       = 11; // u8
constexpr size_t VOLTAGE_SCALING_FACTOR   = 12; // u16 LE
constexpr size_t DEEP_SLEEP_CURRENT_UA    = 14; // u32 LE
constexpr size_t DEEP_SLEEP_TIME_SECONDS  = 18; // u16 LE
constexpr size_t CHARGE_ENABLE_PIN        = 20; // u8
constexpr size_t CHARGE_STATE_PIN         = 21; // u8
constexpr size_t CHARGER_FLAGS            = 22; // u8 bits
constexpr size_t MIN_WAKE_TIME_SECONDS    = 23; // u16 LE
constexpr size_t SCREEN_TIMEOUT_SECONDS   = 25; // u8
constexpr size_t RESERVED                 = 26; // u8[4]
constexpr size_t SIZE                     = 30;
} // namespace pwr

namespace disp { // struct DisplayConfig, 46 bytes
constexpr size_t INSTANCE_NUMBER        = 0;  // u8
constexpr size_t DISPLAY_TECHNOLOGY     = 1;  // u8
constexpr size_t PANEL_IC_TYPE          = 2;  // u16 LE
constexpr size_t PIXEL_WIDTH            = 4;  // u16 LE
constexpr size_t PIXEL_HEIGHT           = 6;  // u16 LE
constexpr size_t ACTIVE_WIDTH_MM        = 8;  // u16 LE
constexpr size_t ACTIVE_HEIGHT_MM       = 10; // u16 LE
constexpr size_t LEGACY_TAG_TYPE        = 12; // u16 LE
constexpr size_t ROTATION               = 14; // u8
constexpr size_t RESET_PIN              = 15; // u8
constexpr size_t BUSY_PIN               = 16; // u8
constexpr size_t DC_PIN                 = 17; // u8
constexpr size_t CS_PIN                 = 18; // u8
constexpr size_t DATA_PIN               = 19; // u8
constexpr size_t PARTIAL_UPDATE_SUPPORT = 20; // u8
constexpr size_t COLOR_SCHEME           = 21; // u8
constexpr size_t TRANSMISSION_MODES     = 22; // u8 bits
constexpr size_t CLK_PIN                = 23; // u8
constexpr size_t CS_PIN_2               = 24; // u8
constexpr size_t AUX_PINS               = 25; // u8[6]
constexpr size_t FULL_UPDATE_MC         = 31; // u16 LE
constexpr size_t FRAME_SPLIT            = 33; // u8   \.
constexpr size_t FRAME_SCAN             = 34; // u8    |
constexpr size_t PART_WIDTH             = 35; // u16   | frame layout:
constexpr size_t PART_STRIDE            = 37; // u16   | all zero = linear
constexpr size_t PLANE_INVERT           = 39; // u8    |
constexpr size_t PIXEL_PACK             = 40; // u8    |
constexpr size_t ROW_ORDER              = 41; // u8   /
constexpr size_t RESERVED               = 42; // u8[4], must be zero
constexpr size_t SIZE                   = 46;
} // namespace disp

static_assert(sys::SIZE  == CONFIG_SYSTEM_BYTES,       "SystemConfig wire size");
static_assert(mfg::SIZE  == CONFIG_MANUFACTURER_BYTES, "ManufacturerData wire size");
static_assert(pwr::SIZE  == CONFIG_POWER_BYTES,        "PowerOption wire size");
static_assert(disp::SIZE == CONFIG_DISPLAY_BYTES,      "DisplayConfig wire size");
static_assert(sys::PWR_PIN_3 + 1 == sys::SIZE,   "SystemConfig layout");
static_assert(mfg::RESERVED + 5 == mfg::SIZE,    "ManufacturerData layout");
static_assert(pwr::RESERVED + 4 == pwr::SIZE,    "PowerOption layout");
static_assert(disp::RESERVED + 4 == disp::SIZE,  "DisplayConfig layout");

// Battery capacity reported to controllers. The firmware does not know the
// real capacity; this is a typical single-cell LiPo.
constexpr uint32_t BATTERY_CAPACITY_MAH = 3000;

// Append [number:1][id:1] + a zeroed payload of `size` bytes at `p`.
// Returns a pointer to the payload. `number` is the packet's instance index.
uint8_t *appendPacket(uint8_t *&p, uint8_t number, uint8_t id, size_t size) {
    p[0] = number;
    p[1] = id;
    uint8_t *payload = p + 2;
    memset(payload, 0, size);
    p += 2 + size;
    return payload;
}

} // namespace

uint8_t colorSchemeFor(ImageFormat fmt) {
    switch (fmt) {
        case ImageFormat::Monochrome1bppMSB:   return CS_MONO;
        case ImageFormat::Color6_4bppMSB:      return CS_BWGBRY;
        case ImageFormat::Grayscale16_4bppMSB: return CS_GRAY16;
    }
    return CS_MONO;
}

size_t buildConfigBlob(uint8_t *out, size_t cap,
                       const IRenderer &r, const DeviceInfo &info)
{
    if (cap < CONFIG_BLOB_BYTES) return 0;

    uint8_t *p = out;

    // ---- OuterPacketHeader: [length:2 LE][version:1] ----
    // The length is written as zero for now: the CRC is defined over the
    // header with a zero length, and the real value is patched in after.
    wrU16LE(p, 0);
    p[2] = CONFIG_VERSION;
    p += 3;

    // ---- system_config (0x01) ----
    {
        uint8_t *s = appendPacket(p, 0, PKT_SYSTEM, sys::SIZE);
        wrU16LE(s + sys::IC_TYPE, IC_TYPE_ESP32);
        s[sys::COMMUNICATION_MODES] = info.communicationModes;
        s[sys::PWR_PIN] = PIN_UNUSED;
    }

    // ---- manufacturer_data (0x02) ----
    // HomePlate is third-party firmware, and its config is generated, so
    // both flags are reported on every read. manufacturer_id names who the
    // firmware comes from; HomePlate has no registered id, so it is DIY.
    {
        uint8_t *m = appendPacket(p, 0, PKT_MANUFACTURER, mfg::SIZE);
        wrU16LE(m + mfg::MANUFACTURER_ID, MANUFACTURER_DIY);
        m[mfg::FIRMWARE_FLAGS] = FW_FLAG_THIRD_PARTY | FW_FLAG_CONFIG_READ_ONLY;
    }

    // ---- power_option (0x04) ----
    {
        uint8_t *w = appendPacket(p, 0, PKT_POWER, pwr::SIZE);
        w[pwr::POWER_MODE] = POWER_MODE_BATTERY;
        w[pwr::BATTERY_CAPACITY_MAH + 0] = (uint8_t)(BATTERY_CAPACITY_MAH & 0xFF);
        w[pwr::BATTERY_CAPACITY_MAH + 1] = (uint8_t)((BATTERY_CAPACITY_MAH >> 8) & 0xFF);
        w[pwr::BATTERY_CAPACITY_MAH + 2] = (uint8_t)((BATTERY_CAPACITY_MAH >> 16) & 0xFF);
        w[pwr::BATTERY_SENSE_PIN]        = PIN_UNUSED;
        w[pwr::BATTERY_SENSE_ENABLE_PIN] = PIN_UNUSED;
        w[pwr::CAPACITY_ESTIMATOR]       = CAPACITY_EST_LI_ION;
        // How long until the next wake. The field is 16-bit, so intervals
        // beyond ~18 hours are reported as the maximum.
        const uint16_t sleepSec =
            info.deepSleepSec > 0xFFFF ? 0xFFFF : (uint16_t)info.deepSleepSec;
        wrU16LE(w + pwr::DEEP_SLEEP_TIME_SECONDS, sleepSec);
        w[pwr::CHARGE_ENABLE_PIN] = PIN_UNUSED;
        w[pwr::CHARGE_STATE_PIN]  = PIN_UNUSED;
    }

    // ---- display (0x20), instance 0 ----
    // Clients use the size, rotation, colour scheme, transmission modes and
    // frame layout. The panel is driven by the Inkplate library, not by an
    // OpenDisplay controller driver, so panel_ic_type stays 0 and the SPI
    // pin fields say "not present". The frame layout and the reserved tail
    // stay zero: HomePlate takes a plain linear, row-major frame.
    {
        uint8_t *d = appendPacket(p, 0, PKT_DISPLAY, disp::SIZE);
        d[disp::INSTANCE_NUMBER]    = 0;
        d[disp::DISPLAY_TECHNOLOGY] = DISPLAY_TECH_E_PAPER;
        wrU16LE(d + disp::PIXEL_WIDTH,  r.width());
        wrU16LE(d + disp::PIXEL_HEIGHT, r.height());
        d[disp::RESET_PIN] = PIN_UNUSED;
        d[disp::BUSY_PIN]  = PIN_UNUSED;
        d[disp::CS_PIN]    = PIN_UNUSED;
        d[disp::PARTIAL_UPDATE_SUPPORT] = r.supportsPartialUpdate() ? 1 : 0;
        d[disp::COLOR_SCHEME] = colorSchemeFor(r.format());
        d[disp::TRANSMISSION_MODES] =
            TRANSMISSION_DIRECT_WRITE | TRANSMISSION_STREAMING_DECOMPRESSION;
        d[disp::CS_PIN_2] = PIN_UNUSED;
    }

    // ---- CRC, then the real length ----
    const uint16_t crc = crc16ccitt(out, (size_t)(p - out));
    wrU16LE(p, crc);
    p += 2;
    wrU16LE(out, (uint16_t)(p - out));

    return (size_t)(p - out);
}

} // namespace od
