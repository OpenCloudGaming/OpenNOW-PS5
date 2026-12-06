// SPDX-License-Identifier: GPL-3.0-or-later
#include "classic_dtls.hpp"
#include "random.hpp"
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ecp.h>
#include <mbedtls/error.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#if defined(MBEDTLS_USE_PSA_CRYPTO)
#include <psa/crypto.h>
#endif
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
namespace opennow::classic::dtls {
namespace {
std::string hexFingerprint(const unsigned char* der,std::size_t size) {
    unsigned char digest[32];
    if(mbedtls_sha256(der,size,digest,0)!=0)return {};
    std::string out;char hex[4];
    for(unsigned i=0;i<32;++i){std::snprintf(hex,sizeof(hex),i?":%02X":"%02X",digest[i]);out+=hex;}
    return out;
}
int entropy(void*,unsigned char* output,std::size_t size) {
    return opennow::randomBytes(output,size)?0:MBEDTLS_ERR_CTR_DRBG_ENTROPY_SOURCE_FAILED;
}
// GFN seats present self-signed certificates: identity is the SDP fingerprint, checked by the caller.
int acceptSelfSigned(void*,mbedtls_x509_crt*,int,std::uint32_t* flags) {*flags=0;return 0;}
}
struct Endpoint::Impl {
    mbedtls_ssl_context ssl;mbedtls_ssl_config conf;mbedtls_x509_crt cert;mbedtls_pk_context key;mbedtls_ctr_drbg_context drbg;
    std::deque<Bytes> inbox;std::vector<Bytes>* outbox=nullptr;
    std::uint64_t now=0,timerStart=0;std::uint32_t intermediate=0,final=0;
    State current=State::idle;int error=0;unsigned sent=0;bool ready=false;
    bool pinned=false;std::string pin; // normalized expected peer fingerprint
    std::uint8_t material[60]{};bool haveMaterial=false;
    // TLS 1.2 master secret -> RFC 5705 exporter with the DTLS-SRTP label (as libpeer does).
    static void exportKeys(void* p,mbedtls_ssl_key_export_type type,const unsigned char* secret,std::size_t secretSize,
                           const unsigned char clientRandom[32],const unsigned char serverRandom[32],mbedtls_tls_prf_types prf) {
        auto& self=*static_cast<Impl*>(p);
        if(type!=MBEDTLS_SSL_KEY_EXPORT_TLS12_MASTER_SECRET)return;
        unsigned char randoms[64];std::memcpy(randoms,clientRandom,32);std::memcpy(randoms+32,serverRandom,32);
        self.haveMaterial=mbedtls_ssl_tls_prf(prf,secret,secretSize,"EXTRACTOR-dtls_srtp",randoms,sizeof(randoms),self.material,sizeof(self.material))==0;
    }
    Impl(){mbedtls_ssl_init(&ssl);mbedtls_ssl_config_init(&conf);mbedtls_x509_crt_init(&cert);mbedtls_pk_init(&key);mbedtls_ctr_drbg_init(&drbg);}
    ~Impl(){std::memset(material,0,sizeof(material));mbedtls_ssl_free(&ssl);mbedtls_ssl_config_free(&conf);mbedtls_x509_crt_free(&cert);mbedtls_pk_free(&key);mbedtls_ctr_drbg_free(&drbg);}
    static int send(void* p,const unsigned char* data,std::size_t size) {
        auto& self=*static_cast<Impl*>(p);
        if(!self.outbox)return MBEDTLS_ERR_SSL_WANT_WRITE;
        self.outbox->emplace_back(data,data+size);++self.sent;return static_cast<int>(size);
    }
    static int receive(void* p,unsigned char* data,std::size_t size) {
        auto& self=*static_cast<Impl*>(p);
        if(self.inbox.empty())return MBEDTLS_ERR_SSL_WANT_READ;
        auto record=std::move(self.inbox.front());self.inbox.pop_front();
        const auto n=std::min(size,record.size());std::memcpy(data,record.data(),n);return static_cast<int>(n);
    }
    static void setTimer(void* p,std::uint32_t intermediateMs,std::uint32_t finalMs) {
        auto& self=*static_cast<Impl*>(p);self.timerStart=self.now;self.intermediate=intermediateMs;self.final=finalMs;
    }
    static int getTimer(void* p) {
        const auto& self=*static_cast<const Impl*>(p);
        if(!self.final)return -1;
        const auto elapsed=self.now-self.timerStart;
        return elapsed>=self.final?2:elapsed>=self.intermediate?1:0;
    }
};
Endpoint::Endpoint():impl(std::make_unique<Impl>()){}
Endpoint::~Endpoint()=default;
bool Endpoint::init(bool client,std::string& fingerprint,std::string& error) {
    auto& s=*impl;char text[160];
    auto fail=[&](const char* what,int code){
#if defined(MBEDTLS_ERROR_C)
        mbedtls_strerror(code,text,sizeof(text));
#else
        std::snprintf(text,sizeof(text),"-0x%04x",static_cast<unsigned>(-code));
#endif
        error=std::string(what)+": "+text;s.current=State::failed;s.error=code;return false;};
#if defined(MBEDTLS_USE_PSA_CRYPTO)
    if(psa_crypto_init()!=PSA_SUCCESS){error="psa_crypto_init failed";s.current=State::failed;return false;}
#endif
    static const unsigned char personal[]="opennow-classic-dtls";
    if(int r=mbedtls_ctr_drbg_seed(&s.drbg,entropy,nullptr,personal,sizeof(personal)-1))return fail("drbg",r);
    if(int r=mbedtls_pk_setup(&s.key,mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)))return fail("pk setup",r);
    if(int r=mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1,mbedtls_pk_ec(s.key),mbedtls_ctr_drbg_random,&s.drbg))return fail("ecp key",r);
    {
        mbedtls_x509write_cert writer;mbedtls_x509write_crt_init(&writer);
        unsigned char serial[16];if(!opennow::randomBytes(serial,sizeof(serial))){mbedtls_x509write_crt_free(&writer);error="no entropy";s.current=State::failed;return false;}
        serial[0]&=0x7f;serial[0]|=0x01;
        mbedtls_x509write_crt_set_version(&writer,MBEDTLS_X509_CRT_VERSION_3);
        mbedtls_x509write_crt_set_md_alg(&writer,MBEDTLS_MD_SHA256);
        mbedtls_x509write_crt_set_subject_key(&writer,&s.key);mbedtls_x509write_crt_set_issuer_key(&writer,&s.key);
        int r=mbedtls_x509write_crt_set_subject_name(&writer,"CN=OpenNOW");
        if(!r)r=mbedtls_x509write_crt_set_issuer_name(&writer,"CN=OpenNOW");
        if(!r)r=mbedtls_x509write_crt_set_serial_raw(&writer,serial,sizeof(serial));
        if(!r)r=mbedtls_x509write_crt_set_validity(&writer,"20250101000000","20350101000000");
        unsigned char der[1024];int length=r?r:mbedtls_x509write_crt_der(&writer,der,sizeof(der),mbedtls_ctr_drbg_random,&s.drbg);
        mbedtls_x509write_crt_free(&writer);
        if(length<=0)return fail("certificate",length);
        // mbedtls writes DER at the end of the buffer.
        if(int p=mbedtls_x509_crt_parse_der(&s.cert,der+sizeof(der)-length,static_cast<std::size_t>(length)))return fail("certificate parse",p);
        fingerprint=hexFingerprint(der+sizeof(der)-length,static_cast<std::size_t>(length));
        if(fingerprint.empty()){error="fingerprint";s.current=State::failed;return false;}
    }
    if(int r=mbedtls_ssl_config_defaults(&s.conf,client?MBEDTLS_SSL_IS_CLIENT:MBEDTLS_SSL_IS_SERVER,MBEDTLS_SSL_TRANSPORT_DATAGRAM,MBEDTLS_SSL_PRESET_DEFAULT))
        return fail("config",r);
    mbedtls_ssl_conf_rng(&s.conf,mbedtls_ctr_drbg_random,&s.drbg);
    mbedtls_ssl_conf_authmode(&s.conf,MBEDTLS_SSL_VERIFY_OPTIONAL);
    mbedtls_ssl_conf_verify(&s.conf,acceptSelfSigned,nullptr);
    mbedtls_ssl_conf_ca_chain(&s.conf,&s.cert,nullptr);
    if(int r=mbedtls_ssl_conf_own_cert(&s.conf,&s.cert,&s.key))return fail("own cert",r);
    mbedtls_ssl_conf_handshake_timeout(&s.conf,1000,16000);
#if defined(MBEDTLS_SSL_DTLS_HELLO_VERIFY) && defined(MBEDTLS_SSL_SRV_C)
    if(!client)mbedtls_ssl_conf_dtls_cookies(&s.conf,nullptr,nullptr,nullptr);
#endif
#if defined(MBEDTLS_SSL_DTLS_SRTP)
    static const mbedtls_ssl_srtp_profile profiles[]={MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80,MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_32,MBEDTLS_TLS_SRTP_UNSET};
    mbedtls_ssl_conf_dtls_srtp_protection_profiles(&s.conf,profiles);
    mbedtls_ssl_conf_srtp_mki_value_supported(&s.conf,MBEDTLS_SSL_DTLS_SRTP_MKI_UNSUPPORTED);
#endif
    if(int r=mbedtls_ssl_setup(&s.ssl,&s.conf))return fail("setup",r);
    mbedtls_ssl_set_bio(&s.ssl,&s,Impl::send,Impl::receive,nullptr);
    mbedtls_ssl_set_export_keys_cb(&s.ssl,Impl::exportKeys,&s);
    mbedtls_ssl_set_timer_cb(&s.ssl,&s,Impl::setTimer,Impl::getTimer);
    mbedtls_ssl_set_mtu(&s.ssl,1200);
    s.current=State::handshake;return true;
}
void Endpoint::input(const std::uint8_t* data,std::size_t size) {if(size&&impl->inbox.size()<256)impl->inbox.emplace_back(data,data+size);}
State Endpoint::step(std::uint64_t nowMs,std::vector<Bytes>& out) {
    auto& s=*impl;s.now=nowMs;
    if(s.current!=State::handshake)return s.current;
    s.outbox=&out;
    for(int guard=0;guard<64;++guard) {
        const int r=mbedtls_ssl_handshake(&s.ssl);
        if(!r) {
            if(s.pinned) {
                const auto* peer=mbedtls_ssl_get_peer_cert(&s.ssl);
                const auto actual=peer?normalizeFingerprint(hexFingerprint(peer->raw.p,peer->raw.len)):std::string();
                if(s.pin.empty()||actual!=s.pin) {
                    // Wrong seat certificate: no application data, no keying material.
                    mbedtls_ssl_send_alert_message(&s.ssl,MBEDTLS_SSL_ALERT_LEVEL_FATAL,MBEDTLS_SSL_ALERT_MSG_BAD_CERT);
                    std::memset(s.material,0,sizeof(s.material));s.haveMaterial=false;
                    s.current=State::failed;s.error=errorPeerFingerprint;break;
                }
            }
            s.current=State::connected;break;
        }
        if(r==MBEDTLS_ERR_SSL_WANT_READ||r==MBEDTLS_ERR_SSL_WANT_WRITE){if(s.inbox.empty())break;continue;}
        s.current=State::failed;s.error=r;break;
    }
    s.outbox=nullptr;return s.current;
}
void Endpoint::expectPeer(const std::string& fingerprint) {impl->pinned=true;impl->pin=normalizeFingerprint(fingerprint);}
State Endpoint::state() const {return impl->current;}
int Endpoint::lastError() const {return impl->error;}
unsigned Endpoint::records() const {return impl->sent;}
std::string Endpoint::peerFingerprint() const {
    const auto* peer=impl->current==State::connected?mbedtls_ssl_get_peer_cert(&impl->ssl):nullptr;
    return peer?hexFingerprint(peer->raw.p,peer->raw.len):std::string();
}
std::string Endpoint::cipher() const {
    if(impl->current!=State::connected)return {};
    const char* name=mbedtls_ssl_get_ciphersuite(&impl->ssl);return name?name:"";
}
bool Endpoint::srtpMaterial(std::uint8_t (&out)[60]) const {
    if(impl->current!=State::connected||!impl->haveMaterial)return false;
    std::memcpy(out,impl->material,60);return true;
}
unsigned Endpoint::srtpTagLength() const {
#if defined(MBEDTLS_SSL_DTLS_SRTP)
    if(impl->current!=State::connected)return 0;
    mbedtls_dtls_srtp_info info;mbedtls_ssl_get_dtls_srtp_negotiation_result(&impl->ssl,&info);
    switch(info.MBEDTLS_PRIVATE(chosen_dtls_srtp_profile)) {
    case MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80:return 10;
    case MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_32:return 4;
    default:return 0;
    }
#else
    return 0;
#endif
}
std::string Endpoint::srtpProfile() const {
#if defined(MBEDTLS_SSL_DTLS_SRTP)
    if(impl->current!=State::connected)return {};
    mbedtls_dtls_srtp_info info;mbedtls_ssl_get_dtls_srtp_negotiation_result(&impl->ssl,&info);
    switch(info.MBEDTLS_PRIVATE(chosen_dtls_srtp_profile)) {
    case MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80:return "SRTP_AES128_CM_HMAC_SHA1_80";
    case MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_32:return "SRTP_AES128_CM_HMAC_SHA1_32";
    case MBEDTLS_TLS_SRTP_UNSET:return "none";
    default:return "other";
    }
#else
    return "unsupported";
#endif
}
bool Endpoint::write(const std::uint8_t* data,std::size_t size,std::vector<Bytes>& out) {
    auto& s=*impl;if(s.current!=State::connected)return false;
    s.outbox=&out;const int r=mbedtls_ssl_write(&s.ssl,data,size);s.outbox=nullptr;
    return r==static_cast<int>(size);
}
long Endpoint::read(std::uint8_t* data,std::size_t size,std::vector<Bytes>& out) {
    auto& s=*impl;if(s.current!=State::connected)return -1;
    s.outbox=&out;const int r=mbedtls_ssl_read(&s.ssl,data,size);s.outbox=nullptr;
    if(r>0)return r;
    if(!r||r==MBEDTLS_ERR_SSL_WANT_READ||r==MBEDTLS_ERR_SSL_WANT_WRITE)return 0; // 0: transport EOF, which this BIO never reports
    // close_notify, a fatal alert or any other error (mbedtls: the context is unusable).
    s.error=r;s.current=State::failed;return -1;
}
void Endpoint::close(std::vector<Bytes>& out) {
    auto& s=*impl;if(s.current!=State::connected)return;
    s.outbox=&out;mbedtls_ssl_close_notify(&s.ssl);s.outbox=nullptr;
    s.current=State::failed;
}
std::string normalizeFingerprint(const std::string& text) {
    auto value=text;
    if(const auto space=value.find(' ');space!=std::string::npos)value=value.substr(space+1);
    std::string out;
    for(const char c:value) {
        if(c>='0'&&c<='9')out+=c;
        else if(c>='a'&&c<='f')out+=static_cast<char>(c-'a'+'A');
        else if(c>='A'&&c<='F')out+=c;
    }
    return out;
}
}
