// Read-only development timing. Engine-variable and affinity experiments were withdrawn after
// rapid RAM growth was reported; their safety and the cause of the growth are unverified.
namespace benchmark {
std::wstring root;
unsigned request = 0;
ULONGLONG last_poll = 0, measure_begin = 0, deadline = 0, last_frame = 0;
LARGE_INTEGER previous{}, frequency{};
std::vector<double> intervals;
unsigned foreground = 0, resolved = 0;
SIZE_T initial_private = 0, final_private = 0;
MEMORYSTATUSEX memory{sizeof(MEMORYSTATUSEX)};

void restore() { g_benchmark_running = false; }

bool memory_ok(bool starting) {
    PROCESS_MEMORY_COUNTERS_EX process{};
    process.cb = sizeof(process);
    if (!GlobalMemoryStatusEx(&memory) || !K32GetProcessMemoryInfo(GetCurrentProcess(),
        reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&process), sizeof(process))) return false;
    final_private = process.PrivateUsage;
    if (starting) initial_private = final_private;
    constexpr ULONGLONG gib = 1024ull * 1024 * 1024;
    const ULONGLONG reserve = (starting ? 8ull : 6ull) * gib;
    return memory.ullAvailPhys >= reserve && memory.ullAvailPageFile >= reserve &&
        (final_private <= initial_private || final_private - initial_private <= gib / 4);
}

void finish(ULONGLONG now, const char *status) {
    double sum = 0;
    for (double ms : intervals) sum += ms;
    std::sort(intervals.begin(), intervals.end());
    const auto percentile = [&](double p) {
        return intervals.empty() ? 0.0 : intervals[static_cast<size_t>(p * (intervals.size() - 1))];
    };
    const std::wstring path = root + L"\\results-v3.csv";
    const bool header = GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
    if (FILE *f = _wfopen(path.c_str(), L"a")) {
        if (header) fputs("request,status,pid,start_tick,end_tick,frames,fps,mean_ms,p50_ms,p95_ms,p99_ms,foreground_fraction,dlss_fraction,scene_width,scene_height,output_width,output_height,swap_interval,start_private_mb,end_private_mb,free_ram_mb,free_commit_mb\n", f);
        fprintf(f, "%u,%s,%lu,%llu,%llu,%zu,%.3f,%.3f,%.3f,%.3f,%.3f,%.4f,%.4f,%u,%u,%u,%u,%.3f,%.1f,%.1f,%.1f,%.1f\n",
            request, status, GetCurrentProcessId(), measure_begin, now, intervals.size(),
            sum > 0 ? 1000.0 * intervals.size() / sum : 0.0, intervals.empty() ? 0.0 : sum / intervals.size(),
            percentile(0.5), percentile(0.95), percentile(0.99),
            intervals.empty() ? 0.0 : double(foreground) / intervals.size(),
            intervals.empty() ? 0.0 : double(resolved) / intervals.size(),
            g_scene_width.load(), g_scene_height.load(), g_out_width.load(), g_out_height.load(),
            g_swap.valid() ? g_swap.read() : -999.0f,
            initial_private / 1048576.0, final_private / 1048576.0, memory.ullAvailPhys / 1048576.0, memory.ullAvailPageFile / 1048576.0);
        fclose(f);
    }
    log("benchmark %u %s: %.1f FPS, %zu frames", request, status, sum > 0 ? 1000.0 * intervals.size() / sum : 0.0, intervals.size());
    restore();
}

void tick(effect_runtime *) {
    const ULONGLONG now = GetTickCount64();
    if (root.empty()) {
        root = std::wstring(g_host->dir) + L"\\tewbenchmark";
        CreateDirectoryW(root.c_str(), nullptr);
        if (FILE *f = _wfopen((root + L"\\ready.txt").c_str(), L"w")) {
#ifdef TEW_STANDALONE
            fprintf(f, "3 %lu standalone\n", GetCurrentProcessId());
#else
            fprintf(f, "3 %lu development\n", GetCurrentProcessId());
#endif
            fclose(f);
        }
    }
    if (g_benchmark_running) {
        if (now - last_poll >= 100) {
            last_poll = now;
            if (!memory_ok(false)) { finish(now, "memory_abort"); return; }
        }
        LARGE_INTEGER counter;
        QueryPerformanceCounter(&counter);
        if (now >= measure_begin && last_frame >= measure_begin && previous.QuadPart) {
            intervals.push_back(1000.0 * (counter.QuadPart - previous.QuadPart) / frequency.QuadPart);
            DWORD foreground_pid = 0;
            GetWindowThreadProcessId(GetForegroundWindow(), &foreground_pid);
            foreground += foreground_pid == GetCurrentProcessId();
            resolved += g_enabled && g_done_frame == g_frame;
        }
        previous = counter;
        last_frame = now;
        if (now >= deadline) { memory_ok(false); finish(now, "complete"); }
        return;
    }
    if (now - last_poll < 500) return;
    last_poll = now;
    const std::wstring pending = root + L"\\request.ini", accepted = root + L"\\accepted.ini";
    if (!MoveFileExW(pending.c_str(), accepted.c_str(), MOVEFILE_REPLACE_EXISTING)) return;
    request = GetPrivateProfileIntW(L"benchmark", L"Request", 0, accepted.c_str());
    wchar_t kind[64]{}, expiry[32]{};
    GetPrivateProfileStringW(L"benchmark", L"Case", L"baseline", kind, 64, accepted.c_str());
    GetPrivateProfileStringW(L"benchmark", L"ExpiresTick", L"0", expiry, 32, accepted.c_str());
    const unsigned warmup = std::clamp(GetPrivateProfileIntW(L"benchmark", L"Warmup", 4, accepted.c_str()), 2u, 15u);
    const unsigned seconds = std::clamp(GetPrivateProfileIntW(L"benchmark", L"Seconds", 12, accepted.c_str()), 3u, 30u);
    DeleteFileW(accepted.c_str());
    if (now > _wcstoui64(expiry, nullptr, 10) || wcscmp(kind, L"baseline") != 0) {
        log("benchmark rejected expired or unsupported request");
        return;
    }
    measure_begin = now + warmup * 1000ull;
    deadline = measure_begin + seconds * 1000ull;
    intervals.clear();
    foreground = resolved = 0;
    if (!memory_ok(true)) { finish(now, "memory_refused"); return; }
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&previous);
    last_frame = now;
    g_benchmark_running = true;
    log("read-only benchmark %u started: %u s warmup, %u s measurement", request, warmup, seconds);
}
}
