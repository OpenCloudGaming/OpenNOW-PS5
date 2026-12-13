// SPDX-License-Identifier: GPL-3.0-or-later
// Minimal ISO BMFF (MP4) reader for the GeForce NOW queue ads: one progressive file held in
// memory, its first H.264 video track and first AAC audio track, with their sample tables.
// Fragmented files (moof) are not supported; the caller reports the ad as failed.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace opennow::ad {
struct Mp4Sample {
    std::uint64_t offset=0;
    std::uint32_t size=0;
    std::int64_t dts=0,pts=0; // track timescale units
    std::uint32_t duration=0;  // stts delta, track timescale units
    bool key=false;
};
struct Mp4Track {
    bool present=false;
    std::uint32_t timescale=0;
    std::vector<Mp4Sample> samples;
    std::vector<std::uint8_t> config; // avcC record (video) or AudioSpecificConfig (audio)
    unsigned width=0,height=0;        // video
    unsigned sampleRate=0,channels=0; // audio, from the sample entry
    std::int64_t firstPts=0;          // smallest presentation time
    std::int64_t endPts=0;            // presentation end of the last sample
    // Presentation time of a sample in microseconds from the start of the track.
    std::int64_t microseconds(std::int64_t pts) const noexcept {
        return timescale?static_cast<std::int64_t>((static_cast<long double>(pts-firstPts)*1000000.0L)/timescale):0;
    }
    std::int64_t durationUs() const noexcept {return microseconds(endPts);}
};
struct Mp4 {
    Mp4Track video,audio;
};
constexpr std::size_t maxMp4Samples=200000;
// Returns nullptr on success, otherwise a short reason. At least one supported track is required.
const char* parseMp4(const std::uint8_t* data,std::size_t size,Mp4& out) noexcept;
}
