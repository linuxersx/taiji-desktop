# 太极 / Taiji

面向手柄的复古游戏前端与微型 Linux 桌面：3D 博物馆首页、模拟器启动、应用库、文件管理、文本编辑和完整的桌面会话。

## 功能

- **3D 博物馆**：首页与展厅由进程内 GL/GLES 渲染（`taiji-mum` 静态库），SDL 只负责窗口、GL 上下文、输入与 Swap；平台选择、卡带/盒绘展品、主题色跟随太极 `PAL`。
- **博物馆货架页**：展厅新增参考风格的货架页，R2 与经典展厅互相切换。六个分类页签（系列 / 类型 / 厂商 / 全部 / 收藏 / 最近）用 LB / RB 循环、页内左右切换；类型页为像素风体素徽章（动作·闪电、平台·阶梯、冒险·指南针等 15 种），厂商页为标签货架（无封面时显示暗色占位卡，前后厂商从两侧露出），收藏 / 最近在无数据时显示虚线框空状态。
- **博物馆菜单与设备同步**：Start 菜单提供「设置 / 设备同步」；设置页 7 项显示真实数值并跳到对应太极设置；设备同步在同一 Wi-Fi 或热点下发现对端、显示配对码、对比后把较新的存档、收藏与常用设置复制过来（简化的最新覆盖策略，不是原版完整冲突选择流程）。
- **媒体包导入**：设置 → 系统 → 「博物馆媒体包」选择用户提供的 zip，自动解压、校验 `<游戏ID>/<地区>/*.webp` 结构并切换媒体目录；内置 1750 款 GBA 目录与中英简介。
- **模拟器**：自动发现 RetroArch / DuckStation / PPSSPP / Dolphin / PCSX2 / melonDS / Ryujinx / MAME 等；可按平台覆盖启动命令，支持 libretro 核心选择。
- **初始设置（OOBE）**：首次启动依次设置欢迎、语言、时区、主题、网络、游戏目录、界面缩放/刷新率/渲染分辨率/最大暂停应用；完成后才写入配置。
- **时区与时间**：时区页显示所选时区及北京/东京/伦敦/纽约时间；可直接修改日期和时间；设置里提供「日期与时间」和「自动时间同步（NTP）」开关。
- **设置与重置**：重新运行初始设置；还原太极设置（清空配置、缓存、应用列表、文件收藏、共享书签和本地共享，游戏文件保留）；关于本机含 3D 模型署名与完整来源。
- **应用与多任务**：导入 Linux `.desktop` 应用，前台独占、暂停/恢复；Guide/Home 返回太极；多任务概览。
- **文件与编辑**：内嵌文件管理器（局域网 SMB 扫描、mDNS、手动连接、共享管理、压缩包解压）；内置文本编辑器与屏幕键盘。
- **桌面会话**：SDDM + sway kiosk 会话，也可作为普通桌面程序运行；X11 / Wayland 兼容。
- **手柄与 UI**：Xbox / PlayStation / Switch 按键提示自适应；热插拔、摇杆/十字键连发、按键互换与自定义映射、手柄检测。
- **主题与缩放**：深空蓝、纸白、落日霓虹、森林复古，支持按时间自动切换；响应式布局，界面缩放、刷新率限制、渲染分辨率可调。
- **系统**：Wi-Fi / 蓝牙、音量、电池与 CPU/GPU 性能模式、电源菜单、SMB 共享、低内存模式。

## 依赖

构建依赖：

```text
CMake >= 3.16, pkg-config, C11 编译器
SDL2, libpng, sqlite3, libwebp, glib2/gio
Linux 会话：wayland-client / wayland-scanner, libX11, libXext
```

Debian / Ubuntu：

```bash
sudo apt install build-essential cmake pkg-config libsdl2-dev libpng-dev \
  libsqlite3-dev libwebp-dev libglib2.0-dev libwayland-dev libx11-dev libxext-dev
```

Arch：

```bash
sudo pacman -S base-devel cmake pkgconf sdl2 libpng sqlite libwebp glib2 wayland libx11 libxext
```

运行依赖（完整列表见 `packaging/arch-bin/PKGBUILD`）：

- SDDM、sway、weston、xorg-server / xorg-xwayland
- NetworkManager、BlueZ、power-profiles-daemon
- PipeWire + WirePlumber
- polkit、udisks2、gvfs（含 SMB）、samba、avahi
- grim、jq、7zip、sqlite、libwebp、librsvg、xdg-desktop-portal、desktop-file-utils、shared-mime-info
- Qt6（SDDM 主题）、hicolor / papirus 图标、flatpak、pacman

LVGL 9.6 已内置在 `third_party/lvgl`（公共头文件 + 核心源码），无需联网下载；ARM 平台启用 NEON 软件渲染加速。

## 文档

- [`docs/render-present.md`](docs/render-present.md)：渲染与呈现管线、同步约束、性能设计、调试开关
- [`docs/flash-debug.md`](docs/flash-debug.md)：整屏黑帧问题的排查记录与实测数据
- [`docs/linux-integration.md`](docs/linux-integration.md)：给其它项目的安装与 rootfs 集成信息
- [`docs/multitask-overview.md`](docs/multitask-overview.md)：多任务概览

## 构建

macOS：

```bash
brew install cmake sdl2 sqlite libwebp
./scripts/build-macos.sh
open build/Taiji.app
```

Linux：

```bash
./scripts/build-linux.sh
./build/taiji
```

Linux Docker（不污染宿主机）：

```bash
./scripts/docker-linux-build.sh
# 产物：build/taiji-linux
```

## 安装与运行

```bash
sudo cmake --install build --prefix /usr
```

安装后会提供 SDDM 会话 `Taiji Wayland`（sway）和可选的 X11 兼容会话；在 SDDM 菜单选择即可。也可以直接运行 `taiji` 作为普通程序。

调试环境变量：

```bash
TAIJI_WINDOW=960x640 taiji      # 指定窗口尺寸
TAIJI_OOBE=1 taiji              # 强制进入初始设置
TAIJI_SKIP_OOBE=1 taiji         # 跳过初始设置
```

## Arch 预编译包（aarch64）

包内容是一个 `/usr` + `/etc` 的完整安装树，先打成
`packaging/arch-bin/taiji-1.0.0-aarch64.tar.gz`，再由 `PKGBUILD` 封装。

本机推荐流程（使用 aarch64 构建容器 `taiji-arch-build`）：

```bash
# 1. 在容器里构建
docker exec taiji-arch-build bash -lc 'cd /build && cmake --build . -j$(nproc)'

# 2. 解出旧 payload，替换 usr/bin/taiji
tar xzf packaging/arch-bin/taiji-1.0.0-aarch64.tar.gz -C /tmp/payload
cp /tmp/newtaiji /tmp/payload/taiji-1.0.0-aarch64/usr/bin/taiji

# 3. 在容器里重新打包（不要用 macOS 的 bsdtar：中文路径会因 locale 提取失败）
docker exec taiji-arch-build bash -lc 'cd /payload && \
  tar --owner=0 --group=0 -czf /tmp/taiji-1.0.0-aarch64.tar.gz taiji-1.0.0-aarch64 && \
  sha256sum /tmp/taiji-1.0.0-aarch64.tar.gz'

# 4. 更新 PKGBUILD 的 pkgrel / sha256sums，然后重新生成 .SRCINFO
docker exec taiji-arch-build bash -lc 'cd /pkgbuild && \
  su builder -c "makepkg --printsrcinfo" > .SRCINFO'

# 5. 以非 root 用户在容器里封装
docker exec taiji-arch-build bash -lc 'chown -R builder:builder /pkgbuild && \
  su builder -c "cd /pkgbuild && PKGEXT=.pkg.tar.zst makepkg --nodeps -f"'
```

`scripts/make-arch-bin-payload.sh` 和 `scripts/build-arch-bin-package.sh` 是等效的脚本版本，
但依赖预先准备好的 Debian / Arch Linux ARM 打包镜像。

`pkgrel` 与 `BUILD_NUMBER` 保持同步（`scripts/bump-build-number.sh`）。

## 配置与数据

- macOS：`~/Library/Application Support/Taiji/`
- Linux：`~/.config/taiji/`（可用 `TAIJI_CONFIG_DIR` 指定）
- 主要文件：`config.ini`、`library.tsv`、`apps.tsv`；日志在 `logs/`

## 许可

代码与资源以 **GPL-3.0-or-later** 发布；第三方组件与字体许可见 `THIRD_PARTY.md` 和 `assets/` 内的许可证文件。

- 主仓库：<https://github.com/linuxersx/taiji-desktop>
- 屏幕键盘：<https://github.com/linuxersx/armdeck-osk>
