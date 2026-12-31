#include "automations.hpp"
#include "engine.hpp"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace fs = std::filesystem;

std::vector<std::string> AutomationManager::split_keep_empty(const std::string& s, char delim) {
    std::vector<std::string> out;
    size_t start = 0;
    while (true) {
        size_t pos = s.find(delim, start);
        if (pos == std::string::npos) {
            out.push_back(s.substr(start));
            break;
        }
        out.push_back(s.substr(start, pos - start));
        start = pos + 1;
    }
    return out;
}

std::string AutomationManager::now_str() {
    std::time_t now = std::time(nullptr);
    char ts[32];
    std::strftime(ts, sizeof(ts), "%H:%M:%S", std::localtime(&now));
    return std::string(ts);
}

std::string AutomationManager::sanitize(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c == '|' || c == ';' || c == '~' || c == '\n' || c == '\r') c = ' ';
    }
    return out;
}

// Szigoru HH:MM (vagy H:MM) idopont feldolgozo -> percek ejfel ota (0..1439)
bool AutomationManager::parse_hhmm(const std::string& s, int& minutes_out) {
    size_t l = 0, r = s.size();
    while (l < r && std::isspace(static_cast<unsigned char>(s[l]))) ++l;
    while (r > l && std::isspace(static_cast<unsigned char>(s[r - 1]))) --r;
    if (r - l < 4 || r - l > 5) return false;

    std::string t = s.substr(l, r - l);
    auto colon = t.find(':');
    if (colon == std::string::npos || colon == 0 || colon + 3 != t.size()) return false;
    for (size_t i = 0; i < t.size(); ++i) {
        if (i == colon) continue;
        if (!std::isdigit(static_cast<unsigned char>(t[i]))) return false;
    }
    int hh = std::atoi(t.substr(0, colon).c_str());
    int mm = std::atoi(t.substr(colon + 1).c_str());
    if (hh < 0 || hh > 23 || mm < 0 || mm > 59) return false;
    minutes_out = hh * 60 + mm;
    return true;
}

bool AutomationManager::check_condition(const std::string& state, const std::string& op, const std::string& threshold) {
    if (state.empty()) return false;

    // 1. Tartomany osszehasonlitas ("between"): pl. "22:00-06:00" vagy "21.0-23.0"
    if (op == "between") {
        auto dash = threshold.find('-');
        if (dash == std::string::npos) return false;
        std::string lo_s = threshold.substr(0, dash);
        std::string hi_s = threshold.substr(dash + 1);

        int st_min = 0, lo_min = 0, hi_min = 0;
        if (parse_hhmm(state, st_min) && parse_hhmm(lo_s, lo_min) && parse_hhmm(hi_s, hi_min)) {
            if (lo_min <= hi_min) {
                return st_min >= lo_min && st_min <= hi_min;
            }
            // Ejfelen atnyulo idosav (pl. 22:00-06:00)
            return st_min >= lo_min || st_min <= hi_min;
        }

        char *e1 = nullptr, *e2 = nullptr, *e3 = nullptr;
        double v  = std::strtod(state.c_str(), &e1);
        double lo = std::strtod(lo_s.c_str(), &e2);
        double hi = std::strtod(hi_s.c_str(), &e3);
        if (e1 == state.c_str() || e2 == lo_s.c_str() || e3 == hi_s.c_str()) return false;
        return v >= lo && v <= hi;
    }

    // 2. Ora:perc (HH:MM) osszehasonlitas minden operatorral
    int t1 = 0, t2 = 0;
    if (parse_hhmm(state, t1) && parse_hhmm(threshold, t2)) {
        if (op == "==") return t1 == t2;
        if (op == "!=") return t1 != t2;
        if (op == ">")  return t1 > t2;
        if (op == "<")  return t1 < t2;
        if (op == ">=") return t1 >= t2;
        if (op == "<=") return t1 <= t2;
        return false;
    }

    // 3. Szoveges osszehasonlitas (on/off, stb.)
    if (op == "==" || op == "!=") {
        std::string s1 = state, s2 = threshold;
        std::transform(s1.begin(), s1.end(), s1.begin(), ::tolower);
        std::transform(s2.begin(), s2.end(), s2.begin(), ::tolower);
        bool eq = (s1 == s2);
        return (op == "==") ? eq : !eq;
    }

    // 4. Numerikus osszehasonlitas (pl. "22.8 °C" -> 22.8)
    char* end1 = nullptr;
    char* end2 = nullptr;
    double v1 = std::strtod(state.c_str(), &end1);
    double v2 = std::strtod(threshold.c_str(), &end2);
    if (end1 == state.c_str() || end2 == threshold.c_str()) return false;

    if (op == ">")  return v1 > v2;
    if (op == "<")  return v1 < v2;
    if (op == ">=") return v1 >= v2;
    if (op == "<=") return v1 <= v2;
    return false;
}

bool AutomationManager::check_branch(const RuleBranch& b, const StateLookupFn& get_state) {
    bool c1 = check_condition(get_state(b.trigger_entity), b.op, b.threshold);
    if (b.cond2_logic.empty() || b.cond2_entity.empty()) return c1;
    bool c2 = check_condition(get_state(b.cond2_entity), b.cond2_op, b.cond2_threshold);
    if (b.cond2_logic == "AND") return c1 && c2;
    if (b.cond2_logic == "OR")  return c1 || c2;
    return c1;
}

std::vector<RuleBranch> AutomationManager::parse_branches_encoded(const std::string& encoded) {
    std::vector<RuleBranch> out;
    if (encoded.empty()) return out;
    auto branch_strs = split_keep_empty(encoded, ';');
    for (const auto& bstr : branch_strs) {
        if (bstr.empty()) continue;
        auto f = split_keep_empty(bstr, '~');
        if (f.size() < 9) continue;
        RuleBranch b;
        b.trigger_entity  = f[0];
        b.op              = f[1];
        b.threshold       = f[2];
        b.cond2_logic     = f[3];
        b.cond2_entity    = f[4];
        b.cond2_op        = f[5];
        b.cond2_threshold = f[6];
        b.action_type     = f[7];
        b.action_target   = f[8];
        b.action_value    = (f.size() >= 10) ? f[9] : "";
        if (!b.trigger_entity.empty() && !b.action_target.empty()) {
            out.push_back(b);
        }
    }
    return out;
}

int AutomationManager::load_demo_rules() {
    auto has_id = [&](const std::string& id) {
        return std::any_of(m_rules.begin(), m_rules.end(), [&](const AutomationRule& r) { return r.id == id; });
    };

    int added = 0;

    if (!has_id("auto_demo_thermostat")) {
        AutomationRule r1;
        r1.id = "auto_demo_thermostat";
        r1.name = "Műhely termosztát (>22°C BE / <21.5°C KI)";
        r1.enabled = true;

        RuleBranch b1;
        b1.trigger_entity = "sensor.teszt_homerseklet";
        b1.op = ">"; b1.threshold = "22.0";
        b1.action_type = "set_state";
        b1.action_target = "switch.teszt_rele_1";
        b1.action_value = "on";

        RuleBranch b2;
        b2.trigger_entity = "sensor.teszt_homerseklet";
        b2.op = "<"; b2.threshold = "21.5";
        b2.action_type = "set_state";
        b2.action_target = "switch.teszt_rele_1";
        b2.action_value = "off";

        r1.branches = {b1, b2};
        m_rules.push_back(r1);
        added++;
    }

    if (!has_id("auto_demo_full")) {
        AutomationRule r2;
        r2.id = "auto_demo_full";
        r2.name = "Teljes bemutató (3 lépcső + ÉS/VAGY + MQTT)";
        r2.enabled = true;

        RuleBranch f1;
        f1.trigger_entity = "sensor.teszt_homerseklet";
        f1.op = ">="; f1.threshold = "23.0";
        f1.cond2_logic = "AND";
        f1.cond2_entity = "sensor.teszt_paratartalom";
        f1.cond2_op = ">="; f1.cond2_threshold = "50";
        f1.action_type = "mqtt_publish";
        f1.action_target = "wiihome/riasztas/muhely";
        f1.action_value = "TULMELEGEDES_PARAS";

        RuleBranch f2;
        f2.trigger_entity = "sensor.teszt_homerseklet";
        f2.op = ">="; f2.threshold = "22.2";
        f2.cond2_logic = "OR";
        f2.cond2_entity = "sensor.teszt_paratartalom";
        f2.cond2_op = ">="; f2.cond2_threshold = "55";
        f2.action_type = "set_state";
        f2.action_target = "switch.teszt_rele_2";
        f2.action_value = "on";

        RuleBranch f3;
        f3.trigger_entity = "sensor.teszt_homerseklet";
        f3.op = "<="; f3.threshold = "21.3";
        f3.cond2_logic = "AND";
        f3.cond2_entity = "sensor.teszt_paratartalom";
        f3.cond2_op = "<="; f3.cond2_threshold = "52";
        f3.action_type = "set_state";
        f3.action_target = "switch.teszt_rele_2";
        f3.action_value = "off";

        r2.branches = {f1, f2, f3};
        m_rules.push_back(r2);
        added++;
    }

    if (!has_id("auto_demo_toggle")) {
        AutomationRule r3;
        r3.id = "auto_demo_toggle";
        r3.name = "Relé 1 → Kerti lámpa átkapcsolás (toggle)";
        r3.enabled = true;

        RuleBranch t1;
        t1.trigger_entity = "switch.teszt_rele_1";
        t1.op = "=="; t1.threshold = "on";
        t1.action_type = "toggle";
        t1.action_target = "switch.kerti_lampa";
        t1.action_value = "";

        r3.branches = {t1};
        m_rules.push_back(r3);
        added++;
    }

    if (!has_id("auto_demo_schedule")) {
        AutomationRule r4;
        r4.id = "auto_demo_schedule";
        r4.name = "Esti hangulatfény időzítő (18:00 BE / 23:00 KI)";
        r4.enabled = true;

        RuleBranch s1;
        s1.trigger_entity = "system.time";
        s1.op = "between"; s1.threshold = "18:00-22:59";
        s1.action_type = "set_state";
        s1.action_target = "light.nappali_hangulat";
        s1.action_value = "on";

        RuleBranch s2;
        s2.trigger_entity = "system.time";
        s2.op = "between"; s2.threshold = "23:00-17:59";
        s2.action_type = "set_state";
        s2.action_target = "light.nappali_hangulat";
        s2.action_value = "off";

        r4.branches = {s1, s2};
        m_rules.push_back(r4);
        added++;
    }

    if (added > 0) save();
    return added;
}

void AutomationManager::load() {
    m_rules.clear();
    std::ifstream in(FILE_PATH);
    if (!in.is_open()) {
        load_demo_rules();
        return;
    }

    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        auto p = split_keep_empty(line, '|');

        if (p.size() >= 5 && p[0] == "v2") {
            AutomationRule r;
            r.id       = p[1];
            r.name     = p[2];
            r.enabled  = (p[3] == "1");
            r.branches = parse_branches_encoded(p[4]);
            if (!r.branches.empty()) m_rules.push_back(r);
        } else if (p.size() >= 9) {
            AutomationRule r;
            r.id      = p[0];
            r.name    = p[1];
            r.enabled = (p[2] == "1");
            RuleBranch b;
            b.trigger_entity = p[3];
            b.op             = p[4];
            b.threshold      = p[5];
            b.action_type    = p[6];
            b.action_target  = p[7];
            b.action_value   = p[8];
            r.branches.push_back(b);
            m_rules.push_back(r);
        }
    }
}

void AutomationManager::save() const {
    fs::create_directories("config");
    std::ofstream out(FILE_PATH, std::ios::trunc);
    for (const auto& r : m_rules) {
        out << "v2|" << sanitize(r.id) << "|" << sanitize(r.name) << "|" << (r.enabled ? "1" : "0") << "|";
        for (size_t i = 0; i < r.branches.size(); ++i) {
            if (i > 0) out << ";";
            const auto& b = r.branches[i];
            out << sanitize(b.trigger_entity) << "~"
                << sanitize(b.op) << "~"
                << sanitize(b.threshold) << "~"
                << sanitize(b.cond2_logic) << "~"
                << sanitize(b.cond2_entity) << "~"
                << sanitize(b.cond2_op) << "~"
                << sanitize(b.cond2_threshold) << "~"
                << sanitize(b.action_type) << "~"
                << sanitize(b.action_target) << "~"
                << sanitize(b.action_value);
        }
        out << "\n";
    }
}

void AutomationManager::evaluate(const std::string& changed_entity, const StateLookupFn& get_state, const ActionCallback& cb) {
    for (auto& r : m_rules) {
        if (!r.enabled || r.branches.empty()) continue;

        bool relevant = false;
        for (const auto& b : r.branches) {
            if (b.trigger_entity == changed_entity || b.cond2_entity == changed_entity) {
                relevant = true;
                break;
            }
        }
        if (!relevant) continue;

        int matched_idx = -1;
        for (size_t i = 0; i < r.branches.size(); ++i) {
            if (check_branch(r.branches[i], get_state)) {
                matched_idx = static_cast<int>(i);
                break;
            }
        }

        if (matched_idx != -1) {
            if (r.active_branch != matched_idx) {
                r.active_branch = matched_idx;
                r.last_triggered = now_str() + " (" + std::to_string(matched_idx + 1) + ". lépcső)";
                const auto& b = r.branches[matched_idx];
                std::cout << "[AUTO] Lefutott: " << r.name << " [" << (matched_idx + 1) << ". lepcso]\n";
                if (cb) cb(b.action_type, b.action_target, b.action_value);
            }
        } else if (r.branches.size() == 1) {
            r.active_branch = -1;
        }
    }
}

bool AutomationManager::run_manual(const std::string& id, int branch_idx, const ActionCallback& cb) {
    for (auto& r : m_rules) {
        if (r.id == id && !r.branches.empty()) {
            int idx = (branch_idx >= 0 && branch_idx < static_cast<int>(r.branches.size())) ? branch_idx : 0;
            const auto& b = r.branches[idx];
            r.active_branch = idx;
            r.last_triggered = now_str() + " (teszt: " + std::to_string(idx + 1) + ". lépcső)";
            std::cout << "[AUTO] Kezi teszt: " << r.name << " [" << (idx + 1) << ". lepcso]\n";
            if (cb) cb(b.action_type, b.action_target, b.action_value);
            return true;
        }
    }
    return false;
}

std::string AutomationManager::add_rule(const AutomationRule& rule) {
    AutomationRule r = rule;
    if (r.id.empty()) {
        r.id = "auto_" + std::to_string(std::time(nullptr)) + "_" + std::to_string(m_rules.size() + 1);
    }
    std::cout << "[AUTO] Uj szabaly mentve: " << r.name << " (" << r.branches.size() << " lepcso)\n";
    m_rules.push_back(r);
    save();
    return r.id;
}

bool AutomationManager::update_rule(const std::string& id, const std::string& name, const std::vector<RuleBranch>& branches, int enabled_opt) {
    if (branches.empty()) return false;
    for (auto& r : m_rules) {
        if (r.id == id) {
            if (!name.empty()) r.name = name;
            r.branches = branches;
            if (enabled_opt >= 0) r.enabled = (enabled_opt != 0);
            r.active_branch = -1;
            std::cout << "[AUTO] Szabaly frissitve: " << r.name << " (" << r.branches.size() << " lepcso)\n";
            save();
            return true;
        }
    }
    return false;
}

bool AutomationManager::toggle_rule(const std::string& id) {
    for (auto& r : m_rules) {
        if (r.id == id) {
            r.enabled = !r.enabled;
            r.active_branch = -1;
            save();
            return true;
        }
    }
    return false;
}

bool AutomationManager::delete_rule(const std::string& id) {
    auto it = std::remove_if(m_rules.begin(), m_rules.end(), [&](const AutomationRule& r) { return r.id == id; });
    if (it == m_rules.end()) return false;
    m_rules.erase(it, m_rules.end());
    save();
    return true;
}

std::string AutomationManager::to_json() const {
    std::string json = "[";
    for (size_t i = 0; i < m_rules.size(); ++i) {
        if (i > 0) json += ",";
        const auto& r = m_rules[i];
        json += "{\"id\":\"" + Engine::json_escape(r.id) + "\""
                ",\"name\":\"" + Engine::json_escape(r.name) + "\""
                ",\"enabled\":" + (r.enabled ? "true" : "false") +
                ",\"active_branch\":" + std::to_string(r.active_branch) +
                ",\"last_triggered\":\"" + Engine::json_escape(r.last_triggered) + "\""
                ",\"branches\":[";
        for (size_t j = 0; j < r.branches.size(); ++j) {
            if (j > 0) json += ",";
            const auto& b = r.branches[j];
            json += "{\"trigger_entity\":\"" + Engine::json_escape(b.trigger_entity) + "\""
                    ",\"op\":\"" + Engine::json_escape(b.op) + "\""
                    ",\"threshold\":\"" + Engine::json_escape(b.threshold) + "\""
                    ",\"cond2_logic\":\"" + Engine::json_escape(b.cond2_logic) + "\""
                    ",\"cond2_entity\":\"" + Engine::json_escape(b.cond2_entity) + "\""
                    ",\"cond2_op\":\"" + Engine::json_escape(b.cond2_op) + "\""
                    ",\"cond2_threshold\":\"" + Engine::json_escape(b.cond2_threshold) + "\""
                    ",\"action_type\":\"" + Engine::json_escape(b.action_type) + "\""
                    ",\"action_target\":\"" + Engine::json_escape(b.action_target) + "\""
                    ",\"action_value\":\"" + Engine::json_escape(b.action_value) + "\"}";
        }
        json += "]}";
    }
    return json + "]";
}
