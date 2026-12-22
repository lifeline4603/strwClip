<div align="center">
    <img src="res/logo.png"
        title="strwClip" alt="logo" width="180"/>
    <h1>strwClip</h1>
    <p>
        medal, but actually good (and no data selling owo)
        <br>
        replay buffer, clip library, discord copies & a tiny editor
    </p>
</div>

## what is it
strwClip keeps the last bit of your screen and audio in your RAM. something cool happens, you press le epic hotkey, and it's saved as an MP4. nothing touches your disk until you press it.

it's a lightweight alternative to shit like medal, obs replay buffer and nvidia shadowplay. unlike medal, it doesn't have ads. it also doesn't [sell your personal data](https://medal.tv/privacy#us) because I don't have an account system for this. this can run fully locally with no internet access, and the features that do ping to the internet are fully optional and I heavily advise against them for the best privacy. if you do turn on automatic updates, we may keep your IP for 24h. we're currently working on making that 0 hours.

| hotkey | what it does |
|--------|--------------|
| `Alt+F9` | saves the last 30 seconds |
| `Alt+F10` | saves the last 2 minutes |
| `Alt+F8` | marks the moment, so you can find it in the editor |

you can change these, or have up to 8 save hotkeys with their own lengths :3

## what it can do
- **separate audio tracks.** game on one, discord on another, spotify on a third. your mic is off until you turn it on
- **clip library.** star, copy, play, edit and delete your clips, sorted into a folder per game
- **discord copies.** one button makes a copy that fits discord's upload limit, then you just press Ctrl+V
- **clip size limit.** clips over the size you pick get compressed until they fit
- **a tiny editor** (optional). premiere pro but actually optimized and with the features you need. cut, adjust audio, export, boom.
- **proton drive upload** (optional). waits until you're done playing, so it doesn't mess with your ping.
- **automatic updates** (optional). off by default, and it tells you exactly what it does before you turn it on

every setting is explained in the [docs](DOCS.md).

## installation
1. download `strwClip-Setup` from the [releases](../../releases)
2. open it, pick what you want and press install. it doesn't need admin (wow)
3. play something and press `Alt+F9`

boom! your clip should be in `Videos\strwClip`. if theres any issues please contact me via WFHpExKKnsngRstw@simao.me

> [!TIP]
> longer clips need more RAM. 2 minutes at the default quality is about 500 MB. the hotkeys page in the settings shows you how much yours will use.

> [!IMPORTANT]
> I'm poor so the installer has no signature, so windows might warn you about it. if you don't trust it, you can read the code and build it yourself. I actually encourage you to do this.

## does it work on nvidia
it should! everything is in there: recording, the editor, discord copies, thumbnails and the size limit. I have an AMD card though, so that's what I test on. if something breaks on your nvidia card, too fucking bad (I'll fix it plz send email thx xoxo)

intel graphics and laptops where the screen runs on the integrated GPU aren't supported, and neither is HDR. if you're using any of these in 2026, god help you.

## okay but isn't this vibe coded slop?
it is vibe coded, yea! same deal as [strwExtensions](https://github.com/lifeline4603/strwExtensions): I'm not charging any money for it, and it's under the WTFPL license, so you can just do whatever the fuck you want with it. if someone wants to remake it without AI, please do. you are also happy to branch off of it and make your own changes. I couldn't give too much of a fuck.

## privacy
your clips stay on your PC unless you upload or share them yourself. the full thing is in the [privacy policy](PRIVACY.md). whenever you have auto updates turned on, my server can see your ip every check. this is deleted after 24h but may be stored separately by my hosting provider. I am working on mitigating this. every user has the same rights as described in the CCPA and GDPR regardless of location. I hate privacy policies specific to regions.

## building it yourself
you need [MSYS2](https://www.msys2.org/) with mingw64 and git. run these in the project folder:
```
git clone --depth 1 https://github.com/GPUOpen-LibrariesAndSDKs/AMF.git external/AMF
git clone --depth 1 --branch n11.1.5.3 https://github.com/FFmpeg/nv-codec-headers.git external/nv-codec-headers
sh build.sh
```
visual studio works too, see the [docs](DOCS.md#build).

## license
```
            DO WHAT THE FUCK YOU WANT TO PUBLIC LICENSE
                    Version 2, December 2004

 Copyright (C) 2004 Sam Hocevar <sam@hocevar.net>

 Everyone is permitted to copy and distribute verbatim or modified
 copies of this license document, and changing it is allowed as long
 as the name is changed.

            DO WHAT THE FUCK YOU WANT TO PUBLIC LICENSE
   TERMS AND CONDITIONS FOR COPYING, DISTRIBUTION AND MODIFICATION

  0. You just DO WHAT THE FUCK YOU WANT TO.
```
