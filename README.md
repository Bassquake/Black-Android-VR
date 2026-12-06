# Black VR
Using the unofficial android port of Black from [RanggaCasper](https://github.com/RanggaCasper/Black-Android), I have added VR support.

![Screenshot of Black VR](https://github.com/Bassquake/Black-VR/blob/main/captures/com.bassquake.black.vr-20261206-135625.jpg)

[YouTube video](https://www.youtube.com/watch?v=xVwFgBVxQNE).

> [!NOTE]
> This project does not include any game assets. You must provide the files from your own legally acquired copy of the game to install or build.

## Installation

### Meta Quest
**You need:**
- A Meta Quest headset, a PC and a USB cable for the headset.
- Your own copy of original Xbox *Black* (USA or Europe): a disc image (`.iso`), or `default.xbe` with its data folders.

**1. Turn on developer mode** (once only, skip if already done)
- On your phone, open the **Meta Horizon** app.
- Go to **Devices**, pick your headset, then **Headset settings** → **Developer mode** → turn it **on**.
- If it asks you to make a developer account, make one (it's free), then try again.
- Restart the headset.

**2. Install the game**
- Download `black-vr-<version>-quest.apk` from the [Releases](../../releases) page.
- Install [SideQuest](https://sidequestvr.com/setup-howto) on your PC.
- Plug the headset into the PC.
- In the headset, choose **Allow** when it asks about USB debugging (tick **Always allow**).
- Drag the APK file onto the SideQuest window and wait for it to finish.

**3. Let the game see your files**
- In the headset, open **Library**, change the filter to **Unknown Sources** and open **Black VR**.
- If it asks for **all files access**, turn it **on**.
- Quit the app by pressing Meta button and then quit app.
- This makes a folder called **sdcard > Android > data > com.bassquake.black.vr > files > assets** on the headset.

**4. Copy the game in**
- In SideQuest, go to Files tab.
- Open **sdcard > Android > data > com.bassquake.black.vr > files > assets**
- Copy your Black (`.iso`), or `default.xbe` with its data folders into it.

**5. Play**
- Open **Black VR** again from **Unknown Sources**. It finds the game and starts.

Settings, saves and logs are in `Android/data/com.bassquake.black.vr/files` on the headset.

## Building
Building requires a Windows PC.

### 1. Clone the repository
```
git clone https://github.com/Bassquake/Black-Android-VR.git
```

### 2. Add the game files
Put `default.xbe` from the USA release in `assets/` (create folder if needed), or put the USA disc image (`.iso`) in `assets/` or `iso/`. The build extracts `default.xbe` from the image.

### 3. Install the dependencies
- [Visual Studio 2022](https://visualstudio.microsoft.com/downloads/) with *Desktop development with C++*. The recompiler runs on the PC.
- [Android Studio](https://developer.android.com/studio). In its SDK Manager, install Android SDK Platform 34, NDK `28.2.13676358` and CMake `3.31.6`.
- [Python](https://www.python.org/), needed only to extract `default.xbe` from a disc image.

### 4. Build
Run `build.bat`. It builds the recompiler, recompiles the xbe into `generated/game`, then builds `app/build/outputs/apk/release/black-vr-<version>-quest-arm64-v8a-release.apk` with Gradle. The first build compiles the whole game for arm64 and takes 30 to 90 minutes.

Install the APK with:
```
adb install -r app/build/outputs/apk/release/black-vr-<version>-quest-arm64-v8a-release.apk
```

Or simply use SideQuest.

## Credits
- [XboxXBE-Recomp](https://github.com/TGP482/XboxXBE-Recomp) by TGP482: the static recompiler and the portable runtime (Xbox kernel, XDK libraries and Direct3D 8) this port is built on.
- [SDL](https://github.com/libsdl-org/SDL), [glslang](https://github.com/KhronosGroup/glslang), [toml++](https://github.com/marzer/tomlplusplus) and [Dear ImGui](https://github.com/ocornut/imgui).
- [bagasromadon](https://github.com/bagasromadon): the touch controls' button skin.
- [xemu](https://github.com/xemu-project/xemu) and [Cxbx-Reloaded](https://github.com/Cxbx-Reloaded/Cxbx-Reloaded), which XboxXBE-Recomp used as references for Xbox hardware and API behavior.

*Black* is a trademark of its respective owners. This project is not affiliated with or endorsed by them.
