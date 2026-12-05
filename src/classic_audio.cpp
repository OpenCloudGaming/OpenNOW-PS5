// SPDX-License-Identifier: GPL-3.0-or-later
// See classic_audio.hpp (RFC 3711 3.3, 4.1.1, 4.2, 4.3; RFC 5764 4.2).
#include "classic_audio.hpp"
#include <mbedtls/aes.h>
#include <mbedtls/md.h>
#include <algorithm>
#include <cstring>
namespace opennow::classic::audio {
namespace {
// AES in counter mode from a 16-byte IV whose last two bytes are the block counter.
void ctr(const std::uint8_t* key,const std::uint8_t (&iv)[16],std::uint8_t* data,std::size_t size) {
    mbedtls_aes_context aes;mbedtls_aes_init(&aes);mbedtls_aes_setkey_enc(&aes,key,128);
    std::uint8_t counter[16];std::memcpy(counter,iv,16);
    for(std::size_t at=0;at<size;at+=16) {
        std::uint8_t block[16];mbedtls_aes_crypt_ecb(&aes,MBEDTLS_AES_ENCRYPT,counter,block);
        for(std::size_t i=0;i<16&&at+i<size;++i)data[at+i]^=block[i];
        if(!++counter[15])++counter[14];
    }
    mbedtls_aes_free(&aes);
}
bool hmac(const CmKeys& keys,const std::uint8_t* data,std::size_t size,std::uint32_t roc,std::uint8_t (&tag)[20]) {
    const auto* info=mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);if(!info)return false;
    mbedtls_md_context_t md;mbedtls_md_init(&md);
    const std::uint8_t r[4]={static_cast<std::uint8_t>(roc>>24),static_cast<std::uint8_t>(roc>>16),static_cast<std::uint8_t>(roc>>8),static_cast<std::uint8_t>(roc)};
    const bool ok=mbedtls_md_setup(&md,info,1)==0&&mbedtls_md_hmac_starts(&md,keys.auth,20)==0&&mbedtls_md_hmac_update(&md,data,size)==0&&
                  mbedtls_md_hmac_update(&md,r,4)==0&&mbedtls_md_hmac_finish(&md,tag)==0;
    mbedtls_md_free(&md);return ok;
}
bool split(const std::uint8_t (&material)[60],bool client,bool receive,unsigned tagLength,CmKeys& out) {
    // Client key, server key, client salt, server salt; the receive half is the peer's.
    const bool server=client==receive;
    std::uint8_t key[16],salt[14];
    std::memcpy(key,material+(server?16:0),16);std::memcpy(salt,material+32+(server?14:0),14);
    const bool ok=deriveCm(key,salt,tagLength,out);
    std::memset(key,0,sizeof(key));std::memset(salt,0,sizeof(salt));return ok;
}
}
bool deriveCm(const std::uint8_t (&masterKey)[16],const std::uint8_t (&masterSalt)[14],unsigned tagLength,CmKeys& out) {
    if(tagLength!=10&&tagLength!=4)return false;
    auto derive=[&](std::uint8_t label,std::uint8_t* target,std::size_t size) {
        std::uint8_t iv[16]{};std::memcpy(iv,masterSalt,14);iv[7]^=label;
        std::memset(target,0,size);ctr(masterKey,iv,target,size);
    };
    derive(0,out.cipher,16);derive(1,out.auth,20);derive(2,out.salt,14);out.tagLength=tagLength;
    return true;
}
bool receiveKeys(const std::uint8_t (&material)[60],bool client,unsigned tagLength,CmKeys& out){return split(material,client,true,tagLength,out);}
bool sendKeys(const std::uint8_t (&material)[60],bool client,unsigned tagLength,CmKeys& out){return split(material,client,false,tagLength,out);}
void cmTransform(const CmKeys& keys,std::uint32_t ssrc,std::uint64_t index,std::uint8_t* data,std::size_t size) {
    std::uint8_t iv[16]{};std::memcpy(iv,keys.salt,14);
    for(int i=0;i<4;++i)iv[4+i]^=static_cast<std::uint8_t>(ssrc>>(8*(3-i)));
    for(int i=0;i<6;++i)iv[8+i]^=static_cast<std::uint8_t>(index>>(8*(5-i)));
    ctr(keys.cipher,iv,data,size);
}
bool CmReceiver::unprotect(const std::uint8_t* data,std::size_t size,media::Rtp& header,Bytes& payload) {
    if(size<12+keys_.tagLength)return false;
    const auto body=size-keys_.tagLength;
    if(!media::parseRtp(data,body,header)||header.payloadOffset>body)return false;
    // RFC 3711 3.3.1 index estimate from the highest index seen (one SSRC: the seat's).
    std::uint64_t index=header.sequence;
    if(highest_&&header.ssrc==ssrc_) {
        const std::uint64_t roc=*highest_>>16;const int delta=int(header.sequence)-int(*highest_&0xffff);
        std::uint64_t guessed=roc;
        if(delta<-32768)guessed=roc+1;else if(delta>32768){if(!roc)return false;guessed=roc-1;}
        index=guessed<<16|header.sequence;
        if(index==*highest_){++replayed;return false;}
    }
    std::uint8_t tag[20];
    if(!hmac(keys_,data,body,static_cast<std::uint32_t>(index>>16),tag))return false;
    std::uint8_t diff=0;for(unsigned i=0;i<keys_.tagLength;++i)diff|=static_cast<std::uint8_t>(tag[i]^data[body+i]);
    if(diff){++authFailed;return false;}
    payload.assign(data+header.payloadOffset,data+body);
    cmTransform(keys_,header.ssrc,index,payload.data(),payload.size());
    if(header.padding) {
        if(payload.empty()||payload.back()==0||payload.back()>payload.size())return false;
        payload.resize(payload.size()-payload.back());
    }
    if(!highest_||header.ssrc!=ssrc_){ssrc_=header.ssrc;highest_=index;}
    else highest_=std::max(*highest_,index);
    return true;
}
Bytes protect(const CmKeys& keys,const Bytes& rtpHeader,const Bytes& payload,std::uint32_t roc) {
    Bytes out=rtpHeader;Bytes body=payload;
    const std::uint32_t ssrc=static_cast<std::uint32_t>(rtpHeader[8])<<24|rtpHeader[9]<<16|rtpHeader[10]<<8|rtpHeader[11];
    const std::uint64_t index=static_cast<std::uint64_t>(roc)<<16|static_cast<std::uint16_t>(rtpHeader[2]<<8|rtpHeader[3]);
    cmTransform(keys,ssrc,index,body.data(),body.size());
    out.insert(out.end(),body.begin(),body.end());
    std::uint8_t tag[20];hmac(keys,out.data(),out.size(),roc,tag);
    out.insert(out.end(),tag,tag+keys.tagLength);
    return out;
}
}
