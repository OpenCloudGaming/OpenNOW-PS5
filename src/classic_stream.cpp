// SPDX-License-Identifier: GPL-3.0-or-later
// Follows upstream OpenNOW f9f59c83 nvst_rtsp.rs prepare_on_endpoint / setup_video_sweep /
// PreparedNvstRtspSession::finish and nvst.rs run_nvst_video_receiver (see classic_stream.hpp).
// Never logs keys, ICE credentials, ping payloads or the session ID.
#include "classic_stream.hpp"
#include "classic_media.hpp"
#include "random.hpp"
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <optional>
#include <utility>
#include <vector>
namespace opennow::classic::stream {
namespace m=opennow::classic::media;
namespace {
struct Log {
    const Context& c;
    void operator()(const char* format,...) const __attribute__((format(printf,2,3))) {
        if(!c.note)return;char line[512];va_list args;va_start(args,format);std::vsnprintf(line,sizeof(line),format,args);va_end(args);c.note(c.noteContext,line);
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
// RFC 3550 reception statistics for the receiver report.
struct Reception {
    std::uint32_t ssrc=0;std::optional<std::uint64_t> base;std::uint64_t highest=0;std::uint64_t received=0;
    std::uint64_t priorExpected=0,priorReceived=0;
    void record(std::uint32_t s,std::uint64_t index){if(!ssrc)ssrc=s;if(!base)base=index;highest=std::max(highest,index);++received;}
};
}
Outcome run(const Context& c,const std::string& describe,const Config& config) {
    Outcome out;const Log log{c};
#define STOP(...) do{std::snprintf(out.message,sizeof(out.message),__VA_ARGS__);log("CLASSIC-PROBE stream stop: %s",out.message);return out;}while(0)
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
    const auto qos=m::qosOffers(describe);
    log("CLASSIC-PROBE stream describe control=%s ping=%d remoteUfrag=%d remotePassword=%d remoteFingerprint=%d disablePlay=%d rtcpOnSctp=%d unified=%d qos=%d/%d/%d",
        control.c_str(),describedPing,remoteUfrag?1:0,remotePassword?1:0,remoteFingerprint?1:0,disablePlay,describedRtcpOnSctp,describedUnified,qos.feedback,qos.timings,qos.blobStats);

    Sockets sockets(c.udp,log);
    if(!sockets.reserve())STOP("could not reserve the UDP video/bundle pair");
    const auto mjolnirPort=c.udp.port(c.udp.context,sockets.video),bundlePort=c.udp.port(c.udp.context,sockets.bundle);
    log("CLASSIC-PROBE stream sockets video=%u bundle=%u",mjolnirPort,bundlePort);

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
            if(!c.exchange("SETUP",candidates[i],setupHeaders,"",response,10000))STOP("SETUP got no answer (candidate %zu)",i+1);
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
    const auto fingerprint=fingerprintText();
    if(credentials.localUfrag.empty()||credentials.localPassword.empty()||fingerprint.empty())STOP("no entropy for ICE credentials");

    m::AnnounceParams params;
    params.width=config.width;params.height=config.height;params.fps=config.fps;params.bitrateKbps=config.bitrateKbps;
    params.bitStreamFormat=config.hevc?1:0;params.bitDepth=config.hevc?config.bitDepth:8;
    params.keyHex=keyHex;params.keyId=keyId;params.bundlePort=bundlePort;params.videoPort=videoPeerPort;params.localAddress=localAddress;
    params.ufrag=credentials.localUfrag;params.password=credentials.localPassword;params.fingerprint=fingerprint;
    params.rtcpOnSctp=config.keepServerRtcpOnSctp&&describedRtcpOnSctp;params.qosTimingsV5=qos.v5();params.unifiedSocket=unified;
    const auto announce=m::omitServerAnnounce(m::negotiatedAnnounce(m::buildAnnounce(params),describe),describe);
    log("CLASSIC-PROBE stream ANNOUNCE %ux%u@%u format=%d bitDepth=%u bitrate=%u rtcpOnSctp=%d (server %d) unified=%d qosV5=%d serverKey=%d srtp=%s bytes=%zu",
        params.width,params.height,params.fps,params.bitStreamFormat,params.bitDepth,params.bitrateKbps,params.rtcpOnSctp,describedRtcpOnSctp,unified,params.qosTimingsV5,serverKey,profile.c_str(),announce.size());
    {
        auto headers=c.common;headers.emplace_back("Session",c.session);headers.emplace_back("Content-Type","application/sdp");
        rtsp::Response response;
        if(!c.exchange("ANNOUNCE",c.target,headers,announce,response,10000))STOP("ANNOUNCE got no answer");
        out.announce=response.status;
        log("CLASSIC-PROBE stream ANNOUNCE status=%d body=%zu",response.status,response.body.size());
        if(response.status!=200)STOP("server refused ANNOUNCE with status %d",response.status);
    }
    if(!disablePlay) {
        auto headers=c.common;headers.emplace_back("Session",c.session);
        rtsp::Response response;
        if(!c.exchange("PLAY",c.target,headers,"",response,10000))STOP("PLAY got no answer");
        out.play=response.status;log("CLASSIC-PROBE stream PLAY status=%d",response.status);
        if(response.status!=200)STOP("PLAY failed with status %d",response.status);
    } else {out.play=0;log("CLASSIC-PROBE stream PLAY skipped (disablePlay=1)");}

    const bool sinkStarted=c.sink.start&&c.sink.start(c.sink.context,config.hevc,config.width,config.height,config.fps);
    log("CLASSIC-PROBE stream decoder %s codec=%s %ux%u@%u",sinkStarted?"started":"unavailable (counting frames only)",config.hevc?"HEVC":"H264",config.width,config.height,config.fps);

    // run_nvst_video_receiver, bounded.
    m::SrtpReceiver srtp(keys);m::FrameAssembler assembler(config.hevc);Reception reception;
    const bool sendReports=!params.rtcpOnSctp;
    const auto started=now();const auto deadline=started+std::uint64_t(config.streamMs)*1000;
    std::uint64_t lastVideoPing=0,lastBundlePing=0,lastReport=0,lastKeepalive=started,lastStats=started,firstFrameAt=0,lastFrameAt=0,lastPacketAt=0;
    bool videoPeerSeen=false,bundlePeerSeen=false;
    unsigned long long natt=0,ice=0,bundleIn=0,bundleStun=0,bundleDtls=0,wrongSource=0,stunInvalid=0,rtcpIn=0,other=0,reports=0,noNv=0,sinkRejected=0;
    unsigned long long statsFrames=0;std::uint32_t srtcpIndex=0;
    std::vector<std::uint8_t> datagram(65536);m::Bytes payload,response;
    const char* stopReason="time limit reached";
    auto sendStun=[&](int socket,const std::string& username,const std::string& key,std::uint32_t ip,std::uint16_t port) {
        std::uint8_t tid[12];if(!randomBytes(tid,sizeof(tid)))return false;
        const auto packet=m::stunRequest(username,key,tid);
        return c.udp.send(c.udp.context,socket,packet.data(),packet.size(),ip,port);
    };
    for(;;) {
        const auto t=now();
        if(t>=deadline)break;
        if(!out.decrypted&&t-started>=std::uint64_t(config.startupMs)*1000){stopReason="no video within the startup window";break;}
        if(out.decrypted&&t-lastPacketAt>=std::uint64_t(config.stallMs)*1000){stopReason="video stopped";break;}
        // NattHolePunch::SendPing (v6: USERNAME pingPayload:localUfrag, HMAC with the DESCRIBE password).
        if(t-lastVideoPing>=(videoPeerSeen?100000u:20000u)) {
            if(pingVersion==6){if(sendStun(videoSocket,pingText+":"+credentials.localUfrag,credentials.remotePassword,videoPeer,videoPeerPort))++natt;}
            else if(c.udp.send(c.udp.context,videoSocket,reinterpret_cast<const std::uint8_t*>(pingText.data()),pingText.size(),videoPeer,videoPeerPort))++natt;
            lastVideoPing=t;
        }
        // Bundle: ICE binding (remote:local) + NATT, as run_nvst_webrtc_bundle does before DTLS.
        if(!unified&&t-lastBundlePing>=(bundlePeerSeen?100000u:20000u)) {
            if(sendStun(sockets.bundle,credentials.remoteUfrag+":"+credentials.localUfrag,credentials.remotePassword,bundlePeer,bundlePeerPort))++ice;
            if(pingVersion==6)sendStun(sockets.bundle,pingText+":"+credentials.localUfrag,credentials.remotePassword,bundlePeer,bundlePeerPort);
            lastBundlePing=t;
        }
        // Video socket: drain what is queued.
        for(int burst=0;burst<512;++burst) {
            std::uint32_t ip=0;std::uint16_t port=0;
            const long n=c.udp.receive(c.udp.context,videoSocket,datagram.data(),datagram.size(),ip,port,burst?0:2);
            if(n<0){stopReason="video socket error";goto finished;}
            if(!n)break;
            ++out.datagrams;const auto* d=datagram.data();const auto size=static_cast<std::size_t>(n);
            if(out.datagrams<=4)log("CLASSIC-STREAM video datagram #%llu from=%s:%u bytes=%ld first=%02x%02x",out.datagrams,dotted(ip).c_str(),port,n,d[0],size>1?d[1]:0);
            if(ip!=videoPeer){++wrongSource;continue;}
            const auto stun=m::handleStun(d,size,credentials,ip,port,response);
            if(stun!=m::Stun::notStun) {
                if(stun==m::Stun::request&&!response.empty())c.udp.send(c.udp.context,videoSocket,response.data(),response.size(),ip,port);
                if(stun==m::Stun::invalid)++stunInvalid;
                else{if(!videoPeerSeen)log("CLASSIC-STREAM video peer answered STUN (%s) after %llums",stun==m::Stun::success?"success":"request",(unsigned long long)((now()-started)/1000));videoPeerSeen=true;++out.stunOk;}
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
            if(out.decrypted<=6)log("CLASSIC-STREAM packet #%llu bytes=%zu seq=%u pt=%u ssrc=%08x frame=%u packet=%u flags=%x block=%u/%u shard=%u/%u fec=%u%%",
                out.decrypted,size,header.sequence,header.payloadType,header.ssrc,nv.frameIndex,nv.packetIndex,nv.flags,nv.block,nv.lastBlock,nv.shard,nv.dataShards,nv.repairPercent);
            m::Frame frame;
            if(!assembler.push(nv,index,payload.data(),payload.size(),frame))continue;
            ++out.frames;if(frame.keyframe)++out.keyframes;
            if(!firstFrameAt)firstFrameAt=now();
            lastFrameAt=now();
            if(out.frames<=5||(frame.keyframe&&out.keyframes<=3))
                log("CLASSIC-STREAM frame #%llu index=%u bytes=%zu packets=%u keyframe=%d type=%d head=%02x%02x%02x%02x%02x",out.frames,frame.index,frame.bytes.size(),frame.packets,
                    frame.keyframe,frame.frameType,frame.bytes[0],frame.bytes.size()>1?frame.bytes[1]:0,frame.bytes.size()>2?frame.bytes[2]:0,frame.bytes.size()>3?frame.bytes[3]:0,frame.bytes.size()>4?frame.bytes[4]:0);
            if(sinkStarted&&!c.sink.frame(c.sink.context,frame.bytes.data(),frame.bytes.size(),frame.keyframe))++sinkRejected;
        }
        if(!unified)for(int burst=0;burst<32;++burst) {
            std::uint32_t ip=0;std::uint16_t port=0;
            const long n=c.udp.receive(c.udp.context,sockets.bundle,datagram.data(),datagram.size(),ip,port,0);
            if(n<=0)break;
            ++bundleIn;const auto* d=datagram.data();const auto size=static_cast<std::size_t>(n);
            const auto stun=m::handleStun(d,size,credentials,ip,port,response);
            if(stun==m::Stun::request&&!response.empty())c.udp.send(c.udp.context,sockets.bundle,response.data(),response.size(),ip,port);
            if(stun==m::Stun::request||stun==m::Stun::success){++bundleStun;if(!bundlePeerSeen)log("CLASSIC-STREAM bundle peer answered STUN (%s) after %llums",stun==m::Stun::success?"success":"request",(unsigned long long)((now()-started)/1000));bundlePeerSeen=true;}
            else if(d[0]>=20&&d[0]<=63)++bundleDtls;
            if(bundleIn<=4)log("CLASSIC-STREAM bundle datagram #%llu from=%s:%u bytes=%ld first=%02x stun=%d",bundleIn,dotted(ip).c_str(),port,n,d[0],static_cast<int>(stun));
        }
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
        if(c.keepalive&&t2-lastKeepalive>=2000000){c.keepalive();lastKeepalive=t2;}
        if(t2-lastStats>=5000000) {
            SinkStats sink;if(sinkStarted&&c.sink.stats)c.sink.stats(c.sink.context,sink);
            log("CLASSIC-STREAM stats t=%llus datagrams=%llu decrypted=%llu failed=%llu frames=%llu (+%llu) keyframes=%llu fec=%u lostFrames=%u malformed=%u rr=%llu natt=%llu stunOk=%llu bundle=%llu/%llu decoded=%u presented=%u decodeError=%d",
                (unsigned long long)((t2-started)/1000000),out.datagrams,out.decrypted,out.decryptFailed,out.frames,out.frames-statsFrames,out.keyframes,assembler.fecPackets,
                assembler.dropped,assembler.malformed,reports,natt,out.stunOk,bundleIn,bundleStun,sink.decoded,sink.presented,sink.error);
            statsFrames=out.frames;lastStats=t2;
        }
    }
finished:
    if(sinkStarted&&c.sink.stats)c.sink.stats(c.sink.context,out.sink);
    if(sinkStarted&&c.sink.stop)c.sink.stop(c.sink.context);
    const auto elapsed=now()-started;
    if(out.frames>1&&lastFrameAt>firstFrameAt)out.fps=double(out.frames-1)*1e6/double(lastFrameAt-firstFrameAt);
    out.width=static_cast<unsigned>(out.sink.width);out.height=static_cast<unsigned>(out.sink.height);
    log("CLASSIC-PROBE stream end reason=\"%s\" after=%llums datagrams=%llu decrypted=%llu decryptFailed=%llu wrongSource=%llu stunOk=%llu stunInvalid=%llu rtcpIn=%llu noNv=%llu natt=%llu ice=%llu rr=%llu bundleIn=%llu bundleStun=%llu bundleDtls=%llu other=%llu",
        stopReason,(unsigned long long)(elapsed/1000),out.datagrams,out.decrypted,out.decryptFailed,wrongSource,out.stunOk,stunInvalid,rtcpIn,noNv,natt,ice,reports,bundleIn,bundleStun,bundleDtls,other);
    log("CLASSIC-PROBE stream frames=%llu keyframes=%llu fps=%.1f bytes=%llu fecPackets=%u lostFrames=%u malformed=%u stale=%u sinkRejected=%llu decoded=%u presented=%u decoderDropped=%u idr=%u decodeError=%d decoded=%dx%d",
        out.frames,out.keyframes,out.fps,out.bytes,assembler.fecPackets,assembler.dropped,assembler.malformed,assembler.stale,sinkRejected,
        out.sink.decoded,out.sink.presented,out.sink.dropped,out.sink.idr,out.sink.error,out.sink.width,out.sink.height);
    std::snprintf(out.message,sizeof(out.message),"%s: %llu frames (%llu key) %.1f fps, decoded %u presented %u %dx%d",stopReason,out.frames,out.keyframes,out.fps,
                  out.sink.decoded,out.sink.presented,out.sink.width,out.sink.height);
    return out;
#undef STOP
}
}
