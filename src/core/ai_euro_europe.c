/*
 * Euro AI — FUN_521d_5d04 Europe planning: gold floors, ship-buy ladder, dock-hire callbacks + hire tail
 *
 * Split out of ai_euro.c (2026-09-23) verbatim; shared symbols are declared
 * in ai_euro_internal.h. See ai_euro.c for the dispatcher entry point.
 *
 * Sections:
 *   FUN_521d_5d04 gold floors, WoI Man-o-War seizure, treasury bump
 *   5d04 planning flag cascade + naval gold floors
 *   5d04 ship-buy proposal and purchase ladder
 *   5d04 dock/market callback surface (s_5d04_ctx binding)
 *   5d04 hire tail (candidates / colony demand / departing ships) + ai_euro_nation_planning
 */

#include "core/internal.h"
#include "core/ai_euro.h"

#include "core/ai.h"
#include "core/ai_contact.h"
#include "core/ai_diplo.h"
#include "core/ai_king.h"
#include "core/ai_goals.h"
#include "core/assets.h"
#include "core/ai_euro_internal.h"
#include "core/colony.h"
#include "core/colony_craft.h"
#include "core/colony_yield.h"
#include "core/colony_production.h"
#include "core/col1_save.h"
#include "core/combat_strength.h"
#include "core/dos_buggy.h"
#include "core/dos_rng.h"
#include "core/europe.h"
#include "core/founding_fathers.h"
#include "core/map.h"
#include "core/popup_msg.h"
#include "core/reports.h"
#include "core/reports_names.h"
#include "core/units.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* DS:0x9796/0x97a8/0x97ae — gold-floor candidates 5d04 uses to clamp a
 * nation's treasury up to a minimum ("catch-up" gold). Values confirmed
 * 2026-08-18 via live DOSBox-X data dump (`D 237D:9790`): 1000/2000/5000.
 * Identity resolved 2026-09-07d: these are the *price cells* of the
 * FUN_521d_5c3c Europe purchase table (DS:0x978d stride 6) — Caravel /
 * Privateer / Frigate — so each floor guarantees the flagged nation can
 * afford exactly the ship its flag buys. */
static uint32_t ai_euro_5d04_ph_gold_floor(int which) {
  const EuropePurchaseOption* opt;
  switch (which) {
    case 0x9796: /* no_ships: Caravel floor (table index 1) */
      opt = europe_purchase_option_at(1);
      return opt ? (uint32_t)opt->gold : 0;
    case 0x97a8: /* privateer threat: Privateer floor (table index 4) */
      opt = europe_purchase_option_at(4);
      return opt ? (uint32_t)opt->gold : 0;
    case 0x97ae: /* frigate threat: Frigate floor (table index 5) */
      opt = europe_purchase_option_at(5);
      return opt ? (uint32_t)opt->gold : 0;
    default: return 0;
  }
}

/* DS:0xa89a/0xa89b/0x9e52/0x9e54 — writer mechanism fully traced and
 * live-confirmed 2026-08-19 (raw viceroy_unpacked.c:78243-78304 +
 * DOSBox-X captures, see census_tally.md phase 3 for the full write-up).
 * NOT a "rival" stat — it's this nation's own **(count, colony-level-sum)
 * of its own colonies currently within 5 tiles of a foreign warship**:
 * `0xa89b`/`0x9e52` = threatened by a **Frigate** specifically (the source
 * code literal-checks `unit+0x3146 == 0x11`, confirmed = Frigate against
 * NAMES.TXT `@UNIT` order); `0xa89a`/`0x9e54` = threatened by any other
 * qualifying armed ship. Per-nation-call-reset (not turn-accumulated)
 * confirmed both by the raw zero-out at the top of `FUN_4962_0018` and
 * live capture.
 *
 * The type-range (`0x0d..0x12`) and the `type==0x11`-vs-else bit split are
 * solid (literal code). The sub-gate (`FUN_2a1f_027e`) that has to pass
 * before any qualifying ship counts at all is now identified by reading
 * the source (not guessed from behavior): it thunks to `FUN_6662_0906`, a
 * **movement/pathfinding cost check** ("is there a short-enough navigable
 * route between ship and colony"), not a diplomacy gate — see
 * census_tally.md for the trace. That retroactively explains three live
 * captures that all fired regardless of diplomatic state (peace, alliance,
 * war all confirmed) — diplomacy was never the variable being tested.
 * Genuinely still open: whether Privateer specifically can pass the
 * pathfinding gate (one confirmed instrumented positive at peace, zero
 * confirmed instrumented negatives — an earlier "excluded" read came from
 * an unverified report and was retracted), and the underlying cost
 * function (`thunk_FUN_2a1f_05f0`)'s own formula.
 *
 * LIVE 2026-09-07: the source detector (the 11×11 ship probe with the
 * FUN_6662_0906 cost 0..5 sub-gate) now runs in
 * ai_euro_refresh_colony_ai_flags, accumulating ai_euro_s_ship_pressure per nation
 * — this crumb reads those tallies. */
static int ai_euro_5d04_ph_naval_threat_crumb_n(int which, int nation_id) {
  if (nation_id < 0 || nation_id > 3) {
    return 0;
  }
  const AiEuroShipPressure* sp = &ai_euro_s_ship_pressure[nation_id];
  switch (which) {
    case 0xa89b: return (int)sp->frigate_colonies;
    case 0xa89a: return (int)sp->other_colonies;
    case 0x9e52: return sp->frigate_pop;
    case 0x9e54: return sp->other_pop;
    default: return 0;
  }
}

/* FUN_281f_09fc(0xd) on a scanned colony — building index 0xd = College
 * (NAMES.TXT @BUILDING file order, cross-checked against index 0x24 =
 * Lumber Mill in euro_unit_act.md). Real since 2026-09-07d — the bVar5
 * consumer (hire tail Veteran Soldier promote) is live. */
static int ai_euro_5d04_colony_has_college(
  const ColonizeTurnContext* ctx, const ColonizeColony* colony
) {
  const int id = colonies_building_row(ctx->colonies, COLONY_BUILDING_COLLEGE);
  return id >= 0 && colony->has_building[id];
}

/* Raw 92412-92423 (WoI arm): destroy the nation's first Man-O-War and
 * `*(int*)0x53de += 1`. Real since 2026-09-07d — type 0x12 = Man-O-War by
 * the confirmed @UNIT ship roster (0x0d..0x12; the old "NEW WORLD wagon"
 * name predates that confirmation), and 0x53de = head.expeditionary_force
 * [2] (man-o-wars): on Declare Independence the crown seizes the AI
 * nation's MoW into the REF pool — the increment is genuine reuse, not a
 * Ghidra misattribution.
 *
 * 2026-09-07g (asm OVL14:005dd9): the scan is NOT map-wide. FUN_281f_07e0
 * is unit_index_on_tile(236+n, 236+n) — the nation's Europe-dock
 * pseudo-tile — so the King seizes only a Man-O-War standing in a European
 * port. The wave MoW (0982) spawns on real map water and is never
 * touchable, which is why DOS can run 5d04 on the crown slot itself
 * during WoI without eating the REF fleet. */
static void ai_euro_5d04_woi_seize_manowar(ColonizeTurnContext* ctx, int nation_id) {
  if (!ctx->units) {
    return;
  }
  /* 07e0 / 02e4 walk the dock chain newest arrival first (lower slot first on
   * an equal stamp, units_tile_chain_next_id's rule) and take the first
   * match, so the newest docked MoW goes, not the lowest slot
   * (port_bugs.md #1623). */
  ColonizeUnit* pick = NULL;
  for (int i = 0; i < units_slot_end(ctx->units); ++i) {
    ColonizeUnit* u = &ctx->units->units[i];
    if (!u->active || u->nation_id != nation_id || !ai_euro_at_europe_dock(nation_id, u->x, u->y)) {
      continue;
    }
    if (ai_euro_20e6_dos_type(ctx->units, u) == 0x12 &&
        (!pick || u->tile_stack_order > pick->tile_stack_order)) {
      pick = u;
    }
  }
  if (pick) {
    (void)units_despawn(ctx->units, pick->id);
    ctx->col1->head.expeditionary_force[2]++;
  }
}

/*
 * Raw decomp 85878-85899 (verbatim control flow): difficulty-scaled
 * per-turn treasury bump. local_12 = colony_counts[n] + (year-1500)/50,
 * zeroed before turn 20, doubled past year 1699; local_2e = difficulty *
 * local_12, scaled *1.5 at difficulty 3, *2 at difficulty 4; gold +=
 * local_2e*4.
 */
static void ai_euro_5d04_treasury_bump(ColonizeTurnContext* ctx, int nation_id) {
  if (!ctx || !ctx->col1 || nation_id < 0 || nation_id >= 4) {
    return;
  }
  const ColonizeCol1Head* head = &ctx->col1->head;
  const int colony_count = ctx->col1->stuff.colony_counts[nation_id];

  int era_colony_score = colony_count + ((int)head->year - 1500) / 50;
  if ((int)head->turn < 20) {
    era_colony_score = 0;
  }
  if ((int)head->year > 0x6a3) { /* 1699 */
    era_colony_score <<= 1;
  }
  int scaled_treasury_bonus = (int)head->difficulty * era_colony_score;
  if (head->difficulty == 3) {
    scaled_treasury_bonus = (scaled_treasury_bonus >> 1) + scaled_treasury_bonus; /* *1.5 */
  } else if (head->difficulty == 4) {
    scaled_treasury_bonus <<= 1; /* *2 */
  }
  /* port_bugs.md #1096: through the one-treasury accessor (record for an AI). */
  europe_nation_gold_add(ctx->europe, ctx->col1, nation_id, (long)scaled_treasury_bonus * 4);
}

static int nat_gold_ge(const ColonizeTurnContext* ctx, int nation_id, uint32_t threshold) {
  return ctx->col1->nation[nation_id].gold >= threshold;
}

/* Raw decomp 85973-86002: raise gold to `floor` if it's currently lower
 * (a per-flag "catch-up" clamp). Real mechanism, inert while
 * `ai_euro_5d04_ph_gold_floor` returns 0. */
static void ai_euro_5d04_apply_gold_floor(ColonizeTurnContext* ctx, int nation_id, uint32_t floor) {
  /* Absolute raise as a delta through the accessor (port_bugs.md #1096): lands
   * exactly on `floor`, never discards a credit the other store took. */
  const uint32_t cur = europe_nation_gold(ctx->europe, ctx->col1, nation_id);
  if (cur < floor) {
    europe_nation_gold_add(ctx->europe, ctx->col1, nation_id, (long)floor - (long)cur);
  }
}

/* Raw 92404-92532 gate cascade — live since 2026-09-07d (flags feed the
 * real ship-buy ladder, the gold floors, and the hire tail's Veteran
 * promote). bVar5/no_ships/frigate_threatened/privateer_threatened/
 * no_clear_navy/cargo_short name the raw bVar5/21/22/23/24/7 booleans in
 * call order. Naming history: weak_vs_euro/weak_vs_indian until
 * 2026-08-19 (the 0xa89a crumbs are "own colonies near an armed rival
 * ship", not rival-strength); manowar_threatened until 2026-09-07d (the
 * bVar23 response is a Privateer purchase). */
typedef struct Ai5d04PlanningFlags {
  int has_college;       /* bVar5 */
  int no_ships;           /* bVar21 */
  int frigate_threatened;  /* bVar22 */
  int privateer_threatened; /* bVar23 — buys purchase-table type 4 =
     Privateer (0x10) at the Privateer gold floor (0x97a8 = its price
     cell); the type-count gates read unit_type_counts[.][0x10]. Was
     misnamed manowar_threatened until 2026-09-07d — the 0xa89a crumb is
     "non-Frigate armed ship nearby" (MoW included), but what the flag
     *buys* is a Privateer. */
  int no_clear_navy;         /* bVar24 */
  int cargo_short;             /* bVar7 */
} Ai5d04PlanningFlags;

static Ai5d04PlanningFlags ai_euro_5d04_compute_flags(
  ColonizeTurnContext* ctx, int nation_id
) {
  Ai5d04PlanningFlags f;
  memset(&f, 0, sizeof(f));
  if (!ctx || !ctx->col1 || !ctx->colonies || nation_id < 0 || nation_id >= 4) {
    return f;
  }
  const ColonizeCol1Head* head = &ctx->col1->head;
  const ColonizeCol1Stuff* stuff = &ctx->col1->stuff;
  const int turn = (int)head->turn;
  const int woi = head->game_options.woi != 0;

  /* bVar5: any own colony has building index 0xd (College). */
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (c->active && c->nation_id == nation_id &&
        ai_euro_5d04_colony_has_college(ctx, c)) {
      f.has_college = 1;
      break;
    }
  }

  /* WoI arm (raw 92412-92423): crown seizes the nation's Man-O-War into
   * the REF pool — see ai_euro_5d04_woi_seize_manowar's header. */
  if (woi) {
    ai_euro_5d04_woi_seize_manowar(ctx, nation_id);
  }

  f.no_ships = stuff->ship_counts[nation_id] == 0;

  /* local_3c (raw 92426-92435): sum over the other 3 nations of
   * unit_type_counts[.][16] (Privateers) + unit_type_counts[.][17]*4
   * (Frigates), >>2 = rival navy in Frigate units. DOS only tests it for
   * zero (raw 92437, 92456): nonzero = rivals hold at least one Frigate's
   * worth. Not an average. Zeroed under WoI. */
  int rival_navy_strength = 0;
  for (int n = 0; n < 4; ++n) {
    if (n == nation_id) {
      continue;
    }
    rival_navy_strength += stuff->unit_type_counts[n][16] + stuff->unit_type_counts[n][17] * 4;
  }
  rival_navy_strength >>= 2;
  if (woi) {
    rival_navy_strength = 0;
  }

  const int col_half = stuff->colony_counts[nation_id] >> 1;
  const int pop_half = stuff->colony_pop_totals[nation_id] >> 1;
  const int focus_nation = head->human_player;
  const int focus_ok = focus_nation >= 0 && focus_nation < 4;
  /* MOD_AI_IMPROVEMENTS (#1866): DOS weighs only the human's Frigates and
   * Privateers, so all-AI games never buy warships; an improved nation
   * weighs every other Euro's. #1981: all of them with de Witt's intel,
   * else only those it watches this turn. */
  const bool any_rival = ai_euro_improved(ctx, nation_id);
  int rival_frigates = focus_ok ? stuff->unit_type_counts[focus_nation][17] : 0;
  int rival_privateers = focus_ok ? stuff->unit_type_counts[focus_nation][16] : 0;
  if (any_rival && ai_euro_improved_has_intel(ctx, nation_id)) {
    rival_frigates = rival_privateers = 0;
    for (int n = 0; n < 4; ++n) {
      if (n != nation_id) {
        rival_frigates += stuff->unit_type_counts[n][17];
        rival_privateers += stuff->unit_type_counts[n][16];
      }
    }
  } else if (any_rival) {
    rival_frigates = rival_privateers = 0;
    for (int i = 0; ctx->units && i < units_slot_end(ctx->units); ++i) {
      const ColonizeUnit* u = &ctx->units->units[i];
      if (!u->active || u->nation_id < 0 || u->nation_id > 3 || u->nation_id == nation_id ||
          !ai_euro_improved_sees_unit(ctx, nation_id, u)) {
        continue;
      }
      const ColonizeUnitKind k = ai_euro_unit_kind(ctx->units, u);
      rival_frigates += k == UNITS_KIND_FRIGATE;
      rival_privateers += k == UNITS_KIND_PRIVATEER;
    }
  }

  /* bVar22: gated on Frigate-threatened own colonies (raw 85934-85952).
   * `0xa89b`/`0x9e52` = Frigate-threat (count, level-sum) — see
   * `ai_euro_5d04_ph_naval_threat_crumb` header for how that's confirmed. */
  f.frigate_threatened = 0;
  if (!((ai_euro_5d04_ph_naval_threat_crumb_n(0xa89b, nation_id) == 0 &&
         ai_euro_5d04_ph_naval_threat_crumb_n(0xa89a, nation_id) == 0) ||
        rival_navy_strength == 0)) {
    int reach_weak_check = 0;
    if (ai_euro_5d04_ph_naval_threat_crumb_n(0xa89b, nation_id) < col_half &&
        ai_euro_5d04_ph_naval_threat_crumb_n(0x9e52, nation_id) < pop_half) {
      if (turn > 200 && nat_gold_ge(ctx, nation_id, 2000)) {
        reach_weak_check = 1;
      }
    } else {
      reach_weak_check = 1;
    }
    if (reach_weak_check && (focus_ok || any_rival)) {
      f.frigate_threatened = stuff->unit_type_counts[nation_id][17] == 0 &&
                              rival_frigates != 0;
    }
  }

  /* bVar23: gated on "other-armed-ship"-threatened own colonies (raw
   * 92456-92474). `0xa89a`/`0x9e54` = count/level-sum for any qualifying
   * ship type other than Frigate. The response is a Privateer buy: own
   * Privateer count (unit_type_counts[.][0x10]) < 2 and the human owns
   * one — see the flag's own comment in Ai5d04PlanningFlags. */
  f.privateer_threatened = 0;
  if (((ai_euro_5d04_ph_naval_threat_crumb_n(0xa89a, nation_id) != 0 ||
        ai_euro_5d04_ph_naval_threat_crumb_n(0xa89b, nation_id) != 0)) &&
      rival_navy_strength != 0 && !f.frigate_threatened) {
    int reach = 0;
    if (ai_euro_5d04_ph_naval_threat_crumb_n(0xa89a, nation_id) < col_half &&
        ai_euro_5d04_ph_naval_threat_crumb_n(0x9e54, nation_id) < pop_half) {
      if (turn > 100 && nat_gold_ge(ctx, nation_id, 1000)) {
        reach = 1;
      }
    } else {
      reach = 1;
    }
    if (reach && (focus_ok || any_rival)) {
      f.privateer_threatened = stuff->unit_type_counts[nation_id][16] < 2 &&
                              rival_privateers != 0;
    }
  }

  /* bVar24: no clear strongest navy (raw 86003-86024). */
  uint8_t max_armed = 0;
  for (int n = 0; n < 4; ++n) {
    if (stuff->armed_ship_counts[n] > max_armed) {
      max_armed = stuff->armed_ship_counts[n];
    }
  }
  int tied = 0;
  for (int n = 0; n < 4; ++n) {
    if (stuff->armed_ship_counts[n] == max_armed) {
      tied++;
    }
  }
  f.no_clear_navy =
    f.frigate_threatened || stuff->armed_ship_counts[nation_id] < max_armed || tied > 1;

  /* bVar7: cargo/passenger space short (raw 92528-92532) —
   * `ship_cargo_totals <= (census_pop_proxy/2 + colony_counts*2)/2`.
   * −0x6bf0 = DS:0x9410 = census_pop_proxy (misread as colony_pop_totals
   * until 2026-09-07d; colony_pop_totals is −0x6bf4/0x940c and only feeds
   * the threat weak-checks above). */
  f.cargo_short =
    stuff->ship_cargo_totals[nation_id] <=
      (((stuff->census_pop_proxy[nation_id] >> 1) +
        stuff->colony_counts[nation_id] * 2) >> 1) &&
    !woi;

  return f;
}

/* Gold-floor-max: raise gold to a per-scenario candidate under each threat
 * flag (raw 85973-86002, was inline inside `ai_euro_5d04_compute_flags`
 * until 2026-08-19 — split out once the floor values went from stubbed-0
 * to real (1000/2000/5000): baking a genuine mutation into a function
 * whose result callers were discarding as "reference-only" was exactly
 * the bug that regressed `unit_ai_euro_war` the first time (see memory).
 * `compute_flags` is pure again; this is the deliberate, explicit
 * mutation step — live since 2026-09-07d (the orchestrator calls it right
 * after `compute_flags`, matching raw 92476-92505 order). */
static void ai_euro_5d04_apply_naval_gold_floors(
  ColonizeTurnContext* ctx, int nation_id, const Ai5d04PlanningFlags* f
) {
  if (f->no_ships) {
    ai_euro_5d04_apply_gold_floor(ctx, nation_id, ai_euro_5d04_ph_gold_floor(0x9796));
  }
  if (f->privateer_threatened) {
    ai_euro_5d04_apply_gold_floor(ctx, nation_id, ai_euro_5d04_ph_gold_floor(0x97a8));
  }
  if (f->frigate_threatened) {
    ai_euro_5d04_apply_gold_floor(ctx, nation_id, ai_euro_5d04_ph_gold_floor(0x97ae));
  }
}

/* ---- FUN_521d_5d04 tail: Europe hire ladder (raw 86030-86564) --------
 * Finishing the structural port (2026-08-19) — the part scoped out
 * earlier as "overlaps existing thin coverage, callees genuinely
 * unresolved." Ported anyway per request: control flow and arithmetic
 * 1:1 where resolved, every callee stubbed (inert defaults) per the
 * original brief. (2026-09-28: the "NOT wired into the live path" note that
 * stood here was stale — `ai_euro_nation_planning` is called live from
 * src/core/ai_euro.c, and the hire gate below is the raw 92568 gate; see the
 * wiring note further down.) Most of this body is naturally inert
 * at runtime (unit-iteration stubs return "none found"), which is safe
 * by construction, not a workaround — see each stub's own comment. */

/* thunk_FUN_2a1f_0500 = FUN_521d_5c3c — Europe unit purchase (real port,
 * 2026-09-07d). Table at DS:0x978d stride 6 ({dos_type, ?, 0xff, price16}),
 * pinned byte-identical across 3 original_memory_dumps: 0=Artillery/500,
 * 1=Caravel/1000, 2=Merchantman/2000, 3=Galleon/3000, 4=Privateer/2000,
 * 5=Frigate/5000 (the "gold floors" 0x9796/0x97a8/0x97ae are this table's
 * Caravel/Privateer/Frigate price cells). The raw weight_pct arg feeds
 * FUN_521d_5c38 which is `return 1;` in the retail build — dead, dropped.
 * Body: gold >= price → spawn table type in Europe (FUN_281f_095c at the
 * nation's Europe tile), then raw 92291-92300: goal target (+0x314d/e) =
 * nation+0x32/+0x33 (return_from_europe x/y) and the orders byte (+0x314c) = 1
 * for land types (< 0xd || > 0x12), 0 for hulls; gold -= price, return 1. */
/* MOD_AI_IMPROVEMENTS #1893 (not DOS): an improved nation is short of
 * cargo hulls while it holds fewer than AI_EURO_FLEET_HOLDS_PER_COLONY holds
 * (Caravel, Merchantman, Galleon) per colony and some colony without a
 * Custom House has a sale good at its warehouse limit. DOS buys hulls from
 * gold it is given or saves; the improved nation spends it on recruits and
 * tools, and the all-AI replays at t301 had 2 holds per colony (old AI 3.9),
 * 13% of colonies 50+ turns without a ship and 26k tons of furs idle. */
/* Cargo holds of the nation's Caravels, Merchantmen and Galleons; *dock gets
 * its colonists waiting on the Europe dock. */
static int ai_euro_improved_fleet_holds(const ColonizeTurnContext* ctx, int nation_id, int* dock) {
  int holds = 0;
  *dock = 0;
  for (int i = 0; i < units_slot_end(ctx->units); ++i) {
    const ColonizeUnit* u = &ctx->units->units[i];
    if (!u->active || u->nation_id != nation_id) {
      continue;
    }
    const ColonizeUnitType* ut = units_type(ctx->units, u->type_index);
    const int kind = units_type_kind(ut);
    if (ut && (kind == UNITS_KIND_CARAVEL || kind == UNITS_KIND_MERCHANTMAN || kind == UNITS_KIND_GALLEON)) {
      holds += ut->cargo;
    } else if (kind == UNITS_KIND_COLONIST && u->aboard_ship_id < 0 && ai_euro_in_europe(u->x, u->y)) {
      (*dock)++;
    }
  }
  return holds;
}

/* MOD_AI_IMPROVEMENTS #1974 (not DOS): colonists on the Europe dock beyond
 * what the nation's cargo holds carry in one crossing (0 = none or mod off).
 * The t300 all-AI replays had 11.6 a nation waiting (old AI 0.2): surplus
 * training and recruits outran a fleet that #1893 only grew on a sale-good
 * backlog (France 606: 28 on the dock, one Caravel, 10k gold). */
int ai_euro_improved_dock_overflow(const ColonizeTurnContext* ctx, int nation_id) {
  if (!ai_euro_improved(ctx, nation_id) || !ctx->units ||
      (ctx->col1 && ctx->col1->head.game_options.woi)) {
    return 0;
  }
  int dock = 0;
  const int holds = ai_euro_improved_fleet_holds(ctx, nation_id, &dock);
  return dock > holds ? dock - holds : 0;
}

bool ai_euro_improved_fleet_short(const ColonizeTurnContext* ctx, int nation_id) {
  if (!ai_euro_improved(ctx, nation_id) || !ctx->units || !ctx->colonies ||
      (ctx->col1 && ctx->col1->head.game_options.woi)) {
    return false;
  }
  int dock = 0;
  const int holds = ai_euro_improved_fleet_holds(ctx, nation_id, &dock);
  static const int sale[] = {
    COLONIZE_CARGO_SUGAR, COLONIZE_CARGO_TOBACCO, COLONIZE_CARGO_COTTON,
    COLONIZE_CARGO_FURS, COLONIZE_CARGO_SILVER, COLONIZE_CARGO_RUM,
    COLONIZE_CARGO_CIGARS, COLONIZE_CARGO_CLOTH, COLONIZE_CARGO_COATS,
  };
  const int ch_row = colonies_building_row(ctx->colonies, COLONY_BUILDING_CUSTOM_HOUSE);
  int cols = 0;
  bool backlog = false;
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (!c->active || c->nation_id != nation_id) {
      continue;
    }
    cols++;
    if (backlog || (ch_row >= 0 && ch_row < COLONIZE_BUILDING_TYPES_MAX && c->has_building[ch_row])) {
      continue;
    }
    for (size_t k = 0; k < sizeof sale / sizeof sale[0] && !backlog; ++k) {
      backlog = c->stock[sale[k]] >= colonies_warehouse_capacity(ctx->colonies, c, sale[k]);
    }
  }
  /* #1974: or, whatever the holds per colony, more colonists on the dock
   * than the holds carry */
  return (backlog && holds < AI_EURO_FLEET_HOLDS_PER_COLONY * cols) || dock > holds;
}

static int ai_euro_5d04_propose_ship_buy(
  ColonizeTurnContext* ctx, int nation_id, int type_id
) {
  /* The DS:0x978d stride-6 table itself lives in europe.c (audit AE-17);
   * `type_id` is that table's own row index, unchanged. */
  const EuropePurchaseOption* opt =
    (ctx && ctx->units && ctx->col1) ? europe_purchase_option_at(type_id) : NULL;
  if (!opt) {
    return 0;
  }
  ColonizeCol1Nation* nat = &ctx->col1->nation[nation_id];
  const uint32_t price = (uint32_t)opt->gold;
  if (ai_euro_gold_free(ctx, nation_id) < (long)price) {
    return 0;
  }
  /* The purchase slot's identity is its @UNIT kind; its name is display text. */
  int lt = units_kind_type_index(ctx->units, opt->kind);
  if (lt < 0) {
    return 0;
  }
  if (!units_spawn_room(ctx->units, nation_id)) {
    return 0;
  }
  const int sid = units_spawn_allow_stack(ctx->units, lt, 236 + nation_id, 236 + nation_id);
  if (sid < 0) {
    return 0;
  }
  ColonizeUnit* u = units_get(ctx->units, sid);
  if (!u) {
    return 0;
  }
  units_set_nation(u, nation_id);
  u->moves = units_max_mp(ctx->units, sid); /* FUN_1427_06b4 +0x3149 = 0 spent; 5c3c writes none */
  /*
   * FUN_521d_5c3c raw 92291-92300, verbatim after FUN_281f_095c:
   *   +0x314d = nation+0x32;  +0x314e = nation+0x33;      (return-from-Europe)
   *   +0x314c = (type < 0xd || type > 0x12) ? 1 : 0;      (orders byte)
   * i.e. a land purchase leaves Europe SENTRY (act_state 1) with the nation's
   * last Europe-exit tile as its goal target; a hull gets orders 0. The port's
   * nation record carries +0x32/+0x33 as return_from_europe_x/y (col1_bridge.c
   * :1721 / :3138), so the target is written straight from there.
   */
  {
    const int dtype = ai_euro_20e6_dos_type(ctx->units, u);
    const int is_hull = dtype >= 0xd && dtype <= 0x12;
    u->orders = is_hull ? UNITS_ORDER_NONE : UNITS_ORDER_SENTRY;
    u->goto_x = (int)nat->return_from_europe_x;
    u->goto_y = (int)nat->return_from_europe_y;
  }
  /* One treasury per nation (europe.h): the accessor picks the store by
   * nation, so never assign one gold store from the other (port_bugs.md #970). */
  europe_nation_gold_add(ctx->europe, ctx->col1, nation_id, -(long)price);
  return 1;
}

/* #1964: the purchase row of the warship an improved nation prefers: 5
 * (Frigate) for the nation with the most colonists in colonies (ties count
 * as strongest), else 4 (Privateer). */
static int ai_euro_improved_warship_row(const ColonizeTurnContext* ctx, int nation_id) {
  int pop[4] = {0};
  for (int i = 0; ctx->colonies && i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (c->active && c->nation_id >= 0 && c->nation_id < 4) {
      pop[c->nation_id] += colonies_headcount(c);
    }
  }
  for (int n = 0; n < 4; ++n) {
    if (pop[n] > pop[nation_id]) {
      return 4;
    }
  }
  return 5;
}
/*
 * Raw 92533-92567: ship-buy candidate ladder, gated on `!woi &&
 * ship_cargo_totals[n] <= census_pop_proxy[n]/2 + colony_counts[n]`
 * (−0x6bf0 = DS:0x9410 = census_pop_proxy — an earlier pass misread it as
 * colony_pop_totals, fixed 2026-09-07d). Returns the raw body's `local_3e`
 * (0 = no candidate bought). `*out_abort` is the raw early `return;` —
 * frigate/privateer threatened and the purchase failed (couldn't afford).
 */
static int ai_euro_5d04_ship_buy_ladder(
  ColonizeTurnContext* ctx, int nation_id, const Ai5d04PlanningFlags* f, int* out_abort
) {
  *out_abort = 0;
  const ColonizeCol1Head* head = &ctx->col1->head;
  const ColonizeCol1Stuff* stuff = &ctx->col1->stuff;
  const int woi = head->game_options.woi != 0;
  /* MOD_AI_IMPROVEMENTS #1932 (not DOS): for an improved nation the ladder
   * stops at one cargo hold per colony, without DOS's half census on top;
   * at all-AI t300 its Europe-bound hulls sailed about half full. */
  const int proxy_half = ai_euro_improved(ctx, nation_id) ? 0 : stuff->census_pop_proxy[nation_id] >> 1;
  /* MOD_AI_IMPROVEMENTS #1964 (not DOS): the #1932 hold cap and a standing
   * cargo shortage kept the improved nation off the DOS warship arms (no
   * Privateer in 42 runs at t300; DOS bought ~1.5 a nation). It keeps up to
   * AI_EURO_WARSHIPS of its kind, bought out of twice the price in free gold
   * (just the price for a Frigate once a rival owns a Privateer) while it
   * has fewer than 4 armed ships like the DOS arm: the strongest
   * nation Frigates, to guard its shipping and raid at war; the rest
   * Privateers, to raid richer rivals at peace. ponytail: flat count and
   * gold gate, not tuned. */
  const int warship = ai_euro_improved(ctx, nation_id) ? ai_euro_improved_warship_row(ctx, nation_id) : 0;
  /* A Frigate buyer facing a rival's Privateer pays only its price. #1981:
   * a Privateer it watches, or any with de Witt's intel. */
  bool warship_threatened = false;
  for (int n = 0; n < 4 && warship == 5 && ai_euro_improved_has_intel(ctx, nation_id); ++n) {
    warship_threatened |= n != nation_id && stuff->unit_type_counts[n][UNITS_KIND_PRIVATEER] != 0;
  }
  for (int i = 0; warship == 5 && !warship_threatened && ctx->units && i < units_slot_end(ctx->units); ++i) {
    const ColonizeUnit* u = &ctx->units->units[i];
    warship_threatened = u->active && u->nation_id >= 0 && u->nation_id < 4 && u->nation_id != nation_id &&
                         ai_euro_unit_kind(ctx->units, u) == UNITS_KIND_PRIVATEER &&
                         ai_euro_improved_sees_unit(ctx, nation_id, u);
  }
  if (!woi && warship != 0 &&
      stuff->unit_type_counts[nation_id][warship == 4 ? UNITS_KIND_PRIVATEER : UNITS_KIND_FRIGATE] <
        AI_EURO_WARSHIPS &&
      stuff->armed_ship_counts[nation_id] < 4 && europe_purchase_option_at(warship) &&
      ai_euro_gold_free(ctx, nation_id) >= (warship_threatened ? 1L : 2L) * europe_purchase_option_at(warship)->gold) {
    const int bought = ai_euro_5d04_propose_ship_buy(ctx, nation_id, warship);
    if (bought != 0) {
      return bought;
    }
  }
  if (woi || stuff->ship_cargo_totals[nation_id] >
             (uint32_t)(proxy_half + stuff->colony_counts[nation_id])) {
    return 0;
  }
  int candidate = 0;
  if (f->frigate_threatened) {
    candidate = ai_euro_5d04_propose_ship_buy(ctx, nation_id, 5);
  }
  if (candidate == 0 && f->frigate_threatened) {
    *out_abort = 1;
    return 0;
  }
  if (f->privateer_threatened) {
    candidate = ai_euro_5d04_propose_ship_buy(ctx, nation_id, 4);
  }
  if (candidate == 0 && f->privateer_threatened) {
    *out_abort = 1;
    return 0;
  }
  if (candidate == 0 && stuff->armed_ship_counts[nation_id] < 8 &&
      dos_rng_range(ctx->rng, 0, 1) != 0 && f->no_clear_navy) {
    candidate = ai_euro_5d04_propose_ship_buy(ctx, nation_id, warship != 0 ? warship : 5); /* #1964 */
  }
  if (candidate == 0 && dos_rng_range(ctx->rng, 0, 3) != 0) {
    candidate = ai_euro_5d04_propose_ship_buy(ctx, nation_id, 3);
  }
  if (candidate == 0 && dos_rng_range(ctx->rng, 0, 1) == 0 &&
      stuff->ship_cargo_totals[nation_id] < 0xc) {
    candidate = ai_euro_5d04_propose_ship_buy(ctx, nation_id, 2);
  }
  if (candidate == 0 && stuff->ship_cargo_totals[nation_id] < 3) {
    candidate = ai_euro_5d04_propose_ship_buy(ctx, nation_id, 1);
  }
  if (candidate == 0 && stuff->armed_ship_counts[nation_id] < 4 &&
      dos_rng_range(ctx->rng, 0, 3) == 0 && f->no_clear_navy && !f->cargo_short) {
    candidate = ai_euro_5d04_propose_ship_buy(ctx, nation_id, 4);
  }
  return candidate;
}

/* --- The hire-ladder tail's own callees (real as of 2026-08-27) ---------
 * Identity table (address_mapping.csv chain, FUNCTION_CATALOG, 38fd_0718 /
 * 521d_6d8e / 5bfb_00f8 decompiles):
 *   FUN_281f_07e0 / 02e4   head unit on the nation's Europe tile (x = y =
 *                          nation-0x14, the sentinel FUN_281f_095c spawns
 *                          at) / next unit in that stack -> "units of this
 *                          nation in Europe", iterated by pool index.
 *   unit+0x3146            unit type (0xd..0x12 = ships; 1 Soldier, 2
 *                          Pioneer, 3 Missionary, 4 Dragoon) — the tail
 *                          "dispatch byte" writes are Europe equip changes.
 *   unit+0x315b            profession (@JOB index, 0x1c = none).
 *   FUN_281f_0c9a          expert gate: 0 for {0x13,0x19,0x1a,0x1b,0x1c}.
 *   FUN_281f_0b78          DS:0x30e[type] >= 0 — type has a profession slot
 *                          (colonist-class types 0..9).
 *   thunk_FUN_2a1f_0494    FUN_521d_03d0 founding_expansion_urgency.
 *   FUN_291f_0b26 / 0afc   FUN_38fd_0718 recruit spawn (profession-coded,
 *                          Vet. Soldier 1-in-(diff+5) becomes a Dragoon,
 *                          Pioneer gets 100 tools) / FUN_38fd_46d4 next
 *                          recruit profession (europe_roll_pool_profession:
 *                          +0x44/+0x45 LFSR + remap, port_bugs.md #1058).
 *   FUN_291f_0c3e / 09ea   Europe buy price of a cargo (nation market).
 *   FUN_291f_0c14 / 0a2e   market buy / sell volume bookkeeping.
 *   FUN_281f_08bc(head,4/0xc/0xe)  FUN_1427_0d38 stack queries: 4 = land
 *                          units waiting, 0xc = ships, 0xe = Σ passenger
 *                          capacity; the register-arg call = Artillery on
 *                          the dock.
 *   FUN_281f_095c(0xb,..)  spawn an Artillery in Europe.
 *   FUN_281f_0be6/0c68/0aec hold-0 cargo type / amount / remove.
 *   FUN_291f_0dc6 + 0aba   sell 100 of hold 0, credit the nation's gold.
 *   FUN_291f_0d8e          buy+load 100 of a cargo onto the ship.
 *   FUN_291f_0ec2          ship departs Europe: the dock stack boards, the
 *                          ship leaves the Europe list for the westbound
 *                          lane inside this planning pass (48d3_0346).
 *   0x5238[type]           ColonizeUnitType.space (ship slots taken).
 *   DS:0xa0db / 0xa0da     per-turn counts from FUN_521d_6d8e's prelude:
 *                          own colonies with specialty muskets or an empty
 *                          muskets stock / with an empty tools stock.
 */
ColonizeTurnContext* ai_euro_s_5d04_ctx = NULL;
int ai_euro_s_5d04_nation = -1;

static int ai_euro_5d04_cb_in_europe_list(int idx) {
  if (!ai_euro_s_5d04_ctx || !ai_euro_s_5d04_ctx->units || idx < 0 || idx >= COLONIZE_UNITS_MAX) {
    return 0;
  }
  const ColonizeUnit* u = &ai_euro_s_5d04_ctx->units->units[idx];
  /* The list is the dock tile only (236+n); hulls crossing on a lane are
   * not in Europe yet (port_bugs.md #1056). */
  return u->active && u->nation_id == ai_euro_s_5d04_nation &&
         ai_euro_at_europe_dock(u->nation_id, u->x, u->y);
}
/*
 * The dock list walk is the DOS tile chain, newest first, not slot order:
 * FUN_281f_07e0 = FUN_1427_005c (lowest index on the tile, then FUN_1427_0002
 * follows +0x315c to the chain end) and FUN_281f_02e4 = FUN_1427_004a (+0x315e,
 * the next older unit), raw 92627-92630. Slot order handed the 5d04 retype to
 * the wrong dock colonist (America seed-100 saves 44, 49, 52, 54). Both walk
 * from wherever the unit stands now, so a unit the body moved off the dock
 * ends the walk, as DOS's unlinked record does.
 */
static int ai_euro_5d04_cb_dock_slot_from(int id) {
  const ColonizeUnitPool* pool = ai_euro_s_5d04_ctx->units;
  for (; id >= 0; id = units_tile_chain_next_id(pool, id)) {
    const ColonizeUnit* u = units_get_const(pool, id);
    const int slot = u ? (int)(u - pool->units) : -1;
    if (slot >= 0 && ai_euro_5d04_cb_in_europe_list(slot)) {
      return slot;
    }
  }
  return -1;
}
COLONIZE_INTERNAL int ai_euro_5d04_cb_list_iter_next(int prev) {
  if (!ai_euro_s_5d04_ctx || !ai_euro_s_5d04_ctx->units || prev < 0 || prev >= COLONIZE_UNITS_MAX) {
    return -1;
  }
  const ColonizeUnitPool* pool = ai_euro_s_5d04_ctx->units;
  return ai_euro_5d04_cb_dock_slot_from(units_tile_chain_next_id(pool, pool->units[prev].id));
}
COLONIZE_INTERNAL int ai_euro_5d04_cb_list_iter_first(int list_id) {
  (void)list_id;
  if (!ai_euro_s_5d04_ctx || !ai_euro_s_5d04_ctx->units) {
    return -1;
  }
  /* 005c: the dock tile's chain end (236+n in a real game). */
  const ColonizeUnitPool* pool = ai_euro_s_5d04_ctx->units;
  for (int i = 0; i < units_slot_end(pool); ++i) {
    if (ai_euro_5d04_cb_in_europe_list(i)) {
      return ai_euro_5d04_cb_dock_slot_from(units_tile_head_id_at(pool, pool->units[i].x, pool->units[i].y));
    }
  }
  return -1;
}
static ColonizeUnit* ai_euro_5d04_cb_unit(int idx) {
  if (!ai_euro_s_5d04_ctx || !ai_euro_s_5d04_ctx->units || idx < 0 || idx >= COLONIZE_UNITS_MAX) {
    return NULL;
  }
  return &ai_euro_s_5d04_ctx->units->units[idx];
}
/*
 * DOS @UNIT code → OpenCol pool type. Codes 0..5 are the Europe dock table
 * (europe_dock_unit_type_index_ex with the singular fallbacks this path
 * needs, audit AE-18); 0xb = Artillery, which the dock table does not
 * carry, so it keeps its own arm.
 */
int ai_euro_5d04_port_type_for(const ColonizeUnitPool* pool, int dos_code) {
  if (dos_code == UNITS_KIND_ARTILLERY) {
    return units_kind_type_index(pool, UNITS_KIND_ARTILLERY);
  }
  return europe_dock_unit_type_index_ex(pool, dos_code, true);
}
/*
 * DS:0x5238[type] — the @UNIT hull-space column for a DOS @UNIT code. The
 * table is DOS-indexed, so the code has to be translated back to an OpenCol pool
 * type first; 1 when the pool has no such row (DOS's own land-unit default).
 */
int ai_euro_5d04_dos_type_space(const ColonizeUnitPool* pool, int dos_code) {
  const int lt = ai_euro_5d04_port_type_for(pool, dos_code);
  const ColonizeUnitType* t = lt >= 0 ? units_type(pool, lt) : NULL;
  return t ? t->space : 1;
}
COLONIZE_INTERNAL int ai_euro_5d04_dos_type_code(const ColonizeUnitPool* pool, int type_index) {
  const ColonizeUnit u = {.type_index = type_index};
  return ai_euro_20e6_dos_type(pool, &u);
}
static int ai_euro_5d04_cb_unit_dispatch_byte(int idx) {
  const ColonizeUnit* u = ai_euro_5d04_cb_unit(idx);
  return u ? ai_euro_20e6_dos_type(ai_euro_s_5d04_ctx->units, u) : -1;
}
static void ai_euro_5d04_cb_set_unit_dispatch_byte(int idx, int value) {
  ColonizeUnit* u = ai_euro_5d04_cb_unit(idx);
  const int lt = u ? ai_euro_5d04_port_type_for(ai_euro_s_5d04_ctx->units, value) : -1;
  if (!u || lt < 0) {
    return;
  }
  /* Type-only write: +0x3149 (spent) stays as it was, so the remaining
   * thirds follow the new type's allotment (a Colonist -> Dragoon keeps 0 spent). */
  units_set_type_keep_spent(ai_euro_s_5d04_ctx->units, u, lt);
  if (value == 1) {
    u->muskets = 50;
    u->horses = 0;
  } else if (value == 4) {
    u->muskets = 50;
    u->horses = 50;
  } else if (value == 2) {
    /* TB-56 (C-71): DOS FUN_521d_5d04 raw 92770-92783 writes only the type
     * (+ the 291f_0c14(0xe, 100) market booking for 100 tools); +0x3159 keeps
     * whatever the record held, usually 0 (continuous 1587: the Spanish
     * Pioneer saves tools 0), and FUN_479b_0158 then wraps it to 236..
     * (#628, #636). Fixed: the Pioneer carries the 100 tools it paid for. */
    if (!dos_buggy_behavior()) {
      u->tools = 100;
    } else if (u->col1_hold_raw_valid && u->col1_hold_raw[9] > 100) {
      /* The record's +0x3159 is a residue byte the export keeps raw on a
       * non-Pioneer (col1_bridge.c); as a Pioneer it now reads as tools
       * (america seed-100 192->193: a French Pioneer bought with 236). */
      u->tools = u->col1_hold_raw[9];
    }
  }
}
static int ai_euro_5d04_cb_unit_profession(int idx) {
  const ColonizeUnit* u = ai_euro_5d04_cb_unit(idx);
  return u ? u->profession : 0x1c;
}
static void ai_euro_5d04_cb_set_unit_profession(int idx, int value) {
  ColonizeUnit* u = ai_euro_5d04_cb_unit(idx);
  if (u) {
    u->profession = value;
  }
}
static int ai_euro_5d04_cb_artillery_on_dock(int head) {
  (void)head; /* register-arg stack query: counts Artillery (dispatch byte 0x0b) on the Europe dock */
  int n = 0;
  for (int i = ai_euro_5d04_cb_list_iter_first(0); i >= 0; i = ai_euro_5d04_cb_list_iter_next(i)) {
    if (ai_euro_5d04_cb_unit_dispatch_byte(i) == 0xb) {
      n++;
    }
  }
  return n;
}
static int ai_euro_5d04_cb_nation_hire_mask(int nation_id) {
  const int total = ai_euro_s_5d04_ctx && ai_euro_s_5d04_ctx->colonies ? ai_euro_s_5d04_ctx->colonies->colony_count : 0;
  return ai_goals_founding_expansion_urgency(nation_id, total);
}
static int ai_euro_5d04_cb_unit_is_skilled(int idx) {
  const int t = ai_euro_5d04_cb_unit_dispatch_byte(idx);
  return (t >= 0 && t <= 9) ? 0 : -1;
}
static int ai_euro_5d04_cb_profession_gate(int profession) {
  return (profession == UNITS_JOB_COLONIST ||
          (profession >= 0x19 && profession <= 0x1c))
           ? 0
           : 1;
}
/* FUN_38fd_0718: spawn the recruit in Europe (gold already paid by the caller). */
static int ai_euro_5d04_cb_dock_pop_candidate(int profession) {
  ColonizeTurnContext* ctx = ai_euro_s_5d04_ctx;
  if (!ctx || !ctx->units || !ctx->col1) {
    return -1;
  }
  int type = 0;
  if (profession == UNITS_JOB_PIONEER) {
    type = 2;
  } else if (profession == UNITS_JOB_MISSIONARY) {
    type = 3;
  } else if (profession == UNITS_JOB_SCOUT) {
    type = 5;
  } else if (profession == UNITS_JOB_SOLDIER) {
    type = 1;
    /* FUN_38fd_0718 raw 59122: the control byte of DS:0x9e12. */
    const int span = col1_nation_is_human(ctx->col1, ai_euro_s_5d04_nation, ctx->human_nation)
                       ? (int)ctx->col1->head.difficulty : 1;
    if (dos_rng_range(ctx->rng, 0, span + 4) == 0) {
      type = 4;
    }
  }
  const int lt = ai_euro_5d04_port_type_for(ctx->units, type);
  if (lt < 0 || !units_spawn_room(ctx->units, ai_euro_s_5d04_nation)) {
    return -1;
  }
  const int id = units_spawn_allow_stack(
    ctx->units, lt, 236 + ai_euro_s_5d04_nation, 236 + ai_euro_s_5d04_nation
  );
  if (id < 0) {
    return -1;
  }
  ColonizeUnit* u = units_get(ctx->units, id);
  if (!u) {
    return -1;
  }
  units_set_nation(u, ai_euro_s_5d04_nation);
  u->moves = units_max_mp(ctx->units, id); /* FUN_1427_06b4 +0x3149 = 0 spent; 0718 writes none */
  /* MOD_AI_IMPROVEMENTS #1945 (not DOS): every caller is a paid recruit, and
   * an improved nation's recruit price climbs with them as the human's does
   * (europe_bump_recruit_count, same 180 cap); DOS never counts AI recruits. */
  ColonizeCol1Nation* rnat = &ctx->col1->nation[ai_euro_s_5d04_nation];
  if (ai_euro_improved(ctx, ai_euro_s_5d04_nation) && rnat->recruit_count < 180) {
    rnat->recruit_count++;
  }
  /* raw 59133 `*(undefined1 *)(iVar2 + 0x314c) = 1`: FUN_38fd_0718 parks the
   * fresh recruit SENTRY in the harbour (+0x314c = the orders byte; europe.c
   * does the same for the human harbour spawn). port_bugs.md #509. */
  u->orders = UNITS_ORDER_SENTRY;
  u->profession = profession;
  if (type == 2) {
    u->tools = 100; /* 59140: local_4 == 2 -> +0x3159 = 100 */
  } else if (type == 1) {
    u->muskets = 50;
  } else if (type == 4) {
    u->muskets = 50;
    u->horses = 50;
  } else if (type == 5) {
    /*
     * DOS FUN_38fd_0718 (raw 59133-59142) writes no equipment for any type
     * but the Pioneer's tools: mounted/armed state IS the type byte
     * (+0x3146 = 1 Soldier / 4 Dragoon / 5 Scout). This port models the kit
     * as per-unit goods instead (units_sync_equip_after_type_change,
     * units.c: SCOUT -> horses = UNITS_EQUIP_HORSES, the port's own
     * canonical Scout shape), so the Soldier/Dragoon musket/horse writes
     * above are the same representation choice. A hired Scout with 0 horses
     * was the odd one out: it dismounted to nothing on demote and returned
     * no horses when it joined a colony.
     */
    u->horses = UNITS_EQUIP_HORSES;
  }
  return (int)(u - ctx->units->units);
}
/*
 * Refill the recruit-pool slot the AI hire just emptied. DOS `FUN_38fd_46d4`
 * (raw 64554-64694) is a difficulty-scaled tier roll — Petty Criminal /
 * Indentured Servant / Free Colonist are common, experts rare and never
 * three at once — not a flat draw over the @JOB range, which is what this
 * callback used to be. The faithful port already lives in europe.c and
 * writes `nation.recruit[slot]` itself, including the DOS draw order
 * (FUN_281f_04d4(1,15) / (1,10) / (1,8) off the shared game stream,
 * raw 64632/64636/64640) and the AI difficulty substitution of 1
 * (raw 64627-64633). port_bugs.md #510.
 */
static int ai_euro_5d04_refill_pool_slot(int slot) {
  ColonizeTurnContext* ctx = ai_euro_s_5d04_ctx;
  if (!ctx || !ctx->col1) {
    return UNITS_JOB_NONE;
  }
  return europe_nation_refill_pool_slot(ctx->col1, ai_euro_s_5d04_nation, slot, false, ctx->rng);
}
/* Europe SELL / BUY quotes: FUN_291f_09ea / 0c3e -> FUN_38fd_0040 / 0016 on
 * the bound record, i.e. THIS nation's own track (port_bugs.md #1049). */
static int ai_euro_5d04_cb_sell_price(int cargo) {
  ColonizeTurnContext* ctx = ai_euro_s_5d04_ctx;
  if (!ctx || !ctx->col1 || cargo < 0 || cargo >= (int)COLONIZE_COL1_CARGO_TYPES) {
    return 0;
  }
  return europe_nation_sell_price(ctx->europe, ctx->col1, ai_euro_s_5d04_nation, cargo);
}
static int ai_euro_5d04_cb_price(int cargo) {
  ColonizeTurnContext* ctx = ai_euro_s_5d04_ctx;
  if (!ctx || !ctx->col1 || cargo < 0 || cargo >= (int)COLONIZE_COL1_CARGO_TYPES) {
    return 1;
  }
  /* #1982: a boycotted good has no Europe market for an improved nation;
   * every 5d04 purchase of it is priced past any treasury (100 x 0x7fff
   * still fits a long) and so fails its gold gate. */
  if (ai_euro_improved_boycotted(ctx, ai_euro_s_5d04_nation, cargo)) {
    return 0x7fff;
  }
  return europe_nation_buy_price(ctx->europe, ctx->col1, ai_euro_s_5d04_nation, cargo);
}
static void ai_euro_5d04_cb_sync_gold(void) {
  ColonizeTurnContext* ctx = ai_euro_s_5d04_ctx;
  if (ctx && ctx->europe && ctx->col1 && ai_euro_s_5d04_nation == ctx->human_nation) {
    /* port_bugs.md #970: go through the one accessor that picks the store by
     * nation rather than assigning one gold store from the other. */
    const long want = (long)ctx->col1->nation[ai_euro_s_5d04_nation].gold;
    const long have = (long)europe_nation_gold(ctx->europe, ctx->col1, ai_euro_s_5d04_nation);
    if (want != have) {
      europe_nation_gold_add(ctx->europe, ctx->col1, ai_euro_s_5d04_nation, want - have);
    }
  }
}
/* 291f_0c14 = FUN_38fd_1d80 (buy) / 291f_0a2e = FUN_38fd_1dfa (sell) for
 * every nation: ledgers + all four pressure words, no FUN_38fd_0058 step
 * (1ebc/1f0c never call it). port_bugs.md #1048. */
static void ai_euro_5d04_cb_market_volume(int cargo, int qty, int is_buy) {
  ColonizeTurnContext* ctx = ai_euro_s_5d04_ctx;
  if (ctx && ctx->europe) {
    europe_apply_trade_volume(
      ctx->europe, ctx->col1, ai_euro_s_5d04_nation, ctx->human_nation, cargo, qty, is_buy, 0
    );
  }
}
static void ai_euro_5d04_cb_set_pool_counter(int cargo, int qty) {
  ai_euro_5d04_cb_market_volume(cargo, qty, 1);
}
/* FUN_281f_08bc -> FUN_1427_0d38(head, mode): a walk of the dock tile chain,
 * switch on mode (jump table 1427:0d78, read from the listing 2026-10-07):
 *   4    count of DOS types 1, 4, 6, 7, 8, 9 (the military rows)
 *   0x0c count of type 0x0b (Artillery)
 *   0x0e the LARGEST 0x5237 hold capacity among undamaged hulls (0xd..0x12)
 * The port used to read 4 as "land units", 0xc as "ships" and 0xe as the
 * summed capacity (DOSBox 1514: France's lone Free Colonist on the dock
 * made mode 4 nonzero and bought a Dragoon DOS never bought). */
static int ai_euro_5d04_cb_colony_demand_query(int head, int mode) {
  (void)head;
  int n = 0;
  for (int i = ai_euro_5d04_cb_list_iter_first(0); i >= 0; i = ai_euro_5d04_cb_list_iter_next(i)) {
    const ColonizeUnit* u = ai_euro_5d04_cb_unit(i);
    if (!u || u->aboard_ship_id >= 0) {
      continue;
    }
    const int t = ai_euro_20e6_dos_type(ai_euro_s_5d04_ctx->units, u);
    if (mode == 4) {
      n += (t == 1 || t == 4 || (t >= 6 && t <= 9)) ? 1 : 0;
    } else if (mode == 0xc) {
      n += (t == 0xb) ? 1 : 0;
    } else if (mode == 0xe) {
      if (t >= 0xd && t <= 0x12 && !(u->col1_flags15 & 0x80u)) {
        const int cap = units_ship_capacity(ai_euro_s_5d04_ctx->units, u->id);
        if (cap > n) {
          n = cap;
        }
      }
    }
  }
  return n;
}

static int ai_euro_5d04_cb_reward_case(int idx) {
  const ColonizeUnit* u = ai_euro_5d04_cb_unit(idx);
  if (!u || units_hold_amount(ai_euro_s_5d04_ctx->units, u->id, 0) <= 0) {
    return -1;
  }
  return u->hold_goods_type[0];
}
static int ai_euro_5d04_cb_reward_value(int idx) {
  const ColonizeUnit* u = ai_euro_5d04_cb_unit(idx);
  return units_hold_amount(ai_euro_s_5d04_ctx->units, u->id, 0);
}
static void ai_euro_5d04_cb_reward_ack(int idx) {
  ColonizeUnit* u = (ColonizeUnit*)ai_euro_5d04_cb_unit(idx);
  if (u) {
    (void)units_remove_goods_slot(u, 0); /* 8cdc: remove + compact */
  }
}
/*
 * FUN_291f_0dc6(unit, 0, 100) + FUN_281f_0aba: sell hold 0, credit the nation.
 *
 * What the DOS leg actually writes (viceroy_unpacked.c:91089-91090, twin at
 * 93015-93016):
 *   iVar16 = FUN_291f_0dc6(unit, 0, 100);            // → FUN_38fd_1f0c
 *   FUN_281f_0aba(DS:0x9e12, iVar16, iVar16 >> 15);  // → FUN_15eb_0556
 *
 * FUN_38fd_1f0c (viceroy 60320-60337): FUN_281f_0aec empties hold 0 (qty into
 * DS:0x8dc4, excess above 100 handed back by FUN_281f_0d58), price =
 * thunk_FUN_291f_09ea = FUN_38fd_0040 = euro_price−1, then
 * thunk_FUN_291f_0a2e → FUN_38fd_1dfa (viceroy 60247-60293) = the whole ledger:
 * the four market pools (record 3 damped ·2/3), nation+0xbc trade.tons += qty,
 * nation+0xfc trade.tons2 += qty, nation+0x7c trade.gold += (price·qty·
 * (100−tax))/100.  1f0c then RETURNS price·qty — the UNTAXED gross — and 0aba
 * adds exactly that to the treasury.
 *
 * So, against smell audit #61: tons2 was genuinely missing (fixed — 1dfa is
 * already ported as europe_apply_trade_volume(..., is_buy=0,
 * immediate_threshold=0); threshold 0 because 1f0c never calls FUN_38fd_0058),
 * the trade.gold ledger is tax-adjusted but the TREASURY credit is not, and
 * royal_money is NOT written here — the nation+0x22/+0x26 pair belongs to the
 * HUMAN harbor sale (viceroy 60557-60575), which applies the tax itself outside
 * 1f0c. The AI leg pays no Crown cut, like the 20e6 dump-sell tail; #61's
 * royal_money half is refuted, not fixed.
 */
static int ai_euro_5d04_cb_sell_hold0(int idx) {
  ColonizeTurnContext* ctx = ai_euro_s_5d04_ctx;
  const ColonizeUnit* u = ai_euro_5d04_cb_unit(idx);
  /* Sentinel-aware: a 255 hold 0 is empty, not 255 units to sell at
   * euro_price−1 (smell audit sweep-3 area C #5). */
  if (!ctx || !u || units_hold_amount(ai_euro_s_5d04_ctx->units, u->id, 0) <= 0) {
    return 0;
  }
  /* No boycott test: FUN_38fd_1f0c (raw 60320-60339) removes hold 0 (0aec)
   * and sells it unconditionally; nation+0x20 is never read on this path. */
  const int cargo = u->hold_goods_type[0];
  if (ai_euro_improved_boycotted(ctx, ai_euro_s_5d04_nation, cargo)) {
    return 0; /* #1982: stays aboard (see the 20e6 sell tail) */
  }
  /* 0dc6 sells via 8cdc: hold 0 out, the rest shift down, so the caller's
   * `while (+0x3150)` loop reaches every hold (DOSBox 1508: both holds). */
  const int amount = units_remove_goods_slot((ColonizeUnit*)u, 0);
  if (amount <= 0 || cargo < 0) {
    return 0;
  }
  /* 0a2e → 1dfa: pools + trade.tons + trade.tons2 + tax-adjusted trade.gold.
   * Needs the shared EuropeScreen; headless (no eu) the ledger is skipped, the
   * treasury half below is col1-only and always applies (same shape as
   * ai_euro_20e6_delivery_sell_tail). */
  if (ctx->europe) {
    europe_apply_trade_volume(
      ctx->europe, ctx->col1, ai_euro_s_5d04_nation, ctx->human_nation, cargo, amount, 0, 0
    );
  }
  /* 1f0c's return → 0aba: the UNTAXED gross, price = euro_price−1. */
  const int gained = ai_euro_improved_sale_net(
    ctx, ai_euro_s_5d04_nation, ai_euro_5d04_cb_sell_price(cargo) * amount
  );
  if (gained > 0) {
    europe_nation_gold_add(ctx->europe, ctx->col1, ai_euro_s_5d04_nation, gained);
    ai_euro_income_note(ai_euro_s_5d04_nation, gained); /* #1920 */
    ai_euro_5d04_cb_sync_gold();
  }
  /* FUN_281f_0aec leaves the removed amount in DS:0x8dc4. The departing
   * ship loop later (and rather accidentally) reuses that exact scratch in
   * its buy affordability test. Return the amount so the caller can retain
   * it across the rest of this hull's hold-removal loop (fresh 1586: the
   * Merchantman's last sold lot is 20, and every following buy gate uses
   * price * 20). */
  return amount;
}
/* FUN_291f_0ec2: the ship departs — waiting dock units board first. */
static void ai_euro_5d04_cb_unit_exhaust(int idx) {
  ColonizeTurnContext* ctx = ai_euro_s_5d04_ctx;
  ColonizeUnit* ship = ai_euro_5d04_cb_unit(idx);
  if (!ctx || !ship || !units_is_sea(ctx->units, ship->id)) {
    return;
  }
  const int ship_id = ship->id;
  /* FUN_1427_10be picks boarders walking the dock chain from its `next` end
   * (005c -> 0002) along `prev` (004a): latest arrival first, until the hull
   * is full. The chosen group then rides in arrival order (fresh 1578: dock
   * 53 -> 54 -> 56, the Caravel takes 56 and 54 and links 54 -> 56 -> hull;
   * archived 1538 keeps 42 -> 46 -> hull). */
  int order[COLONIZE_UNITS_MAX];
  int n = 0;
  /* A hull's riders sit in DOS's chain right below it (pax0 -> .. -> hull),
   * so the walk meets them after their hull, nearest first; 10be takes a
   * sentried one whichever docked hull it came with (america2 resync 43/58:
   * a Pioneer docked beside a Privateer under repair leaves with the hulls
   * that sail). */
  for (int id = units_tile_head_id_at(ctx->units, ship->x, ship->y); id >= 0 && n < COLONIZE_UNITS_MAX;
       id = units_tile_chain_next_id(ctx->units, id)) {
    const ColonizeUnit* cu = units_get_const(ctx->units, id);
    const int slot = (int)(cu - ctx->units->units);
    if (ai_euro_5d04_cb_in_europe_list(slot)) {
      order[n++] = slot;
    }
    if (cu->id != ship_id && units_is_sea(ctx->units, cu->id)) {
      for (int c = cu->cargo_count - 1; c >= 0 && n < COLONIZE_UNITS_MAX; --c) {
        const ColonizeUnit* r = units_get_const(ctx->units, cu->cargo_ids[c]);
        if (r) {
          order[n++] = (int)(r - ctx->units->units);
        }
      }
    }
  }
  int pick[COLONIZE_UNITS_MAX];
  int np = 0;
  {
    const ColonizeUnit* sh = units_get(ctx->units, ship_id);
    int room = sh ? units_ship_capacity(ctx->units, ship_id) -
                      (sh->cargo_count + units_holds_used(ctx->units, sh->id))
                  : 0;
    for (int k = 0; k < n && room > 0; ++k) {
      ColonizeUnit* u = ai_euro_5d04_cb_unit(order[k]);
      if (u->aboard_ship_id == ship_id || units_is_sea(ctx->units, u->id)) {
        continue;
      }
      /* FUN_1427_10be raw 8640-8650: a unit on the dock slot (x == 236+n)
       * boards only with +0x314c == 1. A 5c3c hire is SENTRY at once, but
       * the 095c Artillery (raw 92282, 06b4 orders 0) waits for the next
       * 007a arrival to sentry the dock chain (america resync 110: the
       * French Galleon leaves the fresh Artillery and takes Dragoon 133). */
      if (u->x == 236 + ai_euro_s_5d04_nation && u->y == 236 + ai_euro_s_5d04_nation &&
          u->orders != UNITS_ORDER_SENTRY) {
        continue;
      }
      const ColonizeUnitType* t = units_type(ctx->units, u->type_index);
      if (!t || t->space >= 99) {
        continue;
      }
      pick[np++] = u->id;
      room--;
    }
  }
  for (int k = np - 1; k >= 0; --k) { /* arrival order: earliest first */
    (void)units_unboard(ctx->units, pick[k]); /* a rider of another docked hull */
    (void)units_board_stacked(ctx->units, pick[k], ship_id);
  }
  /* The group rides in boarding order: restamp the boarders' tile order to
   * match, so the relink below and the 064e relink on arrival keep it
   * (seed-100 continuous 1558: Dutch hull, Dragoon, Soldier land in that
   * order at (50,4); the dock order had put the Soldier first). */
  for (int k = np - 1; k >= 0; --k) {
    units_tile_stack_arrive(ctx->units, pick[k]);
  }
  /* FUN_291f_0ec2 -> FUN_48d3_0346 opens with FUN_281f_0920 =
   * FUN_1427_10be. Besides boarding, it physically relinks the dock group
   * before the hull moves; that order survives on the shared westbound lane
   * (fresh 1586: Caravel -> passenger -> Merchantman). */
  units_tile_stack_ship_relink(ctx->units, ship_id, false);
  /* FUN_291f_0ec2 -> FUN_48d3_0346, raw 93069: depart inside 5d04.
   * Its 0002 voyage reseed/draw precedes 0a60 and the unit-act waves
   * (DOSBox 1551: unit 4 departs before unit 44's wander scores). */
  ai_euro_ship_leave_europe(ctx, ship);
}
/* FUN_291f_0d8e(unit, cargo, 100) = FUN_38fd_1ebc (raw 60301-60316): no gold
 * gate. Charge price * min(qty, 100) through FUN_15eb_0556 (treasury clamps
 * at 0), book the trade volume (291f_0c14), then load (281f_0d58). */
static void ai_euro_5d04_cb_apply_bump(int idx, int cargo, int qty) {
  ColonizeTurnContext* ctx = ai_euro_s_5d04_ctx;
  const ColonizeUnit* u = ai_euro_5d04_cb_unit(idx);
  if (!ctx || !u || ai_euro_improved_boycotted(ctx, ai_euro_s_5d04_nation, cargo)) {
    return; /* #1982: no gold gate here, so the boycott is tested directly */
  }
  if (qty > 100) {
    qty = 100;
  }
  const uint32_t cost = (uint32_t)(ai_euro_5d04_cb_price(cargo) * qty);
  /* treasury clamps at 0 (FUN_15eb_0556) — the accessor's own floor. */
  europe_nation_gold_add(ctx->europe, ctx->col1, ai_euro_s_5d04_nation, -(long)cost);
  ai_euro_5d04_cb_sync_gold();
  ai_euro_5d04_cb_market_volume(cargo, qty, 1);
  (void)units_load_goods(ctx->units, u->id, cargo, qty);
}
/* FUN_281f_095c(0xb, nation, nation-0x14, nation-0x14): Artillery in Europe. */
static int ai_euro_5d04_cb_goal_trigger(int code, int a, int b, int c) {
  (void)a;
  (void)b;
  (void)c;
  ColonizeTurnContext* ctx = ai_euro_s_5d04_ctx;
  const int lt = ctx && ctx->units ? ai_euro_5d04_port_type_for(ctx->units, code) : -1;
  if (lt < 0) {
    return -1;
  }
  if (!units_spawn_room(ctx->units, ai_euro_s_5d04_nation)) {
    return -1;
  }
  const int id = units_spawn_allow_stack(
    ctx->units, lt, 236 + ai_euro_s_5d04_nation, 236 + ai_euro_s_5d04_nation
  );
  ColonizeUnit* u = id >= 0 ? units_get(ctx->units, id) : NULL;
  if (!u) {
    return -1;
  }
  units_set_nation(u, ai_euro_s_5d04_nation);
  u->moves = units_max_mp(ctx->units, id); /* FUN_1427_06b4 +0x3149 = 0 spent */
  return (int)(u - ctx->units->units);
}
/*
 * FUN_521d_6d8e prelude (raw 93107-93172, the writer of every DS byte the
 * 5d04 hire matrix reads) — decoded 2026-09-07e:
 *   DS:0xa0db += 1 per own colony whose `+0x8d` specialty_cargo == 0x0f
 *                (Muskets) and again per own colony whose `+0xb8`
 *                stock[15] (Muskets) is 0.
 *   DS:0xa0da += 1 per own colony whose `+0xb6` stock[14] (Tools) is 0,
 *                then −= 1 per own unit of type 0x02 (Pioneer) — the
 *                Pioneers already in the field cancel the tools demand.
 *   (DS:0xa0d4 is the same tally for `+0xaa` stock[8] Horses; 5d04 never
 *   reads it, so it is not modelled.)
 * Colony stock offsets pinned from col1_save.h (`stock[16]` u16 @ +0x9a):
 * +0xaa = 8 Horses, +0xb6 = 14 Tools, +0xb8 = 15 Muskets.
 */
static void ai_euro_5d04_cb_colony_needs(int nation_id, int8_t out[16]) {
  /* DOS-LITERAL FUN_521d_6d8e prelude, raw 93108-93171: the per-good
   * counter DS:0xa0cc[16]. The colony half (each own colony bumps its
   * specialty good, then muskets again for a muskets specialty and for an
   * empty muskets stock, goods 8 and tools for empty stocks) is taken
   * during the 5952 ticks (ai_euro_s_6d8e_need); every own hull (0xd..0x12)
   * takes one off per occupied hold's cargo, every Pioneer one off tools.
   * Muskets = 0xa0db, tools = 0xa0da. */
  int cargo_need_count[16];
  for (int g = 0; g < 16; ++g) {
    cargo_need_count[g] = ai_euro_s_6d8e_need[nation_id][g];
  }
  ColonizeTurnContext* ctx = ai_euro_s_5d04_ctx;
  if (ctx && ctx->units) {
    for (int i = 0; i < units_slot_end(ctx->units); ++i) {
      const ColonizeUnit* u = &ctx->units->units[i];
      if (!u->active || u->nation_id != nation_id) {
        continue;
      }
      const int dt = ai_euro_20e6_dos_type(ctx->units, u);
      if (dt > 0xc && dt < 0x13) {
        const int nh = units_holds_used(ctx->units, u->id);
        for (int h = 0; h < nh && h < COLONIZE_UNIT_CARGO_MAX; ++h) {
          const int g = u->hold_goods_type[h];
          if (g >= 0 && g < 16) {
            cargo_need_count[g]--;
          }
        }
      }
      if (dt == 2) {
        cargo_need_count[COLONIZE_CARGO_TOOLS]--;
      }
    }
  }
  for (int g = 0; g < 16; ++g) {
    out[g] = (int8_t)cargo_need_count[g]; /* DOS byte cells wrap */
  }
}

/*
 * DS:0xa0b8[nation] (`param_1 + -0x5f48`) — resolved 2026-09-07e from its
 * sole writer, the FUN_521d_6d8e prelude (raw 93109 zeroes it, raw
 * 93139-93141 bumps it): the number of this nation's colonies whose AI
 * byte `+0x1b` has bit 0x10 set — COLONIZE_COLONY_AI_NEEDS_COLONISTS.
 * (The only other reader, raw 87069 in 0a60, gates on the same "no
 * colonies OR nobody wants colonists" pair, which corroborates it.)
 * Replaces the old `inv->found_flags` construction-count stand-in.
 */
static int ai_euro_5d04_cb_colonies_wanting_colonists(int nation_id) {
  /* DS:0xa0b8, counted during the 5952 ticks through DS:0x8542. */
  return ai_goals_colonies_wanting(nation_id);
}

/*
 * DS:0x945a[nation] (`param_1 + -0x6ba6`) — resolved 2026-09-07e from the
 * census writer FUN_4962_0018 (raw 78147 zeroes it, raw 78167-78170 bumps
 * it): a NON-ship unit (`+0x3146` outside 0x0d..0x12) whose map x byte
 * `+0x3144` satisfies `x - nation == -0x14` is a unit standing on that
 * nation's Europe dock, so the byte is simply **how many land units this
 * nation currently has waiting in Europe**. It seeds `local_46`, the
 * "how badly does a departing ship need cargo" threshold, in the tail's
 * final loop. (Raw 77748 is the same tally under a different base.)
 */
static int ai_euro_5d04_cb_europe_land_units(int nation_id) {
  if (!ai_euro_s_5d04_ctx) {
    return 0;
  }
  /* 5d04 reads the earlier FUN_4962_0018 census. A dock recruit bought by
   * this same planning pass must not raise local_46 retroactively (fresh
   * 1586 DOS trace: DS:0x945a remains 0 while the new colonist boards). */
  if (nation_id >= 0 && nation_id < 4 &&
      ai_euro_s_5d04_ctx->ai_euro_dock_census_valid[nation_id]) {
    return ai_euro_s_5d04_ctx->ai_euro_dock_census[nation_id];
  }
  return ai_euro_europe_dock_land_units(ai_euro_s_5d04_ctx->units, nation_id);
}

Ai5d04HireScratch ai_euro_s_5d04_hire_scratch[4];

/* --- 5d04 hire-ladder tail: shared frame + stages ---------------------- */

/* Shared locals of the 86065-86561 hire ladder tail. DOS keeps them in one
 * stack frame across all three phases; the port threads the same frame
 * through this struct so the phases below are verbatim transcriptions with
 * no renaming (each stage aliases the fields back to their raw local names
 * on entry and writes the mutated ones back on exit). */
typedef struct Ai5d04HireTail {
  ColonizeTurnContext* ctx;
  int nation_id;
  const Ai5d04PlanningFlags* f;
  ColonizeCol1Nation* nat;
  const ColonizeCol1Stuff* stuff;
  Ai5d04HireScratch* hs;
  int turn;
  int difficulty;
  int woi;
  int dock_head_idx; /* DOS local_16 */
  int dock_artillery; /* DOS local_34 */
  int hire_mask; /* DOS local_8 */
  int has_any_colony;
  int unit_flag_bit5;
  int every_third_turn;
  int expand_signal;
  int tools_hire_mask; /* DOS local_28 */
  int hired_this_pass; /* DOS bVar9 */
  int tools_trained_this_pass; /* DOS bVar10 */
  int colony_demand_total; /* DOS local_24 */
  int demand_remaining; /* #1949: an improved nation's unmet colony demand, bought in turn with Dragoons */
  long fleet_reserve; /* #1893: gold kept back from recruits and cargo for a hull */
} Ai5d04HireTail;

/* TB-59 fix (not DOS): the surplus crosses kept past the threshold would push
 * DOS's base*crosses/(-1-needed) discount past the whole base (a free or
 * gold-paying recruit). Price at the threshold, the cheapest DOS reaches, and
 * spend the threshold on the buy (ai_euro_recruit_spend_crosses); DOS AI
 * recruits never touch the meter. */
static bool ai_euro_recruit_crosses_overflow(const ColonizeCol1Nation* nat) {
  return !dos_buggy_behavior() && nat->current_crosses > nat->needed_crosses;
}

static long ai_euro_recruit_price_crosses(const ColonizeCol1Nation* nat) {
  return ai_euro_recruit_crosses_overflow(nat) ? (long)nat->needed_crosses : (long)nat->current_crosses;
}

static void ai_euro_recruit_spend_crosses(ColonizeCol1Nation* nat) {
  if (ai_euro_recruit_crosses_overflow(nat)) {
    nat->current_crosses = (uint16_t)(nat->current_crosses - nat->needed_crosses);
  } else if (ai_euro_s_5d04_ctx && ai_euro_improved(ai_euro_s_5d04_ctx, ai_euro_s_5d04_nation)) {
    /* #1945: a recruit bought under the human's price rule empties the
     * meter as the human's does (europe_spend_crosses). */
    nat->current_crosses = 0;
  }
}

static void ai_euro_5d04_hire_tail_candidates(Ai5d04HireTail* t) {
  ColonizeTurnContext* ctx = t->ctx;
  const int nation_id = t->nation_id;
  const Ai5d04PlanningFlags* f = t->f;
  ColonizeCol1Nation* nat = t->nat;
  const ColonizeCol1Stuff* stuff = t->stuff;
  Ai5d04HireScratch* hs = t->hs;
  const int turn = t->turn;
  const int woi = t->woi;
  const int has_any_colony = t->has_any_colony;
  const int unit_flag_bit5 = t->unit_flag_bit5;
  const int every_third_turn = t->every_third_turn;
  int hire_mask = t->hire_mask;
  int tools_hire_mask = t->tools_hire_mask;
  int tools_trained_this_pass = t->tools_trained_this_pass;

  /* raw 86122-86306: two-pass candidate loop (local_3a = 0, 1). */
  for (int candidate_pass = 0; candidate_pass < 2; ++candidate_pass) { /* DOS local_3a */
    int idx = ai_euro_5d04_cb_list_iter_first(-1);
    while (idx >= 0) {
      int next_idx = idx;
      if (!woi) {
        const int skilled = ai_euro_5d04_cb_unit_is_skilled(idx);
        if (skilled >= 0) {
          const int gate = ai_euro_5d04_cb_profession_gate(ai_euro_5d04_cb_unit_profession(idx));
          int run_body = 0;
          if (gate == 0) {
            if (candidate_pass == 0) {
              run_body = 1;
            }
          } else if (candidate_pass != 0) {
            run_body = 1;
          }
          if (run_body) {
            if (ai_euro_5d04_cb_unit_dispatch_byte(idx) == 2) {
              tools_hire_mask |= hire_mask;
            }
            int handled = 0;
            if (ai_euro_5d04_cb_unit_dispatch_byte(idx) == 0 &&
                (!has_any_colony || (!unit_flag_bit5 && !every_third_turn))) {
              const int gate2 = ai_euro_5d04_cb_profession_gate(ai_euro_5d04_cb_unit_profession(idx));
              const int profession_gated = gate2 != 0; /* DOS local_c */
              /* raw 92658-92671. Two ways into the muskets training arm
               * (LAB_521d_6454):
               *   0xa0db <= 0  → only the LAB_521d_642a body;
               *   0xa0db >= 1  → RNG(0, local_c+1) == 0 trains outright,
               *                  and a MISS falls THROUGH into 642a (the
               *                  raw `goto LAB_521d_642a`) for a second
               *                  chance. That fall-through was missing
               *                  before 2026-09-07e. */
              int try_train = 0;
              int try_642a = 0;
              if (hs->a0cc[COLONIZE_CARGO_MUSKETS] <= 0) {
                try_642a = 1;
              } else if (dos_rng_range(ctx->rng, 0, profession_gated + 1) == 0) {
                try_train = 1;
              } else {
                try_642a = 1;
              }
              if (try_642a && hire_mask != 0 &&
                  dos_rng_range(ctx->rng, 0, profession_gated + 2) == 0 && turn > 99) {
                try_train = 1;
              }
              if (try_train) {
                /* LAB_521d_6454: tools-side training. */
                uint32_t musket_stock_cost = (uint32_t)(ai_euro_5d04_cb_price(COLONIZE_CARGO_MUSKETS) * 50); /* DOS local_1a */
                if (nat->musket_bank_lots != 0) {
                  musket_stock_cost = 0;
                }
                if (ai_euro_gold_free(ctx, nation_id) >= (long)musket_stock_cost && !f->cargo_short) {
                  if (nat->musket_bank_lots == 0) {
                    ai_euro_5d04_cb_set_pool_counter(0xf, 0x32);
                  } else {
                    nat->musket_bank_lots--;
                  }
                  europe_nation_gold_add(ctx->europe, ctx->col1, nation_id, -(long)musket_stock_cost);
                  ai_euro_5d04_cb_set_unit_dispatch_byte(idx, 1);
                  if (ai_euro_5d04_cb_profession_gate(ai_euro_5d04_cb_unit_profession(idx)) != 0) {
                    int swapped = 0x1c;
                    for (int j = 0; j < 3; ++j) {
                      if (ai_euro_5d04_cb_profession_gate(nat->recruit[j]) == 0) {
                        swapped = nat->recruit[j];
                        nat->recruit[j] = (uint8_t)ai_euro_5d04_cb_unit_profession(idx);
                        break;
                      }
                    }
                    ai_euro_5d04_cb_set_unit_profession(idx, swapped);
                  }
                  hire_mask = 0;
                  tools_trained_this_pass = 1;
                  hs->a0cc[COLONIZE_CARGO_MUSKETS]--;
                  if (f->has_college &&
                      dos_rng_range(
                        ctx->rng, 0,
                        stuff->unit_type_counts[nation_id][4] + stuff->unit_type_counts[nation_id][1]
                      ) <= stuff->veteran_teach_threshold[nation_id]) {
                    ai_euro_5d04_cb_set_unit_profession(idx, 0x15); /* Veteran Soldier */
                  }
                  uint32_t horse_stock_cost = (uint32_t)(ai_euro_5d04_cb_price(COLONIZE_CARGO_HORSES) * 50); /* DOS local_1a2 */
                  if (col1_nation_bank_4a(nat) > 0x31) {
                    horse_stock_cost = 0;
                  }
                  if (ai_euro_gold_free(ctx, nation_id) >= (long)horse_stock_cost) {
                    europe_nation_gold_add(ctx->europe, ctx->col1, nation_id, -(long)horse_stock_cost);
                    ai_euro_5d04_cb_set_unit_dispatch_byte(idx, 4);
                    if (col1_nation_bank_4a(nat) < 0x32) {
                      /* raw 92729-92733: DOS only calls FUN_291f_0c14(8,0x32)
                       * here — the old `= 0x32` write-back was invented. */
                      ai_euro_5d04_cb_set_pool_counter(8, 0x32);
                    } else {
                      col1_nation_bank_4a_set(nat, (uint16_t)(col1_nation_bank_4a(nat) - 0x32));
                    }
                  }
                  handled = 1;
                }
              }
              if (!handled && ai_euro_5d04_cb_unit_dispatch_byte(idx) == 0 &&
                  hire_mask - (int)stuff->unit_type_counts[nation_id][2] > 0 &&
                  dos_rng_range(ctx->rng, 0, 2) == 0 &&
                  tools_hire_mask == 0) {
                /* Tools-side (Pioneer) training, raw 92742-92783.
                 * raw 92745-92748: past turn 99 the arm is skipped whenever
                 * RNG(0,2) <= the nation's own Pioneer count
                 * (`param_1*0x13 + -0x6db2` = unit_type_counts[n][2]) — the
                 * more Pioneers already in the field, the less likely a new
                 * one. Fixed 2026-09-07e: the port read free_colonist_counts
                 * and inverted the sense.
                 * Both misses (raw 92749 and 92754) `goto LAB_521d_638a`,
                 * past the Missionary arm below; only the gold miss falls
                 * through to it (america resync 157: the port's extra
                 * Missionary rng(0,7) shifted the Dutch Merchantman's 4d2e
                 * draws by one; DOSBox LCG at its 20e6 entry). */
                if (turn > 99 && dos_rng_range(ctx->rng, 0, 2) <=
                                   (int)stuff->unit_type_counts[nation_id][2]) {
                  handled = 1;
                } else if (ai_euro_5d04_cb_profession_gate(ai_euro_5d04_cb_unit_profession(idx)) != 0 &&
                           dos_rng_range(ctx->rng, 0, 4) != 0) {
                  handled = 1;
                } else {
                  const uint32_t cost = (uint32_t)(ai_euro_5d04_cb_price(COLONIZE_CARGO_TOOLS) * 100);
                  if (ai_euro_gold_free(ctx, nation_id) >= (long)cost) {
                    europe_nation_gold_add(ctx->europe, ctx->col1, nation_id, -(long)cost);
                    ai_euro_5d04_cb_set_pool_counter(0xe, 100);
                    ai_euro_5d04_cb_set_unit_dispatch_byte(idx, 2);
                    tools_hire_mask = hire_mask;
                    hire_mask = 0;
                    tools_trained_this_pass = 1;
                    hs->a0cc[COLONIZE_CARGO_TOOLS]--;
                    handled = 1;
                  }
                }
              }
            }
            if (!handled && ai_euro_5d04_cb_unit_dispatch_byte(idx) == 0 &&
                stuff->unit_type_counts[nation_id][3] == 0 && turn > 0x32) {
              int proceed = 1;
              if (turn > 199) {
                /* DOS-LITERAL FUN_521d_5d04 raw 92785-92788: `iVar14 =
                 * FUN_281f_04d4(iVar19,0,3); if (iVar14 != 0) goto
                 * LAB_521d_638a;` — skip the arm unless the roll lands on 0. */
                proceed = dos_rng_range(ctx->rng, 0, 3) == 0;
              }
              if (proceed && (turn % 7) == 0) {
                if (ai_euro_5d04_cb_profession_gate(ai_euro_5d04_cb_unit_profession(idx)) == 0 ||
                    dos_rng_range(ctx->rng, 0, 7) == 0) {
                  ai_euro_5d04_cb_set_unit_dispatch_byte(idx, 3);
                  /* raw 92798-92799: DOS bumps `param_1*0x13 + -0x6db1`
                   * (= unit_type_counts[n][3], the Missionary row) right
                   * here, which is what stops a second Missionary in the
                   * same pass. Mirrored 2026-09-07e; the census pass
                   * recomputes the row from scratch next turn. */
                  if (ctx->col1->stuff.unit_type_counts[nation_id][3] < 0xff) {
                    ctx->col1->stuff.unit_type_counts[nation_id][3]++;
                  }
                }
              }
            }
          }
        }
      }
      next_idx = ai_euro_5d04_cb_list_iter_next(idx);
      idx = next_idx;
    }
  }

  t->hire_mask = hire_mask;
  t->tools_hire_mask = tools_hire_mask;
  t->tools_trained_this_pass = tools_trained_this_pass;
}

/* AI Artillery price (dos_bugs_ai.md DB-73): the Europe purchase price plus
 * FUN_38fd_4b50's +100 per Artillery the nation already bought. */
COLONIZE_INTERNAL uint32_t ai_euro_5d04_artillery_price(const ColonizeCol1Nation* nat) {
  return (uint32_t)(europe_purchase_price(UNITS_KIND_ARTILLERY) + (int)nat->artillery_count * 100);
}

/* DOS-LITERAL FUN_521d_5d04 asm 521d:68d3-68f3 (recruit, raw 92869-92871) and
 * 521d:6a9c-6ab8 (horses, raw 92947-92949): `price += diff*price*10 / -100`
 * where IMUL keeps AX only and the *10 is 16-bit SHL/ADD before CWD / IDIV, so
 * the product wraps at int16 and past 32767 turns the discount into a
 * surcharge (port_bugs.md #1479). */
COLONIZE_INTERNAL int ai_euro_5d04_late_discount(int difficulty, uint32_t price) {
  return (int16_t)(difficulty * (int16_t)price * 10) / -100;
}

/* MOD_AI_IMPROVEMENTS #1945 (not DOS): an improved nation's dock recruit
 * climbs with recruits bought, as the human's does, on a gradient that eases
 * with difficulty: 140 + 20 a recruit at Discoverer (the human's own), down
 * to 60 + 6 at Viceroy, linear between (user, 2026-11-29). Crosses discount
 * it toward a fifth, the human's rule (europe_compute_recruit_passage)
 * without its 100 floor. */
static long ai_euro_improved_recruit_passage(const ColonizeCol1Nation* nat, int difficulty) {
  const int d = difficulty < 0 ? 0 : difficulty > 4 ? 4 : difficulty;
  const long base = 140 - 20 * d + (long)nat->recruit_count * (40 - 7 * d) / 2;
  const long floor_val = base / 5;
  if (nat->current_crosses > nat->needed_crosses) {
    return floor_val;
  }
  const long price = base - (base - floor_val) * (long)nat->current_crosses / ((long)nat->needed_crosses + 1);
  return price < 10 ? 10 : price;
}

/* raw 92863-92871: the armed recruit's price, muskets included unless the
 * nation banks a lot. */
static uint32_t ai_euro_5d04_soldier_price(const ColonizeCol1Nation* nat, int difficulty, int turn) {
  const int base2 = (((int)nat->recruit_count + 7) * 2 - (difficulty & 0xfe)) * 10;
  const long extra =
    ((long)base2 * ai_euro_recruit_price_crosses(nat)) / (-1L - (long)nat->needed_crosses);
  uint32_t price = (uint32_t)(base2 + extra);
  if (ai_euro_s_5d04_ctx && ai_euro_improved(ai_euro_s_5d04_ctx, ai_euro_s_5d04_nation)) {
    price = (uint32_t)ai_euro_improved_recruit_passage(nat, difficulty); /* #1945 */
  }
  if (nat->musket_bank_lots == 0) {
    price += (uint32_t)(ai_euro_5d04_cb_price(COLONIZE_CARGO_MUSKETS) * 50);
  }
  if (turn > 99) {
    price += (uint32_t)ai_euro_5d04_late_discount(difficulty, price);
  }
  return price;
}

/* raw 92858-92982: one armed recruit of the colony-demand loop (the return
 * is DOS bVar8_2); `demand_remaining` is DOS local_42. */
static int ai_euro_5d04_colony_demand_buy(Ai5d04HireTail* t, int* demand_remaining) {
  ColonizeTurnContext* ctx = t->ctx;
  const int nation_id = t->nation_id;
  ColonizeCol1Nation* nat = t->nat;
  const ColonizeCol1Stuff* stuff = t->stuff;
  const Ai5d04PlanningFlags* f = t->f;
  const int turn = t->turn;
  const int difficulty = t->difficulty;
  int bought_this_iteration = 0;
  uint32_t recruit_price = ai_euro_5d04_soldier_price(nat, difficulty, turn); /* DOS local_38b */
  if (ai_euro_gold_free(ctx, nation_id) >= (long)recruit_price + t->fleet_reserve) {
    const int slot = dos_rng_range(ctx->rng, 0, 2);
    const int cand = ai_euro_5d04_cb_dock_pop_candidate(nat->recruit[slot]);
    if (cand < 0) {
      return 0;
    }
    const int cdisp = ai_euro_5d04_cb_unit_dispatch_byte(cand);
    int extra_cost = 0;
    if (cdisp == 1 || cdisp == 4) {
      if (nat->musket_bank_lots == 0) {
        extra_cost = ai_euro_5d04_cb_price(COLONIZE_CARGO_MUSKETS) * -50;
        ai_euro_5d04_cb_market_volume(COLONIZE_CARGO_MUSKETS, 50, 0); /* FUN_291f_0a2e */
      } else {
        nat->musket_bank_lots++;
      }
    } else if (cdisp == 2) {
      /* raw 92892 `FUN_291f_09ea(0xe)`: the tools rebate is the SELL quote
       * (FUN_38fd_0040), where the musket arm above reads 0c3e = BUY. */
      extra_cost = ai_euro_5d04_cb_sell_price(COLONIZE_CARGO_TOOLS) * -100;
      ai_euro_5d04_cb_market_volume(COLONIZE_CARGO_TOOLS, 100, 0); /* FUN_291f_0a2e */
    } else if (cdisp == 5) {
      ai_euro_5d04_cb_set_unit_dispatch_byte(cand, 4);
    }
    recruit_price += (uint32_t)extra_cost;
    if (ai_euro_5d04_cb_unit_dispatch_byte(cand) != 4) {
      ai_euro_5d04_cb_set_unit_dispatch_byte(cand, 1);
      if (ai_euro_5d04_cb_profession_gate(ai_euro_5d04_cb_unit_profession(cand)) != 0) {
        int swapped = 0x1c;
        for (int j = 0; j < 3; ++j) {
          if (ai_euro_5d04_cb_profession_gate(nat->recruit[j]) == 0) {
            swapped = nat->recruit[j];
            nat->recruit[j] = (uint8_t)ai_euro_5d04_cb_unit_profession(cand);
            break;
          }
        }
        ai_euro_5d04_cb_set_unit_profession(cand, swapped);
      }
    }
    /* int32 view: a tools/musket rebate can take the uint32 price below
     * 0, and DOS's 32-bit subtract then credits (wraps) instead. */
    europe_nation_gold_add(ctx->europe, ctx->col1, nation_id, -(long)(int32_t)recruit_price);
    ai_euro_recruit_spend_crosses(nat);
    if (nat->musket_bank_lots == 0) {
      ai_euro_5d04_cb_set_pool_counter(0xf, 0x32);
    } else {
      nat->musket_bank_lots--;
    }
    if (f->has_college && ai_euro_5d04_cb_unit_profession(cand) != 0x15) {
      const int roll4 = dos_rng_range(
        ctx->rng, 0,
        stuff->unit_type_counts[nation_id][4] + stuff->unit_type_counts[nation_id][1]
      );
      if (roll4 <= (int)stuff->veteran_teach_threshold[nation_id]) {
        ai_euro_5d04_cb_set_unit_profession(cand, 0x15);
      }
    }
    uint32_t horse_stock_cost = (uint32_t)(ai_euro_5d04_cb_price(COLONIZE_CARGO_HORSES) * 50); /* DOS local_1a3 */
    if (turn > 99) {
      horse_stock_cost += (uint32_t)ai_euro_5d04_late_discount(difficulty, horse_stock_cost);
    }
    if (col1_nation_bank_4a(nat) > 0x31) {
      horse_stock_cost = 0;
    }
    /* DOS bug, reproduced in DOS mode only (docs/tolerated_dos_bugs_ai.md TB-21):
     * the Dragoon upgrade and the horse bank run even when the nation
     * could not pay. Fixed under !dos_buggy_behavior() (both inside the
     * gate, as the training arm raw 92721-92735 has them). */
    const bool paid_horses = ai_euro_gold_free(ctx, nation_id) >= (long)horse_stock_cost;
    if (paid_horses) {
      europe_nation_gold_add(ctx->europe, ctx->col1, nation_id, -(long)horse_stock_cost);
    }
    if (paid_horses || dos_buggy_behavior()) {
      ai_euro_5d04_cb_set_unit_dispatch_byte(cand, 4);
      if (col1_nation_bank_4a(nat) < 0x32) {
        ai_euro_5d04_cb_set_pool_counter(8, 0x32);
      } else {
        col1_nation_bank_4a_set(nat, (uint16_t)(col1_nation_bank_4a(nat) - 0x32));
      }
    }
    (void)ai_euro_5d04_refill_pool_slot(slot); /* FUN_38fd_46d4 */
    t->hired_this_pass = 1;
    bought_this_iteration = 1;
    /* DS:0x5238[type] is indexed by the DOS @UNIT code, not by an OpenCol
     * pool index — translate as every other consumer of the dispatch
     * byte does (fixed 2026-09-09; the raw index only happened to agree
     * on a NAMES-ordered pool). */
    (*demand_remaining) -= ai_euro_5d04_dos_type_space(ctx->units,
                                            ai_euro_5d04_cb_unit_dispatch_byte(cand));
  }
  return bought_this_iteration;
}

static void ai_euro_5d04_hire_tail_colony_demand(Ai5d04HireTail* t) {
  ColonizeTurnContext* ctx = t->ctx;
  const int nation_id = t->nation_id;
  const Ai5d04PlanningFlags* f = t->f;
  ColonizeCol1Nation* nat = t->nat;
  const int turn = t->turn;
  const int woi = t->woi;
  const int dock_head_idx = t->dock_head_idx;
  const int dock_artillery = t->dock_artillery;
  const int has_any_colony = t->has_any_colony;
  const int unit_flag_bit5 = t->unit_flag_bit5;
  const int every_third_turn = t->every_third_turn;

  /* raw 92810-92982: colony demand vs. purchase loop. `local_24` is read
   * by the departing-ship loop (raw 93020) whether or not this block
   * runs; DOS leaves it unset when skipped. The port starts it at 0
   * instead: docs/dos_bugs_ai.md DB-5. */
  int colony_demand_total = 0;
  int colony_demand_base = ai_euro_5d04_cb_colony_demand_query(dock_head_idx, 4); /* DOS local_22 */
  if (woi) {
    colony_demand_base += ai_euro_5d04_cb_colony_demand_query(dock_head_idx, 0xc);
  }
  if (colony_demand_base != 0 && !f->cargo_short &&
      (!has_any_colony || (!unit_flag_bit5 && !every_third_turn && !woi))) {
    colony_demand_total = ai_euro_5d04_cb_colony_demand_query(dock_head_idx, 0xe);
    int demand_remaining = colony_demand_total - colony_demand_base; /* DOS local_42 */
    if (turn > 0x50) {
      /* OVL14 0x67be-0x67f7: +0x49 (lots) and +0x4a (raw), not +0x48. */
      while ((uint32_t)(nat->musket_bank_lots + 1) < (uint32_t)col1_nation_bank_4a(nat) / 50) {
        col1_nation_bank_4a_set(nat, (uint16_t)(col1_nation_bank_4a(nat) - 50));
        nat->musket_bank_lots++;
      }
      while ((uint32_t)col1_nation_bank_4a(nat) / 50 + 1 < (uint32_t)nat->musket_bank_lots) {
        nat->musket_bank_lots--;
        col1_nation_bank_4a_set(nat, (uint16_t)(col1_nation_bank_4a(nat) + 50));
      }
    }
    if (dock_artillery == 0 && colony_demand_total > 5) {
      /* DOS raw 92834: local_38 = (10 - difficulty) * 100 from turn 40 on and
       * unset before (dos_bugs_ai.md DB-73). Port (user 2026-11-03): the AI
       * pays the Europe purchase price, 500 + 100 per Artillery the nation
       * already bought (FUN_38fd_4b50's nation+0x1e escalation), and the buy
       * bumps that counter. */
      uint32_t adj = ai_euro_5d04_artillery_price(nat);
      if (nat->king_grace_counter != 0) {
        nat->king_grace_counter--;
        adj = 0;
      }
      if (ai_euro_gold_free(ctx, nation_id) >= (long)adj && ai_euro_5d04_cb_goal_trigger(0xb, nation_id, nation_id - 0x14, nation_id - 0x14) >= 0) {
        demand_remaining--;
        europe_nation_gold_add(ctx->europe, ctx->col1, nation_id, -(long)adj);
        if (nat->artillery_count < 0xffff) {
          nat->artillery_count++;
        }
      }
    }
    /* MOD_AI_IMPROVEMENTS #1949 (not DOS): an improved nation's buys wait
     * for the hire tail, which alternates them with the Dragoon buy. */
    if (ai_euro_improved(ctx, nation_id)) {
      t->demand_remaining = demand_remaining;
    } else {
      int buy_guard = 0;
      while (++buy_guard <= 64 && ai_euro_5d04_colony_demand_buy(t, &demand_remaining) && demand_remaining >= 1) {
      }
    }
  }

  t->colony_demand_total = colony_demand_total;
}

static void ai_euro_5d04_hire_tail_departing_ships(Ai5d04HireTail* t) {
  ColonizeTurnContext* ctx = t->ctx;
  const int nation_id = t->nation_id;
  const Ai5d04PlanningFlags* f = t->f;
  ColonizeCol1Nation* nat = t->nat;
  const int turn = t->turn;
  const int has_any_colony = t->has_any_colony;
  const int expand_signal = t->expand_signal;
  const int colony_demand_total = t->colony_demand_total;
  const int tools_hire_mask = t->tools_hire_mask;
  int hired_this_pass = t->hired_this_pass;
  const int tools_trained_this_pass = t->tools_trained_this_pass;

  /* raw 92983-93070: the departing-ship loop — sell/bank the hold, then
   * top the hull up with the cargo its colonies most want.
   * raw 92983-92988: `local_46` = DS:0x945a[nation] (land units this
   * nation has waiting in Europe) + the turn parity bit — real since
   * 2026-09-07e, was a hard 0. It is the bar a cargo's demand cell has to
   * clear before the ship buys 100 of it, so the more colonists are
   * queued on the dock, the pickier the ship gets about goods. */
  const int seed46 = ai_euro_5d04_cb_europe_land_units(nation_id);
  int cargo_demand_bar = seed46 + ((turn & 1) != 0); /* DOS local_46 */
  /* MOD_AI_IMPROVEMENTS (#1867): DOS buys 100 of every cargo each third
   * turn (expand_signal) whatever the colonies hold; pt7g France bought
   * 3500 muskets and 2900 tools in 128 turns that sat in store. An improved
   * nation buys on demand only, and not a cargo its colonies already hold
   * 50 a colony of. */
  const bool improved = ai_euro_improved(ctx, nation_id);
  const int buy_any = expand_signal && !improved;
  int held[COLONIZE_CARGO_COUNT] = {0};
  int held_colonies = 0;
  /* #1889: colonies banking hammers short of tools (the DOS cell counts only
   * empty stocks, less one per Pioneer, and the held cap counts a hoarder). */
  int tools_short_n = improved ? ai_euro_tools_short_colonies(ctx, nation_id) : 0;
  int muskets_short_n = improved ? ai_euro_muskets_short_colonies(ctx, nation_id) : 0;
  if (improved && ctx->colonies) {
    for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
      const ColonizeColony* c = &ctx->colonies->colonies[i];
      if (c->active && c->nation_id == nation_id) {
        ++held_colonies;
        for (int k = 0; k < COLONIZE_CARGO_COUNT; ++k) {
          held[k] += c->stock[k];
        }
      }
    }
  }
  /* raw 93036/93050 `local_40 + -0x5f34` = DS:0xa0cc[16], the per-cargo
   * demand table 6d8e rebuilds just before calling 5d04 — the same cells
   * the hire arms decrement as 0xa0db / 0xa0da (muskets / tools). */
  int8_t* cargo_demand = t->hs->a0cc;
  int matched;
  /* Remember ships handled during this pass while rescanning the dock. */
  uint8_t departed[COLONIZE_UNITS_MAX];
  memset(departed, 0, sizeof(departed));
  int restarts = 0;
  do {
    matched = 0;
    if (++restarts > COLONIZE_UNITS_MAX) {
      break;
    }
    int idx2 = ai_euro_5d04_cb_list_iter_first(-1);
    while (!matched && idx2 >= 0) {
      const ColonizeUnit* ship2 = ai_euro_5d04_cb_unit(idx2);
      const int flags3148 = (ship2 && ship2->col1_flags15 & 0x80) ? 0x80 : 0; /* damaged */
      const int dispatch2 = ai_euro_5d04_cb_unit_dispatch_byte(idx2);
      if (idx2 < COLONIZE_UNITS_MAX && !departed[idx2] &&
          ((flags3148 & 0x80) == 0 || dispatch2 == 0x0b) &&
          dispatch2 > 0xc && dispatch2 < 0x13) {
        departed[idx2] = 1;
        /* raw 92996: a ship leaving Europe drops its colony binding
         * (`+0x314a` = col1_origin, 0xff = unbound). Ported 2026-09-07e —
         * the 4393 pick and the 20e6 arrival gate both read this byte. */
        {
          ColonizeUnit* wship = ai_euro_5d04_cb_unit(idx2);
          if (wship) {
            wship->col1_origin = 0xff;
          }
        }
        /* unload/sell loop over hold 0 (raw `while (unit+0x3150 != 0)`).
         * DS:0x8dc4 (units_last_hold_amount) is the global every 0aec ->
         * 317c removal rewrites with the removed amount: the musket branch's
         * own lots write (raw 93004) is overwritten by its 0aec, and the
         * horse branch banks the horse amount 0aec just left there. */
        for (int guard = 0; guard < COLONIZE_UNIT_CARGO_MAX + 1; ++guard) {
          const int kind = ai_euro_5d04_cb_reward_case(idx2);
          if (kind < 0) {
            break;
          }
          if (kind == COLONIZE_CARGO_MUSKETS) {
            const int v = ai_euro_5d04_cb_reward_value(idx2);
            nat->musket_bank_lots = (uint8_t)(nat->musket_bank_lots + (v + 0x31) / 0x32);
            ai_euro_5d04_cb_reward_ack(idx2);
          } else if (kind == COLONIZE_CARGO_HORSES) {
            ai_euro_5d04_cb_reward_ack(idx2);
            col1_nation_bank_4a_set(
              nat, (uint16_t)(col1_nation_bank_4a(nat) + units_last_hold_amount)
            );
          } else {
            const int sold = ai_euro_5d04_cb_sell_hold0(idx2);
            if (sold <= 0) {
              break; /* nothing left to remove */
            }
          }
        }
        if (hired_this_pass && units_ship_capacity(ctx->units, ship2->id) == colony_demand_total) {
          hired_this_pass = 0;
          matched = 1;
          ai_euro_5d04_cb_unit_exhaust(idx2);
        } else {
          for (int p = 15; p >= 0; --p) {
            /* raw: break when 0x5237[type] (capacity) == unit+0x3150 (cargo). */
            const ColonizeUnit* sh = ai_euro_5d04_cb_unit(idx2);
            const int cap = units_ship_capacity(ctx->units, sh->id);
            /* Goods-only, as every +0x3150 read at raw 93020-93039 is
             * (port_bugs.md #530 side lead; same finding as #527): a passenger
             * never occupies a DOS hold, so a transport carrying colonists
             * still buys cargo here. */
            const int used = units_holds_used(ctx->units, sh->id);
            /* MOD_AI_IMPROVEMENTS #1881 (not DOS): cargo_short (a small fleet)
             * sent every improved hull home empty; discard-campaign Spain
             * bought no tools in 60 turns and could equip no Pioneer. An
             * improved hull still buys tools, and muskets for colonies short
             * of defenders (#1923). */
            if (cap == used || (f->cargo_short && !improved) || !has_any_colony) {
              break;
            }
            const bool short_buy = (p == COLONIZE_CARGO_TOOLS && tools_short_n > 0) ||
                                   (p == COLONIZE_CARGO_MUSKETS && muskets_short_n > 0); /* #1923 */
            if (f->cargo_short && p != COLONIZE_CARGO_TOOLS && !short_buy) {
              continue;
            }
            /* MOD_AI_IMPROVEMENTS #1903 (not DOS): an improved hull buys only
             * Europe imports (horses, trade goods, tools, muskets), never New
             * World goods its colonies grow or make for less. */
            if (improved && p != COLONIZE_CARGO_HORSES && p < COLONIZE_CARGO_TRADE_GOODS) {
              continue;
            }
            if ((cargo_demand_bar <= (int)cargo_demand[p] || buy_any || short_buy) &&
                ((!tools_trained_this_pass && tools_hire_mask == 0) || (cap - used > 2 || buy_any)) &&
                (short_buy || !(improved && held[p] >= 50 * held_colonies))) {
              /* raw 93041-93046 (bug #1029): gold gate is price * DS:0x8dc4,
               * the last hold removal anywhere (DOSBox 1591: a French unload
               * left 100, so the Dutch hull with a boycotted hold bought
               * nothing), not the literal 100 bought below.
               * DOS bug, reproduced in DOS mode only (docs/tolerated_dos_bugs_ai.md TB-25);
               * fixed under !dos_buggy_behavior() as price * 100. */
              const int gate_qty = dos_buggy_behavior() ? units_last_hold_amount : 100;
              /* #1893: only tools a colony's build waits on, and muskets
               * for its defenders (#1923), dip into the gold kept back for
               * a cargo hull. */
              const long keep = short_buy ? 0 : t->fleet_reserve;
              if (ai_euro_gold_free(ctx, nation_id) >= (long)ai_euro_5d04_cb_price(p) * gate_qty + keep) {
                ai_euro_5d04_cb_apply_bump(idx2, p, 100);
                cargo_demand[p]--; /* raw 93050 */
                held[p] += 100;
                /* #1897: a lot for each short colony, not one a visit; a
                 * musket lot arms two (#1923). */
                int* short_n = p == COLONIZE_CARGO_TOOLS ? &tools_short_n : &muskets_short_n;
                *short_n -= short_buy ? (p == COLONIZE_CARGO_TOOLS ? 1 : 100 / UNITS_EQUIP_MUSKETS) : 0;
                p += short_buy && *short_n > 0;
              }
            }
          }
          ai_euro_5d04_cb_unit_exhaust(idx2);
          matched = 1;
        }
      }
      idx2 = ai_euro_5d04_cb_list_iter_next(idx2);
    }
  } while (matched);

  t->hired_this_pass = hired_this_pass;
}

/* MOD_AI_IMPROVEMENTS #1891 (not DOS): an improved nation with no Scout
 * mounts a non-expert colonist waiting on its Europe dock (a Seasoned Scout
 * first) once a village no Scout has visited, or a rumour, lies seen on a
 * land mass it has a colony on. DOS makes Scouts only from colonies past
 * 101 horses and the wanted size, and the all-AI replays had scouted 0-5 of
 * some 75 villages by turn 51. */
static void ai_euro_improved_scout_buy(ColonizeTurnContext* ctx, int nation_id) {
  if (!ai_euro_improved(ctx, nation_id) || !ctx->units || !ctx->colonies || !ctx->map) {
    return;
  }
  const int scout_ti = units_kind_type_index(ctx->units, UNITS_KIND_SCOUT);
  ColonizeUnit* pick = NULL;
  for (int i = 0; i < units_slot_end(ctx->units); ++i) {
    ColonizeUnit* u = &ctx->units->units[i];
    if (!u->active || u->nation_id != nation_id) {
      continue;
    }
    if (u->type_index == scout_ti) {
      return;
    }
    const int prof = u->profession;
    if (ai_euro_in_europe(u->x, u->y) && u->aboard_ship_id < 0 &&
        units_type_kind(units_type(ctx->units, u->type_index)) == UNITS_KIND_COLONIST &&
        (prof == UNITS_JOB_COLONIST || prof == UNITS_JOB_SCOUT || prof == UNITS_JOB_SERVANT ||
         prof == UNITS_JOB_CRIMINAL || prof == UNITS_JOB_NONE) &&
        (!pick || prof == UNITS_JOB_SCOUT)) {
      pick = u;
    }
  }
  const int cost = ai_euro_5d04_cb_price(COLONIZE_CARGO_HORSES) * UNITS_EQUIP_HORSES;
  if (!pick || scout_ti < 0 || ai_euro_gold_free(ctx, nation_id) < (long)cost) {
    return;
  }
  bool wanted = false;
  for (int i = 0; i < COLONIZE_COLONIES_MAX && !wanted; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    int tx = 0;
    int ty = 0;
    wanted = c->active && c->nation_id == nation_id &&
             ai_euro_scout_target(ctx, nation_id, c->x, c->y, -1, -1, NULL, 0, &tx, &ty, NULL, NULL);
  }
  if (!wanted) {
    return;
  }
  europe_nation_gold_add(ctx->europe, ctx->col1, nation_id, -(long)cost);
  ai_euro_5d04_cb_sync_gold();
  ai_euro_5d04_cb_market_volume(COLONIZE_CARGO_HORSES, UNITS_EQUIP_HORSES, 1);
  units_set_type_keep_spent(ctx->units, pick, scout_ti);
  pick->horses = UNITS_EQUIP_HORSES;
}

/* MOD_AI_IMPROVEMENTS #1932 (not DOS): an improved nation short of guns
 * (ai_euro_improved_artillery_wanted) buys one Artillery a turn in Europe
 * at the escalating purchase price, when the purse holds it past the hull
 * reserve. Colony builds alone left it 3 guns a nation at t300. */
static void ai_euro_improved_artillery_buy(Ai5d04HireTail* t) {
  ColonizeTurnContext* ctx = t->ctx;
  const int nation_id = t->nation_id;
  ColonizeCol1Nation* nat = t->nat;
  if (t->woi || !ai_euro_improved_artillery_wanted(ctx, nation_id)) {
    return;
  }
  const uint32_t price = ai_euro_5d04_artillery_price(nat);
  if (ai_euro_gold_free(ctx, nation_id) < (long)price + t->fleet_reserve ||
      ai_euro_5d04_cb_goal_trigger(0xb, nation_id, nation_id - 0x14, nation_id - 0x14) < 0) {
    return;
  }
  europe_nation_gold_add(ctx->europe, ctx->col1, nation_id, -(long)price);
  if (nat->artillery_count < 0xffff) {
    nat->artillery_count++;
  }
  ai_euro_5d04_cb_sync_gold();
}

/* MOD_AI_IMPROVEMENTS #1931 (not DOS): DOS's AI pays its armed recruits from
 * the treasury bump and the musket bank, which an improved nation does
 * without, so all-AI Viceroy t300 it fielded 28 armed units to DOS's 47. A
 * nation below its standing army (ai_euro_improved_army_target) buys one
 * Dragoon a turn from its recruit pool at the AI recruit price plus the
 * dock price of 50 muskets and 50 horses, when the purse holds that past
 * the hull reserve. A Veteran Soldier is taken first, then a non-expert,
 * then a Seasoned Scout (hired mounted, so no horses are bought);
 * experts are left for the colonies unless every slot holds one, when the
 * cheapest to train on the dock goes (#1943: a pool of three experts
 * otherwise blocks the buy for good, which #1942's kinder Viceroy pool made
 * common). */
static int ai_euro_improved_army_buy(Ai5d04HireTail* t) {
  ColonizeTurnContext* ctx = t->ctx;
  const int nation_id = t->nation_id;
  ColonizeCol1Nation* nat = t->nat;
  if (t->woi || !ai_euro_improved_army_short(ctx, nation_id)) {
    return 0;
  }
  int slot = -1;
  int slot_rank = 0;
  for (int j = 0; j < 3; ++j) {
    const int prof = nat->recruit[j];
    const int rank = prof == UNITS_JOB_SOLDIER ? 3
                     : ai_euro_5d04_cb_profession_gate(prof) == 0 ? 2
                     : prof == UNITS_JOB_SCOUT ? 1 : 0;
    if (rank > slot_rank) {
      slot = j;
      slot_rank = rank;
    }
  }
  if (slot < 0) {
    long cheapest = LONG_MAX;
    slot = 0;
    for (int j = 0; j < 3; ++j) {
      /* @JOB column 4 = dock training price; -1 (untrainable) sorts last */
      const char* s = reports_names_field("JOB", nat->recruit[j], 3);
      const long p = s ? strtol(s, NULL, 10) : -1;
      if (p > 0 && p < cheapest) {
        cheapest = p;
        slot = j;
      }
    }
  }
  /* a Seasoned Scout is hired mounted (0718 type 5): no horses to buy */
  const bool scout = nat->recruit[slot] == UNITS_JOB_SCOUT;
  const int horse_cost = scout ? 0 : ai_euro_5d04_cb_price(COLONIZE_CARGO_HORSES) * UNITS_EQUIP_HORSES;
  const long price = (long)ai_euro_5d04_soldier_price(nat, t->difficulty, t->turn) + horse_cost;
  if (slot < 0 || ai_euro_gold_free(ctx, nation_id) < price + t->fleet_reserve) {
    return 0;
  }
  const int cand = ai_euro_5d04_cb_dock_pop_candidate(nat->recruit[slot]);
  if (cand < 0) {
    return 0;
  }
  ai_euro_5d04_cb_set_unit_dispatch_byte(cand, 4);
  europe_nation_gold_add(ctx->europe, ctx->col1, nation_id, -price);
  ai_euro_recruit_spend_crosses(nat);
  if (nat->musket_bank_lots == 0) {
    ai_euro_5d04_cb_set_pool_counter(COLONIZE_CARGO_MUSKETS, UNITS_EQUIP_MUSKETS);
  } else {
    nat->musket_bank_lots--;
  }
  if (!scout) {
    ai_euro_5d04_cb_set_pool_counter(COLONIZE_CARGO_HORSES, UNITS_EQUIP_HORSES);
  }
  (void)ai_euro_5d04_refill_pool_slot(slot);
  ai_euro_5d04_cb_sync_gold();
  return 1;
}

/* MOD_AI_IMPROVEMENTS #1944 (not DOS): an expert is worth this many random
 * dock recruits, in quarters (2.25: a little more than two). The two are
 * priced in turn, so the pair cost x 9/8 is weighed against the expert. */
#define AI_EURO_EXPERT_RECRUITS_X4 9

/* An improved nation's dock recruit price (#1945). */
static long ai_euro_improved_recruit_price(const ColonizeTurnContext* ctx, const ColonizeCol1Nation* nat) {
  return ai_euro_improved_recruit_passage(nat, (int)ctx->col1->head.difficulty);
}

/* #1946: how much use a pool slot's recruit is: an expert for a job colonists
 * work without the skill (more for more), then any other expert, a Free
 * Colonist, a Servant, a Criminal. */
static int ai_euro_improved_recruit_use(int prof, const int* need, const int* have) {
  if (prof >= 0 && prof <= COLONIZE_PROF_TEACHER && need[prof] > have[prof]) {
    return 10 + need[prof] - have[prof];
  }
  if (ai_euro_5952_job_is_expert(prof)) {
    return 3;
  }
  return prof == COLONIZE_PROF_INDENTURED ? 1 : prof == COLONIZE_PROF_CRIMINAL ? 0 : 2;
}

/* Recruit pool slot `slot` at `price`; 1 when the unit was made. */
static int ai_euro_improved_recruit_slot(ColonizeTurnContext* ctx, int nation_id, int slot, long price) {
  ColonizeCol1Nation* nat = &ctx->col1->nation[nation_id];
  if (ai_euro_5d04_cb_dock_pop_candidate(nat->recruit[slot]) < 0) {
    return 0;
  }
  europe_nation_gold_add(ctx->europe, ctx->col1, nation_id, -price);
  ai_euro_recruit_spend_crosses(nat);
  (void)ai_euro_5d04_refill_pool_slot(slot);
  return 1;
}

void ai_euro_improved_brewster_pick(const ColonizeTurnContext* ctx, int nation_id) {
  if (!ctx || !ctx->col1_ok || !ctx->col1 || nation_id < 0 || nation_id > 3 ||
      !ai_euro_improved(ctx, nation_id) ||
      !founding_fathers_nation_has(ctx->col1, nation_id, FF_WILLIAM_BREWSTER)) {
    return;
  }
  ColonizeCol1Nation* nat = &ctx->col1->nation[nation_id];
  int need[COLONIZE_PROF_TEACHER + 1];
  int have[COLONIZE_PROF_TEACHER + 1];
  (void)ai_euro_improved_job_need(ctx, nation_id, need, have);
  int slot = 1;
  for (int j = 0; j < 3; ++j) {
    if (ai_euro_improved_recruit_use(nat->recruit[j], need, have) >
        ai_euro_improved_recruit_use(nat->recruit[slot], need, have)) {
      slot = j;
    }
  }
  const uint8_t pick = nat->recruit[slot];
  nat->recruit[slot] = nat->recruit[1];
  nat->recruit[1] = pick;
}

int ai_euro_improved_recruit_instead(
  ColonizeTurnContext* ctx, int nation_id, int profession, long expert_price, long keep
) {
  if (!ctx || !ctx->col1_ok || !ctx->col1 || !ctx->units || nation_id < 0 || nation_id > 3) {
    return -1;
  }
  ColonizeCol1Nation* nat = &ctx->col1->nation[nation_id];
  ColonizeTurnContext* const saved_ctx = ai_euro_s_5d04_ctx;
  const int saved_nation = ai_euro_s_5d04_nation;
  ai_euro_s_5d04_ctx = ctx;
  ai_euro_s_5d04_nation = nation_id;
  int result = -1;
  const long price = ai_euro_improved_recruit_price(ctx, nat);
  int wanted = -1;
  for (int j = 0; j < 3 && price > 0 && price < expert_price; ++j) {
    if (nat->recruit[j] == profession) {
      wanted = j;
    }
  }
  if (wanted >= 0) {
    /* The expert wanted is in the pool for less than his training. */
    result = ai_euro_gold_free(ctx, nation_id) - price >= keep
               ? ai_euro_improved_recruit_slot(ctx, nation_id, wanted, price) : 0;
  } else if (price > 0) {
    /* The second recruit pays what the first leaves: one more bought, the
     * crosses spent. The expert's worth is the pair's cost, plus an eighth. */
    ColonizeCol1Nation after = *nat;
    ai_euro_recruit_spend_crosses(&after);
    if (after.recruit_count < 180) {
      after.recruit_count++;
    }
    const long pair = price + ai_euro_improved_recruit_price(ctx, &after);
    if (expert_price * 8 > pair * AI_EURO_EXPERT_RECRUITS_X4) {
      int need[COLONIZE_PROF_TEACHER + 1];
      int have[COLONIZE_PROF_TEACHER + 1];
      (void)ai_euro_improved_job_need(ctx, nation_id, need, have);
      result = 0;
      while (result < 2) {
        const long p = ai_euro_improved_recruit_price(ctx, nat);
        if (ai_euro_gold_free(ctx, nation_id) - p < keep) {
          break;
        }
        int slot = 0;
        for (int j = 1; j < 3; ++j) {
          if (ai_euro_improved_recruit_use(nat->recruit[j], need, have) >
              ai_euro_improved_recruit_use(nat->recruit[slot], need, have)) {
            slot = j;
          }
        }
        const int prof = nat->recruit[slot];
        if (!ai_euro_improved_recruit_slot(ctx, nation_id, slot, p)) {
          break;
        }
        if (prof >= 0 && prof <= COLONIZE_PROF_TEACHER) {
          have[prof]++;
        }
        result++;
      }
    }
  }
  ai_euro_s_5d04_ctx = saved_ctx;
  ai_euro_s_5d04_nation = saved_nation;
  return result;
}

/*
 * Raw 86065-86561 — Europe hire ladder + profession/reward tail. DOS is one
 * function body whose locals thread across all three phases in one scope;
 * the port keeps that single frame in `Ai5d04HireTail` and hands it to the
 * three stage functions above, each of which aliases the fields back to
 * their raw local names so the transcriptions stay verbatim. `goto` labels
 * below are abbreviated from the raw `LAB_521d_XXXX` names so this can be
 * cross-checked against the decompile directly. First-draft quality —
 * this is a large, dense transcription; expect bugs in the deep nested
 * arithmetic even where the shape is right, same standard the rest of
 * this project's large first-pass ports were held to.
 */
static void ai_euro_5d04_hire_ladder_tail(
  ColonizeTurnContext* ctx, int nation_id, const Ai5d04PlanningFlags* f
) {
  if (!ctx || !ctx->col1 || nation_id < 0 || nation_id >= 4) {
    return;
  }
  ColonizeCol1Nation* nat = &ctx->col1->nation[nation_id];
  const ColonizeCol1Head* head = &ctx->col1->head;
  const ColonizeCol1Stuff* stuff = &ctx->col1->stuff;
  const int turn = (int)head->turn;
  const int difficulty = (int)head->difficulty;
  const int woi = head->game_options.woi != 0;
  Ai5d04HireScratch* hs = &ai_euro_s_5d04_hire_scratch[nation_id];
  ai_euro_s_5d04_ctx = ctx;
  ai_euro_s_5d04_nation = nation_id;
  ai_euro_5d04_cb_colony_needs(nation_id, hs->a0cc);

  /* Raw 92569-92578: no Artillery on the Europe dock + colonies needing
   * muskets → buy one (purchase table entry 0, 500 gold), re-query. */
  int dock_head_idx = ai_euro_5d04_cb_list_iter_first(0x0c);
  int dock_artillery = ai_euro_5d04_cb_artillery_on_dock(dock_head_idx);
  if (dock_artillery == 0 && !woi && hs->a0cc[COLONIZE_CARGO_MUSKETS] > 0 &&
      dos_rng_range(ctx->rng, 0, 3) == 0 && !f->cargo_short &&
      stuff->ship_cargo_totals[nation_id] > 4) {
    (void)ai_euro_5d04_propose_ship_buy(ctx, nation_id, 0);
    dock_head_idx = ai_euro_5d04_cb_list_iter_first(0x0c);
    dock_artillery = ai_euro_5d04_cb_artillery_on_dock(dock_head_idx);
  }

  /* raw 86076-86084: local_8 = per-nation hire-mask; bVar8 = any unit in
   * the 0xc list whose dispatch byte falls outside the ship range. */
  int hire_mask = ai_euro_5d04_cb_nation_hire_mask(nation_id);
  int dock_has_non_ship_unit = 0; /* DOS bVar8 */
  {
    int idx = dock_head_idx;
    while (idx >= 0) {
      const int dispatch = ai_euro_5d04_cb_unit_dispatch_byte(idx);
      if (dispatch < 0xd || dispatch > 0x12) {
        dock_has_non_ship_unit = 1;
      }
      idx = ai_euro_5d04_cb_list_iter_next(idx);
    }
  }

  /* raw 86085-86092: fresh local booleans — DOS reuses the same stack
   * slots `bVar21`/`bVar22`/`bVar23`/`bVar24` for a NEW meaning here,
   * unrelated to the gate-cascade flags of the same raw names earlier in
   * the function; fresh C names to avoid confusion with `f->*`. */
  const int every_third_turn = (turn % 3) == 0;
  /* raw 92589 (asm 521d:6273-627c) tests unit+0x3148 bit 0x20 of the list
   * walk's cursor [BP-0x42], which is always negative there (the loop only
   * exits on it), so DOS reads unit -1: DS:0x3148 - 0x1c = DS:0x312c. That is
   * the DS:0x2f76 terrain record of class 27 (Mountains) at +6, its Sugar
   * yield, 0 in NAMES.TXT; the DOSBox-X state vr4528 holds the
   * record 03 06 07 02 18 00 00 .. at DS:0x3126. So the bit is never set and
   * 0 is what DOS computes, not a stand-in. Which unit was meant cannot be
   * recovered. */
  const int unit_flag_bit5 = 0;
  const int has_any_colony = stuff->colony_counts[nation_id] != 0;
  /* raw 92595 `-0x5f48` = DS:0xa0b8[nation] — own colonies flagged
   * NEEDS_COLONISTS. Real since 2026-09-07e (was `inv->found_flags`). */
  const int colonies_want_colonists = ai_euro_5d04_cb_colonies_wanting_colonists(nation_id);
  const int expand_signal = has_any_colony && (unit_flag_bit5 || every_third_turn);
  /* MOD_AI_IMPROVEMENTS #1893 (not DOS): a nation short of cargo hulls keeps
   * a Merchantman's price back from recruits until the planning pass buys one. */
  const EuropePurchaseOption* merchantman = europe_purchase_option_at(2);
  const long fleet_reserve =
    (merchantman && ai_euro_improved_fleet_short(ctx, nation_id)) ? (long)merchantman->gold : 0;

  /* raw 92592-92625: gold-spend recruit-slot swap (Europe recruit price
   * falls with accumulated crosses: base + base*crosses/(-1-needed)). */
  /* asm 521d:6283-62d1: local_4 (expand_signal) is forced 0 when
   * colony_counts == 0, then the gate is a flat AND; the Ghidra
   * `!bVar24 ||` short-circuit is not in the asm (the a0b8 - 9408 >=
   * 9298>>1 compare runs with zero colonies too). */
  /* MOD_AI_IMPROVEMENTS #1874 (not DOS): cargo_short is a fleet-size proxy;
   * with nobody waiting on the dock the fleet is keeping up (pt7h: England
   * held off recruiting from t450 on with an empty dock). */
  const int recruit_cargo_short = f->cargo_short && !ai_euro_improved(ctx, nation_id);
  /* MOD_AI_IMPROVEMENTS #1947 (not DOS): an improved nation repeats the
   * swap up to 4 times a turn, each recruit counting as one more spare
   * colonist against the colonies' want, the price and purse re-read each
   * time; its own fresh recruits on the dock do not stop the next. */
  const int swap_cap = ai_euro_improved(ctx, nation_id) ? 4 : 1;
  for (int swapped = 0; swapped < swap_cap; ++swapped) {
    /* #1974: nor while the dock holds more than the fleet carries */
    if (!woi && (swapped > 0 || !dock_has_non_ship_unit) && !recruit_cargo_short && !expand_signal &&
        ai_euro_improved_dock_overflow(ctx, nation_id) == 0 &&
        colonies_want_colonists - (int)stuff->free_colonist_counts[nation_id] - swapped >=
          (stuff->colony_counts[nation_id] >> 1)) {
      const int base = ((int)nat->recruit_count - difficulty + 7) * 20;
      const long scaled =
        ((long)base * ai_euro_recruit_price_crosses(nat)) / (-1L - (long)nat->needed_crosses);
      /* raw 92601 reads `-0x6bf0` = census_pop_proxy, not free_colonist_counts
       * (fixed 2026-09-07e — the same −0x6bf0/−0x6bf8 mix-up the ladder gate
       * had before 2026-09-07d). */
      int reserve = ((int)stuff->census_pop_proxy[nation_id] * 30 - turn) * 2;
      /* MOD_AI_IMPROVEMENTS #1948 (not DOS): an improved nation keeps no
       * population reserve back from this recruit (100 census pop at t200
       * held 5600 gold over a ~200 recruit). */
      if (reserve < 0 || ai_euro_improved(ctx, nation_id)) {
        reserve = 0;
      }
      /* asm 521d:6320-6332: local_38 and local_38 + reserve are 16-bit words,
       * CWD-extended and compared signed (JG/JL on the high word) to gold. */
      const int16_t recruit_swap_price =
        ai_euro_improved(ctx, nation_id) ? (int16_t)ai_euro_improved_recruit_passage(nat, difficulty) /* #1945 */
                                         : (int16_t)(scaled + base); /* DOS local_38 */
      if (ai_euro_gold_free(ctx, nation_id) >= (int32_t)(int16_t)(recruit_swap_price + reserve) + fleet_reserve) {
        europe_nation_gold_add(ctx->europe, ctx->col1, nation_id, -recruit_swap_price);
        ai_euro_recruit_spend_crosses(nat);
        const int slot = dos_rng_range(ctx->rng, 0, 2); /* nat->recruit[3] */
        const int candidate = ai_euro_5d04_cb_dock_pop_candidate(nat->recruit[slot]);
        if (candidate < 0) {
          break;
        }
        (void)ai_euro_5d04_refill_pool_slot(slot); /* FUN_38fd_46d4 */
        dock_head_idx = candidate;
      } else {
        break;
      }
    } else {
      break;
    }
  }

  int tools_hire_mask = 0;
  int hired_this_pass = 0;   /* "a hire/train happened this pass" */
  int tools_trained_this_pass = 0;  /* "tools-side training happened" */

  Ai5d04HireTail tail = {
    .ctx = ctx,
    .nation_id = nation_id,
    .f = f,
    .nat = nat,
    .stuff = stuff,
    .hs = hs,
    .turn = turn,
    .difficulty = difficulty,
    .woi = woi,
    .dock_head_idx = dock_head_idx,
    .dock_artillery = dock_artillery,
    .hire_mask = hire_mask,
    .has_any_colony = has_any_colony,
    .unit_flag_bit5 = unit_flag_bit5,
    .every_third_turn = every_third_turn,
    .expand_signal = expand_signal,
    .tools_hire_mask = tools_hire_mask,
    .hired_this_pass = hired_this_pass,
    .tools_trained_this_pass = tools_trained_this_pass,
    .colony_demand_total = 0,
    .fleet_reserve = fleet_reserve
  };
  ai_euro_5d04_hire_tail_candidates(&tail);
  ai_euro_5d04_hire_tail_colony_demand(&tail);
  ai_euro_improved_scout_buy(ctx, nation_id);
  ai_euro_improved_artillery_buy(&tail);
  /* #1947: up to 4 Dragoons a turn while the army is short and the purse
   * holds; #1949: taking turns with the colony-demand armed recruits. */
  int demand_open = tail.demand_remaining >= 1;
  for (int k = 0, guard = 0; guard < 64 && (demand_open || k < 4); ++guard) {
    if (demand_open) {
      demand_open = ai_euro_5d04_colony_demand_buy(&tail, &tail.demand_remaining) && tail.demand_remaining >= 1;
    }
    if (k < 4) {
      k = ai_euro_improved_army_buy(&tail) ? k + 1 : 4;
    }
  }
  (void)ai_euro_improved_preacher_train(ctx, nation_id); /* #1969 */
  (void)ai_euro_improved_surplus_train(ctx, nation_id); /* #1908 */
  ai_euro_5d04_hire_tail_departing_ships(&tail);
}

/*
 * FUN_521d_5d04 — full port, orchestrator (structural 2026-08-19, fully
 * live 2026-09-07d). Mirrors the raw function's own top-level order:
 * treasury bump → gate cascade (with the WoI Man-O-War seizure) → naval
 * gold floors (raw 92476-92505 — applied in DOS, so applied here) →
 * ship-buy candidate ladder with real FUN_521d_5c3c purchases (raw
 * 92533-92567) → hire-ladder tail, itself gated on raw 92568
 * `bought-a-ship || has-ships`.
 */
/* Returns 1 when the raw body's early `return;` fired (ship-buy ladder abort
 * — reachable since the naval-threat crumbs went live 2026-09-07); the live
 * caller must then skip its thin hire matrix too, as DOS skips the whole
 * hire ladder. */
static int ai_euro_5d04_nation_planning_structural(ColonizeTurnContext* ctx, int nation_id) {
  if (!ctx || !ctx->col1 || nation_id < 0 || nation_id >= 4) {
    return 0;
  }
  /* MOD_AI_IMPROVEMENTS 4.6 G1 / 4.5 G2 (not DOS): no free gold, no gold
   * topped up to a ship's price; the ladder buys only what the purse holds. */
  const bool improved = ai_euro_improved(ctx, nation_id);
  if (!improved) {
    ai_euro_5d04_treasury_bump(ctx, nation_id);
  }
  const Ai5d04PlanningFlags f = ai_euro_5d04_compute_flags(ctx, nation_id);
  if (!improved) {
    ai_euro_5d04_apply_naval_gold_floors(ctx, nation_id, &f);
  }
  int abort_early = 0;
  int candidate = ai_euro_5d04_ship_buy_ladder(ctx, nation_id, &f, &abort_early);
  if (abort_early) {
    return 1;
  }
  /* #1893: a Galleon, or a Merchantman when that is all the purse holds. */
  if (candidate == 0 && ai_euro_improved_fleet_short(ctx, nation_id)) {
    candidate = ai_euro_5d04_propose_ship_buy(ctx, nation_id, 3) ||
                ai_euro_5d04_propose_ship_buy(ctx, nation_id, 2);
  }
  /* Raw 92568 `if (local_3e != 0 || !bVar21)`: a shipless nation that
   * bought nothing skips the whole hire tail. DOS zeroes local_3e only inside
   * the ladder gate (raw 92536); when the gate is skipped (WoI, or a ship
   * count over the threshold) it reads an unset stack word. The port reads 0
   * there (port_bugs.md #1649, dos_bugs_ai.md DB-92). */
  if (candidate != 0 || !f.no_ships) {
    ai_euro_5d04_hire_ladder_tail(ctx, nation_id, &f);
  }
  return 0;
}

void ai_euro_nation_planning(ColonizeTurnContext* ctx, int nation_id) {
  if (!ctx || !ctx->col1_ok || !ctx->col1 || nation_id < 0 || nation_id >= 4) {
    return;
  }
  /*
   * T3.1 (2026-08-27): the structural 5d04 orchestrator is the live entry.
   * 2026-09-07d: fully real — naval gold floors applied, FUN_521d_5c3c
   * Europe purchases live (the thin ship-buy ladder that used to sit below
   * is retired; the DOS ladder + Artillery dock buy cover it).
   *
   * 2026-09-07e: the OpenCol-shaped hire matrix that used to run *after* the
   * orchestrator is RETIRED (~765 lines). It was an invention, not a port:
   * a `hire_cost = 200 + 25*difficulty` treasury gate, a Europe-dock expert
   * ladder keyed on NAMES display strings (tools/blacksmith/food/fisherman/
   * carpenter/lumberjack/ore/gunsmith/missionary/scout/elder/preacher/
   * teacher/craft), `units_find_type("Dragoon"/"Veteran Soldier"/...)`
   * war preferences, a wagon goods-load ladder and `inv->*_short` cargo
   * stand-ins — none of which exists in FUN_521d_5d04.
   *
   * DOS's own hire matrix is the raw 92568-93070 tail, ported in
   * `ai_euro_5d04_hire_ladder_tail` and called from the orchestrator:
   *   - Artillery dock buy when none is in Europe and colonies want muskets;
   *   - the recruit-slot swap priced off accumulated crosses;
   *   - the two-pass (unskilled-first, skilled-second) Europe-dock loop that
   *     turns Colonists into Soldiers (50 muskets) → Dragoons (50 horses),
   *     Pioneers (100 tools) or a Missionary, each with its own DS gate;
   *   - the recruit-buy loop that fills the departing hull;
   *   - the departure loop that sells/banks the inbound hold and tops the
   *     hull up from the DS:0xa0cc per-cargo demand table.
   * The orchestrator's return value still carries the raw 92541/92547 early
   * `return;` (ship-buy abort), which now simply ends the pass.
   */
  ai_euro_improved_lift_boycotts(ctx, nation_id); /* #1982 */
  (void)ai_euro_5d04_nation_planning_structural(ctx, nation_id);
}
