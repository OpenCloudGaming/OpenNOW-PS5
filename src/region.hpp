// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>

namespace opennow {
constexpr unsigned maxRegions=32;
constexpr std::size_t regionNameSize=128;
// An empty preference means NVIDIA's automatic routing. Persist identifiers,
// never URLs: manual endpoints must be rediscovered from trusted server info.
inline bool validRegionName(const char* name) noexcept {
    if(!name)return false;
    for(std::size_t i=0;i<regionNameSize;++i) {
        const unsigned char ch=name[i];
        if(!ch)return true;
        // NVIDIA names regions like "France 1" or "Northern California (USA)"; URL and path characters stay rejected.
        if(!((ch>='A'&&ch<='Z')||(ch>='a'&&ch<='z')||(ch>='0'&&ch<='9')||ch=='-'||ch=='_'||ch==' '||ch=='('||ch==')'))return false;
    }
    return false;
}
struct NetworkView {
    char names[maxRegions][regionNameSize]{};
    // Best HTTPS round trip to each region, in ms; 0 when not measured or unreachable.
    unsigned latencyMs[maxRegions]{};
    unsigned count=0;
    char preferred[regionNameSize]{};
    char endpoint[272]{};
    char server[160]{};
    char error[192]{};
    int saveError=0;
    unsigned selectionRequest=0;
    bool saving=false;
};
}
