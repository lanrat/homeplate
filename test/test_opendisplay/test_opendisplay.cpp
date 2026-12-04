// Byte-exact tests for the OpenDisplay session and config builder.
//
// Expected bytes are written out from the upstream protocol headers
// (opendisplay_protocol.h 2.9, opendisplay_structs.h 2.15), not derived from
// the code under test, so a wrong offset or response shape fails here.

#include <unity.h>

#include "opendisplay_config.h"
#include "opendisplay_proto.h"
#include "opendisplay_session.h"

#include <string.h>
#include <vector>

using Frame = std::vector<uint8_t>;

namespace {

// Scripted transport: hands the session a queue of request frames and
// records every response frame. Reports "disconnected" once drained.
class FakeTransport : public od::ITransport {
public:
    std::vector<Frame> in;
    std::vector<Frame> out;
    size_t next = 0;

    int recvFrame(uint8_t *buf, size_t cap, uint32_t) override {
        if (next >= in.size()) return -1;
        const Frame &f = in[next++];
        if (f.size() > cap) return -1;
        memcpy(buf, f.data(), f.size());
        return (int)f.size();
    }
    bool sendFrame(const uint8_t *payload, uint16_t len) override {
        out.emplace_back(payload, payload + len);
        return true;
    }
    bool connected() const override { return next < in.size(); }
};

class FakeRenderer : public od::IRenderer {
public:
    uint16_t w = 16;
    uint16_t h = 8;
    od::ImageFormat fmt = od::ImageFormat::Monochrome1bppMSB;
    bool renderResult = true;
    int renderCalls = 0;
    Frame rendered;

    uint16_t width() const override { return w; }
    uint16_t height() const override { return h; }
    od::ImageFormat format() const override { return fmt; }
    uint32_t expectedBytes() const override {
        const uint32_t bpp = fmt == od::ImageFormat::Monochrome1bppMSB ? 1 : 4;
        return (uint32_t)w * h * bpp / 8;
    }
    bool supportsPartialUpdate() const override { return false; }
    bool renderImage(const uint8_t *buf, uint32_t len) override {
        renderCalls++;
        rendered.assign(buf, buf + len);
        return renderResult;
    }
};

// The 16x8 mono test frame (16 bytes) and the same frame as a zlib stream
// with a 512-byte window (python: zlib.compressobj(9, wbits=9)).
const Frame kFrame = {0xFF, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0xFF, 0x00,
                      0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55};
const Frame kFrameZlib = {0x18, 0xD3, 0xFB, 0xCF, 0xF0, 0x1F, 0x0C, 0x57,
                          0x85, 0x42, 0x20, 0x00, 0x46, 0x74, 0x07, 0xF9};

od::DeviceInfo testInfo() {
    od::DeviceInfo info;
    od::setFirmwareVersion(info, "1.2.6-3-gabc1234");
    info.communicationModes = od::COMM_MODE_WIFI;
    info.deepSleepSec = 1200;
    return info;
}

Frame cmd(uint16_t opcode, const Frame &payload = {}) {
    Frame f = {(uint8_t)(opcode >> 8), (uint8_t)(opcode & 0xFF)};
    f.insert(f.end(), payload.begin(), payload.end());
    return f;
}

Frame concat(const Frame &a, const Frame &b) {
    Frame f = a;
    f.insert(f.end(), b.begin(), b.end());
    return f;
}

// Run a session over the given requests; returns runSession's result.
bool run(FakeTransport &t, FakeRenderer &r, std::vector<Frame> requests) {
    t.in = std::move(requests);
    return od::runSession(t, r, nullptr, 1000, testInfo());
}

void assertFrame(const Frame &expected, const Frame &actual) {
    TEST_ASSERT_EQUAL_UINT32(expected.size(), actual.size());
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected.data(), actual.data(), expected.size());
}

} // namespace

void setUp(void) {}
void tearDown(void) {}

// --- Primitives -------------------------------------------------------------

void test_crc16_ccitt_false_check_value(void)
{
    // The standard check value for CRC-16/CCITT-FALSE.
    const uint8_t s[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    TEST_ASSERT_EQUAL_HEX16(0x29B1, od::crc16ccitt(s, sizeof(s)));
}

void test_response_shapes(void)
{
    uint8_t f[4];
    // [status][low byte of the command] — no flag on the echo.
    TEST_ASSERT_EQUAL_UINT32(2, od::buildAck(f, 0x0070));
    TEST_ASSERT_EQUAL_HEX8(0x00, f[0]);
    TEST_ASSERT_EQUAL_HEX8(0x70, f[1]);
    TEST_ASSERT_EQUAL_UINT32(2, od::buildNack(f, 0x0072));
    TEST_ASSERT_EQUAL_HEX8(0xFF, f[0]);
    TEST_ASSERT_EQUAL_HEX8(0x72, f[1]);
    TEST_ASSERT_EQUAL_UINT32(4, od::buildNackErr(f, 0x0041, 0x02));
    const uint8_t expected[] = {0xFF, 0x41, 0x02, 0x00};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected, f, 4);
}

void test_set_firmware_version(void)
{
    od::DeviceInfo i;
    od::setFirmwareVersion(i, "1.2.6-3-gabc1234");
    TEST_ASSERT_EQUAL_UINT8(1, i.fwMinor);
    TEST_ASSERT_EQUAL_UINT8(2, i.fwPatch);
    TEST_ASSERT_EQUAL_STRING("1.2.6-3-gabc1234", i.fwVersionText);

    od::setFirmwareVersion(i, "v2.10");
    TEST_ASSERT_EQUAL_UINT8(2, i.fwMinor);
    TEST_ASSERT_EQUAL_UINT8(10, i.fwPatch);

    od::setFirmwareVersion(i, "7");
    TEST_ASSERT_EQUAL_UINT8(7, i.fwMinor);
    TEST_ASSERT_EQUAL_UINT8(0, i.fwPatch);

    // A bare commit hash that happens to start with digits is not a version
    // worth trusting, but it must not crash or overflow.
    od::setFirmwareVersion(i, "999999.300");
    TEST_ASSERT_EQUAL_UINT8(255, i.fwMinor);
    TEST_ASSERT_EQUAL_UINT8(255, i.fwPatch);

    od::setFirmwareVersion(i, "dev");
    TEST_ASSERT_EQUAL_UINT8(0, i.fwMinor);
    TEST_ASSERT_EQUAL_UINT8(0, i.fwPatch);

    od::setFirmwareVersion(i, nullptr);
    TEST_ASSERT_EQUAL_UINT8(0, i.fwMinor);
    TEST_ASSERT_NULL(i.fwVersionText);
}

// --- Config container -------------------------------------------------------

// Offsets of each packet payload inside the container:
//   3 header, then [number][id][payload] per packet.
enum : size_t {
    kSys  = 3 + 2,                 // system_config payload, 22 bytes
    kMfg  = kSys + 22 + 2,         // manufacturer_data payload, 22 bytes
    kPwr  = kMfg + 22 + 2,         // power_option payload, 30 bytes
    kDisp = kPwr + 30 + 2,         // display payload, 46 bytes
    kCrc  = kDisp + 46,            // crc16, 2 bytes
    kTotal = kCrc + 2,             // 133
};

void test_config_blob_layout(void)
{
    FakeRenderer r;
    r.w = 1200;
    r.h = 825;
    r.fmt = od::ImageFormat::Grayscale16_4bppMSB;
    uint8_t b[od::CONFIG_BLOB_BYTES];
    TEST_ASSERT_EQUAL_UINT32(133, od::CONFIG_BLOB_BYTES);
    TEST_ASSERT_EQUAL_UINT32(kTotal, od::buildConfigBlob(b, sizeof(b), r, testInfo()));

    // Outer header: length = whole container incl. CRC, version 1.
    TEST_ASSERT_EQUAL_UINT16(133, od::rdU16LE(b));
    TEST_ASSERT_EQUAL_UINT8(1, b[2]);

    // Packet headers: [number][id], the four required packets in id order.
    TEST_ASSERT_EQUAL_HEX8(0x01, b[kSys - 1]);
    TEST_ASSERT_EQUAL_HEX8(0x02, b[kMfg - 1]);
    TEST_ASSERT_EQUAL_HEX8(0x04, b[kPwr - 1]);
    TEST_ASSERT_EQUAL_HEX8(0x20, b[kDisp - 1]);
    TEST_ASSERT_EQUAL_UINT8(0, b[kDisp - 2]); // display instance 0

    // system_config: ic_type u16 @0 = 9 (classic ESP32), communication_modes
    // @2 = WiFi (bit 2).
    TEST_ASSERT_EQUAL_UINT16(9, od::rdU16LE(b + kSys + 0));
    TEST_ASSERT_EQUAL_HEX8(0x04, b[kSys + 2]);

    // manufacturer_data: manufacturer_id u16 @0 = 0 (DIY); firmware_flags
    // @16 = THIRD_PARTY | CONFIG_READ_ONLY.
    TEST_ASSERT_EQUAL_UINT16(0, od::rdU16LE(b + kMfg + 0));
    TEST_ASSERT_EQUAL_HEX8(0x03, b[kMfg + 16]);

    // power_option: power_mode @0 = battery (1); capacity u24 @1 = 3000;
    // battery_sense_flags @10 stays 0; capacity_estimator @11 = Li-ion (1);
    // deep_sleep_current_ua u32 @14 stays 0; deep_sleep_time_seconds
    // u16 @18 = 1200.
    TEST_ASSERT_EQUAL_UINT8(1, b[kPwr + 0]);
    TEST_ASSERT_EQUAL_HEX8(0xB8, b[kPwr + 1]);
    TEST_ASSERT_EQUAL_HEX8(0x0B, b[kPwr + 2]);
    TEST_ASSERT_EQUAL_HEX8(0x00, b[kPwr + 3]);
    TEST_ASSERT_EQUAL_UINT8(0, b[kPwr + 10]);
    TEST_ASSERT_EQUAL_UINT8(1, b[kPwr + 11]);
    TEST_ASSERT_EQUAL_UINT32(0, od::rdU32LE(b + kPwr + 14));
    TEST_ASSERT_EQUAL_UINT16(1200, od::rdU16LE(b + kPwr + 18));

    // display: technology @1 = e-paper (1); width u16 @4; height u16 @6;
    // rotation @14 = 0; partial_update_support @20 = 0; color_scheme @21 =
    // GRAY16 (6); transmission_modes @22 = direct write (bit 3) + streaming
    // decompression (bit 0), with the deprecated ZIP bit 1 clear.
    TEST_ASSERT_EQUAL_UINT8(1, b[kDisp + 1]);
    TEST_ASSERT_EQUAL_UINT16(1200, od::rdU16LE(b + kDisp + 4));
    TEST_ASSERT_EQUAL_UINT16(825, od::rdU16LE(b + kDisp + 6));
    TEST_ASSERT_EQUAL_UINT8(0, b[kDisp + 14]);
    TEST_ASSERT_EQUAL_UINT8(0, b[kDisp + 20]);
    TEST_ASSERT_EQUAL_UINT8(6, b[kDisp + 21]);
    TEST_ASSERT_EQUAL_HEX8(0x09, b[kDisp + 22]);
    // Frame layout (33-41) and the reserved tail (42-45) are all zero: a
    // plain linear frame. Clients refuse a non-zero reserved tail.
    for (size_t i = 33; i < 46; i++) {
        TEST_ASSERT_EQUAL_UINT8(0, b[kDisp + i]);
    }
}

void test_config_blob_color_schemes(void)
{
    FakeRenderer r;
    uint8_t b[od::CONFIG_BLOB_BYTES];
    r.fmt = od::ImageFormat::Monochrome1bppMSB;
    od::buildConfigBlob(b, sizeof(b), r, testInfo());
    TEST_ASSERT_EQUAL_UINT8(0, b[kDisp + 21]); // MONO
    r.fmt = od::ImageFormat::Color6_4bppMSB;
    od::buildConfigBlob(b, sizeof(b), r, testInfo());
    TEST_ASSERT_EQUAL_UINT8(4, b[kDisp + 21]); // BWGBRY
}

void test_config_blob_crc_treats_length_as_zero(void)
{
    FakeRenderer r;
    uint8_t b[od::CONFIG_BLOB_BYTES];
    od::buildConfigBlob(b, sizeof(b), r, testInfo());
    // CRC is over length + version + packets with the length field read as
    // 0x0000, stored little-endian after the packets.
    uint8_t zeroed[od::CONFIG_BLOB_BYTES];
    memcpy(zeroed, b, sizeof(b));
    zeroed[0] = 0;
    zeroed[1] = 0;
    TEST_ASSERT_EQUAL_HEX16(od::crc16ccitt(zeroed, kCrc), od::rdU16LE(b + kCrc));
}

void test_config_blob_clamps_long_sleep(void)
{
    FakeRenderer r;
    od::DeviceInfo info = testInfo();
    info.deepSleepSec = 24 * 60 * 60; // does not fit in 16 bits
    uint8_t b[od::CONFIG_BLOB_BYTES];
    od::buildConfigBlob(b, sizeof(b), r, info);
    TEST_ASSERT_EQUAL_UINT16(0xFFFF, od::rdU16LE(b + kPwr + 18));
}

void test_config_blob_rejects_small_buffer(void)
{
    FakeRenderer r;
    uint8_t b[od::CONFIG_BLOB_BYTES - 1];
    TEST_ASSERT_EQUAL_UINT32(0, od::buildConfigBlob(b, sizeof(b), r, testInfo()));
}

// --- Read-only commands -----------------------------------------------------

void test_config_read_is_chunked(void)
{
    FakeTransport t;
    FakeRenderer r;
    run(t, r, {cmd(od::CMD_CONFIG_READ)});

    uint8_t blob[od::CONFIG_BLOB_BYTES];
    od::buildConfigBlob(blob, sizeof(blob), r, testInfo());

    // 133 bytes in frames of at most 100: chunk 0 carries a 6-byte header
    // ([00][40][chunk:2 LE][total:2 LE]) + 94 data bytes, chunk 1 a 4-byte
    // header + the remaining 39.
    TEST_ASSERT_EQUAL_UINT32(2, t.out.size());
    TEST_ASSERT_EQUAL_UINT32(100, t.out[0].size());
    TEST_ASSERT_EQUAL_UINT32(4 + 39, t.out[1].size());
    const uint8_t head0[] = {0x00, 0x40, 0x00, 0x00, 133, 0x00};
    const uint8_t head1[] = {0x00, 0x40, 0x01, 0x00};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(head0, t.out[0].data(), sizeof(head0));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(head1, t.out[1].data(), sizeof(head1));

    Frame joined(t.out[0].begin() + 6, t.out[0].end());
    joined.insert(joined.end(), t.out[1].begin() + 4, t.out[1].end());
    TEST_ASSERT_EQUAL_UINT32(sizeof(blob), joined.size());
    TEST_ASSERT_EQUAL_HEX8_ARRAY(blob, joined.data(), sizeof(blob));
}

void test_firmware_version(void)
{
    FakeTransport t;
    FakeRenderer r;
    run(t, r, {cmd(od::CMD_FIRMWARE_VERSION)});
    // [00][43][major=3][minor=1][shaLen=16]["1.2.6-3-gabc1234"][patch=2]
    Frame expected = {0x00, 0x43, 3, 1, 16};
    const char *text = "1.2.6-3-gabc1234";
    expected.insert(expected.end(), text, text + 16);
    expected.push_back(2);
    TEST_ASSERT_EQUAL_UINT32(1, t.out.size());
    assertFrame(expected, t.out[0]);
}

void test_firmware_version_text_is_bounded_and_never_empty(void)
{
    FakeTransport t;
    FakeRenderer r;
    od::DeviceInfo info;
    t.in = {cmd(od::CMD_FIRMWARE_VERSION)};
    od::runSession(t, r, nullptr, 1000, info);
    // No version text: clients reject shaLen 0, so a placeholder is sent.
    TEST_ASSERT_EQUAL_UINT8(9, t.out[0][4]);
    TEST_ASSERT_EQUAL_MEMORY("homeplate", t.out[0].data() + 5, 9);

    FakeTransport t2;
    od::setFirmwareVersion(info, "0123456789012345678901234567890123456789-too-long");
    t2.in = {cmd(od::CMD_FIRMWARE_VERSION)};
    od::runSession(t2, r, nullptr, 1000, info);
    TEST_ASSERT_EQUAL_UINT8(40, t2.out[0][4]);
    TEST_ASSERT_EQUAL_UINT32(2 + 3 + 40 + 1, t2.out[0].size());
}

void test_read_ident(void)
{
    FakeTransport t;
    FakeRenderer r;
    r.w = 600;
    r.h = 448;
    r.fmt = od::ImageFormat::Color6_4bppMSB;
    run(t, r, {cmd(od::CMD_READ_IDENT)});
    const Frame expected = {
        0x00, 0x46,
        8,          // proto_minor: below 9, a WiFi-only build does not conform
        0x80,       // fw_target: third-party
        1,          // display_count
        0x00, 0x00, // panel_ic_type
        0x58, 0x02, // pixel_width 600
        0xC0, 0x01, // pixel_height 448
        4,          // color_scheme BWGBRY
        0,          // flags
        0, 0,       // max_config (read-only)
        0, 0,       // max_seq_steps
        0,          // escapes
        0,          // board_len
    };
    TEST_ASSERT_EQUAL_UINT32(1, t.out.size());
    assertFrame(expected, t.out[0]);
}

void test_read_ident_reports_conformance_when_told(void)
{
    FakeTransport t;
    FakeRenderer r;
    od::DeviceInfo info = testInfo();
    info.conformsToStandard = true;
    t.in = {cmd(od::CMD_READ_IDENT)};
    od::runSession(t, r, nullptr, 1000, info);
    TEST_ASSERT_EQUAL_UINT8(9, t.out[0][2]);
}

void test_config_writes_are_refused_read_only(void)
{
    FakeTransport t;
    FakeRenderer r;
    run(t, r, {cmd(od::CMD_CONFIG_WRITE, {1, 2, 3}),
               cmd(od::CMD_CONFIG_CHUNK, {4, 5}),
               cmd(od::CMD_CONFIG_CLEAR)});
    TEST_ASSERT_EQUAL_UINT32(3, t.out.size());
    assertFrame({0xFF, 0x41, 0x02, 0x00}, t.out[0]);
    assertFrame({0xFF, 0x42, 0x02, 0x00}, t.out[1]);
    assertFrame({0xFF, 0x45}, t.out[2]);
}

void test_unimplemented_opcodes_are_nacked(void)
{
    FakeTransport t;
    FakeRenderer r;
    run(t, r, {cmd(od::CMD_ENTER_DFU), cmd(od::CMD_POWER_OFF),
               cmd(od::CMD_DEEP_SLEEP), cmd(od::CMD_LED_ACTIVATE, {0}),
               cmd(od::CMD_PARTIAL_WRITE_START), cmd(od::CMD_REBOOT),
               cmd(0x0099)});
    TEST_ASSERT_EQUAL_UINT32(7, t.out.size());
    assertFrame({0xFF, 0x51}, t.out[0]);
    assertFrame({0xFF, 0x52}, t.out[1]);
    assertFrame({0xFF, 0x53}, t.out[2]);
    assertFrame({0xFF, 0x73}, t.out[3]);
    assertFrame({0xFF, 0x76}, t.out[4]);
    assertFrame({0xFF, 0x0F}, t.out[5]);
    assertFrame({0xFF, 0x99}, t.out[6]);
    TEST_ASSERT_EQUAL_INT(0, r.renderCalls);
}

// --- Uploads ----------------------------------------------------------------

void test_upload_uncompressed(void)
{
    FakeTransport t;
    FakeRenderer r;
    const Frame first(kFrame.begin(), kFrame.begin() + 10);
    const Frame second(kFrame.begin() + 10, kFrame.end());
    bool ok = run(t, r, {cmd(od::CMD_DIRECT_WRITE_START),
                         cmd(od::CMD_DIRECT_WRITE_DATA, first),
                         cmd(od::CMD_DIRECT_WRITE_DATA, second),
                         cmd(od::CMD_DIRECT_WRITE_END, {0x00})});
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_EQUAL_UINT32(5, t.out.size());
    assertFrame({0x00, 0x70}, t.out[0]);
    assertFrame({0x00, 0x71}, t.out[1]);
    assertFrame({0x00, 0x71}, t.out[2]);
    assertFrame({0x00, 0x72}, t.out[3]);
    assertFrame({0x00, 0x73}, t.out[4]); // refresh done
    TEST_ASSERT_EQUAL_INT(1, r.renderCalls);
    assertFrame(kFrame, r.rendered);
}

void test_upload_end_without_refresh_byte(void)
{
    FakeTransport t;
    FakeRenderer r;
    bool ok = run(t, r, {cmd(od::CMD_DIRECT_WRITE_START),
                         cmd(od::CMD_DIRECT_WRITE_DATA, kFrame),
                         cmd(od::CMD_DIRECT_WRITE_END)});
    TEST_ASSERT_TRUE(ok);
    assertFrame({0x00, 0x72}, t.out[2]);
    assertFrame({0x00, 0x73}, t.out[3]);
}

void test_upload_compressed(void)
{
    FakeTransport t;
    FakeRenderer r;
    // [uncompressed_size:4 LE] + the first zlib bytes inline, rest via DATA.
    const Frame size = {16, 0, 0, 0};
    const Frame inlineZ(kFrameZlib.begin(), kFrameZlib.begin() + 6);
    const Frame restZ(kFrameZlib.begin() + 6, kFrameZlib.end());
    bool ok = run(t, r, {cmd(od::CMD_DIRECT_WRITE_START, concat(size, inlineZ)),
                         cmd(od::CMD_DIRECT_WRITE_DATA, restZ),
                         cmd(od::CMD_DIRECT_WRITE_END, {0x00})});
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_EQUAL_UINT32(4, t.out.size());
    assertFrame({0x00, 0x70}, t.out[0]);
    assertFrame({0x00, 0x71}, t.out[1]);
    assertFrame({0x00, 0x72}, t.out[2]);
    assertFrame({0x00, 0x73}, t.out[3]);
    assertFrame(kFrame, r.rendered);
}

void test_upload_render_failure_reports_timeout(void)
{
    FakeTransport t;
    FakeRenderer r;
    r.renderResult = false;
    bool ok = run(t, r, {cmd(od::CMD_DIRECT_WRITE_START),
                         cmd(od::CMD_DIRECT_WRITE_DATA, kFrame),
                         cmd(od::CMD_DIRECT_WRITE_END, {0x00})});
    TEST_ASSERT_FALSE(ok);
    assertFrame({0x00, 0x72}, t.out[2]);
    assertFrame({0x00, 0x74}, t.out[3]);
}

void test_upload_short_is_refused_at_end(void)
{
    FakeTransport t;
    FakeRenderer r;
    const Frame part(kFrame.begin(), kFrame.begin() + 15);
    bool ok = run(t, r, {cmd(od::CMD_DIRECT_WRITE_START),
                         cmd(od::CMD_DIRECT_WRITE_DATA, part),
                         cmd(od::CMD_DIRECT_WRITE_END, {0x00}),
                         // the NACK aborted the transfer
                         cmd(od::CMD_DIRECT_WRITE_DATA, {0x01})});
    TEST_ASSERT_FALSE(ok);
    TEST_ASSERT_EQUAL_UINT32(4, t.out.size());
    assertFrame({0xFF, 0x72}, t.out[2]);
    assertFrame({0xFF, 0x71}, t.out[3]);
    TEST_ASSERT_EQUAL_INT(0, r.renderCalls);
}

void test_upload_extra_bytes_are_dropped(void)
{
    FakeTransport t;
    FakeRenderer r;
    bool ok = run(t, r, {cmd(od::CMD_DIRECT_WRITE_START),
                         cmd(od::CMD_DIRECT_WRITE_DATA, concat(kFrame, {0xDE, 0xAD})),
                         cmd(od::CMD_DIRECT_WRITE_DATA, {0xBE, 0xEF}),
                         cmd(od::CMD_DIRECT_WRITE_END, {0x00})});
    TEST_ASSERT_TRUE(ok);
    assertFrame({0x00, 0x71}, t.out[1]);
    assertFrame({0x00, 0x71}, t.out[2]);
    assertFrame(kFrame, r.rendered);
}

void test_upload_start_with_short_payload_is_refused(void)
{
    FakeTransport t;
    FakeRenderer r;
    run(t, r, {cmd(od::CMD_DIRECT_WRITE_START, {0x01}),
               cmd(od::CMD_DIRECT_WRITE_START, {0x01, 0x02, 0x03}),
               cmd(od::CMD_DIRECT_WRITE_DATA, kFrame)});
    assertFrame({0xFF, 0x70}, t.out[0]);
    assertFrame({0xFF, 0x70}, t.out[1]);
    assertFrame({0xFF, 0x71}, t.out[2]); // no upload was started
}

void test_upload_compressed_with_wrong_size_is_refused(void)
{
    FakeTransport t;
    FakeRenderer r;
    run(t, r, {cmd(od::CMD_DIRECT_WRITE_START, concat({17, 0, 0, 0}, kFrameZlib))});
    assertFrame({0xFF, 0x70}, t.out[0]);
}

void test_upload_compressed_truncated_is_refused_at_end(void)
{
    FakeTransport t;
    FakeRenderer r;
    const Frame half(kFrameZlib.begin(), kFrameZlib.begin() + 8);
    bool ok = run(t, r, {cmd(od::CMD_DIRECT_WRITE_START, concat({16, 0, 0, 0}, half)),
                         cmd(od::CMD_DIRECT_WRITE_END, {0x00})});
    TEST_ASSERT_FALSE(ok);
    assertFrame({0x00, 0x70}, t.out[0]);
    assertFrame({0xFF, 0x72}, t.out[1]);
    TEST_ASSERT_EQUAL_INT(0, r.renderCalls);
}

void test_data_and_end_without_start_are_refused(void)
{
    FakeTransport t;
    FakeRenderer r;
    run(t, r, {cmd(od::CMD_DIRECT_WRITE_DATA, {0x00}),
               cmd(od::CMD_DIRECT_WRITE_END, {0x00})});
    assertFrame({0xFF, 0x71}, t.out[0]);
    assertFrame({0xFF, 0x72}, t.out[1]);
    TEST_ASSERT_EQUAL_INT(0, r.renderCalls);
}

void test_empty_data_chunk_aborts_upload(void)
{
    FakeTransport t;
    FakeRenderer r;
    run(t, r, {cmd(od::CMD_DIRECT_WRITE_START),
               cmd(od::CMD_DIRECT_WRITE_DATA),
               cmd(od::CMD_DIRECT_WRITE_END, {0x00})});
    assertFrame({0x00, 0x70}, t.out[0]);
    assertFrame({0xFF, 0x71}, t.out[1]);
    assertFrame({0xFF, 0x72}, t.out[2]);
}

void test_new_start_aborts_current_upload(void)
{
    FakeTransport t;
    FakeRenderer r;
    const Frame junk(10, 0x11);
    bool ok = run(t, r, {cmd(od::CMD_DIRECT_WRITE_START),
                         cmd(od::CMD_DIRECT_WRITE_DATA, junk),
                         cmd(od::CMD_DIRECT_WRITE_START),
                         cmd(od::CMD_DIRECT_WRITE_DATA, kFrame),
                         cmd(od::CMD_DIRECT_WRITE_END, {0x00})});
    TEST_ASSERT_TRUE(ok);
    // The frame is the second upload alone, not the junk followed by it.
    assertFrame(kFrame, r.rendered);
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_crc16_ccitt_false_check_value);
    RUN_TEST(test_response_shapes);
    RUN_TEST(test_set_firmware_version);
    RUN_TEST(test_config_blob_layout);
    RUN_TEST(test_config_blob_color_schemes);
    RUN_TEST(test_config_blob_crc_treats_length_as_zero);
    RUN_TEST(test_config_blob_clamps_long_sleep);
    RUN_TEST(test_config_blob_rejects_small_buffer);
    RUN_TEST(test_config_read_is_chunked);
    RUN_TEST(test_firmware_version);
    RUN_TEST(test_firmware_version_text_is_bounded_and_never_empty);
    RUN_TEST(test_read_ident);
    RUN_TEST(test_read_ident_reports_conformance_when_told);
    RUN_TEST(test_config_writes_are_refused_read_only);
    RUN_TEST(test_unimplemented_opcodes_are_nacked);
    RUN_TEST(test_upload_uncompressed);
    RUN_TEST(test_upload_end_without_refresh_byte);
    RUN_TEST(test_upload_compressed);
    RUN_TEST(test_upload_render_failure_reports_timeout);
    RUN_TEST(test_upload_short_is_refused_at_end);
    RUN_TEST(test_upload_extra_bytes_are_dropped);
    RUN_TEST(test_upload_start_with_short_payload_is_refused);
    RUN_TEST(test_upload_compressed_with_wrong_size_is_refused);
    RUN_TEST(test_upload_compressed_truncated_is_refused_at_end);
    RUN_TEST(test_data_and_end_without_start_are_refused);
    RUN_TEST(test_empty_data_chunk_aborts_upload);
    RUN_TEST(test_new_start_aborts_current_upload);
    return UNITY_END();
}
