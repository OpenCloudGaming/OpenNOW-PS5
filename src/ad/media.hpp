// SPDX-License-Identifier: GPL-3.0-or-later
// Queue ad containers other than a progressive MP4, without any network access: what a
// downloaded file is (sniffed from its bytes, never from its name), HLS playlists, and
// MPEG-TS segments turned into the same sample tables as an MP4.
#pragma once
#include "mp4.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace opennow::ad {
enum class Container { unknown, mp4, hls, ts, webm };
Container sniff(const std::uint8_t* data,std::size_t size) noexcept;
const char* containerName(Container) noexcept;

// Resolves a playlist reference against the playlist's own URL. HTTPS only: false otherwise.
bool resolveUrl(const std::string& base,const std::string& reference,std::string& out);

struct HlsRange {std::uint64_t offset=0,length=0;bool set=false;};
struct HlsPart {std::string url;HlsRange range;};
struct HlsPlaylist {
    bool master=false;
    // Master: the variant and audio rendition to play (empty audio: muxed in the variant).
    std::string variant,audio;
    // Media playlist.
    HlsPart init;bool hasInit=false;
    std::vector<HlsPart> segments;
    bool encrypted=false;
};
constexpr std::size_t maxHlsSegments=600;
// Returns nullptr on success, otherwise a short reason. A master playlist picks the H.264/AAC
// variant closest to 720p (at most 720p when there is one) and its default audio rendition.
const char* parseHls(const std::string& text,const std::string& url,HlsPlaylist& out);

// Demuxes an MPEG-TS stream (H.264 stream type 0x1B, AAC ADTS 0x0F): the payloads are copied to
// out, which the returned sample offsets point into. Video samples are Annex B access units
// (no avcC: the decoder reads SPS/PPS in band); audio samples are raw AAC frames with an
// AudioSpecificConfig built from the ADTS header. Timescale 90000.
const char* demuxTs(const std::uint8_t* data,std::size_t size,std::vector<std::uint8_t>& out,Mp4& tracks);
}
