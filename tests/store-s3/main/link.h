// The store program's link to the launcher (wifi-store branch). The chip is the USB host and the FM-1, running
// the launcher, is its USB-MIDI device: our SysEx frames (F0 7D 46 4C cmd .. F7, launcher/PROTOCOL.md) go both
// ways, as with the main firmware. Every function runs in the one task that owns the link (store_main.c).
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define LINK_FRAME_MAX 160   // bytes in a frame from the launcher, F0 and F7 included

// USB host on, ready for a device.
bool link_start(void);
// Waits up to ms for a device to enumerate, opens it and claims its USB-MIDI interface. product: its USB product
// string (printable ASCII, max bytes with the 0). False: none came, or it has no USB-MIDI.
bool link_open(int ms, char *product, int max);
// Lets go of the device (interface released, device closed).
void link_close(void);
// Runs the USB events for up to ms, then gives the oldest frame of ours that came in (copied into f, LINK_FRAME_MAX
// bytes): its length, 0 when none, -1 when the device is gone.
int link_poll(uint8_t *f, int ms);
// A whole frame (F0 .. F7) to the device. False: it did not go out.
bool link_send(const uint8_t *f, int n);
