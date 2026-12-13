// SPDX-License-Identifier: GPL-3.0-or-later
#include "ad/media.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
using namespace opennow::ad;
using Bytes=std::vector<std::uint8_t>;
namespace {
const std::uint8_t* bytes(const std::string& s){return reinterpret_cast<const std::uint8_t*>(s.data());}
// One 188-byte TS packet: payload padded with an adaptation field when it is short.
Bytes packet(int pid,bool start,unsigned counter,const Bytes& payload){
    Bytes p{0x47,static_cast<std::uint8_t>((start?0x40:0)|((pid>>8)&0x1f)),static_cast<std::uint8_t>(pid&0xff)};
    const std::size_t room=184;
    if(payload.size()>=room){p.push_back(static_cast<std::uint8_t>(0x10|(counter&0xf)));p.insert(p.end(),payload.begin(),payload.begin()+room);return p;}
    p.push_back(static_cast<std::uint8_t>(0x30|(counter&0xf)));
    const std::size_t stuffing=room-payload.size()-1;
    p.push_back(static_cast<std::uint8_t>(stuffing));
    if(stuffing){p.push_back(0);p.insert(p.end(),stuffing-1,0xff);}
    p.insert(p.end(),payload.begin(),payload.end());
    return p;
}
// Splits a PES over as many packets as it needs.
void stream(Bytes& ts,int pid,const Bytes& pes){
    unsigned counter=0;
    for(std::size_t at=0;at<pes.size();at+=184){
        Bytes part(pes.begin()+at,pes.begin()+std::min(pes.size(),at+184));
        const Bytes p=packet(pid,at==0,counter++,part);ts.insert(ts.end(),p.begin(),p.end());
    }
}
void stamp(Bytes& b,unsigned marker,std::int64_t t){
    b.push_back(static_cast<std::uint8_t>((marker<<4)|(((t>>30)&7)<<1)|1));
    b.push_back(static_cast<std::uint8_t>(t>>22));b.push_back(static_cast<std::uint8_t>(((t>>15)&0x7f)<<1|1));
    b.push_back(static_cast<std::uint8_t>(t>>7));b.push_back(static_cast<std::uint8_t>((t&0x7f)<<1|1));
}
Bytes pes(unsigned streamId,std::int64_t pts,std::int64_t dts,const Bytes& data){
    Bytes b{0,0,1,static_cast<std::uint8_t>(streamId),0,0,0x80,static_cast<std::uint8_t>(dts>=0?0xc0:0x80),static_cast<std::uint8_t>(dts>=0?10:5)};
    stamp(b,dts>=0?3:2,pts);if(dts>=0)stamp(b,1,dts);
    b.insert(b.end(),data.begin(),data.end());
    return b;
}
Bytes adts(std::size_t payload){
    const std::size_t length=payload+7;
    // AAC LC (profile 1), 44.1 kHz (index 4), stereo.
    Bytes b{0xff,0xf1,static_cast<std::uint8_t>((1<<6)|(4<<2)),static_cast<std::uint8_t>((2<<6)|((length>>11)&3)),
            static_cast<std::uint8_t>(length>>3),static_cast<std::uint8_t>(((length&7)<<5)|0x1f),0xfc};
    b.insert(b.end(),payload,0xaa);return b;
}
Bytes transportStream(){
    Bytes ts;
    // PAT: program 1 on PID 0x100. PMT: H.264 on 0x101, AAC ADTS on 0x102.
    stream(ts,0,{0,0x00,0xb0,13,0,1,0xc1,0,0,0,1,0xe1,0x00,0,0,0,0});
    stream(ts,0x100,{0,0x02,0xb0,23,0,1,0xc1,0,0,0xe1,0x01,0xf0,0,0x1b,0xe1,0x01,0xf0,0,0x0f,0xe1,0x02,0xf0,0,0,0,0,0});
    Bytes idr{0,0,0,1,0x67,0x64,0,0x1f,0,0,0,1,0x65};idr.insert(idr.end(),300,0x11); // SPS + IDR slice, spans two packets
    Bytes slice{0,0,0,1,0x41,0x22,0x22};
    stream(ts,0x101,pes(0xe0,9000+3003,9000,idr));
    Bytes two=adts(20);const Bytes second=adts(30);two.insert(two.end(),second.begin(),second.end());
    stream(ts,0x102,pes(0xc0,9000,-1,two));
    stream(ts,0x101,pes(0xe0,9000+6006,9000+3003,slice));
    return ts;
}
}
int main(){
    // Sniffing looks at the bytes, never at a name.
    assert(sniff(bytes("#EXTM3U\n#EXT-X-VERSION:3\n"),25)==Container::hls);
    assert(sniff(bytes("\xef\xbb\xbf#EXTM3U\n"),11)==Container::hls);
    const std::uint8_t ftyp[]={0,0,0,16,'f','t','y','p','i','s','o','m',0,0,2,0};
    assert(sniff(ftyp,sizeof(ftyp))==Container::mp4);
    const std::uint8_t ebml[]={0x1a,0x45,0xdf,0xa3,0,0,0,0};
    assert(sniff(ebml,sizeof(ebml))==Container::webm);
    const Bytes ts=transportStream();
    assert(sniff(ts.data(),ts.size())==Container::ts);
    assert(sniff(bytes("<VAST version=\"3.0\">"),20)==Container::unknown);

    // Relative references, HTTP upgraded, other schemes refused.
    std::string out;
    assert(resolveUrl("https://cdn.example/ads/v1/master.m3u8?sig=x","720/index.m3u8",out)&&out=="https://cdn.example/ads/v1/720/index.m3u8");
    assert(resolveUrl("https://cdn.example/ads/master.m3u8","/seg/1.ts",out)&&out=="https://cdn.example/seg/1.ts");
    assert(resolveUrl("https://cdn.example/a.m3u8","//other.example/b.ts",out)&&out=="https://other.example/b.ts");
    assert(resolveUrl("https://cdn.example/a.m3u8","http://plain.example/c.ts",out)&&out=="https://plain.example/c.ts");
    assert(!resolveUrl("https://cdn.example/a.m3u8","ftp://x/y.ts",out));

    // Master: the H.264/AAC variant closest to 720p, its default audio rendition; HEVC skipped.
    HlsPlaylist list;
    const std::string master="#EXTM3U\n"
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aac\",NAME=\"fr\",DEFAULT=NO,URI=\"audio/fr.m3u8\"\n"
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aac\",NAME=\"en\",DEFAULT=YES,URI=\"audio/en.m3u8\"\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=6000000,RESOLUTION=1920x1080,CODECS=\"avc1.640028,mp4a.40.2\",AUDIO=\"aac\"\n1080.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=3000000,RESOLUTION=1280x720,CODECS=\"hvc1.1.6.L93.B0,mp4a.40.2\"\nhevc.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=2500000,RESOLUTION=1280x720,CODECS=\"avc1.4d401f,mp4a.40.2\",AUDIO=\"aac\"\r\n720.m3u8\r\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=800000,RESOLUTION=640x360,CODECS=\"avc1.4d401e,mp4a.40.2\",AUDIO=\"aac\"\n360.m3u8\n";
    assert(!parseHls(master,"https://cdn.example/ad/master.m3u8",list)&&list.master);
    assert(list.variant=="https://cdn.example/ad/720.m3u8"&&list.audio=="https://cdn.example/ad/audio/en.m3u8");
    // Only taller than 720p: the shortest of them.
    assert(!parseHls("#EXTM3U\n#EXT-X-STREAM-INF:RESOLUTION=2560x1440\nq.m3u8\n#EXT-X-STREAM-INF:RESOLUTION=1920x1080\nh.m3u8\n","https://c.example/m.m3u8",list)&&list.variant=="https://c.example/h.m3u8");
    assert(parseHls("#EXTM3U\n#EXT-X-STREAM-INF:CODECS=\"vp09.00.10.08\"\nv.m3u8\n","https://c.example/m.m3u8",list));

    // Media: fMP4 init, byte ranges (an absent offset continues the same file), encryption refused.
    const std::string media="#EXTM3U\n#EXT-X-TARGETDURATION:6\n#EXT-X-MAP:URI=\"init.mp4\",BYTERANGE=\"800@0\"\n"
        "#EXTINF:6.0,\n#EXT-X-BYTERANGE:1000@800\nall.mp4\n#EXTINF:6.0,\n#EXT-X-BYTERANGE:1200\nall.mp4\n#EXT-X-ENDLIST\n";
    assert(!parseHls(media,"https://cdn.example/ad/v/index.m3u8",list)&&!list.master&&list.hasInit);
    assert(list.init.url=="https://cdn.example/ad/v/init.mp4"&&list.init.range.set&&list.init.range.length==800);
    assert(list.segments.size()==2&&list.segments[1].range.offset==1800&&list.segments[1].range.length==1200);
    assert(parseHls("#EXTM3U\n#EXT-X-KEY:METHOD=AES-128,URI=\"k\"\n#EXTINF:6,\na.ts\n","https://c.example/m.m3u8",list));
    assert(!parseHls("#EXTM3U\n#EXT-X-KEY:METHOD=NONE\n#EXTINF:6,\na.ts\n","https://c.example/m.m3u8",list)&&list.segments.size()==1);

    // MPEG-TS: an access unit over two packets, two ADTS frames in one PES.
    std::vector<std::uint8_t> payload;Mp4 tracks;
    const char* error=demuxTs(ts.data(),ts.size(),payload,tracks);
    if(error)std::printf("%s\n",error);
    assert(!error&&tracks.video.present&&tracks.audio.present);
    assert(tracks.video.samples.size()==2&&tracks.video.samples[0].key&&!tracks.video.samples[1].key);
    assert(tracks.video.samples[0].size==313&&tracks.video.samples[0].dts==9000&&tracks.video.samples[0].pts==12003);
    assert(tracks.video.samples[0].duration==3003&&tracks.video.firstPts==12003&&tracks.video.config.empty());
    assert(!std::memcmp(payload.data()+tracks.video.samples[0].offset,"\0\0\0\1\x67",5));
    assert(tracks.audio.samples.size()==2&&tracks.audio.samples[0].size==20&&tracks.audio.samples[1].size==30);
    assert(tracks.audio.sampleRate==44100&&tracks.audio.channels==2&&tracks.audio.config==(Bytes{0x12,0x10}));
    assert(tracks.audio.samples[1].dts==9000+1024*90000/44100&&payload[tracks.audio.samples[0].offset]==0xaa);
    // Truncated or shifted input never reads past the buffer.
    for(std::size_t cut=0;cut<ts.size();cut+=7){Mp4 t;std::vector<std::uint8_t> o;demuxTs(ts.data(),cut,o,t);}
    {Bytes shifted{1,2,3};shifted.insert(shifted.end(),ts.begin(),ts.end());Mp4 t;std::vector<std::uint8_t> o;assert(!demuxTs(shifted.data(),shifted.size(),o,t)&&t.video.samples.size()==2);}
    std::puts("media tests passed");
}
