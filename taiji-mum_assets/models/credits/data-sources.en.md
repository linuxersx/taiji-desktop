# Data sources (UI draft)

Everything above the line stays out of the app. Checked 2026-10-04. Groups follow product definition 05, section 1.6. Names and terms follow `docs/licenses.md`. Slang shaders are not listed here. This page names only the GLSL shaders that ship with the app.

---

# Data sources

## Media

Images come from ScreenScraper and the sources named in its footer:

- Info: the ScreenScraper community, Wikipedia, GameFAQs, jeuxvideo.com, gametronik, gametdb, MobyGames
- Box textures: the ScreenScraper community, The Cover Project, GBAtemp, Hyperspin, Southtown-Homebrew
- Boxes: the ScreenScraper community, Hyperspin, EmuMovies, gametdb, flyers.arcade-museum.com
- Video: the ScreenScraper community, EmuMovies
- Screenshots and marquees: ScreenScraper, Progetto Snaps, Musée des jeux vidéo

Other images come from libretro-thumbnails (MobyGames, Fandom, and volunteer submissions).

Some box backs come from the [LaunchBox Games Database](https://gamesdb.launchbox-app.com/) and were uploaded by its community members. Each image's database ID, region, and original URL are recorded in the media pack manifest.

Images added by hand are credited one by one in the media pack notes.

Box art, labels, screenshots, and logos are copyrighted by each game's developers and publishers.

This app and the media pack are free of charge and non-commercial. The media pack is released under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 ([CC BY-NC-SA 4.0](https://creativecommons.org/licenses/by-nc-sa/4.0/)). That license covers only the parts we have the right to license.

## Generic controller image

Based on [White XBOX Controller](https://sketchfab.com/3d-models/white-xbox-controller-c46f717692b6497a9d6edee010a7bb67) by CREATRBOI (Sketchfab), licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). The colour was changed to black and the surface materials were adjusted; the logo was removed and the illustration pre-rendered, retaining the original geometry. This image does not represent the actual device or imply the author's endorsement.

## Cheats

Cheats come mainly from GameHacking.org and the people who wrote the codes. When a code has an author, the name is shown with that code.

The MiSTer Cheats_MiSTer repository mirrors GameHacking.org and is used to cross-check.

Some Japanese cheats come from the older flash-cart lists in the SuperCard archive. Those files mainly name 大胖子 and vicente as the people who compiled them.

Some Japanese cheats come from the Japanese wiki "ゲームボーイ＆アドバンス 改造コード集" (<https://wikiwiki.jp/gb_code/>). The site states no license; if removal is requested, this source is removed as a whole.

The [libretro-database](https://github.com/libretro/libretro-database) portion, and this launcher's Chinese translation of it, are provided under Creative Commons Attribution-ShareAlike 4.0 ([CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/)).

## Name references

Chinese proper names in cheat descriptions were checked against official Chinese editions and public name lists: Final Fantasy Pixel Remaster (FFGuide, Vorxu and official Square Enix pages), the official Fire Emblem Heroes guide (Traditional Chinese names converted to Simplified Chinese), official Chinese chip names from the Mega Man Battle Network collection (compiled by Bilibili Wiki), Simplified Chinese card names from Yu-Gi-Oh! Master Duel (compiled by YGOCDB), and official Pokémon names compiled by 52poke. The 52poke lists state CC BY-NC-SA 3.0; see https://wiki.52poke.com/wiki/神奇宝贝百科:版权声明 . This app uses only the official names themselves as factual names; the lists and working comparison tables are not distributed with the app.

## Shaders

- lcd3x. Author: Gigaherz. Public domain.
- dot. Author: Themaister. Public domain.
- gba-color. Modified by Pokefan531. Color mangler by hunterk. Public domain.
- pixellate. Copyright (c) 2011, 2012 Fes. Permission to use, copy, modify, and distribute it for any purpose, with or without fee, provided the copyright notice and the permission notice appear in all copies. Provided as is, without warranty.

## Built-in emulator

mGBA 0.10.5.

Source: https://github.com/mgba-emu/mgba

Tag 0.10.5, commit 26b7884bc25a5933960f3cdcd98bac1ae14d42e2.

This build applies `android/emulator/patches/0001-keep-savedata-on-unserialize.patch` (preserve in-game savedata on state load), `0002-run-ahead-audio-checkpoint.patch`, and `0003-rtc-wallclock-offset.patch` (cartridge clock = wall clock + hour offset) to the commit above. Build script: `android/emulator/rebuild-libretro.ps1`.

Modified source, patch and build script: <https://github.com/NOirBRight/pocket-museum-oss>.

License: Mozilla Public License 2.0. http://mozilla.org/MPL/2.0/

The same core also includes:

- blip_buf 1.1.0. Copyright (C) 2003-2009 Shay Green. GNU Lesser General Public License, version 2.1 or later. http://www.slack.net/~ant/
- inih. Copyright (C) 2009-2020 Ben Hoyt. BSD-3-Clause. https://github.com/benhoyt/inih

## Catalog data

Names and checksums come from No-Intro DAT files (main set 20260615-161654, video set 20260522-144016). Those DAT files contain no license grant.

Chinese name candidates include rom-name-cn, Wikidata, LaunchBox metadata, and the OldmanEmu 2819 list. An internally compiled Chinese name list is kept as a cross-check only and is never used on its own.

Structured data from Wikidata is CC0. The other sources have no license statement we could find. LaunchBox redistribution terms were not verified.

Common names are chosen from agreeing evidence, not from a fixed source order.

## Pocket Block / KONKR POCKET

Appearance derived from the user-supplied, approved exterior asset and CMF. KONKR POCKET is a product brand mark; the outlines approximate a reference rendering and are not an official print file. No separate open trademark license has been supplied; this mark is not represented as an open asset. See Poppins under Open-source licenses for its copyright and full OFL 1.1 text.

## Platform page Micro artwork

The Game Boy Micro r46 rear print and its representation are recorded as derived from gekkio's reference, credited to gekkio under CC BY-SA 4.0. Source: https://gbhwdb.gekkio.fi/consoles/oxy/MJF10059445.html ; license: https://creativecommons.org/licenses/by-sa/4.0/ . The model uses the unchanged artwork drawn for #236, without reference-photo pixels or font files. This does not grant additional rights to trademarks or manufacturer marks.

## Platform page Game Boy Pocket artwork

The red Game Boy Pocket rear label and serial barcode artwork are derived from curbsideaudio's photos on GBHWDB, credited to curbsideaudio under CC BY-SA 4.0. Source: https://gbhwdb.gekkio.fi/consoles/mgb/curbsideaudio-1.html ; license: https://creativecommons.org/licenses/by-sa/4.0/ . The barcode was transcribed from the photographed bars and redrawn, the serial number is not invented, and the in-app texture is downscaled; no reference-photo pixels or font files are copied. This does not grant additional rights to trademarks or manufacturer marks.

## Platform page Game Boy Advance SP AGS-101 label

The bottom label text and layout of the Pearl Blue Game Boy Advance SP AGS-101 were re-set as model geometry from photos by gekkio / gbhwdb contributors (Missingno_force) on GBHWDB, credited to gekkio / gbhwdb contributors under CC BY-SA 4.0. Source: https://gbhwdb.gekkio.fi/consoles/ags/XU30426483-2.html ; license: https://creativecommons.org/licenses/by-sa/4.0/ . The barcode and serial number are not reproduced; no reference-photo pixels or font files are copied. This does not grant additional rights to trademarks or manufacturer marks.
