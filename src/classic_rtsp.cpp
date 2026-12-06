// SPDX-License-Identifier: GPL-3.0-or-later
#include "classic_rtsp.hpp"
#include "vendor/cJSON.h"
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
namespace opennow::classic::rtsp {
namespace {
constexpr std::size_t maxResponseBytes=4*1024*1024;
const cJSON* obj(const cJSON* j,const char* k) {return cJSON_GetObjectItemCaseSensitive(j,k);}
int number(const cJSON* j,const char* k) {
    const auto* v=obj(j,k);
    if(cJSON_IsNumber(v))return static_cast<int>(v->valuedouble);
    if(cJSON_IsString(v))return std::atoi(v->valuestring);
    return -1;
}
std::string lower(std::string text) {for(auto& c:text)c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));return text;}
bool plainHost(const std::string& host) {
    if(host.empty()||host.size()>253)return false;
    for(const char c:host)if(!(std::isalnum(static_cast<unsigned char>(c))||c=='.'||c=='-'||c==':'||c=='['||c==']'))return false;
    return true;
}
}
bool endpoint(const cJSON* session,std::string& out) {
    const cJSON* c;
    cJSON_ArrayForEach(c,obj(session,"connectionInfo")) {
        const int usage=number(c,"usage"),protocol=number(c,"appLevelProtocol");
        if(!(usage==16||(usage==14&&(protocol==1||protocol==6))))continue;
        const auto* ip=obj(c,"ip");if(cJSON_IsArray(ip))ip=cJSON_GetArrayItem(ip,0);
        const auto* resource=obj(c,"resourcePath");
        std::string address=cJSON_IsString(ip)&&*ip->valuestring?ip->valuestring:cJSON_IsString(resource)?resource->valuestring:"";
        if(address.rfind("rtsps://",0)==0) {
            std::string rest=address.substr(8);
            const auto end=rest.find_first_of("/?#");if(end!=std::string::npos)rest.resize(end);
            if(rest.find('@')!=std::string::npos||rest.find(':')==std::string::npos||!plainHost(rest))continue;
            out="rtsps://"+rest;return true;
        }
        const int port=number(c,"port");
        if(port<1||port>65535||!plainHost(address)||address.find_first_of("[]")!=std::string::npos)continue;
        out="rtsps://"+(address.find(':')!=std::string::npos?"["+address+"]":address)+":"+std::to_string(port);
        return true;
    }
    return false;
}
bool urls(const std::string& rtsps,std::string& websocket,std::string& target) {
    if(rtsps.rfind("rtsps://",0))return false;
    std::string authority=rtsps.substr(8);
    if(const auto end=authority.find_first_of("/?#");end!=std::string::npos)authority.resize(end);
    if(authority.empty()||authority.find('@')!=std::string::npos||!plainHost(authority))return false;
    std::string host=authority,port;
    if(authority[0]=='[') {
        const auto close=authority.find(']');if(close==std::string::npos||close<2)return false;
        host=authority.substr(0,close+1);
        if(close+1<authority.size()){if(authority[close+1]!=':')return false;port=authority.substr(close+2);}
    } else if(const auto colon=authority.find(':');colon!=std::string::npos) {
        if(authority.find(':',colon+1)!=std::string::npos)return false;
        host=authority.substr(0,colon);port=authority.substr(colon+1);
    }
    if(host.empty())return false;
    int value=322;
    if(!port.empty()){char* end=nullptr;const long parsed=std::strtol(port.c_str(),&end,10);if(!end||*end||parsed<1||parsed>65535)return false;value=static_cast<int>(parsed);}
    websocket="wss://"+host+":"+std::to_string(value)+"/rtsp";
    target="rtsps://"+host+":"+std::to_string(value);
    return true;
}
std::string request(const char* method,const std::string& uri,unsigned cseq,const Headers& headers,const std::string& body) {
    std::string text=std::string(method)+" "+uri+" RTSP/1.0\r\nCSeq: "+std::to_string(cseq)+"\r\nRequest-Id: "+std::to_string(cseq)+"\r\n";
    for(const auto& [name,value]:headers)text+=name+": "+value+"\r\n";
    if(!body.empty())text+="Content-Length: "+std::to_string(body.size())+"\r\n";
    return text+"\r\n"+body;
}
std::string Response::header(const char* name) const {
    const auto wanted=lower(name);
    for(const auto& [key,value]:headers)if(lower(key)==wanted)return value;
    return {};
}
int take(std::string& buffer,Response& out) {
    // Some seats pad WebSocket-carried responses with blank CRLF blocks.
    const auto start=buffer.find_first_not_of("\r\n");
    buffer.erase(0,start==std::string::npos?buffer.size():start);
    auto end=buffer.find("\r\n\r\n");std::size_t separator=4;
    if(const auto lf=buffer.find("\n\n");lf!=std::string::npos&&(end==std::string::npos||lf<end)){end=lf;separator=2;}
    if(end==std::string::npos)return buffer.size()>64*1024?-1:0;
    Response parsed;std::size_t length=0;
    std::size_t line=0;bool first=true;
    while(line<end) {
        auto next=buffer.find('\n',line);if(next==std::string::npos||next>end)next=end;
        std::string text=buffer.substr(line,next-line);if(!text.empty()&&text.back()=='\r')text.pop_back();
        line=next+1;
        if(first) {
            first=false;
            // Upstream take_rtsp_response only needs "<protocol> <code> ...". A line ending in
            // " RTSP/1.0" is a request the server sends us (kept so the caller can skip it).
            const auto space=text.find(' ');if(space==std::string::npos)return -1;
            const auto protocol=lower(text.substr(0,space));
            char* stop=nullptr;const long code=std::strtol(text.c_str()+space+1,&stop,10);
            if(stop&&(*stop==' '||!*stop)&&code>=100&&code<=999&&(protocol.rfind("rtsp/",0)==0||protocol.find('/')!=std::string::npos))parsed.status=static_cast<int>(code);
            else if(text.size()>9&&lower(text.substr(text.size()-9))==" rtsp/1.0"){parsed.request=true;parsed.method=text.substr(0,space);}
            else return -1;
            continue;
        }
        const auto colon=text.find(':');if(colon==std::string::npos)continue;
        std::string name=text.substr(0,colon),value=text.substr(colon+1);
        while(!value.empty()&&(value.front()==' '||value.front()=='\t'))value.erase(0,1);
        while(!value.empty()&&(value.back()==' '||value.back()=='\t'))value.pop_back();
        const auto key=lower(name);
        if(key=="content-length"){char* stop=nullptr;const unsigned long n=std::strtoul(value.c_str(),&stop,10);if(!stop||*stop||n>maxResponseBytes)return -1;length=n;}
        if(key=="cseq"||(key=="request-id"&&!parsed.cseq))parsed.cseq=static_cast<unsigned>(std::strtoul(value.c_str(),nullptr,10));
        parsed.headers.emplace_back(std::move(name),std::move(value));
    }
    if(buffer.size()<end+separator+length)return 0;
    parsed.body=buffer.substr(end+separator,length);
    buffer.erase(0,end+separator+length);
    out=std::move(parsed);return 1;
}
std::string preview(const std::string& raw,std::size_t limit) {
    std::string out;std::size_t at=0;
    while(at<raw.size()&&out.size()<limit) {
        auto end=raw.find('\n',at);if(end==std::string::npos)end=raw.size();else ++end;
        std::string line=raw.substr(at,end-at);at=end;
        std::string eol;
        while(!line.empty()&&(line.back()=='\n'||line.back()=='\r')){eol.insert(eol.begin(),line.back());line.pop_back();}
        // Packed SDP ("a=x:1;;a=y:2", "a=x:1||a=y:2") is checked section by section.
        // "a=x-nv-...Key:value" and "Name: value" sections with credential-like names, and the RTSP
        // Session header, keep only the name.
        // One forward scan for either delimiter; stop once the preview budget is used (each byte
        // prints as at least one character), redacting every section that is shown.
        std::string redacted;const std::size_t budget=limit-out.size();
        for(std::size_t from=0;from<=line.size()&&redacted.size()<budget;) {
            std::size_t cut=from;
            while(cut+1<line.size()&&!((line[cut]==';'&&line[cut+1]==';')||(line[cut]=='|'&&line[cut+1]=='|')))++cut;
            if(cut+1>=line.size())cut=line.size();
            std::string section=line.substr(from,cut-from);
            const std::string name=section.rfind("a=",0)==0?section.substr(2):section;
            if(const auto colon=name.find(':');colon!=std::string::npos&&(sensitive(name.substr(0,colon))||lower(name.substr(0,colon))=="session"))
                section=section.substr(0,section.find(':')+1)+"<redacted>";
            if(section.rfind("a=candidate",0)==0)section="a=candidate:<redacted>";
            redacted+=section;
            if(cut>=line.size())break;
            redacted+=line.substr(cut,2);from=cut+2;
        }
        line=redacted+eol;
        for(const char c:line) {
            if(out.size()>=limit)break;
            const auto u=static_cast<unsigned char>(c);
            if(c=='\r')out+="\\r";else if(c=='\n')out+="\\n";else if(c=='\\')out+="\\\\";
            else if(u<32||u>126){char hex[8];std::snprintf(hex,sizeof(hex),"\\x%02x",u);out+=hex;}
            else out+=c;
        }
    }
    if(at<raw.size()||out.size()>=limit)out+="...";
    return out;
}
bool sensitive(const std::string& name) {
    const auto key=lower(name);
    for(const char* marker:{"iceuser","icepass","icepwd","iceufrag","ice-ufrag","ice-pwd","icecred","fingerprint","key","password","passwd","token","secret","payload","cert","signature","sessionid"})
        if(key.find(marker)!=std::string::npos)return true;
    return false;
}
// Only what SETUP/ANNOUNCE/the video path depend on; the other ~4000 DESCRIBE attributes are counted.
static bool important(const std::string& name) {
    const auto key=lower(name);
    static const char* const exact[]={"general.nativertconbundleport","general.serverbundleport","general.rtcponsctp","general.rtcvideoonnativebundle",
        "general.rtcaudioonnativebundle","general.rtcdatachannelonnativebundle","general.rtcmiconnativebundle","general.enableunifiedsocket",
        "general.disableplay","general.pingversion","general.maxqosmessagessize","general.enablerecoverymode","general.rtspwebsocketperconnection",
        "general.iceusernamefragmentv2","general.iceusernamefragment","general.icepasswordv2","general.iceusernamepwd","general.dtlsfingerprintv2",
        "general.dtlsfingerprint","general.clientsupportsintrarefresh","ri.hiddevicemask","control","rtpmap","fmtp","vqos[0].bitstreamformat",
        "vqos[0].dynamicstreamingmode","vqos[0].drc.enable","vqos[0].dfc.adjustresandfps"};
    for(const char* e:exact)if(key==e)return true;
    for(const char* prefix:{"video[0].","vqos[0].fec.","vqos[0].bllfec.","vqos[0].bw.","packetpacing.","runtime.","nv-video-qos"})
        if(key.rfind(prefix,0)==0)return true;
    return false;
}
void summarize(const std::string& sdp,Note note,void* context,bool detail) {
    if(!note)return;
    std::vector<std::string> lines;
    std::size_t at=0;
    while(at<sdp.size()) {
        auto next=sdp.find_first_of("\r\n",at);if(next==std::string::npos)next=sdp.size();
        // NVIDIA concatenates sections with ";;" and "||" on some seats.
        std::string text=sdp.substr(at,next-at);std::size_t piece=0;
        while(piece<=text.size()) {
            auto split=text.find(";;",piece);const auto bar=text.find("||",piece);
            if(bar!=std::string::npos&&(split==std::string::npos||bar<split))split=bar;
            if(split==std::string::npos)split=text.size();
            if(split>piece)lines.push_back(text.substr(piece,split-piece));
            piece=split+2;
        }
        at=next+1;
    }
    char line[512];unsigned attributes=0;
    for(const auto& l:lines)if(l.rfind("a=",0)==0)++attributes;
    std::snprintf(line,sizeof(line),"CLASSIC-RTSP describe bytes=%zu lines=%zu attributes=%u",sdp.size(),lines.size(),attributes);note(context,line);
    if(!detail)return;
    std::string packed;unsigned emitted=0,omitted=0;
    constexpr unsigned maxLines=48;
    auto flush=[&]{if(!packed.empty()){if(emitted++<maxLines){std::snprintf(line,sizeof(line),"CLASSIC-RTSP sdp%s",packed.c_str());note(context,line);}packed.clear();}};
    for(const auto& l:lines) {
        std::string entry;
        if(l.rfind("a=",0)==0) {
            const auto colon=l.find(':');
            std::string name=l.substr(2,colon==std::string::npos?std::string::npos:colon-2);
            std::string value=colon==std::string::npos?std::string():l.substr(colon+1);
            if(name.rfind("x-nv-",0)==0)name.erase(0,5);
            if(!important(name)){++omitted;continue;}
            if(sensitive(name)||lower(name)=="candidate")value="<"+std::to_string(value.size())+" bytes>";
            if(value.size()>160)value=value.substr(0,160)+"...";
            entry=name+(colon==std::string::npos?"":"="+value);
        } else if(l.rfind("m=",0)==0||l.rfind("c=",0)==0) {
            flush();
            if(emitted++<maxLines){std::snprintf(line,sizeof(line),"CLASSIC-RTSP sdp-line %.400s",l.c_str());note(context,line);}
            continue;
        } else continue;
        if(packed.size()+entry.size()+1>440)flush();
        packed+=" "+entry;
    }
    flush();
    std::snprintf(line,sizeof(line),"CLASSIC-RTSP sdp summary lines=%u (cap %u) omittedAttributes=%u",emitted,maxLines,omitted);note(context,line);
}
}
