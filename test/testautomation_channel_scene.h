/*
  Copyright (C) 1997-2026 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/

#ifndef TESTCHANNEL_SCENE_H
#define TESTCHANNEL_SCENE_H

/*
  A small scene used by testautomation_channel.c.

  The scene expresses the game rules for a "channeled" ability: a caster keeps
  the channel running while SDL timer notifications arrive, the main loop
  settles each notification as one hit, and the hits of a cast only ever belong
  to the caster and the cast that produced them.

  Timer callbacks never settle damage themselves. They only post a user event
  that carries the cast record and its cast id; ChannelScene_ProcessEvent()
  settles the hit when the main loop consumes that event. A notification whose
  cast id no longer matches the caster's current cast, or whose caster has left
  the scene, is discarded, which is what makes a re-cast start again at its own
  first hit.
*/

#include <SDL3/SDL.h>

#define CHANNEL_MAX_CASTERS 4
#define CHANNEL_MAX_CASTS   256
#define CHANNEL_MAX_HITS    256

/* Pass this as hit_budget for a cast that keeps going until it is stopped. */
#define CHANNEL_UNLIMITED_HITS -1

typedef struct ChannelScene ChannelScene;

typedef struct ChannelHit
{
    int caster_index;
    int cast_index;
    Uint32 cast_id;     /* identifies one specific cast; never reused */
    int ordinal;        /* 1-based hit number within that cast */
    int damage;
    Uint32 interval_ms;
} ChannelHit;

typedef struct ChannelCast
{
    ChannelScene *scene;
    int cast_index;
    int caster_index;
    Uint32 cast_id;
    Uint32 interval_ms;
    int damage_per_hit;
    int hit_budget;     /* CHANNEL_UNLIMITED_HITS, or the number of hits to settle */
    int hits;
    int damage_total;
    bool active;
    bool ended_by_leave;
    bool log_overflow;
    SDL_TimerID timer;
} ChannelCast;

typedef struct ChannelCaster
{
    const char *name;
    bool in_scene;
} ChannelCaster;

typedef void (*ChannelOnHitCallback)(ChannelScene *scene, int cast_index, const ChannelHit *hit, void *userdata);

struct ChannelScene
{
    bool initialized;
    Uint32 event_type;
    ChannelCaster casters[CHANNEL_MAX_CASTERS];
    int num_casters;
    ChannelCast casts[CHANNEL_MAX_CASTS];
    int num_casts;
    int active_cast[CHANNEL_MAX_CASTERS];   /* cast index, or -1 */
    ChannelHit hits[CHANNEL_MAX_HITS];
    int num_hits;
    int dropped_stale;      /* notification no longer matches the current cast */
    int dropped_absent;     /* notification for a caster that left the scene */
    bool log_overflow;      /* the hit log ran out of room; the test must notice */
    SDL_AtomicInt timer_notifications;
    ChannelOnHitCallback on_hit;
    void *on_hit_userdata;
};

/*
  The scene must live in storage that is zero-initialized before its first use
  (a static or file-scope variable is fine).

  Prepare the scene and put every caster into it. Safe to call on a zeroed
  scene, and safe to call again between test runs: running casts are stopped,
  the hit log is cleared, but earlier cast records stay valid so that a timer
  notification still in flight remains readable.
*/
extern bool ChannelScene_Init(ChannelScene *scene, const char *const caster_names[], int num_casters);

/* Remove any timers the scene still owns. The scene memory itself is not freed. */
extern void ChannelScene_Shutdown(ChannelScene *scene);

/*
  Start a new cast for a caster. Returns the cast index, or -1 on failure.
  Returns -1 if the caster is already channeling, so a re-cast has to stop the
  previous cast explicitly.
*/
extern int ChannelScene_StartCast(ChannelScene *scene, int caster_index, Uint32 interval_ms, int damage_per_hit, int hit_budget);

/* Stop the caster's current cast. Returns false if the caster is not channeling. */
extern bool ChannelScene_StopCast(ChannelScene *scene, int caster_index);

/* End the caster's cast and take the caster out of the scene. */
extern bool ChannelScene_LeaveScene(ChannelScene *scene, int caster_index);

/*
  Settle one SDL event if it is a channel notification for this scene.
  Returns true if the event belonged to this scene (whether or not it settled
  a hit), false for unrelated events.
*/
extern bool ChannelScene_ProcessEvent(ChannelScene *scene, const SDL_Event *event);

/*
  Consume events until the caster's current cast has settled at least
  target_hits hits, or timeout_ms elapses. Returns true if the target was
  reached. This only waits as long as it takes for the notifications to
  arrive; it does not depend on the notifications landing at an exact time.
*/
extern bool ChannelScene_RunUntilHits(ChannelScene *scene, int caster_index, int target_hits, Uint32 timeout_ms);

/* Consume events that arrive during duration_ms. Used to drain late ticks. */
extern void ChannelScene_PumpFor(ChannelScene *scene, Uint32 duration_ms);

/*
  Post one notification for a cast record, using the same event envelope as the
  timer callback. This lets a test deterministically stand in for a timer tick
  that was already in flight when a cast stopped or a caster left.
*/
extern bool ChannelScene_QueueTick(ChannelScene *scene, int cast_index);

extern const ChannelCast *ChannelScene_GetCast(const ChannelScene *scene, int cast_index);

/* The caster's current cast index, or -1 if the caster is not channeling. */
extern int ChannelScene_GetActiveCast(const ChannelScene *scene, int caster_index);

#endif /* TESTCHANNEL_SCENE_H */
