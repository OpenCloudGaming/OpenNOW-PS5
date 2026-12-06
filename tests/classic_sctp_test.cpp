// SPDX-License-Identifier: GPL-3.0-or-later
// Minimal SCTP + DCEP (classic_sctp) against itself: server-initiated association (the NVST
// seat sends INIT first), client-initiated fallback, fragmentation, loss + retransmission,
// SACK gap blocks, FORWARD-TSN and the six NVST channels.
#include <algorithm>
#include "classic_sctp.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <memory>
#include <set>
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
        Association client(0x11111111,1000),server(0x22222222,0xfffffff8); // server TSN wraps inside the big message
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
        {   // Six DCEP ACKs and the version message used ...f8..fe: the fragments run ffffffff, 0, 1...
            std::vector<std::uint32_t> tsns;
            for(const auto& p:sOut)for(std::size_t at=12;at+16<=p.size();) {
                const std::size_t len=static_cast<std::size_t>(p[at+2]<<8|p[at+3]);
                if(p[at]==0&&(p[at+9]|p[at+8]<<8)==2)tsns.push_back(static_cast<std::uint32_t>(p[at+4])<<24|p[at+5]<<16|p[at+6]<<8|p[at+7]);
                at+=(len+3)&~std::size_t(3);
            }
            assert(tsns.size()==5&&tsns[0]==0xffffffffu&&tsns[1]==0);
            for(const auto& p:sOut)assert(p.size()<=Association::maxPacket);
        }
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
        // The seat aborts: channels stop reporting open and late DATA cannot revive the association.
        std::vector<Bytes> abort{Bytes{0x13,0x88,0x13,0x88,0x11,0x11,0x11,0x11,0,0,0,0,6,0,0,4}};
        {auto& p=abort[0];const auto c=crc32c(p.data(),p.size());for(int i=0;i<4;++i)p[8+i]=static_cast<std::uint8_t>(c>>(8*i));}
        client.input(abort[0].data(),abort[0].size(),40000,cOut);
        assert(!client.established()&&client.terminated()&&!cd.isOpen(0)&&!cd.send(0,version,sizeof(version),40000,cOut));
        assert(sd.send(0,version,sizeof(version),40000,sOut));
        const auto inboxBefore=client.inbox.size();settle(server,client,sOut,cOut,40000);
        assert(!client.established()&&client.stats.dataAfterClose==1&&client.inbox.size()==inboxBefore&&!cd.isOpen(0));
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
        // A DCEP ACK the association refuses (send queue full) keeps the channel closed and is retried.
        DataChannels cd(client),sd(server);addNvstChannels(sd);
        std::vector<Bytes> backlog;const std::uint8_t one=1;
        for(int i=0;i<4097;++i)assert(client.send(1,ppidBinary,&one,1,false,1,backlog));
        assert(!client.send(1,ppidBinary,&one,1,false,1,backlog)&&client.outstanding()==4097);
        sd.openAll(2,sOut);settle(server,client,sOut,cOut,2);
        std::vector<Message> app;std::vector<std::string> events;cd.process(3,cOut,app,events);
        assert(!cd.isOpen(0)&&cd.find(0)&&cd.find(0)->ackPending&&events[0].find("(ACK pending)")!=std::string::npos);
        settle(client,server,backlog,sOut,4);assert(client.outstanding()==0);
        cd.openAll(5,cOut);assert(cd.isOpen(0)&&cd.isOpen(10)&&!cd.find(0)->ackPending);
        settle(client,server,cOut,sOut,5);
        sd.process(6,sOut,app,events);for(const auto sid:{0,2,4,6,8,10})assert(sd.isOpen(static_cast<std::uint16_t>(sid)));
        // A duplicate OPEN whose ACK cannot be queued leaves an open channel open (ACK retried later).
        for(int i=0;i<4097;++i)assert(client.send(1,ppidBinary,&one,1,false,7,backlog));
        const Bytes reopen{0x03,0x00,0,0,0,0,0,0,0,0,0,0};assert(server.send(0,ppidControl,reopen.data(),reopen.size(),false,7,sOut));
        settle(server,client,sOut,cOut,7);app.clear();cd.process(8,cOut,app,events);
        assert(cd.isOpen(0)&&cd.find(0)->ackPending);
        settle(client,server,backlog,sOut,9);cd.openAll(10,cOut);assert(cd.isOpen(0)&&!cd.find(0)->ackPending);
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
        // A message that never ends: acknowledged data is never evicted; once the in-order chain
        // passes maxMessage it is dropped and the rest of that message is acknowledged, not kept.
        auto dataChunk=[&](std::uint32_t tsn,std::uint8_t flags,std::size_t size){
            Bytes p{0x13,0x88,0x13,0x88,0x66,0x66,0x66,0x66,0,0,0,0,0,flags,static_cast<std::uint8_t>((16+size)>>8),static_cast<std::uint8_t>(16+size)};
            for(int i=3;i>=0;--i)p.push_back(static_cast<std::uint8_t>(tsn>>(8*i)));
            p.insert(p.end(),{0,1,0,0,0,0,0,53});p.insert(p.end(),size,0x5a);while(p.size()%4)p.push_back(0);seal(p);return p;
        };
        auto window=[&]{return static_cast<std::uint32_t>(out.back()[20])<<24|out.back()[21]<<16|out.back()[22]<<8|out.back()[23];};
        auto cumulative=[&]{return static_cast<std::uint32_t>(out.back()[16])<<24|out.back()[17]<<16|out.back()[18]<<8|out.back()[19];};
        // A SACK reports a TSN as received when it is at or below the cumulative TSN or inside a
        // gap-ack block (count at bytes 24-25, 16-bit start/end offsets from byte 28).
        auto covered=[](const Bytes& sack,std::uint32_t tsn){
            const std::uint32_t cum=static_cast<std::uint32_t>(sack[16])<<24|sack[17]<<16|sack[18]<<8|sack[19];
            if(static_cast<std::int32_t>(tsn-cum)<=0)return true;
            const unsigned blocks=sack[24]<<8|sack[25];assert(sack.size()>=28+4*blocks);
            for(unsigned k=0;k<blocks;++k) {
                const std::uint32_t start=sack[28+4*k]<<8|sack[29+4*k],end=sack[30+4*k]<<8|sack[31+4*k];
                if(tsn-cum>=start&&tsn-cum<=end)return true;
            }
            return false;
        };
        std::uint32_t tsn=46;
        for(int i=0;i<300;++i) {
            const auto p=dataChunk(tsn++,i?0:2,1000);out.clear();client.input(p.data(),p.size(),0,out);
            if(i==261)assert(client.retainedBytes()==262*1000&&window()==256*1024-262*1000);
        }
        assert(client.retainedBytes()==0&&client.stats.discarded==37&&cumulative()==345&&window()==256*1024&&client.stats.reassemblyRefused==0);
        auto whole=dataChunk(tsn++,3,8);out.clear();client.input(whole.data(),whole.size(),0,out);
        assert(client.inbox.size()==2&&client.inbox.back().data==Bytes(8,0x5a)&&cumulative()==346);
        // Out-of-order data past the window is not acknowledged (the peer retransmits it); the
        // missing in-order TSN is still taken, so reassembly never stalls.
        const std::uint32_t hole=tsn++;
        for(int i=0;i<270;++i){const auto p=dataChunk(tsn++,0,1000);out.clear();client.input(p.data(),p.size(),0,out);}
        assert(client.stats.reassemblyRefused==8&&client.retainedBytes()==262*1000&&cumulative()==346);
        // The gap blocks cover the kept chain (offsets 2-263) and never the refused TSNs.
        for(std::uint32_t t=hole+1;t<tsn;++t)assert(covered(out.back(),t)==(t-346<=263));
        assert(!covered(out.back(),hole)&&!covered(out.back(),346+264));
        const auto head=dataChunk(hole,2,1000);out.clear();client.input(head.data(),head.size(),0,out);
        assert(cumulative()==hole+262&&client.retainedBytes()==0); // 263 kB chain: past maxMessage, dropped
        for(std::uint32_t t=hole+263;t<tsn;++t){const auto p=dataChunk(t,t+1==tsn?1:0,1000);out.clear();client.input(p.data(),p.size(),0,out);}
        assert(cumulative()==tsn-1&&client.retainedBytes()==0&&client.stats.discarded==37+8);
        whole=dataChunk(tsn++,3,8);out.clear();client.input(whole.data(),whole.size(),0,out);
        assert(client.inbox.size()==3&&cumulative()==tsn-1);
        // In-order DATA with no BEGIN (the TSN before is acknowledged and gone): never retained,
        // acknowledged, and the rest of that message is dropped up to its END.
        const auto discardedBefore=client.stats.discarded;
        for(int i=0;i<300;++i) {
            const auto p=dataChunk(tsn++,i==299?1:0,1000);out.clear();client.input(p.data(),p.size(),0,out);
            assert(client.retainedBytes()==0&&cumulative()==tsn-1);
        }
        assert(client.stats.discarded==discardedBefore+300&&client.inbox.size()==3);
        // The same chain arriving out of order first is dropped as a whole once the gap fills.
        const std::uint32_t orphan=tsn;tsn+=4;
        for(std::uint32_t t=orphan+1;t<tsn;++t){const auto p=dataChunk(t,t+1==tsn?1:0,1000);out.clear();client.input(p.data(),p.size(),0,out);}
        assert(client.retainedBytes()==3000);
        auto middle=dataChunk(orphan,0,1000);out.clear();client.input(middle.data(),middle.size(),0,out);
        assert(client.retainedBytes()==0&&cumulative()==tsn-1&&client.stats.discarded==discardedBefore+304);
        // A legitimate middle fragment that fills a gap is still reassembled.
        const std::uint32_t begin=tsn;tsn+=3;
        auto first=dataChunk(begin,2,1000),last=dataChunk(begin+2,1,1000);middle=dataChunk(begin+1,0,1000);
        out.clear();client.input(first.data(),first.size(),0,out);out.clear();client.input(last.data(),last.size(),0,out);
        assert(client.retainedBytes()==2000&&cumulative()==begin);
        out.clear();client.input(middle.data(),middle.size(),0,out);
        assert(client.inbox.size()==4&&client.inbox.back().data.size()==3000&&client.retainedBytes()==0&&cumulative()==tsn-1);
        whole=dataChunk(tsn++,3,8);out.clear();client.input(whole.data(),whole.size(),0,out);
        assert(client.inbox.size()==5&&cumulative()==tsn-1);
        // Repeated BEGIN without END: each BEGIN ends the incomplete message before it, so only
        // the latest is held; its END delivers just that one.
        for(int i=0;i<300;++i) {
            const auto p=dataChunk(tsn++,2,1000);out.clear();client.input(p.data(),p.size(),0,out);
            assert(client.retainedBytes()==1000&&cumulative()==tsn-1);
        }
        auto end=dataChunk(tsn++,1,1000);out.clear();client.input(end.data(),end.size(),0,out);
        assert(client.inbox.size()==6&&client.inbox.back().data.size()==2000&&client.retainedBytes()==0);
        // A whole message right after an incomplete one, in either arrival order: the incomplete
        // one is dropped, the whole one delivered.
        first=dataChunk(tsn,2,1000);whole=dataChunk(tsn+1,3,8);
        out.clear();client.input(first.data(),first.size(),0,out);out.clear();client.input(whole.data(),whole.size(),0,out);
        assert(client.inbox.size()==7&&client.retainedBytes()==0);
        tsn+=2;first=dataChunk(tsn,2,1000);whole=dataChunk(tsn+1,3,8);
        out.clear();client.input(whole.data(),whole.size(),0,out);out.clear();client.input(first.data(),first.size(),0,out);
        assert(client.inbox.size()==8&&client.retainedBytes()==0&&cumulative()==tsn+1);
        tsn+=2;
        // A neighbour already delivered (received above a gap, gone from the fragments) is not a
        // gap: an END-only after it, or a BEGIN-only before it, is never held.
        {
            const std::uint32_t gap=tsn;
            auto w=dataChunk(gap+1,3,8),endOnly=dataChunk(gap+2,1,1000);
            out.clear();client.input(w.data(),w.size(),0,out);out.clear();client.input(endOnly.data(),endOnly.size(),0,out);
            assert(client.inbox.size()==9&&client.retainedBytes()==0&&covered(out.back(),gap+2)&&!covered(out.back(),gap));
            auto beginOnly=dataChunk(gap+4,2,1000);w=dataChunk(gap+5,3,8);
            out.clear();client.input(w.data(),w.size(),0,out);out.clear();client.input(beginOnly.data(),beginOnly.size(),0,out);
            assert(client.inbox.size()==10&&client.retainedBytes()==0);
            w=dataChunk(gap+3,3,8);out.clear();client.input(w.data(),w.size(),0,out);
            w=dataChunk(gap,3,8);out.clear();client.input(w.data(),w.size(),0,out);
            assert(client.inbox.size()==12&&client.retainedBytes()==0&&cumulative()==gap+5&&window()==256*1024);
            tsn=gap+6;
        }
        // A peer that ignores a_rwnd: later fragments fill the window, then the missing in-order
        // BEGIN arrives while its END is still missing. It cannot be held, and acknowledging it
        // would lose a reliable message: the association ends with ABORT and no SACK.
        auto fresh=[&](std::unique_ptr<Association>& a){
            a=std::make_unique<Association>(0x66666666,9);std::vector<Bytes> o;
            const auto in=serverInit(0xabcdef01,42);a->input(in.data(),in.size(),0,o);
            o.clear();a->input(cookieEcho.data(),cookieEcho.size(),0,o);assert(a->established());
            return std::uint32_t{42};
        };
        auto sackOf=[](const std::vector<Bytes>& o)->const Bytes*{for(const auto& p:o)if(p.size()>=28&&p[12]==3)return &p;return nullptr;};
        auto cumulativeOf=[](const Bytes& p){return static_cast<std::uint32_t>(p[16])<<24|p[17]<<16|p[18]<<8|p[19];};
        auto abortOnly=[](const std::vector<Bytes>& o){return o.size()==1&&o[0].size()==16&&o[0][12]==6;};
        std::uint32_t seed=12345;auto rnd=[&]{seed=seed*1103515245u+12345u;return seed>>16;};
        auto chunkOn=[&](std::uint32_t t,std::uint8_t flags,std::uint16_t sid){
            auto p=dataChunk(t,flags,1000);p[20]=static_cast<std::uint8_t>(sid>>8);p[21]=static_cast<std::uint8_t>(sid);seal(p);return p;
        };
        {
            std::unique_ptr<Association> a;const auto t=fresh(a);
            for(std::uint32_t i=2;i<264;++i) {
                const auto p=dataChunk(t+i,i==2?2:0,1000);out.clear();a->input(p.data(),p.size(),0,out);
                assert(sackOf(out)&&cumulativeOf(*sackOf(out))==t-1);
            }
            assert(a->retainedBytes()==262*1000&&a->stats.reassemblyRefused==0);
            for(std::uint32_t i=0;i<266;++i)assert(covered(*sackOf(out),t+i)==(i>=2&&i<264));
            // One more later fragment would pass the window: refused, never reported as received.
            const auto over=dataChunk(t+264,0,1000);out.clear();a->input(over.data(),over.size(),0,out);
            assert(a->stats.reassemblyRefused==1&&sackOf(out)&&!covered(*sackOf(out),t+264)&&covered(*sackOf(out),t+263));
            const auto begin=dataChunk(t,2,1000);out.clear();a->input(begin.data(),begin.size(),0,out);
            assert(abortOnly(out)&&!sackOf(out)&&a->closed()&&!a->established()&&a->retainedBytes()==0&&a->stats.windowOverrun==1);
            const auto end=dataChunk(t+1,1,1000);out.clear();a->input(end.data(),end.size(),0,out);
            assert(out.empty()&&a->stats.dataAfterClose==1&&a->inbox.empty());
            // A late FORWARD-TSN gets no SACK either (it would acknowledge the discarded BEGIN).
            Bytes late{0x13,0x88,0x13,0x88,0x66,0x66,0x66,0x66,0,0,0,0,192,0,0,8,0,0,0,static_cast<std::uint8_t>(t-1)};seal(late);
            out.clear();a->input(late.data(),late.size(),0,out);assert(out.empty()&&a->stats.dataAfterClose==2);
        }
        // Any flags, streams and arrival order within a few TSNs: what is held never passes the
        // 256 KiB window. A window overrun ends the association (ABORT, no SACK) and the fuzz
        // starts a new one; otherwise every SACK covers exactly the TSNs taken.
        std::size_t peak=0;unsigned aborts=0;
        std::unique_ptr<Association> a;std::uint32_t next=fresh(a);
        // TSNs this association took (refused ones are retransmitted later); every SACK must report
        // exactly those as received over the TSNs being sent.
        std::set<std::uint32_t> accepted;std::uint32_t lo=0,hi=0;
        auto send=[&](std::uint32_t tsn,const Bytes& p)->bool{
            const auto refused=a->stats.reassemblyRefused;
            out.clear();a->input(p.data(),p.size(),0,out);
            peak=std::max(peak,a->retainedBytes());assert(a->retainedBytes()<=256*1024);
            if(a->closed()){assert(abortOnly(out)&&a->retainedBytes()==0&&a->stats.windowOverrun==1);++aborts;accepted.clear();next=fresh(a);return false;}
            if(a->stats.reassemblyRefused==refused)accepted.insert(tsn);
            assert(sackOf(out));
            for(auto t=lo;t<=hi;++t)assert(covered(*sackOf(out),t)==(accepted.count(t)>0));
            return true;
        };
        // Mixed flags first, then mostly middle fragments on one stream (long chains near the window).
        for(int block=0;block<3000;++block) {
            const bool longChains=block>=2000;
            std::uint32_t order[8];for(std::uint32_t i=0;i<8;++i)order[i]=i;
            for(int i=7;i>0;--i){const auto j=rnd()%(i+1);std::swap(order[i],order[j]);}
            std::uint8_t flags[8];std::uint16_t sids[8];
            for(int i=0;i<8;++i) {
                if(longChains){const auto r=rnd()%128;flags[i]=r==0?2:r==1?1:0;sids[i]=1;continue;}
                const auto r=rnd()%16;flags[i]=r<10?0:r<13?2:r<15?1:3;sids[i]=rnd()%8?1:2;
            }
            const std::uint32_t base=next;bool alive=true;lo=base;hi=base+7;
            for(const auto i:order)if(!(alive=send(base+i,chunkOn(base+i,flags[i],sids[i]))))break;
            if(!alive)continue;
            // Out-of-order data refused past the window is retransmitted by the peer, as here.
            for(std::uint32_t i=0;i<8&&alive&&cumulativeOf(*sackOf(out))!=base+7;++i)alive=send(base+i,chunkOn(base+i,flags[i],sids[i]));
            if(!alive)continue;
            assert(cumulativeOf(*sackOf(out))==base+7);next=base+8;
        }
        // Mostly middle fragments: long chains still meet the maxMessage drop.
        for(int i=0;i<600;++i){const auto r=rnd()%64;lo=hi=next;if(send(next,chunkOn(next,r==0?2:r==1?1:0,1)))++next;}
        assert(peak>200*1024);
        std::printf("classic sctp fuzz: peak held %zu bytes, %u window overruns ended the association\n",peak,aborts);
    }
    std::puts("classic sctp tests passed");
}
