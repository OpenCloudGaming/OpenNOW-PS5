// SPDX-License-Identifier: GPL-3.0-or-later
// Piste 2 (docs/CLASSIC_STREAMER.md): renderer input packets -> NVST classic control commands,
// ported from upstream OpenNOW f9f59c83 opennow-streamer-transport nvst_input.rs NvstInputCodec.
// The input sources produce the same packets as on WebRTC (stream/input_wire.hpp, protocol 3
// wrapper 0x23 + timestamp + 0x22 single / 0x21 length-prefixed events). The classic seat wants
// them re-wrapped: keyboard, mouse buttons and wheel as remote input 0x0206 on
// control_channel_reliable (SID 0), relative/absolute mouse motion as 0x0206 on
// control_channel_partially_reliable (SID 6), gamepad state as 0x020d with a per-pad sequence on
// input_channel_partially_reliable (SID 10), preceded by a device descriptor (0x020d, SID 0)
// whenever the set of connected pads changes. Pure and host-testable.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>
namespace opennow::classic::input {
using Bytes=std::vector<std::uint8_t>;
enum class Route {controlReliable,controlPartial,inputPartial};
std::uint16_t sid(Route); // 0, 6, 10
inline constexpr std::uint32_t typeHeartbeat=2,typeKeyDown=3,typeKeyUp=4,typeMouseAbsolute=5,typeMouseRelative=7,typeMouseButtonDown=8,
                               typeMouseButtonUp=9,typeMouseWheel=10,typeGamepad=12,typeHaptics=13,typeLockKeys=19,typeText=23,typeMouseSettings=25;
struct Encoded {
    Route route=Route::controlReliable;Bytes bytes;bool meaningful=false;
    std::uint32_t type=0; // renderer input type it came from (0: device descriptor / release)
};
enum class Error {none,malformed,unsupported};
class Codec {
public:
    // One renderer packet; on success appends the classic commands to out (nothing on error).
    Error encode(const std::uint8_t* packet,std::size_t size,std::uint64_t fallbackUs,std::vector<Encoded>& out);
    std::array<std::uint16_t,4> sequences{};
    std::optional<std::uint16_t> bitmap() const {return bitmap_;}
    // Returns the commands that retire (neutral report + descriptor) announced pads the mask now hides.
    std::vector<Encoded> setRichSlotMask(std::uint16_t mask,std::uint64_t timestampUs=0);
    // The last descriptor was not sent: the next gamepad packet repeats the topology change.
    void descriptorRefused() {bitmap_=previousBitmap_;}
private:
    void topology(std::uint16_t previous,std::uint16_t filtered,std::uint64_t timestampUs,std::vector<Encoded>& out);
    std::optional<std::uint16_t> bitmap_,previousBitmap_;
    std::optional<std::array<std::uint8_t,38>> lastReport_;
    std::uint16_t richSlotMask_=0;
};
// remote_input_message: 0x0206 around remote input packet 0x0e, padded, with one or two LE timestamps.
Encoded remoteInputMessage(const Bytes& inner,std::uint64_t timestampUs);
const char* typeName(std::uint32_t type);
}
