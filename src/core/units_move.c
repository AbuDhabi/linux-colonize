#include "core/units.h"
#include "core/bytes.h"

/*
 * Movement, orders, pathfinding, goto/follow & route caching.
 *
 * Sections:
 *  - Unit movement, orders & basic order commands (units_try_move .. units_order_trade_route)
 *  - Disband/wake, goto/follow flood-fill & greedy pathfinding (units_dump_cargo_overboard .. units_greedy_next_step)
 *  - Coarse-grid route caching & goto step advancement (units_coarse_domain_tile .. units_advance_goto)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/ai_contact.h"
#include "core/ai_diplo.h"
#include "core/col1_save.h"
#include "core/dos_buggy.h"
#include "core/combat_analysis.h"
#include "core/combat_strength.h"
#include "core/europe.h"
#include "core/founding_fathers.h"
#include "core/mods.h"
#include "core/popup_msg.h"
#include "core/reports.h"
#include "core/sound.h"
#include "core/strutil.h"
#include "core/unit_chrome.h"
#include "core/village_trade_intel.h"
#include "core/woodcut.h"
#include "platform/diagnostics.h"
#include "core/units_internal.h"
#include "core/units_cargo.h"

/* ===================== Unit movement, orders & basic order commands (units_try_move .. units_order_trade_route) ===================== */

/*
 * FUN_465b_0000 LAB_465b_0673 (raw 75661-75664): a mover that is not the
 * human ORs FUN_281f_0826(dest, own nation) — the dest owner bit plus every
 * nation watching dest — into its vis via 07fe = FUN_1427_0c72, which walks
 * from the mover along `prev` (004a). Runs before the attack (0a14) and
 * before the move; a mover is cleared again by 08da on arrival, so the bits
 * stick on an attacker and on the units behind it on the tile it leaves.
 * DOSBox 1596: a Dutch hull leaving Vlissingen left France's bit on the
 * colonist behind it.
 */
void units_465b_0673_vis_or(
  ColonizeUnitPool* pool, const ColonizeWorldMap* map, ColonizeUnit* unit, int dest_x, int dest_y
) {
  if (!map || unit->nation_id < 0 || unit->nation_id == g_units_combat_human_nation) {
    return;
  }
  const uint8_t mask = units_vis_mask_for_tile(map, dest_x, dest_y, unit->nation_id);
  if (!mask || !units_is_on_map(unit)) {
    unit->col1_vis_mask |= mask;
    return;
  }
  for (int i = 0; i < units_slot_end(pool); ++i) {
    ColonizeUnit* o = &pool->units[i];
    if (!units_is_on_map(o) || o->x != unit->x || o->y != unit->y ||
        o->tile_stack_order > unit->tile_stack_order) {
      continue;
    }
    o->col1_vis_mask |= mask;
    for (int c = 0; c < o->cargo_count; ++c) {
      ColonizeUnit* pax = units_get(pool, o->cargo_ids[c]);
      if (pax && pax->active) {
        pax->col1_vis_mask |= mask;
      }
    }
  }
}

/*
 * FUN_465b_0000 raw 75660-75696: `local_1c` = the human (DS:0x5396) sees this
 * move — it is the human's own unit, or the mover carries the human's bit
 * once the 0673 OR above has run (that OR already folds in FUN_281f_0970, the
 * human watching the destination). Then `FUN_281f_07d6(unit, DS:0x5396)` =
 * FUN_1427_09ac ORs the human's bit into the mover's whole ORIGIN chain,
 * before 0916 detaches it (DOSBox independence 10->11: a crown wagon leaving
 * Bahia marks the Cavalry left behind as seen by the Dutch).
 */
void units_465b_07d6_human_or(
  ColonizeUnitPool* pool, const ColonizeUnit* unit, const ColonizeCol1Save* col1
) {
  const int human = g_units_combat_human_nation;
  if (human < 0 || human > 3 || !units_is_on_map(unit)) {
    return;
  }
  const uint8_t bit = (uint8_t)(1u << human);
  /* raw 75660: local_1c starts as DS:0x53a2, show entire map. */
  const bool show_all = col1 && col1->head.show_entire_map;
  if (!show_all && unit->nation_id != human && (unit->col1_vis_mask & bit) == 0) {
    return;
  }
  for (int i = 0; i < units_slot_end(pool); ++i) {
    ColonizeUnit* o = &pool->units[i];
    if (o->active && o->x == unit->x && o->y == unit->y) {
      o->col1_vis_mask |= bit;
    }
  }
}

/* ===== units_try_move_w = FUN_465b_0000 move/enter dispatcher (port_bugs.md #1107) =====
 * Split by gameplay concern in DOS order; units_move_ctx (units_internal.h)
 * holds every local that crosses stages. Stages write the mutable fields
 * (unit, village_temp, combat_attack_entry, foreign_colony_entry, ...)
 * through the ctx directly, so there is no alias to write back on an early
 * return. Immutable inputs are aliased per stage for readability.
 * ===================================================================== */

/* Port pre-checks (not 465b exits): unit exists, on the map, has MP, and the
 * destination is one of the 8 neighbours. */
COLONIZE_INTERNAL UnitsMoveStatus units_move_validate(units_move_ctx* c) {
  ColonizeUnitPool* const pool = c->pool;
  const int unit_id = c->unit_id;
  const int dest_x = c->dest_x;
  const int dest_y = c->dest_y;

  g_units_last_combat = 0;
  g_units_last_enter_reason = COLONIZE_ENTER_BLOCKED;
  g_units_465b_settled = true; /* the port's pre-checks are not 465b exits */
  c->unit = units_get(pool, unit_id);
  ColonizeUnit* const unit = c->unit;
  if (!unit || !c->map) {
    return UNITS_MOVE_RETURN_FALSE;
  }
  if (unit->aboard_ship_id >= 0) {
    return UNITS_MOVE_RETURN_FALSE;
  }
  if (units_remaining_mp(pool, unit_id) <= 0) {
    g_units_last_enter_reason = COLONIZE_ENTER_NO_MP;
    return UNITS_MOVE_RETURN_FALSE;
  }
  if (unit->x == dest_x && unit->y == dest_y) {
    return UNITS_MOVE_RETURN_FALSE;
  }
  const int dx = dest_x - unit->x;
  const int dy = dest_y - unit->y;
  if (dx < -1 || dx > 1 || dy < -1 || dy > 1 || (dx == 0 && dy == 0)) {
    return UNITS_MOVE_RETURN_FALSE;
  }

  /* Fortification defense uses defender's colony tile (set before combat). */
  units_set_combat_colonies(c->colonies);
  g_units_indian_combat_vent_done = false;
  return UNITS_MOVE_CONTINUE;
}

/* Village temp defender + the 465b enter probe. */
COLONIZE_INTERNAL UnitsMoveStatus units_move_probe(units_move_ctx* c) {
  ColonizeUnitPool* const pool = c->pool;
  ColonizeCol1Save* const col1 = c->col1;
  ColonizeUnit* const unit = c->unit;
  const int dest_x = c->dest_x;
  const int dest_y = c->dest_y;

  /*
   * Village Attack empty tile (FUN_5fef_1b0e): spawn a temporary Brave from
   * dwelling stocks — do not drag nearby map Braves. Cite: 1b0e local_8a arm.
   */
  if (col1 && unit->nation_id >= 0 && unit->nation_id <= 3) {
    c->village_nation = units_tribe_nation_at(col1, dest_x, dest_y);
    if (c->village_nation >= 4) {
      c->village_temp = units_spawn_village_temp_defender(
        pool, col1, dest_x, dest_y, c->village_nation, c->unit_id
      );
    }
  }

  c->reason = units_enter_probe_w(
    c->w,
    unit->type_index,
    dest_x,
    dest_y,
    c->unit_id
  );
  g_units_last_enter_reason = c->reason;
  g_units_465b_settled = false; /* 465b body from here: bVar5 = false (raw 75449) */
  return UNITS_MOVE_CONTINUE;
}

/* FUN_281f_04ca(DS:0x83a6) on the third clause of the LAB_465b_05ca gate
 * (raw 75649); see units_internal.h. */
void units_465b_04ca_reseed(const ColonizeWorld* w, ColonizeDosRng* rng) {
  if (w && rng && w->rng_reseed_set) {
    dos_rng_seed(rng, w->rng_reseed);
  }
}

/* COLONIZE_ENTER_BOARD: land unit steps onto an own ship's ocean tile. */
COLONIZE_INTERNAL UnitsMoveStatus units_move_board(units_move_ctx* c) {
  ColonizeUnitPool* const pool = c->pool;
  const ColonizeWorldMap* const map = c->map;
  const ColonizeColonyPool* const colonies = c->colonies;
  ColonizeDosRng* const rng = c->rng;
  ColonizeUnit* const unit = c->unit;
  const int unit_id = c->unit_id;
  const int dest_x = c->dest_x;
  const int dest_y = c->dest_y;

  if (c->village_temp >= 0) {
    units_despawn(pool, c->village_temp);
    c->village_temp = -1;
  }
  const ColonizeUnitType* mover_ty = units_type(pool, unit->type_index);
  const int board_need = (mover_ty && mover_ty->space > 0) ? mover_ty->space : 1;
  const int ship_id =
    units_find_boardable_ship(pool, dest_x, dest_y, unit->nation_id, board_need);
  if (ship_id < 0) {
    g_units_last_enter_reason = COLONIZE_ENTER_BLOCKED_DOMAIN;
    return UNITS_MOVE_RETURN_FALSE;
  }
  /*
   * DOS-LITERAL FUN_465b_0000 (port_bugs.md #714): DOS has no boarding branch.
   * Walking onto an ocean tile that carries an own ship is the ordinary
   * step, so it runs LAB_465b_05ca's cost/allow gate exactly like a land
   * step (raw 75638-75651):
   *   cVar7 = spent; spent += local_40;   // local_40 = terr*3, ocean = 3
   *   ... shore-cross exhaust (also inside `if (!bVar4)`) ...
   *   if (local_40 <= iVar13 || cVar7 == '\0' || (04ca(0x83a6), bVar4)) commit;
   *   else roll = range(1, local_40) and commit only if roll <= iVar13.
   * The port used to require nothing but `remaining > 0`, so a unit with a
   * sliver of MP always got aboard for free. The charge is applied ahead of
   * the gate in DOS, so a refused board still burns the step — and the
   * whole allotment when the step crossed the waterline.
   */
  {
    const int board_cost = units_move_cost(pool, unit_id, map, dest_x, dest_y);
    const int board_left = units_remaining_mp(pool, unit_id);
    const bool board_full = board_left >= units_max_mp(pool, unit_id);
    bool board_allow = board_cost <= board_left || board_full;
    if (!board_allow && rng) {
      /* Raw 75649 reseed before the raw 75825 roll, as the step gate
       * (port_bugs.md #842, #1443). */
      units_465b_04ca_reseed(c->w, rng);
      board_allow = dos_rng_range(rng, 1, board_cost > 0 ? board_cost : 1) <= board_left;
    }
    if (!board_allow) {
      units_mp_charge(pool, unit, board_cost);
      if (units_move_crosses_shore(map, colonies, unit->x, unit->y, dest_x, dest_y)) {
        units_mp_exhaust(pool, unit);
      }
      g_units_last_enter_reason = COLONIZE_ENTER_NO_MP;
      g_units_465b_settled = true; /* raw 75825-75830: the gamble lost */
      return UNITS_MOVE_RETURN_FALSE;
    }
  }
  /* The plain step's LAB_465b_0673 ORs (raw 75661-75664, 75695-75697)
   * run before 0916 on every allowed step, the board included. */
  units_465b_0673_vis_or(pool, map, unit, dest_x, dest_y);
  units_465b_07d6_human_or(pool, unit, c->col1);
  if (unit->orders == UNITS_ORDER_SENTRY || unit->orders == UNITS_ORDER_FORTIFY ||
      unit->orders == UNITS_ORDER_FORTIFIED) {
    unit->orders = UNITS_ORDER_NONE;
  }
  const int ox = unit->x;
  const int oy = unit->y;
  const bool had_focus = pool->selected_id == unit_id;
  if (!units_board(pool, unit_id, ship_id)) {
    g_units_last_enter_reason = COLONIZE_ENTER_BLOCKED;
    return UNITS_MOVE_RETURN_FALSE;
  }
  /*
   * DOS 465b_05ca: walking aboard from open shore CROSSES the waterline
   * with no colony on either end, so moves_spent is forced to max_mp — the
   * passenger is done for the turn and FUN_4720_015c will not offer it
   * landfall (spent < max_mp test, viceroy_unpacked.c:76014-76017).
   * units_board zeroes moves as a park flag, which cannot tell that
   * spend apart from a fresh in-port load; mark it explicitly.
   * port_bugs.md #423.
   *
   * Shore-crossing is the ONLY reachable spend here: this function bails out
   * with COLONIZE_ENTER_NO_MP above (`units_remaining_mp(...) <= 0`) before
   * any boarding can happen, so a unit that had already burnt its allotment
   * never reaches the board branch at all. The old "was the pre-boarding
   * zero a park or a real spend?" discriminator was therefore dead and is
   * gone (smell audit 2026-09-10 A4); if the MP gate above is ever relaxed
   * to let a spent unit board, that half of the rule has to come back here.
   */
  {
    ColonizeUnit* boarded = units_get(pool, unit_id);
    if (boarded && units_move_crosses_shore(map, colonies, ox, oy, dest_x, dest_y)) {
      boarded->mp_spent_turn = 1;
      boarded->aboard_moves = 0;
    } else if (boarded && boarded->aboard_moves > 0) {
      /* Boarding from a colony tile is an ordinary step: 465b's ADD charges
       * the water tile's cost to the spent byte the passenger then carries
       * (port_bugs.md #544). Spent at or past max = no landfall this turn. */
      int cost = map_move_spent_thirds(map, ox, oy, dest_x, dest_y);
      if (cost < 1) {
        cost = 1;
      }
      boarded->aboard_moves = boarded->aboard_moves > cost ? boarded->aboard_moves - cost : 0;
      if (boarded->aboard_moves == 0) {
        boarded->mp_spent_turn = 1;
      }
    }
  }
  units_465b_board_wake_focus(pool, unit_id, ship_id, had_focus);
  units_occupancy_refresh_tile(pool, ox, oy, unit_id);
  units_occupancy_refresh_tile(pool, dest_x, dest_y, -1);
  /* No boarding branch in DOS, so the step also takes the raw 75704 slide
   * (FUN_112b_0eb6) and its departure-tile edge scroll. The passenger is off
   * the map now, so units_move_watch_notify would skip it; call the watch. */
  units_move_watch_fire(pool, map, colonies, unit_id, ox, oy, dest_x, dest_y, c->vis_before);
  /* The board is 465b's plain step (raw 75711-75723), so its tail still runs
   * 0984 -> FUN_5bfb_3180 (raw 75794-75797). With a land mover on water only
   * the sentry-wake arm applies (raw 98628-98646; the naval arms need a hull,
   * the facing and encounter arms a land tile). 3180 reads the mover's
   * nation and the destination (param_2/3), which the receiving ship
   * shares; the boarded passenger is off the map. */
  units_sentry_wake_scan(pool, map, colonies, ship_id);
  g_units_last_enter_reason = COLONIZE_ENTER_BOARD;
  g_units_last_board_pax_id = unit_id;
  /* Plain step: bVar5 = true (raw 75829), so the 0bd1 tail is skipped. */
  g_units_465b_settled = true;
  return UNITS_MOVE_RETURN_TRUE;
}

/* FUN_465b_0000 raw 75505-75508 test: a computer (control != 0) or native
 * mover with fewer than 3 thirds left, the set LAB_465b_01ce stops. */
static bool units_465b_01ce_low_mp_ai(const units_move_ctx* c) {
  const int n = c->unit->nation_id;
  return c->col1 && units_remaining_mp(c->pool, c->unit_id) < UNITS_MP_PER_TILE &&
         (n > 3 || (n >= 0 && c->col1->player[n].control != 0));
}

/* Probe reasons that abort the move with no fight and no charge. */
COLONIZE_INTERNAL UnitsMoveStatus units_move_denied(units_move_ctx* c) {
  const ColonizeEnterReason reason = c->reason;
  /*
   * FUN_465b_0000 raw 75496-75500 -> FUN_2a1f_015e -> FUN_5f7a_0662: a Euro
   * mover bumping another Euro nation's colony (FUN_281f_07be >= 0, bVar4)
   * runs 0662 BEFORE the 01ce / attack-column arms. 0662 sends a Scout to
   * FUN_5f7a_000e (a computer nation gets local_8 = 3 -> returns 0) and any
   * type with a cargo column (DS:0x5237 != 0: Wagon Train, every hull) to
   * FUN_5f7a_020e, which returns 1 for every computer nation (raw 98917-
   * 98920); a non-zero result spends the whole allotment (raw 99082) and
   * 465b leaves through LAB_0bd1 (orders cleared, +0x315a bumped). The human
   * runs the same arms through game_loop_orders. Independence seed-100
   * 7 -> 8: the crown's captured wagon bumps rebel Bahia once, counter 1,
   * and is not drained again.
   *
   * BLOCKED_DOMAIN too (port_bugs.md #1441): the probe gives it to a ship
   * bumping a foreign colony that holds a land garrison, but FUN_4720_015c
   * (raw 75940-76059) lets a hull onto a tile whose settlement owner is 0..3
   * (local_c = 1), so DOS reaches the same 015e -> 0662 -> 0694 -> 020e
   * hand-off and the computer hull is spent (raw 99077-99082).
   */
  if ((reason == COLONIZE_ENTER_BOUNCE_FOREIGN || reason == COLONIZE_ENTER_BLOCKED ||
       reason == COLONIZE_ENTER_BLOCKED_DOMAIN) &&
      c->colonies && c->col1 && c->unit->nation_id >= 0 && c->unit->nation_id <= 3 &&
      c->col1->player[c->unit->nation_id].control != 0) {
    const ColonizeColony* fc =
      colonies_get(c->colonies, colonies_id_at(c->colonies, c->dest_x, c->dest_y));
    const ColonizeUnitType* ty = units_type(c->pool, c->unit->type_index);
    if (fc && fc->active && fc->nation_id >= 0 && fc->nation_id <= 3 &&
        fc->nation_id != c->unit->nation_id && units_goods_hold_count(c->pool, c->unit_id) > 0 &&
        !(ty && units_type_kind(ty) == UNITS_KIND_SCOUT)) {
      units_mp_exhaust(c->pool, c->unit); /* FUN_281f_0934, raw 99082 */
    }
  }
  /* FUN_465b_0000 raw 75505-75508, right after the 0662 hand-off and before
   * the attack-column bounce and the treaty band: a computer or native mover
   * with fewer than 3 thirds left stepping onto another nation's tile (bVar4)
   * goes to LAB_465b_01ce, FUN_281f_0934. The port's peace/foreign bounces
   * returned from this stage first, so the unit kept its remainder and was
   * drained again (America seed-100 save 63: a Dutch Dragoon with 1 third
   * beside Barbados border-parked 'F' where DOS leaves it on '1'). */
  if ((reason == COLONIZE_ENTER_BOUNCE_FOREIGN || reason == COLONIZE_ENTER_BOUNCE_PEACE) &&
      units_465b_01ce_low_mp_ai(c)) {
    units_mp_exhaust(c->pool, c->unit);
  }
  if (reason == COLONIZE_ENTER_BOUNCE_FOREIGN || reason == COLONIZE_ENTER_BOUNCE_PEACE ||
      reason == COLONIZE_ENTER_BLOCKED_DOMAIN || reason == COLONIZE_ENTER_BLOCKED_EDGE ||
      reason == COLONIZE_ENTER_EDGE_SAIL || /* port_bugs.md #717: reason 4 aborts */
      reason == COLONIZE_ENTER_BLOCKED_HS_SAIL || reason == COLONIZE_ENTER_VILLAGE_ILLEGAL ||
      reason == COLONIZE_ENTER_LANDFALL || reason == COLONIZE_ENTER_VILLAGE_SHIP ||
      reason == COLONIZE_ENTER_NO_MP || reason == COLONIZE_ENTER_BLOCKED ||
      reason == COLONIZE_ENTER_LAKE_BLOCKED || reason == COLONIZE_ENTER_LANDFIRST) {
    if (c->village_temp >= 0) {
      units_despawn(c->pool, c->village_temp);
    }
    return UNITS_MOVE_RETURN_FALSE;
  }
  return UNITS_MOVE_CONTINUE;
}

/* DOS-LITERAL FUN_465b_0000 LAB_465b_05ca raw 75643-75649: every bVar4 arm
 * (foreign unit OR foreign settlement owner, any mover nation) passes
 * `cost <= left || spent == 0 || (FUN_281f_04ca(DS:0x83a6), bVar4)`: never
 * denied, no step charge, but a mover short of the step cost with something
 * already spent reseeds the LCG before the 0a14 -> 1b0e fight. port_bugs.md #1323. */
static void units_465b_05ca_bvar4_reseed(const units_move_ctx* c) {
  const int cost = units_move_cost(c->pool, c->unit_id, c->map, c->dest_x, c->dest_y);
  const int remaining = units_remaining_mp(c->pool, c->unit_id);
  if (cost > remaining && remaining < units_max_mp(c->pool, c->unit_id)) {
    units_465b_04ca_reseed(c->w, c->rng);
  }
}

/* FUN_281f_07e0(dest) = FUN_1427_005c (raw 75473): the destination chain's
 * latest arrival, which 465b's Privateer skip reads; fallback when empty. */
static int units_465b_dest_head(const units_move_ctx* c, int fallback) {
  const int head = units_tile_head_id_at(c->pool, c->dest_x, c->dest_y);
  return head >= 0 ? head : fallback;
}

/* FUN_465b_0000 raw 75527-75595: the Euro relation band for a computer Euro
 * mover whose bVar4 target (the occupant's nation, else the settlement
 * owner, raw 75467-75478) is another Euro nation. A Privateer on either side
 * skips it (raw 75528-75529); foe_id < 0 = an undefended colony. The human
 * attacker's band runs in its confirm chain (ai_contact_try_euro_attack_confirm). */
static void units_465b_ai_euro_band(units_move_ctx* c, int defender_nation, int foe_id) {
  ColonizeCol1Save* const col1 = c->col1;
  const int att = c->unit->nation_id;
  if (!col1 || att < 0 || att > 3 || col1->player[att].control == 0 || defender_nation < 0 ||
      defender_nation > 3 || defender_nation == att) {
    return;
  }
  if (foe_id >= 0 && units_privateer_attack(c->pool, c->unit_id, foe_id)) {
    return;
  }
  ColonizeTurnContext dctx = {0};
  dctx.col1 = col1;
  dctx.human_nation = g_units_combat_human_nation;
  dctx.ai_popups = g_units_combat_popups;
  dctx.messages = g_units_combat_game_txt;
  if (ai_diplo_465b_band_ctx(&dctx, att, defender_nation)) {
    units_set_bgm_pool(4); /* FUN_281f_04ac(4) */
  }
}

/* Combat reason but no armed map defender: fight the colony itself.
 * CONTINUE = proceed to the shared step gate (old `goto combat_entry_resolved`). */
/* A lost attack's charge: 1b0e's entry FUN_281f_0934 spent the whole
 * allotment before the roll (viceroy_unpacked.c:100381-100383), and the spent
 * byte keeps that pre-demotion value (DOSBox independence 5->6: a crown
 * Cavalry beaten to Regulars saves spent 12, its Cavalry allotment). */
static void units_move_charge_attack_loss(ColonizeUnitPool* pool, int unit_id, int pre_max) {
  ColonizeUnit* atk = units_get(pool, unit_id);
  if (atk && atk->active) {
    atk->moves = atk->nation_id >= 4 ? pre_max : units_max_mp(pool, unit_id) - pre_max;
  }
}

COLONIZE_INTERNAL UnitsMoveStatus units_move_combat_no_foe(units_move_ctx* c) {
  ColonizeUnitPool* const pool = c->pool;
  ColonizeColonyPool* const colonies = c->colonies;
  ColonizeCol1Save* const col1 = c->col1;
  const int unit_id = c->unit_id;
  const int dest_x = c->dest_x;
  const int dest_y = c->dest_y;

  if (c->village_temp >= 0) {
    units_despawn(pool, c->village_temp);
    c->village_temp = -1;
  }
  /*
   * Foreign colony tile with no armed map defender: only non-combat
   * bystanders stand there (the picker's soft tier is off on colony
   * tiles). DOS fights the colony itself — Paul Revere auto-arm or the
   * civilian militia stand-in — and then seizes whoever remains on
   * entry, rather than dueling a bystanding colonist one by one.
   */
  const int nc_cid = colonies ? colonies_id_at(colonies, dest_x, dest_y) : -1;
  const ColonizeColony* nc = nc_cid >= 0 ? colonies_get(colonies, nc_cid) : NULL;
  if (c->reason != COLONIZE_ENTER_COMBAT_LAND || !nc || !nc->active ||
      units_is_sea(pool, unit_id)) {
    return UNITS_MOVE_RETURN_FALSE;
  }
  if (nc->nation_id == c->unit->nation_id) {
    /* Own colony squatted by foreign civilians (an old capture left them
     * put): seize them on entry, no militia fight against your own town. */
    units_seize_noncombat_at(pool, unit_id, dest_x, dest_y, col1);
    c->combat_attack_entry = true;
    return UNITS_MOVE_CONTINUE;
  }
  /* Same bVar4 arm as the empty-colony entry below: vis OR on the
   * pre-combat chain, 0948 advance with the mask kept, no reveal
   * (DOSBox independence 8->9: the crown Regular taking Fort Nassau
   * keeps vis 9). */
  /* FUN_465b_0000 raw 75505-75508: a computer or native mover with fewer
   * than 3 thirds left stops at LAB_465b_01ce (FUN_281f_0934) before the
   * band and the fight, as in units_move_colony_entry. */
  if (units_465b_01ce_low_mp_ai(c)) {
    units_mp_exhaust(pool, c->unit);
    g_units_last_enter_reason = COLONIZE_ENTER_NO_MP;
    return UNITS_MOVE_RETURN_FALSE;
  }
  units_465b_ai_euro_band(c, nc->nation_id, units_465b_dest_head(c, -1));
  if (c->unit->nation_id != g_units_combat_human_nation) {
    c->foreign_colony_entry = true;
    units_465b_0673_vis_or(pool, c->map, c->unit, dest_x, dest_y);
  }
  units_465b_05ca_bvar4_reseed(c);
  const int militia_pre_max = units_max_mp(pool, unit_id);
  if (!units_revere_defend_colony_tile(pool, colonies, unit_id, dest_x, dest_y, c->rng)) {
    units_move_charge_attack_loss(pool, unit_id, militia_pre_max); /* port_bugs.md #1375 */
    return UNITS_MOVE_RETURN_FALSE;
  }
  c->unit = units_get(pool, unit_id);
  if (!c->unit) {
    return UNITS_MOVE_RETURN_FALSE;
  }
  units_seize_noncombat_at(pool, unit_id, dest_x, dest_y, col1);
  c->combat_attack_entry = true;
  return UNITS_MOVE_CONTINUE;
}

/* 465b entry head before the attack resolves: diplo attack bit, Privateer
 * sighting, Indian trespass alarm, vis OR, AI low-MP refusal. */
COLONIZE_INTERNAL UnitsMoveStatus units_move_combat_pre(units_move_ctx* c) {
  ColonizeUnitPool* const pool = c->pool;
  ColonizeCol1Save* const col1 = c->col1;
  ColonizeUnit* const unit = c->unit;
  const int unit_id = c->unit_id;
  const int dest_x = c->dest_x;
  const int dest_y = c->dest_y;
  const int foe = c->foe;

  /* FUN_465b_0000 raw 75486-75490 -> FUN_4d56_4528 AI arm (OVL13 0x463c-
   * 0x4708, 0x4bc0): a non-human Euro Soldier / Dragoon / Artillery (type
   * 1 / 4 / 0x0b) entering a village takes switch code 9, which ORs the
   * attack bit 4 into both diplo rows before the attack resolves. */
  if (col1 && unit->nation_id >= 0 && unit->nation_id <= 3 &&
      col1->player[unit->nation_id].control != 0 &&
      (unit->type_index == 1 || unit->type_index == 4 || unit->type_index == 0x0b)) {
    const int vn = units_tribe_nation_at(col1, dest_x, dest_y);
    if (vn >= 4) {
      ai_diplo_or_both(col1, unit->nation_id, vn, COL1_INDIAN_ATTACK_CONFIRMED_BIT);
    }
  }
  /* FUN_465b_0000 raw 75505-75508: a computer or native mover with fewer
   * than 3 thirds left goes to LAB_465b_01ce (exhaust, FUN_281f_0934) and
   * leaves through LAB_0bd1 BEFORE the Privateer bit, the Euro treaty band
   * and the Indian alarm slam below (America seed-100 save 43: a Dutch
   * Soldier with 1 third left beside capital (47,47) slammed alarm 80->100).
   * The FUN_5fef_1b0e entry gate (raw 100359-100372) refuses the same set. */
  if (units_465b_01ce_low_mp_ai(c)) {
    if (c->village_temp >= 0) {
      units_despawn(pool, c->village_temp);
      c->village_temp = -1;
    }
    units_mp_exhaust(pool, unit);
    g_units_last_enter_reason = COLONIZE_ENTER_NO_MP;
    return UNITS_MOVE_RETURN_FALSE;
  }
  /* FUN_465b_0000 raw 75553-75595: a computer Euro attacker that got past
   * the cooldown gate (units_at_war_for_move_target) breaks the treaty, with
   * @SNEAK / @DECLAREWAR. The popups live in the shared mover, so the AI
   * path-step mover (FUN_479b_0972) raises them too, not only
   * ai_euro_try_attack (campaign8 CN8-O17: French took Roanoke unannounced). */
  /* Raw 75473 / 75528 (asm 465b:00e7 CALLF 281f_07e0): the band, its
   * Privateer skip and the sighting key on the tile chain head (latest
   * arrival), not on the best defender. port_bugs.md #1839. */
  const int dest_head = units_465b_dest_head(c, foe);
  {
    const ColonizeUnit* tu = units_get_const(pool, dest_head);
    if (tu) {
      units_465b_ai_euro_band(c, tu->nation_id, dest_head);
    }
  }
  /* FUN_465b_0000 raw 75527-75545: Privateer-sighting relation bit,
   * written before the attack resolves (same 465b entry head as the
   * Indian alarm slam below). */
  ai_euro_465b_privateer_sighting(col1, pool, c->rng, unit_id, dest_head);
  /*
   * FUN_465b_0000 (viceroy_unpacked.c:75600-75626): a Euro unit moving onto
   * a tile held by an Indian occupant slams tribe alarm by (difficulty+5),
   * doubled on a village tile — where the village record's
   * alarm[nation].attacks byte is also bumped — and sextupled on a capital
   * (the *6 replaces the *2). Written before the combat resolves; the only
   * writer of that attacks byte (move_scoring_20e6_full.md 2026-09-06e §3
   * refuted the "visit counter" reading). Peaceful village entries never
   * reach this arm — FUN_4d56_4528 consumes them first.
   */
  if (c->reason == COLONIZE_ENTER_COMBAT_LAND && col1 &&
      unit->nation_id >= 0 && unit->nation_id <= 3) {
    const ColonizeUnit* fu = units_get(pool, foe);
    const int foe_nation = fu ? fu->nation_id : -1;
    if (foe_nation >= 4 && foe_nation <= 11) {
      const int base = (int)col1->head.difficulty + 5;
      int delta = base;
      const int vti = col1_save_tribe_index_at(col1, dest_x, dest_y);
      if (vti >= 0) {
        ColonizeCol1Tribe* vt = &col1->tribe[vti];
        delta = base * 2;
        vt->alarm[unit->nation_id].attacks++;
        if (vt->state.capital) {
          delta = base * 6;
        }
      }
      /* Full FUN_4cc6_00f2 (port_bugs.md #1004): the trespass slam is a
       * positive delta, so it can land on alarm 100 and owes DOS's
       * mission-burn roll. The world form carries the rng and popup
       * queue; col1 is the ctx save (w->col1 or the g_units_ff_col1
       * fallback, see units_try_move_w). */
      ColonizeWorld aw = *c->w;
      aw.col1 = col1;
      aw.col1_ok = true;
      /* MOD_TRIBE_MOOD: DOS passes reason 0 here (raw 75626); an attack on a
       * tribe still below alarm 0x4b (the @WHACKINDIANS band) is tallied as
       * @PISS4. The alarm read draws nothing. */
      const bool unprovoked = ai_diplo_indian_alarm(col1, foe_nation, unit->nation_id) < 0x4b;
      ai_contact_alarm_delta_00f2_w(&aw, foe_nation, unit->nation_id, delta);
      if (unprovoked) {
        ai_contact_mood_note(foe_nation, unit->nation_id, 4, delta);
      }
    }
  }
  /*
   * DOS FUN_5fef_1b0e entry gate (viceroy_unpacked.c:100359-100372): with
   * fewer than 3 thirds remaining an attack is refused outright for every
   * non-interactive nation — natives/crown (`3 < uVar16` return) and any
   * Euro slot whose control byte is set (`0x543f[nation] != 0` return).
   * Only the interactive human reaches the @HALF tired-attack CHOICE
   * (game_loop asks it before calling here, so a confirmed human attack
   * arrives with the same low MP and proceeds). The 465b alarm slam above
   * already ran — DOS orders it the same way (75600-75626 precede the
   * 0a14 → 1b0e call at 75692). Gated on col1 being wired so bare unit
   * fixtures keep their attacks.
   */
  units_465b_0673_vis_or(pool, c->map, unit, dest_x, dest_y);
  /* FUN_465b_0000 LAB_465b_05ca (raw 75643-75649): an attack (bVar4) passes
   * the same `cost <= left || spent == 0 || (04ca(DS:0x83a6), bVar4)` gate as
   * a plain step, before LAB_465b_0673 calls 1b0e. An attacker short of the
   * step cost with something already spent reseeds the LCG ahead of the
   * combat roll (DOSBox america 448->449: English Dragoon onto a Brave at
   * (29,39), reseed between the 00f2 expel draw and rng(1,86)). */
  units_465b_05ca_bvar4_reseed(c);
  return UNITS_MOVE_CONTINUE;
}

/* FUN_5fef_1b0e: resolve the fight, cues, village temp fallout, and the
 * attacker's stay-put / advance outcome. */
COLONIZE_INTERNAL UnitsMoveStatus units_move_combat_resolve(units_move_ctx* c) {
  ColonizeUnitPool* const pool = c->pool;
  ColonizeWorldMap* const map = c->map;
  const ColonizeColonyPool* const colonies = c->colonies;
  ColonizeDosRng* const rng = c->rng;
  ColonizeCol1Save* const col1 = c->col1;
  const int unit_id = c->unit_id;
  const int dest_x = c->dest_x;
  const int dest_y = c->dest_y;
  const int foe = c->foe;
  const ColonizeEnterReason reason = c->reason;

  bool won = false;
  /* DOS bVar28 is set by BOTH auto-spawn arms of 1b0e — the colony militia
   * (units_revere_defend_colony_tile) and this empty-dwelling Brave. The
   * beginner-shield peel that reads it also demands a colony and a European
   * defender, so a village fight can never trip it; the latch is raised here
   * anyway because that is what the byte means. */
  const bool phantom_defender = (c->village_temp >= 0 && foe == c->village_temp);
  if (phantom_defender) {
    combat_set_auto_defender(true);
  }
  /* 1b0e's entry 0934 sets spent = the PRE-combat type's allotment. */
  const int attack_pre_max = units_max_mp(pool, unit_id);
  ColonizeWorld cw = *c->w; /* rng == c->rng; col1 may be the ctx fallback */
  cw.col1 = col1;
  cw.col1_ok = col1 != NULL;
  const ColonizeUnit* const foe_unit = units_get(pool, foe);
  const int atk_nation = c->unit->nation_id;
  const int foe_nation = foe_unit ? foe_unit->nation_id : -1;
  if (reason == COLONIZE_ENTER_COMBAT_NAVAL) {
    won = units_resolve_naval_combat_ff_w(&cw, unit_id, foe);
  } else {
    won = units_resolve_land_combat_ff_w(&cw, unit_id, foe);
  }
  /* MOD_AI_IMPROVEMENTS #1913: the war ledger counts Euro fights. */
  ai_diplo_war_note_fight(won ? atk_nation : foe_nation, won ? foe_nation : atk_nation);
  if (phantom_defender) {
    combat_set_auto_defender(false);
  }
  if (won && units_combat_is_visible(pool, unit_id, foe)) {
    /* FUN_5fef_1b0e 5fef:26f6-271a (bVar28 limb, port_bugs.md #1814): only
     * the village temporary defender plays a win cue here, 0x48 while the
     * village keeps population > 1, 0x4a on its final loss. Every other win
     * has its cue in the resolver (0x43 / 0x49 / 0x40). */
    if (phantom_defender) {
      const ColonizeCol1Tribe* tribe = col1 && col1->tribe ? col1_save_tribe_at(col1, dest_x, dest_y) : NULL;
      units_play_event_sound(tribe && tribe->population > 1 ? 0x48 : UNITS_SFX_COMBAT_WON);
    }
    /* FUN_5fef_1b0e 5fef:2546 + 28b0: an Indian attacker (nation >= 4)
     * beating a colony's defender sets local_6 when population > 1 OR the
     * defender was not the temporary militia (`!bVar28`), then pushes
     * 0x45. Keep DOS's 0x44 ship-attacker selector even though normal
     * native unit data cannot reach it. The earlier 0x4b is separate: it is the temporary
     * defender / European colony capture cue (`bVar12`). */
    if (c->unit->nation_id >= 4 && colonies) {
      const int cid = colonies_id_at(colonies, dest_x, dest_y);
      const ColonizeColony* cc = cid >= 0 ? colonies_get(colonies, cid) : NULL;
      if (cc && (cc->population > 1 || !phantom_defender)) {
        units_play_event_sound(units_is_sea(pool, unit_id) ? 0x44 : 0x45);
      }
    }
  }
  if (c->village_temp >= 0 && foe == c->village_temp) {
    units_finish_village_temp_defender(
      pool,
      col1,
      g_units_fallout_map ? g_units_fallout_map : map,
      c->village_temp,
      won ? 1 : 0,
      c->unit->nation_id,
      dest_x,
      dest_y,
      c->unit->x,
      c->unit->y,
      rng
    );
    c->village_temp = -1;
  } else if (c->village_temp >= 0) {
    units_despawn(pool, c->village_temp);
    c->village_temp = -1;
  }
  /*
   * DOS: an attacker is FULLY exhausted for the turn, win or lose, ships
   * included — FUN_281f_0934 (spent = max allotment via FUN_1427_155e) runs
   * at 1b0e entry under the attack flag (viceroy_unpacked.c:100381-100383),
   * and 465b's step cost is skipped on attacks (75639-75640). See the model
   * comment above `combat_attack_entry`. Every outcome of the same attack
   * pays this same full exhaust: the loss return just below, the ordinary
   * land-win stay-put branch, the native raid-stay-put branch, and the
   * walk-in/advance path via `combat_attack_entry`.
   */
  if (!won) {
    units_move_charge_attack_loss(pool, unit_id, attack_pre_max);
    return UNITS_MOVE_RETURN_FALSE;
  }
  c->unit = units_get(pool, unit_id);
  ColonizeUnit* const unit = c->unit;
  if (!unit) {
    return UNITS_MOVE_RETURN_FALSE;
  }
  /*
   * Native village raid: fight from the adjacent tile and stay there (DOS
   * FUN_4d56_4528 contact). The attack exhausts the full allotment (1b0e's
   * FUN_281f_0934, viceroy_unpacked.c:100381-100383 — the same charge as
   * every other outcome of the same attack; 465b's step cost is attack-
   * skipped, 75639-75640). Do not enter the dwelling tile.
   */
  if (c->village_nation >= 4 && unit->nation_id >= 0 && unit->nation_id <= 3) {
    /*
     * No overspend gamble here (smell audit 2026-09-09 #5). The DOS gate is
     * FUN_465b ~75643: `(cost <= left) || (spent == 0) || (04ca(seed),
     * bVar4)` — the third clause IS the attack flag, so an attack is never
     * denied by the MP roll; the sibling site below (the shared step-cost
     * gate) already spells that out and cites it. Rolling it here was doubly
     * wrong: the raid had already resolved and drained the dwelling, so the
     * denial refused an entry whose effects were permanent, and the draw
     * itself shifted the RNG stream for every later native raid.
     */
    units_mp_exhaust(pool, unit);
    if (unit->orders == UNITS_ORDER_SENTRY || unit->orders == UNITS_ORDER_FORTIFY ||
        unit->orders == UNITS_ORDER_FORTIFIED) {
      unit->orders = UNITS_ORDER_NONE;
    }
    g_units_last_enter_reason = COLONIZE_ENTER_OK;
    return UNITS_MOVE_RETURN_TRUE;
  }
  /* After win, dest must be clear of foreigners for enter — of the mover's
   * own domain only (units_domain_blocker_at). DOS's walk-in is gated on
   * FUN_5fef_0000 having run out of defenders, and that picker never sees
   * the other domain, so a hull in a fallen port does not bar the town. */
  if (units_domain_blocker_at(pool, dest_x, dest_y, unit_id, unit->nation_id) >= 0) {
    /* The attack still cost the full allotment (1b0e's FUN_281f_0934 at
     * entry, raw 100381-100383) — a naval winner whose advance is barred by
     * the rest of the enemy stack must not keep its moves. */
    units_mp_exhaust(pool, unit);
    return UNITS_MOVE_RETURN_FALSE;
  }
  /*
   * port_bugs.md #243: a land attacker does NOT advance into the vacated tile.
   * Only ships (naval combat) and the attack that captures a colony enter;
   * everywhere else the winner stays put — the full attack exhaust is
   * spent either way (DOS 1b0e FUN_281f_0934, same charge as the loss
   * branch).
   */
  /* A colony is taken only by beating its militia phantom (the no-foe arm
   * below, 1b0e bVar28); beating a real defender standing in it leaves the
   * attacker outside like anywhere else (DOSBox independence 5->6: the
   * crown Cavalry beats Quebec's Artillery and stays, a Regular then beats
   * the militia and takes the town). */
  if (reason == COLONIZE_ENTER_COMBAT_LAND) {
    units_mp_exhaust(pool, unit);
    if (unit->orders == UNITS_ORDER_SENTRY || unit->orders == UNITS_ORDER_FORTIFY ||
        unit->orders == UNITS_ORDER_FORTIFIED) {
      unit->orders = UNITS_ORDER_NONE;
    }
    g_units_last_enter_reason = COLONIZE_ENTER_OK;
    return UNITS_MOVE_RETURN_TRUE;
  }
  /* Advancing attacker (naval win, colony capture): the full exhaust is
   * applied at the shared charge site below via `combat_attack_entry` —
   * DOS charged it at 1b0e entry and 465b then skips both the step cost
   * and the shore exhaust on the attack flag (75639-75640). */
  c->combat_attack_entry = true;
  return UNITS_MOVE_CONTINUE;
}

/* Non-combat reason (OK / DOCK): an undefended foreign colony takes the
 * bVar4 settlement arm (Revere / militia fight). */
COLONIZE_INTERNAL UnitsMoveStatus units_move_colony_entry(units_move_ctx* c) {
  ColonizeUnitPool* const pool = c->pool;
  ColonizeColonyPool* const colonies = c->colonies;
  const int unit_id = c->unit_id;
  const int dest_x = c->dest_x;
  const int dest_y = c->dest_y;

  if (c->village_temp >= 0) {
    units_despawn(pool, c->village_temp);
    c->village_temp = -1;
  }
  if (!colonies) {
    return UNITS_MOVE_CONTINUE;
  }
  /* FUN_465b_0000 raw 75467-75482: bVar4 reads the SETTLEMENT owner
   * first, so an AI walking into an undefended foreign colony takes the
   * bVar4 arm: LAB_465b_0673's 07fe vis OR (raw 75661-75664) runs on
   * the PRE-combat chain, then FUN_291f_0a14 (= FUN_5fef_1b0e, whose
   * winner advance is a 0948 relink, no 13f1_02f8 reveal), then
   * `goto LAB_465b_0bd1` with bVar5 still false: orders clear and
   * +0x315a bumps. DOSBox independence 5->6: the crown Regular taking
   * Quebec keeps orders 0, counter 1, and the Artillery behind it never
   * gains the crown bit. */
  if (c->unit->nation_id != g_units_combat_human_nation) {
    const ColonizeColony* fc =
      colonies_get(colonies, colonies_id_at(colonies, dest_x, dest_y));
    c->foreign_colony_entry = fc && fc->active && fc->nation_id != c->unit->nation_id;
  }
  /* The LAB_465b_01ce stop (raw 75507-75508) runs BEFORE the bVar4 fight and
   * before LAB_465b_0673's 07fe vis OR (01ce exits via 0bd1, never reaching
   * 0673): an AI with under 3 thirds left never attacks the militia and gains
   * no visibility bit. port_bugs.md #1438. */
  if (c->foreign_colony_entry && units_465b_01ce_low_mp_ai(c)) {
    units_mp_exhaust(pool, c->unit);
    g_units_last_enter_reason = COLONIZE_ENTER_NO_MP;
    return UNITS_MOVE_RETURN_FALSE;
  }
  /* bVar4 holds for a human mover too (06be reads the settlement owner);
   * the 05ca reseed precedes the fight. The cost cap of 3 on a settlement
   * tile (raw 75466) plus the 01ce stop above mean only a human can be short. */
  {
    const ColonizeColony* fc =
      colonies_get(colonies, colonies_id_at(colonies, dest_x, dest_y));
    if (fc && fc->active && fc->nation_id != c->unit->nation_id) {
      /* Raw 75527-75595: the band runs on the settlement owner too. */
      units_465b_ai_euro_band(c, fc->nation_id, units_465b_dest_head(c, -1));
      units_465b_05ca_bvar4_reseed(c);
    }
  }
  /* LAB_465b_0673 (raw 75661-75664) follows the band and the 05ca gate. */
  if (c->foreign_colony_entry) {
    units_465b_0673_vis_or(pool, c->map, c->unit, dest_x, dest_y);
  }
  /* Paul Revere: empty foreign colony tile → auto-arm from muskets + fight.
   * Cite: PEDIA / docs/fandom_col1994.md Paul Revere. */
  const int militia_pre_max = units_max_mp(pool, unit_id);
  if (!units_revere_defend_colony_tile(pool, colonies, unit_id, dest_x, dest_y, c->rng)) {
    units_move_charge_attack_loss(pool, unit_id, militia_pre_max); /* port_bugs.md #1375 */
    return UNITS_MOVE_RETURN_FALSE;
  }
  c->unit = units_get(pool, unit_id);
  if (!c->unit) {
    return UNITS_MOVE_RETURN_FALSE;
  }
  /* A beaten militia: 1b0e's winner advances by 0948 relink whatever MP
   * the fight left (DOSBox independence 6->7: the crown Cavalry beats St.
   * Louis's militia and takes the town in the same step). */
  if (g_units_last_combat > 0) {
    c->combat_attack_entry = true;
  }
  return UNITS_MOVE_CONTINUE;
}

/* LAB_465b_05ca cost / allow gate and the MP charge (old label
 * combat_entry_resolved). */
COLONIZE_INTERNAL UnitsMoveStatus units_move_step_gate(units_move_ctx* c) {
  ColonizeUnitPool* const pool = c->pool;
  ColonizeWorldMap* const map = c->map;
  ColonizeColonyPool* const colonies = c->colonies;
  ColonizeDosRng* const rng = c->rng;
  ColonizeCol1Save* const col1 = c->col1;
  ColonizeUnit* const unit = c->unit;
  const int unit_id = c->unit_id;
  const int dest_x = c->dest_x;
  const int dest_y = c->dest_y;
  const ColonizeEnterReason reason = c->reason;

  /* Dock / OK: domain enterability already confirmed by probe. */
  if (reason != COLONIZE_ENTER_OK && reason != COLONIZE_ENTER_DOCK &&
      reason != COLONIZE_ENTER_COMBAT_LAND && reason != COLONIZE_ENTER_COMBAT_NAVAL) {
    return UNITS_MOVE_RETURN_FALSE;
  }
  const ColonizeWorld* const pw = c->w;
  if (!units_can_enter_w(pw, unit->type_index, dest_x, dest_y, unit_id)) {
    /* Combat cleared foe — re-probe should be OK/DOCK now. */
    const ColonizeEnterReason after =
      units_enter_probe_w(pw, unit->type_index, dest_x, dest_y, unit_id);
    g_units_last_enter_reason = after;
    /* The 4720 lane check (reason 5) runs in FUN_4720_015c before 465b;
     * 1b0e's winner advance is a plain 0948 relink that never re-asks it.
     * Refusing here returned before the attack exhaust below, so a ship
     * that won eastward on the lane kept its moves. */
    const bool lane_advance = c->combat_attack_entry && after == COLONIZE_ENTER_BLOCKED_HS_SAIL;
    if (after != COLONIZE_ENTER_OK && after != COLONIZE_ENTER_DOCK && !lane_advance) {
      return UNITS_MOVE_RETURN_FALSE;
    }
  }

  const int cost = units_move_cost(pool, unit_id, map, dest_x, dest_y);
  const int remaining = units_remaining_mp(pool, unit_id);
  const int max_mp = units_max_mp(pool, unit_id);
  const bool full_mp = remaining >= max_mp;

  /*
   * FUN_465b_0000 raw 75507-75508: bVar4 is set by a foreign SETTLEMENT owner
   * too (06be, raw 75467), so an undefended foreign colony counts. An AI or
   * native mover with under 3 thirds left goes to LAB_465b_01ce: exhaust
   * (FUN_281f_0934) and stop, before any partial-MP roll. Fresh 1592
   * three-turn: a French Dragoon at 0 MP beside empty Dutch Curacao.
   */
  if (reason == COLONIZE_ENTER_OK && colonies && col1 && !c->combat_attack_entry &&
      remaining < UNITS_MP_PER_TILE) {
    const ColonizeColony* fcol = colonies_get(colonies, colonies_id_at(colonies, dest_x, dest_y));
    const bool ai_controlled =
      unit->nation_id > 3 ||
      (unit->nation_id >= 0 && unit->nation_id <= 3 &&
       col1->player[unit->nation_id].control != 0);
    if (fcol && fcol->active && fcol->nation_id != unit->nation_id && ai_controlled) {
      units_mp_exhaust(pool, unit);
      g_units_last_enter_reason = COLONIZE_ENTER_NO_MP;
      return UNITS_MOVE_RETURN_FALSE;
    }
  }

  bool allow = false;
  if (reason == COLONIZE_ENTER_COMBAT_LAND || reason == COLONIZE_ENTER_COMBAT_NAVAL ||
      c->combat_attack_entry) {
    /*
     * DOS FUN_465b gate (~75643): `(cost <= left) || (spent == 0) ||
     * (04ca(seed), bVar4)` — the third clause is the attack flag itself, so
     * an attack is never denied by the MP overspend roll (moves > 0 was
     * already required to act). Rolling here after the fight had already
     * resolved could capture a colony's defender yet refuse the entry that
     * seizes the colony (bugs: scout beat a Spanish colony's colonist,
     * captured them, and stayed outside).
     */
    allow = true;
  } else if (cost <= remaining || full_mp) {
    allow = true;
  } else if (rng) {
    /* DOS FUN_465b raw 75649: `FUN_281f_04ca(DS:0x83a6)` reseeds the LCG
     * from the timer word before the `else` roll at raw 75825-75827
     * (`FUN_281f_04d4(1, cost) <= remaining`). Same chokepoint the Brave
     * path uses (ai_brave.c, ai_turn_seed). port_bugs.md #842. */
    units_465b_04ca_reseed(c->w, rng);
    const int roll = dos_rng_range(rng, 1, cost > 0 ? cost : 1);
    allow = roll <= remaining;
  } else {
    return UNITS_MOVE_RETURN_FALSE;
  }

  /*
   * DOS charges MP here in two disjoint regimes (465b_05ca, `if (!bVar4)`
   * with bVar4 = the attack flag, viceroy_unpacked.c:75639-75648):
   *   - attack: the full-allotment exhaust 1b0e already applied via
   *     FUN_281f_0934 — no step cost, no shore exhaust (both sit inside the
   *     `!bVar4` block);
   *   - plain move: the full terrain cost is added to spent before the
   *     allow/deny gate — including failed partial-overspend rolls — and
   *     crossing the shoreline outside a colony spends the lot.
   */
  if (c->combat_attack_entry) {
    units_mp_exhaust(pool, unit);
  } else {
    units_mp_charge(pool, unit, cost);
    if (units_move_crosses_shore(map, colonies, unit->x, unit->y, dest_x, dest_y)) {
      units_mp_exhaust(pool, unit);
    }
  }
  if (!allow) {
    g_units_465b_settled = true; /* raw 75825-75830: the gamble lost */
    return UNITS_MOVE_RETURN_FALSE;
  }
  return UNITS_MOVE_CONTINUE;
}

/* The step itself: vis ORs, order clear, stack relink (0916/08e4/0948),
 * occupancy, vis mask and the per-step reveal. */
COLONIZE_INTERNAL UnitsMoveStatus units_move_commit_step(units_move_ctx* c) {
  ColonizeUnitPool* const pool = c->pool;
  const ColonizeWorldMap* const map = c->map;
  ColonizeUnit* const unit = c->unit;
  const int unit_id = c->unit_id;
  const int dest_x = c->dest_x;
  const int dest_y = c->dest_y;

  if (!c->combat_attack_entry && !c->foreign_colony_entry) {
    units_465b_0673_vis_or(pool, map, unit, dest_x, dest_y);
    units_465b_07d6_human_or(pool, unit, c->col1);
  }

  /* DOS-LITERAL FUN_465b_0000 (port_bugs.md #1841): the plain-move commit
   * writes no +0x314c on the mover. bVar5 = true (raw 75830) skips 0bd1's
   * order clear, 0916 / 040c / 0362 write no orders, and the raw 75708 Sentry
   * loop starts behind the 08e4 chain head. Movers reach here already awake:
   * the human's units_wake (FUN_2b5a_1b5a raw 42717/42781) and the AI's own
   * order writes. */

  /* FUN_281f_075e (= FUN_137f_0598), raw 75763: read before the arrival
   * stamps the destination's layer3 nibble. */
  c->dest_rumour = map_dos_0598_rumour_tile(map, dest_x, dest_y);
  const int dest_owner = units_tile_owner_nibble(map, dest_x, dest_y); /* 06dc, raw 75766 */
  c->ox = unit->x;
  c->oy = unit->y;
  const int ox = c->ox;
  const int oy = c->oy;
  /* FUN_281f_0916 = FUN_1427_12f6, 08e4 = 0644, 0948 = 040c (raw 75697-75768). */
  const bool ship = units_is_sea(pool, unit_id);
  /* Departure pickup (FUN_1427_10be) on the old tile, before 040c moves the
   * group: sentried units there and riders of other own hulls (DOS
   * ship-switch bug, docs/dos_bugs.md DB-109). */
  if (ship) {
    (void)units_ship_departure_pickup(pool, map, unit_id, ox, oy);
    /* FUN_465b_0000 raw 75706-75710 (asm 465b:080a-082d): every unit behind
     * the 08e4 head of the detached group, i.e. every rider, gets Sentry. */
    if (!c->combat_attack_entry && !c->foreign_colony_entry) {
      for (int i = 0; i < unit->cargo_count; ++i) {
        ColonizeUnit* pax = units_get(pool, unit->cargo_ids[i]);
        if (pax) {
          pax->orders = UNITS_ORDER_SENTRY;
        }
      }
    }
  }
  /* FUN_281f_07e0 + 08e4 sorts the destination's existing chain for
   * ships too (FUN_465b_0000 raw 75709-75710), before 0948 relinks arrival. */
  units_tile_stack_sort_at(pool, dest_x, dest_y);
  if (ship) {
    units_tile_stack_ship_relink(pool, unit_id, true);
  } else {
    /* DOS sorts the destination's existing stack before appending a land
     * mover. The 1547→1548 trace reorders a wagon and soldier when the next
     * soldier enters their tile. */
    units_tile_stack_arrive(pool, unit_id);
  }
  unit->x = dest_x;
  unit->y = dest_y;
  /* dos_bugs.md DB-46: DOS keeps +0x315a across a move, so a Pioneer still on
   * Clear/Plow or Road orders finishes the job on its new tile with the old
   * tile's progress. The port drops the progress when the Pioneer moves. */
  if (units_is_pioneer(pool, unit_id)) {
    unit->col1_counter16 = 0;
  }
  /* Keep passengers' coordinates mirrored to the ship for debugging / unload. */
  for (int i = 0; i < unit->cargo_count; ++i) {
    ColonizeUnit* pax = units_get(pool, unit->cargo_ids[i]);
    if (pax) {
      pax->x = dest_x;
      pax->y = dest_y;
    }
  }
  units_occupancy_refresh_tile(pool, ox, oy, unit_id);
  units_occupancy_refresh_tile(pool, dest_x, dest_y, -1);
  if (c->reason == COLONIZE_ENTER_COMBAT_NAVAL) {
    /* FUN_5fef_1b0e raw 100900-100901: the 0948 advance is followed by an
     * unconditional 0704 owner stamp (the colony capture's is
     * units_capture_claim_ring's). port_bugs.md #1840. */
    map_set_owner_nibble(units_occupancy_map, dest_x, dest_y, unit->nation_id);
  }
  /* 1b0e's winner advance (colony capture, naval win) is a 0948 relink:
   * the mask rides along (DOSBox independence 7->8: the crown MoW sinking
   * a Dutch Frigate keeps the French bit from the tile it attacked from). */
  const bool relink_advance =
    c->foreign_colony_entry || c->reason == COLONIZE_ENTER_COMBAT_NAVAL;
  if (!relink_advance) {
    units_vis_mask_after_move(pool, map, unit_id, dest_x, dest_y, dest_owner);
    /*
     * DOS-LITERAL FUN_465b_0000 raw 75712 / 75813: `FUN_281f_07a0(0x281f)` (the
     * far thunk to FUN_13f1_02f8) sits in the mover, unconditionally, right after
     * the arrival bookkeeping (0948 stack_set_xy, 084e, 07fe) on both of that
     * body's move-commit arms. So DOS reveals once per *step*, not once per turn:
     * a hull that takes three steps stamps its owner nibble onto the unclaimed
     * tiles around all three, water included, which is why the seed-100 TURN2/3
     * layer3 grids show 0x11/0x21/0x31 blocks along each AI ship's whole route.
     * The port previously revealed only at the turn top
     * (turn.c turn_reveal_fog_for_nation, FUN_3844_00f2) plus the human order
     * paths, so every intermediate tile of an AI multi-step move went unstamped
     * (port_bugs.md #530 S4). The 1b0e winner advance (0948 relink, above) is
     * not a move-commit arm and reveals nothing (america2 38->39: a French
     * Privateer advancing onto the tile of the Merchantman it beat leaves the
     * Dutch stack beside it unmarked).
     */
    (void)units_reveal_sight_w(c->w, unit);
  }
  return UNITS_MOVE_CONTINUE;
}

/* In-move Lost City Rumour for a non-human Euro mover. */
COLONIZE_INTERNAL UnitsMoveStatus units_move_rumour(units_move_ctx* c) {
  /*
   * FUN_465b_0000 raw 75788-75791: a European mover (nation < 4) that steps
   * onto a rumour tile rolls the LCR (FUN_2a1f_0178 -> FUN_65dd_0004) inside
   * the move, before the colony-enter arm and the 0984 -> 3180 contact scan;
   * a unit that vanished takes LAB_465b_0bd1 (raw 75792). The human's moves
   * resolve it in game_loop_orders (popups); this is the AI walk. DOSBox
   * 1499 -> 1501: a French Soldier walking onto (45,55) found burial mounds.
   */
  g_units_rumour_step_id = -1;
  if (c->dest_rumour && c->unit->nation_id >= 0 && c->unit->nation_id < 4 &&
      units_combat_human_involved(c->col1, c->unit->nation_id, -1)) {
    g_units_rumour_step_id = c->unit_id; /* game_after_unit_tail rolls it */
  } else if (c->dest_rumour && c->unit->nation_id >= 0 && c->unit->nation_id < 4) {
    ColonizeWorld lw = *c->w;
    if (!lw.col1) {
      lw.col1 = c->col1; /* == g_units_ff_col1 here (w->col1 was NULL) */
      lw.col1_ok = lw.col1 != NULL;
    }
    /* raw 75450 / 75792: DOS saves the live unit count (DS:0x539c) at entry
     * and, when the LCR changed it (survivors, Cibola / burial Treasure, the
     * Fountain recruits, a vanished explorer), jumps to LAB_465b_0bd1: no
     * 0984 -> 3180 scan and bVar5 stays false. units_move_finish reads the
     * flag. The colony arrival stage still runs but is a no-op: a rumour
     * tile never holds a colony. */
    const int units_before = units_active_count(c->pool);
    (void)units_resolve_lcr_rumour_w(&lw, c->unit_id, -1);
    c->lcr_count_changed = units_active_count(c->pool) != units_before;
    c->unit = units_get(c->pool, c->unit_id);
    if (!c->unit || !c->unit->active) {
      return UNITS_MOVE_RETURN_TRUE;
    }
  }
  return UNITS_MOVE_CONTINUE;
}

/* FUN_465b_0bd1 colony-enter arm: hull/wagon exhaust, +0x315a reset, sentry
 * wake, and docking puts passengers ashore. */
COLONIZE_INTERNAL UnitsMoveStatus units_move_colony_arrival(units_move_ctx* c) {
  ColonizeUnitPool* const pool = c->pool;
  const ColonizeColonyPool* const colonies = c->colonies;
  ColonizeUnit* const unit = c->unit;
  const int unit_id = c->unit_id;
  const int dest_x = c->dest_x;
  const int dest_y = c->dest_y;

  /*
   * DOS-LITERAL FUN_465b_0000 raw 75724-75725: `FUN_281f_088a(unit) != 0 ||
   * type == 0x0c` gates the whole colony-enter arm (MP exhaust, the
   * col1_counter16 reset and the arriving-group sentry wake below).
   * FUN_281f_088a (== FUN_1427_1284, raw 8684-8702) walks the chain the mover
   * sits in (FUN_1427_0002 to the head, FUN_1427_004a onward) for a hull
   * (type 0xd..0x12). By then raw 75698 FUN_281f_0916 (== FUN_1427_12f6) has
   * already pulled the mover off the origin tile: a hull via FUN_1427_10be
   * (hull + riders together), a land unit alone via FUN_1427_0362(unit,-2,-2)
   * (023a unlink + 02ca relink). The relink onto the destination is
   * FUN_281f_0948 (raw 75768), later. So the chain holds only the mover's own
   * group: the gate is "mover is a hull || mover is a wagon"; the exhaust is
   * FUN_281f_0934 (raw 75732). A land unit stepping into a colony from a tile
   * that holds a ship keeps its MP.
   * port_bugs.md #1437 (supersedes #791's origin-stack reading).
   */
  const ColonizeUnitType* mover_type = units_type(pool, unit->type_index);
  const bool mover_is_wagon = mover_type && units_type_is_wagon(mover_type);
  const bool colony_enter_gate = units_is_sea(pool, unit_id) || mover_is_wagon;

  if (!colonies || colonies_id_at(colonies, dest_x, dest_y) < 0) {
    return UNITS_MOVE_CONTINUE;
  }
  if (colony_enter_gate) {
    units_mp_exhaust(pool, unit);
    /* DOS raw 75731-75741: +0x315a = 0 on arrival, then wake (clear Sentry
     * orders on) the arriving group only (port_bugs.md #1433, which supersedes
     * #792's destination-stack reading).
     *
     * Runtime trade routes unpack DOS's separate +0x315b profession-byte
     * cursor into col1_counter16 (see col1_bridge.c). Preserve that cursor:
     * otherwise arrival changes the stop to 0 before route service, so the
     * colony check fails and a wagon loops between ports without cargo. */
    if (unit->orders != UNITS_ORDER_TRADE_ROUTE) {
      unit->col1_counter16 = 0;
    }
    /* FUN_465b_0000 raw 75735-75741: the walk is FUN_281f_02ee =
     * FUN_1427_0002 with AX = param_1 (the call at 465b:0912), the mover's own
     * chain (hull + riders from FUN_1427_10be); the relink onto the
     * destination comes later (FUN_281f_0948, raw 75768). Residents of the
     * colony tile keep their Sentry. */
    if (unit->orders == UNITS_ORDER_SENTRY) {
      unit->orders = UNITS_ORDER_NONE;
    }
    for (int i = 0; i < unit->cargo_count && i < COLONIZE_UNIT_CARGO_MAX; ++i) {
      ColonizeUnit* rider = units_get(pool, unit->cargo_ids[i]);
      if (rider && rider->orders == UNITS_ORDER_SENTRY) {
        rider->orders = UNITS_ORDER_NONE;
      }
    }
  }
  /*
   * port_bugs.md: docking puts everyone ashore. A unit inside a colony is in the
   * colony, not in a hold — whether it sails again is decided when a ship
   * next leaves, and the sentried units on the tile board it then (the
   * auto-board above). They land with no orders and their allotment intact,
   * so an arrival can still walk on the turn it lands.
   *
   * Deliberately NOT gated on units_is_transport any more: that predicate
   * exists for the wagon/ship MP-forfeit rule above and answers "does this
   * hull have goods holds", which is a different question from "is anyone
   * riding in it". A ship carrying passengers puts them ashore on docking
   * whatever its hold count says (port_bugs.md: "does not always happen").
   */
  if (units_is_sea(pool, unit_id) && unit->cargo_count > 0) {
    /* Own colonies only. A ship never docks in a foreign colony (DOS
     * FUN_465b_0000 raw 75483-75500 trades from outside via FUN_2a1f_016c and
     * aborts the move); the owner test only keeps that true here. */
    const ColonizeColony* dock_col =
      colonies_get(colonies, colonies_id_at(colonies, dest_x, dest_y));
    if (dock_col && dock_col->active && dock_col->nation_id == unit->nation_id) {
      int pax_ids[COLONIZE_UNIT_CARGO_MAX];
      const int npax = unit->cargo_count < COLONIZE_UNIT_CARGO_MAX ? unit->cargo_count
                                                                   : COLONIZE_UNIT_CARGO_MAX;
      for (int i = 0; i < npax; ++i) {
        pax_ids[i] = unit->cargo_ids[i];
      }
      (void)units_disembark_all(pool, unit_id, dest_x, dest_y);
      units_occupancy_refresh_tile(pool, dest_x, dest_y, -1);
      /* No exhaust of the riders here: DOS has no unload at a berth (the
       * riders stay in the hull's tile chain), so a rider lands with its own
       * spent byte. DOSBox 1511's French missionary (spent 6 ashore) had been
       * acted in the hold by FUN_521d_6d8e before its hull sailed (13b0 has no
       * aboard test, 5b66 exhausts), which the dispatcher's rider act models;
       * a rider whose slot comes after the hull's lands fresh and acts ashore
       * (America seed-100 save 63: Roanoke's Soldier takes Barbados's garrison
       * hold 'G' the turn it lands). */
      (void)pax_ids;
      (void)npax;
    }
  }
  return UNITS_MOVE_CONTINUE;
}

/* Capture, result reason, 0984 -> FUN_5bfb_3180 scans, move watch, bVar5. */
COLONIZE_INTERNAL UnitsMoveStatus units_move_finish(units_move_ctx* c) {
  ColonizeUnitPool* const pool = c->pool;
  ColonizeWorldMap* const map = c->map;
  ColonizeColonyPool* const colonies = c->colonies;
  const int unit_id = c->unit_id;
  const ColonizeEnterReason reason = c->reason;

  g_units_wake_deferred_id = -1;
  if (colonies) {
    units_try_capture_foreign_colony(pool, colonies, unit_id);
  }

  g_units_last_enter_reason =
    (reason == COLONIZE_ENTER_DOCK) ? COLONIZE_ENTER_DOCK : COLONIZE_ENTER_OK;
  if (diag_info_enabled()) {
    char who[96];
    units_log_ident(pool, unit_id, who, sizeof(who));
    diag_info("MOVE %s: (%d,%d) -> (%d,%d)", who, c->ox, c->oy, c->unit->x, c->unit->y);
  }
  /* 465b reaches 0984 -> FUN_5bfb_3180 only on its plain-move tail: the
   * bVar4 colony entry and a 1b0e winner's advance `goto LAB_465b_0bd1`
   * first (tr9 10 -> 11: the English Regular taking Vlissingen turns no
   * neighbour's head). */
  if (!c->combat_attack_entry && !c->foreign_colony_entry && !c->lcr_count_changed) {
    /* FUN_5bfb_3180 naval half: adjacent foreign warship / Fort / Fortress
     * may eat the mover's remaining MP (see units_ship_slow_scan). */
    units_ship_slow_scan_w(c->w, unit_id);
    /* FUN_5bfb_3180 sentry half: a foreign unit now adjacent wakes that stack's
     * Sentry units (raw 98628-98646). Runs for every mover, land or sea.
     * A human mover's LCR (raw 75788-75792) is still unrolled here
     * (game_after_unit_tail resolves it behind its popups); a count change
     * skips 3180, so the wake waits for units_465b_deferred_wake. */
    if (c->unit && c->unit_id == g_units_rumour_step_id) {
      g_units_wake_deferred_id = unit_id;
    } else {
      units_sentry_wake_scan(pool, map, colonies, unit_id);
    }
  }
  c->unit = units_get(pool, unit_id);
  /* No named_new_world write here: FUN_4720_049e raw 76126-76135 is the
   * human UI move handler; AI moves (FUN_465b_0000) never set player+0x30
   * bit 0x80 (port_bugs.md #1057a, reversed by the seed-100 idle campaign). */
  if (units_is_on_map(c->unit)) {
    units_move_watch_fire(
      pool,
      map,
      colonies,
      unit_id,
      c->ox,
      c->oy,
      c->unit->x,
      c->unit->y,
      c->vis_before
    );
  }
  /* An LCR count change reaches 0bd1 by goto with bVar5 still false. */
  g_units_465b_settled = !c->combat_attack_entry && !c->foreign_colony_entry &&
                         !c->lcr_count_changed &&
                         reason != COLONIZE_ENTER_COMBAT_LAND &&
                         reason != COLONIZE_ENTER_COMBAT_NAVAL;
  return UNITS_MOVE_RETURN_TRUE;
}

bool units_try_move_w(
  const ColonizeWorld* w,
  int unit_id,
  int dest_x,
  int dest_y
) {
  /*
   * DOS attack MP model (re-derived 2026-09-10, seventh-wave pass; the old
   * "(step cost + 3) surcharge, ship-slow survives it" model was wrong):
   *   - FUN_5fef_1b0e entry does `spent += 3` for an attack
   *     (viceroy_unpacked.c:100341-100343) but then unconditionally calls
   *     FUN_281f_0934 under the same attack flag (100381-100383), and 0934 →
   *     FUN_1427_155e writes `spent = FUN_1427_065a(unit)` — the FULL max
   *     allotment (viceroy_unpacked.c:8880-8888). The +3 is a dead store;
   *     the real charge is a full exhaust, before the roll, win or lose,
   *     ships included. There is no ship-slow: a Frigate that attacks is
   *     done for the turn exactly like a Soldier.
   *   - FUN_465b charges its per-tile step cost only on NON-attack moves:
   *     `if (!bVar4) spent += local_40` (viceroy_unpacked.c:75639-75640),
   *     and the shore-crossing exhaust sits inside the same `!bVar4` block —
   *     an attacker pays neither (it is already exhausted by 1b0e).
   * The fatigue penalty and its Combat Analysis rows read the ENTRY
   * remaining (uVar15 is captured at 100339-100340, before the mutations),
   * which is why the port keeps charging after the resolve: the strength
   * calc reads live remaining, so charging first would erase the fatigue.
   * `combat_attack_entry` carries that full-exhaust charge to the step gate;
   * `foreign_colony_entry` is the bVar4 settlement arm (see the Revere call).
   *
   * col1: units_world_col1 -- the caller's world save, else the
   * g_units_ff_col1 turn context (port_bugs.md #1112).
   */
  units_move_ctx c = {
    .w = w,
    .pool = w->units,
    .map = w->map,
    .colonies = w->colonies,
    .rng = w->rng,
    .col1 = units_world_col1(w),
    .unit_id = unit_id,
    .dest_x = dest_x,
    .dest_y = dest_y,
    .village_temp = -1,
    .village_nation = -1,
    .foe = -1,
  };
  /* Raw 75665 reads the mover's vis byte after LAB_465b_0673's OR, i.e. its
   * entry value plus the destination mask; the watch adds the latter. */
  {
    const ColonizeUnit* entry = units_get_const(w->units, unit_id);
    c.vis_before = entry ? entry->col1_vis_mask : 0;
  }
  UnitsMoveStatus st = units_move_validate(&c);
  if (st == UNITS_MOVE_CONTINUE) {
    st = units_move_probe(&c);
  }
  if (st == UNITS_MOVE_CONTINUE && c.reason == COLONIZE_ENTER_BOARD) {
    st = units_move_board(&c);
  }
  if (st == UNITS_MOVE_CONTINUE) {
    st = units_move_denied(&c);
  }
  if (st == UNITS_MOVE_CONTINUE) {
    if (c.reason == COLONIZE_ENTER_COMBAT_LAND || c.reason == COLONIZE_ENTER_COMBAT_NAVAL) {
      c.foe = units_best_defender_at(c.pool, c.col1, dest_x, dest_y, unit_id, unit_id);
      if (c.foe < 0) {
        st = units_move_combat_no_foe(&c);
      } else {
        st = units_move_combat_pre(&c);
        if (st == UNITS_MOVE_CONTINUE) {
          st = units_move_combat_resolve(&c);
        }
      }
    } else {
      st = units_move_colony_entry(&c);
    }
  }
  if (st == UNITS_MOVE_CONTINUE) {
    st = units_move_step_gate(&c);
  }
  if (st == UNITS_MOVE_CONTINUE) {
    st = units_move_commit_step(&c);
  }
  if (st == UNITS_MOVE_CONTINUE) {
    st = units_move_rumour(&c);
  }
  if (st == UNITS_MOVE_CONTINUE) {
    st = units_move_colony_arrival(&c);
  }
  if (st == UNITS_MOVE_CONTINUE) {
    st = units_move_finish(&c);
  }
  return st == UNITS_MOVE_RETURN_TRUE;
}

bool g_units_465b_settled = false;
int g_units_wake_deferred_id = -1;
int g_units_rumour_step_id = -1;

bool units_take_rumour_step(int unit_id) {
  const bool due = unit_id >= 0 && unit_id == g_units_rumour_step_id;
  g_units_rumour_step_id = -1;
  return due;
}

void units_465b_deferred_wake(
  ColonizeUnitPool* pool, const ColonizeWorldMap* map, const ColonizeColonyPool* colonies,
  int unit_id, bool run
) {
  const bool due = unit_id >= 0 && unit_id == g_units_wake_deferred_id;
  g_units_wake_deferred_id = -1;
  if (due && run) {
    units_sentry_wake_scan(pool, map, colonies, unit_id);
  }
}

int units_active_count(const ColonizeUnitPool* pool) {
  int n = 0;
  for (int i = 0; pool && i < units_slot_end(pool); ++i) {
    n += pool->units[i].active ? 1 : 0;
  }
  return n;
}

void units_465b_0bd1_tail(ColonizeUnitPool* pool, int unit_id, int units_before, bool human) {
  ColonizeUnit* u = units_get(pool, unit_id);
  if (!u || !u->active || units_active_count(pool) != units_before) {
    return;
  }
  u->orders = UNITS_ORDER_NONE;
  if (human) {
    return;
  }
  u->col1_counter16++;
  if (u->col1_counter16 > 0x13) {
    u->col1_counter16 = 0;
    units_mp_exhaust(pool, u); /* FUN_281f_0934 */
  }
}


static int units_sign_i(int v) {
  if (v < 0) {
    return -1;
  }
  if (v > 0) {
    return 1;
  }
  return 0;
}

static int units_chebyshev(int x0, int y0, int x1, int y1) {
  const int dx = abs(x1 - x0);
  const int dy = abs(y1 - y0);
  return dx > dy ? dx : dy;
}

void units_clear_orders(ColonizeUnitPool* pool, int unit_id) {
  ColonizeUnit* u = units_get(pool, unit_id);
  if (!u) {
    return;
  }
  u->orders = UNITS_ORDER_NONE;
  u->goto_x = UNITS_GOTO_NONE;
  u->goto_y = UNITS_GOTO_NONE;
  u->follow_unit_id = -1;
}

/*
 * DOS FUN_465b_0000 LAB_465b_05ca "ocean force-to-max" (annotated
 * ai/move_spent.c section 4): after the step cost is added, a move that
 * CROSSES the water/land boundary with no European settlement on either tile
 * sets moves_spent to the unit's maximum — the whole allotment is gone.
 * That is the rule behind port_bugs.md's "dragoons should have their entire
 * movement spent from stepping off a ship onto land": a landfall onto bare
 * coast is exactly this case, and so is boarding a ship from open shore. A
 * colony on either end (a dock) exempts the step, which is why loading and
 * unloading in port stays cheap. Indian villages do not exempt it — DOS's
 * FUN_281f_0696 clamps any owner above 3 to −1.
 */
bool units_move_crosses_shore(
  const ColonizeWorldMap* map,
  const ColonizeColonyPool* colonies,
  int from_x,
  int from_y,
  int to_x,
  int to_y
) {
  if (!map) {
    return false;
  }
  if (map_tile_is_water(map, from_x, from_y) == map_tile_is_water(map, to_x, to_y)) {
    return false;
  }
  if (colonies && (colonies_id_at(colonies, from_x, from_y) >= 0 ||
                   colonies_id_at(colonies, to_x, to_y) >= 0)) {
    return false;
  }
  return true;
}

bool units_orders_skip_turn(const ColonizeUnit* unit) {
  if (!unit || !unit->active) {
    return false;
  }
  /*
   * port_bugs.md: FORTIFY (5) belongs here too. It used to be left out on the
   * argument that digging in already zeroes the allotment — but the COL1
   * export writes spent 0 for an exhausted land unit (DOS clears the spent
   * bytes at day end), so a unit that fortified this turn reloads with
   * orders 5 AND a full allotment and walked straight back into the control
   * queue. DOS's cycle reads the order byte, not the MP.
   */
  return unit->orders == UNITS_ORDER_SENTRY || unit->orders == UNITS_ORDER_FORTIFY ||
         unit->orders == UNITS_ORDER_FORTIFIED || unit->orders == UNITS_ORDER_CLEAR_PLOW ||
         unit->orders == UNITS_ORDER_BUILD_ROAD;
}

/* @ORDERS byte → debug-log name. */
const char* units_order_name(int orders) {
  switch (orders) {
    case UNITS_ORDER_NONE:
      return "none";
    case UNITS_ORDER_SENTRY:
      return "sentry";
    case UNITS_ORDER_TRADE_ROUTE:
      return "trade route";
    case UNITS_ORDER_GOTO:
      return "goto";
    case UNITS_ORDER_FORTIFY:
      return "fortify";
    case UNITS_ORDER_FORTIFIED:
      return "fortified";
    case UNITS_ORDER_BUILD_COLONY:
      return "build colony";
    case UNITS_ORDER_CLEAR_PLOW:
      return "clear/plow";
    case UNITS_ORDER_BUILD_ROAD:
      return "build road";
    case UNITS_ORDER_AI_SAIL:
      return "ai sail";
    case UNITS_ORDER_AI_MOVE:
      return "ai move";
    case UNITS_ORDER_FOLLOW:
      return "follow";
    default:
      break;
  }
  return "?";
}

/* "Veteran Dragoon id=12 nation=0 at (34,21) mp=3" for order/combat lines. */
void units_log_ident(
  const ColonizeUnitPool* pool,
  int unit_id,
  char* out,
  size_t out_size
) {
  const ColonizeUnit* u = units_get_const(pool, unit_id);
  if (!u) {
    snprintf(out, out_size, "unit %d (gone)", unit_id);
    return;
  }
  snprintf(
    out, out_size, "%s id=%d nation=%d at (%d,%d) mp=%d",
    units_display_name(pool, u), unit_id, u->nation_id, u->x, u->y, u->moves
  );
}

bool units_set_orders(ColonizeUnitPool* pool, int unit_id, int orders) {
  ColonizeUnit* u = units_get(pool, unit_id);
  if (!u || !u->active) {
    return false;
  }
  if (orders == UNITS_ORDER_FORTIFY || orders == UNITS_ORDER_FORTIFIED) {
    /*
     * Ships fortify too. DOS's Fortify command (FUN_2b5a_1112) writes
     * orders 5 unconditionally; its only type test is `type < 0x0d ||
     * type > 0x12` — the six ship types — and that gate guards the
     * *adjacent-foreign-power war prompt* the command runs first, not the
     * order itself. There is no water or harbour condition anywhere in it
     * (port_bugs.md). A unit still has to be on the map, not riding in a hold.
     */
    if (!units_is_on_map(u)) {
      return false;
    }
  }
  if (orders == UNITS_ORDER_SENTRY) {
    /* Map sentry or already aboard (Europe/cargo path uses raw orders=1). */
    if (!units_is_on_map(u) && u->aboard_ship_id < 0) {
      return false;
    }
  }
  /* The goto bytes stay: the Sentry stub 2b5a:1106 writes only +0x314c, and
   * Fortify FUN_2b5a_1112 (raw 42418-42421) only +0x314c/+0x315a; a stale
   * +0x314d/e is what DOS saves (col1_bridge exports it whatever the orders). */
  u->follow_unit_id = -1;
  const int prev = u->orders;
  u->orders = orders;
  if (orders == UNITS_ORDER_FORTIFY || orders == UNITS_ORDER_FORTIFIED) {
    /* Park = "no moves left this turn": spent-aware, since moves holds
     * REMAINING for Euros and SPENT for natives (audit #6). Sentry spends
     * nothing (port_bugs.md #1447): DOS's Sentry stub 2b5a:1106 is only
     * `+0x314c = 1; retf` (ndisasm 0x21FE6); order 1 alone keeps the unit
     * out of FUN_1427_1330's rotation, and a same-turn wake moves on with
     * the MP it had. */
    units_mp_exhaust(pool, u);
  }
  if (diag_info_enabled() && prev != orders) {
    char who[96];
    units_log_ident(pool, unit_id, who, sizeof(who));
    diag_info("ORDER %s: %s (was %s)", who, units_order_name(orders), units_order_name(prev));
  }
  return true;
}

bool units_order_fortify(ColonizeUnitPool* pool, int unit_id) {
  ColonizeUnit* u = units_get(pool, unit_id);
  if (!u || !u->active) {
    return false;
  }
  /*
   * port_bugs.md #695: no "already fortified" early-out. FUN_2b5a_1112's tail
   * (viceroy_unpacked.c raw 42418-42421) runs unconditionally — it writes
   * order 5, zeroes +0x315a and calls FUN_281f_0934 (full MP exhaust) even
   * when the unit was already Fortified. Re-issuing Fortify on a dug-in unit
   * therefore costs it the turn in DOS; the port used to make it a no-op.
   */
  const bool ok = units_set_orders(pool, unit_id, UNITS_ORDER_FORTIFY);
  if (ok) {
    units_play_event_sound(UNITS_SFX_ORDER_FORTIFY);
    /* FUN_2b5a_1112's own tail also zeroes the unit's +0x315a counter. */
    u->col1_counter16 = 0;
  }
  return ok;
}

bool units_order_sentry(ColonizeUnitPool* pool, int unit_id) {
  /* No sound: the Sentry stub 2b5a:1106 (ndisasm 0x21FE6) has no
   * FUN_281f_04c0, and a DOSBox trace (2026-11-07, #1558) of S saw no
   * 04c0 call while F (FUN_2b5a_1112 raw 42417) pushed AX=0x58. */
  return units_set_orders(pool, unit_id, UNITS_ORDER_SENTRY);
}

bool units_order_trade_route(ColonizeUnitPool* pool, int unit_id) {
  ColonizeUnit* u = units_get(pool, unit_id);
  if (!u || !u->active || !units_is_on_map(u)) {
    return false;
  }
  /* Wagons and ships run trade routes; refuse pure foot units without holds. */
  if (!units_is_transport(pool, unit_id)) {
    return false;
  }
  u->goto_x = UNITS_GOTO_NONE;
  u->goto_y = UNITS_GOTO_NONE;
  u->follow_unit_id = -1;
  u->orders = UNITS_ORDER_TRADE_ROUTE;
  /* DOS FUN_2b5a_1e66 raw 42862-42864 writes order 2, then immediately calls
   * FUN_479b_0bd0(unit, 1) to aim and move toward the selected stop. It does
   * not exhaust the unit's remaining MP when assigning the route. */
  return true;
}
/* ===================== Disband/wake, goto/follow flood-fill & greedy pathfinding (units_dump_cargo_overboard .. units_greedy_next_step) ===================== */


int units_dump_cargo_overboard(
  ColonizeUnitPool* pool,
  int unit_id,
  int* out_cargo_type,
  int* out_amount
) {
  if (!units_is_transport(pool, unit_id)) {
    return 0;
  }
  const int hold = units_first_goods_hold(pool, unit_id);
  if (hold < 0) {
    return 0;
  }
  return units_unload_goods_hold(pool, unit_id, hold, out_cargo_type, out_amount);
}

bool units_disband(ColonizeUnitPool* pool, int unit_id) {
  ColonizeUnit* u = units_get(pool, unit_id);
  if (!u || !u->active) {
    return false;
  }
  /* Unboard passengers first if disbanding a ship — despawn handles cargo in
   * units_despawn paths; keep simple: refuse sea with cargo for T0. */
  if (units_is_sea(pool, unit_id) && u->cargo_count > 0) {
    return false;
  }
  if (u->aboard_ship_id >= 0) {
    /* Leave ship hold then despawn. */
    ColonizeUnit* ship = units_get(pool, u->aboard_ship_id);
    if (ship) {
      for (int i = 0; i < ship->cargo_count; ++i) {
        if (ship->cargo_ids[i] == unit_id) {
          for (int j = i; j < ship->cargo_count - 1; ++j) {
            ship->cargo_ids[j] = ship->cargo_ids[j + 1];
          }
          ship->cargo_count--;
          break;
        }
      }
    }
    u->aboard_ship_id = -1;
  }
  if (diag_info_enabled()) {
    char who[96];
    units_log_ident(pool, unit_id, who, sizeof(who));
    diag_info("ORDER %s: disband", who);
  }
  return units_despawn(pool, unit_id);
}

void units_automate_cancel(ColonizeUnitPool* pool, ColonizeUnit* u) {
  u->automated = false;
  if (u->orders == UNITS_ORDER_GOTO) {
    units_clear_orders(pool, u->id);
  }
}

void units_automate_reattach(
  ColonizeUnitPool* pool, int x, int y, int nation,
  bool (*want)(const ColonizeUnitPool* pool, const ColonizeUnit* u)
) {
  for (int i = 0; pool && i < units_slot_end(pool); ++i) {
    ColonizeUnit* u = &pool->units[i];
    if (u->active && !u->automated && u->x == x && u->y == y && u->nation_id == nation &&
        want(pool, u)) {
      u->automated = true;
      return;
    }
  }
}

bool units_wake(ColonizeUnitPool* pool, int unit_id) {
  ColonizeUnit* u = units_get(pool, unit_id);
  if (!u || !u->active) {
    return false;
  }
  const int prev = u->orders;
  /* DOS's activate handler writes the order byte only (viceroy 42717/42781):
   * the +0x314d/e go-to bytes survive the wake (port_bugs.md #1380).
   * follow_unit_id is port-only. */
  u->orders = UNITS_ORDER_NONE;
  u->follow_unit_id = -1;
  u->automated = false; /* waking is the UI's cancel for Automate too */
  /*
   * Only a hold passenger's zero is a park: the zero stands for the carried
   * allotment (port_bugs.md #544), or, never walked aboard, for an unspent one
   * (mp_spent_turn; port_bugs.md #423). Sentry/Fortified ashore keep their real
   * MP through the night (turn refresh, port_bugs.md #715), so a same-turn park
   * wakes with what it had and an overnight one already holds its
   * allotment; the Fortified promotion night spends it (FUN_479b_0b6c,
   * viceroy 77146-77153). DOS's activate handler writes the order byte only
   * (viceroy 42717/42781).
   */
  if (u->aboard_ship_id >= 0 && u->moves <= 0 && u->aboard_moves >= 0) {
    u->moves = u->aboard_moves;
  } else if (u->aboard_ship_id >= 0 && !u->mp_spent_turn && units_type(pool, u->type_index)) {
    units_mp_restore(pool, u);
  }
  if (prev == UNITS_ORDER_SENTRY || prev == UNITS_ORDER_NONE) {
    u->ai_landfall_wait = false; /* woken: no longer just parked ashore (port_bugs.md #528) */
  }
  if (diag_info_enabled() && prev != UNITS_ORDER_NONE) {
    char who[96];
    units_log_ident(pool, unit_id, who, sizeof(who));
    diag_info("ORDER %s: wake (was %s)", who, units_order_name(prev));
  }
  return prev == UNITS_ORDER_SENTRY || prev == UNITS_ORDER_FORTIFY ||
         prev == UNITS_ORDER_FORTIFIED || prev == UNITS_ORDER_GOTO;
}

bool units_set_goto_w(
  const ColonizeWorld* w,
  int unit_id,
  int dest_x,
  int dest_y
) {
  ColonizeUnitPool* pool = w->units;
  const ColonizeWorldMap* map = w->map;
  const ColonizeColonyPool* colonies = w->colonies;

  ColonizeUnit* u = units_get(pool, unit_id);
  /* A passenger aboard a ship never carries a lasting Go To: its only legal
   * step is one tile ashore, and a one-tile Go To is an ordinary move (the
   * UI issues it through the same path an arrow key takes), so it is a
   * landfall, not an order. */
  if (!u || !u->active || !map || !units_is_on_map(u)) {
    return false;
  }
  if (dest_x < 0 || dest_y < 0 || dest_x >= (int)map->width || dest_y >= (int)map->height) {
    return false;
  }
  if (u->x == dest_x && u->y == dest_y) {
    units_clear_orders(pool, unit_id);
    return true;
  }
  /*
   * port_bugs.md: a Go To onto a fogged square is always legal — the player does
   * not know what is under the fog, so the destination check must not peek.
   * Only a tile the mover's nation has actually seen gets the enterability
   * test; an unseen one takes the order and the unit finds out en route
   * (the per-step move logic stops or bounces it once the truth is in
   * sight, same as DOS).
   */
  /*
   * Same rule for a foreign unit the mover's nation cannot see right now
   * (units_shown_to): the probe would count it, so a refusal would reveal it.
   * Treat that tile as fogged when its terrain suits the mover's domain.
   */
  bool hidden_foe = false;
  if (units_is_sea(pool, unit_id) == map_tile_is_water(map, dest_x, dest_y)) {
    int cur = 0;
    for (const ColonizeUnit* o = units_next_on_tile_const(pool, dest_x, dest_y, &cur);
         o && !hidden_foe; o = units_next_on_tile_const(pool, dest_x, dest_y, &cur)) {
      hidden_foe = o->nation_id != u->nation_id && !units_shown_to(o, u->nation_id);
    }
  }
  if (!hidden_foe && map_tile_seen_by(map, dest_x, dest_y, u->nation_id) &&
      !units_can_enter_w(w, u->type_index, dest_x, dest_y, unit_id)) {
    /*
     * port_bugs.md: a Go To aimed at an Indian village is a legal order — the
     * unit travels there and the village-enter handling fires on arrival
     * (port_bugs.md #418: the final step is dispatched as a real move into the
     * village, see units_goto_dest_is_village_entry).
     * Everything else that fails the enterability check still refuses.
     */
    const bool village_dest = map_tile_has_city(map, dest_x, dest_y) &&
      (!colonies || colonies_id_at(colonies, dest_x, dest_y) < 0);
    /*
     * An attack target is a legal destination too: the pacer hands the
     * final step to the manual-move handler (game_pacer_goto_step, smell
     * #105), which asks @HAVETREATY / @WHACKINDIANS before any fight, so
     * a peace bounce counts as a target here.
     */
    const ColonizeEnterReason why =
      units_enter_probe_w(w, u->type_index, dest_x, dest_y, unit_id);
    const bool attack_dest = why == COLONIZE_ENTER_COMBAT_LAND ||
      why == COLONIZE_ENTER_COMBAT_NAVAL || why == COLONIZE_ENTER_BOUNCE_PEACE;
    /* A ship carrying passengers may aim at a coastal land tile: it sails
     * next to it and the final step is the arrow-key landfall (@LANDFALL),
     * handed over by game_pacer_goto_step. An unreachable goal is a
     * pathfinder miss en route, which clears the order. */
    const bool landfall_dest = why == COLONIZE_ENTER_LANDFALL && u->cargo_count > 0;
    if (!village_dest && !attack_dest && !landfall_dest) {
      return false;
    }
  }
  u->follow_unit_id = -1;
  u->orders = UNITS_ORDER_GOTO;
  u->goto_x = dest_x;
  u->goto_y = dest_y;
  if (diag_info_enabled()) {
    char who[96];
    units_log_ident(pool, unit_id, who, sizeof(who));
    diag_info("ORDER %s: goto (%d,%d)", who, dest_x, dest_y);
  }
  return true;
}


/*
 * dos_bugs.md DB-77: DOS FUN_479b_0972 (raw 77052-77122) takes each Go To step
 * from FUN_6662_0f74; with the goal adjacent that is the plain sign step
 * FUN_6662_0086 (raw 104556-104565), no occupancy test, so a native unit on
 * the goal is attacked. Fixed behind MOD_GOTO_NATIVE_WAIT (default on). The
 * one human test for both the raw step and the activation pacer.
 */
bool units_goto_waits_for_native(
  const ColonizeCol1Save* col1, const ColonizeUnit* mover, const ColonizeUnit* occupant, int x,
  int y
) {
  return mods_on(MOD_GOTO_NATIVE_WAIT) && mover && occupant &&
         col1_nation_is_human(col1, mover->nation_id, g_units_combat_human_nation) &&
         occupant->nation_id >= 4 && occupant->nation_id <= 11 &&
         units_tribe_nation_at(col1, x, y) < 4;
}

/*
 * port_bugs.md #418: is this unit's NEXT goto step the final one, onto an Indian
 * settlement it was explicitly ordered to? DOS runs every goto step through
 * FUN_465b_0000, so that step is a move command into the village and must
 * raise FUN_4d56_4528's entry flow (woodcut 7 + the @ACTIONS menu / unmet
 * warn) exactly as an arrow-key step does. The raw pacer
 * (units_advance_goto_one_step) has no popup channel, so game_loop's
 * activation pacer asks this and hands the step to game_try_unit_move.
 *
 * True only for a village TILE (HAS_CITY with no Euro colony on it) that is
 * the ordered destination and is adjacent — never for a village the path
 * merely brushes past.
 */
bool units_goto_dest_is_village_entry_w(
  const ColonizeWorld* w,
  int unit_id
) {
  const ColonizeUnitPool* pool = w->units;
  const ColonizeWorldMap* map = w->map;
  const ColonizeColonyPool* colonies = w->colonies;

  const ColonizeUnit* u = units_get_const(pool, unit_id);
  if (!u || !u->active || !map || !units_is_on_map(u)) {
    return false;
  }
  if (u->orders != UNITS_ORDER_GOTO) {
    return false;
  }
  const int gx = u->goto_x;
  const int gy = u->goto_y;
  if (gx >= UNITS_GOTO_NONE || gy >= UNITS_GOTO_NONE) {
    return false;
  }
  if (u->x == gx && u->y == gy) {
    return false; /* already there — nothing left to enter */
  }
  if (units_chebyshev(u->x, u->y, gx, gy) > 1) {
    return false; /* still en route */
  }
  if (!map_tile_has_city(map, gx, gy)) {
    return false;
  }
  return !colonies || colonies_id_at(colonies, gx, gy) < 0;
}


bool units_follow_unit(ColonizeUnitPool* pool, int unit_id, int target_unit_id) {
  ColonizeUnit* u = units_get(pool, unit_id);
  const ColonizeUnit* t = units_get_const(pool, target_unit_id);
  if (!u || !t || !u->active || !t->active) {
    return false;
  }
  if (unit_id == target_unit_id) {
    return false;
  }
  if (!units_is_on_map(u) || !units_is_on_map(t)) {
    return false;
  }
  /* Sea follows sea; land follows land — mixed escort is not a map path. */
  if (units_is_sea(pool, unit_id) != units_is_sea(pool, target_unit_id)) {
    return false;
  }
  u->orders = UNITS_ORDER_FOLLOW;
  u->follow_unit_id = target_unit_id;
  u->goto_x = t->x;
  u->goto_y = t->y;
  if (diag_info_enabled()) {
    char who[96];
    units_log_ident(pool, unit_id, who, sizeof(who));
    diag_info("ORDER %s: follow unit %d at (%d,%d)", who, target_unit_id, t->x, t->y);
  }
  return true;
}

bool units_follow_holding(const ColonizeUnitPool* pool, const ColonizeUnit* u) {
  if (!u || !u->active || u->orders != UNITS_ORDER_FOLLOW) {
    return false;
  }
  const ColonizeUnit* t = units_get_const(pool, u->follow_unit_id);
  return t && t->active && units_is_on_map(t) && t->x == u->x && t->y == u->y;
}

int units_column_escorts(const ColonizeUnitPool* pool, int leader_id, int* out, int max) {
  const ColonizeUnit* l = units_get_const(pool, leader_id);
  int n = 0;
  for (int i = 0; l && i < units_slot_end(pool) && n < max; ++i) {
    const ColonizeUnit* u = &pool->units[i];
    if (u->id != leader_id && u->follow_unit_id == leader_id && units_follow_holding(pool, u)) {
      out[n++] = u->id;
    }
  }
  return n;
}

/* The 465b gate without its roll: cost <= left || spent == 0. */
static bool units_column_step_sure(const ColonizeUnitPool* pool, const ColonizeWorldMap* map, int id, int nx, int ny) {
  const int left = units_remaining_mp(pool, id);
  return left > 0 &&
    (units_move_cost(pool, id, map, nx, ny) <= left || left >= units_max_mp(pool, id));
}

UnitsColumnStep units_column_step_check(const ColonizeWorld* w, int leader_id, int nx, int ny) {
  const ColonizeUnitPool* pool = w->units;
  const ColonizeUnit* l = units_get_const(pool, leader_id);
  int esc[UNITS_TILE_STACK_MAX];
  const int n = l && w->map ? units_column_escorts(pool, leader_id, esc, UNITS_TILE_STACK_MAX) : 0;
  if (n == 0 || !map_in_bounds(w->map, nx, ny)) {
    return UNITS_COLUMN_ALONE;
  }
  const int cid = w->colonies ? colonies_id_at(w->colonies, nx, ny) : -1;
  const ColonizeColony* col = cid >= 0 ? colonies_get(w->colonies, cid) : NULL;
  const bool own_colony = col && col->active && col->nation_id == l->nation_id;
  const bool land_tile = map_tile_is_land(w->map, nx, ny);
  if (units_is_sea(pool, leader_id) ? land_tile && !own_colony : !land_tile) {
    return UNITS_COLUMN_ALONE;
  }
  const ColonizeUnit* occ = units_get_const(pool, units_id_at(pool, nx, ny));
  if ((occ && occ->nation_id != l->nation_id) || (col && col->active && !own_colony) ||
      units_tribe_nation_at(units_world_col1(w), nx, ny) >= 4) {
    return UNITS_COLUMN_ALONE;
  }
  if (!units_column_step_sure(pool, w->map, leader_id, nx, ny)) {
    return UNITS_COLUMN_SHORT;
  }
  for (int k = 0; k < n; ++k) {
    if (!units_column_step_sure(pool, w->map, esc[k], nx, ny)) {
      return UNITS_COLUMN_SHORT;
    }
  }
  return UNITS_COLUMN_OK;
}

void units_column_release(ColonizeUnitPool* pool, int leader_id) {
  int esc[UNITS_TILE_STACK_MAX];
  const int n = units_column_escorts(pool, leader_id, esc, UNITS_TILE_STACK_MAX);
  for (int k = 0; k < n; ++k) {
    units_clear_orders(pool, esc[k]);
  }
}

void units_column_follow_w(const ColonizeWorld* w, const int* ids, int n, int nx, int ny) {
  ColonizeWorld calm = *w;
  calm.rng = NULL;
  for (int k = 0; k < n; ++k) {
    const ColonizeUnit* e = units_get_const(w->units, ids[k]);
    if (e && e->active && e->orders == UNITS_ORDER_FOLLOW && units_is_on_map(e)) {
      (void)units_try_move_w(&calm, ids[k], nx, ny);
    }
  }
}

bool units_advance_follow_one_step_w(
  const ColonizeWorld* w,
  int unit_id
) {
  ColonizeUnitPool* pool = w->units;

  ColonizeUnit* u = units_get(pool, unit_id);
  if (!u || !u->active || u->orders != UNITS_ORDER_FOLLOW) {
    return false;
  }
  const ColonizeUnit* t = units_get_const(pool, u->follow_unit_id);
  if (!t || !t->active || !units_is_on_map(t)) {
    units_clear_orders(pool, unit_id);
    return false;
  }
  /* Stacked with the target — hold FOLLOW, no MP spend. */
  if (u->x == t->x && u->y == t->y) {
    return true;
  }
  /* Retarget tile goto toward target, one step, restore FOLLOW order. No rng:
   * an escort never takes the partial-MP roll (it parks instead). */
  const int tid = u->follow_unit_id;
  u->orders = UNITS_ORDER_GOTO;
  u->goto_x = t->x;
  u->goto_y = t->y;
  ColonizeWorld calm = *w;
  calm.rng = NULL;
  const bool stepped = units_advance_goto_one_step_w(&calm, unit_id);
  u = units_get(pool, unit_id);
  if (!u || !u->active) {
    return false;
  }
  /* Re-arm FOLLOW unless the unit was cleared (arrived / blocked clears goto). */
  u->orders = UNITS_ORDER_FOLLOW;
  u->follow_unit_id = tid;
  u->goto_x = t->x;
  u->goto_y = t->y;
  return stepped;
}


#define UNITS_FLOOD_W 16
#define UNITS_FLOOD_POPS 0xe1 /* raw 103979: `DS:0x2d18 < 0xe1` */

/*
 * FUN_6662_00f2 per-edge cost for stepping (cx,cy) -> (nx,ny)
 * (raw 103928-103942 expansion, 104015-104028 neighbour pick):
 *   1  when FA(cur)&0xa && FA(cand)&0xa   (layer2 road 0x08 / city 0x02
 *                                           on both tiles: road move)
 *      or DS:0x1dd4 (`uniform`; the expansion only — the neighbour pick
 *      never reads it)
 *      or river(cur)&0x40 && river(cand)&0x40 && cardinal step
 *   else `movement < 4` ? 3 : terr_cost[cand]*3.
 */
static int units_flood_edge(
  const ColonizeWorldMap* map, bool low_move, bool uniform, int cx, int cy, int nx, int ny
) {
  const bool road_cur = map_tile_has_road(map, cx, cy) || map_tile_has_city(map, cx, cy);
  const bool road_cand = map_tile_has_road(map, nx, ny) || map_tile_has_city(map, nx, ny);
  if ((road_cur && road_cand) || uniform) {
    return 1;
  }
  if (map_tile_has_river(map, cx, cy) && map_tile_has_river(map, nx, ny) &&
      (cx == nx || cy == ny)) {
    return 1;
  }
  int edge = low_move ? 3 : map_dos_terr_cost_byte(map_dos_terr_class_at(map, nx, ny)) * 3;
  /*
   * Out-of-table guard, not DOS: the terrain-class records only run 0..28, so
   * DOS never indexes the 255 bytes sitting at 29..31 and its flood applies no
   * clamp. The port's class comes from terrain_byte & 0x1f, which can reach
   * 30/31 on a corrupt or hand-edited map, and both map.c cost helpers already
   * fold that sentinel to 1 (map_move_spent_thirds, map_move_cost_step). Same
   * fold here so the flood cannot price a tile at 765 thirds that the real move
   * charges 1 for. No effect on any class a valid map produces.
   */
  if (edge > 100) {
    edge = 1;
  }
  return edge > 0 ? edge : 1;
}

/* TB-60 fix: a colony of `nation` on or next to (x,y), i.e. the tile is in
 * that colony's radius. */
static bool units_flood_in_colony_radius(
  const ColonizeColonyPool* colonies, int nation, int x, int y
) {
  if (!colonies) {
    return false;
  }
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &colonies->colonies[i];
    if (c->active && c->nation_id == nation && abs(c->x - x) <= 1 && abs(c->y - y) <= 1) {
      return true;
    }
  }
  return false;
}

/*
 * The ownership terms on a candidate tile (raw 103955-103964, re-applied in
 * the neighbour pick raw 104044-104052), keyed on DS:0x1dd6 (`owner`).
 * Returns -1 = reject, else the additive penalty (0 or 8). owner < 0 (the
 * DS:0x1dd6 = -1 callers: 0906, road-connect, AI_MOVE goto) has no terms.
 */
static int units_flood_owner_term(
  const ColonizeWorldMap* map,
  const ColonizeColonyPool* colonies,
  const ColonizeCol1Save* col1,
  int owner,
  int nx,
  int ny
) {
  if (owner < 0) {
    return 0;
  }
  /* FUN_281f_06d2: settlement / unit owner on the tile. */
  const int occupant = map_tile_tribe_or_presence(map, nx, ny);
  if (occupant >= 0 && occupant != owner) {
    return -1;
  }
  /* FUN_281f_06e6 (FUN_1000_88d6): improved tile of a Euro nation `owner` is
   * at peace with. DOS indexes the relation table with the caller's nation
   * unguarded; for a tribe that reads outside the 4-entry Euro table, which
   * the port cannot reproduce, so the term is Euro-only. */
  if (owner <= 3 && col1 && map->improve &&
      map->improve[(size_t)ny * (size_t)map->width + (size_t)nx] != 0) {
    const int peer = units_tile_owner_nibble(map, nx, ny);
    /* DOS 88d6: euro_relation & 0x40 = PEACE (bit map re-derived 2026-08-27). */
    /* TB-60: the nibble is the nation of the last unit that stood alone on
     * the tile (FUN_1427_02ca), so a peer's unit walking our roads marks them
     * as the peer's. DOS reads it as the owner; the fix requires the tile to
     * be in a colony radius of that peer. */
    if (peer >= 0 && peer <= 3 && peer != owner &&
        (col1->nation[owner].euro_relation[peer] & AI_DIPLO_PEACE) != 0 &&
        (dos_buggy_behavior() || units_flood_in_colony_radius(colonies, peer, nx, ny))) {
      /* `3 < owner || DS:0x543f[owner] != 0` (AI) rejects; the human pays +8. */
      if (!col1_nation_is_human(col1, owner, g_units_combat_human_nation)) {
        return -1;
      }
      return 8;
    }
  }
  return 0;
}

/*
 * The one cost grid FUN_6662_00f2 keeps at DS:-0x5d90 (16x16 bytes, origin
 * goal-8), its queue (DS:-0x5c8e / -0x5b8e) and its goal key (DS:0x2d1a /
 * 0x2d1c). Every 00f2 caller shares it: the goto tiers, FUN_6662_0906 (09ae
 * snap, the 4962 ship-pressure probe) and the 5952 road-connect walk, so a
 * flood for one of them replaces the key the next goto step tests (port_bugs.md
 * #1045). Costs are bytes and wrap past 255 exactly as DOS stores them.
 */
typedef struct UnitsFloodGrid {
  uint8_t cost[UNITS_FLOOD_W][UNITS_FLOOD_W]; /* [x - ox][y - oy] */
  uint8_t qx[256];
  uint8_t qy[256];
  int key_x;
  int key_y;
  const ColonizeWorldMap* map;
  /* TB-44 fix only (!dos_buggy_behavior()): the mover rules the grid was
   * flooded under; a mismatch forces a rebuild. Not part of the RTST blob. */
  bool rules_valid;
  bool sea;
  bool low_move;
  bool uniform;
  bool native;
  int owner;
  const ColonizeCol1Save* col1;
  int colony_toll; /* port-only wagon detour; keyed in every rule mode */
} UnitsFloodGrid;

static UnitsFloodGrid s_flood = {.key_x = -1, .key_y = -1};
/* DS:0x1dd2 survives nested 0906 probes; 0f74 sets it only on entry. */
static int s_flood_type_index;
static bool s_flood_low_move;

/* Not a DOS act: DOS never reloads a different world into the same DS. A
 * New Game / Load can reuse a goal coordinate on a different map, so drop
 * the key with the rest of the goto statics. */
static void units_flood_cache_invalidate(void) {
  s_flood.key_x = -1;
  s_flood.key_y = -1;
  s_flood.map = NULL;
  s_flood.rules_valid = false;
}

/* One FUN_6662_00f2 invocation: the DS globals and registers it reads. */
typedef struct UnitsFloodReq {
  int mover_x;      /* AX */
  int mover_y;      /* DX */
  int goal_x;       /* DS:0xa14e */
  int goal_y;       /* DS:0xa14c */
  int type_index;   /* DS:0x1dd2 */
  bool low_move;    /* DS:0x5234[type] < 4; probes use canonical DOS costs */
  bool sea;         /* DS:0x1dd2 in 0x0d..0x12 (taken from the type's domain:
                     * fixture pools do not use DOS row numbers) */
  int owner;        /* DS:0x1dd6, -1 = no ownership terms */
  int cap;          /* BX: DS:0xa370 seed */
  bool uniform;     /* DS:0x1dd4 */
  int mover_id;     /* port-only units_can_enter_w filter; -1 = none */
  const ColonizeCol1Save* col1; /* owner-term peace read (units_world_col1) */
  int colony_toll;  /* port-only, 0 = DOS: see units_flood_colony_toll */
} UnitsFloodReq;

/*
 * Port pathing tweak, not DOS: the FUN_465b_0bd1 colony-enter arm
 * exhausts a wagon (units_move_colony_arrival), but 00f2 prices a colony tile
 * like road, so a Go To / trade-route wagon walks into every colony on its way
 * and loses the rest of its turn there. The flood adds r->colony_toll (one
 * move, UNITS_MP_PER_TILE thirds) for stepping into a colony that is not the
 * goal: enough to prefer a road round it, not enough to prefer open terrain.
 */
static int units_flood_colony_toll(
  const ColonizeColonyPool* colonies, const UnitsFloodReq* r, int x, int y
) {
  if (r->colony_toll <= 0 || !colonies || (x == r->goal_x && y == r->goal_y)) {
    return 0;
  }
  return colonies_id_at(colonies, x, y) >= 0 ? r->colony_toll : 0;
}

/* units_can_enter_w for the flood / BFS / greedy statics, which hold loose
 * const pools (units_can_enter_w reads units / colonies / map only). */
static bool units_flood_can_enter(
  const ColonizeUnitPool* pool,
  const ColonizeColonyPool* colonies,
  const ColonizeWorldMap* map,
  int type_index,
  int x,
  int y,
  int mover_id
) {
  const ColonizeWorld ew = world_make(
    (ColonizeUnitPool*)pool, (ColonizeColonyPool*)colonies, (ColonizeWorldMap*)map,
    NULL, false, NULL, NULL
  );
  return units_can_enter_w(&ew, type_index, x, y, mover_id);
}

/* FUN_281f_0696 (FUN_137f_0358): a Euro colony (settlement owner <= 3). */
static bool units_flood_euro_colony_at(const ColonizeWorldMap* map, int x, int y) {
  if (!map_tile_has_city(map, x, y)) {
    return false;
  }
  const int owner = units_tile_owner_nibble(map, x, y);
  return owner >= 0 && owner <= 3;
}

/*
 * The candidate gate both halves of 00f2 spell identically (raw 103917-103953
 * / 104017-104037): inside the |cand-goal| < 8 window, on the map
 * (FUN_281f_0302), and either in the mover's domain (DS:0x1dd2 0x0d..0x12 =
 * sea, r->sea; sea tiles must be the main ocean, FUN_281f_06b4 == 1) or a Euro
 * colony (FUN_281f_0696) that is the mover's own tile or the grid key;
 * natives (DS:0x1dd2 >= 0x13) also refuse FUN_137f_0598 rumour tiles
 * (port_bugs.md #1043). The layer3 region nibble is 0 on synthetic maps; that is
 * read as the main ocean, as units_coarse_body_id does.
 */
static bool units_flood_cand_ok(
  const ColonizeUnitPool* pool,
  const ColonizeWorldMap* map,
  const ColonizeColonyPool* colonies,
  const UnitsFloodReq* r,
  int key_x,
  int key_y,
  int nx,
  int ny
) {
  if (abs(nx - r->goal_x) >= 8 || abs(ny - r->goal_y) >= 8) {
    return false;
  }
  /* FUN_281f_0302 = FUN_137f_000a: 1 <= x < width-1, 1 <= y < height-1 (the
   * rim is off the map). map_in_bounds here let the flood reach rim tiles
   * once the live-move filter below was gone. */
  if (!map_coords_inset(map, nx, ny)) {
    return false;
  }
  const int cls = map_dos_terr_class_at(map, nx, ny);
  const bool cand_sea = cls == 0x19 || cls == 0x1a;
  const bool mover_sea = r->sea;
  bool ok = cand_sea == mover_sea;
  if (ok && mover_sea) {
    const int region = (int)(map_get_layer3(map, nx, ny) & 0x0fu);
    ok = region == 1 || region == 0;
  }
  if (!ok) {
    if (!units_flood_euro_colony_at(map, nx, ny) ||
        !((nx == r->mover_x && ny == r->mover_y) || (nx == key_x && ny == key_y))) {
      return false;
    }
  }
  if (r->type_index >= 0x13 && map_dos_0598_rumour_tile(map, nx, ny)) {
    return false;
  }
  /* No live-move filter here: DOS 00f2 gates a candidate only on the tests
   * above and the DS:0x1dd6 owner term; the flood grows through foreign
   * colonies and occupied tiles, and FUN_465b_0000 refuses the step later.
   * The port's former units_can_enter_w filter skipped Baltimore / Penobscot
   * for a tribe mover, which reordered the 225-pop queue and left (38,42) at
   * 14 where DOS has 16 (DOSBox america 129->130 grid dump). */
  (void)pool;
  (void)colonies;
  return true;
}

/*
 * DOS-LITERAL FUN_6662_00f2 raw 103841-104095 (the Z/Esc debug overlay tail
 * excluded). A DESTINATION flood: seeded at the goal with cost 1, expanded
 * outward over at most 225 pops; a popped cell above DS:0xa370 is not
 * expanded, and popping the mover's tile lowers DS:0xa370 to its cost. The
 * grid is rebuilt only when the key moved or grid[mover] == 0 (port_bugs.md #706);
 * otherwise DS:0xa370 stays 0. The reuse ignores the mover's type, owner, domain
 * and low-move: DOS bug, reproduced in DOS mode only (docs/tolerated_dos_bugs.md TB-44).
 * The neighbour pick runs when DS:0xa370 < cap:
 * cand cost (+8 term) must be non-zero and below grid[mover]; score adds
 * the mover->cand edge; lowest score wins, a tie only on a strictly smaller
 * FUN_124c_0040 distance to the goal; both bounds start at 99.
 * Returns the direction (0..7) or -1; *out_cost = DS:0xa370.
 */
static int units_flood_00f2(
  const ColonizeUnitPool* pool,
  const ColonizeWorldMap* map,
  const ColonizeColonyPool* colonies,
  const UnitsFloodReq* r,
  int* out_cost
) {
  UnitsFloodGrid* g = &s_flood;
  const int ox = r->goal_x - UNITS_FLOOD_W / 2;
  const int oy = r->goal_y - UNITS_FLOOD_W / 2;
  /* DS:0x5234 is moves*3: `< 4` only for 1-tile types. */
  const bool low_move = r->low_move;
  const int mlx = r->mover_x - ox;
  const int mly = r->mover_y - oy;
  const bool mover_in = mlx >= 0 && mly >= 0 && mlx < UNITS_FLOOD_W && mly < UNITS_FLOOD_W;
  /* DOS reads whatever DS byte sits at grid[mover] when the mover is outside
   * the 16x16 block; the port reads 0 (rebuild). */
  int flood_cost_at_mover = 0;  /* DS:0xa370 */
  bool rebuild = g->map != map || g->key_x != r->goal_x || g->key_y != r->goal_y || !mover_in ||
      g->cost[mlx][mly] == 0;
  /* TB-44: DOS keys the reuse on the goal only; fixed under
   * !dos_buggy_behavior() by also keying on the mover's flood rules. */
  if (!rebuild && !dos_buggy_behavior()) {
    rebuild = !g->rules_valid || g->sea != r->sea || g->low_move != low_move ||
      g->uniform != r->uniform || g->native != (r->type_index >= 0x13) || g->owner != r->owner ||
      g->col1 != r->col1;
  }
  rebuild = rebuild || g->colony_toll != r->colony_toll;
  if (getenv("UNITS_FLOOD_TRACE")) fprintf(stderr, "[00f2] mover %d (%d,%d) cap %d owner %d type %d key (%d,%d) goal (%d,%d) grid[mover] %d rebuild %d\n", r->mover_id, r->mover_x, r->mover_y, r->cap, r->owner, r->type_index, g->key_x, g->key_y, r->goal_x, r->goal_y, mover_in ? g->cost[mlx][mly] : -1, rebuild);
  if (rebuild) {
    g->map = map;
    g->key_x = r->goal_x;
    g->key_y = r->goal_y;
    g->rules_valid = true;
    g->sea = r->sea;
    g->low_move = low_move;
    g->uniform = r->uniform;
    g->native = r->type_index >= 0x13;
    g->owner = r->owner;
    g->col1 = r->col1;
    g->colony_toll = r->colony_toll;
    memset(g->cost, 0, sizeof(g->cost));
    int head = 0;          /* DS:0x2d18, a plain int */
    unsigned tail = 1;     /* DS:0x2d16, byte-wrapped */
    g->qx[0] = (uint8_t)r->goal_x;
    g->qy[0] = (uint8_t)r->goal_y;
    g->cost[r->goal_x - ox][r->goal_y - oy] = 1;
    flood_cost_at_mover = r->cap;
    do {
      const int cx = g->qx[head & 0xff];
      const int cy = g->qy[head & 0xff];
      ++head;
      const int e = g->cost[cx - ox][cy - oy];
      if (e > flood_cost_at_mover) {
        continue;
      }
      if (cx == r->mover_x && cy == r->mover_y) {
        flood_cost_at_mover = e;
        continue;
      }
      /* The mover steps from each candidate into (cx,cy). */
      const int toll = units_flood_colony_toll(colonies, r, cx, cy);
      for (int d = 0; d < 8; ++d) {
        const int nx = cx + MAP_DIR8_DX[d];
        const int ny = cy + MAP_DIR8_DY[d];
        if (!units_flood_cand_ok(pool, map, colonies, r, g->key_x, g->key_y, nx, ny)) {
          continue;
        }
        const int term = units_flood_owner_term(map, colonies, r->col1, r->owner, nx, ny);
        if (term < 0) {
          continue;
        }
        const int c = e + term + toll + units_flood_edge(map, low_move, r->uniform, cx, cy, nx, ny);
        uint8_t* slot = &g->cost[nx - ox][ny - oy];
        if (*slot == 0 || c < (int)*slot) {
          *slot = (uint8_t)c;
          g->qx[tail] = (uint8_t)nx;
          g->qy[tail] = (uint8_t)ny;
          tail = (tail + 1) & 0xffu;
        }
      }
    } while ((int)tail != head && head < UNITS_FLOOD_POPS);
  }

  int best = -1;
  if (flood_cost_at_mover < r->cap) {
    const int unit_cost = g->cost[mlx][mly];
    int best_score = 99;
    int best_tie = 99;
    for (int d = 0; d < 8; ++d) {
      const int nx = r->mover_x + MAP_DIR8_DX[d];
      const int ny = r->mover_y + MAP_DIR8_DY[d];
      if (!units_flood_cand_ok(pool, map, colonies, r, g->key_x, g->key_y, nx, ny)) {
        continue;
      }
      const int term = units_flood_owner_term(map, colonies, r->col1, r->owner, nx, ny);
      if (term < 0) {
        continue;
      }
      int c = g->cost[nx - ox][ny - oy] + term;
      if (c == 0 || c >= unit_cost) {
        continue;
      }
      /* port_bugs.md #700: no MP pre-filter; FUN_465b_0000 owns the overspend. */
      c += units_flood_edge(map, low_move, false, r->mover_x, r->mover_y, nx, ny);
      c += units_flood_colony_toll(colonies, r, nx, ny);
      if (getenv("UNITS_FLOOD_TRACE")) fprintf(stderr, "[flood] mover %d (%d,%d) goal (%d,%d) d%d cand (%d,%d) grid %d c %d tie %d best %d/%d\n", r->mover_id, r->mover_x, r->mover_y, r->goal_x, r->goal_y, d, nx, ny, g->cost[nx - ox][ny - oy], c, map_dos_dist(r->goal_x - nx, r->goal_y - ny), best_score, best_tie);
      if (c > best_score) {
        continue;
      }
      const int tie = map_dos_dist(r->goal_x - nx, r->goal_y - ny);
      if (c < best_score) {
        best_score = c;
      } else if (best_tie <= tie) {
        continue;
      }
      best = d;
      best_tie = tie;
    }
  }
  if (out_cost) {
    *out_cost = flood_cost_at_mover;
  }
  return best;
}

/*
 * FUN_6662_0906: -1 unless |a-b| < 8 on both axes, 0 when a == b, else the
 * 00f2 flood from b with DS:0x1dd2 = sea ? Caravel (0xd) : Soldier (1),
 * DS:0x1dd6 = -1, BX = cap, on the shared grid; DS:0xa370 when it found a
 * step (so 0 when the grid was reused), else -1. `uniform` is the caller's
 * DS:0x1dd4 (only the 67f4 populator sets it).
 */
static int units_flood_0906(
  const ColonizeUnitPool* pool,
  const ColonizeWorldMap* map,
  int ax,
  int ay,
  int bx,
  int by,
  int cap,
  int sea,
  bool uniform
) {
  if (ax == bx && ay == by) {
    return 0;
  }
  if (abs(ax - bx) >= 8 || abs(ay - by) >= 8) {
    return -1;
  }
  /* FUN_6662_0906 raw 104185: unlike owner, the type is not restored. */
  s_flood_type_index = sea ? 0x0d : 0x01;
  s_flood_low_move = sea == 0;
  const UnitsFloodReq r = {
    .mover_x = ax, .mover_y = ay, .goal_x = bx, .goal_y = by,
    .type_index = sea ? 0x0d : 0x01, .low_move = sea == 0,
    .sea = sea != 0, .owner = -1, .cap = cap,
    .uniform = uniform, .mover_id = -1
  };
  int cost = 0;
  if (units_flood_00f2(pool, map, NULL, &r, &cost) < 0) {
    return -1;
  }
  return cost;
}

int units_short_sea_route_cost(
  const ColonizeUnitPool* pool, const ColonizeWorldMap* map, int ax, int ay, int bx, int by
) {
  /* FUN_4962_0018 raw 78274: FUN_2a1f_027e(8, 1, colony) from the ship tile. */
  return units_flood_0906(pool, map, ax, ay, bx, by, 8, 1, false);
}

int units_flood_step_dir(
  const ColonizeWorld* w,
  int mover_x,
  int mover_y,
  int goal_x,
  int goal_y,
  int type_index,
  int owner,
  int cap,
  bool uniform
) {
  if (!w || !w->units || !w->map) {
    return -1;
  }
  const UnitsFloodReq r = {
    .mover_x = mover_x, .mover_y = mover_y, .goal_x = goal_x, .goal_y = goal_y,
    .type_index = type_index,
    .low_move = units_type_max_mp(units_type(w->units, type_index)) < 4,
    .sea = units_type(w->units, type_index) != NULL &&
           units_type(w->units, type_index)->domain == COLONIZE_UNIT_DOMAIN_SEA,
    .owner = owner, .cap = cap, .uniform = uniform,
    .mover_id = -1, .col1 = units_world_col1(w)
  };
  return units_flood_00f2(w->units, w->map, w->colonies, &r, NULL);
}

/* The goto tiers' 00f2 call: FUN_6662_0f74 with the current DS:0x1dd2 and
 * DS:0x1dd6 as FUN_479b_0972 left it (-1 for AI_MOVE, port_bugs.md #1041). */
static bool units_flood_next_step(
  const ColonizeUnitPool* pool,
  const ColonizeCol1Save* col1,
  int unit_id,
  const ColonizeWorldMap* map,
  const ColonizeColonyPool* colonies,
  int gx,
  int gy,
  int cap,
  int* out_x,
  int* out_y
) {
  const ColonizeUnit* u = units_get_const(pool, unit_id);
  if (!u || !out_x || !out_y || !map_in_bounds(map, gx, gy)) {
    return false;
  }
  const UnitsFloodReq r = {
    .mover_x = u->x, .mover_y = u->y, .goal_x = gx, .goal_y = gy,
    .type_index = s_flood_type_index, .low_move = s_flood_low_move,
    .sea = units_unit_is_sea(pool, u),
    /* DS:0x1dd6: FUN_479b_0972 writes nation (-1 for orders 0xc) on entry and
     * -1 on every exit (raw 75788-75791 / 75845). A native never passes
     * through 0972: the 021a march (OVL13 0x1468) calls FUN_1000_a400 =
     * FUN_2a1f_0210 -> 0f74 directly, so its flood runs on the -1 the last
     * 0972 exit / 0906 restore left (DOSBox america 129->130: the Mounted
     * Warrior's 00f2 at (38,43) has owner -1, the port scored owner 11). */
    .owner = (u->orders == UNITS_ORDER_AI_MOVE || u->nation_id > 3) ? -1 : u->nation_id,
    .cap = cap, .uniform = false, .mover_id = unit_id, .col1 = col1,
    .colony_toll = ((u->orders == UNITS_ORDER_GOTO || u->orders == UNITS_ORDER_TRADE_ROUTE) &&
                    units_type_is_wagon(units_type(pool, u->type_index)))
                     ? UNITS_MP_PER_TILE
                     : 0
  };
  const int d = units_flood_00f2(pool, map, colonies, &r, NULL);
  if (d < 0) {
    return false;
  }
  *out_x = u->x + MAP_DIR8_DX[d];
  *out_y = u->y + MAP_DIR8_DY[d];
  return true;
}

static bool units_bfs_next_step(
  const ColonizeUnitPool* pool,
  int unit_id,
  const ColonizeWorldMap* map,
  const ColonizeColonyPool* colonies,
  int gx,
  int gy,
  int* out_x,
  int* out_y
) {
  const ColonizeUnit* u = units_get_const(pool, unit_id);
  if (!u || !map || !out_x || !out_y) {
    return false;
  }
  const int w = (int)map->width;
  const int h = (int)map->height;
  if (w <= 0 || h <= 0 || w * h > 128 * 128) {
    /* Huge maps: fall back without allocating a full visit grid. */
    return false;
  }

  const int cells = w * h;
  uint8_t* visited = (uint8_t*)calloc((size_t)cells, 1);
  int* parent = (int*)malloc((size_t)cells * sizeof(int));
  if (!visited || !parent) {
    free(visited);
    free(parent);
    return false;
  }
  for (int i = 0; i < cells; ++i) {
    parent[i] = -1;
  }

  int* qx = (int*)malloc((size_t)cells * sizeof(int));
  int* qy = (int*)malloc((size_t)cells * sizeof(int));
  if (!qx || !qy) {
    free(visited);
    free(parent);
    free(qx);
    free(qy);
    return false;
  }

  int qh = 0;
  int qt = 0;
  const int start = u->y * w + u->x;
  visited[start] = 1;
  qx[qt] = u->x;
  qy[qt] = u->y;
  qt++;

  bool found = false;
  while (qh < qt) {
    const int cx = qx[qh];
    const int cy = qy[qh];
    ++qh;
    if (cx == gx && cy == gy) {
      found = true;
      break;
    }
    for (int dy = -1; dy <= 1; ++dy) {
      for (int dx = -1; dx <= 1; ++dx) {
        if (dx == 0 && dy == 0) {
          continue;
        }
        const int nx = cx + dx;
        const int ny = cy + dy;
        if (nx < 0 || ny < 0 || nx >= w || ny >= h) {
          continue;
        }
        const int ni = ny * w + nx;
        if (visited[ni]) {
          continue;
        }
        if (!units_flood_can_enter(pool, colonies, map, u->type_index, nx, ny, unit_id)) {
          continue;
        }
        visited[ni] = 1;
        parent[ni] = cy * w + cx;
        qx[qt] = nx;
        qy[qt] = ny;
        qt++;
      }
    }
  }

  bool ok = false;
  if (found) {
    int cur = gy * w + gx;
    int prev = parent[cur];
    while (prev >= 0 && prev != start) {
      cur = prev;
      prev = parent[cur];
    }
    if (prev == start) {
      *out_x = cur % w;
      *out_y = cur / w;
      /* port_bugs.md #700: no MP pre-filter (the DOS pathfinder never reads MP;
       * FUN_465b_0000 raw 75643 owns the overspend). */
      ok = true;
    }
  }

  free(visited);
  free(parent);
  free(qx);
  free(qy);
  return ok;
}

/*
 * TB-64 fix (!dos_buggy_behavior(), human far tier): the cheapest path to the
 * goal in real move thirds (map_move_spent_thirds: roads and cardinal river
 * steps cost 1), so a long Go To stays on the road or river instead of aiming
 * at the coarse waypoint's sample tile. Label-correcting search seeded at the
 * goal; same enterability, wagon colony toll and ownership terms as the flood.
 * Returns false when the goal is unreachable (the DOS tiers then run).
 */
static bool units_cost_next_step(
  const ColonizeUnitPool* pool,
  const ColonizeCol1Save* col1,
  int unit_id,
  const ColonizeWorldMap* map,
  const ColonizeColonyPool* colonies,
  int gx,
  int gy,
  int* out_x,
  int* out_y
) {
  const ColonizeUnit* u = units_get_const(pool, unit_id);
  if (!u || !map) {
    return false;
  }
  const int w = (int)map->width;
  const int h = (int)map->height;
  if (w <= 0 || h <= 0 || w * h > 128 * 128) {
    return false;
  }
  const int cells = w * h;
  int* dist = (int*)malloc((size_t)cells * sizeof(int));
  int* queue = (int*)malloc((size_t)cells * sizeof(int));
  uint8_t* state = (uint8_t*)calloc((size_t)cells, 1); /* bit0 queued, bit1 enter known, bit2 enterable */
  if (!dist || !queue || !state) {
    free(dist);
    free(queue);
    free(state);
    return false;
  }
  for (int i = 0; i < cells; ++i) {
    dist[i] = -1;
  }
  const UnitsFloodReq r = {
    .goal_x = gx, .goal_y = gy,
    .colony_toll = ((u->orders == UNITS_ORDER_GOTO || u->orders == UNITS_ORDER_TRADE_ROUTE) &&
                    units_type_is_wagon(units_type(pool, u->type_index)))
                     ? UNITS_MP_PER_TILE
                     : 0
  };
  const int start = u->y * w + u->x;
  const int goal = gy * w + gx;
  dist[goal] = 0;
  int head = 0;
  int count = 1;
  queue[0] = goal;
  state[goal] |= 1;
  while (count > 0) {
    const int ci = queue[head];
    head = (head + 1) % cells;
    --count;
    state[ci] &= (uint8_t)~1u;
    if (ci == start) {
      continue; /* the mover's own tile is never stepped through */
    }
    const int cx = ci % w;
    const int cy = ci / w;
    /* Stepping from (nx,ny) into (cx,cy). */
    const int toll = units_flood_colony_toll(colonies, &r, cx, cy);
    for (int d = 0; d < 8; ++d) {
      const int nx = cx + MAP_DIR8_DX[d];
      const int ny = cy + MAP_DIR8_DY[d];
      if (!map_coords_inset(map, nx, ny)) {
        continue;
      }
      const int ni = ny * w + nx;
      if (ni != start) {
        if (!(state[ni] & 2)) {
          state[ni] |= 2;
          if (units_flood_can_enter(pool, colonies, map, u->type_index, nx, ny, unit_id) &&
              units_flood_owner_term(map, colonies, col1, u->nation_id, nx, ny) >= 0) {
            state[ni] |= 4;
          }
        }
        if (!(state[ni] & 4)) {
          continue;
        }
      }
      /* A refused tile (-1) only reaches here as the goal: no term. */
      const int term = units_flood_owner_term(map, colonies, col1, u->nation_id, cx, cy);
      const int c = dist[ci] + map_move_spent_thirds(map, nx, ny, cx, cy) + toll + (term > 0 ? term : 0);
      if (dist[ni] >= 0 && c >= dist[ni]) {
        continue;
      }
      dist[ni] = c;
      if (!(state[ni] & 1) && count < cells) {
        state[ni] |= 1;
        queue[(head + count) % cells] = ni;
        ++count;
      }
    }
  }
  bool ok = false;
  if (dist[start] >= 0) {
    int best = -1;
    int best_tie = 0;
    for (int d = 0; d < 8; ++d) {
      const int nx = u->x + MAP_DIR8_DX[d];
      const int ny = u->y + MAP_DIR8_DY[d];
      if (!map_coords_inset(map, nx, ny)) {
        continue;
      }
      const int ni = ny * w + nx;
      if (dist[ni] < 0 || (ni != goal && !(state[ni] & 4))) {
        continue;
      }
      const int term = units_flood_owner_term(map, colonies, col1, u->nation_id, nx, ny);
      const int c = dist[ni] + map_move_spent_thirds(map, u->x, u->y, nx, ny) +
                    units_flood_colony_toll(colonies, &r, nx, ny) + (term > 0 ? term : 0);
      const int tie = map_dos_dist(gx - nx, gy - ny);
      if (best < 0 || c < best || (c == best && tie < best_tie)) {
        best = c;
        best_tie = tie;
        *out_x = nx;
        *out_y = ny;
        ok = true;
      }
    }
  }
  free(dist);
  free(queue);
  free(state);
  return ok;
}

/* DOS dir8 table (DS:0xb4/0xbe), also used project-wide; index^4 = reverse. */
static int units_dir8_index(int dx, int dy) {
  for (int i = 0; i < 8; ++i) {
    if (MAP_DIR8_DX[i] == dx && MAP_DIR8_DY[i] == dy) {
      return i;
    }
  }
  return -1;
}

/*
 * FUN_6662_0f74 anti-backtrack: reverse of unit+0x314f (`last_dir`), the one
 * facing byte shared with the Brave engine and the Euro AI (port_bugs.md #1046).
 * DOS tests `-1 < byte && (byte ^ 4) == dir`; 8 (stay) never matches a dir.
 */
static int units_goto_last_dir_reverse(const ColonizeUnit* u) {
  return u && u->last_dir >= 0 ? (u->last_dir ^ 4) : -1;
}

static void units_coarse_invalidate(void);

void units_reset_state(void) {
  /* The whole grid, not only its key: the RTST record carries the cost cells
   * and DS:0x1dd2, so a new game must start from the boot zeros. */
  s_flood = (UnitsFloodGrid){.key_x = -1, .key_y = -1};
  s_flood_type_index = 0;
  s_flood_low_move = false;
  units_flood_cache_invalidate();
  units_coarse_invalidate();
  units_last_hold_amount = 0; /* DS:0x8dc4: not in the save; RTST carries it */
  /* DS:0x1dc6/0x1dc7 are process-wide in DOS; the port keeps them per game
   * (dos_bugs.md DB-47). A port save's RTST chunk restores them after this. */
  units_lcr_counters_import((const uint8_t[2]){0, 0});
  g_units_wake_deferred_id = -1; /* a held 3180 wake never outlives its game */
  g_units_last_board_pax_id = -1; /* nor does a board record */
}

static uint8_t* path_w32(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
  return p + 4;
}

void units_path_state_export(uint8_t out[UNITS_PATH_STATE_SIZE]) {
  uint8_t* p = path_w32(out, (uint32_t)s_flood_type_index);
  *p++ = s_flood_low_move ? 1 : 0;
  p = path_w32(p, (uint32_t)s_flood.key_x);
  p = path_w32(p, (uint32_t)s_flood.key_y);
  memcpy(p, s_flood.cost, sizeof s_flood.cost);
}

void units_path_state_import(const uint8_t in[UNITS_PATH_STATE_SIZE], const struct ColonizeWorldMap* map) {
  s_flood_type_index = (int)rd_u32_le(in);
  s_flood_low_move = in[4] != 0;
  s_flood.key_x = (int)rd_u32_le(in + 5);
  s_flood.key_y = (int)rd_u32_le(in + 9);
  memcpy(s_flood.cost, in + 13, sizeof s_flood.cost);
  s_flood.map = s_flood.key_x >= 0 ? map : NULL;
  s_flood.rules_valid = false; /* TB-44 fix: rules not carried, rebuild once */
}

/*
 * The greedy tier's own ownership gate — FUN_6662_0f74 carries one, exactly
 * like 0015bc's flood tier (units_flood_owner_term), it is just spelled as a
 * hard skip instead of an additive penalty (viceroy_unpacked.c:104678-104690):
 *
 *   uVar19 = FUN_281f_06d2(cand);            // = FUN_1000_88c2, the same
 *   if ((int)uVar19 < 0 || uVar19 == uVar8)  // tile_tribe_or_presence the
 *     ... domain test; on mismatch fall through to LAB_6662_13a5
 *   else
 *   LAB_6662_13a5:
 *     uVar19 = FUN_281f_0696(cand);          // Euro settlement owner
 *     if (uVar19 != uVar8 || cand != (uVar21,uVar5)) goto LAB_6662_12f6;
 *
 * (uVar8 = the mover's nation nibble, unit+0x3147 & 0xf, :104553;
 *  uVar21/uVar5 = the goto goal, unit+0x314d/+0x314e, :104537-104538.)
 * So a tile another nation or tribe physically occupies — a foreign colony
 * or village counts even with no unit on it, since 06d2 reads the settlement
 * bit first — is never stepped through; the sole escape is this nation's OWN
 * colony when that colony is the goal itself. DOS's domain half of the same
 * `if` is already units_can_enter's job here (and its own-colony DOCK arm is
 * the same escape), so only the ownership half is expressed.
 *
 * NOT units_flood_owner_term: the flood's second arm (FUN_1000_88d6, the
 * improved-tile +8 on a peer's land) has no counterpart in 0f74, which knows
 * only "occupied by someone else" — porting the +8 here would be invention.
 */
static bool units_greedy_owner_ok(
  const ColonizeUnit* u,
  const ColonizeWorldMap* map,
  const ColonizeColonyPool* colonies,
  int nx,
  int ny,
  int gx,
  int gy
) {
  if (!u || u->nation_id < 0) {
    return true;
  }
  const int occupant = map_tile_tribe_or_presence(map, nx, ny);
  if (occupant < 0 || occupant == u->nation_id) {
    return true;
  }
  /* FUN_281f_0696: Euro colony owner (clamps any owner above 3 to -1). */
  const ColonizeColony* col =
    colonies ? colonies_get(colonies, colonies_id_at(colonies, nx, ny)) : NULL;
  const int colony_owner =
    (col && col->active && col->nation_id >= 0 && col->nation_id <= 3) ? col->nation_id : -1;
  return colony_owner == u->nation_id && nx == gx && ny == gy;
}

/* FUN_6662_0f74 raw 104680-104696: a candidate off the mover's domain
 * (0768 / 078c water test != local_26, e.g. a ship onto land) also jumps to
 * LAB_6662_13a5, which takes only the own colony that is the goal tile.
 * units_can_enter_w's DOCK arm has no goal test. port_bugs.md #1803. */
static bool units_greedy_domain_ok(
  const ColonizeUnitPool* pool,
  const ColonizeUnit* u,
  const ColonizeWorldMap* map,
  const ColonizeColonyPool* colonies,
  int nx,
  int ny,
  int gx,
  int gy
) {
  if (map_tile_is_water(map, nx, ny) == units_unit_is_sea(pool, u)) {
    return true;
  }
  const ColonizeColony* col =
    colonies ? colonies_get(colonies, colonies_id_at(colonies, nx, ny)) : NULL;
  return col && col->active && col->nation_id == u->nation_id && col->nation_id <= 3 &&
         nx == gx && ny == gy;
}

static bool units_greedy_next_step(
  const ColonizeUnitPool* pool,
  int unit_id,
  const ColonizeWorldMap* map,
  const ColonizeColonyPool* colonies,
  ColonizeDosRng* rng,
  /* gx/gy = DS:0xa14e/0xa14c, the tile the last flood aimed at (goal on the
   * near tier, coarse waypoint on the far one) — every distance term uses
   * it. goal_x/goal_y = the unit's real +0x314d/e goal, which only the
   * 06d2/0696 own-colony escape reads (raw 104690). port_bugs.md #698. */
  int gx,
  int gy,
  int goal_x,
  int goal_y,
  int* out_x,
  int* out_y
) {
  const ColonizeUnit* u = units_get_const(pool, unit_id);
  if (!u || !out_x || !out_y) {
    return false;
  }
  int best_x = -1;
  int best_y = -1;
  int best_score = 1 << 30;
  /*
   * port_bugs.md #732 (2026-09-23): the invented 5-candidate pre-tier
   * (`octile*10 + step_cost` over the goal-ward directions) that used to
   * run ahead of this loop is gone — it had no DOS counterpart and shadowed
   * the real FUN_6662_0f74 loop below almost every time. golden_ai_turns
   * 6/6 and the full suite are unchanged without it.
   */
  {
    /*
     * The 8-neighbour scored loop (FUN_6662_0f74's own scored tail,
     * viceroy_unpacked.c:104652-104720 — transcribed byte-exact, not the
     * `move_scoring_20e6_full.md` prose summary, which undersold the
     * distance term). Per-candidate:
     *   score = penalty + chebyshev(cand,goal)*4 + manhattan(cand,goal)*5
     * where penalty = 3 if the unit's max MP < 2 (`FUN_281f_090c`),
     * else terrain_cost[candidate_terrain]*3 (DS:0x2f76 offset +0 —
     * `map_dos_terr_cost_byte`, unblocked by the 2026-08-21 terrain-table
     * capture, `T4.1`/`terrain_yields.md`). AI-owned units (not the human
     * nation) additionally skip any candidate that doesn't improve or hold
     * (chebyshev+manhattan to goal) vs. the unit's current position —
     * `bVar27`'s `DS:0x543f` per-nation human-flag gate; reused via the
     * existing `g_units_combat_human_nation` module cache rather than
     * threading a new parameter through 16+ call sites.
     *
     * `FUN_281f_090c` itself re-resolved 2026-08-21 (its `address_mapping.csv`
     * row is stale/wrong — points at `FUN_1000_8afc`, an unrelated
     * village/nation-throttle function; the real 2-call thunk body's own
     * second call lands at `FUN_1427_065a` -> `FUN_0000_48ca`, confirmed a
     * clean, plausible max-MP accessor by direct disassembly, see
     * `euro_unit_act.md`'s T1.8 update). Real DOS formula there is
     * `type_table[type][DS:0x5234] + (3 if a per-nation capability bit is
     * set AND type is in the ship range 0xd..0x12, else 0)` — `DS:0x5234`
     * is this project's already-known `0x5236`/`0x5239`/`0x523d` unit-type
     * table (stride 0xe), offset +0, i.e. exactly `type->movement`, so the
     * `type->movement` read below is the right field. The ship-only `+3`
     * bonus is a real gap (not wired: the gating nation flag isn't
     * independently identified yet, and ship base movement is never <2 in
     * practice, so this bonus can't actually change the `<2` branch —
     * negligible real-world effect either way).
     */
    /* DOS bug not reproduced (docs/dos_bugs.md DB-37): FUN_281f_090c returns
     * thirds (>= 3 for every type), so DOS's `< 2` never holds and the penalty
     * is always terr_cost*3. The port tests `< 4` in thirds, like the flood
     * tier (DS:0x5234 < 4, raw 103896): a 1-move unit pays 3. */
    const int max_mp = units_max_mp(pool, unit_id);
    const bool is_human_unit =
      col1_nation_is_human(g_units_ff_col1, u->nation_id, g_units_combat_human_nation);
    const int cheb_cur = units_chebyshev(u->x, u->y, gx, gy);
    const int manh_cur = abs(gx - u->x) + abs(gy - u->y);
    /* DOS-LITERAL raw 104652: `for (local_14 = 0; local_14 < 8; ...)` walks
     * the DS:0xb4/0xbe direction table (N, NE, E, SE, S, SW, W, NW) and a
     * tie keeps the EARLIER direction (`local_24 < local_3e`). A row-major
     * dy/dx walk put W before E (America seed-100 save 53: the French
     * Merchantman beside Quebec stepped W where DOS steps E). */
    for (int d = 0; d < 8; ++d) {
      {
        const int dx = MAP_DIR8_DX[d];
        const int dy = MAP_DIR8_DY[d];
        const int nx = u->x + dx;
        const int ny = u->y + dy;
        const int cheb_cand = units_chebyshev(nx, ny, gx, gy);
        const int manh_cand = abs(gx - nx) + abs(gy - ny);
        /* DOS-LITERAL raw 104677 (port_bugs.md #1038): `local_28 = (DS:0x543f ==
         * 0)` (asm CMP 1 / SBB / NEG); `JZ` takes every candidate for an AI
         * nation, the human only keeps steps that do not move away. */
        if (is_human_unit && cheb_cand + manh_cand > cheb_cur + manh_cur) {
          continue;
        }
        /* 0f74's own 06d2/0696 gate, :104678-104690 — see
         * units_greedy_owner_ok. This is the loop DOS spells it in. */
        if (!units_greedy_owner_ok(u, map, colonies, nx, ny, goal_x, goal_y) ||
            !units_greedy_domain_ok(pool, u, map, colonies, nx, ny, goal_x, goal_y)) {
          continue;
        }
        if (!units_flood_can_enter(pool, colonies, map, u->type_index, nx, ny, unit_id)) {
          continue;
        }
        /* port_bugs.md #700: no MP pre-filter (see the head of this loop's tier). */
        /*
         * DOS-LITERAL FUN_6662_0f74 raw 104676-104690 (port_bugs.md #699).
         * ndisasm re-read of 6662:13d1-1420 (viceroy_unpacked_2.asm), because
         * the Ghidra parenthesisation of this test is misleading:
         *   13d1: (cur & 0x0a) && (FUN_281f_0754(cand) & 0x0a) -> 1
         *   13f0: (cur & 0x40) && (FUN_281f_072c(cand) & 0x40)
         *         && cur_x == cand_x                            -> 1
         *   1410: cur_y == cand_y                               -> 1
         *   else: FUN_281f_090c(unit) < 2 ? 3 : terr_cost*3
         * The 1410 arm is a bare `CMP local_40,local_e / JZ LAB_6662_13e9`
         * with no river operand in scope, i.e. DOS gives EVERY due-East /
         * due-West step the discounted penalty 1 whether or not a river or
         * road is involved.
         * DOS bug not reproduced (docs/dos_bugs.md DB-36): the river arm
         * wants `cur_x == cand_x || cur_y == cand_y`, the rule FUN_465b_0000
         * (raw 75450-75465) and the flood tier (units_flood_edge) use.
         */
        const bool road_cur =
          map_tile_has_road(map, u->x, u->y) || map_tile_has_city(map, u->x, u->y);
        const bool road_cand = map_tile_has_road(map, nx, ny) || map_tile_has_city(map, nx, ny);
        int penalty;
        if (road_cur && road_cand) {
          penalty = 1;
        } else if (map_tile_has_river(map, u->x, u->y) && map_tile_has_river(map, nx, ny) &&
                   (u->x == nx || u->y == ny)) {
          penalty = 1;
        } else {
          penalty = max_mp < 4 ? 3 : map_dos_terr_cost_byte(map_dos_terr_class_at(map, nx, ny)) * 3;
        }
        const int score = penalty + cheb_cand * 4 + manh_cand * 5;
        if (score < best_score) {
          best_score = score;
          best_x = nx;
          best_y = ny;
        }
      }
    }
  }
  if (getenv("UNITS_FLOOD_TRACE")) fprintf(stderr, "[greedy] unit %d (%d,%d) aim (%d,%d) goal (%d,%d) best (%d,%d) score %d last_dir %d orders %d plan %c rng %p\n", unit_id, u->x, u->y, gx, gy, goal_x, goal_y, best_x, best_y, best_score, u->last_dir, u->orders, u->col1_ai_plan, (void*)rng);
  if (best_x < 0) {
    return false;
  }
  /*
   * FUN_6662_0f74 tail (anti-backtrack wiggle): when the scored fallback's
   * best pick is the exact reverse of the unit's last-taken step, DOS
   * doesn't take it; an AI_SAIL unit rerolls up to 8 random directions
   * instead, accepting the first legal one. Cite: euro_unit_act.md T1.8.
   */
  if (units_dir8_index(best_x - u->x, best_y - u->y) == units_goto_last_dir_reverse(u)) {
    /* DOS-LITERAL raw 104722-104742 (port_bugs.md #1039): the reverse step is
     * always dropped; only `+0x314c == 0x0b && +0x314b != '9'` re-rolls,
     * every other order fails (MP exhausted, goto cleared by the caller). */
    if (rng == NULL || u->orders != UNITS_ORDER_AI_SAIL || u->col1_ai_plan == '9') {
      return false;
    }
    int wig_x = -1;
    int wig_y = -1;
    for (int tries = 0; tries < 8 && wig_x < 0; ++tries) {
      const int d = dos_rng_range(rng, 0, 7);
      const int nx = u->x + MAP_DIR8_DX[d];
      const int ny = u->y + MAP_DIR8_DY[d];
      /*
       * The reroll re-applies 06d2 as well (viceroy_unpacked.c:104724-104726:
       * `if ((-1 < uVar21) && (uVar21 != uVar8)) ... local_1c = 0xffff`), and
       * here with no own-colony escape at all — a random sidestep never lands
       * on someone else's square.
       */
      const int wig_occ = map_tile_tribe_or_presence(map, nx, ny);
      if (wig_occ >= 0 && u->nation_id >= 0 && wig_occ != u->nation_id) {
        continue;
      }
      /* Raw 104727: 0768(cand) != local_26 rejects, with no colony escape. */
      if (map_tile_is_water(map, nx, ny) != units_unit_is_sea(pool, u)) {
        continue;
      }
      if (!units_flood_can_enter(pool, colonies, map, u->type_index, nx, ny, unit_id)) {
        continue;
      }
      /* port_bugs.md #700: the reroll (raw 104724-104731) tests 06d2 / 0768 /
       * 06b4 / 0302 only — never the mover's MP. */
      wig_x = nx;
      wig_y = ny;
    }
    if (wig_x < 0) {
      /* All 8 rerolls rejected: DOS falls through to total failure here. */
      return false;
    }
    best_x = wig_x;
    best_y = wig_y;
  }
  *out_x = best_x;
  *out_y = best_y;
  return true;
}

/* ======================================================================
 * FUN_6662_0f74 far tier — coarse-grid waypoint pathing (2026-08-27 port).
 *
 * DOS keeps two quarter-resolution walkability bitmaps (DS:0x85e8 land,
 * DS:0x86f6 sea; 15 rows x 18 cols, stride 0x12, cell = 4x4 tiles, sample
 * point = (4cx+1, 4cy+1)) built once per game by FUN_OVL21_L0040__0007d8:
 * each cell byte is an 8-bit mask of the directions (DS:0xb4/0xbe order)
 * whose neighbour cell is reachable in that domain. OpenCol rebuilds the
 * same tables lazily per map (terrain is static): a cell holds the domain
 * when any tile of its 2x2 sample block does (the FUN_OVL20_L0000__000000
 * probe's own test), and bit d is set when a windowed flood between the two
 * sample points succeeds (FUN_67f4_0088 raw 105074: FUN_6662_0906 with
 * cap 9 under DS:0x1dd4 = 1, gate 0 < cost < 8; units_coarse_connected).
 * The shared 00f2 grid reuse drops some NE/SW links, as in DOS: a DOS bug
 * reproduced in DOS mode only, docs/tolerated_dos_bugs.md TB-1.
 *
 *   FUN_6662_09ae  snap (x,y) to a walkable cell: its own cell when the
 *                  probe and the 0906 relay (cap 0x12) pass, else the
 *                  nearest neighbour cell by DOS distance (FUN_124c_0040)
 *                  from cell centre to (x,y) passing the same two tests.
 *   0015c1         U = snap(unit), G = snap(goal); BFS over the coarse grid
 *                  from G (cost 1) until U pops; among U's neighbours pick
 *                  the lowest cost, ties by octile distance to the goal
 *                  (FUN_1000_856a); the 000000 probe turns that cell into a
 *                  real tile -> waypoint (DS:0xa14e/0xa14c).
 *   0f74 far arm   flood (0015bc) toward the waypoint; if that fails, toward
 *                  the probed centre of U (DS:0xa572/0xa574 * 4 + 1); then
 *                  the scored 8-neighbour fallback.
 * The sea probe requires region nibble 1 (0 on synthetic maps reads as 1).
 * ====================================================================== */
#define UNITS_COARSE_ROWS 15
#define UNITS_COARSE_COLS 18
typedef struct UnitsCoarseGrid {
  const ColonizeWorldMap* map;
  int width;
  int height;
  uint8_t mask[2][UNITS_COARSE_ROWS][UNITS_COARSE_COLS];
  uint8_t walk[2][UNITS_COARSE_ROWS][UNITS_COARSE_COLS];
} UnitsCoarseGrid;
static UnitsCoarseGrid s_units_coarse;

/* Not a DOS act (DOS populates once per map setup): units_coarse_build keys
 * the cache on map pointer + size, and a New Game / Load reuses the same
 * world_map struct at the same size with a different land/water layout. */
static void units_coarse_invalidate(void) {
  s_units_coarse.map = NULL;
}
/* ===================== Coarse-grid route caching & goto step advancement (units_coarse_domain_tile .. units_advance_goto) ===================== */


static int units_coarse_domain_tile(const ColonizeWorldMap* map, int x, int y, int sea) {
  if (x < 0 || y < 0 || x >= (int)map->width || y >= (int)map->height) {
    return 0;
  }
  const int water = map_tile_is_water(map, x, y) || map_tile_is_high_seas(map, x, y);
  return sea ? water : !water;
}

/* Body id a coarse cell probe compares (FUN_1000_88a4 on the sample tile):
 * land -> continent id; sea -> the DOS ocean-body nibble (1 = the main
 * ocean, lakes differ) — OpenCol keeps that nibble in layer3 for water too
 * when it came from a save; a zero nibble is read as the main ocean. */
static int units_coarse_body_id(const ColonizeWorldMap* map, int x, int y, int sea) {
  if (!sea) {
    return map_continent_id_at(map, x, y);
  }
  const int nib = (int)(map_get_layer3(map, x, y) & 0x0fu);
  return nib == 0 ? 1 : nib;
}

/* FUN_OVL21_L0040__000758 / FUN_OVL20_L0000__000000: 2x2 probe at
 * (4cx+1.., 4cy+1..); returns the body id of the first domain tile (sea
 * tiles must be body 1, the main ocean) or -1; writes the tile. */
static int units_coarse_probe_id(
  const ColonizeWorldMap* map, int cx, int cy, int sea, int* out_x, int* out_y
) {
  for (int r = cx * 4 + 1; r <= cx * 4 + 2; ++r) {
    for (int c = cy * 4 + 1; c <= cy * 4 + 2; ++c) {
      if (!units_coarse_domain_tile(map, r, c, sea)) {
        continue;
      }
      const int id = units_coarse_body_id(map, r, c, sea);
      if (sea && id != 1) {
        continue;
      }
      if (out_x) {
        *out_x = r;
      }
      if (out_y) {
        *out_y = c;
      }
      return id;
    }
  }
  return -1;
}
static int units_coarse_probe(
  const ColonizeWorldMap* map, int cx, int cy, int sea, int* out_x, int* out_y
) {
  return units_coarse_probe_id(map, cx, cy, sea, out_x, out_y) >= 0;
}

/*
 * Populator gate (FUN_67f4_0088 raw 105074-105075, asm OVL21_L0040:8b3-8bb):
 * FUN_2a1f_027e(9, sea, b) under DS:0x1dd4 = 1, then 0 < cost < 8.
 */
static int units_coarse_connected(
  const ColonizeUnitPool* pool, const ColonizeWorldMap* map, int ax, int ay, int bx, int by, int sea
) {
  const int c = units_flood_0906(pool, map, ax, ay, bx, by, 9, sea, true);
  return c > 0 && c < 8;
}

static void units_coarse_build(const ColonizeUnitPool* pool, const ColonizeWorldMap* map) {
  UnitsCoarseGrid* g = &s_units_coarse;
  if (g->map == map && g->width == (int)map->width && g->height == (int)map->height) {
    return;
  }
  /* DOS runs the populator once at map setup, before any goto flood; the
   * port builds lazily mid-game, so its floods must not replace the shared
   * 00f2 grid/key the goto tiers are holding at that moment. */
  const UnitsFloodGrid saved_flood = s_flood;
  const int saved_type_index = s_flood_type_index;
  const bool saved_low_move = s_flood_low_move;
  memset(g, 0, sizeof(*g));
  g->map = map;
  g->width = (int)map->width;
  g->height = (int)map->height;
  for (int sea = 0; sea < 2; ++sea) {
    for (int cx = 0; cx < UNITS_COARSE_ROWS; ++cx) {
      for (int cy = 0; cy < UNITS_COARSE_COLS; ++cy) {
        g->walk[sea][cx][cy] = (uint8_t)units_coarse_probe(map, cx, cy, sea, NULL, NULL);
      }
    }
    for (int cx = 0; cx < UNITS_COARSE_ROWS; ++cx) {
      for (int cy = 0; cy < UNITS_COARSE_COLS; ++cy) {
        if (!g->walk[sea][cx][cy]) {
          continue;
        }
        int ax = 0;
        int ay = 0;
        const int id_a = units_coarse_probe_id(map, cx, cy, sea, &ax, &ay);
        /* asm OVL21_L0040:853-915: directions 0..3 only, the reverse bit
         * ((d+4)&7) is written on the neighbour; both cells must probe to
         * the same body id. */
        for (int d = 0; d < 4; ++d) {
          const int nx = cx + MAP_DIR8_DX[d];
          const int ny = cy + MAP_DIR8_DY[d];
          if (nx < 0 || ny < 0 || nx >= UNITS_COARSE_ROWS || ny >= UNITS_COARSE_COLS ||
              !g->walk[sea][nx][ny]) {
            continue;
          }
          int bx = 0;
          int by = 0;
          if (units_coarse_probe_id(map, nx, ny, sea, &bx, &by) != id_a) {
            continue;
          }
          /* TB-1: DOS reuses the previous direction's flood here (0906 then
           * returns 0 and the link is dropped); fixed under
           * !dos_buggy_behavior() by flooding each link fresh. */
          if (!dos_buggy_behavior()) {
            units_flood_cache_invalidate();
          }
          if (units_coarse_connected(pool, map, ax, ay, bx, by, sea)) {
            g->mask[sea][cx][cy] |= (uint8_t)(1u << d);
            g->mask[sea][nx][ny] |= (uint8_t)(1u << ((d + 4) & 7));
          }
        }
      }
    }
  }
  s_flood = saved_flood;
  s_flood_type_index = saved_type_index;
  s_flood_low_move = saved_low_move;
}

/* FUN_124c_0040 (ai_dos_dist): max(|dx|,|dy|) + min(|dx|,|dy|)/2. */
/* FUN_6662_09ae */
static int units_coarse_snap(
  const ColonizeUnitPool* pool, const ColonizeWorldMap* map, int x, int y, int sea,
  int* out_cx, int* out_cy
) {
  const UnitsCoarseGrid* g = &s_units_coarse;
  const int cx = x >> 2;
  const int cy = y >> 2;
  if (cx < 0 || cy < 0 || cx >= UNITS_COARSE_ROWS || cy >= UNITS_COARSE_COLS) {
    return 0;
  }
  int pick = -1;
  if (g->mask[sea][cx][cy] != 0) {
    /* raw 104236-104239: the own cell also needs the 000000 probe AND the
     * 0906 relay (cap 0x12) from the probed sample to (x,y). port_bugs.md #1042. */
    int px = cx * 4 + 1;
    int py = cy * 4 + 1;
    if (units_coarse_probe(map, cx, cy, sea, &px, &py) &&
        units_flood_0906(pool, map, px, py, x, y, 0x12, sea, false) >= 0) {
      pick = 8; /* stay */
    }
  }
  if (pick < 0) {
    int best = 99;
    for (int d = 0; d < 8; ++d) {
      const int nx = cx + MAP_DIR8_DX[d];
      const int ny = cy + MAP_DIR8_DY[d];
      if (nx < 0 || ny < 0 || nx >= UNITS_COARSE_ROWS || ny >= UNITS_COARSE_COLS ||
          g->mask[sea][nx][ny] == 0) {
        continue;
      }
      const int dist = map_dos_dist(x - (nx * 4 + 1), y - (ny * 4 + 1));
      if (dist >= best) {
        continue;
      }
      /* 0009ae :104254-104256: the 000000 probe must hit, then the 0906
       * relay (flood from the mover's tile to the probed sample) must
       * answer >= 0. */
      int px = nx * 4 + 1;
      int py = ny * 4 + 1;
      if (!units_coarse_probe(map, nx, ny, sea, &px, &py)) {
        continue;
      }
      if (units_flood_0906(pool, map, px, py, x, y, 0x12, sea, false) < 0) {
        continue;
      }
      best = dist;
      pick = d;
    }
  }
  if (pick < 0) {
    return 0;
  }
  *out_cx = pick == 8 ? cx : cx + MAP_DIR8_DX[pick];
  *out_cy = pick == 8 ? cy : cy + MAP_DIR8_DY[pick];
  return 1;
}

/* FUN_OVL20_L0000__0015c1: coarse waypoint toward (gx,gy). Also reports the
 * snapped unit cell (DS:0xa572/0xa574) for 0f74's fallback. */
static int units_coarse_waypoint(
  const ColonizeUnitPool* pool, const ColonizeWorldMap* map, int ux, int uy, int gx, int gy, int sea,
  int* out_x, int* out_y, int* out_ucx, int* out_ucy
) {
  units_coarse_build(pool, map);
  const UnitsCoarseGrid* g = &s_units_coarse;
  int ucx = 0;
  int ucy = 0;
  int gcx = 0;
  int gcy = 0;
  if (!units_coarse_snap(pool, map, ux, uy, sea, &ucx, &ucy)) {
    return 0;
  }
  *out_ucx = ucx;
  *out_ucy = ucy;
  if (!units_coarse_snap(pool, map, gx, gy, sea, &gcx, &gcy)) {
    /* DOS-LITERAL FUN_6662_0b4e raw 104329 (asm 6662:0bcd): the goal snap's
     * result is ignored and 09ae writes 0xa14e / 0xa14c only on success, so
     * the BFS starts on the unit's own cell, pops it at once, finds no
     * neighbour cost and returns 1 with the goal restored (as below). */
    *out_x = gx;
    *out_y = gy;
    return 1;
  }
  uint8_t cost[UNITS_COARSE_ROWS][UNITS_COARSE_COLS];
  memset(cost, 0, sizeof(cost));
  uint8_t qr[256];
  uint8_t qc[256];
  /* DS:0x2d18 / 0x2d16: byte counters that wrap on the 256-entry queue; the
   * walk stops when they meet (raw 104369-104404). */
  uint8_t head = 0;
  uint8_t tail = 0;
  cost[gcx][gcy] = 1;
  qr[tail] = (uint8_t)gcx;
  qc[tail] = (uint8_t)gcy;
  tail++;
  int found = 0;
  for (;;) {
    const int cx = qr[head];
    const int cy = qc[head];
    head++;
    if (cx == ucx && cy == ucy) {
      found = 1;
      break;
    }
    const uint8_t m = g->mask[sea][cx][cy];
    for (int d = 0; d < 8; ++d) {
      if ((m & (1u << d)) == 0) {
        continue;
      }
      const int nx = cx + MAP_DIR8_DX[d];
      const int ny = cy + MAP_DIR8_DY[d];
      if (nx < 0 || ny < 0 || nx >= UNITS_COARSE_ROWS || ny >= UNITS_COARSE_COLS ||
          cost[nx][ny] != 0) {
        continue;
      }
      cost[nx][ny] = (uint8_t)(cost[cx][cy] + 1);
      qr[tail] = (uint8_t)nx;
      qc[tail] = (uint8_t)ny;
      tail++;
    }
    if (tail == head) {
      break;
    }
  }
  if (!found) {
    return 0;
  }
  int best_d = -1;
  int best_cost = 99;
  int best_dist = 0;
  const uint8_t um = g->mask[sea][ucx][ucy];
  for (int d = 0; d < 8; ++d) {
    if ((um & (1u << d)) == 0) {
      continue;
    }
    const int nx = ucx + MAP_DIR8_DX[d];
    const int ny = ucy + MAP_DIR8_DY[d];
    if (nx < 0 || ny < 0 || nx >= UNITS_COARSE_ROWS || ny >= UNITS_COARSE_COLS ||
        cost[nx][ny] == 0) {
      continue;
    }
    const int dist = map_dos_dist(gx - (nx * 4 + 1), gy - (ny * 4 + 1));
    if (cost[nx][ny] < best_cost || (cost[nx][ny] == best_cost && dist < best_dist)) {
      best_cost = cost[nx][ny];
      best_dist = dist;
      best_d = d;
    }
  }
  if (best_d < 0) {
    /* DOS-LITERAL FUN_6662_0b4e raw 104420-104428: `bVar3` stays false when
     * no neighbour cell carries a BFS cost (the unit's cell IS the goal's
     * snapped cell), DS:0xa14e/0xa14c are restored to the goal and the
     * function still returns local_6 = 1, so 0f74 runs the far flood toward
     * the goal on the grid the snap probes just built (America seed-100
     * save 53: the French Merchantman two cells from Quebec takes N on the
     * owner-free probe grid where the port fell to the scored fallback). */
    *out_x = gx;
    *out_y = gy;
    return 1;
  }
  const int wcx = ucx + MAP_DIR8_DX[best_d];
  const int wcy = ucy + MAP_DIR8_DY[best_d];
  int wx = wcx * 4 + 1;
  int wy = wcy * 4 + 1;
  (void)units_coarse_probe(map, wcx, wcy, sea, &wx, &wy);
  *out_x = wx;
  *out_y = wy;
  return 1;
}

static bool units_goto_director(
  const ColonizeWorld* w,
  int unit_id,
  int* out_x,
  int* out_y,
  bool* out_flood
) {
  const ColonizeUnitPool* pool = w->units;
  const ColonizeWorldMap* map = w->map;
  const ColonizeColonyPool* colonies = w->colonies;
  ColonizeDosRng* rng = w->rng;

  const ColonizeUnit* u = units_get_const(pool, unit_id);
  /* Aboard passengers path from their ship's tile (x/y stay synced). */
  if (!u || !u->active || !map || !out_x || !out_y ||
      (!units_is_on_map(u) && u->aboard_ship_id < 0)) {
    return false;
  }
  /* No orders gate: FUN_6662_0f74 reads +0x314d/e only. The 021a Brave
   * march (OVL13 0x1466) paths an orders-0 unit through it. */
  /* FUN_6662_0f74 raw 104542: later coarse-snap 0906 calls can replace it
   * with Soldier/Caravel before the far-tier flood (1548 DOS trace). */
  s_flood_type_index = u->type_index;
  s_flood_low_move = units_type_max_mp(units_type(pool, u->type_index)) < 4;
  const int gx = u->goto_x;
  const int gy = u->goto_y;
  /* raw 104549: FUN_281f_0302 inset test on the goal, so a rim goal is a
   * miss (-1, no FUN_281f_0934 spend) and 0972 clears the order
   * (port_bugs.md #1634). */
  if (!map_coords_inset(map, gx, gy) || gx >= UNITS_GOTO_NONE || gy >= UNITS_GOTO_NONE) {
    return false;
  }
  if (u->x == gx && u->y == gy) {
    return false;
  }

  const int adx = abs(gx - u->x);
  const int ady = abs(gy - u->y);

  /* Adjacent: sign-step (FUN_6662_0086). No afford pre-check here — a
   * partial-MP overspend is decided by units_try_move's own DOS roll, the
   * same as an arrow-key step; the earlier hard afford gate made a one-tile
   * Go To (e.g. onto a lost-city rumour) fail where the arrow key
   * succeeded (port_bugs.md). */
  if (units_chebyshev(u->x, u->y, gx, gy) < 2) {
    /*
     * DOS-LITERAL FUN_6662_0f74 raw 104556-104565 (port_bugs.md #701): when both
     * |dx| and |dy| are below 2 the pathfinder returns
     * thunk_FUN_2a1f_059c -> FUN_6662_0086 (raw 103795-103840) and nothing
     * else. 0086 is a pure sign -> dir8 table lookup: it tests no
     * enterability, consults no terrain and has no fallback tier. The
     * caller (FUN_479b_0972) hands the direction straight to
     * FUN_465b_0000, which is where a refusal is decided. The old
     * units_can_enter/greedy fallback made an adjacent Go To sidestep to a
     * different tile where DOS simply fails the move and keeps the order.
     */
    *out_x = u->x + units_sign_i(gx - u->x);
    *out_y = u->y + units_sign_i(gy - u->y);
    return true;
  }

  /*
   * FUN_6662_0f74 (viceroy_unpacked.c:104535-104660), the tier dispatch:
   *   near (|dx|<7 && |dy|<7): 0015bc flood toward the goal; success returns.
   *   LAB_10e1 (far, or near-flood miss): 0b4e (`0015c1`) coarse waypoint;
   *     when it fails after a near miss the flood is skipped, otherwise
   *     0015bc runs toward DS:0xa14e/0xa14c — the waypoint, or the goal
   *     itself when 0b4e left it alone; on a miss, once more toward the
   *     probed centre of the unit's own coarse cell (DS:0xa572/0xa574).
   *   a far-flood hit is dropped again when an AI_SAIL unit (plan != '9')
   *     already moved this turn (unit+0x3149) and the step is the exact
   *     reverse of its last one (unit+0x314f ^ 4) — for Indian nations (> 3)
   *     the step is still returned; Euro nations fall through.
   *   nation > 3 (Indian): return the result as is (-1 on failure);
   *   Euro nations: the scored 8-neighbour fallback (units_greedy_next_step).
   * Not ported: DOS reads DS:0xa572/0xa574 stale when the unit snap failed
   * — OpenCol skips that flood instead.
   */
  /* TB-55: DOS stops the near tier at 6, which can ping-pong a unit across the
   * 6/7 boundary against the far-tier waypoint flood; the 16x16 grid already
   * covers distance 7, so the fix keeps such a unit on the goal flood. */
  const int near_max = dos_buggy_behavior() ? 6 : 7;
  const bool near_tier = adx <= near_max && ady <= near_max;
  bool near_missed = false;
  if (near_tier) {
    if (out_flood) *out_flood = true;
    /* raw 104578-104580: BX = 0x3e7. */
    if (units_flood_next_step(pool, units_world_col1(w), unit_id, map, colonies, gx, gy, 0x3e7, out_x, out_y)) {
      return true;
    }
    near_missed = true;
  }

  /*
   * DS:0xa14e / DS:0xa14c — the tile the tiers last aimed the flood at. The
   * scored 8-neighbour fallback takes its deltas from THIS pair, not from
   * the goal (FUN_6662_0f74 raw 104623-104627: `uVar10 = *(int *)0xa14c -
   * uVar7; uVar11 = *(int *)0xa14e - uVar6;`), so on a long trip the greedy
   * tier steers to the coarse waypoint. port_bugs.md #698. The near tier writes
   * the goal into the pair (raw 104581-104582), which is the default here.
   */
  int scored_x = gx;
  int scored_y = gy;

  {
    const int sea = units_is_sea(pool, unit_id) ? 1 : 0;
    int wx = 0;
    int wy = 0;
    int ucx = -1;
    int ucy = -1;
    /* UNITS_FAR_BFS=1: diagnostic fallback to the pre-2026-08-27 whole-map BFS tier. */
    static int s_far_bfs = -1;
    if (s_far_bfs < 0) {
      const char* e = getenv("UNITS_FAR_BFS");
      s_far_bfs = (e && e[0] == '1') ? 1 : 0;
    }
    if (s_far_bfs && units_bfs_next_step(pool, unit_id, map, colonies, gx, gy, out_x, out_y)) {
      return true;
    }
    /* TB-64: DOS floods toward the next coarse cell's sample tile, ignoring
     * roads and rivers, so a long Go To veers off them every few tiles. */
    if (!dos_buggy_behavior() && u->nation_id == g_units_combat_human_nation &&
        units_cost_next_step(pool, units_world_col1(w), unit_id, map, colonies, gx, gy, out_x, out_y)) {
      if (out_flood) *out_flood = true;
      return true;
    }
    (void)units_bfs_next_step;
    const int have_wp = units_coarse_waypoint(pool, map, u->x, u->y, gx, gy, sea, &wx, &wy, &ucx, &ucy);
    if (have_wp || !near_missed) {
      if (out_flood) *out_flood = true;
      const int tx = have_wp ? wx : gx;
      const int ty = have_wp ? wy : gy;
      scored_x = tx;
      scored_y = ty;
      /* raw 104595 / 104600: BX = 0x3e6. */
      bool hit = units_flood_next_step(pool, units_world_col1(w), unit_id, map, colonies, tx, ty, 0x3e6, out_x, out_y);
      if (!hit && ucx >= 0) {
        int fx = ucx * 4 + 1;
        int fy = ucy * 4 + 1;
        (void)units_coarse_probe(map, ucx, ucy, sea, &fx, &fy);
        /* raw 104596-104598 overwrites DS:0xa14c/0xa14e with the probed
         * cell centre before the retry flood. port_bugs.md #698. */
        scored_x = fx;
        scored_y = fy;
        if (fx != u->x || fy != u->y) {
          hit = units_flood_next_step(pool, units_world_col1(w), unit_id, map, colonies, fx, fy, 0x3e6, out_x, out_y);
        } else if (u->nation_id >= 0 && u->nation_id <= 3) {
          /* DOS-LITERAL FUN_6662_0f74 raw 104623-104647: the probed centre
           * IS the unit's tile, so the retry flood's pair DS:0xa14c/0xa14e
           * equals the unit position and `uVar11 == 0 && uVar10 == 0`:
           * +0x314c = 0 (the goto bytes stay), then for an AI-controlled
           * hull (DS:0x543f control != 0, type 0xd..0x12) FUN_281f_0920 =
           * FUN_1427_10be picks the tile up and FUN_281f_0948 = FUN_1427_040c
           * moves the hull's whole chain onto +0x314d/e; FUN_281f_0934 =
           * FUN_1427_155e then exhausts the unit (+0x3149 = 065a max) and the
           * pathfinder returns -1. america resync 136: the French Merchantman
           * at (54,46) with goto Port Royal lands on (36,37) in one act. */
          ColonizeUnitPool* mp = w->units;
          ColonizeUnit* mu = units_get(mp, unit_id);
          const ColonizeCol1Save* c1 = units_world_col1(w);
          mu->orders = UNITS_ORDER_NONE;
          if (c1 && c1->player[mu->nation_id].control != 0 && units_is_sea(mp, unit_id) &&
              mu->goto_x >= 0 && mu->goto_y >= 0 && mu->goto_x < UNITS_GOTO_NONE &&
              mu->goto_y < UNITS_GOTO_NONE) {
            const int ox = mu->x;
            const int oy = mu->y;
            (void)units_ship_departure_pickup(mp, map, unit_id, ox, oy);
            units_tile_stack_ship_relink(mp, unit_id, false);
            mu->x = (uint8_t)mu->goto_x;
            mu->y = (uint8_t)mu->goto_y;
            /* 040c relinks the chain only: +0x3147's vis nibble is untouched
             * (the fixture keeps the hull's 11 on (36,37)), so no vis reset. */
            units_occupancy_notify_placed(mp, ox, oy, mu->x, mu->y);
            for (int i = 0; i < mu->cargo_count && i < COLONIZE_UNIT_CARGO_MAX; ++i) {
              ColonizeUnit* pax = units_get(mp, mu->cargo_ids[i]);
              if (pax) {
                pax->x = mu->x;
                pax->y = mu->y;
              }
            }
          }
          mu->moves = 0;
          return false;
        }
      }
      if (hit) {
        /*
         * DOS-LITERAL raw 104605-104620 (port_bugs.md #1040): the hit is dropped
         * only for `+0x3149 != 0 && +0x314c == 0x0b && +0x314b != '9'` and a
         * step that reverses +0x314f; the scored fallback then aims at the
         * real goal (`DS:0xa14e/0xa14c = +0x314d/e`).
         */
        const bool moved_this_turn =
          units_remaining_mp(pool, unit_id) < units_max_mp(pool, unit_id);
        const bool reverses_last =
          units_dir8_index(*out_x - u->x, *out_y - u->y) == units_goto_last_dir_reverse(u);
        const bool reversal =
          moved_this_turn && u->orders == UNITS_ORDER_AI_SAIL && u->col1_ai_plan != '9' && reverses_last;
        /* DB-81: a mover on the edge of its coarse cell can get a waypoint whose
         * flood leads back through the cell it just left, and the two floods
         * then alternate forever. A far-flood step that undoes the last step
         * takes the whole-map BFS step toward the goal instead. */
        if (reverses_last && u->nation_id <= 3 &&
            u->orders != UNITS_ORDER_AI_SAIL &&
            units_bfs_next_step(pool, unit_id, map, colonies, gx, gy, out_x, out_y)) {
          return true;
        }
        if (!reversal || u->nation_id > 3) {
          return true;
        }
        scored_x = gx;
        scored_y = gy;
      }
    }
  }
  if (u->nation_id > 3) {
    return false;
  }
  return units_greedy_next_step(
    pool, unit_id, map, colonies, rng, scored_x, scored_y, gx, gy, out_x, out_y
  );
}

bool units_next_goto_step_w(
  const ColonizeWorld* w,
  int unit_id,
  int* out_x,
  int* out_y
) {
  return units_next_goto_step_with_flood_w(w, unit_id, out_x, out_y, NULL);
}

bool units_next_goto_step_with_flood_w(
  const ColonizeWorld* w, int unit_id, int* out_x, int* out_y, bool* out_flood
) {
  if (out_flood) *out_flood = false;
  const bool ok = units_goto_director(w, unit_id, out_x, out_y, out_flood);
  if (getenv("UNITS_FLOOD_TRACE")) { const ColonizeUnit* tu = units_get_const(w->units, unit_id); fprintf(stderr, "[goto] unit %d (%d,%d) -> goal (%d,%d) step (%d,%d) ok %d\n", unit_id, tu->x, tu->y, tu->goto_x, tu->goto_y, ok ? *out_x : -1, ok ? *out_y : -1, ok); }
  /*
   * DOS-LITERAL FUN_6662_0f74 raw 104758: `+0x314f = local_1c` on every
   * exit, failures (-1 / 8) included and before the move is tried
   * (port_bugs.md #1046).
   */
  ColonizeUnit* u = w ? units_get(w->units, unit_id) : NULL;
  if (u && u->active) { /* no orders gate: the 021a Brave march (orders 0) gets it too */
    u->last_dir = ok ? units_dir8_index(*out_x - u->x, *out_y - u->y) : -1;
  }
  return ok;
}


bool units_advance_goto_one_step_w(
  const ColonizeWorld* w,
  int unit_id
) {
  ColonizeUnitPool* pool = w->units;
  const ColonizeWorldMap* map = w->map;
  const ColonizeColonyPool* colonies = w->colonies;

  ColonizeUnit* u = units_get(pool, unit_id);
  if (!u || !u->active || !map) {
    return false;
  }
  if (!units_orders_follow_goto(u->orders)) {
    return false;
  }
  if (!units_is_on_map(u)) {
    return false;
  }
  const int gx = u->goto_x;
  const int gy = u->goto_y;
  if (gx < 0 || gy < 0 || gx >= UNITS_GOTO_NONE || gy >= UNITS_GOTO_NONE) {
    if (u->orders != UNITS_ORDER_TRADE_ROUTE) {
      units_clear_orders(pool, unit_id);
    }
    return false;
  }
  if (u->x == gx && u->y == gy) {
    /* TRADE_ROUTE: stay ordered at stop so caller can advance to next dest. */
    if (u->orders != UNITS_ORDER_TRADE_ROUTE) {
      units_clear_orders(pool, unit_id);
    }
    return false;
  }
  if (units_remaining_mp(pool, unit_id) <= 0) {
    return false;
  }
  int nx = -1;
  int ny = -1;
  if (!units_next_goto_step_w(w, unit_id, &nx, &ny)) {
    /*
     * DOS-LITERAL FUN_479b_0972 raw 77066-77072 + FUN_6662_0f74 raw
     * 104703/104738 (port_bugs.md #696). A pathfinder miss is terminal in DOS,
     * not a silent no-op: 0f74 itself calls FUN_281f_0934 (spend the whole
     * allotment) on both its failure exits — the "no candidate scored"
     * one (`if (local_1c != 8) goto LAB_6662_1599; FUN_281f_0934(...)`) and
     * the reversal-reroll one — and the caller then clears +0x314c (raw
     * 77118) because the returned direction is outside 0..7. 0972 spares
     * order 0x02 (TRADE_ROUTE) only on a return of 8 (raw 77069-77070), but
     * 0f74 never returns 8: its "no candidate scored" exit rewrites 8 to -1
     * after the 0934 (raw 104746-104748, asm `CMP local_1c,8; JNZ; CALLF
     * 0934; MOV local_1c,0xffff`), and 0086 / 00f2 / the 04d4 reroll yield
     * only 0..7 or -1. So every miss clears the order, trade route included
     * (port_bugs.md #1444). Without this the order stayed on the unit
     * forever and the pacer re-polled it every frame.
     */
    ColonizeUnit* miss = units_get(pool, unit_id);
    if (miss) {
      /* A goal off the FUN_281f_0302 inset exits 0f74 at raw 104549-104550
       * straight to LAB_6662_1599: -1 with no FUN_281f_0934 spend. */
      if (map_coords_inset(map, gx, gy)) {
        units_mp_exhaust(pool, miss);
      }
      units_clear_orders(pool, unit_id);
    }
    return false;
  }
  /*
   * A goto must never turn into an attack by a unit that cannot fight
   * (@UNIT attack 0: Pioneers, Colonists, Wagon Trains, unarmed transports).
   * Stepping onto a foreign unit, or onto a native village -- which
   * units_try_move resolves as an attack even with no unit visible on the tile
   * -- killed AI settlers walking to their colony site, and would do the same
   * to a human unit under goto orders. Stop the order instead.
   */
  {
    const ColonizeUnitType* mt = units_type(pool, u->type_index);
    const int missionary = units_type_is_missionary(mt);
    const int occ = units_id_at(pool, nx, ny);
    const ColonizeUnit* of = occ >= 0 ? units_get_const(pool, occ) : NULL;
    const int village = units_tribe_nation_at(units_world_col1(w), nx, ny);
    const int step_is_dest = (nx == gx && ny == gy);
    /* Smell #105: an EMPTY foreign colony tile is an attack too (DOS 465b
     * sets the attack flag from the settlement owner alone, viceroy
     * 75467-75482) — without this the pacer walked through/onto one and
     * units_try_move captured it silently, skipping every confirm. Treat
     * it exactly like a foreign occupant below. */
    int foreign_colony = 0;
    if (!of && colonies) {
      const int ccid = colonies_id_at(colonies, nx, ny);
      const ColonizeColony* ccol = ccid >= 0 ? colonies_get(colonies, ccid) : NULL;
      foreign_colony = ccol && ccol->active && ccol->nation_id != u->nation_id;
    }
    /*
     * port_bugs.md: a goto must NEVER open combat en route — a scout pathing
     * past a Brave was auto-attacking it. Any foreign occupant (or native
     * village) on an intermediate step tile halts the step instead; only
     * the DESTINATION tile may be attacked, and then only by a unit that
     * can fight (@UNIT attack 0: Pioneers, Colonists, Wagon Trains,
     * unarmed transports stop even at the destination).
     */
    if ((of && of->nation_id != u->nation_id) || foreign_colony ||
        (village >= 4 && u->nation_id >= 0 && u->nation_id <= 3)) {
      if (!step_is_dest) {
        return false;
      }
      /* MOD_GOTO_NATIVE_WAIT (dos_bugs.md DB-77): a human Go To waits next
       * to a native unit on its goal, keeping the order, instead of attacking
       * (DOS FUN_6662_0086 raw 104556-104565 hands the goal to the
       * FUN_465b_0000 attack). Same exit as a unit in the way above. */
      if (units_goto_waits_for_native(units_world_col1(w), u, of, nx, ny)) {
        return false;
      }
      /*
       * A go-to AIMED at an Indian settlement ends here: this raw pacer has
       * no popup channel, and units_try_move alone would resolve the village
       * tile as a silent attack. Clear the order and stop.
       *
       * The HUMAN side no longer sees this: game_loop's activation pacer
       * intercepts the adjacent-to-destination frame and hands the final
       * step to game_try_unit_move, which raises the real FUN_4d56_4528
       * entry flow (woodcut 7 + @ACTIONS menu) — port_bugs.md #418, superseding
       * 293's "stop one tile short". This arm is the AI/headless backstop.
       */
      if (village >= 4) {
        units_clear_orders(pool, unit_id);
        return false;
      }
      if (mt && mt->attack <= 0 && !missionary) {
        return false;
      }
    }
  }
  /* Port-only escort column: halt for the turn (order kept) rather than let
   * any member roll; a column step takes the escorts along. */
  int column[UNITS_TILE_STACK_MAX];
  int column_n = 0;
  switch (units_column_step_check(w, unit_id, nx, ny)) {
    case UNITS_COLUMN_SHORT:
      units_mp_exhaust(pool, u);
      return false;
    case UNITS_COLUMN_OK:
      column_n = units_column_escorts(pool, unit_id, column, UNITS_TILE_STACK_MAX);
      break;
    default:
      break;
  }
  if (!units_try_move_w(w, unit_id, nx, ny)) {
    return false;
  }
  u = units_get(pool, unit_id);
  if (u && column_n > 0 && u->x == nx && u->y == ny) {
    units_column_follow_w(w, column, column_n, nx, ny);
  }
  if (u) {
    /*
     * DOS-LITERAL FUN_479b_0972 raw 77136-77142 (port_bugs.md #697), the arrival
     * tail after a committed step:
     *   if (+0x314c == '\v')  FUN_281f_0934(unit);   // AI_SAIL: MP exhaust
     *   if (+0x314c == '\x02' || +0x314c == '\f') keep the order;
     *   else +0x314c = 0;
     * i.e. AI_MOVE (12) survives arrival exactly like TRADE_ROUTE (2) — its
     * holder is re-aimed by the 20e6/0a60 goal machinery, not by this walk —
     * and an arriving AI ship ends its turn on the spot.
     */
    if (u->x == gx && u->y == gy) {
      /* DOS-LITERAL FUN_479b_0972 raw 77107-77110: every arriving Pioneer,
       * human included, drops +0x3155 / +0x3156 (an invalid raw block
       * already saves as 0 / 0xff). */
      if (u->col1_hold_raw_valid && units_is_pioneer(pool, unit_id)) {
        u->col1_hold_raw[5] = 0;
        u->col1_hold_raw[6] = 0xff;
      }
      if (u->orders == UNITS_ORDER_AI_SAIL) {
        units_mp_exhaust(pool, u);
      }
      if (u->orders != UNITS_ORDER_TRADE_ROUTE && u->orders != UNITS_ORDER_AI_MOVE) {
        units_clear_orders(pool, unit_id);
      }
      units_column_release(pool, unit_id);
    }
  }
  return true;
}


bool units_advance_goto_w(
  const ColonizeWorld* w,
  int unit_id
) {

  bool moved = false;
  while (units_advance_goto_one_step_w(w, unit_id)) {
    moved = true;
  }
  return moved;
}
