# strwClip Privacy Policy

Effective date: 21/12/2026

strwClip is a replay buffer for Windows, made by Strawhat Fanclub. This policy explains what happens to your data when you use it. The short version is below and the full details follow it.

## Summary

- strwClip doesn't send anything to us. No accounts, no analytics and no telemetry.
- If you turn on automatic updates (optional, off by default), strwClip asks our update server once a day whether there's a new version. That request shows the server your IP address and your strwClip version, nothing else.
- Everything strwClip records or stores stays on your PC unless you move it yourself, or you turn on Proton Drive upload (optional, off by default).
- We hold no data about you, so there's nothing for us to sell, share or hand over.

## Your rights, wherever you live

Many people live where laws like the EU's GDPR or California's CCPA don't apply. We think everyone should have the same control over their data, so we give you the rights those laws describe, wherever you live. Today we hold no data about you, so in practice you already have all of them. If that ever changes, this section is our promise. See [Your rights](#your-rights).

## What strwClip stores on your PC

strwClip stores the following on your own computer. None of it is sent to us.

| What | Where | What it contains |
|------|-------|------------------|
| **Replay buffer** | Your PC's memory (RAM) only | The last few minutes of your screen and the audio tracks you chose. It's never written to disk unless you save a clip, and it's gone when strwClip closes or the buffer is paused. |
| **Saved clips** | Your clips folder (default `Videos\strwClip`) | Screen video and the audio tracks you set up: desktop or app audio, and your microphone **only if you turn it on** (it's off by default). |
| **Settings** | `strwclip.ini`, next to strwClip.exe | Your settings, including app names you added to audio tracks and your chosen microphone. |
| **Lists** | `starred.txt` and `compress_queue.txt`, next to strwClip.exe | The file paths of clips you starred, and of clips waiting to be compressed (only with a clip size limit). |
| **Discord copies** | `strwClip Discord` in your Windows temp folder | Smaller copies of clips you pressed **Discord** on, with all their audio tracks mixed into one (including your microphone, if the clip has it). strwClip only puts the copy on your clipboard; it's sent when you paste it in Discord yourself. Copies older than two days are deleted the next time you make one. |
| **Log** | `strwclip.log`, next to strwClip.exe | Technical messages used for troubleshooting: file paths (which can include your Windows user name), names and process IDs of apps strwClip records audio from, and error messages. The log of the run before is kept as `strwclip.old.log`; older ones are deleted. |
| **Start with Windows** | A Windows registry entry (`HKCU\...\Run`) | Only if you turn on "Start with Windows". Turning it off removes it. |
| **Downloaded updates** | An `update` folder next to strwClip.exe | Only with automatic updates on: the newest installer, until it's installed. It's deleted after the update. |

You can delete any of this at any time: delete the files, or delete the strwClip folder and your clips folder. strwClip's own windows (menu, notifications, settings) are kept out of your recordings.

## What we collect

**Nothing.** strwClip doesn't connect to any server run by us, unless you turn on automatic updates (see below). We never receive your clips, video, audio, screen contents, settings or log.

If you ask us for help with a problem, we may ask you to send your `strwclip.log`. Sending it is entirely up to you, and you can read it (and remove anything) before you do. We use a log you send only to fix your problem, and we delete it once the problem is solved, at the latest after 30 days.

If we ever add any form of diagnostics, it will be **off unless you turn it on**. You'll see exactly what would be sent before anything is sent, and we'll update this policy first.

## Proton Drive upload (optional)

strwClip can upload your saved clips to your own Proton Drive. It's off unless you turn it on. If you do:

- strwClip uses Proton's official Proton Drive CLI, which you download from Proton. Your clips go from your PC straight to your Proton account. They don't pass through us.
- You sign in on Proton's own sign-in page. strwClip never sees or stores your Proton password. The CLI keeps its sign-in session in Windows Credential Manager on your PC.
- strwClip keeps a list of clips waiting to upload (`upload_queue.txt`) and of finished uploads (`upload_done.txt`, the last 10,000) next to the app. Both stay on your PC.
- Clips are private in your Drive. A public link is made only when you press **Copy link** for a clip. Anyone who has that link can watch the clip, until you remove the link in Proton Drive.
- Proton's privacy policy applies to what you store there: https://proton.me/drive/privacy-policy. We recommend protecting your Proton account with a strong password and two-factor authentication.

## Automatic updates (optional)

strwClip can update itself. It's off unless you turn it on, in the installer or in Settings → General, and it shows a warning listing what it does before it turns on. If you turn it on:

- Once a day strwClip downloads a small file (`latest.json`) from our update server, and when there's a new version, its installer. Like any web request, this shows the server your **IP address**, the time, and a user agent with your **strwClip version** (for example `strwClip/0.8.0`). Nothing else is sent: no clips, no settings, no ID, no information about your PC or games.
- The files are on our own web server, at the hosting company Novonode owned by Infraly, LLC. IP logs are only held for 24h and are deleted immediately after, though Novonode may log connections to their servers separately.
- strwClip installs an update only if it's signed with our private key, which never leaves our PC. The installer runs with your Windows account's rights, like any program you install.
- Updates install when you haven't used the PC for 10 minutes and no game is running. strwClip restarts, and what was in the replay buffer at that moment is lost (it was never saved anywhere).
- You can turn it off at any time in Settings → General. When it's off, strwClip makes no update requests at all.

## Selling and sharing data

We don't sell or share your personal information, in the meaning of the CCPA or otherwise. We don't use your data for advertising.

## Requests from authorities

We hold no data about our users, so we have nothing to give if authorities ask. Your clips and files are on your own PC (and in your own Proton account, if you use upload).

## Security

Your data stays on your PC, so its security mostly depends on your PC and your accounts. Clips are normal video files; anyone with access to your PC or your clips folder can open them. Keep your Windows account protected, and be careful who you share clips with. No software is perfectly secure. If you find a security problem in strwClip, please tell us at WFHpExKKnsngRstw@simao.me.

## Your rights

You have these rights, wherever you live:

- **To know** what data we hold about you, and to get a copy of it
- **To have it corrected**
- **To have it deleted** ("right to be forgotten")
- **To limit or object** to how it's used
- **To withdraw consent** at any time, for anything you agreed to (for example a log you sent us)
- **To complain** to a data protection authority, if you're in a place that has one
- **Not to be treated differently** for using any of these rights

To use them, contact us at WFHpExKKnsngRstw@simao.me. We'll answer within 30 days.

## Changes to this policy

If this policy changes, we'll update the effective date above and describe the change in the release notes of the version it applies to. Changes will be announced in strwClip itself before they take effect.

## Contact

Support - WFHpExKKnsngRstw@simao.me