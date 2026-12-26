// SPDX-License-Identifier: GPL-3.0-or-later
// Opt-in "classic streamer" probe (piste 2, see docs/CLASSIC_STREAMER.md).
// Allocates one CloudMatch session with the upstream OpenNOW native Windows identity
// (nv-client-streamer NVIDIA-CLASSIC, streamerVersion "14", secureRTSPSupported true,
// no GSStreamerType=WebRTC), logs what the server grants (monitorSettings,
// negotiatedStreamProfile, finalizedStreamingFeatures, connectionInfo), then deletes the
// session so no seat is retained. Level 3 (classic_stream.hpp) also streams video for a bounded
// time between DESCRIBE and the TEARDOWN/DELETE.
#pragma once
#include "classic_stream.hpp"
#include "cloud.hpp"
#include "gfn.hpp"
#include "language.hpp"
#include "stream/stream_settings.hpp"
#include <cstddef>
#include <string>
struct cJSON;
namespace opennow::classic {
// Shape of an HDR CloudMatch request (docs/CLASSIC_STREAMER.md section 9). upstream: OpenNOW's
// native body (sdrHdrMode 1, displayData, clientDisplayHdrCapabilities null). capabilities: adds
// the display capability object and the HDR colour-space feature the Electron client sends (what
// run() sends; HDR itself is decided by the RTSP ANNOUNCE).
enum class HdrRequest : unsigned char {upstream,capabilities};
const char* hdrRequestName(HdrRequest) noexcept;
struct ProbeTarget {
    int width=3840,height=2160,fps=120,bitrateKbps=100000;
    bool hdr=true,tenBit=true;
    bool hevcHint=false; // requestedStreamingFeatures.codec=2 (not in upstream's native body)
    bool h264=false;     // stream attempt: announce H.264 (bitStreamFormat 0, 8-bit) instead of HEVC
    bool rtcpOnSctp=false; // stream attempt: keep the server's rtcpOnSctp (RR then needs the SCTP bundle)
    bool stream=false;   // run the level-3 stream attempt (marker word "stream")
    bool play=false;     // playable session (marker word "play"): stream until the user quits, with audio and input
    unsigned audioChannels=2; // 6/8: surroundAudioInfo + requestedAudioFormat as the WebRTC request asks
    HdrRequest hdrRequest=HdrRequest::upstream; // createBody shape when hdr; run() always sends capabilities
    // enablePersistingInGameSettings: as the WebRTC request, the user's "keep game settings"
    // combined with the title's support (the launcher sets it; probes keep upstream's true).
    bool persistGameSettings=true;
    char gameLanguage[gameLanguageSize]{};
};
// Parses the optional marker-file text: "3840x2160@120", optionally followed by
// any of "sdr" (no HDR, 10-bit kept), "8bit" (no HDR, 8-bit), "hdr", "hevc" (codec hint),
// "stream" (level-3 stream attempt), "play" (level-4 playable session, implies "stream"),
// "h264" (its codec) and "rtcpsctp" (keep the server's rtcpOnSctp).
// Empty text keeps the defaults.
bool parseTarget(const char* text,ProbeTarget& target) noexcept;
// Upstream build_create_body (native/opennow-core/src/cloudmatch.rs) field for field.
std::string createBody(const ProbeTarget& target,int appId,const char* title,bool accountLinked,
                       const char* device,const char* subSession);
using Note=void(*)(void*,const char*);
using Sleep=void(*)(void*,unsigned milliseconds);
// The seat's dynamic range in one CloudMatch session object: 1 HDR, 0 SDR, -1 not reported.
// The server's own answers first (session sdrHdrMode, monitorSettings[0], the request echo's
// sdrHdrMode, negotiatedStreamProfile.enableHdr); the echoed client monitor (our own request,
// upstream's accepted_hdr_mode fallback) is not evidence and is ignored.
int seatHdr(const cJSON* session) noexcept;
struct Result {
    bool allocated=false,ready=false,released=false,conflict=false,userQuit=false,serverEnded=false;
    // CloudMatch refused the create with ENTITLEMENT_FAILURE_STATUS (statusCode 18): the account is not
    // entitled to this store version, so retrying or another engine fails the same way.
    bool notEntitled=false;
    int status=-1,width=0,height=0,fps=0,bitDepth=-1,hdr=-1;
    int rtspOptions=-1,rtspDescribe=-1; // RTSP status codes, -1 when not reached.
    int rtspSetup=-1,rtspAnnounce=-1,rtspPlay=-1;
    unsigned long long frames=0,keyframes=0;double streamFps=0;unsigned decoded=0,presented=0;
    char bundleIp[64]{};int bundlePort=0; // CloudMatch usage 17 with an IP literal
    char mediaIp[160]{};int mediaPort=0;  // first usage 2/17 connection
    char codec[16]{};
    char rtsps[256]{};
    char message[192]{};
    // HDR: asked for, the request shape the kept seat was created with, and the seat's answer
    // (seatHdr of the create response and of the last poll).
    bool hdrRequested=false;HdrRequest hdrShape=HdrRequest::upstream;int hdrEcho=-1;
    bool hdrAnnounced=false; // ANNOUNCE carried dynamicRangeMode:1
    int hdrPresented=-1;     // last presented picture: 1 HDR10, 0 SDR, -1 none
    // Short, user-readable cause when the session did not start or ended (empty on user quit).
    char reason[128]{};
    // True once a video frame was assembled (probe diagnostics).
    bool firstFrame() const noexcept {return frames>0;}
    // True once the decoder presented a picture: launch routing (HDR retry, WebRTC fallback,
    // "stream ended") goes by what the user saw, not by assembled frames.
    bool pictureShown() const noexcept {return presented>0;}
    // The seat may still be held: no replacement session may start (it would conflict).
    bool seatHeld() const noexcept {return allocated&&!released;}
};
// Production launch: the classic target for the chosen stream settings. False (with a short
// reason) when the classic engine cannot honour them, so Auto goes straight to WebRTC. Auto also
// skips classic for Alliance partners: a failed classic attempt costs the seat its queue position.
bool targetFor(const StreamSettings& settings,ProbeTarget& target,const char*& reason,bool alliance=false) noexcept;
// Text WebSocket carrying NVST RTSP (milestone 2). The PS5 build wires WebSocketClient.
struct RtspChannel {
    void* context=nullptr;
    // Connects to wss://host:port/rtsp with the x-nv-sessionid upgrade header.
    bool (*open)(void*,const char* url,const char* sessionId,char* error,std::size_t errorSize)=nullptr;
    bool (*send)(void*,const std::string& text)=nullptr;
    // Appends what arrives within timeoutMs; false when the channel failed or closed.
    bool (*receive)(void*,std::string& buffer,unsigned timeoutMs)=nullptr;
    void (*close)(void*)=nullptr;
    // Optional WebSocket ping (upstream keeps the RTSPS channel alive with one every 2 s).
    bool (*ping)(void*)=nullptr;
};
// Launch stage for the "Starting your session" screen (the same steps as the WebRTC path):
// waiting for a rig (queue position or setup step 1), setting it up, then connecting the stream.
enum class Stage {waiting,setup,connecting};
// CloudMatch poll fields read the same way as Cloud::poll: position > 0 or -1, setup step 0..6 or -1.
struct SeatProgress {Stage stage=Stage::setup;int queuePosition=-1,setupStep=-1;};
SeatProgress seatProgress(const cJSON* session);
struct Environment {
    Request request=nullptr;void* context=nullptr;
    TrustEndpoint trust=nullptr;
    Note note=nullptr;void* noteContext=nullptr;
    Sleep sleep=nullptr;void* sleepContext=nullptr;
    unsigned maxPolls=60,pollIntervalMs=2000;
    // When set and the seat becomes ready: OPTIONS, DESCRIBE (logged without secrets), TEARDOWN.
    RtspChannel rtsp{};
    unsigned rtspTimeoutMs=10000;
    // 3: after DESCRIBE, SETUP/ANNOUNCE/PLAY and receive video for streamMs (milestones 3-4).
    // 4: playable session: streamMs 0 (until the user quits or the seat ends it), session hooks.
    unsigned level=2;unsigned streamMs=75000,stallMs=5000;
    stream::Udp udp{};stream::Sink sink{};stream::Session session{};stream::Clock clock=nullptr;void* clockContext=nullptr;
    // Optional: true when the user gave up (checked between seat polls and while streaming).
    bool (*cancelled)(void*)=nullptr;void* cancelContext=nullptr;
    // Optional: a short status line for the UI ("queue position 12").
    void (*progress)(void*,const char*)=nullptr;void* progressContext=nullptr;
    // Optional, same context as progress: the launch stage, on each seat poll that is not ready
    // and once when the seat is ready (connecting: RTSP, ICE, DTLS, PLAY until the first picture).
    void (*stage)(void*,const SeatProgress&)=nullptr;
    // Optional: as soon as CloudMatch accepts the create, and again once the seat is ready, before RTSP
    // (the launcher records it in session.bin, so a crash or kill leaves a resumable seat, queued or
    // not). Never for a refused create. The session ID is never logged.
    void (*seatRecord)(void*,const char* sessionId)=nullptr;void* seatContext=nullptr;
    // Optional: the streaming server ("host:port" of the RTSPS endpoint) once the seat offers it (UI only).
    void (*server)(void*,const char* address)=nullptr;void* serverContext=nullptr;
    // Debug builds (OPENNOW_CLASSIC_DEBUG): the DESCRIBE attribute dump and per-packet traces.
    bool verbose=false;
};
// Logs the granted profile and connection descriptors of one CloudMatch session object.
// Never logs the session ID, tokens or query strings.
void describe(const cJSON* session,const Note note,void* context);
Result run(const Environment& env,const char* allocationBase,const char* keyboardLayout,
           const char* jwt,const char* device,const Game& game,const ProbeTarget& target);
// An existing classic seat with no RESUME sent (tests and debug probes; production uses the overload below):
// no create, poll it on controlBase until ready, then the same RTSP/stream path and release as run().
Result resume(const Environment& env,const char* controlBase,const char* jwt,const char* device,
              const char* sessionId,const ProbeTarget& target);
// Production resume after a restart: logs the seat before, sends RESUME (action 2) with the full
// native create body (not to a seat still queued or being set up), then polls until ready with an
// RTSPS endpoint (bounded) and streams as run().
Result resume(const Environment& env,const char* controlBase,const char* keyboardLayout,const char* jwt,const char* device,
              const char* sessionId,const Game& game,const ProbeTarget& target);
}
