// llmlog.h - 给人和大模型读的运行日志
// 每秒一行（帧率/帧时间/硬件）+ 事件行（前台切换/退出/停止出帧/恢复），
// 滚动保留最近 300 秒到 fpsmon_recent.log，同时按天全量追加到 logs\fpsmon_YYYY-MM-DD.log。
// 只读系统已有的计数器与前台窗口信息，不接触任何其他进程。
#pragma once
#include <windows.h>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <utility>
#include <vector>

struct LlmTick
{
    DWORD  fgPid = 0;          // 当前前台窗口的进程 ID
    bool   valid = false;      // 前台窗口正在出帧（FrameStats 有效）
    double fps = 0.0;
    double low1 = 0.0;
    double frameMs = 0.0;      // 最近约 1 秒平均帧时间
    double maxFrameMs = 0.0;   // 最近约 1 秒最慢单帧帧时间
    double cpu = 0.0;          // 百分比
    double gpu = -1.0;         // 百分比，负数=无效
    double ram = 0.0;          // 百分比
    double vramDedMb = -1.0;   // 显存专用 MB，负数=无效
    double vramShrMb = -1.0;   // 显存共享 MB，负数=无效
    int64_t nowQpc = 0;
    int64_t qpcFreq = 10000000;
};

class LlmLog
{
public:
    void Init(bool toStdout);
    void Shutdown();
    void Tick(const LlmTick& t);

private:
    struct Entry { uint64_t ms; std::string line; };

    std::string ResolveName(DWORD pid);
    void AddLines(const std::vector<std::string>& lines, uint64_t nowMs);
    void FlushRecent();

    bool inited_ = false;
    bool stdout_ = false;
    bool dirty_ = false;
    bool started_ = false;
    std::wstring dir_;
    std::string curDay_;
    std::deque<Entry> recent_;
    uint64_t lastRowMs_ = 0;

    DWORD curPid_ = 0;
    std::string curName_;
    DWORD lastPresentPid_ = 0;
    std::string prevState_;
    std::map<DWORD, std::string> nameCache_;
    std::deque<std::pair<uint64_t, double>> fpsHist_;   // 当前 GAME 连续段最近若干秒的 fps，用于 DIP 判定
};
