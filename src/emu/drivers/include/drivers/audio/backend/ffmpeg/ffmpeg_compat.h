/*
 * Copyright (c) 2024 EKA2L1 Team / nseka2l1
 *
 * This file is part of EKA2L1 project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#pragma once

// FFmpeg 5.1 引入 AVChannelLayout，6.0 起彻底移除旧的
// AVCodecContext::channels / channel_layout、AVFrame::channels /
// channel_layout 以及 swr_alloc_set_opts()。
//
// devkitPro portlibs 里的 FFmpeg 是 7.x（libavcodec 61），桌面端可能仍是旧版，
// 所以这里统一用版本宏做分支，两边都能编译。

// FFmpeg 的公开头文件本身不带 extern "C" 保护，必须由包含方提供
// （工程里其它 ffmpeg 源文件也是这样写的）。
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>
}

#include <cstdint>

// 是否使用新的 AVChannelLayout API
#if LIBAVCODEC_VERSION_MAJOR >= 60
#define EKA2L1_FFMPEG_NEW_CHLAYOUT 1
#else
#define EKA2L1_FFMPEG_NEW_CHLAYOUT 0
#endif

namespace eka2l1::drivers::ffmpeg_compat {
    /// 取得解码器上下文里的声道数
    inline int get_codec_channels(const AVCodecContext *ctx) {
#if EKA2L1_FFMPEG_NEW_CHLAYOUT
        return ctx->ch_layout.nb_channels;
#else
        return ctx->channels;
#endif
    }

    /// 取得解码器参数里的声道数
    inline int get_codecpar_channels(const AVCodecParameters *par) {
#if EKA2L1_FFMPEG_NEW_CHLAYOUT
        return par->ch_layout.nb_channels;
#else
        return par->channels;
#endif
    }

    /// 取得解码帧的声道数
    inline int get_frame_channels(const AVFrame *frame) {
#if EKA2L1_FFMPEG_NEW_CHLAYOUT
        return frame->ch_layout.nb_channels;
#else
        return frame->channels;
#endif
    }

    /// 设置解码器上下文的声道数
    inline void set_codec_channels(AVCodecContext *ctx, int channels) {
#if EKA2L1_FFMPEG_NEW_CHLAYOUT
        av_channel_layout_uninit(&ctx->ch_layout);
        av_channel_layout_default(&ctx->ch_layout, channels);
#else
        ctx->channels = channels;
        ctx->channel_layout = av_get_default_channel_layout(channels);
#endif
    }

    /// 用解码帧的声道布局创建一个重采样上下文（输出固定为 S16 + 指定声道数/采样率）。
    /// 失败返回 nullptr。
    inline SwrContext *make_swr_from_frame(const AVFrame *frame, int out_channels, int out_rate) {
        SwrContext *swr = nullptr;

#if EKA2L1_FFMPEG_NEW_CHLAYOUT
        AVChannelLayout out_layout {};
        av_channel_layout_default(&out_layout, out_channels);

        AVChannelLayout in_layout {};
        if (frame->ch_layout.nb_channels > 0) {
            av_channel_layout_copy(&in_layout, &frame->ch_layout);
        } else {
            av_channel_layout_default(&in_layout, out_channels);
        }

        const int ret = swr_alloc_set_opts2(&swr, &out_layout, AV_SAMPLE_FMT_S16, out_rate,
            &in_layout, static_cast<AVSampleFormat>(frame->format), frame->sample_rate, 0, nullptr);

        av_channel_layout_uninit(&in_layout);
        av_channel_layout_uninit(&out_layout);

        if (ret < 0) {
            return nullptr;
        }
#else
        const std::int64_t out_layout = (out_channels == 1) ? AV_CH_LAYOUT_MONO : AV_CH_LAYOUT_STEREO;
        swr = swr_alloc_set_opts(nullptr, out_layout, AV_SAMPLE_FMT_S16, out_rate,
            static_cast<std::int64_t>(frame->channel_layout), static_cast<AVSampleFormat>(frame->format),
            frame->sample_rate, 0, nullptr);

        if (!swr) {
            return nullptr;
        }
#endif

        if (swr_init(swr) < 0) {
            swr_free(&swr);
            return nullptr;
        }

        return swr;
    }

    /// 编码器支持的声道布局数量 / 第 index 个布局的声道数
    inline int codec_channel_layout_count(const AVCodec *codec) {
#if EKA2L1_FFMPEG_NEW_CHLAYOUT
        if (!codec->ch_layouts) {
            return 0;
        }
        int count = 0;
        while (codec->ch_layouts[count].nb_channels > 0) {
            count++;
        }
        return count;
#else
        if (!codec->channel_layouts) {
            return 0;
        }
        int count = 0;
        while (codec->channel_layouts[count] != 0) {
            count++;
        }
        return count;
#endif
    }

    inline int codec_channel_layout_channels(const AVCodec *codec, int index) {
#if EKA2L1_FFMPEG_NEW_CHLAYOUT
        return codec->ch_layouts[index].nb_channels;
#else
        return av_get_channel_layout_nb_channels(codec->channel_layouts[index]);
#endif
    }
}
