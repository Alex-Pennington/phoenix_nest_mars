# Phoenix Nest MARS

The message core of **MARSCOM APP**, the MARS Amateur Radio Communication Appliance.

**Start here: [marscom.app](https://marscom.app)** · Project index: [mars-suite](https://github.com/Alex-Pennington/mars-suite) · Questions and problems: [mars-suite issues](https://github.com/Alex-Pennington/mars-suite/issues)

> **Current work is on branch [`feat/appliance-core`](https://github.com/Alex-Pennington/phoenix_nest_mars/tree/feat/appliance-core)**, not on `main`.
> This `main` branch holds the older components listed further down.

---

## appliance-core: the station's message core

[`src/appliance-core`](https://github.com/Alex-Pennington/phoenix_nest_mars/tree/feat/appliance-core/src/appliance-core) on `feat/appliance-core`.

The headless message core of the MARS operator appliance:

- the message store
- the precedence queue (Z FLASH, O IMMEDIATE, P PRIORITY, R ROUTINE)
- retries and acks
- a local JSON-lines API on 127.0.0.1

It has no modem, waveform or ALE code. Its modem is greybeard-ale, run as separate programs on the same box. The core never keys a radio.

Docs (on `feat/appliance-core`):

- [Quick start](https://github.com/Alex-Pennington/phoenix_nest_mars/blob/feat/appliance-core/src/appliance-core/docs/quick-start.md): the operator's guide: setup, practice with no radio, everyday commands, backups, removal
- [API](https://github.com/Alex-Pennington/phoenix_nest_mars/blob/feat/appliance-core/src/appliance-core/docs/api.md)
- [All appliance-core docs](https://github.com/Alex-Pennington/phoenix_nest_mars/tree/feat/appliance-core/src/appliance-core/docs)

Build and test:

```bash
git clone -b feat/appliance-core https://github.com/Alex-Pennington/phoenix_nest_mars
cd phoenix_nest_mars/src/appliance-core
cmake -S . -B build && cmake --build build && (cd build && ctest)
```

Needs a C++17 compiler, CMake, SQLite3, OpenSSL 3 (libcrypto) and python3.

---

## Older components (on `main`)

These came before the appliance. They are kept here for reference.

| Component | Path | What it is |
|-----------|------|------------|
| Communications Processor (CP) | `src/cp` | Qt5 message processor: V3PROTOCOL to Station Mapper, MS-DMT protocol to the modem. Build: `qmake CP-standalone.pro && make` |
| Station Mapper Linux (SMLinux) | `src/smlinux` | NCS station mapping and roster tool, v0.71 feature-reduced port. Build: `qmake StationMapper-linux.pro && make` |
| Propagation | `src/propagation` | Python VOACAP/voacapl coverage prediction. Falls back to simulated data without voacapl. |

Qt build dependencies (Ubuntu/Debian):

```bash
sudo apt install build-essential qt5-default qtbase5-dev qtcharts5-dev libqt5serialport5-dev libssl-dev
```

---

## License

Components have varying licenses:
- CP/SMLinux: based on GPL sources from the MARS community
- Propagation: MIT

## Acknowledgments

- Original Station Mapper by KYHiTech.com
- voacapl by James Watson (HZ1JW/M0DNS)
- VOACAP by NTIA/ITS
