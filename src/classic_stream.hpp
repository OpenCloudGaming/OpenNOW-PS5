// SPDX-License-Identifier: GPL-3.0-or-later
// Piste 2 milestones 3-4 (docs/CLASSIC_STREAMER.md): after DESCRIBE, SETUP the Mjolnir video
// stream, ANNOUNCE (upstream build_announce), PLAY, then receive, decrypt and assemble video
// on the dedicated UDP socket for a bounded time, feeding complete access units to a sink.
// The bundle runs ICE (controlling) and a DTLS client (classic_dtls) that must connect before
// PLAY, as upstream waits for it. After DTLS an SCTP association (classic_sctp) carries
// upstream's six data channels: control keepalive, input activation, RFI/IDR loss recovery,
// frame ACKs and QoS reports (classic_control). No audio, input, FEC repair or NACK yet.
// Receiver reports go over SRTCP on the video socket, so the ANNOUNCE asks rtcpOnSctp:0
// unless told to keep the server's value.
#pragma once
#include "classic_rtsp.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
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
struct SinkStats {unsigned decoded=0,presented=0,dropped=0,idr=0,queueDepth=0,queuePeak=0,queueDrops=0,recoveryResets=0,decodeCalls=0;int error=0,width=0,height=0;};
// Decoder/presenter for assembled Annex-B access units (the PS5 build wires Media).
struct Sink {
    void* context=nullptr;
    bool (*start)(void*,bool hevc,unsigned width,unsigned height,unsigned fps)=nullptr;
    bool (*frame)(void*,const std::uint8_t*,std::size_t,bool keyframe)=nullptr;
    void (*stats)(void*,SinkStats&)=nullptr;
    void (*stop)(void*)=nullptr;
};
struct Config {
    unsigned width=3840,height=2160,fps=120,bitrateKbps=100000,bitDepth=10;
    bool hevc=true;
    bool keepServerRtcpOnSctp=false; // announce the DESCRIBE value (needs the SCTP bundle for RR)
    unsigned streamMs=75000,startupMs=20000,stallMs=5000;
    std::string bundleIp;std::uint16_t bundlePort=0; // CloudMatch usage 17 (IP literal)
    std::string mediaIp;std::uint16_t mediaPort=0;   // CloudMatch usage 2/17 fallback
};
struct Outcome {
    int setup=-1,announce=-1,play=-1;
    unsigned long long datagrams=0,decrypted=0,decryptFailed=0,stunOk=0,frames=0,keyframes=0,bytes=0;
    double fps=0;unsigned width=0,height=0;
    SinkStats sink{};
    char message[192]{};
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
    Udp udp;Sink sink;Clock clock=nullptr;void* clockContext=nullptr;
    Note note=nullptr;void* noteContext=nullptr;
};
// Runs SETUP/ANNOUNCE/PLAY and the bounded receive loop. The caller sends TEARDOWN and
// releases the CloudMatch seat on every path.
Outcome run(const Context&,const std::string& describe,const Config&);
}
