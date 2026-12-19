/*
 * Copyright (c) 2024 EKA2L1 Team / nseka2l1 port.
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

#include <drivers/audio/audio.h>
#include <drivers/audio/stream.h>

#include <SDL2/SDL.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace eka2l1::drivers {
    /**
     * @brief SDL2 音频后端。
     *
     * Switch 上没有 cubeb 的可用后端，因此改用 SDL2 的音频子系统
     * （libnx 下走 audout，桌面端走各自的 SDL 后端）。
     */
    struct sdl_audio_driver : public audio_driver {
    private:
        bool init_;

    public:
        explicit sdl_audio_driver(const std::uint32_t initial_master_volume = 100,
            const player_type preferred_midi_backend = player_type_tsf);
        ~sdl_audio_driver() override;

        std::unique_ptr<audio_output_stream> new_output_stream(const std::uint32_t sample_rate,
            const std::uint8_t channels, data_callback callback) override;

        std::unique_ptr<audio_input_stream> new_input_stream(const std::uint32_t sample_rate,
            const std::uint8_t channels, data_callback callback) override;

        std::uint32_t native_sample_rate() override;
    };

    /**
     * @brief 输出/输入流的公共部分：封装 SDL_AudioDeviceID 与回调桥接。
     */
    struct sdl_audio_stream_base {
    protected:
        SDL_AudioDeviceID device_;
        data_callback callback_;

        std::uint32_t sample_rate_;
        std::uint8_t channels_;

        /// 打开时**请求**的采样率。共享设备只能有一个采样率（取第一个流的），
        /// 之后的流如果和它不同，就必须在混音时重采样 —— 否则按设备速率去要数据，
        /// 流的回调只能给出很少的帧，剩余部分被填 0，听起来就是持续的爆音。
        std::uint32_t source_rate_ = 0;

        /// 打开时请求的声道数。共享设备是立体声时，单声道流必须由我们上混，
        /// 不能让回调“以为是立体声”去填 —— 那样数据会被当成左右交错解读，
        /// 结果就是速度减半 + 音调不对（实机上的破音）。
        std::uint8_t source_channels_ = 0;

        /// 重采样时跨回调保留的小数位置
        double resample_pos_ = 0.0;

        struct shared_stream_slot {
            data_callback callback;
            std::uint32_t source_rate = 0;
            std::uint8_t source_channels = 0;
            std::uint32_t sample_rate = 0;
            std::uint8_t channels = 0;
            double resample_pos = 0.0;
            std::atomic<std::uint64_t> played_frames{0};
            std::atomic<bool> paused{true};
            std::atomic<bool> alive{true};
            std::atomic<float> volume{1.0f};
        };

        std::atomic<std::uint64_t> played_frames_;
        std::atomic<bool> paused_;
        std::shared_ptr<shared_stream_slot> shared_slot_;

        static void sdl_callback(void *userdata, std::uint8_t *stream, int len);

        /**
         * @brief 所有**输出流**共享的 SDL 音频设备。
         *
         * Switch（libnx 的 audout）同时只允许一个音频设备，所以第二个流再调
         * `SDL_OpenAudioDevice` 必然失败（实机日志：`Audio device already open`），
         * 之后那颗流 `device_ == 0`，调用方继续用就崩了（弹珠游戏 Marble 就是死在这里）。
         *
         * 现在改成：第一个输出流负责打开设备，后面所有流挂到同一张设备上，
         * 由 `shared_callback()` 在设备回调里**混音**；最后一个流析构时关设备。
         */
        static SDL_AudioDeviceID shared_device_;
        static std::uint32_t shared_rate_;
        static std::uint8_t shared_channels_;
        static std::vector<std::shared_ptr<shared_stream_slot>> shared_streams_;
        static std::mutex shared_mutex_;

        static void shared_callback(void *userdata, std::uint8_t *stream, int len);

        /// 输出流用它做音量缩放；输入流不需要。
        virtual void post_process(std::int16_t *buffer, const std::size_t frames) {
            (void)buffer;
            (void)frames;
        }

    public:
        explicit sdl_audio_stream_base(const std::uint32_t sample_rate, const std::uint8_t channels,
            data_callback callback, bool is_recording);
        virtual ~sdl_audio_stream_base();

        std::size_t fill_buffer(std::int16_t *buffer, const std::size_t frames);

        bool valid() const {
            return device_ != 0;
        }
    };
}
