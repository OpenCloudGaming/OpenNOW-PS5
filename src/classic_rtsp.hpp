// SPDX-License-Identifier: GPL-3.0-or-later
// NVST RTSP-over-WebSocket framing for the classic streamer (piste 2, docs/CLASSIC_STREAMER.md §2.2).
// Mirrors upstream OpenNOW f9f59c83 nvst_rtsp.rs: rtsp_endpoint_urls, send_request, take_rtsp_response.
#pragma once
#include <cstddef>
#include <string>
#include <utility>
#include <vector>
struct cJSON;
namespace opennow::classic::rtsp {
// First RTSPS endpoint of a CloudMatch session: connectionInfo usage 16, or usage 14 with
// appLevelProtocol 1/6 (cloudmatch.rs session_info). "rtsps://host:port", no user info or query.
bool endpoint(const cJSON* session,std::string& out);
// "rtsps://host[:port]" -> ("wss://host:port/rtsp", "rtsps://host:port"); default port 322.
bool urls(const std::string& rtsps,std::string& websocket,std::string& target);
using Headers=std::vector<std::pair<std::string,std::string>>;
std::string request(const char* method,const std::string& uri,unsigned cseq,const Headers& headers,const std::string& body={});
struct Response {
    int status=0;
    bool request=false;   // The server sent a request (method set) instead of a response.
    std::string method;
    unsigned cseq=0;
    Headers headers;
    std::string body;
    std::string header(const char* name) const;
};
// 1: one response taken from buffer; 0: incomplete; -1: malformed or oversized.
int take(std::string& buffer,Response& out);
using Note=void(*)(void*,const char*);
// Logs the DESCRIBE SDP shape and attributes. Values of credential-like attributes
// (ICE user/password, fingerprints, keys, ping payloads) are replaced by their length.
// detail=false: the size line only (production logs); true adds the filtered attribute lines.
void summarize(const std::string& sdp,Note note,void* context,bool detail=true);
bool sensitive(const std::string& name);
// Printable, escaped (\r \n \xNN) prefix of raw channel bytes, at most limit characters,
// with credential-like header/attribute values and candidates redacted.
std::string preview(const std::string& raw,std::size_t limit=300);
}
