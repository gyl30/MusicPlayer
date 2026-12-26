# 构建和验证 Rust 播放器

在仓库根目录执行命令。通过 rustup 安装 Rust 后，Cargo 会使用
[`rust-toolchain.toml`](../rust-toolchain.toml) 指定的工具链。
首次构建需要下载依赖。各界面都是独立的软件包，名称与可执行文件同名。

## Linux 开发环境

在 Ubuntu 或 Debian 上，先安装编译工具、ALSA 开发文件和中文字体。

```sh
sudo apt-get install build-essential pkg-config libasound2-dev fonts-noto-cjk
```

根据目标补充系统依赖。下表列出 Linux 上主要的附加依赖。

| 目标 | 附加依赖或运行条件 |
| --- | --- |
| `musicplayer-egui` | 桌面 OpenGL 或 EGL 驱动 |
| `musicplayer-gpui` | `libxkbcommon-dev libxkbcommon-x11-dev` 和可用的 GPU 驱动 |
| `musicplayer-gtk4` | GTK 4.6 或更新版本的 `libgtk-4-dev` |
| `musicplayer-iced` | 使用 tiny-skia 软件渲染 |
| `musicplayer-slint` | `libfontconfig1-dev`，使用 winit 和软件渲染 |
| `musicplayer-tauri` | `libgtk-3-dev libwebkit2gtk-4.1-dev libdbus-1-dev`，前端是本地静态文件，无需 Node.js |

使用 rfd 的界面在 Linux 通过桌面门户打开文件选择器，桌面会话需要运行
`xdg-desktop-portal` 和对应后端。没有系统托盘时，关闭窗口会退出程序。

## 构建与运行

只构建一个版本时无需安装其他 UI 的开发库。以下示例编译 iced，再导入一个本地目录。
也可以在 `--` 后传入多个文件或文件夹。导入只记录原始路径。

```sh
cargo build --locked -p musicplayer-iced
cargo run --locked -p musicplayer-iced -- "$HOME/Music"
```

全部目标的名称和启动命令见 [README](../README.md#rust-版)。
发布构建的可执行文件位于 `target/release/`，调试构建位于 `target/debug/`。

## 界面与操作

六个界面分别用各自的框架实现。首次运行时打开「歌单」页，窗口大小为 540 × 740，
最小为 340 × 400。通过右上方的调色板图标可切换亮色、暗色、XP 和 Mac 主题。

| 操作 | 方法 |
| --- | --- |
| 导入 | 选择「音乐库」或目标歌单，用加号选文件或文件夹，也可以拖入窗口 |
| 查找 | 用 Ctrl+F 打开搜索，按 Esc 退出。支持歌名、文件名、歌手和专辑 |
| 管理歌单 | 在歌单页右键新建，在歌单名上右键排序、重命名或删除。至少保留一个歌单 |
| 管理歌曲 | 展开歌单，拖动排序，右键复制或移动到其他歌单。在音乐库右键可按歌手、专辑分组 |
| 播放 | 双击歌曲或按空格播放，空格暂停或继续。左右键跳转 5 秒，Ctrl 加左右键切歌 |
| 歌词 | 有歌词时点击歌词图标，点击歌词行跳转。空间不足时歌词占用列表区域 |
| 音量 | 点击扬声器静音或恢复。各界面分别记住上一次非零音量 |

列表宽度小于 460 像素时行高缩至 34 像素，达到 800 像素时分列显示歌名、歌手和专辑。
窗口管理器、字体和渲染后端会影响具体显示效果。各端的菜单层级、滚动条、抗锯齿、
背景渐变和经典主题控件与 Qt 仍有差异。GPUI 从托盘恢复时会重建窗口，临时选择可能清空。

## 数据和播放

`player-core` 使用 rodio 和 Symphonia 播放、lofty 读取标签、rusqlite 保存曲库。
播放线程持有播放器和数据库连接，文件夹扫描由另一个线程分批返回结果。
`player-desktop` 提供行选择、歌单菜单、系统托盘、封面取色和 SVG 图标。
Tauri 的静态页面通过本地命令接收状态变化。

- Linux 默认数据库通常位于 `~/.local/share/musicplayerrust/library.sqlite3`。
  用环境变量 `MUSICPLAYER_DATA_DIR` 指定其他目录。C++ 版继续使用自己的数据库。
- 六个 Rust 目标共享歌曲和歌单。移除歌单曲目保留曲库记录，从音乐库删除会同步移除
  所有歌单中的对应记录。这些操作都保留磁盘上的音频文件。
- 各目标按可执行文件名分别保存窗口大小、主题、音量、播放模式、当前歌曲和进度。
  启动时恢复上次位置，等待用户开始播放。点击停止会清空当前歌曲和播放位置。
- 支持列表循环、单曲循环、随机和顺序播放。切换页面和搜索不会重置播放队列。
  顺序播放时在最后一首手动点下一首保留原状态，自然播完后停止。
- 歌词优先读取同名的 `.lrc` 或 `.LRC`，再查找内嵌标签。封面优先使用内嵌图片，
  其次查找同目录下的 cover、folder、front、album 图片。无封面时按文件路径生成图案。
- 音频测试覆盖 MP3、FLAC、PCM WAV、AAC、M4A 和 MP4 中的 AAC、Ogg 和 WebM 中的 Vorbis。
  文件扩展名不能确定实际编码，Symphonia 与 Qt 版所用的 FFmpeg 解码范围不同。

## 验收

常规核心测试无需音频设备。带 `--include-ignored` 的测试还需要可用的音频输出和
包含 libmp3lame、libvorbis 编码器的 FFmpeg，只播放临时生成的静音文件。

```sh
cargo test --workspace --locked
cargo test --workspace --locked -- --include-ignored
cargo fmt --all --check
cargo clippy --workspace --all-targets --locked -- -D warnings
```

在 Linux 上使用 Xvfb 和隔离的 D-Bus 会话测试导入、关闭、托盘恢复、退出和会话保存。
每个用例都创建临时曲库。可以传入一个或多个已构建的可执行文件，省略时检查全部调试目标。

```sh
sudo apt-get install xvfb xauth dbus-daemon python3-dbus python3-gi python3-xlib python3-pil xdotool
cargo build --workspace --locked
/usr/bin/python3 tests/check_rust_ui.py
/usr/bin/python3 tests/check_rust_ui.py --playback
/usr/bin/python3 tests/check_rust_ui.py --playback target/debug/musicplayer-iced
/usr/bin/python3 tests/check_ui_layout.py --qt build-release/MusicPlayer
/usr/bin/python3 tests/check_ui_layout.py --lyrics --ui egui --ui iced
```

默认用例模拟托盘服务。`--playback` 需要可用的音频输出，使用 xdotool 操作窗口，验证双击播放、
切歌、暂停、跳转、静音、模式切换和调整窗口大小，重启后核对会话和窗口尺寸。

`check_ui_layout.py` 在 1 倍缩放下采集窗口像素，检查 Tab 焦点变化、340×400 搜索时的
空歌单排版、502 像素宽时的停止和静音操作，以及 521/522 像素处的布局切换。
默认运行六个 Rust 版本，提供 `--qt` 可加入 Qt，重复使用 `--ui` 可限定检查范围。
`--lyrics` 需要可用的音频输出，使用临时静音 WAV 和 LRC，检查 XP 和 Mac 主题的
当前歌词文字与背景配色。

真实桌面托盘、原生 Wayland、Windows、macOS 和声卡听感仍需分别验收。

### 可复现的功能模糊测试

核心测试用 `proptest` 生成两类输入。第一类在临时 SQLite 曲库上连续执行 1 至 64 次操作，
逐步与内存模型核对歌单顺序、搜索结果、主题、音量和播放模式，再关闭并重开曲库检查会话。
第二类随机移除队列里的歌曲，核对前一首、下一首和自然播完时的选择。失败时会缩减输入，
并在 `rust/core/proptest-regressions/` 记录回归种子。

```sh
PROPTEST_RNG_SEED=20261226 PROPTEST_CASES=2048 cargo test --locked -p player-core --lib properties
```

桌面测试在独立的 Xvfb 和 D-Bus 会话中重放同一组鼠标和键盘操作。前八步覆盖四种主题、
模式切换、静音、搜索和调整窗口大小，后续步骤随机重复。测试从画面检查主题背景和搜索框，
核对窗口尺寸，在退出和重启后读取各自的会话设置。点击坐标按 Linux 1 倍缩放标定。

```sh
# 默认检查六个 Rust 调试目标。加上 --qt 可以同时检查 C++ 版。
python3 tests/fuzz_ui.py --qt build-release/MusicPlayer --seed 20261226 --steps 20
# 只重放 GTK4 退出时丢失会话的短序列。
python3 tests/fuzz_ui.py --ui gtk4 --seed 20261226 --steps 4
```

失败时保留输出中的目标、种子和步骤数。固定 `--seed`，减小 `--steps` 可以重放前缀。
