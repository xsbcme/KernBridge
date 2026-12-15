#include <kernbridge/protocol.h>
#include "kb_check.hpp"
#include <cstddef>
int main()
{
    static_assert(offsetof(KERNBRIDGE_VERSION_INFO, magic) == 0);
    static_assert(offsetof(KERNBRIDGE_VERSION_INFO, version) == 4);
    static_assert(offsetof(KERNBRIDGE_VERSION_INFO, capabilities) == 8);
    static_assert(offsetof(KERNBRIDGE_PING, nonce) == 0);
    const KERNBRIDGE_VERSION_INFO info{KERNBRIDGE_PROTOCOL_MAGIC, KERNBRIDGE_PROTOCOL_VERSION,
        static_cast<uint16_t>(sizeof(KERNBRIDGE_VERSION_INFO)), 0, 0};
    KB_CHECK(info.magic == KERNBRIDGE_PROTOCOL_MAGIC);
    KB_CHECK(info.version == 1);
    KB_CHECK(info.structure_size == sizeof(info));
    return 0;
}

