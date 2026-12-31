<div align="center">

<img src="docs/assets/logo.png" width="128" alt="AEmulator Plus logo"/>

# AEmulator Plus

**Emulate almost any Android firmware — HTC Sense, TouchWiz, MIUI, AOSP — on a modern phone.** A fork of [AEmulator](https://github.com/uxazu/AEmulator) with more features and fixes.

**🇬🇧 English** · [🇷🇺 Русский](docs/i18n/README.ru.md) · [🇺🇦 Українська](docs/i18n/README.uk.md) · [🇩🇪 Deutsch](docs/i18n/README.de.md) · [🇫🇷 Français](docs/i18n/README.fr.md) · [🇪🇸 Español](docs/i18n/README.es.md) · [🇧🇷 Português](docs/i18n/README.pt-BR.md) · [🇮🇹 Italiano](docs/i18n/README.it.md) · [🇵🇱 Polski](docs/i18n/README.pl.md) · [🇹🇷 Türkçe](docs/i18n/README.tr.md) · [🇸🇦 العربية](docs/i18n/README.ar.md) · [🇮🇷 فارسی](docs/i18n/README.fa.md) · [🇮🇳 हिन्दी](docs/i18n/README.hi.md) · [🇮🇩 Indonesia](docs/i18n/README.id.md) · [🇻🇳 Tiếng Việt](docs/i18n/README.vi.md) · [🇨🇳 简体中文](docs/i18n/README.zh-CN.md) · [🇯🇵 日本語](docs/i18n/README.ja.md) · [🇰🇷 한국어](docs/i18n/README.ko.md)

</div>

---

AEmulator Plus boots a real Android 1.0–17 system image straight from a firmware file you already have. It translates the old ARM code with a patched QEMU, emulates the kernel’s binder, draws with your phone’s GPU and plays sound through Android’s audio stack — everything runs inside a normal app. This project was made almost entirely with Claude Sonnet 5.5 (and the original emulator with Opus 5.5), with some parts made using Gemini 3.6 Flash, Gemini 4 Hydrogen and Gemini 4 Neon.

## Features

- Import almost any firmware format: Android-x86 `.iso`, QEMU `.qcow2` disk images, CWM/TWRP ZIP, Samsung Odin `.tar.md5`, Google factory `.tgz`, `system.img`, OTA `system.new.dat.br`, Motorola `.sbf`, sparse images, EDL images, Spreadtrum `.pac`, HTC `.nbh`, HTC `RUU.exe`, K4 `.skw`, and many other formats
- **Firefox OS (B2G)** images from a vendor `update.zip` (tested against the ZTE Open): booted through the framework-less path with Gecko as the only program, with an emulated radio (SIM status, incoming calls and messages, signal), see [docs/firefox-os.md](docs/firefox-os.md) (not yet run on a device)
- **KaiOS 3 (Nokia 2780 Flip and similar)** images are recognised and imported, with a boot of their own (Treble HALs, then Gecko and api-daemon), a 240x320 screen and a keypad strip, see [docs/kaios.md](docs/kaios.md) (not built or run on a device)
- **Ubuntu Touch (UBports / Halium)** images are recognised and imported; armhf (16.04) ones get a boot that runs Unity8 on Mir (shown on a PC; not interactive, not built or run in the app), see [docs/ubuntu-touch.md](docs/ubuntu-touch.md) (the chain was run on a PC; the app was not built or run on a device)
- Vendor skins work as shipped if compatible: HTC Sense, Samsung TouchWiz, MIUI, AOSP
- Hardware graphics through the GL bridge, sound, touch and multitouch, network with a modern TLS proxy
- **Emulated GPS**: the guest gets a real GPS receiver (a HAL its own location service loads: satellites, NMEA, no mock flag) that you control while it runs — type coordinates, paste a map link, pick a point on a built-in map (offline outlines, optional street tiles) or let the position walk, ride or drive along a heading. See [docs/emulated-gps.md](docs/emulated-gps.md).
- **Host hardware codecs** (optional, experimental): the guest's video decoders and encoders (H.264, H.265, VP8, VP9, AV1, MPEG-4, H.263) and audio codecs (AAC, MP3, FLAC, Opus) run on the phone's hardware codecs instead of slow software ones, through an OpenMAX plugin the guest's own codec service loads (Android 8–16 guests that run an OMX codec service). See [docs/emulated-codec.md](docs/emulated-codec.md).
- **Editable on-screen gamepad**: the Gamepad input method draws controls you design yourself — add, move, resize and remove buttons, a D-pad and analog sticks, set their opacity, bind each to a gamepad button, a keyboard key or a point of the screen, keep several profiles, pick one per machine, and import / export them as files.
- **Import from clipboard**: copy a firmware download link or a git repository (a device dump such as `https://dumps.tadiphone.dev/dumps/<brand>/<device>/tree/?h=<branch>`), then “+” › Import from clipboard. Links are downloaded the way the catalog does; a repository’s branch is cloned and its boot, recovery, system, vendor, product … partitions are imported as one machine (no Git LFS)
- Shared memory-card folder for APKs, music and photos
- **VM screen themes and theme editor**: the navigation bar and the frame around the guest screen follow a theme — Original, Sunset, Gingerbread 2.x, Honeycomb 3.x, Holo 4.x or Lollipop 5.x — or your own, made in an editor with a live preview (key shapes and size, bar/key/pressed/frame colours, glow and halo, floating or flat bar, frame picture, rounded screen corners). Themes can be shared as `.aetheme` files. App settings › Appearance › VM screen theme.
- **Simulate foldable screen posture**: fold and unfold VM displays across Unfolded (Flat), Half-opened (Flex), and Folded (Closed) postures with synchronized device skins and Android `device_state` posture updates
- **Arrange your library**: press and hold a ROM and drag it up or down to reorder it (classic list and 0.0.0.3 grid), and group ROMs into named folders that open and close — drop a ROM on a folder, or use its ⋮ menu › Move to folder
- Material 3 Expressive interface in 19 languages
- Free and open source (GPL-3.0)

## Quick start

1. Download the APK from [Releases](https://github.com/somerandomusernam2/AEmulator-Plus/releases) and install it.
2. Open AEmulator Plus → **Add firmware** and pick the file. Import takes a few minutes.
3. Press **Start**. The first boot is slower: the system optimises its apps.
4. Use the ⋮ menu for volume, power button and logs; the ⚙️ button opens app settings and language.

## Requirements

- Android 5.0+ (before 8.0: OpenGL ES through the open GPU bridge, no Vulkan; needs an OpenGL ES 3.0 phone; not yet tested on a device) on a 64-bit ARM phone (arm64-v8a), or on a 32-bit ARM phone (armeabi-v7a; see [32-bit phones](#32-bit-arm-phones-armeabi-v7a) below)
- About 1–3 GB of free space per firmware
- A Snapdragon SoC is recommended, due to several issues with Mali GPUs

## 32-bit ARM phones (armeabi-v7a)

The APK also carries the ARMv7-A engines. On a phone with no 64-bit ABI (`Build.SUPPORTED_64_BIT_ABIS` is empty, which includes a 64-bit SoC running a 32-bit-only Android):

- Android 1.0 - 4.4 firmware, and x86-32 firmware up to Android 7.x, runs on the universal engine (QEMU 8.2.4 TCG translators built for ARMv7-A).
- Firmware of Android 5.0 - 17 that has **only a 32-bit side** (no `lib64`, no `app_process64`) runs on the native32 engine (`native/guest32`): its own ARM programs run on the phone's CPU, no translator. It needs `CONFIG_SECCOMP_FILTER` in the phone's kernel; the log says so when it is missing.
- arm64, x86-64 and Android 8.0+ x86 firmware, and any firmware with a 64-bit side, cannot run; the start fails with the reason.
- The GPU bridge (OpenGL ES and Vulkan), SELinux daemon, emulated VPN and native archive library are built for ARMv7-A (`sh native/arm32/build.sh`). Not yet run on a 32-bit phone.
- Still arm64 only: Windows Phone 8, the legacy 2.x engine and the closed GL servers (no source).

## Build from source

The tested app release build uses JDK 21 and Android SDK 36. See [build/source instructions](docs/build-source.md), including native toolchain details and signing. 

```bash
git clone https://github.com/somerandomusernam2/AEmulator-Plus.git
cd AEmulator-Plus
./gradlew copyReleaseApks
```

## Credits

AEmulator Plus grew out of the HTC Desire HD and HTC One M7 emulators by [the original author](https://t.me/istratiit_ech) — their engine made this project possible.

This is a modified fork of [uxazu/AEmulator](https://github.com/uxazu/AEmulator), which additionally uses many features from [drel4/AEmulator-Sunset](https://github.com/drel4/AEmulator-Sunset).
### Contributors 
#### Significant contributors - co-developers - huge thanks!
- @random-coder-26
#### Other contributors 
- @RYuhMine 
- @afonsocarolas
- @felipevidal640-hue 
- @power690
- @opuadm
- windowsaa
- TwrpGuy
- RVM

## Links

- My fork: [somerandomusernam2/AEmulator-Plus](https://github.com/somerandomusernam2/AEmulator-Plus)
- Upstream: [uxazu/AEmulator](https://github.com/uxazu/AEmulator)
- AEmulator-Sunset (huge credits for many features): [drel4/AEmulator-Sunset](https://github.com/drel4/AEmulator-Sunset)
- Author: [somerandomusername2](https://github.com/somerandomusernam2)
- Original author: [t.me/istratiit_ech](https://t.me/istratiit_ech)

- Official Telegram group: [t.me/aemulatorplus](https://t.me/aemulatorplus)

## License

GPL-3.0. Android, trademarks and firmware belong to their owners.

See [dated modification notices](NOTICE.md) and the [outstanding source/licensing audit](docs/license-audit.md). The GPL label is not a certification that every bundled prebuilt has complete matching source.
