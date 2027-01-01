# 太极 / Taiji

面向手柄的复古游戏前端与微型 Linux 桌面，使用 LVGL + 液态玻璃外壳统一界面。

## 功能

- **游戏库与应用库**：扫描 ROM 目录、启动 RetroArch / PPSSPP / DuckStation 等模拟器，
  导入并管理 `.desktop` 应用。
- **统一外壳**：所有页面共用同一套顶部状态栏、侧栏、二级菜单和底部操作栏；
  二级菜单按比例内缩，焦点框由呈现层绘制整圈流动彩虹框。
- **液态玻璃**：卡片、行、按钮、弹窗全部使用玻璃组件；禁止纯黑平面。
- **主题**：深空蓝、纸白、落日霓虹、森林复古，支持按时间自动切换；
  主题为文件化配置，可放在 `~/.config/taiji/themes/` 外部定制。
- **响应式布局**：布局插件化（`LayoutPlugin` + `[slots]`），适配 16:9 / 3:2 / 4:3，
  最小 640×480。
- **渲染后端**：OpenGL、OpenGL ES 2/3、Vulkan 三个 2D 呈现后端，功能对齐。
- **文件管理**：内嵌文件管理器（SMB 扫描、mDNS、手动连接、共享管理、压缩包解压），
  内置文本编辑器与屏幕键盘。
- **设置**：时区与时间同步、界面缩放、主题、渲染后端、手柄测试与映射、系统统计。
- **多任务**：应用前台独占、暂停/恢复；Guide 短按聚焦状态栏，长按打开多任务概览。
- **桌面会话**：SDDM + sway kiosk 会话，也可作为普通桌面程序运行；X11 / Wayland 兼容。

## 依赖

构建依赖见 `docs/` 与 `scripts/docker-linux-build.sh`。

## 构建

```sh
./scripts/docker-linux-build.sh
```

产物为 `build/taiji-linux`。

## 打包

```sh
./scripts/make-arch-bin-payload.sh
# 按输出的 sha256 更新 packaging/arch-bin/PKGBUILD
./scripts/build-arch-bin-package.sh
```

版本号遵循语义化版本（`MAJOR.MINOR.PATCH`），由 `CMakeLists.txt` 的
`project(... VERSION x.y.z)` 统一定义，并同步到 `PKGBUILD` / `.SRCINFO`。
使用 `./scripts/bump-version.sh patch|minor|major` 递增（默认 `patch`）：
修复递增 PATCH（`1.0.1` → `1.0.2`），新功能递增 MINOR，不兼容变更递增
MAJOR；每个新版本都会重置 `pkgrel=1`，之后重新生成 payload 并更新 sha256。

## 通用文件选择器

`taiji-file-picker`（底层为 `/usr/libexec/taiji/taiji-files`）可供第三方应用直接调用，
也是 XDG Desktop Portal `FileChooser` 的后端实现。

```sh
# 选择文件（可附加后缀过滤，支持逗号分隔多个后缀）
taiji-file-picker --mode open --ext .tar,.tar.zst --title "选择更新包"

# 只选择目录
taiji-file-picker --mode folder --title "选择目录"

# 文件和目录都可以选
taiji-file-picker --mode any --ext png,jpg --multiple

# 保存文件
taiji-file-picker --mode save --filename demo.txt --start "$HOME"
```

选中路径输出到标准输出（每行一个）；`--output FILE` 可写入指定文件，
`--start DIR`、`--title TEXT`、`--multiple`、`--no-fullscreen` 可选。
完整参数见 `taiji-file-picker --help`。通过 XDG Portal 调用时，
`OpenFile`/`SaveFile` 的 `directory` 与 `filters` 选项会自动映射到对应模式和
后缀过滤。

## 许可

GNU General Public License v3 或更高版本，见 `LICENSE`。第三方组件见
`THIRD_PARTY.md`。
