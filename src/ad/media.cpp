// SPDX-License-Identifier: GPL-3.0-or-later
#include "media.hpp"
#include <algorithm>
#include <cstring>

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
// Every codec of a CODECS list is one the player decodes (H.264, AAC); an empty list says nothing.
bool playableCodecs(const std::string& codecs) {
    std::size_t at=0;
    while(at<codecs.size()) {
        std::size_t end=codecs.find(',',at);if(end==std::string::npos)end=codecs.size();
        std::string codec=codecs.substr(at,end-at);
        while(!codec.empty()&&codec.front()==' ')codec.erase(0,1);
        if(!codec.empty()&&!iequalsPrefix(codec.c_str(),"avc1")&&!iequalsPrefix(codec.c_str(),"avc3")&&!iequalsPrefix(codec.c_str(),"mp4a.40"))return false;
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
    if(isBox(data))return Container::mp4;
    if(data[0]==0x47&&(size<188*2||data[188]==0x47))return Container::ts;
    if(be32(data)==0x1a45dfa3)return Container::webm;
    return Container::unknown;
}
const char* containerName(Container c) noexcept {
    switch(c){case Container::mp4:return "mp4";case Container::hls:return "hls";case Container::ts:return "ts";case Container::webm:return "webm";default:return "unknown";}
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
            } else if(startsWith(line,"#EXT-X-KEY:")) {
                const std::string method=attribute(line.substr(11),"METHOD");
                if(!method.empty()&&method!="NONE")out.encrypted=true;
            } else if(startsWith(line,"#EXT-X-MAP:")) {
                const std::string list=line.substr(11);
                if(!resolveUrl(url,attribute(list,"URI"),out.init.url))return "HLS init segment URL refused";
                const std::string range=attribute(list,"BYTERANGE");
                if(!range.empty())out.init.range=byteRange(range,HlsRange{});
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
        if(out.segments.size()>=maxHlsSegments)return "HLS playlist has too many segments";
        out.segments.push_back(part);
    }
    if(out.master) {
        if(variants.empty())return "HLS has no H.264/AAC variant";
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
    if(out.encrypted)return "HLS ad is encrypted";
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
bool hasIdr(const std::uint8_t* p,std::size_t n) {
    for(std::size_t i=0;i+3<n;++i)
        if(p[i]==0&&p[i+1]==0&&p[i+2]==1&&(p[i+3]&0x1f)==5)return true;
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
        Mp4Sample s;s.offset=out.size();s.size=static_cast<std::uint32_t>(n);s.pts=pts;s.dts=dts;s.key=hasIdr(p,n);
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
                track.present=true;track.timescale=90000;track.sampleRate=adtsRates[rateIndex];track.channels=channels;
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
            if(pid==0&&section[0]==0) {
                for(std::size_t i=8;i+4<=3+sectionLength-4;i+=4) {
                    const unsigned program=(section[i]<<8)|section[i+1];
                    if(program){pmtPid=((section[i+2]&0x1f)<<8)|section[i+3];break;}
                }
            } else if(pid==pmtPid&&section[0]==2) {
                const std::size_t infoLength=((section[10]&0xf)<<8)|section[11];
                std::size_t i=12+infoLength;
                const std::size_t end=3+sectionLength>=4?3+sectionLength-4:0;
                while(i+5<=end) {
                    const unsigned type=section[i];const int es=((section[i+1]&0x1f)<<8)|section[i+2];
                    const std::size_t esInfo=((section[i+3]&0xf)<<8)|section[i+4];
                    if(type==0x1b&&videoPid<0)videoPid=es;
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
    if(videoPid<0&&audioPid<0)return "TS ad has no H.264 or AAC stream";
    if(tracks.video.present) {
        tracks.video.timescale=90000;
        // Decode order is file order; durations from the decode timestamps.
        finishDurations(tracks.video,3003);finishTrack(tracks.video);
    }
    if(tracks.audio.present){finishDurations(tracks.audio,static_cast<std::uint32_t>(1024ll*90000/tracks.audio.sampleRate));finishTrack(tracks.audio);}
    if(!tracks.video.present&&!tracks.audio.present)return "TS ad has no H.264 or AAC samples";
    return nullptr;
}
}
