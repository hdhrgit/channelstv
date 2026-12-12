// Updates the board fetches itself: the latest release's versions.tsv lists the versions on
// offer, newest first, a line each of tab-separated fields:
//   version  bootloader  size  sha256  url
// (bootloader: the bootloader version the image needs; size and sha256: the app image's; url:
// one of this project's release downloads, nothing else is taken). An image goes to the spare
// slot as it comes, is checked against its size and SHA-256, and the board restarts into it;
// main.c rolls back if it doesn't reach Wi-Fi in time. Nothing is asked of the network until a
// check is asked for. What the last update came to (this way or by POST /api/ota) is kept in
// NVS and shown after the restart.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_partition.h"
#include "cJSON.h"

typedef enum { UPDATE_IDLE, UPDATE_CHECKING, UPDATE_CHECKED, UPDATE_INSTALLING, UPDATE_RESTARTING, UPDATE_ERROR } update_state_t;

// Reads what the last update came to. Call once NVS is up.
void update_init(void);
// The running image reached the network (main.c has just marked it valid).
void update_confirmed(void);
// This board can run the images: its bootloader knows the flash's high performance mode and its
// flash chip has one (or runs at 120 MHz without).
bool update_board_ok(void);
// Notes an image written to part, about to be started, for the next start to say how it went.
void update_record(const esp_partition_t *part);

// Around flash writes of any length: keeps the screen from being drawn meanwhile (LVGL's lock,
// so not for long with a finger waiting), see update.c. hold returns true.
bool update_screen_hold(void);
void update_screen_release(void);

// Fetches the list. False if busy or not on the network.
bool update_check(void);
// Installs that version from the list, NULL for the newest; stops playback. False with *why if
// it can't start.
bool update_install(const char *version, const char **why);
update_state_t update_state(void);
bool update_busy(void); // checking, installing or about to restart
// Changes with the state and with each percent installed.
unsigned update_gen(void);
// The list's newest version if it is newer than this one, else "".
void update_newer(char *out, size_t len);
int update_percent(void);
const char *update_error(void);
// "Updated from 0.10.2 to 0.11.0", "0.11.0 did not start: back on 0.10.2", ... or "".
const char *update_last(void);
// {"version":..,"state":..,"last":..,"error":..,"target":..,"percent":..,"releases":[{"version":..,"size":..,"newer":1|0|-1}]}
cJSON *update_status(void);
