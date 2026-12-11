// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Scott Combs
#pragma once

// Fast Pair Message Stream -- framing and battery parsing. No sockets here;
// see fp_socket.h for the RFCOMM half.
//
// WHY THIS EXISTS. AAP is Apple-only. Most other true-wireless buds (JBL,
// Sony, Pixel Buds, Soundcore, ...) implement Google Fast Pair, and Fast Pair
// defines an RFCOMM "Message Stream" over which the buds PUSH device info --
// including left / right / case battery. Same shape as AAP battery: open a
// channel, be told. Nothing to poll.
//
// Sources, all Google "Fast Pair" specification pages:
//   [MS] extensions/messagestream   -- frame layout, RFCOMM UUID, endianness
//   [DI] extensions/deviceinformation -- group 0x03 and its codes, the
//        battery-updated example 0x0303000357417F
//   [BN] extensions/batterynotification -- per-byte battery encoding,
//        0bSVVVVVVV, L/R/case order
//
// CONFIRMED on hardware, s7 (JBL VIBE BUDS, B4:84:D5:C1:96:5A, RFCOMM 17):
// on connect the buds sent, unprompted and with nothing written by us,
//     03 01 00 03 ee 59 ae               model id EE59AE
//     03 02 00 06 51 1e c0 36 6c 6b      BLE address (rotates)
//     03 03 00 03 64 64 7f               L 100  R 100  case unknown
// and re-sent battery 1-6 s after every bud in / bud out event.
// NOT YET CONFIRMED: the charging bit, and which byte is left. Both buds
// were at 100% so the asymmetry test could not discriminate.
//
// THE FIELD THAT LIES, Fast Pair edition. A value whose low seven bits are
// 0x7F is "unknown" [BN] -- the case reads that way whenever no bud is in it.
// Rendered naively 0x7F is 127%, and 0xFF (unknown + charging) is a plausible
// looking "charging, 127%". So `level` is optional exactly as in
// aap_battery.h, empty for unknown or for anything above 100.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace airprobe::fp {

// [MS] "Use fixed UUID as the endpoint df21fe2c-2515-4fdb-8886-f12c4d67927c".
// Looked up through SDP to find the RFCOMM channel -- the channel number is
// per-device (17 on the Vibe Buds) and must never be hardcoded, because a
// wrong channel on these buds can be the firmware updater (OTA1, channel 13).
inline constexpr const char* kMessageStreamUuid = "df21fe2c-2515-4fdb-8886-f12c4d67927c";
inline constexpr uint8_t kMessageStreamUuidBytes[16] = {
    0xdf, 0x21, 0xfe, 0x2c, 0x25, 0x15, 0x4f, 0xdb,
    0x88, 0x86, 0xf1, 0x2c, 0x4d, 0x67, 0x92, 0x7c,
};

// [MS] octet 0 group, octet 1 code, octets 2-3 length (big endian), data.
inline constexpr std::size_t kHeaderSize = 4;

// [DI] "Device information event 0x03".
inline constexpr uint8_t kGroupDeviceInfo = 0x03;

// [DI] Device Information codes.
enum class DeviceInfoCode : uint8_t {
    ModelId                  = 0x01,
    BleAddressUpdated        = 0x02,
    BatteryUpdated           = 0x03,
    RemainingBatteryTime     = 0x04,
    ActiveComponentsRequest  = 0x05,
    ActiveComponentsResponse = 0x06,
    Capabilities             = 0x07,   // deprecated in [DI]
    PlatformType             = 0x08,
    FirmwareVersion          = 0x09,
};

// [BN] 0bSVVVVVVV: S = charging, V = 0-100, 0bS1111111 = unknown.
inline constexpr uint8_t kChargingBit  = 0x80;
inline constexpr uint8_t kValueMask    = 0x7F;
inline constexpr uint8_t kValueUnknown = 0x7F;

struct Frame {
    uint8_t group = 0;
    uint8_t code  = 0;
    std::vector<uint8_t> data;

    // "03 03 00 03 64 64 7f" -- the whole frame as it arrived.
    std::string hex() const;
    // "device-info/battery" -- a label is a claim about what it IS only.
    std::string label() const;
};

// RFCOMM is a STREAM, not SOCK_SEQPACKET like the AAP channel. One recv() can
// hold half a frame or three frames; the s7 dump happened to line up one per
// read, and code that relies on that will be wrong on the day it doesn't.
// The framer owns the reassembly.
class Framer {
public:
    // Append bytes as they arrive from the socket.
    void feed(std::span<const uint8_t> bytes);

    // Next complete frame, or empty when the buffer holds less than one.
    std::optional<Frame> next();

    // Bytes held waiting for the rest of a frame. Nonzero at close is worth
    // a log line: the peer stopped mid-frame.
    std::size_t pending() const { return buf_.size(); }

private:
    std::vector<uint8_t> buf_;
};

enum class Slot : uint8_t { Left = 0, Right = 1, Case = 2 };   // [BN] order
const char* slot_name(Slot s);

struct BatteryValue {
    Slot    slot{};
    uint8_t raw = 0;                  // always the byte that arrived
    bool    charging = false;         // the S bit -- meaningful only with a level
    std::optional<uint8_t> level;     // EMPTY = unknown / out of range
    std::string to_string() const;    // "L 87%", "R 65% charging", "case —"
};

struct BatteryReport {
    std::vector<BatteryValue> values; // L, R, case -- always three
    std::optional<BatteryValue> find(Slot s) const;
    std::string to_string() const;    // "L 100% · R 100% · case —"
};

// Parses a device-info/battery-updated frame. Empty unless group 0x03,
// code 0x03 and EXACTLY three data bytes. [DI] gives only the three-value
// shape; a single-value headset might send one byte, and if one ever does we
// want to see it refused in the log rather than guessed at.
std::optional<BatteryReport> parse_battery(const Frame& f);

} // namespace airprobe::fp
