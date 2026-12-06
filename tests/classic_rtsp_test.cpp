// SPDX-License-Identifier: GPL-3.0-or-later
#include "classic_probe.hpp"
#include "classic_rtsp.hpp"
#include "vendor/cJSON.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>
using namespace opennow;
namespace rtsp=opennow::classic::rtsp;
namespace {
std::vector<std::string> notes;
void note(void*,const char* line){notes.emplace_back(line);}
bool logged(const char* text){for(const auto& l:notes)if(l.find(text)!=std::string::npos)return true;return false;}
std::string endpointOf(const char* json){auto* root=cJSON_Parse(json);std::string out;const bool ok=rtsp::endpoint(root,out);cJSON_Delete(root);return ok?out:"<none>";}
const char* describeSdp=
 "v=0\r\no=SdpTest 1234 2 IN IP4 203.0.113.9\r\ns=NVIDIA\r\n"
 "a=x-nv-general.nativeRtcOnBundlePort:1\r\na=x-nv-general.enableUnifiedSocket:0\r\na=x-nv-general.rtcpOnSctp:1\r\n"
 "a=x-nv-general.pingVersion:6\r\na=x-nv-general.iceUserNameFragmentV2:abcd\r\na=x-nv-general.icePasswordV2:super-secret-password-22\r\n"
 "a=x-nv-general.dtlsFingerprintV2:AA:BB:CC\r\na=x-nv-runtime.encryptionKey:00112233445566778899AABBCCDDEEFF00112233445566778899AABBCCDDEEFF\r\n"
 "a=x-nv-ri.hidDeviceMask:0xffffffff;;a=x-nv-video[0].maxFPS:120\r\na=x-nv-aqos.someUnrelatedKnob:7\r\n"
 "m=video 0 RTP/AVP 96\r\nc=IN IP4 203.0.113.9\r\na=control:streamid=video/0\r\na=candidate:1 1 udp 1 203.0.113.9 49005 typ host\r\n";
// Scripted RTSP server for the probe's channel.
struct Server {
    std::string url,session;std::vector<std::string> sent;std::deque<std::string> replies;bool opened=false,closed=false,refuse=false;
    unsigned hold=0; // receives that return nothing before the next reply
};
bool open(void* p,const char* url,const char* session,char* error,std::size_t size){auto& s=*static_cast<Server*>(p);s.url=url;s.session=session;if(s.refuse){std::snprintf(error,size,"%s","TLS hostname mismatch");return false;}s.opened=true;return true;}
bool send(void* p,const std::string& text){static_cast<Server*>(p)->sent.push_back(text);return true;}
bool receive(void* p,std::string& buffer,unsigned){auto& s=*static_cast<Server*>(p);if(s.hold){--s.hold;return true;}if(s.replies.empty())return true;buffer+=s.replies.front();s.replies.pop_front();return true;}
void close(void* p){static_cast<Server*>(p)->closed=true;}
Response reply(const char* body){return {200,const_cast<char*>(body),std::strlen(body),nullptr};}
const char* seat=R"({"requestStatus":{"statusCode":1},"session":{"sessionId":"seat-secret-id","status":2,
 "connectionInfo":[{"usage":14,"appLevelProtocol":6,"resourcePath":"rtsps://seat.example.nvidiagrid.net:48322"}]}})";
Response cloud(void*,const char* method,const char*,const char*,const char*,const char*){return reply(!std::strcmp(method,"DELETE")?"{}":seat);}
}
int main() {
    // Endpoint selection matches cloudmatch.rs session_info.
    assert(endpointOf(R"({"connectionInfo":[{"usage":14,"appLevelProtocol":4,"ip":"webrtc.example","port":443},{"usage":16,"ip":"203.0.113.9","port":322}]})")=="rtsps://203.0.113.9:322");
    assert(endpointOf(R"({"connectionInfo":[{"usage":14,"appLevelProtocol":6,"resourcePath":"rtsps://user:pw@seat.example:48322"},{"usage":14,"appLevelProtocol":1,"ip":"seat.example","port":48010}]})")=="rtsps://seat.example:48010");
    assert(endpointOf(R"({"connectionInfo":[{"usage":14,"appLevelProtocol":6,"resourcePath":"rtsps://seat.example:48322/x?y"}]})")=="rtsps://seat.example:48322");
    assert(endpointOf(R"({"connectionInfo":[{"usage":16,"ip":"2001:db8::1","port":322}]})")=="rtsps://[2001:db8::1]:322");
    assert(endpointOf(R"({"connectionInfo":[{"usage":2,"ip":"203.0.113.9","port":322},{"usage":16,"ip":"203.0.113.9","port":0}]})")=="<none>");
    std::string ws,target;
    assert(rtsp::urls("rtsps://seat.example:48322",ws,target)&&ws=="wss://seat.example:48322/rtsp"&&target=="rtsps://seat.example:48322");
    assert(rtsp::urls("rtsps://seat.example",ws,target)&&ws=="wss://seat.example:322/rtsp");
    assert(rtsp::urls("rtsps://[2001:db8::1]:322",ws,target)&&ws=="wss://[2001:db8::1]:322/rtsp");
    for(const char* bad:{"rtsp://seat.example:322","rtsps://u@seat.example:1","rtsps://seat.example:0","rtsps://seat.example:x","rtsps://","rtsps://[::1"})assert(!rtsp::urls(bad,ws,target));

    // Requests carry CSeq and Request-Id like the official client.
    const auto text=rtsp::request("DESCRIBE","rtsps://seat.example:322",2,{{"X-GS-Version","14.2"},{"Accept","application/sdp"}});
    assert(text=="DESCRIBE rtsps://seat.example:322 RTSP/1.0\r\nCSeq: 2\r\nRequest-Id: 2\r\nX-GS-Version: 14.2\r\nAccept: application/sdp\r\n\r\n");
    assert(rtsp::request("ANNOUNCE","t",3,{},"v=0\r\n").find("Content-Length: 5\r\n\r\nv=0\r\n")!=std::string::npos);

    // Parser: padding, waiting for the body, Request-Id fallback, malformed input.
    std::string buffer="\r\n\r\nRTSP/1.0 200 OK\r\nCSeq: 2\r\nSession: ABC;timeout=60\r\nContent-Length: 4\r\n\r\nv=";
    rtsp::Response response;
    assert(rtsp::take(buffer,response)==0);
    buffer+="0\r\nRTSP/1.0 200 OK\r\nRequest-Id: 3\r\n\r\n";
    assert(rtsp::take(buffer,response)==1&&response.status==200&&response.cseq==2&&response.body=="v=0\r"&&response.header("session")=="ABC;timeout=60");
    assert(rtsp::take(buffer,response)==1&&response.cseq==3&&buffer.empty());
    buffer="hello world\r\n\r\n";assert(rtsp::take(buffer,response)==-1);
    // Lenient status line (upstream only needs "<protocol> <code>") and server-initiated requests.
    buffer="rtsp/1.0 200\r\ncseq: 4\r\n\r\n";assert(rtsp::take(buffer,response)==1&&response.status==200&&response.cseq==4&&!response.request);
    buffer="GET_PARAMETER rtsps://x RTSP/1.0\r\nCSeq: 1\r\nContent-Length: 2\r\n\r\nabRTSP/1.0 200 OK\r\nCSeq: 1\r\n\r\n";
    assert(rtsp::take(buffer,response)==1&&response.request&&response.method=="GET_PARAMETER"&&response.body=="ab");
    assert(rtsp::take(buffer,response)==1&&!response.request&&response.status==200);
    // Raw preview: escaped, bounded, credentials and candidates redacted.
    const auto shown=rtsp::preview("RTSP/1.0 200 OK\r\nx-nv-sessionid: seat-secret-id\r\na=x-nv-general.icePasswordV2:pw123\r\na=candidate:1 1 udp 1 203.0.113.9 49005 typ host\r\n\x01",300);
    assert(shown.find("RTSP/1.0 200 OK\\r\\n")==0&&shown.find("x-nv-sessionid:<redacted>")!=std::string::npos&&shown.find("\\x01")!=std::string::npos);
    assert(shown.find("seat-secret")==std::string::npos&&shown.find("pw123")==std::string::npos&&shown.find("49005")==std::string::npos);
    assert(rtsp::preview(std::string(1000,'a'),50).size()==53);
    // Packed SDP sections and the RTSP Session header are redacted one by one.
    const auto packed=rtsp::preview("Session: ABC123;timeout=60\r\nCSeq: 4\r\na=control:track;;a=x-nv-general.icePasswordV2:secret1||a=x-nv-general.dtlsFingerprint:AB:CD;;a=rtpmap:96 H265/90000\r\n",400);
    assert(packed.find("ABC123")==std::string::npos&&packed.find("secret1")==std::string::npos&&packed.find("AB:CD")==std::string::npos);
    assert(packed.find("Session:<redacted>\\r\\nCSeq: 4\\r\\n")==0&&packed.find("a=control:track;;a=x-nv-general.icePasswordV2:<redacted>||a=x-nv-general.dtlsFingerprint:<redacted>;;a=rtpmap:96 H265/90000\\r\\n")!=std::string::npos);
    {   // A long packed line: bounded output, sections redacted up to the cut.
        std::string longLine;for(int i=0;i<20000;++i)longLine+="a=x-nv-general.icePasswordV2:pw"+std::to_string(i)+";;a=k"+std::to_string(i)+":v;;";
        const auto cut=rtsp::preview(longLine,300);
        assert(cut.size()==303&&cut.find("a=x-nv-general.icePasswordV2:<redacted>;;a=k0:v;;")==0&&cut.find(":pw")==std::string::npos);
    }
    buffer="RTSP/1.0 200 OK\r\nContent-Length: 99999999999\r\n\r\n";assert(rtsp::take(buffer,response)==-1);

    // DESCRIBE summary keeps transport flags, hides credentials and keys.
    assert(rtsp::sensitive("general.icePasswordV2")&&rtsp::sensitive("runtime.encryptionKey")&&!rtsp::sensitive("general.rtcpOnSctp"));
    notes.clear();rtsp::summarize(describeSdp,note,nullptr);
    assert(logged("general.nativeRtcOnBundlePort=1")&&logged("general.rtcpOnSctp=1")&&logged("general.pingVersion=6")&&logged("video[0].maxFPS=120"));
    assert(logged("ri.hidDeviceMask=0xffffffff")&&logged("control=streamid=video/0")&&logged("sdp-line m=video 0 RTP/AVP 96"));
    assert(logged("general.icePasswordV2=<24 bytes>")&&logged("runtime.encryptionKey=<64 bytes>"));
    // Only the transport/video keys are dumped; the rest is counted so the log cap is never hit.
    assert(!logged("someUnrelatedKnob")&&logged("CLASSIC-RTSP sdp summary lines=")&&logged("omittedAttributes=2"));
    for(const auto& l:notes)assert(l.find("super-secret")==std::string::npos&&l.find("AA:BB:CC")==std::string::npos&&l.find("00112233")==std::string::npos&&l.find("abcd")==std::string::npos&&l.find("49005")==std::string::npos);

    // Probe end to end: ready seat -> OPTIONS, DESCRIBE, TEARDOWN, then DELETE.
    {
        Server server;
        server.replies={"RTSP/1.0 200 OK\r\nCSeq: 1\r\nPublic: OPTIONS, DESCRIBE, SETUP, PLAY\r\n\r\n",
            std::string("RTSP/1.0 200 OK\r\nCSeq: 2\r\nSession: 77AB;timeout=60\r\nContent-Type: application/sdp\r\nContent-Length: ")+std::to_string(std::strlen(describeSdp))+"\r\n\r\n"+describeSdp,
            "\r\nRTSP/1.0 200 OK\r\nCSeq: 3\r\n\r\n"};
        classic::Environment env;env.request=cloud;env.note=note;env.maxPolls=1;env.verbose=true;
        env.rtsp={&server,open,send,receive,close};
        notes.clear();Game game;std::snprintf(game.id,sizeof(game.id),"%s","42");
        const auto result=classic::run(env,"https://alloc.example/","en-US","jwt","device",game,classic::ProbeTarget{});
        assert(result.ready&&result.released&&result.rtspOptions==200&&result.rtspDescribe==200);
        assert(server.url=="wss://seat.example.nvidiagrid.net:48322/rtsp"&&server.session=="seat-secret-id"&&server.closed);
        assert(server.sent.size()==3&&server.sent[0].rfind("OPTIONS rtsps://seat.example.nvidiagrid.net:48322 RTSP/1.0\r\nCSeq: 1\r\n",0)==0);
        assert(server.sent[0].find("X-GS-Version: 14.2\r\n")!=std::string::npos&&server.sent[0].find("x-nv-sessionid: seat-secret-id\r\n")!=std::string::npos);
        assert(server.sent[1].find("x-nv-abtesting: 2\r\n")!=std::string::npos&&server.sent[2].rfind("TEARDOWN ",0)==0&&server.sent[2].find("Session: 77AB\r\n")!=std::string::npos);
        assert(logged("CLASSIC-RTSP DESCRIBE status=200")&&logged("general.nativeRtcOnBundlePort=1")&&logged("rtsp=200/200 released=1"));
        for(const auto& l:notes)assert(l.find("seat-secret-id")==std::string::npos&&l.find("super-secret")==std::string::npos);
        // Production logs keep the DESCRIBE size line, not the attribute dump.
        notes.clear();rtsp::summarize(describeSdp,note,nullptr,false);
        assert(notes.size()==1&&logged("CLASSIC-RTSP describe bytes=")&&!logged("general.nativeRtcOnBundlePort=1"));
    }
    // A reply that lands in the last receive slice (the tenth 100 ms slice of 1 s) is still taken.
    {
        Server server;server.hold=9;
        server.replies={"RTSP/1.0 200 OK\r\nCSeq: 1\r\n\r\n","RTSP/1.0 404 Not Found\r\nCSeq: 2\r\n\r\n"};
        classic::Environment env;env.request=cloud;env.note=note;env.maxPolls=1;env.rtspTimeoutMs=1000;env.rtsp={&server,open,send,receive,close};
        notes.clear();Game game;std::snprintf(game.id,sizeof(game.id),"%s","42");
        const auto result=classic::run(env,"https://alloc.example/","en-US","jwt","device",game,classic::ProbeTarget{});
        assert(result.rtspOptions==200&&result.rtspDescribe==404&&!logged("OPTIONS timed out"));
    }
    // Unexpected leading bytes: logged raw, then the parser resynchronises on the response.
    {
        Server server;
        server.replies={"\x01\x02junk\r\n\r\nRTSP/1.0 200 OK\r\nCSeq: 1\r\n\r\n",
            "ANNOUNCE rtsps://x RTSP/1.0\r\nCSeq: 9\r\n\r\nRTSP/1.0 404 Not Found\r\nCSeq: 2\r\n\r\n"};
        classic::Environment env;env.request=cloud;env.note=note;env.maxPolls=1;env.rtsp={&server,open,send,receive,close};
        notes.clear();Game game;std::snprintf(game.id,sizeof(game.id),"%s","42");
        const auto result=classic::run(env,"https://alloc.example/","en-US","jwt","device",game,classic::ProbeTarget{});
        assert(result.rtspOptions==200&&result.rtspDescribe==404&&result.released);
        assert(logged("CLASSIC-RTSP OPTIONS raw bytes=")&&logged("\\x01\\x02junk")&&logged("OPTIONS malformed response"));
        assert(logged("server request method=ANNOUNCE"));
    }
    // TLS or upgrade failure is logged and the seat is still released.
    {
        Server server;server.refuse=true;
        classic::Environment env;env.request=cloud;env.note=note;env.maxPolls=1;env.rtsp={&server,open,send,receive,close};
        notes.clear();Game game;std::snprintf(game.id,sizeof(game.id),"%s","42");
        const auto result=classic::run(env,"https://alloc.example/","en-US","jwt","device",game,classic::ProbeTarget{});
        assert(result.released&&result.rtspOptions==-1&&logged("CLASSIC-RTSP connect failed: TLS hostname mismatch")&&server.sent.empty());
    }
    std::puts("classic RTSP: endpoints, framing, DESCRIBE redaction and probe handshake passed");
}
