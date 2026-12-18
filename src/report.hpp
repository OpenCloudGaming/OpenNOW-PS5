// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Problem reports (server/reports): a failure screen sends what went wrong, the console keeps a
// code and a random secret, and later launches read the report's status back with that secret.
// No account, no NVIDIA token, nothing but the fields below and the tails of the three logs.
#include "stream/stream_settings.hpp"
#include <cstddef>
#include <string>

namespace opennow::report {
constexpr const char* origin="https://reports.testvps.xyz";
enum class Kind { launchFailed, streamEnded, cleanupFailed };
// Bytes of each log sent, newest lines kept.
constexpr std::size_t mediaTail=48*1024, classicTail=160*1024, networkTail=16*1024;

struct Details {
    Kind kind=Kind::launchFailed;
    const char* app="";       // OPENNOW_VERSION
    const char* firmware="";  // "6.50", empty when unknown
    const char* plan="";      // FREE, PERFORMANCE, ULTIMATE, empty when unknown
    const char* message="";   // the failure screen's detail line
    StreamSettings settings{};
    bool settingsKnown=false;
};
struct Logs { std::string media, classic, network; };

const char* kindName(Kind) noexcept;
// The newest `limit` bytes of text, starting on a line boundary when one is near.
std::string tail(const std::string& text,std::size_t limit);
// Drops what must never leave the console even if a log line carried it: JWTs, bearer and
// token values, query strings, long hex or base64 runs, UUIDs.
std::string scrub(const std::string& text);
// The POST /v1/reports body; secret is 64 lowercase hex characters.
std::string body(const Details&,const Logs&,const char* secret);
bool parseCode(const char* json,char* code,std::size_t size) noexcept;
struct Status { char status[12]{}; char fixedIn[17]{}; char reply[201]{}; };
bool parseStatus(const char* json,Status&) noexcept;
bool validCode(const char* code) noexcept;

// reports.bin: the reports this console sent, newest last, at most `capacity`.
struct Entry { char code[11]{}; char secret[65]{}; char seen[12]{}; };
struct Book {
    static constexpr unsigned capacity=8;
    Entry entries[capacity]{};
    unsigned count=0;
    void add(const Entry&) noexcept;  // the oldest goes when full
};
std::string serialize(const Book&);
bool parseBook(const char* text,Book&) noexcept;
// One line for the console: what the status means, with the version and the maintainer's reply.
std::string notice(const char* code,const Status&);

// HTTPS to `origin` only (the console's CA bundle on PS5). Never NVIDIA headers or tokens.
struct Reply { long status=0; std::string body; std::string error; };
Reply request(const char* method,const char* path,const std::string* body,const char* secret);
}
