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
    KB_CHECK(KbCmdNone == 0);
    KB_CHECK(KbCmdPing == 1);
    KB_CHECK(KbCmdVersion == 2);
    KB_CHECK(KbCmdRead == 3);
    KB_CHECK(KbCmdWrite == 4);
    KB_CHECK(KbCmdQuery == 5);
    KB_CHECK(KbCmdProtect == 6);
    KB_CHECK(KbCmdAlloc == 7);
    KB_CHECK(KbCmdFree == 8);
    KB_CHECK(KbCmdThread == 9);
    KB_CHECK(KbCmdProcInfo == 10);
    KB_CHECK(KbCmdModuleEnum == 11);
    KB_CHECK(KbCmdThreadEnum == 12);
    KB_CHECK(KbCmdGetContext == 13);
    KB_CHECK(KbCmdSuspend == 14);
    KB_CHECK(KbCmdResume == 15);
    KB_CHECK(KbCmdStop == 16);
    KB_CHECK(KbCmdKernelRead == 17);
    KB_CHECK(KbCmdKernelWrite == 18);
    KB_CHECK(KbCmdCall == 19);
    KB_CHECK(KbCmdMax == 19);

    KB_HEADER h = MakeHeader(KbCmdRead, 0, 128);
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
    KB_CHECK((KB_CAP_KERNEL_RW & 0xFu) == 0);
    KB_CHECK((KB_CAP_CALL & 0xFu) == 0);

    std::puts("test_header_contract: PASS");
    return 0;
}
