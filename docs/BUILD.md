# Building Switcher

Switcher has three parts, built separately:

| Part | Source | Output |
|---|---|---|
| The chip firmware (ESP32-S3) | `tests/usbkey-s3/` | `tests/usbkey-s3/build/`: `bootloader/bootloader.bin`, `partition_table/partition-table.bin`, `ota_data_initial.bin`, `fm1_usbkey.bin` |
| The launcher (FM-1 firmware) | `launcher/launcher_app/` | `launcher/launcher_app/build/switcher.fwsc` |
| The chip updater (FM-1 firmware) | `launcher/updater_app/` | `launcher/updater_app/build/chip_update.fwsc` |

The scripts are Windows PowerShell scripts. Every path below is relative to the repository's root.

To install what you built, see [INSTALL.md](INSTALL.md).

---

## 1. Get the sources

```
git clone --recursive https://github.com/cclaustre/fm1-switcher
cd fm1-switcher
git -C launcher/fm1-base apply ../patches/fm1-base.patch
```

`launcher/fm1-base` is a git submodule ([fm1-base](https://github.com/charlesvestal/fm1-base), with felucca-bsp as its own submodule). The patch makes its build run natively on Windows: `.exe` tool names in `tools/build.py`, and a font fallback in `tools/gen_font.py` when Pillow has no raqm. It applies to the submodule's pinned commit.

## 2. Tools

| Tool | Where it goes | Used by |
|---|---|---|
| ESP-IDF v6.1 | `D:\esp` by default, or set `ESP_ROOT` | The chip firmware |
| pi32v2-llvm 23.1.6-2, Windows x64 | `launcher/pi32v2-llvm/pi32v2-llvm-23.1.6-2-windows-x64/` | The launcher, the updater, the flash helper and the copy screen |
| Three files of the JieLi AC79 SDK | `launcher/ac79-sdk/` | The launcher and the updater (their `.fwsc` packages) |
| Python 3 with Pillow | `launcher/.venv/` | The launcher and the updater |

None of them is in this repository.

**ESP-IDF v6.1.** `tests/usbkey-s3/build.ps1` expects ESP-IDF in `<root>\v6.1\esp-idf` and its tools in `<root>\tools`, `<root>` being `D:\esp` or `ESP_ROOT`. It puts the tool versions it names (cmake, ninja, the Xtensa toolchain...) on the path: if your install has other versions, change those lines. The USB host component (`espressif/usb` 1.6.0, pinned in `dependencies.lock`) is fetched by ESP-IDF's component manager on the first build.

**pi32v2-llvm.** From the [pi32v2-llvm releases](https://github.com/jvitkauskas/pi32v2-llvm/releases), release 23.1.6-2, the file `pi32v2-llvm-23.1.6-2-windows-x64.zip` (SHA-256 `0b101ba4919c418f5708e4784bd6fc0b5c444300148e2c1fa213ddbe0d3a1d98`). Unzip it into `launcher/pi32v2-llvm/`, so that `launcher/pi32v2-llvm/pi32v2-llvm-23.1.6-2-windows-x64/bin/clang.exe` exists. Elsewhere: set `FM1B_OPEN_TC` to its `bin` folder.

**The AC79 SDK files.** fm1-base's packager reads `uboot.boot`, `cfg_tool.bin` and `eq_cfg_hw.bin` from JieLi's SDK (Apache-2.0). A sparse checkout fetches only those three:

```
git clone --filter=blob:none --no-checkout https://gitee.com/Jieli-Tech/fw-AC79_AIoT_SDK.git launcher/ac79-sdk
git -C launcher/ac79-sdk sparse-checkout set --no-cone /cpu/wl82/tools/uboot.boot /cpu/wl82/tools/cfg_tool.bin /cpu/wl82/tools/cfg/eq_cfg_hw.bin
git -C launcher/ac79-sdk checkout d179b4484759423312073f5fbb232501aa491047
```

That commit is the one Switcher was built with.

**Python.**

```
python -m venv launcher/.venv
launcher/.venv/Scripts/python -m pip install pillow
```

Switcher was built with Python 3.14 and Pillow 13.0.0.

---

## 3. The chip firmware

```
cd tests/usbkey-s3
.\build.ps1 build
```

Every argument goes to `idf.py`. To flash a XIAO on your desk, **not wired** to an FM-1 (hold B while plugging it in): `.\build.ps1 -p COM5 flash`. esptool's reset does not start the new firmware: unplug the XIAO and plug it in again. The flash addresses and options are in `build/flash_args`; [INSTALL.md](INSTALL.md) has the same command for esptool alone.

The chip firmware embeds two small programs that run in the FM-1's RAM, through its ROM: `flashhelper/flashhelper.bin` (the flash helper) and `splash/splash.bin` (the copy screen). Both are in the repository, prebuilt. After a change to their source, rebuild them with pi32v2-llvm, then build the chip again:

```
.\flashhelper\build_flashhelper.ps1
.\splash\build_splash.ps1
```

## 4. The launcher

```
cd launcher
.\build.ps1 launcher_app
```

`build.ps1` sets `FM1B_TOOLCHAIN=open`, `FM1B_OPEN_TC` and `AC79_SDK` to the folders above, then runs `fm1-base/tools/build.py` with the venv's Python. Every argument goes to `build.py`: `--release X.Y[.Z]` makes a release build (its package identity and version string).

## 5. The chip updater

Build the chip firmware first (step 3). Then:

```
cd launcher
.\make_updater.ps1
```

It writes `updater_app/chip_image.inc` from `tests/usbkey-s3/build/fm1_usbkey.bin` (or the image given as its argument), then builds the updater. It also writes the image's CRC-32, which the chip checks.

---

## Tests (optional)

- **Host simulator of the launcher**: `launcher/.venv/Scripts/python launcher/fm1-base/tools/build.py launcher/launcher_app --host`, with `CC` set to a C compiler for your computer (default: `cc`). The program is `launcher/launcher_app/build/host/switcher_host`: on Windows, copy it to `switcher_host.exe` to run it.
- **Slot store test** on the computer: `tests/usbkey-s3/tests/slotstore_test/run_test.ps1`. It needs a Python venv with the `ziglang` package (`-Zig`, its `python.exe`) and miniz 1.14's `miniz.c` (`-Miniz`, its folder). `-Apps` takes FM-1 app `.bin` files, to measure the compression on real code.
