# Phoenix Nest MARS

> **Archived. This repository is read-only.** Work continues in **[mARScom](https://github.com/Alex-Pennington/mARScom)**, the project index.
> Its code now lives in these repos:
> - [mARScom-network](https://github.com/Alex-Pennington/mARScom-network): HFNC, routing, queue, precedence, retries, receipts and the SIS clients
> - [mARScom-apps](https://github.com/Alex-Pennington/mARScom-apps): sessions, ACP, messages and files, BBS, forms, voice, storage and the API host
> - [mARScom-web](https://github.com/Alex-Pennington/mARScom-web): the operator terminal and the browser client
>
> The legacy Communications Processor, SMLinux and propagation code stays here until it is moved separately.
> Report problems in the [mARScom issues](https://github.com/Alex-Pennington/mARScom/issues).

Open-source HF digital communications software for Military Auxiliary Radio System (MARS) operations.

## Project Status

| Component | Status | Description |
|-----------|--------|-------------|
| **CP** | ✅ Building | Communications Processor - core message handling |
| **SMLinux** | ✅ Building | Station Mapper Linux port - NCS operations & mapping |
| **Cipher slot** | 🚧 Planned | Pluggable cipher interface; this build sends plain text only |
| **Propagation** | ✅ Working | VOACAP-based coverage prediction |
| **Modem** | 🚧 Future | MIL-STD-188-110A/MELP-e (separate project) |

## Components

### Communications Processor (CP)
Qt5-based message processor for MARS digital traffic. Handles:
- Message formatting and routing
- V3PROTOCOL XML communication with Station Mapper
- MS-DMT binary protocol for modem interface

**Build:**
```bash
cd src/cp
qmake CP-standalone.pro
make
```

### Station Mapper Linux (SMLinux)
Network Control Station (NCS) operations tool:
- Station mapping and visualization
- Roster management
- Terminal interface (V3PROTOCOL)
- VOACAP propagation integration (in progress)

**Build:**
```bash
cd src/smlinux
qmake StationMapper-linux.pro
make
```

**Note:** SMLinux v0.71 is a feature-reduced port. Full VOACAP/heatmap integration pending.

### Cipher slot
CP calls a cipher interface (`src/cp/cipherlibraryclass.h`). This build ships only a plain-text pass-through. A cipher authorized for MARS traffic plugs in behind the same calls.

### Propagation
Offline HF propagation prediction using VOACAP/voacapl:
- Area coverage heatmaps
- Channel comparison
- MARS channel database

Requires voacapl installation for real predictions (falls back to simulated data).

```python
from propagation import PropagationPredictor

pred = PropagationPredictor("AAR6XX", 38.47, -82.63)
result = pred.predict_coverage(channel="A4", utc_hour=18)
result.render_heatmap("coverage.png")
```

## Requirements

### Build Dependencies
```bash
# Ubuntu/Debian
sudo apt install build-essential qt5-default qtbase5-dev \
    qtcharts5-dev libqt5serialport5-dev libssl-dev
```

### Python Dependencies (Propagation)
```bash
pip install numpy scipy matplotlib
```

### Optional: voacapl (Real Propagation Predictions)
```bash
sudo apt install gfortran
# Download from https://github.com/jawatson/voacapl
./configure && make && sudo make install
makeitshfbc
```

## Directory Structure

```
phoenix-nest-mars/
├── src/
│   ├── cp/              # Communications Processor
│   ├── smlinux/         # Station Mapper Linux
│   └── propagation/     # VOACAP prediction module
├── docs/                # Documentation
├── scripts/             # Build/utility scripts
└── releases/            # Pre-built binaries
```

## Related Projects

- **MIL-STD-188-110A Modem** - HF modem implementation (separate repo, future)
- **MELP-e Vocoder** - Voice encoding for HF (separate repo, future)

## License

This repository is licensed under the [GNU General Public License v3 (GPLv3)](LICENSE).

CP uses Qt under the [GNU Lesser General Public License v3 (LGPLv3)](src/cp/LGPLv3.pdf).

## Contributing

This is a Phoenix Nest LLC project for MARS amateur radio operations.

## Acknowledgments

- Original Station Mapper by KYHiTech.com
- voacapl by James Watson (HZ1JW/M0DNS)
- VOACAP by NTIA/ITS
