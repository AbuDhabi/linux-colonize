/*
 * Focused unit tests for three recently ported FUN_521d_20e6 arms that the
 * existing tests/unit/test_ai_euro_20e6.c smoke only touches in passing:
 *
 *   ai_euro_20e6_transport_assemble   (FUN_1427_10be, raw 3024-3051 + 0x3609)
 *   ai_euro_20e6_wagon_origin_walk    (LAB_521d_457e wagon arm, raw 2256-2289)
 *   ai_euro_20e6_delivery_sell_tail   (raw 2140-2163 + the 4393 fall-through)
 *
 * Boarding and sale-ledger assertions inspect ai_euro_try_ship_trade_haul directly;
 * end-of-turn movement can disembark the passengers at their original colony.
 * The ledger case also excludes unrelated 5d04 recruitment purchases.
 * Other cases exercise ai_euro_dispatcher_turn on hand-built fixtures.
 *
 * Every 10be case below stages its passengers as ordinary LAND-tile members
 * of the berth stack (in the colony the ship is berthed at), so the
 * assertions ride on the mark/size arms only — they stay valid if 10be later
 * grows extra force-board arms for off-map or ocean-tile passengers.
 *
 * Fixture rule (learned the hard way, see the -O0/-O3 split of 2026-09-07):
 * every fixture field the code under test reads must be set DELIBERATELY —
 * census window, founding_father[], colony population, euro prices — never
 * left at whatever memset(0) happens to mean this week.
 * See original_sources_annotated/ai/move_scoring_20e6_full.md for the raw
 * line numbers cited in each case.
 */
#include "../common/ai_fixture.h"
#include "core/ai_diplo.h"
#include "core/ai_euro.h"
#include "core/ai_euro_internal.h"
#include "core/ai_goals.h"
#include "core/ai_popup.h"
#include "core/assets.h"
#include "core/col1_save.h"
#include "core/colony.h"
#include "core/dos_rng.h"
#include "core/dos_buggy.h"
#include "core/europe.h"
#include "core/map.h"
#include "core/mods.h"
#include "core/turn.h"
#include "core/units.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../common/test_runner.h"

#define TEST_NAME "unit_ai_euro_20e6_ports"
#include "../common/test_fail.h"

typedef struct Fixture {
  ColonizeWorldMap map;
  ColonizeUnitPool units;
  ColonizeColonyPool colonies;
  ColonizeCol1Save col1;
  ColonizeDosRng rng;
  ColonizeTurnContext ctx;
  uint32_t turn;
  uint16_t year;
  char status[256];
} Fixture;

/*
 * Unit roster: the DOS @UNIT code the AI reads is derived from the type NAME
 * (ai_euro_5d04_dos_type_of / ai_euro_20e6_dos_type), so the names matter:
 *   0 Free Colonist (0x00)  1 Soldier (0x01)  2 Caravel (0x0d, 2 holds)
 *   3 Wagon Train  (0x0c)   4 Pioneer (0x02, size 1 = one ship slot)
 */
static int fixture_init(Fixture* f, int nation) {
  memset(f, 0, sizeof(*f));
  ai_euro_reset();
  ai_goals_reset();
  if (!fx_map_alloc(&f->map, 16, 16, 2, true)) {
    return fail("alloc map");
  }
  units_reset(&f->units);
  f->units.type_count = 5;
  snprintf(f->units.types[0].name, sizeof(f->units.types[0].name), "Free Colonist");
  f->units.types[0].movement = 1;
  f->units.types[0].domain = COLONIZE_UNIT_DOMAIN_LAND;
  f->units.types[0].space = 1;
  snprintf(f->units.types[1].name, sizeof(f->units.types[1].name), "Soldier");
  f->units.types[1].movement = 1;
  f->units.types[1].attack = 2;
  f->units.types[1].defense = 2;
  f->units.types[1].domain = COLONIZE_UNIT_DOMAIN_LAND;
  f->units.types[1].space = 1;
  snprintf(f->units.types[2].name, sizeof(f->units.types[2].name), "Caravel");
  f->units.types[2].movement = 4;
  f->units.types[2].cargo = 2;
  f->units.types[2].domain = COLONIZE_UNIT_DOMAIN_SEA;
  snprintf(f->units.types[3].name, sizeof(f->units.types[3].name), "Wagon Train");
  f->units.types[3].movement = 2;
  f->units.types[3].cargo = 2;
  f->units.types[3].domain = COLONIZE_UNIT_DOMAIN_LAND;
  snprintf(f->units.types[4].name, sizeof(f->units.types[4].name), "Pioneer");
  f->units.types[4].movement = 1;
  f->units.types[4].domain = COLONIZE_UNIT_DOMAIN_LAND;
  f->units.types[4].space = 1; /* @UNIT size column (DS:0x5238) */
  colonies_init(&f->colonies);
  col1_save_init(&f->col1);
  memset(f->col1.nation, 0, sizeof(f->col1.nation));
  memset(f->col1.head.nation_relation, 0, sizeof(f->col1.head.nation_relation));
  /* Founding fathers: nobody has any. Zeroing this array by accident has
   * produced false passes before (a zeroed slot reads as "nation 0 owns FF
   * 0"), so it is set here on purpose and asserted nowhere. */
  memset(f->col1.head.founding_father, 0xff, sizeof(f->col1.head.founding_father));
  for (int i = 0; i < 4; ++i) {
    f->col1.player[i].control = 0;
    f->col1.player[i].diplomacy = 0;
  }
  f->col1.nation[nation].gold = 300;
  /* Census window: deliberately non-blank. ship_counts != 0 keeps the 5d04
   * planner off the "no ships" gold floor; ship_cargo_totals > the
   * cargo_short threshold keeps bVar7 clear; the ship-buy ladder's own gate
   * (`ship_cargo_totals > census_pop_proxy/2 + colony_counts`) is already
   * false at 4 vs 1, so no Europe purchase perturbs these fixtures. */
  f->col1.stuff.ship_counts[nation] = 1;
  f->col1.stuff.ship_cargo_totals[nation] = 4;
  f->col1.stuff.colony_counts[nation] = 1;
  f->col1.stuff.census_pop_proxy[nation] = 0;
  f->col1.stuff.free_colonist_counts[nation] = 1;
  f->col1.head.turn = 5;
  f->col1.head.year = 1500;
  f->col1.head.difficulty = 0;
  dos_rng_seed(&f->rng, 100);
  f->turn = 5;
  f->year = 1500;
  f->ctx.turn_number = &f->turn;
  f->ctx.game_year = &f->year;
  f->ctx.human_nation = 0;
  f->ctx.units = &f->units;
  f->ctx.colonies = &f->colonies;
  f->ctx.map = &f->map;
  f->ctx.col1 = &f->col1;
  f->ctx.col1_ok = true;
  f->ctx.rng = &f->rng;
  f->ctx.rng_seed = 100;
  f->ctx.status = f->status;
  f->ctx.status_size = sizeof(f->status);
  return 0;
}

static void fixture_free(Fixture* f) {
  fx_map_free(&f->map);
}

/* Own coastal colony at (11,4) with the east side of the map as ocean. */
static ColonizeColony* fixture_coastal_colony(Fixture* f, int nation) {
  for (int y = 0; y < 16; ++y) {
    for (int x = 12; x < 16; ++x) {
      f->map.terrain[y * 16 + x] = 25; /* MAP_OCEAN_INDEX */
    }
  }
  ColonizeColony* c = &f->colonies.colonies[0];
  c->id = 0;
  c->active = true;
  c->nation_id = nation;
  c->x = 11;
  c->y = 4;
  /* Population 12 = wanted_size(8) + 2*tier(2), so
   * ai_euro_colony_needs_colonists_5952 returns 0 and the colony tick's
   * re-hosted FUN_5952_035e absorption arm (raw 94231, gate `+0x1b & 0x10`)
   * cannot swallow the berth passengers before the ship acts. Was 3 with a
   * stale "no NEEDS_COLONISTS" comment from the pre-2026-09-09 `pop < 3`. */
  c->population = 12;
  c->colonist_count = 12;
  c->stock[COLONIZE_CARGO_FOOD] = 200; /* no shortage -> no labor admission */
  c->building_in_production = -1;
  f->colonies.colony_count = 1;
  f->colonies.next_id = 1;
  return c;
}

static int ship_goods_holds(const ColonizeUnit* ship) {
  int n = 0;
  for (int h = 0; h < COLONIZE_UNIT_CARGO_MAX; ++h) {
    const int amt = ship->hold_goods_amount[h];
    if (amt > 0 && amt < 255) {
      n++;
    }
  }
  return n;
}

/*
 * === Target 1: ai_euro_20e6_transport_assemble =============================
 *
 * Case 1a — the mark scan reserves the WHOLE hull and 10be re-derives that
 * capacity for itself (`free = 0x5237[type] − +0x3150`, raw 8658 + the 10be
 * prologue). Two Pioneers stand in the colony a 2-hold Caravel is berthed at:
 * the raw 3024-3051 scan marks both and debits iStack_d2 to 0, the load
 * matrix (raw 3052-3131) therefore has NOTHING to spend, and the fall-through
 * to 0x3609 must board both.
 *
 * The colony holds 60 Silver on purpose: without the reservation the load
 * matrix would take a hold for it (the existing smoke's one-passenger case
 * proves it does when a hold is left free) and 10be's own
 * `capacity − holds_occupied` would then have room for only ONE Pioneer — so
 * "both aboard" is only reachable if the scan's budget survived into 10be.
 * AI_20E6_SHIP_DUMP_TRACE on this fixture shows the DOS shape exactly:
 *   MARKS unit 2 / MARKS unit 3 / (no [load] line) / assembles 2 / assembles 3.
 *
 * Repeating the berth band must also respect the occupied passenger slots;
 * passengers plus goods may never exceed the hull capacity.
 */
static int assemble_boards_whole_reserved_hull(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  ColonizeColony* c = fixture_coastal_colony(&f, nation);
  c->stock[COLONIZE_CARGO_SILVER] = 60; /* the load matrix's only candidate */
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_SILVER] = 20;

  const int ship_id = units_spawn(&f.units, 2, 11, 4);
  const int p1 = units_spawn_allow_stack(&f.units, 4, 11, 4);
  const int p2 = units_spawn_allow_stack(&f.units, 4, 11, 4);
  ColonizeUnit* ship = units_get(&f.units, ship_id);
  ColonizeUnit* a = units_get(&f.units, p1);
  ColonizeUnit* b = units_get(&f.units, p2);
  if (!ship || !a || !b) {
    fixture_free(&f);
    return fail("spawn assemble units");
  }
  ship->nation_id = nation;
  ship->moves = 4 * UNITS_MP_PER_TILE;
  ship->orders = 0;
  a->nation_id = nation;
  /* moves = 0 keeps the land act loop off these two (the dispatcher
   * skips a spent unit once the nation owns a colony), so the only thing that
   * can move them this turn is the ship's own berth act. The raw 3024-3051
   * scan does not look at movement points. */
  a->moves = 0;
  a->orders = 0;
  b->nation_id = nation;
  b->moves = 0;
  b->orders = 0;

  /* Inspect 10be before a later movement act can disembark at this colony. */
  (void)ai_euro_try_ship_trade_haul(&f.ctx, nation, ship);

  ship = units_get(&f.units, ship_id);
  a = units_get(&f.units, p1);
  b = units_get(&f.units, p2);
  if (!ship || !ship->active) {
    fixture_free(&f);
    return fail("assemble ship vanished");
  }
  if (!a || !b || a->aboard_ship_id != ship_id || b->aboard_ship_id != ship_id) {
    fprintf(stderr, "aboard=(%d,%d) want (%d,%d) goods_holds=%d\n", a ? a->aboard_ship_id : -2,
            b ? b->aboard_ship_id : -2, ship_id, ship_id, ship_goods_holds(ship));
    fixture_free(&f);
    return fail("10be did not board the whole reserved hull");
  }
  /* A second berth act must not load goods into the passenger slots. */
  (void)ai_euro_try_ship_trade_haul(&f.ctx, nation, ship);
  if (ship->cargo_count != 2 || ship_goods_holds(ship) != 0) {
    fprintf(stderr, "goods_holds=%d with %d passengers on a 2-slot hull\n",
            ship_goods_holds(ship), ship->cargo_count);
    fixture_free(&f);
    return fail("load matrix spent hull the passengers already occupy");
  }
  fixture_free(&f);
  return 0;
}

/*
 * Case 1a2 — the 255 empty-hold sentinel is not an occupant (smell audit #36).
 * Same berth as case 1a, colony stripped of loadable goods, but the Caravel
 * arrives carrying the COL1 sentinel in hold 0 (col1_bridge.c:2485 writes it
 * on Euro hulls with no cargo, and an imported DOS save carries it in).
 * `ai_euro_hauler_free_holds` used to test `amount > 0` alone, so the sentinel
 * ate a slot and the mark scan reserved hull for only ONE of the two Pioneers.
 * Both must board.
 */
static int assemble_ignores_empty_hold_sentinel(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  (void)fixture_coastal_colony(&f, nation); /* no loadable stock */

  const int ship_id = units_spawn(&f.units, 2, 11, 4);
  const int p1 = units_spawn_allow_stack(&f.units, 4, 11, 4);
  const int p2 = units_spawn_allow_stack(&f.units, 4, 11, 4);
  ColonizeUnit* ship = units_get(&f.units, ship_id);
  ColonizeUnit* a = units_get(&f.units, p1);
  ColonizeUnit* b = units_get(&f.units, p2);
  if (!ship || !a || !b) {
    fixture_free(&f);
    return fail("spawn sentinel-hull units");
  }
  ship->nation_id = nation;
  ship->moves = 4 * UNITS_MP_PER_TILE;
  ship->orders = 0;
  ship->hold_goods_type[0] = 0;
  ship->hold_goods_amount[0] = 255; /* COL1 empty-hold sentinel */
  a->nation_id = nation;
  a->moves = 0;
  a->orders = 0;
  b->nation_id = nation;
  b->moves = 0;
  b->orders = 0;

  /* Inspect 10be before a later movement act can disembark at this colony. */
  (void)ai_euro_try_ship_trade_haul(&f.ctx, nation, ship);

  a = units_get(&f.units, p1);
  b = units_get(&f.units, p2);
  if (!a || !b || a->aboard_ship_id != ship_id || b->aboard_ship_id != ship_id) {
    fprintf(
      stderr, "sentinel hull aboard=(%d,%d) want (%d,%d)\n", a ? a->aboard_ship_id : -2,
      b ? b->aboard_ship_id : -2, ship_id, ship_id
    );
    fixture_free(&f);
    return fail("255 empty-hold sentinel must not consume a berth slot");
  }
  fixture_free(&f);
  return 0;
}

/*
 * Case 1b — the size gate. Same berth, ONE Pioneer, but the @UNIT size column
 * (0x5238, ColonizeUnitType.space) says the unit needs 3 ship slots and the
 * Caravel has 2. Both the mark scan (`space > free_holds`) and 10be's own
 * copy of the test must refuse it, and the hull the scan did NOT reserve then
 * goes to the load matrix instead.
 */
static int assemble_refuses_oversize_passenger(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  f.units.types[4].space = 3; /* bigger than the Caravel's 2 slots */
  ColonizeColony* c = fixture_coastal_colony(&f, nation);
  c->stock[COLONIZE_CARGO_SILVER] = 60;
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_SILVER] = 20;

  const int ship_id = units_spawn(&f.units, 2, 11, 4);
  const int pid = units_spawn_allow_stack(&f.units, 4, 11, 4);
  ColonizeUnit* ship = units_get(&f.units, ship_id);
  ColonizeUnit* p = units_get(&f.units, pid);
  if (!ship || !p) {
    fixture_free(&f);
    return fail("spawn oversize units");
  }
  ship->nation_id = nation;
  ship->moves = 4 * UNITS_MP_PER_TILE;
  ship->orders = 0;
  p->nation_id = nation;
  p->moves = 0; /* see the note in the two-passenger case */
  p->orders = 0;

  ai_euro_dispatcher_turn(&f.ctx, nation);

  ship = units_get(&f.units, ship_id);
  p = units_get(&f.units, pid);
  if (!ship || !ship->active || !p || !p->active) {
    fixture_free(&f);
    return fail("oversize unit vanished");
  }
  if (p->aboard_ship_id >= 0) {
    fprintf(stderr, "oversize passenger aboard=%d holds=%d\n", p->aboard_ship_id,
            ship_goods_holds(ship));
    fixture_free(&f);
    return fail("10be boarded a passenger larger than the free hull");
  }
  if (ship_goods_holds(ship) == 0) {
    fixture_free(&f);
    return fail("unreserved hull should have gone to the load matrix");
  }
  fixture_free(&f);
  return 0;
}

/*
 * Case 1c — 10be boards ONLY what this act's scan marked (raw 8658:
 * `if (act_state != 1) continue`). A Free Colonist standing in the colony the
 * ship is berthed at is on the berth stack and the hull is empty, but the raw
 * 3024-3051 scan has no arm for it: its 0x5236 combat is not > 1 and it is not
 * a Pioneer (type 0x02), so it must still be ashore at the end of the beat.
 *
 * This is the gate that makes the stale board-mark sweep at the head of the
 * arrival block (raw 2991-2997) matter at all — a leftover act_state = 1 on a
 * berth-stack member is by itself enough to board it — and it is the half of
 * that mechanism the dispatcher seam can observe: the sweep itself only bites
 * on a passenger landed EARLIER in the same act, which no fixture can stage
 * from outside ai_euro.c (see the notes at the end of this file).
 */
static int assemble_ignores_unmarked_stack_member(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  ColonizeColony* c = fixture_coastal_colony(&f, nation);
  c->stock[COLONIZE_CARGO_SILVER] = 60;
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_SILVER] = 20;

  const int ship_id = units_spawn(&f.units, 2, 12, 4);
  const int cid = units_spawn(&f.units, 0, 11, 4); /* Free Colonist in the colony */
  ColonizeUnit* ship = units_get(&f.units, ship_id);
  ColonizeUnit* col = units_get(&f.units, cid);
  if (!ship || !col) {
    fixture_free(&f);
    return fail("spawn unmarked stack member");
  }
  ship->nation_id = nation;
  ship->moves = 4 * UNITS_MP_PER_TILE;
  ship->orders = 0;
  col->nation_id = nation;
  col->moves = 0; /* the land act loop skips it; the mark scan does not care */
  col->orders = 0;

  ai_euro_dispatcher_turn(&f.ctx, nation);

  col = units_get(&f.units, cid);
  ship = units_get(&f.units, ship_id);
  if (!col || !col->active || !ship || !ship->active) {
    fixture_free(&f);
    return fail("unmarked stack member vanished");
  }
  if (col->aboard_ship_id >= 0) {
    fprintf(stderr, "unmarked colonist aboard=%d at (%d,%d)\n", col->aboard_ship_id, col->x,
            col->y);
    fixture_free(&f);
    return fail("10be boarded a stack member the mark scan never marked");
  }
  fixture_free(&f);
  return 0;
}

/*
 * === Target 2: ai_euro_20e6_wagon_origin_walk ==============================
 *
 * Case 2a — bind + park (raw 2263-2270). A wagon standing on an own colony
 * whose +0x314a origin resolves to that colony writes orders 0x55 and jumps
 * to LAB_5899: the beat is claimed with NO goto. (The 5952_035e colony tick
 * binds an unbound land unit standing on a colony first, exactly as DOS does,
 * so this case asserts the settled state: bound to THIS colony, parked on it.)
 */
static int wagon_binds_and_parks_at_own_colony(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  ColonizeColony* c = fixture_coastal_colony(&f, nation);
  c->x = 4;
  c->y = 4;
  /* Nothing loadable: the arrival LOAD matrix must not latch a village errand
   * and steal the beat (raw 3136 = +0x3158). */
  c->stock[COLONIZE_CARGO_FOOD] = 8;

  const int wid = units_spawn(&f.units, 3, 4, 4);
  ColonizeUnit* w = units_get(&f.units, wid);
  if (!w) {
    fixture_free(&f);
    return fail("spawn wagon");
  }
  w->nation_id = nation;
  w->moves = 2 * UNITS_MP_PER_TILE;
  w->orders = 0;
  w->col1_origin = 0xff; /* unbound */

  ai_euro_dispatcher_turn(&f.ctx, nation);

  w = units_get(&f.units, wid);
  if (!w || !w->active) {
    fixture_free(&f);
    return fail("parked wagon was destroyed");
  }
  if (w->col1_origin != 0) {
    fprintf(stderr, "wagon origin=%u want 0\n", (unsigned)w->col1_origin);
    fixture_free(&f);
    return fail("origin walk did not bind the wagon to the colony it stands on");
  }
  if (w->x != 4 || w->y != 4) {
    fprintf(stderr, "wagon at (%d,%d) want (4,4)\n", w->x, w->y);
    fixture_free(&f);
    return fail("parked wagon should not leave its bound colony");
  }
  fixture_free(&f);
  return 0;
}

/*
 * Case 2b — walk home to the BOUND colony, not the nearest one (raw
 * 2271-2289: `bind colony +0x314a; goto LAB_4567`). Two own colonies: the
 * near one at (7,8) and the far one at (2,8); the wagon at (8,8) is already
 * bound to the FAR one. A port that re-derived "nearest own colony" here
 * (which is what the retired 4393 substitute effectively did) would send it
 * one tile west to (7,8).
 */
static int wagon_walks_home_to_bound_colony(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  ColonizeColony* far_c = &f.colonies.colonies[0];
  far_c->id = 0;
  far_c->active = true;
  far_c->nation_id = nation;
  far_c->x = 2;
  far_c->y = 8;
  far_c->population = 3;
  far_c->colonist_count = 3;
  far_c->stock[COLONIZE_CARGO_FOOD] = 8;
  far_c->building_in_production = -1;
  ColonizeColony* near_c = &f.colonies.colonies[1];
  near_c->id = 1;
  near_c->active = true;
  near_c->nation_id = nation;
  near_c->x = 7;
  near_c->y = 8;
  near_c->population = 3;
  near_c->colonist_count = 3;
  near_c->stock[COLONIZE_CARGO_FOOD] = 8;
  near_c->building_in_production = -1;
  f.colonies.colony_count = 2;
  f.colonies.next_id = 2;
  f.col1.stuff.colony_counts[nation] = 2;

  const int wid = units_spawn(&f.units, 3, 8, 8);
  ColonizeUnit* w = units_get(&f.units, wid);
  if (!w) {
    fixture_free(&f);
    return fail("spawn wagon");
  }
  w->nation_id = nation;
  w->moves = 2 * UNITS_MP_PER_TILE;
  w->orders = 0;
  w->col1_origin = 0; /* bound to the FAR colony */

  ai_euro_dispatcher_turn(&f.ctx, nation);

  w = units_get(&f.units, wid);
  if (!w || !w->active) {
    fixture_free(&f);
    return fail("bound wagon was destroyed");
  }
  const int heads_far = (units_orders_follow_goto(w->orders) && w->goto_x == 2 &&
                         w->goto_y == 8) ||
                        (w->x == 2 && w->y == 8);
  if (!heads_far || w->col1_origin != 0) {
    fprintf(stderr, "wagon origin=%u orders=%d pos=(%d,%d) goto=(%d,%d)\n",
            (unsigned)w->col1_origin, w->orders, w->x, w->y, w->goto_x, w->goto_y);
    fixture_free(&f);
    return fail("origin walk should walk the wagon to its BOUND colony");
  }
  fixture_free(&f);
  return 0;
}

/*
 * Case 2c — the destroy arm (LAB_521d_47b9, raw 2277-2282): unbound wagon,
 * `iStack_2c != iStack_38` — the nearest own colony is not on this landmass.
 * The existing smoke covers the "no colonies at all" reading of that compare
 * (iStack_2c = −2); this covers the real one, an own colony on ANOTHER
 * landmass, which is the only way the two continent ids can differ.
 */
static int wagon_off_landmass_is_destroyed(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  /*
   * Two landmasses. map_continent_id_at reads the layer3 LOW NIBBLE (water
   * answers -1), so the split has to be written there as well as in the
   * terrain: a terrain-only channel leaves every land tile on body 0 and the
   * `iStack_2c != iStack_38` compare can never fire.
   */
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 16; ++x) {
      f.map.layer3[y * 16 + x] = (uint8_t)(x < 8 ? 2 : 3);
    }
    f.map.terrain[y * 16 + 8] = 25; /* MAP_OCEAN_INDEX channel */
    f.map.layer3[y * 16 + 8] = 1;   /* open sea body */
  }
  ColonizeColony* c = &f.colonies.colonies[0];
  c->id = 0;
  c->active = true;
  c->nation_id = nation;
  c->x = 3; /* west landmass */
  c->y = 8;
  c->population = 3;
  c->colonist_count = 3;
  c->stock[COLONIZE_CARGO_FOOD] = 8;
  c->building_in_production = -1;
  f.colonies.colony_count = 1;
  f.colonies.next_id = 1;

  const int wid = units_spawn(&f.units, 3, 12, 8); /* east landmass */
  ColonizeUnit* w = units_get(&f.units, wid);
  if (!w) {
    fixture_free(&f);
    return fail("spawn wagon");
  }
  w->nation_id = nation;
  w->moves = 2 * UNITS_MP_PER_TILE;
  w->orders = 0;
  w->col1_origin = 0xff; /* unbound */

  ai_euro_dispatcher_turn(&f.ctx, nation);

  w = units_get(&f.units, wid);
  if (w && w->active) {
    fprintf(stderr, "wagon survived at (%d,%d) origin=%u orders=%d\n", w->x, w->y,
            (unsigned)w->col1_origin, w->orders);
    fixture_free(&f);
    return fail("unbound wagon with no own colony on its landmass must be destroyed");
  }
  fixture_free(&f);
  return 0;
}

/*
 * === Target 4: ai_euro_20e6_delivery_sell_tail =============================
 *
 * Case 4a — the DOS double book plus the UNTAXED treasury credit (raw
 * 2140-2163). FUN_291f_0a2e (= europe_apply_trade_volume) has already
 * credited trade.gold[g] with the TAX-ADJUSTED proceeds and trade.tons[g] /
 * tons2[g] with the amount when the tail then adds euro_price*qty to gold[g]
 * and qty to tons[g] a SECOND time — and the +0x2a treasury credit is single
 * and pays no Crown cut at all.
 *
 * 100 Tools at euro_price 2 with a 50% tax rate therefore lands as (the
 * ledger prices at the nation's OWN byte − 1 = 1, FUN_38fd_0040 on the bound
 * record — not the human's screen, port_bugs.md #1049):
 *   nation gold   += 1*100          = 100   (untaxed, single; tail price is
 *                                            euro_price-1 = DS:0x84bc)
 *   trade.gold[T] += 50 + 100       = 150   (taxed ledger + untaxed tail)
 *   trade.tons[T] += 100 + 100      = 200   (double booked)
 *   trade.tons2[T]+= 100                    (ledger only — the tail never
 *                                            touches +0xfc)
 * A port that "fixed" the double book, or that taxed the treasury credit,
 * fails on the exact numbers.
 *
 * The colony is INLAND so the delivery matrix's coastal gate (raw 2054)
 * rejects it and the tail is the only consumer of the hold.
 */
static int sell_tail_case(bool improved) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  EuropeScreen* eu = calloc(1, sizeof(EuropeScreen));
  if (!eu) {
    fixture_free(&f);
    return fail("alloc europe screen");
  }
  /* Headless market: only the fields europe_apply_trade_volume reads. */
  eu->cargo_count = 16;
  eu->difficulty = 0;
  for (int g = 0; g < 16; ++g) {
    snprintf(eu->cargo[g].name, sizeof(eu->cargo[g].name), "cargo%d", g);
    eu->cargo[g].bid = 1;
    eu->cargo[g].ask = 2;
    eu->cargo[g].volatility = 0;
    eu->cargo[g].attrition = 0;
  }
  eu->bound_nation = 0; /* the screen is the human's, not this nation's */
  f.ctx.europe = eu;

  for (int y = 0; y < 16; ++y) {
    for (int x = 12; x < 16; ++x) {
      f.map.terrain[y * 16 + x] = x == 13 ? 26 : 25; /* High Seas strip, MAP_OCEAN_INDEX */
    }
  }
  ColonizeColony* c = &f.colonies.colonies[0];
  c->id = 0;
  c->active = true;
  c->nation_id = nation;
  c->x = 5; /* inland: raw 2054 coastal gate fails for every neighbour */
  c->y = 4;
  c->population = 3;
  c->colonist_count = 3;
  c->stock[COLONIZE_CARGO_FOOD] = 60;
  c->stock[COLONIZE_CARGO_TOOLS] = 150;
  c->building_in_production = -1;
  f.colonies.colony_count = 1;
  f.colonies.next_id = 1;

  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_TOOLS] = 2;
  f.col1.nation[nation].tax_rate = 50;

  const int ship_id = units_spawn(&f.units, 2, 14, 4);
  ColonizeUnit* ship = units_get(&f.units, ship_id);
  if (!ship) {
    free(eu);
    fixture_free(&f);
    return fail("spawn ship");
  }
  ship->nation_id = nation;
  ship->moves = 4 * UNITS_MP_PER_TILE;
  ship->orders = 0;
  if (units_load_goods(&f.units, ship_id, COLONIZE_CARGO_TOOLS, 100) <= 0) {
    free(eu);
    fixture_free(&f);
    return fail("load tools");
  }
  const uint32_t gold_before = f.col1.nation[nation].gold;

  if (improved) {
    f.col1.player[nation].control = 1; /* computer-run, as ai_euro_improved needs */
    mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  }
  /* 5d04 may recruit before the ship acts; this case measures only the sale. */
  (void)ai_euro_try_ship_trade_haul(&f.ctx, nation, ship);
  mods_campaign_set(0);

  const ColonizeCol1NationTrade* t = &f.col1.nation[nation].trade;
  const uint32_t gold = f.col1.nation[nation].gold;
  if (improved) {
    /* #1901: no sale where the hull stands; it keeps the tools and sails home. */
    const int rc = gold == gold_before && t->tons2[COLONIZE_CARGO_TOOLS] == 0 &&
                       units_hold_amount(&f.units, ship_id, 0) == 100 &&
                       ship->col1_ai_plan == AI_EURO_PLAN_EUROPE_BOUND
                     ? 0
                     : fail("improved hull sold in place or did not sail home");
    free(eu);
    fixture_free(&f);
    return rc;
  }
  if (gold != gold_before + 100u || t->gold[COLONIZE_CARGO_TOOLS] != 150 ||
      t->tons[COLONIZE_CARGO_TOOLS] != 200 || t->tons2[COLONIZE_CARGO_TOOLS] != 100) {
    fprintf(stderr,
            "gold %u->%u (want +100) ledger gold=%d (want 150) tons=%d (want 200) tons2=%d "
            "(want 100)\n",
            (unsigned)gold_before, (unsigned)gold, (int)t->gold[COLONIZE_CARGO_TOOLS],
            (int)t->tons[COLONIZE_CARGO_TOOLS], (int)t->tons2[COLONIZE_CARGO_TOOLS]);
    free(eu);
    fixture_free(&f);
    return fail("sell tail ledgers do not match the DOS double book");
  }
  free(eu);
  fixture_free(&f);
  return 0;
}

static int sell_tail_untaxed_credit_and_double_book(void) {
  return sell_tail_case(false);
}

static int sell_tail_improved_sails_home(void) {
  return sell_tail_case(true);
}

/*
 * Case 4b — the fall-through (raw 2163-2168 → LAB_004393). Once the tail has
 * zeroed holds_occupied the arrival block's own consumer
 * (`capacity == occupied || 1 < occupied → LAB_3fa6`) cannot fire, so the
 * emptied ship reaches the 4393 work-queue peel in the SAME beat.
 *
 * Fixture: one own coastal colony that (a) rejects the Tools delivery because
 * it PRODUCES tools and already holds 150 (raw 2067-2070) and (b) is sitting
 * on 150 Ore, which registers it in the 0a60 pickup queue. So: sell, then
 * sail for that colony's berth with an empty hull.
 */
static int sell_tail_falls_through_to_work_queue(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  f.turn = 9;
  f.col1.head.turn = 9;
  for (int x = 0; x < 16; ++x) {
    f.map.terrain[3 * 16 + x] = 25; /* ocean row: colonies at y=4 are coastal */
  }
  ColonizeColony* rich = &f.colonies.colonies[0];
  rich->id = 0;
  rich->active = true;
  rich->nation_id = nation;
  rich->x = 10;
  rich->y = 4;
  rich->population = 3;
  rich->colonist_count = 3;
  rich->stock[COLONIZE_CARGO_FOOD] = 60;
  rich->stock[COLONIZE_CARGO_TOOLS] = 150; /* > 99 and produced → delivery says no */
  rich->stock[COLONIZE_CARGO_ORE] = 150;   /* the pickup queue's goods */
  rich->cargo_produced_mask = (uint16_t)(1u << COLONIZE_CARGO_TOOLS);
  rich->building_in_production = -1;
  f.colonies.colony_count = 1;
  f.colonies.next_id = 1;

  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_TOOLS] = 2;

  const int ship_id = units_spawn(&f.units, 2, 1, 3); /* far west, berthed nowhere */
  ColonizeUnit* ship = units_get(&f.units, ship_id);
  if (!ship) {
    fixture_free(&f);
    return fail("spawn ship");
  }
  ship->nation_id = nation;
  ship->moves = 4 * UNITS_MP_PER_TILE;
  ship->orders = 0;
  if (units_load_goods(&f.units, ship_id, COLONIZE_CARGO_TOOLS, 100) <= 0) {
    fixture_free(&f);
    return fail("load tools");
  }
  const uint32_t gold_before = f.col1.nation[nation].gold;

  ai_euro_dispatcher_turn(&f.ctx, nation);

  ship = units_get(&f.units, ship_id);
  if (!ship || !ship->active) {
    fixture_free(&f);
    return fail("ship vanished");
  }
  if (ship_goods_holds(ship) != 0 || f.col1.nation[nation].gold != gold_before + 100u) {
    fprintf(stderr, "holds=%d gold %u->%u\n", ship_goods_holds(ship), (unsigned)gold_before,
            (unsigned)f.col1.nation[nation].gold);
    fixture_free(&f);
    return fail("sell tail should have dumped the hold for euro_price gold");
  }
  const int heads_for_rich =
    (units_orders_follow_goto(ship->orders) && ship->goto_x >= 0 &&
     abs(ship->goto_x - 10) <= 1 && abs(ship->goto_y - 4) <= 1) ||
    (abs(ship->x - 10) <= 1 && abs(ship->y - 4) <= 1);
  if (!heads_for_rich) {
    fprintf(stderr, "ship orders=%d pos=(%d,%d) goto=(%d,%d)\n", ship->orders, ship->x, ship->y,
            ship->goto_x, ship->goto_y);
    fixture_free(&f);
    return fail("emptied hull did not fall through to the 4393 work-queue tip");
  }
  fixture_free(&f);
  return 0;
}

/*
 * The AI mover's FUN_5bfb_3180 Indian arm is gated on its tile being land
 * (raw 98648-98672), with no unit-type test: an empty Caravel at sea heads for
 * its own colony's Ore pickup at (10,4), and berthing there meets the unmet
 * village at (11,5) next door.
 */
static int ship_berthing_in_colony_meets_tribe(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  for (int x = 0; x < 16; ++x) {
    f.map.terrain[3 * 16 + x] = 25; /* ocean row: colonies at y=4 are coastal */
  }
  ColonizeColony* c = &f.colonies.colonies[0];
  c->id = 0;
  c->active = true;
  c->nation_id = nation;
  c->x = 10;
  c->y = 4;
  c->population = 3;
  c->colonist_count = 3;
  c->stock[COLONIZE_CARGO_FOOD] = 60;
  c->stock[COLONIZE_CARGO_ORE] = 150; /* the pickup queue's goods */
  c->building_in_production = -1;
  f.colonies.colony_count = 1;
  f.colonies.next_id = 1;
  ColonizeCol1Tribe tribe;
  memset(&tribe, 0, sizeof(tribe));
  tribe.nation_id = 4;
  tribe.x = 11;
  tribe.y = 5;
  tribe.mission = COL1_TRIBE_MISSION_NONE;
  f.col1.tribe = &tribe;
  f.col1.head.tribe_count = 1;
  f.map.layer2[5 * 16 + 11] |= 0x02u;
  f.map.layer3[5 * 16 + 11] = (uint8_t)((f.map.layer3[5 * 16 + 11] & 0x0fu) | 0x40u);

  const int ship_id = units_spawn(&f.units, 2, 8, 3);
  ColonizeUnit* ship = units_get(&f.units, ship_id);
  if (!ship) {
    fixture_free(&f);
    return fail("spawn ship");
  }
  ship->nation_id = nation;
  ship->moves = 4 * UNITS_MP_PER_TILE;
  ship->orders = 0;
  const int met_before = (ai_diplo_read(&f.col1, nation, 4) & COL1_INDIAN_MET_BIT) != 0;

  ai_euro_dispatcher_turn(&f.ctx, nation);

  ship = units_get(&f.units, ship_id);
  const int met_after = (ai_diplo_read(&f.col1, nation, 4) & COL1_INDIAN_MET_BIT) != 0;
  fprintf(stderr, "ship-meets-tribe: ship at (%d,%d), met %d -> %d (want 0 -> 1)\n",
          ship ? ship->x : -1, ship ? ship->y : -1, met_before, met_after);
  f.col1.tribe = NULL;
  f.col1.head.tribe_count = 0;
  fixture_free(&f);
  return (!met_before && met_after) ? 0 : fail("a hull berthed in a colony must meet the tribe");
}

/*
 * Not covered here, and why:
 *
 *   - The stale board-mark sweep itself (ai_euro_20e6_clear_stale_board_marks,
 *     raw 2991-2997). It only bites on a passenger that was put ashore at the
 *     berth EARLIER IN THE SAME ACT, and the arrival block is the first thing
 *     a berthed ship's act runs, so no fixture built from outside ai_euro.c
 *     can stage that ordering: a passenger the fixture boards is still aboard
 *     when the sweep runs (which skips aboard units), and the port's own
 *     unload arms fire after it. Case 1c covers the gate that makes the sweep
 *     matter (10be boards on the mark alone). Reaching the sweep directly
 *     would need a production seam that does not exist today.
 *
 *   - The passenger/goods capacity divergence this file used to only record.
 *     FIXED 2026-09-08 and now asserted inside case 1a: the berth act seeds
 *     its budget from `ai_euro_20e6_ship_hold_budget`, which subtracts the
 *     `0x5238` size of every passenger already in `cargo_ids` on top of the
 *     occupied goods holds. (DOS's `+0x3150` is goods-only — `FUN_15eb_30b8`
 *     bumps it, `317c` decrements it — but DOS re-marks and re-reserves its
 *     passengers on every berth act, so the totals match.)
 */

/* FUN_5952_0000 road-connect run: two own colonies 7 tiles apart in x and
 * level in y on a 16x16 plain. Returns the first colony's tools afterwards
 * (30 = a road was paid, 50 = none), -1 on fixture failure. */
static int road_connect_far_x_tools(int buggy) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) {
    return -1;
  }
  /* The road phantom needs the real @UNIT rows (Pioneer). */
  static ColonizeMsgCatalog names;
  assets_msg_init(&names);
  if (!assets_msg_load_file(&names, "COLONIZE/NAMES.TXT") || !units_load_types(&f.units, &names)) {
    assets_msg_free(&names);
    fixture_free(&f);
    fail("NAMES.TXT unit types");
    return -1;
  }
  f.ctx.names = &names;
  for (size_t i = 0; i < f.map.tile_count; ++i) {
    f.map.terrain[i] = 3;
    f.map.layer3[i] = 0xf1; /* owner none, continent 1 */
  }
  ColonizeColony* a = fx_colony_add(&f.colonies, 1, 2, 8, 3);
  fx_colony_add(&f.colonies, 1, 9, 8, 3);
  /* Raw 93613 reads the census row, which counts both colonies. */
  f.col1.stuff.colony_counts_by_continent[1 * 16 + 1] = 2;
  a->stock[COLONIZE_CARGO_TOOLS] = 50;
  a->improve_timer = 100;
  f.turn = 98; /* 98 % 7 == 0 */
  f.col1.head.turn = 98;
  ai_euro_5952_tools_latch = 1;
  dos_buggy_behavior_set(buggy != 0);
  ai_euro_5952_tools_supply_and_connect(&f.ctx, a);
  dos_buggy_behavior_set(true);
  ai_euro_5952_tools_latch = 0;
  const int tools = a->stock[COLONIZE_CARGO_TOOLS];
  fixture_free(&f);
  assets_msg_free(&names);
  return tools;
}

/* TB-15: fixed, a colony far on one axis is skipped (`||`); DOS still links it. */
static int road_connect_far_one_axis_fixed(void) {
  const int dos = road_connect_far_x_tools(1);
  const int fixed = road_connect_far_x_tools(0);
  if (dos != 30 || fixed != 50) {
    fprintf(stderr, "dos=%d fixed=%d\n", dos, fixed);
    return fail("TB-15: a colony 7 tiles off in x must be skipped only when fixed");
  }
  return 0;
}

/* FUN_5952_035e improve pick on a plain beside a met nation-5 village whose
 * own alarm toward nation 1 (indian[1]) is calm, while indian[5] (the record
 * DOS reads with the unadjusted nation byte) is furious. Returns best plot. */
static int improve_pick_beside_village(int buggy) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) {
    return -2;
  }
  for (size_t i = 0; i < f.map.tile_count; ++i) {
    f.map.terrain[i] = 3;
    f.map.layer3[i] = 0xf1; /* owner none, continent 1 */
    f.map.seen[i] = 0xff;
  }
  ColonizeColony* col = fx_colony_add(&f.colonies, 1, 8, 8, 3);
  col->stock[COLONIZE_CARGO_TOOLS] = 50;
  ai_euro_5952_tools_latch = 1; /* local_16: seeded from the 50 tools */
  col->ai_flags |= COLONIZE_COLONY_AI_WANTS_PIONEER_WORK | COLONIZE_COLONY_AI_WANTS_PIONEER_CLEAR;
  static ColonizeCol1Tribe village;
  memset(&village, 0, sizeof(village));
  village.x = 8;
  village.y = 5;
  village.nation_id = 5;
  village.population = 3;
  f.col1.tribe = &village;
  f.col1.head.tribe_count = 1;
  f.col1.indian[1].tech = 2; /* claim radius 2: the colony's north row */
  f.col1.indian[1].euro_diplo[1] = COL1_INDIAN_MET_BIT;
  f.col1.indian[1].alarm_by_player[1] = 0;
  f.col1.indian[5].alarm_by_player[1] = 100;
  int owner = -1;
  int plot = -1;
  dos_buggy_behavior_set(buggy != 0);
  ai_euro_5952_improve_best_plot(&f.ctx, col, &owner, &plot);
  dos_buggy_behavior_set(true);
  int dx = 0;
  int dy = 0;
  if (plot >= 0) {
    colonies_field_tile_delta(plot, &dx, &dy);
  }
  f.col1.tribe = NULL;
  fixture_free(&f);
  return plot < 0 ? -1 : dy;
}

/* TB-11: fixed, the calm tribe's own alarm penalises its claimed plots, so
 * the pick leaves the north row; DOS reads indian[5] and favours it. */
static int improve_pick_reads_tribe_alarm_fixed(void) {
  const int dos_dy = improve_pick_beside_village(1);
  const int fixed_dy = improve_pick_beside_village(0);
  if (dos_dy != -1 || fixed_dy < 0) {
    return fail("TB-11: the claimed-plot penalty must read the tribe index only when fixed");
  }
  return 0;
}

/* port_bugs.md #1653: the improve arm gates on the tick latch local_16
 * (raw 94403), not the live tools stock. Returns the picked plot. */
static int improve_pick_with(int tools, int latch) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) {
    return -2;
  }
  for (size_t i = 0; i < f.map.tile_count; ++i) {
    f.map.terrain[i] = 3;
    f.map.layer3[i] = 0xf1;
    f.map.seen[i] = 0xff;
  }
  ColonizeColony* col = fx_colony_add(&f.colonies, 1, 8, 8, 3);
  col->stock[COLONIZE_CARGO_TOOLS] = tools;
  col->ai_flags |= COLONIZE_COLONY_AI_WANTS_PIONEER_WORK;
  ai_euro_5952_tools_latch = latch;
  int owner = -1;
  int plot = -1;
  ai_euro_5952_improve_best_plot(&f.ctx, col, &owner, &plot);
  ai_euro_5952_tools_latch = 0;
  fixture_free(&f);
  return plot;
}

static int improve_gate_reads_tools_latch(void) {
  if (improve_pick_with(0, 1) < 0) {
    return fail("latch set, tools taken by the equip arm: DOS still improves");
  }
  if (improve_pick_with(50, 0) >= 0) {
    return fail("latch clear: no improve even with 50 tools in stock");
  }
  return 0;
}

/* #1936: an improved colony posts no Pioneer job once its ring holds as many
 * plowed, roaded or posted plots as it has colonists. */
static int improved_plot_cap_is_population(void) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) {
    return 1;
  }
  for (size_t i = 0; i < f.map.tile_count; ++i) {
    f.map.terrain[i] = 3;
    f.map.layer3[i] = 0xf1;
    f.map.seen[i] = 0xff;
  }
  ColonizeColony* col = fx_colony_add(&f.colonies, 1, 8, 8, 3);
  col->ai_flags |= COLONIZE_COLONY_AI_WANTS_PIONEER_WORK;
  f.col1.player[1].control = 1;
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  ai_euro_pjob_reset();
  map_tile_set_plowed(&f.map, 7, 7, true);
  map_tile_set_road(&f.map, 9, 9, true);
  map_tile_set_plowed(&f.map, 8, 8, true); /* the centre: nothing to post there */
  int owner = -1;
  int plot = -1;
  ai_euro_5952_improve_best_plot(&f.ctx, col, &owner, &plot);
  int posted = 0;
  for (int y = 7; y <= 9; ++y) {
    for (int x = 7; x <= 9; ++x) {
      posted += ai_euro_pjob_listed(1, x, y);
    }
  }
  int rc = posted == 1 ? 0 : fail("two improved plots, pop 3: one job expected");
  ai_euro_5952_improve_best_plot(&f.ctx, col, &owner, &plot);
  posted = 0;
  for (int y = 7; y <= 9; ++y) {
    for (int x = 7; x <= 9; ++x) {
      posted += ai_euro_pjob_listed(1, x, y);
    }
  }
  if (rc == 0 && posted != 1) {
    rc = fail("cap reached: a second job was posted");
  }
  ai_euro_pjob_reset();
  mods_campaign_set(0);
  fixture_free(&f);
  return rc;
}

/* An improved colony clears a forest centre first, then plows it; a forest
 * centre with a special resource stays. Whether a job (a clear on forest, a
 * plow on cleared land) is posted on the centre of a colony at (x, y) on
 * forested prairie, cleared prairie when `cleared`. */
static int improved_centre_job_at(int x, int y, bool cleared) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) {
    return -1;
  }
  for (size_t i = 0; i < f.map.tile_count; ++i) {
    f.map.terrain[i] = cleared ? 3 : 3 | 8;
    f.map.layer3[i] = 0xf1;
    f.map.seen[i] = 0xff;
  }
  ColonizeColony* col = fx_colony_add(&f.colonies, 1, x, y, 3);
  col->ai_flags |= COLONIZE_COLONY_AI_WANTS_PIONEER_WORK;
  f.col1.player[1].control = 1;
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  ai_euro_pjob_reset();
  int owner = -1;
  int plot = -1;
  ai_euro_5952_improve_best_plot(&f.ctx, col, &owner, &plot);
  const int kind = ai_euro_pjob_listed(1, x, y);
  ai_euro_pjob_reset();
  mods_campaign_set(0);
  fixture_free(&f);
  return kind;
}

static int improved_clears_centre_unless_special(void) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) {
    return 1;
  }
  for (size_t i = 0; i < f.map.tile_count; ++i) {
    f.map.terrain[i] = 3 | 8;
  }
  int plain_x = -1, plain_y = -1, res_x = -1, res_y = -1;
  for (int y = 4; y < 12; ++y) {
    for (int x = 4; x < 12; ++x) {
      if (map_dos_resource_at(&f.map, x, y) != -1) {
        res_x = x, res_y = y;
      } else {
        plain_x = x, plain_y = y;
      }
    }
  }
  fixture_free(&f);
  if (plain_x < 0 || res_x < 0) {
    return fail("fixture: want a forest tile with and one without a special");
  }
  if (improved_centre_job_at(plain_x, plain_y, false) != 1) {
    return fail("forest centre: want a clear posted");
  }
  if (improved_centre_job_at(plain_x, plain_y, true) != 1) {
    return fail("cleared centre: want a plow posted");
  }
  if (improved_centre_job_at(res_x, res_y, false) != 0) {
    return fail("forest centre with a special: no clear");
  }
  return 0;
}

/* #1907: an improved colony ringed by plowed plains posts no road there (it
 * pays nothing); the one forest plot gets the road. The connect check sees a
 * road chain and refuses a parallel one. */
static int improved_road_only_where_it_pays(void) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) {
    return 1;
  }
  for (size_t i = 0; i < f.map.tile_count; ++i) {
    f.map.terrain[i] = 3;
    f.map.layer3[i] = 0xf1;
    f.map.seen[i] = 0xff;
  }
  for (int y = 6; y <= 10; ++y) {
    for (int x = 6; x <= 10; ++x) {
      map_tile_set_plowed(&f.map, x, y, true);
    }
  }
  ColonizeColony* col = fx_colony_add(&f.colonies, 1, 8, 8, 3);
  col->population = 9; /* room under the #1936 plot cap */
  col->ai_flags |= COLONIZE_COLONY_AI_WANTS_PIONEER_WORK;
  f.col1.player[1].control = 1;
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  ai_euro_pjob_reset();
  int owner = -1;
  int plot = -1;
  ai_euro_5952_improve_best_plot(&f.ctx, col, &owner, &plot);
  int rc = 0;
  for (int y = 7; y <= 9 && rc == 0; ++y) {
    for (int x = 7; x <= 9; ++x) {
      if (ai_euro_pjob_listed(1, x, y)) {
        rc = fail("road posted on a plowed plain");
        break;
      }
    }
  }
  map_tile_set_plowed(&f.map, 8, 7, false);
  f.map.terrain[7 * f.map.width + 8] = 11; /* forest class */
  ai_euro_5952_improve_best_plot(&f.ctx, col, &owner, &plot);
  if (rc == 0 && !ai_euro_pjob_listed(1, 8, 7)) {
    rc = fail("forest plot got no road");
  }
  map_tile_set_road(&f.map, 9, 8, true);
  map_tile_set_road(&f.map, 10, 9, true);
  map_tile_set_road(&f.map, 11, 9, true);
  map_tile_set_road(&f.map, 12, 8, true);
  map_tile_set_road(&f.map, 13, 8, true);
  if (rc == 0 && !ai_euro_road_linked(&f.map, 8, 8, 13, 8)) {
    rc = fail("bent road chain not seen as a link");
  }
  map_tile_set_road(&f.map, 11, 9, false);
  if (rc == 0 && ai_euro_road_linked(&f.map, 8, 8, 13, 8)) {
    rc = fail("broken chain seen as a link");
  }
  ai_euro_pjob_reset();
  mods_campaign_set(0);
  fixture_free(&f);
  return rc;
}

/* port_bugs.md #1654: FUN_4cc6_0356 keeps `<=`, so the last of two
 * equidistant villages wins, and the hit binds DS:0x8d52. */
static int nearest_village_last_tie_wins(void) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) {
    return 1;
  }
  static ColonizeCol1Tribe v[2];
  memset(v, 0, sizeof v);
  v[0].x = 6;
  v[0].y = 8;
  v[0].nation_id = 5;
  v[1].x = 10;
  v[1].y = 8;
  v[1].nation_id = 7;
  f.col1.tribe = v;
  f.col1.head.tribe_count = 2;
  g_colonies_bound_tribe = -1;
  int d = -1;
  const int vi = ai_euro_20e6_nearest_village(&f.ctx, 8, 8, &d);
  const int bound = g_colonies_bound_tribe;
  g_colonies_bound_tribe = -1;
  f.col1.tribe = NULL;
  fixture_free(&f);
  if (vi != 1 || d != 2 || bound != 3) {
    fprintf(stderr, "vi=%d d=%d bound=%d\n", vi, d, bound);
    return fail("tie: the last village wins and binds its tribe");
  }
  return 0;
}

static const TestCase k_cases[] = {
    {"nearest_village_last_tie_wins", nearest_village_last_tie_wins},
    {"improve_pick_reads_tribe_alarm_fixed", improve_pick_reads_tribe_alarm_fixed},
    {"improve_gate_reads_tools_latch", improve_gate_reads_tools_latch},
    {"improved_road_only_where_it_pays", improved_road_only_where_it_pays},
    {"improved_plot_cap_is_population", improved_plot_cap_is_population},
    {"improved_clears_centre_unless_special", improved_clears_centre_unless_special},
    {"road_connect_far_one_axis_fixed", road_connect_far_one_axis_fixed},
    {"assemble_boards_whole_reserved_hull", assemble_boards_whole_reserved_hull},
    {"assemble_ignores_empty_hold_sentinel", assemble_ignores_empty_hold_sentinel},
    {"assemble_refuses_oversize_passenger", assemble_refuses_oversize_passenger},
    {"assemble_ignores_unmarked_stack_member", assemble_ignores_unmarked_stack_member},
    {"wagon_binds_and_parks_at_own_colony", wagon_binds_and_parks_at_own_colony},
    {"wagon_walks_home_to_bound_colony", wagon_walks_home_to_bound_colony},
    {"wagon_off_landmass_is_destroyed", wagon_off_landmass_is_destroyed},
    {"sell_tail_untaxed_credit_and_double_book", sell_tail_untaxed_credit_and_double_book},
    {"sell_tail_improved_sails_home", sell_tail_improved_sails_home},
    {"sell_tail_falls_through_to_work_queue", sell_tail_falls_through_to_work_queue},
    {"ship_berthing_in_colony_meets_tribe", ship_berthing_in_colony_meets_tribe},
};

TEST_MAIN(k_cases)
