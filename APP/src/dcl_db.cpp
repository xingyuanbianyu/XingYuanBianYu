// dcl_db.cpp
#include "dcl_db.h"
#include "../../VFS/include/vfs.h"
#include "dcl_kill.h"
#include <iostream>
#include <sstream>
#include <map>
#include <vector>
#include <thread>
#include <mutex>
#include <chrono>

// =========================================================================
// 🚀 数据库内存模型与实例
// =========================================================================
enum class DBType {
    RELATIONAL, // a: 关系型
    LIST,       // b: 列表
    ARRAY,      // c: 数组
    HASH,       // d: 哈希
    LINKEDLIST, // e: 链表
    MEMORY      // f: 纯内存
};

struct DBInstance {
    std::string ip;
    int port;
    int v_pid;
    DBType type;
    std::string file_path;
    bool is_persistent;

    // 🚀 核心更新：统一数据池，支持任意混合结构
    // a/d 类型可以存 key-value
    // b/c/e 类型可以存 index-value（如 0, 1, 2...）
    std::map<std::string, std::string> data_pool;
    
    bool dirty = false;
    bool is_running = true; // 🚀 防止退出时后台线程访问野指针
    std::mutex db_mutex;
};

static std::map<std::string, DBInstance*> g_db_routing_table;
static std::mutex g_route_mutex;

extern std::map<int, KernelPCB> process_table;
extern int next_v_pid;

static std::string gen_address(int port) {
    return "127.0.0.1:" + std::to_string(port);
}

// 简易序列化与反序列化
static void save_db_to_disk(DBInstance* db) {
    if (!db->is_persistent) return;
    std::string data;
    for (auto& pair : db->data_pool) {
        data += pair.first + "|||" + pair.second + "\n";
    }
    VFS::getInstance().write_file(db->file_path + ".xyo", data);
    db->dirty = false;
}

static void load_db_from_disk(DBInstance* db) {
    if (!db->is_persistent) return;
    std::string data = VFS::getInstance().read_file(db->file_path + ".xyo");
    if (data.rfind("错误:", 0) == 0) return;

    std::stringstream ss(data);
    std::string line;
    while (std::getline(ss, line)) {
        size_t pos = line.find("|||");
        if (pos != std::string::npos) {
            std::string k = line.substr(0, pos);
            std::string v = line.substr(pos + 3);
            db->data_pool[k] = v;
        }
    }
}

// =========================================================================
// 🚀 数据库服务端（后台进程模拟）
// =========================================================================
static void db_service_worker(DBInstance* db) {
    while (true) {
        std::this_thread::sleep_for(std::chrono::seconds(5));
        
        // 🚀 安全退出检查
        if (!db->is_running) break; 

        std::lock_guard<std::mutex> lock(db->db_mutex);
        if (db->dirty) {
            save_db_to_disk(db);
        }
        
        bool killed = true;
        for (auto& pair : process_table) {
            if (pair.second.v_pid == db->v_pid && pair.second.is_running) {
                killed = false; break;
            }
        }
        if (killed) {
            db->is_running = false;
        }
    }
}

// =========================================================================
// 🚀 命令实现
// =========================================================================

std::string db_create_cmd(const std::vector<std::string>& args) {
    if (args.empty()) return "用法: create <a/b/c/d/e/f> [文件名]";
    
    std::string type_str = args[0];
    if (type_str.empty()) return "错误: 类型不能为空字符串";
    
    std::string file_path = (args.size() > 1) ? args[1] : "";
    bool is_persistent = (type_str != "f" && !file_path.empty());

    if (is_persistent) {
        if (!VFS::getInstance().get_node(file_path + ".xyq")) {
            VFS::getInstance().create_file(file_path + ".xyq", "TYPE=" + type_str + "\nVERSION=1.0");
            VFS::getInstance().create_file(file_path + ".xyc", "INDEX_START\nINDEX_END");
            VFS::getInstance().create_file(file_path + ".xyo", "");
        } else {
            return "错误: 该数据库路径已存在。";
        }
    }

    return "成功创建 " + std::string(is_persistent ? "本地数据库 (" + file_path + ")" : "纯内存数据库");
}

std::string db_exec_cmd(const std::vector<std::string>& args) {
    if (args.size() < 1) return "用法: exec <a/b/c/d/e/f> [文件名]";

    std::string type_str = args[0];
    std::string file_path = (args.size() > 1) ? args[1] : "";
    
    DBType type;
    if (type_str == "a") type = DBType::RELATIONAL;
    else if (type_str == "b") type = DBType::LIST;
    else if (type_str == "c") type = DBType::ARRAY;
    else if (type_str == "d") type = DBType::HASH;
    else if (type_str == "e") type = DBType::LINKEDLIST;
    else if (type_str == "f") type = DBType::MEMORY;
    else return "错误: 未知类型";
    
    bool is_persistent = (type != DBType::MEMORY && !file_path.empty());
    if (is_persistent && !VFS::getInstance().get_node(file_path + ".xyq")) {
        return "错误: 本地数据库不存在，请先执行 create 创建。";
    }

    DBInstance* db = new DBInstance();
    db->type = type;
    db->file_path = file_path;
    db->is_persistent = is_persistent;
    load_db_from_disk(db);

    int v_pid = next_v_pid++; 
    int port = 8000 + (v_pid % 1000);
    db->v_pid = v_pid;
    db->port = port;
    db->ip = gen_address(port);

    KernelPCB pcb;
    pcb.v_pid = v_pid;
    pcb.name = "xydb_server_" + std::to_string(port);
    pcb.cmd_name = "xydb";
    pcb.is_running = true;
    process_table[v_pid] = pcb;

    {
        std::lock_guard<std::mutex> lock(g_route_mutex);
        g_db_routing_table[db->ip] = db;
    }

    std::thread(db_service_worker, db).detach();

    return "数据库服务已启动。\nIP: " + db->ip + "\nPID: " + std::to_string(v_pid);
}

static DBInstance* find_db(const std::string& ip) {
    std::lock_guard<std::mutex> lock(g_route_mutex);
    auto it = g_db_routing_table.find(ip);
    if (it != g_db_routing_table.end()) return it->second;
    return nullptr;
}

std::string db_write_cmd(const std::vector<std::string>& args) {
    if (args.size() < 3) return "用法: write <ip:port> <key> <value>";
    DBInstance* db = find_db(args[0]);
    if (!db) return "错误: 找不到该数据库连接";

    std::string key = args[1];
    std::string val = args[2];
    for (size_t i = 3; i < args.size(); ++i) val += " " + args[i];

    std::lock_guard<std::mutex> lock(db->db_mutex);
    
    // 🚀 核心更新：如果是数组/列表类型，支持自动追加
    if (db->type == DBType::ARRAY || db->type == DBType::LIST || db->type == DBType::LINKEDLIST) {
        if (key == "push" || key == "append" || key == "+") {
            key = std::to_string(db->data_pool.size());
        }
    }

    db->data_pool[key] = val;
    db->dirty = true;
    return "写入成功。";
}

std::string db_read_cmd(const std::vector<std::string>& args) {
    if (args.size() < 2) return "用法: read <ip:port> <keyword>";
    DBInstance* db = find_db(args[0]);
    if (!db) return "错误: 找不到该数据库连接";

    std::string keyword = args[1];
    std::string result = "========== 查询结果 ==========\n";
    bool found = false;

    std::lock_guard<std::mutex> lock(db->db_mutex);
    for (auto& pair : db->data_pool) {
        // 关联性模糊匹配：只要 Key 或 Value 包含关键字，就查询出来
        if (keyword.empty() || pair.first.find(keyword) != std::string::npos || pair.second.find(keyword) != std::string::npos) {
            result += "[" + pair.first + "] : " + pair.second + "\n";
            found = true;
        }
    }
    if (!found) result += "(无匹配数据)\n";
    return result;
}

std::string db_del_cmd(const std::vector<std::string>& args) {
    if (args.size() < 2) return "用法: del <ip:port> <keyword>";
    DBInstance* db = find_db(args[0]);
    if (!db) return "错误: 找不到该数据库连接";

    std::string keyword = args[1];
    int count = 0;

    std::lock_guard<std::mutex> lock(db->db_mutex);
    for (auto it = db->data_pool.begin(); it != db->data_pool.end(); ) {
        // 关联性模糊删除
        if (it->first.find(keyword) != std::string::npos || it->second.find(keyword) != std::string::npos) {
            it = db->data_pool.erase(it);
            count++;
        } else {
            ++it;
        }
    }
    if (count > 0) db->dirty = true;
    return "已关联并删除了 " + std::to_string(count) + " 条数据。";
}

std::string db_exit_cmd(const std::vector<std::string>& args) {
    if (args.empty()) return "用法: exit <ip:port>";
    DBInstance* db = find_db(args[0]);
    if (!db) return "错误: 找不到该数据库连接";

    // 强制落盘
    {
        std::lock_guard<std::mutex> lock(db->db_mutex);
        save_db_to_disk(db);
    }

    // 杀死进程
    for (auto& pair : process_table) {
        if (pair.second.v_pid == db->v_pid) {
            pair.second.is_running = false;
            break;
        }
    }

    // 从路由表移除
    {
        std::lock_guard<std::mutex> lock(g_route_mutex);
        g_db_routing_table.erase(args[0]);
    }

    // 🚀 通知后台线程安全退出，释放资源（让后台线程自动 delete，或直接标记防止野指针）
    db->is_running = false;
    
    return "数据库连接已断开，数据已落盘。";
}