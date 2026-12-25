// SPDX-License-Identifier: GPL-3.0-or-later
// Follows upstream OpenNOW f9f59c83 nvst_rtsp.rs prepare_on_endpoint / setup_video_sweep /
// PreparedNvstRtspSession::finish and nvst.rs run_nvst_video_receiver (see classic_stream.hpp).
// Never logs keys, ICE credentials, ping payloads or the session ID.
#include "classic_stream.hpp"
#include "classic_audio.hpp"
#include "classic_control.hpp"
#include "classic_dtls.hpp"
#include "classic_input.hpp"
#include "classic_media.hpp"
#include "classic_sctp.hpp"
#include "classic_sony_hid.hpp"
#include "random.hpp"
#include <algorithm>
#include <limits>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <optional>
#include <utility>
#include <vector>
// NACK v2 (0x0317) retransmission requests before RFI / IDR (docs/CLASSIC_STREAMER.md
// section 10). Build with -DOPENNOW_CLASSIC_NACK=0 to go back to FEC -> RFI -> IDR only.
#ifndef OPENNOW_CLASSIC_NACK
#define OPENNOW_CLASSIC_NACK 1
#endif
namespace opennow::classic::stream {
namespace m=opennow::classic::media;
namespace sc=opennow::classic::sctp;
namespace ctl=opennow::classic::control;
namespace in=opennow::classic::input;
namespace {
struct Log {
    const Context& c;
    void operator()(const char* format,...) const __attribute__((format(printf,2,3))) {
        if(!c.note)return;
        char line[512];va_list args;va_start(args,format);std::vsnprintf(line,sizeof(line),format,args);va_end(args);c.note(c.noteContext,line);
    }
};
// Per-packet and per-message lines: debug builds only (Context::verbose).
struct Trace {
    const Context& c;
    void operator()(const char* format,...) const __attribute__((format(printf,2,3))) {
        if(!c.note||!c.verbose)return;
        char line[512];va_list args;va_start(args,format);std::vsnprintf(line,sizeof(line),format,args);va_end(args);c.note(c.noteContext,line);
    }
};
bool ipv4(const std::string& text,std::uint32_t& out) {
    unsigned a,b,c,d;char tail;
    if(std::sscanf(text.c_str(),"%u.%u.%u.%u%c",&a,&b,&c,&d,&tail)!=4||a>255||b>255||c>255||d>255)return false;
    out=a<<24|b<<16|c<<8|d;return true;
}
std::string dotted(std::uint32_t ip) {char t[16];std::snprintf(t,sizeof(t),"%u.%u.%u.%u",ip>>24,(ip>>16)&255,(ip>>8)&255,ip&255);return t;}
std::string randomText(std::size_t size) {
    static const char alphabet[]="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    std::string out(size,'a');unsigned char raw[64];
    if(size>sizeof(raw)||!randomBytes(raw,size))return {};
    for(std::size_t i=0;i<size;++i)out[i]=alphabet[raw[i]%62];
    return out;
}
std::string fingerprintText() {
    unsigned char raw[32];if(!randomBytes(raw,sizeof(raw)))return {};
    std::string out;char hex[4];
    for(unsigned i=0;i<32;++i){std::snprintf(hex,sizeof(hex),i?":%02X":"%02X",raw[i]);out+=hex;}
    return out;
}
std::string hexText(const unsigned char* raw,std::size_t size) {
    std::string out;char hex[3];for(std::size_t i=0;i<size;++i){std::snprintf(hex,sizeof(hex),"%02X",raw[i]);out+=hex;}return out;
}
struct Sockets {
    const Udp& udp;const Log& log;int video=-1,bundle=-1;
    Sockets(const Udp& u,const Log& l):udp(u),log(l){}
    ~Sockets(){if(video>=0)udp.close(udp.context,video);if(bundle>=0&&bundle!=video)udp.close(udp.context,bundle);}
    // reserve_nvst_socket_pair: the official useReserved pair 49005/49006 first, then dynamic
    // ports. Upstream's dynamic fallback binds port+1 explicitly, which the PS5 sandbox refuses
    // (EACCES for every explicit port; only port 0 binds). PS5 deviation: bind a pool of
    // ephemeral sockets and keep an adjacent video N / bundle N+1 pair when one shows up
    // (upstream notes some seats rely on that pairing); otherwise keep two independent ports
    // with video below bundle. Both real ports are announced (SETUP X-GS-ClientPort,
    // ANNOUNCE clientBundlePort and candidate) and the server learns the NAT mappings from the
    // NATT/ICE pings; DESCRIBE advertises clientPorts.fallbackDynamic=1.
    static constexpr int poolSize=64;
    bool reserve() {
        video=udp.open(udp.context,49005);
        if(video>=0) {
            bundle=udp.open(udp.context,49006);
            if(bundle>=0){log("CLASSIC-PROBE stream reserved selection=preferred video=49005 bundle=49006");return true;}
            udp.close(udp.context,video);video=-1;
        }
        std::vector<std::pair<std::uint16_t,int>> pool;
        for(int i=0;i<poolSize;++i) {
            const int fd=udp.open(udp.context,0);if(fd<0)break;
            const auto port=udp.port(udp.context,fd);
            if(!port){udp.close(udp.context,fd);continue;}
            pool.emplace_back(port,fd);
            bool adjacent=false;
            for(const auto& other:pool)if(other.first+1==port||port+1==other.first){adjacent=true;break;}
            if(adjacent)break;
        }
        std::sort(pool.begin(),pool.end());
        const char* selection=nullptr;std::size_t vi=0,bi=0;
        for(std::size_t i=0;i+1<pool.size();++i)if(pool[i].first+1==pool[i+1].first){vi=i;bi=i+1;selection="dynamic-adjacent";break;}
        if(!selection&&pool.size()>=2) {
            // Closest pair, video below bundle as in the official N / N+1 layout.
            std::size_t best=0;for(std::size_t i=1;i+1<pool.size();++i)if(pool[i+1].first-pool[i].first<pool[best+1].first-pool[best].first)best=i;
            vi=best;bi=best+1;selection="dynamic-independent";
        }
        if(selection){video=pool[vi].second;bundle=pool[bi].second;}
        for(std::size_t i=0;i<pool.size();++i)if(!selection||(i!=vi&&i!=bi))udp.close(udp.context,pool[i].second);
        if(!selection){log("CLASSIC-PROBE stream reserve failed: %zu ephemeral sockets bound",pool.size());video=bundle=-1;return false;}
        log("CLASSIC-PROBE stream reserved selection=%s video=%u bundle=%u pool=%zu",selection,
            static_cast<unsigned>(pool[vi].first),static_cast<unsigned>(pool[bi].first),pool.size());
        return true;
    }
};
// "32:24 33:61 34:7 39:30 19:8000" (NAL type:bytes, start codes excluded) for the decoder log.
std::string nalSummary(const std::vector<std::uint8_t>& b,bool hevc) {
    std::vector<std::pair<std::size_t,std::size_t>> starts;
    for(std::size_t i=0;i+3<=b.size();++i) {
        if(b[i]||b[i+1])continue;
        if(b[i+2]==1){starts.emplace_back(i,i+3);i+=2;}
        else if(i+3<b.size()&&b[i+2]==0&&b[i+3]==1){starts.emplace_back(i,i+4);i+=3;}
    }
    std::string out;char t[32];
    for(std::size_t k=0;k<starts.size()&&k<12;++k) {
        const auto nal=starts[k].second;const auto end=k+1<starts.size()?starts[k+1].first:b.size();
        if(nal>=b.size())break;
        std::snprintf(t,sizeof(t),"%s%u:%zu",out.empty()?"":" ",hevc?(b[nal]>>1)&63u:b[nal]&31u,end-nal);out+=t;
    }
    if(starts.size()>12)out+=" ...";
    return out.empty()?"no-start-code":out;
}
// RFC 3550 reception statistics for the receiver report.
struct Reception {
    std::uint32_t ssrc=0;std::optional<std::uint64_t> base;std::uint64_t highest=0;std::uint64_t received=0;
    std::uint64_t priorExpected=0,priorReceived=0;
    void record(std::uint32_t s,std::uint64_t index){if(!ssrc)ssrc=s;if(!base)base=index;highest=std::max(highest,index);++received;}
};
}
Outcome run(const Context& c,const std::string& describe,const Config& config) {
    Outcome out;const Log log{c};const Trace trace{c};
#define STOP(...) do{std::snprintf(out.message,sizeof(out.message),__VA_ARGS__);std::snprintf(out.reason,sizeof(out.reason),"%s",out.message);log("CLASSIC-PROBE stream stop: %s",out.message);return out;}while(0)
    if(!c.exchange||!c.udp.open||!c.udp.send||!c.udp.receive||!c.udp.close||!c.udp.port||!c.clock)STOP("stream attempt not wired");
    const auto now=[&]{return c.clock(c.clockContext);};

    // DESCRIBE facts used by SETUP/ANNOUNCE (prepare_on_endpoint).
    const auto control=m::mediaControl(describe,"video");
    if(control.empty())STOP("DESCRIBE has no video control");
    const int describedPing=[&]{const auto v=m::attribute(describe,"general.pingVersion");return v?std::atoi(v->c_str()):6;}();
    auto remoteUfrag=m::attribute(describe,"general.iceUserNameFragmentV2");if(!remoteUfrag)remoteUfrag=m::attribute(describe,"general.iceUsernameFragment");
    auto remotePassword=m::attribute(describe,"general.icePasswordV2");if(!remotePassword)remotePassword=m::attribute(describe,"general.iceUsernamePwd");
    auto remoteFingerprint=m::attribute(describe,"general.dtlsFingerprintV2");if(!remoteFingerprint)remoteFingerprint=m::attribute(describe,"general.dtlsFingerprint");
    const bool disablePlay=m::attribute(describe,"general.disablePlay").value_or("")=="1";
    if(m::attribute(describe,"general.nativeRtcOnBundlePort").value_or("")!="1")STOP("seat needs the retired multi-socket NVST transport (nativeRtcOnBundlePort!=1)");
    const bool describedRtcpOnSctp=m::attribute(describe,"general.rtcpOnSctp").value_or("")=="1";
    const bool describedUnified=m::attribute(describe,"general.enableUnifiedSocket").value_or("")=="1";
    const auto hidDeviceMask=m::attribute(describe,"ri.hidDeviceMask").has_value()?sony::parseHidDeviceMask(*m::attribute(describe,"ri.hidDeviceMask")):0u;
    const bool sonyPermitted=sony::admitsDs4(hidDeviceMask)&&c.play.collectSony!=nullptr;
    const auto qos=m::qosOffers(describe);
    log("CLASSIC-PROBE stream describe control=%s ping=%d remoteUfrag=%d remotePassword=%d remoteFingerprint=%d disablePlay=%d rtcpOnSctp=%d unified=%d hidDeviceMask=0x%x (ds4=%d ds5=%d game=%d) sonyDs4=%d qos=%d/%d/%d",
        control.c_str(),describedPing,remoteUfrag?1:0,remotePassword?1:0,remoteFingerprint?1:0,disablePlay,describedRtcpOnSctp,describedUnified,hidDeviceMask,
        sony::serverSupportsDs4(hidDeviceMask)?1:0,sony::serverSupportsDs5(hidDeviceMask)?1:0,sony::serverPermitsGame(hidDeviceMask)?1:0,
        sonyPermitted?1:0,qos.feedback,qos.timings,qos.blobStats);

    Sockets sockets(c.udp,log);
    if(!sockets.reserve())STOP("could not reserve the UDP video/bundle pair");
    const auto mjolnirPort=c.udp.port(c.udp.context,sockets.video),bundlePort=c.udp.port(c.udp.context,sockets.bundle);
    log("CLASSIC-PROBE stream sockets video=%u bundle=%u",mjolnirPort,bundlePort);
    // Receive-path check: a public STUN server (the WebRTC path's, then Google's) must answer
    // both sockets; the mapped ports also show whether the NAT preserves them.
    if(c.udp.resolve) {
        struct Server {const char* host;std::uint16_t port;};
        static const Server servers[]{{"s1.stun.gamestream.nvidia.com",19308},{"stun.l.google.com",19302}};
        struct Probe {int socket;std::uint16_t local;const char* role;const char* host;std::uint32_t ip;std::uint16_t port;std::uint8_t tid[12];std::uint64_t sent;bool answered;};
        std::vector<Probe> probes;
        for(const auto& server:servers) {
            std::uint32_t ip=0;if(!c.udp.resolve(c.udp.context,server.host,ip))continue;
            for(int which=0;which<2;++which) {
                Probe probe{which?sockets.bundle:sockets.video,which?bundlePort:mjolnirPort,which?"bundle":"video",server.host,ip,server.port,{},now(),false};
                if(!randomBytes(probe.tid,sizeof(probe.tid)))continue;
                const auto request=m::stunBindingRequest(probe.tid);
                const bool sent=c.udp.send(c.udp.context,probe.socket,request.data(),request.size(),ip,server.port);
                if(!sent){log("CLASSIC-PROBE stream stun-probe %s socket=%s send failed",server.host,probe.role);continue;}
                probes.push_back(probe);
            }
        }
        std::vector<std::uint8_t> scratch(2048);
        const auto until=now()+1500000;unsigned stray=0;
        while(now()<until&&std::any_of(probes.begin(),probes.end(),[](const Probe& p){return !p.answered;})) {
            for(const int socket:{sockets.video,sockets.bundle}) {
                std::uint32_t ip=0;std::uint16_t port=0;
                const long n=c.udp.receive(c.udp.context,socket,scratch.data(),scratch.size(),ip,port,1);
                if(n<=0)continue;
                bool matched=false;
                for(auto& probe:probes) {
                    std::uint32_t mappedIp=0;std::uint16_t mappedPort=0;
                    if(probe.answered||probe.socket!=socket||!m::stunMappedAddress(scratch.data(),static_cast<std::size_t>(n),probe.tid,mappedIp,mappedPort))continue;
                    probe.answered=matched=true;
                    log("CLASSIC-PROBE stream stun-probe %s socket=%s local=%u mapped=%u.%u.x.x:%u portPreserved=%d rtt=%llums",probe.host,probe.role,probe.local,
                        mappedIp>>24,(mappedIp>>16)&255,mappedPort,mappedPort==probe.local,(unsigned long long)((now()-probe.sent)/1000));
                }
                if(!matched&&++stray<=4)log("CLASSIC-STREAM stun-probe stray datagram from=%s:%u bytes=%ld",dotted(ip).c_str(),port,n);
            }
        }
        for(const auto& probe:probes)if(!probe.answered)log("CLASSIC-PROBE stream stun-probe %s socket=%s local=%u NO ANSWER in 1500ms",probe.host,probe.role,probe.local);
        if(probes.empty())log("CLASSIC-PROBE stream stun-probe skipped (no STUN server resolved)");
    }

    // bundle_endpoint: CloudMatch usage 17 (IP literal) wins, else the media connection.
    std::string bundlePeerIp;std::uint16_t bundlePeerPort=0;const char* bundleSource="setup";
    if(!config.bundleIp.empty()&&config.bundlePort){std::uint32_t ip;if(ipv4(config.bundleIp,ip)){bundlePeerIp=config.bundleIp;bundlePeerPort=config.bundlePort;bundleSource="cloudmatch-bundle";}}
    if(bundlePeerIp.empty()&&!config.mediaIp.empty()&&config.mediaPort){std::string ip;if(m::ipv4Literal(config.mediaIp,ip)){bundlePeerIp=ip;bundlePeerPort=config.mediaPort;bundleSource="cloudmatch-media";}}
    log("CLASSIC-STREAM bundle-route source=%s peer=%s:%u serverBundlePort=%s",bundleSource,bundlePeerIp.c_str(),bundlePeerPort,
        m::attribute(describe,"general.serverBundlePort").value_or("").c_str());

    // setup_video_sweep: empty Transport first, then the client UDP form, over every URI form.
    auto setupHeaders=c.common;setupHeaders.emplace_back("Session",c.session);setupHeaders.emplace_back("x-nv-ping",std::to_string(describedPing));
    setupHeaders.emplace_back("Transport","");
    const auto candidates=m::setupCandidates(control,c.target);
    const std::uint16_t clientPort=describedUnified?bundlePort:mjolnirPort;
    rtsp::Response setup;std::string videoPeerIp;std::uint16_t videoPeerPort=0,videoPeerEnd=0;bool bundleFallback=false,done=false;
    for(int form=0;form<2&&!done;++form) {
        setupHeaders.back().second=form?"unicast;X-GS-ClientPort="+std::to_string(clientPort)+"-"+std::to_string(clientPort+1):"";
        for(std::size_t i=0;i<candidates.size()&&!done;++i) {
            rtsp::Response response;
            if(!c.exchange("SETUP",candidates[i],setupHeaders,"",response,20000))STOP("SETUP got no answer (candidate %zu)",i+1);
            const auto transport=response.header("Transport");
            std::string ip;std::uint16_t port=0,end=0;std::uint32_t parsed;
            const bool peer=!transport.empty()&&m::parseVideoPeer(transport,ip,port,end)&&ipv4(ip,parsed);
            log("CLASSIC-PROBE stream SETUP candidate=%zu/%zu form=%s status=%d transport=%d peer=%d ping=%d pingPayload=%d",i+1,candidates.size(),
                form?"client-udp":"empty",response.status,!transport.empty(),peer,!response.header("x-nv-ping").empty(),!response.header("x-nv-ping-payload").empty());
            out.setup=response.status;
            if(response.status==200) {
                if(peer){setup=response;videoPeerIp=ip;videoPeerPort=port;videoPeerEnd=end;done=true;break;}
                if(!transport.empty())log("CLASSIC-STREAM SETUP transport without a usable peer: %.200s",transport.c_str());
                if(bundlePeerIp.empty())STOP("SETUP 200 without a video peer and no CloudMatch bundle peer");
                setup=response;videoPeerIp=bundlePeerIp;videoPeerPort=videoPeerEnd=bundlePeerPort;bundleFallback=true;done=true;
                log("CLASSIC-STREAM video-peer-fallback source=cloudmatch-bundle");break;
            }
            if(response.status!=400&&response.status!=404&&response.status!=459&&response.status!=460&&response.status!=461)STOP("SETUP failed with status %d",response.status);
        }
    }
    if(!done)STOP("SETUP returned no usable video peer (last status %d)",out.setup);
    if(bundlePeerIp.empty()){bundlePeerIp=videoPeerIp;bundlePeerPort=videoPeerPort;}
    const bool unified=describedUnified||bundleFallback;
    if(unified){videoPeerIp=bundlePeerIp;videoPeerPort=videoPeerEnd=bundlePeerPort;}
    const int videoSocket=unified?sockets.bundle:sockets.video;
    std::uint32_t videoPeer=0,bundlePeer=0;ipv4(videoPeerIp,videoPeer);ipv4(bundlePeerIp,bundlePeer);
    char localAddress[64]{};
    if(!c.udp.route||!c.udp.route(c.udp.context,bundlePeerIp.c_str(),localAddress,sizeof(localAddress))||!*localAddress)STOP("no local IPv4 route to the media peer %s",bundlePeerIp.c_str());
    const auto pingHeader=setup.header("x-nv-ping");
    const int pingVersion=pingHeader.empty()?describedPing:std::atoi(pingHeader.c_str());
    std::optional<std::string> pingPayload;if(const auto p=setup.header("x-nv-ping-payload");!p.empty())pingPayload=p;
    if(pingVersion==6&&!pingPayload)STOP("SETUP selected ping version 6 without X-Nv-Ping-Payload");
    const auto bundleUsername=pingVersion==6?m::bundleNattUsername(describe):std::string();
    const auto resolvedUfrag=m::resolveRemoteUfrag(pingPayload,remoteUfrag.value_or(""),bundleUsername,pingVersion);
    if(resolvedUfrag.empty())STOP("no remote ICE username fragment");
    if(!remotePassword)STOP("DESCRIBE did not return the NVST ICE password");
    const auto pingText=pingPayload.value_or("PING");
    log("CLASSIC-PROBE stream route local=%s video=%u->%s:%u-%u bundle=%u->%s:%u unified=%d ping=%d pingBytes=%zu bundleUsername=%d",
        localAddress,unified?bundlePort:mjolnirPort,videoPeerIp.c_str(),videoPeerPort,videoPeerEnd,bundlePort,bundlePeerIp.c_str(),bundlePeerPort,unified,pingVersion,pingText.size(),!bundleUsername.empty());

    // Runtime SRTP key: the server's when DESCRIBE carries one, else ours (random_runtime_key).
    std::string keyHex;std::uint32_t keyId=0;bool serverKey=m::runtimeKey(describe,keyHex,keyId);
    if(!serverKey){unsigned char raw[36];if(!randomBytes(raw,sizeof(raw)))STOP("no entropy for the runtime key");keyHex=hexText(raw,32);keyId=static_cast<std::uint32_t>(raw[32])<<24|raw[33]<<16|raw[34]<<8|raw[35];}
    const auto profile=m::srtpProfile(setup.headers,describe);
    if(profile!="AEAD_AES_256_GCM_8"&&profile!="AEAD_AES_256_GCM")STOP("unsupported SRTP profile %s",profile.c_str());
    std::uint8_t master[32];m::SrtpKeys keys;
    if(!m::hexBytes(keyHex,master,32)||!m::deriveKeys(master,keyId,profile=="AEAD_AES_256_GCM"?16:8,keys))STOP("runtime key unusable");
    std::memset(master,0,sizeof(master));
    m::StunCredentials credentials{randomText(8),randomText(24),resolvedUfrag,*remotePassword};
    // The bundle's DTLS certificate: its fingerprint is what ANNOUNCE advertises.
    dtls::Endpoint endpoint;std::string fingerprint,dtlsError;
    const bool dtlsReady=endpoint.init(true,fingerprint,dtlsError);
    if(!dtlsReady){log("CLASSIC-PROBE stream DTLS certificate failed: %s (random fingerprint)",dtlsError.c_str());fingerprint=fingerprintText();}
    else {
        // The seat's certificate must match the DESCRIBE fingerprint (authenticated RTSPS):
        // nothing from the bundle (SCTP, SRTP keys) is used otherwise.
        endpoint.expectPeer(remoteFingerprint.value_or(""));
        log("CLASSIC-STREAM DTLS certificate ready (ECDSA P-256, self-signed), seat fingerprint pinned=%d",remoteFingerprint?1:0);
    }
    if(credentials.localUfrag.empty()||credentials.localPassword.empty()||fingerprint.empty())STOP("no entropy for ICE credentials");

    m::AnnounceParams params;
    params.width=config.width;params.height=config.height;params.fps=config.fps;params.bitrateKbps=config.bitrateKbps;
    params.bitStreamFormat=config.hevc?1:0;params.bitDepth=config.hevc?config.bitDepth:8;
    params.hdr=config.hdr&&config.hevc&&params.bitDepth==10;
    params.keyHex=keyHex;params.keyId=keyId;params.bundlePort=bundlePort;params.videoPort=videoPeerPort;params.localAddress=localAddress;
    params.ufrag=credentials.localUfrag;params.password=credentials.localPassword;params.fingerprint=fingerprint;
    params.rtcpOnSctp=config.keepServerRtcpOnSctp&&describedRtcpOnSctp;params.qosTimingsV5=qos.v5();params.unifiedSocket=unified;
    const auto announce=m::omitServerAnnounce(m::negotiatedAnnounce(m::buildAnnounce(params),describe),describe);
    log("CLASSIC-PROBE stream ANNOUNCE %ux%u@%u format=%d bitDepth=%u dynamicRangeMode=%d bitrate=%u rtcpOnSctp=%d (server %d) unified=%d qosV5=%d serverKey=%d srtp=%s bytes=%zu",
        params.width,params.height,params.fps,params.bitStreamFormat,params.bitDepth,params.hdr?1:0,params.bitrateKbps,params.rtcpOnSctp,describedRtcpOnSctp,unified,params.qosTimingsV5,serverKey,profile.c_str(),announce.size());
    {
        auto headers=c.common;headers.emplace_back("Session",c.session);headers.emplace_back("Content-Type","application/sdp");
        rtsp::Response response;
        if(!c.exchange("ANNOUNCE",c.target,headers,announce,response,20000))STOP("ANNOUNCE got no answer");
        out.announce=response.status;
        log("CLASSIC-PROBE stream ANNOUNCE status=%d body=%zu",response.status,response.body.size());
        if(response.status!=200)STOP("server refused ANNOUNCE with status %d",response.status);
        log("CLASSIC-NACK mode enabled=%d format=0x0317v2 sid=6 hold=%llums maxPackets=%zu describedEnableRtpNack=%s",OPENNOW_CLASSIC_NACK!=0,
            (unsigned long long)(ctl::nackHoldUs/1000),ctl::maxNackPackets,m::attribute(describe,"video[0].enableRtpNack").value_or("-").c_str());
    }
    bool sinkStarted=false;unsigned hdrSeiLogs=0;int lastHdr=-1;
    const bool hdrAnnounced=config.hdr&&config.hevc&&config.bitDepth==10;
    // Upstream arms the Mjolnir receiver and the ICE/DTLS bundle right after ANNOUNCE, waits up
    // to 20 s for DTLS (wait_authenticated_transport) and only then sends PLAY; the receivers
    // keep running while PLAY is in flight. Everything below shares one pump.
    m::SrtpReceiver srtp(keys);m::FrameAssembler assembler(config.hevc);Reception reception;
    // FEC shards span the announced packetSize plus the RTP header allowance (nvst.rs).
    assembler.setShardLength(params.packetSize+16);m::Bytes rawPacket;
    // Server session control: idle warning (0x0104/0x0105 seconds left) and termination (0x0109).
    std::uint64_t idleWarnedAt=0;std::uint32_t idleSeconds=0;std::uint32_t terminationCode=0;char endReason[96]{};
    const bool sendReports=!params.rtcpOnSctp;
    const auto armed=now();const auto deadline=config.streamMs?armed+std::uint64_t(config.streamMs)*1000:std::numeric_limits<std::uint64_t>::max();
    std::uint64_t started=armed,lastVideoPing=0,lastBundlePing=0,lastReport=0,lastKeepalive=armed,lastStats=armed,firstFrameAt=0,lastFrameAt=0,lastPacketAt=0;
    std::uint64_t dtlsStartedAt=0,lastControllingCheck=0;unsigned long long bundleNatt=0;unsigned controllingChecks=0;
    std::string nattShape;
    {
        std::uint8_t tid[12]{};
        nattShape=m::stunShape(m::stunRequest(pingText+":"+credentials.localUfrag,credentials.remotePassword,tid));
    }
    bool videoPeerSeen=false,bundlePeerSeen=false,playing=false,inExchange=false,socketError=false,dtlsLogged=false;
    unsigned long long natt=0,ice=0,bundleIn=0,bundleStun=0,bundleDtls=0,bundleApp=0,dtlsSent=0,wrongSource=0,stunInvalid=0,rtcpIn=0,other=0,reports=0,noNv=0,sinkRejected=0,prePlay=0;
    unsigned long long statsFrames=0;std::uint32_t srtcpIndex=0;
    std::uint64_t lastLive=armed;unsigned long long liveFrames=0,liveBytes=0;unsigned liveDecoded=0,livePresented=0;
    std::vector<std::uint8_t> datagram(65536);m::Bytes payload,response;
    std::vector<dtls::Bytes> records;
    // SCTP association + upstream's six data channels on the DTLS bundle, and the NVST control
    // plane on top (keepalive, activation, IDR/RFI recovery, frame ACKs, QoS with bandwidth).
    std::uint32_t sctpTag=0,sctpTsn=0;randomBytes(&sctpTag,sizeof(sctpTag));randomBytes(&sctpTsn,sizeof(sctpTsn));
    sc::Association association(sctpTag|1u,sctpTsn);sc::DataChannels channels(association);sc::addNvstChannels(channels);
    std::vector<sc::Bytes> sctpOut;std::uint64_t dtlsConnectedAt=0;bool sctpConnectTried=false,sctpWasEstablished=false;
    ctl::Recovery recovery;ctl::BandwidthEstimator bandwidth;
    // NACK: missing packets FEC cannot rebuild are asked again (0x0317 on SID 6) while the
    // assembler holds the newer frames, before the frame is given up to RFI / IDR.
    const bool nackEnabled=OPENNOW_CLASSIC_NACK!=0;
    unsigned long long nackSendFailed=0,nackOutcomeLogs=0;
    // Frames released together after a NACK go to the decoder one at a time, each only once its
    // queue is empty: a burst must not fill the queue (Media::video then clears it and waits for
    // an IDR). Bounded: past 16 waiting frames they go as before.
    std::deque<m::Frame> sinkBacklog;unsigned long long sinkPaced=0,sinkBacklogPeak=0,pacedLogs=0;
    // RTT from our STUN requests (video NATT, bundle NATT / ICE checks) and their success answers.
    struct StunSent {std::uint8_t tid[12];std::uint64_t at=0;};
    std::vector<StunSent> stunSent(16);std::size_t stunSentNext=0;
    std::optional<std::uint64_t> rttUs;std::uint64_t rttAt=0;unsigned long long rttSamples=0;
    std::optional<std::uint16_t> inputVersion;bool activationSent=false;
    std::uint64_t lastControlKeepalive=0,lastQos=0,lastControlLog=0;ctl::Bytes reportBatch;std::uint32_t qosSequence=0;
    struct QosSnapshot{std::uint32_t ssrc=0;std::uint64_t base=0,highest=0,received=0;bool valid=false;} lastQosSnapshot;
    std::uint32_t lastSenderFrame=0;std::uint64_t completedBytes=0;
    std::map<std::uint32_t,std::uint64_t> firstPacketAt;
    std::map<unsigned,unsigned long long> controlCodes;
    unsigned long long controlIn=0,controlKeepalives=0,qosSent=0,acksSent=0,controlSendFailed=0,withheld=0,sinkRejectLogs=0,gapLogs=0,
                       packetIndexJumps=0,auLogs=0,keyframeLogs=0;
    std::optional<std::uint32_t> lastPacketIndex;unsigned lastLossCount=0;unsigned long long jumpsAtLastFrame=0;
    std::uint64_t tiebreaker=0;randomBytes(&tiebreaker,sizeof(tiebreaker));
    // Audio (DTLS-SRTP Opus on the bundle) and the playable session (input, rumble, quit).
    std::optional<audio::CmReceiver> audioReceiver;bool audioStarted=false;
    unsigned long long audioDecryptFailed=0,audioPreKeys=0,audioOther=0,bundleRtcp=0,audioLogs=0;std::uint32_t audioSsrc=0;
    const bool interactive=c.play.active();bool quit=false,inputReadyNotified=false,inputClosed=false;
    in::Codec inputCodec;std::map<std::uint32_t,unsigned long long> inputSent;unsigned long long inputErrors=0,inputLogs=0,rumbleLogs=0,code010aLogs=0;
    bool sonyAttached=false,sonyTombstoned=false;
    sony::Ds4ReportBuilder ds4Builder;
    std::optional<sony::Snapshot> lastSony;
    std::uint64_t lastSonyAt=0;
    unsigned long long sonyReportsSent=0,sonyRumbleLogs=0;
    std::uint64_t lastInputStats=0;
    const char* stopReason="time limit reached";
    const bool useDtls=dtlsReady&&!unified;
    if(!useDtls)log("CLASSIC-PROBE stream bundle DTLS off (%s)",unified?"unified socket":"no local certificate");
    auto ms=[&](std::uint64_t from){return static_cast<unsigned long long>((now()-from)/1000);};
    auto rememberStun=[&](const std::uint8_t (&tid)[12]) {
        auto& slot=stunSent[stunSentNext];stunSentNext=(stunSentNext+1)%stunSent.size();
        std::memcpy(slot.tid,tid,12);slot.at=now();
    };
    // A success answer to one of our requests: one RTT sample (smoothed 7/8 like RFC 6298 SRTT).
    auto stunAnswered=[&](const std::uint8_t* d,std::size_t size) {
        if(size<20)return;
        const auto t=now();
        for(auto& slot:stunSent) {
            if(!slot.at||std::memcmp(slot.tid,d+8,12))continue;
            const auto sample=t-slot.at;slot.at=0;
            rttUs=rttUs?(*rttUs*7+sample)/8:sample;rttAt=t;
            if(++rttSamples==1)log("CLASSIC-NACK rtt first sample=%.1fms (STUN)",double(sample)/1000.0);
            return;
        }
    };
    auto rttKnown=[&](std::uint64_t t){return rttUs&&t-rttAt<5000000;};
    auto rttText=[&](std::uint64_t t){
        char text[40];
        if(rttKnown(t))std::snprintf(text,sizeof(text),"%.1fms",double(*rttUs)/1000.0);
        else std::snprintf(text,sizeof(text),"default%llums",(unsigned long long)(ctl::nackDefaultRttUs/1000));
        return std::string(text);
    };
    auto sendStun=[&](int socket,const std::string& username,const std::string& key,std::uint32_t ip,std::uint16_t port) {
        std::uint8_t tid[12];if(!randomBytes(tid,sizeof(tid)))return false;
        rememberStun(tid);
        const auto packet=m::stunRequest(username,key,tid);
        return c.udp.send(c.udp.context,socket,packet.data(),packet.size(),ip,port);
    };
    // Bundle destinations: upstream's bundle peer, plus DESCRIBE's serverBundlePort on the same
    // address when the peer only came from SETUP (both tried until one of them answers).
    std::vector<std::uint16_t> bundlePorts{bundlePeerPort};
    if(const auto described=m::attribute(describe,"general.serverBundlePort")) {
        const long value=std::atol(described->c_str());
        if(!std::strcmp(bundleSource,"setup")&&value>0&&value<65536&&value!=bundlePeerPort)bundlePorts.push_back(static_cast<std::uint16_t>(value));
    }
    std::uint16_t bundleActive=0;
    auto bundleTargets=[&]{return bundleActive?std::vector<std::uint16_t>{bundleActive}:bundlePorts;};
    {
        std::string list;for(const auto p:bundlePorts)list+=(list.empty()?"":",")+std::to_string(p);
        log("CLASSIC-PROBE stream bundle targets %s:{%s} natt=%s:local ice=remote:local",bundlePeerIp.c_str(),list.c_str(),bundleUsername.empty()?"PING":"<bundleUfrag+port>");
    }
    auto flushDtls=[&]{
        for(const auto& r:records)for(const auto target:bundleTargets())if(c.udp.send(c.udp.context,sockets.bundle,r.data(),r.size(),bundlePeer,target)){
            if(++dtlsSent<=6)trace("CLASSIC-STREAM bundle DTLS out #%llu to :%u bytes=%zu type=%u",dtlsSent,target,r.size(),static_cast<unsigned>(r[0]));
        }
        records.clear();
    };
    auto flushSctp=[&]{
        if(sctpOut.empty())return;
        for(const auto& packet:sctpOut)endpoint.write(packet.data(),packet.size(),records);
        sctpOut.clear();flushDtls();
    };
    auto sendControl=[&](std::uint16_t sid,const ctl::Bytes& bytes,std::uint64_t t)->bool {
        const bool ok=channels.send(sid,bytes.data(),bytes.size(),t/1000,sctpOut);
        if(!ok&&++controlSendFailed<=4)log("CLASSIC-STREAM control send failed sid=%u bytes=%zu established=%d open=%d outstanding=%zu",sid,bytes.size(),association.established(),channels.isOpen(sid),association.outstanding());
        return ok;
    };
    auto flushReports=[&](std::uint64_t t) {
        if(reportBatch.empty())return;
        if(sendControl(sc::sidControlPartial,reportBatch,t))reportBatch.clear();
        else if(reportBatch.size()>ctl::maxReportBytes)reportBatch.clear();
    };
    auto driveDtls=[&](std::uint64_t t) {
        if(!useDtls||!dtlsStartedAt)return;
        const auto before=endpoint.state();
        endpoint.step(t/1000,records);flushDtls();
        if(endpoint.state()==dtls::State::connected) {
            std::uint8_t app[2048];
            for(int i=0;i<32;++i) {
                const long n=endpoint.read(app,sizeof(app),records);if(n<=0)break;
                if(++bundleApp<=4)trace("CLASSIC-STREAM bundle DTLS application data #%llu bytes=%ld first=%02x",bundleApp,n,app[0]);
                association.input(app,static_cast<std::size_t>(n),t/1000,sctpOut);
            }
            flushDtls();
        }
        if(before==dtls::State::handshake&&endpoint.state()!=dtls::State::handshake&&!dtlsLogged) {
            dtlsLogged=true;
            if(endpoint.state()==dtls::State::connected) {
                const auto peer=dtls::normalizeFingerprint(endpoint.peerFingerprint());
                const auto described=dtls::normalizeFingerprint(remoteFingerprint.value_or(""));
                log("CLASSIC-PROBE stream DTLS connected after=%llums cipher=%s srtp=%s peerFingerprintMatch=%d records=%u",
                    (unsigned long long)((t-dtlsStartedAt)/1000),endpoint.cipher().c_str(),endpoint.srtpProfile().c_str(),!peer.empty()&&peer==described,endpoint.records());
                // DTLS-SRTP receive keys for the bundle audio (the seat's half of the exported material).
                std::uint8_t material[60];audio::CmKeys audioKeys;const unsigned tag=endpoint.srtpTagLength();
                const bool keyed=tag&&endpoint.srtpMaterial(material)&&audio::receiveKeys(material,true,tag,audioKeys);
                std::memset(material,0,sizeof(material));
                if(keyed)audioReceiver.emplace(audioKeys);
                std::memset(static_cast<void*>(&audioKeys),0,sizeof(audioKeys));
                log("CLASSIC-PROBE stream audio keys %s (tag=%u bytes)",keyed?"ready":"unavailable",tag);
            } else log("CLASSIC-PROBE stream DTLS failed after=%llums error=-0x%04x%s records=%u",(unsigned long long)((t-dtlsStartedAt)/1000),
                       static_cast<unsigned>(-endpoint.lastError()),endpoint.lastError()==dtls::errorPeerFingerprint?" (seat certificate does not match DESCRIBE)":"",endpoint.records());
        }
    };
    // False when SCTP refused any command; a refused descriptor is announced again later.
    auto sendEncoded=[&](const std::vector<in::Encoded>& encoded,std::uint64_t t) {
        bool all=true;
        for(const auto& e:encoded) {
            const auto sid=in::sid(e.route);
            const bool ok=sendControl(sid,e.bytes,t);
            if(ok){++inputSent[e.type];++out.inputPackets;if(e.meaningful&&idleWarnedAt){idleWarnedAt=0;log("CLASSIC-STREAM idle warning cleared by input");}}
            else {all=false;if(!e.type)inputCodec.descriptorRefused();}
            if(++inputLogs<=8)trace("CLASSIC-STREAM input #%llu type=%s sid=%u bytes=%zu sent=%d",inputLogs,in::typeName(e.type),sid,e.bytes.size(),ok);
        }
        return all;
    };
    auto sendInput=[&](const std::vector<std::vector<std::uint8_t>>& packets,std::uint64_t t) {
        for(const auto& packet:packets) {
            std::vector<in::Encoded> encoded;
            const auto error=inputCodec.encode(packet.data(),packet.size(),t-armed,encoded);
            if(error!=in::Error::none){if(++inputErrors<=4)log("CLASSIC-STREAM input packet rejected bytes=%zu error=%d",packet.size(),static_cast<int>(error));continue;}
            sendEncoded(encoded,t);
        }
    };
    // Neutral report, then removal. False when SCTP refused either: the DS4 is still on the seat.
    auto removeSony=[&](std::uint64_t t) {
        const auto release=sony::reportCommand(sony::ds4LowIdBase,ds4Builder.buildRelease());
        const auto removal=sony::deviceChangeCommand(false,sony::ds4LowIdBase);
        return release&&removal&&sendControl(sc::sidControlReliable,*release,t)&&sendControl(sc::sidControlReliable,*removal,t);
    };
    auto inputSummary=[&]{
        std::string text;char t[40];
        for(const auto& [type,count]:inputSent){std::snprintf(t,sizeof(t),"%s%s:%llu",text.empty()?"":" ",in::typeName(type),count);text+=t;}
        return text;
    };
    // SCTP timers, channel opening, inbound control messages, and the client control plane
    // (upstream run_nvst_webrtc_bundle: only after PLAY for keepalive/QoS/IDR).
    auto driveControl=[&](std::uint64_t t) {
        if(!useDtls||endpoint.state()!=dtls::State::connected)return;
        if(!dtlsConnectedAt)dtlsConnectedAt=t;
        // Upstream (str0m client) sends its own INIT right away; the seat sends one too. Answer
        // the seat's INIT, and send ours only if none arrived within 500 ms.
        if(!sctpConnectTried&&!association.peerInitSeen()&&t-dtlsConnectedAt>=500000){sctpConnectTried=true;association.connect(t/1000,sctpOut);}
        association.poll(t/1000,sctpOut);
        if(association.established()&&!sctpWasEstablished){sctpWasEstablished=true;log("CLASSIC-PROBE stream sctp established after=%llums (dtls+%llums)",ms(armed),(unsigned long long)((t-dtlsConnectedAt)/1000));}
        channels.openAll(t/1000,sctpOut);
        std::vector<sc::Message> application;std::vector<std::string> events;
        channels.process(t/1000,sctpOut,application,events);
        for(const auto& e:association.events)log("CLASSIC-STREAM sctp %s",e.c_str());
        association.events.clear();
        for(const auto& e:events)log("CLASSIC-PROBE stream sctp %s",e.c_str());
        for(const auto& message:application) {
            ++controlIn;
            const auto* channel=channels.find(message.sid);
            const char* label=channel?channel->label.c_str():"?";
            ctl::Bytes data=message.data;
            for(std::size_t at=0;data.size()-at>=4;) {
                const std::size_t len=data[at+2]|data[at+3]<<8;if(at+4+len>data.size())break;
                ++controlCodes[static_cast<unsigned>(data[at]|data[at+1]<<8)];at+=4+len;
            }
            if(controlIn<=40)trace("CLASSIC-STREAM control in #%llu sid=%u label=%s bytes=%zu %s",controlIn,message.sid,label,data.size(),ctl::describe(data.data(),data.size()).c_str());
            if(message.sid==sc::sidControlReliable||message.sid==sc::sidControlPartial) {
                for(std::size_t at=0;data.size()-at>=4;) {
                    const unsigned code=data[at]|data[at+1]<<8;const std::size_t len=data[at+2]|data[at+3]<<8;if(at+4+len>data.size())break;
                    if(code==0x010b){
                        ++out.rumble;
                        // Motor values only (no identifiers): the raw record shows what the decoder saw.
                        if(++rumbleLogs<=8){char hex[3*24+1]={};for(std::size_t i=0;i<len&&i<24;++i)std::snprintf(hex+3*i,4,"%02x ",data[at+4+i]);
                            log("CLASSIC-PROBE stream rumble #%llu sid=%u bytes=%zu raw=%s",out.rumble,message.sid,len,hex);}
                    }
                    if(code==0x010a&&++code010aLogs<=4) {
                        // Unhandled upstream too (nvst_server_control: 0x10a..0x111). A JSON envelope for the
                        // seat's services (NvExtendedCommandMessage for "Serenity", SESSION_LENGTH_TIMER for
                        // GFN_CLIENT_UI); not controller related. Type and recipient only, never the data.
                        const auto type=ctl::jsonString(data.data()+at+4,len,"messageType");
                        const auto recipient=ctl::jsonString(data.data()+at+4,len,"messageRecipient");
                        log("CLASSIC-STREAM control 0x010a #%llu sid=%u bytes=%zu messageType=%s messageRecipient=%s",code010aLogs,message.sid,len,
                            type.empty()?"?":type.c_str(),recipient.empty()?"?":recipient.c_str());
                    }
                    if((code==0x0104||code==0x0105)&&len>=4) {
                        idleSeconds=static_cast<std::uint32_t>(data[at+4]|data[at+5]<<8|data[at+6]<<16|static_cast<std::uint32_t>(data[at+7])<<24);
                        idleWarnedAt=now();
                        log("CLASSIC-STREAM %s warning: %u s left",code==0x0104?"idle":"session time",idleSeconds);
                    }
                    if(code==0x0109&&!out.serverEnded) {
                        out.serverEnded=true;
                        if(len>=4)terminationCode=static_cast<std::uint32_t>(data[at+4])<<24|data[at+5]<<16|data[at+6]<<8|data[at+7];
                        log("CLASSIC-PROBE stream server ended the session (0x0109 bytes=%zu wire=%02x%02x%02x%02x)",len,len>0?data[at+4]:0,len>1?data[at+5]:0,len>2?data[at+6]:0,len>3?data[at+7]:0);
                    }
                    at+=4+len;
                }
                if(c.play.control)c.play.control(c.play.context,data.data(),data.size());
                if(message.sid==sc::sidControlReliable&&sonyAttached) {
                    sony::forEachSonyRumble(data.data(),data.size(),[&](std::uint8_t slot,std::uint16_t lowFreq,std::uint16_t highFreq) {
                        if(slot)return; // only the first DS4 low ID is ever attached
                        ++out.rumble;
                        if(++sonyRumbleLogs<=8)
                            log("CLASSIC-STREAM sony-hid rumble #%llu slot=%u low=%u high=%u",out.rumble,slot,lowFreq,highFreq);
                        if(c.play.sonyRumble)c.play.sonyRumble(c.play.context,lowFreq,highFreq);
                    });
                }
            }
            if(message.sid==sc::sidControlReliable&&!inputVersion) {
                if(const auto v=ctl::inputProtocolVersion(data.data(),data.size())){inputVersion=v;log("CLASSIC-PROBE stream control input version=%u after=%llums",*v,ms(armed));}
            }
        }
        if(playing&&channels.isOpen(sc::sidControlReliable)) {
            if(!lastControlKeepalive||t-lastControlKeepalive>=3000000){if(sendControl(sc::sidControlReliable,ctl::keepalive(0),t))++controlKeepalives;lastControlKeepalive=t;}
            if(inputVersion&&!activationSent) {
                bool all=true;for(const auto& command:ctl::activationChain((t-armed)))all=sendControl(sc::sidControlReliable,command,t)&&all;
                // A refused command (SCTP queue full) retries the whole chain on the next pass.
                activationSent=all;log("CLASSIC-PROBE stream control activation sent=%d (window state 19, cursor capture, input enable)",all);
            }
            // Playable session: renderer input through the classic codec (SID 0 keys/buttons/wheel,
            // SID 6 mouse motion, SID 10 gamepad state). Only counts and types are logged.
            if(interactive&&!inputClosed&&activationSent&&c.play.collectInput&&channels.isOpen(sc::sidControlPartial)&&channels.isOpen(sc::sidInputPartial)) {
                if(!inputReadyNotified) {
                    inputReadyNotified=true;if(c.play.inputReady)c.play.inputReady(c.play.context,true);
                    log("CLASSIC-PROBE stream input ready after=%llums (version %d)",ms(armed),inputVersion?static_cast<int>(*inputVersion):-1);
                }
                if(sonyPermitted&&!sonyTombstoned) {
                    sony::Snapshot snap;
                    if(c.play.collectSony(c.play.context,t-armed,false,snap)) {
                        if(snap.connected) {
                            if(!sonyAttached) {
                                // Retire an XInput slot 0 announced earlier, then attach.
                                const bool retired=sendEncoded(inputCodec.setRichSlotMask(0x0101u,t-armed),t);
                                if(const auto attach=sony::deviceChangeCommand(true,sony::ds4LowIdBase);retired&&attach&&sendControl(sc::sidControlReliable,*attach,t)) {
                                    sonyAttached=true;
                                    if(c.play.sonyMode)c.play.sonyMode(c.play.context,true);
                                    log("CLASSIC-STREAM sony-hid attached lowId=%u hidDeviceMask=0x%x",sony::ds4LowIdBase,hidDeviceMask);
                                } else inputCodec.setRichSlotMask(0); // XInput goes on, announced again if it was retired
                            }
                            if(sonyAttached) {
                                const bool immediate=!lastSony||snap.buttons!=lastSony->buttons||snap.leftTrigger!=lastSony->leftTrigger||
                                    snap.rightTrigger!=lastSony->rightTrigger||snap.touchpadClick!=lastSony->touchpadClick||
                                    (snap.neutral()&~lastSony->neutral())!=0||t-lastSonyAt>=100000;
                                const bool stickMoved=lastSony&&(snap.leftStickX!=lastSony->leftStickX||snap.leftStickY!=lastSony->leftStickY||
                                    snap.rightStickX!=lastSony->rightStickX||snap.rightStickY!=lastSony->rightStickY)&&t-lastSonyAt>=16000;
                                if(immediate||stickMoved) {
                                    const auto report=ds4Builder.build(snap);
                                    if(const auto cmd=sony::reportCommand(sony::ds4LowIdBase,report);cmd&&sendControl(sc::sidControlReliable,*cmd,t)) {
                                        ++sonyReportsSent;++out.inputPackets;lastSony=snap;lastSonyAt=t;
                                        if(idleWarnedAt&&(snap.buttons||snap.leftTrigger||snap.rightTrigger||snap.touchpadClick||
                                           snap.leftStickX||snap.leftStickY||snap.rightStickX||snap.rightStickY)) {
                                            idleWarnedAt=0;log("CLASSIC-STREAM idle warning cleared by sony-hid input");
                                        }
                                    }
                                }
                            }
                        } else if(sonyAttached) {
                            // Refused: stay attached and retry next pass; a pad back by then resends its state.
                            lastSony.reset();
                            if(removeSony(t)) {
                                sonyAttached=false;sonyTombstoned=true;
                                inputCodec.setRichSlotMask(0);
                                if(c.play.sonyMode)c.play.sonyMode(c.play.context,false);
                                log("CLASSIC-STREAM sony-hid detached (pad disconnected; fallback to XInput)");
                            }
                        }
                    }
                }
                std::vector<std::vector<std::uint8_t>> packets;c.play.collectInput(c.play.context,t-armed,false,packets);
                sendInput(packets,t);
            }
            if(const auto range=recovery.rfiDue(t)) {
                const bool ok=sendControl(sc::sidControlReliable,ctl::frameInvalidation(range->first,range->second,0),t);
                if(recovery.rfiSent<=5)log("CLASSIC-PROBE stream recovery RFI frames=%llu..%llu sent=%d #%llu",(unsigned long long)range->first,(unsigned long long)range->second,ok,recovery.rfiSent);
            }
            if(recovery.idrDue(t)) {
                const bool ok=sendControl(sc::sidControlReliable,ctl::idrRequest(),t);
                if(recovery.idrSent<=5||recovery.idrSent%50==0)log("CLASSIC-PROBE stream recovery IDR request #%llu sent=%d waiting=%llums",recovery.idrSent,ok,(unsigned long long)((t-recovery.keyframeRequestedAt)/1000));
            }
        } else if(playing) {
            recovery.rfiDue(t); // keep the backstop timer running; the IDR stays armed until the channel opens
        }
        // Frame ACKs + QoS every 50 ms on control_channel_partially_reliable (one message per batch).
        if(playing&&channels.isOpen(sc::sidControlPartial)&&t-lastQos>=50000) {
            ctl::QosReport report;report.sequence=++qosSequence;report.senderFrame=lastSenderFrame;report.bytesReceived=static_cast<std::uint32_t>(completedBytes);
            report.clientTime90khz=static_cast<std::uint32_t>(((t-armed)/1000)*90);report.bandwidth=bandwidth.report(t);
            QosSnapshot current{reception.ssrc,reception.base.value_or(0),reception.highest,reception.received,reception.ssrc!=0};
            if(lastQosSnapshot.valid&&current.valid&&current.ssrc==lastQosSnapshot.ssrc&&current.highest>=lastQosSnapshot.highest&&current.received>=lastQosSnapshot.received) {
                const auto expected=current.highest-lastQosSnapshot.highest,received=current.received-lastQosSnapshot.received;
                if(expected)report.lossPerTenThousand=static_cast<std::uint16_t>((expected>received?expected-received:0)*10000/expected);
            }
            if(current.valid)lastQosSnapshot=current;
            const auto bytes=report.command();
            if(reportBatch.size()+bytes.size()>ctl::maxReportBytes)flushReports(t);
            reportBatch.insert(reportBatch.end(),bytes.begin(),bytes.end());
            flushReports(t);
            ++qosSent;lastQos=t;
            if(qosSent==1||qosSent%200==0)log("CLASSIC-STREAM qos #%llu acks=%llu estimateKbps=%u utilization=%u%% queueDelayUs=%u jitterUs=%u lossyFrames=%u loss=%u/10000 framesObserved=%u",
                qosSent,acksSent,report.bandwidth.estimateKbps,report.bandwidth.utilizationPercent,report.bandwidth.queueDelayUs,report.bandwidth.jitterUs,
                report.bandwidth.lossyFrames,report.lossPerTenThousand,bandwidth.framesObserved());
        }
        if(t-lastControlLog>=10000000&&association.established()) {
            lastControlLog=t;std::string codes;char c[32];
            for(const auto& [code,count]:controlCodes){std::snprintf(c,sizeof(c),"%s0x%04x:%llu",codes.empty()?"":" ",code,count);codes+=c;}
            log("CLASSIC-STREAM control stats in=%llu codes=[%s] keepalive=%llu qos=%llu acks=%llu rfi=%llu idr=%llu sendFailed=%llu sctp in=%llu out=%llu retx=%llu outstanding=%zu",
                controlIn,codes.c_str(),controlKeepalives,qosSent,acksSent,recovery.rfiSent,recovery.idrSent,controlSendFailed,association.stats.packetsIn,association.stats.packetsOut,association.stats.retransmits,association.outstanding());
        }
        flushSctp();
    };
    // One pass over both sockets; false on a socket error.
    // One assembled frame: frame ACK, loss recovery (RFI / IDR) and the decoder. Frames leave the
    // assembler in frame order, possibly several at once after a NACK retransmission.
    auto toSink=[&](const m::Frame& frame,std::uint64_t arrived) {
        if(sinkStarted&&!c.sink.frame(c.sink.context,frame.bytes.data(),frame.bytes.size(),frame.keyframe)) {
            ++sinkRejected;
            // The decoder waits for an IDR (decode error, queue overflow): ask for one now.
            if(!recovery.keyframeNeeded()) {
                recovery.requestKeyframe(arrived);
                if(++sinkRejectLogs<=5) {
                    SinkStats sink;if(c.sink.stats)c.sink.stats(c.sink.context,sink);
                    log("CLASSIC-PROBE stream decoder refused AU index=%u type=%d bytes=%zu nals=[%s] decoded=%u error=%d queue=%u/%u queueDrops=%u resets=%u: requesting IDR",
                        frame.index,frame.frameType,frame.bytes.size(),nalSummary(frame.bytes,config.hevc).c_str(),sink.decoded,sink.error,sink.queueDepth,sink.queuePeak,sink.queueDrops,sink.recoveryResets);
                }
            }
        }
    };
    // Paced release: the oldest waiting frame goes when the decoder queue is empty.
    auto feedSink=[&](std::uint64_t t) {
        while(!sinkBacklog.empty()) {
            if(sinkBacklog.size()<=16&&c.sink.stats) {
                SinkStats sink;c.sink.stats(c.sink.context,sink);
                if(sink.queueDepth)break;
            }
            const m::Frame frame=std::move(sinkBacklog.front());sinkBacklog.pop_front();
            toSink(frame,t);
        }
    };
    // burst: a later frame of one release (more than one frame left the assembler at once).
    auto handleFrame=[&](m::Frame& frame,std::uint64_t arrived,bool burst) {
        ++out.frames;if(frame.keyframe)++out.keyframes;
        if(!firstFrameAt)firstFrameAt=now();
        lastFrameAt=now();
        if(out.frames<=5||(frame.keyframe&&out.keyframes<=3))
            trace("CLASSIC-STREAM frame #%llu index=%u bytes=%zu packets=%u keyframe=%d type=%d head=%02x%02x%02x%02x%02x",out.frames,frame.index,frame.bytes.size(),frame.packets,
                frame.keyframe,frame.frameType,frame.bytes.empty()?0:frame.bytes[0],frame.bytes.size()>1?frame.bytes[1]:0,frame.bytes.size()>2?frame.bytes[2]:0,frame.bytes.size()>3?frame.bytes[3]:0,frame.bytes.size()>4?frame.bytes[4]:0);
        if(frame.keyframe&&out.keyframes>1&&++keyframeLogs<=10)
            log("CLASSIC-PROBE stream keyframe #%llu index=%u bytes=%zu type=%d (recovery requests=%llu idrSent=%llu)",out.keyframes,frame.index,frame.bytes.size(),frame.frameType,recovery.keyframeRequests,recovery.idrSent);
        // Frame ACK record (upstream CompletedFrameFeedback): first packet time from the transport origin.
        std::optional<double> firstMs;
        if(const auto at=firstPacketAt.find(frame.index);at!=firstPacketAt.end())firstMs=double(at->second-armed)/1000.0;
        for(auto it=firstPacketAt.begin();it!=firstPacketAt.end()&&static_cast<std::int32_t>(it->first-frame.index)<=0;)it=firstPacketAt.erase(it);
        while(firstPacketAt.size()>64)firstPacketAt.erase(firstPacketAt.begin());
        lastSenderFrame=frame.index;completedBytes+=frame.bytes.size();
        if(playing&&channels.isOpen(sc::sidControlPartial)) {
            const auto ack=ctl::frameAck(frame.index,firstMs,static_cast<std::uint32_t>(frame.bytes.size()));
            if(reportBatch.size()+ack.size()>ctl::maxReportBytes)flushReports(arrived);
            reportBatch.insert(reportBatch.end(),ack.begin(),ack.end());++acksSent;
        }
        // nvst_invalidation.rs: a frame-index gap or a loss inside the assembler withholds
        // frames until an I / intra-refresh / RefPicI frame; RFI then IDR go out on SID 0.
        const unsigned lossCount=assembler.dropped+assembler.malformed;
        const bool lossBefore=lossCount!=lastLossCount||packetIndexJumps!=jumpsAtLastFrame;
        const auto gapsBefore=recovery.gaps;
        const bool admitted=recovery.admit(frame.index,frame.frameType,frame.keyframe,lossBefore,arrived);
        if(recovery.gaps!=gapsBefore&&++gapLogs<=5)
            log("CLASSIC-PROBE stream frame gap #%llu before index=%u lossBefore=%d packetIndexJumps=%llu rtpLost=%lld assemblerLost=%u",recovery.gaps,frame.index,lossBefore,packetIndexJumps,
                reception.base?static_cast<long long>(reception.highest-*reception.base+1)-static_cast<long long>(reception.received):0LL,assembler.dropped);
        lastLossCount=lossCount;jumpsAtLastFrame=packetIndexJumps;
        if(!admitted){++withheld;return;}
        if(sinkStarted&&auLogs<5){++auLogs;trace("CLASSIC-PROBE stream AU #%llu index=%u type=%d key=%d bytes=%zu nals=[%s]",auLogs,frame.index,frame.frameType,frame.keyframe,frame.bytes.size(),nalSummary(frame.bytes,config.hevc).c_str());}
        if(config.hevc&&frame.keyframe&&hdrSeiLogs<2) {
            // HDR static metadata the seat sends (the PS5 scanout takes none; logged only).
            ++hdrSeiLogs;const auto sei=m::hdrSei(frame.bytes.data(),frame.bytes.size());
            log("CLASSIC-HDR keyframe index=%u SEI masteringDisplay=%d contentLightLevel=%d",frame.index,sei.mastering,sei.contentLight);
        }
        // A burst frame, or anything behind one still waiting, keeps frame order through the backlog.
        if(sinkStarted&&(burst||!sinkBacklog.empty())) {
            if(burst&&(++sinkPaced,++pacedLogs<=10))log("CLASSIC-NACK paced release frame=%u waiting=%zu",frame.index,sinkBacklog.size()+1);
            sinkBacklog.push_back(std::move(frame));
            sinkBacklogPeak=std::max<unsigned long long>(sinkBacklogPeak,sinkBacklog.size());
            return;
        }
        toSink(frame,arrived);
    };
    // Every frame that left the assembler with the first one: the first goes on directly, the
    // rest of the release is paced.
    auto handleReleased=[&](m::Frame* first,std::uint64_t t) {
        bool burst=false;
        if(first){handleFrame(*first,t,false);burst=true;}
        m::Frame frame;
        while(assembler.next(frame)){handleFrame(frame,t,burst);burst=true;}
        feedSink(t);
    };
    auto nackEligible=[&]{return nackEnabled&&playing&&association.established()&&channels.isOpen(sc::sidControlPartial);};
    // NACK (upstream send_pending_nack, private v2 dialect for Mjolnir video): while the seat can
    // hear us on control_channel_partially_reliable, the assembler holds frames behind an
    // incomplete one for ctl::nackHoldUs and the missing sequences go out as 0x0317, again
    // every RTT + 4 ms (at most clamp(52 ms / RTT, 1, 3) times). Then the frame is dropped and
    // the frame gap goes through RFI / IDR as before.
    auto driveNack=[&](std::uint64_t t) {
        const bool canNack=nackEligible();
        assembler.setNackHold(canNack?ctl::nackHoldUs:0);
        assembler.poll(t);
        handleReleased(nullptr,t);
        if(canNack) {
            const auto timing=ctl::nackTiming(rttKnown(t)?rttUs:std::nullopt);
            const auto request=assembler.nackDue(t,timing.retryUs,timing.attempts,ctl::maxNackPackets);
            if(!request.sequences.empty()) {
                std::vector<std::uint16_t> sequences;sequences.reserve(request.sequences.size());
                for(const auto s:request.sequences)sequences.push_back(static_cast<std::uint16_t>(s));
                // The attempt counts only once SCTP took it; a refused request stays due (the
                // hold deadline still bounds it).
                const bool ok=sendControl(sc::sidControlPartial,ctl::nack(0,sequences),t);
                if(ok)assembler.nackSent(request,t);
                else if(++nackSendFailed<=10)log("CLASSIC-NACK send refused frame=%u packets=%zu (SCTP outstanding=%zu), retrying",request.frame,request.sequences.size(),association.outstanding());
                if(ok&&(assembler.nackRequests<=10||assembler.nackRequests%100==0))
                    log("CLASSIC-NACK sent #%u frame=%u packets=%zu seqs=%llu..%llu attempt=%u/%u held=%llums rtt=%s sent=%d",assembler.nackRequests,request.frame,
                        request.sequences.size(),(unsigned long long)request.sequences.front(),(unsigned long long)request.sequences.back(),request.attempt,timing.attempts,
                        (unsigned long long)(request.heldUs/1000),rttText(t).c_str(),ok);
            }
        }
        m::FrameAssembler::NackOutcome outcome;
        while(assembler.nackOutcome(outcome)) {
            if(++nackOutcomeLogs<=10||nackOutcomeLogs%100==0)
                log("CLASSIC-NACK %s frame=%u held=%llums requested=%u retransmitted=%u (recovered %u, expired %u)",outcome.recovered?"recovered":"expired",outcome.frame,
                    (unsigned long long)(outcome.heldUs/1000),outcome.requested,outcome.retransmitted,assembler.nackRecovered,assembler.nackExpired);
        }
    };
    auto pump=[&]()->bool {
        const auto t=now();
        if(interactive&&!quit&&c.play.stopRequested&&c.play.stopRequested(c.play.context)){quit=true;log("CLASSIC-PROBE stream user quit after=%llums playing=%d",ms(armed),playing);}
        // NattHolePunch::SendPing (v6: USERNAME pingPayload:localUfrag, HMAC with the DESCRIBE password).
        if(t-lastVideoPing>=(videoPeerSeen?100000u:20000u)) {
            bool sent=false;
            if(pingVersion==6)sent=sendStun(videoSocket,pingText+":"+credentials.localUfrag,credentials.remotePassword,videoPeer,videoPeerPort);
            else sent=c.udp.send(c.udp.context,videoSocket,reinterpret_cast<const std::uint8_t*>(pingText.data()),pingText.size(),videoPeer,videoPeerPort);
            if(sent)++natt;
            if(natt<=2||!sent)trace("CLASSIC-STREAM video NATT send #%llu to %s:%u ok=%d shape=%s",natt,videoPeerIp.c_str(),videoPeerPort,sent,
                                  pingVersion==6?nattShape.c_str():"raw");
            lastVideoPing=t;
        }
        // Bundle hole punch (run_nvst_webrtc_bundle): before DTLS a burst of three binding
        // requests (USERNAME remote:local, remote password) every 20 ms, then the NATT ping whose
        // USERNAME is bundleNattRemoteUsername:local (ufrag+serverBundlePort, "PING" without it);
        // every 100 ms once DTLS is up. str0m's own ICE check (PRIORITY, ICE-CONTROLLING,
        // USE-CANDIDATE) goes along every 200 ms.
        const bool dtlsUp=useDtls&&endpoint.state()==dtls::State::connected;
        if(!unified&&t-lastBundlePing>=(dtlsUp?100000u:20000u)) {
            const auto iceUser=credentials.remoteUfrag+":"+credentials.localUfrag;
            const auto nattUser=(bundleUsername.empty()?std::string("PING"):bundleUsername)+":"+credentials.localUfrag;
            const bool controlling=t-lastControllingCheck>=200000;
            for(const auto target:bundleTargets()) {
                if(!dtlsUp)for(int i=0;i<3;++i)if(sendStun(sockets.bundle,iceUser,credentials.remotePassword,bundlePeer,target))++ice;
                if(sendStun(sockets.bundle,nattUser,credentials.remotePassword,bundlePeer,target))++bundleNatt;
                std::uint8_t tid[12];
                if(controlling&&randomBytes(tid,sizeof(tid))) {
                    rememberStun(tid);
                    const auto check=m::iceRequest(iceUser,credentials.remotePassword,tid,2130706431u,tiebreaker,true);
                    if(c.udp.send(c.udp.context,sockets.bundle,check.data(),check.size(),bundlePeer,target))++ice;
                    if(++controllingChecks<=2)trace("CLASSIC-STREAM bundle hole punch to %s:%u ice=%llu natt=%llu shape=%s",bundlePeerIp.c_str(),target,ice,bundleNatt,m::stunShape(check).c_str());
                }
            }
            if(controlling)lastControllingCheck=t;
            lastBundlePing=t;
        }
        // Upstream starts DTLS once the bundle saw real inbound STUN; we also start after 3 s
        // without it so a silent ICE peer still gets a ClientHello (logged).
        if(useDtls&&!dtlsStartedAt&&(bundlePeerSeen||t-armed>=3000000)) {
            dtlsStartedAt=t;
            log("CLASSIC-PROBE stream DTLS start after=%llums trigger=%s",(unsigned long long)((t-armed)/1000),bundlePeerSeen?"inbound-stun":"timeout");
        }
        driveDtls(t);
        // Hold eligibility before any packet: a SID 6 that driveControl() opened at the end of
        // the last pass already counts for these frames (0 = no hold while not eligible).
        assembler.setNackHold(nackEligible()?ctl::nackHoldUs:0);
        feedSink(t);
        // Video socket: drain what is queued.
        for(int burst=0;burst<512;++burst) {
            std::uint32_t ip=0;std::uint16_t port=0;
            const long n=c.udp.receive(c.udp.context,videoSocket,datagram.data(),datagram.size(),ip,port,burst?0:2);
            if(n<0)return false;
            if(!n)break;
            ++out.datagrams;if(!playing)++prePlay;
            const auto* d=datagram.data();const auto size=static_cast<std::size_t>(n);
            if(out.datagrams<=4)trace("CLASSIC-STREAM video datagram #%llu from=%s:%u bytes=%ld first=%02x%02x playing=%d",out.datagrams,dotted(ip).c_str(),port,n,d[0],size>1?d[1]:0,playing);
            if(ip!=videoPeer){++wrongSource;continue;}
            const auto stun=m::handleStun(d,size,credentials,ip,port,response);
            if(stun!=m::Stun::notStun) {
                if(stun==m::Stun::request&&!response.empty())c.udp.send(c.udp.context,videoSocket,response.data(),response.size(),ip,port);
                if(stun==m::Stun::success)stunAnswered(d,size);
                if(stun==m::Stun::invalid)++stunInvalid;
                else{if(!videoPeerSeen)log("CLASSIC-STREAM video peer answered STUN (%s) after %llums",stun==m::Stun::success?"success":"request",ms(armed));videoPeerSeen=true;++out.stunOk;}
                continue;
            }
            if(size>=4&&d[0]>>6==2&&d[1]>=192&&d[1]<=223){++rtcpIn;continue;}
            m::Rtp header;std::uint64_t index=0;
            if(!srtp.unprotect(d,size,header,payload,index)) {
                if(++out.decryptFailed<=4)log("CLASSIC-STREAM decrypt failed #%llu bytes=%zu rtp=%d",out.decryptFailed,size,m::parseRtp(d,size,header)?1:0);
                continue;
            }
            ++out.decrypted;out.bytes+=size;lastPacketAt=now();reception.record(header.ssrc,index);
            if(!header.hasNv){++noNv;continue;}
            const auto nv=m::parseNv(header.nv);
            if(out.decrypted<=6)trace("CLASSIC-STREAM packet #%llu bytes=%zu seq=%u pt=%u ssrc=%08x frame=%u packet=%u flags=%x block=%u/%u shard=%u/%u fec=%u%%",
                out.decrypted,size,header.sequence,header.payloadType,header.ssrc,nv.frameIndex,nv.packetIndex,nv.flags,nv.block,nv.lastBlock,nv.shard,nv.dataShards,nv.repairPercent);
            // The 24-bit stream packet index runs across frames (data and parity): a jump means
            // packets the socket never delivered (upstream FrameDiscontinuity).
            if(lastPacketIndex&&nv.packetIndex!=((*lastPacketIndex+1)&0xffffffu)) {
                ++packetIndexJumps;
                if(packetIndexJumps<=5)log("CLASSIC-STREAM packet index jump %u -> %u (frame=%u seq=%u)",*lastPacketIndex,nv.packetIndex,nv.frameIndex,header.sequence);
            }
            lastPacketIndex=nv.packetIndex;
            const auto arrived=now();
            if(nv.fec)bandwidth.observeParity(nv.frameIndex,static_cast<std::uint32_t>(index));
            else {
                bandwidth.observe(nv.frameIndex,static_cast<std::uint32_t>(index),header.timestamp,payload.size(),nv.startOfFrame(),nv.endOfFrame(),arrived);
                firstPacketAt.emplace(nv.frameIndex,arrived);
            }
            m::Frame frame;
            // FEC repair needs the whole decrypted packet: clear header + extension, then payload.
            const bool sharded=nv.dataShards&&nv.repairPercent;
            if(sharded){rawPacket.assign(d,d+header.payloadOffset);rawPacket.insert(rawPacket.end(),payload.begin(),payload.end());}
            const auto repairedBefore=assembler.fecRepaired;
            assembler.setNow(arrived);
            const bool completed=assembler.push(nv,index,payload.data(),payload.size(),frame,sharded?rawPacket.data():nullptr,sharded?rawPacket.size():0,header.payloadOffset);
            if(assembler.fecRepaired!=repairedBefore&&assembler.fecBlocksRepaired<=5)
                log("CLASSIC-STREAM fec repaired frame=%u block=%u shards=%u (total %u, failed %u)",nv.frameIndex,nv.block,assembler.fecRepaired-repairedBefore,assembler.fecRepaired,assembler.fecFailed);
            if(completed)handleReleased(&frame,arrived);
        }
        if(!unified)for(int burst=0;burst<64;++burst) {
            std::uint32_t ip=0;std::uint16_t port=0;
            const long n=c.udp.receive(c.udp.context,sockets.bundle,datagram.data(),datagram.size(),ip,port,0);
            if(n<0)return false;
            if(!n)break;
            ++bundleIn;const auto* d=datagram.data();const auto size=static_cast<std::size_t>(n);
            const auto stun=m::handleStun(d,size,credentials,ip,port,response);
            if(stun==m::Stun::request&&!response.empty())c.udp.send(c.udp.context,sockets.bundle,response.data(),response.size(),ip,port);
            if(stun==m::Stun::success)stunAnswered(d,size);
            if(!bundleActive&&ip==bundlePeer&&std::find(bundlePorts.begin(),bundlePorts.end(),port)!=bundlePorts.end()) {
                bundleActive=port;log("CLASSIC-PROBE stream bundle peer port %u answered first (after %llums)",port,ms(armed));
            }
            if(stun==m::Stun::request||stun==m::Stun::success){++bundleStun;if(!bundlePeerSeen)log("CLASSIC-STREAM bundle peer answered STUN (%s) after %llums",stun==m::Stun::success?"success":"request",ms(armed));bundlePeerSeen=true;}
            else if(stun==m::Stun::notStun&&d[0]>=20&&d[0]<=63){++bundleDtls;if(useDtls)endpoint.input(d,size);}
            else if(stun==m::Stun::notStun&&size>=12&&d[0]>>6==2) {
                if(d[1]>=192&&d[1]<=223){++bundleRtcp;continue;}
                // Audio: SRTP (DTLS-SRTP keys) Opus 111 / RED 63 from the seat.
                if(!audioReceiver){++audioPreKeys;continue;}
                m::Rtp header;m::Bytes opus;
                if(!audioReceiver->unprotect(d,size,header,opus)) {
                    if(++audioDecryptFailed<=4)log("CLASSIC-STREAM audio decrypt failed #%llu bytes=%zu pt=%u authFailed=%llu",audioDecryptFailed,size,d[1]&0x7fu,audioReceiver->authFailed);
                    continue;
                }
                if(header.payloadType!=audio::opusPayload&&header.payloadType!=audio::redPayload){if(++audioOther<=4)log("CLASSIC-STREAM bundle RTP pt=%u ssrc=%08x bytes=%zu (not audio)",header.payloadType,header.ssrc,size);continue;}
                ++out.audioPackets;
                if(audioSsrc!=header.ssrc){if(audioSsrc)log("CLASSIC-STREAM audio ssrc changed %08x -> %08x",audioSsrc,header.ssrc);audioSsrc=header.ssrc;}
                if(++audioLogs<=3)trace("CLASSIC-PROBE stream audio packet #%llu seq=%u pt=%u ts=%u ssrc=%08x opus=%zu playing=%d",out.audioPackets,header.sequence,header.payloadType,header.timestamp,header.ssrc,opus.size(),playing);
                if(audioStarted&&c.sink.audio)c.sink.audio(c.sink.context,opus.data(),opus.size(),header.sequence,header.payloadType,header.timestamp);
            }
            else if(stun==m::Stun::notStun)++other;
            if(bundleIn<=6)trace("CLASSIC-STREAM bundle datagram #%llu from=%s:%u bytes=%ld first=%02x stun=%d",bundleIn,dotted(ip).c_str(),port,n,d[0],static_cast<int>(stun));
        }
        driveDtls(now());
        driveNack(now());
        driveControl(now());
        const auto t2=now();
        // SrtcpSender::poll_receiver_report: once per second after the media SSRC is known.
        if(sendReports&&reception.ssrc&&t2-lastReport>=1000000) {
            const std::uint64_t expected=reception.highest-*reception.base+1;
            const auto lost=static_cast<long long>(expected)-static_cast<long long>(reception.received);
            const auto expectedInterval=expected-reception.priorExpected,receivedInterval=reception.received-reception.priorReceived;
            reception.priorExpected=expected;reception.priorReceived=reception.received;
            const std::uint8_t fraction=expectedInterval&&expectedInterval>receivedInterval?static_cast<std::uint8_t>(std::min<std::uint64_t>(255,((expectedInterval-receivedInterval)<<8)/expectedInterval)):0;
            const auto rr=m::srtcpReceiverReport(keys,srtcpIndex++,reception.ssrc,fraction,static_cast<std::int32_t>(std::clamp<long long>(lost,-0x800000,0x7fffff)),
                                                 static_cast<std::uint32_t>(reception.highest),0);
            if(c.udp.send(c.udp.context,videoSocket,rr.data(),rr.size(),videoPeer,videoPeerPort))++reports;
            lastReport=t2;
        }
        // The keepalive drains the RTSP buffer, so never while an exchange waits for its reply.
        if(!inExchange&&c.keepalive&&t2-lastKeepalive>=2000000){c.keepalive();lastKeepalive=t2;}
        if(playing&&c.play.stats&&t2-lastLive>=1000000) {
            // In-stream overlay: rates over the last second.
            SinkStats sink;if(sinkStarted&&c.sink.stats)c.sink.stats(c.sink.context,sink);
            const double seconds=double(t2-lastLive)/1e6;
            LiveStats live;live.width=sink.width>0?static_cast<unsigned>(sink.width):config.width;live.height=sink.height>0?static_cast<unsigned>(sink.height):config.height;
            live.targetFps=config.fps;live.hevc=config.hevc;live.bitDepth=config.hevc?config.bitDepth:8;
            live.hdrRequested=hdrAnnounced;live.hdr=sink.hdr;
            live.receivedFps=double(out.frames-liveFrames)/seconds;
            live.decodedFps=double(sink.decoded-liveDecoded)/seconds;live.presentedFps=double(sink.presented-livePresented)/seconds;
            live.kbps=static_cast<unsigned>(double(out.bytes-liveBytes)*8/1000/seconds);
            live.frames=out.frames;live.lostFrames=assembler.dropped+assembler.malformed+recovery.gaps;
            live.fecRepaired=assembler.fecRepaired;live.rfi=recovery.rfiSent;live.idr=recovery.idrSent;live.audioChannels=sink.audioChannels;
            c.play.stats(c.play.context,live);
            liveFrames=out.frames;liveDecoded=sink.decoded;livePresented=sink.presented;liveBytes=out.bytes;lastLive=t2;
        }
        if(t2-lastStats>=5000000) {
            SinkStats sink;if(sinkStarted&&c.sink.stats)c.sink.stats(c.sink.context,sink);
            if(sink.hdr!=lastHdr) {
                lastHdr=sink.hdr;
                log("CLASSIC-HDR on screen t=%llus: %s (announced HDR=%d)",(unsigned long long)((t2-armed)/1000000),
                    sink.hdr==1?"HDR10 (PQ BT.2020, HDR scanout)":sink.hdr==0?"SDR (BT.709, SDR scanout)":"no picture yet",hdrAnnounced?1:0);
            }
            log("CLASSIC-STREAM stats t=%llus playing=%d datagrams=%llu decrypted=%llu failed=%llu frames=%llu (+%llu) keyframes=%llu fec=%u fecRepaired=%u lostFrames=%u malformed=%u rr=%llu natt=%llu stunOk=%llu bundle=%llu/%llu dtls=%d in=%llu out=%llu decoded=%u presented=%u decodeError=%d",
                (unsigned long long)((t2-armed)/1000000),playing,out.datagrams,out.decrypted,out.decryptFailed,out.frames,out.frames-statsFrames,out.keyframes,assembler.fecPackets,assembler.fecRepaired,
                assembler.dropped,assembler.malformed,reports,natt,out.stunOk,bundleIn,bundleStun,static_cast<int>(useDtls?endpoint.state():dtls::State::idle),bundleDtls,dtlsSent,
                sink.decoded,sink.presented,sink.error);
            log("CLASSIC-STREAM recovery t=%llus sinkRejected=%llu withheld=%llu gaps=%llu pktJumps=%llu rtpLost=%lld keyframeNeeded=%d rfi=%llu idr=%llu recovered=I%llu/IR%llu/RPI%llu queue=%u peak=%u queueDrops=%u resets=%u decodeCalls=%u sctp=%d ch0=%d ch6=%d ctlIn=%llu qos=%llu acks=%llu",
                (unsigned long long)((t2-armed)/1000000),sinkRejected,withheld,recovery.gaps,packetIndexJumps,
                reception.base?static_cast<long long>(reception.highest-*reception.base+1)-static_cast<long long>(reception.received):0LL,
                recovery.keyframeNeeded(),recovery.rfiSent,recovery.idrSent,recovery.recoveredI,recovery.recoveredIntraRefresh,recovery.recoveredRefPicI,
                sink.queueDepth,sink.queuePeak,sink.queueDrops,sink.recoveryResets,sink.decodeCalls,association.established(),channels.isOpen(sc::sidControlReliable),
                channels.isOpen(sc::sidControlPartial),controlIn,qosSent,acksSent);
            log("CLASSIC-NACK t=%llus enabled=%d hold=%llums held=%u requests=%u packets=%u retransmitted=%u recovered=%u expired=%u unknown=%u sendFailed=%llu lostFrames=%u rtt=%s rttSamples=%llu paced=%llu backlogPeak=%llu",
                (unsigned long long)((t2-armed)/1000000),nackEnabled,(unsigned long long)(assembler.nackHold()/1000),assembler.nackHeld,assembler.nackRequests,assembler.nackPackets,
                assembler.nackRetransmitted,assembler.nackRecovered,assembler.nackExpired,assembler.nackUnknown,nackSendFailed,assembler.dropped,rttText(t2).c_str(),rttSamples,sinkPaced,sinkBacklogPeak);
            log("CLASSIC-STREAM audio t=%llus packets=%llu decryptFailed=%llu preKeys=%llu other=%llu rtcp=%llu started=%d decoderPackets=%u errors=%u samples=%u concealed=%u underruns=%u queue=%u channels=%u",
                (unsigned long long)((t2-armed)/1000000),out.audioPackets,audioDecryptFailed,audioPreKeys,audioOther,bundleRtcp,audioStarted,
                sink.audioPackets,sink.audioErrors,sink.audioSamples,sink.audioConcealed,sink.audioUnderruns,sink.audioQueue,sink.audioChannels);
            if(interactive&&t2-lastInputStats>=10000000) {
                lastInputStats=t2;
                log("CLASSIC-STREAM input t=%llus ready=%d sent=%llu sony=%llu [%s] rejected=%llu rumble=%llu",(unsigned long long)((t2-armed)/1000000),inputReadyNotified,out.inputPackets,sonyReportsSent,inputSummary().c_str(),inputErrors,out.rumble);
            }
            statsFrames=out.frames;lastStats=t2;
        }
        return true;
    };
    // wait_authenticated_transport: DTLS before PLAY, at most 20 s.
    if(useDtls) {
        const auto until=armed+20000000;
        while(!quit&&now()<until&&now()<deadline&&endpoint.state()!=dtls::State::connected&&endpoint.state()!=dtls::State::failed)
            if(!pump()){socketError=true;break;}
        if(endpoint.state()!=dtls::State::connected)
            log("CLASSIC-PROBE stream DTLS not connected before PLAY (state=%d after %llums, bundleIn=%llu stun=%llu dtlsIn=%llu dtlsOut=%llu): %s",
                static_cast<int>(endpoint.state()),ms(armed),bundleIn,bundleStun,bundleDtls,dtlsSent,interactive?"not playable":"sending PLAY anyway (probe)");
    }
    if(socketError)STOP("UDP socket error before PLAY");
    if(quit){out.userQuit=true;STOP("user quit before PLAY");}
    // A playable session needs the bundle (input, audio, control); only the probe goes on video only.
    if(interactive&&!useDtls)STOP("the control connection is not available (%s)",unified?"unified socket":"no DTLS certificate");
    if(interactive&&endpoint.state()!=dtls::State::connected)
        STOP("the control connection did not come up (DTLS %s)",endpoint.lastError()==dtls::errorPeerFingerprint?"certificate mismatch":endpoint.state()==dtls::State::failed?"failed":"timed out");
    if(!disablePlay) {
        auto headers=c.common;headers.emplace_back("Session",c.session);
        rtsp::Response response;
        // The receivers keep running while PLAY is in flight (the server may hold its reply).
        inExchange=true;
        if(c.idle)*c.idle=[&]{if(!socketError&&!pump())socketError=true;};
        const bool answered=c.exchange("PLAY",c.target,headers,"",response,20000);
        if(c.idle)*c.idle=nullptr;
        inExchange=false;
        if(quit){out.userQuit=true;STOP("user quit during PLAY");}
        if(!answered){log("CLASSIC-PROBE stream PLAY no answer: datagrams=%llu prePlay=%llu bundleIn=%llu dtls=%d",out.datagrams,prePlay,bundleIn,static_cast<int>(useDtls?endpoint.state():dtls::State::idle));STOP("PLAY got no answer");}
        out.play=response.status;log("CLASSIC-PROBE stream PLAY status=%d after=%llums prePlayDatagrams=%llu",response.status,ms(armed),prePlay);
        if(response.status!=200)STOP("PLAY failed with status %d",response.status);
    } else {out.play=0;log("CLASSIC-PROBE stream PLAY skipped (disablePlay=1)");}

    sinkStarted=c.sink.start&&c.sink.start(c.sink.context,config.hevc,hdrAnnounced,config.width,config.height,config.fps);
    log("CLASSIC-PROBE stream decoder %s codec=%s%s %ux%u@%u",sinkStarted?"started":"unavailable (counting frames only)",config.hevc?"HEVC":"H264",hdrAnnounced?" HDR10":"",config.width,config.height,config.fps);
    if(sinkStarted&&c.sink.audioStart&&c.sink.audio) {
        audioStarted=c.sink.audioStart(c.sink.context,audio::opusPayload,audio::redPayload,config.audioChannels);
        log("CLASSIC-PROBE stream audio decoder %s (opus pt=%u red=%u channels=%u 48 kHz, keys=%d)",audioStarted?"started":"unavailable",audio::opusPayload,audio::redPayload,
            config.audioChannels,audioReceiver.has_value());
    }
    playing=true;started=now();
    bool pictureShown=false;std::uint64_t lastPictureCheck=0;
    for(;;) {
        const auto t=now();
        if(t>=deadline)break;
        if(quit){stopReason="user quit";out.userQuit=true;break;}
        if(out.serverEnded) {
            // An idle warning shortly before means the seat timed out for inactivity.
            if(idleWarnedAt&&t-idleWarnedAt<=(std::uint64_t(idleSeconds)+120)*1000000)
                std::snprintf(endReason,sizeof(endReason),"the cloud ended the session after the idle timeout (no input)");
            else if(terminationCode)std::snprintf(endReason,sizeof(endReason),"the cloud ended the session (code 0x%08x)",terminationCode);
            else std::snprintf(endReason,sizeof(endReason),"the cloud ended the session");
            stopReason=endReason;break;
        }
        // Playable: the startup deadline holds until a picture is on screen (packets that never
        // complete a frame do not count); the probe only needs authenticated video.
        const bool deadlinePassed=t-started>=std::uint64_t(config.startupMs)*1000;
        // Refreshed every 250 ms, and once more right before the deadline is applied: a picture
        // shown since the last refresh must not end the session.
        if(interactive&&!pictureShown&&sinkStarted&&c.sink.stats&&(deadlinePassed||t-lastPictureCheck>=250000)) {
            lastPictureCheck=t;SinkStats sink;c.sink.stats(c.sink.context,sink);pictureShown=sink.presented>0;
        }
        const bool startedOk=interactive&&sinkStarted&&c.sink.stats?pictureShown:out.decrypted>0;
        if(!startedOk&&deadlinePassed){
            std::snprintf(endReason,sizeof(endReason),out.decrypted?"no picture within %u s of PLAY":"no video arrived within %u s of PLAY",config.startupMs/1000);stopReason=endReason;break;
        }
        // Playable: losing the bundle (DTLS close/alert, SCTP ABORT/SHUTDOWN) leaves dead input.
        if(interactive&&(endpoint.state()!=dtls::State::connected||(sctpWasEstablished&&!association.established()))) {
            std::snprintf(endReason,sizeof(endReason),"the control connection closed (%s)",endpoint.state()!=dtls::State::connected?"DTLS":"SCTP");
            stopReason=endReason;break;
        }
        if(out.decrypted&&t-lastPacketAt>=std::uint64_t(config.stallMs)*1000){
            std::snprintf(endReason,sizeof(endReason),"no video packets for %u s (connection lost)",config.stallMs/1000);stopReason=endReason;break;
        }
        if(!pump()){stopReason="socket error";break;}
    }
    if(inputReadyNotified) {
        // Release held keys, buttons and the pad, then give SCTP a moment to deliver them.
        inputClosed=true;
        if(sonyAttached) {
            removeSony(now());
            sonyAttached=false;lastSony.reset();inputCodec.setRichSlotMask(0);
            if(c.play.sonyMode)c.play.sonyMode(c.play.context,false);
        }
        std::vector<std::vector<std::uint8_t>> packets;c.play.collectInput(c.play.context,now()-armed,true,packets);
        sendInput(packets,now());flushSctp();
        const auto until=now()+150000;
        while(now()<until&&association.outstanding())if(!pump())break;
        if(c.play.inputReady)c.play.inputReady(c.play.context,false);
        log("CLASSIC-PROBE stream input released packets=%zu outstanding=%zu",packets.size(),association.outstanding());
    }
    if(sinkStarted&&c.sink.stats)c.sink.stats(c.sink.context,out.sink);
    if(sinkStarted&&c.sink.stop)c.sink.stop(c.sink.context);
    const auto elapsed=now()-started;
    if(out.frames>1&&lastFrameAt>firstFrameAt)out.fps=double(out.frames-1)*1e6/double(lastFrameAt-firstFrameAt);
    out.width=static_cast<unsigned>(out.sink.width);out.height=static_cast<unsigned>(out.sink.height);
    log("CLASSIC-PROBE stream end reason=\"%s\" after=%llums datagrams=%llu decrypted=%llu decryptFailed=%llu wrongSource=%llu stunOk=%llu stunInvalid=%llu rtcpIn=%llu noNv=%llu natt=%llu ice=%llu rr=%llu bundleIn=%llu bundleStun=%llu bundleDtls=%llu dtlsOut=%llu dtlsApp=%llu prePlay=%llu other=%llu",
        stopReason,(unsigned long long)(elapsed/1000),out.datagrams,out.decrypted,out.decryptFailed,wrongSource,out.stunOk,stunInvalid,rtcpIn,noNv,natt,ice,reports,bundleIn,bundleStun,bundleDtls,dtlsSent,bundleApp,prePlay,other);
    log("CLASSIC-PROBE stream fec packets=%u repaired=%u blocks=%u failed=%u",assembler.fecPackets,assembler.fecRepaired,assembler.fecBlocksRepaired,assembler.fecFailed);
    log("CLASSIC-PROBE stream nack enabled=%d held=%u requests=%u packets=%u retransmitted=%u recovered=%u expired=%u unknown=%u sendFailed=%llu rtt=%s rttSamples=%llu paced=%llu backlogPeak=%llu",
        nackEnabled,assembler.nackHeld,assembler.nackRequests,assembler.nackPackets,assembler.nackRetransmitted,assembler.nackRecovered,assembler.nackExpired,assembler.nackUnknown,
        nackSendFailed,rttText(now()).c_str(),rttSamples,sinkPaced,sinkBacklogPeak);
    log("CLASSIC-PROBE stream frames=%llu keyframes=%llu fps=%.1f bytes=%llu fecPackets=%u lostFrames=%u malformed=%u stale=%u sinkRejected=%llu decoded=%u presented=%u decoderDropped=%u idr=%u decodeError=%d decoded=%dx%d",
        out.frames,out.keyframes,out.fps,out.bytes,assembler.fecPackets,assembler.dropped,assembler.malformed,assembler.stale,sinkRejected,
        out.sink.decoded,out.sink.presented,out.sink.dropped,out.sink.idr,out.sink.error,out.sink.width,out.sink.height);
    {
        std::string codes;char cc[32];
        for(const auto& [code,count]:controlCodes){std::snprintf(cc,sizeof(cc),"%s0x%04x:%llu",codes.empty()?"":" ",code,count);codes+=cc;}
        log("CLASSIC-PROBE stream recovery gaps=%llu withheld=%llu pktJumps=%llu rfi=%llu idr=%llu keyframeRequests=%llu backstops=%llu recovered=I%llu/IR%llu/RPI%llu keyframes=%llu sinkRejected=%llu",
            recovery.gaps,withheld,packetIndexJumps,recovery.rfiSent,recovery.idrSent,recovery.keyframeRequests,recovery.backstops,recovery.recoveredI,recovery.recoveredIntraRefresh,
            recovery.recoveredRefPicI,out.keyframes,sinkRejected);
        const auto bw=bandwidth.report(now());
        log("CLASSIC-PROBE stream control sctp=%d channelsOpen=%zu inputVersion=%d activation=%d in=%llu codes=[%.200s] keepalive=%llu qos=%llu acks=%llu estimateKbps=%u sctpIn=%llu sctpOut=%llu retx=%llu badChecksum=%llu",
            association.established(),static_cast<std::size_t>(std::count_if(channels.channels().begin(),channels.channels().end(),[](const sc::DataChannels::Channel& ch){return ch.open;})),
            inputVersion?static_cast<int>(*inputVersion):-1,activationSent,controlIn,codes.c_str(),controlKeepalives,qosSent,acksSent,bw.estimateKbps,
            association.stats.packetsIn,association.stats.packetsOut,association.stats.retransmits,association.stats.badChecksum);
    }
    log("CLASSIC-PROBE stream audio packets=%llu decryptFailed=%llu authFailed=%llu preKeys=%llu other=%llu rtcp=%llu started=%d decoderPackets=%u errors=%u samples=%u concealed=%u underruns=%u",
        out.audioPackets,audioDecryptFailed,audioReceiver?audioReceiver->authFailed:0ULL,audioPreKeys,audioOther,bundleRtcp,audioStarted,
        out.sink.audioPackets,out.sink.audioErrors,out.sink.audioSamples,out.sink.audioConcealed,out.sink.audioUnderruns);
    if(interactive)log("CLASSIC-PROBE stream input ready=%d sent=%llu sony=%llu [%s] rejected=%llu rumble=%llu userQuit=%d serverEnded=%d",
        inputReadyNotified,out.inputPackets,sonyReportsSent,inputSummary().c_str(),inputErrors,out.rumble,out.userQuit,out.serverEnded);
    std::snprintf(out.reason,sizeof(out.reason),"%s",stopReason);
    std::snprintf(out.message,sizeof(out.message),"%s: %llu frames (%llu key) %.1f fps, decoded %u presented %u %dx%d",stopReason,out.frames,out.keyframes,out.fps,
                  out.sink.decoded,out.sink.presented,out.sink.width,out.sink.height);
    return out;
#undef STOP
}
}
