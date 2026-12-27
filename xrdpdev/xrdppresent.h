/*
 * Present extension vblank pacing for pxvdirds.
 *
 * Without a driver-registered Present implementation, Xorg falls back to
 * `present_fake` (hardcoded 60 Hz) even when RandR advertises 120/144 Hz.
 */

#ifndef _XRDPPRESENT_H
#define _XRDPPRESENT_H

#include <xorg-server.h>
#include <xorgVersion.h>
#include <xf86.h>

extern Bool
rdpPresentInit(ScreenPtr pScreen);

#endif
