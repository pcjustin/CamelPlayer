// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Pictures.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <stdexcept>
#include <utility>

#include "Common/platform/Threads.h"

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

namespace camel::platform {

using Microsoft::WRL::ComPtr;

namespace {

void check(HRESULT result) {
    if (FAILED(result)) throw std::runtime_error("artwork image operation failed");
}

void encodeJpeg(IWICImagingFactory* factory, IWICBitmapSource* source, IStream* output) {
    ComPtr<IWICFormatConverter> converter;
    check(factory->CreateFormatConverter(&converter));
    check(converter->Initialize(source, GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone, nullptr, 0,
                                WICBitmapPaletteTypeCustom));
    ComPtr<IWICBitmapEncoder> encoder;
    check(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder));
    check(encoder->Initialize(output, WICBitmapEncoderNoCache));
    ComPtr<IWICBitmapFrameEncode> frame;
    check(encoder->CreateNewFrame(&frame, nullptr));
    check(frame->Initialize(nullptr));
    check(frame->WriteSource(converter.Get(), nullptr));
    check(frame->Commit());
    check(encoder->Commit());
}

std::vector<uint8_t> contentsOf(IStream* memory) {
    STATSTG stat{};
    check(memory->Stat(&stat, STATFLAG_NONAME));
    std::vector<uint8_t> bytes(size_t(stat.cbSize.QuadPart));
    check(memory->Seek({}, STREAM_SEEK_SET, nullptr));
    ULONG read = 0;
    check(memory->Read(bytes.data(), ULONG(bytes.size()), &read));
    bytes.resize(read);
    return bytes;
}

} // namespace

struct Picture::State {
    State() { check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))); }

    void copyPixels(PictureSize size, const WICPixelFormatGUID& format, unsigned bytesPerPixel, const uint8_t* pixels) {
        const UINT stride = size.width * bytesPerPixel;
        ComPtr<IWICBitmap> bitmap;
        check(factory->CreateBitmapFromMemory(size.width, size.height, format, stride, stride * size.height,
                                              const_cast<uint8_t*>(pixels), &bitmap));
        source = bitmap;
    }

    SystemComponents components;
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapSource> source;
};

Picture::Picture(std::unique_ptr<State> state) : state_(std::move(state)) {}

Picture::~Picture() = default;

std::unique_ptr<Picture> Picture::ofFileBytes(const std::vector<uint8_t>& bytesThatOutliveIt) {
    auto state = std::make_unique<State>();
    ComPtr<IWICStream> input;
    check(state->factory->CreateStream(&input));
    check(input->InitializeFromMemory(const_cast<uint8_t*>(bytesThatOutliveIt.data()), DWORD(bytesThatOutliveIt.size())));
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(state->factory->CreateDecoderFromStream(input.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)))
        return nullptr;
    ComPtr<IWICBitmapFrameDecode> frame;
    check(decoder->GetFrame(0, &frame));
    state->source = frame;
    return std::unique_ptr<Picture>(new Picture(std::move(state)));
}

std::unique_ptr<Picture> Picture::ofBgraPixels(PictureSize size, const uint8_t* pixels) {
    auto state = std::make_unique<State>();
    state->copyPixels(size, GUID_WICPixelFormat32bppBGRA, 4, pixels);
    return std::unique_ptr<Picture>(new Picture(std::move(state)));
}

std::unique_ptr<Picture> Picture::ofBgrPixels(PictureSize size, const uint8_t* pixels) {
    auto state = std::make_unique<State>();
    state->copyPixels(size, GUID_WICPixelFormat24bppBGR, 3, pixels);
    return std::unique_ptr<Picture>(new Picture(std::move(state)));
}

PictureSize Picture::size() const {
    UINT width = 0, height = 0;
    check(state_->source->GetSize(&width, &height));
    return {width, height};
}

std::vector<uint8_t> Picture::jpegScaledTo(PictureSize size, const std::optional<PictureArea>& cutTo) const {
    ComPtr<IWICBitmapSource> shown = state_->source;
    if (cutTo) {
        const WICRect area{INT(cutTo->left), INT(cutTo->top), INT(cutTo->size.width), INT(cutTo->size.height)};
        ComPtr<IWICBitmapClipper> clipper;
        check(state_->factory->CreateBitmapClipper(&clipper));
        check(clipper->Initialize(shown.Get(), &area));
        shown = clipper;
    }
    ComPtr<IWICBitmapScaler> scaler;
    check(state_->factory->CreateBitmapScaler(&scaler));
    check(scaler->Initialize(shown.Get(), size.width, size.height, WICBitmapInterpolationModeFant));
    ComPtr<IStream> memory;
    check(CreateStreamOnHGlobal(nullptr, TRUE, &memory));
    encodeJpeg(state_->factory.Get(), scaler.Get(), memory.Get());
    return contentsOf(memory.Get());
}

} // namespace camel::platform
