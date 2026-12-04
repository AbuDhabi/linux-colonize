/*
 * Euro AI — ship band: delivery/load matrices, berth arrival, trade haul + Europe export, unload/settle, first-colony landing
 *
 * Split out of ai_euro.c (2026-09-23) verbatim; shared symbols are declared
 * in ai_euro_internal.h. See ai_euro.c for the dispatcher entry point.
 *
 * Citation units (port_bugs.md #816): `raw NNNNN` = a line in
 * original_sources_decompiled/viceroy_unpacked.c (docs/conventions.md).
 * The FUN_521d_20e6 cites in this file are `md:NNNN` = a line in
 * original_sources_annotated/ai/move_scoring_20e6_full.md, a different
 * numbering — never mix the two.
 *
 * Sections:
 *   20e6 hold-cargo delivery matrix (tallies / colony pick / sell tail)
 *   20e6 load pick, wagon village errand, board-mark cleanup, transport assemble
 *   20e6 ship berth arrival + trade haul + Europe export/entry
 *   Fort-fire flee, adjacent colony/village seizure, goal fold
 *   20e6 unload masks and colony sail pick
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
#include "core/dos_buggy.h"
#include "core/ai_internal.h"
#include "core/colony.h"
#include "core/colony_craft.h"
#include "core/colony_yield.h"
#include "core/colony_production.h"
#include "core/col1_save.h"
#include "core/combat_strength.h"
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

/*
 * `ai_euro_ocean_colony_sail_score` — the thin second port of LAB_521d_3558
 * (~89614-89711) — lived here until smell audit sweep-3 area C #6 retired it:
 * every term was invented (`pop*8` where DOS scores `((0x11-pop)^2+2)*4`, i.e.
 * the opposite sign of preference; `-d*4` for DOS's `-((d>>1)+1)`; `idle*8` for
 * a signed `+idle`; a Stockade/Fort/Fortress ladder DOS does not have; a "docks
 * flag 0x1b&0x10" that is really NEEDS_COLONISTS), and it had no rng draw,
 * wanted-size term, human-presence term or commit threshold. The one DOS site
 * it answered is ported structurally by `ai_euro_20e6_colony_sail_pick` (raw
 * 89663 ladder), reached from `ai_euro_act_ship_dos` — DOS enters 3558 once
 * per act, from the 20e6 unload/settle flow, and now so does this port.
 */

/*
 * FUN_521d_20e6 hold-cargo colony-delivery matrix (md:2047-2139;
 * viceroy_overlays.asm 137180-137466, labels 004026/004038/0040a1/0041e5).
 *
 * DOS unit byte +0x314a latches the colony a hauler last LOADED at (written in
 * the load matrix, md:2147) and the delivery loop skips it. Modelled by the
 * real persistent `col1_origin` byte (ai_euro_20e6_origin_get/_set).
 */

/*
 * FUN_521d_20e6 md:1691 gate + md:2996-3017 dump sweep: a SHIP standing at
 * an own colony empties every hold into that colony before anything else the
 * function does. See ai_euro_20e6_ship_berth_arrival for the full decode.
 * Kill switch / bisect: AI_20E6_SHIP_DUMP=0 restores the 06e empty-hull gate
 * substitution. Trace: AI_20E6_SHIP_DUMP_TRACE=1.
 */
#ifndef AI_20E6_SHIP_DUMP_DEFAULT
#define AI_20E6_SHIP_DUMP_DEFAULT 1
#endif

static int ai_euro_20e6_ship_dump_enabled(void) {
  return ai_euro_env_flag("AI_20E6_SHIP_DUMP", AI_20E6_SHIP_DUMP_DEFAULT);
}

/*
 * acStack_c8 per-cargo tallies (md:1702-1712). DOS walks the ship's occupied
 * holds, keeps only cargo types 0x0d..0x0f (Trade Goods / Tools / Muskets) and
 * 0x08 (Horses) — the goods a colony consumes — sums their amounts per type,
 * and records the highest such type in iStack_44 (−1 = none, which switches
 * the whole delivery block off). Returns that max type.
 *
 * Ghidra sizes acStack_c8 as char[8]; the memset is 0x10 wide and the asm
 * indexes it as [BP+SI-0xc6] for SI = 0..0xf, so the array is 16 wide and the
 * separately-declared `cStack_c0` (asm [BP-0xbe]) is element 8 — the Horses
 * tally used by the warehouse gate below. (Ghidra's Stack_XX names run two
 * bytes below the real BP displacement throughout this frame: uStack_50 is
 * [BP-0x4e], iStack_44 is [BP-0x42], uStack_e6 is [BP-0xe4].)
 */
int ai_euro_20e6_delivery_tallies(
  const ColonizeTurnContext* ctx, const ColonizeUnit* ship, int tally[COLONIZE_CARGO_COUNT]
) {
  int max_type = -1;
  for (int g = 0; g < COLONIZE_CARGO_COUNT; ++g) {
    tally[g] = 0;
  }
  if (!ctx || !ctx->units || !ship) {
    return -1;
  }
  const int n = units_goods_hold_count(ctx->units, ship->id);
  for (int h = 0; h < n && h < COLONIZE_UNIT_CARGO_MAX; ++h) {
    const int amt = units_hold_amount(ctx->units, ship->id, h);
    if (amt <= 0) {
      continue;
    }
    const int ct = ship->hold_goods_type[h];
    if (ct < 0 || ct >= COLONIZE_CARGO_COUNT) {
      continue;
    }
    if (ct <= 0x0c && ct != COLONIZE_CARGO_HORSES) {
      continue; /* md:1706: 0xc < type || type == 8 */
    }
    if (ct > max_type) {
      max_type = ct;
    }
    /* DOS bug not reproduced (docs/dos_bugs_ai.md DB-25): DOS keeps the tally in
     * a signed byte (`ADD byte [BP+SI-0xc6],AL`, overlays asm 136273), so two
     * 100-lots of one cargo read -56. */
    tally[ct] += amt;
  }
  return max_type;
}


/*
 * The matrix proper (md:2047-2139). Candidate = own colony, coastal
 * (+0x1c bit 0x40), not the ship's own nearest colony when it is standing on
 * it (uStack_62 / iStack_2e), not the colony the ship last loaded at
 * (+0x314a), and — when Horses are the only delivery cargo (iStack_44 == 8) —
 * one whose warehouse can still take them.
 *
 * Per carried cargo g with a nonzero tally (iStack_22 = warehouse capacity,
 * FUN_1000_8f2a = 100*(1+warehouse_level)):
 *   colony already PRODUCES g (+0x90 cargo_produced_mask) and stock[g] > 99
 *       → colony rejected outright (iStack_a = 0, break)
 *   cap <= tally[g] + stock[g]  (the drop would overflow)
 *       → score += (cap − stock[g] − tally[g]) * euro_price[nation][g] * 4
 *         (negative: the overflow is priced at the DS:0x84bc = −0x7b44 per
 *         nation × cargo byte table, col1->nation[n].trade.euro_price[])
 *   colony specialty (+0x8d) == g → score += (idle_turns(+0x8f) + 8) * 4
 *   score += (cap − stock[g]) − 1                      (room for g)
 * Muskets aboard (iStack_44 == 0xf) adds a threat term:
 *   +0x10 when the human holds colonies on this continent
 *        (−0x6b1a = colony_counts_by_continent[human][cid], DS:0x94e6)
 *   over the 20-tile ring (DS:0xc8/0xde = MAP_RING20_DX/DY): in-bounds
 *        tile with presence < 4 → +0x18; Indian-held tile →
 *        quartile(alarm_by_player[tribe][nation]) * 0x10
 * Shared tail: +0x1b bit 0x02 (NEARBY_FRIGATE) and cargo-ship type < 0x10 →
 *   (col5 − 10) * 8; else bit 0x01 (NEARBY_ARMED_SHIP) → (col5 − 10) * 2.
 * Then score /= ((FUN_1000_856a dist >> 2) + 1) and later-ties-win against a
 * best seeded to −1, so a colony must score ≥ −1 to be picked at all
 * (md:2128; asm CMP/JL at 0041e5+0x1a).
 *
 * Substitutions: the coastal bit is OR'd with a live map_tile_is_coastal probe
 * as belt-and-braces. Since 2026-09-10 the bit itself is DOS-shaped — stamped
 * once by colonies_found from map_tile_is_open_sea_adjacent, self-healed
 * set-only by ai_euro_refresh_colony_ai_flags — so the OR only matters for
 * fixtures that build colony records by hand; colonies_warehouse_capacity is now
 * cargo-independent like DOS 8f2a (the port's uncited FOOD-199 branch went
 * with smell audit #25), so the cargo argument below is cosmetic — FOOD is
 * never a delivery cargo here anyway. Nothing invented.
 */
/* DS:0x84bc[nation*0x10 + cargo]: every writer stores euro_price - 1, clamped
 * at 0 (colony_goods.c colonies_ftrade_price_byte; DOSBox 1505 load matrix
 * scored ore 78 * 3, not * 4). */
static int ai_euro_ship_price_84bc(const ColonizeTurnContext* ctx, int nation, int g) {
  if (!ctx->col1_ok || !ctx->col1) {
    return 0;
  }
  const int p = (int)ctx->col1->nation[nation].trade.euro_price[g] - 1;
  return p > 0 ? p : 0;
}

/* MOD_AI_IMPROVEMENTS (#1867/#1882): tools colony c's build waits on: its
 * project's tool cost, or 100 for a colony banking hammers with no project
 * (the cascade skipped every pick out of tool reach). 0 = none or mod off. */
int ai_euro_colony_build_tools(ColonizeTurnContext* ctx, int nation, const ColonizeColony* c) {
  if (!ai_euro_improved(ctx, nation)) {
    return 0;
  }
  int need = 0;
  if (!colonies_construction_cost(ctx->colonies, c, NULL, &need) && c->hammers >= 100) {
    need = 100; /* ponytail: Fort/Cathedral size; read the skipped pick if this misroutes */
  }
  return need;
}

/* Tools colony c lacks for its build. 0 = not short or mod off. */
static int ai_euro_colony_tools_short(ColonizeTurnContext* ctx, int nation, const ColonizeColony* c) {
  const int need = ai_euro_colony_build_tools(ctx, nation, c);
  const int stock = (int)c->stock[COLONIZE_CARGO_TOOLS];
  return need > stock ? need - stock : 0;
}

/* #1924: muskets colony c lacks to arm one defender its 5952 tick wants
 * (NEEDS_GARRISON / SHORT_DEFENDERS, pop 2+). 0 = not short or mod off. */
static int ai_euro_colony_muskets_short(ColonizeTurnContext* ctx, int nation, const ColonizeColony* c) {
  const int stock = (int)c->stock[COLONIZE_CARGO_MUSKETS];
  if (!ai_euro_improved(ctx, nation) || c->population < 2 || stock >= UNITS_EQUIP_MUSKETS ||
      (c->ai_flags & (COLONIZE_COLONY_AI_NEEDS_GARRISON | COLONIZE_COLONY_AI_SHORT_DEFENDERS)) == 0) {
    return 0;
  }
  return UNITS_EQUIP_MUSKETS - stock;
}

/* Shortfall of g (tools or muskets) at colony c; 0 for other cargo. */
static int ai_euro_colony_supply_short(ColonizeTurnContext* ctx, int nation, const ColonizeColony* c, int g) {
  return g == COLONIZE_CARGO_TOOLS     ? ai_euro_colony_tools_short(ctx, nation, c)
         : g == COLONIZE_CARGO_MUSKETS ? ai_euro_colony_muskets_short(ctx, nation, c)
                                       : 0;
}

/* #1883 / #1924: another own coastal colony is short of g. */
static bool ai_euro_supply_wanted_elsewhere(ColonizeTurnContext* ctx, int nation, const ColonizeColony* here, int g) {
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (c->active && c != here && c->nation_id == nation &&
        (c->colony_flags & COLONIZE_COLONY_FLAG_COASTAL) && ai_euro_colony_supply_short(ctx, nation, c, g) > 0) {
      return true;
    }
  }
  return false;
}

/* #1889 / #1924: own coastal colonies short of g, less one per `lot` of g
 * already aboard the nation's hulls (#1897). */
static int ai_euro_supply_short_colonies(ColonizeTurnContext* ctx, int nation, int g, int lot) {
  int n = 0;
  for (int i = 0; ctx->colonies && i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    n += c->active && c->nation_id == nation && (c->colony_flags & COLONIZE_COLONY_FLAG_COASTAL) &&
         ai_euro_colony_supply_short(ctx, nation, c, g) > 0;
  }
  int aboard = 0;
  for (int i = 0; ctx->units && i < units_slot_end(ctx->units); ++i) {
    const ColonizeUnit* u = &ctx->units->units[i];
    if (u->active && u->nation_id == nation) {
      for (int h = 0; h < units_goods_hold_count(ctx->units, u->id); ++h) {
        aboard += u->hold_goods_type[h] == g ? units_hold_amount(ctx->units, u->id, h) : 0;
      }
    }
  }
  return n > aboard / lot ? n - aboard / lot : 0;
}

/* #1933: the craft occupation that consumes raw cargo g, or -1. */
static int ai_euro_cargo_consumer_job(int g) {
  switch (g) {
    case COLONIZE_CARGO_SUGAR: return COLONIZE_PROF_DISTILLER;
    case COLONIZE_CARGO_TOBACCO: return COLONIZE_PROF_TOBACCONIST;
    case COLONIZE_CARGO_COTTON: return COLONIZE_PROF_WEAVER;
    case COLONIZE_CARGO_FURS: return COLONIZE_PROF_FUR_TRADER;
    case COLONIZE_CARGO_LUMBER: return COLONIZE_PROF_CARPENTER;
    case COLONIZE_CARGO_ORE: return COLONIZE_PROF_BLACKSMITH;
    default: return -1;
  }
}

/* MOD_AI_IMPROVEMENTS #1933 (not DOS): colony c has a use for `amt` of g
 * (tools and muskets keep their own #1883/#1924 test). Food always; Horses
 * and Trade Goods (DOS delivery cargo) while they fit the warehouse; a raw
 * good only while a worker there processes it and it fits. Finished goods
 * and Silver are for sale, never wanted. */
static bool ai_euro_colony_wants_cargo(ColonizeTurnContext* ctx, const ColonizeColony* c, int g, int amt) {
  const bool fits = (int)c->stock[g] + amt <= colonies_warehouse_capacity(ctx->colonies, c, g);
  if (g == COLONIZE_CARGO_FOOD) {
    return true;
  }
  if (g == COLONIZE_CARGO_HORSES || g == COLONIZE_CARGO_TRADE_GOODS) {
    return fits;
  }
  const int job = ai_euro_cargo_consumer_job(g);
  return job >= 0 && fits && colonies_occupation_worker_count(ctx->colonies, c, job, -1) > 0;
}

int ai_euro_tools_short_colonies(ColonizeTurnContext* ctx, int nation) {
  return ai_euro_supply_short_colonies(ctx, nation, COLONIZE_CARGO_TOOLS, 100);
}

/* #1923: the musket buy's count, one per 50 aboard (#1924: coastal only, as
 * a hull can deliver only there). */
int ai_euro_muskets_short_colonies(ColonizeTurnContext* ctx, int nation) {
  return ai_euro_supply_short_colonies(ctx, nation, COLONIZE_CARGO_MUSKETS, UNITS_EQUIP_MUSKETS);
}

static int ai_euro_20e6_delivery_colony_pick(
  ColonizeTurnContext* ctx,
  const ColonizeUnit* ship,
  int nation,
  const int tally[COLONIZE_CARGO_COUNT],
  int max_type,
  int* out_x,
  int* out_y
) {
  if (!ctx || !ctx->colonies || !ctx->map || !ship || nation < 0 || nation > 3 ||
      max_type < 0) {
    return 0;
  }
  const int ship_type = ai_euro_20e6_dos_type(ctx->units, ship);
  /* uStack_62 / iStack_2e: nearest own colony and its distance. */
  int home_dist = 9999;
  const int home_colony = ai_euro_20e6_nearest_colony(ctx, ship->x, ship->y, nation, -1, &home_dist);
  const int loaded_at = ai_euro_20e6_origin_get(ship);
  /* #1897: a hull with only tools aboard, kept for a short colony (#1883),
   * skips the colonies that would only make it keep them again; the distance
   * divisor below otherwise parked it between near ones for good. #1924:
   * muskets the same way. */
  bool supply_only = tally[COLONIZE_CARGO_TOOLS] > 0 || tally[COLONIZE_CARGO_MUSKETS] > 0;
  for (int g = 0; g < COLONIZE_CARGO_COUNT; ++g) {
    supply_only = supply_only && (g == COLONIZE_CARGO_TOOLS || g == COLONIZE_CARGO_MUSKETS || tally[g] == 0);
  }
  const bool for_short =
    supply_only && ((tally[COLONIZE_CARGO_TOOLS] > 0 &&
                     ai_euro_supply_wanted_elsewhere(ctx, nation, NULL, COLONIZE_CARGO_TOOLS)) ||
                    (tally[COLONIZE_CARGO_MUSKETS] > 0 &&
                     ai_euro_supply_wanted_elsewhere(ctx, nation, NULL, COLONIZE_CARGO_MUSKETS)));
  int best = -1; /* iStack_e2 seed */
  int pick = -1;
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (!c->active || c->nation_id != nation) {
      continue;
    }
    if (c->id == home_colony && home_dist == 0) {
      continue; /* md:2053 */
    }
    if ((c->colony_flags & COLONIZE_COLONY_FLAG_COASTAL) == 0 &&
        !map_tile_is_coastal(ctx->map, c->x, c->y)) {
      continue; /* md:2054: +0x1c bit 0x40 */
    }
    if (c->id == loaded_at) {
      continue; /* md:2055: unit +0x314a */
    }
    if (for_short &&
        !(tally[COLONIZE_CARGO_TOOLS] > 0 && ai_euro_colony_tools_short(ctx, nation, c) > 0) &&
        !(tally[COLONIZE_CARGO_MUSKETS] > 0 && ai_euro_colony_muskets_short(ctx, nation, c) > 0)) {
      continue;
    }
    const int cap = colonies_warehouse_capacity(ctx->colonies, c, COLONIZE_CARGO_TOOLS);
    if (max_type == COLONIZE_CARGO_HORSES &&
        tally[COLONIZE_CARGO_HORSES] + (int)c->stock[COLONIZE_CARGO_HORSES] > cap) {
      continue; /* md:2056-2058 */
    }
    const int cid = map_continent_id_at(ctx->map, c->x, c->y);
    int score = 0;
    int ok = 1;
    for (int g = 0; g < COLONIZE_CARGO_COUNT; ++g) {
      if (tally[g] == 0) {
        continue;
      }
      const int stock = (int)c->stock[g];
      if ((c->cargo_produced_mask & (uint16_t)(1u << g)) != 0 && stock > 99) {
        ok = 0;
        break; /* md:2067-2070 */
      }
      if (cap <= tally[g] + stock) {
        /* DS:0x84bc (= −0x7b44) byte table, indexed nation*0x10 + cargo. */
        const int price = ai_euro_ship_price_84bc(ctx, nation, g);
        score += (cap - stock - tally[g]) * price * 4; /* md:2072-2077 */
      }
      if ((int)c->specialty_cargo == g) {
        score += ((int)(int8_t)c->cargo_idle_turns + 8) * 4; /* md:2080-2081 */
      }
      score += (cap - stock) - 1; /* md:2083-2084 */
      /* MOD_AI_IMPROVEMENTS (#1867): tools go first to a colony short of its
       * project's tools. */
      if (g == COLONIZE_CARGO_TOOLS || g == COLONIZE_CARGO_MUSKETS) {
        score += ai_euro_colony_supply_short(ctx, nation, c, g) * ai_euro_ship_price_84bc(ctx, nation, g) * 8;
      }
    }
    if (!ok) {
      continue;
    }
    if (max_type == COLONIZE_CARGO_MUSKETS) {
      if (cid >= 0 &&
          ai_euro_20e6_own_colonies_on(ctx, col1_rival_human(ctx->col1, ctx->human_nation), cid) != 0) {
        score += 0x10; /* md:2089-2090 */
      }
      for (int r = 0; r < 20; ++r) {
        const int tx = c->x + MAP_RING20_DX[r];
        const int ty = c->y + MAP_RING20_DY[r];
        if (!map_coords_inset(ctx->map, tx, ty)) {
          continue; /* raw 89784 FUN_281f_0302: rim tiles skip (port_bugs.md #1634) */
        }
        const int pres = ai_euro_20e6_tribe_or_presence(ctx, tx, ty);
        if (pres < 4) {
          score += 0x18; /* md:2100-2101 */
          continue;
        }
        int alarm = 0;
        if (ctx->col1_ok && ctx->col1 && (pres - 4) < (int)COLONIZE_COL1_INDIAN_COUNT) {
          alarm = (int)ctx->col1->indian[pres - 4].alarm_by_player[nation];
        }
        score += ai_relation_quartile(alarm) * 0x10; /* md:2103-2106 */
      }
    }
    if ((c->ai_flags & COLONIZE_COLONY_AI_NEARBY_FRIGATE) != 0) {
      if (ship_type < 0x10) {
        score += (ai_euro_20e6_unit_col5(ctx->units, ship_type) - 10) * 8; /* md:2119-2121 */
      }
    } else if ((c->ai_flags & COLONIZE_COLONY_AI_NEARBY_ARMED_SHIP) != 0) {
      if (ship_type < 0x10) {
        score += (ai_euro_20e6_unit_col5(ctx->units, ship_type) - 10) * 2; /* md:2113-2115 */
      }
    }
    const int dist = map_dos_dist(ship->x - c->x, ship->y - c->y);
    score = score / ((dist >> 2) + 1); /* md:2126-2127 */
    if (score >= best) {               /* DOS later-ties-win, best seeded −1 */
      best = score;
      pick = i;
    }
  }
  if (pick < 0) {
    return 0;
  }
  if (getenv("AI_20E6_DELIVER_TRACE")) {
    fprintf(
      stderr,
      "[deliver] ship %d n%d max=%d -> colony %d (%d,%d) score %d\n",
      ship->id,
      nation,
      max_type,
      ctx->colonies->colonies[pick].id,
      (int)ctx->colonies->colonies[pick].x,
      (int)ctx->colonies->colonies[pick].y,
      best
    );
  }
  *out_x = (int)ctx->colonies->colonies[pick].x;
  *out_y = (int)ctx->colonies->colonies[pick].y;
  return 1;
}

/*
 * FUN_521d_20e6 delivery SELL TAIL (md:2140-2163 = doc 2147-2170, the
 * `while (*(char *)(param_2 * 0x1c + 0x3150) != '\0')` loop right after the
 * matrix's `if (-1 < uStack_24)` commit). When the matrix picked no colony
 * DOS dumps the whole hold for gold rather than leaving the hull loaded:
 *
 *   while (unit->holds_occupied != 0) {
 *     g   = FUN_1000_8cdc(unit, 0);          // remove hold slot 0, compact
 *     qty = DS:0x8dc4;                        //   ... and stash its amount
 *     func_0x00019c1e(g, qty);                // = FUN_291f_0a2e -> 38fd_1dfa
 *     v = euro_price[nation][g] * qty;        // DS:0x84bc byte table
 *     nation->gold(+0x2a)          += v;      // 32-bit, with carry
 *     nation->trade.gold(+0x7c)[g] += v;      // 32-bit, with carry
 *     nation->trade.tons(+0xbc)[g] += qty;    // 32-bit, with carry
 *   }
 *   unit->holds_occupied = 0;
 *
 * Resolved symbols (nothing invented):
 *   FUN_1000_8cdc   -> FUN_281f_0aec -> FUN_15eb_317c "remove unit cargo /
 *                      passenger slot; compact; stash qty in 0x8dc4"
 *                      (address_mapping.csv:991; FUNCTION_CATALOG.md:440/1455)
 *   func_0x00019c1e -> FUN_291f_0a2e -> FUN_38fd_1dfa "sell volume: ledgers +
 *                      tax gold" (address_mapping.csv:1274;
 *                      FUNCTION_CATALOG.md:1743/2353) — already ported exactly
 *                      as europe_apply_trade_volume(..., is_buy=0,
 *                      immediate_threshold=0), the same call shape
 *                      europe_ai_colony_dump_sell uses.
 *   *(int *)0x84fc  -> the BOUND NATION RECORD pointer (not FUN_1000_84fc):
 *                      +0x2a gold, +0x7c trade.gold[16], +0xbc trade.tons[16],
 *                      +0xfc trade.tons2[16] — byte-checked against
 *                      viceroy_unpacked.c:60247 (FUN_38fd_1dfa) and against
 *                      offsetof() on ColonizeCol1Nation (42/124/188/252).
 *
 * DOS quirk kept verbatim: 1dfa has ALREADY credited trade.gold[g] with the
 * tax-adjusted proceeds and trade.tons[g]/tons2[g] with qty; this tail then
 * adds the UNtaxed euro_price*qty to trade.gold[g] and qty to trade.tons[g] a
 * second time. Only the +0x2a treasury credit is single, and it is untaxed —
 * the AI dump-sell pays no Crown cut on this path. Ported as written: a DOS
 * bug, reproduced in DOS mode only (docs/tolerated_dos_bugs_ai.md TB-3).
 *
 * DOS walks `holds_occupied` taking slot 0 each time (the compaction leaves
 * stale bytes past the count, which saves carry).
 */
static int ai_euro_20e6_delivery_sell_tail(
  ColonizeTurnContext* ctx,
  ColonizeUnit* ship,
  int nation
) {
  if (!ctx || !ctx->units || !ship || nation < 0 || nation > 3 || !ctx->col1_ok ||
      !ctx->col1) {
    return 0;
  }
  ColonizeCol1Nation* nat = &ctx->col1->nation[nation];
  const int n = units_goods_hold_count(ctx->units, ship->id);
  int total = 0;
  for (int h = 0; h < n && h < COLONIZE_UNIT_CARGO_MAX; ++h) {
    const int qty = units_hold_amount(ctx->units, ship->id, 0);
    const int g = ship->hold_goods_type[0];
    /* #1982: a boycotted hold stays aboard. ponytail: holds behind it stay
     * too; the loaders keep boycotted goods off ships, so only a cargo
     * boycotted at sea gets here. */
    if (ai_euro_improved_boycotted(ctx, nation, g)) {
      break;
    }
    /* FUN_1000_8cdc: slot 0 is removed (and the rest compacted) before the
     * ledgers run. */
    (void)units_remove_goods_slot(ship, 0);
    if (qty <= 0 || g < 0 || g >= COLONIZE_CARGO_COUNT) {
      continue;
    }
    /* func_0x00019c1e = 38fd_1dfa. Needs the shared EuropeScreen; when the AI
     * runs headless without one the price/volume ledger is simply skipped —
     * the treasury half below is col1-only and always applies. */
    bool ledger_booked = false;
    if (ctx->europe) {
      europe_apply_trade_volume(
        ctx->europe, ctx->col1, nation, ctx->human_nation, g, qty, 0, 0
      );
      ledger_booked = g < ctx->europe->cargo_count; /* 1dfa's own guard */
    }
    const int32_t v = (int32_t)ai_euro_ship_price_84bc(ctx, nation, g) * (int32_t)qty;
    europe_nation_gold_add(
      ctx->europe, ctx->col1, nation, ai_euro_improved_sale_net(ctx, nation, (int)v)
    ); /* port_bugs.md #1096 */
    /* TB-3: DOS books the ledger a second time; fixed under
     * !dos_buggy_behavior() (only when 1dfa above has booked it). */
    if (dos_buggy_behavior() || !ledger_booked) {
      nat->trade.gold[g] += v;
      nat->trade.tons[g] += (int32_t)qty;
    }
    total += (int)v;
  }
  if (total != 0 && getenv("AI_20E6_DELIVER_TRACE")) {
    fprintf(
      stderr, "[deliver] ship %d n%d no colony -> sold hold for %d\n", ship->id, nation, total
    );
  }
  return total;
}

/*
 * FUN_521d_20e6 LOAD-at-colony matrix (md:3059-3134 of the recovered C:
 * `while ((iStack_d2 != 0 && (bVar17)))` … `LAB_OVL14_L0000__003356`).
 * Picks ONE cargo per free hold; the caller re-runs it until the hull is full
 * or the matrix declines.
 *
 * TRAP (this pass): `iStack_34` is NOT a war/peace flag. Raw 1174-1179 sets
 * it from the unit TYPE alone — `iStack_34 = (0xd <= type && type <= 0x12)`,
 * i.e. 1 = SHIP, 0 = land hauler (Wagon Train). Every `iStack_34` arm below is
 * therefore a ship-vs-wagon split, and the two latches at the bottom of the
 * loop are `+0x314a = colony` for ships (which is exactly what the delivery
 * matrix skips) and `+0x3158 = 1` for wagons (the village-errand byte 47b9
 * reads).
 *
 * The stock term (md:3068-3077), then the per-cargo gates:
 *   term = stock[g]
 *   if (term < cap || g == 0) { if (g == 8) term = max(term - cap + 0x17, 0); }
 *   else                      { term <<= 1; }
 *   g == 5 (LUMBER)                        -> skipped outright
 *   g == 0xe/0xf (TOOLS/MUSKETS)           -> ships only, and only when the
 *        colony PRODUCES it (+0x90 cargo_produced_mask); then term -= 100
 *   ship && (g == 0xd || g == 0)           -> skipped (no Trade Goods / Food)
 *   term == 0                              -> skipped
 *   score(ship)  = euro_price[nation][g] * term
 *   score(wagon) = walk p = euro_price[nation][g] down while p > 1 and
 *                  86c4(0,3) == 0; thr = (g == 0xd) ? 8 : 4;
 *                  p < thr ? term*(thr-p) + (1-p)*5 : -1;  term < 0x32 -> -1
 *   best is seeded -1 with a STRICT `<`, so the first cargo wins ties and a
 *   score of -1 can never be picked.
 * Returns the cargo id, or −1 when the matrix declines (DOS `iStack_d2 = 0`).
 *
 * `FUN_1000_86c4` = FUN_281f_04d4 = dos_rng_range (address_mapping.csv:844);
 * inclusive-range mapping per this file's own 86c4(1,0x14) port above.
 */
int ai_euro_20e6_load_pick(
  ColonizeTurnContext* ctx,
  const ColonizeColony* c,
  int nation,
  int is_ship
) {
  if (!ctx || !ctx->colonies || !c || nation < 0 || nation > 3) {
    return -1;
  }
  /* iStack_a4 = FUN_1000_8f2a() warehouse capacity — cargo-independent, as
   * in DOS: the port's FOOD-199 branch was removed by smell audit #25, so the
   * cargo argument here no longer changes the shared per-cargo term. */
  const int cap = colonies_warehouse_capacity(ctx->colonies, c, COLONIZE_CARGO_TOOLS);
  /* MOD_AI_IMPROVEMENTS (#1867): horses stay home (they rode nearly every
   * pt7g load and kept laden hulls shuttling between colonies), and tools /
   * muskets past the project's tools + 100 ship out even when not made here,
   * so a surplus can reach a colony short of them. */
  const bool improved = is_ship && ai_euro_improved(ctx, nation);
  int keep_tools = 0;
  if (improved) {
    colonies_construction_cost(ctx->colonies, c, NULL, &keep_tools);
    keep_tools += 100;
  }
  int best = -1;
  int pick = -1;
  for (int g = 0; g < COLONIZE_CARGO_COUNT; ++g) {
    int term = (int)c->stock[g];
    if (improved && g == COLONIZE_CARGO_HORSES) {
      continue;
    }
    if (improved && (g == COLONIZE_CARGO_TOOLS || g == COLONIZE_CARGO_MUSKETS) &&
        (c->cargo_produced_mask & (uint16_t)(1u << g)) == 0) {
      term -= g == COLONIZE_CARGO_TOOLS ? keep_tools : 100;
      if (term <= 0) {
        continue;
      }
      const int price = ai_euro_ship_price_84bc(ctx, nation, g);
      if (best < price * term) {
        best = price * term;
        pick = g;
      }
      continue;
    }
    if (term < cap || g == COLONIZE_CARGO_FOOD) {
      if (g == COLONIZE_CARGO_HORSES) {
        term = (term - cap) + 0x17;
        if (term < 0) {
          term = 0;
        }
      }
    } else if (!(improved && ai_euro_cargo_consumer_job(g) >= 0)) {
      /* MOD_AI_IMPROVEMENTS #1934: a raw good at the cap is not doubled; it
       * can be processed anywhere, so price alone ranks it (discard t124:
       * Quebec's 100 furs outscored 77 Rum and left its fur trader idle). */
      term = term << 1;
    }
    if (g == COLONIZE_CARGO_LUMBER) {
      continue; /* md:3081: `if (uStack_b6 != 5)` guards the whole body */
    }
    if (g == COLONIZE_CARGO_TOOLS || g == COLONIZE_CARGO_MUSKETS) {
      if (!is_ship || (c->cargo_produced_mask & (uint16_t)(1u << g)) == 0) {
        continue; /* md:3082-3085 */
      }
      term += -100; /* md:3086 */
    }
    if (is_ship && (g == COLONIZE_CARGO_TRADE_GOODS || g == COLONIZE_CARGO_FOOD)) {
      continue; /* md:3087 */
    }
    if (term == 0) {
      continue; /* md:3087 tail */
    }
    const int price = ai_euro_ship_price_84bc(ctx, nation, g);
    int score;
    if (!is_ship) {
      int p = price;
      while (p > 1 && ctx->rng && dos_rng_range(ctx->rng, 0, 3) == 0) {
        p -= 1; /* md:3091-3093 throttle walk-down */
      }
      const int thr = (g == COLONIZE_CARGO_TRADE_GOODS) ? 8 : 4; /* md:3094-3099 */
      if (p < thr) {
        score = term * (thr - p) + (1 - p) * 5; /* md:3101-3102 */
      } else {
        score = -1; /* md:3104 */
      }
      if (term < 0x32) {
        score = -1; /* md:3107 */
      }
    } else {
      score = price * term; /* md:3111 */
    }
    if (best < score) { /* md:3113: strict, first-wins ties */
      best = score;
      pick = g;
    }
  }
  return pick;
}

/*
 * FUN_521d_20e6 wagon village-errand arm (md:2284-2307) + the 4528 AI-arm
 * case-1 consumer. A wagon whose errand latch (+0x3158) is set:
 *   - scan every settlement, keep the nearest on the wagon's own landmass
 *     (FUN_1000_8912 == iStack_38); a capital (record +3 & 4) halves its
 *     distance, min 1; strict `<` — the earlier record wins ties;
 *   - none on this landmass → LAB_47b9 destroy;
 *   - adjacent (or on the tile) → FUN_4d56_4528 AI arm, type 0xc → case 1
 *     Trade → the 2820 shell (ai_contact_ai_wagon_village_trade_at). 2820
 *     clears the DOS errand byte at entry for land types
 *     (viceroy_unpacked.c:82122) — mirrored by clearing the latch on the
 *     attempt, traded or refused; the 4528 return forfeits the MP;
 *   - else goto the village tile.
 * The port's AI movement never steps ONTO tribe tiles, so "arrival" is
 * adjacency here — the same substitution every other village arm uses.
 * Returns 1 when it owned the wagon this beat (goto set, or destroyed —
 * caller must re-check active), 2 when the adjacency trade stood in for the
 * whole 27f5 bind -> LAB_5a78 -> 5b66 479b step: the act is over and the
 * caller must not run the 5a78 tail again (its 0 -> 5 demotion would hit
 * the orders 0 that 465b's exit left; DOSBox independence 3->4 / america2
 * 2->3: the crown wagon saves '4', orders 0).
 */
int ai_euro_20e6_wagon_village_errand(
  ColonizeTurnContext* ctx, int nation_id, ColonizeUnit* wagon
) {
  if (!ctx || !ctx->units || !ctx->map || !wagon || !wagon->active || wagon->id < 0 ||
      wagon->id >= COLONIZE_UNITS_MAX) {
    return 0;
  }
  if (!ctx->col1_ok || !ctx->col1 || !ctx->col1->tribe || ctx->col1->head.tribe_count == 0) {
    ai_euro_wagon_errand_set(wagon->id, 0);
    return 0;
  }
  const int cid = map_continent_id_at(ctx->map, wagon->x, wagon->y);
  int best_i = -1;
  int best_d = 9999; /* DOS iStack_e2 seed */
  for (uint16_t i = 0; i < ctx->col1->head.tribe_count; ++i) {
    const ColonizeCol1Tribe* t = &ctx->col1->tribe[i];
    if (map_continent_id_at(ctx->map, t->x, t->y) != cid) {
      continue;
    }
    int d = map_dos_dist((int)t->x - wagon->x, (int)t->y - wagon->y);
    if (t->state.capital) {
      d >>= 1;
      if (d < 1) {
        d = 1;
      }
    }
    if (d < best_d) {
      best_d = d;
      best_i = (int)i;
    }
  }
  if (best_i < 0) {
    /* goto LAB_47b9 — dead end, destroy. */
    if (getenv("AI_20E6_DEADEND_TRACE")) {
      fprintf(stderr, "[47b9] errand wagon %d n%d (%d,%d) no village on cid %d -> destroy\n",
              wagon->id, nation_id, wagon->x, wagon->y, cid);
    }
    ai_euro_wagon_errand_set(wagon->id, 0);
    (void)units_despawn(ctx->units, wagon->id);
    return 1;
  }
  const ColonizeCol1Tribe* t = &ctx->col1->tribe[best_i];
  const int adj = abs((int)t->x - wagon->x) <= 1 && abs((int)t->y - wagon->y) <= 1;
  if (adj) {
    const int ind = (int)t->nation_id;
    if (ind >= 4 && ind <= 11) {
      /* port_bugs.md #813: DOS clears +0x3158 inside FUN_4d56_2820 itself (raw
       * 82121-82123: `if (type < 0xd || 0x12 < type) +0x3158 = 0;`), i.e. at
       * trade entry and only when a trade is actually entered — not on bare
       * adjacency. `ai_contact_ai_wagon_village_trade_at` lives in
       * ai_contact_trade.c, so the clear sits at the call site instead, but
       * under the same gate. */
      ai_euro_wagon_errand_set(wagon->id, 0);
      /* The trade is the 479b step onto the village: the wagon faces it,
       * and 465b's LAB_0bd1 exit clears the orders and bumps +0x315a
       * (DOSBox independence 4->5: the crown wagon saves orders 0,
       * +0x315a 1, facing SE). */
      for (int d = 0; d < 8; ++d) {
        if (wagon->x + MAP_DIR8_DX[d] == (int)t->x && wagon->y + MAP_DIR8_DY[d] == (int)t->y) {
          wagon->last_dir = (int8_t)d;
        }
      }
      /* The step is 27f5's commit first: plan '4', goal = the village (the
       * DOSBox 6->7 crown wagon keeps '4' over 0a60's '?'). */
      wagon->col1_ai_plan = 0x34;
      wagon->goto_x = (int)t->x;
      wagon->goto_y = (int)t->y;
      const int units_before = units_active_count(ctx->units);
      (void)ai_contact_ai_wagon_village_trade_at(ctx, ind, nation_id, wagon->id, best_i);
      units_465b_0bd1_tail(ctx->units, wagon->id, units_before, false);
    }
    wagon->moves = 0; /* 4528 return-code 1 MP forfeit */
    return 2;
  }
  /* OVL14 0x46a2-0x46be: bind the village (0a4c), then `jmp 0x27f5` with
   * DX = '4' -> 20c6: plan 0x34, orders 0x0b, goal = the village tile
   * (DOSBox independence-seed-100 3->4: Bahia's captured wagon). */
  wagon->col1_ai_plan = 0x34;
  ai_euro_set_goto(wagon, AI_EURO_ACT_GOAL, (int)t->x, (int)t->y);
  return 1;
}

/*
 * FUN_1427_10be — the DOS transport-chain ASSEMBLY step (resident flat
 * `0000:532e`; 20e6 reaches it through the `FUN_281f_0920` thunk, overlay
 * `FUN_1000_8b10`). Ported 2026-09-07e; this retires the "boarding is
 * collapsed into one beat" substitution note.
 *
 * Raw body (decomp 8606-8686), the part 20e6 exercises:
 *
 *   free = hold_capacity(0x5237[type]) − holds_occupied(+0x3150);
 *   member = stack_head(0002); if (member == ship) member = next(004a);
 *   0362(ship, -2, -2);                     // ship joins the carrier list
 *   while (member >= 0) {
 *     next = 004a();
 *     take = (member+0x314c == 1);          // the act_state-1 board mark
 *     … two force-board arms (see "not ported" below) …
 *     size = 0x5238[member.type];
 *     if (size <= free && take) {
 *       free -= size;
 *       member+0x314c = 1;
 *       0362(member, -2, -2);               // parked at the (−2,−2) sentinel
 *     }
 *     member = next;
 *   }
 *
 * A DOS passenger is a unit parked at sentinel coords (−2,−2) on the shared
 * tile-stack lists, not an entry in a ship-side array. OpenCol keeps passengers
 * in `cargo_ids` (the same substitution `ai_euro_20e6_ship_cargo_counts` and
 * `ai_euro_20e6_stack_settler` make), so the sentinel park is `units_board`
 * and no (−2,−2) coordinate ever reaches the unit pool or the save. Nothing
 * to round-trip: see the note on the mark's lifetime below.
 *
 * TIMING — the mark and the assembly are ONE act, not two (control flow
 * verified in `viceroy_overlays.asm`, not from the decompiler's line order):
 *
 *   LAB_OVL14_L0000__00304c  :135683  arrival gate; three `JMP 0x3558` exits
 *                                     (:135706 / :135710 / :135721)
 *   …0x30a7                  :135722  arrival block = the gate's FALL-THROUGH
 *                                     (stale-mark clear at 0x30b6 :135728,
 *                                     then dump, cower, the md:3024-3051
 *                                     board-MARK scan, load matrix)
 *   …0x32f5                  :135980  after the scan: `[0x1734+n*2] = 0`,
 *                                     `JMP 0x354e`
 *   …0x354e                  :136215  load-matrix loop test → `JZ 0x3558`
 *   LAB_OVL14_L0000__003558  :136221  the band; XREF list names 0x3083,
 *                                     0x308c, 0x30a4, 0x3313, 0x3553
 *   …0x3609                  :136290  `PUSH [BP+6]` / `CALLF FUN_1000_8b10`
 *                                     immediately before the 0d38 batch
 *                                     (`PUSH 2` / `8aac`, `PUSH 3`, …)
 *
 * So the berth scan marks and, later in the SAME 20e6 call, this sweep
 * assembles — Ghidra renders the arrival block after `LAB_3558` in text order
 * only because every path inside the `if` leaves by goto. The budget hand-off
 * is exact because of that order: the scan reserves `iStack_d2` for the
 * passengers, the load matrix fills the rest of the holds with goods, and
 * `free = capacity − holds_occupied` here re-derives precisely the reserved
 * remainder. The cower arm is the one berth path that never reaches this
 * sweep (it stamps orders 0x43 and jumps to LAB_5899, past 0x3558).
 *
 * The mark's lifetime is one nation turn: `ai_euro_0a60_unit_housekeeping`
 * resets act_state 1/2/3 → 0 for every on-map inset unit at the top of the
 * nation turn, exactly as DOS does at :87560-87563. A mark therefore cannot
 * survive a save/load in an observable way and needs no save round-trip.
 *
 * The two force-board arms are ported 2026-09-07f — see the board-predicate
 * comment in the loop below.
 *
 * The recursive `FUN_1427_101c` pre-pass — called from `FUN_1427_10be`
 * (viceroy_unpacked.c raw 8628-8645, re-anchored 2026-09-24; the earlier
 * cite pointed at FUN_1427_101c itself, but that recursive call site is
 * in its caller FUN_1427_10be) — is CLOSED as unreachable from here,
 * 2026-09-08:
 *
 *   - The ONLY writer of `+0x314c = 2` in the whole decomp is
 *     `FUN_2b5a_1e66` (:42863), the human "assign trade route" order:
 *     it bails on `DS:0x53a0 == 0` (trade_route_count) with popup 0xa2d,
 *     picks a route with `FUN_291f_02dc` (= `FUN_647e_0796`, the route
 *     picker) and finishes in `FUN_291f_02b2` (= `FUN_479b_0bd0`, the
 *     goto-colony/route body). `FUN_1427_12c6` (stamp act_state on a whole
 *     stack) is the only indirect writer and its one caller (:75718, through
 *     thunk `FUN_281f_08f8`) passes 1.
 *   - No AI path assigns trade routes, and `ai_euro_0a60_unit_housekeeping`
 *     clears act_state 1/2/3 → 0 for every on-map unit at the nation-turn top
 *     (DOS :87558-87562) — so even a captured or loaded unit reaches 20e6
 *     with act_state 0.
 *   - What it does, for the record: 101c reorders the tile stack (`04d6`),
 *     then repeatedly 10be's each ship still on the tile (each call parks that
 *     ship plus its members at (−2,−2)) until none is left, and finally
 *     `FUN_1427_040c` flushes the whole (−2,−2) chain back to the tile. It is
 *     a tile-stack chain rebuild; its return value is the leftover non-ship
 *     head, and 10be uses only that: a trade-route ship at sea (`03e4`
 *     tile_tribe_owner < 0, not in its own Europe slot) gets `free = 0` unless
 *     loose units remain after every other transport on the tile has claimed
 *     its own. Both arms are ported in units_ship_departure_pickup (the
 *     at-sea pre-pass only in DOS mode, dos_bugs.md DB-109).
 *
 * So +0x314c only ever carries 0/1 in this sweep.
 *
 * Ships berth ON the colony tile, as in DOS (exact ship-tile == colony-tile
 * compares in the arrival block and the 06e load block), so the sweep is the
 * ship's own tile: the loose units standing there are 10be's tile stack.
 */
/*
 * Raw 2991-2997 (asm 0x30a7-0x30d5) stale board-mark clear, shared by the
 * arrival block and the LAB_3558 anchor. In DOS every act that reaches the
 * 0x3609 10be call at a colony berth has already fallen through the arrival
 * block, so 10be never sees a mark that this act's scan did not set. The
 * 0a60 housekeeping stamps act_state=1 on every aboard passenger at the
 * nation-turn top; without this clear on the unload path a passenger dropped
 * ashore this turn still carries that stamp and 10be re-boards it (the
 * load/unload oscillation the -O3 unit_ai_euro_war failure exposed). Sweep =
 * the ship's tile (the berth colony tile); the own-colony arm below only
 * matches units on that same tile.
 */
static void ai_euro_20e6_clear_stale_board_marks(
  ColonizeTurnContext* ctx,
  int nation_id,
  const ColonizeUnit* ship
) {
  if (!ctx || !ctx->units || !ship) {
    return;
  }
  /* Slot walk (Leads 2, 2026-09-10): `ui` is an array index. */
  for (int ui = 0; ui < units_slot_end(ctx->units); ++ui) {
    ColonizeUnit* lu = &ctx->units->units[ui];
    if (!lu->active || lu->aboard_ship_id >= 0 || lu->id < 0 ||
        lu->id >= COLONIZE_UNITS_MAX) {
      continue;
    }
    /* A unit in the own colony the ship berths at stands on the ship's tile
     * too (ships berth ON the colony tile), so the tile test is the whole arm. */
    const int on_stack = (lu->x == ship->x && lu->y == ship->y);
    if (on_stack && lu->orders == UNITS_ORDER_SENTRY) {
      lu->orders = UNITS_ORDER_NONE; /* +0x314c = 0 */
    }
  }
}

/*
 * 10be force-board arm 1's coordinate test — DOS `member+0x3144 < 0` (asm
 * 1427:11f0 `CMP byte [BX+0x3144],0x0` / `JGE`), i.e. the member sits in an
 * OFF-MAP bucket instead of on a real tile. Every DOS park is a negative x:
 * (−2,−2) = riding a transport, (−3,−3)/(−4,−4) = the transient parks
 * `FUN_1427_04d6` and 10be's own 101c pre-pass use, and x = nation − 0x14 =
 * that nation's Europe slot. The port has one off-map park and spells it with
 * a positive sentinel (Europe dock 236+n, `ai_euro_in_europe`), so the
 * faithful predicate is "not addressable as a map tile".
 */
static int ai_euro_20e6_member_off_map(const ColonizeTurnContext* ctx, const ColonizeUnit* u) {
  if (!u) {
    return 0;
  }
  if (u->x < 0 || u->y < 0 || ai_euro_in_europe(u->x, u->y)) {
    return 1;
  }
  if (ctx && ctx->map && (u->x >= (int)ctx->map->width || u->y >= (int)ctx->map->height)) {
    return 1;
  }
  return 0;
}

static int ai_euro_20e6_transport_assemble(
  ColonizeTurnContext* ctx,
  int nation_id,
  ColonizeUnit* ship
) {
  if (!ctx || !ctx->units || !ship || !ship->active || ship->id < 0 ||
      ship->id >= COLONIZE_UNITS_MAX || nation_id < 0 || nation_id > 3) {
    return 0;
  }
  if (!units_is_sea(ctx->units, ship->id) || ai_euro_in_europe(ship->x, ship->y)) {
    return 0;
  }
  /* free = 0x5237[type] − +0x3150 (capacity less goods holds AND passengers). */
  int free_holds = units_ship_free_passenger_slots(ctx->units, ship->id);
  if (free_holds <= 0) {
    return 0;
  }
  const int trace = getenv("AI_20E6_BOARD_TRACE") != NULL;
  int boarded = 0;
  /* Slot walk (Leads 2, 2026-09-10): `ui` is an array index — `units_board`,
   * `units_is_sea` and the id-keyed shadow all take `lu->id`. */
  for (int ui = 0; ui < units_slot_end(ctx->units) && free_holds > 0; ++ui) {
    ColonizeUnit* lu = &ctx->units->units[ui];
    if (!lu->active || lu->id == ship->id || lu->nation_id != nation_id ||
        lu->id < 0 || lu->id >= COLONIZE_UNITS_MAX) {
      continue;
    }
    if (lu->aboard_ship_id >= 0 || units_is_sea(ctx->units, lu->id)) {
      continue; /* already in a transport chain / not a stack land member */
    }
    /* A unit in the own colony the ship berths at stands on the ship's tile
     * too (ships berth ON the colony tile), so the tile test is the whole arm. */
    const int on_stack = (lu->x == ship->x && lu->y == ship->y);
    if (!on_stack) {
      continue;
    }
    /*
     * The board predicate — `FUN_1427_10be`, viceroy_unpacked.c raw
     * 8658-8672 (re-anchored 2026-09-24; verified against the .c, not just
     * the asm), asm 1427:11d4-1231. Three arms,
     * and the decompile's `local_4`/`bVar4` shuffle hides that the two
     * force-board arms are mutually exclusive on the SIGN OF x, not chained:
     *
     *   1427:11d4  CMP byte [BX+0x314c],0x1 / JNZ  →  DI = 1     ; the MARK
     *   1427:11e1  CMP DI,1 / SBB AX,AX / NEG AX / MOV local_4,AX ; = !DI
     *   1427:11ed  OR DI,DI / JNZ 1211                            ; marked → done
     *   1427:11f0  CMP byte [BX+0x3144],0x0 / JGE 1211            ; x >= 0 → arm 2
     *   1427:11f6  MOV local_4,DI            ; DI is 0 here, so local_4 = 0:
     *                                        ; entering arm 1 DISARMS arm 2
     *   1427:11f9  AL = ([BX+0x3147] & 0xf) − [BX+0x3144]
     *              CMP AL,0x14 / JNZ 120e    ; not this nation's Europe slot
     *   1427:1208  CMP byte [BX+0x314c],0x1 / JNZ 1211  ; dead (DI==0 ⇒ !=1)
     *   1427:120e  DI = 1                                         ; ARM 1 boards
     *   1427:1211  CMP local_4,0 / JZ 1232
     *   1427:1219  CALLF FUN_13e4_0074(x, y) / OR AX,AX / JZ 1232
     *   1427:1230  DI = 1                                         ; ARM 2 boards
     *
     * `FUN_13e4_0074` (viceroy_unpacked.c:7033) is `ocean_or_high_seas`:
     * `uVar1 = FUN_137f_010e(x,y); return (uVar1 & 0x1f) == 0x19 ||
     * (uVar1 & 0x1f) == 0x1a;` — terrain class 25 (Ocean) / 26 (High Seas),
     * the same predicate `map_tile_is_water` implements (`map_is_ocean_index`,
     * MAP_OCEAN_INDEX / MAP_HIGH_SEAS_INDEX) and the same one the Indian
     * claim table (`colonies_indian_claim_tribe_from`) and the 4cc6 threat
     * ring already use. It was never undecoded — the 20e6 notes simply had
     * not connected it to `ai_is_ocean_hs` / `FUN_281f_0768`.
     *
     * What the two arms MEAN, given the bucket the loop walks: DOS units are
     * linked into per-coordinate buckets (+0x315c prev / +0x315e next,
     * `FUN_1427_0002`/`004a`), and 10be iterates the bucket the ship was in,
     * so every member shares the ship's coordinates. Therefore:
     *   arm 1 fires only when the SHIP is in an off-map bucket, and boards
     *     every member of it that is not resting in its own nation's Europe
     *     slot — i.e. re-attaches units already parked at (−2,−2)/(−3,−3)/
     *     (−4,−4) to this hull when the transport chain is rebuilt;
     *   arm 2 fires only when the ship's TILE is ocean/high seas, and boards
     *     every land member of that tile unconditionally — a land unit can
     *     only be standing on open water because it is riding this ship.
     * Both are therefore invariant repair, not new recruitment: DOS's way of
     * keeping existing passengers attached. At a colony berth DOS's own tile
     * is the (land) colony tile, so neither arm fires there and the mark arm
     * is the only one that recruits — which is why the 2026-09-07e port with
     * the mark arm alone matched the goldens.
     *
     * OpenCol mapping: passengers live in `cargo_ids`/`aboard_ship_id` rather
     * than in a shared sentinel bucket, so the units the two arms re-attach
     * are exactly the ones the `aboard_ship_id >= 0` skip above already keeps
     * attached — the arms are ported for the cases that skip does NOT cover:
     * an unattached unit sitting in a non-Europe off-map park (arm 1), or
     * standing on the ship's open-water tile (arm 2).
     */
    int take = (lu->orders == UNITS_ORDER_SENTRY); /* +0x314c == 1 */
    int arm = 0;
    if (!take) {
      if (ai_euro_20e6_member_off_map(ctx, lu)) {
        /* arm 1: off-map, but not this unit's own Europe slot. */
        if (!ai_euro_in_europe(lu->x, lu->y)) {
          take = 1;
          arm = 1;
        }
      } else if (ctx->map && map_tile_is_water(ctx->map, lu->x, lu->y)) {
        take = 1; /* arm 2: FUN_13e4_0074 — ocean / high seas */
        arm = 2;
      }
    }
    if (!take) {
      continue;
    }
    const ColonizeUnitType* lty = units_type(ctx->units, lu->type_index);
    const int size = lty ? lty->space : 1; /* 0x5238[type] */
    if (size > free_holds || size >= 99) {
      continue;
    }
    /* FUN_1427_10be walks the ship's coordinate bucket. DOS berths on
     * the colony tile; units_board only admits adjacent coordinates. */
    const int same_tile = lu->x == ship->x && lu->y == ship->y;
    const int attached = same_tile ? units_board_stacked(ctx->units, lu->id, ship->id)
                                   : units_board(ctx->units, lu->id, ship->id);
    if (!attached) {
      continue;
    }
    lu->orders = UNITS_ORDER_SENTRY; /* asm 1427:1264 `[BX+0x314c] = 1` */
    free_holds -= size;
    boarded++;
    if (trace) {
      static const char* const arm_name[3] = {"mark", "force:offmap", "force:water"};
      fprintf(
        stderr, "[10be] ship %d n%d assembles unit %d via %s (size %d, free %d left)\n", ship->id,
        nation_id, lu->id, arm_name[arm], size, free_holds
      );
    }
  }
  return boarded;
}

/*
 * FUN_521d_20e6 md:3120-3133: fill the ship's free holds from colony `c`,
 * one 20e6 load pick per hold (a hold is burnt whether or not goods moved).
 * Returns 1 when anything was loaded. Shared by the berth-arrival and the
 * hauler-pickup arms, which had the loop twice.
 */
static int ai_euro_20e6_load_holds(
  ColonizeTurnContext* ctx,
  ColonizeColony* c,
  int nation_id,
  ColonizeUnit* ship,
  int free_holds,
  int trace,
  uint32_t skip_mask
) {
  int loaded = 0;
  /* MOD_AI_IMPROVEMENTS: cargo types in skip_mask read as out of stock, so
   * the pick moves on to the next type without burning a hold. */
  int hidden[COLONIZE_CARGO_COUNT];
  uint32_t hidden_mask = 0;
  /* DOS-LITERAL FUN_521d_20e6 raw 90295: `while (local_d2 != 0 && bVar20)` —
   * bVar20 is the prologue seed (raw 88556-88573): a Man-O-War never loads
   * goods, a Frigate / Privateer only under the seed's narrowings. port_bugs.md #818. */
  if (!ai_euro_20e6_type_gate_no_manowar(ctx, ship, ai_euro_20e6_dos_type(ctx->units, ship))) {
    return 0;
  }
  if (ai_euro_improved(ctx, nation_id) && ctx->col1_ok && ctx->col1) {
    skip_mask |= ctx->col1->nation[nation_id].boycott_bitmap; /* #1982: no boycotted goods aboard */
  }
  while (free_holds > 0) {
    const int g = ai_euro_20e6_load_pick(ctx, c, nation_id, 1);
    if (g < 0) {
      break; /* md:3122-3123: iStack_d2 = 0 */
    }
    if ((skip_mask & ~hidden_mask) & (1u << g)) {
      hidden[g] = c->stock[g];
      c->stock[g] = 0;
      hidden_mask |= 1u << g;
      continue;
    }
    int qty = (int)c->stock[g];
    if (qty > 100) {
      qty = 100; /* md:3126-3129 */
    }
    const int moved =
      (qty > 0) ? colonies_transfer_to_unit(ctx->colonies, c->id, ctx->units, ship->id, g, qty)
                : 0;
    if (moved > 0) {
      loaded = 1;
    }
    if (trace || getenv("AI_20E6_LOAD_TRACE")) {
      fprintf(
        stderr, "[load] ship %d n%d colony %d cargo %d qty %d moved %d free %d\n", ship->id,
        nation_id, c->id, g, qty, moved, free_holds
      );
    }
    free_holds -= 1; /* md:3133: DOS burns the hold either way */
  }
  for (int g = 0; g < COLONIZE_CARGO_COUNT; ++g) {
    if (hidden_mask & (1u << g)) {
      c->stock[g] = hidden[g];
    }
  }
  return loaded;
}

/*
 * FUN_521d_20e6 own-colony ARRIVAL block for ships (md:2996-3138), the ship
 * twin of the wagon sequence shipped 2026-09-06f.
 *
 * Structure, from the raw. The gate at md:1691 (doc 1698-1700) is the fork
 * that decides whether 20e6 enters its normal band (LAB_003558: the delivery
 * tallies + delivery matrix + 4393 work-queue peel + the 8-dir wander) or the
 * arrival block first:
 *
 *   bVar10 = unit type;
 *   if ( capacity_table[type*0xe + 0x5237] == 0        // no cargo holds
 *        || iStack_2e != 0                            // NOT at own colony
 *        || ( (type < 0xd || 0x12 < type)             // land hauler …
 *             && unit+0x314a != uStack_62 ) )         // … not bound here
 *     goto LAB_003558;                                // normal band
 *   … arrival block (md:2996-3138) …
 *   goto LAB_003558;                                  // then the normal band
 *
 * So for a SHIP (type 0x0d..0x12) the third clause can never hold: a ship
 * with holds standing at an own colony ALWAYS runs the arrival block, and the
 * delivery matrix then scores the hull the arrival block just rebuilt. That
 * settles the precedence question the 06d note left open: at an own-colony
 * berth the dump+load runs FIRST and the delivery matrix routes the NEW
 * cargo; "delivery matrix first" only ever described a ship away from berth.
 *
 * The block itself:
 *   md:2991-2997  clear act_state 1 on the berth tile's units (LIVE since
 *                  2026-09-07e — the +0x314c channel is the
 *                  the real +0x314c byte)
 *   md:2999-3001  bind colony uStack_62 / nation uStack_e6
 *   md:3002-3007  while (holds_occupied) { g = pull hold 0 (8cdc compacts
 *                  and stashes qty in 0x8dc4); colony stock[g] += qty; }
 *                  — UNCONDITIONAL: every hold, every cargo type, no ship /
 *                  cargo exception, and no "colony is short of it" test.
 *   md:3008-3011  ships only: unit+0x314a = 0xff (drop the last-loaded-at
 *                  latch the delivery matrix reads) and colony+0x8f = 0
 *                  (cargo_idle_turns).
 *   md:3012-3016  iStack_d2 = capacity − holds_occupied (0 after the dump,
 *                  so = capacity); wagons clamp to 1.
 *   md:3052-3131  the LOAD matrix (ai_euro_20e6_load_pick, ported 06e), one
 *                  cargo per free hold, qty = min(stock, 100).
 *   md:3127-3131  a load latches unit+0x314a = colony for ships.
 *
 * Both formerly-unmodelled arms of this block are live:
 *   - md:3018-3023 "cower in port" (2026-09-07): +0x315a is the COL1
 *     `col1_counter16` byte, save-round-tripped since 2026-09-07c.
 *   - md:3024-3051: the passenger-board MARK scan. It only stamps
 *     act_state = 1 and debits the hold budget; the physical boarding is
 *     FUN_1427_10be at LAB_3558, ported as
 *     ai_euro_20e6_transport_assemble and called from the tail of this
 *     function (DOS's fall-through into 0x3558). See that function's header
 *     for the asm control-flow proof that mark and assembly are one act.
 *
 * Returns the colony id the ship berthed at (dump attempted), else −1.
 */
static int ai_euro_20e6_ship_berth_arrival(
  ColonizeTurnContext* ctx,
  int nation_id,
  ColonizeUnit* ship,
  int* out_cowered
) {
  if (!ctx || !ctx->units || !ctx->colonies || !ship || !ship->active || ship->id < 0 ||
      ship->id >= COLONIZE_UNITS_MAX) {
    return -1;
  }
  /* md:1691 first clause: capacity_table[type] == 0 → no arrival block. */
  const int holds = units_goods_hold_count(ctx->units, ship->id);
  if (holds <= 0) {
    return -1;
  }
  const int trace = getenv("AI_20E6_SHIP_DUMP_TRACE") != NULL;
  if (trace) {
    fprintf(
      stderr, "[shipdump] enter ship %d n%d at (%d,%d) holds %d\n", ship->id, nation_id,
      ship->x, ship->y, holds
    );
  }
  ColonizeColony* c = NULL;
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    ColonizeColony* cand = &ctx->colonies->colonies[i];
    if (!cand->active || cand->nation_id != nation_id) {
      continue;
    }
    /* iStack_2e == 0: standing at own colony uStack_62. Exact ship-tile
     * == colony-tile compare, the same test the 06e load block uses. */
    if ((ship->x != cand->x || ship->y != cand->y)) {
      continue;
    }
    c = cand;
    break;
  }
  if (!c) {
    return -1;
  }
  /*
   * Raw 2991-2997 (asm 0x30a7-0x30d5): before anything else, walk the berth
   * tile's stack and clear every stale act_state == 1 board mark, so this
   * act's scan re-decides from scratch. DOS iterates the ship's own tile; the
   * ship berths ON the colony tile (exact compare above), so it is the same
   * stack.
   */
  ai_euro_20e6_clear_stale_board_marks(ctx, nation_id, ship);
  /* Raw 90230-90238: DOS's riders are members of the berth tile's chain, so
   * the same walk clears their act 1 too; only the units the mark scan below
   * picks again are re-boarded by FUN_1427_10be (raw 8658-8676: act 0 on a
   * land tile stays put). The port keeps riders in cargo_ids, so put them on
   * the colony tile first; the scan and transport_assemble then treat them
   * like any other unit standing there. */
  if (ship->cargo_count > 0) {
    /* No occupancy refresh: the hull already marks this tile occupied. */
    (void)units_disembark_all(ctx->units, ship->id, ship->x, ship->y);
  }

  /* md:3002-3007: dump every hold into the colony, unconditionally.
   * MOD_AI_IMPROVEMENTS #1883 (not DOS): an improved hull keeps its tools
   * when this colony is not short of them and another is (a founding drop
   * left 200 tools in a pop 2 colony while Isabella banked 312 hammers);
   * the delivery matrix below then routes them. Re-tested per hold (#1897):
   * a short colony takes lots only until its build is covered. */
  int dumped = 0;
  uint32_t dumped_types = 0;
  for (;;) {
    const bool keep_tools = ai_euro_colony_tools_short(ctx, nation_id, c) == 0 &&
                            ai_euro_supply_wanted_elsewhere(ctx, nation_id, c, COLONIZE_CARGO_TOOLS);
    /* #1924: muskets likewise (discard t332: 400 muskets dumped on San Juan
     * overflowed its warehouse while twelve colonies had none). */
    const bool keep_muskets = ai_euro_colony_muskets_short(ctx, nation_id, c) == 0 &&
                              ai_euro_supply_wanted_elsewhere(ctx, nation_id, c, COLONIZE_CARGO_MUSKETS);
    /* #1933: other cargo stays aboard unless this colony wants it (discard
     * t72: Quebec's 96 Rum, loaded for Europe, went ashore with a tools drop
     * at Guadeloupe and 22 spoiled). */
    const bool improved = ai_euro_improved(ctx, nation_id);
    int hold = -1;
    for (int h = 0; h < units_goods_hold_count(ctx->units, ship->id); ++h) {
      const int hg = ship->hold_goods_type[h];
      const int amt = units_hold_amount(ctx->units, ship->id, h);
      if (amt > 0 && !(keep_tools && hg == COLONIZE_CARGO_TOOLS) &&
          !(keep_muskets && hg == COLONIZE_CARGO_MUSKETS) &&
          !(improved && hg != COLONIZE_CARGO_TOOLS && hg != COLONIZE_CARGO_MUSKETS &&
            !ai_euro_colony_wants_cargo(ctx, c, hg, amt))) {
        hold = h;
        break;
      }
    }
    if (hold < 0) {
      break;
    }
    const int g = ship->hold_goods_type[hold];
    const int moved =
      colonies_transfer_from_unit(ctx->colonies, c->id, ctx->units, ship->id, hold, NULL);
    if (moved <= 0) {
      break; /* warehouse refused (OpenCol-only clamp) — do not spin */
    }
    dumped += moved;
    dumped_types |= 1u << g;
    if (trace) {
      fprintf(
        stderr, "[shipdump] ship %d n%d colony %d dump cargo %d qty %d\n", ship->id,
        nation_id, c->id, g, moved
      );
    }
  }

  /* md:3008-3011: ships drop the +0x314a bind and zero colony +0x8f. */
  ai_euro_20e6_origin_set(ship, -1);
  c->cargo_idle_turns = 0;

  /*
   * Raw 3018-3023 "cower in port" (2026-09-07): a cargo ship no bigger than a
   * Merchantman (type <= 0xe) at a colony flagged NEARBY_FRIGATE
   * (+0x1b bit 0x02) bumps its +0x315a counter and parks (orders 0x43,
   * LAB_5899) until the counter reaches 10 − hold capacity (Caravel 8 beats,
   * Merchantman 6). The cower has no reset of its own, but the byte is
   * shared: the Europe departure writes the voyage turns (FUN_48d3_0346 raw
   * 77751) and the lane counts them down to 0, so the wait re-arms after
   * every crossing; 465b's failed-move tail (LAB_0bd1, raw 75832-75840) adds
   * 1 per refused step (0 past 0x13), and the repair timer presets it.
   * The park skips boarding and the load matrix. +0x315a is the COL1
   * `col1_counter16` byte (unit record offset 0x16), save-round-tripped since
   * 2026-09-07 — the counter survives save/load as in DOS.
   */
  const int arrival_dos_type = ai_euro_20e6_dos_type(ctx->units, ship);
  if ((c->ai_flags & COLONIZE_COLONY_AI_NEARBY_FRIGATE) != 0 && arrival_dos_type <= 0x0e) {
    if (ship->col1_counter16 < 255) {
      ship->col1_counter16++;
    }
    if (ship->col1_counter16 < 10 - holds) {
      if (out_cowered) {
        *out_cowered = 1;
      }
      if (trace) {
        fprintf(
          stderr, "[shipdump] ship %d n%d cowers at colony %d (count %d < %d)\n", ship->id,
          nation_id, c->id, ship->col1_counter16, 10 - holds
        );
      }
      return c->id;
    }
  }

  /* md:3012-3016 + 3052-3131: free = capacity − holds_occupied, then the
   * DOS LOAD matrix one cargo per free hold. The riders were put ashore
   * above, so the budget charges none; the scan below re-debits the ones it
   * re-marks, as DOS's clear+re-mark round trip does. */
  int loaded = 0;
  int free_holds = ai_euro_20e6_ship_hold_budget(ctx->units, ship);

  /*
   * Raw 3024-3051 passenger-board MARK scan (2026-09-07; reworked to the
   * literal mark-then-assemble 2026-09-07e). Gate: type gate bVar7 and
   * unit+0x3148 bit 0x20 clear. DOS walks the colony-tile stack while
   * DS:0x1734[nation] < 0x19 and marks members act_state = 1, debiting the
   * ship's hold budget by the member's 0x5238 size. It does NOT board here:
   * the budget it leaves is what the load matrix below may fill with goods,
   * and FUN_1427_10be (ai_euro_20e6_transport_assemble, called at the tail of
   * this function = DOS's 0x3558 fall-through) then boards exactly the
   * reserved remainder. Eligible: an armed land unit (0x5236 combat > 1,
   * orders byte not 'G'/'A') on a stance-0 continent; a Pioneer (type 2)
   * unless the ship's composite priority (iStack_14, FUN_521d_0600) is 0 on a
   * non-0 stance continent. After the scan DOS zeroes 0x1734[nation]
   * (:81295) — the only reset the counter has.
   */
  if (ai_euro_20e6_457e_type_gate(ctx, ship, arrival_dos_type) &&
      (ship->col1_flags15 & AI_EURO_F3148_SPARE) == 0) {
    const int cid = ctx->map ? map_continent_id_at(ctx->map, c->x, c->y) : -1;
    const int stance = ai_euro_continent_stance_at(nation_id, cid);
    const int turn = (ctx->turn_number && *ctx->turn_number) ? (int)*ctx->turn_number : 0;
    const ColonizeWorld pw = world_from_turn_ctx(ctx);
    const int ship_prio = ai_goals_composite_unit_priority_w(&pw, nation_id, ship->x, ship->y, arrival_dos_type, ship->profession, turn, colonies_count_for_nation(ctx->colonies, nation_id));
    /* asm 521d:31f1-32f2: the colony tile's chain, FUN_281f_02ee head
     * (+0x315c) then FUN_281f_02e4 next (+0x315e), newest arrival first —
     * not slot order. */
    for (int lid = units_tile_head_id_at(ctx->units, c->x, c->y); lid >= 0;
         lid = units_tile_chain_next_id(ctx->units, lid)) {
      if (ai_euro_s_0a60_work_registered[nation_id] >= 0x19) {
        break;
      }
      ColonizeUnit* lu = units_get(ctx->units, lid);
      if (!lu || !lu->active || lu->nation_id != nation_id || lu->aboard_ship_id >= 0 ||
          lu->id == ship->id || lu->id < 0 || lu->id >= COLONIZE_UNITS_MAX) {
        continue;
      }
      if (lu->x != c->x || lu->y != c->y) {
        continue;
      }
      const int lt = ai_euro_20e6_dos_type(ctx->units, lu);
      if (lt < 0 || (lt >= 0x0d && lt <= 0x12)) {
        continue;
      }
      const ColonizeUnitType* lty = units_type(ctx->units, lu->type_index);
      const int space = lty ? lty->space : 1;
      if (space > free_holds || space >= 99) {
        continue;
      }
      int mark = 0;
      const int oc = lu->col1_ai_plan; /* +0x314b */
      if (ai_euro_20e6_type_combat(lt) > 1 && oc != 'G' && oc != 'A' && stance == 0) {
        mark = 1;
      }
      if (lt == 0x02) {
        if (ship_prio == 0 && stance != 0) {
          continue; /* raw goto 32e3 */
        }
        mark = 1;
        /* MOD_AI_IMPROVEMENTS #1887 (not DOS): a Pioneer with tools boards
         * only when its land mass has more Pioneers than open jobs and
         * another has fewer. */
        if (ai_euro_improved(ctx, nation_id) && lu->tools >= UNITS_EQUIP_TOOLS_STEP) {
          int fx = 0;
          int fy = 0;
          mark = ai_euro_pjob_open_on(ctx, nation_id, cid) < ai_euro_pioneers_on(ctx, nation_id, cid) &&
                 ai_euro_pioneer_ferry_dest(ctx, ship, nation_id, false, &fx, &fy);
        }
      }
      /* MOD_AI_IMPROVEMENTS #1880 (not DOS): DOS never ships a Colonist out of
       * a colony; with no colony on this land mass wanting it, take it. */
      if (lt == 0 && lu->profession != UNITS_JOB_CONVERT && ai_euro_colonist_ferry_wanted(ctx, nation_id, cid)) {
        mark = 1;
      }
      if (mark) {
        /* md:3046-3050: act_state = 1, iStack_d2 -= 0x5238[type]. */
        lu->orders = UNITS_ORDER_SENTRY; /* +0x314c = 1 */
        free_holds -= space;
        if (trace) {
          fprintf(
            stderr, "[shipdump] ship %d n%d MARKS unit %d (type 0x%02x space %d)\n",
            ship->id, nation_id, lu->id, lt, space
          );
        }
      }
    }
    ai_euro_s_0a60_work_registered[nation_id] = 0; /* :81295 */
  }

  /* MOD_AI_IMPROVEMENTS (pt7d): a hull does not take back what it just
   * unloaded here. DOS reloads it and the origin latch sends it to another
   * colony, which does the same (a Dutch hull ferried 100 horses, furs, rum
   * and cloth between (5,20) and (6,16) every turn, never selling). */
  const uint32_t reload_skip = ai_euro_improved(ctx, nation_id) ? dumped_types : 0;
  if (ai_euro_20e6_load_holds(ctx, c, nation_id, ship, free_holds, trace, reload_skip)) {
    loaded = 1;
  }
  /* md:3127-3131: the ship arm latches the source colony in +0x314a, which
   * the delivery matrix below then skips (md:2055). */
  if (loaded) {
    ai_euro_20e6_origin_set(ship, c->id);
  }
  /*
   * asm 0x354e → 0x3558 → 0x3609: the arrival block falls out of the load
   * loop straight into LAB_3558, whose first call is FUN_1000_8b10
   * (= FUN_1427_10be) on this ship. Everything the scan above marked boards
   * here, in the same act, into the space the load matrix left free.
   */
  (void)ai_euro_20e6_transport_assemble(ctx, nation_id, ship);
  /* asm 0x3693: FUN_1000_8b38 (040c) relinks the -2 chain on the ship's own tile. */
  units_tile_stack_ship_relink(ctx->units, ship->id, false);
  if (trace) {
    fprintf(
      stderr, "[shipdump] ship %d n%d colony %d dumped %d loaded %d\n", ship->id, nation_id,
      c->id, dumped, loaded
    );
  }
  return c->id;
}

/*
 * The arrival block's two exits (raw 90371 / 90373): cower -> plan 'C' +
 * LAB_5899 stay (returns 1), else `goto LAB_3558`, whose 0920 park + 0d38
 * counts (raw 89412-89423) snapshot `band` and whose shore unload scan (raw
 * 89440-89612) runs before any local_6 gate. Returns 2 when the hull is
 * gone, else 0; `*ship` is re-fetched after an unload.
 */
static int ai_euro_20e6_berth_exit(
  ColonizeTurnContext* ctx, int nation_id, ColonizeUnit** ship, int cowered,
  AiEuroShipBandCounts* band, int* mask
) {
  if (cowered) {
    /* Raw 90373: +0x314b = 'C', then LAB_5899 / 589e stay (orders 5 or 6),
     * which the 5a78 tail leaves alone (america2 resync 203). */
    (*ship)->col1_ai_plan = 0x43;
    ai_euro_20e6_stay_tail_589e(*ship);
    return 1;
  }
  *mask = ai_euro_20e6_unload_mask_snapshot(ctx, *ship, nation_id, band);
  const int sid = (*ship)->id;
  if (*mask != 0 && ai_euro_20e6_unload_by_mask(ctx, *ship, nation_id, *mask) > 0) {
    *ship = units_get(ctx->units, sid);
    if (!*ship || !(*ship)->active) {
      return 2;
    }
    (*ship)->moves = 0;
  }
  return 0;
}

/* Raw 2996-3138 precedes every local_6 (`plan == 't' || 'i'`) gate. A
 * tasked hull therefore still dumps, reserves/assembles passengers, and
 * reloads at its own berth, then cowers or runs the LAB_3558 unload like an
 * untasked one; only the colony-sail pick (raw 89614) and the dock demand
 * (raw 89726) are local_6-gated, so LAB_457e then returns it to its stored
 * goal. Returns 1 when the hull is gone. */
int ai_euro_20e6_tasked_ship_berth_arrival(
  ColonizeTurnContext* ctx, int nation_id, ColonizeUnit* ship,
  AiEuroShipBandCounts* out_band, int* out_mask
) {
  if (!ai_euro_20e6_ship_dump_enabled()) {
    return 0;
  }
  int cowered = 0;
  if (ai_euro_20e6_ship_berth_arrival(ctx, nation_id, ship, &cowered) < 0) {
    return 0;
  }
  AiEuroShipBandCounts band = {0};
  int mask = 0;
  const int gone = ai_euro_20e6_berth_exit(ctx, nation_id, &ship, cowered, &band, &mask) == 2;
  if (!cowered && out_band && out_mask) {
    *out_band = band;
    *out_mask = mask;
  }
  return gone;
}

/*
 * FUN_521d_20e6 ship band entry: own-colony arrival (dump + load matrix),
 * the hold-cargo delivery matrix and its sell tail, then the 4393 work-queue
 * peel. Hull test is DOS's own (md:1691: nonzero hold capacity), not a name
 * list. Peace only — the war arms own idle ships at war.
 * Returns 1 if a course was set or the beat was claimed at a berth.
 */
int ai_euro_try_ship_trade_haul(
  ColonizeTurnContext* ctx,
  int nation_id,
  ColonizeUnit* ship
) {
  return ai_euro_try_ship_trade_haul_snapshot(ctx, nation_id, ship, -1, NULL, NULL, NULL);
}

int ai_euro_try_ship_trade_haul_snapshot(
  ColonizeTurnContext* ctx, int nation_id, ColonizeUnit* ship, int stack_other,
  int* out_delivery_type, AiEuroShipBandCounts* out_band, int* out_mask
) {
  if (!ctx || !ctx->units || !ctx->map || !ctx->colonies || !ship || !ship->active) {
    return 0;
  }
  if (ai_euro_in_europe(ship->x, ship->y)) {
    return 0;
  }
  /*
   * DOS md:1691 gate, first clause: `capacity_table[type*0xe + 0x5237] == 0`.
   * That is the ONLY hull test FUN_521d_20e6 applies before the arrival block
   * and the delivery band — any unit type 0x0d..0x12 (Caravel..Man-O-War) with
   * a nonzero hold capacity runs both. The port used to gate this whole
   * function on `ai_euro_is_cargo_ship_kind` (Caravel/Merchantman/Galleon),
   * which left a Privateer's capture loot (FUN_5fef_0352 hands the winner the
   * loser's holds, viceroy_overlays.c:85035-85050) with no DOS consumer at
   * all. Widened to the DOS shape 2026-09-18; the 4393 work-queue peel below
   * keeps the narrower hull test, see its call site.
   */
  if (!units_is_sea(ctx->units, ship->id)) {
    return 0;
  }
  if (units_goods_hold_count(ctx->units, ship->id) <= 0) {
    return 0;
  }
  /*
   * DOS own-colony ARRIVAL block (md:1691 gate + md:2996-3138) runs BEFORE
   * everything below — see ai_euro_20e6_ship_berth_arrival for the fork decode.
   * It sits above the has_tools/has_cap early-out on purpose: DOS's gate asks
   * only "has holds && at own colony", so a hull with no haul cargo and no
   * free slot still dumps. The cargo flags below are therefore computed on the
   * post-arrival hull.
   */
  int cowered = 0;
  const int berthed_at = ai_euro_20e6_ship_dump_enabled()
                           ? ai_euro_20e6_ship_berth_arrival(ctx, nation_id, ship, &cowered)
                           : -1;
  /*
   * The arrival block ends in `goto LAB_3558` (raw 90371), so a berthed hull
   * runs the same LAB_3558 band as a hull at sea: 0920 park + 0d38 counts
   * (raw 89412-89423), the shore unload scan (raw 89440-89612) and the
   * colony-sail pick (raw 89614-89711), all BEFORE the 89725 dock demand.
   * The port ran that band only off-berth (ai_euro_20e6_ship_dos); at the
   * berth the hull fell to the 4d2e wander with its riders still aboard
   * (America seed-100 save 62: Roanoke's Merchantman carrying a Soldier
   * wandered NW where DOS picks Barbados and sails five tiles south).
   */
  if (berthed_at >= 0) {
    AiEuroShipBandCounts band = {0};
    int berth_mask = 0;
    if (ai_euro_20e6_berth_exit(ctx, nation_id, &ship, cowered, &band, &berth_mask) != 0) {
      return 1;
    }
    if (out_band && out_mask) {
      *out_band = band;
      *out_mask = berth_mask;
    }
    stack_other = band.stack_other; /* local_a8, pre-unload (raw 89412-89413) */
    const int urgency = ai_euro_0a60_work_registered(nation_id);
    int cx = 0;
    int cy = 0;
    if (ai_euro_pioneer_ferry_dest(ctx, ship, nation_id, true, &cx, &cy) || /* #1887 */
        ai_euro_preacher_ferry_dest(ctx, ship, nation_id, &cx, &cy)) {     /* #1968 */
      ship->col1_ai_plan = 0x34;
      ai_euro_set_goto(ship, AI_EURO_ACT_GOAL, cx, cy);
      return 2;
    }
    if (band.stack_other > 0 &&
        (band.civilians != 0 ||
         ((band.pioneers != band.stack_other || urgency > 0x18) && berth_mask == 0)) &&
        ai_euro_20e6_colony_sail_pick(
          ctx, ship, nation_id, band.military, band.pioneers_before_fold, urgency, &cx, &cy
        )) {
      ship->col1_ai_plan = 0x34; /* -> 27f5 -> 20c6 with DX = '4' */
      ai_euro_set_goto(ship, AI_EURO_ACT_GOAL, cx, cy);
      return 2;
    }
  }
  /* An own-colony berth loads its cargo before the 89725 dock-demand test.
   * 1537→1538: the Dutch Merchantman loads 22 Furs, then sets its Europe
   * course to collect the land unit waiting at the dock. */
  if (berthed_at >= 0 && ai_euro_20e6_europe_dock_demand(ctx, ship, nation_id, stack_other)) {
    return 2;
  }
  /* At an own berth DOS 0920 selects the hull and boarded members at
   * (-2,-2) before 0d38 counts them; unboarded units standing beside the
   * hull stay outside this carrier stack (1544 fresh DOS Scout case). */
  if (stack_other < 0) {
    stack_other = ship->cargo_count;
  }
  const int has_cap = ai_euro_unit_hold_has_capacity(ctx->units, ship);
  /* No early-out for a full hull of non-haul goods: DOS raw 2166-2168
   * (`capacity == holds_occupied || 1 < holds_occupied` -> LAB_3fa6) sails it
   * home (America seed-100 save 32: Caravel full of sugar + furs -> 'E'). */

  /*
   * (The port-only "adjacent short coastal colony + haul cargo -> unload" arm
   * that stood here was deleted 2026-09-18. DOS has no per-cargo "colony is
   * short of this" unload in FUN_521d_20e6 — the arrival block dumps the whole
   * hull unconditionally (md:3002-3007) and the delivery matrix (raw
   * 2047-2139) picks the destination. The arm was already unreachable with
   * AI_20E6_SHIP_DUMP on, because the berth arrival above fires for exactly
   * the hull/colony pairs it tested. `ai_euro_colony_haul_cargo_short` went
   * with it as its only caller.)
   */

  /*
   * On an own coastal colony with a free hold → the DOS load matrix
   * (ai_euro_20e6_load_pick, md:3059-3134): one cargo per free hold, DOS
   * weights, until the hull is full or the matrix declines. Replaces the
   * port's own TOOLS/LUMBER/ORE/MUSKETS/HORSES/FOOD ladder (and its
   * food_short-first reorder), which had no DOS reading.
   *
   * FALLBACK ONLY. With AI_20E6_SHIP_DUMP on (the default) the arrival block
   * at the top of this function has already run the DOS pair — the raw
   * 3002-3007 dump sweep and then this same matrix on the emptied hull — so
   * berthed_at >= 0 and this block is dead. It survives verbatim as the
   * AI_20E6_SHIP_DUMP=0 path: the 06e empty-hull gate substitution, which
   * stood in for the dump precondition by simply refusing to score a
   * part-loaded hull (DOS state the matrix never sees, because DOS empties it
   * first).
   * Berth test is an exact ship-tile == colony-tile compare (see the loop).
   */
  if (berthed_at < 0 && has_cap &&
      ai_euro_hauler_free_holds(ctx->units, ship) ==
        units_goods_hold_count(ctx->units, ship->id)) {
    for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
      ColonizeColony* c = &ctx->colonies->colonies[i];
      if (!c->active || c->nation_id != nation_id) {
        continue;
      }
      if ((ship->x != c->x || ship->y != c->y)) {
        continue;
      }
      int loaded = 0;
      /* iStack_d2 = hold capacity − holds_occupied (md:3020-3023), less the
       * hull the port's persistent passengers hold (see
       * ai_euro_20e6_ship_hold_budget). */
      int free_holds = ai_euro_20e6_ship_hold_budget(ctx->units, ship);
      if (ai_euro_20e6_load_holds(ctx, c, nation_id, ship, free_holds, 0, 0)) {
        loaded = 1;
      }
      /*
       * Raw 3134-3138: the ship arm (iStack_34 != 0) latches the source colony
       * in unit byte +0x314a — exactly the colony the delivery matrix then
       * skips. (The land arm sets +0x3158 = 1 instead, the village-errand byte
       * 47b9 reads; wagons do not come through here.)
       */
      if (loaded) {
        ai_euro_20e6_origin_set(ship, c->id);
      }
      break;
    }
  }

  int cx = 0;
  int cy = 0;
  /*
   * FUN_521d_20e6 md:2044-2139. Delivery cargo aboard (Horses / Trade Goods /
   * Tools / Muskets) → the DOS matrix owns the destination outright: 20e6 is
   * the per-unit mover; a matrix that rejects every colony runs the sell
   * tail (md:2140-2163) and then falls through to the 4393 peel with the
   * emptied hull, exactly as DOS does. Without such cargo DOS never enters
   * this block at
   * all (`-1 < iStack_44`), so the 4393 work-queue peel and the short-colony
   * haul keep owning FOOD/LUMBER/ORE runs.
   */
  int tally[COLONIZE_CARGO_COUNT];
  const int max_type = ai_euro_20e6_delivery_tallies(ctx, ship, tally);
  /* LAB_521d_3558 local_44: tallied on the post-arrival hull (America
   * seed-100 save 44: the Dutch Merchantman dumps muskets/tools/trade goods
   * at New Amsterdam, reloads 27 sugar, and the 457e spare-hull arm then sees
   * local_44 = -1 and sails it home from the berth). */
  if (out_delivery_type) {
    *out_delivery_type = max_type;
  }
  int have_dest = 0;
  if (max_type >= 0) {
    have_dest =
      ai_euro_20e6_delivery_colony_pick(ctx, ship, nation_id, tally, max_type, &cx, &cy);
    if (!have_dest && ai_euro_improved(ctx, nation_id)) {
      /* MOD_AI_IMPROVEMENTS #1901 (not DOS): no sale where the hull stands.
       * With no colony for its supplies it sails home and sells at the dock
       * (2+ holds go home below anyway; this also takes a lone hold). */
      (void)ai_euro_20e6_3fa6_sail_home(ctx, ship, nation_id);
      return 2;
    }
    if (!have_dest) {
      /*
       * Raw 2140-2163 sell tail: no colony will take the delivery cargo, so
       * the hold is dumped for gold. DOS then falls straight through to
       * LAB_004393 with an empty hull (the `bVar10 = holds_occupied` gate
       * right after the loop cannot fire once it has been zeroed), so the
       * work-queue peel below owns the now-empty ship this same beat.
       */
      (void)ai_euro_20e6_delivery_sell_tail(ctx, ship, nation_id);
    }
  }
  /*
   * Raw 2166-2168 (doc 2173-2175) — the arrival block's own consumer. Once the
   * delivery matrix has had its say DOS re-reads holds_occupied:
   *
   *   bVar10 = unit+0x3150;
   *   if (capacity_table[type] == bVar10 || 1 < bVar10) goto LAB_003fa6;
   *
   * and LAB_003fa6 is `FUN_1000_94da(param_2)` = FUN_291f_02ea →
   * FUN_48d3_015e, the expanding-ring hunt for a High Seas tile that stamps
   * orders 0x45 (resolved in this file's 47b9/457e symbol table). So a ship
   * that leaves the berth laden sails for Europe and never reaches
   * LAB_004393's work-queue peel; return 2 = the act ends (5a78).
   *
   * Without this the dump+load could park the ship at its own berth forever
   * (the 06e/06f oscillation class); the gate is DOS's own answer to it.
   *
   * Unscoped 2026-09-07 to the DOS shape: the gate keys off holds_occupied
   * for EVERY untasked ship reaching this point (DOS guards the whole band
   * with `uStack_b6 != 0` at LAB_003558 entry — an empty hull skips to 4393
   * directly, which `occupied > 1 || occupied == capacity` preserves). A
   * ship carrying 2+ holds of non-delivery cargo now sails for Europe
   * instead of taking a queue tip, exactly as DOS routes it.
   */
  if (!have_dest) {
    const int capacity = units_goods_hold_count(ctx->units, ship->id);
    const int occupied = capacity - ai_euro_hauler_free_holds(ctx->units, ship);
    if (occupied > 1 || (capacity > 0 && occupied == capacity)) {
      /* LAB_003fa6 -> 5a78: the course for Europe, hit or miss. */
      (void)ai_euro_20e6_3fa6_sail_home(ctx, ship, nation_id);
      return 2;
    }
  }
  /* FUN_521d_20e6 raw 89877-89878: the work queue requires local_a8 == 0.
   * A hull that unloaded earlier still uses its band-entry stack count. */
  if (!have_dest && stack_other != 0) {
    return 0;
  }
  if (!have_dest) {
    /*
     * Queue tip only (2026-09-07): the OpenCol-only nearest-short-coastal-colony
     * fallback is retired — DOS has no such scan. An empty queue drops the
     * ship to LAB_457e's arms (HS cadence / Europe export / explore band),
     * exactly where the dispatcher chain sends a declined ship here.
     *
     * The hull test is the pick's own (OVL14 0x43ab-0x43d1: 0x0d <= type <=
     * 0x12 and bVar20 || bVar7). A Man-O-War with an odd array index or the
     * nation's only Man-O-War passes on bVar7 and takes military slots
     * (DOSBox independence-seed-100 4->5: the crown's new MoW 109 heads for
     * Bahia with plan '5' instead of hunting the Dutch Galleon).
     */
    if (!ai_euro_4393_work_queue_haul_pick(
          ctx, nation_id, ship->x, ship->y, ship, &cx, &cy
        )) {
      return 0;
    }
  }
  /* -> 27f5 -> 20c6: the destination is the colony itself. The delivery
   * matrix commits with DX = 'P' (raw 89821-89824, OVL14 0x42dd); the
   * LAB_4567 queue tip (raw 89927-89929) with DX = '5' (OVL14 0x4574). */
  ship->col1_ai_plan = have_dest ? 0x50 : 0x35;
  ai_euro_set_goto(ship, AI_EURO_ACT_GOAL, cx, cy);
  return 1;
}


/*
 * FUN_48d3_0002 (raw 77563-77588) for an AI hull: the shared 1-2 turn roll
 * (its FUN_281f_04ca(DS:0x83a6) reseed, raw 77571, is inside
 * europe_voyage_turns_roll) over the nation's hull tally DS:0x9418 and
 * Magellan. The second argument is the New World x of the crossing
 * (port_bugs.md #1019).
 */
static int ai_euro_lane_voyage_turns(ColonizeTurnContext* ctx, int nation_id, int new_world_x) {
  const bool magellan = ctx->col1_ok && ctx->col1 &&
    founding_fathers_nation_has(ctx->col1, nation_id, FF_FERDINAND_MAGELLAN);
  return europe_voyage_turns_roll(
    ctx->rng, magellan, turn_voyage_ship_count(ctx, nation_id), new_world_x
  );
}

/* Hop a parked hull (and its passengers) to another off-map slot. */
static void ai_euro_lane_move(ColonizeTurnContext* ctx, ColonizeUnit* ship, int x, int y) {
  const int ox = ship->x;
  const int oy = ship->y;
  ship->x = x;
  ship->y = y;
  units_occupancy_notify_moved(ctx->units, ox, oy, x, y);
  ai_euro_sync_aboard_cargo_xy(ctx->units, ship);
}

/*
 * AI High Seas -> Europe crossing, DOS-LITERAL FUN_48d3_007a (raw
 * 77592-77632): a hull standing on a High Seas tile records it as its
 * landfall (+0x314d/e and the nation's -0x77c6/-0x77c5 copy), takes FUN_48d3_0002's 1-2
 * turn roll into +0x315a and is parked on the eastbound lane n - 0x0c
 * (244+n). ai_euro_europe_lane_tick walks it to the dock (port_bugs.md #1056;
 * it used to arrive instantly). Without this gate the sail target
 * re-resolves every act and the ship wiggles on the sealane forever.
 */
int ai_euro_ship_enter_europe(ColonizeTurnContext* ctx, ColonizeUnit* ship) {
  if (!ctx || !ctx->map || !ctx->units || !ship ||
      !map_tile_is_high_seas(ctx->map, ship->x, ship->y)) {
    return 0;
  }
  const int ox = ship->x;
  const int oy = ship->y;
  const int n = ship->nation_id;
  /* The mover (FUN_465b_0000 raw 76484, FUN_479b_0972 raw 77099) makes the
   * hull the current unit DS:0x5392 before FUN_291f_0208 -> 007a. Nothing
   * clears it until the human's Move Pieces entry, so the human's autosave
   * names the last AI hull that sailed for Europe. */
  /* TB-50: stale RAM in the save; fixed under !dos_buggy_behavior() by
   * leaving the human's current unit alone. */
  if (dos_buggy_behavior()) {
    ctx->units->selected_id = ship->id;
  }
  if (ctx->col1_ok && ctx->col1 && n >= 0 && n < 4) {
    ctx->col1->nation[n].return_from_europe_x = (uint8_t)ox; /* -0x77c6 */
    ctx->col1->nation[n].return_from_europe_y = (uint8_t)oy;
  }
  /* raw 77608 FUN_281f_0916 -> FUN_1427_12f6 -> 10be (raw 8722-8737): the
   * hull rebuilds its load from the High Seas tile before the 02ee stamp
   * walk (DOS mode, dos_bugs.md DB-109: other hulls' riders too). */
  (void)units_ship_departure_pickup(ctx->units, ctx->map,ship->id, ox, oy);
  ship->col1_counter16 = ai_euro_lane_voyage_turns(ctx, n, ox);
  /* 08da -> FUN_1427_0968 clears the visibility nibble of the hull's whole
   * chain; off the map 0ce6 adds nothing back. A hull 5fef_0352 parked for
   * repair skips this and keeps its mask (america2 resync 130). */
  ship->col1_vis_mask = 0;
  for (int i = 0; i < ship->cargo_count && i < COLONIZE_UNIT_CARGO_MAX; ++i) {
    ColonizeUnit* pax = units_get(ctx->units, ship->cargo_ids[i]);
    if (pax) pax->col1_vis_mask = 0;
  }
  ai_euro_lane_move(ctx, ship, 244 + n, 244 + n);
  ai_euro_set_goto(ship, UNITS_ORDER_NONE, ox, oy);
  /* 007a's 02ee/02e4 walk: every passenger sentries (orders 1) and takes
   * the hull's landfall and voyage turns. */
  for (int i = 0; i < ship->cargo_count && i < COLONIZE_UNIT_CARGO_MAX; ++i) {
    ColonizeUnit* pax = units_get(ctx->units, ship->cargo_ids[i]);
    if (pax) {
      pax->orders = UNITS_ORDER_SENTRY;
      pax->goto_x = ox;
      pax->goto_y = oy;
      pax->col1_counter16 = ship->col1_counter16;
    }
  }
  /* 007a leaves +0x314b alone: the hull keeps its 'E' on the lane (seed-100
   * autosaves); DS:0x9456 already took it at 015e's bump.
   * No MP write either: the hull keeps its spent byte on the lane (DOSBox
   * independence 10->11: the crown Man-O-War saves spent 9 at x=244). The
   * dispatcher never acts a unit at x >= 128. */
  return 1;
}

/* ===== MOD_AI_IMPROVEMENTS sea reach ===== */
/*
 * Mark in `seen` (width*height bytes, zeroed by the caller) (sx, sy) and every
 * water tile a hull starting there reaches. Layer3 tags every sea "region 1",
 * so it cannot tell two seas apart (pt7d: a Dutch hull in a bay with no water
 * path to its west-coast colonies). Returns false when it cannot allocate.
 */
static bool ai_euro_sea_reach(const ColonizeWorldMap* map, int sx, int sy, uint8_t* seen) {
  const int w = (int)map->width;
  const int cells = w * (int)map->height;
  int* q = (int*)malloc((size_t)cells * sizeof(int));
  if (!q || !map_in_bounds(map, sx, sy)) {
    free(q);
    return false;
  }
  int qt = 0;
  seen[sy * w + sx] = 1;
  q[qt++] = sy * w + sx;
  for (int qh = 0; qh < qt; ++qh) {
    for (int k = 0; k < 8; ++k) {
      const int nx = q[qh] % w + MAP_DIR8_DX[k];
      const int ny = q[qh] / w + MAP_DIR8_DY[k];
      if (!map_in_bounds(map, nx, ny) || seen[ny * w + nx] || map_tile_is_land(map, nx, ny)) {
        continue;
      }
      seen[ny * w + nx] = 1;
      q[qt++] = ny * w + nx;
    }
  }
  free(q);
  return true;
}

/* A hull in the `seen` sea can berth at (x, y). */
static bool ai_euro_sea_touches(const ColonizeWorldMap* map, const uint8_t* seen, int x, int y) {
  for (int k = 0; k < 8; ++k) {
    const int nx = x + MAP_DIR8_DX[k];
    const int ny = y + MAP_DIR8_DY[k];
    if (map_in_bounds(map, nx, ny) && seen[ny * (int)map->width + nx]) {
      return true;
    }
  }
  return false;
}

/* Some own colony of `nation` borders the sea around (x, y); true when that
 * cannot be told (no map, no memory). */
bool ai_euro_sea_has_own_colony(const ColonizeTurnContext* ctx, int x, int y, int nation) {
  const ColonizeWorldMap* map = ctx->map;
  if (!map || !ctx->colonies || !map_in_bounds(map, x, y)) {
    return true;
  }
  uint8_t* seen = (uint8_t*)calloc((size_t)map->width * map->height, 1);
  if (!seen || !ai_euro_sea_reach(map, x, y, seen)) {
    free(seen);
    return true;
  }
  bool any = false;
  for (int i = 0; i < COLONIZE_COLONIES_MAX && !any; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    any = c->active && c->nation_id == nation && ai_euro_sea_touches(map, seen, c->x, c->y);
  }
  free(seen);
  return any;
}

/*
 * MOD_AI_IMPROVEMENTS #1887 (not DOS): an own colony this hull reaches by sea
 * on a land mass with more open Pioneer jobs than Pioneers there; the most
 * short wins, nearer on ties. With `need_aboard`, only when a Pioneer with
 * tools is aboard or boarding (Sentry on the hull's tile). Discard t286: the
 * mark scan shuttled eight Spanish Pioneers between the two colonies of a
 * northern island with two jobs while eighteen jobs waited on the mainland.
 */
bool ai_euro_pioneer_ferry_dest(
  ColonizeTurnContext* ctx, const ColonizeUnit* ship, int nation, bool need_aboard, int* out_x, int* out_y
) {
  if (!ai_euro_improved(ctx, nation) || !ctx->map || !ctx->colonies || !ctx->units ||
      !map_in_bounds(ctx->map, ship->x, ship->y)) {
    return false;
  }
  if (need_aboard) {
    bool aboard = false;
    for (int i = 0; i < units_slot_end(ctx->units) && !aboard; ++i) {
      const ColonizeUnit* u = &ctx->units->units[i];
      aboard = u->active && u->id != ship->id && u->tools >= UNITS_EQUIP_TOOLS_STEP &&
               units_type_is_pioneer(units_type(ctx->units, u->type_index)) &&
               (u->aboard_ship_id == ship->id ||
                (u->aboard_ship_id < 0 && u->x == ship->x && u->y == ship->y && u->orders == UNITS_ORDER_SENTRY));
    }
    if (!aboard) {
      return false;
    }
  }
  if (map_tile_is_land(ctx->map, ship->x, ship->y)) {
    const int here = map_continent_id_at(ctx->map, ship->x, ship->y);
    if (ai_euro_pjob_open_on(ctx, nation, here) > ai_euro_pioneers_on(ctx, nation, here)) {
      return false; /* arrived: they land here */
    }
  }
  uint8_t* seen = (uint8_t*)calloc((size_t)ctx->map->width * ctx->map->height, 1);
  if (!seen || !ai_euro_sea_reach(ctx->map, ship->x, ship->y, seen)) {
    free(seen);
    return false;
  }
  int best = 0;
  int best_d = 0;
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (!c->active || c->nation_id != nation || (c->x == ship->x && c->y == ship->y) ||
        !ai_euro_sea_touches(ctx->map, seen, c->x, c->y)) {
      continue;
    }
    const int cid = map_continent_id_at(ctx->map, c->x, c->y);
    const int need = ai_euro_pjob_open_on(ctx, nation, cid) - ai_euro_pioneers_on(ctx, nation, cid);
    const int d = map_dos_dist(c->x - ship->x, c->y - ship->y);
    if (need > best || (need == best && need > 0 && d < best_d)) {
      best = need;
      best_d = d;
      *out_x = c->x;
      *out_y = c->y;
    }
  }
  free(seen);
  return best > 0;
}

/*
 * MOD_AI_IMPROVEMENTS #1968 (not DOS): with a Firebrand Preacher aboard or
 * boarding, the nearest mission colony (ai_euro_mission_colony) this hull
 * reaches by sea that has fewer than three Firebrand Preachers, counting
 * those living there and those walking or sailing there on other hulls.
 * False once the hull stands on such a colony: he lands there.
 */
bool ai_euro_preacher_ferry_dest(
  ColonizeTurnContext* ctx, const ColonizeUnit* ship, int nation, int* out_x, int* out_y
) {
  if (!ai_euro_improved(ctx, nation) || !ctx->map || !ctx->colonies || !ctx->units ||
      !map_in_bounds(ctx->map, ship->x, ship->y)) {
    return false;
  }
  bool aboard = false;
  for (int i = 0; i < units_slot_end(ctx->units) && !aboard; ++i) {
    const ColonizeUnit* u = &ctx->units->units[i];
    aboard = u->active && u->id != ship->id && u->profession == COLONIZE_PROF_PREACHER &&
             units_type_is_colonist(units_type(ctx->units, u->type_index)) &&
             (u->aboard_ship_id == ship->id ||
              (u->aboard_ship_id < 0 && u->x == ship->x && u->y == ship->y && u->orders == UNITS_ORDER_SENTRY));
  }
  if (!aboard) {
    return false;
  }
  const ColonizeCol1Save* col1 = ctx->col1_ok ? ctx->col1 : NULL;
  uint8_t* seen = (uint8_t*)calloc((size_t)ctx->map->width * ctx->map->height, 1);
  if (!seen || !ai_euro_sea_reach(ctx->map, ship->x, ship->y, seen)) {
    free(seen);
    return false;
  }
  bool found = false;
  bool here = false;
  int best_d = INT_MAX;
  for (int i = 0; i < COLONIZE_COLONIES_MAX && !here; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    const bool on = c->x == ship->x && c->y == ship->y;
    if (!c->active || c->nation_id != nation || (!on && !ai_euro_sea_touches(ctx->map, seen, c->x, c->y)) ||
        !ai_euro_mission_colony(ctx->colonies, col1, c)) {
      continue;
    }
    int firebrands = 0;
    for (int s = 0; s < c->colonist_count && s < COLONIZE_COLONY_POP_MAX; ++s) {
      firebrands += c->colonists[s].active && c->colonists[s].profession == COLONIZE_PROF_PREACHER;
    }
    for (int k = 0; k < units_slot_end(ctx->units); ++k) {
      const ColonizeUnit* o = &ctx->units->units[k];
      if (!o->active || o->nation_id != nation || o->profession != COLONIZE_PROF_PREACHER ||
          o->aboard_ship_id == ship->id) {
        continue;
      }
      const ColonizeUnit* carrier = o->aboard_ship_id >= 0 ? units_get_const(ctx->units, o->aboard_ship_id) : o;
      firebrands += carrier && carrier->goto_x == c->x && carrier->goto_y == c->y && !(o->x == c->x && o->y == c->y);
    }
    if (firebrands >= COLONIZE_BUILDING_MAX_WORKERS) {
      continue;
    }
    const int d = map_dos_dist(c->x - ship->x, c->y - ship->y);
    here = on;
    if (d < best_d) {
      found = true;
      best_d = d;
      *out_x = c->x;
      *out_y = c->y;
    }
  }
  free(seen);
  return found && !here;
}

/*
 * MOD_AI_IMPROVEMENTS #1924 (not DOS): an own colony this hull (two or more
 * holds, at most one in use) reaches by sea within AI_EURO_EXPORT_PICKUP_RANGE
 * where the load matrix would fill a hold with a full lot of sale goods, and
 * no other own hull is headed; the biggest lot wins, nearer on ties. The dock
 * demand trip takes it first (discard t331: Spanish hulls sailed home with
 * 5-60 tons each time a colonist waited on the dock, 1,600 tons of furs and
 * coats piled up unsold, and the nation never had the gold to arm itself).
 */
bool ai_euro_export_pickup_dest(
  ColonizeTurnContext* ctx, const ColonizeUnit* ship, int nation, int* out_x, int* out_y
) {
  if (!ai_euro_improved(ctx, nation) || !ctx->map || !ctx->colonies || !ctx->units ||
      !map_in_bounds(ctx->map, ship->x, ship->y)) {
    return false;
  }
  const int capacity = units_goods_hold_count(ctx->units, ship->id);
  if (capacity < 2 || capacity - ai_euro_hauler_free_holds(ctx->units, ship) > 1) {
    return false;
  }
  uint8_t* seen = (uint8_t*)calloc((size_t)ctx->map->width * ctx->map->height, 1);
  if (!seen || !ai_euro_sea_reach(ctx->map, ship->x, ship->y, seen)) {
    free(seen);
    return false;
  }
  const int loaded_at = ai_euro_20e6_origin_get(ship);
  int best = 0;
  int best_d = 0;
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (!c->active || c->nation_id != nation || c->id == loaded_at || (c->x == ship->x && c->y == ship->y) ||
        !ai_euro_sea_touches(ctx->map, seen, c->x, c->y)) {
      continue;
    }
    const int d = map_dos_dist(c->x - ship->x, c->y - ship->y);
    const int g = ai_euro_20e6_load_pick(ctx, c, nation, 1);
    const int lot = g >= 0 ? (int)c->stock[g] : 0;
    if (d > AI_EURO_EXPORT_PICKUP_RANGE || lot < 100 || (lot == best && d >= best_d) || lot < best) {
      continue;
    }
    bool taken = false;
    for (int k = 0; k < units_slot_end(ctx->units) && !taken; ++k) {
      const ColonizeUnit* o = &ctx->units->units[k];
      taken = o->active && o->id != ship->id && o->nation_id == nation && o->goto_x == c->x &&
              o->goto_y == c->y && units_goods_hold_count(ctx->units, o->id) > 0;
    }
    if (!taken) {
      best = lot;
      best_d = d;
      *out_x = c->x;
      *out_y = c->y;
    }
  }
  free(seen);
  return best > 0;
}

/*
 * A hull leaving Europe returns to its landfall (FUN_48d3_048e). When no own
 * colony borders the landfall's sea, aim it at the High Seas tile nearest the
 * first own coastal colony that has one in its sea.
 */
static void ai_euro_retarget_landfall(ColonizeTurnContext* ctx, ColonizeUnit* ship) {
  const ColonizeWorldMap* map = ctx->map;
  if (ai_euro_sea_has_own_colony(ctx, ship->goto_x, ship->goto_y, ship->nation_id)) {
    return;
  }
  const int cells = (int)map->width * (int)map->height;
  uint8_t* seen = (uint8_t*)calloc((size_t)cells, 1);
  if (!seen) {
    return;
  }
  bool any = false;
  for (int i = 0; i < COLONIZE_COLONIES_MAX && !any; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (!c->active || c->nation_id != ship->nation_id || !(c->colony_flags & COLONIZE_COLONY_FLAG_COASTAL)) {
      continue;
    }
    memset(seen, 0, (size_t)cells);
    if (!ai_euro_sea_reach(map, c->x, c->y, seen)) {
      break;
    }
    int best = INT_MAX;
    for (int t = 0; t < cells; ++t) {
      const int tx = t % (int)map->width;
      const int ty = t / (int)map->width;
      const int d = map_dos_dist(tx - c->x, ty - c->y);
      if (seen[t] && d < best && map_tile_is_high_seas(map, tx, ty)) {
        best = d;
        ship->goto_x = tx;
        ship->goto_y = ty;
        any = true;
      }
    }
  }
  free(seen);
}

/*
 * Europe -> New World departure, DOS-LITERAL FUN_48d3_0346 (raw
 * 77732-77757, reached through FUN_291f_0ec2 from the FUN_521d_5d04 dock
 * pass): roll the crossing against the landfall x and park the hull on the
 * westbound lane n - 0x18 (232+n), inside the 5d04 dock pass.
 */
void ai_euro_ship_leave_europe(ColonizeTurnContext* ctx, ColonizeUnit* ship) {
  if (!ctx || !ctx->units || !ship) {
    return;
  }
  if (ai_euro_improved(ctx, ship->nation_id)) {
    ai_euro_retarget_landfall(ctx, ship); /* MOD_AI_IMPROVEMENTS (pt7d) */
  }
  /* raw 77742: the crossing is rolled against the hull's own +0x314d/e
   * (goto_x/y); DOS has no fallback (sail_to_europe and the 5c3c purchase
   * both write it). */
  const int lx = ship->goto_x;
  const int n = ship->nation_id;
  ship->col1_counter16 = ai_euro_lane_voyage_turns(ctx, n, lx);
  /* 0346's 02ee/02e4 walk: every passenger takes the voyage turns. */
  int dock_passengers = 0;
  for (int i = 0; i < ship->cargo_count && i < COLONIZE_UNIT_CARGO_MAX; ++i) {
    ColonizeUnit* pax = units_get(ctx->units, ship->cargo_ids[i]);
    if (pax) {
      pax->col1_counter16 = ship->col1_counter16;
      if (!units_is_sea(ctx->units, pax->id)) {
        dock_passengers++;
      }
    }
  }
  /* FUN_48d3_0346 raw 77748 decrements DS:0x945a for passengers leaving
   * Europe. The census is a snapshot; this is its live departure writer. */
  if (n >= 0 && n < 4 && ctx->ai_euro_dock_census_valid[n]) {
    ctx->ai_euro_dock_census[n] =
      (uint8_t)(ctx->ai_euro_dock_census[n] - dock_passengers);
  }
  /* 0346 writes no spent byte: the hull sits on the lane unacted (x >= 128)
   * with whatever it had (tr9 1688: the crown Man-O-War saves spent 0). */
  ai_euro_lane_move(ctx, ship, 232 + n, 232 + n);
}

/*
 * FUN_48d3_06ba head (raw 77965-77980): four FUN_48d3_03d0 hops, in DOS
 * order, run at the end of the nation's own FUN_3844_00f2. Each hop walks
 * the hulls on one lane, ticks +0x315a down while it is non-zero and moves
 * the hull on when it reads zero. 224+n is left for the dispatcher's
 * Europe act to place (the FUN_48d3_064e / 048e tail); 236+n is the dock.
 */
/*
 * FUN_48d3_048e (raw 77810-77901): ring-place a hull arriving from Europe on
 * High Seas around its own saved tile +0x314d/e, set xy (0948), reveal
 * (07a0). Goto, orders and MP are untouched; the hull then acts as an
 * ordinary on-map ship.
 *
 * DOS bug not reproduced (docs/dos_bugs_ai.md DB-108): with no ring tile at all,
 * raw 77884-77890 destroys the unit chain on the landfall tile (07e0 -> 083a
 * = FUN_1427_0f30) and places the hull there. The ring runs to
 * max(width, height) (raw 77879-77883), so from an on-map saved tile it
 * covers the whole map; units_find_high_seas_tile covers a saved tile off the
 * map. When neither finds a free High Seas tile, the hull stays on its 224+n
 * lane and the next tick retries; nothing is destroyed.
 */
static void ai_euro_europe_place_arrival(ColonizeTurnContext* ctx, ColonizeUnit* u) {
  /* raw 77832-77833: the ring centre is the hull's own +0x314d/e. */
  const int lx = u->goto_x;
  const int ly = u->goto_y;
  int hx = lx;
  int hy = ly;
  if (!units_spiral_place_hs_near(ctx->units, ctx->map, lx, ly, u->nation_id, &hx, &hy) &&
      !units_find_high_seas_tile(ctx->units, ctx->map, lx, ly, &hx, &hy)) {
    return;
  }
  const int ox = u->x;
  const int oy = u->y;
  /* 064e: FUN_281f_0920 (10be) then 048e's 0948 (040c), no 0644. */
  /* 064e's 10be peels the whole shared lane before 048e places this hull.
   * A sentried land unit may transfer from a later hull on that lane. */
  (void)units_ship_departure_pickup(ctx->units, ctx->map,u->id, ox, oy);
  units_tile_stack_ship_relink(ctx->units, u->id, false);
  u->x = hx;
  u->y = hy;
  units_occupancy_notify_moved(ctx->units, ox, oy, hx, hy);
  ai_euro_sync_aboard_cargo_xy(ctx->units, u);
  ColonizeWorld w = world_from_turn_ctx(ctx);
  (void)units_reveal_sight_w(&w, u);
}

void ai_euro_europe_lane_tick(ColonizeTurnContext* ctx, int nation_id) {
  if (!ctx || !ctx->units || nation_id < 0 || nation_id > 3) {
    return;
  }
  static const int hops[4][2] = {{228, 224}, {232, 228}, {240, 236}, {244, 240}};
  for (int h = 0; h < 4; ++h) {
    const int from = hops[h][0] + nation_id;
    /* FUN_48d3_03d0 walks the lane tile chain (07e0/02e4), passengers
     * included: every unit there counts down its own +0x315a. Decrement all
     * first so a hull hopping ahead does not carry an unticked passenger. */
    for (int i = 0; i < units_slot_end(ctx->units); ++i) {
      ColonizeUnit* u = &ctx->units->units[i];
      if (u->active && u->nation_id == nation_id && u->x == from && u->y == from &&
          u->col1_counter16 > 0) {
        u->col1_counter16--;
      }
    }
    /* 03d0 walks the lane chain from its latest arrival down (07e0/02e4). */
    int walk[COLONIZE_UNITS_MAX];
    int nw = 0;
    for (int id = units_tile_head_id_at(ctx->units, from, from); id >= 0;
         id = units_tile_chain_next_id(ctx->units, id)) {
      const ColonizeUnit* u = units_get_const(ctx->units, id);
      if (u->nation_id == nation_id && u->col1_counter16 == 0) {
        walk[nw++] = id;
      }
    }
    for (int k = 0; k < nw; ++k) {
      ColonizeUnit* u = units_get(ctx->units, walk[k]);
      ai_euro_lane_move(ctx, u, hops[h][1] + nation_id, hops[h][1] + nation_id);
      if (hops[h][1] == 236) {
        units_lane_dock_arrival(ctx->units, u->id);
      } else {
        /* FUN_281f_0880 (link at head) then FUN_281f_08c6 = FUN_1427_03a0
         * (raw 7535-7561): unlink and append after the chain tail, so the
         * destination chain reads old units first, then arrivals in walk
         * order (raw 77761-77782). */
        units_tile_stack_sink(ctx->units, u->id);
      }
    }
  }
  /* FUN_48d3_06ba tail -> FUN_48d3_064e (raw 77905-77939): from the 224+n
   * chain head (07e0) take the first hull (type 0x0d..0x12, 02e4 skips the
   * rest), place it (0920 peel, 2a1f_0262 -> 048e), restart from the head. */
  if (!ctx->map) {
    return;
  }
  const int lane = 224 + nation_id;
  bool tried[COLONIZE_UNITS_MAX] = {false};
  for (;;) {
    int pick = -1;
    for (int id = units_tile_head_id_at(ctx->units, lane, lane); id >= 0;
         id = units_tile_chain_next_id(ctx->units, id)) {
      if (id < COLONIZE_UNITS_MAX && !tried[id] && units_is_sea(ctx->units, id)) {
        pick = id;
        break;
      }
    }
    if (pick < 0) {
      break;
    }
    /* `tried` bounds the restart loop: a hull with no High Seas tile stays
     * on the lane (DB-108) and would otherwise be picked again. */
    tried[pick] = true;
    ai_euro_europe_place_arrival(ctx, units_get(ctx->units, pick));
  }
}


/*
 * The war-cargo colony-sail arm that stood here (`ai_euro_try_ship_war_cargo_sail`)
 * was a second, earlier entry into LAB_521d_3558 with its own invented scorer;
 * smell audit sweep-3 area C #6 retired both. DOS reaches 3558 exactly once per
 * act, from the 20e6 unload/settle flow, which this port keeps in
 * `ai_euro_act_ship_dos` -> `ai_euro_20e6_colony_sail_pick` (raw 89614-89711,
 * ladder at 89663). Goods-only hulls are the delivery matrix's business (raw
 * 2047-2139), not 3558's; military passengers still reach the structural pick
 * through the settle gate.
 */

/*
 * (`ai_euro_try_privateer_europe_loot_sail` — "Privateer already carrying
 * export-eligible goods -> AI_SAIL Europe" — was deleted 2026-09-18. It was a
 * manual-cited duplicate of the Europe export arm above, differing only in
 * which hulls it accepted; with that arm's gate widened to DOS's raw-1691 hull
 * test (any type 0x0d..0x12 with holds) the Privateer loot case is the same
 * code path DOS uses, md:2166-2168 -> FUN_48d3_015e -> the FUN_521d_5d04 dock
 * sell loop.)
 */


/* True when a unit already has a non-stationary AI/sail/goto course (audit
 * AE-11: the ship and land copies were byte-identical). */
int ai_euro_has_useful_goto(const ColonizeUnit* u, const ColonizeWorldMap* map) {
  if (!u || !map || !units_orders_follow_goto(u->orders)) {
    return 0;
  }
  if (u->goto_x < 0 || u->goto_y < 0 || u->goto_x >= UNITS_GOTO_NONE ||
      u->goto_y >= UNITS_GOTO_NONE || u->goto_x >= map->width || u->goto_y >= map->height) {
    return 0;
  }
  return u->goto_x != u->x || u->goto_y != u->y;
}

/*
 * port_bugs.md #521 (closed 2026-09-22): the golden-backed adjacent-attack stand-in
 * pair (ai_euro_land_best_adjacent_foe / ai_euro_land_try_adjacent_attack)
 * that lived here was deleted. Its reason to exist was the LAB_521d_52aa odds
 * core scoring 0 against any 2+-defender land stack, which was a port bug:
 * ai_euro_20e6_unit_col9 returned the @UNIT guns column (0x523b) instead of
 * the cost column (0x5239). With the right column the DOS wander scorer
 * (ai_euro_20e6_attack_term) assaults stacked colonies on its own.
 */


/* (The ai_euro_foreign_land_threat_near helper was deleted with the invented
 * peace colony-defence wake arm, port_bugs.md #760.) */

/* FUN_521d_0a60 raw 87935/87938/88050 records the LAND continent
 * independently of its ocean goal tile; 20e6 reads those masks directly
 * (raw 89515/89552). Re-deriving them from goal coordinates loses that
 * distinction and suppresses a valid unload (#530). */
static int ai_euro_20e6_goal_on_continent(int nation, int cid, int want_mil) {
  if (nation < 0 || nation >= 4 || cid < 0 || cid >= 16) {
    return 0;
  }
  const uint16_t mask = want_mil ? ai_euro_s_0a60_mask_mil[nation]
                                 : ai_euro_s_0a60_mask_found[nation];
  return (mask & (1u << cid)) != 0;
}

/*
 * FUN_281f_08bc (= FUN_1427_0d38) stack-query counts over the ship's cargo
 * (DOS: tile stack — carried units share the ship's tile there; OpenCol keeps
 * them in cargo_ids, the equivalent set for a ship at sea). Modes ndisasm-
 * confirmed at the LAB_3558 call block (viceroy_overlays.asm 136292-136330,
 * literal PUSHes) against the byte-exact 0d38 case bodies (2026-09-06):
 *   iStack_4a = mode 3 = # Pioneers          — the "flag-count 0x40 founders"
 *     reading is retired; the attack-core "# Pioneers" note was correct.
 *   iStack_48 = mode 4 = # military land types {1,4,6,7,8,9};
 *     at war (DS:0x5382 bit0) += mode 0xc = # Artillery (type 0xb).
 *   iStack_16 = mode 5 = # Scouts            — not Missionary+Scout.
 *   iStack_46 = mode 6 = # {Soldier,Dragoon} + # veteran-professioned
 *     (profession 0x15) others + # types {6..9} (vet-typed counted twice).
 *   iStack_82 = (stack−1) − pioneers − mil(pre-war-add) − scouts = # plain
 *     civilians aboard (the "founder cargo" the colony-sail gate reads).
 */
void ai_euro_20e6_ship_cargo_counts(
  ColonizeTurnContext* ctx, const ColonizeUnit* ship,
  int* pioneers, int* mil, int* scouts, int* milvet, int* civ
) {
  *pioneers = 0;
  *mil = 0;
  *scouts = 0;
  *milvet = 0;
  int total = 0;
  int artillery = 0;
  for (int s = 0; s < ship->cargo_count && s < COLONIZE_UNIT_CARGO_MAX; ++s) {
    const ColonizeUnit* p = units_get_const(ctx->units, ship->cargo_ids[s]);
    if (!p || !p->active) {
      continue;
    }
    total++;
    const int t = ai_euro_20e6_dos_type(ctx->units, p);
    if (t == 2) {
      (*pioneers)++;
    }
    if (t == 1 || t == 4 || t == 6 || t == 7 || t == 8 || t == 9) {
      (*mil)++;
    }
    if (t == 5) {
      (*scouts)++;
    }
    if (t == 0xb) {
      artillery++;
    }
    /* mode 6 body: {1,4} or vet profession, then {6..9} again. */
    if (t == 1 || t == 4) {
      (*milvet)++;
    } else if (p->profession == UNITS_JOB_SOLDIER) {
      (*milvet)++;
    }
    if (t >= 6 && t <= 9) {
      (*milvet)++;
    }
  }
  *civ = total - *pioneers - *mil - *scouts; /* iStack_82, pre-war formula */
  if (*civ < 0) {
    *civ = 0;
  }
  const int woi = (ctx->col1_ok && ctx->col1) ? (int)ctx->col1->head.game_options.woi : 0;
  if (woi) {
    *mil += artillery; /* md:1736-1738: wartime mode-0xc add */
  }
}

/*
 * DS:0x95f2[cid] as 20e6 reads it: the byte FUN_4962_0018 left at this
 * nation's slot start (turn.c, raw 58390), not a live recount. 1590: the
 * Dutch Dragoon landed from hull 39 fortifies at (26,6); DOS's frozen byte
 * has no bit 8 yet, so the hull's unload mask stays 0 and its 4e2d far-roam
 * roll draws. Fixtures without a census fall back to the live recount.
 */
int ai_euro_20e6_presence_95f2(const ColonizeTurnContext* ctx, int nation, int cid) {
  if (ctx->col1_ok && ctx->col1 && cid >= 0 && cid < 16) {
    return ctx->col1->stuff.continent_presence_flags[cid];
  }
  return ai_contact_continent_presence_4962(ctx, nation, cid);
}

/*
 * FUN_521d_20e6 LAB_3558 land-adjacent unload mask (local_9c, raw ~1766-1884
 * of move_scoring_20e6_full.md; euro_ocean_scoring.c section map). Walks the
 * 8 tiles around the ship; each qualifying land tile recomputes the mask from
 * scratch (DOS re-zeroes local_9c per tile — the last qualifying tile wins,
 * replicated verbatim). Bits: 0x40 founder unload (Pioneers + goal-promoted
 * civilians), 0x20 Scout unload, 0x10 military, 0xffff "ship goto lands on
 * this continent — unload all". Cargo counts are the real 0d38 stack-query
 * modes since 2026-09-06 (see ai_euro_20e6_ship_cargo_counts).
 *
 * Substitutions (documented per term):
 *  - DS:0x1734 per-nation urgency accumulator: REAL since 2026-09-07
 *    (ai_euro_s_0a60_work_registered — bumped at 0a60 registration, zeroed by the
 *    berth boarding scan), no longer a colony-flag count.
 *  - a654 per-unit goal id for the goal fold: nation-level FOUND/MIL_EXPAND
 *    goal existence (see the fold comment in the body).
 *  - presence bit 0x08 of −0x6a0e: the frozen census byte (ai_euro_20e6_presence_95f2).
 *  - DS:0x1740 recall latch (5bfb full-recall event): no OpenCol producer — 0.
 */
/*
 * `a654` — resolved 2026-09-06e, and it is NOT a per-unit goal binding.
 * The resident thunk targets FUN_521d_0656, re-disassembled byte-exact from
 * OVL14_L0000:0656 (viceroy_overlays.asm; the canonical decompile of 0656 is
 * register-mangled, which is what produced the earlier "walk the transport
 * chain to its end" reading):
 *
 *   best = -1;
 *   while (unit >= 0) {
 *     t = unit.type(+0x3146);
 *     if (DS:0x523d[t*0xe] & 0x40)                       // settler capability
 *       if (best < 0 || type[best] < t) best = unit;      // strictly-greater
 *     unit = next_stack_member(unit);                     // FUN_1000_84d4
 *   }
 *   return best;
 *
 * i.e. "the highest-typed settler-capable member of this unit's tile stack".
 * Bit 0x40 of the @UNIT capability byte is set for exactly types 0 Colonist,
 * 2 Pioneer and 5 Scout (k_20e6_type_flags); every ship type carries
 * 0x81/0x82/0xa2, so a carrier never selects itself and an empty ship yields
 * -1 — which is why the fold's `-1 < iStack_68` gate is meaningful and not
 * vacuous. Walk direction and membership: see the body (DOSBox america 71->72,
 * 2026-10-20: the Dutch hull's rep was the newest Colonist aboard, not the
 * first cargo slot, and the post-step re-entry found no rep at all).
 */
/* DOS chain order: newer arrival first, lower slot first on an equal stamp
 * (units_tile_chain_next_id's tie rule). */
static bool ai_euro_20e6_chain_newer(const ColonizeUnitPool* pool, const ColonizeUnit* a, const ColonizeUnit* b) {
  return a->tile_stack_order > b->tile_stack_order ||
         (a->tile_stack_order == b->tile_stack_order && (a - pool->units) < (b - pool->units));
}

static const ColonizeUnit* ai_euro_20e6_stack_settler(
  ColonizeTurnContext* ctx,
  const ColonizeUnit* ship
) {
  /*
   * FUN_1000_84d4 = FUN_0000_42ba: the +0x1a link, the same older-arrival
   * link FUN_281f_02e4 (units_tile_chain_next_id) follows. So the walk is the
   * hull, then every member of its tile chain that arrived BEFORE it, newest
   * first; a passenger that boarded after the hull's last relink (the hull is
   * the oldest member after a step, docs/idle_america.md save 72) is never
   * seen, and the strict `<` makes the newest of the top type win. OpenCol
   * keeps passengers off the on-map chain (units_is_on_map), so they are
   * merged back here by their tile_stack_order stamp.
   */
  const ColonizeUnit* best = NULL;
  int best_t = -1;
#define AI_20E6_0656_CONSIDER(u)                                                    \
  do {                                                                              \
    const int t_ = ai_euro_20e6_dos_type(ctx->units, (u));                          \
    if (t_ >= 0 && (ai_euro_20e6_type_flags(t_) & 0x40) != 0 &&                     \
        (t_ > best_t || (t_ == best_t && ai_euro_20e6_chain_newer(ctx->units, (u), best)))) { \
      best_t = t_;                                                                  \
      best = (u);                                                                   \
    }                                                                               \
  } while (0)
  AI_20E6_0656_CONSIDER(ship);
  for (int s = 0; s < ship->cargo_count && s < COLONIZE_UNIT_CARGO_MAX; ++s) {
    const ColonizeUnit* p = units_get_const(ctx->units, ship->cargo_ids[s]);
    if (p && p->active && ai_euro_20e6_chain_newer(ctx->units, ship, p)) {
      AI_20E6_0656_CONSIDER(p);
    }
  }
  for (int id = units_tile_chain_next_id(ctx->units, ship->id); id >= 0;
       id = units_tile_chain_next_id(ctx->units, id)) {
    const ColonizeUnit* p = units_get_const(ctx->units, id);
    if (p) {
      AI_20E6_0656_CONSIDER(p);
    }
  }
#undef AI_20E6_0656_CONSIDER
  return best;
}

/*
 * Raw 1746-1762 goal fold, BOTH branches (2026-09-06e; the promote half used
 * to stand in on "the nation has any FOUND/MIL_EXPAND primary goal" and the
 * demote half was unmodelled for want of a per-unit goal binding that, per
 * the a654 decode above, never existed):
 *
 *   rep = a654(ship);                                  // settler-capable rep
 *   if (rep >= 0) {
 *     urgency = 7326(nation, rep, cont) + 72e0(nation);
 *     if (urgency < 1) { if (found_probe == 0) { civ += pio; pio = 0; } }
 *     else             { carry80 = civ; pio += civ; civ = 0; }
 *   }
 *
 * `7326` is FUN_521d_052c (unit_desirability_score, ported) and `72e0` is
 * FUN_521d_03d0 (founding_expansion_urgency, ported) — both identified from
 * the OVL14 body of FUN_521d_0600 = 7326 + 72f9 + 72e0 at offset 0x600.
 * 052c is clamped to <= 0 and 03d0 returns 8 with the default (all-zero)
 * plan scratch, so the demote arm needs a strongly negative unit: it is the
 * lone criminal/servant-shaped transport, not a Pioneer one — exactly the
 * case the earlier "a wrong stand-in would strip founder status from a lone
 * Pioneer transport" warning was protecting.
 * `found_probe` is the caller's 7344(nation, x, y, AI_GOAL_FOUND) probe.
 */
void ai_euro_20e6_goal_fold(
  ColonizeTurnContext* ctx,
  const ColonizeUnit* ship,
  int nation,
  int found_probe,
  int* pioneers,
  int* civ,
  int* promoted_civilian_carry /* DOS iStack_80 */
) {
  if (promoted_civilian_carry) {
    *promoted_civilian_carry = 0;
  }
  const ColonizeUnit* rep = ai_euro_20e6_stack_settler(ctx, ship);
  if (!rep) {
    return; /* iStack_68 < 0 — no settler-capable member, no fold */
  }
  const int total_colonies = ctx->colonies ? ctx->colonies->colony_count : 0;
  const int turn = (ctx->turn_number && *ctx->turn_number) ? (int)*ctx->turn_number : 0;
  /*
   * DOS 89432: `thunk_FUN_2a1f_053c(0x281f, uVar11, local_68, 0xffff)` — the
   * continent argument is the **0xffff = any** sentinel, not the ship's tile.
   * The port used to pass map_continent_id_at(ship->x, ship->y); the ship sits
   * on water, so that is a water-region id no land colony can match, 15eb_0142
   * always missed and the score was pinned to the +2 miss constant instead of
   * dist/5 - 1. ai_goals_nearest_colony_15eb_0142 spells "any" as continent < 0.
   */
  const int cont = -1;
  /* 052c runs its own FUN_15eb_0142 nearest-own-colony-on-continent search
   * (it owns the DS:0x8db8 write), so no caller-side distance is passed. */
  const int urgency =
    ai_goals_unit_desirability_score(
      ctx->map, ctx->colonies, nation, ship->x, ship->y,
      ai_euro_20e6_dos_type(ctx->units, rep), rep->profession, cont, turn, total_colonies
    ) +
    ai_goals_founding_expansion_urgency(nation, total_colonies);
  if (getenv("AI_SHIP_TRACE")) {
    fprintf(stderr, "[fold] ship %d (o%llu) rep %d (o%llu) urgency %d found_probe %d pioneers %d civ %d\n",
            ship->id, (unsigned long long)ship->tile_stack_order, rep->id,
            (unsigned long long)rep->tile_stack_order, urgency, found_probe, *pioneers, *civ);
  }
  if (urgency < 1) {
    if (found_probe == 0) {
      *civ += *pioneers;
      *pioneers = 0;
    }
    return;
  }
  if (promoted_civilian_carry) {
    *promoted_civilian_carry = *civ;
  }
  *pioneers += *civ;
  *civ = 0;
}

int ai_euro_20e6_unload_mask(ColonizeTurnContext* ctx, ColonizeUnit* ship, int nation) {
  return ai_euro_20e6_unload_mask_snapshot(ctx, ship, nation, NULL);
}

int ai_euro_20e6_unload_mask_snapshot(
  ColonizeTurnContext* ctx, ColonizeUnit* ship, int nation, AiEuroShipBandCounts* counts
) {
  if (!ctx->map || nation < 0 || nation > 3) {
    return 0;
  }
  /*
   * asm 0x3609: `CALLF FUN_1000_8b10` (FUN_1427_10be) sits immediately before
   * the 0d38 stack-count batch below, and LAB_3558 is reached on EVERY ship
   * act — the arrival block's fall-through and the three direct `JMP 0x3558`
   * exits of the md:1691 gate alike. This is that call for the acts that
   * skip the arrival block; the berth path runs its own at the arrival tail
   * (see ai_euro_20e6_transport_assemble). DOS reaches 0x3609 at a colony
   * berth only via the arrival block's md:2991-2997 stale-mark clear, so a
   * mark not set by THIS act's berth scan (e.g. the housekeeping aboard-stamp
   * on a passenger unloaded earlier this turn) never boards; a member the
   * budget could not fit is re-marked by the next berth act's scan, not by a
   * surviving mark.
   */
  ai_euro_20e6_clear_stale_board_marks(ctx, nation, ship);
  /* On open water 10be's arm 2 boards every land member of the tile in
   * 04d6 chain order, so a hull sharing the tile with another re-takes
   * riders by that order, not by the port's aboard links (DOSBox
   * 2026-10-16, independence 1->2: French Galleons 58/109 at (1,53)). */
  if (map_tile_is_water(ctx->map, ship->x, ship->y)) {
    (void)units_ship_departure_pickup(ctx->units, ctx->map,ship->id, ship->x, ship->y);
  }
  (void)ai_euro_20e6_transport_assemble(ctx, nation, ship);
  /* asm 0x3693: FUN_1000_8b38 (040c) relinks the -2 chain on the ship's own tile. */
  units_tile_stack_ship_relink(ctx->units, ship->id, false);
  int pioneers = 0;
  int mil = 0;
  int scouts = 0;
  int milvet = 0;
  int civ = 0;
  ai_euro_20e6_ship_cargo_counts(ctx, ship, &pioneers, &mil, &scouts, &milvet, &civ);
  const int turn = (ctx->turn_number && *ctx->turn_number) ? (int)*ctx->turn_number : 0;
  const int woi = (ctx->col1_ok && ctx->col1) ? (int)ctx->col1->head.game_options.woi : 0;
  const int open_cont = ai_euro_20e6_open_continents(ctx, nation); /* DS:0x9650 */
  /* DS:0x1734[nation] — the real 0a60 registration counter (2026-09-07;
   * replaces the NEEDS_GARRISON/MILITARY colony-count substitute). */
  const int urgency = ai_euro_s_0a60_work_registered[(nation >= 0 && nation < 4) ? nation : 0];
  int home_dist = 0;
  const int home_colony = ai_euro_20e6_nearest_colony(ctx, ship->x, ship->y, nation, -1, &home_dist);
  int any_dist = 0;
  (void)ai_euro_20e6_nearest_colony(ctx, ship->x, ship->y, -1, -1, &any_dist);
  const int mil_expand_prio = ai_goals_max_primary_prio(nation, ship->x, ship->y, AI_GOAL_MIL_EXPAND);
  const int found_prio = ai_goals_max_primary_prio(nation, ship->x, ship->y, AI_GOAL_FOUND);
  /*
   * Raw 1746-1762 goal fold, both branches live since 2026-09-06e — see
   * ai_euro_20e6_goal_fold. Positive urgency promotes plain civilians into
   * the founder count (iStack_4a += iStack_82, iStack_80 keeps the old
   * civilian count); urgency < 1 with no FOUND probe demotes Pioneers into
   * civilians. This fold is the DOS mechanism that lets a colonist-only
   * second wave raise 0x40 — it resolves the "# Pioneers vs flag-count
   * founders" conflict noted in the 2026-09-06 pass.
   */
  int promoted_civilian_carry = 0; /* iStack_80 */
  const int pioneers_before_fold = pioneers;
  ai_euro_20e6_goal_fold(ctx, ship, nation, found_prio, &pioneers, &civ, &promoted_civilian_carry);
  /* FUN_521d_20e6 raw 89412-89444: these DOS locals survive unloading.
   * The colony-sail gate and score must not re-count a partly unloaded hull. */
  if (counts) {
    /* raw 89411-89413: 0920 (FUN_1427_10be) moves the hull and what it
     * boards to (-2,-2), so `08bc(ship, 2) - 1` counts the hull's own load,
     * never another ship on the tile (a hull is size 99 and never boards).
     * DOSBox independence 4->5: two crown Man-O-Wars share (44,68) and
     * neither takes the colony-sail pick. */
    const ColonizeUnitType* st = units_type(ctx->units, ship->type_index);
    int room = (st ? st->cargo : 0) - units_holds_used(ctx->units, ship->id);
    int stack_count = 0;
    for (int i = 0; i < units_slot_end(ctx->units); ++i) {
      const ColonizeUnit* u = &ctx->units->units[i];
      if (u->active && u->id != ship->id && u->aboard_ship_id == ship->id) {
        const ColonizeUnitType* ut = units_type(ctx->units, u->type_index);
        room -= ut ? ut->space : 0;
        stack_count++;
      }
    }
    /* 10be's walk of the rest of the tile: a Sentry unit, or any unit on a
     * water tile, boards while its size fits the room left. */
    const bool water = map_tile_is_water(ctx->map, ship->x, ship->y) ||
                       map_tile_is_high_seas(ctx->map, ship->x, ship->y);
    for (int id = units_tile_head_id_at(ctx->units, ship->x, ship->y); id >= 0;
         id = units_tile_chain_next_id(ctx->units, id)) {
      const ColonizeUnit* u = units_get_const(ctx->units, id);
      if (!u || id == ship->id || u->aboard_ship_id >= 0) {
        continue;
      }
      const ColonizeUnitType* ut = units_type(ctx->units, u->type_index);
      const int size = ut ? ut->space : 99;
      if ((u->orders == UNITS_ORDER_SENTRY || water) && size <= room) {
        room -= size;
        stack_count++;
      }
    }
    counts->stack_other = stack_count;
    counts->pioneers = pioneers;
    counts->pioneers_before_fold = pioneers_before_fold;
    counts->military = mil;
    counts->civilians = civ;
  }

  /*
   * Raw 1768 sits AFTER the fold, not before it (order corrected 2026-09-06e
   * together with the fold itself): a colonist-only wave arrives with all
   * three counts zero and only becomes a founder cargo once the promote arm
   * has run, so testing the gate first made the promote unreachable for
   * exactly the case the fold exists to serve.
   */
  if (pioneers == 0 && mil == 0 && scouts == 0) {
    return 0;
  }
  int goto_cid = -2;
  if (ship->orders == AI_EURO_ACT_GOAL && ship->goto_x >= 0 && ship->goto_y >= 0 &&
      ship->goto_x < (int)ctx->map->width && ship->goto_y < (int)ctx->map->height) {
    goto_cid = map_continent_id_at(ctx->map, ship->goto_x, ship->goto_y);
  }
  int mask = 0;
  for (int d = 0; d < 8; ++d) {
    const int ax = ship->x + MAP_DIR8_DX[d];
    const int ay = ship->y + MAP_DIR8_DY[d];
    if (!map_coords_inset(ctx->map, ax, ay)) {
      continue; /* 84f2 */
    }
    if (map_tile_is_water(ctx->map, ax, ay)) {
      continue; /* 8958 */
    }
    const int pres = ai_euro_20e6_tribe_or_presence(ctx, ax, ay);
    if (!(pres < 0 || pres == nation)) {
      continue; /* 88c2 own/empty */
    }
    /* FUN_521d_20e6 raw 89463/89470: DOS resets local_9c here, inside the loop
     * (so only the last land neighbour counts, and a rejected shore clears the
     * previous one). DOS bug not reproduced (docs/dos_bugs_ai.md DB-26): the mask
     * is reset once before the loop and accumulates over the neighbours. */
    const int cid = map_continent_id_at(ctx->map, ax, ay);
    if (cid < 0 || ai_euro_continent_stance_at(nation, cid) == 0) {
      continue; /* DS:0x9870 G-table zero */
    }
    if (!(ay > 1 && ay <= ctx->map->height - 3)) {
      continue;
    }
    if (ai_euro_improved(ctx, nation) &&
        ai_euro_land_islet_blocked(ctx->map, ax, ay, ai_euro_land_wide_sites(ctx, nation))) {
      continue; /* MOD_AI_IMPROVEMENTS: never land on an islet (pt7b Dutch; #1905: unless wide, with lumber) */
    }
    if (goto_cid >= 0 && goto_cid == cid) {
      mask = 0xffff; /* act_state 0x0b goto lands here: unload everything */
    }
    const int own_cols = ai_euro_20e6_own_colonies_on(ctx, nation, cid);
    const int own_units = ai_euro_10ec_land_units_on(ctx, nation, cid);
    const int tally_b = (ctx->col1_ok && ctx->col1 && cid < 16)
                          ? (int)ctx->col1->post_map.continent_tally_b[cid]
                          : 0; /* −0x7a38 land-tile count */
    /* Raw 1790: gated on iStack_16 = mode 5 = # Scouts aboard (byte-exact
     * 0d38 case-5 body counts type 5 only — Missionaries do not qualify). */
    if (scouts != 0 && ((own_cols == 0 && tally_b > 10) || own_units < (tally_b >> 3))) {
      mask |= 0x20;
    }
    /* Raw 1799: gated on iStack_4a = mode 3 = # Pioneers aboard (case-3 body
     * `cmp type,2` — DOS founds with Pioneers; the flag-count reading that
     * admitted plain Colonists here is retired). */
    if (pioneers != 0) {
      const ColonizeWorld bw = world_from_turn_ctx(ctx);
      if (ai_goals_colony_balance_flags_w(&bw, nation, cid) > 0) {
        mask |= 0x40;
      }
      if (own_units == 0) {
        mask |= 0x40;
      }
      int home_cluster_in_range = 1;
      if (home_colony >= 0 && cid >= 0) {
        const ColonizeColony* hc = colonies_get(ctx->colonies, home_colony);
        if (hc && map_continent_id_at(ctx->map, hc->x, hc->y) == cid) {
          const int iv = ai_euro_20e6_own_colonies_on(ctx, nation, cid) - 8;
          if (-home_dist != iv && home_dist <= -iv) {
            mask &= ~0x40; /* too close to an existing cluster */
          }
          if (home_dist > 0xb) {
            home_cluster_in_range = 0;
          }
        }
      }
      if (home_cluster_in_range && open_cont != 0 && (turn >> 4) < own_cols * 4 + own_units && urgency < 0x14) {
        mask &= ~0x40;
      }
      /* Raw 1825: iStack_80 (promoted-civilian carry from the goal fold) ∧
       * per-continent explorer count −0x5ec4[cid] > 1 → clear 0x40: enough
       * explorers already ashore here, keep the promoted civilians aboard. */
      if (promoted_civilian_carry != 0 && cid >= 0 && cid < 16 && ai_euro_s_20e6_explorers[cid] > 1) {
        mask &= ~0x40;
      }
      if (mil_expand_prio != 0) {
        mask |= 0x40;
      }
      if (found_prio != 0) {
        mask |= 0x40;
      }
      if (ai_euro_20e6_goal_on_continent(nation, cid, 0)) {
        mask |= 0x40; /* DS:0x173e */
      }
    }
    if (mil != 0 && woi && ctx->colonies) {
      if (ai_euro_20e6_own_colonies_on(ctx, col1_rival_human(ctx->col1, ctx->human_nation), cid) != 0) {
        mask |= 0x10; /* WoI: human holds colonies here */
      }
    }
    if (mil != 0 && !woi) {
      if (ai_euro_continent_stance_at(nation, cid) == 4) {
        mask |= 0x10; /* war stance */
      }
      /* Raw 1846: `iStack_46 == 0 && …` clears 0x10. iStack_46 = mode 6
       * (mil-or-vet count) is a superset count of mode 4 over the same
       * stack, and the wartime Artillery add to iStack_48 only happens
       * inside the 0x5382-bit0 branch — so within this peace branch
       * mil != 0 ⇒ milvet != 0 and the clear NEVER fires in DOS. Kept
       * wired with the real count (2026-09-06 case-6 decode). */
      if (milvet == 0 && open_cont != 0 && (turn >> 4) < own_cols * 4 + own_units &&
          urgency < 0x14) {
        mask &= ~0x10;
      }
      /* raw 89535-89536: the frozen census byte's bit 4, not a live scan. */
      if (own_cols == 0 && (ai_euro_20e6_presence_95f2(ctx, nation, cid) & 4) && any_dist < 7) {
        mask |= 0x10; /* −0x6a0e bit4 + close colony */
      }
      /* Raw 89539-89541: `if (-0x6a0e[cont] & 8) local_9c |= 0x10` — this
       * nation has a fortified combat unit outside any colony on the
       * continent (FUN_4962_0018 writer raw 78167-78180, port_bugs.md #1062). */
      if (ai_euro_20e6_presence_95f2(ctx, nation, cid) & 8) {
        mask |= 0x10;
      }
    }
    if (mil != 0) {
      if (mil_expand_prio != 0 || found_prio != 0) {
        mask |= 0x10;
      }
      if (ai_euro_20e6_goal_on_continent(nation, cid, 1)) {
        mask |= 0x10; /* DS:0x173c */
      }
    }
  }
  /* DS:0x1740 recall latch: absent. */
  return mask;
}

/*
 * LAB_3558 unload loop (raw ~1889-1928, decomp ~89566-89609): every carried
 * land unit whose DS:0x523d type-flag byte intersects the mask steps ashore;
 * the tile comes from thunk 2a1f_04ac → FUN_521d_06ae (the founding-tile
 * pick — dir arg mask&0x40 = founder mode, plus an is-Artillery flag).
 * Repeats until a
 * pass unloads nothing (DOS rescans the stack whenever a unit left the
 * tile). Returns local_78: 1 when any matching passenger got a direction
 * (the caller then exhausts the hull), even if its step failed.
 */
/*
 * DOS-LITERAL raw 89566-89609 unload loop:
 *   do {
 *     moved = 0; dir = -1;
 *     for (unit in tile chain, head first; dir != 8 && !moved) {
 *       if (unit is a hull) continue;
 *       dir = 04ac(nation, x, y, mask & 0x40, type == 0x0b);     // 06ae
 *       if ((DS:0x523d[type] & mask) && dir != 8) {
 *         local_78 = 1;
 *         +0x3149 = 0; 2a1f_0150(unit, dir); 0934(unit);         // step, exhaust
 *         if (unit left the tile) moved = 1;
 *       }
 *     }
 *   } while (moved);
 * The chain is newest-first (TURN2->3: the Dutch Soldier, boarded last,
 * takes (48,14) before the Pioneer; the French Soldier's landing blocks the
 * Pioneer's only tile), i.e. `cargo_ids` walked backwards. A passenger whose
 * 06ae finds no tile ends the pass even when its own flags do not match.
 */
int ai_euro_20e6_unload_by_mask(
  ColonizeTurnContext* ctx, ColonizeUnit* ship, int nation, int mask
) {
  int matched = 0; /* local_78 */
  int moved;
  do {
    moved = 0;
    int dir8 = 0;
    /* Walk the tile chain from its top (latest arrival) down: tile order,
     * not boarding order. Continuous 1589: Dutch hull 39 carries Dragoons
     * 46 and 44 chained 39 -> 46 -> 44, and DOS lands 44. Passengers are
     * off the tile walk (units_is_on_map), so the hold is sorted here. */
    int walk[COLONIZE_UNIT_CARGO_MAX];
    int nw = 0;
    for (int s = ship->cargo_count - 1; s >= 0; --s) {
      if (s >= COLONIZE_UNIT_CARGO_MAX) {
        continue;
      }
      const ColonizeUnit* q = units_get_const(ctx->units, ship->cargo_ids[s]);
      const uint64_t qo = q ? q->tile_stack_order : 0;
      int at = nw++;
      while (at > 0) {
        const ColonizeUnit* r = units_get_const(ctx->units, walk[at - 1]);
        if (r && r->tile_stack_order >= qo) {
          break;
        }
        walk[at] = walk[at - 1];
        --at;
      }
      walk[at] = ship->cargo_ids[s];
    }
    for (int k = 0; k < nw && !dir8 && !moved; ++k) {
      const int pid = walk[k];
      ColonizeUnit* p = units_get(ctx->units, pid);
      if (!p || !p->active) {
        continue;
      }
      const int t = ai_euro_20e6_dos_type(ctx->units, p);
      if (t >= 0xd && t <= 0x12) {
        continue;
      }
      const ColonizeWorld w06 = world_from_turn_ctx(ctx);
      int lx = 0;
      int ly = 0;
      if (!ai_goals_pick_founding_tile_ex_w(
            &w06, nation, ship->x, ship->y, (mask & 0x40) != 0, t == 0x0b, &lx, &ly
          )) {
        dir8 = 1;
        continue;
      }
      if ((ai_euro_20e6_type_flags(t) & mask & 0xff) == 0) {
        continue;
      }
      /* local_78 = 1 and the passenger's 0934 exhaust happen on the match,
       * whether or not the step lands it (port_bugs.md #1668). */
      matched = 1;
      const int landed =
        ai_euro_unload_pax_at(ctx, ship, p, lx, ly, UNITS_ORDER_SENTRY, p->goto_x, p->goto_y);
      p = units_get(ctx->units, pid);
      if (p) {
        p->moves = 0; /* FUN_281f_0934 */
      }
      if (landed) {
        moved = 1;
      }
    }
  } while (moved);
  return matched;
}

/*
 * DS:0x5235[type] — the @UNIT DEFENSE column, not holds. The @UNIT loader
 * (FUN_5b66_0eee raw 121108-121133) reads the NAMES row strictly in file
 * order: name ptr -> 0x5230, icon -> 0x5232, moves*3 -> 0x5234, attack ->
 * 0x5236, defense -> 0x5235, holds -> 0x5237, size -> 0x5238. So the three
 * FUN_521d_20e6 reads of `type * 0xe + 0x5235` (raw 89685-89687 `(x-10)*2`
 * with gate type < 0x11 -- land units included; raw 89801-89803 `(x-10)*8`
 * with gate type < 0x10; and the same pair in the LAB_3558 colony-sail
 * matrix, raw 86375 / 86506 / 86512) all take DEFENSE. This used to return
 * the holds column, which flattened every land type to 0 (Dragoon scored
 * (0-10)*2 = -20 instead of (3-10)*2 = -14) and under-read every warship.
 * Read from the loaded @UNIT catalog rather than a hardcoded table: the
 * kind id IS the @UNIT row (see ai_euro_20e6_dos_type).
 */
int ai_euro_20e6_unit_col5(const ColonizeUnitPool* pool, int dos_type) {
  const int ti = pool ? units_kind_type_index(pool, (ColonizeUnitKind)dos_type) : -1;
  const ColonizeUnitType* t = ti >= 0 ? units_type(pool, ti) : NULL;
  return t ? t->defense : 0;
}

/*
 * LAB_3558 colony-sail matrix (md:1933-2031) — full structural port
 * 2026-09-06, replacing the thin Series-O score for this call path.
 * Loop: own colonies not on the ship's tile; carrying Pioneers (iStack_b4)
 * additionally requires nonzero G-stance on the colony's continent (raw
 * 1946). Peace score (no military cargo):
 *   rng(0,8) + ((17 − min(pop,16))² + 2)*4 − (pop − wanted)*2
 *   +0x14 when the human holds colonies on that continent
 *   ±0x19 on the colony-wants-colonists bit (+0x1b bit 0x10 =
 *     COLONIZE_COLONY_AI_NEEDS_COLONISTS): +0x19 set, −0x19 clear. (The
 *     "else −0x25" this header used to claim was a hex/decimal slip in the
 *     SBB idiom; corrected in code and here — prior smell audit #95.)
 * War-cargo score (military cargo aboard): G-stance 0 → skip colony;
 *   − difficulty × mil × 8 when mil > 1 (DS:0xa89c)
 *   +0x32 when the human holds colonies on the continent
 *   +0x1b bit 0x40 (NEEDS_GARRISON) → +0x3c; else when open continents < 2
 *   or urgency > 0x13: bit 0x08 → +0x2d else −0xf; else −0x2d
 *   ((−0x6a0e[cid] & 7) * 8 presence term omitted — writer undecoded)
 * Shared: + idle timer (+0x8f = cargo_idle_turns); +0x1b bit 0x02
 *   (NEARBY_FRIGATE) ∧ ship != Frigate → −0x32; else bit 0x01
 *   (NEARBY_ARMED_SHIP) ∧ ship type < 0x11 → +(col5 − 10)*2;
 *   − ((dist >> 1) + 1); later ties win (DOS <=).
 * A colony without +0x1c bit 0x40 is still scored, then retargeted to the
 * nearest own bit-0x40 colony on its continent (FUN_281f_0614 -> FUN_15eb_0142
 * mode -2, raw 89692-89706); skipped only when there is none.
 * Commit threshold (md:2031): peace best > −999, war-cargo best > 0.
 * +0x1b bit 0x08 (SHORT_DEFENDERS) is written by ai_euro_colony_threat_seed_5952;
 * bit 0x04 (MILITARY_SURPLUS) is the opposite side of that pair.
 */
int ai_euro_20e6_colony_sail_pick(
  ColonizeTurnContext* ctx, const ColonizeUnit* ship, int nation, int mil, int pioneers_b4,
  int urgency, int* out_x, int* out_y
) {
  if (!ctx || !ctx->colonies || !ctx->map || nation < 0 || nation > 3) {
    return 0;
  }
  const int ship_type = ai_euro_20e6_dos_type(ctx->units, ship);
  /*
   * DS:0xa89c, raw 93110-93115: the COUNT of continents whose DS:0x95f2 byte
   * has bit 8 set (this nation has a dug-in field force there), recounted at
   * the head of every per-nation AI pass. Until 2026-09-10 this line read
   * `head.difficulty`, which is a different DS byte entirely — the writer was
   * simply unlocated. See ai_contact_continent_war_count_a89c.
   */
  const int war_cont_count = ai_contact_continent_war_count_a89c(ctx, nation);
  const int open_cont = ai_euro_20e6_open_continents(ctx, nation);
  /* MOD_AI_IMPROVEMENTS (pt7d): only colonies the hull can reach by water. */
  uint8_t* sea = NULL;
  if (ai_euro_improved(ctx, nation)) {
    sea = (uint8_t*)calloc((size_t)ctx->map->width * ctx->map->height, 1);
    if (sea && !ai_euro_sea_reach(ctx->map, ship->x, ship->y, sea)) {
      free(sea);
      sea = NULL;
    }
  }
  int best = -9999;
  int have = 0;
  int bx = 0;
  int by = 0;
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (!c->active || c->nation_id != nation) {
      continue;
    }
    if (c->x == ship->x && c->y == ship->y) {
      continue;
    }
    const int cid = map_continent_id_at(ctx->map, c->x, c->y);
    /* MOD_AI_IMPROVEMENTS (pt2 P3, pt7): with no treasury bump a hull roaming
     * with a Pioneer aboard earns nothing, so it may bring it to any own
     * colony (pt7: a Dutch Merchantman roamed with a tool-less Pioneer for 330
     * turns, its only colony's goods unsold, gold 0). */
    if (pioneers_b4 != 0 && (cid < 0 || ai_euro_continent_stance_at(nation, cid) == 0) &&
        !ai_euro_improved(ctx, nation)) {
      continue; /* md:1946: Pioneer cargo only sails at nonzero stance */
    }
    int wanted = ai_euro_colony_wanted_size(ctx->colonies, c); /* FUN_1000_8e6c */
    if (wanted > 0xc) {
      wanted = 0x10; /* md:1949-1951 clamp */
    }
    int score;
    if (mil == 0) {
      int popc = (int)c->population;
      if (popc > 0x10) {
        popc = 0x10;
      }
      score = (ctx->rng ? dos_rng_range(ctx->rng, 0, 8) : 0) +
              ((0x11 - popc) * (0x11 - popc) + 2) * 4 - ((int)c->population - wanted) * 2;
      if (cid >= 0 &&
          ai_euro_20e6_own_colonies_on(ctx, col1_rival_human(ctx->col1, ctx->human_nation), cid) != 0) {
        score += 0x14;
      }
      score += (c->ai_flags & COLONIZE_COLONY_AI_NEEDS_COLONISTS) ? 0x19 : -0x19;
    } else {
      if (cid < 0 || ai_euro_continent_stance_at(nation, cid) == 0) {
        continue; /* md:1970: war cargo needs nonzero stance */
      }
      score = 0;
      /*
       * Raw 89654-89656: `local_58 = (*(byte *)(FUN_281f_0722(colony) +
       * -0x6a0e) & 7) * 8; local_28 += local_58;` — the DS:0x95f2 presence
       * byte for the CANDIDATE colony's continent, low three bits only, so
       * natives (1) + a foreign Euro unit (2) + a foreign colony (4) each add
       * 8, up to +56. All four bit writers are decoded (raw 78167/78235/
       * 78302/78312), so the term is live since 2026-09-10; it used to be a
       * "writer undecoded" comment with no term at all. Bit 8 is masked off
       * here — it reaches this scorer only through war_cont_count.
       */
      score += (ai_euro_20e6_presence_95f2(ctx, nation, cid) & 7) * 8;
      /* Raw 89660-89662, verbatim shape: `if (a89c != 0 && 1 < mil)`. */
      if (war_cont_count != 0 && mil > 1) {
        score += war_cont_count * mil * -8;
      }
      if (ai_euro_20e6_own_colonies_on(ctx, col1_rival_human(ctx->col1, ctx->human_nation), cid) != 0) {
        score += 0x32;
      }
      if (c->ai_flags & COLONIZE_COLONY_AI_NEEDS_GARRISON) {
        score += 0x3c;
      } else if (open_cont < 2 || urgency > 0x13) {
        /* Raw 89663: DOS tests +0x1b & 8 here (short-of-defenders), not & 4. */
        score += (c->ai_flags & COLONIZE_COLONY_AI_SHORT_DEFENDERS) ? 0x2d : -0xf;
      } else {
        score -= 0x2d;
      }
    }
    score += (int)(int8_t)c->cargo_idle_turns; /* +0x8f, DOS reads signed byte */
    if (c->ai_flags & COLONIZE_COLONY_AI_NEARBY_FRIGATE) {
      if (ship_type != 0x11) {
        score -= 0x32;
      }
    } else if ((c->ai_flags & COLONIZE_COLONY_AI_NEARBY_ARMED_SHIP) && ship_type < 0x11) {
      score += (ai_euro_20e6_unit_col5(ctx->units, ship_type) - 10) * 2;
    }
    /*
     * Raw 89692-89706: a colony without +0x1c bit 0x40 keeps its score but
     * FUN_281f_0614(x, y, nation, -2) rebinds the target to the nearest own
     * bit-0x40 colony on its continent (FUN_15eb_0142, later tie wins); none
     * leaves 0x8dc6 = -1 and the candidate is skipped. Distance and the
     * picked x,y come from the rebound colony.
     */
    const ColonizeColony* dest = c;
    if ((c->colony_flags & COLONIZE_COLONY_FLAG_COASTAL) == 0) {
      const int port = ai_goals_nearest_colony_15eb_0142(
        ctx->map, ctx->colonies, c->x, c->y, nation, -2, NULL
      );
      if (port < 0) {
        continue;
      }
      dest = &ctx->colonies->colonies[port];
    }
    if (sea && !ai_euro_sea_touches(ctx->map, sea, dest->x, dest->y)) {
      continue;
    }
    const int dist = map_dos_dist(ship->x - dest->x, ship->y - dest->y);
    score -= (dist >> 1) + 1; /* iStack_b2 == 1 */
    if (score >= best) { /* DOS later-ties-win */
      best = score;
      have = 1;
      bx = dest->x;
      by = dest->y;
    }
  }
  free(sea);
  if (!have || best <= (mil == 0 ? -999 : 0)) {
    return 0; /* md:2031 commit threshold */
  }
  *out_x = bx;
  *out_y = by;
  return 1;
}
