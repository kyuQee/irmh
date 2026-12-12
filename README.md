# IRMH Launcher (I Really Miss Her Launcher)

## Build

### Dependencies
- CMake 3.21+
- C++20 compiler
- `libcurl`
- `nlohmann-json` (fetched automatically via CMake if not installed)
- `unzip` (for `.mrpack` extraction and mod compatibility scanning)
- `xdotool` (optional, Linux X11 terminal hide/unhide on launch)

### Compile
```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build

```

### Run

```bash
./build/irmh

```

