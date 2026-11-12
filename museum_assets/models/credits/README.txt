模型署名 / 版权信息
====================

本目录收录了 Pocket Museum 0.3.3 中与提取模型相关的署名、许可与来源说明。
所有内容均来自 APK 内的 assets/attribution、assets/licenses、assets/platform/models
以及项目公开仓库 https://github.com/NOirBRight/pocket-museum-oss

文件说明
--------
署名与许可说明.md                     提取整理版：按模型列出署名、许可与义务（建议先读这个）
来源清单.md / 来源清单.csv            每个 GLB 的内部来源路径、类型、状态与备注（逐个可查）
data-sources.zh.md / .en.md           应用内“数据来源”页原文（媒体、手柄图、印字、金手指等）
open-source.zh.md / .en.md            应用内“开源许可”页原文（mGBA、Godot、卡带模型等）
privacy.zh.md / .en.md                应用内隐私说明原文
model-manifest.json                   模型清单（内部来源路径、票号、状态、许可备注）
licenses/                             随包许可全文（Apache、MPL、OFL、CC 等）及各项 NOTICE
  ├── cartridge-CC-BY-SA-source-notice.txt   GBA 卡带模型的原作者与许可来源说明
  └── NOTICE-generic-controller.txt          “通用手柄说明图”的 CC BY 4.0 署名

最重要的两条
------------
1) gba_cartridge.glb
   原作者 DiniertoDesigns，原作品 “Gameboy Advance Cartridge”
   https://www.thingiverse.com/thing:6569544
   许可：Creative Commons Attribution-ShareAlike（原页面未写版本号）
   本项目做了改动（加电路板/触点、拆材质、加标签面与 UV、减面等）。
   再分发时必须：署名原作者 + 注明改动 + 以相同许可分享。

2) 其余主机/手柄模型
   几何体由项目自建，未公开授权（默认版权保留）。
   其中部分印字/贴图/配色参考了 GBHWDB 等来源，带 CC BY-SA 4.0 义务：
     gekkio / gbhwdb contributors / curbsideaudio / Perigeee / Evan-Amos(PD)
   详见“署名与许可说明.md”第 2 节。

关于“模型从哪来”
----------------
- 66 个 GLB 中，39 个是项目自建、4 个是配色基底、18 个是调色板派生、3 个是运行时合成、1 个是外部改编。
- 唯一能在公开网络找到原作的是 gba_cartridge.glb（Thingiverse thing:6569544）。
- 其余模型的来源路径都是开发者构建机上的本地路径（D:\gba-ticket...、am01s 挂载盘等），
  不是公开下载地址；公开仓库也只发布了 mGBA 和卡带模型，不含这些模型。
- 外部参考（照片/配色）见 来源清单.md 的“外部参考来源”一节。

注意
----
- GLB 文件内部没有写入作者、版权或许可元数据，署名信息只存在于本目录的文档中。
- 参考照片的 CC 许可不延伸为模型或商标授权；Nintendo / Sony 等商标归各自权利人。
- 应用内 open-source 页称卡带模型“自建”，但公开仓库与许可文件明确为 DiniertoDesigns 改编；
  再分发时请以仓库/许可文件为准。
