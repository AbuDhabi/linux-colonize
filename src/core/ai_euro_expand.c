/*
 * Euro AI — goto plumbing, wagon haul (4393 work queue, 20e6 errands), colony founding + inventory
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
 *   Food-labor predicates, ai_euro_set_goto and goto/hold helpers
 *   FUN_521d_4393 work-queue haul pick + claim latches
 *   20e6 wagon errand latches (ai_euro_wagon_errand_*) and ai_euro_try_wagon_haul
 *   ai_euro_found_with_unit (colony founding) + ai_euro_colony_inventory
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
#include "core/dos_rng.h"
#include "core/europe.h"
#include "core/founding_fathers.h"
#include "core/map.h"
#include "core/popup_msg.h"
#include "core/reports.h"
#include "core/reports_names.h"
#include "core/units.h"
#include "core/units_move.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void ai_euro_set_goto(ColonizeUnit* u, int orders, int gx, int gy) {
  if (!u) {
    return;
  }
  u->orders = orders;
  u->goto_x = gx;
  u->goto_y = gy;
  /*
   * Every non-SENTRY goto write clears the port-only landfall-wait flag
   * (port_bugs.md #528) — a real order (goal-directed goto, found move, wander,
   * hunt, wagon, ship stage) means the unit is no longer just parked ashore
   * waiting for its next landfall act. Call sites that DO mean "still
   * waiting ashore" pass SENTRY and then set the flag themselves right
   * after this call (ai_euro_unload_pax_at and its three direct siblings).
   */
  if (orders != UNITS_ORDER_SENTRY) {
    u->ai_landfall_wait = false;
  }
  if (getenv("AI_SET_GOTO_TRACE")) {
    fprintf(stderr, "[goto] unit %d (%d,%d) orders %d -> (%d,%d)\n", u->id, u->x, u->y, orders,
            gx, gy);
  }
}

/*
 * Deleted 2026-09-23 (port_bugs.md #746): ai_euro_find_boardable_ship,
 * ai_euro_try_treasure_board_sail, ai_euro_treasure_gold_from_unit,
 * ai_euro_cash_one_treasure, ai_euro_try_cash_treasure_europe and
 * ai_euro_try_expected_treasure_harbor — the whole invented AI
 * "board a treasure / sail it to Europe / cash it with the Crown's cut"
 * transport economy. Every one carried a Colonization.pdf / europe.h
 * citation only.
 *
 * DOS has no such site: FUN_521d_20e6's treasure band (raw 89997-90040) is
 * cash-in-any-own-colony / walk to the nearest own colony / rendezvous /
 * destroy, and FUN_4720_049e (the AI ship cargo pick, raw 76067-76513) has no
 * `+0x3146 == '\n'` term at all, so an AI treasure is never loaded onto a
 * hull. The King-galleon/Cortes transport offer (FUN_465b_0000 raw 75800) is
 * human-control-gated (port_bugs.md #478). The invented chain also ran *ahead* of
 * the DOS walk-home arm and paid the AI the Europe `min(tax,50)` cut instead
 * of the band's untaxed face value.
 *
 * europe_cash_treasure itself is kept — it is the human FUN_48d3_06ba path.
 */

/* True when the unit (wagon or ship) still has free goods-hold capacity. */
int ai_euro_unit_hold_has_capacity(const ColonizeUnitPool* units, const ColonizeUnit* w) {
  if (!units || !w) {
    return 0;
  }
  const int n = units_goods_hold_count(units, w->id);
  if (n <= 0) {
    return 0;
  }
  for (int h = 0; h < n; ++h) {
    const int amt = units_hold_amount(units, w->id, h);
    if (amt <= 0) {
      return 1; /* empty slot (units_hold_amount folds the 255 sentinel to 0) */
    }
    if (amt < 100) {
      return 1; /* partial room */
    }
  }
  return 0;
}

/*
 * (`ai_euro_colony_haul_threshold` / `ai_euro_colony_haul_cargo_short` — the
 * shared "stock < 20 / 10 / pop*2" ladder — were deleted 2026-09-18 with the
 * last caller, the port-only short-colony ship unload arm in
 * `ai_euro_try_ship_trade_haul`. The surplus (mult 2) arm had already lost its
 * caller on the wagon side. FUN_521d_20e6 has no such test: the arrival block
 * dumps every hold unconditionally (md:3002-3007) and the delivery matrix
 * (md:2047-2139) scores destinations off the colony's own
 * cargo_produced_mask / warehouse capacity instead.)
 */

/*
 * (`ai_euro_haul_load_amount` — the OpenCol 20/10/pop*2 load chunk — was deleted
 * on 2026-09-06g together with the wagon load ladder it fed. DOS's own load
 * quantity is `min(stock[g], 100)` inside the 20e6 LOAD matrix, md:3126-3129,
 * live in `ai_euro_20e6_load_pick`'s call sites.)
 */

/*
 * Free commodity holds on a hauler — DOS `unit_type_hold_capacity(0x5237) −
 * unit->holds_occupied(+0x3150)`, the quantity the 4393 tail subtracts from a
 * work-queue slot's load count.
 */
int ai_euro_hauler_free_holds(const ColonizeUnitPool* units, const ColonizeUnit* u) {
  if (!units || !u) {
    return 0;
  }
  const int cap = units_goods_hold_count(units, u->id);
  const int used = units_holds_used(units, u->id);
  return cap > used ? cap - used : 0;
}

/*
 * Hull budget for one berth act — DOS `iStack_d2 = 0x5237[type] − +0x3150`
 * (md:3012-3016), corrected for this port's passenger substitution.
 *
 * DOS's `+0x3150` counts GOODS holds only: it is the length of the packed
 * hold arrays (`+0x3151` type nibbles, `+0x3154` amounts), bumped by
 * `FUN_15eb_30b8` on a load (decomp 13325-13333, gated on
 * `+0x3150 < 0x5237[type]`) and decremented by `FUN_15eb_317c` on an unload
 * (13352-13360). A passenger is not a hold entry at all — it is a unit parked
 * at (−2,−2) on the shared tile lists (see
 * `ai_euro_20e6_transport_assemble`).
 *
 * Passengers nonetheless cost hull in DOS, because DOS re-derives the whole
 * transport chain on every berth act: the arrival block's stale-mark clear
 * (md:2991-2997) strips `act_state == 1` from everything standing on the
 * berth tile — the previous act's passengers included, since `FUN_1427_040c`
 * flushed the (−2,−2) chain back onto that tile — and the md:3024-3051 scan
 * then RE-marks them and RE-debits `iStack_d2` by their `0x5238` size. The
 * goods matrix therefore only ever sees `capacity − goods − passengers`, and
 * `0a60`'s own "hull full" test is literally `0x5237[type] == +0x3150` after
 * that round trip (decomp 87511-87514).
 *
 * This port keeps passengers in `cargo_ids`/`aboard_ship_id` instead. At a
 * colony berth the arrival block puts them ashore first, so the mark scan
 * re-marks and re-debits them as DOS does and `cargo_ids` is empty here. The
 * AI_20E6_SHIP_DUMP=0 fallback load block skips that arrival block, so its
 * passengers stay aboard, the scan's `aboard_ship_id >= 0` skip never sees
 * them, and this loop charges the reservation DOS renews each act. Without it
 * a 2-slot Caravel ends its turn carrying 2 passengers AND a goods hold.
 */
int ai_euro_20e6_ship_hold_budget(
  const ColonizeUnitPool* units, const ColonizeUnit* ship
) {
  if (!units || !ship) {
    return 0;
  }
  int free_holds = ai_euro_hauler_free_holds(units, ship);
  for (int i = 0; i < ship->cargo_count && i < COLONIZE_UNIT_CARGO_MAX; ++i) {
    const ColonizeUnit* p = units_get_const(units, ship->cargo_ids[i]);
    const ColonizeUnitType* pt = p ? units_type(units, p->type_index) : NULL;
    free_holds -= pt ? pt->space : 1; /* 0x5238[type] */
  }
  return free_holds > 0 ? free_holds : 0;
}

/*
 * FUN_521d_4393 — pick a work-queue haul target, then run DOS's own
 * queue-decrement tail on the slot that won.
 *
 * Raw decomp (move_scoring_20e6_full.md "Raw recovered C", the
 * `LAB_OVL14_L0000__004393` block):
 *   for slot in 0..15:
 *     rec[+0] >= 0 && rec[+4] > 0                      -- live slot with work
 *     unit->origin(+0x06) != current colony index      -- never its home colony
 *     (colony ai_flags & 2) == 0 || unit type > 0x0f   -- MoW-threatened colony
 *                                                        is warship-only work
 *     score = rec[+2] / ((dist >> 2) + 1)
 *     if (score >= best && (bVar17 || rec[+5] != 0)) best = score, pick = slot
 * then the tail (ai_goals_work_consume): loads -= free holds, score scaled,
 * slot freed at zero.
 *
 * `bVar17` (raw ~1284-1306) is the "this hull may take civilian work" flag:
 * `type != 0x12` (Man-O-War) for everything, narrowed further for Privateer
 * (0x10) and Frigate (0x11) by globals this project has not resolved
 * (`0xa89b`, `0x9e52`, `0x9414`, the per-nation stride-0x13 tables at
 * `−0x6db4`/`−0x6da4`, and `FUN_1000_8b74`) — DEAD END, see the doc note.
 * The base `!= 0x12` term is what ships here; the two narrowings would only
 * *remove* warships from the queue, and in this port only wagons and
 * `ai_euro_is_cargo_ship_kind` hulls ever reach this function, so the
 * unresolved half is unreachable rather than approximated.
 *
 * OpenCol-only, kept from the pre-decode version and now sourced from the
 * colony record instead of squatting on the DOS `+4` byte: the Series R
 * specialty tie-break (+32 when the hauler already carries the target
 * colony's specialty cargo).
 *
 * No per-tick claim latch: DOS re-runs this scan on every 20e6 entry of the
 * same unit and may consume a second slot (DOSBox ref 12 -> 13).
 */
/*
 * DOS unit byte +0x314a = `ColonizeCol1Unit.origin` (record +0x06) — the
 * colony this hauler is bound to. One real, save-round-tripped byte
 * (2026-09-07; previously split across two session-local latches): the 20e6
 * LOAD matrix's ship arm writes it (md:3134-3138), the ship arrival dump
 * clears it to 0xff (md:3008), the 457e wagon walk binds it, the colony
 * tick (FUN_5952_035e) binds unbound land units standing in a colony, and
 * the delivery matrix (md:2055), the 4393 pick (:89887) and the arrival
 * gate (md:1691) read it. 0xff (any value >= 0x80 — DOS reads it as a
 * signed char) = unbound; spawn inits it so, col1_bridge round-trips it.
 */
int ai_euro_20e6_origin_get(const ColonizeUnit* u) {
  return (!u || u->col1_origin >= 0x80) ? -1 : (int)u->col1_origin;
}

void ai_euro_20e6_origin_set(ColonizeUnit* u, int colony_id) {
  if (u) {
    u->col1_origin = (colony_id < 0 || colony_id > 0x7f) ? 0xff : (uint8_t)colony_id;
  }
}


int ai_euro_4393_work_queue_haul_pick(
  ColonizeTurnContext* ctx,
  int nation_id,
  int from_x,
  int from_y,
  const ColonizeUnit* hauler,
  int* out_x,
  int* out_y
) {
  if (!ctx || !ctx->colonies || !out_x || !out_y || nation_id < 0 || nation_id >= 4) {
    return 0;
  }
  /*
   * DOS `unit+0x314a` — the colony this hauler is bound to, now the real
   * persistent `col1_origin` byte (2026-09-07): the ship arrival dump clears
   * it and the colony tick refreshes land units, so the DOS lifecycle holds
   * without the old turn-scoping (which existed only because the port had no
   * writer keeping the byte fresh).
   */
  const int bound_colony = ai_euro_20e6_origin_get(hauler);
  /* No claim replay: DOS re-runs this scan on every 20e6 entry and consumes
   * a second slot (DOSBox ref 12 -> 13: the crown Man-O-War bound St. Louis,
   * re-entered beside a Dutch hull at (51,52) and bound Bahia). */
  const int hauler_type = hauler ? ai_euro_20e6_dos_type(ctx->units, hauler) : -1;
  /*
   * DOS-LITERAL FUN_521d_20e6 raw 89877-89878 — the LAB_521d_4393 entry gate:
   * `0xc < type && type < 0x13 && (bVar20 || bVar7)` (the `local_a8 == 0 &&
   * local_6 == 0` half of the same `if` is the caller's passenger/order state,
   * still unmodelled here — port_bugs.md #818). bVar20 is now the real seed
   * (ai_euro_20e6_type_gate_no_manowar) instead of the bare `type != 0x12` stand-in, so
   * a Man-O-War no longer scores a colony haul unless bVar7's re-allow arm
   * fires. port_bugs.md #877, #818.
   */
  const int hull_gate_seed = ai_euro_20e6_type_gate_no_manowar(ctx, hauler, hauler_type); /* bVar20 */
  if (hauler_type < 0x0d || hauler_type > 0x12) {
    return 0;
  }
  if (getenv("AI_SHIP_TRACE")) { fprintf(stderr, "[4393] unit %d (%d,%d) civ %d gate %d bound %d\n", hauler ? hauler->id : -1, from_x, from_y, hull_gate_seed, ai_euro_20e6_457e_type_gate(ctx, hauler, hauler_type), bound_colony); for (int i = 0; i < AI_WORK_SLOTS; ++i) { const AiWorkSlot* w = ai_goals_work(i); if (w && w->id >= 0) fprintf(stderr, "[4393]   slot %d colony %d score %d loads %d mil %d\n", i, w->id, w->score, w->loads, w->military); } }
  if (!hull_gate_seed && !ai_euro_20e6_457e_type_gate(ctx, hauler, hauler_type)) {
    return 0; /* bVar7 */
  }
  int best_score = -1; /* DOS iStack_e2 = -1; `>=` so later ties win */
  int best_slot = -1;
  int bx = 0;
  int by = 0;
  for (int i = 0; i < AI_WORK_SLOTS; ++i) {
    const AiWorkSlot* w = ai_goals_work(i);
    if (!w || w->id < 0 || w->loads == 0) {
      continue; /* DOS: rec[+0] >= 0 && rec[+4] > 0 */
    }
    const ColonizeColony* c = colonies_get(ctx->colonies, (int)w->id);
    if (!c || !c->active || c->nation_id != nation_id) {
      continue;
    }
    /* DOS `unit+0x314a != DS:0x8dc6` (raw viceroy_unpacked.c:89887, evaluated
     * per slot right after `FUN_281f_09e6` binds THAT slot's colony) — a
     * hauler never serves the colony it is bound to. See `bound_colony`. */
    if (bound_colony >= 0 && bound_colony == (int)w->id) {
      continue;
    }
    /* DOS `(colony+0x1b & 2) == 0 || type > 0x0f`: a colony with a Man-O-War
     * nearby is only worked by warship hulls. */
    if ((c->ai_flags & COLONIZE_COLONY_AI_NEARBY_FRIGATE) != 0 && hauler_type <= 0x0f) {
      continue;
    }
    /* raw 89889-89893: FUN_281f_037a = map_dos_dist ((min >> 1) + max), not
     * Manhattan; score / ((dist >> 2) + 1). No other term: the OpenCol
     * "+32 when the hull already carries the colony's specialty" tie-break
     * that stood here has no DOS counterpart (DOSBox 1593: it swapped two
     * Dutch Merchantmen's queue picks). */
    const int d = map_dos_dist(c->x - from_x, c->y - from_y);
    const int score = (int)w->score / ((d >> 2) + 1);
    /* DOS-LITERAL raw 89898: the inner accept needs
     * `bVar20 || *(char *)(local_50 * 6 + -0x5f1f) != 0` — a hull bVar20
     * rejects may only take slots the colony flagged military (work record
     * +5 = AiWorkSlot.military). port_bugs.md #877. */
    if (score >= best_score && (hull_gate_seed || w->military != 0)) {
      best_score = score;
      best_slot = i;
      bx = c->x;
      by = c->y;
    }
  }
  if (best_slot < 0) {
    return 0;
  }
  /* DOS queue-decrement tail (raw ~2226-2242). */
  ai_goals_work_consume(best_slot, ai_euro_hauler_free_holds(ctx->units, hauler));
  *out_x = bx;
  *out_y = by;
  return 1;
}

/*
 * (`ai_euro_nearest_haul_short_colony` — the OpenCol "drive to the nearest own
 * colony that is short of something" fallback — was deleted on 2026-09-06g.
 * It was the delivery-direction consumer that forced the 0a60 registration
 * gate to stay on the OpenCol `haul_short` boolean; with the gate flipped to
 * DOS's `bVar5` the queue is a PICKUP queue and this function pulled haulers
 * the wrong way. DOS has no such scan: when LAB_521d_4393 finds no slot a
 * wagon falls to LAB_521d_457e's origin-colony walk and a ship to the 457e
 * ship arms — see the header of `ai_euro_try_wagon_haul`.)
 */

/*
 * DOS unit byte +0x3158 (col1 record +0x14 — a cargo_hold slot DOS reuses as
 * land-unit AI scratch): the wagon village-errand latch. Set by the 20e6
 * load matrix's wagon arm (md:3134-3138, iStack_34 == 0), cleared by
 * FUN_4d56_2820 at trade entry for land types (viceroy_unpacked.c:82122).
 *
 * 2026-09-06: no longer session-local. The unit array base is DS:0x3144 with
 * stride 0x1c, so +0x3158 is COL1 unit record +0x14 = cargo_hold[4]
 * (col1_save.h ColonizeCol1Unit; same arithmetic that makes +0x315b the
 * `profession` Treasure byte and +0x314a the `origin` byte), and
 * col1_bridge_capture / col1_bridge_apply now round-trip it for type 0x0c
 * units — see ai_euro_wagon_errand_* below. The byte is kept verbatim (DOS
 * only ever stores 0 or 1) so an original DOS save's value survives a
 * load→save with no rewrite.
 */
static uint8_t ai_euro_s_20e6_wagon_errand[COLONIZE_UNITS_MAX];

/*
 * DOS unit byte +0x315a — the "cower in port" counter. +0x315a = COL1 unit
 * record offset 0x16 = `col1_counter16` (col1_save.h), which the port already
 * round-trips (u->col1_counter16) — so the counter is save-persistent now, no
 * session array. The multiplexing with Europe-lane voyage turns and
 * trade-route stop packing is DOS's own (same byte), not a port shortcut.
 */

/*
 * DS:0x1734[nation] — count of colonies that registered work-queue work,
 * bumped in FUN_521d_0a60's bVar5 registration branch (:87675) and zeroed
 * only by the 20e6 berth boarding scan (:81295). Real counter since
 * 2026-09-07; the 20e6 colony-sail / unload matrices used to substitute a
 * NEEDS_GARRISON/MILITARY colony count for it.
 */
int16_t ai_euro_s_0a60_work_registered[4];

/*
 * DS:0x1734[nation] — colonies that registered work-queue work (0a60 bVar5
 * branch bumps it; only the 20e6 berth boarding scan zeroes it).
 * Session-local, not save data; extern (ai_euro_internal.h) so the other
 * ai_euro_* files and tests can reach it.
 */
int ai_euro_0a60_work_registered(int nation_id) {
  return (nation_id >= 0 && nation_id < 4) ? (int)ai_euro_s_0a60_work_registered[nation_id] : 0;
}

unsigned char ai_euro_wagon_errand_get(int unit_id) {
  if (unit_id < 0 || unit_id >= COLONIZE_UNITS_MAX) {
    return 0;
  }
  return (unsigned char)ai_euro_s_20e6_wagon_errand[unit_id];
}

void ai_euro_wagon_errand_set(int unit_id, unsigned char value) {
  if (unit_id < 0 || unit_id >= COLONIZE_UNITS_MAX) {
    return;
  }
  ai_euro_s_20e6_wagon_errand[unit_id] = (uint8_t)value;
}

void ai_euro_wagon_errand_clear_all(void) {
  memset(ai_euro_s_20e6_wagon_errand, 0, sizeof(ai_euro_s_20e6_wagon_errand));
}

/*
 * Wagon Train beat, DOS shape (FUN_521d_20e6 land arm):
 *
 *   at an own colony  -> dump every hold into it (md:3007-3012 — this IS
 *                        DOS wagon delivery), then the LOAD matrix wagon arm
 *                        (`ai_euro_20e6_load_pick` is_ship=0, at most ONE
 *                        hold: `if (type==0xc && d2>1) d2 = 1`, raw ~3025),
 *                        which on a load latches the village errand
 *                        (+0x3158 = 1, md:3136);
 *   on errand         -> the errand walker owns the wagon (md:2284-2307);
 *   otherwise         -> the work-queue tip (LAB_521d_4393), which now aims
 *                        the wagon at a colony that HAS goods — the queue is
 *                        a PICKUP queue.
 *
 * 2026-09-06g: the OpenCol specialty/produced/food-first load ladder and the
 * `ai_euro_nearest_haul_short_colony` delivery-direction fallback are DELETED
 * with the 0a60 `haul_short` → `bVar5` gate flip. The ladder existed only to
 * feed that fallback; both are replaced by the DOS load matrix above plus the
 * pickup tip below. Nothing in DOS scores "nearest colony short of X" for a
 * hauler at this point.
 *
 * 2026-09-07: the 4393 pick is ships-only here too (DOS gate `0xc < type <
 * 0x13`, raw :89877) — the wagon substitute is retired. Off-errand wagons run
 * the LAB_521d_457e origin walk (`ai_euro_20e6_wagon_origin_walk`): bind to
 * the nearest own colony, park there (`+0x314b = 0x55`), walk home, or
 * destroy when unbound off-landmass. The +0x314a binding is the real
 * `col1_origin` byte now (save-round-tripped, colony-tick refreshed).
 * Cite: move_scoring_20e6_full.md 2026-09-06d/f + 2026-09-07.
 */
/* ===== Improved inland haul (#1906) ===== */

/* New World goods an inland colony sends to the coast (crops, furs, silver
 * and the four manufactures). */
static const int k_inland_export[] = {
  COLONIZE_CARGO_SUGAR, COLONIZE_CARGO_TOBACCO, COLONIZE_CARGO_COTTON, COLONIZE_CARGO_FURS,
  COLONIZE_CARGO_SILVER, COLONIZE_CARGO_RUM, COLONIZE_CARGO_CIGARS, COLONIZE_CARGO_CLOTH,
  COLONIZE_CARGO_COATS,
};

static int ai_euro_inland_export_lots(const ColonizeColony* c) {
  int lots = 0;
  for (size_t i = 0; i < sizeof k_inland_export / sizeof k_inland_export[0]; ++i) {
    lots += c->stock[k_inland_export[i]] / 100;
  }
  return lots;
}

static bool ai_euro_colony_inland(const ColonizeColony* c) {
  return (c->colony_flags & COLONIZE_COLONY_FLAG_COASTAL) == 0;
}

/* Nearest own colony on continent `cont` that is coastal (want_coastal) or an
 * inland one with an export lot no other own wagon is already headed for. */
static const ColonizeColony* ai_euro_inland_haul_target(
  const ColonizeTurnContext* ctx, int nation, int cont, const ColonizeUnit* wagon, bool want_coastal
) {
  const ColonizeColony* best = NULL;
  int best_d = INT_MAX;
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (!c->active || c->nation_id != nation || map_continent_id_at(ctx->map, c->x, c->y) != cont ||
        ai_euro_colony_inland(c) == want_coastal) {
      continue;
    }
    if (!want_coastal) {
      if (ai_euro_inland_export_lots(c) == 0) {
        continue;
      }
      bool taken = false;
      for (int ui = 0; ui < units_slot_end(ctx->units) && !taken; ++ui) {
        const ColonizeUnit* o = &ctx->units->units[ui];
        taken = o->active && o != wagon && o->nation_id == nation && o->orders == AI_EURO_ACT_GOAL &&
                o->goto_x == c->x && o->goto_y == c->y && ai_euro_is_wagon_kind(ai_euro_unit_kind(ctx->units, o));
      }
      if (taken) {
        continue;
      }
    }
    const int d = map_dos_dist(c->x - wagon->x, c->y - wagon->y);
    if (d < best_d) {
      best_d = d;
      best = c;
    }
  }
  return best;
}

/* ===== Improved horse haul (#1971) ===== */

/* Horses wanted to arm a Dragoon (the 5952 equip arm wants more than 51;
 * under 2 none breed). A colony with twice that can spare a lot. */
#define AI_EURO_HORSES_WANTED 52

static int ai_euro_wagon_horses(const ColonizeUnitPool* units, const ColonizeUnit* wagon) {
  int n = 0;
  for (int h = 0; h < units_goods_hold_count(units, wagon->id); ++h) {
    n += wagon->hold_goods_type[h] == COLONIZE_CARGO_HORSES ? units_hold_amount(units, wagon->id, h) : 0;
  }
  return n;
}

/* Nearest own colony on `cont` short of horses that no other own wagon is
 * headed for (want_short), or the nearest with horses to spare. */
static const ColonizeColony* ai_euro_horse_haul_target(
  const ColonizeTurnContext* ctx, int nation, int cont, const ColonizeUnit* wagon, bool want_short
) {
  const ColonizeColony* best = NULL;
  int best_d = INT_MAX;
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (!c->active || c->nation_id != nation || map_continent_id_at(ctx->map, c->x, c->y) != cont ||
        (want_short ? c->stock[COLONIZE_CARGO_HORSES] >= AI_EURO_HORSES_WANTED
                    : c->stock[COLONIZE_CARGO_HORSES] < 2 * AI_EURO_HORSES_WANTED)) {
      continue;
    }
    bool taken = false;
    for (int ui = 0; want_short && ui < units_slot_end(ctx->units) && !taken; ++ui) {
      const ColonizeUnit* o = &ctx->units->units[ui];
      taken = o->active && o != wagon && o->nation_id == nation && o->orders == AI_EURO_ACT_GOAL &&
              o->goto_x == c->x && o->goto_y == c->y && ai_euro_is_wagon_kind(ai_euro_unit_kind(ctx->units, o));
    }
    if (taken) {
      continue;
    }
    const int d = map_dos_dist(c->x - wagon->x, c->y - wagon->y);
    if (d < best_d) {
      best_d = d;
      best = c;
    }
  }
  return best;
}

/* MOD_AI_IMPROVEMENTS #1971 (not DOS): ships keep no horses (#1867) and the
 * 2-horse gift is gone (4.1 C3), so a third of improved colonies never bred
 * any and armed Soldiers where DOS armed Dragoons. An idle wagon takes a lot
 * from a colony with 104+ horses (keeping 52) to the nearest one under 52 on
 * its continent. -1 = no horse haul. */
static int ai_euro_improved_horse_haul(
  ColonizeTurnContext* ctx, int nation_id, ColonizeUnit* wagon, int cont, int cid, ColonizeColony* here
) {
  if (ai_euro_wagon_horses(ctx->units, wagon) > 0) {
    if (here && here->stock[COLONIZE_CARGO_HORSES] < AI_EURO_HORSES_WANTED) {
      for (int h = units_goods_hold_count(ctx->units, wagon->id) - 1; h >= 0; --h) {
        if (wagon->hold_goods_type[h] == COLONIZE_CARGO_HORSES) {
          (void)colonies_transfer_from_unit(ctx->colonies, cid, ctx->units, wagon->id, h, NULL);
        }
      }
      return ai_euro_wagon_horses(ctx->units, wagon) > 0 ? 0 : -1;
    }
    const ColonizeColony* t = ai_euro_horse_haul_target(ctx, nation_id, cont, wagon, true);
    if (t) {
      ai_euro_set_goto(wagon, AI_EURO_ACT_GOAL, t->x, t->y);
      return 0;
    }
    for (int h = units_goods_hold_count(ctx->units, wagon->id) - 1; here && h >= 0; --h) {
      (void)colonies_transfer_from_unit(ctx->colonies, cid, ctx->units, wagon->id, h, NULL); /* nobody short now */
    }
    return -1;
  }
  if (units_first_goods_hold(ctx->units, wagon->id) >= 0) {
    return -1;
  }
  const ColonizeColony* dest = ai_euro_horse_haul_target(ctx, nation_id, cont, wagon, true);
  if (!dest) {
    return -1;
  }
  if (here && here->stock[COLONIZE_CARGO_HORSES] >= 2 * AI_EURO_HORSES_WANTED) {
    int qty = here->stock[COLONIZE_CARGO_HORSES] - AI_EURO_HORSES_WANTED;
    qty = qty > 100 ? 100 : qty;
    if (colonies_transfer_to_unit(ctx->colonies, cid, ctx->units, wagon->id, COLONIZE_CARGO_HORSES, qty) > 0) {
      ai_euro_set_goto(wagon, AI_EURO_ACT_GOAL, dest->x, dest->y);
      return 0;
    }
    return -1;
  }
  const ColonizeColony* src = ai_euro_horse_haul_target(ctx, nation_id, cont, wagon, false);
  if (!src) {
    return -1;
  }
  ai_euro_set_goto(wagon, AI_EURO_ACT_GOAL, src->x, src->y);
  return 0;
}

/* MOD_AI_IMPROVEMENTS #1906 (not DOS): DOS wagons only sell one hold to a
 * village or park at home, so inland colonies kept their exports. An improved
 * wagon carries inland export lots to the nearest own coastal colony (where
 * the hulls' pickup queue and Custom House take them) and goes back for more.
 * Returns -1 when it has no haul, and the DOS band runs. */
static int ai_euro_improved_wagon_haul(ColonizeTurnContext* ctx, int nation_id, ColonizeUnit* wagon) {
  const int cont = map_continent_id_at(ctx->map, wagon->x, wagon->y);
  if (cont < 0) {
    return -1;
  }
  const int cid = colonies_id_at(ctx->colonies, wagon->x, wagon->y);
  ColonizeColony* here = cid >= 0 ? colonies_get_mut(ctx->colonies, cid) : NULL;
  if (here && (!here->active || here->nation_id != nation_id)) {
    here = NULL;
  }
  if (ai_euro_wagon_horses(ctx->units, wagon) > 0) {
    return ai_euro_improved_horse_haul(ctx, nation_id, wagon, cont, cid, here); /* #1971 */
  }
  bool loaded = units_first_goods_hold(ctx->units, wagon->id) >= 0;
  if (loaded && here && !ai_euro_colony_inland(here)) {
    while (units_first_goods_hold(ctx->units, wagon->id) >= 0 &&
           colonies_transfer_from_unit(ctx->colonies, cid, ctx->units, wagon->id,
                                       units_first_goods_hold(ctx->units, wagon->id), NULL) > 0) {
    }
    loaded = units_first_goods_hold(ctx->units, wagon->id) >= 0;
  }
  if (!loaded && here && ai_euro_colony_inland(here)) {
    const int cap = units_goods_hold_count(ctx->units, wagon->id); /* ship_capacity is 0 off the sea */
    for (size_t i = 0; i < sizeof k_inland_export / sizeof k_inland_export[0]; ++i) {
      const int g = k_inland_export[i];
      while (here->stock[g] >= 100 && units_holds_used(ctx->units, wagon->id) < cap &&
             colonies_transfer_to_unit(ctx->colonies, cid, ctx->units, wagon->id, g, 100) > 0) {
      }
    }
    loaded = units_first_goods_hold(ctx->units, wagon->id) >= 0;
  }
  const ColonizeColony* t = ai_euro_inland_haul_target(ctx, nation_id, cont, wagon, loaded);
  if (getenv("AI_WAGON_HAUL_TRACE")) {
    fprintf(stderr, "[haul] wagon %d n%d (%d,%d) loaded %d here %d -> %d,%d\n", wagon->id, nation_id, wagon->x,
            wagon->y, loaded, cid, t ? t->x : -1, t ? t->y : -1);
  }
  if (!t) {
    return loaded ? -1 : ai_euro_improved_horse_haul(ctx, nation_id, wagon, cont, cid, here); /* #1971 */
  }
  ai_euro_set_goto(wagon, AI_EURO_ACT_GOAL, t->x, t->y);
  return 0;
}

int ai_euro_try_wagon_haul(
  ColonizeTurnContext* ctx,
  int nation_id,
  ColonizeUnit* wagon
) {
  if (!ctx || !ctx->units || !ctx->colonies || !wagon || !wagon->active) {
    return 0;
  }
  if (!ai_euro_is_wagon_kind(ai_euro_unit_kind(ctx->units, wagon))) {
    return 0;
  }
  if (ai_euro_improved(ctx, nation_id) && ctx->map) {
    const int r = ai_euro_improved_wagon_haul(ctx, nation_id, wagon);
    if (r >= 0) {
      return r;
    }
  }
  /* No cargo-flag entry gate any more: the DOS band runs for every wagon —
   * the arrival dump takes every cargo type and the 457e walk is
   * unconditional (the old has-cargo/has-capacity early-out was a
   * 4393-substitute artifact retired with it, 2026-09-07). */
  /*
   * DOS own-colony arrival block (FUN_521d_20e6 md:2996-3138): dump every
   * hold into the colony (md:3007-3012 — this IS DOS wagon delivery), then
   * the LOAD matrix wagon arm, capped at ONE hold (`if (type == 0xc && d2 >
   * 1) d2 = 1`, raw ~3025). A matrix load latches the village errand
   * (+0x3158 = 1, md:3136) and the errand walker below owns the wagon from
   * there.
   */
  if (wagon->id >= 0 && wagon->id < COLONIZE_UNITS_MAX) {
    const int cid = colonies_id_at(ctx->colonies, wagon->x, wagon->y);
    if (cid >= 0) {
      ColonizeColony* c = colonies_get_mut(ctx->colonies, cid);
      /*
       * Raw 1691 gate: for a land hauler the arrival block also needs
       * `+0x314a == uStack_62` — an UNBOUND wagon does not dump; the 457e
       * walk binds it first (one-beat delay, as in DOS) and the next entry
       * dumps. Ships have no such bind requirement.
       */
      if (c && c->active && c->nation_id == nation_id &&
          ai_euro_20e6_origin_get(wagon) == cid) {
        /* raw 90247-90250: only a hull's dump clears colony +0x8f (and
         * unbinds +0x314a); the wagon's leaves the idle counter running
         * (DOSBox independence 7->8: Bahia reads 4 after a Furs dump). */
        for (;;) {
          const int hold = units_first_goods_hold(ctx->units, wagon->id);
          if (hold < 0) {
            break;
          }
          if (colonies_transfer_from_unit(
                ctx->colonies, cid, ctx->units, wagon->id, hold, NULL) <= 0) {
            break;
          }
        }
        /*
         * port_bugs.md #812 REFUTED 2026-09-23: DOS's load loop is
         * `while (local_d2 != 0 && bVar20)` (raw 90295), and bVar20 for a
         * Wagon Train is always TRUE, so the single unguarded call below is
         * literal. Evidence: bVar20 is seeded `type != 0x12` (raw 88556) and
         * only re-derived at LAB_521d_4d2e (raw 88619-88628) — never at raw
         * 90090-90100, which holds no bVar20 write at all. LAB_521d_4d2e
         * sits inside the `local_34 == 0` band whose entry test (raw
         * 88585-88590) jumps to LAB_521d_277a when the @UNIT attack column
         * `DS:0x5236[type*0xe] < 2`; Wagon Train's attack is 0, so a wagon
         * can never reach the re-derivation. The 0x11/0x10 refinements (raw
         * 88557-88573) are Frigate/Privateer only. `local_d2` is already
         * capped to 1 for type 0xc (md:3024-3025), so one call = one pass.
         * Lead (NOT fixed here): bVar20 does gate the SHIP load loop —
         * Man-O-War 0x12 never loads, Frigate/Privateer are conditional.
         */
        int g = ai_euro_20e6_load_pick(ctx, c, nation_id, 0);
        /* MOD_AI_IMPROVEMENTS #1906 (not DOS): an improved wagon takes no food
         * or horses to a village; with more wagons the errands took the food
         * colonies grow on (Viceroy population 95 to 81 over 50 replays). */
        if ((g == COLONIZE_CARGO_FOOD || g == COLONIZE_CARGO_HORSES) && ai_euro_improved(ctx, nation_id)) {
          g = -1;
        }
        if (g >= 0) {
          int qty = (int)c->stock[g];
          if (qty > 100) {
            qty = 100; /* md:3126-3129 */
          }
          if (qty > 0 &&
              colonies_transfer_to_unit(ctx->colonies, cid, ctx->units, wagon->id, g, qty) >
                0) {
            ai_euro_wagon_errand_set(wagon->id, 1);
            /* DOS's land arm writes only +0x3158 here (md:3136) — the
             * wagon's +0x314a stays bound to this, its home colony. */
            if (getenv("AI_20E6_LOAD_TRACE")) {
              fprintf(
                stderr, "[load] wagon %d n%d colony %d cargo %d qty %d errand\n",
                wagon->id, nation_id, cid, g, qty
              );
            }
          }
        }
      }
    }
    /*
     * Village-errand walker (md:2284-2307 + 4528 AI arm case 1): an errand
     * wagon ignores the haul chain — goto the nearest same-landmass village
     * (capital distance halved, min 1), trade via the 2820 shell on arrival,
     * destroy when no village shares the landmass (LAB_47b9).
     */
    if (ai_euro_wagon_errand_get(wagon->id)) {
      const int r = ai_euro_20e6_wagon_village_errand(ctx, nation_id, wagon);
      if (r) {
        return r; /* 2 = act over (adjacency trade), see the errand */
      }
    }
  }
  /*
   * LAB_521d_457e origin walk (md:2256-2289) — the DOS home of an off-errand
   * wagon. Replaces the retired "wagons peel the ships-only 4393 queue"
   * substitute (divergence closed 2026-09-07): bind to the nearest own colony
   * when unbound, park at the bound colony (orders 0x55), walk home
   * otherwise, destroy when unbound with no own colony on this landmass.
   */
  return ai_euro_20e6_wagon_origin_walk(ctx, nation_id, wagon);
}


/*
 * port_bugs.md #610: the invented AI pioneer improvement planner
 * (`ai_euro_try_pioneer_improve` / `_improve_target` / `_tile_can_plow` /
 * `_tile_can_road` / `AI_EURO_IMPROVE_TIMER_MIN`) is gone. It cited only
 * Colonization.pdf: DOS's AI never writes `+0x314c = 8` (the sole writer of
 * order 8 in the image is the human ORDERS UI, raw 42511), never scans a
 * colony ring for an improvable tile, has no plow-before-road rule, no MD<=3
 * limit and no prefer-Hardy rule. The two real DOS arms replace it:
 * `ai_euro_20e6_build_road_arm` (FUN_521d_20e6 raw 90183-90206, #611) and
 * `ai_euro_5952_improve_best_plot` (FUN_5952_035e raw 94470-94551, #612).
 */

void ai_euro_found_with_unit(ColonizeTurnContext* ctx, ColonizeUnit* founder, int nation_id) {
  if (!ctx || !ctx->colonies || !ctx->map || !founder || !founder->active) {
    return;
  }
  /* MOD_AI_IMPROVEMENTS (not DOS): the site scan's war-enemy skip, held here
   * too for founders bound by a goal picked before the enemy came. */
  if (!colonies_can_found(ctx->colonies, ctx->map, founder->x, founder->y) ||
      (ai_euro_improved(ctx, nation_id) &&
       ai_euro_improved_war_enemy_near(ctx, nation_id, founder->x, founder->y, 3, true))) {
    /* Port-only refusal (DOS 1ba8 checks only the 48-colony cap; colonies_found
     * re-runs this test). It returns before the 0x77b2 stamp: no DOS founding
     * is attempted here, so nothing is stamped. FUN_479b_076e's entry writes still happen, as on
     * the 09b2 = -1 path below: +0x315a = 0, +0x314c = 0 (raw 76978-76979),
     * FUN_281f_0934 (raw 77008). port_bugs.md #1445. */
    founder->col1_counter16 = 0;
    founder->orders = UNITS_ORDER_NONE;
    units_mp_exhaust_unit(ctx->units, founder->id);
    return;
  }
  int tools = 0;
  int muskets = 0;
  int horses = 0;
  units_founder_loot(ctx->units, founder->id, &tools, &muskets, &horses);
  /*
   * FUN_479b_076e -0x77b2 stamp — see ai_goals.h AiNationPlanScratch. DOS
   * writes it (and marks the founder spent via FUN_281f_0934) BEFORE the
   * FUN_291f_09b2 -> FUN_364b_1ba8 creation call, so a creation that fails
   * its `local_4 < 0` return still leaves the scratch stamped; the port used
   * to stamp it only on success (port_bugs.md #971).
   */
  ai_goals_note_colony_founded(
    ctx->col1_ok ? ctx->col1 : NULL, nation_id, ctx->turn_number ? (int)*ctx->turn_number : 0
  );
  /*
   * port_bugs.md #1074: FUN_479b_076e (raw 76961-77047) never prices or pays for
   * Indian land and stamps no 0x10 purchased bit — no FUN_281f_0d78 /
   * FUN_4cc6_07c2 / FUN_281f_0af6 call in the body. The AI's land purchase is
   * FUN_479b_00ca (raw 76673), reached only from the Pioneer work bodies
   * FUN_479b_01a6 / FUN_479b_0526 (raw 76841, 76939), ported in
   * units_pioneer_native_land_tail. The invented found-time purchase and its
   * short-gold gate are gone: founding goes straight to the allocator.
   */
  const int cid = colonies_found(
    ctx->colonies,
    ctx->map,
    founder->x,
    founder->y,
    nation_id,
    founder->type_index,
    founder->profession,
    tools,
    muskets,
    horses
  );
  if (cid < 0) {
    /*
     * FUN_479b_076e on a -1 from FUN_291f_09b2 -> FUN_364b_1ba8 (48-colony
     * table full, raw 58029): it has already cleared +0x315a and +0x314c at
     * entry and run FUN_281f_0934 (-> FUN_1427_155e: spent := full allotment)
     * on the founder, then returns. The founder survives on its tile, idle
     * and out of moves.
     */
    colonies_skip_next_name(ctx->colonies, nation_id); /* FUN_479b_0000 ran first (#1591) */
    if (ctx->col1_ok && ctx->col1 && nation_id >= 0 && nation_id < 4) {
      ctx->col1->player[nation_id].founded_colonies = (uint8_t)ctx->colonies->name_next[nation_id];
    }
    founder->col1_counter16 = 0;     /* +0x315a = 0 */
    founder->orders = UNITS_ORDER_NONE; /* +0x314c = 0 */
    units_mp_exhaust_unit(ctx->units, founder->id); /* FUN_281f_0934 */
  }
  if (cid >= 0) {
    ai_goals_note_colony_created(nation_id); /* FUN_364b_1ba8 raw 58029, #1600 */
    const ColonizeWorld rw = world_from_turn_ctx(ctx);
    colonies_reveal_founded_w(&rw, cid); /* FUN_364b_1ba8 raw 58118-58124 Coronado */
    /* DOS-LITERAL FUN_364b_1ba8 raw 58089: the success path's second
     * FUN_281f_0c22 runs FUN_15eb_3956 -> 394c -> 1f72, whose last
     * FUN_15eb_0bd4(1,9) (raw 12688) -> 0b96 -> 0b52 `push bp` (raw 10122)
     * stores 0b96's frame pointer 0xe7d6 at SS:e7c4, the next 20e6's
     * local_ea. Nothing deeper runs before 076e returns to 5b66, so every
     * later 20e6 of the nation sees it until the next flood / 022e write
     * (DOSBox VR_SOUND from-load america 105, BPM on e7c4, 2026-10-23:
     * Boston's founding leaves e7d6 and the next English Dragoon border-parks;
     * port_bugs.md #1135). The colony-table-full return skips both 0c22s. */
    ctx->ai_euro_wander_stack_word = 0xe7d6;
    units_despawn(ctx->units, founder->id);
    if (ctx->col1_ok && ctx->col1 && nation_id >= 0 && nation_id < 4) {
      /* FUN_479b_0000 bumps only while names remain; the pool counter caps it. */
      ctx->col1->player[nation_id].founded_colonies = (uint8_t)ctx->colonies->name_next[nation_id];
    }
    /* port_bugs.md #971: FUN_479b_076e repositions no unit but the founder. The
     * fitted post-founding Pioneer/Soldier re-aims that stood here are gone;
     * the pioneer's DOS move comes from the 20e6 explore ring (coastal-only
     * candidates, ai_euro_land_explore_scan_target). */
  }
  /* port_bugs.md #1034a: ai_euro_prefer_peace_construction (last #483 survivor,
   * a founding-turn Docks stand-in) was called here; gated off alone
   * 2026-10-02 it moved no golden bip and no ctest -- deleted. */
}

/*
 * `ai_euro_join_colony` (the bare colonies_admit_unit_w wrapper) is gone with
 * its last caller, the invented LABOR/COLONY arrival join. Every surviving
 * admission goes through the arm that owns it: FUN_5952_035e's colony-tick
 * tile re-scan (ai_euro_5952_absorb_equip, raw 94231-94274) and the expert
 * field/workplace assign arms, which admit *and* seat the colonist.
 */

/* --- inventory (6d8e steps 1–3) ---------------------------------------- */

/* FUN_5952_035e turn-top counters and origin binding, before threat census. */
void ai_euro_5952_colony_counters(
  ColonizeTurnContext* ctx, int nation_id, ColonizeColony* c
) {
    /* FUN_5952_035e thin: INC cargo_idle_turns (+0x8f) + improve_timer (+0x8c)
     * cap 0x7f. */
    if (c->cargo_idle_turns < 0x7f) {
      c->cargo_idle_turns++;
    }
    if (c->improve_timer < 0x7f) {
      c->improve_timer++;
    }
    /*
     * FUN_5952_035e origin refresh (colony_tick_5952_035e.md raw ~348): every
     * LAND unit in this colony's tile stack whose +0x314a origin is unbound
     * (< 0) is bound to this colony (`unit->origin = DS:0x8dc6`). This is the
     * DOS writer that keeps the persistent origin byte from drifting — the
     * 4393 pick, the 20e6 arrival gate and the 457e wagon walk all read it.
     */
    if (ctx->units) {
      /* Slot walk (audit second-wave Leads 2, 2026-09-10): the loop variable
       * is an ARRAY index, not a unit id — see the ai_euro_refresh_continent_
       * stance note. */
      for (int slot = 0; slot < units_slot_end(ctx->units); ++slot) {
        ColonizeUnit* su = &ctx->units->units[slot];
        /* FUN_281f_07e0/02e4 walk the tile chain, riders of a docked ship
         * included (raw 94047-94060, port_bugs.md #1642). */
        if (su->nation_id != nation_id || !units_in_tile_chain(ctx->units, su, c->x, c->y)) {
          continue;
        }
        const int t = ai_euro_20e6_dos_type(ctx->units, su);
        if (t >= 0x0d && t <= 0x12) {
          continue; /* DOS gate: type < 0xd || type > 0x12 — land only */
        }
        if (su->col1_origin >= 0x80) {
          su->col1_origin = (uint8_t)c->id;
        }
      }
    }
}

void ai_euro_colony_inventory(ColonizeTurnContext* ctx, int nation_id) {
  AiEuroInventory* inv = ai_goals_inventory(nation_id);
  if (!inv || !ctx) {
    return;
  }
  ai_goals_inventory_clear(nation_id);
  inv->colony_count = colonies_count_for_nation(ctx->colonies, nation_id);
  /* FUN_521d_03d0 via thunk FUN_2a1f_0494, same (nation, total colonies)
   * call as ai_euro_europe.c / ai_euro_goals.c / ai_euro_ship.c. */
  inv->urgency = ai_goals_founding_expansion_urgency(
    nation_id, ctx->colonies ? ctx->colonies->colony_count : 0
  );

  /*
   * The invented "5cf6-shaped" per-colony tools / muskets / food shortage
   * tallies (inv->*_short) were deleted 2026-11-09 (port_bugs.md #1648):
   * nothing read them, and DOS has no such tally.
   *
   * The 11-cargo "surplus haul ladder" that used to refresh +0x8d here was
   * a port invention (its own comment read "FUN_5952_0306 thin"), and it
   * ran in the wrong body besides. DOS's only +0x8d writers in the AI turn
   * are FUN_5952_035e's five FUN_5952_0306 calls, now ported literally as
   * ai_euro_5952_build_pref_0306 and hosted at DOS's position inside the
   * colony tick (2026-09-18).
   */
}

/*
 * The "unit inventory" step (FUN_521d_6d8e's own per-unit prelude, raw
 * 93147-93172) used to live here as a per-Pioneer `inv->muskets_short--`.
 * That was a mis-aimed double-port: the DOS prelude's per-unit arm decrements
 * the TOOLS demand counter DS:0xa0da (raw 93168-93170, "the Pioneers already
 * in the field cancel the tools demand"), never the Muskets counter 0xa0db,
 * and that arm is already ported faithfully in `ai_euro_5d04_cb_colony_needs`
 * (the 0xa0da/0xa0db writer the 5d04 hire matrix actually reads). Deleted
 * 2026-09-09 (smell audit #35): nothing here is unported, so no replacement
 * step is needed (`inv->*_short` itself was deleted, #1648).
 */

/* --- 5d04 planning / hire ---------------------------------------------- */

int ai_euro_is_wagon_kind(ColonizeUnitKind kind) {
  /* @UNIT row 12 is "Wagon Train"; no roster spells it "Supply Train". */
  return kind == UNITS_KIND_WAGON;
}
