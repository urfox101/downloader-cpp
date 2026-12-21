# Downloader

[![CI](https://github.com/urfox101/downloader-cpp/actions/workflows/ci.yml/badge.svg)](https://github.com/urfox101/downloader-cpp/actions/workflows/ci.yml)
[![Latest release](https://img.shields.io/github/v/release/urfox101/downloader-cpp)](https://github.com/urfox101/downloader-cpp/releases/latest)

A fast Windows download manager written in C++20, with a native desktop app, a command-line downloader and a remote-control tool. It is a C++ port of [Downloader](https://github.com/stevenke1981/Downloader) and follows its 0.9 feature set.

![Downloader main window](docs/images/main-window.png)

## Features

- **Segmented HTTP/HTTPS downloads** with resume, up to 32 connections per task, fallback mirrors, per-task and global speed limits, and MD5/SHA-1/SHA-256/SHA-512/BLAKE2b verification.
- **GitHub repositories:** paste a repository, branch or tag URL to download the project's source ZIP.
- **Site support** for YouTube (up to 1080p; the separate video and audio streams are muxed into one MP4 in process), X (including promoted posts and quoted posts; the highest-bitrate MP4 first, falling back to lower resolutions and then the HLS playlist when one fails; that last fallback saves the `.m3u8` playlist itself, not a downloaded and muxed video), Facebook Reels and Threads links (post and share links; the first video of a post).
- **Desktop app:** category sidebar, search, rounded progress bars, a segment bar for each connection, an always-on-top compact window, a tray icon, drag and drop, clipboard watching, JSON queue import and export, and English and Traditional Chinese.
- **Remote control API:** a token-protected local HTTP API and the `dlxctl` client for adding, waiting on and managing downloads from scripts.
- **Modules:** opt-in external resolver and hook programs. Each module must be approved and is pinned to the SHA-256 of its manifest.
- **Browser extension** for Chrome, Brave and Edge via Native Messaging.

## Install

Download **downloader-cpp-setup-windows-x64.exe** from the [latest release](https://github.com/urfox101/downloader-cpp/releases/latest).

- Supports Windows 10 and later, x64.
- Installs for the current user into `%LOCALAPPDATA%\Programs\Downloader`. Administrator rights are not needed.
- Upgrading from 0.10.0 or earlier moves the app out of the old `Downloader C++` folder automatically. Your settings and download queue are kept.
- Offers English and Traditional Chinese. Select the PATH option during setup to use `dlx` and `dlxctl` from a new terminal.

The **portable ZIP** (`downloader-cpp-v<version>-windows-x86_64.zip`) runs without installing. It also contains `libdlcore.a`, the public headers and the SVG icon sources.

To verify a download, compare its hash with **SHA256SUMS.txt** from the release:

~~~powershell
Get-FileHash .\downloader-cpp-setup-windows-x64.exe -Algorithm SHA256
~~~

## Command line

~~~powershell
dlx --connections 8 --dir .\downloads https://example.org/file.zip
dlx https://github.com/owner/repo            # source ZIP of the default branch
dlx --json https://example.org/file.zip      # progress as newline-delimited JSON
dlx --schema
~~~

`dlxctl` talks to a running app or to `dlxctl serve` over the remote API:

~~~powershell
$env:DOWNLOADER_REMOTE_TOKEN = dlxctl generate-token
dlxctl serve --bind 127.0.0.1:8765           # headless manager; run in its own terminal
dlxctl --json add https://example.org/file.zip   # returns the new download id
dlxctl wait <id>
dlxctl list
dlxctl modules list
dlxctl --json doctor
dlxctl help <command>
~~~

The desktop app can run the same API: turn on remote control in **Settings → Automation & Browser**.

Exit codes: 0 ok, 1 failed, 2 usage, 3 network, 4 auth, 5 verify, 6 conflict, 7 module, 130 interrupted.

## Browser extension

From the installation folder, register the Native Messaging host for the current user:

~~~powershell
.\dlxctl.exe register-browser (Resolve-Path .\downloader-host.exe).Path
~~~

Then load the extension:

1. In Chrome, Brave or Edge, open the extensions page.
2. Turn on developer mode and choose **Load unpacked**.
3. Select the installed `extension` folder.

The host identifier is shared with the upstream Downloader, so register only the copy you want the browser to use. Run `.\dlxctl.exe unregister-browser` before uninstalling.

## Build from source

Windows needs:

- a C++20 MinGW-w64 x64 toolchain with POSIX threads
- CMake 3.20 or later, and Ninja
- [Inno Setup 6](https://jrsoftware.org/isinfo.php) for the installer
- Python 3.9 or later and the OpenSSL command-line tool for the tests

~~~powershell
cmake -S . -B build-release-win64 -G Ninja -DCMAKE_BUILD_TYPE=Release -DDOWNLOADER_BUILD_TESTS=ON "-DCMAKE_EXE_LINKER_FLAGS=-static -s"
cmake --build build-release-win64
ctest --test-dir build-release-win64 --output-on-failure
.\scripts\build-installer.ps1 -SrcDir .\build-release-win64
~~~

The installer is written to `dist\downloader-cpp-setup-windows-x64.exe`.

On Linux, the core library and the CLI build with a C++20 compiler, CMake, Ninja and the OpenSSL development headers:

~~~sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DDOWNLOADER_BUILD_TESTS=ON
cmake --build build
ctest --test-dir build --output-on-failure
~~~

## License

Personal, noncommercial use is free. Commercial use, including internal business use and work for clients, requires a separate paid written license. 個人非商業用途免費；商業使用須事先取得付費書面授權。 Earlier grants and third-party component licenses continue to apply to the material they cover.

[License](LICENSE) · [Third-party notices](THIRD-PARTY-NOTICES.txt) · [Commercial licensing inquiries](https://github.com/urfox101/downloader-cpp/issues)
