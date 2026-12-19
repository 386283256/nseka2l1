/*
 * Copyright (c) 2018 EKA2L1 Team.
 * 
 * This file is part of EKA2L1 project 
 * (see bentokun.github.com/EKA2L1).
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

#include <system/devices.h>
#include <system/installation/rpkg.h>
#include <system/software.h>

#include <loader/rom.h>

#include <vfs/vfs.h>

#include <common/algorithm.h>
#include <common/cvt.h>
#include <common/fileutils.h>
#include <common/log.h>
#include <common/path.h>
#include <common/platform.h>
#include <common/pystr.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <unordered_set>
#include <vector>

namespace eka2l1::loader {
    bool should_install_requires_additional_rpkg(const std::string &path) {
        common::ro_std_file_stream rom_file_stream(path, true);

        if (!rom_file_stream.valid()) {
            return false;
        }

        auto rom_parse = load_rom(reinterpret_cast<common::ro_stream *>(&rom_file_stream));
        if (!rom_parse.has_value()) {
            return false;
        }

        if (rom_parse->header.rom_base != loader::EKA1_ROM_BASE) {
            return true;
        }

        // Device information usually resides in ROFS. If it's in ROM likely there's no ROFS
        std::optional<rom_entry> rentry = rom_parse->burn_tree_find_entry("z:\\system\\versions\\sw.txt");
        if (rentry.has_value()) {
            return false;
        }

        return true;
    }

    static bool extract_file(const std::string &devices_rom_path, FILE *parent, rpkg_entry &ent,
        const std::size_t total, std::size_t &bytes_read, std::unordered_set<std::string> &created_dirs, std::vector<char> &buffers,
        progress_changed_callback progress_cb, cancel_requested_callback cancel_cb) {
        std::string file_full_relative = common::ucs2_to_utf8(ent.path.substr(3));
        std::transform(file_full_relative.begin(), file_full_relative.end(), file_full_relative.begin(),
            [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });

        std::string real_path = add_path(add_path(devices_rom_path, "/temp/"), file_full_relative);

        std::string dir = eka2l1::file_directory(real_path);
        if (created_dirs.insert(dir).second) {
            common::create_directories(dir);
        }

        FILE *wf = common::open_c_file(real_path, "wb");

        if (!wf) {
            LOG_INFO(SYSTEM, "Skipping with real path: {}, dir: {}", real_path, dir);
            return false;
        }

        // Reuse heap buffers across all entries, including the output FILE buffer.
        const std::size_t chunk = buffers.size() / 2;
        char *temp = buffers.data();
        setvbuf(wf, temp + chunk, _IOFBF, chunk);
        std::uint64_t left = ent.data_size;
        bool failed = false;
        std::size_t last_cb_bytes = bytes_read;

        while (left) {
            if (progress_cb && (bytes_read - last_cb_bytes >= (256 * 1024))) {
                last_cb_bytes = bytes_read;
                progress_cb(bytes_read, total);
            }

            if (cancel_cb && cancel_cb()) {
                failed = true;
                break;
            }

            const std::size_t take = std::min<std::uint64_t>(left, chunk);

            if (fread(temp, 1, take, parent) != static_cast<std::size_t>(take)) {
                failed = true;
                break;
            }

            if (fwrite(temp, 1, take, wf) != static_cast<std::size_t>(take)) {
                failed = true;
                break;
            }

            left -= take;
            bytes_read += static_cast<std::size_t>(take);
        }

        return fclose(wf) == 0 && !failed;
    }

    device_installation_error install_rom(device_manager *dvcmngr, const std::string &path, const std::string &rom_resident_path, const std::string &drives_z_resident_path, progress_changed_callback progress_cb, cancel_requested_callback cancel_cb) {
        const std::string temp_z_path = eka2l1::add_path(drives_z_resident_path, "temp\\");
        common::ro_std_file_stream rom_file_stream(path, true);
        progress_changed_callback wrapped_cb_1 = nullptr;

        if (progress_cb) {
            wrapped_cb_1 = [progress_cb](const std::size_t taked, const std::size_t total) {
                progress_cb(taked / 3, total);
            };
        }

        const bool err = loader::dump_rom_files(reinterpret_cast<common::ro_stream *>(&rom_file_stream), temp_z_path, wrapped_cb_1, cancel_cb);

        if (!err) {
            common::delete_folder(temp_z_path);
            return device_installation_rom_file_corrupt;
        }

        if (progress_cb) {
            progress_cb(1, 3);
        }

        epocver ver = determine_rpkg_symbian_version(temp_z_path);

        std::string manufacturer;
        std::string firmcode;
        std::string model;

        if (!determine_rpkg_product_info(temp_z_path, manufacturer, firmcode, model)) {
            LOG_ERROR(SYSTEM, "Revert all changes");
            eka2l1::common::delete_folder(temp_z_path);

            return device_installation_determine_product_failure;
        }

        if (dvcmngr->get(firmcode)) {
            LOG_ERROR(SYSTEM, "The device already exists, revert all changes");
            eka2l1::common::delete_folder(temp_z_path);

            return device_installation_already_exist;
        }

        auto firmcode_low = common::lowercase_string(firmcode);

        // Rename temp folder to its product code
        eka2l1::common::move_file(temp_z_path, add_path(drives_z_resident_path, firmcode_low + "\\"));
        const add_device_error err_adddvc = dvcmngr->add_new_device(firmcode, model, manufacturer, ver, 0);

        if (err_adddvc != add_device_none) {
            LOG_ERROR(SYSTEM, "This device ({}) failed to be install, revert all changes", firmcode);
            common::delete_folder(add_path(drives_z_resident_path, firmcode_low + "\\"));

            return device_installation_general_failure;
        }

        if (progress_cb) {
            progress_cb(2, 3);
        }

        const std::string rom_path = add_path(rom_resident_path, firmcode_low + "\\");
        common::create_directories(rom_path);

        eka2l1::common::copy_file(path, eka2l1::add_path(rom_path, "SYM.ROM"), true);

        if (progress_cb) {
            progress_cb(3, 3);
        }

        return device_installation_none;
    }

    device_installation_error install_rpkg(device_manager *dvcmngr, const std::string &path, const std::string &devices_rom_path,
        std::string &firmware_code_ret, progress_changed_callback progress_cb, cancel_requested_callback cancel_cb) {
        FILE *f = common::open_c_file(path.data(), "rb");

        if (!f) {
            return device_installation_not_exist;
        }

        // 用 512KB 大缓冲减少 Switch SD 卡上频繁小块 fread 的 IPC 次数
        std::vector<char> io_buf(512 * 1024);
        setvbuf(f, io_buf.data(), _IOFBF, io_buf.size());

        fseek(f, 0, SEEK_END);

        // Total steps is 10. For progress reporting.
        const auto end = ftell(f);
        if (end < 24) {
            fclose(f);
            return device_installation_insufficent;
        }
        const std::size_t archive_size = end;
        const std::size_t total_size = archive_size * 10 / 9;

        fseek(f, 0, SEEK_SET);

        rpkg_header header;

        std::size_t total_read_size = 0;

        if (fread(&header.magic, 4, 4, f) != 4) {
            fclose(f);
            return device_installation_insufficent;
        }

        total_read_size = 16;
        std::uint8_t is_ver_one = 1;

        if ((header.magic[0] == 'R') && (header.magic[1] == 'P') && (header.magic[2] == 'K')) {
            switch (header.magic[3]) {
            case 'G':
                is_ver_one = 1;
                break;

            case '2':
                is_ver_one = 0;
                break;

            default:
                fclose(f);
                return device_installation_rpkg_corrupt;
            }
        }

        total_read_size += fread(&header.major_rom, 1, 1, f);
        total_read_size += fread(&header.minor_rom, 1, 1, f);
        total_read_size += fread(&header.build_rom, 1, 2, f);
        total_read_size += fread(&header.count, 1, 4, f);

        header.machine_uid = 0;
        header.header_size = 0;

        if (!is_ver_one) {
            total_read_size += fread(&header.header_size, 1, 4, f);
            total_read_size += fread(&header.machine_uid, 1, 4, f);
        } else {
            header.header_size = 24;
        }

        if (total_read_size != header.header_size) {
            fclose(f);
            return device_installation_rpkg_corrupt;
        }

        std::unordered_set<std::string> created_dirs;
        created_dirs.reserve(512);
        std::size_t bytes_read = header.header_size;
        std::size_t last_cb_bytes = 0;

        std::vector<char> buffers(512 * 1024);
        bool failed = false;
        while (bytes_read < archive_size) {
            failed = true;
            total_read_size = 0;

            rpkg_entry entry;

            total_read_size += fread(&entry.attrib, 1, 8, f);
            total_read_size += fread(&entry.time, 1, 8, f);
            total_read_size += fread(&entry.path_len, 1, 8, f);

            if (total_read_size != 24) {
                break;
            }

            if (entry.path_len < 3 || entry.path_len > 1024)
                break;
            entry.path.resize(entry.path_len);

            total_read_size = 0;

            total_read_size += fread(entry.path.data(), 1, entry.path_len * 2, f);
            total_read_size += fread(&entry.data_size, 1, 8, f);

            if (total_read_size != entry.path_len * 2 + 8) {
                break;
            }

            bytes_read += 24 + total_read_size;
            if (bytes_read > archive_size || entry.data_size > archive_size - bytes_read)
                break;
            if (entry.path.back() == u'\0')
                entry.path.pop_back();
            if (entry.path.size() <= 3)
                break;
            auto relative = entry.path.substr(3);
            std::replace(relative.begin(), relative.end(), u'\\', u'/');
            if (relative.empty() || relative.front() == u'/' ||
                relative.find(u':') != std::u16string::npos ||
                relative.find(u'\0') != std::u16string::npos ||
                (u"/" + relative + u"/").find(u"/../") != std::u16string::npos)
                break;

            // 一个完整固件有几千个文件，逐个打 INFO 会把日志写成几 MB，
            // 在 Switch 上光是往 SD 卡写日志就明显拖慢首次安装。降到 TRACE。
            LOG_TRACE(SYSTEM, "Extracting: {}", common::ucs2_to_utf8(entry.path));

            if (!extract_file(devices_rom_path, f, entry, total_size, bytes_read, created_dirs, buffers, progress_cb, cancel_cb)) {
                break;
            }
            failed = false;

            if (progress_cb && (bytes_read - last_cb_bytes >= (256 * 1024))) {
                last_cb_bytes = bytes_read;
                progress_cb(bytes_read, total_size);
            }
        }

        fclose(f);

        const std::string folder_extracted = add_path(devices_rom_path, "temp\\");

        if (failed || bytes_read != archive_size || (cancel_cb && cancel_cb())) {
            common::delete_folder(folder_extracted);
            return device_installation_general_failure;
        }

        if (progress_cb) {
            progress_cb(9, 10);
        }

        epocver ver = determine_rpkg_symbian_version(folder_extracted);

        std::string manufacturer;
        std::string firmcode;
        std::string model;

        if (!determine_rpkg_product_info(folder_extracted, manufacturer, firmcode, model)) {
            LOG_ERROR(SYSTEM, "Revert all changes");
            common::delete_folder(folder_extracted);

            return device_installation_determine_product_failure;
        }

        if (firmcode.empty() || firmcode == "." || firmcode == ".." ||
            firmcode.find_first_of("/\\:") != std::string::npos ||
            common::lowercase_string(firmcode) == "temp") {
            common::delete_folder(folder_extracted);
            return device_installation_determine_product_failure;
        }
        if (dvcmngr->get(firmcode)) {
            LOG_ERROR(SYSTEM, "The device already exists, revert all changes");
            common::delete_folder(folder_extracted);

            return device_installation_already_exist;
        }

        auto firmcode_low = common::lowercase_string(firmcode);
        firmware_code_ret = firmcode_low;

        // Rename temp folder to its product code
        if (!eka2l1::common::move_file(folder_extracted, add_path(devices_rom_path, firmcode_low + "\\")))
            return device_installation_general_failure;
        const add_device_error err_adddvc = dvcmngr->add_new_device(firmcode, model, manufacturer, ver, header.machine_uid);

        if (err_adddvc != add_device_none) {
            LOG_ERROR(SYSTEM, "This device ({}) failed to be install, revert all changes", firmcode);
            common::delete_folder(add_path(devices_rom_path, firmcode_low + "\\"));

            return device_installation_general_failure;
        }

        if (progress_cb) {
            progress_cb(10, 10);
        }

        return device_installation_none;
    }
}
