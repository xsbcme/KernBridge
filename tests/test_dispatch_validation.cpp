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
    for (uint32_t cmd = KbDrvCmdPing; cmd <= KbDrvCmdMax; ++cmd) {
        KB_HEADER h = Make(cmd);
        switch (cmd) {
        case KbDrvCmdReadMemory:
            h.p2 = 16; h.out_capacity = 16;
            break;
        case KbDrvCmdWriteMemory:
            h.p2 = 16; h.in_size = 16;
            break;
        case KbDrvCmdVersion:
            h.out_capacity = sizeof(KERNBRIDGE_VERSION_INFO);
            break;
        case KbDrvCmdQueryRegion:
            h.out_capacity = sizeof(KB_REGION_INFO);
            break;
        case KbDrvCmdProcInfo:
            h.out_capacity = sizeof(KB_PROC_INFO);
            break;
        case KbDrvCmdProcessIdentity:
            h.p0 = 7;
            h.out_capacity = sizeof(KB_PROCESS_IDENTITY);
            break;
        case KbDrvCmdRegionEnum:
            h.p0 = 7;
            h.out_capacity = sizeof(KB_REGION_INFO);
            break;
        case KbDrvCmdThreadInfo:
            h.p0 = 7; h.p1 = 8;
            h.out_capacity = sizeof(KB_THREAD_INFO);
            break;
        case KbDrvCmdGetContext:
            h.out_capacity = sizeof(KB_CONTEXT_VIEW);
            break;
        case KbDrvCmdSetContext:
            h.p0 = 7; h.p1 = 8;
            h.in_size = sizeof(KB_CONTEXT_VIEW);
            break;
        case KbDrvCmdStashContext:
            h.p0 = 7; h.p1 = 8;
            h.p2 = 0x10000ull;
            break;
        case KbDrvCmdAllocMemory:
            h.p1 = 0x1000;
            break;
        case KbDrvCmdProtectMemory:
            h.p2 = 0x1000;
            break;
        case KbDrvCmdKernelRead:
            h.p0 = 0xFFFFF80001234567ull;
            h.p2 = 16; h.out_capacity = 16;
            break;
        case KbDrvCmdKernelWrite:
            h.p0 = 0xFFFFF80001234567ull;
            h.p2 = 16; h.in_size = 16;
            break;
        case KbDrvCmdCallKernel:
            h.in_size = sizeof(KB_CALL_ARGS);
            h.out_capacity = sizeof(KB_CALL_RESULT);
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
        KB_HEADER h = Make(KbDrvCmdPing);
        h.magic = 0xDEADBEEFu;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_DEVICE_REQUEST);
    }
    {
        KB_HEADER h = Make(KbDrvCmdPing);
        h.version = KERNBRIDGE_PROTOCOL_VERSION + 1u;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_REVISION_MISMATCH);
    }

    // 3. Command range: 0 is not a command, above KbDrvCmdMax is unknown.
    {
        KB_HEADER h = Make(KbDrvCmdNone);
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_DEVICE_REQUEST);
        h = Make(KbDrvCmdMax + 1);
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_DEVICE_REQUEST);
        h = Make(0xFFFFFFFFu);
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_DEVICE_REQUEST);
    }

    // 4. Sizes past the data region.
    {
        KB_HEADER h = Make(KbDrvCmdPing);
        h.in_size = kCap + 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);
        h = Make(KbDrvCmdPing);
        h.out_capacity = kCap + 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);
    }

    // 5. KbDrvCmdWriteMemory: the bound that was missing.
    {
        KB_HEADER h = Make(KbDrvCmdWriteMemory);
        h.p2 = kCap + 1;            // one byte past the region
        h.in_size = kCap + 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbDrvCmdWriteMemory);
        h.p2 = 0xFFFFFFFFull;       // 4 GB through a 32-bit size field
        h.in_size = 0xFFFFFFFFu;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbDrvCmdWriteMemory);
        h.p2 = 64;                  // declared copy larger than the payload
        h.in_size = 0;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbDrvCmdWriteMemory);
        h.p2 = 0;                   // no payload at all
        h.in_size = 0;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbDrvCmdWriteMemory);       // exactly the region, exactly declared
        h.p2 = kCap;
        h.in_size = kCap;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_SUCCESS);
    }

    // 6. KbDrvCmdReadMemory: reply must fit both the region and the declared buffer.
    {
        KB_HEADER h = Make(KbDrvCmdReadMemory);
        h.p2 = kCap;
        h.out_capacity = kCap - 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbDrvCmdReadMemory);
        h.p2 = 0;
        h.out_capacity = kCap;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbDrvCmdReadMemory);
        h.p2 = kCap + 1;
        h.out_capacity = kCap;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);
    }

    // 7. Structured replies need room for the structure.
    {
        KB_HEADER h = Make(KbDrvCmdVersion);
        h.out_capacity = sizeof(KERNBRIDGE_VERSION_INFO) - 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbDrvCmdQueryRegion);
        h.out_capacity = sizeof(KB_REGION_INFO) - 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbDrvCmdProcInfo);
        h.out_capacity = sizeof(KB_PROC_INFO) - 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbDrvCmdGetContext);
        h.out_capacity = sizeof(KB_CONTEXT_VIEW) - 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbDrvCmdProcessIdentity);
        h.p0 = 7; h.p1 = 0;
        h.out_capacity = sizeof(KB_PROCESS_IDENTITY) - 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbDrvCmdRegionEnum);
        h.p0 = 7; h.p1 = 0;
        h.out_capacity = sizeof(KB_REGION_INFO) - 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbDrvCmdThreadInfo);
        h.p0 = 7; h.p1 = 8;
        h.out_capacity = sizeof(KB_THREAD_INFO) - 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        // A zero-capacity data region cannot satisfy any structured reply.
        h = Make(KbDrvCmdVersion);
        h.out_capacity = 0;
        KB_CHECK_EQ(KbValidateRequest(&h, 0), KB_STATUS_BUFFER_TOO_SMALL);
    }

    // 8. Sizes that only exist as 64-bit values are refused instead of being
    //    truncated into a different (smaller) kernel request.
    {
        KB_HEADER h = Make(KbDrvCmdAllocMemory);
        h.p1 = 0x100000000ull;      // 4 GB: wraps to 0 as a ULONG
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_PARAMETER);
        h = Make(KbDrvCmdAllocMemory);
        h.p1 = 0;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_PARAMETER);

        h = Make(KbDrvCmdProtectMemory);
        h.p2 = 0x100000000ull;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_PARAMETER);
        h = Make(KbDrvCmdProtectMemory);
        h.p2 = 0;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_PARAMETER);

        h = Make(KbDrvCmdFreeMemory);
        h.p2 = 0x100000000ull;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_PARAMETER);
        h = Make(KbDrvCmdFreeMemory);        // MEM_RELEASE ignores the size
        h.p2 = 0;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_SUCCESS);
    }

    // 9. Data-region payload commands are Write, KernelWrite, Call and SetContext.
    KB_CHECK(KbDrvUsesDataRegionAsInput(KbDrvCmdWriteMemory) == 1);
    KB_CHECK(KbDrvUsesDataRegionAsInput(KbDrvCmdKernelWrite) == 1);
    KB_CHECK(KbDrvUsesDataRegionAsInput(KbDrvCmdCallKernel) == 1);
    KB_CHECK(KbDrvUsesDataRegionAsInput(KbDrvCmdSetContext) == 1);
    for (uint32_t cmd = KbDrvCmdPing; cmd <= KbDrvCmdMax; ++cmd) {
        if (cmd == KbDrvCmdWriteMemory || cmd == KbDrvCmdKernelWrite ||
            cmd == KbDrvCmdCallKernel || cmd == KbDrvCmdSetContext) continue;
        KB_CHECK(KbDrvUsesDataRegionAsInput(cmd) == 0);
    }

    // 9b. Context-control commands: SetContext needs a full view payload;
    //     StashContext needs a user VA with room for the full CONTEXT.
    {
        KB_HEADER h = Make(KbDrvCmdSetContext);
        h.p0 = 7; h.p1 = 8;
        h.in_size = sizeof(KB_CONTEXT_VIEW) - 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbDrvCmdSetContext);
        h.p0 = 7; h.p1 = 0;             // tid 0 is not a thread
        h.in_size = sizeof(KB_CONTEXT_VIEW);
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_PARAMETER);

        h = Make(KbDrvCmdSetContext);
        h.p0 = 7; h.p1 = 8;
        h.in_size = sizeof(KB_CONTEXT_VIEW);
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_SUCCESS);
    }
    {
        KB_HEADER h = Make(KbDrvCmdStashContext);
        h.p0 = 7; h.p1 = 8; h.p2 = 0;   // no destination
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_PARAMETER);

        h = Make(KbDrvCmdStashContext);
        h.p0 = 7; h.p1 = 8;
        h.p2 = 0xFFFFF80001234000ull;   // kernel VA is not a user page
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_PARAMETER);

        h = Make(KbDrvCmdStashContext);
        h.p0 = 7; h.p1 = 8; h.p2 = 0x10000;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_SUCCESS);
    }

    // 10. Hardware caps exist for the two walk-based enumerations, and each cap
    //    is reachable through the wire (a full array still fits one region).
    KB_CHECK(KB_MAX_MODULE_ENTRIES > 0 && KB_MAX_MODULE_ENTRIES <= 65536);
    KB_CHECK(KB_MAX_THREAD_ENTRIES > 0 && KB_MAX_THREAD_ENTRIES <= 65536);
    KB_CHECK(static_cast<uint64_t>(KB_MAX_MODULE_ENTRIES) * sizeof(KB_MODULE_ENTRY) <=
             KB_MAX_DATA_SIZE);
    KB_CHECK(static_cast<uint64_t>(KB_MAX_THREAD_ENTRIES) * sizeof(KB_THREAD_ENTRY) <=
             KB_MAX_DATA_SIZE);
    KB_CHECK(KB_MAX_REGION_ENTRIES > 0 && KB_MAX_REGION_ENTRIES <= 65536);
    KB_CHECK(static_cast<uint64_t>(KB_MAX_REGION_ENTRIES) * sizeof(KB_REGION_INFO) <=
             KB_MAX_DATA_SIZE);

    // 10b. Shared user-VA predicate: the typed primitives and KbCreateThread
    //      must agree on the same boundary. Kernel VAs and non-canonical
    //      addresses are not user addresses; the top user page is.
    KB_CHECK(KbIsUserVa(0x1000) == 1);
    KB_CHECK(KbIsUserVa(0x00007FFFFFFFFFFEull) == 1);
    KB_CHECK(KbIsUserVa(0) == 0);
    KB_CHECK(KbIsUserVa(KB_USER_VA_LIMIT) == 0);
    KB_CHECK(KbIsUserVa(0x0000800000000000ull) == 0);
        KB_CHECK(KbIsUserVa(0xFFFF800000000000ull) == 0);
        KB_CHECK(KbIsUserVa(0xFFFFFFFFFFFFF000ull) == 0);
        /* Both address halves are readable; the hole between them is not.
           Upper-half candidates that are non-canonical under 4-level paging
           are rejected by KbValidateVa against the live CR4.LA57 state. */
        KB_CHECK(KbIsKernelVa(0x00007FFFFFFEFFFFull) == 0);
        KB_CHECK(KbIsKernelVa(0x00007FFFFFFFFFFFull) == 0);
        KB_CHECK(KbIsKernelVa(0x0000800000000000ull) == 0);
        KB_CHECK(KbIsKernelVa(0xFEFFFFFFFFFFFFFFull) == 0);
        KB_CHECK(KbIsKernelVa(0xFF00000000000000ull) == 1);
        KB_CHECK(KbIsKernelVa(0xFFFF7FFFFFFFFFFFull) == 1);
        KB_CHECK(KbIsKernelVa(0xFFFF800000000000ull) == 1);
        KB_CHECK(KbIsKernelVa(0xFFFFFFFFFFFFF000ull) == 1);

    // 11. Kernel read: address + size + output capacity are all checked.
    {
        KB_HEADER h = Make(KbDrvCmdKernelRead);
        h.p0 = 0xFFFFF80000000000ull; h.p2 = kCap; h.out_capacity = kCap;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_SUCCESS);

        h = Make(KbDrvCmdKernelRead);               // no address
        h.p2 = 16; h.out_capacity = 16;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_PARAMETER);

        h = Make(KbDrvCmdKernelRead);               // zero size
        h.p0 = 0x1000; h.out_capacity = kCap;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbDrvCmdKernelRead);               // size past the data region
        h.p0 = 0x1000; h.p2 = kCap + 1; h.out_capacity = kCap + 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbDrvCmdKernelRead);               // reply larger than declared buffer
        h.p0 = 0x1000; h.p2 = 64; h.out_capacity = 63;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbDrvCmdKernelRead);               // a kernel VA is a legal address
        h.p0 = 0xFFFFF80001234567ull; h.p2 = 8; h.out_capacity = 8;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_SUCCESS);
    }

    // 12. Kernel write: input payload must back the declared size.
    {
        KB_HEADER h = Make(KbDrvCmdKernelWrite);
        h.p0 = 0xFFFFF80000000000ull; h.p2 = 32; h.in_size = 32;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_SUCCESS);

        h = Make(KbDrvCmdKernelWrite);              // no address
        h.p2 = 8; h.in_size = 8;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_INVALID_PARAMETER);

        h = Make(KbDrvCmdKernelWrite);              // zero size
        h.p0 = 0x1000; h.in_size = 8;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbDrvCmdKernelWrite);              // size past the region
        h.p0 = 0x1000; h.p2 = kCap + 1; h.in_size = kCap + 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbDrvCmdKernelWrite);              // declared copy > payload
        h.p0 = 0x1000; h.p2 = 32; h.in_size = 31;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);
    }

    // 13. Generic call: both fixed structs must fit the region.
    {
        {
            KB_HEADER empty_call = Make(KbDrvCmdCallKernel);
            KB_CHECK_EQ(KbValidateRequest(&empty_call, kCap), KB_STATUS_BUFFER_TOO_SMALL);
        }

        KB_HEADER h = Make(KbDrvCmdCallKernel);
        h.in_size = sizeof(KB_CALL_ARGS) - 1; h.out_capacity = sizeof(KB_CALL_RESULT);
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbDrvCmdCallKernel);
        h.in_size = sizeof(KB_CALL_ARGS); h.out_capacity = sizeof(KB_CALL_RESULT) - 1;
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_BUFFER_TOO_SMALL);

        h = Make(KbDrvCmdCallKernel);
        h.in_size = sizeof(KB_CALL_ARGS); h.out_capacity = sizeof(KB_CALL_RESULT);
        KB_CHECK_EQ(KbValidateRequest(&h, kCap), KB_STATUS_SUCCESS);
    }

    std::puts("test_dispatch_validation: PASS (all 24 commands, bounds verified)");
    return 0;
}
