// SPDX-License-Identifier: GPL-3.0-or-later
// Ports of upstream OpenNOW f9f59c83 nvst_rtsp.rs (SETUP/ANNOUNCE), nvst_rtsp_negotiation.rs,
// nvst_rtsp_color.rs and nvst.rs (STUN, SRTP-GCM, SRTCP RR, NV packets, frame assembly).
// Line references in docs/CLASSIC_STREAMER.md.
#include "classic_media.hpp"
#include <mbedtls/aes.h>
#include <mbedtls/gcm.h>
#include <mbedtls/md.h>
#include <algorithm>
#include <iterator>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
namespace opennow::classic::media {
namespace {
std::string lower(std::string s) {for(auto& c:s)c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));return s;}
std::string trim(const std::string& s) {
    std::size_t a=0,b=s.size();
    while(a<b&&std::isspace(static_cast<unsigned char>(s[a])))++a;
    while(b>a&&std::isspace(static_cast<unsigned char>(s[b-1])))--b;
    return s.substr(a,b-a);
}
bool iequals(const std::string& a,const std::string& b) {return lower(a)==lower(b);}
std::vector<std::string> split(const std::string& s,const std::string& separator) {
    std::vector<std::string> out;std::size_t at=0;
    for(;;){const auto next=s.find(separator,at);if(next==std::string::npos){out.push_back(s.substr(at));return out;}out.push_back(s.substr(at,next-at));at=next+separator.size();}
}
// str::lines: split on '\n', drop one trailing '\r'.
std::vector<std::string> lines(const std::string& s) {
    std::vector<std::string> out;std::size_t at=0;
    while(at<s.size()){auto next=s.find('\n',at);if(next==std::string::npos)next=s.size();std::string l=s.substr(at,next-at);if(!l.empty()&&l.back()=='\r')l.pop_back();out.push_back(l);at=next+1;}
    return out;
}
std::string firstSection(const std::string& sdp) {const auto bar=sdp.find("||");return bar==std::string::npos?sdp:sdp.substr(0,bar);}
// All lines of the first "||" section, every ";;" part.
std::vector<std::string> sectionLines(const std::string& sdp) {
    std::vector<std::string> out;
    for(const auto& part:split(firstSection(sdp),";;"))for(auto& l:lines(part))out.push_back(trim(l));
    return out;
}
bool parseU32(const std::string& text,std::uint32_t& out) {
    if(text.empty()||text.size()>10)return false;
    for(char c:text)if(c<'0'||c>'9')return false;
    const auto v=std::strtoull(text.c_str(),nullptr,10);if(v>0xffffffffull)return false;out=static_cast<std::uint32_t>(v);return true;
}
bool parseI64(const std::string& text,long long& out) {
    if(text.empty())return false;
    char* end=nullptr;errno=0;const auto v=std::strtoll(text.c_str(),&end,10);
    if(errno||!end||*end)return false;
    out=v;return true;
}
std::optional<std::uint32_t> offeredU32(const std::string& sdp,const std::string& name) {
    const auto v=attribute(sdp,name);std::uint32_t out;if(v&&parseU32(*v,out))return out;return std::nullopt;
}
std::optional<std::uint32_t> offeredIn(const std::string& sdp,const std::string& name,std::uint32_t lo,std::uint32_t hi) {
    const auto v=offeredU32(sdp,name);if(v&&*v>=lo&&*v<=hi)return v;return std::nullopt;
}
void put32(Bytes& b,std::uint32_t v){b.push_back(v>>24);b.push_back(v>>16);b.push_back(v>>8);b.push_back(v);}
void put16(Bytes& b,std::uint16_t v){b.push_back(v>>8);b.push_back(v&0xff);}
std::uint32_t le32(const std::uint8_t* p){return p[0]|p[1]<<8|p[2]<<16|static_cast<std::uint32_t>(p[3])<<24;}
// GCM with the mbedtls context; decrypt-mode GHASH runs over the input, which lets the SRTCP
// path tag a ciphertext whose AAD contains ciphertext bytes (upstream's raw Mjolnir format).
bool gcm(int mode,const std::uint8_t* key,const std::uint8_t (&iv)[12],const std::uint8_t* aad,std::size_t aadSize,
         const std::uint8_t* in,std::size_t size,std::uint8_t* out,std::uint8_t (&tag)[16]) {
    mbedtls_gcm_context ctx;mbedtls_gcm_init(&ctx);
    std::size_t produced=0;bool ok=mbedtls_gcm_setkey(&ctx,MBEDTLS_CIPHER_ID_AES,key,256)==0&&
        mbedtls_gcm_starts(&ctx,mode,iv,12)==0&&mbedtls_gcm_update_ad(&ctx,aad,aadSize)==0&&
        (!size||mbedtls_gcm_update(&ctx,in,size,out,size,&produced)==0);
    std::uint8_t tail[16];std::size_t extra=0;
    ok=ok&&mbedtls_gcm_finish(&ctx,tail,sizeof(tail),&extra,tag,16)==0;
    mbedtls_gcm_free(&ctx);return ok;
}
void gcmIv(const std::array<std::uint8_t,12>& salt,std::uint32_t ssrc,std::uint32_t word,std::uint16_t sequence,bool rtp,std::uint8_t (&iv)[12]) {
    std::memcpy(iv,salt.data(),12);
    for(int i=0;i<4;++i){iv[2+i]^=static_cast<std::uint8_t>(ssrc>>(24-8*i));iv[6+i]^=static_cast<std::uint8_t>(word>>(24-8*i));}
    if(rtp){iv[10]^=sequence>>8;iv[11]^=sequence&0xff;}
}
template<std::size_t N> std::array<std::uint8_t,N> kdf(const std::uint8_t (&master)[32],const std::uint8_t (&salt)[12],std::uint8_t label) {
    std::uint8_t counter[16]{};std::memcpy(counter,salt,12);counter[7]^=label;
    mbedtls_aes_context aes;mbedtls_aes_init(&aes);mbedtls_aes_setkey_enc(&aes,master,256);
    std::array<std::uint8_t,N> out{};
    for(std::size_t at=0;at<N;at+=16) {
        std::uint8_t block[16];mbedtls_aes_crypt_ecb(&aes,MBEDTLS_AES_ENCRYPT,counter,block);
        std::memcpy(out.data()+at,block,std::min<std::size_t>(16,N-at));
        for(int i=15;i>=0&&!++counter[i];--i){}
    }
    mbedtls_aes_free(&aes);return out;
}
bool hmacSha1(const std::string& key,const std::uint8_t* data,std::size_t size,std::uint8_t (&out)[20]) {
    const auto* info=mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
    return info&&mbedtls_md_hmac(info,reinterpret_cast<const unsigned char*>(key.data()),key.size(),data,size,out)==0;
}
void stunAttribute(Bytes& p,std::uint16_t type,const std::uint8_t* value,std::size_t size) {
    put16(p,type);put16(p,static_cast<std::uint16_t>(size));p.insert(p.end(),value,value+size);
    while(p.size()%4)p.push_back(0);
}
Bytes stunPacket(std::uint16_t type,const std::uint8_t (&transaction)[12],const std::string& key,const std::vector<std::pair<std::uint16_t,Bytes>>& attributes) {
    Bytes p;put16(p,type);put16(p,0);put32(p,stunMagic);p.insert(p.end(),transaction,transaction+12);
    for(const auto& [t,v]:attributes)stunAttribute(p,t,v.data(),v.size());
    const auto throughIntegrity=p.size()-20+24;p[2]=throughIntegrity>>8;p[3]=throughIntegrity&0xff;
    std::uint8_t mac[20]{};hmacSha1(key,p.data(),p.size(),mac);stunAttribute(p,0x0008,mac,20);
    const auto final=p.size()-20+8;p[2]=final>>8;p[3]=final&0xff;
    const auto fp=crc32(p.data(),p.size())^0x5354554eu;std::uint8_t f[4]={std::uint8_t(fp>>24),std::uint8_t(fp>>16),std::uint8_t(fp>>8),std::uint8_t(fp)};
    stunAttribute(p,0x8028,f,4);return p;
}
bool findStun(const std::uint8_t* p,std::size_t size,std::uint16_t wanted,std::size_t& offset,const std::uint8_t*& value,std::size_t& length) {
    std::size_t at=20;
    while(at+4<=size) {
        const std::uint16_t type=p[at]<<8|p[at+1];const std::size_t len=p[at+2]<<8|p[at+3];
        if(at+4+len>size)return false;
        if(type==wanted){offset=at;value=p+at+4;length=len;return true;}
        at=(at+4+len+3)&~std::size_t(3);
    }
    return false;
}
bool stunIntegrity(const std::uint8_t* p,std::size_t size,const std::string& key) {
    std::size_t offset,len,fo,fl;const std::uint8_t *value,*fv;
    if(!findStun(p,size,0x0008,offset,value,len)||len!=20)return false;
    const std::size_t fingerprint=findStun(p,size,0x8028,fo,fv,fl)?8:0;
    if(size<20+fingerprint)return false;
    Bytes authenticated(p,p+offset);const auto adjusted=size-20-fingerprint;authenticated[2]=adjusted>>8;authenticated[3]=adjusted&0xff;
    std::uint8_t mac[20];if(!hmacSha1(key,authenticated.data(),authenticated.size(),mac))return false;
    unsigned diff=0;for(int i=0;i<20;++i)diff|=mac[i]^value[i];return !diff;
}
std::optional<std::pair<std::size_t,std::size_t>> annexB(const Bytes& b,std::size_t from,std::size_t limit) {
    // find_annex_b_start_code over b[from..limit).
    const auto end=std::min(limit,b.size());
    for(std::size_t i=from;i+3<=end;++i){
        if(b[i]==0&&b[i+1]==0&&b[i+2]==1)return std::make_pair(i,std::size_t(3));
        if(b[i]==0&&b[i+1]==0&&b[i+2]==0&&i+3<end&&b[i+3]==1)return std::make_pair(i,std::size_t(4));
    }
    return std::nullopt;
}
}

// ---- SDP ----
std::optional<std::string> attribute(const std::string& sdp,const std::string& name) {
    const std::string a=lower("a=x-nv-"+name+":"),b=lower("a="+name+":");
    std::optional<std::string> found;
    for(const auto& line:sectionLines(sdp)) {
        const auto l=lower(line);
        for(const auto* prefix:{&a,&b})if(l.rfind(*prefix,0)==0){auto v=trim(line.substr(prefix->size()));if(!v.empty())found=v;break;}
    }
    return found;
}
std::string mediaControl(const std::string& sdp,const char* kind) {
    std::string current;
    for(auto& raw:lines(split(firstSection(sdp),";;")[0])) {
        const auto l=trim(raw);
        if(l.rfind("m=",0)==0){const auto rest=l.substr(2);current=rest.substr(0,rest.find(' '));}
        else if(iequals(current,kind)&&l.rfind("a=control:",0)==0){const auto v=l.substr(10);if(v!="*"&&!v.empty())return v;}
    }
    return {};
}
std::vector<std::string> setupCandidates(const std::string& control,const std::string& target) {
    std::vector<std::string> out;
    const auto lc=lower(control);
    std::size_t slashes=0;for(char c:control)slashes+=c=='/';
    out.push_back(lc.rfind("streamid=video/",0)==0&&slashes==1?control+"/0":control);
    if(out[0]!=control)out.push_back(control);
    for(std::size_t i=0,n=out.size();i<n;++i) {
        const auto l=lower(out[i]);
        if(l.rfind("rtsps://",0)==0||l.rfind("rtsp://",0)==0)continue;
        auto t=target;while(!t.empty()&&t.back()=='/')t.pop_back();
        auto c=out[i];while(!c.empty()&&c.front()=='/')c.erase(0,1);
        const auto absolute=t+"/"+c;
        if(std::find(out.begin(),out.end(),absolute)==out.end())out.push_back(absolute);
    }
    return out;
}
bool parseVideoPeer(const std::string& transport,std::string& ip,std::uint16_t& port,std::uint16_t& end) {
    std::optional<std::string> source;std::optional<std::uint16_t> first,last;
    std::string part;
    auto take=[&](const std::string& raw)->bool {
        const auto p=trim(raw);const auto eq=p.find('=');if(eq==std::string::npos)return true;
        const auto name=p.substr(0,eq),value=trim(p.substr(eq+1));
        if(iequals(name,"source"))source=value;
        else if(iequals(name,"X-GS-ServerPort")) {
            const auto dash=value.find('-');const auto a=dash==std::string::npos?value:value.substr(0,dash),b=dash==std::string::npos?value:value.substr(dash+1);
            std::uint32_t f,l;if(!parseU32(a,f)||!f||f>65535)return false;
            first=static_cast<std::uint16_t>(f);
            last=parseU32(b,l)&&l>=f&&l<=65535&&l-f<16?static_cast<std::uint16_t>(l):static_cast<std::uint16_t>(f);
        }
        return true;
    };
    for(char c:transport){if(c==';'||c==','){if(!take(part))return false;part.clear();}else part+=c;}
    if(!take(part)||!source||!first)return false;
    ip=*source;port=*first;end=*last;return true;
}
std::string incrementHex(const std::string& value) {
    if(value.empty())return {};
    for(char c:value)if(!std::isxdigit(static_cast<unsigned char>(c)))return {};
    std::string out=value;bool carry=true;
    for(auto it=out.rbegin();it!=out.rend()&&carry;++it) {
        const int digit=std::isdigit(static_cast<unsigned char>(*it))?*it-'0':std::tolower(static_cast<unsigned char>(*it))-'a'+10;
        if(digit==15)*it='0';else{*it="0123456789abcdef"[digit+1];carry=false;}
    }
    if(carry)out.insert(out.begin(),'1');
    return out;
}
std::string bundleNattUsername(const std::string& sdp) {
    auto ufrag=attribute(sdp,"general.iceUsernameFragment");if(!ufrag)ufrag=attribute(sdp,"general.iceUserNameFragmentV2");
    const auto portText=attribute(sdp,"general.serverBundlePort");std::uint32_t port;
    if(!ufrag||!portText||!parseU32(*portText,port)||!port||port>65535)return {};
    const auto text=std::to_string(port);
    if(ufrag->empty()||ufrag->size()+text.size()>256)return {};
    for(unsigned char c:*ufrag)if(c<0x21||c>0x7e||c==':')return {};
    return *ufrag+text;
}
std::string resolveRemoteUfrag(const std::optional<std::string>& pingPayload,const std::string& described,const std::string& bundleUsername,int pingVersion) {
    if(pingVersion==6&&!bundleUsername.empty())return bundleUsername;
    if(pingPayload) {
        if(auto incremented=incrementHex(*pingPayload);!incremented.empty())return incremented;
        if(iequals(*pingPayload,"PING")||pingVersion==6)return *pingPayload;
    }
    return described;
}
bool runtimeKey(const std::string& sdp,std::string& keyHex,std::uint32_t& keyId) {
    const auto key=attribute(sdp,"runtime.encryptionKey");const auto id=attribute(sdp,"runtime.encryptionKeyId");
    if(!key||key->size()!=64)return false;
    for(char c:*key)if(!std::isxdigit(static_cast<unsigned char>(c)))return false;
    long long raw;if(!id||!parseI64(*id,raw))return false;
    keyHex=*key;for(auto& c:keyHex)c=static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    keyId=static_cast<std::uint32_t>(raw);return true;
}
QosOffers qosOffers(const std::string& sdp) {
    QosOffers offers;
    auto record=[&](std::string parameter) {
        parameter=trim(parameter);if(parameter.rfind("a=",0)==0)parameter.erase(0,2);
        const auto cut=parameter.find_first_of("=:");
        const auto name=trim(parameter.substr(0,cut)),version=cut==std::string::npos?std::string():trim(parameter.substr(cut+1));
        int* offer=iequals(name,"nv-video-qos-feedback-version")?&offers.feedback:iequals(name,"nv-video-qos-timings-version")?&offers.timings:
                   iequals(name,"nv-video-qos-blob-stats-version")?&offers.blobStats:nullptr;
        if(!offer)return;
        std::uint32_t v;
        *offer=*offer==-1&&!version.empty()&&parseU32(version,v)&&v<=255?static_cast<int>(v):-2;
    };
    bool video=false;std::vector<std::string> formats;
    for(auto& raw:lines(split(firstSection(sdp),";;")[0])) {
        const auto l=trim(raw);
        if(l.rfind("m=",0)==0) {
            if(video)break;
            std::vector<std::string> parts;std::string word;
            for(char c:l.substr(2)+" "){if(c==' '){if(!word.empty())parts.push_back(word);word.clear();}else word+=c;}
            video=!parts.empty()&&iequals(parts[0],"video");
            if(video&&parts.size()>3)formats.assign(parts.begin()+3,parts.end());
        } else if(video) {
            if(l.rfind("a=fmtp:",0)==0) {
                const auto rest=l.substr(7);const auto space=rest.find_first_of(" \t");
                if(std::find(formats.begin(),formats.end(),rest.substr(0,space))!=formats.end()&&space!=std::string::npos)
                    for(const auto& p:split(rest.substr(space+1),";"))record(p);
            } else if(l.rfind("a=",0)==0)record(l);
        }
    }
    return offers;
}
bool ipv4Literal(const std::string& host,std::string& ip) {
    auto valid=[](const std::string& text,char separator)->bool {
        int parts=0;std::string part;
        for(char c:text+separator) {
            if(c==separator){if(part.empty()||part.size()>3||std::atoi(part.c_str())>255)return false;++parts;part.clear();}
            else if(c<'0'||c>'9')return false;else part+=c;
        }
        return parts==4;
    };
    if(valid(host,'.')){ip=host;return true;}
    const auto dot=host.find('.');
    if(dot!=std::string::npos&&valid(host.substr(0,dot),'-')){ip=host.substr(0,dot);std::replace(ip.begin(),ip.end(),'-','.');return true;}
    return false;
}
HdrSei hdrSei(const std::uint8_t* data,std::size_t size) noexcept {
    HdrSei out;
    for(std::size_t i=0;i+3<size;++i) {
        if(data[i]||data[i+1]||data[i+2]!=1)continue;
        std::size_t at=i+3;if(at+2>size||((data[at]>>1)&0x3f)!=39){i+=2;continue;}
        at+=2;
        // sei_message(): type and size as runs of 0xFF plus a final byte; payload bytes skipped.
        while(at<size&&data[at]!=0x80) {
            unsigned type=0,length=0;
            while(at<size&&data[at]==0xff){type+=255;++at;}
            if(at>=size)break;
            type+=data[at++];
            while(at<size&&data[at]==0xff){length+=255;++at;}
            if(at>=size)break;
            length+=data[at++];
            if(type==137)out.mastering=true;else if(type==144)out.contentLight=true;
            if(at+length>size)break;
            at+=length;
            if(at+2<size&&!data[at]&&!data[at+1])break; // next start code
        }
        i=at>i?at-1:i;
    }
    return out;
}
std::string buildAnnounce(const AnnounceParams& p) {
    // The official client clamps vqos[0].bw.maximumBitrateKbps (and so the initial rates) to 100 Mb/s.
    const unsigned bitrate=std::min(p.bitrateKbps,maxAnnounceBitrateKbps),minimum=std::min(bitrate,1000u);
    std::vector<std::string> l={
        "v=0","o=unknown 0 14 IN IPv4 127.0.0.1","s=NVIDIA Streaming Client",
        "a=x-nv-video[0].clientViewportWd:"+std::to_string(p.width),"a=x-nv-video[0].clientViewportHt:"+std::to_string(p.height),
        "a=x-nv-video[0].maxCodecProfile:3","a=x-nv-video[0].maxCodecLevel:51","a=x-nv-video[0].maxH264Profile:3","a=x-nv-video[0].maxH264Level:51",
        "a=x-nv-video[0].updateSplitEncodeStateDynamically:1","a=x-nv-video[0].packetSize:"+std::to_string(p.packetSize),
        "a=x-nv-video[0].enableRtpNack:1","a=x-nv-video[0].rtpNackQueueLength:2048","a=x-nv-video[0].rtpNackQueueMaxPackets:1024",
        "a=x-nv-video[0].rtpNackMaxPacketCount:64",std::string("a=x-nv-video[0].framePacing.mode:")+(p.qosTimingsV5?"2":"1"),
        std::string("a=x-nv-video[0].framePacing.feedbackMode:")+(p.qosTimingsV5?"0":"1"),
        std::string("a=x-nv-video[0].maxNumReferenceFrames:")+(p.bitStreamFormat==0?"4":"0"),"a=x-nv-video[0].refPicInvalidation:1","a=x-nv-general.clientSupportsIntraRefresh:1",
        "a=x-nv-video[0].prefilterParams.prefilterMode:0","a=x-nv-video[0].prefilterParams.prefilterModel:4",
        "a=x-nv-video[0].prefilterParams.denoiseLevel:0","a=x-nv-video[0].prefilterParams.sharpnessLevel:0",
        "a=x-nv-video[0].encoderCscMode:2","a=x-nv-video[0].encoderHdrCscMode:4","a=x-nv-video[0].mapRtpTimestampsToFrames:0",
        "a=x-nv-video[0].maxFPS:"+std::to_string(p.fps),"a=x-nv-video[0].initialBitrateKbps:"+std::to_string(bitrate),
        "a=x-nv-video[0].initialPeakBitrateKbps:"+std::to_string(bitrate),"a=x-nv-vqos[0].bitStreamFormat:"+std::to_string(p.bitStreamFormat),
        "a=x-nv-vqos[0].fec.enable:1","a=x-nv-vqos[0].fec.rateDropWindow:10","a=x-nv-vqos[0].fec.minRequiredFecPackets:2",
        "a=x-nv-vqos[0].fec.repairPercent:20","a=x-nv-vqos[0].fec.repairMinPercent:20","a=x-nv-vqos[0].fec.repairMaxPercent:35",
        "a=x-nv-vqos[0].bllFec.enable:0","a=x-nv-vqos[0].drc.enable:0","a=x-nv-vqos[0].dfc.adjustResAndFps:0",
        "a=x-nv-vqos[0].calculateAvgVideoStreamingBitrate:1","a=x-nv-vqos[0].bw.maximumBitrateKbps:"+std::to_string(bitrate),
        "a=x-nv-vqos[0].bw.minimumBitrateKbps:"+std::to_string(minimum),"a=x-nv-vqos[0].drc.bitrateIirFilterFactor:128",
        "a=x-nv-vqos[0].resControl.bitrateIirFilterFactor:128","a=x-nv-vqos[0].dynamicStreamingMode:0",
        "a=x-nv-packetPacing.version:3","a=x-nv-packetPacing.mode:1","a=x-nv-packetPacing.numGroups:5",
        std::string("a=x-nv-packetPacing.maxDelayUs:")+(p.fps>=100?"4000":"2000"),"a=x-nv-packetPacing.minNumPacketsFrame:10",
        "a=x-nv-packetPacing.minNumPacketsPerGroup:15","a=x-nv-packetPacing.enableAccurateSleep:1","a=x-nv-packetPacing.enableSmoothTransition:1",
        "a=x-nv-packetPacing.allowFpsBasedToggle:1","a=x-nv-ri.partialReliableThresholdMs:300","a=x-nv-ri.timestampsEnabled:1",
        "a=x-nv-ri.useMultipleGamepads:1","a=x-nv-ri.usePartiallyReliableUdpChannel:0","a=x-nv-ri.enablePartiallyReliableTransferGamepad:255",
        "a=x-nv-ri.enablePartiallyReliableTransferHid:-1","a=x-nv-bwe.useOwdCongestionControl:1","a=x-nv-general.rtspWebSocketPerConnection:1",
        "a=x-nv-general.pingIntervalBeforeConnectionMs:20","a=x-nv-general.pingIntervalAfterConnectionMs:100","a=x-nv-runtime.audioSrtp:0",
        "a=x-nv-runtime.micSrtp:0","a=x-nv-runtime.mouseCursorCapture:3","a=x-nv-runtime.mimicRemoteCursor:0","a=x-nv-runtime.videoSrtp:1",
        "a=x-nv-runtime.encryptionKey:"+p.keyHex,"a=x-nv-runtime.encryptionKeyId:"+std::to_string(p.keyId),
        "a=x-nv-general.clientPorts.video:0","a=x-nv-general.clientPorts.audio:0","a=x-nv-general.clientPorts.mic:0",
        "a=x-nv-general.clientPorts.control:0","a=x-nv-general.clientPorts.bundle:0","a=x-nv-general.clientPorts.session:0",
        "a=x-nv-general.clientPorts.localAddress:"+p.localAddress,"a=x-nv-general.clientPorts.useReserved:1","a=x-nv-general.clientPorts.fallbackDynamic:1",
        "a=x-nv-general.clientBundlePort:"+std::to_string(p.bundlePort),"a=x-nv-general.nativeRtcOnBundlePort:1","a=x-nv-general.rtcVideoOnNativeBundle:0",
        "a=x-nv-general.rtcAudioOnNativeBundle:1","a=x-nv-general.rtcDataChannelOnNativeBundle:1",
        std::string("a=x-nv-general.enableUnifiedSocket:")+(p.unifiedSocket?"1":"0"),std::string("a=x-nv-general.rtcpOnSctp:")+(p.rtcpOnSctp?"1":"0"),
        "a=x-nv-general.iceUserNameFragmentV2:"+p.ufrag,"a=x-nv-general.icePasswordV2:"+p.password,"a=x-nv-general.dtlsFingerprintV2:"+p.fingerprint,
        "a=ice-options:trickle","a=ice-ufrag:"+p.ufrag,"a=ice-pwd:"+p.password,"a=fingerprint:sha-256 "+p.fingerprint,"a=setup:actpass",
        "a=candidate:1 1 udp 2122260223 "+p.localAddress+" "+std::to_string(p.bundlePort)+" typ host",
    };
    if(p.microphone){l.push_back("a=x-nv-general.rtcMicOnNativeBundle:1");l.push_back("a=x-nv-mic.micSsrcConfig.senderSsrc:1");}
    // nvst_rtsp_color.rs: literal depth, 4:4:4 flag, dynamicRangeMode only for HDR.
    l.push_back("a=x-nv-video[0].bitDepth:"+std::to_string(p.bitDepth));
    l.push_back(std::string("a=x-nv-video[0].chromaFormat:")+(p.chroma444?"1":"0"));
    if(p.hdr)l.push_back("a=x-nv-video[0].dynamicRangeMode:1");
    for(const char* tail:{"t=0 0"})l.push_back(tail);
    l.push_back("m=video "+std::to_string(p.videoPort));l.push_back("c=IN IP4 0.0.0.0");l.push_back("i=DeviceString, DeviceName");l.push_back("");
    std::string out;for(std::size_t i=0;i<l.size();++i){if(i)out+="\r\n";out+=l[i];}
    return out;
}
namespace {
std::vector<std::string> crlfLines(const std::string& text) { // split_inclusive("\r\n")
    std::vector<std::string> out;std::size_t at=0;
    while(at<text.size()){auto next=text.find("\r\n",at);next=next==std::string::npos?text.size():next+2;out.push_back(text.substr(at,next-at));at=next;}
    return out;
}
bool announceName(const std::string& line,std::string& name,std::string& value) {
    if(line.rfind("a=x-nv-",0)!=0)return false;
    const auto colon=line.find(':',7);
    if(colon==std::string::npos)return false;
    name=line.substr(7,colon-7);value=line.substr(colon+1);return true;
}
}
std::string negotiatedAnnounce(const std::string& announce,const std::string& describe) {
    std::map<std::string,std::uint64_t> values;
    const struct {const char* name;std::uint32_t lo,hi;} ranges[]={
        {"vqos[0].fec.enable",0,1},{"vqos[0].fec.rateDropWindow",0,0xffffffffu},{"vqos[0].fec.minRequiredFecPackets",0,0xffffffffu},
        {"vqos[0].fec.repairPercent",0,100},{"vqos[0].fec.repairMinPercent",0,100},{"vqos[0].fec.repairMaxPercent",0,100},
        {"vqos[0].bllFec.enable",0,1},{"packetPacing.version",3,3},{"packetPacing.mode",1,1},{"packetPacing.numGroups",1,0xffffffffu},
        {"packetPacing.maxDelayUs",0,0xffffffffu},{"packetPacing.minNumPacketsFrame",0,0xffffffffu},{"packetPacing.minNumPacketsPerGroup",0,0xffffffffu},
        {"packetPacing.enableAccurateSleep",0,1},{"packetPacing.enableSmoothTransition",0,1},{"packetPacing.allowFpsBasedToggle",0,1}};
    for(const auto& r:ranges) {
        auto v=offeredIn(describe,r.name,r.lo,r.hi);if(!v)v=offeredU32(announce,r.name);
        values[r.name]=v?*v:0;
    }
    auto mn=values["vqos[0].fec.repairMinPercent"],mx=values["vqos[0].fec.repairMaxPercent"];
    if(mn>mx){mn=offeredU32(announce,"vqos[0].fec.repairMinPercent").value_or(20);mx=offeredU32(announce,"vqos[0].fec.repairMaxPercent").value_or(35);
        values["vqos[0].fec.repairMinPercent"]=mn;values["vqos[0].fec.repairMaxPercent"]=mx;}
    values["vqos[0].fec.repairPercent"]=std::clamp(values["vqos[0].fec.repairPercent"],mn,mx);
    const std::uint64_t ceiling=offeredU32(announce,"vqos[0].bw.maximumBitrateKbps").value_or(0);
    const std::uint64_t initial=std::min<std::uint64_t>(offeredIn(describe,"video[0].initialBitrateKbps",1,0xffffffffu).value_or(ceiling),ceiling);
    const std::uint64_t peak=std::clamp<std::uint64_t>(offeredU32(describe,"video[0].initialPeakBitrateKbps").value_or(ceiling),initial,ceiling);
    values["video[0].initialBitrateKbps"]=initial;values["video[0].initialPeakBitrateKbps"]=peak;values["vqos[0].bw.maximumBitrateKbps"]=ceiling;
    std::string result;
    for(const auto& line:crlfLines(announce)) {
        std::string name,value;
        if(announceName(line,name,value)&&values.count(name))result+="a=x-nv-"+name+":"+std::to_string(values[name])+"\r\n";
        else result+=line;
    }
    // forward_server_features: the ";;" feature parts may carry videoSplitEncodeStripsPerFrame.
    std::vector<std::pair<std::string,std::string>> pending;
    const auto parts=split(firstSection(describe),";;");
    for(std::size_t i=1;i<parts.size();++i)for(auto& raw:lines(parts[i])) {
        const auto l=trim(raw);if(l.rfind("a=x-nv-",0)!=0)continue;
        const auto colon=l.find(':');if(colon==std::string::npos)continue;
        const auto name=trim(l.substr(7,colon-7)),value=trim(l.substr(colon+1));
        if(name.empty()||value.empty()||!iequals(name,"video[0].videoSplitEncodeStripsPerFrame"))continue;
        pending.erase(std::remove_if(pending.begin(),pending.end(),[&](const auto& e){return iequals(e.first,name);}),pending.end());
        std::uint32_t v;if(parseU32(value,v))pending.emplace_back(name,std::to_string(v));
    }
    if(pending.empty())return result;
    std::string out;
    for(const auto& line:crlfLines(result)) {
        std::string name,value;
        if(announceName(line,name,value)) {
            const auto it=std::find_if(pending.begin(),pending.end(),[&](const auto& e){return iequals(e.first,name);});
            if(it!=pending.end()){out+="a=x-nv-"+it->first+":"+it->second+"\r\n";pending.erase(it);continue;}
        }
        if(line.rfind("t=",0)==0){for(const auto& [n,v]:pending)out+="a=x-nv-"+n+":"+v+"\r\n";pending.clear();}
        out+=line;
    }
    for(const auto& [n,v]:pending)out+="a=x-nv-"+n+":"+v+"\r\n";
    return out;
}
std::string omitServerAnnounce(const std::string& announce,const std::string& describe) {
    static const char* const negotiated[]={"video[0].updateSplitEncodeStateDynamically","video[0].enableRtpNack","video[0].rtpNackQueueLength",
        "video[0].rtpNackQueueMaxPackets","video[0].rtpNackMaxPacketCount","video[0].framePacing.mode","video[0].framePacing.feedbackMode",
        "video[0].initialBitrateKbps","video[0].initialPeakBitrateKbps","video[0].mapRtpTimestampsToFrames","vqos[0].fec.enable",
        "vqos[0].fec.rateDropWindow","vqos[0].fec.minRequiredFecPackets","vqos[0].fec.repairPercent","vqos[0].fec.repairMinPercent",
        "vqos[0].fec.repairMaxPercent","vqos[0].bllFec.enable","vqos[0].drc.enable","vqos[0].dfc.adjustResAndFps",
        "vqos[0].calculateAvgVideoStreamingBitrate","vqos[0].bw.minimumBitrateKbps","vqos[0].drc.bitrateIirFilterFactor",
        "vqos[0].resControl.bitrateIirFilterFactor","packetPacing.version","packetPacing.mode","packetPacing.numGroups","packetPacing.maxDelayUs",
        "packetPacing.minNumPacketsFrame","packetPacing.minNumPacketsPerGroup","packetPacing.enableAccurateSleep","packetPacing.enableSmoothTransition",
        "packetPacing.allowFpsBasedToggle","ri.partialReliableThresholdMs","ri.timestampsEnabled","ri.useMultipleGamepads",
        "ri.usePartiallyReliableUdpChannel","ri.enablePartiallyReliableTransferGamepad","ri.enablePartiallyReliableTransferHid",
        "bwe.useOwdCongestionControl","general.rtspWebSocketPerConnection","general.pingIntervalBeforeConnectionMs",
        "general.pingIntervalAfterConnectionMs","runtime.audioSrtp","runtime.micSrtp","runtime.videoSrtp","general.nativeRtcOnBundlePort",
        "general.rtcVideoOnNativeBundle","general.rtcAudioOnNativeBundle","general.rtcDataChannelOnNativeBundle","general.enableUnifiedSocket",
        "general.rtcpOnSctp","video[0].refPicInvalidation","general.clientSupportsIntraRefresh"};
    std::map<std::string,std::string> server;
    for(const auto& l:sectionLines(describe)) {
        if(l.rfind("a=",0)!=0)continue;
        const auto colon=l.find(':');
        if(colon==std::string::npos)continue;
        auto name=l.substr(2,colon-2);if(name.rfind("x-nv-",0)==0)name.erase(0,5);
        const auto value=trim(l.substr(colon+1));if(!value.empty())server[lower(name)]=value;
    }
    std::string out;
    for(const auto& line:crlfLines(announce)) {
        std::string name,value;
        if(announceName(line,name,value)&&std::any_of(std::begin(negotiated),std::end(negotiated),[&](const char* n){return name==n;})) {
            const auto it=server.find(lower(name));
            const auto mine=trim(value);long long a,b;
            if(it!=server.end()&&(it->second==mine||(parseI64(it->second,a)&&parseI64(mine,b)&&a==b)))continue;
        }
        out+=line;
    }
    return out;
}
std::string srtpProfile(const std::vector<std::pair<std::string,std::string>>& setupHeaders,const std::string& describe) {
    static const char* const profiles[]={"AEAD_AES_128_GCM_8","AEAD_AES_256_GCM_8","AEAD_AES_128_GCM","AEAD_AES_256_GCM",
        "AES_CM_128_HMAC_SHA1_32","AES_CM_128_HMAC_SHA1_80","AES_CM_256_HMAC_SHA1_32","AES_CM_256_HMAC_SHA1_80"};
    std::vector<std::string> values;
    for(const auto& [name,value]:setupHeaders){const auto n=lower(name);if(n=="transport"||n.find("srtp")!=std::string::npos||n.find("crypto")!=std::string::npos)values.push_back(value);}
    for(auto& l:lines(describe))values.push_back(l);
    for(const auto& value:values) {
        std::vector<std::string> tokens;std::string token;
        for(char c:value+" "){const char u=static_cast<char>(std::toupper(static_cast<unsigned char>(c)));if(std::isalnum(static_cast<unsigned char>(u))||u=='_')token+=u;else{if(!token.empty())tokens.push_back(token);token.clear();}}
        for(const char* p:profiles)if(std::find(tokens.begin(),tokens.end(),p)!=tokens.end())return p;
    }
    return "AEAD_AES_256_GCM_8";
}

// ---- SRTP ----
bool hexBytes(const std::string& hex,std::uint8_t* out,std::size_t size) {
    if(hex.size()!=size*2)return false;
    for(std::size_t i=0;i<size;++i){unsigned v;if(std::sscanf(hex.c_str()+2*i,"%2x",&v)!=1||!std::isxdigit(static_cast<unsigned char>(hex[2*i]))||!std::isxdigit(static_cast<unsigned char>(hex[2*i+1])))return false;out[i]=static_cast<std::uint8_t>(v);}
    return true;
}
bool deriveKeys(const std::uint8_t (&master)[32],std::uint32_t keyId,unsigned tagLength,SrtpKeys& out) {
    if(tagLength!=8&&tagLength!=16)return false;
    char text[25];std::snprintf(text,sizeof(text),"%024X",keyId);
    std::uint8_t salt[12];if(!hexBytes(text,salt,12))return false;
    out.rtpKey=kdf<32>(master,salt,0x00);out.rtpSalt=kdf<12>(master,salt,0x02);
    out.rtcpKey=kdf<32>(master,salt,0x03);out.rtcpSalt=kdf<12>(master,salt,0x05);
    out.tagLength=tagLength;return true;
}
bool parseRtp(const std::uint8_t* d,std::size_t size,Rtp& out) {
    if(size<12||d[0]>>6!=2)return false;
    std::size_t offset=12+4*(d[0]&0x0f);if(size<offset)return false;
    out=Rtp{};
    if(d[0]&0x10) {
        if(size<offset+4)return false;
        const std::uint16_t profile=d[offset]<<8|d[offset+1];const std::size_t words=d[offset+2]<<8|d[offset+3];
        const std::size_t end=offset+4+words*4;if(size<end)return false;
        if(profile==0x4753){if(words*4!=16)return false;out.hasNv=true;std::memcpy(out.nv.data(),d+offset+4,16);}
        offset=end;
    }
    out.payloadType=d[1]&0x7f;out.marker=(d[1]&0x80)!=0;out.padding=(d[0]&0x20)!=0;
    out.sequence=static_cast<std::uint16_t>(d[2]<<8|d[3]);
    out.timestamp=static_cast<std::uint32_t>(d[4])<<24|d[5]<<16|d[6]<<8|d[7];
    out.ssrc=static_cast<std::uint32_t>(d[8])<<24|d[9]<<16|d[10]<<8|d[11];
    out.payloadOffset=offset;return true;
}
bool SrtpReceiver::unprotect(const std::uint8_t* data,std::size_t size,Rtp& header,Bytes& payload,std::uint64_t& index) {
    if(!parseRtp(data,size,header))return false;
    index=header.sequence;
    if(highest_) {
        const std::uint64_t roc=*highest_>>16;const int delta=int(header.sequence)-int(*highest_&0xffff);
        std::uint64_t guessed=roc;
        if(delta<-32768)guessed=roc+1;else if(delta>32768){if(!roc)return false;guessed=roc-1;}
        index=guessed<<16|header.sequence;
    }
    const auto tag=keys_.tagLength;
    if(size<tag||size-tag<header.payloadOffset)return false;
    const std::size_t cipherSize=size-tag-header.payloadOffset;
    std::uint8_t iv[12];gcmIv(keys_.rtpSalt,header.ssrc,static_cast<std::uint32_t>(index>>16),header.sequence,true,iv);
    payload.resize(cipherSize);std::uint8_t computed[16];
    if(!gcm(MBEDTLS_GCM_DECRYPT,keys_.rtpKey.data(),iv,data,header.payloadOffset,data+header.payloadOffset,cipherSize,payload.data(),computed))return false;
    unsigned diff=0;for(unsigned i=0;i<tag;++i)diff|=computed[i]^data[size-tag+i];
    if(diff)return false;
    if(header.padding) {
        if(payload.empty())return false;
        const std::size_t pad=payload.back();
        if(!pad||pad>payload.size())return false;
        payload.resize(payload.size()-pad);
    }
    if(!highest_||index>*highest_)highest_=index;
    return true;
}
Bytes srtpProtect(const SrtpKeys& keys,const Bytes& rtpHeader,const Bytes& payload,std::uint32_t roc) {
    Rtp header;Bytes packet=rtpHeader;packet.insert(packet.end(),payload.begin(),payload.end());packet.resize(packet.size()+keys.tagLength);
    if(!parseRtp(packet.data(),packet.size(),header))return {};
    std::uint8_t iv[12];gcmIv(keys.rtpSalt,header.ssrc,roc,header.sequence,true,iv);
    std::uint8_t tag[16];gcm(MBEDTLS_GCM_ENCRYPT,keys.rtpKey.data(),iv,rtpHeader.data(),rtpHeader.size(),payload.data(),payload.size(),packet.data()+rtpHeader.size(),tag);
    std::memcpy(packet.data()+rtpHeader.size()+payload.size(),tag,keys.tagLength);
    return packet;
}
Bytes srtcpReceiverReport(const SrtpKeys& keys,std::uint32_t index,std::uint32_t mediaSsrc,std::uint8_t fractionLost,std::int32_t cumulativeLost,
                          std::uint32_t highestSequence,std::uint32_t jitter) {
    constexpr std::uint32_t sender=0x4f4e4f57; // "ONOW"
    Bytes p{0x81,201,0,7};put32(p,sender);put32(p,mediaSsrc);p.push_back(fractionLost);
    const auto lost=static_cast<std::uint32_t>(cumulativeLost);p.push_back(lost>>16);p.push_back(lost>>8);p.push_back(lost);
    put32(p,highestSequence);put32(p,jitter);put32(p,0);put32(p,0);
    std::uint8_t iv[12];gcmIv(keys.rtcpSalt,sender,index,0,false,iv);
    p[8]|=0x80;
    std::uint8_t tag[16];Bytes cipher(p.size()-8);
    gcm(MBEDTLS_GCM_ENCRYPT,keys.rtcpKey.data(),iv,nullptr,0,p.data()+8,cipher.size(),cipher.data(),tag);
    std::copy(cipher.begin(),cipher.end(),p.begin()+8);
    Bytes aad(p.begin(),p.begin()+16);Bytes scratch(cipher.size());
    gcm(MBEDTLS_GCM_DECRYPT,keys.rtcpKey.data(),iv,aad.data(),aad.size(),cipher.data(),cipher.size(),scratch.data(),tag);
    p.insert(p.end(),tag,tag+keys.tagLength);put32(p,0x80000000u|(index&0x7fffffffu));
    return p;
}

// ---- STUN ----
std::uint32_t crc32(const std::uint8_t* data,std::size_t size) {
    std::uint32_t c=0xffffffffu;
    for(std::size_t i=0;i<size;++i){c^=data[i];for(int k=0;k<8;++k)c=c&1?(c>>1)^0xedb88320u:c>>1;}
    return ~c;
}
Bytes stunRequest(const std::string& username,const std::string& key,const std::uint8_t (&transaction)[12]) {
    return stunPacket(0x0001,transaction,key,{{0x0006,Bytes(username.begin(),username.end())}});
}
Bytes stunBindingRequest(const std::uint8_t (&transaction)[12]) {
    Bytes p;put16(p,0x0001);put16(p,0);put32(p,stunMagic);p.insert(p.end(),transaction,transaction+12);return p;
}
bool stunMappedAddress(const std::uint8_t* d,std::size_t size,const std::uint8_t (&transaction)[12],std::uint32_t& ip,std::uint16_t& port) {
    if(size<20||d[0]!=0x01||d[1]!=0x01||(static_cast<std::uint32_t>(d[4])<<24|d[5]<<16|d[6]<<8|d[7])!=stunMagic||std::memcmp(d+8,transaction,12))return false;
    std::size_t o,l;const std::uint8_t* v;
    if(findStun(d,size,0x0020,o,v,l)&&l>=8&&v[1]==1) {
        port=static_cast<std::uint16_t>((v[2]<<8|v[3])^(stunMagic>>16));
        ip=(static_cast<std::uint32_t>(v[4])<<24|v[5]<<16|v[6]<<8|v[7])^stunMagic;return true;
    }
    if(findStun(d,size,0x0001,o,v,l)&&l>=8&&v[1]==1){port=static_cast<std::uint16_t>(v[2]<<8|v[3]);ip=static_cast<std::uint32_t>(v[4])<<24|v[5]<<16|v[6]<<8|v[7];return true;}
    return false;
}
std::string stunShape(const Bytes& p) {
    if(p.size()<20)return "short";
    char text[48];std::snprintf(text,sizeof(text),"type=%04x len=%zu attrs=[",static_cast<unsigned>(p[0]<<8|p[1]),p.size());
    std::string out=text;std::size_t at=20;bool first=true;
    while(at+4<=p.size()) {
        const unsigned type=p[at]<<8|p[at+1],len=p[at+2]<<8|p[at+3];
        std::snprintf(text,sizeof(text),"%s%04x:%u",first?"":" ",type,len);out+=text;first=false;
        at=(at+4+len+3)&~std::size_t(3);
    }
    return out+"]";
}
Bytes iceRequest(const std::string& username,const std::string& key,const std::uint8_t (&transaction)[12],std::uint32_t priority,std::uint64_t tiebreaker,bool useCandidate) {
    Bytes p;put32(p,priority);Bytes t;put32(t,static_cast<std::uint32_t>(tiebreaker>>32));put32(t,static_cast<std::uint32_t>(tiebreaker));
    std::vector<std::pair<std::uint16_t,Bytes>> attributes{{0x0006,Bytes(username.begin(),username.end())},{0x0024,p},{0x802a,t}};
    if(useCandidate)attributes.emplace_back(0x0025,Bytes{});
    return stunPacket(0x0001,transaction,key,attributes);
}
Stun handleStun(const std::uint8_t* d,std::size_t size,const StunCredentials& c,std::uint32_t sourceIpv4,std::uint16_t sourcePort,Bytes& response) {
    // response may alias data: it is only written once everything was read.
    auto done=[&response](Stun result){response.clear();return result;};
    if(size<20||(d[0]&0xc0)||(static_cast<std::uint32_t>(d[4])<<24|d[5]<<16|d[6]<<8|d[7])!=stunMagic)return done(Stun::notStun);
    const std::size_t length=d[2]<<8|d[3];
    std::size_t fo,fl;const std::uint8_t* fv;
    if(20+length!=size||!findStun(d,size,0x8028,fo,fv,fl)||fl!=4||fo+8!=size)return done(Stun::invalid);
    const std::uint32_t expected=crc32(d,fo)^0x5354554eu;
    if((static_cast<std::uint32_t>(fv[0])<<24|fv[1]<<16|fv[2]<<8|fv[3])!=expected)return done(Stun::invalid);
    const std::uint16_t type=d[0]<<8|d[1];std::uint8_t transaction[12];std::memcpy(transaction,d+8,12);
    if(type==0x0001) {
        std::size_t uo,ul;const std::uint8_t* uv;
        const std::string wanted=c.localUfrag+":"+c.remoteUfrag;
        if(!findStun(d,size,0x0006,uo,uv,ul)||std::string(reinterpret_cast<const char*>(uv),ul)!=wanted||!stunIntegrity(d,size,c.localPassword))return done(Stun::invalid);
        Bytes mapped{0,1};put16(mapped,sourcePort^static_cast<std::uint16_t>(stunMagic>>16));put32(mapped,sourceIpv4^stunMagic);
        response=stunPacket(0x0101,transaction,c.localPassword,{{0x0020,mapped}});
        return Stun::request;
    }
    if(type==0x0101)return done(stunIntegrity(d,size,c.remotePassword)?Stun::success:Stun::invalid);
    return done(Stun::invalid);
}

// ---- NV video ----
NvHeader parseNv(const std::array<std::uint8_t,16>& e) {
    NvHeader h;
    const auto packetWord=le32(e.data()),flagsWord=le32(e.data()+8),fecWord=le32(e.data()+12);
    h.packetIndex=(packetWord>>8)&0x00ffffffu;h.frameIndex=le32(e.data()+4);h.flags=flagsWord&0x0f;
    h.block=(e[11]>>4)&3;h.lastBlock=(e[11]>>6)&3;
    h.repairPercent=(fecWord>>4)&0xff;h.shard=(fecWord>>12)&0x3ff;h.dataShards=(fecWord>>22)&0x3ff;
    h.fec=h.repairPercent!=0&&h.shard>=h.dataShards;
    return h;
}
bool stripFrameHeader(Bytes& frame,int& frameType) {
    frameType=-1;
    if(frame.size()>=2&&(frame[0]&0x7f)==1&&frame[1]) {
        const std::size_t headerSize=frame[1];
        if(headerSize<8||frame.size()<headerSize)return false;
        std::size_t codecOffset=headerSize;std::optional<std::size_t> expected;
        if(frame[0]&0x80) {
            if(frame.size()<headerSize+4)return false;
            const std::size_t length=le32(frame.data()+headerSize);if(length>1024||frame.size()<headerSize+4+length)return false;
            codecOffset+=4+length;std::size_t at=headerSize+4;
            while(at<codecOffset) {
                if(at+4>codecOffset)return false;
                const unsigned tag=frame[at]|frame[at+1]<<8;const std::size_t len=frame[at+2]|frame[at+3]<<8;
                if(at+4+len>codecOffset)return false;
                if(tag==0x202){if(len<4)return false;expected=le32(frame.data()+at+4);}
                at+=4+len;
            }
        }
        if(frame.size()<=codecOffset)return false;
        frameType=frame[3]&0x0f;
        frame.erase(frame.begin(),frame.begin()+static_cast<std::ptrdiff_t>(codecOffset));
        if(expected&&*expected){if(*expected>frame.size())return false;frame.resize(*expected);}
    } else {
        const auto start=annexB(frame,0,std::min<std::size_t>(frame.size(),68));
        if(!start)return false;
        if(frame.size()>=4&&frame[0]==0x47&&frame[1]==0x53&&start->first>=4)frameType=frame[3]&0x0f;
        else if(frame.size()>=4&&(frame[0]==0x01||frame[0]==0x81)&&start->first>0)frameType=frame[3];
        frame.erase(frame.begin(),frame.begin()+static_cast<std::ptrdiff_t>(start->first));
        if(frame.empty())return false;
    }
    return !frame.empty();
}
bool keyframe(const Bytes& b,bool hevc) {
    std::size_t at=0;
    while(auto start=annexB(b,at,b.size())) {
        const auto nal=start->first+start->second;if(nal>=b.size())break;
        const auto h=b[nal];
        if(hevc?((h>>1)&0x3f)>=16&&((h>>1)&0x3f)<=21:(h&0x1f)==5)return true;
        at=nal;
    }
    return false;
}
namespace fec {
namespace {
struct Tables {
    std::uint8_t exp[512]{},log[256]{};
    Tables() {
        unsigned v=1;
        for(unsigned i=0;i<255;++i){exp[i]=static_cast<std::uint8_t>(v);log[v]=static_cast<std::uint8_t>(i);v<<=1;if(v&0x100)v^=0x11d;}
        for(unsigned i=255;i<512;++i)exp[i]=exp[i-255];
    }
};
const Tables& tables() {static const Tables t;return t;}
std::uint8_t inverse(std::uint8_t v) {return v?tables().exp[255-tables().log[v]]:0;}
void axpy(std::uint8_t* d,const std::uint8_t* s,std::size_t n,std::uint8_t c) {
    if(!c)return;
    if(c==1){for(std::size_t i=0;i<n;++i)d[i]^=s[i];return;}
    for(std::size_t i=0;i<n;++i)d[i]^=multiply(c,s[i]);
}
void scale(std::uint8_t* d,std::size_t n,std::uint8_t c) {if(c!=1)for(std::size_t i=0;i<n;++i)d[i]=multiply(d[i],c);}
}
std::uint8_t multiply(std::uint8_t a,std::uint8_t b) noexcept {
    if(!a||!b)return 0;
    const auto& t=tables();return t.exp[t.log[a]+t.log[b]];
}
std::uint8_t coefficient(std::size_t d,std::size_t p,std::size_t parityShards) noexcept {
    const std::size_t x=parityShards+d;
    if(x>255||p>255)return 0;
    return inverse(static_cast<std::uint8_t>(x^p));
}
bool reconstruct(std::vector<std::optional<Bytes>>& shards,std::size_t data,std::size_t parity,std::size_t length) {
    if(!data||!parity||data+parity>255||shards.size()!=data+parity||!length)return false;
    std::vector<std::size_t> missing,rows;
    for(std::size_t i=0;i<data;++i)if(!shards[i])missing.push_back(i);
    if(missing.empty())return true;
    for(std::size_t p=0;p<parity&&rows.size()<missing.size();++p)if(shards[data+p])rows.push_back(p);
    if(rows.size()!=missing.size())return false;
    const std::size_t n=missing.size();
    std::vector<std::vector<std::uint8_t>> matrix(n,std::vector<std::uint8_t>(n));
    std::vector<Bytes> recovered(n);
    for(std::size_t r=0;r<n;++r) {
        for(std::size_t c=0;c<n;++c)if(!(matrix[r][c]=coefficient(missing[c],rows[r],parity)))return false;
        recovered[r]=*shards[data+rows[r]];recovered[r].resize(length,0);
        // Remove the known data shards' contribution from this parity row.
        for(std::size_t d=0;d<data;++d) {
            if(!shards[d])continue;
            const auto c=coefficient(d,rows[r],parity);if(!c)return false;
            axpy(recovered[r].data(),shards[d]->data(),std::min(shards[d]->size(),length),c);
        }
    }
    for(std::size_t col=0;col<n;++col) {
        std::size_t pivot=col;while(pivot<n&&!matrix[pivot][col])++pivot;
        if(pivot==n)return false;
        std::swap(matrix[col],matrix[pivot]);std::swap(recovered[col],recovered[pivot]);
        const auto inv=inverse(matrix[col][col]);
        scale(matrix[col].data()+col,n-col,inv);scale(recovered[col].data(),length,inv);
        for(std::size_t r=0;r<n;++r) {
            if(r==col||!matrix[r][col])continue;
            const auto c=matrix[r][col];
            axpy(matrix[r].data()+col,matrix[col].data()+col,n-col,c);
            axpy(recovered[r].data(),recovered[col].data(),length,c);
        }
    }
    for(std::size_t i=0;i<n;++i)shards[missing[i]]=std::move(recovered[i]);
    return true;
}
std::vector<Bytes> parity(const std::vector<Bytes>& data,std::size_t parityShards) {
    std::size_t length=0;for(const auto& d:data)length=std::max(length,d.size());
    std::vector<Bytes> out(parityShards,Bytes(length,0));
    for(std::size_t p=0;p<parityShards;++p)for(std::size_t d=0;d<data.size();++d)axpy(out[p].data(),data[d].data(),data[d].size(),coefficient(d,p,parityShards));
    return out;
}
}
void FrameAssembler::repair(Pending& f,Block& block,unsigned blockIndex) {
    const std::size_t data=block.shards.size();
    if(!shardLength_||block.count>=data||block.rawCount<data||block.triedAt==block.rawCount)return;
    block.triedAt=block.rawCount;
    for(const auto& raw:block.raw)if(raw&&raw->size()>shardLength_){++fecFailed;return;}
    // The RTP envelope of any received shard is the template for the recovered packets.
    const Bytes* tmpl=nullptr;for(const auto& raw:block.raw)if(raw){tmpl=&*raw;break;}
    const std::size_t offset=block.payloadOffset;
    if(!tmpl||offset<16||offset>shardLength_){++fecFailed;return;}
    auto shards=block.raw;
    if(!fec::reconstruct(shards,data,block.parity,shardLength_)){++fecFailed;return;}
    unsigned repaired=0;
    for(std::size_t i=0;i<data;++i) {
        if(block.have[i])continue;
        auto& bytes=*shards[i];
        // nvst.rs FecBlock::finish: the envelope, frame index and block coordinates of a
        // recovered packet are not FEC output (they come from the block); the NV flags and the
        // payload are.
        const std::uint8_t flags=bytes[offset-16+8]&0x0f;
        if(flags&~0x07){++fecFailed;return;}
        block.shards[i].assign(bytes.begin()+static_cast<std::ptrdiff_t>(offset),bytes.end());
        block.have[i]=true;++block.count;++repaired;
        f.bytes+=block.shards[i].size();
        // A repaired first/last packet carries the frame boundaries.
        if((flags&0x04)&&blockIndex==0)f.start=true;
        if((flags&0x02)&&blockIndex==f.lastBlock)f.end=true;
    }
    fecRepaired+=repaired;++fecBlocksRepaired;
}
bool FrameAssembler::complete(const Pending& f) const {
    if(!f.start||!f.end)return false;
    if(f.sharded) {
        for(unsigned b=0;b<=f.lastBlock;++b){const auto it=f.blocks.find(b);if(it==f.blocks.end()||it->second.count!=it->second.shards.size())return false;}
        return true;
    }
    // Every packet first..last (a stray sequence outside the range must not fill the count).
    if(f.last<f.first||f.last-f.first>=f.bySequence.size())return false;
    return static_cast<std::uint64_t>(std::distance(f.bySequence.lower_bound(f.first),f.bySequence.upper_bound(f.last)))==f.last-f.first+1;
}
bool FrameAssembler::admitFrame(std::uint32_t frameIndex) {
    if(pending_.count(frameIndex)||pending_.size()<maxPending)return true;
    // Oldest in stream order (32-bit serial arithmetic relative to the newcomer).
    auto oldest=pending_.begin();
    for(auto it=pending_.begin();it!=pending_.end();++it)
        if(static_cast<std::int32_t>(it->first-frameIndex)<static_cast<std::int32_t>(oldest->first-frameIndex))oldest=it;
    if(static_cast<std::int32_t>(oldest->first-frameIndex)>0)return false; // the newcomer is the oldest
    drop(oldest,oldest->second.heldSince.has_value());return true;
}
void FrameAssembler::seen(Pending& f,std::uint64_t sequence) {
    if(!f.low||sequence<*f.low)f.low=sequence;
    if(!f.high||sequence>*f.high)f.high=sequence;
    if(f.asked.empty())return;
    const auto it=std::lower_bound(f.asked.begin(),f.asked.end(),sequence);
    if(it!=f.asked.end()&&*it==sequence){f.asked.erase(it);++f.retransmitted;++nackRetransmitted;}
}
FrameAssembler::PendingConstIt FrameAssembler::oldest() const {
    if(pending_.empty())return pending_.end();
    const auto reference=pending_.begin()->first;auto best=pending_.begin();
    for(auto it=pending_.begin();it!=pending_.end();++it)
        if(static_cast<std::int32_t>(it->first-reference)<static_cast<std::int32_t>(best->first-reference))best=it;
    return best;
}
FrameAssembler::PendingIt FrameAssembler::oldest() {
    const auto it=static_cast<const FrameAssembler&>(*this).oldest();
    return it==pending_.cend()?pending_.end():pending_.find(it->first);
}
FrameAssembler::PendingConstIt FrameAssembler::following(PendingConstIt of) const {
    auto best=pending_.end();
    for(auto it=pending_.begin();it!=pending_.end();++it) {
        const auto distance=static_cast<std::int32_t>(it->first-of->first);
        if(distance>0&&(best==pending_.end()||distance<static_cast<std::int32_t>(best->first-of->first)))best=it;
    }
    return best;
}
std::vector<std::uint64_t> FrameAssembler::missing(PendingConstIt head,std::size_t maxPackets) const {
    std::vector<std::uint64_t> out;
    const auto& f=head->second;
    if(!f.low||!f.high||!maxPackets)return out;
    // A neighbour's sequence bounds the frame only when it is close (RTP sequences run in
    // frame order: data then parity per block, block after block, frame after frame) and is
    // the adjacent frame: across a frame-index gap the sequences between belong to frames that
    // never arrived, which RFI handles.
    constexpr std::uint64_t reach=1024;
    const auto next=following(head);
    const std::optional<std::uint64_t> nextLow=next!=pending_.end()&&next->first==head->first+1?next->second.low:std::nullopt;
    std::uint64_t lo=*f.low,hi=*f.high;
    if(!f.sharded&&f.start)lo=f.first;
    else if(previousHigh_&&previousIndex_&&*previousIndex_+1==head->first&&*previousHigh_<*f.low&&*f.low-*previousHigh_<=reach)lo=*previousHigh_+1;
    // Known block coordinates reach the leading data shards even without a previous frame.
    if(f.sharded)for(const auto& [index,block]:f.blocks)if(block.base&&*block.base<lo)lo=*block.base;
    if(!f.sharded&&f.end)hi=f.last;
    else if(nextLow&&*nextLow>*f.high&&*nextLow-*f.high<=reach)hi=*nextLow-1;
    if(hi<lo||hi-lo>4*reach)return out;
    // Known holes (data shards of known blocks, gaps between packets seen) take the budget
    // first; sequences only inferred from the neighbours get what is left.
    std::vector<std::uint64_t> inferred;
    for(std::uint64_t s=lo;s<=hi&&out.size()<maxPackets;++s) {
        if(!f.sharded) {
            if(f.bySequence.count(s))continue;
            if(s>*f.low&&s<*f.high)out.push_back(s);else if(inferred.size()<maxPackets)inferred.push_back(s);
            continue;
        }
        bool known=false,wanted=true;
        for(const auto& [index,block]:f.blocks) {
            if(!block.base||s<*block.base)continue;
            const auto offset=s-*block.base;const auto data=block.shards.size();
            if(offset>=data+block.parity)continue;
            known=true;
            // Parity is not asked for: a retransmitted data shard is what completes the block.
            wanted=offset<data&&!block.have[offset];
            break;
        }
        if(known&&wanted)out.push_back(s);
        else if(!known&&inferred.size()<maxPackets)inferred.push_back(s);
    }
    for(const auto s:inferred){if(out.size()>=maxPackets)break;out.push_back(s);}
    std::sort(out.begin(),out.end());
    return out;
}
std::optional<std::uint64_t> FrameAssembler::spanEnd(const Pending& f) {
    auto end=f.high;
    if(f.sharded)for(const auto& [index,block]:f.blocks)if(block.base&&!block.shards.empty()) {
        const std::uint64_t last=*block.base+block.shards.size()+block.parity-1;
        if(!end||last>*end)end=last;
    }
    return end;
}
void FrameAssembler::left(std::uint32_t frameIndex,const Pending& f) {
    previousIndex_=frameIndex;
    // Parity of this frame that arrives later is stale: a following frame must not ask for it.
    const auto end=spanEnd(f);
    if(end&&(!previousHigh_||*end>*previousHigh_))previousHigh_=end;
}
void FrameAssembler::drop(std::map<std::uint32_t,Pending>::iterator it,bool expired) {
    auto& f=it->second;
    if(f.heldSince) {
        if(expired)++nackExpired;
        if(f.nackAttempts)outcomes_.push_back({it->first,false,now_-*f.heldSince,f.requested,f.retransmitted});
    }
    ++dropped;
    left(it->first,f);
    if(!lastEmitted_||static_cast<std::int32_t>(it->first-*lastEmitted_)>0)lastEmitted_=it->first;
    pending_.erase(it);
}
void FrameAssembler::drain() {
    while(!pending_.empty()) {
        const auto head=oldest();
        auto& f=head->second;
        if(complete(f)) {
            if(f.heldSince&&f.nackAttempts) {
                ++nackRecovered;
                outcomes_.push_back({head->first,true,now_-*f.heldSince,f.requested,f.retransmitted});
            }
            Frame frame;
            if(emit(head->first,frame))ready_.push_back(std::move(frame));
            continue;
        }
        // An incomplete oldest frame waits for its packets until a newer frame is complete.
        bool newerComplete=false;
        for(auto it=pending_.begin();it!=pending_.end()&&!newerComplete;++it)newerComplete=it!=head&&complete(it->second);
        if(!newerComplete)break;
        if(!hold_){drop(head,false);continue;}
        if(!f.heldSince) {
            if(missing(head,1).empty()){++nackUnknown;drop(head,false);continue;}
            f.heldSince=now_;++nackHeld;
        }
        if(now_-*f.heldSince>=hold_){drop(head,true);continue;}
        break;
    }
}
void FrameAssembler::poll(std::uint64_t nowUs) {now_=nowUs;drain();}
bool FrameAssembler::next(Frame& out) {
    if(readyAt_>=ready_.size())return false;
    out=std::move(ready_[readyAt_++]);
    if(readyAt_==ready_.size()){ready_.clear();readyAt_=0;}
    return true;
}
bool FrameAssembler::nackOutcome(NackOutcome& out) {
    if(outcomes_.empty())return false;
    out=outcomes_.front();outcomes_.erase(outcomes_.begin());return true;
}
FrameAssembler::NackRequest FrameAssembler::nackDue(std::uint64_t nowUs,std::uint64_t retryUs,unsigned attempts,std::size_t maxPackets) const {
    NackRequest request;
    if(pending_.empty())return request;
    const auto head=oldest();const auto& f=head->second;
    if(!f.heldSince||complete(f)||f.nackAttempts>=attempts||(f.lastNack&&nowUs-*f.lastNack<retryUs))return request;
    // Past the hold deadline the frame is given up at the next poll: no request any more.
    if(nowUs>=*f.heldSince&&nowUs-*f.heldSince>=hold_)return request;
    request.sequences=missing(head,maxPackets);
    if(request.sequences.empty())return request;
    request.frame=head->first;request.attempt=f.nackAttempts+1;
    request.heldUs=nowUs>*f.heldSince?nowUs-*f.heldSince:0;
    return request;
}
void FrameAssembler::nackSent(const NackRequest& request,std::uint64_t nowUs) {
    const auto it=pending_.find(request.frame);
    if(request.sequences.empty()||it==pending_.end()||!it->second.heldSince)return;
    auto& f=it->second;
    ++f.nackAttempts;f.lastNack=nowUs;++nackRequests;nackPackets+=static_cast<unsigned>(request.sequences.size());
    for(const auto s:request.sequences) {
        const auto at=std::lower_bound(f.asked.begin(),f.asked.end(),s);
        if(at==f.asked.end()||*at!=s){f.asked.insert(at,s);++f.requested;}
    }
}
bool FrameAssembler::push(const NvHeader& h,std::uint64_t sequence,const std::uint8_t* payload,std::size_t size,Frame& out,
                          const std::uint8_t* raw,std::size_t rawSize,std::size_t payloadOffset) {
    if(h.fec)++fecPackets;
    // The hold deadline applies before this packet counts: a shard of a held frame arriving at
    // or after the deadline finds it dropped (stale), whatever the poll() cadence.
    if(hold_&&!pending_.empty()) {
        const auto head=oldest();
        if(head->second.heldSince&&now_-*head->second.heldSince>=hold_)drain();
    }
    if(lastEmitted_&&static_cast<std::int32_t>(h.frameIndex-*lastEmitted_)<=0){if(!h.fec)++stale;return next(out);}
    const bool keepRaw=shardLength_&&raw&&rawSize&&payloadOffset<=rawSize&&h.dataShards&&h.repairPercent;
    if(h.fec) {
        // Parity: kept for repair only, never part of the frame bytes.
        if(!keepRaw)return next(out);
        if(!admitFrame(h.frameIndex)){++stale;return next(out);}
        auto& f=pending_[h.frameIndex];
        if(!f.packets)f.sharded=true; // parity only exists for sharded frames
        auto& block=f.blocks[h.block];
        if(block.shards.empty()){block.shards.resize(h.dataShards);block.have.assign(h.dataShards,false);}
        const unsigned parity=(h.dataShards*h.repairPercent+99)/100;
        if(block.shards.size()!=h.dataShards||!parity||h.shard>=h.dataShards+parity)return next(out);
        if(block.raw.empty()){block.raw.resize(h.dataShards+parity);block.parity=parity;}
        if(block.parity!=parity)return next(out);
        if(!block.base&&sequence>=h.shard)block.base=sequence-h.shard;
        seen(f,sequence);
        auto& slot=block.raw[h.shard];
        if(!slot){slot=Bytes(raw,raw+rawSize);++block.rawCount;block.payloadOffset=payloadOffset;}
        f.lastBlock=std::max(f.lastBlock,h.lastBlock);
        repair(f,block,h.block);
        // A frame can complete from parity alone (one data shard, recovered with its boundaries).
        drain();
        return next(out);
    }
    if(!newest_||static_cast<std::int32_t>(h.frameIndex-*newest_)>0)newest_=h.frameIndex;
    // One rolling window for both insertion paths: frames that never complete cannot pile up.
    if(!admitFrame(h.frameIndex)){++stale;return next(out);}
    auto& f=pending_[h.frameIndex];
    if(f.bytes+size>max_){++malformed;pending_.erase(h.frameIndex);drain();return next(out);}
    const bool sharded=h.dataShards&&h.repairPercent;
    if(!f.packets)f.sharded=sharded;
    ++f.packets;f.bytes+=size;f.lastBlock=std::max(f.lastBlock,h.lastBlock);
    seen(f,sequence);
    if(h.startOfFrame()){f.start=true;f.first=sequence;}
    if(h.endOfFrame()){f.end=true;f.last=sequence;}
    if(f.sharded) {
        if(!sharded||h.shard>=h.dataShards){++malformed;return next(out);}
        auto& block=f.blocks[h.block];
        if(block.shards.empty()){block.shards.resize(h.dataShards);block.have.assign(h.dataShards,false);}
        if(block.shards.size()!=h.dataShards){++malformed;return next(out);}
        const unsigned parity=(h.dataShards*h.repairPercent+99)/100;
        if(!block.base&&sequence>=h.shard)block.base=sequence-h.shard;
        if(!block.have[h.shard]){block.have[h.shard]=true;++block.count;block.shards[h.shard].assign(payload,payload+size);}
        if(block.raw.empty()&&!block.parity)block.parity=parity; // span for NACK even without raw packets
        if(keepRaw) {
            if(block.raw.empty()){block.raw.resize(h.dataShards+parity);block.parity=parity;}
            if(block.parity==parity&&h.shard<block.raw.size()&&!block.raw[h.shard]){block.raw[h.shard]=Bytes(raw,raw+rawSize);++block.rawCount;block.payloadOffset=payloadOffset;}
            repair(f,block,h.block);
        }
    } else f.bySequence[sequence].assign(payload,payload+size);
    drain();
    return next(out);
}
bool FrameAssembler::emit(std::uint32_t frameIndex,Frame& out) {
    // Only ever the oldest pending frame (drain): nothing older is left behind.
    const auto it=pending_.find(frameIndex);
    if(it==pending_.end())return false;
    auto& f=it->second;
    Frame frame;frame.index=frameIndex;frame.packets=f.packets;frame.bytes.reserve(f.bytes);
    if(f.sharded){for(auto& [index,block]:f.blocks)for(auto& shard:block.shards)frame.bytes.insert(frame.bytes.end(),shard.begin(),shard.end());}
    else for(auto s=f.bySequence.lower_bound(f.first);s!=f.bySequence.end()&&s->first<=f.last;++s)frame.bytes.insert(frame.bytes.end(),s->second.begin(),s->second.end());
    left(frameIndex,f);
    pending_.erase(it);
    lastEmitted_=frameIndex;
    if(!stripFrameHeader(frame.bytes,frame.frameType)){++malformed;return false;}
    // strip_trailing_access_unit_delimiter
    std::optional<std::pair<std::size_t,std::size_t>> last;std::size_t at=0;
    while(auto s=annexB(frame.bytes,at,frame.bytes.size())){last=s;at=s->first+s->second;}
    if(last&&last->first+last->second<frame.bytes.size()) {
        const auto nal=frame.bytes[last->first+last->second];
        if(hevc_?((nal>>1)&0x3f)==35:(nal&0x1f)==9)frame.bytes.resize(last->first);
    }
    // A unit that was only a delimiter (or only the GFN header) has no picture for the decoder.
    if(frame.bytes.empty()){++malformed;return false;}
    frame.keyframe=keyframe(frame.bytes,hevc_);
    ++completed;out=std::move(frame);return true;
}
}
