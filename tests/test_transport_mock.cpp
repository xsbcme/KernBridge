/*
 * test_transport_mock -- verifies the shared-memory wire round trip without
 * a real driver: header written by the client side is read back byte-for-byte,
 * status sentinel is visible, and the data region respects the page offset.
 */
#include <kernbridge/protocol.h>
#include "kb_check.hpp"
#include <cstdio>
#include <cstring>
#include <vector>

int main() {
    /* Emulate the section layout in a heap buffer. */
    std::vector<unsigned char> shm(KB_SHM_SIZE, 0);
    KB_HEADER* header = reinterpret_cast<KB_HEADER*>(shm.data() + KB_HEADER_OFFSET);
    unsigned char* data = shm.data() + KB_DATA_OFFSET;

    /* Client writes a request exactly as transport_section.cpp does. */
    KB_HEADER request{};
    request.magic = KERNBRIDGE_PROTOCOL_MAGIC;
    request.version = KERNBRIDGE_PROTOCOL_VERSION;
    request.cmd = KbDrvCmdWriteMemory;
    request.p0 = 4242;          // pid
    request.p1 = 0x140001000;   // address
    request.p2 = 16;            // size
    request.in_size = 16;
    request.status = 0x80000000u;

    std::memcpy(header, &request, sizeof(KB_HEADER));
    const unsigned char payload[16] = {0xDE,0xAD,0xBE,0xEF,1,2,3,4,5,6,7,8,9,10,11,12};
    std::memcpy(data, payload, sizeof(payload));

    /* Driver-side view sees the same fields. */
    KB_CHECK(header->magic == KERNBRIDGE_PROTOCOL_MAGIC);
    KB_CHECK(header->cmd == KbDrvCmdWriteMemory);
    KB_CHECK(header->p0 == 4242);
    KB_CHECK(header->p1 == 0x140001000ull);
    KB_CHECK(header->p2 == 16);
    KB_CHECK(header->status == 0x80000000u);
    KB_CHECK(std::memcmp(data, payload, sizeof(payload)) == 0);

    /* Worker writes a reply into the same header; client reads it back. */
    header->status = 0;         // STATUS_SUCCESS
    header->out_size = 4;
    std::memcpy(data, "\x01\x02\x03\x04", 4);

    KB_HEADER reply{};
    std::memcpy(&reply, header, sizeof(KB_HEADER));
    KB_CHECK(reply.status == 0);
    KB_CHECK(reply.out_size == 4);
    unsigned char out[4] = {};
    std::memcpy(out, data, reply.out_size);
    KB_CHECK(out[0] == 1 && out[3] == 4);

    /* Data region never overlaps the header. */
    KB_CHECK(reinterpret_cast<unsigned char*>(header) + sizeof(KB_HEADER) <= data);

    std::puts("test_transport_mock: PASS");
    return 0;
}
