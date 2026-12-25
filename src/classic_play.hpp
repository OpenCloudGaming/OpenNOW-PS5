// SPDX-License-Identifier: GPL-3.0-or-later
// Piste 2 playable classic session (docs/CLASSIC_STREAMER.md): the PS5 input sources (DualSense
// state, the input queue fed by the touchpad mouse, launcher pointer, on-screen and physical
// keyboards and mice) turned into renderer input packets (stream/input_wire.hpp, protocol 3)
// for classic_input. Same pacing and key handling as Stream::input/events on the WebRTC path
// (gamepad state at most every 16 ms unless something changed, one stroke at a time with a
// 32 ms release, held physical keys and mouse buttons released on cancel or quit), but packets
// are collected instead of written to a peer connection: the SCTP layer queues them.
#pragma once
#include "classic_sony_hid.hpp"
#include "input/gamepad.hpp"
#include "input/input_queue.hpp"
#include "stream/input_wire.hpp"
#include <algorithm>
#include <cstdint>
#include <iterator>
#include <vector>
namespace opennow::classic::play {
using Packets=std::vector<wire::Bytes>;
struct InputSettings {int leftDeadzone=5,rightDeadzone=5,mouseSensitivity=100;bool swapCrossCircle=false;};
// The pad is the published one: its touchpad bit is the Select action (touchpad click or Options +
// Square), so it becomes Share. sony::btn* and the gamepad button bits have the same values.
inline sony::Snapshot sonySnapshotFromPad(const PS5_PadData& pad,const InputSettings& s,std::uint64_t observedAtUs) noexcept {
    const auto state=gamepadState(pad,s.leftDeadzone,s.rightDeadzone,s.swapCrossCircle);
    sony::Snapshot snap;
    snap.observedAtUs=observedAtUs;
    snap.connected=state.connected;
    snap.buttons=state.buttons;
    snap.leftTrigger=static_cast<std::uint8_t>(state.triggers);
    snap.rightTrigger=static_cast<std::uint8_t>(state.triggers>>8);
    // DS4 HID uses non-inverted Y (negative = up); gamepadState stays within +-32767.
    snap.leftStickX=state.lx;snap.leftStickY=static_cast<std::int16_t>(-state.ly);
    snap.rightStickX=state.rx;snap.rightStickY=static_cast<std::int16_t>(-state.ry);
    return snap;
}
class InputSource {
public:
    static constexpr int protocol=3;
    void setSonyHid(bool active) noexcept {
        if(sonyHidActive_==active)return;
        sonyHidActive_=active;
        if(!active){previous_={};inputSeen_=false;}
    }
    // nowUs paces the gamepad and key releases; stamp is the transport timestamp the packets carry.
    void collect(const PS5_PadData& pad,InputQueue& queue,const InputSettings& s,std::uint64_t nowUs,std::uint64_t stamp,Packets& out) {
        gamepad(pad,s,nowUs,stamp,out);
        events(queue,s,nowUs,stamp,out);
    }
    // Quit: every key, modifier and mouse button up, then a neutral (disconnected) pad.
    void release(std::uint64_t stamp,Packets& out) {
        releaseKey(stamp,out);
        while(physicalHeld_){const auto& k=physicalKeys_[--physicalHeld_];out.push_back(wire::key(false,k.vk,k.scan,0,protocol,stamp));}
        for(std::uint8_t b=1;b<=5;++b)if(mouseHeld_&(1U<<b))out.push_back(wire::mouseButton(false,b,protocol,stamp));
        mouseHeld_=0;
        if(inputSeen_&&!sonyHidActive_)out.push_back(wire::gamepad({},protocol,stamp));
        inputSeen_=false;previous_={};
    }
    unsigned long long gamepadPackets=0,keyPackets=0,mousePackets=0;
private:
    struct ModifierKey{std::uint8_t bit;std::uint16_t vk,scan;};
    static constexpr ModifierKey modifierKeys[]={{modifierShift,0xa0,0x2a},{modifierCtrl,0x11,0x1d},{modifierAlt,0x12,0x38}};
    void gamepad(const PS5_PadData& pad,const InputSettings& s,std::uint64_t now,std::uint64_t stamp,Packets& out) {
        if(sonyHidActive_)return;
        const auto state=gamepadState(pad,s.leftDeadzone,s.rightDeadzone,s.swapCrossCircle);
        const auto neutral=state.neutral();
        const bool immediate=!inputSeen_||state.buttons!=previous_.buttons||state.triggers!=previous_.triggers||
                             state.connected!=previous_.connected||(neutral&~previous_.neutral())!=0;
        if(!immediate&&now-lastGamepad_<16000)return;
        out.push_back(wire::gamepad(state,protocol,stamp));++gamepadPackets;
        previous_=state;inputSeen_=true;lastGamepad_=now;
    }
    void key(bool down,std::uint16_t vk,std::uint16_t scan,std::uint8_t modifiers,std::uint64_t stamp,Packets& out) {
        out.push_back(wire::key(down,vk,scan,modifiers,protocol,stamp));++keyPackets;
    }
    void releaseKey(std::uint64_t stamp,Packets& out) {
        if(keyHeld_){key(false,heldKey_.vk,heldKey_.scan,heldModifiers_,stamp,out);keyHeld_=false;}
        for(auto i=std::size(modifierKeys);i--;)if(const auto& m=modifierKeys[i];heldModifiers_&m.bit) {
            const auto next=static_cast<std::uint8_t>(heldModifiers_&~m.bit);
            key(false,m.vk,m.scan,next,stamp,out);heldModifiers_=next;
        }
    }
    void events(InputQueue& queue,const InputSettings& s,std::uint64_t now,std::uint64_t stamp,Packets& out) {
        for(unsigned guard=0;guard<64;++guard) {
            bool releasing=false;
            if(queue.takeCancel())releasing=true;
            if(keyHeld_&&now>=keyUpAt_) {
                const bool held=keyHeld_||heldModifiers_;
                releaseKey(stamp,out);
                if(held)nextKeyAt_=now+32000;
            }
            if(releasing) {
                releaseKey(stamp,out);
                while(physicalHeld_){const auto& k=physicalKeys_[--physicalHeld_];key(false,k.vk,k.scan,0,stamp,out);}
                for(std::uint8_t b=1;b<=5;++b)if(mouseHeld_&(1U<<b)){out.push_back(wire::mouseButton(false,b,protocol,stamp));++mousePackets;}
                mouseHeld_=0;
            }
            InputEvent e;
            if(!queue.take(e,!keyHeld_&&now>=nextKeyAt_))return;
            if(e.kind==InputEvent::Kind::cancel) {
                releaseKey(stamp,out);
                while(physicalHeld_){const auto& k=physicalKeys_[--physicalHeld_];key(false,k.vk,k.scan,0,stamp,out);}
                for(std::uint8_t b=1;b<=5;++b)if(mouseHeld_&(1U<<b)){out.push_back(wire::mouseButton(false,b,protocol,stamp));++mousePackets;}
                mouseHeld_=0;continue;
            }
            if(e.kind==InputEvent::Kind::move) {
                while(e.dx||e.dy) {
                    const int x=std::clamp(e.dx,-32768,32767),y=std::clamp(e.dy,-32768,32767);
                    out.push_back(wire::mouseMove(static_cast<std::int16_t>(x),static_cast<std::int16_t>(y),protocol,stamp,s.mouseSensitivity));++mousePackets;
                    e.dx-=x;e.dy-=y;
                }
            } else if(e.kind==InputEvent::Kind::wheel) {
                out.push_back(wire::mouseWheel(static_cast<std::int16_t>(e.dx),static_cast<std::int16_t>(e.dy),protocol,stamp));++mousePackets;
            } else if(e.kind==InputEvent::Kind::button) {
                if(e.button>=1&&e.button<=5) {
                    const unsigned bit=1U<<e.button;
                    if(e.down!=((mouseHeld_&bit)!=0)){out.push_back(wire::mouseButton(e.down,e.button,protocol,stamp));++mousePackets;mouseHeld_^=bit;}
                }
            } else if(e.kind==InputEvent::Kind::keyState) {
                unsigned at=0;
                while(at<physicalHeld_&&(physicalKeys_[at].vk!=e.key.vk||physicalKeys_[at].scan!=e.key.scan))++at;
                const bool held=at<physicalHeld_;
                // A release the cloud PC never saw (after a cancel) and a press it already holds are dropped.
                if(e.down&&!held&&physicalHeld_<std::size(physicalKeys_)){key(true,e.key.vk,e.key.scan,e.key.modifiers,stamp,out);physicalKeys_[physicalHeld_++]=e.key;}
                else if(!e.down&&held){key(false,e.key.vk,e.key.scan,e.key.modifiers,stamp,out);physicalKeys_[at]=physicalKeys_[--physicalHeld_];}
            } else {
                heldKey_=e.key;
                for(const auto& m:modifierKeys)if((e.key.modifiers&m.bit)&&!(heldModifiers_&m.bit)) {
                    const auto next=static_cast<std::uint8_t>(heldModifiers_|m.bit);
                    key(true,m.vk,m.scan,next,stamp,out);heldModifiers_=next;
                }
                key(true,e.key.vk,e.key.scan,heldModifiers_,stamp,out);
                keyHeld_=true;keyUpAt_=now+32000;
            }
        }
    }
    GamepadState previous_{};bool inputSeen_=false;bool sonyHidActive_=false;std::uint64_t lastGamepad_=0;
    KeyStroke heldKey_{};bool keyHeld_=false;std::uint8_t heldModifiers_=0;std::uint64_t keyUpAt_=0,nextKeyAt_=0;
    KeyStroke physicalKeys_[4*16+8]{};unsigned physicalHeld_=0;std::uint8_t mouseHeld_=0;
};
}
