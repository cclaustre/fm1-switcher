/* SPDX-License-Identifier: MPL-2.0 */
/* The store updater: the chip updater (../updater_app/app.c, same protocol) carrying the store program, the chip's
 * separate WiFi program for the launcher's catalogue (tests/store-s3). store_image.inc is written by
 * ../make_store_updater.ps1: a store package (header + the program deflated), which chips with storeprog_impl.c
 * keep; older chips refuse it ("Not a firmware for this chip"). */
#define UPD_IMAGE_INC "../store_updater_app/store_image.inc"
#define UPD_TITLE "STORE UPDATE"
#define UPD_LINE "The WiFi store program for the chip"
#include "../updater_app/app.c"