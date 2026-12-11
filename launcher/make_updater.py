"""Writes updater_app/chip_image.inc from the chip's build (the ESP32-S3 app image).

    python make_updater.py [path/to/fm1_usbkey.bin]
    python make_updater.py path/to/fm1_store.bin

Default image: ../tests/usbkey-s3/build/fm1_usbkey.bin. Checks that it is an
ESP-IDF app image (app description magic at 0x20), then writes the bytes, the
size, the CRC-32 (IEEE, the chip checks it) and a label (the build date and
time) for updater_app/app.c. make_updater.ps1 runs this, then builds the
updater.

The store program (project fm1_store, tests/store-s3) goes in a store package
instead: a header, then the program deflated (stp_hdr_t in the chip's
storeprog_impl.c), written to store_updater_app/store_image.inc.
make_store_updater.ps1 runs this with it, then builds store_updater_app.
"""
import struct
import sys
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
DEFAULT = HERE.parent / "tests" / "usbkey-s3" / "build" / "fm1_usbkey.bin"
OUT = HERE / "updater_app" / "chip_image.inc"
STORE_OUT = HERE / "store_updater_app" / "store_image.inc"
STORE_PROJECT = "fm1_store"
STORE_MAGIC = b"FM1STOR1"
STORE_RAW_MAX = 0xF0000             # the chip's app partitions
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
    out = OUT
    if project == STORE_PROJECT:
        if len(img) > STORE_RAW_MAX:
            raise SystemExit(f"{src}: {len(img)} bytes, over the chip's app partition ({STORE_RAW_MAX})")
        sha = img[APP_DESC + 144:APP_DESC + 176]           # esp_app_desc_t.app_elf_sha256
        version = field(img, 16, 32)
        c = zlib.compressobj(9, zlib.DEFLATED, -15, 9)      # raw deflate (the ROM's tinfl): no zlib header
        z = c.compress(img) + c.flush()
        if zlib.decompress(z, -15) != img:
            raise SystemExit("deflate check failed")
        head = struct.pack("<8sIIII32s32s", STORE_MAGIC, len(img), zlib.crc32(img) & 0xFFFFFFFF, len(z),
                           zlib.crc32(z) & 0xFFFFFFFF, sha, version.encode("ascii", "replace")[:32])
        print(f"store program {version}: {len(img)} bytes, {len(z)} deflated")
        img = head + z
        out = STORE_OUT
        # the same package as a file, for a devkit: esptool write_flash 0x200000 (the fwimg partition)
        STORE_OUT.with_name("store_package.bin").write_bytes(img)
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
    out.write_text("\n".join(lines) + "\n", encoding="ascii")
    print(f"{out}: {len(img)} bytes, CRC-32 {crc:08X}, project {project}, built {label}")


if __name__ == "__main__":
    main()
