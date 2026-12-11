// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Scott Combs
#include "airprobe/fp_stream.h"

#include <cstdio>

namespace airprobe::fp {

std::string Frame::hex() const
{
    std::string out;
    char b[4];
    auto put = [&](uint8_t v) {
        std::snprintf(b, sizeof(b), "%02x", v);
        if (!out.empty()) out += ' ';
        out += b;
    };
    put(group);
    put(code);
    put(static_cast<uint8_t>(data.size() >> 8));
    put(static_cast<uint8_t>(data.size() & 0xFF));
    for (uint8_t v : data) put(v);
    return out;
}

std::string Frame::label() const
{
    if (group != kGroupDeviceInfo) {
        char b[32];
        std::snprintf(b, sizeof(b), "group-%02x/code-%02x", group, code);
        return b;
    }
    switch (static_cast<DeviceInfoCode>(code)) {
    case DeviceInfoCode::ModelId:                  return "device-info/model-id";
    case DeviceInfoCode::BleAddressUpdated:        return "device-info/ble-address";
    case DeviceInfoCode::BatteryUpdated:           return "device-info/battery";
    case DeviceInfoCode::RemainingBatteryTime:     return "device-info/remaining-time";
    case DeviceInfoCode::ActiveComponentsRequest:  return "device-info/active-components-req";
    case DeviceInfoCode::ActiveComponentsResponse: return "device-info/active-components";
    case DeviceInfoCode::Capabilities:             return "device-info/capabilities";
    case DeviceInfoCode::PlatformType:             return "device-info/platform-type";
    case DeviceInfoCode::FirmwareVersion:          return "device-info/firmware-version";
    }
    char b[32];
    std::snprintf(b, sizeof(b), "device-info/code-%02x", code);
    return b;
}

void Framer::feed(std::span<const uint8_t> bytes)
{
    buf_.insert(buf_.end(), bytes.begin(), bytes.end());
}

std::optional<Frame> Framer::next()
{
    if (buf_.size() < kHeaderSize) return std::nullopt;
    // [MS] length is big endian.
    std::size_t len = (std::size_t(buf_[2]) << 8) | buf_[3];
    if (buf_.size() < kHeaderSize + len) return std::nullopt;

    Frame f;
    f.group = buf_[0];
    f.code  = buf_[1];
    f.data.assign(buf_.begin() + kHeaderSize, buf_.begin() + kHeaderSize + len);
    buf_.erase(buf_.begin(), buf_.begin() + kHeaderSize + len);
    return f;
}

const char* slot_name(Slot s)
{
    switch (s) {
    case Slot::Left:  return "L";
    case Slot::Right: return "R";
    case Slot::Case:  return "case";
    }
    return "?";
}

std::string BatteryValue::to_string() const
{
    std::string out = slot_name(slot);
    if (!level) return out + " \xE2\x80\x94";          // em dash: no reading
    out += ' ' + std::to_string(*level) + '%';
    if (charging) out += " charging";
    return out;
}

std::optional<BatteryValue> BatteryReport::find(Slot s) const
{
    for (const auto& v : values)
        if (v.slot == s) return v;
    return std::nullopt;
}

std::string BatteryReport::to_string() const
{
    std::string out;
    for (const auto& v : values) {
        if (!out.empty()) out += " \xC2\xB7 ";          // middle dot
        out += v.to_string();
    }
    return out;
}

std::optional<BatteryReport> parse_battery(const Frame& f)
{
    if (f.group != kGroupDeviceInfo) return std::nullopt;
    if (f.code != static_cast<uint8_t>(DeviceInfoCode::BatteryUpdated)) return std::nullopt;
    if (f.data.size() != 3) return std::nullopt;

    BatteryReport r;
    for (std::size_t i = 0; i < 3; ++i) {
        BatteryValue v;
        v.slot     = static_cast<Slot>(i);
        v.raw      = f.data[i];
        v.charging = (v.raw & kChargingBit) != 0;
        uint8_t value = v.raw & kValueMask;
        if (value != kValueUnknown && value <= 100) v.level = value;
        r.values.push_back(v);
    }
    return r;
}

} // namespace airprobe::fp
