# fpsmon

一个极简的游戏帧数监控工具。屏幕顶端一条横条，显示 FPS、1% low、CPU、GPU、内存占用。

不注入游戏进程、不读游戏内存、不 hook 图形接口。

![效果](docs/preview.png)

## 它和微星小飞机 / RTSS / FPS Monitor 的区别

那些工具都是在游戏进程内部跑一个 DLL，hook 图形接口往画面上画字。代价是：要适配 D3D11 / D3D12 / OpenGL / Vulkan 四套呈现路径、要处理 32/64 位、要装内核驱动读温度、要应付反作弊兼容性。界面上看到的复杂，是这些底层麻烦漏出来的部分。

这个工具在游戏外面。它读 Windows 自带的 ETW 事件流里 `Microsoft-Windows-DXGI` 的 Present 事件，只取其中的**进程 ID** 和**高精度时间戳**两个字段，用来算帧间隔。

游戏进程里没有任何属于它的模块。反作弊扫进程模块扫不到东西，风险等级等同于"开着任务管理器玩游戏"。

## 指标

| 指标 | 含义 |
|---|---|
| FPS | 最近 1 秒的平均帧率，由帧时间累加得出，不是"数帧数" |
| 1% low | 最近 30 秒内，最慢的 1% 帧的平均帧时间换算出的帧率 |
| CPU | 整机 CPU 占用，`GetSystemTimes` 差值 |
| GPU | 显卡 3D 引擎占用，PDH `\GPU Engine(*)\Utilization Percentage` |
| RAM | 物理内存占用，`GlobalMemoryStatusEx` |

1% low 的算法与 CapFrameX 等评测工具一致：窗口内**每一帧**都参与排序，取最慢 1% 的平均，不剔除任何样本。

## 工作原理

```
游戏 (IDXGISwapChain::Present)
      ↓  ETW 事件（系统内核产生，带 QPC 时间戳）
Microsoft-Windows-DXGI provider, EventID 42
      ↓  实时会话订阅，回调里只读 ProcessId + TimeStamp
本程序：按前台窗口进程过滤 → 帧时间序列 → 统计 → Direct2D 绘制到置顶窗口
```

关键技术点：

- **EventID 42** 是实际探测出来的，不是硬编码猜的。仓库里的 `tools/etwtest.cpp` 会同时订阅全部 DXGI 事件并自己跑一个 60fps 呈现循环，验证哪个 ID 与帧数严格 1:1 对应。
- **会话名固定**，启动时先清理同名残留。带进程号的会话名在异常退出后会永久残留，每个残留会话占一个 DXGI 订阅名额，累积几次就再也订阅不上事件源。
- **缓冲必须 64KB**。实测 8KB 会丢掉一半事件（60fps 被读成 30fps），这是 ETW 实时模式的固有行为。
- **显示层鼠标穿透**：`WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW`，窗口过程里 `WM_NCHITTEST` 直接返回 `HTTRANSPARENT`，双保险。

## 直接使用（不用编译）

仓库的 `dist/` 目录里放了现成的构建产物：

- **`dist/fpsmon.exe`** — 单个可执行文件，双击就能跑
- **`dist/FpsMon-v1.0.0.zip`** — 绿色版压缩包，解压到任意位置即可，不写注册表、不留残留

也可以在 [Releases](https://github.com/Gao95277/fpsmon/releases) 页面下载。

## 构建

需要 Visual Studio 2019+ 和 Windows 10 SDK。

用 CMake：

```bash
cmake -B build -A x64
cmake --build build --config Release
```

或者直接用 MSVC 命令行：

```bash
cl /nologo /EHsc /std:c++20 /O2 /DUNICODE /D_UNICODE /utf-8 \
   /Fe:fpsmon.exe src\main.cpp src\overlay.cpp src\frame_source.cpp src\sysinfo.cpp src\llmlog.cpp
```

输出单个 exe，无运行时依赖。

## 使用

双击运行，横条出现在屏幕顶端。托盘图标右键可以：

- 显示 / 隐藏
- 位置：屏幕顶端 / 屏幕底端
- 开机自动启动
- 退出

横条完全不接收鼠标，点击、拖动、滚轮全部穿透到下层窗口。

## 运行日志（默认开启，供人或大模型分析掉帧）

程序启动后自动在 exe 同目录写两份日志，不需要任何参数：

- **`fpsmon_recent.log`** — 滚动保留最近 300 秒，始终只有几十 KB，一次读完就能分析"刚才掉帧"
- **`logs\fpsmon_YYYY-MM-DD.log`** — 当天全量追加

每秒一行，外加事件行，都是纯文本（UTF-8，`\r\n` 换行）：

```
06:01:23 -   GAME  NMS.exe              37332  62.5  22.3   16.0   38.2   98   23   63   7798    2542
06:01:24 DIP GAME  NMS.exe              37332  37.0  22.5   27.1   61.0   98   25   63   7778    2542
06:01:31 -   STALL NMS.exe              37332    --    --     --     --    0    2   63   7778    2542
06:01:43 EVENT switch NMS.exe(37332) -> WorkBuddy.exe(38844)
06:01:44 -   OUT   WorkBuddy.exe        38844    --    --     --     --    3   20   60   1286     242
```

| 列 | 含义 |
|---|---|
| time | 本地时间 HH:MM:SS |
| flag | `-` 正常；`DIP` 该秒帧率低于此前 10 秒中位数 25% 以上，或单帧最慢 ≥50ms 且 ≥3 倍该秒平均帧时间 |
| state | `GAME` 前台窗口正在出帧；`STALL` 前台窗口此前在出帧但已停止出帧（卡死/最小化）；`OUT` 前台窗口不交帧（桌面/普通程序） |
| app / pid | 前台窗口的进程名 / PID（不记录窗口标题） |
| fps / low1 | 最近 1 秒平均帧率 / 30 秒窗口 1% low |
| fms_avg / fms_max | 最近约 1 秒平均帧时间 / 最慢单帧帧时间（毫秒） |
| gpu / cpu / ram | 整机 GPU 3D 引擎 / CPU / 内存占用百分比 |
| vram_ded / vram_shr | 显存专用 / 共享占用合计（MB） |

`EVENT` 行记录：`watch` 开始监视的前台程序、`switch` 前台切换、`exit` 旧前台进程已退出、
`stall` 停止出帧、`resume` 恢复出帧、`start` / `stop` 本程序启停。
文件开头有 `#` 注释说明列含义，按时间顺序读即可：切到桌面后最后几行是 `OUT`，
往上找到最后一段 `GAME` / `STALL` 就是刚才的游戏，再看那几秒的 fps、帧时间、硬件占用。

带 `--stdout` 启动会同时把同样的行打到标准输出，便于被别的程序实时读取。日志只往 exe
所在目录写，不需要管理员权限；目录不可写时静默跳过，不影响横条。

## 已知限制

- **独占全屏看不见**。切分辨率那种真全屏不行，无边框全屏和窗口化正常。
- **数据约 1 秒刷新一次**。ETW 实时会话按秒批量投递事件（`FlushTimer` 最小 1 秒），这是系统侧的节奏。数值本身是逐帧精算的。
- **模拟器里读到的是模拟器输出帧率**，不是游戏内部帧率。模拟器锁 60 输出时，游戏内部掉帧看不出来。
- **GPU 占用走系统通用计数器**，与 Adrenalin / Afterburner 读驱动接口得到的值可能相差几个百分点。
- **多显示器未适配**，只跟随主屏工作区。
- 横条宽度固定 438 逻辑像素，在 1366 宽度的屏幕上占比会偏大。

## 项目结构

```
src/
  main.cpp          入口、托盘、定时刷新
  frame_source.h/cpp ETW 采集
  stats.h           帧时间统计（纯计算）
  sysinfo.h/cpp     CPU / GPU / 内存 / 显存采样
  llmlog.h/cpp      运行日志（每秒一行 + 事件行，滚动 + 按天全量）
  overlay.h/cpp     置顶透明窗口 + Direct2D 绘制
  app.rc / app.ico  应用图标（托盘 / 窗口 / exe 共用，资源 ID 1）
tools/
  probe.cpp         枚举 DXGI provider 的全部事件
  etwtest.cpp       验证事件 ID 与帧数的一一对应关系
  minitest.cpp      隔离测试采集层
  shot.cpp          屏幕截取（调试用）
  mkshortcut.cpp    创建快捷方式（安全策略禁用 COM 时的备选）
  mkicon.py         生成 app.ico（纯标准库，SDF 抗锯齿，多尺寸独立渲染）
```

## 许可

MIT
