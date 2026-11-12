# 数据来源（界面正文草稿）

横线以上不进应用。核对日期 2026-10-04。分组按产品定义 05 的 1.6。具体作者与授权以 `docs/licenses.md` 为准。slang 版着色器不在本页：本页只列随包带出的 glsl。

---

# 数据来源

## 媒体

图片来自 ScreenScraper 及其页脚列出的来源：

- 信息：ScreenScraper 社区、Wikipedia、GameFAQs、jeuxvideo.com、gametronik、gametdb、MobyGames
- 盒贴图：ScreenScraper 社区、The Cover Project、GBAtemp、Hyperspin、Southtown-Homebrew
- 盒装：ScreenScraper 社区、Hyperspin、EmuMovies、gametdb、flyers.arcade-museum.com
- 视频：ScreenScraper 社区、EmuMovies
- 截图与招牌：ScreenScraper、Progetto Snaps、Musée des jeux vidéo

另一部分图片来自 libretro-thumbnails（MobyGames、Fandom、志愿者提交）。

部分盒装背面来自 [LaunchBox Games Database](https://gamesdb.launchbox-app.com/)，由其社区用户上传。每张图的游戏编号、地区和原图地址记录在媒体包清单的出处中。

人工补上的图，在媒体包的说明里逐张写出处。

盒装、标签、截图和标志的版权属于各游戏的开发商和发行商。

本应用与媒体包免费、非商用。媒体包以知识共享 署名-非商业性使用-相同方式共享 4.0（[CC BY-NC-SA 4.0](https://creativecommons.org/licenses/by-nc-sa/4.0/)）发布。这份许可只覆盖我们有权许可的部分。

## 通用手柄图

基于 CREATRBOI 的 [White XBOX Controller](https://sketchfab.com/3d-models/white-xbox-controller-c46f717692b6497a9d6edee010a7bb67)（Sketchfab），采用 [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) 许可。改为黑色配色、调整了表面材质，去掉了徽标并制作了说明图；保留原件几何。该图不表示真实设备的外形，也不表示原作者为本应用背书。

## 金手指

金手指主要来自 GameHacking.org 及各位码作者。有作者名的，写在该条旁边。

MiSTer 的 Cheats_MiSTer 是 GameHacking.org 的镜像，用来核对。

部分日版金手指来自 SuperCard 存档中的老烧录卡金手指。文件的作者栏里，写得最多的是大胖子和 vicente。

部分日版金手指来自日文 Wiki*「ゲームボーイ＆アドバンス 改造コード集」（https://wikiwiki.jp/gb_code/）。该站没有授权声明；被要求下架时按来源整源剔除。

来自 [libretro-database](https://github.com/libretro/libretro-database) 的部分，以及本启动器的中文翻译，以知识共享 署名-相同方式共享 4.0（[CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/)）提供。

## 译名参考

金手指专名参考各作官方中文版与公开名录：最终幻想像素复刻版（FFGuide、Vorxu 及 Square Enix 官方页面）、火焰之纹章 Heroes 官方指南（繁体中文名称转为简体）、洛克人 EXE 合集官方中文芯片名（Bilibili Wiki 整理）、游戏王 Master Duel 简体中文卡名（YGOCDB 整理），以及神奇宝贝百科 52poke 整理的宝可梦官方译名。52poke 名录标注 CC BY-NC-SA 3.0，参见 https://wiki.52poke.com/wiki/神奇宝贝百科:版权声明 。本应用仅使用官方译名本身（事实性的名称）；名录及整理用对照表不随应用分发。

## 画面着色器

- lcd3x。作者 Gigaherz。公有领域。
- dot。作者 Themaister。公有领域。
- gba-color。修改：Pokefan531。色彩处理作者：hunterk。公有领域。
- pixellate。Copyright (c) 2011, 2012 Fes。可因任何目的使用、复制、修改和分发，无论是否收费，但须保留版权声明和许可声明。按原样提供，作者不承担担保。

## 内置模拟器

mGBA 0.10.5。

源码：https://github.com/mgba-emu/mgba

标签 0.10.5，提交 26b7884bc25a5933960f3cdcd98bac1ae14d42e2。

这次构建在上述提交上应用了 `android/emulator/patches/0001-keep-savedata-on-unserialize.patch`（读回即时存档时保留游戏内存档）、`0002-run-ahead-audio-checkpoint.patch`、`0003-rtc-wallclock-offset.patch`（卡带时钟 = 系统时间 + 偏移）。构建脚本在仓库的 `android/emulator/rebuild-libretro.ps1`。

改动后的源码、补丁与构建脚本取得地址：<https://github.com/NOirBRight/pocket-museum-oss>。

许可是 Mozilla Public License 2.0。http://mozilla.org/MPL/2.0/

同一份内核里还编入了：

- blip_buf 1.1.0。Copyright (C) 2003-2009 Shay Green。GNU 宽通用公共许可证 2.1 版或更新版本。http://www.slack.net/~ant/
- inih。Copyright (C) 2009-2020 Ben Hoyt。BSD-3-Clause。https://github.com/benhoyt/inih

## 目录数据

名字和校验值来自 No-Intro 的 DAT（主库 20260615-161654，影像库 20260522-144016）。这些 DAT 文件里没有授权声明。

中文名的候选包括 rom-name-cn、Wikidata、LaunchBox 的元数据、OldmanEmu 的 2819 清单。另有一份内部整理的中文名候选，只作对照，不单独采用。

Wikidata 的结构化数据是 CC0。其余来源没有找到授权声明。LaunchBox 的再分发条款未核实。

常用译名按多个来源是否一致来取，不按固定的来源顺序。

## Pocket Block / KONKR POCKET

外观来自用户提供并认可的外观成品与 CMF。KONKR POCKET 是产品品牌标识；轮廓由参考渲染图近似拟合，并非官方丝印文件。未获得另行的品牌标识开放许可，不宣称其为开放素材。Poppins Bold 的版权与 OFL 1.1 全文见“开源许可”的 Poppins 章节。

## 平台页 Micro 印字

Game Boy Micro r46 背面印字及相应表现按 gekkio 参考衍生记录，署名 gekkio，采用 CC BY-SA 4.0。来源：https://gbhwdb.gekkio.fi/consoles/oxy/MJF10059445.html ；许可：https://creativecommons.org/licenses/by-sa/4.0/ 。模型原样采用 #236 自绘印字纹理，没有复制实拍照片或字体文件。商标和厂商标记不因此取得额外权利。

## 平台页 Game Boy Pocket 印字

Game Boy Pocket 红色款背面铭牌与序号条码图案衍生自 curbsideaudio 在 GBHWDB 发布的照片，署名 curbsideaudio，采用 CC BY-SA 4.0。来源：https://gbhwdb.gekkio.fi/consoles/mgb/curbsideaudio-1.html ；许可：https://creativecommons.org/licenses/by-sa/4.0/ 。条码按照片条纹转录重绘，序号未编造，应用内贴图经过缩小；没有复制实拍照片像素或字体文件。商标和厂商标记不因此取得额外权利。

## 平台页 Game Boy Advance SP AGS-101 铭牌

Game Boy Advance SP AGS-101 珍珠蓝的底部铭牌文字与排版，按 gekkio / gbhwdb contributors（Missingno_force）在 GBHWDB 发布的照片重排为几何字，署名 gekkio / gbhwdb contributors，采用 CC BY-SA 4.0。来源：https://gbhwdb.gekkio.fi/consoles/ags/XU30426483-2.html ；许可：https://creativecommons.org/licenses/by-sa/4.0/ 。条码和序列号未复刻；没有复制实拍照片像素或字体文件。商标和厂商标记不因此取得额外权利。
