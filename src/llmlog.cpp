// llmlog.cpp - 给人和大模型读的运行日志（实现）
#include "llmlog.h"
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {

constexpr uint64_t kRecentKeepMs = 300000;    // 滚动保留最近 300 秒
constexpr uint64_t kRowIntervalMs = 1000;     // 每秒一行

const char* const kHeader[] = {
    "# FpsMon 日志 v1 — 每秒一行 + 事件行，供人和大模型阅读",
    "# 列: time(HH:MM:SS) flag state app pid fps low1 fms_avg fms_max gpu% cpu% ram% vram_ded_MB vram_shr_MB",
    "# state: GAME=前台窗口正在出帧 | STALL=前台窗口此前在出帧但已停止出帧(卡死/最小化) | OUT=前台窗口不交帧(桌面/普通程序)",
    "# flag: '-'=正常 | 'DIP'=该秒帧率低于此前10秒中位数25%以上，或单帧最慢>=50ms且>=3倍该秒平均帧时间",
    "# 无帧时 fps/low1/fms_* 记 '--'；gpu 无效记 '--'；vram 无效记 '--'",
    "# EVENT 行: watch=开始监视的前台程序 switch=前台切换 exit=旧前台进程已退出 stall=停止出帧 resume=恢复出帧 start/stop=本程序启停",
    "# fpsmon_recent.log 只保留最近 300 秒；完整历史在 logs\\fpsmon_YYYY-MM-DD.log",
};

std::wstring ExeDir()
{
    wchar_t path[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return L".";
    std::wstring s(path, n);
    size_t pos = s.find_last_of(L"\\/");
    return pos == std::wstring::npos ? L"." : s.substr(0, pos);
}

std::string ToUtf8(const std::wstring& w)
{
    if (w.empty()) return std::string();
    int need = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (need <= 0) return std::string();
    std::string s((size_t)need, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), need, nullptr, nullptr);
    return s;
}

// 进程是否已退出。pid 为空/无效也视为退出。
bool ProcessGone(DWORD pid)
{
    if (pid == 0) return true;
    HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return GetLastError() == ERROR_INVALID_PARAMETER;
    bool gone = WaitForSingleObject(h, 0) == WAIT_OBJECT_0;
    CloseHandle(h);
    return gone;
}

std::string TimeStr(const SYSTEMTIME& st)
{
    char b[16];
    snprintf(b, sizeof(b), "%02u:%02u:%02u", st.wHour, st.wMinute, st.wSecond);
    return b;
}

std::string DateStr(const SYSTEMTIME& st)
{
    char b[16];
    snprintf(b, sizeof(b), "%04u-%02u-%02u", st.wYear, st.wMonth, st.wDay);
    return b;
}

std::string EvLine(const SYSTEMTIME& st, const char* kind, const std::string& detail)
{
    return TimeStr(st) + " EVENT " + kind + " " + detail;
}

std::string F1(double v)
{
    char b[32];
    snprintf(b, sizeof(b), "%.1f", v);
    return b;
}

std::string F0(double v)
{
    if (v < 0.0) v = 0.0;
    char b[32];
    snprintf(b, sizeof(b), "%.0f", v);
    return b;
}

std::string FitApp(std::string s)
{
    if (s.size() > 20) s.resize(20);
    return s;
}

} // namespace

std::string LlmLog::ResolveName(DWORD pid)
{
    if (pid == 0) return "(none)";
    auto it = nameCache_.find(pid);
    if (it != nameCache_.end()) return it->second;
    std::string name = "?";
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (h) {
        wchar_t path[1024]{};
        DWORD sz = 1024;
        if (QueryFullProcessImageNameW(h, 0, path, &sz) && sz > 0) {
            std::wstring w(path, sz);
            size_t p = w.find_last_of(L"\\/");
            name = ToUtf8(p == std::wstring::npos ? w : w.substr(p + 1));
            if (name.empty()) name = "?";
        }
        CloseHandle(h);
    }
    nameCache_[pid] = name;
    return name;
}

void LlmLog::AddLines(const std::vector<std::string>& lines, uint64_t nowMs)
{
    if (lines.empty()) return;

    std::string block;
    for (auto& l : lines) {
        recent_.push_back({ nowMs, l });
        block += l;
        block += "\r\n";
        if (stdout_) { fputs(l.c_str(), stdout); fputc('\n', stdout); }
    }
    if (stdout_) fflush(stdout);
    while (!recent_.empty() && recent_.front().ms + kRecentKeepMs < nowMs) recent_.pop_front();

    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t path[MAX_PATH * 2];
    swprintf_s(path, L"%s\\logs\\fpsmon_%04u-%02u-%02u.log",
               dir_.c_str(), st.wYear, st.wMonth, st.wDay);
    bool fresh = GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES;
    FILE* f = nullptr;
    if (_wfopen_s(&f, path, L"ab") == 0 && f) {
        if (fresh) {
            std::string hd;
            for (auto h : kHeader) { hd += h; hd += "\r\n"; }
            fwrite(hd.data(), 1, hd.size(), f);
        }
        fwrite(block.data(), 1, block.size(), f);
        fclose(f);
    }
    dirty_ = true;
    FlushRecent();
}

void LlmLog::FlushRecent()
{
    if (!dirty_) return;
    std::string out;
    for (auto h : kHeader) { out += h; out += "\r\n"; }
    out += "# date=" + curDay_ + "\r\n";
    for (auto& e : recent_) { out += e.line; out += "\r\n"; }

    std::wstring tmp = dir_ + L"\\fpsmon_recent.tmp";
    std::wstring dst = dir_ + L"\\fpsmon_recent.log";
    FILE* f = nullptr;
    if (_wfopen_s(&f, tmp.c_str(), L"wb") != 0 || !f) return;
    fwrite(out.data(), 1, out.size(), f);
    fclose(f);
    if (MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING)) dirty_ = false;
}

void LlmLog::Init(bool toStdout)
{
    stdout_ = false;
    if (toStdout) {
        HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
        if (h == nullptr || h == INVALID_HANDLE_VALUE) {
            if (AttachConsole(ATTACH_PARENT_PROCESS)) {
                FILE* f = nullptr;
                freopen_s(&f, "CONOUT$", "w", stdout);
            }
        }
        h = GetStdHandle(STD_OUTPUT_HANDLE);
        stdout_ = (h != nullptr && h != INVALID_HANDLE_VALUE);
    }

    dir_ = ExeDir();
    CreateDirectoryW((dir_ + L"\\logs").c_str(), nullptr);

    SYSTEMTIME st{};
    GetLocalTime(&st);
    curDay_ = DateStr(st);
    std::vector<std::string> lines;
    lines.push_back(EvLine(st, "start", "fpsmon pid=" + std::to_string(GetCurrentProcessId()) + " log_dir=" + ToUtf8(dir_)));
    inited_ = true;
    started_ = false;
    prevState_.clear();
    lastPresentPid_ = 0;
    fpsHist_.clear();
    nameCache_.clear();
    recent_.clear();
    lastRowMs_ = 0;
    AddLines(lines, GetTickCount64());
}

void LlmLog::Shutdown()
{
    if (!inited_) return;
    SYSTEMTIME st{};
    GetLocalTime(&st);
    AddLines({ EvLine(st, "stop", "fpsmon") }, GetTickCount64());
    inited_ = false;
}

void LlmLog::Tick(const LlmTick& t)
{
    if (!inited_) return;
    const uint64_t nowMs = GetTickCount64();
    SYSTEMTIME st{};
    GetLocalTime(&st);
    std::string day = DateStr(st);
    std::vector<std::string> newLines;

    if (day != curDay_) { curDay_ = day; newLines.push_back("# date=" + curDay_); }

    // --- 前台进程变化 / 旧进程退出 ---
    if (!started_) {
        started_ = true;
        curPid_ = t.fgPid;
        curName_ = ResolveName(curPid_);
        newLines.push_back(EvLine(st, "watch", curName_ + "(" + std::to_string(curPid_) + ")"));
        prevState_.clear();
        fpsHist_.clear();
    } else if (t.fgPid != curPid_) {
        DWORD oldPid = curPid_;
        std::string oldName = curName_;
        std::string newName = ResolveName(t.fgPid);
        newLines.push_back(EvLine(st, "switch",
            oldName + "(" + std::to_string(oldPid) + ") -> " +
            newName + "(" + std::to_string(t.fgPid) + ")"));
        if (oldPid != 0 && ProcessGone(oldPid)) {
            newLines.push_back(EvLine(st, "exit", oldName + "(" + std::to_string(oldPid) + ")"));
        }
        curPid_ = t.fgPid;
        curName_ = newName;
        fpsHist_.clear();
    }

    // --- 状态：GAME / STALL / OUT ---
    const char* state;
    if (t.valid) {
        state = "GAME";
        lastPresentPid_ = curPid_;
    } else if (curPid_ != 0 && curPid_ == lastPresentPid_) {
        state = "STALL";
    } else {
        state = "OUT";
    }
    if (prevState_ != state) {
        const std::string who = curName_ + "(" + std::to_string(curPid_) + ")";
        if (!prevState_.empty()) {
            if (prevState_ == "STALL" && strcmp(state, "GAME") == 0) newLines.push_back(EvLine(st, "resume", who));
            else if (strcmp(state, "STALL") == 0) newLines.push_back(EvLine(st, "stall", who));
        }
        prevState_ = state;
    }

    // --- 每秒一行 ---
    if (lastRowMs_ == 0) lastRowMs_ = nowMs;
    if (nowMs - lastRowMs_ >= kRowIntervalMs) {
        // 按固定节拍推进（定时器抖动时补上，不丢秒）；长时间挂起后直接对齐当前时刻
        if (nowMs - lastRowMs_ > 5000) lastRowMs_ = nowMs;
        else { do { lastRowMs_ += kRowIntervalMs; } while (nowMs - lastRowMs_ >= kRowIntervalMs); }
        bool dip = false;
        const bool game = strcmp(state, "GAME") == 0;
        if (game) {
            while (!fpsHist_.empty() && fpsHist_.front().first + 15000 < nowMs) fpsHist_.pop_front();
            if (fpsHist_.size() >= 3) {
                std::vector<double> v;
                v.reserve(fpsHist_.size());
                for (auto& p : fpsHist_) v.push_back(p.second);
                std::sort(v.begin(), v.end());
                double median = v[v.size() / 2];
                if (median >= 15.0 && t.fps < 0.75 * median) dip = true;
            }
            if (t.maxFrameMs >= 50.0 && t.frameMs > 0.0 && t.maxFrameMs >= 3.0 * t.frameMs) dip = true;
            fpsHist_.push_back({ nowMs, t.fps });
            if (fpsHist_.size() > 30) fpsHist_.pop_front();
        } else {
            fpsHist_.clear();
        }

        const std::string dash = "--";
        const std::string fpsS = t.valid ? F1(t.fps) : dash;
        const std::string low1S = t.valid ? F1(t.low1) : dash;
        const std::string fmsAvgS = t.valid ? F1(t.frameMs) : dash;
        const std::string fmsMaxS = t.valid ? F1(t.maxFrameMs) : dash;
        const std::string gpuS = t.gpu >= 0.0 ? F0(t.gpu) : dash;
        const std::string cpuS = F0(t.cpu);
        const std::string ramS = F0(t.ram);
        const std::string vramDedS = t.vramDedMb >= 0.0 ? F0(t.vramDedMb) : dash;
        const std::string vramShrS = t.vramShrMb >= 0.0 ? F0(t.vramShrMb) : dash;

        char buf[512];
        snprintf(buf, sizeof(buf),
                 "%s %-3s %-5s %-20s %5lu %5s %5s %6s %6s %4s %4s %4s %6s %6s",
                 TimeStr(st).c_str(), dip ? "DIP" : "-", state, FitApp(curName_).c_str(),
                 (unsigned long)curPid_, fpsS.c_str(), low1S.c_str(), fmsAvgS.c_str(), fmsMaxS.c_str(),
                 gpuS.c_str(), cpuS.c_str(), ramS.c_str(), vramDedS.c_str(), vramShrS.c_str());
        newLines.push_back(buf);
    }

    if (!newLines.empty()) AddLines(newLines, nowMs);
}
