#pragma once
#include <cstddef>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

struct lua_State;

struct Device {
    std::string id;
    std::string name;
    std::string model;
    std::string area;
};

struct Entity {
    std::string id;
    std::string state;
    std::string device_id;
    std::string name;
    std::string area;
    bool show_in_room = true;
    bool is_dummy = false;
    std::map<std::string, std::string> attrs;
};

struct ExtApiConfig {
    bool enabled = true;
    std::string token;
    std::string export_mode = "all"; // "all" vagy "selected"
    std::set<std::string> export_entities;
};

struct PluginUpdateInfo {
    std::string remote_version;
    std::string download_url;
    bool official = true;
};

struct PluginCatalogItem {
    std::string id;
    std::string name;
    std::string version;
    std::string desc;
    std::string author;
    std::string category;
    std::string download_url;
    std::string repo_url;
    bool official = true;
};

class Engine {
public:
    static constexpr const char* PLUGIN_DIR       = "plugins/installed";
    static constexpr const char* NAMES_FILE       = "config/names.conf";
    static constexpr const char* AREAS_FILE       = "config/areas.conf";
    static constexpr const char* DUMMIES_FILE     = "config/dummies.conf";
    static constexpr const char* PLUGINS_FILE     = "config/plugins.conf";
    static constexpr const char* HA_CONF_FILE     = "config/ha_bridge.conf";
    static constexpr const char* API_CONF_FILE    = "config/wii_api_bridge.conf";
    static constexpr const char* VIRTUAL_DEV      = "dev_virtual";
    static constexpr size_t MAX_ATTRS_PER_ENTITY  = 24;

    using MqttPubFn     = std::function<void(const std::string& topic, const std::string& payload, bool retain)>;
    using StateChangeFn = std::function<void(const std::string& entity_id, const std::string& new_state)>;
    using HttpReqFn     = std::function<bool(const std::string& req_id, const std::string& method,
                                             const std::string& url, const std::string& bearer,
                                             const std::string& body)>;

    Engine();
    ~Engine();

    void set_mqtt_publisher(MqttPubFn fn) { m_mqtt_pub = std::move(fn); }
    void set_state_change_callback(StateChangeFn fn) { m_on_state_change = std::move(fn); }
    void set_http_requester(HttpReqFn fn) { m_http_req = std::move(fn); }
    void reload();
    void force_gc();

    // Helyisegek kezelese
    void load_areas();
    void save_areas() const;
    bool ensure_area(const std::string& name);
    bool add_area(const std::string& name);
    bool rename_area(const std::string& old_name, const std::string& new_name);
    bool delete_area(const std::string& name);
    std::string areas_json() const;

    // Eszkozok / Entitasok
    void load_custom_names();
    void save_custom_names() const;
    bool rename_device(const std::string& id, const std::string& new_name, const std::string& new_area);
    bool update_entity(const std::string& id, const std::string& new_name, int show_in_room_opt, const std::string& new_area = "");

    // Dummy entitasok
    void load_dummies();
    void save_dummies() const;
    std::string add_dummy(const std::string& type, const std::string& raw_id, const std::string& name,
                          const std::string& area, const std::string& initial_state, bool show_in_room);
    bool delete_dummy(const std::string& id);

    // Pluginek ki/be kapcsolasa es kulsos API konfiguracio
    void load_disabled_plugins();
    void save_disabled_plugins() const;
    bool toggle_plugin(const std::string& id);
    bool is_plugin_active(const std::string& id) const;
    bool delete_plugin(const std::string& id);

    // Plugin hibak es frissitesek kezelese
    void set_plugin_error(const std::string& id, const std::string& err);
    void clear_plugin_error(const std::string& id);
    void apply_registry_json(const std::string& json_body, const std::string& status_msg,
                             const std::string& repo_url = "");
    void clear_external_catalog();
    void append_external_registry_json(const std::string& json_body, const std::string& repo_url);
    void set_repo_check_status(const std::string& status_msg);
    void set_ext_repo_check_status(const std::string& status_msg);
    std::string plugin_update_url(const std::string& id) const;
    std::string repo_status_json() const;
    std::string catalog_json(const std::string& official_repo_url,
                             const std::vector<std::string>& external_repos) const;
    size_t plugin_updates_count() const;
    static bool is_valid_plugin_id(const std::string& id);
    static int compare_versions(const std::string& v1, const std::string& v2);

    void load_ext_api_config();
    const ExtApiConfig& ext_api_config() const { return m_ext_api; }
    std::string ext_states_json() const;
    std::string ext_single_state_json(const std::string& id) const;
    bool is_entity_exported(const std::string& id) const;

    // Esemenyek Lua fele
    void on_mqtt_message(const std::string& topic, const std::string& payload);
    void on_tick(long now_sec);
    void on_http_response(const std::string& req_id, int status, const std::string& body);

    int lua_memory_kb() const;
    size_t device_count() const { return m_devices.size(); }
    size_t entity_count() const { return m_entities.size(); }
    size_t plugin_count() const { return m_plugin_count + 1; }

    bool has_entity(const std::string& id) const { return m_entities.find(id) != m_entities.end(); }
    std::string get_entity_state(const std::string& id) const;
    std::string get_entity_attr(const std::string& id, const std::string& key) const;
    void set_entity_attr(const std::string& id, const std::string& key, const std::string& value);
    bool command_entity(const std::string& id, const std::string& cmd, const std::string& value);
    std::string states_json() const;
    std::string devices_json() const;
    std::string plugins_json(bool mqtt_enabled, bool mqtt_running, int mqtt_port, size_t mqtt_clients) const;
    std::string toggle_entity(const std::string& id);
    void set_entity_state(const std::string& id, const std::string& state, bool trigger_lua = true);

    static std::string json_escape(const std::string& s);

private:
    struct PluginMeta {
        std::string name;
        std::string version;
        std::string desc;
        std::string config_panel;
        std::string update_url;
    };

    static int l_register_device(lua_State* L);
    static int l_set_state(lua_State* L);
    static int l_get_state(lua_State* L);
    static int l_mqtt_publish(lua_State* L);
    static int l_http_request(lua_State* L);
    static int l_set_attr(lua_State* L);
    static int l_get_attr(lua_State* L);
    static int l_report_plugin_error(lua_State* L);
    static int l_clear_plugin_error(lua_State* L);
    static int l_ram_free_pct(lua_State* L);

    void dispatch_lua(const char* event_name, const std::string& a, const std::string& b, const std::string& c = "");
    void notify_state_change(const std::string& id, const std::string& value);
    std::string resolve_entity_area(const Entity& e) const;
    static PluginMeta read_plugin_meta(const std::string& path, const std::string& id);
    static std::string sanitize_field(const std::string& s);
    static std::string slugify(const std::string& s);
    static std::vector<PluginCatalogItem> parse_registry_items(
        const std::string& json_body, const std::string& repo_url, bool official);
    void rebuild_plugin_updates_index();

    static Engine* s_instance;
    lua_State* m_lua = nullptr;
    std::vector<std::string> m_areas;
    bool m_areas_file_existed = false;
    std::set<std::string> m_disabled_plugins;
    std::map<std::string, std::string> m_plugin_errors;
    std::map<std::string, PluginUpdateInfo> m_plugin_updates;
    std::vector<PluginCatalogItem> m_official_catalog;
    std::vector<PluginCatalogItem> m_external_catalog;
    std::string m_last_repo_check = "Még nem volt";
    std::string m_repo_check_status = "Várakozik (6 óránként automatikus)";
    std::string m_last_ext_repo_check = "Még nem volt";
    std::string m_ext_repo_check_status = "Nincs külső repó megadva";
    ExtApiConfig m_ext_api;
    std::map<std::string, Device> m_devices;
    std::map<std::string, Entity> m_entities;
    std::map<std::string, std::pair<std::string, std::string>> m_custom_dev_names;
    std::map<std::string, std::string> m_custom_ent_names;
    std::map<std::string, bool> m_custom_ent_vis;
    size_t m_plugin_count = 0;
    bool m_reloading = false;
    int m_eval_depth = 0;
    MqttPubFn m_mqtt_pub;
    StateChangeFn m_on_state_change;
    HttpReqFn m_http_req;
};
