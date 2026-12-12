
# IRMH Launcher (I Really Miss Her Launcher)

## Build

### Dependencies
- CMake 3.21+
- C++20 compiler
- `libcurl`
- `nlohmann-json` 3.12+ (fetched automatically via CMake if not installed)
- `unzip` (for `.mrpack` extraction and mod compatibility scanning)
- `xdotool` (optional, Linux X11 terminal hide/unhide on launch)
- Rust / Cargo + Slint libraries (only required when `IRMH_BUILD_GUI=ON`)

### Compile

**CLI:**
```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DIRMH_BUILD_CLI=ON -DIRMH_BUILD_GUI=OFF
cmake --build build

```

**GUI:**

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DIRMH_BUILD_CLI=OFF -DIRMH_BUILD_GUI=ON
cmake --build build

```

### Run

```bash
./build/irmh

```



