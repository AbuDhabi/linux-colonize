/*
 * Sections:
 *  - Harbor embark/disembark & voyage ticking (europe_harbor_push .. europe_notify_immigrant_sound)
 *  - Treasure cashing & price ledger (europe_cash_treasure .. europe_apply_volume_price)
 *  - Market price ticking & immigration pressure (europe_tick_market_prices_w .. europe_tick_immigration_pressure_w)
 *  - AI-nation immigration (DOS FUN_38fd_5e52, control ! 0) (europe_pool_view_from_nation .. europe_nation_immigration_tick_w)
 */

#include "core/europe.h"
#include "core/europe_internal.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/ai_euro.h"
#include "core/ai_popup.h"
#include "core/assets.h"
#include "core/col1_save.h"
#include "core/colony.h"
#include "core/colony_production.h"
#include "core/dos_buggy.h"
#include "core/dos_rng.h"
#include "core/founding_fathers.h"
#include "core/mods.h"
#include "core/popup_msg.h"
#include "core/reports.h"
#include "core/reports_names.h"
#include "platform/diagnostics.h"
#include "core/ss.h"
#include "core/strutil.h"
#include "core/units.h"
#include "platform/platform.h"

/* Forward declarations for this file's own statics (the split moved
   section order; these keep every call site legal). */
static int europe_1d44_term(int amount, int seller_is_human, int difficulty);
static void europe_quote_settle(EuropeCargoQuote* q);
static void europe_pool_view_from_nation(
  EuropePoolView* v, const ColonizeCol1Save* col1, int nation_id
);
static int europe_nation_crosses_delta(const ColonizeWorld* w, int nation_id);

/* ===================== Harbor embark/disembark & voyage ticking (europe_harbor_push .. europe_notify_immigrant_sound) ===================== */
bool europe_harbor_push(
  EuropeScreen* eu,
  int type_index,
  const char* name,
  const int* cargo_types,
  int cargo_count,
  const int* hold_goods_type,
  const int* hold_goods_amount
) {
  return europe_harbor_push_ex(
    eu, type_index, name, cargo_types, NULL, cargo_count, hold_goods_type, hold_goods_amount
  );
}

bool europe_harbor_push_ex(
  EuropeScreen* eu,
  int type_index,
  const char* name,
  const int* cargo_types,
  const int* cargo_professions,
  int cargo_count,
  const int* hold_goods_type,
  const int* hold_goods_amount
) {
  if (!eu) {
    return false;
  }
  if (eu->harbor_ships >= EUROPE_HARBOR_MAX) {
    return false;
  }
  EuropeHarborShip* slot = &eu->harbor[eu->harbor_ships++];
  europe_clear_ship(slot);
  slot->type_index = type_index;
  snprintf(slot->name, sizeof(slot->name), "%s", name ? name : "");
  if (cargo_types && cargo_count > 0) {
    const int n = cargo_count > EUROPE_SHIP_CARGO_MAX ? EUROPE_SHIP_CARGO_MAX : cargo_count;
    for (int i = 0; i < n; ++i) {
      slot->cargo_types[i] = cargo_types[i];
      /* Carry the @JOB through exactly as the Expected mirror
       * (europe_enqueue_expected) does — without it a pushed ship's
       * passengers lost their profession label
       * (reports_naval_passenger_label fell back to the bare unit name). */
      slot->cargo_professions[i] = cargo_professions ? cargo_professions[i] : -1;
    }
    slot->cargo_count = n;
  }
  if (hold_goods_type && hold_goods_amount) {
    for (int i = 0; i < EUROPE_SHIP_CARGO_MAX; ++i) {
      slot->hold_goods_type[i] = hold_goods_type[i];
      slot->hold_goods_amount[i] = hold_goods_amount[i];
    }
  }
  slot->turns_left = 0;
  eu->status[0] = '\0';
  europe_refresh_harbor_selection(eu);
  return true;
}

bool europe_harbor_push_damaged(EuropeScreen* eu, const ColonizeUnit* u, const char* name, bool exit_east) {
  if (!u || !europe_harbor_push_ex(
              eu, u->type_index, name, NULL, NULL, 0, u->hold_goods_type, u->hold_goods_amount
            )) {
    return false;
  }
  EuropeHarborShip* s = &eu->harbor[eu->harbor_ships - 1];
  s->damaged = true;
  s->repair_counter = (int)u->col1_counter16;
  s->origin_plus1 = u->col1_origin < 0x80 ? (int)u->col1_origin + 1 : 0;
  s->royal_gift = (u->col1_flags15 & 0x40u) != 0;
  s->exit_x = u->goto_x;
  s->exit_y = u->goto_y;
  s->exit_east = exit_east;
  /* FUN_5fef_0352 raw 99642-99644: FUN_281f_0844 -> FUN_1427_02ca links the hull at the
   * head of the in-port chain, and FUN_38fd_0666 lists the harbor from the head. Europe
   * is not open during combat and every open resets the selection, so the selection
   * write of move_to_front is never seen. */
  return europe_harbor_move_to_front(eu, eu->harbor_ships - 1);
}

int europe_harbor_repair_tick(EuropeScreen* eu, const ColonizeUnitPool* units, int* out, int max) {
  if (!eu || !units) {
    return 0;
  }
  int n = 0;
  for (int i = 0; i < eu->harbor_ships; ++i) {
    EuropeHarborShip* s = &eu->harbor[i];
    if (!s->damaged) {
      continue;
    }
    /* DOS-LITERAL FUN_3844_00f2 raw 58340-58350: +0x315a += 1 (the second
     * +1 needs a colony tile), done when @UNIT[type].0x5235 <= +0x315a. */
    if (s->repair_counter < 255) {
      s->repair_counter++;
    }
    const ColonizeUnitType* ty = units_type(units, europe_ship_type_index(units, s));
    if (!ty || ty->defense > s->repair_counter) {
      continue;
    }
    s->damaged = false;
    if (out && n < max) {
      out[n] = i;
    }
    n++;
  }
  /* port_bugs.md #1709: FUN_3844_00f2 walks the unit RECORDS from the last down (raw
   * 58326-58330) and the caller raises @REFIT from out[] last first, so hand out[] in
   * ascending record order, not harbor (chain) order. A hull read from a save knows its
   * record (col1_src_plus1); one made this session sorts after them in slot order.
   * ponytail: a hull damaged this session really keeps its map record; slot order
   * stands in until the pool tracks record rank. */
  const int m = out ? (n < max ? n : max) : 0;
  for (int a = 1; a < m; ++a) {
    const int v = out[a];
    const int kv = eu->harbor[v].col1_src_plus1 > 0 ? eu->harbor[v].col1_src_plus1 : INT_MAX;
    int b = a - 1;
    while (b >= 0 && (eu->harbor[out[b]].col1_src_plus1 > 0 ? eu->harbor[out[b]].col1_src_plus1
                                                              : INT_MAX) > kv) {
      out[b + 1] = out[b];
      --b;
    }
    out[b + 1] = v;
  }
  return n;
}

bool europe_enqueue_expected(
  EuropeScreen* eu,
  int type_index,
  const char* name,
  const int* cargo_types,
  const int* cargo_professions,
  int cargo_count,
  const int* hold_goods_type,
  const int* hold_goods_amount,
  int exit_x,
  int exit_y,
  bool exit_east,
  int voyage_turns
) {
  if (!eu) {
    return false;
  }
  if (eu->expected_ships >= EUROPE_HARBOR_MAX) {
    return false;
  }
  EuropeHarborShip* slot = &eu->expected[eu->expected_ships++];
  europe_clear_ship(slot);
  slot->type_index = type_index;
  snprintf(slot->name, sizeof(slot->name), "%s", name ? name : "");
  if (cargo_types && cargo_count > 0) {
    const int n = cargo_count > EUROPE_SHIP_CARGO_MAX ? EUROPE_SHIP_CARGO_MAX : cargo_count;
    for (int i = 0; i < n; ++i) {
      slot->cargo_types[i] = cargo_types[i];
      slot->cargo_professions[i] =
        cargo_professions ? cargo_professions[i] : -1;
    }
    slot->cargo_count = n;
  }
  if (hold_goods_type && hold_goods_amount) {
    for (int i = 0; i < EUROPE_SHIP_CARGO_MAX; ++i) {
      slot->hold_goods_type[i] = hold_goods_type[i];
      slot->hold_goods_amount[i] = hold_goods_amount[i];
    }
  }
  slot->exit_x = exit_x;
  slot->exit_y = exit_y;
  slot->exit_east = exit_east;
  slot->turns_left = europe_clamp_voyage_turns(voyage_turns);
  slot->voyage_turns = slot->turns_left; /* TB-48 fix reads it */
  slot->departed_this_turn = true;
  /* No nation return tile here: only the crossing stamps it (FUN_48d3_007a,
   * game_ship_sail_to_europe); a save import also lands here. */
  eu->status[0] = '\0';
  return true;
}

void europe_board_sentry_dockers(
  EuropeScreen* eu,
  EuropeHarborShip* ship,
  ColonizeUnitPool* units,
  int nation_id,
  int cargo_cap
) {
  if (!eu || !ship || cargo_cap <= 0) {
    return;
  }
  const int goods = europe_goods_slots_used(ship);
  while (ship->cargo_count + goods < cargo_cap) {
    int di = -1;
    for (int i = 0; i < eu->dock_count; ++i) {
      if (eu->dock[i].present && eu->dock[i].sentry) {
        di = i;
        break; /* front of queue first */
      }
    }
    if (di < 0) {
      break;
    }
    int type_tag = 0;
    const bool is_artillery = eu->dock[di].artillery;
    if (is_artillery) {
      type_tag = -2;
    } else if (units) {
      /*
       * The dock entry's name is the expert plural ("Hardy Pioneers"), which
       * matches no @UNIT type, so this used to fall back to Colonists for
       * every specialist and the passenger landed as a plain colonist with no
       * kit. The entry now carries its own DOS type — set when it arrived and
       * moved by the @ARMOPTIONS rows — so a Soldier boards as Soldiers and a
       * Hardy Pioneer as Pioneers. dos_type wins over the name: a row that
       * arrived from the New World is named after its old @UNIT type
       * ("Colonists"), so a criminal blessed on the dock sailed back as a
       * Colonist.
       */
      const int ti = europe_dock_display_type_index(units, &eu->dock[di]);
      type_tag = ti >= 0 ? ti : 0;
    }
    ship->cargo_types[ship->cargo_count] = type_tag;
    ship->cargo_professions[ship->cargo_count] = eu->dock[di].profession;
    /* The record's +0x3159 can be stale after Sell Tools (#1706); the port's
     * kit reads tools as Pioneer gear, so only a Pioneers row carries it. */
    ship->cargo_tools[ship->cargo_count] =
      eu->dock[di].dos_type == EUROPE_DOCK_TYPE_PIONEERS ? eu->dock[di].tools : 0;
    ship->cargo_damaged[ship->cargo_count] = eu->dock[di].damaged;
    ship->cargo_count++;
    /* The dock immigrant's (236,236) mirror unit leaves the pool with it. */
    europe_dock_remove_mirror_unit(eu, units, nation_id, di);
    for (int j = di + 1; j < eu->dock_count; ++j) {
      eu->dock[j - 1] = eu->dock[j];
    }
    eu->dock_count--;
    memset(&eu->dock[eu->dock_count], 0, sizeof(eu->dock[0]));
  }
}

/* Every way onto the 232+n lane links the hull at the chain head: the sail
 * (FUN_48d3_0346 -> 040c -> FUN_1427_0362 -> 02ca), the box drag back
 * (38fd:3228 -> FUN_281f_0948 -> 040c) and a new hull (FUN_281f_095c ->
 * FUN_1427_06b4 -> 02ca). bound[] runs as the bound box draws it
 * (FUN_38fd_127c): the 228+n chain head first, then the 232+n chain head
 * first, and the 03d0 hops keep that order. A hull is on 228+n when it lands
 * on the next tick (the col1_bridge lane rule). The caller has checked for
 * room. */
int europe_bound_far_head(const EuropeScreen* eu) {
  int at = 0;
  while (at < eu->bound_ships && !eu->bound[at].departed_this_turn &&
         eu->bound[at].turns_left <= 1) {
    ++at;
  }
  return at;
}

static EuropeHarborShip* europe_bound_link_head(EuropeScreen* eu) {
  const int at = europe_bound_far_head(eu);
  memmove(
    &eu->bound[at + 1], &eu->bound[at], (size_t)(eu->bound_ships - at) * sizeof(eu->bound[0])
  );
  eu->bound_ships++;
  return &eu->bound[at];
}

bool europe_bound_push(EuropeScreen* eu, int type_index, const char* name, int voyage_turns) {
  if (!eu || eu->bound_ships >= EUROPE_HARBOR_MAX) {
    return false;
  }
  EuropeHarborShip* ship = europe_bound_link_head(eu);
  europe_clear_ship(ship);
  ship->type_index = type_index;
  snprintf(ship->name, sizeof(ship->name), "%s", name ? name : "");
  ship->exit_east = eu->last_exit_valid ? eu->last_exit_east : true;
  if (eu->last_exit_valid) {
    ship->exit_x = eu->last_exit_x;
    ship->exit_y = eu->last_exit_y;
  }
  ship->turns_left = europe_clamp_voyage_turns(voyage_turns);
  ship->voyage_turns = ship->turns_left;
  ship->departed_this_turn = true;
  return true;
}

bool europe_set_sail_from_harbor(
  EuropeScreen* eu,
  int harbor_index,
  int voyage_turns,
  ColonizeUnitPool* units,
  int nation_id
) {
  return europe_set_sail_from_harbor_ex(eu, harbor_index, voyage_turns, units, nation_id, true);
}

bool europe_set_sail_from_harbor_ex(
  EuropeScreen* eu,
  int harbor_index,
  int voyage_turns,
  ColonizeUnitPool* units,
  int nation_id,
  bool board_dockers
) {
  if (!eu || harbor_index < 0 || harbor_index >= eu->harbor_ships) {
    return false;
  }
  if (eu->bound_ships >= EUROPE_HARBOR_MAX) {
    return false;
  }
  /* A hull under repair cannot sail: FUN_38fd_2bfe drops row 2, and the
   * drag (raw 61023) and S/Space/Enter (raw 67692) paths refuse bit7. */
  if (eu->harbor[harbor_index].damaged) {
    return false;
  }
  EuropeHarborShip ship;
  europe_copy_ship(&ship, &eu->harbor[harbor_index]);
  /* FUN_1427_10be raw 8630-8632: on the Europe dock ((nation - x) == 0x14) a
   * Trade Route hull (+0x314c == 2) keeps budget 0. The route leg
   * (FUN_48d3_0346 raw 77741) runs 10be with orders 2; the Sail click
   * (FUN_38fd_2a92 raw 60741-60743) zeroes them first and boards. Riders are
   * sentried dock-tile units in DOS, so with budget 0 they stay behind:
   * 0346's 0948 moves the hull alone (raw 77754-77755). */
  if (board_dockers) {
    /* The manual Sail keeps +0x314c = 0 on confirm (raw 60775-60777
     * `local_e = 0`), so the hull leaves its trade route (#1707). */
    ship.trade_route_plus1 = 0;
    ship.trade_stop = 0;
    europe_board_sentry_dockers(eu, &ship, units, nation_id, europe_ship_cargo_cap(&ship, units));
  } else if (dos_buggy_behavior() || !mods_on(MOD_RIDERS_KEEP_SHIP)) {
    europe_disembark_passengers_to_dock(eu, &ship, units);
  } else {
    /* DB-104 fixed (with the DB-109 toggle): the route leg boards like the
     * manual Sail, keeping the route and the riders already aboard. */
    europe_board_sentry_dockers(eu, &ship, units, nation_id, europe_ship_cargo_cap(&ship, units));
  }
  /*
   * DOS FUN_48d3_0346 sails from the ship's own +0x314d/+0x314e (stamped
   * per ship at landfall by FUN_48d3_007a). The nation tile +0x32/+0x33
   * (last_exit_*) only seeds a ship that never left — one bought in Europe.
   */
  if (ship.exit_x <= 0 && ship.exit_y <= 0) {
    ship.exit_east = eu->last_exit_valid ? eu->last_exit_east : true;
    if (eu->last_exit_valid) {
      ship.exit_x = eu->last_exit_x;
      ship.exit_y = eu->last_exit_y;
    }
  }
  ship.turns_left = europe_clamp_voyage_turns(voyage_turns);
  ship.voyage_turns = ship.turns_left; /* TB-48 fix reads it */
  ship.departed_this_turn = true;
  for (int i = harbor_index + 1; i < eu->harbor_ships; ++i) {
    eu->harbor[i - 1] = eu->harbor[i];
  }
  eu->harbor_ships--;
  europe_clear_ship(&eu->harbor[eu->harbor_ships]);
  if (eu->selected_harbor == harbor_index) {
    eu->selected_harbor = -1;
  } else if (eu->selected_harbor > harbor_index) {
    eu->selected_harbor--;
  }
  europe_refresh_harbor_selection(eu);
  *europe_bound_link_head(eu) = ship;
  eu->status[0] = '\0';
  diag_info(
    "EUROPE %s departs for the colonies: %d turns, exit (%d,%d) %s",
    ship.name, ship.turns_left, ship.exit_x, ship.exit_y,
    ship.exit_east ? "east" : "west"
  );
  return true;
}

/*
 * Drag a ship between the Expected Soon and Bound For boxes. DOS: the Europe
 * screen's box handler 38fd:3228(zone) (not in the Ghidra export, so read from
 * ndisasm of overlay segment 5 at file offset 0x3228; zone 2 = Bound, 3 =
 * Expected from the dispatcher 38fd:4e8e jump table at 0x4f54; drag mode
 * DS:0x9e3a == 9, dragged unit DS:0x9e42) re-links the hull and its passengers
 * onto the other lane tile — Bound = nation - 0x18, the other box nation - 0xc
 * (38fd:32e2..3352, FUN_281f_0948 -> FUN_1427_040c) — and writes nothing else
 * but the hull's orders byte +0x314c = 0 (38fd:326f `mov byte [bx+0x314c],0`). The
 * crossing counter +0x315a, the goto tile +0x314d/e and the position bytes are
 * not touched, so a Caravel 1 turn from the New World is 1 turn from Europe
 * (the lane tick FUN_48d3_03d0 counts down the same way in both directions;
 * tolerated_dos_bugs.md TB-48).
 * No status line: the handler ends with the cursor restore thunk 291f:0dd4 only.
 * Orders 0 cancels a trade-route ship's automation (orders 2), so the route
 * slot goes with it.
 */
bool europe_reverse_transit(EuropeScreen* eu, bool from_expected, int index) {
  if (!eu) {
    return false;
  }
  EuropeHarborShip* src_list = from_expected ? eu->expected : eu->bound;
  EuropeHarborShip* dst_list = from_expected ? eu->bound : eu->expected;
  int* src_count = from_expected ? &eu->expected_ships : &eu->bound_ships;
  int* dst_count = from_expected ? &eu->bound_ships : &eu->expected_ships;
  if (index < 0 || index >= *src_count || *dst_count >= EUROPE_HARBOR_MAX) {
    return false;
  }
  EuropeHarborShip ship = src_list[index];
  for (int i = index + 1; i < *src_count; ++i) {
    src_list[i - 1] = src_list[i];
  }
  (*src_count)--;
  europe_clear_ship(&src_list[*src_count]);
  ship.trade_route_plus1 = 0;
  ship.trade_stop = 0;
  /* TB-48: fixed under !dos_buggy_behavior(): turning back takes the turns
   * already sailed (total - remaining). An unknown total (0: a ship loaded
   * mid-voyage, DOS saves only +0x315a) keeps the DOS counter. */
  if (!dos_buggy_behavior() && ship.voyage_turns >= ship.turns_left) {
    ship.turns_left = ship.voyage_turns - ship.turns_left;
  }
  if (from_expected) {
    *europe_bound_link_head(eu) = ship;
  } else {
    dst_list[(*dst_count)++] = ship; /* expected[] runs tail (oldest) first */
  }
  return true;
}

bool europe_harbor_pop(
  EuropeScreen* eu,
  int* out_type_index,
  char* out_name,
  size_t out_name_size,
  int* out_cargo_types,
  int* out_cargo_count,
  int cargo_max,
  int* out_hold_goods_type,
  int* out_hold_goods_amount,
  int hold_max
) {
  if (!eu || eu->harbor_ships <= 0) {
    return false;
  }
  if (out_type_index) {
    *out_type_index = eu->harbor[0].type_index;
  }
  if (out_name && out_name_size > 0) {
    snprintf(out_name, out_name_size, "%s", eu->harbor[0].name);
  }
  if (out_cargo_count) {
    *out_cargo_count = 0;
  }
  if (out_cargo_types && out_cargo_count && cargo_max > 0) {
    const int n =
      eu->harbor[0].cargo_count > cargo_max ? cargo_max : eu->harbor[0].cargo_count;
    for (int i = 0; i < n; ++i) {
      out_cargo_types[i] = eu->harbor[0].cargo_types[i];
    }
    *out_cargo_count = n;
  }
  if (out_hold_goods_type && out_hold_goods_amount && hold_max > 0) {
    const int n = hold_max > EUROPE_SHIP_CARGO_MAX ? EUROPE_SHIP_CARGO_MAX : hold_max;
    for (int i = 0; i < n; ++i) {
      out_hold_goods_type[i] = eu->harbor[0].hold_goods_type[i];
      out_hold_goods_amount[i] = eu->harbor[0].hold_goods_amount[i];
    }
    for (int i = n; i < hold_max; ++i) {
      out_hold_goods_type[i] = 0;
      out_hold_goods_amount[i] = 0;
    }
  }
  for (int i = 1; i < eu->harbor_ships; ++i) {
    eu->harbor[i - 1] = eu->harbor[i];
  }
  eu->harbor_ships--;
  europe_clear_ship(&eu->harbor[eu->harbor_ships]);
  if (eu->selected_harbor == 0) {
    eu->selected_harbor = -1;
  } else if (eu->selected_harbor > 0) {
    eu->selected_harbor--;
  }
  europe_refresh_harbor_selection(eu);
  return true;
}

bool europe_bound_pop_arrived(
  EuropeScreen* eu,
  int* out_type_index,
  char* out_name,
  size_t out_name_size,
  int* out_cargo_types,
  int* out_cargo_count,
  int cargo_max,
  int* out_hold_goods_type,
  int* out_hold_goods_amount,
  int hold_max,
  int* out_exit_x,
  int* out_exit_y,
  bool* out_exit_east
) {
  if (!eu) {
    return false;
  }
  int idx = -1;
  for (int i = 0; i < eu->bound_ships; ++i) {
    if (eu->bound[i].turns_left <= 0) {
      idx = i;
      break;
    }
  }
  if (idx < 0) {
    return false;
  }
  EuropeHarborShip* ship = &eu->bound[idx];
  if (out_type_index) {
    *out_type_index = ship->type_index;
  }
  if (out_name && out_name_size > 0) {
    snprintf(out_name, out_name_size, "%s", ship->name);
  }
  if (out_cargo_count) {
    *out_cargo_count = 0;
  }
  if (out_cargo_types && out_cargo_count && cargo_max > 0) {
    const int n = ship->cargo_count > cargo_max ? cargo_max : ship->cargo_count;
    for (int i = 0; i < n; ++i) {
      out_cargo_types[i] = ship->cargo_types[i];
    }
    *out_cargo_count = n;
  }
  if (out_hold_goods_type && out_hold_goods_amount && hold_max > 0) {
    const int n = hold_max > EUROPE_SHIP_CARGO_MAX ? EUROPE_SHIP_CARGO_MAX : hold_max;
    for (int i = 0; i < n; ++i) {
      out_hold_goods_type[i] = ship->hold_goods_type[i];
      out_hold_goods_amount[i] = ship->hold_goods_amount[i];
    }
  }
  if (out_exit_x) {
    *out_exit_x = ship->exit_x;
  }
  if (out_exit_y) {
    *out_exit_y = ship->exit_y;
  }
  if (out_exit_east) {
    *out_exit_east = ship->exit_east;
  }
  for (int i = idx + 1; i < eu->bound_ships; ++i) {
    eu->bound[i - 1] = eu->bound[i];
  }
  eu->bound_ships--;
  europe_clear_ship(&eu->bound[eu->bound_ships]);
  return true;
}

/*
 * FUN_38fd_2bfe row 1 -> FUN_281f_089e(ship), then DS:0x9e20 = DS:0x9e1c = 0:
 * the ship goes to the head of the harbor list (the others keep their order)
 * and becomes the selected one.
 */
bool europe_harbor_move_to_front(EuropeScreen* eu, int harbor_index) {
  if (!eu || harbor_index < 0 || harbor_index >= eu->harbor_ships) {
    return false;
  }
  const EuropeHarborShip ship = eu->harbor[harbor_index];
  for (int i = harbor_index; i > 0; --i) {
    eu->harbor[i] = eu->harbor[i - 1];
  }
  eu->harbor[0] = ship;
  eu->selected_harbor = 0;
  return true;
}

void europe_refresh_harbor_selection(EuropeScreen* eu) {
  if (!eu) {
    return;
  }
  if (eu->harbor_ships <= 0) {
    eu->selected_harbor = -1;
    return;
  }
  if (eu->selected_harbor >= 0 && eu->selected_harbor < eu->harbor_ships) {
    return;
  }
  eu->selected_harbor = 0;
}

void europe_reset_harbor_selection(EuropeScreen* eu) {
  if (eu) {
    eu->selected_harbor = eu->harbor_ships > 0 ? 0 : -1;
  }
}

void europe_tick_voyages(EuropeScreen* eu, const ColonizeUnitPool* units) {
  if (!eu) {
    return;
  }
  eu->open_on_dock = false;
  eu->docked_with_goods = false;
  /*
   * A ship that entered its lane during the turn just ending spends this
   * tick at sea without the counter moving — see EuropeHarborShip's
   * departed_this_turn. Without it an ordinary 1-turn crossing docked on
   * the very next turn, where DOS needs two End Turns (port_bugs.md).
   */
  for (int i = 0; i < eu->expected_ships; ++i) {
    if (eu->expected[i].departed_this_turn) {
      eu->expected[i].departed_this_turn = false;
    } else if (eu->expected[i].turns_left > 0) {
      eu->expected[i].turns_left--;
    }
  }
  for (int i = 0; i < eu->bound_ships; ++i) {
    if (eu->bound[i].departed_this_turn) {
      eu->bound[i].departed_this_turn = false;
    } else if (eu->bound[i].turns_left > 0) {
      eu->bound[i].turns_left--;
    }
  }
  /*
   * Move due Expected ships into harbor; passengers go to dock front.
   * DOS lane-chain order: FUN_48d3_007a puts a departing hull at the HEAD of
   * lane 244+n (FUN_1427_0362 -> FUN_1427_02ca front-inserts), and each
   * FUN_48d3_03d0 hop walks its lane head->tail and appends every counter-0
   * hull to the destination's TAIL (FUN_281f_08c6 -> FUN_1427_03a0). So the
   * hulls in 240+n, and then on the 236+n dock, run newest departure first:
   * the reverse of expected[], which europe_enqueue_expected appends in
   * departure order.
   */
  for (int i = eu->expected_ships - 1; i >= 0; --i) {
    if (eu->expected[i].turns_left > 0) {
      continue;
    }
    if (eu->harbor_ships >= EUROPE_HARBOR_MAX) {
      break;
    }
    EuropeHarborShip ship = eu->expected[i];
    for (int j = i + 1; j < eu->expected_ships; ++j) {
      eu->expected[j - 1] = eu->expected[j];
    }
    eu->expected_ships--;
    europe_clear_ship(&eu->expected[eu->expected_ships]);
    ship.turns_left = 0;
    /*
     * FUN_48d3_06ba raw 77968-77976 (asm 48d3:06e6-0733): the scan of the
     * arrival lane keeps the FIRST hull whose orders +0x314c != 2 (not on a
     * trade route) as DS:0x14e. Only that hull arms the auto-open, and woodcut 9
     * fires only if it has goods holds occupied (+0x3150).
     */
    if (!eu->open_on_dock && ship.trade_route_plus1 <= 0) {
      eu->open_on_dock = true;
      /* 255 is the empty-hold sentinel, not a full hold — the same guard every
       * other hold consumer carries (europe_goods_slots_used, europe_sell_hold
       * / _partial, europe_dos_0f60_pick, europe_buy_cargo, reports.c's cargo
       * rows). units_despawn_ship_with_cargo copies the raw hold bytes in, so
       * without it a sentinel hold fired the once-per-game "Cargo from the New
       * World" woodcut (turn.c → WOODCUT_CARGO_FROM_THE_NEW_WORLD). */
      for (int g = 0; g < EUROPE_SHIP_CARGO_MAX; ++g) {
        if (ship.hold_goods_amount[g] > 0 && ship.hold_goods_amount[g] < 255) {
          eu->docked_with_goods = true;
          break;
        }
      }
    }
    /* Slots hold the passengers in DOS chain tail-to-head order (the map's cargo_ids and
     * the lane import both read the chain from the hull outward, J-prev first), and 03d0
     * walks the lane head->tail appending each to the dock's tail: so the passenger
     * nearest the hull docks first, the last slot first. DOSBox 2026-11-10: a Caravel
     * sailed with chain [hull, Colonist, Dragoon] (cargo_ids Dragoon, Colonist) kept that
     * chain on 247/243/239 and docked the Colonist ahead of the Dragoon (port_bugs.md #1679). */
    for (int a = 0, b = ship.cargo_count - 1; a < b; ++a, --b) {
      int t;
      t = ship.cargo_types[a], ship.cargo_types[a] = ship.cargo_types[b], ship.cargo_types[b] = t;
      t = ship.cargo_professions[a], ship.cargo_professions[a] = ship.cargo_professions[b],
      ship.cargo_professions[b] = t;
      t = ship.cargo_treasure_gold[a], ship.cargo_treasure_gold[a] = ship.cargo_treasure_gold[b],
      ship.cargo_treasure_gold[b] = t;
      t = ship.cargo_tools[a], ship.cargo_tools[a] = ship.cargo_tools[b], ship.cargo_tools[b] = t;
      const bool d = ship.cargo_damaged[a];
      ship.cargo_damaged[a] = ship.cargo_damaged[b];
      ship.cargo_damaged[b] = d;
    }
    europe_disembark_passengers_to_dock(eu, &ship, units);
    eu->harbor[eu->harbor_ships++] = ship;
    europe_refresh_harbor_selection(eu);
    /* port_bugs.md #750: DOS composes the arrival line through the DS:0x2d54 status
     * API and GAME.TXT has no docked-ship tag, so there is nothing to show. */
    eu->status[0] = '\0';
  }
}

void europe_set_sound_hook(void (*play_fn)(int id)) {
  g_europe_sound_play = play_fn;
}
void europe_set_bgm_hook(void (*set_bgm_fn)(int pool)) {
  g_europe_set_bgm = set_bgm_fn;
}
void europe_notify_immigrant_sound(EuropeScreen* eu) {
  (void)eu;
  if (g_europe_set_bgm) {
    g_europe_set_bgm(2); /* 281f_0498(2) + 04ac(2) gated on DS:0xa2 (game_loop.c hook) */
  }
}

/* ===================== Treasure cashing & price ledger (europe_cash_treasure .. europe_apply_volume_price) ===================== */
int europe_cash_treasure(EuropeScreen* eu, int treasure_value) {
  if (!eu || treasure_value <= 0) {
    return 0;
  }
  int tax = eu->tax_percent;
  /*
   * FUN_48d3_06ba: Crown cut = min(tax_rate, 50). GAME.TXT @LOOTCASH still
   * describes tax-rate share; DOS clamps the treasure path at 50%.
   */
  if (tax > 50) {
    tax = 50;
  }
  const int credited = (treasure_value * (100 - tax)) / 100;
  /*
   * FUN_48d3_06ba raw 78005-78018, all three against the current player's
   * record (DS:0x5394): gold (+0x2a) += net, +0x26 += the SAME net (the
   * write-only cumulative counter, int32 LE), royal_money (+0x22) += fee.
   * port_bugs.md #740 / #741.
   */
  const int purse_nation = europe_purse_nation(eu);
  struct ColonizeCol1Save* col1 = g_europe_live_save;
  europe_purse_move(eu, col1, purse_nation, credited);
  europe_credit_sale_tax(col1, purse_nation, treasure_value, credited);
  /* GAME.TXT @LOOTCASH, composed live via eu->messages (europe_set_messages). */
  /* %STRING0 = FUN_281f_09a4(unit owner) raw 78005: the @NATIONALITY
   * adjective ("Rebel" under the WoI), not the country name. */
  const char* nation = reports_nation_adjective_woi(col1, purse_nation);
  const char* port = eu->port_city[0] ? eu->port_city : "";
  eu->status[0] = '\0';
  if (eu->messages) {
    PopupMsgTokens tok = {0};
    tok.string0 = nation;
    tok.string1 = port;
    tok.has_number0 = true;
    tok.number0 = treasure_value;
    tok.has_number1 = true;
    tok.number1 = tax;
    tok.has_number2 = true;
    tok.number2 = credited;
    popup_msg_fill(eu->messages, "LOOTCASH", &tok, "", eu->status, sizeof(eu->status));
    popup_msg_strip_markup(eu->status);
    /*
     * FUN_48d3_06ba raw 78020: FUN_281f_0652(0x148e, 2) — @LOOTCASH is a
     * MODAL here, not just a status line (the status line is the port's own
     * chrome and stays). port_bugs.md #742.
     */
    if (g_europe_popups) {
      char body[AI_POPUP_BODY_LEN];
      popup_msg_fill(eu->messages, "LOOTCASH", &tok, "", body, sizeof(body));
      ai_popup_enqueue_ok(g_europe_popups, AI_POPUP_TAG_INFO, NULL, body);
    }
  }
  diag_info(
    "EUROPE treasure cashed %d$: crown %d%% share, credited %d$ (gold=%d)",
    treasure_value, tax, credited, eu->gold
  );
  if (g_europe_sound_play) {
    g_europe_sound_play(0x24); /* FUN_48d3_06ba 48d3:0b8f: Fiddler's Dance queued on the cash-in */
  }
  return credited;
}

int europe_sell_price(const EuropeScreen* eu, int cargo_type) {
  /* FUN_38fd_0040: max(euro_price − 1, 0). */
  if (!eu || cargo_type < 0 || cargo_type >= eu->cargo_count) {
    return 0;
  }
  const int p = eu->cargo[cargo_type].bid - 1;
  return p < 0 ? 0 : p;
}

int europe_buy_price(const EuropeScreen* eu, int cargo_type) {
  /* FUN_38fd_0016: max(euro_price + burden, 0) — cached as `ask`. */
  if (!eu || cargo_type < 0 || cargo_type >= eu->cargo_count) {
    return 0;
  }
  return eu->cargo[cargo_type].ask < 0 ? 0 : eu->cargo[cargo_type].ask;
}

/* FUN_38fd_0040 / 0016 read the BOUND record (DS:0x84fc) — the acting
 * nation's own track. The screen holds the human's; any other nation reads
 * its col1 byte. port_bugs.md #1049. */
int europe_nation_sell_price(
  const EuropeScreen* eu, const struct ColonizeCol1Save* col1, int nation, int cargo_type
) {
  if (eu && (!col1 || nation == (int)eu->bound_nation)) {
    return europe_sell_price(eu, cargo_type);
  }
  if (!col1 || nation < 0 || nation >= (int)COLONIZE_COL1_NATION_COUNT || cargo_type < 0 ||
      cargo_type >= (int)COLONIZE_COL1_CARGO_TYPES) {
    return 0;
  }
  /* 0040: MOV AL,[BX+SI+0x4c]; CBW — the price byte is signed (port_bugs.md #1587). */
  const int p = (int)(int8_t)col1->nation[nation].trade.euro_price[cargo_type] - 1;
  return p < 0 ? 0 : p;
}

int europe_nation_buy_price(
  const EuropeScreen* eu, const struct ColonizeCol1Save* col1, int nation, int cargo_type
) {
  if (eu && (!col1 || nation == (int)eu->bound_nation)) {
    return europe_buy_price(eu, cargo_type);
  }
  if (!col1 || nation < 0 || nation >= (int)COLONIZE_COL1_NATION_COUNT || cargo_type < 0 ||
      cargo_type >= (int)COLONIZE_COL1_CARGO_TYPES) {
    return 0;
  }
  /* The @CARGO burden column is one global table; the screen carries it. */
  const int burden = (eu && cargo_type < eu->cargo_count) ? eu->cargo[cargo_type].burden
                                                          : europe_cargo_burden(cargo_type);
  /* 0016: both bytes CBW-extended (signed char), port_bugs.md #1587. */
  const int p = (int)(int8_t)col1->nation[nation].trade.euro_price[cargo_type] + burden;
  return p < 0 ? 0 : p;
}

bool europe_tax_signed(void) {
  return dos_buggy_behavior() || !mods_on(MOD_TAX_UNSIGNED);
}

int europe_tax_byte(uint8_t tax_rate) {
  return europe_tax_signed() ? (int)(int8_t)tax_rate : (int)tax_rate;
}

int europe_net_after_tax(int gross, int tax_percent) {
  if (gross <= 0) {
    return 0;
  }
  /* DOS has no clamp: a negative tax pays more than the gross (DB-78). */
  if (!europe_tax_signed()) {
    if (tax_percent < 0) {
      tax_percent = 0;
    }
    if (tax_percent > 100) {
      tax_percent = 100;
    }
  }
  /* FUN_364b_0688: tax = (tax·gross)/100 (32-bit), net = gross − tax. */
  const long taxed = ((long)tax_percent * (long)gross) / 100L;
  return gross - (int)taxed;
}

static int europe_1d44_term(int amount, int seller_is_human, int difficulty) {
  /* FUN_38fd_1d44 (viceroy_unpacked.c 60186-60201):
   *   k = (0x9e12 < 4 && 0x543f[0x9e12*0x34] == 0) ? DS:0x53a6 − 2 : −2
   * i.e. the BOUND nation (the one whose record 0x84fc the ledger credits =
   * the trading nation) being human-controlled picks the difficulty arm; an
   * AI (or a crown/indian slot ≥ 4) always gets −2. Then
   * (k · 16 · amount) / 100, C division (truncates toward zero — the AI
   * −384/100 → −3 case is what the dutch2 pair needs). The IMUL product is
   * cut to 16 bits: `IMUL word; MOV CX,0x64; CWD; IDIV CX` drops DX
   * (port_bugs.md #1587). */
  const int k = seller_is_human ? (difficulty - 2) : -2;
  return (int)(int16_t)((int16_t)(k * 16) * amount) / 100;
}

/* Clamp bid into @CARGO [low, high] (only when both were loaded), floor at 0,
 * re-derive ask = bid + burden. Shared by the player-move and EOT tickers. */
static void europe_quote_settle(EuropeCargoQuote* q) {
  if (q->high > q->low) {
    if (q->bid < q->low) {
      q->bid = q->low;
    }
    if (q->bid > q->high) {
      q->bid = q->high;
    }
  }
  if (q->bid < 0) {
    q->bid = 0;
  }
  q->ask = q->bid + q->burden;
}

/* FUN_38fd_0058(0, cargo) over the screen's own track — the single-cargo
 * step 1dfa/1d80 run after a trade. Defined with the market tick below. */
static void europe_market_tick_single_cargo(
  EuropeScreen* eu, struct ColonizeCol1Save* col1, int nation, int cargo
);
/* Pressure word add. DOS adds in 16 bits (1d80/1dfa and 0058), so a long glut
 * wraps to a shortage and the price climbs back (DB-115); the fix toggle
 * saturates at the int16 edges instead. */
static int16_t europe_nr_add(int16_t nr, int delta) {
  const int v = (int)nr + delta;
  if (dos_buggy_behavior() || !mods_on(MOD_PRESSURE_SATURATES)) {
    return (int16_t)v;
  }
  return (int16_t)(v < INT16_MIN ? INT16_MIN : v > INT16_MAX ? INT16_MAX : v);
}

/* Write the screen's track through to its nation's col1 row. */
static void europe_screen_track_to_col1(const EuropeScreen* eu, struct ColonizeCol1Save* col1);

void europe_apply_trade_volume(
  EuropeScreen* eu,
  struct ColonizeCol1Save* col1,
  int seller_nation,
  int human_nation,
  int cargo_type,
  int amount,
  int is_buy,
  int immediate_threshold
) {
  if (!eu || amount <= 0 || cargo_type < 0 || cargo_type >= eu->cargo_count ||
      cargo_type >= EUROPE_CARGO_MAX) {
    return;
  }
  EuropeCargoQuote* q = &eu->cargo[cargo_type];
  int difficulty = eu->difficulty;
  if (col1) {
    difficulty = (int)col1->head.difficulty;
  }
  /* 1d44's `0x9e12 < 4` guard: a crown/indian slot (or an unknown seller)
   * never takes the human arm. The arm itself is the seller's control byte,
   * so a hot-seat human trades on it even when the callers' human_nation is
   * head.human_player (DS:0x5398, the fixed power). */
  const int seller_is_human = col1_nation_is_human(col1, seller_nation, human_nation);
  /* MOD_AI_IMPROVEMENTS #1899 (not DOS): an improved AI takes the human arm at
   * the mirrored level 4 - difficulty, so a Viceroy AI moves prices like a
   * Discoverer human and a Discoverer AI like a Viceroy one. */
  const bool mirrored = col1 && !seller_is_human &&
                        ai_euro_improved_nation(col1, human_nation, seller_nation);
  /* 1d80/1dfa: `SHL DX,CL` by the volatility byte (CL & 0x1f on a 286+; a
   * count of 16+ leaves 0) then `ADD` — all 16-bit, wrapping. The record
   * writes below are plain `SUB`/`ADD word ptr [BX+0x8864]` (asm 97731 /
   * 97789) and the Dutch damping `SHL AX,1; CWD; IDIV 3` doubles in 16 bits
   * too, so nothing saturates (port_bugs.md #1587) unless the DB-115 fix is
   * on (europe_nr_add). */
  const int raw_term = (int16_t)((uint32_t)amount << ((unsigned)q->volatility & 0x1fu)) +
                       europe_1d44_term(amount, seller_is_human || mirrored,
                                        mirrored ? 4 - difficulty : difficulty);
  const int16_t term16 = (int16_t)raw_term;
  const int16_t dutch16 = (int16_t)((int16_t)(term16 * 2) / 3);
  /* DOS walks all four records (port_bugs.md #1047): the screen's own track lives
   * in eu->trade_nr, the other three in col1->nation[n].trade.nr. The Dutch
   * record (slot 3) takes (term·2)/3 regardless of who sold — SELL side
   * only: FUN_38fd_1dfa's `if (local_a == 3) iVar5 = (iVar3*2)/3` (viceroy
   * 60263-60268) has no counterpart in the buy routine FUN_38fd_1d80, which
   * subtracts the undamped term from all four records (viceroy 60216-60221). */
  const int track = (int)eu->bound_nation;
  if (col1 && (unsigned)cargo_type < COLONIZE_COL1_CARGO_TYPES) {
    for (int n = 0; n < (int)COLONIZE_COL1_NATION_COUNT; ++n) {
      if (n == track) {
        continue;
      }
      const int tn = (!is_buy && n == 3) ? dutch16 : term16;
      col1->nation[n].trade.nr[cargo_type] =
        europe_nr_add(col1->nation[n].trade.nr[cargo_type], is_buy ? -tn : tn);
    }
  }
  const int term = (!is_buy && track == 3) ? dutch16 : term16;
  const int16_t nr = europe_nr_add(eu->trade_nr[cargo_type], is_buy ? -term : term);
  if (col1 && seller_nation >= 0 && seller_nation < (int)COLONIZE_COL1_NATION_COUNT &&
      (unsigned)cargo_type < COLONIZE_COL1_CARGO_TYPES) {
    ColonizeCol1NationTrade* t = &col1->nation[seller_nation].trade;
    const int32_t signed_amt = is_buy ? -(int32_t)amount : (int32_t)amount;
    t->tons[cargo_type] += signed_amt;
    t->tons2[cargo_type] += signed_amt;
    if (is_buy) {
      /* 1d80: gold[cargo] −= buy_price·amount. */
      /* `IMUL word; CWD`: the product is 16-bit, sign-extended (#1587). */
      t->gold[cargo_type] -=
        (int32_t)(int16_t)(europe_nation_buy_price(eu, col1, seller_nation, cargo_type) * amount);
    } else {
      /* 1dfa: gold[cargo] += (sell_price·amount·(100−tax))/100 — note the
       * ledger rounds the other way from the treasury credit (54 lumber @1,
       * 35% → ledger +35, treasury +36). */
      int tax = europe_tax_byte(col1->nation[seller_nation].tax_rate);
      /* Same 0..100 clamp as europe_net_after_tax under the fix toggle. */
      if (!europe_tax_signed() && tax > 100) {
        tax = 100;
      }
      /* `IMUL word; MOV CX,AX ... MOV AX,CX; CWD`: 16-bit product (#1587). */
      const long gross =
        (long)(int16_t)(europe_nation_sell_price(eu, col1, seller_nation, cargo_type) * amount);
      t->gold[cargo_type] += (int32_t)((gross * (long)(100 - tax)) / 100L);
    }
  }
  eu->trade_nr[cargo_type] = (int16_t)nr;
  if (!immediate_threshold) {
    europe_screen_track_to_col1(eu, col1);
    return;
  }
  /*
   * The 1dfa/1d80 tail: the pressure word takes the volume term above and
   * then the whole of FUN_38fd_0058(0, cargo) runs — phase 1 (the ledger, and
   * the DS:0x53ea pool decay when the bound record is nation 0), the phase
   * 2/3 nudge for this cargo, and phase 4's threshold step with the attrition
   * added and taken back out again (raw 58989-58992). port_bugs.md #1017; the
   * @PRICEUP/@PRICEDOWN crumb for a player-move price change (port_bugs.md #225)
   * is queued inside phase 4 like the EOT tick's.
   */
  europe_market_tick_single_cargo(eu, col1, (int)eu->bound_nation, cargo_type);
}

void europe_apply_volume_price(EuropeScreen* eu, int cargo_type, int amount, int is_buy) {
  /* Harbor buy/sell with no col1 at hand: DOS keys both the 1d44 human test
   * and the 1dfa Dutch damping off the BOUND nation (DS:0x9e12), which every
   * port caller of europe_set_nation sets to the human — so pass it as both
   * seller and human instead of the old (−1, −1) pair, which read as "human
   * seller" by accident and could never trigger the Dutch arm (smell audit
   * #57/#58). Difficulty falls back to eu->difficulty (the 0x53a6 mirror).
   * Then FUN_38fd_0058(0, cargo). Callers holding a col1 should use
   * europe_apply_trade_volume directly. */
  const int bound = eu ? (int)eu->bound_nation : 0;
  europe_apply_trade_volume(eu, NULL, bound, bound, cargo_type, amount, is_buy, 1);
}

/* ===================== Market price ticking & immigration pressure (europe_tick_market_prices_w .. europe_tick_immigration_pressure_w) ===================== */
/*
 * DOS FUN_38fd_0058 (viceroy_unpacked.c 58741-59006) — the whole market
 * engine, run against whatever nation record DS:0x84fc is bound to
 * (DS:0x9e12 = that nation's index). Its two parameters:
 *   param_1 — 0 = the full tick (phases 1-4, the one 5e52 runs every EOT and
 *             the one 1dfa/1d80 run after a single trade); non-0 = the
 *             FUN_38fd_6024 campaign-seed tail, which runs phase 1 and then
 *             only phase 2's clamp arm (port_bugs.md #1016).
 *   param_2 — <0 = every cargo; otherwise the one cargo a single trade moved
 *             (phase 1 still walks all 16, including the pool decay).
 * DOS keeps FOUR independent price tracks — bid at record +0x4c, pressure
 * word at +0x5c — and 5e52 ticks each nation's own (port_bugs.md #1011/#1012).
 * This file therefore runs the phases over a `bid`/`nr` pair the caller
 * points at either the human's EuropeScreen or a nation's col1 record; the
 * @CARGO columns (low/high/rise/fall/attrition) are a global table and come
 * from the screen either way.
 */
typedef struct EuropeMarketTick {
  EuropeScreen* eu; /* @CARGO table + (when `events`) the popup crumb sink */
  struct ColonizeCol1Save* col1;
  int nation; /* DS:0x9e12 — the bound record */
  int mode; /* param_1 */
  int only_cargo; /* param_2 */
  uint32_t turn; /* DS:0x538e */
  int difficulty; /* DS:0x53a6 */
  bool ai_bound; /* bound nation is AI- or Crown-controlled */
  bool events; /* queue @PRICEUP/@PRICEDOWN crumbs for this track */
  int* bid; /* EUROPE_CARGO_MAX slots, in/out */
  int16_t* nr; /* EUROPE_CARGO_MAX slots, in/out */
} EuropeMarketTick;

static void europe_market_nr_add(const EuropeMarketTick* t, int cargo, int delta) {
  t->nr[cargo] = europe_nr_add(t->nr[cargo], delta); /* 0058: `ADD word` (DB-115) */
}

/*
 * Phase 1 (raw 58789-58820) — ledger[c] = market_demand_pool[c] (signed) plus
 * every nation's tons2[c], negative entries read as 0. Then, in the bound
 * nation 0 pass of a full tick only, the stored pool sheds ledger>>7. The
 * ledger handed to phases 2-3 is the PRE-decay sum: DOS subtracts from
 * DS:0x53ea and leaves its stack copy alone.
 */
static void europe_market_phase1(const EuropeMarketTick* t, long ledger[16]) {
  struct ColonizeCol1Save* col1 = t->col1;
  for (int c = 0; c < 16; ++c) {
    long demand_ledger_sum = 0;
    if (col1) {
      demand_ledger_sum = (long)(int16_t)col1->head.market_demand_pool[c];
      for (int n = 0; n < (int)COLONIZE_COL1_NATION_COUNT; ++n) {
        const int32_t v = col1->nation[n].trade.tons2[c];
        if (v > 0) {
          demand_ledger_sum += (long)v;
        }
      }
      if (t->mode == 0 && t->nation == 0) {
        const long decayed = (long)(int16_t)col1->head.market_demand_pool[c] - (demand_ledger_sum >> 7);
        col1->head.market_demand_pool[c] = (uint16_t)(int16_t)decayed;
      }
    }
    ledger[c] = demand_ledger_sum;
  }
}

/*
 * sign(bid − ratio). DOS bug not reproduced (docs/dos_bugs.md DB-39): DOS
 * truncates the FUN_1d1d_0ec6 quotient to a 16-bit int and subtracts it from
 * the signed bid byte in 16 bits (raw ~58845 `local_6 - (int)lVar15`, ~58899
 * `local_52`), so a ratio past 32767 flips the sign. The port compares in 32
 * bits or more. port_bugs.md #1051.
 */
static int europe_market_bid_sign(int bid, long ratio) {
  const long d = (long)(int8_t)bid - ratio;
  return (d > 0) - (d < 0);
}

/*
 * Phase 2 (raw 58828-58874) — cargos 9..12 off their own ledger share.
 * ratio = (Σledger[9..12] · 3) / ledger[c]; a full tick nudges the pressure
 * word by sign(bid − ratio)·((rise+fall)/2)·100, the 6024 tail writes the
 * ratio straight into the bid, clamped into [low, high].
 */
static void europe_market_phase2(const EuropeMarketTick* t, const long ledger[16]) {
  long sum = ledger[9] + ledger[10] + ledger[11] + ledger[12];
  if (sum <= 0) {
    sum = 1;
  }
  for (int c = 9; c <= 12; ++c) {
    if (c >= t->eu->cargo_count || c >= EUROPE_CARGO_MAX) {
      break;
    }
    if (t->only_cargo >= 0 && c != t->only_cargo) {
      continue;
    }
    long demand_ledger = ledger[c];
    if (demand_ledger <= 0) {
      demand_ledger = 1;
    }
    const long ratio = (sum * 3) / demand_ledger;
    const EuropeCargoQuote* q = &t->eu->cargo[c];
    if (t->mode == 0) {
      const int sign = europe_market_bid_sign(t->bid[c], ratio);
      europe_market_nr_add(t, c, sign * ((q->rise + q->fall) / 2) * 100);
    } else {
      long v = ratio;
      if (v < (long)q->low) {
        v = q->low;
      }
      if (v > (long)q->high) {
        v = q->high;
      }
      t->bid[c] = (int)v;
    }
  }
}

/*
 * Phase 3 (raw 58876-58925, full tick only) — cargos 1..4. The denominator
 * pool is ledger[4]/2 + ledger[1] + ledger[2] + ledger[3] (the loop's own
 * four cargos, with cargo 4 halved exactly as its in-loop L is — DOS reads
 * the stack ledger slots of cargo 4, not cargo 0; port_bugs.md #1022), and the
 * nudge is ((rise+fall)/2)·sign with no ×100. Cargo 4 also takes the two
 * year biases (+1 before 1700, +1 again before 1600).
 */
static void europe_market_phase3(const EuropeMarketTick* t, const long ledger[16]) {
  long sum = (ledger[4] >> 1) + ledger[1] + ledger[2] + ledger[3];
  if (sum <= 0) {
    sum = 1;
  }
  const int year = t->col1 ? (int)t->col1->head.year : 0;
  for (int c = 1; c <= 4; ++c) {
    if (c >= t->eu->cargo_count || c >= EUROPE_CARGO_MAX) {
      break;
    }
    if (t->only_cargo >= 0 && c != t->only_cargo) {
      continue;
    }
    long L = ledger[c];
    if (c == 4) {
      L >>= 1;
    }
    if (L <= 0) {
      L = 1;
    }
    long ratio = (sum * 3) / L;
    if (c == 4) {
      if (year < 0x6a4) {
        ratio += 1; /* < 1700 */
      }
      if (year < 0x640) {
        ratio += 1; /* < 1600 */
      }
    }
    const EuropeCargoQuote* q = &t->eu->cargo[c];
    const int sign = europe_market_bid_sign(t->bid[c], ratio);
    europe_market_nr_add(t, c, ((q->rise + q->fall) / 2) * sign);
  }
}

/*
 * Phase 4 (raw 58926-59002, full tick only) — attrition, then the ±1 bid step
 * at the ±rise·100 / fall·100 thresholds, then the two AI-only price ceilings.
 * The pressure word always sheds the threshold even when the bid is capped
 * (golden_market_prices01 caught the other way round on Rum at 20).
 * Returns the last cargo that rose / fell through `out_rise` / `out_fall` for
 * the status line.
 */
/* MOD_AI_IMPROVEMENTS #1928 (not DOS): an improved AI's own price for an
 * export good (sugar, tobacco, cotton, furs, ore, silver, rum, cigars, cloth,
 * coats) falls no lower than low + (start_lo - low) * difficulty / 4, the
 * @CARGO columns: the data floor on Discoverer up to the lowest opening price
 * on Viceroy. Otherwise the data floor. */
static int europe_market_floor(const EuropeMarketTick* t, int c) {
  const EuropeCargoQuote* q = &t->eu->cargo[c];
  const bool export_good = (c >= COLONIZE_CARGO_SUGAR && c <= COLONIZE_CARGO_FURS) || c == COLONIZE_CARGO_ORE ||
                           c == COLONIZE_CARGO_SILVER || (c >= COLONIZE_CARGO_RUM && c <= COLONIZE_CARGO_COATS);
  if (!export_good || !t->ai_bound || !ai_euro_improved_nation(t->col1, -1, t->nation) || q->start_lo <= q->low) {
    return q->low;
  }
  return q->low + ((q->start_lo - q->low) * t->difficulty) / 4;
}

static void europe_market_phase4(const EuropeMarketTick* t, int* out_rise, int* out_fall) {
  EuropeScreen* eu = t->eu;
  for (int c = 0; c < eu->cargo_count && c < EUROPE_CARGO_MAX; ++c) {
    if (t->only_cargo >= 0 && c != t->only_cargo) {
      continue;
    }
    const EuropeCargoQuote* q = &eu->cargo[c];
    /*
     * raw 58932-58941: for an AI/Crown nation the top two cargos get a
     * tighter rise cap that relaxes as the game runs on, and a bid already
     * above it is pushed back down through the pressure word.
     */
    int cap = q->high;
    /* MOD_AI_IMPROVEMENTS #1902 (DB-114, not DOS): the rise cap runs the wrong
     * way (below the floor on easy levels until late game) and is dropped for
     * an improved AI; the hard ceiling below still holds. The control byte
     * already rules out the human, so no human slot is passed. */
    const bool rise_cap = t->ai_bound && !ai_euro_improved_nation(t->col1, -1, t->nation);
    if (c > 13 && rise_cap) {
      cap = q->high + (t->difficulty - 4) * 2 + ((int)t->turn - 600) / 100;
      if (t->only_cargo < 0 && cap < t->bid[c]) {
        europe_market_nr_add(t, c, q->fall * 100);
      }
    }
    /* DOS: `0x9e12 == 3 && (turn & 1)` — the Netherlands' market recovers
     * twice as fast on odd turns (turn already incremented for this EOT). */
    int attrition = q->attrition;
    if (t->nation == 3 && (t->turn & 1u) != 0u) {
      attrition *= 2; /* DOS SHL; attrition can be negative, where C's << is UB */
    }
    europe_market_nr_add(t, c, attrition);
    int nr = (int)t->nr[c];
    const int rise = q->rise;
    const int fall = q->fall;
    /* raw 58953 / 58970: no rise/fall > 0 guard, so a 0 column fires at nr <= 0 / nr >= 0. */
    if (nr <= -(rise * 100)) {
      nr += rise * 100;
      if (t->bid[c] < cap) {
        t->bid[c] += 1;
        if (out_rise) {
          *out_rise = c;
        }
        if (t->events && eu->price_event_count < EUROPE_CARGO_MAX) {
          eu->price_event_cargo[eu->price_event_count] = c;
          eu->price_event_dir[eu->price_event_count] = 1;
          eu->price_event_count++;
        }
      }
    }
    const int floor = europe_market_floor(t, c);
    if (nr >= fall * 100) {
      nr -= fall * 100;
      if (t->bid[c] > floor) {
        t->bid[c] -= 1;
        if (out_fall) {
          *out_fall = c;
        }
        if (t->events && eu->price_event_count < EUROPE_CARGO_MAX) {
          eu->price_event_cargo[eu->price_event_count] = c;
          eu->price_event_dir[eu->price_event_count] = -1;
          eu->price_event_count++;
        }
      }
    }
    /* raw 58989-58992: a single-cargo call takes the attrition back out. */
    /* The shedding above moves toward 0, so nr is still a 16-bit value here. */
    if (t->only_cargo >= 0) {
      nr = europe_nr_add((int16_t)nr, -attrition);
    }
    t->nr[c] = (int16_t)nr;
    if (floor > q->low && t->bid[c] < floor) {
      t->bid[c] = floor; /* #1928: a track below the floor (opening roll, older save) is lifted */
    }
    /*
     * raw 58994-58999: an AI/Crown nation's bid for cargos 8/14/15 is capped
     * at ((4 − difficulty)·3)/2 + 3 — 9 on Discoverer down to 3 on Viceroy.
     * This is a ceiling, not a floor: DOS keeps min(bid, cap).
     */
    if (t->ai_bound && (c == 8 || c == 14 || c == 15)) {
      const int ceiling = ((4 - t->difficulty) * 3) / 2 + 3;
      if (t->bid[c] > ceiling) {
        t->bid[c] = ceiling;
      }
    }
  }
}

/* FUN_38fd_0058(mode, only_cargo) over one nation's track. */
static void europe_market_tick_core(const EuropeMarketTick* t, int* out_rise, int* out_fall) {
  long ledger[16];
  europe_market_phase1(t, ledger);
  europe_market_phase2(t, ledger);
  if (t->mode != 0) {
    return;
  }
  europe_market_phase3(t, ledger);
  europe_market_phase4(t, out_rise, out_fall);
}

/* Fill the shared parts of a tick descriptor for `nation`. */
static EuropeMarketTick europe_market_tick_for(
  EuropeScreen* eu,
  struct ColonizeCol1Save* col1,
  int nation,
  int mode,
  int only_cargo,
  uint32_t turn
) {
  EuropeMarketTick t;
  memset(&t, 0, sizeof(t));
  t.eu = eu;
  t.col1 = col1;
  t.nation = nation;
  t.mode = mode;
  t.only_cargo = only_cargo;
  t.turn = turn;
  t.difficulty = eu->difficulty;
  if (col1) {
    t.difficulty = (int)col1->head.difficulty;
    /* raw 58932/58994: `3 < 0x9e12 || control != 0` — the AI/Crown arms. */
    t.ai_bound = nation < 0 || nation >= (int)COLONIZE_COL1_NATION_COUNT ||
                 col1->player[nation].control != 0;
  }
  return t;
}

/* Load / store a nation record's own price track (bid +0x4c, pressure +0x5c). */
static void europe_market_track_load(
  const struct ColonizeCol1Save* col1, int nation, int cargo_count, int* bid, int16_t* nr
) {
  for (int c = 0; c < cargo_count && c < EUROPE_CARGO_MAX; ++c) {
    bid[c] = (c < (int)COLONIZE_COL1_CARGO_TYPES)
               ? (int)col1->nation[nation].trade.euro_price[c]
               : 0;
    nr[c] = (c < (int)COLONIZE_COL1_CARGO_TYPES) ? col1->nation[nation].trade.nr[c] : 0;
  }
}

static void europe_market_track_store(
  struct ColonizeCol1Save* col1, int nation, int cargo_count, const int* bid, const int16_t* nr
) {
  for (int c = 0; c < cargo_count && c < EUROPE_CARGO_MAX &&
                  c < (int)COLONIZE_COL1_CARGO_TYPES;
       ++c) {
    int v = bid[c];
    if (v < 0) {
      v = 0;
    }
    if (v > 255) {
      v = 255;
    }
    col1->nation[nation].trade.euro_price[c] = (uint8_t)v;
    col1->nation[nation].trade.nr[c] = nr[c];
  }
}

/*
 * DOS has ONE store per nation (record +0x4c / +0x5c) and refreshes the
 * DS:0x84bc mirror in every 0058 pass; the port's human track lives in the
 * EuropeScreen, so every write to it goes straight through to the col1 row
 * the rest of the sim reads (port_bugs.md #1050).
 */
static void europe_screen_track_to_col1(const EuropeScreen* eu, struct ColonizeCol1Save* col1) {
  if (!eu || !col1 || eu->bound_nation >= COLONIZE_COL1_NATION_COUNT) {
    return;
  }
  int bid[EUROPE_CARGO_MAX];
  for (int c = 0; c < eu->cargo_count && c < EUROPE_CARGO_MAX; ++c) {
    bid[c] = eu->cargo[c].bid;
  }
  europe_market_track_store(col1, (int)eu->bound_nation, eu->cargo_count, bid, eu->trade_nr);
}

void europe_nation_tick_market_prices_w(const ColonizeWorld* w, int nation, uint32_t turn) {
  EuropeScreen* eu = w->europe;
  struct ColonizeCol1Save* col1 = w->col1_ok ? w->col1 : NULL;
  if (!eu || !col1 || nation < 0 || nation >= (int)COLONIZE_COL1_NATION_COUNT) {
    return;
  }
  int bid[EUROPE_CARGO_MAX];
  int16_t nr[EUROPE_CARGO_MAX];
  memset(bid, 0, sizeof(bid));
  memset(nr, 0, sizeof(nr));
  europe_market_track_load(col1, nation, eu->cargo_count, bid, nr);
  EuropeMarketTick t = europe_market_tick_for(eu, col1, nation, 0, -1, turn);
  t.bid = bid;
  t.nr = nr;
  /* Silent: every @PRICEUP/@PRICEDOWN dialog in 0058 is gated on the bound
   * nation being human (raw 58958/58977). */
  t.events = false;
  europe_market_tick_core(&t, NULL, NULL);
  europe_market_track_store(col1, nation, eu->cargo_count, bid, nr);
}

static void europe_market_tick_single_cargo(
  EuropeScreen* eu, struct ColonizeCol1Save* col1, int nation, int cargo
) {
  if (!eu || cargo < 0 || cargo >= eu->cargo_count || cargo >= EUROPE_CARGO_MAX) {
    return;
  }
  int bid[EUROPE_CARGO_MAX];
  int16_t nr[EUROPE_CARGO_MAX];
  memset(bid, 0, sizeof(bid));
  memset(nr, 0, sizeof(nr));
  for (int c = 0; c < eu->cargo_count && c < EUROPE_CARGO_MAX; ++c) {
    bid[c] = eu->cargo[c].bid;
    nr[c] = eu->trade_nr[c];
  }
  EuropeMarketTick t = europe_market_tick_for(
    eu, col1, nation, 0, cargo, col1 ? (uint32_t)col1->head.turn : 0u
  );
  t.bid = bid;
  t.nr = nr;
  t.events = true;
  europe_market_tick_core(&t, NULL, NULL);
  for (int c = 0; c < eu->cargo_count && c < EUROPE_CARGO_MAX; ++c) {
    eu->cargo[c].bid = bid[c];
    eu->trade_nr[c] = nr[c];
    europe_quote_settle(&eu->cargo[c]);
  }
  europe_screen_track_to_col1(eu, col1);
}

void europe_tick_market_prices_w(
  const ColonizeWorld* w,
  int human_nation,
  uint32_t turn
) {
  EuropeScreen* eu = w->europe;
  struct ColonizeCol1Save* col1 = w->col1;

  /*
   * The human's own 5e52 phase-3 call, FUN_38fd_0058(0, 0xffff). Validated
   * 2026-08-28 against two real-DOS turn pairs (golden_market_prices01;
   * python replica iterated until both matched). The other three nations tick
   * through europe_nation_tick_market_prices_w (port_bugs.md #1012); DOS runs each
   * nation's call inside its own end-of-turn 5e52, and the pool decay belongs
   * to nation 0's pass, so the caller walks the nations in index order.
   * Column roles (NAMES.TXT @CARGO): rise=c6, fall=c7, attrition=c8.
   * Cite: viceroy_unpacked.c 58741-59006; turn/europe_nation_eot.md.
   */
  if (!eu) {
    return;
  }
  eu->price_event_count = 0;
  if (col1) {
    eu->difficulty = col1->head.difficulty > 8 ? 8 : col1->head.difficulty;
    /* FUN_38fd_0718 raw 59120-59122: the 0x543f control byte of the bound
     * nation picks the Dragoon-roll bound. */
    eu->bound_human = eu->bound_nation < COLONIZE_COL1_NATION_COUNT &&
                      col1->player[eu->bound_nation].control == 0;
  }

  int bid[EUROPE_CARGO_MAX];
  int16_t nr[EUROPE_CARGO_MAX];
  memset(bid, 0, sizeof(bid));
  memset(nr, 0, sizeof(nr));
  for (int c = 0; c < eu->cargo_count && c < EUROPE_CARGO_MAX; ++c) {
    bid[c] = eu->cargo[c].bid;
    nr[c] = eu->trade_nr[c];
  }
  EuropeMarketTick t = europe_market_tick_for(eu, col1, human_nation, 0, -1, turn);
  t.bid = bid;
  t.nr = nr;
  t.events = true;
  int last_rise = -1;
  int last_fall = -1;
  europe_market_tick_core(&t, &last_rise, &last_fall);
  for (int c = 0; c < eu->cargo_count && c < EUROPE_CARGO_MAX; ++c) {
    eu->cargo[c].bid = bid[c];
    eu->trade_nr[c] = nr[c];
    europe_quote_settle(&eu->cargo[c]);
  }
  europe_screen_track_to_col1(eu, col1);
  /*
   * Phase 4 dialog crumbs 0xfa8/0xfb0 -> price_event_cargo[]/dir[] (queued
   * in loop order above, one entry per cargo that actually crossed
   * threshold this tick — DOS calls FUN_281f_0652 inline per cargo, so two
   * different cargos changing the same turn both get their own OK dialog;
   * turn.c walks the full list). The status line below stays a single-line
   * summary (rise wins ties, matching the old behaviour) — cosmetic only.
   * Real DOS wording from GAME.TXT @PRICEUP/@PRICEDOWN (COLONIZE/GAME.TXT:1683-1689):
   *   "The price of {%STRING0} in %STRING1 has risen to {%NUMBER0$}."
   *   "The price of {%STRING0} in %STRING1 has fallen to {%NUMBER0$}."
   * STRING0 = cargo name (-0x6840 @CARGO table), STRING1 = nation home-port
   * city (-0x7c74 table == eu->port_city), NUMBER0 = FUN_291f_09ea(cargo) = the new sell price (euro_price - 1, port_bugs.md #1372).
   */
  if (last_rise >= 0 && eu->messages) {
    PopupMsgTokens tok = {0};
    tok.string0 = eu->cargo[last_rise].name;
    tok.string1 = eu->port_city;
    tok.has_number0 = true;
    tok.number0 = europe_sell_price(eu, last_rise);
    popup_msg_fill(eu->messages, "PRICEUP", &tok, "", eu->status, sizeof(eu->status));
    popup_msg_strip_markup(eu->status);
  } else if (last_fall >= 0 && eu->messages) {
    PopupMsgTokens tok = {0};
    tok.string0 = eu->cargo[last_fall].name;
    tok.string1 = eu->port_city;
    tok.has_number0 = true;
    tok.number0 = europe_sell_price(eu, last_fall);
    popup_msg_fill(eu->messages, "PRICEDOWN", &tok, "", eu->status, sizeof(eu->status));
    popup_msg_strip_markup(eu->status);
  } else if (last_rise >= 0 || last_fall >= 0) {
    eu->status[0] = '\0';
  }
}

/*
 * The FUN_38fd_6024 campaign tail (raw 68655-68660): bind each nation and run
 * FUN_38fd_0058(1, -1), which rewrites cargos 9..12 from the (still empty)
 * ledger instead of the roll that just landed. port_bugs.md #1016.
 */
void europe_market_seed_tail_w(const ColonizeWorld* w, int nation, uint32_t turn) {
  EuropeScreen* eu = w->europe;
  struct ColonizeCol1Save* col1 = w->col1_ok ? w->col1 : NULL;
  if (!eu || nation < 0 || nation >= (int)COLONIZE_COL1_NATION_COUNT) {
    return;
  }
  int bid[EUROPE_CARGO_MAX];
  int16_t nr[EUROPE_CARGO_MAX];
  memset(bid, 0, sizeof(bid));
  memset(nr, 0, sizeof(nr));
  const bool on_screen = (eu->bound_nation == (uint8_t)nation);
  if (on_screen || !col1) {
    for (int c = 0; c < eu->cargo_count && c < EUROPE_CARGO_MAX; ++c) {
      bid[c] = eu->cargo[c].bid;
      nr[c] = eu->trade_nr[c];
    }
  } else {
    europe_market_track_load(col1, nation, eu->cargo_count, bid, nr);
  }
  EuropeMarketTick t = europe_market_tick_for(eu, col1, nation, 1, -1, turn);
  t.bid = bid;
  t.nr = nr;
  europe_market_tick_core(&t, NULL, NULL);
  if (col1) {
    europe_market_track_store(col1, nation, eu->cargo_count, bid, nr);
  }
  if (on_screen) {
    for (int c = 0; c < eu->cargo_count && c < EUROPE_CARGO_MAX; ++c) {
      eu->cargo[c].bid = bid[c];
      eu->trade_nr[c] = nr[c];
      europe_quote_settle(&eu->cargo[c]);
    }
  }
}

int europe_offpool_unit_count(
  const EuropeScreen* eu, const ColonizeUnitPool* units, int nation_id
) {
  int n = 0;
  for (int i = 0; i < eu->harbor_ships; ++i) {
    n += 1 + eu->harbor[i].cargo_count;
  }
  for (int i = 0; i < eu->expected_ships; ++i) {
    n += 1 + eu->expected[i].cargo_count;
  }
  for (int i = 0; i < eu->bound_ships; ++i) {
    n += 1 + eu->bound[i].cargo_count;
  }
  /* Every dock colonist is a DOS unit record; only some have a (236,236)
   * mirror unit in the pool, which the pool count already covers. */
  int mirrors = 0;
  for (int i = 0; units && i < units_slot_end(units); ++i) {
    const ColonizeUnit* u = &units->units[i];
    if (u->active && u->x == EUROPE_PARK_XY && u->y == EUROPE_PARK_XY &&
        u->nation_id == nation_id) {
      mirrors++;
    }
  }
  if (eu->dock_count > mirrors) {
    n += eu->dock_count - mirrors;
  }
  return n;
}

int europe_compute_immigration_score_w(
  const ColonizeWorld* w,
  int nation_id
) {
  const ColonizeColonyPool* colonies = w->colonies;
  const ColonizeUnitPool* units = w->units;
  const ColonizeCol1Save* col1 = w->col1;

  /*
   * FUN_38fd_584a: score ≈ colony pop sum + unit count; <<1 if <4000; +8;
   * cap 4000; AI/non-human ((8-diff)*score)>>3; nation0 *2/3.
   * Cite: europe_nation_eot.md phase 4; ~68248.
   */
  if (nation_id < 0 || nation_id > 3) {
    return 0;
  }
  int pop = 0;
  if (colonies) {
    for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
      const ColonizeColony* c = &colonies->colonies[i];
      if (c->active && c->nation_id == nation_id) {
        pop += colonies_headcount(c);
      }
    }
  }
  int units_n = 0;
  if (units) {
    for (int i = 0; i < units_slot_end(units); ++i) {
      const ColonizeUnit* u = &units->units[i];
      if (u->active && u->nation_id == nation_id) {
        units_n++;
      }
    }
  }
  /* DOS counts every unit record of the nation, including colonists waiting
   * on the Europe docks — those are the (236,236) mirror units in the pool
   * (seed-100 TURN5→6: needed 9→10 once the first immigrant landed).
   * FUN_38fd_584a raw 68265-68271 walks every unit record, so the bound
   * nation's harbor and lane ships, their passengers and mirror-less dock
   * rows (kept in EuropeScreen, not in the pool) count too. */
  if (w->europe && nation_id == (int)w->europe->bound_nation) {
    units_n += europe_offpool_unit_count(w->europe, units, nation_id);
  }
  int score = pop + units_n;
  if (score < 4000) {
    score <<= 1;
  }
  score += 8;
  if (score > 4000) {
    score = 4000;
  }
  if (col1) {
    const int control =
      (nation_id < 4) ? (int)col1->player[nation_id].control : 1;
    if (nation_id > 3 || control != 0) {
      int diff = (int)col1->head.difficulty;
      if (diff < 0) {
        diff = 0;
      }
      if (diff > 8) {
        diff = 8;
      }
      score = ((8 - diff) * score) >> 3;
    }
    if (nation_id == 0) {
      score = (score << 1) / 3;
    }
  }
  return score;
}


int europe_tick_immigration_pressure_w(
  const ColonizeWorld* w,
  int nation_id
) {
  EuropeScreen* eu = w->europe;
  const ColonizeUnitPool* units = w->units;
  const ColonizeCol1Save* col1 = w->col1;
  ColonizeDosRng* rng = w->rng;

  /*
   * DOS: +0x30 = 584a score (needed_crosses); +0x2e += 2 (and church crosses
   * already applied by caller); spawn when score < pressure. Cite: 5e52 ~68558.
   */
  if (!eu || nation_id < 0 || nation_id > 3) {
    return 0;
  }
  if (col1) {
    int diff = (int)col1->head.difficulty;
    if (diff < 0) {
      diff = 0;
    }
    if (diff > 8) {
      diff = 8;
    }
    eu->difficulty = (uint8_t)diff;
    eu->bound_human = nation_id < (int)COLONIZE_COL1_NATION_COUNT &&
                      col1->player[nation_id].control == 0;
  }
  /* DOS-LITERAL FUN_38fd_5e52 raw 68556: the tick clears nation flag bit
   * 0x20 on entry (`*(byte *)*0x84fc &= 0xdf`). The AI twin
   * europe_nation_immigration_tick_w already did this; the human path did
   * not (port_bugs.md #923). */
  if (w->col1 && nation_id < (int)COLONIZE_COL1_NATION_COUNT) {
    w->col1->nation[nation_id].nation_flags =
      (uint8_t)(w->col1->nation[nation_id].nation_flags & 0xdfu);
  }

  const int score = europe_compute_immigration_score_w(w, nation_id);
  int need = score;
  if (need < 0) {
    need = 0;
  }
  if (need > 65535) {
    need = 65535;
  }
  eu->needed_crosses = (uint16_t)need;
  eu->immigration_score = (int16_t)(need > 32767 ? 32767 : need);

  /*
   * 584a *param_2 (viceroy_unpacked.c:68258-68280): +2 a turn, but once the
   * nation's dock latch is up (nation_flags 0x40, set by the first crosses
   * immigrant = crosses_immigrant_seen) every colonist still waiting on the
   * Europe dock flips the tick negative: 2 → -2 → -4 …, i.e. -2 per waiting
   * immigrant. Empty the dock and the +2 resumes — the port used to freeze
   * the meter forever after the first immigrant.
   * Cite: test-saves-ai TURN1–4 = 2/4/6/8 (flag clear, no dock unit),
   * TURN5–7 = 0 (flag 0x40 + one dock colonist, drain clamped at 0).
   */
  int delta = 2;
  if (eu->crosses_immigrant_seen) {
    for (int i = 0; i < eu->dock_count && i < EUROPE_DOCK_MAX; ++i) {
      if (!eu->dock[i].present) {
        continue;
      }
      /* 584a raw 68272: only units with FUN_281f_0b78(unit) >= 0 (a
       * default-profession slot) drain; a purchased Artillery row does not
       * (port_bugs.md #674; the AI twin below already applied this test). */
      const int ti = units ? europe_dock_unit_type_index(units, eu->dock[i].dos_type) : -1;
      if (ti >= 0 && !units_type_has_profession_slot(ti)) {
        continue;
      }
      delta = (delta < 1) ? delta - 2 : -2;
    }
  }
  int cur = (int)eu->current_crosses + delta;
  if (cur < 0) {
    cur = 0; /* 5e52 clamps the sum at 0 before the compare. */
  }
  if (cur > 65535) {
    cur = 65535;
  }
  eu->current_crosses = (uint16_t)cur;
  eu->immigration_pressure = (int16_t)(cur > 32767 ? 32767 : (int)cur);
  europe_refresh_recruit_passage(eu);

  /* Phase 5: needed < current → dock immigrant; clear current. */
  if ((int)eu->current_crosses > need) { /* 5e52 raw 68563: plain `local_6 < iVar3` (port_bugs.md #676) */
    /*
     * 5e52 ~68577: FF 0x14 (Brewster) owned → FUN_38fd_4884(0,1) instead of
     * the random 04d4(0,2) pool pick: the player chooses (@RECRUITCHOOSE),
     * crosses are only zeroed once a pick lands (4884 tail, param_1==0), so
     * a cancelled dialog re-asks next turn. Caller enqueues the CHOICE and
     * europe_brewster_pick_from_pool applies it.
     */
    if ((col1 && founding_fathers_nation_has(col1, nation_id, FF_WILLIAM_BREWSTER)) ||
        eu->brewster_no_criminals) {
      europe_apply_brewster(eu, 1); /* port_bugs.md #224: purge stale slots BEFORE the pick */
      return 2;
    }
    /* TB-59: DOS zeroes the meter; the fix keeps the surplus over `need`. */
    eu->current_crosses = dos_buggy_behavior() ? 0 : (uint16_t)(eu->current_crosses - need);
    eu->immigration_pressure =
      (int16_t)(eu->current_crosses > 32767 ? 32767 : (int)eu->current_crosses);
    europe_refresh_recruit_passage(eu);
    if (europe_immigrant_from_pool(eu, rng)) {
      /* 5e52 raw 68588/68601: nation_flags |= 0x40 only when the 0b26 spawn
       * succeeded (port_bugs.md #675). */
      eu->crosses_immigrant_seen = true;
      /* port_bugs.md #223: keep open_on_dock — arrivals own it (see above). */
      eu->status[0] = '\0';
      return 1;
    }
  }
  return 0;
}


/* ===================== AI-nation immigration (DOS FUN_38fd_5e52, control != 0) (europe_pool_view_from_nation .. europe_nation_immigration_tick_w) ===================== */

/*
 * DOS runs the whole immigration tick per nation from the nation EOT
 * FUN_3844_00f2 (viceroy_unpacked.c:58375, `FUN_291f_0a90(nation)` =
 * FUN_38fd_5e52), for every nation slot — 5e52 gates only its *chrome* on
 * `player[n].control == 0` (68563, 68590, 68603). An AI nation therefore
 * accrues crosses, crosses the same 584a threshold, empties one of its own
 * `recruit[3]` pool bytes into a real unit record parked in Europe
 * (FUN_38fd_0718, spawned at the Europe sentinel tile), refills that slot
 * with FUN_38fd_46d4 and zeroes its crosses — all silently. The port used to
 * stop at the +2 accrual, so no AI immigrant ever existed.
 */

/* View over an AI nation's own pool bytes (nation+2..+4 = recruit[3]). */
static void europe_pool_view_from_nation(
  EuropePoolView* v, const ColonizeCol1Save* col1, int nation_id
) {
  memset(v, 0, sizeof(*v));
  if (!col1 || nation_id < 0 || nation_id >= (int)COLONIZE_COL1_NATION_COUNT) {
    return;
  }
  const ColonizeCol1Nation* nat = &col1->nation[nation_id];
  for (int i = 0; i < EUROPE_POOL_SIZE && i < 3; ++i) {
    v->job[i] = (int)nat->recruit[i];
    /* 0x1c = job NONE; col1_bridge reads that byte as "slot empty". */
    v->filled[i] = nat->recruit[i] != UNITS_JOB_NONE;
  }
  /* 46d4 64627-64633: DS:0x53a6 only when the bound nation is the human's;
   * every AI nation substitutes 1. MOD_AI_IMPROVEMENTS #1942 (not DOS): an
   * improved nation rolls at the mirrored difficulty (4 - level), so Viceroy
   * gives the AI the human's Discoverer odds and Discoverer the Viceroy ones. */
  if (col1->player[nation_id].control == 0) {
    v->difficulty = (int)col1->head.difficulty;
  } else if (ai_euro_improved_nation(col1, -1, nation_id)) {
    v->difficulty = 4 - (int)col1->head.difficulty;
  } else {
    v->difficulty = 1;
  }
  v->brewster = founding_fathers_nation_has(col1, nation_id, FF_WILLIAM_BREWSTER);
}

int europe_nation_refill_pool_slot(
  ColonizeCol1Save* col1, int nation_id, int slot, bool force_expert, ColonizeDosRng* rng
) {
  if (!col1 || nation_id < 0 || nation_id >= (int)COLONIZE_COL1_NATION_COUNT) {
    return -1;
  }
  if (slot < 0 || slot >= 3) {
    return -1;
  }
  ColonizeCol1Nation* nat = &col1->nation[nation_id];
  EuropePoolView view;
  europe_pool_view_from_nation(&view, col1, nation_id);
  unsigned local = rng ? (rng->state | 1u)
                       : 1u + (unsigned)(nat->gold + nat->recruit_count + slot * 17);
  EuropePoolRng st;
  st.dos = rng;
  st.local = &local;
  st.lfsr = &nat->recruit_lfsr;
  st.salt = nat->recruit_salt;
  const int job = europe_roll_pool_profession(&view, slot, force_expert, &st);
  nat->recruit[slot] = (uint8_t)job;
  return job;
}

/*
 * FUN_38fd_0718 (viceroy_unpacked.c:59098-59147) for an AI nation: the @UNIT
 * type comes from the @JOB byte (europe_dock_unit_dos_type is that same
 * mapping, Dragoon roll included), the record is parked at the port's Europe
 * sentinel tile 236+n (0718 raw 59133: n - 0x14, where 5d04's own 0718
 * spawn puts purchased units too), and the profession
 * byte is stored verbatim — 0718 writes +0x315b = param_1 with no 0x1c swap.
 * Pioneers get the 100 tools of 59134.
 */
int europe_nation_harbor_spawn(const ColonizeWorld* w, int nation_id, int profession) {
  if (!w || !w->units || !w->col1 || nation_id < 0 ||
      nation_id >= (int)COLONIZE_COL1_NATION_COUNT) {
    return -1;
  }
  const bool human = w->col1->player[nation_id].control == 0;
  const int dos_type = europe_dock_unit_dos_type(
    profession, (int)w->col1->head.difficulty, human, w->rng
  );
  const int lt = europe_dock_unit_type_index_ex(w->units, dos_type, true);
  if (lt < 0) {
    return -1;
  }
  if (!units_spawn_room(w->units, nation_id)) {
    return -1;
  }
  const int id = units_spawn_allow_stack(w->units, lt, EUROPE_PARK_XY + nation_id, EUROPE_PARK_XY + nation_id);
  if (id < 0) {
    return -1;
  }
  ColonizeUnit* u = units_get(w->units, id);
  if (!u) {
    return -1;
  }
  units_set_nation(u, nation_id);
  /* FUN_1427_06b4 raw 7716: +0x3149 = 0 spent, so the record keeps its full
   * allotment (day-top clear already ran; the immigrant is created after it). */
  u->moves = units_max_mp(w->units, id);
  /* raw 59133: +0x314c = 1, the recruit waits SENTRY on the dock. 0a60 would
   * re-stamp it at the nation's next act, but a spawn after that act (the AI
   * Fountain of Youth, units_combat.c) reaches the autosave with it
   * (America seed-100 saves 38, 47, 69, 104: eight dock colonists). */
  u->orders = UNITS_ORDER_SENTRY;
  u->profession = profession;
  if (dos_type == 2) {
    u->tools = 100; /* 59134: local_4 == 2 -> +0x3159 = 100 */
  } else if (dos_type == 1) {
    u->muskets = 50;
  } else if (dos_type == 4) {
    u->muskets = 50;
    u->horses = 50;
  }
  return id;
}

/*
 * FUN_38fd_584a's *param_2 (viceroy_unpacked.c:68256-68281) for a nation
 * record: +2 a turn, flipped negative once the nation's 0x40 latch is up by
 * every colonist-class unit of that nation on the Europe dock (DOS: unit
 * x == nation - 0x14 as a byte, i.e. 236+n; hulls' lane passengers do not count).
 */
static int europe_nation_crosses_delta(const ColonizeWorld* w, int nation_id) {
  int delta = 2;
  const ColonizeCol1Save* col1 = w->col1;
  if (!col1 || !w->units) {
    return delta;
  }
  if ((col1->nation[nation_id].nation_flags & 0x40u) == 0u) {
    return delta;
  }
  for (int i = 0; i < units_slot_end(w->units); ++i) {
    const ColonizeUnit* u = &w->units->units[i];
    if (!u->active || u->nation_id != nation_id) {
      continue;
    }
    if (u->x != EUROPE_PARK_XY + nation_id) {
      continue; /* raw 68270: (byte)(n - x) == 0x14, the dock only (not the lanes) */
    }
    if (!units_type_has_profession_slot(u->type_index)) {
      continue; /* FUN_281f_0b78(unit) >= 0 */
    }
    delta = (delta < 1) ? delta - 2 : -2;
  }
  return delta;
}

int europe_nation_immigration_tick_w(const ColonizeWorld* w, int nation_id) {
  if (!w || !w->col1 || nation_id < 0 || nation_id >= (int)COLONIZE_COL1_NATION_COUNT) {
    return 0;
  }
  ColonizeCol1Save* col1 = w->col1;
  /* 68551: the whole routine is skipped once independence is declared. */
  if (col1->head.game_options.woi) {
    return 0;
  }
  ColonizeCol1Nation* nat = &col1->nation[nation_id];
  /* 68554: nation flags &= 0xdf on entry. */
  nat->nation_flags = (uint8_t)(nat->nation_flags & 0xdfu);

  /* 68557-68562: +0x30 = 584a score, +0x2e += the tick, clamped at 0. */
  int need = europe_compute_immigration_score_w(w, nation_id);
  if (need < 0) {
    need = 0;
  }
  if (need > 65535) {
    need = 65535;
  }
  nat->needed_crosses = (uint16_t)need;
  int cur = (int)nat->current_crosses + europe_nation_crosses_delta(w, nation_id);
  if (cur < 0) {
    cur = 0;
  }
  if (cur > 65535) {
    cur = 65535;
  }
  nat->current_crosses = (uint16_t)cur;
  if (need >= cur) {
    return 0; /* 68563: `if (local_6 < iVar3)` */
  }

  /*
   * 68570-68577: Brewster (FF 0x14) owned -> FUN_38fd_4884(0,1) — which for a
   * non-human bound nation takes local_58 = 1 (64744: the list pick is human
   * chrome; everyone else gets slot 1), costs nothing (param_2 != 0 zeroes the
   * passage at 64692), zeroes +0x2e (param_1 == 0, 64763), refills the emptied
   * slot with 46d4(0) — not the season-quad force-expert roll — and does NOT
   * bump recruit_count (+6, gated param_1 == 0 && param_2 == 0). No 0x40 latch
   * on this path either: 68601 is inside the non-Brewster branch only.
   */
  const bool brewster = founding_fathers_nation_has(col1, nation_id, FF_WILLIAM_BREWSTER);
  int slot;
  bool force_expert;
  if (brewster) {
    slot = 1;
    force_expert = false;
  } else {
    /* 68575-68583: crosses zeroed, 04d4(0,2) picks the slot, the slot is
     * refilled with 46d4((turn & 3) == 0) before the unit is created. */
    nat->current_crosses = dos_buggy_behavior() ? 0 : (uint16_t)(cur - need); /* TB-59 */
    slot = w->rng ? dos_rng_range(w->rng, 0, 2) : 0;
    force_expert = ((int)col1->head.turn & 3) == 0;
  }
  const int profession = (int)nat->recruit[slot];
  if (brewster) {
    /* 4884 tail order (64763-64775): zero +0x2e, create the unit, and only
     * then refill the emptied slot. 5e52's own branch refills first (68581
     * before 68585), so the two paths differ in draw order — DOS-LITERAL. */
    nat->current_crosses = dos_buggy_behavior() ? 0 : (uint16_t)(cur - need); /* TB-59 */
    const int id = europe_nation_harbor_spawn(w, nation_id, profession);
    if (id < 0) {
      return 0;
    }
    europe_nation_refill_pool_slot(col1, nation_id, slot, false, w->rng);
    return 1;
  }
  europe_nation_refill_pool_slot(col1, nation_id, slot, force_expert, w->rng);
  const int id = europe_nation_harbor_spawn(w, nation_id, profession);
  if (id < 0) {
    return 0;
  }
  /* 5e52 raw 68588: FUN_281f_08c6 = FUN_1427_03a0 relinks the new immigrant
   * at the oldest end of the dock chain (4884's spawn does not). DOSBox
   * 1569 -> 1571: the Dutch Missionary 50 sits under Artillery 48
   * (Missionary +0x315c = 48). */
  units_tile_stack_sink(w->units, id);
  nat->nation_flags = (uint8_t)(nat->nation_flags | 0x40u); /* 68601 */
  return 1;
}
