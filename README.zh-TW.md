<p align="center">
  <a href="https://kans3d.github.io/">
    <img src="./KansEditor/Resources/Icon/Kanslogo.png" width="128" alt="Kans3D 標誌">
  </a>
</p>

<h1 align="center">Kans3D</h1>

<p align="center"><a href="README.md">English</a> · 繁體中文</p>

Kans3D 是一套開放原始碼的遊戲引擎，內附完整的編輯器。引擎用 C++ 寫成，做遊戲時用 C#。採用 MIT 授權，個人和商業專案都可以免費使用。

如果你只想用 Kans3D 做遊戲，請直接[下載安裝檔](https://kans3d.github.io/download/)，不需要這裡的原始碼。如果你想修改引擎，或在 Linux 上使用，請照下面的步驟自行編譯。

<p align="center">
  <img src="./.github/editor.webp" width="900" alt="用 Kans3D 編輯器開啟的教堂場景">
</p>

- [使用手冊](https://kans3d.github.io/manual/)：第一次使用的話，建議從[第一個遊戲](https://kans3d.github.io/manual/first-game/)開始
- [範例專案](https://kans3d.github.io/samples/)
- [C# 與 C++ API](https://kans3d.github.io/api/)
- [每月更新](https://kans3d.github.io/news/)

## 功能

- **畫面**：寫實和卡通材質、自訂著色器、體積霧。陰影、反射和全域光照可以使用光線追蹤。
- **動畫**：狀態機、混合樹、動作重定向、IK 和表情，過場用時間軸製作。
- **物理**：剛體、關節、布娃娃、車輛、布料和彈簧骨。
- **特效**：用節點編輯的粒子系統，可以在 GPU 或 CPU 上執行。
- **2D**：Sprite 編輯與動畫、Tilemap、2D 燈光和 2D 物理。
- **介面與聲音**：UI 編輯器、多語言文字、立體音效、混音和影片播放。
- **程式**：C# 腳本在 .NET 10 上執行，改完存檔就會重新載入。引擎本身可以用 C++ 外掛擴充。
- **匯出**：把專案匯出成 Windows 遊戲，玩家不需要安裝引擎。

## 分支

- [`master`](https://github.com/kanzakishigure/Kans3D/tree/master) 是正式發佈的版本，每一版都有標籤，例如 `v1.0.0`。做遊戲請用這個分支。
- [`dev`](https://github.com/kanzakishigure/Kans3D/tree/dev) 是開發中的版本，有最新的功能，但可能不穩定。

## 在 Windows 上編譯

1. 安裝 [Git](https://git-scm.com)、[Python](https://www.python.org) 3.10 以上和 [CMake](https://cmake.org) 4.2 以上。

2. 安裝 **Visual Studio 2026**，安裝時勾選「使用 C++ 的桌面開發」。

3. 下載原始碼：

   ```
   git clone https://github.com/kanzakishigure/Kans3D.git
   cd Kans3D
   git submodule update --init --recursive Kans3D/vendor
   ```

4. 執行 `script\Setup.bat`。它會檢查還缺什麼（例如 Vulkan SDK 和 .NET SDK 10），幫你裝好，再產生專案檔。

5. 編譯編輯器。第一次要連第三方函式庫一起編譯，會花比較久的時間。

   ```
   cmake --build build/windows-msvc --config Release --target KansEditor
   ```

6. 完成後，執行 `build\windows-msvc\KansEditor\Release\KansEditor.exe`。顯示卡需要支援 Vulkan 1.3。

## 在 Linux 上編譯

1. 安裝 Git、Python 3.10 以上、CMake 4.2 以上、Ninja，以及 GCC 或 Clang。

2. 用上面第 3 步的指令下載原始碼。

3. 執行 `./script/Setup.sh`。它會用 pacman、apt 或 dnf 安裝缺少的套件，再產生專案檔。

4. 編譯並執行編輯器：

   ```
   cmake --build build/linux-gcc --config Release --target KansEditor
   ./build/linux-gcc/KansEditor/Release/KansEditor
   ```

其他選項和常見的編譯問題，請看[從原始碼建置](https://kans3d.github.io/manual/build)。

## 參與開發

遇到問題或想要新功能，歡迎到 [Issues](https://github.com/kanzakishigure/Kans3D/issues) 告訴我們。

如果你想貢獻程式碼，請對 `dev` 分支發 Pull Request。改動比較大的話，請先開 Issue 討論，以免白做。自動化測試放在另一個私有的儲存庫，沒有它也能編譯引擎。

## 授權

Kans3D 採用 [MIT 授權](LICENSE)。`Kans3D/vendor` 裡的第三方函式庫各有自己的授權條款。
