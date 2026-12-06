// SPDX-License-Identifier: GPL-3.0-or-later
// classic_audio: RFC 3711 B.2/B.3 vectors, an SRTP round trip with rollover, tampering and
// padding, and DTLS-SRTP key export between two classic_dtls endpoints (client and seat).
#include "classic_audio.hpp"
#include "classic_dtls.hpp"
#include <cctype>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
namespace audio=opennow::classic::audio;
namespace dtls=opennow::classic::dtls;
namespace media=opennow::classic::media;
namespace {
audio::Bytes hex(const char* text){audio::Bytes b;for(std::size_t i=0;text[i]&&text[i+1];i+=2)b.push_back(static_cast<std::uint8_t>(std::stoul(std::string(text+i,2),nullptr,16)));return b;}
audio::Bytes rtp(std::uint16_t sequence,std::uint32_t timestamp,std::uint32_t ssrc,std::uint8_t pt=audio::opusPayload,bool padding=false) {
    return {static_cast<std::uint8_t>(padding?0xa0:0x80),pt,static_cast<std::uint8_t>(sequence>>8),static_cast<std::uint8_t>(sequence),
            static_cast<std::uint8_t>(timestamp>>24),static_cast<std::uint8_t>(timestamp>>16),static_cast<std::uint8_t>(timestamp>>8),static_cast<std::uint8_t>(timestamp),
            static_cast<std::uint8_t>(ssrc>>24),static_cast<std::uint8_t>(ssrc>>16),static_cast<std::uint8_t>(ssrc>>8),static_cast<std::uint8_t>(ssrc)};
}
}
int main() {
    {   // RFC 3711 B.3 key derivation.
        std::uint8_t key[16],salt[14];
        std::memcpy(key,hex("E1F97A0D3E018BE0D64FA32C06DE4139").data(),16);std::memcpy(salt,hex("0EC675AD498AFEEBB6960B3AABE6").data(),14);
        audio::CmKeys k;assert(audio::deriveCm(key,salt,10,k));
        assert(audio::Bytes(k.cipher,k.cipher+16)==hex("C61E7A93744F39EE10734AFE3FF7A087"));
        assert(audio::Bytes(k.salt,k.salt+14)==hex("30CBBC08863D8C85D49DB34A9AE1"));
        assert(audio::Bytes(k.auth,k.auth+20)==hex("CEBE321F6FF7716B6FD4AB49AF256A156D38BAA4"));
        assert(!audio::deriveCm(key,salt,8,k));
    }
    {   // RFC 3711 B.2 AES-CM keystream: salt F0..FD, SSRC 0, index 0.
        audio::CmKeys k;std::memcpy(k.cipher,hex("2B7E151628AED2A6ABF7158809CF4F3C").data(),16);std::memcpy(k.salt,hex("F0F1F2F3F4F5F6F7F8F9FAFBFCFD").data(),14);
        audio::Bytes stream(48,0);audio::cmTransform(k,0,0,stream.data(),stream.size());
        assert(stream==hex("E03EAD0935C95E80E166B16DD92B4EB4D23513162B02D0F72A43A2FE4A5F97AB41E95B3BB0A2E8DD477901E4FCA894C0"));
    }
    {   // Round trip, rollover, replay, tampering, wrong key, padding.
        std::uint8_t material[60];for(int i=0;i<60;++i)material[i]=static_cast<std::uint8_t>(i*7+3);
        audio::CmKeys seatSend,clientReceive,clientSend;
        assert(audio::sendKeys(material,false,10,seatSend)&&audio::receiveKeys(material,true,10,clientReceive)&&audio::sendKeys(material,true,10,clientSend));
        assert(!std::memcmp(seatSend.cipher,clientReceive.cipher,16)&&std::memcmp(seatSend.cipher,clientSend.cipher,16));
        audio::CmReceiver receiver(clientReceive);
        const audio::Bytes opus{0xfc,0xff,0xfe,0x01,0x02,0x03};
        media::Rtp h;audio::Bytes out;
        auto packet=audio::protect(seatSend,rtp(65534,960,0x1234),opus,0);
        assert(packet.size()==12+opus.size()+10&&audio::Bytes(packet.begin()+12,packet.end()-10)!=opus);
        assert(receiver.unprotect(packet.data(),packet.size(),h,out)&&out==opus&&h.sequence==65534&&h.payloadType==111&&h.timestamp==960&&h.ssrc==0x1234);
        assert(!receiver.unprotect(packet.data(),packet.size(),h,out)&&receiver.replayed==1);
        packet=audio::protect(seatSend,rtp(65535,1920,0x1234),opus,0);assert(receiver.unprotect(packet.data(),packet.size(),h,out)&&out==opus);
        packet=audio::protect(seatSend,rtp(0,2880,0x1234),opus,1); // rollover counter 1
        assert(receiver.unprotect(packet.data(),packet.size(),h,out)&&out==opus&&h.sequence==0);
        packet=audio::protect(seatSend,rtp(1,3840,0x1234),opus,1);packet[14]^=1;
        assert(!receiver.unprotect(packet.data(),packet.size(),h,out)&&receiver.authFailed==1);
        packet=audio::protect(clientSend,rtp(2,4800,0x1234),opus,1);
        assert(!receiver.unprotect(packet.data(),packet.size(),h,out)&&receiver.authFailed==2);
        audio::Bytes padded=opus;padded.insert(padded.end(),{0,0,3});
        packet=audio::protect(seatSend,rtp(3,5760,0x1234,audio::redPayload,true),padded,1);
        assert(receiver.unprotect(packet.data(),packet.size(),h,out)&&out==opus&&h.payloadType==63);
        audio::CmKeys short32;assert(audio::sendKeys(material,false,4,short32));
        audio::CmKeys receive32;assert(audio::receiveKeys(material,true,4,receive32));
        audio::CmReceiver r32(receive32);packet=audio::protect(short32,rtp(9,0,7),opus,0);
        assert(packet.size()==12+opus.size()+4&&r32.unprotect(packet.data(),packet.size(),h,out)&&out==opus);
    }
    {   // DTLS-SRTP export: both ends derive the same 60 bytes; what the seat sends the client reads.
        dtls::Endpoint client,seat;std::string fc,fs,error;
        assert(client.init(true,fc,error)&&seat.init(false,fs,error));
        std::uint64_t now=0;
        for(int round=0;round<200&&(client.state()!=dtls::State::connected||seat.state()!=dtls::State::connected);++round) {
            std::vector<dtls::Bytes> a,b;client.step(now,a);for(const auto& r:a)seat.input(r.data(),r.size());
            seat.step(now,b);for(const auto& r:b)client.input(r.data(),r.size());now+=10;
        }
        assert(client.state()==dtls::State::connected&&seat.state()==dtls::State::connected);
        assert(client.srtpTagLength()==10&&seat.srtpTagLength()==10);
        std::uint8_t mc[60],ms[60];assert(client.srtpMaterial(mc)&&seat.srtpMaterial(ms)&&!std::memcmp(mc,ms,60));
        audio::CmKeys send,receive;assert(audio::sendKeys(ms,false,seat.srtpTagLength(),send)&&audio::receiveKeys(mc,true,client.srtpTagLength(),receive));
        audio::CmReceiver receiver(receive);media::Rtp h;audio::Bytes out;
        const auto packet=audio::protect(send,rtp(10,0,0xabcdef01),audio::Bytes{1,2,3,4},0);
        assert(receiver.unprotect(packet.data(),packet.size(),h,out)&&out==(audio::Bytes{1,2,3,4}));
        dtls::Endpoint idle;std::uint8_t none[60];assert(!idle.srtpMaterial(none)&&idle.srtpTagLength()==0);
    }
    {   // Fingerprint pin (DESCRIBE dtlsFingerprint): a matching pin connects; a different or missing
        // one fails the handshake before application data or SRTP keys; a close after connect fails
        // the endpoint so nothing keeps writing to it.
        auto handshake=[](dtls::Endpoint& client,dtls::Endpoint& seat){
            std::uint64_t now=0;
            for(int round=0;round<200&&client.state()==dtls::State::handshake;++round) {
                std::vector<dtls::Bytes> a,b;client.step(now,a);for(const auto& r:a)seat.input(r.data(),r.size());
                seat.step(now,b);for(const auto& r:b)client.input(r.data(),r.size());now+=10;
            }
        };
        for(int pinCase=0;pinCase<3;++pinCase) {
            dtls::Endpoint client,seat;std::string fc,fs,error;
            assert(client.init(true,fc,error)&&seat.init(false,fs,error));
            std::string pin=pinCase==0?"sha-256 "+fs:pinCase==1?fc:"";
            if(pinCase==0)for(auto& ch:pin)ch=static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            client.expectPeer(pin);
            handshake(client,seat);
            std::uint8_t material[60];std::vector<dtls::Bytes> out;std::uint8_t buffer[64];
            if(pinCase==0) {
                assert(client.state()==dtls::State::connected&&client.srtpMaterial(material));
                const std::uint8_t hello[]={1,2,3};assert(seat.write(hello,sizeof(hello),out));
                for(const auto& r:out){client.input(r.data(),r.size());}out.clear();
                assert(client.read(buffer,sizeof(buffer),out)==3);
                // The largest SCTP packet (classic_sctp maxPacket) fits one record under the DTLS MTU.
                const std::vector<std::uint8_t> packet(1100,7);assert(seat.write(packet.data(),packet.size(),out)&&out.size()==1&&out[0].size()<=1200);
                for(const auto& r:out){client.input(r.data(),r.size());}out.clear();
                std::uint8_t large[2048];assert(client.read(large,sizeof(large),out)==1100);
                seat.close(out);assert(seat.state()==dtls::State::failed);
                for(const auto& r:out){client.input(r.data(),r.size());}out.clear();
                assert(client.read(buffer,sizeof(buffer),out)<0&&client.state()==dtls::State::failed&&!client.write(hello,sizeof(hello),out));
            } else {
                assert(client.state()==dtls::State::failed&&client.lastError()==dtls::errorPeerFingerprint);
                assert(!client.srtpMaterial(material)&&client.srtpTagLength()==0&&client.read(buffer,sizeof(buffer),out)<0);
            }
        }
    }
    std::puts("classic audio SRTP passed");
}
