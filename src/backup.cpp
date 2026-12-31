#include "backup.hpp"
#include "config.hpp"
#include "engine.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <vector>

namespace fs = std::filesystem;

namespace {
bool is_safe_filename(const std::string& name) {
    if (name.empty() || name.find("..") != std::string::npos ||
        name.find('/') != std::string::npos || name.find('\\') != std::string::npos) {
        return false;
    }
    return name.size() > 7 && name.substr(name.size() - 7) == ".tar.gz";
}
} // namespace

std::string BackupManager::resolve_target_dir(const AppConfig& cfg, const std::string& target) {
    if (target == "sd")  return cfg.backup_sd_path;
    if (target == "usb") return cfg.backup_usb_path;
    return "backups";
}

std::string BackupManager::list_json(const AppConfig& cfg, const std::string& target) {
    std::string dir = resolve_target_dir(cfg, target);
    std::error_code ec;
    bool exists = fs::exists(dir, ec) && fs::is_directory(dir, ec);

    std::vector<std::pair<std::string, uintmax_t>> items;
    if (exists) {
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            if (entry.is_regular_file(ec)) {
                std::string name = entry.path().filename().string();
                if (is_safe_filename(name)) {
                    items.push_back({name, entry.file_size(ec)});
                }
            }
        }
        std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
            return a.first > b.first;
        });
    }

    std::string json = "{\"target\":\"" + Engine::json_escape(target) + "\""
                       ",\"path\":\"" + Engine::json_escape(dir) + "\""
                       ",\"available\":" + (exists ? "true" : "false") +
                       ",\"files\":[";
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0) json += ",";
        char kb[32];
        snprintf(kb, sizeof(kb), "%.1f", items[i].second / 1024.0);
        json += "{\"name\":\"" + Engine::json_escape(items[i].first) + "\",\"size_kb\":" + kb + "}";
    }
    json += "]}";
    return json;
}

bool BackupManager::create_backup(const AppConfig& cfg, const std::string& target, std::string& out_file, std::string& err) {
    std::string dir = resolve_target_dir(cfg, target);
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        err = "A celmappa nem hozhato letre (nincs csatolva az SD/USB?): " + dir;
        return false;
    }

    std::time_t now = std::time(nullptr);
    char ts[32];
    std::strftime(ts, sizeof(ts), "%Y%m%d_%H%M%S", std::localtime(&now));
    out_file = std::string("wiihome_backup_") + ts + ".tar.gz";
    std::string full_path = dir + "/" + out_file;

    std::string cmd = "tar -czf \"" + full_path + "\" config plugins/installed 2>/dev/null";
    int rc = std::system(cmd.c_str());
    if (rc != 0) {
        err = "tar archivum letrehozasa sikertelen (kod: " + std::to_string(rc) + ")";
        return false;
    }
    return true;
}

bool BackupManager::restore_backup(const AppConfig& cfg, const std::string& target, const std::string& filename, std::string& err) {
    if (!is_safe_filename(filename)) {
        err = "Ervenytelen fajlnev.";
        return false;
    }
    std::string full_path = resolve_target_dir(cfg, target) + "/" + filename;
    std::error_code ec;
    if (!fs::exists(full_path, ec)) {
        err = "A mentett fajl nem talalhato.";
        return false;
    }
    std::string cmd = "tar -xzf \"" + full_path + "\" 2>/dev/null";
    int rc = std::system(cmd.c_str());
    if (rc != 0) {
        err = "Visszaallitas sikertelen (kod: " + std::to_string(rc) + ")";
        return false;
    }
    return true;
}

bool BackupManager::delete_backup(const AppConfig& cfg, const std::string& target, const std::string& filename) {
    if (!is_safe_filename(filename)) return false;
    std::error_code ec;
    return fs::remove(resolve_target_dir(cfg, target) + "/" + filename, ec);
}
