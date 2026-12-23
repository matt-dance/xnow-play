// SPDX-License-Identifier: GPL-3.0-or-later
#include "covers.hpp"
#include "cloud.hpp"
#include "platform.h"
#include <algorithm>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Storage.Streams.h>

namespace {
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
    // Keep crisp detail for portrait covers (480x640) and widescreen hero backdrops (960x540).
    const float maxW=w>h?960.f:480.f,maxH=w>h?540.f:640.f;
    const float scale=std::min({1.f,maxW/w,maxH/h});
    cover.width=std::max(1u,static_cast<unsigned>(w*scale));
    cover.height=std::max(1u,static_cast<unsigned>(h*scale));
    BitmapTransform transform;
    transform.ScaledWidth(cover.width);transform.ScaledHeight(cover.height);
    auto pixels=decoder.GetPixelDataAsync(BitmapPixelFormat::Bgra8,BitmapAlphaMode::Premultiplied,
        transform,ExifOrientationMode::IgnoreExifOrientation,ColorManagementMode::DoNotColorManage).get().DetachPixelData();
    if(pixels.size()!=cover.width*cover.height*4)return false;
    cover.pixels.assign(pixels.begin(),pixels.end());
    return true;
}
}

Covers::Covers():thread_([this]{run();}) {}
Covers::~Covers() {
    {std::lock_guard guard(lock_);quit_=true;http_.cancelled=true;}
    wake_.notify_one();thread_.join();
}
void Covers::request(std::deque<std::string> urls) {
    {std::lock_guard guard(lock_);http_.cancelled=true;pending_=std::move(urls);ready_.clear();}
    wake_.notify_one();
}
bool Covers::take(Cover& cover) {
    std::lock_guard guard(lock_);
    if(ready_.empty())return false;
    cover=std::move(ready_.front());ready_.pop_front();return true;
}
void Covers::run() {
    try {winrt::init_apartment();}
    catch(const winrt::hresult_error&){opennow_media_note("ART image service unavailable");return;}
    bool warned=false;
    for(;;) {
        Cover cover;
        {
            std::unique_lock guard(lock_);
            wake_.wait(guard,[this]{return quit_||!pending_.empty();});
            if(quit_)break;
            cover.url=std::move(pending_.front());pending_.pop_front();
            http_.cancelled=false;
        }
        if(!opennow::artworkUrl(cover.url.c_str()))continue;
        const auto response=opennow::Http::request(&http_,"GET",cover.url.c_str(),nullptr,nullptr,nullptr);
        bool ok=false;
        try {if(!http_.cancelled)ok=decode(cover,response);}
        catch(const winrt::hresult_error&) {} // unsupported image, keep the title tile
        catch(const std::bad_alloc&) {}
        std::lock_guard guard(lock_);
        if(http_.cancelled)continue;
        if(ok)ready_.push_back(std::move(cover));
        else if(!warned){warned=true;opennow_media_note("ART cover unavailable, using title tiles");}
    }
    winrt::uninit_apartment();
}
