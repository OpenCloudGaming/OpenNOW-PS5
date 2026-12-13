// SPDX-License-Identifier: GPL-3.0-or-later
#include "mp4.hpp"
#include <algorithm>
#include <cstring>

namespace opennow::ad {
namespace {
struct Reader {
    const std::uint8_t* p;
    std::size_t size,at=0;
    bool ok=true;
    bool need(std::size_t n) noexcept {if(!ok||n>size-at){ok=false;return false;}return true;}
    std::uint8_t u8() noexcept {return need(1)?p[at++]:0;}
    std::uint32_t u16() noexcept {if(!need(2))return 0;const std::uint32_t v=(p[at]<<8)|p[at+1];at+=2;return v;}
    std::uint32_t u24() noexcept {if(!need(3))return 0;const std::uint32_t v=(p[at]<<16)|(p[at+1]<<8)|p[at+2];at+=3;return v;}
    std::uint32_t u32() noexcept {
        if(!need(4))return 0;
        const std::uint32_t v=(std::uint32_t(p[at])<<24)|(std::uint32_t(p[at+1])<<16)|(std::uint32_t(p[at+2])<<8)|p[at+3];at+=4;return v;
    }
    std::uint64_t u64() noexcept {const std::uint64_t high=u32();return (high<<32)|u32();}
    void skip(std::size_t n) noexcept {if(need(n))at+=n;}
    std::size_t left() const noexcept {return ok?size-at:0;}
};
struct Box {
    std::uint32_t type=0;
    const std::uint8_t* body=nullptr;
    std::size_t size=0;
};
constexpr std::uint32_t tag(const char (&s)[5]) noexcept {
    return (std::uint32_t(std::uint8_t(s[0]))<<24)|(std::uint32_t(std::uint8_t(s[1]))<<16)|(std::uint32_t(std::uint8_t(s[2]))<<8)|std::uint8_t(s[3]);
}
// Reads the next child box. False at the end or on a malformed header.
bool next(Reader& r,Box& box) noexcept {
    if(r.left()<8)return false;
    const std::size_t start=r.at;
    std::uint64_t length=r.u32();
    box.type=r.u32();
    if(length==1){if(r.left()<8)return false;length=r.u64();}
    else if(length==0)length=r.size-start;
    const std::size_t header=r.at-start;
    if(length<header||length>r.size-start){r.ok=false;return false;}
    box.body=r.p+r.at;box.size=static_cast<std::size_t>(length-header);
    r.at=start+static_cast<std::size_t>(length);
    return true;
}
bool child(const std::uint8_t* body,std::size_t size,std::uint32_t type,Box& out) noexcept {
    Reader r{body,size};Box box;
    while(next(r,box))if(box.type==type){out=box;return true;}
    return false;
}
// MPEG-4 descriptor length: up to four bytes of seven bits.
std::size_t descriptorLength(Reader& r) noexcept {
    std::size_t length=0;
    for(int i=0;i<4;++i){const auto b=r.u8();length=(length<<7)|(b&0x7f);if(!(b&0x80))break;}
    return length;
}
bool esdsConfig(const Box& esds,std::vector<std::uint8_t>& config) noexcept {
    Reader r{esds.body,esds.size};r.skip(4);
    if(r.u8()!=0x03)return false;
    descriptorLength(r);r.skip(2);
    const auto flags=r.u8();
    if(flags&0x80)r.skip(2);
    if(flags&0x40)r.skip(r.u8());
    if(flags&0x20)r.skip(2);
    if(r.u8()!=0x04)return false;
    descriptorLength(r);
    if(r.u8()!=0x40)return false; // MPEG-4 audio (AAC)
    r.skip(12);
    if(r.u8()!=0x05)return false;
    const auto length=descriptorLength(r);
    if(!r.ok||!length||length>64||length>r.left())return false;
    config.assign(r.p+r.at,r.p+r.at+length);
    return true;
}
enum class Kind { none, video, audio };
Kind sampleEntry(const Box& stsd,Mp4Track& track) noexcept {
    Reader r{stsd.body,stsd.size};r.skip(4);
    if(r.u32()<1)return Kind::none;
    Box entry;if(!next(r,entry))return Kind::none;
    Reader e{entry.body,entry.size};
    if(entry.type==tag("avc1")||entry.type==tag("avc3")) {
        e.skip(24);track.width=e.u16();track.height=e.u16();e.skip(50);
        if(!e.ok)return Kind::none;
        Box avcc;
        if(!child(entry.body+e.at,e.left(),tag("avcC"),avcc)||avcc.size<7||avcc.size>4096)return Kind::none;
        track.config.assign(avcc.body,avcc.body+avcc.size);
        return Kind::video;
    }
    if(entry.type==tag("mp4a")) {
        e.skip(8);const auto version=e.u16();e.skip(6);
        track.channels=e.u16();e.skip(6);track.sampleRate=e.u32()>>16;
        if(version==1)e.skip(16);else if(version==2)e.skip(36);
        if(!e.ok)return Kind::none;
        Box esds,wave;
        const bool found=child(entry.body+e.at,e.left(),tag("esds"),esds)||
            (child(entry.body+e.at,e.left(),tag("wave"),wave)&&child(wave.body,wave.size,tag("esds"),esds));
        if(!found||!esdsConfig(esds,track.config))return Kind::none;
        return Kind::audio;
    }
    return Kind::none;
}
const char* sampleTable(const Box& stbl,Mp4Track& track,std::size_t fileSize) noexcept {
    Box stsz,stsc,stco,stts,ctts,stss;
    if(!child(stbl.body,stbl.size,tag("stsz"),stsz))return "MP4 sample sizes missing";
    if(!child(stbl.body,stbl.size,tag("stsc"),stsc))return "MP4 chunk map missing";
    const bool wide=!child(stbl.body,stbl.size,tag("stco"),stco);
    if(wide&&!child(stbl.body,stbl.size,tag("co64"),stco))return "MP4 chunk offsets missing";
    if(!child(stbl.body,stbl.size,tag("stts"),stts))return "MP4 sample times missing";
    const bool hasCtts=child(stbl.body,stbl.size,tag("ctts"),ctts);
    const bool hasStss=child(stbl.body,stbl.size,tag("stss"),stss);

    Reader sizes{stsz.body,stsz.size};sizes.skip(4);
    const auto fixed=sizes.u32(),count=sizes.u32();
    if(!sizes.ok||count==0||count>maxMp4Samples)return "MP4 sample count unsupported";
    if(!fixed&&sizes.left()/4<count)return "MP4 sample sizes truncated";
    auto& samples=track.samples;samples.assign(count,Mp4Sample{});
    for(auto& sample:samples)sample.size=fixed?fixed:sizes.u32();

    Reader offsets{stco.body,stco.size};offsets.skip(4);
    const auto chunks=offsets.u32();
    if(!offsets.ok||!chunks||offsets.left()/(wide?8:4)<chunks)return "MP4 chunk offsets truncated";
    Reader map{stsc.body,stsc.size};map.skip(4);
    const auto entries=map.u32();
    if(!map.ok||!entries||map.left()/12<entries)return "MP4 chunk map truncated";
    std::uint32_t first=map.u32(),perChunk=map.u32();map.skip(4);
    std::uint32_t remaining=entries-1,nextFirst=remaining?map.u32():0xffffffffu;
    std::size_t index=0;
    for(std::uint32_t chunk=1;chunk<=chunks&&index<count;++chunk) {
        while(remaining&&chunk>=nextFirst) {
            first=nextFirst;perChunk=map.u32();map.skip(4);--remaining;nextFirst=remaining?map.u32():0xffffffffu;
        }
        (void)first;
        std::uint64_t offset=wide?offsets.u64():offsets.u32();
        if(!perChunk||perChunk>count)return "MP4 chunk map invalid";
        for(std::uint32_t i=0;i<perChunk&&index<count;++i,++index) {
            auto& sample=samples[index];
            if(sample.size==0||offset>fileSize||sample.size>fileSize-offset)return "MP4 sample outside the file";
            sample.offset=offset;offset+=sample.size;
        }
    }
    if(index!=count||!map.ok)return "MP4 chunk map does not cover every sample";

    Reader times{stts.body,stts.size};times.skip(4);
    auto runs=times.u32();std::int64_t dts=0;index=0;
    while(runs--&&times.ok&&index<count) {
        const auto run=times.u32(),delta=times.u32();
        for(std::uint32_t i=0;i<run&&index<count;++i){samples[index].dts=samples[index].pts=dts;dts+=delta;++index;}
        if(index==count)track.endPts=dts;
    }
    if(!times.ok||index!=count)return "MP4 sample times truncated";
    if(hasCtts) {
        Reader shifts{ctts.body,ctts.size};const bool signedOffsets=shifts.u8()==1;shifts.skip(3);
        auto shiftRuns=shifts.u32();index=0;
        while(shiftRuns--&&shifts.ok&&index<count) {
            const auto run=shifts.u32(),raw=shifts.u32();
            const std::int64_t offset=signedOffsets?static_cast<std::int32_t>(raw):static_cast<std::int64_t>(raw);
            for(std::uint32_t i=0;i<run&&index<count;++i)samples[index++].pts+=offset;
        }
        if(!shifts.ok)return "MP4 composition offsets truncated";
    }
    if(hasStss) {
        Reader keys{stss.body,stss.size};keys.skip(4);
        auto n=keys.u32();
        while(n--&&keys.ok){const auto k=keys.u32();if(k>=1&&k<=count)samples[k-1].key=true;}
        if(!keys.ok)return "MP4 sync samples truncated";
    } else for(auto& sample:samples)sample.key=true;
    track.firstPts=samples[0].pts;std::int64_t end=samples[0].pts;
    for(const auto& sample:samples){track.firstPts=std::min(track.firstPts,sample.pts);end=std::max(end,sample.pts);}
    // The end is the last presentation time plus one frame duration (the last stts delta).
    if(count>1)end+=samples[count-1].dts-samples[count-2].dts;
    track.endPts=std::max(track.endPts,end);
    return nullptr;
}
const char* track(const Box& trak,Mp4& out,std::size_t fileSize) noexcept {
    Box mdia,mdhd,hdlr,minf,stbl,stsd;
    if(!child(trak.body,trak.size,tag("mdia"),mdia))return nullptr;
    if(!child(mdia.body,mdia.size,tag("mdhd"),mdhd)||!child(mdia.body,mdia.size,tag("hdlr"),hdlr))return nullptr;
    Reader handler{hdlr.body,hdlr.size};handler.skip(8);
    const auto type=handler.u32();
    if(type!=tag("vide")&&type!=tag("soun"))return nullptr;
    Mp4Track& target=type==tag("vide")?out.video:out.audio;
    if(target.present)return nullptr; // first track of each kind only
    if(!child(mdia.body,mdia.size,tag("minf"),minf)||!child(minf.body,minf.size,tag("stbl"),stbl)||
       !child(stbl.body,stbl.size,tag("stsd"),stsd))return nullptr;
    Mp4Track candidate;
    Reader header{mdhd.body,mdhd.size};const auto version=header.u8();header.skip(3);
    header.skip(version==1?16:8);candidate.timescale=header.u32();
    if(!header.ok||!candidate.timescale)return "MP4 track timescale missing";
    const Kind kind=sampleEntry(stsd,candidate);
    if(kind==Kind::none||(kind==Kind::video)!=(type==tag("vide")))return nullptr; // unsupported codec: ignore the track
    if(const char* error=sampleTable(stbl,candidate,fileSize))return error;
    candidate.present=true;target=static_cast<Mp4Track&&>(candidate);
    return nullptr;
}
}

const char* parseMp4(const std::uint8_t* data,std::size_t size,Mp4& out) noexcept {
    out=Mp4{};
    if(!data||size<16)return "Ad file is empty";
    Reader top{data,size};Box box,moov;bool found=false,fragmented=false;
    while(next(top,box)) {
        if(box.type==tag("moov")){moov=box;found=true;}
        else if(box.type==tag("moof"))fragmented=true;
    }
    if(!found)return fragmented?"Fragmented MP4 ads are not supported":"Ad file is not an MP4";
    Reader children{moov.body,moov.size};
    while(next(children,box)) {
        if(box.type!=tag("trak"))continue;
        if(const char* error=track(box,out,size))return fragmented?"Fragmented MP4 ads are not supported":error;
    }
    if(!out.video.present&&!out.audio.present)return fragmented?"Fragmented MP4 ads are not supported":"Ad has no H.264 or AAC track";
    return nullptr;
}
}
