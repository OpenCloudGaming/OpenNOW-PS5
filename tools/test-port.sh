#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build/host-tests
${CC:-cc} -std=c11 -O1 -g -c src/platform/app_paths.c -o build/host-tests/app-paths.o
${CC:-cc} -std=c11 -O1 -g -fsanitize=address,undefined -c src/vendor/cJSON.c -o build/host-tests/cJSON.o
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -Isrc tests/gfn_test.cpp src/gfn.cpp build/host-tests/cJSON.o -pthread -o build/host-tests/gfn-test
build/host-tests/gfn-test
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -Isrc tests/gfn_persistence_test.cpp src/gfn.cpp build/host-tests/cJSON.o -pthread -o build/host-tests/gfn-persistence-test
build/host-tests/gfn-persistence-test
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -Isrc tests/gfn_async_test.cpp src/gfn.cpp build/host-tests/cJSON.o -pthread -o build/host-tests/gfn-async-test
build/host-tests/gfn-async-test
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -Isrc tests/http_test.cpp src/http.cpp -lcurl build/host-tests/app-paths.o -o build/host-tests/http-test
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -Isrc tests/report_test.cpp src/report.cpp build/host-tests/cJSON.o -lcurl -o build/host-tests/report-test
build/host-tests/report-test
python3 -I server/reports/test_app.py
build/host-tests/http-test
bash tools/test-app-storage.sh
bash tools/test-forwarder.sh

${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -Isrc tests/random_test.cpp src/random.cpp -o build/host-tests/random-test
build/host-tests/random-test

python3 tests/socket_test.py

${CC:-cc} -Wall -Wextra -Werror -fsanitize=address,undefined tests/inet_pton_test.c src/platform/inet_pton.c -o build/host-tests/inet-pton-test
build/host-tests/inet-pton-test

${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc tests/cloud_test.cpp tests/host_entropy.cpp src/random.cpp src/cloud.cpp src/gfn.cpp build/host-tests/cJSON.o -pthread -o build/host-tests/cloud-test

${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc tests/catalog_search_test.cpp -o build/host-tests/catalog-search-test
build/host-tests/catalog-search-test
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -Isrc tests/stream_input_test.cpp -o build/host-tests/stream-input-test
build/host-tests/stream-input-test
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -Isrc tests/rumble_output_test.cpp -o build/host-tests/rumble-output-test
build/host-tests/rumble-output-test
${CC:-cc} -O1 -g -fsanitize=address,undefined -c src/vendor/qrcodegen.c -o build/host-tests/qrcode.o
link_flags=(-Wl,--gc-sections)
if [[ $(uname -s) == Darwin ]]; then link_flags=(-Wl,-dead_strip); fi
${CXX:-c++} -std=c++20 -O1 -g -fsanitize=address,undefined -ffunction-sections -fdata-sections -DOPENNOW_HOST_PREVIEW -Isrc "${link_flags[@]}" tests/main_ui_test.cpp tests/host_entropy.cpp src/random.cpp src/demo_renderer.cpp src/ui/font.cpp src/ui/tv_ui.cpp src/ui/artwork.cpp src/cloud.cpp src/gfn.cpp build/host-tests/cJSON.o build/host-tests/qrcode.o -pthread build/host-tests/app-paths.o -o build/host-tests/main-ui-test
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc tests/settings_file_test.cpp -o build/host-tests/settings-file-test
build/host-tests/settings-file-test
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -Isrc tests/session_file_test.cpp -o build/host-tests/session-file-test
build/host-tests/session-file-test
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -DOPENNOW_PS5=1 -Isrc tests/session_file_test.cpp -o build/host-tests/session-file-native-test
build/host-tests/session-file-native-test
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -Isrc tests/artwork_disk_test.cpp -o build/host-tests/artwork-disk-test
build/host-tests/artwork-disk-test
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -DOPENNOW_PS5=1 -Isrc tests/artwork_disk_test.cpp -o build/host-tests/artwork-disk-native-test
build/host-tests/artwork-disk-native-test
${CXX:-c++} -std=c++20 -O1 -g -fsanitize=address,undefined -DOPENNOW_HOST_PREVIEW -Isrc -c src/demo_renderer.cpp -o build/host-tests/artwork-renderer.o
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -DOPENNOW_HOST_PREVIEW -Isrc tests/artwork_test.cpp tests/host_entropy.cpp src/random.cpp src/ui/artwork.cpp src/cloud.cpp src/gfn.cpp build/host-tests/artwork-renderer.o build/host-tests/cJSON.o -pthread -o build/host-tests/artwork-test
build/host-tests/artwork-test
build/host-tests/main-ui-test
build/host-tests/cloud-test

${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -Isrc tests/stream_settings_test.cpp -o build/host-tests/stream-settings-test
build/host-tests/stream-settings-test
${CXX:-c++} -std=c++20 -O1 -g -fsanitize=address,undefined -ffunction-sections -fdata-sections -Isrc -Itests/stubs "${link_flags[@]}" tests/gpu_viewport_test.cpp -o build/host-tests/gpu-viewport-test
build/host-tests/gpu-viewport-test
python3 tests/gpu_shader_test.py

${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc tests/nvst_sdp_test.cpp src/stream/nvst_sdp.cpp src/stream/sdp.cpp -o build/host-tests/nvst-sdp-test
build/host-tests/nvst-sdp-test
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -Wno-misleading-indentation -O1 -g -fsanitize=address,undefined -Isrc -Ivendor/libpeer/src tests/stream_lifecycle_test.cpp src/stream/stream.cpp src/stream/sdp.cpp src/stream/nvst_sdp.cpp src/stream/audio_receiver.cpp build/host-tests/cJSON.o -lopus -pthread build/host-tests/app-paths.o -o build/host-tests/stream-lifecycle-test
build/host-tests/stream-lifecycle-test
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc/stream tests/websocket_write_queue_test.cpp -o build/host-tests/websocket-queue-test
build/host-tests/websocket-queue-test
bash tools/test-websocket.sh
bash tools/test-classic-media.sh
# libpeer's data-channel stream table, without usrsctp; mbedtls headers come from the stream
# sources test-websocket.sh just set up.
${CC:-cc} -std=c11 -D_DEFAULT_SOURCE -DLOG_LEVEL=-1 -DCONFIG_USE_USRSCTP=0 -fsanitize=address,undefined -ffunction-sections -fdata-sections \
    -I.deps/stream-sources/mbedtls/include -Ivendor/libpeer/src tests/sctp_channel_state_test.c vendor/libpeer/src/sctp.c "${link_flags[@]}" -o build/host-tests/sctp-channel-state-test
build/host-tests/sctp-channel-state-test

${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc tests/audio_rtp_utils_test.cpp -o build/host-tests/audio-rtp-test
build/host-tests/audio-rtp-test
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -Isrc tests/audio_receiver_test.cpp src/stream/audio_receiver.cpp -lopus -pthread -o build/host-tests/audio-receiver-test
build/host-tests/audio-receiver-test
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -Isrc tests/audio_output_test.cpp -pthread -o build/host-tests/audio-output-test
build/host-tests/audio-output-test
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -Isrc tests/audio_negotiation_test.cpp src/stream/sdp.cpp src/stream/nvst_sdp.cpp -o build/host-tests/audio-negotiation-test
build/host-tests/audio-negotiation-test
${CC:-cc} -std=c11 -D_DEFAULT_SOURCE -DLOG_LEVEL=-1 -O1 -g -fsanitize=address,undefined -ffunction-sections -fdata-sections -Ivendor/libpeer/src tests/peer_audio_routing_test.c vendor/libpeer/src/rtp.c "${link_flags[@]}" -o build/host-tests/peer-audio-routing-test
build/host-tests/peer-audio-routing-test
${CC:-cc} -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -Ivendor/libpeer/src tests/rtp_layout_test.c -o build/host-tests/rtp-layout-test
build/host-tests/rtp-layout-test
for test in rtp_h264_assembly_test rtp_hevc_assembly_test rtp_reorder_test; do
 ${CC:-cc} -std=c11 -D_DEFAULT_SOURCE -DLOG_LEVEL=-1 -fsanitize=address,undefined -Ivendor/libpeer/src "tests/$test.c" vendor/libpeer/src/rtp.c -o "build/host-tests/$test"
 "build/host-tests/$test"
done
${CC:-cc} -std=c11 -D_DEFAULT_SOURCE -DOPENNOW_PS5=1 -DLOG_LEVEL=-1 -fsanitize=address,undefined -Ivendor/libpeer/src tests/rtp_arena_test.c vendor/libpeer/src/rtp.c -o build/host-tests/rtp-arena-test
build/host-tests/rtp-arena-test
if [[ $(uname -s) == Darwin ]]; then
 ${CC:-cc} -std=c11 -D_DARWIN_C_SOURCE -fsanitize=address,undefined tests/app_heap_test.c -o build/host-tests/app-heap-test
 build/host-tests/app-heap-test
fi

${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc tests/video_recovery_test.cpp -o build/host-tests/video-recovery-test
build/host-tests/video-recovery-test

${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc tests/hardware_video_contract_test.cpp -o build/host-tests/hardware-video-contract-test
build/host-tests/hardware-video-contract-test
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc tests/hardware_decoder_test.cpp src/stream/native/hardware_decoder.cpp -o build/host-tests/hardware-decoder-test
build/host-tests/hardware-decoder-test

${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc tests/hevc_headers_test.cpp -o build/host-tests/hevc-headers-test
build/host-tests/hevc-headers-test

${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc tests/mp4_test.cpp src/ad/mp4.cpp -o build/host-tests/mp4-test
build/host-tests/mp4-test
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc tests/media_test.cpp src/ad/media.cpp src/ad/mp4.cpp -o build/host-tests/media-test
build/host-tests/media-test

for test in nvst_qos_test video_capture_test compressed_queue_test surface_fingerprint_test; do
 ${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc "tests/$test.cpp" -o "build/host-tests/$test"
 "build/host-tests/$test"
done

# Repository scripts end to end (dry runs, no network). The tools need bash 4 or later, which
# macOS does not ship; the two toolchain tests skip without the PS5 toolchain or Ninja.
if bash -c 'exit $(( BASH_VERSINFO[0] < 4 ))'; then
 python3 -m unittest tests/test_tools.py tests/test_executable_writer.py tests/test_incremental_build.py
else
 printf 'Skipping tests/test_tools.py: bash 4 or later is required\n'
fi
