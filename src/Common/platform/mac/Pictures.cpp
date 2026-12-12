// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Pictures.h"

#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>

#include <stdexcept>
#include <utility>

namespace camel::platform {

namespace {

// What WIC writes when no quality is asked for.
constexpr double kJpegQuality = 0.9;

template <typename Ref>
struct Owned {
    explicit Owned(Ref ref) : ref(ref) {
        if (!ref) throw std::runtime_error("artwork image operation failed");
    }
    ~Owned() { CFRelease(ref); }
    Owned(const Owned&) = delete;
    Owned& operator=(const Owned&) = delete;
    Ref ref;
};

// Alpha is dropped rather than used, as WIC's conversion to 24-bit BGR does.
CGImageRef imageOfPixels(PictureSize size, const uint8_t* pixels, size_t bytesPerPixel, CGBitmapInfo layout) {
    const Owned data(CFDataCreate(nullptr, pixels, CFIndex(size_t(size.width) * size.height * bytesPerPixel)));
    const Owned provider(CGDataProviderCreateWithCFData(data.ref));
    const Owned space(CGColorSpaceCreateWithName(kCGColorSpaceSRGB));
    return CGImageCreate(size.width, size.height, 8, bytesPerPixel * 8, size.width * bytesPerPixel, space.ref, layout,
                         provider.ref, nullptr, false, kCGRenderingIntentDefault);
}

} // namespace

struct Picture::State {
    explicit State(CGImageRef image) : image(image) {}
    Owned<CGImageRef> image;
};

Picture::Picture(std::unique_ptr<State> state) : state_(std::move(state)) {}

Picture::~Picture() = default;

std::unique_ptr<Picture> Picture::ofFileBytes(const std::vector<uint8_t>& bytesThatOutliveIt) {
    const Owned data(
        CFDataCreateWithBytesNoCopy(nullptr, bytesThatOutliveIt.data(), CFIndex(bytesThatOutliveIt.size()), kCFAllocatorNull));
    const CGImageSourceRef source = CGImageSourceCreateWithData(data.ref, nullptr);
    if (!source) return nullptr;
    const CGImageRef image = CGImageSourceGetType(source) ? CGImageSourceCreateImageAtIndex(source, 0, nullptr) : nullptr;
    CFRelease(source);
    if (!image) return nullptr;
    return std::unique_ptr<Picture>(new Picture(std::make_unique<State>(image)));
}

std::unique_ptr<Picture> Picture::ofBgraPixels(PictureSize size, const uint8_t* pixels) {
    const auto layout = CGBitmapInfo(kCGBitmapByteOrder32Little) | CGBitmapInfo(kCGImageAlphaNoneSkipFirst);
    return std::unique_ptr<Picture>(new Picture(std::make_unique<State>(imageOfPixels(size, pixels, 4, layout))));
}

std::unique_ptr<Picture> Picture::ofBgrPixels(PictureSize size, const uint8_t* pixels) {
    std::vector<uint8_t> rgb(size_t(size.width) * size.height * 3);
    for (size_t i = 0; i < rgb.size(); i += 3) {
        rgb[i] = pixels[i + 2];
        rgb[i + 1] = pixels[i + 1];
        rgb[i + 2] = pixels[i];
    }
    const auto layout = CGBitmapInfo(kCGBitmapByteOrderDefault) | CGBitmapInfo(kCGImageAlphaNone);
    return std::unique_ptr<Picture>(new Picture(std::make_unique<State>(imageOfPixels(size, rgb.data(), 3, layout))));
}

PictureSize Picture::size() const {
    return {unsigned(CGImageGetWidth(state_->image.ref)), unsigned(CGImageGetHeight(state_->image.ref))};
}

std::vector<uint8_t> Picture::jpegScaledTo(PictureSize size, const std::optional<PictureArea>& cutTo) const {
    CGImageRef shown = state_->image.ref;
    std::optional<Owned<CGImageRef>> cut;
    if (cutTo) {
        const CGRect area = CGRectMake(cutTo->left, cutTo->top, cutTo->size.width, cutTo->size.height);
        shown = cut.emplace(CGImageCreateWithImageInRect(shown, area)).ref;
    }
    // Colors are kept as they are, in the picture's own space, as WIC keeps them.
    const CGColorSpaceRef own = CGImageGetColorSpace(shown);
    const Owned sRgb(CGColorSpaceCreateWithName(kCGColorSpaceSRGB));
    const CGColorSpaceRef space = own && CGColorSpaceGetModel(own) == kCGColorSpaceModelRGB ? own : sRgb.ref;
    const Owned context(CGBitmapContextCreate(nullptr, size.width, size.height, 8, 0, space,
                                              CGBitmapInfo(kCGImageAlphaNoneSkipLast)));
    CGContextSetInterpolationQuality(context.ref, kCGInterpolationHigh);
    CGContextDrawImage(context.ref, CGRectMake(0, 0, size.width, size.height), shown);
    const Owned scaled(CGBitmapContextCreateImage(context.ref));
    const Owned bytes(CFDataCreateMutable(nullptr, 0));
    const Owned destination(CGImageDestinationCreateWithData(bytes.ref, CFSTR("public.jpeg"), 1, nullptr));
    const double quality = kJpegQuality;
    const Owned qualityNumber(CFNumberCreate(nullptr, kCFNumberDoubleType, &quality));
    const void* keys[] = {kCGImageDestinationLossyCompressionQuality};
    const void* values[] = {qualityNumber.ref};
    const Owned properties(
        CFDictionaryCreate(nullptr, keys, values, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
    CGImageDestinationAddImage(destination.ref, scaled.ref, properties.ref);
    if (!CGImageDestinationFinalize(destination.ref)) throw std::runtime_error("artwork image operation failed");
    const auto* begin = CFDataGetBytePtr(bytes.ref);
    return {begin, begin + CFDataGetLength(bytes.ref)};
}

} // namespace camel::platform
