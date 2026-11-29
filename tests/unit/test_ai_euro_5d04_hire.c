/*
 * Focused unit tests for ai_euro_5d04_hire_ladder_tail (FUN_521d_5d04 raw
 * 86065-86561), specifically the operand derivations resolved 2026-09-07e and
 * the two branches that were wrong before it:
 *
 *   DS:0xa0cc[16]  per-cargo demand = own colonies specialising in it MINUS
 *                  what is already afloat (raw 93107-93163) — the departing
 *                  ship's buy test at raw 93036/93050.
 *   DS:0x945a[n]   land units on this nation's Europe dock, the seed of
 *                  `local_46`, the bar a cargo's demand must clear (raw
 *                  92983-92988).
 *   DS:0xa0b8[n]   own colonies flagged NEEDS_COLONISTS, the recruit-slot
 *                  swap gate at raw 92592-92625.
 *   raw 92745-92748  past turn 99 the Pioneer-training arm is SKIPPED when
 *                  RNG(0,2) <= unit_type_counts[n][2] (own Pioneers).
 *
 * The tail is static, so the seam is ai_euro_dispatcher_turn, as in the other
 * ai_euro tests. Every fixture below pins the whole census window it reads
 * (never a blank one) and keeps the earlier phases of the ladder provably
 * inert, so the assertion is about the branch under test and nothing else:
 *
 *   - ship-buy ladder: `ship_cargo_totals(4) > census_pop_proxy/2 + colony_counts(1)`
 *     → returns immediately, no purchase, no RNG draw;
 *   - bVar7 cargo_short: `4 <= ((0 >> 1) + 1*2) >> 1 = 1` is false;
 *   - bVar21 no_ships: ship_counts != 0, so no gold floor is applied;
 *   - treasury bump: head.turn < 20 (or colony_counts 0 + year 1500) → +0;
 *   - the two-pass hire loop only walks the Europe list, which holds nothing
 *     "skilled" (a ship's dispatch byte is 0x0d) unless the case adds one.
 *
 * Cross-test note: the tail's per-nation scratch (crosses bank / delay byte)
 * is a file-static that no dispatcher call resets, so every case here is
 * written to leave it at zero (no muskets/horses training, no recruit buy on
 * the nations the later cases use).
 */
#include "../common/ai_fixture.h"
#include "core/ai_diplo.h"
#include "core/ai_euro.h"
#include "core/ai_euro_internal.h"
#include "core/ai_goals.h"
#include "core/ai_popup.h"
#include "core/col1_save.h"
#include "core/colony.h"
#include "core/colony_production.h"
#include "core/dos_buggy.h"
#include "core/dos_rng.h"
#include "core/europe.h"
#include "core/mods.h"
#include "core/map.h"
#include "core/turn.h"
#include "core/units_cargo.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../common/test_runner.h"

#define TEST_NAME "unit_ai_euro_5d04_hire"
#include "../common/test_fail.h"

/* The Europe pool tile the AI spawns/keeps dock units on (ai_euro_in_europe:
 * x >= 200 || y >= 200). */
#define EUROPE_X 200
#define EUROPE_Y 100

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

static int fixture_init(Fixture* f, int nation, int turn, unsigned seed) {
  memset(f, 0, sizeof(*f));
  units_last_hold_amount = 0; /* DS:0x8dc4 is process state: isolate cases */
  if (!fx_map_alloc(&f->map, 16, 16, 2, true)) {
    return fail("alloc map");
  }
  for (int y = 0; y < 16; ++y) {
    for (int x = 12; x < 16; ++x) {
      f->map.terrain[y * 16 + x] = 25; /* MAP_OCEAN_INDEX */
    }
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
  snprintf(f->units.types[3].name, sizeof(f->units.types[3].name), "Pioneer");
  f->units.types[3].movement = 1;
  f->units.types[3].domain = COLONIZE_UNIT_DOMAIN_LAND;
  f->units.types[3].space = 1;
  snprintf(f->units.types[4].name, sizeof(f->units.types[4].name), "Missionary");
  f->units.types[4].movement = 1;
  f->units.types[4].domain = COLONIZE_UNIT_DOMAIN_LAND;
  f->units.types[4].space = 1;
  colonies_init(&f->colonies);
  col1_save_init(&f->col1);
  memset(f->col1.nation, 0, sizeof(f->col1.nation));
  memset(f->col1.head.nation_relation, 0, sizeof(f->col1.head.nation_relation));
  memset(f->col1.head.founding_father, 0xff, sizeof(f->col1.head.founding_father));
  for (int i = 0; i < 4; ++i) {
    f->col1.player[i].control = 0;
    f->col1.player[i].diplomacy = 0;
  }
  /* Census window — every cell the 5d04 gates read, set on purpose. */
  f->col1.stuff.ship_counts[nation] = 1;
  f->col1.stuff.ship_cargo_totals[nation] = 4;
  f->col1.stuff.colony_counts[nation] = 1;
  f->col1.stuff.colony_pop_totals[nation] = 3;
  f->col1.stuff.census_pop_proxy[nation] = 0;
  f->col1.stuff.free_colonist_counts[nation] = 1;
  f->col1.stuff.veteran_teach_threshold[nation] = 0;
  /* Nation record: recruit pool + crosses, so the hire prices are exact.
   * recruit[] holds @JOB professions; 0x1c = "none" keeps the profession gate
   * at 0 and makes a popped recruit a plain Free Colonist. */
  f->col1.nation[nation].gold = 1000;
  f->col1.nation[nation].recruit_count = 0;
  f->col1.nation[nation].current_crosses = 0;
  f->col1.nation[nation].needed_crosses = 0;
  for (int i = 0; i < 3; ++i) {
    f->col1.nation[nation].recruit[i] = 0x1c;
  }
  f->col1.head.turn = (uint16_t)turn;
  f->col1.head.year = 1500;
  f->col1.head.difficulty = 0;
  f->col1.head.game_options.woi = 0;
  dos_rng_seed(&f->rng, seed);
  f->turn = (uint32_t)turn;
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
  f->ctx.rng_seed = (int)seed;
  f->ctx.status = f->status;
  f->ctx.status_size = sizeof(f->status);
  return 0;
}

static void fixture_free(Fixture* f) {
  fx_map_free(&f->map);
}

/*
 * One own colony whose 5952_0306 specialty settles on ORE: Ore 60 is a haul
 * surplus (>= 40) and under the 100 warehouse cap, while every cargo AFTER
 * Ore in the specialty ladder (Muskets, Horses, Food, Sugar, Tobacco, Cotton,
 * Furs, Silver) is deliberately below its own threshold, so none of them
 * overwrites it. That makes DS:0xa0cc[ORE] == 1 and every other cell 0.
 * `pop >= 3` also keeps NEEDS_COLONISTS (DS:0xa0b8) clear.
 */
static ColonizeColony* fixture_ore_colony(Fixture* f, int nation, int population) {
  ColonizeColony* c = &f->colonies.colonies[0];
  c->id = 0;
  c->active = true;
  c->nation_id = nation;
  c->x = 5;
  c->y = 4;
  c->population = (uint8_t)population;
  c->colonist_count = (uint8_t)population;
  c->stock[COLONIZE_CARGO_ORE] = 60;
  c->stock[COLONIZE_CARGO_FOOD] = 10;    /* < pop*2*2 → not a Food surplus */
  /*
   * 2026-09-18: +0x8d is no longer conjured from stock by a port-invented
   * "surplus ladder"; DOS's only AI writer is FUN_5952_035e's five
   * FUN_5952_0306 calls, whose tags are Muskets / Trade Goods / Horses /
   * Tools only. ORE is not one of them, so the specialty is stamped here
   * directly — that is how a DOS save carries it — and the four stock
   * numbers below hold every one of those five arms at want = 0 so none
   * re-stamps +0x8d over it:
   *   muskets 100 == warehouse capacity  -> arm 1 and arm 5 clear the want
   *   horses  60  >= 0x32                -> arm 3 clear
   *   tools   50  >  0x13                -> local_16 latched, arm 4 clear
   *   no COLONIZE_COLONY_FLAG_WAGON_TRAIN -> arm 2 clear
   */
  c->stock[COLONIZE_CARGO_MUSKETS] = 100;
  c->stock[COLONIZE_CARGO_HORSES] = 60;
  c->stock[COLONIZE_CARGO_TOOLS] = 50;   /* non-zero: no tools need */
  c->stock[COLONIZE_CARGO_LUMBER] = 0;
  c->specialty_cargo = (uint8_t)COLONIZE_CARGO_ORE;
  c->building_in_production = -1;
  f->colonies.colony_count = 1;
  f->colonies.next_id = 1;
  return c;
}

/*
 * Ocean on the colony's eight work plots. FUN_5952_035e's second
 * NEEDS_COLONISTS writer (ai_euro_colony_needs_colonists_5952) counts water
 * plots as blocked, so `pop - tier*2 < ring - blocked` reads 0 < 0 for the
 * fixture's tier 2 once the colony holds 4: no flag. Under the DOS phase
 * order that tick runs before 5d04, so a hand-cleared flag on
 * an all-land pop-3 colony would simply be re-raised.
 */
static void fixture_water_ring(Fixture* f, ColonizeColony* c) {
  c->population = 4;
  c->colonist_count = 4;
  for (int dy = -1; dy <= 1; ++dy) {
    for (int dx = -1; dx <= 1; ++dx) {
      if (dx || dy) {
        f->map.terrain[(c->y + dy) * f->map.width + (c->x + dx)] = 25; /* Ocean */
        f->map.layer3[(c->y + dy) * f->map.width + (c->x + dx)] = 1;
      }
    }
  }
}

/* A ship parked on the Europe dock. moves = 0 so the dispatcher's unit
 * act (which would sail it and re-run the 20e6 band on the new hull) skips
 * it: what the hull holds after the call is exactly what 5d04 did to it. */
static int spawn_europe_ship(Fixture* f, int nation) {
  const int id = units_spawn_allow_stack(&f->units, 2, 236 + nation, 236 + nation); /* dock slot x == 236+n */
  ColonizeUnit* u = id >= 0 ? units_get(&f->units, id) : NULL;
  if (!u) {
    return -1;
  }
  units_set_nation(u, nation);
  u->moves = 0;
  u->orders = 0;
  u->col1_origin = 0xff;
  return id;
}

static int spawn_europe_colonist(Fixture* f, int nation, int type_index, int profession) {
  const int id = units_spawn_allow_stack(&f->units, type_index, 236 + nation, 236 + nation);
  ColonizeUnit* u = id >= 0 ? units_get(&f->units, id) : NULL;
  if (!u) {
    return -1;
  }
  units_set_nation(u, nation);
  u->moves = 0;
  u->orders = UNITS_ORDER_SENTRY; /* a 5c3c hire parks SENTRY (raw 92291-92300); 10be boards only those */
  u->profession = (uint8_t)profession;
  return id;
}

static int ship_cargo_of(const ColonizeUnit* ship, int cargo) {
  int n = 0;
  for (int h = 0; h < COLONIZE_UNIT_CARGO_MAX; ++h) {
    if (ship->hold_goods_amount[h] > 0 && ship->hold_goods_amount[h] < 255 &&
        ship->hold_goods_type[h] == cargo) {
      n += ship->hold_goods_amount[h];
    }
  }
  return n;
}

static int ship_cargo_total(const ColonizeUnit* ship) {
  int n = 0;
  for (int h = 0; h < COLONIZE_UNIT_CARGO_MAX; ++h) {
    if (ship->hold_goods_amount[h] > 0 && ship->hold_goods_amount[h] < 255) {
      n += ship->hold_goods_amount[h];
    }
  }
  return n;
}

static int europe_land_unit_count(const Fixture* f, int nation) {
  int n = 0;
  for (int i = 0; i < COLONIZE_UNITS_MAX; ++i) {
    const ColonizeUnit* u = &f->units.units[i];
    if (!u->active || u->nation_id != nation) {
      continue;
    }
    if (u->x < 200 && u->y < 200) {
      continue;
    }
    if (units_is_sea((ColonizeUnitPool*)&f->units, u->id)) {
      continue;
    }
    n++;
  }
  return n;
}

/*
 * Case 3a — the departing ship tops its hull up with the cargo its colonies
 * want (raw 93036-93050). Turn 5: odd, so `local_46 = DS:0x945a(0) + 1 = 1`;
 * `expand_signal` is 0 (turn % 3 != 0 and the past-the-end bVar23 read is a
 * hard 0), so the `local_46 <= demand[p]` test is the ONLY way into the buy.
 * Only Ore clears it (demand 1), so exactly 100 Ore is bought, for
 * price(Ore) = euro_price + burden = 2 + 0 → 200 gold (FUN_38fd_0016; no
 * @CARGO table is loaded here, so every burden reads 0).
 *
 * The two-pass hire loop and the recruit-purchase loop stay inert here: the
 * Europe list holds only the ship (dispatch byte 0x0d → not "skilled", and
 * `local_22` = land units waiting = 0), and the recruit-slot swap is closed
 * by `colony_counts>>1 (0) <= a0b8(0) − free_colonists(1)` being false.
 */
static int departing_ship_cargo_case(bool improved) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation, 5, 100) != 0) {
    return 1;
  }
  if (improved) {
    f.col1.player[nation].control = 1;
    mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  }
  fixture_water_ring(&f, fixture_ore_colony(&f, nation, 3));
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_ORE] = 2; /* price 2 (burden 0 headless) */
  const int sid = spawn_europe_ship(&f, nation);
  if (sid < 0) {
    fixture_free(&f);
    return fail("spawn europe ship");
  }
  if (improved) {
    /* too little gold for the #1931 Dragoon buy (140 here) for the empty army */
    f.col1.nation[nation].gold = 100;
  }
  const uint32_t gold_before = f.col1.nation[nation].gold;

  ai_euro_dispatcher_turn(&f.ctx, nation);

  const ColonizeUnit* ship = units_get(&f.units, sid);
  if (!ship || !ship->active) {
    fixture_free(&f);
    return fail("europe ship vanished");
  }
  const int ore = ship_cargo_of(ship, COLONIZE_CARGO_ORE);
  /* #1903: an improved hull buys Europe imports only, so no Ore. */
  const int want = improved ? 0 : 100;
  mods_campaign_set(0);
  if (ore != want || ship_cargo_total(ship) != want ||
      f.col1.nation[nation].gold != gold_before - 2u * (unsigned)want) {
    fprintf(stderr, "ore=%d total=%d gold %u->%u\n", ore, ship_cargo_total(ship),
            (unsigned)gold_before, (unsigned)f.col1.nation[nation].gold);
    fixture_free(&f);
    return fail("departing ship cargo buy wrong");
  }
  fixture_free(&f);
  return 0;
}

static int departing_ship_buys_wanted_cargo(void) {
  return departing_ship_cargo_case(false);
}

static int departing_improved_ship_skips_new_world_cargo(void) {
  return departing_ship_cargo_case(true);
}

/* #1923: an improved hull buys muskets for a colony that wants defenders
 * and holds too few to arm one. */
static int departing_improved_ship_buys_defender_muskets(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation, 5, 1000) != 0) {
    return 1;
  }
  f.col1.player[nation].control = 1;
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  ColonizeColony* c = fixture_ore_colony(&f, nation, 3);
  fixture_water_ring(&f, c);
  c->stock[COLONIZE_CARGO_MUSKETS] = 10;
  c->ai_flags |= COLONIZE_COLONY_AI_SHORT_DEFENDERS;
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_MUSKETS] = 3;
  /* a census of 40 makes the one hull short of cargo room (cargo_short),
   * which otherwise keeps an improved hull to tools */
  f.col1.stuff.census_pop_proxy[nation] = 40;
  const int sid = spawn_europe_ship(&f, nation);
  if (sid < 0) {
    mods_campaign_set(0);
    fixture_free(&f);
    return fail("spawn europe ship");
  }
  ai_euro_dispatcher_turn(&f.ctx, nation);
  mods_campaign_set(0);
  const ColonizeUnit* ship = units_get(&f.units, sid);
  const int muskets = ship ? ship_cargo_of(ship, COLONIZE_CARGO_MUSKETS) : -1;
  fixture_free(&f);
  if (muskets != 100) {
    fprintf(stderr, "muskets aboard %d\n", muskets);
    return fail("improved hull did not buy muskets for a short colony");
  }
  return 0;
}

/*
 * Case 3b — the demand table's afloat half (raw 93163: per own ship, per
 * occupied hold, `demand[cargo]--`). Identical to 3a except the ship arrives
 * on the dock already carrying 100 Ore: the colony's +1 and the hull's −1
 * cancel, demand[Ore] = 0 < local_46 = 1, and after the sell/unload loop has
 * emptied the hull nothing is bought back.
 *
 * A port that read the demand table as a plain "colonies specialising in it"
 * count (or profession-indexed, as before 2026-09-07e) would re-buy the Ore
 * it just sold.
 */
static int afloat_cargo_cancels_colony_demand(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation, 5, 100) != 0) {
    return 1;
  }
  fixture_ore_colony(&f, nation, 3);
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_ORE] = 2;
  const int sid = spawn_europe_ship(&f, nation);
  if (sid < 0) {
    fixture_free(&f);
    return fail("spawn europe ship");
  }
  if (units_load_goods(&f.units, sid, COLONIZE_CARGO_ORE, 100) <= 0) {
    fixture_free(&f);
    return fail("load ore");
  }

  ai_euro_dispatcher_turn(&f.ctx, nation);

  const ColonizeUnit* ship = units_get(&f.units, sid);
  if (!ship || !ship->active) {
    fixture_free(&f);
    return fail("europe ship vanished");
  }
  if (ship_cargo_total(ship) != 0) {
    fprintf(stderr, "hull carries %d (ore %d) after the pass\n", ship_cargo_total(ship),
            ship_cargo_of(ship, COLONIZE_CARGO_ORE));
    fixture_free(&f);
    return fail("afloat cargo must cancel its colony's demand cell");
  }
  fixture_free(&f);
  return 0;
}

/* FUN_291f_0dc6's hold removal leaves its amount in DS:0x8dc4. The later
 * departing-goods affordability gate reuses that scratch instead of 100.
 * A sold 20-unit lot therefore makes a price-10 Ore purchase require 200
 * gold; resetting the scratch per hull to zero incorrectly permits it. */
static int sold_amount_seeds_departure_gold_gate(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation, 5, 100) != 0) {
    return 1;
  }
  fixture_ore_colony(&f, nation, 3);
  f.col1.nation[nation].gold = 100;
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_ORE] = 10;
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_SUGAR] = 1;
  const int sid = spawn_europe_ship(&f, nation);
  if (sid < 0 || units_load_goods(&f.units, sid, COLONIZE_CARGO_SUGAR, 20) != 20) {
    fixture_free(&f);
    return fail("seed departing ship's partial cargo");
  }

  ai_euro_dispatcher_turn(&f.ctx, nation);

  const ColonizeUnit* ship = units_get(&f.units, sid);
  if (!ship || ship_cargo_total(ship) != 0 || f.col1.nation[nation].gold != 100) {
    fprintf(stderr, "stale scratch hull=%d ore=%d gold=%u\n",
            ship ? ship_cargo_total(ship) : -1,
            ship ? ship_cargo_of(ship, COLONIZE_CARGO_ORE) : -1,
            (unsigned)f.col1.nation[nation].gold);
    fixture_free(&f);
    return fail("sold amount must price the following cargo buy gate");
  }
  fixture_free(&f);
  return 0;
}

/* DS:0x8dc4 is one global, not a per-hull local: a hull that sells nothing
 * (here: arrives empty) gates its buys on whatever the last hold removal
 * anywhere left there. DOSBox 1591: a French unload left 100 and the Dutch
 * hull, whose hold was boycotted, bought nothing with 61 gold. */
static int stale_scratch_carries_across_hulls(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation, 5, 100) != 0) {
    return 1;
  }
  fixture_ore_colony(&f, nation, 3);
  f.col1.nation[nation].gold = 100;
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_ORE] = 10;
  const int sid = spawn_europe_ship(&f, nation);
  if (sid < 0) {
    fixture_free(&f);
    return fail("spawn empty departing ship");
  }
  units_last_hold_amount = 100; /* an earlier unload elsewhere */

  ai_euro_dispatcher_turn(&f.ctx, nation);

  const ColonizeUnit* ship = units_get(&f.units, sid);
  const int ore = ship ? ship_cargo_of(ship, COLONIZE_CARGO_ORE) : -1;
  fixture_free(&f);
  if (ore != 0) {
    fprintf(stderr, "stale carry ore=%d\n", ore);
    return fail("buy gate must price on the stale DS:0x8dc4 from an earlier removal");
  }
  return 0;
}

/*
 * Case 3c — DS:0x945a: the dock queue raises the bar (raw 92983-92988). Same
 * colony and price as 3a, but TWO Free Colonists wait on the Europe dock, so
 * `local_46 = 2 + (turn & 1) = 3` and Ore's demand of 1 no longer clears it.
 *
 * Their presence also closes the recruit-slot swap (bVar8: a non-ship in the
 * Europe list), and the recruit-purchase loop cannot afford anything —
 * `base(140) + muskets price(20) * 50 = 1140 > 1000 gold` — so bVar9 stays 0
 * and the "ship capacity == local_24" early-exhaust arm is not what makes
 * this pass. The two-pass hire loop is likewise priced out (muskets 1000,
 * tools 2000 > gold), so the colonists are still colonists at the end.
 */
static int europe_dock_queue_raises_cargo_bar(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation, 5, 100) != 0) {
    return 1;
  }
  fixture_ore_colony(&f, nation, 3);
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_ORE] = 2;      /* buy 100 = 200 */
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_MUSKETS] = 20; /* 50 = 1000 */
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_TOOLS] = 20;   /* 100 = 2000 */
  const int sid = spawn_europe_ship(&f, nation);
  if (sid < 0 || spawn_europe_colonist(&f, nation, 0, 0x1c) < 0 ||
      spawn_europe_colonist(&f, nation, 0, 0x1c) < 0) {
    fixture_free(&f);
    return fail("spawn europe stack");
  }
  const uint32_t gold_before = f.col1.nation[nation].gold;

  ai_euro_dispatcher_turn(&f.ctx, nation);

  const ColonizeUnit* ship = units_get(&f.units, sid);
  if (!ship || !ship->active) {
    fixture_free(&f);
    return fail("europe ship vanished");
  }
  if (ship_cargo_total(ship) != 0 || f.col1.nation[nation].gold != gold_before) {
    fprintf(stderr, "hull=%d ore=%d gold %u->%u\n", ship_cargo_total(ship),
            ship_cargo_of(ship, COLONIZE_CARGO_ORE), (unsigned)gold_before,
            (unsigned)f.col1.nation[nation].gold);
    fixture_free(&f);
    return fail("dock queue should have priced the cargo buy out (local_46 = 3 > demand 1)");
  }
  fixture_free(&f);
  return 0;
}

/* FUN_291f_0ec2 -> FUN_1427_10be: the departing Caravel (2 holds) picks its
 * boarders walking the dock from the latest arrival, then carries them in
 * arrival order (cargo_ids[last] = the hull's `prev`). Fresh 1578: dock
 * 53 -> 54 -> 56, the Caravel took 56 and 54, linked 54 -> 56 -> hull. */
static int dock_boarding_takes_latest_arrivals_in_arrival_order(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation, 5, 100) != 0) {
    return 1;
  }
  fixture_ore_colony(&f, nation, 3);
  const int sid = spawn_europe_ship(&f, nation);
  const int c1 = spawn_europe_colonist(&f, nation, 0, 0x1c);
  const int c2 = spawn_europe_colonist(&f, nation, 0, 0x1c);
  const int c3 = spawn_europe_colonist(&f, nation, 0, 0x1c);
  if (sid < 0 || c1 < 0 || c2 < 0 || c3 < 0) {
    fixture_free(&f);
    return fail("spawn dock group");
  }
  ai_euro_dispatcher_turn(&f.ctx, nation);
  const ColonizeUnit* ship = units_get(&f.units, sid);
  const ColonizeUnit* u1 = units_get(&f.units, c1);
  const int ok = ship && ship->cargo_count == 2 && ship->cargo_ids[0] == c2 &&
                 ship->cargo_ids[1] == c3 && u1 && u1->aboard_ship_id < 0;
  if (!ok) {
    fprintf(stderr, "boarded n=%d ids %d,%d (want %d,%d), first aboard %d\n",
            ship ? ship->cargo_count : -1, ship ? ship->cargo_ids[0] : -1,
            ship ? ship->cargo_ids[1] : -1, c2, c3, u1 ? u1->aboard_ship_id : -2);
  }
  fixture_free(&f);
  return ok ? 0 : fail("dock boarding must take the latest arrivals, kept in arrival order");
}

/*
 * Case 3d — DS:0xa0b8: the recruit-slot swap gate (raw 92592-92625). The gate
 * is `!woi && !bVar8 && !cargo_short && (!has_any_colony || (!bVar23 &&
 * !every_third_turn && colony_counts>>1 <= a0b8 − free_colonist_counts))`.
 * With one colony, free_colonist_counts = 1 and turn 5 (not a third turn) the
 * only free variable left is DS:0xa0b8 = own colonies flagged
 * NEEDS_COLONISTS:
 *
 *   flag clear → a0b8 = 0 → 0 <= −1 false → no swap, Europe dock stays empty
 *   flag set   → a0b8 = 1 → 0 <=  0 true  → FUN_38fd_0718 puts a recruit
 *                            on the dock
 *
 * The flag is set on the fixture, not derived from `population < 3`: the port
 * refreshes it in ai_euro_colony_goals, which runs AFTER ai_euro_nation_
 * planning, so what 5d04 reads is the flag as the PREVIOUS beat left it —
 * DOS's own ordering (6d8e's prelude builds 0xa0b8 from the colony bytes
 * before it calls 5d04). The 5952 tick runs first and
 * rebuilds the flag, so the flag-clear run also rings the colony with ocean
 * (fixture_water_ring) to make the tick agree. Only the dock count is
 * checked: the departing hull's goods buy (FUN_38fd_1ebc) has no gold gate
 * and drains the purse either way.
 *
 * This case also pins the "past-the-end bVar23 read is kept as 0" decision:
 * the same gate ANDs `!unit_flag_bit5`, so a port that resolved that stale
 * register read to anything truthy could never open the gate at all.
 */
static int recruit_swap_follows_colonies_wanting_colonists(void) {
  const int nation = 1;
  for (int wants = 0; wants < 2; ++wants) {
    Fixture f;
    if (fixture_init(&f, nation, 5, 100) != 0) {
      return 1;
    }
    ColonizeColony* c = fixture_ore_colony(&f, nation, 3);
    c->ai_flags = (uint8_t)(wants ? COLONIZE_COLONY_AI_NEEDS_COLONISTS : 0);
    if (!wants) {
      fixture_water_ring(&f, c);
    }
    /* A purse that covers the 140 swap but NOT the 190 the recruit-purchase
     * loop would want for the colonist the swap just put on the dock
     * (base2 140 + muskets 50). */
    f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_ORE] = 201;
    f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_MUSKETS] = 1; /* muskets 50 = 50 (burden 0) */
    f.col1.nation[nation].gold = 300;
    if (spawn_europe_ship(&f, nation) < 0) {
      fixture_free(&f);
      return fail("spawn europe ship");
    }
    ai_euro_dispatcher_turn(&f.ctx, nation);

    const int dock = europe_land_unit_count(&f, nation);
    if (wants && dock != 1) {
      fprintf(stderr, "wants=%d dock=%d\n", wants, dock);
      fixture_free(&f);
      return fail("NEEDS_COLONISTS colony should open the recruit-slot swap");
    }
    if (!wants && dock != 0) {
      fprintf(stderr, "wants=%d dock=%d\n", wants, dock);
      fixture_free(&f);
      return fail("swap fired with no colony wanting colonists");
    }
    fixture_free(&f);
  }
  return 0;
}

/*
 * port_bugs.md #509 + #510 — what FUN_38fd_0718 / FUN_38fd_46d4 leave behind when
 * the 5d04 recruit-slot swap empties a pool slot:
 *   #509: 0718 writes `+0x314c = 1` (raw 59133) — the fresh recruit is parked
 *         SENTRY in the harbour, not with a blank order byte.
 *   #510: the emptied slot is refilled by 46d4's difficulty-scaled tier roll
 *         (raw 64554-64694, europe_nation_refill_pool_slot), so the byte left
 *         behind is a real @JOB from the pool's own remap table — never the
 *         flat `RNG(0, 0x1b)` draw the port used to make, which could leave
 *         professions 46d4 explicitly remaps away (Expert Teacher 0x12,
 *         Veteran Dragoon 0x17, 0x01..0x04) in the pool.
 */
static int recruit_swap_spawns_sentry_and_refills_pool(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation, 5, 100) != 0) {
    return 1;
  }
  ColonizeColony* c = fixture_ore_colony(&f, nation, 3);
  c->ai_flags = COLONIZE_COLONY_AI_NEEDS_COLONISTS;
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_ORE] = 201;
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_MUSKETS] = 1; /* muskets 50 = 50 (burden 0) */
  f.col1.nation[nation].gold = 300;
  if (spawn_europe_ship(&f, nation) < 0) {
    fixture_free(&f);
    return fail("spawn europe ship");
  }

  ai_euro_dispatcher_turn(&f.ctx, nation);

  if (europe_land_unit_count(&f, nation) != 1) {
    fixture_free(&f);
    return fail("expected the recruit-slot swap to put one land unit on the dock");
  }
  const ColonizeUnit* dock = NULL;
  for (int i = 0; i < COLONIZE_UNITS_MAX; ++i) {
    const ColonizeUnit* u = &f.units.units[i];
    if (u->active && u->nation_id == nation && u->x >= 200 &&
        !units_is_sea(&f.units, u->id)) {
      dock = u;
      break;
    }
  }
  if (!dock) {
    fixture_free(&f);
    return fail("dock recruit not found");
  }
  if (dock->orders != UNITS_ORDER_SENTRY) {
    fprintf(stderr, "dock recruit orders=%d want SENTRY(%d)\n", dock->orders,
            (int)UNITS_ORDER_SENTRY);
    fixture_free(&f);
    return fail("FUN_38fd_0718 +0x314c = 1 (sentry) not applied");
  }

  for (int i = 0; i < 3; ++i) {
    const int job = (int)f.col1.nation[nation].recruit[i];
    if (job > 0x1c) {
      fprintf(stderr, "pool slot %d = 0x%02x\n", i, job);
      fixture_free(&f);
      return fail("pool slot holds a job outside the @JOB range");
    }
    if (job == 0x12 || job == 0x17 || (job >= 0x01 && job <= 0x04)) {
      fprintf(stderr, "pool slot %d = 0x%02x (46d4 remaps this away)\n", i, job);
      fixture_free(&f);
      return fail("pool refill did not go through FUN_38fd_46d4");
    }
  }

  fixture_free(&f);
  return 0;
}

/*
 * Case 3e — the turn > 99 Pioneer-training skip (raw 92745-92748). The arm
 * trains a dock colonist into a Pioneer (dispatch byte 2) for
 * price(Tools) * 100; past turn 99 DOS first rolls RNG(0,2) and SKIPS the arm
 * whenever the roll is <= the nation's own Pioneer count
 * (unit_type_counts[n][2]). With two Pioneers already in the field the roll
 * can never exceed 2, so past turn 99 the arm is unreachable — while at turn
 * 99 exactly (`turn > 99` false) the same fixture trains.
 *
 * The port had this inverted (and read free_colonist_counts) before
 * 2026-09-07e, which this shape catches: it sweeps the same RNG seeds through
 * both turns and requires the early turn to train at least once and the late
 * turn never to train. `has_any_colony` is 0 here (colony_counts = 0) so the
 * arm's `!has_any_colony` entry holds regardless of turn parity, and the
 * Pioneer count comes from the census row, not from live units, so no fixture
 * Pioneer competes for the dock.
 */
static int pioneer_training_skipped_past_turn_99(void) {
  const int nation = 1;
  const int k_seeds = 24;
  int trained_early = 0;
  int trained_late = 0;
  for (int late = 0; late < 2; ++late) {
    for (int s = 0; s < k_seeds; ++s) {
      Fixture f;
      if (fixture_init(&f, nation, late ? 102 : 99, (unsigned)(7 + s * 13)) != 0) {
        return 1;
      }
      /* No colonies at all: `has_any_colony` false opens the dispatch-0 arm,
       * and the treasury bump stays 0 (local_12 = 0 + (1500-1500)/50). */
      f.col1.stuff.colony_counts[nation] = 0;
      f.col1.stuff.colony_pop_totals[nation] = 0;
      f.col1.stuff.free_colonist_counts[nation] = 0;
      f.col1.stuff.unit_type_counts[nation][2] = 2; /* own Pioneers */
      f.col1.nation[nation].gold = 5000;
      /* Tools training costs price(Tools) * 100 = 100 (affordable); the
       * muskets arm just above it (LAB_521d_6454, reachable past turn 99 via
       * the 642a fall-through) costs price(Muskets) * 50 = 6350 and is
       * therefore never `handled` — without this the late runs would skip the
       * Pioneer arm for the WRONG reason and the sweep would prove nothing.
       * The same 6350 also prices the recruit-purchase loop out (127 is the
       * ceiling: DOS reads the price byte as a signed char, #1587). */
      f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_TOOLS] = 1;
      f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_MUSKETS] = 127;
      if (spawn_europe_ship(&f, nation) < 0 ||
          spawn_europe_colonist(&f, nation, 0, 0x1c) < 0) {
        fixture_free(&f);
        return fail("spawn europe stack");
      }

      ai_euro_dispatcher_turn(&f.ctx, nation);

      int pioneers = 0;
      for (int i = 0; i < COLONIZE_UNITS_MAX; ++i) {
        const ColonizeUnit* u = &f.units.units[i];
        if (!u->active || u->nation_id != nation) {
          continue;
        }
        if (strcmp(units_display_name(&f.units, u), "Pioneer") == 0) {
          pioneers++;
        }
      }
      if (pioneers > 0) {
        if (late) {
          trained_late++;
          fprintf(stderr, "seed %u trained a Pioneer at turn 102\n", (unsigned)(7 + s * 13));
        } else {
          trained_early++;
        }
      }
      fixture_free(&f);
    }
  }
  if (trained_late != 0) {
    return fail("turn > 99 with 2 own Pioneers must always skip the training arm");
  }
  if (trained_early == 0) {
    return fail("turn 99 fixture never trains — the sweep proves nothing");
  }
  printf("unit_ai_euro_5d04_hire: pioneer sweep trained %d/%d at turn 99, %d at turn 102\n",
         trained_early, k_seeds, trained_late);
  return 0;
}

/* DB-73: the AI pays the Europe Artillery price, 500 + 100 per prior buy. */
static int artillery_price_escalates(void) {
  ColonizeCol1Nation nat;
  memset(&nat, 0, sizeof(nat));
  if (ai_euro_5d04_artillery_price(&nat) != 500) {
    return fail("first Artillery must cost 500");
  }
  nat.artillery_count = 3;
  if (ai_euro_5d04_artillery_price(&nat) != 800) {
    return fail("fourth Artillery must cost 800");
  }
  return 0;
}

/* #1479: the turn>99 discount wraps at int16 (asm 521d:68d3-68f3). */
static int late_discount_wraps_int16(void) {
  if (ai_euro_5d04_late_discount(4, 500) != -200) {
    return fail("Viceroy 500 must be discounted by 200");
  }
  if (ai_euro_5d04_late_discount(4, 1000) != 255) {
    return fail("Viceroy 1000: 40000 wraps to -25536, a +255 surcharge");
  }
  if (ai_euro_5d04_late_discount(2, 1000) != -200) {
    return fail("Governor 1000 must be discounted by 200");
  }
  return 0;
}

/*
 * TB-56 (C-71): the dispatch-0 Pioneer training writes only the type in DOS
 * (raw 92770-92783), so the Pioneer keeps the record's tools byte (0 here);
 * opencol (dos_buggy_behavior() off) gives it the 100 tools it paid for.
 */
static int pioneer_training_tools(void) {
  const int nation = 1;
  for (int buggy = 0; buggy < 2; ++buggy) {
    int checked = 0;
    for (int s = 0; s < 24 && !checked; ++s) {
      Fixture f;
      if (fixture_init(&f, nation, 99, (unsigned)(7 + s * 13)) != 0) {
        return 1;
      }
      f.col1.stuff.colony_counts[nation] = 0;
      f.col1.stuff.colony_pop_totals[nation] = 0;
      f.col1.stuff.free_colonist_counts[nation] = 0;
      f.col1.stuff.unit_type_counts[nation][2] = 2;
      f.col1.nation[nation].gold = 5000;
      f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_TOOLS] = 1;
      f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_MUSKETS] = 127;
      if (spawn_europe_ship(&f, nation) < 0 || spawn_europe_colonist(&f, nation, 0, 0x1c) < 0) {
        fixture_free(&f);
        return fail("spawn europe stack");
      }
      dos_buggy_behavior_set(buggy != 0);
      ai_euro_dispatcher_turn(&f.ctx, nation);
      dos_buggy_behavior_set(true);
      for (int i = 0; i < COLONIZE_UNITS_MAX; ++i) {
        const ColonizeUnit* u = &f.units.units[i];
        if (!u->active || u->nation_id != nation ||
            strcmp(units_display_name(&f.units, u), "Pioneer") != 0) {
          continue;
        }
        const int want = buggy ? 0 : 100;
        if (u->tools != want) {
          fprintf(stderr, "buggy=%d seed %u: Pioneer tools %d, want %d\n", buggy,
                  (unsigned)(7 + s * 13), u->tools, want);
          fixture_free(&f);
          return fail("5d04 Pioneer training tools");
        }
        checked = 1;
      }
      fixture_free(&f);
    }
    if (!checked) {
      return fail("no seed trained a Pioneer");
    }
  }
  return 0;
}

/*
 * port_bugs.md #1135 (america resync 157): the Pioneer arm's two rolls miss with
 * `goto LAB_521d_638a` (raw 92749, 92754), past the Missionary arm. Turn 105
 * (> 99, % 7 == 0) with 2 own Pioneers: whenever the first rng(0,2) passes,
 * the turn > 99 roll always misses and the dock colonist must NOT be blessed;
 * only a first-roll miss falls through to the Missionary arm.
 */
static int pioneer_roll_miss_skips_missionary_arm(void) {
  const int nation = 1;
  const int k_seeds = 24;
  int blessed = 0;
  for (int s = 0; s < k_seeds; ++s) {
    Fixture f;
    if (fixture_init(&f, nation, 105, (unsigned)(7 + s * 13)) != 0) {
      return 1;
    }
    f.col1.stuff.colony_counts[nation] = 0;
    f.col1.stuff.colony_pop_totals[nation] = 0;
    f.col1.stuff.free_colonist_counts[nation] = 0;
    f.col1.stuff.unit_type_counts[nation][2] = 2; /* own Pioneers */
    f.col1.stuff.unit_type_counts[nation][3] = 0; /* own Missionaries */
    f.col1.nation[nation].gold = 5000;
    f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_TOOLS] = 1;
    f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_MUSKETS] = 127;
    if (spawn_europe_ship(&f, nation) < 0 ||
        spawn_europe_colonist(&f, nation, 0, 0x1c) < 0) {
      fixture_free(&f);
      return fail("spawn europe stack");
    }
    ai_euro_dispatcher_turn(&f.ctx, nation);
    for (int i = 0; i < COLONIZE_UNITS_MAX; ++i) {
      const ColonizeUnit* u = &f.units.units[i];
      if (u->active && u->nation_id == nation &&
          strcmp(units_display_name(&f.units, u), "Missionary") == 0) {
        blessed++;
        break;
      }
    }
    fixture_free(&f);
  }
  if (blessed == 0) {
    return fail("a first-roll Pioneer miss must still reach the Missionary arm");
  }
  if (blessed == k_seeds) {
    return fail("a turn > 99 Pioneer roll miss must skip the Missionary arm");
  }
  return 0;
}

/*
 * The 5d04 dock walk is the DOS tile chain, newest arrival first (FUN_281f_07e0
 * = 1427_005c + 0002, FUN_281f_02e4 = 1427_004a, raw 92627-92630), not slot
 * order: walking slots handed the retype arms the wrong dock colonist
 * (America seed-100 saves 44, 49, 52, 54).
 */
static int dock_walk_is_newest_first(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation, 5, 1) != 0) {
    return 1;
  }
  const int older = spawn_europe_colonist(&f, nation, 0, 0x1c);
  const int newer = spawn_europe_colonist(&f, nation, 0, 0x1c);
  const int ship = spawn_europe_ship(&f, nation);
  const int other = spawn_europe_colonist(&f, 2, 0, 0x1c); /* another nation's dock unit */
  if (older < 0 || newer < 0 || ship < 0 || other < 0) {
    fixture_free(&f);
    return fail("spawn europe stack");
  }
  ai_euro_s_5d04_ctx = &f.ctx;
  ai_euro_s_5d04_nation = nation;
  int got[4] = {-1, -1, -1, -1};
  int n = 0;
  for (int i = ai_euro_5d04_cb_list_iter_first(0); i >= 0 && n < 4; i = ai_euro_5d04_cb_list_iter_next(i)) {
    got[n++] = f.units.units[i].id;
  }
  ai_euro_s_5d04_ctx = NULL;
  fixture_free(&f);
  if (n != 3 || got[0] != ship || got[1] != newer || got[2] != older) {
    fprintf(stderr, "walk n=%d ids %d,%d,%d (want %d,%d,%d)\n", n, got[0], got[1], got[2], ship, newer, older);
    return fail("dock walk must follow the tile chain, newest arrival first");
  }
  return 0;
}

/*
 * port_bugs.md #555 — past turn 199 the Missionary-training arm is gated by
 * `FUN_281f_04d4(rng,0,3) == 0` (DOS-LITERAL FUN_521d_5d04 raw 92785-92788:
 * `iVar14 = FUN_281f_04d4(...); if (iVar14 != 0) goto LAB_521d_638a;`), i.e.
 * proceed on a 1-in-4 roll. Before the fix the port tested `!= 0`, proceeding
 * on a 3-in-4 roll instead — triple the late-game bless rate. This sweeps
 * many seeds at turn 203 (> 199, and 203 % 7 == 0 to clear the second gate)
 * with the profession gate forced open (recruit profession 0x1c), so the
 * only randomness left is the turn>199 roll itself, and checks the observed
 * bless rate lands near 25%, not 75%.
 */
static int missionary_bless_roll_matches_dos_one_in_four(void) {
  const int nation = 1;
  const int k_seeds = 200;
  int trained = 0;
  for (int s = 0; s < k_seeds; ++s) {
    Fixture f;
    if (fixture_init(&f, nation, 203, (unsigned)(11 + s * 17)) != 0) {
      return 1;
    }
    f.col1.stuff.colony_counts[nation] = 0;
    f.col1.stuff.colony_pop_totals[nation] = 0;
    f.col1.stuff.free_colonist_counts[nation] = 0;
    f.col1.stuff.unit_type_counts[nation][3] = 0; /* own Missionaries */
    f.col1.nation[nation].gold = 5000;
    /* Price the earlier muskets/tools training arms out (same trick as
     * pioneer_training_skipped_past_turn_99) so a candidate never gets
     * `handled` before reaching the Missionary arm under test. */
    f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_TOOLS] = 127;
    f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_MUSKETS] = 127;
    if (spawn_europe_ship(&f, nation) < 0 ||
        spawn_europe_colonist(&f, nation, 0, 0x1c) < 0) {
      fixture_free(&f);
      return fail("spawn europe stack");
    }

    ai_euro_dispatcher_turn(&f.ctx, nation);

    int missionaries = 0;
    for (int i = 0; i < COLONIZE_UNITS_MAX; ++i) {
      const ColonizeUnit* u = &f.units.units[i];
      if (!u->active || u->nation_id != nation) {
        continue;
      }
      if (strcmp(units_display_name(&f.units, u), "Missionary") == 0) {
        missionaries++;
      }
    }
    if (missionaries > 0) {
      trained++;
    }
    fixture_free(&f);
  }
  /* Expected ~50/200 (25%); std dev ~6.1. A buggy `!= 0` gate would land
   * near 150/200 (75%). Window is > 6 std devs from the buggy rate. */
  if (trained < 20 || trained > 80) {
    fprintf(stderr, "missionary bless rate %d/%d (want near 50/%d = 25%%)\n",
            trained, k_seeds, k_seeds);
    return fail("turn > 199 bless roll must fire ~1 in 4, not ~3 in 4");
  }
  printf("unit_ai_euro_5d04_hire: missionary bless sweep trained %d/%d at turn 203\n",
         trained, k_seeds);
  return 0;
}

/*
 * Case 4 — the hire chain's @UNIT table. `ai_euro_5d04_dos_type_of` is the
 * DOS-side view of an OpenCol unit type, and its rows have to be NAMES.TXT
 * @UNIT file order (COLONIZE/NAMES.TXT:301-323): 0 Colonists .. 5 Scouts,
 * then the four WoI rows 6 Regulars / 7 Cont. Cav. / 8 Cavalry / 9 Cont.
 * Army, then 10 Treasure / 11 Artillery / 12 Wagon Train. Until 2026-09-09
 * the table tested "Cav" before "Cont", which folded Cont. Cav. onto 8 and
 * Cont. Army onto 7 — disagreeing with the sibling table
 * `ai_euro_20e6_dos_type` in the same file.
 *
 * The pool below is deliberately NOT in NAMES order, so a mapper that fell
 * back on the pool index would fail every row.
 *
 * Sea rows used to be coarse (every hull folded onto Caravel 0x0d except
 * Privateer 0x10). That was a port shortcut, not DOS: unit+0x3146 always
 * carries the real @UNIT row, so the hulls now map to their own file indices
 * 13 Caravel .. 18 Man-O-War (duplication audit AE-4; neither live consumer
 * of the mapper can tell the difference).
 */
static int dos_type_table_is_names_txt_unit_order(void) {
  static const struct {
    const char* name;
    int domain;
    int dos;
  } k_rows[] = {
    {"Cont. Cav.", COLONIZE_UNIT_DOMAIN_LAND, 7},
    {"Cavalry", COLONIZE_UNIT_DOMAIN_LAND, 8},
    {"Cont. Army", COLONIZE_UNIT_DOMAIN_LAND, 9},
    {"Regulars", COLONIZE_UNIT_DOMAIN_LAND, 6},
    {"Free Colonist", COLONIZE_UNIT_DOMAIN_LAND, 0},
    {"Soldier", COLONIZE_UNIT_DOMAIN_LAND, 1},
    {"Pioneer", COLONIZE_UNIT_DOMAIN_LAND, 2},
    {"Missionary", COLONIZE_UNIT_DOMAIN_LAND, 3},
    {"Dragoon", COLONIZE_UNIT_DOMAIN_LAND, 4},
    {"Scout", COLONIZE_UNIT_DOMAIN_LAND, 5},
    {"Treasure", COLONIZE_UNIT_DOMAIN_LAND, 0xa},
    {"Artillery", COLONIZE_UNIT_DOMAIN_LAND, 0xb},
    {"Wagon Train", COLONIZE_UNIT_DOMAIN_LAND, 0xc},
    {"Privateer", COLONIZE_UNIT_DOMAIN_SEA, 0x10},
    {"Galleon", COLONIZE_UNIT_DOMAIN_SEA, 0xf},
  };
  const int rows = (int)(sizeof(k_rows) / sizeof(k_rows[0]));

  ColonizeUnitPool units;
  memset(&units, 0, sizeof(units));
  units_reset(&units);
  units.type_count = rows;
  for (int i = 0; i < rows; ++i) {
    snprintf(units.types[i].name, sizeof(units.types[i].name), "%s", k_rows[i].name);
    units.types[i].domain = k_rows[i].domain;
    units.types[i].movement = 1;
    units.types[i].space = 1;
  }
  for (int i = 0; i < rows; ++i) {
    const int got = ai_euro_5d04_dos_type_code(&units, i);
    if (got != k_rows[i].dos) {
      fprintf(stderr, "unit_ai_euro_5d04_hire: %s -> @UNIT %d (want %d)\n", k_rows[i].name, got,
              k_rows[i].dos);
      return fail("@UNIT code table disagrees with NAMES.TXT order");
    }
  }
  printf("unit_ai_euro_5d04_hire: @UNIT code table matches NAMES.TXT order (%d rows)\n", rows);
  return 0;
}

/*
 * Case 5 — DS:0x5238[type], the hull-space column the recruit-buy loop
 * subtracts from `local_42` (raw 92656). The loop holds a DOS @UNIT code (it
 * has just written one with `set_unit_dispatch_byte`), and DS:0x5238 is a
 * DOS-indexed table, so the code must be translated back to an OpenCol pool type
 * before the row is read. Until 2026-09-09 the code went straight into
 * `units_type()` as a pool index, which only happened to agree when the pool
 * was loaded from NAMES.TXT in file order.
 *
 * The pool below puts a `space` 9 row exactly at pool index 4 (the @UNIT code
 * for Dragoons) and the real Dragoons row at index 1 with `space` 1, so the
 * translated read and the raw-index read cannot be confused.
 */
static int hull_budget_space_uses_translated_type(void) {
  ColonizeUnitPool units;
  memset(&units, 0, sizeof(units));
  units_reset(&units);
  units.type_count = 6;
  static const char* const k_names[6] = {"Free Colonist", "Dragoon", "Soldier",
                                         "Pioneer",       "Scout",   "Missionary"};
  static const int k_space[6] = {1, 1, 1, 1, 9, 1};
  for (int i = 0; i < 6; ++i) {
    snprintf(units.types[i].name, sizeof(units.types[i].name), "%s", k_names[i]);
    units.types[i].domain = COLONIZE_UNIT_DOMAIN_LAND;
    units.types[i].movement = 1;
    units.types[i].space = k_space[i];
  }
  const int space = ai_euro_5d04_dos_type_space(&units, 4); /* 4 = @UNIT Dragoons */
  if (space != 1) {
    fprintf(stderr, "unit_ai_euro_5d04_hire: DS:0x5238[4] = %d (want 1, the Dragoon row)\n", space);
    return fail("hull-space read used the DOS code as a pool index");
  }
  /* Scouts (@UNIT 5) is the row that actually sits at pool index 4 — proof
   * the fixture would have caught the old behaviour. */
  if (ai_euro_5d04_dos_type_space(&units, 5) != 9) {
    return fail("fixture wrong: Scouts row should carry space 9");
  }
  printf("unit_ai_euro_5d04_hire: DS:0x5238 read translates the @UNIT code\n");
  return 0;
}

/*
 * Case 6 — the colony `+0x1b` bit 0x10 (NEEDS_COLONISTS) latch, FUN_5952_035e
 * raw 555-563. It was an uncited `population < 3` until 2026-09-09; DOS is
 *
 *   pop < 0x20 && pop < wanted + 2*tier && pop - 2*tier < ring - blocked
 *
 * with `wanted` = FUN_15eb_0484 (8/12/32) and `tier` = FUN_15eb_0470 (2..4).
 * On an unfortified colony that is tier 2 / wanted 8, so the first clause is
 * `pop < 12` and the second `pop - 4 < 8 - blocked`, `blocked` counting
 * off-map / Ocean / High Seas field tiles unless the colony owns Docks.
 */
static int needs_colonists_latch_matches_5952(void) {
  Fixture f;
  if (fixture_init(&f, 1, 5, 7) != 0) {
    return 1;
  }
  /* Building table with a single Docks row, so the Docks override is live. */
  f.colonies.building_type_count = 1;
  snprintf(f.colonies.building_types[0].name, sizeof(f.colonies.building_types[0].name), "Docks");

  ColonizeColony* c = &f.colonies.colonies[0];
  c->active = true;
  c->nation_id = 1;
  c->x = 4; /* all-land ring: blocked = 0 */
  c->y = 4;

  /* Inland: `pop < 12` is the binding clause (pop − 4 < 8 is the same bar). */
  static const struct {
    int pop;
    int want;
  } k_inland[] = {{1, 1}, {3, 1}, {11, 1}, {12, 0}, {20, 0}};
  for (int i = 0; i < (int)(sizeof(k_inland) / sizeof(k_inland[0])); ++i) {
    c->population = k_inland[i].pop;
    const int got = ai_euro_colony_needs_colonists_5952(&f.colonies, &f.map, c) ? 1 : 0;
    if (got != k_inland[i].want) {
      fprintf(stderr, "inland pop=%d -> %d (want %d)\n", k_inland[i].pop, got, k_inland[i].want);
      fixture_free(&f);
      return fail("inland NEEDS_COLONISTS threshold");
    }
  }

  /* Coastal: x = 11 puts the whole x = 12 column (Ocean) in the ring, so
   * blocked = 3 and the second clause tightens to `pop < 9`. */
  c->x = 11;
  c->population = 8;
  if (!ai_euro_colony_needs_colonists_5952(&f.colonies, &f.map, c)) {
    fixture_free(&f);
    return fail("coastal pop 8 should still want colonists (blocked = 3)");
  }
  c->population = 9;
  if (ai_euro_colony_needs_colonists_5952(&f.colonies, &f.map, c)) {
    fixture_free(&f);
    return fail("water field tiles should tighten the latch to pop < 9");
  }
  /* Docks (@BUILDING index 6) zeroes `iStack_142`, restoring the pop < 12 bar. */
  c->has_building[0] = true;
  if (!ai_euro_colony_needs_colonists_5952(&f.colonies, &f.map, c)) {
    fixture_free(&f);
    return fail("Docks should discount the water field tiles");
  }

  /* A Stockade lifts the colony to tier 3 / wanted 12 → `pop < 18`. */
  c->has_building[0] = false;
  c->x = 4;
  c->population = 14;
  if (ai_euro_colony_needs_colonists_5952(&f.colonies, &f.map, c)) {
    fixture_free(&f);
    return fail("unfortified pop 14 must not want colonists");
  }
  fixture_free(&f);
  printf("unit_ai_euro_5d04_hire: NEEDS_COLONISTS latch follows the 5952 capacity test\n");
  return 0;
}

/*
 * TB-21 / TB-25 fixes (dos_buggy_behavior off). Colony-demand recruit loop:
 * a Soldier on the dock opens it (mode 4), the purse covers the recruit
 * (140 + 50 muskets) but not the 500 horse stock, so the fixed loop leaves
 * the recruit a Soldier (no horses, horse bank untouched) where DOS mounts
 * it. Departing-hull buy: a stale DS:0x8dc4 of 5 makes DOS gate price 10 Ore
 * at 50 gold; the fix gates at price * 100 = 1000 > the purse and buys
 * nothing. Each arm runs both ways so the case proves the fixture reaches the
 * gate. Seed 101: the recruit pops as a Soldier (seeds 100/103 roll the 1-in-5
 * Dragoon in FUN_38fd_0718, which would hide the fix).
 */
static int tb21_tb25_run(int arm, bool buggy, int* out) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation, 5, 101) != 0) {
    return 1;
  }
  dos_buggy_behavior_set(buggy);
  if (arm == 21) {
    f.units.type_count = 6;
    snprintf(f.units.types[5].name, sizeof(f.units.types[5].name), "Dragoon");
    f.units.types[5].movement = 4;
    f.units.types[5].domain = COLONIZE_UNIT_DOMAIN_LAND;
    f.units.types[5].space = 1;
    f.col1.stuff.colony_counts[nation] = 0;
    f.col1.nation[nation].gold = 300;
    f.col1.nation[nation].musket_bank_lots = 0;
    f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_MUSKETS] = 1;
    f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_HORSES] = 10;
    for (int i = 0; i < 3; ++i) {
      f.col1.nation[nation].recruit[i] = UNITS_JOB_SOLDIER;
    }
    if (spawn_europe_ship(&f, nation) < 0 || spawn_europe_colonist(&f, nation, 1, 0) < 0) {
      dos_buggy_behavior_set(true);
      fixture_free(&f);
      return fail("tb21 spawn");
    }
  } else {
    fixture_ore_colony(&f, nation, 3);
    f.col1.nation[nation].gold = 300;
    f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_ORE] = 10;
    if (spawn_europe_ship(&f, nation) < 0) {
      dos_buggy_behavior_set(true);
      fixture_free(&f);
      return fail("tb25 spawn");
    }
    units_last_hold_amount = 5;
  }
  ai_euro_dispatcher_turn(&f.ctx, nation);
  dos_buggy_behavior_set(true);
  *out = 0;
  for (int i = 0; i < COLONIZE_UNITS_MAX; ++i) {
    const ColonizeUnit* u = &f.units.units[i];
    if (!u->active || u->nation_id != nation) {
      continue;
    }
    if (arm == 21) {
      *out += (u->type_index == 5) ? 1 : 0;
    } else if (units_is_sea(&f.units, u->id)) {
      *out += ship_cargo_of(u, COLONIZE_CARGO_ORE);
    }
  }
  fprintf(stderr, "tb%d buggy=%d -> %d gold=%u\n", arm, buggy, *out,
          (unsigned)f.col1.nation[nation].gold);
  fixture_free(&f);
  return 0;
}

static int tb21_tb25_fixed(void) {
  int dos = 0;
  int fixed = 0;
  if (tb21_tb25_run(21, true, &dos) || tb21_tb25_run(21, false, &fixed)) {
    return 1;
  }
  if (dos < 1 || fixed != 0) {
    fprintf(stderr, "tb21 dragoons dos=%d fixed=%d\n", dos, fixed);
    return fail("TB-21 fix: unpaid recruit must not become a Dragoon");
  }
  if (tb21_tb25_run(25, true, &dos) || tb21_tb25_run(25, false, &fixed)) {
    return 1;
  }
  if (dos != 100 || fixed != 0) {
    fprintf(stderr, "tb25 ore dos=%d fixed=%d\n", dos, fixed);
    return fail("TB-25 fix: hull buy must be gated at price * 100");
  }
  return 0;
}

/*
 * FUN_38fd_1f0c (raw 60320-60339) sells hold 0 with no boycott test: the AI
 * dock sale empties a boycotted hold too. Sugar 20 at euro_price 5 sells at
 * 4 -> +80; the Ore buy gate (10 * 20) stays shut, so gold ends at 180.
 */
static int dock_sale_ignores_boycott(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation, 5, 100) != 0) {
    return 1;
  }
  fixture_ore_colony(&f, nation, 3);
  f.col1.nation[nation].gold = 100;
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_ORE] = 10;
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_SUGAR] = 5;
  f.col1.nation[nation].boycott_bitmap = (uint16_t)(1u << COLONIZE_CARGO_SUGAR);
  const int sid = spawn_europe_ship(&f, nation);
  if (sid < 0 || units_load_goods(&f.units, sid, COLONIZE_CARGO_SUGAR, 20) != 20) {
    fixture_free(&f);
    return fail("seed boycotted cargo");
  }
  ai_euro_dispatcher_turn(&f.ctx, nation);
  const ColonizeUnit* ship = units_get(&f.units, sid);
  const int left = ship ? ship_cargo_of(ship, COLONIZE_CARGO_SUGAR) : -1;
  const unsigned gold = (unsigned)f.col1.nation[nation].gold;
  fixture_free(&f);
  if (left != 0 || gold != 180) {
    fprintf(stderr, "boycott sale: sugar left %d (want 0) gold %u (want 180)\n", left, gold);
    return fail("5d04 dock sale must not skip a boycotted hold");
  }
  return 0;
}

/*
 * Recruit-purchase loop, Pioneer recruit (raw 92891-92897): the 100-tools
 * rebate is priced with FUN_291f_09ea (SELL, euro_price - 1), not the BUY
 * quote. Same fixture with a plain Free Colonist recruit as the baseline;
 * tools euro_price 20 -> the Pioneer run keeps 100 * 19 more gold.
 */
static int recruit_gold_after(int recruit_job, unsigned* gold_out) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation, 5, 101) != 0) {
    return 1;
  }
  f.col1.stuff.colony_counts[nation] = 0;
  f.col1.nation[nation].gold = 3000;
  f.col1.nation[nation].musket_bank_lots = 1; /* no musket surcharge */
  col1_nation_bank_4a_set(&f.col1.nation[nation], 0x32); /* no horse stock cost */
  f.col1.nation[nation].trade.euro_price[COLONIZE_CARGO_TOOLS] = 20;
  for (int i = 0; i < 3; ++i) {
    f.col1.nation[nation].recruit[i] = (uint8_t)recruit_job;
  }
  if (spawn_europe_ship(&f, nation) < 0 || spawn_europe_colonist(&f, nation, 1, 0) < 0) {
    fixture_free(&f);
    return fail("recruit fixture spawn");
  }
  ai_euro_dispatcher_turn(&f.ctx, nation);
  *gold_out = (unsigned)f.col1.nation[nation].gold;
  fixture_free(&f);
  return 0;
}

static int pioneer_recruit_rebate_uses_sell_price(void) {
  unsigned base = 0;
  unsigned pio = 0;
  if (recruit_gold_after(0x1c, &base) || recruit_gold_after(UNITS_JOB_PIONEER, &pio)) {
    return 1;
  }
  if ((int)pio - (int)base != 100 * 19) {
    fprintf(stderr, "pioneer rebate: base gold %u pioneer gold %u (diff %d, want 1900)\n",
            base, pio, (int)pio - (int)base);
    return fail("Pioneer recruit tools rebate must use the sell quote");
  }
  return 0;
}

/*
 * DS:0xa0b8, the "colonies asking for colonists" count FUN_521d_03d0 reads,
 * is zeroed at FUN_521d_6d8e entry (raw 93109) and bumped after each own
 * colony's 5952 tick (raw 93139-93141). The turn-start prelude must not count
 * last turn's flags: until the first tick ends 03d0 sees 0 and returns 8 (raw
 * 87069-87070). The tick's restart drops a stale value and the count ends
 * equal to this turn's flagged colonies.
 */
static int wanting_count_restarts_each_ai_turn(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation, 5, 100) != 0) {
    return 1;
  }
  ColonizeColony* c = fixture_ore_colony(&f, nation, 3);
  c->ai_flags = COLONIZE_COLONY_AI_NEEDS_COLONISTS; /* last turn's flag */
  /* Census bytes that make 03d0 compute 0 once the count is non-zero:
   * (census_pop 0 - colonies 1) / 4 = 0, cargo 0, avg pop 9 > 7. */
  f.col1.stuff.census_pop_proxy[nation] = 0;
  f.col1.stuff.ship_cargo_totals[nation] = 0;
  f.col1.stuff.avg_colony_pop[nation * 2] = 9;
  ai_goals_plan_scratch(nation)->colonies_wanting_colonists = 0;
  ai_goals_plan_scratch_refresh(&f.col1, &f.colonies, nation, 0);
  if (ai_goals_colonies_wanting(nation) != 0 ||
      ai_goals_founding_expansion_urgency(nation, f.colonies.colony_count) != 8) {
    fprintf(stderr, "wanting %d urgency %d\n", ai_goals_colonies_wanting(nation),
            ai_goals_founding_expansion_urgency(nation, f.colonies.colony_count));
    fixture_free(&f);
    return fail("the turn-start prelude must not count NEEDS_COLONISTS flags (raw 93109)");
  }
  ai_goals_plan_scratch(nation)->colonies_wanting_colonists = 1;
  if (ai_goals_founding_expansion_urgency(nation, f.colonies.colony_count) == 8) {
    fixture_free(&f);
    return fail("fixture: a non-zero count must move 03d0 off its return-8 arm");
  }
  ai_goals_plan_scratch(nation)->colonies_wanting_colonists = 5; /* stale */
  ai_euro_colony_tick_5952(&f.ctx, nation);
  const int flagged = (c->ai_flags & COLONIZE_COLONY_AI_NEEDS_COLONISTS) != 0;
  const int got = ai_goals_colonies_wanting(nation);
  fixture_free(&f);
  if (!flagged) {
    return fail("fixture: the pop-3 all-land colony should keep NEEDS_COLONISTS");
  }
  if (got != 1) {
    fprintf(stderr, "wanting after tick %d (want 1)\n", got);
    return fail("the tick must restart DS:0xa0b8 and count this turn's flags");
  }
  return 0;
}

/*
 * #1942 (MOD_AI_IMPROVEMENTS, not DOS): an improved AI nation's pool tier roll
 * uses the mirrored difficulty (4 - level); DOS 46d4 gives every AI difficulty
 * 1. At Viceroy the improved AI rolls exactly the human's Discoverer sequence.
 */
static void roll_pool_seq(ColonizeCol1Save* col1, int control, int seq[64]) {
  col1->player[1].control = (uint8_t)control;
  col1->nation[1].recruit_lfsr = 7;
  col1->nation[1].recruit_salt = 3;
  memset(col1->nation[1].recruit, UNITS_JOB_NONE, sizeof(col1->nation[1].recruit));
  ColonizeDosRng rng;
  dos_rng_seed(&rng, 1942);
  for (int i = 0; i < 64; ++i) {
    seq[i] = europe_nation_refill_pool_slot(col1, 1, i % 3, false, &rng);
  }
}

static int improved_pool_rolls_real_difficulty(void) {
  static ColonizeCol1Save col1;
  memset(&col1, 0, sizeof(col1));
  col1.head.difficulty = 0;
  int human[64], ai[64];
  roll_pool_seq(&col1, 0, human); /* human at Discoverer */
  col1.head.difficulty = 4;
  mods_campaign_set(0);
  roll_pool_seq(&col1, 1, ai);
  const bool dos_same = memcmp(human, ai, sizeof(human)) == 0;
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  roll_pool_seq(&col1, 1, ai);
  mods_campaign_set(0);
  if (dos_same) {
    return fail("mod off: AI rolled the human's Discoverer sequence");
  }
  if (memcmp(human, ai, sizeof(human)) != 0) {
    return fail("improved AI at Viceroy did not roll the Discoverer odds");
  }
  return 0;
}

/* #1943: the #1931 Dragoon buy takes a non-expert before a Seasoned Scout
 * (already mounted) and a Scout before other experts; with three trainable
 * experts, the cheapest to train (Fur Trader 950 before Farmer 1100,
 * Statesman 1900). */
static int dragoon_buy_case(int r0, int r1, int r2, int want) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation, 5, 100) != 0) {
    return 1;
  }
  f.col1.player[nation].control = 1;
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  /* the shared fixture has no Scouts row for a Seasoned Scout recruit */
  snprintf(f.units.types[5].name, sizeof(f.units.types[5].name), "Scout");
  f.units.types[5].movement = 4;
  f.units.types[5].domain = COLONIZE_UNIT_DOMAIN_LAND;
  f.units.types[5].space = 1;
  f.units.type_count = 6;
  f.col1.nation[nation].recruit[0] = (uint8_t)r0;
  f.col1.nation[nation].recruit[1] = (uint8_t)r1;
  f.col1.nation[nation].recruit[2] = (uint8_t)r2;
  fixture_water_ring(&f, fixture_ore_colony(&f, nation, 3));
  if (spawn_europe_ship(&f, nation) < 0) {
    mods_campaign_set(0);
    fixture_free(&f);
    return fail("spawn europe ship");
  }
  ai_euro_dispatcher_turn(&f.ctx, nation);
  mods_campaign_set(0);
  int fur = 0, other = 0;
  for (int i = 0; i < units_slot_end(&f.units); ++i) {
    const ColonizeUnit* u = &f.units.units[i];
    /* the bought recruit, already aboard the departing hull */
    if (u->active && u->nation_id == nation &&
        units_type(&f.units, u->type_index)->domain == COLONIZE_UNIT_DOMAIN_LAND) {
      if (u->profession == want) {
        fur++;
      } else if (u->profession == COLONIZE_PROF_STATESMAN) {
        other++; /* the dearest expert: never the pick while a cheaper slot is there */
      }
    }
  }
  fixture_free(&f);
  /* #1947: up to 4 Dragoons a turn, so only the first pick is pinned down */
  if (fur < 1 || other != 0) {
    fprintf(stderr, "recruits: wanted job %d: %d, other %d\n", want, fur, other);
    return fail("Dragoon buy took the wrong pool slot");
  }
  return 0;
}

static int improved_dragoon_buy_takes_cheapest_expert(void) {
  if (dragoon_buy_case(COLONIZE_PROF_STATESMAN, COLONIZE_PROF_FUR_TRADER, COLONIZE_PROF_FARMER,
                       COLONIZE_PROF_FUR_TRADER) != 0) {
    return 1;
  }
  if (dragoon_buy_case(UNITS_JOB_SCOUT, COLONIZE_PROF_CRIMINAL, COLONIZE_PROF_FARMER,
                       COLONIZE_PROF_CRIMINAL) != 0) {
    return 1;
  }
  return dragoon_buy_case(COLONIZE_PROF_FUR_TRADER, COLONIZE_PROF_FARMER, UNITS_JOB_SCOUT,
                          UNITS_JOB_SCOUT);
}

static int dock_units_with(const Fixture* f, int nation, int prof) {
  int n = 0;
  for (int i = 0; i < COLONIZE_UNITS_MAX; ++i) {
    const ColonizeUnit* u = &f->units.units[i];
    n += u->active && u->nation_id == nation && u->profession == prof &&
         !units_is_sea((ColonizeUnitPool*)&f->units, u->id);
  }
  return n;
}

/* #1944/#1945/#1946: an improved nation about to train an expert recruits
 * him from the pool when a slot holds him for less; otherwise, when two
 * recruits bought in turn plus an eighth cost less (Discoverer, no crosses:
 * 140 then 160, x 9/8 = 337), it recruits twice in place of that training,
 * the slot of most use first, and again at the next training (180, 200);
 * each buy counts toward the price (Viceroy after 10 recruits: 120, 126). */
static int improved_recruit_instead_of_dear_expert(void) {
  const int nation = 1;
  Fixture f;
  if (fixture_init(&f, nation, 5, 100) != 0) {
    return 1;
  }
  f.col1.player[nation].control = 1;
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  ColonizeCol1Nation* nat = &f.col1.nation[nation];
  int rc = 0;
  if (ai_euro_improved_recruit_instead(&f.ctx, nation, COLONIZE_PROF_FARMER, 300, 0) != -1) {
    rc = fail("a 300 expert lost to 140 + 160 recruits");
  }
  uint32_t gold = nat->gold;
  if (rc == 0 && (ai_euro_improved_recruit_instead(&f.ctx, nation, COLONIZE_PROF_FARMER, 1100, 0) != 2 ||
                  nat->gold != gold - 300 || europe_land_unit_count(&f, nation) != 2 ||
                  nat->recruit_count != 2)) {
    fprintf(stderr, "gold %u -> %u, dock %d, count %d\n", (unsigned)gold, (unsigned)nat->gold,
            europe_land_unit_count(&f, nation), nat->recruit_count);
    rc = fail("a 1100 expert did not give way to two recruits at 140 and 160");
  }
  gold = nat->gold;
  if (rc == 0 && (ai_euro_improved_recruit_instead(&f.ctx, nation, COLONIZE_PROF_FARMER, 1100, 0) != 2 ||
                  nat->gold != gold - 380)) {
    rc = fail("the next training was not replaced by two more recruits at 180 and 200");
  }
  nat->gold = 1000;
  nat->recruit[1] = COLONIZE_PROF_FARMER;
  const int farmers = dock_units_with(&f, nation, COLONIZE_PROF_FARMER);
  gold = nat->gold;
  if (rc == 0 && (ai_euro_improved_recruit_instead(&f.ctx, nation, COLONIZE_PROF_FARMER, 1100, 0) != 1 ||
                  nat->gold != gold - 220 || dock_units_with(&f, nation, COLONIZE_PROF_FARMER) != farmers + 1)) {
    rc = fail("the wanted Farmer in the pool was not recruited for 220");
  }
  if (rc == 0 && ai_euro_improved_recruit_instead(&f.ctx, nation, COLONIZE_PROF_FARMER, 2000, (long)nat->gold) != 0) {
    rc = fail("recruited past the purse keep");
  }
  nat->recruit[0] = COLONIZE_PROF_CRIMINAL;
  nat->recruit[1] = COLONIZE_PROF_INDENTURED;
  nat->recruit[2] = COLONIZE_PROF_FUR_TRADER;
  nat->gold = 1000;
  const int furs = dock_units_with(&f, nation, COLONIZE_PROF_FUR_TRADER);
  const int crims = dock_units_with(&f, nation, COLONIZE_PROF_CRIMINAL);
  if (rc == 0 && (ai_euro_improved_recruit_instead(&f.ctx, nation, COLONIZE_PROF_STATESMAN, 1900, 0) != 2 ||
                  dock_units_with(&f, nation, COLONIZE_PROF_FUR_TRADER) < furs + 1 ||
                  dock_units_with(&f, nation, COLONIZE_PROF_CRIMINAL) != crims)) {
    rc = fail("the pair did not take the Fur Trader first, or took the Criminal");
  }
  f.col1.head.difficulty = 4;
  nat->recruit_count = 10;
  nat->gold = 1000;
  for (int j = 0; j < 3; ++j) {
    nat->recruit[j] = UNITS_JOB_NONE; /* no Farmer left in the pool to take outright */
  }
  gold = nat->gold;
  if (rc == 0 && (ai_euro_improved_recruit_instead(&f.ctx, nation, COLONIZE_PROF_FARMER, 1100, 0) != 2 ||
                  nat->gold != gold - 246)) {
    rc = fail("Viceroy recruits 11 and 12 not priced 120 and 126");
  }
  mods_campaign_set(0);
  fixture_free(&f);
  return rc;
}


static const TestCase k_cases[] = {
    {"wanting_count_restarts_each_ai_turn", wanting_count_restarts_each_ai_turn},
    {"departing_ship_buys_wanted_cargo", departing_ship_buys_wanted_cargo},
    {"departing_improved_ship_skips_new_world_cargo", departing_improved_ship_skips_new_world_cargo},
    {"departing_improved_ship_buys_defender_muskets", departing_improved_ship_buys_defender_muskets},
    {"afloat_cargo_cancels_colony_demand", afloat_cargo_cancels_colony_demand},
    {"improved_pool_rolls_real_difficulty", improved_pool_rolls_real_difficulty},
    {"improved_dragoon_buy_takes_cheapest_expert", improved_dragoon_buy_takes_cheapest_expert},
    {"improved_recruit_instead_of_dear_expert", improved_recruit_instead_of_dear_expert},
    {"sold_amount_seeds_departure_gold_gate", sold_amount_seeds_departure_gold_gate},
    {"stale_scratch_carries_across_hulls", stale_scratch_carries_across_hulls},
    {"dock_boarding_takes_latest_arrivals_in_arrival_order",
     dock_boarding_takes_latest_arrivals_in_arrival_order},
    {"europe_dock_queue_raises_cargo_bar", europe_dock_queue_raises_cargo_bar},
    {"recruit_swap_follows_colonies_wanting_colonists", recruit_swap_follows_colonies_wanting_colonists},
    {"recruit_swap_spawns_sentry_and_refills_pool", recruit_swap_spawns_sentry_and_refills_pool},
    {"pioneer_training_skipped_past_turn_99", pioneer_training_skipped_past_turn_99},
    {"pioneer_roll_miss_skips_missionary_arm", pioneer_roll_miss_skips_missionary_arm},
    {"pioneer_training_tools", pioneer_training_tools},
    {"artillery_price_escalates", artillery_price_escalates},
    {"late_discount_wraps_int16", late_discount_wraps_int16},
    {"dock_walk_is_newest_first", dock_walk_is_newest_first},
    {"missionary_bless_roll_matches_dos_one_in_four", missionary_bless_roll_matches_dos_one_in_four},
    {"dos_type_table_is_names_txt_unit_order", dos_type_table_is_names_txt_unit_order},
    {"hull_budget_space_uses_translated_type", hull_budget_space_uses_translated_type},
    {"needs_colonists_latch_matches_5952", needs_colonists_latch_matches_5952},
    {"tb21_tb25_fixed", tb21_tb25_fixed},
    {"dock_sale_ignores_boycott", dock_sale_ignores_boycott},
    {"pioneer_recruit_rebate_uses_sell_price", pioneer_recruit_rebate_uses_sell_price},
};

TEST_MAIN(k_cases)
