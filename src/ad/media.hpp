// SPDX-License-Identifier: GPL-3.0-or-later
// Queue ad containers other than MP4, without any network access: what a downloaded file is
// (sniffed from its bytes, never from its name), HLS playlists, MPEG-TS and WebM turned into the
// same sample tables as an MP4, and VAST documents.
#pragma once
#include "mp4.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace opennow::ad {
enum class Container { unknown, mp4, hls, ts, webm, vast };
Container sniff(const std::uint8_t* data,std::size_t size) noexcept;
const char* containerName(Container) noexcept;

// Resolves a playlist reference against the playlist's own URL. HTTPS only: false otherwise.
bool resolveUrl(const std::string& base,const std::string& reference,std::string& out);

struct HlsRange {std::uint64_t offset=0,length=0;bool set=false,explicitOffset=false;};
// key: index in HlsPlaylist::keys of the AES-128 key the part is encrypted with, -1 in clear.
struct HlsPart {std::string url;HlsRange range;int key=-1;std::uint8_t iv[16]{};};
struct HlsPlaylist {
    bool master=false;
    // Master: the variant and audio rendition to play (empty audio: muxed in the variant).
    std::string variant,audio;
    // Media playlist.
    HlsPart init;bool hasInit=false;
    std::vector<HlsPart> segments;
    std::vector<std::string> keys; // AES-128 key URLs
    bool encrypted=false;          // SAMPLE-AES or another method this player cannot decrypt
};
constexpr std::size_t maxHlsSegments=600;
// Returns nullptr on success, otherwise a short reason. A master playlist picks the variant
// closest to 720p (at most 720p when there is one) and its default audio rendition. AES-128
// segments carry their key and IV (explicit, or the media sequence number); SAMPLE-AES and DRM
// playlists are refused.
const char* parseHls(const std::string& text,const std::string& url,HlsPlaylist& out);

// Demuxes an MPEG-TS stream (H.264 stream type 0x1B, HEVC 0x24, AAC ADTS 0x0F): the payloads are copied to
// out, which the returned sample offsets point into. Video samples are Annex B access units
// (no avcC: the decoder reads SPS/PPS in band); audio samples are raw AAC frames with an
// AudioSpecificConfig built from the ADTS header. Timescale 90000.
const char* demuxTs(const std::uint8_t* data,std::size_t size,std::vector<std::uint8_t>& out,Mp4& tracks);

// Reads a WebM/Matroska file in place (sample offsets point into data): the first VP8, VP9,
// H.264 or HEVC video track and the first Opus, Vorbis or AAC audio track. Laced blocks (Xiph,
// fixed, EBML) are split into frames. Encoded (compressed or encrypted) tracks are skipped.
// Timescale: ticks of the segment's TimestampScale (1 ms by default).
const char* demuxWebm(const std::uint8_t* data,std::size_t size,Mp4& tracks);

// A VAST document's first ad: a Wrapper names the next document; an InLine lists its video files.
// Trackers are the ad server's own pings: Impression and start when the ad really starts,
// complete when it really ends (a wrapper's trackers count as well as the final ad's).
struct VastAd {
    std::string wrapper;            // VASTAdTagURI, empty for an InLine ad
    std::vector<std::string> media; // MediaFile URLs this player may play, best first
    std::vector<std::string> start,complete;
};
constexpr std::size_t maxVastMedia=6,maxVastTrackers=16;
const char* parseVast(const std::string& xml,const std::string& url,VastAd& out);
// Fills the macros a tracker may carry: [CACHEBUSTING] (8 random digits) and [TIMESTAMP].
std::string vastTrackerUrl(const std::string& tracker,unsigned random,long long unixSeconds);
}
