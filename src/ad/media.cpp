// SPDX-License-Identifier: GPL-3.0-or-later
#include "media.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>

namespace opennow::ad {
namespace {
bool startsWith(const std::string& s,const char* prefix) {return s.compare(0,std::strlen(prefix),prefix)==0;}
bool iequalsPrefix(const char* text,const char* prefix) {
    for(;*prefix;++text,++prefix) {
        const char a=*text>='A'&&*text<='Z'?static_cast<char>(*text+32):*text;
        const char b=*prefix>='A'&&*prefix<='Z'?static_cast<char>(*prefix+32):*prefix;
        if(a!=b)return false;
    }
    return true;
}
// Value of NAME=value or NAME="value" in an attribute list.
std::string attribute(const std::string& list,const char* name) {
    const std::size_t n=std::strlen(name);
    std::size_t at=0;
    while(at<list.size()) {
        while(at<list.size()&&(list[at]==','||list[at]==' '))++at;
        const std::size_t eq=list.find('=',at);
        if(eq==std::string::npos)break;
        const bool match=eq-at==n&&!list.compare(at,n,name);
        std::size_t end;std::string value;
        if(eq+1<list.size()&&list[eq+1]=='"') {
            end=list.find('"',eq+2);if(end==std::string::npos)end=list.size();
            value=list.substr(eq+2,end-eq-2);++end;
        } else {
            end=list.find(',',eq+1);if(end==std::string::npos)end=list.size();
            value=list.substr(eq+1,end-eq-1);
        }
        if(match)return value;
        at=end;
    }
    return {};
}
std::uint64_t number(const std::string& s) {
    std::uint64_t v=0;
    for(char c:s){if(c<'0'||c>'9')break;if(v>(1ull<<50))return v;v=v*10+static_cast<unsigned>(c-'0');}
    return v;
}
// "length[@offset]": an absent offset continues after the previous range of the same resource.
HlsRange byteRange(const std::string& value,const HlsRange& previous) {
    HlsRange r;r.set=true;r.length=number(value);
    const std::size_t at=value.find('@');
    r.offset=at!=std::string::npos?number(value.substr(at+1)):previous.offset+previous.length;
    return r;
}
// Every codec of a CODECS list is one the player decodes (H.264, HEVC, VP8/VP9, AAC, Opus); an
// empty list says nothing.
bool playableCodecs(const std::string& codecs) {
    std::size_t at=0;
    while(at<codecs.size()) {
        std::size_t end=codecs.find(',',at);if(end==std::string::npos)end=codecs.size();
        std::string codec=codecs.substr(at,end-at);
        while(!codec.empty()&&codec.front()==' ')codec.erase(0,1);
        bool known=codec.empty();
        for(const char* prefix:{"avc1","avc3","hvc1","hev1","vp08","vp09","mp4a.40","opus"})known=known||iequalsPrefix(codec.c_str(),prefix);
        if(!known)return false;
        at=end+1;
    }
    return true;
}
std::uint32_t be32(const std::uint8_t* p) {return (std::uint32_t(p[0])<<24)|(std::uint32_t(p[1])<<16)|(std::uint32_t(p[2])<<8)|p[3];}
bool isBox(const std::uint8_t* p) {
    static const char* types[]={"ftyp","styp","moov","moof","mdat","free","skip","wide","sidx","pdin","uuid"};
    for(const char* t:types)if(!std::memcmp(p+4,t,4))return true;
    return false;
}
}

Container sniff(const std::uint8_t* data,std::size_t size) noexcept {
    if(!data||size<8)return Container::unknown;
    std::size_t at=0;
    if(size>=3&&data[0]==0xef&&data[1]==0xbb&&data[2]==0xbf)at=3; // UTF-8 BOM
    while(at<size&&at<64&&(data[at]==' '||data[at]=='\r'||data[at]=='\n'||data[at]=='\t'))++at;
    if(size-at>=7&&!std::memcmp(data+at,"#EXTM3U",7))return Container::hls;
    if(data[at]=='<') {
        // An XML document is a VAST ad when its root (within the first KiB) is <VAST.
        for(std::size_t i=at;i+5<=size&&i<at+1024;++i)if(!std::memcmp(data+i,"<VAST",5))return Container::vast;
        return Container::unknown;
    }
    if(isBox(data))return Container::mp4;
    if(data[0]==0x47&&(size<188*2||data[188]==0x47))return Container::ts;
    if(be32(data)==0x1a45dfa3)return Container::webm;
    return Container::unknown;
}
const char* containerName(Container c) noexcept {
    switch(c){case Container::mp4:return "mp4";case Container::hls:return "hls";case Container::ts:return "ts";case Container::webm:return "webm";case Container::vast:return "vast";default:return "unknown";}
}

bool resolveUrl(const std::string& base,const std::string& reference,std::string& out) {
    if(reference.empty())return false;
    if(startsWith(reference,"https://"))out=reference;
    else if(startsWith(reference,"http://"))out="https://"+reference.substr(7); // ad CDNs serve both
    else if(startsWith(reference,"//"))out="https:"+reference;
    else if(reference.find("://")!=std::string::npos)return false;
    else {
        if(!startsWith(base,"https://"))return false;
        const std::size_t hostEnd=base.find('/',8);
        if(reference[0]=='/')out=base.substr(0,hostEnd==std::string::npos?base.size():hostEnd)+reference;
        else {
            std::string path=base.substr(0,base.find_first_of("?#"));
            const std::size_t slash=path.rfind('/');
            if(slash==std::string::npos||slash<8)path+='/';
            else path.resize(slash+1);
            out=path+reference;
        }
    }
    if(out.size()>=4096)return false;
    for(unsigned char c:out)if(c<=32||c>=127)return false;
    return true;
}

const char* parseHls(const std::string& text,const std::string& url,HlsPlaylist& out) {
    out=HlsPlaylist{};
    struct Variant {std::string uri,audioGroup;std::uint64_t bandwidth=0;unsigned height=0;};
    struct Rendition {std::string group,uri;bool preferred=false;};
    std::vector<Variant> variants;std::vector<Rendition> audios;
    bool pendingVariant=false;Variant variant;
    HlsRange nextRange,lastRange;std::string lastRangeUrl;
    // Current key: index in out.keys (-1: clear) and its explicit IV, if any.
    int key=-1;bool explicitIv=false;std::uint8_t iv[16]{};std::uint64_t sequence=0;
    const auto setIv=[&](HlsPart& part,std::uint64_t number) {
        part.key=key;
        if(key<0)return;
        if(explicitIv)std::memcpy(part.iv,iv,16);
        else{std::memset(part.iv,0,16);for(int i=0;i<8;++i)part.iv[15-i]=static_cast<std::uint8_t>(number>>(8*i));}
    };
    std::size_t at=0;
    while(at<text.size()) {
        std::size_t end=text.find('\n',at);if(end==std::string::npos)end=text.size();
        std::string line=text.substr(at,end-at);at=end+1;
        while(!line.empty()&&(line.back()=='\r'||line.back()==' '||line.back()=='\t'))line.pop_back();
        while(!line.empty()&&(line.front()==' '||line.front()=='\t'))line.erase(0,1);
        if(line.empty())continue;
        if(line[0]=='#') {
            if(startsWith(line,"#EXT-X-STREAM-INF:")) {
                const std::string list=line.substr(18);
                variant=Variant{};
                if(!playableCodecs(attribute(list,"CODECS"))){pendingVariant=false;out.master=true;continue;}
                variant.bandwidth=number(attribute(list,"BANDWIDTH"));
                const std::string resolution=attribute(list,"RESOLUTION");
                const std::size_t x=resolution.find('x');
                if(x!=std::string::npos)variant.height=static_cast<unsigned>(std::min<std::uint64_t>(number(resolution.substr(x+1)),100000));
                variant.audioGroup=attribute(list,"AUDIO");
                pendingVariant=true;out.master=true;
            } else if(startsWith(line,"#EXT-X-MEDIA:")) {
                const std::string list=line.substr(13);
                if(attribute(list,"TYPE")!="AUDIO")continue;
                Rendition r;r.group=attribute(list,"GROUP-ID");r.uri=attribute(list,"URI");
                r.preferred=attribute(list,"DEFAULT")=="YES";
                audios.push_back(r);
            } else if(startsWith(line,"#EXT-X-MEDIA-SEQUENCE:")) {
                sequence=number(line.substr(22));
            } else if(startsWith(line,"#EXT-X-KEY:")) {
                const std::string list=line.substr(11),method=attribute(list,"METHOD");
                explicitIv=false;key=-1;
                if(method.empty()||method=="NONE")continue;
                const std::string format=attribute(list,"KEYFORMAT");
                if(method!="AES-128"||(!format.empty()&&format!="identity")){out.encrypted=true;continue;}
                std::string keyUrl;
                if(!resolveUrl(url,attribute(list,"URI"),keyUrl))return "HLS key URL refused";
                const std::string hex=attribute(list,"IV");
                if(!hex.empty()) {
                    const std::size_t start=hex.size()>2&&hex[0]=='0'&&(hex[1]=='x'||hex[1]=='X')?2:0;
                    if(hex.size()-start!=32)return "HLS key IV invalid";
                    for(int i=0;i<16;++i) {
                        unsigned v=0;
                        for(int j=0;j<2;++j) {
                            const char c=hex[start+2*i+j];
                            v=v*16+(c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:99);
                        }
                        if(v>255)return "HLS key IV invalid";
                        iv[i]=static_cast<std::uint8_t>(v);
                    }
                    explicitIv=true;
                }
                key=-1;
                for(std::size_t i=0;i<out.keys.size();++i)if(out.keys[i]==keyUrl)key=static_cast<int>(i);
                if(key<0){if(out.keys.size()>=16)return "HLS playlist has too many keys";out.keys.push_back(keyUrl);key=static_cast<int>(out.keys.size()-1);}
            } else if(startsWith(line,"#EXT-X-MAP:")) {
                const std::string list=line.substr(11);
                if(!resolveUrl(url,attribute(list,"URI"),out.init.url))return "HLS init segment URL refused";
                const std::string range=attribute(list,"BYTERANGE");
                if(!range.empty())out.init.range=byteRange(range,HlsRange{});
                setIv(out.init,sequence+out.segments.size());
                out.hasInit=true;
            } else if(startsWith(line,"#EXT-X-BYTERANGE:")) {
                nextRange=byteRange(line.substr(17),lastRange);
            }
            continue;
        }
        // A URI line.
        if(pendingVariant) {
            pendingVariant=false;
            if(resolveUrl(url,line,variant.uri))variants.push_back(variant);
            continue;
        }
        if(out.master)continue;
        HlsPart part;
        if(!resolveUrl(url,line,part.url))return "HLS segment URL refused";
        if(nextRange.set) {
            // A range without an offset continues the previous range of the same resource only.
            if(part.url!=lastRangeUrl&&nextRange.offset==lastRange.offset+lastRange.length&&lastRange.set)nextRange.offset=0;
            part.range=nextRange;lastRange=nextRange;lastRangeUrl=part.url;
        }
        nextRange=HlsRange{};
        setIv(part,sequence+out.segments.size());
        if(out.segments.size()>=maxHlsSegments)return "HLS playlist has too many segments";
        out.segments.push_back(part);
    }
    if(out.master) {
        if(variants.empty())return "HLS has no variant in a supported codec";
        // At most 720p, the tallest; else the shortest above; unknown heights by bandwidth near 2.5 Mb/s.
        const auto better=[](const Variant& a,const Variant& b) {
            const auto rank=[](const Variant& v){return v.height==0?1:v.height<=720?0:2;};
            if(rank(a)!=rank(b))return rank(a)<rank(b);
            if(rank(a)==0&&a.height!=b.height)return a.height>b.height;
            if(rank(a)==2&&a.height!=b.height)return a.height<b.height;
            const auto distance=[](std::uint64_t bw){return bw>2500000?bw-2500000:2500000-bw;};
            return distance(a.bandwidth)<distance(b.bandwidth);
        };
        const Variant* chosen=&variants[0];
        for(const auto& v:variants)if(better(v,*chosen))chosen=&v;
        out.variant=chosen->uri;
        if(!chosen->audioGroup.empty()) {
            const Rendition* pick=nullptr;
            for(const auto& r:audios)if(r.group==chosen->audioGroup&&!r.uri.empty()&&(!pick||(r.preferred&&!pick->preferred)))pick=&r;
            if(pick&&!resolveUrl(url,pick->uri,out.audio))return "HLS audio URL refused";
        }
        return nullptr;
    }
    if(out.encrypted)return "HLS ad uses SAMPLE-AES or DRM";
    if(out.segments.empty())return "HLS playlist has no segments";
    return nullptr;
}

namespace {
constexpr unsigned adtsRates[]={96000,88200,64000,48000,44100,32000,24000,22050,16000,12000,11025,8000,7350};
struct Pes {std::vector<std::uint8_t> data;bool open=false;};
std::int64_t timestamp(const std::uint8_t* p) {
    return (static_cast<std::int64_t>((p[0]>>1)&7)<<30)|(static_cast<std::int64_t>(p[1])<<22)|(static_cast<std::int64_t>(p[2]>>1)<<15)|
           (static_cast<std::int64_t>(p[3])<<7)|(p[4]>>1);
}
// 33-bit timestamps unwrapped against the previous value of the same track.
struct Clock {
    std::int64_t last=-1,offset=0;
    std::int64_t unwrap(std::int64_t v) {
        constexpr std::int64_t wrap=1ll<<33;
        if(last>=0) {
            const std::int64_t previous=last;
            if(v+offset<previous-wrap/2)offset+=wrap;
            else if(v+offset>previous+wrap/2&&offset>=wrap)offset-=wrap;
        }
        last=v+offset;return last;
    }
};
// A random access picture: H.264 IDR (type 5) or HEVC IRAP (types 16-23).
bool hasKey(const std::uint8_t* p,std::size_t n,bool hevc) {
    for(std::size_t i=0;i+3<n;++i) {
        if(p[i]||p[i+1]||p[i+2]!=1)continue;
        if(hevc?((p[i+3]>>1)&0x3f)>=16&&((p[i+3]>>1)&0x3f)<=23:(p[i+3]&0x1f)==5)return true;
    }
    return false;
}
struct Demux {
    std::vector<std::uint8_t>& out;Mp4& tracks;
    Clock videoClock,audioClock;
    bool overflow=false;
    // pts/dts already unwrapped; timed false: none in the PES, one frame after the previous one.
    void video(const std::uint8_t* p,std::size_t n,bool timed,std::int64_t pts,std::int64_t dts) {
        if(!n)return;
        if(tracks.video.samples.size()>=maxMp4Samples||out.size()+n>(64u<<20)){overflow=true;return;}
        auto& samples=tracks.video.samples;
        if(!timed) {
            const std::int64_t delta=samples.size()>=2?samples.back().dts-samples[samples.size()-2].dts:3003;
            dts=samples.empty()?0:samples.back().dts+delta;pts=dts;
        }
        Mp4Sample s;s.offset=out.size();s.size=static_cast<std::uint32_t>(n);s.pts=pts;s.dts=dts;s.key=hasKey(p,n,tracks.video.codec==Codec::hevc);
        out.insert(out.end(),p,p+n);samples.push_back(s);tracks.video.present=true;
    }
    void audio(const std::uint8_t* p,std::size_t n,std::int64_t pts) {
        auto& track=tracks.audio;
        if(pts>=0)pts=audioClock.unwrap(pts);
        std::size_t at=0;unsigned frame=0;
        while(at+7<=n) {
            const std::uint8_t* h=p+at;
            if(h[0]!=0xff||(h[1]&0xf6)!=0xf0){++at;continue;} // resync on the ADTS sync word
            const bool crc=!(h[1]&1);
            const unsigned profile=(h[2]>>6)&3,rateIndex=(h[2]>>2)&0xf,channels=((h[2]&1)<<2)|(h[3]>>6);
            const std::size_t length=(std::size_t(h[3]&3)<<11)|(std::size_t(h[4])<<3)|(h[5]>>5);
            const std::size_t header=crc?9:7;
            if(rateIndex>=sizeof(adtsRates)/sizeof(adtsRates[0])||length<=header||at+length>n)break;
            if(!track.present) {
                track.present=true;track.codec=Codec::aac;track.timescale=90000;track.sampleRate=adtsRates[rateIndex];track.channels=channels;
                const unsigned objectType=profile+1;
                track.config={static_cast<std::uint8_t>((objectType<<3)|(rateIndex>>1)),static_cast<std::uint8_t>(((rateIndex&1)<<7)|(channels<<3))};
            }
            if(track.samples.size()>=maxMp4Samples||out.size()+length>(64u<<20)){overflow=true;return;}
            const std::int64_t step=1024ll*90000/track.sampleRate;
            Mp4Sample s;s.offset=out.size();s.size=static_cast<std::uint32_t>(length-header);
            s.dts=s.pts=pts>=0?pts+frame*step:(track.samples.empty()?0:track.samples.back().dts+step);
            s.duration=static_cast<std::uint32_t>(step);s.key=true;
            out.insert(out.end(),h+header,h+length);track.samples.push_back(s);
            at+=length;++frame;
        }
    }
    void pes(const std::vector<std::uint8_t>& d,bool isVideo) {
        if(d.size()<9||d[0]||d[1]||d[2]!=1)return;
        const unsigned flags=d[7]>>6;const std::size_t headerLength=9u+d[8];
        if(headerLength>d.size())return;
        std::int64_t pts=-1,dts=-1;
        if((flags&2)&&d.size()>=14)pts=timestamp(&d[9]);
        if(flags==3&&d.size()>=19)dts=timestamp(&d[14]);
        if(isVideo) {
            const std::uint8_t* payload=d.data()+headerLength;const std::size_t n=d.size()-headerLength;
            if(pts<0)video(payload,n,false,0,0);
            else {
                // dts drives the clock; pts keeps its (33-bit) distance from it.
                const std::int64_t shift=dts>=0?((pts-dts)&((1ll<<33)-1)):0;
                const std::int64_t decode=videoClock.unwrap(dts>=0?dts:pts);
                video(payload,n,true,decode+(shift<(1ll<<32)?shift:0),decode);
            }
        } else audio(d.data()+headerLength,d.size()-headerLength,pts);
    }
};
void finishDurations(Mp4Track& track,std::uint32_t fallback) {
    auto& s=track.samples;
    for(std::size_t i=0;i+1<s.size();++i) {
        const std::int64_t delta=s[i+1].dts-s[i].dts;
        if(delta>0&&delta<90000*10)s[i].duration=static_cast<std::uint32_t>(delta);
        else if(!s[i].duration)s[i].duration=fallback;
    }
    if(!s.empty()&&!s.back().duration)s.back().duration=s.size()>=2?s[s.size()-2].duration:fallback;
}
}

const char* demuxTs(const std::uint8_t* data,std::size_t size,std::vector<std::uint8_t>& out,Mp4& tracks) {
    tracks=Mp4{};out.clear();
    if(!data||size<188)return "TS ad is empty";
    int pmtPid=-1,videoPid=-1,audioPid=-1;
    Pes videoPes,audioPes;
    Demux demux{out,tracks,{},{},false};
    std::size_t at=0;
    while(at+188<=size&&!demux.overflow) {
        const std::uint8_t* p=data+at;
        if(p[0]!=0x47) {
            // Lost sync: the next byte that starts two packets in a row.
            ++at;
            while(at+188<size&&!(data[at]==0x47&&(at+376>size||data[at+188]==0x47)))++at;
            continue;
        }
        at+=188;
        const int pid=((p[1]&0x1f)<<8)|p[2];
        const bool start=p[1]&0x40;
        const unsigned control=(p[3]>>4)&3;
        std::size_t offset=4;
        if(control&2)offset+=1u+p[4];
        if(!(control&1)||offset>=188)continue;
        const std::uint8_t* payload=p+offset;const std::size_t length=188-offset;
        if(pid==0||pid==pmtPid) {
            if(!start)continue;
            const std::size_t pointer=payload[0];
            if(1+pointer+12>length)continue;
            const std::uint8_t* section=payload+1+pointer;
            const std::size_t room=length-1-pointer;
            const std::size_t sectionLength=std::min<std::size_t>(((section[1]&0xf)<<8)|section[2],room-3);
            // Section end before the CRC; shorter than a header plus a CRC: malformed, ignored.
            const std::size_t end=3+sectionLength;
            if(sectionLength<9||end-4<8)continue;
            if(pid==0&&section[0]==0) {
                for(std::size_t i=8;i+4<=end-4;i+=4) {
                    const unsigned program=(section[i]<<8)|section[i+1];
                    if(program){pmtPid=((section[i+2]&0x1f)<<8)|section[i+3];break;}
                }
            } else if(pid==pmtPid&&section[0]==2) {
                if(sectionLength<13)continue;
                const std::size_t infoLength=((section[10]&0xf)<<8)|section[11];
                std::size_t i=12+infoLength;
                while(i+5<=end-4) {
                    const unsigned type=section[i];const int es=((section[i+1]&0x1f)<<8)|section[i+2];
                    const std::size_t esInfo=((section[i+3]&0xf)<<8)|section[i+4];
                    if((type==0x1b||type==0x24)&&videoPid<0){videoPid=es;tracks.video.codec=type==0x24?Codec::hevc:Codec::h264;}
                    if(type==0x0f&&audioPid<0)audioPid=es;
                    i+=5+esInfo;
                }
            }
            continue;
        }
        if(pid!=videoPid&&pid!=audioPid)continue;
        Pes& pes=pid==videoPid?videoPes:audioPes;
        if(start) {
            if(pes.open)demux.pes(pes.data,pid==videoPid);
            pes.data.clear();pes.open=true;
        }
        if(pes.open) {
            if(pes.data.size()+length>(8u<<20)){pes.data.clear();pes.open=false;continue;}
            pes.data.insert(pes.data.end(),payload,payload+length);
        }
    }
    if(videoPes.open)demux.pes(videoPes.data,true);
    if(audioPes.open)demux.pes(audioPes.data,false);
    if(demux.overflow)return "TS ad is too large";
    if(videoPid<0&&audioPid<0)return "TS ad has no H.264, HEVC or AAC stream";
    if(tracks.video.present) {
        tracks.video.timescale=90000;
        // Decode order is file order; durations from the decode timestamps.
        finishDurations(tracks.video,3003);finishTrack(tracks.video);
    }
    if(tracks.audio.present){finishDurations(tracks.audio,static_cast<std::uint32_t>(1024ll*90000/tracks.audio.sampleRate));finishTrack(tracks.audio);}
    if(!tracks.video.present&&!tracks.audio.present)return "TS ad has no supported samples";
    if(!tracks.video.present)tracks.video.codec=Codec::none;
    return nullptr;
}
}

namespace opennow::ad {
namespace {
// EBML variable-length integers: an element ID keeps its length marker, a size drops it.
struct Ebml {
    const std::uint8_t* p;std::size_t size,at=0;bool ok=true;
    std::size_t left() const {return ok?size-at:0;}
    bool vint(std::uint64_t& v,bool keepMarker,bool& unknown) {
        unknown=false;
        if(!ok||at>=size){ok=false;return false;}
        const std::uint8_t first=p[at];
        unsigned length=1;while(length<=8&&!(first&(0x80>>(length-1))))++length;
        if(length>8||length>size-at){ok=false;return false;}
        v=keepMarker?first:first&(0xff>>length);
        bool allOnes=(first&(0xff>>length))==(0xff>>length);
        for(unsigned i=1;i<length;++i){v=(v<<8)|p[at+i];allOnes=allOnes&&p[at+i]==0xff;}
        unknown=!keepMarker&&allOnes;
        at+=length;return true;
    }
    // Next element: id, body and size (unknown size: up to the end of this reader).
    bool element(std::uint32_t& id,std::size_t& body,std::size_t& length,bool& unknown) {
        std::uint64_t v;
        if(!vint(v,true,unknown))return false;
        id=static_cast<std::uint32_t>(v);
        if(!vint(v,false,unknown))return false;
        body=at;
        if(unknown)length=size-at;
        else{if(v>size-at){ok=false;return false;}length=static_cast<std::size_t>(v);}
        return true;
    }
};
std::uint64_t ebmlUnsigned(const std::uint8_t* p,std::size_t n) {std::uint64_t v=0;for(std::size_t i=0;i<n&&i<8;++i)v=(v<<8)|p[i];return v;}
double ebmlFloat(const std::uint8_t* p,std::size_t n) {
    if(n==4){std::uint32_t b=static_cast<std::uint32_t>(ebmlUnsigned(p,4));float f;std::memcpy(&f,&b,4);return f;}
    if(n==8){std::uint64_t b=ebmlUnsigned(p,8);double d;std::memcpy(&d,&b,8);return d;}
    return 0;
}
constexpr std::uint32_t idSegment=0x18538067,idInfo=0x1549A966,idScale=0x2AD7B1,idTracks=0x1654AE6B,idEntry=0xAE,
    idNumber=0xD7,idType=0x83,idCodec=0x86,idPrivate=0x63A2,idDefaultDuration=0x23E383,idVideo=0xE0,idAudio=0xE1,
    idWidth=0xB0,idHeight=0xBA,idRate=0xB5,idChannels=0x9F,idEncodings=0x6D80,idCluster=0x1F43B675,idTime=0xE7,
    idSimple=0xA3,idGroup=0xA0,idBlock=0xA1,idBlockDuration=0x9B,idReference=0xFB;
bool segmentLevel(std::uint32_t id) {
    return id==idCluster||id==idInfo||id==idTracks||id==0x1C53BB6B||id==0x1254C367||id==0x1043A770||id==0x1941A469||id==0x114D9B74;
}
struct WebmTrack {std::uint64_t number=0;Codec codec=Codec::none;std::uint64_t defaultDuration=0;};
}

const char* demuxWebm(const std::uint8_t* data,std::size_t size,Mp4& tracks) {
    tracks=Mp4{};
    if(!data||size<16)return "WebM ad is empty";
    Ebml top{data,size};
    std::uint32_t id;std::size_t body,length;bool unknown;
    std::size_t segment=0,segmentLength=0;bool found=false;
    while(top.element(id,body,length,unknown)) {
        if(id==idSegment){segment=body;segmentLength=length;found=true;break;}
        top.at=body+length;
    }
    if(!found)return "WebM segment missing";
    std::uint64_t scale=1000000; // ns per tick
    WebmTrack video,audio;
    Ebml seg{data+segment,segmentLength};
    std::int64_t cluster=0;
    // simple: a SimpleBlock (its own key flag); otherwise a BlockGroup's Block, a key frame unless
    // the group references another frame.
    const auto block=[&](const std::uint8_t* b,std::size_t n,bool simple,std::uint64_t duration,bool references)->const char* {
        Ebml r{b,n};std::uint64_t number;bool u;
        if(!r.vint(number,false,u)||r.left()<3)return nullptr;
        Mp4Track* track=number==video.number&&video.codec!=Codec::none?&tracks.video:number==audio.number&&audio.codec!=Codec::none?&tracks.audio:nullptr;
        if(!track)return nullptr;
        const WebmTrack& meta=track==&tracks.video?video:audio;
        const std::int16_t relative=static_cast<std::int16_t>((b[r.at]<<8)|b[r.at+1]);
        const std::uint8_t flags=b[r.at+2];r.at+=3;
        const bool key=simple?(flags&0x80):!references;
        const unsigned lacing=(flags>>1)&3;
        std::size_t frames=1;std::vector<std::size_t> sizes;
        if(lacing) {
            if(!r.left())return "WebM lacing truncated";
            frames=static_cast<std::size_t>(b[r.at++])+1;
            sizes.assign(frames,0);
            if(lacing==1) { // Xiph
                for(std::size_t i=0;i+1<frames;++i){std::size_t v=0;std::uint8_t c;do{if(!r.left())return "WebM lacing truncated";c=b[r.at++];v+=c;}while(c==255);sizes[i]=v;}
            } else if(lacing==3) { // EBML: first size, then signed differences
                std::uint64_t first;if(!r.vint(first,false,u))return "WebM lacing truncated";
                sizes[0]=static_cast<std::size_t>(first);
                for(std::size_t i=1;i+1<frames;++i) {
                    const std::size_t start=r.at;std::uint64_t raw;if(!r.vint(raw,false,u))return "WebM lacing truncated";
                    const unsigned bytes=static_cast<unsigned>(r.at-start);
                    const std::int64_t bias=(1ll<<(7*bytes-1))-1;
                    const std::int64_t next=static_cast<std::int64_t>(sizes[i-1])+static_cast<std::int64_t>(raw)-bias;
                    if(next<0)return "WebM lacing invalid";
                    sizes[i]=static_cast<std::size_t>(next);
                }
            }
            std::size_t used=0;for(std::size_t i=0;i+1<frames;++i)used+=sizes[i];
            if(lacing==2){if(r.left()%frames)return "WebM lacing invalid";for(auto& v:sizes)v=r.left()/frames;}
            else{if(used>r.left())return "WebM lacing invalid";sizes[frames-1]=r.left()-used;}
        } else sizes.assign(1,r.left());
        const std::int64_t time=cluster+relative;
        const std::uint32_t each=static_cast<std::uint32_t>(duration?duration/frames:meta.defaultDuration?meta.defaultDuration/scale:0);
        std::size_t offset=static_cast<std::size_t>(b+r.at-data);
        for(std::size_t i=0;i<frames;++i) {
            if(!sizes[i])continue;
            if(track->samples.size()>=maxMp4Samples)return "WebM ad has too many frames";
            if(sizes[i]>size-offset)return "WebM frame outside the file";
            Mp4Sample s;s.offset=offset;s.size=static_cast<std::uint32_t>(sizes[i]);
            s.dts=s.pts=time+static_cast<std::int64_t>(i)*each;s.duration=each;s.key=key&&i==0;
            if(track==&tracks.audio)s.key=true;
            track->samples.push_back(s);track->present=true;offset+=sizes[i];
        }
        return nullptr;
    };
    while(seg.element(id,body,length,unknown)) {
        const std::uint8_t* b=data+segment+body;
        if(id==idInfo) {
            Ebml r{b,length};std::uint32_t cid;std::size_t cb,cl;bool cu;
            while(r.element(cid,cb,cl,cu)){if(cid==idScale){scale=ebmlUnsigned(b+cb,cl);if(!scale)scale=1000000;}r.at=cb+cl;}
        } else if(id==idTracks) {
            Ebml r{b,length};std::uint32_t cid;std::size_t cb,cl;bool cu;
            while(r.element(cid,cb,cl,cu)) {
                if(cid==idEntry) {
                    WebmTrack t;Mp4Track info;std::uint64_t type=0;bool encoded=false;std::string codec;
                    Ebml e{b+cb,cl};std::uint32_t eid;std::size_t eb,el;bool eu;
                    const std::uint8_t* base=b+cb;
                    while(e.element(eid,eb,el,eu)) {
                        const std::uint8_t* v=base+eb;
                        if(eid==idNumber)t.number=ebmlUnsigned(v,el);
                        else if(eid==idType)type=ebmlUnsigned(v,el);
                        else if(eid==idCodec)codec.assign(reinterpret_cast<const char*>(v),el);
                        else if(eid==idPrivate&&el<=65536)info.config.assign(v,v+el);
                        else if(eid==idDefaultDuration)t.defaultDuration=ebmlUnsigned(v,el);
                        else if(eid==idEncodings)encoded=true;
                        else if(eid==idVideo||eid==idAudio) {
                            Ebml d{v,el};std::uint32_t did;std::size_t db,dl;bool du;
                            while(d.element(did,db,dl,du)) {
                                if(did==idWidth)info.width=static_cast<unsigned>(ebmlUnsigned(v+db,dl));
                                if(did==idHeight)info.height=static_cast<unsigned>(ebmlUnsigned(v+db,dl));
                                if(did==idRate)info.sampleRate=static_cast<unsigned>(ebmlFloat(v+db,dl));
                                if(did==idChannels)info.channels=static_cast<unsigned>(ebmlUnsigned(v+db,dl));
                                d.at=db+dl;
                            }
                        }
                        e.at=eb+el;
                    }
                    while(!codec.empty()&&!codec.back())codec.pop_back();
                    Codec c=Codec::none;
                    if(codec=="V_VP8")c=Codec::vp8;else if(codec=="V_VP9")c=Codec::vp9;
                    else if(codec=="V_MPEG4/ISO/AVC")c=Codec::h264;else if(codec=="V_MPEGH/ISO/HEVC")c=Codec::hevc;
                    else if(codec=="A_OPUS")c=Codec::opus;else if(codec=="A_VORBIS")c=Codec::vorbis;else if(codec.rfind("A_AAC",0)==0)c=Codec::aac;
                    if((c==Codec::h264||c==Codec::hevc||c==Codec::vorbis||c==Codec::aac)&&info.config.empty())c=Codec::none;
                    if(c==Codec::vp8||c==Codec::vp9)info.config.clear();
                    if(c==Codec::opus&&!info.sampleRate)info.sampleRate=48000;
                    t.codec=encoded?Codec::none:c;
                    const bool isVideo=type==1&&(c==Codec::vp8||c==Codec::vp9||c==Codec::h264||c==Codec::hevc);
                    const bool isAudio=type==2&&(c==Codec::opus||c==Codec::vorbis||c==Codec::aac);
                    if(t.codec!=Codec::none&&isVideo&&video.codec==Codec::none) {
                        video=t;tracks.video.codec=c;tracks.video.config=info.config;tracks.video.width=info.width;tracks.video.height=info.height;
                    } else if(t.codec!=Codec::none&&isAudio&&audio.codec==Codec::none) {
                        audio=t;tracks.audio.codec=c;tracks.audio.config=info.config;tracks.audio.sampleRate=info.sampleRate;tracks.audio.channels=info.channels?info.channels:2;
                    }
                }
                r.at=cb+cl;
            }
        } else if(id==idCluster) {
            cluster=0;
            Ebml r{b,length};std::uint32_t cid;std::size_t cb,cl;bool cu;
            std::size_t end=length;
            for(;;) {
                const std::size_t header=r.at;
                if(!r.element(cid,cb,cl,cu))break;
                // An unknown-size cluster ends where the next segment-level element starts.
                if(unknown&&segmentLevel(cid)){end=header;break;}
                const std::uint8_t* v=b+cb;
                if(cid==idTime)cluster=static_cast<std::int64_t>(ebmlUnsigned(v,cl));
                else if(cid==idSimple){if(const char* error=block(v,cl,true,0,false))return error;}
                else if(cid==idGroup) {
                    Ebml g{v,cl};std::uint32_t gid;std::size_t gb,gl;bool gu;
                    const std::uint8_t* blk=nullptr;std::size_t blkLength=0;std::uint64_t duration=0;bool references=false;
                    while(g.element(gid,gb,gl,gu)) {
                        if(gid==idBlock){blk=v+gb;blkLength=gl;}
                        else if(gid==idBlockDuration)duration=ebmlUnsigned(v+gb,gl);
                        else if(gid==idReference)references=true;
                        g.at=gb+gl;
                    }
                    if(blk)if(const char* error=block(blk,blkLength,false,duration,references))return error;
                }
                r.at=cb+cl;
            }
            length=end;
        }
        if(!seg.ok)break;
        seg.at=body+length;
    }
    // Ticks of TimestampScale nanoseconds.
    const std::uint64_t ticks=1000000000ull/scale;
    for(Mp4Track* t:{&tracks.video,&tracks.audio}) {
        if(!t->present){t->codec=Codec::none;continue;}
        t->timescale=static_cast<std::uint32_t>(ticks?ticks:1000);
        auto& s=t->samples;
        for(std::size_t i=0;i+1<s.size();++i)if(!s[i].duration&&s[i+1].dts>s[i].dts)s[i].duration=static_cast<std::uint32_t>(s[i+1].dts-s[i].dts);
        if(!s.empty()&&!s.back().duration)s.back().duration=s.size()>=2?s[s.size()-2].duration:1;
        finishTrack(*t);
    }
    if(!tracks.video.present&&!tracks.audio.present)return "WebM ad has no supported track";
    return nullptr;
}
}

namespace opennow::ad {
namespace {
// Minimal XML for VAST: elements by name, their attributes and their text (CDATA kept as is,
// entities decoded, surrounding blanks trimmed). Comments and other markup are skipped over.
struct XmlElement {std::size_t open=0,bodyStart=0,bodyEnd=0,end=0;std::string attributes;};
bool nameAt(const std::string& xml,std::size_t at,const char* name) {
    const std::size_t n=std::strlen(name);
    if(xml.compare(at,n,name))return false;
    const char next=at+n<xml.size()?xml[at+n]:0;
    return next==' '||next=='>'||next=='/'||next=='\t'||next=='\r'||next=='\n';
}
// The next <name ...> between from and limit, and its matching </name> (same-name nesting counted).
bool findElement(const std::string& xml,const char* name,std::size_t from,std::size_t limit,XmlElement& out) {
    std::size_t at=from;
    while(at<limit) {
        at=xml.find('<',at);
        if(at==std::string::npos||at>=limit)return false;
        if(!xml.compare(at,4,"<!--")){const std::size_t end=xml.find("-->",at+4);if(end==std::string::npos)return false;at=end+3;continue;}
        if(!xml.compare(at,9,"<![CDATA[")){const std::size_t end=xml.find("]]>",at+9);if(end==std::string::npos)return false;at=end+3;continue;}
        if(!nameAt(xml,at+1,name)){++at;continue;}
        const std::size_t close=xml.find('>',at);
        if(close==std::string::npos||close>=limit)return false;
        out.open=at;out.attributes=xml.substr(at+1+std::strlen(name),close-at-1-std::strlen(name));
        if(close>at&&xml[close-1]=='/'){out.bodyStart=out.bodyEnd=close+1;out.end=close+1;return true;}
        out.bodyStart=close+1;
        int depth=1;std::size_t scan=close+1;
        while(scan<limit) {
            scan=xml.find('<',scan);
            if(scan==std::string::npos||scan>=limit)return false;
            if(!xml.compare(scan,9,"<![CDATA[")){const std::size_t end=xml.find("]]>",scan+9);if(end==std::string::npos)return false;scan=end+3;continue;}
            if(xml[scan+1]=='/'&&nameAt(xml,scan+2,name)) {
                if(!--depth){out.bodyEnd=scan;const std::size_t gt=xml.find('>',scan);out.end=gt==std::string::npos?limit:gt+1;return true;}
            } else if(nameAt(xml,scan+1,name)) {
                const std::size_t gt=xml.find('>',scan);
                if(gt!=std::string::npos&&xml[gt-1]!='/')++depth;
            }
            ++scan;
        }
        return false;
    }
    return false;
}
std::string decodeEntities(std::string text) {
    std::string out;out.reserve(text.size());
    for(std::size_t i=0;i<text.size();++i) {
        if(text[i]!='&'){out+=text[i];continue;}
        static const struct {const char* name;char c;} entities[]={{"&amp;",'&'},{"&lt;",'<'},{"&gt;",'>'},{"&quot;",'"'},{"&apos;",'\''}};
        bool done=false;
        for(const auto& e:entities)if(!text.compare(i,std::strlen(e.name),e.name)){out+=e.c;i+=std::strlen(e.name)-1;done=true;break;}
        if(!done)out+='&';
    }
    return out;
}
std::string elementText(const std::string& xml,const XmlElement& e) {
    std::string body=xml.substr(e.bodyStart,e.bodyEnd-e.bodyStart);
    std::string text;
    std::size_t at=0;
    while(at<body.size()) {
        const std::size_t cdata=body.find("<![CDATA[",at);
        if(cdata==std::string::npos){text+=decodeEntities(body.substr(at));break;}
        text+=decodeEntities(body.substr(at,cdata-at));
        const std::size_t end=body.find("]]>",cdata+9);
        if(end==std::string::npos)break;
        text+=body.substr(cdata+9,end-cdata-9);at=end+3;
    }
    const std::size_t first=text.find_first_not_of(" \t\r\n");
    if(first==std::string::npos)return {};
    return text.substr(first,text.find_last_not_of(" \t\r\n")-first+1);
}
std::string xmlAttribute(const std::string& attributes,const char* name) {
    const std::size_t n=std::strlen(name);
    std::size_t at=0;
    while((at=attributes.find(name,at))!=std::string::npos) {
        const bool start=at==0||attributes[at-1]==' '||attributes[at-1]=='\t'||attributes[at-1]=='\n'||attributes[at-1]=='\r';
        std::size_t eq=at+n;while(eq<attributes.size()&&attributes[eq]==' ')++eq;
        if(start&&eq<attributes.size()&&attributes[eq]=='=') {
            std::size_t q=eq+1;while(q<attributes.size()&&attributes[q]==' ')++q;
            if(q<attributes.size()&&(attributes[q]=='"'||attributes[q]=='\'')) {
                const std::size_t end=attributes.find(attributes[q],q+1);
                if(end!=std::string::npos)return decodeEntities(attributes.substr(q+1,end-q-1));
            }
        }
        at+=n;
    }
    return {};
}
bool lowerContains(const std::string& text,const char* word) {
    std::string lower=text;for(auto& c:lower)if(c>='A'&&c<='Z')c=static_cast<char>(c+32);
    return lower.find(word)!=std::string::npos;
}
}

const char* parseVast(const std::string& xml,const std::string& url,VastAd& out) {
    out=VastAd{};
    XmlElement vast,ad,kind,e;
    if(!findElement(xml,"VAST",0,xml.size(),vast))return "VAST root missing";
    if(!findElement(xml,"Ad",vast.bodyStart,vast.bodyEnd,ad))return "VAST has no ad";
    const bool wrapper=findElement(xml,"Wrapper",ad.bodyStart,ad.bodyEnd,kind);
    if(!wrapper&&!findElement(xml,"InLine",ad.bodyStart,ad.bodyEnd,kind))return "VAST ad is neither InLine nor Wrapper";
    const auto addTracker=[&](std::vector<std::string>& list,const std::string& text) {
        std::string resolved;
        if(list.size()<maxVastTrackers&&resolveUrl(url,text,resolved))list.push_back(resolved);
    };
    for(std::size_t at=kind.bodyStart;findElement(xml,"Impression",at,kind.bodyEnd,e);at=e.end)addTracker(out.start,elementText(xml,e));
    for(std::size_t at=kind.bodyStart;findElement(xml,"Tracking",at,kind.bodyEnd,e);at=e.end) {
        const std::string event=xmlAttribute(e.attributes,"event");
        if(event=="start")addTracker(out.start,elementText(xml,e));
        else if(event=="complete")addTracker(out.complete,elementText(xml,e));
    }
    if(wrapper) {
        if(!findElement(xml,"VASTAdTagURI",kind.bodyStart,kind.bodyEnd,e)||!resolveUrl(url,elementText(xml,e),out.wrapper))return "VAST wrapper has no usable URL";
        return nullptr;
    }
    // The video files, ranked like CloudMatch's: MP4 (720p first), unknown, HLS, WebM; never VPAID,
    // Flash, JavaScript or images.
    struct Candidate {std::string url;int score;};
    std::vector<Candidate> files;
    for(std::size_t at=kind.bodyStart;findElement(xml,"MediaFile",at,kind.bodyEnd,e);at=e.end) {
        const std::string type=xmlAttribute(e.attributes,"type"),api=xmlAttribute(e.attributes,"apiFramework");
        if(!api.empty()||lowerContains(type,"javascript")||lowerContains(type,"flash")||lowerContains(type,"image/"))continue;
        Candidate c;
        if(!resolveUrl(url,elementText(xml,e),c.url))continue;
        const unsigned height=static_cast<unsigned>(number(xmlAttribute(e.attributes,"height")));
        if(lowerContains(type,"mp4"))c.score=height==720?500:height&&height<=1080?450:400;
        else if(lowerContains(type,"mpegurl"))c.score=200;
        else if(lowerContains(type,"webm"))c.score=150;
        else c.score=300;
        files.push_back(c);
    }
    std::stable_sort(files.begin(),files.end(),[](const Candidate& a,const Candidate& b){return a.score>b.score;});
    for(const auto& f:files)if(out.media.size()<maxVastMedia)out.media.push_back(f.url);
    if(out.media.empty())return "VAST ad has no video file this player can play";
    return nullptr;
}

std::string vastTrackerUrl(const std::string& tracker,unsigned random,long long unixSeconds) {
    std::string out=tracker;
    char digits[9];std::snprintf(digits,sizeof(digits),"%08u",random%100000000u);
    char stamp[32];
    {
        // ISO 8601 UTC without the C library's time zone state.
        long long days=unixSeconds/86400,rest=unixSeconds%86400;
        if(rest<0){rest+=86400;--days;}
        // Civil date from days since 1970-01-01 (Howard Hinnant's algorithm).
        days+=719468;const long long era=(days>=0?days:days-146096)/146097;const long long doe=days-era*146097;
        const long long yoe=(doe-doe/1460+doe/36524-doe/146096)/365;const long long doy=doe-(365*yoe+yoe/4-yoe/100);
        const long long mp=(5*doy+2)/153;const long long day=doy-(153*mp+2)/5+1;const long long month=mp<10?mp+3:mp-9;
        const long long year=yoe+era*400+(month<=2);
        std::snprintf(stamp,sizeof(stamp),"%04lld-%02lld-%02lldT%02lld%%3A%02lld%%3A%02lldZ",year,month,day,rest/3600,(rest/60)%60,rest%60);
    }
    for(const auto& [macro,value]:{std::pair<const char*,const char*>{"[CACHEBUSTING]",digits},{"%%CACHEBUSTING%%",digits},{"[TIMESTAMP]",stamp}}) {
        std::size_t at;
        while((at=out.find(macro))!=std::string::npos)out.replace(at,std::strlen(macro),value);
    }
    return out;
}
}
