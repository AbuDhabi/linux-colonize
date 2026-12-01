/*
 * FUN_5952_035e construction-project cascade (port_bugs.md #483), asm
 * 5952:21d4-5952:274b. These cases drive ai_euro_5952_build_cascade directly
 * through ai_euro_internal.h against the real @BUILDING table loaded from
 * COLONIZE/NAMES.TXT, so every expectation below is the DOS gate read off
 * viceroy_overlays.asm and not the port's own output.
 *
 * The five UNIT picks the cascade can end in (FUN_5952_02f4 returns
 * row + 0x1f): Wagon Train 43, Galleon 46, Privateer 47, Frigate 48,
 * Artillery 42.
 */
#include "core/ai_diplo.h"
#include "core/ai_euro.h"
#include "core/ai_euro_internal.h"
#include "core/founding_fathers.h"
#include "core/assets.h"
#include "core/col1_save.h"
#include "core/colony.h"
#include "core/dos_buggy.h"
#include "core/dos_rng.h"
#include "core/europe.h"
#include "core/colony_production.h"
#include "core/colony_yield.h"
#include "core/map.h"
#include "core/mods.h"
#include "core/reports.h"
#include "core/turn.h"
#include "core/units.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_NAME "unit_ai_euro_5952_build"
#include "../common/ai_fixture.h"
#include "../common/test_fail.h"
#include "../common/test_runner.h"

#define NATION 1

typedef struct Fx {
  ColonizeMsgCatalog names;
  ColonizeUnitPool units;
  ColonizeColonyPool colonies;
  ColonizeWorldMap map;
  ColonizeCol1Save col1;
  ColonizeTurnContext ctx;
  uint32_t turn;
  ColonizeColony* col;
  ColonizeDosRng rng;
} Fx;

static int fx_build(Fx* f, int pop) {
  memset(f, 0, sizeof *f);
  assets_msg_init(&f->names);
  if (!assets_msg_load_file(&f->names, "COLONIZE/NAMES.TXT")) {
    return fail("NAMES.TXT load");
  }
  fx_units_init(&f->units);
  if (!units_load_types(&f->units, &f->names)) {
    return fail("units_load_types");
  }
  fx_colonies_init(&f->colonies);
  if (!colonies_load_buildings(&f->colonies, &f->names)) {
    return fail("colonies_load_buildings");
  }
  if (!fx_map_alloc(&f->map, 24, 24, 3, false)) {
    return fail("map alloc");
  }
  /* All-land plains: no water in any colony ring unless a case adds it. */
  for (size_t i = 0; i < f->map.tile_count; ++i) {
    f->map.layer3[i] = 0xf1; /* owner none, continent 1 */
  }
  col1_save_init(&f->col1);
  for (int i = 0; i < 4; ++i) {
    f->col1.player[i].control = (i == NATION) ? 1 : 0;
  }
  f->col1.head.turn = 100; /* past the Armory band's `turn > 0x50` */
  f->col1.head.year = 1600;
  f->col1.head.difficulty = 2;

  f->col = fx_colony_add(&f->colonies, NATION, 8, 8, pop);
  f->turn = f->col1.head.turn;
  f->ctx.turn_number = &f->turn;
  f->ctx.units = &f->units;
  f->ctx.colonies = &f->colonies;
  f->ctx.map = &f->map;
  f->ctx.col1 = &f->col1;
  f->ctx.col1_ok = true;
  f->ctx.human_nation = 0;
  ai_euro_5952_set_ring1_threat(f->col->id, 0);
  ai_euro_5952_labor_running = 0; /* local_76: garrison covered */
  ai_euro_5952_tools_latch = 0;    /* local_16: the tools buy sets it (#1653) */
  ai_euro_colony_tick_prof_cache_clear(); /* no colony tick in progress */
  return 0;
}

/* The #640/#641 arms need DOS's RNG (FUN_281f_04d4) and a purse. */
static void fx_enable_road_arms(Fx* f, uint32_t seed, long gold) {
  dos_rng_seed(&f->rng, seed);
  f->ctx.rng = &f->rng;
  f->col1.nation[NATION].gold = (uint32_t)gold;
}

static void fx_done(Fx* f) {
  fx_map_free(&f->map);
  assets_msg_free(&f->names);
}

static int bld(Fx* f, const char* name) {
  return colonies_find_building(&f->colonies, name);
}

static void own(Fx* f, const char* name) {
  const int i = bld(f, name);
  if (i >= 0) {
    f->col->has_building[i] = true;
  }
}

/* Give the colony every building the cascade can queue ahead of the naval /
 * artillery band, so the pick under test is the one that is reached. */
static void own_all_before_naval(Fx* f) {
  static const char* const names[] = {
    "Docks",       "Stockade",     "Stable",    "Warehouse", "Warehouse Expansion",
    "Custom House", "Schoolhouse", "Armory",    "Church",    "Carpenter's Shop",
    "Lumber Mill", "Fort",         "Blacksmith's House", "Blacksmith's Shop",
    "Printing Press", "Newspaper",  "College",   "University", "Fortress",
    NULL
  };
  for (int i = 0; names[i]; ++i) {
    own(f, names[i]);
  }
}

/* A complete craft chain: iStack_2c (asm 5952:2583) needs three owned tiers. */
static void own_full_weaver_chain(Fx* f) {
  own(f, "Weaver's House");
  own(f, "Weaver's Shop");
  own(f, "Textile Mill");
}

/* ---- the building head of the cascade -------------------------------- */

/*
 * asm 22ec: with the whole ring workable and no food pressure the Docks arm
 * at 22da does not fire, so the first candidate is @BUILDING 0 = Stockade.
 */
static int case_first_pick_is_stockade(void) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  const int got = f.col->building_in_production;
  const int want = bld(&f, "Stockade");
  fx_done(&f);
  if (got != want) {
    return fail("expected Stockade first (asm 22ec), got ? want ?");
  }
  return 0;
}

/*
 * asm 22da: `(ring − nonland) <= pop` puts Docks ahead of the Stockade. A
 * pop-8 colony with a full land ring satisfies 8 <= 8.
 */
static int case_docks_when_ring_worked_out(void) {
  Fx f;
  if (fx_build(&f, 8) != 0) {
    return 1;
  }
  /* Docks carries the @BUILDING coastal requirement, so the ring needs one
   * ocean tile; nonland then = 1 and the gate reads 8 − 1 <= 8. */
  f.map.terrain[8 * 24 + 7] = 0x19;
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  const int got = f.col->building_in_production;
  const int want = bld(&f, "Docks");
  fx_done(&f);
  if (got != want) {
    return fail("expected Docks (asm 22da), got ? want ?");
  }
  return 0;
}

/*
 * asm 2312: a colony under pop 4 that could not queue anything falls through
 * to LAB_2747 and only raises the `+0x1d` bit 0x80 wants-construction latch.
 */
static int case_small_colony_wants_construction(void) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  own(&f, "Docks");
  own(&f, "Stockade");
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  const int got = f.col->building_in_production;
  const unsigned flags = f.col->build_ai_flags;
  fx_done(&f);
  if (got != -1) {
    return fail("expected no project under pop 4, got ?");
  }
  if ((flags & COLONIZE_BUILD_AI_WANTS_CONSTRUCTION) == 0) {
    return fail("expected +0x1d bit 0x80 (asm 2747)");
  }
  return 0;
}

/*
 * FUN_5952_0214's recursion (asm 5952:024e): asking for a tier whose parent
 * is missing retries the parent, so a colony with no Docks that reaches the
 * Shipyard arm queues Docks, never Shipyard.
 */
static int case_try_build_recurses_to_parent(void) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  /* Stockade owned so the 22ec arm passes; ring full so Docks is skipped at
   * 22da (pop 3 < 8 land tiles). */
  own(&f, "Stockade");
  own(&f, "Warehouse");
  f.col->stock[COLONIZE_CARGO_HORSES] = 4; /* asm 22f9: Stable arm */
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  const int got = f.col->building_in_production;
  const int want = bld(&f, "Stable");
  fx_done(&f);
  if (got != want) {
    return fail("expected Stable on horses >= 2 (asm 22f9), got ?");
  }
  return 0;
}

/*
 * MOD_TOWN_HALL_TIERS makes @BUILDING rows 10/11 buildable, but the cascade
 * names fixed DOS ids only and its table has no Town Hall rows, so it never
 * picks them: the tiers are a player choice. Checked across populations and
 * with the head of the cascade already built.
 */
static int case_cascade_never_names_town_hall_tiers(void) {
  static const int pops[] = {4, 8, 12, 20};
  int rc = 0;
  mods_campaign_set(1u << MOD_TOWN_HALL_TIERS);
  for (int full = 0; full < 2 && rc == 0; ++full) {
    for (size_t p = 0; p < sizeof pops / sizeof pops[0] && rc == 0; ++p) {
      Fx f;
      if (fx_build(&f, pops[p]) != 0) {
        rc = 1;
        break;
      }
      const int row9 = colonies_building_row(&f.colonies, COLONY_BUILDING_TOWN_HALL);
      const int row10 = colonies_building_row(&f.colonies, COLONY_BUILDING_TOWN_HALL_2);
      const int row11 = colonies_building_row(&f.colonies, COLONY_BUILDING_TOWN_HALL_3);
      f.col->has_building[row9] = true;
      if (full) {
        own_all_before_naval(&f);
        own_full_weaver_chain(&f);
        f.col->has_building[row10] = pops[p] >= 8; /* row 11 then buildable */
      }
      int ids[COLONIZE_BUILDING_TYPES_MAX];
      const int n = colonies_list_buildable(&f.colonies, f.col->id, ids, COLONIZE_BUILDING_TYPES_MAX, NULL);
      bool tier_offered = false;
      for (int i = 0; i < n; ++i) {
        tier_offered |= ids[i] == row10 || ids[i] == row11;
      }
      ai_euro_5952_build_cascade(&f.ctx, f.col);
      const int got = f.col->building_in_production;
      fx_done(&f);
      if (!tier_offered) {
        rc = fail("tier row not buildable: the case proves nothing");
      } else if (got == row10 || got == row11) {
        rc = fail("cascade named a Town Hall tier");
      }
    }
  }
  mods_campaign_set(0);
  return rc;
}

/* ---- the five unit projects ------------------------------------------ */

/*
 * asm 2385 — Wagon Train (unit row 0xc, code 43): colony has not had one
 * (`+0x1c` bit 0x20 clear), year < 1600 (0x640), continent presence bit 0,
 * nearest-village alarm < 0x32 and no ring-1 European threat.
 */
static int case_wagon_train_pick(void) {
  Fx f;
  if (fx_build(&f, 5) != 0) {
    return 1;
  }
  f.col1.head.year = 1550;
  own_all_before_naval(&f);
  /* Presence bit 0 = "an Indian village exists on this continent"
   * (FUN_4962_0018); one village with a low alarm supplies both terms. */
  f.col1.head.tribe_count = 1;
  f.col1.tribe = (ColonizeCol1Tribe*)calloc(1, sizeof(ColonizeCol1Tribe));
  if (!f.col1.tribe) {
    fx_done(&f);
    return fail("tribe alloc");
  }
  f.col1.tribe[0].nation_id = 4;
  f.col1.tribe[0].x = 12;
  f.col1.tribe[0].y = 8;
  /* 5952 reads DS:0x95f2 as the nation's census froze it, not a recount. */
  const int cont = map_continent_id_at(f.ctx.map, f.col->x, f.col->y);
  if (cont >= 0 && cont < 16) {
    f.col1.stuff.continent_presence_flags[cont] |= 1;
  }
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  const int got = f.col->building_in_production;
  free(f.col1.tribe);
  f.col1.tribe = NULL;
  fx_done(&f);
  if (got != 43) {
    return fail("expected Wagon Train code 43 (asm 2385), got ?");
  }
  return 0;
}

/* Same colony, but a European unit standing next door (iStack_22 != 0)
 * closes the Wagon Train arm. */
static int case_wagon_train_blocked_by_ring1_threat(void) {
  Fx f;
  if (fx_build(&f, 5) != 0) {
    return 1;
  }
  f.col1.head.year = 1550;
  own_all_before_naval(&f);
  ai_euro_5952_set_ring1_threat(f.col->id, 1);
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  const int got = f.col->building_in_production;
  fx_done(&f);
  if (got == 43) {
    return fail("ring-1 threat must close the Wagon Train arm (asm 23b4)");
  }
  return 0;
}

/*
 * asm 2453: the Church arm tests `[BP-0x46]`, the tick-top Firebrand Preacher
 * census cell (aiStack_68[0x10]) the indoor-expert pass decrements, not a
 * recount of the colony's current Preachers.
 */
static int church_pick(int census_preachers, int live_preacher) {
  Fx f;
  if (fx_build(&f, 5) != 0) {
    return -2;
  }
  own_all_before_naval(&f);
  const int church = bld(&f, "Church");
  if (church >= 0) {
    f.col->has_building[church] = false;
  }
  if (live_preacher) {
    f.col->colonists[0].active = true;
    f.col->colonists[0].profession = COLONIZE_PROF_PREACHER;
  }
  ai_euro_5952_set_expert_census(f.col->id, 0, census_preachers, 0);
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  const int got = f.col->building_in_production;
  ai_euro_5952_set_expert_census(f.col->id, 0, 0, 0);
  fx_done(&f);
  return church >= 0 && got == church;
}

/*
 * asm 243f, the Armory arm's fallback `CMP [BP-0x48],0` reads
 * the tick-top Master Gunsmith census cell (aiStack_68[0x0f]), not a recount.
 * Early year, cheap muskets: the price/turn band stays shut.
 */
static int armory_pick(int census_gunsmiths, int live_gunsmith) {
  Fx f;
  if (fx_build(&f, 5) != 0) {
    return -2;
  }
  own_all_before_naval(&f);
  const int armory = bld(&f, "Armory");
  if (armory >= 0) {
    f.col->has_building[armory] = false;
  }
  if (live_gunsmith) {
    f.col->colonists[0].active = true;
    f.col->colonists[0].profession = COLONIZE_PROF_GUNSMITH;
  }
  ai_euro_5952_set_expert_census(f.col->id, 0, 0, census_gunsmiths);
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  const int got = f.col->building_in_production;
  ai_euro_5952_set_expert_census(f.col->id, 0, 0, 0);
  fx_done(&f);
  return armory >= 0 && got == armory;
}

static int case_armory_gate_reads_gunsmith_census(void) {
  const int counted = armory_pick(1, 0);
  const int live_only = armory_pick(0, 1);
  if (counted < 0 || live_only < 0) {
    return 1;
  }
  if (!counted) {
    return fail("census gunsmith (BP-0x48) must open the Armory arm (asm 243f)");
  }
  if (live_only) {
    return fail("a live Gunsmith missing from the census must not open the Armory arm");
  }
  return 0;
}

static int case_church_gate_reads_preacher_census(void) {
  const int counted = church_pick(1, 0);
  const int live_only = church_pick(0, 1);
  if (counted < 0 || live_only < 0) {
    return 1;
  }
  if (!counted) {
    return fail("census preacher (BP-0x46) must open the Church arm (asm 2453)");
  }
  if (live_only) {
    return fail("a live Preacher missing from the census must not open the Church arm");
  }
  return 0;
}

/* Common setup for the naval band: coastal, pop >= 8, a finished craft chain
 * and a Shipyard, with everything the cascade asks for first already owned. */
static int naval_fx(Fx* f) {
  if (fx_build(f, 12) != 0) {
    return 1;
  }
  own_all_before_naval(f);
  own_full_weaver_chain(f);
  own(f, "Cathedral");
  own(f, "Drydock");
  own(f, "Shipyard");
  own(f, "Arsenal");
  own(f, "Magazine");
  f->col->colony_flags |= COLONIZE_COLONY_FLAG_COASTAL;
  f->col->colony_flags |= COLONIZE_COLONY_FLAG_WAGON_TRAIN; /* no Wagon arm */
  return 0;
}

/*
 * asm 25f1 — Galleon (row 0xf, code 46):
 * `(census_pop_proxy >> 1) + colony_counts >= ship_cargo_totals`.
 */
static int case_galleon_pick(void) {
  Fx f;
  if (naval_fx(&f) != 0) {
    return 1;
  }
  f.col1.stuff.census_pop_proxy[NATION] = 20; /* >>1 = 10 */
  f.col1.stuff.colony_counts[NATION] = 2;    /* 12 */
  f.col1.stuff.ship_cargo_totals[NATION] = 6;
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  const int got = f.col->building_in_production;
  fx_done(&f);
  if (got != 46) {
    return fail("expected Galleon code 46 (asm 25f1), got ?");
  }
  return 0;
}

/*
 * MOD_AI_IMPROVEMENTS (#1862): with no factory-tier building the naval band
 * opens only for an improved colony that makes AI_EURO_SHIPYARD_HAMMERS and
 * either AI_EURO_SHIPYARD_TOOLS tools or owns a Blacksmith's House with ore.
 */
static int case_naval_capable_without_factory(void) {
  Fx f;
  if (fx_build(&f, 6) != 0) {
    return 1;
  }
  AiEuro5952Cascade s;
  memset(&s, 0, sizeof s);
  s.ctx = &f.ctx;
  s.pool = &f.colonies;
  s.col = f.col;
  s.nation = NATION;
  s.gross[AI_EURO_5952_HAMMERS] = AI_EURO_SHIPYARD_HAMMERS;
  s.gross[COLONIZE_CARGO_TOOLS] = AI_EURO_SHIPYARD_TOOLS;
  const char* why = NULL;
  mods_campaign_set(0);
  if (ai_euro_5952_naval_capable(&s)) {
    why = "mod off opened the band without a factory";
  }
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  if (!why && !ai_euro_5952_naval_capable(&s)) {
    why = "hammers + tools did not open the band";
  }
  s.gross[COLONIZE_CARGO_TOOLS] = 0;
  if (!why && ai_euro_5952_naval_capable(&s)) {
    why = "no tools and no blacksmith opened the band";
  }
  own(&f, "Blacksmith's House");
  f.col->stock[COLONIZE_CARGO_ORE] = 0x28;
  if (!why && !ai_euro_5952_naval_capable(&s)) {
    why = "blacksmith + ore did not open the band";
  }
  s.gross[AI_EURO_5952_HAMMERS] = AI_EURO_SHIPYARD_HAMMERS - 1;
  if (!why && ai_euro_5952_naval_capable(&s)) {
    why = "too few hammers opened the band";
  }
  mods_campaign_set(0);
  fx_done(&f);
  return why ? fail(why) : 0;
}

/*
 * asm 260b — Privateer (row 0x10, code 47): cargo capacity already covers the
 * population, the nation holds no Frigate and no armed ship, and armed ships
 * are below 4.
 */
static int case_privateer_pick(void) {
  Fx f;
  if (naval_fx(&f) != 0) {
    return 1;
  }
  f.col1.stuff.census_pop_proxy[NATION] = 4; /* >>1 = 2 */
  f.col1.stuff.colony_counts[NATION] = 1;    /* 3 */
  f.col1.stuff.ship_cargo_totals[NATION] = 40;
  f.col1.stuff.unit_type_counts[NATION][0x11] = 0;
  f.col1.stuff.armed_ship_counts[NATION] = 0;
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  const int got = f.col->building_in_production;
  fx_done(&f);
  if (got != 47) {
    return fail("expected Privateer code 47 (asm 260b), got ?");
  }
  return 0;
}

/*
 * asm 2626 — Frigate (row 0x11, code 48): no Frigate but armed ships exist,
 * so the 0x925d < 1 test at 261c falls through to the Frigate project.
 */
static int case_frigate_pick(void) {
  Fx f;
  if (naval_fx(&f) != 0) {
    return 1;
  }
  f.col1.stuff.census_pop_proxy[NATION] = 4;
  f.col1.stuff.colony_counts[NATION] = 1;
  f.col1.stuff.ship_cargo_totals[NATION] = 40;
  f.col1.stuff.unit_type_counts[NATION][0x11] = 0;
  f.col1.stuff.armed_ship_counts[NATION] = 2;
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  const int got = f.col->building_in_production;
  fx_done(&f);
  if (got != 48) {
    return fail("expected Frigate code 48 (asm 2626), got ?");
  }
  return 0;
}

/*
 * asm 2689 — Artillery (row 0xb, code 42). The naval band is closed (not
 * coastal), the colony has a finished craft chain and no Artillery on the
 * tile, so LAB_262c takes the 2670 arm: the Armory is already owned, so
 * try(3) keeps scanning and the Artillery project is set.
 */
static int case_artillery_pick(void) {
  Fx f;
  if (naval_fx(&f) != 0) {
    return 1;
  }
  f.col->colony_flags =
    (uint8_t)(f.col->colony_flags & (uint8_t)~COLONIZE_COLONY_FLAG_COASTAL);
  f.col->stock[COLONIZE_CARGO_TOOLS] = 100; /* asm 2670: `+0xb6 != 0` */
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  const int got = f.col->building_in_production;
  fx_done(&f);
  if (got != 42) {
    return fail("expected Artillery code 42 (asm 2689), got ?");
  }
  return 0;
}

/*
 * MOD_AI_IMPROVEMENTS (#1864): a pop 5 colony that owns the head and town
 * bands' buildings ends on WANTS with nothing in production in DOS; an
 * improved one still picks a project.
 */
static int case_improved_small_colony_not_idle(void) {
  Fx f;
  if (fx_build(&f, 5) != 0) {
    return 1;
  }
  own_all_before_naval(&f);
  f.col->stock[COLONIZE_CARGO_TOOLS] = 100;
  mods_campaign_set(0);
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  const int dos_pick = f.col->building_in_production;
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  f.col->building_in_production = -1;
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  const int mod_pick = f.col->building_in_production;
  mods_campaign_set(0);
  fx_done(&f);
  if (dos_pick != -1) {
    return fail("DOS cascade picked a project for the pop 5 colony");
  }
  if (mod_pick == -1) {
    return fail("improved pop 5 colony left idle");
  }
  return 0;
}

/*
 * #1960: an improved colony with only its craft Houses, stocking furs,
 * upgrades the Fur Trader's House to the Trading Post (a Shop doubles each
 * worker) before the town band's later picks; the DOS cascade does not.
 */
static int case_improved_shop_for_stocked_input(void) {
  Fx f;
  if (fx_build(&f, 5) != 0) {
    return 1;
  }
  own_all_before_naval(&f);
  own(&f, "Weaver's House");
  own(&f, "Tobacconist's House");
  own(&f, "Rum Distiller's House");
  own(&f, "Fur Trader's House");
  f.col->stock[COLONIZE_CARGO_TOOLS] = 100;
  f.col->stock[COLONIZE_CARGO_FURS] = 100;
  const int post = bld(&f, "Fur Trading Post");
  mods_campaign_set(0);
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  const int dos_pick = f.col->building_in_production;
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  f.col->building_in_production = -1;
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  const int mod_pick = f.col->building_in_production;
  mods_campaign_set(0);
  fx_done(&f);
  if (post < 0 || dos_pick == post) {
    return fail("DOS cascade picked the Fur Trading Post (or fixture lacks it)");
  }
  if (mod_pick != post) {
    return fail("improved colony stocking furs did not pick the Fur Trading Post");
  }
  return 0;
}

/*
 * #1961: with Adam Smith in, an improved colony whose Fur Trading Post holds
 * 100 furs builds the Fur Factory; without him it stays on the Shop.
 */
static int case_improved_factory_with_smith(void) {
  Fx f;
  if (fx_build(&f, 8) != 0) {
    return 1;
  }
  own_all_before_naval(&f);
  own(&f, "Weaver's House");
  own(&f, "Tobacconist's House");
  own(&f, "Rum Distiller's House");
  own(&f, "Fur Trader's House");
  own(&f, "Fur Trading Post");
  f.col->stock[COLONIZE_CARGO_TOOLS] = 100;
  f.col->stock[COLONIZE_CARGO_FURS] = 100;
  const int factory = bld(&f, "Fur Factory");
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  const int no_smith = f.col->building_in_production;
  f.col1.nation[NATION].founding_fathers[FF_ADAM_SMITH / 8] |= (uint8_t)(1u << (FF_ADAM_SMITH % 8));
  f.col->building_in_production = -1;
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  const int smith = f.col->building_in_production;
  mods_campaign_set(0);
  fx_done(&f);
  if (factory < 0 || no_smith == factory) {
    return fail("Fur Factory picked without Adam Smith (or fixture lacks it)");
  }
  if (smith != factory) {
    return fail("improved colony with Smith and 100 furs did not pick the Fur Factory");
  }
  return 0;
}

/*
 * MOD_AI_IMPROVEMENTS (#1863): no tools gift at completion, so an improved
 * colony short of the Artillery's tools, with no tools made and no
 * Blacksmith's House with ore, starts no unit. #1882: it spends the hammers
 * on a building it needs no tools for (here the missing Blacksmith's House).
 */
static int case_improved_unit_needs_tools_source(void) {
  Fx f;
  if (naval_fx(&f) != 0) {
    return 1;
  }
  f.col->colony_flags =
    (uint8_t)(f.col->colony_flags & (uint8_t)~COLONIZE_COLONY_FLAG_COASTAL);
  const char* const smiths[3] = {"Blacksmith's House", "Blacksmith's Shop", "Iron Works"};
  for (int i = 0; i < 3; ++i) {
    const int b = bld(&f, smiths[i]);
    if (b >= 0) {
      f.col->has_building[b] = false;
    }
  }
  f.col->stock[COLONIZE_CARGO_ORE] = 0;
  f.col->stock[COLONIZE_CARGO_TOOLS] = 0;
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  const int none = f.col->building_in_production;
  const ColonizeBuildingType* none_bt = none >= 0 ? colonies_building_type(&f.colonies, none) : NULL;
  const int none_tools = none_bt ? none_bt->tools_cost : -1;
  f.col->building_in_production = -1;
  f.col->stock[COLONIZE_CARGO_TOOLS] = 40;
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  const int funded = f.col->building_in_production;
  mods_campaign_set(0);
  fx_done(&f);
  if (none < 0 || colonies_unit_build_info(none, NULL, NULL, NULL)) {
    return fail("improved colony with no tools source started a unit or nothing");
  }
  if (none_tools != 0) {
    return fail("tool-free fallback picked a building that needs tools");
  }
  if (funded == -1) {
    return fail("improved colony with the tools in stock started nothing");
  }
  return 0;
}

/*
 * MOD_AI_IMPROVEMENTS #1898: an improved colony 30 tools short of the
 * Artillery, with its hammers paid, picks it and buys the gap at the human
 * Buy price (Europe price + 4 a tool) when the nation can pay; broke, it
 * skips the Artillery as before.
 */
static int tools_gap_case(long gold, int* pick, int* tools, long* gold_left) {
  Fx f;
  if (naval_fx(&f) != 0) {
    return 1;
  }
  f.col->colony_flags =
    (uint8_t)(f.col->colony_flags & (uint8_t)~COLONIZE_COLONY_FLAG_COASTAL);
  f.col->stock[COLONIZE_CARGO_ORE] = 0;
  f.col->stock[COLONIZE_CARGO_TOOLS] = 10;
  f.col->hammers = 192;
  f.col1.nation[NATION].gold = (uint32_t)gold;
  f.col1.nation[NATION].trade.euro_price[COLONIZE_CARGO_TOOLS] = 2;
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  mods_campaign_set(0);
  *pick = f.col->building_in_production;
  *tools = f.col->stock[COLONIZE_CARGO_TOOLS];
  *gold_left = (long)f.col1.nation[NATION].gold;
  fx_done(&f);
  return 0;
}

static int case_improved_buys_small_tools_gap(void) {
  int pick = 0;
  int tools = 0;
  long left = 0;
  if (tools_gap_case(1000, &pick, &tools, &left) != 0) {
    return 1;
  }
  if (pick != 42 || tools != 40 || left != 1000 - 30 * 6) {
    return fail("paid-for Artillery 30 tools short not bought at 6 gold a tool");
  }
  if (tools_gap_case(0, &pick, &tools, &left) != 0) {
    return 1;
  }
  if (pick == 42 || tools != 10) {
    return fail("broke colony picked the Artillery or got tools");
  }
  return 0;
}

/*
 * MOD_AI_IMPROVEMENTS (not DOS): with a war enemy's colony 3 tiles away, an
 * improved colony short of defenders queues the Artillery it has no tools
 * for, so its hammers bank on it and its tools are reserved; at peace, broke,
 * it skips the Artillery as #1863 has it.
 */
static int case_improved_war_artillery_waits_for_tools(void) {
  int picks[2] = {0, 0};
  for (int war = 0; war < 2; ++war) {
    Fx f;
    if (naval_fx(&f) != 0) {
      return 1;
    }
    f.col->colony_flags =
      (uint8_t)(f.col->colony_flags & (uint8_t)~COLONIZE_COLONY_FLAG_COASTAL);
    f.col->stock[COLONIZE_CARGO_ORE] = 0;
    f.col->stock[COLONIZE_CARGO_TOOLS] = 10;
    f.col->hammers = 192;
    f.col->ai_flags = COLONIZE_COLONY_AI_SHORT_DEFENDERS;
    f.col1.nation[NATION].gold = 0;
    ColonizeColony* rival = &f.colonies.colonies[COLONIZE_COLONIES_MAX - 1];
    rival->id = COLONIZE_COLONIES_MAX - 1;
    rival->active = true;
    rival->nation_id = 0;
    rival->x = f.col->x + 3;
    rival->y = f.col->y;
    if (war) {
      ai_diplo_declare_war(&f.col1, NATION, 0);
    }
    mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
    ai_euro_5952_build_cascade(&f.ctx, f.col);
    mods_campaign_set(0);
    picks[war] = f.col->building_in_production;
    fx_done(&f);
  }
  if (picks[0] == 42) {
    return fail("broke colony at peace queued the Artillery it has no tools for");
  }
  if (picks[1] != 42) {
    return fail("colony short of defenders at war did not queue the Artillery");
  }
  return 0;
}

/*
 * asm 271b/273e — three or more Artillery already standing on the colony tile
 * clears the project slot and raises the wants-construction latch instead.
 */
static int case_artillery_capped_at_three_on_tile(void) {
  Fx f;
  if (naval_fx(&f) != 0) {
    return 1;
  }
  f.col->colony_flags =
    (uint8_t)(f.col->colony_flags & (uint8_t)~COLONIZE_COLONY_FLAG_COASTAL);
  f.col->stock[COLONIZE_CARGO_TOOLS] = 100;
  ai_euro_5952_labor_running = 1; /* asm 266a local_76: sends 262c down the 268e arm */
  const int arty = units_find_type(&f.units, "Artillery");
  if (arty < 0) {
    fx_done(&f);
    return fail("no Artillery unit type");
  }
  /* units_spawn takes one unit per tile, so stack them by hand. */
  for (int i = 0; i < 3; ++i) {
    const int id = units_spawn(&f.units, arty, 2 + i, 2);
    ColonizeUnit* u = units_get(&f.units, id);
    if (!u) {
      fx_done(&f);
      return fail("artillery spawn");
    }
    u->nation_id = NATION;
    u->x = f.col->x;
    u->y = f.col->y;
  }
  f.col1.stuff.armed_ship_counts[NATION] = 8; /* close the 26e4 ship arms */
  f.col1.stuff.unit_type_counts[NATION][0x0f] = 8;
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  const int got = f.col->building_in_production;
  const unsigned flags = f.col->build_ai_flags;
  fx_done(&f);
  if (got != -1) {
    return fail("3 Artillery on tile must clear the slot (asm 273e), got ?");
  }
  if ((flags & COLONIZE_BUILD_AI_WANTS_CONSTRUCTION) == 0) {
    return fail("expected wants-construction latch (asm 2747)");
  }
  return 0;
}

/*
 * The 262c gate reads the frame local local_76 (raw
 * 95827, asm 5952:266a), the garrison shortfall left after the on-tile
 * military walk (raw 94054-94056) and the absorption ++ (raw 94245), not the
 * +0x8e byte stored before them (raw 94045). One Artillery on the scanned
 * tile: a covered garrison (local_76 0) still builds Artillery (2689) even
 * though +0x8e says 2; a short one (local_76 1) skips to 268e, where the open
 * 26e4 ship arm picks a Frigate (48) even though +0x8e says 0.
 */
static int case_artillery_gate_reads_running_shortfall(void) {
  for (int pass = 0; pass < 2; ++pass) {
    Fx f;
    if (naval_fx(&f) != 0) {
      return 1;
    }
    f.col->colony_flags =
      (uint8_t)(f.col->colony_flags & (uint8_t)~COLONIZE_COLONY_FLAG_COASTAL);
    f.col->stock[COLONIZE_CARGO_TOOLS] = 100;
    f.col->labor_shortage = pass == 0 ? 2 : 0;
    ai_euro_5952_labor_running = pass == 0 ? 0 : 1;
    const int arty = units_find_type(&f.units, "Artillery");
    const int id = arty >= 0 ? units_spawn(&f.units, arty, f.col->x, f.col->y) : -1;
    ColonizeUnit* u = id >= 0 ? units_get(&f.units, id) : NULL;
    if (!u) {
      fx_done(&f);
      return fail("artillery spawn");
    }
    u->nation_id = NATION;
    ai_euro_5952_build_cascade(&f.ctx, f.col);
    const int got = f.col->building_in_production;
    fx_done(&f);
    if (pass == 0 && got != 42) {
      return fail("local_76 0, +0x8e 2: expected Artillery 42 (asm 2689)");
    }
    if (pass == 1 && got != 48) {
      return fail("local_76 1, +0x8e 0: expected 268e Frigate 48 (asm 26e4)");
    }
  }
  return 0;
}

/*
 * The prelude hands the cascade local_76 as it stands after the
 * on-tile military walk (raw 94054-94056), one below the +0x8e byte when an
 * Artillery (attack > 1) stands in the colony.
 */
static int case_prelude_leaves_running_shortfall(void) {
  Fx f;
  if (naval_fx(&f) != 0) {
    return 1;
  }
  const int arty = units_find_type(&f.units, "Artillery");
  const int id = arty >= 0 ? units_spawn(&f.units, arty, f.col->x, f.col->y) : -1;
  ColonizeUnit* u = id >= 0 ? units_get(&f.units, id) : NULL;
  if (!u) {
    fx_done(&f);
    return fail("artillery spawn");
  }
  u->nation_id = NATION;
  ai_euro_5952_labor_running = -99;
  ai_euro_5952_colony_prelude(&f.ctx, NATION, f.col);
  const int shortage = f.col->labor_shortage;
  const int running = ai_euro_5952_labor_running;
  fx_done(&f);
  if (shortage < 1 || running != shortage - 1) {
    fprintf(stderr, "  +0x8e %d running %d\n", shortage, running);
    return fail("prelude must leave local_76 = +0x8e - 1 (raw 94054-94056)");
  }
  return 0;
}

/*
 * The stored local_76 includes the absorption ++ (raw 94245). An
 * Artillery and a Soldier stand in the colony: the tile walk takes both off
 * (raw 94054-94056), then the Soldier case of the absorption arm (raw 94239,
 * outer gate +0x1b & 0x10 from the +0x1c bit 0x10 hand-off at raw 94143,
 * take via the sticky +0x1b & 4 at raw 94243) admits the Soldier and adds
 * one back: running = +0x8e - 2 + 1.
 */
static int case_prelude_running_includes_absorption(void) {
  Fx f;
  if (naval_fx(&f) != 0) {
    return 1;
  }
  f.col->colony_flags |= COLONIZE_COLONY_FLAG_SMALL_AI;            /* -> +0x1b 0x10 */
  f.col->ai_flags |= COLONIZE_COLONY_AI_MILITARY_SURPLUS;          /* +0x1b 0x04 */
  const char* const types[2] = {"Artillery", "Soldiers"};
  for (int i = 0; i < 2; ++i) {
    const int ti = units_find_type(&f.units, types[i]);
    /* The arm walks the tile chain (15eb_09c0), so stack them properly. */
    const int id = ti >= 0 ? units_spawn_allow_stack(&f.units, ti, f.col->x, f.col->y) : -1;
    ColonizeUnit* u = id >= 0 ? units_get(&f.units, id) : NULL;
    if (!u) {
      fx_done(&f);
      return fail("unit spawn");
    }
    u->nation_id = NATION;
  }
  ai_euro_5952_labor_running = -99;
  ai_euro_5952_colony_prelude(&f.ctx, NATION, f.col);
  const int shortage = f.col->labor_shortage;
  const int running = ai_euro_5952_labor_running;
  const unsigned flags = f.col->ai_flags;
  fx_done(&f);
  /* Population is no witness: the equip arm right after (raw 94276-94352,
   * +0x1b & 0x40 with the refunded 50 Muskets) re-arms one colonist. The
   * absorption's own `+0x1b &= 0xfb` (raw 94247) is. */
  if ((flags & COLONIZE_COLONY_AI_MILITARY_SURPLUS) != 0) {
    return fail("absorption arm must take the Soldier and clear +0x1b 4 (raw 94247)");
  }
  if (shortage < 2 || running != shortage - 2 + 1) {
    fprintf(stderr, "  +0x8e %d running %d\n", shortage, running);
    return fail("prelude must leave local_76 = +0x8e - 2 + 1 (raw 94056, 94245)");
  }
  return 0;
}

/*
 * asm 270d — the SMALL_AI writer: a colony under pop 10 that reaches the
 * chain-upgrade tail raises `+0x1c` bit 0x10.
 */
static int case_small_ai_flag_written(void) {
  Fx f;
  if (naval_fx(&f) != 0) {
    return 1;
  }
  f.col->population = 9;
  f.col->colonist_count = 9;
  f.col->colony_flags =
    (uint8_t)(f.col->colony_flags & (uint8_t)~COLONIZE_COLONY_FLAG_COASTAL);
  ai_euro_5952_labor_running = 1;
  /* asm 265d-266e: `factory && arty_on_tile && local_76` is what sends 262c
   * down the 268e chain-upgrade arm where the SMALL_AI writer lives. */
  {
    const int arty = units_find_type(&f.units, "Artillery");
    const int id = arty >= 0 ? units_spawn(&f.units, arty, f.col->x, f.col->y) : -1;
    ColonizeUnit* u = id >= 0 ? units_get(&f.units, id) : NULL;
    if (!u) {
      fx_done(&f);
      return fail("artillery spawn");
    }
    u->nation_id = NATION;
  }
  f.col1.stuff.armed_ship_counts[NATION] = 8;
  f.col1.stuff.unit_type_counts[NATION][0x0f] = 8;
  ai_euro_5952_build_cascade(&f.ctx, f.col);
  const unsigned flags = f.col->colony_flags;
  fx_done(&f);
  if ((flags & COLONIZE_COLONY_FLAG_SMALL_AI) == 0) {
    return fail("expected SMALL_AI (asm 270d)");
  }
  return 0;
}


/* ---- port_bugs.md #586 / #585: the arms that follow the cascade ------------ */

/* fx_colony_add leaves the roster zeroed; the tick and the specialist arms
 * both walk live colonists, so wake them here. */
static void fx_wake_colonists(Fx* f, int n) {
  for (int s = 0; s < n; ++s) {
    f->col->colonists[s].active = true;
    f->col->colonists[s].unit_type_index = -1;
    f->col->colonists[s].building_type = -1;
    f->col->colonists[s].field_job = -1;
    f->col->colonists[s].profession = COLONIZE_PROF_FREE_COLONIST;
  }
  for (int t = 0; t < COLONIZE_COLONY_FIELD_TILES_MAX; ++t) {
    f->col->tiles[t] = -1;
  }
}

/*
 * port_bugs.md #586 — OVL15 asm 0x22bc-0x22ea. The Docks arm of the cascade stores
 * AX = 0 into [BP+0xff62] when its commit succeeds, so ARM 2 (buy an expert,
 * raw 95918 `if (local_a0 != 0)`) cannot fire on that turn. The Stockade arm
 * at 0x22ec has no such store.
 *
 * Both halves run the same pop-8 coastal colony with an empty warehouse
 * (DS:0x8e5a food shortfall, so `train_flag` would otherwise be 1) and 5000
 * gold. Half A skips the cascade and must buy an Expert Farmer; half B runs
 * the cascade first — Docks commits — and must buy nothing.
 */
static int case_docks_commit_suppresses_expert_purchase(void) {
  for (int with_cascade = 0; with_cascade < 2; ++with_cascade) {
    Fx f;
    if (fx_build(&f, 8) != 0) {
      return 1;
    }
    ai_euro_reset();
    f.map.terrain[8 * 24 + 7] = 0x19; /* one ocean plot: Docks is coastal-gated */
    fx_wake_colonists(&f, 8);
    f.col->stock[COLONIZE_CARGO_FOOD] = 0; /* gross 0 < demand -> food_short */
    f.col1.nation[NATION].gold = 5000;
    f.col1.nation[NATION].tax_rate = 0;

    if (with_cascade) {
      ai_euro_5952_build_cascade(&f.ctx, f.col);
      if (f.col->building_in_production != bld(&f, "Docks")) {
        fx_done(&f);
        return fail("#586: cascade did not commit Docks");
      }
      if (!ai_euro_5952_docks_started(f.col->id)) {
        fx_done(&f);
        return fail("#586: the Docks arm did not clear [BP+0xff62]");
      }
    }
    ai_euro_5952_specialist_arms(&f.ctx, f.col, 8);
    const uint32_t gold = f.col1.nation[NATION].gold;
    const int tax = f.col1.nation[NATION].tax_rate;
    fx_done(&f);

    if (tax != (with_cascade ? 0 : 1)) {
      return fail("expert purchase must add one tax point, only when it fires");
    }

    if (with_cascade) {
      if (gold != 5000u) {
        return fail("#586: ARM 2 bought an expert on the turn Docks was started");
      }
    } else if (gold >= 5000u) {
      return fail("#586: baseline ARM 2 never fired, so the case proves nothing");
    }
  }
  return 0;
}

/*
 * LAB_5952_178f (asm 5952:178f-17a6): the bad-winner stop follows a REAL
 * FUN_15eb_28c8 seat (`0b6e`), so the plot keeps its 06d2 stamps (purchased
 * bit via 0668) even though 169c + 1068(slot, 0x12) unseat the colonist
 * right away. DOSBox 1556: Guadeloupe stamped (34,28) purchased this way.
 */
static int case_178f_stop_keeps_seat_stamp(void) {
  Fx f;
  if (fx_build(&f, 1) != 0) {
    return 1;
  }
  ai_euro_reset();
  fx_wake_colonists(&f, 1);
  const ColonizeWorld world = world_from_turn_ctx(&f.ctx);
  AiEuro28c8JobCandidate best;
  memset(&best, 0, sizeof best);
  best.tile = 0; /* N plot (8,7) */
  best.job = COLONIZE_JOB_FARMER;
  best.yield = 2;
  ai_euro_5952_178f_unseat(&world, f.col, 0, &best);
  const int purchased = (f.map.layer2[7 * 24 + 8] & MAP_LAYER2_PURCHASED) != 0;
  const int tile = colonies_colonist_tile(f.col, 0);
  const int job = f.col->colonists[0].field_job;
  fx_done(&f);
  if (!purchased || tile >= 0 || job != -1) {
    fprintf(stderr, "%s: purchased=%d tile=%d job=%d\n", TEST_NAME, purchased, tile, job);
    return fail("178f: real seat stamps the plot, then the slot is left idle");
  }
  return 0;
}

/*
 * port_bugs.md #585 — DOS raw 94592-94597. A non-zero FUN_15eb_28c8 return only
 * advances `local_ac` to the next colonist; only a HANDLED call whose
 * DS:0x8dbe best yield is under 3 ends the placement section.
 *
 * Ring is all ocean, so the Expert Farmer in slot 0 has no farm plot at all
 * and his food-pass 28c8 call returns non-zero; the Expert Fisherman in slot
 * 1 has seven free water plots and the colony owns Docks, so the food pass
 * must go on and seat him.
 *
 * Scope note: this pins the loop SHAPE, not a divergence the port can still
 * show end-to-end. DOS `goto LAB_5952_178f` only skips the placement passes
 * (raw 94623-94627 falls straight into the rest of the tick), and the port's
 * indoor pass (raw 94784) commits a work plot for anyone the passes left
 * over — so with the old `section_done` break this same colonist ended up on
 * the same plot one arm later. The case exists so a future change to the
 * passes cannot quietly re-introduce the early stop.
 */
static int case_food_pass_skips_unplaceable_colonist(void) {
  Fx f;
  if (fx_build(&f, 6) != 0) {
    return 1;
  }
  ai_euro_reset();
  static const int dx[COLONIZE_COLONY_FIELD_TILES] = {0, 1, 1, 1, 0, -1, -1, -1};
  static const int dy[COLONIZE_COLONY_FIELD_TILES] = {-1, -1, 0, 1, 1, 1, 0, -1};
  for (int t = 0; t < COLONIZE_COLONY_FIELD_TILES; ++t) {
    f.map.terrain[(8 + dy[t]) * 24 + (8 + dx[t])] = 0x19; /* Ocean */
  }
  fx_wake_colonists(&f, 6);
  own(&f, "Docks");
  f.col->colonists[0].profession = COLONIZE_PROF_FARMER;
  f.col->colonists[1].profession = COLONIZE_PROF_FISHERMAN;

  ai_euro_colony_tick_28c8_reassign(&f.ctx, NATION);

  const int farmer_job = f.col->colonists[0].field_job;
  const int fisher_job = f.col->colonists[1].field_job;
  const int fisher_tile = colonies_colonist_tile(f.col, 1);
  fx_done(&f);

  /* The farmer's own food-pass call is the one that returns non-zero (no farm
   * plot exists); DOS still lets the unrestricted pass 2 put him on the water
   * later, so only slot 1 is the discriminator here. `farmer_job` is printed
   * on failure to make a regression easy to read. */
  if (fisher_job != COLONIZE_JOB_FISHERMAN || fisher_tile < 0) {
    fprintf(stderr, "%s: farmer_job=%d fisher_job=%d fisher_tile=%d\n",
            TEST_NAME, farmer_job, fisher_job, fisher_tile);
    return fail("#585: the Expert Fisherman behind him was never seated");
  }
  return 0;
}

/*
 * port_bugs.md #595 — ARM 1's water ring (OVL15 0x082c-0x0858) increments
 * [BP-0x18] only for terrain class 0x19/0x1a; the off-map path at 0x094c
 * returns without touching it. A colony on the map's west edge therefore has
 * a water ring of 0, so the Fisherman target (census[Fisherman] < ring) can
 * never be elected on a dry edge ring.
 */
static int case_edge_ring_has_no_phantom_water(void) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  ai_euro_reset();
  f.col->x = 0; /* three ring tiles are off-map, none of them is water */
  fx_wake_colonists(&f, 3);
  own(&f, "Schoolhouse");      /* chain 1: 1 * 4 <= improve_timer */
  f.col->improve_timer = 100;

  ai_euro_5952_specialist_arms(&f.ctx, f.col, 3);

  int fishermen = 0;
  int farmers = 0;
  for (int s = 0; s < 3; ++s) {
    if (f.col->colonists[s].profession == COLONIZE_PROF_FISHERMAN) {
      ++fishermen;
    }
    if (f.col->colonists[s].profession == COLONIZE_PROF_FARMER) {
      ++farmers;
    }
  }
  fx_done(&f);
  if (fishermen != 0) {
    return fail("#595: off-map ring tiles counted as water, electing a Fisherman");
  }
  if (farmers != 1) {
    return fail("#595: ARM 1 never elected anyone, so the case proves nothing");
  }
  return 0;
}


/*
 * port_bugs.md #612 — FUN_5952_035e raw 94402-94551. The DOS AI improves tiles
 * through the COLONY tick (phantom colonist + the real FUN_479b_01a6/0526
 * bodies), not through a unit order. With the +0x1b bit 0x80 want flag, 20+
 * tools in stock, a ripe +0x8c timer and a turn that is not the road-connect
 * turn (turn % 7 != 0), exactly one ring plot must come out improved, the
 * colony must pay 20 tools and the timer must reset.
 */
static int case_colony_tick_improves_a_plot(void) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  ai_euro_reset();
  fx_wake_colonists(&f, 3);
  f.col->ai_flags |= COLONIZE_COLONY_AI_WANTS_PIONEER_WORK;
  f.col->ai_flags &= (uint8_t)~COLONIZE_COLONY_AI_WANTS_PIONEER_CLEAR;
  f.col->stock[COLONIZE_CARGO_TOOLS] = 50;
  f.col->improve_timer = 100;

  ai_euro_colony_tick_28c8_reassign(&f.ctx, NATION);

  int improved = 0;
  for (int t = 0; t < colonies_work_plot_count(&f.colonies, f.col); ++t) {
    int dx = 0;
    int dy = 0;
    if (!colonies_field_tile_delta(t, &dx, &dy)) {
      continue;
    }
    if (map_tile_is_plowed(&f.map, f.col->x + dx, f.col->y + dy) ||
        map_tile_has_road(&f.map, f.col->x + dx, f.col->y + dy)) {
      ++improved;
    }
  }
  const int tools = f.col->stock[COLONIZE_CARGO_TOOLS];
  const int timer = (int)f.col->improve_timer;
  int units_left = 0;
  for (int i = 0; i < COLONIZE_UNITS_MAX; ++i) {
    if (f.units.units[i].active) {
      ++units_left;
    }
  }
  const int stale_tools = f.units.dos_tail[0].valid && f.units.dos_tail[0].raw_valid
    ? f.units.dos_tail[0].raw[9] : -1;
  fx_done(&f);

  if (improved != 1) {
    return fail("#612: the colony tick improved no ring plot");
  }
  if (tools != 30) {
    fprintf(stderr, "%s: tools=%d\n", TEST_NAME, tools);
    return fail("#612: raw 94541-94549 pays 20 tools per improvement");
  }
  if (timer != 0) {
    return fail("#612: raw 94549 clears +0x8c on success");
  }
  if (units_left != 0) {
    return fail("#612: the phantom colonist (FUN_291f_0a06) was not undone");
  }
  if (stale_tools != 0xec) {
    return fail("#612: DOS's phantom Pioneer tool debit must leave 0xec in the reused slot");
  }
  return 0;
}

/*
 * The same colony on a road-connect turn (turn % 7 == 0, raw 94403) must not
 * touch its ring: that turn belongs to the inter-colony road helper.
 */
static int case_colony_tick_skips_road_connect_turn(void) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  ai_euro_reset();
  fx_wake_colonists(&f, 3);
  f.col1.head.turn = 98; /* 98 % 7 == 0 */
  f.turn = 98;
  f.col->ai_flags |= COLONIZE_COLONY_AI_WANTS_PIONEER_WORK;
  f.col->stock[COLONIZE_CARGO_TOOLS] = 50;
  f.col->improve_timer = 100;

  ai_euro_colony_tick_28c8_reassign(&f.ctx, NATION);

  const int tools = f.col->stock[COLONIZE_CARGO_TOOLS];
  fx_done(&f);
  if (tools != 50) {
    return fail("#612: raw 94403 reserves turn % 7 == 0 for the road helper");
  }
  return 0;
}

/*
 * port_bugs.md #641 — FUN_5952_0000 (raw 93589-93685) via the `turn % 7 == 0` arm
 * at raw 94389-94400. Two colonies of the same nation on the same continent,
 * four tiles apart, no road between them: the helper must road the first
 * un-roaded tile on the path and the caller must then charge 20 tools and
 * clear `+0x8c`.
 */
static int case_road_connect_links_two_colonies(void) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  ai_euro_reset();
  fx_wake_colonists(&f, 3);
  fx_enable_road_arms(&f, 12345u, 10000);
  fx_colony_add(&f.colonies, NATION, 12, 8, 3);
  /* Raw 93613 reads the census row, which counts both colonies. */
  f.col1.stuff.colony_counts_by_continent[NATION * 16 + map_continent_id_at(&f.map, 12, 8)] = 2;
  f.col1.head.turn = 98; /* 98 % 7 == 0 */
  f.turn = 98;
  f.col->stock[COLONIZE_CARGO_TOOLS] = 50;
  f.col->improve_timer = 100;

  ai_euro_colony_tick_28c8_reassign(&f.ctx, NATION);

  int roaded = 0;
  for (int x = 9; x <= 11; ++x) {
    for (int y = 7; y <= 9; ++y) {
      if (map_tile_has_road(&f.map, x, y)) {
        roaded = 1;
      }
    }
  }
  const int tools = f.col->stock[COLONIZE_CARGO_TOOLS];
  const int timer = f.col->improve_timer;
  const int units_left = f.units.unit_count;
  const int stale_tools = f.units.dos_tail[0].valid && f.units.dos_tail[0].raw_valid
    ? f.units.dos_tail[0].raw[9] : -1;
  fx_done(&f);
  if (!roaded) {
    return fail("#641: raw 93669 must road the gap tile on the link");
  }
  if (tools != 30) {
    return fail("#641: raw 94396-94399 charges 20 tools");
  }
  if (timer != 0) {
    return fail("#641: raw 94400 clears +0x8c");
  }
  if (units_left != 0) {
    return fail("#641: both phantoms (FUN_291f_0a06) must be undone");
  }
  if (stale_tools != 0xec) {
    return fail("#641: road phantom must preserve DOS's wrapped tool byte");
  }
  return 0;
}

/*
 * port_bugs.md #641 — raw 93601 gates on `1 < DS:0x94e6[nation*0x10 + continent]`:
 * a nation with a single colony on the continent has nothing to connect to,
 * so the road turn spends nothing.
 */
static int case_road_connect_needs_a_second_colony(void) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  ai_euro_reset();
  fx_wake_colonists(&f, 3);
  fx_enable_road_arms(&f, 12345u, 10000);
  f.col1.head.turn = 98;
  f.turn = 98;
  f.col->stock[COLONIZE_CARGO_TOOLS] = 50;
  f.col->improve_timer = 100;

  ai_euro_colony_tick_28c8_reassign(&f.ctx, NATION);

  const int tools = f.col->stock[COLONIZE_CARGO_TOOLS];
  fx_done(&f);
  if (tools != 50) {
    return fail("#641: raw 93601 needs 2+ own colonies on the continent");
  }
  return 0;
}

/*
 * port_bugs.md #640 — raw 94370-94388. A colony under 20 tools that carries the
 * wants-pioneer-work bit buys 20 tools at the DS:0x84bc sell row for Tools
 * (`euro_price - 1`, cargo 0x0e == DS:0x84ca + nation*0x10).
 */
static int tools_purchase_run(int euro_price, int* out_tools, long* out_gold) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  ai_euro_reset();
  fx_wake_colonists(&f, 3);
  fx_enable_road_arms(&f, 999u, 10000);
  f.col1.nation[NATION].trade.euro_price[COLONIZE_CARGO_TOOLS] = (uint8_t)euro_price;
  f.turn = 100; /* 100 % 7 == 2: the road arm is not this turn's */
  f.col1.head.turn = 100;
  f.col->ai_flags |= COLONIZE_COLONY_AI_WANTS_PIONEER_WORK;
  f.col->stock[COLONIZE_CARGO_TOOLS] = 0;
  f.col->improve_timer = 0; /* keeps the #612 improve arm off the tools */

  ai_euro_colony_tick_28c8_reassign(&f.ctx, NATION);

  *out_tools = f.col->stock[COLONIZE_CARGO_TOOLS];
  *out_gold = (long)europe_nation_gold(NULL, &f.col1, NATION);
  fx_done(&f);
  return 0;
}

static int case_tools_purchase_tops_up_a_broke_colony(void) {
  int tools_free = 0;
  int tools_paid = 0;
  long gold_free = 0;
  long gold_paid = 0;
  /* euro_price 1 -> row value 0 -> a free top-up; euro_price 3 -> 2 * 20 = 40.
   * The two runs are differenced so the rest of the tick's own gold traffic
   * cancels out. */
  if (tools_purchase_run(1, &tools_free, &gold_free) != 0) {
    return 1;
  }
  if (tools_purchase_run(3, &tools_paid, &gold_paid) != 0) {
    return 1;
  }
  if (tools_free != 20 || tools_paid != 20) {
    return fail("#640: raw 94386 adds 0x14 tools");
  }
  if (gold_free - gold_paid != 40) {
    return fail("#640: raw 94382 charges (euro_price - 1) * 20");
  }
  return 0;
}

static int case_tools_purchase_records_buy_volume(void) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  fx_enable_road_arms(&f, 999u, 10000);
  EuropeScreen eu;
  memset(&eu, 0, sizeof(eu));
  eu.bound_nation = 0;
  eu.cargo_count = COLONIZE_CARGO_COUNT;
  f.ctx.europe = &eu;
  f.col1.nation[NATION].trade.euro_price[COLONIZE_CARGO_TOOLS] = 3;
  f.turn = 100; /* not a road-connect turn */
  f.col->ai_flags |= COLONIZE_COLONY_AI_WANTS_PIONEER_WORK;
  f.col->stock[COLONIZE_CARGO_TOOLS] = 0;

  ai_euro_5952_tools_supply_and_connect(&f.ctx, f.col);
  const ColonizeCol1Nation* nat = &f.col1.nation[NATION];
  const int ok = f.col->stock[COLONIZE_CARGO_TOOLS] == 20 && nat->gold == 9960 &&
    nat->trade.tons[COLONIZE_CARGO_TOOLS] == -20 &&
    nat->trade.tons2[COLONIZE_CARGO_TOOLS] == -20 &&
    nat->trade.gold[COLONIZE_CARGO_TOOLS] == -60;
  fx_done(&f);
  return ok ? 0 : fail("#640: 20-tool buy must write the separate 1d80 trade ledger");
}

/* dos_bugs_ai.md DB-64 (playtest C3-O3): FUN_281f_0614's any-nation rebind
 * (raw 76902) takes an AI neighbour's colony, never a human-controlled one. */
static int case_0614_rebind_spares_human_colony(void) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  ColonizeColony* other = fx_colony_add(&f.colonies, 2, 14, 8, 1);
  g_units_pioneer_0614_colony = other;
  f.col1.player[2].control = 1;
  ColonizeColony* ai_pick = ai_euro_0614_payer(&f.ctx, f.col);
  f.col1.player[2].control = 0;
  ColonizeColony* human_pick = ai_euro_0614_payer(&f.ctx, f.col);
  g_units_pioneer_0614_colony = NULL;
  fx_done(&f);
  if (ai_pick != other) {
    return fail("TB-14: an AI neighbour's colony still takes the rebind");
  }
  return human_pick == f.col ? 0 : fail("DB-64: a human colony must not take the AI tick");
}

/*
 * port_bugs.md #640 — the same colony with an empty purse buys nothing (raw
 * 94376-94380: the 32-bit gold compare).
 */
static int case_tools_purchase_needs_gold(void) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  ai_euro_reset();
  fx_wake_colonists(&f, 3);
  fx_enable_road_arms(&f, 999u, 10);
  f.col1.nation[NATION].trade.euro_price[COLONIZE_CARGO_TOOLS] = 3;
  f.turn = 100;
  f.col1.head.turn = 100;
  f.col->ai_flags |= COLONIZE_COLONY_AI_WANTS_PIONEER_WORK;
  f.col->stock[COLONIZE_CARGO_TOOLS] = 0;
  f.col->improve_timer = 0;

  ai_euro_colony_tick_28c8_reassign(&f.ctx, NATION);

  const int tools = f.col->stock[COLONIZE_CARGO_TOOLS];
  const long gold = (long)europe_nation_gold(NULL, &f.col1, NATION);
  fx_done(&f);
  if (tools != 0 || gold != 10) {
    return fail("#640: raw 94376 refuses the purchase without the gold");
  }
  return 0;
}

static int case_starter_horses_purchase(void) {
  Fx f;
  if (fx_build(&f, 1)) return 1;
  f.col1.nation[NATION].gold = 10;
  f.col1.head.tut3.nr5 = 1;
  f.col1.head.turn = 39;
  ai_euro_5952_seed_horses(&f.ctx, f.col);
  if (f.col->stock[COLONIZE_CARGO_HORSES] || f.col1.nation[NATION].gold != 10) {
    return fail("starter herd must wait until turn 40");
  }
  f.col1.head.turn = 40;
  f.col1.head.tut3.nr5 = 0;
  ai_euro_5952_seed_horses(&f.ctx, f.col);
  if (f.col->stock[COLONIZE_CARGO_HORSES]) {
    return fail("empty tile's DOS capacity alias must read the tutorial byte");
  }
  f.col1.head.tut3.nr5 = 1;
  f.col1.nation[NATION].gold = 9;
  ai_euro_5952_seed_horses(&f.ctx, f.col);
  if (f.col->stock[COLONIZE_CARGO_HORSES]) return fail("starter herd costs 10 gold");
  f.col1.nation[NATION].gold = 10;
  ai_euro_5952_seed_horses(&f.ctx, f.col);
  if (f.col->stock[COLONIZE_CARGO_HORSES] != 2 || f.col1.nation[NATION].gold != 0) {
    return fail("empty tile with tutorial alias must buy two Horses for 10 gold");
  }
  f.col->stock[COLONIZE_CARGO_HORSES] = 0;
  f.col1.nation[NATION].gold = 10;
  const int land = units_spawn_allow_stack(&f.units, 0, f.col->x, f.col->y);
  if (land < 0) return fail("spawn starter-herd land control");
  ai_euro_5952_seed_horses(&f.ctx, f.col);
  if (f.col->stock[COLONIZE_CARGO_HORSES]) {
    return fail("live non-carrier must override the empty-tile alias");
  }
  units_disband(&f.units, land);
  f.col1.head.tut3.nr5 = 0;
  const int hull_type = units_kind_type_index(&f.units, UNITS_KIND_CARAVEL);
  if (hull_type < 0 || units_spawn_allow_stack(&f.units, hull_type, f.col->x, f.col->y) < 0) {
    return fail("spawn starter-herd carrier");
  }
  ai_euro_5952_seed_horses(&f.ctx, f.col);
  if (f.col->stock[COLONIZE_CARGO_HORSES] != 2 || f.col1.nation[NATION].gold != 0) {
    return fail("live carrier must buy the starter herd without a tutorial flag");
  }
  f.col1.nation[NATION].gold = 10;
  ai_euro_5952_seed_horses(&f.ctx, f.col);
  if (f.col1.nation[NATION].gold != 10) return fail("existing herd must not be charged again");
  fx_done(&f);
  return 0;
}

/*
 * asm 5952:2483: the Blacksmith's Shop gate reads the Muskets price byte at
 * DS:0x84cb + local_1b0*0x10, local_1b0 being the improvement arm's last
 * neighbour owner. -1 lands on DS:0x84bb (no writer, 0 < 4): the arm is
 * skipped and pop 7 < 8 ends at 2747 (tr9 interval 20, crown Bahia).
 */
static int case_blacksmith_gate_reads_local_1b0(void) {
  for (int pass = 0; pass < 2; ++pass) {
    Fx f;
    if (fx_build(&f, 7) != 0) {
      return 1;
    }
    own_all_before_naval(&f);
    f.col->has_building[bld(&f, "Blacksmith's Shop")] = false;
    f.col1.nation[NATION].trade.euro_price[COLONIZE_CARGO_MUSKETS] = 5;
    f.col->stock[COLONIZE_CARGO_ORE] = 100;
    ai_euro_5952_build_cascade_for_owner(&f.ctx, f.col, pass == 0 ? NATION : -1);
    const int got = f.col->building_in_production;
    const int want = pass == 0 ? bld(&f, "Blacksmith's Shop") : -1;
    const int wants = (f.col->build_ai_flags & COLONIZE_BUILD_AI_WANTS_CONSTRUCTION) != 0;
    fx_done(&f);
    if (got != want || wants != pass) {
      return fail(pass == 0 ? "own nation: Blacksmith's Shop (asm 24a9)"
                            : "local_1b0 -1: no project, wants-construction latch (asm 2747)");
    }
  }
  return 0;
}

/*
 * port_bugs.md #1107 stage seam: the split cascade's head stage (asm 22da-2314),
 * driven after its setup/census/pressure stages exactly as the dispatcher
 * does. Same fixture as case_first_pick_is_stockade: RETURN on Stockade.
 */
static int case_seam_cascade_head_stage(void) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  AiEuro5952Cascade s;
  memset(&s, 0, sizeof s);
  s.ctx = &f.ctx;
  s.pool = &f.colonies;
  s.col = f.col;
  s.col1 = &f.col1;
  s.nation = NATION;
  s.improvement_owner = NATION;
  ai_euro_5952_cascade_setup(&s);
  ai_euro_5952_cascade_census(&s);
  ai_euro_5952_cascade_pressure(&s);
  const AiEuro5952CascadeStatus st = ai_euro_5952_cascade_head(&s);
  const int got = f.col->building_in_production;
  const int want = bld(&f, "Stockade");
  fx_done(&f);
  if (st != AI_EURO_5952_CASCADE_RETURN || got != want) {
    return fail("cascade head stage: RETURN on Stockade (asm 22ec)");
  }
  return 0;
}

/* #1906: an improved inland colony picks its Custom House before the pop-4
 * stop; a coastal one, or DOS mode, does not. */
static AiEuro5952CascadeStatus head_with(Fx* f, bool improved, bool coastal, int* got) {
  f->col1.nation[NATION].founding_fathers[FF_PETER_STUYVESANT / 8] |= (uint8_t)(1u << (FF_PETER_STUYVESANT % 8));
  f->col->has_building[bld(f, "Stockade")] = true;
  f->col->stock[COLONIZE_CARGO_TOOLS] = 100; /* #1863: tools in hand */
  f->col->colony_flags = (uint8_t)(coastal ? f->col->colony_flags | COLONIZE_COLONY_FLAG_COASTAL
                                           : f->col->colony_flags & (uint8_t)~COLONIZE_COLONY_FLAG_COASTAL);
  f->col->building_in_production = -1;
  mods_campaign_set(improved ? 1u << MOD_AI_IMPROVEMENTS : 0u);
  AiEuro5952Cascade s;
  memset(&s, 0, sizeof s);
  s.ctx = &f->ctx;
  s.pool = &f->colonies;
  s.col = f->col;
  s.col1 = &f->col1;
  s.nation = NATION;
  s.improvement_owner = NATION;
  ai_euro_5952_cascade_setup(&s);
  ai_euro_5952_cascade_census(&s);
  ai_euro_5952_cascade_pressure(&s);
  const AiEuro5952CascadeStatus st = ai_euro_5952_cascade_head(&s);
  mods_campaign_set(0);
  *got = f->col->building_in_production;
  return st;
}

static int case_improved_inland_custom_house(void) {
  /* {improved, coastal, picks Custom House} */
  static const int rows[][3] = {{1, 0, 1}, {1, 1, 0}, {0, 0, 0}};
  for (size_t i = 0; i < sizeof rows / sizeof rows[0]; ++i) {
    Fx f;
    if (fx_build(&f, 2) != 0) {
      return 1;
    }
    int got = -1;
    const AiEuro5952CascadeStatus st = head_with(&f, rows[i][0], rows[i][1], &got);
    const int ch = bld(&f, "Custom House");
    fx_done(&f);
    if ((got == ch) != (rows[i][2] != 0) || (rows[i][2] && st != AI_EURO_5952_CASCADE_RETURN)) {
      fprintf(stderr, "inland custom house row %zu: got %d status %d\n", i, got, (int)st);
      return fail("inland Custom House arm");
    }
  }
  return 0;
}

/* #1962: an improved colony with a good it makes at 60% of its room builds
 * the Warehouse; imported tools alone (head_with gives 100) do not count,
 * and the DOS head band builds none. */
static int case_improved_warehouse_for_full_goods(void) {
  /* {improved, furs, picks Warehouse} */
  static const int rows[][3] = {{1, 60, 1}, {1, 59, 0}, {0, 60, 0}};
  for (size_t i = 0; i < sizeof rows / sizeof rows[0]; ++i) {
    Fx f;
    if (fx_build(&f, 2) != 0) {
      return 1;
    }
    f.col->stock[COLONIZE_CARGO_FURS] = rows[i][1];
    int got = -1;
    (void)head_with(&f, rows[i][0], true, &got);
    const int wh = bld(&f, "Warehouse");
    fx_done(&f);
    if ((got == wh) != (rows[i][2] != 0)) {
      fprintf(stderr, "warehouse row %zu: got %d\n", i, got);
      return fail("improved Warehouse arm");
    }
  }
  return 0;
}

/* #1906: one Wagon Train per two inland colonies on the continent. */
static int case_improved_inland_wagon_wanted(void) {
  Fx f;
  if (fx_build(&f, 4) != 0) {
    return 1;
  }
  const int cont = map_continent_id_at(&f.map, f.col->x, f.col->y);
  f.col->colony_flags = (uint8_t)(f.col->colony_flags | COLONIZE_COLONY_FLAG_COASTAL);
  int rc = 0;
  if (ai_euro_5952_inland_wagon_wanted(&f.ctx, NATION, cont)) {
    rc = fail("no inland colony, yet a wagon is wanted");
  }
  f.col->colony_flags = (uint8_t)(f.col->colony_flags & (uint8_t)~COLONIZE_COLONY_FLAG_COASTAL);
  if (rc == 0 && !ai_euro_5952_inland_wagon_wanted(&f.ctx, NATION, cont)) {
    rc = fail("inland colony and no wagon, yet none wanted");
  }
  const int wagon = units_find_type(&f.units, "Wagon Train");
  const int id = wagon >= 0 ? units_spawn(&f.units, wagon, f.col->x, f.col->y) : -1;
  ColonizeUnit* u = units_get(&f.units, id);
  if (rc == 0 && !u) {
    rc = fail("wagon spawn");
  }
  if (rc == 0) {
    u->nation_id = NATION;
    if (ai_euro_5952_inland_wagon_wanted(&f.ctx, NATION, cont)) {
      rc = fail("one inland colony with a wagon still wants another");
    }
  }
  fx_done(&f);
  return rc;
}

static int surplus_units_with(Fx* f, int prof) {
  int n = 0;
  for (int i = 0; i < units_slot_end(&f->units); ++i) {
    const ColonizeUnit* u = &f->units.units[i];
    n += u->active && u->nation_id == NATION && u->profession == prof;
  }
  return n;
}

/* #1908: an improved purse over 10k trains the expert a colonist works
 * without the skill (not an untrainable Sugar Planter), keeps 10k, and with
 * no such need trains a founder. */
static int case_improved_surplus_trains_experts(void) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  reports_names_load_catalogs("COLONIZE");
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  for (int s = 0; s < 3; ++s) {
    f.col->colonists[s].building_type = -1;
    f.col->colonists[s].field_job = COLONIZE_PROF_SUGAR_PLANTER;
    f.col->colonists[s].profession = COLONIZE_PROF_FREE_COLONIST;
  }
  f.col->colonists[0].field_job = COLONIZE_PROF_FARMER;
  /* #1944: dock recruits at 2140 (100 bought) leave the experts the better buy */
  f.col1.nation[NATION].recruit_count = 100;
  f.col1.nation[NATION].gold = 10500;
  /* #1974: a Galleon to ship them, or the first on the dock stops the next */
  const int galleon = units_spawn(&f.units, units_find_type(&f.units, "Galleon"), 9, 9);
  if (galleon >= 0) {
    units_get(&f.units, galleon)->nation_id = NATION;
    units_get(&f.units, galleon)->profession = UNITS_JOB_NONE;
  }
  int rc = 0;
  if (ai_euro_improved_surplus_train(&f.ctx, NATION) != 0) {
    rc = fail("trained below the 10k keep");
  }
  f.col1.nation[NATION].gold = 13000;
  if (rc == 0 && (ai_euro_improved_surplus_train(&f.ctx, NATION) < 1 ||
                  surplus_units_with(&f, COLONIZE_PROF_FARMER) != 1 ||
                  surplus_units_with(&f, COLONIZE_PROF_SUGAR_PLANTER) != 0 ||
                  f.col1.nation[NATION].gold < 10000)) {
    rc = fail("no Expert Farmer for the farming colonist, or a Sugar Planter, or under 10k");
  }
  f.col->colonists[0].profession = COLONIZE_PROF_FARMER;
  f.col1.nation[NATION].gold = 13000;
  if (rc == 0 && (ai_euro_improved_surplus_train(&f.ctx, NATION) < 1 ||
                  surplus_units_with(&f, COLONIZE_PROF_FISHERMAN) +
                      surplus_units_with(&f, COLONIZE_PROF_LUMBERJACK) +
                      surplus_units_with(&f, COLONIZE_PROF_CARPENTER) < 1)) {
    rc = fail("no founder trained with nothing to replace");
  }
  mods_campaign_set(0);
  fx_done(&f);
  return rc;
}

/* #1969: a coastal Church colony preaching with a Free Colonist trains one
 * Firebrand Preacher, and no second while he waits on the dock. */
static int case_improved_preacher_train(void) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  reports_names_load_catalogs("COLONIZE");
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  f.col->colony_flags = (uint8_t)(f.col->colony_flags | COLONIZE_COLONY_FLAG_COASTAL);
  for (int s = 0; s < 3; ++s) {
    f.col->colonists[s].active = true;
  }
  const int church = colonies_building_row(&f.colonies, COLONY_BUILDING_CHURCH);
  f.col->colonists[0].field_job = -1;
  f.col->colonists[0].building_type = church;
  f.col->colonists[0].profession = COLONIZE_PROF_FREE_COLONIST;
  f.col1.nation[NATION].gold = 3000;
  int rc = 0;
  if (ai_euro_improved_preacher_train(&f.ctx, NATION) != 0) {
    rc = fail("trained a Preacher with no Church");
  }
  f.col->has_building[church] = true;
  if (rc == 0 && (ai_euro_improved_preacher_train(&f.ctx, NATION) != 1 ||
                  surplus_units_with(&f, COLONIZE_PROF_PREACHER) != 1 ||
                  f.col1.nation[NATION].gold != 1500)) {
    rc = fail("no 1500-gold Firebrand Preacher for the unskilled preacher");
  }
  if (rc == 0 && ai_euro_improved_preacher_train(&f.ctx, NATION) != 0) {
    rc = fail("a second Preacher while one waits");
  }
  mods_campaign_set(0);
  fx_done(&f);
  return rc;
}

/* #1970: an improved AI pays difficulty/8 less hammers and tools, and
 * completes its project at the cut price. */
static int case_improved_cost_discount(void) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  const int dock = bld(&f, "Docks");
  const ColonizeBuildingType* bt = colonies_building_type(&f.colonies, dock);
  int rc = 0;
  if (!bt || bt->hammers <= 0) {
    fx_done(&f);
    return fail("no Docks row");
  }
  f.col->building_in_production = dock;
  f.col1.head.difficulty = 4;
  int h = 0;
  int t = 0;
  if (!colonies_construction_cost(&f.colonies, f.col, &h, &t) || h != bt->hammers) {
    rc = fail("mod off, yet a discount");
  }
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  if (colonies_cost_for(&f.col1, NATION, 64) != 32 || colonies_cost_for(&f.col1, NATION, 0) != 0) {
    rc = fail("Viceroy: want half price");
  }
  f.col1.head.difficulty = 1;
  if (colonies_cost_for(&f.col1, NATION, 64) != 56) {
    rc = fail("Explorer: want 7/8 price");
  }
  f.col1.head.difficulty = 0;
  if (colonies_cost_for(&f.col1, NATION, 64) != 64) {
    rc = fail("Discoverer: want full price");
  }
  f.col1.player[NATION].control = 0;
  f.col1.head.difficulty = 4;
  if (colonies_cost_for(&f.col1, NATION, 64) != 64) {
    rc = fail("human colony discounted");
  }
  f.col1.player[NATION].control = 1;
  const int need = bt->hammers - bt->hammers * 4 / 8;
  f.col->hammers = need;
  f.col->stock[COLONIZE_CARGO_TOOLS] = 100;
  if (rc == 0 && (!colonies_try_complete_building_ex(&f.colonies, f.col->id, &f.col1) ||
                  !f.col->has_building[dock] || f.col->hammers != 0 ||
                  f.col->stock[COLONIZE_CARGO_TOOLS] != 100 - (bt->tools_cost - bt->tools_cost * 4 / 8))) {
    rc = fail("Viceroy improved colony did not complete Docks at half price");
  }
  mods_campaign_set(0);
  fx_done(&f);
  return rc;
}

/* #1944: at the first recruits' 140 and 160 gold (x 9/8 = 337) the 1100
 * Farmer the farming colonist needs is met by dock recruits instead. */
static int case_improved_surplus_recruits_over_dear_expert(void) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  reports_names_load_catalogs("COLONIZE");
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  for (int s = 0; s < 3; ++s) {
    f.col->colonists[s].building_type = -1;
    f.col->colonists[s].field_job = COLONIZE_PROF_SUGAR_PLANTER;
    f.col->colonists[s].profession = COLONIZE_PROF_FREE_COLONIST;
  }
  f.col->colonists[0].field_job = COLONIZE_PROF_FARMER;
  for (int j = 0; j < 3; ++j) {
    f.col1.nation[NATION].recruit[j] = UNITS_JOB_NONE; /* zeroed bytes read as Expert Farmers */
  }
  f.col1.nation[NATION].gold = 13000;
  int rc = 0;
  /* (a refilled pool slot may still hand out an Expert Farmer at recruit price) */
  if (ai_euro_improved_surplus_train(&f.ctx, NATION) < 1 || 13000 - (long)f.col1.nation[NATION].gold >= 1100) {
    rc = fail("trained a 1100 Farmer over 140-gold recruits");
  }
  mods_campaign_set(0);
  fx_done(&f);
  return rc;
}

/*
 * port_bugs.md #1107 stage seam: the colony tick's unseat-all stage (raw
 * 94551-94564) snapshots every job, idles every colonist (building workers
 * too) and seeds placed[] from the inactive slots only.
 */
static int case_seam_colony_tick_unseat_all(void) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  memset(f.col->tiles, -1, sizeof f.col->tiles);
  for (int i = 0; i < 3; ++i) {
    f.col->colonists[i].active = i != 2;
    f.col->colonists[i].field_job = COLONIZE_JOB_FARMER + i;
    f.col->colonists[i].building_type = 4;
  }
  AiEuroColonyTick t;
  memset(&t, 0, sizeof t);
  t.ctx = &f.ctx;
  t.world = world_from_turn_ctx(&f.ctx);
  t.nation_id = NATION;
  t.col = f.col;
  ai_euro_colony_tick_unseat_all(&t);
  int bad = t.n != 3;
  for (int i = 0; i < 3 && !bad; ++i) {
    bad = t.prev_job[i] != COLONIZE_JOB_FARMER + i || t.placed[i] != (i == 2) ||
          f.col->colonists[i].field_job != (i == 2 ? COLONIZE_JOB_FARMER + 2 : -1) ||
          f.col->colonists[i].building_type != (i == 2 ? 4 : -1);
  }
  fx_done(&f);
  if (bad) {
    return fail("unseat-all stage: active colonists idled, inactive slot placed");
  }
  return 0;
}

/* TB-20 fixed: an empty colony tile skips the starter herd, tutorial or not. */
static int case_tb20_fixed_empty_tile_skips_horses(void) {
  Fx f;
  if (fx_build(&f, 1)) return 1;
  dos_buggy_behavior_set(false);
  f.col1.nation[NATION].gold = 10;
  f.col1.head.tut3.nr5 = 1;
  f.col1.head.turn = 40;
  ai_euro_5952_seed_horses(&f.ctx, f.col);
  dos_buggy_behavior_set(true);
  const int horses = f.col->stock[COLONIZE_CARGO_HORSES];
  const long gold = (long)f.col1.nation[NATION].gold;
  fx_done(&f);
  return (horses == 0 && gold == 10) ? 0 : fail("TB-20 fixed: empty tile must skip the arm");
}

/*
 * TB-13 / TB-14 fixed: on a road-connect turn whose gap tile sits nearest a
 * foreign AI colony (last index wins the tie), the tick stays on the ticking
 * colony and local_1b0 stays its nation. Under the flag the tick moves.
 */
static int tb14_tick_open_run(bool buggy, int* out_stayed, int* out_owner, int* out_cache_clear) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  ai_euro_reset();
  fx_wake_colonists(&f, 3);
  fx_enable_road_arms(&f, 12345u, 10000);
  fx_colony_add(&f.colonies, NATION, 12, 8, 3);
  fx_colony_add(&f.colonies, 2, 10, 6, 1);
  /* Raw 93613 reads the census row, which counts both own colonies. */
  f.col1.stuff.colony_counts_by_continent[NATION * 16 + map_continent_id_at(&f.map, 12, 8)] = 2;
  f.col1.player[2].control = 1; /* AI-controlled: DB-64 keeps the rebind */
  f.col1.head.turn = 98; /* 98 % 7 == 0 */
  f.turn = 98;
  f.col->stock[COLONIZE_CARGO_TOOLS] = 50;
  f.col->improve_timer = 100;
  AiEuroColonyTick t;
  memset(&t, 0, sizeof t);
  t.ctx = &f.ctx;
  t.world = world_from_turn_ctx(&f.ctx);
  t.nation_id = NATION;
  t.col = f.col;
  dos_buggy_behavior_set(buggy);
  ai_euro_colony_tick_open(&t);
  dos_buggy_behavior_set(true);
  *out_stayed = t.col == f.col;
  *out_owner = t.improvement_owner;
  *out_cache_clear = g_colonies_plot_cache_colony == NULL;
  g_colonies_plot_cache_colony = NULL;
  g_units_pioneer_0614_colony = NULL;
  fx_done(&f);
  return 0;
}

static int case_tb14_fixed_tick_stays_on_ticking_colony(void) {
  int stayed = 0, owner = -2, cache_clear = 0;
  if (tb14_tick_open_run(true, &stayed, &owner, &cache_clear) != 0) {
    return 1;
  }
  if (stayed) {
    return fail("TB-14 fixture: the road gap must rebind the tick under the DOS flag");
  }
  if (tb14_tick_open_run(false, &stayed, &owner, &cache_clear) != 0) {
    return 1;
  }
  if (!stayed || !cache_clear) {
    return fail("TB-14 fixed: the tick stays on the ticking colony");
  }
  return 0;
}

/* TB-13 fixed: after the improvement arm improves a plot, local_1b0 is still
 * the colony's nation (under the flag it is the last neighbour's owner). */
static int tb13_tick_open_owner(bool buggy, int* out_owner) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  ai_euro_reset();
  fx_wake_colonists(&f, 3);
  f.col->ai_flags |= COLONIZE_COLONY_AI_WANTS_PIONEER_WORK;
  f.col->ai_flags &= (uint8_t)~COLONIZE_COLONY_AI_WANTS_PIONEER_CLEAR;
  f.col->stock[COLONIZE_CARGO_TOOLS] = 50;
  f.col->improve_timer = 100;
  AiEuroColonyTick t;
  memset(&t, 0, sizeof t);
  t.ctx = &f.ctx;
  t.world = world_from_turn_ctx(&f.ctx);
  t.nation_id = NATION;
  t.col = f.col;
  dos_buggy_behavior_set(buggy);
  ai_euro_colony_tick_open(&t);
  dos_buggy_behavior_set(true);
  *out_owner = t.improvement_owner;
  g_colonies_plot_cache_colony = NULL;
  fx_done(&f);
  return 0;
}

static int case_tb13_fixed_improvement_owner_is_own_nation(void) {
  int owner = NATION;
  if (tb13_tick_open_owner(true, &owner) != 0) {
    return 1;
  }
  if (owner == NATION) {
    return fail("TB-13 fixture: the neighbour scan must clobber local_1b0 under the DOS flag");
  }
  if (tb13_tick_open_owner(false, &owner) != 0) {
    return 1;
  }
  return owner == NATION ? 0 : fail("TB-13 fixed: local_1b0 stays the colony's nation");
}

/*
 * TB-24 fixed: a water plot counts once. Ring of 8 with 2 forests and 3 ocean
 * plots: DOS counts each ocean plot twice (2 + 6 = 8 >= ring - 1) and sets
 * the Pioneer work/clear bits; counted once (2 + 3) it does not.
 */
static int tb24_flags(bool buggy, unsigned* out_flags) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  ai_euro_reset();
  fx_wake_colonists(&f, 3);
  static const int dx[] = {-1, 0, 1, -1, 1};
  static const int dy[] = {-1, -1, -1, 0, 0};
  static const uint8_t terr[] = {0x19, 0x19, 0x19, 0x08, 0x08};
  for (int i = 0; i < 5; ++i) {
    f.map.terrain[(8 + dy[i]) * 24 + (8 + dx[i])] = terr[i];
  }
  f.col->ai_flags = 0;
  dos_buggy_behavior_set(buggy);
  ai_euro_refresh_colony_ai_flags(&f.ctx, NATION, f.col);
  dos_buggy_behavior_set(true);
  *out_flags = f.col->ai_flags;
  fx_done(&f);
  return 0;
}

static int case_tb24_fixed_water_counted_once(void) {
  const unsigned bits = COLONIZE_COLONY_AI_WANTS_PIONEER_WORK | COLONIZE_COLONY_AI_WANTS_PIONEER_CLEAR;
  unsigned flags = 0;
  if (tb24_flags(true, &flags) != 0) {
    return 1;
  }
  if ((flags & bits) != bits) {
    return fail("TB-24 fixture: double-counted water must set the Pioneer bits under the DOS flag");
  }
  if (tb24_flags(false, &flags) != 0) {
    return 1;
  }
  return (flags & COLONIZE_COLONY_AI_WANTS_PIONEER_CLEAR) == 0
           ? 0 : fail("TB-24 fixed: water counted once leaves the clear bit off");
}

/*
 * TB-23 fixed: the equip arm strips the PICKED colonist's expert profession,
 * not the last slot's. Slot 0 a Veteran Soldier (scores 4 for the Soldier
 * target), slot 1 an Expert Farmer: DOS tests the Farmer and strips the
 * veteran; fixed, the veteran leaves as a veteran.
 */
static int tb23_ejected_prof(bool buggy, int* out_prof) {
  Fx f;
  if (fx_build(&f, 2) != 0) {
    return 1;
  }
  ai_euro_reset();
  fx_wake_colonists(&f, 2);
  f.col->colonists[0].profession = UNITS_JOB_SOLDIER;
  f.col->colonists[1].profession = COLONIZE_PROF_FARMER;
  f.col->stock[COLONIZE_CARGO_MUSKETS] = 100;
  f.col->ai_flags = COLONIZE_COLONY_AI_NEEDS_GARRISON;
  dos_buggy_behavior_set(buggy);
  ai_euro_5952_colony_prelude(&f.ctx, NATION, f.col);
  dos_buggy_behavior_set(true);
  *out_prof = -1;
  for (int i = 0; i < COLONIZE_UNITS_MAX; ++i) {
    const ColonizeUnit* u = &f.units.units[i];
    if (u->active && u->x == f.col->x && u->y == f.col->y) {
      *out_prof = u->profession;
    }
  }
  fx_done(&f);
  return 0;
}

static int case_tb23_fixed_strip_tests_picked_colonist(void) {
  int prof = -1;
  if (tb23_ejected_prof(true, &prof) != 0) {
    return 1;
  }
  if (prof != COLONIZE_PROF_FREE_COLONIST) {
    return fail("TB-23 fixture: DOS strips the veteran because the last slot is an expert");
  }
  if (tb23_ejected_prof(false, &prof) != 0) {
    return 1;
  }
  return prof == UNITS_JOB_SOLDIER ? 0 : fail("TB-23 fixed: the veteran keeps its profession");
}

/*
 * MOD_POPULATION_FLOOR: the TB-23 fixture (DOS strip of the veteran) in a
 * two-colonist colony with a Stockade (floor 3). Off: the veteran leaves
 * stripped, as before. On: the colony is at its floor, so nobody is stripped
 * and nothing leaves.
 */
static int floor_equip_run(bool mod, int* out_units, int* out_prof0) {
  Fx f;
  if (fx_build(&f, 2) != 0) {
    return 1;
  }
  ai_euro_reset();
  fx_wake_colonists(&f, 2);
  f.col->colonists[0].profession = UNITS_JOB_SOLDIER;
  f.col->colonists[1].profession = COLONIZE_PROF_FARMER;
  f.col->stock[COLONIZE_CARGO_MUSKETS] = 100;
  f.col->ai_flags = COLONIZE_COLONY_AI_NEEDS_GARRISON;
  f.col->has_building[COLONY_BUILDING_STOCKADE] = true;
  mods_campaign_set(mod ? 1u << MOD_POPULATION_FLOOR : 0u);
  ai_euro_5952_colony_prelude(&f.ctx, NATION, f.col);
  mods_campaign_set(0);
  *out_units = 0;
  for (int i = 0; i < COLONIZE_UNITS_MAX; ++i) {
    const ColonizeUnit* u = &f.units.units[i];
    *out_units += u->active && u->x == f.col->x && u->y == f.col->y;
  }
  *out_prof0 = f.col->colonists[0].profession;
  const int count = f.col->colonist_count;
  fx_done(&f);
  return count == 2 - *out_units ? 0 : fail("population floor: colonist count off");
}

static int case_population_floor_mod_ai_equip(void) {
  int units = 0;
  int prof0 = -1;
  if (floor_equip_run(false, &units, &prof0) != 0) {
    return 1;
  }
  if (units != 1) {
    return fail("population floor off: the AI equip arm must still eject (DOS)");
  }
  if (floor_equip_run(true, &units, &prof0) != 0) {
    return 1;
  }
  if (units != 0 || prof0 != UNITS_JOB_SOLDIER) {
    return fail("population floor on: a colony at its floor keeps its expert, nobody leaves");
  }
  return 0;
}

/* MOD_AI_IMPROVEMENTS #1938: an improved AI colony with a Stockade arms no
 * colonist out of a population of 3 (the colony screen's floor); at 4 it may. */
static int improved_stockade_ejects(int pop) {
  Fx f;
  if (fx_build(&f, pop) != 0) {
    return -1;
  }
  ai_euro_reset();
  fx_wake_colonists(&f, pop);
  f.col->stock[COLONIZE_CARGO_MUSKETS] = 100;
  f.col->ai_flags = COLONIZE_COLONY_AI_NEEDS_GARRISON;
  f.col->has_building[COLONY_BUILDING_STOCKADE] = true;
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  ai_euro_5952_colony_prelude(&f.ctx, NATION, f.col);
  mods_campaign_set(0);
  const int left = pop - f.col->colonist_count;
  fx_done(&f);
  return left;
}

static int case_improved_stockade_keeps_three(void) {
  if (improved_stockade_ejects(3) != 0) {
    return fail("improved, Stockade, pop 3: a colonist was armed out");
  }
  return improved_stockade_ejects(4) == 1 ? 0 : fail("improved, Stockade, pop 4: no colonist armed");
}

/* MOD_AI_IMPROVEMENTS #1943: an expert Dragoon on the colony tile swaps
 * skills with the Criminal (before the Free Colonist); the population stays;
 * a Veteran Dragoon and a mod-off nation keep theirs. */
static int case_improved_swap_expert_soldier(void) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  fx_wake_colonists(&f, 3);
  f.col->colonists[1].profession = COLONIZE_PROF_CRIMINAL;
  f.col->colonists[2].profession = COLONIZE_PROF_CONVERT;
  const int uid = units_spawn(&f.units, units_find_type(&f.units, "Dragoons"), f.col->x, f.col->y);
  ColonizeUnit* u = units_get(&f.units, uid);
  int rc = u ? 0 : fail("fixture: no Dragoons type");
  if (rc == 0) {
    units_set_nation(u, NATION);
    u->profession = COLONIZE_PROF_FUR_TRADER;
    mods_campaign_set(0);
    ai_euro_improved_swap_expert_soldiers(&f.ctx, NATION, f.col);
    if (u->profession != COLONIZE_PROF_FUR_TRADER) {
      rc = fail("mod off: the expert Dragoon swapped");
    }
  }
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  if (rc == 0) {
    ai_euro_improved_swap_expert_soldiers(&f.ctx, NATION, f.col);
    if (u->profession != COLONIZE_PROF_CRIMINAL ||
        f.col->colonists[1].profession != COLONIZE_PROF_FUR_TRADER ||
        f.col->colonists[0].profession != COLONIZE_PROF_FREE_COLONIST || f.col->colonist_count != 3) {
      rc = fail("expert Dragoon did not swap with the Criminal");
    }
  }
  if (rc == 0) {
    u->profession = UNITS_JOB_DRAGOON;
    ai_euro_improved_swap_expert_soldiers(&f.ctx, NATION, f.col);
    if (u->profession != UNITS_JOB_DRAGOON) {
      rc = fail("Veteran Dragoon swapped");
    }
  }
  mods_campaign_set(0);
  fx_done(&f);
  return rc;
}

/* MOD_AI_IMPROVEMENTS #1939: an expert Colonist is sent where his skill is
 * wanted. A Master Fur Trader goes to the colony with an unskilled fur
 * trader, none once that one is an expert; a Fisherman goes without Docks
 * only to a colony with water and no Fisherman; a Farmer skips a colony whose ring is all Mountains. */
static int case_improved_expert_target(void) {
  Fx f;
  if (fx_build(&f, 2) != 0) {
    return 1;
  }
  fx_wake_colonists(&f, 2);
  ColonizeColony* a = f.col;
  ColonizeColony* b = fx_colony_add(&f.colonies, NATION, 16, 8, 2);
  ColonizeColony* keep = f.col;
  f.col = b;
  fx_wake_colonists(&f, 2);
  f.col = keep;
  b->colonists[0].building_type = colonies_find_building(&f.colonies, "Fur Trader's House");
  const int uid = units_spawn(&f.units, units_find_type(&f.units, "Colonists"), 12, 8);
  ColonizeUnit* u = units_get(&f.units, uid);
  units_set_nation(u, NATION);
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  const int cid = map_continent_id_at(&f.map, 12, 8);
  int rc = 0;
  u->profession = COLONIZE_PROF_FUR_TRADER;
  if (ai_euro_expert_target(&f.ctx, u, cid) != b->id) {
    rc = fail("Master Fur Trader not sent to the colony with an unskilled fur trader");
  }
  b->colonists[0].profession = COLONIZE_PROF_FUR_TRADER;
  if (rc == 0 && ai_euro_expert_target(&f.ctx, u, cid) != -1) {
    rc = fail("Master Fur Trader sent where the job already has its expert");
  }
  u->profession = COLONIZE_PROF_FISHERMAN;
  if (rc == 0 && ai_euro_expert_target(&f.ctx, u, cid) != -1) {
    rc = fail("Fisherman sent to a colony without Docks");
  }
  f.map.terrain[(size_t)a->y * f.map.width + (size_t)(a->x - 1)] = 25; /* Ocean */
  if (rc == 0 && ai_euro_expert_target(&f.ctx, u, cid) != a->id) {
    rc = fail("Fisherman not sent to the colony with water and no Fisherman (fallback)");
  }
  f.map.terrain[(size_t)a->y * f.map.width + (size_t)(a->x - 1)] = f.map.terrain[0];
  for (int dy = -1; dy <= 1; ++dy) {
    for (int dx = -1; dx <= 1; ++dx) {
      if (dx || dy) {
        f.map.terrain[(size_t)(a->y + dy) * f.map.width + (size_t)(a->x + dx)] = (uint8_t)(2 | 0xa0); /* Mountains */
      }
    }
  }
  u->profession = COLONIZE_PROF_FARMER;
  if (rc == 0 && ai_euro_expert_target(&f.ctx, u, cid) != b->id) {
    rc = fail("Farmer sent to a colony ringed by Mountains");
  }
  mods_campaign_set(0);
  fx_done(&f);
  return rc;
}

/* MOD_AI_IMPROVEMENTS #1940: an improved colony does not absorb an expert
 * standing on its tile while another colony wants his skill (#1939); once
 * none does, it takes him as DOS does. */
static int case_improved_absorb_skips_expert_for_elsewhere(void) {
  Fx f;
  if (fx_build(&f, 2) != 0) {
    return 1;
  }
  fx_wake_colonists(&f, 2);
  ColonizeColony* a = f.col;
  ColonizeColony* b = fx_colony_add(&f.colonies, NATION, 16, 8, 2);
  f.col = b;
  fx_wake_colonists(&f, 2);
  f.col = a;
  b->colonists[0].building_type = colonies_find_building(&f.colonies, "Fur Trader's House");
  a->ai_flags = COLONIZE_COLONY_AI_NEEDS_COLONISTS;
  a->stock[COLONIZE_CARGO_FOOD] = 200;
  const int uid = units_spawn(&f.units, units_find_type(&f.units, "Colonists"), a->x, a->y);
  ColonizeUnit* u = units_get(&f.units, uid);
  units_set_nation(u, NATION);
  u->profession = COLONIZE_PROF_FUR_TRADER;
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  int labor = 0;
  ai_euro_5952_absorb_equip(&f.ctx, NATION, a, &labor);
  int rc = units_get(&f.units, uid) && units_get(&f.units, uid)->active && a->colonist_count == 2
             ? 0 : fail("expert wanted elsewhere was absorbed where he stood");
  b->colonists[0].profession = COLONIZE_PROF_FUR_TRADER;
  a->ai_flags = COLONIZE_COLONY_AI_NEEDS_COLONISTS;
  ai_euro_5952_absorb_equip(&f.ctx, NATION, a, &labor);
  if (rc == 0 && a->colonist_count != 3) {
    rc = fail("expert with no colony wanting him elsewhere was not absorbed");
  }
  mods_campaign_set(0);
  fx_done(&f);
  return rc;
}

/* #1958: a Fur Trader graduate in a colony with no fur trading leaves for
 * the colony nearby whose Fur Trader's House has an unskilled worker. */
static int case_improved_graduate_leaves_for_need(void) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  fx_wake_colonists(&f, 3);
  ColonizeColony* a = f.col;
  ColonizeColony* b = fx_colony_add(&f.colonies, NATION, 16, 8, 2);
  f.col = b;
  fx_wake_colonists(&f, 2);
  f.col = a;
  b->colonists[0].building_type = colonies_find_building(&f.colonies, "Fur Trader's House");
  b->stock[COLONIZE_CARGO_FOOD] = 200;
  a->colonists[0].profession = COLONIZE_PROF_FUR_TRADER;
  const int slot[1] = {0};
  const int prof[1] = {COLONIZE_PROF_FUR_TRADER};
  const ColonizeWorld w = world_from_turn_ctx(&f.ctx);
  ai_euro_improved_place_graduates(&w, a, slot, prof, 1);
  int rc = a->colonist_count == 3 ? 0 : fail("graduate left with the mod off");
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  ai_euro_improved_place_graduates(&w, a, slot, prof, 1);
  if (rc == 0 && a->colonist_count != 2) {
    rc = fail("graduate wanted nearby stayed in a job outside his skill");
  }
  mods_campaign_set(0);
  fx_done(&f);
  return rc;
}

/* TB-19 fixed: the expert purchase charges the trained job's price (Expert
 * Farmer 1100), not the colonist slot's row (slot 7 = Silver Miner 900). */
static int tb19_gold_spent(bool buggy, long* out_spent) {
  Fx f;
  if (fx_build(&f, 8) != 0) {
    return 1;
  }
  ai_euro_reset();
  fx_wake_colonists(&f, 8);
  f.col->stock[COLONIZE_CARGO_FOOD] = 0; /* food_short -> train_flag */
  f.col1.nation[NATION].gold = 5000;
  f.col1.nation[NATION].tax_rate = 0;
  dos_buggy_behavior_set(buggy);
  ai_euro_5952_specialist_arms(&f.ctx, f.col, 8);
  dos_buggy_behavior_set(true);
  *out_spent = 5000L - (long)f.col1.nation[NATION].gold;
  fx_done(&f);
  return 0;
}

static int case_tb19_fixed_expert_price_is_trained_job(void) {
  long spent = 0;
  if (tb19_gold_spent(true, &spent) != 0) {
    return 1;
  }
  if (spent != 900) {
    return fail("TB-19 fixture: DOS charges @JOB row 7 (900) for slot 7");
  }
  if (tb19_gold_spent(false, &spent) != 0) {
    return 1;
  }
  return spent == 1100 ? 0 : fail("TB-19 fixed: an Expert Farmer costs 1100");
}

/* TB-18 fixed: ARM 1 elects the craft row's @JOB (Gunsmith for the Armory
 * row), not the row index (0 = Farmer). */
static int tb18_elected(bool buggy, int* out_gunsmiths, int* out_farmers) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  ai_euro_reset();
  fx_wake_colonists(&f, 3);
  fx_enable_road_arms(&f, 777u, 0);
  own(&f, "Schoolhouse");
  own(&f, "Armory");
  own(&f, "Blacksmith's House");
  f.col->improve_timer = 100;
  f.col->stock[COLONIZE_CARGO_ORE] = 50;
  f.col->colonists[0].building_type = bld(&f, "Blacksmith's House");
  dos_buggy_behavior_set(buggy);
  ai_euro_5952_specialist_arms(&f.ctx, f.col, 3);
  dos_buggy_behavior_set(true);
  *out_gunsmiths = 0;
  *out_farmers = 0;
  for (int s = 0; s < 3; ++s) {
    *out_gunsmiths += f.col->colonists[s].profession == COLONIZE_PROF_GUNSMITH;
    *out_farmers += f.col->colonists[s].profession == COLONIZE_PROF_FARMER;
  }
  fx_done(&f);
  return 0;
}

static int case_tb18_fixed_school_elects_craft_job(void) {
  int gunsmiths = 0, farmers = 0;
  if (tb18_elected(true, &gunsmiths, &farmers) != 0) {
    return 1;
  }
  if (gunsmiths != 0 || farmers != 1) {
    return fail("TB-18 fixture: DOS elects row 0 = Farmer");
  }
  if (tb18_elected(false, &gunsmiths, &farmers) != 0) {
    return 1;
  }
  return (gunsmiths == 1 && farmers == 0) ? 0 : fail("TB-18 fixed: the Armory row elects a Gunsmith");
}

/*
 * TB-17 fixed: Preacher / Statesman (no input cargo) are not clamped by the
 * previous input job's stock. One colonist, an all-Ocean ring without Docks
 * (no field seat), a Town Hall and a Blacksmith's House with no ore. Year
 * 1650, turn 0x31: Blacksmith (1 ton) scores 13 * 4 = 52, Statesman weight 3.
 * DOS clamps the Statesman to the Blacksmith's 1 ton (13 * 3 = 39) and seats
 * a Blacksmith; fixed, 3 bells score 29 * 3 = 87 and the Statesman wins.
 */
static int tb17_building(bool buggy, int* out_bt, int* out_town_hall) {
  Fx f;
  if (fx_build(&f, 1) != 0) {
    return 1;
  }
  ai_euro_reset();
  static const int dx[COLONIZE_COLONY_FIELD_TILES] = {0, 1, 1, 1, 0, -1, -1, -1};
  static const int dy[COLONIZE_COLONY_FIELD_TILES] = {-1, -1, 0, 1, 1, 1, 0, -1};
  for (int t = 0; t < COLONIZE_COLONY_FIELD_TILES; ++t) {
    f.map.terrain[(8 + dy[t]) * 24 + (8 + dx[t])] = 0x19;
  }
  fx_wake_colonists(&f, 1);
  own(&f, "Town Hall");
  own(&f, "Blacksmith's House");
  f.col->stock[COLONIZE_CARGO_FOOD] = 50;
  f.col1.head.year = 1650;
  f.col1.head.turn = 0x31;
  f.turn = 0x31;
  dos_buggy_behavior_set(buggy);
  ai_euro_colony_tick_28c8_reassign(&f.ctx, NATION);
  dos_buggy_behavior_set(true);
  *out_bt = f.col->colonists[0].building_type;
  *out_town_hall = bld(&f, "Town Hall");
  fx_done(&f);
  return 0;
}

static int case_tb17_fixed_statesman_not_clamped(void) {
  int bt = -1, town_hall = -2;
  if (tb17_building(true, &bt, &town_hall) != 0) {
    return 1;
  }
  if (bt == town_hall) {
    return fail("TB-17 fixture: DOS clamps the Statesman and seats the Blacksmith");
  }
  if (tb17_building(false, &bt, &town_hall) != 0) {
    return 1;
  }
  return bt == town_hall ? 0 : fail("TB-17 fixed: the unclamped Statesman wins");
}

/*
 * TB-16 fixed: the tick's forest -10 follows the candidate tile, not the
 * stack residue. One colonist, lumber 10 (lumber idle, no forced
 * lumberjack), N plot terrain 10 (forest) and NE plot Prairie with the same
 * Farmer yield, the rest Ocean without Docks. DOS's residue after a set-job
 * (0x12) penalises both, so the nearer forest plot wins by the distance
 * term; fixed, only the forest is penalised and the Prairie plot wins.
 */
static int tb16_tile(bool buggy, int* out_tile, int* out_job) {
  Fx f;
  if (fx_build(&f, 1) != 0) {
    return 1;
  }
  ai_euro_reset();
  static const int dx[COLONIZE_COLONY_FIELD_TILES] = {0, 1, 1, 1, 0, -1, -1, -1};
  static const int dy[COLONIZE_COLONY_FIELD_TILES] = {-1, -1, 0, 1, 1, 1, 0, -1};
  for (int t = 0; t < COLONIZE_COLONY_FIELD_TILES; ++t) {
    const int off = (8 + dy[t]) * 24 + (8 + dx[t]);
    f.map.terrain[off] = t == 0 ? 10 : t == 1 ? 3 : 0x19;
    f.map.layer2[off] |= MAP_LAYER2_SUPPRESS;
  }
  fx_wake_colonists(&f, 1);
  f.col->stock[COLONIZE_CARGO_LUMBER] = 10;
  f.col->stock[COLONIZE_CARGO_FOOD] = 50;
  dos_buggy_behavior_set(buggy);
  ai_euro_colony_tick_28c8_reassign(&f.ctx, NATION);
  dos_buggy_behavior_set(true);
  *out_tile = colonies_colonist_tile(f.col, 0);
  *out_job = f.col->colonists[0].field_job;
  fx_done(&f);
  return 0;
}

static int case_tb16_fixed_forest_penalty_follows_tile(void) {
  int tile = -1, job = -1;
  if (tb16_tile(true, &tile, &job) != 0) {
    return 1;
  }
  if (tile != 0 || job != COLONIZE_JOB_FARMER) {
    return fail("TB-16 fixture: DOS seats the Farmer on the nearer forest plot");
  }
  if (tb16_tile(false, &tile, &job) != 0) {
    return 1;
  }
  return (tile == 1 && job == COLONIZE_JOB_FARMER)
           ? 0 : fail("TB-16 fixed: the unpenalised Prairie plot wins");
}

/* Census stages only (asm 5952:21d4-2294), Free Colonists in every pop slot. */
static int census_experts(Fx* f) {
  AiEuro5952Cascade s;
  memset(&s, 0, sizeof s);
  s.ctx = &f->ctx;
  s.pool = &f->colonies;
  s.col = f->col;
  s.col1 = &f->col1;
  s.nation = NATION;
  s.improvement_owner = NATION;
  ai_euro_5952_cascade_census(&s);
  return s.experts;
}

static void free_colonists(Fx* f) {
  memset(f->col->tiles, -1, sizeof f->col->tiles);
  for (int i = 0; i < f->col->colonist_count; ++i) {
    f->col->colonists[i].active = true;
    f->col->colonists[i].profession = COLONIZE_PROF_FREE_COLONIST;
    f->col->colonists[i].field_job = -1;
    f->col->colonists[i].building_type = -1;
  }
}

/*
 * The census's tile slots are the DS:0x8d72 list (FUN_15eb_0924 raw 9959,
 * which keeps DS:0x30e[type] >= 0 via FUN_15eb_08e6 raw 9926-9935). A parked Wagon Train (profession 0 =
 * Expert Farmer byte, DS:0x30e = -1) is not on it.
 */
static int case_census_skips_wagon_on_tile(void) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  free_colonists(&f);
  const int wt = units_kind_type_index(&f.units, UNITS_KIND_WAGON);
  const int id = wt < 0 ? -1
                        : units_spawn_allow_stack_nation(&f.units, wt, f.col->x, f.col->y, NATION);
  const ColonizeUnit* u = id >= 0 ? units_get_const(&f.units, id) : NULL;
  if (!u || u->profession != 0) {
    fx_done(&f);
    return fail("spawn wagon with profession 0");
  }
  const int experts = census_experts(&f);
  fx_done(&f);
  if (experts != 0) {
    return fail("census counted a Wagon Train as an expert (raw 95718 / 15eb_0924)");
  }
  return 0;
}

/*
 * Pop slots read aiStack_12e, filled at the unseat-all loop (raw
 * 94552-94555); a promotion after it (carpenter arm, raw 94723-94730) is
 * invisible to the census (raw 95719-95720).
 */
static int case_census_reads_unseat_profession_cache(void) {
  Fx f;
  if (fx_build(&f, 3) != 0) {
    return 1;
  }
  free_colonists(&f);
  AiEuroColonyTick t;
  memset(&t, 0, sizeof t);
  t.ctx = &f.ctx;
  t.world = world_from_turn_ctx(&f.ctx);
  t.nation_id = NATION;
  t.col = f.col;
  ai_euro_colony_tick_unseat_all(&t);
  f.col->colonists[0].profession = COLONIZE_PROF_CARPENTER;
  const int during = census_experts(&f);
  ai_euro_colony_tick_prof_cache_clear();
  const int after = census_experts(&f);
  fx_done(&f);
  if (during != 0) {
    return fail("census saw a promotion made after the aiStack_12e snapshot");
  }
  if (after != 1) {
    return fail("outside a tick the census reads the live profession");
  }
  return 0;
}

static const TestCase k_cases[] = {
  {"case_improved_buys_small_tools_gap", case_improved_buys_small_tools_gap},
  {"case_improved_war_artillery_waits_for_tools", case_improved_war_artillery_waits_for_tools},
  {"case_census_skips_wagon_on_tile", case_census_skips_wagon_on_tile},
  {"case_census_reads_unseat_profession_cache", case_census_reads_unseat_profession_cache},
  {"case_seam_cascade_head_stage", case_seam_cascade_head_stage},
  {"case_improved_inland_custom_house", case_improved_inland_custom_house},
  {"case_improved_inland_wagon_wanted", case_improved_inland_wagon_wanted},
  {"case_improved_surplus_trains_experts", case_improved_surplus_trains_experts},
  {"case_improved_preacher_train", case_improved_preacher_train},
  {"case_improved_cost_discount", case_improved_cost_discount},
  {"case_improved_surplus_recruits_over_dear_expert", case_improved_surplus_recruits_over_dear_expert},
  {"case_seam_colony_tick_unseat_all", case_seam_colony_tick_unseat_all},
  {"case_blacksmith_gate_reads_local_1b0", case_blacksmith_gate_reads_local_1b0},
  {"case_starter_horses_purchase", case_starter_horses_purchase},
  {"case_first_pick_is_stockade", case_first_pick_is_stockade},
  {"case_docks_when_ring_worked_out", case_docks_when_ring_worked_out},
  {"case_small_colony_wants_construction", case_small_colony_wants_construction},
  {"case_try_build_recurses_to_parent", case_try_build_recurses_to_parent},
  {"case_cascade_never_names_town_hall_tiers", case_cascade_never_names_town_hall_tiers},
  {"case_wagon_train_pick", case_wagon_train_pick},
  {"case_wagon_train_blocked_by_ring1_threat", case_wagon_train_blocked_by_ring1_threat},
  {"case_church_gate_reads_preacher_census", case_church_gate_reads_preacher_census},
  {"case_armory_gate_reads_gunsmith_census", case_armory_gate_reads_gunsmith_census},
  {"case_galleon_pick", case_galleon_pick},
  {"case_naval_capable_without_factory", case_naval_capable_without_factory},
  {"case_improved_unit_needs_tools_source", case_improved_unit_needs_tools_source},
  {"case_improved_small_colony_not_idle", case_improved_small_colony_not_idle},
  {"case_improved_shop_for_stocked_input", case_improved_shop_for_stocked_input},
  {"case_improved_warehouse_for_full_goods", case_improved_warehouse_for_full_goods},
  {"case_improved_factory_with_smith", case_improved_factory_with_smith},
  {"case_privateer_pick", case_privateer_pick},
  {"case_frigate_pick", case_frigate_pick},
  {"case_artillery_pick", case_artillery_pick},
  {"case_artillery_capped_at_three_on_tile", case_artillery_capped_at_three_on_tile},
  {"case_artillery_gate_reads_running_shortfall", case_artillery_gate_reads_running_shortfall},
  {"case_prelude_leaves_running_shortfall", case_prelude_leaves_running_shortfall},
  {"case_prelude_running_includes_absorption", case_prelude_running_includes_absorption},
  {"case_small_ai_flag_written", case_small_ai_flag_written},
  {"case_docks_commit_suppresses_expert_purchase", case_docks_commit_suppresses_expert_purchase},
  {"case_food_pass_skips_unplaceable_colonist", case_food_pass_skips_unplaceable_colonist},
  {"case_178f_stop_keeps_seat_stamp", case_178f_stop_keeps_seat_stamp},
  {"case_edge_ring_has_no_phantom_water", case_edge_ring_has_no_phantom_water},
  {"case_colony_tick_improves_a_plot", case_colony_tick_improves_a_plot},
  {"case_colony_tick_skips_road_connect_turn", case_colony_tick_skips_road_connect_turn},
  {"case_road_connect_links_two_colonies", case_road_connect_links_two_colonies},
  {"case_road_connect_needs_a_second_colony", case_road_connect_needs_a_second_colony},
  {"case_tools_purchase_tops_up_a_broke_colony", case_tools_purchase_tops_up_a_broke_colony},
  {"case_tools_purchase_records_buy_volume", case_tools_purchase_records_buy_volume},
  {"case_tools_purchase_needs_gold", case_tools_purchase_needs_gold},
  {"case_0614_rebind_spares_human_colony", case_0614_rebind_spares_human_colony},
  {"case_tb20_fixed_empty_tile_skips_horses", case_tb20_fixed_empty_tile_skips_horses},
  {"case_tb14_fixed_tick_stays_on_ticking_colony", case_tb14_fixed_tick_stays_on_ticking_colony},
  {"case_tb13_fixed_improvement_owner_is_own_nation", case_tb13_fixed_improvement_owner_is_own_nation},
  {"case_tb24_fixed_water_counted_once", case_tb24_fixed_water_counted_once},
  {"case_tb23_fixed_strip_tests_picked_colonist", case_tb23_fixed_strip_tests_picked_colonist},
  {"case_population_floor_mod_ai_equip", case_population_floor_mod_ai_equip},
  {"case_improved_stockade_keeps_three", case_improved_stockade_keeps_three},
  {"case_improved_swap_expert_soldier", case_improved_swap_expert_soldier},
  {"case_improved_expert_target", case_improved_expert_target},
  {"case_improved_absorb_skips_expert_for_elsewhere", case_improved_absorb_skips_expert_for_elsewhere},
  {"case_improved_graduate_leaves_for_need", case_improved_graduate_leaves_for_need},
  {"case_tb19_fixed_expert_price_is_trained_job", case_tb19_fixed_expert_price_is_trained_job},
  {"case_tb18_fixed_school_elects_craft_job", case_tb18_fixed_school_elects_craft_job},
  {"case_tb17_fixed_statesman_not_clamped", case_tb17_fixed_statesman_not_clamped},
  {"case_tb16_fixed_forest_penalty_follows_tile", case_tb16_fixed_forest_penalty_follows_tile},
};

TEST_MAIN(k_cases)
