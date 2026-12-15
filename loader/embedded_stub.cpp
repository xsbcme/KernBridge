#include <kernbridge/embedded.hpp>

namespace kernbridge {
namespace embedded {

const unsigned char* DriverImage() { return nullptr; }
size_t DriverImageSize() { return 0; }
const unsigned char* LoaderImage() { return nullptr; }
size_t LoaderImageSize() { return 0; }
const char* ImageDigest() { return ""; }

}  // namespace embedded
}  // namespace kernbridge
