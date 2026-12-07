# Third-party notices: the chip firmware

The chip firmware (`main/`, built into `fm1_usbkey.bin` and carried by `chip_update.fwsc`) is MPL-2.0, except the parts below. Ship this file with every copy of the firmware, source or binary.

## FM-1-transporter and jl-uboot-tool (MIT)

`main/main.c`, section 5 (the JieLi protocol): `jl_crc16`, `jl_crc_cipher`, `put_be32`, `make_cdb`, `cmd_exec`, `wait_inquiry`, the WRITE_MEMORY arguments in `rom_mem_write`, and the USB timings `INQUIRY_TRIES`, `INQUIRY_RETRY_MS`, `XFER_TIMEOUT_MS`, `FIRST_CBW_DELAY_MS`. They come from FM-1-transporter (https://github.com/kurogedelic/FM-1-transporter, `src/jieli_uboot.c`, `src/pio_host.c`). FM-1-transporter ported the CRC and the cipher from jl-uboot-tool (https://github.com/kagaimiq/jl-uboot-tool, `crc.py`, `cipher.py`).

```
MIT License

Copyright (c) 2026 kurogedelic
Copyright (c) 2023 Andrey Grigoryev (kagaimiq)

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## Others in the same image

- `flashhelper/` and `splash/`: MPL-2.0, with felucca-bsp's `chip/fm1_flash.h` and display wiring as their base (their headers say so).
- ESP-IDF and espressif/usb: Apache-2.0, with the licences of the components linked in (ESP-IDF `docs/en/COPYRIGHT.rst`). Not yet listed here: to do before the release.
- miniz (the deflate): the copy in the ESP32-S3's ROM, through ESP-IDF's `miniz.h` (`library_impl.c`, `slotstore.c`); no miniz code is built into the image.
