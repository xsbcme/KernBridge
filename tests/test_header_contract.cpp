/*
 * test_header_contract -- the header construction rules every client must
 * follow: magic/version/pending sentinel/capacity invariants and command
 * numbering stability.
 */
#include <kernbridge/protocol.h>
#include "kb_check.hpp"
#include <cstdio>
#include <cstring>

static KB_HEADER MakeHeader(uint32_t cmd, uint32_t in_size, uint32_t out_capacity) {
    KB_HEADER h;
    std::memset(&h, 0, sizeof(h));
    h.magic = KERNBRIDGE_PROTOCOL_MAGIC;
    h.version = KERNBRIDGE_PROTOCOL_VERSION;
    h.cmd = cmd;
    h.status = 0x80000000u;
    h.in_size = in_size;
    h.out_capacity = out_capacity;
    return h;
}

int main() {
    /* Frozen identity: changing either breaks every existing consumer. */
    KB_CHECK(KERNBRIDGE_PROTOCOL_MAGIC == 0x4744524Bu);
    KB_CHECK(KERNBRIDGE_PROTOCOL_VERSION == 1u);

    /* Command numbers are fixed; assert the whole wire surface. */
    KB_CHECK(KbDrvCmdNone == 0);
    KB_CHECK(KbDrvCmdPing == 1);
    KB_CHECK(KbDrvCmdVersion == 2);
    KB_CHECK(KbDrvCmdReadMemory == 3);
    KB_CHECK(KbDrvCmdWriteMemory == 4);
    KB_CHECK(KbDrvCmdQueryRegion == 5);
    KB_CHECK(KbDrvCmdProtectMemory == 6);
    KB_CHECK(KbDrvCmdAllocMemory == 7);
    KB_CHECK(KbDrvCmdFreeMemory == 8);
    KB_CHECK(KbDrvCmdCreateThread == 9);
    KB_CHECK(KbDrvCmdProcInfo == 10);
    KB_CHECK(KbDrvCmdModuleEnum == 11);
    KB_CHECK(KbDrvCmdThreadEnum == 12);
    KB_CHECK(KbDrvCmdGetContext == 13);
    KB_CHECK(KbDrvCmdSuspendThread == 14);
    KB_CHECK(KbDrvCmdResumeThread == 15);
    KB_CHECK(KbDrvCmdStop == 16);
    KB_CHECK(KbDrvCmdKernelRead == 17);
    KB_CHECK(KbDrvCmdKernelWrite == 18);
    KB_CHECK(KbDrvCmdCallKernel == 19);
    KB_CHECK(KbDrvCmdProcessIdentity == 20);
    KB_CHECK(KbDrvCmdRegionEnum == 21);
    KB_CHECK(KbDrvCmdThreadInfo == 22);
    KB_CHECK(KbDrvCmdSetContext == 23);
    KB_CHECK(KbDrvCmdStashContext == 24);
    KB_CHECK(KbDrvCmdMax == 24);

    KB_DRIVER_COMMAND driver_command = KbDrvCmdReadMemory;
    KB_CHECK(driver_command == KbDrvCmdReadMemory);

    KB_HEADER h = MakeHeader(KbDrvCmdReadMemory, 0, 128);
    KB_CHECK(h.magic == KERNBRIDGE_PROTOCOL_MAGIC);
    KB_CHECK(h.status == 0x80000000u);
    KB_CHECK(h.in_size == 0);
    KB_CHECK(h.out_capacity == 128);
    KB_CHECK(h.out_size == 0);
    KB_CHECK(h.p0 == 0 && h.p1 == 0 && h.p2 == 0 && h.p3 == 0);

    /* Pending sentinel must not collide with any NTSTATUS success value. */
    KB_CHECK(h.status != 0);
    KB_CHECK(h.status < 0);

    /* Capability bits distinct. */
    KB_CHECK((KB_CAP_MEMORY & KB_CAP_PROCESS) == 0);
    KB_CHECK((KB_CAP_PROCESS & KB_CAP_THREAD) == 0);
    KB_CHECK((KB_CAP_THREAD & KB_CAP_SECTION) == 0);
    KB_CHECK((KB_CAP_KERNEL_RW & KB_CAP_CALL) == 0);
    KB_CHECK((KB_CAP_PROCESS_DETAIL & KB_CAP_REGION_ENUM) == 0);
    KB_CHECK((KB_CAP_REGION_ENUM & KB_CAP_THREAD_DETAIL) == 0);
    KB_CHECK((KB_CAP_THREAD_DETAIL & KB_CAP_CONTEXT) == 0);
    KB_CHECK((KB_CAP_CONTEXT & 0xFu) == 0);
    KB_CHECK((KB_CAP_KERNEL_RW & 0xFu) == 0);
    KB_CHECK((KB_CAP_CALL & 0xFu) == 0);

    std::puts("test_header_contract: PASS");
    return 0;
}
