<p align="center">
  <img src="docs/images/pgov-banner.svg" alt="pgov: Keeping the scheduler in step">
</p>

<div align="center">

[![C](https://img.shields.io/badge/C-00599C?style=flat-square&logo=c&logoColor=white)](<https://en.wikipedia.org/wiki/C_(programming_language)>)
[![Android](https://img.shields.io/badge/Android-3DDC84?style=flat-square&logo=android&logoColor=white)](https://source.android.com/)
[![Linux](https://img.shields.io/badge/Linux-FCC624?style=flat-square&logo=linux&logoColor=black)](https://github.com/torvalds/linux)
[![CMake](https://img.shields.io/badge/CMake-064F8C?style=flat-square&logo=cmake&logoColor=white)](https://cmake.org/)

</div>

The pgov daemon adjusts the Linux kernel scheduler using system
pressure, temperature, battery state, and screen activity. It tunes
parameters under load, backs off when the device is warm or idle,
and restores the original values on exit. As an event-driven process,
it adapts to the device hardware without manual configuration. It runs
as root and rewrites the scheduler on your device. Tested on my own
hardware, not yours - use it at your own risk.

## Requirements

- Android 11 or newer (API 30)
- Kernel 4.14 or newer with `CONFIG_PSI` enabled
- Root - Magisk, or a vendor build running as uid 0

## Quick start

Grab the latest zip from
[Releases](https://github.com/seclususs/pgov/releases), or
build it yourself:

```bash
export ANDROID_NDK_HOME=/path/to/ndk   # or let build.py find it

python3 tools/build.py --abi arm64 --type release
python3 tools/build.py --abi arm32 --type release
python3 tools/mkmod.py
```

Flash the zip, reboot, done

For CMake preset commands, on Termux builds, or building
into an AOSP vendor tree via Soong, see [`BUILD`](docs/BUILD.md)

## Documentation

- [`BUILD`](docs/BUILD.md)
- [`CHANGELOG`](docs/CHANGELOG.md)
- [`CONFIGURATION`](docs/CONFIGURATION.md)

## License

[GPL-3.0](LICENSE)
