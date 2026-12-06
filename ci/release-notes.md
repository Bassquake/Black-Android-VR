<p align="center">
  <img src="https://raw.githubusercontent.com/Bassquake/Black-VR/main/app/src/main/res/mipmap-xxxhdpi/ic_launcher.png" width="96" alt="Black">
</p>

<h1 align="center">Black VR {{VERSION}}</h1>

<p align="center">
  VR for the original Xbox version of <b>Black</b> on Meta Quest, built on the unofficial Android port by
  <a href="https://github.com/RanggaCasper/Black-Android">RanggaCasper</a>,<br>
  statically recompiled with <a href="https://github.com/TGP482/XboxXBE-Recomp">XboxXBE-Recomp</a> and drawn with Vulkan and OpenXR.
</p>

<p align="center">
  <img src="https://img.shields.io/badge/Meta%20Quest-VR-1C1E20?logo=meta&logoColor=white" alt="Meta Quest">
  <img src="https://img.shields.io/badge/arch-arm64--v8a-blue" alt="arm64-v8a">
  <img src="https://img.shields.io/badge/Vulkan-1.1-AC162C?logo=vulkan&logoColor=white" alt="Vulkan 1.1">
  <img src="https://img.shields.io/badge/OpenXR-1.0-5C2D91" alt="OpenXR">
</p>

> [!IMPORTANT]
> This release contains **no game assets**. You need the files from your own legally acquired copy of *Black* (USA or Europe release).

## 📦 Download

| File | Size | SHA-256 |
| --- | --- | --- |
| [`{{APK}}`](https://github.com/Bassquake/Black-VR/releases/download/{{TAG}}/{{APK}}) | {{SIZE}} | `{{SHA256}}` |

## 🚀 Installation

- Turn on **developer mode** for your headset in the Meta Horizon phone app.
- Install **`{{APK}}`** with [SideQuest](https://sidequestvr.com/setup-howto) on your PC.
- In the headset, open **Black VR** from **Unknown Sources** in your Library and allow **all files access**.
- With the headset plugged into your PC, copy your `.iso` (or `default.xbe` and its folders) into the **`Black`** folder on the headset.
- Open **Black VR** again. It finds the game and starts.

The full steps are in the [README](https://github.com/Bassquake/Black-VR#meta-quest).

> [!TIP]
> Settings, saves and logs are stored in `Android/data/com.bassquake.black.vr/files` on the headset.

## ✨ Features

| | |
| --- | --- |
| 🥽 **VR** | Stereo 6DoF view, the gun in your hand and aimed with it, two-handed weapons, left hand mode, snap turning, aim zoom |
| 🖥️ **Graphics** | Headset resolution and refresh rate (72 / 80 / 90 Hz), dynamic resolution, bloom, fog, anti-aliasing, draw distance |
| ⚙️ **Options** | Head shake on/off, vibration, an in-headset settings panel (click both thumbsticks) |
| 💀 **Cheats** | Infinite ammo and grenades, rapid fire, no recoil, god mode, one-hit kills, game speed |

## 🥽 Requirements

- **Meta Quest** headset (tested on Quest 2)
- A **PC** and USB cable to install the game and copy your files

## 🙏 Credits

Android port by [RanggaCasper](https://github.com/RanggaCasper/Black-Android). Built on [XboxXBE-Recomp](https://github.com/TGP482/XboxXBE-Recomp) by **TGP482**, with [SDL](https://github.com/libsdl-org/SDL), [OpenXR](https://github.com/KhronosGroup/OpenXR-SDK), [glslang](https://github.com/KhronosGroup/glslang), [toml++](https://github.com/marzer/tomlplusplus) and [Dear ImGui](https://github.com/ocornut/imgui).

---
