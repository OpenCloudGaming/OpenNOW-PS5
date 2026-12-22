// SPDX-License-Identifier: GPL-3.0-or-later
// Vectors for the SRTP/SRTCP pieces were produced by an independent Python (pyca/cryptography)
// implementation of upstream nvst.rs derive_aes_cm_key / srtp_gcm_iv /
// protect_srtcp_receiver_report_gcm, with master key 00..1f and key id 0x12345678.
#include "classic_media.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
using namespace opennow::classic::media;
namespace {
Bytes hex(const char* text){Bytes out(std::strlen(text)/2);assert(hexBytes(text,out.data(),out.size()));return out;}
std::string tohex(const std::uint8_t* p,std::size_t n){std::string s;char b[3];for(std::size_t i=0;i<n;++i){std::snprintf(b,sizeof(b),"%02x",p[i]);s+=b;}return s;}
bool has(const std::string& text,const char* needle){return text.find(needle)!=std::string::npos;}
bool has(const std::string& text,const std::string& needle){return text.find(needle)!=std::string::npos;}
// NV extension words (little endian) as upstream NvVideoPacket::parse reads them.
std::array<std::uint8_t,16> nv(std::uint32_t packet,std::uint32_t frame,std::uint8_t flags,std::uint8_t block,std::uint8_t last,unsigned shard,unsigned data,unsigned repair) {
    std::array<std::uint8_t,16> e{};
    auto le=[&](int at,std::uint32_t v){for(int i=0;i<4;++i)e[at+i]=static_cast<std::uint8_t>(v>>(8*i));};
    le(0,packet<<8);le(4,frame);le(8,flags);e[11]=static_cast<std::uint8_t>(block<<4|last<<6);
    le(12,repair<<4|shard<<12|data<<22);return e;
}
}
int main() {
    // KDF and SRTP-GCM-8 (AEAD_AES_256_GCM_8).
    std::uint8_t master[32];for(int i=0;i<32;++i)master[i]=static_cast<std::uint8_t>(i);
    SrtpKeys keys;assert(deriveKeys(master,0x12345678,8,keys));
    assert(tohex(keys.rtpKey.data(),32)=="8c262bea052de4e6851ad2cb0ce893fbd32be8ab1d4c5566ff3cb9df6382fd8a");
    assert(tohex(keys.rtpSalt.data(),12)=="00064e172de5f08c842c9c53");
    assert(tohex(keys.rtcpKey.data(),32)=="6864697bcf2a2a946850e21dcddcf94e9f9d43b577137aaeb45d6d7378ed4a00");
    assert(tohex(keys.rtcpSalt.data(),12)=="c920db00e49dff4618b36a52");
    const auto packet=hex("9060123401020304deadbeef47530004101112131415161718191a1b1c1d1e1fee4b100d8601729a3071b91fd4fa63f1dba7bd3065d53fd9fccceb173361600c8d40a5512d9a");
    const std::string plain=std::string("\x00\x00\x00\x01\x40\x01",6)+"hello nvst video payload";
    {
        SrtpReceiver receiver(keys);Rtp header;Bytes payload;std::uint64_t index=0;
        assert(receiver.unprotect(packet.data(),packet.size(),header,payload,index));
        assert(index==0x1234&&header.ssrc==0xdeadbeef&&header.payloadType==96&&header.hasNv&&header.nv[0]==0x10&&header.nv[15]==0x1f);
        assert(std::string(payload.begin(),payload.end())==plain);
        auto tampered=packet;tampered[40]^=1;assert(!receiver.unprotect(tampered.data(),tampered.size(),header,payload,index));
        Bytes rtpHeader(packet.begin(),packet.begin()+32);
        assert(srtpProtect(keys,rtpHeader,Bytes(plain.begin(),plain.end()),0)==packet);
        // Roll-over: the index follows the 16-bit sequence through the wrap.
        rtpHeader[2]=0xff;rtpHeader[3]=0xf0;auto late=srtpProtect(keys,rtpHeader,Bytes(plain.begin(),plain.end()),0);
        SrtpReceiver wrap(keys);assert(wrap.unprotect(late.data(),late.size(),header,payload,index)&&index==0xfff0);
        rtpHeader[2]=0x00;rtpHeader[3]=0x05;auto next=srtpProtect(keys,rtpHeader,Bytes(plain.begin(),plain.end()),1);
        assert(wrap.unprotect(next.data(),next.size(),header,payload,index)&&index==0x10005);
    }
    const auto report=srtcpReceiverReport(keys,5,0xdeadbeef,0,0,0x1234,7);
    assert(tohex(report.data(),report.size())=="81c900074f4e4f5795352ca627b65d3dd179c8f21ea38061043151e738f5bee7fa0ca4b023ca1a6380000005");

    // STUN: RFC 3720-style CRC, NATT request, answered binding request, verified success.
    assert(crc32(reinterpret_cast<const std::uint8_t*>("123456789"),9)==0xcbf43926u);
    const std::uint8_t tid[12]={1,2,3,4,5,6,7,8,9,10,11,12};
    StunCredentials client{"cl1e","client-password-0123456789","srv47999","server-password-0123456789"};
    StunCredentials server{"srv47999","server-password-0123456789","cl1e","client-password-0123456789"};
    const auto natt=stunRequest("PINGPAYLOAD:cl1e",client.remotePassword,tid);
    assert(natt.size()%4==0&&natt[0]==0&&natt[1]==1&&has(std::string(natt.begin(),natt.end()),"PINGPAYLOAD:cl1e"));
    const auto ice=stunRequest(server.localUfrag+":"+server.remoteUfrag,server.localPassword,tid);
    Bytes response;
    assert(handleStun(ice.data(),ice.size(),server,0xcb007109u,49005,response)==Stun::request&&!response.empty());
    assert(handleStun(response.data(),response.size(),client,0,0,response)==Stun::success);
    auto bad=ice;bad[25]^=1;assert(handleStun(bad.data(),bad.size(),server,0,0,response)==Stun::invalid);
    {   // Valid FINGERPRINT over a broken MESSAGE-INTEGRITY: only the HMAC check can reject it.
        auto forged=ice;const std::size_t integrity=forged.size()-8-20;forged[integrity+3]^=0x40;
        const auto fp=crc32(forged.data(),forged.size()-8)^0x5354554eu;
        for(int i=0;i<4;++i)forged[forged.size()-4+i]=static_cast<std::uint8_t>(fp>>(8*(3-i)));
        assert(forged[integrity-4]==0x00&&forged[integrity-3]==0x08&&handleStun(forged.data(),forged.size(),server,0,0,response)==Stun::invalid);
        auto resigned=ice;const auto again=crc32(resigned.data(),resigned.size()-8)^0x5354554eu;
        for(int i=0;i<4;++i)resigned[resigned.size()-4+i]=static_cast<std::uint8_t>(again>>(8*(3-i)));
        assert(resigned==ice);
    }
    assert(handleStun(packet.data(),packet.size(),server,0,0,response)==Stun::notStun);
    assert(handleStun(ice.data(),ice.size(),client,0,0,response)==Stun::invalid); // wrong username order
    // ICE-controlling check: PRIORITY, ICE-CONTROLLING and USE-CANDIDATE before the integrity.
    const auto check=iceRequest(server.localUfrag+":"+server.remoteUfrag,server.localPassword,tid,2130706431u,0x0102030405060708ull,true);
    const std::string checkText(check.begin(),check.end());
    assert(has(checkText,std::string("\x00\x24\x00\x04\x7e\xff\xff\xff",8))&&has(checkText,std::string("\x80\x2a\x00\x08\x01\x02\x03\x04\x05\x06\x07\x08",12))&&has(checkText,std::string("\x00\x25\x00\x00",4)));
    assert(handleStun(check.data(),check.size(),server,0xcb007109u,49005,response)==Stun::request&&!response.empty());

    // SDP helpers (nvst_rtsp.rs).
    const std::string describe=
        "v=0\r\na=x-nv-general.pingVersion:2\r\na=x-nv-general.serverBundlePort:47999\r\na=x-nv-general.iceUserNameFragmentV2:srv\r\n"
        "a=x-nv-vqos[0].fec.repairPercent:50\r\na=x-nv-vqos[0].fec.repairMaxPercent:40\r\na=x-nv-packetPacing.numGroups:7\r\n"
        "a=x-nv-video[0].initialBitrateKbps:250000\r\na=x-nv-general.rtcpOnSctp:1\r\na=x-nv-general.rtcVideoOnNativeBundle:0\r\n"
        "m=video 0 RTP/AVP 96\r\na=rtpmap:96 H265/90000\r\na=fmtp:96 nv-video-qos-feedback-version=7;nv-video-qos-timings-version=5\r\n"
        "a=nv-video-qos-blob-stats-version:9\r\na=control:streamid=video\r\nm=audio 0 RTP/AVP 111\r\na=control:streamid=audio\r\n"
        ";;a=x-nv-general.pingVersion:6\r\na=x-nv-video[0].videoSplitEncodeStripsPerFrame:4 \r\n||a=x-nv-general.pingVersion:9\r\n";
    assert(attribute(describe,"general.pingVersion")=="6"&&!attribute(describe,"general.disablePlay"));
    assert(attribute(describe,"GENERAL.SERVERBUNDLEPORT")=="47999");
    assert(mediaControl(describe,"video")=="streamid=video"&&mediaControl(describe,"audio")=="streamid=audio");
    // official_video_setup_control appends "/0" to a one-slash "streamid=video/N" control.
    const auto candidates=setupCandidates("streamid=video/0","rtsps://seat.example:322/");
    assert(candidates.size()==4&&candidates[0]=="streamid=video/0/0"&&candidates[1]=="streamid=video/0"&&candidates[2]=="rtsps://seat.example:322/streamid=video/0/0");
    assert(setupCandidates("streamid=video","rtsps://h:322")==std::vector<std::string>({"streamid=video","rtsps://h:322/streamid=video"}));
    std::string ip;std::uint16_t port=0,end=0;
    assert(parseVideoPeer("unicast;source=203.0.113.9;X-GS-ServerPort=47998-48001",ip,port,end)&&ip=="203.0.113.9"&&port==47998&&end==48001);
    assert(parseVideoPeer("source=203.0.113.9;X-GS-ServerPort=47998-49000",ip,port,end)&&end==47998);
    assert(!parseVideoPeer("unicast;X-GS-ServerPort=47998",ip,port,end)&&!parseVideoPeer("source=1.2.3.4;X-GS-ServerPort=0",ip,port,end));
    assert(incrementHex("0f")=="10"&&incrementHex("FF")=="100"&&incrementHex("a9")=="aa"&&incrementHex("PING").empty());
    assert(bundleNattUsername(describe)=="srv47999");
    assert(resolveRemoteUfrag(std::string("ab12"),"srv","srv47999",6)=="srv47999");
    assert(resolveRemoteUfrag(std::string("ab12"),"srv","",2)=="ab13"&&resolveRemoteUfrag(std::nullopt,"srv","",2)=="srv");
    const auto qos=qosOffers(describe);assert(qos.feedback==7&&qos.timings==5&&qos.blobStats==9&&qos.v5());
    std::string ipv4;assert(ipv4Literal("80-84-170-12.cloudmatchbeta.nvidiagrid.net",ipv4)&&ipv4=="80.84.170.12"&&ipv4Literal("10.0.0.1",ipv4)&&!ipv4Literal("seat.example",ipv4));
    std::string keyHex;std::uint32_t keyId=0;assert(!runtimeKey(describe,keyHex,keyId));
    assert(runtimeKey("a=x-nv-runtime.encryptionKey:"+std::string(64,'a')+"\r\na=x-nv-runtime.encryptionKeyId:-1\r\n",keyHex,keyId)&&keyHex==std::string(64,'A')&&keyId==0xffffffffu);
    assert(srtpProfile({{"Transport","unicast;srtp=AEAD_AES_256_GCM"}},describe)=="AEAD_AES_256_GCM"&&srtpProfile({},describe)=="AEAD_AES_256_GCM_8");

    // ANNOUNCE: upstream builder, negotiation against DESCRIBE, server-value omission.
    AnnounceParams params;params.keyHex=std::string(64,'B');params.keyId=42;params.bundlePort=49006;params.videoPort=47998;
    params.localAddress="192.168.1.20";params.ufrag="ufrg";params.password="p";params.fingerprint="AA:BB";params.qosTimingsV5=true;
    const auto built=buildAnnounce(params);
    assert(built.rfind("v=0\r\no=unknown 0 14 IN IPv4 127.0.0.1\r\ns=NVIDIA Streaming Client\r\n",0)==0);
    assert(has(built,"a=x-nv-video[0].clientViewportWd:3840\r\n")&&has(built,"a=x-nv-video[0].maxFPS:120\r\n")&&has(built,"a=x-nv-vqos[0].bitStreamFormat:1\r\n"));
    assert(has(built,"a=x-nv-video[0].maxNumReferenceFrames:0\r\n"));
    {
        // Classic H.264 caps reference frames at 4 so the SPS DPB stays within the 6-frame allocation.
        auto avc=params;avc.bitStreamFormat=0;avc.bitDepth=8;const auto text=buildAnnounce(avc);
        assert(has(text,"a=x-nv-vqos[0].bitStreamFormat:0\r\n")&&has(text,"a=x-nv-video[0].maxNumReferenceFrames:4\r\n"));
    }
    assert(has(built,"a=x-nv-video[0].framePacing.mode:2\r\n")&&has(built,"a=x-nv-packetPacing.maxDelayUs:4000\r\n")&&has(built,"a=x-nv-general.rtcpOnSctp:0\r\n"));
    assert(has(built,"a=x-nv-video[0].bitDepth:10\r\na=x-nv-video[0].chromaFormat:0\r\nt=0 0\r\nm=video 47998\r\nc=IN IP4 0.0.0.0\r\ni=DeviceString, DeviceName\r\n"));
    assert(has(built,"a=candidate:1 1 udp 2122260223 192.168.1.20 49006 typ host\r\n")&&!has(built,"dynamicRangeMode"));
    {
        // HDR: dynamicRangeMode:1 after the colour lines, as upstream's announce_color_lines.
        auto hdr=params;hdr.hdr=true;const auto text=buildAnnounce(hdr);
        assert(has(text,"a=x-nv-video[0].bitDepth:10\r\na=x-nv-video[0].chromaFormat:0\r\na=x-nv-video[0].dynamicRangeMode:1\r\nt=0 0\r\n"));
        assert(has(text,"a=x-nv-video[0].encoderHdrCscMode:4\r\n")&&has(omitServerAnnounce(negotiatedAnnounce(text,describe),describe),"dynamicRangeMode:1\r\n"));
    }
    {
        // HDR SEI: mastering display (137) and content light level (144) in a prefix SEI NAL.
        const std::vector<std::uint8_t> vps{0,0,0,1,0x40,0x01,0x0c};
        std::vector<std::uint8_t> au=vps;
        const std::uint8_t sei[]={0,0,1,0x4e,0x01,137,24,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,144,4,0,1,0,2,0x80};
        au.insert(au.end(),std::begin(sei),std::end(sei));
        const std::uint8_t idr[]={0,0,0,1,0x26,0x01,0xaf};au.insert(au.end(),std::begin(idr),std::end(idr));
        auto both=hdrSei(au.data(),au.size());assert(both.mastering&&both.contentLight);
        const std::uint8_t cllOnly[]={0,0,0,1,0x4e,0x01,144,4,0,1,0,2,0x80};
        auto cll=hdrSei(cllOnly,sizeof(cllOnly));assert(!cll.mastering&&cll.contentLight);
        // Suffix SEI (NAL 40) and SDR access units carry nothing; truncated input is safe.
        const std::uint8_t suffix[]={0,0,1,0x50,0x01,137,2,0,0,0x80};
        auto none=hdrSei(suffix,sizeof(suffix));assert(!none.mastering&&!none.contentLight);
        none=hdrSei(vps.data(),vps.size());assert(!none.mastering&&!none.contentLight);
        const std::uint8_t cut[]={0,0,1,0x4e,0x01,0xff,0xff};none=hdrSei(cut,sizeof(cut));assert(!none.mastering);
    }
    const auto negotiated=negotiatedAnnounce(built,describe);
    assert(has(negotiated,"a=x-nv-vqos[0].fec.repairMaxPercent:40\r\n")&&has(negotiated,"a=x-nv-vqos[0].fec.repairPercent:40\r\n"));
    assert(has(negotiated,"a=x-nv-packetPacing.numGroups:7\r\n")&&has(negotiated,"a=x-nv-video[0].initialBitrateKbps:100000\r\n"));
    assert(has(negotiated,"a=x-nv-video[0].videoSplitEncodeStripsPerFrame:4\r\nt=0 0\r\n"));
    const auto omitted=omitServerAnnounce(negotiated,describe);
    assert(!has(omitted,"rtcVideoOnNativeBundle")&&has(omitted,"a=x-nv-general.rtcpOnSctp:0\r\n")&&!has(omitted,"packetPacing.numGroups"));
    assert(has(omitted,"a=x-nv-runtime.encryptionKey:")&&has(omitted,"m=video 47998\r\n"));

    // Frames: GFN header v1 (8 bytes), two FEC blocks with out-of-order shards, FEC shards skipped.
    {
        FrameAssembler assembler(true);Frame frame;
        const Bytes au={0,0,0,1,0x40,0x01,0xaa,0,0,1,0x26,0x01,0xbb,0xcc};
        Bytes whole={0x01,8,0,1,0x10,0x20,0x30,0x40};whole.insert(whole.end(),au.begin(),au.end());
        const Bytes s0(whole.begin(),whole.begin()+8),s1(whole.begin()+8,whole.begin()+16),s2(whole.begin()+16,whole.end());
        assert(!assembler.push(parseNv(nv(10,7,0x05,0,1,0,2,20)),100,s0.data(),s0.size(),frame));
        const Bytes parity(8,0xee);
        assert(!assembler.push(parseNv(nv(12,7,0x01,0,1,2,2,20)),102,parity.data(),parity.size(),frame)&&assembler.fecPackets==1);
        assert(!assembler.push(parseNv(nv(14,7,0x03,1,1,0,1,20)),104,s2.data(),s2.size(),frame));
        assert(assembler.push(parseNv(nv(11,7,0x01,0,1,1,2,20)),101,s1.data(),s1.size(),frame));
        assert(frame.index==7&&frame.bytes==au&&frame.keyframe&&frame.frameType==1&&frame.packets==3);
        assert(!assembler.push(parseNv(nv(15,7,0x01,1,1,0,1,20)),105,s2.data(),s2.size(),frame)&&assembler.stale==1);
        // Without FEC: contiguous RTP sequence, extended header v0x81 with a 0x202 encoded length.
        Bytes ext={0x81,8,0,2,0,0,0,0, 8,0,0,0, 0x02,0x02,4,0, 6,0,0,0};
        const Bytes delta={0,0,1,0x02,0x01,0x99,0xff,0xff};ext.insert(ext.end(),delta.begin(),delta.end());
        assert(!assembler.push(parseNv(nv(20,8,0x05,0,0,0,0,0)),200,ext.data(),12,frame));
        assert(!assembler.push(parseNv(nv(23,9,0x05,0,0,0,0,0)),300,ext.data(),12,frame));
        assert(assembler.push(parseNv(nv(21,8,0x03,0,0,0,0,0)),201,ext.data()+12,ext.size()-12,frame));
        assert(frame.index==8&&frame.bytes==Bytes(delta.begin(),delta.begin()+6)&&!frame.keyframe&&frame.frameType==2);
    }
    // FEC (nvst.rs Cauchy Reed-Solomon): a lost data shard comes back from parity.
    {
        // Two of four data shards missing, two parity shards present.
        std::vector<Bytes> data={Bytes(24,1),Bytes(24,2),Bytes(24,3),Bytes(24,4)};
        for(std::size_t i=0;i<data.size();++i)for(std::size_t j=0;j<24;++j)data[i][j]=static_cast<std::uint8_t>(i*31+j*7+1);
        const auto parity=fec::parity(data,2);
        std::vector<std::optional<Bytes>> shards{data[0],std::nullopt,data[2],std::nullopt,parity[0],parity[1]};
        assert(fec::reconstruct(shards,4,2,24)&&*shards[1]==data[1]&&*shards[3]==data[3]);
        std::vector<std::optional<Bytes>> short1{data[0],std::nullopt,std::nullopt,std::nullopt,parity[0],parity[1]};
        assert(!fec::reconstruct(short1,4,2,24));
        assert(fec::multiply(0x80,2)==0x1d&&fec::coefficient(0,0,2)!=0);
    }
    {
        FrameAssembler assembler(true);Frame frame;
        constexpr std::size_t payloadBytes=20,offset=12+4+16,shardLength=offset+payloadBytes;
        assembler.setShardLength(shardLength);
        const Bytes au={0,0,0,1,0x40,0x01,0xaa,0xab,0xac,0xad,0,0,1,0x26,0x01,0xbb,0xcc,0xcd,0xce,0xcf,0xd0,0xd1,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xdb};
        Bytes whole={0x01,8,0,1,0x10,0x20,0x30,0x40};whole.insert(whole.end(),au.begin(),au.end());
        assert(whole.size()==40);
        // Three data shards; the middle (full-size) one is lost and repaired from parity.
        auto packet=[&](unsigned shard,std::uint8_t flags,const Bytes& payload){
            Bytes p={0x90,96,0,static_cast<std::uint8_t>(50+shard),0,0,0,1,0,0,0,9,0xbe,0xde,0,4};
            const auto e=nv(40+shard,30,flags,0,0,shard,3,50);p.insert(p.end(),e.begin(),e.end());
            p.insert(p.end(),payload.begin(),payload.end());p.resize(shardLength,0);return p;
        };
        const Bytes p0(whole.begin(),whole.begin()+20),p1(whole.begin()+20,whole.end()),p2={0,0,1,0x26,0x01,0xee};
        const std::vector<Bytes> data={packet(0,0x05,p0),packet(1,0x01,p1),packet(2,0x03,p2)};
        auto parity=fec::parity(data,2);
        // Parity packets carry their own RTP envelope and NV coordinates (packet and frame
        // index, block byte, FEC word); the flags bytes and the payload are parity.
        for(unsigned i=0;i<2;++i) {
            Bytes envelope={0x90,96,0,static_cast<std::uint8_t>(53+i),0,0,0,1,0,0,0,9,0xbe,0xde,0,4};
            std::copy(envelope.begin(),envelope.end(),parity[i].begin());
            const auto e=nv(43+i,30,0x01,0,0,3+i,3,50);
            std::copy(e.begin(),e.begin()+8,parity[i].begin()+16);parity[i][16+11]=e[11];std::copy(e.begin()+12,e.end(),parity[i].begin()+28);
        }
        assert(!assembler.push(parseNv(nv(40,30,0x05,0,0,0,3,50)),500,p0.data(),p0.size(),frame,data[0].data(),data[0].size(),offset));
        assert(!assembler.push(parseNv(nv(42,30,0x03,0,0,2,3,50)),502,p2.data(),p2.size(),frame,data[2].data(),data[2].size(),offset));
        assert(assembler.push(parseNv(nv(43,30,0x01,0,0,3,3,50)),503,parity[0].data()+offset,payloadBytes,frame,parity[0].data(),parity[0].size(),offset));
        Bytes expected=au;expected.insert(expected.end(),p2.begin(),p2.end());
        assert(frame.index==30&&frame.bytes==expected&&assembler.fecRepaired==1&&assembler.fecBlocksRepaired==1&&assembler.fecPackets==1);
    }
    {   // One data shard + one parity shard: the frame comes back from parity alone, boundaries included.
        FrameAssembler assembler(true);Frame frame;
        constexpr std::size_t offset=12+4+16,shardLength=offset+24;assembler.setShardLength(shardLength);
        const Bytes au={0,0,0,1,0x40,0x01,0xaa,0,0,1,0x26,0x01,0xbb,0xcc,0xdd,0xee}; // fills the 24-byte shard
        Bytes payload={0x01,8,0,1,0,0,0,0};payload.insert(payload.end(),au.begin(),au.end());
        Bytes data0={0x90,96,0,60,0,0,0,1,0,0,0,9,0xbe,0xde,0,4};const auto e0=nv(60,31,0x07,0,0,0,1,50);
        data0.insert(data0.end(),e0.begin(),e0.end());data0.insert(data0.end(),payload.begin(),payload.end());data0.resize(shardLength,0);
        auto parity=fec::parity({data0},1)[0];
        const Bytes envelope={0x90,96,0,61,0,0,0,1,0,0,0,9,0xbe,0xde,0,4};std::copy(envelope.begin(),envelope.end(),parity.begin());
        const auto e1=nv(61,31,0x01,0,0,1,1,50);
        std::copy(e1.begin(),e1.begin()+8,parity.begin()+16);parity[16+11]=e1[11];std::copy(e1.begin()+12,e1.end(),parity.begin()+28);
        assert(assembler.push(parseNv(nv(61,31,0x01,0,0,1,1,50)),601,parity.data()+offset,24,frame,parity.data(),parity.size(),offset));
        assert(frame.index==31&&frame.bytes==au&&frame.keyframe&&frame.packets==0&&assembler.fecRepaired==1);
    }
    {   // Pending frames stay bounded on the data path; late shards of frames in the window still count.
        FrameAssembler assembler(true);Frame frame;
        const Bytes au={0,0,0,1,0x26,0x01,0xbb};Bytes whole={0x01,8,0,1,0,0,0,0};whole.insert(whole.end(),au.begin(),au.end());
        const Bytes head(whole.begin(),whole.begin()+8),tail(whole.begin()+8,whole.end());
        for(std::uint32_t i=0;i<40;++i)assert(!assembler.push(parseNv(nv(1000+2*i,100+i,0x05,0,0,0,0,0)),1000+2*i,head.data(),head.size(),frame));
        assert(assembler.dropped==40-16&&assembler.stale==0);
        assert(!assembler.push(parseNv(nv(1000,100,0x05,0,0,0,0,0)),1000,head.data(),head.size(),frame)&&assembler.stale==1); // older than the window
        assert(assembler.push(parseNv(nv(1000+2*30+1,130,0x03,0,0,0,0,0)),1000+2*30+1,tail.data(),tail.size(),frame)&&frame.index==130&&frame.bytes==au);
        // Completeness needs every sequence first..last: a stray packet beyond the end fills no gap.
        assert(!assembler.push(parseNv(nv(2000,200,0x05,0,0,0,0,0)),2000,head.data(),head.size(),frame));
        assert(!assembler.push(parseNv(nv(2005,200,0x01,0,0,0,0,0)),2005,tail.data(),tail.size(),frame));
        assert(!assembler.push(parseNv(nv(2002,200,0x03,0,0,0,0,0)),2002,tail.data(),tail.size(),frame));
        assert(assembler.push(parseNv(nv(2001,200,0x01,0,0,0,0,0)),2001,Bytes{}.data(),0,frame)&&frame.index==200&&frame.bytes==au);
        // A unit that is only an access-unit delimiter is not a picture.
        const Bytes aud={0x01,8,0,1,0,0,0,0,0,0,0,1,0x46,0x01,0x10};const auto malformed=assembler.malformed;
        assert(!assembler.push(parseNv(nv(3000,300,0x07,0,0,0,0,0)),3000,aud.data(),aud.size(),frame)&&assembler.malformed==malformed+1);
        Bytes picture=whole;picture.insert(picture.end(),{0,0,0,1,0x46,0x01,0x10});
        assert(assembler.push(parseNv(nv(3001,301,0x07,0,0,0,0,0)),3001,picture.data(),picture.size(),frame)&&frame.bytes==au);
    }
    {   // NACK hold: frame 5 (two data shards 107/108 + parity 109, FEC 20 %) loses 108 and its parity;
        // frame 6 (110, + parity 111) completes. With a hold, 6 waits and 108 is asked for.
        const Bytes au={0,0,0,1,0x26,0x01,0xbb,0xcc};Bytes whole={0x01,8,0,1,0,0,0,0};whole.insert(whole.end(),au.begin(),au.end());
        const Bytes h0(whole.begin(),whole.begin()+8),h1(whole.begin()+8,whole.end());
        // A due request that the transport accepted.
        auto sent=[](FrameAssembler& a,std::uint64_t now,std::uint64_t retry,unsigned attempts,std::size_t max=64){
            auto r=a.nackDue(now,retry,attempts,max);if(!r.sequences.empty())a.nackSent(r,now);return r;};
        auto setup=[&](FrameAssembler& a,std::uint64_t hold){Frame f;a.setNackHold(hold);a.setNow(1000);
            assert(!a.push(parseNv(nv(107,5,0x05,0,0,0,2,20)),107,h0.data(),h0.size(),f));
            const bool out=a.push(parseNv(nv(110,6,0x07,0,0,0,1,20)),110,whole.data(),whole.size(),f);
            assert(out==!hold);if(out)assert(f.index==6&&f.bytes==au);};
        {   // Retransmission arrives: 5 then 6, in order; nothing dropped.
            FrameAssembler a(true);Frame f;setup(a,52000);
            assert(a.nackHeld==1&&a.dropped==0&&!a.next(f));
            auto r=sent(a,2000,34000,2);
            assert(r.frame==5&&r.sequences==std::vector<std::uint64_t>{108}&&r.attempt==1&&r.heldUs==1000&&a.nackRequests==1&&a.nackPackets==1);
            assert(sent(a,3000,34000,2).sequences.empty());                       // not before RTT + 4 ms
            assert(sent(a,36000,34000,2).sequences.size()==1);                   // second attempt
            assert(sent(a,80000,34000,2).sequences.empty());                      // attempts used up
            a.setNow(40000);
            assert(a.push(parseNv(nv(108,5,0x03,0,0,1,2,20)),108,h1.data(),h1.size(),f)&&f.index==5&&f.bytes==au);
            assert(a.next(f)&&f.index==6&&!a.next(f));
            FrameAssembler::NackOutcome o;
            assert(a.nackOutcome(o)&&o.recovered&&o.frame==5&&o.heldUs==39000&&o.requested==1&&o.retransmitted==1&&!a.nackOutcome(o));
            assert(a.nackRecovered==1&&a.nackRetransmitted==1&&a.nackExpired==0&&a.dropped==0&&a.completed==2);
        }
        {   // Nothing comes back: at the deadline 5 is dropped and 6 goes out; a late 108 is stale.
            FrameAssembler a(true);Frame f;setup(a,52000);
            assert(sent(a,1000,34000,1).sequences.size()==1);
            a.poll(52999);assert(!a.next(f));
            a.poll(53000);assert(a.next(f)&&f.index==6&&a.dropped==1&&a.nackExpired==1);
            FrameAssembler::NackOutcome o;assert(a.nackOutcome(o)&&!o.recovered&&o.frame==5&&o.requested==1&&o.retransmitted==0);
            assert(!a.push(parseNv(nv(108,5,0x03,0,0,1,2,20)),108,h1.data(),h1.size(),f)&&a.stale==1);
        }
        {   // No hold (default, channel closed): the old drop-on-newer behaviour.
            FrameAssembler a(true);setup(a,0);
            assert(a.dropped==1&&a.nackHeld==0&&sent(a,5000,0,3).sequences.empty());
        }
        {   // Parity that FEC cannot use is not asked for; a wholly lost block is asked for whole.
            // Frame 7: block 0 = 200,201 data + 202 parity (received 200 only), block 1 = 203..205 lost;
            // frame 8 starts at 206.
            FrameAssembler a(true);Frame f;a.setNackHold(52000);a.setNow(0);
            assert(!a.push(parseNv(nv(200,7,0x05,0,1,0,2,20)),200,h0.data(),h0.size(),f));
            assert(!a.push(parseNv(nv(206,8,0x07,0,0,0,1,20)),206,whole.data(),whole.size(),f));
            const auto r=sent(a,0,0,3);
            assert(r.frame==7&&r.sequences==(std::vector<std::uint64_t>{201,203,204,205}));
            assert(sent(a,10,0,3,2).sequences==(std::vector<std::uint64_t>{201,203})); // packet cap
        }
        {   // Frame 13 (500/501 data + 502 parity) completes before its parity; frame 14 loses block 0
            // (503/504 + 505) and gets 507 of block 1 (506/507 + 508); frame 15 starts at 509.
            // The range starts after 13's declared parity, not after its last data shard.
            FrameAssembler a(true);Frame f;a.setNackHold(52000);a.setNow(0);
            assert(!a.push(parseNv(nv(500,13,0x05,0,0,0,2,20)),500,h0.data(),h0.size(),f));
            assert(a.push(parseNv(nv(501,13,0x03,0,0,1,2,20)),501,h1.data(),h1.size(),f)&&f.index==13);
            assert(!a.push(parseNv(nv(507,14,0x03,1,1,1,2,20)),507,h1.data(),h1.size(),f));
            assert(!a.push(parseNv(nv(509,15,0x07,0,0,0,1,20)),509,whole.data(),whole.size(),f));
            assert(sent(a,0,0,3).sequences==(std::vector<std::uint64_t>{503,504,505,506}));
        }
        {   // Block 0's coordinates bound the frame even when the previous frame left no span:
            // frame 16 gets 601 (shard 1 of 600/601 + 602) only; frame 17 starts at 603.
            FrameAssembler a(true);Frame f;a.setNackHold(52000);a.setNow(0);
            assert(!a.push(parseNv(nv(601,16,0x03,0,0,1,2,20)),601,h1.data(),h1.size(),f));
            assert(!a.push(parseNv(nv(603,17,0x07,0,0,0,1,20)),603,whole.data(),whole.size(),f));
            assert(sent(a,0,0,3).sequences==std::vector<std::uint64_t>{600});
        }
        {   // Unsharded frame 9 (300 start .. 303 end) misses 301; frame 10 (304) completes.
            FrameAssembler a(true);Frame f;a.setNackHold(52000);a.setNow(0);
            assert(!a.push(parseNv(nv(300,9,0x05,0,0,0,0,0)),300,h0.data(),h0.size(),f));
            assert(!a.push(parseNv(nv(302,9,0x01,0,0,0,0,0)),302,h0.data(),0,f));
            assert(!a.push(parseNv(nv(303,9,0x03,0,0,0,0,0)),303,h1.data(),h1.size(),f));
            assert(!a.push(parseNv(nv(304,10,0x07,0,0,0,0,0)),304,whole.data(),whole.size(),f));
            assert(sent(a,0,0,3).sequences==std::vector<std::uint64_t>{301});
            assert(a.push(parseNv(nv(301,9,0x01,0,0,0,0,0)),301,h0.data(),0,f)&&f.index==9&&f.bytes==au&&a.next(f)&&f.index==10);
        }
        {   // Nothing to name (every shard there, start flag never seen): dropped at once, no hold.
            FrameAssembler a(true);Frame f;a.setNackHold(52000);a.setNow(0);
            assert(!a.push(parseNv(nv(400,11,0x03,0,0,0,1,20)),400,whole.data(),whole.size(),f));
            assert(a.push(parseNv(nv(402,12,0x07,0,0,0,1,20)),402,whole.data(),whole.size(),f)&&f.index==12);
            assert(a.nackUnknown==1&&a.nackHeld==0&&a.dropped==1);
        }
        {   // Refused send (SCTP full): nackDue() counts nothing and stays due; only nackSent() uses the attempt.
            FrameAssembler a(true);Frame f;setup(a,52000);
            const auto r=a.nackDue(2000,34000,1);
            assert(r.frame==5&&r.sequences==std::vector<std::uint64_t>{108}&&r.attempt==1&&a.nackRequests==0&&a.nackPackets==0);
            assert(a.nackDue(2500,34000,1).sequences==r.sequences);                       // still due after the refusal
            a.nackSent(r,2500);assert(a.nackRequests==1&&a.nackPackets==1&&a.nackDue(3000,0,1).sequences.empty()); // attempt used
            assert(a.nackDue(53000,0,3).sequences.empty());                               // past the hold deadline: never
        }
        {   // Deadline before insertion: a shard at 52,999 us (held since 1,000) completes the frame,
            // one at 53,000 finds it dropped, without any poll() in between.
            FrameAssembler a(true);Frame f;setup(a,52000);
            a.setNow(52999);
            assert(a.push(parseNv(nv(108,5,0x03,0,0,1,2,20)),108,h1.data(),h1.size(),f)&&f.index==5&&a.next(f)&&f.index==6&&a.nackExpired==0);
            FrameAssembler b(true);setup(b,52000);
            b.setNow(53000);
            assert(b.push(parseNv(nv(108,5,0x03,0,0,1,2,20)),108,h1.data(),h1.size(),f)&&f.index==6&&!b.next(f));
            assert(b.nackExpired==1&&b.dropped==1&&b.stale==1);
        }
        {   // A frame-index gap stops the range: frame 30 (99 + parity 100) left, frame 31 never arrived
            // (101..199), frame 32 has 200 of 200/201 + 202, frame 33 starts at 203. Only 201 is asked.
            FrameAssembler a(true);Frame f;a.setNackHold(52000);a.setNow(0);
            assert(a.push(parseNv(nv(99,30,0x07,0,0,0,1,20)),99,whole.data(),whole.size(),f)&&f.index==30);
            assert(!a.push(parseNv(nv(200,32,0x05,0,0,0,2,20)),200,h0.data(),h0.size(),f));
            assert(!a.push(parseNv(nv(203,33,0x07,0,0,0,1,20)),203,whole.data(),whole.size(),f));
            assert(sent(a,0,0,3).sequences==std::vector<std::uint64_t>{201});
        }
        {   // Known missing shards first: frame 39 (198 + parity 199) left; frame 40 lost block 0
            // (200..299 inferred) and has 300 of block 1 (300/301 + 302); frame 41 starts at 303.
            // The 64-packet budget keeps 301 and spends the rest on the inferred range.
            FrameAssembler a(true);Frame f;a.setNackHold(52000);a.setNow(0);
            assert(a.push(parseNv(nv(198,39,0x07,0,0,0,1,20)),198,whole.data(),whole.size(),f)&&f.index==39);
            assert(!a.push(parseNv(nv(300,40,0x05,1,1,0,2,20)),300,h0.data(),h0.size(),f));
            assert(!a.push(parseNv(nv(303,41,0x07,0,0,0,1,20)),303,whole.data(),whole.size(),f));
            const auto r=sent(a,0,0,3);
            assert(r.sequences.size()==64&&r.sequences.front()==200&&r.sequences[62]==262&&r.sequences.back()==301);
        }
        {   // 32-bit frame-index wrap: 0xffffffff (missing 501) is older than 0 (complete). 0 is held
            // behind it, the request names 0xffffffff, and the retransmission releases both in order.
            FrameAssembler a(true);Frame f;a.setNackHold(52000);a.setNow(0);
            assert(!a.push(parseNv(nv(500,0xffffffffu,0x05,0,0,0,2,20)),500,h0.data(),h0.size(),f));
            assert(!a.push(parseNv(nv(503,0,0x07,0,0,0,1,20)),503,whole.data(),whole.size(),f)&&a.nackHeld==1);
            const auto r=sent(a,0,0,3);assert(r.frame==0xffffffffu&&r.sequences==std::vector<std::uint64_t>{501});
            assert(a.push(parseNv(nv(501,0xffffffffu,0x03,0,0,1,2,20)),501,h1.data(),h1.size(),f)&&f.index==0xffffffffu&&a.next(f)&&f.index==0);
        }
    }
    Bytes annexb={0x47,0x53,0,1,0,0,0,1,0x67,0x42};int type=-1;
    assert(stripFrameHeader(annexb,type)&&type==1&&annexb.size()==6&&keyframe(Bytes{0,0,0,1,0x65,0x88},false));
    std::puts("classic media: SRTP-GCM KDF/decrypt, SRTCP RR, STUN, SDP/ANNOUNCE negotiation (HDR), HDR SEI and frame assembly passed");
}
