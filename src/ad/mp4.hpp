// SPDX-License-Identifier: GPL-3.0-or-later
// Minimal ISO BMFF (MP4) reader for the GeForce NOW queue ads: one file held in memory, its first
// supported video track (H.264, HEVC, VP8, VP9) and audio track (AAC, Opus), with their samples. Progressive files (sample
// tables in moov) and fragmented ones (moof/traf/trun after moov, as HLS fMP4 segments
// concatenated after their init segment) are both read.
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
enum class Codec : std::uint8_t { none, h264, hevc, vp8, vp9, aac, opus, vorbis };
struct Mp4Track {
    bool present=false;
    Codec codec=Codec::none;
    std::uint32_t id=0;               // tkhd track_ID, matched by the fragments
    std::uint32_t timescale=0;
    std::vector<Mp4Sample> samples;
    // Decoder extradata: avcC, hvcC, AudioSpecificConfig, OpusHead or Vorbis headers; empty for
    // VP8/VP9 and for Annex B video (parameter sets in band).
    std::vector<std::uint8_t> config;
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
// Sets firstPts and endPts from the samples (also used by the MPEG-TS reader).
void finishTrack(Mp4Track& track) noexcept;
}
