// SPDX-License-Identifier: GPL-3.0-or-later
#include "gfn.hpp"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

namespace {
struct Reply {
    const char* endpoint;
    long status;
    std::string body;
    const char* form = nullptr;
    const char* bearer = nullptr;
    const char* error = nullptr;
};
struct Fake {
    std::vector<Reply> replies;
    unsigned calls = 0;
    static opennow::Response request(void* context, const char* method, const char* url,
        const char* form, const char* bearer, const char*) {
        auto& self = *static_cast<Fake*>(context);
        assert(self.calls < self.replies.size());
        auto& reply = self.replies[self.calls++];
        assert(std::strstr(url,reply.endpoint));
        assert(!std::strcmp(method,form ? "POST" : "GET"));
        if (reply.form) assert(form && std::strstr(form,reply.form));
        if (reply.bearer) assert(bearer && !std::strcmp(bearer,reply.bearer));
        return {reply.status,reply.body.data(),reply.body.size(),reply.error};
    }
};
const char* challenge = R"({"device_code":"synthetic-device-code","user_code":"TEST-CODE","verification_uri":"https://login.nvidia.com/activate","interval":5})";
const char* identity = "00000000-0000-4000-8000-000000000000";
Fake fresh() {
    return {{{"/device/authorize",200,challenge},
        {"/token",200,R"({"access_token":"access1","id_token":"cloud1","refresh_token":"r&1","expires_in":180})"},
        {"/userinfo",200,R"({"sub":"synthetic-user"})",nullptr,"access1"},
        {"/client_token",200,R"({"client_token":"client&1"})",nullptr,"access1"}}};
}
void signIn(const char* path) {
    auto fake = fresh();
    opennow::Login login(Fake::request,&fake,path);
    login.begin(identity,0); login.tick(5);
    assert(login.view().state == opennow::State::authenticated);
    assert(login.view().sessionSaved);
    assert(!std::strcmp(login.cloudToken(),"cloud1"));
}
std::string contents(const char* path) {
    FILE* file = std::fopen(path,"rb"); assert(file);
    std::string data; char buffer[1024]; std::size_t n;
    while ((n = std::fread(buffer,1,sizeof(buffer),file))) data.append(buffer,n);
    std::fclose(file); return data;
}
}
int main() {
    char directory[] = "/tmp/opennow-auth-test-XXXXXX"; assert(mkdtemp(directory));
    const std::string path = std::string(directory) + "/account.bin";
    signIn(path.c_str());
    struct stat info{}; assert(stat(path.c_str(),&info) == 0);
    assert((info.st_mode & 0777) == 0600);
    {
        // A new Login instance models process restart/app replacement. Device ID and
        // cloud JWT survive renewal responses that omit id_token.
        Fake fake{{{"/token",200,R"({"access_token":"access2","refresh_token":"rotated-refresh","expires_in":180})",
            "client_token=client%261"},
            {"/userinfo",200,R"({"sub":"synthetic-user"})",nullptr,"access2"},
            {"/client_token",200,R"({"client_token":"client2"})",nullptr,"access2"}}};
        opennow::Login login(Fake::request,&fake,path.c_str()); char device[37] = "new-process";
        assert(login.restore(device,100)); assert(!std::strcmp(device,identity));
        assert(login.view().state == opennow::State::authenticated);
        assert(!std::strcmp(login.cloudToken(),"cloud1"));
        const auto saved = contents(path.c_str());
        assert(saved.find("rotated-refresh") != std::string::npos);
        assert(saved.find("client2") != std::string::npos);
        assert(saved.find("client&1") == std::string::npos);
    }
    {
        Fake fake{{{"/token",400,R"({"error":"invalid_grant"})","client_token=client2"},
            {"/token",200,R"({"access_token":"access3","id_token":"cloud3","expires_in":180})",
                "refresh_token=rotated-refresh"},
            {"/userinfo",200,R"({"sub":"synthetic-user"})",nullptr,"access3"},
            {"/client_token",404,"{}"}}};
        opennow::Login login(Fake::request,&fake,path.c_str()); char device[37]{};
        assert(login.restore(device,0)); assert(!std::strcmp(login.cloudToken(),"cloud3"));
    }
    for (const auto& reply : {Reply{"/token",503,"temporary"},
        Reply{"/token",429,"rate limited"}, Reply{"/token",0,"",nullptr,nullptr,"offline"},
        Reply{"/token",200,"bad JSON"}, Reply{"/token",400,R"({"error":"invalid_request"})"}}) {
        const auto saved = contents(path.c_str());
        Fake fake{{reply,reply,{"/token",200,R"({"access_token":"access4","expires_in":180})"},
            {"/userinfo",200,R"({"sub":"synthetic-user"})",nullptr,"access4"},
            {"/client_token",404,"{}"}}};
        opennow::Login login(Fake::request,&fake,path.c_str()); char device[37]{};
        assert(login.restore(device,0)); assert(login.view().state == opennow::State::requesting);
        assert(login.view().canSignOut);
        assert(contents(path.c_str()) == saved);
        login.tick(29); assert(fake.calls == 2);
        login.tick(30); assert(login.view().state == opennow::State::authenticated);
        assert(!login.view().canSignOut);
        assert(!std::strcmp(login.cloudToken(),"cloud3"));
    }
    {
        Fake fake{{{"/token",503,"temporary"},{"/token",503,"temporary"}}};
        opennow::Login login(Fake::request,&fake,path.c_str()); char device[37]{};
        assert(login.restore(device,0)&&login.view().canSignOut);
        login.cancel();
        assert(login.view().state==opennow::State::cancelled&&!login.view().canSignOut);
        assert(access(path.c_str(),F_OK)!=0&&!*login.cloudToken());
        login.tick(30);assert(fake.calls==2);
    }
    signIn(path.c_str());
    for (const auto& response : {Reply{"/token",503,"temporary"},
        Reply{"/token",200,"malformed"}, Reply{"/token",400,R"({"error":"invalid_request"})"}}) {
        // A rejected client credential does not make a temporary OAuth fallback
        // failure grounds to delete the saved login.
        const auto saved = contents(path.c_str());
        Fake fake{{{"/token",400,R"({"error":"invalid_grant"})"},response}};
        opennow::Login login(Fake::request,&fake,path.c_str()); char device[37]{};
        assert(login.restore(device,0));
        assert(login.view().state == opennow::State::requesting);
        assert(contents(path.c_str()) == saved);
    }
    {
        Fake fake{{{"/token",200,R"({"access_token":"restored-access","id_token":"restored-cloud","refresh_token":"restored-rotation","expires_in":180})"},
            {"/userinfo",503,"temporary"},
            {"/token",200,R"({"access_token":"retried-access","expires_in":180})"},
            {"/userinfo",200,R"({"sub":"synthetic-user"})"},{"/client_token",404,"{}"}}};
        opennow::Login login(Fake::request,&fake,path.c_str()); char device[37]{};
        assert(login.restore(device,0));
        assert(login.view().state == opennow::State::requesting && !login.view().profileVerified);
        assert(!*login.userId());
        assert(!*login.cloudToken());
        assert(contents(path.c_str()).find("restored-rotation") != std::string::npos);
        login.tick(30); assert(login.view().state == opennow::State::authenticated);
        assert(!std::strcmp(login.cloudToken(),"restored-cloud"));
    }
    {
        // Renewal must also occur while the app remains open, and rotated tokens
        // must reach disk even if profile verification then fails temporarily.
        Fake fake{{{"/token",200,R"({"access_token":"access5","expires_in":180})"},
            {"/userinfo",200,R"({"sub":"synthetic-user"})"}, {"/client_token",404,"{}"},
            {"/token",200,R"({"access_token":"access6","id_token":"cloud6","refresh_token":"new-refresh","expires_in":180})"},
            {"/userinfo",503,"temporary"},
            {"/token",200,R"({"access_token":"access7","id_token":"cloud7","expires_in":180})"},
            {"/userinfo",200,R"({"sub":"synthetic-user"})"}, {"/client_token",404,"{}"}}};
        opennow::Login login(Fake::request,&fake,path.c_str()); char device[37]{};
        assert(login.restore(device,0)); login.tick(119); assert(fake.calls == 3);
        login.tick(120); assert(login.view().state == opennow::State::authenticated);
        assert(login.view().profileVerified && login.view().sessionSaved);
        assert(!std::strcmp(login.cloudToken(),"cloud6"));
        assert(contents(path.c_str()).find("new-refresh") != std::string::npos);
        assert(contents(path.c_str()).find("cloud6") != std::string::npos);
        login.tick(150); assert(fake.calls == 5);
        login.tick(240); assert(login.view().state == opennow::State::authenticated);
        assert(!std::strcmp(login.cloudToken(),"cloud7"));
        login.cancel(); assert(access(path.c_str(),F_OK) != 0); assert(!*login.cloudToken());
    }
    signIn(path.c_str());
    {
        Fake fake{{{"/token",200,R"({"access_token":"foreign-access","id_token":"foreign-cloud","refresh_token":"foreign-refresh","expires_in":180})"},
            {"/userinfo",200,R"({"sub":"different-user"})"}}};
        opennow::Login login(Fake::request,&fake,path.c_str()); char device[37]{};
        assert(login.restore(device,0));
        assert(login.view().state == opennow::State::failed && !*login.cloudToken());
        assert(access(path.c_str(),F_OK) != 0);
    }
    signIn(path.c_str());
    {
        Fake fake{{{"/token",400,R"({"error":"invalid_grant"})"},
            {"/token",400,R"({"error":"invalid_grant"})"}}};
        opennow::Login login(Fake::request,&fake,path.c_str()); char device[37]{};
        assert(login.restore(device,0)); assert(login.view().state == opennow::State::failed);
        assert(access(path.c_str(),F_OK) != 0);
    }
    for (const auto& bad : {std::string("truncated"),std::string(66605,'x')}) {
        FILE* file = std::fopen(path.c_str(),"wb"); assert(file);
        assert(std::fwrite(bad.data(),1,bad.size(),file) == bad.size()); std::fclose(file);
        Fake fake; opennow::Login login(Fake::request,&fake,path.c_str()); char device[37]{};
        assert(!login.restore(device,0)); assert(fake.calls == 0); login.cancel();
    }
    {
        auto fake = fresh(); const std::string unavailable = std::string(directory) + "/missing/account.bin";
        opennow::Login login(Fake::request,&fake,unavailable.c_str());
        login.begin(identity,0); login.tick(5);
        assert(login.view().state == opennow::State::authenticated && !login.view().sessionSaved);
    }
    {
        // A stale temporary file or failed replacement cannot destroy the old cache.
        signIn(path.c_str()); const auto saved = contents(path.c_str());
        const std::string temporary = path + ".tmp";
        assert(symlink(path.c_str(),temporary.c_str()) == 0);
        Fake fake{{{"/token",200,R"({"access_token":"updated-access","expires_in":180})"},
            {"/userinfo",200,R"({"sub":"synthetic-user"})"}, {"/client_token",404,"{}"}}};
        opennow::Login login(Fake::request,&fake,path.c_str()); char device[37]{};
        assert(login.restore(device,0));
        assert(login.view().state == opennow::State::authenticated && !login.view().sessionSaved);
        assert(contents(path.c_str()) == saved); login.cancel();
        assert(access(path.c_str(),F_OK) != 0 && lstat(temporary.c_str(),&info) != 0);
    }
    {
        // Providers without renewal credentials can reuse a still-valid access token.
        Fake fake{{{"/device/authorize",200,challenge},
            {"/token",200,R"({"access_token":"access-only","id_token":"cloud-only"})"},
            {"/userinfo",200,R"({"sub":"synthetic-user"})"}, {"/client_token",404,"{}"}}};
        opennow::Login login(Fake::request,&fake,path.c_str()); login.begin(identity,0); login.tick(5);
        assert(login.view().sessionSaved);
    }
    {
        Fake fake{{{"/userinfo",200,R"({"sub":"synthetic-user"})",nullptr,"access-only"},
            {"/client_token",404,"{}"}}};
        opennow::Login login(Fake::request,&fake,path.c_str()); char device[37]{};
        assert(login.restore(device,0)); assert(!std::strcmp(login.cloudToken(),"cloud-only"));
    }
    {
        Fake fake{{{"/userinfo",401,"{}"}}};
        opennow::Login login(Fake::request,&fake,path.c_str()); char device[37]{};
        assert(login.restore(device,0)); assert(login.view().state == opennow::State::failed);
        assert(access(path.c_str(),F_OK) != 0);
    }
    {
        // Default NVIDIA Global saves as legacy 66,605-byte ONAUTH1 and restores default provider metadata.
        signIn(path.c_str());
        const auto legacy = contents(path.c_str());
        assert(legacy.size() == 66605 && std::memcmp(legacy.data(),"ONAUTH1",8) == 0);
        Fake fake{{{"/token",200,R"({"access_token":"access-legacy","expires_in":180})"},
            {"/userinfo",200,R"({"sub":"synthetic-user"})",nullptr,"access-legacy"},
            {"/client_token",404,"{}"}}};
        opennow::Login login(Fake::request,&fake,path.c_str()); char device[37]{};
        assert(login.restore(device,0));
        assert(!std::strcmp(login.providerId(),opennow::defaultProviderId));
        assert(!std::strcmp(login.providerName(),opennow::defaultProviderName));
        assert(!std::strcmp(login.view().providerName,opennow::defaultProviderName));
        assert(contents(path.c_str()).size() == 66605);
        login.cancel();
    }
    {
        // Alliance Partner saves as ONAUTH2 (66,765 bytes), survives restart and token refresh, and wipes on sign-out.
        auto fake = fresh();
        opennow::Login login(Fake::request,&fake,path.c_str());
        login.begin(identity,0,"z6t8yLbASocZyaERyRoWvr4cm3P2lN7qZgqNqmPpJOs","GFN.AM");
        login.tick(5);
        assert(login.view().state == opennow::State::authenticated && login.view().sessionSaved);
        const auto savedV2 = contents(path.c_str());
        assert(savedV2.size() == 66765 && std::memcmp(savedV2.data(),"ONAUTH2",8) == 0);
        Fake refreshFake{{{"/token",200,R"({"access_token":"access-partner","expires_in":180})"},
            {"/userinfo",200,R"({"sub":"synthetic-user"})",nullptr,"access-partner"},
            {"/client_token",404,"{}"}}};
        opennow::Login restored(Fake::request,&refreshFake,path.c_str()); char device[37]{};
        assert(restored.restore(device,0));
        assert(restored.view().state == opennow::State::authenticated);
        assert(!std::strcmp(restored.providerId(),"z6t8yLbASocZyaERyRoWvr4cm3P2lN7qZgqNqmPpJOs"));
        assert(!std::strcmp(restored.providerName(),"GFN.AM"));
        assert(!std::strcmp(restored.view().providerName,"GFN.AM"));
        // Corrupt ONAUTH2 (invalid providerId, truncated, extra byte) is rejected cleanly.
        auto badId = savedV2;
        std::memcpy(badId.data() + 66605, "bad id!", 8);
        for (const auto& bad : {badId, savedV2.substr(0,savedV2.size()-1), savedV2 + "x"}) {
            FILE* file = std::fopen(path.c_str(),"wb"); assert(file);
            assert(std::fwrite(bad.data(),1,bad.size(),file) == bad.size()); std::fclose(file);
            Fake none; opennow::Login check(Fake::request,&none,path.c_str()); char dev[37]{};
            assert(!check.restore(dev,0) && none.calls == 0);
        }
        restored.cancel();
        assert(access(path.c_str(),F_OK) != 0);
    }
    assert(rmdir(directory) == 0);
    std::puts("GFN persistence, restart, renewal, outage and sign-out regressions passed");
}
