// SPDX-License-Identifier: GPL-3.0-or-later
#include "ad/mp4.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>
using namespace opennow::ad;
using Bytes=std::vector<std::uint8_t>;
namespace {
void u8(Bytes& b,unsigned v){b.push_back(static_cast<std::uint8_t>(v));}
void u16(Bytes& b,unsigned v){u8(b,v>>8);u8(b,v);}
void u32(Bytes& b,std::uint32_t v){u16(b,v>>16);u16(b,v&0xffff);}
void raw(Bytes& b,const Bytes& v){b.insert(b.end(),v.begin(),v.end());}
void zeros(Bytes& b,std::size_t n){b.insert(b.end(),n,0);}
Bytes box(const char* type,std::initializer_list<Bytes> parts){
    Bytes body;for(const auto& part:parts)raw(body,part);
    Bytes out;u32(out,static_cast<std::uint32_t>(body.size()+8));out.insert(out.end(),type,type+4);raw(out,body);return out;
}
Bytes full(unsigned version=0){Bytes b;u8(b,version);u8(b,0);u16(b,0);return b;}
Bytes words(std::initializer_list<std::uint32_t> values){Bytes b;for(auto v:values)u32(b,v);return b;}
Bytes mdhd(std::uint32_t timescale){Bytes b=full();zeros(b,8);u32(b,timescale);u32(b,0);zeros(b,4);return box("mdhd",{b});}
Bytes hdlr(const char* type){Bytes b=full();zeros(b,4);b.insert(b.end(),type,type+4);zeros(b,13);return box("hdlr",{b});}
Bytes avc1(){
    Bytes b;zeros(b,24);u16(b,1280);u16(b,720);zeros(b,50);
    return box("avc1",{b,box("avcC",{Bytes{1,0x64,0,0x1f,0xff,0xe1,0,0}})});
}
Bytes mp4a(){
    Bytes b;zeros(b,8);u16(b,0);zeros(b,6);u16(b,2);zeros(b,6);u32(b,44100u<<16);
    // ES_Descriptor > DecoderConfigDescriptor (AAC) > DecoderSpecificInfo 0x12 0x10.
    Bytes esds=full();
    raw(esds,{0x03,0x80,0x80,0x80,25,0,1,0, 0x04,17,0x40,0x15,0,0,0, 0,0,0,0, 0,0,0,0, 0x05,2,0x12,0x10});
    return box("mp4a",{b,box("esds",{esds})});
}
// Builds a track whose samples sit at the given offsets: one chunk per offset group.
Bytes trak(const char* handler,const Bytes& entry,std::uint32_t timescale,const std::vector<std::uint32_t>& sizes,
           const std::vector<std::uint32_t>& chunkOffsets,std::uint32_t perChunk,std::uint32_t delta,bool ctts,bool stss){
    Bytes stsd=full();u32(stsd,1);raw(stsd,entry);
    Bytes stsz=full();u32(stsz,0);u32(stsz,static_cast<std::uint32_t>(sizes.size()));for(auto s:sizes)u32(stsz,s);
    Bytes stsc=full();raw(stsc,words({1,1,perChunk,1}));
    Bytes stco=full();u32(stco,static_cast<std::uint32_t>(chunkOffsets.size()));for(auto o:chunkOffsets)u32(stco,o);
    Bytes stts=full();raw(stts,words({1,static_cast<std::uint32_t>(sizes.size()),delta}));
    Bytes table;raw(table,box("stsd",{stsd}));raw(table,box("stsz",{stsz}));raw(table,box("stsc",{stsc}));raw(table,box("stco",{stco}));raw(table,box("stts",{stts}));
    if(ctts){Bytes c=full();raw(c,words({2,1,2*delta,2,0}));raw(table,box("ctts",{c}));}
    if(stss){Bytes s=full();raw(s,words({1,1}));raw(table,box("stss",{s}));}
    return box("trak",{box("mdia",{mdhd(timescale),hdlr(handler),box("minf",{box("stbl",{table})})})});
}
// A video track with its own stts runs and an optional ctts (version, entries of count/offset).
Bytes timedTrak(const std::vector<std::uint32_t>& sizes,std::uint32_t offset,const std::vector<std::uint32_t>& sttsRuns,
                int cttsVersion,const std::vector<std::uint32_t>& cttsEntries){
    Bytes stsd=full();u32(stsd,1);raw(stsd,avc1());
    Bytes stsz=full();u32(stsz,0);u32(stsz,static_cast<std::uint32_t>(sizes.size()));for(auto v:sizes)u32(stsz,v);
    Bytes stsc=full();raw(stsc,words({1,1,static_cast<std::uint32_t>(sizes.size()),1}));
    Bytes stco=full();raw(stco,words({1,offset}));
    Bytes stts=full();u32(stts,static_cast<std::uint32_t>(sttsRuns.size()/2));for(auto v:sttsRuns)u32(stts,v);
    Bytes table;raw(table,box("stsd",{stsd}));raw(table,box("stsz",{stsz}));raw(table,box("stsc",{stsc}));raw(table,box("stco",{stco}));raw(table,box("stts",{stts}));
    if(cttsVersion>=0){Bytes c=full(static_cast<unsigned>(cttsVersion));u32(c,static_cast<std::uint32_t>(cttsEntries.size()/2));for(auto v:cttsEntries)u32(c,v);raw(table,box("ctts",{c}));}
    return box("trak",{box("mdia",{mdhd(1000),hdlr("vide"),box("minf",{box("stbl",{table})})})});
}
Bytes file(const Bytes& moov,const Bytes& mdat){
    Bytes out=box("ftyp",{Bytes{'i','s','o','m',0,0,2,0}});raw(out,mdat);raw(out,moov);return out;
}
}
int main(){
    // mdat payload: 3 video samples (10, 20, 30 bytes) then 2 audio samples (5, 6 bytes).
    Bytes payload(71,0xab);
    const Bytes mdat=box("mdat",{payload});
    const std::uint32_t base=16+8; // ftyp is 16 bytes, then the mdat header
    {
        const Bytes moov=box("moov",{trak("vide",avc1(),30000,{10,20,30},{base},3,1001,true,true),
                                     trak("soun",mp4a(),44100,{5,6},{base+60},2,1024,false,false)});
        const Bytes mp4=file(moov,mdat);Mp4 out;
        const char* error=parseMp4(mp4.data(),mp4.size(),out);
        if(error)std::printf("%s\n",error);
        assert(!error&&out.video.present&&out.audio.present);
        assert(out.video.width==1280&&out.video.height==720&&out.video.timescale==30000&&out.video.config.size()==8);
        assert(out.video.samples.size()==3&&out.video.samples[0].offset==base&&out.video.samples[1].offset==base+10&&out.video.samples[2].offset==base+30);
        assert(out.video.samples[0].key&&!out.video.samples[1].key&&!out.video.samples[2].key);
        // ctts shifts the first sample by two frames: presentation order 1,2,0 → first pts is one frame.
        assert(out.video.samples[0].pts==2002&&out.video.samples[1].pts==1001&&out.video.samples[2].pts==2002);
        assert(out.video.firstPts==1001&&out.video.microseconds(1001)==0);
        assert(out.audio.sampleRate==44100&&out.audio.channels==2&&out.audio.config==(Bytes{0x12,0x10}));
        assert(out.audio.samples.size()==2&&out.audio.samples[0].offset==base+60&&out.audio.samples[1].offset==base+65&&out.audio.samples[1].dts==1024);
        assert(out.audio.durationUs()==2048LL*1000000/44100);
    }
    {
        // A sample past the end of the file is rejected.
        const Bytes moov=box("moov",{trak("vide",avc1(),30000,{10,20,30000},{base},3,1001,false,false)});
        const Bytes mp4=file(moov,mdat);Mp4 out;
        assert(parseMp4(mp4.data(),mp4.size(),out));
    }
    {
        // Unsupported codecs are ignored; with no supported track the file is refused.
        Bytes other;zeros(other,78);
        const Bytes moov=box("moov",{trak("vide",box("vp09",{other}),30000,{10},{base},1,1001,false,false)});
        const Bytes mp4=file(moov,mdat);Mp4 out;
        assert(parseMp4(mp4.data(),mp4.size(),out));
    }
    {
        // A fragmented file without a sample table in moov is refused with its own reason.
        const Bytes mp4=file(box("moov",{}),box("moof",{}));Mp4 out;
        const char* error=parseMp4(mp4.data(),mp4.size(),out);
        assert(error&&std::strstr(error,"Fragmented"));
    }
    {
        // Truncated input never reads past the buffer.
        const Bytes moov=box("moov",{trak("vide",avc1(),30000,{10,20,30},{base},3,1001,true,true)});
        const Bytes mp4=file(moov,mdat);
        for(std::size_t cut=0;cut<mp4.size();++cut){Mp4 out;parseMp4(mp4.data(),cut,out);}
    }
    {
        // Each sample's own stts delta ends the track: deltas 3000 then 1000 last 4000 ms, not 6000.
        const Bytes moov=box("moov",{timedTrak({10,20},base,{1,3000,1,1000},-1,{})});
        const Bytes mp4=file(moov,mdat);Mp4 out;
        assert(!parseMp4(mp4.data(),mp4.size(),out)&&out.video.samples[0].duration==3000&&out.video.samples[1].duration==1000);
        assert(out.video.durationUs()==4000000);
    }
    {
        // Negative composition offsets (ctts version 1): two 1000-tick samples shifted by -1000 last 2000 ms.
        const Bytes moov=box("moov",{timedTrak({10,20},base,{2,1000},1,{2,static_cast<std::uint32_t>(-1000)})});
        const Bytes mp4=file(moov,mdat);Mp4 out;
        assert(!parseMp4(mp4.data(),mp4.size(),out)&&out.video.firstPts==-1000&&out.video.durationUs()==2000000);
    }
    {
        // A complete moov followed by fragments is refused too: the fragments' samples are not in moov.
        const Bytes moov=box("moov",{trak("vide",avc1(),30000,{10,20,30},{base},3,1001,false,false)});
        Bytes mp4=file(moov,mdat);raw(mp4,box("moof",{}));Mp4 out;
        const char* error=parseMp4(mp4.data(),mp4.size(),out);
        assert(error&&std::strstr(error,"Fragmented"));
    }
    std::puts("mp4 tests passed");
}
