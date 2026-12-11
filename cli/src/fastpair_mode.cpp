// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Scott Combs
//
// airprobe --fastpair -- listen on a Fast Pair Message Stream and print what
// arrives. s7 M1: the first non-Apple device path.
//
// Presentation only, as with the AAP half of this program: the library finds
// the channel, frames the bytes and parses battery; this file prints. Every
// frame is shown raw AND labelled, so a capture is still evidence when the
// decoder is wrong.

#include "fastpair_mode.h"

#include "airprobe/fp_socket.h"
#include "airprobe/fp_stream.h"

#include <spdlog/spdlog.h>

#include <chrono>
#include <cstdio>
#include <ctime>
#include <vector>

namespace {

std::string clock_now()
{
    std::time_t t = std::time(nullptr);
    char b[16];
    std::strftime(b, sizeof(b), "%H:%M:%S", std::localtime(&t));
    return b;
}

} // namespace

int run_fastpair(const std::string& mac, int duration, const std::atomic<bool>& stop)
{
    using namespace airprobe::fp;

    std::printf("fastpair: %s  (listening %s, sending nothing)\n", mac.c_str(),
                duration > 0 ? (std::to_string(duration) + " s").c_str() : "until Ctrl-C");

    FpSocket sock;
    auto cr = sock.connect_to(mac);
    if (!cr) {
        std::fprintf(stderr, "fastpair: failed at %s: %s\n",
                     stage_name(cr.reached), cr.diagnosis.c_str());
        return 1;
    }
    std::printf("connected: RFCOMM channel %u\n\n", cr.channel);

    Framer framer;
    std::vector<uint8_t> chunk;
    int frames = 0, batteries = 0, refused = 0;
    auto start = std::chrono::steady_clock::now();

    while (!stop) {
        if (duration > 0) {
            auto el = std::chrono::steady_clock::now() - start;
            if (el >= std::chrono::seconds(duration)) break;
        }
        int n = sock.read_some(chunk, 500);
        if (n == 0) continue;
        if (n < 0) { std::printf("%s  stream closed by device\n", clock_now().c_str()); break; }

        spdlog::debug("fp: recv {} bytes", n);
        framer.feed(chunk);
        while (auto f = framer.next()) {
            ++frames;
            std::printf("%s  %-28s %s\n", clock_now().c_str(), f->label().c_str(), f->hex().c_str());
            if (f->group == kGroupDeviceInfo &&
                f->code == static_cast<uint8_t>(DeviceInfoCode::BatteryUpdated)) {
                if (auto b = parse_battery(*f)) {
                    ++batteries;
                    std::printf("          battery: %s\n", b->to_string().c_str());
                } else {
                    ++refused;
                    std::printf("          battery: REFUSED (expected 3 data bytes, got %zu)\n",
                                f->data.size());
                }
            }
            std::fflush(stdout);
        }
    }

    if (framer.pending())
        std::printf("note: %zu bytes of an unfinished frame at close\n", framer.pending());
    std::printf("\nsummary: %d frames, %d battery, %d refused\n", frames, batteries, refused);
    return 0;
}
