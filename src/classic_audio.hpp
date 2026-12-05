// SPDX-License-Identifier: GPL-3.0-or-later
// Piste 2 (docs/CLASSIC_STREAMER.md): the classic seat's audio. Upstream OpenNOW f9f59c83
// announces rtcAudioOnNativeBundle:1 and receives standard WebRTC audio on the DTLS bundle
// (str0m): Opus at 48 kHz stereo, payload type 111, RED 63 (nvst_rtsp.rs audioTrack,
// nvst.rs GFN_OPUS_PAYLOAD_TYPE / GFN_RED_PAYLOAD_TYPE), protected with DTLS-SRTP keys
// (RFC 5764 "EXTRACTOR-dtls_srtp") in the negotiated SRTP_AES128_CM_HMAC_SHA1_80 or _32
// profile. This is the RFC 3711 AES-CM / HMAC-SHA1 receiver for it (and the sender the host
// tests use as the seat). Pure and host-testable (mbedtls).
#pragma once
#include "classic_media.hpp"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>
namespace opennow::classic::audio {
using Bytes=std::vector<std::uint8_t>;
inline constexpr std::uint8_t opusPayload=111,redPayload=63;
struct CmKeys {std::uint8_t cipher[16]{},salt[14]{},auth[20]{};unsigned tagLength=10;};
// RFC 3711 4.3 key derivation (key derivation rate 0) for SRTP (labels 0, 1, 2).
bool deriveCm(const std::uint8_t (&masterKey)[16],const std::uint8_t (&masterSalt)[14],unsigned tagLength,CmKeys& out);
// RFC 5764 4.2: the 60 exported bytes are client key, server key, client salt, server salt.
// The classic client is the DTLS client: it receives with the server's half.
bool receiveKeys(const std::uint8_t (&material)[60],bool client,unsigned tagLength,CmKeys& out);
bool sendKeys(const std::uint8_t (&material)[60],bool client,unsigned tagLength,CmKeys& out);
// AES-CM keystream XOR for one packet (exposed for the RFC 3711 B.2 vector).
void cmTransform(const CmKeys&,std::uint32_t ssrc,std::uint64_t index,std::uint8_t* data,std::size_t size);
class CmReceiver {
public:
    explicit CmReceiver(const CmKeys& keys):keys_(keys){}
    // Authenticates and decrypts one SRTP packet; payload excludes RTP padding.
    bool unprotect(const std::uint8_t* data,std::size_t size,media::Rtp& header,Bytes& payload);
    unsigned long long authFailed=0,replayed=0;
private:
    CmKeys keys_;std::optional<std::uint64_t> highest_;std::uint32_t ssrc_=0;
};
// Seat side for tests: RTP header (12 bytes) + payload -> SRTP with the given rollover counter.
Bytes protect(const CmKeys&,const Bytes& rtpHeader,const Bytes& payload,std::uint32_t roc);
}
