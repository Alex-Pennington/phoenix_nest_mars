# Phoenix Nest MARS

> **Archived. This repository is read-only.** Work continues in **[mARScom](https://github.com/Alex-Pennington/mARScom)**, the project index.
> Its code now lives in these repos:
> - [mARScom-network](https://github.com/Alex-Pennington/mARScom-network): HFNC, routing, queue, precedence, retries, receipts and the SIS clients
> - [mARScom-apps](https://github.com/Alex-Pennington/mARScom-apps): sessions, ACP, messages and files, BBS, forms, voice, storage and the API host
> - [mARScom-web](https://github.com/Alex-Pennington/mARScom-web): the operator terminal and the browser client
>
> The legacy Communications Processor, SMLinux and propagation code stays here until it is moved separately.
> Report problems in the [mARScom issues](https://github.com/Alex-Pennington/mARScom/issues).

The message core of **MARSCOM APP**, the Military Amateur Radio Station Communications Appliance.

**Start here: [marscom.app](https://marscom.app)** · Project index: [mars-suite](https://github.com/Alex-Pennington/mars-suite) · Questions and problems: [mars-suite issues](https://github.com/Alex-Pennington/mars-suite/issues)

> **Current work is on branch [`feat/appliance-core`](https://github.com/Alex-Pennington/phoenix_nest_mars/tree/feat/appliance-core)**, not on `main`.
> This `main` branch holds older, pre-appliance code.

---

## appliance-core: the station's message core

[`src/appliance-core`](https://github.com/Alex-Pennington/phoenix_nest_mars/tree/feat/appliance-core/src/appliance-core) on `feat/appliance-core`.

The headless message core of the MARS operator appliance:

- the message store
- the precedence queue (Z FLASH, O IMMEDIATE, P PRIORITY, R ROUTINE)
- retries and acks
- a local JSON-lines API on 127.0.0.1

It has no modem, waveform or ALE code. Its modem is [greybeard-ale](https://github.com/Alex-Pennington/greybeard-ale-public), run as separate programs on the same box. The core never keys a radio.

Operators use it through **gale-web**, the station's terminal:

| | |
|---|---|
| ![The start screen: the keys down the left open each part of the station.](https://marscom.app/static/screens/har/01-main.png) | ![A new message: To, Subject and Text, with the rest filled in for the operator.](https://marscom.app/static/screens/har/03-compose.png) |
| The start screen: the keys down the left open each part of the station. | A new message: To, Subject and Text, with the rest filled in. |
| ![The scanner: what the radio is doing now, scanning, holding or recording.](https://marscom.app/static/screens/har/07-radio.png) | ![Stations heard: the most recent first, with favourites starred.](https://marscom.app/static/screens/har/08-heard.png) |
| The scanner: what the radio is doing now. | Stations heard, most recent first. |

More screenshots: [marscom.app/screenshots](https://marscom.app/screenshots). How to use it: the Tutorials on [marscom.app](https://marscom.app).

---

## How to get a station (alpha)

1. **Sign up** at [marscom.app](https://marscom.app). Check [Supported devices](https://marscom.app/devices) first.
2. **Use a spare device.** A Raspberry Pi or a PC kept just for the station. Never your everyday computer.
3. **Set it up from your status page.** Once you are approved, your page on marscom.app gives you one setup step for your device. On a Raspberry Pi it is a file for the SD card; the first boot does the rest.
4. **Nothing else to change.** The station connects out to us through its own tunnel. Nothing connects in, and you change nothing on your router.
5. **We run the checks.** We test the station from our side, and the results appear on your status page.

Questions or problems:
- **Private:** through your status page on marscom.app.
- **Public:** [mars-suite issues](https://github.com/Alex-Pennington/mars-suite/issues) (needs a GitHub account).

---

## License

Components have varying licenses:
- CP/SMLinux: based on GPL sources from the MARS community
- Propagation: MIT

## Acknowledgments

- Original Station Mapper by KYHiTech.com
- voacapl by James Watson (HZ1JW/M0DNS)
- VOACAP by NTIA/ITS
