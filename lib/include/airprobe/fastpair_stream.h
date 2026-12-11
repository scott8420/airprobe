// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Scott Combs
#pragma once

// Google Fast Pair Message Stream -- just enough of it to read battery.
//
// WHY THIS IS HERE. Earbuds that are not AirPods (Scott's JBL VIBE BUDS, and
// most Android-era earbuds) do not speak AAP. Many of them DO implement Google
// Fast Pair, and Fast Pair's Message Stream is an RFCOMM channel on which the
// buds push per-bud battery the moment the channel opens and again whenever
// a level changes. That is a public spec, not a vendor protocol:
//
//   https://developers.google.com/nearby/fast-pair/specifications/extensions/deviceinformation
//
// Measured on Scott's JBL VIBE BUDS, Dec 2026, RFCOMM channel 17:
//
//   03 01 00 03  ee 59 ae               model ID
//   03 02 00 06  55 e3 d7 74 61 ed      BLE address (rotates)
//   03 03 00 03  64 5a 7f               battery: L 100, R 90, case unknown
//
// Levels on those buds move in 10% steps. That is the buds, not the parser.
//
// --- FRAMING -----------------------------------------------------------------
//
//   group (1) | code (1) | length (2, big-endian) | data (length)
//
// --- BATTERY BYTE ------------------------------------------------------------
//
//   bit 7      charging
//   bits 0-6   percent 0-100; 0x7F means UNKNOWN (a bud or case that is not
//              reporting -- the VIBE BUDS case has no battery and always
//              sends 0x7F). Anything else above 100 is equally unreadable.
//
// Same rule as aap_battery.h: unknown is nullopt, never 0%.
//
// --- READ ONLY, AND THAT IS LOAD-BEARING --------------------------------------
//
// Nothing here builds a message to SEND. On Scott's buds, writing JBL's own
// command bytes into this channel made the buds drop their Bluetooth link
// entirely. The buds push everything we need unasked, so the daemon only ever
// reads. Do not add a writer without testing it on hardware first.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace airprobe::fastpair {

// RFCOMM service UUID the buds advertise over SDP for the Message Stream.
inline constexpr const char* kMessageStreamUuid =
    "df21fe2c-2515-4fdb-8886-f12c4d67927c";

inline constexpr uint8_t kGroupDeviceInfo   = 0x03;
inline constexpr uint8_t kCodeModelId       = 0x01;
inline constexpr uint8_t kCodeBleAddress    = 0x02;
inline constexpr uint8_t kCodeBattery       = 0x03;
inline constexpr uint8_t kCodeRemainingTime = 0x04;

struct Message {
    uint8_t group = 0;
    uint8_t code  = 0;
    std::vector<uint8_t> data;
};

// Reassembles messages from an RFCOMM byte stream, which may split or merge
// them arbitrarily.
class StreamParser {
public:
    // Appends bytes and returns every message now complete.
    std::vector<Message> feed(std::span<const uint8_t> bytes);

    // Bytes held waiting for the rest of a message.
    std::size_t pending() const { return buf_.size(); }

private:
    std::vector<uint8_t> buf_;
};

struct BatteryComponent {
    uint8_t raw = 0;
    bool charging = false;
    std::optional<uint8_t> level;   // empty when unknown or out of range
};

// left, right, and case when the message carries three bytes.
struct BatteryReading {
    BatteryComponent left;
    BatteryComponent right;
    std::optional<BatteryComponent> case_;
};

BatteryComponent decode_battery_byte(uint8_t raw);

// Empty unless msg is a Device-information / Battery-updated message with at
// least two bytes.
std::optional<BatteryReading> parse_battery(const Message& msg);

// "EE59AE" for a model-ID message, empty otherwise.
std::optional<std::string> parse_model_id(const Message& msg);

} // namespace airprobe::fastpair
