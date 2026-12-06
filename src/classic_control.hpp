// SPDX-License-Identifier: GPL-3.0-or-later
// Piste 2 (docs/CLASSIC_STREAMER.md): the NVST control-channel messages a Mjolnir (classic)
// client sends over its SCTP data channels, ported from upstream OpenNOW f9f59c83
// opennow-streamer-transport nvst_control.rs (frame ACK 0x204, QoS 0x207, RFI 0x301, IDR 0x302),
// nvst_input.rs (keepalive 0x0200, input version 0x020e, activation chain),
// nvst_bandwidth.rs (receive-side bandwidth estimate carried by the QoS report) and
// nvst_invalidation.rs (reference-picture invalidation: withhold frames after a loss until
// an I / intra-refresh / RefPicI frame, IDR backstop). Pure and host-testable.
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>
namespace opennow::classic::control {
using Bytes=std::vector<std::uint8_t>;
inline constexpr std::uint16_t codeKeepalive=0x0200,codeFramePacing=0x0203,codeFrameAck=0x0204,codeQos=0x0207,codeInputVersion=0x020e,
                               codeFrameInvalidation=0x0301,codeIdrRequest=0x0302;
inline constexpr std::size_t frameAckRecord=4+102,maxReportBytes=1071;
Bytes command(std::uint16_t code,const Bytes& payload);
Bytes keepalive(std::uint32_t stream=0);
Bytes idrRequest();
Bytes frameInvalidation(std::uint64_t first,std::uint64_t last,std::uint16_t stream=0);
Bytes frameAck(std::uint32_t frame,std::optional<double> firstPacketMs,std::uint32_t bytes);
// enable_input(1,false), device descriptor, cursor capture, cursor tracking, window state 19,
// system state 0, enable_input(1,true), haptics on: what upstream sends once input is ready.
std::vector<Bytes> activationChain(std::uint64_t timestampUs);
// Gamepad device descriptor (0x020d, the bitmap of connected pads) and the big-endian-length
// remote input packet (length, LE type, body) that 0x0206 wraps.
Bytes deviceDescriptor(std::uint64_t timestampUs,std::uint16_t bitmap);
Bytes remoteInputPacket(std::uint32_t type,const Bytes& body);
// input_protocol_version: the server's 0x020e version (records or a bare code).
std::optional<std::uint16_t> inputProtocolVersion(const std::uint8_t*,std::size_t);
// "0x020e/2 0x0110/52" (record codes and payload sizes) for the log; "raw first=.." when not records.
std::string describe(const std::uint8_t*,std::size_t);
// A server JSON payload (0x010a) for the log, at most `limit` characters: keys stay, string
// values are replaced by <N chars> when the key could name an identifier, a token or a person
// (id, token, key, session, user, name, mail, auth, address, url, host, serial, ...), when they
// are longer than 32 characters or hold 6 or more digits; numbers of 8 or more digits and
// numbers under such keys become #. "messageType" is always kept. Non-printable bytes are '?'.
std::string redactedJson(const std::uint8_t*,std::size_t,std::size_t limit);

struct BandwidthFeedback {
    std::uint32_t minimumServerTime=0,medianServerTime=0,queueDelayUs=0;std::uint16_t jitterUs=0;std::uint8_t utilizationPercent=0;
    std::uint32_t estimateKbps=0,lossyFrames=0;
};
struct QosReport {
    std::uint32_t sequence=0,senderFrame=0,bytesReceived=0;std::uint16_t lossPerTenThousand=0;std::uint32_t clientTime90khz=0;
    BandwidthFeedback bandwidth;
    Bytes command() const;
};
// nvst_bandwidth.rs BandwidthEstimator, times in microseconds.
class BandwidthEstimator {
public:
    void observe(std::uint32_t frame,std::uint32_t sequence,std::uint32_t timestamp,std::size_t bytes,bool started,bool ended,std::uint64_t atUs);
    // FEC parity packets only advance the frame's sequence (observe_parity).
    void observeParity(std::uint32_t frame,std::uint32_t sequence);
    BandwidthFeedback report(std::uint64_t atUs) const;
    std::uint32_t framesObserved() const {return framesObserved_;}
private:
    struct Frame {std::uint32_t number=0;std::uint64_t firstAt=0,lastAt=0,firstTimestamp=0,lastTimestamp=0;std::uint32_t lastSequence=0;std::uint64_t bytes=0;double senderGapMs=0;bool started=false,ended=false,contiguous=true;};
    std::optional<std::uint64_t> firstArrival_;std::optional<std::pair<std::uint32_t,std::uint64_t>> lastTimestamp_;
    std::optional<double> minimumTransit_,previousTransit_;double jitter_=0;double transits_[16]{};unsigned transitCount_=0,transitNext_=0;double latestTransit_=0;
    std::optional<Frame> active_;std::uint32_t framesObserved_=0,lossyFrames_=0;
    std::optional<double> averageFrameMs_,averageKbps_,averageUtilization_;
};
// nvst_invalidation.rs FrameInvalidation + the keyframe request state of NvstFeedbackState.
class Recovery {
public:
    // Frame types (GsFrameDescriptor.frameType): 1 P, 2 I, 3 header, 4 intra refresh, 5 RefPicI, 6 non-ref P; -1 unknown.
    // Returns whether the assembled frame may reach the decoder.
    bool admit(std::uint32_t frame,int frameType,bool keyframe,bool lossBefore,std::uint64_t nowUs);
    // A loss with no frame to attach it to (assembler drop, packet discontinuity).
    void lose(std::uint64_t nowUs);
    // The decoder refused an access unit (it waits for an IDR): ask for one.
    void requestKeyframe(std::uint64_t nowUs);
    // Due commands (call often): an RFI range every 100 ms while pending, an IDR request
    // every 100 ms while a keyframe is needed (after the 250 ms RFI backstop).
    std::optional<std::pair<std::uint64_t,std::uint64_t>> rfiDue(std::uint64_t nowUs);
    bool idrDue(std::uint64_t nowUs);
    bool keyframeNeeded() const {return keyframeNeeded_;}
    bool invalidating() const {return activeSince_.has_value();}
    unsigned long long gaps=0,withheld=0,rfiSent=0,idrSent=0,recoveredI=0,recoveredIntraRefresh=0,recoveredRefPicI=0,backstops=0,keyframeRequests=0;
    std::uint64_t keyframeRequestedAt=0;
private:
    void clear();
    void backstop(std::uint64_t nowUs);
    std::optional<std::uint32_t> last_;bool typesKnown_=false;
    std::optional<std::pair<std::uint64_t,std::uint64_t>> pending_;
    std::optional<std::uint64_t> activeSince_,lastRfi_;bool backstopRequested_=false;
    bool keyframeNeeded_=false;std::uint64_t lastIdr_=0;bool idrEver_=false;
};
}
