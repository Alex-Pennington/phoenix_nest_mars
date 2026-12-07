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

## Verification results

The build and local tests used Phoenix `08fa6ea` (appliance source
`97661d04`) and Greybeard `0534f32b`.

| Check | Result |
| --- | --- |
| Arm64 build | Built 15 AArch64 executables for the core/CLI, ALE, modem and S5066, plus gale-web's static assets. QEMU resolved each executable's shared libraries against the Debian 13 arm64 sysroot. The core's `--help` and the modem helper's `--ending` completed successfully. The web build passed its offline asset check. |
| T0 on the native build host | Passed in 187 seconds, including the appliance API schema comparison, 1,380 gale-web tests, 41 runner tests and 85 simulated tier tests. One simulated tier test was skipped. |
| T1 on the native build host | Passed in 266 seconds. Messages made the round trip in both directions on the loopback and simulated controller stand. The simulated ALE case passed grant enforcement, answer timing, message delivery and link release. All stand services stopped after the run. |

The simulated T0 and T1 runs used the host environment. T1 ran native host
binaries. The arm64 checks covered build, shared-library resolution and the
two command-line smoke checks. Arm64 integration, Pi service deployment,
physical DRAWS audio and GPIO, and on-device timing remain unverified.

## On-device load results

Measured 2026-12-07 on a Raspberry Pi 5 Model B, 8 GB, at an alpha tester's station. The board has
4 × Cortex-A76 at 2.4 GHz, the stock active cooler and a microSD card. It runs Raspberry Pi OS (Debian 13 trixie, arm64),
kernel 6.18, with the desktop running. The programs were cross-built with this recipe's toolchain file by Greybeard's
`scripts/m4_measure.sh --arch aarch64` (greybeard-ale main ca6d422f), with ale-scan replay-only. Both runs replay files
and use no radio.

| Run | Load | Result |
| --- | --- | --- |
| Full chain at the dev stations' size (`m4_measure.sh --arch aarch64`, 30 s): ALE scan of 21 channels in 4 windows at 8 MS/s, full offset search, with 110A (`m110a_rx`) and 110D (`m110d_rx`) | 2.55 of 4 cores (63.7%): ALE engine 1.59, 110A 0.58, scanner 0.31, 110D 0.07 | FAIL: over the 50% line, and 30 s of input took 53.6 s; every part decoded |
| Modems only, the live path (`--modems-only`, 305 s): `rtp_send.py` to `live_110a.py` to `m110_lan --rx-in - --rx-fast` for 110A 1200H, 2400S, 2400L and 4800S; `m110d_rx --stream` at 8 kHz for 110D WID07 USHORT and WID12 256QAM LONG; noise throughout | 0.31 cores (7.6%): `m110_lan` 0.045, `m110d_rx` 0.25 | PASS: 16 of 16 and 8 of 8 decoded, 110A done at most 0.37 s and 110D at most 2.13 s after each transmission; no RTP loss or queue drops |

The CPU peaked at 61.7 °C, with the fan at up to 3150 rpm.

On a Pi 5 the live modems have ample headroom, but the ALE engine's offset search at 21 channels and 8 MS/s does not
fit. A smaller scan, a live radio's driver load, DRAWS audio and GPIO, the kiosk and store, and transmit timing remain
unmeasured.
