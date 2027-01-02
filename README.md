<p align="center">
  <a href="https://kans3d.github.io/en/">
    <img src="./KansEditor/Resources/Icon/Kanslogo.png" width="128" alt="Kans3D logo">
  </a>
</p>

<h1 align="center">Kans3D</h1>

<p align="center">English · <a href="README.zh-TW.md">繁體中文</a></p>

Welcome to the Kans3D source code.

Kans3D is an open source game engine with a full editor, free to use under the MIT License. The engine is written in C++, and games are made in C#. From this repository you can build the editor for Windows and Linux, change the engine, and contribute your improvements.

<p align="center">
  <img src="./.github/editor.webp" width="900" alt="Kans3D Editor with a chapel scene">
</p>

More information:

- [Download](https://kans3d.github.io/en/download/) — the ready-made version for Windows
- [User manual](https://kans3d.github.io/en/manual/) and [first game course](https://kans3d.github.io/en/manual/first-game/)
- [C# and C++ API](https://kans3d.github.io/en/api/)
- [Sample projects](https://kans3d.github.io/en/samples/)
- [Updates](https://kans3d.github.io/en/news/)

## What is included

| | |
| :-- | :-- |
| **Rendering** | Physically based and stylized materials, custom shaders, ray-traced shadows, reflections and global illumination, volumetric fog, a path tracer |
| **Animation** | State machines, blend trees, retargeting, inverse kinematics, facial expressions, and a timeline for cinematics |
| **Physics** | Rigid bodies, joints, ragdolls, cloth and spring bones |
| **Visual effects** | Node-based particle systems, simulated on the GPU or CPU |
| **2D** | Sprite editor, sprite animation, tilemaps, 2D lights and 2D physics |
| **Interface and audio** | UI designer with styles and animations, text in several languages, 3D sound, mixer buses and video playback |
| **Scripting** | C# on .NET 10 with hot reload, and C++ plugins |
| **Export** | Packaged Windows games, with .NET or compiled to native code |

## Branches

- **[master](https://github.com/kanzakishigure/Kans3D/tree/master)** holds the released versions. Each release has a tag, such as `v1.0.0`. Use it to make games.
- **[dev](https://github.com/kanzakishigure/Kans3D/tree/dev)** holds the current development. It contains the newest features and may be unstable. Pull requests go here.

## Getting up and running

These steps build the editor from source. To use the engine without compiling it, [download](https://kans3d.github.io/en/download/) the ready-made version.

### Windows

1. Install [Git](https://git-scm.com), [Python](https://www.python.org) 3.10 or newer, [CMake](https://cmake.org) 4.2 or newer, and **Visual Studio 2026** with the workload **Desktop development with C++**.

2. Get the source code:

   ```
   git clone https://github.com/kanzakishigure/Kans3D.git
   cd Kans3D
   git submodule update --init --recursive Kans3D/vendor
   ```

3. Run `script\Setup.bat`. It checks the other dependencies, such as the Vulkan SDK and .NET SDK 10, installs what is missing, and configures the project.

4. Build the editor:

   ```
   cmake --build build/windows-msvc --config Release --target KansEditor
   ```

5. Start `KansEditor.exe` in `build\windows-msvc\KansEditor\Release`.

### Linux

1. Install Git, Python 3.10 or newer, CMake 4.2 or newer, Ninja, and GCC or Clang.

2. Get the source code as described for Windows.

3. Run `./script/Setup.sh`. It installs missing packages through pacman, apt or dnf, and configures the project.

4. Build and start the editor:

   ```
   cmake --build build/linux-gcc --config Release --target KansEditor
   ./build/linux-gcc/KansEditor/Release/KansEditor
   ```

[Building from source](https://kans3d.github.io/en/manual/build) lists all requirements and options, and has solutions to common problems.

## Contributing

Report problems and suggest features in [Issues](https://github.com/kanzakishigure/Kans3D/issues). Code is contributed through pull requests to the `dev` branch. For larger changes, please open an issue first to discuss the approach.

## License

Kans3D is available under the [MIT License](LICENSE). The third-party libraries in `Kans3D/vendor` keep their own licenses.

## Additional notes

- The first build also compiles the third-party libraries and takes considerably longer than later ones.
- Running the editor requires a graphics card and driver with Vulkan 1.3 support.
- The automated tests are in a separate private repository. The engine builds without them.
