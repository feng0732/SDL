/*
  Copyright (C) 1997-2026 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/

#include <SDL3/SDL.h>

#include "testautomation_channel_scene.h"

/*
  Timer callbacks run on SDL's timer thread and can still be executing after a
  cast is stopped, so the records they read must stay valid for the lifetime of
  the process. Cast records are therefore append-only: ChannelScene_Init()
  never reuses or rewrites them, and every notification carries the cast id it
  was posted for. The main thread settles a hit only when the cast id still
  matches the caster's current cast, which is how a stray tick from an earlier
  cast is rejected instead of being credited to a re-cast.
*/

static Uint32 scene_event_type = 0;

/* Process-wide and only advanced on the main thread, so a cast id is never
   reused by a later scene or a later run of the same test. */
static Uint32 next_cast_id = 1;

static bool PostCastTick(Uint32 event_type, const ChannelCast *cast, bool from_timer)
{
    SDL_Event event;

    SDL_zero(event);
    event.type = event_type;
    event.user.code = cast->cast_index;
    event.user.data1 = (void *)cast;
    event.user.data2 = (void *)(uintptr_t)cast->cast_id;

    if (from_timer) {
        SDL_AddAtomicInt(&cast->scene->timer_notifications, 1);
    }

    return SDL_PushEvent(&event);
}

static Uint32 SDLCALL ChannelTimerCallback(void *userdata, SDL_TimerID timerID, Uint32 interval)
{
    ChannelCast *cast = (ChannelCast *)userdata;

    /* A notification only says that time passed; the main loop decides whether
       it still belongs to a live cast. Nothing here may touch scene state that
       the main thread mutates. */
    PostCastTick(cast->scene->event_type, cast, true);

    return interval;
}

static void EndCast(ChannelCast *cast, bool left_scene)
{
    ChannelScene *scene;

    if (!cast->active) {
        return;
    }

    scene = cast->scene;
    cast->active = false;
    cast->ended_by_leave = left_scene;
    if (scene->active_cast[cast->caster_index] == cast->cast_index) {
        scene->active_cast[cast->caster_index] = -1;
    }
    if (cast->timer) {
        SDL_RemoveTimer(cast->timer);
        cast->timer = 0;
    }
}

bool ChannelScene_Init(ChannelScene *scene, const char *const caster_names[], int num_casters)
{
    int i;

    if (!scene || !caster_names || num_casters < 0 || num_casters > CHANNEL_MAX_CASTERS) {
        return false;
    }

    /* Stop anything a previous run of this scene left behind. */
    ChannelScene_Shutdown(scene);

    if (!scene->initialized) {
        SDL_zero(*scene);
        scene->initialized = true;
    }

    if (scene_event_type == 0) {
        scene_event_type = SDL_RegisterEvents(1);
    }
    if (scene_event_type == 0) {
        SDL_SetError("Couldn't register a channel event type");
        return false;
    }
    scene->event_type = scene_event_type;

    scene->num_casters = num_casters;
    for (i = 0; i < CHANNEL_MAX_CASTERS; ++i) {
        scene->active_cast[i] = -1;
        scene->casters[i].name = NULL;
        scene->casters[i].in_scene = false;
    }
    for (i = 0; i < num_casters; ++i) {
        scene->casters[i].name = caster_names[i];
        scene->casters[i].in_scene = true;
    }

    /* Reset the per-run bookkeeping, but keep the cast records so that a tick
       still in flight from an earlier run stays readable. */
    scene->num_hits = 0;
    scene->dropped_stale = 0;
    scene->dropped_absent = 0;
    scene->log_overflow = false;
    scene->on_hit = NULL;
    scene->on_hit_userdata = NULL;
    SDL_SetAtomicInt(&scene->timer_notifications, 0);

    return true;
}

void ChannelScene_Shutdown(ChannelScene *scene)
{
    int i;

    if (!scene || !scene->initialized) {
        return;
    }

    for (i = 0; i < scene->num_casts; ++i) {
        ChannelCast *cast = &scene->casts[i];
        if (cast->timer) {
            SDL_RemoveTimer(cast->timer);
            cast->timer = 0;
        }
        if (cast->active) {
            cast->active = false;
            if (cast->caster_index >= 0 && cast->caster_index < CHANNEL_MAX_CASTERS) {
                if (scene->active_cast[cast->caster_index] == cast->cast_index) {
                    scene->active_cast[cast->caster_index] = -1;
                }
            }
        }
    }
    for (i = 0; i < CHANNEL_MAX_CASTERS; ++i) {
        scene->active_cast[i] = -1;
    }
}

int ChannelScene_StartCast(ChannelScene *scene, int caster_index, Uint32 interval_ms, int damage_per_hit, int hit_budget)
{
    ChannelCast *cast;
    int cast_index;

    if (!scene || !scene->initialized || caster_index < 0 || caster_index >= scene->num_casters) {
        return -1;
    }
    if (!scene->casters[caster_index].in_scene) {
        return -1;
    }
    /* Starting a new cast while this caster is channeling must be refused; the
       running cast keeps its own hit sequence. */
    if (scene->active_cast[caster_index] >= 0) {
        return -1;
    }
    if (scene->num_casts >= CHANNEL_MAX_CASTS) {
        return -1;
    }
    if (interval_ms == 0 || damage_per_hit < 0) {
        return -1;
    }

    cast_index = scene->num_casts++;
    cast = &scene->casts[cast_index];

    /* First use of this slot, and it will never be handed to another cast. */
    cast->scene = scene;
    cast->cast_index = cast_index;
    cast->caster_index = caster_index;
    cast->cast_id = next_cast_id++;
    cast->interval_ms = interval_ms;
    cast->damage_per_hit = damage_per_hit;
    cast->hit_budget = hit_budget;
    cast->hits = 0;
    cast->damage_total = 0;
    cast->active = true;
    cast->ended_by_leave = false;
    cast->log_overflow = false;
    cast->timer = 0;

    scene->active_cast[caster_index] = cast_index;

    /* SDL may invoke the callback before SDL_AddTimer() returns, so the cast
       record has to be fully valid first. */
    cast->timer = SDL_AddTimer(interval_ms, ChannelTimerCallback, cast);
    if (!cast->timer) {
        cast->active = false;
        scene->active_cast[caster_index] = -1;
        return -1;
    }

    return cast_index;
}

bool ChannelScene_StopCast(ChannelScene *scene, int caster_index)
{
    int cast_index;

    if (!scene || !scene->initialized || caster_index < 0 || caster_index >= scene->num_casters) {
        return false;
    }

    cast_index = scene->active_cast[caster_index];
    if (cast_index < 0) {
        return false;
    }

    EndCast(&scene->casts[cast_index], false);
    return true;
}

bool ChannelScene_LeaveScene(ChannelScene *scene, int caster_index)
{
    int cast_index;

    if (!scene || !scene->initialized || caster_index < 0 || caster_index >= scene->num_casters) {
        return false;
    }
    if (!scene->casters[caster_index].in_scene) {
        return false;
    }

    cast_index = scene->active_cast[caster_index];
    if (cast_index >= 0) {
        EndCast(&scene->casts[cast_index], true);
    }
    scene->casters[caster_index].in_scene = false;
    return true;
}

static void SettleHit(ChannelScene *scene, ChannelCast *cast)
{
    ChannelHit *hit;

    cast->hits++;
    cast->damage_total += cast->damage_per_hit;

    if (scene->num_hits < CHANNEL_MAX_HITS) {
        hit = &scene->hits[scene->num_hits++];
        hit->caster_index = cast->caster_index;
        hit->cast_index = cast->cast_index;
        hit->cast_id = cast->cast_id;
        hit->ordinal = cast->hits;
        hit->damage = cast->damage_per_hit;
        hit->interval_ms = cast->interval_ms;
        if (scene->on_hit) {
            scene->on_hit(scene, cast->cast_index, hit, scene->on_hit_userdata);
        }
    } else {
        cast->log_overflow = true;
        scene->log_overflow = true;
    }

    if (cast->hit_budget >= 0 && cast->hits >= cast->hit_budget) {
        EndCast(cast, false);
    }
}

bool ChannelScene_ProcessEvent(ChannelScene *scene, const SDL_Event *event)
{
    ChannelCast *cast;
    Uint32 cast_id;

    if (!scene || !scene->initialized || !event || event->type != scene->event_type) {
        return false;
    }

    cast = (ChannelCast *)event->user.data1;
    cast_id = (Uint32)(uintptr_t)event->user.data2;

    if (!cast || cast->scene != scene) {
        /* A notification from a different scene (or an already torn down one). */
        return true;
    }
    if (cast->cast_id != cast_id) {
        /* The slot now belongs to another cast; this tick is stale. */
        scene->dropped_stale++;
        return true;
    }
    if (!scene->casters[cast->caster_index].in_scene) {
        scene->dropped_absent++;
        return true;
    }
    if (!cast->active || scene->active_cast[cast->caster_index] != cast->cast_index) {
        scene->dropped_stale++;
        return true;
    }

    SettleHit(scene, cast);
    return true;
}

static int DrainSceneEvents(ChannelScene *scene, SDL_Event *events, int max_events)
{
    return SDL_PeepEvents(events, max_events, SDL_GETEVENT, scene->event_type, scene->event_type);
}

static void DrainAll(ChannelScene *scene)
{
    SDL_Event events[8];
    int count;

    do {
        int i;
        count = DrainSceneEvents(scene, events, (int)SDL_arraysize(events));
        for (i = 0; i < count; ++i) {
            ChannelScene_ProcessEvent(scene, &events[i]);
        }
    } while (count == (int)SDL_arraysize(events));
}

bool ChannelScene_RunUntilHits(ChannelScene *scene, int caster_index, int target_hits, Uint32 timeout_ms)
{
    int cast_index;
    Uint64 deadline;

    if (!scene || !scene->initialized || caster_index < 0 || caster_index >= scene->num_casters) {
        return false;
    }
    if (target_hits < 0) {
        return false;
    }

    cast_index = scene->active_cast[caster_index];
    if (cast_index < 0) {
        /* The cast may already have settled its last hit while other events
           were being drained, which ends a budgeted cast on that same event. */
        int i, latest = -1;
        for (i = 0; i < scene->num_casts; ++i) {
            if (scene->casts[i].caster_index == caster_index) {
                latest = i;
            }
        }
        if (latest < 0) {
            return false;
        }
        return scene->casts[latest].hits >= target_hits;
    }

    deadline = SDL_GetTicksNS() + SDL_MS_TO_NS(timeout_ms);

    for (;;) {
        const ChannelCast *cast = &scene->casts[cast_index];

        DrainAll(scene);

        /* A budgeted cast ends on the same event that settles its last hit,
           so check the hit count before looking at whether it is still live. */
        if (cast->hits >= target_hits) {
            return true;
        }
        if (!cast->active || scene->active_cast[caster_index] != cast_index) {
            /* The cast was stopped or ended without reaching the count. */
            return false;
        }
        if (SDL_GetTicksNS() >= deadline) {
            return false;
        }
        SDL_Delay(1);
    }
}

void ChannelScene_PumpFor(ChannelScene *scene, Uint32 duration_ms)
{
    Uint64 deadline;

    if (!scene || !scene->initialized) {
        return;
    }

    deadline = SDL_GetTicksNS() + SDL_MS_TO_NS(duration_ms);
    for (;;) {
        DrainAll(scene);
        if (SDL_GetTicksNS() >= deadline) {
            return;
        }
        SDL_Delay(1);
    }
}

bool ChannelScene_QueueTick(ChannelScene *scene, int cast_index)
{
    if (!scene || !scene->initialized || cast_index < 0 || cast_index >= scene->num_casts) {
        return false;
    }
    return PostCastTick(scene->event_type, &scene->casts[cast_index], false);
}

const ChannelCast *ChannelScene_GetCast(const ChannelScene *scene, int cast_index)
{
    if (!scene || !scene->initialized || cast_index < 0 || cast_index >= scene->num_casts) {
        return NULL;
    }
    return &scene->casts[cast_index];
}

int ChannelScene_GetActiveCast(const ChannelScene *scene, int caster_index)
{
    if (!scene || !scene->initialized || caster_index < 0 || caster_index >= scene->num_casters) {
        return -1;
    }
    return scene->active_cast[caster_index];
}
