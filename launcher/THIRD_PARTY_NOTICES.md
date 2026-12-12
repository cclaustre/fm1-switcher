# Third-party notices: the FM-1 packages

The three packages installed on the FM-1 from a computer (`switcher.fwsc`, `chip_update.fwsc`, `store_update.fwsc`) are built with fm1-base and felucca-bsp from the apps in this folder. Ship this file, and the files it names, with every copy of them.

| What | Copyright | Licence | Its texts |
|---|---|---|---|
| Switcher's apps (`launcher_app/`, `updater_app/`, `store_updater_app/`, `make_updater.py`) | Cyrille Claustre | MPL-2.0 | `LICENSE` (the repository's) |
| fm1-base (https://github.com/charlesvestal/fm1-base, commit 0a31f39, with the change in `patches/fm1-base.patch`) | the fm1-base contributors, part by part | MPL-2.0, file by file; the parts and their origins: its `LICENSING.md` | `fm1-base/LICENSE`, `fm1-base/NOTICE`, `fm1-base/LICENSING.md` |
| felucca-bsp (https://github.com/hugelton/felucca-bsp, in fm1-base's `bsp/`) | Leo Kuroshita (Hügelton Instruments) and the contributors its `NOTICE` names | MPL-2.0 | `fm1-base/bsp/LICENSE`, `fm1-base/bsp/NOTICE` |
| The JieLi AC79 SDK files every FM-1 package holds: `uboot.boot` (the first-stage loader), `cfg_tool.bin`, `cfg/eq_cfg_hw.bin` (fm1-base's `tools/fm1pkg_make.py` puts them in), from https://gitee.com/Jieli-Tech/fw-AC79_AIoT_SDK | Zhuhai Jieli Technology Co., Ltd. | Apache-2.0 | `../tests/usbkey-s3/licenses/Apache-2.0.txt` |
| Barlow Semi Condensed, rendered into the packages as bitmap fonts by fm1-base's `tools/gen_font.py` | The Barlow Project Authors (https://github.com/jpt/barlow) | SIL Open Font License 1.1 | `fm1-base/assets/fonts/Barlow-OFL.txt` |

Inside two of them, a program for the chip (the ESP32-S3), with its own notices:

- `chip_update.fwsc` carries the chip firmware (`fm1_usbkey.bin`): [`../tests/usbkey-s3/THIRD_PARTY_NOTICES.md`](../tests/usbkey-s3/THIRD_PARTY_NOTICES.md).
- `store_update.fwsc` carries the store program (`fm1_store.bin`): [`../tests/store-s3/THIRD_PARTY_NOTICES.md`](../tests/store-s3/THIRD_PARTY_NOTICES.md).

JieLi's update loader (`wl82loader.bin`) is in none of them: it is not ours to redistribute.
