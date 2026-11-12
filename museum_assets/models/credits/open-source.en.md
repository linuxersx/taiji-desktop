# Open-source licenses (UI draft)

Everything above the line stays out of the app. Checked 2026-10-04; the cartridge model section was added 2026-10-05.

Product definition 05, section 1.7, says this screen lists mGBA, then Godot. Those two come first. The rest are notices the shipped licenses ask us to keep (blip_buf, inih, the shaders, the OpenCC-derived table, the Apache libraries, XZ for Java, and Kotlin). Ticket 16 decides the layout. LZ4 is not linked into the emulator library, so it is not on this page. The fonts in the app ship with their OFL 1.1 texts. The cartridge model is credited under its license, with our changes stated.

The shaders behind the LCD Grid and Retro LCD filters are written for this project (ticket 112), so they are not in the third-party list. No shader in the app is under the GPL any more, and the former GPL text screen is gone.

---

# Open-source licenses

## Context readings for Chinese names

Derived from the phrase readings in python-pinyin / pypinyin 0.55.0, under the MIT License. Source: <https://github.com/mozillazg/python-pinyin/tree/v0.55.0>.

Our changes: generate full pinyin and initials for the current catalog offline, retaining only entries differing from Android ICU single-character readings; remove tones, use u for ü, and add documented editorial phrase corrections. The Python library is not included in the app. The generated table is distributed with the full copyright and license in `licenses/pypinyin-MIT.txt` and source/modification notice in `licenses/NOTICE-search-pinyin.txt`. The generator and correction notes are in `tools/catalog/SEARCH-PINYIN.md`.

## mGBA 0.10.5

Mozilla Public License 2.0.

This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL was not distributed with this file, You can obtain one at http://mozilla.org/MPL/2.0/.

Source: https://github.com/mgba-emu/mgba

Tag 0.10.5, commit 26b7884bc25a5933960f3cdcd98bac1ae14d42e2. This build applies `android/emulator/patches/0001-keep-savedata-on-unserialize.patch`, `0002-run-ahead-audio-checkpoint.patch`, and `0003-rtc-wallclock-offset.patch` on that commit. Build script: `android/emulator/rebuild-libretro.ps1`.

Modified source, patch and build script: <https://github.com/NOirBRight/pocket-museum-oss>.

This core also includes:

### blip_buf 1.1.0

Copyright (C) 2003-2009 Shay Green.

GNU Lesser General Public License, version 2.1 or later.

http://www.slack.net/~ant/

This library is used in this core. The library and its use are covered by the LGPL-2.1 or later. The full text is `licenses/blip_buf.txt` in the package.

### inih

Copyright (C) 2009-2020 Ben Hoyt.

BSD-3-Clause. https://github.com/benhoyt/inih

Redistributions keep the copyright notice, the conditions, and the disclaimer. The author's name is not used to endorse derived products.

## Godot Engine 4.7.2-stable

MIT License.

Copyright (c) 2014-present Godot Engine contributors.
Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

Third-party notices for the engine repository are in `COPYRIGHT.txt` at that tag. This page does not list them one by one: the app package was not unpacked, so this list does not claim each of those libraries is inside it.

https://github.com/godotengine/godot

## Shaders

- lcd3x. Gigaherz. Public domain.
- dot. Themaister. Public domain.
- gba-color. Modified by Pokefan531. Color mangler by hunterk. Public domain.
- pixellate. Copyright (c) 2011, 2012 Fes. Permission to use, copy, modify, and/or distribute this software for any purpose with or without fee is hereby granted, provided that the above copyright notice and this permission notice appear in all copies. Provided as is, without warranty.

## Traditional-to-simplified table

Derived from OpenCC (https://github.com/BYVoid/OpenCC) `TSPhrases.txt` and `TSCharacters.txt`, commit 3ac34aa439a9908dd49fa92b5174b46314787ac2.

Apache License 2.0. http://www.apache.org/licenses/LICENSE-2.0.txt

Our changes: when a line has several simplified forms, only the first is kept; entries that map a word to itself are kept. File: `tools/catalog/data/t2s.tsv`.

## Apache software

These libraries use the Apache License 2.0. http://www.apache.org/licenses/LICENSE-2.0.txt

- Apache Commons Compress 1.27.1. Copyright 2002-2024 The Apache Software Foundation.
- Apache Commons Codec 1.17.1. Copyright 2002-2024 The Apache Software Foundation.
- Apache Commons IO 2.16.1. Copyright 2002-2024 The Apache Software Foundation.
- Apache Commons Lang 3.16.0. Copyright 2001-2024 The Apache Software Foundation.
- Kotlin standard library 2.1.21. The Apache License, Version 2.0.
- JetBrains annotations 13.0. The Apache Software License, Version 2.0.

## OkHttp 4.12.0 and Okio 3.6.0

Update downloads use OkHttp and its transitive dependency Okio. Both are distributed under the Apache License 2.0; the full license is included in `licenses/apache-2.0.txt`.

Source and licenses: <https://github.com/square/okhttp/tree/parent-4.12.0>, <https://github.com/square/okio/tree/parent-3.6.0>. Upstream release artifacts are used without library source modifications.

The Public Suffix List data included in OkHttp is separately under MPL-2.0; its full license is included with mGBA in `licenses/mgba-MPL-2.0.txt`. Upstream notice:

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

## C++ standard library

The emulator library statically links libc++ from NDK r28c (`c++_static`). The NDK NOTICE does not contain a separate libc++ license entry. Keep the NOTICE of the NDK used for the build so that entry can be checked later.

## Fonts

The fonts shipped in the app are under the SIL Open Font License 1.1. The full texts are `licenses/OFL.txt`, `licenses/OFL-Teko.txt`, and `licenses/OFL-FusionPixel.txt` in the package.

## Cartridge model

The GBA cartridge model used in the showcase, halls and cartridge details was built in-house, without using third-party model geometry. The metre-based source and runtime derivation are documented in `tools/models/cartridge/README.md` in this project’s repository.

## Poppins — Pocket Block

The Pocket Block KONKR POCKET mark uses Poppins Bold outlines and fitted K shapes, not an official print file. The font file is not bundled; outline geometry is included in the appearance model and its gamepad images.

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
