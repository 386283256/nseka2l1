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

#include <common/log.h>
#include <services/fbs/font_store.h>

namespace eka2l1::epoc {
    void font_store::add_fonts(std::vector<std::uint8_t> &buf, const epoc::adapter::font_file_adapter_kind adapter_kind) {
        auto adapter = epoc::adapter::make_font_file_adapter(adapter_kind, buf);

        // 每份字体文件到底解析出几个 face —— .ccc（GDR 中文位图字体）
        // 能不能用，全看这一行。之前 7 个文件只进库 5 个 face，
        // 两个 .ccc 一个都没进来，中文自然全是方框。
        LOG_INFO(SERVICE_FBS, "Font file loaded: kind={} valid={} faces={}", static_cast<int>(adapter_kind),
            adapter->is_valid(), adapter->is_valid() ? adapter->count() : 0);

        if (!adapter->is_valid()) {
            return;
        }

        for (std::size_t i = 0; i < adapter->count(); i++) {
            epoc::open_font_face_attrib attrib;
            epoc::open_font_metrics metrics;

            if (!adapter->get_face_attrib(i, attrib)) {
                continue;
            }

            const std::u16string fam_name = attrib.fam_name.to_std_string(nullptr);
            const std::u16string name = attrib.name.to_std_string(nullptr);

            bool found = false;

            // Are we facing duplicate fonts ?
            for (std::size_t i = 0; i < open_font_store.size(); i++) {
                if (open_font_store[i].face_attrib.name.to_std_string(nullptr) == name) {
                    found = true;
                    break;
                }
            }

            // No duplicate font
            if (!found) {
                // 注意：`metrics` 和 `metric_identifier` 原来**从来没被赋值**，
                // 入库的 open_font_info 里是栈上的垃圾数据（实机打印出来是
                // metric=2429161312 design_h=22440）。
                // 后果之一：字形回退用 info.metrics.design_height 选 face、
                // 用 info.metric_identifier 调 does_glyph_exist()，全是无效参数，
                // 于是「所有 face 都说不认识这个汉字」→ 中文永远回退不了。
                std::uint32_t metric_id = 0;

                // 别用 min_size_in_pixels 当理想字号：共享字体报的最小值是 5，
                // 用它算出来的 metric_identifier 会把汉字画成 5 像素的方块。
                const std::uint16_t ideal_size =
                    (attrib.min_size_in_pixels >= 8) ? attrib.min_size_in_pixels : 16;

                if (std::optional<open_font_metrics> nearest =
                        adapter->get_nearest_supported_metric(i, ideal_size, &metric_id)) {
                    metrics = nearest.value();
                }

                open_font_info info;

                info.family = fam_name;
                info.idx = static_cast<std::int32_t>(i);
                info.face_attrib = attrib;
                info.adapter = adapter.get();
                info.metrics = metrics;
                info.metric_identifier = metric_id;

                open_font_store.push_back(std::move(info));
            }

            bool found_typeface = false;

            for (std::size_t i = 0; i < typefaces.size(); i++) {
                if (common::compare_ignore_case(typefaces[i].info_.name.to_std_string(nullptr), fam_name) == 0) {
                    // NOTE: Stored in here is actually pixels, they will just scale to twips later when retrieved through API
                    typefaces[i].is_scalable_ = adapter->vectorizable();
                    typefaces[i].num_heights_++;
                    typefaces[i].max_height_in_twips_ = common::max<std::int32_t>(typefaces[i].max_height_in_twips_, metrics.max_height); 
                    typefaces[i].min_height_in_twips_ = common::min<std::int32_t>(typefaces[i].min_height_in_twips_, attrib.min_size_in_pixels);

                    if (attrib.style & epoc::open_font_face_attrib::serif) {
                        typefaces[i].info_.flags |= epoc::typeface_info::tf_serif;
                    }

                    if (!(attrib.style & epoc::open_font_face_attrib::mono_width)) {
                        typefaces[i].info_.flags |= epoc::typeface_info::tf_propotional;
                    }

                    if (attrib.style & epoc::open_font_face_attrib::symbol) {
                        typefaces[i].info_.flags |= epoc::typeface_info::tf_symbol;
                    }

                    found_typeface = true;
                    break;
                }
            }

            if (!found_typeface) {
                epoc::typeface_support support;
                support.info_.name.assign(nullptr, fam_name);

                if (attrib.style & epoc::open_font_face_attrib::serif) {
                    support.info_.flags |= epoc::typeface_info::tf_serif;
                }

                if (!(attrib.style & epoc::open_font_face_attrib::mono_width)) {
                    support.info_.flags |= epoc::typeface_info::tf_propotional;
                }

                if (attrib.style & epoc::open_font_face_attrib::symbol) {
                    support.info_.flags |= epoc::typeface_info::tf_symbol;
                }

                support.num_heights_ = 1;
                support.is_scalable_ = adapter->vectorizable();
                support.max_height_in_twips_ = metrics.max_height;
                support.min_height_in_twips_ = attrib.min_size_in_pixels;

                typefaces.push_back(std::move(support));
            }
        }

        font_adapters.push_back(std::move(adapter));
    }

    open_font_info *font_store::seek_the_font_by_uid(const epoc::uid the_uid, open_font_metrics &target_metric, std::uint32_t *metric_identifier) {
        for (auto &info : open_font_store) {
            if (std::optional<open_font_metrics> result = info.adapter->get_metric_with_uid(info.idx, the_uid, metric_identifier)) {
                target_metric = std::move(result.value());
                return &info;
            }
        }

        return nullptr;
    }

    bool font_store::seek_fallback_for_glyph(const std::uint32_t codepoint, const std::int32_t desired_height,
        const epoc::adapter::font_file_adapter_base *avoid_adapter, const std::size_t avoid_idx,
        open_font_info &result) {
        // 字形索引（高位标记）和 0 号码位不参与回退
        if ((codepoint & 0x80000000) || (codepoint == 0)) {
            return false;
        }

        // 首选 face：显式标记的 CJK 兜底字体（Switch 系统共享字体）。
        // 必须先试它 —— 日文字体对简体字也可能返回非 0 的 glyph index，
        // 但那个字形画出来就是空心方框，靠 does_glyph_exist() 分辨不出来。
        if ((cjk_fallback_store_idx_ >= 0)
            && (static_cast<std::size_t>(cjk_fallback_store_idx_) < open_font_store.size())) {
            open_font_info &preferred = open_font_store[cjk_fallback_store_idx_];

            if (preferred.adapter) {
                std::uint32_t mid = preferred.metric_identifier;
                open_font_metrics m = preferred.metrics;

                if (std::optional<open_font_metrics> nearest = preferred.adapter->get_nearest_supported_metric(
                        preferred.idx, static_cast<std::uint16_t>((desired_height > 0) ? desired_height : 16), &mid)) {
                    m = nearest.value();
                }

                if (preferred.adapter->does_glyph_exist(preferred.idx, codepoint, mid)) {
                    result = preferred;
                    result.metric_identifier = mid;
                    result.metrics = m;
                    return true;
                }
            }
        }

        const open_font_info *best = nullptr;
        std::int32_t best_delta = 0x7FFFFFFF;

        // 选中 face 时按目标高度重新算出来的度量 / 字号标识，最后写回 result
        std::uint32_t best_metric_id = 0;
        open_font_metrics best_metric;

        // 第一次找不到替身时，把整张字体表打出来一次：
        // 到底加载了哪些 face、各自的 metric/高度、以及它认不认这个码位。
        static bool dumped_once = false;
        if (!dumped_once) {
            dumped_once = true;

            LOG_INFO(SERVICE_FBS, "Font fallback: no face for U+{:04X} (want h={}), dumping {} fonts",
                codepoint, desired_height, open_font_store.size());

            for (auto &info : open_font_store) {
                LOG_INFO(SERVICE_FBS, "  face idx={} metric={} design_h={} max_h={} exists={}", info.idx,
                    info.metric_identifier,
                    info.metrics.design_height, info.metrics.max_height,
                    info.adapter ? info.adapter->does_glyph_exist(info.idx, codepoint, info.metric_identifier) : false);
            }
        }

        for (auto &info : open_font_store) {
            if (!info.adapter) {
                continue;
            }

            // 就是当前这个 face 自己，跳过
            if ((info.adapter == avoid_adapter) && (info.idx == avoid_idx)) {
                continue;
            }

            // 这个 face 真的能给出这个字形吗？
            //
            // 注意：**必须按当前请求的字号重新算 metric_identifier**。
            // 入库时的 metric_identifier 是按 face 的 min_size_in_pixels 定的，
            // 共享字体的最小值是 5 —— 于是回退时拿 5 像素去画汉字，
            // 出来就是一团方块（日志里 "fallback idx=0 metric=5"）。
            std::uint32_t metric_id = info.metric_identifier;
            open_font_metrics metric = info.metrics;

            if (std::optional<open_font_metrics> nearest = info.adapter->get_nearest_supported_metric(info.idx,
                    static_cast<std::uint16_t>((desired_height > 0) ? desired_height : 16), &metric_id)) {
                metric = nearest.value();
            }

            if (!info.adapter->does_glyph_exist(info.idx, codepoint, metric_id)) {
                continue;
            }

            const std::int32_t height = metric.design_height ? metric.design_height : metric.max_height;
            std::int32_t delta = common::abs(height - desired_height);

            // 高度完全对不上（差一倍以上）就不要了，宁可画方框也别糊成一团
            if ((desired_height > 0) && (delta > desired_height)) {
                continue;
            }

            if (delta < best_delta) {
                best_delta = delta;
                best = &info;
                best_metric_id = metric_id;
                best_metric = metric;
            }
        }

        if (!best) {
            return false;
        }

        result = *best;
        result.metric_identifier = best_metric_id;
        result.metrics = best_metric;
        return true;
    }

    open_font_info *font_store::seek_the_open_font(epoc::font_spec_base &spec) {
        open_font_info *best = nullptr;
        int best_score = -99999999;

        const std::u16string my_name = spec.tf.name.to_std_string(nullptr);
        std::int32_t spec_height = spec.height;

        for (auto &info : open_font_store) {
            bool maybe_same_family = (my_name.find(info.family) != std::string::npos);
            int score = 0;

            // Better returns me!
            if (info.face_attrib.name.to_std_string(nullptr) == my_name) {
                return &info;
            }

            if (maybe_same_family) {
                score += 10000;
            }

            std::optional<open_font_metrics> target_metric = info.adapter->get_nearest_supported_metric(info.idx, static_cast<std::uint16_t>(spec_height));

            if (target_metric.has_value()) {
                // Font that is not vectorizable, according to test, can't resize
                std::uint32_t subtract_score = (common::abs(spec.height - target_metric->design_height)) * 100;
                if (info.face_attrib.coverage[1] & 0x8000000) {
                    // NOTE: Some older games that use special character like Chinese seems to prefer smaller font
                    // more despite the twips size (since their character is larger in display). Here CJK flag of
                    // coverage is checked
                    // But I don't want to make it choose too big fonts like 1000 or too small like 1.
                    // So here we have the unit divided by 8, reducing penalty. Should help some fonts like
                    // 11x12 or 15x16 to choose 11x12... 
                    // I think the twip divider for epocv6 is close enough.
                    // Take N-Gage for example, with 130ppi, it should be around 11 or 12 if you do the math
                    subtract_score /= 8;
                }
                score -= subtract_score;
            }

            // Match the flags. This is also an important factor.
            if (info.face_attrib.style & epoc::open_font_face_attrib::italic) {
                // Extra flags are not welcome
                if ((static_cast<epoc::font_spec_v1 &>(spec).style.flags & epoc::font_style_base::italic)) {
                    score += 5000;
                } else {
                    score -= 3000;
                }
            }

            if (info.face_attrib.style & epoc::open_font_face_attrib::bold) {
                if (static_cast<epoc::font_spec_v1 &>(spec).style.flags & epoc::font_style_base::bold) {
                    score += 5000;
                } else {
                    score -= 3000;
                }
            }

            static constexpr std::uint32_t COVERAGE_WORD_COUNT = sizeof(info.face_attrib.coverage) / sizeof(info.face_attrib.coverage[0]);

            // The more coverage, the more varieties of the font.
            for (std::size_t i = 0; i < COVERAGE_WORD_COUNT; i++) {
                std::uint32_t coverage_patched = info.face_attrib.coverage[i];

                // Symbols take multiple bits, patch it out, give less scores
                if ((i == 1) && (coverage_patched & 0xFFFE)) {
                    score += 40;
                    coverage_patched &= ~0xFFFE;
                }

                score += 100 * common::count_bit_set(info.face_attrib.coverage[i]);
            }

            if (score > best_score) {
                best = &info;
                best_score = score;
            }
        }

        return best;
    }

    epoc::typeface_support *font_store::get_typeface_support(const std::uint32_t index) {
        if (index >= open_font_store.size()) {
            return nullptr;
        }
        return &typefaces[index];
    }
}