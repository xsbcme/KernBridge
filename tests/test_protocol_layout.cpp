/*
 * test_protocol_layout -- ABI layout regression tests.
 * Every structure crosses the kernel boundary; an offset drift is a memory
 * corruption bug, so assert each field and total size explicitly.
 */
#include <kernbridge/protocol.h>
#include "kb_check.hpp"
#include <cstddef>
#include <cstdio>

int main() {
    /* 72-byte header, offsets pinned to mapkit::wire::Header. */
    KB_CHECK(sizeof(KB_HEADER) == 72);
    KB_CHECK(offsetof(KB_HEADER, magic) == 0);
    KB_CHECK(offsetof(KB_HEADER, version) == 4);
    KB_CHECK(offsetof(KB_HEADER, cmd) == 8);
    KB_CHECK(offsetof(KB_HEADER, status) == 12);
    KB_CHECK(offsetof(KB_HEADER, in_size) == 16);
    KB_CHECK(offsetof(KB_HEADER, out_size) == 20);
    KB_CHECK(offsetof(KB_HEADER, out_capacity) == 24);
    KB_CHECK(offsetof(KB_HEADER, reserved0) == 28);
    KB_CHECK(offsetof(KB_HEADER, p0) == 32);
    KB_CHECK(offsetof(KB_HEADER, p1) == 40);
    KB_CHECK(offsetof(KB_HEADER, p2) == 48);
    KB_CHECK(offsetof(KB_HEADER, p3) == 56);
    KB_CHECK(offsetof(KB_HEADER, reserved1) == 64);

    /* Return structures. */
    KB_CHECK(sizeof(KERNBRIDGE_VERSION_INFO) == 16);
    KB_CHECK(sizeof(KERNBRIDGE_PING) == 8);
    KB_CHECK(sizeof(KB_PROC_INFO) == 32);
    KB_CHECK(sizeof(KB_REGION_INFO) == 40);
    KB_CHECK(sizeof(KB_CONTEXT_VIEW) == 160);
    KB_CHECK(offsetof(KB_PROC_INFO, image_base) == 0);
    KB_CHECK(offsetof(KB_PROC_INFO, peb) == 8);
    KB_CHECK(offsetof(KB_PROC_INFO, pid) == 16);
    KB_CHECK(offsetof(KB_REGION_INFO, region_size) == 16);
    KB_CHECK(offsetof(KB_REGION_INFO, protect) == 28);
    KB_CHECK(offsetof(KB_CONTEXT_VIEW, rip) == 0);

    /* Section geometry. */
    KB_CHECK(KB_SHM_SIZE == 1024u * 1024u);
    KB_CHECK(KB_HEADER_OFFSET == 0u);
    KB_CHECK(KB_DATA_OFFSET == 0x1000u);
    KB_CHECK(KB_MAX_DATA_SIZE == KB_SHM_SIZE - KB_DATA_OFFSET);

    std::puts("test_protocol_layout: PASS");
    return 0;
}
