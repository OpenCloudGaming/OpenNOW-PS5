// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstring>

namespace opennow {
constexpr const char* defaultProviderId = "PDiAhv2kJTFeQ7WOPqiQ2tRZ7lGhR2X11dXvM4TZSxg";
constexpr const char* defaultProviderName = "NVIDIA";
constexpr const char* defaultProviderCode = "NVIDIA";
constexpr const char* providerDiscoveryUrl = "https://pcs.geforcenow.com/v1/serviceUrls";
constexpr unsigned maxProviders = 32;
constexpr std::size_t providerIdSize = 96;
constexpr std::size_t providerNameSize = 64;
constexpr std::size_t providerCodeSize = 16;

inline bool validProviderId(const char* id) noexcept {
    if (!id || !*id) return false;
    std::size_t len = 0;
    for (const char* p = id; *p; ++p, ++len) {
        if (len + 1 >= providerIdSize) return false;
        const unsigned char ch = static_cast<unsigned char>(*p);
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-'))
            return false;
    }
    return len > 0;
}

inline bool isDefaultProvider(const char* id) noexcept {
    return !id || !*id || std::strcmp(id, defaultProviderId) == 0;
}

// Length of the UTF-8 sequence at p, 0 when it is malformed or cut short by the end of the string.
inline std::size_t utf8Length(const unsigned char* p) noexcept {
    const unsigned char lead = *p;
    if (lead < 0x80) return 1;
    const std::size_t length = lead >= 0xc2 && lead <= 0xdf ? 2 : (lead & 0xf0) == 0xe0 ? 3 : lead >= 0xf0 && lead <= 0xf4 ? 4 : 0;
    for (std::size_t i = 1; i < length; ++i)
        if ((p[i] & 0xc0) != 0x80) return 0;
    // Overlong forms, surrogates and values above U+10FFFF.
    if ((lead == 0xe0 && p[1] < 0xa0) || (lead == 0xed && p[1] > 0x9f) || (lead == 0xf0 && p[1] < 0x90) || (lead == 0xf4 && p[1] > 0x8f))
        return 0;
    return length;
}

// Drops control characters and malformed bytes, and truncates between code points: out is always valid UTF-8.
inline void sanitizeProviderText(char* out, std::size_t capacity, const char* in) noexcept {
    if (!out || !capacity) return;
    out[0] = 0;
    if (!in) return;
    std::size_t n = 0;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(in); *p;) {
        const std::size_t length = utf8Length(p);
        if (!length || *p < 32 || *p == 127) { ++p; continue; }
        if (n + length >= capacity) break;
        std::memcpy(out + n, p, length);
        n += length; p += length;
    }
    out[n] = 0;
}

struct ProviderEntry {
    char idpId[providerIdSize]{};
    char code[providerCodeSize]{};
    char name[providerNameSize]{};
    int priority = 0;
};

struct ProviderView {
    ProviderEntry items[maxProviders]{};
    unsigned count = 0;
    unsigned selected = 0;
    bool loaded = false;
    bool loading = false;
    char error[128]{};
};

inline ProviderView defaultProviderView() noexcept {
    ProviderView view{};
    std::memcpy(view.items[0].idpId, defaultProviderId, std::strlen(defaultProviderId) + 1);
    std::memcpy(view.items[0].code, defaultProviderCode, std::strlen(defaultProviderCode) + 1);
    std::memcpy(view.items[0].name, defaultProviderName, std::strlen(defaultProviderName) + 1);
    view.items[0].priority = 1;
    view.count = 1;
    view.selected = 0;
    return view;
}

// While a cloud session is retained, its provider is the only one offered: another account could
// neither poll nor stop that session. An empty entry (no session) leaves the view as it is.
inline void lockProvider(ProviderView& view, const ProviderEntry& retained) noexcept {
    if (!validProviderId(retained.idpId)) return;
    view = {};
    view.items[0] = retained;
    view.count = 1;
    view.loaded = true;
}

inline const ProviderEntry& selectedProvider(const ProviderView& view) noexcept {
    static const ProviderEntry fallback = [] {
        ProviderEntry e{};
        std::memcpy(e.idpId, defaultProviderId, std::strlen(defaultProviderId) + 1);
        std::memcpy(e.code, defaultProviderCode, std::strlen(defaultProviderCode) + 1);
        std::memcpy(e.name, defaultProviderName, std::strlen(defaultProviderName) + 1);
        e.priority = 1;
        return e;
    }();
    if (view.count > 0 && view.selected < view.count && validProviderId(view.items[view.selected].idpId))
        return view.items[view.selected];
    if (view.count > 0 && validProviderId(view.items[0].idpId))
        return view.items[0];
    return fallback;
}
}
