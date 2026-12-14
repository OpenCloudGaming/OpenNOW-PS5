// SPDX-License-Identifier: GPL-3.0-or-later
// Settings > Display & audio > Speaker test: noise bursts on one AudioOut slot at a time, in the
// eight-channel port's order (the order audio::outputFrame writes surround into). On a real
// 5.1 / 7.1 system each burst comes from one speaker; on TV speakers the system downmix still
// puts left slots on the left and right slots on the right, which catches a swapped layout.
#pragma once
#include "audio_output.hpp"
#include <atomic>
#include <cmath>
#include <cstdint>

extern "C" {
int scePthreadCreate(void**,const void*,void* (*)(void*),void*,const char*);
int scePthreadJoin(void*,void**);
}

namespace opennow::audio {

struct SpeakerSlot { const char* name; const char* onTv; };
inline constexpr SpeakerSlot speakerSlots[8]={
    {"Front left","left"},{"Front right","right"},{"Center","both sides"},{"Subwoofer (LFE)","low hum, both sides or none"},
    {"Surround left","left"},{"Surround right","right"},{"Back left","left"},{"Back right","right"}};

// One sample of the test signal for a slot: 50 Hz for the LFE, otherwise white noise gated in
// 250 ms bursts with 100 ms gaps. frame counts from the slot's start. About -14 dBFS.
inline std::int16_t speakerSample(unsigned slot,unsigned frame,std::uint32_t& noise) noexcept {
    constexpr float amplitude=0.2f*32767.0f;
    if(slot==3)return static_cast<std::int16_t>(amplitude*1.5f*std::sin(2.0f*3.14159265f*50.0f*static_cast<float>(frame)/48000.0f));
    if(frame%16800>=12000)return 0; // 350 ms period: 250 ms on, 100 ms off
    noise^=noise<<13;noise^=noise>>17;noise^=noise<<5;
    return static_cast<std::int16_t>(amplitude*(static_cast<float>(noise&0xffff)/32768.0f-1.0f));
}

// Why the last run stopped early; none after a full or cancelled run.
enum class SpeakerFailure { none, cleanup, thread, open, write };

class SpeakerTest {
public:
    ~SpeakerTest(){stop();out_.close();}
    // Plays slots 0..channels-1 (2, 6 or 8) once: 2 on the stereo port, 6 and 8 on the
    // eight-channel port. False when it already runs or cannot start.
    bool start(unsigned channels) noexcept {
        if(running_.load())return false;
        join();
        count_=channels==6||channels==8?channels:2;
        current_=-1;
        // A port whose close failed is kept and retried here; no new port opens until it closes.
        if(!out_.close()){failure_=SpeakerFailure::cleanup;return false;}
        stop_=false;failure_=SpeakerFailure::none;running_=true;
        if(scePthreadCreate(&thread_,nullptr,run,this,"opennow-speaker-test")){thread_=nullptr;running_=false;failure_=SpeakerFailure::thread;return false;}
        return true;
    }
    void stop() noexcept {stop_=true;join();}
    // Joins a finished run; call each frame so the thread is released once it ends.
    void poll() noexcept {if(!running_.load())join();}
    bool active() const noexcept {return running_.load();}
    int current() const noexcept {return current_.load();}
    unsigned count() const noexcept {return count_;}
    bool failed() const noexcept {return failure_.load()!=SpeakerFailure::none;}
    SpeakerFailure failure() const noexcept {return failure_.load();}

private:
    void join() noexcept {if(thread_){scePthreadJoin(thread_,nullptr);thread_=nullptr;}}
    static void* run(void* context) {
        auto& self=*static_cast<SpeakerTest*>(context);
        Output& out=self.out_;
        if(!out.open(self.count_==2?2:8,false)){self.failure_=SpeakerFailure::open;self.current_=-1;self.running_=false;return nullptr;}
        const unsigned stride=out.channels();
        static std::int16_t block[256*8];
        std::uint32_t noise=0x2545f491u;
        for(unsigned slot=0;slot<self.count_&&!self.stop_.load();++slot) {
            self.current_=static_cast<int>(slot);
            const unsigned tone=72000,gap=19200; // 1.5 s of signal, 0.4 s of silence
            for(unsigned at=0;at<tone+gap&&!self.stop_.load();at+=256) {
                for(unsigned i=0;i<256;++i) {
                    std::int16_t* frame=block+i*stride;
                    for(unsigned c=0;c<stride;++c)frame[c]=0;
                    if(at+i<tone)frame[slot]=speakerSample(slot,at+i,noise);
                }
                if(out.write(block)<0){self.failure_=SpeakerFailure::write;break;}
            }
            if(self.failure_.load()!=SpeakerFailure::none)break;
        }
        out.close(); // on failure the handle stays in out_ and start() retries the close
        self.current_=-1;self.running_=false;
        return nullptr;
    }
    void* thread_=nullptr;
    unsigned count_=8;
    std::atomic_int current_{-1};
    std::atomic_bool running_{false},stop_{false};
    std::atomic<SpeakerFailure> failure_{SpeakerFailure::none};
    Output out_;
};

}
