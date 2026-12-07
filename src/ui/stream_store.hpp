// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../settings_file.hpp"
#include "tv_ui.hpp"
#include <optional>

namespace opennow::ui {
struct StreamStore {
    using Available=bool (*)(const StreamSettings&) noexcept;
    settingsFile::Saved saved;
    StreamSettings best, defaults;
    SettingsInfo info;
    bool artworkSaved=true;
    bool confirmCloseSaved=true;
    void load(const char* path,const StreamSettings& fallback,bool artwork,Available available) noexcept {
        best=fallback;info={};
        const auto status=settingsFile::load(path,saved);
        info.loadCorrupt=status==settingsFile::Status::corrupt;
        info.loadUnreadable=status==settingsFile::Status::unreadable;
        if(status!=settingsFile::Status::loaded)saved={false,best,artwork};
        info.saved=saved.hasSettings;
        info.savedUnavailable=saved.hasSettings&&!available(saved.settings);
        defaults=saved.hasSettings&&!info.savedUnavailable?saved.settings:best;
        // The button swap does not depend on the video profile: keep it when the saved profile falls back.
        // Same for the touchpad click and the streaming engine.
        if(info.savedUnavailable) {
            defaults.swap_cross_circle=saved.settings.swap_cross_circle;defaults.touchpad_select=saved.settings.touchpad_select;
            defaults.engine=saved.settings.engine;
        }
        artworkSaved=saved.artworkCache;confirmCloseSaved=saved.confirmClose;
        info.revision=1;
    }
    bool accept(const StreamSettings& s,Available available) const noexcept {return validateSettings(s)==SettingsError::none&&available(s);}
    void save(const char* path,const StreamSettings& s,Available available) noexcept {
        if(!accept(s,available))return;
        auto next=saved;next.hasSettings=true;next.settings=s;
        info.saveError=settingsFile::save(path,next);
        if(info.saveError)return;
        saved=next;defaults=s;++info.revision;
        info.saved=true;info.savedUnavailable=info.loadCorrupt=info.loadUnreadable=false;
    }
    void reset(const char* path) noexcept {
        auto next=saved;next.hasSettings=false;next.settings=best;
        info.saveError=settingsFile::save(path,next);
        if(info.saveError)return;
        saved=next;defaults=best;++info.revision;
        info.saved=info.savedUnavailable=info.loadCorrupt=info.loadUnreadable=false;
    }
    void artwork(const char* path,bool wanted) noexcept {
        if(wanted==artworkSaved)return;
        artworkSaved=wanted;
        auto next=saved;next.artworkCache=wanted;
        info.cacheSaveError=settingsFile::save(path,next);
        if(!info.cacheSaveError)saved=next;
    }
    void confirmClose(const char* path,bool wanted) noexcept {
        if(wanted==confirmCloseSaved)return;
        confirmCloseSaved=wanted;
        auto next=saved;next.confirmClose=wanted;
        info.closeSaveError=settingsFile::save(path,next);
        if(!info.closeSaveError)saved=next;
    }
    int region(const char* path,const char* name) noexcept {
        if(!validRegionName(name))return EINVAL;
        auto next=saved;
        std::snprintf(next.region,sizeof(next.region),"%s",name);
        const int error=settingsFile::save(path,next);
        if(!error)saved=next;
        return error;
    }
    std::optional<StreamSettings> launch(bool requested,const StreamSettings& s,Available available) const noexcept {
        if(!requested)return defaults;
        if(!accept(s,available))return std::nullopt;
        return s;
    }
};
}
