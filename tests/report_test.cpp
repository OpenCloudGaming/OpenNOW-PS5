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
    // Diagnostic lines stay whole.
    assert(contains(out,"CLASSIC-PROBE stream decoder started codec=HEVC 3840x2160@60 frames=12 server=203.0.113.9:49005"));
    assert(scrub("")=="");
    assert(scrub("token")=="token");
    assert(scrub("tokens=5")=="tokens=5");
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
    scrubbing();tails();bodies();replies();books();
    std::puts("report tests passed");
}
