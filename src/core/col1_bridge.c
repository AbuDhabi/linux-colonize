#include "core/ai_king.h"
#include "core/col1_bridge.h"
#include "core/col1_bridge_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/ai_diplo.h"
#include "core/ai_euro.h"
#include "core/col1_post_map.h"
#include "core/col1_save.h"
#include "core/col1_stuff_census.h"
#include "core/colony_production.h"
#include "core/founding_fathers.h"
#include "core/map.h"
#include "core/mods.h"
#include "core/reports.h"
#include "core/reports_names.h"
#include "core/strutil.h"
#include "core/turn.h"
#include "core/units.h"
#include "core/village_trade_intel.h"
#include "core/pioneer_plan.h"
#include "core/explore_auto.h"
#include "core/runtime_ext.h"
#include "platform/diagnostics.h"

/*
 * Sections:
 *  - Cargo nibble & terrain/tile-mask helpers
 *  - Trade-route cursor & Europe dock/job helpers
 *  - Colony building & building-chain bit encode/decode
 *  - Unit-type/ship-root mapping & runtime template init
 *  - Map occupancy/density sync & unit MP helpers
 *  - COL1 -> runtime apply (save import)
 *  - Unit list sanitize for DOS export
 *  - Runtime -> COL1 capture (save export)
 *  - New-world discovery & adjacent-tribe contact
 */

/* ===================== Cargo nibble & terrain/tile-mask helpers (col1_unit_set_cargo_item .. col1_mp_terrain_to_tile) ===================== */

/* Nibble slot gi (0..5) of a COL1 unit's cargo_item_0..5. */
static void col1_unit_set_cargo_item(ColonizeCol1Unit* dst, int gi, int t) {
  switch (gi) {
    case 0: dst->cargo_item_0 = (uint8_t)t; break;
    case 1: dst->cargo_item_1 = (uint8_t)t; break;
    case 2: dst->cargo_item_2 = (uint8_t)t; break;
    case 3: dst->cargo_item_3 = (uint8_t)t; break;
    case 4: dst->cargo_item_4 = (uint8_t)t; break;
    case 5: dst->cargo_item_5 = (uint8_t)t; break;
    default: break;
  }
}

static int col1_unit_cargo_item(const ColonizeCol1Unit* u, int gi) {
  switch (gi) {
    case 0: return u->cargo_item_0;
    case 1: return u->cargo_item_1;
    case 2: return u->cargo_item_2;
    case 3: return u->cargo_item_3;
    case 4: return u->cargo_item_4;
    case 5: return u->cargo_item_5;
    default: return 0;
  }
}

static int col1_mask_is_water_mp(uint8_t mp_terrain) {
  const uint8_t t = (uint8_t)(mp_terrain & 0x1fu);
  return t == T_OCEAN || t == T_HIGH_SEAS;
}

#define COL1_FAIL(err, err_size, ...)           \
  do {                                          \
    if ((err) && (err_size) > 0) {              \
      snprintf((err), (err_size), __VA_ARGS__); \
    }                                           \
    return false;                               \
  } while (0)

/* COL1_FAIL for a Col1StageStatus stage (col1_bridge_internal.h). */
#define COL1_STAGE_FAIL(err, err_size, ...)     \
  do {                                          \
    if ((err) && (err_size) > 0) {              \
      snprintf((err), (err_size), __VA_ARGS__); \
    }                                           \
    return COL1_STAGE_ABORT;                    \
  } while (0)

/*
 * COL1 tile byte (LSB-first bitfield):
 *   base:3 forest:1 special:1 hills:1 river:1 major:1
 * FreeCol / .MP terrain byte:
 *   bits0-4 terrain index; bits5-7 overlay (hills|river|major as 1|2|4)
 */
uint8_t col1_tile_to_mp_terrain(uint8_t col1_tile_byte) {
  const uint8_t base = (uint8_t)(col1_tile_byte & 7u);
  const bool forest = (col1_tile_byte & 0x08u) != 0;
  const bool special = (col1_tile_byte & 0x10u) != 0;
  const bool hills = (col1_tile_byte & 0x20u) != 0;
  const bool river = (col1_tile_byte & 0x40u) != 0;
  const bool major = (col1_tile_byte & 0x80u) != 0;

  uint8_t index = 0;
  if (special && forest) {
    if (base == 0) {
      index = 24; /* arctic */
    } else if (base == 1) {
      index = 25; /* ocean */
    } else {
      index = 26; /* sea lane */
    }
  } else if (forest) {
    index = (uint8_t)(8u + (base & 7u));
  } else {
    index = (uint8_t)(base & 7u);
  }

  uint8_t overlay = 0;
  if (hills) {
    overlay |= 1u;
  }
  if (river) {
    overlay |= 2u;
  }
  if (major) {
    overlay |= 4u;
  }
  return (uint8_t)((index & 0x1fu) | (uint8_t)(overlay << 5));
}

uint8_t col1_mp_terrain_to_tile(uint8_t mp_terrain_byte) {
  const uint8_t index = (uint8_t)(mp_terrain_byte & 0x1fu);
  const uint8_t overlay = (uint8_t)(mp_terrain_byte >> 5);
  uint8_t out = 0;
  if (index >= 24) {
    out = (uint8_t)(0x08u | 0x10u | ((index - 24u) & 7u));
  } else if (index >= 8) {
    out = (uint8_t)(0x08u | (index & 7u));
  } else {
    out = (uint8_t)(index & 7u);
  }
  if (overlay & 1u) {
    out |= 0x20u;
  }
  if (overlay & 2u) {
    out |= 0x40u;
  }
  if (overlay & 4u) {
    out |= 0x80u;
  }
  return out;
}

/*
 * The one trade-route cursor rule, shared by all four bridge sites (map unit
 * and Europe lane, encode and decode).
 *
 * DOS packs the cursor into the profession byte a route-running unit does not
 * otherwise use — unit +0x17 / DS:0x315b, low nibble = trade_route[] slot
 * (FUN_1427_0f64/0f74), high nibble = stop index (FUN_1427_0f8e/0fa0) — which
 * FUN_479b_0bd0 binds before servicing a stop.
 *
 * DOS validates the cursor at *neither* end of a save: its write and read are
 * bulk fwrite/fread of the live structures. What keeps a DOS cursor sane is
 * that nothing is ever allowed to become stale in the first place — the Begin
 * picker (FUN_2b5a_1e66) filters routes by sea/land kind, and route delete
 * (FUN_647e_1486, viceroy 103157-103200) walks the whole unit pool clearing
 * slot (FUN_281f_0862) and stop (FUN_281f_08b2) and dropping orders 2 for
 * units on the dead route, then renumbering units on later routes as it
 * compacts the array. So there is no DOS save/load asymmetry to reproduce:
 * the port's guard is defensive, and it therefore has to say the same thing
 * on both sides, or capture writes an orders-2 record whose cursor apply then
 * throws away — dropping the automation at load time instead of declining to
 * write it.
 *
 * The nibble spans 0..15 but only 12 routes exist (64 under
 * divergences.unlimited_routes: col1_bridge_trade_cursor_pack), and capture writes
 * UNITS_JOB_NONE (0x1c — low nibble 12) into that byte for a route unit whose
 * slot went stale, so the bound check is load-bearing on the decode side.
 */
/* ===================== Trade-route cursor & Europe dock/job helpers (col1_bridge_trade_cursor_valid .. col1_find_human_nation) ===================== */
/*
 * Cursor byte pack/unpack. DOS: low nibble = slot, high nibble = stop. A route
 * has at most 4 stops, so stop needs bits 4-5 only; the port parks slot bits
 * 4-5 in bits 6-7 for divergences.unlimited_routes (slots 12..63). Always 0
 * for a DOS-limit route, so DOS saves decode unchanged.
 */
static uint8_t col1_bridge_trade_cursor_pack(int route, int stop) {
  return (uint8_t)((route & 0xf) | ((stop & 0x3) << 4) | (((route >> 4) & 0x3) << 6));
}

static void col1_bridge_trade_cursor_unpack(uint8_t b, int* route, int* stop) {
  *route = (int)(b & 0x0fu) | (int)((b >> 6) << 4);
  *stop = (int)((b >> 4) & 0x3u);
}

static bool col1_bridge_trade_cursor_valid(
  const ColonizeCol1Save* save,
  int route,
  bool unit_is_sea
) {
  if (!save || route < 0 || route >= (int)COLONIZE_COL1_TRADE_ROUTE_MAX) {
    return false;
  }
  const ColonizeCol1TradeRoute* r = &save->trade_route[route];
  if (r->dest_count == 0) {
    return false;
  }
  /* Kind must match: the Begin picker never offers a land route to a ship. */
  return (r->sea != 0) == unit_is_sea;
}

/* Stop index clamped to the route's live stop list. Both encoders used to
 * clamp against the array bound (COLONIZE_COL1_TRADE_ROUTE_STOPS) instead, so
 * an encoder could emit a stop its own decoder then silently reset to 0. */
static int col1_bridge_trade_cursor_stop(
  const ColonizeCol1Save* save,
  int route,
  int stop
) {
  if (!save || route < 0 || route >= (int)COLONIZE_COL1_TRADE_ROUTE_MAX) {
    return 0;
  }
  const int stops = (int)save->trade_route[route].dest_count;
  return (stop >= 0 && stop < stops) ? stop : 0;
}

/*
 * Trade-route cursor of a ship sitting in one of the Europe lanes (see the
 * capture side): DOS keeps orders 2 across the crossing — FUN_48d3_015e and
 * FUN_48d3_007a rewrite the orders byte only `if (unit+0x08 != 2)` — and with
 * it the packed cursor, which FUN_479b_0bd0 reads to service the Europe stop
 * (dest 999). A slot pointing at an emptied or land route — what saves
 * written before the lanes carried the cursor decode to — drops the
 * automation instead of parking the ship on a dead route.
 */
static void col1_bridge_europe_ship_route_load(
  const ColonizeCol1Save* save,
  const ColonizeCol1Unit* src,
  EuropeHarborShip* slot
) {
  if (!save || !src || !slot || src->orders != UNITS_ORDER_TRADE_ROUTE) {
    return;
  }
  int route = 0;
  int stop = 0;
  col1_bridge_trade_cursor_unpack(src->profession, &route, &stop);
  if (!col1_bridge_trade_cursor_valid(save, route, /*unit_is_sea=*/true)) {
    return;
  }
  slot->trade_route_plus1 = route + 1;
  slot->trade_stop = col1_bridge_trade_cursor_stop(save, route, stop);
}

/* Display name for a save-loaded Europe-dock colonist: eu->train[]'s @JOB
 * expert_name for that profession if trainable, else the generic name (a
 * plain Free Colonist / unspecialized unit has no @JOB training entry). */
static const char* col1_bridge_europe_dock_job_name(const EuropeScreen* eu, int profession) {
  if (eu) {
    for (int i = 0; i < eu->train_count; ++i) {
      if (eu->train[i].job_index == profession) {
        return eu->train[i].expert_name;
      }
    }
  }
  /* NAMES.TXT @JOB column 1 for that profession (row 19 = the plain colonist).
   * The DOS 0x1c "no expert skill" byte (UNITS_JOB_NONE) has no @JOB row: it is a
   * plain Free Colonist too (recruit / Brewster rows keep 0x1c on the dock; a reload
   * labelled them "": playtest C10). */
  return reports_job_display_name(profession >= 0 && profession != UNITS_JOB_NONE ? profession
                                                                                  : UNITS_JOB_COLONIST);
}

/*
 * COL1 surround-tile order (N,E,S,W,NW,NE,SE,SW) vs runtime (N,NE,E,SE,S,SW,W,NW).
 * See classic SAV notes (dledgard / CivFanatics).
 */
static const int k_col1_tile_to_runtime[8] = {0, 2, 4, 6, 7, 1, 3, 5};
static const int k_runtime_tile_to_col1[8] = {0, 5, 1, 6, 2, 7, 3, 4};

static int col1_tile_index_to_runtime(int col1_ti) {
  if (col1_ti < 0 || col1_ti >= 8) {
    return col1_ti;
  }
  return k_col1_tile_to_runtime[col1_ti];
}

static int col1_tile_index_from_runtime(int runtime_ti) {
  if (runtime_ti < 0 || runtime_ti >= 8) {
    return runtime_ti;
  }
  return k_runtime_tile_to_col1[runtime_ti];
}

static int col1_find_human_nation(const ColonizeCol1Save* save) {
  return col1_save_human_nation(save);
}

/* The nation whose Europe units the one-nation Europe mirror takes over: the human,
 * or nobody when no power is at the controls (col1_all_ai_fixed_nation) — then
 * every Europe unit stays in the pool for the AI, as DOS keeps them. */
static int col1_bridge_mirror_nation(const ColonizeCol1Save* save, int human_nation) {
  return col1_all_ai_fixed_nation(save) >= 0 ? -1 : human_nation;
}


/*
 * Player-confirmed 2026-08-18 (colony_prod02 golden): a chain's stored
 * level is NOT the tier count N directly — it's `(1 << N) - 1` (N
 * contiguous low bits), so a 2-tier chain reads 0/1/3 and a 3-tier chain
 * reads 0/1/3/7, never 2/5/6. Confirmed both by cross-checking against
 * founding-father gating (no nation in colony_prod02 owns Adam Smith, and
 * no blacksmiths_house/carpenters_shop/etc. field ever reads a value
 * requiring the top, Adam-Smith-gated tier) and by the value 2 simply
 * never appearing across either save's ~30 colonies for any 2-or-3-tier
 * chain field, which a plain tier-count encoding would produce constantly.
 * `popcount` recovers N from that pattern exactly.
 */
/*
 * The colony's packed building words are DOS's own per-building bitfield at
 * colony +0x84 — one bit per @BUILDING file index, read by FUN_15eb_035e as
 * `bit (n & 7)` of byte `n >> 3`. Each field below is therefore a plain
 * bitmask over its chain, NOT a tier count: bit i means "owns names[i]".
 *
 * They usually read cumulative (a Fort colony stores 3, a Fortress 7) because
 * DOS requires the lower tier as a prerequisite and never clears it on
 * upgrade — but not always: pillage clears one building's bit on its own, and
 * real saves do contain lone-upper-bit values (mask 2 = a Lumber Mill with no
 * Carpenter's Shop, a Cathedral with no Church, a Newspaper with no Printing
 * Press). Decoding "popcount tiers, lowest first" turned those into the
 * *lower* building, which is why these are bit-exact now.
 */
/* ===================== Colony building & building-chain bit encode/decode (col1_apply_building_bits .. col1_encode_colony_buildings) ===================== */
static void col1_apply_building_bits(
  ColonizeColonyPool* pool,
  ColonizeColony* colony,
  const int* rows,
  int name_count,
  unsigned bits
) {
  for (int i = 0; i < name_count; ++i) {
    if (!(bits & (1u << i))) {
      continue;
    }
    const int idx = colonies_building_row(pool, (ColonizeBuildingRow)rows[i]);
    if (idx >= 0 && idx < COLONIZE_BUILDING_TYPES_MAX) {
      colony->has_building[idx] = true;
    }
  }
}

static unsigned col1_encode_building_bits(
  const ColonizeColonyPool* pool,
  const ColonizeColony* colony,
  const int* rows,
  int name_count
) {
  unsigned bits = 0;
  if (!pool || !colony || !rows || name_count <= 0) {
    return 0;
  }
  for (int i = 0; i < name_count; ++i) {
    const int idx = colonies_building_row(pool, (ColonizeBuildingRow)rows[i]);
    if (idx >= 0 && idx < COLONIZE_BUILDING_TYPES_MAX && colony->has_building[idx]) {
      bits |= 1u << i;
    }
  }
  return bits;
}

/* Highest tier of `chain` the colony actually owns, or -1. */
static int col1_best_owned_chain_building(
  const ColonizeColonyPool* colonies, const ColonizeColony* col, int chain
) {
  const int* rows = colonies_building_chain_rows(chain);
  if (!rows || !colonies || !col) {
    return -1;
  }
  int len = 0;
  while (rows[len] != -1) {
    ++len;
  }
  for (int i = len - 1; i >= 0; --i) {
    const int bi = colonies_building_row(colonies, (ColonizeBuildingRow)rows[i]);
    if (bi >= 0 && bi < COLONIZE_BUILDING_TYPES_MAX && col->has_building[bi]) {
      return bi;
    }
  }
  return -1;
}

/*
 * The 15 upgrade chains all come out of colonies_building_chain() now (audit
 * 2026-09-14 IN-24 / CO-13); COLONIES_CHAIN_* order and each chain's tier
 * order are a save-format contract, because chain position i IS bit i of the
 * matching ColonizeCol1Buildings group word. The per-call name_count is still
 * spelled out at each site: Warehouse and Capitol deliberately decode fewer
 * bits than their chain is long (their upper tiers live in the +0x95 / +0x96
 * level bytes, never in the mask).
 */
static void col1_apply_chain_bits(
  ColonizeColonyPool* pool, ColonizeColony* colony, int chain, int name_count, unsigned bits
) {
  col1_apply_building_bits(pool, colony, colonies_building_chain_rows(chain), name_count, bits);
}

static unsigned col1_encode_chain_bits(
  const ColonizeColonyPool* pool, const ColonizeColony* colony, int chain, int name_count
) {
  return col1_encode_building_bits(pool, colony, colonies_building_chain_rows(chain), name_count);
}

/*
 * The 3-bit town_hall group is @BUILDING rows 9/10/11, one bit per row (the
 * colony building mask is bit-per-row, FUN_15eb_035e raw 9538). The port's
 * COLONIES_CHAIN_TOWN_HALL deliberately stops at row 9 (rows 10/11 are the
 * two upgrades DOS never offers), so the save side names the rows itself.
 */
static const int k_col1_town_hall_rows[3] = {
  (int)COLONY_BUILDING_TOWN_HALL,
  (int)COLONY_BUILDING_TOWN_HALL_2,
  (int)COLONY_BUILDING_TOWN_HALL_3
};

static void col1_apply_colony_buildings(
  ColonizeColonyPool* pool,
  ColonizeColony* colony,
  const ColonizeCol1Buildings* b
) {
  col1_apply_chain_bits(pool, colony, COLONIES_CHAIN_FORTIFICATION, 3, b->fortification);
  col1_apply_chain_bits(pool, colony, COLONIES_CHAIN_ARMORY, 3, b->armory);
  col1_apply_chain_bits(pool, colony, COLONIES_CHAIN_DOCKS, 3, b->docks);
  /*
   * The full 3-bit town_hall group = @BUILDING rows 9/10/11 (the save's
   * building mask is bit-per-row, FUN_15eb_035e). All 916 colonies in
   * original_saves read exactly 1, because DOS's build menu can never offer
   * rows 10/11 — but a save that does carry them makes DOS work a 12- or
   * 20-plot ring (colonies_work_plot_count, port_bugs.md #593), so decode all
   * three rather than bit 0 alone.
   */
  col1_apply_building_bits(pool, colony, k_col1_town_hall_rows, 3, b->town_hall);
  col1_apply_chain_bits(pool, colony, COLONIES_CHAIN_SCHOOL, 3, b->schoolhouse);
  /*
   * Warehouse Expansion has no bit of its own in DOS: FUN_364b_0114 only INCs
   * the level counter at colony +0x95 for it, and FUN_15eb_3650 gates a second
   * expansion on the resulting capacity (`> 299`) rather than on ownership.
   * Every real DOS save agrees — across 977 colonies in original_saves the
   * warehouse mask is only ever 0 or 1, with 95 of them carrying
   * warehouse_level 2. So take tier 0 from the bit and tier 1 from the level.
   * Same shape for the Capitol (+0x96), which is moot in practice: that
   * building is unbuildable, and its mask is 0 in every save.
   */
  col1_apply_chain_bits(pool, colony, COLONIES_CHAIN_WAREHOUSE, 1, b->warehouse);
  if (colony->warehouse_level >= 2u) {
    col1_apply_chain_bits(pool, colony, COLONIES_CHAIN_WAREHOUSE, 2, 0x3u);
  }
  col1_apply_chain_bits(pool, colony, COLONIES_CHAIN_CAPITOL, 2, b->capitol);
  if (colony->capitol_level >= 1u) {
    col1_apply_chain_bits(pool, colony, COLONIES_CHAIN_CAPITOL, 1, 0x1u);
  }
  if (colony->capitol_level >= 2u) {
    col1_apply_chain_bits(pool, colony, COLONIES_CHAIN_CAPITOL, 2, 0x3u);
  }
  if (b->stables) {
    col1_apply_chain_bits(pool, colony, COLONIES_CHAIN_STABLE, 1, 1);
  }
  if (b->custom_house) {
    col1_apply_chain_bits(pool, colony, COLONIES_CHAIN_CUSTOM_HOUSE, 1, 1);
  }
  col1_apply_chain_bits(pool, colony, COLONIES_CHAIN_PRESS, 2, b->printing_press);
  col1_apply_chain_bits(pool, colony, COLONIES_CHAIN_WEAVER, 3, b->weavers_house);
  col1_apply_chain_bits(pool, colony, COLONIES_CHAIN_TOBACCONIST, 3, b->tobacconists_house);
  col1_apply_chain_bits(pool, colony, COLONIES_CHAIN_RUM, 3, b->rum_distillers_house);
  col1_apply_chain_bits(pool, colony, COLONIES_CHAIN_FUR, 3, b->fur_traders_house);
  col1_apply_chain_bits(pool, colony, COLONIES_CHAIN_CARPENTER, 2, b->carpenters_shop);
  col1_apply_chain_bits(pool, colony, COLONIES_CHAIN_CHURCH, 2, b->church);
  col1_apply_chain_bits(pool, colony, COLONIES_CHAIN_BLACKSMITH, 3, b->blacksmiths_house);
}

static void col1_encode_colony_buildings(
  const ColonizeColonyPool* pool,
  const ColonizeColony* colony,
  ColonizeCol1Buildings* out
) {
  if (!out) {
    return;
  }
  /*
   * Read-modify-write: the export path hands us the matching record out of
   * the loaded save, so bits this port does not model must survive rather
   * than be zeroed (smell audit #80/#81).
   */
  const ColonizeCol1Buildings prev = *out;
  memset(out, 0, sizeof(*out));
  if (!pool || !colony) {
    *out = prev;
    return;
  }
  out->fortification = col1_encode_chain_bits(pool, colony, COLONIES_CHAIN_FORTIFICATION, 3);
  out->armory = col1_encode_chain_bits(pool, colony, COLONIES_CHAIN_ARMORY, 3);
  out->docks = col1_encode_chain_bits(pool, colony, COLONIES_CHAIN_DOCKS, 3);
  out->town_hall = col1_encode_building_bits(pool, colony, k_col1_town_hall_rows, 3);
  out->schoolhouse = col1_encode_chain_bits(pool, colony, COLONIES_CHAIN_SCHOOL, 3);
  /* Tier 1 lives in warehouse_level, never in the bitfield — see the decode. */
  out->warehouse = col1_encode_chain_bits(pool, colony, COLONIES_CHAIN_WAREHOUSE, 1);
  out->stables = col1_encode_chain_bits(pool, colony, COLONIES_CHAIN_STABLE, 1) ? 1u : 0u;
  out->custom_house =
    col1_encode_chain_bits(pool, colony, COLONIES_CHAIN_CUSTOM_HOUSE, 1) ? 1u : 0u;
  out->printing_press = col1_encode_chain_bits(pool, colony, COLONIES_CHAIN_PRESS, 2);
  out->weavers_house = col1_encode_chain_bits(pool, colony, COLONIES_CHAIN_WEAVER, 3);
  out->tobacconists_house = col1_encode_chain_bits(pool, colony, COLONIES_CHAIN_TOBACCONIST, 3);
  out->rum_distillers_house = col1_encode_chain_bits(pool, colony, COLONIES_CHAIN_RUM, 3);
  out->fur_traders_house = col1_encode_chain_bits(pool, colony, COLONIES_CHAIN_FUR, 3);
  out->carpenters_shop = col1_encode_chain_bits(pool, colony, COLONIES_CHAIN_CARPENTER, 2);
  out->church = col1_encode_chain_bits(pool, colony, COLONIES_CHAIN_CHURCH, 2);
  out->blacksmiths_house = col1_encode_chain_bits(pool, colony, COLONIES_CHAIN_BLACKSMITH, 3);
  /*
   * Capitol: unbuildable in DOS and 0 in all 916 original-save colonies, and
   * DOS carries both its tiers in the +0x96 level counter (FUN_364b_0114 INCs
   * it for build ids 0x1e/0x1f), which the export writes separately — so the
   * mask is never *derived* here. But the decoder honours both bits, so carry
   * whatever the record held rather than hard-zeroing it and losing an
   * out-of-spec save's state on a read-modify-write (smell audit #80). Same
   * for the 6 pad bits past building 41, which the memset had been dropping.
   */
  out->capitol = prev.capitol;
  out->unused05 = prev.unused05;
}

/* ===================== Unit-type/ship-root mapping & runtime template init (col1_unit_type_to_runtime .. col1_bridge_init_template) ===================== */
static int col1_unit_type_to_runtime(const ColonizeUnitPool* units, uint8_t col1_type) {
  if (!units || units->type_count <= 0) {
    return -1;
  }
  if ((int)col1_type < units->type_count) {
    return (int)col1_type;
  }
  return 0;
}

static bool col1_unit_is_map_tile_record(const ColonizeCol1Save* save, int unit_idx) {
  if (!save || !save->unit || unit_idx < 0 || unit_idx >= (int)save->head.unit_count) {
    return false;
  }
  const ColonizeCol1Unit* u = &save->unit[unit_idx];
  return u->x < 200 && u->y < 200 && u->x < save->head.map_size_x &&
         u->y < save->head.map_size_y;
}

/*
 * Col1's normal-tile transport_chain is the DOS tile chain. Preserve its
 * oldest-to-newest order as runtime arrival order so FUN_281f_07e0 resolves
 * the same tail after import. The Europe sentinel lanes and their ship/pax
 * chains do not participate in map tile-head lookup.
 */
static bool col1_restore_tile_stack_order(
  const ColonizeCol1Save* save,
  ColonizeUnitPool* units,
  const int* id_by_index
) {
  const int count = (int)save->head.unit_count;
  bool* visited = count > 0 ? calloc((size_t)count, sizeof(bool)) : NULL;
  if (count > 0 && !visited) {
    return false;
  }
  for (int i = 0; i < count; ++i) {
    if (!col1_unit_is_map_tile_record(save, i) || visited[i]) {
      continue;
    }
    const int prev = save->unit[i].transport_chain.prev_unit_idx;
    if (col1_unit_is_map_tile_record(save, prev) && save->unit[prev].x == save->unit[i].x &&
        save->unit[prev].y == save->unit[i].y) {
      continue;
    }
    int current = i;
    for (int steps = 0; steps < count; ++steps) {
      if (!col1_unit_is_map_tile_record(save, current) || visited[current] ||
          save->unit[current].x != save->unit[i].x ||
          save->unit[current].y != save->unit[i].y) {
        break;
      }
      visited[current] = true;
      if (id_by_index && id_by_index[current] >= 0) {
        units_tile_stack_arrive(units, id_by_index[current]);
      }
      const int next = save->unit[current].transport_chain.next_unit_idx;
      if (!col1_unit_is_map_tile_record(save, next) || save->unit[next].x != save->unit[i].x ||
          save->unit[next].y != save->unit[i].y) {
        break;
      }
      current = next;
    }
  }
  /* Malformed or old partial chains still get deterministic pool order. */
  for (int i = 0; i < count; ++i) {
    if (!col1_unit_is_map_tile_record(save, i) || visited[i]) {
      continue;
    }
    visited[i] = true;
    if (id_by_index && id_by_index[i] >= 0) {
      units_tile_stack_arrive(units, id_by_index[i]);
    }
  }
  /* Europe lanes use the same link words for sibling hull/loose-unit order
   * as well as passenger membership. Preserve the saved physical walk so a
   * later sentinel-to-sentinel move and capture does not silently sort the
   * fleet by record index (fresh 1585: hulls 40->4 stay 40->4). */
  for (int i = 0; i < count; ++i) {
    const ColonizeCol1Unit* start = &save->unit[i];
    if (start->x < 200 || start->y < 200 || visited[i]) {
      continue;
    }
    const int prev = start->transport_chain.prev_unit_idx;
    if (prev >= 0 && prev < count && save->unit[prev].x == start->x &&
        save->unit[prev].y == start->y) {
      continue;
    }
    int current = i;
    for (int steps = 0; steps < count; ++steps) {
      if (current < 0 || current >= count || visited[current] ||
          save->unit[current].x != start->x || save->unit[current].y != start->y) {
        break;
      }
      visited[current] = true;
      if (id_by_index && id_by_index[current] >= 0) {
        units_tile_stack_arrive(units, id_by_index[current]);
      }
      current = save->unit[current].transport_chain.next_unit_idx;
    }
  }
  for (int i = 0; i < count; ++i) {
    if ((save->unit[i].x < 200 || save->unit[i].y < 200) || visited[i]) {
      continue;
    }
    visited[i] = true;
    if (id_by_index && id_by_index[i] >= 0) {
      units_tile_stack_arrive(units, id_by_index[i]);
    }
  }
  free(visited);
  return true;
}

static int col1_find_ship_root(const ColonizeCol1Unit* units, int count, int start) {
  /* Walk next first: a passenger precedes its hull (pax -> ... -> hull, the
   * shape the capture writes). In a lane chain holding two hulls the prev walk
   * crosses into the previous hull: fresh 1582's 59 -> Caravel -> 49 -> 56 ->
   * 58 -> Merchantman handed the Caravel all four Dragoons. Prev is the
   * fallback for fleets chained hull -> pax -> pax (hull at the head). */
  for (int pass = 0; pass < 2; ++pass) {
    int i = start;
    for (int guard = 0; guard < count + 2; ++guard) {
      if (i < 0 || i >= count) {
        break;
      }
      const uint8_t t = units[i].type;
      if (t >= 13 && t <= 18) {
        return i;
      }
      const int step = pass == 0 ? units[i].transport_chain.next_unit_idx
                                 : units[i].transport_chain.prev_unit_idx;
      if (step < 0 || step == i) {
        break;
      }
      i = step;
    }
  }
  return -1;
}

bool col1_bridge_init_template(
  ColonizeCol1Save* save,
  uint16_t map_w,
  uint16_t map_h,
  char* err,
  size_t err_size
) {
  if (!save) {
    COL1_FAIL(err, err_size, "null save");
  }
  col1_save_free(save);
  col1_save_init(save);
  memset(&save->head, 0, sizeof(save->head));
  col1_save_stamp_head(&save->head);
  col1_save_reset_nation_slots(&save->head);
  /* FUN_75c2_235c raw 121528-121530: the Crown-war stamps DS:0x53c8 start at 0xffff. */
  for (int i = 0; i < 4; ++i) {
    save->head.nation_relation[i] = -1;
  }
  /* Unrecruited founding fathers are -1 in DOS saves (not nation 0). */
  for (int i = 0; i < (int)COLONIZE_COL1_FF_COUNT; ++i) {
    save->head.founding_father[i] = -1;
  }
  save->head.map_size_x = map_w;
  save->head.map_size_y = map_h;
  /* DS:0x5396 not written yet: readers and the first capture take the turn pass's
   * value (the human), not England's 0 (port_bugs.md #1573). */
  save->head.curr_nation_map_view = 0xffffu;
  save->head.year = 1492;
  save->head.turn = 0;
  save->head.colony_count = 0;
  save->head.unit_count = 0;
  save->head.tribe_count = 0;
  save->head.difficulty = 0;
  save->player[0].control = 0;
  save->player[0].name[0] = '\0';
  save->player[0].country_name[0] = '\0';
  for (int i = 1; i < (int)COLONIZE_COL1_NATION_COUNT; ++i) {
    save->player[i].control = 1;
  }
  if (!col1_save_alloc_sections(save, err, err_size)) {
    return false;
  }
  memset(save->map.path, 0xFF, save->map.tile_count); /* unvisited */
  return true;
}

/* ===================== Map occupancy/density sync & unit MP helpers (col1_occupancy_or_xy .. col1_bridge_unit_max_mp) ===================== */
static void col1_occupancy_or_xy(
  ColonizeCol1Save* save,
  ColonizeWorldMap* map,
  int width,
  int height,
  int x,
  int y,
  uint8_t bit
) {
  if (bit == 0 || x < 0 || y < 0 || x >= width || y >= height) {
    return;
  }
  const size_t idx = (size_t)y * (size_t)width + (size_t)x;
  if (save && save->map.mask && idx < save->map.tile_count) {
    save->map.mask[idx] = (uint8_t)(save->map.mask[idx] | bit);
  }
  if (map) {
    map_occupancy_set_layer2(map, x, y, bit, true);
  }
}

/*
 * Rebuild Col1 mask / live layer2 occupancy bits (has_unit / has_city) from
 * live units, colonies, and tribe villages. Clears bits 0-1 then sets them;
 * preserves road/plow/suppress/purchased/pacific and other high mask bits.
 * Pass NULL for save or map to skip that side. Required before OpenCol->DOS write.
 * tribe_save supplies village tiles (may be the same pointer as save, or a
 * const apply-time snapshot when save is NULL).
 */
static void col1_bridge_sync_map_occupancy(
  ColonizeCol1Save* save,
  ColonizeWorldMap* map,
  const ColonizeUnitPool* units,
  const ColonizeColonyPool* colonies,
  const ColonizeCol1Save* tribe_save
) {
  int width = 0;
  int height = 0;
  size_t tile_count = 0;
  if (save && save->map.mask && save->head.map_size_x > 0 && save->head.map_size_y > 0) {
    width = (int)save->head.map_size_x;
    height = (int)save->head.map_size_y;
    tile_count = save->map.tile_count;
  } else if (map && map->layer2) {
    width = (int)map->width;
    height = (int)map->height;
    tile_count = map->tile_count;
  } else {
    return;
  }

  /* Clear occupancy bits; keep road/plow/suppress/purchased/pacific/etc. */
  if (save && save->map.mask) {
    for (size_t i = 0; i < tile_count; ++i) {
      save->map.mask[i] = (uint8_t)(save->map.mask[i] & (uint8_t)~0x03u);
    }
  }
  if (map && map->layer2) {
    for (size_t i = 0; i < tile_count && i < map->tile_count; ++i) {
      map->layer2[i] = (uint8_t)(map->layer2[i] & (uint8_t)~0x03u);
    }
  }

  if (units) {
    for (int i = 0; i < units_slot_end(units); ++i) {
      const ColonizeUnit* u = &units->units[i];
      if (!units_is_on_map(u)) {
        continue;
      }
      /* Europe dock sentinels (x/y >= 200) are off the playable map grid. */
      if (units_coords_in_europe_park(u->x, u->y)) {
        continue;
      }
      col1_occupancy_or_xy(save, map, width, height, u->x, u->y, MAP_OCCUPANCY_HAS_UNIT);
      /*
       * FUN_1427_02ca / FUN_137f_0228: euro unit tiles must carry owner nibble.
       * Human fleets that sailed without claiming left ocean as path=fx; DOS then
       * peels the transport stack on select/move (patch F: path=01 fixes it).
       * Natives: AI already stamps owners; village tiles keep tribe high nibble.
       */
      if (u->nation_id >= 0 && u->nation_id < 4 && u->x >= 0 && u->y >= 0 && u->x < width &&
          u->y < height) {
        const size_t ti = (size_t)u->y * (size_t)width + (size_t)u->x;
        const uint8_t hi = (uint8_t)(((unsigned)u->nation_id & MAP_L3_OWNER_MASK) << MAP_L3_OWNER_SHIFT);
        if (save && save->map.path && ti < tile_count) {
          save->map.path[ti] = (uint8_t)((save->map.path[ti] & MAP_L3_CONTINENT_MASK) | hi);
        }
        map_set_owner_nibble(map, (int)u->x, (int)u->y, u->nation_id);
      }
    }
  }

  if (colonies) {
    for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
      const ColonizeColony* c = &colonies->colonies[i];
      if (!c->active) {
        continue;
      }
      col1_occupancy_or_xy(save, map, width, height, c->x, c->y, MAP_OCCUPANCY_HAS_CITY);
    }
  }

  if (!tribe_save) {
    tribe_save = save;
  }
  if (tribe_save && tribe_save->tribe) {
    for (uint16_t i = 0; i < tribe_save->head.tribe_count; ++i) {
      const ColonizeCol1Tribe* tr = &tribe_save->tribe[i];
      col1_occupancy_or_xy(
        save, map, width, height, (int)tr->x, (int)tr->y, MAP_OCCUPANCY_HAS_CITY
      );
      /*
       * DOS invariant (every DOS-authored save): village tile path high nibble
       * == tribe nation_id (4..11). A euro nibble (<4) on a village tile makes
       * FUN_15eb_0a76 expect a colony record there and raise @COLONYFLAG on
       * first tile lookup. Heal unconditionally — stray euro stamps came from
       * reveal-ring claims crossing village tiles.
       */
      if (tr->x < width && tr->y < height) {
        const size_t ti = (size_t)tr->y * (size_t)width + (size_t)tr->x;
        const uint8_t hi = (uint8_t)(((unsigned)tr->nation_id & MAP_L3_OWNER_MASK) << MAP_L3_OWNER_SHIFT);
        if (save && save->map.path && ti < tile_count) {
          save->map.path[ti] = (uint8_t)((save->map.path[ti] & MAP_L3_CONTINENT_MASK) | hi);
        }
        map_set_owner_nibble(map, (int)tr->x, (int)tr->y, tr->nation_id);
      }
    }
  }
}

/*
 * Synthesize Col1 mask density bits (suppress/purchased/pacific) from live
 * terrain + layer2 (FUN_684c_08c0 / FUN_137f_015e). Preserves purchased when
 * neither plane tracks a clear; ORs layer2 deplete/purchase/pacific.
 */
static void col1_bridge_sync_map_density(ColonizeCol1Save* save, const ColonizeWorldMap* map) {
  if (!save || !save->map.mask || !map || !map->terrain) {
    return;
  }
  if (save->head.map_size_x != map->width || save->head.map_size_y != map->height) {
    return;
  }
  const int w = (int)map->width;
  const int h = (int)map->height;
  const int pacific_xmax = w / 2;
  const size_t n = save->map.tile_count < map->tile_count ? save->map.tile_count : map->tile_count;
  /* A loaded DOS map already carries its density mask. The procedural
   * offshore/Pacific fallback is for blank export templates only; applying
   * it to the seed-100 DOS map invented suppress on 2,070 ocean tiles. */
  bool blank_density = true;
  for (size_t i = 0; i < n; ++i) {
    /* #1466: map_gen_pacific_and_suppress already stamped layer2 (generated
     * and .MP maps alike); synthesizing on top re-adds the ungated suppress. */
    const uint8_t l2 = map->layer2 ? map->layer2[i] : 0u;
    if (((save->map.mask[i] | l2) & (0x04u | 0x20u)) != 0) {
      blank_density = false;
      break;
    }
  }

  for (size_t i = 0; i < n; ++i) {
    const int x = (int)(i % (size_t)w);
    const int y = (int)(i / (size_t)w);
    uint8_t m = save->map.mask[i];
    const uint8_t purchased = (uint8_t)(m & 0x10u);
    /* Recompute suppress + pacific; keep purchased unless layer2 knows better. */
    m = (uint8_t)(m & (uint8_t)~(0x04u | 0x20u));

    const uint8_t l2 = (map->layer2 && i < map->tile_count) ? map->layer2[i] : 0u;
    if ((l2 & MAP_LAYER2_SUPPRESS) != 0) {
      m = (uint8_t)(m | 0x04u);
    }
    if ((l2 & MAP_LAYER2_PACIFIC) != 0) {
      m = (uint8_t)(m | 0x20u);
    }
    if ((l2 & MAP_LAYER2_PURCHASED) != 0) {
      m = (uint8_t)(m | 0x10u);
    } else {
      m = (uint8_t)(m | purchased);
    }

    /* FUN_684c_08c0 western pacific walk (param_1==0 → width/2). */
    if (blank_density && x >= 1 && x < pacific_xmax && y >= 1 && y < h - 1) {
      int western_water = 1;
      for (int wx = 1; wx <= x; ++wx) {
        if (!col1_mask_is_water_mp(map->terrain[(size_t)y * (size_t)w + (size_t)wx])) {
          western_water = 0;
          break;
        }
      }
      if (western_water) {
        m = (uint8_t)(m | 0x20u);
      }
    }

    /* Offshore suppress: water carrying a prime resource (FUN_684c_08c0 raw
     * 107099-107124 gate FUN_281f_0718 = FUN_137f_04b0 != -1, #1673) with no
     * inset land neighbour in the 20-ring. Same gate as map_gen.c. */
    if (blank_density && col1_mask_is_water_mp(map->terrain[i]) &&
        map_dos_resource_at(map, x, y) != -1) {
      int has_land = 0;
      for (int k = 0; k < 20; ++k) {
        const int nx = x + MAP_RING20_DX[k];
        const int ny = y + MAP_RING20_DY[k];
        if (nx < 1 || ny < 1 || nx >= w - 1 || ny >= h - 1) {
          continue;
        }
        if (!col1_mask_is_water_mp(map->terrain[(size_t)ny * (size_t)w + (size_t)nx])) {
          has_land = 1;
          break;
        }
      }
      if (!has_land) {
        m = (uint8_t)(m | 0x04u);
      }
    }

    save->map.mask[i] = m;
  }
}

/*
 * Max MP for the col1 +0x05 moves_spent conversion, both directions.
 *
 * FUN_1427_065a: a ship gets +3 thirds when the owner's capability bit 5
 * (Magellan) is set. units_max_mp() answers the same question but reads it
 * off the units module's bound FF save (g_units_ff_col1), which tools and
 * unit tests never bind — export then used the un-bumped max while import
 * (which reads the save in hand) added the +3, so every capture/apply cycle
 * handed Magellan ships 3 free thirds. Both sides now derive it from the
 * save being written/read, so the round trip is lossless either way.
 */
static int col1_bridge_unit_max_mp(
  const ColonizeUnitType* ut, int nation_id, const ColonizeCol1Save* save
) {
  int total = units_type_max_mp(ut);
  if (ut && ut->domain == COLONIZE_UNIT_DOMAIN_SEA && save && nation_id >= 0 && nation_id <= 3 &&
      founding_fathers_nation_has(save, nation_id, FF_FERDINAND_MAGELLAN)) {
    total += UNITS_MP_PER_TILE;
  }
  return total;
}

/* ===================== COL1 -> runtime apply (save import) (col1_bridge_apply_head .. col1_bridge_apply_w) ===================== */
/* port_bugs.md #1107: col1_bridge_apply_w is a dispatcher over the record-family
 * stages below (file order = the original body order). Cross-stage locals live
 * in Col1ApplyCtx (col1_bridge_internal.h). */

/* Head: argument/size checks, hostility re-sync, result header, map_alloc. */
COLONIZE_INTERNAL Col1StageStatus col1_bridge_apply_head(Col1ApplyCtx* ctx) {
  const ColonizeCol1Save* save = ctx->save;
  ColonizeWorldMap* map = ctx->map;
  ColonizeUnitPool* units = ctx->units;
  ColonizeColonyPool* colonies = ctx->colonies;
  char* err = ctx->err;
  const size_t err_size = ctx->err_size;
  ColonizeCol1BridgeResult* local = &ctx->local;
  if (!save || !map || !units || !colonies) {
    COL1_STAGE_FAIL(err, err_size, "col1_bridge_apply bad args");
  }
  if (save->head.map_size_x == 0 || save->head.map_size_y == 0 ||
      save->head.map_size_x > 255 || save->head.map_size_y > 255) {
    COL1_STAGE_FAIL(err, err_size, "unsupported map size %ux%u", save->head.map_size_x, save->head.map_size_y);
  }
  if (!save->map.tile || save->map.tile_count !=
                           (size_t)save->head.map_size_x * (size_t)save->head.map_size_y) {
    COL1_STAGE_FAIL(err, err_size, "save map layers incomplete");
  }
  memset(local, 0, sizeof(*local));
  local->year = save->head.year;
  local->autumn = save->head.autumn;
  local->turn_number = save->head.turn;
  local->human_nation = col1_find_human_nation(save);
  /*
   * Two separate DS word pairs, imported to their own runtime fields:
   * stuff.x/y (DS:0x8540/0x853e) is the focus tile the map cursor sits on,
   * stuff.viewport_x/y (DS:0x17c/0x17e) is the camera centre. They genuinely
   * differ in real DOS saves (see the capture side's survey), so the old
   * "prefer viewport, fall back to focus" read for the cursor put the cursor
   * wherever the camera happened to be (smell audit #79). A blank template
   * carries 0/0 for the camera: fall back to the focus tile there.
   */
  local->cursor_x = (int)save->stuff.x;
  local->cursor_y = (int)save->stuff.y;
  local->view_x = save->stuff.viewport_x ? (int)save->stuff.viewport_x : local->cursor_x;
  local->view_y = save->stuff.viewport_y ? (int)save->stuff.viewport_y : local->cursor_y;

  if (!map_alloc(
        map,
        (uint8_t)save->head.map_size_x,
        (uint8_t)save->head.map_size_y,
        err,
        err_size
      )) {
    return COL1_STAGE_ABORT;
  }
  return COL1_STAGE_OK;
}

/* Map planes: tile/mask/path -> terrain/improve/layer2/layer3, seen. */
COLONIZE_INTERNAL void col1_bridge_apply_map_planes(Col1ApplyCtx* ctx) {
  const ColonizeCol1Save* save = ctx->save;
  ColonizeWorldMap* map = ctx->map;
  /*
   * post_map.prime_resource_seed (FUN_684c_08c0 mapgen) drives special-
   * resource + rumour placement (map_resource_type_at_ex /
   * map_procedural_rumour_at) — without this, those hash off a hardcoded
   * MAP_RESOURCE_SEED_DEFAULT (100, this project's own mapgen-fixture
   * seed) instead of the save's real one, so every loaded campaign save
   * whose map wasn't generated with seed 100 gets resource/rumour
   * placement for the *wrong* map. Player-confirmed 2026-08-16
   * (colony-prod-tests, seed 541): tiles the real DOS map special-cased
   * (Prime Tobacco etc.) read as plain terrain here, undercounting yield.
   *
   * DOS never saves 0 (range(1,0x7fff)), but port Americas games before
   * 2026-10-22 did. Map 0 to the default the rumour/resource hash already
   * falls back to, so FUN_137f_0598's nonzero-seed gate (native rumour skip,
   * Euro mover LCR roll) sees the same rumours the map draws. With 0 there,
   * Braves walked over every rumour and the visitor nibble below erased it
   * on the next load (campaign5: 27 of 36 rumours by turn 49).
   */
  map->prime_resource_seed = save->post_map.prime_resource_seed != 0
                               ? save->post_map.prime_resource_seed
                               : MAP_RESOURCE_SEED_DEFAULT;
  for (size_t i = 0; i < save->map.tile_count; ++i) {
    map->terrain[i] = col1_tile_to_mp_terrain(save->map.tile[i]);
    if (map->improve && save->map.mask) {
      const uint8_t m = save->map.mask[i];
      uint8_t flags = 0;
      /* Road in mask is 0x08 only — 0x04 is the prime-SUPPRESS bit
       * (ColonizeCol1Mask.suppress, MAP_LAYER2_SUPPRESS; village/capital
       * occupancy is 0x02, has_city). Checking 0x0c (0x04|0x08) here falsely
       * flagged any tile with the suppress bit set — including plain ocean
       * tiles — as having a road. Player-reported: (47,31)/(53,32)/(55,34)/
       * (55,37) in dutch-reports.SAV, all mask=0x04, all ocean, all wrongly
       * roaded. (This comment said "village/capital occupancy" until
       * 2026-09-09, smell audit #77 — prose only; the code below has always
       * mapped 0x04 to MAP_LAYER2_SUPPRESS.) */
      if ((m & 0x08u) != 0) {
        flags = (uint8_t)(flags | MAP_IMPROVE_ROAD);
      }
      if ((m & 0x40u) != 0) {
        flags = (uint8_t)(flags | MAP_IMPROVE_PLOWED);
      }
      map->improve[i] = flags;
      /*
       * Col1 mask bits 0x01/0x02 are unit/village-capital occupancy (same as
       * runtime layer2 & 3) and 0x04 is prime-suppress (MAP_LAYER2_SUPPRESS,
       * same value both sides). Road is mask 0x08 (kept in improve[], since
       * layer2 0x08 is the runtime rumour-cleared stand-in); plowed is mask
       * 0x40 and stays at its real bit.
       */
      if (map->layer2) {
        map->layer2[i] = (uint8_t)(m & (uint8_t)(0x03u | 0x04u | MAP_LAYER2_PURCHASED |
                                                  MAP_LAYER2_PACIFIC | MAP_LAYER2_PLOWED));
      }
    }
    /* Col1 path = continent (lo) | owner/visitor (hi); runtime layer3 same. */
    if (map->layer3 && save->map.path) {
      map->layer3[i] = save->map.path[i];
    }
    /*
     * Lost City Rumours are purely procedural (map_procedural_rumour_at:
     * a hash of position + prime_resource_seed) with no dedicated
     * "already explored" bit anywhere in the Col1 tile/mask format —
     * map_clear_rumour instead sets our own runtime-only layer2 bit
     * (MAP_LAYER2_LCR_CONSUMED) the moment a unit resolves one live.
     * That bit starts zero on every fresh import, so a save carrying a
     * rumour some unit already stood on and resolved in DOS shows it as
     * freshly unexplored again. Player-reported: dutch-reports.SAV — every
     * already-explored rumour mound still stood on load.
     * Fix: reuse path's own visitor-history nibble (0xf = nobody has ever
     * occupied this tile) as the "already explored" signal, same source
     * units_resolve_lcr_rumour's own live occupancy tracking (units_map_
     * set_owner_nibble) writes to — resolving a rumour always means a
     * unit stood right on top of it, so "has anyone ever visited" implies
     * "any rumour here was already triggered". Harmless to set on a
     * non-rumour tile too: map_has_rumour_at's hash check still gates
     * everything downstream of this bit.
     */
    if (map->layer2 && save->map.path && (save->map.path[i] >> 4) != 0x0fu) {
      map->layer2[i] = (uint8_t)(map->layer2[i] | MAP_LAYER2_LCR_CONSUMED);
    }
  }
  if (save->map.seen) {
    map_seen_from_col1(map, save->map.seen, save->map.tile_count);
  } else {
    map_reveal_all(map, -1);
  }
}

/* Colonies: name-counter reset, then records + colonists + buildings + stock. */
COLONIZE_INTERNAL void col1_bridge_apply_colonies(Col1ApplyCtx* ctx) {
  const ColonizeCol1Save* save = ctx->save;
  ColonizeUnitPool* units = ctx->units;
  ColonizeColonyPool* colonies = ctx->colonies;
  ColonizeCol1BridgeResult* local = &ctx->local;
  /* Colonies — soft-reset actives, keep name/building catalogs. */
  {
    int name_count[4];
    int name_next[4];
    char names_backup[4][COLONIZE_COLONY_NAMES_MAX][COLONIZE_COLONY_NAME_MAX];
    ColonizeBuildingType buildings_backup[COLONIZE_BUILDING_TYPES_MAX];
    const int building_type_count = colonies->building_type_count;
    memcpy(name_count, colonies->name_count, sizeof(name_count));
    memcpy(name_next, colonies->name_next, sizeof(name_next));
    memcpy(names_backup, colonies->names, sizeof(names_backup));
    memcpy(buildings_backup, colonies->building_types, sizeof(buildings_backup));
    colonies_init(colonies);
    memcpy(colonies->names, names_backup, sizeof(names_backup));
    memcpy(colonies->name_count, name_count, sizeof(name_count));
    memcpy(colonies->name_next, name_next, sizeof(name_next));
    memcpy(colonies->building_types, buildings_backup, sizeof(buildings_backup));
    colonies->building_type_count = building_type_count;
    /*
     * port_bugs.md #268: the name counter belongs to the SAVE, not the session —
     * loading must reset it, or names keep advancing across reloads. Base
     * it on player.founded_colonies (what the found paths bump); for legacy
     * saves that never tracked the human's counter, fall back to the
     * highest COLONY.TXT name a loaded colony of that nation still carries.
     */
    for (int n = 0; n < 4; ++n) {
      int next = (int)save->player[n].founded_colonies;
      for (uint16_t ci = 0; ci < save->head.colony_count; ++ci) {
        const ColonizeCol1Colony* sc = &save->colony[ci];
        if ((int)sc->nation_id != n) {
          continue;
        }
        char cname[COLONIZE_COLONY_NAME_MAX];
        /* Bound by the SAVE field, not the destination: COL1 colony names are
         * a fixed 24-byte slot that need not be NUL-terminated, so copying up
         * to the wider live buffer would run into the next record fields. */
        str_copy_trunc(cname, sizeof(sc->name), sc->name);
        for (int k = 0; k < colonies->name_count[n]; ++k) {
          if (strcmp(colonies->names[n][k], cname) == 0 && k + 1 > next) {
            next = k + 1;
          }
        }
      }
      colonies->name_next[n] = next;
    }
  }

  for (int i = 0; i < (int)save->head.colony_count; ++i) {
    if (colonies->colony_count >= COLONIZE_COLONIES_MAX) {
      diag_warn("col1 import: truncating colonies at %d", COLONIZE_COLONIES_MAX);
      break;
    }
    const ColonizeCol1Colony* src = &save->colony[i];
    ColonizeColony* dst = &colonies->colonies[colonies->colony_count];
    memset(dst, 0, sizeof(*dst));
    dst->id = colonies->next_id++;
    dst->active = true;
    dst->x = src->x;
    dst->y = src->y;
    /* 24-byte save slot, possibly unterminated — see the cname copy above. */
    str_copy_trunc(dst->name, sizeof(src->name), src->name);
    dst->nation_id = src->nation_id;
    dst->population = src->population;
    dst->hammers = src->hammers;
    /* Raw COL1 code == NAMES.TXT @BUILDING file-order index directly — the
     * pool's own load order (colonies_load_buildings iterates the file
     * top-to-bottom), confirmed against dutch-reports.SAV/its Construction-
     * tab goldens: Recife's raw code 6 golden-shows "Docks" (@BUILDING's
     * 7th, 0-indexed 6th, entry), not "Stockade" (index 0) — an earlier
     * "COL1 Stockade id is 6" special case here was wrong (unverified
     * guess predating any Construction-tab golden) and silently
     * mis-tracked any colony actually building Docks as building a
     * Stockade instead. A code past the table's own range (41, the last
     * entry) encodes a buildable *unit* instead (New Amsterdam's golden:
     * 42 = Artillery) — colonies_building_type returns NULL for those;
     * colony_screen.c special-cases the one golden-confirmed unit code for
     * display only, see its comment. */
    if (src->building_in_production == 0xFF) {
      dst->building_in_production = -1;
    } else {
      dst->building_in_production = (int)src->building_in_production;
    }
    for (int c = 0; c < COLONIZE_CARGO_COUNT; ++c) {
      dst->stock[c] = src->stock[c];
    }
    {
      /* ColonizeCol1CustomHouse is 2 bytes packed — same bit layout as runtime mask. */
      uint16_t bits = 0;
      memcpy(&bits, &src->custom_house, sizeof(bits));
      dst->custom_house_bits = bits;
    }
    dst->labor_shortage = src->labor_shortage;
    dst->garrison_quota = src->garrison_quota;
    memcpy(dst->pop_on_map, src->visible_to_euro, sizeof(dst->pop_on_map));
    memcpy(dst->fort_on_map, src->fortification_on_map, sizeof(dst->fort_on_map));
    dst->specialty_cargo = src->specialty_cargo;
    dst->cargo_idle_turns = src->cargo_idle_turns;
    dst->improve_timer = src->improve_timer;
    dst->build_ai_flags = src->build_ai_flags;
    {
      uint8_t af = 0;
      memcpy(&af, &src->ai_flags, sizeof(af));
      dst->ai_flags = af;
    }
    {
      uint8_t cf = 0;
      memcpy(&cf, &src->flags, sizeof(cf));
      dst->colony_flags = cf;
    }
    dst->cargo_produced_mask = src->cargo_produced_mask;
    dst->hammers_purchased = src->hammers_purchased;
    dst->depletion_counter = src->depletion_counter;
    /* Level counters, never masks — clamp stale 3s (see the capture side). */
    dst->warehouse_level = src->warehouse_level > 2u ? 2u : src->warehouse_level;
    dst->capitol_level = src->capitol_level > 2u ? 2u : src->capitol_level;
    col1_apply_colony_buildings(colonies, dst, &src->buildings);
    const int pop = src->population > COLONIZE_COLONY_POP_MAX ? COLONIZE_COLONY_POP_MAX
                                                              : (int)src->population;
    for (int p = pop; p < COLONIZE_COLONY_POP_MAX; ++p) {
      dst->col1_tail_occupation[p] = src->occupation[p]; /* DOS stale tail */
      dst->col1_tail_profession[p] = src->profession[p];
      dst->col1_tail_turns[p] =
        (uint8_t)((p & 1) ? src->specialty[p / 2].odd : src->specialty[p / 2].even);
    }
    /*
     * All 20 plot slots load. Slots 0..7 remap to the port's clockwise ring,
     * 8..19 are identity (the runtime array keeps the DS:0xc8/0xde outer
     * order), so the record round-trips verbatim. Whether a slot above 7 is
     * ever worked is the colony's own ring size — see
     * colonies_work_plot_count / port_bugs.md #593.
     */
    for (int t = 0; t < COLONIZE_COLONY_FIELD_TILES_MAX; ++t) {
      dst->tiles[t] = -1;
    }
    /* Slots 8..19 are identity, so they carry through raw — including a
     * value no colonist matches, which must still write back byte-exact. */
    for (int t = (int)COLONIZE_COL1_COLONY_TILE_RING; t < (int)COLONIZE_COL1_COLONY_TILES; ++t) {
      dst->tiles[t] = (int8_t)src->tiles[t];
    }
    for (int p = 0; p < pop; ++p) {
      ColonizeColonist* col = &dst->colonists[p];
      col->active = true;
      col->building_type = -1;
      col->field_job = -1;
      /* COL1 profession[] is NAMES.TXT @JOB skill, not unit type. */
      col->profession = (int)src->profession[p];
      /*
       * Colony +0x60 per-colonist nibble = the education turn counter
       * (FUN_15eb_0c7a, raw 10202-10218). Load it straight into
       * turns_in_job so a save round-trips and teaching progress survives.
       */
      col->turns_in_job =
        (uint8_t)((p & 1) ? src->specialty[p / 2].odd : src->specialty[p / 2].even);
      int work_type = units_kind_type_index(units, UNITS_KIND_COLONIST);
      if (work_type < 0) {
        work_type = 0;
      }
      col->unit_type_index = work_type;
      dst->colonist_count++;
    }
    for (int ti = 0; ti < (int)COLONIZE_COL1_COLONY_TILES; ++ti) {
      const int who = (int)src->tiles[ti];
      if (who < 0 || who >= dst->colonist_count) {
        continue;
      }
      const int rti = col1_tile_index_to_runtime(ti);
      dst->tiles[rti] = (int8_t)who;
      const int occ = (int)src->occupation[who];
      if (occ >= 0 && occ < COLONIZE_FIELD_JOB_COUNT) {
        dst->colonists[who].field_job = occ;
        dst->colonists[who].building_type = -1;
      }
    }
    for (int p = 0; p < dst->colonist_count; ++p) {
      const int occ = (int)src->occupation[p];
      if (occ >= 0 && occ < COLONIZE_FIELD_JOB_COUNT && dst->colonists[p].field_job < 0) {
        dst->colonists[p].field_job = occ;
        dst->colonists[p].building_type = -1;
      }
    }
    for (int p = 0; p < dst->colonist_count; ++p) {
      if (dst->colonists[p].field_job >= 0) {
        continue;
      }
      const int occ = (int)src->occupation[p];
      /*
       * The occupation byte names a JOB, not a building, so resolve it to the
       * highest tier of that job's chain the colony actually owns. This was
       * the third hand-typed copy of the 15 upgrade chains (audit IN-24),
       * spelled highest-tier-first; colonies_building_chain() is lowest-first,
       * so col1_best_owned_chain_building walks it backwards.
       */
      int chain = -1;
      if (occ == 13) {
        chain = COLONIES_CHAIN_CARPENTER;
      } else if (occ == 9) {
        /*
         * port_bugs.md #901: DOS FUN_15eb_1068 raw 11244 writes a @JOB id 0..18
         * only; occupation bytes 27/28/29 are @BUILDING rows from a
         * pre-fix exporter that wrote port building indexes for the rum
         * chain alone, never produced by DOS. The Town-Hall salvage below
         * already catches any unresolved byte, so no alias is needed here.
         */
        chain = COLONIES_CHAIN_RUM;
      } else if (occ == 10) {
        chain = COLONIES_CHAIN_TOBACCONIST;
      } else if (occ == 11) {
        chain = COLONIES_CHAIN_WEAVER;
      } else if (occ == 12) {
        chain = COLONIES_CHAIN_FUR;
      } else if (occ == 14) {
        chain = COLONIES_CHAIN_BLACKSMITH;
      } else if (occ == 15) {
        chain = COLONIES_CHAIN_ARMORY;
      } else if (occ == 16) {
        chain = COLONIES_CHAIN_CHURCH;
      } else if (occ == 17) {
        chain = COLONIES_CHAIN_TOWN_HALL;
      } else if (occ == 18) {
        chain = COLONIES_CHAIN_SCHOOL;
      }

      if (chain >= 0) {
        int bi = col1_best_owned_chain_building(colonies, dst, chain);
        /* FUN_15eb_1068 raw 11259-11262 can assign Carpenter occupation
         * without a Carpenter building bit (port_bugs.md #922). Keep @JOB 13
         * through a load even in that damaged/imported colony shape. */
        if (bi < 0 && occ == COLONIZE_PROF_CARPENTER) {
          bi = colonies_building_row(colonies, COLONY_BUILDING_CARPENTERS_SHOP);
          if (bi < 0) {
            bi = colonies_building_row(colonies, COLONY_BUILDING_LUMBER_MILL);
          }
        }
        if (bi >= 0) {
          dst->colonists[p].building_type = bi;
        } else {
          dst->colonists[p].idle_job1 = (uint8_t)(occ + 1);
        }
      } else if (occ == (int)UNITS_JOB_COLONIST) {
        /* port_bugs.md #1557: occupation 0x13 off the plots is idle in DOS —
         * FUN_15eb_0e18 raw 11058 returns the byte, FUN_15eb_2ea0 raw 13185
         * re-seats only `< 9`, and the building draw (FUN_2f2b_14d4 raw 48302
         * FUN_281f_0ace -> FUN_2f2b_12cc raw 47968) lists only colonists whose
         * occupation is the building's job, so he works and shows nowhere.
         * Keep the byte so colonies_auto_assign_idle skips him and the save
         * round-trips 19. */
        dst->colonists[p].idle_job1 = (uint8_t)(occ + 1);
      }
      /*
       * port_bugs.md (starvation_bug.SAV) / #901: an UNRESOLVED occupation
       * byte (chain == -1, e.g. the pre-fix exporter's port building-row
       * garbage) never named a real occupation, so it is salvaged into the
       * Town Hall, uncapped, rather than left silently idle. occ 19 (plain
       * colonist) stays idle on purpose.
       *
       * A KNOWN @JOB whose building is missing (chain >= 0) stays unplaced:
       * DOS keeps the occupation byte and the job produces nothing until
       * FUN_15eb_28c8 re-seats it (america resync 99: Penobscot's Teacher
       * without a Schoolhouse made 0 bells in DOS; the old Town Hall seat
       * made 3). No workplace assignment runs here (port_bugs.md #1776).
       */
      if (dst->colonists[p].building_type < 0 && dst->colonists[p].field_job < 0 &&
          occ != (int)UNITS_JOB_COLONIST && chain < 0) {
        const int th = colonies_building_row(colonies, COLONY_BUILDING_TOWN_HALL);
        if (th >= 0 && th < COLONIZE_BUILDING_TYPES_MAX && dst->has_building[th]) {
          dst->colonists[p].building_type = th;
        }
      }
    }
    dst->population = dst->colonist_count;
    colonies->colony_count++;
    local->imported_colonies++;
  }
}

/* Units: pool reset + id/consumed maps (ctx-owned until the active-unit stage frees them). */
COLONIZE_INTERNAL Col1StageStatus col1_bridge_apply_units_reset(Col1ApplyCtx* ctx) {
  const ColonizeCol1Save* save = ctx->save;
  ColonizeUnitPool* units = ctx->units;
  char* err = ctx->err;
  const size_t err_size = ctx->err_size;
  /* Units */
  units_reset(units);
  /* The errand latch is keyed by runtime unit id; a load rebuilds the pool
   * from scratch, so drop every stale latch before the import re-seeds the
   * wagons this save actually carries (DOS's byte dies with its record). */
  ai_euro_wagon_errand_clear_all();
  int* id_by_index = NULL;
  if (save->head.unit_count > 0) {
    id_by_index = calloc((size_t)save->head.unit_count, sizeof(int));
    if (!id_by_index) {
      COL1_STAGE_FAIL(err, err_size, "oom unit index map");
    }
    for (int i = 0; i < (int)save->head.unit_count; ++i) {
      id_by_index[i] = -1;
    }
  }

  /*
   * Human ships in transit (DOS sentinel lanes, see capture): passengers
   * chained to a Bound/Expected ship stay aboard as EuropeHarborShip cargo,
   * not dock immigrants. Mark them consumed before the main walk.
   */
  bool* consumed = NULL;
  if (save->head.unit_count > 0) {
    consumed = calloc((size_t)save->head.unit_count, sizeof(bool));
    if (!consumed) {
      free(id_by_index);
      COL1_STAGE_FAIL(err, err_size, "oom unit consumed map");
    }
  }
  ctx->id_by_index = id_by_index; /* ctx write-back */
  ctx->consumed = consumed;
  return COL1_STAGE_OK;
}

static void col1_lane_chain_rank(const ColonizeCol1Save* save, uint8_t xy, int* rank);
static void col1_lane_rank_perm(const int* rank, const int* src, int count, int* perm);

/* Human Bound/Expected (and legacy harbor) lane ships + chained passengers. */
COLONIZE_INTERNAL void col1_bridge_apply_europe_lanes(Col1ApplyCtx* ctx) {
  const ColonizeCol1Save* save = ctx->save;
  ColonizeWorldMap* map = ctx->map;
  ColonizeUnitPool* units = ctx->units;
  EuropeScreen* europe = ctx->europe;
  ColonizeCol1BridgeResult* local = &ctx->local;
  bool* consumed = ctx->consumed;
  const int mirror_nation = col1_bridge_mirror_nation(save, local->human_nation);
  if (europe && mirror_nation >= 0) {
    const uint8_t n = (uint8_t)mirror_nation;
    /*
     * 228+n is the last westbound Atlantic lane, not the Europe port: the DOS
     * chain is 232+n -> 228+n -> 224+n (FUN_48d3_06ba's two
     * thunk_FUN_2a1f_0246 -> FUN_48d3_03d0 hops, raw 77965-77966) with
     * FUN_48d3_0346 dropping a departing hull at 232+n (n - 0x18) and
     * FUN_48d3_007a putting an eastbound one at 244+n (n - 0x0c). The Europe
     * port itself is 236+n — the lane the genuine COLONY02 French dock
     * colonists sit on at (237,237), and the one no FUN_48d3_03d0 call walks.
     * The new-game fleet is created at 228+n with voyage counter 0
     * (FUN_75c2_235c, raw 121612-121646), i.e. Bound with turns_left 0.
     * A hull still on 232+n is Bound too, one hop further out.
     *
     * 240+n is the eastbound arrival lane: FUN_48d3_06ba's last hop (raw
     * 77980, thunk_FUN_2a1f_0246(-0xc, -0x10) -> FUN_48d3_03d0) moves each
     * 244+n hull whose counter reached 0 there, and the next pass's hop at
     * raw 77979 (-0x10 -> -0x14) docks it at 236+n. A save taken in between
     * holds those hulls, passengers chained as on 244+n: Expected, docking at
     * the next tick (turns_left 0).
     */
    const uint8_t xy_bound = (uint8_t)(228 + n);
    const uint8_t xy_bound_far = (uint8_t)(232 + n);
    const uint8_t xy_arriving = (uint8_t)(240 + n);
    const uint8_t xy_expected = (uint8_t)(244 + n);
    const int e0 = europe->expected_ships;
    int* exp_src = malloc(((size_t)save->head.unit_count + 1) * sizeof(int));
    const int b0 = europe->bound_ships;
    int* bnd_src = malloc(((size_t)save->head.unit_count + 1) * sizeof(int));
    for (int i = 0; i < (int)save->head.unit_count; ++i) {
      const ColonizeCol1Unit* src = &save->unit[i];
      if (src->nation_id != n || src->type < 13 || src->type > 18 ||
          (src->x != xy_bound && src->x != xy_bound_far && src->x != xy_expected &&
           src->x != xy_arriving)) {
        continue;
      }
      const bool bound_far = src->x == xy_bound_far;
      const bool bound = src->x == xy_bound || bound_far;
      const bool arriving = src->x == xy_arriving;
      /*
       * Legacy fallback: before this fix, harbor (docked) ships were written
       * at 228+n with counter 0 and goto (0,0) (the old, DOS-wrong lane
       * assignment). A genuine DOS Bound record at 228+n always carries a
       * nonzero landfall goto (original_saves/COLONY06.SAV Dutch hulls at
       * 231, goto (53,56)); counter 0 + goto (0,0) never occurs for a real
       * Bound hull, so treat it as a legacy-port harbor ship instead of
       * importing it as "lands next tick".
       */
      const bool legacy_harbor = bound && !bound_far && src->col1_counter16 == 0 &&
                                 src->goto_x == 0 && src->goto_y == 0;
      const int ti = col1_unit_type_to_runtime(units, src->type);
      const ColonizeUnitType* ut = units_type(units, ti);
      int pax_types[EUROPE_SHIP_CARGO_MAX];
      int pax_profs[EUROPE_SHIP_CARGO_MAX];
      int pax_gold[EUROPE_SHIP_CARGO_MAX];
      int pax_tools[EUROPE_SHIP_CARGO_MAX];
      bool pax_damaged[EUROPE_SHIP_CARGO_MAX];
      int pax_n = 0;
      memset(pax_gold, 0, sizeof(pax_gold));
      memset(pax_tools, 0, sizeof(pax_tools));
      memset(pax_damaged, 0, sizeof(pax_damaged));
      /* Chain is pax0→…→ship: walk prev from the ship, then reverse. */
      {
        int tmp_t[EUROPE_SHIP_CARGO_MAX];
        int tmp_p[EUROPE_SHIP_CARGO_MAX];
        int tmp_g[EUROPE_SHIP_CARGO_MAX];
        int tmp_tools[EUROPE_SHIP_CARGO_MAX];
        bool tmp_damaged[EUROPE_SHIP_CARGO_MAX];
        int k = 0;
        int p = src->transport_chain.prev_unit_idx;
        for (int guard = 0; guard < (int)save->head.unit_count && p >= 0 &&
                            p < (int)save->head.unit_count && k < EUROPE_SHIP_CARGO_MAX;
             ++guard) {
          const ColonizeCol1Unit* pu = &save->unit[p];
          if (pu->type >= 13 && pu->type <= 18) {
            break;
          }
          tmp_t[k] = col1_unit_type_to_runtime(units, pu->type);
          tmp_p[k] = (int)pu->profession;
          tmp_g[k] = pu->type == 0x0a ? (int)pu->profession * 100 : 0;
          /* A Pioneer's tools byte (+0x3159 = cargo_hold[5]); 0 = arrival kit. */
          tmp_tools[k] =
            units_type_kind(units_type(units, tmp_t[k])) == UNITS_KIND_PIONEER &&
                pu->cargo_hold[5] <= 100
              ? (int)pu->cargo_hold[5]
              : 0;
          tmp_damaged[k] = pu->ship_damaged != 0; /* an Artillery's +0x3148 bit7 */
          consumed[p] = true;
          k++;
          p = pu->transport_chain.prev_unit_idx;
        }
        for (int j = k - 1; j >= 0; --j) {
          pax_types[pax_n] = tmp_t[j];
          pax_profs[pax_n] = tmp_p[j];
          pax_gold[pax_n] = tmp_g[j];
          pax_tools[pax_n] = tmp_tools[j];
          pax_damaged[pax_n] = tmp_damaged[j];
          pax_n++;
        }
      }
      int hold_types[EUROPE_SHIP_CARGO_MAX];
      int hold_amts[EUROPE_SHIP_CARGO_MAX];
      memset(hold_types, 0, sizeof(hold_types));
      memset(hold_amts, 0, sizeof(hold_amts));
      {
        const uint8_t items[6] = {src->cargo_item_0, src->cargo_item_1, src->cargo_item_2,
                                  src->cargo_item_3, src->cargo_item_4, src->cargo_item_5};
        for (int h = 0; h < EUROPE_SHIP_CARGO_MAX && h < 6 && h < (int)src->holds_occupied; ++h) {
          const int amt = src->cargo_hold[h];
          if (amt > 0 && amt < 255) {
            hold_types[h] = (int)items[h];
            hold_amts[h] = amt;
          }
        }
      }
      /*
       * Bound 228+n loads counter c as turns_left max(c,1): FUN_48d3_03d0
       * (raw 77761-77782) decrements a non-zero counter and hops the hull
       * once it reads 0, so counter 0 (the new-game fleet) and counter 1 both
       * land on the next pass, i.e. after one europe_tick_voyages. Counter 0
       * kept verbatim as turns_left 0 would land at once on the next
       * Europe-screen exit (game_europe_deliver_bound_ships), before that
       * pass (port_bugs.md #1429).
       *
       * Expected: FUN_48d3_03d0 (raw 77761-77782) decrements a non-zero
       * counter and hops the hull once it reads 0, so a 244+n hull with
       * counter c reaches 240+n on pass max(c,1) (raw 77980) and docks on the
       * next pass (raw 77979): max(c,1)+1 ticks. europe_tick_voyages docks a
       * loaded ship (departed_this_turn false) on tick max(turns_left,1),
       * hence the +1. A 240+n hull docks on the next pass: turns_left 0.
       * Bound 232+n is the same kind of far lane: FUN_48d3_06ba hops 228+n
       * to the map (raw 77965) before 232+n to 228+n (raw 77966), so a
       * 232+n hull with counter c lands on pass max(c,1)+1, and
       * game_europe_deliver_bound_ships lands a loaded ship with
       * turns_left t >= 1 after tick t.
       * col1_bridge_capture_europe_lanes writes the inverse.
       */
      const int ctr = (int)src->col1_counter16;
      const int near_turns = ctr > 0 ? ctr : 1;
      const int far_turns = near_turns + 1;
      const int turns = bound_far ? far_turns : bound ? near_turns : arriving ? 0 : far_turns;
      const int exit_x = (int)src->goto_x;
      const int exit_y = (int)src->goto_y;
      const bool exit_east = europe_exit_east_of(map, exit_x);
      EuropeHarborShip* slot = NULL;
      if (legacy_harbor) {
        /* Legacy-port harbor ship (see comment above): import into the
         * harbor list, passengers/cargo and all, not Bound. */
        if (europe_harbor_push_ex(
              europe, ti, ut ? ut->name : "", pax_types, pax_profs, pax_n,
              hold_types, hold_amts
            ) &&
            europe->harbor_ships > 0) {
          slot = &europe->harbor[europe->harbor_ships - 1];
        }
      } else if (bound) {
        if (europe->bound_ships < EUROPE_HARBOR_MAX) {
          if (bnd_src) {
            bnd_src[europe->bound_ships - b0] = i;
          }
          slot = &europe->bound[europe->bound_ships++];
        }
      } else if (europe_enqueue_expected(
                   europe, ti, ut ? ut->name : "", pax_types, pax_profs, pax_n,
                   hold_types, hold_amts, exit_x, exit_y, exit_east, turns
                 )) {
        slot = &europe->expected[europe->expected_ships - 1];
        if (exp_src) {
          exp_src[europe->expected_ships - 1 - e0] = i;
        }
        slot->turns_left = turns;
        /* Restoring a save is not a departure — the ship is already at sea,
         * so it must not collect the departure turn europe_enqueue_expected
         * hands to a ship that sails this turn. */
        slot->departed_this_turn = false;
        slot->voyage_turns = 0; /* total unknown mid-voyage (DOS saves only +0x315a) */
      }
      if (!slot) {
        continue;
      }
      if (bound && !legacy_harbor) {
        memset(slot, 0, sizeof(*slot));
        slot->type_index = ti;
        snprintf(slot->name, sizeof(slot->name), "%s", ut ? ut->name : "");
        for (int c = 0; c < pax_n; ++c) {
          slot->cargo_types[c] = pax_types[c];
          slot->cargo_professions[c] = pax_profs[c];
        }
        slot->cargo_count = pax_n;
        for (int h = 0; h < EUROPE_SHIP_CARGO_MAX; ++h) {
          slot->hold_goods_type[h] = hold_types[h];
          slot->hold_goods_amount[h] = hold_amts[h];
        }
        slot->turns_left = turns;
        slot->exit_x = exit_x;
        slot->exit_y = exit_y;
        slot->exit_east = exit_east;
      }
      for (int c = 0; c < pax_n; ++c) {
        slot->cargo_treasure_gold[c] = pax_gold[c];
        slot->cargo_tools[c] = pax_tools[c];
        slot->cargo_damaged[c] = pax_damaged[c];
      }
      col1_bridge_europe_ship_route_load(save, src, slot);
      slot->origin_plus1 = src->origin < 0x80 ? (int)src->origin + 1 : 0; /* +0x314a, raw like map units */
      slot->royal_gift = src->bound_in_transit != 0; /* +0x3148 0x40, never cleared */
      slot->col1_src_plus1 = i + 1; /* #1572: col1_bridge_apply_ship_provenance */
      consumed[i] = true;
      local->skipped_europe_units++;
    }
    /*
     * expected[] runs in departure order (europe_enqueue_expected appends).
     * DOS keeps the 244+n lane as a tile chain: FUN_48d3_007a moves a hull
     * there through FUN_281f_0948 (raw 77628) -> FUN_1427_040c -> FUN_1427_0362
     * (raw 7513-7519), whose FUN_1427_02ca (raw 7478-7509) links each arrival
     * on top (new +0x315c = -1, +0x315e = the old top). So the chain's top
     * (rank 0) is the newest departure and its +0x315e tail the oldest. Order
     * what this load pushed tail first, not by record index. The 240+n hulls
     * are a hop ahead of every 244+n hull, so they come first, each lane
     * tail first.
     */
    const int ne = europe->expected_ships - e0;
    const int nu = (int)save->head.unit_count;
    int* rank = ne > 1 ? malloc((size_t)nu * sizeof(int)) : NULL;
    int* rank_arr = ne > 1 ? malloc((size_t)nu * sizeof(int)) : NULL;
    int* perm = ne > 1 ? malloc((size_t)ne * sizeof(int)) : NULL;
    EuropeHarborShip* tmp = ne > 1 ? malloc((size_t)ne * sizeof(*tmp)) : NULL;
    if (exp_src && rank && rank_arr && perm && tmp) {
      col1_lane_chain_rank(save, xy_expected, rank);
      col1_lane_chain_rank(save, xy_arriving, rank_arr);
      for (int r = 0; r < nu; ++r) {
        if (rank_arr[r] >= 0) {
          rank[r] = nu - rank_arr[r]; /* 240+n, oldest (tail) first */
        } else if (rank[r] >= 0) {
          rank[r] = 2 * nu - rank[r]; /* then 244+n, oldest first */
        }
      }
      col1_lane_rank_perm(rank, exp_src, ne, perm);
      memcpy(tmp, europe->expected + e0, (size_t)ne * sizeof(*tmp));
      for (int k = 0; k < ne; ++k) {
        europe->expected[e0 + k] = tmp[perm[k]];
      }
    }
    free(rank);
    free(rank_arr);
    free(perm);
    free(tmp);
    free(exp_src);
    /*
     * bound[] in the bound box's order (FUN_38fd_127c walks the 228+n chain
     * from its head, then 232+n), which europe_bound_far_head keeps and
     * FUN_48d3_064e lands in: each lane head first, not by record index.
     */
    const int nb = europe->bound_ships - b0;
    int* brank = nb > 1 ? malloc((size_t)nu * sizeof(int)) : NULL;
    int* brank_far = nb > 1 ? malloc((size_t)nu * sizeof(int)) : NULL;
    int* bperm = nb > 1 ? malloc((size_t)nb * sizeof(int)) : NULL;
    EuropeHarborShip* btmp = nb > 1 ? malloc((size_t)nb * sizeof(*btmp)) : NULL;
    if (bnd_src && brank && brank_far && bperm && btmp) {
      col1_lane_chain_rank(save, xy_bound, brank);
      col1_lane_chain_rank(save, xy_bound_far, brank_far);
      for (int r = 0; r < nu; ++r) {
        if (brank[r] < 0 && brank_far[r] >= 0) {
          brank[r] = nu + brank_far[r];
        }
      }
      col1_lane_rank_perm(brank, bnd_src, nb, bperm);
      memcpy(btmp, europe->bound + b0, (size_t)nb * sizeof(*btmp));
      for (int k = 0; k < nb; ++k) {
        europe->bound[b0 + k] = btmp[bperm[k]];
      }
    }
    free(brank);
    free(brank_far);
    free(bperm);
    free(btmp);
    free(bnd_src);
  }
}

/*
 * DOS's order on a Europe lane tile: FUN_1427_005c (raw 7295-7336) takes the
 * FIRST record on (xy, xy), FUN_1427_0002 follows +0x315c to the chain's end,
 * and the painters walk +0x315e back from there: FUN_38fd_1382 (raw
 * 59621-59650) for the 240+n / 244+n sailing lanes, FUN_38fd_15aa dock /
 * FUN_38fd_0666 harbor for the 236+n park tile. rank[i] = that walk's
 * position of save record i (0 = the newest, drawn first), -1 off the chain.
 */
static void col1_lane_chain_rank(const ColonizeCol1Save* save, uint8_t xy, int* rank) {
  const int n = (int)save->head.unit_count;
  int top = -1;
  for (int i = 0; i < n; ++i) {
    rank[i] = -1;
    if (top < 0 && save->unit[i].x == xy && save->unit[i].y == xy) {
      top = i;
    }
  }
  for (int guard = 0; top >= 0 && guard < n; ++guard) {
    const int nx = save->unit[top].transport_chain.next_unit_idx;
    if (nx < 0 || nx >= n) {
      break;
    }
    top = nx;
  }
  for (int u = top, r = 0; u >= 0 && u < n && rank[u] < 0; ++r) {
    rank[u] = r;
    u = save->unit[u].transport_chain.prev_unit_idx;
  }
}

/* Stable permutation of `count` entries by the lane rank of their save record
 * src[k] (entries off the chain keep their order, after the ranked ones). */
static void col1_lane_rank_perm(const int* rank, const int* src, int count, int* perm) {
  for (int k = 0; k < count; ++k) {
    const int key = src[k] >= 0 && rank[src[k]] >= 0 ? rank[src[k]] : INT32_MAX;
    int at = k;
    while (at > 0) {
      const int o = perm[at - 1];
      const int okey = src[o] >= 0 && rank[src[o]] >= 0 ? rank[src[o]] : INT32_MAX;
      if (okey <= key) {
        break;
      }
      perm[at] = o;
      --at;
    }
    perm[at] = k;
  }
}

/* Unit records: Europe harbor/dock mirrors, map units, cargo/holds; tile stack order. */
/*
 * port_bugs.md #1572: DOS keeps a Europe hull as its unit record and edits it in place
 * (FUN_38fd_0000 binds DS:0x9e12 / DS:0x84fc; buying, loading and sailing rewrite bytes of
 * that record), while the port lifts the mirror nation's hulls into the Europe lists. Each
 * hull read from a save keeps that record's raw bytes and the pool unit the record
 * followed, so col1_bridge_capture_europe_lanes / _lane_order write it back where it was,
 * with the bytes the lists do not model (+0x3148 scratch bits, +0x314b plan, +0x314c
 * orders, +0x314f facing, stale holds past +0x3150).
 */
static void col1_bridge_apply_ship_provenance(
  const ColonizeCol1Save* save,
  EuropeScreen* europe,
  const int* id_by_index
) {
  EuropeHarborShip* lists[3] = {europe->harbor, europe->bound, europe->expected};
  const int counts[3] = {europe->harbor_ships, europe->bound_ships, europe->expected_ships};
  for (int li = 0; li < 3; ++li) {
    for (int k = 0; k < counts[li]; ++k) {
      EuropeHarborShip* ship = &lists[li][k];
      const int src = ship->col1_src_plus1 - 1;
      if (src < 0 || src >= (int)save->head.unit_count) {
        ship->col1_src_plus1 = 0;
        continue;
      }
      ship->col1_raw = save->unit[src];
      ship->col1_anchor_id = -1;
      for (int j = src - 1; id_by_index && j >= 0; --j) {
        if (id_by_index[j] >= 0) {
          ship->col1_anchor_id = id_by_index[j];
          break;
        }
      }
    }
  }
}

COLONIZE_INTERNAL Col1StageStatus col1_bridge_apply_units(Col1ApplyCtx* ctx) {
  const ColonizeCol1Save* save = ctx->save;
  ColonizeUnitPool* units = ctx->units;
  EuropeScreen* europe = ctx->europe;
  char* err = ctx->err;
  const size_t err_size = ctx->err_size;
  ColonizeCol1BridgeResult* local = &ctx->local;
  int* id_by_index = ctx->id_by_index;
  bool* consumed = ctx->consumed;
  /* Save record behind each dock row / harbor ship this walk pushes, for the
   * lane-order pass after it. */
  const int dock0 = europe ? europe->dock_count : 0;
  const int harbor0 = europe ? europe->harbor_ships : 0;
  int dock_src[EUROPE_DOCK_MAX];
  int harbor_src[EUROPE_HARBOR_MAX];
  for (int i = 0; i < (int)save->head.unit_count; ++i) {
    const ColonizeCol1Unit* src = &save->unit[i];
    if (consumed && consumed[i]) {
      continue;
    }
    if (units_coords_in_europe_park(src->x, src->y)) {
      local->skipped_europe_units++;
      /* Human ships stay in Europe harbor UI; AI fleets stay as live Europe units. */
      if (europe && (src->nation_id == (uint8_t)col1_bridge_mirror_nation(save, local->human_nation)) &&
          src->type >= 13 && src->type <= 18) {
        const int ti = col1_unit_type_to_runtime(units, src->type);
        const ColonizeUnitType* ut = units_type(units, ti);
        {
          int hold_types[EUROPE_SHIP_CARGO_MAX];
          int hold_amts[EUROPE_SHIP_CARGO_MAX];
          memset(hold_types, 0, sizeof(hold_types));
          memset(hold_amts, 0, sizeof(hold_amts));
          const uint8_t items[6] = {
            src->cargo_item_0,
            src->cargo_item_1,
            src->cargo_item_2,
            src->cargo_item_3,
            src->cargo_item_4,
            src->cargo_item_5
          };
          /* Only the first `holds_occupied` slots are real; the rest carry
           * stale bytes from goods unloaded earlier (savegame.md "Ship
           * holds_occupied = goods only"). Same gate as the Bound/Expected
           * path above and the map-unit path below — without it a docked
           * ship shows phantom cargo. */
          for (int h = 0; h < EUROPE_SHIP_CARGO_MAX && h < 6 && h < (int)src->holds_occupied;
               ++h) {
            const int amt = src->cargo_hold[h];
            if (amt > 0 && amt < 255) {
              hold_types[h] = (int)items[h];
              hold_amts[h] = amt;
            }
          }
          if (europe_harbor_push(
                europe, ti, ut ? ut->name : "", NULL, 0, hold_types, hold_amts
              ) &&
              europe->harbor_ships > 0) {
            /* A docked route ship keeps its cursor too — the Europe stop is
             * serviced from the harbor (game_europe_service_trade_harbor). */
            col1_bridge_europe_ship_route_load(
              save, src, &europe->harbor[europe->harbor_ships - 1]
            );
            harbor_src[europe->harbor_ships - 1] = i;
            europe->harbor[europe->harbor_ships - 1].col1_src_plus1 = i + 1; /* #1572 */
            europe->harbor[europe->harbor_ships - 1].origin_plus1 =
              src->origin < 0x80 ? (int)src->origin + 1 : 0;
            europe->harbor[europe->harbor_ships - 1].royal_gift = src->bound_in_transit != 0;
            /* The docked hull's own exit tile (+0x314d/+0x314e), which
             * europe_set_sail_from_harbor sails from (FUN_48d3_0346). */
            if (src->ship_damaged) {
              /* A hull under repair in port (port_bugs.md #1381c). */
              europe->harbor[europe->harbor_ships - 1].damaged = true;
              europe->harbor[europe->harbor_ships - 1].repair_counter = (int)src->col1_counter16;
            }
            if (src->goto_x != 0 || src->goto_y != 0) {
              EuropeHarborShip* hs = &europe->harbor[europe->harbor_ships - 1];
              hs->exit_x = (int)src->goto_x;
              hs->exit_y = (int)src->goto_y;
              hs->exit_east = europe_exit_east_of(ctx->map, hs->exit_x);
            }
          }
        }
        continue;
      }
      /* Human Europe land units are waiting-immigrant colonists — push them
       * onto the dock (what the Europe screen actually renders), not a
       * spawned off-map unit (invisible there; the old behavior). AI Europe
       * land units/fleets still spawn as live off-map units, unchanged. */
      if (europe && src->nation_id == (uint8_t)col1_bridge_mirror_nation(save, local->human_nation)) {
        /* A purchased Artillery waits on the dock as an Artillery record (job
         * NONE). Rebuild the row the purchase made: @UNIT name, profession -1.
         * The job-name lookup gave it an empty name, which the push refuses. */
        const int art_ti = units_kind_type_index(units, UNITS_KIND_ARTILLERY);
        const bool artillery = art_ti >= 0 && col1_unit_type_to_runtime(units, src->type) == art_ti;
        const char* name = artillery ? reports_names_field("UNIT", UNITS_KIND_ARTILLERY, 0)
                                     : col1_bridge_europe_dock_job_name(europe, (int)src->profession);
        /*
         * Honour the push's answer. EUROPE_DOCK_MAX (1024) exceeds the unit cap, so
         * a refusal cannot occur on a real save, but a refused push must
         * never fall through onto dock[dock_count-1]: that is a *different*
         * immigrant, and stamping this unit's @UNIT type on it handed the
         * wrong @ARMOPTIONS kit both to that row and (via the mirror block
         * below) to this unit. Smell audit 2026-09-10 F3.
         */
        const bool docked =
          europe_dock_push_load(europe, name, artillery ? -1 : (int)src->profession);
        /*
         * The dock entry's job name says nothing about whether this
         * immigrant was armed, equipped or blessed on the dock, but the
         * save's @UNIT type does — carry it over so an @ARMOPTIONS change
         * survives the round trip (port_bugs.md). Types outside the six the dock
         * menu deals in fall back to what the profession implies.
         */
        int dos_type = europe_dock_type_for(name, (int)src->profession);
        if (europe_dock_dos_type_is_valid((int)src->type)) { /* 0..5 or Continental (#669) */
          dos_type = (int)src->type;
        }
        EuropeDockImmigrant* row = docked ? &europe->dock[europe->dock_count - 1] : NULL;
        if (row) {
          row->dos_type = dos_type;
          row->artillery = artillery;
          row->damaged = artillery && src->ship_damaged;
          /* +0x314c is the row's board flag: 1 boards the next ship, 0 is
           * "Don't get on next ship" (38fd:3ade / 3aea; FUN_1427_10be raw
           * 8658-8664 boards a dock unit only on 1). port_bugs.md #1158. */
          row->sentry = src->orders == UNITS_ORDER_SENTRY;
          if (dos_type == EUROPE_DOCK_TYPE_PIONEERS) {
            row->tools = (int)src->cargo_hold[5]; /* +0x3159, as the map path reads it */
          }
          dock_src[europe->dock_count - 1] = i;
        } else {
          /* Queue overflow: keep the unit (the mirror below is what capture
           * writes back out) but say so — it has no dock row to click. */
          diag_warn(
            "col1 import: Europe dock full at %d — unit %d stays as an unlisted mirror",
            europe->dock_count,
            i
          );
        }
        /*
         * Keep the runtime shape turn.c's immigrant path creates: dock entry
         * plus a mirror unit at Europe (236,236) — capture only walks the
         * unit pool, so without the mirror a loaded dock colonist vanished
         * from the next save (seed-100 TURN5→6 lost the human's immigrant).
         */
        {
          int tid = artillery ? art_ti : europe_dock_unit_type_index(units, dos_type);
          if (tid < 0) {
            tid = units_kind_type_index(units, UNITS_KIND_COLONIST);
          }
          const int id = units_spawn_allow_stack(units, tid >= 0 ? tid : 0, EUROPE_PARK_XY, EUROPE_PARK_XY);
          ColonizeUnit* mu = units_get(units, id);
          if (mu) {
            units_set_nation(mu, (int)src->nation_id);
            mu->orders = UNITS_ORDER_SENTRY;
            mu->profession = (int)src->profession;
            /* Carry the raw DOS unit bytes onto the mirror so capture
             * round-trips them (hold[5] counters, facing_pad — units.h). */
            memcpy(mu->col1_hold_raw, &src->holds_occupied, sizeof(mu->col1_hold_raw));
            mu->col1_hold_raw_valid = 1;
            mu->col1_origin = src->origin;
            /* DOS facing is the full byte at unit+0x0b: values >= 8 (pad
             * bits set; 8 = stayed last act) disable the AI facing term —
             * reconstruct them instead of collapsing to direction 0. */
            mu->last_dir = (int8_t)(src->facing | (src->facing_pad << 3));
            /* The record's own +0x314b plan and +0x314d/e goto: DOS leaves both on a
             * dock record (a rebind by Set Human or a foreign Europe visit re-exported
             * them as 'X' and 0, port_bugs.md #1572). */
            mu->col1_ai_plan = src->ai_plan;
            mu->goto_x = (int)src->goto_x;
            mu->goto_y = (int)src->goto_y;
            /* Same spent byte -> moves rule as the map path below. A flat 0
             * here re-saved as a full allotment spent (capture reads 0 MP as
             * exhausted), while every DOS dock record carries spent 0. */
            {
              const int total =
                col1_bridge_unit_max_mp(units_type(units, mu->type_index), (int)src->nation_id, save);
              mu->moves = total > (int)src->moves ? total - (int)src->moves : 0;
            }
            europe_apply_dock_unit_kit(mu, dos_type);
            if (dos_type == EUROPE_DOCK_TYPE_PIONEERS) {
              mu->tools = (int)src->cargo_hold[5]; /* DOS COLONY04's dock Pioneer keeps 20 */
            }
            if (row) {
              row->mirror_unit_id = id;
            }
            if (id_by_index) {
              id_by_index[i] = id;
            }
          }
        }
        continue;
      }
    }
    const int ti = col1_unit_type_to_runtime(units, src->type);
    if (ti < 0) {
      continue;
    }
    const int id = units_spawn_allow_stack(units, ti, src->x, src->y);
    if (id < 0) {
      diag_warn("col1 import: failed to spawn unit %d type=%u", i, src->type);
      continue;
    }
    ColonizeUnit* u = units_get(units, id);
    if (u) {
      u->nation_id = src->nation_id;
      /*
       * Col1 +0x05 = DOS moves_spent in thirds (FUN_465b_0000). Euro units:
       * moves = max_mp - spent (0 = full refresh). Natives keep the
       * literal byte — ai.c's Brave engine tracks DOS spent in moves
       * itself (max 3), matching the TURN goldens.
       */
      const ColonizeUnitType* ut = units_type(units, ti);
      if (src->nation_id <= 3) {
        const int total = col1_bridge_unit_max_mp(ut, (int)src->nation_id, save);
        const int spent = (int)src->moves;
        u->moves = total > spent ? total - spent : 0;
      } else {
        u->moves = (int)src->moves;
      }
      u->orders = (int)src->orders;
      /*
       * Reconstruct the port-only landfall-wait flag (port_bugs.md #528) on
       * import: it is not saved (COLNXEXT does not carry it), but any AI
       * land unit read back with orders == SENTRY is, by the very premise
       * of #528, either genuinely parked ashore mid-landfall or the DOS
       * aboard-leftover value FUN_521d_0a60 will clear on this nation's next
       * turn top either way — treating it as landfall-wait on load is a safe
       * over-approximation (units_wake's MP-restore park check is the only
       * reader that needs it to survive a save/load boundary).
       */
      u->ai_landfall_wait = (u->orders == UNITS_ORDER_SENTRY);
      /*
       * Col1 Braves store goto (0,0) with orders=0 meaning "no goto". Runtime
       * uses UNITS_GOTO_NONE (0xFF); leave (0,0) alone only when it equals xy.
       */
      if (!units_orders_follow_goto(u->orders) && src->goto_x == 0 && src->goto_y == 0 &&
          !(src->x == 0 && src->y == 0)) {
        u->goto_x = UNITS_GOTO_NONE;
        u->goto_y = UNITS_GOTO_NONE;
      } else {
        u->goto_x = (int)src->goto_x;
        u->goto_y = (int)src->goto_y;
      }
      u->profession = (int)src->profession;
      u->col1_counter16 = (int)src->col1_counter16;
      /*
       * Trade-route cursor: DOS packs it into the profession byte a
       * route-running unit does not otherwise use (see the capture side and
       * FUN_1427_0f64/0f8e). Unpack it back into the runtime pair the port
       * drives the route with, and leave the unit's own profession clear.
       * A slot pointing at an emptied route — or at one of the wrong kind,
       * which the Begin picker never allows and which is what saves written
       * before the cursor was bridged decode to — drops the order rather
       * than parking the unit in the activation queue forever.
       */
      if (u->orders == UNITS_ORDER_TRADE_ROUTE) {
        int route = 0;
        int stop = 0;
        col1_bridge_trade_cursor_unpack(src->profession, &route, &stop);
        const bool unit_sea = ut && ut->domain == COLONIZE_UNIT_DOMAIN_SEA;
        /* Same rule capture applies before it writes the cursor — see
         * col1_bridge_trade_cursor_valid. Kept here for saves written before
         * capture enforced it (and for DOS saves, which enforce nothing). */
        if (col1_bridge_trade_cursor_valid(save, route, unit_sea)) {
          u->follow_unit_id = route;
          u->col1_counter16 = col1_bridge_trade_cursor_stop(save, route, stop);
          u->profession = UNITS_JOB_NONE;
        } else {
          u->orders = UNITS_ORDER_NONE;
          u->follow_unit_id = -1;
          u->goto_x = UNITS_GOTO_NONE;
          u->goto_y = UNITS_GOTO_NONE;
          u->profession = UNITS_JOB_NONE;
        }
      }
      /* DOS unit+0x06 / origin: home tribe index for Braves only; 0xff = none.
       * Euros always -1 (starter bugs exported origin=0 which is tribe[0]). */
      if ((src->nation_id & 0xF) < 4 || src->origin == 0xff) {
        u->home_tribe_index = -1;
      } else {
        u->home_tribe_index = (int)src->origin;
      }
      /* Repack the 8 named single-bit fields (was one unknown15_lo:7 blob;
       * see col1_save.h) back into the raw byte col1_flags15 expects. */
      u->col1_flags15 =
        (uint8_t)((src->unknown15_bit0 ? 0x01u : 0u) |
                  (src->roam_reeval_pending ? 0x02u : 0u) |
                  (src->stack_has_founders_or_military ? 0x04u : 0u) |
                  (src->stack_has_military ? 0x08u : 0u) |
                  (src->wander_dest_chosen ? 0x10u : 0u) |
                  (src->garrison_request_pending ? 0x20u : 0u) |
                  (src->bound_in_transit ? 0x40u : 0u) |
                  (src->ship_damaged ? 0x80u : 0u));
      u->col1_ai_plan = src->ai_plan;
      u->col1_vis_mask = src->vis_mask;
      /* Full DOS facing byte (see europe-dock load above): >= 8 = no facing bias. */
      u->last_dir = (int8_t)(src->facing | (src->facing_pad << 3));
      /*
       * Commodity holds: ships/wagons only. Land pioneers store tools in
       * cargo_hold[5] (DOS unit+0x15) — not a goods slot.
       */
      /* port_bugs.md #787: @UNIT cargo column, not units_is_transport (which also
       * demands the unit be on the map) — an off-map wagon still has holds. */
      const ColonizeUnitType* hold_type = units_type(units, u->type_index);
      if (units_is_sea(units, id) || (hold_type && hold_type->cargo > 0)) {
        const uint8_t items[6] = {
          src->cargo_item_0,
          src->cargo_item_1,
          src->cargo_item_2,
          src->cargo_item_3,
          src->cargo_item_4,
          src->cargo_item_5
        };
        /*
         * Only the first `holds_occupied` slots are real (savegame.md:
         * "Ship holds_occupied = goods only"). The rest of cargo_hold[]/
         * cargo_item_*[] can carry stale bytes left over from goods a ship
         * unloaded earlier in the game — DOS clears the slot count but not
         * the array contents. Without this gate a ship with holds_occupied
         * == 0 (nothing aboard) still had its stale array contents read as
         * real cargo. Player-reported (Naval report, dutch-reports.SAV): a
         * Merchantman and Privateer both showed phantom cargo icons (Furs /
         * Tools) that don't exist in the golden capture; both have
         * holds_occupied == 0 in the raw save.
         */
        /* port_bugs.md #787: also clamp to the slots this @UNIT row actually owns
         * (cargo column), so a corrupt record claiming holds_occupied > 2 on
         * a Wagon Train cannot write slots the wagon does not have — they are
         * invisible to units_goods_hold_count but capture would re-emit them. */
        int holds = src->holds_occupied < COLONIZE_UNIT_CARGO_MAX
          ? src->holds_occupied
          : COLONIZE_UNIT_CARGO_MAX;
        const int owned = units_goods_hold_count(units, id);
        if (holds > owned) {
          holds = owned;
        }
        for (int h = 0; h < holds; ++h) {
          const int amt = src->cargo_hold[h];
          if (amt > 0 && amt < 255) {
            u->hold_goods_type[h] = (int)items[h];
            u->hold_goods_amount[h] = amt;
          }
        }
      } else if (src->cargo_hold[5] <= 100 ||
                 units_type_kind(hold_type) == UNITS_KIND_PIONEER) {
        /* Saved zero is also literal: units_spawn gives Pioneers a default
         * kit, but DOS can retain type 2 with no tools (fresh 1592 replay).
         * A Pioneer's byte is taken whole: FUN_479b_0158's `-= 0x14` wraps
         * 0..19 to 236..255 and the unit keeps working, and founding banks
         * the wrapped byte (america seed-100 216->217: New Orleans 236). */
        u->tools = (int)src->cargo_hold[5];
      }
      /*
       * DOS +0x3158 (= unit_index * 0x1c + 0x3158, array base DS:0x3144) is
       * COL1 record +0x14 = cargo_hold[4] — the Wagon Train village-errand
       * latch, and DOS only ever touches it for type 0x0c (set
       * viceroy_unpacked.c:84817, read :85154 behind `type == '\f'`, cleared
       * :82121 / spawn-init :7752). On every sea type the same byte is a real
       * cargo hold, so the seed is strictly type-gated. See ai_euro.h.
       */
      if (src->type == 0x0c) {
        ai_euro_wagon_errand_set(id, src->cargo_hold[4]);
      }
      /* Stash raw DOS +0x0c..+0x15 for capture round-trip (see units.h). */
      memcpy(u->col1_hold_raw, &src->holds_occupied, sizeof(u->col1_hold_raw));
      u->col1_hold_raw_valid = 1;
      u->col1_origin = src->origin;
    }
    id_by_index[i] = id;
    local->imported_units++;
  }

  /*
   * The walk above pushed the dock rows and harbor ships in save-record order;
   * DOS shows them in its lane-chain order (col1_lane_chain_rank), newest
   * first, so re-sort what this load pushed. A DOS save's chain usually runs
   * in record order, so its newest immigrant, the last record, is dock slot 0.
   * port_bugs.md #1158.
   */
  if (europe && col1_bridge_mirror_nation(save, local->human_nation) >= 0 &&
      local->human_nation < 4 && save->head.unit_count > 0) {
    int* rank = malloc((size_t)save->head.unit_count * sizeof(int));
    const int nd = europe->dock_count - dock0;
    const int nh = europe->harbor_ships - harbor0;
    int* perm = malloc((size_t)(nd > nh ? nd : nh) * sizeof(int) + sizeof(int));
    void* tmp = malloc(
      (size_t)nd * sizeof(EuropeDockImmigrant) + (size_t)nh * sizeof(EuropeHarborShip) + 1
    );
    if (rank && perm && tmp) {
      col1_lane_chain_rank(save, (uint8_t)(EUROPE_PARK_XY + local->human_nation), rank);
      EuropeDockImmigrant* dtmp = (EuropeDockImmigrant*)tmp;
      col1_lane_rank_perm(rank, dock_src + dock0, nd, perm);
      memcpy(dtmp, europe->dock + dock0, (size_t)nd * sizeof(*dtmp));
      for (int k = 0; k < nd; ++k) {
        europe->dock[dock0 + k] = dtmp[perm[k]];
      }
      EuropeHarborShip* htmp = (EuropeHarborShip*)tmp;
      col1_lane_rank_perm(rank, harbor_src + harbor0, nh, perm);
      memcpy(htmp, europe->harbor + harbor0, (size_t)nh * sizeof(*htmp));
      for (int k = 0; k < nh; ++k) {
        europe->harbor[harbor0 + k] = htmp[perm[k]];
      }
    }
    free(rank);
    free(perm);
    free(tmp);
  }

  if (europe) {
    col1_bridge_apply_ship_provenance(save, europe, id_by_index);
  }

  if (!col1_restore_tile_stack_order(save, units, id_by_index)) {
    free(id_by_index);
    free(consumed);
    COL1_STAGE_FAIL(err, err_size, "oom tile stack order");
  }
  return COL1_STAGE_OK;
}

/* Board passengers via transport chain (chain order). */
COLONIZE_INTERNAL Col1StageStatus col1_bridge_apply_boarding(Col1ApplyCtx* ctx) {
  const ColonizeCol1Save* save = ctx->save;
  ColonizeWorldMap* map = ctx->map;
  ColonizeUnitPool* units = ctx->units;
  char* err = ctx->err;
  const size_t err_size = ctx->err_size;
  int* id_by_index = ctx->id_by_index;
  bool* consumed = ctx->consumed;
  /* Board passengers via transport chain.
   *
   * col1_find_ship_root walks transport_chain prev/next looking for any sea
   * unit — but Col1 reuses that same chain for plain same-tile stacking
   * order too, not just genuine Europe-dock/hold manifests. A land unit
   * merely garrisoned on a colony tile that also has a ship docked shares
   * the tile's stacking chain with that ship, so without a discriminator
   * every such garrison unit gets wrongly "boarded" (aboard_ship_id set,
   * orders forced to Sentry — see units_board_stacked). Player-reported
   * (Naval report, dutch-reports.SAV New Amsterdam dock): a Fortified
   * Dragoon and a Fortified Artillery both showed up as passengers of the
   * Privateer docked there. Fortified/Fortify is a strict discriminator —
   * a unit mid-fortify or already fortified is definitionally not aboard a
   * ship (confirmed against the same save's one genuine passenger, a
   * Sentry-orders Colonist on the Caravel: never Fortified). This doesn't
   * catch every possible false positive (a Sentried land unit simply
   * standing at a dock, not boarded, would still slip through), but it's a
   * real, low-risk, well-evidenced fix for the concrete case seen — see
   * docs/report_screens.md "`col1_bridge_apply` transport-chain bugs".
   *
   * Board in chain order, head first, so cargo_ids[] ends with the hull's
   * `prev` (the nearest link) — the order the capture below writes back and
   * the order 20e6's LAB_3558 unload walks backwards. DOSBox 1591: the French
   * Merchantman's chain 52 -> 47 -> hull put 47 ashore first; boarding by
   * record index had reversed the pair. `depth` = next-links to the hull. */
  const int nunits = (int)save->head.unit_count;
  int max_depth = 0;
  int* depth = calloc((size_t)(nunits > 0 ? nunits : 1), sizeof(int));
  if (!depth) {
    free(id_by_index);
    free(consumed);
    COL1_STAGE_FAIL(err, err_size, "oom chain depth");
  }
  for (int i = 0; i < nunits; ++i) {
    int cur = save->unit[i].transport_chain.next_unit_idx;
    for (int d = 1; d <= nunits && cur >= 0 && cur < nunits; ++d) {
      if (id_by_index && id_by_index[cur] >= 0 && units_is_sea(units, id_by_index[cur])) {
        depth[i] = d;
        break;
      }
      cur = save->unit[cur].transport_chain.next_unit_idx;
    }
    if (depth[i] > max_depth) {
      max_depth = depth[i];
    }
  }
  /* Hull-at-head chains (hull -> p1 -> p2, the shape 10be leaves before the
   * 040c move) also board in chain order: prev-links to the hull ascending,
   * after every pax -> hull chain. Fresh 1575: Missionary then Artillery. */
  int max_pdepth = 0;
  for (int i = 0; i < nunits; ++i) {
    if (depth[i] != 0) {
      continue;
    }
    int cur = save->unit[i].transport_chain.prev_unit_idx;
    for (int d = 1; d <= nunits && cur >= 0 && cur < nunits; ++d) {
      if (id_by_index && id_by_index[cur] >= 0 && units_is_sea(units, id_by_index[cur])) {
        depth[i] = -d;
        if (d > max_pdepth) {
          max_pdepth = d;
        }
        break;
      }
      cur = save->unit[cur].transport_chain.prev_unit_idx;
    }
  }
  /* Order: pax -> hull members farthest first (depth max..1), then
   * hull-at-head members nearest first (-1..-max), then the rest. */
  int* board_order = calloc((size_t)(nunits > 0 ? nunits : 1), sizeof(int));
  int nb = 0;
  if (!board_order) {
    free(depth);
    free(id_by_index);
    free(consumed);
    COL1_STAGE_FAIL(err, err_size, "oom board order");
  }
  for (int d = max_depth; d >= 1; --d) {
    for (int i = 0; i < nunits; ++i) {
      if (depth[i] == d) {
        board_order[nb++] = i;
      }
    }
  }
  for (int d = 1; d <= max_pdepth; ++d) {
    for (int i = 0; i < nunits; ++i) {
      if (depth[i] == -d) {
        board_order[nb++] = i;
      }
    }
  }
  for (int i = 0; i < nunits; ++i) {
    if (depth[i] == 0) {
      board_order[nb++] = i;
    }
  }
  for (int k = 0; k < nb; ++k) {
    const int i = board_order[k];
    if (!id_by_index || id_by_index[i] < 0) {
      continue;
    }
    /* Only a SENTRY unit can be a genuine passenger (port_bugs.md: ships take on
     * passengers from the sentried units only; DOS stamps orders 1 on every
     * boarded unit and the dutch-reports.SAV manifest confirms it). The
     * earlier skip-list (Fortify/Fortified only) still boarded no-orders or
     * plowing pioneers merely garrisoned beside a docked ship. */
    if (save->unit[i].orders != UNITS_ORDER_SENTRY) {
      continue;
    }
    const int ship_idx = col1_find_ship_root(save->unit, (int)save->head.unit_count, i);
    if (ship_idx < 0 || ship_idx == i || id_by_index[ship_idx] < 0) {
      continue;
    }
    if (!units_is_sea(units, id_by_index[ship_idx])) {
      continue;
    }
    if (units_is_sea(units, id_by_index[i])) {
      continue;
    }
    /* A passenger shares its hull's tile and nation; a chain that leads to
     * another tile or flag is a stale link, not a manifest. */
    if (save->unit[i].x != save->unit[ship_idx].x || save->unit[i].y != save->unit[ship_idx].y ||
        save->unit[i].nation_id != save->unit[ship_idx].nation_id) {
      continue;
    }
    /*
     * port_bugs.md interop: the capture now writes FULL per-tile stacking chains
     * (DOS FUN_1427_02ca semantics), so a sentried land unit standing in a
     * colony shares a chain with any docked ship. A land unit is genuinely
     * aboard only on a WATER tile (the port's docking model puts everyone
     * ashore in a colony; a land unit standing on sea has no other way to
     * be there).
     */
    if (map && save->unit[i].x < 200 && save->unit[i].y < 200 &&
        map_tile_is_land(map, (int)save->unit[i].x, (int)save->unit[i].y)) {
      continue;
    }
    /* Manifest restore, not a fresh boarding: no capacity gate (a DOS-legit
     * hull can be over the gate — see units_board_stacked_restore). */
    units_board_stacked_restore(units, id_by_index[i], id_by_index[ship_idx]);
  }
  free(board_order);
  free(depth);
  return COL1_STAGE_OK;
}

/* Active unit (DS:0x5392); frees the ctx id/consumed maps. */
COLONIZE_INTERNAL void col1_bridge_apply_active_unit(Col1ApplyCtx* ctx) {
  const ColonizeCol1Save* save = ctx->save;
  ColonizeUnitPool* units = ctx->units;
  int* id_by_index = ctx->id_by_index;
  bool* consumed = ctx->consumed;
  /*
   * Active unit (DS:0x5392) — and the idle state DOS restores with it.
   *
   * DOS's load is a bulk `fread(0x5380, 0x8e)` (viceroy_unpacked.c:120252,
   * exact mirror of the save's `fwrite` at :120048), so the whole head word
   * block comes back verbatim: `map_mode` (0x5390), `active_unit` (0x5392)
   * and `no_unit_selected` (0x53c6) all resume as saved, and FUN_2b5a's
   * writer pair (:42308-42317) only ever re-derives the other two *from*
   * 0x5392. `(int16)active_unit < 0` is therefore the authority for "nothing
   * selected", and it is exactly what col1_bridge_capture stamps (smell
   * audit #78). Survey of original_saves/dutch-campaign + french-campaign:
   * 7 carry `active_unit 0xffff` (dutch COLONY01/08/09/10, french
   * COLONY01/03/08), all 7 with map_mode 1. The converse does NOT hold —
   * french COLONY09 is map_mode 1 with active_unit 0x50 (and so is
   * original_saves/COLONY01, map_mode 1 with active 0x0000), because
   * entering View Pieces (:42112) sets 0x5390 without touching 0x5392 — so
   * 0x5392 is the only field this may key on, and map_mode rides through as
   * its own live word (capture takes it from game_loop's view_pieces_mode,
   * 2026-09-10).
   *
   * The fallback scan below is a repair for the *other* case: an in-range
   * active_unit whose record was not imported (a Europe-lane sentinel, a
   * dropped row) — there the save did hold a selection and something has to
   * carry it. Firing it for a deliberate 0xffff is what made the #78 stamp
   * write-only (smell audit, this file): those 6 View-Pieces saves loaded
   * with the first on-map unit selected and re-saved as map_mode 0, i.e. the
   * decoder invalidated a field the encoder had just written. Idle is a
   * first-class port state — units_reset leaves selected_id -1 and
   * game_loop's view_pieces_mode / game_end_turn_prompt_active are built for
   * exactly it (game_loop.c honours head.map_mode on load) — so honouring
   * the save needs no surgery, just not overriding it here.
   */
  const bool save_has_no_active_unit = (int16_t)save->head.active_unit < 0;
  if (save->head.active_unit < save->head.unit_count && id_by_index &&
      id_by_index[save->head.active_unit] >= 0) {
    units->selected_id = id_by_index[save->head.active_unit];
  } else if (!save_has_no_active_unit && units->unit_count > 0) {
    for (int i = 0; i < units_slot_end(units); ++i) {
      if (units->units[i].active && units_is_on_map(&units->units[i])) {
        units->selected_id = units->units[i].id;
        break;
      }
    }
  }
  /* 'ESCT': port-only Escort orders, record index -> runtime id. A DOS
   * original or DOS re-save has none and the escorts load idle. */
  {
    const uint8_t* esc = NULL;
    size_t esc_size = 0;
    if (id_by_index && col1_save_ext_find(save, COLONIZE_COL1_EXT_TAG_ESCORT, &esc, &esc_size) &&
        esc_size >= 4 && esc[0] == 1) {
      const int nunits = (int)save->head.unit_count;
      const int n = esc[2] | (esc[3] << 8);
      for (int k = 0; k < n && 4u + 4u * (size_t)(k + 1) <= esc_size; ++k) {
        const uint8_t* p = esc + 4 + 4 * k;
        const int er = p[0] | (p[1] << 8);
        const int lr = p[2] | (p[3] << 8);
        if (er >= nunits || lr >= nunits || id_by_index[er] < 0 || id_by_index[lr] < 0) {
          continue;
        }
        ColonizeUnit* u = units_get(units, id_by_index[er]);
        if (u && u->active && u->aboard_ship_id < 0) {
          u->orders = UNITS_ORDER_FOLLOW;
          u->follow_unit_id = id_by_index[lr];
        }
      }
    }
  }
  free(id_by_index);
  free(consumed);
  ctx->id_by_index = NULL; /* ctx write-back: freed above */
  ctx->consumed = NULL;
}

/* Europe / nation mirror: gold, tax, crosses, recruit pool, market. */
COLONIZE_INTERNAL void col1_bridge_apply_europe_nation(Col1ApplyCtx* ctx) {
  const ColonizeCol1Save* save = ctx->save;
  ColonizeWorldMap* map = ctx->map;
  EuropeScreen* europe = ctx->europe;
  ColonizeCol1BridgeResult* local = &ctx->local;
  /* Europe / nation */
  if (europe) {
    const ColonizeCol1Nation* nat = &save->nation[local->human_nation];
    /* FUN_48d3_007a landfall stamp → Bound ships without an exit tile. */
    if (!europe->last_exit_valid && (nat->return_from_europe_x || nat->return_from_europe_y) &&
        nat->return_from_europe_x < 200 && nat->return_from_europe_y < 200) {
      europe->last_exit_x = nat->return_from_europe_x;
      europe->last_exit_y = nat->return_from_europe_y;
      europe->last_exit_east = europe_exit_east_of(map, europe->last_exit_x);
      europe->last_exit_valid = true;
    }
    europe->gold = (int)nat->gold;
    europe->tax_percent = europe_tax_byte(nat->tax_rate);
    europe->difficulty = save->head.difficulty > 8 ? 8 : save->head.difficulty;
    /* 0xFFFF is the fingerprint of the removed Euro-war all-cargo embargo
     * stand-in (port_bugs.md all_boycotted.SAV). DOS boycotts are king tea-party,
     * one cargo at a time — never all 16 in one event. */
    europe->boycott_bitmap = (nat->boycott_bitmap == 0xFFFFu) ? 0u : nat->boycott_bitmap;
    /* nation+0x1e — Artillery purchase count (FUN_38fd_4b50 price ladder). */
    europe->artillery_bought = (int)nat->artillery_count;
    /*
     * nation+6 — the Recruit passage ladder counter (FUN_38fd_4884 tail,
     * cap 0xb4). port_bugs.md: it was never bridged, so game_apply_col1_save's
     * europe_reset_campaign dropped it to 0 on every load and the passage
     * price fell back to its opening rung.
     */
    europe->recruit_count = nat->recruit_count > 180 ? 180 : nat->recruit_count;
    europe->current_crosses = nat->current_crosses;
    europe->needed_crosses =
      nat->needed_crosses > 0 ? nat->needed_crosses : TURN_DEFAULT_NEEDED_CROSSES;
    europe->liberty_bells_pool = nat->liberty_bells_pool;
    /* port_bugs.md #933: +0xe is genuinely "bells this turn" (FUN_3844_00f2 raw
     * 58382 zeroes it before the colony loop); nothing stashes over it now. */
    europe->liberty_bells_last_turn = nat->liberty_bells_last_turn;
    /* The dialog price is derived state; recompute it now that count,
     * difficulty and crosses are all restored (the EOT tick would otherwise
     * be the first thing to correct it). */
    europe->recruit_passage = europe_compute_recruit_passage(
      europe->recruit_count, europe->difficulty, europe->current_crosses,
      europe->needed_crosses
    );
    /* nation_flags 0x40: 5e52's crosses-immigrant latch (raw 68601), read by
     * 584a's dock drain and never cleared. */
    europe->crosses_immigrant_seen = (nat->nation_flags & 0x40u) != 0;
    /* Bind the nation first: the legacy re-seed below reads eu->bound_nation
     * for the DOS Spain slot-0 override (europe_seed_pool / LAB_38fd_6161). */
    europe_set_nation(europe, local->human_nation, NULL);
    /*
     * Restore the recruit pool from nation+2..+4 rather than leaving the
     * fresh-campaign seed europe_reset_campaign laid down (which, being run
     * before the difficulty is known, is always the Discoverer opener).
     * A save whose three bytes are all job NONE / out of range predates the
     * pool being written, so re-seed it at the save's real difficulty.
     * DOS load never re-seeds at all — the save's bytes win (have_pool).
     */
    {
      bool have_pool = false;
      for (int i = 0; i < EUROPE_POOL_SIZE && i < 3; ++i) {
        if (nat->recruit[i] <= 0x1c) {
          have_pool = true;
        }
      }
      if (have_pool) {
        for (int i = 0; i < EUROPE_POOL_SIZE && i < 3; ++i) {
          europe_set_pool_slot(europe, i, (int)nat->recruit[i]);
        }
      } else {
        europe_seed_pool(europe, (int)europe->difficulty, true);
      }
      /* DOS has no latch: 4884/46d4 test the FF bit live, so a loaded save
       * with Brewster must filter too. The port's eu->brewster_no_criminals
       * is not in the save, so re-derive it here (idempotent substitution,
       * same as 4345_0342 case 0x14). Without it, every post-load pool
       * refill - Recruit menu, Brewster pick, Fountain of Youth - could roll
       * Petty Criminals / Indentured Servants again. */
      europe_apply_brewster(
        europe,
        founding_fathers_nation_has(save, local->human_nation, FF_WILLIAM_BREWSTER) ? 1 : 0
      );
    }
    for (int i = 0; i < europe->cargo_count && i < (int)COLONIZE_COL1_CARGO_TYPES; ++i) {
      europe->cargo[i].bid = nat->trade.euro_price[i];
      europe->trade_nr[i] = nat->trade.nr[i];
      {
        int burden = europe->cargo[i].burden;
        if (burden < 0) {
          burden = 0;
        }
        europe->cargo[i].ask = europe->cargo[i].bid + burden; /* FUN_38fd_0016 */
      }
    }
  }
}

/* Cursor/view clamp + live layer2 occupancy re-sync. */
COLONIZE_INTERNAL void col1_bridge_apply_view_occupancy(Col1ApplyCtx* ctx) {
  const ColonizeCol1Save* save = ctx->save;
  ColonizeWorldMap* map = ctx->map;
  ColonizeUnitPool* units = ctx->units;
  ColonizeColonyPool* colonies = ctx->colonies;
  ColonizeCol1BridgeResult* local = &ctx->local;
  if (local->cursor_x < 0 || local->cursor_x >= map->width) {
    local->cursor_x = map->width / 2;
  }
  if (local->cursor_y < 0 || local->cursor_y >= map->height) {
    local->cursor_y = map->height / 2;
  }
  if (local->view_x < 0 || local->view_x >= map->width) {
    local->view_x = local->cursor_x;
  }
  if (local->view_y < 0 || local->view_y >= map->height) {
    local->view_y = local->cursor_y;
  }

  /* Align live layer2 occupancy with imported pools (tribes from save). */
  col1_bridge_sync_map_occupancy(NULL, map, units, colonies, save);
}

/* Port extension chunks: VTIN village intel, BQUE build queues. */
COLONIZE_INTERNAL void col1_bridge_apply_ext_chunks(Col1ApplyCtx* ctx) {
  const ColonizeCol1Save* save = ctx->save;
  ColonizeColonyPool* colonies = ctx->colonies;
  /* Village trade/skill sidebar rows: restored from the port extension block,
   * or cleared when the save has none (a DOS original, or one DOS re-saved). */
  {
    const uint8_t* intel = NULL;
    size_t intel_size = 0;
    if (col1_save_ext_find(save, COLONIZE_COL1_EXT_TAG_VILLAGE_TRADE_INTEL, &intel, &intel_size)) {
      village_trade_intel_deserialize(intel, intel_size);
    } else {
      village_trade_intel_reset();
    }
  }

  /* Port-only build queues, same deal: restored from 'BQUE', cleared without it. */
  {
    const uint8_t* q = NULL;
    size_t q_size = 0;
    if (!col1_save_ext_find(save, COLONIZE_COL1_EXT_TAG_BUILD_QUEUE, &q, &q_size)) {
      q = NULL;
      q_size = 0;
    }
    colonies_build_queue_deserialize(colonies, q, q_size);
  }

  /* RTST runtime tables: applied on top of the module resets the loader ran;
   * absent (DOS original / DOS re-save) leaves them zero, as a DOS load does. */
  {
    const uint8_t* rt = NULL;
    size_t rt_size = 0;
    if (!col1_save_ext_find(save, COLONIZE_COL1_EXT_TAG_RUNTIME_STATE, &rt, &rt_size)) {
      rt = NULL;
      rt_size = 0;
    }
    runtime_ext_deserialize(ctx->units, ctx->colonies, ctx->map, rt, rt_size);
  }

  /* 'PPLN' pioneer plan + automated Pioneers (mods.pioneer_plan). */
  uint32_t legacy_mods = 0u;
  {
    const uint8_t* pp = NULL;
    size_t pp_size = 0;
    if (!col1_save_ext_find(save, COLONIZE_COL1_EXT_TAG_PIONEER_PLAN, &pp, &pp_size)) {
      pp = NULL;
      pp_size = 0;
    }
    pioneer_plan_deserialize(pp, pp_size, ctx->units);
    legacy_mods |= pp && pp_size > 0 ? 1u << MOD_PIONEER_PLAN : 0u;
  }

  /* 'SAUT' automated Scouts + visited settlements (mods.scout_autoexplore). */
  {
    const uint8_t* sa = NULL;
    size_t sa_size = 0;
    if (!col1_save_ext_find(save, COLONIZE_COL1_EXT_TAG_EXPLORE_AUTO, &sa, &sa_size)) {
      sa = NULL;
      sa_size = 0;
    }
    explore_auto_deserialize(sa, sa_size, ctx->units);
    legacy_mods |= explore_auto_legacy_mods(sa, sa_size);
  }

  /* A port save from before the mods (no RTST record 17) wrote PPLN / SAUT
   * only while settings.json divergences.pioneer_plan / scout_autoexplore /
   * ship_autoexplore were on, so those campaigns keep them. A mods-era save
   * with these chunks always carries a non-zero record 17. hard_king and
   * current_vision left no trace in the save and stay off. */
  if (mods_campaign_mask() == 0u && legacy_mods != 0u) {
    mods_campaign_set(legacy_mods);
  }
}

bool col1_bridge_apply_w(
  const ColonizeWorld* w,
  ColonizeCol1BridgeResult* out,
  char* err,
  size_t err_size
) {
  Col1ApplyCtx ctx = {
    .save = w->col1,
    .map = w->map,
    .units = w->units,
    .colonies = w->colonies,
    .europe = w->europe,
    .err = err,
    .err_size = err_size,
  };
  if (col1_bridge_apply_head(&ctx) != COL1_STAGE_OK) {
    return false;
  }
  col1_bridge_apply_map_planes(&ctx);
  col1_bridge_apply_colonies(&ctx);
  if (col1_bridge_apply_units_reset(&ctx) != COL1_STAGE_OK) {
    return false;
  }
  col1_bridge_apply_europe_lanes(&ctx);
  if (col1_bridge_apply_units(&ctx) != COL1_STAGE_OK ||
      col1_bridge_apply_boarding(&ctx) != COL1_STAGE_OK) {
    return false;
  }
  col1_bridge_apply_active_unit(&ctx);
  col1_bridge_apply_europe_nation(&ctx);
  col1_bridge_apply_view_occupancy(&ctx);
  turn_rank_loaded(); /* before the RTST chunk, which may restore the table */
  col1_bridge_apply_ext_chunks(&ctx);

  if (out) {
    *out = ctx.local;
  }
  diag_info(
    "col1_bridge_apply: turn=%u year=%u nation=%d units=%d colonies=%d europe_skip=%d",
    ctx.local.turn_number,
    ctx.local.year,
    ctx.local.human_nation,
    ctx.local.imported_units,
    ctx.local.imported_colonies,
    ctx.local.skipped_europe_units
  );
  if (err && err_size) {
    err[0] = '\0';
  }
  return true;
}




/*
 * Last-chance DOS hygiene before export: board co-located land onto own ships,
 * and nudge settler-ish euros off village tiles (Danger Will Robinson).
 */
/* ===================== Unit list sanitize for DOS export (col1_bridge_sanitize_units_for_dos) ===================== */
static void col1_bridge_sanitize_units_for_dos(
  ColonizeUnitPool* units,
  const ColonizeWorldMap* map,
  const ColonizeColonyPool* colonies,
  const ColonizeCol1Save* save
) {
  if (!units || !map) {
    return;
  }
  for (int i = 0; i < units_slot_end(units); ++i) {
    ColonizeUnit* land = &units->units[i];
    if (!land->active || land->nation_id < 0 || land->nation_id > 3) {
      continue;
    }
    if (land->aboard_ship_id >= 0 || units_is_sea(units, land->id)) {
      continue;
    }
    /*
     * Same-tile own ship → board — but ONLY when the land unit stands on a
     * water tile (an "ocean sentry orphan": a land unit on water that is not
     * aboard anything is already a broken state DOS cannot represent).
     *
     * port_bugs.md ("ships take away any non-fortified unit as they even enter a
     * colony"): this loop used to board every co-located land unit on ANY
     * tile — and it mutates the LIVE pool during save/export
     * (units_board_stacked stamps Sentry, parks MP, sets aboard_ship_id).
     * Save with a ship docked at a colony and the whole garrison silently
     * became passengers, sailing off with the next departure. Land-tile
     * stacks (colony docks, coastal stacks) are left alone; genuine
     * departures pick Sentry units up through the ordinary move path
     * (units_board_stacked), not here.
     */
    /*
     * port_bugs.md #1059: off-map coords read as water (map_is_water_at), so the
     * Europe park (200,100), the dock and the sea lanes looked like an ocean
     * orphan. Every save then boarded a nation's whole Europe stack onto
     * whatever own hull sat in Europe — the uncapped restore board took 22
     * colonists on one Caravel, ran cargo_ids[] into cargo_count and the
     * next ids landed on the record two slots further on (the Honduras
     * Artillery). Units in Europe are not stranded at sea; leave them.
     */
    if (units_coords_in_europe_park(land->x, land->y) ||
        map_tile_is_land(map, land->x, land->y)) {
      continue;
    }
    for (int s = 0; s < units_slot_end(units); ++s) {
      ColonizeUnit* ship = &units->units[s];
      if (!ship->active || ship->nation_id != land->nation_id) {
        continue;
      }
      if (!units_is_sea(units, ship->id) || ship->x != land->x || ship->y != land->y) {
        continue;
      }
      if (units_board_stacked_restore(units, land->id, ship->id)) {
        break;
      }
    }
  }

  for (int i = 0; i < units_slot_end(units); ++i) {
    ColonizeUnit* land = &units->units[i];
    if (!land->active || land->nation_id < 0 || land->nation_id > 3) {
      continue;
    }
    if (land->aboard_ship_id >= 0 || units_is_sea(units, land->id)) {
      continue;
    }
    /*
     * Missionaries may legitimately stand on a village tile (@ORDERS row 4
     * "Live In Village"), so the nudge skips them. The old local test was
     * strstr(type->name, "Missionary"), which matched NOTHING: the only
     * missionary @UNIT row is "Missionaries" (NAMES.TXT @UNIT row 3), and
     * the Jesuit tier is a @JOB profession (row 24 "Jesuit Missionaries"),
     * not a type name. units_is_missionary tests both, so the exemption now
     * actually fires (audit 2026-09-14 IN-45).
     */
    if (units_is_missionary(units, land)) {
      continue;
    }
    if (land->muskets > 0 || land->horses > 0) {
      continue;
    }
    if (col1_save_tribe_index_at(save, land->x, land->y) < 0) {
      continue;
    }
    int dest_x = -1;
    int dest_y = -1;
    for (int rad = 1; rad <= 3 && dest_x < 0; ++rad) {
      for (int dy = -rad; dy <= rad; ++dy) {
        for (int dx = -rad; dx <= rad; ++dx) {
          if (abs(dx) != rad && abs(dy) != rad) {
            continue;
          }
          const int nx = land->x + dx;
          const int ny = land->y + dy;
          if (!map_tile_is_land(map, nx, ny)) {
            continue;
          }
          if (col1_save_tribe_index_at(save, nx, ny) >= 0) {
            continue;
          }
          if (colonies && colonies_id_at(colonies, nx, ny) >= 0) {
            continue;
          }
          const ColonizeWorld ew = world_make(
            (ColonizeUnitPool*)units, (ColonizeColonyPool*)colonies, (ColonizeWorldMap*)map,
            NULL, false, NULL, NULL
          );
          if (!units_can_enter_w(&ew, land->type_index, nx, ny, land->id)) {
            continue;
          }
          dest_x = nx;
          dest_y = ny;
          break;
        }
        if (dest_x >= 0) {
          break;
        }
      }
    }
    if (dest_x < 0) {
      /* Fallback: any adjacent land, even if crowded. */
      for (int d = 0; d < 8; ++d) {
        const int nx = land->x + MAP_DIR8_DX[d];
        const int ny = land->y + MAP_DIR8_DY[d];
        if (map_tile_is_land(map, nx, ny) && col1_save_tribe_index_at(save, nx, ny) < 0) {
          dest_x = nx;
          dest_y = ny;
          break;
        }
      }
    }
    if (dest_x >= 0) {
      diag_info(
        "DOS sanitize: moved euro unit %d off village (%d,%d)->(%d,%d)",
        land->id,
        land->x,
        land->y,
        dest_x,
        dest_y
      );
      land->x = dest_x;
      land->y = dest_y;
      units_tile_stack_arrive(units, land->id);
    }
  }
}

void col1_bridge_stamp_autosave_head(ColonizeCol1Save* save) {
  if (!save) {
    return;
  }
  save->head.map_modal_active = 0;
  save->head.no_unit_selected = 0;
}

/* ===================== Runtime -> COL1 capture (save export) (col1_bridge_capture_head .. col1_bridge_capture_w) ===================== */
/* port_bugs.md #1107: col1_bridge_capture_w is a dispatcher over the record-family
 * stages below (file order = the original body order). Cross-stage locals live
 * in Col1CaptureCtx (col1_bridge_internal.h). */

/* Head: argument checks, DOS hygiene sanitize, head/stuff/player words. */
COLONIZE_INTERNAL Col1StageStatus col1_bridge_capture_head(Col1CaptureCtx* ctx) {
  ColonizeCol1Save* save = ctx->save;
  const ColonizeWorldMap* map = ctx->map;
  ColonizeUnitPool* units = ctx->units;
  const ColonizeColonyPool* colonies = ctx->colonies;
  char* err = ctx->err;
  const size_t err_size = ctx->err_size;
  const uint16_t year = ctx->year;
  const uint16_t autumn = ctx->autumn;
  const uint32_t turn_number = ctx->turn_number;
  int human_nation = ctx->human_nation;
  const int cursor_x = ctx->cursor_x;
  const int cursor_y = ctx->cursor_y;
  const int view_x = ctx->view_x;
  const int view_y = ctx->view_y;
  if (!save || !map || !units || !colonies) {
    COL1_STAGE_FAIL(err, err_size, "col1_bridge_capture bad args");
  }
  if (!save->owned || !save->map.tile) {
    COL1_STAGE_FAIL(err, err_size, "save has no allocated sections");
  }
  if (map->width != save->head.map_size_x || map->height != save->head.map_size_y) {
    COL1_STAGE_FAIL(
      err,
      err_size,
      "map size mismatch live=%ux%u save=%ux%u",
      map->width,
      map->height,
      save->head.map_size_x,
      save->head.map_size_y
    );
  }
  if (human_nation < 0 || human_nation >= (int)COLONIZE_COL1_NATION_COUNT) {
    human_nation = 0;
  }
  ctx->human_nation = human_nation; /* ctx write-back */

  col1_bridge_sanitize_units_for_dos(units, map, colonies, save);

  save->head.year = year;
  save->head.autumn = autumn;
  save->head.turn = (uint16_t)(turn_number > 0xffffu ? 0xffffu : turn_number);
  /*
   * DS:0x8540/0x853e (focus tile = the map cursor) and DS:0x17c/0x17e (camera
   * centre) are two independent DOS words, and real DOS saves prove it: of the
   * 11 in-game saves under original_saves/, 5 carry a cursor and a viewport
   * that differ (dutch-campaign COLONY01 43,65 vs 45,66; 02 40,64 vs 43,67;
   * 03 42,64 vs 40,70; 04 44,52 vs 50,49; 05/06 likewise). Capture used to
   * write the cursor into both pairs, so the camera position was discarded on
   * every save (smell audit #79).
   */
  save->stuff.x = (uint16_t)cursor_x;
  save->stuff.y = (uint16_t)cursor_y;
  save->stuff.viewport_x = (uint16_t)view_x;
  save->stuff.viewport_y = (uint16_t)view_y;
  /* No power at the controls (CHEAT Set Human "None", the demo): every
   * control byte stays 1 and DS:0x5398 keeps its value. */
  const bool all_ai = col1_all_ai_fixed_nation(save) >= 0;
  if (!all_ai) {
    save->player[human_nation].control = 0;
  }
  /* Hot-seat (docs/hotseat.md): the control table holds every human power
   * and DS:0x5398 the fixed one, so both stay as the game has them. */
  const bool hotseat = col1_save_hotseat(save);
  /* DOS 0x543f polarity: 0 = human. A stale save (pre-fix template) can carry
   * a second control==0 on nation 0 — DOS then runs England's turn as a HUMAN
   * (input stop, fog view flips to England; port_bugs.md #282). Heal: any other
   * Euro slot still at 0 becomes AI (1); withdrawn (2) is preserved. */
  for (int n = 0; n < (int)COLONIZE_COL1_NATION_COUNT && !hotseat; ++n) {
    if (n != human_nation && save->player[n].control == 0) {
      save->player[n].control = 1;
    }
  }
  /* A head whose human_player disagrees with the control table is the old
   * zero-filled port head (its 0x53a4 was 0 too, so DOS locked onto England's
   * fog after the first EOT: port_bugs.md #282, still_foggy.SAV). */
  const bool stale_head =
    !hotseat && save->head.human_player != (uint16_t)human_nation;
  /* DOS DS:0x5398 — the new-game path never stamped it, so a non-English
   * campaign saved human_player=0 forever (misleads every head.human_player
   * reader on later loads). */
  if (!hotseat || save->head.human_player >= COLONIZE_COL1_NATION_COUNT ||
      save->player[save->head.human_player].control != 0) {
    save->head.human_player = (uint16_t)human_nation;
  }
  /* DOS DS:0x5394/0x5396 both equal the human slot in every DOS in-game save
   * (Dutch goldens carry 3/3/3) — saves only happen mid human Move Pieces.
   * Left at the template's 0, DOS resumes the nation-0 EOT as "human"
   * (immediate @PRICEUP dialog) and draws fog for the wrong viewer. */
  save->head.nation_turn = (uint16_t)human_nation;
  /* DS:0x53a4 SETVIEW override (CHEAT Reveal Map nation row; port_bugs.md #1170):
   * DOS's turn pass pins the map view to it when 0..3 (`view = 0x5398; if
   * (0x53a4 >= 0) view = 0x53a4`), so DOS saves carry curr = fixed then.
   * 0xffff = no override, as every real save carries. A fixed view equal to
   * the human is no view at all, and a stale head's is garbage: both heal to
   * 0xffff. */
  if (stale_head || save->head.fixed_nation_map_view > 3u ||
      save->head.fixed_nation_map_view == (uint16_t)human_nation) {
    save->head.fixed_nation_map_view = 0xffffu;
  }
  /* DS:0x5396 is stored, not derived (port_bugs.md #1573): a Reveal Map nation row
   * leaves it on that nation through Complete Map / No Special View until the next
   * turn pass (game_viewpoint_turn_pass), and a save taken then carries it. Only a
   * head without one (the new-game template's 0xffff, a stale head) gets the pass's
   * value, as FUN_75c2's new game writes it (raw 121604-121608). */
  if (stale_head || save->head.curr_nation_map_view > 3u) {
    save->head.curr_nation_map_view = save->head.fixed_nation_map_view <= 3u
                                        ? save->head.fixed_nation_map_view
                                        : (uint16_t)human_nation;
  }
  /* DS:0x53a2 show_entire_map: the Complete Map cheat / post-win reveal.
   * It is live state, not a template field — game_apply_setview stamps it on
   * SETVIEW, turn.c LAB_0b4a stamps it on victory, and it is read back as the
   * fog bypass (game_loop 550, colonies_known_to) and as the Foreign Affairs
   * "all colonies" gate (reports.c 3160: DOS `FUN_281f_07b4(viewer,4) ||
   * DS:0x53a2`). `save` IS the live head here, so zeroing it dropped the
   * reveal on every save; keep what the runtime holds, normalized to DOS's
   * 0/1 (DOS only ever writes those two values). */
  save->head.show_entire_map = (uint16_t)(save->head.show_entire_map != 0 ? 1 : 0);
  /*
   * port_bugs.md interop (port_saves/interop pair): DOS's own in-game saves carry
   * DS:0x53c2 turn_loop_running = 1 and DS:0x53c4 map_modal_active = 1. The
   * port wrote 0/0, and DOS's IN-GAME load restores 0x53c2 into its running
   * main loop — the `while` gate reads 0 and DOS falls straight out to the
   * command line right after the "loaded COLONY##.SAV" popup ("crashes
   * VICEROY.EXE"; a main-menu load reinitializes the flag itself, which is
   * why that path worked). Mirror DOS's live values.
   */
  save->head.turn_loop_running = 1;
  save->head.map_modal_active = 1;
  /* port_bugs.md #228: a WoI save must carry the crown slot (DS:0x53d2) — with -1
   * DOS picks its own crown at load and can collide with the cached
   * intervention ally (0x53d4), mislabeling the intervention force "Tory".
   * Belt for campaigns declared before ai_king_do_declare stamped it. */
  if (save->head.game_options.woi && save->head.crown_nation_id < 0) {
    save->head.crown_nation_id = (int16_t)ai_king_crown_nation(human_nation);
  }
  return COL1_STAGE_OK;
}

/* Map planes: terrain/mask/path/seen, blank post_map connectivity. */
COLONIZE_INTERNAL void col1_bridge_capture_map_planes(Col1CaptureCtx* ctx) {
  ColonizeCol1Save* save = ctx->save;
  const ColonizeWorldMap* map = ctx->map;
  for (size_t i = 0; i < save->map.tile_count; ++i) {
    save->map.tile[i] = col1_mp_terrain_to_tile(map->terrain[i]);
    if (save->map.mask && map->improve) {
      uint8_t m = save->map.mask[i];
      if ((map->improve[i] & MAP_IMPROVE_ROAD) != 0) {
        m = (uint8_t)(m | 0x08u);
      } else {
        m = (uint8_t)(m & (uint8_t)~0x08u);
      }
      if ((map->improve[i] & MAP_IMPROVE_PLOWED) != 0) {
        m = (uint8_t)(m | 0x40u);
      } else {
        m = (uint8_t)(m & (uint8_t)~0x40u);
      }
      /* Occupancy bits (has_unit / has_city) are rebuilt after unit export. */
      save->map.mask[i] = m;
    }
    if (save->map.path && map->layer3) {
      save->map.path[i] = map->layer3[i];
    }
  }
  if (save->map.seen) {
    map_seen_to_col1(map, save->map.seen, save->map.tile_count);
  }

  /*
   * FUN_67f4_0088: new-game / blank templates need sea/land connectivity +
   * continent tallies. Preserve nonzero DOS post_map (and the 10 B tail).
   */
  if (col1_post_map_is_blank(&save->post_map)) {
    col1_post_map_rebuild_connectivity(&save->post_map, map);
  }
  /* Repairs seed-0 port saves on their next write (see the apply side). */
  if (map->prime_resource_seed != 0) {
    save->post_map.prime_resource_seed = map->prime_resource_seed;
  }
}

/* Human nation economy from the Europe screen (market mirror, recruit pool). */
COLONIZE_INTERNAL void col1_bridge_capture_nation_europe(Col1CaptureCtx* ctx) {
  ColonizeCol1Save* save = ctx->save;
  const EuropeScreen* europe = ctx->europe;
  const int human_nation = ctx->human_nation;
  /*
   * Nations / indian: live Col1 snapshot already holds AI diplo/contact blobs.
   * Refresh human economy from Europe UI; leave other nations' bytes intact.
   * No power at the controls (CHEAT Set Human "None", the demo): the mirror
   * is display-only and the AI writes DS:0x5398's record itself (tax, bells,
   * crosses, recruit pool; gold through europe_nation_gold_add), so copying
   * the idle screen back zeroed them every turn (pt7: England tax 0, bells 0,
   * no Founding Father in 431 turns).
   */
  if (europe && col1_all_ai_fixed_nation(save) < 0) {
    ColonizeCol1Nation* nat = &save->nation[human_nation];
    nat->gold = (uint32_t)(europe->gold < 0 ? 0 : europe->gold);
    /* The byte round-trips: a signed DOS tax (DB-78) or an unsigned one. */
    nat->tax_rate = (uint8_t)europe->tax_percent;
    nat->artillery_count =
      (uint16_t)(europe->artillery_bought < 0 ? 0 : europe->artillery_bought);
    nat->recruit_count = europe->recruit_count > 180 ? 180 : europe->recruit_count;
    /*
     * Same 0xFFFF heal the import does (see the apply side): the nation copy
     * is the authoritative one — europe->boycott_bitmap is only its mirror —
     * so heal it here too, or a snapshot that never went through the load
     * path's repair writes the removed all-cargo-embargo fingerprint straight
     * back out to the file (port_bugs.md all_boycotted.SAV). Never copy the mirror
     * over nation: ai_king tea-party / ai_diplo embargo write the nation word
     * directly and the Europe screen may not have rendered since.
     */
    if (nat->boycott_bitmap == 0xFFFFu) {
      nat->boycott_bitmap = 0;
    }
    /*
     * nation+2..+4 — the three recruit-pool slots (DOS reads them as job
     * bytes in FUN_38fd_4884 / 46d4; the port's AI already keeps its own
     * nations' pools here). The human's pool lived only in EuropeScreen, so
     * saving and reloading rerolled it. Empty slot = 0x1c (job NONE), which
     * DOS itself draws as Free Colonists.
     */
    for (int i = 0; i < EUROPE_POOL_SIZE && i < 3; ++i) {
      const int job = europe->pool[i].filled ? europe->pool[i].profession : 0x1c;
      nat->recruit[i] = (uint8_t)((job >= 0 && job <= 0x1c) ? job : 0x1c);
    }
    nat->current_crosses = europe->current_crosses;
    nat->needed_crosses = europe->needed_crosses > 0 ? europe->needed_crosses : TURN_DEFAULT_NEEDED_CROSSES;
    nat->liberty_bells_pool = europe->liberty_bells_pool;
    nat->liberty_bells_last_turn = europe->liberty_bells_last_turn;
    for (int i = 0; i < europe->cargo_count && i < (int)COLONIZE_COL1_CARGO_TYPES; ++i) {
      int bid = europe->cargo[i].bid;
      if (bid < 0) {
        bid = 0;
      }
      if (bid > 255) {
        bid = 255;
      }
      nat->trade.euro_price[i] = (uint8_t)bid;
      nat->trade.nr[i] = europe->trade_nr[i];
    }
  }
}

/* Colonies: rebuild the record list from live colonies (Col1-only fields kept by xy). */
COLONIZE_INTERNAL Col1StageStatus col1_bridge_capture_colonies(Col1CaptureCtx* ctx) {
  ColonizeCol1Save* save = ctx->save;
  const ColonizeColonyPool* colonies = ctx->colonies;
  char* err = ctx->err;
  const size_t err_size = ctx->err_size;
  /* Rebuild colony list from live colonies; preserve Col1-only fields by xy. */
  const ColonizeCol1Colony* old_colony = save->colony;
  const uint16_t old_count = save->head.colony_count;
  uint16_t n = (uint16_t)colonies->colony_count;
  if (n > COLONIZE_COLONIES_MAX) {
    n = COLONIZE_COLONIES_MAX;
  }
  ColonizeCol1Colony* neu = NULL;
  if (n > 0) {
    neu = calloc(n, sizeof(ColonizeCol1Colony));
    if (!neu) {
      COL1_STAGE_FAIL(err, err_size, "oom colonies export");
    }
  }
  int written = 0;
  for (int i = 0; i < COLONIZE_COLONIES_MAX && written < (int)n; ++i) {
    const ColonizeColony* src = &colonies->colonies[i];
    if (!src->active) {
      continue;
    }
    ColonizeCol1Colony* dst = &neu[written++];
    memset(dst, 0, sizeof(*dst));
    bool matched_old = false;
    if (old_colony) {
      for (uint16_t oi = 0; oi < old_count; ++oi) {
        if (old_colony[oi].x == (uint8_t)src->x && old_colony[oi].y == (uint8_t)src->y) {
          *dst = old_colony[oi];
          matched_old = true;
          break;
        }
      }
    }
    if (!matched_old) {
      /* DOS FUN_364b_1ba8 founding: divisor seeded to 100 (dividend 0) so a
       * brand-new colony's SoL% doesn't instantly saturate off one turn of
       * bells vs a tiny pop*2 divisor. */
      dst->rebel_divisor = 100;
    }
    dst->x = (uint8_t)src->x;
    dst->y = (uint8_t)src->y;
    /* 24-byte COL1 slot: bound by the DESTINATION (src->name is the wider
     * live buffer). No re-pad: a new record is already zeroed, and a matched
     * old one keeps DOS's stale bytes past the NUL (golden_idle_independence
     * compares them byte-exact). */
    str_copy_trunc(dst->name, sizeof(dst->name), src->name);
    dst->nation_id = (uint8_t)src->nation_id;
    dst->population = (uint8_t)(src->colonist_count > 32 ? 32 : src->colonist_count);
    dst->hammers = (uint16_t)(src->hammers < 0 ? 0 : (src->hammers > 65535 ? 65535 : src->hammers));
    /* Mirror of the import-side fix above: raw COL1 code == @BUILDING
     * file-order index directly, none is 0xFF. See col1_bridge_apply's
     * comment on this same field for the golden evidence. */
    if (src->building_in_production < 0) {
      dst->building_in_production = 0xFF;
    } else {
      dst->building_in_production = (uint8_t)src->building_in_production;
    }
    for (int p = 0; p < (int)COLONIZE_COL1_COLONY_POP_MAX; ++p) {
      dst->profession[p] = src->col1_tail_profession[p];
      dst->occupation[p] = src->col1_tail_occupation[p];
    }
    for (int p = 0; p < dst->population; ++p) {
      const ColonizeColonist* c = &src->colonists[p];
      int prof = c->profession;
      if (prof < 0) {
        prof = UNITS_JOB_NONE;
      }
      dst->profession[p] = (uint8_t)prof;
      dst->occupation[p] = (uint8_t)colonies_colonist_occupation_job(colonies, c);
    }
    /*
     * Colonist order = the runtime order. DOS insert-sorts by occupation
     * only when a colonist is ADDED and never re-sorts on a job change, so
     * real saves carry unsorted arrays (french COLONY00 Jamestown is
     * [13,0,12,6,4]; seed-100 1515's Dutch colony is [0,6,4] after an AI
     * join). The canonical full sort this export used to apply moved
     * workers DOS leaves in place. col1_new_index stays the identity map
     * the per-colonist blocks below index through.
     */
    int col1_new_index[COLONIZE_COL1_COLONY_POP_MAX];
    for (int k = 0; k < (int)COLONIZE_COL1_COLONY_POP_MAX; ++k) {
      col1_new_index[k] = k;
    }
    /*
     * +0x60 nibbles = the per-colonist education counter, permuted with
     * the canonical colonist reorder exactly as DOS does it (raw
     * 47225/47241 stash 0d1c per colonist and write 0a7e back at the new
     * slot). The writer FUN_15eb_0cbc clamps at 15 (raw 10231-10233), so
     * the counter saturates rather than wrapping — an AI colony reads 0
     * because its colonists were just seated, a long-lived human colony
     * reads 15.
     */
    {
      uint8_t nib[COLONIZE_COL1_COLONY_POP_MAX];
      /* DOS updates the live roster only; past pop, FUN_15eb_0d04 leaves
       * the last departed colonist's counter (fresh 1592 Cayenne slot 1;
       * 1529 Isabella slot 2 = 1, ticked before the colonist left). */
      for (int p = 0; p < (int)COLONIZE_COL1_COLONY_POP_MAX; ++p) {
        nib[p] = src->col1_tail_turns[p];
      }
      for (int p = 0; p < dst->population && p < (int)COLONIZE_COL1_COLONY_POP_MAX; ++p) {
        /* col1_new_index maps old colonist index -> canonical position. */
        uint8_t v = src->colonists[p].turns_in_job;
        if (v > 0x0fu) {
          v = 0x0fu; /* FUN_15eb_0cbc clamp, raw 10231-10233 */
        }
        nib[col1_new_index[p]] = v;
      }
      for (int s = 0; s < 16; ++s) {
        dst->specialty[s].even = nib[s * 2];
        dst->specialty[s].odd = nib[s * 2 + 1];
      }
    }
    for (int c = 0; c < COLONIZE_CARGO_COUNT; ++c) {
      int s = src->stock[c];
      if (s < 0) {
        s = 0;
      }
      if (s > 65535) {
        s = 65535;
      }
      dst->stock[c] = (uint16_t)s;
    }
    for (int ti = 0; ti < (int)COLONIZE_COL1_COLONY_TILES; ++ti) {
      dst->tiles[ti] = (int8_t)-1; /* DOS empty = 0xff */
    }
    for (int rti = 0; rti < COLONIZE_COLONY_FIELD_TILES_MAX; ++rti) {
      const int who = (int)src->tiles[rti];
      const int cti = col1_tile_index_from_runtime(rti);
      if (who < 0 || who >= dst->population) {
        /* Outer slots keep whatever the save carried, even when it names no
         * colonist of this colony (byte-exact interop, port_bugs.md #593). */
        if (rti >= COLONIZE_COLONY_FIELD_TILES && who >= 0) {
          dst->tiles[cti] = (int8_t)who;
        }
        continue;
      }
      /* Remap through the DOS-canonical colonist ordering above. */
      dst->tiles[cti] = (int8_t)col1_new_index[who];
    }
    col1_encode_colony_buildings(colonies, src, &dst->buildings);
    /*
     * +0x95 / +0x96 are DOS level COUNTERS (FUN_364b_0114 INCs one per
     * completed tier, so 0..2) and are the ONLY record of the upper tier:
     * DOS gives Warehouse Expansion and Capitol Expansion no bit in the
     * packed building word (see col1_apply_colony_buildings). Derive the
     * counter from what the colony owns, keep whichever is higher, clamp.
     */
    {
      uint8_t wh = 0;
      uint8_t cap = 0;
      {
        static const ColonizeBuildingRow k_wh[] = {
          COLONY_BUILDING_WAREHOUSE, COLONY_BUILDING_WAREHOUSE_EXPANSION
        };
        static const ColonizeBuildingRow k_cp[] = {
          COLONY_BUILDING_CAPITOL, COLONY_BUILDING_CAPITOL_EXPANSION
        };
        for (int t = 0; t < 2; ++t) {
          const int wi = colonies_building_row(colonies, k_wh[t]);
          if (wi >= 0 && wi < COLONIZE_BUILDING_TYPES_MAX && src->has_building[wi]) {
            wh = (uint8_t)(t + 1);
          }
          const int ci = colonies_building_row(colonies, k_cp[t]);
          if (ci >= 0 && ci < COLONIZE_BUILDING_TYPES_MAX && src->has_building[ci]) {
            cap = (uint8_t)(t + 1);
          }
        }
      }
      dst->warehouse_level = src->warehouse_level > wh ? src->warehouse_level : wh;
      dst->capitol_level = src->capitol_level > cap ? src->capitol_level : cap;
      if (dst->warehouse_level > 2u) {
        dst->warehouse_level = 2u; /* heal saves written before this fix */
      }
      if (dst->capitol_level > 2u) {
        dst->capitol_level = 2u;
      }
    }
    memcpy(dst->visible_to_euro, src->pop_on_map, sizeof(dst->visible_to_euro));
    memcpy(dst->fortification_on_map, src->fort_on_map, sizeof(dst->fortification_on_map));
    if (src->nation_id >= 0 && src->nation_id < 4 && dst->visible_to_euro[src->nation_id] == 0) {
      dst->visible_to_euro[src->nation_id] = 1; /* FUN_13f1_00a6 seed for the owner */
    }
    {
      uint16_t bits = src->custom_house_bits;
      memcpy(&dst->custom_house, &bits, sizeof(bits));
    }
    dst->labor_shortage = src->labor_shortage;
    dst->garrison_quota = src->garrison_quota;
    dst->specialty_cargo = src->specialty_cargo;
    dst->cargo_idle_turns = src->cargo_idle_turns;
    dst->improve_timer = src->improve_timer;
    dst->build_ai_flags = src->build_ai_flags;
    {
      uint8_t af = src->ai_flags;
      memcpy(&dst->ai_flags, &af, sizeof(af));
    }
    {
      uint8_t cf = src->colony_flags;
      memcpy(&dst->flags, &cf, sizeof(cf));
    }
    dst->cargo_produced_mask = src->cargo_produced_mask;
    dst->hammers_purchased = src->hammers_purchased;
    dst->depletion_counter = src->depletion_counter;
  }
  free(save->colony);
  save->colony = neu;
  save->head.colony_count = (uint16_t)written;
  return COL1_STAGE_OK;
}

/* Units: size + allocate the record array, stack-order and id remap tables. */
COLONIZE_INTERNAL Col1StageStatus col1_bridge_capture_units_alloc(Col1CaptureCtx* ctx) {
  ColonizeUnitPool* units = ctx->units;
  const EuropeScreen* europe = ctx->europe;
  char* err = ctx->err;
  const size_t err_size = ctx->err_size;
  /* Rebuild units from live pool (includes natives only if still in pool). */
  int live = 0;
  for (int i = 0; i < units_slot_end(units); ++i) {
    if (units->units[i].active) {
      live++;
    }
  }
  /* Human Europe-screen ships (harbor / Expected / Bound) live only in the
   * EuropeScreen lists, not the pool — reserve room to write them back. */
  const int europe_ships =
    europe ? (europe->harbor_ships + europe->expected_ships + europe->bound_ships) : 0;
  /* Dock immigrants whose mirror unit was never spawned are written back
   * from the dock array itself (see the reconciliation below) — reserve a
   * full dock's worth of records for them. */
  const int europe_dockers = europe ? europe->dock_count : 0;
  const int capacity = live + europe_ships * (1 + EUROPE_SHIP_CARGO_MAX) + europe_dockers;
  ColonizeCol1Unit* neu = NULL;
  uint64_t* stack_order_by_col1 = NULL;
  if (capacity > 0) {
    neu = calloc((size_t)capacity, sizeof(ColonizeCol1Unit));
    if (!neu) {
      COL1_STAGE_FAIL(err, err_size, "oom units export");
    }
    stack_order_by_col1 = calloc((size_t)capacity, sizeof(uint64_t));
    if (!stack_order_by_col1) {
      free(neu);
      COL1_STAGE_FAIL(err, err_size, "oom unit stack order export");
    }
  }
  int* runtime_to_col1 = calloc((size_t)(units->next_id + 1), sizeof(int));
  if (!runtime_to_col1) {
    free(stack_order_by_col1);
    free(neu);
    COL1_STAGE_FAIL(err, err_size, "oom unit remap");
  }
  for (int i = 0; i <= units->next_id; ++i) {
    runtime_to_col1[i] = -1;
  }

  ctx->capacity = capacity; /* ctx write-back */
  ctx->neu = neu;
  ctx->stack_order_by_col1 = stack_order_by_col1;
  ctx->runtime_to_col1 = runtime_to_col1;
  return COL1_STAGE_OK;
}

/* Units: one record per live pool unit (moves, orders, goto, cargo/holds, origin). */
COLONIZE_INTERNAL void col1_bridge_capture_unit_records(Col1CaptureCtx* ctx) {
  ColonizeCol1Save* save = ctx->save;
  ColonizeUnitPool* units = ctx->units;
  const ColonizeColonyPool* colonies = ctx->colonies;
  const int active_unit_id = ctx->active_unit_id;
  ColonizeCol1Unit* neu = ctx->neu;
  uint64_t* stack_order_by_col1 = ctx->stack_order_by_col1;
  int* runtime_to_col1 = ctx->runtime_to_col1;
  int written = 0;
  /* DOS "no active unit" = 0xffff (dutch-campaign COLONY09 / french
   * COLONY08 originals, saved in View mode). 0 claimed unit 0 active. */
  int active_col1 = -1;
  for (int i = 0; i < units_slot_end(units); ++i) {
    const ColonizeUnit* src = &units->units[i];
    if (!src->active) {
      continue;
    }
    ColonizeCol1Unit* dst = &neu[written];
    memset(dst, 0, sizeof(*dst));
    dst->x = (uint8_t)src->x;
    dst->y = (uint8_t)src->y;
    /* Port-internal dock mirrors live at literal (236,236); the DOS dock
     * lane is per-nation 236+n (french-campaign originals carry 237). */
    if (src->x == EUROPE_PARK_XY && src->y == EUROPE_PARK_XY && (src->nation_id & 0xF) < 4) {
      dst->x = (uint8_t)(EUROPE_PARK_XY + (src->nation_id & 3));
      dst->y = dst->x;
    }
    dst->type = (uint8_t)(src->type_index < 0 ? 0 : src->type_index);
    dst->nation_id = (uint8_t)(src->nation_id & 0xF);
    {
      /* DOS fog draw: (0x10<<viewer) & vis_mask. Live mask (reveal marks,
       * move resets). Ordinary Euro map units carry their owner bit, but
       * FUN_43f7_0982 stamps freshly landed REF units with the target bit
       * only (raw 74142/74210); do not synthesize the crown bit on export.
       * Units off the map (x/y >= 200) export their live mask: 0 for most
       * (FUN_48d3_007a clears a hull sailing for Europe, 06b4 stamps
       * nothing there), but a hull FUN_5fef_0352 parked for repair keeps
       * its map mask, also after the repair (DOSBox independence 6->7: the
       * crown Man-O-War at 236,236 saves vis 9; america2 resync 130). */
      const int nat = src->nation_id & 0xF;
      /* The crown is the withdrawn slot until the declaration; after it DOS
       * sets that slot's control to 1 (AI) and withdraws the others
       * (independence-seed-100 000003), so name it by the King's slot,
       * the raw DS:0x53d2 word (no human-peer fallback). */
      const bool crown =
        nat >= 0 && nat < 4 &&
        (ai_king_independence_declared(save)
           ? nat == (int)save->head.crown_nation_id
           : save->player[nat].control == 2);
      uint8_t vis = (uint8_t)(src->col1_vis_mask & 0x0Fu);
      if (units_coords_in_europe_park(src->x, src->y)) {
        /* Live: 007a's 0968 clears a hull sailing for Europe, units made
         * there start at 0, a damaged or repaired hull keeps its map mask. */
      } else if (nat >= 0 && nat < 4 && !crown) {
        vis = (uint8_t)(vis | (1u << (nat & 3)));
      }
      dst->vis_mask = vis;
    }
    {
      /*
       * Col1 +0x05 = moves_spent in thirds. Euro units export
       * max_mp - moves (units aboard a ship always 0, like COLONY00);
       * natives export the literal byte (Brave engine keeps DOS spent in
       * moves).
       */
      const ColonizeUnitType* ut = units_type(units, src->type_index);
      if (src->nation_id >= 0 && src->nation_id <= 3) {
        /* Symmetric with the import above (col1_bridge_unit_max_mp): read
         * Magellan off `save`, not the units module's optional FF global. */
        const int max_mp = col1_bridge_unit_max_mp(ut, src->nation_id, save);
        int spent = 0;
        if (src->aboard_ship_id >= 0) {
          /* A passenger's byte is whatever it carried aboard: DOS never
           * rewrites +0x3149 in the hold (port_bugs.md #544). A live `moves`
           * means it was woken aboard; the park zero means aboard_moves
           * (-1 = nothing spent). */
          const int left = src->moves > 0 ? src->moves
                           : (src->aboard_moves >= 0 ? src->aboard_moves : max_mp);
          spent = max_mp > left ? max_mp - left : 0;
        } else if (src->moves <= 0) {
          /*
           * Transports follow exactly the same ladder as land units. The
           * arm that used to sit above this one — "any transport whose
           * orders are not goto/sail exports 0" — made everything below
           * unreachable for ships and wagons, so a ship the player had
           * moved two of its four tiles saved as spent 0 and reloaded with
           * a full turn. It cited COLONY00's idle Merchantman, but nothing
           * in the record distinguishes idle from spent, and DOS does not
           * blank the byte: across the 47 original saves, 104 of the 254
           * on-map Euro transports carrying non-goto orders have a nonzero
           * spent byte (COLONY00-original unit 2, the very Merchantman,
           * carries 18; dutch-campaign COLONY01 unit 35 Caravel 15, unit 36
           * Wagon Train 6). AI ships never tripped it because their orders
           * are 11/12, which is why the TURN goldens stayed quiet.
           * Smell audit 2026-09-10 F1.
           */
          /*
           * Exhausted: the whole allotment is gone, so the spent byte is
           * the allotment. DOS clears spent only at the TOP of a calendar
           * tick (year_loop mid-pass, DS:0x3149 loop) — NOT when a nation's
           * day ends: every human-side original save carries live spent
           * bytes for the AI nations that already acted this tick
           * (valid-lategame COLONY02 nation 1: 11 Dragoons at 12 thirds =
           * their full 4-tile allotment; dutch2-t0 nations 0/1 likewise,
           * with 13..19 where DOS's overspend ADD ran past max). Exporting
           * 0 here refunded a full turn of movement to every exhausted land
           * unit on save+reload (smell #75). Sentry/Fortified keep their
           * real MP overnight (port_bugs.md #715), so a zero is always a spend.
           */
          spent = max_mp - src->moves; /* < 0 = DOS overspend past the allotment */
        } else if (src->moves < max_mp) {
          spent = max_mp - src->moves;
        }
        dst->moves = (uint8_t)(spent < 0 ? 0 : (spent > 255 ? 255 : spent));
      } else {
        dst->moves = (uint8_t)(src->moves < 0 ? 0 : src->moves);
      }
    }
    if (src->aboard_ship_id >= 0) {
      dst->orders = UNITS_ORDER_SENTRY; /* sentry if aboard */
    } else if (src->orders == UNITS_ORDER_FOLLOW) {
      dst->orders = UNITS_ORDER_NONE; /* port-only Escort: 'ESCT' keeps it */
    } else if (src->orders != UNITS_ORDER_NONE) {
      dst->orders = (uint8_t)src->orders;
    } else {
      dst->orders = UNITS_ORDER_NONE;
    }
    /* Goto: the stored +0x314d/e bytes, whatever the orders. DOS leaves them
     * alone on an idle transport (independence-seed-100 000001: Dutch
     * Merchantman on orders 0 keeps goto (50,51) one tile off; the old
     * "idle ship goto == xy" export rewrote it). */
    {
      const bool goto_none = src->goto_x == UNITS_GOTO_NONE || src->goto_y == UNITS_GOTO_NONE ||
                             src->goto_x < 0 || src->goto_y < 0;
      if (goto_none) {
        dst->goto_x = 0;
        dst->goto_y = 0;
      } else {
        dst->goto_x = (uint8_t)src->goto_x;
        dst->goto_y = (uint8_t)src->goto_y;
      }
    }
    {
      /* FUN_1427_06b4: transports (cargo>0) always profession 0. */
      const ColonizeUnitType* ut = units_type(units, src->type_index);
      if (ut && ut->cargo > 0) {
        dst->profession = 0;
      } else {
        dst->profession = (uint8_t)(src->profession < 0 ? UNITS_JOB_NONE : src->profession);
      }
      /*
       * A unit running a trade route (orders 2) has no profession, so DOS
       * reuses this very byte (unit +0x17, DS:0x315b) as the route cursor:
       * FUN_1427_0f64/0f74 own the low nibble (trade_route[] slot 0..11)
       * and FUN_1427_0f8e/0fa0 the high nibble (stop index), which is what
       * FUN_479b_0bd0 reads to bind DS:0x9e14/0x9e18 before servicing a
       * stop. The port keeps the pair unpacked at runtime (follow_unit_id =
       * slot, col1_counter16 = stop); without this the slot was never written
       * to the file at all, so every reload dropped the wagon/ship off its
       * route and it just sat in the activation queue (port_bugs.md
       * trade_route_wagon.SAV).
       */
      if (dst->orders == (uint8_t)UNITS_ORDER_TRADE_ROUTE) {
        const bool unit_sea = ut && ut->domain == COLONIZE_UNIT_DOMAIN_SEA;
        if (col1_bridge_trade_cursor_valid(save, src->follow_unit_id, unit_sea)) {
          const int stop =
            col1_bridge_trade_cursor_stop(save, src->follow_unit_id, src->col1_counter16);
          dst->profession = col1_bridge_trade_cursor_pack(src->follow_unit_id, stop);
        } else {
          /* Symmetry with apply: a cursor the decoder would reject must not
           * be written with orders 2 behind it, or the automation is dropped
           * at load time instead of at save time. DOS never reaches this
           * state (FUN_647e_1486 clears order 2 off units whose route is
           * deleted), so writing the idle unit is the DOS-consistent
           * outcome, and it is exactly what apply would have produced. */
          dst->orders = UNITS_ORDER_NONE;
        }
      }
    }
    dst->col1_counter16 =
      (uint8_t)(src->col1_counter16 < 0 ? 0 : (src->col1_counter16 > 255 ? 255 : src->col1_counter16));
    /* Unpack col1_flags15's raw byte into the 8 named single-bit fields
     * (was one unknown15_lo:7 blob; see col1_save.h). */
    dst->unknown15_bit0 = (src->col1_flags15 & 0x01u) != 0 ? 1u : 0u;
    dst->roam_reeval_pending = (src->col1_flags15 & 0x02u) != 0 ? 1u : 0u;
    dst->stack_has_founders_or_military = (src->col1_flags15 & 0x04u) != 0 ? 1u : 0u;
    dst->stack_has_military = (src->col1_flags15 & 0x08u) != 0 ? 1u : 0u;
    dst->wander_dest_chosen = (src->col1_flags15 & 0x10u) != 0 ? 1u : 0u;
    dst->garrison_request_pending = (src->col1_flags15 & 0x20u) != 0 ? 1u : 0u;
    dst->bound_in_transit = (src->col1_flags15 & 0x40u) != 0 ? 1u : 0u;
    dst->ship_damaged = (src->col1_flags15 & 0x80u) != 0 ? 1u : 0u;
    /* Natives: origin = home tribe index / 0xff. Euro units: home colony
     * index (COL1 +0x06, the byte 20e6's haul band and colony tick bind) —
     * col1_origin is now live AI state (spawn inits it to 0xff, the load
     * matrix / 457e walk / colony tick write it), so export it verbatim. */
    if ((src->nation_id & 0xF) < 4) {
      /* col1_origin holds the colony id; DOS stores the array index, and a
       * deleted colony compacts the array (raw 58156-58200). */
      dst->origin = src->col1_origin;
      if (colonies && src->col1_origin < 0x80) {
        const int found = colonies_dos_index(colonies, (int)src->col1_origin);
        dst->origin = found >= 0 ? (uint8_t)found : 0xff;
      }
    } else {
      dst->origin =
        (uint8_t)(src->home_tribe_index < 0 || src->home_tribe_index > 255 ? 0xff
                                                                    : (src->home_tribe_index & 0xff));
    }
    dst->ai_plan =
      src->col1_ai_plan != 0 ? src->col1_ai_plan : COL1_UNIT_UNKNOWN16_HI_DEFAULT;
    /* Full signed DOS facing byte unit+0x314f (-1 none, 8 stay; port_bugs.md #1046). */
    dst->facing = (uint8_t)src->last_dir & 7u;
    dst->facing_pad = (uint8_t)((uint8_t)src->last_dir >> 3);
    memset(dst->cargo_hold, 0, sizeof(dst->cargo_hold));
    if (src->col1_hold_raw_valid) {
      /*
       * Restore the raw DOS +0x0c..+0x15 bytes stashed at apply (units.h).
       * DOS repurposes this region on land units (french-campaign
       * originals 2026-09-03: braves carry a per-settlement counter in
       * hold[2]; the 196/216/236 family lives in hold[5] on land units
       * and ships alike), and keeps stale goods bytes beyond
       * holds_occupied. Live goods below overwrite only the slots the
       * port actually models.
       */
      memcpy(&dst->holds_occupied, src->col1_hold_raw, sizeof(src->col1_hold_raw));
    }
    const ColonizeUnitType* cap_type = units_type(units, src->type_index);
    const bool carries_goods = cap_type && cap_type->cargo > 0;
    {
      /* Pack goods into nibble fields + amounts. Passengers are not goods. */
      int gi = 0;
      for (int h = 0; h < COLONIZE_UNIT_CARGO_MAX && gi < 6; ++h) {
        const int amt = src->hold_goods_amount[h];
        if (amt <= 0 || amt >= 255) {
          continue;
        }
        int t = src->hold_goods_type[h];
        if (t < 0) {
          t = 0;
        }
        if (t > 15) {
          t = 15;
        }
        dst->cargo_hold[gi] = (uint8_t)amt;
        col1_unit_set_cargo_item(dst, gi, t);
        gi++;
      }
      /* Empty-hold sentinel: DOS starters carry 255 on Euro units only —
       * original braves store 0 (or their live counter) in hold[2]. */
      if (gi == 0 && !src->col1_hold_raw_valid && src->nation_id < 4) {
        dst->cargo_hold[2] = 255; /* COL1 empty-hold sentinel seen in starters */
      }
      /*
       * Goods only — passengers live in transport_chain (not hold slots).
       * port_bugs.md #844: when the port modelled no goods (gi == 0) and a raw
       * +0xc..+0x15 block was stashed at apply, leave the just-restored
       * raw holds_occupied byte alone instead of stamping 0 over it —
       * DOS repurposes +0xc on native units (hold[2] per-settlement
       * counter neighbours it) and the port has no model for that byte.
       */
      if (gi > 0 || !src->col1_hold_raw_valid) {
        dst->holds_occupied = (uint8_t)gi;
      }
      /*
       * campaign4 trade-route regression: a carrier that emptied since
       * apply kept the stale holds_occupied the raw restore re-emitted, so
       * the next load handed it phantom goods. The count is the runtime's;
       * the slot bytes past it stay as restored — DOS's own remover
       * (FUN_15eb_317c) shifts the slots down and decrements +0x3150
       * without clearing anything, so stale amounts past the count are
       * DOS's normal state (seed-100 idle campaign: an empty Merchantman
       * keeps the starter 255 in hold[2]). Every reader gates on the count.
       */
      if (carries_goods && src->col1_hold_raw_valid) {
        dst->holds_occupied = (uint8_t)gi;
      }
    }
    /* DOS pioneer tools = cargo_hold[5] (FUN_479b_0158). Keep actual count.
     * A stashed hold[5] > 100 is the repurposed DOS byte, never tools —
     * leave the restored raw value alone. Transports (wagons) never carry
     * tools; their raw hold[5] also stays. */
    /* port_bugs.md #787: the cargo-carrier test here must be the @UNIT cargo
     * column, not units_is_transport — that predicate also demands the unit
     * be on the map, so an off-map (aboard / in-Europe) Wagon Train fell
     * into the pioneer-tools arm and could zero its raw hold[5]. */
    if (!units_is_sea(units, src->id) && !carries_goods) {
      const uint8_t raw5 = src->col1_hold_raw_valid ? src->col1_hold_raw[9] : 0u;
      if (units_type_kind(cap_type) == UNITS_KIND_PIONEER) {
        dst->cargo_hold[5] = (uint8_t)src->tools; /* the whole byte, wrapped or not */
      } else if (raw5 <= 100u && src->tools > 0) {
        dst->cargo_hold[5] = (uint8_t)(src->tools <= 100 ? src->tools : 100);
      }
    } else if (src->tools > 0 && src->aboard_ship_id >= 0 && dst->cargo_hold[5] == 0) {
      dst->cargo_hold[5] = (uint8_t)(src->tools <= 100 ? src->tools : 100);
    }
    /*
     * Wagon village-errand latch back into DOS +0x3158 = record +0x14 =
     * cargo_hold[4] (see the apply side and ai_euro.h for the address
     * arithmetic). Type-gated exactly as DOS gates it: only 0x0c. A Wagon
     * Train has 2 holds, so slot 4 is never reached by the goods packing
     * above; the restored raw byte it overwrites is this same latch, which
     * apply seeded verbatim, so an untouched DOS wagon round-trips
     * byte-identically.
     */
    if (dst->type == 0x0c) {
      dst->cargo_hold[4] = (uint8_t)ai_euro_wagon_errand_get(src->id);
    }
    dst->transport_chain.next_unit_idx = -1;
    dst->transport_chain.prev_unit_idx = -1;
    runtime_to_col1[src->id] = written;
    stack_order_by_col1[written] = src->tile_stack_order;
    if (src->id == active_unit_id) {
      active_col1 = written;
    }
    written++;
  }
  ctx->written = written; /* ctx write-back */
  ctx->active_col1 = active_col1;
}

/* Units: passenger, Europe-hull, loose-land and tile-stack transport chains. */
COLONIZE_INTERNAL void col1_bridge_capture_unit_chains(Col1CaptureCtx* ctx) {
  ColonizeUnitPool* units = ctx->units;
  ColonizeCol1Unit* neu = ctx->neu;
  uint64_t* stack_order_by_col1 = ctx->stack_order_by_col1;
  int* runtime_to_col1 = ctx->runtime_to_col1;
  const int written = ctx->written;
  /* Wire passenger → ship chains (pax0→pax1→…→ship). */
  for (int i = 0; i < units_slot_end(units); ++i) {
    const ColonizeUnit* ship = &units->units[i];
    if (!ship->active || ship->cargo_count <= 0) {
      continue;
    }
    const int ship_ci = (ship->id >= 0 && ship->id <= units->next_id) ? runtime_to_col1[ship->id]
                                                                      : -1;
    if (ship_ci < 0) {
      continue;
    }
    int last = -1;
    for (int c = 0; c < ship->cargo_count; ++c) {
      const int pid = ship->cargo_ids[c];
      if (pid < 0 || pid > units->next_id) {
        continue;
      }
      const int pci = runtime_to_col1[pid];
      if (pci < 0) {
        continue;
      }
      if (last >= 0) {
        neu[last].transport_chain.next_unit_idx = (int16_t)pci;
        neu[pci].transport_chain.prev_unit_idx = (int16_t)last;
      } else {
        neu[pci].transport_chain.prev_unit_idx = -1;
      }
      last = pci;
    }
    if (last >= 0) {
      neu[last].transport_chain.next_unit_idx = (int16_t)ship_ci;
      neu[ship_ci].transport_chain.prev_unit_idx = (int16_t)last;
      neu[ship_ci].transport_chain.next_unit_idx = -1;
    }
  }

  /* FUN_1427_02ca / 005c link everything sharing a Europe sentinel tile into
   * one tile chain, each arrival on top (old top +0x315c = new). A hull and
   * the passenger chain ending at it are one segment; a loose land unit is
   * its own. Segments join in arrival order of their top record. 1533->1534
   * has two Spanish hulls at (234,234), with a colonist preceding the first
   * one; fresh 1585 retains an existing 40->4 chain after both hulls move
   * from (246,246) to (242,242), rather than sorting it by record index; a
   * fresh 1545->1546 load links Spanish soldiers 43->46 at (238,238) (DOSBox:
   * 02ca links the new Dragoon 46 onto 43); america2 resync 52/55: a hull
   * and a loose colonist or Dragoon on the dock lane link either way round
   * by arrival. */
  {
    bool* done = calloc((size_t)(written > 0 ? written : 1), sizeof(bool));
    int* seg_top = malloc((size_t)(written > 0 ? written : 1) * sizeof(int));
    if (done && seg_top) {
      for (int i = 0; i < written; ++i) {
        if (done[i] || neu[i].x < 200 || neu[i].y < 200) {
          continue;
        }
        int sn = 0;
        for (int j = i; j < written; ++j) {
          if (neu[j].x != neu[i].x || neu[j].y != neu[i].y ||
              neu[j].nation_id != neu[i].nation_id) {
            continue;
          }
          done[j] = true;
          const bool hull = neu[j].type >= 13 && neu[j].type <= 18;
          const bool loose = !hull && neu[j].transport_chain.prev_unit_idx < 0 &&
                             neu[j].transport_chain.next_unit_idx < 0;
          if (!hull && !loose) {
            continue; /* a passenger: its hull's segment carries it */
          }
          int at = sn;
          while (at > 0 && stack_order_by_col1[seg_top[at - 1]] > stack_order_by_col1[j]) {
            seg_top[at] = seg_top[at - 1];
            --at;
          }
          seg_top[at] = j;
          ++sn;
        }
        for (int k = 0; k + 1 < sn; ++k) {
          int root = seg_top[k + 1];
          for (int guard = 0; guard < written && neu[root].transport_chain.prev_unit_idx >= 0;
               ++guard) {
            root = neu[root].transport_chain.prev_unit_idx;
          }
          neu[seg_top[k]].transport_chain.next_unit_idx = (int16_t)root;
          neu[root].transport_chain.prev_unit_idx = (int16_t)seg_top[k];
        }
      }
    }
    free(done);
    free(seg_top);
  }

  /*
   * port_bugs.md interop: DOS tile stacks ARE this chain. FUN_1427_02ca appends
   * arrivals to +0x315c/+0x315e; FUN_1427_0002 follows +0x315c to the tail,
   * which FUN_281f_07e0 returns as the tile head. Keep runtime arrival
   * order when exporting so save/load preserves the head in mixed stacks.
   * Europe-sentinel records (x >= 200) keep their dedicated lane chains.
   */
  {
    bool* chained = calloc((size_t)(written > 0 ? written : 1), sizeof(bool));
    if (chained) {
      for (int i = 0; i < written; ++i) {
        if (chained[i] || neu[i].x >= 200 || neu[i].y >= 200) {
          continue;
        }
        int group[COLONIZE_UNITS_MAX];
        int gn = 0;
        for (int j = i; j < written; ++j) {
          if (chained[j] || neu[j].x != neu[i].x || neu[j].y != neu[i].y) {
            continue;
          }
          if (gn >= COLONIZE_UNITS_MAX) {
            break;
          }
          /* Stable insertion sort; zero-order hand-built records retain
           * their record order, while live arrivals follow the DOS tail. */
          int at = gn;
          while (at > 0 && stack_order_by_col1[group[at - 1]] > stack_order_by_col1[j]) {
            group[at] = group[at - 1];
            --at;
          }
          group[at] = j;
          ++gn;
        }
        for (int g = 0; g < gn; ++g) {
          chained[group[g]] = true;
          neu[group[g]].transport_chain.prev_unit_idx =
            (int16_t)(g > 0 ? group[g - 1] : -1);
          neu[group[g]].transport_chain.next_unit_idx =
            (int16_t)(g + 1 < gn ? group[g + 1] : -1);
        }
      }
      free(chained);
    }
  }
}

/* Units: Europe dock rows, keyed in dock order; rows with no mirror unit. */
COLONIZE_INTERNAL void col1_bridge_capture_dock_rows(Col1CaptureCtx* ctx) {
  ColonizeUnitPool* units = ctx->units;
  EuropeScreen* europe = ctx->europe;
  const int human_nation = ctx->human_nation;
  const int capacity = ctx->capacity;
  ColonizeCol1Unit* neu = ctx->neu;
  int written = ctx->written;
  /*
   * DOS has no dock array: the dock is the tile chain on the nation's lane
   * 236+n, and the painter FUN_38fd_15aa starts at FUN_281f_07e0's answer
   * (FUN_1427_005c: the first record on the tile, then FUN_1427_0002 to the
   * +0x315c end) and walks +0x315e back, so slot 0 is the chain's newest
   * record. Every dock row's record therefore gets a stack key from its row,
   * dock[0] highest: the chain pass links them so DOS draws them in the
   * port's dock order, whatever order the pool holds the mirrors in (an
   * in-session immigrant or Brewster pick sits at the pool's end, "Move to
   * front" only moves the row). port_bugs.md #1158.
   *
   * The row's mirror (europe_dock_mirror_unit_of) supplies the record the
   * pool walk above already wrote; a row with none (Recruit, Train, Purchase,
   * the harbor 0718 spawn, disembarked passengers, the King's mercenaries, a
   * unit ai_diplo sends home) is written out here from the row itself, and
   * import re-creates both halves. Smell audit 2026-09-10 F2.
   *
   * The orders byte is the row's board flag: the @ARMOPTIONS rows write
   * +0x314c = 0 ("Don't get on next ship", 38fd:3ade, ndisasm 0x3402E) or 1
   * ("Board next ship", 38fd:3aea, 0x3403A), and FUN_1427_10be boards a unit
   * of the dock lane only when orders == 1 (raw 8658-8664).
   */
  if (europe && human_nation >= 0 && human_nation < 4 && europe->dock_count > 0) {
    const uint8_t n = (uint8_t)human_nation;
    const int rows =
      europe->dock_count < EUROPE_DOCK_MAX ? europe->dock_count : EUROPE_DOCK_MAX;
    for (int r = 0; r < rows; ++r) {
      const EuropeDockImmigrant* row = &europe->dock[r];
      if (!row->present) {
        continue;
      }
      const uint8_t orders = row->sentry ? UNITS_ORDER_SENTRY : UNITS_ORDER_NONE;
      const uint64_t key = UINT64_MAX - (uint64_t)r;
      const int mid = europe_dock_mirror_unit_of(europe, units, human_nation, r);
      const int rec = mid > 0 && mid <= units->next_id ? ctx->runtime_to_col1[mid] : -1;
      if (rec >= 0) {
        neu[rec].orders = orders;
        ctx->stack_order_by_col1[rec] = key;
        continue;
      }
      if (written >= capacity) {
        continue;
      }
      /* Display type, not dos_type: a purchased Artillery row is name-flagged
       * and carries no dos_type of its own, so it went out as a Colonist. */
      int ti = europe_dock_display_type_index(units, row);
      if (ti < 0) {
        ti = units_kind_type_index(units, UNITS_KIND_COLONIST);
      }
      if (ti < 0) {
        continue;
      }
      ColonizeCol1Unit* dst = &neu[written];
      memset(dst, 0, sizeof(*dst));
      /* Same lane and byte shape the French originals carry on their dock
       * colonists (COLONY02 units 121-156 at 237,237: orders 1, origin
       * 0xff, ai_plan 0x58, goto 0, spent 0). */
      dst->x = (uint8_t)(EUROPE_PARK_XY + n);
      dst->y = dst->x;
      dst->type = (uint8_t)ti;
      dst->nation_id = n;
      dst->vis_mask = 0; /* Europe sentinel units carry vis 0 in DOS saves */
      dst->ai_plan = COL1_UNIT_UNKNOWN16_HI_DEFAULT;
      dst->origin = 0xff; /* 06b4 in Europe: no colony tile (271/271 DOS dock units) */
      dst->orders = orders;
      dst->profession = (uint8_t)(row->profession < 0 ? UNITS_JOB_NONE : row->profession);
      dst->ship_damaged = row->damaged ? 1u : 0u; /* the relinked gun's +0x3148 bit7 */
      dst->transport_chain.prev_unit_idx = -1;
      dst->transport_chain.next_unit_idx = -1;
      /* The 0718 harbor spawn writes the Tools byte (+0x15): a trained Hardy
       * Pioneer reaches the dock with its 100, a disembarked one with what it
       * had left (DOS COLONY04's dock Pioneer keeps 20). The reload mirror
       * gets the same kit. */
      {
        ColonizeUnit kit;
        memset(&kit, 0, sizeof(kit));
        europe_apply_dock_row_kit(&kit, row);
        /* +0x3159 survives Sell Tools and the other dock rows (ndisasm
         * 0x340F0-0x3410B, port_bugs.md #1706): the row's byte wins, the kit
         * fills a fresh arrival. */
        dst->cargo_hold[5] = (uint8_t)(row->tools > 0 ? row->tools : kit.tools);
      }
      ctx->stack_order_by_col1[written] = key;
      written++;
    }
  }
  ctx->written = written; /* ctx write-back */
}

/*
 * port_bugs.md #1572: a hull still on the lane it was read from is the same DOS record,
 * which nothing but the Europe screen and the lane hops (FUN_48d3_03d0) rewrites, so its
 * bytes the lists do not model come back from the save it was read from: the +0x3148
 * scratch bits (FUN_521d_0a60), the +0x314b plan, +0x314c orders and the +0x315b byte
 * (off a trade route), the +0x314f facing, the holds past +0x3150's count, and the +0x315a
 * counter when it imports to the same voyage (col1_bridge_apply_europe_lanes: 0 and 1
 * both land on the next pass; in port and on 240+n it is not read).
 */
static void col1_bridge_merge_lane_raw(
  ColonizeCol1Unit* dst,
  const ColonizeCol1Unit* raw,
  bool on_route,
  bool in_port,
  uint8_t n
) {
  if (raw->x != dst->x || raw->y != dst->y || raw->type != dst->type ||
      raw->nation_id != dst->nation_id) {
    return;
  }
  dst->unknown15_bit0 = raw->unknown15_bit0;
  dst->roam_reeval_pending = raw->roam_reeval_pending;
  dst->stack_has_founders_or_military = raw->stack_has_founders_or_military;
  dst->stack_has_military = raw->stack_has_military;
  dst->wander_dest_chosen = raw->wander_dest_chosen;
  dst->garrison_request_pending = raw->garrison_request_pending;
  dst->ai_plan = raw->ai_plan;
  dst->facing = raw->facing;
  dst->facing_pad = raw->facing_pad;
  if (!on_route && raw->orders != UNITS_ORDER_TRADE_ROUTE) {
    dst->orders = raw->orders;
    dst->profession = raw->profession;
  }
  for (int h = dst->holds_occupied; h < 6; ++h) {
    col1_unit_set_cargo_item(dst, h, col1_unit_cargo_item(raw, h));
    dst->cargo_hold[h] = raw->cargo_hold[h];
  }
  const bool damaged = dst->ship_damaged || raw->ship_damaged;
  const int rc = raw->col1_counter16 > 0 ? raw->col1_counter16 : 1;
  const int dc = dst->col1_counter16 > 0 ? dst->col1_counter16 : 1;
  if (!damaged && (in_port || dst->x == (uint8_t)(240 + n) || rc == dc)) {
    dst->col1_counter16 = raw->col1_counter16;
  }
}

static uint64_t* col1_bridge_lane_order_keys(int capacity) {
  uint64_t* key = capacity > 0 ? malloc((size_t)capacity * sizeof(uint64_t)) : NULL;
  for (int r = 0; key && r < capacity; ++r) {
    key[r] = (uint64_t)(r + 1) << 24;
  }
  return key;
}

typedef struct Col1OrderKey {
  uint64_t key;
  int old;
} Col1OrderKey;

static int col1_order_key_cmp(const void* a, const void* b) {
  const uint64_t ka = ((const Col1OrderKey*)a)->key;
  const uint64_t kb = ((const Col1OrderKey*)b)->key;
  return ka < kb ? -1 : ka > kb ? 1 : 0;
}

/*
 * Put each hull read from a save (and the passengers written with it) back right
 * after the pool unit its record followed (col1_bridge_apply_ship_provenance), as DOS
 * never moves a record; everything else keeps its order. Remaps every record index the
 * export holds so far: the chains written by the lane pass, the stack keys and runtime
 * map the chain pass reads, the active unit.
 */
static void col1_bridge_capture_apply_order(Col1CaptureCtx* ctx, const uint64_t* key, int n) {
  bool sorted = true;
  for (int r = 1; r < n && sorted; ++r) {
    sorted = key[r - 1] < key[r];
  }
  if (sorted || n <= 1) {
    return;
  }
  Col1OrderKey* ord = malloc((size_t)n * sizeof(*ord));
  int* new_of_old = malloc((size_t)n * sizeof(int));
  ColonizeCol1Unit* neu = malloc((size_t)n * sizeof(*neu));
  uint64_t* so = malloc((size_t)n * sizeof(*so));
  if (ord && new_of_old && neu && so) {
    for (int r = 0; r < n; ++r) {
      ord[r].key = key[r];
      ord[r].old = r;
    }
    qsort(ord, (size_t)n, sizeof(*ord), col1_order_key_cmp);
    for (int r = 0; r < n; ++r) {
      new_of_old[ord[r].old] = r;
    }
    for (int r = 0; r < n; ++r) {
      ColonizeCol1Unit u = ctx->neu[ord[r].old];
      if (u.transport_chain.prev_unit_idx >= 0 && u.transport_chain.prev_unit_idx < n) {
        u.transport_chain.prev_unit_idx = (int16_t)new_of_old[u.transport_chain.prev_unit_idx];
      }
      if (u.transport_chain.next_unit_idx >= 0 && u.transport_chain.next_unit_idx < n) {
        u.transport_chain.next_unit_idx = (int16_t)new_of_old[u.transport_chain.next_unit_idx];
      }
      neu[r] = u;
      so[r] = ctx->stack_order_by_col1[ord[r].old];
    }
    memcpy(ctx->neu, neu, (size_t)n * sizeof(*neu));
    memcpy(ctx->stack_order_by_col1, so, (size_t)n * sizeof(*so));
    for (int i = 0; i <= ctx->units->next_id; ++i) {
      const int r = ctx->runtime_to_col1[i];
      if (r >= 0 && r < n) {
        ctx->runtime_to_col1[i] = new_of_old[r];
      }
    }
    if (ctx->active_col1 >= 0 && ctx->active_col1 < n) {
      ctx->active_col1 = new_of_old[ctx->active_col1];
    }
  }
  free(ord);
  free(new_of_old);
  free(neu);
  free(so);
}

/* Units: human Europe-screen ships (harbor/Bound/Expected lanes) + passengers. */
COLONIZE_INTERNAL void col1_bridge_capture_europe_lanes(Col1CaptureCtx* ctx) {
  ColonizeCol1Save* save = ctx->save;
  ColonizeUnitPool* units = ctx->units;
  const EuropeScreen* europe = ctx->europe;
  const int human_nation = ctx->human_nation;
  const int capacity = ctx->capacity;
  ColonizeCol1Unit* neu = ctx->neu;
  int written = ctx->written;
  /*
   * Human Europe-screen ships. DOS keeps them as unit records at the
   * nation's Europe sentinel diagonal (FUN_48d3_007a / 0346 / 03d0):
   *   236+n  in port (harbor) — FUN_48d3_03d0 never walks this lane, and it
   *          is where genuine COLONY02 dock colonists sit (237,237)
   *   232+n  sailing to the New World (Bound), goto = landfall; 228+n, the
   *          last westbound lane (232+n -> 228+n -> 224+n -> placed by 048e),
   *          for a Bound hull that lands on the next tick, and where
   *          FUN_75c2_235c puts the new-game fleet with counter 0
   *   244+n  sailing to Europe (Expected), goto = the exit tile; 240+n for
   *          an Expected hull that docks on the next tick
   * with `col1_counter16` (+0x16) = voyage turns left and passengers chained
   * pax0→pax1→…→ship, sharing x/y/goto/turns. Harbor passengers were
   * already disembarked to the docks on arrival (their (236,236) mirror
   * units are in the pool), so only Expected/Bound carry cargo here.
   */
  if (europe && human_nation >= 0 && human_nation < 4) {
    const uint8_t n = (uint8_t)human_nation;
    uint64_t* order_key = NULL; /* #1572 record order, col1_bridge_capture_apply_order */
    const struct {
      const EuropeHarborShip* list;
      int count;
      uint8_t xy;
    } lanes[3] = {
      {europe->harbor, europe->harbor_ships, (uint8_t)(EUROPE_PARK_XY + n)},
      {europe->bound, europe->bound_ships, (uint8_t)(228 + n)},
      {europe->expected, europe->expected_ships, (uint8_t)(244 + n)},
    };
    for (int li = 0; li < 3; ++li) {
      for (int si = 0; si < lanes[li].count; ++si) {
        const EuropeHarborShip* ship = &lanes[li].list[si];
        const int ship_ti = europe_ship_type_index(units, ship);
        if (ship_ti < 0 || written + 1 + ship->cargo_count > capacity) {
          continue;
        }
        const bool in_port = lanes[li].xy == (uint8_t)(EUROPE_PARK_XY + n);
        /* DOS keeps +0x314d/+0x314e on a docked hull: arrival (FUN_48d3_06ba)
         * never clears them, the purchase (FUN_38fd_4b50 raw 64895-64896)
         * stamps the nation tile there, and FUN_48d3_0346 sails from them
         * (original_saves/colony-prod-tests/COLONY01-dutch2-t1.SAV: docked
         * Dutch hull goto (50,15) while nation +0x32 = 52). */
        const uint8_t gx = (uint8_t)(ship->exit_x > 0 ? ship->exit_x : 0);
        const uint8_t gy = (uint8_t)(ship->exit_y > 0 ? ship->exit_y : 0);
        const int tl = ship->turns_left < 0 ? 0 : ship->turns_left;
        uint8_t turns = (uint8_t)(in_port ? 0 : tl);
        uint8_t lane_xy = lanes[li].xy;
        const int ticks = ship->departed_this_turn ? tl + 1 : (tl > 1 ? tl : 1);
        const uint8_t far_ctr = (uint8_t)(ticks - 1 > 255 ? 255 : ticks - 1);
        if (li == 2) {
          /*
           * Inverse of the import: the tick on which europe_tick_voyages
           * docks the ship (one later after a fresh departure), written as
           * the DOS lane that docks on that FUN_48d3_06ba pass: 240+n counter
           * 0 for the next pass (raw 77979), else 244+n counter ticks-1
           * (FUN_48d3_03d0 hops it to 240+n on pass max(c,1), raw 77980).
           */
          lane_xy = (uint8_t)(ticks <= 1 ? 240 + n : 244 + n);
          turns = (uint8_t)(ticks <= 1 ? 0 : far_ctr);
        } else if (li == 1 && (tl > 0 || ship->departed_this_turn || (gx == 0 && gy == 0))) {
          /*
           * Bound the same way: 232+n (where FUN_48d3_0346 drops a departing
           * hull) counter ticks-1 lands on pass max(c,1)+1 (FUN_48d3_03d0
           * hop at raw 77966, then 77965); one tick is 228+n counter 1,
           * which 03d0 decrements and hops on the next pass. turns_left 0
           * on a ship still at sea keeps 228+n counter 0, unless it has no
           * exit tile: 228+n counter 0 with goto (0,0) is the legacy harbor
           * shape the import files as docked, so it gets counter 1 (03d0
           * raw 77772-77777 lands it on the same pass).
           */
          lane_xy = (uint8_t)(ticks <= 1 ? 228 + n : 232 + n);
          turns = (uint8_t)(ticks <= 1 ? 1 : far_ctr);
        }
        /*
         * Trade-route cursor across the Atlantic. DOS keeps a route-running
         * ship on its route while it is in a Europe lane: FUN_48d3_015e
         * (heading out to the sea lane) and FUN_48d3_007a (landfall) both
         * rewrite the orders byte only `if (unit+0x08 != 2)`, so orders 2
         * survives the crossing, and with it the route cursor DOS packs in
         * the profession byte (+0x17 / DS:0x315b — FUN_1427_0f64 low nibble
         * = trade_route[] slot, FUN_1427_0f8e high nibble = stop) that
         * FUN_479b_0bd0 reads to service the Europe stop (dest 999). The
         * map-unit export does the same packing; without it here, saving
         * while the ship was mid-Atlantic (or docked in the harbor) dropped
         * the automation on reload.
         */
        const int route_slot = ship->trade_route_plus1 - 1;
        /* Same rule as the map encoder and both decoders — a lane ship is a
         * ship, so the route has to be a sea route. */
        const bool on_route =
          col1_bridge_trade_cursor_valid(save, route_slot, /*unit_is_sea=*/true);
        const int route_stop =
          col1_bridge_trade_cursor_stop(save, route_slot, ship->trade_stop);
        const int group0 = written;
        int last = -1;
        for (int c = 0; c < ship->cargo_count && c < EUROPE_SHIP_CARGO_MAX; ++c) {
          int pti = ship->cargo_types[c];
          if (pti == -2) {
            pti = units_kind_type_index(units, UNITS_KIND_ARTILLERY);
          }
          if (pti < 0) {
            continue;
          }
          ColonizeCol1Unit* px = &neu[written];
          memset(px, 0, sizeof(*px));
          px->x = lane_xy;
          px->y = lane_xy;
          px->type = (uint8_t)pti;
          px->nation_id = n;
          px->vis_mask = 0; /* Europe sentinel units carry vis 0 in DOS saves */
          px->ai_plan = COL1_UNIT_UNKNOWN16_HI_DEFAULT;
          px->origin = 0xff;
          px->orders = UNITS_ORDER_SENTRY; /* sentry aboard */
          px->goto_x = gx;
          px->goto_y = gy;
          px->col1_counter16 = turns;
          {
            const ColonizeUnitType* put = units_type(units, pti);
            const bool treasure = put && units_type_kind(put) == UNITS_KIND_TREASURE;
            const int prof = ship->cargo_professions[c];
            if (treasure) {
              const int gold = ship->cargo_treasure_gold[c];
              px->profession = (uint8_t)(gold > 0 ? (gold / 100 > 255 ? 255 : gold / 100) : 0);
            } else {
              /* port_bugs.md #902: DOS +0x315b holds 0x1c (UNITS_JOB_NONE) for
               * a body with no skill, not @JOB 0 (Expert Farmer).
               * cargo_professions[] defaults to -1 whenever a ship is
               * pushed without a profession array; siblings at :2722 and
               * :3040 already use UNITS_JOB_NONE. */
              px->profession = (uint8_t)(prof < 0 ? UNITS_JOB_NONE : prof);
            }
            if (ship->cargo_tools[c] > 0) {
              px->cargo_hold[5] = (uint8_t)ship->cargo_tools[c];
            }
            px->ship_damaged = ship->cargo_damaged[c] ? 1u : 0u;
          }
          px->transport_chain.prev_unit_idx = (int16_t)last;
          px->transport_chain.next_unit_idx = -1;
          if (last >= 0) {
            neu[last].transport_chain.next_unit_idx = (int16_t)written;
          }
          last = written;
          written++;
        }
        ColonizeCol1Unit* dst = &neu[written];
        memset(dst, 0, sizeof(*dst));
        dst->x = lane_xy;
        dst->y = lane_xy;
        dst->type = (uint8_t)ship_ti;
        dst->nation_id = n;
        dst->vis_mask = 0; /* Europe sentinel units carry vis 0 in DOS saves */
        dst->ai_plan = COL1_UNIT_UNKNOWN16_HI_DEFAULT;
        /* +0x314a crosses with the hull (11 of 16 human lane ships in
         * original_saves carry a colony index); id -> DOS index like 3338. */
        dst->origin = 0xff;
        if (ship->origin_plus1 > 0 && ctx->colonies) {
          const int found = colonies_dos_index(ctx->colonies, ship->origin_plus1 - 1);
          dst->origin = found >= 0 ? (uint8_t)found : 0xff;
        }
        dst->orders = on_route ? (uint8_t)UNITS_ORDER_TRADE_ROUTE : 0;
        if (on_route) {
          dst->profession = col1_bridge_trade_cursor_pack(route_slot, route_stop);
        }
        dst->goto_x = gx;
        dst->goto_y = gy;
        dst->col1_counter16 = turns;
        dst->bound_in_transit = ship->royal_gift ? 1u : 0u; /* +0x3148 0x40 */
        if (in_port && ship->damaged) {
          /* DOS 0352 leaves a hull under repair at 236+n with bit7 and its
           * +0x315a repair count (trace 2026-11-03, port_bugs.md #1381c). */
          dst->ship_damaged = 1;
          dst->col1_counter16 = (uint8_t)(ship->repair_counter < 0 ? 0
                                          : ship->repair_counter > 255 ? 255
                                                                       : ship->repair_counter);
        }
        {
          int gi = 0;
          for (int h = 0; h < EUROPE_SHIP_CARGO_MAX && gi < 6; ++h) {
            const int amt = ship->hold_goods_amount[h];
            int t = ship->hold_goods_type[h];
            if (amt <= 0) {
              continue;
            }
            if (t < 0) {
              t = 0;
            }
            if (t > 15) {
              t = 15;
            }
            dst->cargo_hold[gi] = (uint8_t)(amt > 255 ? 255 : amt);
            col1_unit_set_cargo_item(dst, gi, t);
            gi++;
          }
          dst->holds_occupied = (uint8_t)gi;
        }
        dst->transport_chain.prev_unit_idx = (int16_t)last;
        dst->transport_chain.next_unit_idx = -1;
        if (last >= 0) {
          neu[last].transport_chain.next_unit_idx = (int16_t)written;
        }
        /* In port the hull joins the dock lane's chain (the chain pass runs
         * next): below every dock row, harbor[0] topmost, which is the order
         * FUN_38fd_0666 counts the harbor's ships in. Transit hulls keep 0. */
        if (in_port) {
          ctx->stack_order_by_col1[written] = UINT64_MAX - (uint64_t)EUROPE_DOCK_MAX - (uint64_t)si;
        }
        if (ship->col1_src_plus1 > 0) {
          col1_bridge_merge_lane_raw(dst, &ship->col1_raw, on_route, in_port, n);
          if (!order_key) {
            order_key = col1_bridge_lane_order_keys(capacity);
          }
          const int a = ship->col1_anchor_id < 0 ? -1
                        : ship->col1_anchor_id <= units->next_id
                          ? ctx->runtime_to_col1[ship->col1_anchor_id]
                          : -1;
          for (int r = group0; order_key && r <= written && (a >= 0 || ship->col1_anchor_id < 0);
               ++r) {
            order_key[r] = ((uint64_t)(a + 1) << 24) + ((uint64_t)ship->col1_src_plus1 << 4) +
                           (uint64_t)(r - group0);
          }
        }
        written++;
      }
    }
    if (order_key) {
      col1_bridge_capture_apply_order(ctx, order_key, written);
      free(order_key);
    }
    /* FUN_48d3_007a stamps the sail-to-Europe exit as the return landfall. */
    if (europe->last_exit_valid) {
      save->nation[n].return_from_europe_x = (uint8_t)europe->last_exit_x;
      save->nation[n].return_from_europe_y = (uint8_t)europe->last_exit_y;
    }
  }
  ctx->written = written; /* ctx write-back */
}

/* Units: install the record array; active unit / map_mode / no_unit_selected. */
COLONIZE_INTERNAL void col1_bridge_capture_units_commit(Col1CaptureCtx* ctx) {
  ColonizeCol1Save* save = ctx->save;
  const bool view_pieces_mode = ctx->view_pieces_mode;
  ColonizeCol1Unit* neu = ctx->neu;
  uint64_t* stack_order_by_col1 = ctx->stack_order_by_col1;
  int* runtime_to_col1 = ctx->runtime_to_col1;
  const int written = ctx->written;
  const int active_col1 = ctx->active_col1;
  free(save->unit);
  save->unit = neu;
  save->head.unit_count = (uint16_t)written;
  /*
   * DS:0x5392 active unit, and the two idle-state words DOS keeps near it.
   * FUN_2b5a (viceroy_unpacked.c 42308-42317, and its twin at 45449-45458):
   *   if (0x5392 < 0) { 0x53c6 = 1; if (0x97b0 && !(0x5383 & 8)) 0x53c4 = 0; }
   *   else            { 0x5390 = 0; 0x53c6 = 0; }
   * — picking a live unit forces Move Pieces and clears no_unit_selected.
   *
   * map_mode is NOT a function of the selection, though: the View Pieces
   * command (raw 42112) is a bare `0x5390 = 1` that leaves 0x5392 alone, so
   * "View Pieces with a unit still active" is a real DOS state. Deriving it
   * from `has_active_unit` (the smell #78 stamp) therefore threw the mode
   * away on every save and broke the round-trip of the DOS fixtures that
   * carry it. It is now the live UI word — game_loop's `view_pieces_mode`,
   * which game_apply_col1_save seeds straight from head.map_mode.
   *
   * Fixture tally, all 60 size-valid saves under original_saves/ (head is a
   * packed image: map_mode @32, active_unit @34, turn_loop_running @82,
   * map_modal_active @84, no_unit_selected @86):
   *   - 50 saves with a real active unit: no_unit_selected 0 in every one,
   *     map_mode 0 in 48 and map_mode **1** in two — original_saves/COLONY01
   *     (mode 1, active 0x0000) and french-campaign/COLONY09 (mode 1, active
   *     0x0050), the pair that pins the paragraph above.
   *   - 7 saves with active_unit 0xffff (dutch COLONY01/08/09/10, french
   *     COLONY01/03/08): map_mode 1 in all 7; no_unit_selected 1 in three
   *     (dutch01, french01, french03) and 0 in four (dutch08/09/10,
   *     french08).
   * The nus split is DOS's pump phase, not a rule: 42309 raises it on the
   * idle pass and FUN_2b5a_3752 (raw 46159) then drops map_modal_active,
   * after which the input loop's `if (0x829 == '\0') 0x53c6 = 0` (raw 6346)
   * clears it — so (nus 1, modal 1) and (nus 0, modal 0) are the same state
   * one pass apart. The pair (nus 1, modal 0) appears in no DOS save, and
   * neither does (nus 0, modal 1) with active_unit 0xffff. Since this
   * capture must stamp map_modal_active = 1 for DOS interop (see the
   * turn_loop_running block above), (nus 1, modal 1) is the only coherent
   * idle state left, and that is what is kept — the "disagrees with the
   * other saves" lead is a mis-framing: those saves also carry modal 0.
   */
  /* 'ESCT': Escort pairs by final record index (port-only, DOS reads order 0). */
  {
    const ColonizeUnitPool* units = ctx->units;
    uint8_t* esc = malloc(4u + 4u * (size_t)(written > 0 ? written : 1));
    int n = 0;
    for (int i = 0; esc && i < units_slot_end(units); ++i) {
      const ColonizeUnit* u = &units->units[i];
      if (!u->active || u->orders != UNITS_ORDER_FOLLOW || u->id < 0 || u->id > units->next_id ||
          u->follow_unit_id < 0 || u->follow_unit_id > units->next_id) {
        continue;
      }
      const int er = runtime_to_col1[u->id];
      const int lr = runtime_to_col1[u->follow_unit_id];
      if (er < 0 || lr < 0 || n >= written) {
        continue;
      }
      uint8_t* p = esc + 4 + 4 * n++;
      p[0] = (uint8_t)(er & 0xff);
      p[1] = (uint8_t)(er >> 8);
      p[2] = (uint8_t)(lr & 0xff);
      p[3] = (uint8_t)(lr >> 8);
    }
    if (esc) {
      esc[0] = 1;
      esc[1] = 0;
      esc[2] = (uint8_t)(n & 0xff);
      esc[3] = (uint8_t)(n >> 8);
    }
    (void)col1_save_ext_put(save, COLONIZE_COL1_EXT_TAG_ESCORT, n > 0 ? esc : NULL, n > 0 ? 4u + 4u * (size_t)n : 0u);
    free(esc);
  }
  const bool has_active_unit = active_col1 >= 0;
  save->head.active_unit = has_active_unit ? (uint16_t)active_col1 : 0xffffu;
  save->head.map_mode = view_pieces_mode ? 1u : 0u;
  save->head.no_unit_selected = has_active_unit ? 0u : 1u;
  free(stack_order_by_col1);
  free(runtime_to_col1);
  ctx->neu = NULL; /* ctx write-back: owned by save->unit / freed */
  ctx->stack_order_by_col1 = NULL;
  ctx->runtime_to_col1 = NULL;
}

/* Occupancy/density masks, blank census, new-world discovery. */
COLONIZE_INTERNAL void col1_bridge_capture_occupancy(Col1CaptureCtx* ctx) {
  ColonizeCol1Save* save = ctx->save;
  const ColonizeWorldMap* map = ctx->map;
  ColonizeUnitPool* units = ctx->units;
  const ColonizeColonyPool* colonies = ctx->colonies;
  /*
   * DOS UNITFLAG/COLONYFLAG: mask has_unit/has_city must match pools. Rebuild
   * from live units/colonies + tribe villages (not stale layer2 spawn bits).
   */
  col1_bridge_sync_map_occupancy(save, (ColonizeWorldMap*)map, units, colonies, save);
  /* Density: suppress / purchased / pacific (FUN_684c_08c0 / FUN_137f_015e). */
  col1_bridge_sync_map_density(save, map);

  /* Blank-template census only — never freshen mid-campaign lag. */
  if (col1_stuff_census_window_is_blank(&save->stuff)) {
    const ColonizeWorld cw = world_make(
      (ColonizeUnitPool*)units, (ColonizeColonyPool*)colonies, (ColonizeWorldMap*)map, save,
      save != NULL, NULL, ctx->europe
    );
    col1_stuff_census_fill_blank_w(&cw, &save->stuff);
  }
}

/* Port extension chunks: VTIN village intel, BQUE build queues. */
COLONIZE_INTERNAL Col1StageStatus col1_bridge_capture_ext_chunks(Col1CaptureCtx* ctx) {
  ColonizeCol1Save* save = ctx->save;
  const ColonizeColonyPool* colonies = ctx->colonies;
  char* err = ctx->err;
  const size_t err_size = ctx->err_size;
  /*
   * Port-only sidebar knowledge (village trade/skill rows) into the extension
   * block past the last DOS section. DOS never sees it; re-saving in DOS
   * simply drops it, which is why the Load dialog flags such slots with "+".
   */
  {
    size_t intel_size = 0;
    uint8_t* intel = village_trade_intel_serialize(&intel_size);
    const bool put_ok = col1_save_ext_put(save, COLONIZE_COL1_EXT_TAG_VILLAGE_TRADE_INTEL, intel, intel_size);
    free(intel);
    if (!put_ok) {
      COL1_STAGE_FAIL(err, err_size, "oom village intel ext chunk");
    }
  }

  {
    size_t q_size = 0;
    uint8_t* q = colonies_build_queue_serialize(colonies, &q_size);
    const bool put_ok = col1_save_ext_put(save, COLONIZE_COL1_EXT_TAG_BUILD_QUEUE, q, q_size);
    free(q);
    if (!put_ok) {
      COL1_STAGE_FAIL(err, err_size, "oom build queue ext chunk");
    }
  }

  /* RTST: DOS-unsaved cross-turn tables + the LCG, so a port reload plays
   * on like the continuous session (runtime_ext.h). */
  {
    size_t rt_size = 0;
    uint8_t* rt = runtime_ext_serialize(ctx->units, ctx->colonies, &rt_size);
    const bool put_ok = rt && col1_save_ext_put(save, COLONIZE_COL1_EXT_TAG_RUNTIME_STATE, rt, rt_size);
    free(rt);
    if (!put_ok) {
      COL1_STAGE_FAIL(err, err_size, "oom runtime state ext chunk");
    }
  }

  {
    size_t pp_size = 0;
    uint8_t* pp = pioneer_plan_serialize(ctx->map, ctx->units, &pp_size);
    const bool put_ok = col1_save_ext_put(save, COLONIZE_COL1_EXT_TAG_PIONEER_PLAN, pp, pp_size);
    free(pp);
    if (!put_ok) {
      COL1_STAGE_FAIL(err, err_size, "oom pioneer plan ext chunk");
    }
  }

  {
    size_t sa_size = 0;
    uint8_t* sa = explore_auto_serialize(ctx->units, &sa_size);
    const bool put_ok = col1_save_ext_put(save, COLONIZE_COL1_EXT_TAG_EXPLORE_AUTO, sa, sa_size);
    free(sa);
    if (!put_ok) {
      COL1_STAGE_FAIL(err, err_size, "oom scout auto ext chunk");
    }
  }
  return COL1_STAGE_OK;
}

bool col1_bridge_capture_w(
  const ColonizeWorld* w,
  uint16_t year,
  uint16_t autumn,
  uint32_t turn_number,
  int human_nation,
  int cursor_x,
  int cursor_y,
  int view_x,
  int view_y,
  int active_unit_id,
  bool view_pieces_mode,
  char* err,
  size_t err_size
) {
  Col1CaptureCtx ctx = {
    .save = w->col1,
    .map = w->map,
    .units = w->units,
    .colonies = w->colonies,
    .europe = w->europe,
    .err = err,
    .err_size = err_size,
    .year = year,
    .autumn = autumn,
    .turn_number = turn_number,
    .human_nation = human_nation,
    .cursor_x = cursor_x,
    .cursor_y = cursor_y,
    .view_x = view_x,
    .view_y = view_y,
    .active_unit_id = active_unit_id,
    .view_pieces_mode = view_pieces_mode,
  };
  if (col1_bridge_capture_head(&ctx) != COL1_STAGE_OK) {
    return false;
  }
  col1_bridge_capture_map_planes(&ctx);
  col1_bridge_capture_nation_europe(&ctx);
  if (col1_bridge_capture_colonies(&ctx) != COL1_STAGE_OK ||
      col1_bridge_capture_units_alloc(&ctx) != COL1_STAGE_OK) {
    return false;
  }
  col1_bridge_capture_unit_records(&ctx);
  /* Dock rows and the human's Europe ships before the chain pass, which links
   * every lane's records into one DOS tile chain by their stack keys
   * (FUN_1427_005c / FUN_48d3_03d0 only walk the chain they find first). */
  col1_bridge_capture_dock_rows(&ctx);
  col1_bridge_capture_europe_lanes(&ctx);
  col1_bridge_capture_unit_chains(&ctx);
  col1_bridge_capture_units_commit(&ctx);
  col1_bridge_capture_occupancy(&ctx);
  if (col1_bridge_capture_ext_chunks(&ctx) != COL1_STAGE_OK) {
    return false;
  }

  if (err && err_size) {
    err[0] = '\0';
  }
  return true;
}


/* ===================== New-world discovery (col1_bridge_mark_new_world_discovered) ===================== */
void col1_bridge_mark_new_world_discovered(ColonizeCol1Save* save, int human_nation) {
  if (!save || human_nation < 0 || human_nation > 3) {
    return;
  }
  save->head.event.discovery_of_the_new_world = 1;
  save->player[human_nation].named_new_world = 1;
}
