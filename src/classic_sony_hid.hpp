// SPDX-License-Identifier: GPL-3.0-or-later
// Ported from OpenCloudGaming/OpenNOW (PR #974):
//   opennow-streamer-hid/src/ds4.rs, lib.rs, session.rs
//   opennow-streamer-transport/src/nvst_input.rs
// Synthesizes a virtual Sony DualShock 4 over the reliable NVST control channel (SID 0)
// when the seat's DESCRIBE SDP advertises ri.hidDeviceMask with bits 0x4 | 0x1 set.
#pragma once
#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace opennow::classic::sony {
using Bytes=std::vector<std::uint8_t>;

inline constexpr std::uint8_t ds4ReportId=0x01;
inline constexpr std::size_t ds4ReportBytes=64;
inline constexpr std::uint8_t ds4Interface=4;
inline constexpr std::uint8_t ds4LowIdBase=6;
inline constexpr std::size_t maxSources=4;
inline constexpr std::uint8_t ds4TouchSampleCount=1;
inline constexpr std::uint8_t ds4StatusByte=0x1b;

inline constexpr std::uint32_t serverDs4TargetBit=0x4u;
inline constexpr std::uint32_t serverDs5TargetBit=0x2u;
inline constexpr std::uint32_t serverGamePermissionBit=0x1u;

inline constexpr std::uint16_t cmdRemoteInput=0x0206u;
inline constexpr std::uint16_t cmdGamepad=0x020du;
inline constexpr std::uint32_t riTypeDeviceChange=0x12u;
inline constexpr std::uint32_t riTypeHidReport=0x11u;
inline constexpr std::uint8_t hidReportMarker=0x22u;
inline constexpr std::uint32_t sonyDeviceChangeFlags=1u;

inline constexpr std::uint8_t ds4OutputReportId=5u;
inline constexpr std::uint8_t ds4OutputEnableBit=0x01u;
inline constexpr std::size_t ds4OutputMinBytes=6;
inline constexpr std::size_t ds4OutputHighByte=4; // right motor: small, high frequency
inline constexpr std::size_t ds4OutputLowByte=5;  // left motor: large, low frequency

inline constexpr std::uint16_t btnUp=0x0001u;
inline constexpr std::uint16_t btnDown=0x0002u;
inline constexpr std::uint16_t btnLeft=0x0004u;
inline constexpr std::uint16_t btnRight=0x0008u;
inline constexpr std::uint16_t btnOptions=0x0010u;
inline constexpr std::uint16_t btnShare=0x0020u;
inline constexpr std::uint16_t btnL3=0x0040u;
inline constexpr std::uint16_t btnR3=0x0080u;
inline constexpr std::uint16_t btnL1=0x0100u;
inline constexpr std::uint16_t btnR1=0x0200u;
inline constexpr std::uint16_t btnCross=0x1000u;
inline constexpr std::uint16_t btnCircle=0x2000u;
inline constexpr std::uint16_t btnSquare=0x4000u;
inline constexpr std::uint16_t btnTriangle=0x8000u;

inline std::uint32_t parseHidDeviceMask(const std::string& value) noexcept {
    std::size_t begin=0,end=value.size();
    while(begin<end&&std::isspace(static_cast<unsigned char>(value[begin])))++begin;
    while(end>begin&&std::isspace(static_cast<unsigned char>(value[end-1])))--end;
    if(begin>=end)return 0;
    unsigned base=10;
    if(end-begin>=2&&value[begin]=='0'&&(value[begin+1]=='x'||value[begin+1]=='X')) {
        base=16;begin+=2;
    } else {
        bool allHex=true,hasAlpha=false;
        for(std::size_t i=begin;i<end;++i) {
            const unsigned char ch=static_cast<unsigned char>(value[i]);
            if(std::isalpha(ch))hasAlpha=true;
            if(!std::isxdigit(ch)){allHex=false;break;}
        }
        if(allHex&&hasAlpha)base=16;
    }
    if(begin>=end)return 0;
    std::uint64_t parsed=0;
    for(std::size_t i=begin;i<end;++i) {
        const unsigned char ch=static_cast<unsigned char>(value[i]);
        unsigned digit=0;
        if(ch>='0'&&ch<='9')digit=static_cast<unsigned>(ch-'0');
        else if(base==16&&ch>='a'&&ch<='f')digit=static_cast<unsigned>(ch-'a'+10);
        else if(base==16&&ch>='A'&&ch<='F')digit=static_cast<unsigned>(ch-'A'+10);
        else return 0;
        parsed=parsed*base+digit;
        if(parsed>std::numeric_limits<std::uint32_t>::max())return 0;
    }
    return static_cast<std::uint32_t>(parsed);
}

inline bool serverSupportsDs4(std::uint32_t serverMask) noexcept {
    return (serverMask&serverDs4TargetBit)!=0;
}

inline bool serverSupportsDs5(std::uint32_t serverMask) noexcept {
    return (serverMask&serverDs5TargetBit)!=0;
}

inline bool serverPermitsGame(std::uint32_t serverMask) noexcept {
    return (serverMask&serverGamePermissionBit)!=0;
}

inline bool admitsDs4(std::uint32_t serverMask) noexcept {
    return serverSupportsDs4(serverMask)&&serverPermitsGame(serverMask);
}

inline bool lowIdValid(std::uint8_t lowId) noexcept {
    return lowId>=ds4LowIdBase&&static_cast<std::size_t>(lowId-ds4LowIdBase)<maxSources;
}

struct Contact {
    bool active=false;
    std::int16_t x=0,y=0;
    bool operator==(const Contact&) const=default;
};

struct Snapshot {
    std::uint16_t buttons=0;
    std::uint8_t leftTrigger=0,rightTrigger=0;
    // Non-inverted Y axis: -32768 is up, 0 is center, +32767 is down.
    std::int16_t leftStickX=0,leftStickY=0,rightStickX=0,rightStickY=0;
    bool touchpadClick=false,connected=false;
    std::array<Contact,2> contacts{};
    std::uint64_t observedAtUs=0;
    std::uint8_t neutral() const noexcept {
        return static_cast<std::uint8_t>((leftStickX==0&&leftStickY==0?1:0)|(rightStickX==0&&rightStickY==0?2:0));
    }
};

namespace detail {
inline std::uint8_t centeredAxis(std::int16_t raw) noexcept {
    return static_cast<std::uint8_t>((static_cast<std::int32_t>(raw)+32768)>>8);
}
inline std::uint8_t hatByte(std::uint16_t buttons) noexcept {
    static constexpr std::uint8_t table[3][3]={{0x07,0x06,0x05},{0x00,0x08,0x04},{0x01,0x02,0x03}};
    const int x=((buttons&btnRight)?1:0)-((buttons&btnLeft)?1:0);
    const int y=((buttons&btnDown)?1:0)-((buttons&btnUp)?1:0);
    return table[x+1][y+1];
}
inline std::uint16_t scaleAxis(std::int16_t raw,float extent) noexcept {
    const float value=((static_cast<float>(raw)+32768.0f)/65535.0f)*extent;
    return static_cast<std::uint16_t>(std::clamp(value,0.0f,extent));
}
inline std::array<std::uint8_t,4> encodeContact(std::uint8_t trackingId,const Contact& contact) noexcept {
    const std::uint16_t x=scaleAxis(contact.x,1919.0f);
    const std::uint16_t y=scaleAxis(contact.y,942.0f);
    return {
        static_cast<std::uint8_t>((trackingId&0x7fu)|(contact.active?0u:0x80u)),
        static_cast<std::uint8_t>(x&0xffu),
        static_cast<std::uint8_t>(((x>>8)&0x0fu)|((y&0x0fu)<<4)),
        static_cast<std::uint8_t>((y>>4)&0xffu),
    };
}
inline void pushLe16(Bytes& b,std::uint16_t v){b.push_back(static_cast<std::uint8_t>(v));b.push_back(static_cast<std::uint8_t>(v>>8));}
inline void pushLe32(Bytes& b,std::uint32_t v){for(int i=0;i<4;++i)b.push_back(static_cast<std::uint8_t>(v>>(8*i)));}
inline void pushBe32(Bytes& b,std::uint32_t v){for(int i=3;i>=0;--i)b.push_back(static_cast<std::uint8_t>(v>>(8*i)));}
inline std::uint16_t readLe16(const std::uint8_t* p) noexcept {return static_cast<std::uint16_t>(p[0]|(p[1]<<8));}
inline std::uint32_t readLe32(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0])|(static_cast<std::uint32_t>(p[1])<<8)|
           (static_cast<std::uint32_t>(p[2])<<16)|(static_cast<std::uint32_t>(p[3])<<24);
}
}

class Ds4ReportBuilder {
public:
    std::uint8_t trackingId(std::size_t index) const noexcept {return trackingIds_[index];}
    std::uint8_t touchTimestampByte() const noexcept {return touchTimestampByte_;}
    std::uint64_t lastObservedAtUs() const noexcept {return lastObservedAtUs_;}

    std::array<std::uint8_t,ds4ReportBytes> build(const Snapshot& snapshot) noexcept {
        if(snapshot.observedAtUs>lastObservedAtUs_)lastObservedAtUs_=snapshot.observedAtUs;
        for(std::size_t i=0;i<2;++i) {
            if(snapshot.contacts[i].active&&!contacts_[i].active)
                trackingIds_[i]=static_cast<std::uint8_t>((trackingIds_[i]+1)&0x7fu);
        }
        if(!seeded_||snapshot.contacts!=contacts_) {
            touchTimestampByte_=static_cast<std::uint8_t>(snapshot.observedAtUs/1000u);
            seeded_=true;
        }
        contacts_=snapshot.contacts;

        std::array<std::uint8_t,ds4ReportBytes> report{};
        report[0]=ds4ReportId;
        report[1]=detail::centeredAxis(snapshot.leftStickX);
        report[2]=detail::centeredAxis(snapshot.leftStickY);
        report[3]=detail::centeredAxis(snapshot.rightStickX);
        report[4]=detail::centeredAxis(snapshot.rightStickY);
        report[5]=static_cast<std::uint8_t>(
            detail::hatByte(snapshot.buttons)|
            ((snapshot.buttons&btnSquare)?0x10u:0u)|
            ((snapshot.buttons&btnCross)?0x20u:0u)|
            ((snapshot.buttons&btnCircle)?0x40u:0u)|
            ((snapshot.buttons&btnTriangle)?0x80u:0u));
        report[6]=static_cast<std::uint8_t>(
            ((snapshot.buttons&btnL1)?0x01u:0u)|
            ((snapshot.buttons&btnR1)?0x02u:0u)|
            (snapshot.leftTrigger?0x04u:0u)|
            (snapshot.rightTrigger?0x08u:0u)|
            ((snapshot.buttons&btnShare)?0x10u:0u)|
            ((snapshot.buttons&btnOptions)?0x20u:0u)|
            ((snapshot.buttons&btnL3)?0x40u:0u)|
            ((snapshot.buttons&btnR3)?0x80u:0u));
        report[7]=snapshot.touchpadClick?0x02u:0x00u;
        report[8]=snapshot.leftTrigger;
        report[9]=snapshot.rightTrigger;
        const std::uint64_t counter=(snapshot.observedAtUs*3u)>>4;
        report[10]=static_cast<std::uint8_t>(counter&0xffu);
        report[11]=static_cast<std::uint8_t>((counter>>8)&0xffu);
        report[30]=ds4StatusByte;
        report[33]=ds4TouchSampleCount;
        report[34]=touchTimestampByte_;
        const auto c0=detail::encodeContact(trackingIds_[0],contacts_[0]);
        const auto c1=detail::encodeContact(trackingIds_[1],contacts_[1]);
        std::copy(c0.begin(),c0.end(),report.begin()+35);
        std::copy(c1.begin(),c1.end(),report.begin()+39);
        return report;
    }

    std::array<std::uint8_t,ds4ReportBytes> buildRelease() noexcept {
        Snapshot release;
        release.observedAtUs=lastObservedAtUs_;
        for(std::size_t i=0;i<2;++i)release.contacts[i]={false,contacts_[i].x,contacts_[i].y};
        return build(release);
    }

private:
    std::array<Contact,2> contacts_{};
    std::array<std::uint8_t,2> trackingIds_{};
    std::uint8_t touchTimestampByte_=0;
    std::uint64_t lastObservedAtUs_=0;
    bool seeded_=false;
};

inline std::optional<Bytes> deviceChangeCommand(bool attach,std::uint8_t lowId) {
    if(!lowIdValid(lowId))return std::nullopt;
    Bytes out;
    out.reserve(26);
    detail::pushLe16(out,cmdRemoteInput);
    detail::pushLe16(out,22);
    detail::pushBe32(out,18);
    detail::pushLe32(out,riTypeDeviceChange);
    out.push_back(lowId);
    out.push_back(attach?1u:3u);
    detail::pushBe32(out,sonyDeviceChangeFlags);
    out.insert(out.end(),8,0);
    return out;
}

inline std::optional<Bytes> reportCommand(std::uint8_t lowId,const std::array<std::uint8_t,ds4ReportBytes>& report) {
    if(!lowIdValid(lowId))return std::nullopt;
    Bytes out;
    out.reserve(76);
    detail::pushLe16(out,cmdGamepad);
    detail::pushLe16(out,72);
    out.push_back(hidReportMarker);
    detail::pushLe32(out,riTypeHidReport);
    out.push_back(lowId);
    out.push_back(ds4Interface);
    out.push_back(0);
    out.insert(out.end(),report.begin(),report.end());
    return out;
}

// Calls visit(slot, lowFrequency, highFrequency) for every DS4 output rumble report on 0x0206.
template<class Visit>
inline void forEachSonyRumble(const std::uint8_t* bytes,std::size_t size,Visit&& visit) noexcept {
    while(bytes&&size>=4) {
        const auto code=detail::readLe16(bytes);
        const std::size_t length=detail::readLe16(bytes+2);
        if(length>size-4)return;
        const auto* payload=bytes+4;
        bytes+=4+length;
        size-=4+length;
        if(code!=cmdRemoteInput||length<13)continue;
        if(detail::readLe32(payload)!=riTypeHidReport)continue;
        const std::uint8_t lowId=payload[4];
        if(!lowIdValid(lowId))continue;
        const auto* op=payload+7;
        const std::size_t opLen=length-7;
        if(opLen<ds4OutputMinBytes||op[0]!=ds4OutputReportId||(op[1]&ds4OutputEnableBit)==0)continue;
        visit(static_cast<std::uint8_t>(lowId-ds4LowIdBase),
              static_cast<std::uint16_t>(static_cast<std::uint16_t>(op[ds4OutputLowByte])<<8),
              static_cast<std::uint16_t>(static_cast<std::uint16_t>(op[ds4OutputHighByte])<<8));
    }
}
}
