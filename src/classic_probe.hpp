// SPDX-License-Identifier: GPL-3.0-or-later
// Opt-in "classic streamer" probe (piste 2, see docs/CLASSIC_STREAMER.md).
// Allocates one CloudMatch session with the upstream OpenNOW native Windows identity
// (nv-client-streamer NVIDIA-CLASSIC, streamerVersion "14", secureRTSPSupported true,
// no GSStreamerType=WebRTC), logs what the server grants (monitorSettings,
// negotiatedStreamProfile, finalizedStreamingFeatures, connectionInfo), then deletes the
// session so no seat is retained. It never streams.
#pragma once
#include "cloud.hpp"
#include "gfn.hpp"
#include <cstddef>
#include <string>
struct cJSON;
namespace opennow::classic {
struct ProbeTarget {
    int width=3840,height=2160,fps=120;
    bool hdr=true,tenBit=true;
};
// Parses the optional marker-file text: "3840x2160@120", optionally followed by
// "sdr" (no HDR, 10-bit kept), "8bit" (no HDR, 8-bit) or "hdr". Empty text keeps the defaults.
bool parseTarget(const char* text,ProbeTarget& target) noexcept;
// Upstream build_create_body (native/opennow-core/src/cloudmatch.rs) field for field.
std::string createBody(const ProbeTarget& target,int appId,const char* title,bool accountLinked,
                       const char* device,const char* subSession);
using Note=void(*)(void*,const char*);
using Sleep=void(*)(void*,unsigned milliseconds);
struct Result {
    bool allocated=false,ready=false,released=false,conflict=false;
    int status=-1,width=0,height=0,fps=0,bitDepth=-1,hdr=-1;
    char codec[16]{};
    char message[192]{};
};
struct Environment {
    Request request=nullptr;void* context=nullptr;
    TrustEndpoint trust=nullptr;
    Note note=nullptr;void* noteContext=nullptr;
    Sleep sleep=nullptr;void* sleepContext=nullptr;
    unsigned maxPolls=60,pollIntervalMs=2000;
};
// Logs the granted profile and connection descriptors of one CloudMatch session object.
// Never logs the session ID, tokens or query strings.
void describe(const cJSON* session,const Note note,void* context);
Result run(const Environment& env,const char* allocationBase,const char* keyboardLayout,
           const char* jwt,const char* device,const Game& game,const ProbeTarget& target);
}
