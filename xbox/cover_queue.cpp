// SPDX-License-Identifier: GPL-3.0-or-later
#include "covers.hpp"
#include "platform.h"
#include "diagnostics.hpp"
#include <algorithm>
#include <utility>
#ifdef _WIN32
#include <winrt/base.h>
#endif

Covers::Covers(Fetch fetch):fetch_(std::move(fetch)) {
    try {
        for(auto& w:workers_)w.thread=std::thread([this,&w]{run(w);});
    } catch(...) {
        stop(); // a partially started array cannot destroy joinable threads
        throw;
    }
}
Covers::~Covers(){stop();}
void Covers::stop() noexcept {
    {std::lock_guard guard(lock_);quit_=true;for(auto& w:workers_)w.http.cancelled=true;}
    wake_.notify_all();
    for(auto& w:workers_)if(w.thread.joinable())w.thread.join();
}
void Covers::want(std::vector<std::string> urls) {
    {
        std::lock_guard guard(lock_);
        const auto obsolete=[&](const auto& url){return std::find(urls.begin(),urls.end(),url)==urls.end();};
        std::erase_if(ready_,[&](const Cover& c){return obsolete(c.url);});
        std::erase_if(attempts_,[&](const auto& pair){return obsolete(pair.first);});
        for(auto& w:workers_)if(!w.url.empty()&&obsolete(w.url))w.http.cancelled=true;
        std::erase_if(urls,[&](const std::string& url) {
            const auto a=attempts_.find(url);
            return url.empty()||(a!=attempts_.end()&&a->second.failed)||
                   std::any_of(ready_.begin(),ready_.end(),[&](const Cover& c){return c.url==url;});
        });
        wanted_=std::move(urls);
    }
    wake_.notify_all();
}
bool Covers::take(Cover& cover) {
    std::lock_guard guard(lock_);
    if(ready_.empty())return false;
    cover=std::move(ready_.front());ready_.pop_front();wake_.notify_one();return true;
}
void Covers::run(Worker& self) {
    diagnostics::phase="art queue";
#ifdef _WIN32
    try {winrt::init_apartment();}
    catch(const winrt::hresult_error&){opennow_media_note("ART image service unavailable");return;}
    struct Apartment {~Apartment(){winrt::uninit_apartment();}} apartment;
#endif
    std::unique_lock guard(lock_);
    while(!quit_) {
        // Reserve space before starting a decode. Even a stalled UI can never accumulate a page of bitmaps.
        const auto busy=std::count_if(workers_.begin(),workers_.end(),[](const Worker& w){return !w.url.empty();});
        if(ready_.size()+busy>=capacity){wake_.wait(guard);continue;}
        const auto now=Clock::now();auto retry=Clock::time_point::max();const std::string* next=nullptr;
        for(const auto& url:wanted_) {
            if(std::any_of(workers_.begin(),workers_.end(),[&](const Worker& w){return w.url==url;}))continue;
            const auto a=attempts_.find(url);
            if(a!=attempts_.end()&&a->second.next>now){retry=std::min(retry,a->second.next);continue;}
            next=&url;break;
        }
        if(!next) {
            if(retry==Clock::time_point::max())wake_.wait(guard);else wake_.wait_until(guard,retry);
            continue;
        }
        Cover cover;cover.url=self.url=*next;self.http.cancelled=false;
        guard.unlock();
        Result result=Result::failed;
        try {result=fetch_(cover,self.http);}
        catch(...) {opennow_media_note("ART worker could not load an image");}
        diagnostics::phase="art queue";
        guard.lock();
        const auto url=std::exchange(self.url,{});
        // Cancellation may arrive after the last HTTP callback, even during a successful decode.
        if(self.http.cancelled||quit_){wake_.notify_all();continue;}
        if(result==Result::ready)ready_.push_back(std::move(cover));
        else {
            auto& a=attempts_[url];
            if(result==Result::retry&&++a.count<3){a.next=Clock::now()+std::chrono::milliseconds(500*a.count*a.count);continue;}
            a.failed=true;
            if(!warned_){warned_=true;opennow_media_note("ART cover unavailable, using title tiles");}
        }
        std::erase(wanted_,url);
    }
}
