/*
  Copyright (C) 1997-2026 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/

/*
  Integration tests for the channeled-ability path: SDL timer notifications are
  posted as user events, and the game loop settles one hit per notification it
  consumes. The tests check the hit sequence and the damage attribution, not
  just how many callbacks fired.
*/

#include <SDL3/SDL.h>
#include <SDL3/SDL_test.h>

#include "testautomation_suites.h"
#include "testautomation_channel_scene.h"

#ifndef SDL_PLATFORM_EMSCRIPTEN

enum
{
    CASTER_A,
    CASTER_B,
    CASTER_C
};

#define TEST_INTERVAL_MS  10
#define TEST_TIMEOUT_MS   5000

/* The scene outlives every run of the suite on purpose (see the scene header). */
static ChannelScene channel_scene;

static const char *caster_name_list[] = { "Aurora", "Bramble", "Cinder" };

static bool ResetScene(int num_casters)
{
    if (!ChannelScene_Init(&channel_scene, caster_name_list, num_casters)) {
        SDLTest_AssertCheck(false, "ChannelScene_Init(%d casters): %s", num_casters, SDL_GetError());
        return false;
    }

    /* Leftover notifications from a previous test are not flushed: the scene
       must reject them because their casts are no longer current. */
    channel_scene.dropped_stale = 0;
    channel_scene.dropped_absent = 0;
    return true;
}

static int CollectHits(int cast_index, ChannelHit *out, int max_hits)
{
    int i, count = 0;

    for (i = 0; i < channel_scene.num_hits; ++i) {
        if (channel_scene.hits[i].cast_index == cast_index) {
            if (count < max_hits) {
                out[count] = channel_scene.hits[i];
            }
            count++;
        }
    }
    return count;
}

/* Verify that the hits recorded for one cast are a contiguous 1..N sequence
   that all carries the cast's identity and damage. */
static void CheckCastHitSequence(int cast_index, int expected_hits, int damage_per_hit)
{
    const ChannelCast *cast = ChannelScene_GetCast(&channel_scene, cast_index);
    ChannelHit hits[CHANNEL_MAX_HITS];
    int count;
    int i;

    if (!cast) {
        SDLTest_AssertCheck(false, "Cast %d should exist", cast_index);
        return;
    }

    count = CollectHits(cast_index, hits, CHANNEL_MAX_HITS);
    SDLTest_AssertCheck(count == expected_hits,
                        "Cast %d should have %d recorded hits, got %d", cast_index, expected_hits, count);
    SDLTest_AssertCheck(cast->hits == expected_hits,
                        "Cast %d should have settled %d hits, got %d", cast_index, expected_hits, cast->hits);
    SDLTest_AssertCheck(cast->damage_total == expected_hits * damage_per_hit,
                        "Cast %d should have %d total damage, got %d", cast_index,
                        expected_hits * damage_per_hit, cast->damage_total);

    for (i = 0; i < count; ++i) {
        const ChannelHit *hit = &hits[i];
        SDLTest_AssertCheck(hit->ordinal == i + 1,
                            "Cast %d hit %d: ordinal should be %d, got %d", cast_index, i, i + 1, hit->ordinal);
        SDLTest_AssertCheck(hit->caster_index == cast->caster_index,
                            "Cast %d hit %d: should belong to caster %d, got %d", cast_index, i,
                            cast->caster_index, hit->caster_index);
        SDLTest_AssertCheck(hit->cast_id == cast->cast_id,
                            "Cast %d hit %d: cast id should be %" SDL_PRIu32 ", got %" SDL_PRIu32,
                            cast_index, i, cast->cast_id, hit->cast_id);
        SDLTest_AssertCheck(hit->damage == damage_per_hit,
                            "Cast %d hit %d: damage should be %d, got %d", cast_index, i, damage_per_hit, hit->damage);
    }
}

/* A single cast settles exactly its own hits, through real timer notifications
   consumed from the event queue, and stops at its budget. */
static int SDLCALL channel_singleCastSettlesOwnHits(void *arg)
{
    const int budget = 4;
    const int damage = 7;
    const ChannelCast *cast;
    int cast_index;
    int first_hits;
    int i;

    if (!ResetScene(1)) {
        return TEST_ABORTED;
    }

    cast_index = ChannelScene_StartCast(&channel_scene, CASTER_A, TEST_INTERVAL_MS, damage, budget);
    SDLTest_AssertCheck(cast_index >= 0, "Starting the cast should succeed");
    if (cast_index < 0) {
        return TEST_ABORTED;
    }

    SDLTest_AssertCheck(ChannelScene_RunUntilHits(&channel_scene, CASTER_A, budget, TEST_TIMEOUT_MS),
                        "The cast should settle %d hits before the timeout", budget);

    cast = ChannelScene_GetCast(&channel_scene, cast_index);
    SDLTest_AssertCheck(cast->active == false, "A budgeted cast should have ended when its last hit settled");
    SDLTest_AssertCheck(cast->ended_by_leave == false, "A budgeted cast is not ended by leaving the scene");

    /* The notifications really came from the timer thread; the test must not
       be passing on hand-queued events alone. */
    SDLTest_AssertCheck(SDL_GetAtomicInt(&channel_scene.timer_notifications) > 0,
                        "The cast should have received real timer notifications, got %d",
                        SDL_GetAtomicInt(&channel_scene.timer_notifications));

    first_hits = cast->hits;
    ChannelScene_PumpFor(&channel_scene, TEST_INTERVAL_MS * 3);
    cast = ChannelScene_GetCast(&channel_scene, cast_index);
    SDLTest_AssertCheck(cast->hits == first_hits,
                        "A late notification must not add hits after the cast ended (%d vs %d)",
                        first_hits, cast->hits);

    CheckCastHitSequence(cast_index, budget, damage);

    /* Verify the full log, not just this cast: every recorded hit is accounted
       for by a caster that is still in the scene and a cast id that matches a
       record with the same identity. */
    for (i = 0; i < channel_scene.num_hits; ++i) {
        const ChannelHit *hit = &channel_scene.hits[i];
        const ChannelCast *owner = ChannelScene_GetCast(&channel_scene, hit->cast_index);

        SDLTest_AssertCheck(owner != NULL, "Hit %d should reference a cast", i);
        if (owner) {
            SDLTest_AssertCheck(hit->cast_id == owner->cast_id && hit->caster_index == owner->caster_index,
                                "Hit %d should be credited to cast %d of caster %d", i,
                                hit->cast_index, hit->caster_index);
        }
    }

    return TEST_COMPLETED;
}

/* A notification that was already in flight when a cast stopped is rejected,
   and it cannot be credited to the next cast of the same caster. */
static int SDLCALL channel_staleTickIsRejected(void *arg)
{
    const int damage_a = 5;
    const int damage_b = 3;
    const ChannelCast *cast_a;
    const ChannelCast *cast_b;
    ChannelHit first_b;
    int cast_a_index, cast_b_index;
    int hits_at_stop;
    int stale_before;

    if (!ResetScene(1)) {
        return TEST_ABORTED;
    }

    cast_a_index = ChannelScene_StartCast(&channel_scene, CASTER_A, TEST_INTERVAL_MS, damage_a, CHANNEL_UNLIMITED_HITS);
    SDLTest_AssertCheck(cast_a_index >= 0, "Starting the first cast should succeed");
    if (cast_a_index < 0) {
        return TEST_ABORTED;
    }

    SDLTest_AssertCheck(ChannelScene_RunUntilHits(&channel_scene, CASTER_A, 2, TEST_TIMEOUT_MS),
                        "The first cast should settle at least two hits");
    SDLTest_AssertCheck(ChannelScene_StopCast(&channel_scene, CASTER_A), "Stopping the first cast should succeed");

    cast_a = ChannelScene_GetCast(&channel_scene, cast_a_index);
    hits_at_stop = cast_a->hits;
    SDLTest_AssertCheck(cast_a->active == false, "A stopped cast should be inactive");
    SDLTest_AssertCheck(ChannelScene_GetActiveCast(&channel_scene, CASTER_A) < 0,
                        "A stopped caster should have no active cast");

    /* Simulate the timer tick that was already in flight. */
    stale_before = channel_scene.dropped_stale;
    SDLTest_AssertCheck(ChannelScene_QueueTick(&channel_scene, cast_a_index),
                        "Queueing the in-flight tick should succeed");
    ChannelScene_PumpFor(&channel_scene, TEST_INTERVAL_MS * 2);

    cast_a = ChannelScene_GetCast(&channel_scene, cast_a_index);
    SDLTest_AssertCheck(channel_scene.dropped_stale >= stale_before + 1,
                        "The in-flight tick should be rejected as stale (%d before, %d now)",
                        stale_before, channel_scene.dropped_stale);
    SDLTest_AssertCheck(cast_a->hits == hits_at_stop,
                        "The stopped cast must keep %d hits, got %d", hits_at_stop, cast_a->hits);
    SDLTest_AssertCheck(cast_a->damage_total == hits_at_stop * damage_a,
                        "The stopped cast must keep %d damage, got %d", hits_at_stop * damage_a, cast_a->damage_total);

    /* The re-cast starts its own sequence, not where the old cast stopped. */
    cast_b_index = ChannelScene_StartCast(&channel_scene, CASTER_A, TEST_INTERVAL_MS, damage_b, CHANNEL_UNLIMITED_HITS);
    SDLTest_AssertCheck(cast_b_index >= 0, "Starting the second cast should succeed");
    if (cast_b_index < 0) {
        return TEST_ABORTED;
    }
    SDLTest_AssertCheck(ChannelScene_RunUntilHits(&channel_scene, CASTER_A, 1, TEST_TIMEOUT_MS),
                        "The second cast should settle a hit");

    cast_b = ChannelScene_GetCast(&channel_scene, cast_b_index);
    SDLTest_AssertCheck(cast_b->cast_id != cast_a->cast_id,
                        "The second cast should have a different cast id");
    SDLTest_AssertCheck(cast_b->hits >= 1, "The second cast should have at least one hit, got %d", cast_b->hits);
    SDLTest_AssertCheck(cast_b->damage_total == cast_b->hits * damage_b,
                        "The second cast's damage should be its own hits times %d, got %d",
                        damage_b, cast_b->damage_total);

    SDLTest_AssertCheck(CollectHits(cast_b_index, &first_b, 1) >= 1,
                        "The second cast's first hit should be recorded");
    SDLTest_AssertCheck(first_b.ordinal == 1,
                        "The second cast's first hit should be ordinal 1, got %d", first_b.ordinal);

    SDLTest_AssertCheck(cast_a->hits == hits_at_stop && cast_a->damage_total == hits_at_stop * damage_a,
                        "The second cast must not change the first cast's hits or damage");

    return TEST_COMPLETED;
}

/* Stopping and re-casting repeatedly always restarts the hit sequence at 1,
   while each cast keeps its own damage total. */
static int SDLCALL channel_recancelRestartsSequence(void *arg)
{
    const int damage = 2;
    ChannelHit hits_a[CHANNEL_MAX_HITS];
    ChannelHit hits_b[CHANNEL_MAX_HITS];
    int cast_a_index, cast_b_index;
    int count_a, count_b;
    int i;

    if (!ResetScene(1)) {
        return TEST_ABORTED;
    }

    cast_a_index = ChannelScene_StartCast(&channel_scene, CASTER_A, TEST_INTERVAL_MS, damage, CHANNEL_UNLIMITED_HITS);
    SDLTest_AssertCheck(cast_a_index >= 0, "Starting the first cast should succeed");
    if (cast_a_index < 0) {
        return TEST_ABORTED;
    }
    SDLTest_AssertCheck(ChannelScene_RunUntilHits(&channel_scene, CASTER_A, 3, TEST_TIMEOUT_MS),
                        "The first cast should settle at least three hits");
    SDLTest_AssertCheck(ChannelScene_StopCast(&channel_scene, CASTER_A), "Stopping the first cast should succeed");

    cast_b_index = ChannelScene_StartCast(&channel_scene, CASTER_A, TEST_INTERVAL_MS, damage, CHANNEL_UNLIMITED_HITS);
    SDLTest_AssertCheck(cast_b_index >= 0, "Starting the second cast should succeed");
    if (cast_b_index < 0) {
        return TEST_ABORTED;
    }
    SDLTest_AssertCheck(ChannelScene_RunUntilHits(&channel_scene, CASTER_A, 3, TEST_TIMEOUT_MS),
                        "The second cast should settle at least three hits");

    count_a = CollectHits(cast_a_index, hits_a, CHANNEL_MAX_HITS);
    count_b = CollectHits(cast_b_index, hits_b, CHANNEL_MAX_HITS);
    SDLTest_AssertCheck(count_a >= 3, "The first cast should have at least three recorded hits, got %d", count_a);
    SDLTest_AssertCheck(count_b >= 3, "The second cast should have at least three recorded hits, got %d", count_b);

    for (i = 0; i < count_a; ++i) {
        SDLTest_AssertCheck(hits_a[i].ordinal == i + 1,
                            "First cast hit %d: ordinal should be %d, got %d", i, i + 1, hits_a[i].ordinal);
        SDLTest_AssertCheck(hits_a[i].damage == damage,
                            "First cast hit %d: damage should be %d, got %d", i, damage, hits_a[i].damage);
    }
    for (i = 0; i < count_b; ++i) {
        SDLTest_AssertCheck(hits_b[i].ordinal == i + 1,
                            "Second cast hit %d: ordinal should restart at %d, got %d", i, i + 1, hits_b[i].ordinal);
        SDLTest_AssertCheck(hits_b[i].damage == damage,
                            "Second cast hit %d: damage should be %d, got %d", i, damage, hits_b[i].damage);
    }

    SDLTest_AssertCheck(hits_b[0].caster_index == CASTER_A,
                        "The re-cast should belong to the caster, got %d", hits_b[0].caster_index);
    SDLTest_AssertCheck(hits_b[0].cast_id != hits_a[0].cast_id,
                        "The re-cast should have its own cast id");

    return TEST_COMPLETED;
}

/* Two casters channeling at the same time keep their own hit interleaving and
   damage totals. */
static int SDLCALL channel_interleavedCastersKeepAttribution(void *arg)
{
    const int budget_a = 6;
    const int budget_b = 6;
    const int damage_a = 1;
    const int damage_b = 10;
    int cast_a_index, cast_b_index;
    const ChannelCast *cast_a;
    const ChannelCast *cast_b;

    if (!ResetScene(2)) {
        return TEST_ABORTED;
    }

    cast_a_index = ChannelScene_StartCast(&channel_scene, CASTER_A, TEST_INTERVAL_MS, damage_a, budget_a);
    cast_b_index = ChannelScene_StartCast(&channel_scene, CASTER_B, TEST_INTERVAL_MS + 3, damage_b, budget_b);
    SDLTest_AssertCheck(cast_a_index >= 0 && cast_b_index >= 0,
                        "Both casters should start channeling (got %d and %d)", cast_a_index, cast_b_index);
    if (cast_a_index < 0 || cast_b_index < 0) {
        return TEST_ABORTED;
    }

    SDLTest_AssertCheck(ChannelScene_RunUntilHits(&channel_scene, CASTER_A, budget_a, TEST_TIMEOUT_MS),
                        "Caster A should settle %d hits", budget_a);
    SDLTest_AssertCheck(ChannelScene_RunUntilHits(&channel_scene, CASTER_B, budget_b, TEST_TIMEOUT_MS),
                        "Caster B should settle %d hits", budget_b);

    cast_a = ChannelScene_GetCast(&channel_scene, cast_a_index);
    cast_b = ChannelScene_GetCast(&channel_scene, cast_b_index);

    SDLTest_AssertCheck(cast_a->active == false && cast_b->active == false,
                        "Both budgeted casts should have ended");

    CheckCastHitSequence(cast_a_index, budget_a, damage_a);
    CheckCastHitSequence(cast_b_index, budget_b, damage_b);

    SDLTest_AssertCheck(cast_a->damage_total == budget_a * damage_a,
                        "Caster A's collected damage should be %d, got %d", budget_a * damage_a, cast_a->damage_total);
    SDLTest_AssertCheck(cast_b->damage_total == budget_b * damage_b,
                        "Caster B's collected damage should be %d, got %d", budget_b * damage_b, cast_b->damage_total);
    SDLTest_AssertCheck(cast_a->cast_id != cast_b->cast_id,
                        "The two simultaneous casts should have distinct ids");

    /* The two casts' hits may interleave in the log, but no hit may be
       credited to the other caster. */
    {
        int i;
        for (i = 0; i < channel_scene.num_hits; ++i) {
            const ChannelHit *hit = &channel_scene.hits[i];
            if (hit->cast_index == cast_a_index) {
                SDLTest_AssertCheck(hit->caster_index == CASTER_A && hit->damage == damage_a,
                                    "Hit %d belongs to A: wrong owner or damage", i);
            } else if (hit->cast_index == cast_b_index) {
                SDLTest_AssertCheck(hit->caster_index == CASTER_B && hit->damage == damage_b,
                                    "Hit %d belongs to B: wrong owner or damage", i);
            }
        }
    }

    return TEST_COMPLETED;
}

/* One caster leaving the scene ends only that character's cast; the other
   caster keeps channeling on its own rhythm and keeps collecting damage. */
static int SDLCALL channel_leaveSceneEndsOnlyThatCast(void *arg)
{
    const int damage_a = 4;
    const int damage_b = 2;
    const int budget_b = 5;
    int cast_a_index, cast_b_index;
    const ChannelCast *cast_a;
    const ChannelCast *cast_b;
    int hits_a_at_leave;
    int hits_a_after;

    if (!ResetScene(2)) {
        return TEST_ABORTED;
    }

    cast_a_index = ChannelScene_StartCast(&channel_scene, CASTER_A, TEST_INTERVAL_MS, damage_a, CHANNEL_UNLIMITED_HITS);
    cast_b_index = ChannelScene_StartCast(&channel_scene, CASTER_B, TEST_INTERVAL_MS, damage_b, budget_b);
    SDLTest_AssertCheck(cast_a_index >= 0 && cast_b_index >= 0, "Both casters should start channeling");
    if (cast_a_index < 0 || cast_b_index < 0) {
        return TEST_ABORTED;
    }

    SDLTest_AssertCheck(ChannelScene_RunUntilHits(&channel_scene, CASTER_A, 2, TEST_TIMEOUT_MS),
                        "Caster A should settle at least two hits");
    SDLTest_AssertCheck(ChannelScene_RunUntilHits(&channel_scene, CASTER_B, 2, TEST_TIMEOUT_MS),
                        "Caster B should settle at least two hits");

    /* Put a notification into the queue, then remove the caster: consuming it
       afterwards must not settle a hit for a character that left. */
    SDLTest_AssertCheck(ChannelScene_QueueTick(&channel_scene, cast_a_index),
                        "Queueing caster A's in-flight tick should succeed");
    SDLTest_AssertCheck(ChannelScene_LeaveScene(&channel_scene, CASTER_A), "Caster A should leave the scene");

    cast_a = ChannelScene_GetCast(&channel_scene, cast_a_index);
    hits_a_at_leave = cast_a->hits;
    SDLTest_AssertCheck(cast_a->active == false, "Leaving the scene should end caster A's cast");
    SDLTest_AssertCheck(cast_a->ended_by_leave == true, "Caster A's cast should record that it ended by leaving");
    SDLTest_AssertCheck(ChannelScene_GetActiveCast(&channel_scene, CASTER_A) < 0,
                        "Caster A should have no active cast after leaving");

    ChannelScene_PumpFor(&channel_scene, TEST_INTERVAL_MS * 2);
    cast_a = ChannelScene_GetCast(&channel_scene, cast_a_index);
    hits_a_after = cast_a->hits;
    SDLTest_AssertCheck(hits_a_after == hits_a_at_leave,
                        "Caster A must settle no more hits after leaving (%d vs %d)",
                        hits_a_at_leave, hits_a_after);
    SDLTest_AssertCheck(channel_scene.dropped_absent >= 1,
                        "The in-flight tick should be dropped for an absent caster");
    SDLTest_AssertCheck(cast_a->damage_total == hits_a_at_leave * damage_a,
                        "Caster A's damage should stay %d, got %d",
                        hits_a_at_leave * damage_a, cast_a->damage_total);

    SDLTest_AssertCheck(ChannelScene_RunUntilHits(&channel_scene, CASTER_B, budget_b, TEST_TIMEOUT_MS),
                        "Caster B should settle its full %d hits after A left", budget_b);
    cast_b = ChannelScene_GetCast(&channel_scene, cast_b_index);
    SDLTest_AssertCheck(cast_b->hits == budget_b,
                        "Caster B should have %d hits, got %d", budget_b, cast_b->hits);
    SDLTest_AssertCheck(cast_b->damage_total == budget_b * damage_b,
                        "Caster B's damage should be %d, got %d", budget_b * damage_b, cast_b->damage_total);
    SDLTest_AssertCheck(SDL_GetAtomicInt(&channel_scene.timer_notifications) > 0,
                        "The remaining caster should still be driven by real timer notifications");

    CheckCastHitSequence(cast_b_index, budget_b, damage_b);

    /* Caster A's hit log is untouched by everything that happened after the leave. */
    {
        ChannelHit hits_a[CHANNEL_MAX_HITS];
        int count_a = CollectHits(cast_a_index, hits_a, CHANNEL_MAX_HITS);
        int i;
        SDLTest_AssertCheck(count_a == hits_a_at_leave,
                            "Caster A should have %d recorded hits, got %d", hits_a_at_leave, count_a);
        for (i = 0; i < count_a; ++i) {
            SDLTest_AssertCheck(hits_a[i].damage == damage_a && hits_a[i].ordinal == i + 1,
                                "Caster A hit %d should keep its sequence and damage", i);
        }
    }

    return TEST_COMPLETED;
}

/* A caster in mid-channel cannot be re-entered by a second overlapping cast,
   and a scene restart never reuses a cast id or lets an old tick count. */
static int SDLCALL channel_reentryAndRestartStayIsolated(void *arg)
{
    const int damage = 1;
    const int first_budget = 2;
    int first_index;
    int restart_index;
    int hits_before_attempt;
    int hits_before_restart;
    const ChannelCast *first;
    ChannelHit hits[CHANNEL_MAX_HITS];
    int count;

    if (!ResetScene(1)) {
        return TEST_ABORTED;
    }

    first_index = ChannelScene_StartCast(&channel_scene, CASTER_A, TEST_INTERVAL_MS, damage, CHANNEL_UNLIMITED_HITS);
    SDLTest_AssertCheck(first_index >= 0, "Starting the cast should succeed");
    if (first_index < 0) {
        return TEST_ABORTED;
    }
    SDLTest_AssertCheck(ChannelScene_RunUntilHits(&channel_scene, CASTER_A, first_budget, TEST_TIMEOUT_MS),
                        "The cast should settle its first %d hits", first_budget);

    first = ChannelScene_GetCast(&channel_scene, first_index);
    hits_before_attempt = first->hits;
    SDLTest_AssertCheck(first->active == true, "The cast should still be running");

    /* Overlapping the same caster's channel must be refused, and the running
       cast must keep its own sequence. */
    SDLTest_AssertCheck(ChannelScene_StartCast(&channel_scene, CASTER_A, TEST_INTERVAL_MS, damage, CHANNEL_UNLIMITED_HITS) < 0,
                        "Starting a second cast while the first is channeling should fail");
    SDLTest_AssertCheck(ChannelScene_GetActiveCast(&channel_scene, CASTER_A) == first_index,
                        "The refused start must leave the running cast in place");
    SDLTest_AssertCheck(ChannelScene_RunUntilHits(&channel_scene, CASTER_A, hits_before_attempt + 1, TEST_TIMEOUT_MS),
                        "The running cast should keep settling hits after the refused re-entry");
    first = ChannelScene_GetCast(&channel_scene, first_index);
    SDLTest_AssertCheck(first->hits >= hits_before_attempt + 1,
                        "The running cast should have kept its sequence (expected at least %d, got %d)",
                        hits_before_attempt + 1, first->hits);
    count = CollectHits(first_index, hits, CHANNEL_MAX_HITS);
    {
        int i;
        for (i = 0; i < count; ++i) {
            SDLTest_AssertCheck(hits[i].ordinal == i + 1,
                                "Running cast hit %d should keep ordinal %d, got %d", i, i + 1, hits[i].ordinal);
        }
    }

    /* A tick that is in flight when the scene is torn down and rebuilt must not
       gain a hit for the old cast, and the rebuild must not reuse the id. */
    SDLTest_AssertCheck(ChannelScene_QueueTick(&channel_scene, first_index),
                        "Queueing the last tick of the old scene should succeed");
    first = ChannelScene_GetCast(&channel_scene, first_index);
    hits_before_restart = first->hits;
    SDLTest_AssertCheck(ResetScene(1), "Re-initializing the scene should succeed");

    SDLTest_AssertCheck(ChannelScene_ProcessEvent(&channel_scene, &(SDL_Event){ 0 }) == false,
                        "An unrelated event should not belong to the channel scene");

    ChannelScene_PumpFor(&channel_scene, TEST_INTERVAL_MS);
    first = ChannelScene_GetCast(&channel_scene, first_index);
    SDLTest_AssertCheck(first->hits == hits_before_restart,
                        "The in-flight tick from the old scene must not add a hit (%d vs %d)",
                        hits_before_restart, first->hits);
    SDLTest_AssertCheck(channel_scene.dropped_stale >= 1,
                        "The tick from before the restart should be rejected as stale");

    restart_index = ChannelScene_StartCast(&channel_scene, CASTER_A, TEST_INTERVAL_MS, damage, CHANNEL_UNLIMITED_HITS);
    SDLTest_AssertCheck(restart_index >= 0, "Starting the cast in the rebuilt scene should succeed");
    if (restart_index < 0) {
        return TEST_ABORTED;
    }
    {
        const ChannelCast *restart = ChannelScene_GetCast(&channel_scene, restart_index);
        SDLTest_AssertCheck(restart->cast_id != first->cast_id,
                            "The rebuilt scene must not reuse the old cast id");
        SDLTest_AssertCheck(ChannelScene_RunUntilHits(&channel_scene, CASTER_A, 2, TEST_TIMEOUT_MS),
                            "The new cast should settle two hits");
        CheckCastHitSequence(restart_index, 2, damage);
    }

    return TEST_COMPLETED;
}

static void SDLCALL channelSetUp(void **arg)
{
}

static void SDLCALL channelTearDown(void *arg)
{
    ChannelScene_Shutdown(&channel_scene);
    SDL_FlushEvents(channel_scene.event_type, channel_scene.event_type);
}

static const SDLTest_TestCaseReference channelTest1 = {
    channel_singleCastSettlesOwnHits, "channel_singleCastSettlesOwnHits",
    "A channeled cast settles its own hits from real timer notifications", TEST_ENABLED
};

static const SDLTest_TestCaseReference channelTest2 = {
    channel_staleTickIsRejected, "channel_staleTickIsRejected",
    "An in-flight notification from a stopped cast is rejected", TEST_ENABLED
};

static const SDLTest_TestCaseReference channelTest3 = {
    channel_recancelRestartsSequence, "channel_recancelRestartsSequence",
    "Re-casting restarts the hit sequence at the first hit", TEST_ENABLED
};

static const SDLTest_TestCaseReference channelTest4 = {
    channel_interleavedCastersKeepAttribution, "channel_interleavedCastersKeepAttribution",
    "Concurrent casters keep their own hit sequence and damage", TEST_ENABLED
};

static const SDLTest_TestCaseReference channelTest5 = {
    channel_leaveSceneEndsOnlyThatCast, "channel_leaveSceneEndsOnlyThatCast",
    "Leaving the scene ends only that caster's cast", TEST_ENABLED
};

static const SDLTest_TestCaseReference channelTest6 = {
    channel_reentryAndRestartStayIsolated, "channel_reentryAndRestartStayIsolated",
    "Overlapping re-entry and a scene restart stay isolated", TEST_ENABLED
};

static const SDLTest_TestCaseReference *channelTests[] = {
    &channelTest1, &channelTest2, &channelTest3, &channelTest4, &channelTest5, &channelTest6, NULL
};

SDLTest_TestSuiteReference channelTestSuite = {
    "Channel",
    channelSetUp,
    channelTests,
    channelTearDown
};

#else

static const SDLTest_TestCaseReference *channelTests[] = {
    NULL
};

SDLTest_TestSuiteReference channelTestSuite = {
    "Channel",
    NULL,
    channelTests,
    NULL
};

#endif /* !SDL_PLATFORM_EMSCRIPTEN */
