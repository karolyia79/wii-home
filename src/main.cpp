#include "ca_bundle.hpp"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "mongoose.h"
#include "automations.hpp"
#include "backup.hpp"
#include "config.hpp"
#include "engine.hpp"
#include "mqtt_broker.hpp"
#include "sysinfo.hpp"
#include "updater.hpp"
#include <unistd.h>

namespace fs = std::filesystem;

static Engine g_engine;
static AppConfig g_config;
static MqttBroker g_mqtt;
static AutomationManager g_automations;
static CoreUpdater g_updater;
static struct mg_mgr* g_mgr = nullptr;
static int g_active_lua_reqs = 0;

struct DownloadJob {
    std::string id;
    std::string url;
    unsigned long web_client_id;
    uint64_t start_ms;
    bool replied = false;
};

struct RepoCheckJob {
    std::vector<std::string> urls;
    std::vector<bool> is_official;
    size_t index = 0;
    size_t ext_total = 0;
    size_t ext_ok = 0;
    size_t ext_err = 0;
    unsigned long web_client_id = 0;
    uint64_t start_ms = 0;
    bool step_done = false;
};

static bool g_repo_check_running = false;

struct ProxyScanJob {
    std::string url;
    std::string token;
    unsigned long web_client_id;
    size_t max_bytes;
    uint64_t start_ms;
    bool replied = false;
};

struct LuaHttpJob {
    std::string req_id;
    std::string method;
    std::string url;
    std::string bearer;
    std::string body;
    uint64_t start_ms;
    bool finished = false;
};

static struct mg_connection* find_conn_by_id(struct mg_mgr* mgr, unsigned long id) {
    if (!mgr || id == 0) return nullptr;
    for (struct mg_connection* c = mgr->conns; c != nullptr; c = c->next) {
        if (c->id == id && !c->is_closing) return c;
    }
    return nullptr;
}

static std::string trim_str(const std::string& s) {
    size_t l = 0, r = s.size();
    while (l < r && std::isspace(static_cast<unsigned char>(s[l]))) ++l;
    while (r > l && std::isspace(static_cast<unsigned char>(s[r - 1]))) --r;
    return s.substr(l, r - l);
}

static std::string clean_line_val(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c == '\r' || c == '\n') c = ' ';
    }
    return trim_str(out);
}

static std::string current_hhmm() {
    std::time_t now = std::time(nullptr);
    std::tm* tm_now = std::localtime(&now);
    char hm[8] = "00:00";
    if (tm_now) std::strftime(hm, sizeof(hm), "%H:%M", tm_now);
    return std::string(hm);
}

static void execute_automation_action(const std::string& type, const std::string& target, const std::string& value) {
    if (type == "set_state") {
        g_engine.set_entity_state(target, value, true);
    } else if (type == "toggle") {
        g_engine.toggle_entity(target);
    } else if (type == "mqtt_publish") {
        g_mqtt.publish(target, value, false);
    } else if (type == "command") {
        auto eq = value.find('=');
        if (eq != std::string::npos) {
            g_engine.command_entity(target, trim_str(value.substr(0, eq)), trim_str(value.substr(eq + 1)));
        } else if (!value.empty()) {
            g_engine.command_entity(target, trim_str(value), "");
        }
    }
}

static void evaluate_time_rules() {
    auto lookup = [](const std::string& eid) -> std::string {
        return g_engine.get_entity_state(eid);
    };
    g_automations.evaluate("system.time", lookup, execute_automation_action);
}

static std::string extract_token(struct mg_http_message* hm) {
    struct mg_str* hdr = mg_http_get_header(hm, "X-WiiHome-Token");
    if (hdr && hdr->len > 0) return std::string(hdr->buf, hdr->len);
    return "";
}

static std::string extract_ext_token(struct mg_http_message* hm) {
    struct mg_str* auth = mg_http_get_header(hm, "Authorization");
    if (auth && auth->len > 7) {
        std::string a(auth->buf, auth->len);
        if (a.rfind("Bearer ", 0) == 0 || a.rfind("bearer ", 0) == 0) {
            return trim_str(a.substr(7));
        }
    }
    struct mg_str* key = mg_http_get_header(hm, "X-API-Key");
    if (key && key->len > 0) return trim_str(std::string(key->buf, key->len));
    char qtok[128] = {};
    mg_http_get_var(&hm->query, "token", qtok, sizeof(qtok));
    return std::string(qtok);
}

static std::string extract_json_or_form(const struct mg_str& body, const char* key) {
    char fbuf[256] = {};
    if (mg_http_get_var(&body, key, fbuf, sizeof(fbuf)) > 0) {
        return std::string(fbuf);
    }
    std::string raw(body.buf, body.len);
    std::string needle = std::string("\"") + key + "\"";
    auto pos = raw.find(needle);
    if (pos == std::string::npos) return "";
    pos = raw.find(':', pos + needle.size());
    if (pos == std::string::npos) return "";
    ++pos;
    while (pos < raw.size() && std::isspace(static_cast<unsigned char>(raw[pos]))) ++pos;
    if (pos >= raw.size()) return "";
    if (raw[pos] == '"') {
        ++pos;
        std::string out;
        while (pos < raw.size() && raw[pos] != '"') {
            if (raw[pos] == '\\' && pos + 1 < raw.size()) ++pos;
            out.push_back(raw[pos++]);
        }
        return out;
    }
    // Unquoted JSON number or boolean (e.g. 22.5, true)
    size_t start = pos;
    while (pos < raw.size() && raw[pos] != ',' && raw[pos] != '}' && raw[pos] != ']' &&
           !std::isspace(static_cast<unsigned char>(raw[pos]))) {
        ++pos;
    }
    return raw.substr(start, pos - start);
}

static std::string get_body_var_str(const struct mg_str& body, const char* name) {
    std::vector<char> buf(body.len + 16, 0);
    int n = mg_http_get_var(&body, name, buf.data(), buf.size());
    return (n > 0) ? std::string(buf.data(), static_cast<size_t>(n)) : "";
}

static bool require_auth(struct mg_connection* c, struct mg_http_message* hm) {
    if (!g_config.auth_enabled) return true;
    if (g_config.is_token_valid(extract_token(hm))) return true;
    mg_http_reply(c, 401, "Content-Type: application/json\r\n", "{\"error\":\"unauthorized\"}");
    return false;
}

static void apply_mqtt_config(struct mg_mgr* mgr) {
    if (g_config.mqtt_enabled) {
        g_mqtt.start(mgr, g_config.mqtt_port, g_config.mqtt_user, g_config.mqtt_pass);
    } else {
        g_mqtt.stop();
    }
}

static std::string format_host_header(const std::string& url) {
    struct mg_str host = mg_url_host(url.c_str());
    uint16_t port = mg_url_port(url.c_str());
    bool ssl = mg_url_is_ssl(url.c_str());
    std::string h(host.buf, host.len);
    if ((ssl && port != 443) || (!ssl && port != 80)) {
        h += ":" + std::to_string(port);
    }
    return h;
}

// --- LUA ASYNC HTTP KLIENS ---
static void lua_http_handler(struct mg_connection* c, int ev, void* ev_data) {
    auto* job = static_cast<LuaHttpJob*>(c->fn_data);
    if (!job) return;

    if (ev == MG_EV_CONNECT) {
        if (mg_url_is_ssl(job->url.c_str())) {
            struct mg_tls_opts opts = {}; opts.ca = wii_home_ca_bundle();
            opts.name = mg_url_host(job->url.c_str());
            mg_tls_init(c, &opts);
        }
        std::string host_hdr = format_host_header(job->url);
        std::string req = job->method + " " + std::string(mg_url_uri(job->url.c_str())) + " HTTP/1.1\r\n"
                          "Host: " + host_hdr + "\r\n"
                          "User-Agent: Wii-Home/0.5.1\r\n"
                          "Accept: application/json\r\n"
                          "Accept-Encoding: identity\r\n"
                          "Connection: close\r\n";
        if (!job->bearer.empty()) {
            req += "Authorization: Bearer " + job->bearer + "\r\n";
        }
        if (!job->body.empty()) {
            req += "Content-Type: application/json\r\n"
                   "Content-Length: " + std::to_string(job->body.size()) + "\r\n";
        }
        req += "\r\n";
        if (!job->body.empty()) req += job->body;
        mg_send(c, req.data(), req.size());
    } else if (ev == MG_EV_READ) {
        if (c->recv.len > 131072) {
            c->is_closing = 1;
        }
    } else if (ev == MG_EV_POLL) {
        if (mg_millis() - job->start_ms > 8000) {
            c->is_closing = 1;
        }
    } else if (ev == MG_EV_HTTP_MSG) {
        auto* hm = static_cast<struct mg_http_message*>(ev_data);
        int status = mg_http_status(hm);
        size_t blen = std::min<size_t>(hm->body.len, 131072);
        std::string resp(hm->body.buf, blen);
        job->finished = true;
        c->is_closing = 1;
        g_engine.on_http_response(job->req_id, status, resp);
    } else if (ev == MG_EV_ERROR) {
        if (!job->finished) {
            job->finished = true;
            g_engine.on_http_response(job->req_id, 0, "error");
        }
        c->is_closing = 1;
    } else if (ev == MG_EV_CLOSE) {
        if (!job->finished) {
            job->finished = true;
            g_engine.on_http_response(job->req_id, 0, "closed");
        }
        if (g_active_lua_reqs > 0) --g_active_lua_reqs;
        delete job;
        c->fn_data = nullptr;
    }
}

static bool start_lua_http_request(const std::string& req_id, const std::string& method,
                                   const std::string& url, const std::string& bearer,
                                   const std::string& body) {
    if (!g_mgr || url.empty() || g_active_lua_reqs >= 4) return false;
    if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) return false;
    MemStats m = sysinfo_mem();
    if (m.avail_pct < 5.0) {
        std::cerr << "[RAM GUARD] 5% alatti szabad RAM (" << m.avail_pct << "%), HTTP keres blokkolva!\n";
        return false;
    }
    auto* job = new LuaHttpJob{req_id, method.empty() ? "GET" : method, url, bearer, body, mg_millis(), false};
    struct mg_connection* conn = mg_http_connect(g_mgr, url.c_str(), lua_http_handler, job);
    if (!conn) {
        delete job;
        return false;
    }
    ++g_active_lua_reqs;
    return true;
}

// --- BONGESZO OLDALI SCAN PROXY (0 BAJT TARTOS WII RAM!) ---
static void proxy_scan_handler(struct mg_connection* c, int ev, void* ev_data) {
    auto* job = static_cast<ProxyScanJob*>(c->fn_data);
    if (!job) return;

    auto reply_web = [&](int code, const std::string& json_body) {
        if (job->replied) return;
        job->replied = true;
        struct mg_connection* wc = find_conn_by_id(c->mgr, job->web_client_id);
        if (wc) {
            mg_http_reply(wc, code, "Content-Type: application/json\r\n", "%s", json_body.c_str());
        }
    };

    if (ev == MG_EV_CONNECT) {
        if (mg_url_is_ssl(job->url.c_str())) {
            struct mg_tls_opts opts = {}; opts.ca = wii_home_ca_bundle();
            opts.name = mg_url_host(job->url.c_str());
            mg_tls_init(c, &opts);
        }
        std::string host_hdr = format_host_header(job->url);
        std::cout << "[PROXY SCAN] Kapcsolodva, GET kuldese: " << job->url << "\n";
        std::string req = "GET " + std::string(mg_url_uri(job->url.c_str())) + " HTTP/1.1\r\n"
                          "Host: " + host_hdr + "\r\n"
                          "User-Agent: Wii-Home/0.5.1\r\n"
                          "Accept: application/json\r\n"
                          "Accept-Encoding: identity\r\n"
                          "Connection: close\r\n";
        if (!job->token.empty()) {
            req += "Authorization: Bearer " + job->token + "\r\n";
        }
        req += "\r\n";
        mg_send(c, req.data(), req.size());
    } else if (ev == MG_EV_READ) {
        if (c->recv.len > job->max_bytes) {
            reply_web(413, "{\"ok\":false,\"error\":\"A tavoli szerver valasza tul nagy a biztonsagos 5% RAM tartalekhoz!\"}");
            c->is_closing = 1;
        }
    } else if (ev == MG_EV_POLL) {
        if (mg_millis() - job->start_ms > 10000) {
            std::cout << "[PROXY SCAN] Idotullepes (10 mp): " << job->url << "\n";
            reply_web(504, "{\"ok\":false,\"error\":\"Idotullepes: a tavoli szerver nem valaszolt 10 mp alatt.\"}");
            c->is_closing = 1;
        }
    } else if (ev == MG_EV_HTTP_MSG) {
        auto* hm = static_cast<struct mg_http_message*>(ev_data);
        int status = mg_http_status(hm);
        struct mg_connection* wc = find_conn_by_id(c->mgr, job->web_client_id);
        if (!job->replied && wc) {
            job->replied = true;
            if (status == 200) {
                // Kozvetlenul tovabbitjuk a bongeszonek, majd azonnal felszabadul a memoria!
                std::cout << "[PROXY SCAN] Sikeres valasz (" << hm->body.len << " bajt) -> tovabbitas bongeszonek\n";
                mg_printf(wc, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %lu\r\n\r\n",
                          static_cast<unsigned long>(hm->body.len));
                mg_send(wc, hm->body.buf, hm->body.len);
            } else {
                std::cout << "[PROXY SCAN] Tavoli HTTP hiba: " << status << "\n";
                mg_http_reply(wc, 502, "Content-Type: application/json\r\n",
                              "{\"ok\":false,\"error\":\"Tavoli HTTP hiba: %d (ellenorizd az URL-t es a tokent!)\"}",
                              status);
            }
        }
        c->is_closing = 1;
    } else if (ev == MG_EV_ERROR) {
        const char* emsg = ev_data ? static_cast<const char*>(ev_data) : "kapcsolati hiba";
        std::cout << "[PROXY SCAN] Hiba: " << emsg << "\n";
        reply_web(502, "{\"ok\":false,\"error\":\"Nem sikerult csatlakozni a tavoli szerverhez: " + Engine::json_escape(emsg) + "\"}");
        c->is_closing = 1;
    } else if (ev == MG_EV_CLOSE) {
        if (!job->replied) {
            reply_web(502, "{\"ok\":false,\"error\":\"A tavoli szerver valasz nelkul bontotta a kapcsolatot.\"}");
        }
        delete job;
        c->fn_data = nullptr;
    }
}

// --- PLUGIN LETOLTES / FRISSITES ---
static void dl_handler(struct mg_connection* c, int ev, void* ev_data) {
    auto* job = static_cast<DownloadJob*>(c->fn_data);
    if (!job) return;
    auto reply_web = [&](int code, const std::string& body) {
        if (job->replied) return;
        job->replied = true;
        struct mg_connection* wc = find_conn_by_id(c->mgr, job->web_client_id);
        if (wc) mg_http_reply(wc, code, "Content-Type: application/json\r\n", "%s", body.c_str());
    };
    if (ev == MG_EV_CONNECT) {
        if (mg_url_is_ssl(job->url.c_str())) {
            struct mg_tls_opts opts = {}; opts.ca = wii_home_ca_bundle();
            opts.name = mg_url_host(job->url.c_str());
            mg_tls_init(c, &opts);
        }
        std::string host_hdr = format_host_header(job->url);
        std::string req = "GET " + std::string(mg_url_uri(job->url.c_str())) + " HTTP/1.1\r\n"
                          "Host: " + host_hdr + "\r\n"
                          "User-Agent: Wii-Home/0.5.1\r\n"
                          "Accept-Encoding: identity\r\n"
                          "Connection: close\r\n\r\n";
        mg_send(c, req.data(), req.size());
    } else if (ev == MG_EV_READ) {
        if (c->recv.len > 262144) {
            reply_web(413, "{\"ok\":false,\"error\":\"A plugin fajl tul nagy (>256 KB).\"}");
            c->is_closing = 1;
        }
    } else if (ev == MG_EV_POLL) {
        if (mg_millis() - job->start_ms > 10000) {
            reply_web(504, "{\"ok\":false,\"error\":\"Idotullepes a plugin letoltese kozben.\"}");
            c->is_closing = 1;
        }
    } else if (ev == MG_EV_HTTP_MSG) {
        auto* hm = static_cast<struct mg_http_message*>(ev_data);
        int status = mg_http_status(hm);
        if (status == 200 && hm->body.len > 0) {
            if (!Engine::is_valid_plugin_id(job->id)) {
                reply_web(400, "{\"ok\":false,\"error\":\"Ervenytelen plugin azonosito.\"}");
            } else {
                fs::create_directories(Engine::PLUGIN_DIR);
                std::string final_path = std::string(Engine::PLUGIN_DIR) + "/" + job->id + ".lua";
                std::string tmp_path = final_path + ".tmp";
                std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
                out.write(hm->body.buf, hm->body.len);
                out.close();
                std::error_code ec;
                if (out.good()) {
                    fs::rename(tmp_path, final_path, ec);
                }
                if (!out.good() || ec) {
                    fs::remove(tmp_path, ec);
                    reply_web(500, "{\"ok\":false,\"error\":\"Nem sikerult menteni a plugin fajlt.\"}");
                } else {
                    g_engine.reload();
                    reply_web(200, "{\"ok\":true}");
                }
            }
        } else {
            reply_web(502, "{\"ok\":false,\"error\":\"Tavoli HTTP hiba: " + std::to_string(status) + "\"}");
        }
        c->is_closing = 1;
    } else if (ev == MG_EV_ERROR) {
        const char* emsg = ev_data ? static_cast<const char*>(ev_data) : "ismeretlen hiba";
        std::cout << "[PLUGIN DL] Hiba (" << job->url << "): " << emsg << "\n";
        reply_web(502, "{\"ok\":false,\"error\":\"Letoltesi hiba: " + Engine::json_escape(emsg) + "\"}");
        c->is_closing = 1;
    } else if (ev == MG_EV_CLOSE) {
        if (!job->replied) {
            reply_web(502, "{\"ok\":false,\"error\":\"A szerver megszakitotta a letoltest.\"}");
        }
        delete job;
        c->fn_data = nullptr;
    }
}

// --- PLUGIN REPO ELLENORZES (HIVATALOS + KULSO REPOK, 6 ORANKENT + KEZI) ---
static void repo_check_handler(struct mg_connection* c, int ev, void* ev_data);

static void advance_repo_job(struct mg_mgr* mgr, RepoCheckJob* job) {
    while (job->index < job->urls.size()) {
        const std::string& cur_url = job->urls[job->index];
        bool is_off = job->is_official[job->index];
        job->start_ms = mg_millis();
        job->step_done = false;
        struct mg_connection* conn = mg_http_connect(mgr, cur_url.c_str(), repo_check_handler, job);
        if (conn) {
            return;
        }
        if (is_off) {
            g_engine.set_repo_check_status("Nem indítható a repó kapcsolat");
        } else {
            job->ext_err++;
        }
        job->index++;
    }

    if (job->ext_total > 0) {
        if (job->ext_err == 0) {
            g_engine.set_ext_repo_check_status(
                "Rendben (" + std::to_string(job->ext_ok) + " külső repó ellenőrizve)");
        } else {
            g_engine.set_ext_repo_check_status(
                "Részleges (" + std::to_string(job->ext_ok) + " OK, " + std::to_string(job->ext_err) + " hiba)");
        }
    }

    if (job->web_client_id != 0) {
        struct mg_connection* wc = find_conn_by_id(mgr, job->web_client_id);
        if (wc) {
            std::string resp = "{\"ok\":true,\"repo\":" + g_engine.repo_status_json() +
                               ",\"catalog\":" + g_engine.catalog_json(g_config.plugin_repo_url, g_config.external_plugin_repos) + "}";
            mg_http_reply(wc, 200, "Content-Type: application/json\r\n", "%s", resp.c_str());
        }
    }
    g_repo_check_running = false;
    delete job;
}

static void repo_check_handler(struct mg_connection* c, int ev, void* ev_data) {
    auto* job = static_cast<RepoCheckJob*>(c->fn_data);
    if (!job || job->index >= job->urls.size()) return;
    const std::string cur_url = job->urls[job->index];
    const bool is_off = job->is_official[job->index];

    if (ev == MG_EV_CONNECT) {
        if (mg_url_is_ssl(cur_url.c_str())) {
            struct mg_tls_opts opts = {}; opts.ca = wii_home_ca_bundle();
            opts.name = mg_url_host(cur_url.c_str());
            mg_tls_init(c, &opts);
        }
        std::string host_hdr = format_host_header(cur_url);
        std::string req = "GET " + std::string(mg_url_uri(cur_url.c_str())) + " HTTP/1.1\r\n"
                          "Host: " + host_hdr + "\r\n"
                          "User-Agent: Wii-Home/0.5.1\r\n"
                          "Accept: application/json\r\n"
                          "Accept-Encoding: identity\r\n"
                          "Connection: close\r\n\r\n";
        mg_send(c, req.data(), req.size());
    } else if (ev == MG_EV_READ) {
        if (c->recv.len > 131072) {
            if (is_off) g_engine.set_repo_check_status("Hiba: túl nagy registry.json (>128 KB)");
            else job->ext_err++;
            job->step_done = true;
            c->is_closing = 1;
        }
    } else if (ev == MG_EV_POLL) {
        if (mg_millis() - job->start_ms > 10000) {
            if (is_off) g_engine.set_repo_check_status("Időtúllépés (a repó nem válaszolt 10 mp alatt)");
            else job->ext_err++;
            job->step_done = true;
            c->is_closing = 1;
        }
    } else if (ev == MG_EV_HTTP_MSG) {
        auto* hm = static_cast<struct mg_http_message*>(ev_data);
        int status = mg_http_status(hm);
        if (status == 200 && hm->body.len > 0) {
            std::string body(hm->body.buf, std::min<size_t>(hm->body.len, 131072));
            if (is_off) {
                g_engine.apply_registry_json(body, "", cur_url);
                std::cout << "[PLUGIN REPO] Hivatalos repo frissitve: " << cur_url << "\n";
            } else {
                g_engine.append_external_registry_json(body, cur_url);
                job->ext_ok++;
                std::cout << "[PLUGIN REPO] Kulso repo frissitve: " << cur_url << "\n";
            }
        } else {
            if (is_off) g_engine.set_repo_check_status("A repó még nem elérhető (HTTP " + std::to_string(status) + ")");
            else job->ext_err++;
        }
        job->step_done = true;
        c->is_closing = 1;
    } else if (ev == MG_EV_ERROR) {
        const char* emsg = ev_data ? static_cast<const char*>(ev_data) : "ismeretlen hiba";
        std::cout << "[PLUGIN REPO] Hiba (" << cur_url << "): " << emsg << "\n";
        if (!job->step_done) {
            if (is_off) g_engine.set_repo_check_status(std::string("Nem érhető el a plugin repó: ") + emsg);
            else job->ext_err++;
            job->step_done = true;
        }
        c->is_closing = 1;
    } else if (ev == MG_EV_CLOSE) {
        if (!job->step_done) {
            if (is_off) g_engine.set_repo_check_status("Kapcsolat megszakadt a repó ellenőrzésekor");
            else job->ext_err++;
        }
        c->fn_data = nullptr;
        job->index++;
        advance_repo_job(c->mgr, job);
    }
}

static bool trigger_repo_check(struct mg_mgr* mgr, unsigned long web_client_id = 0) {
    if (!mgr || g_repo_check_running) return false;
    MemStats m = sysinfo_mem();
    if (m.avail_pct < 5.0) {
        g_engine.set_repo_check_status("Kihagyva (5% alatti szabad RAM)");
        return false;
    }

    std::string off_url = trim_str(g_config.plugin_repo_url);
    if (off_url.empty()) off_url = AppConfig::OFFICIAL_PLUGIN_REPO_URL;

    auto* job = new RepoCheckJob();
    job->web_client_id = web_client_id;

    if (off_url.rfind("http://", 0) == 0 || off_url.rfind("https://", 0) == 0) {
        job->urls.push_back(off_url);
        job->is_official.push_back(true);
    } else {
        g_engine.set_repo_check_status("Nincs érvényes repó URL megadva");
    }

    g_engine.clear_external_catalog();
    for (const auto& eu : g_config.external_plugin_repos) {
        std::string cu = trim_str(eu);
        if (cu.rfind("http://", 0) == 0 || cu.rfind("https://", 0) == 0) {
            job->urls.push_back(cu);
            job->is_official.push_back(false);
            job->ext_total++;
        }
    }
    if (job->ext_total == 0) {
        g_engine.set_ext_repo_check_status("Nincs külső repó megadva");
    }

    if (job->urls.empty()) {
        delete job;
        return false;
    }

    g_repo_check_running = true;
    advance_repo_job(mgr, job);
    return true;
}

// --- HA BRIDGE & WII API BRIDGE KONFIG SEGEDEK ---
static std::string read_ha_config_json() {
    std::string url, area = "Home Assistant";
    bool has_token = false;
    int poll_sec = 10;
    std::vector<std::pair<std::string, std::string>> ents;

    std::ifstream in(Engine::HA_CONF_FILE);
    std::string line;
    while (std::getline(in, line)) {
        auto pos = line.find('=');
        if (pos == std::string::npos) continue;
        std::string k = trim_str(line.substr(0, pos));
        std::string v = trim_str(line.substr(pos + 1));
        if (k == "url") url = v;
        else if (k == "token" && !v.empty()) has_token = true;
        else if (k == "poll_sec") { int s = std::atoi(v.c_str()); if (s >= 2 && s <= 3600) poll_sec = s; }
        else if (k == "area" && !v.empty()) area = v;
        else if (k == "entity" && !v.empty()) {
            auto bar = v.find('|');
            if (bar != std::string::npos) ents.push_back({v.substr(0, bar), v.substr(bar + 1)});
            else ents.push_back({v, v});
        }
    }

    std::string json = "{\"url\":\"" + Engine::json_escape(url) + "\""
                       ",\"has_token\":" + (has_token ? "true" : "false") +
                       ",\"poll_sec\":" + std::to_string(poll_sec) +
                       ",\"area\":\"" + Engine::json_escape(area) + "\""
                       ",\"entities\":[";
    for (size_t i = 0; i < ents.size(); ++i) {
        if (i > 0) json += ",";
        json += "{\"id\":\"" + Engine::json_escape(ents[i].first) + "\""
                ",\"name\":\"" + Engine::json_escape(ents[i].second) + "\"}";
    }
    return json + "]}";
}

static std::string read_saved_token(const char* conf_path, const char* key_name) {
    std::ifstream in(conf_path);
    std::string line;
    while (std::getline(in, line)) {
        auto pos = line.find('=');
        if (pos == std::string::npos) continue;
        if (trim_str(line.substr(0, pos)) == key_name) {
            return trim_str(line.substr(pos + 1));
        }
    }
    return "";
}

static std::string read_wii_api_config_json() {
    bool api_enabled = true;
    std::string api_token = "wii-api-default-key";
    std::string export_mode = "all";
    std::vector<std::string> export_ents;

    std::string peer_url, peer_area = "Távoli Wii-Home";
    bool has_peer_token = false;
    int peer_poll_sec = 10;
    std::vector<std::pair<std::string, std::string>> peer_ents;

    std::ifstream in(Engine::API_CONF_FILE);
    std::string line;
    while (std::getline(in, line)) {
        auto pos = line.find('=');
        if (pos == std::string::npos) continue;
        std::string k = trim_str(line.substr(0, pos));
        std::string v = trim_str(line.substr(pos + 1));
        if (k == "api_enabled") api_enabled = (v == "1" || v == "true");
        else if (k == "api_token" && !v.empty()) api_token = v;
        else if (k == "export_mode" && (v == "all" || v == "selected")) export_mode = v;
        else if (k == "export_entity" && !v.empty()) export_ents.push_back(v);
        else if (k == "peer_url") peer_url = v;
        else if (k == "peer_token" && !v.empty()) has_peer_token = true;
        else if (k == "peer_poll_sec") { int s = std::atoi(v.c_str()); if (s >= 2 && s <= 3600) peer_poll_sec = s; }
        else if (k == "peer_area" && !v.empty()) peer_area = v;
        else if (k == "peer_entity" && !v.empty()) {
            auto bar = v.find('|');
            if (bar != std::string::npos) peer_ents.push_back({v.substr(0, bar), v.substr(bar + 1)});
            else peer_ents.push_back({v, v});
        }
    }

    std::string json = "{\"api_enabled\":" + std::string(api_enabled ? "true" : "false") +
                       ",\"api_token\":\"" + Engine::json_escape(api_token) + "\""
                       ",\"export_mode\":\"" + Engine::json_escape(export_mode) + "\""
                       ",\"export_entities\":[";
    for (size_t i = 0; i < export_ents.size(); ++i) {
        if (i > 0) json += ",";
        json += "\"" + Engine::json_escape(export_ents[i]) + "\"";
    }
    json += "],\"peer_url\":\"" + Engine::json_escape(peer_url) + "\""
            ",\"has_peer_token\":" + (has_peer_token ? "true" : "false") +
            ",\"peer_poll_sec\":" + std::to_string(peer_poll_sec) +
            ",\"peer_area\":\"" + Engine::json_escape(peer_area) + "\""
            ",\"peer_entities\":[";
    for (size_t i = 0; i < peer_ents.size(); ++i) {
        if (i > 0) json += ",";
        json += "{\"id\":\"" + Engine::json_escape(peer_ents[i].first) + "\""
                ",\"name\":\"" + Engine::json_escape(peer_ents[i].second) + "\"}";
    }
    return json + "]}";
}

static std::vector<std::pair<std::string, std::string>> parse_entity_lines(const std::string& raw) {
    std::vector<std::pair<std::string, std::string>> out;
    std::stringstream ss(raw);
    std::string line;
    while (std::getline(ss, line)) {
        line = clean_line_val(line);
        if (line.empty()) continue;
        auto bar = line.find('|');
        if (bar != std::string::npos) {
            std::string id = trim_str(line.substr(0, bar));
            std::string nm = trim_str(line.substr(bar + 1));
            if (!id.empty()) out.push_back({id, nm.empty() ? id : nm});
        } else {
            out.push_back({line, line});
        }
    }
    return out;
}

static void http_handler(struct mg_connection* c, int ev, void* ev_data) {
    if (ev != MG_EV_HTTP_MSG) return;
    auto* hm = static_cast<struct mg_http_message*>(ev_data);

    // --- 1. SAJAT KULSO REST API (/api/ext/...) — HA vagy masik Wii-Home szamara ---
    if (mg_match(hm->uri, mg_str("/api/ext/#"), nullptr)) {
        if (!g_engine.is_plugin_active("wii_api_bridge") || !g_engine.ext_api_config().enabled) {
            mg_http_reply(c, 503, "Content-Type: application/json\r\n",
                          "{\"error\":\"wii_api_bridge plugin kikapcsolva vagy nem telepitett\"}");
            return;
        }
        const std::string& expected = g_engine.ext_api_config().token;
        if (!expected.empty() && extract_ext_token(hm) != expected) {
            mg_http_reply(c, 401, "Content-Type: application/json\r\n",
                          "{\"error\":\"ervenytelen API kulcs\"}");
            return;
        }

        if (mg_match(hm->uri, mg_str("/api/ext/info"), nullptr)) {
            MemStats m = sysinfo_mem();
            mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                          "{\"name\":\"%s\",\"core_version\":\"%s\",\"webui_version\":\"%s\",\"ram_avail_pct\":%.1f,\"entities\":%lu}",
                          Engine::json_escape(g_config.home_name).c_str(),
                          CoreUpdater::CORE_VERSION,
                          Engine::json_escape(g_updater.webui_version()).c_str(),
                          m.avail_pct, static_cast<unsigned long>(g_engine.entity_count()));
        } else if (mg_match(hm->uri, mg_str("/api/ext/states"), nullptr)) {
            std::string body = g_engine.ext_states_json();
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", body.c_str());
        } else if (mg_match(hm->uri, mg_str("/api/ext/states/#"), nullptr)) {
            std::string eid = (hm->uri.len > 16) ? std::string(hm->uri.buf + 16, hm->uri.len - 16) : "";
            std::string body = g_engine.ext_single_state_json(eid);
            if (body.empty()) {
                mg_http_reply(c, 404, "Content-Type: application/json\r\n", "{\"error\":\"entity_not_exported\"}");
            } else {
                mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", body.c_str());
            }
        } else if (mg_match(hm->uri, mg_str("/api/ext/services/#"), nullptr)) {
            // /api/ext/services/<domain>/<service>
            std::string rest = (hm->uri.len > 18) ? std::string(hm->uri.buf + 18, hm->uri.len - 18) : "";
            auto slash = rest.find('/');
            std::string service = (slash != std::string::npos) ? rest.substr(slash + 1) : rest;
            std::string eid = extract_json_or_form(hm->body, "entity_id");
            std::string st  = extract_json_or_form(hm->body, "state");
            if (eid.empty() || !g_engine.is_entity_exported(eid)) {
                mg_http_reply(c, 404, "Content-Type: application/json\r\n", "{\"ok\":false,\"error\":\"entity_not_exported\"}");
                return;
            }
            if (service == "turn_on") {
                g_engine.command_entity(eid, "turn_on", "");
            } else if (service == "turn_off") {
                g_engine.command_entity(eid, "turn_off", "");
            } else if (service == "toggle") {
                g_engine.command_entity(eid, "toggle", "");
            } else if (service == "set_state" && !st.empty()) {
                g_engine.set_entity_state(eid, st, true);
            } else if (service == "set_temperature") {
                std::string v = extract_json_or_form(hm->body, "temperature");
                if (v.empty()) v = extract_json_or_form(hm->body, "value");
                g_engine.command_entity(eid, "set_temperature", v);
            } else if (service == "set_hvac_mode") {
                std::string v = extract_json_or_form(hm->body, "hvac_mode");
                if (v.empty()) v = extract_json_or_form(hm->body, "value");
                g_engine.command_entity(eid, "set_hvac_mode", v);
            } else if (service == "set_preset_mode") {
                std::string v = extract_json_or_form(hm->body, "preset_mode");
                if (v.empty()) v = extract_json_or_form(hm->body, "value");
                g_engine.command_entity(eid, "set_preset_mode", v);
            } else if (service == "set_brightness") {
                std::string v = extract_json_or_form(hm->body, "brightness");
                if (v.empty()) v = extract_json_or_form(hm->body, "value");
                g_engine.command_entity(eid, "set_brightness", v);
            } else if (service == "set_percentage") {
                std::string v = extract_json_or_form(hm->body, "percentage");
                if (v.empty()) v = extract_json_or_form(hm->body, "value");
                g_engine.command_entity(eid, "set_percentage", v);
            } else if (service == "open_cover" || service == "close_cover" || service == "stop_cover") {
                g_engine.command_entity(eid, service, "");
            } else if (service == "set_cover_position") {
                std::string v = extract_json_or_form(hm->body, "position");
                if (v.empty()) v = extract_json_or_form(hm->body, "value");
                g_engine.command_entity(eid, "set_cover_position", v);
            } else if (service == "select_option") {
                std::string v = extract_json_or_form(hm->body, "option");
                if (v.empty()) v = extract_json_or_form(hm->body, "value");
                g_engine.command_entity(eid, "select_option", v);
            } else if (service == "set_value") {
                std::string v = extract_json_or_form(hm->body, "value");
                g_engine.command_entity(eid, "set_value", v);
            } else {
                mg_http_reply(c, 400, "Content-Type: application/json\r\n", "{\"ok\":false,\"error\":\"unknown_service\"}");
                return;
            }
            std::string updated = g_engine.ext_single_state_json(eid);
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", updated.c_str());
        } else {
            mg_http_reply(c, 404, "Content-Type: application/json\r\n", "{\"error\":\"not_found\"}");
        }
        return;
    }

    // --- 2. PUBLIKUS AUTH VEGPPONTOK ---
    if (mg_match(hm->uri, mg_str("/api/auth/status"), nullptr)) {
        bool ok = g_config.is_token_valid(extract_token(hm));
        mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                      "{\"auth_enabled\":%s,\"authenticated\":%s,\"home_name\":\"%s\",\"language\":\"%s\"}",
                      g_config.auth_enabled ? "true" : "false",
                      ok ? "true" : "false",
                      Engine::json_escape(g_config.home_name).c_str(),
                      Engine::json_escape(g_config.language).c_str());
        return;
    }
    if (mg_match(hm->uri, mg_str("/api/auth/login"), nullptr)) {
        char user[64] = {}, pass[128] = {};
        mg_http_get_var(&hm->body, "username", user, sizeof(user));
        mg_http_get_var(&hm->body, "password", pass, sizeof(pass));
        if (g_config.verify_login(user, pass)) {
            std::string tok = g_config.issue_token();
            mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                          "{\"ok\":true,\"token\":\"%s\"}", tok.c_str());
        } else {
            mg_http_reply(c, 401, "Content-Type: application/json\r\n", "{\"ok\":false}");
        }
        return;
    }
    if (mg_match(hm->uri, mg_str("/api/auth/logout"), nullptr)) {
        g_config.clear_token();
        mg_http_reply(c, 200, "Content-Type: application/json\r\n", "{\"ok\":true}");
        return;
    }

    // --- 3. VEDETT BELSO API VEGPPONTOK ---
    if (mg_match(hm->uri, mg_str("/api/#"), nullptr)) {
        if (!require_auth(c, hm)) return;

        if (mg_match(hm->uri, mg_str("/api/sysinfo"), nullptr)) {
            std::string body = sysinfo_json(g_engine.lua_memory_kb(), g_engine.device_count(),
                                            g_engine.entity_count(), g_engine.plugin_count(),
                                            g_mqtt.client_count());
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", body.c_str());
        } else if (mg_match(hm->uri, mg_str("/api/states"), nullptr)) {
            std::string body = g_engine.states_json();
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", body.c_str());
        } else if (mg_match(hm->uri, mg_str("/api/devices"), nullptr)) {
            std::string body = g_engine.devices_json();
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", body.c_str());
        } else if (mg_match(hm->uri, mg_str("/api/areas"), nullptr)) {
            std::string body = g_engine.areas_json();
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", body.c_str());
        } else if (mg_match(hm->uri, mg_str("/api/areas/add"), nullptr)) {
            char name[128] = {};
            mg_http_get_var(&hm->body, "name", name, sizeof(name));
            bool ok = g_engine.add_area(name);
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "{\"ok\":%s}", ok ? "true" : "false");
        } else if (mg_match(hm->uri, mg_str("/api/areas/rename"), nullptr)) {
            char old_name[128] = {}, new_name[128] = {};
            mg_http_get_var(&hm->body, "old_name", old_name, sizeof(old_name));
            mg_http_get_var(&hm->body, "new_name", new_name, sizeof(new_name));
            bool ok = g_engine.rename_area(old_name, new_name);
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "{\"ok\":%s}", ok ? "true" : "false");
        } else if (mg_match(hm->uri, mg_str("/api/areas/delete"), nullptr)) {
            char name[128] = {};
            mg_http_get_var(&hm->body, "name", name, sizeof(name));
            bool ok = g_engine.delete_area(name);
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "{\"ok\":%s}", ok ? "true" : "false");
        } else if (mg_match(hm->uri, mg_str("/api/devices/rename"), nullptr)) {
            char id[128] = {}, name[128] = {}, area[128] = {};
            mg_http_get_var(&hm->body, "id", id, sizeof(id));
            mg_http_get_var(&hm->body, "name", name, sizeof(name));
            mg_http_get_var(&hm->body, "area", area, sizeof(area));
            bool ok = g_engine.rename_device(id, name, area);
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "{\"ok\":%s}", ok ? "true" : "false");
        } else if (mg_match(hm->uri, mg_str("/api/entities/rename"), nullptr) ||
                   mg_match(hm->uri, mg_str("/api/entities/update"), nullptr)) {
            char id[128] = {}, name[128] = {}, show[16] = {}, area[128] = {};
            mg_http_get_var(&hm->body, "id", id, sizeof(id));
            mg_http_get_var(&hm->body, "name", name, sizeof(name));
            mg_http_get_var(&hm->body, "show_in_room", show, sizeof(show));
            mg_http_get_var(&hm->body, "area", area, sizeof(area));
            int vis_opt = -1;
            if (show[0]) vis_opt = (std::string(show) == "1" || std::string(show) == "true") ? 1 : 0;
            bool ok = g_engine.update_entity(id, name, vis_opt, area);
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "{\"ok\":%s}", ok ? "true" : "false");
        } else if (mg_match(hm->uri, mg_str("/api/dummies/add"), nullptr)) {
            char type[32] = "switch", id[128] = {}, name[128] = {}, area[128] = {}, state[128] = {}, show[16] = "1";
            mg_http_get_var(&hm->body, "type", type, sizeof(type));
            mg_http_get_var(&hm->body, "id", id, sizeof(id));
            mg_http_get_var(&hm->body, "name", name, sizeof(name));
            mg_http_get_var(&hm->body, "area", area, sizeof(area));
            mg_http_get_var(&hm->body, "state", state, sizeof(state));
            mg_http_get_var(&hm->body, "show_in_room", show, sizeof(show));
            if (name[0] || id[0]) {
                bool vis = (std::string(show) == "1" || std::string(show) == "true");
                std::string created = g_engine.add_dummy(type, id, name, area, state, vis);
                mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                              "{\"ok\":true,\"id\":\"%s\"}", Engine::json_escape(created).c_str());
            } else {
                mg_http_reply(c, 400, "Content-Type: application/json\r\n", "{\"ok\":false}");
            }
        } else if (mg_match(hm->uri, mg_str("/api/dummies/set"), nullptr)) {
            char id[128] = {}, state[128] = {};
            mg_http_get_var(&hm->body, "id", id, sizeof(id));
            mg_http_get_var(&hm->body, "state", state, sizeof(state));
            if (id[0]) {
                g_engine.set_entity_state(id, state, false);
                mg_http_reply(c, 200, "Content-Type: application/json\r\n", "{\"ok\":true}");
            } else {
                mg_http_reply(c, 400, "Content-Type: application/json\r\n", "{\"ok\":false}");
            }
        } else if (mg_match(hm->uri, mg_str("/api/dummies/delete"), nullptr)) {
            char id[128] = {};
            mg_http_get_var(&hm->body, "id", id, sizeof(id));
            bool ok = g_engine.delete_dummy(id);
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "{\"ok\":%s}", ok ? "true" : "false");
        } else if (mg_match(hm->uri, mg_str("/api/proxy/scan"), nullptr)) {
            // Bongeszo oldali scanneles proxy (HA /api/states vagy Peer /api/ext/states) — 0 bajt mentes!
            std::string url   = clean_line_val(get_body_var_str(hm->body, "url"));
            std::string token = clean_line_val(get_body_var_str(hm->body, "token"));
            std::string kind  = clean_line_val(get_body_var_str(hm->body, "kind"));
            if (url.empty() || (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0)) {
                mg_http_reply(c, 400, "Content-Type: application/json\r\n",
                              "{\"ok\":false,\"error\":\"Ervenytelen URL (http:// vagy https:// kell)!\"}");
                return;
            }
            if (token.empty()) {
                token = (kind == "peer")
                    ? read_saved_token(Engine::API_CONF_FILE, "peer_token")
                    : read_saved_token(Engine::HA_CONF_FILE, "token");
            }
            while (!url.empty() && url.back() == '/') url.pop_back();
            std::string target_url = url + ((kind == "peer") ? "/api/ext/states" : "/api/states");

            MemStats m = sysinfo_mem();
            if (m.usable_kb < 256) {
                mg_http_reply(c, 507, "Content-Type: application/json\r\n",
                              "{\"ok\":false,\"error\":\"Nincs eleg szabad RAM az 5%%-os biztonsagi tartalek felett!\"}");
                return;
            }
            size_t max_bytes = std::min<size_t>(4 * 1024 * 1024, static_cast<size_t>(m.usable_kb) * 512);
            std::cout << "[PROXY SCAN] Inditas: " << target_url << " (max " << (max_bytes / 1024) << " KB)\n";
            auto* job = new ProxyScanJob{target_url, token, c->id, max_bytes, mg_millis(), false};
            struct mg_connection* up = mg_http_connect(c->mgr, target_url.c_str(), proxy_scan_handler, job);
            if (!up) {
                delete job;
                mg_http_reply(c, 502, "Content-Type: application/json\r\n",
                              "{\"ok\":false,\"error\":\"Nem sikerult elinditani a kapcsolatot.\"}");
            }
            return;
        } else if (mg_match(hm->uri, mg_str("/api/ha/config"), nullptr)) {
            std::string body = read_ha_config_json();
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", body.c_str());
        } else if (mg_match(hm->uri, mg_str("/api/ha/save"), nullptr)) {
            std::string url      = clean_line_val(get_body_var_str(hm->body, "url"));
            std::string token    = clean_line_val(get_body_var_str(hm->body, "token"));
            std::string poll_s   = clean_line_val(get_body_var_str(hm->body, "poll_sec"));
            std::string area     = clean_line_val(get_body_var_str(hm->body, "area"));
            std::string ents_raw = get_body_var_str(hm->body, "entities");

            while (!url.empty() && url.back() == '/') url.pop_back();
            if (token.empty()) token = read_saved_token(Engine::HA_CONF_FILE, "token");
            int poll_sec = std::atoi(poll_s.c_str());
            if (poll_sec < 2 || poll_sec > 3600) poll_sec = 10;
            if (area.empty()) area = "Home Assistant";

            auto ents = parse_entity_lines(ents_raw);

            // Szerveroldali 5%-os RAM tartalek ellenorzes (16 KB / importalt entitas)
            MemStats m = sysinfo_mem();
            long est_kb = static_cast<long>(ents.size()) * 16;
            if (est_kb > m.usable_kb) {
                mg_http_reply(c, 400, "Content-Type: application/json\r\n",
                              "{\"ok\":false,\"error\":\"A kivalasztott %lu entitas tullepi az 5%%-os RAM tartalek korlatot!\"}",
                              static_cast<unsigned long>(ents.size()));
                return;
            }

            fs::create_directories("config");
            std::ofstream out(Engine::HA_CONF_FILE, std::ios::trunc);
            out << "url=" << url << "\n";
            out << "token=" << token << "\n";
            out << "poll_sec=" << poll_sec << "\n";
            out << "area=" << area << "\n";
            for (const auto& [eid, nm] : ents) {
                out << "entity=" << eid << "|" << nm << "\n";
            }
            out.close();
            g_engine.ensure_area(area);
            g_engine.reload();
            mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                          "{\"ok\":true,\"count\":%lu}", static_cast<unsigned long>(ents.size()));
        } else if (mg_match(hm->uri, mg_str("/api/wii_api/config"), nullptr)) {
            std::string body = read_wii_api_config_json();
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", body.c_str());
        } else if (mg_match(hm->uri, mg_str("/api/wii_api/save"), nullptr)) {
            std::string api_en     = clean_line_val(get_body_var_str(hm->body, "api_enabled"));
            std::string api_tok    = clean_line_val(get_body_var_str(hm->body, "api_token"));
            std::string exp_mode   = clean_line_val(get_body_var_str(hm->body, "export_mode"));
            std::string exp_raw    = get_body_var_str(hm->body, "export_entities");
            std::string peer_url   = clean_line_val(get_body_var_str(hm->body, "peer_url"));
            std::string peer_tok   = clean_line_val(get_body_var_str(hm->body, "peer_token"));
            std::string peer_poll  = clean_line_val(get_body_var_str(hm->body, "peer_poll_sec"));
            std::string peer_area  = clean_line_val(get_body_var_str(hm->body, "peer_area"));
            std::string peer_raw   = get_body_var_str(hm->body, "peer_entities");

            while (!peer_url.empty() && peer_url.back() == '/') peer_url.pop_back();
            if (api_tok.empty())  api_tok  = read_saved_token(Engine::API_CONF_FILE, "api_token");
            if (api_tok.empty())  api_tok  = "wii-api-default-key";
            if (peer_tok.empty()) peer_tok = read_saved_token(Engine::API_CONF_FILE, "peer_token");
            if (exp_mode != "selected") exp_mode = "all";
            int p_sec = std::atoi(peer_poll.c_str());
            if (p_sec < 2 || p_sec > 3600) p_sec = 10;
            if (peer_area.empty()) peer_area = "Távoli Wii-Home";

            auto peer_ents = parse_entity_lines(peer_raw);

            // Szerveroldali 5%-os RAM tartalek ellenorzes a peer entitasokra is
            MemStats m = sysinfo_mem();
            long est_kb = static_cast<long>(peer_ents.size()) * 16;
            if (est_kb > m.usable_kb) {
                mg_http_reply(c, 400, "Content-Type: application/json\r\n",
                              "{\"ok\":false,\"error\":\"A kivalasztott %lu peer entitas tullepi az 5%%-os RAM tartalek korlatot!\"}",
                              static_cast<unsigned long>(peer_ents.size()));
                return;
            }

            fs::create_directories("config");
            std::ofstream out(Engine::API_CONF_FILE, std::ios::trunc);
            out << "api_enabled=" << ((api_en == "0" || api_en == "false") ? "0" : "1") << "\n";
            out << "api_token=" << api_tok << "\n";
            out << "export_mode=" << exp_mode << "\n";
            {
                std::stringstream ss(exp_raw);
                std::string eline;
                while (std::getline(ss, eline)) {
                    eline = clean_line_val(eline);
                    if (!eline.empty()) out << "export_entity=" << eline << "\n";
                }
            }
            out << "peer_url=" << peer_url << "\n";
            out << "peer_token=" << peer_tok << "\n";
            out << "peer_poll_sec=" << p_sec << "\n";
            out << "peer_area=" << peer_area << "\n";
            for (const auto& [eid, nm] : peer_ents) {
                out << "peer_entity=" << eid << "|" << nm << "\n";
            }
            out.close();
            if (!peer_ents.empty()) g_engine.ensure_area(peer_area);
            g_engine.reload();
            mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                          "{\"ok\":true,\"peer_count\":%lu}", static_cast<unsigned long>(peer_ents.size()));
        } else if (mg_match(hm->uri, mg_str("/api/automations"), nullptr)) {
            std::string body = g_automations.to_json();
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", body.c_str());
        } else if (mg_match(hm->uri, mg_str("/api/automations/load_demos"), nullptr)) {
            int added = g_automations.load_demo_rules();
            if (added > 0) evaluate_time_rules();
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "{\"ok\":true,\"added\":%d}", added);
        } else if (mg_match(hm->uri, mg_str("/api/automations/add"), nullptr)) {
            char name[128] = {}, enabled[16] = {};
            char branches_buf[8192] = {};
            mg_http_get_var(&hm->body, "name", name, sizeof(name));
            mg_http_get_var(&hm->body, "enabled", enabled, sizeof(enabled));
            mg_http_get_var(&hm->body, "branches", branches_buf, sizeof(branches_buf));
            auto branches = AutomationManager::parse_branches_encoded(branches_buf);
            if (name[0] && !branches.empty()) {
                AutomationRule r;
                r.name = name;
                r.enabled = enabled[0] ? (std::string(enabled) == "1" || std::string(enabled) == "true") : true;
                r.branches = std::move(branches);
                std::string id = g_automations.add_rule(r);
                evaluate_time_rules();
                mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                              "{\"ok\":true,\"id\":\"%s\"}", Engine::json_escape(id).c_str());
            } else {
                mg_http_reply(c, 400, "Content-Type: application/json\r\n",
                              "{\"ok\":false,\"error\":\"Hianyzo nev vagy ervenytelen lepcsok\"}");
            }
        } else if (mg_match(hm->uri, mg_str("/api/automations/update"), nullptr)) {
            char id[64] = {}, name[128] = {}, enabled[16] = {};
            char branches_buf[8192] = {};
            mg_http_get_var(&hm->body, "id", id, sizeof(id));
            mg_http_get_var(&hm->body, "name", name, sizeof(name));
            mg_http_get_var(&hm->body, "enabled", enabled, sizeof(enabled));
            mg_http_get_var(&hm->body, "branches", branches_buf, sizeof(branches_buf));
            auto branches = AutomationManager::parse_branches_encoded(branches_buf);
            int en_opt = -1;
            if (enabled[0]) en_opt = (std::string(enabled) == "1" || std::string(enabled) == "true") ? 1 : 0;
            bool ok = (id[0] && !branches.empty()) && g_automations.update_rule(id, name, branches, en_opt);
            if (ok) evaluate_time_rules();
            mg_http_reply(c, ok ? 200 : 400, "Content-Type: application/json\r\n",
                          "{\"ok\":%s}", ok ? "true" : "false");
        } else if (mg_match(hm->uri, mg_str("/api/automations/toggle"), nullptr)) {
            char id[64] = {};
            mg_http_get_var(&hm->body, "id", id, sizeof(id));
            bool ok = g_automations.toggle_rule(id);
            if (ok) evaluate_time_rules();
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "{\"ok\":%s}", ok ? "true" : "false");
        } else if (mg_match(hm->uri, mg_str("/api/automations/delete"), nullptr)) {
            char id[64] = {};
            mg_http_get_var(&hm->body, "id", id, sizeof(id));
            bool ok = g_automations.delete_rule(id);
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "{\"ok\":%s}", ok ? "true" : "false");
        } else if (mg_match(hm->uri, mg_str("/api/automations/run"), nullptr)) {
            char id[64] = {}, bidx[16] = "0";
            mg_http_get_var(&hm->body, "id", id, sizeof(id));
            mg_http_get_var(&hm->body, "branch", bidx, sizeof(bidx));
            bool ok = g_automations.run_manual(id, std::atoi(bidx), execute_automation_action);
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "{\"ok\":%s}", ok ? "true" : "false");
        } else if (mg_match(hm->uri, mg_str("/api/settings"), nullptr)) {
            std::string body = g_config.to_json();
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", body.c_str());
        } else if (mg_match(hm->uri, mg_str("/api/settings/language"), nullptr)) {
            char lang[16] = {};
            mg_http_get_var(&hm->body, "language", lang, sizeof(lang));
            std::string l(lang);
            if (l == "hu" || l == "en") {
                g_config.language = l;
                g_config.save();
                mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                              "{\"ok\":true,\"language\":\"%s\"}", g_config.language.c_str());
            } else {
                mg_http_reply(c, 400, "Content-Type: application/json\r\n", "{\"ok\":false}");
            }
        } else if (mg_match(hm->uri, mg_str("/api/settings/general"), nullptr)) {
            char name[64] = {}, poll[16] = {}, tz[96] = {}, lang[16] = {};
            mg_http_get_var(&hm->body, "home_name", name, sizeof(name));
            mg_http_get_var(&hm->body, "poll_ms", poll, sizeof(poll));
            mg_http_get_var(&hm->body, "timezone", tz, sizeof(tz));
            mg_http_get_var(&hm->body, "language", lang, sizeof(lang));
            if (name[0]) g_config.home_name = name;
            if (poll[0]) {
                int ms = std::atoi(poll);
                if (ms >= 500 && ms <= 60000) g_config.poll_ms = ms;
            }
            if (tz[0]) {
                g_config.timezone = tz;
                g_config.apply_timezone();
            }
            if (lang[0] && (std::string(lang) == "hu" || std::string(lang) == "en")) {
                g_config.language = lang;
            }
            g_config.save();
            evaluate_time_rules();
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", g_config.to_json().c_str());
        } else if (mg_match(hm->uri, mg_str("/api/settings/account"), nullptr)) {
            char user[64] = {}, pass[128] = {}, enabled[16] = {};
            mg_http_get_var(&hm->body, "username", user, sizeof(user));
            mg_http_get_var(&hm->body, "password", pass, sizeof(pass));
            mg_http_get_var(&hm->body, "auth_enabled", enabled, sizeof(enabled));
            if (user[0]) g_config.username = user;
            if (pass[0]) g_config.set_password(pass);
            if (enabled[0]) g_config.auth_enabled = (std::string(enabled) == "1" || std::string(enabled) == "true");
            g_config.save();
            std::string tok = g_config.auth_enabled ? g_config.issue_token() : "";
            mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                          "{\"ok\":true,\"token\":\"%s\"}", tok.c_str());
        } else if (mg_match(hm->uri, mg_str("/api/settings/mqtt"), nullptr)) {
            char enabled[16] = {}, port[16] = {}, user[64] = {}, pass[128] = {};
            mg_http_get_var(&hm->body, "mqtt_enabled", enabled, sizeof(enabled));
            mg_http_get_var(&hm->body, "mqtt_port", port, sizeof(port));
            mg_http_get_var(&hm->body, "mqtt_user", user, sizeof(user));
            mg_http_get_var(&hm->body, "mqtt_pass", pass, sizeof(pass));
            if (enabled[0]) g_config.mqtt_enabled = (std::string(enabled) == "1" || std::string(enabled) == "true");
            if (port[0]) {
                int p = std::atoi(port);
                if (p >= 1024 && p <= 65535) g_config.mqtt_port = p;
            }
            g_config.mqtt_user = user;
            if (pass[0]) g_config.mqtt_pass = pass;
            g_config.save();
            apply_mqtt_config(c->mgr);
            mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                          "{\"ok\":true,\"running\":%s}", g_mqtt.is_running() ? "true" : "false");
        } else if (mg_match(hm->uri, mg_str("/api/mqtt/log"), nullptr)) {
            std::string body = g_mqtt.log_json();
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", body.c_str());
        } else if (mg_match(hm->uri, mg_str("/api/mqtt/publish"), nullptr)) {
            char topic[256] = {}, payload[512] = {}, retain[8] = {};
            mg_http_get_var(&hm->body, "topic", topic, sizeof(topic));
            mg_http_get_var(&hm->body, "payload", payload, sizeof(payload));
            mg_http_get_var(&hm->body, "retain", retain, sizeof(retain));
            if (topic[0]) {
                bool r = (std::string(retain) == "1" || std::string(retain) == "true");
                g_mqtt.publish(topic, payload, r);
                g_engine.on_mqtt_message(topic, payload);
                mg_http_reply(c, 200, "Content-Type: application/json\r\n", "{\"ok\":true}");
            } else {
                mg_http_reply(c, 400, "Content-Type: application/json\r\n", "{\"ok\":false}");
            }
        } else if (mg_match(hm->uri, mg_str("/api/settings/backup_paths"), nullptr)) {
            char sd[256] = {}, usb[256] = {};
            mg_http_get_var(&hm->body, "sd_path", sd, sizeof(sd));
            mg_http_get_var(&hm->body, "usb_path", usb, sizeof(usb));
            if (sd[0])  g_config.backup_sd_path = sd;
            if (usb[0]) g_config.backup_usb_path = usb;
            g_config.save();
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "{\"ok\":true}");
        } else if (mg_match(hm->uri, mg_str("/api/backup/list"), nullptr)) {
            char target[16] = "local";
            mg_http_get_var(&hm->query, "target", target, sizeof(target));
            std::string body = BackupManager::list_json(g_config, target);
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", body.c_str());
        } else if (mg_match(hm->uri, mg_str("/api/backup/create"), nullptr)) {
            char target[16] = "local";
            mg_http_get_var(&hm->body, "target", target, sizeof(target));
            std::string file, err;
            if (BackupManager::create_backup(g_config, target, file, err)) {
                mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                              "{\"ok\":true,\"file\":\"%s\"}", Engine::json_escape(file).c_str());
            } else {
                mg_http_reply(c, 500, "Content-Type: application/json\r\n",
                              "{\"ok\":false,\"error\":\"%s\"}", Engine::json_escape(err).c_str());
            }
        } else if (mg_match(hm->uri, mg_str("/api/backup/restore"), nullptr)) {
            char target[16] = "local", file[128] = {};
            mg_http_get_var(&hm->body, "target", target, sizeof(target));
            mg_http_get_var(&hm->body, "file", file, sizeof(file));
            std::string err;
            if (BackupManager::restore_backup(g_config, target, file, err)) {
                g_config.load();
                g_updater.set_config(g_config.core_repo_url, g_config.core_auto_update, g_config.webui_auto_update);
                g_automations.load();
                apply_mqtt_config(c->mgr);
                g_engine.reload();
                evaluate_time_rules();
                mg_http_reply(c, 200, "Content-Type: application/json\r\n", "{\"ok\":true}");
            } else {
                mg_http_reply(c, 500, "Content-Type: application/json\r\n",
                              "{\"ok\":false,\"error\":\"%s\"}", Engine::json_escape(err).c_str());
            }
        } else if (mg_match(hm->uri, mg_str("/api/backup/delete"), nullptr)) {
            char target[16] = "local", file[128] = {};
            mg_http_get_var(&hm->body, "target", target, sizeof(target));
            mg_http_get_var(&hm->body, "file", file, sizeof(file));
            bool ok = BackupManager::delete_backup(g_config, target, file);
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "{\"ok\":%s}", ok ? "true" : "false");
        } else if (mg_match(hm->uri, mg_str("/api/plugins"), nullptr)) {
            std::string body = g_engine.plugins_json(g_config.mqtt_enabled, g_mqtt.is_running(),
                                                     g_mqtt.port(), g_mqtt.client_count());
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", body.c_str());
        } else if (mg_match(hm->uri, mg_str("/api/updates/status"), nullptr)) {
            std::string body = "{\"core\":" + g_updater.core_status_json() +
                               ",\"webui\":" + g_updater.webui_status_json() +
                               ",\"plugins\":{\"checking\":" + std::string(g_repo_check_running ? "true" : "false") +
                               ",\"repo_url\":\"" + Engine::json_escape(g_config.plugin_repo_url) + "\""
                               ",\"updates_available\":" + std::to_string(g_engine.plugin_updates_count()) +
                               ",\"repo\":" + g_engine.repo_status_json() + "}}";
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", body.c_str());
        } else if (mg_match(hm->uri, mg_str("/api/updates/check_all"), nullptr)) {
            g_updater.set_config(g_config.core_repo_url, g_config.core_auto_update, g_config.webui_auto_update);
            bool core_started = g_updater.check_now(c->mgr, false);
            bool plug_started = trigger_repo_check(c->mgr, 0);
            mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                          "{\"ok\":true,\"core_started\":%s,\"plugins_started\":%s}",
                          core_started ? "true" : "false",
                          plug_started ? "true" : "false");
        } else if (mg_match(hm->uri, mg_str("/api/updates/config"), nullptr) ||
                   mg_match(hm->uri, mg_str("/api/updates/core/config"), nullptr)) {
            std::string curl = clean_line_val(get_body_var_str(hm->body, "core_repo_url"));
            std::string caut = clean_line_val(get_body_var_str(hm->body, "core_auto_update"));
            std::string waut = clean_line_val(get_body_var_str(hm->body, "webui_auto_update"));
            g_config.core_repo_url = curl;
            if (!caut.empty()) g_config.core_auto_update = (caut == "1" || caut == "true");
            if (!waut.empty()) g_config.webui_auto_update = (waut == "1" || waut == "true");
            g_config.save();
            g_updater.set_config(g_config.core_repo_url, g_config.core_auto_update, g_config.webui_auto_update);
            mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                          "{\"ok\":true,\"core\":%s,\"webui\":%s}",
                          g_updater.core_status_json().c_str(),
                          g_updater.webui_status_json().c_str());
        } else if (mg_match(hm->uri, mg_str("/api/updates/core/install"), nullptr)) {
            std::string err;
            bool ok = g_updater.start_core_install(c->mgr, err);
            mg_http_reply(c, ok ? 200 : 400, "Content-Type: application/json\r\n",
                          "{\"ok\":%s,\"error\":\"%s\",\"core\":%s}",
                          ok ? "true" : "false",
                          Engine::json_escape(err).c_str(),
                          g_updater.core_status_json().c_str());
        } else if (mg_match(hm->uri, mg_str("/api/updates/core/rollback"), nullptr)) {
            std::string err;
            bool ok = g_updater.rollback_core(err);
            mg_http_reply(c, ok ? 200 : 400, "Content-Type: application/json\r\n",
                          "{\"ok\":%s,\"error\":\"%s\",\"core\":%s}",
                          ok ? "true" : "false",
                          Engine::json_escape(err).c_str(),
                          g_updater.core_status_json().c_str());
        } else if (mg_match(hm->uri, mg_str("/api/updates/webui/install"), nullptr)) {
            std::string err;
            bool ok = g_updater.start_webui_install(c->mgr, err);
            mg_http_reply(c, ok ? 200 : 400, "Content-Type: application/json\r\n",
                          "{\"ok\":%s,\"error\":\"%s\",\"webui\":%s}",
                          ok ? "true" : "false",
                          Engine::json_escape(err).c_str(),
                          g_updater.webui_status_json().c_str());
        } else if (mg_match(hm->uri, mg_str("/api/updates/webui/rollback"), nullptr)) {
            std::string err;
            bool ok = g_updater.rollback_webui(err);
            mg_http_reply(c, ok ? 200 : 400, "Content-Type: application/json\r\n",
                          "{\"ok\":%s,\"error\":\"%s\",\"webui\":%s}",
                          ok ? "true" : "false",
                          Engine::json_escape(err).c_str(),
                          g_updater.webui_status_json().c_str());
        } else if (mg_match(hm->uri, mg_str("/api/plugins/catalog"), nullptr)) {
            std::string body = g_engine.catalog_json(g_config.plugin_repo_url, g_config.external_plugin_repos);
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", body.c_str());
        } else if (mg_match(hm->uri, mg_str("/api/plugins/external_repos/add"), nullptr)) {
            std::string rurl = clean_line_val(get_body_var_str(hm->body, "url"));
            if (rurl.empty()) {
                char qbuf[512] = {};
                mg_http_get_var(&hm->query, "url", qbuf, sizeof(qbuf));
                rurl = clean_line_val(qbuf);
            }
            if (rurl.rfind("http://", 0) != 0 && rurl.rfind("https://", 0) != 0) {
                mg_http_reply(c, 400, "Content-Type: application/json\r\n",
                              "{\"ok\":false,\"error\":\"Csak http:// vagy https:// registry.json URL adhato meg.\"}");
                return;
            }
            if (g_config.external_plugin_repos.size() >= 8) {
                mg_http_reply(c, 400, "Content-Type: application/json\r\n",
                              "{\"ok\":false,\"error\":\"Maximum 8 kulso repo adhato hozza.\"}");
                return;
            }
            if (std::find(g_config.external_plugin_repos.begin(), g_config.external_plugin_repos.end(), rurl) ==
                g_config.external_plugin_repos.end()) {
                g_config.external_plugin_repos.push_back(rurl);
                g_config.save();
            }
            if (!trigger_repo_check(c->mgr, c->id)) {
                std::string cat = g_engine.catalog_json(g_config.plugin_repo_url, g_config.external_plugin_repos);
                mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                              "{\"ok\":true,\"repo\":%s,\"catalog\":%s}",
                              g_engine.repo_status_json().c_str(), cat.c_str());
            }
            return;
        } else if (mg_match(hm->uri, mg_str("/api/plugins/external_repos/remove"), nullptr)) {
            std::string rurl = clean_line_val(get_body_var_str(hm->body, "url"));
            if (rurl.empty()) {
                char qbuf[512] = {};
                mg_http_get_var(&hm->query, "url", qbuf, sizeof(qbuf));
                rurl = clean_line_val(qbuf);
            }
            auto& v = g_config.external_plugin_repos;
            v.erase(std::remove(v.begin(), v.end(), rurl), v.end());
            g_config.save();
            if (v.empty()) {
                g_engine.clear_external_catalog();
                g_engine.set_ext_repo_check_status("Nincs külső repó megadva");
                std::string cat = g_engine.catalog_json(g_config.plugin_repo_url, g_config.external_plugin_repos);
                mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                              "{\"ok\":true,\"repo\":%s,\"catalog\":%s}",
                              g_engine.repo_status_json().c_str(), cat.c_str());
                return;
            }
            if (!trigger_repo_check(c->mgr, c->id)) {
                std::string cat = g_engine.catalog_json(g_config.plugin_repo_url, g_config.external_plugin_repos);
                mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                              "{\"ok\":true,\"repo\":%s,\"catalog\":%s}",
                              g_engine.repo_status_json().c_str(), cat.c_str());
            }
            return;
        } else if (mg_match(hm->uri, mg_str("/api/plugins/repo"), nullptr)) {
            std::string body = "{\"repo_url\":\"" + Engine::json_escape(g_config.plugin_repo_url) + "\""
                               ",\"check_interval_h\":6,\"repo\":" + g_engine.repo_status_json() + "}";
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s", body.c_str());
        } else if (mg_match(hm->uri, mg_str("/api/plugins/repo/save"), nullptr)) {
            std::string rurl = clean_line_val(get_body_var_str(hm->body, "repo_url"));
            g_config.plugin_repo_url = rurl.empty() ? AppConfig::OFFICIAL_PLUGIN_REPO_URL : rurl;
            g_config.save();
            if (!trigger_repo_check(c->mgr, c->id)) {
                mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                              "{\"ok\":true,\"repo\":%s}", g_engine.repo_status_json().c_str());
            }
            return;
        } else if (mg_match(hm->uri, mg_str("/api/plugins/check_updates"), nullptr)) {
            if (!trigger_repo_check(c->mgr, c->id)) {
                mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                              "{\"ok\":false,\"repo\":%s}", g_engine.repo_status_json().c_str());
            }
            return;
        } else if (mg_match(hm->uri, mg_str("/api/plugins/update"), nullptr)) {
            char id[64] = {}, url[512] = {};
            mg_http_get_var(&hm->body, "id", id, sizeof(id));
            mg_http_get_var(&hm->body, "url", url, sizeof(url));
            if (!id[0]) mg_http_get_var(&hm->query, "id", id, sizeof(id));
            if (!url[0]) mg_http_get_var(&hm->query, "url", url, sizeof(url));
            std::string pid(id);
            std::string target_url = url[0] ? std::string(url) : g_engine.plugin_update_url(pid);
            if (!pid.empty() && pid != "mqtt_broker" && !target_url.empty()) {
                auto* job = new DownloadJob{pid, target_url, c->id, mg_millis(), false};
                if (!mg_http_connect(c->mgr, target_url.c_str(), dl_handler, job)) {
                    delete job;
                    mg_http_reply(c, 502, "Content-Type: application/json\r\n",
                                  "{\"ok\":false,\"error\":\"Nem indithato a letoltes.\"}");
                }
            } else {
                mg_http_reply(c, 400, "Content-Type: application/json\r\n",
                              "{\"ok\":false,\"error\":\"Nincs elerheto frissitesi URL ehhez a pluginhoz.\"}");
            }
        } else if (mg_match(hm->uri, mg_str("/api/plugins/toggle"), nullptr)) {
            char id[64] = {};
            mg_http_get_var(&hm->body, "id", id, sizeof(id));
            if (!id[0]) mg_http_get_var(&hm->query, "id", id, sizeof(id));
            if (std::string(id) == "mqtt_broker") {
                g_config.mqtt_enabled = !g_config.mqtt_enabled;
                g_config.save();
                apply_mqtt_config(c->mgr);
                mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                              "{\"ok\":true,\"enabled\":%s}", g_config.mqtt_enabled ? "true" : "false");
            } else if (id[0]) {
                bool ok = g_engine.toggle_plugin(id);
                mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                              "{\"ok\":%s,\"enabled\":%s}", ok ? "true" : "false",
                              g_engine.is_plugin_active(id) ? "true" : "false");
            } else {
                mg_http_reply(c, 400, "Content-Type: application/json\r\n", "{\"ok\":false}");
            }
        } else if (mg_match(hm->uri, mg_str("/api/plugins/install"), nullptr)) {
            char id[64] = {}, url[512] = {};
            mg_http_get_var(&hm->body, "id", id, sizeof(id));
            mg_http_get_var(&hm->body, "url", url, sizeof(url));
            if (!id[0]) mg_http_get_var(&hm->query, "id", id, sizeof(id));
            if (!url[0]) mg_http_get_var(&hm->query, "url", url, sizeof(url));
            std::string pid(id);
            std::string target_url = url[0] ? std::string(url) : g_engine.plugin_update_url(pid);
            bool valid_url = (target_url.rfind("http://", 0) == 0 || target_url.rfind("https://", 0) == 0);
            if (Engine::is_valid_plugin_id(pid) && valid_url) {
                auto* job = new DownloadJob{pid, target_url, c->id, mg_millis(), false};
                if (!mg_http_connect(c->mgr, target_url.c_str(), dl_handler, job)) {
                    delete job;
                    mg_http_reply(c, 502, "Content-Type: application/json\r\n",
                                  "{\"ok\":false,\"error\":\"Nem indithato a letoltes.\"}");
                }
            } else {
                mg_http_reply(c, 400, "Content-Type: application/json\r\n",
                              "{\"ok\":false,\"error\":\"Ervenytelen plugin azonosito vagy URL.\"}");
            }
        } else if (mg_match(hm->uri, mg_str("/api/plugins/delete"), nullptr)) {
            char id[64] = {};
            mg_http_get_var(&hm->query, "id", id, sizeof(id));
            if (!id[0]) mg_http_get_var(&hm->body, "id", id, sizeof(id));
            if (id[0] && std::string(id) != "mqtt_broker") {
                g_engine.delete_plugin(id);
                mg_http_reply(c, 200, "Content-Type: application/json\r\n", "{\"ok\":true}");
            } else {
                mg_http_reply(c, 403, "Content-Type: application/json\r\n",
                              "{\"ok\":false,\"error\":\"builtin_protected\"}");
            }
        } else if (mg_match(hm->uri, mg_str("/api/system/gc"), nullptr)) {
            g_engine.force_gc();
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "{\"ok\":true}");
        } else if (mg_match(hm->uri, mg_str("/api/system/reload"), nullptr)) {
            g_engine.reload();
            evaluate_time_rules();
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "{\"ok\":true}");
        } else if (mg_match(hm->uri, mg_str("/api/command"), nullptr)) {
            char eid[128] = {}, cmd[64] = {}, val[256] = {};
            mg_http_get_var(&hm->body, "entity_id", eid, sizeof(eid));
            mg_http_get_var(&hm->body, "cmd", cmd, sizeof(cmd));
            mg_http_get_var(&hm->body, "value", val, sizeof(val));
            bool ok = g_engine.command_entity(eid, cmd, val);
            mg_http_reply(c, ok ? 200 : 400, "Content-Type: application/json\r\n",
                          "{\"ok\":%s}", ok ? "true" : "false");
        } else if (mg_match(hm->uri, mg_str("/api/toggle/#"), nullptr)) {
            std::string entity(hm->uri.buf + 12, hm->uri.len - 12);
            std::string next = g_engine.toggle_entity(entity);
            mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                          "{\"entity\":\"%s\",\"state\":\"%s\"}", entity.c_str(), next.c_str());
        } else {
            mg_http_reply(c, 404, "Content-Type: application/json\r\n", "{\"error\":\"not_found\"}");
        }
        return;
    }

    // Statikus Dashboard fajlok kozvetlenul lemezrol (0 bajt RAM!)
    struct mg_http_serve_opts opts = {};
    opts.root_dir = "web";
    mg_http_serve_dir(c, hm, &opts);
}

int main(int argc, char** argv) {
    (void)argc;
    g_config.load();
    g_updater.init(argv && argv[0] ? argv[0] : "./wii-home");
    g_updater.set_config(g_config.core_repo_url, g_config.core_auto_update, g_config.webui_auto_update);
    g_automations.load();
    sysinfo_init();

    struct mg_mgr mgr;
    mg_mgr_init(&mgr);
    g_mgr = &mgr;

    g_engine.set_mqtt_publisher([](const std::string& topic, const std::string& payload, bool retain) {
        g_mqtt.publish(topic, payload, retain);
    });
    g_engine.set_state_change_callback([](const std::string& entity_id, const std::string& /*new_state*/) {
        auto lookup = [](const std::string& eid) -> std::string {
            return g_engine.get_entity_state(eid);
        };
        g_automations.evaluate(entity_id, lookup, execute_automation_action);
    });
    g_engine.set_http_requester(start_lua_http_request);
    g_mqtt.set_callback([](const std::string& topic, const std::string& payload) {
        g_engine.on_mqtt_message(topic, payload);
    });

    g_engine.reload();

    mg_http_listen(&mgr, "http://0.0.0.0:8080", http_handler, nullptr);
    apply_mqtt_config(&mgr);

    std::string last_minute = current_hhmm();
    evaluate_time_rules();

    std::cout << g_config.home_name << " Core v" << CoreUpdater::CORE_VERSION << " | WebUI v" << g_updater.webui_version() << " fut: http://0.0.0.0:8080 (ido: " << last_minute << ")\n";

    std::time_t last_sec = std::time(nullptr);
    // Elso Core + Plugin frissites ellenorzes inditas utan 15 mp-cel, majd 6 orankent (21600 mp)
    std::time_t next_update_check = last_sec + 15;
    bool do_restart = false;

    for (;;) {
        mg_mgr_poll(&mgr, 100);

        if (g_updater.should_restart_now()) {
            do_restart = true;
            break;
        }

        std::time_t now = std::time(nullptr);
        if (now != last_sec) {
            last_sec = now;
            g_engine.on_tick(static_cast<long>(now));
            if (now >= next_update_check) {
                next_update_check = now + 21600; // 6 ora
                g_updater.set_config(g_config.core_repo_url, g_config.core_auto_update, g_config.webui_auto_update);
                g_updater.check_now(&mgr, true);
                trigger_repo_check(&mgr, 0);
            }
            std::string hm = current_hhmm();
            if (hm != last_minute) {
                last_minute = hm;
                evaluate_time_rules();
            }
        }
    }

    g_mqtt.stop();
    mg_mgr_free(&mgr);
    g_mgr = nullptr;

    if (do_restart && !g_updater.self_exe().empty()) {
        std::cout << "[CORE UPDATER] Folyamat ujrainditasa (execv): " << g_updater.self_exe() << "\n" << std::flush;
        ::execv(g_updater.self_exe().c_str(), argv);
        std::cerr << "[CORE UPDATER HIBA] execv sikertelen!\n";
    }
    return 0;
}
