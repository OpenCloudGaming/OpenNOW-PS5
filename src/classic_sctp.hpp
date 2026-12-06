// SPDX-License-Identifier: GPL-3.0-or-later
// Piste 2: minimal SCTP association (RFC 9260) and DCEP
// (RFC 8832) over the classic bundle's DTLS application data, enough for the NVST control
// channels upstream opens (nvst_input.rs NVST_CHANNEL_PROFILE). Datagram-driven, host-testable.
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>
namespace opennow::classic::sctp {
using Bytes=std::vector<std::uint8_t>;
std::uint32_t crc32c(const std::uint8_t*,std::size_t); // goes on the wire little endian at offset 8
inline constexpr std::uint32_t ppidControl=50,ppidString=51,ppidBinary=53,ppidStringEmpty=56,ppidBinaryEmpty=57;
struct Message {std::uint16_t sid=0;std::uint32_t ppid=0;Bytes data;};
struct Stats {
    unsigned long long packetsIn=0,packetsOut=0,badChecksum=0,badTag=0,malformed=0,dataIn=0,duplicates=0,messagesIn=0,
                       messagesOut=0,sacksIn=0,sacksOut=0,retransmits=0,forwardTsn=0,heartbeats=0,unknownChunks=0,initsIn=0,
                       dataAfterClose=0,reassemblyRefused=0,discarded=0,windowOverrun=0;
};
class Association {
public:
    Association(std::uint32_t localTag,std::uint32_t initialTsn,std::uint16_t port=5000);
    void connect(std::uint64_t nowMs,std::vector<Bytes>& out);   // our INIT (optional)
    void input(const std::uint8_t*,std::size_t,std::uint64_t nowMs,std::vector<Bytes>& out);
    void poll(std::uint64_t nowMs,std::vector<Bytes>& out);      // retransmission timers
    bool send(std::uint16_t sid,std::uint32_t ppid,const std::uint8_t*,std::size_t,bool unordered,std::uint64_t nowMs,std::vector<Bytes>& out);
    bool established() const {return state_==State::established;}
    bool closed() const {return state_==State::closed;}
    // ABORT or SHUTDOWN seen: late DATA does not bring the association back (a new handshake does).
    bool terminated() const {return terminated_;}
    std::size_t retainedBytes() const {return retained_;} // incomplete messages held for reassembly
    bool peerInitSeen() const {return peerInitSeen_;}
    std::size_t outstanding() const {return outstanding_.size();}
    std::uint16_t peerInboundStreams() const {return peerInbound_;}
    std::deque<Message> inbox;
    std::vector<std::string> events;
    Stats stats;
    // Each SCTP packet is one DTLS record: 1100 bytes leaves room for the record header and the
    // cipher expansion under the 1200-byte DTLS MTU (classic_dtls), whatever suite is negotiated.
    // A 1071-byte control batch (classic_control maxReportBytes) still fits one DATA chunk.
    static constexpr std::size_t maxPacket=1100,maxFragment=maxPacket-12-16,maxMessage=256*1024;
private:
    enum class State {closed,cookieWait,cookieEchoed,established};
    struct Fragment {std::uint16_t sid=0,ssn=0;std::uint32_t ppid=0;std::uint8_t flags=0;Bytes data;};
    struct Outgoing {Bytes chunk;std::uint64_t sentAt=0;unsigned tries=0;};
    Bytes packet(std::uint32_t tag,const std::vector<Bytes>& chunks) const;
    void emit(std::uint32_t tag,const std::vector<Bytes>& chunks,std::vector<Bytes>& out);
    Bytes initChunk(std::uint8_t type,const Bytes* cookie) const;
    void peerInit(const std::uint8_t* chunk,std::size_t size,bool ack);
    void data(const std::uint8_t* chunk,std::size_t size);
    void sack(const std::uint8_t* chunk,std::size_t size);
    void forwardTsn(const std::uint8_t* chunk,std::size_t size);
    void deliver(std::uint64_t at);
    void advanceCumulative();
    Bytes sackChunk() const;
    void becomeEstablished(const char* how);
    std::uint64_t extendPeer(std::uint32_t tsn) const;
    std::uint64_t extendOwn(std::uint32_t tsn) const;
    State state_=State::closed;
    std::uint32_t localTag_,peerTag_=0,initialTsn_;
    std::uint16_t port_,peerPort_;
    std::uint16_t peerInbound_=0;
    bool peerInitSeen_=false,terminated_=false,abortOut_=false;
    std::size_t retained_=0;
    // Remainder of a message dropped for exceeding maxMessage: its next TSN; those fragments are
    // acknowledged but not kept, until its end fragment (or a new message) arrives.
    std::optional<std::uint64_t> discardNext_;
    void drainDiscard();
    void terminate(const std::string& event);
    void release(std::map<std::uint64_t,Fragment>::iterator);
    void dropOrphan(std::uint64_t first); // a fragment chain whose BEGIN can never arrive
    void dropUnfinished(std::uint64_t last); // an incomplete message whose END can never arrive
    std::uint64_t cumulative_=0;bool cumulativeKnown_=false;
    std::set<std::uint64_t> above_;
    std::map<std::uint64_t,Fragment> fragments_;
    std::uint64_t nextTsn_;
    std::map<std::uint64_t,Outgoing> outstanding_;
    std::map<std::uint16_t,std::uint16_t> nextSsn_;
    Bytes cookie_;Bytes control_;std::uint64_t controlSentAt_=0;unsigned controlTries_=0;
    std::uint64_t rto_=1000;
};
class DataChannels {
public:
    struct Channel {std::uint16_t sid=0;std::string label;bool ordered=true;std::uint8_t type=0;std::uint32_t parameter=0;bool requested=false,open=false,remote=false,ackPending=false;};
    explicit DataChannels(Association& a):association_(a){}
    void add(std::uint16_t sid,const std::string& label,std::uint8_t channelType,std::uint32_t parameter);
    // Sends our DCEP OPENs and any DCEP ACK the association could not queue yet.
    void openAll(std::uint64_t nowMs,std::vector<Bytes>& out);
    bool send(std::uint16_t sid,const std::uint8_t*,std::size_t,std::uint64_t nowMs,std::vector<Bytes>& out);
    void process(std::uint64_t nowMs,std::vector<Bytes>& out,std::vector<Message>& application,std::vector<std::string>& events);
    bool isOpen(std::uint16_t sid) const; // DCEP open and the association still established
    const Channel* find(std::uint16_t sid) const;
    const std::vector<Channel>& channels() const {return channels_;}
private:
    Association& association_;
    std::vector<Channel> channels_;
};
void addNvstChannels(DataChannels&);
inline constexpr std::uint16_t sidControlReliable=0,sidCustomReliable=2,sidCustomPartial=4,sidControlPartial=6,sidControlUnreliable=8,sidInputPartial=10;
}
