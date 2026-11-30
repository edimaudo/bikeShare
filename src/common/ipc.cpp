#include "ipc.hpp"

#include <cerrno>
#include <cstring>
#include <iostream>
#include <thread>

#ifdef __QNXNTO__
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#else
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace bs {
namespace {
constexpr std::size_t kIpcBytes = 48 * 1024;
#ifndef __QNXNTO__
std::string socket_path(const std::string& service) { return "/tmp/bike_station_" + service + ".sock"; }
#endif
}

std::string ipc_request(const std::string& service, const std::string& payload, int timeout_ms) {
    if (payload.size() >= kIpcBytes) return R"({"ok":false,"error":"IPC payload too large"})";
#ifdef __QNXNTO__
    const std::string name = "bike_station_" + service;
    const int coid = name_open(name.c_str(), 0);
    if (coid == -1) return R"({"ok":false,"error":"QNX service unavailable"})";
    char reply[kIpcBytes]{};
    const int status = MsgSend(coid, payload.c_str(), static_cast<int>(payload.size() + 1), reply, sizeof(reply));
    name_close(coid);
    if (status == -1) return R"({"ok":false,"error":"QNX MsgSend failed"})";
    return std::string(reply);
#else
    const int fd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    if (fd < 0) return R"({"ok":false,"error":"IPC socket unavailable"})";
    timeval tv{}; tv.tv_sec = timeout_ms / 1000; tv.tv_usec = (timeout_ms % 1000) * 1000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    sockaddr_un addr{}; addr.sun_family = AF_UNIX;
    const auto path = socket_path(service);
    std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) { close(fd); return R"({"ok":false,"error":"IPC service unavailable"})"; }
    if (send(fd, payload.data(), payload.size(), 0) < 0) { close(fd); return R"({"ok":false,"error":"IPC send failed"})"; }
    char buffer[kIpcBytes]{};
    const auto count = recv(fd, buffer, sizeof(buffer) - 1, 0);
    close(fd);
    if (count <= 0) return R"({"ok":false,"error":"IPC response unavailable"})";
    return std::string(buffer, static_cast<std::size_t>(count));
#endif
}

void ipc_serve(const std::string& service, IpcHandler handler, std::atomic<bool>& stop_flag) {
#ifdef __QNXNTO__
    const std::string name = "bike_station_" + service;
    name_attach_t* attach = name_attach(nullptr, name.c_str(), 0);
    if (!attach) { std::cerr << "name_attach failed for " << name << "\n"; return; }
    char message[kIpcBytes]{};
    while (!stop_flag.load()) {
        const int rcvid = MsgReceive(attach->chid, message, sizeof(message), nullptr);
        if (rcvid == -1) { if (errno == EINTR) continue; break; }
        if (rcvid == 0) continue;
        std::string response;
        try { response = handler(std::string(message)); }
        catch (...) { response = R"({"ok":false,"error":"Unhandled IPC handler exception"})"; }
        if (response.size() >= sizeof(message)) response = R"({"ok":false,"error":"IPC response too large"})";
        MsgReply(rcvid, EOK, response.c_str(), static_cast<int>(response.size() + 1));
    }
    name_detach(attach, 0);
#else
    const int fd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    if (fd < 0) { std::cerr << "IPC socket creation failed\n"; return; }
    const auto path = socket_path(service);
    unlink(path.c_str());
    sockaddr_un addr{}; addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
    if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || listen(fd, 8) != 0) {
        std::cerr << "IPC bind/listen failed for " << service << ": " << std::strerror(errno) << "\n";
        close(fd); return;
    }
    while (!stop_flag.load()) {
        fd_set set; FD_ZERO(&set); FD_SET(fd, &set);
        timeval tv{0, 250000};
        const int ready = select(fd + 1, &set, nullptr, nullptr, &tv);
        if (ready <= 0) continue;
        const int client = accept(fd, nullptr, nullptr);
        if (client < 0) continue;
        char message[kIpcBytes]{};
        const auto count = recv(client, message, sizeof(message) - 1, 0);
        std::string response = R"({"ok":false,"error":"Empty IPC request"})";
        if (count > 0) {
            try { response = handler(std::string(message, static_cast<std::size_t>(count))); }
            catch (...) { response = R"({"ok":false,"error":"Unhandled IPC handler exception"})"; }
        }
        send(client, response.data(), response.size(), 0);
        close(client);
    }
    close(fd); unlink(path.c_str());
#endif
}
}
