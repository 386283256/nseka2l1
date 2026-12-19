/*
 * Copyright (c) 2019 EKA2L1 Team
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

#include <services/fbs/adapter/font_adapter.h>
#include <services/fbs/font.h>

#include <utils/consts.h>

#include <unordered_map>
#include <vector>

namespace eka2l1 {
    class io_system;
}

namespace eka2l1::epoc {
    struct open_font_info {
        std::u16string family;
        std::size_t idx;

        epoc::adapter::font_file_adapter_base *adapter;
        epoc::open_font_face_attrib face_attrib;
        epoc::open_font_metrics metrics;

        std::uint32_t metric_identifier;
    };

    // A set of fonts
    class font_store {
        std::vector<open_font_info> open_font_store;
        std::vector<epoc::adapter::font_file_adapter_instance> font_adapters;
        std::vector<epoc::typeface_support> typefaces;

        eka2l1::io_system *io;

        // 见 mark_cjk_fallback_store_index()。-1 = 没有指定。
        std::int32_t cjk_fallback_store_idx_ = -1;

    protected:
        void folder_change_callback(const std::u16string &path, int action);

    public:
        explicit font_store(eka2l1::io_system *io)
            : io(io) {
        }

        void add_fonts(std::vector<std::uint8_t> &buf, const epoc::adapter::font_file_adapter_kind adapter_kind);

        open_font_info *seek_the_open_font(epoc::font_spec_base &spec);

        /**
         * @brief 为当前 face 里不存在的字形找一个替身 face。
         *
         * 中文固件里 CJK 字形通常只在 GDR 位图字体（如 `s60sc.ccc`）里，
         * 而应用请求的 "Series 60 Sans" 会命中拉丁 TTF（`nssb60.ttf`）。
         * 拉丁 face 的 `FT_Get_Char_Index` 对汉字返回 0，FreeType 就会栅格化
         * glyph 0（.notdef）—— 屏幕上就是一个个方框。
         *
         * 所以这里在整张字体表里找：谁能真正给出这个码位的字形，且高度最接近，
         * 就用谁的位置图。返回的 `result` 自带它自己的 metric_identifier，
         * 调用方必须用 result 的 adapter/idx/metric_identifier 去取位图。
         */
        bool seek_fallback_for_glyph(const std::uint32_t codepoint, const std::int32_t desired_height,
            const epoc::adapter::font_file_adapter_base *avoid_adapter, const std::size_t avoid_idx,
            open_font_info &result);

        /// CJK 兜底的首选 face（Switch 上 = 系统共享字体）。
        ///
        /// 必须显式指定，不能靠 `does_glyph_exist()` 去挑：日文字体
        /// （heiseigoths60.ttf）对简体字常常也能返回一个非 0 的 glyph index，
        /// 但那个字形本身画出来就是**空心方框**，于是「找到了字形」却还是方块。
        void mark_cjk_fallback_store_index(const std::size_t store_idx) {
            cjk_fallback_store_idx_ = static_cast<std::int32_t>(store_idx);
        }
        open_font_info *seek_the_font_by_uid(const epoc::uid the_uid, epoc::open_font_metrics &target_metric, std::uint32_t *metric_identifier = nullptr);
        epoc::typeface_support *get_typeface_support(const std::uint32_t index);

        const std::size_t number_of_fonts() const {
            return open_font_store.size();
        }

        const std::size_t number_of_typefaces() const {
            return typefaces.size();
        }
    };
}