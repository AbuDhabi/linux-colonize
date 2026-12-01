/*
 * FUN_5952_035e musket-surplus bank, raw 94362-94367 (port_bugs.md #914).
 *
 * The arm runs at the tail of the colony tick's build-preference block:
 *   if (local_76 == 0 && 199 < +0xb8 && nation[+0x49] < 0x14) {
 *     nation[+0x49]++; +0xb8 -= 0x32;
 *   }
 * It is driven here through ai_euro_5952_absorb_equip (ai_euro_internal.h),
 * the frame that owns local_76 (`labor_running`) and calls the block.
 */
#include "core/ai_euro.h"
#include "core/ai_euro_internal.h"
#include "core/assets.h"
#include "core/col1_save.h"
#include "core/colony.h"
#include "core/dos_rng.h"
#include "core/map.h"
#include "core/mods.h"
#include "core/pioneer_plan.h"
#include "core/turn.h"
#include "core/units.h"

#include <string.h>

#define TEST_NAME "unit_ai_euro_goals_bank"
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
  ColonizeDosRng rng;
  uint32_t turn;
  ColonizeColony* col;
} Fx;

static int fx_build(Fx* f) {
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
  for (size_t i = 0; i < f->map.tile_count; ++i) {
    f->map.layer3[i] = 0xf1; /* owner none, continent 1 */
  }
  col1_save_init(&f->col1);
  for (int i = 0; i < 4; ++i) {
    f->col1.player[i].control = (i == NATION) ? 1 : 0;
  }
  f->col1.head.turn = 100;
  f->col1.head.year = 1600;
  f->col1.head.difficulty = 2;
  dos_rng_seed(&f->rng, 12345u);
  /* pop 3: under the `equip_pop > 10` gate, so local_90 stays 0 and the
   * equip arm cannot eject a colonist and spend the muskets under test. */
  f->col = fx_colony_add(&f->colonies, NATION, 8, 8, 3);
  f->col->ai_flags = 0;
  f->turn = f->col1.head.turn;
  f->ctx.turn_number = &f->turn;
  f->ctx.units = &f->units;
  f->ctx.colonies = &f->colonies;
  f->ctx.map = &f->map;
  f->ctx.col1 = &f->col1;
  f->ctx.col1_ok = true;
  f->ctx.rng = &f->rng;
  f->ctx.human_nation = 0;
  ai_euro_5952_set_ring1_threat(f->col->id, 0);
  memset(ai_euro_s_5d04_hire_scratch, 0, sizeof ai_euro_s_5d04_hire_scratch);
  return 0;
}

static void fx_done(Fx* f) {
  fx_map_free(&f->map);
  assets_msg_free(&f->names);
}

static int run_tick(Fx* f, int labor_running) {
  ai_euro_5952_absorb_equip(&f->ctx, NATION, f->col, &labor_running);
  return labor_running;
}

/* raw 94362-94367: 250 muskets, no garrison shortfall, empty bank. */
static int case_surplus_banks_one_lot(void) {
  Fx f;
  if (fx_build(&f) != 0) {
    return 1;
  }
  f.col->stock[COLONIZE_CARGO_MUSKETS] = 250;
  (void)run_tick(&f, 0);
  int rc = 0;
  if (f.col1.nation[NATION].musket_bank_lots != 1) {
    rc = fail("bank not credited");
  }
  if (f.col->stock[COLONIZE_CARGO_MUSKETS] != 200) {
    rc = fail("muskets not debited by 50");
  }
  fx_done(&f);
  return rc;
}

/* `local_76 == 0` gate: a colony short of hands keeps its muskets. */
static int case_garrison_need_blocks_bank(void) {
  Fx f;
  if (fx_build(&f) != 0) {
    return 1;
  }
  f.col->stock[COLONIZE_CARGO_MUSKETS] = 250;
  (void)run_tick(&f, 1);
  int rc = 0;
  if (f.col1.nation[NATION].musket_bank_lots != 0) {
    rc = fail("bank credited despite labor shortfall");
  }
  if (f.col->stock[COLONIZE_CARGO_MUSKETS] != 250) {
    rc = fail("muskets debited despite labor shortfall");
  }
  fx_done(&f);
  return rc;
}

/* `nation[+0x49] < 0x14` cap. */
static int case_full_bank_blocks(void) {
  Fx f;
  if (fx_build(&f) != 0) {
    return 1;
  }
  f.col->stock[COLONIZE_CARGO_MUSKETS] = 250;
  f.col1.nation[NATION].musket_bank_lots = 20;
  (void)run_tick(&f, 0);
  int rc = 0;
  if (f.col1.nation[NATION].musket_bank_lots != 20) {
    rc = fail("bank grew past 0x14");
  }
  if (f.col->stock[COLONIZE_CARGO_MUSKETS] != 250) {
    rc = fail("muskets debited with a full bank");
  }
  fx_done(&f);
  return rc;
}

/* `199 < +0xb8` gate is strict. */
static int case_exactly_199_blocks(void) {
  Fx f;
  if (fx_build(&f) != 0) {
    return 1;
  }
  f.col->stock[COLONIZE_CARGO_MUSKETS] = 199;
  (void)run_tick(&f, 0);
  int rc = 0;
  if (f.col1.nation[NATION].musket_bank_lots != 0) {
    rc = fail("bank credited at 199 muskets");
  }
  if (f.col->stock[COLONIZE_CARGO_MUSKETS] != 199) {
    rc = fail("muskets debited at 199");
  }
  fx_done(&f);
  return rc;
}

/* port_bugs.md #1642: DS:0x8d72 (FUN_15eb_09c0 over 1427_005c/004a) is the
 * x/y tile chain, so a docked ship's sentried rider is in it, and the
 * Colonist case takes him in: FUN_15eb_1068's outside slot (FUN_15eb_0924)
 * ends in FUN_1427_0824, which in DOS is the whole unboard. */
static int case_absorb_takes_docked_rider(void) {
  Fx f;
  if (fx_build(&f) != 0) {
    return 1;
  }
  int rc = 0;
  const int ship_t = units_kind_type_index(&f.units, UNITS_KIND_CARAVEL);
  const int col_t = units_kind_type_index(&f.units, UNITS_KIND_COLONIST);
  const int ship_id = units_spawn_allow_stack(&f.units, ship_t, 8, 8);
  const int pax_id = units_spawn_allow_stack(&f.units, col_t, 8, 8);
  ColonizeUnit* ship = units_get(&f.units, ship_id);
  ColonizeUnit* pax = units_get(&f.units, pax_id);
  if (!ship || !pax) {
    fx_done(&f);
    return fail("spawn ship / rider");
  }
  ship->nation_id = NATION;
  pax->nation_id = NATION;
  if (!units_board_stacked_restore(&f.units, pax_id, ship_id) || pax->aboard_ship_id != ship_id) {
    fx_done(&f);
    return fail("board rider");
  }
  int ids[8];
  if (ai_euro_5952_tile_stack(&f.ctx, f.col, ids, 8) != 1 || ids[0] != pax_id) {
    rc = fail("the 8d72 list must hold the rider and not the hull");
  }
  f.col->ai_flags = COLONIZE_COLONY_AI_NEEDS_COLONISTS;
  (void)run_tick(&f, 0);
  if ((int)f.col->population != 4) {
    rc = fail("the docked rider must be absorbed");
  }
  if (units_get(&f.units, pax_id) || ship->cargo_count != 0 || !units_get(&f.units, ship_id)) {
    rc = fail("absorption must take the rider out of the hold and keep the ship");
  }
  fx_done(&f);
  return rc;
}

/* #1897: a colony banking hammers with no project waits on 100 tools; an
 * open Pioneer job equips no Pioneer from them, only from tools past them. */
static int pioneer_case(int tools, bool want_pioneer) {
  Fx f;
  if (fx_build(&f) != 0) {
    return 1;
  }
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  f.col->building_in_production = -1;
  f.col->hammers = 150;
  f.col->stock[COLONIZE_CARGO_TOOLS] = (int16_t)tools;
  for (int i = 0; i < f.col->colonist_count; ++i) {
    f.col->colonists[i].active = true; /* the eject refuses an inactive slot */
  }
  ai_euro_pjob_reset();
  ai_euro_pjob_post(NATION, 9, 9, PIONEER_PLAN_ROAD);
  (void)run_tick(&f, 0);
  const int pioneer_t = units_kind_type_index(&f.units, UNITS_KIND_PIONEER);
  int pioneers = 0;
  int slot = 0;
  for (const ColonizeUnit* u; (u = units_next_on_tile(&f.units, 8, 8, &slot)) != NULL;) {
    pioneers += u->type_index == pioneer_t ? 1 : 0;
  }
  int rc = 0;
  if ((pioneers > 0) != want_pioneer) {
    rc = fail(want_pioneer ? "no Pioneer from spare tools" : "Pioneer equipped from the build's tools");
  }
  if (!want_pioneer && f.col->stock[COLONIZE_CARGO_TOOLS] != tools) {
    rc = fail("the build's tools were spent");
  }
  ai_euro_pjob_reset();
  mods_campaign_set(0);
  fx_done(&f);
  return rc;
}

static int case_improved_build_tools_kept(void) {
  return pioneer_case(100, false);
}

static int case_improved_spare_tools_equip(void) {
  return pioneer_case(200, true);
}

/* #1897: a short coastal colony stops counting once a hull carries its
 * 100 tools, so a fleet in Europe does not buy a second lot for it. */
static int case_improved_tools_aboard_cover_short(void) {
  Fx f;
  if (fx_build(&f) != 0) {
    return 1;
  }
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  f.col->colony_flags |= COLONIZE_COLONY_FLAG_COASTAL;
  f.col->hammers = 150;
  int rc = 0;
  if (ai_euro_tools_short_colonies(&f.ctx, NATION) != 1) {
    rc = fail("no-project colony with 150 hammers not short of tools");
  }
  const int ship_t = units_kind_type_index(&f.units, UNITS_KIND_MERCHANTMAN);
  ColonizeUnit* ship = units_get(&f.units, units_spawn_allow_stack(&f.units, ship_t, 9, 9));
  if (!ship) {
    rc = fail("spawn Merchantman");
  } else {
    ship->nation_id = NATION;
    (void)units_load_goods(&f.units, ship->id, COLONIZE_CARGO_TOOLS, 100);
    if (ai_euro_tools_short_colonies(&f.ctx, NATION) != 0) {
      rc = fail("tools aboard a hull not counted against the shortfall");
    }
  }
  mods_campaign_set(0);
  fx_done(&f);
  return rc;
}

/* #1924: a coastal colony short of defenders' muskets stops counting once
 * a hull carries 50 for it. */
static int case_improved_muskets_aboard_cover_short(void) {
  Fx f;
  if (fx_build(&f) != 0) {
    return 1;
  }
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  f.col->colony_flags |= COLONIZE_COLONY_FLAG_COASTAL;
  f.col->ai_flags = COLONIZE_COLONY_AI_SHORT_DEFENDERS;
  f.col->stock[COLONIZE_CARGO_MUSKETS] = 10;
  int rc = 0;
  if (ai_euro_muskets_short_colonies(&f.ctx, NATION) != 1) {
    rc = fail("colony short of defenders with 10 muskets not counted");
  }
  const int ship_t = units_kind_type_index(&f.units, UNITS_KIND_MERCHANTMAN);
  ColonizeUnit* ship = units_get(&f.units, units_spawn_allow_stack(&f.units, ship_t, 9, 9));
  if (!ship) {
    rc = fail("spawn Merchantman");
  } else {
    ship->nation_id = NATION;
    (void)units_load_goods(&f.units, ship->id, COLONIZE_CARGO_MUSKETS, 50);
    if (ai_euro_muskets_short_colonies(&f.ctx, NATION) != 0) {
      rc = fail("muskets aboard a hull not counted against the shortfall");
    }
  }
  mods_campaign_set(0);
  fx_done(&f);
  return rc;
}

/* #1972: a quiet improved colony with no horses and food to breed two a
 * turn stands its Dragoon down to a Soldier and banks his 50 horses; with
 * no food to spare it keeps him mounted. */
static int case_improved_dismount_to_breed(void) {
  Fx f;
  if (fx_build(&f) != 0) {
    return 1;
  }
  mods_campaign_set(1u << MOD_AI_IMPROVEMENTS);
  const int drag_t = units_kind_type_index(&f.units, UNITS_KIND_DRAGOON);
  ColonizeUnit* d = units_get(&f.units, units_spawn_allow_stack(&f.units, drag_t, 8, 8));
  int rc = 0;
  if (!d) {
    rc = fail("spawn Dragoon");
  } else {
    d->nation_id = NATION;
    d->horses = UNITS_EQUIP_HORSES;
    d->muskets = UNITS_EQUIP_MUSKETS;
    const ColonizeWorld w = world_from_turn_ctx(&f.ctx);
    for (int s = 0; s < 3; ++s) {
      f.col->colonists[s].active = true;
      (void)colonies_assign_field_w(&w, f.col->id, s, colonies_field_tile_index(s - 1, -1), COLONIZE_JOB_FARMER);
    }
    (void)run_tick(&f, 0);
    if (units_type_kind(units_type(&f.units, d->type_index)) != UNITS_KIND_SOLDIER ||
        f.col->stock[COLONIZE_CARGO_HORSES] != UNITS_EQUIP_HORSES) {
      fprintf(stderr, "dismount: kind %d horses %d\n", units_type_kind(units_type(&f.units, d->type_index)),
              f.col->stock[COLONIZE_CARGO_HORSES]);
      rc = fail("fed quiet colony kept its Dragoon mounted");
    }
  }
  mods_campaign_set(0);
  fx_done(&f);
  return rc;
}

static const TestCase k_cases[] = {
  {"case_improved_dismount_to_breed", case_improved_dismount_to_breed},
  {"case_improved_muskets_aboard_cover_short", case_improved_muskets_aboard_cover_short},
  {"case_improved_tools_aboard_cover_short", case_improved_tools_aboard_cover_short},
  {"case_improved_build_tools_kept", case_improved_build_tools_kept},
  {"case_improved_spare_tools_equip", case_improved_spare_tools_equip},
  {"case_absorb_takes_docked_rider", case_absorb_takes_docked_rider},
  {"case_surplus_banks_one_lot", case_surplus_banks_one_lot},
  {"case_garrison_need_blocks_bank", case_garrison_need_blocks_bank},
  {"case_full_bank_blocks", case_full_bank_blocks},
  {"case_exactly_199_blocks", case_exactly_199_blocks},
};

TEST_MAIN(k_cases)
