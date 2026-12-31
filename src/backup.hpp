#pragma once
#include <string>

struct AppConfig;

class BackupManager {
public:
    static std::string resolve_target_dir(const AppConfig& cfg, const std::string& target);
    static std::string list_json(const AppConfig& cfg, const std::string& target);
    static bool create_backup(const AppConfig& cfg, const std::string& target, std::string& out_file, std::string& err);
    static bool restore_backup(const AppConfig& cfg, const std::string& target, const std::string& filename, std::string& err);
    static bool delete_backup(const AppConfig& cfg, const std::string& target, const std::string& filename);
};
