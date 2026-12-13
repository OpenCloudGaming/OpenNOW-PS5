// SPDX-License-Identifier: GPL-3.0-or-later
// Plays one GeForce NOW queue ad: tries the files NVIDIA lists, best first, until one plays
// (MP4 progressive or fragmented, HLS with MPEG-TS or fMP4 segments, clear or AES-128, MPEG-TS,
// WebM, VAST documents and their wrappers), decodes H.264, HEVC, VP8 or VP9 and AAC, Opus or
// Vorbis in software, plays the sound and keeps the picture for the queue screen. Events are what the ad really
// did (it started, it played to the end, it failed): the session worker reports them to NVIDIA.
#pragma once
#include "../cloud.hpp"
#include "../stream/audio_output.hpp"
#include <atomic>
#include <cstdint>
#include <pthread.h>
#include <string>
#include <vector>
namespace ps5::demo {class Canvas;}
struct AVCodecContext;struct AVFrame;struct SwsContext;

namespace opennow::ad {
struct Mp4;struct HlsRange;struct HlsPlaylist;
struct PlayerEvent {
    AdAction action=AdAction::start;
    char adId[sizeof(QueueAd::id)]{};
    unsigned watchedMs=0;
    const char* reason=""; // cancel only
};
class Player {
public:
    static constexpr unsigned frameWidth=768,frameHeight=432;
    struct Status {
        bool shown=false;   // a picture is ready to draw
        bool loading=false; // downloading or buffering
        unsigned serial=0;  // changes with every new picture
        unsigned positionMs=0,durationMs=0;
    };
    Player()=default;
    ~Player(){stop();}
    Player(const Player&)=delete;
    Player& operator=(const Player&)=delete;
    // Session worker thread: start, stop, takeEvent, adId.
    bool start(const QueueAd&) noexcept;
    void stop() noexcept;
    bool active() const noexcept {return thread_!=nullptr;}
    // The ad ended (played to the end or failed): its event is queued, the last picture stays.
    bool done() const noexcept {return done_.load();}
    const char* adId() const noexcept {return adId_;}
    bool takeEvent(PlayerEvent&) noexcept;
    // VAST ads only: sends the ad server's own pings for an event just taken (Impression and start
    // for start, complete for finish), each at most once, in parallel, within a few seconds.
    void fireTrackers(AdAction) noexcept;
    // Presentation thread: moves to the picture due now. draw() blits it (frameWidth x frameHeight)
    // under the player lock, so stop() can release the pictures at any time.
    Status status() noexcept;
    bool draw(ps5::demo::Canvas&,int x,int y,float radius) noexcept;
private:
    static constexpr unsigned slots=4,queued=2;
    static constexpr unsigned ringFrames=48000*2; // two seconds of 48 kHz stereo
    static void* run(void*);
    static void* audio(void*);
    enum class Outcome { played, failed, retry };
    void play() noexcept;
    // Downloads url (a byte range of it when range is set), appending to out, at most limit bytes.
    // effective: where the bytes came from after redirects (relative references resolve there).
    bool fetch(const char* url,std::vector<std::uint8_t>& out,const HlsRange* range,std::size_t limit,std::string* effective=nullptr) noexcept;
    // One candidate file, whatever its container, as samples pointing into file. nullptr: ready.
    // depth counts VAST documents followed to reach this file.
    const char* load(const char* url,std::vector<std::uint8_t>& file,Mp4&,unsigned depth=0) noexcept;
    const char* loadVast(const std::string& xml,const char* url,std::vector<std::uint8_t>& file,Mp4&,unsigned depth) noexcept;
    const char* loadHls(const std::string& text,const char* url,std::vector<std::uint8_t>& file,Mp4&) noexcept;
    const char* segments(const HlsPlaylist&,std::vector<std::uint8_t>& file,Mp4&,std::size_t limit) noexcept;
    // Plays loaded samples. retry: nothing was shown or heard (no event sent), the next file may play.
    Outcome playMedia(const Mp4&,const unsigned char* file,std::size_t size) noexcept;
    void event(AdAction,unsigned watchedMs,const char* reason="") noexcept;
    void fail(const char* note) noexcept;
    void begin() noexcept;
    void advance() noexcept;
    bool waitRoom(bool video,unsigned frames) noexcept;
    std::int64_t clockUs() const noexcept;
    bool decodeVideo(const Mp4&,const unsigned char*,AVCodecContext*,AVFrame*,std::size_t& next) noexcept;
    bool decodeAudio(const Mp4&,const unsigned char*,AVCodecContext*,AVFrame*,std::size_t& next) noexcept;
    bool publishVideo(AVFrame*,std::int64_t ptsUs) noexcept;
    bool resample(AVFrame*) noexcept;
    unsigned ringFill() const noexcept {return ringWrite_-ringRead_;}

    char adId_[sizeof(QueueAd::id)]{};
    QueueAd ad_{};
    void* thread_=nullptr;
    void* audioThread_=nullptr;
    std::atomic_bool running_{false};
    pthread_mutex_t lock_=PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t wake_=PTHREAD_COND_INITIALIZER;

    // VAST trackers of the file being played (under lock_), cleared once sent.
    std::vector<std::string> trackStart_,trackComplete_;

    // Events (under lock_).
    PlayerEvent events_[4]{};
    unsigned eventCount_=0;
    bool startSent_=false,endSent_=false;

    // Pictures (under lock_). current_ is shown; the queue holds decoded pictures in time order.
    std::uint32_t* pixels_[slots]{};
    bool slotBusy_[slots]{};
    int current_=-1;
    struct Pending {unsigned slot=0;std::int64_t ptsUs=0;};
    Pending queue_[queued]{};
    unsigned queueCount_=0,serial_=0;
    SwsContext* scaler_=nullptr;

    // Clock: audio frames really played, or wall time when the ad has no (more) sound.
    std::atomic_bool playing_{false},audioDone_{true},done_{false},loading_{false},audioStop_{false};
    bool hasAudio_=false;
    std::atomic<std::int64_t> durationUs_{0};
    std::atomic<std::uint64_t> startedAt_{0},audioDoneAt_{0},playedFrames_{0};
    // What was really produced: pictures queued for the screen, sound frames written to the ring.
    std::size_t picturesQueued_=0;std::uint64_t soundFrames_=0;

    // Sound (ring under lock_): 48 kHz stereo s16 after resampling.
    audio::Output output_;
    std::int16_t* ring_=nullptr;
    unsigned ringRead_=0,ringWrite_=0;
    bool audioDecoded_=true;
    double resampleStep_=1,resamplePos_=0;
    float lastLeft_=0,lastRight_=0;
    float* scratch_=nullptr;unsigned scratchFrames_=0;
};
}
