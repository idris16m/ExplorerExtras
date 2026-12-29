# Explorer Extras

> QTTabBar-style conveniences for File Explorer — subfolder hover tips, file previews, media playback, tab hover, address-bar crumbs, navigation-pane tips, recent folders — built the native way: an ordinary user-level process, nothing injected into `explorer.exe`.

<p align="center">
  <img src="docs/subfolder-tip.png" alt="Explorer Extras — subfolder hover tip" width="820">
</p>

<p align="center">
  <a href="https://github.com/idris16m/ExplorerExtras/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/idris16m/ExplorerExtras?style=for-the-badge&color=0078D4"></a>
  <a href="https://github.com/idris16m/ExplorerExtras/releases/latest"><img alt="Download" src="https://img.shields.io/badge/Download-Windows%20x64-0078D4?style=for-the-badge&logo=windows"></a>
  <img alt="Platform" src="https://img.shields.io/badge/Windows-10%20%7C%2011%20x64-0078D4?style=for-the-badge&logo=windows11">
  <a href="LICENSE"><img alt="License" src="https://img.shields.io/badge/License-MIT-green?style=for-the-badge"></a>
  <a href="https://www.paypal.com/donate/?business=enombonya%40gmail.com&currency_code=USD"><img alt="Donate" src="https://img.shields.io/badge/Donate-PayPal-00457C?style=for-the-badge&logo=paypal"></a>
</p>

---

## ✨ What it does

Rest the pointer on a folder and its contents appear beside it. Rest on a file and you get a preview — images, code, PDFs, audio and video — all without opening anything. The same trick works on window tabs, address-bar crumbs and the navigation pane.

| Feature | Status |
| --- | --- |
| Double-click empty space to go up a folder | ✅ |
| Hover a folder for a drill-down subfolder tip | ✅ |
| Hover a file for a preview, media included | ✅ |
| Adjustable image preview size (up to 1080 px for 4K displays) | ✅ |
| Same tip from a tab, address-bar crumb or navigation pane | ✅ |
| Drop files into a tip, springing folders open as you go | ✅ |
| Type to filter an open tip | ✅ |
| Recent folders in the tray, to get back to one you closed | ✅ |
| Windows 11-style settings window | ✅ |

## 📸 Screenshots

<p align="center">
  <img src="docs/subfolder-tip.png" alt="Subfolder tips" width="49%">
  <img src="docs/tab-hover.png" alt="Tab hover" width="49%">
  <img src="docs/breadcrumb-tip.png" alt="Address bar crumb" width="49%">
  <img src="docs/nav-pane-tip.png" alt="Navigation pane" width="49%">
  <img src="docs/filter.png" alt="Filtering a tip" width="49%">
  <img src="docs/drop.png" alt="Drag and drop" width="49%">
  <img src="docs/image-preview.png" alt="Image preview" width="49%">
  <img src="docs/code-preview.png" alt="Code preview" width="49%">
  <img src="docs/media-preview.png" alt="Media preview" width="49%">
  <img src="docs/settings.png" alt="Settings" width="49%">
</p>

## 💻 Compatibility

- **Windows 11** (22H2 and later) — full feature set, including rounded corners, dark mode and tab hover.
- **Windows 10** (20H2 and later, 64-bit) — all core features work; a few visual touches (rounded tab zones, accent colours) follow the OS theme.
- **Architecture:** x64 only. 32-bit Windows is not supported.
- **No installer, no elevation, no admin rights required.** A single executable.

> Older Windows (7 / 8.1) are not supported — the app relies on Windows 11 Explorer features (tabs, rounded corners, modern UI Automation) that do not exist there.

## 📥 Install

1. Go to **[Releases](https://github.com/idris16m/ExplorerExtras/releases/latest)** and download `ExplorerExtras-…-x64.zip`.
2. Extract `ExplorerExtras.exe` anywhere permanent (e.g. `C:\Tools\` or your user folder).
3. Run it. An icon appears in the notification area and it starts with Windows from then on.

> ⚠️ Do **not** run it straight out of the zip — Windows creates a temporary folder it will later delete, which breaks "start with Windows". Extract first.

## 💖 Donate

Explorer Extras is free and open source. If it saves you time or you just want to say thanks, a small donation is hugely appreciated:

<p align="center">
  <a href="https://www.paypal.com/donate/?business=enombonya%40gmail.com&currency_code=USD">
    <img src="https://www.paypalobjects.com/en_US/i/btn/btn_donateCC_LG.gif" alt="Donate with PayPal">
  </a>
</p>

Or send directly to **enombonya@gmail.com** via PayPal.

## 🔨 Build from source

Requires Visual Studio with the **Desktop development with C++** workload and a Windows SDK. Nothing else — no vcpkg, no NuGet, no submodules.

```powershell
git clone https://github.com/idris16m/ExplorerExtras.git
cd ExplorerExtras
.\build.ps1 -Configuration Release -Run
```

The project deliberately does not pin a platform toolset or SDK version, so it picks up whatever Visual Studio provides. See [`docs/TECHNICAL.md`](docs/TECHNICAL.md) for the full build-prerequisites and troubleshooting notes.

## 📚 Documentation

Everything about how it works — threading, hit testing, shell interop, the watchdog, diagnostics — lives in [`docs/TECHNICAL.md`](docs/TECHNICAL.md).

## 🙏 Credits

Originally created by **[Aryeh Silver](https://github.com/aryehsilver)**. This repository is a maintained fork. Explorer Extras is released under the [MIT License](LICENSE) — copyright (c) 2026 Aryeh Silver.

## 📄 License

[MIT](LICENSE) © 2026 Aryeh Silver.
