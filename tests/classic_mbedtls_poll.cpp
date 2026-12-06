// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for the PS5 build's mbedtls entropy hook (src/stream/stream.cpp), for the
// classic DTLS tests linked against the full mbedtls library.
#include "random.hpp"
#include <cstddef>
extern "C" int mbedtls_hardware_poll(void*,unsigned char* out,std::size_t size,std::size_t* used) {
    *used=0;if(!opennow::randomBytes(out,size))return -1;*used=size;return 0;
}
