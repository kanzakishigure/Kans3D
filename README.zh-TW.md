<p align="center">
  <a href="https://kans3d.github.io/">
    <img src="./KansEditor/Resources/Icon/Kanslogo.png" width="128" alt="Kans3D 標誌">
  </a>
</p>

<h1 align="center">Kans3D</h1>

<p align="center"><a href="README.md">English</a> · 繁體中文</p>

歡迎使用 Kans3D 原始碼。

Kans3D 是一款開放原始碼的遊戲引擎，內建完整的編輯器，以 MIT 授權免費提供。引擎以 C++ 編寫，遊戲使用 C# 開發。本專案可用於建置 Windows 與 Linux 版編輯器、修改引擎，以及參與開發。

<p align="center">
  <img src="./.github/editor.webp" width="900" alt="Kans3D 編輯器，開啟教堂場景">
</p>

相關資源：

- [下載](https://kans3d.github.io/download/)：已建置完成的 Windows 版本
- [使用手冊](https://kans3d.github.io/manual/)與[第一個遊戲](https://kans3d.github.io/manual/first-game/)課程
- [C# 與 C++ API](https://kans3d.github.io/api/)
- [範例專案](https://kans3d.github.io/samples/)
- [更新內容](https://kans3d.github.io/news/)

## 主要功能

| | |
| :-- | :-- |
| **渲染** | 基於物理與風格化的材質、自訂著色器、光線追蹤陰影、反射與全域光照、體積霧、路徑追蹤 |
| **動畫** | 狀態機、混合樹、動作重定向、反向運動學、臉部表情，以及製作過場的時間軸 |
| **物理** | 剛體、關節、布娃娃、布料與彈簧骨 |
| **視覺特效** | 節點式粒子系統，可由 GPU 或 CPU 模擬 |
| **2D** | Sprite 編輯器、Sprite 動畫、Tilemap、2D 燈光與 2D 物理 |
| **介面與聲音** | 支援樣式與動畫的 UI 設計工具、多語言文字、3D 音效、混音匯流排與影片播放 |
| **程式開發** | 以 .NET 10 執行的 C# 腳本，支援熱重載，並可使用 C++ 外掛 |
| **匯出** | 封裝 Windows 遊戲，可附帶 .NET 或編譯為原生程式 |

## 分支

- **[master](https://github.com/kanzakishigure/Kans3D/tree/master)**：正式發佈的版本，每個版本都有對應的標籤，例如 `v1.0.0`。製作遊戲請使用此分支。
- **[dev](https://github.com/kanzakishigure/Kans3D/tree/dev)**：開發中的版本，包含最新功能，可能不穩定。Pull Request 請以此分支為目標。

## 建置與執行

以下步驟從原始碼建置編輯器。若不需自行編譯，可直接[下載](https://kans3d.github.io/download/)已建置完成的版本。

### Windows

1. 安裝 [Git](https://git-scm.com)、[Python](https://www.python.org) 3.10 以上、[CMake](https://cmake.org) 4.2 以上，以及 **Visual Studio 2026**，並選取**使用 C++ 的桌面開發**工作負載。

2. 取得原始碼：

   ```
   git clone https://github.com/kanzakishigure/Kans3D.git
   cd Kans3D
   git submodule update --init --recursive Kans3D/vendor
   ```

3. 執行 `script\Setup.bat`。腳本會檢查 Vulkan SDK、.NET SDK 10 等其他相依套件，安裝缺少的項目並設定專案。

4. 建置編輯器：

   ```
   cmake --build build/windows-msvc --config Release --target KansEditor
   ```

5. 執行 `build\windows-msvc\KansEditor\Release` 中的 `KansEditor.exe`。

### Linux

1. 安裝 Git、Python 3.10 以上、CMake 4.2 以上、Ninja，以及 GCC 或 Clang。

2. 依照 Windows 的步驟 2 取得原始碼。

3. 執行 `./script/Setup.sh`。腳本會透過 pacman、apt 或 dnf 安裝缺少的套件並設定專案。

4. 建置並啟動編輯器：

   ```
   cmake --build build/linux-gcc --config Release --target KansEditor
   ./build/linux-gcc/KansEditor/Release/KansEditor
   ```

完整的需求、選項與常見問題，請見[從原始碼建置](https://kans3d.github.io/manual/build)。

## 參與開發

問題回報與功能建議請提交至 [Issues](https://github.com/kanzakishigure/Kans3D/issues)。程式碼請透過 Pull Request 提交至 `dev` 分支。較大的改動，建議先建立 Issue 討論做法。

## 授權

Kans3D 以 [MIT 授權](LICENSE)提供。`Kans3D/vendor` 中的第三方函式庫適用各自的授權條款。

## 其他說明

- 首次建置會一併編譯第三方函式庫，所需時間明顯比之後長。
- 執行編輯器需要支援 Vulkan 1.3 的顯示卡與驅動程式。
- 自動化測試位於另一個私有專案，沒有測試也能建置引擎。
