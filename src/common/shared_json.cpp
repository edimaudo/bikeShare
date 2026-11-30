#include "shared_json.hpp"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace bs {
namespace {
struct alignas(64) SharedHeader {
    std::uint64_t sequence;
    std::uint64_t length;
    char payload[kSharedPayloadBytes];
};
constexpr std::size_t kRegionSize = sizeof(SharedHeader);

bool lock_region(int fd, short type) {
    struct flock lock{};
    lock.l_type = type;
    lock.l_whence = SEEK_SET;
    lock.l_start = 0;
    lock.l_len = 0;
    while (fcntl(fd, F_SETLKW, &lock) == -1) {
        if (errno == EINTR) continue;
        return false;
    }
    return true;
}

void unlock_region(int fd) {
    struct flock lock{};
    lock.l_type = F_UNLCK;
    lock.l_whence = SEEK_SET;
    lock.l_start = 0;
    lock.l_len = 0;
    while (fcntl(fd, F_SETLK, &lock) == -1 && errno == EINTR) {}
}
}

SharedJson::SharedJson(const std::string& name) : name_(name) {
    fd_ = shm_open(name_.c_str(), O_CREAT | O_RDWR, 0600);
    if (fd_ < 0) return;
    struct stat st{};
    if (fstat(fd_, &st) != 0 || static_cast<std::size_t>(st.st_size) != kRegionSize) {
        if (ftruncate(fd_, static_cast<off_t>(kRegionSize)) != 0) { close(fd_); fd_ = -1; return; }
    }
    region_ = mmap(nullptr, kRegionSize, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
    if (region_ == MAP_FAILED) { region_ = nullptr; close(fd_); fd_ = -1; return; }
    if (!lock_region(fd_, F_WRLCK)) { munmap(region_, kRegionSize); region_ = nullptr; close(fd_); fd_ = -1; return; }
    auto* header = static_cast<SharedHeader*>(region_);
    if (__atomic_load_n(&header->sequence, __ATOMIC_ACQUIRE) == 0) {
        std::memset(header->payload, 0, sizeof(header->payload));
        std::memcpy(header->payload, "{}", 2);
        __atomic_store_n(&header->length, static_cast<std::uint64_t>(2), __ATOMIC_RELAXED);
        __atomic_store_n(&header->sequence, static_cast<std::uint64_t>(2), __ATOMIC_RELEASE);
    }
    unlock_region(fd_);
}

SharedJson::~SharedJson() {
    if (region_) munmap(region_, kRegionSize);
    if (fd_ >= 0) close(fd_);
}

bool SharedJson::valid() const { return region_ != nullptr; }

bool SharedJson::publish(const std::string& value) {
    if (!region_ || value.size() >= kSharedPayloadBytes || !lock_region(fd_, F_WRLCK)) return false;
    auto* header = static_cast<SharedHeader*>(region_);
    auto sequence = __atomic_load_n(&header->sequence, __ATOMIC_RELAXED);
    if (sequence & 1U) ++sequence;
    __atomic_store_n(&header->sequence, sequence + 1, __ATOMIC_RELEASE);
    std::memcpy(header->payload, value.data(), value.size());
    header->payload[value.size()] = '\0';
    __atomic_store_n(&header->length, static_cast<std::uint64_t>(value.size()), __ATOMIC_RELAXED);
    __atomic_store_n(&header->sequence, sequence + 2, __ATOMIC_RELEASE);
    unlock_region(fd_);
    return true;
}

std::string SharedJson::read() const {
    if (!region_ || !lock_region(fd_, F_RDLCK)) return "{}";
    auto* header = static_cast<SharedHeader*>(region_);
    const auto sequence = __atomic_load_n(&header->sequence, __ATOMIC_ACQUIRE);
    const auto length = __atomic_load_n(&header->length, __ATOMIC_RELAXED);
    std::string result;
    if (length < kSharedPayloadBytes && sequence != 0 && !(sequence & 1U)) {
        result.assign(header->payload, static_cast<std::size_t>(length));
    }
    unlock_region(fd_);
    return result.empty() ? "{}" : result;
}
}
