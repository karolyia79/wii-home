#include "ca_bundle.hpp"
#include "updater.hpp"
#include "engine.hpp"
#include "mongoose.h"
#include "sysinfo.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {

// Zero-dependency FIPS 180-4 SHA-256 (endian-safe, static PPC32 & x86_64)
class Sha256 {
public:
    Sha256() { reset(); }

    void reset() {
        m_state[0] = 0x6a09e667; m_state[1] = 0xbb67ae85;
        m_state[2] = 0x3c6ef372; m_state[3] = 0xa54ff53a;
        m_state[4] = 0x510e527f; m_state[5] = 0x9b05688c;
        m_state[6] = 0x1f83d9ab; m_state[7] = 0x5be0cd19;
        m_bitlen = 0;
        m_datalen = 0;
    }

    void update(const uint8_t* data, size_t len) {
        for (size_t i = 0; i < len; ++i) {
            m_data[m_datalen++] = data[i];
            if (m_datalen == 64) {
                transform();
                m_bitlen += 512;
                m_datalen = 0;
            }
        }
    }

    std::string final_hex() {
        uint32_t i = m_datalen;
        if (m_datalen < 56) {
            m_data[i++] = 0x80;
            while (i < 56) m_data[i++] = 0x00;
        } else {
            m_data[i++] = 0x80;
            while (i < 64) m_data[i++] = 0x00;
            transform();
            std::memset(m_data, 0, 56);
        }
        m_bitlen += static_cast<uint64_t>(m_datalen) * 8ULL;
        for (int j = 0; j < 8; ++j) {
            m_data[63 - j] = static_cast<uint8_t>((m_bitlen >> (j * 8)) & 0xFF);
        }
        transform();

        char hex[65];
        for (int j = 0; j < 8; ++j) {
            snprintf(hex + j * 8, 9, "%08x", m_state[j]);
        }
        hex[64] = '\0';
        return std::string(hex);
    }

private:
    static inline uint32_t rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

    void transform() {
        static const uint32_t k[64] = {
            0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
            0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
            0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
            0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
            0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
            0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
            0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
            0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
        };
        uint32_t m[64];
        for (int i = 0; i < 16; ++i) {
            m[i] = (static_cast<uint32_t>(m_data[i * 4]) << 24) |
                   (static_cast<uint32_t>(m_data[i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(m_data[i * 4 + 2]) << 8) |
                   (static_cast<uint32_t>(m_data[i * 4 + 3]));
        }
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr(m[i - 15], 7) ^ rotr(m[i - 15], 18) ^ (m[i - 15] >> 3);
            uint32_t s1 = rotr(m[i - 2], 17) ^ rotr(m[i - 2], 19) ^ (m[i - 2] >> 10);
            m[i] = m[i - 16] + s0 + m[i - 7] + s1;
        }
        uint32_t a = m_state[0], b = m_state[1], c = m_state[2], d = m_state[3];
        uint32_t e = m_state[4], f = m_state[5], g = m_state[6], h = m_state[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t t1 = h + S1 + ch + k[i] + m[i];
            uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + maj;
            h = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        m_state[0] += a; m_state[1] += b; m_state[2] += c; m_state[3] += d;
        m_state[4] += e; m_state[5] += f; m_state[6] += g; m_state[7] += h;
    }

    uint8_t  m_data[64];
    uint32_t m_datalen = 0;
    uint64_t m_bitlen = 0;
    uint32_t m_state[8];
};

std::string trim_ws(const std::string& s) {
    size_t l = 0, r = s.size();
    while (l < r && std::isspace(static_cast<unsigned char>(s[l]))) ++l;
    while (r > l && std::isspace(static_cast<unsigned char>(s[r - 1]))) --r;
    return s.substr(l, r - l);
}

std::string lower_copy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string extract_json_object(const std::string& json, const char* key) {
    std::string needle = std::string("\"") + key + "\"";
    auto pos = json.find(needle);
    if (pos == std::string::npos) return "";
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return "";
    ++pos;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    if (pos >= json.size() || json[pos] != '{') return "";

    size_t start = pos;
    int depth = 0;
    bool in_str = false;
    for (size_t i = start; i < json.size(); ++i) {
        char c = json[i];
        if (in_str) {
            if (c == '\\' && i + 1 < json.size()) { ++i; continue; }
            if (c == '"') in_str = false;
        } else {
            if (c == '"') in_str = true;
            else if (c == '{') ++depth;
            else if (c == '}') {
                --depth;
                if (depth == 0) return json.substr(start, i - start + 1);
            }
        }
    }
    return "";
}

std::string find_json_str(const std::string& obj, const char* key) {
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
        if (obj[pos] == '\\' && pos + 1 < obj.size()) {
            char nxt = obj[++pos];
            if (nxt == 'n') out.push_back('\n');
            else if (nxt == 'r') out.push_back('\r');
            else out.push_back(nxt);
            ++pos;
        } else {
            out.push_back(obj[pos++]);
        }
    }
    return out;
}

std::string extract_header_ci(const std::string& hdrs, const char* name) {
    std::string want = lower_copy(name) + ":";
    std::istringstream iss(hdrs);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string low = lower_copy(line);
        if (low.rfind(want, 0) == 0) {
            return trim_ws(line.substr(want.size()));
        }
    }
    return "";
}

} // namespace

const char* CoreUpdater::arch_name() {
#if defined(__powerpc__) || defined(__PPC__) || defined(__ppc__)
    return "ppc";
#elif defined(__x86_64__) || defined(_M_X64)
    return "x86_64";
#elif defined(__aarch64__)
    return "arm64";
#elif defined(__arm__)
    return "arm";
#else
    return "unknown";
#endif
}

std::string CoreUpdater::now_str() {
    std::time_t now = std::time(nullptr);
    char ts[32] = "";
    if (std::tm* tm_now = std::localtime(&now)) {
        std::strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", tm_now);
    }
    return std::string(ts);
}

std::string CoreUpdater::format_host_header(const std::string& url) {
    struct mg_str host = mg_url_host(url.c_str());
    uint16_t port = mg_url_port(url.c_str());
    bool ssl = mg_url_is_ssl(url.c_str());
    std::string h(host.buf, host.len);
    if ((ssl && port != 443) || (!ssl && port != 80)) {
        h += ":" + std::to_string(port);
    }
    return h;
}

void CoreUpdater::init(const char* argv0) {
    char buf[1024] = {};
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) {
        buf[n] = '\0';
        m_self_exe = std::string(buf);
    } else if (argv0 && argv0[0]) {
        std::error_code ec;
        m_self_exe = fs::weakly_canonical(argv0, ec).string();
    }
}

void CoreUpdater::set_config(const std::string& repo_url, bool core_auto_update, bool webui_auto_update) {
    m_repo_url = trim_ws(repo_url);
    m_core_auto_update = core_auto_update;
    m_webui_auto_update = webui_auto_update;
}

std::string CoreUpdater::webui_version() const {
    std::ifstream in(WEBUI_VER_FILE);
    if (!in.is_open()) return CORE_VERSION;
    std::string line;
    if (std::getline(in, line)) {
        line = trim_ws(line);
        if (!line.empty()) return line;
    }
    return CORE_VERSION;
}

bool CoreUpdater::has_core_backup() const {
    if (m_self_exe.empty()) return false;
    std::error_code ec;
    return fs::exists(m_self_exe + ".bak", ec);
}

bool CoreUpdater::has_webui_backup() const {
    std::error_code ec;
    return fs::exists("updates/web.bak/index.html", ec);
}

bool CoreUpdater::should_restart_now() const {
    return m_restart_requested && mg_millis() >= m_restart_at_ms;
}

std::string CoreUpdater::sha256_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return "";
    Sha256 ctx;
    uint8_t buf[4096];
    while (in.good()) {
        in.read(reinterpret_cast<char*>(buf), sizeof(buf));
        std::streamsize got = in.gcount();
        if (got > 0) ctx.update(buf, static_cast<size_t>(got));
    }
    return ctx.final_hex();
}

bool CoreUpdater::is_elf_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    char magic[4] = {};
    if (!in.read(magic, 4)) return false;
    return magic[0] == 0x7f && magic[1] == 'E' && magic[2] == 'L' && magic[3] == 'F';
}

bool CoreUpdater::is_gzip_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    unsigned char magic[2] = {};
    if (!in.read(reinterpret_cast<char*>(magic), 2)) return false;
    return magic[0] == 0x1f && magic[1] == 0x8b;
}

bool CoreUpdater::parse_manifest_json(const std::string& body,
                                      std::string& core_ver_out,
                                      std::string& core_notes_out,
                                      std::string& core_url_out,
                                      std::string& core_sha_out,
                                      std::string& webui_ver_out,
                                      std::string& webui_notes_out,
                                      std::string& webui_url_out,
                                      std::string& webui_sha_out,
                                      const char* arch_override) {
    core_ver_out.clear(); core_notes_out.clear(); core_url_out.clear(); core_sha_out.clear();
    webui_ver_out.clear(); webui_notes_out.clear(); webui_url_out.clear(); webui_sha_out.clear();

    std::string arch = arch_override ? std::string(arch_override) : std::string(arch_name());
    std::string url_key = "url_" + arch;
    std::string sha_key = "sha256_" + arch;

    std::string core_obj  = extract_json_object(body, "core");
    std::string webui_obj = extract_json_object(body, "webui");

    if (!core_obj.empty() || !webui_obj.empty()) {
        if (!core_obj.empty()) {
            core_ver_out   = find_json_str(core_obj, "version");
            core_notes_out = find_json_str(core_obj, "notes");
            core_url_out   = find_json_str(core_obj, url_key.c_str());
            core_sha_out   = find_json_str(core_obj, sha_key.c_str());
            if (core_url_out.empty()) {
                core_url_out = find_json_str(core_obj, "url");
                core_sha_out = find_json_str(core_obj, "sha256");
            }
        }
        if (!webui_obj.empty()) {
            webui_ver_out   = find_json_str(webui_obj, "version");
            webui_notes_out = find_json_str(webui_obj, "notes");
            webui_url_out   = find_json_str(webui_obj, "url");
            webui_sha_out   = find_json_str(webui_obj, "sha256");
        }
        return !core_ver_out.empty() || !webui_ver_out.empty();
    }

    // Visszafele kompatibilitas a lapos release.json-nel
    core_ver_out   = find_json_str(body, "version");
    core_notes_out = find_json_str(body, "notes");
    core_url_out   = find_json_str(body, url_key.c_str());
    core_sha_out   = find_json_str(body, sha_key.c_str());
    if (core_url_out.empty()) {
        core_url_out = find_json_str(body, "url");
        core_sha_out = find_json_str(body, "sha256");
    }
    return !core_ver_out.empty();
}

bool CoreUpdater::check_now(struct mg_mgr* mgr, bool allow_auto_install) {
    if (!mgr || is_busy()) return false;
    if (m_repo_url.empty() || (m_repo_url.rfind("http://", 0) != 0 && m_repo_url.rfind("https://", 0) != 0)) {
        m_last_check = now_str();
        m_core_state = "idle";
        m_webui_state = "idle";
        m_core_status = "Nincs érvényes release.json URL megadva";
        m_webui_status = "Nincs érvényes release.json URL megadva";
        return false;
    }
    MemStats m = sysinfo_mem();
    if (m.avail_pct < 5.0) {
        m_last_check = now_str();
        m_core_state = "error";
        m_webui_state = "error";
        m_core_status = "Kihagyva (5% alatti szabad RAM)";
        m_webui_status = "Kihagyva (5% alatti szabad RAM)";
        return false;
    }

    auto* job = new CheckJob{this, m_repo_url, allow_auto_install, 0, mg_millis(), false};
    struct mg_connection* conn = mg_http_connect(mgr, m_repo_url.c_str(), check_ev_handler, job);
    if (!conn) {
        delete job;
        m_last_check = now_str();
        m_core_state = "error";
        m_webui_state = "error";
        m_core_status = "Nem indítható a repó kapcsolat";
        m_webui_status = "Nem indítható a repó kapcsolat";
        return false;
    }
    m_checking = true;
    m_core_state = "checking";
    m_webui_state = "checking";
    m_core_status = "Core frissítés ellenőrzése...";
    m_webui_status = "WebUI frissítés ellenőrzése...";
    return true;
}

void CoreUpdater::check_ev_handler(struct mg_connection* c, int ev, void* ev_data) {
    auto* job = static_cast<CheckJob*>(c->fn_data);
    if (!job || !job->self) return;
    CoreUpdater* self = job->self;

    auto set_both_status = [&](const std::string& st, const std::string& msg) {
        self->m_core_state = st;
        self->m_webui_state = st;
        self->m_core_status = msg;
        self->m_webui_status = msg;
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
                          "User-Agent: Wii-Home/" + std::string(CORE_VERSION) + "\r\n"
                          "Accept: application/json\r\n"
                          "Accept-Encoding: identity\r\n"
                          "Connection: close\r\n\r\n";
        mg_send(c, req.data(), req.size());
    } else if (ev == MG_EV_READ) {
        if (c->recv.len > 65536) {
            job->finished = true;
            self->m_checking = false;
            self->m_last_check = now_str();
            set_both_status("error", "Hiba: túl nagy release.json (>64 KB)");
            c->is_closing = 1;
        }
    } else if (ev == MG_EV_POLL) {
        if (mg_millis() - job->start_ms > 10000) {
            job->finished = true;
            self->m_checking = false;
            self->m_last_check = now_str();
            set_both_status("error", "Időtúllépés (a repó nem válaszolt 10 mp alatt)");
            c->is_closing = 1;
        }
    } else if (ev == MG_EV_HTTP_MSG) {
        auto* hm = static_cast<struct mg_http_message*>(ev_data);
        int status = mg_http_status(hm);
        if ((status == 301 || status == 302 || status == 303 || status == 307 || status == 308) && job->redirects < 4) {
            struct mg_str* loc = mg_http_get_header(hm, "Location");
            if (loc && loc->len > 0) {
                std::string next_url(loc->buf, loc->len);
                auto* next_job = new CheckJob{self, next_url, job->allow_auto_install, job->redirects + 1, mg_millis(), false};
                if (mg_http_connect(c->mgr, next_url.c_str(), check_ev_handler, next_job)) {
                    job->finished = true;
                    c->is_closing = 1;
                    return;
                }
                delete next_job;
            }
        }

        job->finished = true;
        self->m_checking = false;
        self->m_last_check = now_str();
        if (status == 200 && hm->body.len > 0) {
            std::string body(hm->body.buf, std::min<size_t>(hm->body.len, 65536));
            self->on_manifest_received(c->mgr, body, job->allow_auto_install);
        } else {
            set_both_status("idle", "A repó még nem elérhető (HTTP " + std::to_string(status) + ")");
        }
        c->is_closing = 1;
    } else if (ev == MG_EV_ERROR) {
        if (!job->finished) {
            job->finished = true;
            self->m_checking = false;
            self->m_last_check = now_str();
            set_both_status("error", "Nem érhető el a repó (hálózati hiba)");
        }
        c->is_closing = 1;
    } else if (ev == MG_EV_CLOSE) {
        if (!job->finished) {
            job->finished = true;
            self->m_checking = false;
            self->m_last_check = now_str();
            set_both_status("error", "Kapcsolat megszakadt a repó ellenőrzésekor");
        }
        delete job;
        c->fn_data = nullptr;
    }
}

void CoreUpdater::on_manifest_received(struct mg_mgr* mgr, const std::string& body, bool allow_auto_install) {
    std::string cver, cnotes, curl, csha;
    std::string wver, wnotes, wurl, wsha;
    if (!parse_manifest_json(body, cver, cnotes, curl, csha, wver, wnotes, wurl, wsha)) {
        m_core_state = "error";
        m_webui_state = "error";
        m_core_status = "Érvénytelen release.json formátum";
        m_webui_status = "Érvénytelen release.json formátum";
        return;
    }

    // 1. Core ertekeles
    m_core_remote_ver = cver;
    m_core_notes      = cnotes;
    m_core_url        = curl;
    m_core_sha256     = lower_copy(trim_ws(csha));
    if (!cver.empty() && Engine::compare_versions(cver, CORE_VERSION) > 0) {
        m_core_update_avail = true;
        m_core_state = "idle";
        m_core_status = m_core_url.empty()
            ? ("Új Core (v" + cver + "), de nincs '" + std::string(arch_name()) + "' bináris URL")
            : ("Új Core elérhető: v" + cver);
    } else {
        m_core_update_avail = false;
        m_core_state = "idle";
        m_core_status = "Naprakész (v" + std::string(CORE_VERSION) + ")";
    }

    // 2. WebUI ertekeles
    std::string cur_ui = webui_version();
    m_webui_remote_ver = wver;
    m_webui_notes      = wnotes;
    m_webui_url        = wurl;
    m_webui_sha256     = lower_copy(trim_ws(wsha));
    if (!wver.empty() && Engine::compare_versions(wver, cur_ui) > 0) {
        m_webui_update_avail = true;
        m_webui_state = "idle";
        m_webui_status = m_webui_url.empty()
            ? ("Új WebUI (v" + wver + "), de nincs letöltési URL")
            : ("Új WebUI elérhető: v" + wver);
    } else {
        m_webui_update_avail = false;
        m_webui_state = "idle";
        m_webui_status = "Naprakész (v" + cur_ui + ")";
    }

    std::cout << "[UPDATER] Core: v" << CORE_VERSION << " (repo: " << (cver.empty() ? "-" : cver)
              << ") | WebUI: v" << cur_ui << " (repo: " << (wver.empty() ? "-" : wver) << ")\n";

    // 3. Automatikus telepites (WebUI elobb, mert nem inditja ujra a szervert; utana Core)
    if (allow_auto_install) {
        bool want_ui   = m_webui_update_avail && m_webui_auto_update && !m_webui_url.empty();
        bool want_core = m_core_update_avail  && m_core_auto_update  && !m_core_url.empty();
        std::string err;
        if (want_ui) {
            m_pending_auto_core = want_core;
            std::cout << "[UPDATER] Automatikus WebUI frissites inditasa...\n";
            if (!start_download_internal(mgr, DlTarget::WebUI, m_webui_url, m_webui_sha256, 0, err)) {
                m_webui_state = "error";
                m_webui_status = "Auto WebUI hiba: " + err;
                m_pending_auto_core = false;
            }
        } else if (want_core) {
            std::cout << "[UPDATER] Automatikus Core frissites inditasa...\n";
            if (!start_download_internal(mgr, DlTarget::Core, m_core_url, m_core_sha256, 0, err)) {
                m_core_state = "error";
                m_core_status = "Auto Core hiba: " + err;
            }
        }
    }
}

bool CoreUpdater::start_core_install(struct mg_mgr* mgr, std::string& err_out) {
    if (is_busy()) { err_out = "Már folyamatban van egy frissítés vagy ellenőrzés."; return false; }
    if (m_core_url.empty()) {
        err_out = "Nincs elérhető Core letöltési URL ehhez az architektúrához (" + std::string(arch_name()) + ").";
        return false;
    }
    m_pending_auto_core = false;
    return start_download_internal(mgr, DlTarget::Core, m_core_url, m_core_sha256, 0, err_out);
}

bool CoreUpdater::start_webui_install(struct mg_mgr* mgr, std::string& err_out) {
    if (is_busy()) { err_out = "Már folyamatban van egy frissítés vagy ellenőrzés."; return false; }
    if (m_webui_url.empty()) {
        err_out = "Nincs elérhető WebUI letöltési URL a release.json-ben.";
        return false;
    }
    m_pending_auto_core = false;
    return start_download_internal(mgr, DlTarget::WebUI, m_webui_url, m_webui_sha256, 0, err_out);
}

bool CoreUpdater::start_download_internal(struct mg_mgr* mgr, DlTarget target, const std::string& url,
                                          const std::string& expected_sha256, int redirects, std::string& err_out) {
    if (!mgr) { err_out = "Hiányzó hálózati vezérlő."; return false; }
    if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) {
        err_out = "Érvénytelen letöltési URL.";
        return false;
    }
    MemStats m = sysinfo_mem();
    if (m.avail_pct < 5.0) {
        err_out = "5% alatti szabad RAM — frissítés letiltva a stabilitás érdekében.";
        return false;
    }

    std::error_code ec;
    fs::create_directories("updates", ec);
    std::string part_path = (target == DlTarget::Core) ? "updates/core-update.part" : "updates/webui-update.part";
    fs::remove(part_path, ec);

    auto* job = new DownloadStreamJob();
    job->self = this;
    job->target = target;
    job->url = url;
    job->expected_sha256 = expected_sha256;
    job->part_path = part_path;
    job->redirects = redirects;
    job->start_ms = mg_millis();

    struct mg_connection* conn = mg_connect(mgr, url.c_str(), dl_ev_handler, job);
    if (!conn) {
        delete job;
        err_out = "Nem sikerült kapcsolódni a frissítési szerverhez.";
        return false;
    }

    m_dl_target = target;
    m_dl_bytes = 0;
    m_dl_total = -1;
    if (target == DlTarget::Core) {
        m_core_state = "downloading";
        m_core_status = "Core letöltése...";
    } else {
        m_webui_state = "downloading";
        m_webui_status = "WebUI letöltése...";
    }
    return true;
}

void CoreUpdater::dl_ev_handler(struct mg_connection* c, int ev, void* /*ev_data*/) {
    auto* job = static_cast<DownloadStreamJob*>(c->fn_data);
    if (!job || !job->self) return;
    CoreUpdater* self = job->self;
    bool is_core = (job->target == DlTarget::Core);

    auto set_target_state = [&](const std::string& st, const std::string& msg) {
        if (is_core) { self->m_core_state = st; self->m_core_status = msg; }
        else         { self->m_webui_state = st; self->m_webui_status = msg; }
    };

    auto fail = [&](const std::string& msg) {
        if (job->finished) return;
        job->finished = true;
        if (job->out.is_open()) job->out.close();
        std::error_code ec;
        fs::remove(job->part_path, ec);
        self->m_dl_target = DlTarget::None;
        self->m_pending_auto_core = false;
        set_target_state("error", msg);
        std::cerr << "[UPDATER HIBA] " << msg << "\n";
        c->is_closing = 1;
    };

    auto complete_download = [&]() {
        if (job->finished) return;
        job->finished = true;
        if (job->out.is_open()) {
            job->out.flush();
            job->out.close();
        }
        c->is_closing = 1;
        if (job->written_bytes < 128) {
            std::error_code ec;
            fs::remove(job->part_path, ec);
            self->m_dl_target = DlTarget::None;
            set_target_state("error", "A letöltött frissítési fájl túl kicsi vagy üres.");
            return;
        }
        set_target_state("applying", "Ellenőrzés (SHA-256) és telepítés...");
        std::string err;
        if (is_core) {
            if (self->apply_core_file(job->part_path, job->expected_sha256, err)) {
                self->m_dl_target = DlTarget::None;
                self->m_core_update_avail = false;
                self->m_core_state = "restarting";
                self->m_core_status = "Core frissítve (v" + self->m_core_remote_ver + ") — újraindítás...";
                self->m_restart_requested = true;
                self->m_restart_at_ms = mg_millis() + 1500;
                std::cout << "[CORE UPDATER] Sikeres Core frissites! Ujrainditas 1.5 mp mulva...\n";
            } else {
                self->m_dl_target = DlTarget::None;
                set_target_state("error", "Core telepítési hiba: " + err);
            }
        } else {
            if (self->apply_webui_file(job->part_path, job->expected_sha256, err)) {
                self->m_dl_target = DlTarget::None;
                self->m_webui_update_avail = false;
                self->m_webui_state = "updated";
                self->m_webui_status = "WebUI frissítve (v" + self->webui_version() + ") — töltsd újra az oldalt!";
                std::cout << "[WEBUI UPDATER] Sikeres WebUI frissites (v" << self->webui_version() << ", ujrainditas nelkul!)\n";

                if (self->m_pending_auto_core) {
                    self->m_pending_auto_core = false;
                    std::string cerr;
                    if (!self->start_download_internal(c->mgr, DlTarget::Core, self->m_core_url, self->m_core_sha256, 0, cerr)) {
                        self->m_core_state = "error";
                        self->m_core_status = "Auto Core hiba: " + cerr;
                    }
                }
            } else {
                self->m_dl_target = DlTarget::None;
                self->m_pending_auto_core = false;
                set_target_state("error", "WebUI telepítési hiba: " + err);
            }
        }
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
                          "User-Agent: Wii-Home/" + std::string(CORE_VERSION) + "\r\n"
                          "Accept-Encoding: identity\r\n"
                          "Connection: close\r\n\r\n";
        mg_send(c, req.data(), req.size());
    } else if (ev == MG_EV_POLL) {
        if (mg_millis() - job->start_ms > 90000) fail("Időtúllépés a letöltés közben (90 mp).");
    } else if (ev == MG_EV_READ) {
        if (!job->headers_done) {
            std::string view(reinterpret_cast<const char*>(c->recv.buf), c->recv.len);
            auto hend = view.find("\r\n\r\n");
            if (hend == std::string::npos) {
                if (c->recv.len > 16384) fail("Érvénytelen vagy túl nagy HTTP fejléc.");
                return;
            }
            std::string hdrs = view.substr(0, hend);
            mg_iobuf_del(&c->recv, 0, hend + 4);
            job->headers_done = true;

            auto sp = hdrs.find(' ');
            if (sp != std::string::npos) job->http_status = std::atoi(hdrs.c_str() + sp + 1);

            if (job->http_status == 301 || job->http_status == 302 ||
                job->http_status == 303 || job->http_status == 307 || job->http_status == 308) {
                std::string loc = extract_header_ci(hdrs, "Location");
                if (loc.empty() || job->redirects >= 4) { fail("Hibás átirányítás."); return; }
                job->finished = true;
                c->is_closing = 1;
                std::string err;
                if (!self->start_download_internal(c->mgr, job->target, loc, job->expected_sha256, job->redirects + 1, err)) {
                    self->m_dl_target = DlTarget::None;
                    set_target_state("error", err);
                }
                return;
            }

            if (job->http_status != 200) { fail("Letöltési HTTP hiba: " + std::to_string(job->http_status)); return; }

            std::string te = lower_copy(extract_header_ci(hdrs, "Transfer-Encoding"));
            job->chunked = (te.find("chunked") != std::string::npos);
            std::string cl = extract_header_ci(hdrs, "Content-Length");
            if (!cl.empty()) {
                job->content_length = std::strtoll(cl.c_str(), nullptr, 10);
                self->m_dl_total = job->content_length;
            }

            job->out.open(job->part_path, std::ios::binary | std::ios::trunc);
            if (!job->out.is_open()) { fail("Nem nyitható meg az ideiglenes fájl."); return; }
        }

        if (job->chunked) {
            while (c->recv.len > 0 && !job->chunk_eof) {
                if (job->chunk_need_crlf) {
                    if (c->recv.len < 2) break;
                    mg_iobuf_del(&c->recv, 0, 2);
                    job->chunk_need_crlf = false;
                } else if (job->chunk_remaining == 0) {
                    std::string view(reinterpret_cast<const char*>(c->recv.buf), std::min<size_t>(c->recv.len, 64));
                    auto crlf = view.find("\r\n");
                    if (crlf == std::string::npos) break;
                    size_t csz = static_cast<size_t>(std::strtoull(view.substr(0, crlf).c_str(), nullptr, 16));
                    mg_iobuf_del(&c->recv, 0, crlf + 2);
                    if (csz == 0) { job->chunk_eof = true; break; }
                    job->chunk_remaining = csz;
                } else {
                    size_t take = std::min<size_t>(c->recv.len, job->chunk_remaining);
                    job->out.write(reinterpret_cast<const char*>(c->recv.buf), static_cast<std::streamsize>(take));
                    mg_iobuf_del(&c->recv, 0, take);
                    job->chunk_remaining -= take;
                    job->written_bytes += take;
                    if (job->chunk_remaining == 0) job->chunk_need_crlf = true;
                }
            }
            self->m_dl_bytes = job->written_bytes;
            if (job->written_bytes > 32 * 1024 * 1024) { fail("A csomag túl nagy (>32 MB)."); return; }
            if (job->chunk_eof) { complete_download(); return; }
        } else if (c->recv.len > 0) {
            size_t take = c->recv.len;
            if (job->content_length >= 0) {
                size_t left = static_cast<size_t>(job->content_length) - job->written_bytes;
                take = std::min(take, left);
            }
            if (take > 0) {
                job->out.write(reinterpret_cast<const char*>(c->recv.buf), static_cast<std::streamsize>(take));
                job->written_bytes += take;
            }
            mg_iobuf_del(&c->recv, 0, c->recv.len);
            self->m_dl_bytes = job->written_bytes;

            if (job->written_bytes > 32 * 1024 * 1024) { fail("A csomag túl nagy (>32 MB)."); return; }
            if (job->content_length >= 0) {
                int pct = job->content_length > 0
                    ? static_cast<int>((100LL * static_cast<long long>(job->written_bytes)) / job->content_length)
                    : 100;
                set_target_state("downloading", "Letöltés: " + std::to_string(pct) + "% (" +
                                                std::to_string(job->written_bytes / 1024) + " KB)");
                if (static_cast<int64_t>(job->written_bytes) >= job->content_length) {
                    complete_download();
                    return;
                }
            } else {
                set_target_state("downloading", "Letöltés: " + std::to_string(job->written_bytes / 1024) + " KB...");
            }
        }
    } else if (ev == MG_EV_ERROR) {
        fail("Hálózati hiba a letöltés közben.");
    } else if (ev == MG_EV_CLOSE) {
        if (!job->finished) {
            if (job->headers_done && job->http_status == 200 && !job->chunked &&
                (job->content_length < 0 || static_cast<int64_t>(job->written_bytes) >= job->content_length)) {
                complete_download();
            } else {
                fail("A letöltés idő előtt megszakadt.");
            }
        }
        delete job;
        c->fn_data = nullptr;
    }
}

bool CoreUpdater::apply_core_file(const std::string& part_path, const std::string& expected_sha256, std::string& err_out) {
    if (m_self_exe.empty()) { err_out = "Nem ismert a futó bináris útvonala."; return false; }

    if (!expected_sha256.empty()) {
        std::string actual = sha256_file(part_path);
        if (actual != expected_sha256) {
            std::error_code ec;
            fs::remove(part_path, ec);
            err_out = "SHA-256 eltérés! (várt: " + expected_sha256.substr(0, 12) + "..., kapott: " + actual.substr(0, 12) + "...)";
            return false;
        }
        std::cout << "[CORE UPDATER] SHA-256 OK (" << actual.substr(0, 16) << "...)\n";
    }

    std::error_code ec;
    std::string new_bin_src;

    if (is_gzip_file(part_path)) {
        fs::remove_all("updates/core_staging", ec);
        fs::create_directories("updates/core_staging", ec);
        int rc = std::system("tar -xzf updates/core-update.part -C updates/core_staging");
        if (rc != 0) {
            fs::remove_all("updates/core_staging", ec);
            fs::remove(part_path, ec);
            err_out = "Nem sikerült kicsomagolni a Core .tar.gz csomagot.";
            return false;
        }
        for (const auto& entry : fs::recursive_directory_iterator("updates/core_staging", ec)) {
            if (entry.is_regular_file(ec) && entry.path().filename() == "wii-home" && is_elf_file(entry.path().string())) {
                new_bin_src = entry.path().string();
                break;
            }
        }
        if (new_bin_src.empty()) {
            fs::remove_all("updates/core_staging", ec);
            fs::remove(part_path, ec);
            err_out = "A csomagban nem található érvényes 'wii-home' ELF bináris!";
            return false;
        }
    } else if (is_elf_file(part_path)) {
        new_bin_src = part_path;
    } else {
        fs::remove(part_path, ec);
        err_out = "A letöltött Core fájl nem .tar.gz csomag és nem érvényes ELF bináris!";
        return false;
    }

    std::string bak_path = m_self_exe + ".bak";
    std::string tmp_new  = m_self_exe + ".new";

    fs::copy_file(m_self_exe, bak_path, fs::copy_options::overwrite_existing, ec);
    if (ec) { err_out = "Nem sikerült .bak mentést készíteni: " + ec.message(); return false; }

    fs::copy_file(new_bin_src, tmp_new, fs::copy_options::overwrite_existing, ec);
    if (ec) { err_out = "Nem sikerült előkészíteni az új binárist: " + ec.message(); return false; }
    ::chmod(tmp_new.c_str(), 0755);

    if (::rename(tmp_new.c_str(), m_self_exe.c_str()) != 0) {
        fs::remove(tmp_new, ec);
        err_out = "Az új bináris atomi cseréje sikertelen.";
        return false;
    }

    fs::remove_all("updates/core_staging", ec);
    fs::remove(part_path, ec);
    return true;
}

bool CoreUpdater::apply_webui_file(const std::string& part_path, const std::string& expected_sha256, std::string& err_out) {
    if (!expected_sha256.empty()) {
        std::string actual = sha256_file(part_path);
        if (actual != expected_sha256) {
            std::error_code ec;
            fs::remove(part_path, ec);
            err_out = "SHA-256 eltérés! (várt: " + expected_sha256.substr(0, 12) + "..., kapott: " + actual.substr(0, 12) + "...)";
            return false;
        }
        std::cout << "[WEBUI UPDATER] SHA-256 OK (" << actual.substr(0, 16) << "...)\n";
    }

    std::error_code ec;
    if (!is_gzip_file(part_path)) {
        fs::remove(part_path, ec);
        err_out = "A WebUI frissítési csomagnak .tar.gz formátumúnak kell lennie!";
        return false;
    }

    fs::remove_all("updates/webui_staging", ec);
    fs::create_directories("updates/webui_staging", ec);
    int rc = std::system("tar -xzf updates/webui-update.part -C updates/webui_staging");
    if (rc != 0) {
        fs::remove_all("updates/webui_staging", ec);
        fs::remove(part_path, ec);
        err_out = "Nem sikerült kicsomagolni a WebUI .tar.gz csomagot.";
        return false;
    }

    std::string web_root;
    if (fs::exists("updates/webui_staging/index.html", ec)) {
        web_root = "updates/webui_staging";
    } else if (fs::exists("updates/webui_staging/web/index.html", ec)) {
        web_root = "updates/webui_staging/web";
    } else {
        for (const auto& entry : fs::recursive_directory_iterator("updates/webui_staging", ec)) {
            if (entry.is_regular_file(ec) && entry.path().filename() == "index.html") {
                web_root = entry.path().parent_path().string();
                break;
            }
        }
    }

    if (web_root.empty()) {
        fs::remove_all("updates/webui_staging", ec);
        fs::remove(part_path, ec);
        err_out = "A WebUI csomagban nem található index.html!";
        return false;
    }

    // Jelenlegi web/ mentese -> updates/web.bak
    if (fs::exists("web", ec)) {
        fs::remove_all("updates/web.bak", ec);
        fs::create_directories("updates/web.bak", ec);
        fs::copy("web", "updates/web.bak",
                 fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    }

    // Uj WebUI fajlok masolasa a web/ mappaba (0 leallas!)
    fs::create_directories("web", ec);
    fs::copy(web_root, "web",
             fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (ec) {
        err_out = "Hiba a web/ fájlok másolásakor: " + ec.message();
        return false;
    }

    // Ha a csomagban nem volt version.txt, irjuk bele a manifest verziojat
    if (!fs::exists(WEBUI_VER_FILE, ec) && !m_webui_remote_ver.empty()) {
        std::ofstream vf(WEBUI_VER_FILE, std::ios::trunc);
        vf << m_webui_remote_ver << "\n";
    }

    fs::remove_all("updates/webui_staging", ec);
    fs::remove(part_path, ec);
    return true;
}

bool CoreUpdater::rollback_core(std::string& err_out) {
    if (m_self_exe.empty()) { err_out = "Ismeretlen bináris útvonal."; return false; }
    std::string bak_path = m_self_exe + ".bak";
    std::string tmp_new  = m_self_exe + ".new";
    std::error_code ec;
    if (!fs::exists(bak_path, ec) || !is_elf_file(bak_path)) {
        err_out = "Nem található érvényes előző Core verzió (.bak).";
        return false;
    }
    fs::copy_file(bak_path, tmp_new, fs::copy_options::overwrite_existing, ec);
    if (ec) { err_out = "Visszaállítási másolási hiba: " + ec.message(); return false; }
    ::chmod(tmp_new.c_str(), 0755);
    if (::rename(tmp_new.c_str(), m_self_exe.c_str()) != 0) {
        fs::remove(tmp_new, ec);
        err_out = "Visszaállítási rename hiba.";
        return false;
    }
    m_core_state = "restarting";
    m_core_status = "Előző Core visszaállítva — újraindítás...";
    m_restart_requested = true;
    m_restart_at_ms = mg_millis() + 1500;
    return true;
}

bool CoreUpdater::rollback_webui(std::string& err_out) {
    std::error_code ec;
    if (!has_webui_backup()) {
        err_out = "Nem található mentett előző WebUI verzió (updates/web.bak).";
        return false;
    }
    fs::copy("updates/web.bak", "web",
             fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (ec) {
        err_out = "WebUI visszaállítási hiba: " + ec.message();
        return false;
    }
    m_webui_state = "updated";
    m_webui_status = "Előző WebUI visszaállítva (v" + webui_version() + ") — töltsd újra az oldalt!";
    return true;
}

std::string CoreUpdater::core_status_json() const {
    bool dl = (m_dl_target == DlTarget::Core);
    return "{\"current_version\":\"" + Engine::json_escape(CORE_VERSION) + "\""
           ",\"arch\":\"" + Engine::json_escape(arch_name()) + "\""
           ",\"repo_url\":\"" + Engine::json_escape(m_repo_url) + "\""
           ",\"auto_update\":" + std::string(m_core_auto_update ? "true" : "false") +
           ",\"checking\":" + std::string(m_checking ? "true" : "false") +
           ",\"downloading\":" + std::string(dl ? "true" : "false") +
           ",\"restarting\":" + std::string(m_restart_requested ? "true" : "false") +
           ",\"update_available\":" + std::string(m_core_update_avail ? "true" : "false") +
           ",\"has_backup\":" + std::string(has_core_backup() ? "true" : "false") +
           ",\"state\":\"" + Engine::json_escape(m_core_state) + "\""
           ",\"status\":\"" + Engine::json_escape(m_core_status) + "\""
           ",\"last_check\":\"" + Engine::json_escape(m_last_check) + "\""
           ",\"remote_version\":\"" + Engine::json_escape(m_core_remote_ver) + "\""
           ",\"notes\":\"" + Engine::json_escape(m_core_notes) + "\""
           ",\"download_url\":\"" + Engine::json_escape(m_core_url) + "\""
           ",\"dl_bytes\":" + std::to_string(dl ? m_dl_bytes : 0) +
           ",\"dl_total\":" + std::to_string(dl ? m_dl_total : -1) + "}";
}

std::string CoreUpdater::webui_status_json() const {
    bool dl = (m_dl_target == DlTarget::WebUI);
    return "{\"current_version\":\"" + Engine::json_escape(webui_version()) + "\""
           ",\"auto_update\":" + std::string(m_webui_auto_update ? "true" : "false") +
           ",\"checking\":" + std::string(m_checking ? "true" : "false") +
           ",\"downloading\":" + std::string(dl ? "true" : "false") +
           ",\"update_available\":" + std::string(m_webui_update_avail ? "true" : "false") +
           ",\"has_backup\":" + std::string(has_webui_backup() ? "true" : "false") +
           ",\"state\":\"" + Engine::json_escape(m_webui_state) + "\""
           ",\"status\":\"" + Engine::json_escape(m_webui_status) + "\""
           ",\"last_check\":\"" + Engine::json_escape(m_last_check) + "\""
           ",\"remote_version\":\"" + Engine::json_escape(m_webui_remote_ver) + "\""
           ",\"notes\":\"" + Engine::json_escape(m_webui_notes) + "\""
           ",\"download_url\":\"" + Engine::json_escape(m_webui_url) + "\""
           ",\"dl_bytes\":" + std::to_string(dl ? m_dl_bytes : 0) +
           ",\"dl_total\":" + std::to_string(dl ? m_dl_total : -1) + "}";
}
