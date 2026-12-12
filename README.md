# Switcher

**Unofficial. Not affiliated with or endorsed by M-VAVE or JieLi. Product and company names belong to their owners.**

A firmware library inside the M-VAVE FM-1: keep up to 32 firmwares in it, each with its own settings and sounds, and switch between them from the FM-1's own keys, with no computer.

A Seeed XIAO ESP32S3 Plus, soldered inside the FM-1, is the FM-1's USB host. It keeps the firmwares compressed in its own flash. You open the library from the firmware you are playing (press the lowest and highest keys in turn, three times, or three quick power-ons), pick another one on the FM-1's screen, and the FM-1 restarts on it.

With the optional **WiFi store**, the library also browses a catalogue of community firmwares and installs them into free slots, from the FM-1 itself. Each firmware comes from its author's own GitHub release, listed in a public catalogue ([fm1-switcher-catalog](https://github.com/cclaustre/fm1-switcher-catalog)): nothing is rehosted. The store needs a 2.4 GHz antenna on the XIAO. Without one, leave the store out: the chip then never turns its radio on, and the library works the same.

**Status: beta.** Tested on one FM-1. It needs soldering inside the FM-1, next to its LiPo battery: at your own risk; opening the FM-1 may void its warranty.

<!-- video: paste here the URL GitHub gives for the uploaded switcher-demo video -->

<p align="center">
  <img src="docs/img/screen-list.jpg" width="250" alt="The library list: slots with their names, ratings and the active firmware">
  <img src="docs/img/screen-library.jpg" width="250" alt="A slot's card: name, maker, version, size and fingerprint">
  <img src="docs/img/screen-loading.jpg" width="250" alt="LOADING: the chip writes the chosen firmware to the FM-1">
</p>
<p align="center">
  <img src="docs/img/screen-catalog.jpg" width="250" alt="The store's catalogue, with HAVE and UPDATE badges">
  <img src="docs/img/screen-store.jpg" width="250" alt="The store looking for networks">
</p>

## What is here

| Folder | What |
|---|---|
| `docs/INSTALL.md` | Parts, wiring, first flash and first run |
| `docs/MANUAL.md` | The user manual |
| `docs/BUILD.md` | Building the chip firmware, the launcher and the updater |
| `tests/usbkey-s3/` | The chip firmware (ESP-IDF 6.1): ROM access, the slot store, the library. Its `README.md` has the wiring and the details |
| `tests/usbkey-s3/flashhelper/`, `splash/` | The flash helper and the copy screen: small programs the chip runs in the FM-1's RAM through its ROM |
| `launcher/launcher_app/` | The launcher: the library on the FM-1's screen (an fm1-base app) |
| `launcher/updater_app/` | The chip updater: an FM-1 firmware that carries a new chip firmware |
| `tests/store-s3/` | The WiFi store: a separate chip program, started only while the store is open. Its `README.md` has the details |
| `launcher/store_updater_app/` | The store updater: an FM-1 firmware that carries the store program to the chip |
| `launcher/PROTOCOL.md` | The SysEx protocol between the launcher and the chip |
| `hardware/` | The wiring diagram and the annotated photos of the prototype |
| `brand/` | Logo and images |

## Safety

- Unplug the battery and every USB cable before soldering.
- Never plug the XIAO's own USB-C while it is wired to the FM-1: its charger would feed the FM-1's battery.
- Leave the XIAO's 5 V / VUSB pad unconnected. The FM-1's VBUS goes to the XIAO only through the 10 kΩ / 15 kΩ divider.
- The chip never writes the FM-1's boot area (0x0–0x3FFF) or its factory sector (0xFF000 and up).

## Library rules

- The library never ships a firmware, stock or custom, nor any flash dump. Slots fill only from your own FM-1 (SAVE), or from the store, which downloads each firmware from its author's GitHub release and checks it against the catalogue (size, SHA-256) before it fills a slot.
- To recover the FM-1 or go back to stock, use [M-Flasher](https://jvitkauskas.github.io/m-apps/flasher/) from a computer, as without the mod.

## Other ways to switch firmwares

- [m-card](https://github.com/jvitkauskas/m-card) with [m-bootloader](https://github.com/jvitkauskas/m-bootloader) and the m-apps "slots" app: an internal microSD reader on the display ribbon, no soldering on the FM-1 itself, with the M-VAVE bootloader replaced. Switcher keeps the stock bootloader and has no SD card, but needs five wires soldered inside the FM-1.
- External boxes on the FM-1's USB-C: [fm1buddy](https://github.com/konsumer/fm1buddy), [fm1-flip](https://github.com/chrisdiana/fm1-flip), [watchy-cart](https://github.com/Kevin66hz/watchy-cart).

## Installing and building

- [docs/INSTALL.md](docs/INSTALL.md): what to buy, how to flash the XIAO, wire it and fill the library.
- [docs/BUILD.md](docs/BUILD.md): building everything from source, on Windows.

## Credits

- **Charles Vestal**: [fm1-base](https://github.com/charlesvestal/fm1-base), the base of the launcher and the updater.
- **Leo Kuroshita** (Hügelton Instruments): [felucca-bsp](https://github.com/hugelton/felucca-bsp), through fm1-base, and its `chip/fm1_flash.h`, the flash helper's model; [FM-1-transporter](https://github.com/kurogedelic/FM-1-transporter), whose JieLi protocol code the chip firmware uses (MIT, see `tests/usbkey-s3/THIRD_PARTY_NOTICES.md`).
- **Julius Vitkauskas**: [smk37-pro-backup](https://github.com/jvitkauskas/smk37-pro-backup) (the USB_KEY sequence, ported to the chip), [M-Flasher](https://github.com/jvitkauskas/m-flasher), [pi32v2-llvm](https://github.com/jvitkauskas/pi32v2-llvm), [m-apps](https://github.com/jvitkauskas/m-apps).
- **kagaimiq** (Andrey Grigoryev): [jielie](https://github.com/kagaimiq/jielie) (the USB key) and [jl-uboot-tool](https://github.com/kagaimiq/jl-uboot-tool) (the ROM protocol, the CRC and the cipher).
- **aroum**: [fm1-custom-fw](https://github.com/aroum/fm1-custom-fw), REVERSE_ENGINEERING.md.
- **Espressif**: ESP-IDF and its USB host. **JieLi**: the AC79 SDK (Apache-2.0). **M-VAVE**: [fm1_open](https://github.com/m-vave/fm1_open).

Developed with the help of Claude (Anthropic), an AI coding assistant.

## Licence

- **Code**: MPL-2.0 (`LICENSE`), except the parts listed in the third-party notices: `tests/usbkey-s3/THIRD_PARTY_NOTICES.md` for the chip firmware (code from FM-1-transporter, MIT; ESP-IDF and the libraries it links, Apache-2.0, MIT, BSD), `tests/store-s3/THIRD_PARTY_NOTICES.md` for the store program (also its WiFi, TCP/IP and TLS parts, and Mozilla's root certificates, MPL-2.0), and `launcher/THIRD_PARTY_NOTICES.md` for the FM-1 packages (fm1-base, felucca-bsp, the JieLi SDK files every package holds, Apache-2.0, and the Barlow fonts, OFL-1.1). The image data built into the firmwares is part of their code.
- **Documentation and images**: the Markdown files (this README, `docs/`, `launcher/PROTOCOL.md`, `tests/usbkey-s3/README.md`) and the pictures (`brand/`, `hardware/`, the screenshots) are © 2026 Cyrille Claustre, licensed under [Creative Commons Attribution 4.0 International (CC BY 4.0)](https://creativecommons.org/licenses/by/4.0/). Credit "Cyrille Claustre, Switcher (https://github.com/cclaustre/fm1-switcher)". Not covered: the `THIRD_PARTY_NOTICES.md` files and `tests/usbkey-s3/licenses/`, which hold other people's licence texts. fm1-base and felucca-bsp keep their own licences.
