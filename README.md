# Downloader C++

Downloader C++ is a Windows download manager with a native desktop application and a command-line downloader. The HTTP/HTTPS engine supports segmented transfers, bandwidth limits, fallback mirrors and checksum verification. The C++20 project is based on [Downloader](https://github.com/stevenke1981/Downloader).

Version 0.10.0 completes the native Win32 desktop app. It adds a menu bar, an SVG icon toolbar with search, a category sidebar with counts, and a sortable task list with progress bars, status and integrity colors. A segment bar shows each connection's progress. The app has dialogs for adding downloads, three-tab settings, task properties with an activity log, and About. It also offers an always-on-top compact window, queue import and export as JSON, drag and drop, and clipboard watching. You can switch between English and Traditional Chinese at runtime. All 35 interface icons are bundled SVG files drawn by a built-in renderer. The app icon is a multi-resolution `.ico` from 16 to 256 px.

## Install on Windows

Download **downloader-cpp-setup-windows-x64.exe** from the [v0.10.0 release](https://github.com/urfox101/downloader-cpp/releases/tag/v0.10.0). The installer supports Windows 10 and later on x64, runs for the current user, and offers English and Traditional Chinese. Launch **Downloader C++** from Start. Select the PATH option during setup to use the CLI from a newly opened terminal.

The release also provides **downloader-cpp-v0.10.0-windows-x86_64.zip**, a portable bundle you can extract without installing. It contains the four executables in `windows-x86_64`, the `libdlcore.a` static library, public headers and the SVG icon sources.

To verify a download in PowerShell, compare the hash below with its entry in the release's **SHA256SUMS.txt**.

~~~powershell
Get-FileHash .\downloader-cpp-setup-windows-x64.exe -Algorithm SHA256
~~~

### Command line

~~~powershell
dlx --help
dlx --schema
dlx --connections 4 --dir .\downloads https://example.org/file.zip
dlxctl --json doctor
~~~

Replace the example URL with the file you want to download. Use `dlx --json` with a URL to emit progress events as newline-delimited JSON. The control tool can list and export the queue, crawl links and list FTP directories. The project also contains protocol parsers that are not exposed as end-to-end download commands in this version.

### Optional browser extension

Open the installation directory in PowerShell and register the bundled Native Messaging host for the current user. Registration shares a host identifier with the upstream Downloader. Register this copy only if you intend to direct the browser to it.

~~~powershell
.\dlxctl.exe register-browser (Resolve-Path .\downloader-host.exe).Path
~~~

In Chrome, Brave or Edge, open the extensions page, enable developer mode, and choose **Load unpacked**. Select the installed **extension** folder and start the desktop application. If this copy is still the registered host, run ` .\dlxctl.exe unregister-browser ` before uninstalling and remove the extension in the browser. Windows Settings → Apps → Installed apps removes the desktop application.

## Build from source

Windows requires a C++20 MinGW-w64 x64 POSIX-thread toolchain, CMake 3.20+, Ninja and Inno Setup 6.5–6.7 for the installer. Install Python 3.9+ and the OpenSSL command-line tool for the tests.

~~~powershell
cmake -S . -B build-release-win64 -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_EXE_LINKER_FLAGS=-static -s"
cmake --build build-release-win64
ctest --test-dir build-release-win64 --output-on-failure
.\scripts\build-installer.ps1 -SrcDir .\build-release-win64
~~~

The installer is written to `dist/downloader-cpp-setup-windows-x64.exe`. On Linux the CLI and core build with a C++20 compiler, Ninja, CMake and OpenSSL development headers.

~~~sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
~~~

## License

Personal, noncommercial use is free. Commercial use, including internal business use and work for clients, requires a separate paid written license. 個人非商業用途免費。商業使用須事先取得付費書面授權。 Earlier grants and third-party component licenses continue to apply to the material they cover. [License](https://github.com/urfox101/downloader-cpp/blob/v0.10.0/LICENSE) · [Third-party notices](https://github.com/urfox101/downloader-cpp/blob/v0.10.0/THIRD-PARTY-NOTICES.txt) · [Commercial licensing inquiries](https://github.com/urfox101/downloader-cpp/issues)
