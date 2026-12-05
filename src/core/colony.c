#include "core/colony.h"

/*
 * Sections:
 *  - Map icons, fortification tier & colony lookup/fog queries (colonies_settlement_icon .. colonies_reveal_founded_w)
 *  - Pool init & building/name catalog loading (colonies_init .. colonies_building_type)
 *  - Founding site checks & Indian land purchase/claim (colonies_can_found .. colonies_found_with_indian_land_w)
 *  - Occupancy map, colony founding & col1 tile bookkeeping (colonies_set_occupancy_map .. colonies_found)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/ai_popup.h"
#include "core/ai_euro.h"
#include "core/assets.h"
#include "core/col1_save.h"
#include "core/dos_rng.h"
#include "core/founding_fathers.h"
#include "core/ai_diplo.h"
#include "core/popup_msg.h"
#include "core/reports.h"
#include "core/reports_names.h"
#include "core/colony_production.h"
#include "core/colony_yield.h"
#include "core/europe.h"
#include "core/mods.h"
#include "core/ss.h"
#include "core/strutil.h"
#include "core/units_cargo.h"
#include "platform/diagnostics.h"

#include "core/colony_internal.h"

/* ICONS.SS #0–3: European colonies by fortification (none / stockade / fort / fortress). */
#define COLONY_MAP_ICON_STOCKADE 0
#define COLONY_MAP_ICON_FORT 1
#define COLONY_MAP_ICON_FORTRESS 2
#define COLONY_MAP_ICON_NONE 3

/* ===================== Map icons, fortification tier & colony lookup/fog queries (colonies_settlement_icon .. colonies_reveal_founded_w) ===================== */
/*
 * FUN_15eb_038e(0/1/2) = FUN_15eb_035e: one literal bit test per tier
 * (Stockade / Fort / Fortress, building records 0/1/2). The completion writer
 * FUN_15eb_1030(idx, 1) only ORs a bit in and never clears the tier below, and
 * FUN_15eb_3650 refuses an upgrade without its predecessor, so a grown colony
 * reads 1 / 3 / 7. A lone upper bit only follows a raid burn of a lower tier
 * (FUN_5fef_0f14), and every DOS probe then reads the bits as they are — no
 * "Fortress implies Fort" fold anywhere.
 */
unsigned colonies_fort_bits(const ColonizeColonyPool* pool, const ColonizeColony* c) {
  if (!pool || !c) {
    return 0;
  }
  static const ColonizeBuildingRow rows[3] = {
    COLONY_BUILDING_STOCKADE, COLONY_BUILDING_FORT, COLONY_BUILDING_FORTRESS
  };
  unsigned bits = 0;
  for (int i = 0; i < 3; ++i) {
    const int b = colonies_building_row(pool, rows[i]);
    if (b >= 0 && b < COLONIZE_BUILDING_TYPES_MAX && c->has_building[b]) {
      bits |= 1u << i;
    }
  }
  return bits;
}

int colonies_settlement_icon(const ColonizeColonyPool* pool, const ColonizeColony* c) {
  const unsigned bits = colonies_fort_bits(pool, c);
  return (bits & COLONY_FORT_BIT_FORTRESS) ? COLONY_MAP_ICON_FORTRESS
         : (bits & COLONY_FORT_BIT_FORT)   ? COLONY_MAP_ICON_FORT
         : (bits & COLONY_FORT_BIT_STOCKADE) ? COLONY_MAP_ICON_STOCKADE
                                             : COLONY_MAP_ICON_NONE;
}

/* File-local since the 2026-09-14 duplication pass (audit CO-29): the only
 * caller is colonies_fog_snapshot below. */
/* Names as loaded, by row — the only place a building name can be matched. */
char colony_building_row_names[COLONIZE_BUILDING_TYPES_MAX][40];
int colony_building_row_name_count = 0;
/* MOD_TOWN_HALL_TIERS: NAMES @MODBUILDING rows 0/1 = names of rows 10/11. */
static char colony_building_mod_names[2][40];

static int colonies_fortification_tier(const ColonizeColonyPool* pool, const ColonizeColony* c) {
  switch (colonies_settlement_icon(pool, c)) {
    case COLONY_MAP_ICON_FORTRESS:
      return 3;
    case COLONY_MAP_ICON_FORT:
      return 2;
    case COLONY_MAP_ICON_STOCKADE:
      return 1;
    default:
      return 0;
  }
}

/*
 * Also DOS's per-nation settlement byte `nation + 0x9298` (written raw 58030,
 * decremented raw 58154; the Build handler refuses at 0x26 == 38, asm
 * 0x22595): the port recounts the pool, the same quantity by construction.
 * port_bugs.md #681.
 */
int colonies_count_for_nation(const ColonizeColonyPool* pool, int nation) {
  if (!pool) {
    return 0;
  }
  int n = 0;
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &pool->colonies[i];
    if (c->active && c->nation_id == nation) {
      n++;
    }
  }
  return n;
}

/*
 * Pool-bound walk, not `colony_count`-bound: colonies_abandon zeroes a slot
 * in place, so the array has holes and the live colonies are not a prefix.
 */
const ColonizeColony* colonies_find_at_xy(const ColonizeColonyPool* pool, int x, int y) {
  if (!pool) {
    return NULL;
  }
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &pool->colonies[i];
    if (c->active && c->x == x && c->y == y) {
      return c;
    }
  }
  return NULL;
}

void colonies_fog_snapshot(ColonizeColonyPool* pool, int colony_id, int nation_id) {
  ColonizeColony* c = colonies_get_mut(pool, colony_id);
  if (!c || !c->active || nation_id < 0 || nation_id > 3) {
    return;
  }
  c->pop_on_map[nation_id] = (uint8_t)(c->population > 255 ? 255 : (c->population < 0 ? 0 : c->population));
  c->fort_on_map[nation_id] = (uint8_t)colonies_fortification_tier(pool, c);
}

bool colonies_known_to(const ColonizeColony* c, int nation_id, bool show_entire_map) {
  if (!c || nation_id < 0 || nation_id > 3) {
    return true;
  }
  return c->nation_id == nation_id || show_entire_map || c->pop_on_map[nation_id] != 0;
}

/* FUN_13f1_00a6 proper: the ±5 sweep for one nation around one colony. */
static void colonies_reveal_ring5(
  ColonizeWorldMap* map,
  ColonizeColonyPool* pool,
  const ColonizeColony* c,
  int nation
) {
  for (int y = c->y - 5; y <= c->y + 5; ++y) {
    for (int x = c->x - 5; x <= c->x + 5; ++x) {
      if (!map_coords_inset(map, x, y)) {
        continue;
      }
      map_reveal_tile(map, x, y, nation);
      const int other = colonies_id_at(pool, x, y);
      ColonizeColony* oc = colonies_get_mut(pool, other);
      if (oc && oc->active && oc->pop_on_map[nation] == 0) {
        oc->pop_on_map[nation] = 1;
        oc->fort_on_map[nation] = 0;
      }
    }
  }
}

void colonies_reveal_all_for_nation(
  ColonizeWorldMap* map,
  ColonizeColonyPool* pool,
  int nation_id
) {
  if (!map || !pool || nation_id < 0 || nation_id > 3) {
    return;
  }
  /*
   * DOS FUN_4345_0342 (viceroy_unpacked.c 73155-73159), the FF-apply case
   * `param_2 == 6` (Coronado): `for i in 0..colony_count: FUN_281f_09e6(i);
   * FUN_281f_07aa(i, nation)` — the loop has NO owner test, so every colony
   * on the board (any nation's) gets the FUN_13f1_00a6 ±5 sweep.
   */
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &pool->colonies[i];
    if (!c->active) {
      continue;
    }
    colonies_reveal_ring5(map, pool, c, nation_id);
  }
}

void colonies_reveal_founded_w(
  const ColonizeWorld* w,
  int colony_id
) {
  ColonizeWorldMap* map = w->map;
  ColonizeColonyPool* pool = w->colonies;
  const ColonizeCol1Save* col1 = w->col1;

  const ColonizeColony* c = colonies_get(pool, colony_id);
  if (!map || !col1 || !c || !c->active || c->nation_id < 0 || c->nation_id > 3) {
    return;
  }
  /*
   * FUN_364b_1ba8 raw 58118-58124: `for n in 0..3: if FUN_15eb_3960(n, 6) then
   * FUN_13f1_00a6(new_colony, n)`. Gated on Coronado per nation — every
   * Coronado owner sees around the new colony, not just its founder.
   */
  for (int nation = 0; nation < 4; ++nation) {
    const int byte_i = FF_FRANCISCO_CORONADO / 8;
    const int bit_i = FF_FRANCISCO_CORONADO % 8;
    if (((col1->nation[nation].founding_fathers[byte_i] >> bit_i) & 1) == 0) {
      continue;
    }
    colonies_reveal_ring5(map, pool, c, nation);
  }
}


/* ===================== Pool init & building/name catalog loading (colonies_init .. colonies_building_type) ===================== */
static bool s_unlimited;

void colonies_set_unlimited(bool on) {
  s_unlimited = on;
}

int colonies_cap(void) {
  return s_unlimited ? COLONIZE_COLONIES_MAX : COLONIZE_COLONIES_DOS_MAX;
}

void colonies_init(ColonizeColonyPool* pool) {
  if (!pool) {
    return;
  }
  memset(pool, 0, sizeof(*pool));
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    for (int t = 0; t < COLONIZE_COLONY_FIELD_TILES_MAX; ++t) {
      pool->colonies[i].tiles[t] = -1;
    }
    pool->colonies[i].specialty_cargo = 0xff; /* Col1 +0x8d none */
  }
}

/* Append one COLONY.TXT-format file's names to each nation's list. */
static void colonies_append_names(ColonizeColonyPool* pool, FILE* f) {
  char line[128];
  int section = -1; /* 0 English, 1 French, 2 Spanish, 3 Dutch */
  while (fgets(line, sizeof(line), f)) {
    str_trim(line);
    if (line[0] == '@') {
      if (strncmp(line + 1, "ENGLISH", 7) == 0) {
        section = 0;
      } else if (strncmp(line + 1, "FRENCH", 6) == 0) {
        section = 1;
      } else if (strncmp(line + 1, "SPANISH", 7) == 0) {
        section = 2;
      } else if (strncmp(line + 1, "DUTCH", 5) == 0) {
        section = 3;
      } else {
        section = -1; /* @STOP or unknown */
      }
      continue;
    }
    if (section < 0 || section > 3) {
      continue;
    }
    if (line[0] == '\0' || line[0] == ';') {
      continue;
    }
    /* Lines may have a year suffix: "Jamestown,1607" — strip it. */
    char* comma = strchr(line, ',');
    if (comma) {
      *comma = '\0';
    }
    str_trim(line);
    if (line[0] == '\0') {
      continue;
    }
    if (pool->name_count[section] >= COLONIZE_COLONY_NAMES_MAX) {
      continue;
    }
    str_copy_trunc(
      pool->names[section][pool->name_count[section]], COLONIZE_COLONY_NAME_MAX, line
    );
    pool->name_count[section]++;
  }
}

bool colonies_load_names(ColonizeColonyPool* pool, const char* colony_txt_path) {
  if (!pool || !colony_txt_path) {
    return false;
  }
  for (int n = 0; n < 4; ++n) {
    pool->name_count[n] = 0;
    pool->name_next[n] = 0;
  }

  FILE* f = fopen(colony_txt_path, "r");
  if (!f) {
    diag_warn("Cannot open %s for colony names", colony_txt_path);
    return false;
  }
  colonies_append_names(pool, f);
  fclose(f);
  /* Port-only (not DOS): data/mods/COLONY.TXT extends each nation's list, so
   * a nation that used up the stock names does not repeat its first one. */
  char mod_path[1200];
  if (assets_mod_data_path("COLONY.TXT", mod_path, sizeof(mod_path))) {
    FILE* mf = fopen(mod_path, "r");
    if (mf) {
      colonies_append_names(pool, mf);
      fclose(mf);
    }
  }
  diag_info(
    "Loaded colony names EN=%d FR=%d SP=%d DU=%d from %s",
    pool->name_count[0],
    pool->name_count[1],
    pool->name_count[2],
    pool->name_count[3],
    colony_txt_path
  );
  return pool->name_count[0] > 0 || pool->name_count[1] > 0 || pool->name_count[2] > 0 ||
         pool->name_count[3] > 0;
}

bool colonies_load_buildings(ColonizeColonyPool* pool, const ColonizeMsgCatalog* names) {
  if (!pool || !names) {
    return false;
  }
  pool->building_type_count = 0;

  const ColonizeMsgSection* section = assets_msg_find(names, "BUILDING");
  if (!section) {
    diag_warn("NAMES.TXT missing @BUILDING section.");
    return false;
  }

  for (int i = 0; i < section->line_count && pool->building_type_count < COLONIZE_BUILDING_TYPES_MAX; ++i) {
    char line[COLONIZE_MSG_LINE_LEN];
    snprintf(line, sizeof(line), "%s", section->lines[i]);
    const char* p = str_split_name_row(line);
    if (!p || line[0] == '\0') {
      continue;
    }
    int hammers = 0;
    int tools_cost = 0;
    int size = 0;
    int min_pop = 0;
    int upkeep = 0;
    /* NAMES.TXT: name, cost, tools(*10), size, min_colony, upkeep */
    sscanf(p, " %d , %d , %d , %d , %d", &hammers, &tools_cost, &size, &min_pop, &upkeep);

    ColonizeBuildingType* t = &pool->building_types[pool->building_type_count++];
    t->row_plus1 = pool->building_type_count; /* @BUILDING row = identity */
    str_copy_trunc(t->name, sizeof(t->name), line);
    /* Remember the catalog's own spelling for colonies_building_row_name. */
    str_copy_trunc(
      colony_building_row_names[pool->building_type_count - 1],
      sizeof(colony_building_row_names[0]),
      t->name
    );
    colony_building_row_name_count = pool->building_type_count;
    t->hammers = hammers;
    /* NAMES.TXT tools(*10): file stores tens of tools (2 → 20 tools). */
    t->tools_cost = tools_cost * 10;
    t->min_population = min_pop;
    t->size_class = size;
    t->upkeep = upkeep;
  }

  /* MOD_TOWN_HALL_TIERS (not DOS): mod names of rows 10/11 from the mod-only
   * @MODBUILDING section (data/mods/NAMES.TXT). Loaded always; read only while
   * the mod is on. The stock t->name stays "Town Hall". */
  memset(colony_building_mod_names, 0, sizeof(colony_building_mod_names));
  const ColonizeMsgSection* mod = assets_msg_find(names, "MODBUILDING");
  for (int i = 0; mod && i < mod->line_count && i < 2; ++i) {
    str_copy_trunc(colony_building_mod_names[i], sizeof(colony_building_mod_names[0]), mod->lines[i]);
  }

  diag_info("Loaded %d building types from NAMES.TXT @BUILDING", pool->building_type_count);
  return pool->building_type_count > 0;
}

const char* colonies_building_mod_name(int row) {
  if (!mods_on(MOD_TOWN_HALL_TIERS) || row < COLONY_BUILDING_TOWN_HALL_2 ||
      row > COLONY_BUILDING_TOWN_HALL_3) {
    return NULL;
  }
  const char* s = colony_building_mod_names[row - COLONY_BUILDING_TOWN_HALL_2];
  return s[0] ? s : NULL;
}

const char* colonies_building_name(const ColonizeColonyPool* pool, int type_index) {
  const ColonizeBuildingType* bt = colonies_building_type(pool, type_index);
  if (!bt) {
    return "";
  }
  const char* m = colonies_building_mod_name(colonies_building_type_row(pool, type_index));
  return m ? m : bt->name;
}

static ColoniesBuildingNameRowResolver g_building_name_row_resolver = NULL;
ColoniesBuildingRowNameResolver colony_building_row_name_resolver = NULL;

void colonies_set_building_row_name_resolver(ColoniesBuildingRowNameResolver fn) {
  colony_building_row_name_resolver = fn;
}

void colonies_set_building_name_row_resolver(ColoniesBuildingNameRowResolver fn) {
  g_building_name_row_resolver = fn;
}

bool colonies_has_building_row(
  const ColonizeColonyPool* pool, const ColonizeColony* col, ColonizeBuildingRow row
) {
  if (!pool || !col) {
    return false;
  }
  const int idx = colonies_building_row(pool, row);
  return idx >= 0 && idx < COLONIZE_BUILDING_TYPES_MAX && col->has_building[idx];
}

int colonies_building_type_row(const ColonizeColonyPool* pool, int type_index) {
  if (!pool || type_index < 0 || type_index >= pool->building_type_count) {
    return -1;
  }
  const ColonizeBuildingType* t = &pool->building_types[type_index];
  if (t->row_plus1 > 0) {
    return t->row_plus1 - 1;
  }
  return g_building_name_row_resolver ? g_building_name_row_resolver(t->name) : -1;
}

/*
 * port_bugs.md (starvation_bug.SAV): the Col1 occupation byte is the DOS @JOB id,
 * never the port's building-type index (the import side could not map that,
 * so building workers came back unassigned after a round-trip).
 */
int colonies_colonist_occupation_job(const ColonizeColonyPool* pool, const ColonizeColonist* c) {
  if (c->field_job >= 0 && c->field_job < COLONIZE_FIELD_JOB_COUNT) {
    return c->field_job;
  }
  if (c->building_type < 0 || c->building_type >= COLONIZE_BUILDING_TYPES_MAX) {
    if (c->idle_job1 != 0) {
      return (int)c->idle_job1 - 1; /* the DOS occupation whose building is missing */
    }
    return 0x12; /* unseated: DOS's idle join is FUN_15eb_1068(slot, 0x12) */
  }
  const int row = colonies_building_type_row(pool, c->building_type);
  int occ = UNITS_JOB_COLONIST;
  switch (row) {
    case COLONY_BUILDING_CARPENTERS_SHOP:
    case COLONY_BUILDING_LUMBER_MILL:
      occ = 13;
      break;
    case COLONY_BUILDING_RUM_DISTILLERS_HOUSE:
    case COLONY_BUILDING_RUM_DISTILLERY:
    case COLONY_BUILDING_RUM_FACTORY:
      occ = 9;
      break;
    case COLONY_BUILDING_TOBACCONISTS_HOUSE:
    case COLONY_BUILDING_TOBACCONISTS_SHOP:
    case COLONY_BUILDING_CIGAR_FACTORY:
      occ = 10;
      break;
    case COLONY_BUILDING_WEAVERS_HOUSE:
    case COLONY_BUILDING_WEAVERS_SHOP:
    case COLONY_BUILDING_TEXTILE_MILL:
      occ = 11;
      break;
    case COLONY_BUILDING_FUR_TRADERS_HOUSE:
    case COLONY_BUILDING_FUR_TRADING_POST:
    case COLONY_BUILDING_FUR_FACTORY:
      occ = 12;
      break;
    case COLONY_BUILDING_BLACKSMITHS_HOUSE:
    case COLONY_BUILDING_BLACKSMITHS_SHOP:
    case COLONY_BUILDING_IRON_WORKS:
      occ = 14;
      break;
    case COLONY_BUILDING_ARMORY:
    case COLONY_BUILDING_MAGAZINE:
    case COLONY_BUILDING_ARSENAL:
      occ = 15;
      break;
    case COLONY_BUILDING_CHURCH:
    case COLONY_BUILDING_CATHEDRAL:
      occ = 16;
      break;
    case COLONY_BUILDING_TOWN_HALL:
    case COLONY_BUILDING_TOWN_HALL_2:
    case COLONY_BUILDING_TOWN_HALL_3:
      occ = 17;
      break;
    case COLONY_BUILDING_SCHOOLHOUSE:
    case COLONY_BUILDING_COLLEGE:
    case COLONY_BUILDING_UNIVERSITY:
      occ = 18;
      break;
    default:
      break;
  }
  return occ;
}

void colonies_colonist_tail_stash(const ColonizeColonyPool* pool, ColonizeColony* col) {
  const int last = col->colonist_count - 1;
  if (last < 0 || last >= COLONIZE_COLONY_POP_MAX) {
    return;
  }
  const ColonizeColonist* c = &col->colonists[last];
  col->col1_tail_occupation[last] = (uint8_t)colonies_colonist_occupation_job(pool, c);
  col->col1_tail_profession[last] = (uint8_t)(c->profession < 0 ? UNITS_JOB_NONE : c->profession);
  col->col1_tail_turns[last] = c->turns_in_job > 0x0f ? 0x0f : c->turns_in_job;
}

/*
 * ===== Colony-screen cheat keys (FUN_2f2b_6372 tail, raw 55699-55765) =====
 * The callers gate on head.game_options.cheats_enabled (DS:0x5383 & 0x20).
 */

/* `T`/`t` (2f2b:6820): pop++, then FUN_281f_0c36(old, 0) = FUN_15eb_1068 arm 0
 * (occupation 0 = food, no plot) and FUN_281f_0cae(old, 0x1c) = FUN_15eb_0e8c
 * (profession 0x1c = Free Colonist). No unit, no rebel_divisor change (that
 * +100 sits in 1068's other arm). DOS bug not reproduced (docs/dos_bugs.md
 * DB-62): the stale-occupation goods refund at the top of 1068 reads a leftover
 * byte DOS keeps past the head count; the port has no such byte, so none is
 * paid. The plot comes from the 3930 recompute the arm's
 * redraw runs (colonies_recompute_plots_w). */
bool colonies_cheat_add_colonist(
  ColonizeColony* col, int colonist_type_index
) {
  if (!col || !col->active || col->colonist_count < 0 ||
      col->colonist_count >= COLONIZE_COLONY_POP_MAX) {
    return false;
  }
  ColonizeColonist* c = &col->colonists[col->colonist_count++];
  memset(c, 0, sizeof(*c));
  c->active = true;
  c->unit_type_index = colonist_type_index < 0 ? 0 : colonist_type_index;
  c->profession = UNITS_JOB_NONE;
  c->building_type = -1;
  c->field_job = 0;
  col->population = col->colonist_count;
  return true;
}

/* `S`/`s` (2f2b:6882): FUN_281f_0cae(sel, FUN_281f_0c0e(sel)) = profession :=
 * the colonist's current occupation (FUN_15eb_0e18), Dragoon folded to Soldier
 * by FUN_15eb_0e8c (raw 11083-11090). */
bool colonies_cheat_profession_from_job(
  const ColonizeColonyPool* pool, ColonizeColony* col, int colonist_index
) {
  if (!pool || !col || colonist_index < 0 || colonist_index >= col->colonist_count ||
      !col->colonists[colonist_index].active) {
    return false;
  }
  ColonizeColonist* c = &col->colonists[colonist_index];
  int job = colonies_colonist_occupation_job(pool, c);
  if (job == UNITS_JOB_DRAGOON) {
    job = UNITS_JOB_SOLDIER;
  }
  c->profession = job;
  return true;
}

/* `%` (2f2b:68b4) / `^` (2f2b:68c8): warehouse word +0x9a+2*good += 100 with
 * no cap / -= 100 clamped at 0. The port's stock is a plain int, so DOS's
 * 16-bit wrap past 32767 is not reproduced. */
void colonies_cheat_stock_add(ColonizeColony* col, int cargo, int delta) {
  if (!col || cargo < 0 || cargo >= COLONIZE_CARGO_COUNT) {
    return;
  }
  int v = col->stock[cargo] + delta;
  if (delta < 0 && v < 0) {
    v = 0;
  }
  col->stock[cargo] = v;
}

/* `!` (2f2b:68e6): building bits +0x84..+0x89 := 0xff, then
 * FUN_15eb_1030(bit, 0) clears 0x10 / 0x1f / 0x0b / 0x0a / 0x1e (Warehouse
 * Expansion, Capitol Expansion, Town Hall 3, Town Hall 2, Capitol: ownable
 * only through the level counters / the Town Hall base), then
 * ++colony+0x95 (warehouse_level) and ++colony+0x96 (capitol_level), both
 * plain byte increments. The 48 bits cover @BUILDING rows 0..41 (the rest
 * name no building); the Custom House goods mask (+0x8a) is not touched. */
void colonies_cheat_all_buildings(const ColonizeColonyPool* pool, ColonizeColony* col) {
  if (!pool || !col) {
    return;
  }
  for (int i = 0; i < pool->building_type_count && i < COLONIZE_BUILDING_TYPES_MAX; ++i) {
    const int row = colonies_building_type_row(pool, i);
    if (row < 0 || row > COLONY_BUILDING_IRON_WORKS) {
      continue;
    }
    if (row == COLONY_BUILDING_WAREHOUSE_EXPANSION || row == COLONY_BUILDING_CAPITOL_EXPANSION ||
        row == COLONY_BUILDING_CAPITOL || row == COLONY_BUILDING_TOWN_HALL_3 ||
        row == COLONY_BUILDING_TOWN_HALL_2) {
      continue;
    }
    col->has_building[i] = true;
  }
  col->warehouse_level = (uint8_t)(col->warehouse_level + 1u);
  col->capitol_level = (uint8_t)(col->capitol_level + 1u);
}

int colonies_building_row(const ColonizeColonyPool* pool, ColonizeBuildingRow row) {
  if (!pool || (int)row < 0) {
    return -1;
  }
  /* A loaded pool has row == slot; scan anyway so a sparse pool resolves. */
  if ((int)row < pool->building_type_count &&
      colonies_building_type_row(pool, (int)row) == (int)row) {
    return (int)row;
  }
  for (int i = 0; i < pool->building_type_count; ++i) {
    if (colonies_building_type_row(pool, i) == (int)row) {
      return i;
    }
  }
  return -1;
}

int colonies_find_building(const ColonizeColonyPool* pool, const char* name) {
  if (!pool || !name) {
    return -1;
  }
  for (int i = 0; i < pool->building_type_count; ++i) {
    if (strcmp(pool->building_types[i].name, name) == 0) {
      return i;
    }
  }
  return -1;
}

const ColonizeBuildingType* colonies_building_type(const ColonizeColonyPool* pool, int type_index) {
  if (!pool || type_index < 0 || type_index >= pool->building_type_count) {
    return NULL;
  }
  return &pool->building_types[type_index];
}

/* ===================== Founding site checks & Indian land purchase/claim (colonies_can_found .. colonies_found_with_indian_land_w) ===================== */
bool colonies_can_found(
  const ColonizeColonyPool* pool,
  const ColonizeWorldMap* map,
  int x,
  int y
) {
  if (!pool || !map) {
    return false;
  }
  if (!map_tile_is_land(map, x, y)) {
    return false;
  }
  /*
   * DOS-LITERAL FUN_2b5a Build handler, asm 0x22620-0x22632 (port_bugs.md #685):
   * the found path has exactly ONE terrain-class test,
   * `FUN_281f_078c(x,y) == 0x1b` -> @TOOMOUNTAIN. Water is caught earlier by
   * FUN_281f_0768 -> @SEACOLONY. There is no Arctic gate anywhere on the
   * path, so the old pedia-24 rejection (cited only to Colonization.pdf) was
   * invented and is gone; Arctic is a legal, miserable colony site.
   */
  {
    const int pedia = map_pedia_terrain_index_at(map, x, y);
    if (pedia == 27) {
      return false;
    }
  }
  /*
   * Distance gate: A colony cannot be founded on a square adjacent to
   * (Chebyshev distance <= 1, i.e. dx <= 1 && dy <= 1) ANY existing active
   * colony (own or foreign).
   *
   * Cite (corrected 2026-08-24 — the previous citation of FUN_2b5a_3252 was
   * wrong; that function is the numpad/arrow-key movement dispatcher, not
   * Build Colony, confirmed by a clean overlay-project decompile that
   * contains no call anywhere near this logic). Real DOS chain, traced via
   * tools/GhidraDecompileAt.java + tools/GhidraListXRefs.java against the
   * OvlWork/Ovl overlay Ghidra project (canonical viceroy_unpacked.c's
   * export of this address range is corrupted -- WARNING: jumptable/
   * EMS-mapping garbage, same false-alarm class port_plan.md's Method
   * notes warn about): the Build Colony order handler (OVL02_L0000
   * offset 0x16ce, canonical FUN_2b5a_16ce, inside the larger
   * ENTER-prologue function at FUN_2b5a_1662, an undocumented gap in
   * FUNCTION_CATALOG.md between FUN_2b5a_1454 and FUN_2b5a_199e) calls
   * FUN_1000_8804 (thin resident thunk) -> FUN_15eb_0142 / FUN_0000_5ff2
   * ("nearest colony" utility, called with type=-1/nation=-1 i.e. any
   * nation, any colony type) whose returned distance (DS:0x8db8, via the
   * FUN_0000_2500 metric: max(|dx|,|dy|) + min(|dx|,|dy|)/2, which
   * evaluates to exactly 1 for all 8 Chebyshev-adjacent neighbor tiles and
   * to 0 only for the same tile) is compared == 1; on match the winning
   * colony's name is formatted into a dialog string-substitution slot
   * (FUN_1000_8606) and a bounce message (opaque numeric GAME.TXT id
   * 0x9a5 -- numeric ids are DS tag-string addresses, docs/popup_tag_ids.md,
   * and 0x9a5 is not in that table) aborts the order. This id is
   * mid-cluster among 3 sibling hard-reject "bounce" ids in the same
   * function that line up structurally with @TOOMOUNTAIN (terrain==0x1b
   * gate, 2 ids later) and @TOONEARBUILD (a 9-tile neighbor scan for a
   * stacked unit with order==7 pending, 1 id later) -- @TOONEAR is the
   * only one of the three whose gate condition (nearest-colony distance)
   * and dialog substitution (colony name) match GAME.TXT's own @TOONEAR
   * text ("too near to {colony}") exactly, which is why the id ordering
   * plus semantics together (not just the id) pin it down without needing
   * the live capture. Distance==1 is exactly the Chebyshev dx<=1&&dy<=1
   * ring below (same tile, dx=dy=0, yields metric 0 and is instead caught
   * by the separate occupied-tile case already folded into this same
   * loop) -- this confirms the already-shipped dx<=1&&dy<=1 formula, it
   * was not an invented threshold.
   */
  /* Pool bound, not colony_count: colonies_abandon zeroes a slot in place and
   * recounts, so live colonies can sit past colony_count. */
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &pool->colonies[i];
    if (c->active) {
      const int dx = abs(c->x - x);
      const int dy = abs(c->y - y);
      if (dx <= 1 && dy <= 1) {
        return false;
      }
    }
  }
  /* Indian village tiles carry layer2 has_city without a colony row. */
  if (map->layer2) {
    const size_t idx = (size_t)y * (size_t)map->width + (size_t)x;
    if (idx < (size_t)map->width * (size_t)map->height &&
        (map->layer2[idx] & MAP_OCCUPANCY_HAS_CITY) != 0) {
      return false;
    }
  }
  return true;
}

/*
 * DOS thunk_FUN_2a1f_01f4 (raw 76995) builds the nation's next default colony
 * name into a local BEFORE the name prompt runs. It consumes it there; the
 * port peeks here and consumes at creation, and colonies_skip_next_name
 * covers the cancel / failure arms (port_bugs.md #682, #1591).
 *
 * FUN_479b_0000 walks the COLONY.TXT nation section up to the nation counter
 * (nation*0x34+0x5440). Row 0 is always copied; hitting @STOP before the
 * counter returns that row 0 and leaves the counter alone, so an exhausted
 * list repeats its first name forever (no wrap). An empty section leaves the
 * DS:0x1434 seed "?".
 */
const char* colonies_peek_next_name(const ColonizeColonyPool* pool, int nation_id) {
  if (!pool) {
    return "?";
  }
  if (nation_id < 0 || nation_id > 3) {
    nation_id = 0;
  }
  if (pool->name_count[nation_id] == 0) {
    return "?"; /* DOS-LITERAL FUN_479b_0000 DS:0x1434 */
  }
  const int k = pool->name_next[nation_id];
  return pool->names[nation_id][(k >= 0 && k < pool->name_count[nation_id]) ? k : 0];
}

/*
 * The FUN_479b_0000 `++` on nation*0x34+0x5440 (raw 76660), while names
 * remain. FUN_479b_076e runs it before the name prompt and before
 * FUN_291f_09b2, so a cancelled prompt or a failed creation still uses the
 * name up (DOSBox 2026-11-08: Build, Esc, Build offers Plymouth;
 * port_bugs.md #1591).
 */
void colonies_skip_next_name(ColonizeColonyPool* pool, int nation_id) {
  if (pool) {
    const int nid = (nation_id < 0 || nation_id > 3) ? 0 : nation_id;
    if (pool->name_next[nid] < pool->name_count[nid]) {
      pool->name_next[nid]++;
    }
  }
}

static const char* colonies_next_name(ColonizeColonyPool* pool, int nation_id) {
  const char* n = colonies_peek_next_name(pool, nation_id);
  colonies_skip_next_name(pool, nation_id);
  return n;
}

static void colonies_grant_building(
  ColonizeColonyPool* pool, ColonizeColony* slot, ColonizeBuildingRow row
) {
  const int idx = colonies_building_row(pool, row);
  if (idx >= 0 && idx < COLONIZE_BUILDING_TYPES_MAX) {
    slot->has_building[idx] = true;
  }
}

/*
 * Classic free starters: craft houses + carpenter + town hall.
 * Warehouse, Stockade, and Docks are buildable (not free).
 * Coastal colonies without Docks show BUILDING.SS #45 coast placeholder;
 * without Stockade the screen draws fence art (BUILDING.SS #16).
 */
static void colonies_grant_starters(ColonizeColonyPool* pool, ColonizeColony* slot) {
  static const ColonizeBuildingRow k_starters[] = {
    COLONY_BUILDING_TOWN_HALL,
    COLONY_BUILDING_CARPENTERS_SHOP,
    COLONY_BUILDING_BLACKSMITHS_HOUSE,
    COLONY_BUILDING_WEAVERS_HOUSE,
    COLONY_BUILDING_TOBACCONISTS_HOUSE,
    COLONY_BUILDING_RUM_DISTILLERS_HOUSE,
    COLONY_BUILDING_FUR_TRADERS_HOUSE,
  };
  for (size_t i = 0; i < sizeof(k_starters) / sizeof(k_starters[0]); ++i) {
    colonies_grant_building(pool, slot, k_starters[i]);
  }
}

/*
 * FUN_4cc6_0356: nearest village index; *out_dist = DOS distance (DS:0x8db8).
 * DOS filters by continent (param_4): villages on another landmass never claim
 * a tile. Which tile supplies that continent differs per call site — the unit
 * gates (FUN_479b_043b / _0687) pass the unit's own tile, the colony-screen
 * claim table (FUN_15eb_26e4) passes the COLONY's tile for all 25 cells — so
 * `continent` is the caller's to choose. -1 (or a NULL map) = no filter, same
 * as DOS's param_4 < 0 arm.
 */
int g_colonies_bound_tribe = -1;

int colonies_nearest_tribe_on(
  const ColonizeCol1Save* col1,
  const ColonizeWorldMap* map,
  int x,
  int y,
  int continent,
  int* out_dist
) {
  int best = -1;
  int best_d = 9999;
  if (!col1 || !col1->tribe) {
    if (out_dist) {
      *out_dist = best_d;
    }
    return -1;
  }
  for (uint16_t i = 0; i < col1->head.tribe_count; ++i) {
    const ColonizeCol1Tribe* t = &col1->tribe[i];
    if (continent >= 0 && map) {
      /* 0722 = FUN_137f_02a0 reads -1 off water / off-map, and -1 != param_4
       * skips the village too (raw 80966-80971, port_bugs.md #1641). */
      if (map_continent_id_at(map, (int)t->x, (int)t->y) != continent) {
        continue;
      }
    }
    const int d = map_dos_dist(x - (int)t->x, y - (int)t->y);
    if (d <= best_d) {
      best_d = d;
      best = (int)i;
    }
  }
  if (out_dist) {
    *out_dist = best_d;
  }
  return best;
}

/*
 * FUN_15eb_26e4 5x5 native-contact cache rule (viceroy_unpacked.c ~12850):
 * a tile is tribal land when the nearest village (same continent) lies within
 * FUN_15dc_006a(tribe) = tech tier: tech 0/1 → 1, tech 2 → 2, tech 3 → 3.
 * (Was "capital ? 2 : 1" from the manual; DOS keys the radius on the
 * tribe's civilization level, not on the capital flag.)
 */
static int colonies_indian_land_radius(const ColonizeCol1Save* col1, const ColonizeCol1Tribe* t) {
  if (!col1 || !t) {
    return 1;
  }
  const int idx = (int)t->nation_id - 4;
  if (idx < 0 || idx >= (int)COLONIZE_COL1_INDIAN_COUNT) {
    return 1;
  }
  const unsigned tech = (unsigned)col1->indian[idx].tech;
  if (tech <= 1u) {
    return 1;
  }
  return tech == 2u ? 2 : 3;
}

int colonies_nearest_tribe_dist_on(
  const ColonizeCol1Save* col1, const ColonizeWorldMap* map, int x, int y, int continent
) {
  int dist = 9999;
  (void)colonies_nearest_tribe_on(col1, map, x, y, continent, &dist);
  return dist;
}

static int colonies_tile_indian_homeland_on(
  const ColonizeCol1Save* col1,
  const ColonizeWorldMap* map,
  int x,
  int y,
  int continent,
  int* out_tribe,
  int* out_dist
) {
  int dist = 9999;
  const int ti = colonies_nearest_tribe_on(col1, map, x, y, continent, &dist);
  if (out_tribe) {
    *out_tribe = ti;
  }
  if (out_dist) {
    *out_dist = dist;
  }
  if (ti < 0 || !col1 || !col1->tribe) {
    return 0;
  }
  const int radius = colonies_indian_land_radius(col1, &col1->tribe[ti]);
  return dist <= radius ? 1 : 0;
}

/* DOS 479b arm: the queried tile supplies its own continent. */
static int colonies_tile_indian_homeland(
  const ColonizeCol1Save* col1,
  const ColonizeWorldMap* map,
  int x,
  int y,
  int* out_tribe,
  int* out_dist
) {
  return colonies_tile_indian_homeland_on(
    col1, map, x, y, map ? map_continent_id_at(map, x, y) : -1, out_tribe, out_dist
  );
}

static int colonies_indian_land_purchase_gold_ex(
  const ColonizeCol1Save* col1,
  const ColonizeWorldMap* map,
  int x,
  int y,
  int continent,
  int nation_id,
  bool check_purchased
) {
  if (!col1 || nation_id < 0 || nation_id > 3) {
    return 0;
  }
  /*
   * Already gifted / bought tribal land (layer2 MAP_LAYER2_PURCHASED, or Col1
   * mask bit 0x10). First-contact WELCOME grant stamps this; founding must not
   * charge again. Cite: GAME.TXT @INDIANWELCOME; FUN_281f_068c.
   */
  if (!check_purchased) {
    /* FUN_4cc6_07c2 itself never tests the purchased bit (06d2 raw 8781 prices
     * a stale 26e4 claim on land bought since the table was built). */
  } else if (map && map->layer2 && map_coords_inset(map, x, y)) {
    const size_t idx = (size_t)y * (size_t)map->width + (size_t)x;
    if (idx < map->tile_count && (map->layer2[idx] & MAP_LAYER2_PURCHASED) != 0) {
      return 0;
    }
  } else if (col1->map.mask && col1->head.map_size_x > 0 && x >= 0 && y >= 0) {
    const size_t idx = (size_t)y * (size_t)col1->head.map_size_x + (size_t)x;
    if (idx < col1->map.tile_count && (col1->map.mask[idx] & 0x10u) != 0) {
      return 0;
    }
  }
  int tribe_i = -1;
  int dist = 9999;
  if (!colonies_tile_indian_homeland_on(col1, map, x, y, continent, &tribe_i, &dist)) {
    return 0;
  }
  /* Colonization.pdf / FUN_4cc6_07c2: Peter Minuit (FF 2) → cost 0. */
  if (founding_fathers_nation_has(col1, nation_id, FF_PETER_MINUIT)) {
    return 0;
  }

  const ColonizeCol1Tribe* tribe = &col1->tribe[tribe_i];
  const int indian_idx = (int)tribe->nation_id - 4;
  const ColonizeCol1Indian* ind =
    (indian_idx >= 0 && indian_idx < (int)COLONIZE_COL1_INDIAN_COUNT) ? &col1->indian[indian_idx]
                                                                     : NULL;
  /* indian+2 tech; indian+5 lands-bought counter (decomp INC on purchase). */
  const unsigned tech = ind ? (unsigned)ind->tech : 0u;
  const unsigned bought = ind ? (unsigned)ind->lands_bought : 0u;
  const unsigned diff = (unsigned)col1->head.difficulty;
  const int is_human =
    (nation_id < 4 && col1->player[nation_id].control == 0);

  int score;
  int scale;
  if (is_human) {
    /* ((difficulty+3)*2 + tech + bought) - dist; scale 0x41. */
    score = (int)((diff + 3u) * 2u + tech + bought) - dist;
    scale = 0x41;
  } else {
    /* (tech + bought - difficulty) - dist + 0xc; scale 0x32. */
    score = (int)(tech + bought) - (int)diff - dist + 0xc;
    scale = 0x32;
  }
  /*
   * DOS-LITERAL FUN_4cc6_07c2 raw 81213-81219 (port_bugs.md #710), both terms in
   * this order and both before the <1 clamp:
   *   iVar1 = (int)-(*(byte *)(param_2 + -0x6bf0) - 10) >> 1;
   *   if (iVar1 < 0) iVar1 = 0;
   *   local_4 = local_4 - iVar1;
   *   iVar1 = FUN_281f_0718(0x281f, param_3, param_4);
   *   if (iVar1 != -1) local_4 = local_4 * 2;
   * DS:nation−0x6bf0 is DS:0x9410 = census_pop_proxy[nation] (resolved
   * 2026-09-06, see ai_goals.h / original_sources_annotated/ai/king_ref.md),
   * so a small nation pays less. FUN_281f_0718(x, y) is the special-resource
   * probe (== the human Build handler's raw-45631 `!= -1` count), i.e.
   * map_resource_type_at != -1 → the tile is worth double.
   */
  {
    const unsigned census =
      (nation_id >= 0 && nation_id < 4) ? (unsigned)col1->stuff.census_pop_proxy[nation_id] : 0u;
    int adj = -((int)census - 10) >> 1;
    if (adj < 0) {
      adj = 0;
    }
    score -= adj;
  }
  if (map && map_resource_type_at(map, x, y) != -1) {
    score *= 2;
  }
  if (score < 1) {
    score = 1;
  }
  int cost = scale * score;
  /*
   * DOS-LITERAL FUN_4cc6_07c2 raw 81226-81228 (port_bugs.md #735): human only,
   *   uVar2 = FUN_281f_030c(tribe, DS:0x5394 nation_turn);   // alarm word
   *   iVar1 = FUN_281f_0a60(uVar2);                          // quartile 0..3
   *   local_4 = (iVar1 + 1) * local_4;
   * i.e. the tribe's alarm quartile toward the buying nation scales the price
   * x1..x4. nation_turn == nation_id on the human's own turn.
   */
  if (is_human) {
    const int alarm = ai_diplo_indian_alarm(col1, (int)tribe->nation_id, nation_id);
    cost = (ai_relation_quartile(alarm) + 1) * cost;
  }
  if (tribe->state.capital) {
    cost = cost + (cost >> 1);
  }
  return cost >> 1;
}

static int colonies_indian_land_purchase_gold_on(
  const ColonizeCol1Save* col1,
  const ColonizeWorldMap* map,
  int x,
  int y,
  int continent,
  int nation_id
) {
  return colonies_indian_land_purchase_gold_ex(col1, map, x, y, continent, nation_id, true);
}

int colonies_indian_land_purchase_gold_stale_claim(
  const ColonizeCol1Save* col1,
  const ColonizeWorldMap* map,
  int x,
  int y,
  int nation_id
) {
  return colonies_indian_land_purchase_gold_ex(
    col1, map, x, y, map ? map_continent_id_at(map, x, y) : -1, nation_id, false
  );
}

int colonies_indian_land_purchase_gold(
  const ColonizeCol1Save* col1,
  const ColonizeWorldMap* map,
  int x,
  int y,
  int nation_id
) {
  return colonies_indian_land_purchase_gold_on(
    col1, map, x, y, map ? map_continent_id_at(map, x, y) : -1, nation_id
  );
}

int colonies_indian_land_owner_tribe(
  const ColonizeCol1Save* col1,
  const ColonizeWorldMap* map,
  int x,
  int y
) {
  int tribe_i = -1;
  if (!colonies_tile_indian_homeland(col1, map, x, y, &tribe_i, NULL)) {
    return -1;
  }
  return tribe_i;
}

/*
 * port_bugs.md #284 — DOS FUN_15eb_26e4 (colony screen 5x5 Indian-land table):
 * a tile shows the totem / triggers a work complaint when a village's
 * tech-tier radius covers it, the tribe has been MET (bit 0x20), the land
 * has not been bought (purchase price > 0 also folds in Peter Minuit — the
 * whole table empties with FF 2), and no colony sits on it. Returns the
 * claiming tribe index, or -1.
 *
 * port_bugs.md #366 — two rules the first port of the table dropped, both visible as
 * totems in the wrong place:
 *  - `FUN_13e4_0074(tile)` clears the slot on terrain index 25/26 (Ocean and
 *    Sea Lane), so a coastal colony never shows a totem out on the water;
 *  - the village search takes the continent of the COLONY tile, not of the
 *    cell being tested (`uVar2 = FUN_137f_02a0(colony.x, colony.y)` hoisted
 *    above the 5x5 loop), so a village on a neighbouring island can never
 *    claim a cell of this colony's ring.
 * `origin_x`/`origin_y` are that colony tile.
 */
int colonies_indian_claim_tribe_unseated_w(
  const ColonizeWorld* w,
  int viewer_nation,
  int origin_x,
  int origin_y,
  int x,
  int y
) {
  const ColonizeCol1Save* col1 = w->col1;
  const ColonizeWorldMap* map = w->map;
  const ColonizeColonyPool* pool = w->colonies;

  if (!col1 || viewer_nation < 0 || viewer_nation > 3) {
    return -1;
  }
  /* FUN_13e4_0074: Ocean / Sea Lane are never claimed. */
  if (map && map_tile_is_water(map, x, y)) {
    return -1;
  }
  const int continent = map ? map_continent_id_at(map, origin_x, origin_y) : -1;
  int ti = -1;
  if (!colonies_tile_indian_homeland_on(col1, map, x, y, continent, &ti, NULL) || ti < 0 ||
      !col1->tribe) {
    return -1;
  }
  const int tn = (int)col1->tribe[ti].nation_id;
  if (tn < 4 || tn > 11) {
    return -1;
  }
  if ((col1->indian[tn - 4].euro_diplo[viewer_nation] & COL1_INDIAN_MET_BIT) == 0) {
    return -1;
  }
  if (colonies_indian_land_purchase_gold_on(col1, map, x, y, continent, viewer_nation) <= 0) {
    return -1; /* bought / Minuit / outside radius */
  }
  if (pool && colonies_id_at(pool, x, y) >= 0) {
    return -1;
  }
  return ti;
}

/* FUN_15eb_26e4 raw 12851-12854 (port_bugs.md #1680): a plot the colony at
 * the origin already works (06a6 = colony+0x70 tiles[] >= 0) is not claimed.
 * The seat reaction calls the _unseated form: DOS reads the table built
 * before the seat, while the port has already written tiles[]. */
int colonies_indian_claim_tribe_from_w(
  const ColonizeWorld* w,
  int viewer_nation,
  int origin_x,
  int origin_y,
  int x,
  int y
) {
  const ColonizeColony* col = w->colonies ? colonies_get(w->colonies, colonies_id_at(w->colonies, origin_x, origin_y)) : NULL;
  const int plot = colonies_field_tile_index(x - origin_x, y - origin_y);
  if (col && plot >= 0 && col->tiles[plot] >= 0) {
    return -1;
  }
  return colonies_indian_claim_tribe_unseated_w(w, viewer_nation, origin_x, origin_y, x, y);
}


/*
 * DS:-0x7262 claim table as 26e4 left it. DOS reads it at seat time (06d2), not
 * the live map: a plot a Pioneer bought after the table was built is still a
 * claim, priced afresh (07c2 has no purchased test), and the tribe's alarm
 * rises when the treasury cannot cover it (DOSBox-free evidence: America seed
 * 100 save 12, France's Pioneer buys (44,56) then the colony seats it:
 * lands_bought 1 AND alarm 7). Only the AI colony tick snapshots it
 * (ai_euro_colony_tick_open); every other path keeps the live claim.
 */
static int g_claim_snap[5][5];
static bool g_claim_snap_on = false;

void colonies_claim_snapshot_clear(void) {
  g_claim_snap_on = false;
}

void colonies_claim_snapshot_build(const ColonizeWorld* w, const ColonizeColony* col) {
  g_claim_snap_on = false;
  if (!w || !col) {
    return;
  }
  for (int dy = -2; dy <= 2; ++dy) {
    for (int dx = -2; dx <= 2; ++dx) {
      g_claim_snap[dy + 2][dx + 2] =
        colonies_indian_claim_tribe_from_w(w, col->nation_id, col->x, col->y, col->x + dx, col->y + dy);
    }
  }
  g_claim_snap_on = true;
}

/* Table entry for plot offset (dx,dy); *snap is false when no snapshot is live.
 * Consumes the entry (DOS 0xff's it after the reaction). */
/* Same entry, not consumed: FUN_15eb_28c8's claim term (raw 12993-13111)
 * reads the table; only the 06d2 seat reaction 0xff's it. */
int colonies_claim_snapshot_peek(int dx, int dy, bool* snap) {
  *snap = g_claim_snap_on && dx >= -2 && dx <= 2 && dy >= -2 && dy <= 2;
  return *snap ? g_claim_snap[dy + 2][dx + 2] : -1;
}

int colonies_claim_snapshot_take(int dx, int dy, bool* snap) {
  *snap = g_claim_snap_on && dx >= -2 && dx <= 2 && dy >= -2 && dy <= 2;
  if (!*snap) {
    return -1;
  }
  const int ti = g_claim_snap[dy + 2][dx + 2];
  g_claim_snap[dy + 2][dx + 2] = -1;
  return ti;
}

/*
 * DOS-LITERAL FUN_15eb_26e4 raw 12866-12870 (via 281f_0c72, e.g. at the top
 * of FUN_5952_035e): besides filling the 5x5 claim table, every claimed cell
 * that is workable (23f2 mask 0), carries no unit (137f_0314) and no
 * settlement (137f_03e4) gets the claiming tribe's owner nibble (137f_0228).
 * A plot worked by this colony (06a6) or already bought (0620, layer2 0x10)
 * is not claimed. DOSBox 1503->1504: a French colony's 26e4 restamped
 * (46,53) from France to the Arawaks.
 */
void colonies_26e4_claim_stamp(const ColonizeWorld* w, const ColonizeColony* col) {
  if (!w || !w->map || !w->col1 || !w->col1->tribe || !col || !col->active) {
    return;
  }
  ColonizeWorldMap* map = (ColonizeWorldMap*)w->map;
  for (int dy = -2; dy <= 2; ++dy) {
    for (int dx = -2; dx <= 2; ++dx) {
      const int x = col->x + dx;
      const int y = col->y + dy;
      if (!map_coords_inset(map, x, y)) {
        continue;
      }
      const int ti = colonies_field_tile_index(dx, dy);
      if (ti < 0 || colonies_plot_blocked_mask(w, col, ti) != 0) {
        continue; /* corners / centre: 23f2 never clears them */
      }
      if (col->tiles[ti] >= 0) {
        continue; /* 06a6: worked by this colony */
      }
      const size_t i = (size_t)y * (size_t)map->width + (size_t)x;
      const uint8_t l2 = map->layer2 ? map->layer2[i] : 0;
      if ((l2 & (MAP_LAYER2_PURCHASED | 0x01u | 0x02u)) != 0) {
        continue; /* 0620 bought / 0314 unit / 03e4 settlement */
      }
      const int tribe = colonies_indian_claim_tribe_from_w(w, col->nation_id, col->x, col->y, x, y);
      if (tribe < 0) {
        continue;
      }
      map_set_owner_nibble(map, x, y, (int)w->col1->tribe[tribe].nation_id);
    }
  }
}

void colonies_indian_land_pay(
  ColonizeCol1Save* col1,
  const ColonizeWorldMap* map,
  int x,
  int y,
  uint32_t* gold,
  int cost
) {
  if (!col1) {
    return;
  }
  if (gold && cost > 0) {
    *gold = (*gold >= (uint32_t)cost) ? (*gold - (uint32_t)cost) : 0u;
  }
  /* Mirror FUN_479b_00ca: INC indian[+5] lands-bought after spend. */
  int tribe_i = -1;
  if (colonies_tile_indian_homeland(col1, map, x, y, &tribe_i, NULL) && tribe_i >= 0) {
    const int indian_idx = (int)col1->tribe[tribe_i].nation_id - 4;
    if (indian_idx >= 0 && indian_idx < (int)COLONIZE_COL1_INDIAN_COUNT) {
      /* DOS-LITERAL raw 76687: a byte INC, wraps at 256 (port_bugs.md #1684). */
      col1->indian[indian_idx].lands_bought++;
    }
  }
  colonies_stamp_worked_plot(col1, map, x, y);
}

/* FUN_15eb_0668 = FUN_0000_6518(dx, dy, 1): FUN_281f_068c(x, y, 0x10, 1). */
void colonies_stamp_worked_plot(ColonizeCol1Save* col1, const ColonizeWorldMap* map, int x, int y) {
  if (col1 && col1->map.mask && col1->head.map_size_x > 0) {
    const size_t idx = (size_t)y * (size_t)col1->head.map_size_x + (size_t)x;
    if (idx < col1->map.tile_count) {
      col1->map.mask[idx] = (uint8_t)(col1->map.mask[idx] | 0x10u);
    }
  }
  if (map && map->layer2 && map_coords_inset(map, x, y)) {
    const size_t idx = (size_t)y * (size_t)map->width + (size_t)x;
    if (idx < map->tile_count) {
      ((ColonizeWorldMap*)map)->layer2[idx] = (uint8_t)(map->layer2[idx] | MAP_LAYER2_PURCHASED);
    }
  }
}

int colonies_found_with_indian_land_w(
  const ColonizeWorld* w,
  uint32_t* gold,
  int x,
  int y,
  int nation_id,
  int founder_type_index,
  int founder_profession,
  int tools,
  int muskets,
  int horses
) {
  ColonizeColonyPool* pool = w->colonies;
  const ColonizeWorldMap* map = w->map;
  ColonizeCol1Save* col1 = w->col1;

  if (col1 && gold) {
    const int cost = colonies_indian_land_purchase_gold(col1, map, x, y, nation_id);
    if (cost > 0) {
      if (*gold < (uint32_t)cost) {
        return -1;
      }
      colonies_indian_land_pay(col1, map, x, y, gold, cost);
    }
  }
  return colonies_found(
    pool, map, x, y, nation_id, founder_type_index, founder_profession, tools, muskets, horses
  );
}


/*
 * Live occupancy map for the settlement bit. layer2's MAP_OCCUPANCY_HAS_CITY
 * is what the map renderer uses to decide a tile shows its settlement instead
 * of the stack standing on it (units_top_on_map_tile), and what the DOS road
 * art keys off — but it was only ever (re)built by the col1 bridge at load and
 * at the end-of-turn capture. So a colony founded mid-turn kept drawing its
 * garrison, and an abandoned one kept HIDING units that were still there:
 * port_bugs.md, "after abandoning a colony … units on its square vanish, they are
 * on the sidebar". Bound wherever units_set_occupancy_map is; NULL = the old
 * capture-time-only behaviour.
 */
ColonizeWorldMap* g_colonies_occupancy_map = NULL;

/* ===================== Occupancy map, colony founding & col1 tile bookkeeping (colonies_set_occupancy_map .. colonies_found) ===================== */
void colonies_set_occupancy_map(ColonizeWorldMap* map) {
  g_colonies_occupancy_map = map;
}

void colonies_mark_settlement_tile(int x, int y, bool on) {
  if (!g_colonies_occupancy_map) {
    return;
  }
  map_occupancy_set_layer2(g_colonies_occupancy_map, x, y, MAP_OCCUPANCY_HAS_CITY, on);
}

ColonizeCol1Save* g_colonies_col1 = NULL;

/*
 * Founding on a tile whose previous colony is gone: DOS deletes the colony
 * record when a colony is destroyed/abandoned, so FUN_364b_1ba8 always mints
 * a fresh one. The port keeps the COL1 array as a mirror that is only rebuilt
 * on the next export, and every reader pairs runtime colony <-> record by
 * tile alone (colony_prod_sol_percent, reports_pool_colony_for, the
 * col1_bridge capture pairing). A colony re-founded on the same tile before
 * that export therefore inherited the dead colony's SoL history (and, through
 * the capture pairing, its buildings/stock). Wipe the orphan record in place
 * instead: keep the slot (COL1 colony indices are referenced elsewhere), keep
 * the tile, and reseed it like a founding — rebel_divisor = 100, dividend 0
 * (FUN_364b_1ba8, mirrored in col1_bridge's unmatched-colony branch).
 */
/*
 * FUN_364b_1ba8 mints the COL1 record at founding (raw 58028-58052), so the
 * founder's FUN_15eb_1068 seat (+100 divisor, raw 11301) and every later
 * mirror write land on it before the next export. With no orphan on the tile
 * the record is appended.
 */
static void colonies_col1_forget_record_at(ColonizeCol1Save* col1, int x, int y, int nation_id) {
  if (!col1) {
    return;
  }
  ColonizeCol1Colony* c =
    col1->colony ? (ColonizeCol1Colony*)col1_colony_at_xy(col1, -1, x, y) : NULL;
  if (!c) {
    if (col1->head.colony_count >= COLONIZE_COLONIES_MAX) {
      return;
    }
    ColonizeCol1Colony* grown =
      realloc(col1->colony, (size_t)(col1->head.colony_count + 1) * sizeof(*grown));
    if (!grown) {
      return;
    }
    col1->colony = grown;
    c = &grown[col1->head.colony_count++];
  }
  memset(c, 0, sizeof(*c));
  c->x = (uint8_t)x;
  c->y = (uint8_t)y;
  c->nation_id = (uint8_t)(nation_id >= 0 && nation_id <= 3 ? nation_id : 0);
  c->rebel_divisor = 100;
  c->building_in_production = 0xFF;
}

/*
 * DOS colony-screen colonist add (viceroy_unpacked.c:11301) does
 * `rebel_divisor += 100` and remove (:10279) `rebel_divisor -= 100`, so the
 * FUN_15eb_0274 SoL% (dividend*100/divisor) moves the moment population
 * changes instead of waiting for the EOT accumulator (port_bugs.md: "adding a
 * colonist doesn't recalculate SoL instantly"). Record absent (colony
 * founded this turn, mirror not yet exported) → nothing to touch.
 */
void colonies_col1_rebel_divisor_adjust(ColonizeCol1Save* col1, int x, int y, int delta) {
  if (!col1 || !col1->colony) {
    return;
  }
  ColonizeCol1Colony* c = (ColonizeCol1Colony*)col1_colony_at_xy(col1, -1, x, y);
  if (!c) {
    return;
  }
  if (delta < 0 && c->rebel_divisor < (uint32_t)(-delta)) {
    c->rebel_divisor = 0;
  } else {
    c->rebel_divisor = (uint32_t)((int64_t)c->rebel_divisor + delta);
  }
  /* No dividend clamp here: raw 10279 only moves the divisor, so a removal
   * can leave the dividend above it until the next Phase C (DOSBox
   * independence-seed-100: Jamestown saves 1479/1439). Readers cap SoL. */
}

/*
 * Hole-fill founding (pool full to its end): the new colony lands mid-order, so
 * every later DOS index shifts up one, and with it the live trade-route stops
 * that name them (colonies_trade_stops_on_delete's inverse; colony_build.c).
 */
static void colonies_trade_stops_on_insert(ColonizeCol1Save* col1, int rank) {
  if (!col1 || rank < 0) {
    return;
  }
  for (int route = 0; route < (int)COLONIZE_COL1_TRADE_ROUTE_MAX; ++route) {
    ColonizeCol1TradeRoute* r = &col1->trade_route[route];
    for (int j = 0; j < (int)r->dest_count; ++j) {
      uint16_t* p = &r->stop[j].colony_index;
      if (*p != 999 && *p >= rank) {
        (*p)++;
      }
    }
  }
}

int colonies_found(
  ColonizeColonyPool* pool,
  const ColonizeWorldMap* map,
  int x,
  int y,
  int nation_id,
  int founder_type_index,
  int founder_profession,
  int tools,
  int muskets,
  int horses
) {
  if (!colonies_can_found(pool, map, x, y)) {
    return -1;
  }
  if (pool->colony_count >= colonies_cap()) {
    diag_warn("Colony pool full");
    return -1;
  }

  /* DOS appends at index DS:0x539e: a deleted colony compacted the array
   * (raw 58156-58166), so the new one comes after every live colony. The
   * port keeps holes, so take the first free slot past the last live one;
   * only a pool full up to its end falls back to a hole. */
  int pick = COLONIZE_COLONIES_MAX;
  for (int i = COLONIZE_COLONIES_MAX - 1; i >= 0; --i) {
    if (pool->colonies[i].active) {
      break;
    }
    pick = i;
  }
  for (int i = 0; pick >= COLONIZE_COLONIES_MAX && i < COLONIZE_COLONIES_MAX; ++i) {
    if (!pool->colonies[i].active) {
      pick = i;
    }
  }
  if (pick >= COLONIZE_COLONIES_MAX) {
    return -1;
  }
  ColonizeColony* slot = &pool->colonies[pick];
  bool mid_order = false;
  for (int i = pick + 1; i < COLONIZE_COLONIES_MAX; ++i) {
    mid_order = mid_order || pool->colonies[i].active;
  }

  memset(slot, 0, sizeof(*slot));
  slot->id = pool->next_id++;
  slot->x = x;
  slot->y = y;
  slot->nation_id = nation_id;
  slot->building_in_production = -1;
  slot->specialty_cargo = 0xff;
  slot->active = true;
  if (mid_order) {
    colonies_trade_stops_on_insert(g_colonies_col1, colonies_dos_index(pool, slot->id));
  }
  for (int t = 0; t < COLONIZE_COLONY_FIELD_TILES_MAX; ++t) {
    slot->tiles[t] = -1;
  }
  /* Drop any orphan COL1 record left on this tile by a destroyed colony —
   * every runtime<->COL1 pairing is by tile, so its SoL/buildings would be
   * inherited by this brand-new colony (see colonies_col1_forget_record_at). */
  colonies_col1_forget_record_at(g_colonies_col1, x, y, nation_id);
  /* FUN_364b_1ba8 raw 58029: colony_counts[owner]++ (DS:0x9298) at once. */
  if (g_colonies_col1 && nation_id >= 0 && nation_id < 4) {
    g_colonies_col1->stuff.colony_counts[nation_id]++;
  }
  snprintf(slot->name, sizeof(slot->name), "%s", colonies_next_name(pool, nation_id));
  /* raw 58058-58067: FUN_281f_0d26(cargo, 1) arms the Custom House export of
   * sugar, tobacco, cotton, furs, ore, silver, rum, cigars, cloth, coats. */
  slot->custom_house_bits = COLONIZE_CUSTOM_HOUSE_DEFAULT_MASK;
  /* raw 58088-58099: +0xba[0..3] = 1 for all four nations (the 074a seen
   * test only re-writes the same 1), +0xbe[0..3] = 0. */
  for (int e = 0; e < 4; ++e) {
    slot->pop_on_map[e] = 1;
  }
  colonies_grant_starters(pool, slot);
  colonies_mark_settlement_tile(x, y, true);

  if (tools > 0) {
    slot->stock[COLONIZE_CARGO_TOOLS] += tools;
  }
  if (muskets > 0) {
    slot->stock[COLONIZE_CARGO_MUSKETS] += muskets;
  }
  if (horses > 0) {
    slot->stock[COLONIZE_CARGO_HORSES] += horses;
  }
  /* DOS FUN_364b_1ba8: cargo stock (+0x9a, 0x20 bytes) cleared — food starts 0. */

  if (founder_type_index >= 0 && slot->colonist_count < COLONIZE_COLONY_POP_MAX) {
    ColonizeColonist* c = &slot->colonists[slot->colonist_count++];
    c->active = true;
    c->unit_type_index = founder_type_index;
    c->profession =
      (founder_profession >= 0) ? founder_profession : UNITS_JOB_NONE;
    /*
     * DOS FUN_364b_1ba8 raw 58076-58086: the founding body clears the plot
     * map (`FUN_1d1d_0dae(colony+0x70, 0xffff, 0x14)` raw 58075 — no tile
     * assigned) and then seats the founder through
     *   FUN_281f_0c36 -> FUN_15eb_1068(slot, 0)
     * i.e. occupation byte 0 = field job 0 (food), never the Town Hall.
     * (The no-unit arm additionally sets pop = 1 and
     *  FUN_281f_0cae -> FUN_15eb_0e8c(slot, 0x1c) = Free Colonist.)
     * port_bugs.md #929: the port used to seat the founder in the Town Hall, so
     * every new colony produced bells instead of food.
     * DOS picks no plot here; the plot comes from the shared 28c8 auto-assign
     * the colony screen / AI tick runs next, which the port already has as
     * colonies_seat_new_colonist — invoked below, with DOS's occupation 0 as
     * the fallback when no map is bound (headless import / unit fixtures).
     */
    c->building_type = -1;
    c->field_job = -1;
    slot->population = slot->colonist_count;
    /* The founder's FUN_15eb_1068 seat: rebel_divisor += 100 (raw 11301). */
    colonies_col1_rebel_divisor_adjust(g_colonies_col1, x, y, 100);
  } else {
    slot->population = 0;
  }

  /*
   * DOS colony +0x1c bit 0x40, the coastal bit — set here and nowhere else,
   * mirroring FUN_364b_1ba8 (viceroy_unpacked.c 58105-58110), which zeroes the
   * flag byte and ORs 0x40 in from the site test alone. It used to be a side
   * effect of the Docks branch below, so a coastal colony founded at pop >= 3
   * (Stockade branch) or one whose "Docks" row was missing/already built never
   * got the bit. Nothing recomputes or clears it afterwards — the image has no
   * other writer — so from here it is save-carried state. Predicate lives in
   * map.c (map_tile_is_open_sea_adjacent) and is shared with the AI refresh.
   * Smell audit 2026-09-10 D4.
   */
  if (map_tile_is_open_sea_adjacent(map, x, y)) {
    slot->colony_flags |= COLONIZE_COLONY_FLAG_COASTAL;
  }

  /*
   * Default first project (0 hammers accumulated). FUN_364b_1ba8 raw
   * 58113-58115 writes colony +0x94 = 6 (Docks) when the coastal bit is set,
   * else 0xf (Warehouse); seed-100 TURN4-6 AI towns (New Amsterdam / Quebec /
   * Isabella) start on Docks, a landlocked 1-pop colony on Warehouse
   * (player-confirmed). The Stockade arm is port-only and cannot fire here:
   * population is at most 1 at founding and Stockade needs 3 (@BUILDING
   * min_colony).
   */
  {
    const int stockade = colonies_building_row(pool, COLONY_BUILDING_STOCKADE);
    if (stockade >= 0 && !slot->has_building[stockade] &&
        (pool->building_types[stockade].min_population <= 0 ||
         slot->population >= pool->building_types[stockade].min_population)) {
      slot->building_in_production = stockade;
      slot->hammers = 0;
    } else if ((slot->colony_flags & COLONIZE_COLONY_FLAG_COASTAL) != 0) {
      /*
       * Gate on the coastal FLAG stamped above, not the loose live probe.
       * This is not DOS's Docks buildability filter: that one (raw 13672-13687,
       * building id 6, colony_build.c) accepts any water plot in the work ring,
       * a lake included; the flag test at raw 13688 (`local_e == 7 &&
       * (colony+0x1c & 0x40) == 0 -> reject`) is the Drydock arm, building id 7.
       * The first-project pick reads the same flag (raw 58113-58115; the
       * found-colony +0x8d = 0xff write is the specialty cargo, not the
       * project). Practical delta vs the old map_tile_is_coastal probe: a lake-only or
       * map-edge-only "coastal" town starts on Warehouse (the lake town can
       * still build Docks). Smell audit D4 / 2026-09-10 lead 8.
       */
      const int docks = colonies_building_row(pool, COLONY_BUILDING_DOCKS);
      if (docks >= 0 && !slot->has_building[docks]) {
        slot->building_in_production = docks;
        slot->hammers = 0;
      }
    } else {
      const int warehouse = colonies_building_row(pool, COLONY_BUILDING_WAREHOUSE);
      if (warehouse >= 0 && !slot->has_building[warehouse]) {
        slot->building_in_production = warehouse;
        slot->hammers = 0;
      }
    }
  }

  pool->colony_count++;

  /* FUN_364b_1ba8 raw 58088: FUN_281f_0c72 -> FUN_15eb_26e4 claim stamp, with
   * the founder seated on occupation 0 and no plot yet. DOSBox 1586->1587:
   * founding Cayenne (40,21) restamped (41,20) from France to tribe 6. */
  if (g_colonies_col1 && g_colonies_occupancy_map) {
    const ColonizeWorld w = world_make(
      NULL, pool, g_colonies_occupancy_map, g_colonies_col1, true, NULL, NULL
    );
    colonies_26e4_claim_stamp(&w, slot);
  }

  /* Founder plot: DOS's 28c8 picker (see the occupation-0 note above). */
  if (slot->colonist_count > 0) {
    ColonizeColonist* fc = &slot->colonists[0];
    if (fc->active && fc->building_type < 0 && fc->field_job < 0) {
      /* DOS bug not reproduced (docs/dos_bugs.md DB-24): the founding
       * join's 28c8 reads local_32 ([bp-0x30]) as stack residue (the colony x
       * from FUN_137f_015e's pushed argument; 35 at Curacao (35,59), DOSBox
       * seed-100 265->266), so its forest -10 never sees the terrain. The
       * port scores the candidate tile's own class, like the human path. */
      colonies_seat_new_colonist(pool, slot->id, 0);
      if (colonies_colonist_tile(slot, 0) < 0) {
        /* The picker found no plot (no map bound, or every plot rejected) and
         * fell back to an indoor seat — but that fallback belongs to the 5952
         * colony tick, not to founding. DOS's founding body leaves exactly
         * FUN_15eb_1068(slot, 0): occupation 0 = food, no tile. */
        fc->building_type = -1;
        fc->field_job = 0;
      }
    }
  }

  diag_info(
    "Founded colony '%s' at (%d,%d) pop=%d tools=%d muskets=%d horses=%d",
    slot->name,
    x,
    y,
    slot->population,
    slot->stock[COLONIZE_CARGO_TOOLS],
    slot->stock[COLONIZE_CARGO_MUSKETS],
    slot->stock[COLONIZE_CARGO_HORSES]
  );
  return slot->id;
}

