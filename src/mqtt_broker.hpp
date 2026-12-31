#pragma once
#include <cstddef>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

struct mg_mgr;
struct mg_connection;

class MqttBroker {
public:
    using MessageCallback = std::function<void(const std::string& topic, const std::string& payload)>;

    void set_callback(MessageCallback cb) { m_on_message = std::move(cb); }
    bool start(struct mg_mgr* mgr, int port, const std::string& user, const std::string& pass);
    void stop();
    bool is_running() const { return m_listener != nullptr; }
    int port() const { return m_port; }
    size_t client_count() const { return m_clients.size(); }

    void publish(const std::string& topic, const std::string& payload, bool retain = false);
    std::string log_json() const;

    static bool topic_matches(const std::string& filter, const std::string& topic);

private:
    struct Sub {
        struct mg_connection* conn;
        std::string filter;
    };

    struct LogEntry {
        std::string time;
        std::string dir;
        std::string topic;
        std::string payload;
    };

    static void ev_handler(struct mg_connection* c, int ev, void* ev_data);
    void handle_event(struct mg_connection* c, int ev, void* ev_data);
    void remove_client(struct mg_connection* c);
    void push_log(const std::string& dir, const std::string& topic, const std::string& payload);
    bool check_connect_auth(const uint8_t* buf, size_t len) const;

    struct mg_connection* m_listener = nullptr;
    int m_port = 1883;
    std::string m_user;
    std::string m_pass;
    std::vector<struct mg_connection*> m_clients;
    std::vector<Sub> m_subs;
    std::map<std::string, std::string> m_retained;
    std::deque<LogEntry> m_logs;
    MessageCallback m_on_message;
};
