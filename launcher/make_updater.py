"""Writes updater_app/chip_image.inc from the chip's build (the ESP32-S3 app image).

    python make_updater.py [path/to/fm1_usbkey.bin]

Default image: ../tests/usbkey-s3/build/fm1_usbkey.bin. Checks that it is an
ESP-IDF app image (app description magic at 0x20), then writes the bytes, the
size, the CRC-32 (IEEE, the chip checks it) and a label (the build date and
time) for updater_app/app.c. make_updater.ps1 runs this, then builds the
updater.
"""
import sys
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
DEFAULT = HERE.parent / "tests" / "usbkey-s3" / "build" / "fm1_usbkey.bin"
OUT = HERE / "updater_app" / "chip_image.inc"
APP_DESC = 0x20                     # esp_app_desc_t: after the image header and the first segment's header
MAGIC = 0xABCD5432


def field(img, off, n):
    return img[APP_DESC + off:APP_DESC + off + n].split(b"\0", 1)[0].decode("ascii", "replace")


def main():
    src = Path(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT
    img = src.read_bytes()
    if len(img) < APP_DESC + 256 or img[0] != 0xE9:
        raise SystemExit(f"{src}: not an ESP-IDF app image")
    if int.from_bytes(img[APP_DESC:APP_DESC + 4], "little") != MAGIC:
        raise SystemExit(f"{src}: no app description at 0x20")
    if len(img) > 1024 * 1024:
        raise SystemExit(f"{src}: {len(img)} bytes, over 1 MiB (the chip's receive buffer)")
    project = field(img, 48, 32)
    date, time = " ".join(field(img, 96, 16).split()), field(img, 80, 16)
    label = f"{date} {time}"
    crc = zlib.crc32(img) & 0xFFFFFFFF

    lines = [
        "/* Written by make_updater.py: do not edit. */",
        f"/* {src.name}: project {project}, built {label} */",
        f"#define CHIP_IMG_SIZE {len(img)}u",
        f"#define CHIP_IMG_CRC 0x{crc:08X}u",
        f'#define CHIP_IMG_LABEL "{label}"',
        "static const uint8_t CHIP_IMG[CHIP_IMG_SIZE] = {",
    ]
    for o in range(0, len(img), 16):
        lines.append("    " + ",".join(f"0x{b:02X}" for b in img[o:o + 16]) + ",")
    lines.append("};")
    OUT.write_text("\n".join(lines) + "\n", encoding="ascii")
    print(f"{OUT}: {len(img)} bytes, CRC-32 {crc:08X}, project {project}, built {label}")


if __name__ == "__main__":
    main()
