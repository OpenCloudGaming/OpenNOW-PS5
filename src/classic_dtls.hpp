// SPDX-License-Identifier: GPL-3.0-or-later
// Piste 2: the NVST bundle's DTLS endpoint (docs/CLASSIC_STREAMER.md). Upstream's
// run_nvst_webrtc_bundle (str0m) arms ICE-controlling + DTLS client on the bundle socket,
// and the native session waits for DTLS "Connected" (authenticated transport) before PLAY.
// This is a datagram-driven mbedtls DTLS 1.2 endpoint: the caller owns the socket, feeds
// received records with input(), calls step() regularly and sends what step() emits.
// It keeps a fresh self-signed ECDSA P-256 certificate whose SHA-256 fingerprint is
// announced (a=fingerprint / x-nv-general.dtlsFingerprintV2).
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
namespace opennow::classic::dtls {
using Bytes=std::vector<std::uint8_t>;
enum class State {idle,handshake,connected,failed};
class Endpoint {
public:
    Endpoint();
    ~Endpoint();
    Endpoint(const Endpoint&)=delete;
    Endpoint& operator=(const Endpoint&)=delete;
    // Generates the key and certificate; fingerprint gets "AB:CD:..." (SHA-256, upper case).
    bool init(bool client,std::string& fingerprint,std::string& error);
    // Pins the peer certificate to the SHA-256 fingerprint from authenticated signaling (the
    // DESCRIBE dtlsFingerprint). Once pinned, a handshake whose peer certificate is missing or
    // does not match (an empty pin never matches) ends in failed before any application data
    // or SRTP keys are exposed. Without a pin any self-signed peer is accepted.
    void expectPeer(const std::string& fingerprint);
    // A record received from the peer (first byte 20..63).
    void input(const std::uint8_t*,std::size_t);
    // Drives the handshake (and its retransmission timer); outgoing records go to out.
    State step(std::uint64_t nowMs,std::vector<Bytes>& out);
    State state() const;
    int lastError() const;               // mbedtls error code of the failure, 0 otherwise
    std::string peerFingerprint() const; // SHA-256 of the peer certificate, "AB:CD:..."
    std::string cipher() const;          // negotiated suite name once connected
    std::string srtpProfile() const;     // use_srtp profile name once connected (may be empty)
    unsigned records() const;            // records sent so far
    // RFC 5764 4.2 keying material ("EXTRACTOR-dtls_srtp", 60 bytes: client key, server key,
    // client salt, server salt for the AES-128 profiles) once connected; false otherwise.
    bool srtpMaterial(std::uint8_t (&out)[60]) const;
    unsigned srtpTagLength() const;      // 10 (HMAC_SHA1_80), 4 (_32), 0 when no profile was negotiated
    // Application data once connected (the SCTP association rides on this).
    bool write(const std::uint8_t*,std::size_t,std::vector<Bytes>& out);
    // >0 bytes, 0 none, <0 closed/error. A close or fatal error moves the endpoint to failed,
    // so write() refuses from then on.
    long read(std::uint8_t*,std::size_t,std::vector<Bytes>& out);
    // Sends close_notify and leaves connected (failed); for tests and an orderly local close.
    void close(std::vector<Bytes>& out);
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
// "sha-256 AB:cd:.." or "abcd.." -> "ABCD.." (hex only) for comparisons.
std::string normalizeFingerprint(const std::string&);
// lastError() after a pinned handshake met a missing or different peer fingerprint.
inline constexpr int errorPeerFingerprint=-0x2700; // MBEDTLS_ERR_X509_CERT_VERIFY_FAILED
}
