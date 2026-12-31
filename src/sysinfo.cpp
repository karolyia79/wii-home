#include "sysinfo.hpp"
#include <algorithm>
#include <cstdio>
#include <ctime>
#include <fstream>

namespace {
struct CpuSample { unsigned long long total = 0, idle = 0; };
CpuSample g_prev_cpu;

double read_cpu_percent() {
    std::ifstream f("/proc/stat");
    std::string tag;
    unsigned long long u=0, n=0, s=0, id=0, io=0, irq=0, sirq=0, st=0;
    if (!(f >> tag >> u >> n >> s >> id >> io >> irq >> sirq >> st)) return 0.0;
    unsigned long long idle = id + io;
    unsigned long long total = u + n + s + idle + irq + sirq + st;
    unsigned long long d_total = total - g_prev_cpu.total;
    unsigned long long d_idle  = idle  - g_prev_cpu.idle;
    g_prev_cpu = {total, idle};
    if (d_total == 0) return 0.0;
    return 100.0 * (1.0 - static_cast<double>(d_idle) / static_cast<double>(d_total));
}
} // namespace

void sysinfo_init() {
    read_cpu_percent();
}

MemStats sysinfo_mem() {
    MemStats m;
    std::string line;
    std::ifstream mf("/proc/meminfo");
    long mem_free_kb = 0;
    bool has_avail = false;
    while (std::getline(mf, line)) {
        if (line.rfind("MemTotal:", 0) == 0)     sscanf(line.c_str(), "MemTotal: %ld kB", &m.total_kb);
        if (line.rfind("MemFree:", 0) == 0)      sscanf(line.c_str(), "MemFree: %ld kB", &mem_free_kb);
        if (line.rfind("MemAvailable:", 0) == 0) { sscanf(line.c_str(), "MemAvailable: %ld kB", &m.avail_kb); has_avail = true; }
    }
    if (!has_avail) m.avail_kb = mem_free_kb;

    std::ifstream sf("/proc/self/status");
    while (std::getline(sf, line)) {
        if (line.rfind("VmRSS:", 0) == 0) { sscanf(line.c_str(), "VmRSS: %ld kB", &m.rss_kb); break; }
    }

    m.reserve_kb = (m.total_kb * 5) / 100;
    m.usable_kb  = std::max(0L, m.avail_kb - m.reserve_kb);
    m.avail_pct  = (m.total_kb > 0) ? (100.0 * static_cast<double>(m.avail_kb) / static_cast<double>(m.total_kb)) : 0.0;
    return m;
}

std::string sysinfo_json(int lua_kb, size_t devices, size_t entities, size_t plugins, size_t mqtt_clients) {
    MemStats m = sysinfo_mem();

    std::time_t now = std::time(nullptr);
    std::tm* tm_now = std::localtime(&now);
    char t_hms[16] = "00:00:00";
    char t_hm[8]   = "00:00";
    if (tm_now) {
        std::strftime(t_hms, sizeof(t_hms), "%H:%M:%S", tm_now);
        std::strftime(t_hm,  sizeof(t_hm),  "%H:%M",    tm_now);
    }

    // Konzervativ 16 KB / importalt entitas becsles az 5%-os tartalek vedelemhez
    long max_import = m.usable_kb / 16;

    char buf[512];
    snprintf(buf, sizeof(buf),
             "{\"cpu\":%.1f,\"ram_used\":%.1f,\"ram_total\":%.1f,"
             "\"ram_avail_kb\":%ld,\"ram_total_kb\":%ld,\"ram_avail_pct\":%.1f,"
             "\"ram_reserve_kb\":%ld,\"ram_usable_kb\":%ld,\"max_import_entities\":%ld,"
             "\"core_mb\":%.2f,\"lua_kb\":%d,\"devices\":%zu,\"entities\":%zu,"
             "\"plugins\":%zu,\"mqtt_clients\":%zu,\"time\":\"%s\",\"hhmm\":\"%s\"}",
             read_cpu_percent(),
             (m.total_kb - m.avail_kb) / 1024.0,
             m.total_kb / 1024.0,
             m.avail_kb, m.total_kb, m.avail_pct,
             m.reserve_kb, m.usable_kb, max_import,
             m.rss_kb / 1024.0,
             lua_kb, devices, entities, plugins, mqtt_clients, t_hms, t_hm);
    return std::string(buf);
}
