// SPDX-License-Identifier: GPL-3.0-or-later
#include "report.hpp"
#include "app_storage.h"
#include "vendor/cJSON.h"
#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <curl/curl.h>
#include <string_view>
#include <sys/socket.h>
#include <vector>
#ifdef OPENNOW_PS5
#include "platform/console_curl.h"
#endif

namespace opennow::report {
namespace {
bool word(char c) noexcept {return std::isalnum(static_cast<unsigned char>(c))||c=='_'||c=='-';}
bool alnum(char c) noexcept {return std::isalnum(static_cast<unsigned char>(c))!=0;}
constexpr std::string_view decimal="0123456789";
bool hex(char c) noexcept {return std::isxdigit(static_cast<unsigned char>(c))!=0;}
bool lowerEquals(const std::string& text,std::size_t at,const char* key) noexcept {
    for(std::size_t i=0;key[i];++i)
        if(at+i>=text.size()||std::tolower(static_cast<unsigned char>(text[at+i]))!=key[i])return false;
    return true;
}
bool uuidAt(const std::string& t,std::size_t i) noexcept {
    static constexpr int groups[]={8,4,4,4,12};
    for(int g=0;g<5;++g) {
        for(int k=0;k<groups[g];++k,++i)if(i>=t.size()||!hex(t[i]))return false;
        if(g<4){if(i>=t.size()||t[i]!='-')return false;++i;}
    }
    return i>=t.size()||!word(t[i]);
}
// An IPv4 byte as logs and host names write it: 0 to 255, plain or padded to three digits ("009").
bool octet(std::string_view t) noexcept {
    if(t.empty()||t.size()>3||(t.size()==2&&t[0]=='0'))return false;
    unsigned value=0;
    for(const char c:t){if(c<'0'||c>'9')return false;value=value*10+static_cast<unsigned>(c-'0');}
    return value<=255;
}
// Cuts IPv4 addresses, dotted or hyphenated as host names carry them ("1-2-3-4.isp.net", "ip-1-2-3-4").
// Only exactly four numbers in a row count, so three-part versions, dates and timestamps stay. The first
// one may end a word: "a1-2-3-4.host", or an escaped "\\n1.2.3.4".
std::string cutIpv4(const std::string& t,char separator) {
    std::string out;out.reserve(t.size());
    for(std::size_t i=0;i<t.size();) {
        if(!alnum(t[i])&&t[i]!=separator){out+=t[i++];continue;}
        std::vector<std::string_view> parts;
        for(std::size_t start=i;;++i)if(i==t.size()||!alnum(t[i])) {
            parts.emplace_back(t.data()+start,i-start);
            if(i==t.size()||t[i]!=separator)break;
            start=i+1;
        }
        const auto numbers=[&](std::size_t k) {
            const auto first=k;
            while(k<parts.size()&&!parts[k].empty()&&parts[k].find_first_not_of(decimal)==std::string_view::npos)++k;
            return k-first;
        };
        for(std::size_t k=0;k<parts.size();) {
            if(k)out+=separator;
            const auto count=numbers(k);
            const auto word=parts[k].find_last_not_of(decimal)+1;
            if((count?count:1+numbers(k+1))==4&&octet(parts[k].substr(word))&&std::all_of(parts.begin()+k+1,parts.begin()+k+4,octet)) {
                out+=parts[k].substr(0,word);out+="[ip]";k+=4;continue;
            }
            out+=parts[k++];
            for(std::size_t n=1;n<count;++n){out+=separator;out+=parts[k++];}
        }
    }
    return out;
}
bool ipv6(std::string_view t) noexcept {
    char address[INET6_ADDRSTRLEN]{};unsigned char bytes[16];
    if(t.size()>=sizeof(address)||t.find_first_not_of(':')==t.npos)return false; // a bare "::" names nobody
    t.copy(address,t.size());
    return inet_pton(AF_INET6,address,bytes)==1;
}
// The IPv6 address in a run of hex digits, colons and dots, or nothing (a time, a MAC, a fingerprint).
// The run can also hold the end of a label ("addr:2001:...") and a port after the address. label: it starts inside a word.
std::string_view ipv6In(std::string_view run,bool label) noexcept {
    while(!run.empty()&&run.back()=='.')run.remove_suffix(1);
    if(run.ends_with(':')&&!run.ends_with("::"))run.remove_suffix(1); // punctuation: "2001:db8::1:49005: refused"
    const auto first=run.find(':'),last=run.rfind(':');
    if(first==last)return {};
    // With nine groups either end could go: the first when it ends a label, else the last (a port).
    const auto unlabelled=run.substr(first+1),portless=run.substr(0,last);
    for(const auto t:{run,label?unlabelled:portless,label?portless:unlabelled,run.substr(first+1,last-first-1)})if(ipv6(t))return t;
    return {};
}
std::string cutIpv6(const std::string& t) {
    std::string out;out.reserve(t.size());
    for(std::size_t i=0;i<t.size();) {
        std::size_t end=i;
        // No address starts with a dot or holds two in a row: "peer...2001:db8::1".
        while(end<t.size()&&(hex(t[end])||t[end]==':'||(t[end]=='.'&&end>i&&!(end+1<t.size()&&t[end+1]=='.'))))++end;
        if(end==i){out+=t[i++];continue;}
        const std::string_view run(t.data()+i,end-i);
        // Not after an escaped "\\n". After "-", "_" or "." only a short group ends a label: "peer_2:", but not "ip-2001:".
        const bool label=i&&(word(t[i-1])||(i>1&&t[i-1]=='.'&&word(t[i-2])))&&!(i>1&&t[i-2]=='\\')&&(alnum(t[i-1])||run.find(':')<4);
        const auto address=end<t.size()&&alnum(t[end])?std::string_view{}:ipv6In(run,label);
        if(address.empty())out+=run;
        else if(address==run&&!out.empty()&&out.back()=='['&&end<t.size()&&t[end]==']'){out.pop_back();out+="[ip]";++end;}
        else {
            const auto at=static_cast<std::size_t>(address.data()-run.data());
            out+=run.substr(0,at);out+="[ip]";out+=run.substr(at+address.size());
        }
        i=end;
    }
    return out;
}
void copyField(char* out,std::size_t size,const cJSON* value) noexcept {
    if(!size)return;
    out[0]=0;
    if(cJSON_IsString(value)&&value->valuestring)std::snprintf(out,size,"%s",value->valuestring);
}
}

const char* kindName(Kind kind) noexcept {
    return kind==Kind::streamEnded?"stream_ended":kind==Kind::cleanupFailed?"cleanup_failed":"launch_failed";
}

std::string tail(const std::string& text,std::size_t limit) {
    if(text.size()<=limit)return text;
    std::size_t start=text.size()-limit;
    const auto newline=text.find('\n',start);
    if(newline!=std::string::npos&&newline-start<512)start=newline+1;
    return text.substr(start);
}

std::string scrub(const std::string& t) {
    static constexpr const char* lineKeys[]={"authorization","set-cookie","cookie"};
    static constexpr const char* valueKeys[]={"bearer","gfnjwt","token","secret","password","session_id","session-id","sessionid"};
    std::string out;out.reserve(t.size());
    std::size_t i=0;
    while(i<t.size()) {
        const bool boundary=i==0||!word(t[i-1]);
        if(boundary) {
            bool done=false;
            for(const char* key:lineKeys) {
                const auto n=std::strlen(key);
                std::size_t j=i+n;
                if(!lowerEquals(t,i,key)||(j<t.size()&&word(t[j])))continue;
                const bool quoted=j<t.size()&&(t[j]=='"'||t[j]=='\'');  // "Authorization": ... in JSON
                if(quoted)++j;
                while(j<t.size()&&(t[j]==' '||t[j]=='\t'))++j;
                if(j>=t.size()||(t[j]!=':'&&t[j]!='='))continue;
                out.append(t,i,n+(quoted?1:0));out+=": [redacted]";
                i=t.find('\n',j);if(i==std::string::npos)i=t.size();
                done=true;break;
            }
            if(done)continue;
            for(const char* key:valueKeys) {
                const auto n=std::strlen(key);
                std::size_t j=i+n;
                if(!lowerEquals(t,i,key)||(j<t.size()&&word(t[j])))continue;
                const std::size_t separators=j;
                while(j<t.size()&&(t[j]=='='||t[j]==':'||t[j]==' '||t[j]=='"'||t[j]=='\''))++j;
                if(j==separators||j>=t.size()||t[j]=='\n')continue;
                out.append(t,i,j-i);out+="[redacted]";
                while(j<t.size()&&!std::isspace(static_cast<unsigned char>(t[j]))&&t[j]!='"'&&t[j]!='\''&&t[j]!=','&&t[j]!=';')++j;
                i=j;done=true;break;
            }
            if(done)continue;
            if(uuidAt(t,i)){out+="[uuid]";i+=36;continue;}
            if(word(t[i])) {
                std::size_t j=i,dots=0;
                while(j<t.size()&&(word(t[j])||t[j]=='.')){if(t[j]=='.')++dots;++j;}
                if(t.compare(i,3,"eyJ")==0&&dots>=2&&j-i>=24){out+="[jwt]";i=j;continue;}
                // Plain runs (no dot): long hex or base64url values.
                std::size_t k=i;while(k<t.size()&&word(t[k]))++k;
                bool runHex=true;for(std::size_t m=i;m<k;++m)if(!hex(t[m])){runHex=false;break;}
                if(runHex&&k-i>=32){out+="[hex]";i=k;continue;}
                if(k-i>=40){out+="[blob]";i=k;continue;}
                out.append(t,i,k-i);i=k;continue;
            }
        }
        if(t[i]=='?') {
            std::size_t j=i+1;
            while(j<t.size()&&(word(t[j])||t[j]=='.'))++j;
            if(j>i+1&&j<t.size()&&t[j]=='=') {
                while(j<t.size()&&!std::isspace(static_cast<unsigned char>(t[j]))&&t[j]!='"'&&t[j]!='\'')++j;
                out+="?[query]";i=j;continue;
            }
        }
        out+=t[i++];
    }
    return cutIpv4(cutIpv4(cutIpv6(out),'.'),'-');
}

std::string body(const Details& d,const Logs& logs,const char* secret) {
    cJSON* root=cJSON_CreateObject();
    if(!root)return {};
    cJSON_AddStringToObject(root,"secret",secret);
    cJSON_AddStringToObject(root,"app",d.app);
    cJSON_AddStringToObject(root,"firmware",d.firmware);
    cJSON_AddStringToObject(root,"plan",d.plan);
    cJSON_AddStringToObject(root,"provider",scrub(d.provider).c_str());
    cJSON_AddStringToObject(root,"kind",kindName(d.kind));
    cJSON_AddStringToObject(root,"message",scrub(d.message).c_str());
    if(d.settingsKnown) {
        const auto& s=d.settings;
        cJSON_AddStringToObject(root,"engine",s.engine==StreamEngine::classic?"Classic":s.engine==StreamEngine::webrtc?"WebRTC":"Auto");
        cJSON* settings=cJSON_AddObjectToObject(root,"settings");
        if(settings) {
            cJSON_AddNumberToObject(settings,"width",s.width);cJSON_AddNumberToObject(settings,"height",s.height);
            cJSON_AddNumberToObject(settings,"fps",s.fps);cJSON_AddNumberToObject(settings,"bitrate_kbps",s.bitrate_kbps);
            cJSON_AddStringToObject(settings,"codec",s.codec()==VideoCodec::hevc?"hevc":"h264");
            cJSON_AddBoolToObject(settings,"hdr",s.hdr());
            cJSON_AddStringToObject(settings,"mode",s.mode==VideoMode::h264Software?"h264-software":s.mode==VideoMode::h264Hardware?"h264-hardware":
                s.mode==VideoMode::hevcMain10SdrHardware?"hevc-main10-sdr":"hevc-main10-hdr");
            cJSON_AddStringToObject(settings,"audio",s.audio_mode==audio::Mode::surround71?"7.1":s.audio_mode==audio::Mode::surround51?"5.1":
                s.audio_mode==audio::Mode::stereo?"stereo":"auto");
        }
    }
    if(cJSON* out=cJSON_AddObjectToObject(root,"logs")) {
        const std::pair<const char*,const std::string*> parts[]={{"media",&logs.media},{"classic",&logs.classic},{"network",&logs.network}};
        for(const auto& [name,text]:parts)if(!text->empty())cJSON_AddStringToObject(out,name,scrub(*text).c_str());
    }
    char* printed=cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    std::string result=printed?printed:"";
    cJSON_free(printed);
    return result;
}

bool validCode(const char* code) noexcept {
    if(!code||std::strlen(code)!=10||std::strncmp(code,"OPN-",4))return false;
    for(int i=4;i<10;++i)if(!std::isupper(static_cast<unsigned char>(code[i]))&&!std::isdigit(static_cast<unsigned char>(code[i])))return false;
    return true;
}

bool parseCode(const char* json,char* code,std::size_t size) noexcept {
    if(size)code[0]=0;
    cJSON* root=json?cJSON_Parse(json):nullptr;
    char value[16]{};
    copyField(value,sizeof(value),cJSON_GetObjectItemCaseSensitive(root,"code"));
    cJSON_Delete(root);
    if(!validCode(value)||size<11)return false;
    std::snprintf(code,size,"%s",value);
    return true;
}

bool parseStatus(const char* json,Status& status) noexcept {
    status={};
    cJSON* root=json?cJSON_Parse(json):nullptr;
    if(!cJSON_IsObject(root)){cJSON_Delete(root);return false;}
    copyField(status.status,sizeof(status.status),cJSON_GetObjectItemCaseSensitive(root,"status"));
    copyField(status.fixedIn,sizeof(status.fixedIn),cJSON_GetObjectItemCaseSensitive(root,"fixed_in"));
    copyField(status.reply,sizeof(status.reply),cJSON_GetObjectItemCaseSensitive(root,"reply"));
    const cJSON* revision=cJSON_GetObjectItemCaseSensitive(root,"revision");
    if(cJSON_IsNumber(revision)&&revision->valuedouble>=1&&revision->valuedouble<1e11)
        std::snprintf(status.revision,sizeof(status.revision),"%lld",static_cast<long long>(revision->valuedouble));
    cJSON_Delete(root);
    for(char* p=status.reply;*p;++p)if(static_cast<unsigned char>(*p)<32)*p=' ';
    static constexpr const char* known[]={"open","needinfo","fixed","wontfix"};
    for(const char* k:known)if(!std::strcmp(status.status,k))return true;
    status={};
    return false;
}

bool worthShowing(const Status& s) noexcept {return std::strcmp(s.status,"open")!=0||*s.reply;}

bool Book::markSeen(const char* code,const char* revision) noexcept {
    for(unsigned i=0;i<count;++i)if(!std::strcmp(entries[i].code,code)) {
        std::snprintf(entries[i].seen,sizeof(entries[i].seen),"%s",revision);
        return true;
    }
    return false;
}

void Book::add(const Entry& entry) noexcept {
    if(count==capacity){for(unsigned i=1;i<capacity;++i)entries[i-1]=entries[i];--count;}
    entries[count++]=entry;
}

std::string serialize(const Book& book) {
    std::string out;
    for(unsigned i=0;i<book.count;++i) {
        const auto& e=book.entries[i];
        out+=e.code;out+=' ';out+=e.secret;out+=' ';out+=*e.seen?e.seen:"-";out+='\n';
    }
    return out;
}

bool parseBook(const char* text,Book& book) noexcept {
    book={};
    if(!text)return false;
    const char* p=text;
    while(*p&&book.count<Book::capacity) {
        Entry e;char seen[12]{};
        int used=0;
        if(std::sscanf(p,"%10s %64s %11s%n",e.code,e.secret,seen,&used)!=3)return false;
        if(!validCode(e.code)||std::strlen(e.secret)!=64)return false;
        for(const char* s=e.secret;*s;++s)if(!hex(*s)||std::isupper(static_cast<unsigned char>(*s)))return false;
        if(std::strcmp(seen,"-"))std::snprintf(e.seen,sizeof(e.seen),"%s",seen);
        book.entries[book.count++]=e;
        p+=used;
        while(*p=='\n'||*p=='\r'||*p==' ')++p;
    }
    return true;
}

std::string notice(const char* code,const Status& s) {
    char line[320];
    if(!std::strcmp(s.status,"fixed")) {
        if(*s.fixedIn)std::snprintf(line,sizeof(line),"Report %s: fixed in OpenNOW %s.",code,s.fixedIn);
        else std::snprintf(line,sizeof(line),"Report %s: fixed.",code);
    } else if(!std::strcmp(s.status,"needinfo"))std::snprintf(line,sizeof(line),"Report %s: more details needed.",code);
    else if(!std::strcmp(s.status,"wontfix"))std::snprintf(line,sizeof(line),"Report %s: closed.",code);
    else std::snprintf(line,sizeof(line),"Report %s: received.",code);
    std::string out=line;
    if(*s.reply){out+=' ';out+=s.reply;}
    return out;
}

namespace {
std::size_t collect(char* bytes,std::size_t size,std::size_t count,void* ptr) noexcept {
    auto& out=*static_cast<std::string*>(ptr);
    const auto n=size*count;
    if(out.size()+n>16384)return 0;
    out.append(bytes,n);
    return n;
}
int progress(void* cancel,curl_off_t,curl_off_t,curl_off_t,curl_off_t) noexcept {
    return cancel&&static_cast<const std::atomic_bool*>(cancel)->load()?1:0;
}
}

Reply request(const char* method,const char* path,const std::string* payload,const char* secret,const std::atomic_bool* cancel) {
    Reply reply;
    if(cancel&&cancel->load()){reply.error="cancelled";return reply;}
    if(!path||path[0]!='/'){reply.error="bad path";return reply;}
    char url[256];std::snprintf(url,sizeof(url),"%s%s",origin,path);
    CURL* easy=curl_easy_init();
    if(!easy){reply.error="Could not create HTTPS request";return reply;}
    curl_slist* headers=nullptr;
    headers=curl_slist_append(headers,"Content-Type: application/json");
    headers=curl_slist_append(headers,"Accept: application/json");
    char authorization[96]{};
    if(secret&&*secret){std::snprintf(authorization,sizeof(authorization),"Authorization: Bearer %.64s",secret);headers=curl_slist_append(headers,authorization);}
    char error[CURL_ERROR_SIZE]{};
    curl_easy_setopt(easy,CURLOPT_ERRORBUFFER,error);
    curl_easy_setopt(easy,CURLOPT_URL,url);
    curl_easy_setopt(easy,CURLOPT_USERAGENT,"OpenNOW-PS5");
    curl_easy_setopt(easy,CURLOPT_HTTPHEADER,headers);
    curl_easy_setopt(easy,CURLOPT_FOLLOWLOCATION,0L);
    curl_easy_setopt(easy,CURLOPT_PROXY,"");
    curl_easy_setopt(easy,CURLOPT_CONNECTTIMEOUT,10L);
    curl_easy_setopt(easy,CURLOPT_TIMEOUT,30L);
    curl_easy_setopt(easy,CURLOPT_NOSIGNAL,1L);
    curl_easy_setopt(easy,CURLOPT_WRITEFUNCTION,&collect);
    curl_easy_setopt(easy,CURLOPT_WRITEDATA,&reply.body);
    curl_easy_setopt(easy,CURLOPT_NOPROGRESS,0L);
    curl_easy_setopt(easy,CURLOPT_XFERINFOFUNCTION,&progress);
    curl_easy_setopt(easy,CURLOPT_XFERINFODATA,const_cast<std::atomic_bool*>(cancel));
    curl_easy_setopt(easy,CURLOPT_SSL_VERIFYPEER,1L);
    curl_easy_setopt(easy,CURLOPT_SSL_VERIFYHOST,2L);
#ifdef OPENNOW_PS5
    console_curl_setup(easy);
    curl_easy_setopt(easy,CURLOPT_CAINFO,OPENNOW_CACERT_PATH);
#endif
    if(!std::strcmp(method,"POST")) {
        curl_easy_setopt(easy,CURLOPT_POST,1L);
        curl_easy_setopt(easy,CURLOPT_POSTFIELDS,payload?payload->c_str():"");
        curl_easy_setopt(easy,CURLOPT_POSTFIELDSIZE,static_cast<long>(payload?payload->size():0));
    }
    const CURLcode result=curl_easy_perform(easy);
    curl_easy_getinfo(easy,CURLINFO_RESPONSE_CODE,&reply.status);
    if(result!=CURLE_OK)reply.error=*error?error:curl_easy_strerror(result);
    curl_easy_cleanup(easy);
    for(auto* h=headers;h;h=h->next)if(h->data)std::memset(h->data,0,std::strlen(h->data));
    curl_slist_free_all(headers);
    std::memset(authorization,0,sizeof(authorization));
    return reply;
}
}
