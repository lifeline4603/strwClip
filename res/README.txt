strwClip — a lightweight replay buffer for Windows (Strawhat Fanclub)

strwClip keeps the last 2 minutes of your screen and sound in RAM. Press a hotkey and the last
30 s or 2 min is saved as an MP4. Nothing is written to disk until you save.

NEEDS
  Windows 10 or 11 and an AMD Radeon or NVIDIA GeForce GPU (it encodes on the GPU).
  NVIDIA: driver 471.41 (2021) or newer. HEVC needs a GTX 950 / 960 or newer.

INSTALL
  Run strwClip-Setup.exe (no admin needed). Or, portable: put strwclip.exe in a folder of its
  own (it keeps strwclip.ini and its log next to it) and run it.

START
  1. Start strwClip from the Start menu (or strwclip.exe).
  2. It lives in the tray: the play-button icon. There is no main window.
  3. Alt+F9 saves the last 30 s, Alt+F10 the last 2 min. Settings can add more hotkeys.
     Alt+F8 marks a moment: it shows as a flag in the clip editor.
     Discord on the save card makes a small copy: then press Ctrl+V in Discord (AMD only).
     Clips go to Videos\strwClip.

  Click the tray icon for the menu: save, clip library, open the clips folder, settings, pause, quit.
  Running strwclip.exe again opens the settings. "strwclip.exe --quit" closes it.

SETTINGS
  Clips      your saved clips with thumbnails: star, edit, copy, Discord copy, delete
  Recording  resolution, frame rate, bitrate, HEVC or H.264, mouse cursor, clips folder, game folders,
             clip size limit, Discord copy size
  Hotkeys    up to 8 shortcuts, each with its own clip length
  Audio      one desktop track, or separate tracks (e.g. the game, Discord, music, each on
             its own track in your editor). The microphone is off until you turn it on.
  Upload     optional automatic upload to your own Proton Drive, only while no game is
             running. Needs Proton's official Proton Drive CLI:
             https://proton.me/drive/download (CLI). You sign in on Proton's page;
             strwClip never sees your password.
  General    start with Windows, save sound, notification, hide strwClip from captures
             (keeps its windows out of clips, but they show black in screenshots / screen share),
             automatic updates (off by default; a warning explains what they do first)

CLIP EDITOR (optional add-on, pick it in the installer)
  Click Edit on the save card. Set the start and end, change each audio track's volume,
  then Save copy (name_edit.mp4) or Replace original (the original goes to the Recycle Bin).
  Cuts are frame-exact and tracks stay separate. Needs an AMD GPU for now.
  Keys: Space plays, Left / Right one frame (Shift: 1 s), I / O set start / end.

PRIVACY
  strwClip sends nothing anywhere unless you turn on Proton Drive upload or automatic updates
  (once a day it asks the update server for a new version: that server sees your IP address
  and strwClip version). See PRIVACY.md.

Clips are MP4 (HEVC tagged hvc1 or H.264, AAC audio, constant frame rate) and open directly in
Premiere Pro, DaVinci Resolve and VLC.
