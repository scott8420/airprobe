// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Scott Combs
#pragma once

// FpSocket -- the RFCOMM half of the Fast Pair Message Stream.
//
// Two steps, each its own Stage so a failure says WHICH:
//
//   1. SDP lookup. Ask the device which RFCOMM channel carries service
//      df21fe2c-... (fp_stream.h, kMessageStreamUuid). The channel is
//      per-device; on the JBL VIBE BUDS it is 17, but the same buds expose
//      OTA1 -- the firmware updater -- on channel 13. Writing a stray byte to
//      an updater is not a risk worth an argument, so there is deliberately
//      NO way to pass a channel number in. If SDP does not name the UUID,
//      the device does not speak the Message Stream and we stop.
//
//   2. RFCOMM connect to that channel on the classic BR/EDR address.
//
// We send NOTHING. Everything confirmed so far (model id, BLE address,
// battery) arrived unprompted on connect. A seeker can send messages, but
// until a capture says the buds want one, the honest protocol is: listen.
//
// Same environment rule as AAP: the buds must be connected to THIS host. The
// onn Google TV grabbed the Vibe Buds back during s7 and nothing would
// connect until it was unplugged. That is a state, not a bug.

#include <cstdint>
#include <string>
#include <vector>

namespace airprobe::fp {

enum class Stage {
    ParseAddress,
    SdpConnect,       // reaching the device's SDP server at all
    SdpSearch,        // the search itself
    SdpNoService,     // searched fine, Message Stream UUID not offered
    CreateSocket,
    Connect,
    Connected,
};

const char* stage_name(Stage s);

struct ConnectResult {
    bool ok = false;
    Stage reached = Stage::ParseAddress;
    int err = 0;
    uint8_t channel = 0;          // filled once SDP found it
    std::string diagnosis;
    explicit operator bool() const { return ok; }
};

class FpSocket {
public:
    FpSocket() = default;
    ~FpSocket();

    FpSocket(const FpSocket&) = delete;
    FpSocket& operator=(const FpSocket&) = delete;

    ConnectResult connect_to(const std::string& mac);

    void close();
    bool is_open() const { return fd_ >= 0; }
    int fd() const { return fd_; }

    // Waits up to timeout_ms for bytes. Stream semantics: whatever arrived,
    // possibly a partial frame -- feed it to fp::Framer.
    //   >0 bytes read   0 timed out (normal)   -1 error or peer closed
    int read_some(std::vector<uint8_t>& out, int timeout_ms);

private:
    int fd_ = -1;
};

} // namespace airprobe::fp
