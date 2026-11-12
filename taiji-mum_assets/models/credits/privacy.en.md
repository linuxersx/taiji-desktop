# Network and privacy (UI draft)

Everything above the line stays out of the app. Follows the "permissions and privacy" part of product definition 11 and product definition 13 (device sync). In V2 device sync has one form only: two handhelds connected directly on the same Wi‑Fi or phone hotspot. WebDAV is not part of V2 and is not mentioned in the text.

---

# Network and privacy

## Works offline

Starting, scanning, identifying, browsing, playing, saving, your own cheats and importing a local media pack need no network.

The app never goes online on its own. It does not check for updates automatically, download in the background, or upload statistics.

## When it goes online

Only when you use one of these yourself:

- Checking for updates and downloading app upgrades or content updates: it requests the manifest and the files you pick from the Pocket Museum update server (`ayaneo-1305909189.file.myqcloud.com` and `ayaneo-1305909189.cos.accelerate.myqcloud.com`), operated by AYANEO. It does not upload anything from your library.
- Device sync: two handhelds on the same Wi‑Fi or phone hotspot connect to each other directly, with no server in between, and only when you open sync on both handhelds. The connection is encrypted from the start; the first time, each handheld shows a pairing code for you to compare, which confirms the other side really is your handheld.

Device sync passes these between the two handhelds:

- In-game saves, resume saves and save states, and the older copies of them that are kept so you can go back.
- Play history and favorites.
- Emulator settings: the global ones and each game's own. The button map is not sent; it stays on each handheld.
- Your own cheats and the cheat switches.
- ROM fingerprints (the SHA-1 of the contents and the size), used to tell whether both sides have the same game. ROM files themselves and file names are not sent.

The first time you use a network feature it tells you who it contacts and what it sends.

## What is never sent

- ROM files, file names and your library are not uploaded, and are not attached to update checks. Device sync does not send them either; it only exchanges the fingerprints described above.
- Saves, play history, favorites, settings and cheats are not sent to the update server or to any server. Sync passes this data only between the two handhelds you paired.
- There is no account and no analytics.

## What the other side can see

When you check for updates or download, the update server may record your IP address, the requested file and the time of access.

During device sync the data travels only between your two handhelds. Other devices on the same network can see that two devices are talking, not what is sent.
