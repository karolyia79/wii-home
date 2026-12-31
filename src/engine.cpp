#include "engine.hpp"
#include "sysinfo.hpp"
#include "updater.hpp"
#include <algorithm>
#include <cctype>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

extern "C" {
#include "lua.h"
#include "lualib.h"
#include "lauxlib.h"
}

namespace fs = std::filesystem;

Engine* Engine::s_instance = nullptr;

namespace {
const char* kLuaHookPrelude = R"LUA(
__hooks = { on_toggle = {}, on_mqtt_message = {}, on_tick = {}, on_http = {}, on_command = {} }
__current_plugin_id = ""
function on_event(name, fn)
    if __hooks[name] and type(fn) == "function" then
        table.insert(__hooks[name], { fn = fn, plugin = __current_plugin_id })
    end
end
function __dispatch(name, a, b, c)
    local list = __hooks[name]
    if list then
        for i = 1, #list do
            local item = list[i]
            local ok, err = pcall(item.fn, a, b, c)
            if not ok then
                local msg = name .. " hiba: " .. tostring(err)
                print("[LUA HOOK HIBA] (" .. tostring(item.plugin) .. ") " .. msg)
                if report_plugin_error and item.plugin and item.plugin ~= "" then
                    report_plugin_error(item.plugin, msg)
                end
            end
        end
    end
    local g = _G[name]
    if type(g) == "function" then
        local ok, err = pcall(g, a, b, c)
        if not ok then print("[LUA GLOBAL HIBA] " .. name .. ": " .. tostring(err)) end
    end
end
)LUA";

std::string trim_copy(const std::string& s) {
    size_t l = 0, r = s.size();
    while (l < r && std::isspace(static_cast<unsigned char>(s[l]))) ++l;
    while (r > l && std::isspace(static_cast<unsigned char>(s[r - 1]))) --r;
    return s.substr(l, r - l);
}
} // namespace

Engine::Engine() {
    s_instance = this;
}

Engine::~Engine() {
    if (m_lua) lua_close(m_lua);
    s_instance = nullptr;
}

std::string Engine::sanitize_field(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c == '|' || c == '\n' || c == '\r') c = ' ';
    }
    return out;
}

std::string Engine::slugify(const std::string& s) {
    static const std::pair<const char*, char> kMap[] = {
        {"á",'a'},{"Á",'a'},{"é",'e'},{"É",'e'},{"í",'i'},{"Í",'i'},
        {"ó",'o'},{"Ó",'o'},{"ö",'o'},{"Ö",'o'},{"ő",'o'},{"Ő",'o'},
        {"ú",'u'},{"Ú",'u'},{"ü",'u'},{"Ü",'u'},{"ű",'u'},{"Ű",'u'}
    };
    std::string ascii;
    ascii.reserve(s.size());
    for (size_t i = 0; i < s.size(); ) {
        bool matched = false;
        for (const auto& [utf, rep] : kMap) {
            size_t ulen = std::char_traits<char>::length(utf);
            if (i + ulen <= s.size() && s.compare(i, ulen, utf) == 0) {
                ascii.push_back(rep);
                i += ulen;
                matched = true;
                break;
            }
        }
        if (!matched) {
            ascii.push_back(s[i]);
            ++i;
        }
    }

    std::string out;
    bool prev_us = false;
    for (unsigned char c : ascii) {
        if (std::isalnum(c)) {
            out.push_back(static_cast<char>(std::tolower(c)));
            prev_us = false;
        } else if (!prev_us && !out.empty()) {
            out.push_back('_');
            prev_us = true;
        }
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    if (out.empty()) out = "dummy";
    return out;
}

void Engine::notify_state_change(const std::string& id, const std::string& value) {
    if (m_reloading || !m_on_state_change || m_eval_depth >= 4) return;
    ++m_eval_depth;
    m_on_state_change(id, value);
    --m_eval_depth;
}

std::string Engine::resolve_entity_area(const Entity& e) const {
    if (!e.area.empty()) return e.area;
    auto it = m_devices.find(e.device_id);
    if (it != m_devices.end() && !it->second.area.empty()) return it->second.area;
    return "Nincs megadva";
}

Engine::PluginMeta Engine::read_plugin_meta(const std::string& path, const std::string& id) {
    PluginMeta meta;
    meta.name = id + ".lua";
    meta.version = "Lua";
    std::ifstream in(path);
    std::string line;
    int count = 0;
    while (count < 14 && std::getline(in, line)) {
        ++count;
        std::string t = trim_copy(line);
        if (t.rfind("-- @name:", 0) == 0)         meta.name = trim_copy(t.substr(9));
        else if (t.rfind("-- @version:", 0) == 0) meta.version = trim_copy(t.substr(12));
        else if (t.rfind("-- @desc:", 0) == 0)    meta.desc = trim_copy(t.substr(9));
        else if (t.rfind("-- @config_panel:", 0) == 0) meta.config_panel = trim_copy(t.substr(17));
        else if (t.rfind("-- @update_url:", 0) == 0)   meta.update_url   = trim_copy(t.substr(15));
    }
    return meta;
}

// --- PLUGINEK KI/BE KAPCSOLASA ES EXT API ---
void Engine::load_disabled_plugins() {
    m_disabled_plugins.clear();
    std::ifstream in(PLUGINS_FILE);
    if (!in.is_open()) return;
    std::string line;
    while (std::getline(in, line)) {
        auto pos = line.find('=');
        if (pos == std::string::npos) continue;
        std::string k = trim_copy(line.substr(0, pos));
        std::string v = trim_copy(line.substr(pos + 1));
        if (k == "disabled" && !v.empty()) {
            m_disabled_plugins.insert(v);
        }
    }
}

void Engine::save_disabled_plugins() const {
    fs::create_directories("config");
    std::ofstream out(PLUGINS_FILE, std::ios::trunc);
    for (const auto& id : m_disabled_plugins) {
        out << "disabled=" << sanitize_field(id) << "\n";
    }
}

bool Engine::toggle_plugin(const std::string& id) {
    if (id.empty() || id == "mqtt_broker") return false;
    std::string path = std::string(PLUGIN_DIR) + "/" + id + ".lua";
    std::error_code ec;
    if (!fs::exists(path, ec)) return false;

    if (m_disabled_plugins.count(id)) {
        m_disabled_plugins.erase(id);
    } else {
        m_disabled_plugins.insert(id);
    }
    save_disabled_plugins();
    reload();
    return true;
}

bool Engine::is_plugin_active(const std::string& id) const {
    if (m_disabled_plugins.count(id)) return false;
    std::error_code ec;
    return fs::exists(std::string(PLUGIN_DIR) + "/" + id + ".lua", ec);
}

void Engine::set_plugin_error(const std::string& id, const std::string& err) {
    if (id.empty()) return;
    if (err.empty()) {
        m_plugin_errors.erase(id);
    } else {
        m_plugin_errors[id] = err;
    }
}

void Engine::clear_plugin_error(const std::string& id) {
    m_plugin_errors.erase(id);
}

int Engine::compare_versions(const std::string& v1, const std::string& v2) {
    auto parse = [](const std::string& s) {
        std::vector<int> nums;
        size_t i = 0;
        while (i < s.size()) {
            while (i < s.size() && !std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
            if (i >= s.size()) break;
            int val = 0;
            while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
                val = val * 10 + (s[i] - '0');
                ++i;
            }
            nums.push_back(val);
        }
        return nums;
    };
    auto a = parse(v1);
    auto b = parse(v2);
    size_t n = std::max(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        int va = (i < a.size()) ? a[i] : 0;
        int vb = (i < b.size()) ? b[i] : 0;
        if (va != vb) return (va > vb) ? 1 : -1;
    }
    return 0;
}

bool Engine::is_valid_plugin_id(const std::string& id) {
    if (id.empty() || id.size() > 48 || id == "mqtt_broker") return false;
    for (unsigned char c : id) {
        if (!std::isalnum(c) && c != '_' && c != '-') return false;
    }
    return true;
}

void Engine::set_repo_check_status(const std::string& status_msg) {
    std::time_t now = std::time(nullptr);
    char ts[32] = "";
    if (std::tm* tm_now = std::localtime(&now)) {
        std::strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", tm_now);
    }
    m_last_repo_check = ts;
    m_repo_check_status = status_msg;
}

void Engine::set_ext_repo_check_status(const std::string& status_msg) {
    std::time_t now = std::time(nullptr);
    char ts[32] = "";
    if (std::tm* tm_now = std::localtime(&now)) {
        std::strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", tm_now);
    }
    m_last_ext_repo_check = ts;
    m_ext_repo_check_status = status_msg;
}

std::vector<PluginCatalogItem> Engine::parse_registry_items(
    const std::string& json_body, const std::string& repo_url, bool official) {
    std::vector<PluginCatalogItem> items;
    std::set<std::string> seen;

    auto find_json_str = [](const std::string& obj, const char* key) -> std::string {
        std::string needle = std::string("\"") + key + "\"";
        auto pos = obj.find(needle);
        if (pos == std::string::npos) return "";
        pos = obj.find(':', pos + needle.size());
        if (pos == std::string::npos) return "";
        ++pos;
        while (pos < obj.size() && std::isspace(static_cast<unsigned char>(obj[pos]))) ++pos;
        if (pos >= obj.size() || obj[pos] != '"') return "";
        ++pos;
        std::string out;
        while (pos < obj.size() && obj[pos] != '"') {
            if (obj[pos] == '\\' && pos + 1 < obj.size()) ++pos;
            out.push_back(obj[pos++]);
        }
        return out;
    };

    size_t i = 0;
    while (i < json_body.size()) {
        auto start = json_body.find('{', i);
        if (start == std::string::npos) break;
        int depth = 0;
        bool in_str = false;
        size_t j = start;
        for (; j < json_body.size(); ++j) {
            char c = json_body[j];
            if (in_str) {
                if (c == '\\' && j + 1 < json_body.size()) { ++j; continue; }
                if (c == '"') in_str = false;
            } else {
                if (c == '"') in_str = true;
                else if (c == '{') ++depth;
                else if (c == '}') {
                    --depth;
                    if (depth == 0) break;
                }
            }
        }
        if (j >= json_body.size()) break;
        std::string obj = json_body.substr(start, j - start + 1);
        if (obj.find("\"plugins\"") != std::string::npos && obj.find('[') != std::string::npos) {
            i = start + 1;
            continue;
        }
        std::string pid = find_json_str(obj, "id");
        std::string ver = find_json_str(obj, "version");
        std::string url = find_json_str(obj, "url");
        if (is_valid_plugin_id(pid) && !ver.empty() && seen.insert(pid).second) {
            PluginCatalogItem item;
            item.id = pid;
            item.name = find_json_str(obj, "name");
            if (item.name.empty()) item.name = pid;
            item.version = ver;
            item.desc = find_json_str(obj, "desc");
            item.author = find_json_str(obj, "author");
            item.category = find_json_str(obj, "category");
            item.download_url = url;
            item.repo_url = repo_url;
            item.official = official;
            items.push_back(std::move(item));
        }
        i = j + 1;
    }
    return items;
}

void Engine::rebuild_plugin_updates_index() {
    m_plugin_updates.clear();
    for (const auto& item : m_external_catalog) {
        m_plugin_updates[item.id] = PluginUpdateInfo{item.version, item.download_url, false};
    }
    for (const auto& item : m_official_catalog) {
        m_plugin_updates[item.id] = PluginUpdateInfo{item.version, item.download_url, true};
    }
}

void Engine::apply_registry_json(const std::string& json_body, const std::string& status_msg,
                                 const std::string& repo_url) {
    m_official_catalog = parse_registry_items(json_body, repo_url, true);
    rebuild_plugin_updates_index();
    set_repo_check_status(status_msg.empty()
        ? ("Rendben (" + std::to_string(m_official_catalog.size()) + " plugin a hivatalos repóban)")
        : status_msg);
}

void Engine::clear_external_catalog() {
    m_external_catalog.clear();
    rebuild_plugin_updates_index();
}

void Engine::append_external_registry_json(const std::string& json_body, const std::string& repo_url) {
    auto parsed = parse_registry_items(json_body, repo_url, false);
    for (auto& item : parsed) {
        bool dup = false;
        for (const auto& ex : m_external_catalog) {
            if (ex.id == item.id && ex.repo_url == item.repo_url) { dup = true; break; }
        }
        if (!dup) m_external_catalog.push_back(std::move(item));
    }
    rebuild_plugin_updates_index();
}

std::string Engine::plugin_update_url(const std::string& id) const {
    auto uit = m_plugin_updates.find(id);
    if (uit != m_plugin_updates.end() && !uit->second.download_url.empty()) {
        return uit->second.download_url;
    }
    std::string path = std::string(PLUGIN_DIR) + "/" + id + ".lua";
    std::error_code ec;
    if (fs::exists(path, ec)) {
        PluginMeta meta = read_plugin_meta(path, id);
        if (!meta.update_url.empty()) return meta.update_url;
    }
    return "";
}

size_t Engine::plugin_updates_count() const {
    size_t cnt = 0;
    std::error_code ec;
    if (!fs::exists(PLUGIN_DIR, ec)) return 0;
    for (const auto& entry : fs::directory_iterator(PLUGIN_DIR, ec)) {
        if (entry.path().extension() != ".lua") continue;
        std::string id = entry.path().stem().string();
        auto uit = m_plugin_updates.find(id);
        if (uit == m_plugin_updates.end()) continue;
        PluginMeta meta = read_plugin_meta(entry.path().string(), id);
        if (compare_versions(uit->second.remote_version, meta.version) > 0) {
            ++cnt;
        }
    }
    return cnt;
}

std::string Engine::repo_status_json() const {
    return "{\"last_check\":\"" + json_escape(m_last_repo_check) + "\""
           ",\"status\":\"" + json_escape(m_repo_check_status) + "\""
           ",\"repo_count\":" + std::to_string(m_official_catalog.size()) +
           ",\"ext_count\":" + std::to_string(m_external_catalog.size()) +
           ",\"updates_available\":" + std::to_string(plugin_updates_count()) + "}";
}

std::string Engine::catalog_json(const std::string& official_repo_url,
                                 const std::vector<std::string>& external_repos) const {
    auto render_items = [&](const std::vector<PluginCatalogItem>& list) {
        std::string out = "[";
        bool first = true;
        for (const auto& it : list) {
            if (!first) out += ",";
            first = false;
            std::string path = std::string(PLUGIN_DIR) + "/" + it.id + ".lua";
            std::error_code ec;
            bool installed = fs::exists(path, ec);
            std::string inst_ver;
            bool upd_avail = false;
            if (installed) {
                PluginMeta meta = read_plugin_meta(path, it.id);
                inst_ver = meta.version;
                upd_avail = compare_versions(it.version, meta.version) > 0;
            }
            out += "{\"id\":\"" + json_escape(it.id) + "\""
                   ",\"name\":\"" + json_escape(it.name) + "\""
                   ",\"version\":\"" + json_escape(it.version) + "\""
                   ",\"desc\":\"" + json_escape(it.desc) + "\""
                   ",\"author\":\"" + json_escape(it.author) + "\""
                   ",\"category\":\"" + json_escape(it.category) + "\""
                   ",\"url\":\"" + json_escape(it.download_url) + "\""
                   ",\"repo_url\":\"" + json_escape(it.repo_url) + "\""
                   ",\"official\":" + std::string(it.official ? "true" : "false") +
                   ",\"installed\":" + std::string(installed ? "true" : "false") +
                   ",\"installed_version\":\"" + json_escape(inst_ver) + "\""
                   ",\"update_available\":" + std::string(upd_avail ? "true" : "false") + "}";
        }
        return out + "]";
    };

    std::string ext_urls = "[";
    for (size_t i = 0; i < external_repos.size(); ++i) {
        if (i > 0) ext_urls += ",";
        ext_urls += "\"" + json_escape(external_repos[i]) + "\"";
    }
    ext_urls += "]";

    return "{\"official_repo_url\":\"" + json_escape(official_repo_url) + "\""
           ",\"external_repos\":" + ext_urls +
           ",\"official_status\":{\"last_check\":\"" + json_escape(m_last_repo_check) + "\""
           ",\"status\":\"" + json_escape(m_repo_check_status) + "\""
           ",\"count\":" + std::to_string(m_official_catalog.size()) + "}"
           ",\"external_status\":{\"last_check\":\"" + json_escape(m_last_ext_repo_check) + "\""
           ",\"status\":\"" + json_escape(m_ext_repo_check_status) + "\""
           ",\"count\":" + std::to_string(m_external_catalog.size()) + "}"
           ",\"official\":" + render_items(m_official_catalog) +
           ",\"external\":" + render_items(m_external_catalog) + "}";
}

void Engine::load_ext_api_config() {
    m_ext_api = ExtApiConfig{};
    m_ext_api.token = "wii-api-default-key";
    std::ifstream in(API_CONF_FILE);
    if (!in.is_open()) return;
    std::string line;
    while (std::getline(in, line)) {
        auto pos = line.find('=');
        if (pos == std::string::npos) continue;
        std::string k = trim_copy(line.substr(0, pos));
        std::string v = trim_copy(line.substr(pos + 1));
        if (k == "api_enabled") m_ext_api.enabled = (v == "1" || v == "true");
        else if (k == "api_token" && !v.empty()) m_ext_api.token = v;
        else if (k == "export_mode" && (v == "all" || v == "selected")) m_ext_api.export_mode = v;
        else if (k == "export_entity" && !v.empty()) m_ext_api.export_entities.insert(v);
    }
}

bool Engine::is_entity_exported(const std::string& id) const {
    auto it = m_entities.find(id);
    if (it == m_entities.end()) return false;
    // A tavoli peer-tol behuzott entitasokat nem exportaljuk vissza (hurok elleni vedelem)
    if (it->second.device_id == "dev_wii_peer") return false;
    if (m_ext_api.export_mode == "all") return true;
    return m_ext_api.export_entities.count(id) > 0;
}

std::string Engine::ext_states_json() const {
    std::string json = "[";
    bool first = true;
    for (const auto& [id, e] : m_entities) {
        if (!is_entity_exported(id)) continue;
        if (!first) json += ",";
        json += ext_single_state_json(id);
        first = false;
    }
    return json + "]";
}

std::string Engine::ext_single_state_json(const std::string& id) const {
    if (!is_entity_exported(id)) return "";
    const auto& e = m_entities.at(id);
    std::string area = resolve_entity_area(e);
    std::string fname = e.name.empty() ? e.id : e.name;
    std::string out = "{\"entity_id\":\"" + json_escape(e.id) + "\""
                      ",\"state\":\"" + json_escape(e.state) + "\""
                      ",\"attributes\":{\"friendly_name\":\"" + json_escape(fname) + "\""
                      ",\"area\":\"" + json_escape(area) + "\"";
    for (const auto& [ak, av] : e.attrs) {
        if (ak == "friendly_name" || ak == "area") continue;
        out += ",\"" + json_escape(ak) + "\":\"" + json_escape(av) + "\"";
    }
    return out + "}}";
}

// --- HELYISEGEK ---
void Engine::load_areas() {
    m_areas.clear();
    std::ifstream in(AREAS_FILE);
    m_areas_file_existed = in.is_open();
    if (!m_areas_file_existed) return;
    std::string line;
    while (std::getline(in, line)) {
        std::string t = trim_copy(line);
        if (!t.empty() && t != "Nincs megadva" &&
            std::find(m_areas.begin(), m_areas.end(), t) == m_areas.end()) {
            m_areas.push_back(t);
        }
    }
}

void Engine::save_areas() const {
    fs::create_directories("config");
    std::ofstream out(AREAS_FILE, std::ios::trunc);
    for (const auto& a : m_areas) {
        out << sanitize_field(a) << "\n";
    }
}

bool Engine::ensure_area(const std::string& name) {
    std::string clean = trim_copy(sanitize_field(name));
    if (clean.empty() || clean == "Nincs megadva" || clean == "Rendszer") return false;
    if (std::find(m_areas.begin(), m_areas.end(), clean) != m_areas.end()) return false;
    m_areas.push_back(clean);
    save_areas();
    return true;
}

bool Engine::add_area(const std::string& name) {
    return ensure_area(name);
}

bool Engine::rename_area(const std::string& old_name, const std::string& new_name) {
    std::string clean = trim_copy(sanitize_field(new_name));
    if (old_name.empty() || clean.empty() || old_name == clean || clean == "Nincs megadva") return false;

    auto it = std::find(m_areas.begin(), m_areas.end(), old_name);
    if (it == m_areas.end()) return false;

    if (std::find(m_areas.begin(), m_areas.end(), clean) != m_areas.end()) {
        m_areas.erase(it);
    } else {
        *it = clean;
    }

    bool names_changed = false;
    for (auto& [id, d] : m_devices) {
        if (d.area == old_name) {
            d.area = clean;
            m_custom_dev_names[id] = {d.name, d.area};
            names_changed = true;
        }
    }
    for (auto& [id, na] : m_custom_dev_names) {
        if (na.second == old_name) {
            na.second = clean;
            names_changed = true;
        }
    }

    bool dummies_changed = false;
    for (auto& [id, e] : m_entities) {
        if (e.is_dummy && e.area == old_name) {
            e.area = clean;
            dummies_changed = true;
        }
    }

    save_areas();
    if (names_changed) save_custom_names();
    if (dummies_changed) save_dummies();
    return true;
}

bool Engine::delete_area(const std::string& name) {
    auto it = std::find(m_areas.begin(), m_areas.end(), name);
    if (it == m_areas.end()) return false;
    m_areas.erase(it);

    bool names_changed = false;
    for (auto& [id, d] : m_devices) {
        if (d.area == name) {
            d.area = "Nincs megadva";
            m_custom_dev_names[id] = {d.name, d.area};
            names_changed = true;
        }
    }
    for (auto& [id, na] : m_custom_dev_names) {
        if (na.second == name) {
            na.second = "Nincs megadva";
            names_changed = true;
        }
    }

    bool dummies_changed = false;
    for (auto& [id, e] : m_entities) {
        if (e.is_dummy && e.area == name) {
            e.area = "Nincs megadva";
            dummies_changed = true;
        }
    }

    save_areas();
    if (names_changed) save_custom_names();
    if (dummies_changed) save_dummies();
    return true;
}

std::string Engine::areas_json() const {
    std::string json = "[";
    for (size_t i = 0; i < m_areas.size(); ++i) {
        if (i > 0) json += ",";
        const auto& area = m_areas[i];
        size_t dev_cnt = 0, ent_cnt = 0;
        for (const auto& [id, d] : m_devices) {
            if (id != VIRTUAL_DEV && d.area == area) dev_cnt++;
        }
        for (const auto& [id, e] : m_entities) {
            if (resolve_entity_area(e) == area) ent_cnt++;
        }
        json += "{\"name\":\"" + json_escape(area) + "\""
                ",\"devices\":" + std::to_string(dev_cnt) +
                ",\"entities\":" + std::to_string(ent_cnt) + "}";
    }
    return json + "]";
}

// --- EGYEDI NEVEK ES LATHATOSAG ---
void Engine::load_custom_names() {
    m_custom_dev_names.clear();
    m_custom_ent_names.clear();
    m_custom_ent_vis.clear();
    std::ifstream in(NAMES_FILE);
    if (!in.is_open()) return;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        std::vector<std::string> p;
        std::stringstream ss(line);
        std::string item;
        while (std::getline(ss, item, '|')) p.push_back(item);
        if (p.size() >= 4 && p[0] == "dev") {
            m_custom_dev_names[p[1]] = {p[2], p[3]};
        } else if (p.size() >= 3 && p[0] == "ent") {
            m_custom_ent_names[p[1]] = p[2];
        } else if (p.size() >= 3 && p[0] == "vis") {
            m_custom_ent_vis[p[1]] = (p[2] == "1" || p[2] == "true");
        }
    }
}

void Engine::save_custom_names() const {
    fs::create_directories("config");
    std::ofstream out(NAMES_FILE, std::ios::trunc);
    for (const auto& [id, na] : m_custom_dev_names) {
        out << "dev|" << sanitize_field(id) << "|" << sanitize_field(na.first) << "|" << sanitize_field(na.second) << "\n";
    }
    for (const auto& [id, name] : m_custom_ent_names) {
        out << "ent|" << sanitize_field(id) << "|" << sanitize_field(name) << "\n";
    }
    for (const auto& [id, vis] : m_custom_ent_vis) {
        out << "vis|" << sanitize_field(id) << "|" << (vis ? "1" : "0") << "\n";
    }
}

bool Engine::rename_device(const std::string& id, const std::string& new_name, const std::string& new_area) {
    if (id == VIRTUAL_DEV) return false;
    auto it = m_devices.find(id);
    if (it == m_devices.end()) return false;
    if (!new_name.empty()) it->second.name = sanitize_field(new_name);
    if (!new_area.empty()) {
        std::string a = sanitize_field(new_area);
        it->second.area = a;
        ensure_area(a);
    }
    m_custom_dev_names[id] = {it->second.name, it->second.area};
    save_custom_names();
    return true;
}

bool Engine::update_entity(const std::string& id, const std::string& new_name, int show_in_room_opt, const std::string& new_area) {
    auto it = m_entities.find(id);
    if (it == m_entities.end()) return false;
    bool names_changed = false;
    if (!new_name.empty()) {
        it->second.name = sanitize_field(new_name);
        if (!it->second.is_dummy) {
            m_custom_ent_names[id] = it->second.name;
            names_changed = true;
        }
    }
    if (show_in_room_opt >= 0) {
        bool vis = (show_in_room_opt != 0);
        it->second.show_in_room = vis;
        if (!it->second.is_dummy) {
            m_custom_ent_vis[id] = vis;
            names_changed = true;
        }
    }
    if (it->second.is_dummy) {
        if (!new_area.empty()) {
            std::string a = sanitize_field(new_area);
            it->second.area = a;
            ensure_area(a);
        }
        save_dummies();
    }
    if (names_changed) save_custom_names();
    return true;
}

// --- DUMMY / VIRTUALIS ENTITASOK ---
void Engine::load_dummies() {
    m_devices[VIRTUAL_DEV] = Device{VIRTUAL_DEV, "Virtuális (Dummy) entitások", "Logikai / Segéd entitások", "Rendszer"};
    std::ifstream in(DUMMIES_FILE);
    if (!in.is_open()) return;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        std::vector<std::string> p;
        size_t start = 0;
        while (true) {
            size_t pos = line.find('|', start);
            if (pos == std::string::npos) { p.push_back(line.substr(start)); break; }
            p.push_back(line.substr(start, pos - start));
            start = pos + 1;
        }
        if (p.size() < 6 || p[0] != "dummy") continue;
        Entity e;
        e.id           = p[1];
        e.name         = p[2];
        e.area         = p[3].empty() ? "Nincs megadva" : p[3];
        e.state        = p[4];
        e.show_in_room = (p[5] == "1" || p[5] == "true");
        e.device_id    = VIRTUAL_DEV;
        e.is_dummy     = true;
        m_entities[e.id] = e;
        if (!m_areas_file_existed) ensure_area(e.area);
    }
}

void Engine::save_dummies() const {
    fs::create_directories("config");
    std::ofstream out(DUMMIES_FILE, std::ios::trunc);
    for (const auto& [id, e] : m_entities) {
        if (!e.is_dummy) continue;
        out << "dummy|" << sanitize_field(e.id) << "|"
            << sanitize_field(e.name) << "|"
            << sanitize_field(e.area) << "|"
            << sanitize_field(e.state) << "|"
            << (e.show_in_room ? "1" : "0") << "\n";
    }
}

std::string Engine::add_dummy(const std::string& type, const std::string& raw_id, const std::string& name,
                              const std::string& area, const std::string& initial_state, bool show_in_room) {
    std::string prefix = "switch";
    if (type == "light" || type == "sensor" || type == "switch") prefix = type;

    std::string base = raw_id.empty() ? slugify(name) : raw_id;
    std::string full_id;
    if (base.rfind(prefix + ".", 0) == 0) {
        full_id = prefix + "." + slugify(base.substr(prefix.size() + 1));
    } else {
        auto dot = base.find('.');
        full_id = prefix + "." + slugify(dot == std::string::npos ? base : base.substr(dot + 1));
    }

    std::string candidate = full_id;
    int suffix = 2;
    while (m_entities.find(candidate) != m_entities.end()) {
        candidate = full_id + "_" + std::to_string(suffix++);
    }

    std::string clean_area = area.empty() ? "Nincs megadva" : sanitize_field(area);
    ensure_area(clean_area);

    std::string st = initial_state;
    if (st.empty()) st = (prefix == "sensor") ? "0" : "off";

    Entity e;
    e.id           = candidate;
    e.name         = name.empty() ? candidate : sanitize_field(name);
    e.area         = clean_area;
    e.state        = sanitize_field(st);
    e.device_id    = VIRTUAL_DEV;
    e.show_in_room = show_in_room;
    e.is_dummy     = true;
    m_entities[e.id] = e;
    save_dummies();
    std::cout << "[DUMMY] Letrehozva: " << e.id << " (" << e.name << ", helyiseg: " << e.area << ")\n";
    return e.id;
}

bool Engine::delete_dummy(const std::string& id) {
    auto it = m_entities.find(id);
    if (it == m_entities.end() || !it->second.is_dummy) return false;
    m_entities.erase(it);
    save_dummies();
    std::cout << "[DUMMY] Torolve: " << id << "\n";
    return true;
}

// --- LUA BRIDGE ---
int Engine::l_register_device(lua_State* L) {
    const char* id    = luaL_checkstring(L, 1);
    const char* name  = luaL_checkstring(L, 2);
    const char* model = luaL_optstring(L, 3, "Általános eszköz");
    const char* area  = luaL_optstring(L, 4, "Nincs megadva");
    if (s_instance) {
        Device d{id, name, model, area};
        auto it = s_instance->m_custom_dev_names.find(id);
        if (it != s_instance->m_custom_dev_names.end()) {
            if (!it->second.first.empty())  d.name = it->second.first;
            if (!it->second.second.empty()) d.area = it->second.second;
        }
        s_instance->m_devices[id] = d;
        if (!s_instance->m_areas_file_existed) {
            s_instance->ensure_area(d.area);
        }
    }
    return 0;
}

int Engine::l_set_state(lua_State* L) {
    const char* id     = luaL_checkstring(L, 1);
    const char* value  = luaL_checkstring(L, 2);
    const char* dev_id = luaL_optstring(L, 3, "");
    const char* fname  = luaL_optstring(L, 4, "");
    if (s_instance) {
        auto& ent = s_instance->m_entities[id];
        bool changed = (ent.state != value);
        ent.id = id;
        ent.state = value;
        if (dev_id[0] != '\0') ent.device_id = dev_id;

        auto cit = s_instance->m_custom_ent_names.find(id);
        if (cit != s_instance->m_custom_ent_names.end() && !cit->second.empty()) {
            ent.name = cit->second;
        } else if (fname[0] != '\0') {
            ent.name = fname;
        }

        auto vit = s_instance->m_custom_ent_vis.find(id);
        if (vit != s_instance->m_custom_ent_vis.end()) {
            ent.show_in_room = vit->second;
        }

        if (changed) {
            s_instance->notify_state_change(id, value);
        }
    }
    return 0;
}

int Engine::l_get_state(lua_State* L) {
    const char* entity = luaL_checkstring(L, 1);
    if (s_instance) {
        std::string st = s_instance->get_entity_state(entity);
        if (!st.empty()) {
            lua_pushstring(L, st.c_str());
            return 1;
        }
    }
    lua_pushnil(L);
    return 1;
}

int Engine::l_mqtt_publish(lua_State* L) {
    const char* topic   = luaL_checkstring(L, 1);
    const char* payload = luaL_checkstring(L, 2);
    bool retain = lua_toboolean(L, 3) != 0;
    if (s_instance && s_instance->m_mqtt_pub) {
        s_instance->m_mqtt_pub(topic, payload, retain);
    }
    return 0;
}

int Engine::l_http_request(lua_State* L) {
    const char* req_id = luaL_checkstring(L, 1);
    const char* method = luaL_checkstring(L, 2);
    const char* url    = luaL_checkstring(L, 3);
    const char* bearer = luaL_optstring(L, 4, "");
    const char* body   = luaL_optstring(L, 5, "");
    bool ok = false;
    if (s_instance && s_instance->m_http_req) {
        ok = s_instance->m_http_req(req_id, method, url, bearer, body);
    }
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

int Engine::l_set_attr(lua_State* L) {
    const char* id  = luaL_checkstring(L, 1);
    const char* key = luaL_checkstring(L, 2);
    const char* val = luaL_optstring(L, 3, "");
    if (s_instance) {
        s_instance->set_entity_attr(id, key, val);
    }
    return 0;
}

int Engine::l_get_attr(lua_State* L) {
    const char* id  = luaL_checkstring(L, 1);
    const char* key = luaL_checkstring(L, 2);
    if (s_instance) {
        std::string v = s_instance->get_entity_attr(id, key);
        if (!v.empty()) {
            lua_pushstring(L, v.c_str());
            return 1;
        }
    }
    lua_pushnil(L);
    return 1;
}

int Engine::l_report_plugin_error(lua_State* L) {
    const char* id  = luaL_checkstring(L, 1);
    const char* msg = luaL_optstring(L, 2, "Ismeretlen plugin hiba");
    if (s_instance) s_instance->set_plugin_error(id, msg);
    return 0;
}

int Engine::l_clear_plugin_error(lua_State* L) {
    const char* id = luaL_checkstring(L, 1);
    if (s_instance) s_instance->clear_plugin_error(id);
    return 0;
}

int Engine::l_ram_free_pct(lua_State* L) {
    MemStats m = sysinfo_mem();
    lua_pushnumber(L, m.avail_pct);
    return 1;
}

void Engine::dispatch_lua(const char* event_name, const std::string& a, const std::string& b, const std::string& c) {
    if (!m_lua) return;
    lua_getglobal(m_lua, "__dispatch");
    if (lua_isfunction(m_lua, -1)) {
        lua_pushstring(m_lua, event_name);
        lua_pushlstring(m_lua, a.data(), a.size());
        lua_pushlstring(m_lua, b.data(), b.size());
        lua_pushlstring(m_lua, c.data(), c.size());
        if (lua_pcall(m_lua, 4, 0, 0) != LUA_OK) {
            std::cerr << "[LUA HIBA] __dispatch(" << event_name << "): " << lua_tostring(m_lua, -1) << "\n";
            lua_pop(m_lua, 1);
        }
    } else {
        lua_pop(m_lua, 1);
    }
}

void Engine::on_mqtt_message(const std::string& topic, const std::string& payload) {
    dispatch_lua("on_mqtt_message", topic, payload);
}

void Engine::on_tick(long now_sec) {
    dispatch_lua("on_tick", std::to_string(now_sec), "");
}

void Engine::on_http_response(const std::string& req_id, int status, const std::string& body) {
    dispatch_lua("on_http", req_id, std::to_string(status), body);
}

void Engine::reload() {
    m_reloading = true;
    load_areas();
    load_custom_names();
    load_disabled_plugins();
    load_ext_api_config();

    if (m_lua) lua_close(m_lua);
    m_devices.clear();
    m_entities.clear();
    m_plugin_errors.clear();
    m_plugin_count = 0;

    m_lua = luaL_newstate();
    luaL_openlibs(m_lua);
    lua_register(m_lua, "register_device", l_register_device);
    lua_register(m_lua, "set_state", l_set_state);
    lua_register(m_lua, "get_state", l_get_state);
    lua_register(m_lua, "mqtt_publish", l_mqtt_publish);
    lua_register(m_lua, "http_request", l_http_request);
    lua_register(m_lua, "set_attr", l_set_attr);
    lua_register(m_lua, "get_attr", l_get_attr);
    lua_register(m_lua, "report_plugin_error", l_report_plugin_error);
    lua_register(m_lua, "clear_plugin_error", l_clear_plugin_error);
    lua_register(m_lua, "ram_free_pct", l_ram_free_pct);

    if (luaL_dostring(m_lua, kLuaHookPrelude) != LUA_OK) {
        std::cerr << "[LUA PRELUDE HIBA] " << lua_tostring(m_lua, -1) << "\n";
        lua_pop(m_lua, 1);
    }

    fs::create_directories(PLUGIN_DIR);
    std::vector<fs::path> lua_files;
    for (const auto& entry : fs::directory_iterator(PLUGIN_DIR)) {
        if (entry.path().extension() == ".lua") {
            lua_files.push_back(entry.path());
        }
    }
    std::sort(lua_files.begin(), lua_files.end());

    for (const auto& p : lua_files) {
        std::string id = p.stem().string();
        if (m_disabled_plugins.count(id)) {
            std::cout << "[PLUGIN] Kikapcsolva (kihagyva): " << p.string() << "\n";
            continue;
        }
        std::cout << "[PLUGIN] Betoltes: " << p.string() << "\n";
        lua_pushstring(m_lua, id.c_str());
        lua_setglobal(m_lua, "__current_plugin_id");
        if (luaL_dofile(m_lua, p.string().c_str()) != LUA_OK) {
            const char* err = lua_tostring(m_lua, -1);
            std::string err_str = err ? err : "Ismeretlen Lua betöltési hiba";
            std::cerr << "[LUA HIBA] " << p.string() << ": " << err_str << "\n";
            m_plugin_errors[id] = "Betöltési hiba: " + err_str;
            lua_pop(m_lua, 1);
        } else {
            m_plugin_count++;
        }
        lua_pushstring(m_lua, "");
        lua_setglobal(m_lua, "__current_plugin_id");
    }

    load_dummies();
    if (!m_areas_file_existed) save_areas();
    force_gc();
    m_reloading = false;
}

void Engine::force_gc() {
    if (m_lua) lua_gc(m_lua, LUA_GCCOLLECT, 0);
}

int Engine::lua_memory_kb() const {
    return m_lua ? lua_gc(m_lua, LUA_GCCOUNT, 0) : 0;
}

std::string Engine::get_entity_attr(const std::string& id, const std::string& key) const {
    auto it = m_entities.find(id);
    if (it == m_entities.end()) return "";
    auto ait = it->second.attrs.find(key);
    return (ait != it->second.attrs.end()) ? ait->second : "";
}

void Engine::set_entity_attr(const std::string& id, const std::string& key, const std::string& value) {
    if (id.empty() || key.empty()) return;
    auto& ent = m_entities[id];
    if (ent.id.empty()) ent.id = id;
    auto it = ent.attrs.find(key);
    if (it == ent.attrs.end() && ent.attrs.size() >= MAX_ATTRS_PER_ENTITY) return;
    bool changed = (it == ent.attrs.end() || it->second != value);
    ent.attrs[key] = value;
    if (changed) {
        notify_state_change(id + "@" + key, value);
    }
}

std::string Engine::get_entity_state(const std::string& id) const {
    if (id == "system.time") {
        std::time_t now = std::time(nullptr);
        std::tm* tm_now = std::localtime(&now);
        char hm[8] = "00:00";
        if (tm_now) std::strftime(hm, sizeof(hm), "%H:%M", tm_now);
        return std::string(hm);
    }
    auto at = id.find('@');
    if (at != std::string::npos) {
        return get_entity_attr(id.substr(0, at), id.substr(at + 1));
    }
    auto it = m_entities.find(id);
    return (it != m_entities.end()) ? it->second.state : "";
}

bool Engine::command_entity(const std::string& id, const std::string& cmd, const std::string& value) {
    if (id.empty() || cmd.empty()) return false;
    auto it = m_entities.find(id);
    if (it == m_entities.end()) return false;

    if (cmd == "turn_on") {
        set_entity_state(id, "on", true);
        return true;
    }
    if (cmd == "turn_off") {
        set_entity_state(id, "off", true);
        return true;
    }
    if (cmd == "toggle") {
        toggle_entity(id);
        return true;
    }

    auto& ent = it->second;
    if (cmd == "set_hvac_mode" && !value.empty()) {
        bool ch = (ent.state != value);
        ent.state = value;
        if (ch) notify_state_change(id, value);
    } else if (cmd == "set_temperature" && !value.empty()) {
        set_entity_attr(id, "temperature", value);
    } else if (cmd == "set_preset_mode" && !value.empty()) {
        set_entity_attr(id, "preset_mode", value);
    } else if (cmd == "set_brightness" && !value.empty()) {
        int b = std::atoi(value.c_str());
        if (b < 0) b = 0;
        if (b > 255) b = 255;
        set_entity_attr(id, "brightness", std::to_string(b));
        std::string next_st = (b > 0) ? "on" : "off";
        if (ent.state != next_st) {
            ent.state = next_st;
            notify_state_change(id, next_st);
        }
    } else if (cmd == "set_percentage" && !value.empty()) {
        int p = std::atoi(value.c_str());
        if (p < 0) p = 0;
        if (p > 100) p = 100;
        set_entity_attr(id, "percentage", std::to_string(p));
        std::string next_st = (p > 0) ? "on" : "off";
        if (ent.state != next_st) {
            ent.state = next_st;
            notify_state_change(id, next_st);
        }
    } else if (cmd == "open_cover") {
        ent.state = "open";
        notify_state_change(id, "open");
    } else if (cmd == "close_cover") {
        ent.state = "closed";
        notify_state_change(id, "closed");
    } else if (cmd == "set_cover_position" && !value.empty()) {
        int pos = std::atoi(value.c_str());
        if (pos < 0) pos = 0;
        if (pos > 100) pos = 100;
        set_entity_attr(id, "current_position", std::to_string(pos));
        ent.state = (pos > 0) ? "open" : "closed";
        notify_state_change(id, ent.state);
    } else if ((cmd == "select_option" || cmd == "set_value") && !value.empty()) {
        bool ch = (ent.state != value);
        ent.state = value;
        if (ent.is_dummy && ch) save_dummies();
        if (ch) notify_state_change(id, value);
    }

    if (!ent.is_dummy) {
        dispatch_lua("on_command", id, cmd, value);
    }
    return true;
}

std::string Engine::json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        else if (c == '\n') { out += "\\n"; continue; }
        else if (c == '\r') { out += "\\r"; continue; }
        out.push_back(c);
    }
    return out;
}

static std::string attrs_to_json(const std::map<std::string, std::string>& attrs) {
    std::string out = "{";
    bool first = true;
    for (const auto& [ak, av] : attrs) {
        if (!first) out += ",";
        out += "\"" + Engine::json_escape(ak) + "\":\"" + Engine::json_escape(av) + "\"";
        first = false;
    }
    return out + "}";
}

std::string Engine::states_json() const {
    std::string json = "[";
    bool first = true;
    for (const auto& [k, e] : m_entities) {
        if (!first) json += ",";
        std::string area = resolve_entity_area(e);
        json += "{\"id\":\"" + json_escape(e.id) + "\""
                ",\"state\":\"" + json_escape(e.state) + "\""
                ",\"device_id\":\"" + json_escape(e.device_id) + "\""
                ",\"name\":\"" + json_escape(e.name) + "\""
                ",\"area\":\"" + json_escape(area) + "\""
                ",\"show_in_room\":" + (e.show_in_room ? "true" : "false") +
                ",\"is_dummy\":" + (e.is_dummy ? "true" : "false") +
                ",\"attrs\":" + attrs_to_json(e.attrs) + "}";
        first = false;
    }
    return json + "]";
}

std::string Engine::devices_json() const {
    std::string json = "[";
    bool first_dev = true;

    auto append_dev = [&](const Device& d) {
        if (!first_dev) json += ",";
        bool is_virt = (d.id == VIRTUAL_DEV);
        json += "{\"id\":\"" + json_escape(d.id) + "\""
                ",\"name\":\"" + json_escape(d.name) + "\""
                ",\"model\":\"" + json_escape(d.model) + "\""
                ",\"area\":\"" + json_escape(d.area) + "\""
                ",\"is_virtual\":" + (is_virt ? "true" : "false") +
                ",\"entities\":[";
        bool first_ent = true;
        for (const auto& [ek, e] : m_entities) {
            if (e.device_id == d.id) {
                if (!first_ent) json += ",";
                std::string area = resolve_entity_area(e);
                json += "{\"id\":\"" + json_escape(e.id) + "\""
                        ",\"state\":\"" + json_escape(e.state) + "\""
                        ",\"name\":\"" + json_escape(e.name) + "\""
                        ",\"area\":\"" + json_escape(area) + "\""
                        ",\"show_in_room\":" + (e.show_in_room ? "true" : "false") +
                        ",\"is_dummy\":" + (e.is_dummy ? "true" : "false") +
                        ",\"attrs\":" + attrs_to_json(e.attrs) + "}";
                first_ent = false;
            }
        }
        json += "]}";
        first_dev = false;
    };

    for (const auto& [id, d] : m_devices) {
        if (id != VIRTUAL_DEV) append_dev(d);
    }
    auto vit = m_devices.find(VIRTUAL_DEV);
    if (vit != m_devices.end()) append_dev(vit->second);

    return json + "]";
}

std::string Engine::plugins_json(bool mqtt_enabled, bool mqtt_running, int mqtt_port, size_t mqtt_clients) const {
    const std::string core_ver = CoreUpdater::VERSION;
    bool mqtt_err = (mqtt_enabled && !mqtt_running);
    std::string mqtt_err_msg = mqtt_err
        ? ("Nem sikerült elindítani a(z) " + std::to_string(mqtt_port) + "-as porton (a port valószínűleg foglalt).")
        : "";
    std::string status = mqtt_running
        ? ("Fut (port " + std::to_string(mqtt_port) + ", " + std::to_string(mqtt_clients) + " kliens)")
        : (mqtt_enabled ? "Indítási hiba" : "Kikapcsolva");

    bool mqtt_upd_avail = false;
    std::string mqtt_rem_ver;
    auto muit = m_plugin_updates.find("mqtt_broker");
    if (muit != m_plugin_updates.end()) {
        mqtt_rem_ver = muit->second.remote_version;
        mqtt_upd_avail = compare_versions(mqtt_rem_ver, core_ver) > 0;
    }

    std::string json = "[{\"id\":\"mqtt_broker\",\"name\":\"MQTT Bróker (Beépített)\","
                       "\"desc\":\"Helyi MQTT 3.1.1 szerver hitelesítéssel és retained támogatással\","
                       "\"builtin\":true,\"removable\":false,\"configurable\":true,"
                       "\"config_panel\":\"mqtt_broker\",\"enabled\":" + std::string(mqtt_enabled ? "true" : "false") + ","
                       "\"has_error\":" + std::string(mqtt_err ? "true" : "false") + ","
                       "\"error\":\"" + json_escape(mqtt_err_msg) + "\","
                       "\"version\":\"v" + core_ver + "\","
                       "\"update_available\":" + std::string(mqtt_upd_avail ? "true" : "false") + ","
                       "\"remote_version\":\"" + json_escape(mqtt_rem_ver) + "\","
                       "\"update_url\":\"\","
                       "\"source\":\"builtin\","
                       "\"status\":\"" + json_escape(status) + "\"}";

    fs::create_directories(PLUGIN_DIR);
    std::vector<fs::path> lua_files;
    for (const auto& entry : fs::directory_iterator(PLUGIN_DIR)) {
        if (entry.path().extension() == ".lua") {
            lua_files.push_back(entry.path());
        }
    }
    std::sort(lua_files.begin(), lua_files.end());

    for (const auto& p : lua_files) {
        std::string id = p.stem().string();
        bool en = (m_disabled_plugins.count(id) == 0);
        PluginMeta meta = read_plugin_meta(p.string(), id);
        bool configurable = !meta.config_panel.empty();

        std::string err_msg;
        auto eit = m_plugin_errors.find(id);
        if (en && eit != m_plugin_errors.end()) err_msg = eit->second;
        bool has_err = !err_msg.empty();

        bool upd_avail = false;
        std::string rem_ver;
        std::string upd_url = meta.update_url;
        auto uit = m_plugin_updates.find(id);
        if (uit != m_plugin_updates.end()) {
            rem_ver = uit->second.remote_version;
            if (!uit->second.download_url.empty()) upd_url = uit->second.download_url;
            if (compare_versions(rem_ver, meta.version) > 0) {
                upd_avail = true;
            }
        }

        std::string p_status = !en ? "Kikapcsolva" : (has_err ? "Hibás működés" : "Aktív");
        std::string p_source = "local";
        for (const auto& ci : m_official_catalog) { if (ci.id == id) { p_source = "official"; break; } }
        if (p_source == "local") {
            for (const auto& ci : m_external_catalog) { if (ci.id == id) { p_source = "external"; break; } }
        }

        json += ",{\"id\":\"" + json_escape(id) + "\""
                ",\"name\":\"" + json_escape(meta.name) + "\""
                ",\"desc\":\"" + json_escape(meta.desc) + "\""
                ",\"builtin\":false,\"removable\":true"
                ",\"configurable\":" + (configurable ? "true" : "false") +
                ",\"config_panel\":\"" + json_escape(meta.config_panel) + "\""
                ",\"enabled\":" + (en ? "true" : "false") +
                ",\"has_error\":" + (has_err ? "true" : "false") +
                ",\"error\":\"" + json_escape(err_msg) + "\""
                ",\"version\":\"" + json_escape(meta.version) + "\""
                ",\"update_available\":" + (upd_avail ? "true" : "false") +
                ",\"remote_version\":\"" + json_escape(rem_ver) + "\""
                ",\"update_url\":\"" + json_escape(upd_url) + "\""
                ",\"source\":\"" + p_source + "\""
                ",\"status\":\"" + json_escape(p_status) + "\"}";
    }
    return json + "]";
}

std::string Engine::toggle_entity(const std::string& id) {
    auto& ent = m_entities[id];
    ent.id = id;
    ent.state = (ent.state == "on") ? "off" : "on";
    if (ent.is_dummy) {
        save_dummies();
    } else {
        dispatch_lua("on_toggle", id, ent.state);
    }
    notify_state_change(id, ent.state);
    return ent.state;
}

void Engine::set_entity_state(const std::string& id, const std::string& state, bool trigger_lua) {
    auto& ent = m_entities[id];
    bool changed = (ent.state != state);
    ent.id = id;
    ent.state = state;
    if (ent.is_dummy) {
        if (changed) save_dummies();
    } else if (trigger_lua) {
        dispatch_lua("on_toggle", id, ent.state);
    }
    if (changed) notify_state_change(id, ent.state);
}

bool Engine::delete_plugin(const std::string& id) {
    if (id == "mqtt_broker") return false;
    m_disabled_plugins.erase(id);
    save_disabled_plugins();
    std::error_code ec;
    bool removed = fs::remove(std::string(PLUGIN_DIR) + "/" + id + ".lua", ec);
    reload();
    return removed;
}
