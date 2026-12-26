// SPDX-License-Identifier: GPL-3.0-or-later
// Game language preferences matching desktop OpenCloudGaming/OpenNOW (native/opennow-core/src/language.rs
// and catalog.rs overallGfnSupportedLanguages).
#pragma once
#include <cstddef>
#include <cstdio>
#include <cstring>

namespace opennow {
constexpr const char* defaultGameLanguage="en_US";
constexpr const char* publicGraphqlUrl="https://public.games.geforce.com/graphql";
constexpr std::size_t gameLanguageSize=64;
constexpr unsigned maxGameLanguages=256;

namespace detail {
inline bool asciiAlpha(unsigned char ch) noexcept {
    return (ch>='A'&&ch<='Z')||(ch>='a'&&ch<='z');
}
inline bool asciiAlnum(unsigned char ch) noexcept {
    return asciiAlpha(ch)||(ch>='0'&&ch<='9');
}
inline bool asciiEqualsIgnoreCase(const char* a,const char* b) noexcept {
    for(;;++a,++b) {
        const unsigned char ca=static_cast<unsigned char>(*a),cb=static_cast<unsigned char>(*b);
        const unsigned char la=(ca>='A'&&ca<='Z')?static_cast<unsigned char>(ca+32):ca;
        const unsigned char lb=(cb>='A'&&cb<='Z')?static_cast<unsigned char>(cb+32):cb;
        if(la!=lb)return false;
        if(!la)return true;
    }
}
}

// Port of desktop OpenNOW valid_game_language:
// - at most 63 bytes (desktop allows 64; the last byte here is the terminator), never "auto" or "system" (case-insensitive)
// - '_' or '-' separated subtags
// - first subtag: 2..8 ASCII letters
// - subsequent subtags: 1..8 ASCII alphanumerics
inline bool validGameLanguage(const char* value) noexcept {
    if(!value)return false;
    const std::size_t len=strnlen(value,gameLanguageSize);
    if(!len||len>=gameLanguageSize)return false;
    if(detail::asciiEqualsIgnoreCase(value,"auto")||detail::asciiEqualsIgnoreCase(value,"system"))return false;
    std::size_t partIndex=0,partLen=0;
    for(std::size_t i=0;i<=len;++i) {
        const bool end=(i==len);
        const char ch=end?'\0':value[i];
        if(end||ch=='_'||ch=='-') {
            if(partIndex==0) {
                if(partLen<2||partLen>8)return false;
            } else {
                if(partLen<1||partLen>8)return false;
            }
            if(end)break;
            ++partIndex;
            partLen=0;
            continue;
        }
        const unsigned char u=static_cast<unsigned char>(ch);
        if(partIndex==0?!detail::asciiAlpha(u):!detail::asciiAlnum(u))return false;
        ++partLen;
    }
    return true;
}

inline bool isDefaultGameLanguage(const char* value) noexcept {
    return !value||!*value||std::strcmp(value,defaultGameLanguage)==0;
}

inline const char* effectiveGameLanguage(const char* value) noexcept {
    return value&&*value&&validGameLanguage(value)?value:defaultGameLanguage;
}

// value may point into dest: stepGameLanguage returns the current code when it has nowhere to go.
inline void setGameLanguage(char (&dest)[gameLanguageSize],const char* value) noexcept {
    char next[gameLanguageSize]{};
    if(!isDefaultGameLanguage(value)&&validGameLanguage(value))std::memcpy(next,value,std::strlen(value));
    std::memcpy(dest,next,sizeof(dest));
}

inline const char* gameLanguageDisplayName(const char* code) noexcept {
    struct Entry { const char* code; const char* name; };
    static constexpr Entry table[]={
        {"af_ZA","Afrikaans"},
        {"sq_AL","Albanian"},
        {"ar_SA","Arabic"},
        {"hy_AM","Armenian"},
        {"eu_ES","Basque"},
        {"be_BY","Belarusian"},
        {"bg_BG","Bulgarian"},
        {"ca_ES","Catalan"},
        {"zh_SG","Chinese - Singapore"},
        {"zh_CN","Chinese - Simplified"},
        {"zh_TW","Chinese - Traditional"},
        {"hr_HR","Croatian"},
        {"cs_CZ","Czech"},
        {"da_DK","Danish"},
        {"nl_NL","Dutch"},
        {"en_GB","English - UK"},
        {"en_US","English - US"},
        {"et_EE","Estonian"},
        {"fo_FO","Faroese"},
        {"fi_FI","Finnish"},
        {"fr_CA","French - Canada"},
        {"fr_FR","French"},
        {"gl_ES","Galician"},
        {"ka_GE","Georgian"},
        {"de_DE","German"},
        {"el_GR","Greek"},
        {"gu_IN","Gujarati"},
        {"he_IL","Hebrew"},
        {"hi_IN","Hindi"},
        {"hu_HU","Hungarian"},
        {"is_IS","Icelandic"},
        {"id_ID","Indonesian"},
        {"it_IT","Italian"},
        {"ja_JP","Japanese"},
        {"kn_IN","Kannada"},
        {"kk_KZ","Kazakh"},
        {"ko_KR","Korean"},
        {"ky_KZ","Kyrgyz"},
        {"lv_LV","Latvian"},
        {"lt_LT","Lithuanian"},
        {"mk_MK","Macedonian"},
        {"ms_MY","Malay"},
        {"mr_IN","Marathi"},
        {"mn_MN","Mongolian"},
        {"nb_NO","Norwegian"},
        {"fa_IR","Persian"},
        {"pl_PL","Polish"},
        {"pt_BR","Portuguese - Brazil"},
        {"pt_PT","Portuguese"},
        {"pa_IN","Punjabi"},
        {"ro_RO","Romanian"},
        {"ru_RU","Russian"},
        {"sa_IN","Sanskrit"},
        {"sk_SK","Slovak"},
        {"sl_SI","Slovenian"},
        {"sr_RS","Serbian"},
        {"es_ES","Spanish"},
        {"es_MX","Spanish - Mexico"},
        {"sw_KE","Swahili"},
        {"sv_SE","Swedish"},
        {"ta_IN","Tamil"},
        {"tt_RU","Tatar"},
        {"te_IN","Telugu"},
        {"th_TH","Thai"},
        {"tr_TR","Turkish"},
        {"uk_UA","Ukrainian"},
        {"ur_PK","Urdu"},
        {"uz_UZ","Uzbek"},
        {"vi_VN","Vietnamese"},
    };
    if(!code)return nullptr;
    for(const auto& e:table)if(!std::strcmp(e.code,code))return e.name;
    return nullptr;
}

inline const char* gameLanguageLabel(const char* code,char* out,std::size_t cap) noexcept {
    if(!out||!cap)return "";
    const char* effective=effectiveGameLanguage(code);
    if(const char* name=gameLanguageDisplayName(effective))
        std::snprintf(out,cap,"%s (%s)",name,effective);
    else
        std::snprintf(out,cap,"%s",effective);
    return out;
}

struct GameLanguageView {
    char items[maxGameLanguages][gameLanguageSize]{};
    unsigned count=0;
    bool loaded=false,loading=false;
    char error[128]{};
};

// Cycles through the live list returned by overallGfnSupportedLanguages.
// If the saved code is missing (offline or not in current metadata), it stays at index 0
// so it is preserved and the user can step away cleanly.
inline const char* stepGameLanguage(const GameLanguageView& view,const char* current,int delta) noexcept {
    const char* effective=effectiveGameLanguage(current);
    const char* choices[maxGameLanguages+2]{};
    unsigned total=0;
    if(view.count>0) {
        bool found=false;
        for(unsigned i=0;i<view.count&&i<maxGameLanguages;++i)
            if(!std::strcmp(view.items[i],effective)){found=true;break;}
        if(!found)choices[total++]=effective;
        for(unsigned i=0;i<view.count&&i<maxGameLanguages;++i)
            choices[total++]=view.items[i];
    } else {
        choices[total++]=defaultGameLanguage;
        if(!isDefaultGameLanguage(effective))choices[total++]=effective;
    }
    if(total==0)return defaultGameLanguage;
    int index=0;
    for(unsigned i=0;i<total;++i)if(!std::strcmp(choices[i],effective)){index=static_cast<int>(i);break;}
    const int n=static_cast<int>(total);
    int next=(index+delta)%n;
    if(next<0)next+=n;
    return choices[static_cast<unsigned>(next)];
}
}
