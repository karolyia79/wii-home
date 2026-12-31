#include "config.hpp"
#include "engine.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace {
std::string simple_hash(const std::string& input) {
    uint64_t h1 = 14695981039346656037ULL;
    uint64_t h2 = 1099511628211ULL;
    for (int round = 0; round < 64; ++round) {
        for (unsigned char c : input) {
            h1 ^= static_cast<uint64_t>(c) + static_cast<uint64_t>(round);
            h1 *= 1099511628211ULL;
            h2 ^= (h1 >> 13) ^ static_cast<uint64_t>(c);
            h2 *= 14695981039346656037ULL;
        }
    }
    char buf[33];
    snprintf(buf, sizeof(buf), "%016llx%016llx",
             static_cast<unsigned long long>(h1),
             static_cast<unsigned long long>(h2));
    return std::string(buf);
}
} // namespace

void AppConfig::apply_timezone() const {
    if (timezone.empty() || timezone == "SYSTEM") {
        unsetenv("TZ");
    } else {
        setenv("TZ", timezone.c_str(), 1);
    }
    tzset();
}

std::string AppConfig::hash_password(const std::string& user, const std::string& plain) {
    return simple_hash("wii-home-salt::" + user + "::" + plain);
}

void AppConfig::set_password(const std::string& plain) {
    password_hash = hash_password(username, plain);
}

bool AppConfig::verify_login(const std::string& user, const std::string& plain) const {
    return user == username && hash_password(user, plain) == password_hash;
}

std::string AppConfig::issue_token() {
    std::ostringstream oss;
    oss << std::time(nullptr) << ":" << username << ":" << password_hash;
    active_token = simple_hash(oss.str());
    return active_token;
}

bool AppConfig::is_token_valid(const std::string& token) const {
    if (!auth_enabled) return true;
    return !active_token.empty() && token == active_token;
}

void AppConfig::clear_token() {
    active_token.clear();
}

void AppConfig::load() {
    password_hash = hash_password(username, "admin");
    external_plugin_repos.clear();
    std::ifstream in(CONFIG_FILE);
    if (!in.is_open()) {
        apply_timezone();
        save();
        return;
    }
    std::string line;
    while (std::getline(in, line)) {
        auto pos = line.find('=');
        if (pos == std::string::npos) continue;
        std::string k = line.substr(0, pos);
        std::string v = line.substr(pos + 1);
        if (k == "home_name" && !v.empty()) home_name = v;
        else if (k == "poll_ms") {
            int ms = std::atoi(v.c_str());
            if (ms >= 500 && ms <= 60000) poll_ms = ms;
        }
        else if (k == "timezone" && !v.empty()) timezone = v;
        else if (k == "language" && (v == "hu" || v == "en")) language = v;
        else if (k == "username" && !v.empty()) username = v;
        else if (k == "password_hash" && !v.empty()) password_hash = v;
        else if (k == "auth_enabled") auth_enabled = (v == "1" || v == "true");
        else if (k == "mqtt_enabled") mqtt_enabled = (v == "1" || v == "true");
        else if (k == "mqtt_port") {
            int p = std::atoi(v.c_str());
            if (p >= 1024 && p <= 65535) mqtt_port = p;
        }
        else if (k == "mqtt_user") mqtt_user = v;
        else if (k == "mqtt_pass") mqtt_pass = v;
        else if (k == "backup_sd_path" && !v.empty()) backup_sd_path = v;
        else if (k == "backup_usb_path" && !v.empty()) backup_usb_path = v;
        else if (k == "plugin_repo_url" && !v.empty()) plugin_repo_url = v;
        else if (k == "external_plugin_repo" && !v.empty()) {
            if (external_plugin_repos.size() < 8 &&
                std::find(external_plugin_repos.begin(), external_plugin_repos.end(), v) == external_plugin_repos.end()) {
                external_plugin_repos.push_back(v);
            }
        }
        else if (k == "core_repo_url") core_repo_url = v;
        else if (k == "core_auto_update") core_auto_update = (v == "1" || v == "true");
        else if (k == "webui_auto_update") webui_auto_update = (v == "1" || v == "true");
    }
    apply_timezone();
}

void AppConfig::save() const {
    fs::create_directories(CONFIG_DIR);
    std::ofstream out(CONFIG_FILE, std::ios::trunc);
    out << "home_name=" << home_name << "\n";
    out << "poll_ms=" << poll_ms << "\n";
    out << "timezone=" << timezone << "\n";
    out << "language=" << language << "\n";
    out << "username=" << username << "\n";
    out << "password_hash=" << password_hash << "\n";
    out << "auth_enabled=" << (auth_enabled ? "1" : "0") << "\n";
    out << "mqtt_enabled=" << (mqtt_enabled ? "1" : "0") << "\n";
    out << "mqtt_port=" << mqtt_port << "\n";
    out << "mqtt_user=" << mqtt_user << "\n";
    out << "mqtt_pass=" << mqtt_pass << "\n";
    out << "backup_sd_path=" << backup_sd_path << "\n";
    out << "backup_usb_path=" << backup_usb_path << "\n";
    out << "plugin_repo_url=" << (plugin_repo_url.empty() ? OFFICIAL_PLUGIN_REPO_URL : plugin_repo_url) << "\n";
    for (const auto& er : external_plugin_repos) {
        if (!er.empty()) out << "external_plugin_repo=" << er << "\n";
    }
    out << "core_repo_url=" << core_repo_url << "\n";
    out << "core_auto_update=" << (core_auto_update ? "1" : "0") << "\n";
    out << "webui_auto_update=" << (webui_auto_update ? "1" : "0") << "\n";
}

std::string AppConfig::to_json() const {
    char buf[2304];
    snprintf(buf, sizeof(buf),
             "{\"home_name\":\"%s\",\"poll_ms\":%d,\"timezone\":\"%s\",\"language\":\"%s\",\"username\":\"%s\",\"auth_enabled\":%s,"
             "\"mqtt_enabled\":%s,\"mqtt_port\":%d,\"mqtt_user\":\"%s\","
             "\"backup_sd_path\":\"%s\",\"backup_usb_path\":\"%s\",\"plugin_repo_url\":\"%s\","
             "\"core_repo_url\":\"%s\",\"core_auto_update\":%s,\"webui_auto_update\":%s}",
             Engine::json_escape(home_name).c_str(),
             poll_ms,
             Engine::json_escape(timezone).c_str(),
             Engine::json_escape(language).c_str(),
             Engine::json_escape(username).c_str(),
             auth_enabled ? "true" : "false",
             mqtt_enabled ? "true" : "false",
             mqtt_port,
             Engine::json_escape(mqtt_user).c_str(),
             Engine::json_escape(backup_sd_path).c_str(),
             Engine::json_escape(backup_usb_path).c_str(),
             Engine::json_escape(plugin_repo_url).c_str(),
             Engine::json_escape(core_repo_url).c_str(),
             core_auto_update ? "true" : "false",
             webui_auto_update ? "true" : "false");
    return std::string(buf);
}
