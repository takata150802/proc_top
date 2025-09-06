#include <bits/stdc++.h>
#include <filesystem>
#include <thread>
#include <chrono>
#include <unistd.h>

namespace fs = std::filesystem;

// CPUサンプル情報
struct Sample {
    unsigned long long total_jiffies = 0; // 全CPUモードの合計jiffies
    std::unordered_map<pid_t, unsigned long long> proc_jiffies; // pid -> (utime+stime)
};

// I/Oサンプル情報
struct IOSample {
    std::unordered_map<pid_t, std::pair<unsigned long long, unsigned long long>> proc_io; // pid -> (read, write)
};

// プロセスID一覧を取得
static std::vector<pid_t> list_pids() {
    std::vector<pid_t> pids;
    for (const auto& entry : fs::directory_iterator("/proc")) {
        if (!entry.is_directory()) continue;
        const std::string& name = entry.path().filename().string();
        if (!std::all_of(name.begin(), name.end(), ::isdigit)) continue;
        try {
            long long v = std::stoll(name);
            if (v > 0) pids.push_back(static_cast<pid_t>(v));
        } catch (...) {}
    }
    return pids;
}

// /proc/statから全CPUのjiffies合計を取得
static bool read_first_cpu_line_sum(const std::string& path, unsigned long long& sum) {
    std::ifstream fin(path);
    if (!fin) return false;
    std::string line;
    if (!std::getline(fin, line)) return false;
    std::istringstream iss(line);
    std::string cpu;
    iss >> cpu;
    if (cpu.rfind("cpu", 0) != 0) return false;
    sum = 0;
    unsigned long long x;
    while (iss >> x) sum += x;
    return true;
}

// /proc/[pid]/statからutime+stimeを取得
static bool read_proc_stat_jiffies(pid_t pid, unsigned long long& j) {
    std::string path = "/proc/" + std::to_string(pid) + "/stat";
    std::ifstream fin(path);
    if (!fin) return false;
    std::string content;
    std::getline(fin, content);
    if (content.empty()) return false;

    size_t l = content.find('(');
    size_t r = content.rfind(')');
    if (l == std::string::npos || r == std::string::npos || r <= l) return false;

    std::string before = content.substr(0, l);
    std::string after  = content.substr(r+2);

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
    if (fields.size() <= 13) return false;
    try {
        unsigned long long utime = std::stoull(fields[12]);
        unsigned long long stime = std::stoull(fields[13]);
        j = utime + stime;
    } catch (...) { return false; }
    return true;
}

// プロセス名を取得
static std::string read_proc_name(pid_t pid) {
    // /proc/[pid]/comm優先
    {
        std::ifstream fin("/proc/" + std::to_string(pid) + "/comm");
        if (fin) {
            std::string name;
            std::getline(fin, name);
            if (!name.empty()) return name;
        }
    }
    // /proc/[pid]/cmdline
    {
        std::ifstream fin("/proc/" + std::to_string(pid) + "/cmdline");
        if (fin) {
            std::string cmd;
            std::getline(fin, cmd, '\0');
            if (!cmd.empty()) return cmd;
        }
    }
    // /proc/[pid]/statから取得
    std::ifstream fin("/proc/" + std::to_string(pid) + "/stat");
    if (fin) {
        std::string s; std::getline(fin, s);
        auto l = s.find('('), r = s.rfind(')');
        if (l != std::string::npos && r != std::string::npos && r > l+1)
            return s.substr(l+1, r-l-1);
    }
    return std::string{};
}

// /proc/[pid]/statusからVmRSS(kB)を取得
static bool read_proc_rss_kb(pid_t pid, unsigned long long& rss_kb) {
    std::ifstream fin("/proc/" + std::to_string(pid) + "/status");
    if (!fin) return false;
    std::string line;
    while (std::getline(fin, line)) {
        if (line.rfind("VmRSS:", 0) == 0) {
            std::istringstream iss(line);
            std::string key, unit;
            unsigned long long val;
            iss >> key >> val >> unit;
            rss_kb = val;
            return true;
        }
    }
    rss_kb = 0;
    return true;
}

// /proc/[pid]/ioからread_bytes, write_bytesを取得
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

// I/Oサンプルを取得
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

// CPUサンプルを取得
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

// メイン処理
int main() {
    try {
        constexpr int sample_interval_ms = 1000;

        // CPU・メモリサンプリング
        Sample s1 = take_sample();
        std::this_thread::sleep_for(std::chrono::milliseconds(sample_interval_ms));
        Sample s2 = take_sample();

        const long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
        const double total_delta = static_cast<double>(s2.total_jiffies - s1.total_jiffies);
        if (total_delta <= 0) {
            std::cerr << "全体jiffies差分が0以下です。サンプリング間隔を長くしてください。\n";
            return 1;
        }

        struct CpuBest { pid_t pid = -1; std::string name; double cpu_percent = -1.0; } bestCpu;
        struct MemBest { pid_t pid = -1; std::string name; unsigned long long rss_kb = 0; } bestMem;

        // 2回目サンプル時点のプロセスでループ
        for (const auto& [pid, j2] : s2.proc_jiffies) {
            auto it = s1.proc_jiffies.find(pid);
            if (it == s1.proc_jiffies.end()) continue;
            unsigned long long j1 = it->second;
            if (j2 < j1) continue;
            double proc_delta = static_cast<double>(j2 - j1);
            double cpu_pct = (proc_delta / total_delta) * 100.0 * std::max<long>(1, ncpu);

            std::string name = read_proc_name(pid);
            unsigned long long rss_kb = 0;
            if (!read_proc_rss_kb(pid, rss_kb)) continue;

            if (cpu_pct > bestCpu.cpu_percent) {
                bestCpu = { pid, name, cpu_pct };
            }
            if (rss_kb > bestMem.rss_kb) {
                bestMem = { pid, name, rss_kb };
            }
        }

        // メモリ最大プロセスが見つからなかった場合、全プロセスで再検索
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

        // ディスクI/Oサンプリング
        IOSample io1 = take_io_sample();
        std::this_thread::sleep_for(std::chrono::milliseconds(sample_interval_ms));
        IOSample io2 = take_io_sample();

        struct IOBest { pid_t pid = -1; std::string name; unsigned long long delta = 0; } bestIO;

        for (const auto& [pid, io2val] : io2.proc_io) {
            auto it = io1.proc_io.find(pid);
            if (it == io1.proc_io.end()) continue;
            unsigned long long r1 = it->second.first, w1 = it->second.second;
            unsigned long long r2 = io2val.first, w2 = io2val.second;
            unsigned long long delta = (r2 > r1 ? r2 - r1 : 0) + (w2 > w1 ? w2 - w1 : 0);
            if (delta > bestIO.delta) {
                bestIO = { pid, read_proc_name(pid), delta };
            }
        }

        auto kb_to_mib = [](unsigned long long kb){ return static_cast<double>(kb) / 1024.0; };

        std::cout.setf(std::ios::fixed);
        std::cout << std::setprecision(2);

        // 最大CPUプロセス出力
        if (bestCpu.pid != -1) {
            std::cout << "[Max CPU] PID=" << bestCpu.pid
                      << " NAME=\"" << bestCpu.name << "\""
                      << " CPU%=" << bestCpu.cpu_percent
                      << " (sample=1s, " << std::max<long>(1, ncpu) << " cores basis)\n";
        } else {
            std::cout << "[Max CPU] プロセスの差分が観測されませんでした。サンプリング間隔を長くしてください。\n";
        }

        // 最大メモリプロセス出力
        if (bestMem.pid != -1) {
            std::cout << "[Max RSS] PID=" << bestMem.pid
                      << " NAME=\"" << bestMem.name << "\""
                      << " RSS=" << kb_to_mib(bestMem.rss_kb) << " MiB\n";
        } else {
            std::cout << "[Max RSS] VmRSSの取得に失敗しました。\n";
        }

        // 最大ディスクI/Oプロセス出力
        if (bestIO.pid != -1) {
            std::cout << "[Max IO] PID=" << bestIO.pid
                      << " NAME=\"" << bestIO.name << "\""
                      << " IO=" << bestIO.delta / 1024.0 << " KiB/s\n";
        } else {
            std::cout << "[Max IO] I/Oアクティビティの取得に失敗しました。\n";
        }

        // nethogsコマンドの呼び出し
        std::cout << "\n[NetHogs output]\n";
        int ret = std::system("nethogs -t -d 1 -c 2");
        if (ret == -1) {
          std::cerr << "nethogs(1)コマンドの起動に失敗しました。" << std::endl;
        } else if (WIFEXITED(ret) && WEXITSTATUS(ret) != 0) {
          std::cerr << "nethogs(1)コマンドがエラー終了しました。" << std::endl;
        }

        return 0;
    } catch (const std::exception& e) {
        std::cerr << "エラー: " << e.what() << "\n";
    }
    return 1;
}
