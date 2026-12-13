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
    std::size_t start=0; // offset of the box header in its reader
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
    box.body=r.p+r.at;box.size=static_cast<std::size_t>(length-header);box.start=start;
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
    const bool avc=entry.type==tag("avc1")||entry.type==tag("avc3");
    const bool hevc=entry.type==tag("hvc1")||entry.type==tag("hev1");
    const bool vp=entry.type==tag("vp08")||entry.type==tag("vp09");
    if(avc||hevc||vp) {
        e.skip(24);track.width=e.u16();track.height=e.u16();e.skip(50);
        if(!e.ok)return Kind::none;
        if(vp){track.codec=entry.type==tag("vp08")?Codec::vp8:Codec::vp9;return Kind::video;}
        Box record;
        if(!child(entry.body+e.at,e.left(),avc?tag("avcC"):tag("hvcC"),record)||record.size<7||record.size>8192)return Kind::none;
        track.config.assign(record.body,record.body+record.size);
        track.codec=avc?Codec::h264:Codec::hevc;
        return Kind::video;
    }
    if(entry.type==tag("Opus")) {
        e.skip(8);e.skip(8);track.channels=e.u16();e.skip(6);e.u32();track.sampleRate=48000;
        Box dops;
        if(!e.ok||!child(entry.body+e.at,e.left(),tag("dOps"),dops)||dops.size<11)return Kind::none;
        // dOps (big-endian) to the OpusHead the decoder reads (little-endian).
        Reader d{dops.body,dops.size};d.skip(1);
        const auto channels=d.u8();const auto preSkip=d.u16();const auto rate=d.u32();const auto gain=d.u16();const auto family=d.u8();
        if(!d.ok||!channels)return Kind::none;
        track.config={'O','p','u','s','H','e','a','d',1,channels,static_cast<std::uint8_t>(preSkip),static_cast<std::uint8_t>(preSkip>>8),
                      static_cast<std::uint8_t>(rate),static_cast<std::uint8_t>(rate>>8),static_cast<std::uint8_t>(rate>>16),static_cast<std::uint8_t>(rate>>24),
                      static_cast<std::uint8_t>(gain),static_cast<std::uint8_t>(gain>>8),family};
        if(family) {
            if(d.left()<2u+channels)return Kind::none;
            track.config.insert(track.config.end(),d.p+d.at,d.p+d.at+2+channels);
        }
        track.channels=channels;track.codec=Codec::opus;
        return Kind::audio;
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
        track.codec=Codec::aac;
        return Kind::audio;
    }
    return Kind::none;
}
// fragmented: the moov tables may be empty or missing (the samples are in the fragments).
const char* sampleTable(const Box& stbl,Mp4Track& track,std::size_t fileSize,bool fragmented) noexcept {
    Box stsz,stsc,stco,stts,ctts,stss;
    if(fragmented) {
        if(!child(stbl.body,stbl.size,tag("stsz"),stsz))return nullptr;
        Reader sizes{stsz.body,stsz.size};sizes.skip(8);
        if(!sizes.ok||sizes.u32()==0)return nullptr;
    }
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
        for(std::uint32_t i=0;i<run&&index<count;++i){samples[index].dts=samples[index].pts=dts;samples[index].duration=delta;dts+=delta;++index;}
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
    return nullptr;
}
struct TrackDefaults {std::uint32_t duration=0,size=0,flags=0;};
const char* track(const Box& trak,Mp4& out,std::size_t fileSize,bool fragmented) noexcept {
    Box mdia,mdhd,hdlr,minf,stbl,stsd,tkhd;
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
    if(child(trak.body,trak.size,tag("tkhd"),tkhd)) {
        Reader t{tkhd.body,tkhd.size};const auto v=t.u8();t.skip(3);t.skip(v==1?16:8);candidate.id=t.u32();
    }
    if(const char* error=sampleTable(stbl,candidate,fileSize,fragmented))return error;
    candidate.present=true;target=static_cast<Mp4Track&&>(candidate);
    return nullptr;
}
// One track fragment: its samples are appended to the track it names. moofStart is where its
// moof box begins (the default data base); dataEnd carries the end of the previous traf's data.
const char* fragment(const Box& traf,std::size_t moofStart,std::size_t fileSize,Mp4& out,
                     const TrackDefaults (&defaults)[2],std::int64_t (&nextDts)[2],std::size_t& dataEnd) noexcept {
    Box tfhd;
    if(!child(traf.body,traf.size,tag("tfhd"),tfhd))return "MP4 fragment header missing";
    Reader h{tfhd.body,tfhd.size};
    const auto flags=h.u32()&0xffffff;const auto id=h.u32();
    Mp4Track* target=nullptr;int which=0;
    if(out.video.present&&out.video.id==id){target=&out.video;which=0;}
    else if(out.audio.present&&out.audio.id==id){target=&out.audio;which=1;}
    if(!target)return nullptr; // a track this player does not use
    std::uint64_t base=(flags&0x20000)?moofStart:dataEnd;
    if(flags&0x01)base=h.u64();
    if(flags&0x02)h.skip(4);
    TrackDefaults d=defaults[which];
    if(flags&0x08)d.duration=h.u32();
    if(flags&0x10)d.size=h.u32();
    if(flags&0x20)d.flags=h.u32();
    if(!h.ok)return "MP4 fragment header truncated";
    Box tfdt;
    if(child(traf.body,traf.size,tag("tfdt"),tfdt)) {
        Reader t{tfdt.body,tfdt.size};const auto v=t.u8();t.skip(3);
        const std::uint64_t time=v==1?t.u64():t.u32();
        if(!t.ok||time>(1ull<<62))return "MP4 fragment time invalid";
        nextDts[which]=static_cast<std::int64_t>(time);
    }
    Reader runs{traf.body,traf.size};Box run;
    std::uint64_t offset=base;
    while(next(runs,run)) {
        if(run.type!=tag("trun"))continue;
        Reader r{run.body,run.size};
        const auto version=r.u8();const auto f=r.u24();const auto count=r.u32();
        if(f&0x01)offset=base+static_cast<std::int64_t>(static_cast<std::int32_t>(r.u32()));
        std::uint32_t firstFlags=d.flags;const bool hasFirst=f&0x04;
        if(hasFirst)firstFlags=r.u32();
        const unsigned fields=((f&0x100)?1:0)+((f&0x200)?1:0)+((f&0x400)?1:0)+((f&0x800)?1:0);
        if(!r.ok||count>maxMp4Samples||target->samples.size()+count>maxMp4Samples||r.left()/4/(fields?fields:1)<(fields?count:0))return "MP4 fragment samples truncated";
        for(std::uint32_t i=0;i<count;++i) {
            Mp4Sample sample;
            sample.duration=(f&0x100)?r.u32():d.duration;
            sample.size=(f&0x200)?r.u32():d.size;
            const std::uint32_t sampleFlags=(f&0x400)?r.u32():(i==0&&hasFirst?firstFlags:d.flags);
            std::int64_t shift=0;
            if(f&0x800){const auto raw=r.u32();shift=version?static_cast<std::int32_t>(raw):static_cast<std::int64_t>(raw);}
            if(!sample.size||offset>fileSize||sample.size>fileSize-offset)return "MP4 fragment sample outside the file";
            sample.offset=offset;offset+=sample.size;
            sample.dts=nextDts[which];sample.pts=sample.dts+shift;nextDts[which]+=sample.duration;
            sample.key=!(sampleFlags&0x10000);
            target->samples.push_back(sample);
        }
        if(!r.ok)return "MP4 fragment samples truncated";
    }
    dataEnd=static_cast<std::size_t>(std::min<std::uint64_t>(offset,fileSize));
    return nullptr;
}
}

void finishTrack(Mp4Track& track) noexcept {
    if(track.samples.empty()){track.firstPts=track.endPts=0;return;}
    // The end is the latest presentation time plus that sample's own duration.
    track.firstPts=track.samples[0].pts;std::int64_t end=track.samples[0].pts+track.samples[0].duration;
    for(const auto& sample:track.samples){track.firstPts=std::min(track.firstPts,sample.pts);end=std::max(end,sample.pts+sample.duration);}
    track.endPts=end;
}

const char* parseMp4(const std::uint8_t* data,std::size_t size,Mp4& out) noexcept {
    out=Mp4{};
    if(!data||size<16)return "Ad file is empty";
    Reader top{data,size};Box box,moov;bool found=false,fragmented=false;
    while(next(top,box)) {
        if(box.type==tag("moov")){if(!found)moov=box;found=true;}
        else if(box.type==tag("moof"))fragmented=true;
    }
    if(!found)return "Ad file is not an MP4";
    Reader children{moov.body,moov.size};
    while(next(children,box)) {
        if(box.type!=tag("trak"))continue;
        if(const char* error=track(box,out,size,fragmented))return error;
    }
    if(!out.video.present&&!out.audio.present)return "Ad has no supported video or sound track";
    if(fragmented) {
        // Sample defaults per track (mvex/trex), then every moof in file order.
        TrackDefaults defaults[2];
        Box mvex,trex;
        if(child(moov.body,moov.size,tag("mvex"),mvex)) {
            Reader m{mvex.body,mvex.size};
            while(next(m,trex)) {
                if(trex.type!=tag("trex"))continue;
                Reader t{trex.body,trex.size};t.skip(4);const auto id=t.u32();t.skip(4);
                TrackDefaults d;d.duration=t.u32();d.size=t.u32();d.flags=t.u32();
                if(!t.ok)continue;
                if(out.video.present&&out.video.id==id)defaults[0]=d;
                if(out.audio.present&&out.audio.id==id)defaults[1]=d;
            }
        }
        // Fragments continue after the samples moov lists, if any.
        std::int64_t nextDts[2]={0,0};
        const Mp4Track* tracks[2]={&out.video,&out.audio};
        for(int i=0;i<2;++i)if(!tracks[i]->samples.empty()){const auto& last=tracks[i]->samples.back();nextDts[i]=last.dts+last.duration;}
        Reader all{data,size};
        while(next(all,box)) {
            if(box.type!=tag("moof"))continue;
            const std::size_t moofStart=box.start;
            std::size_t dataEnd=moofStart;
            Reader trafs{box.body,box.size};Box traf;
            while(next(trafs,traf)) {
                if(traf.type!=tag("traf"))continue;
                if(const char* error=fragment(traf,moofStart,size,out,defaults,nextDts,dataEnd))return error;
            }
        }
    }
    for(Mp4Track* t:{&out.video,&out.audio}) {
        if(t->present&&t->samples.empty())*t=Mp4Track{};
        if(t->present)finishTrack(*t);
    }
    if(!out.video.present&&!out.audio.present)return "Ad has no supported samples";
    return nullptr;
}
}
