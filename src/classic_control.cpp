// SPDX-License-Identifier: GPL-3.0-or-later
// See classic_control.hpp. Byte layouts follow upstream's byte-exact tests.
#include "classic_control.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
namespace opennow::classic::control {
namespace {
void le(Bytes& b,std::size_t at,std::uint64_t v,unsigned n){for(unsigned i=0;i<n;++i)b[at+i]=static_cast<std::uint8_t>(v>>(8*i));}
void append(Bytes& b,std::uint64_t v,unsigned n){for(unsigned i=0;i<n;++i)b.push_back(static_cast<std::uint8_t>(v>>(8*i)));}
std::uint32_t floatBits(float f){std::uint32_t u;std::memcpy(&u,&f,4);return u;}
std::uint64_t doubleBits(double d){std::uint64_t u;std::memcpy(&u,&d,8);return u;}
Bytes stateChange(std::uint16_t code,std::uint32_t state,std::uint32_t frame){Bytes p;append(p,0,4);append(p,state,4);append(p,frame,4);return command(code,p);}
Bytes enableInput(std::uint32_t counter,bool enabled){Bytes p;append(p,0,4);append(p,counter,4);append(p,enabled?1:0,4);return command(0x020b,p);}
Bytes hapticsState(bool enabled,std::uint64_t timestampUs) {
    Bytes body=remoteInputPacket(13,Bytes{static_cast<std::uint8_t>(enabled?1:0),0});
    body.resize((body.size()+8)/8*8+8,0); // one timestamp: input type 13 is not a key or absolute move
    append(body,timestampUs,8);
    return command(0x0206,remoteInputPacket(0x0e,body));
}
}
Bytes deviceDescriptor(std::uint64_t timestampUs,std::uint16_t bitmap) {
    Bytes p{0x23};for(int i=7;i>=0;--i)p.push_back(static_cast<std::uint8_t>(timestampUs>>(8*i)));
    std::uint8_t body[]={0x22,0x0c,0x00,0x00,0x00,0x1a,0x00,0x00,0x00,0x02,0x00,0x14,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
                         0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x55,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00};
    body[9]=static_cast<std::uint8_t>(bitmap);body[10]=static_cast<std::uint8_t>(bitmap>>8);
    p.insert(p.end(),body,body+sizeof(body));
    return command(0x020d,p);
}
Bytes remoteInputPacket(std::uint32_t type,const Bytes& body) {
    Bytes p;const std::uint32_t size=4+static_cast<std::uint32_t>(body.size());
    for(int i=3;i>=0;--i)p.push_back(static_cast<std::uint8_t>(size>>(8*i)));
    append(p,type,4);p.insert(p.end(),body.begin(),body.end());return p;
}
Bytes command(std::uint16_t code,const Bytes& payload) {
    Bytes b;append(b,code,2);append(b,payload.size(),2);b.insert(b.end(),payload.begin(),payload.end());return b;
}
Bytes keepalive(std::uint32_t stream){Bytes p;append(p,stream,4);return command(codeKeepalive,p);}
Bytes idrRequest(){return command(codeIdrRequest,Bytes{0,0});}
Bytes frameInvalidation(std::uint64_t first,std::uint64_t last,std::uint16_t stream) {
    Bytes p;append(p,first,8);append(p,last,8);append(p,stream,8);return command(codeFrameInvalidation,p);
}
Bytes frameAck(std::uint32_t frame,std::optional<double> firstPacketMs,std::uint32_t bytes) {
    Bytes p(102,0);
    le(p,0,1,2);le(p,2,9,2);le(p,4,frame,4);
    if(firstPacketMs)le(p,12,doubleBits(*firstPacketMs),8);
    for(unsigned at=20;at<=48;at+=4)le(p,at,floatBits(-1.0f),4);
    le(p,72,bytes,4);le(p,94,floatBits(-1.0f),4);le(p,98,floatBits(-1.0f),4);
    return command(codeFrameAck,p);
}
Bytes nack(std::uint8_t stream,const std::vector<std::uint16_t>& missing) {
    if(missing.empty()||missing.size()>maxNackPackets)return {};
    Bytes p{2,stream,0};
    auto record=[&](std::uint16_t base,std::uint64_t bitmap){append(p,base,2);append(p,bitmap,8);++p[2];};
    std::uint16_t base=missing[0];std::uint64_t bitmap=0;
    for(std::size_t i=1;i<missing.size();++i) {
        const auto distance=static_cast<std::uint16_t>(missing[i]-base);
        if(!distance)continue;
        if(distance<=64)bitmap|=std::uint64_t(1)<<(distance-1);
        else{record(base,bitmap);base=missing[i];bitmap=0;}
    }
    record(base,bitmap);
    return command(codeNack,p);
}
std::optional<NackRequest> parseNack(const std::uint8_t* b,std::size_t size) {
    if(!b||size<7)return std::nullopt;
    const unsigned code=b[0]|b[1]<<8;const std::size_t len=b[2]|b[3]<<8;
    if(code!=codeNack||len+4!=size)return std::nullopt;
    NackRequest r;r.version=b[4];r.stream=b[5];const std::size_t records=b[6];
    if(!records||len!=3+records*10)return std::nullopt;
    for(std::size_t i=0;i<records;++i) {
        const auto* rec=b+7+i*10;
        const auto base=static_cast<std::uint16_t>(rec[0]|rec[1]<<8);
        std::uint64_t bitmap=0;for(int k=7;k>=0;--k)bitmap=bitmap<<8|rec[2+k];
        r.sequences.push_back(base);
        for(unsigned bit=0;bit<64;++bit)if(bitmap>>bit&1)r.sequences.push_back(static_cast<std::uint16_t>(base+bit+1));
    }
    return r;
}
NackTiming nackTiming(std::optional<std::uint64_t> rttUs) {
    const std::uint64_t rtt=rttUs.value_or(nackDefaultRttUs);
    NackTiming t;t.retryUs=rtt+nackRetryPadUs;
    t.attempts=rtt?static_cast<unsigned>(std::clamp<std::uint64_t>(nackHoldUs/rtt,1,maxNackAttempts)):maxNackAttempts;
    return t;
}
Bytes QosReport::command() const {
    Bytes p(52,0);
    le(p,0,7,4);le(p,8,sequence,4);le(p,12,senderFrame,4);le(p,16,bandwidth.minimumServerTime,4);le(p,20,bandwidth.queueDelayUs,4);
    le(p,24,bandwidth.jitterUs,2);le(p,26,lossPerTenThousand,2);p[28]=bandwidth.utilizationPercent;le(p,30,1000,2);le(p,32,1000,2);
    le(p,36,clientTime90khz,4);le(p,40,bandwidth.lossyFrames,4);le(p,44,bandwidth.estimateKbps,4);le(p,48,bandwidth.medianServerTime,4);
    return control::command(codeQos,p);
}
std::vector<Bytes> activationChain(std::uint64_t timestampUs) {
    return {enableInput(1,false),deviceDescriptor(timestampUs,0),command(0x0308,Bytes{1}),command(0x030d,Bytes{1}),
            stateChange(0x0320,19,0),stateChange(0x0321,0,0),enableInput(1,true),hapticsState(true,timestampUs)};
}
std::optional<std::uint16_t> inputProtocolVersion(const std::uint8_t* b,std::size_t size) {
    if(!b||size<2)return std::nullopt;
    std::size_t at=0;
    while(size-at>=4) {
        const unsigned code=b[at]|b[at+1]<<8;const std::size_t len=b[at+2]|b[at+3]<<8;
        if(at+4+len>size)break;
        if(code==codeInputVersion&&len>=2)return static_cast<std::uint16_t>(b[at+4]|b[at+5]<<8);
        at+=4+len;
    }
    const std::uint16_t first=static_cast<std::uint16_t>(b[0]|b[1]<<8);
    if(first==codeInputVersion)return size>=4?static_cast<std::uint16_t>(b[2]|b[3]<<8):std::uint16_t(2);
    if(b[0]==0x0e)return first;
    return std::nullopt;
}
std::string describe(const std::uint8_t* b,std::size_t size) {
    std::string out;char t[48];std::size_t at=0;unsigned records=0;
    while(b&&size-at>=4&&records<12) {
        const unsigned code=b[at]|b[at+1]<<8;const std::size_t len=b[at+2]|b[at+3]<<8;
        if(at+4+len>size)break;
        std::snprintf(t,sizeof(t),"%s0x%04x/%zu",out.empty()?"":" ",code,len);out+=t;at+=4+len;++records;
    }
    if(at!=size||!records) {
        std::snprintf(t,sizeof(t),"%sraw bytes=%zu first=",out.empty()?"":" | ",size-at);out+=t;
        for(std::size_t i=at;i<size&&i<at+8;++i){std::snprintf(t,sizeof(t),"%02x",b[i]);out+=t;}
    }
    return out;
}
std::string jsonString(const std::uint8_t* b,std::size_t size,const char* key) {
    if(!b||!key)return {};
    const std::string needle='"'+std::string(key)+'"';
    const std::string text(reinterpret_cast<const char*>(b),size);
    std::size_t i=0;
    const auto space=[&]{while(i<size&&(text[i]==' '||text[i]=='\t'||text[i]=='\r'||text[i]=='\n'))++i;};
    // The member name: a quoted occurrence followed by a colon (a string value with the same text is skipped).
    for(auto at=text.find(needle);;at=text.find(needle,at+1)) {
        if(at==std::string::npos)return {};
        i=at+needle.size();space();
        if(i<size&&text[i]==':')break;
    }
    ++i;space();if(i>=size||text[i]!='"')return {};
    std::string out;
    for(++i;i<size&&text[i]!='"'&&out.size()<48;++i) {
        const char c=text[i];
        out+=(c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='_'||c=='.'||c=='-'?c:'?';
    }
    return out;
}

void BandwidthEstimator::observe(std::uint32_t frame,std::uint32_t sequence,std::uint32_t timestamp,std::size_t bytes,bool started,bool ended,std::uint64_t at) {
    if(!firstArrival_)firstArrival_=at;
    const std::uint64_t first=*firstArrival_;
    std::uint64_t extended=timestamp;
    if(lastTimestamp_) {
        const auto delta=static_cast<std::int32_t>(timestamp-lastTimestamp_->first);
        if(delta<0)return;
        extended=lastTimestamp_->second+static_cast<std::uint64_t>(delta);
    }
    lastTimestamp_=std::make_pair(timestamp,extended);
    const double transit=double(at-first)/1000.0-double(extended)/90.0;
    minimumTransit_=minimumTransit_?std::min(*minimumTransit_,transit):transit;
    latestTransit_=transit;
    if(previousTransit_)jitter_+=(std::fabs(transit-*previousTransit_)-jitter_)/16.0;
    previousTransit_=transit;
    transits_[transitNext_]=transit;transitNext_=(transitNext_+1)%16;transitCount_=std::min(transitCount_+1,16u);
    auto smooth=[](std::optional<double> previous,double value){return previous?*previous*0.875+value*0.125:value;};
    if(active_&&active_->number==frame) {
        auto& f=*active_;
        if(sequence<=f.lastSequence){f.contiguous=false;return;}
        if(sequence!=f.lastSequence+1)f.contiguous=false;
        const double senderGap=double(extended>f.lastTimestamp?extended-f.lastTimestamp:0)/90.0;
        const double receiveGap=double(at>f.lastAt?at-f.lastAt:0)/1000.0;
        if(senderGap>=1.0)f.senderGapMs+=std::min(senderGap,receiveGap);
        f.lastAt=at;f.lastTimestamp=extended;f.lastSequence=sequence;f.bytes+=bytes;f.ended|=ended;
        return;
    }
    if(active_) {
        const Frame previous=*active_;
        const std::uint32_t distance=frame-previous.number;
        if(distance==0||distance>=0x80000000u)return;
        lossyFrames_+=distance-1;
        if(previous.started&&previous.ended&&previous.contiguous) {
            const double frameMs=double(extended>previous.firstTimestamp?extended-previous.firstTimestamp:0)/90.0;
            const double receivedMs=std::max(double(previous.lastAt-previous.firstAt)/1000.0-previous.senderGapMs,0.5);
            if(frameMs>0&&frameMs<1000) {
                averageFrameMs_=smooth(averageFrameMs_,frameMs);
                const double kbps=double(previous.bytes)*8.0/receivedMs;
                if(receivedMs>=1.0||!averageKbps_||kbps>*averageKbps_)averageKbps_=smooth(averageKbps_,kbps);
                averageUtilization_=smooth(averageUtilization_,std::min(100.0*receivedMs/ *averageFrameMs_,100.0));
                ++framesObserved_;
                if(framesObserved_%60==0&&minimumTransit_)*minimumTransit_+=0.5;
            }
        } else ++lossyFrames_;
    }
    active_=Frame{frame,at,at,extended,extended,sequence,bytes,0,started,ended,true};
}
void BandwidthEstimator::observeParity(std::uint32_t frame,std::uint32_t sequence) {
    if(active_&&active_->number==frame&&sequence>active_->lastSequence){if(sequence!=active_->lastSequence+1)active_->contiguous=false;active_->lastSequence=sequence;}
}
BandwidthFeedback BandwidthEstimator::report(std::uint64_t at) const {
    if(!firstArrival_||!minimumTransit_||!transitCount_)return {};
    double samples[16];std::copy(transits_,transits_+16,samples);std::sort(samples,samples+transitCount_);
    const double median=samples[(transitCount_-1)/2];
    const double nowMs=double(at>*firstArrival_?at-*firstArrival_:0)/1000.0;
    auto serverTime=[&](double transit){return static_cast<std::uint32_t>(static_cast<std::uint64_t>(std::max(nowMs-transit,0.0)*90.0)&0x7fffffffu);};
    BandwidthFeedback b;
    b.minimumServerTime=serverTime(*minimumTransit_);b.medianServerTime=serverTime(median);
    b.queueDelayUs=static_cast<std::uint32_t>(std::max(latestTransit_-*minimumTransit_,0.0)*1000.0);
    b.jitterUs=static_cast<std::uint16_t>(std::min(jitter_*1000.0,65535.0));
    b.utilizationPercent=framesObserved_>=100?static_cast<std::uint8_t>(averageUtilization_.value_or(0)):0;
    b.estimateKbps=framesObserved_>=100?static_cast<std::uint32_t>(averageKbps_.value_or(0)):0;
    b.lossyFrames=lossyFrames_;
    return b;
}

void Recovery::clear(){pending_.reset();activeSince_.reset();lastRfi_.reset();backstopRequested_=false;}
void Recovery::requestKeyframe(std::uint64_t nowUs) {
    if(!keyframeNeeded_){keyframeNeeded_=true;keyframeRequestedAt=nowUs;++keyframeRequests;}
}
void Recovery::lose(std::uint64_t nowUs) {
    if(!typesKnown_){requestKeyframe(nowUs);return;}
    if(!activeSince_)activeSince_=nowUs;
}
void Recovery::backstop(std::uint64_t nowUs) {
    if(backstopRequested_)return;
    backstopRequested_=true;++backstops;requestKeyframe(nowUs);
}
bool Recovery::admit(std::uint32_t frame,int type,bool keyframe,bool lossBefore,std::uint64_t nowUs) {
    const auto previous=last_;last_=frame;typesKnown_=type>=0;
    const bool gap=previous&&frame>*previous+1;
    if(gap){++gaps;lose(nowUs);}
    if(keyframe)keyframeNeeded_=false;
    const bool active=activeSince_.has_value();
    // Unknown type: an active episode needs a keyframe, unless this one is it.
    if(type<0){if(active&&!keyframe)requestKeyframe(nowUs);clear();return true;}
    if(keyframe||type==2||type==4||type==5) {
        if(active){if(type==4)++recoveredIntraRefresh;else if(type==5)++recoveredRefPicI;else ++recoveredI;clear();}
        return true;
    }
    if(!active)return true;
    if(lossBefore||gap) {
        if(gap) {
            const std::pair<std::uint64_t,std::uint64_t> lost{std::uint64_t(*previous)+1,std::uint64_t(frame)-1};
            pending_=pending_?std::make_pair(std::min(pending_->first,lost.first),std::max(pending_->second,lost.second)):lost;
            lastRfi_.reset(); // due at once
        } else backstop(nowUs);
    }
    if(type==3)return true;
    ++withheld;return false;
}
std::optional<std::pair<std::uint64_t,std::uint64_t>> Recovery::rfiDue(std::uint64_t nowUs) {
    if(activeSince_&&nowUs-*activeSince_>=250000)backstop(nowUs);
    if(!pending_||(lastRfi_&&nowUs-*lastRfi_<100000))return std::nullopt;
    lastRfi_=nowUs;++rfiSent;return pending_;
}
bool Recovery::idrDue(std::uint64_t nowUs) {
    if(!keyframeNeeded_||(idrEver_&&nowUs-lastIdr_<100000))return false;
    idrEver_=true;lastIdr_=nowUs;++idrSent;return true;
}
}
