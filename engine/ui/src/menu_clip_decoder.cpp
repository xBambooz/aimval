#include "menu_clip_decoder.hpp"

#include "av/core/log.hpp"

#include <codecapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>
#include <wrl/client.h>

#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <format>
#include <mutex>

namespace av {
namespace {

using Microsoft::WRL::ComPtr;
using MediaTime = std::chrono::duration<LONGLONG, std::ratio<1, 10'000'000>>;
using Clock = std::chrono::steady_clock;

struct MediaSession {
    HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HRESULT media = SUCCEEDED(com) ? MFStartup(MF_VERSION, MFSTARTUP_LITE) : com;
    ~MediaSession()
    {
        if (SUCCEEDED(media)) MFShutdown();
        if (SUCCEEDED(com)) CoUninitialize();
    }
};

bool seek(IMFSourceReader& reader, MediaTime time)
{
    PROPVARIANT position{};
    position.vt = VT_I8;
    position.hVal.QuadPart = time.count();
    return SUCCEEDED(reader.SetCurrentPosition(GUID_NULL, position));
}

RECT visible_area(IMFMediaType& type, IMFMediaType* native, UINT32 width, UINT32 height)
{
    for (auto* media_type : {&type, native}) {
        if (!media_type) continue;
        for (const auto* key : {&MF_MT_MINIMUM_DISPLAY_APERTURE, &MF_MT_GEOMETRIC_APERTURE}) {
            MFVideoArea area{};
            if (FAILED(media_type->GetBlob(*key, reinterpret_cast<BYTE*>(&area), sizeof(area), nullptr))) continue;
            const LONG x = area.OffsetX.value;
            const LONG y = area.OffsetY.value;
            if (x >= 0 && y >= 0 && area.Area.cx > 0 && area.Area.cy > 0 &&
                int64_t(x) + area.Area.cx <= width && int64_t(y) + area.Area.cy <= height) {
                return {x, y, x + area.Area.cx, y + area.Area.cy};
            }
        }
    }
    UINT32 native_width{}, native_height{};
    if (native && SUCCEEDED(MFGetAttributeSize(native, MF_MT_FRAME_SIZE, &native_width, &native_height)) &&
        native_width && native_height && native_width <= width && native_height <= height) {
        return {0, 0, LONG(native_width), LONG(native_height)};
    }
    return {0, 0, LONG(width), LONG(height)};
}

bool copy_rgb(IMFSample& sample, MenuClipFrame& frame, UINT32 buffer_height, RECT visible, LONG default_stride)
{
    ComPtr<IMFMediaBuffer> bytes;
    if (FAILED(sample.ConvertToContiguousBuffer(&bytes))) return false;
    BYTE* pixels{};
    LONG stride{};
    DWORD length{};
    ComPtr<IMF2DBuffer> surface;
    frame.bgrx.resize(size_t(frame.width) * frame.height * 4);
    const auto row_bytes = size_t(frame.width) * 4;
    const bool mapped = SUCCEEDED(bytes.As(&surface)) && SUCCEEDED(surface->Lock2D(&pixels, &stride));
    if (!mapped) {
        if (FAILED(bytes->Lock(&pixels, nullptr, &length))) return false;
        stride = default_stride;
        const auto pitch = size_t(stride < 0 ? -int64_t(stride) : stride);
        if (pitch < size_t(visible.right) * 4 || length < pitch * (buffer_height - 1) + size_t(visible.right) * 4) {
            bytes->Unlock();
            return false;
        }
        if (stride < 0) pixels += pitch * (buffer_height - 1);
    }
    const bool valid = size_t(std::abs(int64_t(stride))) >= size_t(visible.right) * 4;
    if (valid) {
        for (int y = 0; y < frame.height; ++y) {
            const auto* row = pixels + ptrdiff_t(y + visible.top) * stride + visible.left * 4;
            std::memcpy(frame.bgrx.data() + y * row_bytes, row, row_bytes);
        }
    }
    if (mapped) surface->Unlock2D();
    else bytes->Unlock();
    return valid;
}

}

void play_menu_clip(const std::filesystem::path& path, std::stop_token stop,
    std::chrono::milliseconds offset, const std::function<void(MenuClipFrame)>& present)
{
    MediaSession session;
    if (FAILED(session.media) || stop.stop_requested()) return;

    ComPtr<IMFAttributes> attributes;
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFMediaType> type;
    constexpr DWORD video = MF_SOURCE_READER_FIRST_VIDEO_STREAM;
    if (FAILED(MFCreateAttributes(&attributes, 2)) ||
        FAILED(attributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE)) ||
        FAILED(attributes->SetUINT32(MF_LOW_LATENCY, TRUE)) ||
        FAILED(MFCreateSourceReaderFromURL(path.c_str(), attributes.Get(), &reader)) ||
        FAILED(reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE)) ||
        FAILED(reader->SetStreamSelection(video, TRUE)) ||
        FAILED(MFCreateMediaType(&type)) ||
        FAILED(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) ||
        FAILED(type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32)) ||
        FAILED(reader->SetCurrentMediaType(video, nullptr, type.Get())) ||
        FAILED(reader->GetCurrentMediaType(video, &type))) return;

    {
        ComPtr<IMFSourceReaderEx> reader_ex;
        ComPtr<IMFTransform> decoder;
        ComPtr<IMFAttributes> decoder_attributes;
        GUID category{};
        if (SUCCEEDED(reader.As(&reader_ex)) &&
            SUCCEEDED(reader_ex->GetTransformForStream(video, 0, &category, &decoder)) &&
            category == MFT_CATEGORY_VIDEO_DECODER && SUCCEEDED(decoder->GetAttributes(&decoder_attributes))) {
            // Home plays four clips at once and consumes only the latest frame from each.
            decoder_attributes->SetUINT32(CODECAPI_AVDecNumWorkerThreads, 2);
            decoder_attributes->SetUINT32(MF_SA_MINIMUM_OUTPUT_SAMPLE_COUNT, 3);
        }
    }

    UINT32 width{}, height{};
    LONG stride{};
    RECT visible{};
    const auto read_format = [&] {
        GUID format{};
        if (FAILED(type->GetGUID(MF_MT_SUBTYPE, &format)) || format != MFVideoFormat_RGB32 ||
            FAILED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &width, &height)) ||
            !width || !height || width > 4096 || height > 4096) return false;
        ComPtr<IMFMediaType> native;
        reader->GetNativeMediaType(video, 0, &native);
        visible = visible_area(*type.Get(), native.Get(), width, height);
        UINT32 pitch{};
        if (SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &pitch))) {
            stride = LONG(pitch);
            return true;
        }
        return SUCCEEDED(MFGetStrideForBitmapInfoHeader(MFVideoFormat_RGB32.Data1, width, &stride));
    };
    if (!read_format()) return;

    MediaTime start{};
    PROPVARIANT duration{};
    if (offset.count() > 0 &&
        SUCCEEDED(reader->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &duration)) &&
        duration.vt == VT_UI8 && duration.uhVal.QuadPart > 0) {
        start = MediaTime(MediaTime(offset).count() % duration.uhVal.QuadPart);
        if (!seek(*reader.Get(), start)) start = MediaTime::zero();
    }
    PropVariantClear(&duration);
    UINT32 rate{}, scale{};
    MediaTime default_duration(std::chrono::milliseconds(33));
    if (SUCCEEDED(MFGetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, &rate, &scale)) && rate && scale) {
        default_duration = MediaTime(10'000'000LL * scale / rate);
    }
    auto epoch = Clock::now();
    auto frame_end = epoch;
    std::mutex mutex;
    std::condition_variable_any wake;
    bool played = false;
    std::uint64_t frames = 0;
    log(LogLevel::info, "Menu clip decoder started");
    while (!stop.stop_requested()) {
        ComPtr<IMFSample> sample;
        DWORD flags{};
        LONGLONG timestamp{};
        if (FAILED(reader->ReadSample(video, 0, nullptr, &flags, &timestamp, &sample)) ||
            (flags & MF_SOURCE_READERF_ERROR)) break;
        if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) &&
            (FAILED(reader->GetCurrentMediaType(video, &type)) || !read_format())) break;
        if (sample && MediaTime(timestamp) >= start) {
            const auto position = MediaTime(timestamp) - start;
            if (!played) epoch = std::max(epoch, Clock::now() - position);
            const auto when = epoch + position;
            {
                std::unique_lock lock(mutex);
                wake.wait_until(lock, stop, when, [] { return false; });
            }
            if (stop.stop_requested()) break;
            MenuClipFrame frame{int(visible.right - visible.left), int(visible.bottom - visible.top), {}};
            if (!copy_rgb(*sample.Get(), frame, height, visible, stride)) break;
            present(std::move(frame));
            ++frames;
            LONGLONG frame_duration{};
            sample->GetSampleDuration(&frame_duration);
            frame_end = when + (frame_duration > 0 ? MediaTime(frame_duration) : default_duration);
            played = true;
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            if ((!played && start == MediaTime::zero()) || !seek(*reader.Get(), MediaTime::zero())) break;
            epoch = std::max(frame_end, Clock::now());
            start = MediaTime::zero();
            played = false;
        }
    }
    reader.Reset();
    log(LogLevel::info, std::format("Menu clip decoder stopped after {} frames", frames));
}

}
