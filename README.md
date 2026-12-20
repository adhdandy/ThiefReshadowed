# ThiefReshadowed

## Description

ThiefReshadowed runs **Thief: Deadly Shadows** (2004) as a native 64-bit game
on Windows, Linux, macOS, Android, iPhone and iPad, from your own copy of the
game.

It is a static recompilation. The game's program, `T3Main.exe`, is translated
into C by a recompiler and compiled again for each platform, with new parts
around it: a Vulkan renderer in place of Direct3D 8, OpenAL Soft audio in
place of Creative's EAX, controller and touch input, and fixes for the PC
version's long-standing problems. The original machine code is never run:
`T3Main.exe` is only read as data, and every function runs from its
recompiled version. Because each function is ordinary C, the game can be
patched, fixed and ported like any other source code.

The game's own files (levels, textures, sounds, movies) still come from your
install. Nothing of the game is included here.

## Features

**Platforms**

| Platform | What you get | Status |
|---|---|---|
| Windows (x64) | `ThiefReshadowed.exe` | Plays: level travel, saving and loading, mods, controllers |
| Linux (x64, ARM64) | `ThiefReshadowed`, needs a Vulkan 1.2 driver | Plays: menus, levels, saving and loading, sound, mods. Tried under WSL2, not yet on a native Linux driver |
| macOS (Apple silicon, macOS 12+) | `ThiefReshadowed.app` (Vulkan through MoltenVK) | Plays: menus, levels, saving and loading, sound, mods, HDR |
| Android (ARM64) | An app with the game's files and your mods inside | Plays at 60 fps on a recent phone, by touch or controller |
| iPhone and iPad (iOS 15+) | An `.ipa` with the game's files and your mods inside | Runs in Xcode's iPhone simulator; not yet tried on a device |

**Graphics**

- A native Vulkan renderer written for this game (no DXVK or other wrappers).
- Any resolution, fullscreen, borderless or windowed, with VSync and a frame
  limit. The game runs correctly above 60 fps, with even frame pacing.
- Optional HDR10 output, with the white and black levels tuned in the
  brightness popup over the game.
- Temporal anti-aliasing, and the original's crashing multisampling option
  made safe.
- Separate first-person and third-person field of view (60° to 130°). The bow
  and the mechanical eye zoom as before.
- Faster stencil shadows; the picture no longer drops to a blurry 60% size
  while the camera turns quickly, and bloom no longer flickers at high
  resolutions.
- All of these settings are on the options screen's A/V page and need no
  restart. The pause screen gets an Options tab, as on the Xbox.

**Sound**

- EAX 3 environmental audio through OpenAL Soft (DSOAL), on any system.

**Controls**

- **Controllers:** any controller SDL 3 knows (Xbox, PlayStation, Switch Pro and
  most others), through the game's own controller support from the Xbox version:
  analogue movement, vibration and the Xbox layout. Every menu works by
  controller, including choosing a save. Keyboard and mouse keep working
  alongside it.

  | Control | Gameplay | Menus |
  |---|---|---|
  | Left stick | Move and strafe, slowly or fast; move the lockpick | To the next button, save or arrow; changes a slider |
  | Right stick | Look | Move the pointer |
  | A / Cross | Use door, button, lever; pick up or drop | Click |
  | B / Circle | Wall flattening | Back |
  | X / Square | Crouch | Right click (deletes the chosen save) |
  | Y / Triangle | Jump, mantle, climb | |
  | LB | Choose item | |
  | RB | Choose weapon | |
  | LT | Use item | |
  | RT | Use weapon (hold to aim, release to fire) | |
  | D-pad left / right | Lean | As the left stick |
  | D-pad up / down | Zoom in / out | As the left stick |
  | L3 | Map | |
  | R3 | Zoom the bow | |
  | Start | Pause screen | Back |
  | Back / Select | First / third person | |

- **Touch (Android, iPhone and iPad):** on-screen controls in gameplay (a stick
  where your thumb lands, drag to look, and buttons for every action). In
  menus, books and maps a finger is the mouse. Hold a finger on a video for a
  second to skip it: a ring in the corner fills as you hold. Android's back
  button, or a swipe in from the left edge on iOS, is Esc. Using a real
  controller hides the touch controls.

**Mods**

- Drop a mod's folder into `Mods` and it applies the next time the game starts;
  delete it to remove it. A mod is a folder with `Content` or `System` inside,
  and downloads that wrap their mods in extra folders can go in as they are
  unpacked.
- Mods apply in the alphabetical order of their folders, and the later one
  wins where two change the same file, so a number prefix (`10 Textures`,
  `20 Fonts`) sets the priority.
- Loose textures, skeletal meshes and animations replace the ones packed in
  the levels, so texture packs and mods such as Garrett Animation Tweaks work.
- On phones, the mods are packed into the app when it is built.

**More**

- **Cloud saves (Android):** the save and load screens have a Cloud Saves
  button that keeps your saves in your own Google Drive, so a new phone can
  pick up where the old one left off.
- **Performance overlay:** F11 shows frames per second, frame times and a graph
  of the last 240 frames.
- **Portable:** no installer, launcher or registry entries needed. Settings live
  in `t3r.ini` beside the game.
- The startup logos are skipped, straight to the main menu.

## Install

You need **Thief: Deadly Shadows** from Steam or GOG, installed on a PC. The
launcher checks `T3Main.exe` against the known copies of the retail 1.1 build;
the GOG copy has not been verified yet and is let through with a warning. For
a Mac, copy the game's folder over from a PC.

The easiest way is the **ThiefReshadowed launcher**. It checks your copy of the
game, fetches the tools it needs, builds the game for your platform and
starts it. There is one launcher per system:

| Launcher | Builds |
|---|---|
| Windows (zip) | the Windows game and the Android app |
| Linux (AppImage) | the Linux game |
| macOS (zipped `.app`, Apple silicon) | the macOS game and the iPhone and iPad app (needs Xcode) |

1. Unpack the launcher and start it.
2. **Game:** pick your Thief: Deadly Shadows folder. The launcher checks that
   it is a version it can use.
3. **Platform:** pick what to build and where it goes.
4. **Build:** missing tools are listed with an Install button or are fetched
   for you. The first build takes a few minutes; later ones only redo what
   changed.
5. **Play:**
   - **Windows, Linux and macOS:** press Play. The output folder has its own
     copy of the game's files, its `Mods` folder and `t3r.ini`.
   - **Android:** connect the phone by USB with USB debugging on and press
     Deploy.
   - **iPhone and iPad:** the build is `ThiefReshadowed.ipa`, which is not
     signed for any device. Install it with a program that signs it with your
     Apple ID, such as Sideloadly or AltStore (or Xcode, with a developer
     account). Saves and settings are in the app's folder in the Files app.

On a Mac the game and the launcher are not notarised by Apple. The first time,
allow them under System Settings, Privacy & Security.

## Disclaimer

ThiefReshadowed is an unofficial fan project. It is not made, endorsed or
supported by Square Enix, Eidos Interactive or Ion Storm. Thief and Thief:
Deadly Shadows are trademarks of their owners.

No game code or data is included in this repository: you need your own,
legally bought copy of the game. The recompiler reads that copy when you
build. The generated sources (`build/*/gen`), and the Android and iOS apps
with the game's files inside them, are made from your copy. Keep them to
yourself and your own devices, and don't share them.

The software is provided as is, without warranty of any kind. Back up your
saves before you try it.
