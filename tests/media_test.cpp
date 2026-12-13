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
// EBML element: big-endian ID bytes, a size with its length marker, the body.
Bytes el(std::uint32_t id,const Bytes& body,bool unknownSize=false){
    Bytes b;
    for(int shift=24;shift>=0;shift-=8)if((id>>shift)||!b.empty()||shift==0){if(!b.empty()||(id>>shift)&0xff)b.push_back(static_cast<std::uint8_t>(id>>shift));}
    if(unknownSize)b.push_back(0xff);
    else{const std::size_t n=body.size();b.push_back(0x01);for(int i=6;i>=0;--i)b.push_back(static_cast<std::uint8_t>(n>>(8*i)));}
    b.insert(b.end(),body.begin(),body.end());return b;
}
Bytes uintEl(std::uint32_t id,std::uint64_t v){Bytes b;for(int i=7;i>=0;--i)if(v>>(8*i)||i==0||!b.empty())b.push_back(static_cast<std::uint8_t>(v>>(8*i)));return el(id,b);}
Bytes cat(std::initializer_list<Bytes> parts){Bytes b;for(const auto& p:parts)b.insert(b.end(),p.begin(),p.end());return b;}
Bytes simpleBlock(unsigned track,std::int16_t time,std::uint8_t flags,const Bytes& payload){
    Bytes b{static_cast<std::uint8_t>(0x80|track),static_cast<std::uint8_t>(static_cast<std::uint16_t>(time)>>8),static_cast<std::uint8_t>(time&0xff),flags};
    b.insert(b.end(),payload.begin(),payload.end());return b;
}
Bytes webm(){
    const Bytes opusHead{'O','p','u','s','H','e','a','d',1,2,0x38,0x01,0x80,0xbb,0,0,0,0,0};
    const Bytes header=el(0x1A45DFA3,cat({el(0x4282,Bytes{'w','e','b','m'})}));
    const Bytes info=el(0x1549A966,uintEl(0x2AD7B1,1000000));
    const Bytes video=el(0xAE,cat({uintEl(0xD7,1),uintEl(0x83,1),el(0x86,Bytes{'V','_','V','P','9'}),el(0xE0,cat({uintEl(0xB0,640),uintEl(0xBA,360)}))}));
    const Bytes audio=el(0xAE,cat({uintEl(0xD7,2),uintEl(0x83,2),el(0x86,Bytes{'A','_','O','P','U','S'}),el(0x63A2,opusHead),uintEl(0x56AA,6500000)}));
    // An encrypted track is skipped even with a supported codec.
    const Bytes locked=el(0xAE,cat({uintEl(0xD7,3),uintEl(0x83,1),el(0x86,Bytes{'V','_','V','P','8'}),el(0x6D80,el(0x6240,uintEl(0x5033,1)))}));
    const Bytes tracks=el(0x1654AE6B,cat({locked,video,audio}));
    // Unknown-size cluster at 1000 ms: a key frame, two Xiph-laced Opus frames (3 and 4 bytes).
    Bytes laced=simpleBlock(2,0,0x80|0x02,Bytes{1,3,0xa1,0xa1,0xa1,0xa2,0xa2,0xa2,0xa2});
    const Bytes first=el(0x1F43B675,cat({uintEl(0xE7,1000),el(0xA3,simpleBlock(1,0,0x80,Bytes(10,0x11))),el(0xA3,laced),el(0xA3,simpleBlock(3,0,0x80,Bytes(4,0x33)))}),true);
    // Known-size cluster at 1040 ms: a BlockGroup with its duration, referencing an earlier frame.
    const Bytes second=el(0x1F43B675,cat({uintEl(0xE7,1040),el(0xA0,cat({el(0xA1,simpleBlock(1,0,0,Bytes(6,0x22))),uintEl(0x9B,40),el(0xFB,Bytes{0xd8})}))}));
    return cat({header,el(0x18538067,cat({info,tracks,first,second}),true)});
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
    assert(sniff(bytes("<VAST version=\"3.0\">"),20)==Container::vast&&sniff(bytes("<MPD xmlns=\"urn:mpeg\">"),21)==Container::unknown);

    // Relative references, HTTP upgraded, other schemes refused.
    std::string out;
    assert(resolveUrl("https://cdn.example/ads/v1/master.m3u8?sig=x","720/index.m3u8",out)&&out=="https://cdn.example/ads/v1/720/index.m3u8");
    assert(resolveUrl("https://cdn.example/ads/master.m3u8","/seg/1.ts",out)&&out=="https://cdn.example/seg/1.ts");
    assert(resolveUrl("https://cdn.example/a.m3u8","//other.example/b.ts",out)&&out=="https://other.example/b.ts");
    assert(resolveUrl("https://cdn.example/a.m3u8","http://plain.example/c.ts",out)&&out=="https://plain.example/c.ts");
    assert(!resolveUrl("https://cdn.example/a.m3u8","ftp://x/y.ts",out));

    // Master: the H.264/AAC variant closest to 720p, its default audio rendition; AV1 skipped.
    HlsPlaylist list;
    const std::string master="#EXTM3U\n"
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aac\",NAME=\"fr\",DEFAULT=NO,URI=\"audio/fr.m3u8\"\n"
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aac\",NAME=\"en\",DEFAULT=YES,URI=\"audio/en.m3u8\"\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=6000000,RESOLUTION=1920x1080,CODECS=\"avc1.640028,mp4a.40.2\",AUDIO=\"aac\"\n1080.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=3000000,RESOLUTION=1280x720,CODECS=\"av01.0.05M.08,mp4a.40.2\"\nav1.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=2500000,RESOLUTION=1280x720,CODECS=\"avc1.4d401f,mp4a.40.2\",AUDIO=\"aac\"\r\n720.m3u8\r\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=800000,RESOLUTION=640x360,CODECS=\"avc1.4d401e,mp4a.40.2\",AUDIO=\"aac\"\n360.m3u8\n";
    assert(!parseHls(master,"https://cdn.example/ad/master.m3u8",list)&&list.master);
    assert(list.variant=="https://cdn.example/ad/720.m3u8"&&list.audio=="https://cdn.example/ad/audio/en.m3u8");
    // Only taller than 720p: the shortest of them.
    assert(!parseHls("#EXTM3U\n#EXT-X-STREAM-INF:RESOLUTION=2560x1440\nq.m3u8\n#EXT-X-STREAM-INF:RESOLUTION=1920x1080\nh.m3u8\n","https://c.example/m.m3u8",list)&&list.variant=="https://c.example/h.m3u8");
    assert(parseHls("#EXTM3U\n#EXT-X-STREAM-INF:CODECS=\"av01.0.05M.08\"\nv.m3u8\n","https://c.example/m.m3u8",list));

    // Media: fMP4 init, byte ranges (an absent offset continues the same file), encryption refused.
    const std::string media="#EXTM3U\n#EXT-X-TARGETDURATION:6\n#EXT-X-MAP:URI=\"init.mp4\",BYTERANGE=\"800@0\"\n"
        "#EXTINF:6.0,\n#EXT-X-BYTERANGE:1000@800\nall.mp4\n#EXTINF:6.0,\n#EXT-X-BYTERANGE:1200\nall.mp4\n#EXT-X-ENDLIST\n";
    assert(!parseHls(media,"https://cdn.example/ad/v/index.m3u8",list)&&!list.master&&list.hasInit);
    assert(list.init.url=="https://cdn.example/ad/v/init.mp4"&&list.init.range.set&&list.init.range.length==800);
    assert(list.segments.size()==2&&list.segments[1].range.offset==1800&&list.segments[1].range.length==1200);
    // AES-128: the key per segment, an explicit IV, else the media sequence number; SAMPLE-AES and DRM refused.
    assert(!parseHls("#EXTM3U\n#EXT-X-MEDIA-SEQUENCE:7\n#EXT-X-KEY:METHOD=AES-128,URI=\"k.key\"\n#EXTINF:6,\na.ts\n"
                     "#EXT-X-KEY:METHOD=AES-128,URI=\"k.key\",IV=0x000102030405060708090A0B0C0D0E0F\n#EXTINF:6,\nb.ts\n#EXT-X-KEY:METHOD=NONE\n#EXTINF:6,\nc.ts\n",
                     "https://c.example/m.m3u8",list));
    assert(list.keys.size()==1&&list.keys[0]=="https://c.example/k.key"&&list.segments.size()==3);
    assert(list.segments[0].key==0&&list.segments[0].iv[15]==7&&list.segments[0].iv[14]==0);
    assert(list.segments[1].key==0&&list.segments[1].iv[0]==0&&list.segments[1].iv[15]==0x0f&&list.segments[2].key==-1);
    // An explicit offset is kept even on another file and even when it equals the previous end.
    assert(!parseHls("#EXTM3U\n#EXTINF:6,\n#EXT-X-BYTERANGE:1000@0\na.mp4\n#EXTINF:6,\n#EXT-X-BYTERANGE:1000@1000\nb.mp4\n#EXTINF:6,\n#EXT-X-BYTERANGE:500\nc.mp4\n",
                     "https://c.example/m.m3u8",list));
    assert(list.segments[1].range.offset==1000&&list.segments[2].range.offset==0);
    // Long runs of leading blanks are trimmed in one pass.
    assert(!parseHls("#EXTM3U\n#EXTINF:6,\n"+std::string(200000,' ')+"a.ts\n","https://c.example/m.m3u8",list)&&list.segments[0].url=="https://c.example/a.ts");
    assert(parseHls("#EXTM3U\n#EXT-X-KEY:METHOD=SAMPLE-AES,URI=\"k\"\n#EXTINF:6,\na.ts\n","https://c.example/m.m3u8",list));
    assert(parseHls("#EXTM3U\n#EXT-X-KEY:METHOD=AES-128,URI=\"skd://x\",KEYFORMAT=\"com.apple.streamingkeydelivery\"\n#EXTINF:6,\na.ts\n","https://c.example/m.m3u8",list));
    assert(!parseHls("#EXTM3U\n#EXT-X-KEY:METHOD=NONE\n#EXTINF:6,\na.ts\n","https://c.example/m.m3u8",list)&&list.segments.size()==1);

    // MPEG-TS: an access unit over two packets, two ADTS frames in one PES.
    std::vector<std::uint8_t> payload;Mp4 tracks;
    const char* error=demuxTs(ts.data(),ts.size(),payload,tracks);
    if(error)std::printf("%s\n",error);
    assert(!error&&tracks.video.present&&tracks.audio.present&&tracks.video.codec==Codec::h264&&tracks.audio.codec==Codec::aac);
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
    {
        // A PAT or PMT whose section is shorter than its header and CRC is ignored, never read past.
        for(int pid:{0,0x100}) {
            Bytes zero(188,0);zero[0]=0x47;zero[1]=static_cast<std::uint8_t>(0x40|(pid>>8));zero[2]=static_cast<std::uint8_t>(pid&0xff);zero[3]=0x10;
            if(pid){zero[5]=2;}
            Bytes stream=pid?transportStream():Bytes{};stream.insert(stream.end(),zero.begin(),zero.end());
            Mp4 t;std::vector<std::uint8_t> o;demuxTs(stream.data(),stream.size(),o,t);
        }
    }
    {
        const Bytes file=webm();
        assert(sniff(file.data(),file.size())==Container::webm);
        Mp4 t;const char* error=demuxWebm(file.data(),file.size(),t);
        if(error)std::printf("%s\n",error);
        assert(!error&&t.video.codec==Codec::vp9&&t.audio.codec==Codec::opus&&t.video.width==640&&t.video.config.empty());
        assert(t.video.timescale==1000&&t.video.samples.size()==2&&t.video.samples[0].key&&!t.video.samples[1].key);
        assert(t.video.samples[0].pts==1000&&t.video.samples[1].pts==1040&&t.video.samples[1].duration==40&&t.video.samples[0].duration==40);
        assert(file[t.video.samples[0].offset]==0x11&&t.video.samples[0].size==10&&file[t.video.samples[1].offset]==0x22);
        assert(t.audio.samples.size()==2&&t.audio.samples[0].size==3&&t.audio.samples[1].size==4&&file[t.audio.samples[1].offset]==0xa2);
        assert(t.audio.sampleRate==48000&&t.audio.channels==2&&t.audio.config.size()==19);
        for(std::size_t cut=0;cut<file.size();++cut){Mp4 o;demuxWebm(file.data(),cut,o);}
    }
    {
        // VAST: a wrapper names the next document and brings its own trackers.
        const std::string wrapper=R"(<?xml version="1.0"?><VAST version="3.0"><Ad id="w"><Wrapper>
            <Impression><![CDATA[https://track.example/w/imp?cb=[CACHEBUSTING]]]></Impression>
            <VASTAdTagURI><![CDATA[ https://ads.example/inline.xml?a=1&b=2 ]]></VASTAdTagURI>
            <Creatives><Creative><Linear><TrackingEvents><Tracking event="complete">https://track.example/w/done</Tracking></TrackingEvents></Linear></Creative></Creatives>
            </Wrapper></Ad></VAST>)";
        assert(sniff(bytes(wrapper),wrapper.size())==Container::vast);
        VastAd ad;
        assert(!parseVast(wrapper,"https://ads.example/tag",ad));
        assert(ad.wrapper=="https://ads.example/inline.xml?a=1&b=2"&&ad.media.empty());
        assert(ad.start.size()==1&&ad.start[0]=="https://track.example/w/imp?cb=[CACHEBUSTING]"&&ad.complete.size()==1);
        // InLine: VPAID and images skipped, MP4 720p first, then MP4, then HLS, then WebM; entities decoded.
        const std::string inline_=R"(<VAST version="4.0"><Ad><InLine><Impression>https://track.example/imp?x=1&amp;y=2</Impression>
            <Creatives><Creative><Linear><Duration>00:00:15</Duration>
            <TrackingEvents><Tracking event="start">https://track.example/start</Tracking><Tracking event="firstQuartile">https://track.example/q1</Tracking>
            <Tracking event="complete">https://track.example/complete</Tracking></TrackingEvents>
            <MediaFiles>
             <MediaFile type="application/javascript" apiFramework="VPAID"><![CDATA[https://ads.example/vpaid.js]]></MediaFile>
             <MediaFile delivery="progressive" type="video/webm" width="1280" height="720"><![CDATA[https://cdn.example/a.webm]]></MediaFile>
             <MediaFile delivery="streaming" type="application/x-mpegURL"><![CDATA[https://cdn.example/a.m3u8]]></MediaFile>
             <MediaFile delivery="progressive" type="video/mp4" width="1920" height="1080"><![CDATA[https://cdn.example/1080.mp4]]></MediaFile>
             <MediaFile delivery="progressive" type="video/mp4" width="1280" height="720"><![CDATA[http://cdn.example/720.mp4]]></MediaFile>
             <MediaFile type="image/jpeg">https://cdn.example/a.jpg</MediaFile>
            </MediaFiles></Linear></Creative></Creatives></InLine></Ad></VAST>)";
        assert(!parseVast(inline_,"https://ads.example/inline.xml",ad)&&ad.wrapper.empty());
        assert(ad.media.size()==4&&ad.media[0]=="https://cdn.example/720.mp4"&&ad.media[1]=="https://cdn.example/1080.mp4");
        assert(ad.media[2]=="https://cdn.example/a.m3u8"&&ad.media[3]=="https://cdn.example/a.webm");
        assert(ad.start.size()==2&&ad.start[0]=="https://track.example/imp?x=1&y=2"&&ad.start[1]=="https://track.example/start");
        assert(ad.complete.size()==1&&ad.complete[0]=="https://track.example/complete");
        assert(parseVast("<VAST version=\"3.0\"></VAST>","https://a.example/x",ad));
        assert(parseVast("<VAST><Ad><InLine><MediaFiles><MediaFile type=\"application/javascript\" apiFramework=\"VPAID\">https://a.example/v.js</MediaFile></MediaFiles></InLine></Ad></VAST>","https://a.example/x",ad));
        for(std::size_t cut=0;cut<inline_.size();cut+=3){VastAd a;parseVast(inline_.substr(0,cut),"https://a.example/x",a);}
        // Tracker macros.
        assert(vastTrackerUrl("https://t.example/i?cb=[CACHEBUSTING]&t=[TIMESTAMP]",42,1765670400)=="https://t.example/i?cb=00000042&t=2025-12-14T00%3A00%3A00Z");
    }
    std::puts("media tests passed");
}
