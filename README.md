# TerminatorSalvationiOS

**Terminator Salvation for Xbox 360, statically recompiled to native ARM64 for iOS with direct Metal rendering.**

ReXGlue translates the game's executable. The app reads levels, movies and sound from the player's own disc image. This repository contains the build scripts, host code and patches. Keep the image, generated sources, compiled app, signing material and shader recordings private.

The game is also in [Xenith](https://github.com/ibuhs/Xenith), one app for all of these ports.

## Contents

[Status](#status) · [How it works](#how-it-works) · [What you need](#what-you-need) · [Build](#build) · [Install and run](#install-and-run) · [Controls](#controls-hud-and-settings) · [Performance](#performance) · [Technical notes](#technical-notes) · [Repository layout](#repository-layout) · [License](#license)

## Status

| Area | Observed behavior |
| --- | --- |
| macOS | Title, menus, a new game with its opening film, saving, and Continue after a relaunch. All 18 levels were opened at 51 checkpoints and played for over a minute each by a scripted gamepad. The renderer paused and resumed |
| iPhone Duo | The first 5 minutes of the first launch: the shader build, the menus and play at 55.9 FPS on average (at most 60). No crash in that time |
| Disc | The executable's hash verified |

### Known issues

- The campaign has only been played in pieces by a script on the Mac, not from start to end.
- Two-player mode has not been tried.
- Leaving the app and coming back has been checked on the Mac only, with the same renderer pause the phone uses.

## How it works

```mermaid
flowchart LR
  ISO[Disc image] --> V[Verify and stage]
  V --> X[default.xex]
  X --> R[ReXGlue] --> C[C++] --> A[ARM64 app]
  ISO --> A
  A --> M[XeniOS Metal renderer]
```

| Component | Role |
| --- | --- |
| CPU | ReXGlue 0.13.1 translates PowerPC functions ahead of time |
| GPU | The Metal driver translates Xbox 360 shaders and records pipelines |
| System | The patched runtime handles guest memory, files and input. RemoteIO plays sound on iOS |

## What you need

Use an Apple Silicon Mac with Xcode, the iPhoneOS SDK, CMake 3.25 or later, Ninja, Python 3, the ReXGlue 0.13.1 ARM64 SDK, MoltenVK and a Release Ninja build of XeniOS. The Metal driver requires iOS 26 or later. Use your own development signing identity and provisioning profile.

### Verified disc revision

| Title ID | Media ID | Version | Disc |
| --- | --- | --- | --- |
| 455607D5 | 2B7F4651 | 0.0.0.1 | 1 of 1 |

[disc-manifest.json](disc-manifest.json) pins the executable hash.

## Build

Run from the project root. Use a private working directory under `local/`.

### 1. Translate the game code

```sh
rexglue_sdk='/path/to/extracted/rexglue-sdk'
iso='/path/to/Terminator Salvation.iso'
python3 stage.py "$iso"
(cd local && "$rexglue_sdk/bin/rexglue" codegen terminator_manifest.toml)
```

`stage.py` verifies the disc and extracts `default.xex`. Codegen translates about 55,200 functions.

### 2. Build the iOS runtime

The released ReXGlue 0.13.1 libraries target macOS, so the runtime is built from source with the [runtime patches](runtime-patches) applied. Set `moltenvk_ios` to the full path of `static/MoltenVK.xcframework/ios-arm64/libMoltenVK.a` in the MoltenVK package.

```sh
git clone --branch v0.13.1 --recurse-submodules \
  https://github.com/rexglue/rexglue-sdk.git local/rexglue-source
for patch in runtime-patches/*.patch; do
  git -C local/rexglue-source apply "$PWD/$patch" || exit 1
done
moltenvk_ios='/path/to/ios-arm64/libMoltenVK.a'
ios_sdk=$(xcrun --sdk iphoneos --show-sdk-path)
cmake -S local/rexglue-source -B local/rexglue-source/out/build/ios-arm64 -G Ninja \
  -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphoneos \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=18.0 \
  -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY -DCMAKE_MACOSX_BUNDLE=OFF \
  -DCMAKE_BUILD_TYPE=Release -DREXGLUE_BUILD_TESTS=OFF -DREXGLUE_ENABLE_TRACY=OFF \
  -DIconv_IS_BUILT_IN=OFF -DIconv_LIBRARY="$ios_sdk/usr/lib/libiconv.tbd" \
  -DREXGLUE_IOS_MOLTENVK_LIBRARY="$moltenvk_ios"
cmake --build local/rexglue-source/out/build/ios-arm64 --parallel 8 --target \
  rexapp rexxam rexxbdm rexfilesystem rexapu rexhid rexui rexgpu-xenos-vulkan \
  rexapu-sdl3 rexhid-sdl3 rexui-sdl3
```

The app expects the finished `.dylib` files in `local/rexglue-source/out/ios-arm64`.

### 3. Build the Metal driver

Build XeniOS for iOS first. The driver applies the [renderer patches](metal-driver/patches) to local copies of the affected source files. When Xcode has replaced the SDK version the XeniOS build was configured with, the scripts use the installed SDK.

```sh
XENIOS_SOURCE='/path/to/XeniOS' \
XENIOS_BUILD='/path/to/XeniOS/ios-release-build' \
REXGLUE_SDK="$rexglue_sdk" \
  metal-driver/build-ios.sh
```

The result is `local/xenios-gpu/ios/librexgpu-xenos-metal.dylib`.

### 4. Build the app

```sh
cmake -S ios-app -B local/build-ios -G Ninja \
  -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphoneos \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=18.0 \
  -DCMAKE_BUILD_TYPE=Release -DREXGLUE_RECOMP_OPTIMIZATION=O1 \
  -DREXGLUE_SDK="$rexglue_sdk" -DREXGLUE_IOS_SOURCE="$PWD/local/rexglue-source" \
  -DTERMINATOR_METAL_DRIVER="$PWD/local/xenios-gpu/ios/librexgpu-xenos-metal.dylib"
cmake --build local/build-ios --parallel 8
```

Place your own recorded `455607D5.xsh` and `455607D5.metal.xpso` in `local/shader-store/` before configuring to bundle them. Without recordings the app builds each pipeline on first use. See [Shader compilation](#shader-compilation).

### Windowed macOS build for testing

Build XeniOS for macOS with Ninja and LTO disabled. Set `XENIOS_SOURCE` and `XENIOS_BUILD` to the source and Mac build directories, respectively.

```sh
REXGLUE_SDK="$rexglue_sdk" sh metal-driver/build-mac.sh
cmake -S local -B local/build-mac -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DREXGLUE_RECOMP_OPTIMIZATION=O1 \
  -Drexglue_DIR="$rexglue_sdk/lib/cmake/rexglue"
cmake --build local/build-mac --parallel 8
cp local/xenios-gpu/librexgpu-xenos-metal.dylib local/build-mac/
local/build-mac/terminator --app.root="$PWD/local/mac-run" --title.game_root="$iso" \
  --gpu.driver=metal --apu.mute=true --ui.fullscreen=false --hid.shared_pads=true --kernel.headless=true
```

`TERMINATOR_INPUT=<file>` attaches a scripted gamepad that plays the commands written to that file ([input_script.cpp](mac-app/input_script.cpp)). The Mac build also accepts test commands there, such as `cmd luafile <file>`, which runs a Lua script inside the game ([test_commands.cpp](mac-app/test_commands.cpp)).

## Install and run

Sign the libraries in `local/build-ios/terminator.app/Frameworks` first. Embed a development profile for `org.terminatorrecomp.ios` and sign the app with matching entitlements. Install the signed app on the provisioned device. Use Finder file sharing to put the disc in the app's Documents folder as `Terminator Salvation.iso`. Preserve the space.

## Controls, HUD and settings

Use a gamepad or the touch controls. Press Start at the title. In play the left stick moves, the right stick looks, LT aims and RT fires. Start pauses. The overlay includes a movable control layout, Fit and Fill modes, frame rate, memory and thermal status.

In Settings, **Background shader compilation** takes effect after fully closing and reopening the game. It defaults to off. Turning it on can reduce pauses when new effects appear, but some draws still have to wait and effects can briefly look wrong. Both modes prebuild recorded pipelines at launch.

## Performance

The game runs at up to 60 frames per second.

On the iPhone Duo, the first 5 minutes of the first launch were measured at thermal state 2. Over all 53 windows of 300 frames, menus and loading included, the game averaged 55.2 FPS. The last 38 windows, about three and a half minutes, averaged 55.9 FPS: 31 of them at 55 FPS or more, the lowest at 33.2 FPS, and the longest frame 156 ms. In those windows 28 of 11,400 frames took over 50 ms. The GPU was 47–93% busy, mostly above 80%. Metal used at most 1.4 GB with about 1.9 GB left of the app's limit.

That first launch built the 1,501 recorded pipelines in 12.5 seconds. Those five minutes needed no new shaders.

On an Apple Silicon Mac, muted, the menus ran at 55–59.6 frames per second while nothing else was busy.

Five minutes in two checkpoints of level 2, with other programs also keeping the Mac busy (load average about 31), gave 60 windows of 300 frames: 56.1 frames per second on average, 59.6 in the median window and 27.6 in the slowest, which falls in the loading of a checkpoint. The GPU was at most 32% busy. In the opening levels and others, measured while the load average was 44–73, the game fell to 18–41 frames per second on average, so the processor is what limits it. Metal used at most 2.8 GB in a session of five levels.

Building the recorded pipelines took 10–12 seconds on that Mac.

## Technical notes

The [manifest](terminator_manifest.toml) names the game's `setjmp` and `longjmp`, translates `vexptefp` exactly and adds one hook. No functions or jump tables had to be declared. [game_fixes.cpp](game_fixes.cpp) holds the hooks into the game's code.

### A black screen at the start

The game creates an XAudio2 sound engine while it starts, ends it and creates another. To end one, the library unregisters its audio client, wakes the mixer's first thread and waits for the mixer's threads to leave. It relies on no request for sound being under way by then. ReXGlue returns from unregistering while the client's callback may still run, so the wake-up could start one more pass of the mixer instead of ending it. The second mixer thread then left, the first waited for it for ever, and the game waited for both.

This stopped the second Mac launch at a black screen. With the second thread held back by 30 ms it stopped every launch that was tried, and with the fix it started under the same delay. Unregistering now waits until the callback has returned, and a later callback does nothing.

The library also rebuilds the mixer's events with plain memory writes, which ReXGlue does not see, so the second engine found its "pass done" event still set from the first. The host events are reset first.

### Waiting for the GPU and the render thread

The Direct3D library in the game checks whether the GPU has caught up with `sub_82824478` and calls it again at once while the answer is "not yet". Its pauses translate to nothing, so a waiting thread would spin a whole core. The hook yields to other threads for the first millisecond of a wait and then sleeps 0.1 ms between checks.

The main thread waits for the render thread in a similar loop (`sub_822B3240`). On the Mac it used 39–87% of a core during the opening logos, and about 15% with a pause in that loop.

### A missing list

One Mac session crashed half a minute into the level `rail_02c`: an object was switched off while its flag for physics links was set, but the list of them was missing. The level played normally in the next run. The function now treats a missing list as an empty one and logs it. Why the list was missing is not known.

### Script errors

The engine calls its Lua functions outside any protected call. An error there reaches the engine's panic handler, which throws a C++ exception. The runtime has no C++ exceptions, so the app ended. A test met this by opening a checkpoint without the objective that the game stores with its own saves. The hook on `lua_call` (`sub_826C25F0`) makes the outermost calls with the game's own `lua_pcall`. The error is logged and only that one call is given up. Both checkpoints that had ended the app then played on.

### Shader compilation

The app merges bundled recordings into its cache and displays **Preparing shaders** while Metal builds stored pipelines. A previously unseen shader can pause the game on first use. The store recorded so far holds 454 shaders and 1,501 pipelines, all from the Mac; the first five minutes on the phone added none. A second round of 2.5 minutes at each of nine checkpoints found four new pipelines. On macOS it is under `~/Library/Caches/rexgpu-xenos-metal/shaders/shareable/`. Use [the merge tool](tools/merge_shader_store.py) with only this title's recordings. Keep the files private because they contain game code.

### Opening levels for testing

The game runs on GRIN's Diesel engine, whose logic is Lua. The Mac test build can run a Lua script inside the game (`cmd luafile <file>`), so a test can set the level and checkpoint in the player's profile and ask the game to start it. Shaders were recorded by opening all 18 levels at 51 checkpoints this way and playing each with a scripted gamepad. The phone build does not contain these commands.

### Occlusion queries

The renderer's iOS default (`fast`) was compared with `strict` on the Mac in five levels with the game's clock stopped, six pictures each. Both drew the same scenes, with similar small changes between pictures from grain and smoke.

### Leaving the app

On iOS the app asks the Metal driver to finish its work and stop (`RexMetalSetPaused`) when it loses the foreground, and resumes it on return. On the Mac the scripted gamepad makes the same call: pauses of 5 s, 0.2 s, 0.1 s and 45 s each reported the GPU idle, and play went on afterwards.

### Runtime patches

| Patch | Purpose |
| --- | --- |
| [0001](runtime-patches/0001-darwin-vm-region.patch) | Memory region queries on Darwin |
| [0002](runtime-patches/0002-ios-runtime-build.patch) | Build the runtime libraries for iPhoneOS |
| [0003](runtime-patches/0003-ios-metal-presentation.patch) | Present through the UIKit window's Metal layer |
| [0004](runtime-patches/0004-ios-guest-memory.patch) | Guest memory backing on iOS |
| [0005](runtime-patches/0005-stream-large-disc-images.patch) | Read large disc images in chunks when a whole-file mapping fails |
| [0006](runtime-patches/0006-ios-gpu-timing.patch) | GPU timing for the HUD |
| [0007](runtime-patches/0007-sdl-display-pixel-density.patch) | Selectable output pixel density |
| [0008](runtime-patches/0008-integer-resolve-destinations.patch) | Correct integer-format render-target copies |
| [0009](runtime-patches/0009-readback-size-limit.patch) | `gpu.xenos.readback_resolve_max_kb` |
| [0010](runtime-patches/0010-idle-yield-sleep.patch) | Idle workers sleep instead of spinning |
| [0011](runtime-patches/0011-guest-memory-uploads-at-submission-start.patch) | `gpu.vulkan.upload_guest_memory_at_submission_start` |
| [0012](runtime-patches/0012-pause-gpu-while-inactive.patch) | Stop GPU work while the app is not active |
| [0013](runtime-patches/0013-resolve-to-texture.patch) | `gpu.xenos.resolve_to_texture` |
| [0014](runtime-patches/0014-no-placeholder-pipelines.patch) | No render-thread stalls for shader compilation |
| [0015](runtime-patches/0015-reset-gpu-ring-on-initialization.patch) | Reset both GPU ring positions when a ring is initialized again |
| [0016](runtime-patches/0016-memexport-readback-changed-words.patch) | Copy back only the words a shader export changed |
| [0017](runtime-patches/0017-stream-large-packages.patch) | Read large STFS packages in chunks when a whole-file mapping fails |

Patches 0008, 0009 and 0011–0016 apply to the Vulkan fallback. On Metal, the app calls `RexMetalSetPaused` when it loses foreground access.

## Repository layout

| Path | Contents |
| --- | --- |
| `ios-app/`, `ios-cpu/` | UIKit host, controls, audio and CPU build |
| `mac-app/` | Windowed test host and scripted SDL gamepad |
| `metal-driver/` | Renderer adapter, patches and build scripts |
| `tools/`, `templates/` | Disc verification, shader merging and registration template |
| `local/` | Ignored private build files |

## License

The runtime patches and registration template retain the [ReXGlue license](third-party/ReXGlue-LICENSE). The driver headers mirror XeniOS and Xenia interfaces and retain their [license notice](third-party/XeniOS-LICENSE). The game and its assets belong to their respective owners.
