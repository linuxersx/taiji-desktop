# 主题文件 / Theme files

一个主题 = 一个 `.ini` 文件。文件可以只改配色，也可以只改排版，或者两者都改。
不写的键一律沿用当前内置默认值，所以一个 5 行的文件也能用。

## 放在哪里

扫描顺序（后扫描的同名主题覆盖前面的）：

```
<assets>/themes/*.ini
/usr/share/taiji/themes/*.ini
~/.config/taiji/themes/*.ini      ← 用户主题，优先级最高
```

`<assets>` 一般是 `/usr/share/taiji/assets`；开发时是仓库里的 `assets/`。

主题文件在**启动时**扫描。新增或修改文件后需要重启太极。

## 在配置里选择

`~/.config/taiji/config.ini`：

```ini
theme=ES-DE 风格 / ES-DE Style     ; 按 name 匹配，或写 ini 路径
theme=0                            ; 或者用内置编号 0..3
```

设置页的「主题」列表会同时列出内置主题和磁盘上的主题文件。

## 顶层键

| 键 | 说明 |
|---|---|
| `name` | 显示名；同名覆盖靠它 |
| `layout` | 布局插件 id：`game_desktop`（槽位桌面）、`switch_home`、`iisu_home` |
| `include` | 先加载其它 ini（相对路径或主题名，逗号分隔）；当前文件覆盖其设置 |
| `extends` | 同 `include`，语义上作为“继承基础主题” |
| `wallpaper` | 主题自带壁纸图片路径（相对本 ini 目录或绝对路径） |
| `lock_wallpaper` | 锁屏壁纸，未写时沿用 `wallpaper` |

## 变量 `[vars]`

在任意位置定义字符串变量，之后所有值都可用 `${name}` 引用：

```ini
[vars]
accent = 0xFFFFAA00
cols = 6

[palette]
accent = ${accent}

[layout]
home_cols = ${cols}
```

变量只在当前文件内有效；include/extends 的基础文件自带变量也只在它自己的文件内展开。

## 组合与继承示例

```ini
; ~/.config/taiji/themes/my-iisu.ini
name = 我的 iiSU
extends = iisu-home

[vars]
side_inset = 36

[layout]
page_inset = ${side_inset}
themes = dark, light, My ES-DE Style
```

```ini
; ~/.config/taiji/themes/esde-like.ini
name = My ES-DE Style
layout = game_desktop
include = base-colors.ini

[theme]
wallpaper = my-wallpaper.png

[type]
font = my-font.ttf
scale = 1.05

[effects]
anim_ms = 260
```

- `include`/`extends` 会先解析被包含文件，再用当前文件覆盖（`[slots]` 按槽位名合并/覆盖）。
- 相对路径（`font`、`wallpaper`、`lock_wallpaper`、`include`）都相对当前 ini 所在目录解析，找不到时再去主题目录搜索。
- `[layout]` 的 `themes = dark, light, My ES-DE Style` 可以直接写磁盘上颜色主题的 `name`；`themes = all` 会列出所有颜色主题（自动排除布局预设）。

## [palette] 调色板

| 键 | 说明 |
|---|---|
| `bg` / `bg_bottom` | 壁纸渐变的上下两端（深色主题由它生成极光背景） |
| `surface` / `card` / `card_soft` / `elevated` | 玻璃卡片、面板、悬浮层底色 |
| `text` / `text2` / `text3` | 主文字 / 次文字 / 弱化文字 |
| `accent` / `accent2` | 主强调色（选中态）/ 副强调色（状态图标、辉光） |
| `success` / `warning` / `danger` | 语义色 |
| `border` / `border_focus` | 描边 / 选中描边 |
| `overlay` | 模态遮罩（含 alpha，例如 `0xCC000000`） |
| `is_light` | `1` = 浅色主题（会切换壁纸生成算法与文字对比逻辑） |

颜色格式：`0xAARRGGBB` 或 `0xRRGGBB`。

## [glass] 玻璃配方

| 键 | 说明 |
|---|---|
| `blur_px` | 背景模糊半径（越大越糊） |
| `saturate` | 背景饱和度提升 |
| `fill_white` | 奶玻璃填充强度（浅色主题明显） |
| `rim_light` / `rim_dark` | 上/下描边高光与暗边 |
| `inner_shadow` | 内阴影 |
| `specular` | 高光反射 |
| `shadow` | 面板投影 |

## [shape] 形状与整体比例

| 键 | 说明 |
|---|---|
| `pad` | 外边距（1080p 基准的百分比刻度） |
| `gap` | 卡片间距（同上） |
| `radius_panel` | 面板圆角（相对屏高） |
| `radius_pill` | 药丸按钮圆角系数（0.5 = 全圆） |
| `sidebar_ratio` / `sidebar_min_px` / `sidebar_max_px` | 侧栏宽度比例与像素钳制 |
| `card_aspect` | 卡片高宽比 |
| `min_card_px` | 卡片最小宽度（决定自动列数） |

## [type] 字体

| 键 | 说明 |
|---|---|
| `font` | 自定义字体文件（`.ttf/.otf/.ttc`，相对主题 ini 目录或绝对路径）；留空/读取失败回退内置 CJK 字体 |
| `scale` | 全局字号缩放 |
| `title_tracking` | 标题字距 |

## [responsive] 响应阈值

| 键 | 说明 |
|---|---|
| `compact_below_h` | 低于此高度进入紧凑档（默认 720） |
| `min_width` / `min_height` | 布局最小尺寸，低于时按此计算 |

## [sidebar] 侧栏

| 键 | 说明 |
|---|---|
| `item_h` | 单项高度（相对屏高），0 = 自动 |
| `icon_scale` | 图标缩放 |
| `show_labels` | 是否显示文字（0 则只留图标） |
| `icon_only` | 强制图标轨道（紧凑档样式） |

## [grid] 网格

| 键 | 说明 |
|---|---|
| `cols` | 列数，0 = 按宽度自动；上限受紧凑档限制 |
| `rows` | 行数，0 = 按可用高度自动 |
| `gap` | 间距（1080p 基准百分比刻度） |
| `caption_scale` | 标题区高度倍率 |
| `caption_lines` | 标题行数（1 或 2） |

## [chips] 平台筛选条

| 键 | 说明 |
|---|---|
| `show` | 是否显示 |
| `height` | 高度（相对屏高），0 = 自动 |
| `gap` | 间距（相对屏宽） |
| `min_width` | 单个最小宽度（相对屏宽） |
| `radius` | 圆角系数（0.5 = 全圆） |

## [header] 顶栏

| 键 | 说明 |
|---|---|
| `title_scale` | 标题字号倍率 |
| `show_search` | 是否显示搜索框 |
| `search_h` | 搜索框高度（相对屏高） |
| `search_radius` | 搜索框圆角系数 |

## [status] 状态区

| 键 | 说明 |
|---|---|
| `clock` / `wifi` / `battery` | 显示时钟 / 网络 / 电量 |
| `controller` / `volume` | 预留（当前界面尚无这两个指示器） |
| `scale` | 状态区文字与图标缩放 |

## [bar] 底部操作条

| 键 | 说明 |
|---|---|
| `height` | 高度（相对屏高），0 = 自动 |
| `hints` | 是否显示按键提示 |

## [effects]

| 键 | 说明 |
|---|---|
| `anim_ms` | 全局过渡动画倍率基准（默认 180ms；所有页面切换/菜单/弹窗/总览动画按 `base * anim_ms / 180` 缩放） |

## [slots] 组件槽位

每个组件独立定位。值 = `x, y, w, h`，都是窗口比例（0..1），也接受像素写成 `120px`。

```
组件名 = x, y, w, h[, anchor=left|center|right][, valign=top|middle|bottom]
```

组件名：`title` `search` `status` `sidebar` `grid` `chips` `bar`

特殊值：

- `auto` —— 引擎计算剩余最大矩形（通常给 `grid` / `chips`）
- `hidden` —— 不创建该组件
- `min_w` `min_h` `max_w` `max_h` —— 像素钳制，例如 `0.2, 0.1, 0.6, 0.8, min_w=320`

出现重叠或尺寸不足时，引擎会记录 `[layout] ... overlaps ...; using default` 并回退到经典排布，不会出现压字。

## [slots.compact]

同一套语法，只在 `H < compact_below_h` 时生效。常用于：

```ini
[slots.compact]
title = hidden
chips = hidden
sidebar = 0.008, 0.100, 0.140, 0.800
```

## 现成示例

`assets/themes/`：

| 文件 | 效果 |
|---|---|
| `classic.ini` | 经典：标题左上、搜索居中、状态右上、操作条底部 |
| `bar-top.ini` | 操作条移到最上方 |
| `status-bottom.ini` | 状态栏移到底部 |
| `status-bottom-bar-top.ini` | 状态栏底部 + 操作条顶部 |
| `compact-rail.ini` | 图标侧栏 + 紧凑排布 |
| `es-de.ini` | ES-DE 风格：操作条顶部、3 列大卡片、两行标题、侧栏加高、红色强调色示例 |

## 调试

设置环境变量 `TAIJI_THEME_DEBUG=1` 启动太极，会把扫描到的主题/布局文件及当前应用的主题（名称、layout、home_engine、壁纸、字体、anim_ms）打印到日志，便于检查 ini 是否被正确加载。

## 已知限制

- 主题文件只在启动时读取（还没有热重载），修改后需要重启太极。
- `status.controller`、`status.volume` 目前仍为预留键。
- 通过 ini 可以新增/调整现有引擎（`game_desktop`、`switch_home`/`iisu_home`）的布局、槽位、样式、壁纸、字体和动画；新增一种全新绘制/交互逻辑的布局引擎仍需要改代码（新增插件后可通过 ini 暴露参数）。
