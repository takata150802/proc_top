#include <bits/stdc++.h>
#include <filesystem>
#include <thread>
#include <chrono>
#include <unistd.h>

namespace fs = std::filesystem;

struct Sample {
    unsigned long long total_jiffies = 0; // sum of all CPU modes
    std::unordered_map<pid_t, unsigned long long> proc_jiffies; // pid -> (utime+stime)
};

static bool read_first_cpu_line_sum(const std::string& path, unsigned long long& sum) {
    std::ifstream fin(path);
    if (!fin) return false;
    std::string cpu;
    unsigned long long v = 0, s = 0;
    std::string line;
    if (!std::getline(fin, line)) return false;
    std::istringstream iss(line);
    iss >> cpu; // "cpu"
    if (cpu.rfind("cpu", 0) != 0) return false;
    sum = 0;
    unsigned long long x;
    while (iss >> x) sum += x; // user nice system idle iowait irq softirq steal guest guest_nice (guest* included or not depends on kernel)
    return true;
}

static bool read_proc_stat_jiffies(pid_t pid, unsigned long long& j) {
    // /proc/[pid]/stat: field 14 (utime), 15 (stime)
    // But comm field (2nd) may contain spaces inside parentheses; parse carefully.
    std::string path = "/proc/" + std::to_string(pid) + "/stat";
    std::ifstream fin(path);
    if (!fin) return false;
    std::string content;
    std::getline(fin, content);
    if (content.empty()) return false;

    // Find the last ')' that closes comm, then split remaining by spaces
    size_t l = content.find('(');
    size_t r = content.rfind(')');
    if (l == std::string::npos || r == std::string::npos || r <= l) return false;

    std::string before = content.substr(0, l);   // pid
    std::string comm   = content.substr(l+1, r-l-1);
    std::string after  = content.substr(r+2);    // skip ") "

    // Now split 'before' and 'after'
    std::vector<std::string> fields;
    {
        std::istringstream iss(before);
        std::string tok;
        while (iss >> tok) fields.push_back(tok);
    }
    {
        std::istringstream iss(after);
        std::string tok;
        while (iss >> tok) fields.push_back(tok);
    }
    // Fields indexing: see proc(5). After recomposition, index 0 is pid, 1 is state, ...
    // utime is field #14 in original (1-based), which here becomes:
    // We had: [pid] [state] [ppid] ... counting must align.
    // To avoid off-by-one mistakes, locate by original positions:
    // Original order: (1)pid (2)comm (3)state (4)ppid (5)pgrp (6)session (7)tty_nr (8)tpgid
    // (9)flags (10)minflt (11)cminflt (12)majflt (13)cmajflt (14)utime (15)stime ...
    // In our 'fields' vector, comm is not present; we have everything except comm.
    // So utime sits at index = 14-1-1 = 12 (0-based), stime at 15-1-1 = 13.
    if (fields.size() <= 13) return false;
    unsigned long long utime = 0, stime = 0;
    try {
        utime = std::stoull(fields[12]);
        stime = std::stoull(fields[13]);
    } catch (...) { return false; }
    j = utime + stime;
    return true;
}

static std::string read_proc_name(pid_t pid) {
    // Prefer /proc/[pid]/comm, fallback to cmdline or stat comm
    {
        std::ifstream fin("/proc/" + std::to_string(pid) + "/comm");
        if (fin) {
            std::string name;
            std::getline(fin, name);
            if (!name.empty()) return name;
        }
    }
    {
        std::ifstream fin("/proc/" + std::to_string(pid) + "/cmdline");
        if (fin) {
            std::string cmd;
            std::getline(fin, cmd, '\0');
            if (!cmd.empty()) return cmd;
        }
    }
    // Last resort: parse from /proc/[pid]/stat
    std::ifstream fin("/proc/" + std::to_string(pid) + "/stat");
    if (fin) {
        std::string s; std::getline(fin, s);
        auto l = s.find('('), r = s.rfind(')');
        if (l != std::string::npos && r != std::string::npos && r > l+1)
            return s.substr(l+1, r-l-1);
    }
    return std::string{};
}

static bool read_proc_rss_kb(pid_t pid, unsigned long long& rss_kb) {
    std::ifstream fin("/proc/" + std::to_string(pid) + "/status");
    if (!fin) return false;
    std::string line;
    while (std::getline(fin, line)) {
        if (line.rfind("VmRSS:", 0) == 0) {
            std::istringstream iss(line);
            std::string key, unit;
            unsigned long long val;
            iss >> key >> val >> unit; // e.g., "VmRSS:  123456 kB"
            rss_kb = val;
            return true;
        }
    }
    // If VmRSS absent (e.g., kernel threads), treat as 0
    rss_kb = 0;
    return true;
}

// ディスクI/Oバイト数取得
static bool read_proc_io_bytes(pid_t pid, unsigned long long& read_bytes, unsigned long long& write_bytes) {
    std::ifstream fin("/proc/" + std::to_string(pid) + "/io");
    if (!fin) return false;
    std::string line;
    read_bytes = write_bytes = 0;
    while (std::getline(fin, line)) {
        if (line.rfind("read_bytes:", 0) == 0) {
            std::istringstream iss(line);
            std::string key; iss >> key >> read_bytes;
        }
        if (line.rfind("write_bytes:", 0) == 0) {
            std::istringstream iss(line);
            std::string key; iss >> key >> write_bytes;
        }
    }
    return true;
}

// I/Oサンプル
struct IOSample {
    std::unordered_map<pid_t, std::pair<unsigned long long, unsigned long long>> proc_io; // pid -> (read, write)
};
static std::vector<pid_t> list_pids();

static IOSample take_io_sample() {
    IOSample s;
    for (pid_t pid : list_pids()) {
        unsigned long long r = 0, w = 0;
        if (read_proc_io_bytes(pid, r, w)) {
            s.proc_io[pid] = {r, w};
        }
    }
    return s;
}

static std::vector<pid_t> list_pids() {
    std::vector<pid_t> pids;
    for (const auto& entry : fs::directory_iterator("/proc")) {
        if (!entry.is_directory()) continue;
        const std::string name = entry.path().filename().string();
        if (!std::all_of(name.begin(), name.end(), ::isdigit)) continue;
        try {
            long long v = std::stoll(name);
            if (v > 0) pids.push_back(static_cast<pid_t>(v));
        } catch (...) {}
    }
    return pids;
}

static Sample take_sample() {
    Sample s;
    if (!read_first_cpu_line_sum("/proc/stat", s.total_jiffies)) {
        throw std::runtime_error("Failed to read /proc/stat");
    }
    for (pid_t pid : list_pids()) {
        unsigned long long j = 0;
        if (read_proc_stat_jiffies(pid, j)) {
            s.proc_jiffies[pid] = j;
        }
    }
    return s;
}

int main() {
    try {
        // 1st sample
        Sample s1 = take_sample();

        // wait a moment (1s is通常)
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));

        // 2nd sample
        Sample s2 = take_sample();

        const long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
        const double total_delta = static_cast<double>(s2.total_jiffies - s1.total_jiffies);
        if (total_delta <= 0) {
            std::cerr << "Non-positive total jiffies delta. Try increasing the sampling interval.\n";
            return 1;
        }

        // Track max CPU% and max RSS
        struct CpuBest { pid_t pid = -1; std::string name; double cpu_percent = -1.0; } bestCpu;
        struct MemBest { pid_t pid = -1; std::string name; unsigned long long rss_kb = 0; } bestMem;

        // Build union of pids seen at t2 (current) to compute CPU%; memory will use current snapshot
        for (const auto& [pid, j2] : s2.proc_jiffies) {
            auto it = s1.proc_jiffies.find(pid);
            if (it == s1.proc_jiffies.end()) continue; // process appeared after t1; skip (no delta)
            unsigned long long j1 = it->second;
            if (j2 < j1) continue; // wrapped or reset
            double proc_delta = static_cast<double>(j2 - j1);
            double cpu_pct = (proc_delta / total_delta) * 100.0 * std::max<long>(1, ncpu); // like top (can exceed 100 on multi-core)

            // read name and rss now
            std::string name = read_proc_name(pid);
            unsigned long long rss_kb = 0;
            read_proc_rss_kb(pid, rss_kb);

            if (cpu_pct > bestCpu.cpu_percent) {
                bestCpu = { pid, name, cpu_pct };
            }
            if (rss_kb > bestMem.rss_kb) {
                bestMem = { pid, name, rss_kb };
            }
        }

        // It is possible that no process had delta (e.g., extremely idle), fallback: evaluate memory over current pids
        if (bestMem.pid == -1) {
            for (pid_t pid : list_pids()) {
                unsigned long long rss_kb = 0;
                if (!read_proc_rss_kb(pid, rss_kb)) continue;
                if (rss_kb > bestMem.rss_kb) {
                    bestMem.pid = pid;
                    bestMem.name = read_proc_name(pid);
                    bestMem.rss_kb = rss_kb;
                }
            }
        }

        // I/Oサンプリング
        IOSample io1 = take_io_sample();
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));
        IOSample io2 = take_io_sample();

        struct IOBest { pid_t pid = -1; std::string name; unsigned long long delta = 0; } bestIO;

        for (const auto& [pid, io2val] : io2.proc_io) {
            auto it = io1.proc_io.find(pid);
            if (it == io1.proc_io.end()) continue;
            unsigned long long r1 = it->second.first, w1 = it->second.second;
            unsigned long long r2 = io2val.first, w2 = io2val.second;
            unsigned long long delta = (r2 - r1) + (w2 - w1);
            if (delta > bestIO.delta) {
                bestIO = { pid, read_proc_name(pid), delta };
            }
        }

        auto kb_to_mib = [](unsigned long long kb){ return static_cast<double>(kb) / 1024.0; };

        std::cout.setf(std::ios::fixed);
        std::cout << std::setprecision(2);

        if (bestCpu.pid != -1) {
            std::cout << "[Max CPU] PID=" << bestCpu.pid
                      << " NAME=\"" << bestCpu.name << "\""
                      << " CPU%=" << bestCpu.cpu_percent
                      << " (sample=1s, " << std::max<long>(1, sysconf(_SC_NPROCESSORS_ONLN)) << " cores basis)\n";
        } else {
            std::cout << "[Max CPU] No process delta observed. Try a longer sampling interval.\n";
        }

        if (bestMem.pid != -1) {
            std::cout << "[Max RSS] PID=" << bestMem.pid
                      << " NAME=\"" << bestMem.name << "\""
                      << " RSS=" << kb_to_mib(bestMem.rss_kb) << " MiB\n";
        } else {
            std::cout << "[Max RSS] Could not determine VmRSS.\n";
        }

        if (bestIO.pid != -1) {
            std::cout << "[Max IO] PID=" << bestIO.pid
                      << " NAME=\"" << bestIO.name << "\""
                      << " IO=" << bestIO.delta / 1024.0 << " KiB/s\n";
        } else {
            std::cout << "[Max IO] Could not determine IO activity.\n";
        }

        // nethogsコマンドを呼び出す
        std::cout << "\n[NetHogs output]\n";
        if (std::system("which nethogs > /dev/null 2>&1") == 0) {
            int ret = system("nethogs -t -d 1 -c 2");
        } else {
            std::cerr << "Error: 'nethogs' command not found. Please ensure it is installed and in PATH.\n";
        }

        return 0;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
    }
    return 1;
}
