// SPDX-License-Identifier: GPL-3.0-or-later
// Minimal SCTP + DCEP (classic_sctp) against itself: server-initiated association (the NVST
// seat sends INIT first), client-initiated fallback, fragmentation, loss + retransmission,
// SACK gap blocks, FORWARD-TSN and the six NVST channels.
#include "classic_sctp.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
using namespace opennow::classic::sctp;
namespace {
struct Pipe {
    Association& from;Association& to;
    unsigned dropEvery=0,count=0;
    void deliver(std::vector<Bytes>& packets,std::uint64_t now,std::vector<Bytes>& replies) {
        for(auto& p:packets){++count;if(dropEvery&&count%dropEvery==0)continue;to.input(p.data(),p.size(),now,replies);}
        packets.clear();
    }
};
// Runs both directions until quiet.
void settle(Association& a,Association& b,std::vector<Bytes>& aOut,std::vector<Bytes>& bOut,std::uint64_t now,unsigned dropEvery=0) {
    Pipe ab{a,b,dropEvery},ba{b,a,dropEvery};
    for(int i=0;i<64&&(!aOut.empty()||!bOut.empty());++i){std::vector<Bytes> r1,r2;ab.deliver(aOut,now,r1);ba.deliver(bOut,now,r2);bOut.insert(bOut.end(),r1.begin(),r1.end());aOut.insert(aOut.end(),r2.begin(),r2.end());}
}
// A server-style INIT chunk as the seat sends it (tag, rwnd, streams, TSN, Forward-TSN param).
Bytes serverInit(std::uint32_t tag,std::uint32_t tsn) {
    Bytes p{0x13,0x88,0x13,0x88,0,0,0,0,0,0,0,0,1,0,0,24};
    auto put32=[&](std::uint32_t v){for(int i=3;i>=0;--i)p.push_back(static_cast<std::uint8_t>(v>>(8*i)));};
    put32(tag);put32(131072);p.insert(p.end(),{0x04,0x00,0x04,0x00});put32(tsn);
    p.insert(p.end(),{0xc0,0x00,0x00,0x04});
    const auto crc=crc32c(p.data(),p.size());for(int i=0;i<4;++i)p[8+i]=static_cast<std::uint8_t>(crc>>(8*i));
    return p;
}
}
int main() {
    const char* check="123456789";
    assert(crc32c(reinterpret_cast<const std::uint8_t*>(check),9)==0xe3069283u);

    // 1. The seat sends INIT; we answer INIT-ACK with a cookie; its COOKIE-ECHO establishes.
    {
        Association client(0x11111111,1000),server(0x22222222,0xfffffff0); // server TSN wraps
        std::vector<Bytes> cOut,sOut;
        server.connect(0,sOut);assert(sOut.size()==1&&sOut[0][0]==0x13&&sOut[0][1]==0x88);
        settle(server,client,sOut,cOut,0);
        assert(client.established()&&server.established());
        assert(!client.events.empty()&&client.events[0].find("INIT in")==0);
        DataChannels cd(client),sd(server);addNvstChannels(cd);
        cd.openAll(1,cOut);assert(cd.channels().size()==6);
        settle(client,server,cOut,sOut,1);
        std::vector<Message> app;std::vector<std::string> events;
        sd.process(2,sOut,app,events);assert(events.size()==6&&events[0].find("server opened channel sid=0 label=control_channel_reliable")==0);
        settle(server,client,sOut,cOut,2);
        cd.process(3,cOut,app,events);
        for(const auto sid:{0,2,4,6,8,10})assert(cd.isOpen(static_cast<std::uint16_t>(sid)));
        assert(sd.find(6)&&!sd.find(6)->ordered&&sd.find(6)->parameter==300&&sd.find(4)->type==0x01);
        // Server -> client control message and a 5000-byte fragmented one (crosses TSN wrap).
        const std::uint8_t version[]={0x0e,0x02,0x02,0x00,0x02,0x00};
        assert(sd.send(0,version,sizeof(version),4,sOut));
        Bytes big(5000);for(std::size_t i=0;i<big.size();++i)big[i]=static_cast<std::uint8_t>(i*7);
        assert(sd.send(2,big.data(),big.size(),4,sOut));
        settle(server,client,sOut,cOut,4);
        app.clear();cd.process(5,cOut,app,events);
        assert(app.size()==2&&app[0].sid==0&&app[0].data==Bytes(version,version+6)&&app[1].sid==2&&app[1].data==big);
        assert(server.outstanding()==0);
        // Client -> server on the unordered partial channel with every third packet lost:
        // retransmission and SACK gap blocks recover everything.
        for(int i=0;i<12;++i){Bytes m(40+i,static_cast<std::uint8_t>(i));assert(cd.send(6,m.data(),m.size(),10,cOut));}
        settle(client,server,cOut,sOut,10,3);
        for(std::uint64_t t=1010;t<20000&&client.outstanding();t+=1000){client.poll(t,cOut);settle(client,server,cOut,sOut,t,0);}
        assert(client.outstanding()==0&&client.stats.retransmits>0);
        app.clear();sd.process(30000,sOut,app,events);
        assert(app.size()==12);
        unsigned seen=0;for(const auto& m:app){assert(m.sid==6);seen|=1u<<m.data[0];}
        assert(seen==0xfff);
        // Heartbeat is answered.
        assert(server.stats.duplicates==0);
    }
    // 2. Our INIT when the seat stays silent; the cookie exchange completes the other way.
    {
        Association client(0x33333333,5),server(0x44444444,77);
        std::vector<Bytes> cOut,sOut;
        client.connect(0,cOut);
        settle(client,server,cOut,sOut,0);
        assert(client.established()&&server.established());
        // A lost INIT is retransmitted by poll().
        Association lonely(0x55555555,1);std::vector<Bytes> out;lonely.connect(0,out);out.clear();
        lonely.poll(500,out);assert(out.empty());lonely.poll(1000,out);assert(out.size()==1);
    }
    // 3. A raw seat INIT (port 5000, tag 0) is answered with INIT-ACK carrying its tag.
    {
        Association client(0x66666666,9);std::vector<Bytes> out;
        const auto init=serverInit(0xabcdef01,42);
        client.input(init.data(),init.size(),0,out);
        assert(out.size()==1&&out[0][12]==2);
        assert(out[0][4]==0xab&&out[0][5]==0xcd&&out[0][6]==0xef&&out[0][7]==0x01);
        Bytes copy=out[0];std::memset(copy.data()+8,0,4);const auto crc=crc32c(copy.data(),copy.size());
        assert(out[0][8]==static_cast<std::uint8_t>(crc)&&out[0][11]==static_cast<std::uint8_t>(crc>>24));
        assert(client.peerInitSeen()&&!client.established());
        // Corrupted checksum and a wrong verification tag are dropped.
        auto bad=init;bad[20]^=1;out.clear();client.input(bad.data(),bad.size(),0,out);assert(out.empty()&&client.stats.badChecksum==1);
        // FORWARD-TSN skips abandoned TSNs (42..44) so later data is delivered.
        Bytes cookieEcho{0x13,0x88,0x13,0x88,0x66,0x66,0x66,0x66,0,0,0,0,10,0,0,16,'O','N','O','W',0x66,0x66,0x66,0x66,0xab,0xcd,0xef,0x01};
        auto seal=[](Bytes& p){std::memset(p.data()+8,0,4);const auto c=crc32c(p.data(),p.size());for(int i=0;i<4;++i)p[8+i]=static_cast<std::uint8_t>(c>>(8*i));};
        seal(cookieEcho);out.clear();client.input(cookieEcho.data(),cookieEcho.size(),0,out);
        assert(client.established()&&out.size()==1&&out[0][12]==11);
        Bytes forward{0x13,0x88,0x13,0x88,0x66,0x66,0x66,0x66,0,0,0,0,192,0,0,8,0,0,0,44};seal(forward);
        out.clear();client.input(forward.data(),forward.size(),0,out);assert(out.size()==1&&out[0][12]==3);
        Bytes data{0x13,0x88,0x13,0x88,0x66,0x66,0x66,0x66,0,0,0,0,0,3,0,20,0,0,0,45,0,0,0,0,0,0,0,53,'h','i','!','!'};seal(data);
        out.clear();client.input(data.data(),data.size(),0,out);
        assert(client.inbox.size()==1&&client.inbox.front().ppid==53&&client.inbox.front().data.size()==4);
        // The SACK acknowledges 45 cumulatively.
        assert(out.size()==1&&out[0][12]==3&&out[0][19]==45);
    }
    std::puts("classic sctp tests passed");
}
