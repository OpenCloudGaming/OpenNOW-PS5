// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "account_file.hpp"
#include <cstdio>
#include <cstring>

namespace opennow::storeChoices {
// Store the user picked on a game's detail page, by game title, kept across launches.
// File: "ONSC1\n" then one "store\ttitle\n" line per game, oldest first.
struct Choice { char title[160]; char store[48]; };
struct Choices {
    static constexpr unsigned capacity=128;
    Choice items[capacity]{};
    unsigned count=0;
    const char* find(const char* title) const noexcept {
        for(unsigned i=0;i<count;++i)if(!std::strcmp(items[i].title,title))return items[i].store;
        return nullptr;
    }
    // Records title -> store as the most recent choice; false when nothing changed.
    bool remember(const char* title,const char* store) noexcept {
        if(!*title||!*store||std::strlen(title)>=sizeof(Choice::title)||std::strlen(store)>=sizeof(Choice::store))return false;
        if(std::strchr(title,'\t')||std::strchr(title,'\n')||std::strchr(store,'\t')||std::strchr(store,'\n'))return false;
        unsigned at=count;
        for(unsigned i=0;i<count;++i)if(!std::strcmp(items[i].title,title))at=i;
        if(at<count&&!std::strcmp(items[at].store,store))return false;
        if(at==count&&count==capacity)at=0; // forget the oldest choice
        else if(at==count)++count;
        for(unsigned i=at;i+1<count;++i)items[i]=items[i+1];
        std::snprintf(items[count-1].title,sizeof(Choice::title),"%s",title);
        std::snprintf(items[count-1].store,sizeof(Choice::store),"%s",store);
        return true;
    }
};
inline bool load(const char* path,Choices& out) noexcept {
    out=Choices{};
    const int fd=accountFile::open(path,O_RDONLY|O_NOFOLLOW);
    if(fd<0)return false;
    static char text[Choices::capacity*(sizeof(Choice::title)+sizeof(Choice::store))+8];
    std::size_t size=0;
    for(;;) {
        const auto n=accountFile::read(fd,text+size,sizeof(text)-1-size);
        if(n<0&&errno==EINTR)continue;
        if(n<=0)break;
        size+=static_cast<std::size_t>(n);
        if(size==sizeof(text)-1)break;
    }
    accountFile::close(fd);
    text[size]=0;
    if(std::strncmp(text,"ONSC1\n",6))return false;
    for(char* line=text+6;*line;) {
        char* end=std::strchr(line,'\n');
        if(!end)break; // a truncated last line is dropped
        *end=0;
        if(char* tab=std::strchr(line,'\t')){*tab=0;out.remember(tab+1,line);}
        line=end+1;
    }
    return true;
}
inline int save(const char* path,const Choices& choices) noexcept {
    static char text[Choices::capacity*(sizeof(Choice::title)+sizeof(Choice::store))+8];
    std::size_t size=std::snprintf(text,sizeof(text),"ONSC1\n");
    for(unsigned i=0;i<choices.count;++i)
        size+=std::snprintf(text+size,sizeof(text)-size,"%s\t%s\n",choices.items[i].store,choices.items[i].title);
    char temporary[1024];
    if(std::snprintf(temporary,sizeof(temporary),"%s.tmp",path)>=static_cast<int>(sizeof(temporary)))return ENAMETOOLONG;
    const int fd=accountFile::open(temporary,O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW,0600);
    if(fd<0)return errno;
    int error=0;
    for(std::size_t offset=0;!error&&offset<size;) {
        const auto n=accountFile::write(fd,text+offset,size-offset);
        if(n<0&&errno==EINTR)continue;
        if(n<=0)error=n<0?errno:EIO;
        else offset+=static_cast<std::size_t>(n);
    }
    if(!error&&accountFile::sync(fd)!=0)error=errno;
    if(accountFile::close(fd)!=0&&!error)error=errno;
    if(!error&&accountFile::rename(temporary,path)!=0)error=errno;
    if(error)accountFile::remove(temporary);
    return error;
}
}
