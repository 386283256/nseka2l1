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
#include <drivers/audio/backend/sdl/audio_sdl.h>
#include <drivers/audio/backend/sdl/stream_sdl.h>

#if defined(NSEKA2L1_HAS_MINIBAE)
#include <drivers/audio/backend/baeplat_impl.h>
#endif

#include <SDL2/SDL.h>

namespace eka2l1::drivers {
    sdl_audio_driver::sdl_audio_driver(const std::uint32_t initial_master_volume, const player_type preferred_midi_backend)
        : audio_driver(initial_master_volume, preferred_midi_backend)
        , init_(false) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
            LOG_CRITICAL(DRIVER_AUD, "Can't initialize SDL audio subsystem: {}", SDL_GetError());
            return;
        }

        init_ = true;
    }

    sdl_audio_driver::~sdl_audio_driver() {
#if defined(NSEKA2L1_HAS_MINIBAE)
        BAE_DriverDeactivated(this);
#endif

        if (init_) {
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
        }
    }

    std::uint32_t sdl_audio_driver::native_sample_rate() {
        // Switch 的 audout 固定 48kHz；其它平台交给 SDL 重采样即可。
#if defined(__SWITCH__)
        return 48000;
#else
#if SDL_VERSION_ATLEAST(2, 24, 0)
        SDL_AudioSpec spec = {};
        int sample_frames = 0;
        char *name = nullptr;

        if (SDL_GetDefaultAudioInfo(&name, &spec, 0) == 0 && spec.freq > 0) {
            if (name) {
                SDL_free(name);
            }

            return static_cast<std::uint32_t>(spec.freq);
        }
#endif

        return 48000;
#endif
    }

    std::unique_ptr<audio_output_stream> sdl_audio_driver::new_output_stream(const std::uint32_t sample_rate,
        const std::uint8_t channels, data_callback callback) {
        if (!init_) {
            return nullptr;
        }

        auto stream = std::make_unique<sdl_audio_output_stream>(this, sample_rate, channels, callback);
        if (!stream->valid()) {
            return nullptr;
        }

        return stream;
    }

    std::unique_ptr<audio_input_stream> sdl_audio_driver::new_input_stream(const std::uint32_t sample_rate,
        const std::uint8_t channels, data_callback callback) {
        if (!init_) {
            return nullptr;
        }

        auto stream = std::make_unique<sdl_audio_input_stream>(this, sample_rate, channels, callback);
        if (!stream->valid()) {
            return nullptr;
        }

        return stream;
    }
};
