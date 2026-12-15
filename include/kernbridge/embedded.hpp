#pragma once
#include <cstddef>

namespace kernbridge {
namespace embedded {

/* Bytes of the single merged KernBridge.sys, compiled into this library. */
const unsigned char* DriverImage();
size_t DriverImageSize();

/* Bytes of the self-contained kdmapper loader (km.exe with its vulnerable
   driver resource). Compiled into this library so the consumer ships nothing
   but its own executable. */
const unsigned char* LoaderImage();
size_t LoaderImageSize();

/* sha256(driver || loader), for build reproducibility checks. */
const char* ImageDigest();

}  // namespace embedded
}  // namespace kernbridge
