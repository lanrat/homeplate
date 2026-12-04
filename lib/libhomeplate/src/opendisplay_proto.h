// OpenDisplay wire-protocol primitives.
//
// Pure C++ — no Arduino, no network, no hardware dependencies. The
// transport layer (WiFi listener) and the panel renderer live elsewhere.
//
// Transcribed by hand from the canonical OpenDisplay headers, protocol
// revision 2.9 / structs revision 2.15 (2026-12-01):
//   https://github.com/OpenDisplay/opendisplay-protocol
//     src/opendisplay_protocol.h  (opcodes, responses, LAN transport, and
//                                  SECTION 11, "the standard")
//     src/opendisplay_structs.h   (config packet layouts and enums)
// Names follow upstream where practical so the two can be diffed. When
// upstream changes, update the values here and bump the revision above.
//
// Wire format:
//   Request  (host -> device): [cmd_hi][cmd_lo][payload...]
//       The opcode is 16-bit BIG-endian. Payload fields are LITTLE-endian
//       unless stated otherwise.
//   Response (device -> host): [status][cmd_echo][data...]
//       status   = RESP_ACK (0x00) or RESP_NACK (0xFF)
//       cmd_echo = the LOW byte of the command being answered
//       There is no "ACK flag": an ACK to 0x0070 is the two bytes 00 70.
//   On the LAN transport every frame is prefixed [len:2 LE], len 1..4094.

#pragma once

#include <stdint.h>
#include <stddef.h>

namespace od {

// Protocol revision this file was transcribed from.
static constexpr uint8_t PROTOCOL_VERSION_MAJOR = 2;
static constexpr uint8_t PROTOCOL_VERSION_MINOR = 9;
// READ_IDENT proto_minor >= this states that the display meets every MUST
// of SECTION 11.1. Firmware must not report it before that is true.
static constexpr uint8_t STANDARD_PROTO_MINOR   = 9;

// 16-bit opcodes, big-endian on the wire. Listed for every opcode the
// session names explicitly; anything else gets the unknown-opcode NACK.
enum CommandCode : uint16_t {
    CMD_REBOOT               = 0x000F,
    CMD_CONFIG_READ          = 0x0040,
    CMD_CONFIG_WRITE         = 0x0041,
    CMD_CONFIG_CHUNK         = 0x0042,
    CMD_FIRMWARE_VERSION     = 0x0043,
    CMD_READ_MSD             = 0x0044,
    CMD_CONFIG_CLEAR         = 0x0045,
    CMD_READ_IDENT           = 0x0046,
    CMD_AUTHENTICATE         = 0x0050,
    CMD_ENTER_DFU            = 0x0051,
    CMD_POWER_OFF            = 0x0052,
    CMD_DEEP_SLEEP           = 0x0053,
    CMD_DIRECT_WRITE_START   = 0x0070,
    CMD_DIRECT_WRITE_DATA    = 0x0071,
    CMD_DIRECT_WRITE_END     = 0x0072,
    CMD_LED_ACTIVATE         = 0x0073, // host->device; see RESP_ collision below
    CMD_LED_STOP             = 0x0075,
    CMD_PARTIAL_WRITE_START  = 0x0076,
    CMD_BUZZER               = 0x0077,
};

// Response status byte (frame position 0).
static constexpr uint8_t RESP_ACK  = 0x00;
static constexpr uint8_t RESP_NACK = 0xFF;

// Unsolicited device->host notifications sent after a DIRECT_WRITE_END,
// framed [RESP_ACK][echo]. 0x73 is also the echo of CMD_LED_ACTIVATE; the
// two are told apart by which command the client just issued.
static constexpr uint8_t RESP_DIRECT_WRITE_REFRESH_SUCCESS = 0x73;
static constexpr uint8_t RESP_DIRECT_WRITE_REFRESH_TIMEOUT = 0x74;

// NACK error codes. Each is scoped to the opcode it is echoed with.
static constexpr uint8_t ERR_CONFIG_READ_ONLY = 0x02; // 0x41 / 0x42

// Size budgets.
static constexpr uint16_t LAN_TCP_PORT           = 2446;
static constexpr uint16_t LAN_MAX_FRAME          = 4096; // [len:2] + payload
static constexpr uint16_t LAN_MAX_PAYLOAD        = 4094; // LAN_MAX_FRAME - 2
static constexpr uint16_t LAN_READ_TIMEOUT_S     = 30;   // idle timeout
static constexpr uint16_t BLE_DATA_CHUNK_MAX     = 230;  // DATA bytes per BLE frame
static constexpr uint16_t MAX_RESPONSE_DATA_SIZE = 100;  // CONFIG_READ frame size
static constexpr uint8_t  FW_VERSION_SHA_MAX     = 40;

// DisplayConfig.color_scheme. 8 is retired, 9 and 10 are never valid here.
enum ColorScheme : uint8_t {
    CS_MONO        = 0, // 1 bpp, 0 black / 1 white
    CS_BWR         = 1, // two 1 bpp planes
    CS_BWY         = 2, // two 1 bpp planes
    CS_BWRY        = 3, // 2 bpp
    CS_BWGBRY      = 4, // 4 bpp: 0 K, 1 W, 2 Y, 3 R, 5 B, 6 G
    CS_GRAY4       = 5, // two 1 bpp planes
    CS_GRAY16      = 6, // 4 bpp, 0 black .. 15 white
    CS_SEVEN_COLOR = 7, // extension
};

// SystemConfig.ic_type.
static constexpr uint16_t IC_TYPE_ESP32 = 9; // classic ESP32

// SystemConfig.communication_modes bits.
static constexpr uint8_t COMM_MODE_BLE  = 1u << 0;
static constexpr uint8_t COMM_MODE_WIFI = 1u << 2;

// ManufacturerData.manufacturer_id and firmware_flags (byte 16).
static constexpr uint16_t MANUFACTURER_DIY         = 0;
static constexpr uint8_t  FW_FLAG_THIRD_PARTY      = 1u << 0;
static constexpr uint8_t  FW_FLAG_CONFIG_READ_ONLY = 1u << 1;

// PowerOption enums.
static constexpr uint8_t POWER_MODE_BATTERY  = 1;
static constexpr uint8_t CAPACITY_EST_LI_ION = 1;

// DisplayConfig enums and transmission_modes bits. Bit 1 (ZIP) is a
// deprecated alias of bit 0 that writers leave clear.
static constexpr uint8_t DISPLAY_TECH_E_PAPER                 = 1;
static constexpr uint8_t TRANSMISSION_STREAMING_DECOMPRESSION = 1u << 0;
static constexpr uint8_t TRANSMISSION_DIRECT_WRITE            = 1u << 3;

// "Pin not present" sentinel for config pin fields.
static constexpr uint8_t PIN_UNUSED = 0xFF;

// READ_IDENT fw_target for firmware that is not OpenDisplay's own.
static constexpr uint8_t IDENT_TARGET_THIRD_PARTY = 0x80;

// On-wire config container version (OuterPacketHeader.version).
static constexpr uint8_t CONFIG_VERSION = 1;

// --- Endian helpers ---------------------------------------------------------

inline uint16_t rdU16BE(const uint8_t *b) {
    return (uint16_t)((uint16_t)b[0] << 8 | (uint16_t)b[1]);
}
inline uint16_t rdU16LE(const uint8_t *b) {
    return (uint16_t)((uint16_t)b[0] | (uint16_t)b[1] << 8);
}
inline uint32_t rdU32LE(const uint8_t *b) {
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}
inline void wrU16BE(uint8_t *b, uint16_t v) {
    b[0] = (uint8_t)(v >> 8);
    b[1] = (uint8_t)(v & 0xFF);
}
inline void wrU16LE(uint8_t *b, uint16_t v) {
    b[0] = (uint8_t)(v & 0xFF);
    b[1] = (uint8_t)(v >> 8);
}

// --- Response builders ------------------------------------------------------

// [0x00][cmd_lo]. Returns bytes written (always 2).
inline size_t buildAck(uint8_t *out, uint16_t cmd) {
    out[0] = RESP_ACK;
    out[1] = (uint8_t)(cmd & 0xFF);
    return 2;
}

// [0xFF][cmd_lo] — refused, or an opcode this firmware does not implement.
// Returns bytes written (always 2).
inline size_t buildNack(uint8_t *out, uint16_t cmd) {
    out[0] = RESP_NACK;
    out[1] = (uint8_t)(cmd & 0xFF);
    return 2;
}

// [0xFF][cmd_lo][err][0x00] — refusal with an opcode-scoped error code.
// Returns bytes written (always 4).
inline size_t buildNackErr(uint8_t *out, uint16_t cmd, uint8_t err) {
    out[0] = RESP_NACK;
    out[1] = (uint8_t)(cmd & 0xFF);
    out[2] = err;
    out[3] = 0x00;
    return 4;
}

// CRC16-CCITT (poly 0x1021, no reflection, no final XOR). Pass the running
// value as `crc` to continue over a second buffer; start from 0xFFFF.
inline uint16_t crc16ccitt(const uint8_t *buf, size_t len, uint16_t crc = 0xFFFF) {
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)buf[i] << 8;
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

} // namespace od
