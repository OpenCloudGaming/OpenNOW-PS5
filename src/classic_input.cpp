// SPDX-License-Identifier: GPL-3.0-or-later
// See classic_input.hpp. Byte layouts follow upstream nvst_input.rs and its byte-exact tests.
#include "classic_input.hpp"
#include "classic_control.hpp"
#include <algorithm>
namespace opennow::classic::input {
namespace {
std::uint16_t be16(const std::uint8_t* b){return static_cast<std::uint16_t>(b[0]<<8|b[1]);}
std::uint16_t le16(const std::uint8_t* b){return static_cast<std::uint16_t>(b[0]|b[1]<<8);}
std::uint32_t le32(const std::uint8_t* b){return static_cast<std::uint32_t>(b[0])|b[1]<<8|b[2]<<16|static_cast<std::uint32_t>(b[3])<<24;}
std::uint64_t be64(const std::uint8_t* b){std::uint64_t v=0;for(int i=0;i<8;++i)v=v<<8|b[i];return v;}
std::uint64_t le64(const std::uint8_t* b){std::uint64_t v=0;for(int i=7;i>=0;--i)v=v<<8|b[i];return v;}
void putBe64(Bytes& b,std::uint64_t v){for(int i=7;i>=0;--i)b.push_back(static_cast<std::uint8_t>(v>>(8*i)));}
struct Event {const std::uint8_t* bytes;std::size_t size;std::uint64_t timestampUs;};
// native_event_length; 0 for an unknown type.
std::size_t eventLength(std::uint32_t type,std::size_t remaining,bool& known) {
    known=true;
    switch(type) {
    case typeHeartbeat:return 4;
    case typeKeyDown:case typeKeyUp:case typeMouseButtonDown:case typeMouseButtonUp:return 18;
    case typeMouseRelative:case typeMouseWheel:return 22;
    case typeMouseAbsolute:return 26;
    case typeGamepad:return 38;
    case typeHaptics:return 6;
    case typeLockKeys:return 5;
    case typeText:return remaining;
    case typeMouseSettings:return 20;
    default:known=false;return 0;
    }
}
// native_events: the protocol-v3 wrapper (0x23 + BE timestamp, then 0x22 / 0x21 / 0x26 events) or one bare event.
Error events(const std::uint8_t* p,std::size_t size,std::uint64_t fallbackUs,std::vector<Event>& out) {
    if(!p||!size)return Error::malformed;
    if(p[0]==0x22) {
        if(size<5||le32(p+1)!=typeText)return Error::malformed;
        out.push_back({p+1,size-1,fallbackUs});return Error::none;
    }
    if(p[0]!=0x23){out.push_back({p,size,fallbackUs});return Error::none;}
    if(size<10)return Error::malformed;
    const auto timestamp=be64(p+1);std::size_t at=9;
    while(at<size) {
        const auto marker=p[at];
        if(marker==0x22) {
            const auto start=at+1;if(size-start<4)return Error::malformed;
            bool known=false;const auto length=eventLength(le32(p+start),size-start,known);
            if(!known)return Error::unsupported;
            if(length>size-start)return Error::malformed;
            out.push_back({p+start,length,timestamp});at=start+length;
        } else if(marker==0x21) {
            if(size-at<3)return Error::malformed;
            const std::size_t length=be16(p+at+1),start=at+3;
            if(length>size-start)return Error::malformed;
            out.push_back({p+start,length,timestamp});at=start+length;
        } else if(marker==0x26) {
            if(size-at<7)return Error::malformed;
            if(p[at+4]!=0x21)return Error::malformed;
            const std::size_t length=be16(p+at+5),start=at+7;
            if(length>size-start)return Error::malformed;
            out.push_back({p+start,length,timestamp});at=start+length;
        } else return Error::malformed;
    }
    return Error::none;
}
Encoded hapticsState(bool enabled,std::uint64_t timestampUs) {
    return remoteInputMessage(control::remoteInputPacket(typeHaptics,Bytes{static_cast<std::uint8_t>(enabled?1:0),0}),timestampUs);
}
Bytes gamepadCommand(const std::uint8_t* report,std::uint64_t timestampUs,std::uint16_t sequence) {
    Bytes p{0x23};putBe64(p,timestampUs);
    p.push_back(0x26);p.push_back(report[6]);p.push_back(static_cast<std::uint8_t>(sequence>>8));p.push_back(static_cast<std::uint8_t>(sequence));
    p.push_back(0x21);p.push_back(0);p.push_back(38);
    p.insert(p.end(),report,report+38);
    return control::command(0x020d,p);
}
}
std::uint16_t sid(Route route) {return route==Route::controlReliable?0:route==Route::controlPartial?6:10;}
Encoded remoteInputMessage(const Bytes& inner,std::uint64_t timestampUs) {
    Encoded e;
    const auto type=inner.size()>=8?le32(inner.data()+4):0;
    const unsigned stamps=type==typeKeyDown||type==typeKeyUp||type==typeMouseAbsolute?2:1;
    Bytes body=inner;
    body.resize((body.size()+8)/8*8+8-8*(stamps-1),0);
    for(unsigned i=0;i<stamps;++i)for(int b=0;b<8;++b)body.push_back(static_cast<std::uint8_t>(timestampUs>>(8*b)));
    e.route=type==typeMouseRelative||type==typeMouseAbsolute?Route::controlPartial:Route::controlReliable;
    e.bytes=control::command(0x0206,control::remoteInputPacket(0x0e,body));
    e.meaningful=type==typeKeyDown||type==typeKeyUp||type==typeMouseAbsolute||type==typeMouseRelative||type==typeMouseButtonDown||
                 type==typeMouseButtonUp||type==typeMouseWheel||type==typeText;
    e.type=type;
    return e;
}
void Codec::topology(std::uint16_t previous,std::uint16_t filtered,std::uint64_t timestampUs,std::vector<Encoded>& out) {
    for(unsigned id=0;id<sequences.size();++id) {
        if(!(previous&(1u<<id))||(filtered&(1u<<id)))continue;
        std::array<std::uint8_t,38> neutral=lastReport_.value_or(std::array<std::uint8_t,38>{});
        neutral[6]=static_cast<std::uint8_t>(id);neutral[7]=0;
        neutral[8]=static_cast<std::uint8_t>(previous);neutral[9]=static_cast<std::uint8_t>(previous>>8);
        std::fill(neutral.begin()+12,neutral.begin()+24,0);
        for(int i=0;i<8;++i)neutral[30+i]=static_cast<std::uint8_t>(timestampUs>>(8*(7-i)));
        Bytes p{0x23};putBe64(p,timestampUs);p.push_back(0x22);p.insert(p.end(),neutral.begin(),neutral.end());
        out.push_back({Route::controlReliable,control::command(0x020d,p),false,typeGamepad});
    }
    for(unsigned id=0;id<sequences.size();++id)if(!(filtered&(1u<<id)))sequences[id]=0;
    previousBitmap_=bitmap_;bitmap_=filtered;
    out.push_back({Route::controlReliable,control::deviceDescriptor(timestampUs,filtered),false,0});
}
std::vector<Encoded> Codec::setRichSlotMask(std::uint16_t mask,std::uint64_t timestampUs) {
    richSlotMask_=mask;
    std::vector<Encoded> out;
    const auto announced=bitmap_.value_or(0);
    const auto visible=static_cast<std::uint16_t>(announced&~mask);
    if(visible!=announced)topology(announced,visible,timestampUs,out);
    return out;
}
Error Codec::encode(const std::uint8_t* packet,std::size_t size,std::uint64_t fallbackUs,std::vector<Encoded>& result) {
    std::vector<Event> list;
    if(const auto e=events(packet,size,fallbackUs,list);e!=Error::none)return e;
    std::vector<Encoded> out;
    for(const auto& event:list) {
        const auto* b=event.bytes;const auto n=event.size;
        if(n<4)return Error::malformed;
        const auto type=le32(b);
        auto body=[&](std::initializer_list<std::uint8_t> bytes){return control::remoteInputPacket(type,Bytes(bytes));};
        switch(type) {
        case typeHeartbeat:break; // the bundle has its own control keepalive
        case typeKeyDown:case typeKeyUp: {
            if(n<18)return Error::malformed;
            const auto key=be16(b+4),modifiers=be16(b+6);
            out.push_back(remoteInputMessage(body({static_cast<std::uint8_t>(key>>8),static_cast<std::uint8_t>(key),static_cast<std::uint8_t>(modifiers>>8),
                                                   static_cast<std::uint8_t>(modifiers),0,0,0,0,0,0,0,0,0,0}),be64(b+10)));
            break;
        }
        case typeMouseRelative:
            if(n<22)return Error::malformed;
            out.push_back(remoteInputMessage(body({b[4],b[5],b[6],b[7],0,0}),be64(b+14)));break;
        case typeMouseAbsolute:
            if(n<26)return Error::malformed;
            out.push_back(remoteInputMessage(body({b[4],b[5],b[6],b[7],0x08,0x00,b[10],b[11],b[12],b[13]}),be64(b+18)));break;
        case typeMouseButtonDown:case typeMouseButtonUp:
            if(n<18)return Error::malformed;
            out.push_back(remoteInputMessage(body({b[4],0}),be64(b+10)));break;
        case typeMouseWheel:
            if(n<22)return Error::malformed;
            out.push_back(remoteInputMessage(body({b[4],b[5],b[6],b[7],0,0}),be64(b+14)));break;
        case typeGamepad: {
            if(n<38)return Error::malformed;
            const auto timestamp=le64(b+30);
            const auto id=le16(b+6);
            if(id>=sequences.size())return Error::malformed;
            const auto bitmap=le16(b+8);
            std::array<std::uint8_t,38> report;std::copy(b,b+38,report.begin());lastReport_=report;
            const auto filtered=static_cast<std::uint16_t>(bitmap&~richSlotMask_);
            if(bitmap_!=filtered)topology(bitmap_.value_or(0),filtered,timestamp,out);
            if(!(filtered&(1u<<id)))break;
            ++sequences[id];
            out.push_back({Route::inputPartial,gamepadCommand(b,timestamp,sequences[id]),true,typeGamepad});
            break;
        }
        case typeHaptics:
            if(n<6)return Error::malformed;
            out.push_back(hapticsState(be16(b+4)!=0,event.timestampUs));break;
        case typeLockKeys:
            if(n<5)return Error::malformed;
            out.push_back(remoteInputMessage(body({b[4]}),event.timestampUs));break;
        case typeMouseSettings:
            if(n<20)return Error::malformed;
            out.push_back(remoteInputMessage(control::remoteInputPacket(type,Bytes(b+4,b+12)),be64(b+12)));break;
        default:return Error::unsupported; // text (23) is not produced by the PS5 input sources
        }
    }
    result.insert(result.end(),out.begin(),out.end());
    return Error::none;
}
const char* typeName(std::uint32_t type) {
    switch(type) {
    case 0:return "descriptor";
    case typeHeartbeat:return "heartbeat";
    case typeKeyDown:return "keyDown";
    case typeKeyUp:return "keyUp";
    case typeMouseAbsolute:return "mouseAbs";
    case typeMouseRelative:return "mouseRel";
    case typeMouseButtonDown:return "buttonDown";
    case typeMouseButtonUp:return "buttonUp";
    case typeMouseWheel:return "wheel";
    case typeGamepad:return "gamepad";
    case typeHaptics:return "haptics";
    case typeLockKeys:return "lockKeys";
    case typeText:return "text";
    case typeMouseSettings:return "mouseSettings";
    default:return "other";
    }
}
}
