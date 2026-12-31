#pragma once
#include <cstddef>
#include <string>

struct MemStats {
    long total_kb = 0;
    long avail_kb = 0;
    long rss_kb = 0;
    long reserve_kb = 0;   // 5% kotelezo tartalek
    long usable_kb = 0;    // 5% tartalek feletti szabad RAM
    double avail_pct = 0.0;
};

void sysinfo_init();
MemStats sysinfo_mem();
std::string sysinfo_json(int lua_kb, size_t devices, size_t entities, size_t plugins, size_t mqtt_clients);
