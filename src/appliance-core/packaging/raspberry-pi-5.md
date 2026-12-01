# Building for Raspberry Pi 5

The appliance can be cross-built for a 64-bit Raspberry Pi OS userspace. The
commands below target Raspberry Pi OS based on Debian 13 (Trixie) with a
GNU AArch64 toolchain. They build the core, the radio-independent Greybeard
binaries used with DRAWS, and the static operator interface.

## Inputs

- An x86-64 Linux build host with CMake, a build tool, Python 3 and the GNU
  AArch64 cross compiler (`g++-aarch64-linux-gnu` on Debian and Ubuntu).
- An arm64 sysroot matching the target OS and its installed updates. Include
  the glibc runtime and development files, C++ runtime, and target runtime and
  development packages for SQLite, OpenSSL 3, zlib and Expat. Obtain packages
  through a trusted OS archive. Keep the multiarch library directories and
  development symlinks intact, including the merged-usr `/lib` symlink.
- A Greybeard checkout and a supported host Node.js/npm runtime. The web
  build runs on the host and produces portable static files.

## Build

Set `WORKSPACE` to the absolute path holding both checkouts and `PI_SYSROOT`
to the absolute path to the extracted target sysroot. Use an empty build
directory when changing toolchains or sysroot versions.

```sh
set -eu
phoenix="$WORKSPACE/phoenix_nest_mars"
greybeard="$WORKSPACE/greybeard-ale"
output="$WORKSPACE/.pi5-build"
toolchain="$phoenix/src/appliance-core/packaging/linux-aarch64.cmake"

configure() {
    source_dir=$1
    build_dir=$2
    shift 2
    cmake -S "$source_dir" -B "$build_dir" \
        -DCMAKE_TOOLCHAIN_FILE="$toolchain" -DCMAKE_SYSROOT="$PI_SYSROOT" \
        -DCMAKE_BUILD_TYPE=Release "$@"
}

configure "$phoenix/src/appliance-core" "$output/core"
cmake --build "$output/core" --parallel --target appliance-core appliance-cli

configure "$greybeard" "$output/ale" -DGALE_REPLAY_ONLY=ON
cmake --build "$output/ale" --parallel --target \
    ale-link ale-rx ale-engine ale-scan appc_rx s5066-node s5066-channel

configure "$greybeard/third_party/m110-modem" "$output/modem"
cmake --build "$output/modem" --parallel --target \
    m110a_rx m110a_tx m110d_rx modem_tx_wav m110_lan

modem_source="$greybeard/third_party/m110-modem"
aarch64-linux-gnu-g++ --sysroot="$PI_SYSROOT" -std=c++17 -O2 \
    -D_USE_MATH_DEFINES -I"$modem_source" -I"$modem_source/src" \
    "$greybeard/tools/m110a_tx/m110a_tx_file.cpp" \
    "$output/modem/libm110a_modem.a" -pthread \
    -o "$output/modem/bin/m110a_tx_file"

mkdir -p "$output/web"
git -C "$greybeard" archive HEAD:apps/gale-web | tar -x -C "$output/web"
(cd "$output/web" && npm ci && npm run build)
```

The compiled binaries should report `AArch64` with `readelf -h`. With QEMU user
emulation installed, the target loader can check shared library resolution in
the target sysroot. For example, without starting the core service:

```sh
qemu-aarch64 -L "$PI_SYSROOT" \
    "$PI_SYSROOT/lib/ld-linux-aarch64.so.1" --list "$output/core/appliance-core"
```

The web assets are in `$output/web/dist`. The build produces user-space
components. Pi boot configuration, DRAWS ALSA and GPIO behavior, systemd
services, kiosk setup, site configuration and timing still require separate
validation. This profile compiles the replay-only scanner and targets a DRAWS
setup. A live SDRplay scanner requires a separate arm64 vendor library and
service.
