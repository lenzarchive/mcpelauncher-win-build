# mcpelauncher-win-build

Superproject for the native Windows x86_64 (MinGW-w64) port of mcpelauncher, the Minecraft Bedrock Edition (Android) launcher.

## Status

Work in progress. The launcher compiles and links with MinGW-w64; no game run on real hardware has been verified yet. Audio goes through SDL3 (WASAPI backend on Windows) and has not been tested on real hardware. Some syscalls still return ENOSYS.

## Layout

Components are pinned as submodules. Patched components come from sibling repositories in the same account (relative URLs, branch `windows-port`); unmodified components come from their upstream repositories.

## Build

Requirements: MSYS2 MINGW64 with `mingw-w64-x86_64-{gcc,cmake,ninja,zlib,sdl3,angleproject,curl,openssl}`.

```
git clone --recurse-submodules https://github.com/lenzarchive/mcpelauncher-win-build
cd mcpelauncher-win-build
cmake -S . -B build -G Ninja
cmake --build build
```

The configure step downloads nlohmann/json v3.11.3 into `third_party/` when it is missing.

## Known limitations

- C++ exceptions cannot propagate across the Android/host trampoline boundary.
- Not supported yet: `long double`, struct-by-value arguments, positional printf, ELF TLS, ifunc.
- Error window, ImGui UI and Qt web view are disabled.
