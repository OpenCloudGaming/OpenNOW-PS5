// SPDX-License-Identifier: GPL-3.0-or-later
// The console side of physical_input.hpp: opens the system's keyboard and
// mouse for the signed-in user and reads them once per frame.
#pragma once
#include "physical_input.hpp"
#include <cstdint>

namespace opennow::physical {
class Devices {
public:
    static constexpr unsigned keyboardPorts=4;
    // Loads libSceKeyboard and libSceMouse; call once at startup.
    static void preload() noexcept;
    // Opens whatever is not open yet (a keyboard plugged in later is picked
    // up by a later call). Cheap when everything is open.
    void open(int userId) noexcept;
    // Reads the devices. Returns false when none is open.
    bool readKeyboard(KeyboardState& out) noexcept;
    bool readMouse(MouseFrame& out) noexcept;
    bool complete() const noexcept;
private:
    int user_=-1;
    bool initialized_=false;
    std::int32_t keyboard_[keyboardPorts]{-1,-1,-1,-1};
    std::int32_t mouse_=-1;
    std::uint64_t newest_=0;
    bool connected_[keyboardPorts]{};
    bool keyboardLogged_[keyboardPorts]{}, mouseLogged_=false;
};
}
