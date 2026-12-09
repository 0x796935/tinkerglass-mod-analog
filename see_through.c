/*
 * see_through — DJI's tap gesture for the camera view while the radio is analog (Goggles 3, fw 01.00.1600).
 *
 * A double tap on the goggles (UserInputManager::handleUserInput, event 0xa) toggles DJI's see-through view:
 * the goggles' cameras in the middle, the aircraft's video in a corner (vst type 1, "virtual liveview"), or
 * the cameras alone (type 0). With analog_view on the video plane DJI's pipeline gets no picture: the
 * corner stays grey, and switching it off fails (VirtualBackVST::stop, "rmlsync channel attr is not
 * enabled"). dji_media_server aborts, and every restart aborts again while the plane is ours (2026-12-09,
 * twice). So while analog the tap does nothing.
 *
 * Both are exported by libapp_util.so and called through its PLT.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>

#include "see_through.h"
#include "stock_ui.h"

static const tg_host *H;

static int dropped(const char *what)
{
    if (!H || !stock_ui_analog()) return 0;
    TG_LOG(H, TG_INFO, "a tap for DJI's %s ignored: analog has the video plane", what);
    return 1;
}

/* VirtualLvManager::triggerVirtualToggleRequestByIMU() */
__attribute__((visibility("default")))
void _ZN16VirtualLvManager32triggerVirtualToggleRequestByIMUEv(void *self)
{
    static void (*real)(void *);
    if (dropped("camera view with the video in a corner")) return;
    if (!real) real = (void (*)(void *))dlsym(RTLD_NEXT, "_ZN16VirtualLvManager32triggerVirtualToggleRequestByIMUEv");
    if (real) real(self);
}

/* VstManager::triggerNormalVstToggleRequest() */
__attribute__((visibility("default")))
void _ZN10VstManager29triggerNormalVstToggleRequestEv(void *self)
{
    static void (*real)(void *);
    if (dropped("camera view")) return;
    if (!real) real = (void (*)(void *))dlsym(RTLD_NEXT, "_ZN10VstManager29triggerNormalVstToggleRequestEv");
    if (real) real(self);
}

void see_through_start(const tg_host *host) { H = host; }
