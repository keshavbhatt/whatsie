<p align="center">
  <img src="screenshots/banner.png" alt="Whatsie: WhatsApp Web, in a real desktop app" width="100%">
</p>

<h1 align="center">Whatsie</h1>

<p align="center">
  <b>WhatsApp Web, in a real desktop app.</b><br>
  Native notifications, a tray unread badge, calls and screen share, a real downloads
  manager, themes that follow the page, spell check, a proxy, and an optional app lock.
  Lightweight and open source, built with Qt&nbsp;6.
</p>

<p align="center">
  <img src="https://img.shields.io/badge/license-MIT-green" alt="MIT license">
  <img src="https://img.shields.io/badge/Qt-6.11-41cd52?logo=qt&logoColor=white" alt="Qt 6.11">
  <img src="https://img.shields.io/badge/C%2B%2B-20-00599c" alt="C++20">
  <img src="https://img.shields.io/badge/platform-Linux-333" alt="Linux">
</p>

---

## Why Whatsie

WhatsApp Web is great, but a browser tab is a poor home for it. Whatsie gives it a real
window: it stays in your tray, tells you when a message arrives, opens your downloads where
you expect them, and gets out of the way. It’s a thin, native shell, **no Electron**, so it
starts fast and stays light.

## Screenshots

<p align="center">
  <img src="screenshots/00-hero.png" alt="WhatsApp Web running in the Whatsie window" width="100%">
</p>

<table>
  <tr>
    <td width="50%"><img src="screenshots/01-lock.png" alt="Passcode lock screen"></td>
    <td width="50%"><img src="screenshots/02-appearance.png" alt="Appearance settings"></td>
  </tr>
  <tr>
    <td width="50%"><img src="screenshots/03-privacy.png" alt="Privacy and permission controls"></td>
    <td width="50%"><img src="screenshots/04-bug-report.png" alt="One-click bug report"></td>
  </tr>
  <tr>
    <td width="50%"><img src="screenshots/05-about.png" alt="About and diagnostics"></td>
    <td width="50%"></td>
  </tr>
</table>

## Features

**Desktop integration**
- Native notifications with contact avatars.
- System-tray icon with an unread badge, mute, and do-not-disturb.
- Single instance with `--profile` for multiple accounts; autostart at login.
- `whatsapp:` / `wa.me` links and a `--new-chat` command open straight into a chat.

**The web experience, done right**
- Light / dark / follow-system theming, kept in step with WhatsApp Web.
- Voice, video and screen-share calls (Wayland via the desktop portal), with a reliable
  full-screen exit hint.
- A real downloads window with history; drag-and-drop and paste of attachments.
- Zoom and interface scaling; optional smooth scrolling.
- System-language spell check with suggestions.

**Privacy & control**
- Per-site camera, microphone and location controls.
- Privacy blur to hide message text and media until you hover.
- A passcode **app lock** (PBKDF2) that covers every window and can lock on start, on hide,
  or after idle.
- HTTP / SOCKS5 network proxy with authentication.

**Honest about problems**
- A built-in **Report a bug** flow that pre-fills a GitHub issue with diagnostics, and the
  last crash if there was one, while keeping your messages private.

## Install

### Linux

<p align="center">
  <a href="https://snapcraft.io/whatsie"><img src="screenshots/badges/snap-store.png" alt="Get it from the Snap Store" height="56"></a>
  <a href="https://flathub.org/apps/com.ktechpit.whatsie"><img src="screenshots/badges/flathub.png" alt="Get it on Flathub" height="56"></a>
  <a href="https://aur.archlinux.org/packages/whatsie"><img src="screenshots/badges/aur.png" alt="Get it from the AUR" height="56"></a>
  <a href="https://github.com/keshavbhatt/whatsie/releases/latest"><img src="screenshots/badges/appimage.png" alt="Download as an AppImage" height="56"></a>
</p>

```sh
# Snap: any distro with snapd
sudo snap install whatsie

# Flatpak: from Flathub
flatpak install flathub com.ktechpit.whatsie

# Arch Linux (AUR): builds from source
yay -S whatsie      # or: paru -S whatsie
```

**AppImage** and a self-contained **`.deb`** (Qt bundled, installs on any modern
Debian/Ubuntu) are attached to the [latest release](https://github.com/keshavbhatt/whatsie/releases/latest).
Make the AppImage executable and run it (`chmod +x whatsie-*.AppImage`); install the deb with
`sudo apt install ./whatsie_*_amd64.deb`.

### Windows (x64)

Download the installer or portable build from the
[latest release](https://github.com/keshavbhatt/whatsie/releases/latest):

- **`whatsie-<version>-x64.msi`**: installer (Start Menu + Desktop shortcuts, in-place upgrades)
- **`whatsie-<version>-windows-x64.zip`**: portable, no install required

Windows 10/11, 64-bit; it bundles its own Qt runtime.

## Spell check

Whatsie bundles dictionaries for several languages (English, German, Spanish,
French, Italian, Russian, Ukrainian). Turn it on and pick a language in
**Settings → Advanced → Spell check**.

To add a language that isn't bundled, drop its Chromium `<code>.bdic` file into
the dictionaries folder. The **Open folder…** button in that same settings
section takes you straight there (then reopen the dialog to pick the language):

- **Snap:** `~/snap/whatsie/current/.local/share/ktechpit/whatsie/qtwebengine_dictionaries/`
- **Flatpak:** `~/.var/app/com.ktechpit.whatsie/data/ktechpit/whatsie/qtwebengine_dictionaries/`
- **Other:** `~/.local/share/ktechpit/whatsie/qtwebengine_dictionaries/`

`.bdic` is Chromium's compiled dictionary format. Convert a Hunspell `.dic`/`.aff`
pair with the `qwebengine_convert_dict` tool that ships with Qt WebEngine, e.g.
`qwebengine_convert_dict fr_FR.dic fr-FR.bdic`.

## Custom CSS

WhatsApp Web can be restyled without patching Whatsie. In **Settings → Appearance → Custom CSS**,
pick a local `.css` file; it is injected into `web.whatsapp.com` on the next reload.

The file must be plain CSS. Stylus/LESS userstyles are not valid as-is: the source needs the
LESS preprocessor and wraps every rule in `@-moz-document domain("web.whatsapp.com") { ... }`,
which Chromium does not support and drops, so nothing applies. Compile the source and remove
the `@-moz-document` wrapper first. The `/* ==UserStyle== */` metadata comment can stay, it is
inert.

For example, Catppuccin's WhatsApp Web style is distributed only as `catppuccin.user.less`:
<https://github.com/catppuccin/userstyles/tree/main/styles/whatsapp-web>

The CSS is applied only to the page, so the native tray menu and dialogs keep the selected
WhatsApp light/dark palette.

## Build from source

Requires Qt **6.11** (the version shipped by the snap `kf6-core24` runtime and the Flathub
KDE runtime), CMake ≥ 3.21, and a C++20 compiler.

```sh
# Development build against the KDE Qt 6.11 snap SDK (works on any distro)
sudo snap install kde-qt6-core24-sdk kf6-core24
scripts/dev-build.sh --tests    # configure + build + run the test suite
scripts/dev-run.sh              # launch

# …or with a system Qt >= 6.11
cmake -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Packagers can bundle only selected spell-check dictionaries with, e.g.,
`-DWHATSIE_DICTIONARIES="en-US;de-DE"` (empty, the default, bundles every
Hunspell dictionary found in `-DWHATSIE_HUNSPELL_DIR`, `/usr/share/hunspell`).

## Project layout

```
src/core      pure logic (settings, services), Qt Core only, unit-tested
src/web       WebEngine profile/page/view, injected scripts, the JS↔C++ bridge
src/platform  OS backends behind interfaces (notifications, autostart, files, …)
src/ui        QtWidgets: main window, dialogs, tray, lock screen
src/app       Application object, CLI, single instance
tests/        Qt Test suites (unit + offscreen smoke)
snap/         snap packaging (built in CI)
```

## Contributing

Found a bug? The fastest path is **Menu → About → Report a bug…**, which opens a pre-filled
issue with the diagnostics already attached. Otherwise, open an issue or a pull request;
the test suite runs with `scripts/dev-build.sh --tests`.

## License

[MIT](LICENSE) © Keshav Bhatt

<sub>WhatsApp is a trademark of WhatsApp LLC. Whatsie is an independent client and is not
affiliated with, endorsed by, or sponsored by WhatsApp or Meta.</sub>
