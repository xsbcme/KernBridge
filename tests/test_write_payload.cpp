/*
 * test_write_payload -- the dispatch preamble must not destroy request data.
 *
 * KbCoreDispatch clears the reply area before running a command so a failed
 * command cannot leak bytes from the previous request. The data region is
 * shared between request payload and reply, so that clear must be skipped for
 * every input-bearing command: KbDrvCmdWriteMemory, KbDrvCmdKernelWrite and KbDrvCmdCallKernel.
 * The previous revision cleared unconditionally: any client that
 * declared a reply capacity on a write had its payload zeroed in the kernel,
 * and the write silently succeeded with zeros.
 *
 * This test pins the predicate and replays the three-line preamble exactly as
 * dispatch.c writes it.
 */
#include <kernbridge/protocol.h>
#include "kb_check.hpp"
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

/* Same order and same calls as KbCoreDispatch's preamble. */
int32_t Preamble(KB_HEADER* h, unsigned char* data, uint32_t capacity) {
    int32_t status = KbValidateRequest(h, capacity);
    if (status != KB_STATUS_SUCCESS) return status;
    if (h->out_capacity != 0 && !KbDrvUsesDataRegionAsInput(h->cmd)) {
        std::memset(data, 0, h->out_capacity);
    }
    return KB_STATUS_SUCCESS;
}

KB_HEADER Make(uint32_t cmd, uint32_t out_capacity, uint32_t in_size, uint64_t p2) {
    KB_HEADER h;
    std::memset(&h, 0, sizeof(h));
    h.magic = KERNBRIDGE_PROTOCOL_MAGIC;
    h.version = KERNBRIDGE_PROTOCOL_VERSION;
    h.cmd = cmd;
    h.status = KB_STATUS_PENDING;
    h.out_capacity = out_capacity;
    h.in_size = in_size;
    h.p2 = p2;
    return h;
}

}  // namespace

int main() {
    constexpr uint32_t kCap = 0x1000;
    std::vector<unsigned char> region(kCap, 0);

    // 1. Write payload survives even when the caller declares a reply area.
    {
        const unsigned char pattern[64] = {0xDE, 0xAD, 0xBE, 0xEF};
        std::memcpy(region.data(), pattern, sizeof(pattern));
        KB_HEADER h = Make(KbDrvCmdWriteMemory, 64, 64, 64);
        KB_CHECK_EQ(Preamble(&h, region.data(), kCap), KB_STATUS_SUCCESS);
        KB_CHECK(std::memcmp(region.data(), pattern, sizeof(pattern)) == 0);
        // The tail beyond the payload may be anything; only the payload counts.
    }

    // 2. Read reply area is cleared before the kernel fills it.
    {
        std::memset(region.data(), 0xAA, region.size());
        KB_HEADER h = Make(KbDrvCmdReadMemory, 32, 0, 32);
        KB_CHECK_EQ(Preamble(&h, region.data(), kCap), KB_STATUS_SUCCESS);
        for (int i = 0; i < 32; ++i) KB_CHECK_EQ(region[i], 0u);
        // Beyond out_capacity the old bytes stay: the clear is bounded.
        KB_CHECK_EQ(region[32], 0xAAu);
    }

    // 3. KernelWrite and Call payloads also survive the preamble.
    {
        const unsigned char pattern[64] = {0x11, 0x22, 0x33, 0x44};
        std::memcpy(region.data(), pattern, sizeof(pattern));
        KB_HEADER h = Make(KbDrvCmdKernelWrite, 64, 64, 64);
        h.p0 = 0xFFFFF80000000000ull;
        KB_CHECK_EQ(Preamble(&h, region.data(), kCap), KB_STATUS_SUCCESS);
        KB_CHECK(std::memcmp(region.data(), pattern, sizeof(pattern)) == 0);
    }
    {
        KB_CALL_ARGS args{};
        args.target = 0xFFFFF80000000000ull;
        std::memcpy(region.data(), &args, sizeof(args));
        KB_HEADER h = Make(KbDrvCmdCallKernel, sizeof(KB_CALL_RESULT), sizeof(KB_CALL_ARGS), 0);
        KB_CHECK_EQ(Preamble(&h, region.data(), kCap), KB_STATUS_SUCCESS);
        KB_CALL_ARGS after{};
        std::memcpy(&after, region.data(), sizeof(after));
        KB_CHECK(after.target == args.target);
    }

    // 4. Every other command is treated as reply-only.
    for (uint32_t cmd = KbDrvCmdPing; cmd <= KbDrvCmdMax; ++cmd) {
        if (KbDrvUsesDataRegionAsInput(cmd)) continue;
        KB_HEADER h = Make(cmd, 16, 0, 0);
        if (KbValidateRequest(&h, kCap) != KB_STATUS_SUCCESS) continue;
        std::memset(region.data(), 0x5A, region.size());
        KB_CHECK_EQ(Preamble(&h, region.data(), kCap), KB_STATUS_SUCCESS);
        for (int i = 0; i < 16; ++i) KB_CHECK_EQ(region[i], 0u);
        KB_CHECK_EQ(region[16], 0x5Au);
    }

    // 5. A rejected request is never cleared and never dispatched.
    {
        std::memset(region.data(), 0x11, region.size());
        KB_HEADER h = Make(KbDrvCmdWriteMemory, 0, 0, kCap + 1);
        KB_CHECK_EQ(Preamble(&h, region.data(), kCap), KB_STATUS_BUFFER_TOO_SMALL);
        KB_CHECK_EQ(region[0], 0x11u);
    }

    std::puts("test_write_payload: PASS");
    return 0;
}
