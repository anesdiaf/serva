# Serva - Windows System Monitor

Serva is a real-time system monitor for Windows, written in C with the
[CUI](https://github.com/yappologistic/CUI) immediate-mode UI library. It shows
CPU, GPU, memory, disk, network and ping, and it has an Internet speed test.

**Version 0.1** - first release.

[![License: MITNC-1.0](https://img.shields.io/badge/License-MITNC--1.0-red.svg)](LICENSE)

![Serva - Windows System Monitor](images/screenshot.png)

## Features

- **CPU usage** - total load of all logical processors, with a live sparkline on a fixed 0-100% scale.
- **GPU usage** - GPU load and VRAM usage (used and total dedicated memory), read from Windows performance counters and DXGI.
- **Memory usage** - used and total RAM, in GB and percent, with a live sparkline on a fixed 0-100% scale.
- **Network speed** - download and upload rate, summed over all active network cards. Values change unit at each 1024 step: KB/s, MB/s, GB/s, TB/s. The sparklines and the Network throughput chart use the link speed of the active network adapter as their top value.
- **Disk usage** - used and total space for each local, removable and RAM disk, with a bar per disk.
- **Temperatures** - GPU temperature from the NVIDIA driver (when an NVIDIA card is present). CPU temperature from the Windows ACPI thermal zone (when the PC supports it). Shows `Temp n/a` when a value is not available.
- **Ping** - round-trip time to 7 test servers: Spain, Italy, Texas, California, Saudi Arabia, UK and Germany. Hover a row to see a popover with the server details. Pings run in a background thread, about once a second.
- **Internet speed test** - at the bottom of the window. Click **Start test** to measure the maximum download and upload speed against a speed test server. Choose **Nearest (auto)** to ping every server and use the one with the lowest time, or pick one server from the list: Amsterdam, Belgrade, Frankfurt (two servers), Helsinki, London, New York, Los Angeles, Chicago and Tokyo. The card shows the download and upload speed in Mbps and MB/s, the server name and the ping to it. A test runs in a background thread and takes about 10 seconds for download and up to 10 seconds for upload.
- **Update rate** - choose 0.1 s, 1 s, 10 s, 20 s or 60 s for resource sampling. Pings keep their own fixed pace.
- **History** - resource history (CPU, GPU, memory) for 1 min, 10 min, 30 min, 1 hour, 2 hours, 6 hours or 12 hours, on a fixed 0-100% scale. The app keeps one sample per second for up to 12 hours. Ranges appear only when the app uptime covers them.
- **Scrolling layout** - all cards sit in one scroll area and fit a 1120 x 820 window.

## How it works

1. **Sample** - a timer takes a sample every update interval you choose (1 s by default: 0.1 s, 1 s, 10 s, 20 s or 60 s). Each sample reads CPU, GPU, memory, disk and network counters.
2. **Cards and sparklines** - each card shows the latest value and a sparkline of the last 60 samples. CPU, GPU and memory sparklines always use a 0-100% scale, so the line moves inside a stable frame and does not jump when a new high value arrives.
3. **Network charts** - the Download, Upload and Network throughput charts use the link speed of the active network adapter as their fixed top value (for example about 119 MB/s on a 1 Gbps link). The chart picks one unit for that top value and shows values in it. Rates change unit at each 1024 step (KB/s, MB/s, GB/s, TB/s).
4. **Fast ticks** - at 0.1 s the samples are noisy, so the charts show a moving average of about 0.5 s. At 1 s and slower they show the raw samples. If a network value is above the link speed, the chart clamps it to the top.
5. **History** - one sample per second goes into a long-term buffer for up to 12 hours. The Resource history chart shows CPU, GPU and memory on a fixed 0-100% scale for the range you pick.
6. **Background threads** - ping, temperatures and the speed test run in their own threads, so the window stays responsive. Their results show in the cards as they arrive.

## Release notes

### 0.1

First release of Serva. Includes:

- CPU, GPU (with total dedicated VRAM), memory, disk and network cards.
- Live sparklines with a fixed 0-100% scale for CPU, GPU and memory.
- Network cards and throughput chart scaled to the link speed of the active adapter, with units in KB/s, MB/s, GB/s or TB/s at each 1024 step.
- Resource history for 1 min to 12 hours, on a fixed 0-100% scale.
- Ping to 7 servers and an Internet speed test with selectable servers.
- Update rate choices: 0.1 s, 1 s, 10 s, 20 s or 60 s.
- GPU and CPU temperatures when the PC provides them.
- Dark theme, one scrolling layout, hot reload of the UI in Debug builds.

## Requirements

- Windows 10 or Windows 11.
- CMake 3.14 or newer.
- A C compiler. Visual Studio 2019/2022 (or Build Tools for Visual Studio) with the Desktop development with C++ workload.
- The Windows SDK (installed with Visual Studio).
- Internet access on the first build, so CMake can download CUI 1.5.0 from GitHub.

## Build

Open a terminal in the project folder and run:

```sh
cmake -S . -B build
cmake --build build --config Release
```

The build makes `build/Release/serva.exe`.

Notes:

- Use the Release config. The Debug build is not needed for normal use.
- CMake downloads CUI into `build/_deps/cui-src` on the first configure.
- If you build from Git Bash on Windows, keep the exit status visible when you pipe output, for example `set -o pipefail; cmake --build build --config Release | tail -3`.

## Run

```sh
./build/Release/serva.exe
```

Or double-click `build/Release/serva.exe` in File Explorer.

## Debug in VS Code

The `.vscode` folder has the build tasks and the debug setup:

- `tasks.json` - configure and build tasks for Debug and Release.
- `launch.json` - the "Debug serva (Debug build)" config. It builds `build/Debug/serva.exe` first, then starts the debugger.
- `settings.json` - IntelliSense include path for the CUI headers.
- `extensions.json` - recommends the C/C++ and CMake Tools extensions.

Steps:

1. Install the Microsoft C/C++ extension (`ms-vscode.cpptools`) in VS Code.
2. Open the project folder in VS Code.
3. Open Run and Debug and pick "Debug serva (Debug build)".
4. Press F5.

Breakpoints, stepping, watch and the call stack work on `main.c` and `ui.c`. The three worker threads (ping, temperatures and speed test) also show in the Call Stack view. Press Ctrl+Shift+B for the default task, "CMake: build (Debug)".

## Hot reload (Debug builds)

In a Debug build, the UI code is in `ui.c` and is built into `serva_ui.dll`. The app loads this DLL and can replace it while it runs. The history and all other data stay the same across a reload.

How to use it:

1. Start the app with the "Debug serva (Debug build)" config (F5).
2. Edit a string or draw code in `ui.c` (or text in `app.h`) and save the file.
3. The app notices the change, rebuilds the DLL (about 2 seconds), and draws with the new code on the next frame. You do not need to restart.

Details:

- Each rebuild goes to its own folder, `build/Debug/hot/<n>/`. This keeps the debugger from locking the DLL or its PDB file.
- If the build fails, a message box shows the compiler output. The app keeps the old UI.
- Changes in `main.c` (sampling, worker threads, window setup) need a restart. Changes to the data layout in `app_state` in `app.h` also need a restart; the app checks this and shows a message box.
- Release builds compile `ui.c` directly into `serva.exe`. They have no DLL and no hot reload.

## Libraries used

Fetched by CMake:

- **CUI 1.5.0** - window, layout, widgets, charts and platform layer. Link target `cui::cui`.

Windows system libraries, linked by the app:

- `iphlpapi` - network card counters (`GetIfTable2`) and ICMP ping (`IcmpSendEcho`).
- `pdh` - GPU performance counters.
- `dxgi` - total dedicated GPU VRAM capacity.
- `ws2_32` - Winsock, used to resolve ping host names (`getaddrinfo`).
- `winhttp` - HTTPS client, used by the internet speed test.
- `ole32`, `oleaut32`, `wbemuuid` - COM and WMI, used for the CPU thermal zone query.

Loaded at run time:

- `nvml.dll` - NVIDIA Management Library, part of the NVIDIA display driver. Loaded only if present, to read the GPU temperature. The app still runs without it.

## Author

Serva is written and maintained by **Anes D** - sole author and core contributor.

## License

Serva is licensed under the [MIT + NO CLAUDE License (MITNC-1.0)](LICENSE).
This is MIT-style permission for everyone, except Anthropic, PBC and its
affiliates. See the [LICENSE](LICENSE) file for the full terms.

## Notes

- Ping targets are in `app.h` in the `g_ping_names`, `g_ping_hosts` and `g_ping_desc` tables. Host names work too.
- Speed test servers are in `app.h` in the `g_speed_servers` table. They use the LibreSpeed protocol. A server needs the `garbage.php` file for download and the `empty.php` file for upload and ping.
- The speed test uses real Internet data: up to 100 MB for download and up to 50 MB for upload in one test. A test starts only when you click **Start test**. The nearest server is the server with the lowest HTTP ping, not the lowest ICMP ping shown in the Ping card.
- The CPU temperature needs a PC where Windows exposes an ACPI thermal zone. Many desktop PCs do not. In that case the CPU card shows `Temp n/a`.
- The GPU temperature uses NVML, so it works on NVIDIA cards only. Other cards show `Temp n/a`.
- For a screenshot without a visible window (used for testing), set `CUI_SCREENSHOT` to a PNG path and `CUI_SCREENSHOT_FRAMES` to a frame count.
