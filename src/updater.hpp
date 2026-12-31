#pragma once
#include <cstdint>
#include <fstream>
#include <string>

struct mg_mgr;
struct mg_connection;

class CoreUpdater {
public:
    static constexpr const char* CORE_VERSION = "0.5.1";
    static constexpr const char* VERSION      = CORE_VERSION; // Kompatibilitas
    static constexpr const char* WEBUI_VER_FILE = "web/version.txt";
    static const char* arch_name();

    void init(const char* argv0);
    void set_config(const std::string& repo_url, bool core_auto_update, bool webui_auto_update);

    bool check_now(struct mg_mgr* mgr, bool allow_auto_install);
    bool start_core_install(struct mg_mgr* mgr, std::string& err_out);
    bool start_webui_install(struct mg_mgr* mgr, std::string& err_out);
    bool rollback_core(std::string& err_out);
    bool rollback_webui(std::string& err_out);

    bool is_checking() const { return m_checking; }
    bool is_busy() const { return m_checking || m_dl_target != DlTarget::None || m_restart_requested; }
    bool should_restart_now() const;
    const std::string& self_exe() const { return m_self_exe; }
    bool has_core_backup() const;
    bool has_webui_backup() const;

    std::string webui_version() const;
    std::string core_status_json() const;
    std::string webui_status_json() const;
    std::string status_json() const { return core_status_json(); }

    static std::string sha256_file(const std::string& path);
    static bool parse_manifest_json(const std::string& body,
                                    std::string& core_ver_out,
                                    std::string& core_notes_out,
                                    std::string& core_url_out,
                                    std::string& core_sha_out,
                                    std::string& webui_ver_out,
                                    std::string& webui_notes_out,
                                    std::string& webui_url_out,
                                    std::string& webui_sha_out,
                                    const char* arch_override = nullptr);

private:
    enum class DlTarget { None, Core, WebUI };

    struct CheckJob {
        CoreUpdater* self;
        std::string url;
        bool allow_auto_install;
        int redirects;
        uint64_t start_ms;
        bool finished = false;
    };

    struct DownloadStreamJob {
        CoreUpdater* self;
        DlTarget target = DlTarget::None;
        std::string url;
        std::string expected_sha256;
        std::string part_path;
        std::ofstream out;
        int redirects = 0;
        uint64_t start_ms = 0;
        bool headers_done = false;
        int http_status = 0;
        bool chunked = false;
        int64_t content_length = -1;
        size_t chunk_remaining = 0;
        bool chunk_need_crlf = false;
        bool chunk_eof = false;
        size_t written_bytes = 0;
        bool finished = false;
    };

    static void check_ev_handler(struct mg_connection* c, int ev, void* ev_data);
    static void dl_ev_handler(struct mg_connection* c, int ev, void* ev_data);

    void on_manifest_received(struct mg_mgr* mgr, const std::string& body, bool allow_auto_install);
    bool start_download_internal(struct mg_mgr* mgr, DlTarget target, const std::string& url,
                                 const std::string& expected_sha256, int redirects, std::string& err_out);
    bool apply_core_file(const std::string& part_path, const std::string& expected_sha256, std::string& err_out);
    bool apply_webui_file(const std::string& part_path, const std::string& expected_sha256, std::string& err_out);

    static std::string format_host_header(const std::string& url);
    static std::string now_str();
    static bool is_elf_file(const std::string& path);
    static bool is_gzip_file(const std::string& path);

    std::string m_self_exe;
    std::string m_repo_url;
    bool m_core_auto_update = true;
    bool m_webui_auto_update = true;

    bool m_checking = false;
    DlTarget m_dl_target = DlTarget::None;
    bool m_pending_auto_core = false;

    // Core state
    bool m_core_update_avail = false;
    bool m_restart_requested = false;
    uint64_t m_restart_at_ms = 0;
    std::string m_core_state = "idle";
    std::string m_core_status = "Várakozik (6 óránként automatikus)";
    std::string m_last_check = "Még nem volt";
    std::string m_core_remote_ver;
    std::string m_core_notes;
    std::string m_core_url;
    std::string m_core_sha256;

    // WebUI state
    bool m_webui_update_avail = false;
    std::string m_webui_state = "idle";
    std::string m_webui_status = "Várakozik (6 óránként automatikus)";
    std::string m_webui_remote_ver;
    std::string m_webui_notes;
    std::string m_webui_url;
    std::string m_webui_sha256;

    size_t m_dl_bytes = 0;
    int64_t m_dl_total = -1;
};
