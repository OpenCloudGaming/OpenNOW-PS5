// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../demo_renderer.hpp"
#include "../gfn.hpp"
#include "../cloud.hpp"
#include "../provider.hpp"
#include "../language.hpp"
#include "../catalog_search.hpp"
#include "../stream/stream_settings.hpp"
#include "../input/stream_keyboard.hpp"
#include "stream_draft.hpp"
#include "artwork.hpp"
#include "motion.hpp"

namespace opennow::ui {
enum class Section { library, browse, settings };
enum class Screen {
    signIn, catalogLoading, catalogEmpty, catalogError, grid, search, detail, settings,
    launching, connecting, cleanupFailed, streamEnded, launchFailed, keyboard
};
enum class SettingsPane { stream, display, controller, cache, account, about, network };
constexpr unsigned gridColumns(Section section) noexcept {return section==Section::library?7:10;}
constexpr unsigned settingsPanes=7;

struct HomeTile {
    enum class Stage { hidden, working, done };
    Stage stage=Stage::hidden;
    bool ok=false, cancelling=false;
    unsigned percent=0, revision=0;
    int error=0;
    const char* step="";
    const char* message="";
    char titleId[10]{};
    Game game{};
};

struct Inputs {
    const View& login;
    const CloudView& session;
    const CloudView& library;
    Section section;
    bool streaming, sessionOwned, streamFailed, searchOpen, detailOpen;
    bool startFailed=false; // with streamFailed: the stream never started, so there is nothing to resume
};
Screen screenFor(const Inputs&) noexcept;
// Launch screen copy: the lit step (0 requested, 1 waiting for a rig, 2 setting up, 3 connecting) and its text.
struct LaunchCopy {int active=0;const char* head="";const char* text="";};
LaunchCopy launchCopy(const CloudView& session,bool connecting) noexcept;
const CloudView& catalogFor(Section section,const CloudView& session,const CloudView& library) noexcept;
unsigned settingsRows(SettingsPane pane) noexcept;
// The Game language row's text shares its line with the value pill, so it must fit this width (16 px semibold).
constexpr float gameLanguageTextWidth=760;
constexpr const char* gameLanguageHint="Requested when the game supports it; some games need an in-game change. Applies to new sessions.";

unsigned qualifiedPresets(StreamProfile* out, unsigned capacity, bool (*available)(const StreamSettings&)) noexcept;
// Entries of the same game (same title) on other stores, the owned stores first, including index itself.
unsigned storeSiblings(const CloudView& cloud, unsigned index, unsigned* out, unsigned capacity) noexcept;
// One poster per game: store variants (same title) share the slot of their first entry.
// gameSlots lists those first entries in grid order; gameSlot gives an entry's slot (count when out of range).
constexpr unsigned maxGames=sizeof(CloudView::games)/sizeof(Game);
unsigned gameSlots(const CloudView& cloud, unsigned* out, unsigned capacity) noexcept;
unsigned gameSlot(const CloudView& cloud, unsigned index) noexcept;

struct SettingsInfo {
    bool saved=false;
    bool savedUnavailable=false;
    bool loadCorrupt=false;
    bool loadUnreadable=false;
    int saveError=0;
    int cacheSaveError=0;
    int closeSaveError=0;
    unsigned revision=0;
};

// The free-tier queue ad on the launch screen. draw blits the current picture
// (adWidth x adHeight) and returns false when there is none yet.
constexpr unsigned adWidth=768,adHeight=432;
struct AdView {
    bool active=false;  // an ad is playing (or loading) for the queued session
    bool loading=false;
    unsigned positionMs=0,durationMs=0;
    bool (*draw)(ps5::demo::Canvas&,int x,int y,float radius,void* context)=nullptr;
    void* context=nullptr;
};
struct AudioInfo {
    unsigned capacity=2, requested=0, negotiated=0;
    bool fallback=false;
    bool operator==(const AudioInfo&) const=default;
};

struct Model {
    Screen screen;
    Section section;
    const View& login;
    const CloudView& session;
    const CloudView& library;
    const StreamSettings& defaults;
    const StreamSettings& launch;
    const StreamSettings* choices;
    unsigned choiceCount;
    unsigned choice;
    unsigned focus;
    const CatalogSearch& search;
    const char* searchText;
    const char* output;
    bool streaming;
    SettingsPane pane;
    bool settingsContent;
    unsigned settingsRow;
    bool confirmSignOut;
    SettingsInfo settings;
    art::Cache* art;
    unsigned frame;
    const StreamKeyboard& keyboard;
    bool inputReady;
    const StreamSettings& draft;
    StreamCaps caps;
    bool draftAvailable;
    unsigned adjusted;
    const NumberEdit& edit;
    bool editAvailable;
    art::DiskStats disk;
    bool artworkWanted;
    bool confirmClear;
    const StreamSettings& proposal;
    bool confirmFixed;
    AudioInfo audio;
    const char* detailAction;
    const HomeTile& tile;
    Motion* motion=nullptr;
    const NetworkView* network=nullptr;
    const char* vibrationTest=nullptr; // Settings > Controller > Test vibration error, empty when fine
    bool touchpadSelect=true; // the touchpad click sends Select in the current stream (else a mouse click)
    bool confirmClose=false; // the "Close OpenNOW?" sheet is open
    bool askBeforeClose=true; // Circle asks before closing (Settings > About)
    const AdView* ad=nullptr; // the queue ad, while one plays
    const char* speakerTest=""; // Settings > Display & audio > Speaker test status, empty when idle
    bool speakerTestActive=false; // the test is playing (Cross stops it); the status may also hold an error
    // Failure screens: the problem report line under the buttons (Triangle sends one). reportReady: Triangle works now.
    const char* report="";
    bool reportReady=false;
    // Home: what a sent report became (fixed in a version, a reply), shown once.
    const char* reportNotice="";
    // Launch failed: a retry payload exists (a forwarded launch has none), so Try again can act.
    bool canRetry=true;
    // Available sign-in providers (NVIDIA Global first, followed by Alliance Partners).
    const ProviderView* providers=nullptr;
    // Failure screens: the cloud session is still held, so it can be ended (and resumed after a stream failure).
    bool sessionOwned=false;
    // Library: optional store-account resync status pill shown between search and counter.
    const LibrarySyncView* librarySync=nullptr;
    // Supported GFN game languages (from public.games.geforce.com/graphql).
    const GameLanguageView* languages=nullptr;
};
void render(ps5::demo::Canvas& canvas, const Model& model) noexcept;
struct Overlay { const StreamKeyboard& keyboard; bool launcher; unsigned speed; bool inputReady; const char* server=""; const char* stats="";
    const char* notice=nullptr; // notice: shown alone for a moment (touchpad click mode after Options + L3)
    const char* levels=""; }; // per-channel audio levels under the statistics (classic stream)
void renderOverlay(ps5::demo::Canvas& canvas, const Overlay& overlay) noexcept;
}
