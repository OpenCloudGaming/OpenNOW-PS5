// SPDX-License-Identifier: GPL-3.0-or-later
#include "report.hpp"
#include "vendor/cJSON.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

using namespace opennow;
using namespace opennow::report;

namespace {
bool contains(const std::string& text,const char* part) {return text.find(part)!=std::string::npos;}
const char* secret="0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

void scrubbing() {
    const std::string in=
        "Authorization: GFNJWT abc.def\n"
        "GET https://x/y?token=1&a=2 why? ok\n"
        "sessionId=8f2c1d3e-1111-2222-3333-444455556666 next\n"
        "seat 8f2c1d3e-1111-2222-3333-444455556666\n"
        "key " "a1b2c3d4e5f6a7b8c9d0a1b2c3d4e5f6a7b8 end\n"
        "jwt eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxMjM0NTYifQ.c2lnbmF0dXJl done\n"
        "bearer=abcdef tail\n"
        "id prefix.eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxMjM0NTYifQ.c2lnbmF0dXJl\n"
        "{\"Authorization\":\"Basic dXNlcjpwYXNz\"}\n"
        "CLASSIC-PROBE stream decoder started codec=HEVC 3840x2160@60 frames=12 server=203.0.113.9:49005\n";
    const auto out=scrub(in);
    for(const char* leak:{"abc.def","token=1","8f2c1d3e","a1b2c3d4e5f6","eyJhbGci","abcdef tail","dXNlcjpwYXNz"})
        if(contains(out,leak)){std::fprintf(stderr,"leak %s in\n%s",leak,out.c_str());assert(false);}
    assert(contains(out,"why? ok"));
    assert(contains(out,"[uuid]")&&contains(out,"[hex]")&&contains(out,"[jwt]")&&contains(out,"?[query]"));
    assert(contains(out,"bearer=[redacted] tail"));
    // Diagnostic lines stay whole, but for the address.
    assert(contains(out,"CLASSIC-PROBE stream decoder started codec=HEVC 3840x2160@60 frames=12 server=[ip]:49005"));
    assert(scrub("")=="");
    assert(scrub("token")=="token");
    assert(scrub("tokens=5")=="tokens=5");
}

void addresses() {
    struct Case {const char* in;const char* out;};
    // server/reports/test_app.py checks the same table.
    static constexpr Case cases[]={
        // IPv4: the player's network and the servers.
        {"local=192.168.1.20 lan 10.0.0.5, cgnat 100.64.3.2; nat 172.16.0.1.","local=[ip] lan [ip], cgnat [ip]; nat [ip]."},
        {"server=203.0.113.9:49005 wss://198.51.100.7:443/nvst (255.255.255.255)","server=[ip]:49005 wss://[ip]:443/nvst ([ip])"},
        {"c=IN IP4 203.0.113.9\\r\\n203.0.113.10","c=IN IP4 [ip]\\r\\n[ip]"},
        {"1.2.3.4-1.2.3.5 203.000.113.009 1.2.3.4_80 1.2.3.4.nip.io","[ip]-[ip] [ip] [ip]_80 [ip].nip.io"},
        // IPv6: full, compressed, bracketed, mapped, with a port, a label or a zone.
        {"2001:0db8:85a3:0000:0000:8a2e:0370:7334 2001:DB8::1, fe80::1%en0 ::1","[ip] [ip], [ip]%en0 [ip]"},
        {"wss://[2001:db8::1]:443/x [::1] [fe80::1%en0]:9","wss://[ip]:443/x [ip] [[ip]%en0]:9"},
        {"::ffff:192.0.2.1 [::ffff:192.0.2.1]:80 2001:db8::.","[ip] [ip]:80 [ip]."},
        {"addr:2001:db8::1 ip=2001:db8:1:2:3:4:5:6:49005 host:2001:db8::1: refused","addr:[ip] ip=[ip]:49005 host:[ip]: refused"},
        {"connect 2001:db8::1:49005: refused [2001:db8::1]:49005: refused","connect [ip]:49005: refused [ip]:49005: refused"},
        {"2001:db8:1:2:3:4:5:6:443: x addr:fe80::1:49005: 2001:db8:::49005: x","[ip]:443: x addr:[ip]:49005: [ip]:49005: x"},
        {"candidate:2001:db8:1:2:3:4:5:6 candidate:2001:db8:1:2:3:4:5:6:443: x","candidate:[ip] candidate:[ip]:443: x"},
        {"addr2:2001:db8:1:2:3:4:5:6 addr2:2001:db8:1:2:3:4:5:6:443: x","addr2:[ip] addr2:[ip]:443: x"},
        {"fdab:cdef:1:2:3:4:5:6:443 a\\n2001:db8:1:2:3:4:5:6:443","[ip]:443 a\\n[ip]:443"},
        {"ip-2001:db8:1:2:3:4:5:6:443 ip_2001:db8:1:2:3:4:5:6:443","ip-[ip]:443 ip_[ip]:443"},
        {"peer_2:2001:db8:1:2:3:4:5:6 a-1:2001:db8:1:2:3:4:5:6","peer_2:[ip] a-1:[ip]"},
        {"64:ff9b:1:2:3:4:5:6:443 1:2:3:4:5:6:7:8:443 x 12:3456:1:2:3:4:5:6:443","[ip]:443 [ip]:443 x [ip]:443"},
        {"...2001:db8:1:2:3:4:5:6 .2001:db8::1 ...2001:db8:1:2:3:4:5:6:443","...[ip] .[ip] ...[ip]:443"},
        {"peer...2001:db8:1:2:3:4:5:6 failed...2001:db8::1... x...64:ff9b:1:2:3:4:5:6:443","peer...[ip] failed...[ip]... x...[ip]:443"},
        {"...::ffff:192.0.2.1 peer...::ffff:192.0.2.1. ...[::ffff:192.0.2.1]:80","...[ip] peer...[ip]. ...[ip]:80"},
        {"peer.b:2001:db8:1:2:3:4:5:6 ...12:30:45 1...2","peer.b:[ip] ...12:30:45 1...2"},
        {"2001:db8::1\xC3\xA9","[ip]\xC3\xA9"},
        {"route 2001:db8:: via fe80::: ok","route [ip] via [ip]: ok"},
        // IPv4 written with hyphens in a host name.
        {"1-2-3-4.something 80-84-170-155.cloudmatchbeta.nvidiagrid.net:443","[ip].something [ip].cloudmatchbeta.nvidiagrid.net:443"},
        {"ip-10-0-12-7.eu-west-1.compute.internal ip-10-0-12-7 IP-1-2-3-4.x","ip-[ip].eu-west-1.compute.internal ip-[ip] IP-[ip].x"},
        {"ec2-3-4-5-6.compute-1.amazonaws.com a23-45-67-89.deploy.net 203-000-113-009-static.isp.net","ec2-[ip].compute-1.amazonaws.com a[ip].deploy.net [ip]-static.isp.net"},
        // Cut once: the server filters again what the console sent.
        {"[ip]:443 ip-[ip].x","[ip]:443 ip-[ip].x"},
    };
    for(const auto& c:cases) {
        const auto out=scrub(c.in);
        if(out!=c.out){std::fprintf(stderr,"in   %s\nout  %s\nwant %s\n",c.in,out.c_str(),c.out);assert(false);}
    }
    // Not addresses.
    for(const char* same:{
        "OpenNOW 0.4.8 v0.4.9 app 00.004.006 firmware 13.60 h264 5.1 1.2.3 00.04.09.00",
        "256.1.1.1 1.2.3.999 1.2.3.4.5 1.3.6.1.4.1 1.2.3. .1.2.3",
        "2026-12-24 2026-12-24T10:11:12.345Z 2026-12-24-10-30-05.log 10:11:12 23:59:59.999",
        "mac aa:bb:cc:dd:ee:ff sha-256 AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99",
        "std::string a :: b x::y 1:2 3:4:5 a=rtpmap:96 H264/90000 0x80030023",
        "3840x2160@60 5-1-1 np-ams-01.example eu-west-1 1-2-3 256-1-1-1.x 1-2-3-4-5",
        "WEBRTC state=closed t=93000ms signalingLost=none lastControl=0x0104 lastRtp=12ms"})
        if(scrub(same)!=same){std::fprintf(stderr,"changed %s\nto      %s\n",same,scrub(same).c_str());assert(false);}
    assert(scrub("id 8f2c1d3e-1111-2222-3333-444455556666")=="id [uuid]");
    // The message and every log go through it.
    Details d;d.message="connect to 203.0.113.9 failed";
    Logs logs;logs.media="peer 2001:db8::1\n";logs.classic="ip=192.168.1.20\n";logs.network="ip-10-0-0-5.x\n";
    const auto json=body(d,logs,secret);
    for(const char* leak:{"203.0.113.9","2001:db8","192.168.1.20","10-0-0-5"})assert(!contains(json,leak));
}

void tails() {
    assert(tail("abc",10)=="abc");
    std::string log;
    for(int i=0;i<200;++i)log+="line "+std::to_string(i)+"\n";
    const auto t=tail(log,100);
    assert(t.size()<=100&&t.rfind("line ",0)==0&&contains(t,"line 199\n"));
}

void bodies() {
    Details d;d.kind=Kind::launchFailed;d.app="00.004.006";d.firmware="6.50";d.plan="ULTIMATE";d.provider="GFN.AM";
    d.message="Classic stream: no picture within 20 s of PLAY";d.settingsKnown=true;
    d.settings.width=3840;d.settings.height=2160;d.settings.fps=60;d.settings.mode=VideoMode::hevcMain10HdrHardware;
    Logs logs;logs.classic="CLASSIC-PROBE stream decoder started\nAuthorization: x\n";
    const auto json=body(d,logs,secret);
    cJSON* root=cJSON_Parse(json.c_str());
    assert(root);
    assert(!std::strcmp(cJSON_GetObjectItem(root,"kind")->valuestring,"launch_failed"));
    assert(!std::strcmp(cJSON_GetObjectItem(root,"secret")->valuestring,secret));
    assert(!std::strcmp(cJSON_GetObjectItem(root,"engine")->valuestring,"Auto"));
    assert(!std::strcmp(cJSON_GetObjectItem(root,"provider")->valuestring,"GFN.AM"));
    const cJSON* s=cJSON_GetObjectItem(root,"settings");
    assert(cJSON_GetObjectItem(s,"width")->valueint==3840&&cJSON_IsTrue(cJSON_GetObjectItem(s,"hdr")));
    assert(!std::strcmp(cJSON_GetObjectItem(s,"codec")->valuestring,"hevc"));
    const cJSON* l=cJSON_GetObjectItem(root,"logs");
    assert(contains(cJSON_GetObjectItem(l,"classic")->valuestring,"Authorization: [redacted]"));
    assert(!cJSON_GetObjectItem(l,"media"));
    cJSON_Delete(root);
    // The provider goes through the same filter as every other text.
    d.provider="Partner token=abc123";
    assert(!contains(body(d,{},secret),"abc123"));
    Details bare;bare.app="x";
    root=cJSON_Parse(body(bare,{},secret).c_str());
    assert(root&&!cJSON_GetObjectItem(root,"settings")&&!cJSON_GetObjectItem(root,"engine"));
    cJSON_Delete(root);
}

void replies() {
    char code[11];
    assert(parseCode("{\"code\":\"OPN-74MKSG\"}",code,sizeof(code))&&!std::strcmp(code,"OPN-74MKSG"));
    assert(!parseCode("{\"code\":\"OPN-74mk\"}",code,sizeof(code))&&!*code);
    assert(!parseCode("nope",code,sizeof(code)));
    assert(!parseCode(nullptr,code,sizeof(code)));
    Status s;
    assert(parseStatus("{\"status\":\"fixed\",\"fixed_in\":\"0.4.6\",\"reply\":\"Thanks\\nbye\"}",s));
    assert(!std::strcmp(s.fixedIn,"0.4.6")&&!std::strcmp(s.reply,"Thanks bye"));
    assert(notice("OPN-74MKSG",s)=="Report OPN-74MKSG: fixed in OpenNOW 0.4.6. Thanks bye");
    assert(!parseStatus("{\"status\":\"weird\"}",s)&&!*s.status);
    assert(parseStatus("{\"status\":\"needinfo\"}",s)&&notice("OPN-74MKSG",s)=="Report OPN-74MKSG: more details needed.");
    // The revision moves with any change; a reply on an open report is worth showing, a bare open one isn't.
    assert(parseStatus("{\"status\":\"open\",\"reply\":\"\",\"updated\":1797560234,\"revision\":3}",s)&&!std::strcmp(s.revision,"3"));
    assert(!worthShowing(s));
    assert(parseStatus("{\"status\":\"open\",\"reply\":\"Which firmware?\",\"revision\":4}",s)&&worthShowing(s));
    assert(notice("OPN-74MKSG",s)=="Report OPN-74MKSG: received. Which firmware?");
    assert(parseStatus("{\"status\":\"fixed\",\"revision\":\"x\"}",s)&&!*s.revision&&worthShowing(s));
    assert(parseStatus("{\"status\":\"fixed\",\"revision\":0}",s)&&!*s.revision);
}

void books() {
    Book book;
    for(int i=0;i<10;++i) {
        Entry e;std::snprintf(e.code,sizeof(e.code),"OPN-AAAAA%d",i);std::snprintf(e.secret,sizeof(e.secret),"%s",secret);
        if(i==9)std::snprintf(e.seen,sizeof(e.seen),"fixed");
        book.add(e);
    }
    assert(book.count==Book::capacity&&!std::strcmp(book.entries[0].code,"OPN-AAAAA2"));
    Book back;
    assert(parseBook(serialize(book).c_str(),back)&&back.count==Book::capacity);
    assert(!std::strcmp(back.entries[7].code,"OPN-AAAAA9")&&!std::strcmp(back.entries[7].seen,"fixed")&&!*back.entries[0].seen);
    assert(back.markSeen("OPN-AAAAA3","1797560234")&&!std::strcmp(back.entries[1].seen,"1797560234"));
    assert(!back.markSeen("OPN-ZZZZZZ","1"));
    assert(parseBook("",back)&&back.count==0);
    assert(!parseBook("OPN-AAAAA1 short -\n",back));
    assert(!parseBook("garbage",back));
}
}

int main() {
    scrubbing();addresses();tails();bodies();replies();books();
    std::puts("report tests passed");
}
