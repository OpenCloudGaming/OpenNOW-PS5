// SPDX-License-Identifier: GPL-3.0-or-later
// Fixed socket operation names and libcurl errors only. Never headers or bodies.
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../app_storage.h"
extern int sceKernelOpen(const char*,int,unsigned);
extern int64_t sceKernelWrite(int,const void*,size_t);
extern int sceKernelClose(int);
static unsigned entries;
void opennow_network_note(const char* message) {
    if (__atomic_fetch_add(&entries,1,__ATOMIC_RELAXED)>=64) return;
    int fd=sceKernelOpen(opennow_storage_file("network.log"),O_WRONLY|O_CREAT|O_APPEND,0644);
    if (fd<0) return;
    size_t size=strnlen(message,384);
    sceKernelWrite(fd,message,size);sceKernelWrite(fd,"\n",1);sceKernelClose(fd);
}
void opennow_network_result(const char* operation,int result,int error) {
    char line[128];snprintf(line,sizeof(line),"%s result=%d errno=%d",operation,result,error);
    opennow_network_note(line);
}

void opennow_classic_note(const char* message);
// Classic stream attempt: decoder notes are mirrored into classic-probe.log ("MEDIA ..."),
// with their own budget, so the stream log alone explains a decoder failure.
static int media_mirror;
static unsigned media_mirrored;
void opennow_media_mirror_classic(int enabled) {__atomic_store_n(&media_mirror,enabled,__ATOMIC_RELAXED);}

// Whitelisted media counters/SDP codec lines only, never ICE credentials or payloads.
void opennow_media_note(const char* message) {
    static unsigned count;
    if (message&&__atomic_load_n(&media_mirror,__ATOMIC_RELAXED)&&__atomic_fetch_add(&media_mirrored,1,__ATOMIC_RELAXED)<80) {
        char line[400];snprintf(line,sizeof(line),"MEDIA %.390s",message);opennow_classic_note(line);
    }
    if (__atomic_fetch_add(&count,1,__ATOMIC_RELAXED)>=160) return;
    int fd=sceKernelOpen(opennow_storage_file("media.log"),O_WRONLY|O_CREAT|O_APPEND,0644);
    if(fd<0)return;
    sceKernelWrite(fd,message,strnlen(message,384));sceKernelWrite(fd,"\n",1);sceKernelClose(fd);
}

// Opt-in classic probe: granted profile, status codes and server connection descriptors only.
// Never session IDs, tokens, request bodies or query strings (classic_probe.cpp filters them).
// Detail lines share a 600-line budget; "CLASSIC-PROBE" stage/result/release lines have their
// own 200-line budget so a verbose SDP or packet dump can never hide how the run ended.
void opennow_classic_note(const char* message) {
    static unsigned count,priority;
    if(!message)return;
    if(!strncmp(message,"CLASSIC-PROBE",13)){if(__atomic_fetch_add(&priority,1,__ATOMIC_RELAXED)>=200)return;}
    else if(__atomic_fetch_add(&count,1,__ATOMIC_RELAXED)>=600) return;
    int fd=sceKernelOpen(opennow_storage_file("classic-probe.log"),O_WRONLY|O_CREAT|O_APPEND,0644);
    if(fd<0)return;
    sceKernelWrite(fd,message,strnlen(message,512));sceKernelWrite(fd,"\n",1);sceKernelClose(fd);
}

// SPS contains codec configuration, dimensions and color metadata only.
// Store the first bounded HEVC SPS, never VCL/game pictures or audio.
void opennow_hevc_sps_note(const uint8_t* nal,size_t size) {
 if(!nal||size<5||size>2048||((nal[0]>>1)&63)!=33)return;
 int fd=sceKernelOpen(opennow_storage_file("video-sps.bin"),O_WRONLY|O_CREAT|O_TRUNC,0644);
 if(fd<0)return;sceKernelWrite(fd,nal,size);sceKernelClose(fd);
}
