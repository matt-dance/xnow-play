// SPDX-License-Identifier: GPL-3.0-or-later
#include "covers.hpp"
#include "cloud.hpp"
#include "platform.h"
#include <algorithm>
#include <utility>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Storage.Streams.h>

namespace {
// NVIDIA's image server scales on request. The originals are up to 4K and over 1 MB each.
std::string resized(const std::string& url) {return url+(url.find("GAME_BOX_ART")!=url.npos?";f=jpg;w=480":";f=jpg;w=960");}
bool decode(Cover& cover,const opennow::Response& response) {
    using namespace winrt::Windows::Graphics::Imaging;
    using namespace winrt::Windows::Storage::Streams;
    if(response.error||response.status!=200||!response.length)return false;
    InMemoryRandomAccessStream stream;
    DataWriter writer(stream.GetOutputStreamAt(0));
    const auto* data=reinterpret_cast<const std::uint8_t*>(response.body);
    writer.WriteBytes(winrt::array_view<const std::uint8_t>(data,data+response.length));
    if(writer.StoreAsync().get()!=response.length)return false;
    writer.DetachStream();
    stream.Seek(0);
    auto decoder=BitmapDecoder::CreateAsync(stream).get();
    const auto w=decoder.PixelWidth(),h=decoder.PixelHeight();
    if(!w||!h||w>8192||h>8192||w*h>16000000)return false;
    // Sharp at 4K: covers up to 480x680, widescreen artwork up to 960x540.
    const float maxW=w>h?960.f:480.f,maxH=w>h?540.f:680.f;
    const float scale=std::min({1.f,maxW/w,maxH/h});
    cover.width=std::max(1u,static_cast<unsigned>(w*scale));
    cover.height=std::max(1u,static_cast<unsigned>(h*scale));
    BitmapTransform transform;
    transform.ScaledWidth(cover.width);transform.ScaledHeight(cover.height);
    transform.InterpolationMode(BitmapInterpolationMode::Fant); // the default picks single pixels
    auto pixels=decoder.GetPixelDataAsync(BitmapPixelFormat::Bgra8,BitmapAlphaMode::Premultiplied,
        transform,ExifOrientationMode::IgnoreExifOrientation,ColorManagementMode::DoNotColorManage).get().DetachPixelData();
    if(pixels.size()!=cover.width*cover.height*4)return false;
    cover.pixels.assign(pixels.begin(),pixels.end());
    return true;
}
}

Covers::Covers() {for(auto& w:workers_)w.thread=std::thread([this,&w]{run(w);});}
Covers::~Covers() {
    {std::lock_guard guard(lock_);quit_=true;for(auto& w:workers_)w.http.cancelled=true;}
    wake_.notify_all();
    for(auto& w:workers_)w.thread.join();
}
void Covers::want(std::vector<std::string> urls) {
    {
        std::lock_guard guard(lock_);
        if(urls.empty()){attempts_.clear();ready_.clear();}
        std::erase_if(urls,[&](const std::string& url) {
            const auto a=attempts_.find(url);
            return (a!=attempts_.end()&&a->second.failed)||std::any_of(ready_.begin(),ready_.end(),[&](const Cover& c){return c.url==url;});
        });
        wanted_=std::move(urls);
        for(auto& w:workers_)if(!w.url.empty()&&std::find(wanted_.begin(),wanted_.end(),w.url)==wanted_.end())w.http.cancelled=true;
    }
    wake_.notify_all();
}
bool Covers::take(Cover& cover) {
    std::lock_guard guard(lock_);
    if(ready_.empty())return false;
    cover=std::move(ready_.front());ready_.pop_front();return true;
}
void Covers::run(Worker& self) {
    try {winrt::init_apartment();}
    catch(const winrt::hresult_error&){opennow_media_note("ART image service unavailable");return;}
    std::unique_lock guard(lock_);
    while(!quit_) {
        // The first one wanted that no other worker has and that is not waiting to be tried again.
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
        bool ok=false,again=false;
        if(opennow::artworkUrl(cover.url.c_str())) {
            for(const auto& address:{resized(cover.url),cover.url}) {
                const auto response=opennow::Http::request(&self.http,"GET",address.c_str(),nullptr,nullptr,nullptr);
                again=response.error||response.status>=500||response.status==429;
                try {if(!self.http.cancelled)ok=decode(cover,response);}
                catch(const winrt::hresult_error&) {} // unsupported image, keep the title tile
                catch(const std::bad_alloc&) {}
                if(ok||again||self.http.cancelled)break; // otherwise try the original
            }
        }
        guard.lock();
        const auto url=std::exchange(self.url,{});
        if(!ok&&self.http.cancelled){wake_.notify_all();continue;} // it may have become wanted again meanwhile
        if(ok)ready_.push_back(std::move(cover));
        else {
            auto& a=attempts_[url];
            if(again&&++a.count<3){a.next=Clock::now()+std::chrono::milliseconds(500*a.count*a.count);continue;}
            a.failed=true;
            if(!warned_){warned_=true;opennow_media_note("ART cover unavailable, using title tiles");}
        }
        std::erase(wanted_,url);
    }
    guard.unlock();
    winrt::uninit_apartment();
}
