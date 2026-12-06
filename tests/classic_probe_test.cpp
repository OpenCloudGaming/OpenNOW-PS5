// SPDX-License-Identifier: GPL-3.0-or-later
#include "classic_probe.hpp"
#include "classic_media.hpp"
#include <tuple>
#include "vendor/cJSON.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
using namespace opennow;
namespace {
Response reply(const char* body,long status=200){return {status,const_cast<char*>(body),std::strlen(body),nullptr};}
struct Mock {
    std::vector<std::string> calls,notes,trusted;
    std::string createBody;
    const char* created=R"({"requestStatus":{"statusCode":1},"session":{"sessionId":"seat-secret-id","status":1,"seatSetupInfo":{"seatSetupStep":1},"sessionControlInfo":{"ip":["203.0.113.50"],"port":443}}})";
    long createStatus=200;
    std::vector<const char*> polls;unsigned pollIndex=0;
    long deleteStatus=200,firstDeleteStatus=0;
    unsigned sleeps=0;
};
Response request(void* p,const char* method,const char* url,const char* body,const char*,const char*) {
    auto& m=*static_cast<Mock*>(p);
    m.calls.emplace_back(std::string(method)+" "+url);
    if(!std::strcmp(method,"POST")){m.createBody=body;return reply(m.created,m.createStatus);}
    if(!std::strcmp(method,"GET")){const char* next=m.polls.empty()?"{}":m.polls[m.pollIndex<m.polls.size()?m.pollIndex:m.polls.size()-1];++m.pollIndex;return reply(next);}
    if(!std::strcmp(method,"DELETE")){if(m.firstDeleteStatus){const long s=m.firstDeleteStatus;m.firstDeleteStatus=0;return reply("{}",s);}return reply("{}",m.deleteStatus);}
    return reply("{}",500);
}
bool trust(void* p,const char* url){static_cast<Mock*>(p)->trusted.emplace_back(url);return true;}
void note(void* p,const char* line){static_cast<Mock*>(p)->notes.emplace_back(line);}
void sleep(void* p,unsigned){++static_cast<Mock*>(p)->sleeps;}
classic::Environment environment(Mock& m){
    classic::Environment env;env.request=request;env.context=&m;env.trust=trust;env.note=note;env.noteContext=&m;env.sleep=sleep;env.sleepContext=&m;env.maxPolls=5;return env;
}
Game fixtureGame(){Game g;std::snprintf(g.id,sizeof(g.id),"%s","100013311");std::snprintf(g.title,sizeof(g.title),"%s","Fixture Game");g.owned=true;return g;}
const cJSON* item(const cJSON* j,const char* k){return cJSON_GetObjectItemCaseSensitive(j,k);}
bool logged(const Mock& m,const char* text){for(const auto& line:m.notes)if(line.find(text)!=std::string::npos)return true;return false;}
const char* readySeat=R"({"requestStatus":{"statusCode":1},"session":{"sessionId":"seat-secret-id","status":2,"gpuType":"RTX4080",
 "monitorSettings":[{"widthInPixels":3840,"heightInPixels":2160,"framesPerSecond":120,"sdrHdrMode":1,"dpi":96}],
 "negotiatedStreamProfile":{"resolution":"3840x2160","fps":120,"codec":"H265","colorQuality":"10bit_420","enableHdr":true},
 "finalizedStreamingFeatures":{"bitDepth":1,"chromaFormat":0,"reflex":true},
 "sessionRequestData":{"clientPlatformName":"Windows","streamerVersion":"14","secureRTSPSupported":true,"sdkVersion":"2.0","metaData":[]},
 "connectionInfo":[{"usage":14,"appLevelProtocol":6,"resourcePath":"rtsps://user:pw@seat.example:48322/nvst?token=secret"},{"usage":16,"ip":"203.0.113.9","port":322},{"usage":17,"ip":"203.0.113.9","port":49017}]}})";
}
int main() {
    // Marker-file targets.
    classic::ProbeTarget t;
    assert(classic::parseTarget("",t)&&t.width==3840&&t.height==2160&&t.fps==120&&t.hdr&&t.tenBit);
    assert(classic::parseTarget("2560x1440@120 sdr\n",t)&&t.width==2560&&t.height==1440&&t.fps==120&&!t.hdr&&t.tenBit);
    assert(classic::parseTarget("1920x1080@60 8bit",t)&&!t.hdr&&!t.tenBit);
    assert(classic::parseTarget(" 3840x2160@60 hdr",t)&&t.hdr&&t.fps==60&&!t.hevcHint);
    assert(classic::parseTarget("3840x2160@120 hdr hevc\n",t)&&t.hdr&&t.hevcHint);
    {
        auto* root=cJSON_Parse(classic::createBody(t,42,"x",false,"d","s").c_str());
        assert(item(item(item(root,"sessionRequestData"),"requestedStreamingFeatures"),"codec")->valueint==2);cJSON_Delete(root);
    }
    assert(classic::parseTarget("3840x2160@120 sdr stream h264 rtcpsctp",t)&&t.stream&&t.h264&&t.rtcpOnSctp&&!t.hdr&&t.tenBit);
    assert(classic::parseTarget("3840x2160@120",t)&&!t.stream&&!t.h264&&!t.rtcpOnSctp);
    for(const char* bad:{"4k","3840x2160","3840x2160@500","100x100@60","3840x2160@120 dolby"})assert(!classic::parseTarget(bad,t));
    assert(!classic::parseTarget(nullptr,t));
    {
        // Production targets follow the stream settings and the engine choice.
        const char* why=nullptr;
        auto sdr=opennow::settingsFor(opennow::StreamProfile::native_4k120);
        assert(sdr.mode==opennow::VideoMode::hevcMain10SdrHardware&&opennow::settingsFor(opennow::StreamProfile::native_4k90).tenBit());
        assert(classic::targetFor(sdr,t,why)&&!why&&t.width==3840&&t.height==2160&&t.fps==120&&t.bitrateKbps==100000&&!t.hdr&&t.tenBit&&!t.h264&&t.stream&&t.play);
        auto p1080=opennow::settingsFor(opennow::StreamProfile::native_1080);
        assert(classic::targetFor(p1080,t,why)&&t.width==1920&&t.height==1080&&t.fps==60&&t.bitrateKbps==75000&&t.h264&&!t.tenBit);
        // The chosen profile reaches the ANNOUNCE (resolution, fps, codec, bit depth, bitrate ceiling).
        for(const auto& [settings,format,depth]:{std::tuple{p1080,0,8u},std::tuple{opennow::StreamSettings{2560,1440,120,25000,opennow::VideoMode::hevcMain10SdrHardware,
                opennow::QualityMode::original,opennow::NetworkPolicy::fixed},1,10u}}) {
            assert(classic::targetFor(settings,t,why));
            classic::media::AnnounceParams params;
            params.width=static_cast<unsigned>(t.width);params.height=static_cast<unsigned>(t.height);params.fps=static_cast<unsigned>(t.fps);
            params.bitrateKbps=static_cast<unsigned>(t.bitrateKbps);params.bitStreamFormat=t.h264?0:1;params.bitDepth=t.h264?8:10;
            const auto announce=classic::media::buildAnnounce(params);
            auto has=[&](const std::string& line){return announce.find(line+"\r\n")!=std::string::npos;};
            assert(params.bitStreamFormat==format&&params.bitDepth==depth);
            assert(has("a=x-nv-video[0].clientViewportWd:"+std::to_string(t.width))&&has("a=x-nv-video[0].clientViewportHt:"+std::to_string(t.height)));
            assert(has("a=x-nv-video[0].maxFPS:"+std::to_string(t.fps))&&has("a=x-nv-vqos[0].bitStreamFormat:"+std::to_string(format)));
            assert(has("a=x-nv-vqos[0].bw.maximumBitrateKbps:"+std::to_string(t.bitrateKbps))&&has("a=x-nv-video[0].initialBitrateKbps:"+std::to_string(t.bitrateKbps)));
            assert(has("a=x-nv-video[0].bitDepth:"+std::to_string(depth)));
        }
        auto hdr=opennow::settingsFor(opennow::StreamProfile::native_hdr120);
        // HDR profiles stay on classic under Auto and Classic, and ask for HDR.
        assert(classic::targetFor(hdr,t,why)&&!why&&t.hdr&&t.tenBit&&!t.h264&&t.play);
        hdr.engine=opennow::StreamEngine::classic;
        assert(classic::targetFor(hdr,t,why)&&t.hdr&&t.tenBit);
        auto soft=opennow::StreamSettings{};
        assert(!classic::targetFor(soft,t,why)&&why);
        sdr.engine=opennow::StreamEngine::webrtc;
        assert(!classic::targetFor(sdr,t,why)&&why);
    }

    // Surround (audio_mode 5.1/7.1 with an output that takes it): channel count and format like the WebRTC request.
    for(unsigned channels:{6u,8u}) {
        classic::ProbeTarget surround;surround.audioChannels=channels;
        auto* root=cJSON_Parse(classic::createBody(surround,42,"x",false,"d","s").c_str());const auto* r=item(root,"sessionRequestData");
        assert(item(r,"requestedAudioFormat")->valueint==(channels==8?3:2));
        const cJSON* entry;bool found=false;
        cJSON_ArrayForEach(entry,item(r,"metaData"))if(!std::strcmp(item(entry,"key")->valuestring,"surroundAudioInfo"))found=std::stoul(item(entry,"value")->valuestring)==channels;
        assert(found);cJSON_Delete(root);
    }
    // Body: upstream native build_create_body, never the browser/WebRTC markers.
    {
        const auto body=classic::createBody(classic::ProbeTarget{},42,"Fixture Game",true,"device-id","sub-session");
        auto* root=cJSON_Parse(body.c_str());assert(root);const auto* r=item(root,"sessionRequestData");
        assert(!std::strcmp(item(r,"streamerVersion")->valuestring,"14"));
        assert(!std::strcmp(item(r,"clientPlatformName")->valuestring,"Windows")&&!std::strcmp(item(r,"sdkVersion")->valuestring,"2.0"));
        assert(!std::strcmp(item(r,"clientIdentification")->valuestring,"GFN-PC")&&!std::strcmp(item(r,"clientVersion")->valuestring,"30.0"));
        assert(cJSON_IsTrue(item(r,"secureRTSPSupported"))&&cJSON_IsTrue(item(r,"useOps"))&&cJSON_IsTrue(item(r,"accountLinked")));
        assert(item(r,"enhancedStreamMode")->valueint==0&&item(r,"remoteControllersBitmap")->valueint==0&&item(r,"requestedAudioFormat")->valueint==0);
        assert(item(r,"sdrHdrMode")->valueint==1&&item(r,"appId")->valueint==42&&cJSON_IsNull(item(r,"transport")));
        const auto* m=cJSON_GetArrayItem(item(r,"clientRequestMonitorSettings"),0);
        assert(item(m,"widthInPixels")->valueint==3840&&item(m,"heightInPixels")->valueint==2160&&item(m,"framesPerSecond")->valueint==120);
        assert(item(m,"sdrHdrMode")->valueint==1&&item(item(m,"displayData"),"desiredContentMaxLuminance")->valueint==1000);
        const auto* f=item(r,"requestedStreamingFeatures");
        assert(cJSON_IsTrue(item(f,"reflex"))&&item(f,"bitDepth")->valueint==1&&item(f,"chromaFormat")->valueint==0);
        // Codec and bitrate are announced at RTSP time, never sent to CloudMatch by the native client.
        assert(!item(f,"codec")&&!item(f,"maxBitrateKbps")&&!item(f,"audioChannelCount"));
        const cJSON* entry;bool sub=false;
        cJSON_ArrayForEach(entry,item(r,"metaData")){assert(std::strcmp(item(entry,"key")->valuestring,"GSStreamerType"));if(!std::strcmp(item(entry,"key")->valuestring,"SubSessionId"))sub=!std::strcmp(item(entry,"value")->valuestring,"sub-session");}
        assert(sub&&cJSON_GetArraySize(item(r,"metaData"))==3);
        cJSON_ArrayForEach(entry,item(r,"metaData"))if(!std::strcmp(item(entry,"key")->valuestring,"surroundAudioInfo"))assert(!std::strcmp(item(entry,"value")->valuestring,"2"));
        cJSON_Delete(root);
        classic::ProbeTarget sdr;assert(classic::parseTarget("1920x1080@60 8bit",sdr));
        root=cJSON_Parse(classic::createBody(sdr,42,"x",false,"d","s").c_str());r=item(root,"sessionRequestData");
        assert(item(r,"sdrHdrMode")->valueint==0&&cJSON_IsNull(item(cJSON_GetArrayItem(item(r,"clientRequestMonitorSettings"),0),"displayData")));
        assert(item(item(r,"requestedStreamingFeatures"),"bitDepth")->valueint==0&&cJSON_IsFalse(item(item(r,"requestedStreamingFeatures"),"reflex")));
        cJSON_Delete(root);
    }

    // Queued, then ready: logs the grant, polls and deletes on the learned control origin.
    {
        Mock m;m.polls={R"({"requestStatus":{"statusCode":1},"session":{"sessionId":"seat-secret-id","status":1,"queuePosition":3}})",readySeat};
        const auto result=classic::run(environment(m),"https://alloc.example/","fr-FR","jwt","device",fixtureGame(),classic::ProbeTarget{});
        assert(result.allocated&&result.ready&&result.released&&!result.conflict);
        assert(result.width==3840&&result.height==2160&&result.fps==120&&!std::strcmp(result.codec,"H265")&&result.bitDepth==10&&result.hdr==1);
        assert(m.calls.front()=="POST https://alloc.example/v2/session?keyboardLayout=fr-FR&languageCode=en_US");
        assert(m.calls.back()=="DELETE https://203.0.113.50/v2/session/seat-secret-id");
        assert(m.pollIndex==2&&m.sleeps==2&&m.trusted.size()==1);
        assert(logged(m,"monitorSettings[0] 3840x2160@120 sdrHdrMode=1")&&logged(m,"codec=H265")&&logged(m,"gpuType=RTX4080"));
        assert(logged(m,"echo clientPlatformName=Windows streamerVersion=14 secureRTSPSupported=1"));
        assert(logged(m,"CLASSIC-PROBE sent sdrHdrMode=1 monitor.sdrHdrMode=1 monitor.displayData=1 bitDepth=1 chromaFormat=0 codec=-1"));
        assert(logged(m,"usage=14 appLevelProtocol=6")&&logged(m,"resourcePath=rtsps://seat.example:48322/nvst")&&logged(m,"usage=16")&&logged(m,"port=322"));
        assert(logged(m,"CLASSIC-PROBE release http=200")&&logged(m,"CLASSIC-PROBE result granted 3840x2160@120"));
        for(const auto& line:m.notes)assert(line.find("seat-secret-id")==std::string::npos&&line.find("secret")==std::string::npos&&line.find("pw@")==std::string::npos);
    }
    // Never ready within the poll budget: the seat is still released.
    {
        Mock m;m.polls={R"({"requestStatus":{"statusCode":1},"session":{"sessionId":"seat-secret-id","status":1}})"};
        const auto result=classic::run(environment(m),"https://alloc.example/","","jwt","device",fixtureGame(),classic::ProbeTarget{});
        assert(result.allocated&&!result.ready&&result.released&&m.pollIndex==5);
        assert(m.calls.front().find("keyboardLayout=en-US_qwerty")!=std::string::npos);
    }
    // Control-origin DELETE fails: retry on the allocation origin.
    {
        Mock m;m.polls={readySeat};m.firstDeleteStatus=503;
        const auto result=classic::run(environment(m),"https://alloc.example/","en-US","jwt","device",fixtureGame(),classic::ProbeTarget{});
        assert(result.released&&m.calls.back()=="DELETE https://alloc.example/v2/session/seat-secret-id");
    }
    // Existing session: report the conflict, never delete anything.
    {
        Mock m;m.created=R"({"requestStatus":{"statusCode":11,"statusDescription":"SESSION_LIMIT_EXCEEDED"},"session":{"sessionId":"other-seat","status":2}})";
        const auto result=classic::run(environment(m),"https://alloc.example/","en-US","jwt","device",fixtureGame(),classic::ProbeTarget{});
        assert(result.conflict&&!result.allocated&&m.calls.size()==1);
    }
    // Refused identity: no session, no DELETE, the reason is logged.
    {
        Mock m;m.created=R"({"requestStatus":{"statusCode":3,"statusDescription":"INVALID_REQUEST","unifiedErrorCode":-1}})";m.createStatus=403;
        const auto result=classic::run(environment(m),"https://alloc.example/","en-US","jwt","device",fixtureGame(),classic::ProbeTarget{});
        assert(!result.allocated&&m.calls.size()==1&&logged(m,"create http=403 statusCode=3 statusDescription=INVALID_REQUEST unifiedErrorCode=-1"));
    }
    std::puts("classic probe: native body, grant logging, seat release, conflicts and refusals passed");
}
