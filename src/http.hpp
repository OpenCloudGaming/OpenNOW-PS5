// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "gfn.hpp"
#include <atomic>
#include <curl/curl.h>
namespace opennow {
class Http {
public:
    std::atomic_bool cancelled{false};
    Http() noexcept;
    ~Http();
    bool ready() const noexcept { return buffer_ != nullptr; }
    static Response request(void*, const char*, const char*, const char*, const char*, const char*) noexcept;
    // Same transport, but CloudMatch /v2/ calls carry the native Windows classic-streamer identity
    // (upstream OpenNOW cloudmatch_headers) instead of the browser/WebRTC one. Used only by the opt-in classic probe.
    static Response requestNative(void*, const char*, const char*, const char*, const char*, const char*) noexcept;
    static bool allowCloudEndpoint(void*,const char*) noexcept;
    static bool resolves(void*,const char* host) noexcept;
private:
    static constexpr std::size_t limit = 2 * 1024 * 1024;
    char* buffer_ = nullptr;
    std::size_t size_ = 0;
    char error_[CURL_ERROR_SIZE]{};
    char cloudOrigins_[64][272]{};
    unsigned cloudOriginCount_=0;
    bool nativeIdentity_=false;
    static std::size_t write(char*,std::size_t,std::size_t,void*) noexcept;
    static int progress(void*,curl_off_t,curl_off_t,curl_off_t,curl_off_t) noexcept;
};
}
