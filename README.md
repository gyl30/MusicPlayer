# MusicPlayer

本地音频播放器。CMake 构建 C++ 版，Cargo 构建 Rust 版。两套构建互相独立。

[响应基准、回归测试与不变量验证](docs/verification.md)

## 跟随系统外观

C++ 和六个 Rust 版本都会在系统进入夜间模式时切到暗色，退出时恢复之前的亮色、XP 或 Mac 主题。
手动选择会立即生效并保留到系统下次切换明暗。各版本独立记忆主题，重启后仍可恢复。
Linux 下自动切换需要桌面门户提供配色偏好，手动切换不依赖门户。

## 刷新音乐库

播放器启动时检查已添加歌曲所在的目录，运行中监听文件变化，每 30 秒再核对一次。
按 **F5** 或在 **音乐库** 页右键选择 **刷新音乐库** 可立即检查并查看统计。
需要重新读取标签和时长时，打开 **音乐库维护**，选择 **更新所选歌曲信息** 或 **更新全部歌曲信息**。

- 添加文件夹后会监听其子目录。单独添加文件时，首次只记录同目录的其他文件，
  以后新增的歌曲自动进入音乐库，不会自动加入自建歌单。
- 已记录的文件被删除后，对应的曲库和歌单记录会一起移除。能唯一识别的文件改名会保留
  歌单位置和播放次数。刷新不会删除磁盘文件，也不会重新导入仍在原处、已主动移出曲库的歌曲。
- 目录离线、无法读取，或首次检查前文件就已缺失时，播放器会保留原记录。
  确认所有磁盘已连接后，可在 **音乐库** 页右键选择 **音乐库维护 → 清理失效歌曲**，核对数量再清理。

## 响度均衡与智能去重

C++ 和六个 Rust 界面都从 **音乐库** 页的右键菜单进入。先把音乐文件夹导入曲库。
分析在本机后台运行，需要系统能从 PATH 找到带 Chromaprint、ebur128、highpass
和 volumedetect 的 `ffmpeg` 命令。可用 `ffmpeg -hide_banner -h muxer=chromaprint`
检查指纹输出支持。首次分析需要解码整首歌，右键可取消，再次分析会复用曲库数据库中
大小和修改时间仍匹配的结果。C++ 和 Rust 分别使用自己的曲库。

- **响度均衡** 默认为关闭。单曲模式以 −18 LUFS 为目标，最多提升 10 dB，
  并根据采样峰值预留 1 dB 余量。增益叠加在音量滑块上，不修改文件或标签。
  专辑模式把同一目录、同一非空专辑名的已分析曲目按时长加权平均能量，
  再用整组最高采样峰值限制增益。没有专辑标签的歌曲沿用单曲模式。
- **智能去重** 分析整个已导入的音乐库。完成后可按组浏览或搜索，双击试听，
  右键查看音质信息。高频值是经过两级 15 kHz 高通滤波的平均电平。
  峰值超限表示解码后的采样可能超过满刻度。响度、码率、动态范围和高频能量
  都只是试听参考，不能单独证明哪一版音质更好。
- **保留此版，合并版本 N** 只合并所选的两条曲库记录。确认后将歌单引用转给
  保留版本，两份都在同一歌单时取较早的位置，并累加播放次数。所有本地音频和
  歌词文件均保留，不会释放磁盘空间。再次导入原目录时，被移出的版本可能重新入库。
  要保留现场版、翻唱或不同语言版本，跳过该组即可。右键选择 **返回音乐库** 退出。

音频包一致时可以跨标签匹配。指纹近似匹配会对齐短暂的前后留白，再分段比较，
要求组内任意两首都匹配。不同演唱可能共用伴奏，变速、剪辑及不足约 48 秒的短曲
也可能漏检。合并前请确认版本和路径。

## Rust 版

在仓库根目录执行下列任一命令。将 `run` 改为 `build` 可只编译对应目标。

| 界面 | 运行命令 |
| --- | --- |
| egui | `cargo run -p musicplayer-egui` |
| GPUI | `cargo run -p musicplayer-gpui` |
| GTK4 | `cargo run -p musicplayer-gtk4` |
| iced | `cargo run -p musicplayer-iced` |
| Slint | `cargo run -p musicplayer-slint` |
| Tauri | `cargo run -p musicplayer-tauri` |

`cargo build` 默认构建 egui。安装全部系统依赖后，执行
`cargo build --workspace --release --locked` 可一次构建六个版本。
六个界面共享 Rust 曲库和播放逻辑，分别保存会话。Qt 版数据保持独立。
各目标均支持四种主题、歌单树、分组搜索、歌词、拖动排序和系统托盘。
详见 [Rust 构建与验收](docs/rust.md)。

## C++ 版构建

以下构建、安装和打包说明针对 Qt Widgets、FFmpeg、SDL2 和 Qt SQL/SQLite 实现的 C++ 版。

当前包版本 `0.0.0` 用于本地安装验收，不表示正式发行。项目自身许可证尚未声明；
公开分发前须明确授权，并核对所用 FFmpeg 构建及其他依赖的许可。
见 [第三方组件说明](packaging/THIRD_PARTY_NOTICES.md)。

需要 CMake 3.21+、C++17、Qt6 Widgets/Multimedia/Svg/Sql/Core5Compat/Concurrent（Linux 还需 Qt6 DBus）、SDL2、Boost，
以及 FFmpeg 5.1 或更新版本。使用与目标编译器、架构一致的依赖。
CMake 首次配置会下载并校验 spdlog 1.15.3 源码，只使用头文件。离线构建时可加
`-DFETCHCONTENT_SOURCE_DIR_SPDLOG=/绝对路径/spdlog-1.15.3` 指向已解压的同版本源码。
Qt 和 FFmpeg 的库/插件部署不由源码目录中的绝对路径保证。

Debian 12 的系统依赖：

```sh
sudo apt-get install build-essential cmake pkg-config qt6-base-dev \
  qt6-multimedia-dev qt6-svg-dev qt6-5compat-dev libsdl2-dev libboost-dev \
  libavformat-dev libavcodec-dev libavutil-dev libswresample-dev \
  libqt6sql6-sqlite ffmpeg dpkg-dev file
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build-release --parallel 2
ctest --test-dir build-release --output-on-failure
```

Linux 上还可以在隔离的 Xvfb 和 i3 会话中验证拖动标题栏、四边和四角后的鼠标指针。
该用例通过 XFixes 比较实际指针图像，需要 i3、Xvfb、xauth、xdotool、dbus-run-session、
python3-xlib 和 python3-pil。

```sh
/usr/bin/python3 tests/check_resize_cursor.py build-release/MusicPlayer
```

Ubuntu 22.04 自带 FFmpeg 4.4 不满足当前 API 要求。自备更新版依赖时，
在首次配置前明确设置其 `PKG_CONFIG_PATH`；换依赖安装时使用新的构建目录，
避免复用旧头文件和库的查找缓存。不要将本机自定义静态 FFmpeg 构建直接视为可发行依赖。

GNU/Clang 的 ASan、UBSan 仅在明确启用时加入：

```sh
cmake -S . -B build-sanitize -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON \
  -DENABLE_ASAN=ON -DENABLE_UBSAN=ON
cmake --build build-sanitize --parallel 2
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
ctest --test-dir build-sanitize --output-on-failure
```

## 线上打包

三个平台的打包流程不随推送自动运行，需要安装包时在 GitHub 的 Actions 页面手动触发。

## Linux 安装包

Linux 采用 CPack DEB，依赖发行版共享库，不捆绑开发机运行库。
需要在所支持的 Debian 系发行版上分别构建和验收，不能将 Debian 12 的包当作所有 Linux 通用包。

```sh
cpack --config build-release/CPackConfig.cmake -G DEB -B dist
sudo apt-get install ./dist/musicplayer_0.0.0_amd64.deb
MusicPlayer
sudo apt-get remove musicplayer
```

上述文件名对应 amd64 默认版本；其他架构或版本以 CPack 实际输出为准。
包管理器推导 ELF 共享库依赖；Qt 平台插件、QSQLITE、SVG 插件另行声明，
Wayland 插件和中文字体作为推荐依赖。精简安装跳过推荐依赖时，需自行提供中文字体，
否则中文界面会显示缺字方框。安装/卸载规则只操作安装文件，不清理用户音乐、数据库或设置。

## Windows 构建准备（尚未实机验收）

安装 MSVC、匹配架构的共享 Qt6/SDL2、FFmpeg 5.1+、Boost、CMake 和 NSIS。
FFmpeg 根目录必须同时提供来自同一构建的 `include/`、`lib/` 导入库与 `bin/` DLL。

```powershell
cmake -S . -B build-windows -G "Visual Studio 17 2022" -A x64 `
  -DCMAKE_PREFIX_PATH="C:/deps/Qt;C:/deps/SDL2;C:/deps/Boost" `
  -DFFMPEG_ROOT="C:/deps/FFmpeg"
cmake --build build-windows --config Release
cpack --config build-windows/CPackConfig.cmake -C Release -G NSIS -B dist
```

CMake 扫描可执行文件的运行依赖；安装阶段调用同一 Qt 安装的 `windeployqt`
部署 Qt 插件，并从 Visual Studio 的 `VCToolsRedistDir` 复制 MSVC 可再分发运行库，
不依赖目标机器额外安装 VC++ Redistributable。打包前应启用 Visual Studio 开发环境
或显式提供正确的 `VCToolsRedistDir`。CI 检查部署目录和安装包内的 MSVCP140、
VCRUNTIME140 系列 DLL，并从部署目录启动程序。仍需在干净 Windows 上安装验收。

## macOS 构建准备（尚未实机验收）

安装同架构的共享 Qt6、SDL2、FFmpeg 5.1+、Boost、pkg-config 和 CMake，
通过 `CMAKE_PREFIX_PATH`、pkg-config 的标准路径指定依赖：

```sh
cmake -S . -B build-macos -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="/path/to/Qt;/path/to/SDL2;/path/to/Boost"
cmake --build build-macos --parallel 2
cpack --config build-macos/CPackConfig.cmake -G DragNDrop -B dist
```

Homebrew 不再为 Intel Mac 提供预编译包，Intel 版依赖改由 vcpkg 编译，
配置见 `packaging/triplets`，最低支持 macOS 12；步骤见 `.github/workflows/macos-package.yml`。

安装阶段调用 `macdeployqt` 部署 `.app`，CPack DragNDrop 生成 DMG。
在真实目标机检查 `otool -L`、插件、架构、图标及启动，确保不残留开发路径。
本配置未提供正式签名身份或公证流程；不能据此宣称 Gatekeeper 验收通过。

## 安装后验收

从安装目录之外以普通用户启动，清除开发用 `LD_LIBRARY_PATH`、Qt 插件路径等环境变量。
检查动态库、平台/SVG/QSQLITE 插件、数据库保存、MP3/FLAC/WAV/AAC 播放、
暂停恢复、seek、切歌、批量与重复导入、播放中退出、重启恢复及升级/卸载后的数据保留。
X11、原生 Wayland、Windows 和 macOS 分别记录实际结果。
Windows 还需测试带空格与非 ASCII 字符的安装路径；macOS 需单独记录签名、公证状态。

Linux 安装后，可用标准 Python 启动回归验证只读安装目录和用户目录写入：

```sh
python3 tests/check_installed_startup.py /usr/bin/MusicPlayer
```

该项只验证启动和文件位置，以普通用户运行；播放和正常退出仍需上述交互验收。

没有目标平台的项目保留为待执行项。原有播放链路验收见
[独立验收记录](docs/review-2026-10-26-acceptance.md)。
