// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <type_traits>

namespace opennow {
// The GeForce NOW membership (MES v4/subscriptions): plan, play time, cloud storage and the
// stream profiles the plan allows. loaded is false until NVIDIA answers once; the other fields
// keep their "unknown" value (-1, empty, no profiles) when NVIDIA leaves them out.
struct Subscription {
    struct Profile { int width=0,height=0,fps=0; bool operator==(const Profile&) const=default; };
    static constexpr unsigned maxProfiles=24;
    bool loaded=false;
    char tier[24]{};             // FREE, PERFORMANCE, ULTIMATE or what NVIDIA adds later
    bool unlimited=false;        // subType UNLIMITED: no monthly play-time allowance
    bool playAllowed=true;       // currentSubscriptionState.isGamePlayAllowed
    int remainingMinutes=-1,totalMinutes=-1;
    char periodEnd[11]{};        // currentSpanEndDateTime, YYYY-MM-DD
    bool storage=false;          // permanent storage add-on
    double storageTotalGb=-1,storageUsedGb=-1;
    char storageRegion[48]{};
    Profile profiles[maxProfiles]{}; // entitled profiles, largest first
    unsigned profileCount=0;
    bool operator==(const Subscription&) const=default;
};
static_assert(std::is_trivially_copyable_v<Subscription>);
// True when some entitled profile is at least as wide, tall and fast as the request. No
// entitled profile known: everything is allowed (NVIDIA still decides at launch).
inline bool subscriptionAllows(const Subscription& s,int width,int height,int fps) noexcept {
    if(!s.profileCount)return true;
    for(unsigned i=0;i<s.profileCount;++i)
        if(s.profiles[i].width>=width&&s.profiles[i].height>=height&&s.profiles[i].fps>=fps)return true;
    return false;
}
// The plan's largest entitled width, height and frame rate (each 0 when none is known).
inline Subscription::Profile subscriptionMaximum(const Subscription& s) noexcept {
    Subscription::Profile most;
    for(unsigned i=0;i<s.profileCount;++i) {
        most.width=std::max(most.width,s.profiles[i].width);
        most.height=std::max(most.height,s.profiles[i].height);
        most.fps=std::max(most.fps,s.profiles[i].fps);
    }
    return most;
}
}
