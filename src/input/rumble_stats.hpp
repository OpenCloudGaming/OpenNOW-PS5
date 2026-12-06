// SPDX-License-Identifier: GPL-3.0-or-later
// Rumble diagnostics for the classic stream log: how many 0x010b messages arrived, how many
// carried a non-zero motor, the strongest decoded values (u16) and the strongest writes to the
// pad (u8), per 5 s window and for the whole session. Motor values only, no identifiers.
#pragma once
#include "rumble.hpp"
#include <algorithm>
#include <cstdio>
#include <initializer_list>

namespace opennow {
struct RumblePeaks {
    unsigned messages=0,nonzero=0,low=0,high=0,writes=0,large=0,small=0;
    bool any() const noexcept {return messages||writes;}
};
class RumbleStats {
public:
    static constexpr std::uint64_t periodUs=5000000;
    static constexpr unsigned maxSummaries=60;
    void reset() noexcept {*this=RumbleStats{};}
    // One decoded 0x010b record, before the last-command-per-pad reduction; first starts a message.
    void command(const Rumble& r,bool first) noexcept {
        const bool nonzero=r.lowFrequency||r.highFrequency;
        for(auto* p:{&window_,&total_}) {
            if(first)++p->messages;
            if(nonzero&&(first||!messageNonzero_))++p->nonzero;
            p->low=std::max<unsigned>(p->low,r.lowFrequency);p->high=std::max<unsigned>(p->high,r.highFrequency);
        }
        messageNonzero_=nonzero||(!first&&messageNonzero_);
    }
    void pad(const PS5_PadVibration& m) noexcept {
        for(auto* p:{&window_,&total_}){++p->writes;p->large=std::max<unsigned>(p->large,m.large_motor);p->small=std::max<unsigned>(p->small,m.small_motor);}
    }
    // One line per 5 s window in which rumble arrived or reached the pad (at most maxSummaries
    // per session, so a long session keeps its log budget); false when nothing is due.
    bool summary(std::uint64_t now,char* line,std::size_t size) noexcept {
        if(!windowStart_){windowStart_=now;return false;}
        if(now-windowStart_<periodUs)return false;
        const RumblePeaks w=window_;window_={};windowStart_=now;
        if(!w.any()||summaries_>=maxSummaries)return false;
        ++summaries_;
        std::snprintf(line,size,"CLASSIC-STREAM rumble 5s messages=%u nonzero=%u max low=%u high=%u | pad writes=%u max large=%u small=%u",
            w.messages,w.nonzero,w.low,w.high,w.writes,w.large,w.small);
        return true;
    }
    void total(char* line,std::size_t size) const noexcept {
        std::snprintf(line,size,"CLASSIC-STREAM rumble total messages=%u nonzero=%u peak low=%u high=%u | pad writes=%u peak large=%u small=%u",
            total_.messages,total_.nonzero,total_.low,total_.high,total_.writes,total_.large,total_.small);
    }
    const RumblePeaks& totals() const noexcept {return total_;}
private:
    RumblePeaks window_,total_;
    std::uint64_t windowStart_=0;
    bool messageNonzero_=false;
    unsigned summaries_=0;
};
}
