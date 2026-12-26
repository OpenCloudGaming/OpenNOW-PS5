// SPDX-License-Identifier: GPL-3.0-or-later
// Level-3 probe end to end against a scripted seat: CloudMatch ready, RTSP OPTIONS/DESCRIBE/
// SETUP/ANNOUNCE/PLAY/TEARDOWN, then a fake Mjolnir peer that answers the NATT ping and sends
// two SRTP-GCM video frames (FEC-sharded keyframe + delta) encrypted with the ANNOUNCEd key.
// Then the level-4 playable session: DTLS-SRTP audio from the seat, input on the classic
// channels, rumble back, and the user's quit ending it with TEARDOWN and DELETE.
#include "classic_audio.hpp"
#include "classic_control.hpp"
#include "classic_dtls.hpp"
#include "classic_sctp.hpp"
#include "classic_media.hpp"
#include "classic_probe.hpp"
#include "stream/input_wire.hpp"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>
using namespace opennow;
namespace media=opennow::classic::media;
namespace {
std::vector<std::string> notes;
void note(void*,const char* line){notes.emplace_back(line);}
bool logged(const char* text){for(const auto& l:notes)if(l.find(text)!=std::string::npos)return true;return false;}
const char* serverPassword="server-ice-password-0123";
const char* pingPayload="9f3a7c11";
std::string describeFor(const std::string& fingerprint){return std::string("v=0\r\ns=NVIDIA\r\n")+
 "a=x-nv-general.nativeRtcOnBundlePort:1\r\na=x-nv-general.enableUnifiedSocket:0\r\na=x-nv-general.rtcpOnSctp:1\r\n"
 "a=x-nv-general.pingVersion:6\r\na=x-nv-general.serverBundlePort:47999\r\na=x-nv-general.iceUserNameFragmentV2:srvu\r\n"
 "a=x-nv-general.icePasswordV2:"+serverPassword+"\r\na=x-nv-general.dtlsFingerprintV2:"+fingerprint+"\r\n"
 "m=video 0 RTP/AVP 96\r\na=rtpmap:96 H265/90000\r\na=control:streamid=video/0\r\nm=audio 0 RTP/AVP 111\r\na=control:streamid=audio/0\r\n";}
struct Channel {
    std::vector<std::string> sent;std::deque<std::string> replies;std::size_t answered=0;unsigned pings=0;bool closed=false;
    bool silentPlay=false; // the seat never answers PLAY
};
bool open(void*,const char*,const char*,char*,std::size_t){return true;}
bool send(void* p,const std::string& text){static_cast<Channel*>(p)->sent.push_back(text);return true;}
// Answers only what was asked, so keepalive drains never consume a later reply.
bool receive(void* p,std::string& buffer,unsigned){auto& s=*static_cast<Channel*>(p);
    if(s.silentPlay&&!s.sent.empty()&&s.sent.back().rfind("PLAY ",0)==0)return true;
    if(s.answered<s.sent.size()&&!s.replies.empty()){buffer+=s.replies.front();s.replies.pop_front();++s.answered;}return true;}
void close(void* p){static_cast<Channel*>(p)->closed=true;}
bool ping(void* p){++static_cast<Channel*>(p)->pings;return true;}
const char* seat=R"({"requestStatus":{"statusCode":1},"session":{"sessionId":"seat-secret-id","status":2,
 "monitorSettings":[{"widthInPixels":3840,"heightInPixels":2160,"framesPerSecond":120,"sdrHdrMode":0}],
 "negotiatedStreamProfile":{"resolution":"3840x2160","fps":120,"bitDepth":10},
 "connectionInfo":[{"usage":14,"appLevelProtocol":6,"resourcePath":"rtsps://seat.example.nvidiagrid.net:322"},
                   {"usage":17,"ip":"203.0.113.9","port":47999},{"usage":2,"ip":"203-0-113-9.seat.example","port":47998}]}})";
// Same seat without monitorSettings / negotiatedStreamProfile (the stream then uses the asked profile).
const char* bareSeat=R"({"requestStatus":{"statusCode":1},"session":{"sessionId":"seat-secret-id","status":2,
 "connectionInfo":[{"usage":14,"appLevelProtocol":6,"resourcePath":"rtsps://seat.example.nvidiagrid.net:322"},
                   {"usage":17,"ip":"203.0.113.9","port":47999},{"usage":2,"ip":"203-0-113-9.seat.example","port":47998}]}})";
// OPN-MCU6TY: a FREE seat for a 4K HDR request grants 1080p60 at 8 bits and names no codec.
const char* freeSeat=R"({"requestStatus":{"statusCode":1},"session":{"sessionId":"seat-secret-id","status":2,
 "monitorSettings":[{"widthInPixels":1920,"heightInPixels":1080,"framesPerSecond":60,"sdrHdrMode":0}],
 "finalizedStreamingFeatures":{"bitDepth":0,"chromaFormat":0,"trueHdr":false},
 "connectionInfo":[{"usage":14,"appLevelProtocol":6,"resourcePath":"rtsps://seat.example.nvidiagrid.net:322"},
                   {"usage":17,"ip":"203.0.113.9","port":47999},{"usage":2,"ip":"203-0-113-9.seat.example","port":47998}]}})";
// The same grant naming HEVC: refused, since this PS5 decodes HEVC only as Main10.
const char* namedSeat=R"({"requestStatus":{"statusCode":1},"session":{"sessionId":"seat-secret-id","status":2,
 "monitorSettings":[{"widthInPixels":1920,"heightInPixels":1080,"framesPerSecond":60,"sdrHdrMode":0}],
 "negotiatedStreamProfile":{"resolution":"1920x1080","fps":60,"codec":"H265","bitDepth":8},
 "connectionInfo":[{"usage":14,"appLevelProtocol":6,"resourcePath":"rtsps://seat.example.nvidiagrid.net:322"},
                   {"usage":17,"ip":"203.0.113.9","port":47999},{"usage":2,"ip":"203-0-113-9.seat.example","port":47998}]}})";
bool useBareSeat=false,useFreeSeat=false,useNamedSeat=false;
std::vector<std::string> methods;
Response cloud(void*,const char* method,const char*,const char*,const char*,const char*){
    methods.emplace_back(method);const char* body=!std::strcmp(method,"DELETE")?"{}":useNamedSeat?namedSeat:useFreeSeat?freeSeat:useBareSeat?bareSeat:seat;return {200,const_cast<char*>(body),std::strlen(body),nullptr};
}
constexpr std::uint32_t peer=0xcb007109u; // 203.0.113.9
constexpr std::uint32_t stunServer=0xc6336401u; // 198.51.100.1
// A queued datagram keeps its source: the video peer (:47998), the bundle peer (:47999) or the STUN server.
struct Datagram {
    media::Bytes data;std::uint32_t ip=peer;std::uint16_t port=47998;
    Datagram(media::Bytes d,std::uint32_t from=peer,std::uint16_t fromPort=47998):data(std::move(d)),ip(from),port(fromPort){}
};
// Fake Mjolnir/bundle peer.
struct Net {
    Channel* channel=nullptr;std::map<int,std::uint16_t> ports;std::set<std::uint16_t> busy;std::uint16_t next=50000,step=1;unsigned closed=0;std::map<int,std::deque<Datagram>> inbox;
    bool served=false,nattAnswered=false;unsigned rr=0,natt=0,bundleIce=0,dtlsIn=0,stunProbes=0;media::Bytes keyframe,delta;
    classic::dtls::Endpoint* seat=nullptr;const std::uint64_t* clock=nullptr; // seat-side DTLS server
    // Seat-side SCTP: sends INIT first (as the live seat does), accepts the client's channels,
    // sends its input version on control_channel_reliable, records the control codes it gets.
    classic::sctp::Association* sctp=nullptr;classic::sctp::DataChannels* channels=nullptr;
    bool sctpInit=false,versionSent=false;std::map<unsigned,unsigned> codes;std::map<unsigned,unsigned> codesBySid;media::Bytes rfi;
    bool play=false,audioSent=false,rumbleSent=false;std::vector<media::Bytes> opus; // level-4 seat extras
    // DS4: what the seat got on control_channel_reliable, and Sony rumble around the device's life.
    std::vector<media::Bytes> reliableInput;bool sony=false,sonyEarly=false,sonyLive=false,sonyLate=false,holdReplies=false;unsigned allowReplies=0; // allowed through while held
    bool closeAfterRumble=false,dtlsClosed=false; // the seat closes DTLS once the session is up
    // NACK: once frame ACKs flow, frames 5 (seq 107 + 108, 108 held back) and 6 (seq 110) go out;
    // 108 is sent only when a 0x0317 asks for it.
    bool nackScenario=false,nackOnly=false,nackServed=false;int videoHandle=-1;media::Bytes nack;std::map<std::uint16_t,media::Bytes> heldBack;unsigned retransmitted=0;
};
// After PLAY and the client activation (window state 0x0320): the client is playing by then.
bool playSent(const Net& n){return n.channel->sent.size()>=5&&n.channel->sent[4].rfind("PLAY ",0)==0&&n.codes.count(0x0320);}
// Position + 1 of the DS4 attach (1) or removal (3) among the reliable input commands, 0 if absent.
std::size_t sonyDevice(const Net& n,std::uint8_t action) {
    const auto command=classic::sony::deviceChangeCommand(action==1,6);
    const auto it=std::find(n.reliableInput.begin(),n.reliableInput.end(),*command);
    return it==n.reliableInput.end()?0:static_cast<std::size_t>(it-n.reliableInput.begin())+1;
}
bool isDescriptor(const media::Bytes& b,std::uint16_t bitmap) {
    std::uint64_t stamp=0;if(b.size()!=52)return false;
    for(int i=5;i<13;++i)stamp=stamp<<8|b[i];
    return b==classic::control::deviceDescriptor(stamp,bitmap);
}
// The announced XInput slot 0 was retired: an empty descriptor after a 0x0101 one.
bool slotRetired(const Net& n) {
    const auto announced=std::find_if(n.reliableInput.begin(),n.reliableInput.end(),[](const auto& b){return isDescriptor(b,0x0101);});
    return std::any_of(announced,n.reliableInput.end(),[](const auto& b){return isDescriptor(b,0);});
}
void seatPump(Net& n,int h) {
    std::vector<classic::dtls::Bytes> records;n.seat->step(*n.clock/1000,records);
    if(n.seat->state()==classic::dtls::State::connected) {
        const auto ms=*n.clock/1000;std::vector<classic::sctp::Bytes> out;
        std::uint8_t app[4096];
        for(long got;(got=n.seat->read(app,sizeof(app),records))>0;)n.sctp->input(app,static_cast<std::size_t>(got),ms,out);
        if(!n.sctpInit){n.sctpInit=true;n.sctp->connect(ms,out);}
        n.sctp->poll(ms,out);
        std::vector<classic::sctp::Message> messages;std::vector<std::string> events;n.channels->process(ms,out,messages,events);
        for(const auto& m:messages) {
            for(std::size_t at=0;m.data.size()-at>=4;) {
                const unsigned code=m.data[at]|m.data[at+1]<<8;const std::size_t len=m.data[at+2]|m.data[at+3]<<8;
                if(at+4+len>m.data.size())break;
                ++n.codes[code];++n.codesBySid[code<<8|m.sid];
                if(m.sid==0&&(code==0x0206||code==0x020d))n.reliableInput.emplace_back(m.data.begin()+static_cast<std::ptrdiff_t>(at),m.data.begin()+static_cast<std::ptrdiff_t>(at+4+len));
                if(code==0x0301&&n.rfi.empty())n.rfi.assign(m.data.begin()+static_cast<std::ptrdiff_t>(at),m.data.begin()+static_cast<std::ptrdiff_t>(at+4+len));
                if(code==0x0317) {
                    // Retransmit what was asked and is still held back (the seat's NACK queue).
                    const auto request=classic::control::parseNack(m.data.data()+at,4+len);assert(request&&request->version==2&&request->stream==0);
                    if(n.nack.empty())n.nack.assign(m.data.begin()+static_cast<std::ptrdiff_t>(at),m.data.begin()+static_cast<std::ptrdiff_t>(at+4+len));
                    for(const auto s:request->sequences) {
                        const auto it=n.heldBack.find(s);if(it==n.heldBack.end())continue;
                        n.inbox[n.videoHandle].emplace_back(it->second);n.heldBack.erase(it);++n.retransmitted;
                    }
                }
                at+=4+len;
            }
        }
        if(!n.versionSent&&n.channels->isOpen(0)) {
            const std::uint8_t version[]={0x0e,0x02,0x02,0x00,0x02,0x00};
            n.versionSent=n.channels->send(0,version,sizeof(version),ms,out);
        }
        if(n.play&&playSent(n)&&!n.rumbleSent&&n.channels->isOpen(0)) {
            // nvst_haptics.rs record kind 1: pad 0, low 0x8000, high 0x4000.
            const std::uint8_t rumble[]={0x0b,0x01,10,0,1,0,6,0,0,0,0x00,0x80,0x00,0x40};
            n.rumbleSent=n.channels->send(0,rumble,sizeof(rumble),ms,out);
        }
        const auto sonyRumble=[&](std::uint16_t sid,std::uint8_t right,std::uint8_t left) {
            const std::uint8_t output[]={0x06,0x02,13,0,0x11,0,0,0,6,4,0,5,1,0,0,right,left};
            return n.channels->send(sid,output,sizeof(output),ms,out);
        };
        if(n.sony&&n.rumbleSent&&!n.sonyEarly)n.sonyEarly=sonyRumble(0,1,1);
        if(sonyDevice(n,1)&&!n.sonyLive)n.sonyLive=sonyRumble(6,2,2)&&sonyRumble(0,0x40,0x80);
        if(sonyDevice(n,3)&&!n.sonyLate)n.sonyLate=sonyRumble(0,3,3);
        for(const auto& packet:out)n.seat->write(packet.data(),packet.size(),records);
        if(n.play&&playSent(n)&&!n.audioSent) {
            // Opus on the bundle, protected with the seat's DTLS-SRTP send keys (the third one as RED).
            std::uint8_t material[60];classic::audio::CmKeys keys;
            assert(n.seat->srtpMaterial(material)&&classic::audio::sendKeys(material,false,n.seat->srtpTagLength(),keys));
            for(std::uint16_t i=0;i<3;++i) {
                const std::uint8_t pt=i==2?classic::audio::redPayload:classic::audio::opusPayload;
                media::Bytes header={0x80,pt,0,static_cast<std::uint8_t>(10+i),0,0,static_cast<std::uint8_t>(i*3),static_cast<std::uint8_t>(i*0xc0),0x0a,0x0b,0x0c,0x0d};
                const media::Bytes payload{0xfc,static_cast<std::uint8_t>(i),0x55,0xaa};
                n.opus.push_back(payload);records.push_back(classic::audio::protect(keys,header,payload,0));
            }
            n.audioSent=true;
        }
        if(n.closeAfterRumble&&n.rumbleSent&&n.audioSent&&!n.dtlsClosed){n.dtlsClosed=true;n.seat->close(records);}
    }
    for(auto& r:records)n.inbox[h].emplace_back(r,peer,47999);
}
int udpOpen(void* p,std::uint16_t port){auto& n=*static_cast<Net*>(p);if(n.busy.count(port))return -1;const int h=static_cast<int>(n.ports.size())+3;if(!port){port=n.next;n.next=static_cast<std::uint16_t>(n.next+n.step);}n.ports[h]=port;return h;}
std::uint16_t udpPort(void* p,int h){return static_cast<Net*>(p)->ports[h];}
bool udpRoute(void*,const char* ip,char* out,std::size_t size){assert(!std::strcmp(ip,"203.0.113.9"));std::snprintf(out,size,"192.168.1.20");return true;}
media::Bytes nvPacket(const media::SrtpKeys& keys,std::uint16_t sequence,std::uint32_t frame,std::uint8_t flags,unsigned shard,unsigned data,const media::Bytes& payload) {
    media::Bytes header={0x90,96,static_cast<std::uint8_t>(sequence>>8),static_cast<std::uint8_t>(sequence),0,0,0,1,0x11,0x22,0x33,0x44,0x47,0x53,0,4};
    std::uint8_t e[16]{};auto le=[&](int at,std::uint32_t v){for(int i=0;i<4;++i)e[at+i]=static_cast<std::uint8_t>(v>>(8*i));};
    le(0,static_cast<std::uint32_t>(sequence)<<8);le(4,frame);le(8,flags);le(12,20u<<4|shard<<12|data<<22);
    header.insert(header.end(),e,e+16);
    return media::srtpProtect(keys,header,payload,0);
}
bool udpResolve(void*,const char* host,std::uint32_t& ip){if(std::strcmp(host,"s1.stun.gamestream.nvidia.com"))return false;ip=stunServer;return true;}
bool udpSend(void* p,int h,const std::uint8_t* data,std::size_t size,std::uint32_t ip,std::uint16_t port) {
    auto& n=*static_cast<Net*>(p);
    if(ip==stunServer) {
        // Public STUN server: plain Binding Request in, XOR-MAPPED-ADDRESS (port + 1000) out.
        assert(port==19308&&size==20&&data[0]==0&&data[1]==1);
        const std::uint16_t mapped=static_cast<std::uint16_t>(n.ports[h]+1000);
        media::Bytes r={0x01,0x01,0,12,0x21,0x12,0xa4,0x42};r.insert(r.end(),data+8,data+20);
        const std::uint32_t addr=0xcb007199u^0x2112a442u;
        const media::Bytes attr={0,0x20,0,8,0,1,static_cast<std::uint8_t>((mapped^0x2112)>>8),static_cast<std::uint8_t>(mapped^0x2112),
                                 static_cast<std::uint8_t>(addr>>24),static_cast<std::uint8_t>(addr>>16),static_cast<std::uint8_t>(addr>>8),static_cast<std::uint8_t>(addr)};
        r.insert(r.end(),attr.begin(),attr.end());
        n.inbox[h].emplace_back(r,stunServer,19308);++n.stunProbes;return true;
    }
    assert(ip==peer);
    if(size>=2&&data[0]==0x81&&data[1]==201){assert(port==47998&&n.ports[h]==49005);++n.rr;return true;}
    if(port==47999) {
        assert(n.ports[h]==49006);
        if(data[0]<20||data[0]>63){++n.bundleIce;seatPump(n,h);return true;}
        // DTLS record for the seat: let its server endpoint answer on the bundle socket.
        ++n.dtlsIn;n.seat->input(data,size);
        seatPump(n,h);
        return true;
    }
    assert(port==47998&&n.ports[h]==49005);++n.natt;
    const auto& announce=n.channel->sent.at(3);
    if(!n.nattAnswered) {
        // Verify the NATT request the way the seat would: USERNAME payload:clientUfrag, server password.
        const auto ufrag=media::attribute(announce,"ice-ufrag").value();
        media::Bytes response;
        const media::StunCredentials seatSide{pingPayload,serverPassword,ufrag,"unused"};
        assert(media::handleStun(data,size,seatSide,0xc0a80114u,49005,response)==media::Stun::request);
        n.inbox[h].push_back(response);n.nattAnswered=true;
    }
    // Video only flows once PLAY went out (which itself waits for DTLS).
    if(n.channel->sent.size()<5||n.channel->sent[4].rfind("PLAY ",0)!=0)return true;
    if(n.served&&(!n.nackScenario||n.nackServed||n.codesBySid[0x0204<<8|6]<2))return true;
    std::uint8_t master[32];assert(media::hexBytes(media::attribute(announce,"runtime.encryptionKey").value(),master,32));
    media::SrtpKeys keys;assert(media::deriveKeys(master,static_cast<std::uint32_t>(std::stoul(media::attribute(announce,"runtime.encryptionKeyId").value())),8,keys));
    if(n.served&&n.nackOnly) {
        // No RFI episode: frame 3 (105 + 106, parity 107 never sent) loses 106; frames 4 (108, parity
        // 109) and 5 (110) complete behind it. Three different P-frame payloads.
        auto unit=[&](std::uint8_t tag){media::Bytes u={0x01,8,0,1,0,0,0,0,0,0,0,1,0x02,0x01,0xd0,tag};return u;};
        const auto third=unit(0x31),fourth=unit(0x41),fifth=unit(0x51);
        const media::Bytes a(third.begin(),third.begin()+6),b(third.begin()+6,third.end());
        n.videoHandle=h;
        n.inbox[h].push_back(nvPacket(keys,105,3,0x05,0,2,a));
        n.heldBack.emplace(106,nvPacket(keys,106,3,0x03,1,2,b));
        n.inbox[h].push_back(nvPacket(keys,108,4,0x07,0,1,fourth));
        n.inbox[h].push_back(nvPacket(keys,110,5,0x07,0,1,fifth));
        n.nackServed=true;return true;
    }
    if(n.served) {
        // Frame 5: two data shards (FEC 20 %: parity 109 never sent), the second one lost on the way.
        media::Bytes fifth={0x01,8,0,1,0,0,0,0};fifth.insert(fifth.end(),n.delta.begin(),n.delta.end());
        const media::Bytes a(fifth.begin(),fifth.begin()+6),b(fifth.begin()+6,fifth.end());
        n.videoHandle=h;
        n.inbox[h].push_back(nvPacket(keys,107,5,0x05,0,2,a));
        n.heldBack.emplace(108,nvPacket(keys,108,5,0x03,1,2,b));
        n.inbox[h].push_back(nvPacket(keys,110,6,0x07,0,1,fifth));
        n.nackServed=true;return true;
    }
    // Keyframe: GFN v1 header + VPS/IDR, three data shards (one arrives last) and a parity shard.
    media::Bytes frame={0x01,8,0,1,0,0,0,0};frame.insert(frame.end(),n.keyframe.begin(),n.keyframe.end());
    const auto third=frame.size()/3;
    const media::Bytes a(frame.begin(),frame.begin()+third),b(frame.begin()+third,frame.begin()+2*third),c(frame.begin()+2*third,frame.end());
    n.inbox[h].push_back(nvPacket(keys,100,1,0x05,0,3,a));
    n.inbox[h].push_back(nvPacket(keys,102,1,0x03,2,3,c));
    n.inbox[h].push_back(nvPacket(keys,103,1,0x01,3,3,media::Bytes(a.size(),0xee)));
    n.inbox[h].push_back(nvPacket(keys,101,1,0x01,1,3,b));
    media::Bytes second={0x01,8,0,2,0,0,0,0};second.insert(second.end(),n.delta.begin(),n.delta.end());
    n.inbox[h].push_back(nvPacket(keys,104,2,0x07,0,1,second));
    if(n.nackOnly){n.served=true;return true;}
    auto forged=nvPacket(keys,105,3,0x07,0,1,second);forged[30]^=1;n.inbox[h].push_back(forged);
    // Frame 3 never arrives intact: P-frame 4 must be withheld and frames 3..3 invalidated.
    media::Bytes fourth={0x01,8,0,1,0,0,0,0};fourth.insert(fourth.end(),n.delta.begin(),n.delta.end());
    n.inbox[h].push_back(nvPacket(keys,106,4,0x07,0,1,fourth));
    n.served=true;return true;
}
long udpReceive(void* p,int h,std::uint8_t* out,std::size_t size,std::uint32_t& ip,std::uint16_t& port,unsigned) {
    auto& n=*static_cast<Net*>(p);auto& q=n.inbox[h];if(q.empty())return 0;
    if(n.holdReplies&&n.ports[h]==49006){if(!n.allowReplies)return 0;--n.allowReplies;}
    const auto d=q.front();q.pop_front();assert(d.data.size()<=size);std::memcpy(out,d.data.data(),d.data.size());ip=d.ip;port=d.port;return static_cast<long>(d.data.size());
}
void udpClose(void* p,int){++static_cast<Net*>(p)->closed;}
struct Decoder {bool started=false,stopped=false,hevc=false,hdr=false,audioStarted=false;unsigned w=0,h=0,fps=0;std::vector<media::Bytes> units;std::vector<bool> keys;
               std::vector<media::Bytes> audio;std::vector<unsigned> audioTypes;
               const std::uint64_t* clock=nullptr;bool latePicture=false;std::uint64_t hiddenUntil=0; // latePicture: first presented 1 ms before the startup deadline
               // queue: a decoder queue that takes one unit per stats call; depthAtPush per unit.
               bool queue=false;unsigned depth=0;std::vector<unsigned> depthAtPush;};
bool sinkAudioStart(void* p,int payload,int red,unsigned channels){assert(payload==111&&red==63&&channels==2);static_cast<Decoder*>(p)->audioStarted=true;return true;}
void sinkAudio(void* p,const std::uint8_t* data,std::size_t size,std::uint16_t,std::uint8_t pt,std::uint32_t){auto& d=*static_cast<Decoder*>(p);d.audio.emplace_back(data,data+size);d.audioTypes.push_back(pt);}
// The PS5 side of the playable session: one burst of input, quit once audio and rumble arrived.
struct Player {
    Decoder* decoder=nullptr;unsigned collects=0,finals=0,readyOn=0,readyOff=0,stopChecks=0;std::vector<media::Bytes> controls;
    bool stays=false;       // never asks to quit (the seat ends it)
    Channel* quitDuringPlay=nullptr; // quit once PLAY is on the wire
};
bool playerStop(void* p) {
    auto& pl=*static_cast<Player*>(p);++pl.stopChecks;
    if(pl.quitDuringPlay)return !pl.quitDuringPlay->sent.empty()&&pl.quitDuringPlay->sent.back().rfind("PLAY ",0)==0;
    if(pl.stays)return pl.collects>=20000;
    return (pl.collects>=50&&pl.decoder->audio.size()>=3&&!pl.controls.empty())||pl.collects>=20000;
}
void playerReady(void* p,bool ready){auto& pl=*static_cast<Player*>(p);++(ready?pl.readyOn:pl.readyOff);}
void playerCollect(void* p,std::uint64_t stamp,bool final,std::vector<std::vector<std::uint8_t>>& out) {
    auto& pl=*static_cast<Player*>(p);
    if(final){++pl.finals;out.push_back(wire::key(false,0x41,0x1e,0,3,stamp));out.push_back(wire::gamepad({},3,stamp));return;}
    if(pl.collects++)return;
    GamepadState pad;pad.connected=true;pad.buttons=0x1000;pad.lx=1200;
    out.push_back(wire::gamepad(pad,3,stamp));out.push_back(wire::key(true,0x41,0x1e,0,3,stamp));out.push_back(wire::mouseMove(3,-4,3,stamp));
    out.push_back(wire::mouseButton(true,1,3,stamp));out.push_back({0x63,0,0,0}); // the last one is rejected
}
void playerControl(void* p,const std::uint8_t* data,std::size_t size){static_cast<Player*>(p)->controls.emplace_back(data,data+size);}
// The same player with a DS4-capable pad: it appears after the first XInput report and the seat's
// early rumble, then disconnects while SCTP is full (the seat's SACKs are held back) and comes back
// after the fallback. refuseAttach: SCTP is full when it appears, with room for two commands a pass.
struct SonyPlayer:Player {
    Net* net=nullptr;bool refuseAttach=false,full=false;unsigned retiredCollects=0,sonyCollects=0,connected=0,gone=0,detachedAt=0,detachedCollects=0;std::vector<bool> modes;std::vector<std::pair<unsigned,unsigned>> rumbles;
};
bool sonyStop(void* p) {
    auto& pl=*static_cast<SonyPlayer*>(static_cast<Player*>(p));
    if(!pl.sonyCollects)return playerStop(p)&&(pl.controls.size()>=2||pl.collects>=20000);
    if(pl.refuseAttach)return (pl.retiredCollects&&pl.collects>=pl.retiredCollects+400)||pl.collects>=20000;
    return (pl.net->sonyLate&&pl.collects>=pl.detachedCollects+400)||pl.collects>=20000;
}
void sonyMode(void* p,bool active){auto& pl=*static_cast<SonyPlayer*>(static_cast<Player*>(p));pl.modes.push_back(active);if(!active){pl.detachedAt=pl.gone;pl.detachedCollects=pl.collects;}}
void sonyRumble(void* p,std::uint16_t low,std::uint16_t high){static_cast<SonyPlayer*>(static_cast<Player*>(p))->rumbles.emplace_back(low,high);}
bool sonyCollect(void* p,std::uint64_t stamp,bool,classic::sony::Snapshot& out) {
    auto& pl=*static_cast<SonyPlayer*>(static_cast<Player*>(p));++pl.sonyCollects;
    out.observedAtUs=stamp;
    if(!pl.net->sonyEarly||pl.controls.size()<2)return true;
    if(pl.refuseAttach){out.connected=pl.full&&!slotRetired(*pl.net);return true;}
    if(pl.rumbles.empty()||pl.connected<50){++pl.connected;out.connected=true;out.buttons=classic::sony::btnCross;return true;}
    if(++pl.gone==20)pl.net->holdReplies=false;
    return true;
}
void sonyCollectInput(void* p,std::uint64_t stamp,bool final,std::vector<std::vector<std::uint8_t>>& out) {
    auto& pl=*static_cast<SonyPlayer*>(static_cast<Player*>(p));playerCollect(p,stamp,final,out);
    if(final)return;
    auto& n=*pl.net;GamepadState pad;pad.connected=true;pad.buttons=0x2000;
    const auto fill=[&]{n.holdReplies=true;for(int i=0;i<4200;++i)out.push_back(wire::mouseMove(1,1,3,stamp));};
    if(pl.refuseAttach) {
        if(pl.full)out.push_back(wire::gamepad(pad,3,stamp)); // the XInput source repeats its state
        else if(n.sonyEarly&&pl.controls.size()>=2){pl.full=true;fill();}
        if(pl.full&&!pl.retiredCollects&&slotRetired(n)){pl.retiredCollects=pl.collects;n.holdReplies=false;}
        n.allowReplies=2;
        return;
    }
    if(pl.detachedCollects&&pl.collects==pl.detachedCollects+10)out.push_back(wire::gamepad(pad,3,stamp));
    // The pass before the pad goes away fills the send queue.
    if(!n.holdReplies&&!pl.gone&&pl.connected>=50&&!pl.rumbles.empty())fill();
}
bool sinkStart(void* p,bool hevc,bool hdr,unsigned w,unsigned h,unsigned fps){auto& d=*static_cast<Decoder*>(p);if(d.latePicture)d.hiddenUntil=*d.clock+20000000-1000;d.started=true;d.hevc=hevc;d.hdr=hdr;d.w=w;d.h=h;d.fps=fps;return true;}
bool sinkFrame(void* p,const std::uint8_t* data,std::size_t size,bool key){auto& d=*static_cast<Decoder*>(p);d.units.emplace_back(data,data+size);d.keys.push_back(key);if(d.queue)d.depthAtPush.push_back(++d.depth);return true;}
void sinkStats(void* p,classic::stream::SinkStats& s){auto& d=*static_cast<Decoder*>(p);s.decoded=s.presented=d.clock&&*d.clock<d.hiddenUntil?0u:static_cast<unsigned>(d.units.size());s.width=3840;s.height=2160;if(d.queue){s.queueDepth=d.depth;if(d.depth)--d.depth;}}
void sinkStop(void* p){static_cast<Decoder*>(p)->stopped=true;}
std::uint64_t fakeClock(void* p){auto& t=*static_cast<std::uint64_t*>(p);t+=250;return t;}
}
int main() {
    Channel channel;Net net;net.channel=&channel;Decoder decoder;std::uint64_t clock=0;
    classic::dtls::Endpoint seat;std::string seatFingerprint,seatError;assert(seat.init(false,seatFingerprint,seatError));
    net.seat=&seat;net.clock=&clock;net.nackScenario=true;
    classic::sctp::Association seatSctp(0x5ea75ea7,4242);classic::sctp::DataChannels seatChannels(seatSctp);
    net.sctp=&seatSctp;net.channels=&seatChannels;
    const auto describeSdp=describeFor(seatFingerprint);
    net.keyframe={0,0,0,1,0x40,0x01,0x0c,0x01,0,0,0,1,0x26,0x01,0xaf,0x09,0x77,0x31,0x55};
    net.delta={0,0,0,1,0x02,0x01,0xd0,0x11};
    const std::string describeReply="RTSP/1.0 200 OK\r\nCSeq: 2\r\nSession: 77AB;timeout=60\r\nContent-Length: "+std::to_string(describeSdp.size())+"\r\n\r\n"+describeSdp;
    channel.replies={"RTSP/1.0 200 OK\r\nCSeq: 1\r\n\r\n",describeReply,
        std::string("RTSP/1.0 200 OK\r\nCSeq: 3\r\nSession: 77AB\r\nTransport: source=203.0.113.9;X-GS-ServerPort=47998-47998\r\nx-nv-ping: 6\r\nx-nv-ping-payload: ")+pingPayload+"\r\n\r\n",
        "RTSP/1.0 200 OK\r\nCSeq: 4\r\n\r\n","RTSP/1.0 200 OK\r\nCSeq: 5\r\n\r\n","RTSP/1.0 200 OK\r\nCSeq: 6\r\n\r\n"};
    classic::Environment env;env.request=cloud;env.note=note;env.maxPolls=1;env.verbose=true; // per-packet traces are asserted below
    env.rtsp={&channel,open,send,receive,close,ping};
    env.level=3;env.streamMs=8000;
    env.udp={&net,udpOpen,udpPort,udpRoute,udpSend,udpReceive,udpClose,udpResolve};
    env.sink={&decoder,sinkStart,sinkFrame,sinkStats,sinkStop};
    env.clock=fakeClock;env.clockContext=&clock;
    Game game;std::snprintf(game.id,sizeof(game.id),"%s","42");
    const auto result=classic::run(env,"https://alloc.example/","en-US","jwt","device",game,classic::ProbeTarget{});
    if(std::getenv("CLASSIC_TEST_VERBOSE"))for(const auto& l:notes)std::puts(l.c_str());
    assert(result.rtspSetup==200&&result.rtspAnnounce==200&&result.rtspPlay==200&&result.released&&methods.back()=="DELETE");
    // SETUP: official "/0" form first, empty Transport, describe's ping version.
    assert(channel.sent.size()==6&&channel.sent[2].rfind("SETUP streamid=video/0/0 RTSP/1.0\r\n",0)==0);
    assert(channel.sent[2].find("x-nv-ping: 6\r\n")!=std::string::npos&&channel.sent[2].find("Transport: \r\n")!=std::string::npos&&channel.sent[2].find("Session: 77AB\r\n")!=std::string::npos);
    const auto& announce=channel.sent[3];
    assert(announce.rfind("ANNOUNCE rtsps://seat.example.nvidiagrid.net:322 RTSP/1.0\r\n",0)==0&&announce.find("Content-Type: application/sdp\r\n")!=std::string::npos);
    assert(announce.find("a=x-nv-general.clientBundlePort:49006\r\n")!=std::string::npos&&announce.find("m=video 47998\r\n")!=std::string::npos);
    assert(announce.find("a=x-nv-general.rtcpOnSctp:0\r\n")!=std::string::npos&&announce.find("a=x-nv-vqos[0].bitStreamFormat:1\r\n")!=std::string::npos);
    assert(announce.find("a=x-nv-video[0].bitDepth:10\r\n")!=std::string::npos&&announce.find("clientPorts.localAddress:192.168.1.20\r\n")!=std::string::npos);
    // The default target asks for HDR: HDR10 ANNOUNCE and an HDR-capable decoder start.
    assert(announce.find("a=x-nv-video[0].dynamicRangeMode:1\r\n")!=std::string::npos&&decoder.hdr&&result.hdrAnnounced&&result.hdrRequested);
    assert(logged("dynamicRangeMode=1")&&logged("CLASSIC-HDR keyframe index=")&&logged("SEI masteringDisplay=0 contentLightLevel=0"));
    assert(channel.sent[4].rfind("PLAY ",0)==0&&channel.sent[5].rfind("TEARDOWN ",0)==0&&channel.closed&&channel.pings>0);
    // Media: NATT answered, two frames assembled in order, the forged packet rejected, RR sent.
    assert(net.served&&net.natt>1&&net.bundleIce>0&&net.rr>=1);
    assert(decoder.started&&decoder.stopped&&decoder.hevc&&decoder.w==3840&&decoder.h==2160&&decoder.fps==120);
    assert(decoder.units.size()==2&&decoder.units[0]==net.keyframe&&decoder.keys[0]&&decoder.units[1]==net.delta&&!decoder.keys[1]);
    assert(result.frames==5&&result.keyframes==1&&result.decoded==2);
    assert(logged("CLASSIC-PROBE stream ANNOUNCE status=200")&&logged("decrypt failed #1")&&logged("video peer answered STUN (success)"));
    assert(logged("CLASSIC-PROBE stream reserved selection=preferred video=49005 bundle=49006"));
    // DTLS: started (no inbound ICE from this fake seat, so after 3 s), connected before PLAY, both
    // fingerprints check out: the seat's against DESCRIBE, ours against ANNOUNCE.
    assert(logged("CLASSIC-PROBE stream DTLS start after=")&&logged("trigger=timeout")&&logged("peerFingerprintMatch=1"));
    assert(seat.state()==classic::dtls::State::connected&&net.dtlsIn>=2);
    assert(classic::dtls::normalizeFingerprint(seat.peerFingerprint())==classic::dtls::normalizeFingerprint(media::attribute(announce,"fingerprint").value()));
    assert(!logged("DTLS not connected before PLAY"));
    // SCTP: the seat's INIT answered, upstream's six channels opened, the input version read,
    // then keepalive, activation (window state 0x0320), QoS and frame ACKs on their channels.
    assert(seatSctp.established()&&logged("CLASSIC-PROBE stream sctp established")&&logged("CLASSIC-STREAM sctp INIT in"));
    for(const auto sid:{0,2,4,6,8,10})assert(seatChannels.isOpen(static_cast<std::uint16_t>(sid)));
    assert(seatChannels.find(6)->label=="control_channel_partially_reliable"&&!seatChannels.find(6)->ordered);
    assert(logged("CLASSIC-PROBE stream control input version=2")&&logged("CLASSIC-PROBE stream control activation sent=1"));
    assert(net.codesBySid[0x0200<<8|0]>=1&&net.codesBySid[0x0320<<8|0]==1&&net.codesBySid[0x020b<<8|0]==2);
    assert(net.codesBySid[0x0207<<8|6]>=10&&net.codesBySid[0x0204<<8|6]>=2);
    // Recovery: frame 3 lost, 4 withheld, RFI 3..3 on SID 0 then the IDR backstop.
    assert(logged("CLASSIC-PROBE stream frame gap #1 before index=4")&&logged("CLASSIC-PROBE stream recovery RFI frames=3..3 sent=1"));
    assert(net.rfi==classic::control::frameInvalidation(3,3,0)&&net.codesBySid[0x0302<<8|0]>=1&&logged("CLASSIC-PROBE stream recovery IDR request #1 sent=1"));
    assert(logged("withheld=")&&logged("CLASSIC-PROBE stream AU #1 index=1 type=1 key=1")&&logged("nals=[32:"));
    // NACK: frame 5 lost seq 108 (FEC cannot help), frame 6 held behind it, 0x0317 for 108 on
    // SID 6, the seat retransmits, frame 5 then 6 complete; no new gap, no frame dropped.
    assert(logged("CLASSIC-NACK mode enabled=1 format=0x0317v2 sid=6 hold=52ms maxPackets=64"));
    assert(net.nackServed&&net.nack==classic::control::nack(0,{108})&&net.codesBySid[0x0317<<8|6]>=1&&net.retransmitted==1&&net.heldBack.empty());
    assert(logged("CLASSIC-NACK sent #1 frame=5 packets=1 seqs=108..108 attempt=1/")&&logged("CLASSIC-NACK recovered frame=5"));
    assert(logged("CLASSIC-PROBE stream nack enabled=1 held=1 ")&&logged("retransmitted=1 recovered=1 expired=0 unknown=0 sendFailed=0"));
    assert(logged("CLASSIC-NACK rtt first sample=")&&logged("CLASSIC-NACK t=5s enabled=1"));
    assert(!logged("CLASSIC-PROBE stream frame gap #2"));
    // Receive-path check against the public STUN server, from both sockets.
    assert(net.stunProbes==2&&logged("stun-probe s1.stun.gamestream.nvidia.com socket=video local=49005 mapped=203.0.x.x:50005 portPreserved=0"));
    assert(logged("stun-probe s1.stun.gamestream.nvidia.com socket=bundle local=49006 mapped=203.0.x.x:50006"));
    assert(logged("CLASSIC-STREAM resolve")==false&&logged("bundle targets 203.0.113.9:{47999}"));
    // Datagrams keep their source: the bundle peer answers from :47999, the STUN server from :19308.
    assert(logged("CLASSIC-PROBE stream bundle peer port 47999 answered first")&&!logged("stun-probe stray datagram"));
    assert(logged("shape=type=0001 len=")&&logged("0024:4 802a:8 0025:0 0008:20 8028:4]"));
    assert(logged("reason=\"time limit reached\"")&&logged("setup=200 announce=200 play=200 frames=5 key=1"));
    // Never logged: ICE password, ping payload, runtime key, session ID.
    const auto key=media::attribute(announce,"runtime.encryptionKey").value();
    const auto pwd=media::attribute(announce,"ice-pwd").value();
    for(const auto& l:notes)assert(l.find(serverPassword)==std::string::npos&&l.find(pingPayload)==std::string::npos&&l.find(key)==std::string::npos&&
                                   l.find(pwd)==std::string::npos&&l.find("seat-secret-id")==std::string::npos);
    {   // NACK with no RFI episode: frame 3 loses 106, frames 4 and 5 wait behind it, the seat
        // retransmits 106, and the decoder gets 3, 4, 5 in order, the release paced one at a time
        // through a decoder queue that takes one unit per stats call.
        notes.clear();methods.clear();
        Channel nackChannel;Net nackNet;nackNet.channel=&nackChannel;nackNet.nackScenario=nackNet.nackOnly=true;
        Decoder nackDecoder;nackDecoder.queue=true;
        classic::dtls::Endpoint nackSeat;std::string fp,err;assert(nackSeat.init(false,fp,err));
        nackNet.seat=&nackSeat;nackNet.clock=&clock;
        classic::sctp::Association sctp(0x5ea75eab,80);classic::sctp::DataChannels seatCh(sctp);nackNet.sctp=&sctp;nackNet.channels=&seatCh;
        nackNet.keyframe=net.keyframe;nackNet.delta=net.delta;
        const auto sdp=describeFor(fp);
        const std::string reply="RTSP/1.0 200 OK\r\nCSeq: 2\r\nSession: 77AB;timeout=60\r\nContent-Length: "+std::to_string(sdp.size())+"\r\n\r\n"+sdp;
        nackChannel.replies={"RTSP/1.0 200 OK\r\nCSeq: 1\r\n\r\n",reply,
            std::string("RTSP/1.0 200 OK\r\nCSeq: 3\r\nSession: 77AB\r\nTransport: source=203.0.113.9;X-GS-ServerPort=47998-47998\r\nx-nv-ping: 6\r\nx-nv-ping-payload: ")+pingPayload+"\r\n\r\n",
            "RTSP/1.0 200 OK\r\nCSeq: 4\r\n\r\n","RTSP/1.0 200 OK\r\nCSeq: 5\r\n\r\n","RTSP/1.0 200 OK\r\nCSeq: 6\r\n\r\n"};
        classic::Environment e=env;
        e.rtsp={&nackChannel,open,send,receive,close,ping};
        e.udp={&nackNet,udpOpen,udpPort,udpRoute,udpSend,udpReceive,udpClose,udpResolve};
        e.sink={&nackDecoder,sinkStart,sinkFrame,sinkStats,sinkStop};
        const auto r=classic::run(e,"https://alloc.example/","en-US","jwt","device",game,classic::ProbeTarget{});
        if(std::getenv("CLASSIC_TEST_VERBOSE"))for(const auto& l:notes)std::puts(l.c_str());
        assert(r.rtspPlay==200&&r.released&&nackNet.nackServed&&nackNet.retransmitted==1&&nackNet.heldBack.empty());
        assert(nackNet.nack==classic::control::nack(0,{106}));
        assert(!logged("CLASSIC-PROBE stream frame gap #1")&&!logged("recovery RFI frames=")&&logged("CLASSIC-NACK recovered frame=3"));
        const media::Bytes p3={0,0,0,1,0x02,0x01,0xd0,0x31},p4={0,0,0,1,0x02,0x01,0xd0,0x41},p5={0,0,0,1,0x02,0x01,0xd0,0x51};
        assert(nackDecoder.units.size()==5&&nackDecoder.units[2]==p3&&nackDecoder.units[3]==p4&&nackDecoder.units[4]==p5);
        // Paced: 4 and 5 each went into an empty queue (an unpaced release would push them at depth 2 and 3).
        assert(nackDecoder.depthAtPush.size()==5&&nackDecoder.depthAtPush[3]==1&&nackDecoder.depthAtPush[4]==1);
        assert(logged("CLASSIC-NACK paced release frame=4")&&logged("CLASSIC-NACK paced release frame=5")&&logged("paced=2 backlogPeak="));
        assert(logged("CLASSIC-PROBE stream nack enabled=1 held=1 ")&&logged("retransmitted=1 recovered=1 expired=0 unknown=0 sendFailed=0"));
    }
    // PS5 sandbox: explicit ports refused, only ephemeral binds. Adjacent ephemeral pair kept
    // when one shows up, else two independent ports (video below bundle) from a 64-socket pool.
    for(const std::uint16_t step:{std::uint16_t{1},std::uint16_t{7}}) {
        Channel quiet;quiet.replies={"RTSP/1.0 200 OK\r\nCSeq: 1\r\n\r\n",describeReply};
        Net busy;busy.channel=&quiet;busy.busy={49005};busy.step=step;Decoder idle;
        env.rtsp={&quiet,open,send,receive,close,ping};env.udp={&busy,udpOpen,udpPort,udpRoute,udpSend,udpReceive,udpClose};env.sink={&idle,sinkStart,sinkFrame,sinkStats,sinkStop};
        classic::ProbeTarget asked;if(step==7){useBareSeat=true;assert(classic::parseTarget("1920x1080@60 sdr",asked));}
        const auto fallback=classic::run(env,"https://alloc.example/","en-US","jwt","device",game,asked);
        useBareSeat=false;
        assert(fallback.released&&fallback.rtspSetup!=200&&!idle.started);
        // A seat that reports no geometry streams the profile that was asked for.
        if(step==7)assert(logged("CLASSIC-PROBE stream start 1920x1080@60 codec=HEVC"));
        if(step==1)assert(logged("CLASSIC-PROBE stream reserved selection=dynamic-adjacent video=50000 bundle=50001 pool=2")&&busy.ports.size()==2);
        else assert(logged("CLASSIC-PROBE stream reserved selection=dynamic-independent video=50000 bundle=50007 pool=64")&&busy.ports.size()==64&&busy.closed==64);
        assert(logged("CLASSIC-PROBE stream sockets video="));
    }
    {   // An 8-bit grant announces H.264: this PS5 decodes HEVC only as Main10 (OPN-MCU6TY: 20 s, no picture).
        Channel quiet;quiet.replies={"RTSP/1.0 200 OK\r\nCSeq: 1\r\n\r\n",describeReply};
        Net busy;busy.channel=&quiet;busy.busy={49005};busy.step=7;Decoder idle;
        env.rtsp={&quiet,open,send,receive,close,ping};env.udp={&busy,udpOpen,udpPort,udpRoute,udpSend,udpReceive,udpClose};env.sink={&idle,sinkStart,sinkFrame,sinkStats,sinkStop};
        useFreeSeat=true;const auto granted=classic::run(env,"https://alloc.example/","en-US","jwt","device",game,classic::ProbeTarget{});useFreeSeat=false;
        assert(granted.released&&granted.bitDepth==8&&!granted.hdrAnnounced);
        assert(logged("CLASSIC-PROBE stream start 1920x1080@60 codec=H264 bitDepth=8")&&logged("CLASSIC-PROBE seat grants 8 bits: announcing H.264"));
        notes.clear();
        Channel named;named.replies={"RTSP/1.0 200 OK\r\nCSeq: 1\r\n\r\n",describeReply};
        Net unused;unused.channel=&named;Decoder never;
        env.rtsp={&named,open,send,receive,close,ping};env.udp={&unused,udpOpen,udpPort,udpRoute,udpSend,udpReceive,udpClose};env.sink={&never,sinkStart,sinkFrame,sinkStats,sinkStop};
        useNamedSeat=true;const auto refused=classic::run(env,"https://alloc.example/","en-US","jwt","device",game,classic::ProbeTarget{});useNamedSeat=false;
        assert(refused.released&&refused.rtspSetup!=200&&!never.started&&!std::strcmp(refused.reason,"the seat granted 8-bit HEVC, which this PS5 cannot decode"));
        assert(logged("CLASSIC-PROBE seat names 8-bit HEVC")&&!logged("CLASSIC-PROBE stream start"));
        // An H.264 request does not change that: the seat named HEVC.
        notes.clear();
        Channel namedH264;namedH264.replies={"RTSP/1.0 200 OK\r\nCSeq: 1\r\n\r\n",describeReply};
        Net unusedH264;unusedH264.channel=&namedH264;Decoder neverH264;
        env.rtsp={&namedH264,open,send,receive,close,ping};env.udp={&unusedH264,udpOpen,udpPort,udpRoute,udpSend,udpReceive,udpClose};env.sink={&neverH264,sinkStart,sinkFrame,sinkStats,sinkStop};
        classic::ProbeTarget h264;assert(classic::parseTarget("1920x1080@60 sdr h264",h264)&&h264.h264);
        useNamedSeat=true;const auto refusedH264=classic::run(env,"https://alloc.example/","en-US","jwt","device",game,h264);useNamedSeat=false;
        assert(refusedH264.released&&!neverH264.started&&!std::strcmp(refusedH264.reason,"the seat granted 8-bit HEVC, which this PS5 cannot decode"));
        assert(logged("CLASSIC-PROBE seat names 8-bit HEVC")&&!logged("CLASSIC-PROBE stream start"));
    }
    {   // Level 4: playable session until the user quits.
        notes.clear();methods.clear();
        Channel playChannel;Net playNet;playNet.channel=&playChannel;playNet.play=true;Decoder playDecoder;Player player;player.decoder=&playDecoder;
        classic::dtls::Endpoint playSeat;std::string fp,err;assert(playSeat.init(false,fp,err));
        playNet.seat=&playSeat;playNet.clock=&clock;
        classic::sctp::Association sctp(0x5ea75ea8,77);classic::sctp::DataChannels seatCh(sctp);playNet.sctp=&sctp;playNet.channels=&seatCh;
        playNet.keyframe=net.keyframe;playNet.delta=net.delta;
        const auto sdp=describeFor(fp);
        const std::string reply="RTSP/1.0 200 OK\r\nCSeq: 2\r\nSession: 77AB;timeout=60\r\nContent-Length: "+std::to_string(sdp.size())+"\r\n\r\n"+sdp;
        playChannel.replies={"RTSP/1.0 200 OK\r\nCSeq: 1\r\n\r\n",reply,
            std::string("RTSP/1.0 200 OK\r\nCSeq: 3\r\nSession: 77AB\r\nTransport: source=203.0.113.9;X-GS-ServerPort=47998-47998\r\nx-nv-ping: 6\r\nx-nv-ping-payload: ")+pingPayload+"\r\n\r\n",
            "RTSP/1.0 200 OK\r\nCSeq: 4\r\n\r\n","RTSP/1.0 200 OK\r\nCSeq: 5\r\n\r\n","RTSP/1.0 200 OK\r\nCSeq: 6\r\n\r\n"};
        classic::Environment play;play.request=cloud;play.note=note;play.maxPolls=1;play.verbose=true;
        play.rtsp={&playChannel,open,send,receive,close,ping};
        play.level=4;play.streamMs=0;play.stallMs=600000;
        play.udp={&playNet,udpOpen,udpPort,udpRoute,udpSend,udpReceive,udpClose,udpResolve};
        play.sink={&playDecoder,sinkStart,sinkFrame,sinkStats,sinkStop,sinkAudioStart,sinkAudio};
        play.session={&player,playerStop,playerReady,playerCollect,playerControl};
        play.clock=fakeClock;play.clockContext=&clock;
        classic::ProbeTarget target;assert(classic::parseTarget("3840x2160@120 sdr play",target)&&target.play&&target.stream);
        const auto r=classic::run(play,"https://alloc.example/","en-US","jwt","device",game,target);
        if(std::getenv("CLASSIC_TEST_VERBOSE"))for(const auto& l:notes)std::puts(l.c_str());
        assert(r.rtspPlay==200&&r.released&&methods.back()=="DELETE"&&playChannel.sent.back().rfind("TEARDOWN ",0)==0);
        assert(logged("reason=\"user quit\"")&&logged("CLASSIC-PROBE stream user quit after=")&&player.collects<20000);
        // Audio: DTLS-SRTP keys, three Opus/RED packets decrypted into the sink in order.
        assert(logged("CLASSIC-PROBE stream audio keys ready (tag=10 bytes)")&&logged("CLASSIC-PROBE stream audio decoder started"));
        assert(playDecoder.audioStarted&&playDecoder.audio==playNet.opus&&playDecoder.audioTypes==(std::vector<unsigned>{111,111,63}));
        assert(logged("CLASSIC-PROBE stream audio packet #1 seq=10 pt=111")&&logged("CLASSIC-PROBE stream audio packets=3 decryptFailed=0"));
        // Input: ready once, gamepad state on SID 10, key and button on SID 0 (with the activation's
        // haptics), mouse motion on SID 6, pad descriptors on SID 0; released on quit.
        assert(player.readyOn==1&&player.readyOff==1&&player.finals==1&&logged("CLASSIC-PROBE stream input ready after="));
        assert(playNet.codesBySid[0x020d<<8|10]==1&&playNet.codesBySid[0x0206<<8|6]==1&&playNet.codesBySid[0x0206<<8|0]>=4);
        assert(playNet.codesBySid[0x020d<<8|0]>=4); // activation descriptor, pad registered, neutral + empty descriptor on quit
        assert(logged("CLASSIC-STREAM input #1 type=descriptor sid=0")&&logged("type=gamepad sid=10")&&logged("type=mouseRel sid=6"));
        assert(logged("CLASSIC-STREAM input packet rejected bytes=4 error=2")&&logged("CLASSIC-PROBE stream input released packets=2"));
        assert(logged("CLASSIC-PROBE stream input ready=1 sent=")&&logged("rejected=1 rumble=1 userQuit=1 serverEnded=0"));
        // Rumble back on control_channel_reliable, handed to the session as is.
        bool rumble=false;for(const auto& c:player.controls)rumble=rumble||(c.size()>=4&&c[0]==0x0b&&c[1]==0x01);
        assert(rumble&&logged("CLASSIC-PROBE stream rumble #1 sid=0 bytes=10 raw=01 00 06 00 00 00 00 80 00 40 "));
        assert(playDecoder.started&&playDecoder.stopped&&playDecoder.units.size()==2);
        for(const auto& l:notes)assert(l.find("seat-secret-id")==std::string::npos&&l.find(serverPassword)==std::string::npos);
    }
    // Sony DS4 HID: only with both ri.hidDeviceMask bits, and exactly one device on the seat at a time.
    // The third session never gets its attach through: XInput has to come back.
    for(int variant=0;variant<3;++variant) {
        const char* mask=variant==1?"0x4":"0x5";
        const bool admitted=!std::strcmp(mask,"0x5");
        notes.clear();methods.clear();
        Channel playChannel;Net playNet;playNet.channel=&playChannel;playNet.play=playNet.sony=true;Decoder playDecoder;SonyPlayer player;player.decoder=&playDecoder;player.net=&playNet;player.refuseAttach=variant==2;
        classic::dtls::Endpoint playSeat;std::string fp,err;assert(playSeat.init(false,fp,err));
        playNet.seat=&playSeat;playNet.clock=&clock;
        classic::sctp::Association sctp(0x5ea75eaa,79);classic::sctp::DataChannels seatCh(sctp);playNet.sctp=&sctp;playNet.channels=&seatCh;
        playNet.keyframe=net.keyframe;playNet.delta=net.delta;
        const auto sdp=describeFor(fp)+"a=x-nv-ri.hidDeviceMask:"+mask+"\r\n";
        const std::string reply="RTSP/1.0 200 OK\r\nCSeq: 2\r\nSession: 77AB;timeout=60\r\nContent-Length: "+std::to_string(sdp.size())+"\r\n\r\n"+sdp;
        playChannel.replies={"RTSP/1.0 200 OK\r\nCSeq: 1\r\n\r\n",reply,
            std::string("RTSP/1.0 200 OK\r\nCSeq: 3\r\nSession: 77AB\r\nTransport: source=203.0.113.9;X-GS-ServerPort=47998-47998\r\nx-nv-ping: 6\r\nx-nv-ping-payload: ")+pingPayload+"\r\n\r\n",
            "RTSP/1.0 200 OK\r\nCSeq: 4\r\n\r\n","RTSP/1.0 200 OK\r\nCSeq: 5\r\n\r\n","RTSP/1.0 200 OK\r\nCSeq: 6\r\n\r\n"};
        classic::Environment play;play.request=cloud;play.note=note;play.maxPolls=1;play.verbose=true;
        play.rtsp={&playChannel,open,send,receive,close,ping};
        play.level=4;play.streamMs=0;play.stallMs=600000;
        play.udp={&playNet,udpOpen,udpPort,udpRoute,udpSend,udpReceive,udpClose,udpResolve};
        play.sink={&playDecoder,sinkStart,sinkFrame,sinkStats,sinkStop,sinkAudioStart,sinkAudio};
        play.session={static_cast<Player*>(&player),sonyStop,playerReady,sonyCollectInput,playerControl,nullptr,sonyMode,sonyCollect,sonyRumble};
        play.clock=fakeClock;play.clockContext=&clock;
        classic::ProbeTarget target;assert(classic::parseTarget("3840x2160@120 sdr play",target));
        const auto r=classic::run(play,"https://alloc.example/","en-US","jwt","device",game,target);
        if(std::getenv("CLASSIC_TEST_VERBOSE"))for(const auto& l:notes)std::puts(l.c_str());
        assert(r.released&&logged("reason=\"user quit\"")&&player.collects<20000&&playNet.sonyEarly);
        const auto attach=sonyDevice(playNet,1),removal=sonyDevice(playNet,3);
        if(!admitted) {
            assert(logged("hidDeviceMask=0x4 (ds4=1 ds5=0 game=0) sonyDs4=0"));
            assert(!attach&&!removal&&!player.sonyCollects&&player.modes.empty()&&player.rumbles.empty());
            continue;
        }
        // The XInput pad announced first is retired (neutral report, empty descriptor) right before the attach.
        const auto& sent=playNet.reliableInput;
        const auto announcedAfter=[&](std::size_t at){return std::any_of(sent.begin()+static_cast<std::ptrdiff_t>(at),sent.end(),[](const auto& b){return isDescriptor(b,0x0101);});};
        if(variant==2) {
            const auto first=std::find_if(sent.begin(),sent.end(),[](const auto& b){return isDescriptor(b,0x0101);});
            const auto retired=std::find_if(first,sent.end(),[](const auto& b){return isDescriptor(b,0);});
            assert(player.retiredCollects&&!attach&&player.modes.empty()&&retired!=sent.end());
            assert(announcedAfter(static_cast<std::size_t>(retired-sent.begin())));
            continue;
        }
        assert(attach>=3&&sent[attach-3].size()==52&&sent[attach-2].size()==52);
        const auto& neutral=sent[attach-3];const auto& descriptor=sent[attach-2];
        assert(neutral[22]==1&&neutral[23]==1&&std::all_of(neutral.begin()+26,neutral.begin()+38,[](std::uint8_t b){return b==0;}));
        assert(descriptor[22]==0&&descriptor[23]==0);
        // The removal was refused at first, and still reached the seat after a neutral report.
        assert(player.detachedAt>=20&&removal>attach&&sent[removal-2].size()==76&&sent[removal-2][12+5]==0x08);
        assert(std::any_of(sent.begin()+static_cast<std::ptrdiff_t>(attach),sent.begin()+static_cast<std::ptrdiff_t>(removal-2),
                           [](const auto& b){return b.size()==76&&b[12+5]==0x28;})); // Cross held on the DS4
        // The pad that came back is announced as XInput again, with its state on SID 10.
        assert(announcedAfter(removal)&&playNet.codesBySid[0x020d<<8|10]==2);
        assert(player.modes==(std::vector<bool>{true,false})&&logged("sony-hid detached"));
        // Only rumble for the attached DS4 on control_channel_reliable plays: byte 5 is the large motor.
        assert(playNet.sonyLate&&player.rumbles==(std::vector<std::pair<unsigned,unsigned>>{{0x8000,0x4000}}));
    }
    // Playable failures: 1 the seat closes DTLS mid-session (dead input must end the stream),
    // 2 the seat certificate does not match DESCRIBE (nothing from the bundle is used, no PLAY),
    // 3 the user quits while PLAY is pending and the seat never answers it.
    // 4 the first picture is presented 1 ms before the startup deadline: the session must go on.
    for(int variant=1;variant<=4;++variant) {
        notes.clear();methods.clear();
        Channel playChannel;Net playNet;playNet.channel=&playChannel;playNet.play=true;Decoder playDecoder;Player player;player.decoder=&playDecoder;
        classic::dtls::Endpoint playSeat,stranger;std::string fp,other,err;assert(playSeat.init(false,fp,err)&&stranger.init(false,other,err));
        playNet.seat=&playSeat;playNet.clock=&clock;
        classic::sctp::Association sctp(0x5ea75ea9,78);classic::sctp::DataChannels seatCh(sctp);playNet.sctp=&sctp;playNet.channels=&seatCh;
        playNet.keyframe=net.keyframe;playNet.delta=net.delta;
        playNet.closeAfterRumble=variant==1;player.stays=variant==1||variant==4;
        playDecoder.clock=&clock;playDecoder.latePicture=variant==4;
        if(variant==3){playChannel.silentPlay=true;player.quitDuringPlay=&playChannel;}
        const auto sdp=describeFor(variant==2?other:fp);
        const std::string reply="RTSP/1.0 200 OK\r\nCSeq: 2\r\nSession: 77AB;timeout=60\r\nContent-Length: "+std::to_string(sdp.size())+"\r\n\r\n"+sdp;
        playChannel.replies={"RTSP/1.0 200 OK\r\nCSeq: 1\r\n\r\n",reply,
            std::string("RTSP/1.0 200 OK\r\nCSeq: 3\r\nSession: 77AB\r\nTransport: source=203.0.113.9;X-GS-ServerPort=47998-47998\r\nx-nv-ping: 6\r\nx-nv-ping-payload: ")+pingPayload+"\r\n\r\n",
            "RTSP/1.0 200 OK\r\nCSeq: 4\r\n\r\n","RTSP/1.0 200 OK\r\nCSeq: 5\r\n\r\n","RTSP/1.0 200 OK\r\nCSeq: 6\r\n\r\n"};
        classic::Environment play;play.request=cloud;play.note=note;play.maxPolls=1;play.verbose=true;
        play.rtsp={&playChannel,open,send,receive,close,ping};
        play.level=4;play.streamMs=0;play.stallMs=600000;
        play.udp={&playNet,udpOpen,udpPort,udpRoute,udpSend,udpReceive,udpClose,udpResolve};
        play.sink={&playDecoder,sinkStart,sinkFrame,sinkStats,sinkStop,sinkAudioStart,sinkAudio};
        play.session={&player,playerStop,playerReady,playerCollect,playerControl};
        play.clock=fakeClock;play.clockContext=&clock;
        classic::ProbeTarget target;assert(classic::parseTarget("3840x2160@120 sdr play",target));
        const auto r=classic::run(play,"https://alloc.example/","en-US","jwt","device",game,target);
        if(std::getenv("CLASSIC_TEST_VERBOSE"))for(const auto& l:notes)std::puts(l.c_str());
        assert(r.released&&!r.seatHeld()&&methods.back()=="DELETE"&&playChannel.sent.back().rfind("TEARDOWN ",0)==0);
        if(variant==1) {
            assert(r.rtspPlay==200&&r.pictureShown()&&!r.userQuit&&player.collects<20000);
            assert(logged("reason=\"the control connection closed (DTLS)\"")&&std::string(r.reason)=="the control connection closed (DTLS)");
            assert(player.readyOn==1&&player.readyOff==1&&logged("CLASSIC-PROBE stream input released"));
        } else if(variant==2) {
            assert(r.rtspPlay==-1&&!r.pictureShown()&&!playDecoder.started&&playSeat.state()!=classic::dtls::State::connected);
            for(const auto& sent:playChannel.sent)assert(sent.rfind("PLAY ",0)!=0);
            assert(logged("(seat certificate does not match DESCRIBE)")&&!logged("audio keys")&&!logged("sctp established"));
            assert(std::string(r.reason)=="the control connection did not come up (DTLS certificate mismatch)"&&player.readyOn==0);
        } else if(variant==3) {
            assert(r.userQuit&&!r.pictureShown()&&logged("CLASSIC-PROBE stream stop: user quit during PLAY")&&!logged("PLAY got no answer"));
        } else {
            assert(r.userQuit&&r.pictureShown()&&!logged("no picture within")&&logged("reason=\"user quit\""));
        }
    }
    std::puts("classic stream: SETUP/ANNOUNCE/PLAY, NATT, SRTP-GCM video, frame assembly, RR, port fallback, bundle DTLS before PLAY, playable session (audio, input, rumble, quit) and release passed");
}
