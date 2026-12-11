// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Scott Combs
#include "fastpair_watch.h"

#include <bluetooth/bluetooth.h>
#include <bluetooth/rfcomm.h>
#include <bluetooth/sdp.h>
#include <bluetooth/sdp_lib.h>

#include <glib-unix.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

namespace airprobe::daemon {

namespace {

constexpr const char* kBluezName   = "org.bluez";
constexpr const char* kDeviceIface = "org.bluez.Device1";

// Retries while BlueZ says the device is here. 2 s, 4 s, 8 s, then stop until
// the next Connected transition.
constexpr int kMaxAttempts = 3;

std::string upper(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return std::toupper(c); });
    return s;
}

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    return s;
}

// "df21fe2c-2515-..." -> 16 bytes, network order, as sdp_uuid128_create wants.
bool parse_uuid128(const char* text, uint128_t& out)
{
    uint8_t bytes[16];
    int n = 0;
    for (const char* p = text; *p && n < 16; ) {
        if (*p == '-') { ++p; continue; }
        unsigned v;
        if (std::sscanf(p, "%2x", &v) != 1) return false;
        bytes[n++] = static_cast<uint8_t>(v);
        p += 2;
    }
    if (n != 16) return false;
    std::memcpy(&out, bytes, 16);
    return true;
}

// --- worker-thread half: SDP lookup and RFCOMM connect ----------------------
//
// Both block -- SDP for a round trip, connect for up to the baseband page
// timeout -- so they run off the main loop. Nothing here touches GLib state
// or the watch; the result travels back in this struct.
struct ConnectJob {
    std::string mac;
    int fd = -1;
    int channel = -1;
    std::string error;
};

int sdp_find_channel(const bdaddr_t& addr, std::string& err)
{
    bdaddr_t any{};
    sdp_session_t* sess = sdp_connect(&any, &addr, SDP_RETRY_IF_BUSY);
    if (!sess) {
        err = std::string("SDP connect failed: ") + std::strerror(errno);
        return -1;
    }

    uint128_t u128;
    parse_uuid128(fastpair::kMessageStreamUuid, u128);
    uuid_t uuid;
    sdp_uuid128_create(&uuid, &u128);

    sdp_list_t* search = sdp_list_append(nullptr, &uuid);
    uint32_t range = 0x0000ffff;
    sdp_list_t* attrs = sdp_list_append(nullptr, &range);
    sdp_list_t* rsp = nullptr;

    int channel = -1;
    if (sdp_service_search_attr_req(sess, search, SDP_ATTR_REQ_RANGE, attrs, &rsp) < 0) {
        err = std::string("SDP search failed: ") + std::strerror(errno);
    } else {
        for (sdp_list_t* r = rsp; r; r = r->next) {
            auto* rec = static_cast<sdp_record_t*>(r->data);
            sdp_list_t* protos = nullptr;
            if (sdp_get_access_protos(rec, &protos) == 0) {
                const int port = sdp_get_proto_port(protos, RFCOMM_UUID);
                if (port > 0 && channel < 0) channel = port;
                for (sdp_list_t* p = protos; p; p = p->next)
                    sdp_list_free(static_cast<sdp_list_t*>(p->data), nullptr);
                sdp_list_free(protos, nullptr);
            }
            sdp_record_free(rec);
        }
        if (channel < 0) err = "device has no Fast Pair Message Stream record in SDP";
    }

    sdp_list_free(rsp, nullptr);
    sdp_list_free(search, nullptr);
    sdp_list_free(attrs, nullptr);
    sdp_close(sess);
    return channel;
}

void connect_worker(GTask* task, gpointer, gpointer data, GCancellable*)
{
    auto* job = static_cast<ConnectJob*>(data);

    bdaddr_t addr;
    if (str2ba(job->mac.c_str(), &addr) < 0) {
        job->error = "bad address";
        g_task_return_boolean(task, FALSE);
        return;
    }

    job->channel = sdp_find_channel(addr, job->error);
    if (job->channel < 0) {
        g_task_return_boolean(task, FALSE);
        return;
    }

    int fd = socket(AF_BLUETOOTH, SOCK_STREAM | SOCK_CLOEXEC, BTPROTO_RFCOMM);
    if (fd < 0) {
        job->error = std::string("RFCOMM socket failed: ") + std::strerror(errno);
        g_task_return_boolean(task, FALSE);
        return;
    }

    sockaddr_rc sa{};
    sa.rc_family = AF_BLUETOOTH;
    sa.rc_bdaddr = addr;
    sa.rc_channel = static_cast<uint8_t>(job->channel);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&sa), sizeof sa) < 0) {
        job->error = "RFCOMM connect to channel " + std::to_string(job->channel) +
                     " failed: " + std::strerror(errno);
        ::close(fd);
        g_task_return_boolean(task, FALSE);
        return;
    }

    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    job->fd = fd;
    g_task_return_boolean(task, TRUE);
}

void free_job(gpointer p) { delete static_cast<ConnectJob*>(p); }

} // namespace

// What a callback needs to find its way back, or to notice it should not.
struct FastPairWatch::ConnectCtx {
    std::weak_ptr<FastPairWatch*> alive;
    std::string mac;
    uint64_t gen;
};
struct FastPairWatch::RetryCtx {
    std::weak_ptr<FastPairWatch*> alive;
    std::string mac;
    uint64_t gen;
};

FastPairWatch::FastPairWatch(std::string exclude_mac, Publisher publish)
    : exclude_(upper(std::move(exclude_mac))),
      publish_(std::move(publish)),
      alive_(std::make_shared<FastPairWatch*>(this))
{}

FastPairWatch::~FastPairWatch()
{
    alive_.reset();
    for (auto& [mac, e] : entries_) {
        if (e.retry_id) g_source_remove(e.retry_id);
        close_channel(e);
    }
    if (mgr_) {
        for (gulong id : {sig_added_, sig_removed_, sig_props_, sig_owner_})
            if (id) g_signal_handler_disconnect(mgr_, id);
        g_object_unref(mgr_);
    }
}

bool FastPairWatch::start()
{
    GError* err = nullptr;
    mgr_ = g_dbus_object_manager_client_new_for_bus_sync(
        G_BUS_TYPE_SYSTEM, G_DBUS_OBJECT_MANAGER_CLIENT_FLAGS_DO_NOT_AUTO_START,
        kBluezName, "/", nullptr, nullptr, nullptr, nullptr, &err);
    if (!mgr_) {
        spdlog::warn("fastpair: cannot watch BlueZ ({}); no per-bud battery "
                     "for other earbuds", err ? err->message : "(no message)");
        if (err) g_error_free(err);
        return false;
    }

    auto changed = G_CALLBACK(&FastPairWatch::on_manager_changed);
    sig_added_   = g_signal_connect_swapped(mgr_, "object-added",   changed, this);
    sig_removed_ = g_signal_connect_swapped(mgr_, "object-removed", changed, this);
    // notify::name-owner: bluetoothd restarted; the manager refills itself.
    sig_owner_   = g_signal_connect_swapped(mgr_, "notify::name-owner", changed, this);
    sig_props_   = g_signal_connect(mgr_, "interface-proxy-properties-changed",
                                    G_CALLBACK(&FastPairWatch::on_props_changed), this);

    spdlog::info("fastpair: watching BlueZ for other earbuds with a Fast Pair "
                 "message stream");
    reconcile();
    return true;
}

// g_signal_connect_swapped puts `this` first.
void FastPairWatch::on_manager_changed(gpointer self)
{
    static_cast<FastPairWatch*>(self)->reconcile();
}

void FastPairWatch::on_props_changed(GDBusObjectManagerClient*, GDBusObjectProxy*,
                                     GDBusProxy* iface, GVariant*,
                                     const gchar* const*, gpointer self)
{
    if (g_strcmp0(g_dbus_proxy_get_interface_name(iface), kDeviceIface) == 0)
        static_cast<FastPairWatch*>(self)->reconcile();
}

// The one place that decides which devices we should be holding a channel to.
// Cheap: it reads cached proxy properties, no bus round trips.
void FastPairWatch::reconcile()
{
    struct Want { std::string path, name; };
    std::map<std::string, Want> want;

    GList* objects = g_dbus_object_manager_get_objects(mgr_);
    for (GList* l = objects; l; l = l->next) {
        auto* obj = G_DBUS_OBJECT(l->data);
        GDBusInterface* iface = g_dbus_object_get_interface(obj, kDeviceIface);
        if (!iface) continue;
        auto* proxy = G_DBUS_PROXY(iface);

        auto prop = [&](const char* name) {
            return g_dbus_proxy_get_cached_property(proxy, name);
        };

        bool connected = false;
        std::string mac, name;
        bool has_fp = false;

        if (GVariant* v = prop("Connected")) { connected = g_variant_get_boolean(v); g_variant_unref(v); }
        if (GVariant* v = prop("Address"))   { mac = upper(g_variant_get_string(v, nullptr)); g_variant_unref(v); }
        GVariant* v = prop("Alias");
        if (!v) v = prop("Name");
        if (v) { name = g_variant_get_string(v, nullptr); g_variant_unref(v); }
        if (GVariant* u = prop("UUIDs")) {
            GVariantIter it;
            const gchar* s;
            g_variant_iter_init(&it, u);
            while (g_variant_iter_next(&it, "&s", &s))
                if (lower(s) == fastpair::kMessageStreamUuid) has_fp = true;
            g_variant_unref(u);
        }

        // Apple devices are the AAP pump's, whether or not a MAC was given
        // (in auto mode exclude_ is empty). Vendor 004C, as in BluezWatch.
        bool apple = false;
        if (GVariant* m = prop("Modalias")) {
            apple = upper(g_variant_get_string(m, nullptr)).rfind("BLUETOOTH:V004C", 0) == 0;
            g_variant_unref(m);
        }

        if (connected && has_fp && !apple && !mac.empty() && mac != exclude_)
            want[mac] = {g_dbus_object_get_object_path(obj), name};

        g_object_unref(iface);
    }
    g_list_free_full(objects, g_object_unref);

    bool changed = false;

    // Gone or disconnected: drop.
    for (auto it = entries_.begin(); it != entries_.end(); ) {
        if (!want.contains(it->first)) {
            spdlog::info("fastpair: {} ({}) left; dropping its reading",
                         it->second.view.name, it->first);
            if (it->second.retry_id) g_source_remove(it->second.retry_id);
            close_channel(it->second);
            it = entries_.erase(it);
            changed = true;
        } else {
            ++it;
        }
    }

    // New: attach. A fresh entry starts with attempts = 0, which is the
    // "reset on every Connected transition" rule.
    for (auto& [mac, w] : want) {
        auto [it, inserted] = entries_.try_emplace(mac);
        Entry& e = it->second;
        if (inserted) {
            e.path = w.path;
            e.gen = next_gen_++;
            e.view.status = "connecting";
            changed = true;
        }
        if (e.view.name != w.name) { e.view.name = w.name; changed = true; }
        if (inserted) connect(mac, e);
    }

    if (changed) publish_now();
}

void FastPairWatch::connect(const std::string& mac, Entry& e)
{
    if (e.connecting || e.fd >= 0) return;
    e.connecting = true;
    ++e.attempts;
    spdlog::info("fastpair: opening message stream to {} ({}), attempt {}",
                 e.view.name, mac, e.attempts);

    auto* job = new ConnectJob;
    job->mac = mac;
    auto* ctx = new ConnectCtx{alive_, mac, e.gen};
    GTask* task = g_task_new(nullptr, nullptr, &FastPairWatch::on_connect_done, ctx);
    g_task_set_task_data(task, job, free_job);
    g_task_run_in_thread(task, connect_worker);
    g_object_unref(task);
}

void FastPairWatch::on_connect_done(GObject*, GAsyncResult* res, gpointer p)
{
    std::unique_ptr<ConnectCtx> ctx(static_cast<ConnectCtx*>(p));
    auto* job = static_cast<ConnectJob*>(g_task_get_task_data(G_TASK(res)));

    auto alive = ctx->alive.lock();
    FastPairWatch* self = alive ? *alive : nullptr;
    auto it = self ? self->entries_.find(ctx->mac) : decltype(self->entries_.end()){};
    const bool current = self && it != self->entries_.end() && it->second.gen == ctx->gen;

    if (!current) {
        // Shut down, or the device left while we were connecting.
        if (job->fd >= 0) ::close(job->fd);
        return;
    }

    Entry& e = it->second;
    e.connecting = false;

    if (job->fd < 0) {
        spdlog::warn("fastpair: {} ({}): {}", e.view.name, ctx->mac, job->error);
        self->schedule_retry(ctx->mac, e, job->error);
        return;
    }

    e.fd = job->fd;
    job->fd = -1;
    e.attempts = 0;
    e.parser = {};
    e.view.channel_open = true;
    e.view.status = "listening on RFCOMM channel " + std::to_string(job->channel);
    spdlog::info("fastpair: {} ({}): {}", e.view.name, ctx->mac, e.view.status);

    auto* io = new ConnectCtx{ctx->alive, ctx->mac, ctx->gen};
    e.io_id = g_unix_fd_add_full(G_PRIORITY_DEFAULT, e.fd,
        static_cast<GIOCondition>(G_IO_IN | G_IO_HUP | G_IO_ERR),
        &FastPairWatch::on_io, io,
        [](gpointer q) { delete static_cast<ConnectCtx*>(q); });

    self->publish_now();
}

gboolean FastPairWatch::on_io(gint fd, GIOCondition cond, gpointer p)
{
    auto* ctx = static_cast<ConnectCtx*>(p);
    auto alive = ctx->alive.lock();
    if (!alive) return G_SOURCE_REMOVE;
    FastPairWatch* self = *alive;
    auto it = self->entries_.find(ctx->mac);
    if (it == self->entries_.end() || it->second.gen != ctx->gen)
        return G_SOURCE_REMOVE;
    Entry& e = it->second;

    std::string why;
    if (cond & G_IO_IN) {
        uint8_t buf[512];
        for (;;) {
            const ssize_t n = ::read(fd, buf, sizeof buf);
            if (n > 0) { self->handle_bytes(ctx->mac, e, buf, std::size_t(n)); continue; }
            if (n == 0) { why = "the buds closed the message stream"; break; }
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            why = std::string("read failed: ") + std::strerror(errno);
            break;
        }
    }
    if (why.empty() && (cond & (G_IO_HUP | G_IO_ERR)))
        why = "message stream hung up";

    if (why.empty()) return G_SOURCE_CONTINUE;

    spdlog::info("fastpair: {} ({}): {}", e.view.name, ctx->mac, why);
    e.io_id = 0;              // returning REMOVE below drops the source
    ::close(e.fd);
    e.fd = -1;
    e.view.channel_open = false;
    self->schedule_retry(ctx->mac, e, why);
    return G_SOURCE_REMOVE;
}

void FastPairWatch::handle_bytes(const std::string& mac, Entry& e,
                                 const uint8_t* p, std::size_t n)
{
    bool changed = false;
    for (const auto& m : e.parser.feed({p, n})) {
        if (auto r = fastpair::parse_battery(m)) {
            auto conv = [](const fastpair::BatteryComponent& c) {
                return FastPairComponent{c.level, c.raw, c.charging};
            };
            std::map<std::string, FastPairComponent> comps{
                {"left", conv(r->left)}, {"right", conv(r->right)}};
            if (r->case_) comps["case"] = conv(*r->case_);

            auto show = [](const FastPairComponent& c) {
                std::string s = c.level ? std::to_string(*c.level) + "%" : "unknown";
                return c.charging ? s + " (charging)" : s;
            };
            spdlog::info("fastpair: {} ({}): battery L {} R {}{}", e.view.name, mac,
                         show(comps["left"]), show(comps["right"]),
                         comps.contains("case") ? " case " + show(comps["case"]) : "");

            if (!e.view.have_battery || e.view.components != comps) {
                e.view.components = std::move(comps);
                e.view.have_battery = true;
                changed = true;
            }
        } else if (auto id = fastpair::parse_model_id(m)) {
            if (e.view.model_id != *id) { e.view.model_id = *id; changed = true; }
        } else {
            spdlog::debug("fastpair: {}: message {:02x} {:02x}, {} bytes, ignored",
                          mac, m.group, m.code, m.data.size());
        }
    }
    if (changed) publish_now();
}

void FastPairWatch::close_channel(Entry& e)
{
    if (e.io_id) { g_source_remove(e.io_id); e.io_id = 0; }
    if (e.fd >= 0) { ::close(e.fd); e.fd = -1; }
    e.view.channel_open = false;
    e.gen = next_gen_++;     // orphan any in-flight connect or io callback
}

void FastPairWatch::schedule_retry(const std::string& mac, Entry& e, const std::string& why)
{
    if (e.attempts >= kMaxAttempts) {
        e.view.status = why + "; gave up until the device reconnects";
        spdlog::warn("fastpair: {} ({}): giving up after {} attempts",
                     e.view.name, mac, e.attempts);
        publish_now();
        return;
    }
    const guint secs = 1u << e.attempts;   // 2, 4, 8
    e.view.status = why + "; retrying in " + std::to_string(secs) + " s";
    auto* ctx = new RetryCtx{alive_, mac, e.gen};
    e.retry_id = g_timeout_add_seconds_full(G_PRIORITY_DEFAULT, secs,
        &FastPairWatch::on_retry, ctx,
        [](gpointer q) { delete static_cast<RetryCtx*>(q); });
    publish_now();
}

gboolean FastPairWatch::on_retry(gpointer p)
{
    auto* ctx = static_cast<RetryCtx*>(p);
    auto alive = ctx->alive.lock();
    if (!alive) return G_SOURCE_REMOVE;
    FastPairWatch* self = *alive;
    auto it = self->entries_.find(ctx->mac);
    if (it == self->entries_.end() || it->second.gen != ctx->gen)
        return G_SOURCE_REMOVE;
    it->second.retry_id = 0;
    self->connect(ctx->mac, it->second);
    return G_SOURCE_REMOVE;
}

void FastPairWatch::publish_now()
{
    if (!publish_) return;
    FastPairDevices out;
    for (const auto& [mac, e] : entries_) out[mac] = e.view;
    publish_(out);
}

} // namespace airprobe::daemon
