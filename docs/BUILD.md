# Building

## Requirements

- CMake 3.21 or newer
- Android NDK
- Ninja (required by the Android presets)
- Python 3.9 or newer (for scripts in `tools/`)

## Environment

Set `ANDROID_NDK_HOME` before running `cmake --preset`. `tools/build.py`
auto-detects the default Android SDK NDK location when unset.

## Building for Android

Presets: `arm64-debug`, `arm64-release`, `arm32-debug`, `arm32-release`
(targeting `android-30`). Binaries are written to
`build/<abi>/<variant>/pgovd`.

### CMake presets

```bash
cmake --preset arm64-release
cmake --build --preset arm64-release
```

### `tools/build.py`

```bash
python3 tools/build.py --abi arm64 --type release
```

- `--abi` (`arm64` / `arm32`) and `--type` (`debug` / `release`) select the preset.
- `--api <N>` overrides the Android API level (default `30`).
- `--clean` wipes all of `build/` when passed alone, or only the selected preset
  when paired with `--abi` and `--type`.

## Building on-device (Termux)

```bash
bash tools/termux.sh
```

Installs missing build tools via `pkg` and compiles a Release binary natively
to `build/<abi>/release/pgovd`.

## Packaging the Magisk module

Build at least one Release binary first, then:

```bash
python3 tools/mkmod.py
```

Writes `dist/pgovd-<version>.zip` using the version from `modules/module.prop`.

## Building for AOSP / vendor trees

Place the repository in an AOSP tree so Soong picks up `android/Android.bp`, and merge:

- `android/pgovd.rc` as `pgovd`'s `init_rc`.
- `android/file_contexts` and `android/pgovd.te` into the vendor sepolicy.

To extract an AOSP-only tree:

```bash
python3 tools/prepaosp.py
```

This is destructive - run it against a copy, not the working tree.
