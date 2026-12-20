# Build instructions

## Windows 11 x64 (release build)

### Prerequisites
* Visual Studio 2022 **17.12 or later** with the workloads:
  * *Desktop development with C++* (MSVC v143, Windows 11 SDK)
  * *.NET desktop development*
* .NET **10** SDK (`dotnet --version` → 10.x)
* CMake 3.20+ (bundled with Visual Studio) – used for the native GoogleTest suite
* Internet access for NuGet (xUnit, WiX v5) and for CMake to fetch GoogleTest

### One command
```powershell
powershell -ExecutionPolicy Bypass -File tools\build_release.ps1
```
This builds `ArshEngine.dll`, builds and runs the native tests, runs the managed
tests, publishes the app self-contained, and builds
`artifacts\installer\ArshSSDRecoveryPro-1.0.0-x64.msi`. It stops at the first
failure.

### In Visual Studio
1. Open `ArshSSDRecoveryPro.sln`, choose **Release | x64**.
2. Build the solution. `ArshEngine` (C++) is built first; the App and Tests
   projects copy `engine\msvc\x64\<Config>\ArshEngine.dll` next to their output.
3. Set `ArshRecovery.App` as the start-up project and press F5.
4. Test Explorer runs the xUnit tests (`ArshRecovery.Tests`).
5. Native tests: *File → Open → CMake…* `engine\CMakeLists.txt`, preset
   **windows-x64**, build target `arsh_tests`, or run from a Developer prompt:
   ```powershell
   cmake --preset windows-x64 -S engine
   cmake --build engine\build --config Release --target arsh_tests
   engine\build\Release\arsh_tests.exe
   ```

### Manual steps (equivalent to the script)
```powershell
msbuild engine\msvc\ArshEngine.vcxproj /p:Configuration=Release /p:Platform=x64
dotnet test app\tests\ArshRecovery.Tests -c Release
dotnet publish app\src\ArshRecovery.App -c Release -r win-x64 --self-contained -o artifacts\publish
dotnet build installer\ArshSSDRecoveryPro.Installer.wixproj -c Release -p:PublishDir=%CD%\artifacts\publish
```

### Runtime dependencies
* .NET runtime: bundled (self-contained publish).
* VC++ runtime: not needed (`ArshEngine.dll` links the CRT statically in Release).
* SQLite: Windows' own `winsqlite3.dll` (part of Windows 10/11), so nothing to redistribute.

## GitHub Actions (no local Visual Studio needed)
`.github/workflows/build.yml` builds everything on GitHub's `windows-2022` runners:
push the repository, open the **Actions** tab, and download the artifacts
**ArshSSDRecoveryPro-installer** (MSI) and **ArshSSDRecoveryPro-portable** (single EXE).
Pushing a tag such as `v1.0.0` also creates a GitHub Release with both files attached.

## Linux (engine and logic development)

The engine and all non-WPF code build and run on Linux. This is how the current
test results were produced.

```bash
sudo apt install build-essential cmake ninja-build libgtest-dev dotnet-sdk-10.0 libsqlite3-0
# Native engine + tests (with sanitizers)
cmake --preset linux-debug-asan -S engine && cmake --build engine/build-asan && engine/build-asan/arsh_tests
# Release build (produces engine/build/Release/ArshEngine.so)
cmake --preset linux-release -S engine && cmake --build engine/build/Release
# Managed tests with real xUnit (needs NuGet access)
dotnet test app/tests/ArshRecovery.Tests -c Release -p:ArshEngineNativeDir=$PWD/engine/build/Release
# ... or without NuGet access, using the bundled offline runner:
dotnet build app/tests/ArshRecovery.Tests -c Release -p:OfflineXunitShim=true -p:ArshEngineNativeDir=$PWD/engine/build/Release
dotnet app/tests/ArshRecovery.Tests/bin/Release/net10.0/ArshRecovery.Tests.dll
```

Windows cross-compile check of the native engine (MinGW-w64):
```bash
cmake -S engine -B build-win -G Ninja -DCMAKE_SYSTEM_NAME=Windows \
  -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-g++-posix -DCMAKE_C_COMPILER=x86_64-w64-mingw32-gcc-posix \
  -DARSH_GTEST_SOURCE_DIR=/usr/src/googletest -DCMAKE_BUILD_TYPE=Release
cmake --build build-win     # ArshEngine.dll + arsh_tests.exe
```

## Regenerating test fixtures
`tools/make_fixtures.py` (Linux, root) creates the NTFS / FAT32 / exFAT / GPT / MBR
images with the real filesystem tools (mkntfs + ntfs-3g, mkfs.vfat + mtools,
mkfs.exfat + exfat-fuse), deletes files through the real drivers, builds the
carving image from real sample files (Pillow, ffmpeg, rar, 7z), and writes
`engine/tests/fixtures/manifest.tsv` with the expected SHA-256 of every file.
It only ever works on image files it creates itself.
