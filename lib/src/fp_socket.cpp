// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Scott Combs
#include "airprobe/fp_socket.h"
#include "airprobe/fp_stream.h"

#include <bluetooth/bluetooth.h>
#include <bluetooth/rfcomm.h>
#include <bluetooth/sdp.h>
#include <bluetooth/sdp_lib.h>

#include <spdlog/spdlog.h>

#include <cerrno>
#include <cstring>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace airprobe::fp {

const char* stage_name(Stage s)
{
    switch (s) {
    case Stage::ParseAddress: return "parse-address";
    case Stage::SdpConnect:   return "sdp-connect";
    case Stage::SdpSearch:    return "sdp-search";
    case Stage::SdpNoService: return "sdp-no-service";
    case Stage::CreateSocket: return "create-socket";
    case Stage::Connect:      return "connect";
    case Stage::Connected:    return "connected";
    }
    return "?";
}

namespace {

std::string diagnose(Stage s, int err)
{
    switch (s) {
    case Stage::ParseAddress:
        return "not a MAC address -- expected AA:BB:CC:DD:EE:FF";
    case Stage::SdpConnect:
        if (err == EHOSTDOWN || err == ETIMEDOUT || err == EHOSTUNREACH)
            return "device not reachable -- is it connected to THIS machine? "
                   "(another host, e.g. a TV or phone, may have it)";
        return std::string("could not reach the device's SDP server: ") + std::strerror(err);
    case Stage::SdpSearch:
        return std::string("SDP search failed: ") + std::strerror(err);
    case Stage::SdpNoService:
        return "device does not offer the Fast Pair Message Stream -- not a "
               "Fast Pair device, or its firmware omits the stream";
    case Stage::CreateSocket:
        return std::string("socket(AF_BLUETOOTH, RFCOMM) failed: ") + std::strerror(err);
    case Stage::Connect:
        if (err == EBUSY)
            return "channel busy -- something else already holds the Message Stream";
        if (err == ECONNREFUSED)
            return "refused -- device up but would not open the stream";
        if (err == EHOSTDOWN || err == ETIMEDOUT)
            return "device went away during connect";
        return std::string("connect failed: ") + std::strerror(err);
    case Stage::Connected:
        return "";
    }
    return "";
}

// Returns the RFCOMM channel offering kMessageStreamUuid, 0 if none.
// err is set on SDP transport failure; 0 with a zero return means the search
// worked and the service is simply absent.
uint8_t sdp_find_channel(const bdaddr_t& target, Stage& reached, int& err)
{
    reached = Stage::SdpConnect;
    bdaddr_t any = {{0, 0, 0, 0, 0, 0}};
    sdp_session_t* sess = sdp_connect(&any, &target, SDP_RETRY_IF_BUSY);
    if (!sess) { err = errno; return 0; }

    reached = Stage::SdpSearch;
    uuid_t uuid;
    sdp_uuid128_create(&uuid, kMessageStreamUuidBytes);
    sdp_list_t* search = sdp_list_append(nullptr, &uuid);
    uint32_t range = 0x0000ffff;
    sdp_list_t* attrs = sdp_list_append(nullptr, &range);
    sdp_list_t* found = nullptr;

    int rc = sdp_service_search_attr_req(sess, search, SDP_ATTR_REQ_RANGE, attrs, &found);
    int search_errno = errno;
    sdp_list_free(search, nullptr);
    sdp_list_free(attrs, nullptr);

    uint8_t channel = 0;
    if (rc < 0) {
        err = search_errno;
    } else {
        for (sdp_list_t* r = found; r && !channel; r = r->next) {
            auto* rec = static_cast<sdp_record_t*>(r->data);
            sdp_list_t* protos = nullptr;
            if (sdp_get_access_protos(rec, &protos) == 0) {
                int ch = sdp_get_proto_port(protos, RFCOMM_UUID);
                if (ch > 0 && ch < 31) channel = static_cast<uint8_t>(ch);
                sdp_list_foreach(protos, reinterpret_cast<sdp_list_func_t>(sdp_list_free), nullptr);
                sdp_list_free(protos, nullptr);
            }
            spdlog::debug("fp: sdp record handle {:#x} -> rfcomm channel {}",
                          rec->handle, channel);
        }
        sdp_list_free(found, reinterpret_cast<sdp_free_func_t>(sdp_record_free));
        if (!channel) reached = Stage::SdpNoService;
    }
    sdp_close(sess);
    return channel;
}

} // namespace

FpSocket::~FpSocket() { close(); }

void FpSocket::close()
{
    if (fd_ >= 0) { ::close(fd_); fd_ = -1; }
}

ConnectResult FpSocket::connect_to(const std::string& mac)
{
    close();
    ConnectResult r;

    bdaddr_t target{};
    if (str2ba(mac.c_str(), &target) < 0 || mac.size() != 17) {
        r.reached = Stage::ParseAddress;
        r.diagnosis = diagnose(r.reached, 0);
        return r;
    }

    int err = 0;
    r.channel = sdp_find_channel(target, r.reached, err);
    if (!r.channel) {
        r.err = err;
        r.diagnosis = diagnose(r.reached, err);
        return r;
    }
    spdlog::info("fp: Message Stream on RFCOMM channel {}", r.channel);

    r.reached = Stage::CreateSocket;
    fd_ = ::socket(AF_BLUETOOTH, SOCK_STREAM, BTPROTO_RFCOMM);
    if (fd_ < 0) {
        r.err = errno;
        r.diagnosis = diagnose(r.reached, r.err);
        return r;
    }

    r.reached = Stage::Connect;
    sockaddr_rc addr{};
    addr.rc_family  = AF_BLUETOOTH;
    addr.rc_bdaddr  = target;
    addr.rc_channel = r.channel;
    if (::connect(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        r.err = errno;
        r.diagnosis = diagnose(r.reached, r.err);
        close();
        return r;
    }

    r.reached = Stage::Connected;
    r.ok = true;
    return r;
}

int FpSocket::read_some(std::vector<uint8_t>& out, int timeout_ms)
{
    if (fd_ < 0) return -1;
    pollfd p{fd_, POLLIN, 0};
    int pr = ::poll(&p, 1, timeout_ms);
    if (pr == 0) return 0;
    if (pr < 0) return errno == EINTR ? 0 : -1;
    if (p.revents & (POLLERR | POLLNVAL)) return -1;

    uint8_t buf[1024];
    ssize_t n = ::recv(fd_, buf, sizeof(buf), 0);
    if (n <= 0) return -1;            // 0 = peer closed
    out.assign(buf, buf + n);
    return static_cast<int>(n);
}

} // namespace airprobe::fp
