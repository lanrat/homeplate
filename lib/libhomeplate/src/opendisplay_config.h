// OpenDisplay config container builder for CMD_CONFIG_READ (0x0040).
//
// HomePlate has no stored OpenDisplay config: the container is generated
// from firmware on every read and cannot be written. It carries the four
// packets the standard requires — system_config (0x01), manufacturer_data
// (0x02), power_option (0x04) and one display (0x20) — and nothing else.
// Layouts are from opendisplay_structs.h (structs revision 2.15).

#pragma once

#include "opendisplay_session.h"

#include <stdint.h>
#include <stddef.h>

namespace od {

// Payload sizes of the four packets, excluding their 2-byte packet header.
constexpr size_t CONFIG_SYSTEM_BYTES       = 22;
constexpr size_t CONFIG_MANUFACTURER_BYTES = 22;
constexpr size_t CONFIG_POWER_BYTES        = 30;
constexpr size_t CONFIG_DISPLAY_BYTES      = 46;

// Size of the whole container:
//   [length:2 LE][version:1][4 x ([number:1][id:1][payload])][crc:2 LE]
constexpr size_t CONFIG_BLOB_BYTES =
    3 +
    (2 + CONFIG_SYSTEM_BYTES) + (2 + CONFIG_MANUFACTURER_BYTES) +
    (2 + CONFIG_POWER_BYTES) + (2 + CONFIG_DISPLAY_BYTES) +
    2;

// DisplayConfig.color_scheme value for a renderer's image format.
uint8_t colorSchemeFor(ImageFormat fmt);

// Build the config container into `out`. This is the stored-config form,
// without the response echo or chunk headers — the session adds those.
//
//   length  = total container size, including the length field and the CRC
//   version = CONFIG_VERSION
//   crc     = CRC16-CCITT over length + version + packets, computed as if
//             the length field were 0x0000 (a mandatory upstream quirk)
//
// Returns bytes written (CONFIG_BLOB_BYTES), or 0 if cap is too small.
size_t buildConfigBlob(uint8_t *out, size_t cap,
                       const IRenderer &r, const DeviceInfo &info);

} // namespace od
