# 播放器响应与回归验证

2026-12-26 在 Ubuntu 22.04、Qt 6.9.3、FFmpeg 9.0.1 环境测量。比较基线为
`9ba25b3`。下文保留 Qt、Slint 和播放核心的历史测量，测试数量对应当时的工作区。
当前 Rust 窗口测试使用 Slint。历史数据不能直接代表当前构建的性能。

## 发布程序加固验收

在仓库根目录构建 Release 版，使用 Python 3 检查当前平台的可执行文件。
检查器遇到工具缺失、无法识别的输出或缺少保护时返回非零状态。

| 平台 | 所需工具 | 验收条件 |
|---|---|---|
| Linux | GNU `readelf` | PIE、不可执行栈、GNU RELRO 和立即绑定 |
| macOS | Xcode `otool` | 各架构均为 PIE 可执行文件，未请求可执行栈 |
| Windows x64 | Visual Studio 开发者终端中的 `dumpbin` | 动态基址、高熵地址空间、DEP、CFG 标志及函数表 |

```sh
python3 tests/test_verify_hardening.py
python3 tests/verify_hardening.py build-release/MusicPlayer
python3 tests/verify_hardening.py target/release/musicplayer-slint
```

macOS 传入 `build-macos/MusicPlayer.app/Contents/MacOS/MusicPlayer`。
Windows 用 `python` 执行脚本，传入 `build-windows/Release/MusicPlayer.exe`
或 `target/release/musicplayer-slint.exe`。Rust 发布构建使用
`cargo --config rust/release.toml build --release --locked`。

Qt 的播放器和测试共用 `musicplayer_options`。配置参考
[OpenSSF 编译加固指南](https://best.openssf.org/Compiler-Hardening-Guides/Compiler-Options-Hardening-Guide-for-C-and-C%2B%2B.html)。
Linux 在 Release、RelWithDebInfo 和 MinSizeRel 中使用探测通过的 glibc FORTIFY 级别，
优先 3，回退到 2。未优化的 Debug 不主动设置该宏。需要带调试符号的优化构建时使用 RelWithDebInfo。
使用 libstdc++ 时启用断言，支持快速检查且未启用加固的 libc++ 使用 FAST 模式。

若要单独评估寄存器清零，请在另一构建目录加入 `-DENABLE_ZERO_CALL_USED_REGS=ON`。
该选项默认关闭，要求编译器支持 `-fzero-call-used-regs=used-gpr`。
按下一节对照相同曲库、播放路径和构建类型。二进制检查只覆盖表中的属性，
无法证明每个函数都插入了检查，也不涵盖单独构建的 FFmpeg、Qt、SDL 或其他依赖。

## Qt 和 Slint 同机对照

在 Linux 仓库根目录运行两个发布版。安装 Xvfb、xauth、xdotool、D-Bus、PulseAudio、
ALSA 的 PulseAudio 插件和 Python 的 Xlib、Pillow、psutil。脚本为每个测试场景创建独立的
X11 会话、音频服务和临时曲库，结束后自动删除临时文件。

```sh
/usr/bin/python3 -B tests/benchmark_player.py --qt build/MusicPlayer \
    --slint target/release/musicplayer-slint --rounds 5
```

也可以只指定一个程序，用 `--case` 选择下表中的场景。默认运行全部场景。
脚本逐轮交换两版顺序，在标准输出写入每轮样本和最后的 JSON 汇总。
默认曲库为十万首，`--tracks 500000` 可将启动和三组曲库场景改为五十万首。
可用 `taskset` 将两版限制在同一组核心上。内核提供 `cpu_core` 和 `cpu_atom`
列表时，也可用 `--cpu-class performance` 或 `--cpu-class efficiency` 在允许范围内选核。

按同机基线设置上限，下面的数值仅作示例。每个 `--limit` 检查一项汇总统计，
支持 `median`、`p95`、`p99` 和 `max`。指标缺失或超限时，脚本在最后一行 JSON 的
`errors` 中列出原因并以非零状态退出。`cpus` 记录实际允许使用的逻辑核。

```sh
/usr/bin/python3 -B tests/benchmark_player.py --slint target/release/musicplayer-slint \
    --case offline --tracks 500000 --rounds 10 \
    --limit slint.offline.wide_ms.p95=150 --limit slint.offline.resize_ms.p99=60 \
    --limit slint.offline.filtered_anon_mib.median=180
```

| 场景 | 样本和计时方式 |
| --- | --- |
| `startup` | 依次测量新配置空库首次启动（`fresh_ms`）、写入离线长路径曲库后的启动（`ready_ms`）和运行两秒退出后再次启动（`restart_ms`）。 |
| `playback` | 用两个合成 WAV 测切歌、点击跳转、拖动后回跳。从双击的第二次按下、点击或拖动松手，到虚拟声卡收到目标电平。另测空闲、播放歌词和暂停三秒后的 CPU。 |
| `lyrics` | 以实际出声为起点，分段测量收起面板、静态歌词、逐字高亮、滚动和长句折行。打开面板计时到歌词区域出现文字。 |
| `controls` | 切换八次主题，计时到目标颜色出现。播放时展开和收起歌词各五次，校验窗口宽度，展开时还检查歌词区域有文字。 |
| `import` | 导入 12,000 个合成 WAV，在时长扫描结束前最多调整窗口二十次，记录 `import_resize_ms`，并核对全部时长已写入。Qt 通过文件选择器导入，Slint 通过启动参数导入，适合比较窗口响应，导入起点不同。 |
| `library` | 使用离线短路径和短标签。 |
| `offline` | 使用绝对路径和重复的长歌手、专辑标签，目录离线。 |
| `online` | 使用与 `offline` 相同的路径和标签，为每首歌创建一个空文件。测量从启动到目录快照写入的时间并校验文件数。搜索和调整窗口后，再测量文件改名到数据库更新的时间，检查曲目 ID、歌单位置和条目总数。此场景不测解码，运行前需为临时目录留足文件节点。 |

从创建进程到标题、播放控件和歌单工具栏出现为启动耗时。全程保留系统文件缓存。
CPU 以一个逻辑核为 100%。播放和歌词两组分别统计主线程（`main`）、按线程名识别的
SDL 或 CPAL 输出线程（`output`）和其余线程（`other`）。只有采样首尾都存在的线程
才计入分组，分组合计可能与进程总量不同。
播放组的 `interaction_main_ms` 记录十轮切歌、点击跳转和拖动期间主线程累计占用的 CPU 时间。
每次操作到出声的延迟单独统计。随后展开歌词，等待 600 毫秒，再采样四秒。
歌词组在最后四秒轮询面板像素。
`change_ms` 包含画面停留时间，`scroll_change_ms` 只统计滚动开始后 350 毫秒内的相邻画面变化。像素采样约每 5 毫秒一次，无法精确测量显示器帧率。

三组曲库都记录搜索前的进程 PSS、匿名 PSS 和截至此时的峰值 RSS（`VmHWM`），单位 MiB。
查询在匹配 50% 和 5% 的条目之间切换，计时到前两行像素均符合预期。
最后一次筛选完成后记录匿名 PSS（`filtered_anon_mib`）及其相对搜索前的增量
（`search_growth_mib`）。增量包含搜索索引、列表模型和分配器保留的内存。
清空查询后，脚本先核对前两行恢复原样，再等待 450 毫秒记录 `cleared_anon_mib`。
窗口宽度在 540 和 680 像素之间切换，计时到尺寸和标题栏按钮都更新。
切歌、点击跳转、拖动、两种搜索和调整宽度每轮各十次。汇总给出中位数、范围、P95 和 P99。
少于一百个样本时，按最近秩法计算的 P99 就是最大值。要观察尾部延迟，建议至少跑十轮。

## 验证结果

Linux Release 版 Qt 通过 158 项 CTest。Rust 工作区通过 34 项测试，包含需音频设备的用例和
手动响应基准。额外长测覆盖 8 组属性，各 1,024 次随机输入。Qt 和 Slint 各完成
36 步操作及重启核对，Slint 通过托盘和播放会话测试。
首次播放验收中虚拟声卡输出过一次 ALSA I/O 警告，断言通过，完整复跑未再出现。
本轮未验证实体声卡。版面、功能与线程行为仍可能有未覆盖的情况。

## 按键到画面

在 Xvfb 中使用 XTest 向应用窗口发送回车，切换播放模式。每次启动先校准四种图标，
计时直到目标区域像素和对应模式吻合，退出时再读 SQLite 核对最终状态。
每版每个界面 5 次启动，每次 21 个按键，取每次中位数再取中位数。新旧交替执行，
四个界面并行，各用独立显示和数据目录。Cargo 调试构建，空曲库。

| 界面 | 原耗时 ms | 现耗时 ms | 提速 |
| --- | ---: | ---: | ---: |
| Slint | 74.00 | 18.21 | 4.1 倍 |

以上覆盖一个可见操作。Xvfb 不包括物理显示器、桌面合成器和扬声器延迟。
Qt 本轮未得出同条件加速比。不能据此声称所有日常操作提速 100 倍。

## 大曲库操作

Release 测试通过公开的 Player 接口发送命令，每步等待预期快照。SQLite 中两个歌单各一万首，
顺序为切换歌单、搜索歌手、清空搜索、静音、取消静音、循环播放模式。查询逐轮变化，
每次各命中 100 首。配对运行 7 次，先后顺序交替。每次单列首轮，随后算 40 轮平均值，
再取 7 次中位数。计时不含启动、音频设备与绘制，未开始播放。

| 路径 | 原耗时 | 现耗时 | 变化 |
| --- | ---: | ---: | ---: |
| 首轮六步 | 14.855 ms | 3.355 ms | 快 4.4 倍 |
| 其中首次搜索 | 2.952 ms | 3.244 ms | 慢 9.9% |
| 预热后六步 | 4,949 µs | 51.85 µs | 快 95.4 倍 |
| 其中预热搜索 | 2,610 µs | 44.10 µs | 快 59.2 倍 |

先前另一组仅统计预热操作的测试约为 120 倍。调度和系统负载会影响微秒级测量。
首次搜索按需构造小写字段索引，额外内存随可搜索文本及歌单条目数增长。列表和搜索结果共享
曲目信息。曲库更新使索引失效，分组切换使曲库索引失效。空闲时切换模式无需预建播放队列。
Rust 的 Branch.tracks 与 Snapshot.tracks 现使用 TrackList，即 `Arc<[Arc<Track>]>`。
直接构造这些类型的外部代码需要同步调整。
核心发布快照后发出通知，单个界面最多积压一个刷新请求。进度仍由核心定期更新。

## 2026-12-28 Rust 音乐库搜索与空闲刷新

在 Linux 上用相同的 Release 配置和测试数据交替运行五组，对比 `a104354` 和 `9014d2f`。
四个歌单各包含同样的 1 万首歌曲。等目录刷新完成再打开音乐库，连续输入 41 个不同的歌手名，
每次核对命中的 100 首歌曲。下表给出五组的中位数和范围。预热后每组先取 40 次查询排序后的第 21 个值。

| 命令入队到可读取结果 | 优化前 | 优化后 |
|---|---:|---:|
| 首次搜索 | 6.143 ms，6.124 至 6.550 | 1.188 ms，1.177 至 1.234 |
| 预热后搜索 | 73 µs，72 至 81 | 16 µs，15 至 22 |

另用 GDB 计数。音乐库页跳过隐藏歌单后，构建索引从 5 次减到 1 次，查询索引从 205 次减到 41 次。
切回歌单页时仍按当前关键词筛选。歌单重叠较少时，省去的工作也较少。计时不含前端输入延迟和绘制。
Slint 使用真实窗口回放音乐库和歌单搜索，核对回车定位、多选及播放结果。

复测时把 `9014d2f` 的 `rust/core/tests/response.rs` 复制到基线，分别使用独立的 Cargo 构建目录。

```sh
cargo test --release --locked -p player-core --test response library_search -- --ignored --nocapture
```

空曲库启动后静置 450 毫秒，清空启动通知，接着观察两秒，再切换静音核对响应。
对比 `ec5d854` 和 `9e60898` 的五组交替测试，核心通知从 21 至 22 次降至每组 0 次。
从 `c789b9f` 起，暂停时仍每 100 毫秒检查音频设备，正常情况下跳过进度通知。通知次数不能换算成整机 CPU 占用。

## 2026-12-29 Rust 大歌单移除与撤销

Linux Release 构建，比较播放核心的 `d960b4f` 和 `2578ca7`。
临时曲库包含 1 万首歌和 40 个歌单，
每个歌单 1,000 首，每首歌出现在 4 个歌单。机器上同时有其他构建任务，新旧版本运行五组，每组交换先后顺序。
每组先预热一次，再测 11 次移除和撤销。表中是五组中位数的中位数，括号中是组间范围，单位为毫秒。

| 测量路径 | 优化前 | 优化后 |
|---|---:|---:|
| 共享核心移除 | 28.74（28.16–30.46） | 9.56（9.27–10.02） |
| 共享核心撤销 | 27.55（26.99–29.85） | 9.52（9.38–10.11） |

核心测试在目录扫描结束后计时，从发送命令到读取新快照，逐轮改变移除位置。
另用 GDB 跟踪 SQLite 语句，12 次移除和 12 次撤销每次读取的歌单数从 40 降到 1。
跨歌单移动会刷新源和目标歌单。音乐库移除或检测到其他窗口写入时仍做全量同步。

复测时可以另用 Slint 窗口测量从按键到列表更新的延迟。窗口测试需要 Xvfb、xdotool、Pillow 和 Python Xlib。

```sh
cargo test --release --locked -p player-core --test response playlist_edit -- --ignored --nocapture
cargo build --release --locked
TMPDIR=/dev/shm /usr/bin/python3 -B tests/benchmark_playlist.py target/release/musicplayer-slint
```

## 2026-12-30 Slint 歌单搜索、移除与撤销

在 Linux Xvfb 中交替运行 `5e5e681` 和优化版的 Release 构建。临时曲库有 1 万首歌，
分布在 40 个歌单中，共 4 万条记录。每版各跑五组，每组取中位数。表中列出五组的中位数和范围。

| 从按键到窗口更新 | 优化前，毫秒 | 优化后，毫秒 |
|---|---:|---:|
| 退格，显示 40,000 条结果 | 19.03（18.23 至 19.43） | 4.90（3.62 至 6.60） |
| 输入 9，缩至 4,400 条结果 | 19.16（18.73 至 19.60） | 3.87（3.43 至 6.38） |
| 移除首曲 | 18.85（17.77 至 20.00） | 3.85（2.52 至 4.12） |
| 撤销移除 | 19.55（18.59 至 22.00） | 3.77（2.47 至 4.01） |

搜索框输入 `artist 9` 后，重复九次退格和输入 9。各组的结果计数和首曲截图摘要一致。
移除和撤销各预热一次再测 11 次，每次都检查下一行画面和数据库顺序。

另用带计数的构建检查列表。展开 40,040 行时，Slint 通常只请求 11 行内容。
改为按需格式化时长后，显示全部结果时进程 PSS 从 57.33（56.53 至 57.41）MiB
降至 53.20（52.77 至 53.59）MiB。
只改时长格式化的 `31d3536` 也测了五组。PSS 为 53.04（52.96 至 53.29）MiB，
退格仍需 19.22（18.29 至 20.00）毫秒。
延迟下降主要来自列表重建时直接请求窗口重绘，省去等待 Slint 在 X11 上的定时刷新。
这些数字不包含物理屏幕延迟，不能外推到 Wayland。

复测时在两个检出目录分别运行以下命令。搜索脚本还需 `python3-psutil`。

```sh
cargo build --release --locked
TMPDIR=/dev/shm /usr/bin/python3 -B tests/benchmark_search.py target/release/musicplayer-slint
TMPDIR=/dev/shm /usr/bin/python3 -B tests/benchmark_playlist.py target/release/musicplayer-slint
```

## 2026-12-29 Rust 切歌、跳转和连续播放

在 Linux 上比较 `0c4becf` 与 `566d7ca` 的 Release 版本。两版共用新版的测量脚本。
机器同时在执行其他构建任务。每项测五组，每组交换版本运行顺序。
下表给出中位数和最小至最大值，单位为毫秒。

| 测量路径 | 原版 | 新版 |
|---|---:|---:|
| 核心处理一批连续切歌和跳转命令 | 2112.93（1896.93 至 2579.81） | 66.12（58.93 至 71.25） |

原版每 100 毫秒检查一次曲目是否结束。新版用后台线程预读下一首的开头，音频流在当前曲目结束时
直接接续已准备好的数据。队列、播放模式或文件版本发生变化时重新核对候选曲目。
预读未就绪时仍按正常启动流程播放。试用 512 帧设备缓冲时曾测到 999 帧静音，最终请求 1,024 帧。
设备可以调整实际缓冲大小。强制指定 PulseAudio 延迟会影响结果。

核心测试向播放器连续发送 35 次下一首、3 次上一首、暂停和 40 次跳转，再用音量预览确认命令处理完毕。
核对第 5 首歌处于暂停状态，保存进度为 4 秒。包括起始歌曲在内，累计播放计数从 39 次降至 2 次。
播放器会计算每一步的落点，跳过队列中已经过时的播放和跳转请求。此项计时不含界面和出声。

工作区 142 项测试通过，包括 8 种音频格式、重采样恢复、随机顺序、单曲循环和外部删歌。
Slint 的进度跳转和断流恢复检查均通过。

核心测试需要音频输出。以下命令还会单独测试当前 Slint 窗口的切歌和跳转延迟。
窗口脚本自建虚拟声卡，依赖 PulseAudio、parec、Xvfb、xdotool、Pillow 和 Python Xlib。

```sh
cargo test --locked --release -p player-core --test player rapid_navigation -- --ignored --nocapture
cargo build --locked --release
env -u PULSE_LATENCY_MSEC TMPDIR=/dev/shm /usr/bin/python3 -B tests/benchmark_playback.py target/release/musicplayer-slint
```

在新版窗口测试命令末尾加 `--strict`，当任一衔接点的连续静音超过 1 毫秒时测试会失败。

## 2026-12-29 Rust 混合格式连播与播放状态

窗口测试在独立 PulseAudio 虚拟声卡上连续播放五段各一秒的正弦信号，
依次为 FLAC、MP3、M4A、MP4、FLAC。采样率从 32 到 96 kHz，交替使用双声道和单声道。
以 44.1 kHz 单声道录下起音后的 4.9 秒，通过过零次数核对顺序。
核心测试另用七段音频逐样本核对六处预读衔接。单独的一秒单声道 M4A 样本原先输出 46,080 帧，
修复后为 44,100 帧。跳到 900、200 和 0 毫秒后，核对剩余长度并比较开头 1,024 帧与连续解码的波形。
裁剪 AAC 尾部填充需要音轨时间和尾包时长一致。

断流测试等待播放按钮恢复三角图标后再断开虚拟声卡，防止暂停操作还未生效。

工作区包含需音频设备的测试在内共 148 项通过。播放状态模型另以种子 126291 运行 64 组命令，
逐批核对播放、暂停、停止、跳转、模式切换、移动、移除与撤销。压力用例发送 519 条切歌命令
和 301 条跳转命令，核对最终曲目、暂停位置与恢复进度。另有用例检查 4 毫秒短曲播完后
能跳过空文件和截断文件，继续播放有效曲目。

复测时使用支持 libmp3lame、FLAC 和 AAC 的 FFmpeg。状态测试需要可用音频输出。

```sh
cargo test --locked -p player-core --lib playback:: -- --include-ignored
PROPTEST_RNG_SEED=126291 PROPTEST_CASES=64 cargo test --locked -p player-core --test playback_state -- --ignored --nocapture
cargo build --locked --release
env -u PULSE_LATENCY_MSEC TMPDIR=/dev/shm /usr/bin/python3 -B tests/benchmark_playback.py target/release/musicplayer-slint --mixed --strict
```

## 2026-12-29 Rust 连续播放、重采样与设备切换

用 Xvfb 和私有 PulseAudio 复测。设备测试从默认输出切到 48 kHz 虚拟接收器，挂起 1.5 秒，
恢复后卸载接收器，核对各阶段实际录音、歌曲 ID、保存进度及播放计数。
该测试模拟音频路由变化，不能验证蓝牙硬件插拔和整机休眠。
Slint 通过接收器切换、断流恢复和响度均衡与去重测试。
虚拟声卡监视器偶尔返回前导静音，均衡测试从测试音出现时起连续取样半秒。

重采样测试将 96 kHz 单声道半幅正弦转换到设备采样率，取中间 80% 计算均方根。
每组五轮。30 kHz 分量超过目标采样率的一半，残留值越小，折回可听频段的杂音越弱。

| 输出 | 30 kHz 原值 | 30 kHz 新值 | 1 kHz 新值 |
|---|---:|---:|---:|
| 44.1 kHz | 0.25949 | 0.00000370 | 0.35356 |
| 48 kHz | 0.35355 | 0.00000170 | 0.35356 |

常用单声道和双声道转换使用 FFmpeg，超过 2 声道、768 kHz 或 16 倍转换时沿用原路径。
另检查了 44.1 kHz 双声道跳转后的左右顺序及短片段、非整块尾部的输出帧数。
异常输入测试包含 RIFF 标签中间的空字符、旧库读取、播放时原子替换和 48 小时稀疏 WAV 的跨 2 GiB 跳转。

在 32 个专辑目录上对同一文件做五次原地修改，每次增量处理枚举 0 个目录，
对应全量枚举 32 个，生成的快照与变更项一致。处理仍需读取曲库路径并解析快照。
重命名、多个文件同时变化、手动刷新、定时检查和通知溢出均保留全量比较。
切歌时按内容复用相同封面，最多保留一份不超过 2 MiB 的原图、对应缩略图及八张生成封面。

### Slint 资源基线

使用 `625895a` 的 Debug 可执行文件，重复三轮，取中位数。
启动计时到 X11 窗口可见。空闲和播放各测三秒，统计进程树 CPU 和阶段结束时的比例分摊内存（PSS）。
100% 表示一个逻辑核，CPU 分辨率约 0.33 个百分点。每次播放录音中至少九成时长为目标信号。

| 前端 | 启动 ms | 空闲 PSS MiB | 播放 PSS MiB | 空闲 CPU % | 播放 CPU % |
|---|---:|---:|---:|---:|---:|
| Slint | 609 | 65 | 72 | 0.00 | 11.42 |

使用软件渲染，测量期间有并行构建。各轮一分钟系统负载为 14.56 至 36.11，不能据此给真实桌面性能排名。
当前用户无法读取 RAPL 能量计数器，功率字段为 `null`。资源脚本还需要 python3-psutil。

### 复测

```sh
cargo build --locked --workspace
/usr/bin/python3 -B tests/check_audio_output.py --devices
/usr/bin/python3 -B tests/benchmark_resources.py
cargo build --locked --release
env -u PULSE_LATENCY_MSEC /usr/bin/python3 -B tests/benchmark_playback.py target/release/musicplayer-slint --fades
```

8 小时长测循环播放五段混合格式的合成信号。每次检查播放计数和 Slint 主进程资源，
连续五秒无声、各曲播放次数相差超过一次或整段采样期间计数停滞时失败。
标准输出包含经过秒数、累计播放次数、RSS（KiB）、线程数和文件描述符数。
观察预热后的持续增长趋势，短测通过不能排除长时间运行泄漏。
以下命令使用临时构建目录，退出时自动清理本次构建。

```sh
(
    set -eu
    CARGO_TARGET_DIR=$(mktemp -d)
    export CARGO_TARGET_DIR CARGO_INCREMENTAL=0
    trap 'cargo clean --offline --target-dir "$CARGO_TARGET_DIR"' EXIT
    cargo build --release --locked --offline -j6
    env -u PULSE_LATENCY_MSEC TMPDIR=/dev/shm /usr/bin/python3 -B tests/benchmark_playback.py \
        "$CARGO_TARGET_DIR/release/musicplayer-slint" --soak 28800
)
```

## 2026-12-29 Rust 歌词、进度条和音量反馈

在 Linux 的 Xvfb 和私有 PulseAudio 环境中，对比 `514e966` 与 `a34ae24` 的 Debug 构建。
暂停播放，展开歌词，向下滚动四格。等待 250 毫秒后统计两秒内的进程树 CPU 用量，
同时核对歌词保持静止，随后回到原来的位置。每个版本各测一轮，测量期间机器还有其他任务。
100% 表示一个逻辑核，采样分辨率约 0.5 个百分点。

| 界面 | 原 CPU % | 现 CPU % |
|---|---:|---:|
| Slint | 1.00 | 1.49 |

Slint 的变化在一个采样刻度以内。
上述数字只代表暂停后浏览歌词的静止区间。实体显示器上的帧率、整机功耗和整体操作速度未测量。

`check_ui_interaction.py` 中的 `seek-switch` 检查按住进度条切歌后松手不会改变下一首的进度。
`artwork` 使用两个纯色封面、三首合成样本，检查切歌时的标题、同专辑封面复用及歌词清空。
`benchmark_playback.py --strict` 检查相反的顺序，先切歌，在新曲出声后马上拖动进度条。
播放核心按命令顺序处理拖动，界面收到新曲信息的时间不影响跳转目标。

```sh
cargo build --workspace --locked
/usr/bin/python3 -B tests/benchmark_resources.py --lyrics
/usr/bin/python3 -B tests/benchmark_playback.py --strict target/debug/musicplayer-slint
/usr/bin/python3 -B tests/benchmark_playback.py --fades target/debug/musicplayer-slint
```

## 源码范围

| 物理行数 | 改动前 | 改动后 |
| --- | ---: | ---: |
| 内置第三方源码 | 32,051 | 0 |
| 应用、构建与内联测试 | 23,516 | 23,513 |
| 独立测试和验证脚本 | 7,867 | 8,199 |
| 总计 | 63,434 | 31,712 |

按改动前后工作区受版本管理的文件统计，计入新增待提交文件。范围为 CMakeLists.txt 及
`.cpp .cc .cxx .c .h .hpp .rs .slint .js .html .css .qss .py .sh .cmake`，计换行符。
独立测试包含 tests 目录及 properties.rs。图片、文档、许可证、锁文件、编译产物未计入。
总量降约 50%，自研部分含测试净增 329 行。主要减量来自移出 spdlog 源码，
依赖本身仍在使用。首次 CMake 配置需联网，离线方式见 README。已逐文件比较头文件、
验证本地源码覆盖配置，并核对安装后的许可证。未验证 Windows、macOS 打包。

## 不变量与反例

`tests/prove_invariants.py` 对每组前提先检查可满足性，再用 Z3 检查结论的否定不可满足。
九条性质涵盖音量与静音、进度限幅、队列分界、随机轮换、紧凑布局、宽高恢复两项、
歌词时间算术和偏移顺序。证明对象是整数与布尔状态转移规格。它们没有证明整个 C++ 或 Rust
实现、浮点绘制、解码器、操作系统调度、设备回调或数据库在任意崩溃时的行为。

* **连续删除**。顺序 A、B、C、D 正在播放 B。先删 B 再删 A，原分界 1 应减到 0。
  旧 Qt 实测跳到了 D。Rust 属性测试也找到分界失效并保存回归种子。
  对保序删除，原剩余长度 n，分界 r，前后分别删 l、h 首，新分界 r−l，
  左右长度之和为 n−l−h。Qt 另测同批删除。该性质未定义同时重排时的用户期望。
* **非零音量并不保证非零采样**。Qt 的 16 位满幅样本经三次方增益和四舍五入，
  1% 与 2% 的峰值都为零。保留现有曲线，测试验证限幅、单调性及与独立整数公式的一致性。
* **退出必须释放播放器**。Slint 刷新任务持有播放器时，关窗测试发现会话表为空。
  改为弱引用并在退出时取消任务。托盘、关窗和重启测试复核落盘。
* **搜索不能跨字段匹配**。查询使用有效 UTF-8，索引以不可能出现于 UTF-8 的字节 0xff 分隔。
  属性测试与逐字段查找对照，覆盖重复命中、空字段、NUL、大小写和多字节字符。

## 历史修复对照

从 `faf50b9` 及其之前的 262 个提交按标题 `修复|修正|fix|避免|解决|不再|丢失|防止` 检索非合并提交，
得到 91 条候选，另补双语歌词提交。下表按行为归组，混合提交只标相关部分。
同类 Rust 属性不自动覆盖 Qt 实现。固定用例、构建验收和缺口单列。标题检索不能保证找全历史缺陷。

| 相关提交 | 可重复验证的性质或剩余缺口 |
| --- | --- |
| faf50b9 136df90 ad597e0 7613db5 434bcee b0cb421 | Rust `shuffle_has_history_and_complete_rounds`、`neighbors_after_removal`。Qt `remove_song` 枚举批量与逐次删除，另有 `shuffle_new_round`、`mode_boundaries` 固定用例。 |
| 959ab48 237af20 878754b | Rust `atomic_transfer_and_last_list` 验证重复导入、移动失败回滚、末个歌单保留，`playlist_and_session_trace` 对照独立模型。Qt `storage_atomicity`、`transfer_failure` 为场景测试。综合修复中的解码及迁移仍缺生成式验证。 |
| 3fdbaa1 d5c95e1 612c550 c561769 f0d9484 8dfbc33 | `restored_state_stays_in_range`、`playlist_and_session_trace` 检查恢复边界与静音记忆，Qt `low_volume_audible` 检查采样峰值。定时保存和异常退出仅有部分场景验证。 |
| f282ac3 25e89fc 2df3449 | Rust `stable_timeline`、Qt `lyrics_time_properties` 检查偏移、同刻顺序、行内时间标签和精度。Qt 共 2,800 组。 |
| eb74631 f1922b3 bcad538 | Rust `tag_encoding_round_trip` 覆盖生成的中西文样本，Qt `gb18030_text`、`uppercase_tag_labels`、`legacy_tags_rescanned` 为固定用例。 |
| 9ba25b3 0415ab6 b4c29ad ac87c86 8be9aa6 8a17f24 0d115f3 c84ccf7 | `compact_matches_qt_content_width` 枚举四主题整数宽度，`empty_hint_uses_only_space_after_headers` 枚举剩余高度。窗口状态序列另测。动画中途缩放、误删和误跳仅部分覆盖。 |
| d7bf857 d0236f4 25ed15e 1d4523d 1a911a7 247b966 4cd38d2 0ef3357 f1d1f88 5cfb104 fb93123 da2af6f c8d35a0 | `theme_icon_shapes`、`list_row_background`、`slider_drag_preview`、`track_info_single_line` 等固定用例及窗口操作，未建立任意输入下的绘制与焦点性质。 |
| a8c2c61 e9b4ed4 87218d1 62eb7a8 | `large_playlist_ui`、`library_selection_kept`、`failed_scan_not_repeated` 及可见行选择测试。未证明大规模操作的时间上限。 |
| d64550d 6b4ee6e bfa6c58 46a9c01 fc2350c | `missing_file_notice`、`manual_choice_cancels_skip`、`failure_limit_single_dialog`、`close_without_tray` 及托盘脚本。重试和退出时序仍为固定场景。 |
| f3f4486 82efc98 1aaa734 518a1f6 b6518f9 1d92bd1 fb7fac1 cec738e 854e90f 497bf7f | `paused_seek`、`latest_seek`、`startup_seek`、`stale_ready_seek_callbacks`、`rapid_switch`。缺少任意线程交错与真实设备精度的属性验证。 |
| fbd7b07 e046673 0b8410e 4234b6d 90a6771 13d9eca 9ea721e 616e09d 57fdf67 5158f58 3963269 | `read_error_after_buffered_audio`、`short_packets`、`exit_while_decoding`、`callback_ownership` 等固定场景。对象寿命、队列水位和丢帧尚无完整证明。 |
| d98c211 a217184 4da48e3 b3e6eae 6ddcf82 72d2562 601c0b4 | 旧窗口、管理页、封面、状态栏及频谱行为，尚无逐项等价的现行属性测试。 |
| c5ba219 c23c956 38b5b9e | 测试对象定位和测试流程修复，随现行测试回归，缺少独立属性。 |
| 6d4a94b a696d79 ae02a21 0500041 84dede9 baa47bc aa31962 131c781 9fd6ddf d2813de | 构建、打包和 CI。仅在 Linux 验证构建和安装，其他平台需要相应运行环境。 |

## 相邻场景回归

下列场景是在 `faf50b9` 和后续界面改动上补测的，和前面的性能基线分开记录。
测试使用临时数据库、静音文件和独立窗口。历史提交与场景不是一一等价的，尤其是旧管理页、频谱和各平台安装器。

| 原行为 | 改变的条件 | 观察结果与检查入口 |
| --- | --- | --- |
| 从歌单移除 | 确认前由第二个连接删除源歌单，再等播放器切到音乐库 | 旧版会少一首曲目。现在 `check_ui_interaction.py` 的 `stale` 检查曲库和备份歌单各保留两首，`remove` 检查正常确认仍有效。 |
| 选区随列表更新 | 先删除来源，再在 Slint 中按 Delete | `switch` 检查失效选区不会触发音乐库删除。切歌单独更新可见行的播放样式，`list` 检查自然切歌时选区和位置。 |
| 移动和排序 | 浏览的歌单与编辑目标不同，目标已含重复歌曲或插入点已失效 | `playlist_and_session_trace` 逐步比较三个分支，`bulk_move_preserves_existing_entries_and_rolls_back_stale_destinations` 验证失败回滚。 |
| 移除播放曲 | 先重排、再移除，或移除后切换播放模式 | `removing_after_a_reorder_uses_the_latest_neighbors` 和 `changing_mode_preserves_removed_track_neighbors` 核对下一首。 |
| 恢复播放 | 分别删除播放来源、浏览中的歌单、音乐库曲目 | `reloading_and_restoring_agree_after_another_window_deletes_a_playlist` 比较运行中刷新与重开结果。只删除浏览目标时保留有效队列。 |
| 搜索和分组 | 折叠后输入空格、全选替换、希腊词尾和土耳其语大小写、空标签与同名标签共存 | 窗口 `list`、`searches_match_qt_simple_case_folding_in_both_views` 和 `missing_and_literal_unknown_tags_share_one_collapsible_group` 对照可见结果。 |
| 歌词、标签和封面 | UTF-8 尾部被截断、同刻双语行、多个同名不同格式封面 | `external_lyrics_keep_complete_characters_and_tied_lines`、`id3v1_decodes_utf8_and_truncated_utf8_without_damaging_latin1`、`folder_covers_follow_name_then_filename_order` 核对实际读取结果。旧曲库中已保存的错误标签需要重新读取。 |
| 短时提示 | 在提示过期前后分别再次触发 | `notice` 检查旧计时器不会提前关闭新提示，最终仍自动消失。 |

## 本地复验

按 README 和 docs/rust.md 安装构建及 X11 测试依赖。播放用例需要音频输出或隔离的虚拟声卡。
Python 的 z3-solver 仅用于模型验证。下列命令假定 CMake 构建目录为 build，已启用 BUILD_TESTING。

```sh
cargo build --workspace --locked
cargo clippy --workspace --locked --all-targets -- -D warnings
cargo test --workspace --locked -- --include-ignored
PROPTEST_CASES=1024 PROPTEST_RNG_SEED=29041 cargo test --locked -p player-core --lib
cargo test --release --locked -p player-core --test response -- --ignored --nocapture
ctest --test-dir build -R '^large_playlist_ui$' --output-on-failure
ctest --test-dir build -E '^large_playlist_ui$' -j5 --output-on-failure
python3 tests/check_rust_ui.py
python3 tests/check_rust_ui.py --playback
python3 tests/check_ui_layout.py --qt build/MusicPlayer --lyrics
python3 tests/check_ui_interaction.py --qt build/MusicPlayer
python3 tests/fuzz_ui.py --qt build/MusicPlayer --seed 29041 --steps 36
python3 tests/benchmark_ui.py slint target/debug/musicplayer-slint
python3 -m venv /tmp/musicplayer-proof
/tmp/musicplayer-proof/bin/python -m pip install z3-solver
/tmp/musicplayer-proof/bin/python tests/prove_invariants.py
```

复测旧版时在独立目录展开基线，复制同一个 `rust/core/tests/response.rs`，使用基线的
Cargo.lock 构建。窗口对照脚本接收可执行文件路径，基线和新版本应使用同一构建配置。

## 响度均衡和重复录音

在 Linux 上安装支持 Chromaprint 的 FFmpeg、PulseAudio、parec 及已有 X11 测试依赖。
在仓库根目录构建 Qt Release 和 Rust debug 目标后运行以下测试。

```sh
python3 -B tests/check_audio_output.py --analysis --qt build-release/MusicPlayer
python3 -B tests/check_audio_output.py --analysis
```

每个进程使用独立数据目录、虚拟显示器和私有空音频设备。测试向播放器导入两条幅度相差
约 10.46 dB 的测试音及一份重复文件，确认后台分析完成，在输出端采样核对两次回放
相差小于 0.25 dB。随后从音乐库右键菜单进入去重，确认前后分别检查曲库行数、
歌单引用、缓存和源文件。原有不带 `--analysis` 的断流测试仍独立运行。
