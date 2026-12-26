// SPDX-License-Identifier: GPL-3.0-or-later
#include "settings_file.hpp"
#include <cassert>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#ifdef __linux__
#include <sys/inotify.h>
#endif

using namespace opennow;
namespace {
using Bytes=std::vector<unsigned char>;

void writeRaw(const std::string& path,const Bytes& bytes) {
    FILE* file=std::fopen(path.c_str(),"wb");
    assert(file);
    if(!bytes.empty())assert(std::fwrite(bytes.data(),1,bytes.size(),file)==bytes.size());
    assert(std::fclose(file)==0);
}

Bytes readRaw(const std::string& path) {
    FILE* file=std::fopen(path.c_str(),"rb");
    assert(file);
    Bytes bytes;
    for(int byte=std::fgetc(file);byte!=EOF;byte=std::fgetc(file))bytes.push_back(static_cast<unsigned char>(byte));
    assert(!std::ferror(file));
    assert(std::fclose(file)==0);
    return bytes;
}

void append32(Bytes& bytes,std::uint32_t value) {
    for(unsigned i=0;i<4;++i){bytes.push_back(static_cast<unsigned char>(value&255));value>>=8;}
}

void set32(Bytes& bytes,std::size_t offset,std::uint32_t value) {
    for(unsigned i=0;i<4;++i){bytes.at(offset+i)=static_cast<unsigned char>(value&255);value>>=8;}
}

void sign(Bytes& bytes) {
    std::uint32_t hash=2166136261U;
    for(std::size_t i=0;i<bytes.size()-4;++i)hash=(hash^bytes[i])*16777619U;
    set32(bytes,bytes.size()-4,hash);
}

Bytes legacy(std::uint32_t profile) {
    Bytes bytes{'O','N','S','T'};
    for(auto value:{1U,profile,0U})append32(bytes,value);
    sign(bytes);
    return bytes;
}

Bytes version2(const settingsFile::Saved& saved) {
    Bytes bytes{'O','N','S','T'};
    for(auto value:{2U,saved.hasSettings?1U:0U,saved.artworkCache?1U:0U,
                   static_cast<std::uint32_t>(saved.settings.width),static_cast<std::uint32_t>(saved.settings.height),
                   static_cast<std::uint32_t>(saved.settings.fps),static_cast<std::uint32_t>(saved.settings.bitrate_kbps),
                   static_cast<std::uint32_t>(saved.settings.mode),static_cast<std::uint32_t>(saved.settings.quality),
                   static_cast<std::uint32_t>(saved.settings.network),0U})append32(bytes,value);
    sign(bytes);
    return bytes;
}

Bytes version3(const settingsFile::Saved& saved) {
    auto bytes=version2(saved);
    bytes.resize(44);
    set32(bytes,4,3);
    append32(bytes,static_cast<std::uint32_t>(saved.settings.audio_mode));
    append32(bytes,0);
    sign(bytes);
    return bytes;
}

Bytes version4(const settingsFile::Saved& saved) {
    auto bytes=version3(saved);
    bytes.resize(48);
    set32(bytes,4,4);
    for(auto value:{static_cast<std::uint32_t>(saved.settings.controller_left_deadzone),
                   static_cast<std::uint32_t>(saved.settings.controller_right_deadzone),
                   static_cast<std::uint32_t>(saved.settings.vibration_intensity),
                   static_cast<std::uint32_t>(saved.settings.mouse_sensitivity),
                   saved.settings.persist_game_settings?1U:0U,0U})append32(bytes,value);
    sign(bytes);
    return bytes;
}

Bytes version5(const settingsFile::Saved& saved) {
    auto bytes=version4(saved);
    bytes.resize(68);
    bytes.resize(68+regionNameSize);
    set32(bytes,4,5);
    std::memcpy(bytes.data()+68,saved.region,std::strlen(saved.region));
    append32(bytes,0);sign(bytes);
    return bytes;
}

Bytes version6(const settingsFile::Saved& saved) {
    auto bytes=version5(saved);
    bytes.resize(68+regionNameSize);
    set32(bytes,4,6);
    append32(bytes,saved.settings.swap_cross_circle?1U:0U);
    append32(bytes,0);sign(bytes);
    return bytes;
}

Bytes version7(const settingsFile::Saved& saved) {
    auto bytes=version6(saved);
    bytes.resize(200);
    set32(bytes,4,7);
    append32(bytes,static_cast<std::uint32_t>(saved.settings.engine));
    append32(bytes,0);sign(bytes);
    return bytes;
}

Bytes version8(const settingsFile::Saved& saved) {
    auto bytes=version7(saved);
    bytes.resize(204);
    set32(bytes,4,8);
    append32(bytes,saved.settings.touchpad_select?1U:0U);
    append32(bytes,0);sign(bytes);
    return bytes;
}

Bytes current(const settingsFile::Saved& saved) {
    auto bytes=version8(saved);
    bytes.resize(208);
    set32(bytes,4,9);
    append32(bytes,saved.confirmClose?1U:0U);
    append32(bytes,0);sign(bytes);
    return bytes;
}

Bytes version10(const settingsFile::Saved& saved) {
    auto bytes=current(saved);
    bytes.resize(440);set32(bytes,4,10);
    std::fill(bytes.begin()+212,bytes.end(),0);
    std::memcpy(bytes.data()+212,saved.regionProvider,std::strlen(saved.regionProvider));
    std::memcpy(bytes.data()+308,saved.partnerRegion,std::strlen(saved.partnerRegion));
    sign(bytes);
    return bytes;
}

Bytes version11(const settingsFile::Saved& saved) {
    auto bytes=current(saved);
    bytes.resize(504);set32(bytes,4,11);
    std::fill(bytes.begin()+212,bytes.end(),0);
    if(*saved.regionProvider&&!isDefaultProvider(saved.regionProvider)&&*saved.partnerRegion) {
        std::memcpy(bytes.data()+212,saved.regionProvider,std::strlen(saved.regionProvider));
        std::memcpy(bytes.data()+308,saved.partnerRegion,std::strlen(saved.partnerRegion));
    }
    std::memcpy(bytes.data()+436,saved.settings.game_language,std::strlen(saved.settings.game_language));
    sign(bytes);
    return bytes;
}

void assertDefault(const settingsFile::Saved& saved) {
    assert(!saved.hasSettings&&saved.settings==StreamSettings{}&&saved.artworkCache&&!*saved.region&&saved.confirmClose);
}

void assertCorrupt(const std::string& path,const Bytes& bytes) {
    writeRaw(path,bytes);
    settingsFile::Saved saved{true,settingsFor(StreamProfile::native_hdr120),false};
    assert(settingsFile::load(path.c_str(),saved)==settingsFile::Status::corrupt);
    assertDefault(saved);
}

void assertRoundtrip(const std::string& path,const settingsFile::Saved& expected) {
    assert(settingsFile::save(path.c_str(),expected)==0);
    assert(readRaw(path)==current(expected));
    settingsFile::Saved saved;
    assert(settingsFile::load(path.c_str(),saved)==settingsFile::Status::loaded);
    assert(saved.hasSettings==expected.hasSettings&&saved.settings==expected.settings&&saved.artworkCache==expected.artworkCache);
    assert(saved.confirmClose==expected.confirmClose);
    assert(!std::strcmp(saved.region,expected.region));
    struct stat info{};
    assert(::stat(path.c_str(),&info)==0&&(info.st_mode&0777)==0600&&info.st_size==216);
    assert(::lstat((path+".tmp").c_str(),&info)==-1&&errno==ENOENT);
}
}

int main() {
    char root[]="/tmp/opennow-settings-XXXXXX";
    assert(mkdtemp(root));
    const std::string path=std::string(root)+"/settings.bin";
    const std::string account=std::string(root)+"/account.bin";
    writeRaw(account,{'t','o','k','e','n'});
#ifdef __linux__
    const int notifications=::inotify_init1(IN_NONBLOCK|IN_CLOEXEC);
    assert(notifications>=0);
    const int watch=::inotify_add_watch(notifications,root,IN_ALL_EVENTS);
    // Drained between test groups so the kernel queue cannot overflow; account.bin must never be touched.
    const auto drainNotifications=[&] {
        alignas(inotify_event) char events[16384];
        for(;;) {
            const auto size=::read(notifications,events,sizeof(events));
            if(size<0){assert(errno==EAGAIN);break;}
            assert(size>0);
            for(std::size_t offset=0;offset<static_cast<std::size_t>(size);) {
                const auto* event=reinterpret_cast<const inotify_event*>(events+offset);
                assert(!(event->mask&IN_Q_OVERFLOW));
                assert(!event->len||std::strcmp(event->name,"account.bin")!=0);
                offset+=sizeof(inotify_event)+event->len;
            }
        }
    };
    assert(watch>=0);
#endif

    settingsFile::Saved saved{true,settingsFor(StreamProfile::native_hdr120),false};
    assert(settingsFile::load(path.c_str(),saved)==settingsFile::Status::missing);
    assertDefault(saved);

    for(std::uint32_t profile=0;profile<static_cast<std::uint32_t>(StreamProfile::count);++profile) {
        const auto bytes=legacy(profile);
        assert(bytes.size()==16&&bytes[4]==1);
        writeRaw(path,bytes);
        saved.settings.audio_mode=audio::Mode::surround71;
        assert(settingsFile::load(path.c_str(),saved)==settingsFile::Status::loaded);
        auto expected=settingsFor(static_cast<StreamProfile>(profile));
        // v1 4K SDR presets keep the codec they had when saved (H.264 hardware), new selections are HEVC.
        const bool legacy4k=profile==static_cast<std::uint32_t>(StreamProfile::native_4k120)||profile==static_cast<std::uint32_t>(StreamProfile::native_4k90);
        if(legacy4k){assert(expected.mode==VideoMode::hevcMain10SdrHardware);expected.mode=VideoMode::h264Hardware;}
        assert(saved.hasSettings&&saved.settings==expected&&saved.artworkCache);
        assert(saved.settings.audio_mode==audio::Mode::stereo);
        assert(readRaw(path)==bytes);
        assertRoundtrip(path,saved);
    }

    // A region belongs to the provider that selected it. Legacy v9 belongs to Global.
    {
        settingsFile::Saved global{true,{}};
        std::snprintf(global.region,sizeof(global.region),"EU Central");
        assert(settingsFile::save(path.c_str(),global)==0&&readRaw(path)==current(global));
        settingsFile::Saved reloaded;
        assert(settingsFile::load(path.c_str(),reloaded)==settingsFile::Status::loaded);
        assert(!std::strcmp(settingsFile::regionForProvider(reloaded,defaultProviderId),"EU Central"));
        assert(!*settingsFile::regionForProvider(reloaded,"partner_A"));
        auto partner=global;
        std::snprintf(partner.partnerRegion,sizeof(partner.partnerRegion),"Caucasus South");
        std::snprintf(partner.regionProvider,sizeof(partner.regionProvider),"partner_A");
        auto bytes=current(partner);
        bytes.resize(440);set32(bytes,4,10);
        std::fill(bytes.begin()+212,bytes.end(),0);
        std::memcpy(bytes.data()+212,partner.regionProvider,std::strlen(partner.regionProvider));
        std::memcpy(bytes.data()+308,partner.partnerRegion,std::strlen(partner.partnerRegion));
        sign(bytes);
        assert(settingsFile::save(path.c_str(),partner)==0&&readRaw(path)==bytes);
        assert(settingsFile::load(path.c_str(),reloaded)==settingsFile::Status::loaded);
        assert(!std::strcmp(settingsFile::regionForProvider(reloaded,"partner_A"),"Caucasus South"));
        assert(!std::strcmp(settingsFile::regionForProvider(reloaded,defaultProviderId),"EU Central"));
        assert(!*settingsFile::regionForProvider(reloaded,"partner_B"));
        auto corrupt=bytes;
        corrupt[212]='!';sign(corrupt);assertCorrupt(path,corrupt);
        for(const auto& [from,to]:{std::pair{212,308},std::pair{308,436}}) {
            corrupt=bytes;std::fill(corrupt.begin()+from,corrupt.begin()+to,'a');
            sign(corrupt);assertCorrupt(path,corrupt);
        }
        corrupt=bytes;corrupt[308]='/';sign(corrupt);assertCorrupt(path,corrupt);
        auto invalid=partner;std::snprintf(invalid.partnerRegion,sizeof(invalid.partnerRegion),"../west");
        assert(settingsFile::save(path.c_str(),invalid)==EINVAL);
        // With no partner region the record is a plain v9 again.
        partner.partnerRegion[0]=0;
        assert(settingsFile::save(path.c_str(),partner)==0&&readRaw(path)==current(global));
        // Non-default game_language writes v11; v9 and v10 load as en_US (empty).
        auto ru=global;setGameLanguage(ru.settings.game_language,"ru_RU");
        const auto v11Plain=version11(ru);
        assert(settingsFile::save(path.c_str(),ru)==0&&readRaw(path)==v11Plain);
        assert(settingsFile::load(path.c_str(),reloaded)==settingsFile::Status::loaded&&!std::strcmp(reloaded.settings.game_language,"ru_RU")&&!*reloaded.regionProvider);
        auto ruPartner=global;
        std::snprintf(ruPartner.partnerRegion,sizeof(ruPartner.partnerRegion),"Caucasus South");
        std::snprintf(ruPartner.regionProvider,sizeof(ruPartner.regionProvider),"partner_A");
        setGameLanguage(ruPartner.settings.game_language,"ru_RU");
        const auto v11Partner=version11(ruPartner);
        assert(settingsFile::save(path.c_str(),ruPartner)==0&&readRaw(path)==v11Partner);
        assert(settingsFile::load(path.c_str(),reloaded)==settingsFile::Status::loaded&&!std::strcmp(reloaded.settings.game_language,"ru_RU")&&!std::strcmp(reloaded.partnerRegion,"Caucasus South"));
        // Corrupt v11 cases.
        auto badLang=v11Partner;std::fill(badLang.begin()+436,badLang.begin()+500,0);std::memcpy(badLang.data()+436,"auto",4);sign(badLang);assertCorrupt(path,badLang);
        badLang=v11Partner;std::fill(badLang.begin()+436,badLang.begin()+500,0);std::memcpy(badLang.data()+436,"en/US",5);sign(badLang);assertCorrupt(path,badLang);
        auto noTerm=v11Partner;std::fill(noTerm.begin()+436,noTerm.begin()+500,'a');sign(noTerm);assertCorrupt(path,noTerm);
        auto orphan=v11Partner;std::fill(orphan.begin()+212,orphan.begin()+308,0);sign(orphan);assertCorrupt(path,orphan);
        // Reverting to en_US writes v10 (with partner region) or v9 (without).
        setGameLanguage(ruPartner.settings.game_language,"en_US");
        assert(settingsFile::save(path.c_str(),ruPartner)==0&&readRaw(path)==version10(ruPartner));
        assert(settingsFile::load(path.c_str(),reloaded)==settingsFile::Status::loaded&&!*reloaded.settings.game_language);
        setGameLanguage(ru.settings.game_language,"en_US");
        assert(settingsFile::save(path.c_str(),ru)==0&&readRaw(path)==current(global));
    }
    assertRoundtrip(path,{true,{}});
    for(auto mode:{VideoMode::h264Software,VideoMode::h264Hardware,VideoMode::hevcMain10SdrHardware,VideoMode::hevcMain10HdrHardware})
        for(auto quality:{QualityMode::original,QualityMode::adaptive,QualityMode::clarity})
            for(auto network:{NetworkPolicy::adaptive,NetworkPolicy::fixed})
                for(bool cache:{false,true}) {
                    const settingsFile::Saved candidate{true,{1600,900,45,42000,mode,quality,network},cache};
                    if(mode==VideoMode::h264Hardware&&network==NetworkPolicy::adaptive) {
                        assert(settingsFile::save(path.c_str(),candidate)==EINVAL);
                        assertCorrupt(path,version2(candidate));
                        assertCorrupt(path,current(candidate));
                    } else {
                        for(bool hasSettings:{false,true}) {
                            auto expected=candidate;
                            expected.hasSettings=hasSettings;
                            const auto bytes=version2(expected);
                            assert(bytes.size()==48&&bytes[4]==2);
                            writeRaw(path,bytes);
                            saved.settings.audio_mode=audio::Mode::surround71;
                            assert(settingsFile::load(path.c_str(),saved)==settingsFile::Status::loaded);
                            assert(saved.hasSettings==expected.hasSettings&&saved.settings==expected.settings&&saved.artworkCache==cache);
                            assert(saved.settings.audio_mode==audio::Mode::stereo);
                            assert(readRaw(path)==bytes);
                            assertRoundtrip(path,saved);
                            for(auto audioMode:{audio::Mode::automatic,audio::Mode::stereo,audio::Mode::surround51,audio::Mode::surround71}) {
                                expected.settings.audio_mode=audioMode;
                                assertRoundtrip(path,expected);
                            }
                        }
                    }
                }
    assertRoundtrip(path,{true,{3840,2160,120,100000,VideoMode::hevcMain10HdrHardware,QualityMode::clarity,NetworkPolicy::fixed},false});
    for(auto mode:{VideoMode::h264Software,VideoMode::h264Hardware}) {
        const auto network=mode==VideoMode::h264Hardware?NetworkPolicy::fixed:NetworkPolicy::adaptive;
        assertRoundtrip(path,{true,{320,180,30,4000,mode,QualityMode::original,network},true});
        assertRoundtrip(path,{true,mode==VideoMode::h264Software?StreamSettings{1920,1080,60,100000}:StreamSettings{3840,2160,120,100000,mode,QualityMode::original,network},true});
    }
    for(bool cache:{false,true}) {
        assertRoundtrip(path,{true,settingsFor(StreamProfile::native_hdr120),cache});
        assertRoundtrip(path,{false,{},cache});
        assertRoundtrip(path,{false,{1600,900,45,42000},cache});
        const auto bytes=version2({false,{},cache});
        writeRaw(path,bytes);
        assert(settingsFile::load(path.c_str(),saved)==settingsFile::Status::loaded);
        assert(!saved.hasSettings&&saved.settings==StreamSettings{}&&saved.artworkCache==cache);
        assert(saved.settings.audio_mode==audio::Mode::stereo);
        assertRoundtrip(path,saved);
    }

    const auto v1=legacy(static_cast<std::uint32_t>(StreamProfile::smooth));
    const settingsFile::Saved custom{true,{1600,900,45,42000,VideoMode::hevcMain10SdrHardware,QualityMode::clarity,NetworkPolicy::fixed},false};
    const auto v2=version2(custom);
    const auto v3=version3(custom);
    const auto v4=version4(custom);
    const auto v5=version5(custom);
    const auto v6=version6(custom);
    const auto v7=version7(custom);
    const auto v8=version8(custom);
    const auto v9=current(custom);
    for(const auto& bytes:{v2,v3,v4,v5,v6,v7,v8}) {
        writeRaw(path,bytes);
        assert(settingsFile::load(path.c_str(),saved)==settingsFile::Status::loaded);
        assert(saved.settings==custom.settings);
        assert(!*saved.region);
        assertRoundtrip(path,saved);
    }
    for(int left:{0,5,50})for(int right:{0,5,50})for(int intensity:{0,100})for(int sensitivity:{10,100,300})for(bool persist:{false,true}) {
        auto tuned=custom;
        tuned.settings.controller_left_deadzone=left;
        tuned.settings.controller_right_deadzone=right;
        tuned.settings.vibration_intensity=intensity;
        tuned.settings.mouse_sensitivity=sensitivity;
        tuned.settings.persist_game_settings=persist;
        assertRoundtrip(path,tuned);
    }
    for(bool swap:{false,true}){auto tuned=custom;tuned.settings.swap_cross_circle=swap;assertRoundtrip(path,tuned);}
    for(auto field:{std::pair<std::size_t,std::uint32_t>{48,51},{52,51},{56,101},{60,9},{60,301},{64,2},
                    {48,0xffffffffU},{52,0xffffffffU},{56,0xffffffffU},{60,0xffffffffU},{64,0xffffffffU}}) {
        auto bytes=v4;set32(bytes,field.first,field.second);sign(bytes);assertCorrupt(path,bytes);
    }
    for(std::uint32_t swap:{2U,0xffffffffU}){auto bytes=v8;set32(bytes,196,swap);sign(bytes);assertCorrupt(path,bytes);}
    for(bool select:{false,true}){auto tuned=custom;tuned.settings.touchpad_select=select;assertRoundtrip(path,tuned);}
    for(std::uint32_t select:{2U,0xffffffffU}){auto bytes=v8;set32(bytes,204,select);sign(bytes);assertCorrupt(path,bytes);}
    {
        // Records before v8 have no touchpad choice: the click sends Select.
        auto mouse=custom;mouse.settings.touchpad_select=false;
        writeRaw(path,version7(mouse));assert(settingsFile::load(path.c_str(),saved)==settingsFile::Status::loaded&&saved.settings.touchpad_select);
        writeRaw(path,current(mouse));assert(settingsFile::load(path.c_str(),saved)==settingsFile::Status::loaded&&!saved.settings.touchpad_select);
    }
    for(bool ask:{false,true}){auto tuned=custom;tuned.confirmClose=ask;assertRoundtrip(path,tuned);}
    for(std::uint32_t ask:{2U,0xffffffffU}){auto bytes=v9;set32(bytes,208,ask);sign(bytes);assertCorrupt(path,bytes);}
    {
        // Records before v9 have no close choice: Circle asks first.
        auto quiet=custom;quiet.confirmClose=false;
        writeRaw(path,version8(quiet));assert(settingsFile::load(path.c_str(),saved)==settingsFile::Status::loaded&&saved.confirmClose);
        writeRaw(path,current(quiet));assert(settingsFile::load(path.c_str(),saved)==settingsFile::Status::loaded&&!saved.confirmClose);
    }
    for(auto engine:{StreamEngine::automatic,StreamEngine::classic,StreamEngine::webrtc}){auto tuned=custom;tuned.settings.engine=engine;assertRoundtrip(path,tuned);}
    for(std::uint32_t engine:{3U,0xffffffffU}){auto bytes=v8;set32(bytes,200,engine);sign(bytes);assertCorrupt(path,bytes);}
    {
        // Records before v7 have no engine: Auto.
        auto webrtc=custom;webrtc.settings.engine=StreamEngine::webrtc;
        writeRaw(path,version6(webrtc));assert(settingsFile::load(path.c_str(),saved)==settingsFile::Status::loaded&&saved.settings.engine==StreamEngine::automatic);
        writeRaw(path,current(webrtc));assert(settingsFile::load(path.c_str(),saved)==settingsFile::Status::loaded&&saved.settings.engine==StreamEngine::webrtc);
    }
    {
        // Older records never swap; v6 and later keep the choice.
        auto swapped=custom;swapped.settings.swap_cross_circle=true;
        writeRaw(path,version5(swapped));assert(settingsFile::load(path.c_str(),saved)==settingsFile::Status::loaded&&!saved.settings.swap_cross_circle);
        writeRaw(path,version6(swapped));assert(settingsFile::load(path.c_str(),saved)==settingsFile::Status::loaded&&saved.settings.swap_cross_circle);
        writeRaw(path,current(swapped));assert(settingsFile::load(path.c_str(),saved)==settingsFile::Status::loaded&&saved.settings.swap_cross_circle);
    }
    for(const auto& valid:{v1,v2,v3,v4,v5,v6,v7,v8,v9}) {
#ifdef __linux__
        drainNotifications();
#endif
        for(std::size_t size=0;size<valid.size();++size)
            assertCorrupt(path,Bytes(valid.begin(),valid.begin()+size));
        auto bytes=valid;
        bytes.push_back(0);
        assertCorrupt(path,bytes);
        bytes.resize(4096);
        assertCorrupt(path,bytes);
        for(std::size_t i=0;i<valid.size();++i) {
            bytes=valid;
            bytes[i]^=1;
            assertCorrupt(path,bytes);
        }
        bytes=valid;
        bytes[0]='X';
        sign(bytes);
        assertCorrupt(path,bytes);
        for(auto version:{0U,10U,0xffffffffU}) {
            bytes=valid;
            set32(bytes,4,version);
            sign(bytes);
            assertCorrupt(path,bytes);
        }
        for(auto version:{1U,2U,3U,4U,5U,6U,7U,8U,9U}) {
            if(version==valid[4])continue;
            bytes=valid;
            set32(bytes,4,version);
            sign(bytes);
            assertCorrupt(path,bytes);
        }
    }
    for(auto profile:{static_cast<std::uint32_t>(StreamProfile::count),1000U,0xffffffffU})
        assertCorrupt(path,legacy(profile));

    for(const auto& valid:{v2,v3,v4}) {
        for(std::size_t offset:{8,12,32,36,40}) {
            const std::uint32_t firstInvalid=offset==32?4:offset==36?3:2;
            for(auto value:{firstInvalid,256U,0x80000000U,0xffffffffU}) {
                auto bytes=valid;
                set32(bytes,offset,value);
                sign(bytes);
                assertCorrupt(path,bytes);
            }
        }
    }
    struct InvalidField {std::size_t offset;std::uint32_t value;};
    for(const auto& valid:{v2,v3,v4}) {
        for(auto field:{InvalidField{16,0},{16,318},{16,321},{16,3842},{16,0xffffffffU},{16,0x80000000U},
                        {20,0},{20,178},{20,181},{20,2162},{20,0xffffffffU},{20,0x80000000U},
                        {24,0},{24,29},{24,121},{24,0xffffffffU},{24,0x80000000U},
                        {28,0},{28,3999},{28,100001},{28,0xffffffffU},{28,0x80000000U}}) {
            for(bool hasSettings:{false,true}) {
                auto bytes=valid;
                set32(bytes,8,hasSettings?1:0);
                set32(bytes,field.offset,field.value);
                sign(bytes);
                assertCorrupt(path,bytes);
            }
        }
        for(auto field:{InvalidField{16,1922},{20,1082},{24,61}}) {
            auto bytes=valid;
            set32(bytes,32,0);
            set32(bytes,field.offset,field.value);
            sign(bytes);
            assertCorrupt(path,bytes);
        }
    }
    for(auto audioMode:{4U,256U,0x80000000U,0xffffffffU})
        for(bool hasSettings:{false,true}) {
            auto bytes=v3;
            set32(bytes,8,hasSettings?1:0);
            set32(bytes,44,audioMode);
            sign(bytes);
            assertCorrupt(path,bytes);
        }

    for(const char* name:{"","EU-WEST","NP-FRK-06","us_east","France 1","Northern California (USA)"}) {
        auto preferred=custom;
        std::snprintf(preferred.region,sizeof(preferred.region),"%s",name);
        assertRoundtrip(path,preferred);
    }
    for(const char* name:{"https://example.com/","EU\tWEST","../west"}) {
        auto bytes=v5;
        std::memcpy(bytes.data()+68,name,std::strlen(name));sign(bytes);assertCorrupt(path,bytes);
        auto invalid=custom;std::snprintf(invalid.region,sizeof(invalid.region),"%s",name);
        assert(settingsFile::save(path.c_str(),invalid)==EINVAL);
    }
    {auto bytes=v5;std::fill(bytes.begin()+68,bytes.end()-4,'A');sign(bytes);assertCorrupt(path,bytes);}

    auto invalidNetwork=StreamSettings{};
    invalidNetwork.mode=VideoMode::h264Hardware;
    assertCorrupt(path,current({false,invalidNetwork,false}));
    assertRoundtrip(path,{true,{},false});
    const auto before=readRaw(path);
    std::vector<StreamSettings> invalid;
    auto settings=StreamSettings{};
    settings.mode=static_cast<VideoMode>(-1);invalid.push_back(settings);
    settings={};settings.mode=static_cast<VideoMode>(4);invalid.push_back(settings);
    settings={};settings.quality=static_cast<QualityMode>(-1);invalid.push_back(settings);
    settings={};settings.quality=static_cast<QualityMode>(3);invalid.push_back(settings);
    settings={};settings.network=static_cast<NetworkPolicy>(-1);invalid.push_back(settings);
    settings={};settings.network=static_cast<NetworkPolicy>(2);invalid.push_back(settings);
    settings={};settings.audio_mode=static_cast<audio::Mode>(-1);invalid.push_back(settings);
    settings={};settings.audio_mode=static_cast<audio::Mode>(4);invalid.push_back(settings);
    invalid.push_back(invalidNetwork);
    settings={};settings.width=-1;invalid.push_back(settings);
    settings={};settings.height=2160;invalid.push_back(settings);
    settings={};settings.fps=120;invalid.push_back(settings);
    settings={};settings.bitrate_kbps=100001;invalid.push_back(settings);
    settings={};settings.controller_left_deadzone=-1;invalid.push_back(settings);
    settings={};settings.controller_left_deadzone=51;invalid.push_back(settings);
    settings={};settings.controller_right_deadzone=-1;invalid.push_back(settings);
    settings={};settings.controller_right_deadzone=51;invalid.push_back(settings);
    settings={};settings.vibration_intensity=-1;invalid.push_back(settings);
    settings={};settings.vibration_intensity=101;invalid.push_back(settings);
    settings={};settings.mouse_sensitivity=9;invalid.push_back(settings);
    settings={};settings.mouse_sensitivity=301;invalid.push_back(settings);
    settings={};std::snprintf(settings.game_language,sizeof(settings.game_language),"auto");invalid.push_back(settings);
    settings={};std::snprintf(settings.game_language,sizeof(settings.game_language),"en/US");invalid.push_back(settings);
    for(const auto& bad:invalid)
        for(bool hasSettings:{false,true}) {
            assert(settingsFile::save(path.c_str(),{hasSettings,bad,false})==EINVAL);
            assert(readRaw(path)==before);
        }

    const std::string missingDirectory=std::string(root)+"/missing/settings.bin";
    assert(settingsFile::save(missingDirectory.c_str(),{true,{}})==ENOENT);
    assert(settingsFile::load(missingDirectory.c_str(),saved)==settingsFile::Status::missing);
    assertDefault(saved);
    assert(settingsFile::save(std::string(1024,'x').c_str(),{true,{}})==ENAMETOOLONG);
    assert(settingsFile::load(root,saved)==settingsFile::Status::unreadable&&errno==EISDIR);
    assertDefault(saved);

    writeRaw(path+".tmp",{'o','l','d'});
    assert(::chmod((path+".tmp").c_str(),0666)==0);
    assertRoundtrip(path,{true,{},false});
    assert(::symlink(account.c_str(),(path+".tmp").c_str())==0);
    assert(settingsFile::save(path.c_str(),{true,{}})==ELOOP);
    assert(readRaw(path)==before);
    assert(::unlink((path+".tmp").c_str())==0);

    assert(::unlink(path.c_str())==0);
    assert(::symlink(account.c_str(),path.c_str())==0);
    assert(settingsFile::load(path.c_str(),saved)==settingsFile::Status::unreadable&&errno==ELOOP);
    assertDefault(saved);
    assertRoundtrip(path,{false,{},false});
    assert(::unlink(path.c_str())==0);
    assert(::mkdir(path.c_str(),0700)==0);
    assert(settingsFile::save(path.c_str(),{true,{}})==EISDIR);
    struct stat info{};
    assert(::lstat((path+".tmp").c_str(),&info)==-1&&errno==ENOENT);
    assert(::rmdir(path.c_str())==0);

#ifdef __linux__
    drainNotifications();
    assert(::inotify_rm_watch(notifications,watch)==0);
    assert(::close(notifications)==0);
#endif
    assert(readRaw(account)==Bytes({'t','o','k','e','n'}));
    assert(::unlink(account.c_str())==0);
    assert(::rmdir(root)==0);
    std::puts("V1-V5 migration, V6 Cross/Circle swap, V8 touchpad click, region preferences, corruption, atomic saves and account isolation passed");
}
