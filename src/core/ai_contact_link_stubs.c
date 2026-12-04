/*
 * Strong link stubs for the SLIM unit-test targets (`colonize_add_test(... SLIM)`
 * in CMakeLists.txt) that compile ai_diplo.c without ai_contact.c / ai_euro.c.
 * ONLY those targets may list this file.
 *
 * These used to be __attribute__((weak)) definitions inside ai_diplo.c.
 * That was a trap (2026-09-10, audit #15 fallout): in a static-archive link
 * (colonize_core) the linker only pulls an archive member when an UNRESOLVED
 * symbol demands it — a weak definition in ai_diplo.o already satisfies the
 * reference, so ai_contact.o / ai_euro.o were silently never linked into
 * unit_ai_diplo and the "fallbacks" replaced the real functions there.
 * Strong stubs in a file the full targets never compile cannot shadow.
 */
#ifndef COLONIZE_SLIM_TEST
#error "ai_contact_link_stubs.c only in SLIM test targets"
#endif

#include "ai_contact.h"
#include "ai_diplo.h"
#include "ai_euro.h"
#include "sound.h"
#include "turn.h"

/* ai_diplo.c's 153e talk restarts the war tune (281f_04ac); slim targets have
 * no sound driver. */
void sound_set_bgm(int track) {
  (void)track;
}

/* Slim movement targets omit the turn orchestrator and never run rank setup. */
void turn_refresh_euro_rank(ColonizeTurnContext* ctx) {
  if (ctx) ctx->euro_power_rank_ok = false;
}

/* Slim targets have no tribe table. */
const char* ai_contact_tribe_name(int nation_id) {
  (void)nation_id;
  return "";
}

/* Bare clamped delta; the 00f2 escalation tail (mission expel / @INDIANBURN)
 * needs ai_contact's machinery and is absent from the slim targets. */
void ai_contact_alarm_delta_00f2(ColonizeTurnContext* ctx, int nation_id, int euro, int delta) {
  ai_diplo_indian_alarm_delta(ctx->col1, nation_id, euro, delta);
}

void ai_contact_alarm_delta_00f2_w(
  const ColonizeWorld* w, int nation_id, int euro, int delta
) {
  ai_diplo_indian_alarm_delta(w->col1, nation_id, euro, delta);
}

/* MOD_TRIBE_MOOD tally: slim targets never report it. */
void ai_contact_mood_note(int nation_id, int euro, int reason, int delta) {
  (void)nation_id;
  (void)euro;
  (void)reason;
  (void)delta;
}

/* Never war-worthy without ai_euro.c. */
int ai_euro_10ec_war_worthy(const ColonizeTurnContext* ctx, int a, int b) {
  (void)ctx;
  (void)a;
  (void)b;
  return 0;
}

/* Slim targets run no improved AI. */
bool ai_euro_improved(const ColonizeTurnContext* ctx, int nation_id) {
  (void)ctx;
  (void)nation_id;
  return false;
}

/* Slim targets run no improved AI, so no boycott weighs on Fugger (#1983). */
long ai_euro_improved_boycott_burden(const ColonizeTurnContext* ctx, int nation) {
  (void)ctx;
  (void)nation;
  return 0;
}

/* The wagon errand latch lives in ai_euro.c; slim targets have no wagon AI. */
unsigned char ai_euro_wagon_errand_get(int unit_id) {
  (void)unit_id;
  return 0;
}

/*
 * FUN_15eb_2ea0 needs the 28c8 scorer in ai_euro.c, which the slim targets do
 * not compile. Fall back to DOS's own no-plot outcome (Carpenter) so an
 * admitted colonist is still never left idle (port_bugs.md #6/#562).
 */
void ai_euro_28c8_auto_assign_plots(ColonizeTurnContext* ctx, int colony_id, int colonist_slot) {
  ColonizeColony* col = ctx ? colonies_get_mut(ctx->colonies, colony_id) : NULL;
  if (!col) {
    return;
  }
  for (int i = 0; i < col->colonist_count; ++i) {
    const ColonizeColonist* c = &col->colonists[i];
    if ((colonist_slot < 0 || i == colonist_slot) && c->active && c->field_job < 0 &&
        c->building_type < 0) {
      colonies_assign_carpenter_fallback(ctx->colonies, colony_id, i);
    }
  }
}
