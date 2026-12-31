#pragma once
#include <string>
#include <vector>

struct AppConfig {
    static constexpr const char* CONFIG_DIR  = "config";
    static constexpr const char* CONFIG_FILE = "config/wii-home.conf";

    std::string home_name = "Wii-Home";
    int poll_ms = 2000;
    std::string timezone = "CET-1CEST,M3.5.0,M10.5.0/3";
    std::string language = "hu";

    std::string username = "admin";
    std::string password_hash;
    bool auth_enabled = false;
    std::string active_token;

    // Beepitett MQTT Broker beallitasok
    bool mqtt_enabled = true;
    int mqtt_port = 1883;
    std::string mqtt_user;
    std::string mqtt_pass;

    // Biztonsagi mentes celmappak (SD / USB / Helyi)
    std::string backup_sd_path  = "/mnt/sd/wii-home-backups";
    std::string backup_usb_path = "/mnt/usb/wii-home-backups";

    // Beepitett hivatalos plugin repo + kulso fejlesztoi repok
    static constexpr const char* OFFICIAL_PLUGIN_REPO_URL =
        "https://raw.githubusercontent.com/karolyia79/wii-home-plugins/main/registry.json";
    std::string plugin_repo_url = OFFICIAL_PLUGIN_REPO_URL;
    std::vector<std::string> external_plugin_repos;

    // Wii-Home Core onfrissites (6 orankenti ellenorzes + automatikus telepites)
    std::string core_repo_url = "https://raw.githubusercontent.com/karolyia79/wii-home/main/release.json";
    bool core_auto_update = true;
    bool webui_auto_update = true;

    void load();
    void save() const;
    void apply_timezone() const;

    void set_password(const std::string& plain);
    bool verify_login(const std::string& user, const std::string& plain) const;
    std::string issue_token();
    bool is_token_valid(const std::string& token) const;
    void clear_token();

    std::string to_json() const;

    static std::string hash_password(const std::string& user, const std::string& plain);
};
