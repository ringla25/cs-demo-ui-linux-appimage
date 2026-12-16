// hud_memory_probe.cpp on Linux: process_vm_readv on our own process fails with EFAULT on an unreadable address
// instead of raising SIGSEGV, so no signal handler is needed.

#include <sys/uio.h>
#include <unistd.h>

#include <atomic>
#include <cstdint>

#include "hud_memory_probe.h"

constexpr uintptr_t kPageSize = 0x1000;

static std::atomic<int> probeFaults{0};

static bool ReadByte(uintptr_t address) {
    uint8_t byte;
    struct iovec local = {&byte, 1};
    struct iovec remote = {(void*)address, 1};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == 1;
}

bool HudProbeReadable(const void* address, size_t size) {
    uintptr_t start = (uintptr_t)address;
    uintptr_t end = start + (size > 0 ? size : 1);
    if (end < start) {
        return false;
    }

    // One byte per page, and the last byte: readability changes only at page boundaries.
    for (uintptr_t probe = start; probe < end; probe = (probe & ~(kPageSize - 1)) + kPageSize) {
        if (!ReadByte(probe)) {
            probeFaults.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
    }
    return true;
}

int HudTakeProbeFaultCount() { return probeFaults.exchange(0, std::memory_order_relaxed); }
