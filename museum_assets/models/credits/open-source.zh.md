# 开源许可（界面正文草稿）

横线以上不进应用。核对日期 2026-10-04；卡带模型一节 2026-10-05 加。

产品定义 05 的 1.7 写：进入后依次列出 mGBA 与 Godot。下面先列这两项，其余是随包许可自己要求附上的声明（blip_buf、inih、着色器、OpenCC 衍生表、Apache 各库、XZ for Java、Kotlin）。版面由票 16 定。LZ4 当前没有链进模拟器库，不写在本页。应用里的字体按 OFL 1.1 随包带上许可全文。卡带模型按它的许可署名，并写明改动。

“LCD 网格”和“复古液晶”两个滤镜的着色器是本项目自己写的（票 112），不在第三方清单里；应用里不再有按 GPL 提供的着色器，原先的 GPL 全文页已去掉。

---

# 开源许可

## 中文名字词语读音表

来自 python-pinyin / pypinyin 0.55.0 的词语读音，MIT License。源码：<https://github.com/mozillazg/python-pinyin/tree/v0.55.0>。

本项目的改动：在电脑上生成当前目录名字的全拼与首字母，只保留与 Android ICU 单字读音不同的项；去声调，ü 按现有规则写 u；加入按名字语境核对的少量词语校订。Python 库不进安装包，只分发生成的读音表。版权声明与完整许可随包放在 `licenses/pypinyin-MIT.txt`，来源与修改说明在 `licenses/NOTICE-search-pinyin.txt`；重生成脚本与校订依据见 `tools/catalog/SEARCH-PINYIN.md`。

## mGBA 0.10.5

Mozilla Public License 2.0。

This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL was not distributed with this file, You can obtain one at http://mozilla.org/MPL/2.0/.

源码：https://github.com/mgba-emu/mgba

标签 0.10.5，提交 26b7884bc25a5933960f3cdcd98bac1ae14d42e2。这次构建在该提交上应用了 `android/emulator/patches/0001-keep-savedata-on-unserialize.patch`、`0002-run-ahead-audio-checkpoint.patch`、`0003-rtc-wallclock-offset.patch`。构建脚本：`android/emulator/rebuild-libretro.ps1`。

改动后的源码、补丁与构建脚本取得地址：<https://github.com/NOirBRight/pocket-museum-oss>。

这份内核里还包含：

### blip_buf 1.1.0

Copyright (C) 2003-2009 Shay Green.

GNU Lesser General Public License, version 2.1 or later.

http://www.slack.net/~ant/

本库用于这份内核。本库及其使用受 LGPL-2.1 或更新版本约束。全文在安装包的 `licenses/blip_buf.txt`。

### inih

Copyright (C) 2009-2020 Ben Hoyt.

BSD-3-Clause。https://github.com/benhoyt/inih

再分发须保留版权声明、条件与免责声明。不得用作者姓名做背书。

## Godot Engine 4.7.2-stable

MIT License.

Copyright (c) 2014-present Godot Engine contributors.
Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

引擎仓库的第三方声明清单是该标签的 `COPYRIGHT.txt`。本页不逐项列出，因为没有拆开安装包核对这些库是否都在里面。

https://github.com/godotengine/godot

## 画面着色器

- lcd3x。Gigaherz。公有领域。
- dot。Themaister。公有领域。
- gba-color。Pokefan531 修改，hunterk 的色彩处理。公有领域。
- pixellate。Copyright (c) 2011, 2012 Fes。可因任何目的使用、复制、修改和分发，无论是否收费，但须保留版权声明和许可声明。按原样提供，作者不承担担保。

## 繁简对照表

来自 OpenCC（https://github.com/BYVoid/OpenCC）的 `TSPhrases.txt` 与 `TSCharacters.txt`，提交 3ac34aa439a9908dd49fa92b5174b46314787ac2。

Apache License 2.0。http://www.apache.org/licenses/LICENSE-2.0.txt

我们的改动：一行有多个简体候选时只取第一个；映射到自身的词保留。文件：`tools/catalog/data/t2s.tsv`。

## Apache 软件

下列库使用 Apache License 2.0。http://www.apache.org/licenses/LICENSE-2.0.txt

- Apache Commons Compress 1.27.1。Copyright 2002-2024 The Apache Software Foundation。
- Apache Commons Codec 1.17.1。Copyright 2002-2024 The Apache Software Foundation。
- Apache Commons IO 2.16.1。Copyright 2002-2024 The Apache Software Foundation。
- Apache Commons Lang 3.16.0。Copyright 2001-2024 The Apache Software Foundation。
- Kotlin 标准库 2.1.21。The Apache License, Version 2.0。
- JetBrains annotations 13.0。The Apache Software License, Version 2.0。

## OkHttp 4.12.0 与 Okio 3.6.0

更新下载使用 OkHttp；其传递依赖包含 Okio。两者均按 Apache License 2.0 分发，许可全文随包放在 `licenses/apache-2.0.txt`。

源码与许可：<https://github.com/square/okhttp/tree/parent-4.12.0>、<https://github.com/square/okio/tree/parent-3.6.0>。使用上游发布构件，未修改库源码。

OkHttp 内的 Public Suffix List 数据另按 MPL-2.0 分发；许可全文与 mGBA 共用 `licenses/mgba-MPL-2.0.txt`。保留上游原始通知：

> Note that publicsuffixes.gz is compiled from The Public Suffix List:
> https://publicsuffix.org/list/public_suffix_list.dat
>
> It is subject to the terms of the Mozilla Public License, v. 2.0:
> https://mozilla.org/MPL/2.0/

## XZ for Java 1.10

Copyright (C) The XZ for Java authors and contributors.

Permission to use, copy, modify, and/or distribute this software for any purpose with or without fee is hereby granted.

THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.

https://github.com/tukaani-project/xz-java

## C++ 标准库

本应用的模拟器库按 NDK r28c 的 `c++_static` 静态链接 libc++。NDK 的 NOTICE 里没有单独标出 libc++ 的许可条目。所用 NDK 的 NOTICE 应随构建材料保留，供下次核对。

## 字体

随应用分发的字体按 SIL Open Font License 1.1 提供。全文在安装包的 `licenses/OFL.txt`、`licenses/OFL-Teko.txt`、`licenses/OFL-FusionPixel.txt`。

## 卡带模型

展柜、陈列板和卡带详情里的 GBA 卡带模型由本项目自建，没有取用第三方模型的网格。米制主源和运行时派生步骤见本项目仓库的 `tools/models/cartridge/README.md`。

## Poppins — Pocket Block

Pocket Block 的 KONKR POCKET 标识使用 Poppins Bold 轮廓及自行拟合的 K 字形，并非官方丝印文件；字体文件不随应用分发，轮廓几何包含在外观模型及其按键说明图里。

Copyright 2020 The Poppins Project Authors (https://github.com/itfoundry/Poppins)

This Font Software is licensed under the SIL Open Font License, Version 1.1.
This license is copied below, and is also available with a FAQ at:
http://scripts.sil.org/OFL


-----------------------------------------------------------
SIL OPEN FONT LICENSE Version 1.1 - 26 February 2007
-----------------------------------------------------------

PREAMBLE
The goals of the Open Font License (OFL) are to stimulate worldwide
development of collaborative font projects, to support the font creation
efforts of academic and linguistic communities, and to provide a free and
open framework in which fonts may be shared and improved in partnership
with others.

The OFL allows the licensed fonts to be used, studied, modified and
redistributed freely as long as they are not sold by themselves. The
fonts, including any derivative works, can be bundled, embedded,
redistributed and/or sold with any software provided that any reserved
names are not used by derivative works. The fonts and derivatives,
however, cannot be released under any other type of license. The
requirement for fonts to remain under this license does not apply
to any document created using the fonts or their derivatives.

DEFINITIONS
"Font Software" refers to the set of files released by the Copyright
Holder(s) under this license and clearly marked as such. This may
include source files, build scripts and documentation.

"Reserved Font Name" refers to any names specified as such after the
copyright statement(s).

"Original Version" refers to the collection of Font Software components as
distributed by the Copyright Holder(s).

"Modified Version" refers to any derivative made by adding to, deleting,
or substituting -- in part or in whole -- any of the components of the
Original Version, by changing formats or by porting the Font Software to a
new environment.

"Author" refers to any designer, engineer, programmer, technical
writer or other person who contributed to the Font Software.

PERMISSION & CONDITIONS
Permission is hereby granted, free of charge, to any person obtaining
a copy of the Font Software, to use, study, copy, merge, embed, modify,
redistribute, and sell modified and unmodified copies of the Font
Software, subject to the following conditions:

1) Neither the Font Software nor any of its individual components,
in Original or Modified Versions, may be sold by itself.

2) Original or Modified Versions of the Font Software may be bundled,
redistributed and/or sold with any software, provided that each copy
contains the above copyright notice and this license. These can be
included either as stand-alone text files, human-readable headers or
in the appropriate machine-readable metadata fields within text or
binary files as long as those fields can be easily viewed by the user.

3) No Modified Version of the Font Software may use the Reserved Font
Name(s) unless explicit written permission is granted by the corresponding
Copyright Holder. This restriction only applies to the primary font name as
presented to the users.

4) The name(s) of the Copyright Holder(s) or the Author(s) of the Font
Software shall not be used to promote, endorse or advertise any
Modified Version, except to acknowledge the contribution(s) of the
Copyright Holder(s) and the Author(s) or with their explicit written
permission.

5) The Font Software, modified or unmodified, in part or in whole,
must be distributed entirely under this license, and must not be
distributed under any other license. The requirement for fonts to
remain under this license does not apply to any document created
using the Font Software.

TERMINATION
This license becomes null and void if any of the above conditions are
not met.

DISCLAIMER
THE FONT SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO ANY WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT
OF COPYRIGHT, PATENT, TRADEMARK, OR OTHER RIGHT. IN NO EVENT SHALL THE
COPYRIGHT HOLDER BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
INCLUDING ANY GENERAL, SPECIAL, INDIRECT, INCIDENTAL, OR CONSEQUENTIAL
DAMAGES, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM, OUT OF THE USE OR INABILITY TO USE THE FONT SOFTWARE OR FROM
OTHER DEALINGS IN THE FONT SOFTWARE.
