// dcl_db.h
#pragma once
#include <string>
#include <vector>
#include <map>

// 供 CLI 调用的六大命令
std::string db_create_cmd(const std::vector<std::string>& args);
std::string db_exec_cmd(const std::vector<std::string>& args);
std::string db_read_cmd(const std::vector<std::string>& args);
std::string db_write_cmd(const std::vector<std::string>& args);
std::string db_del_cmd(const std::vector<std::string>& args);
std::string db_exit_cmd(const std::vector<std::string>& args);