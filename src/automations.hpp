#pragma once
#include <functional>
#include <string>
#include <vector>

struct RuleBranch {
    std::string trigger_entity; // Entitas ID vagy "system.time" (ora:perc)
    std::string op;             // "==", "!=", ">", "<", ">=", "<=", "between"
    std::string threshold;      // pl. "22.0", "on", "07:30", "22:00-06:00"

    // Opcionalis 2. feltetel (AND / OR)
    std::string cond2_logic;    // "", "AND", "OR"
    std::string cond2_entity;
    std::string cond2_op;
    std::string cond2_threshold;

    std::string action_type;    // "set_state", "toggle", "mqtt_publish"
    std::string action_target;  // entity_id vagy mqtt topic
    std::string action_value;   // pl. "on", "off" vagy payload
};

struct AutomationRule {
    std::string id;
    std::string name;
    bool enabled = true;
    std::vector<RuleBranch> branches;
    std::string last_triggered = "Még nem futott";
    int active_branch = -1;     // Hiszterezis / tobb lepcsos allapotkovetes
};

class AutomationManager {
public:
    static constexpr const char* FILE_PATH = "config/automations.conf";
    using ActionCallback = std::function<void(const std::string& type, const std::string& target, const std::string& value)>;
    using StateLookupFn  = std::function<std::string(const std::string& entity_id)>;

    void load();
    void save() const;
    int load_demo_rules();

    void evaluate(const std::string& changed_entity, const StateLookupFn& get_state, const ActionCallback& cb);
    bool run_manual(const std::string& id, int branch_idx, const ActionCallback& cb);

    std::string add_rule(const AutomationRule& rule);
    bool update_rule(const std::string& id, const std::string& name, const std::vector<RuleBranch>& branches, int enabled_opt = -1);
    bool toggle_rule(const std::string& id);
    bool delete_rule(const std::string& id);

    std::string to_json() const;

    static std::vector<RuleBranch> parse_branches_encoded(const std::string& encoded);
    static bool parse_hhmm(const std::string& s, int& minutes_out);
    static bool check_condition(const std::string& state, const std::string& op, const std::string& threshold);

private:
    static std::vector<std::string> split_keep_empty(const std::string& s, char delim);
    static bool check_branch(const RuleBranch& b, const StateLookupFn& get_state);
    static std::string now_str();
    static std::string sanitize(const std::string& s);

    std::vector<AutomationRule> m_rules;
};
