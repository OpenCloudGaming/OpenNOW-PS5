// SPDX-License-Identifier: GPL-3.0-or-later
// Module ids and open parameters follow prospero-win's native/pw_hid_ps5.c
// (LGPL-2.1-or-later), which reads the same devices on PS5 hardware: the
// system loads these modules by id. Their functions are imported directly,
// as the hardware decoder imports libSceVideodec2 (looking them up with
// sceKernelDlsym did not open them in this title on the console). The SDK has a
// libSceKeyboard stub; tooling/native/mouse_link_stub.c declares libSceMouse.
// Keyboards are opened on ports 0..3: a Bluetooth keyboard the PS5 menus use
// need not be on port 0.
#include "physical_devices.hpp"
#include <cstdio>

extern "C" {
int32_t sceSysmoduleLoadModule(uint32_t id);
int sceKeyboardInit();
int sceKeyboardOpen(int32_t user,int32_t type,int32_t index,const void* param);
int sceKeyboardReadState(int32_t handle,void* state);
int sceMouseInit();
int sceMouseOpen(int32_t user,int32_t type,int32_t index,const void* param);
int sceMouseRead(int32_t handle,void* records,int32_t count);
void opennow_media_note(const char*);
}

namespace opennow::physical {
namespace {
constexpr uint32_t keyboardModule=0x0106, mouseModule=0x00a9;
int keyboardStatus=-1, mouseStatus=-1;
int keyboardInit=-1, mouseInit=-1;
}

void Devices::preload() noexcept {
    keyboardStatus=sceSysmoduleLoadModule(keyboardModule);
    mouseStatus=sceSysmoduleLoadModule(mouseModule);
    char line[96];
    std::snprintf(line,sizeof(line),"INPUT preload keyboard=%#x mouse=%#x",static_cast<unsigned>(keyboardStatus),static_cast<unsigned>(mouseStatus));
    opennow_media_note(line);
}

bool Devices::complete() const noexcept {
    if(mouse_<0)return false;
    for(const auto handle:keyboard_)if(handle<0)return false;
    return true;
}

void Devices::open(int userId) noexcept {
    if(userId!=user_) {
        user_=userId;mouse_=-1;mouseLogged_=false;
        for(unsigned i=0;i<keyboardPorts;++i){keyboard_[i]=-1;keyboardLogged_[i]=false;connected_[i]=false;}
    }
    if(user_<0)return;
    char line[160];
    if(!initialized_) {
        if(keyboardStatus>=0)keyboardInit=sceKeyboardInit();
        if(mouseStatus>=0)mouseInit=sceMouseInit();
        initialized_=true;
        std::snprintf(line,sizeof(line),"INPUT init keyboard=%#x mouse=%#x",static_cast<unsigned>(keyboardInit),static_cast<unsigned>(mouseInit));
        opennow_media_note(line);
    }
    if(keyboardStatus>=0) {
        for(unsigned i=0;i<keyboardPorts;++i) {
            if(keyboard_[i]>=0)continue;
            const std::uint8_t param[8]{};
            const int handle=sceKeyboardOpen(user_,0,static_cast<int32_t>(i),param);
            if(handle>=0)keyboard_[i]=handle;
            if(handle>=0||!keyboardLogged_[i]) {
                std::snprintf(line,sizeof(line),"INPUT keyboard index=%u open=%#x user=%d",i,static_cast<unsigned>(handle),user_);
                opennow_media_note(line);
            }
            keyboardLogged_[i]=handle<0;
        }
    }
    if(mouseStatus>=0&&mouse_<0) {
        // Every mouse through one handle; one device where the system refuses that.
        std::uint8_t param[8]{1};
        int handle=sceMouseOpen(user_,0,0,param);
        if(handle<0){param[0]=0;handle=sceMouseOpen(user_,0,0,param);}
        if(handle>=0)mouse_=handle;
        if(handle>=0||!mouseLogged_) {
            std::snprintf(line,sizeof(line),"INPUT mouse open=%#x merged=%u user=%d",static_cast<unsigned>(handle),param[0],user_);
            opennow_media_note(line);
        }
        mouseLogged_=handle<0;
    }
}

bool Devices::readKeyboard(KeyboardState& out) noexcept {
    out=KeyboardState{};
    bool any=false;
    for(unsigned i=0;i<keyboardPorts;++i) {
        if(keyboard_[i]<0)continue;
        std::uint8_t state[keyboardStateSize]{};
        if(sceKeyboardReadState(keyboard_[i],state)!=0)continue;
        any=true;
        const auto port=parseKeyboard(state);
        if(port.connected!=connected_[i]) {
            connected_[i]=port.connected;
            char line[64];std::snprintf(line,sizeof(line),"INPUT keyboard index=%u connected=%d",i,port.connected?1:0);
            opennow_media_note(line);
        }
        if(!port.connected)continue;
        out.connected=true;
        out.modifiers|=port.modifiers;
        out.keys|=port.keys;
    }
    return any;
}

bool Devices::readMouse(MouseFrame& out) noexcept {
    out=MouseFrame{};
    if(mouse_<0)return false;
    static std::uint8_t records[mouseRecords*mouseRecordSize];
    int got=sceMouseRead(mouse_,records,static_cast<int32_t>(mouseRecords));
    if(got<=0)return got==0;
    if(got>static_cast<int>(mouseRecords))got=static_cast<int>(mouseRecords);
    out=parseMouse(records,got,newest_);
    return true;
}
}
