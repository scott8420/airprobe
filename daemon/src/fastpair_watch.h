// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Scott Combs
#pragma once

// FastPairWatch -- per-bud battery for earbuds that are NOT the AirPods.
//
// The tile already switches to "other earbuds" when some non-AirPods headset
// is connected, using BlueZ's Battery1. On Scott's JBL VIBE BUDS that number
// is one byte that flips between the two buds' values (100 one moment, 90 the
// next), because BlueZ only hears whichever bud is relaying HFP. Those buds
// also implement Google Fast Pair, whose Message Stream pushes BOTH buds'
// levels plus a charging flag. See airprobe/fastpair_stream.h.
//
// --- WHAT IT DOES -----------------------------------------------------------
//
// Watches BlueZ on the system bus. For every device that is Connected AND
// lists the Fast Pair Message Stream UUID AND is not the AirPods, it:
//
//   1. looks the RFCOMM channel up over SDP (17 on the VIBE BUDS, but that is
//      the device's choice, so it is asked rather than assumed),
//   2. opens the channel, in a worker thread because both steps block,
//   3. READS ONLY, for as long as the device stays connected.
//
// It never writes a byte. On Scott's buds a stray write made them drop the
// whole Bluetooth link; the buds push everything unasked, so there is nothing
// to write anyway.
//
// --- WHEN IT GIVES UP -------------------------------------------------------
//
// Same rule as the AirPods pump: no retry loop while the device is away. A
// failed connect or a dropped channel while BlueZ still says Connected is
// retried a few times with backoff and then left alone until the next
// Connected transition.
//
// --- WHEN THE DEVICE DISCONNECTS --------------------------------------------
//
// Its entry is dropped, reading and all. Unlike the AirPods (which leave for
// the phone and come back) the tile only shows an other-earbuds device while
// BlueZ says it is connected, so a cached reading would have nowhere to go.

#include <airprobe/fastpair_stream.h>

#include <gio/gio.h>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>

namespace airprobe::daemon {

struct FastPairComponent {
    std::optional<uint8_t> level;   // empty = unknown; never 0 for unknown
    uint8_t raw = 0;
    bool charging = false;
    bool operator==(const FastPairComponent&) const = default;
};

struct FastPairDevice {
    std::string name;
    bool channel_open = false;
    std::string status;               // in words, for the menu and the log
    std::string model_id;             // hex, as the buds sent it
    bool have_battery = false;
    std::map<std::string, FastPairComponent> components;   // left/right/case
    bool operator==(const FastPairDevice&) const = default;
};

// Keyed by the classic address, uppercase.
using FastPairDevices = std::map<std::string, FastPairDevice>;

class FastPairWatch {
public:
    using Publisher = std::function<void(const FastPairDevices&)>;

    // `exclude_mac` is the AirPods address, which the AAP pump owns.
    FastPairWatch(std::string exclude_mac, Publisher publish);
    ~FastPairWatch();

    FastPairWatch(const FastPairWatch&) = delete;
    FastPairWatch& operator=(const FastPairWatch&) = delete;

    // Returns false when the system bus or BlueZ is unreachable; the daemon
    // carries on without other-earbuds battery in that case.
    bool start();

private:
    struct Entry {
        std::string path;
        FastPairDevice view;
        fastpair::StreamParser parser;
        int fd = -1;
        guint io_id = 0;
        guint retry_id = 0;
        bool connecting = false;
        int attempts = 0;
        uint64_t gen = 0;     // bumped on teardown; stale callbacks compare it
    };

    struct ConnectCtx;
    struct RetryCtx;

    // Connected swapped, so `self` arrives first; the remaining arguments differ
    // per signal and are not needed.
    static void on_manager_changed(gpointer self);
    static void on_props_changed(GDBusObjectManagerClient*, GDBusObjectProxy*,
                                 GDBusProxy*, GVariant*, const gchar* const*,
                                 gpointer self);
    static void on_connect_done(GObject*, GAsyncResult*, gpointer ctx);
    static gboolean on_io(gint fd, GIOCondition, gpointer ctx);
    static gboolean on_retry(gpointer ctx);

    void reconcile();
    void connect(const std::string& mac, Entry& e);
    void close_channel(Entry& e);
    void schedule_retry(const std::string& mac, Entry& e, const std::string& why);
    void handle_bytes(const std::string& mac, Entry& e, const uint8_t* p, std::size_t n);
    void publish_now();

    std::string exclude_;
    Publisher publish_;
    GDBusObjectManager* mgr_ = nullptr;
    gulong sig_added_ = 0, sig_removed_ = 0, sig_props_ = 0, sig_owner_ = 0;
    std::map<std::string, Entry> entries_;
    uint64_t next_gen_ = 1;

    // Callbacks from worker threads and timers hold a weak_ptr to this. The
    // destructor drops the shared_ptr, so a callback arriving after shutdown
    // sees an expired pointer and only cleans up after itself.
    std::shared_ptr<FastPairWatch*> alive_;
};

} // namespace airprobe::daemon
