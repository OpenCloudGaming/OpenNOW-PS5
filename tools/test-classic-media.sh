#!/usr/bin/env bash
# Piste 2 classic probe/RTSP/stream tests and the NVST media pieces (SRTP-GCM, SRTCP, STUN,
# ANNOUNCE, frame assembly), linked against the
# same mbedtls sources the PS5 build links.
set -euo pipefail
cd "$(dirname "$0")/.."
bash tools/setup-stream-sources.sh
source=.deps/stream-sources/mbedtls
out=build/host-tests/classic-crypto
mkdir -p "$out"
flags=(-O1 -g -fsanitize=address,undefined)
for name in aes aesni aesce gcm cipher cipher_wrap md sha1 sha256 sha512 md5 ripemd160 platform_util platform constant_time bignum bignum_core \
            camellia aria des chacha20 chachapoly poly1305 ccm nist_kw cmac; do
    [[ -f "$source/library/$name.c" ]] || continue
    ${CC:-cc} -std=c11 "${flags[@]}" -I"$source/include" -I"$source/library" -c "$source/library/$name.c" -o "$out/$name.o"
done
rm -f "$out/libcrypto-subset.a"
ar rcs "$out/libcrypto-subset.a" "$out"/*.o
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror "${flags[@]}" -Isrc -I"$source/include" tests/classic_media_test.cpp src/classic_media.cpp \
    "$out/libcrypto-subset.a" -o build/host-tests/classic-media-test
${CC:-cc} -std=c11 "${flags[@]}" -c src/vendor/cJSON.c -o "$out/cJSON.o"
classic=(tests/host_entropy.cpp src/random.cpp src/classic_probe.cpp src/classic_rtsp.cpp src/classic_stream.cpp src/classic_media.cpp "$out/cJSON.o" "$out/libcrypto-subset.a")
for name in classic_probe classic_rtsp classic_stream; do
    ${CXX:-c++} -std=c++20 -Wall -Wextra -Werror "${flags[@]}" -Isrc -I"$source/include" "tests/${name}_test.cpp" "${classic[@]}" -pthread -o "build/host-tests/$name-test"
    "build/host-tests/$name-test"
done
build/host-tests/classic-media-test
${CC:-cc} -std=c11 "${flags[@]}" -c src/vendor/cJSON.c -o "$out/cJSON.o"
classic=(tests/host_entropy.cpp src/random.cpp src/classic_probe.cpp src/classic_rtsp.cpp src/classic_stream.cpp src/classic_media.cpp "$out/cJSON.o" "$out/libcrypto-subset.a")
for name in classic_probe classic_rtsp classic_stream; do
    ${CXX:-c++} -std=c++20 -Wall -Wextra -Werror "${flags[@]}" -Isrc -I"$source/include" "tests/${name}_test.cpp" "${classic[@]}" -pthread -o "build/host-tests/$name-test"
    "build/host-tests/$name-test"
done
