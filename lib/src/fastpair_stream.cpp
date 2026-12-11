// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Scott Combs
#include <airprobe/fastpair_stream.h>

#include <cstdio>

namespace airprobe::fastpair {

namespace {

// A Message Stream message this large does not exist in the spec; seeing one
// means the stream is out of sync (or not Fast Pair at all). Dropping the
// buffer is better than waiting forever for 64 KiB that will never come.
constexpr std::size_t kMaxMessage = 1024;

} // namespace

std::vector<Message> StreamParser::feed(std::span<const uint8_t> bytes)
{
    buf_.insert(buf_.end(), bytes.begin(), bytes.end());

    std::vector<Message> out;
    std::size_t pos = 0;
    while (buf_.size() - pos >= 4) {
        const std::size_t len = (std::size_t(buf_[pos + 2]) << 8) | buf_[pos + 3];
        if (len > kMaxMessage) {
            buf_.clear();
            return out;
        }
        if (buf_.size() - pos < 4 + len) break;
        Message m;
        m.group = buf_[pos];
        m.code  = buf_[pos + 1];
        m.data.assign(buf_.begin() + pos + 4, buf_.begin() + pos + 4 + len);
        out.push_back(std::move(m));
        pos += 4 + len;
    }
    buf_.erase(buf_.begin(), buf_.begin() + pos);
    return out;
}

BatteryComponent decode_battery_byte(uint8_t raw)
{
    BatteryComponent c;
    c.raw = raw;
    c.charging = (raw & 0x80) != 0;
    const uint8_t pct = raw & 0x7F;
    if (pct <= 100) c.level = pct;   // 0x7F (127) is "unknown"
    return c;
}

std::optional<BatteryReading> parse_battery(const Message& msg)
{
    if (msg.group != kGroupDeviceInfo || msg.code != kCodeBattery) return std::nullopt;
    if (msg.data.size() < 2) return std::nullopt;
    BatteryReading r;
    r.left  = decode_battery_byte(msg.data[0]);
    r.right = decode_battery_byte(msg.data[1]);
    if (msg.data.size() >= 3) r.case_ = decode_battery_byte(msg.data[2]);
    return r;
}

std::optional<std::string> parse_model_id(const Message& msg)
{
    if (msg.group != kGroupDeviceInfo || msg.code != kCodeModelId) return std::nullopt;
    if (msg.data.empty()) return std::nullopt;
    std::string s;
    char hex[3];
    for (uint8_t b : msg.data) {
        std::snprintf(hex, sizeof hex, "%02X", b);
        s += hex;
    }
    return s;
}

} // namespace airprobe::fastpair
