#include "engine/ui/src/menu_clip_decoder.hpp"

#include "av/core/log.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
}

#include <condition_variable>
#include <format>
#include <memory>
#include <mutex>

namespace av {
namespace {

using Clock = std::chrono::steady_clock;
using Microseconds = std::chrono::microseconds;

struct Free {
    void operator()(AVFormatContext* value) const { avformat_close_input(&value); }
    void operator()(AVCodecContext* value) const { avcodec_free_context(&value); }
    void operator()(AVPacket* value) const { av_packet_free(&value); }
    void operator()(AVFrame* value) const { av_frame_free(&value); }
    void operator()(SwsContext* value) const { sws_freeContext(value); }
};
template<class T>
using Owned = std::unique_ptr<T, Free>;

}

void play_menu_clip(const std::filesystem::path& path, std::stop_token stop,
    std::chrono::milliseconds offset, const std::function<void(MenuClipFrame)>& present)
{
    AVFormatContext* opened = nullptr;
    if (avformat_open_input(&opened, path.c_str(), nullptr, nullptr) < 0) return;
    const Owned<AVFormatContext> input(opened);
    if (avformat_find_stream_info(input.get(), nullptr) < 0) return;
    const AVCodec* codec = nullptr;
    const int index = av_find_best_stream(input.get(), AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    if (index < 0) return;
    const AVStream& stream = *input->streams[index];
    const Owned<AVCodecContext> decoder(avcodec_alloc_context3(codec));
    if (!decoder || avcodec_parameters_to_context(decoder.get(), stream.codecpar) < 0) return;
    // Home plays four clips at once and consumes only the latest frame from each.
    decoder->thread_count = 2;
    decoder->pkt_timebase = stream.time_base;
    if (avcodec_open2(decoder.get(), codec, nullptr) < 0) return;

    const Owned<AVPacket> packet(av_packet_alloc());
    const Owned<AVFrame> frame(av_frame_alloc());
    Owned<SwsContext> scaler;
    if (!packet || !frame) return;

    const auto time_of = [&](std::int64_t timestamp) {
        const auto first = stream.start_time == AV_NOPTS_VALUE ? 0 : stream.start_time;
        return Microseconds(av_rescale_q(timestamp - first, stream.time_base, AV_TIME_BASE_Q));
    };
    const auto seek = [&](Microseconds time) {
        avcodec_flush_buffers(decoder.get());
        const auto first = stream.start_time == AV_NOPTS_VALUE ? 0 : stream.start_time;
        return av_seek_frame(input.get(), index, first + av_rescale_q(time.count(), AV_TIME_BASE_Q, stream.time_base),
                             AVSEEK_FLAG_BACKWARD) >= 0;
    };

    Microseconds start{};
    if (offset.count() > 0 && input->duration > 0) {
        start = Microseconds(Microseconds(offset).count() % input->duration);
        if (!seek(start)) start = Microseconds::zero();
    }
    const auto rate = av_guess_frame_rate(input.get(), input->streams[index], nullptr);
    const auto default_duration = rate.num && rate.den
        ? Microseconds(av_rescale(1'000'000, rate.den, rate.num)) : Microseconds(33'000);

    auto epoch = Clock::now();
    auto frame_end = epoch;
    std::mutex mutex;
    std::condition_variable_any wake;
    bool played = false;
    std::uint64_t frames = 0;

    const auto show = [&] {
        const auto time = time_of(frame->best_effort_timestamp);
        if (time < start) return true;
        const auto position = time - start;
        if (!played) epoch = std::max(epoch, Clock::now() - position);
        const auto when = epoch + position;
        {
            std::unique_lock lock(mutex);
            wake.wait_until(lock, stop, when, [] { return false; });
        }
        if (stop.stop_requested()) return false;
        if (frame->width <= 0 || frame->height <= 0 || frame->width > 4096 || frame->height > 4096) return false;
        const auto format = static_cast<AVPixelFormat>(frame->format);
        scaler.reset(sws_getCachedContext(scaler.release(), frame->width, frame->height, format,
            frame->width, frame->height, AV_PIX_FMT_BGR0, SWS_BILINEAR, nullptr, nullptr, nullptr));
        if (!scaler) return false;
        // Files without a tag follow the usual rule: HD is BT.709, anything smaller BT.601.
        const int space = frame->colorspace == AVCOL_SPC_UNSPECIFIED
            ? frame->height >= 720 ? SWS_CS_ITU709 : SWS_CS_ITU601 : frame->colorspace;
        sws_setColorspaceDetails(scaler.get(), sws_getCoefficients(space), frame->color_range == AVCOL_RANGE_JPEG,
                                 sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
        MenuClipFrame result{frame->width, frame->height, {}};
        result.bgrx.resize(std::size_t(frame->width) * frame->height * 4);
        std::uint8_t* planes[]{reinterpret_cast<std::uint8_t*>(result.bgrx.data())};
        const int strides[]{frame->width * 4};
        if (sws_scale(scaler.get(), frame->data, frame->linesize, 0, frame->height, planes, strides) <= 0) return false;
        present(std::move(result));
        ++frames;
        const auto length = frame->duration > 0
            ? Microseconds(av_rescale_q(frame->duration, stream.time_base, AV_TIME_BASE_Q)) : default_duration;
        frame_end = when + length;
        played = true;
        return true;
    };

    log(LogLevel::info, "Menu clip decoder started");
    bool running = true;
    while (running && !stop.stop_requested()) {
        const int read = av_read_frame(input.get(), packet.get());
        if (read >= 0 && packet->stream_index != index) {
            av_packet_unref(packet.get());
            continue;
        }
        if (avcodec_send_packet(decoder.get(), read >= 0 ? packet.get() : nullptr) < 0 && read >= 0) running = false;
        av_packet_unref(packet.get());
        while (running && avcodec_receive_frame(decoder.get(), frame.get()) >= 0) running = show();
        if (read < 0 && running) {
            if (read != AVERROR_EOF || (!played && start == Microseconds::zero()) || !seek(Microseconds::zero())) break;
            epoch = std::max(frame_end, Clock::now());
            start = Microseconds::zero();
            played = false;
        }
    }
    log(LogLevel::info, std::format("Menu clip decoder stopped after {} frames", frames));
}

}
