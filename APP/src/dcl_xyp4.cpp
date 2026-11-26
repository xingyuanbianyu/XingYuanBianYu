#include "../include/dcl_xyp4.h"
#include "../../VFS/include/vfs.h"
#include "../../DCL/lib/dcl_cmd_registry.h" 
#include <iostream>
#include <vector>
#include <cstring>
#include <sstream>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <thread>
#include <memory>

// 辅助：递归创建 VFS 目录
static bool vfs_ensure_dir(const std::string& vfs_path) {
    std::string norm = VFS::getInstance().normalize_path(vfs_path);
    if (norm.empty() || norm == "/") return true;
    std::stringstream ss(norm);
    std::string seg, cur = "";
    while (std::getline(ss, seg, '/')) {
        if (seg.empty()) continue;
        cur += "/" + seg;
        if (!VFS::getInstance().get_node(cur)) {
            VFS::getInstance().create_directory(cur);
        }
    }
    return true;
}

std::string xyp4_cmd(const std::vector<std::string>& args) {
    if (args.size() < 2) {
        return "用法: xyp4 <输入文件(MP3/WAV)> <输出文件.xyp4>";
    }

    std::string in_path = args[0];
    std::string out_path = args[1];

    std::error_code ec;
    std::filesystem::create_directories(".xyby_tmp", ec);
    std::string abs_tmp_dir = std::filesystem::absolute(".xyby_tmp", ec).string();
    if (ec) abs_tmp_dir = ".xyby_tmp";

    auto now = std::chrono::system_clock::now().time_since_epoch().count();
    std::string unique_id = std::to_string(now) + "_" + std::to_string(std::hash<std::thread::id>{}(std::this_thread::get_id()));
    
    std::string temp_src = abs_tmp_dir + "/xyp4_src_" + unique_id + ".tmp";
    std::string temp_wav = abs_tmp_dir + "/xyp4_out_" + unique_id + ".wav";

    auto cleanup = [&]() {
        std::error_code rm_ec;
        std::filesystem::remove(temp_src, rm_ec);
        std::filesystem::remove(temp_wav, rm_ec);
    };

    auto node = VFS::getInstance().get_node(in_path);
    if (!node) { cleanup(); return "错误: VFS 中找不到源文件 " + in_path; }
    if (node->is_dir) { cleanup(); return "错误: 源路径是一个目录，无法转换。"; }

    const uint64_t MAX_READ_SIZE = 32ULL * 1024 * 1024;
    if (node->size > MAX_READ_SIZE) {
        cleanup();
        return "错误: 文件过大 (" + std::to_string(node->size / 1024 / 1024) + "MB)。VFS 限制读取不能超过 32MB。";
    }

    std::string raw_data = VFS::getInstance().read_file(in_path);

    if (raw_data.size() != node->size) {
        cleanup();
        return "❌ 提取失败：VFS 底层读取文件不完整！\n"
               "预期大小: " + std::to_string(node->size) + " 字节\n"
               "实际读取: " + std::to_string(raw_data.size()) + " 字节\n"
               "原因：底层的 DiskFileSystem 读取跨扇区/大文件时发生截断。";
    }

    if (raw_data.empty()) {
        cleanup();
        return "错误: 源文件为空。";
    }

    // 🚀 终极防御：检查文件头是否错乱
    bool is_corrupt = false;
    if (raw_data.size() > 4) {
        // 如果是一般的 MP3，文件头通常是 ID3 或者 0xFF FB / 0xFF F3
        if (raw_data[0] != 'I' && (unsigned char)raw_data[0] != 0xFF && (unsigned char)raw_data[0] != 0x00) {
            is_corrupt = true;
        }
    }
    if (is_corrupt) {
        cleanup();
        return "❌ 严重错误：VFS 读出的数据格式完全错乱！\n"
               "原因：该文件当初存进 VFS 时，由于文本/二进制转换或底层 Bug 导致内容已被破坏。\n"
               "解决：请重新从网络或宿主机上传一份健康的 MP3 文件。";
    }

    std::ofstream ofs(temp_src, std::ios::binary);
    if (!ofs) { cleanup(); return "错误: 无法创建临时文件。"; }
    ofs.write(raw_data.data(), raw_data.size());
    ofs.close();

    std::string ffmpeg_bin = CommandRegistry::getInstance().find("ffmpeg");
    if (ffmpeg_bin.empty()) ffmpeg_bin = "ffmpeg";

    std::string cmd = "export LD_LIBRARY_PATH=\"$PREFIX/lib:$LD_LIBRARY_PATH\"; \"" + ffmpeg_bin + 
                      "\" -y -i \"" + temp_src + "\" -f wav -acodec pcm_s16le -map_metadata -1 \"" + temp_wav + "\" 2>&1";

    FILE* pipe = popen(cmd.c_str(), "r");
    if (!pipe) { cleanup(); return "错误: 无法执行 ffmpeg 命令。"; }
    
    char buffer[256];
    std::string ffmpeg_out = "";
    int lines = 0;
    // 🚀 终极防御：防止 ffmpeg 报错刷屏把终端塞爆，最多读取 20 行
    while (fgets(buffer, sizeof(buffer), pipe) != nullptr) {
        if (lines < 20) {
            ffmpeg_out += buffer;
        }
        lines++;
    }
    int exit_code = pclose(pipe);

    if (exit_code != 0) {
        cleanup();
        if (lines > 20) ffmpeg_out += "...(省略剩余 " + std::to_string(lines - 20) + " 行报错)\n";
        return "❌ ffmpeg 转换失败。\n\n===== FFmpeg 输出 =====\n" + ffmpeg_out;
    }

    std::ifstream ifs(temp_wav, std::ios::binary | std::ios::ate);
    if (!ifs) { cleanup(); return "错误: 无法读取临时 WAV 文件。"; }

    std::streamsize wav_size = ifs.tellg();
    if (wav_size <= 44) {
        cleanup();
        return "错误: 转换后的 WAV 文件过小。";
    }

    ifs.seekg(0, std::ios::beg);
    char wav_header[44];
    ifs.read(wav_header, 44);

    uint16_t channels = 0;
    uint32_t sample_rate = 0;
    uint16_t bits_per_sample = 0;

    memcpy(&channels, wav_header + 22, 2);
    memcpy(&sample_rate, wav_header + 24, 4);
    memcpy(&bits_per_sample, wav_header + 34, 2);

    if (channels == 0) channels = 2;
    if (sample_rate == 0) sample_rate = 44100;
    if (bits_per_sample == 0) bits_per_sample = 16;

    ifs.seekg(44, std::ios::beg); 
    std::vector<char> pcm_data(wav_size - 44);
    ifs.read(pcm_data.data(), pcm_data.size());
    ifs.close();

    cleanup();

    if (pcm_data.empty()) return "错误: 提取的 PCM 数据为空！";

    Xyp4Header header;
    memcpy(header.magic, "XYP4", 4);
    header.sample_rate = sample_rate;
    header.channels = channels;
    header.bit_depth = bits_per_sample;
    
    uint32_t block_align = channels * (bits_per_sample / 8);
    header.total_samples = (block_align > 0) ? (pcm_data.size() / block_align) : 0;

    std::string out_data;
    out_data.append((char*)&header, sizeof(header));
    out_data.append(pcm_data.data(), pcm_data.size());

    size_t last_slash = out_path.find_last_of('/');
    if (last_slash != std::string::npos) {
        std::string parent = out_path.substr(0, last_slash);
        if (!parent.empty()) vfs_ensure_dir(parent);
    }

    auto out_node = VFS::getInstance().get_node(out_path);
    std::string write_err;
    bool is_new_file = false;

    if (out_node) {
        write_err = VFS::getInstance().write_file(out_path, out_data);
    } else {
        write_err = VFS::getInstance().create_file(out_path, out_data);
        is_new_file = true;
    }

    if (!write_err.empty()) return "错误: 写入 VFS 失败 - " + write_err;

    if (is_new_file) {
        std::string parent_dir = "/";
        size_t pos = out_path.find_last_of('/');
        if (pos != std::string::npos) {
            parent_dir = out_path.substr(0, pos);
            if (parent_dir.empty()) parent_dir = "/";
        }
        ResourceInfo parent_info = VFS::getInstance().get_resource_info_dynamic(parent_dir);
        ResourceInfo info;
        info.type = parent_info.type;
        info.perms = parent_info.perms;
        info.domain_id = parent_info.domain_id;
        info.group_id = parent_info.group_id;
        info.owner_id = VFS::getInstance().get_effective_owner(); 
        VFS::getInstance().set_resource_info(out_path, info);
    }

    double duration_sec = (sample_rate > 0) ? (double)header.total_samples / sample_rate : 0.0;

    return "🎉 转换成功！格式: " + std::to_string(sample_rate) + "Hz/" 
           + std::to_string(channels) + "声道, 总时长约 " 
           + std::to_string((int)duration_sec) + " 秒。";
}