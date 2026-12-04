/* Smoke: FUN_521d_20e6 land arms — patrol return + 8-dir wander step. */
/* setenv/unsetenv (the AI_20E6_SHIP_DUMP kill-switch case) are POSIX. */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "../common/test_catalogs.h"
#include "../common/ai_fixture.h"
#include "core/ai.h"
#include "core/ai_contact.h"
#include "core/ai_diplo.h"
#include "core/ai_euro.h"
#include "core/ai_euro_internal.h"
#include "core/founding_fathers.h"
#include "core/ai_goals.h"
#include "core/ai_internal.h"
#include "core/ai_popup.h"
#include "core/assets.h"
#include "core/col1_save.h"
#include "core/col1_stuff_census.h"
#include "core/colony.h"
#include "core/dos_rng.h"
#include "core/dos_buggy.h"
#include "core/map.h"
#include "core/mods.h"
#include "core/runtime_ext.h"
#include "core/turn.h"
#include "core/units.h"
#include "core/combat_analysis.h"
#include "core/combat_strength.h"
#include "core/units_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../common/test_runner.h"

#define TEST_NAME "unit_ai_euro_20e6"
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

static int fixture_init(Fixture* f, int nation) {
  memset(f, 0, sizeof(*f));
  /* This file builds its own Fixture per case rather than going through
   * tests/common/ai_fixture.h, so it must reset ai_goals.c's own
   * per-nation statics (s_goals/s_work/s_inv/s_plan, all keyed by
   * `nation`) itself. All cases here use nation=1, so without this an
   * earlier case's queued goal/work-slot state for nation 1 survives
   * into the next case and can steer its AI dispatcher call down a
   * different arm than the one under test. Root-caused via
   * COLONIZE_TEST_SHUFFLE=1: unit_wagon_errand_dead_end_destroyed run
   * immediately before unit_patrol_returns_to_colony made the PATROL arm
   * fall through to wander/ring-hop instead of heading the soldier home.
   * ai_euro_reset()/units_reset_state()/turn_reset()/ai_native_reset()
   * do NOT touch ai_goals.c's statics; ai_goals_reset() is the one call
   * that does. */
  ai_goals_reset();
  ai_euro_reset(); /* DS:0x9456 census snapshot (ai_euro_s_9456) among others */
  if (!fx_map_alloc(&f->map, 16, 16, 2, true)) {
    return fail("alloc map");
  }
  units_reset(&f->units);
  f->units.type_count = 4;
  snprintf(f->units.types[0].name, sizeof(f->units.types[0].name), "Free Colonist");
  f->units.types[0].movement = 1;
  f->units.types[0].domain = COLONIZE_UNIT_DOMAIN_LAND;
  snprintf(f->units.types[1].name, sizeof(f->units.types[1].name), "Soldier");
  f->units.types[1].movement = 1;
  f->units.types[1].attack = 2;
  f->units.types[1].defense = 2;
  f->units.types[1].domain = COLONIZE_UNIT_DOMAIN_LAND;
  snprintf(f->units.types[2].name, sizeof(f->units.types[2].name), "Caravel");
  f->units.types[2].movement = 4;
  f->units.types[2].cargo = 2;
  f->units.types[2].domain = COLONIZE_UNIT_DOMAIN_SEA;
  snprintf(f->units.types[3].name, sizeof(f->units.types[3].name), "Wagon Train");
  f->units.types[3].movement = 2;
  f->units.types[3].cargo = 2;
  f->units.types[3].domain = COLONIZE_UNIT_DOMAIN_LAND;
  colonies_init(&f->colonies);
  col1_save_init(&f->col1);
  memset(f->col1.nation, 0, sizeof(f->col1.nation));
  memset(f->col1.head.nation_relation, 0, sizeof(f->col1.head.nation_relation));
  for (int i = 0; i < 4; ++i) {
    f->col1.player[i].control = 0;
    f->col1.player[i].diplomacy = 0;
  }
  f->col1.nation[nation].gold = 300;
  dos_rng_seed(&f->rng, 100);
  f->turn = 5;
  f->year = 1500;
  f->ctx.messages = test_game_txt();
  f->ctx.names = test_names_txt();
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

/* Truthful census ship count for fixtures whose nation owns a ship (the
 * blank-census "no ships" reading otherwise trips the live 5d04 no-ships
 * gold floor). Minimal on purpose: with fixture gold < 1000 the 5c3c
 * ship-buy ladder can't afford anything, blank-census cargo_short blocks
 * the recruit-slot buy, and ship_cargo_totals==0 blocks the Artillery dock
 * buy — so this one census byte changes nothing else (including the DOS
 * RNG draw order). */
static void quiet_5d04_planner(Fixture* f, int nation) {
  f->col1.stuff.ship_counts[nation] = 1;
}

/* FUN_4962_0018 census for `nation`, as its last end-of-turn slot left it:
 * the 0a60 stance writer reads these tables, not live recounts. */
static void seed_census(Fixture* f, int nation) {
  const ColonizeWorld w = world_from_turn_ctx(&f->ctx);
  col1_stuff_census_4962_w(&w, &f->col1.stuff, nation);
}

static int cheb(int ax, int ay, int bx, int by) {
  const int dx = ax > bx ? ax - bx : bx - ax;
  const int dy = ay > by ? ay - by : by - ay;
  return dx > dy ? dx : dy;
}

/*
 * No colonies, peace, idle Veteran Soldier: DOS falls through every arm to the
 * 8-direction wander scorer (LAB_521d_4d2e) and commits ONE adjacent tile
 * (epilogue unit+0x314c=0xc). The old placeholder walked "2 tiles west".
 */
static int unit_wander_step_is_adjacent(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  quiet_5d04_planner(&f, nation);
  const int sid = units_spawn(&f.units, 1, 8, 8);
  ColonizeUnit* s = units_get(&f.units, sid);
  if (!s) {
    fixture_free(&f);
    return fail("spawn soldier");
  }
  s->nation_id = nation;
  /* Raw 88500: a veteran stays in the combat role rather than the
   * explorer ring-hop arm. The fixture tests the adjacent wander commit. */
  s->profession = UNITS_JOB_SOLDIER;
  s->moves = 1 * UNITS_MP_PER_TILE;
  s->orders = 0;

  ai_euro_dispatcher_turn(&f.ctx, nation);

  s = units_get(&f.units, sid);
  if (!s || !s->active) {
    fixture_free(&f);
    return fail("soldier vanished");
  }
  if (cheb(s->x, s->y, 8, 8) > 1) {
    fixture_free(&f);
    return fail("wander moved more than one tile");
  }
  if (units_orders_follow_goto(s->orders) && s->goto_x < 200 && cheb(s->goto_x, s->goto_y, 8, 8) > 1) {
    fprintf(stderr, "goto=(%d,%d)\n", s->goto_x, s->goto_y);
    fixture_free(&f);
    return fail("wander goto not adjacent to start");
  }
  fixture_free(&f);
  return 0;
}

/*
 * One own colony, G stance 0 on its continent (no pressure, cap reached on
 * a zero-tally synthetic map), idle Soldier 4 tiles away: LAB_521d_277a
 * SCOUT/PATROL arm sends a combat unit back to its bound colony.
 */
static int unit_patrol_returns_to_colony(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  ColonizeColony* own = &f.colonies.colonies[0];
  own->id = 0;
  own->active = true;
  own->nation_id = nation;
  own->x = 4;
  own->y = 4;
  own->population = 3;
  own->colonist_count = 3;
  own->stock[COLONIZE_CARGO_FOOD] = 60;
  own->building_in_production = -1;
  f.colonies.colony_count = 1;
  f.colonies.next_id = 1;

  const int sid = units_spawn(&f.units, 1, 8, 8);
  ColonizeUnit* s = units_get(&f.units, sid);
  if (!s) {
    fixture_free(&f);
    return fail("spawn soldier");
  }
  s->nation_id = nation;
  s->moves = 1 * UNITS_MP_PER_TILE;
  s->orders = 0;
  const int before = cheb(8, 8, 4, 4);
  seed_census(&f, nation);

  ai_euro_dispatcher_turn(&f.ctx, nation);

  s = units_get(&f.units, sid);
  if (!s || !s->active) {
    fixture_free(&f);
    return fail("soldier vanished");
  }
  const int after = cheb(s->x, s->y, 4, 4);
  const int goto_home = units_orders_follow_goto(s->orders) && s->goto_x == 4 && s->goto_y == 4;
  if (!(after < before || goto_home)) {
    fprintf(stderr, "pos=(%d,%d) orders=%d goto=(%d,%d)\n", s->x, s->y, s->orders, s->goto_x, s->goto_y);
    fixture_free(&f);
    return fail("patrol arm did not head home");
  }
  fixture_free(&f);
  return 0;
}

/*
 * port_bugs.md #1656: the surplus recall arm (OVL14 0x4bc4-0x4c04) has no
 * owner test, so a Soldier still bound (+0x314a) to a colony a rival took is
 * recalled into it: plan 'W', goal = the colony, bit 0x04 cleared, quota -1.
 */
static int unit_surplus_recall_ignores_colony_owner(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  ColonizeColony* lost = &f.colonies.colonies[0];
  lost->id = 0;
  lost->active = true;
  lost->nation_id = 2; /* captured by a rival */
  lost->x = 4;
  lost->y = 4;
  lost->population = 3;
  lost->colonist_count = 3;
  lost->stock[COLONIZE_CARGO_FOOD] = 60;
  lost->building_in_production = -1;
  lost->ai_flags |= COLONIZE_COLONY_AI_MILITARY_SURPLUS;
  lost->garrison_quota = 1;
  f.colonies.colony_count = 1;
  f.colonies.next_id = 1;

  const int sid = units_spawn(&f.units, 1, 10, 10);
  ColonizeUnit* s = units_get(&f.units, sid);
  if (!s) {
    fixture_free(&f);
    return fail("spawn soldier");
  }
  s->nation_id = nation;
  s->moves = 1 * UNITS_MP_PER_TILE;
  s->orders = 0;
  s->col1_origin = 0;
  seed_census(&f, nation);

  ai_euro_dispatcher_turn(&f.ctx, nation);

  s = units_get(&f.units, sid);
  const int ok = s && s->active && s->col1_ai_plan == 0x57 &&
                 (lost->ai_flags & COLONIZE_COLONY_AI_MILITARY_SURPLUS) == 0 &&
                 lost->garrison_quota == 0;
  if (!ok) {
    if (s) {
      fprintf(stderr, "pos=(%d,%d) orders=%d plan=%d goto=(%d,%d) flags=%x quota=%d\n", s->x, s->y,
              s->orders, s->col1_ai_plan, s->goto_x, s->goto_y, lost->ai_flags, lost->garrison_quota);
    }
    fixture_free(&f);
    return fail("bound soldier not recalled into the captured colony");
  }
  fixture_free(&f);
  return 0;
}

/*
 * port_bugs.md #493: DOS re-enters FUN_521d_20e6 for a unit that already carries
 * a goto. The gate at raw 90551 is
 *   if (unit+0x3149 == 0 || unit+0x314c != 0x0b) call 20e6
 * — "no MP spent yet this turn" OR "not on a goto" — and 20e6's own early
 * bail (raw 88395-88398) lets orders 0x0b through. The port used to call the
 * gate only when the unit had no goto, so a Scout that had once been given an
 * AI_MOVE course never re-scored again; the invented scout arm existed to
 * paper over that. A Scout standing on its own stale goto at a full
 * allotment must re-enter the gate and get a fresh course.
 */
static int unit_stale_goto_rescored_at_full_mp(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  f.units.type_count = 5;
  snprintf(f.units.types[4].name, sizeof(f.units.types[4].name), "Scout");
  f.units.types[4].movement = 4;
  f.units.types[4].attack = 1;
  f.units.types[4].defense = 1;
  f.units.types[4].domain = COLONIZE_UNIT_DOMAIN_LAND;

  const int sid = units_spawn(&f.units, 4, 8, 8);
  ColonizeUnit* s = units_get(&f.units, sid);
  if (!s) {
    fixture_free(&f);
    return fail("spawn scout");
  }
  s->nation_id = nation;
  s->moves = 4 * UNITS_MP_PER_TILE;
  /* Arrived on an earlier course: orders still say goto, target == own tile. */
  s->orders = UNITS_ORDER_AI_MOVE;
  s->goto_x = 8;
  s->goto_y = 8;

  ai_euro_dispatcher_turn(&f.ctx, nation);

  s = units_get(&f.units, sid);
  if (!s || !s->active) {
    fixture_free(&f);
    return fail("scout vanished");
  }
  const int moved = s->x != 8 || s->y != 8;
  const int re_aimed =
    units_orders_follow_goto(s->orders) && (s->goto_x != 8 || s->goto_y != 8) &&
    s->goto_x < 200;
  if (!moved && !re_aimed) {
    fprintf(stderr, "pos=(%d,%d) orders=%d goto=(%d,%d)\n", s->x, s->y, s->orders, s->goto_x,
            s->goto_y);
    fixture_free(&f);
    return fail("stale goto at full MP must re-enter the 20e6 gate");
  }
  fixture_free(&f);
  return 0;
}

/*
 * port_bugs.md #494: the 20e6 type-5 band carries no war term. Its pre-gate (raw
 * 88514-88530), patrol 0x56 arm (raw 89047-89059) and village 0x4c arm (raw
 * 89064-89068) read the G-table, continent ids and the village record, never
 * a per-peer relation byte. The port had Scouts in ai_euro_is_land_war_hunter,
 * so at war they skipped the gate entirely and ran the combat hunt arm; a
 * Scout beside an unvisited village never spoke to the chief. At war with a
 * Euro peer, the village arm must still fire.
 */
/* Returns 1 when the Scout scouted the village, 0 when not, -1 on fixture
 * failure. *entered: the arm fired (plan 0x4c, or an angry chief killed the
 * Scout before it scouted). revisit: clear the scouted bit after the first
 * turn (a CHIEFBORED outcome leaves it clear) and run a second turn. */
static int scout_village_visit_ex(int alarm, int* entered, bool revisit) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  /* DOS type 5: FUN_4d56_4528 switches on the raw type byte. */
  f.units.type_count = 6;
  snprintf(f.units.types[5].name, sizeof(f.units.types[5].name), "Scout");
  f.units.types[5].movement = 4;
  f.units.types[5].attack = 1;
  f.units.types[5].defense = 1;
  f.units.types[5].domain = COLONIZE_UNIT_DOMAIN_LAND;

  ColonizeColony* own = &f.colonies.colonies[0];
  own->id = 0;
  own->active = true;
  own->nation_id = nation;
  own->x = 3;
  own->y = 3;
  own->population = 3;
  own->colonist_count = 3;
  own->stock[COLONIZE_CARGO_FOOD] = 60;
  own->building_in_production = -1;
  f.colonies.colony_count = 1;
  f.colonies.next_id = 1;

  static ColonizeCol1Tribe tribe;
  memset(&tribe, 0, sizeof(tribe));
  tribe.x = 9;
  tribe.y = 8;
  tribe.nation_id = 4;
  tribe.population = 5;
  f.col1.tribe = &tribe;
  f.col1.head.tribe_count = 1;
  f.col1.indian[0].euro_diplo[nation] = 1;
  f.col1.indian[0].alarm_by_player[nation] = (int16_t)alarm;

  /* Euro peer war — the term the port used to let short-circuit the gate. */
  ai_diplo_declare_war(&f.col1, nation, 0);
  /* AI-controlled: FUN_4d56_4528 runs the non-human Scout arm on the step. */
  f.col1.player[nation].control = 1;

  const int sid = units_spawn(&f.units, 5, 8, 8);
  ColonizeUnit* s = units_get(&f.units, sid);
  if (!s) {
    f.col1.tribe = NULL;
    fixture_free(&f);
    fail("spawn scout");
    return -1;
  }
  s->nation_id = nation;
  s->moves = 4 * UNITS_MP_PER_TILE;
  s->orders = 0;

  ai_euro_dispatcher_turn(&f.ctx, nation);
  if (revisit) {
    tribe.state.scouted = 0;
    s = units_get(&f.units, sid);
    if (s) {
      s->moves = 4 * UNITS_MP_PER_TILE;
      s->orders = 0;
      s->col1_ai_plan = 0;
    }
    ai_euro_dispatcher_turn(&f.ctx, nation);
  }

  const int visited = tribe.state.scouted != 0;
  s = units_get(&f.units, sid);
  *entered = !s || !s->active || s->col1_ai_plan == 0x4c;
  f.col1.tribe = NULL;
  if (!visited) {
    s = units_get(&f.units, sid);
    fprintf(stderr, "scout pos=(%d,%d) orders=%d\n", s ? s->x : -1, s ? s->y : -1,
            s ? s->orders : -1);
  }
  fixture_free(&f);
  return visited;
}

/* FUN_1427_0d38 walks the DOS tile chain, which holds a ship's passengers
 * beside it: the 20e6 / 0a60 / 5952 stack counts include them. */
static int unit_tile_chain_counts_passengers(void) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) {
    return 1;
  }
  const int ship_id = units_spawn(&f.units, 2, 14, 8);
  const int pax_id = units_spawn_allow_stack(&f.units, 0, 14, 8);
  (void)units_spawn_allow_stack(&f.units, 0, 14, 8);
  const int sol_id = units_spawn_allow_stack(&f.units, 1, 14, 8);
  if (ship_id < 0 || pax_id < 0 || sol_id < 0 || !units_board_stacked(&f.units, pax_id, ship_id) ||
      !units_board_stacked(&f.units, sol_id, ship_id)) {
    fixture_free(&f);
    return fail("spawn/board");
  }
  const int chain = units_tile_chain_count(&f.units, 14, 8);
  const int on_map = units_count_at(&f.units, 14, 8);
  /* 0d38 opcode 0xa counts the Soldier riding the ship (#1642). */
  const int military = units_military_count_at(&f.units, 14, 8);
  fixture_free(&f);
  if (chain != 4 || on_map != 2 || military != 1) {
    fprintf(stderr, "chain=%d (want 4) on_map=%d (want 2) military=%d (want 1)\n", chain, on_map,
            military);
    return fail("tile chain must count the ship's passengers");
  }
  return 0;
}

static int scout_village_visit(int alarm, int* entered) {
  return scout_village_visit_ex(alarm, entered, false);
}

/* FUN_521d_20e6 raw 89064-89068 has no per-(village, nation) latch: a chief
 * that left the scouted bit clear is asked again on the next turn. */
static int unit_scout_revisits_unscouted_village(void) {
  int entered = 0;
  if (scout_village_visit_ex(0, &entered, true) < 0) {
    return 1;
  }
  if (!entered) {
    return fail("a still-unscouted village must re-fire the 0x4c arm");
  }
  return 0;
}

static int unit_scout_visits_village_at_war(void) {
  int entered = 0;
  const int visited = scout_village_visit(0, &entered);
  if (visited < 0) {
    return 1;
  }
  if (!visited) {
    return fail("war must not divert the type-5 village arm");
  }
  return 0;
}

/* TB-26: an angry tribe (raw alarm >= 0x19) turns the Scout away when fixed;
 * DOS compares the alarm quartile and visits anyway. */
static int unit_scout_angry_village_fixed(void) {
  int dos = 0;
  int fixed = 0;
  const int r1 = scout_village_visit(30, &dos);
  dos_buggy_behavior_set(false);
  const int r2 = scout_village_visit(30, &fixed);
  dos_buggy_behavior_set(true);
  if (r1 < 0 || r2 < 0) {
    return 1;
  }
  if (dos != 1 || fixed != 0) {
    fprintf(stderr, "dos=%d fixed=%d\n", dos, fixed);
    return fail("TB-26: angry tribe must block the Scout only when fixed");
  }
  return 0;
}

/*
 * Ring-hop latch (unit+0x3155/+0x3156, raw 2416-2458): explorer on a big
 * landlocked plain — the ring scan finds no coastal site (best_nib 0), so
 * the hop arm rolls a ring20 slot and commits a 4-tiles-out goto (Chebyshev
 * 4 or 8 from the start, every slot in bounds on 32x32 from the centre).
 */
static int unit_ring_hop_commits_far_goto(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  /* Rebuild as 32x32 all-plains. */
  fixture_free(&f);
  if (!fx_map_alloc(&f.map, 32, 32, 2, true)) {
    return fail("alloc big map");
  }
  const int sid = units_spawn(&f.units, 1, 16, 16);
  ColonizeUnit* s = units_get(&f.units, sid);
  if (!s) {
    fixture_free(&f);
    return fail("spawn soldier");
  }
  s->nation_id = nation;
  s->moves = 1 * UNITS_MP_PER_TILE;
  s->orders = 0;

  ai_euro_dispatcher_turn(&f.ctx, nation);

  s = units_get(&f.units, sid);
  if (!s || !s->active) {
    fixture_free(&f);
    return fail("hop soldier vanished");
  }
  if (!units_orders_follow_goto(s->orders) || s->goto_x >= 200) {
    fprintf(stderr, "pos=(%d,%d) orders=%d\n", s->x, s->y, s->orders);
    fixture_free(&f);
    return fail("ring hop set no goto");
  }
  const int d = cheb(s->goto_x, s->goto_y, 16, 16);
  if (d != 4 && d != 8) {
    fprintf(stderr, "goto=(%d,%d) cheb=%d\n", s->goto_x, s->goto_y, d);
    fixture_free(&f);
    return fail("ring hop goto not 4 tiles out");
  }
  fixture_free(&f);
  return 0;
}

/*
 * Arm order in 20e6: the explorer ring hop (md:2416-2458) runs before the
 * surplus recall 'W' (OVL14 0x4bc4-0x4c26). An explorer bound to a colony
 * that flags surplus takes the hop and leaves the flag and quota alone.
 */
static int unit_ring_hop_wins_over_surplus_recall(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  fixture_free(&f);
  if (!fx_map_alloc(&f.map, 32, 32, 2, true)) {
    return fail("alloc big map");
  }
  ColonizeColony* c = &f.colonies.colonies[0];
  c->id = 0;
  c->active = true;
  c->nation_id = 2; /* a rival's: no own colony, so the soldier explores */
  c->x = 16;
  c->y = 26;
  c->population = 3;
  c->colonist_count = 3;
  c->building_in_production = -1;
  c->ai_flags |= COLONIZE_COLONY_AI_MILITARY_SURPLUS;
  c->garrison_quota = 1;
  f.colonies.colony_count = 1;
  f.colonies.next_id = 1;
  const int sid = units_spawn(&f.units, 1, 16, 16);
  ColonizeUnit* s = units_get(&f.units, sid);
  if (!s) {
    fixture_free(&f);
    return fail("spawn soldier");
  }
  s->nation_id = nation;
  s->moves = 1 * UNITS_MP_PER_TILE;
  s->orders = 0;
  s->col1_origin = 0;

  ai_euro_dispatcher_turn(&f.ctx, nation);

  s = units_get(&f.units, sid);
  const int d = s ? cheb(s->goto_x, s->goto_y, 16, 16) : -1;
  const int ok = s && s->active && s->col1_ai_plan != 0x57 && (d == 4 || d == 8) &&
                 (c->ai_flags & COLONIZE_COLONY_AI_MILITARY_SURPLUS) != 0 &&
                 c->garrison_quota == 1;
  if (!ok) {
    if (s) {
      fprintf(stderr, "plan=%d goto=(%d,%d) cheb=%d flags=%x quota=%d\n", s->col1_ai_plan,
              s->goto_x, s->goto_y, d, c->ai_flags, c->garrison_quota);
    }
    fixture_free(&f);
    return fail("explorer took the surplus recall instead of the ring hop");
  }
  fixture_free(&f);
  return 0;
}

/* 20e6 uses two distinct reads of DS:0x9faa: far probes require byte zero,
 * while the ring-hop gate tests only bits 1/2 (raw 88877). */
static int unit_ring_hop_coarse_mask_ignores_unit_bit(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  const int uid = units_spawn(&f.units, 1, 8, 8);
  ColonizeUnit* u = units_get(&f.units, uid);
  if (!u) {
    fixture_free(&f);
    return fail("spawn coarse-mask unit");
  }
  u->nation_id = nation;
  u->type_index = 13; /* ship: FUN_281f_0b28 false, coarse stamp 1 */
  ai_coarse_fog_euro_restamp(&f.units, &f.colonies, &f.map, nation);
  if (ai_coarse_fog_explore_unseen(8, 8) || !ai_coarse_fog_ring_hop_open(8, 8)) {
    fixture_free(&f);
    return fail("unit bit must block far probe but allow ring hop");
  }
  const int pax_id = units_spawn_allow_stack(&f.units, 1, 8, 8);
  ColonizeUnit* pax = units_get(&f.units, pax_id);
  if (!pax) {
    fixture_free(&f);
    return fail("spawn coarse-mask passenger");
  }
  pax->nation_id = nation;
  pax->type_index = 1;
  pax->aboard_ship_id = uid;
  ai_coarse_fog_euro_restamp(&f.units, &f.colonies, &f.map, nation);
  if (ai_coarse_fog_ring_hop_open(8, 8)) {
    fixture_free(&f);
    return fail("aboard profession unit must contribute its DOS coarse stamp");
  }
  units_despawn(&f.units, pax_id);
  u->type_index = 1; /* Soldier: profession slot, coarse stamp 5 */
  ai_coarse_fog_euro_restamp(&f.units, &f.colonies, &f.map, nation);
  if (ai_coarse_fog_ring_hop_open(8, 8)) {
    fixture_free(&f);
    return fail("profession-carrying unit must block ring hop");
  }
  u->type_index = 13;
  f.colonies.colonies[0].active = true;
  f.colonies.colonies[0].nation_id = nation;
  f.colonies.colonies[0].x = 9;
  f.colonies.colonies[0].y = 9;
  ai_coarse_fog_euro_restamp(&f.units, &f.colonies, &f.map, nation);
  if (ai_coarse_fog_ring_hop_open(8, 8)) {
    fixture_free(&f);
    return fail("colony bit must block ring hop");
  }
  /* raw 87555: a unit off the FUN_281f_0302 inset stamps nothing (#1634). */
  u->x = 0;
  u->y = 4;
  ai_coarse_fog_euro_restamp(&f.units, &f.colonies, &f.map, nation);
  if (!ai_coarse_fog_explore_unseen(0, 4)) {
    fixture_free(&f);
    return fail("rim unit must not stamp the coarse plane");
  }
  fixture_free(&f);
  return 0;
}

/*
 * LAB_521d_2912 entry, raw 89081 (asm viceroy_overlays.asm:135013-135020):
 * an explorer reaching a tile calls `001c(nation, code 6, x, y, radius 0)` —
 * the secondary explore goal standing on that exact tile is dropped, and
 * nothing else is. Same landlocked-plains explorer as the ring-hop scenario
 * (its `s.explorer` is what gates the call).
 *
 * Read back through `0342` promote + `0116`, which is the DOS loop's own
 * consumer path (there is no direct secondary-slot accessor). The control
 * rows cover both halves of 001c's filter: a matching code 10 tiles away
 * (radius 0 must not reach it) and a different code on the very same tile.
 */
static int unit_explorer_clears_explore_goal_on_its_tile(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  /* Rebuild as 32x32 all-plains, exactly as the ring-hop scenario. */
  fixture_free(&f);
  if (!fx_map_alloc(&f.map, 32, 32, 2, true)) {
    return fail("alloc big map (explore goal)");
  }
  const int sid = units_spawn(&f.units, 1, 16, 16);
  ColonizeUnit* s = units_get(&f.units, sid);
  if (!s) {
    fixture_free(&f);
    return fail("spawn explorer");
  }
  s->nation_id = nation;
  s->moves = 1 * UNITS_MP_PER_TILE;
  s->orders = 0;

  ai_goals_reset();
  ai_goals_upsert_secondary(nation, 16, 16, AI_GOAL_EXPLORE, 2);
  ai_goals_upsert_secondary(nation, 16, 26, AI_GOAL_EXPLORE, 2);
  /* Not FOUND/MIL_EXPAND on purpose: those two codes steer the land act down
   * ai_goals_best_found_tile_near and would never reach the explore arm. */
  ai_goals_upsert_secondary(nation, 16, 16, AI_GOAL_LABOR, 2);

  ai_euro_dispatcher_turn(&f.ctx, nation);

  ai_goals_promote_secondary_to_primary(nation);
  if (ai_goals_max_primary_prio(nation, 16, 16, AI_GOAL_EXPLORE) != 0) {
    fixture_free(&f);
    return fail("001c left the explore goal on the explorer's own tile");
  }
  if (ai_goals_max_primary_prio(nation, 16, 26, AI_GOAL_EXPLORE) != 2) {
    fixture_free(&f);
    return fail("radius-0 001c reached a distant explore goal");
  }
  if (ai_goals_max_primary_prio(nation, 16, 16, AI_GOAL_LABOR) != 2) {
    fixture_free(&f);
    return fail("001c cleared a goal whose code does not match");
  }
  fixture_free(&f);
  return 0;
}

/*
 * LAB_3558 colony-sail matrix (raw 1933-2031): a Caravel at sea carrying a
 * plain colonist plus a Scout, no land tile adjacent (empty unload mask),
 * one own coastal colony flagged NEEDS_COLONISTS — the peace score commits
 * a goto onto that colony.
 *
 * 2026-09-07b: the Scout matters. The raw 1746 goal fold promotes a lone
 * civilian into the founder count, and DOS's sail gate skips a ship whose
 * cargo is ALL founders (`pioneers == a8` with an empty mask) — that hull
 * belongs to the explore/found machinery. The old fixture (colonist only)
 * passed through `ai_euro_nearest_short_coastal_colony`, an OpenCol-only
 * fallback retired with the still-thin list; the Scout makes the DOS gate
 * itself pass (cargo not all founders), which is what this scenario is for.
 */
static int unit_colony_sail_targets_needy_colony(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  /* Columns x>=12 become ocean; land keeps x<=11. */
  for (int y = 0; y < 16; ++y) {
    for (int x = 12; x < 16; ++x) {
      f.map.terrain[y * 16 + x] = 25; /* MAP_OCEAN_INDEX */
    }
  }
  ColonizeColony* own = &f.colonies.colonies[0];
  own->id = 0;
  own->active = true;
  own->nation_id = nation;
  own->x = 11;
  own->y = 8;
  own->population = 2;
  own->colonist_count = 2;
  own->stock[COLONIZE_CARGO_FOOD] = 60;
  own->building_in_production = -1;
  own->ai_flags = COLONIZE_COLONY_AI_NEEDS_COLONISTS;
  f.colonies.colony_count = 1;
  f.colonies.next_id = 1;

  const int scout_ti = f.units.type_count++;
  snprintf(f.units.types[scout_ti].name, sizeof(f.units.types[scout_ti].name), "Scout");
  f.units.types[scout_ti].movement = 4;
  f.units.types[scout_ti].domain = COLONIZE_UNIT_DOMAIN_LAND;
  const int ship_id = units_spawn(&f.units, 2, 14, 8);
  const int pax_id = units_spawn_allow_stack(&f.units, 0, 14, 8);
  const int scout_id = units_spawn_allow_stack(&f.units, scout_ti, 14, 8);
  ColonizeUnit* ship = units_get(&f.units, ship_id);
  ColonizeUnit* pax = units_get(&f.units, pax_id);
  ColonizeUnit* scout = units_get(&f.units, scout_id);
  if (!ship || !pax || !scout) {
    fixture_free(&f);
    return fail("spawn ship/pax");
  }
  ship->nation_id = nation;
  ship->moves = 4 * UNITS_MP_PER_TILE;
  ship->orders = 0;
  pax->nation_id = nation;
  scout->nation_id = nation;
  if (!units_board_stacked(&f.units, pax_id, ship_id) ||
      !units_board_stacked(&f.units, scout_id, ship_id)) {
    fixture_free(&f);
    return fail("board pax");
  }

  ai_euro_dispatcher_turn(&f.ctx, nation);

  ship = units_get(&f.units, ship_id);
  if (!ship || !ship->active) {
    fixture_free(&f);
    return fail("ship vanished");
  }
  const int heads_home =
    (units_orders_follow_goto(ship->orders) && ship->goto_x == 11 && ship->goto_y == 8) ||
    cheb(ship->x, ship->y, 11, 8) < cheb(14, 8, 11, 8);
  if (!heads_home) {
    fprintf(stderr, "ship pos=(%d,%d) orders=%d goto=(%d,%d)\n", ship->x, ship->y, ship->orders,
            ship->goto_x, ship->goto_y);
    fixture_free(&f);
    return fail("colony sail did not head for the needy colony");
  }
  fixture_free(&f);
  return 0;
}

/*
 * LAB_521d_47b9 (raw 2260-2276): an untasked Wagon Train whose +0x314a bind
 * byte is unset and whose nearest own colony is not on this landmass
 * (iStack_2c != iStack_38 — iStack_2c is −2 when the nation owns no colony at
 * all) is a dead end; DOS calls FUN_1000_89f8 = destroy_unit and returns.
 */
static int unit_wagon_dead_end_destroyed(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  /* No colonies at all → uStack_62 < 0 → iStack_2c = −2 ≠ continent 0. */
  const int wid = units_spawn(&f.units, 3, 8, 8);
  ColonizeUnit* w = units_get(&f.units, wid);
  if (!w) {
    fixture_free(&f);
    return fail("spawn wagon");
  }
  w->nation_id = nation;
  w->moves = 2 * UNITS_MP_PER_TILE;
  w->orders = 0;

  ai_euro_dispatcher_turn(&f.ctx, nation);

  w = units_get(&f.units, wid);
  if (w && w->active) {
    fprintf(stderr, "wagon still alive at (%d,%d) orders=%d\n", w->x, w->y, w->orders);
    fixture_free(&f);
    return fail("dead-end wagon was not destroyed");
  }
  fixture_free(&f);
  return 0;
}

/* Same wagon, but with an own colony on its own landmass: DOS binds +0x314a
 * and hauls (LAB_4701/4567) — the destroy arm must not fire. */
static int unit_wagon_with_target_survives(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  ColonizeColony* own = &f.colonies.colonies[0];
  own->id = 0;
  own->active = true;
  own->nation_id = nation;
  own->x = 4;
  own->y = 4;
  own->population = 3;
  own->colonist_count = 3;
  own->stock[COLONIZE_CARGO_FOOD] = 60;
  own->building_in_production = -1;
  f.colonies.colony_count = 1;
  f.colonies.next_id = 1;

  const int wid = units_spawn(&f.units, 3, 8, 8);
  ColonizeUnit* w = units_get(&f.units, wid);
  if (!w) {
    fixture_free(&f);
    return fail("spawn wagon");
  }
  w->nation_id = nation;
  w->moves = 2 * UNITS_MP_PER_TILE;
  w->orders = 0;

  ai_euro_dispatcher_turn(&f.ctx, nation);

  w = units_get(&f.units, wid);
  if (!w || !w->active) {
    fixture_free(&f);
    return fail("wagon with a reachable colony was destroyed");
  }
  fixture_free(&f);
  return 0;
}

/*
 * LAB_521d_457e (raw 2251-2257): an untasked, empty ship on the cadence beat
 * (`((char)slot + (char)turn) & 0x1f == 0`) jumps to LAB_3fa6 — spiral out to a
 * High Seas tile (terrain 0x1a) and sail. Fixture puts the HS column at the
 * map's east edge and picks the turn so the beat lands on the ship's slot.
 */
static int unit_empty_ship_hs_cadence(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  for (int y = 0; y < 16; ++y) {
    for (int x = 12; x < 16; ++x) {
      f.map.terrain[y * 16 + x] = 25; /* ocean */
    }
    f.map.terrain[y * 16 + 14] = 26; /* high seas, inside the rim (137f_000a) */
  }
  ColonizeColony* own = &f.colonies.colonies[0];
  own->id = 0;
  own->active = true;
  own->nation_id = nation;
  own->x = 11;
  own->y = 8;
  own->population = 3;
  own->colonist_count = 3;
  /* No export surplus: 0a60 raw 87663 registers cargo above 74 tons.
   * Stocking every cargo with 200 created pickup work, so DOS correctly
   * took 4393 before ever reaching the 457e cadence under test. Food and
   * lumber are excluded from that registration; equipment stays below it. */
  own->stock[COLONIZE_CARGO_FOOD] = 200;
  own->stock[COLONIZE_CARGO_LUMBER] = 200;
  own->stock[COLONIZE_CARGO_TOOLS] = 50;
  own->stock[COLONIZE_CARGO_MUSKETS] = 50;
  own->stock[COLONIZE_CARGO_HORSES] = 50;
  own->building_in_production = -1;
  f.colonies.colony_count = 1;
  f.colonies.next_id = 1;

  const int ship_id = units_spawn(&f.units, 2, 13, 8);
  ColonizeUnit* ship = units_get(&f.units, ship_id);
  if (!ship) {
    fixture_free(&f);
    return fail("spawn ship");
  }
  ship->nation_id = nation;
  ship->moves = 4 * UNITS_MP_PER_TILE;
  ship->orders = 0;
  /* Census describes the hull and colony this fixture actually owns.
   * A zero ship count would trigger a 5d04 replacement purchase and board
   * the waiting dock units before the ship-act arm being tested. */
  f.col1.stuff.ship_counts[nation] = 1;
  f.col1.stuff.ship_cargo_totals[nation] = 2;
  f.col1.stuff.colony_counts[nation] = 1;
  f.col1.stuff.census_pop_proxy[nation] = 3;
  /* ((char)slot + (char)turn) & 0x1f == 0 */
  f.turn = (uint32_t)(32 - ((int)(ship - f.units.units) % 32));

  ai_euro_dispatcher_turn(&f.ctx, nation);

  ship = units_get(&f.units, ship_id);
  if (!ship || !ship->active) {
    fixture_free(&f);
    return fail("ship vanished");
  }
  const int on_hs = map_tile_is_high_seas(&f.map, ship->x, ship->y);
  const int hs_goto = units_orders_follow_goto(ship->orders) && ship->goto_x < 200 &&
                      map_tile_is_high_seas(&f.map, ship->goto_x, ship->goto_y);
  /* 479b raw 77091-77098: arriving on the 'E' goal crosses at once. */
  const int crossed = ai_euro_europe_lane(nation, ship->x, ship->y) == 244;
  if (!on_hs && !hs_goto && !crossed) {
    fprintf(stderr, "ship pos=(%d,%d) orders=%d goto=(%d,%d)\n", ship->x, ship->y, ship->orders,
            ship->goto_x, ship->goto_y);
    fixture_free(&f);
    return fail("457e cadence did not send the empty ship to the High Seas");
  }
  fixture_free(&f);
  return 0;
}

/*
 * DOS-LITERAL FUN_521d_20e6 raw 89725-89728, the dock-demand sail-home arm
 * (port_bugs.md #954). An empty hull with no qualifying hold cargo, not goal-tasked
 * and passing the hull-type gate, falls through to LAB_521d_3fa6 when
 * DS:0x945a[n] (own land units waiting on the Europe dock) exceeds
 * DS:0x9456[n] (own hulls already heading home). The fixture deliberately
 * defeats the 1-in-32 LAB_521d_457e cadence — `((char)slot + (char)turn) & 0x1f`
 * is made non-zero — so only the new arm can send this hull anywhere, and it
 * must stamp DOS's `+0x314b = 0x45` Europe course.
 */
static int unit_europe_dock_demand_sails_home(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  for (int y = 0; y < 16; ++y) {
    for (int x = 12; x < 16; ++x) {
      f.map.terrain[y * 16 + x] = 25; /* ocean */
    }
    f.map.terrain[y * 16 + 14] = 26; /* high seas, inside the rim (137f_000a) */
  }
  /* Well-stocked own colony so the 4393 haul pick declines first, as in the
   * 457e cadence case. */
  ColonizeColony* own = &f.colonies.colonies[0];
  own->id = 0;
  own->active = true;
  own->nation_id = nation;
  own->x = 11;
  own->y = 8;
  own->population = 3;
  own->colonist_count = 3;
  for (int c = 0; c < COLONIZE_CARGO_COUNT; ++c) {
    own->stock[c] = 200;
  }
  own->building_in_production = -1;
  f.colonies.colony_count = 1;
  f.colonies.next_id = 1;

  const int ship_id = units_spawn(&f.units, 2, 13, 8);
  ColonizeUnit* ship = units_get(&f.units, ship_id);
  if (!ship) {
    fixture_free(&f);
    return fail("spawn ship");
  }
  ship->nation_id = nation;
  ship->moves = 4 * UNITS_MP_PER_TILE;
  ship->orders = 0;
  /* Census describes the hull and colony this fixture actually owns.
   * A zero ship count would trigger a 5d04 replacement purchase and board
   * the waiting dock units before the ship-act arm being tested. */
  f.col1.stuff.ship_counts[nation] = 1;
  f.col1.stuff.ship_cargo_totals[nation] = 2;
  f.col1.stuff.colony_counts[nation] = 1;
  f.col1.stuff.census_pop_proxy[nation] = 3;
  /* Defeat the 457e cadence: any turn whose parity is NOT 0 mod 32. */
  f.turn = (uint32_t)(32 - ((int)(ship - f.units.units) % 32) + 1);

  /* Two colonists waiting on the Europe dock, no hull in the lane yet. */
  for (int i = 0; i < 2; ++i) {
    const int pid = units_spawn_allow_stack(&f.units, 0, 236 + nation, 236 + nation); /* dock slot x == 236+n (FUN_4962_0018) */
    ColonizeUnit* p = units_get(&f.units, pid);
    if (!p) {
      fixture_free(&f);
      return fail("spawn dock colonist");
    }
    p->nation_id = nation;
    p->orders = UNITS_ORDER_SENTRY;
    p->moves = 0;
  }
  if (ai_euro_europe_dock_land_units(&f.units, nation) != 2) {
    fixture_free(&f);
    return fail("DS:0x945a tally should see 2 waiting colonists");
  }
  if (ai_euro_europe_lane_ships(&f.units, nation) != 0) {
    fixture_free(&f);
    return fail("DS:0x9456 tally should be empty before the course is set");
  }

  ai_euro_dispatcher_turn(&f.ctx, nation);

  ship = units_get(&f.units, ship_id);
  if (!ship || !ship->active) {
    fixture_free(&f);
    return fail("ship vanished");
  }
  const int parked = units_coords_in_europe_park(ship->x, ship->y);
  const int hs_goto = !parked && units_orders_follow_goto(ship->orders) &&
                      ship->goto_x < 200 &&
                      map_tile_is_high_seas(&f.map, ship->goto_x, ship->goto_y);
  if (!parked && !hs_goto) {
    fprintf(stderr, "ship pos=(%d,%d) orders=%d goto=(%d,%d) plan=%u\n", ship->x, ship->y,
            ship->orders, ship->goto_x, ship->goto_y, (unsigned)ship->col1_ai_plan);
    fixture_free(&f);
    return fail("dock demand did not send the empty hull home");
  }
  if (hs_goto && ship->col1_ai_plan != AI_EURO_PLAN_EUROPE_BOUND) {
    fixture_free(&f);
    return fail("48d3_015e must stamp +0x314b = 0x45 on the Europe course");
  }
  /*
   * 015e bumped DS:0x9456 when it stamped the course (the census found no
   * lane hull), which is what stops DOS sending a second one for the same
   * queue. At least 1: other stamps this turn bump it too.
   */
  if (hs_goto && ai_euro_europe_lane_ships(&f.units, nation) < 1) {
    fixture_free(&f);
    return fail("DS:0x9456 must take 015e's bump for the Europe course");
  }
  fixture_free(&f);
  return 0;
}

/* FUN_1427_0d38 mode 2 counts every unit in the tile stack, not only the
 * acting hull's cargo. A second hull stacked at sea therefore makes 20e6's
 * entry-local `local_a8` nonzero and blocks the dock-demand sail-home arm. */
static int unit_europe_dock_demand_uses_tile_stack_snapshot(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  for (int y = 0; y < 16; ++y) {
    for (int x = 12; x < 16; ++x) {
      f.map.terrain[y * 16 + x] = 25;
    }
    f.map.terrain[y * 16 + 14] = 26;
  }
  ColonizeColony* own = &f.colonies.colonies[0];
  own->id = 0;
  own->active = true;
  own->nation_id = nation;
  own->x = 11;
  own->y = 8;
  own->population = 3;
  own->colonist_count = 3;
  for (int c = 0; c < COLONIZE_CARGO_COUNT; ++c) {
    own->stock[c] = 200;
  }
  own->building_in_production = -1;
  f.colonies.colony_count = 1;
  f.colonies.next_id = 1;

  const int ship_id = units_spawn(&f.units, 2, 13, 8);
  const int stackmate_id = units_spawn_allow_stack(&f.units, 2, 13, 8);
  ColonizeUnit* ship = units_get(&f.units, ship_id);
  ColonizeUnit* stackmate = units_get(&f.units, stackmate_id);
  if (!ship || !stackmate) {
    fixture_free(&f);
    return fail("spawn stacked hulls");
  }
  ship->nation_id = nation;
  ship->moves = 4 * UNITS_MP_PER_TILE;
  ship->orders = 0;
  stackmate->nation_id = 2;
  stackmate->moves = 0;
  stackmate->orders = UNITS_ORDER_SENTRY;
  f.col1.stuff.ship_counts[nation] = 1;
  f.col1.stuff.ship_cargo_totals[nation] = 2;
  f.col1.stuff.colony_counts[nation] = 1;
  f.col1.stuff.census_pop_proxy[nation] = 3;
  f.turn = (uint32_t)(32 - ((int)(ship - f.units.units) % 32) + 1);

  for (int i = 0; i < 2; ++i) {
    const int pid = units_spawn_allow_stack(&f.units, 0, 236 + nation, 236 + nation); /* dock slot x == 236+n (FUN_4962_0018) */
    ColonizeUnit* p = units_get(&f.units, pid);
    if (!p) {
      fixture_free(&f);
      return fail("spawn dock colonist");
    }
    p->nation_id = nation;
    p->orders = UNITS_ORDER_SENTRY;
    p->moves = 0;
  }

  ai_euro_dispatcher_turn(&f.ctx, nation);
  ship = units_get(&f.units, ship_id);
  if (!ship || !ship->active) {
    fixture_free(&f);
    return fail("stacked dock-demand hull vanished");
  }
  if (ship->col1_ai_plan == AI_EURO_PLAN_EUROPE_BOUND ||
      units_coords_in_europe_park(ship->x, ship->y)) {
    fixture_free(&f);
    return fail("nonempty tile stack must block dock-demand sail-home");
  }
  fixture_free(&f);
  return 0;
}

/*
 * The other half of raw 89725-89728: with as many hulls already heading home as
 * there are colonists waiting, the guard disjunction is true and the band does
 * NOT fall through to LAB_3fa6. One waiting colonist, one hull already stamped
 * with the Europe course, so the second hull must be left for the other arms.
 */
static int unit_europe_dock_demand_throttled_by_lane(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  for (int y = 0; y < 16; ++y) {
    for (int x = 12; x < 16; ++x) {
      f.map.terrain[y * 16 + x] = 25;
    }
    f.map.terrain[y * 16 + 15] = 26;
  }
  const int waiting = units_spawn_allow_stack(&f.units, 0, 236 + nation, 236 + nation); /* dock slot x == 236+n (FUN_4962_0018) */
  ColonizeUnit* w = units_get(&f.units, waiting);
  if (!w) {
    fixture_free(&f);
    return fail("spawn dock colonist");
  }
  w->nation_id = nation;
  w->orders = UNITS_ORDER_SENTRY;

  const int bound_id = units_spawn(&f.units, 2, 13, 4);
  ColonizeUnit* bound = units_get(&f.units, bound_id);
  const int idle_id = units_spawn(&f.units, 2, 13, 8);
  ColonizeUnit* idle = units_get(&f.units, idle_id);
  if (!bound || !idle) {
    fixture_free(&f);
    return fail("spawn hulls");
  }
  bound->nation_id = nation;
  bound->col1_ai_plan = AI_EURO_PLAN_EUROPE_BOUND;
  idle->nation_id = nation;
  idle->moves = 4 * UNITS_MP_PER_TILE;
  idle->orders = 0;

  if (ai_euro_europe_dock_land_units(&f.units, nation) != 1 ||
      ai_euro_europe_lane_ships(&f.units, nation) != 1) {
    fixture_free(&f);
    return fail("fixture tallies should be 1 and 1");
  }
  if (ai_euro_20e6_europe_dock_demand(&f.ctx, idle, nation, 0)) {
    fixture_free(&f);
    return fail("dock demand must not fire when the lane already covers the queue");
  }
  /* 00f2's census ran before 5d04 purchased this waiting colonist. A live
   * recount would send the empty hull home in the same nation turn. */
  bound->col1_ai_plan = 0;
  f.ctx.ai_euro_dock_census_valid[nation] = 1;
  f.ctx.ai_euro_dock_census[nation] = 0;
  if (ai_euro_20e6_europe_dock_demand(&f.ctx, idle, nation, 0)) {
    fixture_free(&f);
    return fail("post-census dock purchase must not raise DS:0x945a");
  }
  fixture_free(&f);
  return 0;
}

/* port_bugs.md #1626: DS:0x9456 is the 4962_0018 lane census plus 015e's
 * bump; a hull stamped 'E' on an earlier turn and still in the New World is
 * not in the next census. */
static int unit_9456_census_skips_stamped_new_world_hull(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  const int sid = units_spawn(&f.units, 2, 13, 4);
  const int lid = units_spawn(&f.units, 2, 244 + nation, 244 + nation);
  ColonizeUnit* stamped = units_get(&f.units, sid);
  ColonizeUnit* lane = units_get(&f.units, lid);
  if (!stamped || !lane) {
    fixture_free(&f);
    return fail("spawn hulls");
  }
  stamped->nation_id = nation;
  stamped->col1_ai_plan = AI_EURO_PLAN_EUROPE_BOUND;
  lane->nation_id = nation;
  ai_euro_9456_census(&f.units, nation);
  const int census = ai_euro_europe_lane_ships(&f.units, nation);
  ai_euro_reset();
  fixture_free(&f);
  if (census != 1) {
    fprintf(stderr, "census=%d\n", census);
    return fail("census counts the lane hull only");
  }
  return 0;
}

/*
 * port_bugs.md #1056: an AI hull crosses on the DOS sentinel lanes, not in one step.
 * FUN_48d3_007a parks it on 244+n with FUN_48d3_0002's roll in +0x315a; each
 * FUN_48d3_06ba tick walks 244 -> 240 -> dock, so a roll of T docks after T+1
 * ticks. FUN_48d3_0346 does the same westbound 232 -> 228 -> 224, where the
 * dispatcher's Europe act places the hull.
 */
static int unit_europe_lane_crossing_ticks(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  for (int y = 0; y < 16; ++y) {
    for (int x = 12; x < 16; ++x) {
      f.map.terrain[y * 16 + x] = 25;
    }
    /* x = 14: FUN_48d3_0434 never places on the x = 15 rim (FUN_137f_000a). */
    f.map.terrain[y * 16 + 14] = 26;
  }
  const int ship_id = units_spawn(&f.units, 2, 14, 4);
  ColonizeUnit* ship = units_get(&f.units, ship_id);
  if (!ship) {
    fixture_free(&f);
    return fail("spawn ship");
  }
  ship->nation_id = nation;
  ship->moves = 4 * UNITS_MP_PER_TILE;
  if (!ai_euro_ship_enter_europe(&f.ctx, ship)) {
    fixture_free(&f);
    return fail("hull on High Seas must enter the eastbound lane");
  }
  const int east_turns = ship->col1_counter16;
  if (ship->x != 244 + nation || ship->y != 244 + nation || east_turns < 1 || east_turns > 2 ||
      ship->goto_x != 14 || ship->goto_y != 4) {
    fixture_free(&f);
    return fail("007a: lane 244+n, roll 1-2, landfall = the High Seas tile");
  }
  if (ai_euro_europe_lane_ships(&f.units, nation) != 1) {
    fixture_free(&f);
    return fail("DS:0x9456 counts a hull on the eastbound lane");
  }
  int ticks = 0;
  while (!ai_euro_at_europe_dock(nation, ship->x, ship->y) && ticks < 10) {
    ai_euro_europe_lane_tick(&f.ctx, nation);
    ++ticks;
  }
  if (ticks != east_turns + 1 || ship->x != 236 + nation || ship->y != 236 + nation) {
    fixture_free(&f);
    return fail("eastbound: roll T docks after T+1 ticks");
  }
  if (ai_euro_europe_lane_ships(&f.units, nation) != 0) {
    fixture_free(&f);
    return fail("DS:0x9456 does not count a docked hull");
  }
  ai_euro_ship_leave_europe(&f.ctx, ship);
  const int west_turns = ship->col1_counter16;
  if (ship->x != 232 + nation || west_turns < 1 || west_turns > 2) {
    fixture_free(&f);
    return fail("0346: lane 232+n, roll 1-2");
  }
  ticks = 0;
  while (ai_euro_in_europe(ship->x, ship->y) && ticks < 10) {
    ai_euro_europe_lane_tick(&f.ctx, nation);
    ++ticks;
  }
  /* The 06ba tail (064e -> 048e) places the hull in the same tick that
   * brings it to 224+n: on the landfall High Seas tile itself here. */
  if (ticks != west_turns + 1 || ship->x != 14 || ship->y != 4) {
    fixture_free(&f);
    return fail("westbound: roll T is placed at the landfall after T+1 ticks");
  }
  fixture_free(&f);
  return 0;
}

/* 1535→1536: 064e takes the terminal hull of a shared arrival-lane chain
 * first. Its 10be pickup can move a sentried passenger from another hull. */
static int unit_europe_lane_shared_arrival_transfers_passenger(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) return 1;
  f.map.terrain[4 * 16 + 14] = 26; /* interior: FUN_48d3_0434 skips the rim */
  const int first_id = units_spawn_allow_stack(&f.units, 2, 224 + nation, 224 + nation);
  const int last_id = units_spawn_allow_stack(&f.units, 2, 224 + nation, 224 + nation);
  const int pax_id = units_spawn_allow_stack(&f.units, 0, 224 + nation, 224 + nation);
  ColonizeUnit* first = units_get(&f.units, first_id);
  ColonizeUnit* last = units_get(&f.units, last_id);
  ColonizeUnit* pax = units_get(&f.units, pax_id);
  if (!first || !last || !pax) {
    fixture_free(&f);
    return fail("shared arrival spawn");
  }
  first->nation_id = last->nation_id = pax->nation_id = nation;
  first->goto_x = last->goto_x = 14;
  first->goto_y = last->goto_y = 4;
  first->col1_counter16 = last->col1_counter16 = 0;
  pax->orders = UNITS_ORDER_SENTRY;
  if (!units_board_stacked_restore(&f.units, pax_id, first_id)) {
    fixture_free(&f);
    return fail("shared arrival board");
  }
  ai_euro_europe_lane_tick(&f.ctx, nation);
  const int ok = first->x == 14 && first->y == 4 && last->x == 14 && last->y == 4 &&
    first->cargo_count == 0 && last->cargo_count == 1 &&
    last->cargo_ids[0] == pax_id && pax->aboard_ship_id == last_id;
  fixture_free(&f);
  return ok ? 0 : fail("terminal arrival hull must pick up the shared-lane passenger");
}

/*
 * FUN_48d3_03d0 appends each hopped hull at the 224+n chain tail in walk
 * order (0880 then 08c6, raw 7535-7561), and 064e places head-first (raw
 * 77905-77939). Lower-slot `early` heads the 228+n chain, so it is placed
 * first and its 10be peel takes the loose sentried colonist; a
 * descending-slot walk would hand it to `late`.
 */
static int unit_europe_lane_arrivals_place_in_chain_order(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) return 1;
  f.map.terrain[4 * 16 + 14] = 26; /* interior: FUN_48d3_0434 skips the rim */
  const int early_id = units_spawn_allow_stack(&f.units, 2, 228 + nation, 228 + nation);
  const int late_id = units_spawn_allow_stack(&f.units, 2, 228 + nation, 228 + nation);
  const int pax_id = units_spawn_allow_stack(&f.units, 0, 224 + nation, 224 + nation);
  ColonizeUnit* early = units_get(&f.units, early_id);
  ColonizeUnit* late = units_get(&f.units, late_id);
  ColonizeUnit* pax = units_get(&f.units, pax_id);
  if (!early || !late || !pax || early_id > late_id) {
    fixture_free(&f);
    return fail("chain-order arrival spawn");
  }
  early->nation_id = nation;
  late->nation_id = nation;
  pax->nation_id = nation;
  early->goto_x = 14;
  late->goto_x = 14;
  early->goto_y = 4;
  late->goto_y = 4;
  early->col1_counter16 = 0;
  late->col1_counter16 = 0;
  pax->orders = UNITS_ORDER_SENTRY;
  units_tile_stack_sink(&f.units, late_id); /* `early` heads the 228+n chain */
  if (units_tile_head_id_at(&f.units, 228 + nation, 228 + nation) != early_id) {
    fixture_free(&f);
    return fail("chain-order arrival: early must head the 228+n chain");
  }
  ai_euro_europe_lane_tick(&f.ctx, nation);
  const int ok = early->x == 14 && early->y == 4 && late->x == 14 && late->y == 4 &&
    pax->aboard_ship_id == early_id && late->cargo_count == 0;
  if (!ok) {
    fprintf(stderr, "chain-order arrival: pax aboard %d (early %d late %d)\n",
            pax->aboard_ship_id, early_id, late_id);
  }
  fixture_free(&f);
  return ok ? 0 : fail("064e must place the 224+n chain head first");
}

/*
 * FUN_48d3_03d0's 08c6 (raw 7535-7561) appends a hopped hull after the
 * destination chain tail, below the units already there. Hull X waits on
 * 228+n (counter 2); hull Y, spawned later, hops 232+n -> 228+n on the first
 * tick and lands under X. On the second tick both hop to 224+n in chain
 * order X, Y, so 064e places X first and its 10be peel takes the loose
 * sentried colonist. Left at the head, Y would go first.
 */
static int unit_europe_lane_hop_appends_at_chain_tail(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) return 1;
  f.map.terrain[4 * 16 + 14] = 26; /* interior: FUN_48d3_0434 skips the rim */
  const int pax_id = units_spawn_allow_stack(&f.units, 0, 224 + nation, 224 + nation);
  const int x_id = units_spawn_allow_stack(&f.units, 2, 228 + nation, 228 + nation);
  const int y_id = units_spawn_allow_stack(&f.units, 2, 232 + nation, 232 + nation);
  ColonizeUnit* pax = units_get(&f.units, pax_id);
  ColonizeUnit* hx = units_get(&f.units, x_id);
  ColonizeUnit* hy = units_get(&f.units, y_id);
  if (!pax || !hx || !hy) {
    fixture_free(&f);
    return fail("chain-tail hop spawn");
  }
  pax->nation_id = nation;
  hx->nation_id = nation;
  hy->nation_id = nation;
  pax->orders = UNITS_ORDER_SENTRY;
  hx->goto_x = 14;
  hy->goto_x = 14;
  hx->goto_y = 4;
  hy->goto_y = 4;
  hx->col1_counter16 = 2;
  hy->col1_counter16 = 1;
  ai_euro_europe_lane_tick(&f.ctx, nation);
  const int head_after_first = units_tile_head_id_at(&f.units, 228 + nation, 228 + nation);
  ai_euro_europe_lane_tick(&f.ctx, nation);
  const int ok = head_after_first == x_id && hx->x == 14 && hy->x == 14 &&
                 pax->aboard_ship_id == x_id && hy->cargo_count == 0;
  if (!ok) {
    fprintf(stderr, "chain-tail hop: 228 head %d (X %d Y %d), pax aboard %d, X (%d,%d) Y (%d,%d)\n",
            head_after_first, x_id, y_id, pax->aboard_ship_id, hx->x, hx->y, hy->x, hy->y);
  }
  fixture_free(&f);
  return ok ? 0 : fail("03d0 must append the hopped hull after the chain tail");
}

/*
 * FUN_48d3_007a calls FUN_281f_0916 -> FUN_1427_12f6 -> 10be (raw 77608,
 * 8722-8737) before stamping the riders, so the hull that sails for Europe
 * rebuilds its load from the High Seas tile. A loose sentried colonist on
 * the tile boards in both modes; the rider of the other hull transfers only
 * under dos_buggy_behavior (dos_bugs.md DB-109; the fixed run turns
 * MOD_RIDERS_KEEP_SHIP on).
 */
static int europe_entry_bucket_run(int buggy) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) return 1;
  for (int y = 0; y < 16; ++y) {
    for (int x = 12; x < 16; ++x) {
      f.map.terrain[y * 16 + x] = 26;
    }
  }
  const int other_id = units_spawn_allow_stack(&f.units, 2, 14, 4);
  const int ship_id = units_spawn_allow_stack(&f.units, 2, 14, 4);
  const int rider_id = units_spawn_allow_stack(&f.units, 0, 14, 4);
  const int loose_id = units_spawn_allow_stack(&f.units, 0, 14, 4);
  ColonizeUnit* other = units_get(&f.units, other_id);
  ColonizeUnit* ship = units_get(&f.units, ship_id);
  ColonizeUnit* rider = units_get(&f.units, rider_id);
  ColonizeUnit* loose = units_get(&f.units, loose_id);
  if (!other || !ship || !rider || !loose) {
    fixture_free(&f);
    return fail("bucket entry spawn");
  }
  other->nation_id = nation;
  ship->nation_id = nation;
  rider->nation_id = nation;
  loose->nation_id = nation;
  rider->orders = UNITS_ORDER_SENTRY;
  loose->orders = UNITS_ORDER_SENTRY;
  if (!units_board_stacked_restore(&f.units, rider_id, other_id)) {
    fixture_free(&f);
    return fail("bucket entry board");
  }
  const uint32_t saved_mask = mods_campaign_mask();
  mods_campaign_set(1u << MOD_RIDERS_KEEP_SHIP);
  dos_buggy_behavior_set(buggy != 0);
  const int entered = ai_euro_ship_enter_europe(&f.ctx, ship);
  dos_buggy_behavior_set(true);
  mods_campaign_set(saved_mask);
  if (!entered) {
    fixture_free(&f);
    return fail("bucket entry: hull on High Seas must enter the lane");
  }
  const int rider_ok = buggy ? rider->aboard_ship_id == ship_id && other->cargo_count == 0
                             : rider->aboard_ship_id == other_id && other->cargo_count == 1;
  const int ok = rider_ok && loose->aboard_ship_id == ship_id && loose->x == 244 + nation &&
                 loose->col1_counter16 == ship->col1_counter16;
  if (!ok) {
    fprintf(stderr, "bucket entry (buggy %d): rider aboard %d, loose aboard %d at %d (ship %d other %d)\n",
            buggy, rider->aboard_ship_id, loose->aboard_ship_id, loose->x, ship_id, other_id);
  }
  fixture_free(&f);
  return ok ? 0 : fail("007a's 10be must rebuild the hull load from the tile");
}

static int unit_europe_entry_rebuilds_load_from_bucket(void) {
  if (europe_entry_bucket_run(1) != 0) {
    return 1;
  }
  return europe_entry_bucket_run(0);
}

/*
 * FUN_48d3_048e rings around the hull's own +0x314d/e (raw 77832-77833) with
 * no fallback. The hull's saved tile is (16,4), one past the east edge; a
 * passenger's goto (14,4) is not consulted. Column 14 is High Seas: the
 * first ring tile is (14,2) at distance 2 (y - e row first).
 */
static int unit_europe_lane_arrival_uses_hull_tile(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) return 1;
  for (int y = 0; y < 16; ++y) {
    f.map.terrain[y * 16 + 14] = 26;
  }
  const int hull_id = units_spawn_allow_stack(&f.units, 2, 224 + nation, 224 + nation);
  const int pax_id = units_spawn_allow_stack(&f.units, 0, 224 + nation, 224 + nation);
  ColonizeUnit* hull = units_get(&f.units, hull_id);
  ColonizeUnit* pax = units_get(&f.units, pax_id);
  if (!hull || !pax) {
    fixture_free(&f);
    return fail("hull-tile arrival spawn");
  }
  hull->nation_id = nation;
  pax->nation_id = nation;
  hull->goto_x = 16;
  hull->goto_y = 4;
  hull->col1_counter16 = 0;
  pax->orders = UNITS_ORDER_SENTRY;
  pax->goto_x = 14;
  pax->goto_y = 4;
  if (!units_board_stacked_restore(&f.units, pax_id, hull_id)) {
    fixture_free(&f);
    return fail("hull-tile arrival board");
  }
  ai_euro_europe_lane_tick(&f.ctx, nation);
  const int ok = hull->x == 14 && hull->y == 2;
  if (!ok) {
    fprintf(stderr, "hull-tile arrival: hull at (%d,%d), want (14,2)\n", hull->x, hull->y);
  }
  fixture_free(&f);
  return ok ? 0 : fail("048e must ring around the hull's own saved tile");
}

/*
 * docs/dos_bugs_ai.md DB-108: with no free High Seas tile anywhere, FUN_48d3_048e
 * destroys the unit chain on the hull's saved tile and parks the hull there
 * (raw 77884-77890). The port destroys nothing: the hull waits on its
 * 224+n lane and is placed by the next tick that finds a tile.
 */
static int unit_europe_lane_arrival_no_tile_destroys_nothing(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) return 1;
  const int hull_id = units_spawn_allow_stack(&f.units, 2, 224 + nation, 224 + nation);
  const int bystander_id = units_spawn_allow_stack(&f.units, 1, 14, 4);
  ColonizeUnit* hull = units_get(&f.units, hull_id);
  ColonizeUnit* bystander = units_get(&f.units, bystander_id);
  if (!hull || !bystander) {
    fixture_free(&f);
    return fail("no-tile arrival spawn");
  }
  hull->nation_id = nation;
  bystander->nation_id = 2;
  hull->goto_x = 14;
  hull->goto_y = 4;
  hull->col1_counter16 = 0;
  ai_euro_europe_lane_tick(&f.ctx, nation);
  const ColonizeUnit* still = units_get_const(&f.units, bystander_id);
  int ok = still && still->active && still->x == 14 && still->y == 4 &&
           hull->x == 224 + nation && hull->y == 224 + nation;
  if (!ok) {
    fprintf(stderr, "no-tile arrival: bystander %s, hull at (%d,%d)\n",
            still && still->active ? "alive" : "destroyed", hull->x, hull->y);
  }
  if (ok) {
    f.map.terrain[2 * 16 + 14] = 26;
    ai_euro_europe_lane_tick(&f.ctx, nation);
    ok = hull->x == 14 && hull->y == 2;
    if (!ok) {
      fprintf(stderr, "no-tile arrival retry: hull at (%d,%d), want (14,2)\n", hull->x, hull->y);
    }
  }
  fixture_free(&f);
  return ok ? 0 : fail("048e ring miss must keep the hull on its lane and destroy nothing");
}

/*
 * Hold-cargo colony-delivery matrix (raw 2047-2139): a Caravel holding TOOLS
 * with two own coastal colonies in reach. The near one already PRODUCES tools
 * (+0x90 cargo_produced_mask) and sits on 150 of them (> 99), so the raw
 * 2067-2070 arm rejects it outright no matter how close it is; the far one is
 * empty of tools and wins even after the raw 2126 `score / ((dist>>2)+1)`
 * distance divide. Guards that the port picks on the DOS matrix and not on
 * "nearest short colony".
 */
static int unit_delivery_matrix_skips_full_producer(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  for (int y = 0; y < 16; ++y) {
    for (int x = 12; x < 16; ++x) {
      f.map.terrain[y * 16 + x] = 25; /* MAP_OCEAN_INDEX */
    }
  }
  /* Near colony: produces TOOLS and is full of them → rejected (raw 2067). */
  ColonizeColony* near_c = &f.colonies.colonies[0];
  near_c->id = 0;
  near_c->active = true;
  near_c->nation_id = nation;
  near_c->x = 11;
  near_c->y = 4;
  near_c->population = 3;
  near_c->colonist_count = 3;
  near_c->stock[COLONIZE_CARGO_FOOD] = 60;
  near_c->stock[COLONIZE_CARGO_TOOLS] = 150;
  near_c->cargo_produced_mask = (uint16_t)(1u << COLONIZE_CARGO_TOOLS);
  near_c->building_in_production = -1;
  /* Far colony: no tools at all → the only legal delivery target. */
  ColonizeColony* far_c = &f.colonies.colonies[1];
  far_c->id = 1;
  far_c->active = true;
  far_c->nation_id = nation;
  far_c->x = 11;
  far_c->y = 12;
  far_c->population = 3;
  far_c->colonist_count = 3;
  far_c->stock[COLONIZE_CARGO_FOOD] = 60;
  far_c->building_in_production = -1;
  f.colonies.colony_count = 2;
  f.colonies.next_id = 2;

  const int ship_id = units_spawn(&f.units, 2, 14, 4);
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

  ai_euro_dispatcher_turn(&f.ctx, nation);

  ship = units_get(&f.units, ship_id);
  if (!ship || !ship->active) {
    fixture_free(&f);
    return fail("ship vanished");
  }
  const int near_far =
    units_orders_follow_goto(ship->orders) && ship->goto_x < 200
      ? cheb(ship->goto_x, ship->goto_y, 11, 12)
      : cheb(ship->x, ship->y, 11, 12);
  const int near_near =
    units_orders_follow_goto(ship->orders) && ship->goto_x < 200
      ? cheb(ship->goto_x, ship->goto_y, 11, 4)
      : cheb(ship->x, ship->y, 11, 4);
  if (near_far > 1 || near_far >= near_near) {
    fprintf(stderr, "ship pos=(%d,%d) orders=%d goto=(%d,%d) dfar=%d dnear=%d\n", ship->x,
            ship->y, ship->orders, ship->goto_x, ship->goto_y, near_far, near_near);
    fixture_free(&f);
    return fail("delivery matrix did not aim at the tools-short colony");
  }
  fixture_free(&f);
  return 0;
}

/*
 * Delivery SELL TAIL (raw 2140-2163). The nation's only colony is INLAND, so
 * the raw 2054 coastal gate (+0x1c bit 0x40) rejects the sole candidate and
 * the matrix picks nothing. DOS then dumps the whole hold for gold at the
 * −0x7b44 (= trade.euro_price − 1, DS:0x84bc) rate — untaxed into nation+0x2a, and into the
 * +0x7c / +0xbc per-cargo ledgers.
 *
 * Trap this fixture avoids: rejecting via the raw 2067-2070 "produces it and
 * holds > 99" arm needs cargo_produced_mask set, which is exactly what lets
 * the load matrix re-load the same cargo the moment the ship berths — DOS
 * does that too (load → 3558 tallies → matrix skips +0x314a → sell), but it
 * doubles the ledger inside one dispatcher turn and makes the assertion about
 * the pump instead of about the tail.
 */
static int unit_delivery_sell_tail_dumps_cargo(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  quiet_5d04_planner(&f, nation);
  for (int y = 0; y < 16; ++y) {
    for (int x = 12; x < 16; ++x) {
      f.map.terrain[y * 16 + x] = 25; /* MAP_OCEAN_INDEX */
    }
  }
  ColonizeColony* c = &f.colonies.colonies[0];
  c->id = 0;
  c->active = true;
  c->nation_id = nation;
  c->x = 5; /* inland: every neighbour is plains → raw 2054 coastal gate fails */
  c->y = 4;
  c->population = 3;
  c->colonist_count = 3;
  c->stock[COLONIZE_CARGO_FOOD] = 60;
  c->stock[COLONIZE_CARGO_TOOLS] = 150;
  /* See treasure_add_colony: closes the 5952 emergency lumber buy (raw 94680). */
  c->stock[COLONIZE_CARGO_LUMBER] = 25;
  c->building_in_production = -1;
  f.colonies.colony_count = 1;
  f.colonies.next_id = 1;

  /* NAMES.TXT @CARGO start bid for Tools. */
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_TOOLS] = 2;

  const int ship_id = units_spawn(&f.units, 2, 14, 4);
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
  int still_aboard = 0;
  for (int h = 0; h < COLONIZE_UNIT_CARGO_MAX; ++h) {
    if (ship->hold_goods_amount[h] > 0 && ship->hold_goods_amount[h] < 255) {
      still_aboard += ship->hold_goods_amount[h];
    }
  }
  const ColonizeCol1NationTrade* t = &f.col1.nation[nation].trade;
  if (still_aboard != 0 || t->gold[COLONIZE_CARGO_TOOLS] != 100 ||
      t->tons[COLONIZE_CARGO_TOOLS] != 100 ||
      f.col1.nation[nation].gold != gold_before + 100u) {
    fprintf(stderr, "aboard=%d ledger_gold=%d tons=%d gold %u->%u\n", still_aboard,
            (int)t->gold[COLONIZE_CARGO_TOOLS], (int)t->tons[COLONIZE_CARGO_TOOLS],
            (unsigned)gold_before, (unsigned)f.col1.nation[nation].gold);
    fixture_free(&f);
    return fail("sell tail did not dump the hold for euro_price gold");
  }
  fixture_free(&f);
  return 0;
}

/*
 * Ship LOAD-at-colony matrix (raw 3059-3134). An empty Caravel berthed beside
 * an own coastal colony holding equal stocks of Ore and Silver, plus larger
 * stocks of Food and Trade Goods. DOS scores euro_price × stock for a ship,
 * excludes Food / Trade Goods / Lumber and (absent a producing colony) Tools
 * and Muskets outright — so Silver (bid 20) must beat Ore (bid 3) at the same
 * 60 units, and neither of the bigger Food / Trade Goods piles may be taken.
 * The second free hold then takes Ore, the next-best score.
 */
static int unit_load_matrix_picks_priced_cargo(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  for (int y = 0; y < 16; ++y) {
    for (int x = 12; x < 16; ++x) {
      f.map.terrain[y * 16 + x] = 25; /* MAP_OCEAN_INDEX */
    }
  }
  ColonizeColony* c = &f.colonies.colonies[0];
  c->id = 0;
  c->active = true;
  c->nation_id = nation;
  c->x = 11;
  c->y = 4;
  c->population = 3;
  c->colonist_count = 3;
  c->stock[COLONIZE_CARGO_FOOD] = 90;         /* ship arm skips cargo 0 */
  c->stock[COLONIZE_CARGO_TRADE_GOODS] = 80;  /* ship arm skips cargo 0xd */
  c->stock[COLONIZE_CARGO_LUMBER] = 90;       /* cargo 5 skipped for everyone */
  c->stock[COLONIZE_CARGO_ORE] = 60;
  c->stock[COLONIZE_CARGO_SILVER] = 60;
  c->building_in_production = -1;
  f.colonies.colony_count = 1;
  f.colonies.next_id = 1;

  /* NAMES.TXT @CARGO start bids for the goods this fixture stocks. */
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_FOOD] = 1;
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_LUMBER] = 2;
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_ORE] = 3;
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_SILVER] = 20;
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_TRADE_GOODS] = 2;

  const int ship_id = units_spawn(&f.units, 2, 11, 4); /* on colony tile (DOS berth) */
  ColonizeUnit* ship = units_get(&f.units, ship_id);
  if (!ship) {
    fixture_free(&f);
    return fail("spawn ship");
  }
  ship->nation_id = nation;
  ship->moves = 4 * UNITS_MP_PER_TILE;
  ship->orders = 0;

  ai_euro_dispatcher_turn(&f.ctx, nation);

  ship = units_get(&f.units, ship_id);
  if (!ship || !ship->active) {
    fixture_free(&f);
    return fail("ship vanished");
  }
  int silver = 0;
  int ore = 0;
  int forbidden = 0;
  for (int h = 0; h < COLONIZE_UNIT_CARGO_MAX; ++h) {
    const int amt = ship->hold_goods_amount[h];
    if (amt <= 0 || amt >= 255) {
      continue;
    }
    const int g = ship->hold_goods_type[h];
    if (g == COLONIZE_CARGO_SILVER) {
      silver += amt;
    } else if (g == COLONIZE_CARGO_ORE) {
      ore += amt;
    } else {
      forbidden += amt;
    }
  }
  if (ship->hold_goods_type[0] != COLONIZE_CARGO_SILVER || silver != 60 || ore != 60 ||
      forbidden != 0) {
    fprintf(stderr, "hold0=%d/%d silver=%d ore=%d other=%d\n", ship->hold_goods_type[0],
            ship->hold_goods_amount[0], silver, ore, forbidden);
    fixture_free(&f);
    return fail("load matrix did not pick the DOS-weighted goods");
  }
  fixture_free(&f);
  return 0;
}

/*
 * Ship own-colony arrival (raw 2996-3138), the twin of the wagon sequence.
 *
 * A 2-hold Caravel berths beside its own colony carrying 80 Ore and 40 Furs.
 * Neither is a delivery cargo (the raw 1702-1712 tally keeps only 0x0d..0x0f
 * and 0x08), so the delivery matrix and its sell tail stay out of the way;
 * the colony is not Ore-short (60 ≥ 20) so the port's OpenCol "colony is short
 * of this" unload arm refuses the hull; and the hull is not empty, so the 06e
 * empty-hull gate refused the load matrix. DOS has none of those rules: raw
 * 3002-3007 dumps EVERY hold into the colony unconditionally, and only then
 * does the load matrix score.
 *
 * Expected, in order:
 *   - both holds land in colony stock (Ore 60→140, Furs 0→40);
 *   - the matrix then fills both holds from the post-dump colony. Silver
 *     (bid 20 × 60 = 1200) beats Ore (stock 140 ≥ cap 100 → term 140<<1 =
 *     280, bid 3 → 840) and Furs (bid 4 × 40 = 160); Food / Trade Goods /
 *     Lumber are skipped outright for ships; Tools and Muskets need
 *     cargo_produced_mask (unset here); Horses score `(stock − cap) + 0x17`
 *     = 15 − 100 + 23 < 0 → clamped to 0 → skipped. The second hold then
 *     takes Ore at qty = min(stock, 100) = 100, leaving the colony 40.
 *
 * Run twice: AI_20E6_SHIP_DUMP=0 must reproduce the old substitution exactly
 * (hull untouched, colony untouched), which pins the kill switch.
 */
static int unit_ship_berth_dumps_whole_hull(void) {
  const int nation = 1;
  for (int pass = 0; pass < 3; ++pass) {
    const int dump_on = pass != 0;
    const int tasked = pass == 2;
    if (dump_on) {
      unsetenv("AI_20E6_SHIP_DUMP");
    } else {
      setenv("AI_20E6_SHIP_DUMP", "0", 1);
    }
    Fixture f;
    if (fixture_init(&f, nation) != 0) {
      unsetenv("AI_20E6_SHIP_DUMP");
      return 1;
    }
    for (int y = 0; y < 16; ++y) {
      for (int x = 12; x < 16; ++x) {
        f.map.terrain[y * 16 + x] = 25; /* MAP_OCEAN_INDEX */
      }
    }
    ColonizeColony* c = &f.colonies.colonies[0];
    c->id = 0;
    c->active = true;
    c->nation_id = nation;
    c->x = 11;
    c->y = 4;
    c->population = 3;
    c->colonist_count = 3;
    c->stock[COLONIZE_CARGO_FOOD] = 90;        /* ship arm skips cargo 0 */
    c->stock[COLONIZE_CARGO_TRADE_GOODS] = 80; /* ship arm skips cargo 0xd */
    c->stock[COLONIZE_CARGO_LUMBER] = 90;      /* cargo 5 skipped for everyone */
    c->stock[COLONIZE_CARGO_ORE] = 60;
    c->stock[COLONIZE_CARGO_SILVER] = 60;
    c->stock[COLONIZE_CARGO_MUSKETS] = 15; /* >= 10: not "short" for the port arm */
    c->stock[COLONIZE_CARGO_HORSES] = 15;  /* >= 10: not "short" for the port arm */
    c->stock[COLONIZE_CARGO_FURS] = 0;
    c->building_in_production = -1;
    f.colonies.colony_count = 1;
    f.colonies.next_id = 1;

    /* NAMES.TXT @CARGO start bids. */
    f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_FOOD] = 1;
    f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_LUMBER] = 2;
    f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_ORE] = 3;
    f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_SILVER] = 20;
    f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_TRADE_GOODS] = 2;
    f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_MUSKETS] = 11;
    f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_HORSES] = 2;
    f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_FURS] = 4;

    const int ship_id = units_spawn(&f.units, 2, 11, 4); /* on colony tile (DOS berth) */
    ColonizeUnit* ship = units_get(&f.units, ship_id);
    if (!ship) {
      fixture_free(&f);
      unsetenv("AI_20E6_SHIP_DUMP");
      return fail("spawn ship");
    }
    ship->nation_id = nation;
    ship->moves = 4 * UNITS_MP_PER_TILE;
    ship->orders = tasked ? AI_EURO_ACT_GOAL : 0;
    ship->col1_ai_plan = tasked ? 't' : 0;
    ship->goto_x = 12;
    ship->goto_y = 4;
    if (units_load_goods(&f.units, ship_id, COLONIZE_CARGO_ORE, 80) <= 0 ||
        units_load_goods(&f.units, ship_id, COLONIZE_CARGO_FURS, 40) <= 0) {
      fixture_free(&f);
      unsetenv("AI_20E6_SHIP_DUMP");
      return fail("load ship holds");
    }

    ai_euro_dispatcher_turn(&f.ctx, nation);

    ship = units_get(&f.units, ship_id);
    if (!ship || !ship->active) {
      fixture_free(&f);
      unsetenv("AI_20E6_SHIP_DUMP");
      return fail("ship vanished");
    }
    int aboard[COLONIZE_CARGO_COUNT];
    memset(aboard, 0, sizeof(aboard));
    for (int h = 0; h < COLONIZE_UNIT_CARGO_MAX; ++h) {
      const int amt = ship->hold_goods_amount[h];
      if (amt <= 0 || amt >= 255) {
        continue;
      }
      aboard[ship->hold_goods_type[h]] += amt;
    }
    int ok;
    if (dump_on) {
      ok = c->stock[COLONIZE_CARGO_ORE] == 40 && c->stock[COLONIZE_CARGO_FURS] == 40 &&
           c->stock[COLONIZE_CARGO_SILVER] == 0 &&
           ship->hold_goods_type[0] == COLONIZE_CARGO_SILVER &&
           aboard[COLONIZE_CARGO_SILVER] == 60 && aboard[COLONIZE_CARGO_ORE] == 100 &&
           aboard[COLONIZE_CARGO_FURS] == 0;
    } else {
      /* Kill switch: 06e substitution — part-loaded hull, matrix never runs. */
      ok = c->stock[COLONIZE_CARGO_ORE] == 60 && c->stock[COLONIZE_CARGO_FURS] == 0 &&
           c->stock[COLONIZE_CARGO_SILVER] == 60 && aboard[COLONIZE_CARGO_ORE] == 80 &&
           aboard[COLONIZE_CARGO_FURS] == 40 && aboard[COLONIZE_CARGO_SILVER] == 0;
    }
    if (!ok) {
      fprintf(
        stderr,
        "pass %d (dump %s): colony ore=%d furs=%d silver=%d | aboard ore=%d furs=%d "
        "silver=%d hold0=%d\n",
        pass, dump_on ? "on" : "off", (int)c->stock[COLONIZE_CARGO_ORE],
        (int)c->stock[COLONIZE_CARGO_FURS], (int)c->stock[COLONIZE_CARGO_SILVER],
        aboard[COLONIZE_CARGO_ORE], aboard[COLONIZE_CARGO_FURS],
        aboard[COLONIZE_CARGO_SILVER], ship->hold_goods_type[0]
      );
      fixture_free(&f);
      unsetenv("AI_20E6_SHIP_DUMP");
      return fail(
        dump_on ? "ship berth did not run the DOS dump+load sequence"
                : "AI_20E6_SHIP_DUMP=0 did not restore the empty-hull gate"
      );
    }
    fixture_free(&f);
  }
  unsetenv("AI_20E6_SHIP_DUMP");
  return 0;
}

/*
 * Berth passenger boarding, the raw 3024-3051 MARK scan handing off to
 * FUN_1427_10be (ai_euro_20e6_transport_assemble) — one 20e6 act, two phases.
 *
 * Control flow, from viceroy_overlays.asm (see move_scoring_20e6_full.md
 * "2026-09-07e"): the arrival gate at 0x304c falls through into the arrival
 * block, whose scan stamps act_state = 1 and debits `iStack_d2` WITHOUT
 * boarding; the load matrix then spends what is left of that budget on goods;
 * the block falls out at 0x354e into LAB_3558, whose call at 0x3609 is
 * `FUN_1000_8b10` = 10be, which boards the marked members with
 * `free = 0x5237[type] − +0x3150` — exactly the remainder the scan reserved.
 *
 * Fixture: a 2-hold Caravel berthed at (12,4) beside its own colony (11,4),
 * with a Pioneer (DOS type 2, size 1) standing in the colony — the scan's
 * second arm, which marks unless the ship's composite priority is 0 on a
 * non-0-stance continent (stance is 0 here). The colony stocks only Silver,
 * so the load matrix has exactly one thing to want.
 *
 * The scan's OTHER arm (armed land unit) is deliberately not the subject: a
 * Soldier standing in an own colony is claimed as labor by the colony
 * admission loop first and carries order_code 'A', which raw 3033-3037
 * disqualifies — DOS-correct, and it makes that arm untestable from a
 * one-colony fixture.
 *
 * The assertion is the budget hand-off, which is what a broken split would
 * lose: the Soldier ends up ABOARD and exactly ONE of the two holds carries
 * goods. If the scan's reservation did not survive into 10be's own
 * `capacity − holds_occupied`, the load matrix would take both holds and
 * units_board would then find zero free passenger slots.
 */
static int unit_berth_marks_then_assembles_passenger(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  for (int y = 0; y < 16; ++y) {
    for (int x = 12; x < 16; ++x) {
      f.map.terrain[y * 16 + x] = 25; /* MAP_OCEAN_INDEX */
    }
  }
  f.units.type_count = 5;
  snprintf(f.units.types[4].name, sizeof(f.units.types[4].name), "Pioneer");
  f.units.types[4].movement = 1;
  f.units.types[4].domain = COLONIZE_UNIT_DOMAIN_LAND;
  f.units.types[4].space = 1; /* @UNIT size column (0x5238): one ship slot */
  quiet_5d04_planner(&f, nation);

  ColonizeColony* c = &f.colonies.colonies[0];
  c->id = 0;
  c->active = true;
  c->nation_id = nation;
  c->x = 11;
  c->y = 4;
  /* Population 12 = wanted_size(8) + 2*tier(2), so
   * ai_euro_colony_needs_colonists_5952 returns 0 and the colony tick's
   * re-hosted FUN_5952_035e absorption arm (raw 94231, gate `+0x1b & 0x10`)
   * cannot swallow the berth passenger before the ship acts. */
  c->population = 12;
  c->colonist_count = 12;
  c->stock[COLONIZE_CARGO_FOOD] = 200;   /* no shortage → no labor admission */
  c->stock[COLONIZE_CARGO_SILVER] = 60;  /* the load matrix's only candidate */
  c->building_in_production = -1;
  f.colonies.colony_count = 1;
  f.colonies.next_id = 1;
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_SILVER] = 20;

  /* Pioneer first so its id is LOWER than the ship's: the dispatcher acts
   * ids high→low, and the mark/10be hand-off under test needs the ship's
   * berth act to run before the Pioneer's own act would admit it to the
   * colony as labor (true in both loop shapes only with this ordering). */
  const int sol_id = units_spawn(&f.units, 4, 11, 4);  /* Pioneer in the colony */
  ColonizeUnit* sol = units_get(&f.units, sol_id);
  const int ship_id = units_spawn_allow_stack(&f.units, 2, 11, 4); /* on colony tile (DOS berth) */
  ColonizeUnit* ship = units_get(&f.units, ship_id);
  if (!ship || !sol) {
    fixture_free(&f);
    return fail("spawn berth boarding units");
  }
  ship->nation_id = nation;
  ship->moves = 4 * UNITS_MP_PER_TILE;
  ship->orders = 0;
  sol->nation_id = nation;
  sol->moves = UNITS_MP_PER_TILE;
  sol->orders = 0;

  ai_euro_dispatcher_turn(&f.ctx, nation);

  ship = units_get(&f.units, ship_id);
  sol = units_get(&f.units, sol_id);
  if (!ship || !ship->active || !sol || !sol->active) {
    fixture_free(&f);
    return fail("berth boarding unit vanished");
  }
  int goods_holds = 0;
  for (int h = 0; h < COLONIZE_UNIT_CARGO_MAX; ++h) {
    const int amt = ship->hold_goods_amount[h];
    if (amt > 0 && amt < 255) {
      goods_holds++;
    }
  }
  if (sol->aboard_ship_id != ship_id || goods_holds != 1) {
    fprintf(stderr, "pioneer aboard=%d (want %d) goods_holds=%d (want 1)\n",
            sol->aboard_ship_id, ship_id, goods_holds);
    fixture_free(&f);
    return fail("berth mark/10be hand-off did not reserve the passenger hold");
  }
  fixture_free(&f);
  return 0;
}

/*
 * At an own-colony berth DOS's stale-mark walk covers the riders too (raw
 * 90230-90238), and 10be re-boards only the units the mark scan picks again
 * (raw 8658-8676). A Free Colonist is never re-marked, so it is left on the
 * colony tile; a Pioneer (DOS type 2) is re-marked and rides on.
 * `cower`: the colony is flagged NEARBY_FRIGATE, so the Caravel cowers (raw
 * 3018-3023) after the riders are ashore and the park skips boarding: both
 * stay on the colony tile.
 */
static int berth_riders_run(bool cower) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  for (int y = 0; y < 16; ++y) {
    for (int x = 12; x < 16; ++x) {
      f.map.terrain[y * 16 + x] = 25; /* MAP_OCEAN_INDEX */
    }
  }
  f.units.type_count = 5;
  snprintf(f.units.types[4].name, sizeof(f.units.types[4].name), "Pioneer");
  f.units.types[4].movement = 1;
  f.units.types[4].domain = COLONIZE_UNIT_DOMAIN_LAND;
  f.units.types[4].space = 1;
  f.units.types[0].space = 1;
  f.units.types[2].cargo = 3;

  ColonizeColony* c = &f.colonies.colonies[0];
  c->id = 0;
  c->active = true;
  c->nation_id = nation;
  c->x = 11;
  c->y = 4;
  c->population = 3;
  c->colonist_count = 3;
  c->building_in_production = -1;
  if (cower) {
    c->ai_flags |= COLONIZE_COLONY_AI_NEARBY_FRIGATE;
  }
  f.colonies.colony_count = 1;
  f.colonies.next_id = 1;

  const int ship_id = units_spawn(&f.units, 2, 11, 4); /* on colony tile (DOS berth) */
  const int col_id = units_spawn_allow_stack(&f.units, 0, 11, 4);
  const int pio_id = units_spawn_allow_stack(&f.units, 4, 11, 4);
  ColonizeUnit* ship = units_get(&f.units, ship_id);
  ColonizeUnit* col = units_get(&f.units, col_id);
  ColonizeUnit* pio = units_get(&f.units, pio_id);
  if (!ship || !col || !pio) {
    fixture_free(&f);
    return fail("spawn berth rider units");
  }
  ship->nation_id = nation;
  col->nation_id = nation;
  pio->nation_id = nation;
  if (!units_board_stacked(&f.units, col_id, ship_id) ||
      !units_board_stacked(&f.units, pio_id, ship_id)) {
    fixture_free(&f);
    return fail("board berth riders");
  }
  if (units_load_goods(&f.units, ship_id, COLONIZE_CARGO_ORE, 10) <= 0) {
    fixture_free(&f);
    return fail("load berth hull");
  }

  ship->col1_counter16 = 0;
  (void)ai_euro_20e6_tasked_ship_berth_arrival(&f.ctx, nation, ship, NULL, NULL);

  col = units_get(&f.units, col_id);
  pio = units_get(&f.units, pio_id);
  ship = units_get(&f.units, ship_id);
  const int col_ashore = col && col->active && col->aboard_ship_id < 0 && col->x == 11 &&
                         col->y == 4 && col->orders == UNITS_ORDER_NONE;
  const int pio_ashore = pio && pio->active && pio->aboard_ship_id < 0 && pio->x == 11 &&
                         pio->y == 4;
  const int ok = cower ? col_ashore && pio_ashore && ship && ship->col1_counter16 == 1 &&
                           ship->cargo_count == 0
                       : col_ashore && pio && pio->aboard_ship_id == ship_id;
  if (!ok) {
    fprintf(stderr, "cower %d: colonist aboard=%d orders=%d at (%d,%d); pioneer aboard=%d "
            "(ship %d); counter %d\n", cower, col ? col->aboard_ship_id : -9,
            col ? col->orders : -9, col ? col->x : -9, col ? col->y : -9,
            pio ? pio->aboard_ship_id : -9, ship_id, ship ? ship->col1_counter16 : -9);
  }
  fixture_free(&f);
  return ok ? 0 : 1;
}

static int unit_berth_puts_unmarked_riders_ashore(void) {
  return berth_riders_run(false) == 0
           ? 0
           : fail("berth must leave the unmarked colonist ashore and re-board the pioneer");
}

static int unit_berth_cower_leaves_riders_ashore(void) {
  return berth_riders_run(true) == 0
           ? 0
           : fail("a cowering hull must still put its riders ashore and board none");
}

/*
 * 0a60 registration gate = DOS's `bVar5` (raw viceroy_unpacked.c:87622 /
 * :87633 / :87663) and the queue it feeds is a PICKUP queue: the 4393 tip
 * aims a hauler at the colony that HAS goods, not at one that is short.
 *
 * Wagon at (4,4), two own colonies:
 *   poor (5,4), ONE tile away: 5 Ore / 0 Tools / 1 Food at pop 4 — short of
 *               everything and holding nothing worth collecting, so it never
 *               enters the queue at all
 *   rich (8,4), four tiles away: 150 Ore — at/over warehouse capacity so
 *               `local_2a` doubles to 300, clears 0x4a, and registers
 * 2026-09-07b: DOS's 4393 entry gate is SHIPS-ONLY (`0xc < type < 0x13`,
 * raw :89877) and the port now follows it — so the queue consumer under test
 * is a Caravel (ocean row y=3, both colonies coastal), which must sail for
 * the FAR, RICH colony's berth. The wagon in the same scenario exercises the
 * LAB_457e origin walk that replaced its queue substitute: unbound, off
 * colony → bind to the NEAREST own colony (5,4) and walk there.
 */
static int unit_work_queue_pickup_aims_at_goods_colony(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  f.turn = 9;
  /* Ocean row so the ship consumer can exist and both colonies are coastal. */
  for (int x = 0; x < 16; ++x) {
    f.map.terrain[3 * 16 + x] = 25; /* MAP_OCEAN_INDEX */
  }
  ColonizeColony* rich = &f.colonies.colonies[0];
  rich->id = 0;
  rich->active = true;
  rich->nation_id = nation;
  rich->x = 8;
  rich->y = 4;
  rich->population = 3;
  rich->colonist_count = 3;
  rich->stock[COLONIZE_CARGO_ORE] = 150;
  rich->stock[COLONIZE_CARGO_FOOD] = 40;
  rich->building_in_production = -1;
  rich->specialty_cargo = 0xff;

  ColonizeColony* poor = &f.colonies.colonies[1];
  poor->id = 1;
  poor->active = true;
  poor->nation_id = nation;
  poor->x = 5;
  poor->y = 4;
  poor->population = 4;
  poor->colonist_count = 4;
  poor->stock[COLONIZE_CARGO_ORE] = 5;
  poor->stock[COLONIZE_CARGO_TOOLS] = 0;
  poor->stock[COLONIZE_CARGO_FOOD] = 1; /* food-short, tools-short, ore-short */
  poor->building_in_production = -1;
  poor->specialty_cargo = 0xff;
  f.colonies.colony_count = 2;
  f.colonies.next_id = 2;
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_ORE] = 3;

  const int sid = units_spawn(&f.units, 2, 4, 3); /* Caravel on the ocean row */
  const int wid = units_spawn(&f.units, 3, 4, 4); /* Wagon Train, empty */
  ColonizeUnit* sh = units_get(&f.units, sid);
  ColonizeUnit* w = units_get(&f.units, wid);
  if (!sh || !w) {
    fixture_free(&f);
    return fail("spawn pickup ship/wagon");
  }
  sh->nation_id = nation;
  sh->moves = 4 * UNITS_MP_PER_TILE;
  sh->orders = 0;
  w->nation_id = nation;
  w->moves = 2 * UNITS_MP_PER_TILE;
  w->orders = 0;

  ai_euro_dispatcher_turn(&f.ctx, nation);

  sh = units_get(&f.units, sid);
  if (!sh || !sh->active) {
    fixture_free(&f);
    return fail("pickup ship vanished");
  }
  /* Ship: the 4393 pickup tip → berth water beside the rich colony (8,4),
   * or it already sailed onto that berth this beat. */
  const int ship_near_rich =
    (units_orders_follow_goto(sh->orders) && abs(sh->goto_x - 8) <= 1 &&
     abs(sh->goto_y - 4) <= 1) ||
    (abs(sh->x - 8) <= 1 && abs(sh->y - 4) <= 1);
  if (!ship_near_rich) {
    fprintf(stderr, "pickup ship orders=%d pos=(%d,%d) goto=(%d,%d)\n", sh->orders, sh->x,
            sh->y, sh->goto_x, sh->goto_y);
    fixture_free(&f);
    return fail("work-queue tip should aim the ship at the goods colony");
  }
  w = units_get(&f.units, wid);
  if (!w || !w->active) {
    fixture_free(&f);
    return fail("pickup wagon vanished");
  }
  /* Wagon: LAB_457e origin walk — bind to nearest own colony (5,4), walk. */
  const int wagon_walks_home =
    (w->orders == UNITS_ORDER_AI_MOVE && w->goto_x == 5 && w->goto_y == 4) ||
    (w->x == 5 && w->y == 4);
  if (!wagon_walks_home) {
    fprintf(stderr, "pickup wagon orders=%d pos=(%d,%d) goto=(%d,%d)\n", w->orders, w->x, w->y,
            w->goto_x, w->goto_y);
    fixture_free(&f);
    return fail("origin walk should aim the wagon at its nearest own colony");
  }
  fixture_free(&f);
  return 0;
}

/*
 * Wagon own-colony arrival (raw 2996-3138): dump, then the LOAD matrix wagon
 * arm — one hold of the cheap-priced surplus (Ore, bid 3 < thr 4, stock ≥
 * 0x32) — then the village-errand latch routes the wagon at the nearest
 * same-landmass village (raw 2284-2307).
 */
static int unit_wagon_load_matrix_starts_village_errand(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  ColonizeColony* c = &f.colonies.colonies[0];
  c->id = 0;
  c->active = true;
  c->nation_id = nation;
  c->x = 4;
  c->y = 4;
  c->population = 3;
  c->colonist_count = 3;
  c->stock[COLONIZE_CARGO_ORE] = 80;
  c->stock[COLONIZE_CARGO_FOOD] = 40; /* < 0x32 — matrix floors it to −1 */
  c->building_in_production = -1;
  f.colonies.colony_count = 1;
  f.colonies.next_id = 1;
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_ORE] = 3;
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_FOOD] = 1;

  static ColonizeCol1Tribe tribe;
  memset(&tribe, 0, sizeof(tribe));
  tribe.x = 12;
  tribe.y = 12;
  tribe.nation_id = 4;
  tribe.population = 5;
  f.col1.tribe = &tribe;
  f.col1.head.tribe_count = 1;

  const int wid = units_spawn(&f.units, 3, 4, 4);
  ColonizeUnit* w = units_get(&f.units, wid);
  if (!w) {
    fixture_free(&f);
    return fail("spawn errand wagon");
  }
  w->nation_id = nation;
  w->moves = 2 * UNITS_MP_PER_TILE;
  w->orders = 0;

  ai_euro_dispatcher_turn(&f.ctx, nation);

  w = units_get(&f.units, wid);
  if (!w || !w->active) {
    f.col1.tribe = NULL;
    fixture_free(&f);
    return fail("errand wagon vanished");
  }
  int ore = 0;
  for (int h = 0; h < COLONIZE_UNIT_CARGO_MAX; ++h) {
    if (w->hold_goods_amount[h] > 0 && w->hold_goods_amount[h] < 255 &&
        w->hold_goods_type[h] == COLONIZE_CARGO_ORE) {
      ore += w->hold_goods_amount[h];
    }
  }
  if (ore != 80 || c->stock[COLONIZE_CARGO_ORE] != 0) {
    fprintf(stderr, "ore aboard=%d colony=%d\n", ore, c->stock[COLONIZE_CARGO_ORE]);
    f.col1.tribe = NULL;
    fixture_free(&f);
    return fail("matrix should load the whole Ore surplus");
  }
  /* OVL14 0x46be -> 27f5 -> 20c6: plan '4', course 0x0b toward the village. */
  if (w->orders != UNITS_ORDER_AI_SAIL || w->col1_ai_plan != 0x34 || w->goto_x != 12 ||
      w->goto_y != 12) {
    fprintf(stderr, "orders=%d goto=(%d,%d)\n", w->orders, w->goto_x, w->goto_y);
    f.col1.tribe = NULL;
    fixture_free(&f);
    return fail("errand wagon should aim at the village");
  }
  f.col1.tribe = NULL;
  fixture_free(&f);
  return 0;
}

/*
 * Errand arrival: adjacent to the village, the 4528 AI arm (case 1 Trade)
 * runs the 2820 shell — the hold is sold to the tribe (LAB_002bbc credits
 * Euro gold; alarm 0 accepts) and the MP is forfeited.
 */
static int unit_wagon_errand_trades_at_village(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  ColonizeColony* c = &f.colonies.colonies[0];
  c->id = 0;
  c->active = true;
  c->nation_id = nation;
  c->x = 4;
  c->y = 4;
  c->population = 3;
  c->colonist_count = 3;
  c->stock[COLONIZE_CARGO_ORE] = 80;
  c->building_in_production = -1;
  f.colonies.colony_count = 1;
  f.colonies.next_id = 1;
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_ORE] = 3;

  static ColonizeCol1Tribe tribe;
  memset(&tribe, 0, sizeof(tribe));
  tribe.x = 8;
  tribe.y = 4;
  tribe.nation_id = 4;
  tribe.population = 5;
  f.col1.tribe = &tribe;
  f.col1.head.tribe_count = 1;
  f.col1.indian[0].euro_diplo[nation] = 1;
  f.col1.indian[0].alarm_by_player[nation] = 0;

  const int wid = units_spawn(&f.units, 3, 4, 4);
  ColonizeUnit* w = units_get(&f.units, wid);
  if (!w) {
    f.col1.tribe = NULL;
    fixture_free(&f);
    return fail("spawn trading wagon");
  }
  w->nation_id = nation;
  w->moves = 2 * UNITS_MP_PER_TILE;
  w->orders = 0;

  /* Beat 1: load + latch + goto the village. */
  ai_euro_dispatcher_turn(&f.ctx, nation);
  w = units_get(&f.units, wid);
  if (!w || !w->active || w->goto_x != 8 || w->goto_y != 4) {
    f.col1.tribe = NULL;
    fixture_free(&f);
    return fail("beat 1 should aim the loaded wagon at the village");
  }
  /* Walk it adjacent by hand; beat 2 is the arrival. */
  w->x = 7;
  w->y = 4;
  w->moves = 2 * UNITS_MP_PER_TILE;
  const uint32_t gold_before = f.col1.nation[nation].gold;
  f.turn += 1;

  ai_euro_dispatcher_turn(&f.ctx, nation);

  w = units_get(&f.units, wid);
  if (!w || !w->active) {
    f.col1.tribe = NULL;
    fixture_free(&f);
    return fail("trading wagon vanished");
  }
  int ore = 0;
  for (int h = 0; h < COLONIZE_UNIT_CARGO_MAX; ++h) {
    if (w->hold_goods_amount[h] > 0 && w->hold_goods_amount[h] < 255 &&
        w->hold_goods_type[h] == COLONIZE_CARGO_ORE) {
      ore += w->hold_goods_amount[h];
    }
  }
  if (ore != 0) {
    fprintf(stderr, "ore still aboard=%d\n", ore);
    f.col1.tribe = NULL;
    fixture_free(&f);
    return fail("village trade should take the Ore hold");
  }
  if (f.col1.nation[nation].gold <= gold_before) {
    fprintf(stderr, "gold %u -> %u\n", gold_before, f.col1.nation[nation].gold);
    f.col1.tribe = NULL;
    fixture_free(&f);
    return fail("accepted sale should credit Euro gold");
  }
  if (w->moves != 0) {
    f.col1.tribe = NULL;
    fixture_free(&f);
    return fail("4528 return forfeits the wagon's MP");
  }
  f.col1.tribe = NULL;
  fixture_free(&f);
  return 0;
}

/*
 * Errand with no village on the wagon's landmass: the scan comes up empty and
 * LAB_47b9 destroys the wagon (raw 2304 `goto` on uStack_24 < 0).
 */
static int unit_wagon_errand_dead_end_destroyed(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  /* Ocean strait splits the map; the only village sits across it. */
  for (int y = 0; y < 16; ++y) {
    for (int x = 8; x < 10; ++x) {
      f.map.terrain[y * 16 + x] = 25; /* MAP_OCEAN_INDEX */
    }
    for (int x = 10; x < 16; ++x) {
      f.map.layer3[y * 16 + x] = 2; /* east landmass, continent 2 */
    }
  }
  ColonizeColony* c = &f.colonies.colonies[0];
  c->id = 0;
  c->active = true;
  c->nation_id = nation;
  c->x = 4;
  c->y = 4;
  c->population = 3;
  c->colonist_count = 3;
  c->stock[COLONIZE_CARGO_ORE] = 80;
  c->building_in_production = -1;
  f.colonies.colony_count = 1;
  f.colonies.next_id = 1;
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_ORE] = 3;

  static ColonizeCol1Tribe tribe;
  memset(&tribe, 0, sizeof(tribe));
  tribe.x = 12;
  tribe.y = 4;
  tribe.nation_id = 4;
  tribe.population = 5;
  f.col1.tribe = &tribe;
  f.col1.head.tribe_count = 1;

  const int wid = units_spawn(&f.units, 3, 4, 4);
  ColonizeUnit* w = units_get(&f.units, wid);
  if (!w) {
    f.col1.tribe = NULL;
    fixture_free(&f);
    return fail("spawn stranded wagon");
  }
  w->nation_id = nation;
  w->moves = 2 * UNITS_MP_PER_TILE;
  w->orders = 0;

  ai_euro_dispatcher_turn(&f.ctx, nation);

  w = units_get(&f.units, wid);
  if (w && w->active) {
    fprintf(stderr, "wagon alive at (%d,%d) orders=%d\n", w->x, w->y, w->orders);
    f.col1.tribe = NULL;
    fixture_free(&f);
    return fail("errand wagon with no reachable village must be destroyed");
  }
  f.col1.tribe = NULL;
  fixture_free(&f);
  return 0;
}

/*
 * FUN_521d_20e6 treasure act band, first arm (move_scoring_20e6_full.md raw
 * ~2315): a Treasure (DOS type 0x0a) standing in an own colony (iStack_2e ==
 * 0) credits unit+0x315b * 100 to nation+0x2a with no Crown cut, fires popup
 * 0x1786 (@LOOTFOREIGN) while DS:0x5382 bit0 is clear, then is destroyed
 * (LAB_0047b9). Also asserts DOS's *absence* of any human term: the human
 * nation's own Treasure sitting in its own colony is untouched by the AI
 * nation's dispatcher turn.
 */
static int treasure_add_type(Fixture* f) {
  const int ti = f->units.type_count++;
  snprintf(f->units.types[ti].name, sizeof(f->units.types[ti].name), "Treasure");
  f->units.types[ti].movement = 1;
  f->units.types[ti].cargo = 0;
  f->units.types[ti].domain = COLONIZE_UNIT_DOMAIN_LAND;
  return ti;
}

static void treasure_add_colony(Fixture* f, int idx, int nation, int x, int y) {
  ColonizeColony* c = &f->colonies.colonies[idx];
  c->id = idx;
  c->active = true;
  c->nation_id = nation;
  c->x = x;
  c->y = y;
  c->population = 3;
  c->colonist_count = 3;
  c->stock[COLONIZE_CARGO_FOOD] = 60;
  /* Closes FUN_5952_035e's emergency lumber buy (raw 94680: stock < 2), which
   * would otherwise take 200 gold off this nation on turn 0 and drown the
   * treasure/sell deltas these cases measure. */
  c->stock[COLONIZE_CARGO_LUMBER] = 25;
  c->building_in_production = -1;
  if (f->colonies.colony_count <= idx) {
    f->colonies.colony_count = idx + 1;
    f->colonies.next_id = idx + 1;
  }
}

static int unit_treasure_in_colony_cash_in(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  quiet_5d04_planner(&f, nation);
  AiPopupState popups;
  ai_popup_init(&popups);
  f.ctx.ai_popups = &popups;

  const int ti = treasure_add_type(&f);
  treasure_add_colony(&f, 0, nation, 4, 4);
  treasure_add_colony(&f, 1, f.ctx.human_nation, 10, 10);

  const int tid = units_spawn(&f.units, ti, 4, 4);
  ColonizeUnit* t = units_get(&f.units, tid);
  if (!t) {
    fixture_free(&f);
    return fail("spawn treasure");
  }
  t->nation_id = nation;
  t->moves = 1 * UNITS_MP_PER_TILE;
  t->orders = 0;
  t->profession = 9; /* DOS +0x315b: gold/100 → 900 */

  const int hid = units_spawn(&f.units, ti, 10, 10);
  ColonizeUnit* h = units_get(&f.units, hid);
  if (!h) {
    fixture_free(&f);
    return fail("spawn human treasure");
  }
  h->nation_id = f.ctx.human_nation;
  h->moves = 1 * UNITS_MP_PER_TILE;
  h->orders = 0;
  h->profession = 5;

  const uint32_t gold_before = f.col1.nation[nation].gold;
  const uint32_t human_gold_before = f.col1.nation[f.ctx.human_nation].gold;

  ai_euro_dispatcher_turn(&f.ctx, nation);

  t = units_get(&f.units, tid);
  if (t && t->active) {
    fprintf(stderr, "treasure alive at (%d,%d)\n", t->x, t->y);
    fixture_free(&f);
    return fail("in-colony treasure must be destroyed after the cash-in");
  }
  const uint32_t delta = f.col1.nation[nation].gold - gold_before;
  if (delta != 900u) {
    fprintf(stderr, "treasury delta=%u want 900\n", (unsigned)delta);
    fixture_free(&f);
    return fail("cash-in must credit +0x315b * 100, no Crown cut");
  }
  /* Human treasure and treasury untouched by an AI nation's turn. */
  h = units_get(&f.units, hid);
  if (!h || !h->active) {
    fixture_free(&f);
    return fail("human Treasure must survive an AI nation's dispatcher turn");
  }
  if (f.col1.nation[f.ctx.human_nation].gold != human_gold_before) {
    fixture_free(&f);
    return fail("human treasury must not move on an AI nation's turn");
  }
  /* Pre-WoI: @LOOTFOREIGN enqueued. */
  int found = 0;
  for (int i = 0; i < popups.queue_count; ++i) {
    if (test_body_is_section(popups.queue[i].body, "LOOTFOREIGN")) {
      found = 1;
    }
  }
  if (!found) {
    fprintf(stderr, "queue_count=%d\n", popups.queue_count);
    for (int i = 0; i < popups.queue_count; ++i) {
      fprintf(stderr, "  [%d] %s\n", i, popups.queue[i].body);
    }
    fixture_free(&f);
    return fail("pre-WoI cash-in must enqueue @LOOTFOREIGN");
  }
  fixture_free(&f);
  return 0;
}

/* Same beat with DS:0x5382 bit0 set: gold and destroy still happen, the
 * popup does not (raw `if ((*(byte *)0x5382 & 1) == 0)`). */
static int unit_treasure_cash_in_silent_under_woi(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  quiet_5d04_planner(&f, nation);
  AiPopupState popups;
  ai_popup_init(&popups);
  f.ctx.ai_popups = &popups;
  f.col1.head.game_options.woi = 1;

  const int ti = treasure_add_type(&f);
  treasure_add_colony(&f, 0, nation, 4, 4);

  const int tid = units_spawn(&f.units, ti, 4, 4);
  ColonizeUnit* t = units_get(&f.units, tid);
  if (!t) {
    fixture_free(&f);
    return fail("spawn treasure (woi)");
  }
  t->nation_id = nation;
  t->moves = 1 * UNITS_MP_PER_TILE;
  t->orders = 0;
  t->profession = 4; /* 400 */

  const uint32_t gold_before = f.col1.nation[nation].gold;
  ai_euro_dispatcher_turn(&f.ctx, nation);

  t = units_get(&f.units, tid);
  if (t && t->active) {
    fixture_free(&f);
    return fail("WoI cash-in must still destroy the Treasure");
  }
  if (f.col1.nation[nation].gold - gold_before != 400u) {
    fixture_free(&f);
    return fail("WoI cash-in must still credit the treasury");
  }
  for (int i = 0; i < popups.queue_count; ++i) {
    if (test_body_is_section(popups.queue[i].body, "LOOTFOREIGN")) {
      fixture_free(&f);
      return fail("@LOOTFOREIGN must not fire once the WoI flag is set");
    }
  }
  fixture_free(&f);
  return 0;
}

/* iStack_2e != 0: a Treasure that is not standing in an own colony falls to
 * the later arms (bind + goto / rendezvous) and keeps its gold. */
static int unit_treasure_outside_colony_not_cashed(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  quiet_5d04_planner(&f, nation);
  const int ti = treasure_add_type(&f);
  treasure_add_colony(&f, 0, nation, 4, 4);

  const int tid = units_spawn(&f.units, ti, 9, 9);
  ColonizeUnit* t = units_get(&f.units, tid);
  if (!t) {
    fixture_free(&f);
    return fail("spawn treasure (outside)");
  }
  t->nation_id = nation;
  t->moves = 1 * UNITS_MP_PER_TILE;
  t->orders = 0;
  t->profession = 9;

  const uint32_t gold_before = f.col1.nation[nation].gold;
  ai_euro_dispatcher_turn(&f.ctx, nation);

  t = units_get(&f.units, tid);
  if (!t || !t->active) {
    fixture_free(&f);
    return fail("Treasure away from a colony must not be cashed/destroyed");
  }
  if (f.col1.nation[nation].gold != gold_before) {
    fixture_free(&f);
    return fail("no treasury credit until the Treasure reaches a colony");
  }
  /* arm 2 (raw 90016-90017): nearest own colony on this landmass -> goto it.
   * Wired live 2026-09-23 (port_bugs.md #745); it used to be a documented no-op
   * with ai_euro_treasure_coast_target moving the unit instead. */
  if (!units_orders_follow_goto(t->orders) || t->goto_x != 4 || t->goto_y != 4) {
    fprintf(stderr, "treasure orders=%d goto=(%d,%d) pos=(%d,%d)\n",
            t->orders, t->goto_x, t->goto_y, t->x, t->y);
    fixture_free(&f);
    return fail("expected LAB_4701 bind + goto the nearest own colony (4,4)");
  }
  fixture_free(&f);
  return 0;
}

/* #1984: an improved nation's Treasure walks past an inland colony to its
 * nearest coastal one and pays the King's galleon cut there (with Cortes only
 * the tax rate); mod off it cashes in full wherever it stands. */
static int improved_treasure_gold(bool improved, bool cortes, int x, int y, int* goto_x) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return -1;
  }
  const int ti = treasure_add_type(&f);
  treasure_add_colony(&f, 0, nation, 4, 4);
  treasure_add_colony(&f, 1, nation, 8, 8);
  f.colonies.colonies[1].colony_flags |= COLONIZE_COLONY_FLAG_COASTAL;
  f.col1.player[nation].control = 1;
  f.col1.nation[nation].tax_rate = 10;
  if (cortes) {
    f.col1.nation[nation].founding_fathers[FF_HERNAN_CORTES / 8] |= (uint8_t)(1u << (FF_HERNAN_CORTES % 8));
  }
  mods_campaign_set(improved ? 1u << MOD_AI_IMPROVEMENTS : 0);
  const int tid = units_spawn(&f.units, ti, x, y);
  ColonizeUnit* t = units_get(&f.units, tid);
  t->nation_id = nation;
  t->profession = 10; /* 1000 gold */
  const uint32_t before = f.col1.nation[nation].gold;
  *goto_x = -1;
  if (!ai_euro_20e6_treasure_cash_in(&f.ctx, t, nation) && ai_euro_20e6_47b9_dead_end(&f.ctx, t, nation) == 1) {
    *goto_x = t->goto_x;
  }
  const int got = (int)(f.col1.nation[nation].gold - before);
  mods_campaign_set(0);
  fixture_free(&f);
  return got;
}

static int unit_improved_treasure_king_galleon(void) {
  int gx = 0;
  if (improved_treasure_gold(false, false, 4, 4, &gx) != 1000) {
    return fail("mod off: full value in any colony");
  }
  if (improved_treasure_gold(true, false, 4, 4, &gx) != 0 || gx != 8) {
    return fail("improved: inland colony sends the train to the coastal one");
  }
  Fixture f;
  if (fixture_init(&f, 1) != 0) {
    return 1;
  }
  const int share = (4 - (int)f.col1.head.difficulty + 10) * 5; /* mirrored level beats 2 * 10% tax */
  fixture_free(&f);
  if (improved_treasure_gold(true, false, 8, 8, &gx) != 1000 - 10 * share) {
    return fail("improved: coastal colony pays the King's galleon cut");
  }
  if (improved_treasure_gold(true, true, 8, 8, &gx) != 900) {
    return fail("improved + Cortes: only the tax rate");
  }
  return 0;
}

/* port_bugs.md #1651: arm 2 always rewrites plan '5', orders 0x0b and the goal
 * through 27f5 -> 20c6 (raw 90016-90017), even for a Treasure already
 * following a goto to that colony. */
static int unit_treasure_dead_end_always_rewrites(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  const int ti = treasure_add_type(&f);
  treasure_add_colony(&f, 0, nation, 4, 4);
  const int tid = units_spawn(&f.units, ti, 9, 9);
  ColonizeUnit* t = units_get(&f.units, tid);
  if (!t) {
    fixture_free(&f);
    return fail("spawn treasure");
  }
  t->nation_id = nation;
  t->orders = 0x0c;
  t->goto_x = 4;
  t->goto_y = 4;
  t->col1_ai_plan = 0x21;
  const int r = ai_euro_20e6_47b9_dead_end(&f.ctx, t, nation);
  const int orders = t->orders;
  const int plan = t->col1_ai_plan;
  fixture_free(&f);
  if (r != 1 || orders != AI_EURO_ACT_GOAL || plan != 0x35) {
    fprintf(stderr, "r=%d orders=%d plan=%d\n", r, orders, plan);
    return fail("dead end must rewrite plan '5' / orders 0x0b");
  }
  return 0;
}

/* port_bugs.md #1855: a colony in a reused pool slot has id != slot. Arm 2
 * must still find it (the 20e6 readers look the nearest colony up by id). */
static int unit_treasure_dead_end_reused_slot(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  const int ti = treasure_add_type(&f);
  treasure_add_colony(&f, 0, nation, 4, 4);
  f.colonies.colonies[0].id = 7; /* slot 0 refilled after a colony was lost */
  f.colonies.next_id = 8;
  const int tid = units_spawn(&f.units, ti, 9, 9);
  ColonizeUnit* t = units_get(&f.units, tid);
  if (!t) {
    fixture_free(&f);
    return fail("spawn treasure");
  }
  t->nation_id = nation;
  const int r = ai_euro_20e6_47b9_dead_end(&f.ctx, t, nation);
  const int plan = t->col1_ai_plan;
  const int gx = t->goto_x;
  const int gy = t->goto_y;
  fixture_free(&f);
  if (r != 1 || plan != 0x35 || gx != 4 || gy != 4) {
    fprintf(stderr, "r=%d plan=%d goto=(%d,%d)\n", r, plan, gx, gy);
    return fail("arm 2 must walk to the colony in the reused slot");
  }
  return 0;
}

/*
 * FUN_521d_20e6 raw 89011-89029, the LAB_4d2e tail's 0x46 arm: a combat unit
 * (@UNIT attack column > 1, not a ship type) that saw an attackable foreigner
 * during its 8-direction scan, is alone in its tile chain and has a Euro
 * settlement of another nation on one of its own eight neighbours stays where
 * it is (LAB_5899 forces local_76 = 8) instead of taking the wander step it
 * just scored.
 *
 * Fixture shape: an Artillery (DOS type 0x0b) is used as the mover because it
 * is NOT in ai_euro_is_land_war_hunter's set, so the act-level adjacent-attack
 * stand-in never runs and the only thing that can move the unit is the wander
 * step itself. The foreign colony carries two defenders so the LAB_52aa odds
 * core scores it 0 (a/d = 1/2) and the attack candidate takes the −999 penalty
 * — that is exactly the DOS state the arm is written for: local_ea set,
 * local_ce clear.
 */
static int park_add_artillery_type(Fixture* f) {
  const int ti = f->units.type_count++;
  snprintf(f->units.types[ti].name, sizeof(f->units.types[ti].name), "Artillery");
  f->units.types[ti].movement = 1;
  f->units.types[ti].attack = 7;
  f->units.types[ti].defense = 5;
  f->units.types[ti].domain = COLONIZE_UNIT_DOMAIN_LAND;
  return ti;
}

/*
 * Returns the mover's id, or −1 on a spawn failure.
 *
 * Shape: the mover (Artillery, nation 1) stands at (8,8). A nation-0 Soldier
 * on the bare tile (7,8) is the `local_ea` source — the tile's layer3 owner
 * nibble is 0 and nation 1 is at war with nation 0, so the LAB_52aa term runs
 * and the Artillery-in-the-open rule (raw 88911-88913) scores it 0 → −999, so
 * it can never become the winning pick. `colony_nation` < 0 means "no adjacent
 * settlement"; otherwise a colony of that nation sits at (9,8) with its layer3
 * owner nibble stamped to match, which keeps that tile out of the attack term
 * (a foreign nation at peace is skipped, the mover's own nation is the
 * own-tile branch) and leaves the 0x46 neighbour scan as the only thing that
 * can read it.
 */
static int park_setup(Fixture* f, int nation, int colony_nation, int stacked) {
  const int ai = park_add_artillery_type(f);
  ai_diplo_declare_war(&f->col1, nation, 0);
  if (colony_nation >= 0) {
    treasure_add_colony(f, 0, colony_nation, 9, 8);
    /* Keep the empty border colony at treaty, so only the defended
     * western tile contributes an attack candidate to this park fixture. */
    if (colony_nation != nation) {
      ai_diplo_write(&f->col1, nation, colony_nation, AI_DIPLO_PEACE);
    }
    f->map.layer3[8 * f->map.width + 9] = (uint8_t)(colony_nation << 4);
  }
  const int fid = units_spawn(&f->units, 1, 7, 8);
  ColonizeUnit* fu = units_get(&f->units, fid);
  if (fu) {
    fu->nation_id = 0;
    fu->moves = 0;
    fu->orders = 0;
  }
  const int uid = units_spawn(&f->units, ai, 8, 8);
  ColonizeUnit* u = units_get(&f->units, uid);
  if (!u) {
    return -1;
  }
  u->nation_id = nation;
  u->moves = 1 * UNITS_MP_PER_TILE;
  u->orders = 0;
  if (stacked) {
    const int sid = units_spawn_allow_stack(&f->units, ai, 8, 8);
    ColonizeUnit* s = units_get(&f->units, sid);
    if (s) {
      s->nation_id = nation;
      s->moves = 0;
      s->orders = 0;
    }
  }
  return uid;
}

static int park_moved(Fixture* f, int uid) {
  const ColonizeUnit* u = units_get_const(&f->units, uid);
  if (!u || !u->active) {
    return -1;
  }
  if (u->x != 8 || u->y != 8) {
    return 1;
  }
  if (units_orders_follow_goto(u->orders) && u->goto_x < 200 &&
      (u->goto_x != 8 || u->goto_y != 8)) {
    return 1;
  }
  return 0;
}

/*
 * port_bugs.md #525/#526 — the unit's own goal binding lives in the REAL DOS
 * bytes (+0x314b/c/d/e = col1_ai_plan / orders / goto_x / goto_y), and
 * FUN_521d_20e6's pre-LAB_4d2e gate (raw 90210-90219) hands a bound unit
 * whose goal lies elsewhere straight to the goal walk instead of re-scoring
 * it. The port used to re-derive a nearest-FOUND course on every act, so a
 * bound unit never finished a walk.
 *
 * Shared fixture: own colony far west at (2,2), three own Soldiers (the
 * continent-presence gate in the 0a60 tail needs >= 3 land units before it
 * will reassign a Soldier), one MILITARY goal four tiles east of the
 * subject at (12,12) and one same-priority FOUND decoy on the tile right
 * behind it — a code the Soldier row of DS:0x523d cannot take, and the tile
 * the retired nearest-FOUND re-derive used to yank every bound unit to.
 */
static int goalwalk_setup(Fixture* f, int nation, int subject_orders, int subject_moves) {
  quiet_5d04_planner(f, nation);
  treasure_add_colony(f, 0, nation, 2, 2);
  f->map.layer3[2 * f->map.width + 2] = (uint8_t)(nation << 4);
  const int uid = units_spawn(&f->units, 1, 12, 12);
  ColonizeUnit* u = units_get(&f->units, uid);
  if (!u) {
    return -1;
  }
  u->nation_id = nation;
  u->moves = subject_moves;
  u->orders = subject_orders;
  u->col1_ai_plan = 0x31; /* '1': the only order code a course survives on */
  for (int i = 0; i < 2; ++i) {
    const int oid = units_spawn(&f->units, 1, 6 + i, 10);
    ColonizeUnit* o = units_get(&f->units, oid);
    if (o) {
      o->nation_id = nation;
      o->moves = 0;
      o->orders = 0;
    }
  }
  ai_goals_upsert_primary(nation, 12, 13, AI_GOAL_FOUND, 9);
  ai_goals_upsert_primary(nation, 12, 8, AI_GOAL_MILITARY, 9);
  return uid;
}

/*
 * port_bugs.md #1842: a Euro hull whose course has no first step (0f74's
 * scored fallback finds no water neighbour, local_1c == 8) is spent by 0f74's
 * own FUN_281f_0934 before 0972 clears the order (DOSBox: England's Caravel
 * at Port Royal, OVL20 0x1575), so the drain does not re-run its 20e6.
 */
static int unit_goal_walk_miss_exhausts_hull(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  for (int y = 0; y < 16; ++y) {
    for (int x = 13; x < 16; ++x) {
      f.map.terrain[y * 16 + x] = 25; /* MAP_OCEAN_INDEX */
    }
  }
  f.map.terrain[4 * 16 + 4] = 25; /* a one-tile pond */
  const int sid = units_spawn(&f.units, 2, 4, 4);
  ColonizeUnit* s = units_get(&f.units, sid);
  if (!s) {
    fixture_free(&f);
    return fail("spawn caravel");
  }
  s->nation_id = nation;
  s->moves = 4 * UNITS_MP_PER_TILE;
  ai_euro_set_goto(s, AI_EURO_ACT_GOAL, 14, 12);
  ai_euro_goal_walk_479b(&f.ctx, s);
  s = units_get(&f.units, sid);
  const int ok = s && s->x == 4 && s->y == 4 && s->orders == UNITS_ORDER_NONE &&
                 units_remaining_mp(&f.units, sid) <= 0;
  if (!ok) {
    if (s) {
      fprintf(stderr, "pos=(%d,%d) orders=%d moves=%d\n", s->x, s->y, s->orders, s->moves);
    }
    fixture_free(&f);
    return fail("pathless hull kept its moves");
  }
  fixture_free(&f);
  return 0;
}

/* A unit bound at act_state 0x0b walks toward its OWN +0x314d/e. */
static int unit_goal_walk_keeps_stored_goal(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  const int uid = goalwalk_setup(&f, nation, UNITS_ORDER_AI_SAIL, 1 * UNITS_MP_PER_TILE);
  if (uid < 0) {
    fixture_free(&f);
    return fail("goal-walk spawn");
  }
  ColonizeUnit* u = units_get(&f.units, uid);
  u->goto_x = 12;
  u->goto_y = 8;
  /* 5b66 raw 90552 skips 20e6 only for a 0x0b unit that has already spent
   * MP; a fresh one runs the whole arm chain (this stance-0 Soldier would
   * take LAB_277a's PATROL recall). Spend a third so the case is the
   * stored-goal walk alone. */
  u->moves = UNITS_MP_PER_TILE - 1;
  ai_euro_dispatcher_turn(&f.ctx, nation);
  u = units_get(&f.units, uid);
  const int x = u ? u->x : -1;
  const int y = u ? u->y : -1;
  const int gx = u ? u->goto_x : -1;
  const int gy = u ? u->goto_y : -1;
  fixture_free(&f);
  if (x < 0) {
    return fail("goal-walk soldier vanished");
  }
  if (gx != 12 || gy != 8) {
    fprintf(stderr, "unit_ai_euro_20e6: goal-walk goto=(%d,%d)\n", gx, gy);
    return fail("bound unit must keep its own +0x314d/e, not re-derive a FOUND tile");
  }
  if (x != 12 || y != 11) {
    fprintf(stderr, "unit_ai_euro_20e6: goal-walk pos=(%d,%d)\n", x, y);
    return fail("bound unit must step toward its stored goal");
  }
  return 0;
}

/* Standing on +0x314d/e: raw 90210-90219 free-scores, the binding is done. */
static int unit_goal_binding_dropped_on_arrival(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  const int uid = goalwalk_setup(&f, nation, UNITS_ORDER_AI_SAIL, 1 * UNITS_MP_PER_TILE);
  if (uid < 0) {
    fixture_free(&f);
    return fail("goal-arrival spawn");
  }
  ColonizeUnit* u = units_get(&f.units, uid);
  u->goto_x = 12; /* already on the goal tile */
  u->goto_y = 12;
  ai_euro_dispatcher_turn(&f.ctx, nation);
  u = units_get(&f.units, uid);
  const int ord = u ? u->orders : -1;
  const int gx = u ? u->goto_x : -1;
  const int gy = u ? u->goto_y : -1;
  fixture_free(&f);
  if (ord < 0) {
    return fail("goal-arrival soldier vanished");
  }
  if (ord == UNITS_ORDER_AI_SAIL && gx == 12 && gy == 12) {
    return fail("a unit standing on its goal must not stay bound to it");
  }
  return 0;
}

/* raw 88164: fresh goals only at act_state 0/5/6. */
static int goalwalk_binding_after_turn(int subject_orders, int* out_gx, int* out_gy) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return -2;
  }
  /* moves 0: the subject never acts, so what is read back is exactly what the
   * FUN_521d_0a60 consumption tail committed. */
  const int uid = goalwalk_setup(&f, nation, subject_orders, 0);
  if (uid < 0) {
    fixture_free(&f);
    return -2;
  }
  /* Supply real DOS LABOR demand; the former full-turn fixture relied on
   * the removed low-population LABOR heuristic. Pin the 0a60 binding stage. */
  f.map.terrain[2 * f.map.width + 3] = 25;
  f.colonies.colonies[0].labor_shortage = 2;
  seed_census(&f, nation); /* the 0a60 goal tables read the census rows */
  ai_euro_colony_goals(&f.ctx, nation);
  ai_euro_0a60_goal_orders_structural(&f.ctx, nation);
  const ColonizeUnit* u = units_get_const(&f.units, uid);
  const int ord = u ? u->orders : -1;
  if (u && out_gx && out_gy) {
    *out_gx = u->goto_x;
    *out_gy = u->goto_y;
  }
  fixture_free(&f);
  return ord;
}

static int unit_idle_act_state_takes_fresh_goal(void) {
  int gx = -1;
  int gy = -1;
  const int ord = goalwalk_binding_after_turn(UNITS_ORDER_NONE, &gx, &gy);
  if (ord == -2) {
    return fail("idle-goal fixture");
  }
  /* Which slot wins is the 0a60 scorer's business (planning rebuilds the
   * table around the colony too); what this case pins is that an act_state-0
   * unit ends the nation turn bound — +0x314c == 0x0b with a real goal tile
   * in +0x314d/e — through the unit's own bytes rather than a shadow. */
  if (ord != UNITS_ORDER_AI_SAIL || gx < 0 || gx > 15 || gy < 0 || gy > 15) {
    fprintf(stderr, "unit_ai_euro_20e6: idle-goal orders=%d goto=(%d,%d)\n", ord, gx, gy);
    return fail("act_state 0 must be handed a fresh goal as +0x314c=0x0b / +0x314d/e");
  }
  return 0;
}

static int unit_adjacent_act_state_takes_no_goal(void) {
  int gx = -1;
  int gy = -1;
  /* act_state 10 = FUN_521d_0a60 raw 87567's "a foreigner stands on one of my
   * eight neighbours"; raw 88164 gives such a unit no goal. */
  const int ord = goalwalk_binding_after_turn(10, &gx, &gy);
  if (ord == -2) {
    return fail("adjacent-goal fixture");
  }
  if (ord != 10) {
    fprintf(stderr, "unit_ai_euro_20e6: adjacent-goal orders=%d goto=(%d,%d)\n", ord, gx, gy);
    return fail("act_state 10 must not be handed a fresh goal");
  }
  return 0;
}

static int unit_border_park_beside_foreign_colony(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  quiet_5d04_planner(&f, nation);
  const int uid = park_setup(&f, nation, 2, 0);
  if (uid < 0) {
    fixture_free(&f);
    return fail("spawn artillery");
  }
  ai_euro_dispatcher_turn(&f.ctx, nation);
  const int moved = park_moved(&f, uid);
  fixture_free(&f);
  if (moved < 0) {
    return fail("artillery vanished");
  }
  if (moved) {
    return fail("0x46 arm: lone combat unit beside a foreign colony must stay put");
  }
  return 0;
}

static int unit_border_park_skipped_when_stacked(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  quiet_5d04_planner(&f, nation);
  const int uid = park_setup(&f, nation, 2, 1);
  if (uid < 0) {
    fixture_free(&f);
    return fail("spawn artillery (stacked)");
  }
  ai_euro_dispatcher_turn(&f.ctx, nation);
  const int moved = park_moved(&f, uid);
  fixture_free(&f);
  if (moved < 0) {
    return fail("artillery vanished (stacked)");
  }
  if (!moved) {
    return fail("0x46 arm must not fire for a unit that is not alone in its chain");
  }
  return 0;
}

static int unit_border_park_skipped_without_colony(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  quiet_5d04_planner(&f, nation);
  const int uid = park_setup(&f, nation, -1, 0);
  if (uid < 0) {
    fixture_free(&f);
    return fail("spawn artillery (no colony)");
  }
  ai_euro_dispatcher_turn(&f.ctx, nation);
  const int moved = park_moved(&f, uid);
  fixture_free(&f);
  if (moved < 0) {
    return fail("artillery vanished (no colony)");
  }
  if (!moved) {
    return fail("0x46 arm must not fire with no adjacent Euro settlement");
  }
  return 0;
}

static int unit_border_park_skipped_on_own_colony(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  quiet_5d04_planner(&f, nation);
  /* Same shape, but the adjacent colony belongs to the mover's own nation:
   * raw 89024 takes the arm only when `local_10 != uVar11`. */
  const int uid = park_setup(&f, nation, nation, 0);
  if (uid < 0) {
    fixture_free(&f);
    return fail("spawn artillery (own colony)");
  }
  ai_euro_dispatcher_turn(&f.ctx, nation);
  const int moved = park_moved(&f, uid);
  fixture_free(&f);
  if (moved < 0) {
    return fail("artillery vanished (own colony)");
  }
  if (!moved) {
    return fail("0x46 arm must not fire beside a colony of the unit's own nation");
  }
  return 0;
}

/*
 * FUN_521d_20e6 pre-LAB_4d2e gate (raw 90210-90219) and own-colony garrison
 * arm (raw 88584-88612) — both port_bugs.md #522.
 *
 * Shared fixture: a nation-0 colony at (9,8) held by one Soldier, war
 * declared, and an Artillery of nation 1 at (8,8) that already carries a far
 * course to (13,8) plus a full MP allotment. The mover is an Artillery so
 * ai_euro_land_try_adjacent_attack (the #521 stand-in, land war hunters only)
 * never runs and the only thing that can retarget it is the 20e6 scorer
 * itself; the neighbouring settlement keeps the Artillery-in-the-open zero
 * (raw 88911-88913) out of the way so the attack candidate can win the scan.
 *
 *   own_colony = 0 → raw 90217: the unit is busy (live course) but
 *                    FUN_281f_0984 finds a foreigner adjacent, so DOS goes to
 *                    LAB_4d2e anyway; the scored attack step replaces the
 *                    course and the defender falls.
 *   own_colony = 1 → raw 88604-88610: the same unit standing on one of its own
 *                    colonies with +0x8e >= 1 and no second armed unit in its
 *                    tile chain is a garrison — LAB_5899, no scan at all, so
 *                    the neighbouring colony is left alone.
 *
 * (The raw 88611-88612 surplus branch — two or more armed units in the chain
 * fall through to LAB_4d2e — has no separable outcome in this fixture: the
 * scan runs and commits the attack step, but a unit stepping out of its own
 * colony tile does not resolve the assault the way the colony-less mover does,
 * so both stacked and unstacked end the turn in place. It is covered
 * behaviourally by smoke_woi_ref01 instead.)
 */
/*
 * (No case here for the LAB_521d_5183 attack-tail hold, raw 89033-89039 /
 * port_bugs.md #955.) The gate only fires when the WINNING wander candidate is an
 * attack, and this file's synthetic fixtures cannot produce one: the attack arm
 * rejects any pairing under odds 0x0c outright (raw 88886-88954, score -= 999),
 * and every pairing tried here — Soldier vs Soldier in a foreign colony,
 * Artillery vs a lone unarmed colonist, over 200 RNG seeds — scores `saw_foe`
 * but never wins the direction. The gate is carried by its citation and by the
 * rest of the suite staying green; a real test needs a combat-odds fixture this
 * file does not have.
 */

static int gate_course_run(int own_colony, int* out_x, int* out_y, int* out_def_alive) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return -1;
  }
  quiet_5d04_planner(&f, nation);
  const int ai = park_add_artillery_type(&f);
  ai_diplo_declare_war(&f.col1, nation, 0);
  int ci = 0;
  if (own_colony) {
    treasure_add_colony(&f, ci, nation, 8, 8);
    f.colonies.colonies[ci].labor_shortage = 3;
    f.colonies.colonies[ci].garrison_quota = 3;
    f.map.layer3[8 * f.map.width + 8] = (uint8_t)(nation << 4);
    ci++;
  }
  treasure_add_colony(&f, ci, 0, 9, 8);
  f.map.layer3[8 * f.map.width + 9] = 0;
  const int did = units_spawn(&f.units, 1, 9, 8);
  ColonizeUnit* du = units_get(&f.units, did);
  if (du) {
    du->nation_id = 0;
    du->moves = 0;
    du->orders = 0;
  }
  const int uid = units_spawn_allow_stack(&f.units, ai, 8, 8);
  ColonizeUnit* u = units_get(&f.units, uid);
  if (!u) {
    fixture_free(&f);
    return -1;
  }
  u->nation_id = nation;
  u->moves = units_max_mp(&f.units, uid);
  u->orders = UNITS_ORDER_AI_MOVE;
  u->goto_x = 13;
  u->goto_y = 8;
  ai_euro_dispatcher_turn(&f.ctx, nation);
  const ColonizeUnit* r = units_get_const(&f.units, uid);
  const ColonizeUnit* d = units_get_const(&f.units, did);
  const int ok = (r && r->active);
  if (ok) {
    *out_x = r->x;
    *out_y = r->y;
  }
  /* "Alive" = still an armed defender. A beaten Soldier becomes a Colonist;
   * on a colony tile it retains its nation until the colony is captured. */
  *out_def_alive =
    (d && d->active && d->nation_id == 0 && d->type_index == 1) ? 1 : 0;
  fixture_free(&f);
  return ok ? 0 : -1;
}

static int unit_gate_adjacent_foe_reaches_scorer(void) {
  int x = -1;
  int y = -1;
  int def_alive = -1;
  if (gate_course_run(0, &x, &y, &def_alive) != 0) {
    return fail("gate course fixture (foe)");
  }
  /* DOS 1b0e raw 100648-100650 enables colony capture only after beating
   * its temporary defender (bVar28). This attack demotes the field Soldier
   * and exhausts MP, so the colony is not captured in the same act. */
  const int expected_x = 8;
  if (def_alive || x != expected_x || y != 8) {
    fprintf(stderr, "unit_ai_euro_20e6: gate mover at (%d,%d), defender alive=%d\n", x, y,
            def_alive);
    return fail("raw 90217: an adjacent foreigner must send a busy unit to LAB_4d2e");
  }
  return 0;
}

/*
 * (Deleted 2026-09-23, port_bugs.md #760.) unit_garrison_hold_blocks_scorer lived
 * here, asserting that an Artillery on its own colony garrisons instead of
 * scanning. It passed only because of the invented "Artillery fortify" act arm
 * (which read garrison_quota) and cannot be satisfied through the real DOS
 * gate: raw 88584-88590 holds a unit at LAB_5899 only when the colony's
 * labor_shortage (+0x8e) is >= 1 or the unit carries the 0a60 admission stamp
 * +0x314b == 'A', and this fixture has neither by the time the unit acts (the
 * AI colony tick rewrites +0x8e unconditionally every turn). The LAB_5899 arm
 * itself is exercised through ai_euro_20e6_land_arms.
 */

/* DOS FUN_1427_09dc raw 7927-7968: an unoccupied probe tile uses
 * terrain domains for units, but a settlement is detected across a coast. */
static int unit_adjacent_foreign_domains(void) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) return 1;
  f.map.terrain[8 * 16 + 8] = 25;
  const int uid = units_spawn(&f.units, 1, 9, 8);
  ColonizeUnit* u = units_get(&f.units, uid);
  if (!u) {
    fixture_free(&f);
    return fail("adjacency spawn");
  }
  u->nation_id = 0;
  const int coastal_unit = ai_euro_20e6_adjacent_foreign_09dc(&f.ctx, 8, 8, 1);
  f.map.terrain[8 * 16 + 8] = 2;
  f.map.layer3[8 * 16 + 8] = 1;
  f.map.layer3[8 * 16 + 9] = 2;
  const int land_unit = ai_euro_20e6_adjacent_foreign_09dc(&f.ctx, 8, 8, 1);
  f.map.terrain[8 * 16 + 8] = 25;
  treasure_add_colony(&f, 0, 0, 9, 8);
  const int coastal_colony = ai_euro_20e6_adjacent_foreign_09dc(&f.ctx, 8, 8, 1);
  fixture_free(&f);
  if (coastal_unit || !land_unit || !coastal_colony) {
    return fail("09dc must distinguish settlement presence from unit terrain domain");
  }
  return 0;
}

/* Explorer Soldier on the coast of a 16x16 plain (ocean row y=3, open sea),
 * no own colony, one dispatcher turn. Returns 1 when it founded a colony on
 * its own tile (8,4), 0 when not, -1 on fixture failure. */
static int explorer_founds_on_own_tile(int buggy) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return -1;
  }
  for (int x = 0; x < 16; ++x) {
    f.map.terrain[3 * 16 + x] = 25;
    f.map.layer3[3 * 16 + x] = 1; /* open ocean */
  }
  const int sid = units_spawn(&f.units, 1, 8, 4);
  ColonizeUnit* s = units_get(&f.units, sid);
  if (!s) {
    fixture_free(&f);
    fail("spawn explorer");
    return -1;
  }
  s->nation_id = nation;
  s->moves = 1 * UNITS_MP_PER_TILE;
  s->orders = 0;
  dos_buggy_behavior_set(buggy != 0);
  ai_euro_dispatcher_turn(&f.ctx, nation);
  dos_buggy_behavior_set(true);
  const int founded = colonies_id_at(&f.colonies, 8, 4) >= 0;
  fixture_free(&f);
  return founded;
}

/* TB-9: fixed, the scan's +0x10 lands on the unit's own tile, so a coastal
 * explorer founds where it stands; DOS gives it to tile (0,0) and walks on. */
static int unit_explorer_own_tile_bonus_fixed(void) {
  const int dos = explorer_founds_on_own_tile(1);
  const int fixed = explorer_founds_on_own_tile(0);
  if (dos != 0 || fixed != 1) {
    fprintf(stderr, "dos=%d fixed=%d\n", dos, fixed);
    return fail("TB-9: the own-tile bonus must apply only when fixed");
  }
  return 0;
}

/* TB-27: fixed, a land colony beside a water centre fails the centre medium
 * test (DOS overwrites the medium and counts it); a land centre still counts. */
static int unit_adjacent_foreign_medium_fixed(void) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) return 1;
  f.map.terrain[8 * 16 + 8] = 25;
  treasure_add_colony(&f, 0, 0, 9, 8);
  const int dos_water = ai_euro_20e6_adjacent_foreign_09dc(&f.ctx, 8, 8, 1);
  dos_buggy_behavior_set(false);
  const int fixed_water = ai_euro_20e6_adjacent_foreign_09dc(&f.ctx, 8, 8, 1);
  f.map.terrain[8 * 16 + 8] = 2;
  const int fixed_land = ai_euro_20e6_adjacent_foreign_09dc(&f.ctx, 8, 8, 1);
  dos_buggy_behavior_set(true);
  fixture_free(&f);
  if (!dos_water || fixed_water || !fixed_land) {
    return fail("TB-27: fixed 09dc must keep the centre medium");
  }
  return 0;
}

/* LAB_5a78 raw 90406-90420 reads treaty bit 0x40, not the war bit.
 * A border hull reaches this tail without any intervening movement bands. */
static int unit_ship_idle_tail_treaty(void) {
  const uint8_t relations[] = {AI_DIPLO_PEACE, AI_DIPLO_WAR, AI_DIPLO_MET, 0};
  for (unsigned i = 0; i < sizeof(relations) / sizeof(relations[0]); ++i) {
    Fixture f;
    if (fixture_init(&f, 1) != 0) return 1;
    f.map.terrain[8 * 16] = 25;
    treasure_add_colony(&f, 0, 0, 1, 8);
    const int id = units_spawn(&f.units, 2, 0, 8);
    ColonizeUnit* u = units_get(&f.units, id);
    if (!u) { fixture_free(&f); return fail("border hull spawn"); }
    u->nation_id = 1;
    u->orders = UNITS_ORDER_FORTIFY;
    u->moves = units_max_mp(&f.units, id);
    ai_diplo_write(&f.col1, 1, 0, relations[i]);
    ai_euro_act_ship_dos(&f.ctx, u, 1);
    const int expected = relations[i] == AI_DIPLO_PEACE ? UNITS_ORDER_NONE : UNITS_ORDER_FORTIFY;
    const int actual = u->orders;
    fixture_free(&f);
    if (actual != expected) return fail("idle hull must clear its order only beside a treaty colony");
  }
  return 0;
}

/* DOS 5d04 -> 0346 departs before any unit's 5b66 act, including the
 * voyage reseed. Damaged hulls stay at the dock through the unit wave. */
static int unit_europe_departure_runs_during_planning(void) {
  for (int damaged = 0; damaged < 2; ++damaged) {
    Fixture f;
    if (fixture_init(&f, 1) != 0) return 1;
    quiet_5d04_planner(&f, 1);
    f.col1.stuff.ship_cargo_totals[1] = 2;
    const int id = units_spawn(&f.units, 2, 237, 237);
    ColonizeUnit* ship = units_get(&f.units, id);
    if (!ship) { fixture_free(&f); return fail("planning hull spawn"); }
    ship->nation_id = 1;
    ship->goto_x = 10;
    ship->goto_y = 8;
    ship->col1_flags15 = damaged ? 0x80 : 0;
    /* The slot's 6d8e entry reseed records the 83a6 word the voyage roll reseeds to. */
    ai_nation_reseed(&f.ctx);
    ai_euro_nation_planning(&f.ctx, 1);
    dos_rng_set_83a6(-1);
    const int lane = damaged ? 237 : 233;
    if (ship->x != lane || ship->y != lane ||
        (!damaged && (ship->col1_counter16 != 1 || f.rng.state != 23932311u))) {
      fixture_free(&f);
      return fail("5d04 must depart healthy hulls and roll the voyage before unit acts");
    }
    /* The damaged hull stays docked: the wave pass skips x >= 128. */
    fixture_free(&f);
  }
  return 0;
}

/* #1964: an improved nation past the #1932 hold cap still buys a warship
 * out of twice its price in free gold, up to AI_EURO_WARSHIPS of its kind: a
 * Frigate when no nation has more colonists (at just its price once a rival
 * owns a Privateer), else a Privateer. Returns the ships of `kind` bought by
 * nation 1 holding `held` of it, or -1. */
static int improved_warships_bought(int kind, int held, long gold, bool rival_bigger, bool rival_privateer,
                                    bool de_witt) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) {
    return -1;
  }
  static ColonizeMsgCatalog names;
  assets_msg_init(&names);
  if (!assets_msg_load_file(&names, "COLONIZE/NAMES.TXT") || !units_load_types(&f.units, &names)) {
    assets_msg_free(&names);
    fixture_free(&f);
    return -1;
  }
  if (rival_bigger) {
    treasure_add_colony(&f, 0, 2, 8, 8);
  }
  quiet_5d04_planner(&f, 1);
  f.col1.player[1].control = 1;
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  f.col1.nation[1].gold = (int32_t)gold;
  f.col1.stuff.ship_cargo_totals[1] = 100; /* past the hold cap: no DOS arm */
  f.col1.stuff.unit_type_counts[1][kind] = (uint8_t)held;
  f.col1.stuff.unit_type_counts[2][UNITS_KIND_PRIVATEER] = rival_privateer ? 1 : 0;
  if (de_witt) { /* #1981: the census Privateer is known only through de Witt */
    f.col1.nation[1].founding_fathers[FF_JAN_DE_WITT / 8] |= (uint8_t)(1u << (FF_JAN_DE_WITT % 8));
  }
  ai_euro_nation_planning(&f.ctx, 1);
  int n = 0;
  for (int i = 0; i < units_slot_end(&f.units); ++i) {
    const ColonizeUnit* u = &f.units.units[i];
    n += u->active && u->nation_id == 1 && units_type_kind(units_type(&f.units, u->type_index)) == kind;
  }
  mods_campaign_set(0);
  fixture_free(&f);
  assets_msg_free(&names);
  return n;
}

static int unit_improved_buys_warship_by_strength(void) {
  if (improved_warships_bought(UNITS_KIND_PRIVATEER, 0, 4000, true, false, true) != 1) {
    return fail("weaker nation, 4000 gold: want a Privateer");
  }
  if (improved_warships_bought(UNITS_KIND_PRIVATEER, 0, 3000, true, false, true) != 0) {
    return fail("under twice the price: no Privateer");
  }
  if (improved_warships_bought(UNITS_KIND_PRIVATEER, AI_EURO_WARSHIPS, 10000, true, false, true) != 0) {
    return fail("Privateers at the cap: no more");
  }
  if (improved_warships_bought(UNITS_KIND_PRIVATEER, 0, 10000, false, false, true) != 0 ||
      improved_warships_bought(UNITS_KIND_FRIGATE, 0, 10000, false, false, true) != 1) {
    return fail("strongest nation: want a Frigate, no Privateer");
  }
  if (improved_warships_bought(UNITS_KIND_FRIGATE, 0, 6000, false, false, true) != 0 ||
      improved_warships_bought(UNITS_KIND_FRIGATE, 0, 6000, false, true, true) != 1) {
    return fail("strongest nation, 6000 gold: a Frigate only once a rival owns a Privateer");
  }
  if (improved_warships_bought(UNITS_KIND_FRIGATE, 0, 6000, false, true, false) != 0) {
    return fail("#1981: a rival Privateer it neither watches nor knows of through de Witt");
  }
  return 0;
}

/* #1965: an improved Frigate steps toward a rival's Privateer in range and
 * attacks one beside it (no war needed); out of range it keeps the DOS act.
 * Returns the Frigate's x after one act, or -1 (-2 when a Privateer beside
 * it drew no naval combat). */
static int improved_frigate_hunt_x(int privateer_x) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) {
    return -1;
  }
  static ColonizeMsgCatalog names;
  assets_msg_init(&names);
  if (!assets_msg_load_file(&names, "COLONIZE/NAMES.TXT") || !units_load_types(&f.units, &names)) {
    assets_msg_free(&names);
    fixture_free(&f);
    return -1;
  }
  for (size_t i = 0; i < f.map.tile_count; ++i) {
    f.map.terrain[i] = 25; /* ocean */
  }
  f.col1.player[1].control = 1;
  f.col1.player[2].control = 1;
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  const int fid = units_spawn(&f.units, units_kind_type_index(&f.units, UNITS_KIND_FRIGATE), 3, 8);
  const int pid = units_spawn(&f.units, units_kind_type_index(&f.units, UNITS_KIND_PRIVATEER), privateer_x, 8);
  ColonizeUnit* fr = units_get(&f.units, fid);
  ColonizeUnit* pr = units_get(&f.units, pid);
  int x = -1;
  if (fr && pr) {
    fr->nation_id = 1;
    pr->nation_id = 2;
    fr->moves = units_max_mp(&f.units, fid);
    g_units_last_enter_reason = COLONIZE_ENTER_OK;
    ai_euro_act_ship_dos(&f.ctx, fr, 1);
    fr = units_get(&f.units, fid);
    pr = units_get(&f.units, pid);
    x = fr && fr->active ? fr->x : 99;
    if (privateer_x == 4 && g_units_last_enter_reason != COLONIZE_ENTER_COMBAT_NAVAL) {
      x = -2; /* no naval combat (the Privateer may evade, so not the outcome) */
    }
  }
  mods_campaign_set(0);
  fixture_free(&f);
  assets_msg_free(&names);
  return x;
}

/* #1965: with no raider near, an empty improved Frigate sails to its loaded
 * cargo hull and stays on its tile. Returns the Frigate's x after two turns. */
static int improved_frigate_escort_x(void) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) {
    return -1;
  }
  static ColonizeMsgCatalog names;
  assets_msg_init(&names);
  if (!assets_msg_load_file(&names, "COLONIZE/NAMES.TXT") || !units_load_types(&f.units, &names)) {
    assets_msg_free(&names);
    fixture_free(&f);
    return -1;
  }
  for (size_t i = 0; i < f.map.tile_count; ++i) {
    f.map.terrain[i] = 25; /* ocean */
  }
  f.col1.player[1].control = 1;
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  const int fid = units_spawn(&f.units, units_kind_type_index(&f.units, UNITS_KIND_FRIGATE), 3, 8);
  const int gid = units_spawn(&f.units, units_kind_type_index(&f.units, UNITS_KIND_GALLEON), 6, 8);
  ColonizeUnit* fr = units_get(&f.units, fid);
  ColonizeUnit* ga = units_get(&f.units, gid);
  int x = -1;
  if (fr && ga) {
    fr->nation_id = 1;
    ga->nation_id = 1;
    ga->hold_goods_type[0] = COLONIZE_CARGO_FURS;
    ga->hold_goods_amount[0] = 100;
    for (int turn = 0; turn < 2; ++turn) {
      fr = units_get(&f.units, fid);
      fr->moves = units_max_mp(&f.units, fid);
      ai_euro_act_ship_dos(&f.ctx, fr, 1);
      fr = units_get(&f.units, fid);
      while (fr && fr->active && units_remaining_mp(&f.units, fid) > 0 && fr->x != 6) {
        ai_euro_act_ship_dos(&f.ctx, fr, 1); /* the drain re-acts a hull with moves left */
        fr = units_get(&f.units, fid);
      }
    }
    x = fr && fr->active && fr->y == 8 ? fr->x : 99;
  }
  mods_campaign_set(0);
  fixture_free(&f);
  assets_msg_free(&names);
  return x;
}

static int unit_improved_frigate_escorts_hull(void) {
  if (improved_frigate_escort_x() != 6) {
    return fail("loaded Galleon 3 tiles off: the Frigate must join its tile");
  }
  return 0;
}

/* #1966: a Privateer off an own Custom House colony draws the nearest empty
 * Frigate from beyond the hunt range. Returns 1 when the Frigate's first act
 * aimed it at the Privateer, 0 if not, -1 on fixture failure. */
static int improved_frigate_blockade_x(void) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) {
    return -1;
  }
  static ColonizeMsgCatalog names;
  assets_msg_init(&names);
  if (!assets_msg_load_file(&names, "COLONIZE/NAMES.TXT") || !units_load_types(&f.units, &names) ||
      !colonies_load_buildings(&f.colonies, &names)) {
    assets_msg_free(&names);
    fixture_free(&f);
    return -1;
  }
  for (size_t i = 0; i < f.map.tile_count; ++i) {
    f.map.terrain[i] = 25; /* ocean */
  }
  f.map.terrain[11 * 16 + 14] = 3;
  treasure_add_colony(&f, 0, 1, 14, 11);
  f.colonies.colonies[0].has_building[colonies_building_row(&f.colonies, COLONY_BUILDING_CUSTOM_HOUSE)] = true;
  f.col1.player[1].control = 1;
  f.col1.player[2].control = 1;
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  const int fid = units_spawn(&f.units, units_kind_type_index(&f.units, UNITS_KIND_FRIGATE), 1, 8);
  const int pid = units_spawn(&f.units, units_kind_type_index(&f.units, UNITS_KIND_PRIVATEER), 13, 8);
  ColonizeUnit* fr = units_get(&f.units, fid);
  ColonizeUnit* pr = units_get(&f.units, pid);
  int x = -1;
  if (fr && pr) {
    fr->nation_id = 1;
    pr->nation_id = 2;
    fr->moves = units_max_mp(&f.units, fid);
    ai_euro_act_ship_dos(&f.ctx, fr, 1);
    fr = units_get(&f.units, fid);
    x = fr && fr->active && fr->goto_x == 13 && fr->goto_y == 8 && fr->x == 2;
  }
  mods_campaign_set(0);
  fixture_free(&f);
  assets_msg_free(&names);
  return x;
}

static int unit_improved_frigate_breaks_blockade(void) {
  if (improved_frigate_blockade_x() != 1) {
    return fail("Privateer 12 tiles off beside a Custom House: the Frigate must sail at it");
  }
  return 0;
}

static int unit_improved_frigate_hunts_privateer(void) {
  const int far = improved_frigate_hunt_x(9);
  if (far <= 3) {
    fprintf(stderr, "frigate x %d\n", far);
    return fail("Privateer 6 tiles off: the Frigate must close in");
  }
  if (improved_frigate_hunt_x(4) == -2) {
    return fail("Privateer beside the Frigate: it must attack");
  }
  return 0;
}

/* DOS 0a60 uses the census taken before Europe's purchases. */
static int unit_spare_ship_uses_census(void) {
  for (int count = 1; count <= 2; ++count) {
    Fixture f;
    if (fixture_init(&f, 1) != 0) return 1;
    const int first = units_spawn(&f.units, 2, 233, 233);
    const int second = units_spawn_allow_stack(&f.units, 2, 233, 233);
    ColonizeUnit* a = units_get(&f.units, first);
    ColonizeUnit* b = units_get(&f.units, second);
    if (!a || !b) { fixture_free(&f); return fail("spare hull spawn"); }
    a->nation_id = b->nation_id = 1;
    f.col1.stuff.unit_type_counts[1][UNITS_KIND_CARAVEL] = count;
    ai_euro_colony_goals(&f.ctx, 1);
    const int first_spare = (a->col1_flags15 & AI_EURO_F3148_SPARE) != 0;
    const int second_spare = (b->col1_flags15 & AI_EURO_F3148_SPARE) != 0;
    fixture_free(&f);
    if (first_spare != (count == 2) || second_spare) {
      return fail("spare mark must use census and mark at most one hull");
    }
  }
  return 0;
}

/* DOS 0a60 records adjacency in act_state 10, not a land CONTACT goal. */
static int unit_land_contact_does_not_create_goal(void) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) return 1;
  const int id = units_spawn(&f.units, 1, 8, 8);
  const int foe = units_spawn(&f.units, 1, 9, 8);
  ColonizeUnit* u = units_get(&f.units, id);
  ColonizeUnit* v = units_get(&f.units, foe);
  if (!u || !v) { fixture_free(&f); return fail("land contact spawn"); }
  u->nation_id = 1;
  v->nation_id = 2;
  f.map.layer3[8 * 16 + 9] = 2 << 4;
  f.map.layer2[8 * 16 + 9] = MAP_OCCUPANCY_HAS_UNIT;
  ai_diplo_write(&f.col1, 1, 2, AI_DIPLO_WAR);
  ai_euro_colony_goals(&f.ctx, 1);
  const int priority = ai_goals_max_primary_prio(1, 9, 8, AI_GOAL_CONTACT);
  const int order = u->orders;
  fixture_free(&f);
  if (priority || order != 10) return fail("land contact must mark adjacency without a goal");
  return 0;
}

/* raw 88987-89009, the LAB_4d2e park arms: 'B' (0x42, flag bit0, a Frigate)
 * needs local_2e != 0 and a CONTACT prio 1..4; 'e' (0x65, flag bit2, a
 * Soldier) any ESCORT prio and no local_2e test; both need no stackmate. */
static int unit_4d2e_park_arms_gates(void) {
  static const struct {
    int dos_type, home_dist, code, prio, stack, want;
    const char* what;
  } k_cases[] = {
    {17, 3, AI_GOAL_CONTACT, 4, 1, 0x42, "'B' parks off a colony at prio 4"},
    {17, 0, AI_GOAL_CONTACT, 4, 1, 0, "'B' skips its own colony (local_2e == 0)"},
    {17, 3, AI_GOAL_CONTACT, 5, 1, 0, "'B' prio cap: 5 does not park"},
    {17, 3, AI_GOAL_CONTACT, 4, 2, 0, "'B' with a stackmate does not park"},
    {1, 0, AI_GOAL_ESCORT, 7, 1, 0x65, "'e' parks in its own colony, no prio cap"},
    {1, 3, AI_GOAL_ESCORT, 4, 2, 0, "'e' with a stackmate does not park"},
    {1, 3, AI_GOAL_CONTACT, 4, 1, 0, "'e' reads ESCORT, not CONTACT"},
  };
  for (int i = 0; i < (int)(sizeof(k_cases) / sizeof(k_cases[0])); ++i) {
    Fixture f;
    if (fixture_init(&f, 1) != 0) return 1;
    ColonizeUnit* u = units_get(&f.units, units_spawn(&f.units, 1, 8, 8));
    if (!u || (k_cases[i].stack > 1 && units_spawn_allow_stack(&f.units, 1, 8, 8) < 0)) {
      fixture_free(&f);
      return fail("park arm spawn");
    }
    u->nation_id = 1;
    u->col1_ai_plan = 0;
    ai_goals_upsert_primary(1, 8, 8, k_cases[i].code, k_cases[i].prio);
    Ai20e6Unit s;
    memset(&s, 0, sizeof(s));
    s.nation = 1;
    s.x = 8;
    s.y = 8;
    s.dos_type = k_cases[i].dos_type;
    s.home_dist = k_cases[i].home_dist;
    const int parked = ai_euro_20e6_park_arms_4d2e(&f.ctx, u, &s);
    const int plan = u->col1_ai_plan;
    fixture_free(&f);
    if (parked != (k_cases[i].want != 0) || (parked && plan != k_cases[i].want)) {
      fprintf(stderr, "case %d (%s): parked %d plan 0x%x\n", i, k_cases[i].what, parked, plan);
      return fail("4d2e park arm gate");
    }
  }
  return 0;
}

/* DOS 0a60's military approach requires presence and enough defenders. */
static int unit_foreign_colony_military_goal_gates(void) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) return 1;
  treasure_add_colony(&f, 0, 2, 9, 8);
  f.colonies.colonies[0].population = 8;
  f.col1.head.turn = 5;
  f.map.layer3[8 * 16 + 9] = (2 << 4) | 3;
  const int id = units_spawn(&f.units, 1, 8, 8);
  ColonizeUnit* u = units_get(&f.units, id);
  if (!u) { fixture_free(&f); return fail("approach unit spawn"); }
  u->nation_id = 1;
  f.map.layer3[8 * 16 + 8] = (1 << 4) | 3;
  ai_diplo_write(&f.col1, 1, 2, AI_DIPLO_WAR);
  ai_euro_colony_goals(&f.ctx, 1);
  if (ai_goals_max_primary_prio(1, 9, 8, AI_GOAL_MILITARY)) {
    fixture_free(&f);
    return fail("war and live units must not bypass the census presence gate");
  }
  f.col1.stuff.land_unit_counts_by_continent[1 * 16 + 3] = 1;
  ai_goals_reset();
  ai_euro_colony_goals(&f.ctx, 1);
  if (ai_goals_max_primary_prio(1, 9, 8, AI_GOAL_MILITARY) != 5) {
    fixture_free(&f);
    return fail("valid DOS military approach must remain live");
  }
  f.colonies.colonies[0].population = 1;
  ai_goals_reset();
  ai_euro_colony_goals(&f.ctx, 1);
  const int weak_priority = ai_goals_max_primary_prio(1, 9, 8, AI_GOAL_MILITARY);
  fixture_free(&f);
  if (weak_priority) return fail("war must not bypass the defender-count gate");
  return 0;
}

/* mods.scout_spying: human colony at (9,8) slot 0, AI nation 1 Scout at (5,8). */
static int spy_setup(Fixture* f) {
  if (fixture_init(f, 1) != 0) return 1;
  f->units.type_count = 6;
  snprintf(f->units.types[5].name, sizeof(f->units.types[5].name), "Scout");
  f->units.types[5].movement = 4;
  f->units.types[5].attack = 1;
  f->units.types[5].domain = COLONIZE_UNIT_DOMAIN_LAND;
  treasure_add_colony(f, 0, 0, 9, 8);
  f->map.layer3[8 * 16 + 9] = 3;
  f->map.layer3[8 * 16 + 5] = 3;
  f->col1.player[1].control = 1;
  return 0;
}

/* Mod off: every hook hands back the DOS value and leaves the unit alone. */
static int unit_spy_mod_off(void) {
  Fixture f;
  if (spy_setup(&f) != 0) return 1;
  ai_euro_spy_reset();
  mods_campaign_set(0);
  Ai20e6Unit s;
  memset(&s, 0, sizeof(s));
  s.nation = 1;
  s.dos_type = UNITS_KIND_SCOUT;
  s.cid = 3;
  int err = 0;
  for (int t = 0; t < 40 && !err; ++t) {
    f.col1.head.turn = (uint16_t)t;
    const int id = units_spawn(&f.units, 5, 8, 8);
    ColonizeUnit* u = units_get(&f.units, id);
    u->nation_id = 1;
    u->col1_ai_plan = AI_EURO_SPY_PLAN;
    err = ai_euro_spy_seen_strength(&f.ctx, 1, 9, 8, 1000) != 1000 ||
          ai_euro_spy_dispatch_arm(&f.ctx, u, &s) || ai_euro_spy_try_infiltrate(&f.ctx, u, 9, 8) ||
          ai_euro_spy_keeps_course(&f.ctx, u) || u->col1_ai_plan != AI_EURO_SPY_PLAN ||
          !units_get(&f.units, id);
    units_despawn(&f.units, id);
  }
  uint8_t buf[AI_EURO_SPY_EXPORT_MAX];
  const size_t n = ai_euro_spy_export(buf);
  fixture_free(&f);
  if (err) return fail("mod off must leave every hook at the DOS value");
  if (n != 0) return fail("mod off must keep no intel");
  return 0;
}

static int unit_spy_fog(void) {
  Fixture f;
  if (spy_setup(&f) != 0) return 1;
  ai_euro_spy_reset();
  mods_campaign_set(1u << MOD_SCOUT_SPYING);
  int varied = 0;
  for (int t = 0; t < 40; ++t) {
    f.col1.head.turn = (uint16_t)t;
    const int seen = ai_euro_spy_seen_strength(&f.ctx, 1, 9, 8, 1000);
    if (seen < 500 || seen > 1500 || seen != ai_euro_spy_seen_strength(&f.ctx, 1, 9, 8, 1000)) {
      mods_campaign_set(0);
      fixture_free(&f);
      return fail("fog must stay within +-50% and hold for the turn");
    }
    varied |= seen != 1000;
  }
  /* The human's own view is never fogged. */
  const int own = ai_euro_spy_seen_strength(&f.ctx, 0, 9, 8, 1000);
  mods_campaign_set(0);
  fixture_free(&f);
  if (!varied) return fail("fog never moved the strength");
  if (own != 1000) return fail("the human nation must not be fogged");
  return 0;
}

static int unit_spy_dispatch_infiltrate_intel(void) {
  Fixture f;
  if (spy_setup(&f) != 0) return 1;
  ai_euro_spy_reset();
  mods_campaign_set(1u << MOD_SCOUT_SPYING);
  const ColonizeDosRng rng_before = f.rng;
  Ai20e6Unit s;
  memset(&s, 0, sizeof(s));
  s.nation = 1;
  s.dos_type = UNITS_KIND_SCOUT;
  s.cid = 3;
  int sent_turn = -1;
  int err = 0;
  for (int t = 0; t < 2000 && sent_turn < 0 && !err; ++t) {
    f.col1.head.turn = (uint16_t)t;
    const int id = units_spawn(&f.units, 5, 5, 8);
    ColonizeUnit* u = units_get(&f.units, id);
    u->nation_id = 1;
    if (ai_euro_spy_dispatch_arm(&f.ctx, u, &s)) {
      sent_turn = t;
      err = t % 10 != 0 || u->col1_ai_plan != AI_EURO_SPY_PLAN || u->goto_x != 9 || u->goto_y != 8;
    } else {
      units_despawn(&f.units, id);
    }
  }
  if (err || sent_turn < 0) {
    mods_campaign_set(0);
    fixture_free(&f);
    return fail(err ? "dispatch must fire on a 10-turn beat and aim at the colony" : "no dispatch in 2000 turns");
  }
  /* Arrival: walk both outcomes over successive attempts. */
  int caught = 0;
  int infiltrated = -1;
  for (int t = 0; t < 400 && (!caught || infiltrated < 0); ++t) {
    f.col1.head.turn = (uint16_t)(1000 + t);
    const int id = units_spawn(&f.units, 5, 8, 8);
    ColonizeUnit* u = units_get(&f.units, id);
    u->nation_id = 1;
    u->col1_ai_plan = AI_EURO_SPY_PLAN;
    const int horses = f.colonies.colonies[0].stock[COLONIZE_CARGO_HORSES];
    if (!ai_euro_spy_try_infiltrate(&f.ctx, u, 9, 8)) {
      err = 1;
      break;
    }
    if (units_get(&f.units, id)) {
      infiltrated = 1000 + t; /* the latest success owns the intel stamp */
      units_despawn(&f.units, id);
    } else {
      caught = 1;
      err = f.colonies.colonies[0].stock[COLONIZE_CARGO_HORSES] != horses + 100;
      if (err) break;
    }
  }
  if (err || !caught || infiltrated < 0) {
    mods_campaign_set(0);
    fixture_free(&f);
    return fail(err ? "an attempt must resolve; capture adds 100 horses" : "both outcomes must occur");
  }
  /* Fresh intel = the snapshot (no defenders: 0) for 10 turns, then fog. */
  f.col1.head.turn = (uint16_t)(infiltrated + 9);
  const int fresh = ai_euro_spy_seen_strength(&f.ctx, 1, 9, 8, 1000);
  /* A Soldier beside the colony outweighs a 0 snapshot: prio-8 target. */
  const int sold = units_spawn(&f.units, 1, 8, 8);
  units_get(&f.units, sold)->nation_id = 1;
  ai_goals_reset();
  ai_euro_spy_prime_target(&f.ctx, 1, 0, 3);
  const int prio = ai_goals_max_primary_prio(1, 9, 8, AI_GOAL_MILITARY);
  /* Save round trip moves the colony to a new slot; intel follows the tile. */
  uint8_t buf[AI_EURO_SPY_EXPORT_MAX];
  const size_t n = ai_euro_spy_export(buf);
  f.colonies.colonies[3] = f.colonies.colonies[0];
  f.colonies.colonies[0].active = false;
  ai_euro_spy_import(buf, n, &f.colonies);
  const int moved = ai_euro_spy_seen_strength(&f.ctx, 1, 9, 8, 1000);
  f.col1.head.turn = (uint16_t)(infiltrated + 10);
  const int stale = ai_euro_spy_seen_strength(&f.ctx, 1, 9, 8, 1000);
  const int rng_same = memcmp(&rng_before, &f.rng, sizeof(rng_before)) == 0;
  mods_campaign_set(0);
  ai_euro_spy_reset();
  fixture_free(&f);
  if (fresh != 0) return fail("fresh intel must return the snapshot");
  if (prio != 8) return fail("weak scouted colony must become a prio-8 military goal");
  if (n == 0 || moved != 0) return fail("intel must survive export/import keyed by tile");
  if (stale < 500) return fail("intel must expire after 10 turns");
  if (!rng_same) return fail("spy rolls must not draw from the DOS RNG");
  return 0;
}

/* A spy course outlives the nation-turn housekeeping (0a60 clears every
 * other >= 10 course): a Scout 13 tiles out still heads for the colony. */
static int unit_spy_course_survives_turn(void) {
  Fixture f;
  if (spy_setup(&f) != 0) return 1;
  for (int x = 0; x < 16; ++x) f.map.layer3[8 * 16 + x] = 3;
  f.colonies.colonies[0].x = 14;
  quiet_5d04_planner(&f, 1);
  ai_euro_spy_reset();
  mods_campaign_set(1u << MOD_SCOUT_SPYING);
  const int id = units_spawn(&f.units, 5, 1, 8);
  ColonizeUnit* u = units_get(&f.units, id);
  u->nation_id = 1;
  u->moves = 4 * UNITS_MP_PER_TILE;
  u->col1_ai_plan = AI_EURO_SPY_PLAN;
  ai_euro_set_goto(u, AI_EURO_ACT_GOAL, 14, 8);
  f.col1.head.turn = 7; /* not a dispatch beat: only the kept course can aim it */
  ai_euro_dispatcher_turn(&f.ctx, 1);
  u = units_get(&f.units, id);
  const int ok = u && u->col1_ai_plan == AI_EURO_SPY_PLAN && u->goto_x == 14 && u->goto_y == 8;
  if (!ok) {
    fprintf(stderr, "scout plan=%d orders=%d at (%d,%d) goto (%d,%d)\n", u ? u->col1_ai_plan : -1,
            u ? u->orders : -1, u ? u->x : -1, u ? u->y : -1, u ? u->goto_x : -1, u ? u->goto_y : -1);
  }
  mods_campaign_set(0);
  ai_euro_spy_reset();
  fixture_free(&f);
  return ok ? 0 : fail("spy course must survive the nation-turn housekeeping");
}

/* No spying during the War of Independence: no fog, no attempt, no target,
 * and a Scout sent before the war drops 'S'. */
static int unit_spy_stops_in_war(void) {
  Fixture f;
  if (spy_setup(&f) != 0) return 1;
  ai_euro_spy_reset();
  mods_campaign_set(1u << MOD_SCOUT_SPYING);
  f.col1.head.game_options.woi = 1;
  const int id = units_spawn(&f.units, 5, 8, 8);
  ColonizeUnit* u = units_get(&f.units, id);
  u->nation_id = 1;
  u->col1_ai_plan = AI_EURO_SPY_PLAN;
  const bool keeps = ai_euro_spy_keeps_course(&f.ctx, u);
  int fogged = 0;
  for (int t = 0; t < 20; ++t) {
    f.col1.head.turn = (uint16_t)t;
    fogged |= ai_euro_spy_seen_strength(&f.ctx, 1, 9, 8, 1000) != 1000;
  }
  const int horses = f.colonies.colonies[0].stock[COLONIZE_CARGO_HORSES];
  const bool ended = ai_euro_spy_try_infiltrate(&f.ctx, u, 9, 8);
  const bool dropped = units_get(&f.units, id) && u->col1_ai_plan == 0 &&
                       f.colonies.colonies[0].stock[COLONIZE_CARGO_HORSES] == horses;
  u->col1_ai_plan = AI_EURO_SPY_PLAN;
  Ai20e6Unit s;
  memset(&s, 0, sizeof(s));
  s.nation = 1;
  s.dos_type = UNITS_KIND_SCOUT;
  s.cid = 3;
  s.woi = 1;
  const int armed = ai_euro_spy_dispatch_arm(&f.ctx, u, &s);
  const bool arm_dropped = u->col1_ai_plan == 0;
  ai_goals_reset();
  ai_euro_spy_prime_target(&f.ctx, 1, 0, 3);
  const int prio = ai_goals_max_primary_prio(1, 9, 8, AI_GOAL_MILITARY);
  mods_campaign_set(0);
  fixture_free(&f);
  if (keeps) return fail("war: the spy course must not survive housekeeping");
  if (fogged) return fail("war: no fog");
  if (!ended || !dropped) return fail("war: the arrival ends the step, drops 'S', no attempt");
  if (armed || !arm_dropped) return fail("war: dispatch drops 'S' and sends nobody");
  if (prio != 0) return fail("war: no spy military goal");
  return 0;
}

static size_t rt_put(uint8_t* b, size_t off, int id, int ver, const uint8_t* p, uint32_t len) {
  b[off] = (uint8_t)id;
  b[off + 1] = 0;
  b[off + 2] = (uint8_t)ver;
  b[off + 3] = 0;
  b[off + 4] = (uint8_t)(len & 0xff);
  b[off + 5] = (uint8_t)(len >> 8);
  b[off + 6] = 0;
  b[off + 7] = 0;
  if (p) memcpy(b + off + 8, p, len);
  return off + 8 + len;
}

/* RTST 15 (tribe mood) and 16 (scout intel): short, odd-sized, unknown-version,
 * out-of-range and truncated records load without importing anything; a
 * well-formed intel record does import (control). */
static int unit_spy_mood_records_load_safely(void) {
  Fixture f;
  if (spy_setup(&f) != 0) return 1;
  static uint8_t buf[2048];
  uint8_t junk[AI_CONTACT_MOOD_SIZE];
  memset(junk, 0x11, sizeof(junk));
  const uint8_t good[8] = {1, 9, 8, 0, 0x34, 0x12, 5, 0};
  const uint8_t bad_nation[8] = {7, 9, 8, 0, 1, 0, 5, 0};
  const uint8_t no_colony[8] = {1, 3, 3, 0, 1, 0, 5, 0};
  size_t n = 0;
  n = rt_put(buf, n, 15, 1, junk, AI_CONTACT_MOOD_SIZE - 1); /* short */
  n = rt_put(buf, n, 15, 1, junk, 5);                        /* odd */
  n = rt_put(buf, n, 15, 2, junk, AI_CONTACT_MOOD_SIZE);     /* unknown version */
  n = rt_put(buf, n, 16, 1, good, 4);                        /* short */
  n = rt_put(buf, n, 16, 1, junk, 12);                       /* odd */
  n = rt_put(buf, n, 16, 2, good, 8);                        /* unknown version */
  n = rt_put(buf, n, 16, 1, bad_nation, 8);
  n = rt_put(buf, n, 16, 1, no_colony, 8);
  const size_t trunc = rt_put(buf, n, 16, 1, good, 8) - 3; /* last record cut short */
  ai_contact_mood_reset();
  ai_euro_spy_reset();
  runtime_ext_deserialize(NULL, &f.colonies, NULL, buf, trunc);
  uint8_t mood[AI_CONTACT_MOOD_SIZE];
  uint8_t intel[AI_EURO_SPY_EXPORT_MAX];
  const bool mood_any = ai_contact_mood_export(mood);
  const size_t intel_n = ai_euro_spy_export(intel);
  /* Control: the same well-formed record, complete, imports. */
  const size_t full = rt_put(buf, 0, 16, 1, good, 8);
  runtime_ext_deserialize(NULL, &f.colonies, NULL, buf, full);
  const size_t control_n = ai_euro_spy_export(intel);
  ai_euro_spy_reset();
  ai_contact_mood_reset();
  mods_campaign_set(0);
  fixture_free(&f);
  if (mood_any) return fail("bad RTST 15 records must import no mood tally");
  if (intel_n != 0) return fail("bad RTST 16 records must import no intel");
  if (control_n != 8) return fail("a well-formed RTST 16 record must import");
  return 0;
}

/* A spy Scout whose colony has no path (FUN_2a1f_0210 finds no direction)
 * drops 'S'; with the mod off the same walk leaves the plan byte alone. */
static int unit_spy_unreachable_drops_plan(void) {
  int plan_after[2] = {-1, -1};
  for (int on = 0; on < 2; ++on) {
    Fixture f;
    if (spy_setup(&f) != 0) return 1;
    for (int y = 0; y < 16; ++y) {
      f.map.terrain[y * 16 + 7] = 25; /* ocean wall between Scout and colony */
      f.map.layer3[y * 16 + 7] = 1;
    }
    f.colonies.colonies[0].x = 14;
    ai_euro_spy_reset();
    mods_campaign_set(on ? 1u << MOD_SCOUT_SPYING : 0);
    const int id = units_spawn(&f.units, 5, 1, 8);
    ColonizeUnit* u = units_get(&f.units, id);
    u->nation_id = 1;
    /* Enough to walk up to the wall: since the coarse grid is rebuilt per
     * world (units_reset_state), the path search only fails there. */
    u->moves = 12 * UNITS_MP_PER_TILE;
    u->col1_ai_plan = AI_EURO_SPY_PLAN;
    ai_euro_set_goto(u, AI_EURO_ACT_GOAL, 14, 8);
    for (int step = 0; step < 16 && u->col1_ai_plan == AI_EURO_SPY_PLAN && u->moves > 0; ++step) {
      u->orders = AI_EURO_ACT_GOAL;
      ai_euro_goal_walk_479b(&f.ctx, u);
      u = units_get(&f.units, id);
      if (!u) break;
    }
    plan_after[on] = u ? u->col1_ai_plan : -1;
    mods_campaign_set(0);
    fixture_free(&f);
  }
  if (plan_after[1] != 0) {
    fprintf(stderr, "unreachable spy: plan %d with the mod on\n", plan_after[1]);
    return fail("an unreachable spy target must drop 'S'");
  }
  if (plan_after[0] != AI_EURO_SPY_PLAN) return fail("mod off: the walk must not touch the plan byte");
  return 0;
}

/* The goal colony changed hands after the dispatch: the step into it is not
 * an attempt and not a move into the new owner's colony; 'S' is dropped. */
static int unit_spy_goal_lost_drops_plan(void) {
  Fixture f;
  if (spy_setup(&f) != 0) return 1;
  ai_euro_spy_reset();
  mods_campaign_set(1u << MOD_SCOUT_SPYING);
  f.colonies.colonies[0].nation_id = 2; /* no longer the human's */
  const int id = units_spawn(&f.units, 5, 8, 8);
  ColonizeUnit* u = units_get(&f.units, id);
  u->nation_id = 1;
  u->col1_ai_plan = AI_EURO_SPY_PLAN;
  ai_euro_set_goto(u, AI_EURO_ACT_GOAL, 9, 8);
  const bool ended = ai_euro_spy_try_infiltrate(&f.ctx, u, 9, 8);
  const int plan = u->col1_ai_plan;
  mods_campaign_set(0);
  fixture_free(&f);
  if (!ended || plan != 0) return fail("a lost goal colony must end the step and drop 'S'");
  return 0;
}

/* DOS attack scoring is gated by PEACE, including before formal war. */
static int unit_border_hold_uses_treaty_gate(void) {
  const uint8_t relations[] = {0, AI_DIPLO_MET, AI_DIPLO_PEACE};
  for (unsigned i = 0; i < sizeof(relations) / sizeof(relations[0]); ++i) {
    Fixture f;
    if (fixture_init(&f, 1) != 0) return 1;
    const int id = park_setup(&f, 1, 2, 0);
    ColonizeUnit* u = units_get(&f.units, id);
    if (!u) { fixture_free(&f); return fail("treaty hold spawn"); }
    ai_diplo_write(&f.col1, 1, 0, relations[i]);
    ai_euro_move_scoring_gate(&f.ctx, u, 1);
    const int held = u->col1_ai_plan == 0x46;
    fixture_free(&f);
    if (held != (relations[i] != AI_DIPLO_PEACE)) {
      return fail("border hold must test treaty bit, not formal war or first contact");
    }
  }
  return 0;
}

/* Planner pressure on (x, y)'s continent for `nation`, so a combat unit skips
 * the stance-0 patrol arm (277a) and reaches the LAB_4d2e wander tail. */
static void press_continent(Fixture* f, int nation, int x, int y, int stance) {
  uint8_t t[AI_EURO_STANCE_TABLES_SIZE];
  ai_euro_stance_tables_export(t);
  t[nation * 16 + map_continent_id_at(&f->map, x, y)] = (uint8_t)stance;
  ai_euro_stance_tables_import(t);
}

/* #1911: an improved nation's Artillery never wanders: beside a rival colony
 * it stays only with war declared or intended on that rival, else it walks to
 * its own colony; on its own colony it stays. */
static int unit_improved_artillery_goes_home(void) {
  const uint8_t relations[] = {AI_DIPLO_PEACE | AI_DIPLO_MET, AI_DIPLO_MET | AI_DIPLO_WAR_INTENT};
  for (unsigned i = 0; i < sizeof(relations) / sizeof(relations[0]); ++i) {
    Fixture f;
    if (fixture_init(&f, 1) != 0) return 1;
    const int id = park_setup(&f, 1, 2, 0);
    treasure_add_colony(&f, 1, 1, 12, 8);
    ColonizeUnit* u = units_get(&f.units, id);
    if (!u) { fixture_free(&f); return fail("improved artillery spawn"); }
    ai_diplo_write(&f.col1, 1, 2, relations[i]);
    f.col1.player[1].control = 1;
    press_continent(&f, 1, 8, 8, 2);
    mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
    ai_euro_move_scoring_gate(&f.ctx, u, 1);
    mods_campaign_set(0);
    press_continent(&f, 1, 8, 8, 0);
    const int parked = u->col1_ai_plan == 0x46;
    const int home = units_orders_follow_goto(u->orders) && u->goto_x == 12 && u->goto_y == 8;
    fixture_free(&f);
    if (i == 0 && (parked || !home)) return fail("improved artillery at peace must walk home, not park");
    /* With war intended DOS's own scoring keeps it at the rival (an attack on
     * the empty colony here, or the 0x46 park). */
    if (i == 1 && home) return fail("improved artillery must stay at a rival it intends war on");
  }
  Fixture f;
  if (fixture_init(&f, 1) != 0) return 1;
  const int ai = park_add_artillery_type(&f);
  treasure_add_colony(&f, 0, 1, 8, 8);
  const int id = units_spawn(&f.units, ai, 8, 8);
  ColonizeUnit* u = units_get(&f.units, id);
  if (!u) { fixture_free(&f); return fail("garrison artillery spawn"); }
  u->nation_id = 1;
  u->moves = UNITS_MP_PER_TILE;
  u->orders = 0;
  f.col1.player[1].control = 1;
  press_continent(&f, 1, 8, 8, 2);
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  ai_euro_move_scoring_gate(&f.ctx, u, 1);
  mods_campaign_set(0);
  press_continent(&f, 1, 8, 8, 0);
  const int stayed = u->x == 8 && u->y == 8 && u->col1_ai_plan == 0x47 &&
                     (u->orders != UNITS_ORDER_AI_MOVE || (u->goto_x == 8 && u->goto_y == 8));
  fixture_free(&f);
  return stayed ? 0 : fail("improved artillery on its own colony must stay");
}

/* #1926 fixture: own colonies at (5,8) with `pop` people and, when `small`,
 * a pop-1 one at (8,8), both wanting colonists; a Colonist on (5,8). */
static int join_setup(Fixture* f, int pop, int small) {
  treasure_add_colony(f, 0, 1, 5, 8);
  f->colonies.colonies[0].population = (uint8_t)pop;
  f->colonies.colonies[0].colonist_count = (uint8_t)pop;
  f->colonies.colonies[0].ai_flags |= COLONIZE_COLONY_AI_NEEDS_COLONISTS;
  if (small) {
    treasure_add_colony(f, 1, 1, 8, 8);
    f->colonies.colonies[1].population = 1;
    f->colonies.colonies[1].colonist_count = 1;
    f->colonies.colonies[1].ai_flags |= COLONIZE_COLONY_AI_NEEDS_COLONISTS;
  }
  f->col1.player[1].control = 1;
  const int id = units_spawn(&f->units, 0, 5, 8);
  ColonizeUnit* u = units_get(&f->units, id);
  if (!u) {
    return -1;
  }
  u->nation_id = 1;
  u->moves = UNITS_MP_PER_TILE;
  u->orders = 0;
  seed_census(f, 1);
  return id;
}

/* #1926: an improved Colonist standing on a pop-3 colony walks to the pop-1
 * one three tiles away; DOS joins the colony it stands on (score 0). */
static int unit_improved_colonist_joins_small_colony(void) {
  for (int improved = 0; improved < 2; ++improved) {
    Fixture f;
    if (fixture_init(&f, 1) != 0) return 1;
    const int id = join_setup(&f, 3, 1);
    ColonizeUnit* u = units_get(&f.units, id);
    if (!u) { fixture_free(&f); return fail("join spawn"); }
    mods_campaign_set(improved ? 1u << MOD_AI_IMPROVEMENTS : 0u);
    ai_euro_move_scoring_gate(&f.ctx, u, 1);
    mods_campaign_set(0);
    const int joined = f.colonies.colonies[0].population == 4;
    const int walks = u->active && u->col1_ai_plan == 0x33 && u->goto_x == 8 && u->goto_y == 8;
    fixture_free(&f);
    if (improved ? !walks : !joined) {
      return fail(improved ? "improved Colonist must walk to the pop-1 colony" : "DOS Colonist joins the colony it stands on");
    }
  }
  return 0;
}

/* #1926: an improved Colonist on a pop-4 colony with a site in its ring does
 * not join it; DOS joins. */
static int unit_improved_colonist_founds_before_filling(void) {
  for (int improved = 0; improved < 2; ++improved) {
    Fixture f;
    if (fixture_init(&f, 1) != 0) return 1;
    for (int y = 0; y < 16; ++y) {
      for (int x = 9; x < 16; ++x) {
        f.map.terrain[y * 16 + x] = 25; /* MAP_OCEAN_INDEX: coast at x 8 */
      }
    }
    f.map.terrain[8 * 16 + 7] = 11; /* forest class: the site's lumber (#1910) */
    const int id = join_setup(&f, 4, 0);
    ColonizeUnit* u = units_get(&f.units, id);
    if (!u) { fixture_free(&f); return fail("found spawn"); }
    mods_campaign_set(improved ? 1u << MOD_AI_IMPROVEMENTS : 0u);
    ai_euro_move_scoring_gate(&f.ctx, u, 1);
    mods_campaign_set(0);
    const int joined = f.colonies.colonies[0].population == 5;
    if (!joined && getenv("JOIN_DBG")) {
      fprintf(stderr, "found: active %d plan 0x%02x orders %d goto %d,%d\n", u->active, u->col1_ai_plan, u->orders,
              u->goto_x, u->goto_y);
    }
    fixture_free(&f);
    if (improved ? joined : !joined) {
      return fail(improved ? "improved Colonist must leave to found" : "DOS Colonist joins the colony it stands on");
    }
  }
  return 0;
}

/* #1925 fixture: nation 1 at peace, an improved AI, with a garrisoned colony
 * at (5,8) and an empty pop-3 colony at (12,8); one unit of type index `type`
 * for nation 1 at (x, 8). Returns its id. */
static int army_home_setup(Fixture* f, int type, int x) {
  treasure_add_colony(f, 0, 1, 5, 8);
  treasure_add_colony(f, 1, 1, 12, 8);
  f->col1.player[1].control = 1;
  const int gid = units_spawn(&f->units, 1, 5, 8); /* the fixture's Soldier */
  ColonizeUnit* g = units_get(&f->units, gid);
  if (g) {
    g->nation_id = 1;
    g->moves = 0;
    g->orders = UNITS_ORDER_FORTIFIED;
    g->col1_ai_plan = 'A';
  }
  const int id = units_spawn_allow_stack(&f->units, type, x, 8);
  ColonizeUnit* u = units_get(&f->units, id);
  if (!u) {
    return -1;
  }
  u->nation_id = 1;
  u->moves = UNITS_MP_PER_TILE;
  u->orders = 0;
  u->profession = UNITS_JOB_SOLDIER; /* a veteran is never an explorer (no ring hop), so the LAB_4d2e tail runs */
  seed_census(f, 1);
  press_continent(f, 1, x, 8, 2);
  return id;
}

/* #1925: an improved Soldier in the field at peace walks to the empty colony,
 * not the nearer garrisoned one, and a second Soldier on the garrisoned colony
 * leaves for it too; without the mod the field Soldier wanders. */
static int unit_improved_soldier_goes_to_short_colony(void) {
  for (int x = 7; x >= 5; x -= 2) {
    Fixture f;
    if (fixture_init(&f, 1) != 0) return 1;
    const int id = army_home_setup(&f, 1, x);
    ColonizeUnit* u = units_get(&f.units, id);
    if (!u) { fixture_free(&f); return fail("army home spawn"); }
    mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
    ai_euro_move_scoring_gate(&f.ctx, u, 1);
    mods_campaign_set(0);
    press_continent(&f, 1, x, 8, 0);
    const int sent = units_orders_follow_goto(u->orders) && u->goto_x == 12 && u->goto_y == 8;
    /* #1935: the destination becomes the unit's home colony. */
    const int rehomed = (int)u->col1_origin == colonies_id_at(&f.colonies, 12, 8);
    fixture_free(&f);
    if (!sent) return fail(x == 7 ? "field Soldier must walk to the empty colony" : "a second Soldier on a colony must leave for the empty colony");
    if (!rehomed) return fail("redeployed Soldier keeps its old home colony");
  }
  return 0;
}

/* #1925: at peace an improved Dragoon beside a rival colony does not park
 * there (DOS 0x46) but goes to its own empty colony. */
static int unit_improved_dragoon_skips_peace_park(void) {
  for (int improved = 0; improved < 2; ++improved) {
    Fixture f;
    if (fixture_init(&f, 1) != 0) return 1;
    const int ti = f.units.type_count++;
    snprintf(f.units.types[ti].name, sizeof(f.units.types[ti].name), "Dragoons");
    f.units.types[ti].movement = 4;
    f.units.types[ti].attack = 3;
    f.units.types[ti].defense = 3;
    f.units.types[ti].domain = COLONIZE_UNIT_DOMAIN_LAND;
    const int id = army_home_setup(&f, ti, 8);
    treasure_add_colony(&f, 2, 2, 9, 8);
    f.map.layer3[8 * f.map.width + 9] = (uint8_t)(2 << 4);
    ai_diplo_write(&f.col1, 1, 2, AI_DIPLO_PEACE | AI_DIPLO_MET);
    f.ctx.ai_euro_wander_stack_word = 1; /* DOS's stale local_ea, as in the discard game's peace parks */
    ColonizeUnit* u = units_get(&f.units, id);
    if (!u) { fixture_free(&f); return fail("dragoon park spawn"); }
    mods_campaign_set(improved ? 1u << MOD_AI_IMPROVEMENTS : 0);
    ai_euro_move_scoring_gate(&f.ctx, u, 1);
    mods_campaign_set(0);
    press_continent(&f, 1, 8, 8, 0);
    const int parked = u->col1_ai_plan == 0x46;
    const int sent = units_orders_follow_goto(u->orders) && u->goto_x == 12 && u->goto_y == 8;
    fixture_free(&f);
    if (!improved && !parked) return fail("DOS Dragoon must park beside the rival colony");
    if (improved && (parked || !sent)) return fail("improved Dragoon at peace must go to its empty colony");
  }
  return 0;
}

/* Wartime redeploy (not DOS): the lone Soldier of a quiet colony walks to an
 * empty own colony with a war enemy within 4 tiles and keeps that course
 * across the turn top; at peace it holds its colony. */
static int unit_improved_war_redeploy(void) {
  for (int war = 0; war < 2; ++war) {
    Fixture f;
    if (fixture_init(&f, 1) != 0) return 1;
    treasure_add_colony(&f, 0, 1, 3, 8);
    treasure_add_colony(&f, 1, 1, 11, 8);
    f.col1.player[1].control = 1;
    const int eid = units_spawn(&f.units, 1, 14, 8);
    const int id = units_spawn(&f.units, 1, 3, 8);
    ColonizeUnit* e = units_get(&f.units, eid);
    ColonizeUnit* u = units_get(&f.units, id);
    if (!e || !u) { fixture_free(&f); return fail("redeploy spawn"); }
    e->nation_id = 0;
    u->nation_id = 1;
    u->moves = UNITS_MP_PER_TILE;
    u->orders = UNITS_ORDER_FORTIFIED;
    u->col1_ai_plan = 'A';
    if (war) {
      ai_diplo_declare_war(&f.col1, 1, 0);
    }
    mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
    ai_euro_move_scoring_gate(&f.ctx, u, 1);
    const bool sent = u->col1_ai_plan == AI_EURO_REDEPLOY_PLAN && u->orders == AI_EURO_ACT_GOAL &&
                      u->goto_x == 11 && u->goto_y == 8;
    u->x = 7; /* on the way */
    const bool keeps = ai_euro_redeploy_keeps_course(&f.ctx, u);
    mods_campaign_set(0);
    fixture_free(&f);
    if (war && (!sent || !keeps)) return fail("lone Soldier of a quiet colony must walk to the empty front colony");
    if (!war && sent) return fail("at peace the lone Soldier must hold its colony");
  }
  return 0;
}

/* #1967: the improved standing army scales with the continent's threat: one
 * a colony with no rival there, the full (4 + difficulty) per ten colonists
 * at war with a power whose colony stands there. */
static int unit_improved_army_target_by_threat(void) {
  int target[5] = {0, 0, 0, 0, 0};
  for (int k = 0; k < 5; ++k) {
    Fixture f;
    if (fixture_init(&f, 1) != 0) return 1;
    f.col1.head.difficulty = 4;
    treasure_add_colony(&f, 0, 1, 5, 8);
    treasure_add_colony(&f, 1, 1, 12, 8);
    f.colonies.colonies[0].population = 10;
    f.colonies.colonies[1].population = 10;
    if (k > 0) {
      treasure_add_colony(&f, 2, 0, 9, 8);
      f.colonies.colonies[2].pop_on_map[1] = k < 3 ? 1 : 0; /* #1981: seen, or not */
    }
    if (k > 1) {
      ai_diplo_declare_war(&f.col1, 1, 0);
    }
    if (k == 4) {
      f.col1.nation[1].founding_fathers[FF_JAN_DE_WITT / 8] |= (uint8_t)(1u << (FF_JAN_DE_WITT % 8));
    }
    for (int i = 0; i < units_slot_end(&f.units); ++i) {
      f.units.units[i].active = false; /* only colonies count here */
    }
    target[k] = ai_euro_improved_army_target(&f.ctx, 1);
    fixture_free(&f);
  }
  if (target[0] != 2) return fail("no rival: one defender a colony");
  if (target[1] != 2) return fail("one peaceful rival colony: still one a colony");
  if (target[2] != 16) return fail("at war with a power on the continent: the full army");
  if (target[3] != 2) return fail("#1981: an enemy colony never seen does not count");
  if (target[4] != 16) return fail("#1981: de Witt shows the enemy colony");
  return 0;
}

/* Artillery sally (not DOS): on its own colony with a second armed unit, an
 * improved nation's Artillery scores an enemy in the open; DOS zeroes the
 * odds (-999). */
static int unit_improved_artillery_sally_scores(void) {
  int scores[2] = {0, 0};
  for (int mod = 0; mod < 2; ++mod) {
    Fixture f;
    if (fixture_init(&f, 1) != 0) return 1;
    const int ai = park_add_artillery_type(&f);
    treasure_add_colony(&f, 0, 1, 8, 8);
    f.col1.player[1].control = 1;
    ai_diplo_declare_war(&f.col1, 1, 0);
    const int eid = units_spawn(&f.units, 0, 7, 8);
    const int id = units_spawn(&f.units, ai, 8, 8);
    const int sid = units_spawn_allow_stack(&f.units, ai, 8, 8);
    ColonizeUnit* e = units_get(&f.units, eid);
    ColonizeUnit* u = units_get(&f.units, id);
    ColonizeUnit* second = units_get(&f.units, sid);
    if (!e || !u || !second) { fixture_free(&f); return fail("sally spawn"); }
    e->nation_id = 0;
    u->nation_id = second->nation_id = 1;
    u->moves = UNITS_MP_PER_TILE;
    mods_campaign_set(mod ? 1u << MOD_AI_IMPROVEMENTS : 0u);
    Ai20e6Unit st;
    ai_euro_20e6_prologue(&f.ctx, u, 1, &st);
    (void)ai_euro_20e6_attack_term(&f.ctx, u, &st, 7, 8, eid, &scores[mod]);
    mods_campaign_set(0);
    fixture_free(&f);
  }
  if (scores[0] != -999) return fail("DOS Artillery must score an open-field target -999");
  if (scores[1] <= 0) return fail("improved colony Artillery must score its sally on a weak enemy");
  return 0;
}

/* Founding-site skip (not DOS): an improved founder founds nothing within 3
 * tiles of a war enemy's armed unit; at peace it founds. */
static int unit_improved_found_skips_war_enemy(void) {
  int founded[2] = {0, 0};
  for (int war = 0; war < 2; ++war) {
    Fixture f;
    if (fixture_init(&f, 1) != 0) return 1;
    f.col1.player[1].control = 1;
    const int eid = units_spawn(&f.units, 1, 10, 8);
    const int id = units_spawn(&f.units, 0, 8, 8);
    ColonizeUnit* e = units_get(&f.units, eid);
    ColonizeUnit* u = units_get(&f.units, id);
    if (!e || !u) { fixture_free(&f); return fail("founder spawn"); }
    e->nation_id = 0;
    u->nation_id = 1;
    u->moves = UNITS_MP_PER_TILE;
    if (war) {
      ai_diplo_declare_war(&f.col1, 1, 0);
    }
    mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
    ai_euro_found_with_unit(&f.ctx, u, 1);
    mods_campaign_set(0);
    founded[war] = colonies_count_for_nation(&f.colonies, 1);
    fixture_free(&f);
  }
  if (founded[0] != 1) return fail("founder at peace must found");
  if (founded[1] != 0) return fail("founder within 3 tiles of a war enemy must not found");
  return 0;
}

/* A partly unloaded hull keeps 3558's counts for colony-sail and 4393. */
static int unit_ship_band_keeps_counts_after_unload(void) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) return 1;
  f.map.terrain[8 * 16 + 8] = 25;
  snprintf(f.units.types[4].name, sizeof(f.units.types[4].name), "Missionary");
  f.units.types[4].movement = 1;
  f.units.types[4].domain = COLONIZE_UNIT_DOMAIN_LAND;
  f.units.type_count = 5;
  const int id = units_spawn(&f.units, 2, 8, 8);
  ColonizeUnit* ship = units_get(&f.units, id);
  if (!ship) { fixture_free(&f); return fail("band hull spawn"); }
  ship->nation_id = 1;
  const int military = units_spawn_allow_stack(&f.units, 1, 8, 8);
  const int civilian = units_spawn_allow_stack(&f.units, 4, 8, 8);
  ColonizeUnit* soldier = units_get(&f.units, military);
  ColonizeUnit* missionary = units_get(&f.units, civilian);
  if (!soldier || !missionary) { fixture_free(&f); return fail("band passenger spawn"); }
  soldier->nation_id = missionary->nation_id = 1;
  if (!units_board_stacked(&f.units, military, id) ||
      !units_board_stacked(&f.units, civilian, id)) {
    fixture_free(&f);
    return fail("band passenger board");
  }
  AiEuroShipBandCounts band = {0};
  (void)ai_euro_20e6_unload_mask_snapshot(&f.ctx, ship, 1, &band);
  const ColonizeWorld world = world_from_turn_ctx(&f.ctx);
  if (!units_unload_passenger_w(&world, id, military, 9, 8)) {
    fixture_free(&f);
    return fail("band military unload");
  }
  const int remaining = ship->cargo_count;
  fixture_free(&f);
  if (remaining != 1 || band.stack_other != 2 || band.military != 1 ||
      band.civilians != 1 || band.pioneers != 0) {
    return fail("ship band must retain the pre-unload military and civilian counts");
  }
  return 0;
}

/* DOS 4393 requires the band-entry stack to contain only the acting hull. */
static int unit_ship_work_queue_uses_entry_stack(void) {
  for (int stack_other = -1; stack_other <= 1; ++stack_other) {
    Fixture f;
    if (fixture_init(&f, 1) != 0) return 1;
    for (int x = 0; x < 16; ++x) f.map.terrain[3 * 16 + x] = 25;
    treasure_add_colony(&f, 0, 1, 8, 4);
    const int id = units_spawn(&f.units, 2, 4, 3);
    ColonizeUnit* ship = units_get(&f.units, id);
    if (!ship) { fixture_free(&f); return fail("queue hull spawn"); }
    ship->nation_id = 1;
    if (stack_other < 0) {
      /* 1544 fresh DOS: an unboarded Scout beside the berth is outside
       * 0920's selected carrier stack and cannot block 4393. */
      treasure_add_colony(&f, 1, 1, 4, 3);
      f.map.terrain[3 * 16 + 4] = 2;
      memset(f.colonies.colonies[1].stock, 0, sizeof(f.colonies.colonies[1].stock));
      snprintf(f.units.types[4].name, sizeof(f.units.types[4].name), "Scout");
      f.units.types[4].movement = 4;
      f.units.types[4].domain = COLONIZE_UNIT_DOMAIN_LAND;
      f.units.type_count = 5;
      const int bystander = units_spawn(&f.units, 4, 4, 4);
      ColonizeUnit* land = units_get(&f.units, bystander);
      if (!land) { fixture_free(&f); return fail("berth bystander spawn"); }
      land->nation_id = 1;
      land->y = 3;
    }
    ai_goals_upsert_work(0, 3000, 1, 1);
    const int result = ai_euro_try_ship_trade_haul_snapshot(&f.ctx, 1, ship, stack_other, NULL, NULL, NULL);
    const int queued = ship->orders == AI_EURO_ACT_GOAL &&
                       ship->goto_x == 8 && ship->goto_y == 4;
    fixture_free(&f);
    if ((stack_other <= 0 && (!result || !queued)) || (stack_other > 0 && (result || queued))) {
      return fail("work-queue pickup must use entry stack, including units already unloaded");
    }
  }
  return 0;
}

/* Raw 88632: a nonzero saved unload mask suppresses the far-roam RNG draw,
 * even when military passengers remain on a partly unloaded hull. */
static int unit_ship_far_roam_uses_band_snapshot(void) {
  for (int mask = 0; mask <= 0x10; mask += 0x10) {
    Fixture f;
    if (fixture_init(&f, 1) != 0) return 1;
    f.map.terrain[8 * 16 + 8] = 25;
    const int id = units_spawn(&f.units, 2, 8, 8);
    ColonizeUnit* ship = units_get(&f.units, id);
    if (!ship) { fixture_free(&f); return fail("roam snapshot hull spawn"); }
    ship->nation_id = 1;
    Ai20e6Unit s;
    ai_euro_20e6_prologue(&f.ctx, ship, 1, &s);
    const uint32_t before = f.rng.state;
    /* The live hull is empty; the band snapshot still has military cargo. */
    (void)ai_euro_20e6_ship_far_roam(&f.ctx, ship, &s, 1, mask);
    const int consumed = f.rng.state != before;
    fixture_free(&f);
    if (consumed != (mask == 0)) {
      return fail("far roam must use saved military count and nonzero unload mask gate");
    }
  }
  return 0;
}

/* Raw 88789-88805: for an unarmed mover the wander scorer walks the WHOLE
 * hostile neighbour stack (07e0 / 02e4) and takes -10 per armed unit. A
 * colonist at (8,8) beside a war-hostile stack at (10,8). Stack 0 = one
 * unarmed colonist; 1 = colonist, then a newer Soldier (chain head); 2 =
 * Soldier, then a newer colonist (head). An armed member must cost -10
 * wherever it sits in the chain, so both 1 and 2 must change some pick
 * versus 0 (a lowest-slot read misses 1, a head-only read misses 2). */
static int wander_pick_beside_stack(int stack, uint32_t seed) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) return -1;
  dos_rng_seed(&f.rng, seed);
  const int id = units_spawn(&f.units, 0, 8, 8);
  ColonizeUnit* u = units_get(&f.units, id);
  const int types[3][2] = {{0, -1}, {0, 1}, {1, 0}};
  for (int k = 0; k < 2 && types[stack][k] >= 0; ++k) {
    const int fid = units_spawn_allow_stack(&f.units, types[stack][k], 10, 8);
    ColonizeUnit* foe = units_get(&f.units, fid);
    if (!foe) { fixture_free(&f); return -1; }
    foe->nation_id = 2;
    units_tile_stack_arrive(&f.units, fid);
  }
  if (!u) { fixture_free(&f); return -1; }
  u->nation_id = 1;
  u->last_dir = 2; /* facing east, toward the stack: the -2*diff^2 term favours it */
  f.map.layer3[8 * 16 + 10] = (uint8_t)((2 << 4) | (f.map.layer3[8 * 16 + 10] & 0x0f));
  f.map.layer2[8 * 16 + 10] = MAP_OCCUPANCY_HAS_UNIT;
  ai_diplo_write(&f.col1, 1, 2, AI_DIPLO_MET | AI_DIPLO_WAR);
  Ai20e6Unit s;
  ai_euro_20e6_prologue(&f.ctx, u, 1, &s);
  const int dir = s.combat == 0 ? ai_euro_20e6_wander_step(&f.ctx, u, &s, NULL, NULL) : -2;
  fixture_free(&f);
  return dir;
}

/* #1455: FUN_15eb_0142 raw 9388-9391 leaves DS:0x8db8 = 9999 on a miss. */
static int unit_prologue_missed_colony_dist_9999(void) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) {
    return 1;
  }
  const int id = units_spawn(&f.units, 1, 8, 8);
  ColonizeUnit* u = units_get(&f.units, id);
  if (!u) {
    fixture_free(&f);
    return fail("spawn soldier");
  }
  u->nation_id = 1;
  Ai20e6Unit s;
  ai_euro_20e6_prologue(&f.ctx, u, 1, &s);
  fixture_free(&f);
  if (s.home_colony >= 0 || s.home_dist != 9999 || s.any_colony_dist != 9999) {
    fprintf(stderr, "home %d home_dist %d any %d\n", s.home_colony, s.home_dist, s.any_colony_dist);
    return fail("missed colony search must leave both distances 9999");
  }
  return 0;
}

/* #1456: LAB_521d_52aa raw 88888-88897 read 8aac(local_5c, 0/2) on the real
 * tile unit, so a colony holding only a colonist still counts it in a = col9+1
 * even though the probe falls to the militia phantom. */
static int attack_term_colony_score(int with_colonist, int* out_score) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return -1;
  }
  const int ai = park_add_artillery_type(&f);
  f.units.types[0].cost = 3;
  f.units.types[ai].cost = 1;
  ai_diplo_declare_war(&f.col1, nation, 0);
  treasure_add_colony(&f, 0, 0, 9, 8);
  f.map.layer3[8 * f.map.width + 9] = 0;
  int foe = -1;
  if (with_colonist) {
    foe = units_spawn(&f.units, 0, 9, 8);
    ColonizeUnit* cu = units_get(&f.units, foe);
    if (!cu) {
      fixture_free(&f);
      return -1;
    }
    cu->nation_id = 0;
  }
  const int uid = units_spawn(&f.units, ai, 8, 8);
  ColonizeUnit* u = units_get(&f.units, uid);
  if (!u) {
    fixture_free(&f);
    return -1;
  }
  u->nation_id = nation;
  Ai20e6Unit s;
  ai_euro_20e6_prologue(&f.ctx, u, nation, &s);
  int score = 0;
  const int ok = ai_euro_20e6_attack_term(&f.ctx, u, &s, 9, 8, foe, &score);
  fixture_free(&f);
  *out_score = score;
  return ok ? 0 : -1;
}

static int unit_attack_term_unarmed_colony_stack_counts(void) {
  int empty = 0;
  int colonist = 0;
  if (attack_term_colony_score(0, &empty) != 0 || attack_term_colony_score(1, &colonist) != 0) {
    return fail("attack term fixture unscoreable");
  }
  if (colonist <= empty) {
    fprintf(stderr, "empty colony %d, lone colonist %d\n", empty, colonist);
    return fail("a lone colonist must raise a (8aac(local_5c, 0) + 1)");
  }
  return 0;
}

static int unit_wander_hostile_stack_counts_every_unit(void) {
  int differs_head = 0;
  int differs_tail = 0;
  for (uint32_t seed = 1; seed <= 64; ++seed) {
    const int none = wander_pick_beside_stack(0, seed * 12345u);
    const int head = wander_pick_beside_stack(1, seed * 12345u);
    const int tail = wander_pick_beside_stack(2, seed * 12345u);
    if (none < 0 || head < 0 || tail < 0) {
      return fail("wander stack fixture (mover must be unarmed)");
    }
    differs_head += none != head;
    differs_tail += none != tail;
  }
  if (!differs_head) {
    return fail("an armed chain head in the hostile stack must cost -10");
  }
  return differs_tail > 0 ? 0 : fail("an armed unit below the chain head must cost -10");
}

/* Raw 88813-88820: a loaded hull's hostile-colony battery term is 0x14 per
 * hold with a Fort (building bit 1) and 0x28 with a Fortress (bit 2); a
 * Stockade alone (bit 0) costs nothing. Hull at (8,8) with one goods hold,
 * met-not-at-peace colony at (10,8): dirs 1..3 border it. Returns the pick,
 * -1 on fixture failure. */
static int ship_fort_term_pick(int row, uint32_t seed) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) return -1;
  for (int i = 0; i < 16 * 16; ++i) {
    f.map.terrain[i] = 25;
    f.map.layer3[i] = 0xf1;
  }
  f.map.terrain[8 * 16 + 10] = 1;
  f.map.layer3[8 * 16 + 10] = 0x21;
  f.colonies.building_type_count = 3;
  for (int b = 0; b < 3; ++b) {
    f.colonies.building_types[b].row_plus1 = b + 1;
  }
  ColonizeColony* c = &f.colonies.colonies[0];
  c->id = 0;
  c->active = true;
  c->nation_id = 2;
  c->x = 10;
  c->y = 8;
  c->population = 1;
  c->colonist_count = 1;
  c->building_in_production = -1;
  c->has_building[row] = true;
  f.colonies.colony_count = 1;
  f.colonies.next_id = 1;
  ai_diplo_write(&f.col1, 1, 2, AI_DIPLO_MET);
  dos_rng_seed(&f.rng, seed);
  const int id = units_spawn(&f.units, 2, 8, 8);
  ColonizeUnit* ship = units_get(&f.units, id);
  if (!ship || units_load_goods(&f.units, id, COLONIZE_CARGO_TOOLS, 100) <= 0) {
    fixture_free(&f);
    return -1;
  }
  ship->nation_id = 1;
  ship->last_dir = 8; /* no facing term */
  Ai20e6Unit s;
  ai_euro_20e6_prologue(&f.ctx, ship, 1, &s);
  const int dir = ai_euro_20e6_wander_step(&f.ctx, ship, &s, NULL, NULL);
  fixture_free(&f);
  return dir;
}

static int unit_ship_fort_term_reads_fort_and_fortress_bits(void) {
  int stockade_beside = 0;
  int fort_beside = 0;
  for (uint32_t seed = 1; seed <= 64; ++seed) {
    const int st = ship_fort_term_pick(COLONY_BUILDING_STOCKADE, seed * 12345u);
    const int fo = ship_fort_term_pick(COLONY_BUILDING_FORT, seed * 12345u);
    if (st < 0 || fo < 0) {
      return fail("ship fort term fixture");
    }
    stockade_beside += st >= 1 && st <= 3;
    fort_beside += fo >= 1 && fo <= 3;
  }
  if (stockade_beside == 0) {
    return fail("a Stockade alone must not charge the hull's battery term");
  }
  return fort_beside == 0 ? 0 : fail("a Fort must charge 0x14 per goods hold");
}

/* FUN_521d_0906 raw 87373: a tribe-owned neighbour keys 0896's grudge read
 * off the tile's chain head (07e0, newest arrival), not the lowest pool
 * slot. Two Braves on (9,8): the older one (slot 0) from a calm village, the
 * newer one from a village with attitude > 0x7f. */
static int unit_contact_claim_reads_chain_head(void) {
  static ColonizeCol1Tribe tribes[2];
  Fixture f;
  if (fixture_init(&f, 0) != 0) return 1;
  memset(tribes, 0, sizeof(tribes));
  tribes[0].nation_id = 4;
  tribes[1].nation_id = 4;
  tribes[1].alarm[0].friction = 0x90;
  f.col1.tribe = tribes;
  f.col1.head.tribe_count = 2;
  const int me = units_spawn(&f.units, 0, 8, 8);
  const int calm = units_spawn(&f.units, 0, 9, 8);
  const int angry = units_spawn_allow_stack(&f.units, 0, 9, 8);
  ColonizeUnit* uc = units_get(&f.units, calm);
  ColonizeUnit* ua = units_get(&f.units, angry);
  if (me < 0 || !uc || !ua) { fixture_free(&f); return fail("contact claim spawn"); }
  uc->nation_id = ua->nation_id = 4;
  uc->home_tribe_index = 0;
  ua->home_tribe_index = 1;
  units_tile_stack_arrive(&f.units, calm);
  units_tile_stack_arrive(&f.units, angry);
  f.map.layer3[8 * 16 + 9] = (uint8_t)((4 << 4) | (f.map.layer3[8 * 16 + 9] & 0x0f));
  f.map.layer2[8 * 16 + 9] = MAP_OCCUPANCY_HAS_UNIT;
  const ColonizeWorld w = world_from_turn_ctx(&f.ctx);
  const int claim = ai_goals_probe_adjacent_contact_claim_w(&w, 8, 8, 0, 1, NULL);
  const int head = units_tile_head_id_at(&f.units, 9, 8);
  fixture_free(&f);
  if (head != angry) {
    return fail("contact claim fixture: the newer Brave must head the chain");
  }
  return claim == 4 ? 0 : fail("contact claim must read the chain head's village grudge");
}

static int unit_ship_index_gates_skip_deleted_slots(void) {
  for (int turn = 31; turn <= 32; ++turn) {
    Fixture f;
    if (fixture_init(&f, 1) != 0) return 1;
    for (int y = 0; y < 16; ++y) {
      for (int x = 12; x < 16; ++x) f.map.terrain[y * 16 + x] = 25;
      f.map.terrain[y * 16 + 14] = 26;
    }
    const int deleted = units_spawn(&f.units, 0, 1, 1);
    const int id = units_spawn(&f.units, 2, 13, 8);
    ColonizeUnit* ship = units_get(&f.units, id);
    if (!ship || !units_disband(&f.units, deleted)) {
      fixture_free(&f);
      return fail("cadence deleted-slot setup");
    }
    ship->nation_id = 1;
    f.turn = (uint32_t)turn;
    f.col1.stuff.unit_type_counts[1][0x12] = 2;
    /* Storage slot 1 is odd; compact DOS index 0 is even. */
    const int mow_gate = ai_euro_20e6_457e_type_gate(&f.ctx, ship, UNITS_KIND_MAN_O_WAR);
    /* Empty live holds after selling still retain the entry cargo type. */
    if (ai_euro_20e6_457e_hs_cadence_snapshot(&f.ctx, ship, 1, 0, COLONIZE_CARGO_TOOLS)) {
      fixture_free(&f);
      return fail("cadence must retain delivery classification after selling cargo");
    }
    const int sailed = ai_euro_20e6_457e_hs_cadence(&f.ctx, ship, 1);
    fixture_free(&f);
    if (mow_gate || sailed != (turn == 32)) {
      return fail("ship cadence and Man-O-War parity must skip inactive storage slots");
    }
  }
  return 0;
}

static int unit_border_park_inherits_previous_flood_stack_word(void) {
  Fixture f;
  if (fixture_init(&f, 2)) return 1;
  const int id = park_setup(&f, 2, 1, 0);
  ColonizeUnit* u = units_get(&f.units, id);
  if (!u) { fixture_free(&f); return fail("stack carryover artillery spawn"); }
  /* No attack candidate: the neighbouring defender is an ally. */
  ai_diplo_write(&f.col1, 2, 0, AI_DIPLO_PEACE);
  const int walker_id = units_spawn(&f.units, 1, 12, 12);
  ColonizeUnit* walker = units_get(&f.units, walker_id);
  if (!walker) { fixture_free(&f); return fail("stack carryover walker spawn"); }
  walker->nation_id = 2;
  walker->orders = UNITS_ORDER_AI_SAIL;
  walker->moves = UNITS_MP_PER_TILE;
  walker->goto_x = 12;
  walker->goto_y = 11;
  ai_euro_goal_walk_479b(&f.ctx, walker);
  if (f.ctx.ai_euro_wander_stack_word != 0) {
    fixture_free(&f); return fail("adjacent sign step must not spill a flood frame");
  }
  walker->moves = UNITS_MP_PER_TILE;
  walker->goto_y = 8;
  walker->orders = UNITS_ORDER_AI_SAIL;
  ai_euro_goal_walk_479b(&f.ctx, walker);
  if (f.ctx.ai_euro_wander_stack_word != 632) {
    fixture_free(&f); return fail("flood must spill the nation loop's saved SI");
  }
  (void)ai_euro_move_scoring_gate(&f.ctx, u, 2);
  const int parked = u->col1_ai_plan == 'F' && !park_moved(&f, id);
  fixture_free(&f);
  return parked ? 0 : fail("prior flood must enable border park without an attack candidate");
}

/* port_bugs.md #1135: a hull's plain step re-sorts its ORIGIN stack through
 * FUN_1427_12f6 -> 10be -> 04d6, and with a second unit on that tile the
 * re-place reaches FUN_137f_0200's near call to 01ac, whose return offset
 * 0x020e overwrites the flood's nation*0x13c at SS:e7c4. Alone, it does not. */
static int unit_ship_step_leaves_12f6_stack_word(void) {
  for (int stacked = 0; stacked < 2; ++stacked) {
    Fixture f;
    if (fixture_init(&f, 2)) return 1;
    for (int y = 0; y < 16; ++y) {
      for (int x = 10; x < 16; ++x) f.map.terrain[y * 16 + x] = 25; /* ocean */
    }
    const int id = units_spawn(&f.units, 2, 12, 2);
    ColonizeUnit* ship = units_get(&f.units, id);
    if (!ship) { fixture_free(&f); return fail("12f6 ship spawn"); }
    ship->nation_id = 2;
    ship->orders = UNITS_ORDER_AI_SAIL;
    ship->moves = 4 * UNITS_MP_PER_TILE;
    ship->goto_x = 12;
    ship->goto_y = 8;
    if (stacked) {
      ColonizeUnit* mate = units_get(&f.units, units_spawn_allow_stack(&f.units, 2, 12, 2));
      if (!mate) { fixture_free(&f); return fail("12f6 stackmate spawn"); }
      mate->nation_id = 2;
      mate->moves = 0;
    }
    ai_euro_goal_walk_479b(&f.ctx, ship);
    const int moved = ship->y == 3;
    const int word = f.ctx.ai_euro_wander_stack_word;
    fixture_free(&f);
    if (!moved) return fail("12f6 ship must step toward its goto");
    if (word != (stacked ? 0x20e : 2 * 0x13c)) {
      return fail(stacked ? "a hull leaving a shared tile must leave 0x020e"
                          : "a hull alone on its tile must keep the flood's saved SI");
    }
  }
  return 0;
}

static int unit_border_park_does_not_refresh_encounter_timer(void) {
  Fixture f;
  if (fixture_init(&f, 2)) return 1;
  quiet_5d04_planner(&f, 2);
  const int id = park_setup(&f, 2, 1, 0);
  if (id < 0) { fixture_free(&f); return fail("park encounter spawn"); }
  f.col1.nation[1].treaty_timer[2] = 9;
  ai_euro_dispatcher_turn(&f.ctx, 2);
  const int timer = f.col1.nation[1].treaty_timer[2];
  const int moved = park_moved(&f, id);
  fixture_free(&f);
  return !moved && timer == 9 ? 0 : fail("parked order change must not open an audience");
}

/* 0a60 derives each continent's stance from local presence and strength.
 * A war with an absent peer adds no pressure. */
static int unit_stance_ignores_remote_war_and_sticky(void) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) return 1;
  ColonizeColony* c = &f.colonies.colonies[0];
  c->active = true;
  c->id = 0;
  c->nation_id = 1;
  c->x = 4;
  c->y = 4;
  f.colonies.colony_count = 1;
  const int cid = map_continent_id_at(&f.map, 4, 4);
  seed_census(&f, 1);
  ai_euro_refresh_continent_stance(&f.ctx, 1);
  const int peaceful = ai_euro_continent_stance_at(1, cid);
  ai_diplo_declare_war(&f.col1, 1, 2);
  ai_euro_refresh_continent_stance(&f.ctx, 1);
  const int hostile = ai_euro_continent_stance_at(1, cid);
  fixture_free(&f);
  if (cid < 0 || peaceful != 0 || hostile != peaceful)
    return fail("remote war changed local continent stance");
  return 0;
}

/* 0a60's native-presence side includes village population as well as Braves.
 * A village at war therefore participates even when no Brave is on its
 * continent (raw 87995-88004, 88085-88088). */
static int unit_stance_counts_native_village_population(void) {
  Fixture f;
  if (fixture_init(&f, 1) != 0) return 1;
  ColonizeColony* c = &f.colonies.colonies[0];
  c->active = true;
  c->id = 0;
  c->nation_id = 1;
  c->x = 4;
  c->y = 4;
  f.colonies.colony_count = 1;
  const int soldier_id = units_spawn(&f.units, 1, 4, 4);
  ColonizeUnit* soldier = units_get(&f.units, soldier_id);
  if (!soldier) { fixture_free(&f); return fail("native stance soldier spawn"); }
  soldier->nation_id = 1;
  ColonizeCol1Tribe village = {0};
  village.x = 6;
  village.y = 4;
  village.nation_id = 4;
  village.population = 3;
  f.col1.tribe = &village;
  f.col1.head.tribe_count = 1;
  f.col1.indian[0].euro_diplo[1] |= COL1_INDIAN_WAR_BIT;
  /* The stance reads the Euro-side byte, 0a38(euro, tribe+4) (#1618). */
  ai_diplo_write(&f.col1, 1, 4, (uint8_t)(ai_diplo_read(&f.col1, 1, 4) | COL1_INDIAN_WAR_BIT));
  const int cid = map_continent_id_at(&f.map, 4, 4);
  seed_census(&f, 1);
  ai_euro_refresh_continent_stance(&f.ctx, 1);
  const int stance = ai_euro_continent_stance_at(1, cid);
  f.col1.tribe = NULL;
  f.col1.head.tribe_count = 0;
  fixture_free(&f);
  return cid >= 0 && stance == 4 ? 0 : fail("populated native village did not add pressure");
}

/* FUN_521d_20e6 labor loop, OVL14 0x3000: a colonist off its chosen colony
 * binds it through `MOV DX,0x33; JMP LAB_27f5` -> FUN_521d_20c6, i.e. plan
 * '3' and act state 0x0b (a goal, whose arrival exhausts MP), not a one-step
 * 0x0c course. DOSBox 1596: the stripped Dutch Missionary walked back to
 * Vlissingen on that goal and arrived spent instead of joining. */
static int unit_labor_arm_binds_colony_goal(void) {
  Fixture f;
  if (fixture_init(&f, 1)) return 1;
  treasure_add_colony(&f, 0, 1, 9, 8);
  f.colonies.colonies[0].population = 1;
  f.colonies.colonies[0].colonist_count = 1;
  const int uid = units_spawn(&f.units, 0, 5, 8);
  ColonizeUnit* u = units_get(&f.units, uid);
  if (!u) { fixture_free(&f); return fail("labor goal spawn"); }
  u->nation_id = 1;
  u->profession = UNITS_JOB_CONVERT; /* joins regardless of NEEDS_COLONISTS, never explores */
  u->moves = UNITS_MP_PER_TILE;
  u->orders = 0;
  (void)ai_euro_move_scoring_gate(&f.ctx, u, 1);
  const int ok = u->col1_ai_plan == 0x33 && u->orders == AI_EURO_ACT_GOAL && u->goto_x == 9 &&
                 u->goto_y == 8;
  if (!ok) {
    fprintf(stderr, "unit_ai_euro_20e6: labor plan 0x%02x orders %d goto %d,%d\n",
            u->col1_ai_plan, u->orders, u->goto_x, u->goto_y);
  }
  fixture_free(&f);
  return ok ? 0 : fail("labor walk must bind the colony as a '3' 0x0b goal");
}

/* port_bugs.md #1909: the labor pick is a colony id, not the pool slot. Own
 * colony in slot 1 carries id 7; a foreign colony in slot 0 carries id 1.
 * Reading the slot as an id walked the colonist to the foreign one. */
static int unit_labor_arm_picks_colony_by_id(void) {
  Fixture f;
  if (fixture_init(&f, 1)) return 1;
  treasure_add_colony(&f, 0, 2, 3, 3);
  treasure_add_colony(&f, 1, 1, 9, 8);
  f.colonies.colonies[0].id = 1;
  f.colonies.colonies[1].id = 7;
  f.colonies.colonies[1].population = 1;
  f.colonies.colonies[1].colonist_count = 1;
  const int uid = units_spawn(&f.units, 0, 5, 8);
  ColonizeUnit* u = units_get(&f.units, uid);
  if (!u) { fixture_free(&f); return fail("labor id spawn"); }
  u->nation_id = 1;
  u->profession = UNITS_JOB_CONVERT;
  u->moves = UNITS_MP_PER_TILE;
  u->orders = 0;
  (void)ai_euro_move_scoring_gate(&f.ctx, u, 1);
  const int ok = u->orders == AI_EURO_ACT_GOAL && u->goto_x == 9 && u->goto_y == 8;
  if (!ok) {
    fprintf(stderr, "unit_ai_euro_20e6: labor id orders %d goto %d,%d\n", u->orders, u->goto_x,
            u->goto_y);
  }
  fixture_free(&f);
  return ok ? 0 : fail("labor walk must aim at the own colony, not the one whose id is the slot");
}

/* FUN_521d_20e6 raw 90088: a Missionary with no village pick becomes a
 * Colonist (+0x3146 = 0). DOS keeps the spent-MP byte, so the unit is left
 * with the Colonist allotment (1), not the Missionary's 2; the same call then
 * falls through to the 4d2e wander. DOSBox 1596 (Dutch, Vlissingen). */
static int unit_missionary_strip_keeps_spent_mp(void) {
  Fixture f;
  if (fixture_init(&f, 1)) return 1;
  const int mt = f.units.type_count++;
  snprintf(f.units.types[mt].name, sizeof(f.units.types[mt].name), "Missionaries");
  f.units.types[mt].movement = 2;
  f.units.types[mt].domain = COLONIZE_UNIT_DOMAIN_LAND;
  f.units.types[mt].kind_plus1 = UNITS_KIND_MISSIONARY + 1;
  f.col1.tribe = calloc(1, sizeof(ColonizeCol1Tribe)); /* no village on any continent */
  f.col1.head.tribe_count = 0;
  treasure_add_colony(&f, 0, 1, 9, 8);
  const int uid = units_spawn(&f.units, mt, 9, 8);
  ColonizeUnit* u = units_get(&f.units, uid);
  if (!u || !f.col1.tribe) { fixture_free(&f); return fail("strip spawn"); }
  u->nation_id = 1;
  u->orders = 0;
  u->moves = units_max_mp(&f.units, uid); /* fresh: nothing spent */
  const int r = ai_euro_20e6_missionary_arm(&f.ctx, u, 1);
  const int ok = r == 1 && u->type_index == 0 && u->moves == UNITS_MP_PER_TILE;
  if (!ok) {
    fprintf(stderr, "unit_ai_euro_20e6: strip r=%d type %d moves %d\n", r, u->type_index,
            u->moves);
  }
  free(f.col1.tribe);
  f.col1.tribe = NULL;
  fixture_free(&f);
  return ok ? 0 : fail("stripped Missionary must keep spent MP against the Colonist allotment");
}

/* FUN_521d_20e6 raw 90210-90219: the pre-LAB_4d2e act-state gate is the
 * LAST step of the arm chain. A unit standing on its 0x0c step tile still runs
 * the explorer ring scan (raw 89287: +0x3154 fatigue++) before 0984 sends it
 * out through LAB_5a78. DOSBox 1596: a French Dragoon did exactly that. */
static int unit_step_tile_still_runs_ring_scan(void) {
  Fixture f;
  if (fixture_init(&f, 1)) return 1;
  const int uid = units_spawn(&f.units, 1, 8, 8); /* Soldier, no own colony: explorer */
  ColonizeUnit* u = units_get(&f.units, uid);
  if (!u) { fixture_free(&f); return fail("step-tile spawn"); }
  u->nation_id = 1;
  u->moves = UNITS_MP_PER_TILE;
  u->orders = AI_EURO_ACT_STEP;
  u->goto_x = 8;
  u->goto_y = 8;
  (void)ai_euro_move_scoring_gate(&f.ctx, u, 1);
  const int fatigue = ai_euro_20e6_hold_scratch(u)[0];
  fixture_free(&f);
  if (fatigue != 1) {
    fprintf(stderr, "unit_ai_euro_20e6: step-tile fatigue %d\n", fatigue);
    return fail("0x0c unit on its step tile must run the ring scan before the 4d2e gate");
  }
  return 0;
}

/* FUN_521d_20e6 raw 88549 vs 88584: the iStack_6a explorer flag (and its
 * -0x5ec4 per-continent count) is computed before the own-colony garrison
 * block, so a garrisoned Soldier that then stays still counts toward the
 * cap. DOSBox 1597: two Spanish garrison Soldiers filled it. */
static int unit_garrison_soldier_counts_explorer_cap(void) {
  Fixture f;
  if (fixture_init(&f, 1)) return 1;
  treasure_add_colony(&f, 0, 1, 8, 8);
  f.colonies.colonies[0].labor_shortage = 1; /* garrison wanted */
  const int uid = units_spawn(&f.units, 1, 8, 8);
  ColonizeUnit* u = units_get(&f.units, uid);
  if (!u) { fixture_free(&f); return fail("garrison spawn"); }
  u->nation_id = 1;
  u->moves = UNITS_MP_PER_TILE;
  u->orders = 0;
  const int cid = map_continent_id_at(&f.map, 8, 8);
  memset(ai_euro_s_20e6_explorers, 0, sizeof(ai_euro_s_20e6_explorers));
  (void)ai_euro_move_scoring_gate(&f.ctx, u, 1);
  const int counted = cid >= 0 ? ai_euro_s_20e6_explorers[cid] : -1;
  const int stayed = u->col1_ai_plan == 0x47;
  fixture_free(&f);
  if (!stayed || counted != 1) { /* a lone act-state-0 Soldier is a candidate */
    fprintf(stderr, "unit_ai_euro_20e6: garrison stayed %d count %d\n", stayed, counted);
    return fail("garrisoned Soldier must still bump the explorer count");
  }
  return 0;
}

/* FUN_5bfb_10ec entry, asm 5bfb:10f4: `CMP [0xa153],AL(=0x5398); JNZ body`
 * — the pair is weighed only while the human is NOT the top-ranked nation.
 * With no shared continent (local_4 == 0) a weighed pair is war-worthy. */
static int unit_10ec_skips_while_human_tops_rank(void) {
  Fixture f;
  if (fixture_init(&f, 1)) return 1;
  f.turn = 0x50;
  f.col1.stuff.colony_pop_totals[1] = 8;
  f.col1.nation[0].gold = 100000; /* human tops FUN_5bfb_00f8 */
  const int human_top = ai_euro_10ec_war_worthy(&f.ctx, 1, 3);
  f.col1.nation[0].gold = 0;
  f.col1.nation[1].gold = 100000; /* an AI tops it */
  const int ai_top = ai_euro_10ec_war_worthy(&f.ctx, 1, 3);
  fixture_free(&f);
  if (human_top != 0 || ai_top != 1) {
    fprintf(stderr, "unit_ai_euro_20e6: 10ec human_top %d ai_top %d\n", human_top, ai_top);
    return fail("10ec must weigh war only while the human is not top-ranked");
  }
  return 0;
}

/* FUN_479b_0972 -> FUN_465b_0000 for a unit with nothing left (raw 75649 /
 * 75825): cost > left and spent != 0, so 465b reseeds and rolls — a draw
 * that can never pass at 0 left. DOSBox 1591: the unloaded French
 * Merchantman's failed step drew 365 before the next unit's 20e6. */
static int unit_spent_step_burns_465b_roll(void) {
  Fixture f;
  if (fixture_init(&f, 1)) return 1;
  const int uid = units_spawn(&f.units, 1, 8, 8);
  ColonizeUnit* u = units_get(&f.units, uid);
  if (!u) { fixture_free(&f); return fail("spent step spawn"); }
  u->nation_id = 1;
  u->moves = 0;
  u->orders = AI_EURO_ACT_STEP;
  u->goto_x = 9;
  u->goto_y = 8;
  dos_rng_seed(&f.rng, 12345);
  ColonizeDosRng want;
  dos_rng_seed(&want, ai_turn_seed(&f.ctx));
  (void)dos_rng_range(&want, 1, 3);
  ai_euro_goal_walk_479b(&f.ctx, u);
  const int stayed = u->x == 8 && u->y == 8;
  const int ok = stayed && f.rng.state == want.state;
  fixture_free(&f);
  return ok ? 0 : fail("spent unit's step must reseed and burn the 465b roll, and not move");
}

/* port_bugs.md #1442: FUN_465b_0000 raw 75505-75507 — a computer mover with
 * < 3 thirds left whose target holds another nation's unit (bVar4) takes
 * LAB_465b_01ce: FUN_281f_0934 + LAB_0bd1 (+0x314c = 0, +0x315a++), with no
 * raw 75649 reseed and no raw 75825 roll. */
static int unit_spent_step_onto_foreign_skips_465b_roll(void) {
  Fixture f;
  if (fixture_init(&f, 1)) return 1;
  f.col1.player[1].control = 1;
  const int uid = units_spawn(&f.units, 1, 8, 8);
  const int fid = units_spawn(&f.units, 1, 9, 8);
  ColonizeUnit* u = units_get(&f.units, uid);
  ColonizeUnit* foe = units_get(&f.units, fid);
  if (!u || !foe) { fixture_free(&f); return fail("01ce spawn"); }
  u->nation_id = 1;
  foe->nation_id = 2;
  u->moves = 0;
  u->orders = AI_EURO_ACT_STEP;
  u->goto_x = 9;
  u->goto_y = 8;
  u->col1_counter16 = 0;
  dos_rng_seed(&f.rng, 12345);
  const ColonizeDosRng before = f.rng;
  ai_euro_goal_walk_479b(&f.ctx, u);
  const int ok = u->x == 8 && u->y == 8 && f.rng.state == before.state &&
                 u->orders == UNITS_ORDER_NONE && u->col1_counter16 == 1 && u->moves == 0;
  if (!ok) {
    fprintf(stderr, "unit_ai_euro_20e6: 01ce at (%d,%d) orders %d counter %d moves %d\n", u->x,
            u->y, u->orders, u->col1_counter16, u->moves);
  }
  fixture_free(&f);
  return ok ? 0 : fail("spent step onto a foreign unit must take 01ce: no reseed, no roll");
}

/* port_bugs.md #1446: an AI Missionary next to its 20e6 village pick visits
 * once, on 479b's step (465b -> FUN_4d56_4528 case 7 incite here, then the
 * code-1 exhaust). The old arm-side adjacent visit incited first, so the
 * walk's 4528 found alarm >= 0x4b and established a mission on top. */
static int unit_missionary_adjacent_village_visits_once(void) {
  Fixture f;
  if (fixture_init(&f, 1)) return 1;
  snprintf(f.units.types[3].name, sizeof(f.units.types[3].name), "Missionaries");
  f.units.types[3].movement = 1;
  f.units.types[3].cargo = 0;
  f.units.types[3].kind_plus1 = UNITS_KIND_MISSIONARY + 1; /* DOS type 3 */
  f.col1.player[1].control = 1;
  f.col1.nation[1].gold = 50000;
  f.ctx.euro_power_rank_ok = true;
  f.ctx.euro_power_rank[0] = 1;
  f.ctx.euro_power_rank[1] = 0;
  ColonizeCol1Tribe* t = calloc(1, sizeof(ColonizeCol1Tribe));
  if (!t) { fixture_free(&f); return fail("visit tribe alloc"); }
  t->x = 9;
  t->y = 8;
  t->nation_id = 4;
  t->mission = 2; /* foreign mission: code 7 on any roll (OVL13 0x46ba, #1459) */
  f.col1.tribe = t;
  f.col1.head.tribe_count = 1;
  f.col1.indian[0].euro_diplo[0] |= COL1_INDIAN_MET_BIT;
  /* The incite gate reads the Euro-side byte, 0a38(euro, tribe+4) (#1618). */
  ai_diplo_write(&f.col1, 0, 4, (uint8_t)(ai_diplo_read(&f.col1, 0, 4) | COL1_INDIAN_MET_BIT));
  const int uid = units_spawn(&f.units, 3, 8, 8);
  ColonizeUnit* u = units_get(&f.units, uid);
  if (!u) { free(t); f.col1.tribe = NULL; fixture_free(&f); return fail("visit spawn"); }
  u->nation_id = 1;
  u->orders = 0;
  u->moves = units_max_mp(&f.units, uid);
  struct ai_euro_act_ctx a;
  memset(&a, 0, sizeof(a));
  a.ctx = &f.ctx;
  a.u = u;
  a.nation_id = 1;
  a.ukind = UNITS_KIND_MISSIONARY;
  (void)ai_euro_act_land_treasure(&a);
  u = units_get(&f.units, uid);
  const int ok = u && u->active && u->moves == 0 && u->orders == UNITS_ORDER_NONE &&
                 t->mission == 2 && f.col1.nation[1].gold < 50000u;
  if (!ok) {
    fprintf(stderr, "unit_ai_euro_20e6: visit active %d mission 0x%02x gold %u\n",
            u ? (int)u->active : -1, t->mission, (unsigned)f.col1.nation[1].gold);
  }
  free(t);
  f.col1.tribe = NULL;
  fixture_free(&f);
  return ok ? 0 : fail("adjacent Missionary must visit its village exactly once (one incite)");
}

/*
 * The 20e6 per-continent counts (raw 88506, 88521, 89475-89535; FUN_5952_0000
 * raw 93613) read the FUN_4962_0018 census: the land row includes a hull
 * docked in a colony (asm 4962:0171), and a colony founded after the census is
 * not in the colony row until the next census.
 */
static int unit_20e6_counts_read_census_snapshot(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) return 1;
  treasure_add_colony(&f, 0, nation, 4, 4);
  const int sid = units_spawn(&f.units, 1, 6, 4);
  const int hid = units_spawn(&f.units, 2, 4, 4);
  ColonizeUnit* s = units_get(&f.units, sid);
  ColonizeUnit* h = units_get(&f.units, hid);
  if (!s || !h) { fixture_free(&f); return fail("20e6 census spawn"); }
  s->nation_id = nation;
  h->nation_id = nation;
  seed_census(&f, nation);
  treasure_add_colony(&f, 1, nation, 8, 8); /* founded after the census */
  const int cid = map_continent_id_at(&f.map, 4, 4);
  const int cols = ai_euro_20e6_own_colonies_on(&f.ctx, nation, cid);
  const int land = ai_euro_10ec_land_units_on(&f.ctx, nation, cid);
  fixture_free(&f);
  if (cid < 0 || cols != 1 || land != 2) {
    fprintf(stderr, "20e6 census: colonies %d (want 1) land %d (want 2)\n", cols, land);
    return fail("20e6 counts must read the census rows, not live walks");
  }
  return 0;
}

/* One FUN_5bfb_13b0 cancel (raw 97260-97316): the French (1, AI, top rank,
 * war-worthy as in unit_10ec_skips_while_human_tops_rank) meet the human (0)
 * they hold a treaty with. Returns the popup queue it left. */
static int treaty_cancel_run(const ColonizeMsgCatalog* msgs, uint32_t mask, AiPopupState* pops) {
  Fixture f;
  if (fixture_init(&f, 1)) return 1;
  f.turn = 0x50; /* (1 + 0x50 + 0) % 3 == 0: the cadence gate passes */
  f.col1.stuff.colony_pop_totals[1] = 8;
  f.col1.nation[1].gold = 100000;
  ai_diplo_write(&f.col1, 1, 0, AI_DIPLO_MET | AI_DIPLO_PEACE);
  ai_diplo_write(&f.col1, 0, 1, AI_DIPLO_MET | AI_DIPLO_PEACE);
  ColonizeUnit* ai = units_get(&f.units, units_spawn(&f.units, 1, 8, 8));
  ColonizeUnit* me = units_get(&f.units, units_spawn(&f.units, 1, 9, 8));
  if (!ai || !me) { fixture_free(&f); return fail("treaty cancel: spawn"); }
  ai->nation_id = 1;
  me->nation_id = 0;
  ai_popup_clear(pops);
  f.ctx.ai_popups = pops;
  f.ctx.messages = msgs;
  mods_campaign_set(mask);
  ai_diplo_13b0_encounter(&f.ctx, 1, 0);
  mods_campaign_set(0);
  const int cancelled = (ai_diplo_read(&f.col1, 1, 0) & AI_DIPLO_PEACE) == 0;
  fixture_free(&f);
  return cancelled ? 0 : fail("treaty cancel: 13b0 must take the cancel arm");
}

/* mods.treaty_cancel_popup: on = data/mods @MODCANCELTREATY with @DECLAREWAR's
 * MSS2 courtier; off, or on without the section = the plain notice as before. */
static int unit_13b0_treaty_cancel_popup_mod(void) {
  static ColonizeMsgCatalog mod_game;
  if (mod_game.section_count == 0) {
    assets_msg_init(&mod_game);
    assets_set_mod_data_dir("./data/mods");
    (void)assets_msg_load_file(&mod_game, "COLONIZE/GAME.TXT");
    assets_set_mod_data_dir("");
  }
  if (!assets_msg_find(&mod_game, "MODCANCELTREATY")) {
    return fail("treaty cancel: GAME.TXT + data/mods must carry @MODCANCELTREATY");
  }
  static AiPopupState pops;
  char plain[AI_POPUP_BODY_LEN];
  char modded[AI_POPUP_BODY_LEN];
  {
    Fixture f;
    if (fixture_init(&f, 1)) return 1;
    const char* na = ai_diplo_rival_name(&f.col1, 1);
    const char* nb = ai_diplo_rival_name(&f.col1, 0);
    snprintf(plain, sizeof(plain), "The %s cancel their treaty with the %s.", na, nb);
    snprintf(modded, sizeof(modded), "The {%s} cancel their peace treaty with the {%s}.", na, nb);
    fixture_free(&f);
  }
  const struct {
    const ColonizeMsgCatalog* msgs;
    uint32_t mask;
    const char* body;
    int mss;
    const char* what;
  } k_rows[] = {
      {&mod_game, 1u << MOD_TREATY_CANCEL_POPUP, modded, 2, "on"},
      {&mod_game, 0u, plain, -1, "off"},
      {test_game_txt(), 1u << MOD_TREATY_CANCEL_POPUP, plain, -1, "on, no section"},
  };
  for (size_t i = 0; i < sizeof(k_rows) / sizeof(k_rows[0]); ++i) {
    if (treaty_cancel_run(k_rows[i].msgs, k_rows[i].mask, &pops)) return 1;
    const AiPopupRequest* q = &pops.queue[0];
    if (pops.queue_count != 1 || q->tag != AI_POPUP_TAG_DIPLO_BREAK ||
        q->graphic_mss != k_rows[i].mss || strcmp(q->body, k_rows[i].body) != 0) {
      fprintf(stderr, "treaty cancel %s: count %d tag %d mss %d body '%s'\n", k_rows[i].what,
              pops.queue_count, (int)q->tag, q->graphic_mss, q->body);
      return fail("treaty cancel: wrong notice for the mod state");
    }
  }
  return 0;
}

/* #1924 fixture: ocean x 12..15, own colonies 0 at (11,4) and 1 at (11,10). */
static void improved_two_colonies(Fixture* f, int nation) {
  for (int y = 0; y < 16; ++y) {
    for (int x = 12; x < 16; ++x) {
      f->map.terrain[y * 16 + x] = 25; /* ocean */
    }
    f->map.terrain[y * 16 + 14] = 26; /* high seas */
  }
  for (int i = 0; i < 2; ++i) {
    ColonizeColony* c = &f->colonies.colonies[i];
    c->id = i;
    c->active = true;
    c->nation_id = nation;
    c->x = 11;
    c->y = i == 0 ? 4 : 10;
    c->population = 3;
    c->colonist_count = 3;
    c->colony_flags |= COLONIZE_COLONY_FLAG_COASTAL;
    c->building_in_production = -1;
  }
  f->colonies.colony_count = 2;
  f->colonies.next_id = 2;
  f->col1.player[nation].control = 1; /* AI: ai_euro_improved_nation */
  f->col1.stuff.ship_counts[nation] = 1;
  f->col1.stuff.ship_cargo_totals[nation] = 2;
  f->col1.stuff.colony_counts[nation] = 2;
  f->col1.stuff.census_pop_proxy[nation] = 6;
}

/* #1924: an improved hull with free holds collects a colony's full lot of
 * sale goods before the dock-demand trip home; a part lot does not hold it. */
static int improved_dock_demand_run(int coats, int* out_goto_x, int* out_goto_y, int* out_home) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  improved_two_colonies(&f, nation);
  f.colonies.colonies[1].stock[COLONIZE_CARGO_COATS] = (int16_t)coats;
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_COATS] = 7;
  const int ship_id = units_spawn(&f.units, 2, 13, 4);
  ColonizeUnit* ship = units_get(&f.units, ship_id);
  int rc = 0;
  if (!ship) {
    rc = fail("spawn ship");
  } else {
    ship->nation_id = nation;
    ship->moves = 4 * UNITS_MP_PER_TILE;
    f.turn = (uint32_t)(32 - ((int)(ship - f.units.units) % 32) + 1); /* not the 457e cadence */
    const int pid = units_spawn_allow_stack(&f.units, 0, 236 + nation, 236 + nation);
    ColonizeUnit* p = units_get(&f.units, pid);
    if (!p) {
      rc = fail("spawn dock colonist");
    } else {
      p->nation_id = nation;
      p->orders = UNITS_ORDER_SENTRY;
      ai_euro_dispatcher_turn(&f.ctx, nation);
      ship = units_get(&f.units, ship_id);
      *out_goto_x = ship ? ship->goto_x : -1;
      *out_goto_y = ship ? ship->goto_y : -1;
      *out_home = ship && (units_coords_in_europe_park(ship->x, ship->y) ||
                           ship->col1_ai_plan == AI_EURO_PLAN_EUROPE_BOUND);
    }
  }
  mods_campaign_set(0);
  fixture_free(&f);
  return rc;
}

static int unit_improved_dock_demand_collects_exports(void) {
  int gx = 0;
  int gy = 0;
  int home = 0;
  if (improved_dock_demand_run(250, &gx, &gy, &home) != 0) {
    return 1;
  }
  if (home || gx != 11 || gy != 10) {
    fprintf(stderr, "goto (%d,%d) home %d\n", gx, gy, home);
    return fail("hull did not head for the colony with 250 coats");
  }
  if (improved_dock_demand_run(60, &gx, &gy, &home) != 0) {
    return 1;
  }
  if (!home) {
    fprintf(stderr, "goto (%d,%d)\n", gx, gy);
    return fail("a 60-ton lot must not hold the dock-demand trip");
  }
  return 0;
}

/* #1924: an improved hull keeps its muskets at a berth that is not short of
 * them while another coastal colony is, and the delivery matrix takes them
 * there (discard t332: 400 muskets overflowed San Juan's warehouse). */
static int unit_improved_berth_routes_muskets_to_short_colony(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation) != 0) {
    return 1;
  }
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  improved_two_colonies(&f, nation);
  ColonizeColony* berth = &f.colonies.colonies[0];
  ColonizeColony* short_c = &f.colonies.colonies[1];
  berth->stock[COLONIZE_CARGO_MUSKETS] = 60;
  short_c->ai_flags = COLONIZE_COLONY_AI_SHORT_DEFENDERS;
  const int ship_id = units_spawn(&f.units, 2, 11, 4);
  ColonizeUnit* ship = units_get(&f.units, ship_id);
  int rc = 0;
  if (!ship || units_load_goods(&f.units, ship_id, COLONIZE_CARGO_MUSKETS, 100) <= 0) {
    rc = fail("spawn and load ship");
  } else {
    ship->nation_id = nation;
    ship->moves = 4 * UNITS_MP_PER_TILE;
    ai_euro_dispatcher_turn(&f.ctx, nation);
    ship = units_get(&f.units, ship_id);
    int aboard = 0;
    for (int h = 0; ship && h < units_goods_hold_count(&f.units, ship_id); ++h) {
      aboard += ship->hold_goods_type[h] == COLONIZE_CARGO_MUSKETS ? units_hold_amount(&f.units, ship_id, h) : 0;
    }
    if (berth->stock[COLONIZE_CARGO_MUSKETS] != 60 || aboard + short_c->stock[COLONIZE_CARGO_MUSKETS] != 100) {
      fprintf(stderr, "berth %d aboard %d short %d\n", berth->stock[COLONIZE_CARGO_MUSKETS], aboard,
              short_c->stock[COLONIZE_CARGO_MUSKETS]);
      rc = fail("muskets dumped at a colony that was not short");
    } else if (aboard > 0 && (ship->goto_x != short_c->x || ship->goto_y != short_c->y)) {
      fprintf(stderr, "goto (%d,%d)\n", ship->goto_x, ship->goto_y);
      rc = fail("hull with kept muskets not routed to the short colony");
    }
  }
  mods_campaign_set(0);
  fixture_free(&f);
  return rc;
}

/* #1933: an improved hull keeps sale cargo the berth has no use for (discard
 * t72: Quebec's Rum went ashore at Guadeloupe and spoiled) but still lands
 * Food, and the freed hold may load the berth's own Rum; with the mod off DOS
 * dumps both. */
static int unit_improved_berth_keeps_unwanted_cargo(void) {
  const int nation = 1;
  for (int improved = 0; improved < 2; ++improved) {
    Fixture f;
    if (fixture_init(&f, nation) != 0) {
      return 1;
    }
    mods_campaign_set(improved ? 1u << MOD_AI_IMPROVEMENTS : 0u);
    improved_two_colonies(&f, nation);
    ColonizeColony* berth = &f.colonies.colonies[0];
    berth->stock[COLONIZE_CARGO_RUM] = 26;
    const int ship_id = units_spawn(&f.units, 2, 11, 4);
    ColonizeUnit* ship = units_get(&f.units, ship_id);
    int rc = 0;
    if (!ship || units_load_goods(&f.units, ship_id, COLONIZE_CARGO_RUM, 96) <= 0 ||
        units_load_goods(&f.units, ship_id, COLONIZE_CARGO_FOOD, 50) <= 0) {
      rc = fail("spawn and load ship");
    } else {
      ship->nation_id = nation;
      ship->moves = 4 * UNITS_MP_PER_TILE;
      ai_euro_dispatcher_turn(&f.ctx, nation);
      /* Mod off, the load matrix re-loads the dumped Rum, so only the
       * Food landing and the Rum total pin the dump there. */
      const int rum = berth->stock[COLONIZE_CARGO_RUM];
      const int food = berth->stock[COLONIZE_CARGO_FOOD];
      int aboard = 0;
      ship = units_get(&f.units, ship_id);
      for (int h = 0; ship && h < units_goods_hold_count(&f.units, ship_id); ++h) {
        aboard += ship->hold_goods_type[h] == COLONIZE_CARGO_RUM ? units_hold_amount(&f.units, ship_id, h) : 0;
      }
      if (food != 50 || rum + aboard != 122 || (improved && aboard < 96)) {
        fprintf(stderr, "improved %d: berth rum %d aboard %d food %d\n", improved, rum, aboard, food);
        rc = fail(improved ? "improved hull dumped Rum the berth has no use for"
                           : "mod off must keep the DOS dump of every hold");
      }
    }
    mods_campaign_set(0);
    fixture_free(&f);
    if (rc) {
      return rc;
    }
  }
  return 0;
}

/* #1934: furs at the warehouse cap are not doubled for an improved hull, so
 * Rum (price byte 10 x 77) beats furs (5 x 100); DOS doubles them (1000). */
static int unit_improved_load_pick_no_raw_cap_double(void) {
  const int nation = 1;
  for (int improved = 0; improved < 2; ++improved) {
    Fixture f;
    if (fixture_init(&f, nation) != 0) {
      return 1;
    }
    mods_campaign_set(improved ? 1u << MOD_AI_IMPROVEMENTS : 0u);
    improved_two_colonies(&f, nation);
    ColonizeColony* c = &f.colonies.colonies[0];
    c->stock[COLONIZE_CARGO_FURS] = 100;
    c->stock[COLONIZE_CARGO_RUM] = 77;
    f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_FURS] = 6;
    f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_RUM] = 11;
    const int g = ai_euro_20e6_load_pick(&f.ctx, c, nation, 1);
    mods_campaign_set(0);
    fixture_free(&f);
    if (g != (improved ? COLONIZE_CARGO_RUM : COLONIZE_CARGO_FURS)) {
      fprintf(stderr, "improved %d: picked %d\n", improved, g);
      return fail("load pick cap doubling");
    }
  }
  return 0;
}

static const TestCase k_cases[] = {
    {"unit_improved_load_pick_no_raw_cap_double", unit_improved_load_pick_no_raw_cap_double},
    {"unit_improved_berth_keeps_unwanted_cargo", unit_improved_berth_keeps_unwanted_cargo},
    {"unit_improved_dock_demand_collects_exports", unit_improved_dock_demand_collects_exports},
    {"unit_improved_berth_routes_muskets_to_short_colony", unit_improved_berth_routes_muskets_to_short_colony},
    {"unit_13b0_treaty_cancel_popup_mod", unit_13b0_treaty_cancel_popup_mod},
    {"unit_20e6_counts_read_census_snapshot", unit_20e6_counts_read_census_snapshot},
    {"unit_spent_step_burns_465b_roll", unit_spent_step_burns_465b_roll},
    {"unit_spent_step_onto_foreign_skips_465b_roll", unit_spent_step_onto_foreign_skips_465b_roll},
    {"unit_missionary_adjacent_village_visits_once", unit_missionary_adjacent_village_visits_once},
    {"unit_10ec_skips_while_human_tops_rank", unit_10ec_skips_while_human_tops_rank},
    {"unit_garrison_soldier_counts_explorer_cap", unit_garrison_soldier_counts_explorer_cap},
    {"unit_step_tile_still_runs_ring_scan", unit_step_tile_still_runs_ring_scan},
    {"unit_missionary_strip_keeps_spent_mp", unit_missionary_strip_keeps_spent_mp},
    {"unit_labor_arm_binds_colony_goal", unit_labor_arm_binds_colony_goal},
    {"unit_labor_arm_picks_colony_by_id", unit_labor_arm_picks_colony_by_id},
    {"unit_stance_counts_native_village_population",
     unit_stance_counts_native_village_population},
    {"unit_stance_ignores_remote_war_and_sticky", unit_stance_ignores_remote_war_and_sticky},
    {"unit_border_park_does_not_refresh_encounter_timer",
     unit_border_park_does_not_refresh_encounter_timer},
    {"unit_border_park_inherits_previous_flood_stack_word",
     unit_border_park_inherits_previous_flood_stack_word},
    {"unit_ship_step_leaves_12f6_stack_word", unit_ship_step_leaves_12f6_stack_word},
    {"unit_ship_index_gates_skip_deleted_slots", unit_ship_index_gates_skip_deleted_slots},
    {"unit_wander_hostile_stack_counts_every_unit", unit_wander_hostile_stack_counts_every_unit},
    {"unit_prologue_missed_colony_dist_9999", unit_prologue_missed_colony_dist_9999},
    {"unit_attack_term_unarmed_colony_stack_counts", unit_attack_term_unarmed_colony_stack_counts},
    {"unit_contact_claim_reads_chain_head", unit_contact_claim_reads_chain_head},
    {"unit_ship_fort_term_reads_fort_and_fortress_bits",
     unit_ship_fort_term_reads_fort_and_fortress_bits},
    {"unit_ship_far_roam_uses_band_snapshot", unit_ship_far_roam_uses_band_snapshot},
    {"unit_ship_band_keeps_counts_after_unload", unit_ship_band_keeps_counts_after_unload},
    {"unit_ship_work_queue_uses_entry_stack", unit_ship_work_queue_uses_entry_stack},
    {"unit_border_hold_uses_treaty_gate", unit_border_hold_uses_treaty_gate},
    {"unit_improved_artillery_goes_home", unit_improved_artillery_goes_home},
    {"unit_improved_soldier_goes_to_short_colony", unit_improved_soldier_goes_to_short_colony},
    {"unit_improved_dragoon_skips_peace_park", unit_improved_dragoon_skips_peace_park},
    {"unit_improved_colonist_joins_small_colony", unit_improved_colonist_joins_small_colony},
    {"unit_improved_colonist_founds_before_filling", unit_improved_colonist_founds_before_filling},
    {"unit_improved_war_redeploy", unit_improved_war_redeploy},
    {"unit_improved_army_target_by_threat", unit_improved_army_target_by_threat},
    {"unit_improved_artillery_sally_scores", unit_improved_artillery_sally_scores},
    {"unit_improved_found_skips_war_enemy", unit_improved_found_skips_war_enemy},
    {"unit_foreign_colony_military_goal_gates", unit_foreign_colony_military_goal_gates},
    {"unit_spy_mod_off", unit_spy_mod_off},
    {"unit_spy_fog", unit_spy_fog},
    {"unit_spy_dispatch_infiltrate_intel", unit_spy_dispatch_infiltrate_intel},
    {"unit_spy_course_survives_turn", unit_spy_course_survives_turn},
    {"unit_spy_stops_in_war", unit_spy_stops_in_war},
    {"unit_spy_unreachable_drops_plan", unit_spy_unreachable_drops_plan},
    {"unit_spy_goal_lost_drops_plan", unit_spy_goal_lost_drops_plan},
    {"unit_spy_mood_records_load_safely", unit_spy_mood_records_load_safely},
    {"unit_land_contact_does_not_create_goal", unit_land_contact_does_not_create_goal},
    {"unit_4d2e_park_arms_gates", unit_4d2e_park_arms_gates},
    {"unit_spare_ship_uses_census", unit_spare_ship_uses_census},
    {"unit_improved_buys_warship_by_strength", unit_improved_buys_warship_by_strength},
    {"unit_improved_frigate_hunts_privateer", unit_improved_frigate_hunts_privateer},
    {"unit_improved_frigate_escorts_hull", unit_improved_frigate_escorts_hull},
    {"unit_improved_frigate_breaks_blockade", unit_improved_frigate_breaks_blockade},
    {"unit_europe_departure_runs_during_planning", unit_europe_departure_runs_during_planning},
    {"unit_ship_idle_tail_treaty", unit_ship_idle_tail_treaty},
    {"unit_adjacent_foreign_domains", unit_adjacent_foreign_domains},
    {"unit_explorer_own_tile_bonus_fixed", unit_explorer_own_tile_bonus_fixed},
    {"unit_adjacent_foreign_medium_fixed", unit_adjacent_foreign_medium_fixed},
    {"unit_scout_angry_village_fixed", unit_scout_angry_village_fixed},
    {"unit_gate_adjacent_foe_reaches_scorer", unit_gate_adjacent_foe_reaches_scorer},
    {"unit_goal_walk_keeps_stored_goal", unit_goal_walk_keeps_stored_goal},
    {"unit_goal_binding_dropped_on_arrival", unit_goal_binding_dropped_on_arrival},
    {"unit_idle_act_state_takes_fresh_goal", unit_idle_act_state_takes_fresh_goal},
    {"unit_adjacent_act_state_takes_no_goal", unit_adjacent_act_state_takes_no_goal},
    {"unit_border_park_beside_foreign_colony", unit_border_park_beside_foreign_colony},
    {"unit_border_park_skipped_when_stacked", unit_border_park_skipped_when_stacked},
    {"unit_border_park_skipped_without_colony", unit_border_park_skipped_without_colony},
    {"unit_border_park_skipped_on_own_colony", unit_border_park_skipped_on_own_colony},
    {"unit_treasure_in_colony_cash_in", unit_treasure_in_colony_cash_in},
    {"unit_treasure_cash_in_silent_under_woi", unit_treasure_cash_in_silent_under_woi},
    {"unit_treasure_outside_colony_not_cashed", unit_treasure_outside_colony_not_cashed},
    {"unit_treasure_dead_end_always_rewrites", unit_treasure_dead_end_always_rewrites},
    {"unit_treasure_dead_end_reused_slot", unit_treasure_dead_end_reused_slot},
    {"unit_improved_treasure_king_galleon", unit_improved_treasure_king_galleon},
    {"unit_wander_step_is_adjacent", unit_wander_step_is_adjacent},
    {"unit_patrol_returns_to_colony", unit_patrol_returns_to_colony},
    {"unit_surplus_recall_ignores_colony_owner", unit_surplus_recall_ignores_colony_owner},
    {"unit_goal_walk_miss_exhausts_hull", unit_goal_walk_miss_exhausts_hull},
    {"unit_stale_goto_rescored_at_full_mp", unit_stale_goto_rescored_at_full_mp},
    {"unit_scout_visits_village_at_war", unit_scout_visits_village_at_war},
    {"unit_ring_hop_commits_far_goto", unit_ring_hop_commits_far_goto},
    {"unit_ring_hop_wins_over_surplus_recall", unit_ring_hop_wins_over_surplus_recall},
    {"unit_ring_hop_coarse_mask_ignores_unit_bit", unit_ring_hop_coarse_mask_ignores_unit_bit},
    {"unit_explorer_clears_explore_goal_on_its_tile", unit_explorer_clears_explore_goal_on_its_tile},
    {"unit_colony_sail_targets_needy_colony", unit_colony_sail_targets_needy_colony},
    {"unit_wagon_dead_end_destroyed", unit_wagon_dead_end_destroyed},
    {"unit_wagon_with_target_survives", unit_wagon_with_target_survives},
    {"unit_empty_ship_hs_cadence", unit_empty_ship_hs_cadence},
    {"unit_europe_dock_demand_sails_home", unit_europe_dock_demand_sails_home},
    {"unit_europe_dock_demand_uses_tile_stack_snapshot",
     unit_europe_dock_demand_uses_tile_stack_snapshot},
    {"unit_europe_dock_demand_throttled_by_lane", unit_europe_dock_demand_throttled_by_lane},
    {"unit_europe_lane_crossing_ticks", unit_europe_lane_crossing_ticks},
    {"unit_9456_census_skips_stamped_new_world_hull", unit_9456_census_skips_stamped_new_world_hull},
    {"unit_europe_lane_shared_arrival_transfers_passenger", unit_europe_lane_shared_arrival_transfers_passenger},
    {"unit_berth_puts_unmarked_riders_ashore", unit_berth_puts_unmarked_riders_ashore},
    {"unit_berth_cower_leaves_riders_ashore", unit_berth_cower_leaves_riders_ashore},
    {"unit_europe_lane_arrival_uses_hull_tile", unit_europe_lane_arrival_uses_hull_tile},
    {"unit_europe_lane_arrival_no_tile_destroys_nothing",
     unit_europe_lane_arrival_no_tile_destroys_nothing},
    {"unit_europe_lane_arrivals_place_in_chain_order", unit_europe_lane_arrivals_place_in_chain_order},
    {"unit_europe_lane_hop_appends_at_chain_tail", unit_europe_lane_hop_appends_at_chain_tail},
    {"unit_europe_entry_rebuilds_load_from_bucket", unit_europe_entry_rebuilds_load_from_bucket},
    {"unit_delivery_matrix_skips_full_producer", unit_delivery_matrix_skips_full_producer},
    {"unit_delivery_sell_tail_dumps_cargo", unit_delivery_sell_tail_dumps_cargo},
    {"unit_load_matrix_picks_priced_cargo", unit_load_matrix_picks_priced_cargo},
    {"unit_ship_berth_dumps_whole_hull", unit_ship_berth_dumps_whole_hull},
    {"unit_berth_marks_then_assembles_passenger", unit_berth_marks_then_assembles_passenger},
    {"unit_work_queue_pickup_aims_at_goods_colony", unit_work_queue_pickup_aims_at_goods_colony},
    {"unit_wagon_load_matrix_starts_village_errand", unit_wagon_load_matrix_starts_village_errand},
    {"unit_wagon_errand_trades_at_village", unit_wagon_errand_trades_at_village},
    {"unit_wagon_errand_dead_end_destroyed", unit_wagon_errand_dead_end_destroyed},
    {"unit_scout_revisits_unscouted_village", unit_scout_revisits_unscouted_village},
    {"unit_tile_chain_counts_passengers", unit_tile_chain_counts_passengers},
};

TEST_MAIN(k_cases)
