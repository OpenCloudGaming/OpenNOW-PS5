// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "account_file.hpp"
#include "stream/stream_settings.hpp"
#include "region.hpp"
#include "provider.hpp"
#include <array>
#include <cstdint>
#include <limits>

namespace opennow::settingsFile {
enum class Status { missing, loaded, corrupt, unreadable };
struct Saved {
    bool hasSettings=false;
    StreamSettings settings{};
    bool artworkCache=true;
    char region[regionNameSize]{}; // NVIDIA Global
    bool confirmClose=true; // Circle asks before closing OpenNOW
    char regionProvider[providerIdSize]{}; // Alliance partner that partnerRegion belongs to; empty for none
    char partnerRegion[regionNameSize]{};
};
inline const char* regionForProvider(const Saved& saved,const char* id) noexcept {
    if(isDefaultProvider(id))return saved.region;
    return !std::strcmp(saved.regionProvider,id)?saved.partnerRegion:"";
}
// Version 9: 216 bytes, close confirmation at 208 (1 = ask), checksum at 212.
// Version 8 (212 bytes) put the checksum at 208; older records load with the confirmation on.
// Version 10: 440 bytes, partner identifier at 212, its region at 308, checksum at 436.
// Version 11: 504 bytes, same layout with gameLanguage[64] at 436 and checksum at 500.
// Version 9 (or 10 with a partner region) is still written while game_language is default (en_US),
// to preserve downgrade compatibility.
using Record=std::array<unsigned char,504>;
inline std::uint32_t read32(const unsigned char* bytes) noexcept {
    return std::uint32_t(bytes[0])|(std::uint32_t(bytes[1])<<8)|
           (std::uint32_t(bytes[2])<<16)|(std::uint32_t(bytes[3])<<24);
}
inline void write32(unsigned char* bytes,std::uint32_t value) noexcept {
    for(unsigned i=0;i<4;++i)bytes[i]=static_cast<unsigned char>(value>>(8*i));
}
inline std::uint32_t checksum(const unsigned char* bytes,std::size_t size) noexcept {
    std::uint32_t hash=2166136261U;
    for(std::size_t i=0;i<size;++i){hash^=bytes[i];hash*=16777619U;}
    return hash;
}
inline Status load(const char* path,Saved& out) noexcept {
    out=Saved{};
    const int fd=accountFile::open(path,O_RDONLY|O_NOFOLLOW);
    if(fd<0)return errno==ENOENT?Status::missing:Status::unreadable;
    std::array<unsigned char,Record{}.size()+1> record{};
    std::size_t offset=0;
    int error=0;
    while(offset<record.size()) {
        const auto n=accountFile::read(fd,record.data()+offset,record.size()-offset);
        if(n<0&&errno==EINTR)continue;
        if(n<0){error=errno;break;}
        if(n==0)break;
        offset+=static_cast<std::size_t>(n);
    }
    if(accountFile::close(fd)!=0&&!error)error=errno;
    if(error){errno=error;return Status::unreadable;}
    if((offset!=16&&offset!=48&&offset!=52&&offset!=72&&offset!=200&&offset!=204&&offset!=208&&offset!=212&&offset!=216&&offset!=440&&offset!=504)||std::memcmp(record.data(),"ONST",4)!=0||
       read32(record.data()+offset-4)!=checksum(record.data(),offset-4))
        return Status::corrupt;
    const auto version=read32(record.data()+4);
    if(version==1&&offset==16) {
        const auto profile=read32(record.data()+8);
        if(profile>=static_cast<std::uint32_t>(StreamProfile::count))return Status::corrupt;
        out={true,settingsFor(static_cast<StreamProfile>(profile)),true};
        // Version 1 stored the preset id: the 4K SDR presets were H.264 hardware when it was written.
        if(profile==static_cast<std::uint32_t>(StreamProfile::native_4k120)||profile==static_cast<std::uint32_t>(StreamProfile::native_4k90))
            out.settings.mode=VideoMode::h264Hardware;
        out.settings.audio_mode=audio::Mode::stereo;
        return Status::loaded;
    }
    if(!((version==2&&offset==48)||(version==3&&offset==52)||(version==4&&offset==72)||(version==5&&offset==200)||(version==6&&offset==204)||(version==7&&offset==208)||(version==8&&offset==212)||(version==9&&offset==216)||(version==10&&offset==440)||(version==11&&offset==504)))return Status::corrupt;
    const auto hasSettings=read32(record.data()+8);
    const auto artworkCache=read32(record.data()+12);
    const auto mode=read32(record.data()+32);
    const auto quality=read32(record.data()+36);
    const auto network=read32(record.data()+40);
    const auto audioMode=version==2?static_cast<std::uint32_t>(audio::Mode::stereo):read32(record.data()+44);
    if(hasSettings>1||artworkCache>1||mode>static_cast<std::uint32_t>(VideoMode::hevcMain10HdrHardware)||
       quality>static_cast<std::uint32_t>(QualityMode::clarity)||network>static_cast<std::uint32_t>(NetworkPolicy::fixed)||
       audioMode>static_cast<std::uint32_t>(audio::Mode::surround71))
        return Status::corrupt;
    for(std::size_t i=16;i<32;i+=4)
        if(read32(record.data()+i)>static_cast<std::uint32_t>(std::numeric_limits<int>::max()))return Status::corrupt;
    StreamSettings settings{static_cast<int>(read32(record.data()+16)),static_cast<int>(read32(record.data()+20)),
        static_cast<int>(read32(record.data()+24)),static_cast<int>(read32(record.data()+28)),
        static_cast<VideoMode>(mode),static_cast<QualityMode>(quality),static_cast<NetworkPolicy>(network),
        static_cast<audio::Mode>(audioMode)};
    if(version>=4) {
        if(read32(record.data()+48)>50||read32(record.data()+52)>50||
           read32(record.data()+56)>100||read32(record.data()+60)>300||read32(record.data()+64)>1)
            return Status::corrupt;
        settings.controller_left_deadzone=static_cast<int>(read32(record.data()+48));
        settings.controller_right_deadzone=static_cast<int>(read32(record.data()+52));
        settings.vibration_intensity=static_cast<int>(read32(record.data()+56));
        settings.mouse_sensitivity=static_cast<int>(read32(record.data()+60));
        settings.persist_game_settings=read32(record.data()+64)==1;
    }
    if(version>=6) {
        if(read32(record.data()+196)>1)return Status::corrupt;
        settings.swap_cross_circle=read32(record.data()+196)==1;
    }
    if(version>=7) {
        if(read32(record.data()+200)>static_cast<std::uint32_t>(StreamEngine::webrtc))return Status::corrupt;
        settings.engine=static_cast<StreamEngine>(read32(record.data()+200));
    }
    if(version>=8) {
        if(read32(record.data()+204)>1)return Status::corrupt;
        settings.touchpad_select=read32(record.data()+204)==1;
    }
    if(version>=9&&read32(record.data()+208)>1)return Status::corrupt;
    const auto* provider=reinterpret_cast<const char*>(record.data()+212);
    const auto* partnerRegion=reinterpret_cast<const char*>(record.data()+308);
    if(version==10&&(!std::memchr(provider,0,providerIdSize)||!validProviderId(provider)||isDefaultProvider(provider)))return Status::corrupt;
    if(version==11) {
        const auto* lang=reinterpret_cast<const char*>(record.data()+436);
        if(!std::memchr(provider,0,providerIdSize)||!std::memchr(partnerRegion,0,regionNameSize)||!std::memchr(lang,0,gameLanguageSize))
            return Status::corrupt;
        if(*provider) {
            if(!validProviderId(provider)||isDefaultProvider(provider)||!validRegionName(partnerRegion))return Status::corrupt;
        } else if(*partnerRegion) return Status::corrupt;
        if(*lang&&!validGameLanguage(lang))return Status::corrupt;
        setGameLanguage(settings.game_language,lang);
    }
    if(validateSettings(settings)!=SettingsError::none)return Status::corrupt;
    out={hasSettings==1,settings,artworkCache==1};
    if(version>=5) {
        const auto* region=reinterpret_cast<const char*>(record.data()+68);
        if(!std::memchr(region,0,regionNameSize)||!validRegionName(region)){out={};return Status::corrupt;}
        std::snprintf(out.region,sizeof(out.region),"%s",region);
    }
    if(version==10) {
        if(!validRegionName(partnerRegion)){out={};return Status::corrupt;}
        std::snprintf(out.regionProvider,sizeof(out.regionProvider),"%s",provider);
        std::snprintf(out.partnerRegion,sizeof(out.partnerRegion),"%s",partnerRegion);
    } else if(version==11&&*provider) {
        std::snprintf(out.regionProvider,sizeof(out.regionProvider),"%s",provider);
        std::snprintf(out.partnerRegion,sizeof(out.partnerRegion),"%s",partnerRegion);
    }
    out.confirmClose=version<9||read32(record.data()+208)==1;
    return Status::loaded;
}
inline int save(const char* path,const Saved& saved) noexcept {
    if(validateSettings(saved.settings)!=SettingsError::none||!validRegionName(saved.region)||!validRegionName(saved.partnerRegion)||
       !std::memchr(saved.regionProvider,0,sizeof(saved.regionProvider))||
       (*saved.regionProvider&&!validProviderId(saved.regionProvider)))return EINVAL;
    char temporary[1024];
    if(std::snprintf(temporary,sizeof(temporary),"%s.tmp",path)>=static_cast<int>(sizeof(temporary)))return ENAMETOOLONG;
    Record record{'O','N','S','T'};
    const bool scoped=*saved.regionProvider&&!isDefaultProvider(saved.regionProvider)&&*saved.partnerRegion;
    const bool customLang=!isDefaultGameLanguage(saved.settings.game_language);
    const std::size_t recordSize=customLang?504:scoped?440:216;
    write32(record.data()+4,customLang?11:scoped?10:9);
    write32(record.data()+8,saved.hasSettings?1:0);
    write32(record.data()+12,saved.artworkCache?1:0);
    write32(record.data()+16,static_cast<std::uint32_t>(saved.settings.width));
    write32(record.data()+20,static_cast<std::uint32_t>(saved.settings.height));
    write32(record.data()+24,static_cast<std::uint32_t>(saved.settings.fps));
    write32(record.data()+28,static_cast<std::uint32_t>(saved.settings.bitrate_kbps));
    write32(record.data()+32,static_cast<std::uint32_t>(saved.settings.mode));
    write32(record.data()+36,static_cast<std::uint32_t>(saved.settings.quality));
    write32(record.data()+40,static_cast<std::uint32_t>(saved.settings.network));
    write32(record.data()+44,static_cast<std::uint32_t>(saved.settings.audio_mode));
    write32(record.data()+48,static_cast<std::uint32_t>(saved.settings.controller_left_deadzone));
    write32(record.data()+52,static_cast<std::uint32_t>(saved.settings.controller_right_deadzone));
    write32(record.data()+56,static_cast<std::uint32_t>(saved.settings.vibration_intensity));
    write32(record.data()+60,static_cast<std::uint32_t>(saved.settings.mouse_sensitivity));
    write32(record.data()+64,saved.settings.persist_game_settings?1:0);
    std::memcpy(record.data()+68,saved.region,std::strlen(saved.region));
    write32(record.data()+196,saved.settings.swap_cross_circle?1:0);
    write32(record.data()+200,static_cast<std::uint32_t>(saved.settings.engine));
    write32(record.data()+204,saved.settings.touchpad_select?1:0);
    write32(record.data()+208,saved.confirmClose?1:0);
    if(scoped) {
        std::memcpy(record.data()+212,saved.regionProvider,std::strlen(saved.regionProvider));
        std::memcpy(record.data()+308,saved.partnerRegion,std::strlen(saved.partnerRegion));
    }
    if(customLang)std::memcpy(record.data()+436,saved.settings.game_language,std::strlen(saved.settings.game_language));
    write32(record.data()+recordSize-4,checksum(record.data(),recordSize-4));
    const int fd=accountFile::open(temporary,O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW,0600);
    if(fd<0)return errno;
    int error=accountFile::permissions(fd,0600)==0?0:errno;
    std::size_t offset=0;
    while(!error&&offset<recordSize) {
        const auto n=accountFile::write(fd,record.data()+offset,recordSize-offset);
        if(n<0&&errno==EINTR)continue;
        if(n<=0)error=n<0?errno:EIO;
        else offset+=static_cast<std::size_t>(n);
    }
    if(!error&&accountFile::sync(fd)!=0)error=errno;
    if(accountFile::close(fd)!=0&&!error)error=errno;
    if(!error&&accountFile::rename(temporary,path)!=0)error=errno;
    if(error){accountFile::remove(temporary);return error;}
    std::snprintf(temporary,sizeof(temporary),"%s",path);
    auto* slash=std::strrchr(temporary,'/');
    if(!slash)std::snprintf(temporary,sizeof(temporary),".");
    else if(slash==temporary)slash[1]=0;
    else *slash=0;
    const int parent=accountFile::open(temporary,O_RDONLY|O_DIRECTORY);
    if(parent<0)return errno;
    if(accountFile::sync(parent)!=0)error=errno;
    if(accountFile::close(parent)!=0&&!error)error=errno;
    return error;
}
}
