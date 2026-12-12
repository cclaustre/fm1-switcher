# Third-party notices: the store program

The store program (`main/`, built into `fm1_store.bin` and carried by `store_update.fwsc`) is MPL-2.0, except the parts below. It also builds in `../usbkey-s3/main/slotstore.c` (MPL-2.0). Ship this file, [`../usbkey-s3/THIRD_PARTY_NOTICES.md`](../usbkey-s3/THIRD_PARTY_NOTICES.md) and the [`../usbkey-s3/licenses/`](../usbkey-s3/licenses/) folder with every copy of the program, source or binary.

## The parts the chip firmware has too

The store program is built with the same ESP-IDF v6.1, toolchain and `espressif/usb` 1.6.0 as the chip firmware, and links the same parts: ESP-IDF's own components, esp-usb, FreeRTOS, the Xtensa port and HAL, the TLSF allocator, picolibc, libgcc and libstdc++. Their copyrights, licences and texts are in [`../usbkey-s3/THIRD_PARTY_NOTICES.md`](../usbkey-s3/THIRD_PARTY_NOTICES.md), "ESP-IDF, the USB host and the C library". Mbed TLS: see below, the store links more of it.

## The network parts

These are linked into `fm1_store.bin` only, as the build's link map shows (`build/fm1_store.map`).

| Part | Copyright | Licence |
|---|---|---|
| ESP-IDF's WiFi and PHY libraries, binaries only (`components/esp_wifi/lib/esp32s3`: `libnet80211.a`, `libpp.a`, `libcore.a`, `libmesh.a`, `libespnow.a`; `esp_phy/lib/esp32s3`: `libphy.a`, `libbtbb.a`) | Espressif Systems (Shanghai) Co., Ltd. | Apache-2.0 ([`../usbkey-s3/licenses/Apache-2.0.txt`](../usbkey-s3/licenses/Apache-2.0.txt)) |
| ESP-IDF's network glue (`esp_wifi`, `esp_netif`, `esp_event`, `esp-tls`, `esp_coex`; the CA bundle's code, `mbedtls/esp_crt_bundle`) | Espressif Systems (Shanghai) Co., Ltd. | Apache-2.0 |
| Mbed TLS 4.1.0 and its TF-PSA-Crypto (ESP-IDF `components/mbedtls`): TLS, X.509, the PSA core and its algorithms | The Mbed TLS Contributors | Apache-2.0 OR GPL-2.0-or-later, taken here under Apache-2.0 |
| lwIP 2.2.0, the TCP/IP stack (ESP-IDF `components/lwip`), with Espressif's port | Swedish Institute of Computer Science and the lwIP contributors; the port: Espressif | BSD-3-Clause (below); the port: Apache-2.0 |
| wpa_supplicant (ESP-IDF `components/wpa_supplicant`: the WPA2 / WPA3 handshakes), with Espressif's port | Jouni Malinen and contributors; the port: Espressif | BSD-3-Clause (below); the port: Apache-2.0 |
| http_parser (ESP-IDF `components/http_parser`) | Joyent, Inc. and other Node contributors; based on NGINX, Igor Sysoev | MIT (below) |
| The root certificates of the CA bundle (ESP-IDF `components/mbedtls/esp_crt_bundle/cacrt_all.pem`, the "common" set: `cmn_crt_authorities.csv`), certificate data from Mozilla's `certdata.txt` as curl extracts it (https://curl.se/docs/caextract.html) | Mozilla and the certificate authorities | MPL-2.0, as curl's page says ("the same license as the Mozilla source file"); the source file: `security/nss/lib/ckfw/builtins/certdata.txt` in Mozilla's Firefox source (https://github.com/mozilla-firefox/firefox) |

### lwIP

```
Copyright (c) 2001, 2002 Swedish Institute of Computer Science.
All rights reserved.

Redistribution and use in source and binary forms, with or without modification,
are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice,
   this list of conditions and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.
3. The name of the author may not be used to endorse or promote products
   derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR IMPLIED
WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT
SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT
OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING
IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY
OF SUCH DAMAGE.
```

### wpa_supplicant

```
Copyright (c) 2002-2022, Jouni Malinen <j@w1.fi> and contributors
All Rights Reserved.

This software may be distributed, used, and modified under the terms of
BSD license:

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are
met:

1. Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.

3. Neither the name(s) of the above-listed copyright holder(s) nor the
   names of its contributors may be used to endorse or promote products
   derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

### http_parser

```
Based on src/http/ngx_http_parse.c from NGINX copyright Igor Sysoev

Additional changes are licensed under the same terms as NGINX and
copyright Joyent, Inc. and other Node contributors. All rights reserved.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to
deal in the Software without restriction, including without limitation the
rights to use, copy, modify, merge, publish, distribute, sublicense, and/or
sell copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
IN THE SOFTWARE.
```
