// SPDX-License-Identifier: GPL-3.0-or-later
// See classic_sctp.hpp. RFC 9260 chunks, RFC 3758 FORWARD-TSN, RFC 8832 DCEP.
#include "classic_sctp.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
namespace opennow::classic::sctp {
namespace {
constexpr std::uint8_t chunkData=0,chunkInit=1,chunkInitAck=2,chunkSack=3,chunkHeartbeat=4,chunkHeartbeatAck=5,chunkAbort=6,
    chunkShutdown=7,chunkShutdownAck=8,chunkError=9,chunkCookieEcho=10,chunkCookieAck=11,chunkShutdownComplete=14,
    chunkReconfig=130,chunkForwardTsn=192;
constexpr std::uint8_t flagEnd=1,flagBegin=2,flagUnordered=4;
constexpr std::uint32_t receiveWindow=256*1024;
constexpr std::uint16_t streams=1024;
std::uint16_t be16(const std::uint8_t* p){return static_cast<std::uint16_t>(p[0]<<8|p[1]);}
std::uint32_t be32(const std::uint8_t* p){return static_cast<std::uint32_t>(p[0])<<24|p[1]<<16|p[2]<<8|p[3];}
void put16(Bytes& b,std::uint16_t v){b.push_back(static_cast<std::uint8_t>(v>>8));b.push_back(static_cast<std::uint8_t>(v));}
void put32(Bytes& b,std::uint32_t v){put16(b,static_cast<std::uint16_t>(v>>16));put16(b,static_cast<std::uint16_t>(v));}
void set16(Bytes& b,std::size_t at,std::uint16_t v){b[at]=static_cast<std::uint8_t>(v>>8);b[at+1]=static_cast<std::uint8_t>(v);}
Bytes chunk(std::uint8_t type,std::uint8_t flags,const Bytes& value) {
    Bytes c{type,flags,0,0};c.insert(c.end(),value.begin(),value.end());set16(c,2,static_cast<std::uint16_t>(c.size()));
    while(c.size()%4)c.push_back(0);
    return c;
}
std::uint32_t table[256];
bool tableReady=[]{
    for(std::uint32_t i=0;i<256;++i){std::uint32_t c=i;for(int k=0;k<8;++k)c=c&1?(c>>1)^0x82f63b78u:c>>1;table[i]=c;}
    return true;
}();
const char* chunkName(std::uint8_t type) {
    switch(type){case chunkData:return "DATA";case chunkInit:return "INIT";case chunkInitAck:return "INIT-ACK";case chunkSack:return "SACK";
    case chunkHeartbeat:return "HEARTBEAT";case chunkHeartbeatAck:return "HEARTBEAT-ACK";case chunkAbort:return "ABORT";case chunkShutdown:return "SHUTDOWN";
    case chunkShutdownAck:return "SHUTDOWN-ACK";case chunkError:return "ERROR";case chunkCookieEcho:return "COOKIE-ECHO";case chunkCookieAck:return "COOKIE-ACK";
    case chunkShutdownComplete:return "SHUTDOWN-COMPLETE";case chunkReconfig:return "RE-CONFIG";case chunkForwardTsn:return "FORWARD-TSN";default:return "?";}
}
std::string causes(const std::uint8_t* v,std::size_t size) {
    std::string out;char t[24];
    for(std::size_t at=0;at+4<=size;) {
        const unsigned code=be16(v+at),len=be16(v+at+2);if(len<4)break;
        std::snprintf(t,sizeof(t),"%s%u",out.empty()?"":",",code);out+=t;at+=(len+3)&~3u;
    }
    return out.empty()?"none":out;
}
}
std::uint32_t crc32c(const std::uint8_t* data,std::size_t size) {
    (void)tableReady;std::uint32_t c=0xffffffffu;
    for(std::size_t i=0;i<size;++i)c=table[(c^data[i])&0xff]^(c>>8);
    return ~c;
}
Association::Association(std::uint32_t localTag,std::uint32_t initialTsn,std::uint16_t port)
    :localTag_(localTag?localTag:1),initialTsn_(initialTsn),port_(port),peerPort_(port),nextTsn_(initialTsn){}
Bytes Association::packet(std::uint32_t tag,const std::vector<Bytes>& chunks) const {
    Bytes p;put16(p,port_);put16(p,peerPort_);put32(p,tag);put32(p,0);
    for(const auto& c:chunks)p.insert(p.end(),c.begin(),c.end());
    const auto crc=crc32c(p.data(),p.size());
    for(int i=0;i<4;++i)p[8+i]=static_cast<std::uint8_t>(crc>>(8*i));
    return p;
}
void Association::emit(std::uint32_t tag,const std::vector<Bytes>& chunks,std::vector<Bytes>& out) {
    std::vector<Bytes> batch;std::size_t size=12;
    for(const auto& c:chunks) {
        if(!batch.empty()&&size+c.size()>maxPacket){out.push_back(packet(tag,batch));++stats.packetsOut;batch.clear();size=12;}
        batch.push_back(c);size+=c.size();
    }
    if(!batch.empty()){out.push_back(packet(tag,batch));++stats.packetsOut;}
}
Bytes Association::initChunk(std::uint8_t type,const Bytes* cookie) const {
    Bytes v;put32(v,localTag_);put32(v,receiveWindow);put16(v,streams);put16(v,streams);put32(v,initialTsn_);
    put16(v,0xc000);put16(v,4);                                       // Forward-TSN-Supported
    put16(v,0x8008);put16(v,5);v.push_back(chunkForwardTsn);v.push_back(0);v.push_back(0);v.push_back(0); // Supported Extensions
    if(cookie){put16(v,7);put16(v,static_cast<std::uint16_t>(4+cookie->size()));v.insert(v.end(),cookie->begin(),cookie->end());while(v.size()%4)v.push_back(0);}
    return chunk(type,0,v);
}
std::uint64_t Association::extendPeer(std::uint32_t tsn) const {
    return cumulative_+static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(tsn-static_cast<std::uint32_t>(cumulative_))));
}
std::uint64_t Association::extendOwn(std::uint32_t tsn) const {
    const std::uint64_t last=nextTsn_-1;
    return last+static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(tsn-static_cast<std::uint32_t>(last))));
}
void Association::connect(std::uint64_t nowMs,std::vector<Bytes>& out) {
    if(state_!=State::closed||peerInitSeen_)return;
    state_=State::cookieWait;control_=initChunk(chunkInit,nullptr);controlSentAt_=nowMs;controlTries_=1;
    emit(0,{control_},out);events.emplace_back("INIT sent");
}
void Association::peerInit(const std::uint8_t* c,std::size_t size,bool ack) {
    const std::uint32_t tag=be32(c+4);
    const std::uint16_t outbound=be16(c+12),inbound=be16(c+14);const std::uint32_t tsn=be32(c+16);
    const bool restart=peerInitSeen_&&tag!=peerTag_;
    peerTag_=tag;peerInbound_=inbound;
    if(!peerInitSeen_||restart){cumulative_=static_cast<std::uint64_t>(tsn)+(1ull<<32)-1;cumulativeKnown_=true;above_.clear();fragments_.clear();retained_=0;discardNext_.reset();}
    peerInitSeen_=true;
    std::string params;char t[48];
    for(std::size_t at=20;at+4<=size;) {
        const unsigned type=be16(c+at),len=be16(c+at+2);if(len<4||at+len>size)break;
        if(type==7&&ack)cookie_.assign(c+at+4,c+at+len);
        std::snprintf(t,sizeof(t),"%s%04x:%u",params.empty()?"":" ",type,len);params+=t;
        at+=(len+3)&~3u;
    }
    std::snprintf(t,sizeof(t),"%s in",ack?"INIT-ACK":"INIT");std::string event=t;
    std::snprintf(t,sizeof(t)," os=%u mis=%u restart=%d params=[",outbound,inbound,restart?1:0);
    events.push_back(event+t+params+"]");
}
void Association::terminate(const std::string& event) {
    state_=State::closed;terminated_=true;control_.clear();events.push_back(event);
}
void Association::release(std::map<std::uint64_t,Fragment>::iterator it) {
    retained_-=std::min(retained_,it->second.data.size());fragments_.erase(it);
}
void Association::becomeEstablished(const char* how) {
    if(state_==State::established)return;
    state_=State::established;control_.clear();rto_=1000;
    events.push_back(std::string("established (")+how+")");
}
void Association::input(const std::uint8_t* d,std::size_t size,std::uint64_t nowMs,std::vector<Bytes>& out) {
    if(size<12+4){++stats.malformed;return;}
    ++stats.packetsIn;
    Bytes copy(d,d+size);std::memset(copy.data()+8,0,4);
    const std::uint32_t crc=crc32c(copy.data(),copy.size());
    const std::uint32_t wire=static_cast<std::uint32_t>(d[8])|d[9]<<8|d[10]<<16|static_cast<std::uint32_t>(d[11])<<24;
    if(crc!=wire){++stats.badChecksum;if(stats.badChecksum<=2)events.emplace_back("bad checksum (dropped)");return;}
    const std::uint32_t tag=be32(d+4);
    const bool init=d[12]==chunkInit;
    if(init?tag!=0:tag!=localTag_) {
        ++stats.badTag;if(stats.badTag<=2){char t[64];std::snprintf(t,sizeof(t),"wrong verification tag for %s (dropped)",chunkName(d[12]));events.emplace_back(t);}
        return;
    }
    peerPort_=be16(d);
    std::vector<Bytes> reply;bool sawData=false;
    for(std::size_t at=12;at+4<=size;) {
        const std::uint8_t type=d[at],flags=d[at+1];const std::size_t len=be16(d+at+2);
        if(len<4||at+len>size){++stats.malformed;break;}
        const std::uint8_t* c=d+at;
        switch(type) {
        case chunkInit: {
            if(len<20){++stats.malformed;break;}
            ++stats.initsIn;peerInit(c,len,false);
            Bytes cookie{'O','N','O','W'};put32(cookie,localTag_);put32(cookie,peerTag_);
            emit(peerTag_,{initChunk(chunkInitAck,&cookie)},out); // same tag/TSN as our INIT (RFC 9260 5.2.1)
            break;
        }
        case chunkInitAck: {
            if(len<20||state_!=State::cookieWait){if(len<20)++stats.malformed;break;}
            peerInit(c,len,true);
            if(cookie_.empty()){events.emplace_back("INIT-ACK without a state cookie");break;}
            state_=State::cookieEchoed;control_=chunk(chunkCookieEcho,0,cookie_);controlSentAt_=nowMs;controlTries_=1;
            emit(peerTag_,{control_},out);
            break;
        }
        case chunkCookieEcho: {
            const bool ours=len>=16&&!std::memcmp(c+4,"ONOW",4)&&be32(c+8)==localTag_;
            if(!ours){events.emplace_back("COOKIE-ECHO with an unknown cookie (ignored)");break;}
            reply.push_back(chunk(chunkCookieAck,0,{}));
            terminated_=false;becomeEstablished("server INIT answered");
            break;
        }
        case chunkCookieAck: if(state_==State::cookieEchoed){terminated_=false;becomeEstablished("our INIT accepted");}break;
        case chunkData:
            if(len<16){++stats.malformed;break;}
            if(terminated_){++stats.dataAfterClose;break;}
            if(state_!=State::established&&peerInitSeen_)becomeEstablished("data before COOKIE-ACK");
            data(c,len);sawData=true;break;
        case chunkSack: sack(c,len);break;
        case chunkForwardTsn: if(terminated_){++stats.dataAfterClose;break;}forwardTsn(c,len);sawData=true;break;
        case chunkHeartbeat: {++stats.heartbeats;Bytes value(c+4,c+len);reply.push_back(chunk(chunkHeartbeatAck,0,value));break;}
        case chunkHeartbeatAck: break;
        case chunkAbort: terminate("ABORT in causes="+causes(c+4,len-4));break;
        case chunkShutdown: reply.push_back(chunk(chunkShutdownAck,0,{}));terminate("SHUTDOWN in");break;
        case chunkShutdownAck: reply.push_back(chunk(chunkShutdownComplete,0,{}));terminate("SHUTDOWN-ACK in");break;
        case chunkShutdownComplete: terminate("SHUTDOWN-COMPLETE in");break;
        case chunkError: events.push_back("ERROR in causes="+causes(c+4,len-4));break;
        case chunkReconfig: events.emplace_back("RE-CONFIG in (stream reset not supported, ignored)");break;
        default: {
            ++stats.unknownChunks;
            if(stats.unknownChunks<=3){char t[64];std::snprintf(t,sizeof(t),"unknown chunk type=%u flags=%u len=%zu",type,flags,len);events.emplace_back(t);}
            if(!(type&0x80)){at=size;continue;}
            break;
        }
        }
        at+=(len+3)&~std::size_t(3);
    }
    if(abortOut_) {
        // Nothing else goes out with the ABORT: in particular no SACK for data that was not kept.
        abortOut_=false;emit(peerTag_,{chunk(chunkAbort,0,{})},out);return;
    }
    if(sawData){reply.push_back(sackChunk());++stats.sacksOut;}
    if(!reply.empty()&&peerInitSeen_)emit(peerTag_,reply,out);
}
void Association::data(const std::uint8_t* c,std::size_t len) {
    ++stats.dataIn;
    if(!cumulativeKnown_){++stats.malformed;return;}
    const std::uint64_t tsn=extendPeer(be32(c+4));
    if(tsn<=cumulative_||above_.count(tsn)){++stats.duplicates;return;}
    if(tsn-cumulative_>65536){++stats.malformed;return;}
    const std::size_t size=len-16;const std::uint8_t flags=c[1];
    if(size>receiveWindow){++stats.malformed;return;}
    if(discardNext_&&tsn==*discardNext_) {
        if(flags&flagBegin)discardNext_.reset(); // a new message: the dropped one is over
        else {
            // Rest of an over-limit message: acknowledged, not kept.
            above_.insert(tsn);advanceCumulative();++stats.discarded;
            if(flags&flagEnd)discardNext_.reset();else ++*discardNext_;
            drainDiscard();return;
        }
    }
    // Receive budget: out-of-order DATA past the window is not recorded (no SACK, the peer
    // retransmits it); the next in-order TSN is always taken so reassembly cannot stall behind a
    // full window, and deliver() drops any incomplete chain that can never finish or is past
    // maxMessage. If the in-order TSN still cannot be held within the window (only a peer that
    // ignores a_rwnd gets here), the association ends with ABORT: reliable data is never
    // acknowledged and then thrown away.
    if(tsn!=cumulative_+1&&retained_+size>receiveWindow){++stats.reassemblyRefused;return;}
    Fragment f;f.flags=flags;f.sid=be16(c+8);f.ssn=be16(c+10);f.ppid=be32(c+12);f.data.assign(c+16,c+len);
    above_.insert(tsn);retained_+=size;fragments_[tsn]=std::move(f);
    advanceCumulative();
    deliver(tsn);
    drainDiscard();
    if(retained_>receiveWindow) {
        ++stats.windowOverrun;fragments_.clear();above_.clear();retained_=0;discardNext_.reset();
        abortOut_=true;terminate("receive window overrun by the peer: ABORT out");
    }
}
void Association::drainDiscard() {
    // Fragments of the dropped message that arrived early (already acknowledged) go too.
    while(discardNext_) {
        const auto it=fragments_.find(*discardNext_);
        if(it==fragments_.end())break;
        if(it->second.flags&flagBegin){discardNext_.reset();break;}
        const bool end=it->second.flags&flagEnd;release(it);++stats.discarded;
        if(end)discardNext_.reset();else ++*discardNext_;
    }
}
void Association::dropOrphan(std::uint64_t first) {
    ++stats.malformed;
    for(auto it=fragments_.find(first);it!=fragments_.end()&&it->first==first&&!(it->second.flags&flagBegin);it=fragments_.find(++first)) {
        const bool end=it->second.flags&flagEnd;release(it);++stats.discarded;
        if(end){discardNext_.reset();return;}
    }
    discardNext_=first;
}
void Association::dropUnfinished(std::uint64_t last) {
    ++stats.malformed;
    const auto sid=fragments_.find(last)->second.sid;
    for(auto it=fragments_.find(last);it!=fragments_.end()&&it->second.sid==sid;it=fragments_.find(--last)) {
        const bool begin=it->second.flags&flagBegin;release(it);++stats.discarded;
        if(begin)break;
        const auto prev=fragments_.find(last-1);
        if(prev!=fragments_.end()&&(prev->second.flags&flagEnd))break;
    }
}
void Association::advanceCumulative() {
    while(!above_.empty()&&*above_.begin()==cumulative_+1){++cumulative_;above_.erase(above_.begin());}
    while(!above_.empty()&&*above_.begin()<=cumulative_)above_.erase(above_.begin());
}
void Association::deliver(std::uint64_t at) {
    auto it=fragments_.find(at);if(it==fragments_.end())return;
    std::uint64_t first=at,last=at;const auto sid=it->second.sid;
    // Fragments of one message have consecutive TSNs: a BEGIN, or another stream, right after an
    // incomplete message means that message can never end. Drop it now.
    if(const auto prev=fragments_.find(at-1);prev!=fragments_.end()&&!(prev->second.flags&flagEnd)&&((it->second.flags&flagBegin)||prev->second.sid!=sid))
        dropUnfinished(at-1);
    // Likewise a fragment without BEGIN right after an END, or on another stream, can never start.
    if(const auto next=fragments_.find(at+1);next!=fragments_.end()&&!(next->second.flags&flagBegin)&&((it->second.flags&flagEnd)||next->second.sid!=sid))
        dropOrphan(at+1);
    while(!(fragments_.find(first)->second.flags&flagBegin)) {
        const auto prev=fragments_.find(first-1);
        // A gap: the BEGIN may still arrive (a TSN in above_ without a fragment was already delivered or dropped).
        if(prev==fragments_.end()&&first-1>cumulative_&&!above_.count(first-1))return;
        if(prev==fragments_.end()||prev->second.sid!=sid||(prev->second.flags&flagEnd)) {
            // No BEGIN can come any more (the TSN before is acknowledged and gone, or ends another
            // message): drop this chain now and the rest of its message as it arrives.
            dropOrphan(first);return;
        }
        first=first-1;
    }
    while(!(fragments_.find(last)->second.flags&flagEnd)) {
        const auto next=fragments_.find(last+1);
        if(next==fragments_.end()||next->second.sid!=sid||(next->second.flags&flagBegin)) {
            // Still incomplete. It can never end when the next TSN starts another message or is
            // already acknowledged and gone: drop it. A chain past maxMessage can never be
            // delivered either: drop it and the rest of that message as it arrives.
            const bool unfinished=next!=fragments_.end()||last+1<=cumulative_||above_.count(last+1);
            std::size_t held=0;for(auto t=first;t<=last;++t)held+=fragments_.find(t)->second.data.size();
            if(unfinished||held>maxMessage){++stats.malformed;for(auto t=first;t<=last;++t)release(fragments_.find(t));if(!unfinished)discardNext_=last+1;}
            return;
        }
        last=last+1;
    }
    Message m;m.sid=sid;m.ppid=fragments_.find(first)->second.ppid;
    std::size_t total=0;for(auto t=first;t<=last;++t)total+=fragments_.find(t)->second.data.size();
    if(total>maxMessage){++stats.malformed;for(auto t=first;t<=last;++t)release(fragments_.find(t));return;}
    m.data.reserve(total);
    for(auto t=first;t<=last;++t){const auto f=fragments_.find(t);auto& d=f->second.data;m.data.insert(m.data.end(),d.begin(),d.end());release(f);}
    ++stats.messagesIn;inbox.push_back(std::move(m));
}
void Association::forwardTsn(const std::uint8_t* c,std::size_t len) {
    if(len<8||!cumulativeKnown_){++stats.malformed;return;}
    ++stats.forwardTsn;
    const std::uint64_t target=extendPeer(be32(c+4));
    if(target<=cumulative_)return;
    cumulative_=target;
    while(!fragments_.empty()&&fragments_.begin()->first<=cumulative_)release(fragments_.begin());
    if(discardNext_&&*discardNext_<=cumulative_)discardNext_.reset(); // the abandoned message is skipped
    advanceCumulative();
}
Bytes Association::sackChunk() const {
    Bytes v;put32(v,static_cast<std::uint32_t>(cumulative_));put32(v,static_cast<std::uint32_t>(receiveWindow-std::min<std::size_t>(retained_,receiveWindow)));
    std::vector<std::pair<std::uint16_t,std::uint16_t>> gaps;
    for(auto it=above_.begin();it!=above_.end()&&gaps.size()<32;) {
        const auto start=*it;auto end=start;++it;
        while(it!=above_.end()&&*it==end+1){end=*it;++it;}
        if(end-cumulative_>0xffff)break;
        gaps.emplace_back(static_cast<std::uint16_t>(start-cumulative_),static_cast<std::uint16_t>(end-cumulative_));
    }
    put16(v,static_cast<std::uint16_t>(gaps.size()));put16(v,0);
    for(const auto& [a,b]:gaps){put16(v,a);put16(v,b);}
    return chunk(chunkSack,0,v);
}
void Association::sack(const std::uint8_t* c,std::size_t len) {
    if(len<16){++stats.malformed;return;}
    ++stats.sacksIn;
    const std::uint64_t cum=extendOwn(be32(c+4));const unsigned gaps=be16(c+12);bool progress=false;
    for(auto it=outstanding_.begin();it!=outstanding_.end()&&it->first<=cum;){it=outstanding_.erase(it);progress=true;}
    for(unsigned i=0;i<gaps&&16+4*i+4<=len;++i){const auto from=cum+be16(c+16+4*i),to=cum+be16(c+18+4*i);for(auto t=from;t<=to;++t)if(outstanding_.erase(t))progress=true;}
    if(progress)rto_=1000;
}
void Association::poll(std::uint64_t nowMs,std::vector<Bytes>& out) {
    if(!control_.empty()&&(state_==State::cookieWait||state_==State::cookieEchoed)&&nowMs-controlSentAt_>=rto_) {
        if(controlTries_>=8){events.emplace_back("handshake gave up after 8 attempts");state_=State::closed;control_.clear();return;}
        ++controlTries_;controlSentAt_=nowMs;rto_=std::min<std::uint64_t>(rto_*2,4000);
        emit(state_==State::cookieWait?0:peerTag_,{control_},out);
    }
    if(state_!=State::established||outstanding_.empty())return;
    std::vector<Bytes> again;
    for(auto& [tsn,o]:outstanding_)if(nowMs-o.sentAt>=rto_){o.sentAt=nowMs;++o.tries;again.push_back(o.chunk);++stats.retransmits;if(again.size()>=16)break;}
    if(!again.empty()){rto_=std::min<std::uint64_t>(rto_*2,4000);emit(peerTag_,again,out);}
}
bool Association::send(std::uint16_t sid,std::uint32_t ppid,const std::uint8_t* d,std::size_t size,bool unordered,std::uint64_t nowMs,std::vector<Bytes>& out) {
    if(state_!=State::established||size>maxMessage||outstanding_.size()>4096)return false;
    if(peerInbound_&&sid>=peerInbound_)return false;
    const std::uint16_t ssn=unordered?0:nextSsn_[sid]++;
    std::vector<Bytes> chunks;std::size_t at=0;
    do {
        const std::size_t n=std::min(maxFragment,size-at);
        std::uint8_t flags=unordered?flagUnordered:0;if(at==0)flags|=flagBegin;if(at+n==size)flags|=flagEnd;
        Bytes v;put32(v,static_cast<std::uint32_t>(nextTsn_));put16(v,sid);put16(v,ssn);put32(v,ppid);
        if(n)v.insert(v.end(),d+at,d+at+n);
        auto c=chunk(chunkData,flags,v);outstanding_[nextTsn_++]={c,nowMs,1};chunks.push_back(std::move(c));at+=n;
    } while(at<size);
    ++stats.messagesOut;emit(peerTag_,chunks,out);return true;
}
void DataChannels::add(std::uint16_t sid,const std::string& label,std::uint8_t type,std::uint32_t parameter) {
    Channel c;c.sid=sid;c.label=label;c.type=type;c.parameter=parameter;c.ordered=!(type&0x80);channels_.push_back(c);
}
void DataChannels::openAll(std::uint64_t nowMs,std::vector<Bytes>& out) {
    if(!association_.established())return;
    static const std::uint8_t ack=0x02;
    for(auto& c:channels_)if(c.ackPending&&association_.send(c.sid,ppidControl,&ack,1,false,nowMs,out)){c.ackPending=false;c.open=true;}
    for(auto& c:channels_) {
        if(c.requested||c.remote)continue;
        Bytes open{0x03,c.type,0,0};put32(open,c.parameter);put16(open,static_cast<std::uint16_t>(c.label.size()));put16(open,0);
        open.insert(open.end(),c.label.begin(),c.label.end());
        if(association_.send(c.sid,ppidControl,open.data(),open.size(),false,nowMs,out))c.requested=true;
    }
}
const DataChannels::Channel* DataChannels::find(std::uint16_t sid) const {for(const auto& c:channels_)if(c.sid==sid)return &c;return nullptr;}
bool DataChannels::isOpen(std::uint16_t sid) const {const auto* c=find(sid);return c&&c->open&&association_.established();}
bool DataChannels::send(std::uint16_t sid,const std::uint8_t* d,std::size_t size,std::uint64_t nowMs,std::vector<Bytes>& out) {
    const auto* c=find(sid);if(!c||!c->open)return false;
    static const std::uint8_t zero=0;
    return size?association_.send(sid,ppidBinary,d,size,!c->ordered,nowMs,out):association_.send(sid,ppidBinaryEmpty,&zero,1,!c->ordered,nowMs,out);
}
void DataChannels::process(std::uint64_t nowMs,std::vector<Bytes>& out,std::vector<Message>& application,std::vector<std::string>& events) {
    while(!association_.inbox.empty()) {
        auto m=std::move(association_.inbox.front());association_.inbox.pop_front();
        if(m.ppid!=ppidControl){if(m.ppid==ppidBinaryEmpty||m.ppid==ppidStringEmpty)m.data.clear();application.push_back(std::move(m));continue;}
        char t[160];
        if(m.data.size()>=1&&m.data[0]==0x02) {
            bool known=false;
            for(auto& c:channels_)if(c.sid==m.sid){known=true;if(!c.open){c.open=true;std::snprintf(t,sizeof(t),"channel open sid=%u label=%s",c.sid,c.label.c_str());events.emplace_back(t);}}
            if(!known){std::snprintf(t,sizeof(t),"DCEP ACK for unknown sid=%u",m.sid);events.emplace_back(t);}
            continue;
        }
        if(m.data.size()>=12&&m.data[0]==0x03) {
            const std::size_t labelSize=be16(m.data.data()+8),protocolSize=be16(m.data.data()+10);
            std::string label;if(12+labelSize+protocolSize<=m.data.size())label.assign(m.data.begin()+12,m.data.begin()+12+static_cast<std::ptrdiff_t>(labelSize));
            Channel* existing=nullptr;for(auto& c:channels_)if(c.sid==m.sid)existing=&c;
            if(!existing){Channel c;c.sid=m.sid;c.label=label;c.type=m.data[1];c.ordered=!(m.data[1]&0x80);c.parameter=be32(m.data.data()+4);c.remote=true;channels_.push_back(c);existing=&channels_.back();}
            // Open only once our DCEP ACK is queued; openAll() retries one the association refused.
            const std::uint8_t ack=0x02;const bool queued=association_.send(m.sid,ppidControl,&ack,1,false,nowMs,out);
            // A channel that is already open stays open while its duplicate ACK waits for a retry.
            existing->open=existing->open||queued;existing->ackPending=!queued;
            std::snprintf(t,sizeof(t),"server opened channel sid=%u label=%.80s type=0x%02x%s",m.sid,label.c_str(),m.data[1],queued?"":" (ACK pending)");events.emplace_back(t);
            continue;
        }
        std::snprintf(t,sizeof(t),"DCEP message type=0x%02x sid=%u bytes=%zu ignored",m.data.empty()?0:m.data[0],m.sid,m.data.size());events.emplace_back(t);
    }
}
void addNvstChannels(DataChannels& d) {
    d.add(sidControlReliable,"control_channel_reliable",0x00,0);
    d.add(sidCustomReliable,"custom_message_on_sctp_private_reliable",0x00,0);
    d.add(sidCustomPartial,"custom_message_on_sctp_private_partially_reliable",0x01,2);
    d.add(sidControlPartial,"control_channel_partially_reliable",0x82,300);
    d.add(sidControlUnreliable,"control_channel_unreliable",0x81,0);
    d.add(sidInputPartial,"input_channel_partially_reliable",0x82,300);
}
}
