// SPDX-License-Identifier: GPL-3.0-or-later
// Classic NVST media pieces for the piste 2 stream attempt (docs/CLASSIC_STREAMER.md),
// following upstream OpenNOW f9f59c83 native/opennow-streamer-transport nvst.rs and
// native/opennow-streamer/src/nvst_rtsp*.rs: SETUP/ANNOUNCE helpers, the Mjolnir video
// socket's STUN/NATT pings, SRTP AES-256-GCM (8-byte tag) with GFN's KDF labels, SRTCP
// receiver reports, the 0x4753 NV video header and access-unit assembly with Cauchy Reed-Solomon FEC repair.
// Pure and host-testable: no sockets, clocks or decoders here.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>
namespace opennow::classic::media {
using Bytes=std::vector<std::uint8_t>;

// ---- SDP / RTSP (nvst_rtsp.rs) ----
// Last value of a=x-nv-<name>: or a=<name>: in the first "||" section, across ";;" parts.
std::optional<std::string> attribute(const std::string& sdp,const std::string& name);
// a=control of the first m=<kind> block of the first section.
std::string mediaControl(const std::string& sdp,const char* kind);
// video_setup_candidates: "streamid=video/0" official form, the raw control, then absolute forms.
std::vector<std::string> setupCandidates(const std::string& control,const std::string& target);
// Transport "source=IP;X-GS-ServerPort=a-b" (range bounded to 16 ports).
bool parseVideoPeer(const std::string& transport,std::string& ip,std::uint16_t& port,std::uint16_t& end);
std::string incrementHex(const std::string& value);
// general.iceUsernameFragment (or V2) followed by the decimal general.serverBundlePort.
std::string bundleNattUsername(const std::string& sdp);
std::string resolveRemoteUfrag(const std::optional<std::string>& pingPayload,const std::string& described,
                               const std::string& bundleUsername,int pingVersion);
// runtime.encryptionKey (64 hex) + runtime.encryptionKeyId from DESCRIBE, when the server picks it.
bool runtimeKey(const std::string& sdp,std::string& keyHex,std::uint32_t& keyId);
// nv-video-qos-{feedback,timings,blob-stats}-version of the first video block. -1 missing, -2 malformed.
struct QosOffers {int feedback=-1,timings=-1,blobStats=-1;bool v5() const {return timings>=5&&blobStats>=9;}};
QosOffers qosOffers(const std::string& sdp);
// "x.y.z" or "1.2.3.4": IPv4 literal check; GFN dashed hostnames ("1-2-3-4.x") map to the IP.
bool ipv4Literal(const std::string& host,std::string& ip);

// Bitrate ceiling of the official client (vqos[0].bw.maximumBitrateKbps clamped to <= 100000).
inline constexpr unsigned maxAnnounceBitrateKbps=100000;
struct AnnounceParams {
    unsigned width=3840,height=2160,fps=120,bitrateKbps=100000;
    int bitStreamFormat=1; // 0 H264, 1 HEVC, 2 AV1
    unsigned bitDepth=10;bool chroma444=false,hdr=false;
    std::string keyHex;std::uint32_t keyId=0;
    std::uint16_t bundlePort=0,videoPort=0;std::string localAddress;
    std::string ufrag,password,fingerprint;
    unsigned packetSize=1280;
    bool rtcpOnSctp=false,microphone=false,qosTimingsV5=false,unifiedSocket=false;
};
std::string buildAnnounce(const AnnounceParams&);
// HDR static metadata in one HEVC Annex-B access unit: prefix SEI (NAL 39) payload types 137
// (mastering display colour volume) and 144 (content light level).
struct HdrSei {bool mastering=false,contentLight=false;};
HdrSei hdrSei(const std::uint8_t* data,std::size_t size) noexcept;
// negotiated_announce + forward_server_features (FEC/pacing/bitrate limits from DESCRIBE).
std::string negotiatedAnnounce(const std::string& announce,const std::string& describe);
// omit_server_announce_attributes: drop server-negotiated keys whose value equals DESCRIBE.
std::string omitServerAnnounce(const std::string& announce,const std::string& describe);
// advertised_srtp_profile over SETUP header values then the DESCRIBE lines.
std::string srtpProfile(const std::vector<std::pair<std::string,std::string>>& setupHeaders,const std::string& describe);

// ---- SRTP / SRTCP (AEAD_AES_256_GCM[_8]) ----
struct SrtpKeys {
    std::array<std::uint8_t,32> rtpKey{},rtcpKey{};
    std::array<std::uint8_t,12> rtpSalt{},rtcpSalt{};
    unsigned tagLength=8;
};
// Master key 32 bytes, master salt = the 12 bytes of "{keyId:024X}", RFC 3711 AES-CM KDF with
// labels 0x00/0x02 (RTP) and 0x03/0x05 (RTCP).
bool deriveKeys(const std::uint8_t (&master)[32],std::uint32_t keyId,unsigned tagLength,SrtpKeys& out);
bool hexBytes(const std::string& hex,std::uint8_t* out,std::size_t size);
struct Rtp {
    std::uint8_t payloadType=0;bool marker=false,padding=false;
    std::uint16_t sequence=0;std::uint32_t timestamp=0,ssrc=0;
    std::size_t payloadOffset=0;
    bool hasNv=false;std::array<std::uint8_t,16> nv{};
};
bool parseRtp(const std::uint8_t* data,std::size_t size,Rtp& out);
class SrtpReceiver {
public:
    explicit SrtpReceiver(const SrtpKeys& keys):keys_(keys){}
    // Authenticates and decrypts one SRTP packet; payload is the RTP payload without padding.
    bool unprotect(const std::uint8_t* data,std::size_t size,Rtp& header,Bytes& payload,std::uint64_t& index);
private:
    SrtpKeys keys_;std::optional<std::uint64_t> highest_;
};
// AES-GCM tag protected receiver report, upstream protect_srtcp_receiver_report_gcm byte for byte.
Bytes srtcpReceiverReport(const SrtpKeys& keys,std::uint32_t srtcpIndex,std::uint32_t mediaSsrc,std::uint8_t fractionLost,
                          std::int32_t cumulativeLost,std::uint32_t highestSequence,std::uint32_t jitter);
// Test helper and documentation of the wire format: RTP header + payload -> SRTP.
Bytes srtpProtect(const SrtpKeys& keys,const Bytes& rtpHeader,const Bytes& payload,std::uint32_t roc);

// ---- STUN (ICE binding and NATT hole punch, pingVersion 6) ----
inline constexpr std::uint32_t stunMagic=0x2112a442;
std::uint32_t crc32(const std::uint8_t* data,std::size_t size);
// Binding request with USERNAME, MESSAGE-INTEGRITY (HMAC-SHA1 with key) and FINGERPRINT.
Bytes stunRequest(const std::string& username,const std::string& key,const std::uint8_t (&transaction)[12]);
// Plain RFC 5389 Binding Request (public STUN servers) and its mapped address
// (XOR-MAPPED-ADDRESS, else MAPPED-ADDRESS) when the transaction matches.
Bytes stunBindingRequest(const std::uint8_t (&transaction)[12]);
bool stunMappedAddress(const std::uint8_t*,std::size_t,const std::uint8_t (&transaction)[12],std::uint32_t& ip,std::uint16_t& port);
// "type=0001 len=N attrs=[0006:13 0008:20 8028:4]": attribute types and lengths, no values.
std::string stunShape(const Bytes&);
// ICE connectivity check as an ICE-controlling agent sends it (str0m): USERNAME, PRIORITY,
// ICE-CONTROLLING (tiebreaker), USE-CANDIDATE when nominating, then MESSAGE-INTEGRITY and FINGERPRINT.
Bytes iceRequest(const std::string& username,const std::string& key,const std::uint8_t (&transaction)[12],std::uint32_t priority,std::uint64_t tiebreaker,bool useCandidate);
struct StunCredentials {std::string localUfrag,localPassword,remoteUfrag,remotePassword;};
enum class Stun {notStun,invalid,request,success};
// handle_stun_datagram: answers valid requests ("local:remote" + local password) with an
// XOR-MAPPED-ADDRESS success; accepts success responses signed with the remote password.
Stun handleStun(const std::uint8_t* data,std::size_t size,const StunCredentials&,std::uint32_t sourceIpv4,
                std::uint16_t sourcePort,Bytes& response);

// ---- NV video packets and frames ----
struct NvHeader {
    std::uint32_t packetIndex=0,frameIndex=0;
    std::uint8_t flags=0,block=0,lastBlock=0;
    unsigned shard=0,dataShards=0,repairPercent=0;
    bool fec=false;
    bool startOfFrame() const {return (flags&0x04)&&block==0;}
    bool endOfFrame() const {return (flags&0x02)&&block==lastBlock;}
};
NvHeader parseNv(const std::array<std::uint8_t,16>& extension);
// assembled_video_payload: strips the GFN frame header (version 1/0x81, sender extensions,
// 0x202 encoded length) or seeks the Annex-B start code. False when no picture is left.
bool stripFrameHeader(Bytes& frame,int& frameType);
bool keyframe(const Bytes& accessUnit,bool hevc);
struct Frame {std::uint32_t index=0;Bytes bytes;bool keyframe=false;int frameType=-1;unsigned packets=0;};

// ---- Video FEC (nvst.rs reconstruct_nvst_cauchy_data) ----
// GameStream's systematic Cauchy Reed-Solomon over GF(2^8) (polynomial 0x11d): parity row p
// covers data shard d with 1/((parityShards+d) xor p). A shard is the whole decrypted RTP
// packet (header, NV extension, payload) zero-padded to packetSize + 16.
namespace fec {
std::uint8_t multiply(std::uint8_t a,std::uint8_t b) noexcept;
std::uint8_t coefficient(std::size_t dataIndex,std::size_t parityIndex,std::size_t parityShards) noexcept; // 0: invalid
// Fills the missing data shards from present parity shards; false when not solvable.
bool reconstruct(std::vector<std::optional<Bytes>>& shards,std::size_t dataShards,std::size_t parityShards,std::size_t shardLength);
// Encoder side, for tests: parity shards of equal-length (padded) data shards.
std::vector<Bytes> parity(const std::vector<Bytes>& data,std::size_t parityShards);
}

// Collects data shards per frame and block, repairs missing data shards from FEC parity when
// the raw packets are given (setShardLength), emits complete frames in frame order, and gives
// up on frames that fall too far behind.
// NACK (upstream nvst.rs reorder buffers + NACK v2): with setNackHold(us) > 0, an incomplete
// oldest frame that FEC could not repair is not dropped as soon as a newer frame completes:
// the newer frames are held, nackDue() names its missing RTP sequences (data shards FEC cannot
// rebuild, wholly lost blocks, gaps of unsharded frames) for retransmission, and the frame is
// dropped (the RFI / IDR path then takes over) only when the hold expires. With a hold of 0
// (the default) the behaviour is the plain drop-on-newer one.
class FrameAssembler {
public:
    explicit FrameAssembler(bool hevc,std::size_t maxBytes=8*1024*1024):hevc_(hevc),max_(maxBytes){}
    // FEC shard length (announced packetSize + 16); 0 disables repair.
    void setShardLength(std::size_t length) {shardLength_=length;}
    // How long an incomplete frame may hold back newer complete ones (microseconds, 0 = never).
    void setNackHold(std::uint64_t us) {hold_=us;}
    std::uint64_t nackHold() const {return hold_;}
    // Transport clock (microseconds) for the hold; call before push / poll.
    void setNow(std::uint64_t us) {now_=us;}
    // Returns true and fills out when a frame is ready. raw/rawSize: the whole decrypted RTP
    // packet with the payload at payloadOffset (needed for FEC, else nullptr). More than one
    // frame can become ready at once (a retransmission releases the held frames): drain next().
    bool push(const NvHeader&,std::uint64_t sequence,const std::uint8_t* payload,std::size_t size,Frame& out,
              const std::uint8_t* raw=nullptr,std::size_t rawSize=0,std::size_t payloadOffset=0);
    bool next(Frame& out);
    // Applies the hold deadline at nowUs (frames may become ready: drain next()).
    void poll(std::uint64_t nowUs);
    // Missing extended RTP sequences of the held frame when a (re)request is due: at most
    // maxPackets (the known missing data shards first, then the inferred sequences), at most
    // attempts requests per frame, retryUs apart. Empty when none is due. Nothing is counted
    // until nackSent(): a request the transport refused stays due.
    struct NackRequest {std::uint32_t frame=0;std::vector<std::uint64_t> sequences;unsigned attempt=0;std::uint64_t heldUs=0;};
    NackRequest nackDue(std::uint64_t nowUs,std::uint64_t retryUs,unsigned attempts,std::size_t maxPackets=64) const;
    // The request went out: it uses an attempt and is counted.
    void nackSent(const NackRequest&,std::uint64_t nowUs);
    // A frame left the hold: recovered (completed after a NACK) or expired (dropped at the deadline).
    struct NackOutcome {std::uint32_t frame=0;bool recovered=false;std::uint64_t heldUs=0;unsigned requested=0,retransmitted=0;};
    bool nackOutcome(NackOutcome& out);
    unsigned fecPackets=0,dropped=0,malformed=0,stale=0,completed=0;
    unsigned fecRepaired=0,fecBlocksRepaired=0,fecFailed=0;
    // NACK: frames held, requests made, sequences asked, requested sequences that arrived, held
    // frames that completed after a request / were dropped at the deadline, held frames whose
    // missing packets could not be named (dropped at once).
    unsigned nackHeld=0,nackRequests=0,nackPackets=0,nackRetransmitted=0,nackRecovered=0,nackExpired=0,nackUnknown=0;
private:
    struct Block {
        std::vector<Bytes> shards;std::vector<bool> have;unsigned count=0;
        std::vector<std::optional<Bytes>> raw;unsigned rawCount=0,parity=0,triedAt=0;std::size_t payloadOffset=0;
        std::optional<std::uint64_t> base; // RTP sequence of shard 0 (data shards, then parity)
    };
    struct Pending {
        std::map<unsigned,Block> blocks;std::map<std::uint64_t,Bytes> bySequence;
        bool start=false,end=false,sharded=false;std::uint8_t lastBlock=0;std::uint64_t first=0,last=0;
        std::size_t bytes=0;unsigned packets=0;
        std::optional<std::uint64_t> low,high; // lowest / highest RTP sequence seen (data or parity)
        // NACK hold of this frame (oldest incomplete frame behind a complete one).
        std::optional<std::uint64_t> heldSince,lastNack;unsigned nackAttempts=0,requested=0,retransmitted=0;
        std::vector<std::uint64_t> asked; // sorted, not yet arrived
    };
    bool complete(const Pending&) const;
    // Room for frameIndex in pending_ (at most maxPending frames): an existing frame always has
    // it; a new one evicts the oldest pending frame unless it is itself older than all of them.
    bool admitFrame(std::uint32_t frameIndex);
    static constexpr std::size_t maxPending=16;
    void repair(Pending& f,Block& block,unsigned blockIndex);
    void seen(Pending& f,std::uint64_t sequence);
    using PendingIt=std::map<std::uint32_t,Pending>::iterator;
    using PendingConstIt=std::map<std::uint32_t,Pending>::const_iterator;
    // Oldest pending frame and the one right after a frame, in 32-bit serial frame order (the
    // map's numeric order breaks across a frame-index wrap).
    PendingIt oldest();
    PendingConstIt oldest() const;
    PendingConstIt following(PendingConstIt) const;
    std::vector<std::uint64_t> missing(PendingConstIt head,std::size_t maxPackets) const;
    void drop(std::map<std::uint32_t,Pending>::iterator it,bool expired);
    // The frame's last RTP sequence as far as known: its highest seen, or the end of a block's
    // declared span (data then parity) when parity still to come lies beyond it.
    static std::optional<std::uint64_t> spanEnd(const Pending& f);
    void left(std::uint32_t frameIndex,const Pending& f);
    // Moves every frame that may go out (in frame order) to ready_; applies the hold.
    void drain();
    bool emit(std::uint32_t frameIndex,Frame& out);
    bool hevc_;std::size_t max_,shardLength_=0;std::uint64_t hold_=0,now_=0;
    std::map<std::uint32_t,Pending> pending_;
    // previousHigh_: span end of the last frame that left; previousIndex_: its frame index.
    std::optional<std::uint32_t> newest_,lastEmitted_,previousIndex_;std::optional<std::uint64_t> previousHigh_;
    std::vector<Frame> ready_;std::size_t readyAt_=0;std::vector<NackOutcome> outcomes_;
};
}
