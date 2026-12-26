// SPDX-License-Identifier: GPL-3.0-or-later
// classic_input against upstream nvst_input.rs byte-exact vectors, then the PS5 input wire
// encoders (stream/input_wire.hpp, protocol 3) through the codec.
#include "classic_input.hpp"
#include "classic_play.hpp"
#include "classic_sony_hid.hpp"
#include "stream/input_wire.hpp"
#include <cassert>
#include <cstdio>
#include <string>
using namespace opennow;
namespace in=opennow::classic::input;
namespace {
in::Bytes hex(const char* text){in::Bytes b;for(std::size_t i=0;text[i]&&text[i+1];i+=2)b.push_back(static_cast<std::uint8_t>(std::stoul(std::string(text+i,2),nullptr,16)));return b;}
void le(in::Bytes& b,std::size_t at,std::uint64_t v,unsigned n){for(unsigned i=0;i<n;++i)b[at+i]=static_cast<std::uint8_t>(v>>(8*i));}
void be(in::Bytes& b,std::size_t at,std::uint64_t v,unsigned n){for(unsigned i=0;i<n;++i)b[at+i]=static_cast<std::uint8_t>(v>>(8*(n-1-i)));}
std::vector<in::Encoded> encode(in::Codec& codec,const in::Bytes& packet,in::Error expected=in::Error::none) {
    std::vector<in::Encoded> out;assert(codec.encode(packet.data(),packet.size(),0,out)==expected);return out;
}
in::Bytes gamepadFixture(std::uint16_t id,std::uint16_t bitmap) {
    auto p=hex("0c0000001a00000001011400015111e7c7cfa05bd08a31750000550000000807060504030201");
    le(p,6,id,2);le(p,8,bitmap,2);return p;
}
}
int main() {
    {   // keyboard_and_mouse_translate_to_byte_exact_control_commands
        in::Codec codec;
        in::Bytes key(18,0);le(key,0,3,4);be(key,4,0x41,2);be(key,6,1,2);be(key,10,0x015b15b1,8);
        in::Bytes wrapped{0x23};wrapped.resize(9);be(wrapped,1,99,8);wrapped.push_back(0x22);wrapped.insert(wrapped.end(),key.begin(),key.end());
        const auto k=encode(codec,wrapped);
        assert(k.size()==1&&k[0].route==in::Route::controlReliable&&in::sid(k[0].route)==0&&k[0].meaningful);
        assert(k[0].bytes==hex("060230000000002c0e000000000000120300000000410001000000000000000000000000b1155b0100000000b1155b0100000000"));
        in::Bytes mouse(22,0);le(mouse,0,7,4);be(mouse,4,24,2);be(mouse,6,24,2);be(mouse,14,0x01861330,8);
        in::Bytes wm{0x23};wm.resize(9);be(wm,1,100,8);wm.push_back(0x21);wm.push_back(0);wm.push_back(22);wm.insert(wm.end(),mouse.begin(),mouse.end());
        const auto m=encode(codec,wm);
        assert(m.size()==1&&m[0].route==in::Route::controlPartial&&in::sid(m[0].route)==6);
        assert(m[0].bytes==hex("06022800000000240e0000000000000a07000000001800180000000000000000000000003013860100000000"));
    }
    {   // standard_gamepad_translates_to_input_partial_and_registers_once
        in::Codec codec;
        in::Bytes pad(38,0);le(pad,0,12,4);le(pad,4,26,2);le(pad,8,0x0101,2);le(pad,10,20,2);le(pad,12,0x1000,2);pad[26]=0x55;le(pad,30,0x015b171a,8);
        in::Bytes w{0x23};w.resize(9);be(w,1,101,8);for(const std::uint8_t b:{0x26,0,0,1,0x21,0,38})w.push_back(b);w.insert(w.end(),pad.begin(),pad.end());
        const auto first=encode(codec,w);
        assert(first.size()==2&&first[0].route==in::Route::controlReliable&&first[1].route==in::Route::inputPartial&&in::sid(first[1].route)==10);
        assert(first[1].bytes==hex("0d0236002300000000015b171a260000012100260c0000001a000000010114000010000000000000000000000000550000001a175b0100000000"));
        const auto second=encode(codec,w);
        assert(second.size()==1&&second[0].route==in::Route::inputPartial&&second[0].bytes[16]==2);
    }
    {   // gamepad_envelope_preserves_every_event_field_for_all_four_slots
        in::Codec codec;
        for(std::uint16_t id=0;id<4;++id) {
            const auto packet=gamepadFixture(id,0x0f0f);
            const auto out=encode(codec,packet);
            assert(out.size()==(id==0?2u:1u));
            if(id==0)assert(out[0].bytes[22]==0x0f&&out[0].bytes[23]==0x0f);
            const auto& s=out.back();
            assert(s.route==in::Route::inputPartial&&in::Bytes(s.bytes.begin(),s.bytes.begin()+4)==hex("0d023600"));
            assert(in::Bytes(s.bytes.begin()+4,s.bytes.begin()+13)==hex("230102030405060708"));
            assert(in::Bytes(s.bytes.begin()+13,s.bytes.begin()+20)==(in::Bytes{0x26,static_cast<std::uint8_t>(id),0,1,0x21,0,38}));
            assert(in::Bytes(s.bytes.begin()+20,s.bytes.end())==packet);
        }
        assert(encode(codec,gamepadFixture(4,0x0f0f),in::Error::malformed).empty());
    }
    {   // gamepad_disconnect_releases_before_topology_change_and_reconnect_registers
        in::Codec codec;
        encode(codec,gamepadFixture(0,0x0303));encode(codec,gamepadFixture(1,0x0303));
        const auto removed=encode(codec,gamepadFixture(1,0x0101));
        assert(removed.size()==2&&removed[0].route==in::Route::controlReliable&&removed[1].route==in::Route::controlReliable);
        assert(in::Bytes(removed[0].bytes.begin(),removed[0].bytes.begin()+4)==hex("0d023000")&&removed[0].bytes[13]==0x22);
        assert(in::Bytes(removed[0].bytes.begin()+20,removed[0].bytes.begin()+24)==hex("01000303"));
        for(int i=26;i<38;++i)assert(removed[0].bytes[i]==0);
        assert(removed[1].bytes[22]==0x01&&removed[1].bytes[23]==0x01);
        assert(codec.sequences==(std::array<std::uint16_t,4>{1,0,0,0}));
        assert(encode(codec,gamepadFixture(1,0x0101)).empty());
        const auto reconnected=encode(codec,gamepadFixture(1,0x0303));
        assert(reconnected.size()==2&&reconnected[0].bytes[22]==3&&reconnected[0].bytes[23]==3&&reconnected[1].bytes[15]==0&&reconnected[1].bytes[16]==1);
        const auto empty=encode(codec,gamepadFixture(0,0));
        assert(empty.size()==3&&empty[2].bytes[22]==0&&empty[2].bytes[23]==0);
        for(const auto& e:empty)assert(e.route==in::Route::controlReliable);
        assert(codec.sequences==(std::array<std::uint16_t,4>{0,0,0,0}));
    }
    {   // The PS5 encoders (protocol 3) map onto the classic commands.
        in::Codec codec;
        GamepadState state;state.connected=true;state.buttons=0x1000;state.lx=1000;
        auto out=encode(codec,wire::gamepad(state,3,0x1234));
        assert(out.size()==2&&out[0].type==0&&out[1].type==in::typeGamepad&&in::sid(out[1].route)==10&&out[1].bytes[16]==1);
        assert(out[1].bytes[20]==12&&out[1].bytes[28]==1&&out[1].bytes[29]==1&&out[1].bytes[32]==0x00&&out[1].bytes[33]==0x10);
        out=encode(codec,wire::key(true,0x41,0x1e,0,3,0x99));
        assert(out.size()==1&&out[0].type==in::typeKeyDown&&in::sid(out[0].route)==0&&out[0].bytes[16]==3&&out[0].bytes[20]==0&&out[0].bytes[21]==0x41);
        out=encode(codec,wire::mouseMove(-5,7,3,0x99));
        assert(out.size()==1&&out[0].type==in::typeMouseRelative&&in::sid(out[0].route)==6&&out[0].bytes[16]==7&&out[0].bytes[20]==0xff&&out[0].bytes[21]==0xfb&&out[0].bytes[23]==7);
        out=encode(codec,wire::mouseButton(true,1,3,0x99));
        assert(out.size()==1&&out[0].type==in::typeMouseButtonDown&&in::sid(out[0].route)==0&&out[0].bytes[16]==8&&out[0].bytes[20]==1);
        out=encode(codec,wire::mouseWheel(0,120,3,0x99));
        assert(out.size()==1&&out[0].type==in::typeMouseWheel&&in::sid(out[0].route)==0&&out[0].bytes[22]==0&&out[0].bytes[23]==120);
        // A disconnected pad unregisters (neutral report, then an empty descriptor) and sends no state.
        out=encode(codec,wire::gamepad({},3,0x2000));
        assert(out.size()==2&&in::sid(out[0].route)==0&&out[0].bytes[13]==0x22&&out[1].bytes[22]==0&&out[1].bytes[23]==0);
        const in::Bytes heartbeat{2,0,0,0};
        assert(encode(codec,heartbeat).empty());
        assert(encode(codec,in::Bytes{0x23,0,0,0,0,0,0,0,1,0x99},in::Error::malformed).empty());
        assert(encode(codec,in::Bytes{0x63,0,0,0},in::Error::unsupported).empty());
    }
    {   // Sony DS4 HID synthesis: mask parsing, proved DS4 vectors, wire framing, rumble & fallback.
        namespace sony=opennow::classic::sony;
        assert(sony::parseHidDeviceMask("5")==5u);
        assert(sony::parseHidDeviceMask("0x5")==5u);
        assert(sony::parseHidDeviceMask(" 0X0f ")==0x0fu);
        assert(sony::parseHidDeviceMask("a")==0xau);
        assert(sony::parseHidDeviceMask("")==0u);
        assert(sony::parseHidDeviceMask("0x")==0u);
        assert(sony::parseHidDeviceMask("xyz")==0u);
        assert(sony::admitsDs4(0x5u)&&sony::admitsDs4(0x7u));
        assert(!sony::admitsDs4(0x4u)&&!sony::admitsDs4(0x1u)&&!sony::admitsDs4(0x0u)&&!sony::admitsDs4(0x2u));
        for(std::uint32_t mask=0;mask<=0x7u;++mask) {
            assert(sony::serverSupportsDs4(mask)==((mask&0x4u)!=0));
            assert(sony::serverSupportsDs5(mask)==((mask&0x2u)!=0));
            assert(sony::serverPermitsGame(mask)==((mask&0x1u)!=0));
            assert(sony::admitsDs4(mask)==((mask&0x5u)==0x5u));
        }

        // Proved contact encoding vectors from OpenNOW ds4.rs.
        assert(sony::detail::encodeContact(1,{true,-32768,-32768})==(std::array<std::uint8_t,4>{0x01,0x00,0x00,0x00}));
        assert(sony::detail::encodeContact(1,{false,0,0})==(std::array<std::uint8_t,4>{0x81,0xbf,0x73,0x1d}));
        assert(sony::detail::encodeContact(1,{true,0,1})==(std::array<std::uint8_t,4>{0x01,0xbf,0x73,0x1d}));
        assert(sony::detail::encodeContact(1,{true,16384,-16384})==(std::array<std::uint8_t,4>{0x01,0x9f,0xb5,0x0e}));
        assert(sony::detail::encodeContact(1,{true,32767,32767})==(std::array<std::uint8_t,4>{0x01,0x7f,0xe7,0x3a}));

        sony::Ds4ReportBuilder builder;
        sony::Snapshot neutral;neutral.connected=true;neutral.observedAtUs=0;
        const auto nr=builder.build(neutral);
        assert(nr[0]==0x01&&nr[1]==0x80&&nr[2]==0x80&&nr[3]==0x80&&nr[4]==0x80&&nr[5]==0x08&&nr[6]==0x00&&nr[7]==0x00);
        assert(nr[30]==0x1b&&nr[33]==1&&builder.trackingId(0)==0);

        sony::Snapshot active;
        active.connected=true;active.observedAtUs=16000;
        active.buttons=sony::btnSquare|sony::btnCross|sony::btnCircle|sony::btnTriangle|
                       sony::btnL1|sony::btnR1|sony::btnShare|sony::btnOptions|sony::btnL3|sony::btnR3|sony::btnUp;
        active.leftTrigger=200;active.rightTrigger=255;
        active.leftStickX=-32768;active.leftStickY=-32768; // up = 0x00 (non-inverted)
        active.rightStickX=32767;active.rightStickY=32767;  // down = 0xff
        active.touchpadClick=true;
        active.contacts[0]={true,0,0};
        const auto ar=builder.build(active);
        assert(ar[1]==0x00&&ar[2]==0x00&&ar[3]==0xff&&ar[4]==0xff);
        assert(ar[5]==0xf0&&ar[6]==0xff&&ar[7]==0x02&&ar[8]==200&&ar[9]==255);
        assert(ar[10]==0xb8&&ar[11]==0x0b); // (16000*3)>>4 == 3000 == 0x0bb8
        assert(ar[34]==16&&builder.trackingId(0)==1&&ar[35]==0x01);

        const auto rel=builder.buildRelease();
        assert(rel[1]==0x80&&rel[2]==0x80&&rel[5]==0x08&&rel[6]==0x00&&rel[7]==0x00&&rel[35]==0x81);

        // Attach / removal wire envelopes (26 bytes exact).
        const auto attach=sony::deviceChangeCommand(true,6);
        assert(attach.has_value()&&*attach==hex("0602160000000012120000000601000000010000000000000000"));
        const auto removal=sony::deviceChangeCommand(false,9);
        assert(removal.has_value()&&*removal==hex("0602160000000012120000000903000000010000000000000000"));
        for(std::uint8_t bad:{std::uint8_t(0),std::uint8_t(5),std::uint8_t(10),std::uint8_t(255)}) {
            assert(!sony::deviceChangeCommand(true,bad).has_value());
            assert(!sony::reportCommand(bad,nr).has_value());
        }

        // Report wire envelope (76 bytes exact).
        const auto repCmd=sony::reportCommand(7,nr);
        assert(repCmd.has_value()&&repCmd->size()==76);
        assert(in::Bytes(repCmd->begin(),repCmd->begin()+12)==hex("0d0248002211000000070400"));
        assert(std::equal(nr.begin(),nr.end(),repCmd->begin()+12));

        // Rumble output parser (0x0206 + 0x11 + lowId 6..9 + reportId 5 + enable 0x01).
        const auto rumblePkt=hex("06020d0011000000080400050100004080");
        unsigned seen=0;
        sony::forEachSonyRumble(rumblePkt.data(),rumblePkt.size(),[&](std::uint8_t slot,std::uint16_t lo,std::uint16_t hi) {
            assert(slot==2&&lo==0x8000u&&hi==0x4000u);++seen;
            const auto motors=opennow::rumbleMotors({0,lo,hi},100);
            assert(motors.large_motor==0x80&&motors.small_motor==0x40); // byte 5 left/large, byte 4 right/small
        });
        assert(seen==1);
        for(const char* badHex:{
            "06020c00110000000604000501000040",       // too short
            "06020d0012000000060400050100004080",     // wrong RI type
            "06020d0011000000050400050100004080",     // lowId 5
            "06020d00110000000a0400050100004080",     // lowId 10
            "06020d0011000000060400050000004080"}) {  // enable bit off
            const auto bad=hex(badHex);
            unsigned badSeen=0;
            sony::forEachSonyRumble(bad.data(),bad.size(),[&](std::uint8_t,std::uint16_t,std::uint16_t){++badSeen;});
            assert(badSeen==0);
        }

        // Rich slot mask suppresses XInput slot 0 cleanly.
        in::Codec masked;masked.setRichSlotMask(0x0101u);
        assert(encode(masked,gamepadFixture(0,0x0101)).size()==1); // empty descriptor only, no gamepad state

        // Masking a pad already announced retires it once: neutral report, then the empty descriptor.
        in::Codec live;encode(live,gamepadFixture(0,0x0101));
        const auto retired=live.setRichSlotMask(0x0101u,5000);
        assert(retired.size()==2&&retired[0].type==in::typeGamepad&&retired[1].type==0&&live.bitmap()==0);
        assert(retired[0].route==in::Route::controlReliable&&retired[1].route==in::Route::controlReliable);
        assert(in::Bytes(retired[0].bytes.begin()+44,retired[0].bytes.begin()+52)==hex("0000000000001388")); // big endian, as in the wrapper
        assert(live.setRichSlotMask(0x0101u,6000).empty()&&live.setRichSlotMask(0).empty());
        assert(encode(live,gamepadFixture(0,0x0101)).size()==2); // announced again after the fallback

        // A refused descriptor is repeated by the next packet, for a new pad and for a retired one.
        in::Codec refused;
        assert(encode(refused,gamepadFixture(0,0x0101)).size()==2);refused.descriptorRefused();assert(!refused.bitmap());
        assert(encode(refused,gamepadFixture(0,0x0101)).size()==2&&encode(refused,gamepadFixture(0,0x0101)).size()==1);
        assert(refused.setRichSlotMask(0x0101u).size()==2);refused.descriptorRefused();
        assert(refused.bitmap()==0x0101&&refused.setRichSlotMask(0x0101u).size()==2);

        // sonySnapshotFromPad preserves non-inverted Y and swapCrossCircle; Select becomes Share.
        PS5_PadData pad{};pad.connected=1;
        pad.buttons=PS5_PAD_BUTTON_CROSS|PS5_PAD_BUTTON_TOUCH_PAD;
        pad.leftStick={128,0};pad.rightStick={128,255};
        opennow::classic::play::InputSettings settings;settings.swapCrossCircle=true;
        const auto snap=opennow::classic::play::sonySnapshotFromPad(pad,settings,5000);
        assert(snap.connected&&!snap.touchpadClick&&(snap.buttons&sony::btnShare)&&(snap.buttons&sony::btnCircle)&&!(snap.buttons&sony::btnCross));
        assert(snap.leftStickY==-32767&&snap.rightStickY==32767);
        assert(sony::Ds4ReportBuilder{}.build(snap)[6]==0x10); // Share, nothing else
        // Every button and trigger lands on its own DS4 control.
        struct Row{unsigned pad;std::uint8_t b5,b6;};
        for(const auto& row:{Row{PS5_PAD_BUTTON_UP,0x00,0},Row{PS5_PAD_BUTTON_RIGHT,0x02,0},Row{PS5_PAD_BUTTON_DOWN,0x04,0},Row{PS5_PAD_BUTTON_LEFT,0x06,0},
                             Row{PS5_PAD_BUTTON_SQUARE,0x18,0},Row{PS5_PAD_BUTTON_CROSS,0x28,0},Row{PS5_PAD_BUTTON_CIRCLE,0x48,0},Row{PS5_PAD_BUTTON_TRIANGLE,0x88,0},
                             Row{PS5_PAD_BUTTON_L1,0x08,0x01},Row{PS5_PAD_BUTTON_R1,0x08,0x02},Row{PS5_PAD_BUTTON_OPTIONS,0x08,0x20},
                             Row{PS5_PAD_BUTTON_L3,0x08,0x40},Row{PS5_PAD_BUTTON_R3,0x08,0x80}}) {
            PS5_PadData one{};one.connected=1;one.buttons=row.pad;one.leftStick={128,128};one.rightStick={128,128};
            const auto report=sony::Ds4ReportBuilder{}.build(opennow::classic::play::sonySnapshotFromPad(one,{},0));
            assert(report[5]==row.b5&&report[6]==row.b6&&report[7]==0);
        }
        PS5_PadData triggers{};triggers.connected=1;triggers.analogButtons.l2=10;triggers.analogButtons.r2=200;
        const auto pulled=opennow::classic::play::sonySnapshotFromPad(triggers,{},0);
        assert(pulled.leftTrigger==10&&pulled.rightTrigger==200);
        assert(!opennow::classic::play::sonySnapshotFromPad(PS5_PadData{},{},0).connected);
    }
    std::puts("classic input codec passed");
}
