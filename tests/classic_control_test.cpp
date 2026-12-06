// SPDX-License-Identifier: GPL-3.0-or-later
// Byte vectors from upstream OpenNOW f9f59c83 nvst_control.rs / nvst_input.rs tests and the
// nvst_bandwidth.rs packet-train test; recovery cases mirror nvst_invalidation.rs.
#include "classic_control.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
using namespace opennow::classic::control;
namespace {
Bytes hex(const char* t){Bytes out;for(std::size_t i=0;t[i]&&t[i+1];i+=2){unsigned v;std::sscanf(t+i,"%2x",&v);out.push_back(static_cast<std::uint8_t>(v));}return out;}
}
int main() {
    assert(keepalive(0)==hex("0002040000000000"));
    assert(idrRequest()==hex("020302000000"));
    assert(frameInvalidation(0x0102030405060708ull,0x11223344,7)==hex("01031800" "0807060504030201" "4433221100000000" "0700000000000000"));
    assert(frameInvalidation(41,43,0)==hex("010318002900000000000000"
                                            "2b00000000000000"
                                            "0000000000000000"));
    const auto chain=activationChain(20102193);
    assert(chain.size()==8);
    assert(chain[0]==hex("0b020c00000000000100000000000000"));
    assert(chain[1]==hex("0d02300023000000000132bc31220c0000001a000000000014000000000000000000000000000000550000000000000000000000"));
    assert(chain[2]==hex("0803010001"));
    assert(chain[3]==hex("0d03010001"));
    assert(chain[4]==hex("20030c00000000001300000000000000"));
    assert(chain[5]==hex("21030c00000000000000000000000000"));
    assert(chain[6]==hex("0b020c00000000000100000001000000"));
    assert(chain[7]==hex("06022800000000240e000000000000060d0000000100000000000000000000000000000031bc320100000000"));
    {
        QosReport r;r.sequence=6;r.senderFrame=2;r.bytesReceived=244808;r.clientTime90khz=1818674;
        assert(r.command()==hex("0702340007000000000000000600000002000000000000000000000000000000"
                                "0000e803e803000032c01b00000000000000000000000000"));
    }
    {
        const auto ack=frameAck(42,20320.16,15168);
        assert(ack.size()==106&&ack[0]==0x04&&ack[1]==0x02&&ack[2]==102&&ack[4]==1&&ack[6]==9&&ack[8]==42);
        double ms;std::memcpy(&ms,ack.data()+4+12,8);assert(ms==20320.16);
        float minus;std::memcpy(&minus,ack.data()+4+20,4);assert(minus==-1.0f);
        std::uint32_t bytes;std::memcpy(&bytes,ack.data()+4+72,4);assert(bytes==15168);
        const auto none=frameAck(1,std::nullopt,7);for(int i=16;i<24;++i)assert(none[i]==0);
    }
    {
        const std::uint8_t a[]={0x0e,0x02,0x02,0x00,0x03,0x00},b[]={0x0e,0x02,0x03,0x00},c[]={0x0e,0x03},d[]={0x0e,0x02},e[]={1},
                           f[]={0x01,0x01,0x00,0x00,0x0e,0x02,0x02,0x00,0x03,0x00};
        assert(inputProtocolVersion(a,6)==3&&inputProtocolVersion(b,4)==3&&inputProtocolVersion(c,2)==0x030e&&inputProtocolVersion(d,2)==2);
        assert(!inputProtocolVersion(e,1)&&inputProtocolVersion(f,10)==3);
        assert(describe(a,6)=="0x020e/2");
        assert(describe(f,10)=="0x0101/0 0x020e/2");
        assert(describe(e,1)=="raw bytes=1 first=01");
    }
    {
        // nvst_bandwidth.rs packet_train_reports_measured_capacity_after_one_hundred_frames.
        BandwidthEstimator estimator;
        for(std::uint32_t frame=0;frame<=100;++frame) {
            const std::uint64_t at=std::uint64_t(frame)*20000;const std::uint32_t timestamp=90000+frame*1800;
            for(std::uint32_t part=0;part<3;++part)estimator.observe(frame,frame*3+part,timestamp,200,part==0,part==2,at+part*500);
        }
        const auto r=estimator.report(2001000);
        assert(r.minimumServerTime==270090);
        assert(r.estimateKbps==4800);
        assert(r.utilizationPercent==5);
        assert(r.queueDelayUs==1000);
        assert(r.jitterUs>0&&r.lossyFrames==0&&r.minimumServerTime!=r.medianServerTime);
    }
    {
        // The live failure: frames 1,2,3 then 6. Frames 6.. are withheld, RFI 4..5 is due at
        // once and every 100 ms, the IDR backstop after 250 ms; a RefPicI frame clears it.
        Recovery r;
        assert(r.admit(1,2,true,false,0)&&r.admit(2,1,false,false,1000)&&r.admit(3,1,false,false,2000));
        assert(!r.admit(6,1,false,false,3000)&&r.gaps==1&&r.withheld==1);
        auto due=r.rfiDue(3000);assert(due&&due->first==4&&due->second==5);
        assert(!r.rfiDue(50000));
        assert(!r.admit(7,1,false,false,60000));
        assert(r.rfiDue(110000));
        assert(!r.idrDue(200000));
        r.rfiDue(260000);assert(r.keyframeNeeded()&&r.backstops==1);
        assert(r.idrDue(260000)&&!r.idrDue(300000)&&r.idrDue(360000));
        assert(r.admit(8,5,false,false,400000)&&r.recoveredRefPicI==1&&!r.invalidating());
        assert(r.keyframeNeeded()); // still armed: only a keyframe clears the IDR request
        assert(r.admit(9,2,true,false,410000)&&!r.keyframeNeeded()&&!r.idrDue(500000));
        // Decoder rejection asks for a keyframe directly.
        r.requestKeyframe(600000);assert(r.idrDue(600000)&&r.keyframeRequests==2);
        // Without frame types a loss asks for a keyframe.
        Recovery untyped;untyped.admit(1,-1,true,false,0);untyped.lose(10);assert(untyped.keyframeNeeded());
        // An active episode ended by an untyped IDR (no frame descriptor) does not ask for another one;
        // an untyped P frame still does.
        Recovery episode;assert(episode.admit(1,2,true,false,0)&&!episode.admit(4,1,false,false,1000)&&episode.invalidating());
        assert(episode.admit(5,-1,true,false,2000)&&!episode.invalidating()&&!episode.keyframeNeeded()&&!episode.idrDue(3000));
        assert(!episode.admit(8,1,false,false,4000)&&episode.admit(9,-1,false,false,5000)&&episode.keyframeNeeded());
    }
    {
        // NACK v2 0x0317: upstream nvst_control.rs byte vectors.
        assert(nack(0,{0x1234})==hex("17030d0002000134120000000000000000"));
        assert(nack(7,{0x1234,0x1235,0x1274,0x1275})==hex("170317000207023412010000000000008075120000000000000000"));
        assert(nack(0,{65534,65535,0,62,63})==hex("17031700020002feff03000000000000803f000000000000000000"));
        assert(nack(0,{}).empty()&&nack(0,std::vector<std::uint16_t>(maxNackPackets+1,0)).empty());
        std::vector<std::uint16_t> contiguous;for(std::uint16_t i=0;i<64;++i)contiguous.push_back(i);
        assert(nack(0,contiguous)==hex("17030d000200010000ffffffffffffff7f"));
        std::vector<std::uint16_t> sparse;for(std::uint16_t i=0;i<64;++i)sparse.push_back(static_cast<std::uint16_t>(i*65));
        const auto wide=nack(0,sparse);
        assert(wide.size()==4+643&&wide[0]==0x17&&wide[1]==3&&wide[2]==0x83&&wide[3]==2&&wide[4]==2&&wide[5]==0&&wide[6]==64);
        for(std::size_t i=0;i<64;++i) {
            const auto* record=wide.data()+7+i*10;
            assert((record[0]|record[1]<<8)==sparse[i]);for(int k=2;k<10;++k)assert(record[k]==0);
        }
        // Round trip: the decoder gives back exactly the requested sequences (wrap included).
        for(const std::uint16_t base:{std::uint16_t{0},std::uint16_t{1},std::uint16_t{32767},std::uint16_t{65534},std::uint16_t{65535}})
            for(const std::uint16_t step:{std::uint16_t{1},std::uint16_t{2},std::uint16_t{64},std::uint16_t{65},std::uint16_t{4095}})
                for(std::size_t count=1;count<=maxNackPackets;count+=7) {
                    std::vector<std::uint16_t> missing;for(std::size_t i=0;i<count;++i)missing.push_back(static_cast<std::uint16_t>(base+i*step));
                    const auto bytes=nack(3,missing);const auto back=parseNack(bytes.data(),bytes.size());
                    assert(back&&back->version==2&&back->stream==3&&back->sequences==missing);
                }
        // Malformed records are refused.
        auto bad=nack(0,{5,6});assert(parseNack(bad.data(),bad.size()));
        assert(!parseNack(bad.data(),bad.size()-1));
        bad[6]=2;assert(!parseNack(bad.data(),bad.size()));
        const auto qos=QosReport{}.command();assert(!parseNack(qos.data(),qos.size()));
        // Timing (upstream take_nack): unknown RTT = 30 ms -> one request; 10 ms -> 3 (clamped), 20 ms -> 2, every RTT + 4 ms.
        auto t=nackTiming(std::nullopt);assert(t.retryUs==34000&&t.attempts==1);
        t=nackTiming(10000);assert(t.retryUs==14000&&t.attempts==3);
        t=nackTiming(20000);assert(t.retryUs==24000&&t.attempts==2);
        t=nackTiming(100000);assert(t.retryUs==104000&&t.attempts==1);
        t=nackTiming(0);assert(t.attempts==3);
    }
    {
        // 0x010a: a JSON envelope; only the type and the recipient are logged, never the data.
        const std::string json=R"({"messageType":"SESSION_LENGTH_TIMER","dataType":"application/json","messageRecipient" : "GFN_CLIENT_UI",)"
                               R"("data":"{\"secret\":\"x\"}","sizeInBytes":383})";
        const auto* p=reinterpret_cast<const std::uint8_t*>(json.data());
        assert(jsonString(p,json.size(),"messageType")=="SESSION_LENGTH_TIMER");
        assert(jsonString(p,json.size(),"messageRecipient")=="GFN_CLIENT_UI");
        assert(jsonString(p,json.size(),"dataType")=="application?json");
        assert(jsonString(p,json.size(),"missing").empty()&&jsonString(p,json.size(),"sizeInBytes").empty());
        {
            // A string value equal to the key name comes first: the real member is still found.
            const std::string decoy=R"({"note":"messageType","messageType" : "NvExtendedCommandMessage"})";
            assert(jsonString(reinterpret_cast<const std::uint8_t*>(decoy.data()),decoy.size(),"messageType")=="NvExtendedCommandMessage");
        }
        assert(jsonString(p,20,"messageType")=="SESS"&&jsonString(nullptr,0,"messageType").empty());
        const std::string longValue=R"({"messageType":")"+std::string(100,'a')+R"("})";
        assert(jsonString(reinterpret_cast<const std::uint8_t*>(longValue.data()),longValue.size(),"messageType")==std::string(48,'a'));
    }
    std::puts("classic control tests passed (including NACK v2)");
}
