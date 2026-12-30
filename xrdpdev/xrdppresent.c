/*
 * Present extension vblank pacing for pxvdirds.
 *
 * Drives Present UST/MSC and vblank notifications from `dev->refresh_rate`
 * (dynamically updated via XUP 302 param4) with one phase-locked monotonic
 * timer per screen so software and glamor clients alike pace at the active
 * refresh rate (e.g. 60/120/144 Hz) instead of Xorg's fixed 60 Hz fallback.
 */

#if defined(HAVE_CONFIG_H)
#include "config_ac.h"
#endif

#include <stdlib.h>
#include <stdint.h>

#include <xorg-server.h>
#include <xorgVersion.h>
#include <xf86.h>
#include <randrstr.h>
#if XORG_VERSION_CURRENT >= XORG_VERSION_NUMERIC(1, 18, 0, 0, 0)
#include <present.h>
#endif

#include "rdp.h"
#include "xrdppresent.h"
#if defined(XORGXRDP_GLAMOR)
#include <glamor.h>
#include "xrdpdri3.h"
#endif

#if XORG_VERSION_CURRENT >= XORG_VERSION_NUMERIC(1, 18, 0, 0, 0)

typedef struct _rdpPresentVblank {
    uint64_t event_id;
    uint64_t target_msc;
    uint64_t target_ust;
    struct _rdpPresentVblank *next;
} rdpPresentVblank;

typedef struct _rdpPresentState {
    ScreenPtr pScreen;
    CloseScreenProcPtr CloseScreen;
    OsTimerPtr timer;
    uint64_t base_ust;
    uint64_t base_msc;
    int active_hz;
    rdpPresentVblank *pending;
} rdpPresentState;

static DevPrivateKeyRec g_present_screen_key;

static inline rdpPresentState *
rdpPresentGetState(ScreenPtr pScreen)
{
    if (!dixPrivateKeyRegistered(&g_present_screen_key))
    {
        return NULL;
    }
    return (rdpPresentState *) dixGetPrivate(&pScreen->devPrivates,
                                             &g_present_screen_key);
}

static inline int
rdpPresentTargetHz(ScreenPtr pScreen)
{
    ScrnInfoPtr pScrn;
    rdpPtr dev;

    if (pScreen == NULL)
    {
        return PXVDIRDS_DEFAULT_REFRESH_HZ;
    }
    pScrn = xf86Screens[pScreen->myNum];
    dev = (pScrn != NULL) ? XRDPPTR(pScrn) : NULL;
    if (dev != NULL && dev->refresh_rate > 0)
    {
        return rdpClampRefreshHz(dev->refresh_rate);
    }
    return PXVDIRDS_DEFAULT_REFRESH_HZ;
}

static void
rdpPresentSyncClock(rdpPresentState *state, uint64_t *out_ust, uint64_t *out_msc)
{
    uint64_t now = GetTimeInMicros();
    int desired_hz = rdpPresentTargetHz(state->pScreen);
    int cur_hz = (state->active_hz > 0) ? state->active_hz : desired_hz;
    uint64_t elapsed;
    uint64_t delta_msc;

    if (state->base_ust == 0)
    {
        state->base_ust = now;
        state->base_msc = 0;
        state->active_hz = desired_hz;
    }

    elapsed = (now >= state->base_ust) ? (now - state->base_ust) : 0;
    delta_msc = (elapsed * (uint64_t) cur_hz) / 1000000ULL;

    if (desired_hz != cur_hz)
    {
        /* Re-anchor monotonically at the rate transition so MSC never jumps backward. */
        state->base_msc += delta_msc;
        state->base_ust = now;
        state->active_hz = desired_hz;
        *out_ust = now;
        *out_msc = state->base_msc;
        return;
    }

    *out_msc = state->base_msc + delta_msc;
    *out_ust = state->base_ust + (delta_msc * 1000000ULL) / (uint64_t) cur_hz;
}

static CARD32
rdpPresentTimerCallback(OsTimerPtr timer, CARD32 time, void *arg);

static void
rdpPresentArmTimer(rdpPresentState *state)
{
    rdpPresentVblank *cur;
    uint64_t earliest = 0;
    uint64_t now;
    CARD32 target_ms;

    if (state->pending == NULL)
    {
        if (state->timer != NULL)
        {
            TimerCancel(state->timer);
        }
        return;
    }

    earliest = state->pending->target_ust;
    for (cur = state->pending->next; cur != NULL; cur = cur->next)
    {
        if (cur->target_ust < earliest)
        {
            earliest = cur->target_ust;
        }
    }

    now = GetTimeInMicros();
    if (earliest <= now)
    {
        target_ms = GetTimeInMillis();
    }
    else
    {
        uint64_t delta_us = earliest - now;
        CARD32 delta_ms = (CARD32) ((delta_us + 500ULL) / 1000ULL);
        if (delta_ms == 0)
        {
            delta_ms = 1;
        }
        target_ms = GetTimeInMillis() + delta_ms;
    }

    /* Avoid TimerForceOld so queue_vblank never re-enters present_event_notify synchronously. */
    state->timer = TimerSet(state->timer,
                            TimerAbsolute,
                            target_ms,
                            rdpPresentTimerCallback,
                            state);
}

static CARD32
rdpPresentTimerCallback(OsTimerPtr timer, CARD32 time, void *arg)
{
    rdpPresentState *state = (rdpPresentState *) arg;
    uint64_t ust = 0;
    uint64_t msc = 0;
    uint64_t now;
    rdpPresentVblank **pp;
    rdpPresentVblank *ready_head = NULL;
    rdpPresentVblank *ready_tail = NULL;
    rdpPresentVblank *entry;

    if (state == NULL)
    {
        return 0;
    }

    rdpPresentSyncClock(state, &ust, &msc);
    now = GetTimeInMicros();

    pp = &state->pending;
    while (*pp != NULL)
    {
        entry = *pp;
        if (entry->target_msc <= msc || entry->target_ust <= now + 500ULL)
        {
            *pp = entry->next;
            entry->next = NULL;
            if (ready_tail == NULL)
            {
                ready_head = entry;
                ready_tail = entry;
            }
            else
            {
                ready_tail->next = entry;
                ready_tail = entry;
            }
        }
        else
        {
            pp = &entry->next;
        }
    }

    while (ready_head != NULL)
    {
        uint64_t ev_id = ready_head->event_id;
        uint64_t notify_msc = (ready_head->target_msc > msc) ? ready_head->target_msc : msc;
        uint64_t notify_ust = (now > ust) ? now : ust;
        /* Of several late frames only the last one belongs to the current refresh. If all
           reported it, the client would aim its next frames at one refresh as well. */
        if (ready_head->next != NULL)
        {
            notify_msc = ready_head->target_msc;
            notify_ust = ready_head->target_ust;
        }
        entry = ready_head;
        ready_head = ready_head->next;
        free(entry);
        present_event_notify(ev_id, notify_ust, notify_msc);
    }

    rdpPresentArmTimer(state);
    return 0;
}

static RRCrtcPtr
rdpPresentGetCrtc(WindowPtr window)
{
    ScreenPtr pScreen;
    rrScrPrivPtr pRRScrPriv;
    int i;
    int cx;
    int cy;

    if (window == NULL || window->drawable.pScreen == NULL)
    {
        return NULL;
    }
    pScreen = window->drawable.pScreen;
    pRRScrPriv = rrGetScrPriv(pScreen);
    if (pRRScrPriv == NULL || pRRScrPriv->numCrtcs <= 0)
    {
        return NULL;
    }

    cx = window->drawable.x + (window->drawable.width / 2);
    cy = window->drawable.y + (window->drawable.height / 2);
    for (i = 0; i < pRRScrPriv->numCrtcs; i++)
    {
        RRCrtcPtr crtc = pRRScrPriv->crtcs[i];
        if (crtc != NULL && crtc->mode != NULL)
        {
            int w = crtc->mode->mode.width;
            int h = crtc->mode->mode.height;
            if (cx >= crtc->x && cx < crtc->x + w && cy >= crtc->y && cy < crtc->y + h)
            {
                return crtc;
            }
        }
    }

    for (i = 0; i < pRRScrPriv->numCrtcs; i++)
    {
        if (pRRScrPriv->crtcs[i] != NULL && pRRScrPriv->crtcs[i]->mode != NULL)
        {
            return pRRScrPriv->crtcs[i];
        }
    }
    return pRRScrPriv->crtcs[0];
}

static int
rdpPresentGetUstMsc(RRCrtcPtr crtc, uint64_t *ust, uint64_t *msc)
{
    rdpPresentState *state;

    if (crtc == NULL || crtc->pScreen == NULL)
    {
        return BadMatch;
    }
    state = rdpPresentGetState(crtc->pScreen);
    if (state == NULL)
    {
        return BadMatch;
    }
    rdpPresentSyncClock(state, ust, msc);
    return Success;
}

/*
 * Note on return type/value: Xorg's present.h typedef declares this callback
 * returning `Bool` (which is `int`), but present_scmd.c checks `!= Success` (0)
 * just like xf86-video-modesetting's ms_present_queue_vblank(). Returning
 * TRUE (1) would be misinterpreted as BadRequest and fire immediately.
 */
static Bool
rdpPresentQueueVblank(RRCrtcPtr crtc, uint64_t event_id, uint64_t msc)
{
    rdpPresentState *state;
    rdpPresentVblank *entry;
    rdpPresentVblank **tail;
    uint64_t cur_ust = 0;
    uint64_t cur_msc = 0;
    uint64_t target_ust;
    int hz;

    if (crtc == NULL || crtc->pScreen == NULL)
    {
        return BadMatch;
    }
    state = rdpPresentGetState(crtc->pScreen);
    if (state == NULL)
    {
        return BadMatch;
    }

    rdpPresentSyncClock(state, &cur_ust, &cur_msc);
    hz = (state->active_hz > 0) ? state->active_hz : PXVDIRDS_DEFAULT_REFRESH_HZ;

    if (msc <= state->base_msc)
    {
        target_ust = GetTimeInMicros();
    }
    else
    {
        target_ust = state->base_ust + ((msc - state->base_msc) * 1000000ULL) / (uint64_t) hz;
    }

    entry = (rdpPresentVblank *) calloc(1, sizeof(rdpPresentVblank));
    if (entry == NULL)
    {
        return BadAlloc;
    }
    entry->event_id = event_id;
    entry->target_msc = msc;
    entry->target_ust = target_ust;
    /* Several entries can come due in one timer callback, so keep them in MSC order;
       otherwise the last frame shown is an old one. Of two frames for the same MSC
       only the newer is shown; report it first, or the client counts both, aims its
       next two frames at one MSC again and stays at half the refresh rate. */
    for (tail = &state->pending; *tail != NULL && (*tail)->target_msc < msc; tail = &(*tail)->next)
    {
    }
    entry->next = *tail;
    *tail = entry;

    rdpPresentArmTimer(state);
    return Success;
}

static void
rdpPresentAbortVblank(RRCrtcPtr crtc, uint64_t event_id, uint64_t msc)
{
    rdpPresentState *state;
    rdpPresentVblank **pp;

    (void) msc;
    if (crtc == NULL || crtc->pScreen == NULL)
    {
        return;
    }
    state = rdpPresentGetState(crtc->pScreen);
    if (state == NULL)
    {
        return;
    }

    pp = &state->pending;
    while (*pp != NULL)
    {
        if ((*pp)->event_id == event_id)
        {
            rdpPresentVblank *victim = *pp;
            *pp = victim->next;
            free(victim);
            break;
        }
        pp = &(*pp)->next;
    }
    rdpPresentArmTimer(state);
}

static void
rdpPresentFlush(WindowPtr window)
{
#if defined(XORGXRDP_GLAMOR)
    /* The client gets its buffer back right after this. Without implicit sync it
       would draw the next frame into it before the GPU has copied this one. */
    if (g_dri3_no_implicit_sync)
    {
        glamor_finish(window->drawable.pScreen);
    }
#endif
}

static Bool
rdpPresentCloseScreen(ScreenPtr pScreen)
{
    rdpPresentState *state = rdpPresentGetState(pScreen);
    CloseScreenProcPtr next_close = NULL;

    if (state != NULL)
    {
        rdpPresentVblank *cur = state->pending;
        state->pending = NULL;
        if (state->timer != NULL)
        {
            TimerFree(state->timer);
            state->timer = NULL;
        }
        while (cur != NULL)
        {
            rdpPresentVblank *next = cur->next;
            free(cur);
            cur = next;
        }
        next_close = state->CloseScreen;
        pScreen->CloseScreen = next_close;
        dixSetPrivate(&pScreen->devPrivates, &g_present_screen_key, NULL);
        free(state);
    }

    if (next_close != NULL)
    {
        return next_close(pScreen);
    }
    return TRUE;
}

static present_screen_info_rec g_present_info = {
    .version = PRESENT_SCREEN_INFO_VERSION,
    .get_crtc = rdpPresentGetCrtc,
    .get_ust_msc = rdpPresentGetUstMsc,
    .queue_vblank = rdpPresentQueueVblank,
    .abort_vblank = rdpPresentAbortVblank,
    .flush = rdpPresentFlush,
    .capabilities = PresentCapabilityNone,
    .check_flip = NULL,
    .flip = NULL,
    .unflip = NULL,
    .check_flip2 = NULL,
};

Bool
rdpPresentInit(ScreenPtr pScreen)
{
    rdpPresentState *state;

    if (!dixRegisterPrivateKey(&g_present_screen_key, PRIVATE_SCREEN, 0))
    {
        return FALSE;
    }
    state = (rdpPresentState *) calloc(1, sizeof(rdpPresentState));
    if (state == NULL)
    {
        return FALSE;
    }
    state->pScreen = pScreen;
    state->base_ust = GetTimeInMicros();
    state->base_msc = 0;
    state->active_hz = rdpPresentTargetHz(pScreen);
    dixSetPrivate(&pScreen->devPrivates, &g_present_screen_key, state);

    if (!present_screen_init(pScreen, &g_present_info))
    {
        dixSetPrivate(&pScreen->devPrivates, &g_present_screen_key, NULL);
        free(state);
        return FALSE;
    }

    state->CloseScreen = pScreen->CloseScreen;
    pScreen->CloseScreen = rdpPresentCloseScreen;
    return TRUE;
}

#else

Bool
rdpPresentInit(ScreenPtr pScreen)
{
    (void) pScreen;
    return TRUE;
}

#endif
