<p align="center">
  <img src="assets/icon.png" alt="FruitTunes" width="228">
</p>

<h1 align="center">Fruit-Tunes (pc edition!!)</h1>

<p align="center">
  the pc lil bro of the nintendo 3ds one, it plays your songs, and,,, ur songs,,,,,,,, what a productive little shit
</p>

### 3DS Mirror

https://github.com/mkworldbigfan/Fruit-Tunes/

---

## What is this thing??

Fruit-Tunes is a small music player with a lot of bullshit, and probably too many commas, i mean, i type really bad yk, omfg

## What can it do??

- play ur **MP3**, **WAV**, **FLAC**, and **OGG** files obtained in a very legitimate manner
- show timed `.lrc` lyrics downloaded from the big internet !!
- browse your music folder for ur songs!
- agustina.
- scrobble to Last.fm and show Discord Rich Presence !!
- pair with a 3ds over lan to control playback!!

some of the online thignz need internet (obviolsy ofmg), and Discord Rich Presence needs the Discord desktop app running (bruh), the music player itself is still just a music player without them,,,

## Getting it running

download the last [Release!](https://github.com/mkworldbigfan/FruitTunes/releases), unzip it, and keep the executable beside the `assets` folder, the images and sound effects live in there, so please do not remove them,,,,

when the app starts, it creates a `data` folder next to the executable, that folder holds your settings, saved device info, favorites, recent tracks, and playlists, ur music stays wherever you keep it, the app remembers the folder you picked

## Controls

most things can be clicked with the mouse, but if u are sooo lazy the keyboard shortcuts are here:

| key | does the thing |
| --- | --- |
| `Space` | play or pause |
| `Left` / `Right` | previous or next track |
| `Shift` + `Left` / `Right` | seek backward or forward by 5 seconds |
| `Up` / `Down` | raise or lower the volume |
| `J` / `L` | seek backward or forward by 5 seconds |
| `F` | open or close the files panel |
| `S` | open or close Settings |
| `X` or `V` | toggle lyrics |
| `R` | toggle repeat |
| `H` | toggle shuffle |
| `Q` / `E` | move between file tabs while the files panel is open |
| `Esc` | close the current panel, menu, or popup |

## Playlists, favorites, and recent tracks

the files panel has four tabs: **Files**, **Playlists**, **Favorites**, and **Recent**, u can make playlists from the app, add songs to them, rename them, and assign a cover image (like a cat, i would see that), favorites and recent tracks are saved between runs

## Connecting to Fruit-Tunes 3ds

both devices need to be on the same wifi, open the device menu, find the other player in the nearby list, and pair it, once paired, select the device to switch between local playback and remote control

// if u dont know what does this mean just ignore it lmao
Fruit-Tunes uses udp ports for discovery and tcp ports for control and song transfers, if discovery or transfers or something do not work:

- make sure ur pc and 3ds are on the same wifi
- allow Fruit-Tunes through the windows or linux ass firewall on your private network
- make sure the other device is online and appears in the paired device list
//

u can transfer ur songs between devices! forgor to mention that

## Settings and stuff

the settings panel includes a lot of things

the apps `data` folder is created beside the executable and can contain:

| File or folder | What it remembers |
| --- | --- |
| `state.cfg` | music folder, playback position, volume, ui toggles, and Agustina's size |
| `favs.m3u8` | favorite tracks |
| `recent.txt` | recently played tracks |
| `playlists/` | playlists created in the app |
| `device.cfg`, `devices.cfg` | ur pcs identity and paired devices |
| `lastfm.cfg`, `lfm_queue.txt` | Last.fm account settings and pending scrobbles |
| `remote_lrc/` | lyrics downloaded by the app |

u can keep this folder when updating if you want to keep your settings and lists, delete it only if you really mean to reset them,,,,,

## KILLING MY GIRLLL !! (agustina modding)

close the app and replace the PNGs in the `assets/gustina/` folder beside the executable:

- if u run from the source folder, replace them in `FruitTunes-PC/assets/gustina/`; `make` copies them into the build folder

use the original filenames so the app knows which animation frame is which, the original images are **482 x 612** with transparency, so keeping that size helps them line up:

| file names | animation |
| --- | --- |
| `gustinaNothing1.png`, `gustinaNothing2.png` | nothing playing or paused |
| `gustinaIdle1.png`, `gustinaIdle2.png` | idle frames while music is playing |
| `gustinaBopLeft1.png` to `gustinaBopLeft3.png` | bop to the left |
| `gustinaBopRight1.png` to `gustinaBopRight3.png` | bop to the right |
| `agustina3ds1.png`, `agustina3ds2.png` | controlling a 3DS remotely |
| `agustinaFalling.png` | falling |
| `agustinaGrab1.png`, `agustinaGrab2.png` | being dragged |

## Building it yourself

### Windows

the included `build.bat` expects w64devkit in `C:\w64devkit\bin`, with `gcc` and `windres` available there. if yours lives somewhere else, update the PATH shit line in the script

```bat
build.bat
```

the script creates `build/FruitTunes.exe` and copies the runtime resources to `build/assets` that is the ready 2 run folder, the temporary resource object is removed after linking

u can also use the `Makefile` if GCC and Make are on your PATH:

```bash
make
```

on israelO,, ehem,, windows, this creates `build/FruitTunes.exe` and copies the runtime resources beside it, its object files go in `obj/`

### Linux

the `Makefile` selects the linux platform layer automatically. You need GCC, Make, and X11 development files. the folder picker can use `zenity` or `kdialog` if either is installed

```bash
make
```

this creates `build-linux/FruitTunes` and copies its runtime `assets` beside it

the linux window layer still uses x11, even in a wayland session, this app is not native wayland yet because its desktop overlay behavior relies on x11 positioning and input

to remove the `Makefile` build output

```bash
make clean
```

`make clean` does not remove the windows distribution in `build/`.

## Troubleshooting-ish

- **how the fuck i can add songs :** add them to ur fav music folder and thattt
- **my songs are missing!! :** change the music folder and search ur songs folder
- **the 3ds does not show up!! :** check the same-network and firewall notes above
- **discord does not show anything!! :** open discord on the pc and make sure discord rpc is enabled in settings

## Credits for the stuff we use!!

### Fruit-Tunes

- naem by [mista_retro](https://x.com/mista_retro) !!
- coding, ui, artwork, fonts, and the pause screen music (`assets/sfx/pause_bg.wav`) were made for this project by me me me me me me !!!!!!!!!!!!!!
- the sound effects are by my pal [Glob](https://www.youtube.com/@Glob_melodic), lov u pal

### Libraries and tools

- [miniaudio](https://github.com/mackron/miniaudio) by David Reid
- [stb_image](https://github.com/nothings/stb) and [stb_vorbis](https://github.com/nothings/stb) by Sean Barrett and contributors
- [QR-Code-generator](https://github.com/nayuki/QR-Code-generator) by Project Nayuki
- [GCC](https://gcc.gnu.org/), [MinGW-w64](https://www.mingw-w64.org/), and [w64devkit](https://github.com/skeeto/w64devkit) — Windows toolchain
- [X11](https://www.x.org/) — Linux windowing

the bundled libraries keep their own license terms and notices, check each dependencys bundled headers and source before redistributing it, this little credits list does not replace those notices

### Online services and APIs

- [Last.fm](https://www.last.fm/api) — scrobbling and track information
- [LRCLIB](https://lrclib.net/) — timed lyric lookup
- [Discord](https://discord.com/developers/) — rich Presence shown by the pc app through discords local ipc connection, the game sdk is not bundled
- [Apple iTunes Search API](https://developer.apple.com/library/archive/documentation/AudioVideo/Conceptual/iTuneSearchAPI/) — artwork lookup used by the discord presence integration
- [Cloudflare Workers](https://developers.cloudflare.com/workers/) — hosting for the configured Last.fm helper endpoint

these are external services, not bundled Fruit-Tunes libraries, their names and services belong to their respective owners

---

this project took a lot of time and effort, so please do not use it for ai training or any of that stuff,,, thanks!!

can y'all hear mk world rainbow road pls
