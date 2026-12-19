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

#include <drivers/audio/backend/sdl/audio_sdl.h>
#include <drivers/audio/stream.h>

namespace eka2l1::drivers {
    struct sdl_audio_output_stream : public audio_output_stream, public sdl_audio_stream_base {
    private:
        float volume_;

    public:
        explicit sdl_audio_output_stream(audio_driver *driver, const std::uint32_t sample_rate,
            const std::uint8_t channels, data_callback callback);
        ~sdl_audio_output_stream() override;

        void post_process(std::int16_t *buffer, const std::size_t frames) override;

        bool start() override;
        bool stop() override;
        void pause() override;

        bool is_playing() override;
        bool is_pausing() override;

        bool set_volume(const float volume) override;
        float get_volume() const override;

        bool current_frame_position(std::uint64_t *pos) override;
    };

    struct sdl_audio_input_stream : public audio_input_stream, public sdl_audio_stream_base {
    private:
        bool recording_;

    public:
        explicit sdl_audio_input_stream(audio_driver *driver, const std::uint32_t sample_rate,
            const std::uint8_t channels, data_callback callback);
        ~sdl_audio_input_stream() override;

        bool start() override;
        bool stop() override;

        bool is_recording() override;
        bool current_frame_position(std::uint64_t *pos) override;
    };
}
