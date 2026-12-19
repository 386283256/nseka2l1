/*
 * Copyright (c) 2019 EKA2L1 Team
 * 
 * This file is part of EKA2L1 project
 * (see bentokun.github.com/EKA2L1).
 * 
 * Initial contributor: pent0
 * Contributors:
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
#include <services/window/fifo.h>

#include <cassert>

namespace eka2l1::epoc {
    bool event_fifo::is_my_priority_really_high(epoc::event_code evt) {
        switch (evt) {
        case event_code::switch_off:
        case event_code::switch_on:
        case event_code::event_password:
            return true;

        default:
            return false;
        }
    }

    std::uint32_t event_fifo::queue_event(const event &evt) {
        const std::lock_guard<std::mutex> guard(lock_);

        if (q_.size() == maximum_element) {
            do_purge();
        }

        if ((evt.type == epoc::event_code::touch) && ((evt.adv_pointer_evt_.evtype == epoc::event_type::drag) ||
            (evt.adv_pointer_evt_.evtype == epoc::event_type::move))) {
            if (!q_.empty()) {
                epoc::event &evt_last = q_.back().evt;
                
                // Same delivery
                if ((evt_last.handle == evt.handle) && (evt_last.type == evt.type) && (evt_last.adv_pointer_evt_.evtype == evt.adv_pointer_evt_.evtype)
                    && (evt_last.adv_pointer_evt_.ptr_num == evt.adv_pointer_evt_.ptr_num)) {
                    evt_last = evt;
                    return static_cast<std::uint32_t>(q_.size());;
                }
            }
        }

        std::uint32_t result = queue_event_dont_care(evt);
        trigger_notification();

        return result;
    }

    // Symbian purges:
    // Pointer up/down pairs
    // Key messages
    // Key updown pairs
    //
    // Focus lost/gain pair
    // Not purge
    // Lone pointer ups
    // Lone focus lost/gain
    void event_fifo::do_purge() {
        // 这里用有符号下标 + 手动前进：erase 之后元素会左移，
        // 如果还按 for(i++) 走，紧挨着的下一个同类事件会被跳过。
        for (std::int32_t i = 0; i < static_cast<std::int32_t>(q_.size());) {
            switch (q_[i].evt.type) {
            case epoc::event_code::event_password:
                i++;
                break;

            case epoc::event_code::null:
            case epoc::event_code::key:
            case epoc::event_code::touch_enter:
            case epoc::event_code::touch_exit: {
                q_.erase(q_.begin() + i);
                break;
            }

            case epoc::event_code::touch: {
                // TODO: implement logics in
                // https://github.com/SymbianSource/oss.FCL.sf.os.graphics/blob/ff133bc50e6158bfb08cc093b0f0055321dcde99/windowing/windowserver/nga/SERVER/EVQUEUE.CPP#L630
                // just purge it right now
                q_.erase(q_.begin() + i);
                break;
            }

            // key_down / key_up 是成对的。原来这里落到 default 分支，
            // 结果是「刷一条 assert 日志，然后事件原封不动留在队列里」——
            // 既污染日志，又让 app 收到过期的按键，表现就是菜单里按方向键
            // 没反应或者乱跳。按 Symbian 的语义：相邻的 up/down 一起清掉，
            // 落单的就清掉自己。
            case epoc::event_code::key_down:
            case epoc::event_code::key_up: {
                const epoc::event_code this_type = q_[i].evt.type;
                const epoc::event_code opposite = (this_type == epoc::event_code::key_down)
                    ? epoc::event_code::key_up
                    : epoc::event_code::key_down;

                if ((i + 1 < static_cast<std::int32_t>(q_.size()))
                    && (q_[i + 1].evt.type == opposite)) {
                    q_.erase(q_.begin() + i + 1);
                }

                q_.erase(q_.begin() + i);
                break;
            }

            case epoc::event_code::focus_gained:
            case epoc::event_code::focus_lost: {
                if ((i + 1 < static_cast<std::int32_t>(q_.size())) && ((q_[i + 1].evt.type == epoc::event_code::focus_gained) || (q_[i + 1].evt.type == epoc::event_code::focus_lost))) {
                    q_.erase(q_.begin() + i + 1);
                    q_.erase(q_.begin() + i);
                } else {
                    i++;
                }

                break;
            }

            case epoc::event_code::switch_on: {
                if (i + 1 < static_cast<std::int32_t>(q_.size()) && (q_[i + 1].evt.type == epoc::event_code::switch_on)) {
                    q_.erase(q_.begin() + i);
                    break;
                }

                i++;
                break;
            }

            default: {
                // 限流：这个日志点以前每条都打（还带 assert），
                // 一个刷屏的 app 能在一秒内写出上千条，Switch 上直接拖垮帧率。
                LOG_ERROR_THROTTLED(SERVICE_WINDOW, q_[i].evt.type, 2,
                    "Unhandled purge of event type: {}", static_cast<int>(q_[i].evt.type));

                i++;
                break;
            }
            }
        }
    }

    event event_fifo::get_event() {
        std::optional<event> evt = get_evt_opt();

        if (!evt) {
            // Create a null event
            return event(0, event_code::null);
        }

        return *evt;
    }

    std::uint32_t redraw_fifo::queue_event(void *owner, const redraw_event &evt, const std::uint16_t pri) {
        const std::lock_guard<std::mutex> guard(lock_);
        eka2l1::rect target_queue_rect(evt.top_left, evt.bottom_right);
        target_queue_rect.transform_from_symbian_rectangle();

        std::size_t limit = q_.size();

        for (std::size_t i = 0; i < limit; i++) {
            eka2l1::rect queued_rect(q_[i].evt.evt_.top_left, q_[i].evt.evt_.bottom_right);
            queued_rect.transform_from_symbian_rectangle();

            if ((q_[i].evt.evt_.handle == evt.handle) && target_queue_rect.contains(queued_rect)) {
                // The new redraw rect contains the old queued redraw rect. Remove it to avoid
                // unneccessary redraws.
                q_.erase(q_.begin() + i);
                limit--;
            }
        }

        redraw_event_full full_event;
        full_event.owner_ = owner;
        full_event.evt_ = evt;

        std::uint32_t id = queue_event_dont_care(full_event);
        q_.back().pri = pri;

        std::stable_sort(q_.begin(), q_.end(),
            [&](const fifo_element &e1, const fifo_element &e2) {
                return e1.pri < e2.pri;
            });

        // Queue a redraw won't directly trigger a notification.
        return id;
    }

    void redraw_fifo::remove_events(void *owner) {
        const std::lock_guard<std::mutex> guard(lock_);
        common::erase_elements(q_, [owner](fifo_element &elem) -> bool {
            return elem.evt.owner_ == owner;
        });
    }
}