// SPDX-License-Identifier: GPL-3.0-or-later
#include "covers.hpp"
#include "cloud.hpp"
#include "platform.h"
#include "diagnostics.hpp"
#include <algorithm>
#include <exception>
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
    if(response.error||response.status!=200||!response.body||!response.length)return false;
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

Covers::Result fetchImage(Cover& cover,opennow::Http& http) {
    if(!opennow::artworkUrl(cover.url.c_str()))return Covers::Result::failed;
    for(const auto& address:{resized(cover.url),cover.url}) {
        diagnostics::phase="art download";
        const auto response=opennow::Http::request(&http,"GET",address.c_str(),nullptr,nullptr,nullptr);
        if(http.cancelled)break;
        if(response.error||response.status>=500||response.status==429)return Covers::Result::retry;
        diagnostics::phase="art decode";
        try {if(decode(cover,response))return Covers::Result::ready;}
        catch(const winrt::hresult_error&) {} // try the original if the thumbnail cannot be decoded
        catch(const std::exception&) {}
    }
    return Covers::Result::failed;
}
}
Covers::Covers():Covers(fetchImage) {}
