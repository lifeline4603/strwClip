# strwClip — v1.0: tray app with a clip library, Discord copies, a clip editor, Proton Drive upload and optional auto updates

Keeps the last 2 minutes of your screen and audio in RAM: video is encoded on the GPU (HEVC or H.264), audio is AAC. Press a hotkey and the last 30 s or 2 min is saved as an MP4. Nothing touches the disk until you save.

strwClip lives in the tray (the play-button icon). There's no main window.

| Hotkey  | Saves         |
|---------|---------------|
| Alt+F9  | last 30 s     |
| Alt+F10 | last 2 min    |
| Alt+F8  | nothing: marks this moment |

Change them in Settings, or add more (up to 8, each with its own length from 10 s to 10 min). You hear a short blip when you press one, and a card appears in the bottom-right corner when the clip is written, with a thumbnail, Discord, Play, (with the add-on) Edit, and show in folder. Clips go to `Videos\strwClip\strwClip_YYYY-MM-DD_HH-MM-SS.mp4`. While a game runs (or if it closed during the clip), they go into a folder named after it, e.g. `Videos\strwClip\Valorant\` (Settings → Recording → Game folders, on by default). The card then shows the game name. A clip starts at the keyframe just before the cut, so a 30 s save is 30–31 s long.

strwClip's own windows (menu, card, settings) show up in clips like any window. Settings → General → Hide strwClip from captures keeps them out, but then they're black in screenshots and screen sharing too.

**Marks:** press Alt+F8 when something happens. Every clip you save that contains that moment gets a mark there: a flag on the editor's timeline (Ctrl ← → jumps between them), kept when you cut or compress the clip. They are stored as MP4 chapters, so some players may show them too.

**Discord copy:** the Discord button (save card or library) makes a small copy in the background: H.264, all audio tracks mixed into one (your mic and Discord included, if you record them), at most 20 MB by default (Discord's free limit; Settings → Recording). When the card says so, press Ctrl+V in Discord. The picture gets smaller when the clip is too long for the size: 30 s fits at 1080p, 2 min at about 540p. The clip itself isn't touched. The copies sit in `%TEMP%\strwClip Discord` and are cleaned up after two days.

**Low disk space:** a card warns when there's room for fewer than about five of your longest clips (at least 2 GB).

## Tray menu

Click the tray icon (left or right). It has: a save row per hotkey, clip library, open clips folder, settings, the upload status (when upload is on; click it for the Upload page), pause/resume buffer, quit. The icon turns grey while the buffer is paused or not recording.

## Settings

- **Clips:** your saved clips, newest first, with a thumbnail, game, date, length and size. Filter by game or starred. Each clip has a star, Edit (with the add-on), Discord copy, copy the file (to paste anywhere), Play, show in folder, and Delete (to the Recycle Bin, asks first). Hover a button to see what it does. Thumbnails are decoded on the GPU in the background, only for the rows you see, and everything is freed when Settings closes.
- **Recording:** monitor, resolution (or the monitor's own size), frame rate, bitrate, codec (HEVC or H.264), mouse cursor (off by default; drawn on the GPU, including the inverting text cursor), clips folder, game folders, clip size limit, Discord copy size. With a **clip size limit**, a clip that's bigger is compressed to fit after saving, once no game runs: same codec and separate tracks, lower bitrate (and a smaller picture if needed). The original goes to the Recycle Bin. With upload on, the compressed clip is the one uploaded. It also shows how much RAM the buffer uses.
- **Hotkeys:** click a shortcut and press the new keys (Esc cancels, Backspace removes it), and pick how much each one saves. **Add hotkey** adds more, up to 8. The buffer keeps the longest one, so a 10 min hotkey needs a lot of RAM (the page shows how much).
- **Audio:**
  - *Desktop audio*: everything you hear goes on one track.
  - *Separate tracks*: make your own tracks and pick the apps for each, from a list of apps that are playing sound or by typing the .exe name. Two special tracks (one of each):
    - **Current game**: follows the game you're playing, with no setup per game. A game is any app running fullscreen (borderless or exclusive) that isn't a browser, video player or similar, or any app on the games list on that card (for windowed games; folded away until you press Show list). It sticks to the game until the game closes, so alt-tabbing doesn't lose it. The card shows the game it found.
    - **Everything else**: all the sound that isn't in another track.

    The default is A1 Game (everything else) + A2 Discord. For fully separate tracks, use e.g. A1 Current game, A2 Discord, A3 Cider, and no "everything else" track.
  - *Microphone*: off by default. When on, it gets its own track; you can pick the input device.
  - Live level meters per track. Audio format: AAC 48 kHz, 96–192 kbps per track.
- **Upload:** Proton Drive auto-upload (off until you turn it on, see below).
- **General:** start with Windows, save sound, notification card, and "Hide strwClip from captures" (off by default). When it's on, strwClip's windows never appear in your clips, but they also show black in screenshots and screen sharing. Windows can only hide a window from every capture at once. Automatic updates are here too (see below).

Changes take effect when you press **Save** at the bottom. Changes to recording or audio restart the buffer (it starts empty again). Settings are stored in `strwclip.ini` next to the exe, and the log in `strwclip.log` (the previous run is kept as `strwclip.old.log`).

## Automatic updates (optional)

Off by default. Turn them on in the installer or in Settings → General. Before they turn on, a warning lists what they do, and you press OK on each item. Once on, strwClip:

- (the warning plays a short attention sound, `res/update_warning.wav`, embedded in the app and the installer)
- downloads `latest.json` from the update address once a day (that server sees your IP address and strwClip version, nothing else is sent),
- downloads a newer installer (never while a game runs) into an `update` folder next to the exe, and keeps it only if its SHA-256 matches and its signature (ECDSA P-256, `tools/updsign.cpp`) checks out with the public key built into strwClip (`src/update_key.h`),
- shows an "Update ready" card, and installs on its own after 10 minutes without mouse or keyboard input and with no game running. **Update now** on the card or in Settings installs right away. The installer runs with `--silent`: it closes strwClip, updates the install with its current options and starts it again. The replay buffer starts empty.

Only installed copies update (the folder registered in Apps & features); a portable copy shows why it can't.

**Publishing an update:** create `src/update_url.local.h` (git ignores it) with `#define STRWCLIP_UPDATE_URL L"https://example.com/updates/"`, the https folder that holds `latest.json`. Without it, automatic updates are unavailable. Then bump the version and run `sh tools/release.sh`. It signs the installer with the key in `%USERPROFILE%\.strwclip\update_signing.key` (or `STRWCLIP_SIGN_KEY`) and writes `dist/latest.json`. Upload `strwClip-Setup-<version>.exe` and `latest.json` to the same folder on the server. **Back up the signing key and keep it out of the project:** without it, installed copies can't be updated any more; whoever has it can push code to every copy with auto updates on.

## Proton Drive upload

strwClip uploads with Proton's official [Proton Drive CLI](https://proton.me/support/drive-cli) (`proton-drive.exe`, 0.9.0 tested). You download it from Proton yourself and sign in once with `proton-drive auth login` (or **Sign in** on the Upload page). Sign-in happens on Proton's own page, and strwClip never sees your password. The session is kept in Windows Credential Manager.

- strwClip finds `proton-drive.exe` next to itself, on your PATH, or in `Downloads`, or you pick it with **Choose file…**.
- Every saved clip goes into a queue on disk (`upload_queue.txt` next to the exe), so it survives restarts. Clips upload one at a time to `/my-files/strwClip` (you can change the folder), at below-normal priority. Clips from a game folder go into the same folder on Drive (`/my-files/strwClip/Valorant`).
- **Nothing uploads while a game runs** (same game detection as the Current game track). An upload in progress stops the moment a game starts and starts over 20 s after the game closes. You can turn this off.
- Failed uploads retry after 30 s, 2 min, 10 min, then every 30 min. **Retry** tries right away.
- The save card says "UPLOAD QUEUED". The Upload page shows the account, queue, current upload, errors and the last uploads (`upload_done.txt`).
- **Copy link** on a recent upload makes a public Proton Drive link (anyone with it can watch) and copies it.
- Optional: move the local clip to the Recycle Bin after upload (off by default).
- **Upload them too** queues the clips in the clips folder (and its game folders) that were saved before upload was on (files already on Drive are skipped by the CLI).

## Clip editor (add-on)

An optional small editor (`strwclip-edit.exe`, about 1.5 MB), picked in the installer. Open it with **Edit** on the save card, from the Start menu (strwClip Editor), or by dropping a clip on it. It does two things:

- **Cut:** set the start and end (drag the handles on the timeline, or I / O at the playhead). Cuts are frame-exact: only the frames from the start up to the next keyframe (under 1 s) are re-encoded on the GPU, the rest is copied as it is, so saving takes a fraction of a second to a few seconds.
- **Volume per audio track** (0–200 %, or mute). Every track stays its own track. A track left at 100 % is copied untouched; a changed one is re-encoded (AAC, same bitrate).

**Save copy** writes `<name>_edit.mp4` next to the clip. **Replace original** puts the edited clip in its place and moves the original to the Recycle Bin. Keys: Space plays, ← → step one frame (Shift: 1 s), Home / End jump to the start / end, I / O set them.

## Install

`strwClip-Setup-<version>.exe` installs strwClip for your Windows user only. It needs no admin rights.

- It installs to `%LOCALAPPDATA%\Programs\strwClip` by default, and you can pick another folder.
- It adds a Start menu shortcut, an optional desktop shortcut, optional start with Windows, and an entry in Settings → Apps & features.
- **Clip editor (add-on)**, off by default: installs `strwclip-edit.exe` and a Start menu shortcut. An update keeps it as it was; turning it off removes it.
- **Automatic updates**, off by default: turning it on shows the warning first (see Automatic updates). An update keeps it as it was.
- It closes a running strwClip first. Running a newer setup updates in place and keeps your settings.
- If you ran strwClip from another folder before (with start with Windows on), it offers to bring that copy's settings and upload queue over.
- Uninstall from Apps & features, or run `uninstall.exe` in the install folder. You can keep your settings. Your clips are never deleted.

The portable zip works too: put `strwclip.exe` (and `strwclip-edit.exe` for the editor) in a folder of its own and run it.

## Run

```
strwclip.exe              start (if it's already running, this opens its settings)
strwclip.exe --console    also show the log in a console window
strwclip.exe --quit       quit the running instance
```

## Build

MinGW (MSYS2): `sh build.sh`. From a normal Command Prompt, `release.cmd` runs the release build through Git's `sh`. Two SDK headers go in `external/`:
- `git clone --depth 1 https://github.com/GPUOpen-LibrariesAndSDKs/AMF.git external/AMF` (AMD)
- `git clone --depth 1 --branch n11.1.5.3 https://github.com/FFmpeg/nv-codec-headers.git external/nv-codec-headers` (NVIDIA, MIT licensed)

GPU encoders: the GPU's vendor picks one, and if it fails to start the other is tried.
- AMD: AMF converter + AMF encoder (`src/encoder.cpp`).
- NVIDIA: D3D11 video processor (BGRA → NV12, scaling, BT.709 limited range) + NVENC (`src/encoder_nvenc.cpp`). It loads the driver's `nvEncodeAPI64.dll` at runtime, needs NVENC API 11.1 (driver 471.41 or newer), and uses preset P4 with high-quality tuning, VBR, no B-frames and no lookahead.

The log says which one runs (`[info] encoder: ...`).

`build.sh` also builds the clip editor, `strwclip-edit.exe` (`src/editor.cpp`): `src/mp4read.cpp` reads the clip, `src/decoder.cpp` decodes on the GPU (AMF), `src/aacdec.cpp` decodes AAC with Windows' decoder, and the save reuses the app's encoder and MP4 writer.

The exe gets its icon and version info from `res/strwclip.rc` (`res/strwclip.ico` is made by `py tools/make_icon.py`).

Release: quit strwClip, then run `sh tools/release.sh`. It builds the app and makes two files in `dist/`:
- `strwClip-Setup-<version>.exe`, the installer, built by `tools/build_setup.sh` from `src/setup/` with the app and the editor embedded as resources.
- `strwClip-<version>.zip`, the portable copy: both exes, `res/README.txt` and PRIVACY.md.

The version comes from `src/version.h`.

Visual Studio 2022 + CMake:
```
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

## Known limits

- **Current game:** it can take up to 2 s after a game starts to switch to it, and a fullscreen app that isn't a game (and isn't on the ignore list) counts as a game.
- **"Everything else" can leave out only one app.** That's a Windows limit: process loopback excludes one process tree. With Discord running, Game leaves out Discord. If you put two apps on their own tracks and both play at once, the second one is also heard in "everything else". The settings page warns about this.
- The same limit means the save blip can be heard in the "everything else" track of a *later* clip while one of your track apps (e.g. Discord) runs. Desktop mode never records it, and it never lands in the clip you just saved (it starts after the cut).
- Monitors of the first GPU only; HDR isn't handled; exclusive fullscreen not tested yet
- NVIDIA: built and partly tested on an AMD PC. The colour conversion was checked and the fallback works, but NVENC itself hasn't run on NVIDIA hardware yet. Laptops whose screen runs on the integrated GPU (NVIDIA Optimus) aren't supported, and Intel GPUs aren't either.
- Discord copies, the clip size limit and library thumbnails also need an AMD GPU for now (the buttons are hidden on NVIDIA).
- The clip size limit only applies to clips saved while it's on, not older ones or copies from the editor.
- Clip editor: decoding needs an AMD GPU for now (it says so on NVIDIA). While you drag the playhead it shows the nearest keyframe and the exact frame when you let go. A replaced clip isn't uploaded again if the original was already on Proton Drive.
- Automatic updates: only installed copies update. Installing restarts strwClip, so the replay buffer starts empty. If the signing key is lost, copies already out there can't be updated automatically any more (they'd need a manual install of a build with a new key).
- Upload: an interrupted upload starts over (the CLI can't resume). The CLI has no progress output, so the page shows elapsed time, not a percentage.

## License

Copyright © 2026 Strawhat Fanclub. [WTFPL](LICENSE), version 2.
