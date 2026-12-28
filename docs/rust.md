# 构建和验证 Rust 播放器

在仓库根目录执行命令。通过 rustup 安装 Rust 后，Cargo 会使用
[`rust-toolchain.toml`](../rust-toolchain.toml) 指定的工具链。
首次构建需要下载依赖。各界面都是独立的软件包，名称与可执行文件同名。

## Linux 开发环境

在 Ubuntu 或 Debian 上，先安装编译工具、ALSA 和 FFmpeg 开发文件及中文字体。

```sh
sudo apt-get install build-essential pkg-config libasound2-dev fonts-noto-cjk \
    libclang-dev libavcodec-dev libavformat-dev libavutil-dev libswresample-dev
```

Cargo 通过 `ffmpeg-next` 链接本机 FFmpeg，启用 `format` 和 `software-resampling`。
构建时 bindgen 需要 libclang。Rust 版无需先构建 Qt 版。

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
`xdg-desktop-portal` 和对应后端。有系统托盘时，关闭窗口会隐藏播放器，
首次隐藏时会发送桌面通知。没有系统托盘时，关闭窗口会退出程序。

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

系统进入夜间模式时，播放器自动切到暗色。退出夜间模式时，恢复最近使用的亮色、XP 或 Mac 主题。
例如，白天使用 XP，夜间关闭播放器，第二天打开时会恢复 XP。
手动选择立即生效，重启后也保留，直到系统再次切换明暗。六个界面分别记忆主题。
Linux 通过桌面门户的 `org.freedesktop.appearance` 获取配色偏好。

| 操作 | 方法 |
| --- | --- |
| 导入 | 点击加号选择文件或文件夹。有多个歌单时，在子菜单选择接收歌单。音乐库页直接导入曲库。文件选择器和目录扫描共用支持的扩展名，包括 Rust 版保留的 `.aac`。把文件拖到歌单名或其中的歌曲上可指定目标歌单 |
| 查找 | 按 Ctrl+F 打开搜索，再按一次全选搜索词。列表高亮匹配文字，搜索框旁显示结果数。按回车选中首条匹配歌曲，再按回车播放。按 Esc 退出搜索 |
| 定位当前歌曲 | 双击播放区的歌名，清空搜索并展开、选中当前歌曲。优先显示播放来源歌单，歌曲已移出该歌单时可在音乐库定位 |
| 列表导航 | 列表获焦后按 Home 或 End 跳到首行或末行，用 Page Up 或 Page Down 翻页，按住 Shift 可从原位置连续选择。在歌单首曲按 ↑ 可回到标题，按回车展开或折叠 |
| 管理歌单 | 在歌单页右键新建，默认名称为「新建歌单」，允许重名。在歌单名上右键排序、重命名或删除。至少保留一个歌单 |
| 查看详情 | 悬停在歌曲上查看歌名、歌手、专辑和完整路径。在音乐库中还可查看所属歌单。播放区可悬停查看歌名、歌手和带日期的专辑信息 |
| 管理歌曲 | 展开歌单，拖到歌曲的上半行或下半行可插到它之前或之后，右键复制或移动到其他歌单。在音乐库右键可按歌手、专辑分组。分组标题获焦时按回车折叠或展开，搜索时标题仍显示全组曲数 |
| 撤销移除 | 从歌单或音乐库移除歌曲后，8 秒内按 Ctrl+Z 可撤销最近一次移除。编辑文字时该快捷键留给输入框。移除操作不会删除音乐文件 |
| 刷新音乐库 | 启动时检查目录，运行中同步文件变化。按 F5 或在音乐库右键刷新可查看增删、改名和暂不可用数量。离线目录保留原记录，详见[刷新音乐库](../README.md#刷新音乐库) |
| 清理失效歌曲 | 在歌单页右键清理只会移除失效的歌单关联。在音乐库页右键选择「音乐库维护 → 清理失效歌曲」会同时移除曲库记录。两处均需确认 |
| 播放 | 双击歌曲或按空格播放，空格暂停或继续。左右键跳转 5 秒，Ctrl 加左右键切歌。鼠标悬停在进度条上可预览时间，拖动后松开才跳转 |
| 歌词 | 点击图标开关面板，无歌词时显示空状态。长句按面板宽度换行，点击整句内任意一行跳转。手动滚动后可点「回到当前」立即恢复跟随，等待 3 秒也会自动恢复 |
| 音量 | 点击扬声器静音或恢复。音量条获焦时方向键每次调整 5%，Home 和 End 分别调至 0% 和 100% |

搜索支持歌名、文件名、歌手和专辑。歌单页按匹配条目计数，同一首歌出现在两个歌单中会计两次。
音乐库页按显示的歌曲计数。搜索隐藏的歌曲保留选中状态，操作只针对可见选区。
打开搜索时，若歌词盖住列表，播放器会收起歌词。
宽窗口会保留歌词侧栏。各界面分别记住上一次非零音量。
列表宽度小于 460 像素时行高缩至 34 像素，达到 800 像素时分列显示歌名、歌手和专辑。
窗口管理器、字体和渲染后端会影响具体显示效果。各端的扩展菜单项、滚动条、抗锯齿、
背景渐变和经典主题控件与 Qt 仍有差异。
在 X11 下展开歌词时，若窗口右侧空间不足，播放器会向左移动，收起时还原。
其他窗口系统可能限制客户端移动窗口或获取文件拖放位置。

## 数据和播放

`player-core` 使用 rodio 和 Symphonia 播放、lofty 读取标签、rusqlite 保存曲库。
当 rodio 无法打开音频或 lofty 无法读取文件时，改用 FFmpeg 读取本地只读文件流，
支持播放 Opus 和读取 WebM 的标签与内嵌歌词。
播放线程持有播放器和数据库连接，文件夹扫描由另一个线程分批返回结果。
`player-desktop` 提供行选择、歌单菜单、系统托盘、封面取色和 SVG 图标。
Tauri 的静态页面通过本地命令接收状态变化。

- Linux 默认数据库通常位于 `~/.local/share/musicplayerrust/library.sqlite3`。
  用环境变量 `MUSICPLAYER_DATA_DIR` 指定其他目录。C++ 版继续使用自己的数据库。
- 六个 Rust 目标共享歌曲、歌单和播放次数。首次打开旧数据库时会自动补充播放次数字段，
  移除歌单名的唯一性限制，保留歌单编号、曲目顺序和会话。
  移除歌单曲目保留曲库记录，从音乐库移除会同步移除
  所有歌单中的对应记录。这些操作都保留磁盘上的音频文件。
  撤销在同一窗口内生效，恢复原歌单位置、播放次数和分析记录。若原位置已被占用或同路径歌曲已重新导入，
  整次撤销会取消，保留后续修改。删除歌单、清理失效歌曲和合并重复录音不在撤销范围内。
- 导入文件夹时会跳过隐藏项，按完整路径自然排序，例如 disc 2 排在 disc 10 前面。
  首次导入时无法读取的歌曲会保留在原位置。重启或再次导入时，播放器会尝试补全标签和时长。
  同一进程中，读取失败且大小和修改时间未变的文件会跳过自动重试，可以手动刷新。
- 各目标按可执行文件名分别保存窗口大小、主题、音量、播放模式、当前歌曲和进度。
  启动后保留上次位置，开始播放后才能跳转。暂停和跳转时立即保存进度，点击停止清空当前歌曲和位置。
- 支持列表循环、单曲循环、随机和顺序播放。切换页面和搜索不会重置播放队列。
  从音乐库点播时，优先按歌曲所属的第一个歌单续播，无所属歌单时按音乐库续播。
  从音乐库移除正在播放的歌曲会保留当前音频，单曲循环仍可重播。
  从歌单移除当前歌曲后，若它仍属于其他歌单，优先在这些歌单中续播。
  重启后按首个所属歌单恢复播放队列，保留上次浏览的页面。播放中移出最后一个歌单的歌曲会从音乐库恢复。
  在音乐库随机播放时删除当前歌曲，上一首和下一首仍沿用已有的随机顺序。
  播放中断开音频设备会尝试切到下一首，连续 5 首播放失败后停止。界面保留失败提示。
  暂停时断开设备会保留当前歌曲和位置，按空格继续播放。
  顺序播放时在最后一首手动点下一首保留原状态，自然播完后停止。
- 歌词优先读取同名的 `.lrc` 或 `.LRC`，再查找内嵌标签。
  高亮比歌词时间戳提前 250 毫秒。手动滚动后的 3 秒内，调整窗口宽度会保留滚动位置。
  支持带语言后缀的歌词标签，同名时音轨标签优先。封面优先使用内嵌图片，
  其次查找同目录下的 cover、folder、front、album 图片。无封面时按文件路径生成图案。
- 音频测试覆盖 MP3、FLAC、PCM WAV、AAC、M4A 和 MP4 中的 AAC、Ogg 和 WebM 中的 Vorbis 与 Opus。
  文件扩展名不能确定实际编码，后备解码能力取决于本机 FFmpeg 启用的解码器。

## 验收

常规核心测试无需音频设备。带 `--include-ignored` 的测试还需要可用的音频输出和
包含 libmp3lame、libvorbis 和 libopus 编码器的 FFmpeg，只播放临时生成的静音文件。

```sh
cargo test --workspace --locked
cargo test --workspace --locked -- --include-ignored
cargo fmt --all --check
cargo clippy --workspace --all-targets --locked -- -D warnings
```

在 Linux 上使用 Xvfb 和隔离的 D-Bus 会话测试导入、关闭、托盘恢复、退出和会话保存。
每个用例都创建临时曲库。可以传入一个或多个已构建的可执行文件，省略时检查全部调试目标。

```sh
sudo apt-get install ffmpeg xvfb xauth dbus-daemon zenity python3-dbus python3-gi gir1.2-gtk-3.0 python3-xlib python3-pil xdotool xclip
cargo build --workspace --locked
/usr/bin/python3 tests/check_rust_ui.py
/usr/bin/python3 tests/check_rust_ui.py --playback
/usr/bin/python3 tests/check_rust_ui.py --playback target/debug/musicplayer-iced
/usr/bin/python3 tests/check_ui_layout.py --qt build-release/MusicPlayer
/usr/bin/python3 tests/check_ui_layout.py --lyrics --ui egui --ui iced
/usr/bin/python3 tests/check_system_theme.py
/usr/bin/python3 tests/check_ui_drag.py
/usr/bin/python3 tests/check_ui_interaction.py --qt build-release/MusicPlayer
/usr/bin/python3 tests/check_ui_parity.py --qt build-release/MusicPlayer --output /tmp/musicplayer-parity
/usr/bin/python3 tests/check_ui_responsive.py --qt build-release/MusicPlayer --output /tmp/musicplayer-responsive
/usr/bin/python3 tests/check_ui_wheel.py --qt build-release/MusicPlayer
```

`check_system_theme.py` 使用隔离的桌面门户，检查夜间启动、日间恢复、手动选择和重启后的实际窗口配色。
可用 `--ui iced` 指定单个界面。

`check_rust_ui.py` 默认用例模拟托盘服务。`--playback` 需要可用的音频输出，使用 xdotool 操作窗口，验证双击播放、
切歌、暂停、跳转、静音、模式切换和调整窗口大小，重启后核对会话和窗口尺寸。

`check_audio_output.py` 在临时目录启动独立的 PulseAudio 服务，播放静音 WAV。
它先在播放时断开输出，检查自动切歌和跳转，再在暂停时断开输出。核对播放次数后，按空格继续播放，检查保存的进度是否继续前进。
默认运行六个 Rust 版本，可用 `--ui iced` 指定一个版本。

```sh
sudo apt-get install pulseaudio pulseaudio-utils libasound2-plugins
/usr/bin/python3 tests/check_audio_output.py
```

`check_ui_layout.py` 在 1 倍缩放下采集窗口像素，检查 Tab 焦点变化、340×400 搜索时的
空歌单排版、502 像素宽时的停止和静音操作，以及 521/522 像素处的布局切换。
GTK4 另测在首帧显示时立即点击静音，退出后核对保存的音量。
默认运行六个 Rust 版本，提供 `--qt` 可加入 Qt，重复使用 `--ui` 可限定检查范围。
`--lyrics` 需要可用的音频输出，使用临时静音 WAV 和 LRC，检查 XP 和 Mac 主题的
当前歌词文字与背景配色。

`check_ui_interaction.py` 使用相同的窗口环境和临时静音 WAV，需要可用的音频输出。
文件导入用例打开系统文件选择器，选择另一歌单后核对两个歌单的内容。隔离环境下使用 GTK 文件选择器或 Zenity。
它还检查悬停详情、创建同名歌单后仅重命名目标歌单、连续扩选与收缩、方向键滚动、翻页扩选与翻页后回车播放、Home 和 End 首尾定位、歌单标题回车折叠与展开、
搜索焦点、浅色与深色主题的播放标记，
以及自然续播保留选区、手动切歌让选区跟随播放行的行为。
搜索部分覆盖空白输入、重复按 Ctrl+F 替换搜索词，以及宽窗口保留歌词侧栏、窄窗口收起覆盖歌词。
在歌单和音乐库中，先选第六首，再搜索并按回车，检查 Shift+↓ 是否只选中前两首。
另测输入最后一个字符后立即按回车，检查选中行和第二次回车播放的曲目。
GPUI 还会通过 xclip 检查复制、剪切和无选区时的剪贴板内容。
六个 Rust 版本还检查搜索高亮、双击标题定位、输入框内外的 Ctrl+Z，以及撤销后各歌单的顺序。
暂停播放后分别检查进度条悬停预览、拖动和松手时的实际保存位置。
用临时 LRC 测试歌词手动和自动回位，并确认点击「回到当前」没有触发下层歌词跳转。
测试会重复触发空歌单提示，
并从第二个 SQLite 连接删除待确认的源歌单。测试在会话记录已切到音乐库后才确认，
退出后检查两首曲目和备份歌单的内容。GTK4 另测先删歌单再按 Delete，旧选区应失效。

`check_ui_drag.py` 用 GTK 3 创建外部拖放源，把文件拖到第二个歌单，再对第一个歌单
执行两次换序。每次拖放后都检查 SQLite 中的歌曲归属和顺序。

`check_ui_parity.py` 用 FFmpeg 生成带标签的静音 FLAC，所有界面读取同一路径以便比较默认封面。
它保存四个主题、播放区三项悬停提示、右键菜单和歌词面板的截图，检查专辑日期、
搜索前后的选区、经典主题选中时长、
音量按键和滚轮、暂停时手动滚动歌词、调整窗口宽度后的停留与回中，以及无歌词面板。Rust 版本还会创建第二个歌单，
通过菜单复制和移动两首不同的歌曲，核对源歌单与目标歌单的实际内容和目标选区。
可重复传入 `--ui` 选择前端，用 `--bin-dir` 指定 Rust 程序目录。

`check_ui_responsive.py` 在 1 倍缩放下从 340×400 到 960×720 回放 18 个场景。
它检查列表行高和位置、700 与 699 像素宽时的歌词布局、长句换行后的高亮范围、
缩窗再放大后的居中位置、切到下一句再点击长句第二行时的播放进度，以及关闭覆盖层后的窗口尺寸。
它还会从 700×600 直接缩至 340×400，关闭覆盖歌词并恢复到 540×740 后重新打开侧栏，
检查能否展开到 900×740。快速点击音量条后立即移出窗口，再检查音量值和 Home 键静音。
输出目录保留各场景的原始截图。和主题测试一样，运行时需要音频输出和中文字体。

`check_ui_wheel.py` 将音量设为零，再向上滚四格、向下滚一格。每格的按下和释放相隔 20 毫秒。
程序退出后，测试读取保存的音量，检查结果是否为 15%。

真实桌面托盘、原生 Wayland、Windows、macOS 和声卡听感仍需分别验收。

### 可复现的功能模糊测试

核心测试用 `proptest` 生成两类输入。第一类在临时 SQLite 曲库上连续执行 1 至 64 次操作，
独立生成当前浏览歌单和移动、排序、移除命令的目标，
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
