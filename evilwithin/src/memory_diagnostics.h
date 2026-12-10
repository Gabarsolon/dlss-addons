// Passive counters only. Never changes settings, disables rendering or terminates the game.
namespace memory_diagnostics {
ULONGLONG last_log = 0;

void tick() {
    const ULONGLONG now = GetTickCount64();
    if (now - last_log < 2000) return;
    last_log = now;
    PROCESS_MEMORY_COUNTERS_EX process{}; process.cb = sizeof(process);
    MEMORYSTATUSEX system{sizeof(system)};
    if (!GlobalMemoryStatusEx(&system) || !K32GetProcessMemoryInfo(GetCurrentProcess(),
        reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&process), sizeof(process))) {
        log("Memory logging: query failed");
        return;
    }
    uint64_t creates, releases, release_failures, evaluations, cameras;
    unsigned width, height, output_width, output_height;
    size_t mvp_count, effect_count;
    {
        const std::lock_guard lock(g_mutex);
        creates = g_engine.feature_creations; releases = g_engine.feature_releases;
        release_failures = g_engine.feature_release_failures;
        evaluations = g_engine.evaluations; cameras = g_engine.camera_creations;
        width = g_engine.width; height = g_engine.height;
        output_width = g_engine.out_width; output_height = g_engine.out_height;
        mvp_count = g_uses_mvp.size(); effect_count = g_effect_shader.size();
    }
    size_t shaders, bytecode = 0, samplers, retired_tables, retired_entries = 0;
    {
        const std::lock_guard lock(g_host->metadata->mutex);
        shaders = g_host->metadata->shaders.size();
        for (const auto &entry : g_host->metadata->shaders) bytecode += entry.second.bytes.size();
    }
    {
        const std::lock_guard lock(g_mip.mutex);
        samplers = g_mip.decided.size(); retired_tables = g_mip.retired.size();
        for (const auto &entry : g_mip.retired) retired_entries += entry.second.size();
    }
    const std::wstring path = std::wstring(g_host->dir) + L"\\tewdlss-memory.csv";
    const bool header = GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
    if (FILE *f = _wfopen(path.c_str(), L"a")) {
        if (header) fputs("pid,tick,private_mb,working_mb,free_ram_mb,free_commit_mb,stopped,feature_creates,feature_release_calls,feature_release_failures,evaluations,camera_creates,shaders,shader_bytes,sampler_entries,retired_tables,retired_entries,mvp_entries,effect_entries,width,height,output_width,output_height\n", f);
        fprintf(f, "%lu,%llu,%.1f,%.1f,%.1f,%.1f,%d,%llu,%llu,%llu,%llu,%llu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%u,%u,%u,%u\n",
            GetCurrentProcessId(), now, process.PrivateUsage / 1048576.0, process.WorkingSetSize / 1048576.0,
            system.ullAvailPhys / 1048576.0, system.ullAvailPageFile / 1048576.0, 0, // legacy stopped column; retained for CSV compatibility
            creates, releases, release_failures, evaluations, cameras, shaders, bytecode, samplers, retired_tables, retired_entries,
            mvp_count, effect_count, width, height, output_width, output_height);
        fclose(f);
    }
}
}
