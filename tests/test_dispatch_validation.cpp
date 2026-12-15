/*
 * test_dispatch_validation -- the kernel's own request validator, in user mode.
 *
 * KbValidateRequest() lives in the public protocol header and is called by
 * KbCoreDispatch() before the command switch, so this test compiles the exact
 * function that guards the kernel. The previous revision re-implemented these
 * checks inside tests/e2e/fake_section_worker.cpp, and the kernel's missing
 * write bound (header->p2 was never compared to the data capacity) stayed
 * invisible for exactly that reason.
 *
 * Each case below maps to a real failure mode:
 *   - magic/version mismatch  : stale or foreign producer
 *   - cmd 0 / cmd > Stop      : uninitialised or unknown command
 *   - in_size/out_capacity    : buffer geometry the caller did not back
 *   - write p2 > capacity     : unbounded kernel read past the shared view
 *   - write in_size < p2      : same over-read through the other field
 *   - read p2 > out_capacity  : reply larger than the caller's buffer
 */
#include <kernbridge/protocol.h>
#include "kb_check.hpp"
#include <cstdio>
#include <cstring>

namespace {

KB_HEADER Make(uint32_t cmd) {
    KB_HEADER h;
    std::memset(&h, 0, sizeof(h));
    h.magic = KERNBRIDGE_PROTOCOL_MAGIC;
    h.version = KERNBRIDGE_PROTOCOL_VERSION;
    h.cmd = cmd;
    h.status = KB_STATUS_PENDING;
    return h;
}

constexpr uint32_t kCap = 0x1000;

}  // namespace

int main() {
    // 0. Happy path for every command, with the minimum legal payload.
    for (uint32_t cmd = KbCmdPing; cmd <= KbCmdStop; ++cmd) {
        KB_HEADER h = Make(cmd);
        switch (cmd) {
        case KbCmdRead:
            h.p2 = 16; h.out_capacity = 16;
            break;
        case KbCmdWrite:
            h.p2 = 16; h.in_size = 16;
            break;
        case KbCmdVersion:
            h.out_capacity = sizeof(KERNBRIDGE_VERSION_INFO);
            break;
        case KbCmdQuery:
            h.out_capacity = sizeof(KB_REGION_INFO);
            break;
        case KbCmdProcInfo:
            h.out_capacity = sizeof(KB_PROC_INFO);
            break;
        case KbCmdGetContext:
            h.out_capacity = sizeof(KB_CONTEXT_VIEW);
            break;
        case KbCmdAlloc:
            h.p1 = 0x1000;
            break;
        case KbCmdProtect:
            h.p2 = 0x1000;
            break;
        default:
            break;
        }
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_SUCCESS);
    }

    // 1. Null header.
    KB_CHECK_EQ(KbValidateRequest(nullptr, kCap), KB_STATUS_INVALID_PARAMETER);

    // 2. Magic / version.
    {
        KB_HEADER h = Make(KbCmdPing);
        h.magic = 0xDEADBEEFu;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_DEVICE_REQUEST);
    }
    {
        KB_HEADER h = Make(KbCmdPing);
        h.version = KERNBRIDGE_PROTOCOL_VERSION + 1u;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_REVISION_MISMATCH);
    }

    // 3. Command range: 0 is not a command, above Stop is unknown.
    {
        KB_HEADER h = Make(KbCmdNone);
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_DEVICE_REQUEST);
        h = Make(KbCmdStop + 1);
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_DEVICE_REQUEST);
        h = Make(0xFFFFFFFFu);
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_DEVICE_REQUEST);
    }

    // 4. Sizes past the data region.
    {
        KB_HEADER h = Make(KbCmdPing);
        h.in_size = kCap + 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);
        h = Make(KbCmdPing);
        h.out_capacity = kCap + 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);
    }

    // 5. KbCmdWrite: the bound that was missing.
    {
        KB_HEADER h = Make(KbCmdWrite);
        h.p2 = kCap + 1;            // one byte past the region
        h.in_size = kCap + 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbCmdWrite);
        h.p2 = 0xFFFFFFFFull;       // 4 GB through a 32-bit size field
        h.in_size = 0xFFFFFFFFu;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbCmdWrite);
        h.p2 = 64;                  // declared copy larger than the payload
        h.in_size = 0;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbCmdWrite);
        h.p2 = 0;                   // no payload at all
        h.in_size = 0;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbCmdWrite);       // exactly the region, exactly declared
        h.p2 = kCap;
        h.in_size = kCap;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_SUCCESS);
    }

    // 6. KbCmdRead: reply must fit both the region and the declared buffer.
    {
        KB_HEADER h = Make(KbCmdRead);
        h.p2 = kCap;
        h.out_capacity = kCap - 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbCmdRead);
        h.p2 = 0;
        h.out_capacity = kCap;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbCmdRead);
        h.p2 = kCap + 1;
        h.out_capacity = kCap;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);
    }

    // 7. Structured replies need room for the structure.
    {
        KB_HEADER h = Make(KbCmdVersion);
        h.out_capacity = sizeof(KERNBRIDGE_VERSION_INFO) - 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbCmdQuery);
        h.out_capacity = sizeof(KB_REGION_INFO) - 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbCmdProcInfo);
        h.out_capacity = sizeof(KB_PROC_INFO) - 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbCmdGetContext);
        h.out_capacity = sizeof(KB_CONTEXT_VIEW) - 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        // A zero-capacity data region cannot satisfy any structured reply.
        h = Make(KbCmdVersion);
        h.out_capacity = 0;
        KB_CHECK_EQ(KbValidateRequest(&h, 0), KB_STATUS_BUFFER_TOO_SMALL);
    }

    // 8. Sizes that only exist as 64-bit values are refused instead of being
    //    truncated into a different (smaller) kernel request.
    {
        KB_HEADER h = Make(KbCmdAlloc);
        h.p1 = 0x100000000ull;      // 4 GB: wraps to 0 as a ULONG
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_PARAMETER);
        h = Make(KbCmdAlloc);
        h.p1 = 0;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_PARAMETER);

        h = Make(KbCmdProtect);
        h.p2 = 0x100000000ull;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_PARAMETER);
        h = Make(KbCmdProtect);
        h.p2 = 0;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_PARAMETER);

        h = Make(KbCmdFree);
        h.p2 = 0x100000000ull;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_PARAMETER);
        h = Make(KbCmdFree);        // MEM_RELEASE ignores the size
        h.p2 = 0;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_SUCCESS);
    }

    // 9. Only KbCmdWrite carries its payload in the data region.
    KB_CHECK(KbCmdUsesDataRegionAsInput(KbCmdWrite) == 1);
    for (uint32_t cmd = KbCmdPing; cmd <= KbCmdStop; ++cmd) {
        if (cmd == KbCmdWrite) continue;
        KB_CHECK(KbCmdUsesDataRegionAsInput(cmd) == 0);
    }

    // 10. Hardware caps exist for the two walk-based enumerations, and each cap
    //    is reachable through the wire (a full array still fits one region).
    KB_CHECK(KB_MAX_MODULE_ENTRIES > 0 && KB_MAX_MODULE_ENTRIES <= 65536);
    KB_CHECK(KB_MAX_THREAD_ENTRIES > 0 && KB_MAX_THREAD_ENTRIES <= 65536);
    KB_CHECK(static_cast<uint64_t>(KB_MAX_MODULE_ENTRIES) * sizeof(KB_MODULE_ENTRY) <=
             KB_MAX_DATA_SIZE);
    KB_CHECK(static_cast<uint64_t>(KB_MAX_THREAD_ENTRIES) * sizeof(KB_THREAD_ENTRY) <=
             KB_MAX_DATA_SIZE);

    std::puts("test_dispatch_validation: PASS");
    return 0;
}
