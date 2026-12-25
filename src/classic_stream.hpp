// SPDX-License-Identifier: GPL-3.0-or-later
// Piste 2 milestones 3-5 (docs/CLASSIC_STREAMER.md): after DESCRIBE, SETUP the Mjolnir video
// stream, ANNOUNCE (upstream build_announce), PLAY, then receive, decrypt and assemble video
// on the dedicated UDP socket, feeding complete access units to a sink.
// The bundle runs ICE (controlling) and a DTLS client (classic_dtls) that must connect before
// PLAY, as upstream waits for it. After DTLS an SCTP association (classic_sctp) carries
// upstream's six data channels: control keepalive, input activation, RFI/IDR loss recovery,
// frame ACKs and QoS reports (classic_control), and input (classic_input). Audio arrives on
// the bundle as DTLS-SRTP Opus (classic_audio) and goes to the sink. Without Session hooks the
// attempt is the bounded probe; with them it is a playable session that ends when the user
// quits, the server ends it or the video stops. Lost video data shards are repaired from the
// Cauchy Reed-Solomon parity (FrameAssembler); what FEC cannot rebuild is asked again with a
// NACK v2 (0x0317) before RFI / IDR (docs/CLASSIC_STREAMER.md section 10).
// Receiver reports go over SRTCP on the video socket, so the ANNOUNCE asks rtcpOnSctp:0
// unless told to keep the server's value.
#pragma once
#include "classic_rtsp.hpp"
#include "classic_sony_hid.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
namespace opennow::classic::stream {
struct Udp {
    void* context=nullptr;
    // Binds 0.0.0.0:port (0 = any) with a large receive buffer; handle or -1.
    int (*open)(void*,std::uint16_t port)=nullptr;
    std::uint16_t (*port)(void*,int handle)=nullptr;
    // Local IPv4 the OS routes toward peerIp (connect + getsockname on a scratch socket).
    bool (*route)(void*,const char* peerIp,char* local,std::size_t size)=nullptr;
    bool (*send)(void*,int handle,const std::uint8_t*,std::size_t,std::uint32_t ip,std::uint16_t port)=nullptr;
    // Bytes received (>0), 0 when nothing arrived within timeoutMs, <0 on a socket error.
    long (*receive)(void*,int handle,std::uint8_t*,std::size_t,std::uint32_t& ip,std::uint16_t& port,unsigned timeoutMs)=nullptr;
    void (*close)(void*,int handle)=nullptr;
    // IPv4 of a host name (public STUN servers for the receive-path check); optional.
    bool (*resolve)(void*,const char* host,std::uint32_t& ip)=nullptr;
};
struct SinkStats {
    unsigned decoded=0,presented=0,dropped=0,idr=0,queueDepth=0,queuePeak=0,queueDrops=0,recoveryResets=0,decodeCalls=0;int error=0,width=0,height=0;
    unsigned audioPackets=0,audioErrors=0,audioSamples=0,audioUnderruns=0,audioConcealed=0,audioChannels=0,audioQueue=0;
    int hdr=-1; // last presented picture: 1 HDR10 (PQ BT.2020), 0 SDR, -1 none yet
};
// Decoder/presenter for assembled Annex-B access units (the PS5 build wires Media).
struct Sink {
    void* context=nullptr;
    // hdr: an HDR10 stream was announced; the decoder must then also take an SDR SPS (the seat decides).
    bool (*start)(void*,bool hevc,bool hdr,unsigned width,unsigned height,unsigned fps)=nullptr;
    bool (*frame)(void*,const std::uint8_t*,std::size_t,bool keyframe)=nullptr;
    void (*stats)(void*,SinkStats&)=nullptr;
    void (*stop)(void*)=nullptr;
    // Optional audio: Opus payload type (and RED, -1 without) and the channel count asked of
    // CloudMatch (2, 6 or 8) once the decoder runs, then RTP packets.
    bool (*audioStart)(void*,int payload,int redPayload,unsigned channels)=nullptr;
    void (*audio)(void*,const std::uint8_t*,std::size_t,std::uint16_t sequence,std::uint8_t payloadType,std::uint32_t timestamp)=nullptr;
};
// Once a second while playing, for the in-stream stats overlay.
struct LiveStats {
    unsigned width=0,height=0,targetFps=0,bitDepth=8;bool hevc=false;
    bool hdrRequested=false;int hdr=-1; // HDR announced; presented picture 1 HDR10, 0 SDR, -1 none yet
    double receivedFps=0,decodedFps=0,presentedFps=0;unsigned kbps=0;
    unsigned long long frames=0,lostFrames=0,fecRepaired=0,rfi=0,idr=0;
    unsigned audioChannels=0;
};
// Playable session hooks (all optional; none set = bounded probe).
struct Session {
    void* context=nullptr;
    // Checked on every pump: true ends the stream ("user quit").
    bool (*stopRequested)(void*)=nullptr;
    // Input activation done and the input channels open (true), or the stream ending (false).
    void (*inputReady)(void*,bool)=nullptr;
    // Renderer input packets (stream/input_wire.hpp, protocol 3) due now, stamped with stampUs
    // (transport clock). final: the stream is ending, release everything that is held.
    void (*collectInput)(void*,std::uint64_t stampUs,bool final,std::vector<std::vector<std::uint8_t>>& packets)=nullptr;
    // Server control records from control_channel_reliable / _partially_reliable (rumble 0x010b, ...).
    void (*control)(void*,const std::uint8_t*,std::size_t)=nullptr;
    void (*stats)(void*,const LiveStats&)=nullptr;
    // Optional Sony DS4 HID synthesis over reliable control channel (activated only when DESCRIBE ri.hidDeviceMask has 0x5).
    void (*sonyMode)(void*,bool active)=nullptr;
    bool (*collectSony)(void*,std::uint64_t stampUs,bool final,sony::Snapshot& out)=nullptr;
    // Motor strengths the seat sent to the attached DS4 (never called without one).
    void (*sonyRumble)(void*,std::uint16_t lowFrequency,std::uint16_t highFrequency)=nullptr;
    bool active() const {return stopRequested||collectInput;}
};
struct Config {
    unsigned width=3840,height=2160,fps=120,bitrateKbps=100000,bitDepth=10,audioChannels=2;
    bool hevc=true;
    bool hdr=false; // ANNOUNCE x-nv-video[0].dynamicRangeMode:1 (HEVC 10-bit only)
    bool keepServerRtcpOnSctp=false; // announce the DESCRIBE value (needs the SCTP bundle for RR)
    unsigned streamMs=75000,startupMs=20000,stallMs=5000; // streamMs 0: until the session ends
    std::string bundleIp;std::uint16_t bundlePort=0; // CloudMatch usage 17 (IP literal)
    std::string mediaIp;std::uint16_t mediaPort=0;   // CloudMatch usage 2/17 fallback
};
struct Outcome {
    int setup=-1,announce=-1,play=-1;
    unsigned long long datagrams=0,decrypted=0,decryptFailed=0,stunOk=0,frames=0,keyframes=0,bytes=0;
    unsigned long long audioPackets=0,inputPackets=0,rumble=0;bool userQuit=false,serverEnded=false;
    double fps=0;unsigned width=0,height=0;
    SinkStats sink{};
    char message[192]{};
    char reason[96]{}; // short, user-readable: why the stream stopped or never started
};
using Note=void(*)(void*,const char*);
using Clock=std::uint64_t(*)(void*); // monotonic microseconds
// One RTSP request on the open channel; false when the channel failed or timed out.
using Exchange=std::function<bool(const char* method,const std::string& uri,const rtsp::Headers&,const std::string& body,rtsp::Response&,unsigned timeoutMs)>;
struct Context {
    Exchange exchange;
    std::function<void()> keepalive; // WebSocket ping + drain, every 2 s while streaming
    // Set by run() while PLAY is in flight; the exchange calls it between short channel polls
    // so the UDP receivers keep running (upstream runs them on their own threads).
    std::function<void()>* idle=nullptr;
    std::string target;rtsp::Headers common;std::string session;
    Udp udp;Sink sink;Session play;Clock clock=nullptr;void* clockContext=nullptr;
    Note note=nullptr;void* noteContext=nullptr;
    bool verbose=false; // per-packet / per-message traces (debug builds)
};
// Runs SETUP/ANNOUNCE/PLAY and the bounded receive loop. The caller sends TEARDOWN and
// releases the CloudMatch seat on every path.
Outcome run(const Context&,const std::string& describe,const Config&);
}
