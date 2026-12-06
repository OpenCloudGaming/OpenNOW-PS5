#!/usr/bin/env bash
# Piste 2 classic probe/RTSP/stream tests and the NVST media pieces (SRTP-GCM, SRTCP, STUN,
# ANNOUNCE, frame assembly, bundle DTLS), linked against the same mbedtls sources the PS5
# build links.
set -euo pipefail
cd "$(dirname "$0")/.."
bash tools/setup-stream-sources.sh
source=.deps/stream-sources/mbedtls
out=build/host-tests/classic-crypto
mkdir -p "$out"
flags=(-O1 -g -fsanitize=address,undefined "-DMBEDTLS_USER_CONFIG_FILE=\"$PWD/tests/classic_mbedtls_host_config.h\"")
# The whole mbedtls library (TLS/DTLS, X.509 writing, ECP): the linker keeps what is used.
# A scratch copy gets the generated sources (error.c, ssl_debug_helpers_generated.c) that the
# CMake build would produce, so the shared source tree stays untouched.
rm -rf "$out" && mkdir -p "$out"
cp -a "$source" "$out/mbedtls"
(cd "$out/mbedtls" && perl scripts/generate_errors.pl >/dev/null && python3 scripts/generate_ssl_debug_helpers.py --mbedtls-root . library >/dev/null)
for file in "$out"/mbedtls/library/*.c; do
    ${CC:-cc} -std=c11 "${flags[@]}" -I"$out/mbedtls/include" -I"$out/mbedtls/library" -c "$file" -o "$out/$(basename "$file" .c).o"
done
ar rcs "$out/libmbedtls-host.a" "$out"/*.o
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror "${flags[@]}" -Isrc -I"$source/include" tests/classic_media_test.cpp src/classic_media.cpp \
    "$out/libmbedtls-host.a" -o build/host-tests/classic-media-test
build/host-tests/classic-media-test
for name in classic_sctp classic_control; do
    ${CXX:-c++} -std=c++20 -Wall -Wextra -Werror "${flags[@]}" -Isrc "tests/${name}_test.cpp" "src/${name}.cpp" -o "build/host-tests/${name}-test"
    "build/host-tests/${name}-test"
done
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror "${flags[@]}" -Isrc tests/classic_input_test.cpp src/classic_input.cpp src/classic_control.cpp -o build/host-tests/classic-input-test
build/host-tests/classic-input-test
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror "${flags[@]}" -Isrc -I"$source/include" tests/classic_audio_test.cpp src/classic_audio.cpp src/classic_media.cpp src/classic_dtls.cpp \
    src/random.cpp tests/host_entropy.cpp tests/classic_mbedtls_poll.cpp "$out/libmbedtls-host.a" -pthread -o build/host-tests/classic-audio-test
build/host-tests/classic-audio-test
${CC:-cc} -std=c11 "${flags[@]}" -c src/vendor/cJSON.c -o build/host-tests/classic-cJSON.o
classic=(tests/host_entropy.cpp src/random.cpp src/classic_probe.cpp src/classic_rtsp.cpp src/classic_stream.cpp src/classic_media.cpp src/classic_dtls.cpp src/classic_sctp.cpp src/classic_control.cpp src/classic_input.cpp src/classic_audio.cpp tests/classic_mbedtls_poll.cpp
         build/host-tests/classic-cJSON.o "$out/libmbedtls-host.a")
for name in classic_probe classic_rtsp classic_stream; do
    ${CXX:-c++} -std=c++20 -Wall -Wextra -Werror "${flags[@]}" -Isrc -I"$source/include" "tests/${name}_test.cpp" "${classic[@]}" -pthread -o "build/host-tests/$name-test"
    "build/host-tests/$name-test"
done
