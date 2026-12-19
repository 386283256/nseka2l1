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

#include <common/log.h>
#include <drivers/audio/backend/sdl/stream_sdl.h>

#include <SDL2/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace eka2l1::drivers {
    SDL_AudioDeviceID sdl_audio_stream_base::shared_device_ = 0;
    std::uint32_t sdl_audio_stream_base::shared_rate_ = 0;
    std::uint8_t sdl_audio_stream_base::shared_channels_ = 0;
    std::vector<std::shared_ptr<sdl_audio_stream_base::shared_stream_slot>> sdl_audio_stream_base::shared_streams_;
    std::mutex sdl_audio_stream_base::shared_mutex_;

    sdl_audio_stream_base::sdl_audio_stream_base(const std::uint32_t sample_rate, const std::uint8_t channels,
        data_callback callback, bool is_recording)
        : device_(0)
        , callback_(callback)
        , sample_rate_(sample_rate)
        , channels_(channels)
        , played_frames_(0)
        , paused_(true) {
        source_rate_ = sample_rate;
        source_channels_ = channels;

        if (is_recording) {
            // 录音流仍然独占设备（Switch 上很少用到）
            SDL_AudioSpec want = {};
            SDL_AudioSpec have = {};

            want.freq = static_cast<int>(sample_rate);
            want.channels = channels;
            want.format = AUDIO_S16SYS;
            want.samples = 1024;
            want.callback = &sdl_audio_stream_base::sdl_callback;
            want.userdata = this;

            device_ = SDL_OpenAudioDevice(nullptr, 1, &want, &have,
                SDL_AUDIO_ALLOW_FREQUENCY_CHANGE | SDL_AUDIO_ALLOW_SAMPLES_CHANGE);

            if (device_ == 0) {
                LOG_ERROR(DRIVER_AUD, "SDL_OpenAudioDevice (input) failed: {}", SDL_GetError());
                return;
            }

            channels_ = have.channels;
            sample_rate_ = static_cast<std::uint32_t>(have.freq);
            return;
        }

        // 输出流：全部挂到同一个设备上混音。SDL（libnx audout）同时只支持一个设备，
        // 第二个流自己开设备一定失败，然后 device_ == 0 被上层当正常流使用 → 崩溃。
        std::lock_guard<std::mutex> guard(shared_mutex_);

        if (shared_device_ == 0) {
            SDL_AudioSpec want = {};
            SDL_AudioSpec have = {};

            want.freq = static_cast<int>(sample_rate);
            want.channels = channels;
            want.format = AUDIO_S16SYS;
            want.samples = 1024;
            want.callback = &sdl_audio_stream_base::shared_callback;
            want.userdata = nullptr;

            shared_device_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have,
                SDL_AUDIO_ALLOW_FREQUENCY_CHANGE | SDL_AUDIO_ALLOW_SAMPLES_CHANGE);

            if (shared_device_ == 0) {
                LOG_ERROR(DRIVER_AUD, "SDL_OpenAudioDevice failed: {}", SDL_GetError());
                return;
            }

            shared_rate_ = static_cast<std::uint32_t>(have.freq);
            shared_channels_ = have.channels;

            // 设备一直跑；各流自己用 paused_ 决定要不要出数据
            SDL_PauseAudioDevice(shared_device_, 0);

            // 用 WARN：日志过滤默认 `*:warn`，Driver.Audio 的 INFO 会被丢掉。
            LOG_WARN(DRIVER_AUD, "Shared SDL audio device opened ({} Hz, {} ch)", shared_rate_,
                static_cast<int>(shared_channels_));
        }

        sample_rate_ = shared_rate_;
        channels_ = shared_channels_;
        device_ = shared_device_;

        shared_slot_ = std::make_shared<shared_stream_slot>();
        shared_slot_->callback = callback_;
        shared_slot_->source_rate = source_rate_;
        shared_slot_->source_channels = source_channels_;
        shared_slot_->sample_rate = shared_rate_;
        shared_slot_->channels = shared_channels_;
        shared_slot_->paused.store(true);
        shared_slot_->alive.store(true);

        shared_streams_.push_back(shared_slot_);

        // 破音排查：这一行能直接看出某个流是不是被重采样了
        LOG_WARN(DRIVER_AUD, "Audio stream #{}: requested {} Hz/{} ch, shared device {} Hz/{} ch{}",
            shared_streams_.size(), source_rate_, static_cast<int>(channels), shared_rate_,
            static_cast<int>(shared_channels_),
            (source_rate_ != shared_rate_) ? " -> resampling" : "");
    }

    sdl_audio_stream_base::~sdl_audio_stream_base() {
        if (device_ == 0) {
            return;
        }

        if (shared_slot_) {
            SDL_AudioDeviceID dev_to_close = 0;

            {
                std::lock_guard<std::mutex> guard(shared_mutex_);
                shared_slot_->alive.store(false);

                auto ite = std::find(shared_streams_.begin(), shared_streams_.end(), shared_slot_);
                if (ite != shared_streams_.end()) {
                    shared_streams_.erase(ite);
                }

                if (shared_streams_.empty() && (shared_device_ != 0)) {
                    dev_to_close = shared_device_;
                    shared_device_ = 0;
                    shared_rate_ = 0;
                    shared_channels_ = 0;
                }
            }

            // Must close outside shared_mutex_: SDL_CloseAudioDevice waits for
            // shared_callback, which itself locks shared_mutex_ (ABBA deadlock).
            if (dev_to_close != 0) {
                SDL_CloseAudioDevice(dev_to_close);
            }

            return;
        }

        SDL_CloseAudioDevice(device_);
    }

    void sdl_audio_stream_base::shared_callback(void *userdata, std::uint8_t *stream, int len) {
        (void)userdata;

        std::memset(stream, 0, static_cast<std::size_t>(len));

        static std::vector<std::shared_ptr<shared_stream_slot>> active_streams;
        active_streams.clear();

        std::uint32_t dev_rate = 0;
        std::uint8_t dev_channels = 0;

        {
            std::lock_guard<std::mutex> guard(shared_mutex_);

            if (shared_channels_ == 0) {
                return;
            }

            dev_rate = shared_rate_;
            dev_channels = shared_channels_;

            for (const auto &slot : shared_streams_) {
                if (slot && slot->alive.load() && !slot->paused.load() && slot->callback) {
                    active_streams.push_back(slot);
                }
            }
        }

        const std::size_t bytes_per_frame = sizeof(std::int16_t) * dev_channels;
        const std::size_t frames = bytes_per_frame ? (static_cast<std::size_t>(len) / bytes_per_frame) : 0;

        if ((frames == 0) || active_streams.empty()) {
            active_streams.clear();
            return;
        }

        auto apply_slot_volume = [](const std::shared_ptr<shared_stream_slot> &slot,
                                     std::int16_t *buf, const std::size_t frame_count, const std::uint8_t ch) {
            const float vol = slot->volume.load();
            if (vol >= 0.999f) {
                return;
            }
            const std::size_t n = frame_count * ch;
            for (std::size_t i = 0; i < n; i++) {
                buf[i] = static_cast<std::int16_t>(static_cast<float>(buf[i]) * vol);
            }
        };

        auto *out = reinterpret_cast<std::int16_t *>(stream);

        static std::vector<std::int16_t> scratch;
        scratch.resize(frames * dev_channels);

        const float gain = 1.0f / static_cast<float>(active_streams.size());

        static std::vector<std::int16_t> resample_in;

        for (const auto &slot : active_streams) {
            if (!slot->alive.load() || slot->paused.load() || !slot->callback) {
                continue;
            }

            const bool need_resample = ((slot->source_rate != 0) && (slot->source_rate != dev_rate))
                || ((slot->source_channels != 0) && (slot->source_channels != dev_channels));

            if (need_resample) {
                const double ratio = static_cast<double>(slot->source_rate) / static_cast<double>(dev_rate);
                const std::size_t need = static_cast<std::size_t>(static_cast<double>(frames) * ratio) + 4;
                const std::uint8_t src_ch = slot->source_channels ? slot->source_channels : dev_channels;

                resample_in.assign(need * src_ch, 0);

                slot->sample_rate = slot->source_rate ? slot->source_rate : dev_rate;
                slot->channels = src_ch;

                std::size_t got = slot->callback(resample_in.data(), need);
                got = std::min(got, need);

                if (got != 0) {
                    apply_slot_volume(slot, resample_in.data(), got, src_ch);
                }

                slot->sample_rate = dev_rate;
                slot->channels = dev_channels;

                if (got >= 2) {
                    const std::size_t ch = dev_channels;
                    double pos = slot->resample_pos;

                    for (std::size_t i = 0; i < frames; i++) {
                        const std::size_t idx = static_cast<std::size_t>(pos);
                        if (idx + 1 >= got) {
                            break;
                        }

                        const double frac = pos - static_cast<double>(idx);

                        for (std::size_t c = 0; c < ch; c++) {
                            const std::size_t ci = (c < src_ch) ? c : (src_ch - 1);
                            const double sample = static_cast<double>(resample_in[idx * src_ch + ci]) * (1.0 - frac)
                                + static_cast<double>(resample_in[(idx + 1) * src_ch + ci]) * frac;

                            const std::size_t o = i * ch + c;
                            const std::int32_t mixed = static_cast<std::int32_t>(out[o])
                                + static_cast<std::int32_t>(sample * static_cast<double>(gain));

                            out[o] = static_cast<std::int16_t>(std::clamp<std::int32_t>(mixed, -32768, 32767));
                        }

                        pos += ratio;
                    }

                    slot->resample_pos = pos - std::floor(pos);
                    slot->played_frames.fetch_add(frames);
                }
            } else {
                std::memset(scratch.data(), 0, scratch.size() * sizeof(std::int16_t));

                std::size_t filled = slot->callback(scratch.data(), frames);
                filled = std::min(filled, frames);

                if (filled != 0) {
                    apply_slot_volume(slot, scratch.data(), filled, dev_channels);

                    const std::size_t count = filled * dev_channels;
                    for (std::size_t i = 0; i < count; i++) {
                        const std::int32_t mixed = static_cast<std::int32_t>(out[i])
                            + static_cast<std::int32_t>(static_cast<float>(scratch[i]) * gain);
                        out[i] = static_cast<std::int16_t>(std::clamp<std::int32_t>(mixed, -32768, 32767));
                    }

                    slot->played_frames.fetch_add(filled);
                }
            }
        }

        active_streams.clear();

        // 主音量增益。
        //
        // 塞班应用混出来的 PCM 电平普遍偏低（实机对比：同一台 Switch 上，
        // 模拟器明显比系统播放器小声一截）。这里在交给 SDL 之前统一抬一档，
        // 并对越界样本做硬限幅 —— 直接强转会回绕成噪音。
        constexpr float master_gain = 2.0f;
        const std::size_t total = frames * dev_channels;

        for (std::size_t i = 0; i < total; i++) {
            float value = static_cast<float>(out[i]) * master_gain;

            if (value > 32767.0f) {
                value = 32767.0f;
            } else if (value < -32768.0f) {
                value = -32768.0f;
            }

            out[i] = static_cast<std::int16_t>(value);
        }
    }

    void sdl_audio_stream_base::sdl_callback(void *userdata, std::uint8_t *stream, int len) {
        auto *self = reinterpret_cast<sdl_audio_stream_base *>(userdata);
        auto *buffer = reinterpret_cast<std::int16_t *>(stream);

        const std::size_t bytes_per_frame = sizeof(std::int16_t) * self->channels_;
        const std::size_t frames = bytes_per_frame ? static_cast<std::size_t>(len) / bytes_per_frame : 0;

        std::size_t filled = 0;

        if (self->callback_) {
            filled = self->callback_(buffer, frames);
            filled = std::min(filled, frames);
        }

        if (filled < frames) {
            std::memset(buffer + filled * self->channels_, 0, (frames - filled) * bytes_per_frame);
        }

        self->post_process(buffer, frames);
        self->played_frames_.fetch_add(frames);
    }

    std::size_t sdl_audio_stream_base::fill_buffer(std::int16_t *buffer, const std::size_t frames) {
        if (!callback_) {
            return 0;
        }

        return callback_(buffer, frames);
    }

    sdl_audio_output_stream::sdl_audio_output_stream(audio_driver *driver, const std::uint32_t sample_rate,
        const std::uint8_t channels, data_callback callback)
        : audio_output_stream(driver, sample_rate, channels)
        , sdl_audio_stream_base(sample_rate, channels, callback, false)
        , volume_(1.0f) {
    }

    sdl_audio_output_stream::~sdl_audio_output_stream() {
    }

    bool sdl_audio_output_stream::start() {
        if (device_ == 0) {
            return false;
        }

        // 共享设备不能因为一个流暂停就整块 pause，否则其它流一起哑了
        if (device_ != shared_device_) {
            SDL_PauseAudioDevice(device_, 0);
        }

        paused_ = false;
        if (shared_slot_) {
            shared_slot_->paused.store(false);
        }

        return true;
    }

    bool sdl_audio_output_stream::stop() {
        if (device_ == 0) {
            return false;
        }

        if (device_ != shared_device_) {
            SDL_PauseAudioDevice(device_, 1);
        }

        paused_ = true;
        if (shared_slot_) {
            shared_slot_->paused.store(true);
        }

        return true;
    }

    void sdl_audio_output_stream::pause() {
        if (device_ == 0) {
            return;
        }

        if (device_ != shared_device_) {
            SDL_PauseAudioDevice(device_, paused_ ? 0 : 1);
        }

        paused_ = !paused_;
        if (shared_slot_) {
            shared_slot_->paused.store(paused_.load());
        }
    }

    bool sdl_audio_output_stream::is_playing() {
        return device_ != 0 && !paused_;
    }

    bool sdl_audio_output_stream::is_pausing() {
        return paused_;
    }

    bool sdl_audio_output_stream::set_volume(const float volume) {
        volume_ = std::clamp(volume, 0.0f, 1.0f);
        if (shared_slot_) {
            shared_slot_->volume.store(volume_);
        }
        return true;
    }

    float sdl_audio_output_stream::get_volume() const {
        return volume_;
    }

    bool sdl_audio_output_stream::current_frame_position(std::uint64_t *pos) {
        if (!pos) {
            return false;
        }

        *pos = shared_slot_ ? shared_slot_->played_frames.load() : played_frames_.load();
        return true;
    }

    void sdl_audio_output_stream::post_process(std::int16_t *buffer, const std::size_t frames) {
        if (volume_ >= 0.999f) {
            return;
        }

        const std::size_t count = frames * channels_;
        for (std::size_t i = 0; i < count; i++) {
            buffer[i] = static_cast<std::int16_t>(static_cast<float>(buffer[i]) * volume_);
        }
    }

    sdl_audio_input_stream::sdl_audio_input_stream(audio_driver *driver, const std::uint32_t sample_rate,
        const std::uint8_t channels, data_callback callback)
        : audio_input_stream(driver, sample_rate, channels)
        , sdl_audio_stream_base(sample_rate, channels, callback, true)
        , recording_(false) {
    }

    sdl_audio_input_stream::~sdl_audio_input_stream() {
    }

    bool sdl_audio_input_stream::start() {
        if (device_ == 0) {
            return false;
        }

        SDL_PauseAudioDevice(device_, 0);
        recording_ = true;

        return true;
    }

    bool sdl_audio_input_stream::stop() {
        if (device_ == 0) {
            return false;
        }

        SDL_PauseAudioDevice(device_, 1);
        recording_ = false;

        return true;
    }

    bool sdl_audio_input_stream::is_recording() {
        return recording_;
    }

    bool sdl_audio_input_stream::current_frame_position(std::uint64_t *pos) {
        if (!pos) {
            return false;
        }

        *pos = played_frames_.load();
        return true;
    }
};
