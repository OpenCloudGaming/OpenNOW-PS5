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

inline void sanitizeProviderText(char* out, std::size_t capacity, const char* in) noexcept {
    if (!out || !capacity) return;
    out[0] = 0;
    if (!in) return;
    std::size_t n = 0;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(in); *p && n + 1 < capacity; ++p) {
        if (*p < 32 || *p == 127) continue;
        out[n++] = static_cast<char>(*p);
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
