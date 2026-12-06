// SPDX-License-Identifier: GPL-3.0-or-later
#include "input/rumble_output.hpp"
#include "input/rumble_stats.hpp"
#include <cstring>
#include <cassert>
#include <cstdio>
#include <limits>

int main() {
    using namespace opennow;
    const auto off=[](PS5_PadVibration m){return !m.large_motor&&!m.small_motor;};
    RumbleOutput output;
    RumbleNotice notice{{0,65535,32768,200},1000,1,1};
    auto motors=output.update(notice,1,true,100,1000);assert(motors.large_motor==255&&motors.small_motor==128);
    assert(!off(output.update(notice,1,true,100,200999)));
    assert(off(output.update(notice,1,true,100,201000)));
    notice={Rumble{0,65535,32768,1000},202000,2,1};
    assert(!off(output.update(notice,1,true,100,202000)));
    assert(off(output.update(notice,1,false,100,203000)));
    assert(off(output.update(notice,1,true,100,204000)));
    ++notice.revision;notice.receivedAt=205000;
    assert(!off(output.update(notice,1,true,100,205000)));
    assert(off(output.update(notice,2,true,100,206000)));
    ++notice.revision;notice.session=1;notice.receivedAt=207000;
    assert(off(output.update(notice,2,true,100,207000)));
    ++notice.revision;notice.session=2;notice.receivedAt=208000;
    assert(!off(output.update(notice,2,true,100,208000)));
    assert(off(output.update(notice,2,true,50,209000)));
    ++notice.revision;notice.receivedAt=210000;
    motors=output.update(notice,2,true,50,210000);assert(motors.large_motor==127&&motors.small_motor==64);
    ++notice.revision;notice.command.lowFrequency=notice.command.highFrequency=0;
    assert(off(output.update(notice,2,true,50,211000)));
    ++notice.revision;notice.command.controllerId=1;notice.command.lowFrequency=65535;
    assert(off(output.update(notice,2,true,50,212000)));
    ++notice.revision;notice.command.controllerId=0;notice.receivedAt=214000;
    assert(off(output.update(notice,2,true,50,213000)));
    ++notice.revision;notice.receivedAt=100;notice.command.durationMs=1;
    assert(off(output.update(notice,2,true,50,214000)));
    ++notice.revision;notice.receivedAt=std::numeric_limits<std::uint64_t>::max()-100;
    assert(!off(output.update(notice,2,true,50,notice.receivedAt)));
    assert(off(output.update(notice,2,false,50,notice.receivedAt)));
    {
        // The live record "01 00 06 00 00 00 00 0b 00 00": pad 0, low 2816 (0x0b00), scaled to 11.
        assert(rumbleMotors(Rumble{0,2816,0,1000},100).large_motor==11);
        RumbleStats stats;char line[200]={};
        // One 0x010b message carrying these records, in order.
        const auto message=[&stats](const RumbleBatch& batch){bool first=true;for(const auto& r:batch)if(r){stats.command(*r,first);first=false;}};
        assert(!stats.summary(1000,line,sizeof(line)));
        RumbleBatch zero{};zero[0]=Rumble{0,0,0,1000};
        RumbleBatch strong{};strong[0]=Rumble{0,2816,0,1000};strong[1]=Rumble{1,0,40000,1000};
        message(zero);message(strong);message(RumbleBatch{});
        stats.pad({11,0});stats.pad({0,0});
        assert(!stats.summary(1000+RumbleStats::periodUs-1,line,sizeof(line)));
        assert(stats.summary(1000+RumbleStats::periodUs,line,sizeof(line)));
        assert(!std::strcmp(line,"CLASSIC-STREAM rumble 5s messages=2 nonzero=1 max low=2816 high=40000 | pad writes=2 max large=11 small=0"));
        // Quiet windows log nothing; the next window starts from zero, the total keeps the peaks.
        assert(!stats.summary(1000+2*RumbleStats::periodUs,line,sizeof(line)));
        message(zero);
        assert(stats.summary(1000+3*RumbleStats::periodUs,line,sizeof(line)));
        assert(!std::strcmp(line,"CLASSIC-STREAM rumble 5s messages=1 nonzero=0 max low=0 high=0 | pad writes=0 max large=0 small=0"));
        stats.total(line,sizeof(line));
        assert(!std::strcmp(line,"CLASSIC-STREAM rumble total messages=3 nonzero=1 peak low=2816 high=40000 | pad writes=2 peak large=11 small=0"));
        // A long session stops summarising after maxSummaries lines.
        unsigned lines=0;std::uint64_t t=1000+3*RumbleStats::periodUs;
        for(unsigned i=0;i<2*RumbleStats::maxSummaries;++i){message(strong);t+=RumbleStats::periodUs;lines+=stats.summary(t,line,sizeof(line));}
        assert(lines==RumbleStats::maxSummaries-2);
        stats.reset();assert(!stats.totals().any());
        // A strong command then a stop for the same pad in one buffer: both count, the peak stays.
        stats.command(Rumble{0,65535,0,1000},true);stats.command(Rumble{0,0,0,1000},true);
        // Two non-zero records in one message count as one non-zero message.
        stats.command(Rumble{0,1,0,1000},true);stats.command(Rumble{1,0,2,1000},false);
        stats.total(line,sizeof(line));
        assert(!std::strcmp(line,"CLASSIC-STREAM rumble total messages=3 nonzero=2 peak low=65535 high=2 | pad writes=0 peak large=0 small=0"));
    }
    std::puts("Rumble stats summaries and totals passed");
    std::puts("Rumble expiry, session isolation, disconnect/capture stops and intensity changes passed");
}
