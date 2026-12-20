/*
 * What the Mac sends the dongle over its USB serial port (the Prospector
 * Host app, russwinch/zmk-prospector-host): src/dongle_host_feed.c.
 */

#pragma once

#include "screen_fx/fx.h"

/* The latest of it, the clock brought up to now. */
void dongle_host_feed_get(struct fx_host *host);
