/*
 * Euro AI — FUN_521d_20e6 land band: type cache, tile improvement/roads, explorer/patrol/village/labor arms, wander + move-scoring gate, attack
 *
 * Split out of ai_euro.c (2026-09-23) verbatim; shared symbols are declared
 * in ai_euro_internal.h. See ai_euro.c for the dispatcher entry point.
 *
 * Sections:
 *   FUN_521d_20e6 type tables + live catalog cache
 *   FUN_5952_035e colony-tick tile improvement (raw 94402-94551) + road connect
 *   20e6 prologue, continent queries, explorer flag, patrol / surplus recall arms
 *   20e6 village + labor arms, land explore scan, attack term
 *   20e6 wander step, border park, ship far-roam, ring hop
 *   20e6 treasure cash-in, 47b9 dead end, wagon origin walk, 457e HS cadence
 *   ai_euro_move_scoring_gate, ai_euro_try_attack
 */

#include "core/internal.h"
#include "core/ai_euro.h"

#include "core/ai.h"
#include "core/ai_contact.h"
#include "core/ai_diplo.h"
#include "core/sound.h"
#include "core/ai_king.h"
#include "core/ai_popup.h"
#include "core/ai_goals.h"
#include "core/assets.h"
#include "core/ai_euro_internal.h"
#include "core/ai_internal.h"
#include "core/colony.h"
#include "core/colony_craft.h"
#include "core/colony_yield.h"
#include "core/colony_production.h"
#include "core/col1_save.h"
#include "core/combat_strength.h"
#include "core/dos_rng.h"
#include "core/dos_buggy.h"
#include "core/europe.h"
#include "core/founding_fathers.h"
#include "core/map.h"
#include "core/pioneer_plan.h"
#include "core/popup_msg.h"
#include "core/reports.h"
#include "core/reports_names.h"
#include "core/units.h"
#include "core/units_combat.h"
#include "core/combat_analysis.h"
#include "core/units_internal.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int ai_euro_land_own_coastal_on(const ColonizeTurnContext* ctx, int nation, int cid);
static bool ai_euro_land_inland_site_ok(const ColonizeTurnContext* ctx, int nation, int cid, int x, int y);

/*
 * port_bugs.md #655: DS:0x5236 (@UNIT column 4, ATTACK) and DS:0x523d (@UNIT
 * column 12, the capability bit-string) are now catalog fields
 * (ColonizeUnitType.attack / .cap_bits, units_load_types). These two
 * NAMES.TXT-default tables are kept ONLY as the fallback for a pool whose
 * types did not come from a real NAMES.TXT load (hand-built test pools —
 * see ai_euro_20e6_dos_type's own -1 fallback comment); the live tables
 * below (s_20e6_type_combat_live / s_20e6_type_flags_live), refreshed from
 * the loaded catalog once per dispatcher turn, are read first.
 */
static const uint8_t k_20e6_type_combat[AI_20E6_TYPE_COUNT] = {
  /* NAMES.TXT @UNIT column 4 = ATTACK (DS:0x5236), same column the live
   * cache reads (t->attack); port_bugs.md #668 (was the DEFENSE column). */
  0, 2, 0, 0, 3, 1, 5, 5, 6, 4, 0, 7, 0, 0, 0, 0, 8, 16, 24, 1, 2, 2, 3
};
/*
 * DS:0x523d unit-type capability flags = NAMES.TXT @UNIT trailing bit-string
 * read MSB-first (Brave "00111000" → 0x38, the value quiet_brave_scoring.c
 * independently cites for type 19 — that match is the confirmation).
 */
static const uint8_t k_20e6_type_flags[AI_20E6_TYPE_COUNT] = {
  0x40, 0x1c, 0x40, 0x20, 0x3c, 0x64, 0x1c, 0x1c, 0x1c, 0x1c, 0x00, 0x18,
  0x00, 0xa2, 0x82, 0x82, 0x01, 0x81, 0x81, 0x38, 0x38, 0x38, 0x38
};

/*
 * port_bugs.md #655: live per-DOS-row cache of ColonizeUnitType.attack / .cap_bits
 * from the loaded catalog, refreshed once per dispatcher turn
 * (ai_euro_20e6_refresh_type_cache, called from ai_euro_dispatcher_turn — the
 * same per-nation-turn boundary that zeroes the other 20e6 file-local
 * latches). Indexed by DOS row (units_type_dos_code == ColonizeUnitKind),
 * which is what every ai_euro_20e6_dos_type() caller already produces.
 * `ai_euro_s_20e6_type_cache_valid` bit *i* means row i had a matching catalog entry
 * this refresh; unset rows fall back to the NAMES.TXT-default tables above
 * (hand-built test pools with no real @UNIT load never set any bit).
 */
static uint8_t s_20e6_type_combat_live[AI_20E6_TYPE_COUNT];
static uint8_t s_20e6_type_flags_live[AI_20E6_TYPE_COUNT];
uint32_t ai_euro_s_20e6_type_cache_valid;

void ai_euro_20e6_refresh_type_cache(const ColonizeUnitPool* units) {
  ai_euro_s_20e6_type_cache_valid = 0;
  if (!units) {
    return;
  }
  const int n = units->type_count < COLONIZE_UNIT_TYPES_MAX ? units->type_count : COLONIZE_UNIT_TYPES_MAX;
  for (int i = 0; i < n; ++i) {
    const ColonizeUnitType* t = &units->types[i];
    /* Only a units_load_types-stamped entry (kind_plus1 > 0) actually
     * parsed a real @UNIT column 12 bit-string / column 4 attack value;
     * a hand-built test pool (ai_fixture-style, kind_plus1 left 0, cap_bits
     * left at its zero-init) resolves a DOS row through the name fallback
     * (units_type_dos_code -> units_name_kind) but carries no real
     * cap_bits/attack data, so it must not overwrite the NAMES.TXT-default
     * fallback table below. */
    if (t->kind_plus1 <= 0) {
      continue;
    }
    const int row = units_type_dos_code(t);
    if (row < 0 || row >= AI_20E6_TYPE_COUNT) {
      continue;
    }
    s_20e6_type_combat_live[row] = (uint8_t)t->attack;
    s_20e6_type_flags_live[row] = t->cap_bits;
    ai_euro_s_20e6_type_cache_valid |= (1u << (unsigned)row);
  }
}
/*
 * DS:0x2f79 terrain record +3 (terrain_yields.md "DS:0x2f76 terrain-class
 * record", decoded 2026-08-21 from 20 dump instances) — colony-site
 * desirability per neighbour tile, added by the explorer far-probe ring.
 */
static const uint8_t k_20e6_terr_site_byte[32] = {
  2, 2, 4, 4, 4, 4, 2, 2, 3, 1, 3, 3, 3, 3, 1, 1, 3, 1, 3, 3, 3, 3, 1, 1, 0, 3, 0, 2, 2, 0, 0, 0
};

/* ===== FUN_5952_035e colony-tick tile improvement (raw 94402-94551) ===== */

/*
 * DS:0x2f76 terrain record +0x3 ("colony-site desirability per tile",
 * docs/terrain_yields.md) is `k_20e6_terr_site_byte` above — FUN_5952_035e
 * raw 94417 reads the same column (`*(byte *)(class * 0x10 + 0x2f79)`) as the
 * base improvement value of a candidate work plot.
 */
/* DS:0x97b2 @RESOURCE site column (shared with FUN_682a_000c). */
static int ai_euro_5952_resource_site_byte(const ColonizeMsgCatalog* names, int resource) {
  return ai_goals_resource_site_byte(names, resource);
}

/*
 * FUN_281f_030c(p1, euro) = FUN_15dc_00e0: the int16 at DS:0x5b1c +
 * (p1 * 0x27 + euro) * 2, i.e. indian[p1].alarm_by_player[euro] for p1 0..7
 * (Indian records at DS:0x5ad6, stride 0x4e). A caller passing a nation id
 * 4..11 reads indian[4..7] for 4..7 and runs off the block into the colony
 * array (DS:0x5d46 = 0x5ad6 + 8 * 0x4e, stride 0xca) for 8..11.
 * A negative offset would land in the dwelling array below the Indian records;
 * only FUN_5bfb_0182's swapped (euro - 4, tribe nation) read made one, and the
 * port no longer reproduces it (docs/dos_bugs.md DB-101), so it reads 0.
 * The colony bytes come from the col1 snapshot, which can lag the live
 * colonies within a turn.
 */
int ai_euro_5952_alarm_word(const ColonizeCol1Save* col1, int p1, int euro) {
  if (!col1) {
    return 0;
  }
  /* `euro` is whatever word the caller hands over: a nation 0..3, or the
   * 5952 cascade's local_1b0 (-1 after a neighbour scan that ended on an
   * unowned tile; America seed-100 save 58: the Wagon Train arm reads tribe
   * 7's +0x44 word, 0, and builds the wagon). */
  long off = ((long)p1 * 0x27 + euro) * 2 + 0x46; /* from DS:0x5ad6 */
  const uint8_t* b;
  if (off < 0) {
    return 0;
  } else if (off + 1 <(long)(COLONIZE_COL1_INDIAN_COUNT * sizeof(ColonizeCol1Indian))) {
    b = (const uint8_t*)col1->indian + off;
  } else {
    off -= (long)(COLONIZE_COL1_INDIAN_COUNT * sizeof(ColonizeCol1Indian));
    const long ci = off / (long)sizeof(ColonizeCol1Colony);
    const long fo = off % (long)sizeof(ColonizeCol1Colony);
    if (!col1->colony || ci >= (long)col1->head.colony_count ||
        fo + 1 >= (long)sizeof(ColonizeCol1Colony)) {
      return 0;
    }
    b = (const uint8_t*)&col1->colony[ci] + fo;
  }
  return (int)(int16_t)(uint16_t)(b[0] | (b[1] << 8));
}

/* `layer2 & 0x0a` (FUN_281f_0754): road OR settlement on the tile. */
static int ai_euro_5952_tile_road_or_settlement(const ColonizeWorldMap* map, int x, int y) {
  return (map_tile_has_road(map, x, y) || map_tile_has_city(map, x, y)) ? 0x0a : 0;
}

/* DOS `colony+0x70[plot]` -> `FUN_281f_0c0e` (FUN_15eb_0e18): the field job of
 * the colonist working this plot, or -1 when the plot is unworked. */
static int ai_euro_5952_plot_job(const ColonizeColony* col, int plot) {
  for (int i = 0; i < col->colonist_count && i < COLONIZE_COLONY_POP_MAX; ++i) {
    if (!col->colonists[i].active) {
      continue;
    }
    if (colonies_colonist_tile(col, i) == plot) {
      return col->colonists[i].field_job;
    }
  }
  return -1;
}

/* MOD_AI_IMPROVEMENTS (#1907, not DOS): a road pays only on forest, Hills or
 * Mountains, or under a Fur Trapper / Lumberjack / Ore or Silver Miner. */
static bool ai_euro_improved_road_pays(int cls, int job) {
  return (cls >= 8 && cls <= 0x17) || cls == 27 || cls == 28 ||
    (job >= COLONIZE_JOB_FUR_TRAPPER && job <= COLONIZE_JOB_SILVER_MINER);
}

/* MOD_AI_IMPROVEMENTS 4.2: the Pioneer job the improve arm posts on ring plot
 * `ti` at (tx,ty) — the phantom's plow/road choice, the forest reserve, no
 * dead plow on Hills/Mountains, and no road that pays nothing (#1907) — or 0. */
static uint8_t ai_euro_improved_plot_action(
  const ColonizeTurnContext* ctx, const ColonizeColony* col, int ti, int tx, int ty
) {
  const int cls_p = map_dos_terr_class_at(ctx->map, tx, ty);
  const int forest_p = cls_p >= 8 && cls_p <= 0x17;
  const int no_road = ai_euro_5952_tile_road_or_settlement(ctx->map, tx, ty) == 0;
  const int unplowed = !map_tile_is_plowed(ctx->map, tx, ty);
  const int job = ai_euro_5952_plot_job(col, ti);
  int plow = 0;
  if (forest_p && (col->ai_flags & COLONIZE_COLONY_AI_WANTS_PIONEER_CLEAR) != 0) {
    plow = 1;
  } else if (job >= 0 && job < 4 && unplowed) {
    plow = 1;
  } else if (!(job > 3 && no_road) && !(cls_p < 2 || cls_p > 7)) {
    plow = unplowed;
  }
  if (plow && forest_p && ai_euro_forest_keep(ctx, col, tx, ty)) {
    plow = 0; /* the reserve: a road, never a clear */
  }
  /* pt2 P4: Hills and Mountains take no plow; a posted one is dropped as
   * dead at the next act and re-posted every turn, idling the Pioneers. */
  bool clearing = false;
  if (plow && !units_pioneer_tile_can_clear_or_plow(ctx->map, tx, ty, &clearing)) {
    plow = 0;
  }
  if (plow) {
    return clearing ? PIONEER_PLAN_CLEAR : PIONEER_PLAN_PLOW;
  }
  return (no_road && ai_euro_improved_road_pays(cls_p, job)) ? PIONEER_PLAN_ROAD : 0;
}

/* MOD_AI_IMPROVEMENTS (not DOS): the Pioneer job for the colony's own tile.
 * Its food is 2 under forest, 3 cleared, 4 plowed (colony_yield_town_commons),
 * and the DOS improve arm only scans the ring, so 88% of AI colonies kept a
 * forest centre (42 runs at t300). A forest with a special resource (Game,
 * Beaver, ...) stays. 0 = nothing to post. */
static uint8_t ai_euro_improved_centre_action(const ColonizeTurnContext* ctx, const ColonizeColony* col) {
  bool clearing = false;
  if (ai_euro_pjob_listed(col->nation_id, col->x, col->y) ||
      !units_pioneer_tile_can_clear_or_plow(ctx->map, col->x, col->y, &clearing)) {
    return 0;
  }
  if (clearing && map_dos_resource_at(ctx->map, col->x, col->y) != -1) {
    return 0;
  }
  return clearing ? PIONEER_PLAN_CLEAR : PIONEER_PLAN_PLOW;
}

/* MOD_AI_IMPROVEMENTS #1936 (not DOS): ring plots already plowed or roaded,
 * or with a Pioneer job posted. A cleared forest leaves no mark (the clear
 * only rewrites the terrain type), so it counts once it is plowed; a road
 * the inter-colony connect laid across the ring counts too. */
static int ai_euro_improved_plot_count(const ColonizeTurnContext* ctx, const ColonizeColony* col, int ring) {
  int n = 0;
  for (int ti = 0; ti < ring; ++ti) {
    int dx = 0;
    int dy = 0;
    if (!colonies_field_tile_delta(ti, &dx, &dy)) {
      continue;
    }
    const int tx = col->x + dx;
    const int ty = col->y + dy;
    n += map_tile_is_plowed(ctx->map, tx, ty) || ai_euro_5952_tile_road_or_settlement(ctx->map, tx, ty) != 0 ||
         ai_euro_pjob_listed(col->nation_id, tx, ty);
  }
  return n;
}

/*
 * The colony DS:0x8542 holds after a phantom Pioneer's road (TB-14): FUN_479b_0526
 * rebinds it to the colony nearest the road of ANY nation (FUN_281f_0614 filter
 * -1, raw 76902). dos_bugs_ai.md DB-64: a human-controlled colony is never taken
 * (the AI tick rewrote its jobs and build, playtest C3-O3); the ticking colony
 * keeps the charge and the rest of the tick.
 */
COLONIZE_INTERNAL ColonizeColony* ai_euro_0614_payer(
  const ColonizeTurnContext* ctx, ColonizeColony* col
) {
  ColonizeColony* r = g_units_pioneer_0614_colony;
  if (!r || !dos_buggy_behavior()) { /* TB-14: fixed, the ticking colony pays */
    return col;
  }
  if (ctx->col1 && r->nation_id >= 0 && r->nation_id <= 3 &&
      ctx->col1->player[r->nation_id].control == 0) {
    return col;
  }
  return r;
}

/*
 * DOS-LITERAL FUN_5952_035e raw 94402-94551 (clean body
 * original_sources_annotated/ai/colony_tick_5952_035e.md:919-1027) — the AI's
 * ONLY tile-improvement arm. It runs inside the colony tick, not on a unit:
 * DOS picks the best work plot, spawns a *phantom* colonist on it
 * (`FUN_291f_0a20` = `FUN_478c_002c`, type DS:0x524e), stamps `+0x315a = 99`
 * so the very next work tick completes, calls the real Pioneer body
 * (`FUN_291f_01c2` = `FUN_479b_01a6` clear/plow, or `FUN_291f_0216` =
 * `FUN_479b_0526` road), then undoes the phantom (`FUN_291f_0a06` =
 * `FUN_478c_00d0`). On success the colony pays 20 tools and `+0x8c` resets.
 *
 * Entry gate, raw 94402: `(colony+0x1b & 0x80) && local_16 && turn % 7 != 0`.
 * `local_16` is seeded at raw 93978 as `colony+0xb6 > 0x13`, i.e. 20+ tools in
 * stock. The `turn % 7 == 0` alternative (raw 94389-94400, the inter-colony
 * road-connect helper FUN_5952_0000 at raw 93589+) and the 20-tool purchase
 * block at raw 94370-94388 are the two sibling arms, ported as
 * ai_euro_5952_tools_supply_and_connect (port_bugs.md #640/#641), which runs
 * immediately before this one.
 *
 * Scoring, per ring plot (raw 94406-94469):
 *   filters: FUN_281f_0302 interior, FUN_281f_0768 not ocean/sea-lane,
 *            FUN_15eb_23f2 blocked mask == 0 (colonies_plot_blocked_mask);
 *   base   : terrain +0x3 byte, replaced by the @RESOURCE byte on a special;
 *   if NOT (wants-clear && class 8..0x17):
 *       worked plot whose job's improvement is missing doubles the value
 *       (job < 4 -> looks for plowed 0x40, job >= 4 -> looks for road 0x0a);
 *       a plot that has BOTH road and plow is skipped outright;
 *     else (forest on a wants-clear colony): value doubles;
 *   tribal claim (the DS:0x8d9e 5x5 table, FUN_15eb_26e4): penalty
 *       `-(alarm - 4)`, doubled on a special resource, doubled again when the
 *       continent carries Indian settlements (DS:0x95f2 bit 0) and no wagon
 *       train is homed here — and the plot is skipped entirely unless the
 *       colony wants a clear; finally doubled when the purse is under 2000
 *       gold, halved otherwise. `value -= penalty`.
 *   best wins, `>=` (DOS seeds `local_16e = 0xffff` = -1 as a signed 16-bit).
 */
void ai_euro_5952_improve_best_plot(
  ColonizeTurnContext* ctx, ColonizeColony* col, int* out_improvement_owner, int* out_best_plot
) {
  if (out_best_plot) {
    *out_best_plot = -1;
  }
  if (!ctx || !ctx->map || !ctx->colonies || !col || !col->active) {
    return;
  }
  const int nation = col->nation_id;
  if (nation < 0 || nation >= 4) {
    return;
  }
  const int turn = (ctx->turn_number && *ctx->turn_number) ? (int)*ctx->turn_number : 0;
  if ((col->ai_flags & COLONIZE_COLONY_AI_WANTS_PIONEER_WORK) == 0) {
    return; /* raw 94402: colony+0x1b & 0x80 */
  }
  const bool improved = ai_euro_improved(ctx, nation);
  if (ai_euro_5952_tools_latch == 0 && !improved) {
    /* raw 94403 local_16: the tick latch (seeded at raw 93978, set by the
     * Pioneer join 94261 and the tools buy 94385, never lowered), not the
     * live stock — the equip arm may have taken the tools since
     * (port_bugs.md #1653). */
    return;
  }
  if (turn % 7 == 0) {
    return; /* raw 94403: that turn belongs to the road-connect helper */
  }
  const ColonizeWorld w = world_from_turn_ctx(ctx);
  const int wants_clear = (col->ai_flags & COLONIZE_COLONY_AI_WANTS_PIONEER_CLEAR) != 0;
  const int colony_cid = map_continent_id_at(ctx->map, col->x, col->y);
  const int presence = ai_euro_20e6_presence_95f2(ctx, nation, colony_cid);
  const long purse = ai_euro_gold_free(ctx, nation); /* #1917 */
  const int ring = colonies_work_plot_count(ctx->colonies, col);
  if (improved) {
    const uint8_t centre = ai_euro_improved_centre_action(ctx, col);
    if (centre != 0) {
      ai_euro_pjob_post(nation, col->x, col->y, centre);
      return; /* the centre first: its food needs no colonist */
    }
  }
  if (improved && ai_euro_improved_plot_count(ctx, col, ring) >= (int)col->population) {
    return; /* #1936: no more improved or planned plots than colonists */
  }
  int best = -1;      /* local_16e, signed */
  int best_plot = -1; /* local_34 */
  for (int step = 0; step < ring; ++step) {
    /* DS:0xc8/0xde order (N, E, S, W, NW, NE, SE, SW, ...): the first tie wins. */
    const int ti = colonies_field_scan_order(step);
    int dx = 0;
    int dy = 0;
    if (!colonies_field_tile_delta(ti, &dx, &dy)) {
      continue;
    }
    const int tx = col->x + dx;
    const int ty = col->y + dy;
    if (!map_coords_inset(ctx->map, tx, ty)) {
      continue; /* FUN_281f_0302 */
    }
    const int cls = map_dos_terr_class_at(ctx->map, tx, ty);
    if (cls == 0x19 || cls == 0x1a) {
      continue; /* FUN_281f_0768 */
    }
    if (colonies_plot_blocked_mask(&w, col, ti) != 0) {
      continue;
    }
    const int res = map_resource_type_at(ctx->map, tx, ty);
    int value = (res != -1) ? ai_euro_5952_resource_site_byte(ctx->names, res)
                            : (int)k_20e6_terr_site_byte[cls & 31];
    const int forest = (cls >= 8 && cls <= 0x17);
    if (improved) {
      /* MOD_AI_IMPROVEMENTS 4.2: a posted plot waits for its Pioneer; a plot
       * with nothing worth doing (a kept roaded forest, roaded Hills, a road
       * that pays nothing, #1907) never wins the scan. */
      if (ai_euro_pjob_listed(nation, tx, ty) ||
          ai_euro_improved_plot_action(ctx, col, ti, tx, ty) == 0) {
        continue;
      }
    }
    if (!wants_clear || !forest) {
      const int job = ai_euro_5952_plot_job(col, ti);
      if (job >= 0) {
        const int have = (job < 4) ? (map_tile_is_plowed(ctx->map, tx, ty) ? 0x40 : 0)
                                   : ai_euro_5952_tile_road_or_settlement(ctx->map, tx, ty);
        if (have == 0) {
          value <<= 1;
        }
      }
      if (ai_euro_5952_tile_road_or_settlement(ctx->map, tx, ty) != 0 &&
          map_tile_is_plowed(ctx->map, tx, ty)) {
        continue; /* raw 94438-94440: nothing left to do here */
      }
    } else {
      value <<= 1;
    }
    const int claim = colonies_indian_claim_tribe_from_w(&w, nation, col->x, col->y, tx, ty);
    if (claim >= 0 && ctx->col1_ok && ctx->col1 && ctx->col1->tribe &&
        claim < (int)ctx->col1->head.tribe_count) {
      /* raw 94446: 030c(8d9e cell, nation) — the cell is the village's
       * NATION byte (4..11), passed unadjusted (OVL asm 5952:1318). DOS bug,
       * reproduced in DOS mode only (docs/tolerated_dos_bugs_ai.md TB-11); fixed
       * (tribe index nation - 4) under !dos_buggy_behavior(). */
      const int alarm = ai_euro_5952_alarm_word(
        ctx->col1, (int)ctx->col1->tribe[claim].nation_id - (dos_buggy_behavior() ? 0 : 4), nation);
      int pen = -(alarm - 4);
      if (res != -1) {
        pen = (alarm - 4) * -2;
      }
      if ((presence & 1) != 0 && (col->colony_flags & COLONIZE_COLONY_FLAG_WAGON_TRAIN) == 0) {
        if (!wants_clear) {
          continue; /* raw 94454: goto LAB_5952_122c */
        }
        pen *= 2; /* DOS SHL; pen can be negative, where C's << is UB */
      }
      if (purse < 2000) {
        pen *= 2;
      } else {
        pen >>= 1;
      }
      value -= pen;
    }
    if (best < value) { /* raw 94466 (bug #1031): `if ((int)local_16e < (int)local_132)` — first tie wins */
      best = value;
      best_plot = ti;
    }
  }
  if (out_best_plot) {
    *out_best_plot = best_plot; /* local_34; 13ba re-aims BP-0xa4/-0xac at it */
  }
  if (getenv("AI_5952_BUILD_TRACE")) fprintf(stderr, "[5952 improve] colony %d best_plot %d best %d\n", col->id, best_plot, best);
  if (best_plot < 0) {
    return;
  }
  int dx = 0;
  int dy = 0;
  if (!colonies_field_tile_delta(best_plot, &dx, &dy)) {
    return;
  }
  const int tx = col->x + dx;
  const int ty = col->y + dy;
  /*
   * raw 94474-94489: the 8-neighbour veto. Any neighbour whose layer3 owner
   * is a EUROPEAN nation (< 4) that is not AI-controlled (DS:0x543f == 0, i.e.
   * the human) kills the improvement — but the plot's own owner being this
   * colony's nation un-kills it (raw 94488-94491, run AFTER the loop).
   */
  int allow = 1;
  for (int d = 0; d < 8; ++d) {
    /* DS:0xb4/0xbe dir8. FUN_281f_06d2 = settlement owner else unit owner (ai_goals note). */
    const int owner = map_tile_tribe_or_presence(
      ctx->map, tx + MAP_DIR8_DX[d], ty + MAP_DIR8_DY[d]
    );
    if (getenv("AI_5952_BUILD_TRACE")) fprintf(stderr, "[5952 improve] colony %d plot (%d,%d) nb %d (%d,%d) owner %d\n", col->id, tx, ty, d, tx + MAP_DIR8_DX[d], ty + MAP_DIR8_DY[d], owner);
    /* raw 94482 stores 06d2 into local_1b0, the colony-nation local the
     * later job election still reads (raw 94821, asm 5952:2047). DOS bug,
     * reproduced in DOS mode only (docs/tolerated_dos_bugs_ai.md TB-13). */
    if (out_improvement_owner) {
      *out_improvement_owner = owner;
    }
    if (owner >= 0 && owner < 4 && col1_nation_is_human(ctx->col1, owner, ctx->human_nation)) {
      allow = 0; /* DS:0x543f[owner] == 0, the human-controlled seat */
    }
  }
  if (map_tile_tribe_or_presence(ctx->map, tx, ty) == nation) {
    allow = 1; /* raw 94488-94491, after the loop */
  }
  if (!allow) {
    return;
  }
  if (improved) {
    /* MOD_AI_IMPROVEMENTS 4.2 (not DOS): post the job for a Pioneer unit
     * instead of the phantom, with the same plow/road choice; no tools
     * charged, no work-turns threshold (the Pioneer works the real turns). */
    const uint8_t kind = ai_euro_improved_plot_action(ctx, col, best_plot, tx, ty);
    if (kind != 0) {
      ai_euro_pjob_post(nation, tx, ty, kind);
    }
    return;
  }
  /*
   * raw 94492-94504: the work-turns threshold. `DS:0x2f78[class] + 2`, or
   * `+ 4` when the plot is forest AND the colony carries the wants-clear bit
   * (that is also what makes this a CLEAR rather than a plow/road decision).
   */
  const int cls = map_dos_terr_class_at(ctx->map, tx, ty);
  const int clear_mode = ((cls >= 8 && cls <= 0x17) && wants_clear) ? 1 : 0;
  const int base = map_dos_terr_pioneer_threshold_byte(cls);
  const int threshold = base + (clear_mode ? 4 : 2);
  if ((int8_t)threshold > (int8_t)col->improve_timer) {
    return; /* raw 94505 */
  }
  /*
   * The phantom-colonist trick, raw 94506-94540. DOS spawns a throwaway unit
   * of type DS:0x524e on the plot, stamps `+0x315a = 99` (any threshold is
   * met, so the body finishes on its first tick), runs the real Pioneer body
   * and despawns it. The port needs one extra thing DOS does not: its work
   * bodies gate on `units_is_pioneer`, which wants tools > 0, so the phantom
   * is handed tools. Nothing survives the despawn either way.
   */
  const int ptype = ai_euro_5d04_port_type_for(ctx->units, 2);
  if (ptype < 0) {
    return;
  }
  /* No 06b4 room gate: FUN_478c_002c builds the phantom past the unit cap. */
  const int tail_n = ctx->units->unit_count;
  const int tail_raw = tail_n >= 0 && tail_n < COLONIZE_UNITS_DOS_MAX &&
    ctx->units->dos_tail[tail_n].valid && ctx->units->dos_tail[tail_n].raw_valid;
  const int pid = units_spawn_allow_stack(ctx->units, ptype, tx, ty);
  ColonizeUnit* ph = units_get(ctx->units, pid);
  if (!ph) {
    return;
  }
  /* FUN_291f_0a20 -> FUN_478c_002c makes the phantom, not 06b4: no
   * pioneer +0x3159 = 100 write. The reused slot keeps its byte; a fresh
   * slot starts at zero. */
  ph->col1_hold_raw[9] = tail_raw ? ctx->units->dos_tail[tail_n].raw[9] : 0;
  ph->col1_hold_raw_valid = 1;
  units_set_nation(ph, nation); /* 06b4 stamps the visitor nibble (FUN_1427_02ca) */
  ph->tools = UNITS_EQUIP_TOOLS_STEP;
  ph->col1_counter16 = 99; /* +0x315a = 99 */
  /* rng stays NULL as before (port_bugs.md #1110): the work tick's native-land
   * charge would otherwise arm the FUN_4cc6_00f2 mission-expel roll on the
   * AI stream, which this slot never drew from. */
  ColonizeWorld pw = world_from_turn_ctx(ctx);
  pw.rng = NULL;
  int worked = 0;
  const int road_bits = ai_euro_5952_tile_road_or_settlement(ctx->map, tx, ty);
  const int plowed = map_tile_is_plowed(ctx->map, tx, ty) ? 0x40 : 0;
  int do_plow = 0;
  int do_road = 0;
  if (!clear_mode) {
    const int job = ai_euro_5952_plot_job(col, best_plot);
    if (job >= 0 && job < 4 && plowed == 0) {
      do_plow = 1; /* LAB_5952_1508 */
    } else if (job > 3 && road_bits == 0) {
      do_road = 1; /* LAB_5952_15b0 */
    } else if (cls < 2 || cls > 7) {
      do_road = (road_bits == 0);
    } else {
      do_plow = (plowed == 0);
    }
  } else {
    do_plow = 1; /* forest CLEAR shares FUN_479b_01a6 */
  }
  g_units_pioneer_0614_colony = NULL;
  /* DOS calls the work bodies 01a6 / 0526 directly; the latched order keeps
   * the human order entry from zeroing the 99 (dos_bugs.md DB-46). The plow
   * skips that entry: its Hills / Mountains veto is the ORDERS menu's
   * (FUN_2b5a_0b34 raw 42224), FUN_479b_01a6 raw 76745-76816 plows them
   * (port_bugs.md #1478). */
  if (do_plow) {
    ph->orders = UNITS_ORDER_CLEAR_PLOW;
    worked = units_pioneer_work_tick_w(&pw, pid, NULL, NULL, NULL) ? 1 : 0;
  } else if (do_road) {
    ph->orders = UNITS_ORDER_BUILD_ROAD;
    worked = units_pioneer_road_w(&pw, pid, NULL, NULL, NULL) ? 1 : 0;
  }
  if (worked) {
    /* FUN_479b_0158 subtracts 0x14 from the byte at +0x3159 before its
     * unsigned <0x14 check. Zero therefore becomes 0xec in the phantom's
     * physical record, which a later spawn can inherit after 0824 compacts
     * the unit array (1516→1517 Brave +0x15). The port's temporary tools
     * value is only there to pass its Pioneer gate; preserve the DOS byte. */
    ph->col1_hold_raw[9] =
      (uint8_t)(ph->col1_hold_raw[9] - 0x14u);
  }
  /* The stash (units_dos_tail_stash) writes live tools into +0x3159; hand it
   * the DOS byte, not the gate-passing stand-in (port_bugs.md #1601). */
  ph->tools = ph->col1_hold_raw[9];
  units_despawn(ctx->units, pid); /* FUN_291f_0a06 */
  if (worked) {
    /* raw 94541-94549: colony+0xb6 -= min(stock, 20); colony+0x8c = 0 on
     * DS:0x8542, which the work body's FUN_281f_0614 may have rebound. */
    ColonizeColony* payer = ai_euro_0614_payer(ctx, col);
    int pay = payer->stock[COLONIZE_CARGO_TOOLS];
    if (pay > 0x14) {
      pay = 0x14;
    }
    payer->stock[COLONIZE_CARGO_TOOLS] -= pay;
    payer->improve_timer = 0;
  }
}

/* FUN_281f_06e6 = FUN_137f_044a (raw 6877-6900): the owner of an IMPROVED
 * tile (`layer2 & 0x48` = plowed 0x40 or road 0x08) when that owner is a
 * DIFFERENT Euro nation (0..3) this nation is at PEACE with
 * (`nation[self].euro_relation[owner] & 0x40`, AI_DIPLO_PEACE); -1 otherwise. */
static int ai_euro_5952_improved_peer_owner_at(
  const ColonizeCol1Save* col1, const ColonizeWorldMap* map, int x, int y, int nation
) {
  if (!map_in_bounds(map, x, y)) {
    return -1;
  }
  if (!map_tile_is_plowed(map, x, y) && !map_tile_has_road(map, x, y)) {
    return -1;
  }
  const int hi = (int)((map_get_layer3(map, x, y) >> 4) & 0x0fu);
  if (hi < 0 || hi >= 4 || hi == nation || !col1) {
    return -1;
  }
  return (col1->nation[nation].euro_relation[hi] & AI_DIPLO_PEACE) != 0 ? hi : -1;
}

/*
 * DOS-LITERAL FUN_5952_0000 (raw 93589-93685) — the AI's inter-colony
 * ROAD-CONNECT helper, reached only from FUN_5952_035e's `turn % 7 == 0`
 * arm (raw 94389-94400) via thunk_FUN_2a1f_05d8. port_bugs.md #641.
 *
 *   iVar4 = FUN_281f_0722(x, y)                      // this colony's continent
 *   if (DS:0x94e6[nation*0x10 + iVar4] <= 1) return 0 // need 2+ own colonies here
 *   for (each other colony of the same nation, index != DS:0x8dc6):
 *     if (|ox-x| > 6 && |oy-y| > 6) continue          // raw 93612-93621, AND
 *     if (continent(ox,oy) != iVar4) continue
 *     if (FUN_281f_04d4(0, count-2) != 0) continue    // 1-in-(count-1) roll
 *     DS:0x1dd6 = -1; DS:0xa14e/0xa14c = (ox,oy); DS:0x1dd4 = 1; DS:0x1dd2 = 1
 *     walk FUN_2a1f_05f0 (= FUN_6662_00f2) one direction at a time from the
 *       colony toward the other colony, stopping on dir < 0 / dir == 8 / on
 *       arrival, and stopping with `found` when the stepped-onto tile has
 *       NO settlement (FUN_281f_06be < 0) AND no road/settlement bits
 *       (FUN_281f_0754 & 0x0a == 0) -- that tile is the gap in the link.
 *     if (!found) continue
 *     if (FUN_281f_06d2(gap) >= 0 && != nation) continue     // occupied
 *     if (FUN_281f_06e6(gap, nation) >= 0 && != nation) continue
 *     if (colony+0x8c < DS:0x2f78[class*0x10] + 2) return 0   // NOT continue
 *     spawn DS:0x524e phantom, +0x315a = 99, FUN_291f_0216 (= FUN_479b_0526
 *       road), FUN_291f_0a06 despawn, return 1
 *
 * Port notes: the walk calls the raw 00f2 flood (units_flood_step_dir) on
 * plain coordinates, no walker unit, exactly as DOS does (port_bugs.md #1044).
 * The road phantom is spawned on the gap tile exactly as the #612 improve
 * arm does. The step loop carries a width+height cap DOS does not need (its
 * pathfinder always terminates).
 */
/* MOD_AI_IMPROVEMENTS (#1907, not DOS): (ax,ay) reaches (bx,by) over road or
 * settlement tiles in at most twice their Chebyshev distance (BFS, 8-way). */
bool ai_euro_road_linked(const ColonizeWorldMap* map, int ax, int ay, int bx, int by) {
  enum { R = 12, S = 2 * R + 1 };
  const int max_len = 2 * (abs(bx - ax) > abs(by - ay) ? abs(bx - ax) : abs(by - ay));
  if (max_len > R) {
    return false;
  }
  int depth[S * S];
  for (int i = 0; i < S * S; ++i) {
    depth[i] = -1;
  }
  int queue[S * S];
  int head = 0;
  int tail = 0;
  depth[R * S + R] = 0;
  queue[tail++] = R * S + R;
  while (head < tail) {
    const int cur = queue[head++];
    const int cx = ax + cur % S - R;
    const int cy = ay + cur / S - R;
    if (cx == bx && cy == by) {
      return true;
    }
    if (depth[cur] >= max_len) {
      continue;
    }
    for (int d = 0; d < 8; ++d) {
      const int nx = cx + MAP_DIR8_DX[d];
      const int ny = cy + MAP_DIR8_DY[d];
      if (abs(nx - ax) > R || abs(ny - ay) > R || !map_in_bounds(map, nx, ny)) {
        continue;
      }
      const int ni = (ny - ay + R) * S + (nx - ax + R);
      if (depth[ni] >= 0 || ai_euro_5952_tile_road_or_settlement(map, nx, ny) == 0) {
        continue;
      }
      depth[ni] = depth[cur] + 1;
      queue[tail++] = ni;
    }
  }
  return false;
}

static int ai_euro_5952_road_connect_0000(ColonizeTurnContext* ctx, ColonizeColony* col) {
  if (!ctx || !ctx->map || !ctx->colonies || !ctx->units || !col || !col->active) {
    return 0;
  }
  const int nation = col->nation_id;
  if (nation < 0 || nation >= 4) {
    return 0;
  }
  const int cid = map_continent_id_at(ctx->map, col->x, col->y); /* FUN_281f_0722 */
  /* raw 93601: `1 < DS:0x94e6[nation*0x10 + continent]` */
  const int own_here = ai_euro_20e6_own_colonies_on(ctx, nation, cid);
  if (own_here <= 1) {
    return 0;
  }
  const ColonizeWorld w = world_from_turn_ctx(ctx);
  const int step_cap = (int)ctx->map->width + (int)ctx->map->height;
  for (int ci = 0; ci < COLONIZE_COLONIES_MAX; ++ci) {
    ColonizeColony* other = &ctx->colonies->colonies[ci];
    if (!other->active || other->nation_id != nation || other == col) {
      continue; /* raw 93606: same nation, DS:0x8dc6 != index */
    }
    const int ox = other->x;
    const int oy = other->y;
    /* local_18 / local_1e: DOS seeds them from the colony ONCE (raw 93599-93600)
     * and every walk steps them, so a later candidate's |dx|/|dy| test and
     * walk start from wherever the last walk stopped. DOS bug not reproduced
     * (docs/dos_bugs_ai.md DB-23): the port restarts at the colony for each
     * candidate. */
    int cx = col->x;
    int cy = col->y;
    /* raw 93610-93621 — DOS only checks y when |dx| > 6, so the skip needs
     * BOTH axes beyond 6. Transcribed as written. DOS bug, reproduced in DOS mode only
     * (docs/tolerated_dos_bugs_ai.md TB-15); `||` under !dos_buggy_behavior(). */
    if (dos_buggy_behavior() ? (abs(ox - cx) > 6 && abs(oy - cy) > 6)
                             : (abs(ox - cx) > 6 || abs(oy - cy) > 6)) {
      continue;
    }
    if (map_continent_id_at(ctx->map, ox, oy) != cid) {
      continue; /* raw 93623 */
    }
    if (!ctx->rng || dos_rng_range(ctx->rng, 0, own_here - 2) != 0) {
      continue; /* raw 93625 FUN_281f_04d4(0, count - 2) */
    }
    /* The virtual walk, raw 93632-93652: the raw 00f2 flood on the shared
     * grid with DS:0x1dd6 = -1, goal (ox,oy), DS:0x1dd4 = 1, DS:0x1dd2 = 1,
     * BX = 0x63, from the walk position (local_18 / local_1e). port_bugs.md #1044. */
    int found = 0;
    for (int steps = 0; steps < step_cap; ++steps) {
      const int d = units_flood_step_dir(&w, cx, cy, ox, oy, 1, -1, 0x63, true);
      if (d < 0 || d == 8) {
        break;
      }
      cx += MAP_DIR8_DX[d];
      cy += MAP_DIR8_DY[d];
      if (cx == ox && cy == oy) {
        break; /* raw 93639 */
      }
      /* FUN_281f_06be = FUN_137f_03e4: settlement owner, no unit fallback. */
      if (map_tile_layer2_owner(ctx->map, cx, cy, MAP_OCCUPANCY_HAS_CITY) < 0 &&
          (ai_euro_5952_tile_road_or_settlement(ctx->map, cx, cy) & 0x0a) == 0) {
        found = 1; /* raw 93641-93645: bVar3 = false */
        break;
      }
    }
    if (!found) {
      continue;
    }
    /* raw 93655-93661: the gap tile must carry no occupant and no at-peace
     * rival's improvement. */
    const int occ = map_tile_tribe_or_presence(ctx->map, cx, cy); /* FUN_281f_06d2 */
    if (occ >= 0 && occ != nation) {
      continue;
    }
    const int peer = ai_euro_5952_improved_peer_owner_at(
      ctx->col1_ok ? ctx->col1 : NULL, ctx->map, cx, cy, nation
    ); /* FUN_281f_06e6 */
    if (peer >= 0 && peer != nation) {
      continue;
    }
    if (ai_euro_improved(ctx, nation)) {
      /* #1907: a road chain that already links the pair within twice their
       * distance makes the gap a redundant parallel road. */
      if (ai_euro_road_linked(ctx->map, col->x, col->y, ox, oy)) {
        continue;
      }
      /* MOD_AI_IMPROVEMENTS 4.2: the gap is a Pioneer job, no phantom. */
      ai_euro_pjob_post(nation, cx, cy, PIONEER_PLAN_ROAD);
      return 0;
    }
    /* raw 93663-93666: DOS *returns 0* here, it does not try another colony. */
    const int cls = map_dos_terr_class_at(ctx->map, cx, cy);
    const int threshold = map_dos_terr_pioneer_threshold_byte(cls) + 2;
    if ((int8_t)col->improve_timer < (int8_t)threshold) {
      return 0;
    }
    /* raw 93667-93671: the road phantom. */
    const int wtype = ai_euro_5d04_port_type_for(ctx->units, 2);
    if (wtype < 0) {
      return 0;
    }
    /* No 06b4 room gate: FUN_478c_002c builds the phantom past the unit cap. */
    const int tail_n = ctx->units->unit_count;
    const int tail_raw = tail_n >= 0 && tail_n < COLONIZE_UNITS_DOS_MAX &&
      ctx->units->dos_tail[tail_n].valid && ctx->units->dos_tail[tail_n].raw_valid;
    const int pid = units_spawn_allow_stack(ctx->units, wtype, cx, cy);
    ColonizeUnit* ph = units_get(ctx->units, pid);
    if (!ph) {
      return 0;
    }
    /* FUN_291f_0a20 -> FUN_478c_002c reuses +0x3159 without 06b4's
     * Pioneer tools stamp; a fresh record starts with zero. */
    ph->col1_hold_raw[9] = tail_raw ? ctx->units->dos_tail[tail_n].raw[9] : 0;
    ph->col1_hold_raw_valid = 1;
    units_set_nation(ph, nation);
    ph->tools = UNITS_EQUIP_TOOLS_STEP; /* units_is_pioneer gate, see #612 */
    ph->col1_counter16 = 99;            /* +0x315a = 99 */
    ColonizeWorld pw = world_from_turn_ctx(ctx);
    pw.rng = NULL; /* as in the plow/road slot above: no 00f2 expel roll */
    g_units_pioneer_0614_colony = NULL;
    ph->orders = UNITS_ORDER_BUILD_ROAD; /* as above: keep the 99 (DB-46) */
    const int built = units_pioneer_road_w(&pw, pid, NULL, NULL, NULL) ? 1 : 0;
    if (built) {
      /* FUN_479b_0526 completion calls FUN_479b_0158, which subtracts
       * 0x14 from the physical byte even when it underflows. */
      ph->col1_hold_raw[9] = (uint8_t)(ph->col1_hold_raw[9] - 0x14u);
    }
    ph->tools = ph->col1_hold_raw[9]; /* as above (#1601) */
    units_despawn(ctx->units, pid); /* FUN_291f_0a06 */
    if (built) {
      return 1;
    }
    return 0;
  }
  return 0;
}

/*
 * DOS-LITERAL FUN_5952_035e raw 94370-94400 — the two arms that sit between
 * the tick's civic pass and the #612 tile-improvement arm. port_bugs.md #640/#641.
 *
 * raw 94370-94388, the 20-tool purchase (#640):
 *   if (((colony+0x1b & 0x80) || turn % 10 == 0) && local_16 == 0) {
 *     uVar12 = DS:0x84ca[nation*0x10];        // = DS:0x84bc[nation*0x10 + 0x0e]
 *     cost   = uVar12 * 0x14;                 // 20 tools
 *     if (32-bit gold at *0x84fc+0x2a >= cost) {
 *       gold -= cost; FUN_291f_0c14(); colony+0xb6 += 0x14; local_16 = 1;
 *     }
 *   }
 * DS:0x84ca is NOT a separate table: 0x84ca == 0x84bc + 0x0e and the read
 * uses the same `nation*0x10 + cargo` index as the SELL price row already
 * ported as AiEuro5952Want.sell_price (see the DS:0x84b4 note above and
 * docs/port_plan.md:976) — cargo 0x0e is Tools. Every writer of that row
 * stores `euro_price - 1` clamped at 0, so the AI pays the sell price, one
 * below the Europe ask. No byte dump was needed and no constant is invented.
 *
 * raw 94389-94400, the road-connect arm (#641):
 *   if (local_16 && turn % 7 == 0 && FUN_5952_0000()) {
 *     colony+0xb6 -= min(colony+0xb6, 0x14); colony+0x8c = 0;
 *   }
 * Note it is NOT gated on `colony+0x1b & 0x80` the way the improve arm is.
 */
ColonizeColony* ai_euro_5952_tools_supply_and_connect(
  ColonizeTurnContext* ctx, ColonizeColony* col
) {
  if (!ctx || !col || !col->active) {
    return col;
  }
  const int nation = col->nation_id;
  if (nation < 0 || nation >= 4) {
    return col;
  }
  const int turn = (ctx->turn_number && *ctx->turn_number) ? (int)*ctx->turn_number : 0;
  /* local_16: the prelude's latch (seeded from +0xb6 at the tick top, raw
   * 93978; a Pioneer join sets it, raw 94261), not the live stock (america
   * resync 80->81: Fort Nassau bought 20 tools after a Pioneer joined). */
  int have_tools = ai_euro_5952_tools_latch;
  const int wants_work = (col->ai_flags & COLONIZE_COLONY_AI_WANTS_PIONEER_WORK) != 0;
  const bool improved = ai_euro_improved(ctx, nation);
  if (improved) {
    /* MOD_AI_IMPROVEMENTS 4.1 C1: no tools appear in the colony; 4.2: the
     * road gap becomes a Pioneer job, so no tools are needed to post it. */
    if (turn % 7 == 0) {
      (void)ai_euro_5952_road_connect_0000(ctx, col);
    }
    return col;
  }
  if ((wants_work || turn % 10 == 0) && !have_tools && ctx->col1_ok && ctx->col1) {
    /*
     * DS:0x84bc[nation*0x10 + 0x0e] — every writer of that row stores
     * `euro_price - 1` clamped at 0 (FUN_38fd_0040, europe.c's dump-sell
     * note). A game that never came from a DOS save leaves the AI nations'
     * byte at 0, exactly as europe.c's Custom House substitution documents;
     * with no live Europe screen either there is no DS:0x84bc row to read at
     * all, so the arm does not run (it cannot price the purchase — it does
     * not price it at zero).
     */
    const uint8_t row = ctx->col1->nation[nation].trade.euro_price[COLONIZE_CARGO_TOOLS];
    const int price = row != 0 ? (int)row - 1
                               : europe_sell_price(ctx->europe, COLONIZE_CARGO_TOOLS);
    const int have_market = ((row != 0) || (ctx->europe != NULL)) &&
                            !ai_euro_improved_boycotted(ctx, nation, COLONIZE_CARGO_TOOLS); /* #1982 */
    const long cost = (long)price * 0x14;
    const long gold = ai_euro_gold_free(ctx, nation); /* #1917 */
    if (have_market && gold >= 0 && gold >= cost) {
      europe_nation_gold_add(ctx->europe, ctx->col1, nation, -cost);
      /* FUN_291f_0c14 = 38fd_1d80: the 20-tool purchase also updates the
       * Europe buy-volume ledger. Its ask price is distinct from the sell
       * byte used for the treasury charge above. */
      if (ctx->europe) {
        europe_apply_trade_volume(
          ctx->europe, ctx->col1, nation, ctx->human_nation,
          COLONIZE_CARGO_TOOLS, 0x14, 1, 0
        );
      }
      col->stock[COLONIZE_CARGO_TOOLS] += 0x14;
      have_tools = 1;
      ai_euro_5952_tools_latch = 1; /* raw 94385 `local_16 = 1` */
    }
  }
  if (have_tools && turn % 7 == 0 && ai_euro_5952_road_connect_0000(ctx, col)) {
    /* raw 94393-94400 charges *(DS:0x8542): FUN_479b_0526's road completion
     * rebound it to the colony nearest the gap tile, last index on a tie
     * (tr9 11 -> 12: Bahia's connect road beside St. Louis empties St.
     * Louis's tools and timer, and Bahia keeps its 64). */
    ColonizeColony* payer = ai_euro_0614_payer(ctx, col);
    int pay = payer->stock[COLONIZE_CARGO_TOOLS];
    if (pay > 0x14) {
      pay = 0x14;
    }
    payer->stock[COLONIZE_CARGO_TOOLS] -= pay;
    payer->improve_timer = 0;
    return payer;
  }
  return col;
}

uint8_t ai_euro_s_20e6_explorers[16];
/*
 * DOS unit+0x3154 / +0x3155 / +0x3156 = save record cargo_hold[0..2]
 * (col1_hold_raw[4..6]): the land explorer's fatigue counter (++ cap 0x7f per
 * explore-ring pass, -8 per ring hop, raw ~1600-1607 / 2455-2456), its hop
 * countdown (signed char) and its ring20 hop slot (0xff = unset; raw
 * 1600-1611 / 2416-2458). FUN_1427_06b4 spawns them 0 / 0 / 0xff, which is
 * also what an unstashed Euro record exports.
 */
uint8_t* ai_euro_20e6_hold_scratch(ColonizeUnit* u) {
  if (!u->col1_hold_raw_valid) {
    memset(u->col1_hold_raw, 0, sizeof(u->col1_hold_raw));
    u->col1_hold_raw[6] = 0xff;
    u->col1_hold_raw_valid = 1;
  }
  return &u->col1_hold_raw[4];
}

/* DOS unit+0x3146 type index (NAMES.TXT @UNIT order) from an OpenCol unit. */
/*
 * DS:0x5239 = the @UNIT "cost" column (ColonizeUnitType.cost). The @UNIT
 * loader (raw 121115-121135) stores the NAMES.TXT numeric columns in file
 * order at 0x5232 icon, 0x5234 moves×3, 0x5236 attack, 0x5235 defense,
 * 0x5237 cargo, 0x5238 size, 0x5239 cost, 0x523a tools, 0x523b guns,
 * 0x523c hull, 0x523d bits. Cost is non-zero for every land type (Colonists
 * 1, Soldiers 2, Dragoons 3, Regulars 3, Cavalry 4, Artillery 6; ships
 * Caravel 4 .. Man-O-War 32). An earlier table here returned the guns
 * column (0x523b) instead, which is 0 for every land type and made the
 * LAB_52aa odds core score 0 against any 2+-defender land stack
 * (port_bugs.md #521).
 */
static int ai_euro_20e6_unit_col9(const ColonizeUnitPool* units, const ColonizeUnit* u) {
  const ColonizeUnitType* t = (units && u) ? units_type(units, u->type_index) : NULL;
  return t ? t->cost : 0;
}

int ai_euro_20e6_dos_type(const ColonizeUnitPool* units, const ColonizeUnit* u) {
  const ColonizeUnitType* t = (units && u) ? units_type(units, u->type_index) : NULL;
  if (!t) {
    return -1;
  }
  /* units_type_dos_code IS this table (audit AE-4) — the kind ids are the
   * NAMES.TXT @UNIT row numbers, most-specific spelling first. */
  const int code = units_type_dos_code(t);
  if (code >= 0) {
    return code;
  }
  if (units->type_count >= 19 && u->type_index >= 0 && u->type_index < AI_20E6_TYPE_COUNT) {
    return u->type_index; /* NAMES-loaded pool: index == DOS index */
  }
  return -1;
}

int ai_euro_20e6_type_combat(int dos_type) {
  if (dos_type < 0 || dos_type >= AI_20E6_TYPE_COUNT) {
    return 0;
  }
  if ((ai_euro_s_20e6_type_cache_valid & (1u << (unsigned)dos_type)) != 0) {
    return (int)s_20e6_type_combat_live[dos_type];
  }
  return (int)k_20e6_type_combat[dos_type];
}

int ai_euro_20e6_type_flags(int dos_type) {
  if (dos_type < 0 || dos_type >= AI_20E6_TYPE_COUNT) {
    return 0;
  }
  if ((ai_euro_s_20e6_type_cache_valid & (1u << (unsigned)dos_type)) != 0) {
    return (int)s_20e6_type_flags_live[dos_type];
  }
  return (int)k_20e6_type_flags[dos_type];
}

/* FUN_1000_88cc / FUN_137f_0200 owner_nibble: layer3 high nibble, 0xf → −1. */
static int ai_euro_20e6_owner_nibble(const ColonizeWorldMap* map, int x, int y) {
  if (!map || x < 0 || y < 0 || x >= map->width || y >= map->height) {
    return -1;
  }
  const int n = (int)(map_get_layer3(map, x, y) >> 4) & 0xf;
  return n == 0xf ? -1 : n;
}

/*
 * FUN_1000_8c28 / FUN_15b3_0004 diplomacy byte, Euro or Indian counterpart.
 * 2026-09-08: the Indian-side synthesizer (MET assumed + WAR from
 * ai_diplo_indian_at_war) is gone — ai_diplo_read is dual-mode now and
 * nation[].relation_by_indian is live-maintained (contact 0x60, 4cc6_00f2
 * clear-both cooling, 153e smite or_both WAR, @WHACKINDIANS or_both bit 4),
 * so the raw byte IS the DOS read. Fixes the neighbour penalty consumer:
 * DOS `(rel & 0x60) != 0x20` skips peaceful-met tribes (byte 0x60); the
 * synthesizer's bare MET (0x20) wrongly penalised them.
 */
static int ai_euro_20e6_diplo(const ColonizeCol1Save* col1, int nation, int other) {
  if (!col1 || nation < 0 || nation > 3 || other < 0 || other > 11) {
    return 0;
  }
  return (int)ai_diplo_read(col1, nation, other);
}

/*
 * FUN_15eb_0142 nearest colony: shared with ai_goals (audit AE-39). Two port
 * divergences were fixed there against viceroy_unpacked.c:9380-9424: the
 * tie-break is `<=` (LAST tie wins, raw 9411) and DOS has no nation 0..3
 * filter (raw 9402 `param_3 < 0 || record_nation == param_3`).
 * Returns the colony id: 0142 returns the pool slot, and every 20e6 reader
 * looks the colony up by id (colonies_get, the +0x314a origin byte). Slot and
 * id differ once a new colony reuses a lost colony's slot; a load renumbers
 * them (port_bugs.md #1855: treasure trains froze next to their own colony).
 */
int ai_euro_20e6_nearest_colony(
  const ColonizeTurnContext* ctx, int x, int y, int nation, int cid, int* out_dist
) {
  const int slot = ai_goals_nearest_colony_15eb_0142(ctx->map, ctx->colonies, x, y, nation, cid, out_dist);
  return slot >= 0 ? ctx->colonies->colonies[slot].id : -1;
}

/* FUN_1000_8f74 = FUN_281f_0d84(x, y, -1, -1) -> FUN_4cc6_0356 nearest village
 * to (x,y): `<=`, so the LAST tied village wins (raw 80975, port_bugs.md
 * #1654), and a hit binds it through FUN_281f_0a4c -> FUN_15dc_0032 (DS:0x8d4a
 * / DS:0x8d52 = g_colonies_bound_tribe), which a later 5952 tick whose own
 * 0d84 misses still reads. */
int ai_euro_20e6_nearest_village(const ColonizeTurnContext* ctx, int x, int y, int* out_dist) {
  const ColonizeCol1Save* col1 = ctx->col1_ok ? ctx->col1 : NULL;
  const int best = colonies_nearest_tribe_on(col1, ctx->map, x, y, -1, out_dist);
  if (best >= 0) {
    const int bn = (int)col1->tribe[best].nation_id - 4;
    g_colonies_bound_tribe = (bn >= 0 && bn <= 7) ? bn : -1;
  }
  return best;
}

/* FUN_1000_8886 / FUN_137f_0358 Euro settlement owner at tile, else −1. */
int ai_euro_20e6_colony_owner_at(const ColonizeTurnContext* ctx, int x, int y) {
  if (!ctx->colonies) {
    return -1;
  }
  const int cid = colonies_id_at(ctx->colonies, x, y);
  if (cid < 0) {
    return -1;
  }
  const ColonizeColony* c = colonies_get(ctx->colonies, cid);
  return (c && c->active) ? c->nation_id : -1;
}

/* MOD_AI_IMPROVEMENTS (not DOS): `nation`'s armed land units on (x, y),
 * Dragoons included. */
static int ai_euro_20e6_tile_armed(const ColonizeTurnContext* ctx, int nation, int x, int y) {
  int n = 0;
  for (int i = 0; ctx->units && i < units_slot_end(ctx->units); ++i) {
    const ColonizeUnit* o = &ctx->units->units[i];
    if (!o->active || o->nation_id != nation || o->x != x || o->y != y || o->aboard_ship_id >= 0) {
      continue;
    }
    const int t = ai_euro_20e6_dos_type(ctx->units, o);
    n += ai_euro_20e6_type_combat(t) > 1 && (t < 0xd || t > 0x12);
  }
  return n;
}

/*
 * FUN_1000_88c2 / FUN_137f_0428 tile_tribe_or_presence: settlement owner
 * (Euro or Indian) if one sits here, else the occupying unit's owner, else −1.
 */
int ai_euro_20e6_tribe_or_presence(const ColonizeTurnContext* ctx, int x, int y) {
  int o = ai_euro_20e6_colony_owner_at(ctx, x, y);
  if (o >= 0) {
    return o;
  }
  o = ai_euro_village_nation_at(ctx->col1_ok ? ctx->col1 : NULL, x, y);
  if (o >= 0) {
    return o;
  }
  const int uid = units_id_at(ctx->units, x, y);
  if (uid >= 0) {
    const ColonizeUnit* ou = units_get_const(ctx->units, uid);
    return ou ? ou->nation_id : -1;
  }
  return -1;
}



/* Raw lines ~1006-1090: the locals every later arm reads. */
void ai_euro_20e6_prologue(ColonizeTurnContext* ctx, const ColonizeUnit* u, int nation, Ai20e6Unit* s) {
  memset(s, 0, sizeof(*s));
  s->nation = nation;
  s->x = u->x;
  s->y = u->y;
  s->dos_type = ai_euro_20e6_dos_type(ctx->units, u);
  s->flags = ai_euro_20e6_type_flags(s->dos_type);
  s->combat = ai_euro_20e6_type_combat(s->dos_type);
  s->is_ship = (s->dos_type >= 0xd && s->dos_type <= 0x12) || units_is_sea(ctx->units, u->id);
  s->cid = map_tile_is_land(ctx->map, u->x, u->y) ? map_continent_id_at(ctx->map, u->x, u->y) : -1;
  s->home_colony = ai_euro_20e6_nearest_colony(ctx, u->x, u->y, nation, -1, &s->home_dist);
  /* FUN_15eb_0142 raw 9388-9391 writes DS:0x8db8 = 9999 on a miss, so
   * home_dist / any_colony_dist stay 9999 (raw 88426, 88430). */
  if (s->home_colony < 0) {
    s->home_cid = -2;
  } else {
    const ColonizeColony* hc = colonies_get(ctx->colonies, s->home_colony);
    s->home_cid = hc ? map_continent_id_at(ctx->map, hc->x, hc->y) : -2;
  }
  (void)ai_euro_20e6_nearest_colony(ctx, u->x, u->y, -1, -1, &s->any_colony_dist);
  s->stance = (s->cid < 0) ? 5 : ai_euro_continent_stance_at(nation, s->cid);
  s->village_idx = ai_euro_20e6_nearest_village(ctx, u->x, u->y, &s->village_dist);
  s->unit_river = map_tile_has_river(ctx->map, u->x, u->y) ? 1 : 0;
  /* raw 88544-88545 (md:1189): `FUN_281f_0754(x, y) & 10` — a settlement
   * (0x02) counts as a road (0x08). */
  s->unit_road = (ai_mask_fa_flags(ctx->map, u->x, u->y) & 0x0a) ? 1 : 0;
  if (u->id >= 0 && u->id < COLONIZE_UNITS_MAX) {
    s->act_state = u->orders;        /* +0x314c */
    s->order_code = u->col1_ai_plan; /* +0x314b */
  }
  s->turn = (ctx->turn_number && *ctx->turn_number) ? (int)*ctx->turn_number : 0;
  s->year = (ctx->game_year && *ctx->game_year) ? (int)*ctx->game_year : 1492;
  s->woi = (ctx->col1_ok && ctx->col1) ? (int)ctx->col1->head.game_options.woi : 0;
}


/* FUN_4962_0018 census rows (nation*0x10 + continent), frozen since that
 * nation's last EOT census, never live recounts. Every DOS read these helpers
 * stand in for is the census: FUN_521d_20e6 raw 88506, 88521, 88966, 89160,
 * 89475-89535, FUN_5952_0000 raw 93613. The census counts hulls too (asm
 * 4962:0171), which the old live walks skipped. */
static int ai_euro_20e6_census_row(
  const ColonizeTurnContext* ctx, const uint8_t* table, int nation, int cid
) {
  if (!ctx->col1_ok || !ctx->col1 || nation < 0 || nation > 3 || cid < 0 || cid > 15) {
    return 0;
  }
  return table[nation * 16 + cid];
}

/* −0x6b1a colony_counts_by_continent (writer raw 78255). */
int ai_euro_20e6_own_colonies_on(const ColonizeTurnContext* ctx, int nation, int cid) {
  return ai_euro_20e6_census_row(
    ctx, ctx->col1 ? ctx->col1->stuff.colony_counts_by_continent : NULL, nation, cid
  );
}

/* −0x6a8e combat_value_sum_by_continent (09c8(u,1), asm `ADD BX,0x9572`). */
static int ai_euro_20e6_combat_value_on(const ColonizeTurnContext* ctx, int nation, int cid) {
  return ai_euro_20e6_census_row(
    ctx, ctx->col1 ? ctx->col1->stuff.combat_value_sum_by_continent : NULL, nation, cid
  );
}

/* −0x6b5a land_unit_counts_by_continent (writer raw 78201). */
int ai_euro_10ec_land_units_on(const ColonizeTurnContext* ctx, int nation, int cid) {
  return ai_euro_20e6_census_row(
    ctx, ctx->col1 ? ctx->col1->stuff.land_unit_counts_by_continent : NULL, nation, cid
  );
}

/* DOS-LITERAL FUN_5bfb_10ec raw ~97148-97211 (bug #1034e: faithful port, name cited here). */
int ai_euro_10ec_war_worthy(const ColonizeTurnContext* ctx, int a, int b) {
  if (!ctx || !ctx->col1_ok || !ctx->col1 || !ctx->units || !ctx->map || !ctx->turn_number ||
      a < 0 || a > 3 || b < 0 || b > 3 || a == b) {
    return 0;
  }
  const ColonizeCol1Save* col1 = ctx->col1;
  const int focus = col1_rival_human(col1, ctx->human_nation); /* DS:0x5398, TB-66 */
  /* asm 5bfb:10f4: `CMP [0xa153],AL(=0x5398); JNZ LAB_5bfb_1100` — JNZ jumps
   * INTO the body; equal falls through to `SUB AX,AX; RETF`. So the AI never
   * weighs war/treaty-cancel while the human is the top-ranked nation
   * (FUN_5bfb_00f8 rank table). The 2026-08-27 wiring had the branch
   * inverted; DOSBox 1593: France and the Dutch went to war here. */
  if (focus >= 0 && ai_diplo_00f8_top_ranked_nation(col1) == focus) {
    return 0;
  }
  if ((int)*ctx->turn_number <= 0x27) {
    return 0;
  }
  /* MOD_AI_IMPROVEMENTS #1873 (not DOS): an improved nation already at war
   * with another Euro does not open or keep a second front (pt7h: every pair
   * at war from t340 to the end). */
  if (ai_euro_improved(ctx, a)) {
    for (int n = 0; n < 4; ++n) {
      if (n != a && n != b && (col1->nation[a].euro_relation[n] & AI_DIPLO_WAR)) {
        return 0;
      }
    }
  }
  if (col1->stuff.colony_pop_totals[a] <= 7 && col1->stuff.colony_pop_totals[b] <= 7) {
    return 0; /* −0x6bf4 */
  }
  if ((col1->nation[a].nation_flags & 0x04) || (col1->nation[b].nation_flags & 0x04)) {
    return 0; /* independent */
  }
  if (focus >= 0 && focus < 4) {
    /* For each of a/b: met-but-unpeaced with the focus nation only passes when the
     * focus nation is no stronger (−0x6be4 word, −0x6bf0 byte). DOS compares
     * b's word but a's −0x6bf0 byte in the second clause (raw 97172-97173,
     * copy-paste slip). DOS bug not reproduced (docs/dos_bugs_ai.md DB-27): b's
     * byte is compared. */
    const int fa = col1->nation[a].euro_relation[focus] & (AI_DIPLO_PEACE | AI_DIPLO_MET);
    if (fa == AI_DIPLO_MET &&
        !(col1->stuff.land_combat_strength[focus] <= col1->stuff.land_combat_strength[a] &&
          col1->stuff.census_pop_proxy[focus] <= col1->stuff.census_pop_proxy[a])) {
      return 0;
    }
    const int fb = col1->nation[b].euro_relation[focus] & (AI_DIPLO_PEACE | AI_DIPLO_MET);
    if (fb == AI_DIPLO_MET &&
        !(col1->stuff.land_combat_strength[focus] <= col1->stuff.land_combat_strength[b] &&
          col1->stuff.census_pop_proxy[focus] <= col1->stuff.census_pop_proxy[b])) {
      return 0;
    }
  }
  int rivals = 0;
  for (int n = 0; n < 4; ++n) {
    if (n != a && n != b &&
        (col1->nation[a].euro_relation[n] & (AI_DIPLO_PEACE | AI_DIPLO_MET)) == AI_DIPLO_MET) {
      rivals++;
    }
  }
  if ((col1->nation[a].euro_relation[b] & (AI_DIPLO_PEACE | AI_DIPLO_MET)) != AI_DIPLO_MET) {
    rivals++;
  }
  int any_shared_continent = 0; /* any shared continent */
  int a_defense_sum = 0; /* a's defense value where both present */
  int b_strength_sum_plus_one = 1; /* b's (units + defense)/2 + 1 */
  /* Raw 97183-97200 reads the FUN_4962_0018 census tables (-0x6b1a
   * colonies, -0x6b5a land units, -0x6a8e combat value, nation*0x10 +
   * continent), frozen since the last census, not live recounts. Continuous
   * 1590: France meeting the Dutch signs a treaty (0x60, timers 1/12). */
  const ColonizeCol1Stuff* st = &col1->stuff;
  for (int cid = 1; cid < 0xf; ++cid) {
    const int a_col = st->colony_counts_by_continent[a * 16 + cid];
    const int a_units = st->land_unit_counts_by_continent[a * 16 + cid];
    const int a_def = st->combat_value_sum_by_continent[a * 16 + cid];
    const int b_def = st->combat_value_sum_by_continent[b * 16 + cid];
    if (a_col != 0 && (uint8_t)((a_units >> 1) + (a_def >> 1)) < b_def) {
      return 0; /* a is dwarfed where it has colonies */
    }
    const int b_units = st->land_unit_counts_by_continent[b * 16 + cid];
    if (a_def != 0 && b_units != 0) {
      a_defense_sum += a_def;
      b_strength_sum_plus_one += (b_units + b_def) >> 1;
      any_shared_continent = 1;
    }
  }
  /* −0x6a9a[a*3] — the leader's belligerence column, resolved 2026-09-06d
   * (NAMES.TXT @LEADERNAME field 1; see ai_diplo_leader_trait). */
  const int belligerence = ai_diplo_leader_trait(ctx, a, 0);
  if ((rivals - belligerence) + 4 <= (a_defense_sum << 2) / b_strength_sum_plus_one || any_shared_continent == 0) {
    return 1;
  }
  return 0;
}

/*
 * DOS local_12 = −0x6168[cid]*8 + unit+0x3154 (explore fatigue). The
 * −0x6168 table is the 0a60 per-nation-turn max-tracker (largest foreign
 * colony pop vs capped ≤4 rival land units — written for real in
 * ai_euro_refresh_continent_stance, read back here at DOS position).
 */
static int ai_euro_20e6_rival_strength_fatigue(const ColonizeTurnContext* ctx, const ColonizeUnit* u, int nation, int cid) {
  (void)ctx;
  const int fat = u->col1_hold_raw_valid ? (int)u->col1_hold_raw[4] : 0;
  return ai_euro_rival_strength_at(nation, cid) * 8 + fat;
}

/*
 * DS:0x9650 — per-nation stats pass (decomp ~78316): number of continents
 * with continent_tally_a > 7 the nation has no colonies on ("open frontier
 * count"). Recomputed per call. DOS bug not reproduced (docs/dos_bugs.md
 * DB-42): DOS only ever adds to DS:0x9650 and never resets it.
 */
int ai_euro_20e6_open_continents(const ColonizeTurnContext* ctx, int nation) {
  if (!ctx->col1_ok || !ctx->col1) {
    return 0;
  }
  int n = 0;
  for (int cid = 0; cid < 16; ++cid) {
    if ((int)ctx->col1->post_map.continent_tally_a[cid] > 7 &&
        ai_euro_20e6_own_colonies_on(ctx, nation, cid) == 0) {
      n++;
    }
  }
  return n;
}

/*
 * FUN_281f_074a & 0xf — the seen-plane low nibble = map-gen colony-site AI
 * score (save_format_map.md "seen" row; nawagers). DOS-imported maps carry it;
 * OpenCol map_gen writes no nibble, so when the whole plane carries none the
 * old per-nation unseen→4 stand-in stays (an all-zero nibble field would
 * otherwise disable the explore ring on generated maps).
 */
static int ai_euro_20e6_site_nibble(const ColonizeTurnContext* ctx, int x, int y, int nation) {
  /*
   * Was a byte-for-byte copy of ai_goals.c's probe, including its own
   * file-static "does this plane carry nibbles" memo — which nothing ever
   * invalidated, so a new game or a Load that reused the same `seen`
   * allocation kept the previous world's verdict and flipped the whole extras
   * term between the real nibble and the unseen→4 stand-in. Single cache now,
   * cleared by ai_goals_reset. Smell audit 2026-09-10 D8.
   */
  return ai_goals_site_nibble(ctx ? ctx->map : NULL, x, y, nation);
}

/*
 * FUN_1000_8aac = FUN_281f_08bc → FUN_1427_0d38 stack-query dispatcher.
 * Full case table re-decoded 2026-09-06 byte-exact from the CS:0xd78 jump
 * table (segment 1427 file base 0xF670 in viceroy_unpacked_2, entries
 * 0d96/0ef8/0db9/0db0/0dbe/0de0/0de6/0ef8×3/0e16/0e46/0e8c/0e94/0ebc —
 * see move_scoring_20e6_full.md "2026-09-06b"). All cases walk the unit's
 * tile stack (FUN_1427_0002 head / 004a next) accumulating DI:
 *   0    Σ @UNIT col9 (0x5239) over the stack
 *   2    TOTAL stack unit count (bare `inc di` per member — the earlier
 *        "case 2 = # military types" reading was case 4's body)
 *   3    # Pioneers (type 2) — the "# Pioneers" note was right all along
 *   4    # military land types {1,4,6,7,8,9}
 *   5    # Scouts (type 5)
 *   6    # {Soldier, Dragoon} + # veteran-professioned (0x315b == 0x15)
 *        others + # types {6..9} (a veteran-professioned type 6..9 counts
 *        twice — DOS's mobilizable-military count)
 *   a    # non-ship units with @UNIT combat col (0x5236) > 1
 *   b    Σ FUN_157e_004a(u,1) where ship-ness matches the tile
 *   c    # Artillery (type 0xb)
 *   d    Σ ship hold capacity (0x5237) over ships in stack
 *   e    max hold capacity over ships with +0x3148 bit7 clear
 *   1/7/8/9  return 0
 * Case 2 helper — used by the LAB_52aa odds divisor and the labor loop
 * (both call sites ndisasm-confirmed `PUSH 0x2`, viceroy_overlays.asm
 * 135593 / 139050+).
 */
static int ai_euro_20e6_stack_count(const ColonizeTurnContext* ctx, int x, int y) {
  return units_tile_chain_count(ctx->units, x, y);
}

/*
 * Case 0xb: Σ combat value (FUN_157e_004a mode 1 — combat_unit_base_x8 mode 1
 * here, the same read −0x6a8e sums) over stack units whose ship-ness matches
 * the tile (land tile → land units).
 */
int ai_euro_20e6_stack_combat_0b(ColonizeTurnContext* ctx, int x, int y) {
  ColonizeCombatStrengthCtx sctx = combat_strength_ctx_from_turn(ctx);
  const int water = map_tile_is_water(ctx->map, x, y);
  int sum = 0;
  /* Slot walk (Leads 2, 2026-09-10): `i` is an array index, not a unit id. */
  for (int i = 0; i < units_slot_end(ctx->units); ++i) {
    const ColonizeUnit* o = &ctx->units->units[i];
    if (!units_in_tile_chain(ctx->units, o, x, y)) {
      continue;
    }
    if ((units_is_sea(ctx->units, o->id) ? 1 : 0) != (water ? 1 : 0)) {
      continue;
    }
    sum += combat_unit_base_x8(&sctx, o->id, 1, NULL);
  }
  return sum;
}

/* FUN_OVL14_L0000__0072d6 → FUN_521d_0906 probe, ≥0 = adjacent foreign claim.
 * `profession` is thunk_FUN_2a1f_047c's last argument: 0 at raw 88498/88527/
 * 90035 (explorer flag, scout, human-adjacent test), 1 at raw 88620 (LAB_4d2e
 * bVar20 = the wander far-probe/fog enable and the idle-hull roam gate). With 1
 * a neighbouring Brave's tribe claim counts (America seed-100 save 28: a
 * French Dragoon beside two Braves takes no fog terms). */
static int ai_euro_20e6_probe_adjacent(
  const ColonizeTurnContext* ctx, int x, int y, int nation, int profession
) {
  int side = -1;
  const ColonizeWorld pw = world_from_turn_ctx(ctx);
  return ai_goals_probe_adjacent_contact_claim_w(&pw, x, y, nation, profession, &side);
}

/*
 * iStack_6a — "this unit explores this call" (raw lines ~1095-1180). Order of
 * the clauses is DOS's own; later clauses override earlier ones.
 */
static void ai_euro_20e6_explorer_flag(ColonizeTurnContext* ctx, ColonizeUnit* u, Ai20e6Unit* s) {
  const int t = s->dos_type;
  int ex = (t == 2 || t == 0) ? 1 : 0; /* Pioneers / Colonists */
  if (u->profession == UNITS_JOB_CONVERT) {           /* Indian Convert */
    ex = 0;
  }
  if (t == 1 || t == 4) { /* Soldiers / Dragoons */
    if (s->act_state == 0) {
      ex = 1;
    }
    if (s->act_state == AI_EURO_ACT_GOAL &&
        map_dos_dist(u->x - u->goto_x, u->y - u->goto_y) > 12) {
      ex = 1; /* goal (+0x314d/e) more than 12 tiles away */
    }
    const ColonizeWorld bw = world_from_turn_ctx(ctx);
    if (ai_goals_colony_balance_flags_w(&bw, s->nation, s->cid) > 2) {
      ex = 1;
    }
    if (ai_euro_20e6_probe_adjacent(ctx, u->x, u->y, s->nation, 0) >= 0) {
      ex = 0;
    }
    if (u->profession == UNITS_JOB_SOLDIER) { /* Veteran Soldier */
      ex = 0;
    }
    if (ai_euro_20e6_own_colonies_on(ctx, s->nation, s->cid) == 0 &&
        ai_euro_20e6_combat_value_on(ctx, s->nation, s->cid) < 8) {
      ex = 1;
    }
    /* raw 88508-88509: DS:0x95f2 bit 4 as the nation's census left it. */
    if (t == 4 && (ai_euro_20e6_presence_95f2(ctx, s->nation, s->cid) & 4)) {
      ex = 0;
    }
  }
  if (t == 5) { /* Scouts */
    if (s->order_code == '2') {
      ex = 1;
    }
    if (s->stance == 0) {
      ex = 0;
    }
    if (ai_euro_20e6_own_colonies_on(ctx, s->nation, s->cid) == 0 && (s->turn % 15) == 0) {
      ex = 1;
    }
    if (s->home_dist > 12 && s->any_colony_dist > 2) {
      ex = 1;
    }
    if (ai_euro_20e6_probe_adjacent(ctx, u->x, u->y, s->nation, 0) >= 0 || s->year > 1650) {
      ex = 0;
    }
  }
  /* Unbound combat unit near an own colony on its continent: bind it there
   * (raw asm OVL14 0x24ec-0x252b, +0x314a = local_62; [BP-0x32] is the
   * is-ship flag set at 0x22a9). */
  if (!s->is_ship && s->combat > 1 && ai_euro_20e6_origin_get(u) < 0 &&
      s->home_colony >= 0 && s->home_dist <= 8 && s->home_cid == s->cid) {
    ai_euro_20e6_origin_set(u, s->home_colony);
  }
  /* FUN_521d_0600 composite priority (iStack_14, 20e6 prologue), computed for
   * every unit; iStack_6a needs it non-zero. */
  const ColonizeWorld cw = world_from_turn_ctx(ctx);
  s->prio14 = ai_goals_composite_unit_priority_w(&cw, s->nation, u->x, u->y, t, u->profession, s->turn, colonies_count_for_nation(ctx->colonies, s->nation));
  if (ex) {
    const int prio = s->prio14;
    if (prio == 0) {
      ex = 0;
    }
  }
  /* Colonist standing on an own colony that still wants colonists: stay. */
  if (t == 0 && s->home_dist == 0 && s->home_colony >= 0) {
    const ColonizeColony* hc = colonies_get(ctx->colonies, s->home_colony);
    if (hc && (hc->ai_flags & COLONIZE_COLONY_AI_NEEDS_COLONISTS)) {
      ex = 0;
    }
  }
  /* MOD_AI_IMPROVEMENTS #1939 (not DOS): an expert with a colony that wants
   * his skill joins it (the labor arm) instead of exploring to found. */
  if (ex && t == 0 && ai_euro_improved(ctx, u->nation_id) && ai_euro_expert_target(ctx, u, s->cid) >= 0) {
    ex = 0;
  }
  /* −0x5ec4[continent] explorer cap: 2 colonists / 3 others per continent. */
  if (ex && s->cid >= 0 && s->cid < 16) {
    if (ai_euro_s_20e6_explorers[s->cid] < 0xff) {
      ai_euro_s_20e6_explorers[s->cid]++;
    }
    if ((3 - (t == 0 ? 1 : 0)) < (int)ai_euro_s_20e6_explorers[s->cid]) {
      ex = 0;
    }
  }
  if (s->woi) {
    ex = 0;
  }
  if (getenv("AI_EA_TRACE")) {
    fprintf(stderr, "[explorer] u%d t%d ex %d prio %d cid %d cnt %d\n", u->id, t, ex, s->prio14, s->cid,
            (s->cid >= 0 && s->cid < 16) ? (int)ai_euro_s_20e6_explorers[s->cid] : -1);
  }
  s->explorer = ex;
}

/*
 * LAB_521d_277a SCOUT/PATROL arm: stance 0 (no planner pressure on this
 * continent), not already tasked ('t'/'i'), land, Pioneer-or-combat unit
 * whose bound colony shares its continent → sit on the colony (orders 0x56)
 * or walk back to it (goto commit LAB_27f5). Returns 1 when it handled the
 * unit. Cite: move_scoring_land.md "0x8db8 identified".
 */
static int ai_euro_20e6_patrol_arm(ColonizeTurnContext* ctx, ColonizeUnit* u, const Ai20e6Unit* s) {
  const int tasked = (s->order_code == 't' || s->order_code == 'i');
  if (getenv("AI_EA_TRACE")) {
    fprintf(stderr, "[277a] u%d (%d,%d) t%d stance %d tasked %d ship %d combat %d home %d home_cid %d cid %d home_dist %d\n",
            u->id, u->x, u->y, s->dos_type, s->stance, tasked, s->is_ship, s->combat, s->home_colony, s->home_cid, s->cid, s->home_dist);
  }
  if (s->stance != 0 || tasked || s->is_ship ||
      !(s->dos_type == UNITS_KIND_PIONEER || s->combat > 1) ||
      s->home_cid != s->cid || s->home_colony < 0) {
    return 0;
  }
  if (s->home_dist == 0) {
    u->col1_ai_plan = 0x56; /* +0x314b = 'V', then LAB_5899 stay */
    ai_euro_20e6_stay_tail_589e(u);
    return 1;
  }
  const ColonizeColony* hc = colonies_get(ctx->colonies, s->home_colony);
  if (!hc) {
    return 0;
  }
  /* FUN_521d_20c6 via LAB_27f5 (raw 89056): a persistent goal,
   * not LAB_589e's one-step order. 479b clears it on arrival. 20c6 stores
   * DX = 'V' in +0x314b (DOSBox BPM, OVL14 0x20d1, seed-100 1496). */
  u->col1_ai_plan = 0x56;
  ai_euro_set_goto(u, AI_EURO_ACT_GOAL, hc->x, hc->y);
  return 1;
}

/*
 * FUN_521d_20e6 surplus-garrison recall arm (raw 85313-85337; the decompiler
 * emits the same body a second time at raw 90149-90177 — both end in
 * `goto LAB_521d_27f5`, the "commit the walk to the bound colony" tail).
 *
 * DOS: a non-ship unit (type outside 0x0d..0x12) whose DS:0x5236 combat byte
 * is > 1 and whose `+0x314a` origin is bound loads that home colony
 * (FUN_281f_09e6), and if
 *   colony +0x1b bit 0x04 is set (surplus defenders — see colony.h)
 *   && (colony +0x1e garrison_quota != 0 || DOS unit type != 4, a Dragoon)
 *   && the colony sits on this unit's own continent (FUN_281f_0722 ==
 *      uStack_38)
 * it CLEARS 0x04, decrements garrison_quota and walks the unit home.
 *
 * The single-shot clear is the whole mechanism: 0x04 survives
 * FUN_5952_035e's per-tick `+0x1b &= 7`, so nothing but its consumers takes
 * it down, and this arm therefore recalls exactly ONE surplus unit per colony
 * per tick before the flag goes quiet until the next 5952 recompute raises it
 * again. Ported 2026-09-09 with the bit-0x04 consumer audit (the third
 * consumer, FUN_5952_035e's join-colonist loop at raw 94247, is
 * ai_euro_5952_absorb_equip; docs/colony.md).
 *
 * Returns 1 when it handled the unit.
 */
static int ai_euro_20e6_surplus_recall_arm(
  ColonizeTurnContext* ctx, ColonizeUnit* u, const Ai20e6Unit* s
) {
  if (s->is_ship || s->combat <= 1 || !ctx->colonies || !ctx->map) {
    return 0;
  }
  const int home = ai_euro_20e6_origin_get(u); /* +0x314a, −1 unbound */
  ColonizeColony* hc = home >= 0 ? colonies_get_mut(ctx->colonies, home) : NULL;
  /* No owner test (OVL14 0x4bc4-0x4c04, port_bugs.md #1656): a unit still
   * bound to a colony a rival captured is recalled into it. `active` only
   * guards a dead slot; DOS's colony delete (FUN_364b_1ba8 raw 58190-58200)
   * unbinds such units first. */
  if (!hc || !hc->active) {
    return 0;
  }
  if ((hc->ai_flags & COLONIZE_COLONY_AI_MILITARY_SURPLUS) == 0) {
    return 0;
  }
  if (hc->garrison_quota == 0 && ai_euro_20e6_dos_type(ctx->units, u) == 4) {
    return 0; /* a Dragoon is only recalled while there is quota to spend */
  }
  if (map_continent_id_at(ctx->map, hc->x, hc->y) != s->cid) {
    return 0;
  }
  hc->ai_flags = (uint8_t)(hc->ai_flags & (uint8_t)~COLONIZE_COLONY_AI_MILITARY_SURPLUS);
  if (hc->garrison_quota != 0) {
    hc->garrison_quota--;
  }
  /* LAB_27f5 -> FUN_521d_20c6 with DX = 'W' (OVL14 0x4c26): plan 'W',
   * orders 0x0b, goal = the colony. */
  u->col1_ai_plan = 0x57;
  ai_euro_set_goto(u, AI_EURO_ACT_GOAL, hc->x, hc->y);
  return 1;
}

/*
 * DOS 8d4a village attitude[nation] — UNPARKED 2026-09-06. The record's
 * +10+nation*2 int16 maps exactly onto ColonizeCol1Tribe.alarm[nation]
 * (= {uint8_t friction; uint8_t attacks;} at byte offset +10, low byte
 * friction — settlement_record_8d4a.md "Relationship to OpenCol", exact
 * offset match), save-backed and live. The 0x4c gates now read it for
 * real: word == 0 for the scout arm, word < 0x40 for the colonist arm.
 * No per-(village, nation) visit latch: FUN_465b_0000 has no visit writer
 * (its one +0xb bump, raw 75620, is the attack-natives path), so a visit
 * that sets neither tribe.state.scouted nor .learned (a CHIEFBORED chief)
 * leaves the gate open and DOS re-fires the arm next turn.
 */
static int ai_euro_20e6_village_attitude(const ColonizeCol1Tribe* t, int nation) {
  return col1_tribe_attitude(t, nation);
}
/* Unused since the latch went (see above); runtime_ext.c's RTST still carries it. */
uint8_t ai_euro_s_20e6_village_visited[AI_20E6_VILLAGE_MAX];

/*
 * FUN_521d_20e6 orders-0x4c village arms (raw ~1366-1371 scout, ~1682-1691
 * colonist). Both need the unit adjacent (dist 1) to the nearest village.
 * Gates:
 *   Scout (type 5): record +3 bit8 (tribe.state.scouted) clear, alarm
 *     quartile < 0x19 (quartile domain 0..3 — vacuously true, omitted; DOS
 *     bug, reproduced in DOS mode only (docs/tolerated_dos_bugs_ai.md TB-26): the raw
 *     alarm was meant, raw 89065), attitude[nation] == 0.
 *   Colonist: profession-bearing non-combat non-Scout/Missionary type whose
 *     profession byte is 0x1c (Free/none) or 0x19 (Indentured Servant),
 *     record +3 bit2 (tribe.state.learned) clear, attitude < 0x40;
 *     the quartile > 0x18 rejection (raw 89368) never fires, same TB-26.
 * Outcome: DOS writes orders 0x4c + a 2a1f_059c dir (enter the village);
 * OpenCol resolves the entry through the same @ACTIONS outcome functions
 * (Speak With Chief / Live Among The Natives) — an AI unit stepping onto a
 * village tile is an attack in this port, so the peaceful entry runs in
 * place. Returns 1 when the act was consumed.
 */
static int ai_euro_20e6_village_arm(ColonizeTurnContext* ctx, ColonizeUnit* u, const Ai20e6Unit* s) {
  if (!ctx->col1_ok || !ctx->col1 || !ctx->col1->tribe || s->village_idx < 0 ||
      s->village_dist != 1 || s->is_ship || s->nation < 0 || s->nation > 3) {
    return 0;
  }
  if (s->village_idx >= AI_20E6_VILLAGE_MAX) {
    return 0;
  }
  ColonizeCol1Tribe* t = &ctx->col1->tribe[s->village_idx];
  if (t->nation_id < 4 || t->nation_id > 11) {
    return 0;
  }
  /* Real 8d4a attitude[nation] gates (md:1366 scout ==0, md:1686 colonist
   * <0x40 — annotated move_scoring_20e6_full.md numbering, NOT raw lines in
   * viceroy_unpacked.c) — the record word is tribe.alarm[nation]
   * {friction, attacks}. */
  const int att = ai_euro_20e6_village_attitude(t, s->nation);
  /* TB-26: DOS compares the alarm quartile with 0x19 (vacuous); under
   * !dos_buggy_behavior() the raw alarm is gated (Scout < 0x19, Colonist
   * rejected above 0x18). */
  const int ind = (int)t->nation_id - 4;
  const int calm = dos_buggy_behavior() || ind >= (int)COLONIZE_COL1_INDIAN_COUNT ||
                   (int)ctx->col1->indian[ind].alarm_by_player[s->nation] < 0x19;
  /* Raw 89064-89068: `local_76 = FUN_2a1f_059c(); +0x314b = 'L'`, then
   * LAB_589e commits the step and 465b -> 4528 speaks with the chief (the
   * colonist arm's shape). DOSBox 1531 -> 1532: the Spanish Scout at
   * (47,48) ends with plan 'L', act state 0 and +0x315a = 1. */
  if (s->dos_type == UNITS_KIND_SCOUT && !t->state.scouted && att == 0 && calm) {
    u->col1_ai_plan = 0x4c;
    ai_euro_set_goto(u, UNITS_ORDER_AI_MOVE, (int)t->x, (int)t->y);
    return 2;
  }
  /* No Missionary arm: raw 89064-89068 / 89363-89372 are the only 0x4c
   * writers (Scout, then the colonist arm that rejects types 3 and 5), and a
   * Missionary never reaches 20e6's move-scoring gate in this port anyway
   * (ai_euro.c routes it to ai_euro_act_land; its visit is the 479b step,
   * ai_euro_20e6_missionary_arm). */
  if (!(s->combat > 1 || s->dos_type == UNITS_KIND_SCOUT ||
        s->dos_type == UNITS_KIND_MISSIONARY) &&
      (u->profession == UNITS_JOB_NONE || u->profession == UNITS_JOB_SERVANT) && att < 0x40 &&
      !t->state.learned && !units_is_sea(ctx->units, u->id) && calm) {
    /* Raw 89363-89372: `local_76 = FUN_2a1f_059c(); +0x314b = 'L'` then
     * LAB_589e commits the one step onto the village; the visit itself is
     * 479b -> 465b -> FUN_4d56_4528 (ai_euro_4528_ai_village_entry) and
     * 465b's 0bd1 tail. DOSBox 1594: a captured Colonist learned that way,
     * ending with plan 'L', act state 0 and +0x315a bumped. */
    u->col1_ai_plan = 0x4c;
    ai_euro_set_goto(u, UNITS_ORDER_AI_MOVE, (int)t->x, (int)t->y);
    return 2;
  }
  return 0;
}

/*
 * MOD_AI_IMPROVEMENTS #1880 (not DOS): no own colony on continent `cid` would
 * admit a Colonist under the labor arm's gate below (NEEDS_COLONISTS and
 * stack + population < wanted + 2), but one elsewhere wants colonists, so a
 * spare Colonist there should wait for a ship.
 */
bool ai_euro_colonist_ferry_wanted(ColonizeTurnContext* ctx, int nation, int cid) {
  if (!ai_euro_improved(ctx, nation) || !ctx->colonies || !ctx->map) {
    return false;
  }
  bool elsewhere = false;
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (!c->active || c->nation_id != nation || !(c->ai_flags & COLONIZE_COLONY_AI_NEEDS_COLONISTS)) {
      continue;
    }
    if (map_continent_id_at(ctx->map, c->x, c->y) != cid) {
      elsewhere = true;
      continue;
    }
    int wanted = ai_euro_colony_wanted_size(ctx->colonies, c);
    if (wanted > 0x10) {
      wanted = 0x10;
    }
    if (ai_euro_20e6_stack_count(ctx, c->x, c->y) + (int)c->population < wanted + 2) {
      return false;
    }
  }
  return elsewhere;
}

/* #1892 (MOD_AI_IMPROVEMENTS): does the goto pathfinder have a step from
 * the unit toward (tx, ty)? Probed without the rng (the anti-backtrack
 * reroll would draw); a director miss spends the unit's moves, so the unit
 * is restored after (explore_auto_step does the same). */
static bool ai_euro_scout_path_probe(ColonizeTurnContext* ctx, ColonizeUnit* u, int tx, int ty) {
  ColonizeWorld w = world_from_turn_ctx(ctx);
  w.rng = NULL;
  const ColonizeUnit saved = *u;
  u->goto_x = tx;
  u->goto_y = ty;
  int nx = 0;
  int ny = 0;
  const bool ok = units_next_goto_step_w(&w, u->id, &nx, &ny);
  *u = saved;
  return ok;
}

/*
 * FUN_521d_20e6 colonist labor loop (raw ~1617-1679): a type-0 Colonist that
 * is not exploring walks to (or joins) the min-score same-continent own
 * colony that wants colonists (+0x1b bit 0x10, i.e.
 * COLONIZE_COLONY_AI_NEEDS_COLONISTS; Indian Converts join regardless).
 * Wanted size = FUN_15eb_0484 clamped ≤16 (a constant 8 in real play — see
 * ai_euro_colony_ring_tier; the old "fortification capacity 8/12/32" reading
 * of this table was an invention, corrected 2026-09-09);
 * candidate only while stack-military + population < wanted + 2.
 * Score = dist>>1, ×need when under-filled, ×2 when full (min-pick,
 * verbatim DOS arithmetic). No candidate:
 *   standing on an own colony → become a Pioneer (tools = 20, DOS orders
 *   0x3d / type 2 / +0x3159 = 0x14);
 *   else (outside WoI) force the explore ring (DOS re-loops with
 *   iStack_6a = 1) — signalled via s->explorer.
 * Returns 0 = not handled, 1 = goto set (act continues), 2 = unit consumed
 * (join / convert — abort the act, the unit may be gone).
 */
static int ai_euro_land_explore_scan_target(
  ColonizeTurnContext* ctx, ColonizeUnit* u, int nation_id, const Ai20e6Unit* unit_state,
  int force_explorer, int* out_x, int* out_y
);
#define AI_EURO_JOIN_FOUND_POP 4
static int ai_euro_20e6_labor_arm(ColonizeTurnContext* ctx, ColonizeUnit* u, Ai20e6Unit* s) {
  /* MOD_AI_IMPROVEMENTS #1892 (not DOS): a Scout whose land holds no village
   * left to visit, no rumour and nothing unseen joins a colony too, or
   * founds one, instead of standing idle for the rest of the game (set by
   * the Scout arm in the 20e6 dispatch). */
  const bool spare_scout = s->scout_spare != 0;
  if (!spare_scout && (s->dos_type != UNITS_KIND_COLONIST || s->explorer)) {
    return 0;
  }
  if (s->is_ship || !ctx->colonies) {
    return 0;
  }
  const bool improved = ai_euro_improved(ctx, u->nation_id);
  int best_id = -1; /* colony id, not the pool slot (#1909) */
  int best_score = 9999;
  /* MOD_AI_IMPROVEMENTS #1939: an expert goes where his skill is wanted. */
  const int expert_target = improved && !spare_scout ? ai_euro_expert_target(ctx, u, s->cid) : -1;
  if (expert_target >= 0) {
    best_id = expert_target;
    best_score = -1; /* skips the #1926 found diversion */
  }
  for (int i = 0; i < COLONIZE_COLONIES_MAX && expert_target < 0; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (!c->active || c->nation_id != s->nation) {
      continue;
    }
    if (map_continent_id_at(ctx->map, c->x, c->y) != s->cid) {
      continue;
    }
    /* MOD_AI_IMPROVEMENTS #1890 (not DOS): a joiner keeps the colony it walks
     * to while the bit flickers (campaign7 all-AI t301: ten Spanish colonists
     * re-aimed every turn as one stack and rarely arrived). */
    const bool walking_here =
      improved && u->col1_ai_plan == 0x33 && u->goto_x == c->x && u->goto_y == c->y;
    if (!(c->ai_flags & COLONIZE_COLONY_AI_NEEDS_COLONISTS) &&
        u->profession != UNITS_JOB_CONVERT && !walking_here) {
      continue; /* 27 = Indian Convert (DOS profession 0x1b) */
    }

    int wanted = ai_euro_colony_wanted_size(ctx->colonies, c); /* FUN_15eb_0484 */
    if (wanted > 0x10) {
      wanted = 0x10;
    }
    const int dist = map_dos_dist(u->x - c->x, u->y - c->y);
    int score = dist >> 1;
    const int need = wanted - (int)c->population;
    if (need > 0) {
      score = need * score;
    }
    if ((int)c->population >= wanted) {
      score <<= 1;
    }
    if (improved) {
      /* #1926: a colonist does most in the smallest colony; DOS's need-weighted
       * min-pick prefers the fullest one and scores 0 for the tile it is on. */
      score = dist + 2 * (int)c->population;
    }
    /* 8aac case 2 = TOTAL units standing on the colony tile (PUSH 0x2 at
     * viceroy_overlays.asm 135593; real 0d38 case-2 body counts every stack
     * member, not just military — corrected 2026-09-06). */
    int stack = ai_euro_20e6_stack_count(ctx, c->x, c->y);
    if (improved) {
      /* #1890: joiners already walking in count against the room. */
      for (int k = 0; k < units_slot_end(ctx->units); ++k) {
        const ColonizeUnit* o = &ctx->units->units[k];
        stack += o->active && o != u && o->nation_id == u->nation_id && o->col1_ai_plan == 0x33 &&
                 o->goto_x == c->x && o->goto_y == c->y && !(o->x == c->x && o->y == c->y);
      }
      if (walking_here) {
        score = -1;
      }
    }
    if (stack + (int)c->population < wanted + 2 && score < best_score) {
      best_score = score;
      best_id = c->id;
    }
  }
  /* MOD_AI_IMPROVEMENTS #1926 (not DOS): a colonist whose best colony already
   * has AI_EURO_JOIN_FOUND_POP people founds a new one when the explorer ring
   * scan has a site for it, rather than topping the colony up to its wanted
   * size first (second discard game: England sat at two colonies 1521-1612). */
  if (best_id >= 0 && improved && !s->woi && u->profession != UNITS_JOB_CONVERT && best_score >= 0) {
    const ColonizeColony* c = colonies_get(ctx->colonies, best_id);
    if (c && (int)c->population >= AI_EURO_JOIN_FOUND_POP) {
      const uint8_t fatigue = ai_euro_20e6_hold_scratch(u)[0];
      int fx = 0;
      int fy = 0;
      const int site = ai_euro_land_explore_scan_target(ctx, u, u->nation_id, s, 1, &fx, &fy);
      ai_euro_20e6_hold_scratch(u)[0] = fatigue;
      if (site != 0) {
        s->explorer = 1;
        return 0;
      }
    }
  }
  if (best_id >= 0) {
    const ColonizeColony* c = colonies_get(ctx->colonies, best_id);
    if (!c) {
      return 0;
    }
    if (u->x == c->x && u->y == c->y) {
      /*
       * DOS-LITERAL FUN_521d_20e6 raw 89345 -> FUN_291f_09a4 -> FUN_364b_1b1a:
       * 0c72 (26e4 claim stamp), 0c22 (3930 plot pass), then 0c4a admits the
       * unit and 0c36 = FUN_15eb_1068(idx, 0) (asm 364b:1b3a pushes 0 under
       * the index): occupation 0, no plot. The plot comes from the colony's
       * next 3930 pass, not from a 28c8 seat here.
       */
      const ColonizeWorld w = world_from_turn_ctx(ctx);
      colonies_26e4_claim_stamp(&w, c);
      colonies_recompute_plots_w(&w, best_id);
      const int idx = colonies_admit_unit_idle_w(&w, best_id, u->id);
      ColonizeColony* jc = colonies_get_mut(ctx->colonies, best_id);
      if (idx >= 0 && jc) {
        jc->colonists[idx].field_job = 0;
      }
      return 2; /* FUN_1000_9b94 join; unit consumed either way (8b24) */
    }
    /* OVL14 2f..3000: `MOV DX,0x33; JMP LAB_27f5` -> FUN_521d_20c6: plan '3',
     * act state 0x0b bound to the colony (arrival exhausts MP, 1427_155e). */
    u->col1_ai_plan = 0x33;
    ai_euro_set_goto(u, AI_EURO_ACT_GOAL, c->x, c->y);
    return 1;
  }
  if (spare_scout) {
    if (!s->woi) {
      s->explorer = 1; /* #1892: the ring scan may found with it */
    }
    return 0; /* no colony wants it: explore and found as DOS does */
  }
  /* MOD_AI_IMPROVEMENTS (not DOS): the 20 tools come out of the colony's
   * stock; without them the colonist stays a colonist. */
  ColonizeColony* labor_home =
    s->home_colony >= 0 ? colonies_get_mut(ctx->colonies, s->home_colony) : NULL;
  if (s->home_dist == 0 && s->home_colony >= 0 &&
      (!improved || (labor_home && labor_home->stock[COLONIZE_CARGO_TOOLS] -
                                     ai_euro_colony_build_tools(ctx, labor_home->nation_id, labor_home) >=
                                   UNITS_EQUIP_TOOLS_STEP))) { /* #1897: not the build's tools */
    if (improved) {
      labor_home->stock[COLONIZE_CARGO_TOOLS] -= UNITS_EQUIP_TOOLS_STEP;
    }
    /*
     * DOS-LITERAL FUN_521d_20e6 raw 89350-89357 — the labor-band fall-through
     * for a unit standing on its own colony with nothing left to staff:
     *   unit[+0x314b] = 0x3d; unit[+0x3146] = 2; unit[+0x3159] = 0x14;
     *   FUN_281f_0934(unit); goto LAB_521d_5a78;
     * i.e. the surplus colonist BECOMES a Pioneer (type 2) carrying exactly 20
     * tools — the tools write is unconditional, not a `< 20` floor. The port
     * wrote only the floor, so no AI colonist ever changed type and the 5952
     * equip arm / 5d04 Europe arm (both gated on `unit_type_counts[n][2] == 0`)
     * kept re-arming (port_bugs.md #614).
     */
    u->col1_ai_plan = 0x3d; /* +0x314b */
    {
      const int pioneer_type = ai_euro_5d04_port_type_for(ctx->units, 2);
      if (pioneer_type >= 0) {
        u->type_index = pioneer_type; /* +0x3146 = 2 */
      }
    }
    u->tools = UNITS_EQUIP_TOOLS_STEP; /* +0x3159 = 0x14, unconditional */
    u->moves = 0;                      /* FUN_281f_0934 */
    return 2;
  }
  if (!s->woi) {
    s->explorer = 1; /* DOS: iStack_6a = 1, re-run the ring as an explorer */
  }
  return 0;
}

/*
 * MOD_AI_IMPROVEMENTS 4.9 (not DOS; ai_euro_improvement_spec.md): the site
 * scan's native term for England, France and the Netherlands. Returns -1 for
 * a site next to a village (distance 1), however strong the nation is;
 * otherwise the DOS per-village penalty summed over every village within
 * range instead of the nearest one, with no France halving and no combat
 * discount for France, plus AI_EURO_SITE_CLAIM_PENALTY per ring plot a tribe
 * claims (colonies_indian_claim_tribe_from_w).
 */
#define AI_EURO_SITE_CLAIM_PENALTY 3
static int ai_euro_land_site_native_penalty(
  const ColonizeTurnContext* ctx, int nation_id, int cid, int tx, int ty, int rival_strength_fatigue
) {
  const ColonizeCol1Save* col1 = ctx->col1_ok ? ctx->col1 : NULL;
  if (!col1 || !col1->tribe) {
    return 0;
  }
  int total = 0;
  for (uint16_t i = 0; i < col1->head.tribe_count; ++i) {
    const ColonizeCol1Tribe* v = &col1->tribe[i];
    if (v->nation_id < 4 || v->nation_id > 11) {
      continue;
    }
    const int vd = map_dos_dist(tx - (int)v->x, ty - (int)v->y);
    if (vd <= 1) {
      return -1;
    }
    const int vcid = map_continent_id_at(ctx->map, (int)v->x, (int)v->y);
    int d = vd;
    if (ai_euro_20e6_own_colonies_on(ctx, nation_id, vcid) == 0) {
      d += 1;
    }
    if (d >= 6) {
      continue;
    }
    const int rel = ai_diplo_indian_alarm(col1, (int)v->nation_id, nation_id);
    const int quart = rel < 25 ? 0 : rel < 50 ? 1 : rel < 75 ? 2 : 3;
    const int tech = col1->indian[(int)v->nation_id - 4].tech;
    int base = (tech + quart + 3) * 2;
    if (vcid != cid) {
      base >>= 1;
    }
    int pen = base >> 1;
    if (d < 5) {
      pen += base;
    }
    if (d < 4) {
      pen += base * 2;
    }
    if (d < 3) {
      pen += base * 4;
    }
    if (v->state.capital) {
      pen <<= 1;
    }
    if (founding_fathers_nation_has(col1, nation_id, FF_POCAHONTAS)) {
      pen >>= 1;
    }
    if (rival_strength_fatigue > 0x28) {
      pen >>= 1;
    }
    if (nation_id != 1) {
      pen -= ai_euro_20e6_combat_value_on(ctx, nation_id, vcid);
    }
    if (pen > 0) {
      total += pen;
    }
  }
  const ColonizeWorld w = world_from_turn_ctx(ctx);
  for (int k = 0; k < 8; ++k) {
    if (colonies_indian_claim_tribe_from_w(&w, nation_id, tx, ty, tx + MAP_DIR8_DX[k], ty + MAP_DIR8_DY[k]) >= 0) {
      total += AI_EURO_SITE_CLAIM_PENALTY;
    }
  }
  return total;
}

/*
 * FUN_521d_20e6 explore ring (LAB_521d_2912 → 2a59), structural port of the
 * DOS windowed best-tile scan. Was a thin radius-5 scan (2026-08-15); now the
 * raw scoring: explore-nibble ×4 base, colony pull −(d−9)² own / −(a2−d)²
 * foreign (a2 = 7 with own colonies on the continent, else 5; skip d<2, skip
 * d==2 own, −20 d==2 foreign), village penalty (pop + relation + 3)×2 scaled
 * by distance bands / capital / nation quirks / −0x6a8e discount, explorer
 * bonus (+50% when no own colony here, ×2 colonists, +local_12>>tier, +16
 * when an explore goal exists). Radius 3 (DOS local_12 rival-strength term
 * read as 0 — see block header). Coastal gate = FUN_15eb_00a2 any-neighbour-
 * ocean via map_tile_is_coastal. Skips class 0x1b (@TOOMOUNTAIN) and tiles another own
 * unit is already committed to (unit+0x314c==7) within the radius-2 ring.
 */
static int ai_euro_land_explore_scan_target(
  ColonizeTurnContext* ctx, ColonizeUnit* u, int nation_id, const Ai20e6Unit* unit_state,
  int force_explorer, int* out_x, int* out_y
) {
  if (!ctx || !ctx->map || !u || !unit_state || !out_x || !out_y) {
    return 0;
  }
  Ai20e6Unit s = *unit_state;
  if (force_explorer) {
    s.explorer = 1; /* labor-loop fall-through: DOS re-loops with iStack_6a=1 */
  }
  if (s.cid < 0) {
    return 0; /* not on a mapped landmass (e.g. still in Europe) */
  }
  /* MOD_AI_IMPROVEMENTS #1953 (not DOS): with the colony pool full every
   * found is refused, and the founder would retry its tile every turn
   * (discard-start t250+: three Spanish colonists, 114 refusals); no site
   * sends it to the labor arm, which joins it to a colony. */
  if (ai_euro_improved(ctx, nation_id) && ctx->colonies && ctx->colonies->colony_count >= colonies_cap()) {
    return 0;
  }
  int tier = 3;
  const int tally_a = (ctx->col1_ok && ctx->col1 && s.cid < 16)
                        ? (int)ctx->col1->post_map.continent_tally_a[s.cid]
                        : 0;
  if (tally_a < 9) {
    tier = 0;
  } else if (tally_a < 0x19) {
    tier = 1;
  } else if (tally_a < 0x31) {
    tier = 2;
  }
  /*
   * Raw ~1600-1607: explorer pass bumps unit+0x3154 (cap 0x7f), then
   * local_12 = −0x6168[cid]*8 + that counter. Both terms live now
   * (s_euro_rival_strength writer / ai_euro_s_20e6_explore_fatigue).
   */
  /* The bump tests iStack_14, not iStack_6a: the labor-loop re-entry
   * (force_explorer) scans without it (independence 1->2, Spanish
   * colonist at (49,25)). */
  if (s.prio14 != 0 && ai_euro_20e6_hold_scratch(u)[0] < 0x7f) {
    ai_euro_20e6_hold_scratch(u)[0]++;
  }
  const int rival_strength_fatigue = ai_euro_20e6_rival_strength_fatigue(ctx, u, nation_id, s.cid); /* DOS local_12 */
  int radius = 3;
  if (rival_strength_fatigue > 0x1f) {
    radius = 2;
  }
  if (rival_strength_fatigue > 0x3f) {
    radius = 1;
  }
  const int own_here = ai_euro_20e6_own_colonies_on(ctx, nation_id, s.cid);
  /* Raw 89078 `0116(nation, x, y, 6)` — the primary-table explore probe.
   * DOS hoists it above the do-loop; hoisting is unobservable because the only
   * other code-6 op in the loop (`001c`, wired at the LAB_2912 entry in
   * ai_euro_20e6_land_act) touches the *secondary* table.
   *
   * AK-51: this read is a constant 0 and every term it feeds below is inert.
   * Nothing in src/ ever upserts AI_GOAL_EXPLORE into the primary table, and
   * DOS's own code-6 writer (`0214`, raw 89278) is dead too — see the note at
   * ai_goals.h:24-31. Faithful dead arithmetic; keep it as DOS spells it. */
  const int explore_goal = ai_goals_max_primary_prio(nation_id, u->x, u->y, AI_GOAL_EXPLORE);
  /* Spain keeps the DOS terms (ai_euro_improvement_spec.md 4.9). */
  const bool improved_any = ai_euro_improved(ctx, nation_id);
  const bool improved_sites = nation_id != 2 && improved_any;
  /* #1905: islets with lumber and, beside 2+ own coastal colonies, inland. */
  const bool wide_sites = ai_euro_land_wide_sites(ctx, nation_id);
  const bool inland_open = wide_sites && ai_euro_land_own_coastal_on(ctx, nation_id, s.cid) >= 2;
  int best = -999;
  int best_nib = 0;
  int bx = u->x;
  int by = u->y;
  for (int ty = u->y - radius; ty <= u->y + radius; ++ty) {
    for (int tx = u->x - radius; tx <= u->x + radius; ++tx) {
      if (tx < 0 || ty < 0 || tx >= ctx->map->width || ty >= ctx->map->height) {
        continue;
      }
      const int pres = ai_euro_20e6_tribe_or_presence(ctx, tx, ty);
      if (!(pres < 0 || pres == nation_id)) {
        continue;
      }
      if (!map_tile_is_land(ctx->map, tx, ty) || map_continent_id_at(ctx->map, tx, ty) != s.cid) {
        continue;
      }
      /* FUN_1000_893a & 0xf — real seen-plane site-score nibble (fallback
       * inside the helper for nibble-less generated maps). */
      int nib = ai_euro_20e6_site_nibble(ctx, tx, ty, nation_id);
      int score = nib * 4;
      /* DOS bug, reproduced in DOS mode only (docs/tolerated_dos_bugs_ai.md TB-9):
       * raw 89123-89125 adds 0x10 when the scanned tile is the absolute tile
       * (0,0), never a land site; the port omits it. Fixed under
       * !dos_buggy_behavior(): the bonus goes to the unit's own tile. */
      if (!dos_buggy_behavior() && tx == u->x && ty == u->y) {
        score += 0x10;
      }
      if (map_dos_terr_class_at(ctx->map, tx, ty) == 0x1b) {
        continue; /* class 0x1b, @TOOMOUNTAIN */
      }
      if (improved_any && ai_euro_land_islet_blocked(ctx->map, tx, ty, wide_sites)) {
        continue; /* MOD_AI_IMPROVEMENTS: no colony on an islet (#1905: unless wide, with lumber) */
      }
      /* MOD_AI_IMPROVEMENTS #1910 (not DOS): a site needs its own lumber. */
      if (improved_any && ai_euro_land_poor_site(ctx->map, tx, ty)) {
        continue;
      }
      /* MOD_AI_IMPROVEMENTS (not DOS): no site within 3 tiles of a war
       * enemy's armed unit or colony; Spain founded (45,39), 3 tiles from
       * French Martinique, three times, each lost the next turn (discard game
       * t303-t335). */
      if (improved_any && ai_euro_improved_war_enemy_near(ctx, nation_id, tx, ty, 3, true)) {
        continue;
      }
      /* raw 89134: `0d12(x,y) && 06b4(DS:0x8dba, DS:0x8dbc) == 1` — a water
       * neighbour whose lowest region id is the open sea; a tile touching only
       * a lake is not a site (DOSBox america 110->111: English Pioneer at
       * (38,51) beside the one-tile lake (36,51) wanders in DOS, the port
       * sent it to (37,52) as plan '2'). */
      const int coastal = map_tile_is_open_sea_adjacent(ctx->map, tx, ty) ? 1 : 0;
      /* MOD_AI_IMPROVEMENTS #1905 (not DOS): an inland tile is scored like a
       * coastal one once inland_open and an own colony is within 5 steps. */
      const bool inland_site = !coastal && inland_open && ai_euro_land_inland_site_ok(ctx, nation_id, s.cid, tx, ty);
      if (!coastal && !inland_site) {
        /* raw 89134-89138: local_4c = 0 (and a dead `local_50 == 8` score
         * zero); the best-site compare (raw 89257) sits inside the coastal
         * `else`, so an inland tile is never a candidate (port_bugs.md #971). */
        continue;
      } else {
        int cd = 9999;
        const int ncol = ai_euro_20e6_nearest_colony(ctx, tx, ty, -1, s.cid, &cd);
        if (ncol >= 0) {
          if (cd < 2) {
            continue;
          }
          const ColonizeColony* nc = colonies_get(ctx->colonies, ncol);
          if (nc && nc->nation_id == nation_id) {
            if (cd == 2) {
              continue;
            }
            if (cd < 9) {
              score += -(cd - 9) * (cd - 9);
            }
          } else {
            if (cd == 2) {
              score -= 0x14;
            }
            const int ring_distance_min = own_here ? 7 : 5;
            if (cd < ring_distance_min) {
              score += -(ring_distance_min - cd) * (ring_distance_min - cd);
            }
          }
        }
        /* Another own unit already committed (act_state 7) to this ring? */
        int free_site = 1;
        for (int r = 0; r < 9 && free_site; ++r) {
          const int rx = (r < 8) ? tx + MAP_DIR8_DX[r] : tx;
          const int ry = (r < 8) ? ty + MAP_DIR8_DY[r] : ty;
          /* raw 89176-89184: 07e0 / 02e4 walk the whole tile chain
           * (port_bugs.md #1655), not just its first unit. */
          for (int oid = units_tile_head_id_at(ctx->units, rx, ry); oid >= 0;
               oid = units_tile_chain_next_id(ctx->units, oid)) {
            const ColonizeUnit* ou = units_get_const(ctx->units, oid);
            if (ou && oid != u->id && ou->orders == UNITS_ORDER_BUILD_COLONY) {
              free_site = 0;
            }
          }
        }
        if (!free_site) {
          continue;
        }
        /* Village proximity penalty (raw ~1395-1440). */
        int vd = 9999;
        const int vi = ai_euro_20e6_nearest_village(ctx, tx, ty, &vd);
        if (improved_sites) {
          /* MOD_AI_IMPROVEMENTS 4.9 (not DOS): never next to a village;
           * every village in range and every claimed ring plot costs. */
          const int pen = ai_euro_land_site_native_penalty(ctx, nation_id, s.cid, tx, ty, rival_strength_fatigue);
          if (pen < 0) {
            continue;
          }
          score -= pen;
        } else if (vi >= 0 && vd < 9999) {
          const ColonizeCol1Tribe* v = &ctx->col1->tribe[vi];
          const int vcid = map_continent_id_at(ctx->map, (int)v->x, (int)v->y);
          int d = vd;
          if (ai_euro_20e6_own_colonies_on(ctx, nation_id, vcid) == 0) {
            d += 1;
          }
          if (d < 6) {
            const int rel = ai_diplo_indian_alarm(ctx->col1, (int)v->nation_id, nation_id);
            const int quart = rel < 25 ? 0 : rel < 50 ? 1 : rel < 75 ? 2 : 3;
            /* FUN_521d_20e6 raw 89200: DS:8d4e points to the Indian
             * nation record (15dc:0006), whose +2 is tech, not village
             * population. The wrong penalty displaced the #530 site. */
            const int ind = (int)v->nation_id - 4;
            const int tech = ctx->col1->indian[(ind >= 0 && ind < 8) ? ind : 0].tech;
            int base = (tech + quart + 3) * 2;
            if (vcid != s.cid) {
              base >>= 1;
            }
            int pen = base >> 1;
            if (d < 5) {
              pen += base;
            }
            if (d < 4) {
              pen += base * 2;
            }
            if (d < 3) {
              pen += base * 4;
            }
            if (d < 2) {
              pen += base * 8;
            }
            if (v->state.capital) {
              pen <<= 1;
            }
            if (nation_id == 1) {
              pen >>= 1;
            }
            if (founding_fathers_nation_has(ctx->col1, nation_id, FF_POCAHONTAS)) {
              pen >>= 1;
            }
            if (nation_id == 2) {
              pen >>= 2;
            }
            if (rival_strength_fatigue > 0x28) {
              pen >>= 1;
            }
            pen -= ai_euro_20e6_combat_value_on(ctx, nation_id, vcid);
            if (pen < 0) {
              pen = 0;
            }
            score -= pen;
          }
        }
        if (s.explorer && nib > 3) {
          if (own_here == 0) {
            score += score >> 1;
          }
          if (s.dos_type == UNITS_KIND_COLONIST) {
            score <<= 1;
          }
          score += rival_strength_fatigue >> tier;
          if (explore_goal != 0) {
            score += 0x10;
          }
        }
      }
      if (score >= best) {
        best = score;
        best_nib = nib;
        bx = tx;
        by = ty;
      }
    }
  }
  if (getenv("AI_EA_TRACE")) {
    fprintf(stderr, "[site] u%d (%d,%d) best %d nib %d at (%d,%d) radius %d fatigue %d tier %d own %d\n", u->id, u->x, u->y,
            best, best_nib, bx, by, radius, rival_strength_fatigue, tier, own_here);
  }
  if (best_nib <= 0) {
    return 0;
  }
  /*
   * DOS raw 89270-89280 / asm 002e10-002e72:
   *     if (best_nib > 0) {
   *       if (iStack_6a) { ...move to (bx,by), or act_state = 7 when here... }
   *       else 0214(nation, x + dx[dir], y + dy[dir], 6, 2);   // raw 89278
   *     }
   * **The `else` is unreachable.** `iStack_6a` is the explorer flag at
   * [BP-0x68]; the whole scan is entered only through
   * `CMP word [BP-0x68],0 / JNZ 0029b6` (asm 135058-135060) and nothing
   * between 0029b6 and 002e1a writes that slot — verified by scanning every
   * `[BP + -0x68]` reference across the 20e6 body (writes only in the
   * prologue flag block and at raw 89361, both outside the range). So the
   * second `CMP word [BP-0x68],0` at 002e1a (asm 135468, same four bytes
   * `83 7e 98 00`) can never take the JZ, and `0072f4`/`0214` at 002e4a is
   * compiler-preserved dead code — its only call site anywhere in the game
   * (grep of both decompiles + both asm listings: one hit each for
   * `thunk_FUN_2a1f_04c4` / `FUN_OVL14_L0000__0072f4`).
   * Consequence: goal code 6 is never written to either table in DOS, so
   * `explore_goal` above is a constant 0 in DOS too and the `+0x10` bonus at
   * the explorer arm never fires. NOT ported deliberately — wiring it would
   * manufacture goals DOS does not have and, via 0342's promote, feed the
   * primary table on the next nation turn.
   */
  /*
   * DOS-LITERAL FUN_521d_20e6 raw 89272-89275 (port_bugs.md #683): the best site is
   * the tile the unit already stands on, so 20e6 commits it instead of walking
   *     *(param_1 * 0x1c + 0x314c) = 7;  goto LAB_521d_5a78;
   * i.e. act_state 7 = UNITS_ORDER_BUILD_COLONY, the same byte the human Build
   * handler writes at raw 45657 right before FUN_291f_01fa. This is the ONLY
   * writer of act_state 7 in the AI, and it is what makes the two ring scans
   * that read it live: this function's own raw-89182 "another founder already
   * committed inside the ring" reject, and the human @TOONEARBUILD scan at raw
   * 45670. Returning 2 here rather than writing through the const unit keeps
   * the write at the caller, which owns `u`.
   */
  if (bx == u->x && by == u->y) {
    return 2;
  }
  *out_x = bx;
  *out_y = by;
  return 1;
}

/* MOD_AI_IMPROVEMENTS (not DOS): the explorer ring scan above as a probe for
 * a Pioneer on the job list. 1 = a site in the ring, 2 = standing on the best
 * one, 0 = none. The scan's fatigue bump is undone, so the probe leaves no
 * trace; 20e6 runs the real scan if the Pioneer is released. */
/* MOD_AI_IMPROVEMENTS #1905 (not DOS): an improved nation holding 3+ colonies
 * and 20+ colonists may also found on a small island (with a forest in the
 * ring for lumber) and inland (ai_euro_land_inland_site_ok). */
bool ai_euro_land_wide_sites(const ColonizeTurnContext* ctx, int nation) {
  if (!ctx || !ctx->colonies || !ai_euro_improved(ctx, nation)) {
    return false;
  }
  int cols = 0;
  int pop = 0;
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (c->active && c->nation_id == nation) {
      ++cols;
      pop += c->population;
    }
  }
  return cols >= 3 && pop >= 20;
}

/* #1905/#1910: lumber tiles among the eight around (x, y). */
static int ai_euro_land_ring_lumber(const ColonizeWorldMap* map, int x, int y) {
  int n = 0;
  for (int k = 0; k < 8; ++k) {
    const int ax = x + MAP_DIR8_DX[k];
    const int ay = y + MAP_DIR8_DY[k];
    n += map_coords_inset(map, ax, ay) && map_tile_is_land(map, ax, ay) &&
         colony_yield_for_tile(map, ax, ay, COLONIZE_JOB_LUMBERJACK) > 0;
  }
  return n;
}

/* #1910: (x, y) with under AI_EURO_SITE_MIN_LUMBER lumber plots around it. */
bool ai_euro_land_poor_site(const ColonizeWorldMap* map, int x, int y) {
  return ai_euro_land_ring_lumber(map, x, y) < AI_EURO_SITE_MIN_LUMBER;
}

/* #1905: false when (x, y) is on an islet the nation may not found on: below
 * AI_EURO_MIN_SITE_LAND tiles, unless `wide` and the ring has lumber. */
bool ai_euro_land_islet_blocked(const ColonizeWorldMap* map, int x, int y, bool wide) {
  if (!ai_euro_land_mass_below(map, x, y, AI_EURO_MIN_SITE_LAND)) {
    return false;
  }
  return !(wide && ai_euro_land_ring_lumber(map, x, y) > 0);
}

/* #1905: own colonies on continent `cid` that touch open sea. */
static int ai_euro_land_own_coastal_on(const ColonizeTurnContext* ctx, int nation, int cid) {
  int n = 0;
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    n += c->active && c->nation_id == nation && map_continent_id_at(ctx->map, c->x, c->y) == cid &&
         map_tile_is_open_sea_adjacent(ctx->map, c->x, c->y);
  }
  return n;
}

/* #1905: an inland tile is a site only within 5 steps of an own colony
 * (coastal or not) on the same continent. */
static bool ai_euro_land_inland_site_ok(const ColonizeTurnContext* ctx, int nation, int cid, int x, int y) {
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (!c->active || c->nation_id != nation || map_continent_id_at(ctx->map, c->x, c->y) != cid) {
      continue;
    }
    const int dx = abs(c->x - x);
    const int dy = abs(c->y - y);
    if ((dx > dy ? dx : dy) <= 5) {
      return true;
    }
  }
  return false;
}

/* Bounded flood fill: true when the land mass at (x, y) has fewer than `n`
 * tiles (n <= 16). Continent ids are clamped to a nibble, so two land masses
 * can share one id and the id tallies cannot tell an islet from its coast. */
bool ai_euro_land_mass_below(const ColonizeWorldMap* map, int x, int y, int n) {
  int qx[16];
  int qy[16];
  int count = 0;
  if (!map_tile_is_land(map, x, y)) {
    return true;
  }
  qx[count] = x;
  qy[count] = y;
  ++count;
  for (int i = 0; i < count; ++i) {
    for (int k = 0; k < 8; ++k) {
      const int ax = qx[i] + MAP_DIR8_DX[k];
      const int ay = qy[i] + MAP_DIR8_DY[k];
      if (!map_coords_inset(map, ax, ay) || !map_tile_is_land(map, ax, ay)) {
        continue;
      }
      bool seen = false;
      for (int j = 0; j < count && !seen; ++j) {
        seen = qx[j] == ax && qy[j] == ay;
      }
      if (!seen) {
        if (count + 1 >= n) {
          return false;
        }
        qx[count] = ax;
        qy[count] = ay;
        ++count;
      }
    }
  }
  return true;
}

int ai_euro_20e6_site_probe(ColonizeTurnContext* ctx, ColonizeUnit* u, int nation_id) {
  Ai20e6Unit s;
  ai_euro_20e6_prologue(ctx, u, nation_id, &s);
  const ColonizeWorld cw = world_from_turn_ctx(ctx);
  s.prio14 = ai_goals_composite_unit_priority_w(&cw, s.nation, u->x, u->y, s.dos_type, u->profession, s.turn,
                                                colonies_count_for_nation(ctx->colonies, s.nation));
  if (s.prio14 == 0) {
    return 0; /* iStack_6a needs a non-zero priority: no explorer pass */
  }
  s.explorer = 1;
  const uint8_t fatigue = ai_euro_20e6_hold_scratch(u)[0];
  int fx = 0;
  int fy = 0;
  const int r = ai_euro_land_explore_scan_target(ctx, u, nation_id, &s, 1, &fx, &fy);
  ai_euro_20e6_hold_scratch(u)[0] = fatigue;
  return r;
}

/*
 * LAB_521d_52aa attack term — odds core byte-shaped from the asm
 * (viceroy_overlays.asm:139036+, 2026-08-27; the C there is register-garbage):
 *   base = FUN_1000_9c04(unit, x, y, 0, 0)          = FUN_5fef_1b0e probe mode:
 *          (atk_strength << 3) / (def_strength + 1)  (combat_land/naval_engage)
 *   a    = FUN_1000_8aac(foe, 0) + 1                 = Σ @UNIT col9 over the foe stack + 1
 *   d    = max(FUN_1000_8aac(foe, 2), 1)             = TOTAL foe stack size
 * (case 2 re-decoded byte-exact 2026-09-06: it counts every stack member;
 * the old "# military types" reading was case 4's body)
 *   odds = ((a / d) * base) / max(@UNIT col9[own type], 1)
 * (8aac = FUN_281f_08bc → FUN_1427_0d38, the stack query dispatcher, cases
 * decoded from its jump table; col9 = DS:0x5239 = the @UNIT cost column,
 * see ai_euro_20e6_unit_col9 — non-zero for every land type.) Then the transcribed
 * modifiers: ×3 own-colony tile, ×2 village, Artillery in the open → 0,
 * ×3 when flags&0x10 and stance==4, clamp 0..1000, <12 → −999 else +odds×4,
 * and the Soldier/Dragoon vs colony mass gate (8aac case 0xb, below).
 */
COLONIZE_INTERNAL int ai_euro_20e6_attack_term(
  ColonizeTurnContext* ctx, const ColonizeUnit* u, const Ai20e6Unit* s, int nx, int ny, int foe_id, int* score
) {
  if (s->combat == 0) {
    return 0;
  }
  ColonizeCombatStrengthCtx sctx = combat_strength_ctx_from_turn(ctx);
  /* local_5c (FUN_281f_07e0, raw 88685): the a/d stack factors below read
   * the real tile unit even when the probe falls to the militia arm. */
  const int tile_unit = foe_id;
  /* FUN_5fef_0000's soft tier is off on a colony tile: colonists standing
   * there are no defender, so the probe takes the militia arm below
   * (DOSBox independence 8->9: a crown Regular beside Fort Nassau draws the
   * rand(0, 12) colonist pick). */
  if (foe_id >= 0 && !s->is_ship && ctx->colonies) {
    const ColonizeUnit* fu = units_get_const(ctx->units, foe_id);
    const ColonizeColony* fc = colonies_get(ctx->colonies, colonies_id_at(ctx->colonies, nx, ny));
    if (fu && fc && fc->active && !units_is_combat_role(ctx->units, fu)) {
      bool armed = false;
      for (int i = 0; i < units_slot_end(ctx->units) && !armed; ++i) {
        const ColonizeUnit* o = &ctx->units->units[i];
        armed = o->active && o->aboard_ship_id < 0 && o->x == nx && o->y == ny &&
                o->nation_id != u->nation_id && !units_is_sea(ctx->units, o->id) &&
                units_is_combat_role(ctx->units, o);
      }
      if (!armed) {
        foe_id = -1;
      }
    }
  }
  /* base = 1b0e probe: (atk << 3) / (def + 1). No foe on the tile: an empty
   * village or Euro colony gets 1b0e's temporary defender for the probe
   * (below); any other empty tile scores defence 0. */
  int base;
  if (foe_id >= 0) {
    ColonizeCombatEngageResult er;
    memset(&er, 0, sizeof(er));
    /* The probe fights 2a1f_0458's pick (FUN_5fef_0000), the tile's best
     * defender, not whichever unit tops the stack (DOSBox independence 8->9:
     * a crown Artillery facing New Amsterdam's garrison scores no attack). */
    {
      const int best =
        units_best_defender_at(ctx->units, ctx->col1_ok ? ctx->col1 : NULL, nx, ny, u->id, u->id);
      if (best >= 0) {
        foe_id = best;
      }
    }
    if (s->is_ship) {
      combat_naval_engage(&sctx, u->id, foe_id, &er);
    } else {
      combat_land_engage(&sctx, u->id, foe_id, &er);
    }
    base = (er.atk_strength << 3) / (er.def_strength + 1);
  } else {
    /* FUN_5fef_1b0e probe mode (raw 100361-100392): an empty village gets its
     * temporary Brave (FUN_291f_0a20) even when only scoring, and the odds
     * run against it; it is removed again at the probe's end. */
    const int vn = ai_euro_village_nation_at(ctx->col1_ok ? ctx->col1 : NULL, nx, ny);
    const int village_temp_defender_id = (vn >= 4 && !s->is_ship && ctx->col1_ok && ctx->col1)
      ? units_spawn_village_temp_defender(ctx->units, ctx->col1, nx, ny, vn, u->id) : -1;
    /* FUN_5fef_1b0e probe mode on an undefended Euro colony (raw
     * 100419-100429): the colonist pick `rand(0, colony +0x1f - 1)` is drawn
     * and the militia phantom (Revere-armed when the town holds the
     * muskets) stands in for the roll, then evaporates. DOSBox independence
     * 5->6: a crown Regular beside empty Quebec draws (0,4) while scoring. */
    const ColonizeColony* ecol = NULL;
    if (village_temp_defender_id < 0 && !s->is_ship && ctx->colonies && ctx->col1_ok && ctx->col1) {
      const int ecid = colonies_id_at(ctx->colonies, nx, ny);
      ecol = ecid >= 0 ? colonies_get(ctx->colonies, ecid) : NULL;
      if (ecol && (!ecol->active || ecol->nation_id < 0 || ecol->nation_id > 3 ||
                   ecol->nation_id == u->nation_id || ecol->colonist_count <= 0)) {
        ecol = NULL;
      }
    }
    int colony_phantom_defender_id = -1;
    if (ecol) {
      if (ctx->rng) {
        (void)dos_rng_range(ctx->rng, 0, ecol->colonist_count - 1);
      }
      const bool revere = founding_fathers_revere_should_auto_arm(
        ctx->col1, ecol->nation_id, false, ecol->stock[COLONIZE_CARGO_MUSKETS]
      );
      colony_phantom_defender_id = units_spawn_colony_temp_defender(ctx->units, ecol, revere);
    }
    if (village_temp_defender_id >= 0 || colony_phantom_defender_id >= 0) {
      ColonizeCombatEngageResult er;
      memset(&er, 0, sizeof(er));
      if (colony_phantom_defender_id >= 0) {
        combat_set_auto_defender(true);
      }
      combat_land_engage(&sctx, u->id, village_temp_defender_id >= 0 ? village_temp_defender_id : colony_phantom_defender_id, &er);
      if (colony_phantom_defender_id >= 0) {
        combat_set_auto_defender(false);
      }
      base = (er.atk_strength << 3) / (er.def_strength + 1);
      units_despawn(ctx->units, village_temp_defender_id >= 0 ? village_temp_defender_id : colony_phantom_defender_id);
    } else {
      base = (combat_unit_base_x8(&sctx, u->id, 1, NULL) << 3) / 1;
    }
  }
  /* 8aac(foe, 0) + 1 and max(8aac(foe, 2), 1) over the whole foe stack at
   * (nx, ny); case 2 = total stack size (byte-exact 0d38 decode).
   * FUN_521d_20e6 raw 88888-88897 pass local_5c, so an unarmed colony stack
   * still counts (tile_unit, not the probe's foe_id). */
  int col9_sum = 0;
  int stack = 0;
  if (tile_unit >= 0) {
    /* Slot walk (Leads 2, 2026-09-10): `i` is an array index, not a unit id.
     * Riders count: DOS keeps them in the tile chain (DOSBox independence
     * 7->8: two Artillery aboard at a Dutch Frigate's tile make the crown
     * Man-O-War's stack 4 and its odds too poor to attack). */
    for (int i = 0; i < units_slot_end(ctx->units); ++i) {
      const ColonizeUnit* o = &ctx->units->units[i];
      if (!o->active || o->x != nx || o->y != ny) {
        continue;
      }
      if (o->aboard_ship_id >= 0) {
        const ColonizeUnit* hull = units_get_const(ctx->units, o->aboard_ship_id);
        if (!hull || hull->x != nx || hull->y != ny) {
          continue;
        }
      }
      col9_sum += ai_euro_20e6_unit_col9(ctx->units, o);
      stack++;
    }
  }
  const int a = col9_sum + 1;
  const int d = stack < 1 ? 1 : stack;
  int odds = (a / d) * base;
  {
    const int own_c9 = ai_euro_20e6_unit_col9(ctx->units, u);
    odds /= own_c9 < 1 ? 1 : own_c9;
  }
  int settlement = 0;
  if (ai_euro_20e6_colony_owner_at(ctx, nx, ny) >= 0) {
    odds *= 3;
    settlement = 1;
  }
  if (ai_euro_village_nation_at(ctx->col1_ok ? ctx->col1 : NULL, nx, ny) >= 0) {
    odds <<= 1;
    settlement = 1;
  }
  /* MOD_AI_IMPROVEMENTS (not DOS): an improved nation's Artillery strikes
   * from its own colony at a war enemy in the open when another armed unit
   * stays behind on the tile; the odds gate below still applies. DOS zeroes
   * every open-field Artillery attack, so Spain's colony Artillery never hit
   * the French siege stacks beside its walls (discard game t343-t355). */
  const bool sally = s->dos_type == UNITS_KIND_ARTILLERY && !settlement && s->home_dist == 0 &&
                     ai_euro_improved(ctx, s->nation) && ctx->col1_ok && ctx->col1 && tile_unit >= 0 &&
                     ai_diplo_at_war(ctx->col1, s->nation, units_get_const(ctx->units, tile_unit)->nation_id) &&
                     ai_euro_20e6_tile_armed(ctx, s->nation, u->x, u->y) >= 2;
  if (s->dos_type == UNITS_KIND_ARTILLERY && !settlement && !sally) {
    odds = 0;
  }
  /* FUN_521d_20e6 raw 88913-88915: the ACTING unit's own nation nibble
   * (uVar11, raw 88403 = `*(byte *)(unit + 0x3147) & 0xf`) equals DS:0x53d2
   * (head.crown_nation_id) ∧ open tile (local_4 == 0) ∧ local_2e == 0
   * → halve. (The old comment's "raw 2855" was Ghidra switch garbage and the
   * crown id was compared against the literal 2.) */
  if (ctx->col1_ok && ctx->col1 &&
      (int)u->nation_id == (int)ctx->col1->head.crown_nation_id && !settlement &&
      s->home_dist == 0) {
    odds >>= 1;
  }
  if ((s->flags & 0x10) && s->stance == 4) {
    odds *= 3;
  }
  /*
   * Raw 2862-2882 (LAB_52aa tail): Soldier/Dragoon assaulting a Euro colony
   * tile — mass gate. def = 8aac(tile stack, 0xb) combat sum; own = Σ over
   * the 8 neighbours of the target of 8aac(neighbour stack, 0xb) for stacks
   * of the attacker's own nation (the owner nibble is compared with local_e6,
   * the mover's nation, raw 88583 / 88931).
   * own ≤ def → `goto LAB_521d_5183`.
   *
   * LAB_5183 is the direction loop's own increment, NOT an exit from the scan
   * (port_bugs.md #523, refuted 2026-09-18e): viceroy_overlays.asm
   * `LAB_OVL14_L0000__0054b0  CMP [BP+0xff28],AX / JL 0054b5 / JMP 005183`,
   * and `LAB_OVL14_L0000__005183` is `INC word ptr [BP-0x4e]` followed by
   * `LAB_..__005186  CMP [BP-0x4e],0x8 / JL 00518f` — the loop counter bump
   * and test, with 14 XREFs, i.e. every "this direction is unscoreable" arm
   * in the scorer jumps there. Returning 0 so the caller `continue`s to the
   * next direction is exactly DOS.
   */
  if ((s->dos_type == UNITS_KIND_SOLDIER || s->dos_type == UNITS_KIND_DRAGOON) &&
      ai_euro_20e6_colony_owner_at(ctx, nx, ny) >= 0) {
    /* mods.scout_spying: un-scouted human colonies are judged within +-50%. */
    const int def = ai_euro_spy_seen_strength(ctx, s->nation, nx, ny,
                                              ai_euro_20e6_stack_combat_0b(ctx, nx, ny));
    if (def != 0) {
      int own_sum = 0;
      for (int n = 0; n < 8; ++n) {
        const int ax = nx + MAP_DIR8_DX[n];
        const int ay = ny + MAP_DIR8_DY[n];
        const int oid = units_id_at(ctx->units, ax, ay);
        const ColonizeUnit* ou = oid >= 0 ? units_get_const(ctx->units, oid) : NULL;
        if (ou && ou->nation_id == s->nation) {
          own_sum += ai_euro_20e6_stack_combat_0b(ctx, ax, ay);
        }
      }
      if (own_sum <= def) {
        return 0; /* caller treats the tile as unscoreable */
      }
    }
  }
  if (odds > 999 || odds < 0) {
    odds = 1000;
  }
  /*
   * LAB_OVL14_L0000__0054b5 (viceroy_overlays.asm 0x0054b5, decomp
   * viceroy_unpacked_2.c:85550-85563): the −999 penalty is gated on the mover
   * being a NON-ship (`CMP [BX+0x3146],0xd / JC` … `CMP [BX+0x3146],0x12 /
   * JBE`, i.e. type ∉ [0xd,0x12]); a ship with poor odds falls into the else
   * arm instead, where DOS clamps `odds < 1` up to 1 before the ×4 bonus.
   * Both were dropped by the first pass; restored verbatim.
   */
  if (getenv("AI_4D2E_TRACE")) {
    fprintf(stderr, "[52aa] u%d (%d,%d) base %d a %d d %d odds %d\n", u->id, nx, ny, base, a, d, odds);
  }
  const int dos_ship = (s->dos_type >= 0xd && s->dos_type <= 0x12);
  if (odds < 0xc && !dos_ship) {
    *score -= 999;
  } else {
    if (odds < 1) {
      odds = 1;
    }
    *score += odds * 4;
  }
  return 1;
}

/*
 * FUN_281f_06b4(x, y) == 1 for water: the open-sea body (water region 1).
 * Same region-0 relaxation as map_tile_is_open_sea_adjacent — synthetic /
 * test maps leave layer3 zero.
 */
static int ai_euro_20e6_open_sea(const ColonizeWorldMap* map, int x, int y) {
  if (!map_tile_is_water(map, x, y)) {
    return 0;
  }
  const int region = (int)(map_get_layer3(map, x, y) & 0x0fu);
  return region <= 1;
}

/*
 * LAB_521d_4d2e → 5183: the 8-direction wander scorer. Picks one adjacent
 * tile (or stay) exactly as DOS does when no arm above has committed a
 * destination. Ships reach it through the raw 90219 `goto LAB_4d2e` after the
 * 3558 / 4393 / 457e bands fall through; their arms are the iStack_34 branches
 * inside the same loop (water-only step, no settlement term, fort/artillery
 * term scaled by holds, west lean, unseen-water credit). Returns dir 0..7,
 * or 8 = stay.
 *
 * `out_attack` = DOS `local_ce` (raw 88874): the winning candidate was scored
 * through LAB_521d_52aa, i.e. the pick is an attack. `out_saw_foe` = DOS
 * `local_ea` (raw 88887): an attack candidate sets it to 1; otherwise it
 * retains the shared stack word, including a previous flood frame's saved
 * SI. Both are read by the LAB_4d2e tail (raw 88983-89040);
 * either may be NULL.
 */
int ai_euro_20e6_wander_step(
  ColonizeTurnContext* ctx, ColonizeUnit* u, Ai20e6Unit* s, int* out_attack, int* out_saw_foe
) {
  const int nation = s->nation;
  /* uVar14 — far-probe/fog enable: no adjacent claim (probe mode 1) or a
   * non-combat land unit. */
  int fog_enable = 0;
  if (ai_euro_20e6_probe_adjacent(ctx, u->x, u->y, nation, 1) < 0 || (!s->is_ship && s->combat == 0)) {
    fog_enable = 1;
  }
  /* raw 88622-88624: a ship in the War of Independence never idles (bVar20). */
  if (s->is_ship && s->woi) {
    fog_enable = 0;
  }
  /* iStack_90: the unit's own tile is ocean / high seas. */
  const int unit_on_water = map_tile_is_water(ctx->map, u->x, u->y) ? 1 : 0;
  /* +0x3150 occupied goods holds — the multiplier of the ship fort term. */
  int goods_holds = 0;
  if (s->is_ship) {
    const int nh = units_goods_hold_count(ctx->units, u->id);
    for (int h = 0; h < nh; ++h) {
      if (units_hold_amount(ctx->units, u->id, h) > 0) {
        goods_holds++;
      }
    }
  }
  /* unit+0x3148 bit4 wander_dest_chosen: peacetime distant-tile roll (raw
   * ~1960-1995) — kept as the latch only; the >7-tile random goto it
   * produces is a ship-only arm (type 0xd..0x12), not reached on land. */
  int best = -999;
  int best_dir = 8;
  int best_attack = 0;
  int saw_foe = ctx->ai_euro_wander_stack_word; /* uninitialized local_ea */
  if (getenv("AI_EA_TRACE")) {
    fprintf(stderr, "[ea] u%d (%d,%d) t%d n%d sp%d o%d p%02x e7c4 %d\n", u->id, u->x, u->y,
            s->dos_type, nation, u->moves, u->orders, u->col1_ai_plan, saw_foe);
  }
  /* FUN_521d_20e6 raw 88779 reads the saved facing byte for land and
   * ships alike. The scratch mirror starts at zero after loading a save
   * and biased land units north (#530 TURN4 Spanish soldier). */
  const int last_dir = u->last_dir;
  for (int d = 0; d < 8; ++d) {
    const int nx = u->x + MAP_DIR8_DX[d];
    const int ny = u->y + MAP_DIR8_DY[d];
    if (nx < 0 || ny < 0 || nx >= ctx->map->width || ny >= ctx->map->height) {
      continue;
    }
    if (!map_coords_inset(ctx->map, nx, ny)) {
      continue; /* FUN_1000_84f2 inset bounds */
    }
    const int terr = map_dos_terr_class_at(ctx->map, nx, ny);
    const int dest_water = (terr == 0x19 || terr == 0x1a);
    if (!s->is_ship) {
      if (dest_water) {
        continue; /* land unit: ocean / high seas */
      }
    } else if (!dest_water || !ai_euro_20e6_open_sea(ctx->map, nx, ny)) {
      /* raw 88679-88687: a ship steps only onto ocean / high seas in the open
       * sea body (FUN_281f_06b4 == 1); a land tile falls to the bare
       * FUN_281f_0696 probe with no score. */
      continue;
    }
    /* FUN_137f_0200 only: FUN_1427_02ca stamps the nibble on water too, and
     * so does the port (units_claim_tile_owner_from_stack). */
    const int owner = ai_euro_20e6_owner_nibble(ctx->map, nx, ny);
    const int here = units_id_at(ctx->units, nx, ny);
    const ColonizeUnit* hu = here >= 0 ? units_get_const(ctx->units, here) : NULL;
    /* raw 88684 (asm gate before any draw): a land unit standing on water
     * (aboard, local_90) skips an occupied tile whose owner nibble is not
     * its own nation: `local_90 == 0 || local_34 || 07e0 < 0 || local_10 == nation`. */
    if (unit_on_water && !s->is_ship && here >= 0 && owner != nation) {
      continue;
    }
    int score = 0;
    const int dest_river = map_tile_has_river(ctx->map, nx, ny) ? 1 : 0;
    /* `FUN_1000_8944(x, y) & 10` (md:2619): settlement or road. DOSBox
     * independence 10->11: the English Scout beside Fort Nassau steps back
     * onto the colony tile for the road's +1. */
    const int dest_road = (ai_mask_fa_flags(ctx->map, nx, ny) & 0x0a) ? 1 : 0;
    const int cardinal = (d & 1) == 0;
    if (s->dos_type == UNITS_KIND_SCOUT) { /* Scouts */
      score = dos_rng_range(ctx->rng, 1, 8);
      if (s->unit_river && dest_river && cardinal) {
        score += 2;
      } else if (s->unit_road && dest_road) {
        score += 1;
      } else {
        score -= map_dos_terr_cost_byte(terr) * 3;
      }
    } else if (!s->explorer) {
      if (u->col1_vis_mask == 0 && !unit_on_water) { /* unseen; raw 88709 also iStack_90 == 0 */
        if ((s->flags & 0x20) == 0 && (s->flags & 0x10) == 0) {
          score = dos_rng_range(ctx->rng, 1, 3);
          if (!s->woi) {
            score += map_dos_terr_found_score_byte(terr);
          } else {
            score -= map_dos_terr_found_score_byte(terr);
          }
        } else {
          score = dos_rng_range(ctx->rng, 1, 3);
          if ((s->unit_river && dest_river && cardinal) || (s->unit_road && dest_road)) {
            score += 1;
          } else {
            score -= map_dos_terr_cost_byte(terr);
          }
        }
      } else {
        score = dos_rng_range(ctx->rng, 1, 5);
        if (here < 0 || owner != nation) {
          score += map_dos_terr_found_score_byte(terr) << 2;
        }
      }
    } else {
      /* Raw ~2670: (rng(1,4) + (893a & 0xf)) >> 1 — real site nibble now. */
      const int nib = ai_euro_20e6_site_nibble(ctx, nx, ny, nation);
      score = (dos_rng_range(ctx->rng, 1, 4) + nib) >> 1;
    }
    if (terr == 0x1a) {
      score -= 0x10;
    }
    /*
     * Combat land unit stepping onto a settlement tile —
     * LAB_OVL14_L0000__00507a..0050fc (viceroy_overlays.asm 0x00507a, decomp
     * viceroy_unpacked_2.c:85338-85376):
     *   if (type ∉ [0xd,0x12] && DS:0x5236[type] > 1)
     *     if (FUN_1000_8886(dest) >= 0)              // Euro colony on the tile
     *       if ([BP-0xe] == [BP+0xff1c])             // TILE owner nibble == mover nation
     *         FUN_1000_8bd6([BP-0x60]);              // bind the MOVER's nearest own
     *                                                // colony (FUN_1000_8804(ux,uy,nation,-1),
     *                                                // stored in the prologue at 0x0021f2)
     *         flags = *(DS:0x8542)+0x1b: 0x40 → +10, 0x04 → +6, 0x10 → +3
     *       else score += 0x10;
     * The first pass read the destination tile's colony record and widened the
     * single owner gate to `owner == nation || col_owner == nation`; both are
     * back to the DOS form (s->home_colony = the same 8804 search).
     */
    if (!s->is_ship && s->combat > 1) {
      const int col_owner = ai_euro_20e6_colony_owner_at(ctx, nx, ny);
      if (col_owner >= 0) {
        if (owner == nation) {
          const ColonizeColony* c =
            s->home_colony >= 0 ? colonies_get(ctx->colonies, s->home_colony) : NULL;
          const int af = c ? (int)c->ai_flags : 0;
          if (af & COLONIZE_COLONY_AI_NEEDS_GARRISON) {
            score += 10;
          } else if (af & COLONIZE_COLONY_AI_MILITARY_SURPLUS) {
            score += 6;
          } else if (af & COLONIZE_COLONY_AI_NEEDS_COLONISTS) {
            score += 3;
          }
        } else {
          score += 0x10;
        }
      }
    }
    int attack = 0;
    const int pres = ai_euro_20e6_tribe_or_presence(ctx, nx, ny);
    if ((here < 0 && pres < 0) || owner == nation) {
      /* LAB_54f5: empty or own tile — fall through to facing/fog terms. */
    } else if (owner < 4) {
      /*
       * raw 88877-88880: `local_10 = FUN_281f_06dc(x, y)` is the layer3 owner
       * nibble with 0xf → −1, and the Euro arm is entered on `local_10 < 4`,
       * so a foe standing on UNCLAIMED land (owner −1) is scored here too.
       * DOS then reads `FUN_15b3_0004(nation, −1)` = the byte before the
       * nation's relation row (nation[n−1] +0x13b, a trade-table tail byte;
       * DS:0x883b for nation 0) — a stray read whose value is not knowable
       * statically. The port takes the relation to the occupant's nation
       * instead (DOS bug, docs/dos_bugs_ai.md DB-71; port_bugs.md #521,
       * 2026-09-22: without it a foe on unclaimed land was never scored and
       * land units went passive).
       */
      const int partner = owner >= 0 ? owner : (hu ? hu->nation_id : -1);
      const int rel = ai_euro_20e6_diplo(ctx->col1, nation, partner);
      const int hu_type = hu ? ai_euro_20e6_dos_type(ctx->units, hu) : -1;
      /*
       * raw 88883-88885 (FUN_521d_20e6, LAB_521d_52aa entry gate):
       *   (*(byte*)0x5382 & 1) == 0 ||
       *   ((local_10 < 4 && *(char*)(local_10*0x34 + 0x543f) == '\0') || 3 < local_10)
       * During the War of Independence (DS:0x5382 bit0) an attack is scored
       * only against a human-controlled player slot (control byte 0) or a
       * tribe. The port previously spelled this `!s->woi || owner < 0`, which
       * rejected every claimed tile and left the REF unable to score an
       * assault on a defended rebel colony (port_bugs.md #521).
       */
      const int woi_ok =
        !s->woi || partner > 3 ||
        (partner >= 0 && partner < 4 && ctx->col1_ok && ctx->col1 &&
         ctx->col1->player[partner].control == 0);
      /* DOS FUN_521d_20e6 raw 88880-88885: treaty bit 0x40 clear, or
       * either hull is a Privateer. Formal war is not required; even an
       * unmet land neighbour enters the attack-score and border-hold arms. */
      if (((rel & AI_DIPLO_PEACE) == 0 ||
           s->dos_type == UNITS_KIND_PRIVATEER ||
           hu_type == UNITS_KIND_PRIVATEER) &&
          woi_ok) {
        /* raw 88885-88887, LAB_521d_52aa entry: `if (DS:0x5236[type*0xe] !=
         * 0) { local_7e = 1; local_ea = 1; ... }`. local_ea is sticky for the
         * whole 8-direction scan and is set here, before the odds are known —
         * a −999 candidate still marks it. */
        if (s->combat != 0) {
          saw_foe = 1;
        }
        if (!ai_euro_20e6_attack_term(ctx, u, s, nx, ny, here, &score)) {
          continue;
        }
        attack = 1;
      } else {
        continue;
      }
    } else {
      const int rel_score = ai_diplo_indian_alarm(ctx->col1, owner, nation); /* 84fc > 0x4a */
      const int rel = ai_euro_20e6_diplo(ctx->col1, nation, owner);
      if (rel_score > 0x4a || (rel & AI_DIPLO_WAR)) {
        if (rel & AI_DIPLO_WAR) {
          score <<= 1;
        }
        if (ai_euro_20e6_own_colonies_on(ctx, nation, s->cid) == 0) {
          continue;
        }
        /* raw 88885-88887 again: the tribe branch enters the same LAB_52aa. */
        if (s->combat != 0) {
          saw_foe = 1;
        }
        if (!ai_euro_20e6_attack_term(ctx, u, s, nx, ny, here, &score)) {
          continue;
        }
        attack = 1;
      } else {
        continue;
      }
    }
    /* LAB_54f5 facing: −2·diff² against unit+0x314f. */
    if (last_dir >= 0 && last_dir < 8) {
      int diff = last_dir - d;
      if (diff < 1) {
        diff = -diff;
      }
      if (diff > 4) {
        diff = 8 - diff;
      }
      score += diff * diff * -2;
    }
    /* Neighbours of the destination (raw 88789-88805): when the mover has
     * combat byte 0 (Treasure) and FUN_281f_0682 names a hostile owner, walk
     * that tile's whole chain (07e0 / 02e4): −10 per unit whose combat byte
     * is nonzero. No per-unit nation test. */
    for (int n = 0; n < 8; ++n) {
      const int ax = nx + MAP_DIR8_DX[n];
      const int ay = ny + MAP_DIR8_DY[n];
      if (ax < 0 || ay < 0 || ax >= ctx->map->width || ay >= ctx->map->height) {
        continue;
      }
      const int po = map_tile_owner_or_presence(ctx->map, ax, ay);
      if (po < 0 || po == nation || s->combat != 0) {
        continue;
      }
      if ((ai_euro_20e6_diplo(ctx->col1, nation, po) & 0x60) != 0x20) {
        continue;
      }
      for (int oid = units_tile_head_id_at(ctx->units, ax, ay); oid >= 0;
           oid = units_tile_chain_next_id(ctx->units, oid)) {
        const ColonizeUnit* ou = units_get_const(ctx->units, oid);
        if (ou && ai_euro_20e6_type_combat(ai_euro_20e6_dos_type(ctx->units, ou)) != 0) {
          score -= 10;
        }
      }
    }
    /*
     * Ship-only (raw 88808-88830): a hostile Euro colony (diplo & 0x60 ==
     * 0x20) next to the destination costs 0x14 with a Fort, 0x28 with a
     * Fortress, plus 0x1e per Artillery in its stack, all multiplied by the
     * ship's occupied goods holds — an empty hull ignores the batteries
     * entirely. Raw 88813-88820: FUN_281f_0322(colony, 1) / (colony, 2) ->
     * FUN_15eb_035e tests colony +0x84 building bit 1 (Fort) / bit 2
     * (Fortress), each on its own; a Stockade alone (bit 0) costs nothing.
     */
    if (s->is_ship && goods_holds > 0) {
      for (int n = 0; n < 8; ++n) {
        const int ax = nx + MAP_DIR8_DX[n];
        const int ay = ny + MAP_DIR8_DY[n];
        const ColonizeColony* fc = colonies_find_at_xy(ctx->colonies, ax, ay);
        if (!fc || !fc->active || fc->nation_id < 0 || fc->nation_id > 3 ||
            fc->nation_id == nation) {
          continue;
        }
        if ((ai_euro_20e6_diplo(ctx->col1, nation, fc->nation_id) & 0x60) != 0x20) {
          continue;
        }
        int pen = 0;
        if (colonies_has_building_row(ctx->colonies, fc, COLONY_BUILDING_FORT)) {
          pen = 0x14;
        }
        if (colonies_has_building_row(ctx->colonies, fc, COLONY_BUILDING_FORTRESS)) {
          pen = 0x28;
        }
        for (int i = 0; i < units_slot_end(ctx->units); ++i) {
          const ColonizeUnit* o = &ctx->units->units[i];
          if (o->active && o->aboard_ship_id < 0 && o->x == ax && o->y == ay &&
              ai_euro_20e6_dos_type(ctx->units, o) == 0xb) {
            pen += 0x1e;
          }
        }
        score -= pen * goods_holds;
      }
    }
    /* Far probe (unit + 4·dir) explore terms. */
    if (fog_enable) {
      const int fx = u->x + MAP_DIR8_DX[d] * 4;
      const int fy = u->y + MAP_DIR8_DY[d] * 4;
      /* raw 88834-88841, one arm for ships and land units: the real DS:0x9faa
       * coarse plane, restamped with this nation's units and colonies at its
       * 0a60 entry (DOSBox 1503: soldier d0/d4 +8). */
      if (map_coords_inset(ctx->map, fx, fy) && !map_tile_is_water(ctx->map, fx, fy) &&
          ai_coarse_fog_explore_unseen(fx, fy)) {
        score += 8;
      }
      /* raw 88842-88844: a ship in the eastern half leans west (dirs SW/W/NW). */
      if (s->is_ship && d >= 5 && d <= 7 && u->x > (int)ctx->map->width / 2) {
        score += 4;
      }
      for (int n = 0; n < 8; ++n) {
        const int ax = fx + MAP_DIR8_DX[n];
        const int ay = fy + MAP_DIR8_DY[n];
        if (!map_coords_inset(ctx->map, ax, ay)) {
          continue;
        }
        if (nation < 4 && ctx->map->seen && !map_tile_seen_by(ctx->map, ax, ay, nation) &&
            (s->is_ship || !map_tile_is_water(ctx->map, ax, ay))) {
          score += 2; /* raw 88853-88856: ships count unseen water too */
        }
        /* DOS 521d:57c2 calls FUN_281f_0682 (unit-presence bit only) here,
         * not 06d2 — a settlement tile without a unit does not −2. */
        if (map_tile_owner_or_presence(ctx->map, ax, ay) >= 0) {
          score -= 2;
        }
        if (s->explorer) {
          score += (int)k_20e6_terr_site_byte[map_dos_terr_class_at(ctx->map, ax, ay) & 31];
        }
      }
    }
    if ((s->is_ship && getenv("AI_SHIP_TRACE")) || getenv("AI_4D2E_TRACE")) {
      fprintf(stderr, "[4d2e] u%d dir %d (%d,%d) score %d attack %d\n", u->id, d, nx, ny, score, attack);
    }
    if (score > best) {
      best = score;
      best_dir = d;
      best_attack = attack;
    }
  }
  /*
   * DOS-LITERAL LAB_521d_5183 tail, the `local_ce != 0` (attack pick) arm —
   * raw 89033-89039:
   *   uVar14 = FUN_281f_090c(unit);                    // max allotment
   *   if ((int)((uVar14 & 0xff) - unit[+0x3149]) < 3)  // remaining thirds
   *     local_76 = 8;                                  // stay, do not attack
   * i.e. a hull or land unit that picked an attack but has less than one full
   * tile of movement left holds its ground instead. The port skipped this on
   * the claim that "OpenCol moves is whole moves", which is wrong — `moves` is
   * in THIRDS (UNITS_MP_PER_TILE, docs/conventions.md "MP thirds") — and
   * `moves > 0` is a weaker bar than DOS's, so the port let a unit attack on a
   * 1/3 or 2/3 remainder that DOS would never spend. port_bugs.md #955.
   * DOS's +0x3149 is spent, `u->moves` is what is LEFT, so the port compares
   * the remainder directly.
   */
  if (best_attack && best_dir != 8 && u->moves < UNITS_MP_PER_TILE) {
    /* local_ce stays set: the stay still skips the `local_ce == 0` park
     * arms and writes '9' (DOSBox independence 5->6: a crown Regular spent
     * beside St. Louis saves plan '9', not the 0x46 border park). */
    best_dir = 8;
  }
  if (out_attack) {
    *out_attack = best_attack;
  }
  if (out_saw_foe) {
    *out_saw_foe = saw_foe;
  }
  ctx->ai_euro_wander_stack_word = saw_foe;
  return best_dir;
}

/*
 * DOS-LITERAL FUN_521d_20e6 raw 89011-89029 — the 0x46 arm of the LAB_4d2e
 * tail (asm OVL14_L0000:0x005992-0x005a31, viceroy_overlays.asm; the same body
 * decompiles a second time at raw 85856-85874, where the nation compare reads
 * `uStack_e6` and confirms it is the acting unit's own nation nibble).
 *
 * Position: the tail runs `local_ce == 0` (the winning wander pick is not an
 * attack, asm 0x5840) → `local_8e == 0` (not the own-colony ≥2-garrison entry,
 * asm 0x5876) → the 0x42 arm (DS:0x523d bit0 pioneer work, raw 88989-89000) →
 * the 0x65 arm (bit2, raw 89002-89009) → **this arm** → the 0x39 fallthrough
 * (asm 0x586a). Every failed sub-test jumps straight to 0x586a/0x39, so this
 * arm never changes the wander pick unless all four sub-tests pass.
 *
 *   bVar10 = unit+0x3146;                              // raw 89011
 *   if (DS:0x5236[bVar10 * 0xe] > 1 &&                 // @UNIT attack col > 1
 *       (bVar10 < 0xd || 0x12 < bVar10) &&             // not a ship type
 *       local_ea != 0) {                               // saw an attackable foe
 *     if (FUN_281f_098e(param_1) == FUN_281f_02ee(param_1)) {   // raw 89016-89019
 *       for (i = 0; i < 8; i++) {                      // raw 89020-89029
 *         y = DS:0xbe[i] + local_94; x = DS:0xb4[i] + local_88; // the UNIT's tile
 *         local_10 = FUN_281f_0696(x, y);              // Euro settlement owner
 *         if (-1 < local_10 && local_10 != uVar11) {   // owned by another nation
 *           unit+0x314b = 0x46; goto LAB_521d_5899;    // local_76 = 8 -> stay
 *         }
 *       }
 *     }
 *   }
 *
 * The args of the two chain walks are dropped by Ghidra (far thunks); the asm
 * at 0x59c9 passes the unit index in AX with no stack cleanup:
 *   MOV AX,[BP+6]; CALLF FUN_1000_8b7e  -> FUN_281f_098e -> FUN_1427_0026
 *   MOV AX,[BP+6]; CALLF FUN_1000_84de  -> FUN_281f_02ee -> FUN_1427_0002
 * FUN_1427_0026 walks unit+0x315e to the chain tail, FUN_1427_0002 walks
 * unit+0x315c to the chain head (raw 7241-7277); both return the unit itself
 * when its link is −1, so `tail == head` is exactly "this unit is alone in its
 * per-tile chain" — the same chain units_map_stack_chrome models (units.h).
 *
 * What the arm does NOT do: it issues no FORTIFY order and no goto. +0x314b is
 * the AI's own annotation byte and no DOS reader compares it against 0x46; the
 * whole behavioural effect is LAB_5899's `local_76 = 8`, i.e. the unit does not
 * take the wander step it just scored and its act state falls to 5/6 at the
 * epilogue (raw 90374-90386). It also spends no garrison quota and does not
 * require the unit to stand on (or near) a colony of its own. port_bugs.md #512.
 */
static int ai_euro_20e6_border_park_arm(
  ColonizeTurnContext* ctx, const ColonizeUnit* u, const Ai20e6Unit* s, int saw_foe
) {
  /* raw 89012-89013 / asm 0x5992-0x59c6, in DOS's own order. */
  if (s->combat <= 1) {
    return 0;
  }
  if (s->dos_type >= 0xd && s->dos_type <= 0x12) {
    return 0;
  }
  /* raw 89016-89019 / asm 0x59c9-0x59df: alone in the tile chain. */
  if (units_map_stack_chrome(ctx->units, u->id)) {
    return 0;
  }
  /* raw 89020-89029 / asm 0x59e2-0x5a31: a Euro settlement of another nation
   * on one of the unit's own eight neighbours. (The three tests are pure, so
   * the saw_foe gate is taken last only to trace the residue-decided cases.) */
  int border = 0;
  for (int d = 0; d < 8 && !border; ++d) {
    const int owner =
      ai_euro_20e6_colony_owner_at(ctx, u->x + MAP_DIR8_DX[d], u->y + MAP_DIR8_DY[d]);
    border = owner >= 0 && owner != s->nation;
  }
  if (!border) {
    return 0;
  }
  if (!saw_foe) {
    if (getenv("AI_EA_TRACE")) {
      fprintf(stderr, "[46-gate] u%d (%d,%d) n%d e7c4 0 -> no park\n", u->id, u->x, u->y, s->nation);
    }
    return 0;
  }
  return 1;
}

/*
 * Raw 88632-88664, the ship-only arm just ahead of LAB_4d2e: an idle hull
 * (bVar20) carrying military or Pioneers (8aac modes 4 + 3) with no unload
 * mask, outside the War of Independence, rolls FUN_281f_04d4(0, 0x10) once
 * per act; on 0 it picks a random inset tile (rng(2, w-3), rng(2, h-3)) and,
 * if that is open-sea water more than 7 tiles away by FUN_281f_037a
 * (= FUN_124c_007c/0040 max + min/2, raw 88648, 2759-2792), latches unit
 * +0x3148 bit 0x10 and commits it as the goto (LAB_27f5). With the bit
 * already set, rng(0, 0x30) == 0 clears it. Both the count and unload mask
 * remain the ship band's saved DOS locals, even after partial unloading.
 * Returns 1 when a far goto was set.
 */
int ai_euro_20e6_ship_far_roam(
  ColonizeTurnContext* ctx, ColonizeUnit* u, const Ai20e6Unit* s,
  int military_founders, int unload_mask
) {
  if (!s->is_ship || s->woi || unload_mask != 0 || u->id < 0 || u->id >= COLONIZE_UNITS_MAX) {
    return 0;
  }
  if (ai_euro_20e6_probe_adjacent(ctx, u->x, u->y, s->nation, 1) >= 0) {
    return 0; /* bVar20 false */
  }
  if (military_founders < 0) {
    int pioneers = 0;
    int mil = 0;
    int scouts = 0;
    int milvet = 0;
    int civ = 0;
    ai_euro_20e6_ship_cargo_counts(ctx, u, &pioneers, &mil, &scouts, &milvet, &civ);
    military_founders = mil + pioneers;
  }
  if (military_founders == 0) {
    return 0;
  }
  uint8_t* flags = &u->col1_flags15; /* unit+0x3148 */
  if ((*flags & 0x10) == 0) {
    if (dos_rng_range(ctx->rng, 0, 0x10) != 0) {
      return 0;
    }
    const int tx = dos_rng_range(ctx->rng, 2, (int)ctx->map->width - 3);
    const int ty = dos_rng_range(ctx->rng, 2, (int)ctx->map->height - 3);
    if (!map_tile_is_water(ctx->map, tx, ty) || !ai_euro_20e6_open_sea(ctx->map, tx, ty)) {
      return 0;
    }
    if (map_dos_dist(tx - u->x, ty - u->y) <= 7) {
      return 0;
    }
    *flags |= 0x10;
    /* 521d:4e86 MOV DX,0x44 -> LAB_27f5 -> FUN_521d_20c6: +0x314b = 'D',
     * +0x314c = 0x0b, goto. */
    u->col1_ai_plan = 0x44;
    ai_euro_set_goto(u, UNITS_ORDER_AI_SAIL, tx, ty);
    if (getenv("AI_SHIP_TRACE")) {
      fprintf(stderr, "[ship] unit %d far roam -> (%d,%d)\n", u->id, tx, ty);
    }
    return 1;
  }
  if (dos_rng_range(ctx->rng, 0, 0x30) == 0) {
    *flags &= (uint8_t)~0x10u;
  }
  return 0;
}

/* Returns non-zero to abort act (DOS 20e6 non-zero return). */
/*
 * FUN_521d_20e6 ring-hop pick (raw 2416-2458, the LAB_4b2c-region explorer
 * arm): when the windowed ring scan produced no target, an explorer hops
 * 4 tiles out along a latched random ring20 direction. Slot unset → roll
 * FUN_1000_86c4(1,0x14) − 1; target = (ring_dx*4, ring_dy*4); validate
 * walkable land (84f2), fresh coarse region (−0x6056 nibble &6 == 0),
 * same continent
 * (8912) and no presence at all (88c2 < 0). On success the hop length
 * max(|dx|*4, |dy|*4) (DOS: signed max, DB-28) latches into +0x3155, the
 * explore fatigue drops by 8 when above 8 (raw 2455-2456), and the target
 * commits as a goto (27f5). Returns 1 when a hop goto was set.
 */
static int ai_euro_20e6_ring_hop(ColonizeTurnContext* ctx, ColonizeUnit* u, const Ai20e6Unit* s) {
  if (!ctx || !ctx->map || !u || s->cid < 0) {
    return 0;
  }
  /* raw 1840 (OVL14 0x4b03): a unit already walking a goal leaves through
   * LAB_5a78 before the hop arm; 5b66 keeps walking it. */
  if (u->orders == AI_EURO_ACT_GOAL) {
    return 1;
  }
  uint8_t* sc = ai_euro_20e6_hold_scratch(u);
  if ((int8_t)sc[2] < 0) {
    if (!ctx->rng) {
      return 0;
    }
    sc[2] = (uint8_t)(dos_rng_range(ctx->rng, 1, 0x14) - 1); /* raw 2421: 86c4(1,0x14)-1 */
  }
  const int slot = sc[2];
  if (slot >= 20) {
    return 0;
  }
  /* DS:0xc8/0xde (OVL14 0x4b3a `[BX + 0xc8]` / `[BX + 0xde]`, BX = slot): the
   * DOS plot ring N,E,S,W,NW,NE,SE,SW,(0,-2),(2,0),... — not the clockwise
   * MAP_DIR8 ring (america resync 92->93: slot 2 hops S to (46,55), the
   * clockwise table aimed E at Quebec and the hop failed). */
  const int hx = MAP_RING20_DX[slot] * 4;
  const int hy = MAP_RING20_DY[slot] * 4;
  int tx = u->x + hx;
  int ty = u->y + hy;
  if (u->col1_ai_plan == 0x38 && sc[1] != 0) {
    tx = u->goto_x; /* raw 1849-1851: a live hop re-targets its stored goto */
    ty = u->goto_y;
  }
  if (getenv("AI_EA_TRACE")) {
    fprintf(stderr, "[hop-try] u%d (%d,%d) slot %d -> (%d,%d)\n", u->id, u->x, u->y, slot, tx, ty);
  }
  if (!map_coords_inset(ctx->map, tx, ty) || !map_tile_is_land(ctx->map, tx, ty)) {
    return 0; /* 84f2 */
  }
  if (!ai_coarse_fog_ring_hop_open(tx, ty)) {
    return 0; /* −0x6056 & 6: colony/other marks block; a unit-only stamp does not */
  }
  if (map_continent_id_at(ctx->map, tx, ty) != s->cid) {
    return 0; /* 8912 */
  }
  if (ai_euro_20e6_tribe_or_presence(ctx, tx, ty) >= 0) {
    return 0; /* 88c2: any owner/presence blocks the hop */
  }
  if (getenv("AI_20E6_HOP_TRACE")) {
    fprintf(stderr, "[hop] unit %d n%d slot %d -> (%d,%d)\n", u->id, s->nation, slot, tx, ty);
  }
  /* raw 90126-90138 (dup 85300): DOS stores the signed max(dx*4, dy*4), so a
   * NW-side slot stores -4 and the countdown runs ~252 steps. DOS bug not
   * reproduced (docs/dos_bugs_ai.md DB-28): store the larger absolute value. */
  const int hax = hx < 0 ? -hx : hx;
  const int hay = hy < 0 ? -hy : hy;
  sc[1] = (uint8_t)(hax < hay ? hay : hax); /* raw 2447-2453 */
  if (sc[0] > 8) {
    sc[0] -= 8;
  }
  /* OVL14 0x4b68 `MOV DX,0x38; JMP 27f5` -> FUN_521d_20c6: plan '8', 0x0b goto. */
  u->col1_ai_plan = 0x38;
  ai_euro_set_goto(u, AI_EURO_ACT_GOAL, tx, ty);
  return 1;
}

/* FUN_1000_8a98 → FUN_281f_08a8 → FUN_1427_14f4: nearest unit of `nation`
 * (excluding `except_id`) by dos_dist; ties take the LAST match (DOS `<=`). */
static int ai_euro_20e6_nearest_own_unit(
  const ColonizeTurnContext* ctx, int nation, int except_id, int x, int y
) {
  int best = -1;
  int bd = 9999;
  /* Slot walk (Leads 2, 2026-09-10): `i` is an array index, not a unit id —
   * so `except_id` (the caller passes `u->id`) has to be matched against
   * `o->id`, and the returned handle is `o->id`, which is what the caller
   * feeds back to `units_get_const`. */
  for (int i = 0; i < units_slot_end(ctx->units); ++i) {
    const ColonizeUnit* o = &ctx->units->units[i];
    if (!o->active || o->nation_id != nation || o->id == except_id) {
      continue;
    }
    const int d = map_dos_dist(x - o->x, y - o->y);
    if (d <= bd) {
      bd = d;
      best = o->id;
    }
  }
  return best;
}

/*
 * FUN_521d_20e6 treasure act band, FIRST arm — the in-colony cash-in
 * (move_scoring_20e6_full.md raw ~2313-2331, inside
 * `if (*(char *)(param_2 * 0x1c + 0x3146) == '\n')`):
 *
 *   if (iStack_2e == 0) {
 *     uVar13 = (uint)*(byte *)(param_2 * 0x1c + 0x315b) * 100;
 *     *(uint *)(*(int *)0x84fc + 0x2a) += uVar13;   (32-bit nation gold)
 *     if ((*(byte *)0x5382 & 1) == 0) { ... FUN_1000_8842(0x181f,0x1786,2); }
 *     goto LAB_OVL14_L0000__0047b9;                 destroy_unit
 *   }
 *
 * It sits BEFORE the bind+goto (iStack_2c == iStack_38), the 8a98 rendezvous
 * and the 0072d6 stranded-destroy, so it is checked first here too — ahead of
 * the port's Cortes / board / coast chain, which has no counterpart anywhere
 * in this band. DOS charges no Crown share and needs no Galleon, no Cortes and
 * no coastal colony: an AI Treasure that reaches ANY own colony is money.
 *
 * Traps carried over from the 47b9 pass (see its header): iStack_2e == 0 must
 * be read as `home_colony >= 0 && home_dist == 0` (a missed colony search leaves
 * home_dist 9999, so the first test is belt and braces), and a unit sitting in the Europe
 * pool has lane-sentinel coordinates and must be excluded outright.
 *
 * Trace env: AI_20E6_TREASURE_TRACE=1. Kill switch: AI_20E6_TREASURE_CASH=0.
 * Returns 1 when the treasure was consumed (caller must stop touching it).
 */
#ifndef AI_20E6_TREASURE_CASH_DEFAULT
#define AI_20E6_TREASURE_CASH_DEFAULT 1
#endif

static int ai_euro_20e6_treasure_cash_enabled(void) {
  return ai_euro_env_flag("AI_20E6_TREASURE_CASH", AI_20E6_TREASURE_CASH_DEFAULT);
}

int ai_euro_20e6_treasure_cash_in(
  ColonizeTurnContext* ctx,
  ColonizeUnit* u,
  int nation_id
) {
  if (!ctx || !ctx->units || !ctx->map || !ctx->colonies || !u || !u->active) {
    return 0;
  }
  if (!ctx->col1_ok || !ctx->col1) {
    return 0; /* no nation record to credit */
  }
  if (u->id < 0 || u->id >= COLONIZE_UNITS_MAX || u->aboard_ship_id >= 0) {
    return 0; /* a passenger is not standing in the colony */
  }
  if (!ai_euro_20e6_treasure_cash_enabled()) {
    return 0;
  }
  /* Europe-pool lane sentinels are not map coordinates (47b9 trap 3). */
  if (ai_euro_in_europe(u->x, u->y)) {
    return 0;
  }
  Ai20e6Unit s;
  ai_euro_20e6_prologue(ctx, u, nation_id, &s);
  if (s.dos_type != UNITS_KIND_TREASURE) {
    return 0;
  }
  if (s.cid < 0) {
    return 0; /* iStack_38 < 0: off-land, DOS never runs the band */
  }
  /* iStack_6 (raw 2250): a goal-tasked unit skips the whole band. */
  if (s.order_code == 't' || s.order_code == 'i') {
    return 0;
  }
  /* iStack_2e == 0, read the OpenCol way (47b9 trap 1). */
  if (!(s.home_colony >= 0 && s.home_dist == 0)) {
    return 0;
  }
  int crown_pct = 0;
  if (ai_euro_improved(ctx, nation_id)) {
    /* #1984: the King's galleon loads at a coastal colony; an inland one
     * sends the train on to the nearest port (dead-end arm 2) unless its
     * landmass has none. */
    const ColonizeColony* home = colonies_get(ctx->colonies, s.home_colony);
    if (home && (home->colony_flags & COLONIZE_COLONY_FLAG_COASTAL) == 0 &&
        ai_euro_improved_treasure_port(ctx, nation_id, u->x, u->y, s.cid) >= 0) {
      return 0;
    }
    crown_pct = ai_euro_improved_treasure_crown_pct(ctx, nation_id);
  }
  const int uid = u->id; /* the call despawns u — snapshot before it runs */
  const int ux = u->x;
  const int uy = u->y;
  const int gold = units_ai_treasure_cash_in_colony(
    ctx->units, ctx->col1, nation_id, uid, crown_pct, ctx->ai_popups, ctx->messages
  );
  if (getenv("AI_20E6_TREASURE_TRACE")) {
    fprintf(
      stderr,
      "[20e6-treasure] unit %d n%d (%d,%d) colony %d -> cash %d\n",
      uid, nation_id, ux, uy, s.home_colony, gold
    );
  }
  return 1; /* DOS destroys the unit whatever the value byte held */
}

/* raw 88987-89009 (md:2925-2945): the 0x42 / 0x65 park arms of the LAB_4d2e
 * tail (no attack scored, no surplus-garrison hold), each needing no
 * stackmate (08bc mode 2 < 2), then plan 'B' / 'e', LAB_5899:
 *   'B': @UNIT flag bit0 (the armed hulls), outside a colony (local_2e != 0),
 *        own CONTACT goal (FUN_521d_0116 code 0) on the tile with prio 1..4;
 *   'e': flag bit2 (the land fighters), any nonzero ESCORT (code 2) prio —
 *        no local_2e test and no prio cap. DOSBox independence 5->6: the
 * crown's new Man-O-War reaches its goal (50,53) and saves 'B', orders 5.
 * Returns 1 when the unit parked. */
int ai_euro_20e6_park_arms_4d2e(ColonizeTurnContext* ctx, ColonizeUnit* u, const Ai20e6Unit* s) {
  const int flags = ai_euro_20e6_type_flags(s->dos_type);
  const int stack = units_tile_chain_count(ctx->units, u->x, u->y);
  for (int arm = 0; arm < 2; ++arm) {
    const int bit = arm == 0 ? 1 : 4;
    const int code = arm == 0 ? 0 : 2;
    if ((flags & bit) == 0) {
      continue;
    }
    if (arm == 0 && s->home_dist == 0) {
      continue; /* local_2e == 0 */
    }
    const int prio = ai_goals_max_primary_prio(u->nation_id, u->x, u->y, code);
    if (prio != 0 && (arm == 1 || prio < 5) && stack < 2) {
      u->col1_ai_plan = arm == 0 ? 0x42 : 0x65;
      ai_euro_20e6_stay_tail_589e(u);
      return 1;
    }
  }
  return 0;
}

/*
 * DOS-LITERAL FUN_521d_20e6 Missionary arm (type 3, recovered C md:2366-2399,
 * OVL14 0x4860-0x49f2): over every settlement on the unit's landmass,
 *   score = (alarm(tribe, nation) << 3) / (dist(unit, village) + 1), x1.5 for
 *   a capital; strict `>` from -999.
 * A village already holding THIS nation's mission (+5 & 0xf) is a candidate
 * only when the treasury is >= 2500, the alarm <= 0x4a, the tribe has met the
 * nation (0x20) and power_rank[human] > power_rank[nation]. The pick commits
 * a goto with plan 'J' (0x49e8 MOV DX,0x4a -> LAB_27f5); no pick turns the
 * unit's type byte to 0 (+0x3146 = 0, a Free Colonist). DOSBox 1512: the
 * French missionary walked for the Arawak village beside its colony.
 * Returns 1 when a course was set.
 */
static int ai_euro_20e6_4d2e_tail(
  ColonizeTurnContext* ctx, ColonizeUnit* u, Ai20e6Unit* s, int force_wander
);

/*
 * FUN_521d_20e6 pre-LAB_4d2e gate, raw 90210-90219 (full transcription in
 * ai_euro_move_scoring_gate): 1 = `goto LAB_521d_4d2e`, 0 = `goto
 * LAB_521d_5a78` (the unit keeps its course for FUN_521d_5b66 to walk).
 * Only a 0x0b unit on its goal is exempt (raw 90212); a one-step 0x0c unit
 * standing on its step tile still needs FUN_281f_0984.
 */
static int ai_euro_20e6_pre_4d2e_gate(ColonizeTurnContext* ctx, const ColonizeUnit* u, int nation_id) {
  const int step_at_goal =
    u->orders == AI_EURO_ACT_STEP && u->goto_x == u->x && u->goto_y == u->y;
  return (!ai_euro_has_useful_goto(u, ctx->map) && !step_at_goal) ||
         ai_euro_20e6_adjacent_foreign_09dc(ctx, u->x, u->y, nation_id);
}

int ai_euro_20e6_missionary_arm(ColonizeTurnContext* ctx, ColonizeUnit* u, int nation_id) {
  if (!ctx || !ctx->units || !ctx->map || !ctx->col1_ok || !ctx->col1 || !ctx->col1->tribe ||
      !u || !u->active || u->aboard_ship_id >= 0 || ai_euro_in_europe(u->x, u->y)) {
    return 0;
  }
  Ai20e6Unit s;
  ai_euro_20e6_prologue(ctx, u, nation_id, &s);
  if (s.dos_type != UNITS_KIND_MISSIONARY || s.cid < 0 || s.order_code == 't' ||
      s.order_code == 'i') {
    return 0;
  }
  const ColonizeCol1Save* col1 = ctx->col1;
  const int human = col1_rival_human(col1, ctx->human_nation); /* DS:0x5398, raw 90062, TB-66 */
  const bool improved = ai_euro_improved(ctx, nation_id);
  int best = -999;
  int pick = -1;
  for (uint16_t i = 0; i < col1->head.tribe_count; ++i) {
    const ColonizeCol1Tribe* t = &col1->tribe[i];
    if (map_continent_id_at(ctx->map, t->x, t->y) != s.cid) {
      continue;
    }
    const int tn = (int)t->nation_id;
    if (tn < 4 || tn > 11) {
      continue;
    }
    const int alarm = ai_diplo_indian_alarm(col1, tn, nation_id);
    /* MOD_AI_IMPROVEMENTS #1872: only unmissioned villages no other own
     * Missionary walks to, nearest first while alarm is low. */
    if (improved && (t->mission != COL1_TRIBE_MISSION_NONE ||
                     ((u->goto_x != t->x || u->goto_y != t->y) &&
                      ai_euro_mission_claimed(ctx->units, nation_id, t->x, t->y)))) {
      continue;
    }
    if ((t->mission & 0x0f) == nation_id) {
      /* raw 90058-90060: the own-mission skip reads the tribe's alarm toward,
       * and contact with, DS:0x5398 (FUN_281f_030c / 0a38(0x8d52, 0x5398)),
       * not the AI's own; only the score below uses the AI's alarm. */
      const bool human_ok = human >= 0 && human < 4;
      if (europe_nation_gold(ctx->europe, ctx->col1, nation_id) < 0x9c4u ||
          (human_ok && ai_diplo_indian_alarm(col1, tn, human) > 0x4a) ||
          /* DOS 8c28 passes the tribe index without +4: dos_bugs_ai.md DB-70. */
          (human_ok && (col1->indian[tn - 4].euro_diplo[human] & COL1_INDIAN_MET_BIT) == 0) ||
          (human >= 0 && human < 4 && ctx->euro_power_rank_ok &&
           ctx->euro_power_rank[human] <= ctx->euro_power_rank[nation_id])) {
        continue;
      }
    }
    int score = ((alarm << 3) + (improved ? 8 : 0)) / (map_dos_dist(u->x - (int)t->x, u->y - (int)t->y) + 1);
    if (t->state.capital) {
      score += score >> 1;
    }
    if (best < score) {
      best = score;
      pick = (int)i;
    }
  }
  if (pick < 0) {
    const int ti = units_kind_type_index(ctx->units, UNITS_KIND_COLONIST);
    if (ti >= 0) {
      /* DOS keeps spent MP (+0x3149), not moves left: re-derive the port's
       * remaining count from the Colonist allotment (Missionary 2 -> 1). */
      const int spent = units_max_mp(ctx->units, u->id) - u->moves;
      u->type_index = ti; /* +0x3146 = 0 only: profession and goods bytes stay */
      const int left = units_max_mp(ctx->units, u->id) - spent;
      u->moves = left > 0 ? left : 0;
    }
    /*
     * Raw 90088 falls through the rest of the same 20e6 call (raw 90094-90206
     * take nothing for a non-explorer) to the pre-LAB_4d2e gate and on into
     * LAB_521d_4d2e, still on this call's pre-strip locals. DOSBox 1596: the
     * Dutch Missionary at Vlissingen is stripped, wander-steps off the colony
     * ('9', 0x0c) and only walks back on its next act; joining it on the
     * spot was the port's re-act seeing a fresh Colonist on the colony tile.
     */
    ai_euro_20e6_explorer_flag(ctx, u, &s); /* local_6a, pre-strip type */
    /* Everything downstream reads +0x3146 live (local_64, the only cached
     * copy, raw 88411, is never read): the wander scan's found-score /
     * cost-byte choice (raw 88709-88731) sees the Colonist's type flags,
     * not the Missionary's 0x20 (port_bugs.md #1650). */
    s.dos_type = ai_euro_20e6_dos_type(ctx->units, u);
    s.flags = ai_euro_20e6_type_flags(s.dos_type);
    s.combat = ai_euro_20e6_type_combat(s.dos_type);
    if (ai_euro_20e6_pre_4d2e_gate(ctx, u, nation_id)) {
      (void)ai_euro_20e6_4d2e_tail(ctx, u, &s, 0);
    }
    return 1;
  }
  u->col1_ai_plan = 0x4a; /* 'J' */
  const int vx = (int)col1->tribe[pick].x;
  const int vy = (int)col1->tribe[pick].y;
  ai_euro_set_goto(u, AI_EURO_ACT_GOAL, vx, vy);
  /* 27f5 -> 5b66's first step enters the village: 479b's adjacent sign step
   * -> 465b -> FUN_4d56_4528 case 3/4/7 (ai_euro_4528_ai_village_entry, same
   * act; DOSBox 1513: the French missionary founded the Arawak mission from
   * the next tile). DOS has no visit here; the old one ran before the walk's
   * own 4528, so a surviving (case 7 incite) missionary visited twice
   * (port_bugs.md #1446). */
  return 1;
}

/*
 * LAB_521d_47b9 — wagon / treasure dead-end destroy (raw 2249-2360 of
 * move_scoring_20e6_full.md; `47b9` itself is just
 * `FUN_1000_89f8(unit)` = FUN_281f_0808 → FUN_1427_0824 destroy_unit, then
 * return). Reached from the LAB_521d_457e band once the ship arms above it
 * have declined, so it is the AI's cleanup for a hauler with nowhere to go.
 *
 * Wagon Train (type 0x0c), village-delivery slot unit+0x3158 == 0:
 *   - standing on an own colony (iStack_2e == 0): bind +0x314a to it and park
 *     (orders 0x55) — not a dead end.
 *   - unbound (+0x314a < 0) and the nearest own colony is NOT on this
 *     landmass (iStack_2c != iStack_38, and iStack_2c is −2 when the nation
 *     owns no colony at all) → DESTROY.
 *   - otherwise bind the nearest own colony and goto it (LAB_4701/4567).
 * Treasure Train (type 0x0a), not standing in a colony:
 *   - nearest own colony on this landmass → bind + goto (LAB_4701).
 *   - else nearest own unit (FUN_1000_8a98) on this landmass → walk to it
 *     (LAB_27f5; the escort/galleon rendezvous).
 *   - else, when the adjacent-claim probe (FUN_OVL14_0072d6 → FUN_521d_0906,
 *     ai_euro_20e6_probe_adjacent) names the human player (DS:0x5398)
 *     → DESTROY.
 *
 * NOT ported here, deliberately:
 *   - the +0x3158 != 0 village-errand arm lives in
 *     ai_euro_20e6_wagon_village_errand (ported 2026-09-06f with the wagon
 *     load matrix that writes the latch); this function only handles the
 *     +0x3158 == 0 arms and skips errand wagons below.
 *
 * The treasure in-colony cash-in (iStack_2e == 0) is the band's FIRST treasure
 * arm and lives in ai_euro_20e6_treasure_cash_in below, called ahead of the
 * rest of the treasure chain so DOS precedence holds; this function is only
 * reached once that arm has declined.
 *
 * Returns 0 when the band declined, 1 when it bound a course (LAB_4701 /
 * LAB_27f5) and 2 when the unit was destroyed (caller must stop touching it).
 */
int ai_euro_20e6_47b9_dead_end(ColonizeTurnContext* ctx, ColonizeUnit* u, int nation_id) {
  if (!ctx || !ctx->units || !ctx->map || !ctx->colonies || !u || !u->active) {
    return 0;
  }
  if (u->id < 0 || u->id >= COLONIZE_UNITS_MAX || u->aboard_ship_id >= 0) {
    return 0;
  }
  /* DOS's unit loop never reaches 20e6 for a unit sitting in the Europe pool
   * (its x/y are the lane sentinels, not map coords) — without this guard a
   * wagon waiting in Europe reads iStack_38 = −1 and looks stranded. */
  if (ai_euro_in_europe(u->x, u->y)) {
    return 0;
  }
  Ai20e6Unit s;
  ai_euro_20e6_prologue(ctx, u, nation_id, &s);
  if (s.dos_type != UNITS_KIND_WAGON && s.dos_type != UNITS_KIND_TREASURE) {
    return 0;
  }
  if (s.cid < 0) {
    return 0; /* iStack_38 < 0: off-land (aboard / sentinel) — no dead-end call */
  }
  /* iStack_6 (raw 2250): a unit already tasked by the goal engine skips the
   * whole band and falls straight to LAB_5a78. */
  if (s.order_code == 't' || s.order_code == 'i') {
    return 0;
  }
  /* iStack_2e == 0: on an own colony (a miss leaves home_dist 9999). */
  const int in_own_colony = (s.home_colony >= 0 && s.home_dist == 0);
  const int destroy_trace = getenv("AI_20E6_DEADEND_TRACE") != NULL;

  if (s.dos_type == UNITS_KIND_WAGON) {
    /* The wagon 457e arm now lives whole in ai_euro_20e6_wagon_origin_walk
     * (bind / park / walk / destroy), called from ai_euro_try_wagon_haul in
     * DOS position. Nothing left for the act-level dead-end pass to do. */
    return 0;
  }

  /* Treasure Train. #1984: an improved nation's train heads for its nearest
   * coastal colony, where the King's galleon takes it. */
  const int port = ai_euro_improved(ctx, nation_id)
                     ? ai_euro_improved_treasure_port(ctx, nation_id, u->x, u->y, s.cid) : -1;
  if (port >= 0) {
    const ColonizeColony* pc = colonies_get(ctx->colonies, port);
    u->col1_ai_plan = 0x35;
    ai_euro_set_goto(u, AI_EURO_ACT_GOAL, pc->x, pc->y);
    return 1;
  }
  if (in_own_colony) {
    return 0; /* cash-in arm — ai_euro_20e6_treasure_cash_in already had it */
  }
  /*
   * arm 2 (raw 90016-90017): `uVar14 = local_62; if (local_2c == local_38)
   * goto LAB_4701` — FUN_281f_09e6(nearest own colony) selects it, LAB_4567
   * loads its coords and LAB_27f5 walks there. local_62 is the prologue's
   * nearest own colony by FUN_281f_037a distance with NO coastline term, and
   * the guard is a continent-id compare. DOS does not write the unit's
   * +0x314a origin byte on this arm (only the wagon 457e arm does).
   */
  if (s.home_cid == s.cid && s.home_colony >= 0) {
    const ColonizeColony* home = colonies_get(ctx->colonies, s.home_colony);
    if (home && home->active && home->nation_id == nation_id) {
      /* No "already walking there" shortcut: 27f5 -> 20c6 rewrites plan,
       * orders 0x0b and goal every time (port_bugs.md #1651). */
      u->col1_ai_plan = 0x35; /* LAB_4567: DX = '5' (asm OVL14 0x4574) */
      ai_euro_set_goto(u, AI_EURO_ACT_GOAL, home->x, home->y);
      return 1;
    }
  }
  /*
   * arm 3 (raw 90018-90030): nearest own unit (FUN_281f_08a8) whose tile's
   * continent id equals the treasure's → LAB_27f5 walk to it, plan '!'
   * (asm OVL14 0x482b: MOV DX,0x21; JMP LAB_27f5 -> 20c6 orders 0x0b).
   */
  {
    const int mate = ai_euro_20e6_nearest_own_unit(ctx, nation_id, u->id, u->x, u->y);
    if (mate >= 0) {
      const ColonizeUnit* mu = units_get_const(ctx->units, mate);
      if (mu && map_continent_id_at(ctx->map, mu->x, mu->y) == s.cid) {
        u->col1_ai_plan = 0x21; /* '!' */
        ai_euro_set_goto(u, AI_EURO_ACT_GOAL, mu->x, mu->y);
        return 1;
      }
    }
  }
  {
    /* Raw 90036: `thunk_FUN_2a1f_047c(...) == DS:0x5398`. */
    const int human = (ctx->col1_ok && ctx->col1)
                        ? col1_rival_human(ctx->col1, col1_save_human_nation(ctx->col1)) : -1; /* TB-66 */
    if (human >= 0 && ai_euro_20e6_probe_adjacent(ctx, u->x, u->y, nation_id, 0) == human) {
      if (destroy_trace) {
        fprintf(stderr, "[47b9] treasure %d n%d (%d,%d) stranded -> destroy\n",
                u->id, nation_id, u->x, u->y);
      }
      (void)units_despawn(ctx->units, u->id);
      return 2;
    }
  }
  return 0;
}

/*
 * LAB_521d_457e wagon arm, WHOLE (raw 2256-2289 — doc 2263-2296), the
 * `type == 0x0c && +0x3158 == 0` band. Replaces the port's old substitute of
 * letting wagons peel the ships-only 4393 work queue (divergence retired
 * 2026-09-07):
 *
 *   if (iStack_2e == 0) {                     // standing at an own colony
 *     if (+0x314a < 0) +0x314a = uStack_62;   // bind origin to it
 *     if (+0x314a == uStack_62) {             // at MY colony:
 *       +0x314b = 0x55; goto LAB_5899;        //   park (sentry cache byte)
 *     }
 *   }
 *   if (+0x314a < 0) {
 *     if (iStack_2c != iStack_38) goto 47b9;  // unbound, no own colony on
 *     +0x314a = uStack_62;                    //   this landmass → DESTROY
 *   }
 *   bind colony +0x314a; goto LAB_4567;       // walk home (27f5)
 *
 * DOS's 0x55 is 20e6's own per-unit decision cache, not a real order — the
 * band re-runs next turn — so the park is modelled as claiming the beat with
 * no goto. The lifecycle this closes: dump at bound colony (arrival block) →
 * load one hold + errand → village sell (2820 clears +0x3158) → walk home →
 * park/dump again. Returns 1 when the beat is claimed (incl. destroy).
 */
int ai_euro_20e6_wagon_origin_walk(
  ColonizeTurnContext* ctx,
  int nation_id,
  ColonizeUnit* u
) {
  if (!ctx || !ctx->units || !ctx->map || !ctx->colonies || !u || !u->active) {
    return 0;
  }
  if (u->id < 0 || u->id >= COLONIZE_UNITS_MAX || u->aboard_ship_id >= 0) {
    return 0;
  }
  if (ai_euro_in_europe(u->x, u->y)) {
    return 0; /* DOS's unit loop never reaches 20e6 in the Europe pool */
  }
  Ai20e6Unit s;
  ai_euro_20e6_prologue(ctx, u, nation_id, &s);
  if (s.dos_type != UNITS_KIND_WAGON || s.cid < 0) {
    return 0;
  }
  if (s.order_code == 't' || s.order_code == 'i') {
    return 0; /* iStack_6 (raw 2250): tasked unit skips the band */
  }
  if (ai_euro_wagon_errand_get(u->id)) {
    return 0; /* +0x3158 != 0 — the errand walker owns this wagon */
  }
  const int destroy_trace = getenv("AI_20E6_DEADEND_TRACE") != NULL;
  /* iStack_2e == 0: on an own colony (a miss leaves home_dist 9999). */
  const int in_own_colony = (s.home_colony >= 0 && s.home_dist == 0);
  int ori = ai_euro_20e6_origin_get(u);
  if (in_own_colony) {
    if (ori < 0) {
      ai_euro_20e6_origin_set(u, s.home_colony);
      ori = s.home_colony;
    }
    if (ori == s.home_colony) {
      /* raw 2268-2269: +0x314b = 0x55, then LAB_5899 -> 589e (facing 8,
       * act_state 5/6). Without the sentry the wagon stayed act_state 0 and
       * every later wave re-ran the load matrix, one rand(0,3) a beat
       * (DOSBox tr10 12->13: Bahia's wagon draws once, saves orders 5 / 'U'). */
      u->col1_ai_plan = 0x55;
      ai_euro_20e6_stay_tail_589e(u);
      return 1;
    }
  }
  if (ori < 0) {
    if (s.home_cid != s.cid) {
      if (destroy_trace) {
        fprintf(stderr, "[47b9] wagon %d n%d (%d,%d) no colony on cid %d -> destroy\n",
                u->id, nation_id, u->x, u->y, s.cid);
      }
      (void)units_despawn(ctx->units, u->id);
      return 1;
    }
    ai_euro_20e6_origin_set(u, s.home_colony);
    ori = s.home_colony;
  }
  const ColonizeColony* home = colonies_get(ctx->colonies, ori);
  if (!home || !home->active) {
    /* port_bugs.md #814: DOS keeps the dangling +0x314a and walks to the stale
     * colony record (raw 89960-89964: `uVar14 = +0x314a` → LAB_521d_4701 →
     * LAB_521d_4567) — it never unbinds. The port cannot dereference a dead
     * slot, so it claims the beat and leaves the binding alone; the colony
     * tick rebinds. Do NOT reintroduce an `origin_set(u, -1)` here. A live
     * record owned by someone else is walked to like any other (DOSBox
     * independence 7->8: a captured Dutch wagon heads for New Amsterdam). */
    return 1;
  }
  /* port_bugs.md #814: no `x == home->x && y == home->y` arm in DOS — the
   * in-colony case is the `iStack_2e == 0` / park-0x55 arm above
   * (raw 89945-89953). */
  if (units_orders_follow_goto(u->orders) && u->goto_x == home->x && u->goto_y == home->y) {
    return 1;
  }
  u->col1_ai_plan = 0x35; /* LAB_4567: DX = '5' (asm OVL14 0x4574) */
  ai_euro_set_goto(u, AI_EURO_ACT_GOAL, home->x, home->y);
  return 1;
}

/*
 * LAB_521d_457e empty-ship High Seas cadence (raw 2251-2257). An untasked
 * ship (type 0x0d..0x12) carrying no passengers (iStack_a8 == 0) and no
 * TradeGoods/Tools/Muskets/Horses (iStack_44 < 0, the LAB_3558 per-cargo
 * tally's max id over `> 0xc || == 8`), whose type gate bVar7 holds, jumps to
 * LAB_521d_3fa6 when EITHER unit+0x3148 bit 0x20 is set OR
 * `((char)unit_index + (char)DS:0x538e) & 0x1f == 0` (DS:0x538e = the turn
 * counter — europe_nation_eot.md). LAB_3fa6 = FUN_1000_94da → FUN_291f_02ea →
 * FUN_48d3_015e: spiral out for a High Seas tile (terrain 0x1a) that is empty
 * or own, latch it as the goto and stamp orders 0x45 — i.e. sail home.
 *
 * bVar7 (decomp 88556-88579), full formula live 2026-09-07 — the "budget
 * bytes with no decoded writer" turned out to be census fields the port
 * already persists (save I/O rows FUN_1d1d_060c(0x9414,4,..) /
 * (0x924c,0x4c,..) pinned them): 0x9414 = stuff.ship_cargo_totals,
 * 0x924c stride-0x13 = stuff.unit_type_counts[4][19], so −0x6da4/−0x6da2 =
 * counts of type 0x10 (Privateer) / 0x12 (Man-O-War).
 *   - base: type != 0x12;
 *   - Frigate (0x11): ship_cargo_totals[n] − 3*frigate_count[n] −
 *     privateer_count[n] < 4, AND FUN_281f_0984 (→ FUN_1427_09dc, the
 *     8-adjacent foreign-owner-on-same-body probe) returns 0;
 *   - Privateer (0x10): DS:0xa89b ≥ 2 || DS:0x9e52 ≥ 7 — those are the
 *     census frigate-pressure tallies (own colonies with a foreign Frigate
 *     in reach / their pop sum, ai_euro_s_ship_pressure), NOT difficulty (the old
 *     substitution misread 0xa89b);
 *   - Man-O-War (0x12): re-allowed on odd unit index or
 *     unit_type_counts[n][0x12] == 1.
 *
 * WIRED LIVE (2026-09-06d), in DOS order: the ship act calls this only after
 * the 4393 work-queue haul (ai_euro_try_ship_trade_haul) declines, which is
 * where LAB_457e sits in the raw flow, and behind the same
 * `!at_war && !ship_has_useful_goto` chain guard as its
 * neighbours. The cadence fires on the goldens (46 hits in the 2026-10-31
 * leaf count). Kill switch / bisect: AI_20E6_HS_CADENCE=0.
 *
 * Thin: DOS also stamps orders 0x45 and act_state 3/0xb on the unit; the port
 * stamps UNITS_ORDER_AI_SAIL onto the spiral tile and leaves the actual
 * Europe crossing to the existing high-seas handling.
 */
#ifndef AI_20E6_HS_CADENCE_DEFAULT
#define AI_20E6_HS_CADENCE_DEFAULT 1
#endif

int ai_euro_20e6_hs_cadence_enabled(void) {
  return ai_euro_env_flag("AI_20E6_HS_CADENCE", AI_20E6_HS_CADENCE_DEFAULT);
}

/* DOS-LITERAL FUN_1427_09dc raw 7927-7968. 03e4 reads layer2
 * bit 0x02 (settlement), 0314 reads bit 0x01 (unit). A mover outside a
 * settlement only detects adjacent units in its own water/land domain.
 * Swapping these probes let coastal Braves interrupt a ship's arrived
 * order before the pathfinder could clear its facing (#530).
 * DOS bug, reproduced in DOS mode only (docs/tolerated_dos_bugs_ai.md TB-27): a
 * settlement neighbour overwrites the reference medium (`water`) for the
 * following tiles; 0b08 keeps the centre medium fixed. */
int ai_euro_20e6_adjacent_foreign_09dc(const ColonizeTurnContext* ctx, int x, int y, int nation_id) {
  if (!ctx || !ctx->map || !ctx->units) return 0;
  const ColonizeCol1Save* col1 = ctx->col1_ok ? ctx->col1 : NULL;
  const int settled = ai_euro_20e6_colony_owner_at(ctx, x, y) >= 0 ||
                      ai_euro_village_nation_at(col1, x, y) >= 0;
  int water = map_tile_is_water(ctx->map, x, y);
  for (int d = 0; d < 8; ++d) {
    const int nx = x + MAP_DIR8_DX[d];
    const int ny = y + MAP_DIR8_DY[d];
    if (!map_in_bounds(ctx->map, nx, ny)) {
      continue;
    }
    const int domain = settled ? water : map_tile_is_water(ctx->map, nx, ny);
    int owner = ai_euro_20e6_colony_owner_at(ctx, nx, ny);
    if (owner < 0) {
      owner = ai_euro_village_nation_at(col1, nx, ny);
    }
    if (owner < 0) {
      const int uid = units_id_at(ctx->units, nx, ny);
      const ColonizeUnit* nu = uid >= 0 ? units_get_const(ctx->units, uid) : NULL;
      owner = nu ? nu->nation_id : -1;
    } else if (dos_buggy_behavior()) {
      water = domain; /* TB-27: fixed (centre medium kept) under !dos_buggy_behavior() */
    }
    if (owner >= 0 && owner != nation_id && domain == water) {
      return 1;
    }
  }
  return 0;
}

/* DOS FUN_1427_0824 compacts on deletion; the port retains storage holes.
 * Index arithmetic must use the live record ordinal, as save export does.
 * Fresh 1553 DOS: deleting the earlier Brave changes the hull from 35 to
 * 34, so it misses (index + turn 61) & 31 == 0. */
static int ai_euro_20e6_unit_index(const ColonizeUnitPool* pool, const ColonizeUnit* u) {
  int index = 0;
  for (int i = 0; i < units_slot_end(pool); ++i) {
    const ColonizeUnit* member = &pool->units[i];
    if (member == u) return index;
    index += member->active;
  }
  return -1;
}

/* bVar7 (decomp 88556-88579) — see the HS-cadence header above for the
 * operand decode. `u` is the acting ship. */
int ai_euro_20e6_457e_type_gate(
  const ColonizeTurnContext* ctx, const ColonizeUnit* u, int dos_type
) {
  const int n = u ? u->nation_id : -1;
  const ColonizeCol1Stuff* stuff =
    (ctx && ctx->col1_ok && ctx->col1) ? &ctx->col1->stuff : NULL;
  if (dos_type == UNITS_KIND_MAN_O_WAR) { /* Man-O-War (decomp 88576-88579) */
    /* DOS-LITERAL raw 88577: `(param_1 & 1) != 0` — param_1 is the unit's
     * ARRAY INDEX into the 300-slot pool, not its id (ids start at 1 and are
     * not slots; docs/conventions.md). port_bugs.md #878(a). */
    if (u && ctx && ctx->units && (ai_euro_20e6_unit_index(ctx->units, u) & 1) != 0) {
      return 1;
    }
    return stuff && n >= 0 && n < 4 && stuff->unit_type_counts[n][0x12] == 1;
  }
  if (dos_type == UNITS_KIND_FRIGATE) { /* Frigate (decomp 88557-88566) */
    if (!stuff || !u || n < 0 || n > 3) {
      return 0;
    }
    const int budget = (int)stuff->ship_cargo_totals[n] -
                       3 * (int)stuff->unit_type_counts[n][0x11] -
                       (int)stuff->unit_type_counts[n][0x10];
    if (budget >= 4) {
      return 0;
    }
    return !ai_euro_20e6_adjacent_foreign_09dc(ctx, u->x, u->y, n);
  }
  if (dos_type == UNITS_KIND_PRIVATEER) { /* Privateer (decomp 88567-88574) */
    if (n < 0 || n > 3) {
      return 0;
    }
    const AiEuroShipPressure* sp = &ai_euro_s_ship_pressure[n];
    return sp->frigate_colonies >= 2 || sp->frigate_pop >= 7;
  }
  return 1;
}

/*
 * bVar20 seed (DOS-LITERAL FUN_521d_20e6 raw 88556-88573). bVar7
 * (ai_euro_20e6_457e_type_gate) is bVar20 *plus* the Man-O-War re-allow arm
 * at raw 88574-88579, so bVar20 is that same body with Man-O-War forced false:
 *   raw 88556: bVar20 = type != 0x12;
 *   raw 88557-88566 / 88567-88573: the Frigate / Privateer narrowings, shared
 *     verbatim with bVar7.
 * This seed is the bVar20 read by the LAB_521d_4393 entry gate (raw 89877) and
 * by the colony goods-load loop `while (local_d2 != 0 && bVar20)` (raw 90295):
 * both sit outside LAB_521d_4d2e, and local_2e (DS:0x8db8) is written once in
 * the prologue, so the load loop is never entered after the 4d2e re-derive
 * (raw 88619-88628, incl. the WoI clear) — that value is modelled by the
 * wander scorer's fog_enable in ai_euro_20e6_wander_step. port_bugs.md #818.
 */
int ai_euro_20e6_type_gate_no_manowar(
  const ColonizeTurnContext* ctx, const ColonizeUnit* u, int dos_type
) {
  if (dos_type == UNITS_KIND_MAN_O_WAR) {
    return 0; /* raw 88556 base term, before the bVar7 re-allow */
  }
  return ai_euro_20e6_457e_type_gate(ctx, u, dos_type);
}

/* Shared entry of the two 3fa6 sail-home triggers below: the 20e6 prologue,
 * then the ship band (@UNIT 0x0d..0x12) with order byte local_6 (iStack_6)
 * not 't' / 'i' (raw 88418-88422). 0 = the trigger does not fire. */
static int ai_euro_20e6_ship_band_entry(
  ColonizeTurnContext* ctx, ColonizeUnit* u, int nation_id, Ai20e6Unit* s
) {
  if (!ctx || !ctx->units || !ctx->map || !u || !u->active) {
    return 0;
  }
  if (u->id < 0 || u->id >= COLONIZE_UNITS_MAX) {
    return 0;
  }
  ai_euro_20e6_prologue(ctx, u, nation_id, s);
  if (s->dos_type < 0xd || s->dos_type > 0x12) {
    return 0;
  }
  return s->order_code != 't' && s->order_code != 'i';
}

COLONIZE_INTERNAL int ai_euro_20e6_457e_hs_cadence(ColonizeTurnContext* ctx, ColonizeUnit* u, int nation_id) {
  int tally[COLONIZE_CARGO_COUNT];
  const int delivery_type = ai_euro_20e6_delivery_tallies(ctx, u, tally);
  return ai_euro_20e6_457e_hs_cadence_snapshot(
    ctx, u, nation_id, u ? u->cargo_count : 0, delivery_type
  );
}

int ai_euro_20e6_457e_hs_cadence_snapshot(
  ColonizeTurnContext* ctx, ColonizeUnit* u, int nation_id, int stack_other, int delivery_type
) {
  Ai20e6Unit s;
  if (!ai_euro_20e6_ship_band_entry(ctx, u, nation_id, &s)) {
    return 0;
  }
  /* DOS local_a8/local_44 survive unloading and the delivery sell tail. */
  if (stack_other != 0 || delivery_type >= 0) return 0;
  if (!ai_euro_20e6_457e_type_gate(ctx, u, s.dos_type)) {
    return 0;
  }
  const int spare = (u->col1_flags15 & AI_EURO_F3148_SPARE) != 0; /* unit+0x3148 */
  /* DOS adds the compact unit-array index, which is not the runtime id. */
  const int unit_index = ai_euro_20e6_unit_index(ctx->units, u);
  if (!spare && (((char)unit_index + (char)s.turn) & 0x1f) != 0) {
    return 0;
  }
  if (getenv("AI_20E6_HS_TRACE")) {
    fprintf(stderr, "[457e] ship %d n%d (%d,%d) turn %d spare %d -> sail home\n", u->id,
            nation_id, u->x, u->y, s.turn, spare);
  }
  return ai_euro_20e6_3fa6_sail_home(ctx, u, nation_id);
}

/*
 * DS:0x945a[nation] — rebuilt every turn by the census FUN_4962_0018 (raw
 * 78147 clears it, raw 78167-78170 bumps it): own NON-ship units whose map x
 * byte satisfies `x - nation == -0x14`, i.e. standing on this nation's Europe
 * dock column (236+n). DOS's 48d3_0346 departure decrements it once per land
 * passenger (raw 77748). The port parks every nation's dock on the single
 * off-map slot (units_coords_in_europe_park), so the same tally spells
 * "own land units waiting in Europe".
 */
int ai_euro_europe_dock_land_units(const ColonizeUnitPool* units, int nation_id) {
  if (!units || nation_id < 0 || nation_id > 3) {
    return 0;
  }
  int n = 0;
  for (int i = 0; i < units_slot_end(units); ++i) {
    const ColonizeUnit* u = &units->units[i];
    if (!u->active || u->nation_id != nation_id || u->aboard_ship_id >= 0) {
      continue;
    }
    if (units_is_sea(units, u->id)) {
      continue;
    }
    if (units_coords_in_europe_park(u->x, u->y)) {
      n++;
    }
  }
  return n > 127 ? 127 : n;
}

/*
 * DS:0x9456[nation] — the same census's hull tally (raw 78182-78185): own
 * ships standing in the two Europe-bound lane columns (240+n / 244+n).
 * FUN_48d3_015e bumps it the instant a hull is GIVEN its Europe course (raw
 * 77712), and the divert arm decrements it again (raw 90575), so it is a
 * "how many hulls are already heading home" throttle rather than a position
 * read. The port keeps the same byte (ai_euro_s_9456: census at the
 * dispatcher start, then the bump and the 5b66 'E' wake decrement). A docked
 * hull is not counted (it stands on 236+n).
 */
uint8_t ai_euro_s_9456[4];
uint8_t ai_euro_s_9456_valid[4];

/* The FUN_4962_0018 census half of DS:0x9456 (raw 78182-78185): own hulls
 * whose x is 240+n or 244+n. Taken at the nation's dispatcher start, like
 * DS:0x945a; later in the turn only 015e's bump and 5b66's 'E' wake move it
 * (port_bugs.md #1626). A stamped hull still in the New World is not
 * counted. */
void ai_euro_9456_census(const ColonizeUnitPool* units, int nation_id) {
  if (!units || nation_id < 0 || nation_id > 3) {
    return;
  }
  uint8_t n = 0;
  for (int i = 0; i < units_slot_end(units); ++i) {
    const ColonizeUnit* u = &units->units[i];
    if (u->active && u->nation_id == nation_id && units_is_sea(units, u->id) &&
        (u->x == 240 + nation_id || u->x == 244 + nation_id)) {
      n++;
    }
  }
  ai_euro_s_9456[nation_id] = n;
  ai_euro_s_9456_valid[nation_id] = 1;
}

int ai_euro_europe_lane_ships(const ColonizeUnitPool* units, int nation_id) {
  if (!units || nation_id < 0 || nation_id > 3) {
    return 0;
  }
  if (ai_euro_s_9456_valid[nation_id]) {
    return ai_euro_s_9456[nation_id]; /* DOS byte, compared unsigned */
  }
  /* No census this session yet (standalone callers): lane hulls plus 'E'
   * stamps, the census + bump shape. */
  int n = 0;
  for (int i = 0; i < units_slot_end(units); ++i) {
    const ColonizeUnit* u = &units->units[i];
    if (!u->active || u->nation_id != nation_id || u->aboard_ship_id >= 0) {
      continue;
    }
    if (!units_is_sea(units, u->id)) {
      continue;
    }
    const int lane = ai_euro_europe_lane(nation_id, u->x, u->y);
    if (lane == 240 || lane == 244 || u->col1_ai_plan == AI_EURO_PLAN_EUROPE_BOUND) {
      n++;
    }
  }
  return n > 127 ? 127 : n;
}

/*
 * LAB_521d_3fa6 -> FUN_291f_02ea -> FUN_48d3_015e (raw 77636-77728): "set
 * course for Europe". DOS runs an expanding ring (radius 1 .. DS:0x853a) for a
 * tile of terrain class 0x1a (High Seas) whose owner is free or own, and on a
 * hit bumps DS:0x9456[nation], writes the tile into +0x314d/+0x314e and stamps
 * `+0x314b = 0x45` ('E'). On a miss it does nothing.
 *
 * DOS does NOT cross here: 015e only stamps the goal, even when the hull is
 * already on High Seas. The crossing belongs to the shared goto-step mover
 * (FUN_479b_0972 raw 77095-77107) after it reaches the chosen rim tile.
 */
int ai_euro_20e6_3fa6_sail_home(ColonizeTurnContext* ctx, ColonizeUnit* u, int nation_id) {
  if (!ctx || !ctx->map || !ctx->units || !u || !u->active) {
    return 0;
  }
  int hx = 0;
  int hy = 0;
  /* TB-62: DOS re-runs 015e from the hull's new tile every act, and its
   * corner-first ring can flip the goal between two rim tiles whose routes
   * undo each other (pt3 O2: galleons ping-ponged (14,16)<->(20,10) for 170
   * turns). Fix: a hull keeps a High Seas goal it has not reached (the act
   * has already reset orders and plan by now; the goto tile survives). */
  if (!dos_buggy_behavior() && (u->goto_x != u->x || u->goto_y != u->y) &&
      map_coords_inset(ctx->map, u->goto_x, u->goto_y) &&
      map_tile_is_high_seas(ctx->map, u->goto_x, u->goto_y)) {
    hx = u->goto_x;
    hy = u->goto_y;
  } else if (!units_015e_hs_course(ctx->units, ctx->map, u->x, u->y, nation_id, &hx, &hy)) {
    return 0; /* 015e's ring found nothing: DOS leaves the hull alone */
  }
  ai_euro_set_goto(u, UNITS_ORDER_AI_SAIL, hx, hy);
  u->col1_ai_plan = AI_EURO_PLAN_EUROPE_BOUND; /* raw 77712-77727 */
  if (nation_id >= 0 && nation_id < 4) {
    ai_euro_s_9456[nation_id]++; /* raw 77712 `DS:0x9456[nation]++` */
  }
  return 1;
}

/*
 * DOS-LITERAL FUN_521d_20e6 raw 89725-89728 — the dock-demand sail-home arm,
 * the trigger that keeps an AI nation's Europe dock queue moving. It sits in
 * the ship band between the Man-O-War REF guard (raw 89717-89722) and the
 * delivery-colony picker (raw 89729+), and the band falls through to
 * LAB_521d_3fa6 when the whole guard disjunction is false, i.e. when ALL of:
 *
 *   local_a8 == 0      no passengers aboard   (raw 89412-89413)
 *   local_44 <  0      no qualifying hold cargo (raw 89393-89400)
 *   bVar7              the hull-type gate     (raw 88556-88579)
 *   local_6 == 0       order byte is not 't' / 'i' (raw 88418-88422)
 *   DS:0x945a[n] > DS:0x9456[n]
 *
 * — more land units waiting on my Europe dock than hulls already heading home.
 * Cargo-independent, tested on every act rather than on a cadence, which is why
 * an AI nation with nothing to export still collects its emigrants. The port had
 * only the 1-in-32 LAB_521d_457e cadence and the Man-O-War arm, so a nation
 * whose queue was growing had no signal at all (port_bugs.md #954).
 */
int ai_euro_20e6_europe_dock_demand(
  ColonizeTurnContext* ctx, ColonizeUnit* u, int nation_id, int stack_other
) {
  Ai20e6Unit s;
  if (!ai_euro_20e6_ship_band_entry(ctx, u, nation_id, &s)) {
    return 0;
  }
  /* local_a8 = 08bc(ship, 2) - 1, snapshotted at raw 89412-89413 BEFORE the
   * LAB_3558 unload; the caller passes that snapshot, not the live load. */
  if (stack_other != 0) {
    return 0;
  }
  {
    const int holds = units_goods_hold_count(ctx->units, u->id);
    for (int h = 0; h < holds; ++h) {
      const int ct = u->hold_goods_type[h];
      if (units_hold_amount(ctx->units, u->id, h) <= 0 || ct < 0) {
        continue;
      }
      if (ct > 0xc || ct == 8) {
        return 0; /* local_44 >= 0 */
      }
    }
  }
  if (!ai_euro_20e6_457e_type_gate(ctx, u, s.dos_type)) {
    return 0; /* bVar7 */
  }
  /* No 'E' short-cut: DOS re-tests dock > lane every act (raw 89724-89727);
   * the port-invented re-stamp for 'E' hulls is gone (port_bugs.md #1626). */
  const int dock_count = ctx->ai_euro_dock_census_valid[nation_id]
    ? ctx->ai_euro_dock_census[nation_id]
    : ai_euro_europe_dock_land_units(ctx->units, nation_id);
  if (dock_count <= ai_euro_europe_lane_ships(ctx->units, nation_id)) {
    return 0;
  }
  /* MOD_AI_IMPROVEMENTS #1924 (not DOS): fill the holds before the trip. */
  int ex = 0;
  int ey = 0;
  if (ai_euro_export_pickup_dest(ctx, u, nation_id, &ex, &ey)) {
    u->col1_ai_plan = 0x35;
    ai_euro_set_goto(u, AI_EURO_ACT_GOAL, ex, ey);
    return 1;
  }
  if (getenv("AI_20E6_HS_TRACE")) {
    fprintf(stderr, "[3fa6] ship %d n%d (%d,%d) dock %d > lane %d -> sail home\n", u->id,
            nation_id, u->x, u->y, dock_count,
            ai_euro_europe_lane_ships(ctx->units, nation_id));
  }
  return ai_euro_20e6_3fa6_sail_home(ctx, u, nation_id);
}

/*
 * LAB_521d_4d2e and its tail (raw 88982-89040): the 8-direction wander pick,
 * the garrison hold / border park stays, else the '9' one-step commit. Shared
 * by the gate's land arms and the 457e-band Missionary strip, which falls
 * through to it inside the same 20e6 call. Always returns 0.
 */
/* #1925: the nearest own colony on `u`'s continent, not under it, that is short
 * of defenders (its 035e flag, or pop 3+ with no armed unit) and that no other
 * own Soldier or Dragoon is already walking to. ponytail: nearest by tiles. */
static const ColonizeColony* ai_euro_20e6_short_garrison(const ColonizeTurnContext* ctx, const ColonizeUnit* u, int nation) {
  const int cid = map_continent_id_at(ctx->map, u->x, u->y);
  const ColonizeColony* best = NULL;
  int best_d = INT_MAX;
  for (int i = 0; ctx->colonies && i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    const int d = abs(c->x - u->x) > abs(c->y - u->y) ? abs(c->x - u->x) : abs(c->y - u->y);
    if (!c->active || c->nation_id != nation || d == 0 || d >= best_d ||
        map_continent_id_at(ctx->map, c->x, c->y) != cid) {
      continue;
    }
    const int armed = ai_euro_20e6_tile_armed(ctx, nation, c->x, c->y);
    if ((c->ai_flags & COLONIZE_COLONY_AI_SHORT_DEFENDERS) == 0 && (c->population < 3 || armed > 0)) {
      continue;
    }
    bool bound = false;
    for (int j = 0; j < units_slot_end(ctx->units) && !bound; ++j) {
      const ColonizeUnit* o = &ctx->units->units[j];
      const int ot = ai_euro_20e6_dos_type(ctx->units, o);
      bound = o->active && o != u && o->nation_id == nation && (ot == UNITS_KIND_SOLDIER || ot == UNITS_KIND_DRAGOON) &&
              o->col1_ai_plan == 0x39 && o->goto_x == c->x && o->goto_y == c->y && (o->x != c->x || o->y != c->y);
    }
    if (!bound) {
      best = c;
      best_d = d;
    }
  }
  return best;
}

/* MOD_AI_IMPROVEMENTS #1911 (not DOS): an improved nation's Artillery never
 * wanders (an ambush or a field attack costs it dearly). It holds its own
 * colony, waits beside a rival's colony only with war declared or intended on
 * that rival (DOS's 0x46 border park), and otherwise walks to the nearest own
 * colony on its continent. #1925: Soldiers and Dragoons too, away from a war
 * enemy (none within 6 tiles; near one they keep DOS's wander and its attack
 * scan). They walk first to a colony short of defenders, and one standing with
 * another armed unit on a colony leaves for such a colony; in the discard game
 * (1653-1658) half of France's and England's armies wandered or parked beside
 * colonies of nations they were at peace with, while Martinique (pop 6) had no
 * defender and Roanoke fell with England's field army 3-10 tiles off. 1 = handled. */
static int ai_euro_20e6_army_home(
  ColonizeTurnContext* ctx, ColonizeUnit* u, const Ai20e6Unit* s, int saw_foe
) {
  const int t = s->dos_type;
  if ((t != UNITS_KIND_ARTILLERY && t != UNITS_KIND_SOLDIER && t != UNITS_KIND_DRAGOON) ||
      !ai_euro_improved(ctx, s->nation) ||
      (t != UNITS_KIND_ARTILLERY && ai_euro_improved_war_enemy_near(ctx, s->nation, u->x, u->y, 6, true))) {
    return 0;
  }
  const bool on_own = ai_euro_20e6_colony_owner_at(ctx, u->x, u->y) == s->nation;
  const ColonizeColony* sc = NULL;
  if (t != UNITS_KIND_ARTILLERY && (!on_own || ai_euro_20e6_tile_armed(ctx, s->nation, u->x, u->y) > 1)) {
    sc = ai_euro_20e6_short_garrison(ctx, u, s->nation);
  }
  /* #1935: the colony a unit holds or heads for becomes its home (+0x314a),
   * so the 035e homed tally there counts it; DOS binds only unbound units, and
   * redeployed ones kept their old home, which left St. Martin (discard t133,
   * pop 1, 11 armed) flagged SHORT_DEFENDERS for good and drew every spare
   * Soldier and Dragoon on the continent. */
  if (on_own && !sc) {
    ai_euro_20e6_origin_set(u, colonies_id_at(ctx->colonies, u->x, u->y));
    u->col1_ai_plan = 0x47;
    ai_euro_20e6_stay_tail_589e(u);
    return 1;
  }
  for (int d = 0; d < 8 && !on_own && ctx->col1_ok && ctx->col1; ++d) {
    const int owner = ai_euro_20e6_colony_owner_at(ctx, u->x + MAP_DIR8_DX[d], u->y + MAP_DIR8_DY[d]);
    if (owner >= 0 && owner != s->nation &&
        (ai_diplo_read(ctx->col1, s->nation, owner) & (AI_DIPLO_WAR | AI_DIPLO_WAR_INTENT)) != 0 &&
        ai_euro_20e6_border_park_arm(ctx, u, s, saw_foe)) {
      u->col1_ai_plan = 0x46;
      ai_euro_20e6_stay_tail_589e(u);
      return 1;
    }
  }
  int dist = 0;
  const int home = sc ? -1 : ai_euro_20e6_nearest_colony(ctx, u->x, u->y, s->nation, s->cid, &dist);
  const ColonizeColony* hc = sc ? sc : home >= 0 ? colonies_get(ctx->colonies, home) : NULL;
  if (!hc) {
    return 0;
  }
  ai_euro_20e6_origin_set(u, hc->id);
  u->col1_ai_plan = 0x39;
  ai_euro_set_goto(u, UNITS_ORDER_AI_MOVE, hc->x, hc->y);
  return 1;
}

static int ai_euro_20e6_4d2e_tail(
  ColonizeTurnContext* ctx, ColonizeUnit* u, Ai20e6Unit* s, int force_wander
) {
  int wander_attack = 0; /* local_ce */
  int wander_saw_foe = 0; /* local_ea */
  const int dir = ai_euro_20e6_wander_step(ctx, u, s, &wander_attack, &wander_saw_foe);
  /*
   * LAB_4d2e tail, raw 88983-89031: with `local_ce == 0` (the pick is not
   * an attack) DOS runs the 0x42 / 0x65 / 0x46 park arms before the 0x39
   * fallthrough, and each of them reaches LAB_5899, which forces
   * `local_76 = 8` — the scored direction is dropped and the unit stays.
   * The 0x42 / 0x65 goal-tile parks (raw 88989-89009) are
   * ai_euro_20e6_park_arms_4d2e, the 0x46 border park is
   * ai_euro_20e6_border_park_arm; both run below. `local_8e` (raw 88612)
   * is the surplus-garrison entry, handled first.
   */
  /*
   * raw 88982-88984, the first test of the LAB_4d2e tail after
   * `local_ce == 0`: `if (local_8e != 0) { select(local_62);
   * goto LAB_521d_5888; }` — a surplus garrison unit (the raw 88612 entry)
   * that scored no attack this scan falls back into the garrison hold,
   * i.e. colony.labor_shortage--, order_code = 0x47, stay. It also
   * suppresses the 0x46 park arm below (raw 88985 reads local_8e == 0).
   */
  /*
   * port_bugs.md #968 REFUTED 2026-09-28: DOS decrements +0x8e on the colony in
   * the global DS:0x8542, which on this path is `local_62` = the nearest
   * own-nation colony to the acting unit's own tile (bound at raw 88429,
   * re-asserted at raw 88588 on the only path into LAB_521d_5888). The
   * tile lookup below is equivalent here because `force_wander` is set
   * only inside the `local_2e == 0` own-colony block above (distance 0 =>
   * the nearest own colony IS the colony on the tile) and every arm
   * between that block and this tail is gated on `!force_wander`, so the
   * unit cannot have moved. The >0 test is the same dead clamp as #967.
   */
  if (!wander_attack && force_wander) {
    const int hcid = ctx->colonies ? colonies_id_at(ctx->colonies, u->x, u->y) : -1;
    ColonizeColony* hc = hcid >= 0 ? colonies_get_mut(ctx->colonies, hcid) : NULL;
    if (hc && hc->labor_shortage > 0) {
      hc->labor_shortage--;
    }
    u->col1_ai_plan = 0x47; /* +0x314b */
    ai_euro_20e6_stay_tail_589e(u); /* LAB_5899 local_76 = 8 -> LAB_589e */
    return 0;
  }
  if (!wander_attack && !force_wander && ai_euro_20e6_army_home(ctx, u, s, wander_saw_foe)) {
    return 0;
  }
  if (!wander_attack && !force_wander && ai_euro_20e6_park_arms_4d2e(ctx, u, s)) {
    return 0;
  }
  if (!wander_attack && !force_wander &&
      ai_euro_20e6_border_park_arm(ctx, u, s, wander_saw_foe)) {
    u->col1_ai_plan = 0x46; /* +0x314b */
    ai_euro_20e6_stay_tail_589e(u); /* LAB_5899 local_76 = 8 -> LAB_589e */
    return 0; /* stay put next to the foreign border colony */
  }
  u->col1_ai_plan = 0x39; /* '9' — raw 89040 fallthrough */
  u->last_dir = dir; /* unit+0x314f, 8 = stay */
  if (dir == 8) {
    ai_euro_20e6_stay_tail_589e(u); /* LAB_589e: +0x314c = 5 (6 when admitted) */
    return 0;
  }
  const int nx = u->x + MAP_DIR8_DX[dir];
  const int ny = u->y + MAP_DIR8_DY[dir];
  if (!map_coords_inset(ctx->map, nx, ny)) {
    return 0;
  }
  ai_euro_set_goto(u, UNITS_ORDER_AI_MOVE, nx, ny);
  return 0;
}

/*
 * Treasure Train band fall-through: the treasure arms (raw 89997-90040)
 * declined, so the unit runs on through raw 90044-90206, which take nothing
 * for type 0x0a (not a Missionary, no explorer flag, @UNIT attack 0, not a
 * Pioneer), to the pre-LAB_4d2e gate: LAB_4d2e wander, or LAB_5a78 with the
 * course kept for FUN_521d_5b66's walk. Off land or tasked ('t' / 'i',
 * local_6, raw 89931) the band never ran and 20e6 is already at LAB_5a78.
 * The Wagon arm never falls through (park, destroy or a bound course), and
 * the Missionary's runs inside ai_euro_20e6_missionary_arm on its pre-strip
 * locals.
 */
void ai_euro_20e6_treasure_fallthrough(ColonizeTurnContext* ctx, ColonizeUnit* u, int nation_id) {
  Ai20e6Unit s;
  ai_euro_20e6_prologue(ctx, u, nation_id, &s);
  if (s.dos_type != UNITS_KIND_TREASURE || s.cid < 0 || s.order_code == 't' ||
      s.order_code == 'i' || u->aboard_ship_id >= 0 || ai_euro_in_europe(u->x, u->y)) {
    return;
  }
  ai_euro_20e6_explorer_flag(ctx, u, &s); /* local_6a: 0 for a Treasure Train */
  if (ai_euro_20e6_pre_4d2e_gate(ctx, u, nation_id)) {
    (void)ai_euro_20e6_4d2e_tail(ctx, u, &s, 0);
  }
}

/*
 * LAB_521d_589e, the shared FUN_521d_20e6 exit tail, `local_76 == 8` arm
 * (DOS-LITERAL FUN_521d_20e6 raw 90378-90386):
 *   unit+0x314f = local_76;                       // facing, 8 = stay
 *   if (local_76 == 8) {
 *     if (+0x314c != 5 && +0x314c != 6) +0x314c = 5;
 *     if (+0x3148 & 2) +0x314c = 6;
 *   }
 * Every "the unit stays this beat" exit of 20e6 funnels through here (the
 * LAB_5899 garrison/park jumps included), so a stay always lands the unit in
 * the act_state 5/6 fortify family. DOS never touches +0x314d/e (the goto
 * tile) on this arm — a stale course is simply no longer dispatched, because
 * FUN_521d_5b66 only walks a goal at act_state 0x0b (raw 90552).
 * (port_bugs.md #554.)
 */
void ai_euro_20e6_stay_tail_589e(ColonizeUnit* u) {
  if (!u) {
    return;
  }
  u->last_dir = 8; /* +0x314f = local_76 = 8 */
  if (u->orders != UNITS_ORDER_FORTIFY && u->orders != UNITS_ORDER_FORTIFIED) {
    u->orders = UNITS_ORDER_FORTIFY; /* +0x314c = 5 */
  }
  if (u->col1_flags15 & AI_EURO_F3148_ROAM) {
    u->orders = UNITS_ORDER_FORTIFIED; /* +0x314c = 6 */
  }
}

/* MOD_AI_IMPROVEMENTS (not DOS): at war, the lone Soldier of a colony with no
 * enemy unit or colony within 6 tiles walks to the nearest own colony on its
 * continent that has an enemy armed unit or colony within 4 tiles (a Dragoon's
 * move) and no armed unit of its own, unless an own unit is already bound there. DOS keeps every lone
 * garrison where it stands: Spain's five Soldiers held quiet western colonies
 * while Veracruz, Trinidad, Havana and San Juan stood empty beside the French
 * (discard game t300-t354). ponytail: nearest by tiles, not by path. 1 = course set. */
static int ai_euro_20e6_war_redeploy(ColonizeTurnContext* ctx, ColonizeUnit* u, int dtype, const ColonizeColony* here) {
  if (dtype != UNITS_KIND_SOLDIER || !ai_euro_improved(ctx, u->nation_id) || !ctx->colonies ||
      ai_euro_20e6_tile_armed(ctx, u->nation_id, here->x, here->y) > 1 ||
      ai_euro_improved_war_enemy_near(ctx, u->nation_id, here->x, here->y, 6, true)) {
    return 0;
  }
  const int cid = map_continent_id_at(ctx->map, here->x, here->y);
  const ColonizeColony* best = NULL;
  int best_d = INT_MAX;
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    const int d = abs(c->x - here->x) > abs(c->y - here->y) ? abs(c->x - here->x) : abs(c->y - here->y);
    if (!c->active || c == here || c->nation_id != u->nation_id || d >= best_d ||
        map_continent_id_at(ctx->map, c->x, c->y) != cid ||
        ai_euro_20e6_tile_armed(ctx, u->nation_id, c->x, c->y) > 0 ||
        !ai_euro_improved_war_enemy_near(ctx, u->nation_id, c->x, c->y, 4, true)) {
      continue;
    }
    bool bound = false;
    for (int j = 0; j < units_slot_end(ctx->units) && !bound; ++j) {
      const ColonizeUnit* o = &ctx->units->units[j];
      bound = o->active && o != u && o->nation_id == u->nation_id && o->col1_ai_plan == AI_EURO_REDEPLOY_PLAN &&
              o->goto_x == c->x && o->goto_y == c->y;
    }
    if (!bound) {
      best = c;
      best_d = d;
    }
  }
  if (!best) {
    return 0;
  }
  u->col1_ai_plan = AI_EURO_REDEPLOY_PLAN;
  ai_euro_set_goto(u, AI_EURO_ACT_GOAL, best->x, best->y);
  return 1;
}

/* The redeploy course holds while its colony is still own and empty. */
bool ai_euro_redeploy_keeps_course(const ColonizeTurnContext* ctx, const ColonizeUnit* u) {
  if (u->col1_ai_plan != AI_EURO_REDEPLOY_PLAN || u->orders != AI_EURO_ACT_GOAL ||
      !ai_euro_improved(ctx, u->nation_id) || (u->x == u->goto_x && u->y == u->goto_y)) {
    return false;
  }
  return ai_euro_20e6_colony_owner_at(ctx, u->goto_x, u->goto_y) == u->nation_id &&
         ai_euro_20e6_tile_armed(ctx, u->nation_id, u->goto_x, u->goto_y) == 0;
}

int ai_euro_move_scoring_gate(ColonizeTurnContext* ctx, ColonizeUnit* u, int nation_id) {
  /*
   * Ships: never retarget here — landfall/sail courses are owned by case 0x0b.
   * (Sticky clear or arrival wipe must not become a distant FOUND yank.)
   */
  if (units_is_sea(ctx->units, u->id)) {
    return 0;
  }
  /*
   * DOS-LITERAL FUN_521d_20e6 entry bail, raw 88404-88406 (port_bugs.md #734):
   *   if (act_state != 0 && act_state != 5 && act_state != 6 && act_state < 10)
   *     goto LAB_521d_5a78;
   * i.e. a unit holding any other order (sentry, goto, build colony, plow,
   * road ...) is left alone; only the LAB_5a78 tail runs, which the caller
   * applies after this returns. 20e6 returns 0 there (raw 90445); this
   * port's 0 means "nothing decided here", the same thing.
   */
  if (u->orders != 0 && u->orders != 5 && u->orders != 6 && u->orders < 10) {
    return 0;
  }
  /* raw 88410-88414: FUN_281f_0302 off-inset tile -> '@', LAB_5a78
   * (port_bugs.md #1628, same bail as ai_euro_act_land's). */
  if (!map_coords_inset(ctx->map, u->x, u->y)) {
    u->col1_ai_plan = 0x40;
    return 0;
  }
  /* MOD_AI_IMPROVEMENTS wartime redeploy: walk on (5b66 drives the course);
   * on arrival hold the colony as an admitted garrison ('A'). */
  if (u->col1_ai_plan == AI_EURO_REDEPLOY_PLAN) {
    if (ai_euro_redeploy_keeps_course(ctx, u)) {
      return 0;
    }
    u->col1_ai_plan = ai_euro_20e6_colony_owner_at(ctx, u->x, u->y) == nation_id ? 'A' : 0x3f;
  }
  /*
   * (port_bugs.md #521 lead b, 2026-09-18b) The at-war "defer course to act-level
   * hunt" early return that stood here — idle Soldier/Dragoon/Scout/Artillery
   * of a nation at war with any peer left the gate before any 20e6 arm ran —
   * had no DOS counterpart and was the reason the LAB_521d_4d2e attack term
   * could never fire on land. FUN_521d_20e6 has exactly two act-state gates,
   * both ported below: the entry bail (raw 88404-88406, `act_state ∉ {0,5,6}
   * && act_state < 10 → tail`) and the pre-4d2e gate (raw 90210-90219).
   * Neither looks at war state. Removed; the adjacent fight is now picked by
   * ai_euro_20e6_wander_step's attack term, as in DOS.
   */
  /*
   * FUN_521d_20e6 own-colony garrison arm, raw 88584-88612 (port_bugs.md #522).
   * This replaces three uncited early returns that used to stand here —
   * "passive colony Artillery", "military name on own colony" and "colony
   * wants construction labor" — siblings of the at-war bail deleted
   * 2026-09-18b. They parked every armed unit that stood on one of its own
   * colonies, so the whole land-arms branch below (and with it the LAB_4d2e
   * attack term) was unreachable for exactly the units that fight.
   *
   * DOS, verbatim, for a non-wagon/non-ship type (local_34 == 0):
   *   if (attack[type] < 2 || type == 4 || type == 8 || local_2e != 0 ||
   *       (colony(local_62).labor_shortage < 1 && order_code != 'A'))
   *      goto LAB_521d_277a;                       // normal arm chain
   *   armed = # units in this tile's chain with attack[type] > 1,
   *           type ∉ [0xd,0x12], type != 4, type != 8
   *   if (order_code == 'A')  goto LAB_521d_5899;  // stay
   *   if (armed < 2) { colony.labor_shortage--; order_code = 0x47;
   *                    goto LAB_521d_5899; }       // stay, garrison
   *   local_8e = 1; goto LAB_521d_4d2e;            // surplus: free-score
   * local_2e is the distance to the nearest own colony (DS:0x8db8 after the
   * uStack_62 search), so `local_2e == 0` is "standing on an own colony";
   * colony +0x8e is labor_shortage. Types 4 (Dragoons) and 8 (Cavalry) never
   * garrison and are not counted. LAB_5899 forces local_76 = 8, i.e. the unit
   * stays. The surplus branch is the DOS route by which a stack of two or
   * more armed units on an own colony marches back out and free-scores its
   * eight neighbours — the assault engine the port was missing.
   */
  /* Prologue + iStack_6a explorer flag (raw ~88440-88560) run BEFORE the
   * own-colony garrison block below (raw 88584): the flag's side effect, the
   * -0x5ec4 per-continent explorer count, also counts a garrisoned Soldier
   * that then stays. DOSBox 1597: two Spanish garrison Soldiers at (45,52)
   * filled the cap, so the second Dragoon there wandered instead of taking
   * its peer's ring goal. Computed ONCE per 20e6 call: the counter side
   * effect must not run twice. */
  Ai20e6Unit s;
  ai_euro_20e6_prologue(ctx, u, nation_id, &s);
  ai_euro_20e6_explorer_flag(ctx, u, &s);
  int force_wander = 0; /* local_8e */
  {
    const int dtype = ai_euro_20e6_dos_type(ctx->units, u);
    const int not_hauler = dtype < 0xd || dtype > 0x12; /* local_34 == 0 */
    const int cid = ctx->colonies ? colonies_id_at(ctx->colonies, u->x, u->y) : -1;
    ColonizeColony* oc = cid >= 0 ? colonies_get_mut(ctx->colonies, cid) : NULL;
    const int on_own_colony = oc && oc->active && oc->nation_id == nation_id; /* local_2e == 0 */
    const int admitted = u->col1_ai_plan == 'A'; /* +0x314b == 'A' */
    if (on_own_colony && ai_euro_20e6_war_redeploy(ctx, u, dtype, oc)) {
      return 0;
    }
    if (not_hauler && on_own_colony && ai_euro_20e6_type_combat(dtype) > 1 && dtype != 4 &&
        dtype != 8 && (oc->labor_shortage >= 1 || admitted)) {
      /* raw 88594-88600: the tile-chain armed count. */
      int armed = 0;
      for (int si = 0; si < units_slot_end(ctx->units); ++si) {
        const ColonizeUnit* su = &ctx->units->units[si];
        if (!su->active || su->x != u->x || su->y != u->y) {
          continue;
        }
        const int st = ai_euro_20e6_dos_type(ctx->units, su);
        if (ai_euro_20e6_type_combat(st) > 1 && (st < 0xd || st > 0x12) && st != 4 && st != 8) {
          armed++;
        }
      }
      /* MOD_AI_IMPROVEMENTS (not DOS): a surplus Artillery with a war enemy
       * on a neighbour tile scores its sally (ai_euro_20e6_attack_term)
       * instead of the admitted stay; no attack picked holds it as below. */
      const bool sally = armed >= 2 && dtype == UNITS_KIND_ARTILLERY && ai_euro_improved(ctx, nation_id) &&
                         ai_euro_improved_war_enemy_near(ctx, nation_id, u->x, u->y, 1, false);
      if (admitted && !sally) {
        ai_euro_20e6_stay_tail_589e(u); /* LAB_5899 local_76 = 8 -> LAB_589e */
        return 0;
      }
      if (armed < 2) {
        /* port_bugs.md #967 REFUTED 2026-09-28: DOS decrements +0x8e unconditionally
         * (signed char, raw 88607), but this arm is only entered with
         * `labor_shortage >= 1` (the gate above; the `admitted` disjunct
         * returns at the LAB_5899 stay before here), so the >0 test can never
         * fire and the counter cannot underflow. Kept as an assertion of that
         * invariant — the field is uint8_t, where an unclamped decrement would
         * wrap to 0xff and read as a huge shortage at every unsigned consumer,
         * which is not DOS either (DOS's own readers compare signed: see the
         * `labor_shortage < 1` transcription above). */
        if (oc->labor_shortage > 0) {
          oc->labor_shortage--;
        }
        u->col1_ai_plan = 0x47;
        ai_euro_20e6_stay_tail_589e(u); /* LAB_5899 local_76 = 8 -> LAB_589e */
        return 0;
      }
      force_wander = 1; /* local_8e = 1, straight to LAB_521d_4d2e */
    }
  }
  int gx = u->x;
  int gy = u->y;
  int fx = 0;
  int fy = 0;
  int is_roam = 0;
  /*
   * FUN_521d_20e6 pre-LAB_4d2e gate, raw 90210-90219 — the last thing the arm
   * chain does before the 8-direction scorer:
   *   if (act_state != 0 && act_state != 10 && act_state != 5 &&
   *       act_state != 6 &&
   *       (act_state != 0x0b || +0x314d != x || +0x314e != y)) {
   *     if (FUN_281f_0984(x, y, continent) == 0) goto LAB_521d_5a78;
   *   }
   *   goto LAB_521d_4d2e;
   * i.e. a courseless unit (0/5/6), one flagged "a foreigner stands on one of
   * my eight neighbours" (10, FUN_521d_0a60 raw 87567) and a goal-bound unit
   * already standing on its goal tile ALWAYS free-score their neighbours; a
   * goal-bound unit whose goal lies elsewhere free-scores only when
   * FUN_281f_0984 (→ FUN_1427_09dc) finds a foreign unit or colony adjacent,
   * and otherwise leaves 20e6 for FUN_521d_5b66 to walk the goal.
   *
   * The port used to skip this test entirely and course every land unit at
   * the nearest FOUND goal, which is why the land arms below were never
   * entered in any golden (port_bugs.md #522: 284 of 460 gate calls).
   *
   * 2026-09-18 (port_bugs.md #525/#526): the test is now the DOS one, read off the
   * unit's real +0x314c/+0x314d/e (`u->orders` / `u->goto_x` / `u->goto_y`,
   * see the field map at the head of the 0a60 section) instead of the
   * `ai_euro_has_useful_goto` stand-in the retired 0a60 shadow forced. Every
   * course in this port already goes through `ai_euro_set_goto`, so the real
   * bytes are stamped everywhere — including by 0a60's goal-consumption tail,
   * which used to write only the mirror.
   */
  /*
   * `act_state ∈ {0, 10, 5, 6}`, and `0x0b standing on +0x314d/e`, all read
   * here as "no live course" — which is exactly `ai_euro_has_useful_goto`
   * now that every course, 0a60's goal commit included, stamps the real
   * +0x314c/+0x314d/e. Divergence, deliberate and one-way: DOS also sends
   * act_state 1/2/3 to the tail, but its 1 means "aboard ship / off-map"
   * (state this port keeps in `aboard_ship_id`) while the port's orders 1 is
   * SENTRY, a parked ON-MAP unit that must still free-score.
   */
  {
    /*
     * FUN_521d_20e6 land arms, in DOS order: SCOUT/PATROL (LAB_277a) →
     * explorer ring scan (LAB_2912, explorers only) → 8-direction wander
     * scorer (LAB_4d2e) committing one adjacent tile as a one-shot goto
     * (epilogue LAB_589e: unit+0x314c=0xc, +0x314d/e = next tile) or
     * staying (dir 8 → +0x314c=5, re-evaluate next call).
     */
    /*
     * raw 88612 `goto LAB_521d_4d2e`: the own-colony surplus branch enters the
     * scorer directly, skipping LAB_277a and every arm hanging off it.
     */
    if (!force_wander && ai_euro_spy_dispatch_arm(ctx, u, &s)) {
      return 0; /* mods.scout_spying: Scout course set at a human colony */
    }
    if (!force_wander && ai_euro_20e6_patrol_arm(ctx, u, &s)) {
      return 0;
    }
    /*
     * LAB_521d_2912 entry, raw 89078-89082 (asm viceroy_overlays.asm:135003-
     * 135020, byte-checked): the explore-goal read `0116(nation, x, y, 6)`
     * then, for explorers only, `001c(nation, 6, x, y, radius = 0)` — the
     * unit clears the *secondary* explore goal standing on the tile it has
     * just reached. The read lives inside the ring scan below (it is only
     * consumed there); this is the write half.
     *
     * Faithful but inert, in DOS as here: nothing ever puts code 6 into the
     * secondary table (the sole `0214` code-6 writer is unreachable — see
     * ai_euro_land_explore_scan_target's tail), so the scan finds no match.
     * Kept because it is a real, reachable DOS call at this exact position.
     */
    if (s.explorer) {
      ai_goals_invalidate_nearby_secondary(nation_id, AI_GOAL_EXPLORE, u->x, u->y, 0);
    }
    /* DOS order: LAB_277a fall-through → 0x4c village arms → 2912 ring →
     * colonist labor loop (raw runs it inside the ring do-loop; same effect
     * here since the ring only fires for explorers). A consumed unit (village
     * entry, colony join, Pioneer convert) aborts the act — it may no longer
     * exist; a labor walk (goto set) lets the act loop move it this turn. */
    {
      const int vr = force_wander ? 0 : ai_euro_20e6_village_arm(ctx, u, &s);
      if (vr == 2) {
        return 0; /* LAB_589e step committed: the walk enters the village */
      }
      if (vr) {
        return 1;
      }
    }
    /* MOD_AI_IMPROVEMENTS #1891 (not DOS): a Scout walks to the nearest
     * village it has not spoken to, or rumour; DOS only takes the village
     * the explorer ring happens to pass next to; its last target stays while
     * it still is one. With nothing seen left, it walks to the nearest land
     * it has not seen (#1892). A target the pathfinder has no step for is
     * passed over (its 0f74 flood fails on some land the walk reaches: si7
     * campaign7, three Scouts 50 turns at (41,57) and (50,53)); with
     * nothing it can reach, the labor arm takes it. */
    if (!force_wander && s.dos_type == UNITS_KIND_SCOUT && ai_euro_improved(ctx, nation_id)) {
      int skip[4];
      int skip_n = 0;
      /* A Scout walking in to join (its goto an own colony) takes no unseen
       * land again: the pathfinder that failed it can succeed from a tile
       * nearer the colony, and it would walk back and forth. */
      const ColonizeColony* gc = colonies_get(ctx->colonies, colonies_id_at(ctx->colonies, u->goto_x, u->goto_y));
      const bool joining = gc && gc->nation_id == nation_id && (u->x != gc->x || u->y != gc->y);
      for (;;) {
        int tx = 0;
        int ty = 0;
        int fx = -1;
        int fy = -1;
        const bool hit =
          ai_euro_scout_target(ctx, nation_id, u->x, u->y, u->goto_x, u->goto_y, skip, skip_n, &tx, &ty,
                               joining ? NULL : &fx, &fy);
        if (!hit && fx < 0) {
          break;
        }
        if (!hit) {
          tx = fx; /* #1892: nothing seen left to visit: the nearest unseen land */
          ty = fy;
        }
        if (ai_euro_scout_path_probe(ctx, u, tx, ty)) {
          u->col1_ai_plan = 0x4c;
          ai_euro_set_goto(u, AI_EURO_ACT_GOAL, tx, ty);
          return 0;
        }
        if (skip_n == 4) {
          break;
        }
        skip[skip_n++] = ty * ctx->map->width + tx;
      }
      s.scout_spare = 1;
    }
    {
      const int lr = force_wander ? 0 : ai_euro_20e6_labor_arm(ctx, u, &s);
      if (lr == 2) {
        return 1;
      }
      if (lr == 1) {
        return 0;
      }
    }
    /*
     * Raw 1600-1611 hop countdown, DOS shape: +0x3155 != 0 → decrement and
     * SKIP the ring scan (the flow drops straight to the LAB_4b2c hop arm,
     * which re-commits the latched slot's target); +0x3155 == 0 → reset the
     * slot latch (+0x3156 = 0xff), run the ring scan, and only a failed scan
     * reaches the hop pick with a fresh roll.
     */
    int hop_scan = 1;
    if (!force_wander && s.explorer) {
      uint8_t* sc = ai_euro_20e6_hold_scratch(u);
      if (sc[1] != 0) {
        sc[1]--;
        hop_scan = 0; /* md:1611 then md:1617 `goto LAB_304c`: hop below */
      } else {
        sc[2] = 0xff; /* raw 1602 */
      }
    }
    const int scan_r = (!force_wander && s.explorer && hop_scan)
                         ? ai_euro_land_explore_scan_target(ctx, u, nation_id, &s, s.explorer, &fx, &fy)
                         : 0;
    if (scan_r == 2) {
      /*
       * DOS-LITERAL FUN_521d_20e6 raw 89274 (port_bugs.md #683): standing on the
       * best site → `+0x314c = 7; goto LAB_521d_5a78`. 20e6 returns 0 here
       * (raw 90445), so FUN_521d_5b66 falls straight through to its own switch
       * and dispatches case 7 (build colony) in the same call — that is the
       * consumer wired at the end of the move-scoring gate in ai_euro_unit_act.
       */
      u->orders = UNITS_ORDER_BUILD_COLONY;
      return 0;
    }
    if (scan_r) {
      gx = fx;
      gy = fy;
      is_roam = 1; /* unit+0x314c==5 idle-roam (explore ring) */
    } else {
      /* DOS order after a failed (or countdown-skipped) ring scan, md:2409-
       * 2490: home walk 'N' (the md:2409 test's else arm, md:2987-2991), else
       * the explorer hop (md:2416-2458), else the surplus recall (md:2468-
       * 2490, raw 90149 / dup 85313-85337), then the Pioneer 'R' gate. */
      /*
       * OVL14 0x4a0f-0x4a4e (raw 90095-90097), after the Missionary arm and
       * before the explorer block: a Scout or Pioneer on a stance-0 continent
       * whose nearest own colony (uStack_62) is on this continent walks home,
       * plan 'N' (MOV DX,0x4e; JMP 27f5). Standing in it, the LAB_5a78 tail
       * exhausts it (independence-seed-100 000001: two new Spanish Scouts stay
       * in Havana with plan 'N', order 0).
       */
      if (!force_wander && (s.dos_type == UNITS_KIND_SCOUT || s.dos_type == UNITS_KIND_PIONEER) &&
          s.stance == 0 && s.home_cid == s.cid && s.home_colony >= 0) {
        const ColonizeColony* home = colonies_get(ctx->colonies, s.home_colony);
        if (home && home->active) {
          u->col1_ai_plan = 0x4e; /* 'N' */
          ai_euro_set_goto(u, AI_EURO_ACT_GOAL, home->x, home->y);
          return 0;
        }
      }
      /* MOD_AI_IMPROVEMENTS #1880 (not DOS): a Colonist with no site and no
       * colony wanting it on this land mass waits in the nearest own colony
       * for a ship to take it where colonists are wanted (the berth mark in
       * ai_euro_20e6_ship_berth_arrival), instead of wandering for good. */
      if (!force_wander && s.dos_type == UNITS_KIND_COLONIST && u->profession != UNITS_JOB_CONVERT &&
          s.home_colony >= 0 && s.home_cid == s.cid && ai_euro_colonist_ferry_wanted(ctx, nation_id, s.cid)) {
        const ColonizeColony* home = colonies_get(ctx->colonies, s.home_colony);
        if (home && home->active) {
          u->col1_ai_plan = 0x4e; /* 'N' */
          ai_euro_set_goto(u, AI_EURO_ACT_GOAL, home->x, home->y);
          return 0;
        }
      }
      if (!force_wander && s.explorer && ai_euro_20e6_ring_hop(ctx, u, &s)) {
        return 0; /* md:2416-2458: hop 4 tiles out (latched slot on a countdown) */
      }
      if (!force_wander && ai_euro_20e6_surplus_recall_arm(ctx, u, &s)) {
        return 0;
      }
      /* Raw 90183-90206 (the Pioneer 'R' gate) sits right here in DOS, after
       * the LAB_277a patrol arm and the ring scan, immediately ahead of the
       * pre-LAB_4d2e gate (america resync 84->85: a Pioneer standing on its
       * bound Roanoke took 'R' where DOS's earlier patrol arm says 'V'). */
  /*
   * DOS-LITERAL FUN_521d_20e6 raw 90183-90206 (dup raw 85345-85368, overlay
   * body viceroy_overlays.c:80720-80761) — the ONLY AI pioneer order DOS
   * writes. It sits immediately ahead of the pre-LAB_4d2e gate below:
   *
   *   if (unit[+0x3146] == 2 && local_6a == 0) {          // Pioneers, not an
   *     local_a = 1;                                      //   explorer pick
   *     if (-1 < village_idx) {                           // raw 90186
   *       FUN_281f_0a4c(village_idx);                     //   bind DS:0x8d52
   *       local_7c = FUN_281f_0a56(DS:0x8d52);            //   tech-tier radius
   *       if (village_dist <= local_7c && alarm_q < 3) local_a = 0;
   *     }
   *     if (-1 < colony_idx) {                            // raw 90193
   *       FUN_281f_09e6(colony_idx);
   *       if (colony[+0x1a] != nation && colony_dist < 3) local_a = 0;
   *     }
   *     if (local_a) { unit[+0x314c] = 9; unit[+0x314b] = 0x52;
   *                    goto LAB_521d_5a78; }
   *   }
   *
   * No tile-quality test, no colony ring, no tools test, no plow-before-road
   * rule — those were the invented planner (port_bugs.md #610).
   *
   * Who ticks an order-9 AI unit afterwards? FUN_521d_5b66's switch: `case 9:
   * FUN_291f_0216` (= FUN_479b_0526) runs after every 20e6 return 0, the road
   * arm's included, and on later turns too (20e6's entry gate sends act_state
   * 9 straight to LAB_5a78, raw 89327). The old "nobody, it is a park" reading
   * missed that dispatch (ported in ai_euro_unit_act).
   */
  if (!force_wander && s.dos_type == 2 && s.explorer == 0) {
    {
      {
      int allow = 1; /* local_a */
      if (s.village_idx >= 0 && ctx->col1_ok && ctx->col1 && ctx->col1->tribe &&
          s.village_idx < (int)ctx->col1->head.tribe_count) {
        const ColonizeCol1Tribe* vt = &ctx->col1->tribe[s.village_idx];
        const int ind = (int)vt->nation_id - 4;
        if (ind >= 0 && ind < (int)COLONIZE_COL1_INDIAN_COUNT) {
          /* FUN_281f_0a56 -> FUN_15dc_006a: tech 0/1 -> 1, 2 -> 2, else 3. */
          const unsigned tech = (unsigned)ctx->col1->indian[ind].tech;
          const int radius = (tech <= 1u) ? 1 : (tech == 2u ? 2 : 3);
          const int alarm = (nation_id >= 0 && nation_id < 4)
                              ? (int)ctx->col1->indian[ind].alarm_by_player[nation_id]
                              : 0;
          /* FUN_281f_0a60 -> FUN_15dc_00a2 quartile: <25 0, <50 1, <75 2, else 3. */
          if (s.village_dist <= radius && ai_relation_quartile(alarm) < 3) {
            allow = 0;
          }
        }
      }
      {
        int any_dist = 0;
        const int any_id = ai_euro_20e6_nearest_colony(ctx, u->x, u->y, -1, -1, &any_dist);
        if (any_id >= 0) {
          const ColonizeColony* ac = colonies_get(ctx->colonies, any_id);
          if (ac && ac->nation_id != nation_id && any_dist < 3) {
            allow = 0;
          }
        }
      }
      if (allow) {
        u->orders = UNITS_ORDER_BUILD_ROAD; /* +0x314c = 9 */
        u->col1_ai_plan = 0x52;             /* +0x314b = 'R' */
        /* `goto LAB_521d_5a78` (a no-op for 9), then 20e6 returns 0 and
         * FUN_521d_5b66 dispatches `case 9` (FUN_479b_0526), wired in
         * ai_euro_unit_act after the 5a78 tail. 1 keeps the goal ladder off
         * the order. */
        return 1;
      }
      }
    }
  }
      /* The pre-LAB_4d2e act-state gate (raw 90210-90219) sits at the END of
       * the arm chain: DOSBox 1596, a French Dragoon on its 0x0c step tile
       * still ran the ring scan (+0x3154++) and the hop roll before 0984
       * sent it out through LAB_5a78. */
      if (force_wander || ai_euro_20e6_pre_4d2e_gate(ctx, u, nation_id)) {
        return ai_euro_20e6_4d2e_tail(ctx, u, &s, force_wander);
      }
      /*
       * `goto LAB_521d_5a78` — 20e6 sets NO course here. DOS leaves the unit
       * bound to the goal already stored in +0x314d/e and FUN_521d_5b66's
       * switch (case 0x0b / 0x0c → FUN_479b_0972) walks one pathfinder step
       * toward it, keeping the binding until the unit stands on the tile, so
       * the only thing to do is re-bind the unit's OWN goal.
       *
       * A `ai_goals_best_found_tile_near` re-derive stood here until
       * 2026-09-18 (port_bugs.md #526) and re-aimed every already-bound land unit
       * at the nearest top-priority FOUND tile on every act, so no unit ever
       * finished a walk. It has no DOS counterpart at all: FOUND (code 1) is a
       * ship-only capability bit (port_bugs.md #511) and the only writer of a unit's
       * goal is FUN_521d_0a60's consumption tail.
       */
      gx = u->goto_x;
      gy = u->goto_y;
      if (gx < 0 || gy < 0 || gx >= UNITS_GOTO_NONE || gy >= UNITS_GOTO_NONE ||
          !map_coords_inset(ctx->map, gx, gy)) {
        return 0; /* stale/absent target: nothing to walk, LAB_5a78 tail only */
      }
    }
  }
  /* LAB_2e3a -> 27f5 -> FUN_521d_20c6: bind, then let 5b66 walk. */
  if (is_roam) {
    u->col1_ai_plan = 0x32; /* 2e40: MOV DX,0032 before calling 20c6 */
    ai_euro_set_goto(u, AI_EURO_ACT_GOAL, gx, gy);
    return 0;
  }
  /* The re-bind keeps the act state: a 0x0c unit on its step tile stays
   * 0x0c, and 5b66's 479b walk clears it to 0 (DOSBox independence-seed-100
   * START_SAVE: French Dragoon 54 re-acts with order 0 and wanders on). */
  ai_euro_set_goto(u, u->orders, gx, gy);
  return 0;
}

/*
 * A hull's LAB_4d2e attack pick (ai_euro_20e6_ship_dos). Land units attack by
 * stepping through FUN_479b_0972 -> FUN_465b_0000; the land branch and the
 * colony-capture tail that stood here served only the deleted port-only
 * deferred-band walker (2026-10-26).
 */
void ai_euro_try_attack(ColonizeTurnContext* ctx, ColonizeUnit* u, int tx, int ty) {
  if (!ctx || !ctx->units || !u || !units_is_sea(ctx->units, u->id)) {
    return;
  }
  /* @UNIT attack 0: an unarmed hull cannot attack. */
  {
    const ColonizeUnitType* t = units_type(ctx->units, u->type_index);
    if (t && t->attack <= 0) {
      return;
    }
  }
  const int foe = units_best_defender_at(
    ctx->units, ctx->col1_ok ? ctx->col1 : NULL, tx, ty, u->id, u->id
  );
  if (foe < 0) {
    return;
  }
  const ColonizeUnit* f = units_get_const(ctx->units, foe);
  if (!f || f->nation_id == u->nation_id) {
    return;
  }
  if (ctx->col1_ok && ctx->col1 && f->nation_id >= 0 && f->nation_id < 4 &&
      !units_privateer_attack(ctx->units, u->id, units_tile_head_id_at(ctx->units, tx, ty))) {
    /* 465b skips the whole treaty/declare band when either side is a
     * Privateer (units_privateer_attack) — the attack still happens, it just
     * opens no war. The defender side is the tile chain head FUN_281f_07e0
     * (raw 75473 / 75528), not the best defender (port_bugs.md #1839). */
    /* No WAR 0x02 test: 465b reads only PEACE 0x40 here (raw 75553-75593),
     * and 0x02 survives a signed treaty (FUN_5bfb_153e raw 98003/98025). */
    {
      /*
       * port_bugs.md #472 + FUN_465b_0000 raw 75553-75557: under a treaty the
       * attack aborts while the attacker's encounter cooldown (nation
       * +0x40+peer) runs. FUN_5bfb_153e's LAB_30de tail re-arms it to
       * (6-difficulty)*2 on every contact at peace, so a fresh treaty is
       * safe; an expired one is not (America seed-100 saves 43/46/56/59).
       */
      if ((ai_diplo_read(ctx->col1, u->nation_id, f->nation_id) & AI_DIPLO_PEACE) != 0 &&
          ctx->col1->nation[u->nation_id].treaty_timer[f->nation_id] != 0) {
        return;
      }
      /*
       * DOS-LITERAL FUN_465b_0000 raw 75558-75595 (ai_diplo_465b_band_ctx):
       * @SNEAK when the human defender's row has 0x40 (user-confirmed real,
       * euro_diplo.md "FA negotiation screen"), @DECLAREWAR when either row
       * has it, then 0x40 cleared both ways and the mover's 0x01 dropped. No
       * WAR bit for a computer attacker: without a treaty the attack goes
       * ahead and no relation bit changes (independence 4->5: after its
       * capture toggle cleared WAR toward the Dutch, the crown's Man-O-War
       * attacks and its row stays 0x20). port_bugs.md #1258.
       */
      if (ai_diplo_465b_band_ctx(ctx, u->nation_id, f->nation_id)) {
        sound_set_bgm(4); /* FUN_281f_04ac(4) */
      }
    }
  }
  /* The attack is the 465b step into the foe's tile: 1b0e resolves it, the
   * attacker is spent in full, and a winning hull advances into the tile the
   * 0ec0 walk emptied (DOSBox independence 4->5: the crown's new Man-O-War
   * ends on (51,52) after sinking the Merchantman and driving the Galleon
   * to dock). Refetch after the move: a hull lost to its own attack is gone
   * (port_bugs.md #1122; golden ref interval 14, the crown Man-O-War at
   * (51,50)). */
  ColonizeWorld w_ = world_make(ctx->units, ctx->colonies, ctx->map, NULL, false, ctx->rng, NULL);
  w_.rng_reseed = ai_turn_seed(ctx); /* FUN_465b_0000 raw 75649 */
  w_.rng_reseed_set = true;
  (void)units_try_move_w(&w_, u->id, tx, ty);
  u = units_get(ctx->units, u->id);
  if (u && u->active) {
    units_mp_exhaust_unit(ctx->units, u->id);
  }
}

/* Caravel / Merchantman / Galleon — New-World cargo haul (manual trade ships). */
int ai_euro_is_cargo_ship_kind(ColonizeUnitKind kind) {
  return kind == UNITS_KIND_CARAVEL || kind == UNITS_KIND_MERCHANTMAN || kind == UNITS_KIND_GALLEON;
}
