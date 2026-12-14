# IRMH Launcher (I Really Miss Her Launcher)

A Minecraft launcher with a GUI, an interactive CLI shell, Modrinth mod/modpack management, and Modrinth Shared Instances (EXPERIMENTAL!).

## Download

If you don't want to build it yourself, just take one of these rolling releases, whatever suits ur fancy:

- **GUI:** [rolling-gui](https://github.com/kyuQee/irmh/releases/tag/rolling-gui)
- **CLI:** [rolling-cli](https://github.com/kyuQee/irmh/releases/tag/rolling-cli)
- **All releases:** [Releases](https://github.com/kyuQee/irmh/releases)

Windows and Linux builds are both uploaded. Read the filename and download the one for your OS—the Windows build will not run on Linux, and the Linux build will not run on Windows.

**Windows:** Extract the archive and run `irmh.exe` (or `irmh-cli.exe`).

**Linux:** Extract the archive, make it executable, and run it:
```bash
chmod +x irmh
./irmh
```

## Build

### Dependencies
- CMake 3.21+
- C++20 compiler
- `libcurl`
- `OpenSSL` (`libcrypto`, for SHA-1/SHA-512 file hashing)
- `nlohmann-json` 3.12+ (fetched automatically via CMake if not installed)
- `unzip` (for `.mrpack` extraction and mod compatibility scanning)
- `xdotool` (optional, Linux X11 terminal hide/unhide on launch)
- `wl-copy`, `xclip`, or `xsel` (optional, Linux clipboard copy for shared invite links)
- Rust / Cargo + Slint libraries (only required when `IRMH_BUILD_GUI=ON`)

### Compile

**CLI:**
```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DIRMH_BUILD_CLI=ON -DIRMH_BUILD_GUI=OFF
cmake --build build -j
```

**GUI:**
```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DIRMH_BUILD_CLI=OFF -DIRMH_BUILD_GUI=ON
cmake --build build -j
```

**Both (default):**
```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

### Run

**GUI:**
```bash
./build/irmh
```

**CLI:**
```bash
./build/irmh-cli
# or, from the GUI build:
./build/irmh --cli
```

## Shared Instances

!NOTE: This feature is experimental. Please create an issue here in case of any problems.
Requires a Modrinth Personal Access Token (`mrp_...`).

- **GUI:** Set your token in **Settings → Modrinth Shared**, then use **Instances → Join** or the share controls inside an instance.
- **CLI:**
  ```bash
  shared login
  shared join <url_or_id>
  shared create <id|name>
  shared push <id|name>
  shared invite <id|name>
  shared sync <id|name>
  ```

Joined instances auto-sync on launch. If Modrinth moves external file storage to a new host, whitelist it with `shared domains add <domain>` or add it to `irmh_data/shared_trusted_domains.txt`.
