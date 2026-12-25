# RMG-VR

**Nintendo 64 games in a VR headset.** RMG-VR is an unofficial fork of
[Rosalie's Mupen GUI](https://github.com/Rosalie241/RMG) that renders N64 games to an OpenXR
headset, with VR builds of [GLideN64](https://github.com/gonetz/GLideN64) (in this repository) and
of [mupen64plus-core](https://github.com/iChris4/mupen64plus-core-VR).

**[Download the latest release](https://github.com/iChris4/RMG-VR/releases)** for Windows 10/11,
64-bit. It is a preview: expect rough edges, and please report problems in
[Issues](https://github.com/iChris4/RMG-VR/issues), not to RMG, GLideN64 or mupen64plus.

### What it does

- **Immersive 3D:** the game's world around you, seen from the game's own camera, with a view for
  each eye and head tracking (rotation and position). Frames that can't be shown in 3D go to a
  virtual screen.
- **Virtual screen:** the game on a large screen in front of you, in 3D or flat.
- **Skies, HUDs and 2D elements:** per-game rules place a game's 2D elements, for example its sky
  as a background all around, a HUD on the screen, a title screen as a backdrop. Rules for Super
  Mario 64, Mario Kart 64, F-Zero X and Rayman 2 come with the release. The element picker makes
  them for other games, in the headset or in a desktop window.
- **VR controllers as an N64 controller,** with rumble and a mapping you can change.
- **A menu in the headset,** used with laser pointers: pause, reset, savestates, VR settings,
  GLideN64's graphics settings, the element picker and the controller mapping.

### Getting started

1. You need an OpenXR runtime that supports OpenGL. It has been tested with SteamVR (PSVR2) and
   Virtual Desktop (Quest 3).
2. Unzip the release and run `RMG.exe`. It keeps its settings, saves and savestates in its own
   folder.
3. Click **VR** in the toolbar, check **Play in a VR headset**, then start a game: it shows in
   the headset.
4. Click the **left thumbstick** to open the VR menu. Hold the **menu button** (Start) to
   recentre the view; F8 on the keyboard does too.

VR works with the GLideN64 video plugin, the default. Other video plugins don't render to the
headset.

The VR source is on the `openxr-work` branch of this repository and of
[mupen64plus-core-VR](https://github.com/iChris4/mupen64plus-core-VR/tree/openxr-work), whose
[doc/vr](https://github.com/iChris4/mupen64plus-core-VR/tree/openxr-work/doc/vr) folder documents
the VR menu, issue reports and the agent server.

---

# Rosalie's Mupen GUI

Rosalie's Mupen GUI is a free and open-source mupen64plus front-end written in C++.

It offers a simple-to-use user interface.

## Download

#### Windows
You can download Rosalie's Mupen GUI on [Github Releases](https://github.com/Rosalie241/RMG/releases)

#### Linux
You can download Rosalie's Mupen GUI on 
* [Github Releases (AppImage)](https://github.com/Rosalie241/RMG/releases)
* [Flathub (Flatpak)](https://flathub.org/apps/details/com.github.Rosalie241.RMG)
* [Arch User Repository](https://aur.archlinux.org/packages/rmg)
* [Fedora COPR](https://copr.fedorainfracloud.org/coprs/rosalie/RMG/)

## Netplay

You can use netplay with the following methods:

### Port Forwarding

1) Download [rmg-netplay-server](https://github.com/Rosalie241/rmg-netplay-server/releases/latest)
2) Port forward the ports stated in the [rmg-netplay-server README](https://github.com/Rosalie241/rmg-netplay-server)
3) Create a JSON file with something similar to the following contents, but using your public IP instead of a local one:
```
{
  "some-server-name": "127.0.0.1"
}
```
If you want to add multiple servers instead:
```
{
  "some-server-name": "127.0.0.1",
  "some-server-name-2": "127.0.0.1"
}
```
4) Store the JSON file or upload it somewhere
5) Enter the JSON file path or URL in the "Server list URL" text box in the RMG settings dialog
6) The specified servers in the JSON file should appear in the RMG GUI


### Tunneling Software

1) Download [rmg-netplay-server](https://github.com/Rosalie241/rmg-netplay-server/releases/latest)
2) Download [Radmin VPN](https://www.radmin-vpn.com/)
3) Run and create or join a network in Radmin VPN
4) The host should run [rmg-netplay-server](https://github.com/Rosalie241/rmg-netplay-server)
5) The server should show up as `local-server` within the RMG GUI

## Support

You can ask for help or report issues on [Github](https://github.com/Rosalie241/RMG/issues/new)

## License

Rosalie's Mupen GUI is licensed under the [GNU General Public License v3.0](https://www.gnu.org/licenses/gpl-3.0.en.html).

## Showcase

![RomBrowser](Package/Screenshots/RomBrowser.png)
![InGame](Package/Screenshots/InGame.png)
![InputSettings](Package/Screenshots/InputSettings.png)

## Building

#### Linux
* Portable Debian/Ubuntu

  ```bash
  sudo apt-get -y install cmake libusb-1.0-0-dev libhidapi-dev libsamplerate0-dev libspeex-dev libminizip-dev libsdl3-dev libfreetype6-dev libgl1-mesa-dev libglu1-mesa-dev pkg-config zlib1g-dev binutils-dev libspeexdsp-dev qt6-base-dev qt6-websockets-dev libqt6svg6-dev libvulkan-dev build-essential nasm git zip ninja-build
  ./Source/Script/Build.sh Release
  ```
  
* Portable Fedora
  ```bash
  sudo dnf install libusb1-devel hidapi-devel libsamplerate-devel minizip-compat-devel SDL3-devel freetype-devel mesa-libGL-devel mesa-libGLU-devel pkgconfig zlib-ng-devel binutils-devel speexdsp-devel qt6-qtbase-devel qt6-qtsvg-devel qt6-qtwebsockets-devel vulkan-devel gcc-c++ nasm git ninja-build
  ./Source/Script/Build.sh Release
  ```

* Portable Arch Linux
  ```bash
  sudo pacman -S --needed make cmake gcc libusb hidapi freetype2 libpng qt6 sdl3 libsamplerate nasm minizip pkgconf vulkan-headers git
  ./Source/Script/Build.sh Release
  ```

* Portable OpenSUSE Tumbleweed
  ```bash
  sudo zypper install SDL3-devel cmake freetype2-devel gcc gcc-c++ libusb-1_0-devel libhidapi-devel libhidapi-hidraw0 libpng16-devel libsamplerate-devel make nasm ninja pkgconf-pkg-config speex-devel vulkan-devel zlib-devel qt6-tools-devel qt6-opengl-devel qt6-widgets-devel qt6-svg-devel minizip-devel git
  ./Source/Script/Build.sh Release
  ```

When it's done building, executables can be found in `Bin/Release`

* Installation/Packaging
```bash
export src_dir="$(pwd)"
export build_dir="$(pwd)/build"
mkdir -p "$build_dir"
cmake -S "$src_dir" -B "$build_dir" -DCMAKE_BUILD_TYPE="Release" -DPORTABLE_INSTALL="OFF" -DCMAKE_INSTALL_PREFIX="/usr" -G "Ninja"
cmake --build "$build_dir"
cmake --install "$build_dir" --prefix="/usr"
```

#### Windows
* Download & Install [MSYS2](https://www.msys2.org/) (UCRT64)
```bash
pacman -S --needed make mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-libusb mingw-w64-ucrt-x86_64-hidapi mingw-w64-ucrt-x86_64-freetype mingw-w64-ucrt-x86_64-libpng mingw-w64-ucrt-x86_64-qt6 mingw-w64-ucrt-x86_64-sdl3 mingw-w64-ucrt-x86_64-speexdsp mingw-w64-ucrt-x86_64-libsamplerate mingw-w64-ucrt-x86_64-libusb mingw-w64-ucrt-x86_64-nasm mingw-w64-ucrt-x86_64-minizip mingw-w64-ucrt-x86_64-vulkan-headers git
./Source/Script/Build.sh Release
```

When it's done building, executables can be found in `Bin/Release`
