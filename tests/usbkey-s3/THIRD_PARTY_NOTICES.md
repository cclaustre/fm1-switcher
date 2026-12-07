# Third-party notices: the chip firmware

The chip firmware (`main/`, built into `fm1_usbkey.bin` and carried by `chip_update.fwsc`) is MPL-2.0, except the parts below. Ship this file and the `licenses/` folder with every copy of the firmware, source or binary.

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
- miniz (the deflate): the copy in the ESP32-S3's ROM, through ESP-IDF's `miniz.h` (`library_impl.c`, `slotstore.c`); no miniz code is built into the image.

## ESP-IDF, the USB host and the C library

The chip's images (`bootloader.bin` and `fm1_usbkey.bin`) are built with ESP-IDF v6.1 and its Xtensa toolchain (GCC 15.2, picolibc 1.8.10), and the USB host component `espressif/usb` 1.6.0. The parts below are linked into them, as the build's link maps show (`build/fm1_usbkey.map`, `build/bootloader/bootloader.map`). The full licence texts are in [`licenses/`](licenses/).

| Part | Copyright | Licence |
|---|---|---|
| ESP-IDF (https://github.com/espressif/esp-idf): its own components (startup, drivers, HAL, flash, NVS, heap, log, VFS, pthread, the bootloader...) | Espressif Systems (Shanghai) Co., Ltd. | Apache-2.0 ([`licenses/Apache-2.0.txt`](licenses/Apache-2.0.txt)) |
| esp-usb, `host/usb` (https://github.com/espressif/esp-usb) | Espressif Systems (Shanghai) Co., Ltd. | Apache-2.0 |
| TF-PSA-Crypto, part of Mbed TLS 4.1.0 (ESP-IDF `components/mbedtls`): its PSA core and SHA functions | The Mbed TLS Contributors | Apache-2.0 OR GPL-2.0-or-later, taken here under Apache-2.0 |
| FreeRTOS Kernel V10.5.1, with Espressif's changes (ESP-IDF `components/freertos`) | Amazon.com, Inc. or its affiliates | MIT (below) |
| Xtensa port and HAL (ESP-IDF `components/xtensa`: `xtensa_context.S`, `xtensa_intr.c`, `xtensa_intr_asm.S`, `xtensa_vectors.S`, `libxt_hal.a`) | Cadence Design Systems, Inc. (formerly Tensilica Inc.) | MIT (below) |
| TLSF allocator (ESP-IDF `components/heap/tlsf`) | Matthew Conte | BSD-3-Clause (below) |
| picolibc 1.8.10 (the C library: stdio, strings, a few maths functions) | Keith Packard, the Newlib project and others, file by file | BSD-style licences, all listed in [`licenses/picolibc-COPYING.txt`](licenses/picolibc-COPYING.txt) (the toolchain's `share/licenses/picolibc/COPYING.picolibc`) |
| libgcc and libstdc++ (GCC's runtime) | Free Software Foundation, Inc. | GPL-3.0-or-later WITH GCC-exception-3.1: the exception puts no conditions on the image |

### FreeRTOS Kernel

```
Copyright (C) 2021 Amazon.com, Inc. or its affiliates.  All Rights Reserved.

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

### Xtensa port and HAL

```
Copyright (c) 1999-2019 Cadence Design Systems, Inc.

Permission is hereby granted, free of charge, to any person obtaining
a copy of this software and associated documentation files (the
"Software"), to deal in the Software without restriction, including
without limitation the rights to use, copy, modify, merge, publish,
distribute, sublicense, and/or sell copies of the Software, and to
permit persons to whom the Software is furnished to do so, subject to
the following conditions:

The above copyright notice and this permission notice shall be included
in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
```

### TLSF allocator

```
Copyright (c) 2006-2016, Matthew Conte
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice, this
   list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.

3. Neither the name of the copyright holder nor the names of its
   contributors may be used to endorse or promote products derived from
   this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

The ESP32-S3's ROM code (which the firmware calls, miniz among it) is in the chip itself: no copy of it is in the images.
