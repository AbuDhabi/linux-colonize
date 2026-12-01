#include <stddef.h>
#include "../common/test_runner.h"
#include "../common/test_catalogs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/ai_euro.h"
#include "core/col1_bridge.h"
#include "core/col1_bridge_internal.h"
#include "core/col1_post_map.h"
#include "core/col1_save.h"
#include "core/assets.h"
#include "core/colony.h"
#include "core/europe.h"
#include "core/europe_internal.h"
#include "core/founding_fathers.h"
#include "core/map.h"
#include "core/dos_buggy.h"
#include "core/mods.h"
#include "core/pioneer_plan.h"
#include "core/runtime_ext.h"
#include "core/savegame.h"
#include "core/units_move.h"
#include "core/village_trade_intel.h"
#include "platform/diagnostics.h"

static void fill_pattern(uint8_t* p, size_t n, uint8_t seed) {
  for (size_t i = 0; i < n; ++i) {
    p[i] = (uint8_t)(seed + (uint8_t)i * 3u + (uint8_t)(i >> 8));
  }
}

/* Read → encode → compare to on-disk bytes (codec only — not OpenCol→DOS playability).
 * FF pool stash is skipped until side table is initialized (sync/accrual). */
static bool assert_byte_identical_roundtrip(const char* path, ColonizeCol1Save* out, char* err, size_t err_size) {
  col1_save_init(out);
  if (!col1_save_read_file(path, out, err, err_size)) {
    fprintf(stderr, "fixture read failed %s: %s\n", path, err);
    return false;
  }
  uint8_t* enc = NULL;
  size_t enc_n = 0;
  if (!col1_save_write_memory(out, &enc, &enc_n, err, err_size)) {
    fprintf(stderr, "fixture encode failed %s: %s\n", path, err);
    col1_save_free(out);
    return false;
  }
  FILE* f = fopen(path, "rb");
  if (!f) {
    fprintf(stderr, "cannot open %s\n", path);
    free(enc);
    col1_save_free(out);
    return false;
  }
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  rewind(f);
  uint8_t* raw = malloc((size_t)sz);
  if (!raw || sz < 0 || fread(raw, 1, (size_t)sz, f) != (size_t)sz) {
    fprintf(stderr, "cannot reread %s\n", path);
    fclose(f);
    free(raw);
    free(enc);
    col1_save_free(out);
    return false;
  }
  fclose(f);
  if ((size_t)sz != enc_n || memcmp(raw, enc, enc_n) != 0) {
    fprintf(stderr, "fixture round-trip mismatch %s (%ld vs %zu)\n", path, sz, enc_n);
    if ((size_t)sz == enc_n) {
      for (size_t i = 0; i < enc_n; ++i) {
        if (raw[i] != enc[i]) {
          fprintf(stderr, "first diff at offset %zu: %02x vs %02x\n", i, raw[i], enc[i]);
          break;
        }
      }
    }
    free(raw);
    free(enc);
    col1_save_free(out);
    return false;
  }
  free(raw);
  free(enc);
  return true;
}

/* Phase 5: report every contiguous codec round-trip diff range, not just the
 * first byte (diagnostic; non-fatal). Used for any fixture still marked
 * byte_identical=false in k_fixtures below; capped at 40 ranges so a fully
 * garbled file doesn't flood stderr. W1.5 (2026-08-24): this used to stop at
 * the first differing byte, which was not enough to triage a real drift by
 * section/field — kept as the tool for any future non-identical fixture. */
static void report_codec_roundtrip_diff(const char* path) {
  char err[256];
  ColonizeCol1Save save;
  col1_save_init(&save);
  if (!col1_save_read_file(path, &save, err, sizeof(err))) {
    fprintf(stderr, "codec diff read fail %s: %s\n", path, err);
    return;
  }
  uint8_t* enc = NULL;
  size_t enc_n = 0;
  if (!col1_save_write_memory(&save, &enc, &enc_n, err, sizeof(err))) {
    fprintf(stderr, "codec diff encode fail %s: %s\n", path, err);
    col1_save_free(&save);
    return;
  }
  FILE* f = fopen(path, "rb");
  if (!f) {
    free(enc);
    col1_save_free(&save);
    return;
  }
  fseek(f, 0, SEEK_END);
  long raw_n = ftell(f);
  rewind(f);
  uint8_t* raw = NULL;
  if (raw_n > 0) {
    raw = malloc((size_t)raw_n);
    if (raw && fread(raw, 1, (size_t)raw_n, f) != (size_t)raw_n) {
      free(raw);
      raw = NULL;
    }
  }
  fclose(f);
  if (!raw || raw_n < 0) {
    free(raw);
    free(enc);
    col1_save_free(&save);
    return;
  }
  if ((size_t)raw_n != enc_n) {
    fprintf(
      stderr,
      "codec diff %s size mismatch raw=%ld enc=%zu\n",
      path,
      raw_n,
      enc_n
    );
  } else {
    size_t i = 0;
    int nranges = 0;
    while (i < enc_n) {
      if (raw[i] == enc[i]) {
        ++i;
        continue;
      }
      const size_t start = i;
      while (i < enc_n && raw[i] != enc[i]) {
        ++i;
      }
      ++nranges;
      if (nranges <= 40) {
        fprintf(
          stderr,
          "codec diff %s range=[%zu,%zu) len=%zu raw[0]=%02x enc[0]=%02x\n",
          path,
          start,
          i,
          i - start,
          raw[start],
          enc[start]
        );
      }
    }
    if (nranges > 40) {
      fprintf(stderr, "codec diff %s ... %d more diff ranges not shown\n", path, nranges - 40);
    }
  }
  free(raw);
  free(enc);
  col1_save_free(&save);
}

/* DOS UNITFLAG/COLONYFLAG structural checks (mask ↔ pools). */
static bool assert_mask_occupancy_consistent(const ColonizeCol1Save* save, const char* label) {
  if (!save || !save->map.mask) {
    fprintf(stderr, "%s: no mask\n", label);
    return false;
  }
  const int w = (int)save->head.map_size_x;
  const int h = (int)save->head.map_size_y;
  if (w <= 0 || h <= 0) {
    fprintf(stderr, "%s: bad map size\n", label);
    return false;
  }

  int* unit_count = calloc((size_t)w * (size_t)h, sizeof(int));
  int* city_count = calloc((size_t)w * (size_t)h, sizeof(int));
  if (!unit_count || !city_count) {
    free(unit_count);
    free(city_count);
    fprintf(stderr, "%s: oom occupancy grids\n", label);
    return false;
  }

  for (uint16_t i = 0; i < save->head.unit_count; ++i) {
    const ColonizeCol1Unit* u = &save->unit[i];
    if (u->x >= 200 || u->y >= 200 || (int)u->x >= w || (int)u->y >= h) {
      continue;
    }
    /* Passengers share ship coords; has_unit is per-tile presence, so count is fine. */
    unit_count[(size_t)u->y * (size_t)w + (size_t)u->x]++;
  }
  for (uint16_t i = 0; i < save->head.colony_count; ++i) {
    const ColonizeCol1Colony* c = &save->colony[i];
    if ((int)c->x >= w || (int)c->y >= h) {
      continue;
    }
    city_count[(size_t)c->y * (size_t)w + (size_t)c->x]++;
  }
  for (uint16_t i = 0; i < save->head.tribe_count; ++i) {
    const ColonizeCol1Tribe* t = &save->tribe[i];
    if ((int)t->x >= w || (int)t->y >= h) {
      continue;
    }
    city_count[(size_t)t->y * (size_t)w + (size_t)t->x]++;
  }

  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const size_t idx = (size_t)y * (size_t)w + (size_t)x;
      const uint8_t m = save->map.mask[idx];
      const int has_unit = (m & MAP_OCCUPANCY_HAS_UNIT) != 0;
      const int has_city = (m & MAP_OCCUPANCY_HAS_CITY) != 0;
      if (has_unit && unit_count[idx] == 0) {
        fprintf(stderr, "%s: stray has_unit at (%d,%d)\n", label, x, y);
        free(unit_count);
        free(city_count);
        return false;
      }
      if (!has_unit && unit_count[idx] > 0) {
        fprintf(stderr, "%s: missing has_unit at (%d,%d)\n", label, x, y);
        free(unit_count);
        free(city_count);
        return false;
      }
      if (has_city && city_count[idx] == 0) {
        fprintf(stderr, "%s: stray has_city at (%d,%d)\n", label, x, y);
        free(unit_count);
        free(city_count);
        return false;
      }
      if (!has_city && city_count[idx] > 0) {
        fprintf(stderr, "%s: missing has_city at (%d,%d)\n", label, x, y);
        free(unit_count);
        free(city_count);
        return false;
      }
    }
  }
  free(unit_count);
  free(city_count);
  return true;
}

/*
 * Cross-check decomp-backed field meanings against a loaded save.
 * colony_counts must match live colonies; census unit totals may lag (stale
 * for withdrawn AI) so we only bound them. Occupancy is checked separately.
 */
static bool assert_mapped_fields_consistent(const ColonizeCol1Save* save, const char* label) {
  if (!save) {
    fprintf(stderr, "%s: null save\n", label);
    return false;
  }
  if (save->head.save_version != COLONIZE_COL1_SAVE_VERSION) {
    fprintf(
      stderr,
      "%s: unexpected save_version %u\n",
      label,
      (unsigned)save->head.save_version
    );
    return false;
  }
  if (save->head.map_size_x != COLONIZE_COL1_MAP_W_STD ||
      save->head.map_size_y != COLONIZE_COL1_MAP_H_STD) {
    fprintf(
      stderr,
      "%s: unexpected map size %ux%u\n",
      label,
      save->head.map_size_x,
      save->head.map_size_y
    );
    return false;
  }
  if (save->head.difficulty > 4) {
    fprintf(stderr, "%s: difficulty %u out of range\n", label, (unsigned)save->head.difficulty);
    return false;
  }
  if (save->head.human_player >= COLONIZE_COL1_NATION_COUNT) {
    fprintf(stderr, "%s: human_player %u\n", label, (unsigned)save->head.human_player);
    return false;
  }
  if (save->head.show_entire_map > 1) {
    fprintf(stderr, "%s: show_entire_map %u\n", label, (unsigned)save->head.show_entire_map);
    return false;
  }

  unsigned colony_by_nation[COLONIZE_COL1_NATION_COUNT];
  memset(colony_by_nation, 0, sizeof(colony_by_nation));
  for (uint16_t i = 0; i < save->head.colony_count; ++i) {
    const ColonizeCol1Colony* c = &save->colony[i];
    if (c->nation_id >= COLONIZE_COL1_NATION_COUNT) {
      fprintf(stderr, "%s: colony[%u] nation %u\n", label, (unsigned)i, (unsigned)c->nation_id);
      return false;
    }
    colony_by_nation[c->nation_id]++;
    if (c->population > COLONIZE_COL1_COLONY_POP_MAX) {
      fprintf(stderr, "%s: colony[%u] pop %u\n", label, (unsigned)i, (unsigned)c->population);
      return false;
    }
    if (c->warehouse_level > 2) {
      fprintf(
        stderr,
        "%s: colony[%u] warehouse_level %u\n",
        label,
        (unsigned)i,
        (unsigned)c->warehouse_level
      );
      return false;
    }
    if (c->capitol_level > 2) {
      fprintf(
        stderr,
        "%s: colony[%u] capitol_level %u\n",
        label,
        (unsigned)i,
        (unsigned)c->capitol_level
      );
      return false;
    }
    if (c->depletion_counter > 50) {
      fprintf(
        stderr,
        "%s: colony[%u] depletion_counter %u\n",
        label,
        (unsigned)i,
        (unsigned)c->depletion_counter
      );
      return false;
    }
    if (c->improve_timer > 0x7f || c->cargo_idle_turns > 0x7f) {
      fprintf(
        stderr,
        "%s: colony[%u] timer improve=%u cargo_idle=%u\n",
        label,
        (unsigned)i,
        (unsigned)c->improve_timer,
        (unsigned)c->cargo_idle_turns
      );
      return false;
    }
    /* Extended tile slots [8..19] are empty (0xff) in observed DOS saves. */
    for (unsigned t = COLONIZE_COL1_COLONY_TILE_RING; t < COLONIZE_COL1_COLONY_TILES; ++t) {
      if ((uint8_t)c->tiles[t] != 0xff) {
        fprintf(
          stderr,
          "%s: colony[%u] tiles[%u]=%d (expected 0xff)\n",
          label,
          (unsigned)i,
          t,
          (int)c->tiles[t]
        );
        return false;
      }
    }
  }
  for (unsigned n = 0; n < COLONIZE_COL1_NATION_COUNT; ++n) {
    if (save->stuff.colony_counts[n] != colony_by_nation[n]) {
      fprintf(
        stderr,
        "%s: colony_counts[%u]=%u live=%u\n",
        label,
        n,
        (unsigned)save->stuff.colony_counts[n],
        colony_by_nation[n]
      );
      return false;
    }
  }

  if (save->head.map_mode > 1) {
    fprintf(stderr, "%s: map_mode %u\n", label, (unsigned)save->head.map_mode);
    return false;
  }
  if (save->stuff.zoom_level > 3) {
    fprintf(stderr, "%s: zoom_level %u\n", label, (unsigned)save->stuff.zoom_level);
    return false;
  }

  for (uint16_t ti = 0; ti < COLONIZE_COL1_INDIAN_COUNT; ++ti) {
    for (unsigned e = 0; e < COLONIZE_COL1_NATION_COUNT; ++e) {
      const int16_t st = save->indian[ti].contact_state[e];
      if (st < 0 || st > 2) {
        fprintf(
          stderr,
          "%s: indian[%u].contact_state[%u]=%d\n",
          label,
          (unsigned)ti,
          e,
          (int)st
        );
        return false;
      }
      const int accum = (int)save->indian[ti].euro_relation_accum[e];
      /* Soft bound: spill normalizes around ±7; allow mid-spill saves. */
      if (accum < -15 || accum > 15) {
        fprintf(
          stderr,
          "%s: indian[%u].euro_relation_accum[%u]=%d\n",
          label,
          (unsigned)ti,
          e,
          accum
        );
        return false;
      }
    }
  }

  unsigned euro_units[COLONIZE_COL1_NATION_COUNT];
  memset(euro_units, 0, sizeof(euro_units));
  for (uint16_t i = 0; i < save->head.unit_count; ++i) {
    const ColonizeCol1Unit* u = &save->unit[i];
    if (u->nation_id < COLONIZE_COL1_NATION_COUNT) {
      euro_units[u->nation_id]++;
    }
    /* ai_plan is free-form ASCII; starters use 'X'. Allow any byte. */
    (void)u->ai_plan;
    (void)u->vis_mask;
  }
  for (unsigned n = 0; n < COLONIZE_COL1_NATION_COUNT; ++n) {
    /* all_unit_counts tracks euro units but may lag live (DOS census lag — preserve). */
    if (save->stuff.all_unit_counts[n] > euro_units[n] + 8u) {
      fprintf(
        stderr,
        "%s: all_unit_counts[%u]=%u far above live=%u\n",
        label,
        n,
        (unsigned)save->stuff.all_unit_counts[n],
        euro_units[n]
      );
      return false;
    }
    const ColonizeCol1Nation* nat = &save->nation[n];
    if (nat->tax_rate > 100) {
      fprintf(stderr, "%s: nation[%u] tax %u\n", label, n, (unsigned)nat->tax_rate);
      return false;
    }
    if (nat->rebel_sentiment > 100) {
      fprintf(
        stderr,
        "%s: nation[%u] rebel_sentiment %u\n",
        label,
        n,
        (unsigned)nat->rebel_sentiment
      );
      return false;
    }
    if (save->player[n].control > 2) {
      fprintf(
        stderr,
        "%s: player[%u] control %u\n",
        label,
        n,
        (unsigned)save->player[n].control
      );
      return false;
    }
  }

  if (save->head.rebel_sentiment_report < 0 || save->head.rebel_sentiment_report > 100) {
    fprintf(
      stderr,
      "%s: rebel_sentiment_report %d\n",
      label,
      (int)save->head.rebel_sentiment_report
    );
    return false;
  }

  /* Lategame / mapgen saves should have connectivity planes; starters too. */
  {
    int sea_nz = 0;
    int land_nz = 0;
    for (size_t i = 0; i < COLONIZE_COL1_CONNECT_PLANE_SIZE; ++i) {
      if (save->post_map.sea_connectivity[i]) {
        sea_nz++;
      }
      if (save->post_map.land_connectivity[i]) {
        land_nz++;
      }
    }
    if (sea_nz == 0 || land_nz == 0) {
      fprintf(stderr, "%s: blank post_map connectivity sea_nz=%d land_nz=%d\n", label, sea_nz, land_nz);
      return false;
    }
  }

  if (save->post_map.prime_resource_seed == 0) {
    fprintf(stderr, "%s: prime_resource_seed is zero\n", label);
    return false;
  }

  return true;
}

static bool build_synthetic(ColonizeCol1Save* save, char* err, size_t err_size) {
  col1_save_init(save);
  memset(&save->head, 0, sizeof(save->head));
  col1_save_stamp_head(&save->head);
  save->head.map_size_x = COLONIZE_COL1_MAP_W_STD;
  save->head.map_size_y = COLONIZE_COL1_MAP_H_STD;
  save->head.year = 1492;
  save->head.turn = 1;
  save->head.colony_count = 2;
  save->head.unit_count = 3;
  save->head.tribe_count = 4;
  save->head.difficulty = 2;

  if (!col1_save_alloc_sections(save, err, err_size)) {
    return false;
  }

  fill_pattern((uint8_t*)save->player, sizeof(save->player), 0x11);
  fill_pattern(save->other, sizeof(save->other), 0x22);
  fill_pattern((uint8_t*)save->colony, save->head.colony_count * sizeof(ColonizeCol1Colony), 0x33);
  fill_pattern((uint8_t*)save->unit, save->head.unit_count * sizeof(ColonizeCol1Unit), 0x44);
  fill_pattern((uint8_t*)save->nation, sizeof(save->nation), 0x55);
  fill_pattern((uint8_t*)save->tribe, save->head.tribe_count * sizeof(ColonizeCol1Tribe), 0x66);
  fill_pattern((uint8_t*)save->indian, sizeof(save->indian), 0x77);
  fill_pattern((uint8_t*)&save->stuff, sizeof(save->stuff), 0x88);
  fill_pattern(save->map.tile, save->map.tile_count, 0x91);
  fill_pattern(save->map.mask, save->map.tile_count, 0xa2);
  fill_pattern(save->map.path, save->map.tile_count, 0xb3);
  fill_pattern(save->map.seen, save->map.tile_count, 0xc4);
  fill_pattern((uint8_t*)&save->post_map, sizeof(save->post_map), 0xd5);
  fill_pattern((uint8_t*)save->trade_route, COLONIZE_COL1_TRADE_ROUTE_COUNT * sizeof(ColonizeCol1TradeRoute), 0xf7);

  /* Keep signature / version intact after pattern fills. */
  col1_save_stamp_head(&save->head);
  save->head.map_size_x = COLONIZE_COL1_MAP_W_STD;
  save->head.map_size_y = COLONIZE_COL1_MAP_H_STD;
  save->head.colony_count = 2;
  save->head.unit_count = 3;
  save->head.tribe_count = 4;

  save->colony[0].x = 10;
  save->colony[0].y = 20;
  snprintf(save->colony[0].name, sizeof(save->colony[0].name), "Jamestown");
  save->colony[0].population = 3;
  save->colony[0].stock[0] = 200;

  save->unit[0].x = 11;
  save->unit[0].y = 21;
  save->unit[0].type = 0; /* colonist */
  save->unit[0].nation_id = 0;

  return true;
}

/*
 * Port extension block: DOS-shaped prefix untouched, chunks round-trip, the
 * slot probe flags the file, and removing the last chunk drops the tail
 * again. Also covers the 'VTIN' payload (village Buys/Sells sidebar intel).
 */
/* More than 300 units: DOS section keeps 300, the remainder rides in 'UNXT'
 * and comes back on read. DOS links splice past the overflow records (one
 * chain per tile) and a tile held only by overflow records loses its unit
 * flag, else DOS raises @UNITFLAG (FUN_1427_005c). */
static bool test_unit_overflow(char* err, size_t err_size) {
  ColonizeCol1Save save;
  if (!build_synthetic(&save, err, err_size)) {
    return false;
  }
  const uint16_t n = (uint16_t)(COLONIZE_COL1_DOS_UNIT_MAX + 7u);
  ColonizeCol1Unit* units = calloc(n, sizeof(*units));
  if (!units) {
    col1_save_free(&save);
    return false;
  }
  for (uint16_t i = 0; i < n; ++i) {
    units[i].x = (uint8_t)(i % 50);
    units[i].type = 0;
    units[i].transport_chain.next_unit_idx = -1;
    units[i].transport_chain.prev_unit_idx = -1;
  }
  /* Tile (40,1): chain 299 -> 300 (overflow) -> 298. (41,1): overflow 301 alone. */
  const size_t w = save.map.width;
  units[298].x = units[299].x = units[300].x = 40;
  units[298].y = units[299].y = units[300].y = units[301].y = 1;
  units[299].transport_chain.next_unit_idx = 300;
  units[300].transport_chain.prev_unit_idx = 299;
  units[300].transport_chain.next_unit_idx = 298;
  units[298].transport_chain.prev_unit_idx = 300;
  units[301].x = 41;
  units[n - 1].x = 77;
  save.map.mask[w + 40] |= 0x01u;
  save.map.mask[w + 41] |= 0x01u;
  free(save.unit);
  save.unit = units;
  save.head.unit_count = n;
  save.head.active_unit = (uint16_t)(n - 1);
  uint8_t* data = NULL;
  size_t size = 0;
  bool ok = col1_save_write_memory(&save, &data, &size, err, err_size);
  ColonizeCol1Head dos_head;
  ColonizeCol1Save back;
  col1_save_init(&back);
  if (ok) {
    memcpy(&dos_head, data, sizeof(dos_head));
    const size_t units_at = sizeof(ColonizeCol1Head) + sizeof(save.player) + sizeof(save.other) +
                            (size_t)save.head.colony_count * sizeof(ColonizeCol1Colony);
    ColonizeCol1Unit dos298, dos299;
    memcpy(&dos298, data + units_at + 298 * sizeof(ColonizeCol1Unit), sizeof(dos298));
    memcpy(&dos299, data + units_at + 299 * sizeof(ColonizeCol1Unit), sizeof(dos299));
    ok = dos299.transport_chain.next_unit_idx == 298 &&
         dos298.transport_chain.prev_unit_idx == 299;
    ok = ok && dos_head.unit_count == COLONIZE_COL1_DOS_UNIT_MAX && dos_head.active_unit == 0xffffu &&
         col1_save_read_memory(data, size, &back, err, err_size) &&
         back.head.unit_count == n && back.unit[n - 1].x == 77 &&
         back.head.active_unit == n - 1 && back.unit[299].transport_chain.next_unit_idx == 300 &&
         back.unit[298].transport_chain.prev_unit_idx == 300 &&
         (back.map.mask[w + 40] & 0x01u) && !(back.map.mask[w + 41] & 0x01u) &&
         (save.map.mask[w + 41] & 0x01u) &&
         !col1_save_ext_find(&back, COLONIZE_COL1_EXT_TAG_UNIT_OVERFLOW, NULL, NULL);
  }
  if (!ok) {
    fprintf(stderr, "unit overflow: round trip failed (%s)\n", err);
  }
  free(data);
  col1_save_free(&back);
  col1_save_free(&save);
  return ok;
}

/* More than 48 colonies: DOS section keeps 48, the rest rides in 'COXT' and
 * comes back on read. An overflow colony's tile loses its city flag on disk
 * (DOS has no record there) and gets it back on read. */
static bool test_colony_overflow(char* err, size_t err_size) {
  ColonizeCol1Save save;
  if (!build_synthetic(&save, err, err_size)) {
    return false;
  }
  const uint16_t n = (uint16_t)(COLONIZE_COL1_DOS_COLONY_MAX + 3u);
  ColonizeCol1Colony* colonies = calloc(n, sizeof(*colonies));
  if (!colonies) {
    col1_save_free(&save);
    return false;
  }
  for (uint16_t i = 0; i < n; ++i) {
    colonies[i].x = (uint8_t)(1 + i % 50);
    colonies[i].y = (uint8_t)(2 + i / 50);
    save.map.mask[(size_t)colonies[i].y * save.map.width + colonies[i].x] |= 0x02u;
  }
  snprintf(colonies[n - 1].name, sizeof(colonies[n - 1].name), "Overflow");
  free(save.colony);
  save.colony = colonies;
  save.head.colony_count = n;
  const size_t last_tile = (size_t)colonies[n - 1].y * save.map.width + colonies[n - 1].x;
  const size_t first_tile = (size_t)colonies[0].y * save.map.width + colonies[0].x;
  uint8_t* data = NULL;
  size_t size = 0;
  bool ok = col1_save_write_memory(&save, &data, &size, err, err_size);
  ColonizeCol1Save back;
  col1_save_init(&back);
  if (ok) {
    ColonizeCol1Head dos_head;
    memcpy(&dos_head, data, sizeof(dos_head));
    const size_t mask_at = col1_save_expected_size_counts(
                             save.head.map_size_x, save.head.map_size_y,
                             COLONIZE_COL1_DOS_COLONY_MAX, save.head.unit_count,
                             save.head.tribe_count
                           ) -
                           COLONIZE_COL1_TRADE_ROUTE_SIZE * COLONIZE_COL1_TRADE_ROUTE_COUNT -
                           COLONIZE_COL1_POST_MAP_SIZE - 3u * save.map.tile_count;
    ok = dos_head.colony_count == COLONIZE_COL1_DOS_COLONY_MAX &&
         !(data[mask_at + last_tile] & 0x02u) && (data[mask_at + first_tile] & 0x02u) &&
         col1_save_read_memory(data, size, &back, err, err_size) &&
         back.head.colony_count == n && strcmp(back.colony[n - 1].name, "Overflow") == 0 &&
         (back.map.mask[last_tile] & 0x02u) &&
         !col1_save_ext_find(&back, COLONIZE_COL1_EXT_TAG_COLONY_OVERFLOW, NULL, NULL);
  }
  if (!ok) {
    fprintf(stderr, "colony overflow: round trip failed (%s)\n", err);
  }
  free(data);
  col1_save_free(&back);
  col1_save_free(&save);
  return ok;
}

/* divergences.unlimited_routes: routes past the DOS 12 ride in 'TRXT', the DOS
 * head says 12, and the read puts them back in their slots. */
static bool test_route_overflow(char* err, size_t err_size) {
  ColonizeCol1Save save;
  if (!build_synthetic(&save, err, err_size)) {
    return false;
  }
  const int last = (int)COLONIZE_COL1_TRADE_ROUTE_MAX - 1;
  snprintf(save.trade_route[last].name, sizeof(save.trade_route[last].name), "Far Route");
  save.trade_route[last].dest_count = 2;
  save.head.trade_route_count = (uint16_t)(last + 1);
  uint8_t* data = NULL;
  size_t size = 0;
  bool ok = col1_save_write_memory(&save, &data, &size, err, err_size);
  ColonizeCol1Save back;
  col1_save_init(&back);
  if (ok) {
    ColonizeCol1Head dos_head;
    memcpy(&dos_head, data, sizeof(dos_head));
    ok = dos_head.trade_route_count == COLONIZE_COL1_TRADE_ROUTE_COUNT &&
         col1_save_read_memory(data, size, &back, err, err_size) &&
         strcmp(back.trade_route[last].name, "Far Route") == 0 &&
         back.trade_route[last].dest_count == 2 &&
         memcmp(back.trade_route, save.trade_route, sizeof(save.trade_route)) == 0 &&
         !col1_save_ext_find(&back, COLONIZE_COL1_EXT_TAG_ROUTE_OVERFLOW, NULL, NULL);
  }
  if (!ok) {
    fprintf(stderr, "route overflow: round trip failed (%s)\n", err);
  }
  free(data);
  col1_save_free(&back);
  col1_save_free(&save);
  return ok;
}

static bool test_port_ext(char* err, size_t err_size) {
  ColonizeCol1Save save;
  if (!build_synthetic(&save, err, err_size)) {
    fprintf(stderr, "port_ext: build_synthetic failed: %s\n", err);
    return false;
  }
  const size_t base = col1_save_expected_size(&save);

  uint8_t* plain = NULL;
  size_t plain_size = 0;
  if (!col1_save_write_memory(&save, &plain, &plain_size, err, err_size) || plain_size != base) {
    fprintf(stderr, "port_ext: plain write %zu != base %zu (%s)\n", plain_size, base, err);
    free(plain);
    col1_save_free(&save);
    return false;
  }

  /* Two chunks: the real 'VTIN' payload plus a made-up tag standing in for a
   * newer port's chunk, which must survive read → write untouched. */
  const int buys[3] = {2, 5, 9};
  const int sells[3] = {1, 4, 0};
  village_trade_intel_reset();
  village_trade_intel_note_buys(1, 30, 40, buys, 3);
  village_trade_intel_note_sells(1, 30, 40, sells, 3);
  village_trade_intel_note_skill(1, 30, 40, UNITS_JOB_SCOUT);
  size_t intel_size = 0;
  uint8_t* intel = village_trade_intel_serialize(&intel_size);
  if (!intel || intel_size == 0) {
    fprintf(stderr, "port_ext: intel serialize produced nothing\n");
    free(plain);
    col1_save_free(&save);
    return false;
  }
  /* Version-1 trade-only payloads from existing port saves remain readable. */
  {
    const size_t legacy_size = intel_size - 4u;
    uint8_t* legacy = malloc(legacy_size);
    if (!legacy) {
      free(intel);
      free(plain);
      col1_save_free(&save);
      return false;
    }
    memcpy(legacy, intel, legacy_size);
    legacy[0] = 1;
    legacy[1] = 0;
    village_trade_intel_deserialize(legacy, legacy_size);
    int legacy_buys[3] = {0};
    int legacy_sells[3] = {0};
    int legacy_nb = 0;
    int legacy_ns = 0;
    int legacy_skill = -1;
    if (!village_trade_intel_get(
          1, 30, 40, legacy_buys, &legacy_nb, legacy_sells, &legacy_ns
        ) || legacy_nb != 3 || legacy_ns != 3 ||
        village_trade_intel_get_skill(1, 30, 40, &legacy_skill)) {
      fprintf(stderr, "port_ext: legacy VTIN v1 did not retain trade-only intel\n");
      free(legacy);
      free(intel);
      free(plain);
      col1_save_free(&save);
      return false;
    }
    free(legacy);
  }
  static const uint8_t k_other_payload[5] = {0xde, 0xad, 0xbe, 0xef, 0x01};
  if (!col1_save_ext_put(&save, COLONIZE_COL1_EXT_TAG_VILLAGE_TRADE_INTEL, intel, intel_size) ||
      !col1_save_ext_put(&save, 0x5a5a5a5au, k_other_payload, sizeof(k_other_payload))) {
    fprintf(stderr, "port_ext: ext_put failed\n");
    free(intel);
    free(plain);
    col1_save_free(&save);
    return false;
  }
  if (col1_save_total_size(&save) != base + save.ext_size ||
      !col1_save_ext_valid(save.ext, save.ext_size)) {
    fprintf(stderr, "port_ext: ext block not well-formed\n");
    free(intel);
    free(plain);
    col1_save_free(&save);
    return false;
  }

  const char* path = "./test-saves-col1/COLONY01.SAV";
  (void)!system("mkdir -p ./test-saves-col1");
  if (!col1_save_write_file(path, &save, err, err_size)) {
    fprintf(stderr, "port_ext: write_file failed: %s\n", err);
    free(intel);
    free(plain);
    col1_save_free(&save);
    return false;
  }

  /* The DOS-visible part must be exactly what a plain save holds. */
  bool ok = true;
  {
    FILE* f = fopen(path, "rb");
    uint8_t* disk = malloc(base);
    if (!f || !disk || fread(disk, 1, base, f) != base || memcmp(disk, plain, base) != 0) {
      fprintf(stderr, "port_ext: DOS-visible prefix differs from a plain save\n");
      ok = false;
    }
    if (f) {
      fclose(f);
    }
    free(disk);
  }

  ColonizeCol1Save loaded;
  col1_save_init(&loaded);
  if (ok && !col1_save_read_file(path, &loaded, err, err_size)) {
    fprintf(stderr, "port_ext: read_file failed: %s\n", err);
    ok = false;
  }
  if (ok && (loaded.ext_size != save.ext_size || memcmp(loaded.ext, save.ext, save.ext_size) != 0)) {
    fprintf(stderr, "port_ext: ext block did not round-trip\n");
    ok = false;
  }
  if (ok) {
    const uint8_t* payload = NULL;
    size_t payload_size = 0;
    if (!col1_save_ext_find(&loaded, 0x5a5a5a5au, &payload, &payload_size) ||
        payload_size != sizeof(k_other_payload) ||
        memcmp(payload, k_other_payload, payload_size) != 0) {
      fprintf(stderr, "port_ext: unknown chunk not carried through\n");
      ok = false;
    }
  }
  if (ok) {
    const uint8_t* payload = NULL;
    size_t payload_size = 0;
    village_trade_intel_reset();
    if (!col1_save_ext_find(&loaded, COLONIZE_COL1_EXT_TAG_VILLAGE_TRADE_INTEL, &payload, &payload_size)) {
      fprintf(stderr, "port_ext: VTIN chunk missing\n");
      ok = false;
    } else {
      village_trade_intel_deserialize(payload, payload_size);
      int got_buys[VILLAGE_TRADE_INTEL_GOODS] = {0};
      int got_sells[VILLAGE_TRADE_INTEL_GOODS] = {0};
      int nb = 0;
      int ns = 0;
      int skill = -1;
      if (!village_trade_intel_get(1, 30, 40, got_buys, &nb, got_sells, &ns) || nb != 3 || ns != 3 ||
          got_buys[0] != 2 || got_buys[1] != 5 || got_buys[2] != 9 || got_sells[0] != 1 ||
          got_sells[1] != 4 || got_sells[2] != 0 ||
          !village_trade_intel_get_skill(1, 30, 40, &skill) || skill != UNITS_JOB_SCOUT) {
        fprintf(stderr, "port_ext: village intel did not survive (nb=%d ns=%d)\n", nb, ns);
        ok = false;
      }
      /* A nation that was never told anything stays blank. */
      if (ok && village_trade_intel_get(2, 30, 40, got_buys, &nb, got_sells, &ns)) {
        fprintf(stderr, "port_ext: intel leaked to another nation\n");
        ok = false;
      }
    }
  }

  /* Slot probe: the file must be flagged, the plain one must not. */
  if (ok) {
    ColonizeSaveSlotInfo info;
    if (!savegame_probe_col1_slot("./test-saves-col1", 1, &info) || !info.occupied ||
        !info.has_port_ext) {
      fprintf(stderr, "port_ext: probe did not flag the extended slot\n");
      ok = false;
    }
  }

  /* Dropping every chunk must leave a plain DOS-shaped file again. */
  if (ok) {
    if (!col1_save_ext_put(&loaded, COLONIZE_COL1_EXT_TAG_VILLAGE_TRADE_INTEL, NULL, 0) ||
        !col1_save_ext_put(&loaded, 0x5a5a5a5au, NULL, 0) || loaded.ext != NULL ||
        loaded.ext_size != 0) {
      fprintf(stderr, "port_ext: chunk removal left a stub block\n");
      ok = false;
    }
  }
  if (ok && !col1_save_write_file(path, &loaded, err, err_size)) {
    fprintf(stderr, "port_ext: rewrite failed: %s\n", err);
    ok = false;
  }
  if (ok) {
    ColonizeSaveSlotInfo info;
    if (!savegame_probe_col1_slot("./test-saves-col1", 1, &info) || !info.occupied ||
        info.has_port_ext) {
      fprintf(stderr, "port_ext: probe still flags a plain save\n");
      ok = false;
    }
  }

  village_trade_intel_reset();
  free(intel);
  free(plain);
  col1_save_free(&loaded);
  col1_save_free(&save);
  if (ok) {
    fprintf(stderr, "port extension block round-trip ok\n");
  }
  return ok;
}

/*
 * A saved manifest imports verbatim, even over the boarding capacity gate.
 * port_saves/campaign4/COLONY02.SAV: a Caravel (@UNIT cargo 2) on water with
 * both goods holds full AND a chained Scout passenger — DOS-legit, because
 * FUN_1427_10be never bumps holds_occupied for a passenger, so the goods
 * append gate (FUN_15eb_30b8) fills the holds behind it. The import used to
 * re-run the gate, refuse the board and leave the Scout on the map, where it
 * drew on the water tile instead of its Caravel.
 */
static bool test_import_overfull_ship_keeps_passenger(char* err, size_t err_size) {
  ColonizeCol1Save save;
  col1_save_init(&save);
  save.head.map_size_x = 8;
  save.head.map_size_y = 8;
  save.head.unit_count = 3;
  save.head.difficulty = 2;
  save.head.human_player = 0;
  save.player[0].control = 0;
  col1_save_stamp_head(&save.head);
  if (!col1_save_alloc_sections(&save, err, err_size)) {
    return false;
  }
  memset(save.map.tile, T_OCEAN, save.map.tile_count);
  /* slot 0: the Caravel, two goods holds occupied, passenger at chain prev. */
  save.unit[0].x = 4;
  save.unit[0].y = 4;
  save.unit[0].type = 13;
  save.unit[0].nation_id = 0;
  save.unit[0].profession = UNITS_JOB_NONE;
  save.unit[0].holds_occupied = 2;
  save.unit[0].cargo_item_0 = 12;
  save.unit[0].cargo_item_1 = 4;
  save.unit[0].cargo_hold[0] = 32;
  save.unit[0].cargo_hold[1] = 42;
  save.unit[0].transport_chain.prev_unit_idx = 1;
  save.unit[0].transport_chain.next_unit_idx = -1;
  /* slot 1: the Scout passenger (Sentry orders, same water tile). */
  save.unit[1].x = 4;
  save.unit[1].y = 4;
  save.unit[1].type = 5;
  save.unit[1].nation_id = 0;
  save.unit[1].orders = UNITS_ORDER_SENTRY;
  save.unit[1].profession = UNITS_JOB_NONE;
  save.unit[1].transport_chain.prev_unit_idx = -1;
  save.unit[1].transport_chain.next_unit_idx = 0;

  /* A land Pioneer with a saved zero kit must not inherit spawn's 100. */
  save.map.tile[2 * 8 + 2] = 2;
  save.unit[2].x = 2;
  save.unit[2].y = 2;
  save.unit[2].type = 2;
  save.unit[2].profession = UNITS_JOB_NONE;
  save.unit[2].transport_chain.prev_unit_idx = -1;
  save.unit[2].transport_chain.next_unit_idx = -1;

  ColonizeUnitPool units;
  memset(&units, 0, sizeof(units));
  units_reset(&units);
  units.type_count = 23;
  for (int t = 0; t < units.type_count; ++t) {
    units.types[t].movement = 1;
    units.types[t].domain = (t >= 13 && t <= 18) ? COLONIZE_UNIT_DOMAIN_SEA
                                                 : COLONIZE_UNIT_DOMAIN_LAND;
    units.types[t].cargo = (t == 13) ? 2 : ((t >= 14 && t <= 18) ? 6 : 0);
    units.types[t].space = (t >= 13 && t <= 18) ? 99 : 1;
  }
  snprintf(units.types[2].name, sizeof(units.types[2].name), "Pioneer");
  units_set_occupancy_map(NULL);

  ColonizeWorldMap map;
  memset(&map, 0, sizeof(map));
  ColonizeColonyPool colonies;
  colonies_init(&colonies);
  EuropeScreen europe;
  memset(&europe, 0, sizeof(europe));
  europe.cargo_count = 16;
  ColonizeCol1BridgeResult result;
  bool ok = col1_bridge_apply_w(
    &(ColonizeWorld){.units=&units, .colonies=&colonies, .map=&map, .col1=&save,
                     .col1_ok=true, .europe=&europe},
    &result, err, err_size
  );
  if (ok) {
    const ColonizeUnit* ship = &units.units[0];
    const ColonizeUnit* pax = &units.units[1];
    if (units.units[2].tools != 0) {
      snprintf(err, err_size, "saved zero Pioneer tools must replace spawn kit");
      ok = false;
    } else if (pax->aboard_ship_id != ship->id) {
      snprintf(err, err_size, "chained passenger should import aboard the over-full ship");
      ok = false;
    } else if (units_is_on_map(pax)) {
      snprintf(err, err_size, "imported passenger must not stand on the ship's water tile");
      ok = false;
    } else if (units_top_on_map_tile(&units, 4, 4, true, &map) != ship->id) {
      snprintf(err, err_size, "the ship, not its passenger, must draw on the tile");
      ok = false;
    }
  }
  units_set_occupancy_map(NULL);
  col1_save_free(&save);
  map_free(&map);
  return ok;
}

/* Passengers import in transport-chain order, head first, so cargo_ids[]
 * ends with the hull's `prev` — the order the capture writes back and the
 * order 20e6's LAB_3558 unload walks backwards. DOSBox 1591: chain
 * 52 -> 47 -> hull, and DOS put 47 ashore first. */
static bool test_import_passengers_in_chain_order(char* err, size_t err_size) {
  ColonizeCol1Save save;
  col1_save_init(&save);
  save.head.map_size_x = 8;
  save.head.map_size_y = 8;
  save.head.unit_count = 3;
  save.head.difficulty = 2;
  col1_save_stamp_head(&save.head);
  if (!col1_save_alloc_sections(&save, err, err_size)) {
    return false;
  }
  memset(save.map.tile, T_OCEAN, save.map.tile_count);
  for (int i = 0; i < 3; ++i) {
    save.unit[i].x = 4;
    save.unit[i].y = 4;
    save.unit[i].nation_id = 1;
    save.unit[i].profession = UNITS_JOB_NONE;
  }
  save.unit[0].type = 14; /* hull: chain 2 -> 1 -> 0 */
  save.unit[0].transport_chain.prev_unit_idx = 1;
  save.unit[0].transport_chain.next_unit_idx = -1;
  save.unit[1].type = 4;
  save.unit[1].orders = UNITS_ORDER_SENTRY;
  save.unit[1].transport_chain.prev_unit_idx = 2;
  save.unit[1].transport_chain.next_unit_idx = 0;
  save.unit[2].type = 4;
  save.unit[2].orders = UNITS_ORDER_SENTRY;
  save.unit[2].transport_chain.prev_unit_idx = -1;
  save.unit[2].transport_chain.next_unit_idx = 1;

  ColonizeUnitPool units;
  memset(&units, 0, sizeof(units));
  units_reset(&units);
  units.type_count = 23;
  for (int t = 0; t < units.type_count; ++t) {
    units.types[t].movement = 1;
    units.types[t].domain = (t >= 13 && t <= 18) ? COLONIZE_UNIT_DOMAIN_SEA
                                                 : COLONIZE_UNIT_DOMAIN_LAND;
    units.types[t].cargo = (t >= 13 && t <= 18) ? 4 : 0;
    units.types[t].space = (t >= 13 && t <= 18) ? 99 : 1;
  }
  units_set_occupancy_map(NULL);
  ColonizeWorldMap map;
  memset(&map, 0, sizeof(map));
  ColonizeColonyPool colonies;
  colonies_init(&colonies);
  EuropeScreen europe;
  memset(&europe, 0, sizeof(europe));
  europe.cargo_count = 16;
  ColonizeCol1BridgeResult result;
  bool ok = col1_bridge_apply_w(
    &(ColonizeWorld){.units=&units, .colonies=&colonies, .map=&map, .col1=&save,
                     .col1_ok=true, .europe=&europe},
    &result, err, err_size
  );
  if (ok) {
    const ColonizeUnit* ship = &units.units[0];
    if (ship->cargo_count != 2 || ship->cargo_ids[0] != units.units[2].id ||
        ship->cargo_ids[1] != units.units[1].id) {
      snprintf(err, err_size, "cargo_ids %d,%d (count %d), want head %d then %d",
               ship->cargo_ids[0], ship->cargo_ids[1], ship->cargo_count, units.units[2].id,
               units.units[1].id);
      ok = false;
    }
  }
  units_set_occupancy_map(NULL);
  col1_save_free(&save);
  map_free(&map);
  return ok;
}

/* A pre-mods port save (no RTST record 17) wrote PPLN only while the old
 * divergences.pioneer_plan was on, so its campaign keeps MOD_PIONEER_PLAN;
 * a record 17 in the save wins over that evidence. */
static bool apply_ppln_save(bool with_mask_record, char* err, size_t err_size) {
  ColonizeCol1Save save;
  col1_save_init(&save);
  save.head.map_size_x = 8;
  save.head.map_size_y = 8;
  save.head.difficulty = 2;
  col1_save_stamp_head(&save.head);
  if (!col1_save_alloc_sections(&save, err, err_size)) {
    return false;
  }
  memset(save.map.tile, T_OCEAN, save.map.tile_count);
  const uint8_t ppln[] = {1, 0, 0, 0, 0, 0}; /* v1, empty 0x0 plan, no automated Pioneers */
  bool ok = col1_save_ext_put(&save, COLONIZE_COL1_EXT_TAG_PIONEER_PLAN, ppln, sizeof ppln);
  if (ok && with_mask_record) {
    mods_campaign_set(1u << MOD_WAGON_LOOT);
    size_t rt_n = 0;
    uint8_t* rt = runtime_ext_serialize(NULL, NULL, &rt_n);
    ok = rt && col1_save_ext_put(&save, COLONIZE_COL1_EXT_TAG_RUNTIME_STATE, rt, rt_n);
    free(rt);
  }
  mods_campaign_set(0);
  ColonizeUnitPool units;
  memset(&units, 0, sizeof(units));
  units_reset(&units);
  units_set_occupancy_map(NULL);
  ColonizeWorldMap map;
  memset(&map, 0, sizeof(map));
  ColonizeColonyPool colonies;
  colonies_init(&colonies);
  EuropeScreen europe;
  memset(&europe, 0, sizeof(europe));
  ColonizeCol1BridgeResult result;
  ok = ok && col1_bridge_apply_w(
    &(ColonizeWorld){.units=&units, .colonies=&colonies, .map=&map, .col1=&save,
                     .col1_ok=true, .europe=&europe},
    &result, err, err_size
  );
  units_set_occupancy_map(NULL);
  col1_save_free(&save);
  map_free(&map);
  return ok;
}

static bool test_legacy_ppln_keeps_pioneer_plan(char* err, size_t err_size) {
  if (!apply_ppln_save(false, err, err_size)) {
    return false;
  }
  if (mods_campaign_mask() != 1u << MOD_PIONEER_PLAN) {
    snprintf(err, err_size, "pre-mods PPLN save: mask %#x, want pioneer_plan",
             (unsigned)mods_campaign_mask());
    return false;
  }
  if (!apply_ppln_save(true, err, err_size)) {
    return false;
  }
  const bool ok = mods_campaign_mask() == 1u << MOD_WAGON_LOOT;
  if (!ok) {
    snprintf(err, err_size, "save with record 17: mask %#x, want only wagon_loot",
             (unsigned)mods_campaign_mask());
  }
  mods_campaign_set(0);
  return ok;
}

/* colony_borders is a per-save flag (RTST record 21): a save with the record
 * loads it on, a save without it — DOS original or a port save from before the
 * feature — loads it off regardless of settings.json. */
static bool test_colony_borders_save_record(char* err, size_t err_size) {
  runtime_ext_colony_borders_set(true);
  size_t n = 0;
  uint8_t* rt = runtime_ext_serialize(NULL, NULL, &n);
  runtime_ext_colony_borders_set(false);
  if (!rt) {
    snprintf(err, err_size, "colony_borders: cannot serialize runtime state");
    return false;
  }
  runtime_ext_deserialize(NULL, NULL, NULL, rt, n);
  const bool restored = runtime_ext_colony_borders();
  free(rt);
  runtime_ext_deserialize(NULL, NULL, NULL, NULL, 0);
  const bool legacy = runtime_ext_colony_borders();
  const bool ok = restored && !legacy;
  if (!ok) {
    snprintf(err, err_size, "colony_borders: record %d, no record %d (want 1/0)",
             restored, legacy);
  }
  return ok;
}

/* Hull-at-head chain (hull -> 2 -> 1, the 10be shape): passengers board in
 * chain order from the hull, so cargo_ids = [2, 1] (fresh 1575). */
/* port_bugs.md #1557: a DOS colonist with occupation 0x13 and no plot is idle
 * (FUN_15eb_2ea0 raw 13185 re-seats only `< 9`). The import keeps the byte, so
 * the port's stale-save sweep must not seat him in the Town Hall, and the save
 * round-trips 19. */
static bool test_import_occ19_stays_idle(char* err, size_t err_size) {
  ColonizeCol1Save save;
  col1_save_init(&save);
  save.head.map_size_x = 8;
  save.head.map_size_y = 8;
  save.head.colony_count = 1;
  save.head.difficulty = 2;
  col1_save_stamp_head(&save.head);
  if (!col1_save_alloc_sections(&save, err, err_size)) {
    return false;
  }
  save.colony[0].x = 3;
  save.colony[0].y = 3;
  save.colony[0].population = 1;
  save.colony[0].occupation[0] = UNITS_JOB_COLONIST;
  save.colony[0].buildings.town_hall = 1;

  ColonizeMsgCatalog names;
  assets_msg_init(&names);
  ColonizeUnitPool units;
  memset(&units, 0, sizeof(units));
  units_reset(&units);
  units_set_occupancy_map(NULL);
  ColonizeWorldMap map;
  memset(&map, 0, sizeof(map));
  ColonizeColonyPool colonies;
  colonies_init(&colonies);
  EuropeScreen europe;
  memset(&europe, 0, sizeof(europe));
  europe.cargo_count = 16;
  ColonizeCol1BridgeResult result;
  bool ok = assets_msg_load_file(&names, "COLONIZE/NAMES.TXT") &&
            colonies_load_buildings(&colonies, &names);
  if (!ok) {
    snprintf(err, err_size, "NAMES.TXT @BUILDING load failed");
  }
  ok = ok && col1_bridge_apply_w(
    &(ColonizeWorld){.units=&units, .colonies=&colonies, .map=&map, .col1=&save,
                     .col1_ok=true, .europe=&europe},
    &result, err, err_size
  );
  const ColonizeColony* col = ok ? colonies_get(&colonies, colonies_id_at(&colonies, 3, 3)) : NULL;
  if (ok && (!col || col->colonist_count != 1)) {
    snprintf(err, err_size, "imported colony/colonist missing");
    ok = false;
  }
  if (ok) {
    colonies_auto_assign_idle(&colonies, col->id);
    const ColonizeColonist* c = &col->colonists[0];
    const int occ = colonies_colonist_occupation_job(&colonies, c);
    if (c->building_type >= 0 || c->field_job >= 0 || occ != UNITS_JOB_COLONIST) {
      snprintf(err, err_size, "occ 19 seated: building %d field %d occ %d", c->building_type,
               c->field_job, occ);
      ok = false;
    }
  }
  units_set_occupancy_map(NULL);
  colonies_set_occupancy_map(NULL);
  assets_msg_free(&names);
  col1_save_free(&save);
  map_free(&map);
  return ok;
}

static bool test_import_hull_head_chain_order(char* err, size_t err_size) {
  ColonizeCol1Save save;
  col1_save_init(&save);
  save.head.map_size_x = 8;
  save.head.map_size_y = 8;
  save.head.unit_count = 3;
  save.head.difficulty = 2;
  col1_save_stamp_head(&save.head);
  if (!col1_save_alloc_sections(&save, err, err_size)) {
    return false;
  }
  memset(save.map.tile, T_OCEAN, save.map.tile_count);
  for (int i = 0; i < 3; ++i) {
    save.unit[i].x = 4;
    save.unit[i].y = 4;
    save.unit[i].nation_id = 1;
    save.unit[i].profession = UNITS_JOB_NONE;
  }
  save.unit[0].type = 14; /* hull at the head: chain 0 -> 2 -> 1 */
  save.unit[0].transport_chain.prev_unit_idx = -1;
  save.unit[0].transport_chain.next_unit_idx = 2;
  save.unit[2].type = 4;
  save.unit[2].orders = UNITS_ORDER_SENTRY;
  save.unit[2].transport_chain.prev_unit_idx = 0;
  save.unit[2].transport_chain.next_unit_idx = 1;
  save.unit[1].type = 4;
  save.unit[1].orders = UNITS_ORDER_SENTRY;
  save.unit[1].transport_chain.prev_unit_idx = 2;
  save.unit[1].transport_chain.next_unit_idx = -1;

  ColonizeUnitPool units;
  memset(&units, 0, sizeof(units));
  units_reset(&units);
  units.type_count = 23;
  for (int t = 0; t < units.type_count; ++t) {
    units.types[t].movement = 1;
    units.types[t].domain = (t >= 13 && t <= 18) ? COLONIZE_UNIT_DOMAIN_SEA
                                                 : COLONIZE_UNIT_DOMAIN_LAND;
    units.types[t].cargo = (t >= 13 && t <= 18) ? 4 : 0;
    units.types[t].space = (t >= 13 && t <= 18) ? 99 : 1;
  }
  units_set_occupancy_map(NULL);
  ColonizeWorldMap map;
  memset(&map, 0, sizeof(map));
  ColonizeColonyPool colonies;
  colonies_init(&colonies);
  EuropeScreen europe;
  memset(&europe, 0, sizeof(europe));
  europe.cargo_count = 16;
  ColonizeCol1BridgeResult result;
  bool ok = col1_bridge_apply_w(
    &(ColonizeWorld){.units=&units, .colonies=&colonies, .map=&map, .col1=&save,
                     .col1_ok=true, .europe=&europe},
    &result, err, err_size
  );
  if (ok) {
    const ColonizeUnit* ship = &units.units[0];
    if (ship->cargo_count != 2 || ship->cargo_ids[0] != units.units[2].id ||
        ship->cargo_ids[1] != units.units[1].id) {
      snprintf(err, err_size, "cargo_ids %d,%d (count %d), want chain order %d then %d",
               ship->cargo_ids[0], ship->cargo_ids[1], ship->cargo_count, units.units[2].id,
               units.units[1].id);
      ok = false;
    }
  }
  units_set_occupancy_map(NULL);
  col1_save_free(&save);
  map_free(&map);
  return ok;
}

/* A lane chain holding two hulls: pax -> Caravel -> pax -> Merchantman.
 * Each passenger belongs to the hull on its `next` side; walking `prev` first
 * handed the Caravel every passenger (fresh 1582). */
static bool test_import_two_hull_lane_chain(char* err, size_t err_size) {
  ColonizeCol1Save save;
  col1_save_init(&save);
  save.head.map_size_x = 8;
  save.head.map_size_y = 8;
  save.head.unit_count = 4;
  save.head.difficulty = 2;
  col1_save_stamp_head(&save.head);
  if (!col1_save_alloc_sections(&save, err, err_size)) {
    return false;
  }
  memset(save.map.tile, T_OCEAN, save.map.tile_count);
  const uint8_t type[4] = {4, 13, 4, 14};
  for (int i = 0; i < 4; ++i) {
    save.unit[i].x = 233;
    save.unit[i].y = 233;
    save.unit[i].type = type[i];
    save.unit[i].nation_id = 1;
    save.unit[i].orders = UNITS_ORDER_SENTRY;
    save.unit[i].profession = UNITS_JOB_NONE;
    save.unit[i].transport_chain.prev_unit_idx = (int16_t)(i - 1);
    save.unit[i].transport_chain.next_unit_idx = (int16_t)(i < 3 ? i + 1 : -1);
  }
  ColonizeUnitPool units;
  memset(&units, 0, sizeof(units));
  units_reset(&units);
  units.type_count = 23;
  for (int t = 0; t < units.type_count; ++t) {
    units.types[t].movement = 1;
    units.types[t].domain = (t >= 13 && t <= 18) ? COLONIZE_UNIT_DOMAIN_SEA
                                                 : COLONIZE_UNIT_DOMAIN_LAND;
    units.types[t].cargo = (t >= 13 && t <= 18) ? 4 : 0;
    units.types[t].space = (t >= 13 && t <= 18) ? 99 : 1;
  }
  units_set_occupancy_map(NULL);
  ColonizeWorldMap map;
  memset(&map, 0, sizeof(map));
  ColonizeColonyPool colonies;
  colonies_init(&colonies);
  EuropeScreen europe;
  memset(&europe, 0, sizeof(europe));
  europe.cargo_count = 16;
  ColonizeCol1BridgeResult result;
  bool ok = col1_bridge_apply_w(
    &(ColonizeWorld){.units=&units, .colonies=&colonies, .map=&map, .col1=&save,
                     .col1_ok=true, .europe=&europe},
    &result, err, err_size
  );
  if (ok && (units.units[0].aboard_ship_id != units.units[1].id ||
             units.units[2].aboard_ship_id != units.units[3].id)) {
    snprintf(err, err_size, "pax0 on %d (want Caravel %d), pax2 on %d (want Merchantman %d)",
             units.units[0].aboard_ship_id, units.units[1].id, units.units[2].aboard_ship_id,
             units.units[3].id);
    ok = false;
  }
  units_set_occupancy_map(NULL);
  col1_save_free(&save);
  map_free(&map);
  return ok;
}

static int count_active(const ColonizeUnitPool* units) {
  int n = 0;
  for (int i = 0; i < COLONIZE_UNITS_MAX; ++i) {
    n += units->units[i].active ? 1 : 0;
  }
  return n;
}

/* Bridge + file round trip of a game past the DOS 300-record limit. */
static bool test_bridge_unit_overflow(char* err, size_t err_size) {
  const int n = 320;
  ColonizeCol1Save save;
  col1_save_init(&save);
  save.head.map_size_x = 8;
  save.head.map_size_y = 8;
  save.head.unit_count = (uint16_t)n;
  save.head.difficulty = 2;
  save.player[0].control = 0;
  col1_save_stamp_head(&save.head);
  if (!col1_save_alloc_sections(&save, err, err_size)) {
    return false;
  }
  memset(save.map.tile, 0, save.map.tile_count);
  for (int i = 0; i < n; ++i) {
    save.unit[i].x = (uint8_t)(1 + i % 6);
    save.unit[i].y = (uint8_t)(1 + (i / 6) % 6);
    save.unit[i].nation_id = 1;
    save.unit[i].profession = UNITS_JOB_NONE;
    save.unit[i].transport_chain.prev_unit_idx = -1;
    save.unit[i].transport_chain.next_unit_idx = -1;
  }
  ColonizeUnitPool* units = calloc(2, sizeof(ColonizeUnitPool));
  ColonizeWorldMap map;
  memset(&map, 0, sizeof(map));
  ColonizeColonyPool colonies;
  colonies_init(&colonies);
  EuropeScreen europe;
  memset(&europe, 0, sizeof(europe));
  europe.cargo_count = 16;
  ColonizeCol1BridgeResult result;
  uint8_t* data = NULL;
  size_t size = 0;
  bool ok = units != NULL;
  for (int k = 0; ok && k < 2; ++k) {
    units_reset(&units[k]);
    units[k].type_count = 23;
    for (int t = 0; t < units[k].type_count; ++t) {
      units[k].types[t].movement = 1;
      units[k].types[t].domain = (t >= 13 && t <= 18) ? COLONIZE_UNIT_DOMAIN_SEA
                                                      : COLONIZE_UNIT_DOMAIN_LAND;
      units[k].types[t].cargo = (t >= 13 && t <= 18) ? 6 : 0;
    }
  }
  units_set_occupancy_map(NULL);
  ok = ok && col1_bridge_apply_w(
    &(ColonizeWorld){.units=&units[0], .colonies=&colonies, .map=&map, .col1=&save,
                     .col1_ok=true, .europe=&europe},
    &result, err, err_size
  ) && count_active(&units[0]) == n;
  ok = ok && col1_bridge_capture_w(
    &(ColonizeWorld){.units=&units[0], .colonies=&colonies, .map=&map, .col1=&save,
                     .col1_ok=true, .europe=&europe},
    1492, 0, 1, 0, 3, 3, 3, 3, -1, false, err, err_size
  ) && save.head.unit_count == n;
  ok = ok && col1_save_write_memory(&save, &data, &size, err, err_size) &&
       col1_save_read_memory(data, size, &save, err, err_size) && save.head.unit_count == n;
  ok = ok && col1_bridge_apply_w(
    &(ColonizeWorld){.units=&units[1], .colonies=&colonies, .map=&map, .col1=&save,
                     .col1_ok=true, .europe=&europe},
    &result, err, err_size
  ) && count_active(&units[1]) == n;
  if (!ok) {
    fprintf(stderr, "bridge unit overflow: %s (count %d / %d)\n", err,
            units ? count_active(&units[0]) : -1, units ? count_active(&units[1]) : -1);
  }
  free(data);
  free(units);
  col1_save_free(&save);
  map_free(&map);
  return ok;
}

/* DOS's order on a Europe lane tile (record indices, newest first): FUN_1427_005c
 * takes the first record on (xy, xy), FUN_1427_0002 follows +0x315c to the end,
 * and the dock / harbor painters (FUN_38fd_15aa / 0666) walk +0x315e back. */
static int dos_lane_walk(const ColonizeCol1Save* s, uint8_t xy, int* out, int max) {
  const int n = (int)s->head.unit_count;
  int top = -1;
  for (int i = 0; i < n && top < 0; ++i) {
    if (s->unit[i].x == xy && s->unit[i].y == xy) {
      top = i;
    }
  }
  for (int g = 0; top >= 0 && g < n; ++g) {
    const int nx = s->unit[top].transport_chain.next_unit_idx;
    if (nx < 0 || nx >= n) {
      break;
    }
    top = nx;
  }
  int k = 0;
  for (int u = top, g = 0; u >= 0 && u < n && g < n && k < max; ++g) {
    out[k++] = u;
    u = s->unit[u].transport_chain.prev_unit_idx;
  }
  return k;
}

/* The land records of a lane walk as (type, profession, boards) triples. */
static int dos_lane_dockers(const ColonizeCol1Save* s, uint8_t xy, int* out, int max) {
  int walk[1024];
  const int n = dos_lane_walk(s, xy, walk, 1024);
  int k = 0;
  for (int j = 0; j < n && k + 3 <= max; ++j) {
    const ColonizeCol1Unit* u = &s->unit[walk[j]];
    if (u->type >= 13 && u->type <= 18) {
      continue;
    }
    out[k++] = u->type;
    out[k++] = u->profession;
    out[k++] = u->orders == UNITS_ORDER_SENTRY;
  }
  return k / 3;
}

/*
 * port_bugs.md #1158: the dock round-trips through the save in the order DOS
 * draws it. Import reads the lane chain newest first and the board flag from
 * +0x314c; in session a row moves to the front and a new immigrant's mirror
 * lands at the pool's END for dock slot 0 (turn_colony's crosses path); the
 * capture must hand DOS that dock order on one chain with the harbor hull,
 * and a reload must show it again.
 */
static bool test_europe_dock_in_session_order(char* err, size_t err_size) {
  ColonizeCol1Save save;
  col1_save_init(&save);
  save.head.map_size_x = 8;
  save.head.map_size_y = 8;
  save.head.unit_count = 4;
  save.head.human_player = 0;
  save.player[0].control = 0;
  col1_save_stamp_head(&save.head);
  if (!col1_save_alloc_sections(&save, err, err_size)) {
    return false;
  }
  memset(save.map.tile, 0, save.map.tile_count);
  static const int k_prof[3] = {5, 8, 19};
  for (int i = 0; i < 4; ++i) {
    save.unit[i].x = EUROPE_PARK_XY;
    save.unit[i].y = EUROPE_PARK_XY;
    save.unit[i].nation_id = 0;
    save.unit[i].type = i == 3 ? 13 : 0;
    save.unit[i].profession = (uint8_t)(i == 3 ? 0 : k_prof[i]);
    save.unit[i].orders = (uint8_t)(i == 1 || i == 3 ? 0 : 1); /* record 1: "Don't board" */
  }
  /* DOS-shaped chain, root to newest: hull 3, then records 0, 1, 2. */
  const int8_t prev[4] = {3, 0, 1, -1};
  const int8_t next[4] = {1, 2, -1, 0};
  for (int i = 0; i < 4; ++i) {
    save.unit[i].transport_chain.prev_unit_idx = prev[i];
    save.unit[i].transport_chain.next_unit_idx = next[i];
  }
  static ColonizeUnitPool units[2];
  for (int k = 0; k < 2; ++k) {
    memset(&units[k], 0, sizeof(units[k]));
    units_reset(&units[k]);
    units[k].type_count = 23;
    for (int t = 0; t < units[k].type_count; ++t) {
      units[k].types[t].movement = 1;
      units[k].types[t].domain = t >= 13 && t <= 18 ? COLONIZE_UNIT_DOMAIN_SEA
                                                    : COLONIZE_UNIT_DOMAIN_LAND;
      units[k].types[t].cargo = t >= 13 && t <= 18 ? 6 : 0;
    }
  }
  units_set_occupancy_map(NULL);
  ColonizeWorldMap map;
  memset(&map, 0, sizeof(map));
  ColonizeColonyPool colonies;
  colonies_init(&colonies);
  static EuropeScreen europe[2];
  for (int k = 0; k < 2; ++k) {
    memset(&europe[k], 0, sizeof(europe[k]));
    static const int k_jobs[4] = {5, 8, 19, 6};
    static const char* const k_names[4] = {"A", "B", "C", "D"};
    for (int j = 0; j < 4; ++j) {
      europe[k].train[j].job_index = k_jobs[j];
      snprintf(europe[k].train[j].expert_name, sizeof(europe[k].train[j].expert_name), "%s", k_names[j]);
    }
    europe[k].train_count = 4;
  }
  ColonizeCol1BridgeResult result;
  bool ok = col1_bridge_apply_w(
    &(ColonizeWorld){.units=&units[0], .colonies=&colonies, .map=&map, .col1=&save,
                     .col1_ok=true, .europe=&europe[0]}, &result, err, err_size
  );
  EuropeScreen* eu = &europe[0];
  if (ok && (eu->dock_count != 3 || eu->dock[0].profession != 19 || eu->dock[1].profession != 8 ||
             eu->dock[2].profession != 5 || eu->dock[1].sentry || !eu->dock[0].sentry ||
             !eu->dock[2].sentry || eu->harbor_ships != 1 || eu->dock[0].mirror_unit_id <= 0)) {
    snprintf(err, err_size, "import: dock %d [%d %d %d] sentry %d%d%d harbor %d",
             eu->dock_count, eu->dock[0].profession, eu->dock[1].profession,
             eu->dock[2].profession, eu->dock[0].sentry, eu->dock[1].sentry, eu->dock[2].sentry,
             eu->harbor_ships);
    ok = false;
  }
  /* In session: "Move to front" on slot 2, then a new immigrant on slot 0. */
  ok = ok && europe_apply_dock_menu_row_ex(eu, &units[0], &save, 0, 2, EUROPE_ARM_ROW_TO_FRONT);
  if (ok) {
    EuropeDockImmigrant* d = europe_dock_insert_front(eu);
    snprintf(d->name, sizeof(d->name), "D");
    d->profession = 6;
    d->present = true;
    d->sentry = true;
    d->mirror_unit_id = europe_spawn_dock_mirror_unit(&units[0], 0, 6, 0, true, NULL);
    ok = d->mirror_unit_id > 0;
  }
  /* Dock now [6, 5, 19, 8(don't board)]. */
  ok = ok && col1_bridge_capture_w(
    &(ColonizeWorld){.units=&units[0], .colonies=&colonies, .map=&map, .col1=&save,
                     .col1_ok=true, .europe=eu},
    1492, 0, 1, 0, 0, 0, 0, 0, -1, true, err, err_size
  );
  static const int k_want[4][2] = {{6, 1}, {5, 1}, {19, 1}, {8, 0}};
  if (ok) {
    int seq[3 * 8];
    int walk[16];
    const int n = dos_lane_dockers(&save, EUROPE_PARK_XY, seq, 3 * 8);
    bool same = n == 4 && dos_lane_walk(&save, EUROPE_PARK_XY, walk, 16) == 5;
    for (int k = 0; same && k < 4; ++k) {
      same = seq[3 * k + 1] == k_want[k][0] && seq[3 * k + 2] == k_want[k][1];
    }
    if (!same) {
      snprintf(err, err_size, "capture: DOS sees %d dockers [%d %d %d %d]", n, seq[1], seq[4],
               seq[7], seq[10]);
      ok = false;
    }
  }
  ok = ok && col1_bridge_apply_w(
    &(ColonizeWorld){.units=&units[1], .colonies=&colonies, .map=&map, .col1=&save,
                     .col1_ok=true, .europe=&europe[1]}, &result, err, err_size
  );
  for (int k = 0; ok && k < 4; ++k) {
    if (europe[1].dock_count != 4 || europe[1].dock[k].profession != k_want[k][0] ||
        europe[1].dock[k].sentry != (k_want[k][1] != 0)) {
      snprintf(err, err_size, "reload: slot %d prof %d sentry %d", k,
               europe[1].dock[k].profession, europe[1].dock[k].sentry);
      ok = false;
    }
  }
  col1_save_free(&save);
  map_free(&map);
  return ok;
}

/* 1533->1534: two AI hulls share one Europe lane, and one carries a
 * passenger. FUN_1427_02ca links the two hull groups on that tile. */
static bool test_europe_lane_ship_chain(char* err, size_t err_size) {
  ColonizeCol1Save save;
  col1_save_init(&save);
  save.head.map_size_x = 8;
  save.head.map_size_y = 8;
  save.head.unit_count = 3;
  save.head.human_player = 0;
  save.player[0].control = 0;
  col1_save_stamp_head(&save.head);
  if (!col1_save_alloc_sections(&save, err, err_size)) return false;
  memset(save.map.tile, 0, save.map.tile_count);
  for (int i = 0; i < 3; ++i) {
    save.unit[i].x = 234;
    save.unit[i].y = 234;
    save.unit[i].nation_id = 2;
    save.unit[i].type = i == 2 ? 0 : 13;
    save.unit[i].profession = UNITS_JOB_NONE;
    save.unit[i].transport_chain.prev_unit_idx = -1;
    save.unit[i].transport_chain.next_unit_idx = -1;
  }
  /* Saved physical order is deliberately opposite record order. */
  save.unit[1].transport_chain.next_unit_idx = 0;
  save.unit[0].transport_chain.prev_unit_idx = 1;

  ColonizeUnitPool units;
  memset(&units, 0, sizeof(units));
  units_reset(&units);
  units.type_count = 23;
  for (int i = 0; i < units.type_count; ++i) {
    units.types[i].movement = 1;
    units.types[i].domain = i >= 13 && i <= 18 ? COLONIZE_UNIT_DOMAIN_SEA
                                               : COLONIZE_UNIT_DOMAIN_LAND;
    units.types[i].cargo = i >= 13 && i <= 18 ? 6 : 0;
  }
  units_set_occupancy_map(NULL);
  ColonizeWorldMap map;
  memset(&map, 0, sizeof(map));
  ColonizeColonyPool colonies;
  colonies_init(&colonies);
  EuropeScreen europe;
  memset(&europe, 0, sizeof(europe));
  ColonizeCol1BridgeResult result;
  bool ok = col1_bridge_apply_w(
    &(ColonizeWorld){.units=&units, .colonies=&colonies, .map=&map, .col1=&save,
                     .col1_ok=true, .europe=&europe}, &result, err, err_size
  );
  if (ok) {
    /* The AI boards a dock colonist after load, as in the campaign turn. */
    units_board_stacked_restore(&units, units.units[2].id, units.units[0].id);
    ok = col1_bridge_capture_w(
      &(ColonizeWorld){.units=&units, .colonies=&colonies, .map=&map, .col1=&save,
                       .col1_ok=true, .europe=&europe},
      1492, 0, 1, 0, 0, 0, 0, 0, -1, true, err, err_size
    );
  }
  if (ok && (save.head.unit_count != 3 ||
             save.unit[1].transport_chain.next_unit_idx != 2 ||
             save.unit[2].transport_chain.prev_unit_idx != 1 ||
             save.unit[2].transport_chain.next_unit_idx != 0 ||
             save.unit[0].transport_chain.prev_unit_idx != 2)) {
    snprintf(err, err_size, "Europe lane chain count=%u links=%d/%d %d/%d %d/%d",
             save.head.unit_count,
             save.unit[0].transport_chain.prev_unit_idx, save.unit[0].transport_chain.next_unit_idx,
             save.unit[1].transport_chain.prev_unit_idx, save.unit[1].transport_chain.next_unit_idx,
             save.unit[2].transport_chain.prev_unit_idx, save.unit[2].transport_chain.next_unit_idx);
    ok = false;
  }
  col1_save_free(&save);
  map_free(&map);
  return ok;
}

/* Europe-lane fixture: an 8x8 save with `n` blank records, human player 0,
 * and a 23-type pool whose types 13..18 are hulls. Static use only (the pool
 * is large). */
typedef struct {
  ColonizeCol1Save save;
  ColonizeUnitPool units;
  ColonizeWorldMap map;
  ColonizeColonyPool colonies;
  EuropeScreen europe;
} LaneFx;

static bool lane_fx_init(LaneFx* fx, int n, char* err, size_t err_size) {
  memset(fx, 0, sizeof(*fx));
  col1_save_init(&fx->save);
  fx->save.head.map_size_x = 8;
  fx->save.head.map_size_y = 8;
  fx->save.head.unit_count = (uint16_t)n;
  fx->save.head.human_player = 0;
  fx->save.player[0].control = 0;
  col1_save_stamp_head(&fx->save.head);
  if (!col1_save_alloc_sections(&fx->save, err, err_size)) {
    return false;
  }
  memset(fx->save.map.tile, 0, fx->save.map.tile_count);
  for (int i = 0; i < n; ++i) {
    fx->save.unit[i].profession = UNITS_JOB_NONE;
    fx->save.unit[i].transport_chain.prev_unit_idx = -1;
    fx->save.unit[i].transport_chain.next_unit_idx = -1;
  }
  units_reset(&fx->units);
  fx->units.type_count = 23;
  for (int t = 0; t < fx->units.type_count; ++t) {
    fx->units.types[t].movement = 1;
    fx->units.types[t].domain = (t >= 13 && t <= 18) ? COLONIZE_UNIT_DOMAIN_SEA
                                                     : COLONIZE_UNIT_DOMAIN_LAND;
    fx->units.types[t].cargo = (t >= 13 && t <= 18) ? 6 : 0;
  }
  units_set_occupancy_map(NULL);
  colonies_init(&fx->colonies);
  fx->europe.cargo_count = 16;
  return true;
}

static ColonizeWorld lane_fx_world(LaneFx* fx) {
  return (ColonizeWorld){.units = &fx->units, .colonies = &fx->colonies, .map = &fx->map,
                         .col1 = &fx->save, .col1_ok = true, .europe = &fx->europe};
}

static bool lane_fx_apply(LaneFx* fx, char* err, size_t err_size) {
  ColonizeCol1BridgeResult result;
  const ColonizeWorld w = lane_fx_world(fx);
  return col1_bridge_apply_w(&w, &result, err, err_size);
}

static void lane_fx_free(LaneFx* fx) {
  units_set_occupancy_map(NULL);
  col1_save_free(&fx->save);
  map_free(&fx->map);
}

/* A record on lane tile xy (x = y = xy), human nation 0. */
static void lane_fx_put(LaneFx* fx, int i, uint8_t xy, uint8_t type, uint8_t counter) {
  ColonizeCol1Unit* u = &fx->save.unit[i];
  u->x = xy;
  u->y = xy;
  u->type = type;
  u->nation_id = 0;
  u->col1_counter16 = counter;
  u->goto_x = 3;
  u->goto_y = 3;
}

/*
 * DOS-save 244+n hulls load in lane-chain order. FUN_1427_02ca (raw
 * 7478-7509) links each departing hull on top of the lane chain, so record 0
 * (the top) sailed last and record 1 (its +0x315e tail) first: expected[],
 * which runs in departure order, starts with record 1.
 */
static bool test_expected_lane_chain_order(char* err, size_t err_size) {
  static LaneFx fx;
  if (!lane_fx_init(&fx, 2, err, err_size)) {
    return false;
  }
  lane_fx_put(&fx, 0, 244, 13, 2);
  lane_fx_put(&fx, 1, 244, 14, 2);
  fx.save.unit[0].transport_chain.prev_unit_idx = 1;
  fx.save.unit[1].transport_chain.next_unit_idx = 0;
  bool ok = lane_fx_apply(&fx, err, err_size);
  if (ok && (fx.europe.expected_ships != 2 || fx.europe.expected[0].type_index != 14 ||
             fx.europe.expected[1].type_index != 13)) {
    snprintf(err, err_size, "expected lane: %d ships, types %d,%d (want 14,13)",
             fx.europe.expected_ships, fx.europe.expected[0].type_index,
             fx.europe.expected[1].type_index);
    ok = false;
  }
  lane_fx_free(&fx);
  return ok;
}

/*
 * A DOS save taken between FUN_48d3_06ba's hops at raw 77980 (244+n -> 240+n)
 * and raw 77979 (240+n -> 236+n) holds a hull on 240+n with its passenger
 * chained. It loads as Expected with turns 0 and the passenger aboard, ahead
 * of the 244+n hull, and docks at the next tick.
 */
static bool test_arriving_lane_import(char* err, size_t err_size) {
  static LaneFx fx;
  if (!lane_fx_init(&fx, 3, err, err_size)) {
    return false;
  }
  lane_fx_put(&fx, 0, 244, 13, 2);
  lane_fx_put(&fx, 1, 240, 0, 0);
  lane_fx_put(&fx, 2, 240, 15, 0);
  fx.save.unit[1].transport_chain.next_unit_idx = 2;
  fx.save.unit[2].transport_chain.prev_unit_idx = 1;
  bool ok = lane_fx_apply(&fx, err, err_size);
  const EuropeScreen* eu = &fx.europe;
  if (ok && (eu->expected_ships != 2 || eu->harbor_ships != 0 || eu->dock_count != 0 ||
             eu->expected[0].type_index != 15 || eu->expected[0].turns_left != 0 ||
             eu->expected[0].cargo_count != 1 || eu->expected[1].type_index != 13)) {
    snprintf(err, err_size,
             "arrival lane: expected %d harbor %d dock %d, [0] type %d turns %d pax %d",
             eu->expected_ships, eu->harbor_ships, eu->dock_count, eu->expected[0].type_index,
             eu->expected[0].turns_left, eu->expected[0].cargo_count);
    ok = false;
  }
  if (ok) {
    europe_tick_voyages(&fx.europe, &fx.units);
    if (eu->harbor_ships != 1 || eu->harbor[0].type_index != 15 || eu->expected_ships != 1) {
      snprintf(err, err_size, "arrival lane: after one tick harbor %d (type %d) expected %d",
               eu->harbor_ships, eu->harbor[0].type_index, eu->expected_ships);
      ok = false;
    }
  }
  lane_fx_free(&fx);
  return ok;
}

/* Apply `save` into fx's pool and Europe screen (fx->save is left alone). */
static bool lane_fx_apply_save(LaneFx* fx, ColonizeCol1Save* save, char* err, size_t err_size) {
  ColonizeCol1BridgeResult result;
  ColonizeWorld w = lane_fx_world(fx);
  w.col1 = save;
  return col1_bridge_apply_w(&w, &result, err, err_size);
}

static bool lane_fx_capture(LaneFx* fx, char* err, size_t err_size) {
  const ColonizeWorld w = lane_fx_world(fx);
  return col1_bridge_capture_w(&w, 1492, 0, 1, 0, 3, 3, 3, 3, -1, true, err, err_size);
}

/* Save record of the first hull of `type` (types are unique per test). */
static int lane_hull_rec(const ColonizeCol1Save* s, uint8_t type) {
  for (int i = 0; i < (int)s->head.unit_count; ++i) {
    if (s->unit[i].type == type) {
      return i;
    }
  }
  return -1;
}

/* Tick `fx`'s voyages `n` times; out[k] = harbor ships after tick k+1. */
static void lane_fx_ticks(LaneFx* fx, int n, int* out) {
  for (int k = 0; k < n; ++k) {
    europe_tick_voyages(&fx->europe, &fx->units);
    out[k] = fx->europe.harbor_ships;
  }
}

/*
 * Expected hulls dock on the DOS tick across a col1 save. FUN_48d3_03d0 (raw
 * 77761-77782) decrements a non-zero counter, then hops a hull whose counter
 * reads 0: a 244+n hull with counter c reaches 240+n on FUN_48d3_06ba pass
 * max(c,1) (raw 77980) and docks on the next one (raw 77979).
 * (a) DOS records 244+n counter 2 and counter 0 dock on ticks 3 and 2.
 * (b) The export writes the dock tick back: departed turns 2 (tick 3) =
 *     244+n/2, turns 2 (tick 2) = 244+n/1, turns 1 (tick 1) = 240+n/0.
 * (c) Re-imported, the three dock on ticks 1, 2, 3 as before the save.
 */
static bool test_expected_lane_dock_tick(char* err, size_t err_size) {
  static LaneFx fx;
  if (!lane_fx_init(&fx, 2, err, err_size)) {
    return false;
  }
  lane_fx_put(&fx, 0, 244, 13, 2);
  lane_fx_put(&fx, 1, 244, 14, 0);
  bool ok = lane_fx_apply(&fx, err, err_size);
  int docked[3] = {0, 0, 0};
  if (ok) {
    lane_fx_ticks(&fx, 3, docked);
    if (docked[0] != 0 || docked[1] != 1 || docked[2] != 2) {
      snprintf(err, err_size, "244+n import: harbor after ticks 1..3 = %d,%d,%d (want 0,1,2)",
               docked[0], docked[1], docked[2]);
      ok = false;
    }
  }
  lane_fx_free(&fx);
  if (!ok) {
    return false;
  }
  if (!lane_fx_init(&fx, 0, err, err_size) || !lane_fx_apply(&fx, err, err_size)) {
    lane_fx_free(&fx);
    return false;
  }
  const struct {
    uint8_t type;
    int turns;
    bool departed;
    uint8_t want_xy;
    uint8_t want_ctr;
  } k_ships[3] = {{13, 2, true, 244, 2}, {14, 2, false, 244, 1}, {15, 1, false, 240, 0}};
  for (int k = 0; k < 3; ++k) {
    EuropeHarborShip* s = &fx.europe.expected[k];
    memset(s, 0, sizeof(*s));
    s->type_index = k_ships[k].type;
    snprintf(s->name, sizeof(s->name), "Hull");
    s->turns_left = k_ships[k].turns;
    s->departed_this_turn = k_ships[k].departed;
    s->exit_x = 3;
    s->exit_y = 3;
  }
  fx.europe.expected_ships = 3;
  ok = lane_fx_capture(&fx, err, err_size);
  for (int k = 0; ok && k < 3; ++k) {
    const int rec = lane_hull_rec(&fx.save, k_ships[k].type);
    if (rec < 0 || fx.save.unit[rec].x != k_ships[k].want_xy ||
        fx.save.unit[rec].col1_counter16 != k_ships[k].want_ctr) {
      snprintf(err, err_size, "export type %u: lane %d counter %d (want %u/%u)",
               k_ships[k].type, rec < 0 ? -1 : fx.save.unit[rec].x,
               rec < 0 ? -1 : fx.save.unit[rec].col1_counter16, k_ships[k].want_xy,
               k_ships[k].want_ctr);
      ok = false;
    }
  }
  static LaneFx back;
  if (ok && (!lane_fx_init(&back, 0, err, err_size) ||
             !lane_fx_apply_save(&back, &fx.save, err, err_size))) {
    ok = false;
  }
  if (ok) {
    lane_fx_ticks(&back, 3, docked);
    if (back.europe.expected_ships + back.europe.harbor_ships != 3 || docked[0] != 1 ||
        docked[1] != 2 || docked[2] != 3) {
      snprintf(err, err_size, "round trip: harbor after ticks 1..3 = %d,%d,%d (want 1,2,3)",
               docked[0], docked[1], docked[2]);
      ok = false;
    }
  }
  lane_fx_free(&back);
  lane_fx_free(&fx);
  return ok;
}

/* turns_left of the Bound ship of `type`, -1 when it is not Bound. */
static int lane_bound_turns(const EuropeScreen* eu, int type) {
  for (int i = 0; i < eu->bound_ships; ++i) {
    if (eu->bound[i].type_index == type) {
      return eu->bound[i].turns_left;
    }
  }
  return -1;
}

/*
 * Bound hulls keep their landing tick across a col1 save. FUN_48d3_0346 drops
 * a departing hull on 232+n; FUN_48d3_06ba hops 228+n to the map (raw 77965)
 * before 232+n to 228+n (raw 77966), and FUN_48d3_03d0 (raw 77761-77782)
 * hops a hull once its counter reads 0, so a 232+n hull with counter c lands
 * on pass max(c,1)+1 and a 228+n hull with counter 0 or 1 on the next one.
 * (a) DOS records 232+n counter 2 and counter 0 load Bound, turns 3 and 2;
 *     so does a 232+n counter 0 hull with goto (0,0), which is only the
 *     legacy harbor shape on 228+n.
 * (b) The export: departed turns 2 (lands after tick 3) = 232+n/2, turns 2 =
 *     232+n/1, turns 1 = 228+n/1, turns 0 = 228+n/0.
 * (c) Re-imported, the four come back with turns 3, 2, 1, 1 (228+n counter 0
 *     and 1 both land on the next pass, port_bugs.md #1429).
 */
static bool test_bound_lane_save(char* err, size_t err_size) {
  static LaneFx fx;
  if (!lane_fx_init(&fx, 3, err, err_size)) {
    return false;
  }
  lane_fx_put(&fx, 0, 232, 13, 2);
  lane_fx_put(&fx, 1, 232, 14, 0);
  lane_fx_put(&fx, 2, 232, 15, 0);
  fx.save.unit[2].goto_x = 0;
  fx.save.unit[2].goto_y = 0;
  bool ok = lane_fx_apply(&fx, err, err_size);
  if (ok && (fx.europe.bound_ships != 3 || fx.europe.harbor_ships != 0 ||
             lane_bound_turns(&fx.europe, 13) != 3 || lane_bound_turns(&fx.europe, 14) != 2 ||
             lane_bound_turns(&fx.europe, 15) != 2)) {
    snprintf(err, err_size,
             "232+n import: bound %d harbor %d, turns %d,%d,%d (want 3, 0, 3,2,2)",
             fx.europe.bound_ships, fx.europe.harbor_ships, lane_bound_turns(&fx.europe, 13),
             lane_bound_turns(&fx.europe, 14), lane_bound_turns(&fx.europe, 15));
    ok = false;
  }
  lane_fx_free(&fx);
  if (!ok) {
    return false;
  }
  if (!lane_fx_init(&fx, 0, err, err_size) || !lane_fx_apply(&fx, err, err_size)) {
    lane_fx_free(&fx);
    return false;
  }
  const struct {
    uint8_t type;
    int turns;
    bool departed;
    uint8_t want_xy;
    uint8_t want_ctr;
    int want_back;
  } k_ships[4] = {{13, 2, true, 232, 2, 3},
                  {14, 2, false, 232, 1, 2},
                  {15, 1, false, 228, 1, 1},
                  {16, 0, false, 228, 0, 1}};
  for (int k = 0; k < 4; ++k) {
    EuropeHarborShip* s = &fx.europe.bound[k];
    memset(s, 0, sizeof(*s));
    s->type_index = k_ships[k].type;
    snprintf(s->name, sizeof(s->name), "Hull");
    s->turns_left = k_ships[k].turns;
    s->departed_this_turn = k_ships[k].departed;
    s->exit_x = 3;
    s->exit_y = 3;
  }
  fx.europe.bound_ships = 4;
  ok = lane_fx_capture(&fx, err, err_size);
  for (int k = 0; ok && k < 4; ++k) {
    const int rec = lane_hull_rec(&fx.save, k_ships[k].type);
    if (rec < 0 || fx.save.unit[rec].x != k_ships[k].want_xy ||
        fx.save.unit[rec].col1_counter16 != k_ships[k].want_ctr) {
      snprintf(err, err_size, "bound export type %u: lane %d counter %d (want %u/%u)",
               k_ships[k].type, rec < 0 ? -1 : fx.save.unit[rec].x,
               rec < 0 ? -1 : fx.save.unit[rec].col1_counter16, k_ships[k].want_xy,
               k_ships[k].want_ctr);
      ok = false;
    }
  }
  static LaneFx back;
  if (ok && (!lane_fx_init(&back, 0, err, err_size) ||
             !lane_fx_apply_save(&back, &fx.save, err, err_size))) {
    ok = false;
  }
  for (int k = 0; ok && k < 4; ++k) {
    if (lane_bound_turns(&back.europe, k_ships[k].type) != k_ships[k].want_back) {
      snprintf(err, err_size, "bound round trip type %u: turns %d (want %d)", k_ships[k].type,
               lane_bound_turns(&back.europe, k_ships[k].type), k_ships[k].want_back);
      ok = false;
    }
  }
  lane_fx_free(&back);
  lane_fx_free(&fx);
  return ok;
}

/*
 * A Bound hull with turns_left 0 and no exit tile saves as 228+n counter 1,
 * not 228+n counter 0 with goto (0,0), which the import files as a legacy
 * docked ship. FUN_48d3_03d0 (raw 77772-77777) decrements counter 1 before
 * its hop test, so DOS lands it on the same pass as counter 0.
 */
static bool test_bound_no_exit_save(char* err, size_t err_size) {
  static LaneFx fx;
  if (!lane_fx_init(&fx, 0, err, err_size) || !lane_fx_apply(&fx, err, err_size)) {
    lane_fx_free(&fx);
    return false;
  }
  EuropeHarborShip* s = &fx.europe.bound[0];
  memset(s, 0, sizeof(*s));
  s->type_index = 13;
  snprintf(s->name, sizeof(s->name), "Hull");
  fx.europe.bound_ships = 1;
  bool ok = lane_fx_capture(&fx, err, err_size);
  const int rec = ok ? lane_hull_rec(&fx.save, 13) : -1;
  if (ok && (rec < 0 || fx.save.unit[rec].x != 228 || fx.save.unit[rec].col1_counter16 != 1)) {
    snprintf(err, err_size, "no-exit export: lane %d counter %d (want 228/1)",
             rec < 0 ? -1 : fx.save.unit[rec].x, rec < 0 ? -1 : fx.save.unit[rec].col1_counter16);
    ok = false;
  }
  static LaneFx back;
  if (ok && (!lane_fx_init(&back, 0, err, err_size) ||
             !lane_fx_apply_save(&back, &fx.save, err, err_size))) {
    ok = false;
  }
  if (ok && (back.europe.bound_ships != 1 || back.europe.harbor_ships != 0 ||
             back.europe.bound[0].turns_left != 1)) {
    snprintf(err, err_size, "no-exit round trip: bound %d harbor %d turns %d (want 1, 0, 1)",
             back.europe.bound_ships, back.europe.harbor_ships,
             back.europe.bound_ships > 0 ? back.europe.bound[0].turns_left : -1);
    ok = false;
  }
  lane_fx_free(&back);
  lane_fx_free(&fx);
  return ok;
}

/* DOS keeps +0x3148 0x40 on the hull record whatever lane it is on (no write
 * clears it; only FUN_1427_06b4's creation zero, raw 7728), so royal_gift
 * must survive capture + apply in harbor, Expected and Bound. */
static bool test_royal_gift_lanes_roundtrip(char* err, size_t err_size) {
  ColonizeCol1Save save;
  col1_save_init(&save);
  save.head.map_size_x = 8;
  save.head.map_size_y = 8;
  save.head.unit_count = 0;
  save.head.human_player = 0;
  save.player[0].control = 0;
  col1_save_stamp_head(&save.head);
  if (!col1_save_alloc_sections(&save, err, err_size)) {
    return false;
  }
  memset(save.map.tile, 0, save.map.tile_count);
  static ColonizeUnitPool units; /* ~0.8 MB each: off the stack */
  memset(&units, 0, sizeof(units));
  units_reset(&units);
  units.type_count = 23;
  for (int t = 0; t < units.type_count; ++t) {
    units.types[t].movement = 1;
    units.types[t].domain = (t >= 13 && t <= 18) ? COLONIZE_UNIT_DOMAIN_SEA
                                                 : COLONIZE_UNIT_DOMAIN_LAND;
    units.types[t].cargo = (t >= 13 && t <= 18) ? 6 : 0;
  }
  units_set_occupancy_map(NULL);
  ColonizeWorldMap map;
  memset(&map, 0, sizeof(map));
  ColonizeColonyPool colonies;
  colonies_init(&colonies);
  static EuropeScreen europe;
  memset(&europe, 0, sizeof(europe));
  europe.cargo_count = 16;
  ColonizeCol1BridgeResult result;
  bool ok = col1_bridge_apply_w(
    &(ColonizeWorld){.units=&units, .colonies=&colonies, .map=&map, .col1=&save,
                     .col1_ok=true, .europe=&europe},
    &result, err, err_size
  );
  EuropeHarborShip* lists[3] = {europe.harbor, europe.expected, europe.bound};
  for (int l = 0; ok && l < 3; ++l) {
    EuropeHarborShip* s = &lists[l][0];
    memset(s, 0, sizeof(*s));
    s->type_index = 17; /* Frigate */
    snprintf(s->name, sizeof(s->name), "Frigate");
    s->turns_left = l == 0 ? 0 : 2;
    s->exit_x = 3;
    s->exit_y = 3;
    s->royal_gift = true;
  }
  europe.harbor_ships = europe.expected_ships = europe.bound_ships = 1;
  europe.bound_nation = 0;
  ok = ok && col1_bridge_capture_w(
    &(ColonizeWorld){.units=&units, .colonies=&colonies, .map=&map, .col1=&save,
                     .col1_ok=true, .europe=&europe},
    1492, 0, 1, 0, 3, 3, 3, 3, -1, true, err, err_size
  );
  int flagged = 0;
  for (int i = 0; ok && i < (int)save.head.unit_count; ++i) {
    flagged += save.unit[i].bound_in_transit ? 1 : 0;
  }
  if (ok && flagged != 3) {
    snprintf(err, err_size, "royal gift: capture flagged %d lane hulls (want 3)", flagged);
    ok = false;
  }
  static ColonizeUnitPool reloaded;
  memset(&reloaded, 0, sizeof(reloaded));
  units_reset(&reloaded);
  reloaded.type_count = units.type_count;
  memcpy(reloaded.types, units.types, sizeof(reloaded.types));
  ColonizeWorldMap map2;
  memset(&map2, 0, sizeof(map2));
  ColonizeColonyPool colonies2;
  colonies_init(&colonies2);
  static EuropeScreen europe2;
  memset(&europe2, 0, sizeof(europe2));
  europe2.cargo_count = 16;
  ok = ok && col1_bridge_apply_w(
    &(ColonizeWorld){.units=&reloaded, .colonies=&colonies2, .map=&map2, .col1=&save,
                     .col1_ok=true, .europe=&europe2},
    &result, err, err_size
  );
  if (ok && (europe2.harbor_ships != 1 || europe2.expected_ships != 1 ||
             europe2.bound_ships != 1 || !europe2.harbor[0].royal_gift ||
             !europe2.expected[0].royal_gift || !europe2.bound[0].royal_gift)) {
    snprintf(err, err_size, "royal gift: reload harbor %d/%d expected %d/%d bound %d/%d",
             europe2.harbor_ships, europe2.harbor[0].royal_gift, europe2.expected_ships,
             europe2.expected[0].royal_gift, europe2.bound_ships, europe2.bound[0].royal_gift);
    ok = false;
  }
  units_set_occupancy_map(NULL);
  col1_save_free(&save);
  map_free(&map);
  map_free(&map2);
  return ok;
}

/* port_bugs.md #1107 seam: col1_bridge_apply_w / capture_w stages called directly
 * through col1_bridge_internal.h — abort status, ctx-owned maps, write-back. */
static bool test_bridge_stage_seams(char* err, size_t err_size) {
  ColonizeCol1Save save;
  col1_save_init(&save);
  save.head.map_size_x = 8;
  save.head.map_size_y = 8;
  save.head.unit_count = 1;
  save.head.year = 1555;
  col1_save_stamp_head(&save.head);
  if (!col1_save_alloc_sections(&save, err, err_size)) {
    return false;
  }
  memset(save.map.tile, T_OCEAN, save.map.tile_count);
  ColonizeUnitPool units;
  memset(&units, 0, sizeof(units));
  units_reset(&units);
  ColonizeWorldMap map;
  memset(&map, 0, sizeof(map));
  ColonizeColonyPool colonies;
  colonies_init(&colonies);
  bool ok = true;

  /* Apply: head aborts on bad args, then head / units_reset / active_unit. */
  char stage_err[64] = "";
  Col1ApplyCtx bad_apply = {.err = stage_err, .err_size = sizeof(stage_err)};
  if (col1_bridge_apply_head(&bad_apply) != COL1_STAGE_ABORT || stage_err[0] == '\0') {
    snprintf(err, err_size, "apply_head did not abort on bad args");
    ok = false;
  }
  Col1ApplyCtx a = {.save = &save, .map = &map, .units = &units, .colonies = &colonies,
                    .err = err, .err_size = err_size};
  if (ok && (col1_bridge_apply_head(&a) != COL1_STAGE_OK || a.local.year != 1555 ||
             map.width != 8)) {
    snprintf(err, err_size, "apply_head year %u map %d", a.local.year, map.width);
    ok = false;
  }
  if (ok && (col1_bridge_apply_units_reset(&a) != COL1_STAGE_OK || !a.id_by_index ||
             a.id_by_index[0] != -1 || !a.consumed)) {
    snprintf(err, err_size, "apply_units_reset left no ctx index maps");
    ok = false;
  }
  if (ok) {
    col1_bridge_apply_active_unit(&a);
    if (a.id_by_index || a.consumed) {
      snprintf(err, err_size, "apply_active_unit kept freed maps in ctx");
      ok = false;
    }
  }

  /* Capture: head aborts on bad args, and writes the clamped nation back. */
  Col1CaptureCtx bad_cap = {.err = stage_err, .err_size = sizeof(stage_err)};
  if (ok && col1_bridge_capture_head(&bad_cap) != COL1_STAGE_ABORT) {
    snprintf(err, err_size, "capture_head did not abort on bad args");
    ok = false;
  }
  Col1CaptureCtx c = {.save = &save, .map = &map, .units = &units, .colonies = &colonies,
                      .err = err, .err_size = err_size, .year = 1556, .human_nation = 9};
  if (ok && (col1_bridge_capture_head(&c) != COL1_STAGE_OK || c.human_nation != 0 ||
             save.head.human_player != 0 || save.head.year != 1556)) {
    snprintf(err, err_size, "capture_head nation %d human_player %u year %u", c.human_nation,
             save.head.human_player, save.head.year);
    ok = false;
  }
  units_set_occupancy_map(NULL);
  col1_save_free(&save);
  map_free(&map);
  return ok;
}

/* A blank census window is filled at capture (FUN_4962_0018 walk); the human's
 * Europe side (here a harbor Caravel) counts as in the live census. */
static bool test_blank_census_counts_europe_side(char* err, size_t err_size) {
  static ColonizeCol1Save save;
  col1_save_init(&save);
  save.head.map_size_x = 8;
  save.head.map_size_y = 8;
  save.player[0].control = 0;
  col1_save_stamp_head(&save.head);
  if (!col1_save_alloc_sections(&save, err, err_size)) {
    return false;
  }
  memset(save.map.tile, T_OCEAN, save.map.tile_count);
  static ColonizeUnitPool units;
  memset(&units, 0, sizeof(units));
  units_reset(&units);
  units.type_count = 14;
  units.types[13].kind_plus1 = (int)UNITS_KIND_CARAVEL + 1;
  units.types[13].domain = COLONIZE_UNIT_DOMAIN_SEA;
  units.types[13].cargo = 2;
  ColonizeWorldMap map;
  memset(&map, 0, sizeof(map));
  ColonizeColonyPool colonies;
  colonies_init(&colonies);
  static EuropeScreen eu;
  memset(&eu, 0, sizeof(eu));
  eu.bound_nation = 0;
  eu.harbor[0].type_index = 13;
  eu.harbor_ships = 1;
  bool ok = true;
  Col1ApplyCtx a = {.save = &save, .map = &map, .units = &units, .colonies = &colonies,
                    .err = err, .err_size = err_size};
  if (col1_bridge_apply_head(&a) != COL1_STAGE_OK) {
    ok = false;
  }
  Col1CaptureCtx c = {.save = &save, .map = &map, .units = &units, .colonies = &colonies,
                      .europe = &eu, .err = err, .err_size = err_size};
  if (ok) {
    col1_bridge_capture_occupancy(&c);
    if (save.stuff.ship_counts[0] != 1 || save.stuff.unit_type_counts[0][13] != 1) {
      snprintf(err, err_size, "blank census: ships %u caravels %u (want 1/1)",
               (unsigned)save.stuff.ship_counts[0], (unsigned)save.stuff.unit_type_counts[0][13]);
      ok = false;
    }
  }
  units_set_occupancy_map(NULL);
  col1_save_free(&save);
  map_free(&map);
  return ok;
}

/* dos_bugs.md DB-78: the human's tax byte loads into the Europe mirror signed
 * (200 -> -56) or, with mods.tax_unsigned, unsigned, and the capture writes the
 * same byte back in both modes (it used to clamp to 0..99). */
static bool test_tax_byte_round_trip(char* err, size_t err_size) {
  for (int fixed = 0; fixed < 2; ++fixed) {
    static ColonizeCol1Save save;
    col1_save_init(&save);
    save.head.human_player = 0;
    save.player[0].control = 0;
    save.nation[0].tax_rate = 200;
    static EuropeScreen eu;
    memset(&eu, 0, sizeof(eu));
    const uint32_t mods_saved = mods_campaign_mask();
    dos_buggy_behavior_set(!fixed);
    mods_campaign_set(fixed ? mods_saved | 1u << MOD_TAX_UNSIGNED : mods_saved);
    Col1ApplyCtx a = {.save = &save, .europe = &eu, .err = err, .err_size = err_size};
    a.local.human_nation = 0;
    col1_bridge_apply_europe_nation(&a);
    const int mirror = eu.tax_percent;
    save.nation[0].tax_rate = 0;
    Col1CaptureCtx c = {.save = &save, .europe = &eu, .err = err, .err_size = err_size,
                        .human_nation = 0};
    col1_bridge_capture_nation_europe(&c);
    mods_campaign_set(mods_saved);
    dos_buggy_behavior_set(true);
    if (mirror != (fixed ? 200 : -56) || save.nation[0].tax_rate != 200) {
      snprintf(err, err_size, "%s: mirror %d byte %u (want %d 200)", fixed ? "fixed" : "DOS",
               mirror, (unsigned)save.nation[0].tax_rate, fixed ? 200 : -56);
      return false;
    }
  }
  return true;
}

static bool test_imported_tile_chain_order(char* err, size_t err_size) {
  ColonizeCol1Save save;
  col1_save_init(&save);
  save.head.map_size_x = 8;
  save.head.map_size_y = 8;
  save.head.unit_count = 2;
  save.head.difficulty = 2;
  save.head.human_player = 0;
  save.player[0].control = 0;
  col1_save_stamp_head(&save.head);
  if (!col1_save_alloc_sections(&save, err, err_size)) {
    return false;
  }
  memset(save.map.tile, 0, save.map.tile_count);
  save.unit[0].x = 3;
  save.unit[0].y = 3;
  save.unit[0].type = 0;
  save.unit[0].nation_id = 1; /* low-slot mover */
  save.unit[0].profession = UNITS_JOB_NONE;
  save.unit[0].transport_chain.prev_unit_idx = -1;
  save.unit[0].transport_chain.next_unit_idx = -1;
  save.unit[1].x = 4;
  save.unit[1].y = 3;
  save.unit[1].type = 1;
  save.unit[1].nation_id = 1; /* destination occupant, newer pool slot */
  save.unit[1].profession = UNITS_JOB_NONE;
  save.unit[1].transport_chain.prev_unit_idx = -1;
  save.unit[1].transport_chain.next_unit_idx = -1;

  static ColonizeUnitPool units; /* ~0.8 MB: off the stack */
  memset(&units, 0, sizeof(units));
  units_reset(&units);
  units.type_count = 23;
  for (int t = 0; t < units.type_count; ++t) {
    units.types[t].movement = 1;
    units.types[t].domain = (t >= 13 && t <= 18) ? COLONIZE_UNIT_DOMAIN_SEA
                                                 : COLONIZE_UNIT_DOMAIN_LAND;
    units.types[t].cargo = (t >= 13 && t <= 18) ? 6 : 0;
  }
  units_set_occupancy_map(NULL);

  ColonizeWorldMap map;
  memset(&map, 0, sizeof(map));
  static ColonizeColonyPool colonies;
  colonies_init(&colonies);
  static EuropeScreen europe;
  memset(&europe, 0, sizeof(europe));
  europe.cargo_count = 16;
  ColonizeCol1BridgeResult result;
  if (!col1_bridge_apply_w(
        &(ColonizeWorld){.units=&units, .colonies=&colonies, .map=&map, .col1=&save,
                         .col1_ok=true, .europe=&europe},
        &result, err, err_size
      )) {
    col1_save_free(&save);
    map_free(&map);
    return false;
  }
  const int mover_id = units.units[0].id;
  const int target_id = units.units[1].id;
  if (units_tile_head_id_at(&units, 4, 3) != target_id) {
    snprintf(err, err_size, "imported destination should begin with its sole occupant");
    col1_save_free(&save);
    map_free(&map);
    return false;
  }
  if (!units_try_move_w(
        &(ColonizeWorld){.units=&units, .map=&map}, mover_id, 4, 3
      )) {
    snprintf(err, err_size, "low-slot unit failed to join destination stack");
    col1_save_free(&save);
    map_free(&map);
    return false;
  }
  ColonizeUnit* mover = units_get(&units, mover_id);
  ColonizeUnit* target = units_get(&units, target_id);
  if (mover) {
    units_set_nation(mover, 2);
  }
  mover = units_get(&units, mover_id);
  if (units_tile_head_id_at(&units, 4, 3) != mover_id || !mover || !target ||
      mover->nation_id != 2 || target->nation_id != 1 ||
      mover->tile_stack_order <= target->tile_stack_order) {
    snprintf(err, err_size, "later mixed-nation arrival should head despite lower pool slot");
    col1_save_free(&save);
    map_free(&map);
    return false;
  }
  if (!col1_bridge_capture_w(
        &(ColonizeWorld){.units=&units, .colonies=&colonies, .map=&map, .col1=&save,
                         .col1_ok=true, .europe=&europe},
        1492, 0, 1, 0, 3, 3, 3, 3, -1, false, err, err_size
      )) {
    col1_save_free(&save);
    map_free(&map);
    return false;
  }
  if (save.head.unit_count != 2 || save.unit[0].x != 4 || save.unit[1].x != 4 ||
      save.unit[1].transport_chain.next_unit_idx != 0 ||
      save.unit[0].transport_chain.prev_unit_idx != 1) {
    snprintf(err, err_size, "capture should put the lower-slot later arrival at chain tail");
    col1_save_free(&save);
    map_free(&map);
    return false;
  }

  ColonizeUnitPool reloaded;
  memset(&reloaded, 0, sizeof(reloaded));
  units_reset(&reloaded);
  reloaded.type_count = units.type_count;
  memcpy(reloaded.types, units.types, sizeof(reloaded.types));
  ColonizeWorldMap map2;
  memset(&map2, 0, sizeof(map2));
  ColonizeColonyPool colonies2;
  colonies_init(&colonies2);
  EuropeScreen europe2;
  memset(&europe2, 0, sizeof(europe2));
  europe2.cargo_count = 16;
  if (!col1_bridge_apply_w(
        &(ColonizeWorld){.units=&reloaded, .colonies=&colonies2, .map=&map2, .col1=&save,
                         .col1_ok=true, .europe=&europe2},
        &result, err, err_size
      )) {
    col1_save_free(&save);
    map_free(&map);
    map_free(&map2);
    return false;
  }
  const int reloaded_head = units_tile_head_id_at(&reloaded, 4, 3);
  const ColonizeUnit* roundtrip_head = units_get_const(&reloaded, reloaded_head);
  if (!roundtrip_head || roundtrip_head->nation_id != 2) {
    snprintf(err, err_size, "save/load should preserve the moved unit as mixed-stack head");
    col1_save_free(&save);
    map_free(&map);
    map_free(&map2);
    return false;
  }
  units_set_occupancy_map(NULL);
  col1_save_free(&save);
  map_free(&map);
  map_free(&map2);
  return true;
}

/*
 * Every ColonizeUnitPool (~0.8 MB) and EuropeScreen (~0.9 MB) below is static:
 * an unoptimised build gives each block-scoped local its own slot, and main
 * holds dozens of them (45 MB, past the default 8 MB stack). Each one is
 * memset before use, so static storage changes nothing in a loop body either.
 */
int main(void) {
  {
    const int gate = tr_single_flow_gate("col1_save");
    if (gate >= 0) {
      return gate;
    }
  }
  diag_init(0, NULL);

  char err[256];
  if (!col1_save_check_layout(err, sizeof(err))) {
    fprintf(stderr, "layout check failed: %s\n", err);
    return 1;
  }
  fprintf(stderr, "col1 layout sizes ok\n");

  if (!test_port_ext(err, sizeof(err))) {
    return 1;
  }
  if (!test_colony_overflow(err, sizeof(err))) {
    return 1;
  }
  if (!test_route_overflow(err, sizeof(err))) {
    return 1;
  }
  if (!test_unit_overflow(err, sizeof(err))) {
    return 1;
  }
  if (!test_bridge_unit_overflow(err, sizeof(err))) {
    return 1;
  }
  if (!test_import_overfull_ship_keeps_passenger(err, sizeof(err))) {
    fprintf(stderr, "over-full ship passenger import: %s\n", err);
    return 1;
  }
  fprintf(stderr, "Col1 over-full ship keeps its chained passenger ok\n");
  /* The occ 19 import and most later checks load COLONIZE/NAMES.TXT. */
  if (!test_names_txt()) {
    fprintf(stderr, "COLONIZE/NAMES.TXT missing: skipping the data-backed checks\n");
    return TR_SKIP;
  }
  if (!test_import_occ19_stays_idle(err, sizeof(err))) {
    fprintf(stderr, "occ 19 import: %s\n", err);
    return 1;
  }
  fprintf(stderr, "Col1 occ 19 colonist stays idle (#1557) ok\n");
  if (!test_import_hull_head_chain_order(err, sizeof(err))) {
    fprintf(stderr, "hull-at-head chain order: %s\n", err);
    return 1;
  }
  if (!test_import_two_hull_lane_chain(err, sizeof(err))) {
    fprintf(stderr, "two-hull lane chain: %s\n", err);
    return 1;
  }
  if (!test_import_passengers_in_chain_order(err, sizeof(err))) {
    fprintf(stderr, "passenger chain order: %s\n", err);
    return 1;
  }
  if (!test_legacy_ppln_keeps_pioneer_plan(err, sizeof(err))) {
    fprintf(stderr, "legacy PPLN mods: %s\n", err);
    return 1;
  }
  if (!test_colony_borders_save_record(err, sizeof(err))) {
    fprintf(stderr, "colony_borders save record: %s\n", err);
    return 1;
  }
  if (!test_bridge_stage_seams(err, sizeof(err))) {
    fprintf(stderr, "bridge stage seams: %s\n", err);
    return 1;
  }
  fprintf(stderr, "Col1 bridge apply/capture stage seams ok\n");
  if (!test_blank_census_counts_europe_side(err, sizeof(err))) {
    fprintf(stderr, "blank census europe: %s\n", err);
    return 1;
  }
  if (!test_tax_byte_round_trip(err, sizeof(err))) {
    fprintf(stderr, "tax byte round trip: %s\n", err);
    return 1;
  }
  if (!test_imported_tile_chain_order(err, sizeof(err))) {
    fprintf(stderr, "tile-chain order: %s\n", err);
    return 1;
  }
  if (!test_royal_gift_lanes_roundtrip(err, sizeof(err))) {
    fprintf(stderr, "royal gift lanes: %s\n", err);
    return 1;
  }
  if (!test_europe_lane_ship_chain(err, sizeof(err))) {
    fprintf(stderr, "Europe lane chain: %s\n", err);
    return 1;
  }
  if (!test_expected_lane_chain_order(err, sizeof(err))) {
    fprintf(stderr, "Expected lane order: %s\n", err);
    return 1;
  }
  if (!test_arriving_lane_import(err, sizeof(err))) {
    fprintf(stderr, "arrival lane import: %s\n", err);
    return 1;
  }
  if (!test_expected_lane_dock_tick(err, sizeof(err))) {
    fprintf(stderr, "Expected lane dock tick: %s\n", err);
    return 1;
  }
  if (!test_bound_lane_save(err, sizeof(err))) {
    fprintf(stderr, "Bound lane save: %s\n", err);
    return 1;
  }
  if (!test_bound_no_exit_save(err, sizeof(err))) {
    fprintf(stderr, "Bound no-exit save: %s\n", err);
    return 1;
  }
  if (!test_europe_dock_in_session_order(err, sizeof(err))) {
    fprintf(stderr, "Europe dock order: %s\n", err);
    return 1;
  }
  fprintf(stderr, "Col1 tile-chain arrival order import/export ok\n");

  ColonizeCol1Save save;
  if (!build_synthetic(&save, err, sizeof(err))) {
    fprintf(stderr, "build_synthetic failed: %s\n", err);
    return 1;
  }

  const size_t expect = col1_save_expected_size(&save);
  fprintf(
    stderr,
    "synthetic size=%zu (colonies=%u units=%u tribes=%u)\n",
    expect,
    save.head.colony_count,
    save.head.unit_count,
    save.head.tribe_count
  );

  uint8_t* blob = NULL;
  size_t blob_size = 0;
  if (!col1_save_write_memory(&save, &blob, &blob_size, err, sizeof(err))) {
    fprintf(stderr, "write_memory failed: %s\n", err);
    col1_save_free(&save);
    return 1;
  }
  if (blob_size != expect) {
    fprintf(stderr, "blob size %zu != expect %zu\n", blob_size, expect);
    free(blob);
    col1_save_free(&save);
    return 1;
  }

  /* Round-trip via file */
  const char* path = "./test-saves-col1/COLONY00.SAV";
  {
    /* ensure dir */
    (void)!system("mkdir -p ./test-saves-col1");
  }
  if (!col1_save_write_file(path, &save, err, sizeof(err))) {
    fprintf(stderr, "write_file failed: %s\n", err);
    free(blob);
    col1_save_free(&save);
    return 1;
  }

  ColonizeCol1Save loaded;
  col1_save_init(&loaded);
  if (!col1_save_read_file(path, &loaded, err, sizeof(err))) {
    fprintf(stderr, "read_file failed: %s\n", err);
    free(blob);
    col1_save_free(&save);
    return 1;
  }

  uint8_t* blob2 = NULL;
  size_t blob2_size = 0;
  if (!col1_save_write_memory(&loaded, &blob2, &blob2_size, err, sizeof(err))) {
    fprintf(stderr, "re-encode failed: %s\n", err);
    free(blob);
    col1_save_free(&save);
    col1_save_free(&loaded);
    return 1;
  }

  if (blob2_size != blob_size || memcmp(blob, blob2, blob_size) != 0) {
    fprintf(stderr, "byte-identical round-trip FAILED (%zu vs %zu)\n", blob_size, blob2_size);
    if (blob2_size == blob_size) {
      for (size_t i = 0; i < blob_size; ++i) {
        if (blob[i] != blob2[i]) {
          fprintf(stderr, "first diff at offset %zu: %02x vs %02x\n", i, blob[i], blob2[i]);
          break;
        }
      }
    }
    free(blob);
    free(blob2);
    col1_save_free(&save);
    col1_save_free(&loaded);
    return 1;
  }

  if (strcmp(loaded.colony[0].name, "Jamestown") != 0 || loaded.colony[0].stock[0] != 200) {
    fprintf(stderr, "colony fields not preserved\n");
    free(blob);
    free(blob2);
    col1_save_free(&save);
    col1_save_free(&loaded);
    return 1;
  }

  /* Memory path round-trip */
  ColonizeCol1Save mem;
  col1_save_init(&mem);
  if (!col1_save_read_memory(blob, blob_size, &mem, err, sizeof(err))) {
    fprintf(stderr, "read_memory failed: %s\n", err);
    free(blob);
    free(blob2);
    col1_save_free(&save);
    col1_save_free(&loaded);
    return 1;
  }

  fprintf(stderr, "col1 save round-trip ok (%zu bytes)\n", blob_size);
  free(blob);
  free(blob2);
  col1_save_free(&save);
  col1_save_free(&loaded);
  col1_save_free(&mem);

  /* Fixture Col1 saves: byte-identical round-trip (+ bridge apply for samples). */
  typedef struct {
    const char* path;
    bool expect_starter_gold; /* early COLONY00/01 gold==1000 */
    bool validate_mapping; /* mapped-field + occupancy checks */
    bool byte_identical; /* read→encode→memcmp; false = read-only smoke */
  } Col1Fixture;
  static const Col1Fixture k_fixtures[] = {
    {"original_saves/COLONY00.SAV", true, true, true},
    {"original_saves/COLONY01.SAV", true, true, true},
    /* Lategame + TURN byte_identical promoted true 2026-08-24 (W1.5):
     * confirmed via full-range diff (not just first-byte) that every
     * fixture below round-trips byte-for-byte on this HEAD. The drift
     * once documented here was fixed same-day by 753662d "Fix FF + I
     * work" (2026-08-22), which stashes/restores nation.unknown21_pad
     * (FF_POOL_STASH_MARKER) alongside liberty_bells_last_turn on
     * save write; docs/savegame.md + docs/save_format_map.md just
     * never got the "still drifting" language removed. See
     * docs/save_format_map.md and docs/port_plan.md W1.5. */
    {"original_saves/valid-lategame-saves/COLONY00.SAV", false, true, true},
    {"original_saves/valid-lategame-saves/COLONY01.SAV", false, true, true},
    {"original_saves/valid-lategame-saves/COLONY02.SAV", false, true, true},
    {"original_saves/valid-lategame-saves/COLONY03.SAV", false, true, true},
    {"original_saves/valid-lategame-saves/COLONY04.SAV", false, true, true},
    {"original_saves/valid-lategame-saves/COLONY05.SAV", false, true, true},
    {"original_saves/valid-lategame-saves/COLONY06.SAV", false, true, true},
    {"original_saves/valid-lategame-saves/COLONY07.SAV", false, true, true},
    {"original_saves/valid-lategame-saves/COLONY08.SAV", false, true, true},
    {"original_saves/valid-lategame-saves/COLONY10.SAV", false, true, true},
    /* Dutch + French campaign sets (added 2026-09-03): original DOS saves.
     * dutch-campaign COLONY00-08/10 are byte-identical duplicates of the
     * valid-lategame-saves fixtures above, so only the one new file (the
     * early-game COLONY09) is listed here. */
    {"original_saves/dutch-campaign/COLONY09.SAV", false, true, true},
    {"original_saves/french-campaign/COLONY00.SAV", false, true, true},
    {"original_saves/french-campaign/COLONY01.SAV", false, true, true},
    {"original_saves/french-campaign/COLONY02.SAV", false, true, true},
    {"original_saves/french-campaign/COLONY03.SAV", false, true, true},
    {"original_saves/french-campaign/COLONY04.SAV", false, true, true},
    {"original_saves/french-campaign/COLONY08.SAV", false, true, true},
    {"original_saves/french-campaign/COLONY09.SAV", false, true, true},
    /* DOS-written hot-seat save (docs/hotseat.md): England + France control 0, bit 0x80. */
    {"original_saves/hotseat/hotseat_1522.sav", false, true, true},
    {"test-saves-ai/TURN1.SAV", false, false, true},
    {"test-saves-ai/TURN2.SAV", false, false, true},
    {"test-saves-ai/TURN3.SAV", false, false, true},
    {"test-saves-ai/TURN4.SAV", false, false, true},
    {"test-saves-ai/TURN5.SAV", false, false, true},
    {"test-saves-ai/TURN6.SAV", false, false, true},
    {"test-saves-ai/TURN7.SAV", false, false, true},
    /* Pre-fix Dutch port save with stale head human/nation_turn/view = 0;
     * apply must derive human=3 from control and recapture must stamp 3/3/3
     * (port_bugs.md fog_and_popup: DOS fogged whole map + instant @PRICEUP). */
    {"port_saves/campaign2/fog_and_popup.SAV", false, false, true},
  };
  for (size_t oi = 0; oi < sizeof(k_fixtures) / sizeof(k_fixtures[0]); ++oi) {
    const Col1Fixture* fix = &k_fixtures[oi];
    /* Each fixture is an independent file: don't let founding_fathers'
     * global bells-since-elect pool (set by the previous fixture's
     * col1_bridge_apply below) leak into this fixture's byte-identical
     * codec check or bridge apply. */
    founding_fathers_reset();
    if (!fix->byte_identical) {
      report_codec_roundtrip_diff(fix->path);
    }
    ColonizeCol1Save orig;
    if (fix->byte_identical) {
      if (!assert_byte_identical_roundtrip(fix->path, &orig, err, sizeof(err))) {
        return 1;
      }
    } else {
      col1_save_init(&orig);
      if (!col1_save_read_file(fix->path, &orig, err, sizeof(err))) {
        fprintf(stderr, "fixture read failed %s: %s\n", fix->path, err);
        return 1;
      }
    }

    if (fix->validate_mapping) {
      if (!assert_mask_occupancy_consistent(&orig, fix->path)) {
        col1_save_free(&orig);
        return 1;
      }
      if (!assert_mapped_fields_consistent(&orig, fix->path)) {
        col1_save_free(&orig);
        return 1;
      }
    }

    ColonizeWorldMap map;
    memset(&map, 0, sizeof(map));
    static ColonizeUnitPool units;
    memset(&units, 0, sizeof(units));
    units_reset(&units);
    units_set_occupancy_map(NULL);
    units.type_count = 23;
    for (int t = 0; t < units.type_count; ++t) {
      snprintf(units.types[t].name, sizeof(units.types[t].name), "T%d", t);
      units.types[t].movement = 1;
      units.types[t].domain = (t >= 13 && t <= 18) ? COLONIZE_UNIT_DOMAIN_SEA
                                                   : COLONIZE_UNIT_DOMAIN_LAND;
      units.types[t].cargo = (t >= 13 && t <= 18) ? 6 : 0;
    }
    ColonizeColonyPool colonies;
    colonies_init(&colonies);
    colonies_set_occupancy_map(NULL);
    static EuropeScreen europe;
    memset(&europe, 0, sizeof(europe));
    europe.cargo_count = 16;
    ColonizeCol1BridgeResult br;
    if (!col1_bridge_apply_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&orig), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, &br, err, sizeof(err))) {
      fprintf(stderr, "bridge apply failed %s: %s\n", fix->path, err);
      col1_save_free(&orig);
      return 1;
    }
    if (fix->expect_starter_gold && (br.imported_units < 3 || europe.gold != 1000)) {
      fprintf(
        stderr,
        "bridge apply unexpected %s units=%d gold=%d\n",
        fix->path,
        br.imported_units,
        europe.gold
      );
      map_free(&map);
      col1_save_free(&orig);
      return 1;
    }
    /* Terrain conversion identity on this map. */
    for (size_t ti = 0; ti < orig.map.tile_count; ++ti) {
      const uint8_t a = orig.map.tile[ti];
      const uint8_t b = col1_mp_terrain_to_tile(col1_tile_to_mp_terrain(a));
      if (a != b) {
        fprintf(stderr, "terrain convert drift at %zu: %02x -> %02x\n", ti, a, b);
        map_free(&map);
        col1_save_free(&orig);
        return 1;
      }
    }
    /*
     * P10.1 port-written save net: apply → capture must not lose records.
     * Colony/unit counts must survive (32-colony cap truncated 33-colony
     * lategame saves; human Europe harbor/Expected/Bound ships lived only in
     * the EuropeScreen and vanished from the unit list), and a second apply
     * of the captured save must see the same Europe ship lanes.
     */
    {
      ColonizeCol1Save cap;
      col1_save_init(&cap);
      if (!col1_save_read_file(fix->path, &cap, err, sizeof(err))) {
        fprintf(stderr, "recapture reread failed %s\n", fix->path);
        return 1;
      }
      /* A record can retain an education nibble beyond its live population
       * (FUN_15eb_0d04 leaves it). The pool's stale tail must reach the save. */
      const bool unused_education = cap.head.colony_count && cap.colony[0].population < 32 &&
                                    colonies.colony_count > 0 && colonies.colonies[0].active;
      if (unused_education) {
        colonies.colonies[0].col1_tail_turns[31] = 13;
      }
      if (!col1_bridge_capture_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&cap), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, br.year, br.autumn, br.turn_number, br.human_nation, br.cursor_x, br.cursor_y, br.view_x, br.view_y, units.selected_id, units.selected_id < 0, err, sizeof(err))) {
        fprintf(stderr, "recapture failed %s: %s\n", fix->path, err);
        return 1;
      }
      if (unused_education && cap.colony[0].specialty[15].odd != 13) {
        fprintf(stderr, "recapture lost inactive education nibble %s\n", fix->path);
        return 1;
      }
      if (cap.head.colony_count != orig.head.colony_count ||
          cap.head.unit_count != orig.head.unit_count) {
        fprintf(
          stderr,
          "recapture lost records %s: colonies %u->%u units %u->%u\n",
          fix->path,
          orig.head.colony_count,
          cap.head.colony_count,
          orig.head.unit_count,
          cap.head.unit_count
        );
        return 1;
      }
      /*
       * port_bugs.md #506: colony +0x60 nibbles are the per-colonist education
       * counter (FUN_15eb_0c7a/0cbc, raw 10202-10240), not a constant 15/0
       * export — a real DOS save must round-trip them. The canonical
       * colonist reorder (raw 47225/47241) permutes the slots with the
       * colonists, so compare the multiset per colony.
       */
      for (unsigned ci = 0; ci < cap.head.colony_count && ci < orig.head.colony_count; ++ci) {
        const ColonizeCol1Colony* a = &orig.colony[ci];
        const ColonizeCol1Colony* b = &cap.colony[ci];
        if (a->population != b->population) {
          continue;
        }
        int hist_a[16];
        int hist_b[16];
        memset(hist_a, 0, sizeof(hist_a));
        memset(hist_b, 0, sizeof(hist_b));
        for (int pi = 0; pi < (int)a->population && pi < 32; ++pi) {
          const int na = (pi & 1) ? a->specialty[pi / 2].odd : a->specialty[pi / 2].even;
          const int nb = (pi & 1) ? b->specialty[pi / 2].odd : b->specialty[pi / 2].even;
          hist_a[na & 0xf]++;
          hist_b[nb & 0xf]++;
        }
        if (memcmp(hist_a, hist_b, sizeof(hist_a)) != 0) {
          fprintf(
            stderr, "specialty nibbles lost %s colony %u pop %u\n", fix->path, ci,
            (unsigned)a->population
          );
          return 1;
        }
      }
      /* DOS in-game saves carry DS:0x5394/0x5396/0x5398 all == human slot
       * (Dutch goldens: 3/3/3); a stale 0 makes DOS run England's EOT as
       * "human" at load (immediate @PRICEUP) and draw fog for viewer 0
       * (port_bugs.md fog_and_popup.SAV). Hot-seat keeps DS:0x5398 on its
       * fixed power (docs/hotseat.md). */
      if (cap.head.human_player != (uint16_t)col1_fixed_human(&orig, br.human_nation) ||
          cap.head.nation_turn != (uint16_t)br.human_nation ||
          cap.head.curr_nation_map_view != (uint16_t)br.human_nation) {
        fprintf(
          stderr,
          "recapture human-slot heads %s: human %u nation_turn %u view %u expected %d\n",
          fix->path,
          (unsigned)cap.head.human_player,
          (unsigned)cap.head.nation_turn,
          (unsigned)cap.head.curr_nation_map_view,
          br.human_nation
        );
        return 1;
      }
      ColonizeWorldMap map2;
      memset(&map2, 0, sizeof(map2));
      static ColonizeUnitPool units2;
      memset(&units2, 0, sizeof(units2));
      units_reset(&units2);
      units_set_occupancy_map(NULL);
      units2.type_count = units.type_count;
      memcpy(units2.types, units.types, sizeof(units.types));
      ColonizeColonyPool colonies2;
      colonies_init(&colonies2);
      colonies_set_occupancy_map(NULL);
      static EuropeScreen europe2;
      memset(&europe2, 0, sizeof(europe2));
      europe2.cargo_count = 16;
      ColonizeCol1BridgeResult br2;
      founding_fathers_reset();
      if (!col1_bridge_apply_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units2), .colonies=(ColonizeColonyPool*)(&colonies2), .map=(ColonizeWorldMap*)(&map2), .col1=(ColonizeCol1Save*)(&cap), .col1_ok=true, .europe=(EuropeScreen*)(&europe2)}, &br2, err, sizeof(err))) {
        fprintf(stderr, "recapture re-apply failed %s: %s\n", fix->path, err);
        return 1;
      }
      /*
       * port_bugs.md #1158: the dock reads in DOS's painter order (newest first),
       * and the port-written save hands DOS the same dock, board flags and all,
       * with every record of the lane on the one chain DOS walks.
       */
      if (br.human_nation >= 0 && br.human_nation < 4) {
        const uint8_t xy = (uint8_t)(EUROPE_PARK_XY + br.human_nation);
        static int seq_orig[3 * 1024];
        static int seq_cap[3 * 1024];
        static int walk[1024];
        const int no = dos_lane_dockers(&orig, xy, seq_orig, 3 * 1024);
        const int nc = dos_lane_dockers(&cap, xy, seq_cap, 3 * 1024);
        int on_lane = 0;
        for (unsigned ui = 0; ui < cap.head.unit_count; ++ui) {
          on_lane += cap.unit[ui].x == xy && cap.unit[ui].y == xy;
        }
        if (dos_lane_walk(&cap, xy, walk, 1024) != on_lane) {
          fprintf(stderr, "dock lane not one chain %s: %d records\n", fix->path, on_lane);
          return 1;
        }
        /* Hulls the bridge files as harbor ships from other lanes (232+n, 240+n)
         * put their passengers on the dock behind the lane's own dockers. The
         * @UNIT type is not compared: this fixture's type table has no kinds. */
        bool same = nc >= no;
        for (int k = 0; same && k < no; ++k) {
          same = seq_orig[3 * k + 1] == seq_cap[3 * k + 1] && seq_orig[3 * k + 2] == seq_cap[3 * k + 2];
        }
        if (!same) {
          fprintf(stderr, "dock order drift DOS %s: %d -> %d dockers\n", fix->path, no, nc);
          return 1;
        }
        for (int k = 0; k < no && k < europe.dock_count; ++k) {
          const bool artillery = seq_orig[3 * k] == 11;
          if ((!artillery && europe.dock[k].profession != seq_orig[3 * k + 1]) ||
              europe.dock[k].sentry != (seq_orig[3 * k + 2] != 0)) {
            fprintf(stderr, "dock slot %d not DOS's %s: prof %d vs %d\n", k, fix->path,
                    europe.dock[k].profession, seq_orig[3 * k + 1]);
            return 1;
          }
        }
      }
      if (europe2.harbor_ships != europe.harbor_ships ||
          europe2.expected_ships != europe.expected_ships ||
          europe2.bound_ships != europe.bound_ships) {
        fprintf(
          stderr,
          "recapture Europe lanes drift %s: harbor %d->%d expected %d->%d bound %d->%d\n",
          fix->path,
          europe.harbor_ships,
          europe2.harbor_ships,
          europe.expected_ships,
          europe2.expected_ships,
          europe.bound_ships,
          europe2.bound_ships
        );
        return 1;
      }
      /* COLONY04: human (3) Merchantman at 247 = sailing to Europe, counter
       * <= 1: it hops to 243 on the next FUN_48d3_06ba pass and docks on the
       * one after (raw 77980, 77979), so turns_left 2. */
      if (strstr(fix->path, "lategame-saves/COLONY04.SAV") &&
          (europe.expected_ships != 1 || europe.expected[0].turns_left != 2 ||
           europe.expected[0].exit_x != 55 || europe.expected[0].exit_y != 48)) {
        fprintf(stderr, "COLONY04 expected lane wrong: n=%d turns=%d exit=(%d,%d)\n",
                europe.expected_ships, europe.expected[0].turns_left,
                europe.expected[0].exit_x, europe.expected[0].exit_y);
        return 1;
      }
      /*
       * COLONY06: human (3) fleet at 231 = 228+n, the LAST westbound Atlantic
       * lane — Bound for the New World, one tick from landing, not "in port".
       * Two hulls (type 17 + type 14) with two Artillery chained aboard, voyage
       * counter 0 and goto = the landfall tile (53,56). The Europe port itself
       * is 236+n (FUN_48d3_03d0 never walks that lane; it is where the genuine
       * COLONY02 French dock colonists sit at (237,237)), and 232+n is the
       * lane one hop further out — the French stack at 233 in this same save
       * carries counter 1. Cross-checked against the DOS turn-0 oracles
       * original_saves/mapgen/SEED100.SAV and original_saves/COLONY00.SAV,
       * where the three AI nations sit at 229/230/231 with counter 0 and goto =
       * their landfall tiles. (port_bugs.md #489)
       */
      if (strstr(fix->path, "lategame-saves/COLONY06.SAV")) {
        if (europe.harbor_ships != 0 || europe.bound_ships != 2) {
          fprintf(stderr, "COLONY06 lanes wrong: harbor=%d bound=%d\n",
                  europe.harbor_ships, europe.bound_ships);
          return 1;
        }
        if (europe.bound[0].turns_left != 1 || europe.bound[0].exit_x != 53 ||
            europe.bound[0].exit_y != 56) {
          fprintf(stderr, "COLONY06 bound[0] wrong: turns=%d exit=(%d,%d)\n",
                  europe.bound[0].turns_left, europe.bound[0].exit_x,
                  europe.bound[0].exit_y);
          return 1;
        }
        /* Harbor lane (236+n): no fixture carries a docked hull — push one,
         * sail it out, capture, re-apply, expect it back in Bound with its
         * voyage counter intact alongside the two the save already had. */
        if (!europe_harbor_push(
              &europe, europe.bound[0].type_index, europe.bound[0].name, NULL, 0, NULL, NULL
            )) {
          fprintf(stderr, "COLONY06 harbor push failed\n");
          return 1;
        }
        if (!europe_set_sail_from_harbor(&europe, 0, 2, &units, br.human_nation)) {
          fprintf(stderr, "COLONY06 set sail failed\n");
          return 1;
        }
        /* A Pioneer down to 60 tools rides along: his tools byte crosses the
         * save (port_bugs.md #1238). */
        {
          EuropeHarborShip* b = &europe.bound[europe.bound_ships - 1];
          /* The synthetic T2 row is DOS type 2, Pioneers. */
          units.types[2].kind_plus1 = (int)UNITS_KIND_PIONEER + 1;
          b->cargo_types[0] = 2;
          b->cargo_professions[0] = UNITS_JOB_NONE;
          b->cargo_tools[0] = 60;
          b->cargo_count = 1;
        }
        /* One that got off onto the dock with 40 keeps them too: through the
         * save (no mirror yet, so the row writes the record), the reloaded
         * mirror, and onto the next ship out. */
        if (!europe_dock_push_load(&europe, "", UNITS_JOB_NONE)) {
          fprintf(stderr, "COLONY06 dock push failed\n");
          return 1;
        }
        europe.dock[europe.dock_count - 1].dos_type = EUROPE_DOCK_TYPE_PIONEERS;
        europe.dock[europe.dock_count - 1].tools = 40;
        if (!col1_bridge_capture_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&cap), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, br.year, br.autumn, br.turn_number, br.human_nation, br.cursor_x, br.cursor_y, br.view_x, br.view_y, units.selected_id, units.selected_id < 0, err, sizeof(err))) {
          fprintf(stderr, "COLONY06 bound capture failed: %s\n", err);
          return 1;
        }
        ColonizeWorldMap map3;
        memset(&map3, 0, sizeof(map3));
        static ColonizeUnitPool units3;
        memset(&units3, 0, sizeof(units3));
        units_reset(&units3);
        units_set_occupancy_map(NULL);
        units3.type_count = units.type_count;
        memcpy(units3.types, units.types, sizeof(units.types));
        ColonizeColonyPool colonies3;
        colonies_init(&colonies3);
        colonies_set_occupancy_map(NULL);
        static EuropeScreen europe3;
        memset(&europe3, 0, sizeof(europe3));
        europe3.cargo_count = 16;
        ColonizeCol1BridgeResult br3;
        founding_fathers_reset();
        if (!col1_bridge_apply_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units3), .colonies=(ColonizeColonyPool*)(&colonies3), .map=(ColonizeWorldMap*)(&map3), .col1=(ColonizeCol1Save*)(&cap), .col1_ok=true, .europe=(EuropeScreen*)(&europe3)}, &br3, err, sizeof(err))) {
          fprintf(stderr, "COLONY06 bound re-apply failed: %s\n", err);
          return 1;
        }
        {
          int with_voyage = 0;
          int pioneer_tools = -1;
          /* Sailed this turn with 2 turns, it lands after tick 3: saved on
           * 232+n counter 2, it loads with turns 3 (FUN_48d3_06ba raw 77966,
           * then 77965). */
          for (int bi = 0; bi < europe3.bound_ships; ++bi) {
            if (europe3.bound[bi].turns_left == 3) {
              with_voyage++;
              if (europe3.bound[bi].cargo_count == 1) {
                pioneer_tools = europe3.bound[bi].cargo_tools[0];
              }
            }
          }
          if (pioneer_tools != 60) {
            fprintf(stderr, "COLONY06 bound Pioneer tools %d, want 60\n", pioneer_tools);
            return 1;
          }
          if (europe3.bound_ships != 3 || with_voyage != 1 || europe3.harbor_ships != 0) {
            fprintf(stderr, "COLONY06 bound lane wrong: bound=%d turns3=%d harbor=%d\n",
                    europe3.bound_ships, with_voyage, europe3.harbor_ships);
            return 1;
          }
        }
        {
          bool found = false;
          int mirror_tools = -1;
          for (int r = 0; r < europe3.dock_count; ++r) {
            const bool ours = europe3.dock[r].dos_type == EUROPE_DOCK_TYPE_PIONEERS &&
                              europe3.dock[r].tools == 40;
            europe3.dock[r].sentry = ours;
            if (ours) {
              const ColonizeUnit* mu = units_get_const(
                &units3, europe_dock_mirror_unit_of(&europe3, &units3, br3.human_nation, r)
              );
              found = true;
              mirror_tools = mu ? mu->tools : -1;
            }
          }
          if (!found || mirror_tools != 40) {
            fprintf(stderr, "COLONY06 dock Pioneer: row found %d, mirror tools %d, want 40\n",
                    (int)found, mirror_tools);
            return 1;
          }
          if (!europe_harbor_push(
                &europe3, europe3.bound[0].type_index, europe3.bound[0].name, NULL, 0, NULL, NULL
              ) ||
              !europe_set_sail_from_harbor(&europe3, 0, 2, &units3, br3.human_nation)) {
            fprintf(stderr, "COLONY06 dock Pioneer sail failed\n");
            return 1;
          }
          /* The sail links at the 232+n head. */
          const EuropeHarborShip* out = &europe3.bound[europe_bound_far_head(&europe3)];
          if (out->cargo_count != 1 || out->cargo_tools[0] != 40) {
            fprintf(stderr, "COLONY06 boarded Pioneer: %d aboard, tools %d, want 1 / 40\n",
                    out->cargo_count, out->cargo_tools[0]);
            return 1;
          }
        }
        map_free(&map3);
      }
      map_free(&map2);
      col1_save_free(&cap);
    }
    fprintf(
      stderr,
      "fixture %s ok (units=%d year=%u gold=%d colonies=%u)\n",
      fix->path,
      br.imported_units,
      br.year,
      europe.gold,
      (unsigned)orig.head.colony_count
    );
    map_free(&map);
    col1_save_free(&orig);
  }

  /* Capture/apply must preserve colony buildings (starters + upgrades). */
  {
    ColonizeMsgCatalog names;
    assets_msg_init(&names);
    if (!assets_msg_load_file(&names, "COLONIZE/NAMES.TXT")) {
      fprintf(stderr, "building roundtrip: NAMES.TXT load failed\n");
      return 1;
    }
    ColonizeColonyPool colonies;
    colonies_init(&colonies);
    colonies_set_occupancy_map(NULL);
    if (!colonies_load_buildings(&colonies, &names) || !colonies_load_names(&colonies, "COLONIZE/COLONY.TXT")) {
      fprintf(stderr, "building roundtrip: buildings/names failed\n");
      assets_msg_free(&names);
      return 1;
    }
    ColonizeWorldMap map;
    memset(&map, 0, sizeof(map));
    if (!map_load_mp("COLONIZE/AMER2.MP", &map, err, sizeof(err))) {
      fprintf(stderr, "building roundtrip: map load: %s\n", err);
      assets_msg_free(&names);
      return 1;
    }
    int fx = -1, fy = -1;
    for (int y = 1; y < (int)map.height - 1 && fx < 0; ++y) {
      for (int x = 1; x < (int)map.width - 1 && fx < 0; ++x) {
        if (map_tile_is_land(&map, x, y) && colonies_can_found(&colonies, &map, x, y)) {
          fx = x;
          fy = y;
        }
      }
    }
    if (fx < 0) {
      fprintf(stderr, "building roundtrip: no founding site\n");
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    const int cid = colonies_found(&colonies, &map, fx, fy, 0, 0, -1, 0, 0, 0);
    ColonizeColony* col = colonies_get_mut(&colonies, cid);
    const int stockade = colonies_find_building(&colonies, "Stockade");
    const int warehouse = colonies_find_building(&colonies, "Warehouse");
    const int carpenter = colonies_find_building(&colonies, "Carpenter's Shop");
    const int town_hall = colonies_find_building(&colonies, "Town Hall");
    if (!col || stockade < 0 || warehouse < 0 || carpenter < 0 || town_hall < 0) {
      fprintf(stderr, "building roundtrip: setup failed\n");
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    col->has_building[stockade] = true;
    col->has_building[warehouse] = true;
    /* Found with a Veteran Soldier skill working Town Hall. */
    if (col->colonist_count < 1) {
      col->colonists[0].active = true;
      col->colonists[0].building_type = town_hall;
      col->colonists[0].field_job = -1;
      col->colonist_count = 1;
      col->population = 1;
    }
    col->colonists[0].profession = UNITS_JOB_SOLDIER;
    col->colonists[0].building_type = town_hall;
    col->colonists[0].field_job = -1;
    /* Opaque outer tile slots 8..19 must survive capture/apply byte-exact. */
    for (int i = 0; i < 12; ++i) {
      col->tiles[COLONIZE_COLONY_FIELD_TILES + i] = (int8_t)(0x20 + i);
    }
    /* #1087: a name longer than the 24-byte COL1 slot (live buffer is 28)
     * must be cut at 23 chars + NUL, never spill into the next fields. */
    snprintf(col->name, sizeof(col->name), "%s", "ABCDEFGHIJKLMNOPQRSTUVWXYZ0");

    ColonizeCol1Save save;
    col1_save_init(&save); /* template init frees first; stack garbage crashed it */
    if (!col1_bridge_init_template(&save, map.width, map.height, err, sizeof(err))) {
      fprintf(stderr, "building roundtrip: template: %s\n", err);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    static ColonizeUnitPool units;
    memset(&units, 0, sizeof(units));
    units_reset(&units);
    units_set_occupancy_map(NULL);
    if (!units_load_types(&units, &names)) {
      fprintf(stderr, "building roundtrip: unit types failed\n");
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    static EuropeScreen europe;
    memset(&europe, 0, sizeof(europe));
    europe.cargo_count = 16;
    if (!col1_bridge_capture_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, 1492, 0, 1, 0, fx, fy, fx, fy, -1, true, err, sizeof(err))) {
      fprintf(stderr, "building roundtrip: capture: %s\n", err);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    if (save.head.colony_count < 1 ||
        save.colony[0].buildings.town_hall == 0 ||
        save.colony[0].buildings.carpenters_shop == 0 ||
        save.colony[0].buildings.fortification == 0 ||
        save.colony[0].buildings.warehouse == 0 ||
        save.colony[0].profession[0] != (uint8_t)UNITS_JOB_SOLDIER) {
      fprintf(
        stderr,
        "building roundtrip: encode missing hall=%u carpenter=%u fort=%u wh=%u skill=%u\n",
        (unsigned)save.colony[0].buildings.town_hall,
        (unsigned)save.colony[0].buildings.carpenters_shop,
        (unsigned)save.colony[0].buildings.fortification,
        (unsigned)save.colony[0].buildings.warehouse,
        (unsigned)save.colony[0].profession[0]
      );
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    if (memcmp(save.colony[0].name, "ABCDEFGHIJKLMNOPQRSTUVW", 24) != 0) {
      fprintf(stderr, "colony name capture not cut at the 24-byte COL1 slot\n");
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    for (int i = 0; i < 12; ++i) {
      if ((uint8_t)save.colony[0].tiles[8 + i] != (uint8_t)(0x20 + i)) {
        fprintf(stderr, "outer tiles: capture lost slot %d (%02x)\n", 8 + i,
                (unsigned)(uint8_t)save.colony[0].tiles[8 + i]);
        col1_save_free(&save);
        map_free(&map);
        assets_msg_free(&names);
        return 1;
      }
    }
    {
      ColonizeColonyPool pool2;
      colonies_init(&pool2);
      colonies_set_occupancy_map(NULL);
      colonies_load_buildings(&pool2, &names);
      colonies_load_names(&pool2, "COLONIZE/COLONY.TXT");
      static ColonizeUnitPool units2;
      memset(&units2, 0, sizeof(units2));
      units_reset(&units2);
      units_set_occupancy_map(NULL);
      units_load_types(&units2, &names);
      static EuropeScreen europe2;
      memset(&europe2, 0, sizeof(europe2));
      europe2.cargo_count = 16;
      ColonizeCol1BridgeResult br2;
      if (!col1_bridge_apply_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units2), .colonies=(ColonizeColonyPool*)(&pool2), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe2)}, &br2, err, sizeof(err))) {
        fprintf(stderr, "outer tiles: apply: %s\n", err);
        col1_save_free(&save);
        map_free(&map);
        assets_msg_free(&names);
        return 1;
      }
      for (int i = 0; i < 12; ++i) {
        if ((uint8_t)pool2.colonies[0].tiles[COLONIZE_COLONY_FIELD_TILES + i] !=
            (uint8_t)(0x20 + i)) {
          fprintf(stderr, "outer tiles: apply lost slot %d\n", 8 + i);
          col1_save_free(&save);
          map_free(&map);
          assets_msg_free(&names);
          return 1;
        }
      }
    }

    ColonizeColonyPool loaded;
    colonies_init(&loaded);
    colonies_set_occupancy_map(NULL);
    if (!colonies_load_buildings(&loaded, &names)) {
      fprintf(stderr, "building roundtrip: reload buildings failed\n");
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    ColonizeWorldMap map2;
    memset(&map2, 0, sizeof(map2));
    static ColonizeUnitPool units2;
    memset(&units2, 0, sizeof(units2));
    units_reset(&units2);
    units_set_occupancy_map(NULL);
    if (!units_load_types(&units2, &names)) {
      fprintf(stderr, "building roundtrip: reload unit types failed\n");
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    static EuropeScreen europe2;
    memset(&europe2, 0, sizeof(europe2));
    europe2.cargo_count = 16;
    ColonizeCol1BridgeResult br;
    if (!col1_bridge_apply_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units2), .colonies=(ColonizeColonyPool*)(&loaded), .map=(ColonizeWorldMap*)(&map2), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe2)}, &br, err, sizeof(err))) {
      fprintf(stderr, "building roundtrip: apply: %s\n", err);
      col1_save_free(&save);
      map_free(&map);
      map_free(&map2);
      assets_msg_free(&names);
      return 1;
    }
    const ColonizeColony* got = NULL;
    for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
      if (loaded.colonies[i].active) {
        got = &loaded.colonies[i];
        break;
      }
    }
    const int l_hall = colonies_find_building(&loaded, "Town Hall");
    const int l_carpenter = colonies_find_building(&loaded, "Carpenter's Shop");
    const int l_stockade = colonies_find_building(&loaded, "Stockade");
    const int l_warehouse = colonies_find_building(&loaded, "Warehouse");
    if (!got || l_hall < 0 || !got->has_building[l_hall] || !got->has_building[l_carpenter] ||
        !got->has_building[l_stockade] || !got->has_building[l_warehouse] ||
        got->colonist_count < 1 || got->colonists[0].profession != UNITS_JOB_SOLDIER) {
      fprintf(
        stderr,
        "building roundtrip: apply wiped buildings/skills (skill=%d)\n",
        got && got->colonist_count > 0 ? got->colonists[0].profession : -1
      );
      col1_save_free(&save);
      map_free(&map);
      map_free(&map2);
      assets_msg_free(&names);
      return 1;
    }
    fprintf(stderr, "building capture/apply roundtrip ok\n");
    col1_save_free(&save);
    map_free(&map);
    map_free(&map2);
    assets_msg_free(&names);
  }

  fprintf(stderr, "col1 fixture saves + bridge ok\n");

  /*
   * OpenCol→DOS structural interop: occupancy + ai_plan after capture.
   * Codec byte-identical round-trips above do NOT prove this.
   */
  {
    static const char* k_unit_flags_path = "tests-save-misc/unit flags error.sav";
    ColonizeCol1Save broken;
    col1_save_init(&broken);
    if (!col1_save_read_file(k_unit_flags_path, &broken, err, sizeof(err))) {
      fprintf(stderr, "unit-flags fixture read failed: %s\n", err);
      return 1;
    }
    if (assert_mask_occupancy_consistent(&broken, "pre-fix broken fixture")) {
      fprintf(stderr, "unit-flags fixture unexpectedly already consistent\n");
      col1_save_free(&broken);
      return 1;
    }
    ColonizeWorldMap map;
    memset(&map, 0, sizeof(map));
    static ColonizeUnitPool units;
    memset(&units, 0, sizeof(units));
    units_reset(&units);
    units_set_occupancy_map(NULL);
    units.type_count = 23;
    for (int t = 0; t < units.type_count; ++t) {
      snprintf(units.types[t].name, sizeof(units.types[t].name), "T%d", t);
      units.types[t].movement = 1;
      units.types[t].domain = (t >= 13 && t <= 18) ? COLONIZE_UNIT_DOMAIN_SEA
                                                   : COLONIZE_UNIT_DOMAIN_LAND;
      units.types[t].cargo = (t >= 13 && t <= 18) ? 6 : 0;
    }
    ColonizeColonyPool colonies;
    colonies_init(&colonies);
    colonies_set_occupancy_map(NULL);
    static EuropeScreen europe;
    memset(&europe, 0, sizeof(europe));
    europe.cargo_count = 16;
    ColonizeCol1BridgeResult br;
    if (!col1_bridge_apply_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&broken), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, &br, err, sizeof(err))) {
      fprintf(stderr, "unit-flags apply failed: %s\n", err);
      col1_save_free(&broken);
      return 1;
    }
    if (!col1_bridge_capture_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&broken), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, (uint16_t)br.year, (uint16_t)br.autumn, br.turn_number, br.human_nation, br.cursor_x, br.cursor_y, br.view_x, br.view_y, units.selected_id, units.selected_id < 0, err, sizeof(err))) {
      fprintf(stderr, "unit-flags capture failed: %s\n", err);
      map_free(&map);
      col1_save_free(&broken);
      return 1;
    }
    if (!assert_mask_occupancy_consistent(&broken, "unit-flags after capture")) {
      map_free(&map);
      col1_save_free(&broken);
      return 1;
    }
    for (uint16_t ui = 0; ui < broken.head.unit_count; ++ui) {
      if (broken.unit[ui].ai_plan != COL1_UNIT_UNKNOWN16_HI_DEFAULT) {
        fprintf(
          stderr,
          "unit-flags: unit[%u] ai_plan=0x%02x want 0x%02x\n",
          (unsigned)ui,
          broken.unit[ui].ai_plan,
          COL1_UNIT_UNKNOWN16_HI_DEFAULT
        );
        map_free(&map);
        col1_save_free(&broken);
        return 1;
      }
    }
    fprintf(stderr, "unit-flags error.sav apply→capture occupancy ok\n");
    map_free(&map);
    col1_save_free(&broken);
  }

  /* New-game template → spawn → capture: occupancy + unknown16 default. */
  {
    ColonizeMsgCatalog names;
    assets_msg_init(&names);
    if (!assets_msg_load_file(&names, "COLONIZE/NAMES.TXT")) {
      fprintf(stderr, "newgame export: NAMES.TXT load failed\n");
      return 1;
    }
    ColonizeWorldMap map;
    memset(&map, 0, sizeof(map));
    if (!map_alloc(&map, COLONIZE_COL1_MAP_W_STD, COLONIZE_COL1_MAP_H_STD, err, sizeof(err))) {
      fprintf(stderr, "newgame export: map_alloc: %s\n", err);
      assets_msg_free(&names);
      return 1;
    }
    for (size_t i = 0; i < map.tile_count; ++i) {
      map.terrain[i] = 1; /* plains-ish land */
    }
    /* Western ocean strip so density sync can set pacific / offshore suppress. */
    for (int y = 0; y < (int)map.height; ++y) {
      for (int x = 0; x < 8; ++x) {
        map.terrain[y * (int)map.width + x] = 25; /* ocean */
      }
    }
    ColonizeCol1Save save;
    col1_save_init(&save); /* template init frees first */
    if (!col1_bridge_init_template(&save, map.width, map.height, err, sizeof(err))) {
      fprintf(stderr, "newgame export: template: %s\n", err);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    /* FUN_75c2_235c raw 121528-121530: DS:0x53c8 stamps start at 0xffff (#1604 item 14). */
    for (int i = 0; i < 4; ++i) {
      if (save.head.nation_relation[i] != -1) {
        fprintf(stderr, "newgame export: template nation_relation[%d] = %d, want -1\n", i,
                (int)save.head.nation_relation[i]);
        col1_save_free(&save);
        map_free(&map);
        assets_msg_free(&names);
        return 1;
      }
    }
    /* One village so has_city is exercised. */
    save.head.tribe_count = 1;
    {
      ColonizeCol1Tribe* neu = calloc(1, sizeof(ColonizeCol1Tribe));
      if (!neu) {
        fprintf(stderr, "newgame export: tribe oom\n");
        col1_save_free(&save);
        map_free(&map);
        assets_msg_free(&names);
        return 1;
      }
      neu->x = 20;
      neu->y = 30;
      neu->nation_id = 6; /* Arawak */
      free(save.tribe);
      save.tribe = neu;
    }
    static ColonizeUnitPool units;
    memset(&units, 0, sizeof(units));
    units_reset(&units);
    units_set_occupancy_map(NULL);
    if (!units_load_types(&units, &names)) {
      fprintf(stderr, "newgame export: unit types failed\n");
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    units_set_occupancy_map(&map);
    const int freeman = units_find_type(&units, "Free Colonist");
    const int uid = units_spawn(&units, freeman >= 0 ? freeman : 0, 10, 12);
    if (uid < 0) {
      fprintf(stderr, "newgame export: spawn failed\n");
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    {
      ColonizeUnit* u = units_get(&units, uid);
      if (!u || u->col1_ai_plan != COL1_UNIT_UNKNOWN16_HI_DEFAULT) {
        fprintf(stderr, "newgame export: spawn unknown16_hi default missing\n");
        units_set_occupancy_map(NULL);
        col1_save_free(&save);
        map_free(&map);
        assets_msg_free(&names);
        return 1;
      }
    }
    ColonizeColonyPool colonies;
    colonies_init(&colonies);
    colonies_set_occupancy_map(NULL);
    static EuropeScreen europe;
    memset(&europe, 0, sizeof(europe));
    europe.cargo_count = 16;
    if (!col1_bridge_capture_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, 1492, 0, 1, 0, 10, 12, 10, 12, uid, uid < 0, err, sizeof(err))) {
      fprintf(stderr, "newgame export: capture: %s\n", err);
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    if (!assert_mask_occupancy_consistent(&save, "newgame export")) {
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    if (save.head.unit_count < 1 ||
        save.unit[0].ai_plan != COL1_UNIT_UNKNOWN16_HI_DEFAULT) {
      fprintf(stderr, "newgame export: captured ai_plan wrong\n");
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    fprintf(stderr, "newgame template capture occupancy ok\n");
    /* Blank census fill (FUN_4962_0018 template-only). */
    if (save.stuff.all_unit_counts[0] < 1) {
      fprintf(stderr, "newgame export: blank census all_unit_counts[0] still 0\n");
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    if (save.head.unit_count < 1 || save.unit[0].vis_mask == 0) {
      fprintf(stderr, "newgame export: vis_mask not set on spawned euro unit\n");
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    /* Discovery stays 0 until a human move reveals land and the name is answered (COLONY00-shaped; capture never sets it). */
    if (save.head.event.discovery_of_the_new_world || save.player[0].named_new_world) {
      fprintf(stderr, "newgame export: discovery flags set too early\n");
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    {
      int pacific = 0;
      int suppress = 0;
      for (size_t i = 0; i < save.map.tile_count; ++i) {
        if ((save.map.mask[i] & 0x20u) != 0) {
          pacific++;
        }
        if ((save.map.mask[i] & 0x04u) != 0) {
          suppress++;
        }
      }
      if (pacific == 0) {
        fprintf(stderr, "newgame export: pacific density bit never set\n");
        units_set_occupancy_map(NULL);
        col1_save_free(&save);
        map_free(&map);
        assets_msg_free(&names);
        return 1;
      }
      if (suppress == 0) {
        fprintf(stderr, "newgame export: suppress density bit never set\n");
        units_set_occupancy_map(NULL);
        col1_save_free(&save);
        map_free(&map);
        assets_msg_free(&names);
        return 1;
      }
      fprintf(
        stderr,
        "newgame density ok (pacific=%d suppress=%d census0=%u)\n",
        pacific,
        suppress,
        (unsigned)save.stuff.all_unit_counts[0]
      );
    }
    /* Blank template post_map must be rebuilt (FUN_67f4_0088) on capture. */
    {
      int sea_nz = 0;
      int land_nz = 0;
      for (size_t i = 0; i < COLONIZE_COL1_CONNECT_PLANE_SIZE; ++i) {
        if (save.post_map.sea_connectivity[i]) {
          sea_nz++;
        }
        if (save.post_map.land_connectivity[i]) {
          land_nz++;
        }
      }
      /* Mixed ocean/land template: land plane should light up. */
      if (land_nz == 0) {
        fprintf(stderr, "newgame export: post_map land connectivity still blank\n");
        units_set_occupancy_map(NULL);
        col1_save_free(&save);
        map_free(&map);
        assets_msg_free(&names);
        return 1;
      }
      if (save.post_map.prime_resource_seed != 0 || save.post_map.save_path_blob[0] != 0) {
        fprintf(stderr, "newgame export: post_map tail should stay zero on template\n");
        units_set_occupancy_map(NULL);
        col1_save_free(&save);
        map_free(&map);
        assets_msg_free(&names);
        return 1;
      }
      (void)sea_nz;
    }
    /* Starter fleet + brave: holds_occupied goods-only; native vis_mask 0. */
    {
      units_reset(&units);
      units_set_occupancy_map(NULL);
      if (!units_load_types(&units, &names)) {
        fprintf(stderr, "fleet export: reload types failed\n");
        units_set_occupancy_map(NULL);
        col1_save_free(&save);
        map_free(&map);
        assets_msg_free(&names);
        return 1;
      }
      const int ship_id = units_spawn_euro_starter_fleet(&units, 0, 0, true, 40, 30, 45, 30);
      if (ship_id < 0) {
        fprintf(stderr, "fleet export: starter fleet failed\n");
        units_set_occupancy_map(NULL);
        col1_save_free(&save);
        map_free(&map);
        assets_msg_free(&names);
        return 1;
      }
      /* Match human deploy: idle ship with goto==xy (not stale landfall). */
      {
        ColonizeUnit* ship = units_get(&units, ship_id);
        if (ship) {
          ship->orders = 0;
          ship->goto_x = ship->x;
          ship->goto_y = ship->y;
          for (int c = 0; c < ship->cargo_count; ++c) {
            ColonizeUnit* pax = units_get(&units, ship->cargo_ids[c]);
            if (pax) {
              pax->goto_x = ship->x;
              pax->goto_y = ship->y;
            }
          }
        }
      }
      const int brave_ty = units_find_type(&units, "Brave");
      const int bid = units_spawn_allow_stack(&units, brave_ty >= 0 ? brave_ty : 0, 25, 25);
      if (bid >= 0) {
        ColonizeUnit* b = units_get(&units, bid);
        if (b) {
          units_set_nation(b, 6); /* Arawak */
        }
      }
      if (!col1_bridge_capture_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, 1492, 0, 1, 0, 40, 30, 40, 30, ship_id, ship_id < 0, err, sizeof(err))) {
        fprintf(stderr, "fleet export: capture: %s\n", err);
        units_set_occupancy_map(NULL);
        col1_save_free(&save);
        map_free(&map);
        assets_msg_free(&names);
        return 1;
      }
      int ship_ci = -1;
      int native_vis_bad = 0;
      for (uint16_t ui = 0; ui < save.head.unit_count; ++ui) {
        const ColonizeCol1Unit* u = &save.unit[ui];
        if ((u->nation_id & 0xF) >= 4 && u->vis_mask != 0) {
          native_vis_bad++;
        }
        if (u->type == 13 || (units_type(&units, u->type) &&
                              strstr(units_type(&units, u->type)->name, "Caravel"))) {
          ship_ci = (int)ui;
        }
      }
      /* Find caravel by cargo chain: ship with prev pointing to passenger. */
      for (uint16_t ui = 0; ui < save.head.unit_count; ++ui) {
        const ColonizeCol1Unit* u = &save.unit[ui];
        if (u->transport_chain.prev_unit_idx >= 0 && u->transport_chain.next_unit_idx < 0 &&
            (u->nation_id & 0xF) < 4) {
          ship_ci = (int)ui;
          break;
        }
      }
      if (ship_ci < 0) {
        fprintf(stderr, "fleet export: ship not found\n");
        units_set_occupancy_map(NULL);
        col1_save_free(&save);
        map_free(&map);
        assets_msg_free(&names);
        return 1;
      }
      if (save.unit[ship_ci].holds_occupied != 0) {
        fprintf(
          stderr,
          "fleet export: ship holds_occupied=%u want 0 (passengers≠goods)\n",
          (unsigned)save.unit[ship_ci].holds_occupied
        );
        units_set_occupancy_map(NULL);
        col1_save_free(&save);
        map_free(&map);
        assets_msg_free(&names);
        return 1;
      }
      /* Walk passenger chain: origin 0xff, pioneer tools in cargo_hold[5]. */
      {
        int cur = -1;
        for (uint16_t ui = 0; ui < save.head.unit_count; ++ui) {
          if (save.unit[ui].transport_chain.next_unit_idx == (int16_t)ship_ci &&
              save.unit[ui].nation_id == 0) {
            cur = (int)ui;
            break;
          }
        }
        /* Prefer chain head (prev < 0). */
        for (uint16_t ui = 0; ui < save.head.unit_count; ++ui) {
          const ColonizeCol1Unit* u = &save.unit[ui];
          if (u->nation_id != 0 || u->transport_chain.next_unit_idx < 0) {
            continue;
          }
          if (u->transport_chain.prev_unit_idx < 0) {
            cur = (int)ui;
            break;
          }
        }
        int saw_pax = 0;
        int saw_tools = 0;
        for (int step = 0; step < 8 && cur >= 0 && cur < (int)save.head.unit_count; ++step) {
          const ColonizeCol1Unit* u = &save.unit[cur];
          if (cur == ship_ci) {
            break;
          }
          saw_pax++;
          if (u->origin != 0xff) {
            fprintf(
              stderr,
              "fleet export: passenger[%d] origin=%u want 0xff\n",
              cur,
              (unsigned)u->origin
            );
            units_set_occupancy_map(NULL);
            col1_save_free(&save);
            map_free(&map);
            assets_msg_free(&names);
            return 1;
          }
          if (u->type == 2 && u->cargo_hold[5] == 100) {
            saw_tools = 1;
          }
          if (u->profession == 20) {
            fprintf(
              stderr,
              "fleet export: English Discoverer passenger[%d] prof=%u want 28 (not Hardy)\n",
              cur,
              (unsigned)u->profession
            );
            units_set_occupancy_map(NULL);
            col1_save_free(&save);
            map_free(&map);
            assets_msg_free(&names);
            return 1;
          }
          cur = u->transport_chain.next_unit_idx;
        }
        if (saw_pax < 1) {
          fprintf(stderr, "fleet export: no passengers in chain to ship_ci=%d\n", ship_ci);
          units_set_occupancy_map(NULL);
          col1_save_free(&save);
          map_free(&map);
          assets_msg_free(&names);
          return 1;
        }
        if (!saw_tools) {
          fprintf(stderr, "fleet export: pioneer missing cargo_hold[5]=100 tools\n");
          units_set_occupancy_map(NULL);
          col1_save_free(&save);
          map_free(&map);
          assets_msg_free(&names);
          return 1;
        }
        if (save.unit[ship_ci].profession != 0) {
          fprintf(
            stderr,
            "fleet export: ship profession=%u want 0 (FUN_1427_06b4 transport)\n",
            (unsigned)save.unit[ship_ci].profession
          );
          units_set_occupancy_map(NULL);
          col1_save_free(&save);
          map_free(&map);
          assets_msg_free(&names);
          return 1;
        }
        if (save.unit[ship_ci].moves != 0) {
          fprintf(
            stderr,
            "fleet export: ship moves_spent=%u want 0 (full MP)\n",
            (unsigned)save.unit[ship_ci].moves
          );
          units_set_occupancy_map(NULL);
          col1_save_free(&save);
          map_free(&map);
          assets_msg_free(&names);
          return 1;
        }
        /* FUN_1427_02ca: ship tile path owner nibble = nation (not 0xf unowned). */
        {
          const uint8_t sx = save.unit[ship_ci].x;
          const uint8_t sy = save.unit[ship_ci].y;
          const size_t ti = (size_t)sy * (size_t)save.map.width + (size_t)sx;
          const uint8_t path = (save.map.path && ti < save.map.tile_count) ? save.map.path[ti] : 0xffu;
          const uint8_t owner = (uint8_t)((path >> 4) & 0x0fu);
          if (owner != 0) {
            fprintf(
              stderr,
              "fleet export: ship tile path=0x%02x owner=%u want nation 0 (FUN_137f_0228)\n",
              (unsigned)path,
              (unsigned)owner
            );
            units_set_occupancy_map(NULL);
            col1_save_free(&save);
            map_free(&map);
            assets_msg_free(&names);
            return 1;
          }
        }
        /* Idle ship (orders==0): goto must equal xy (not stale landfall). */
        if (save.unit[ship_ci].orders == 0 &&
            (save.unit[ship_ci].goto_x != save.unit[ship_ci].x ||
             save.unit[ship_ci].goto_y != save.unit[ship_ci].y)) {
          fprintf(
            stderr,
            "fleet export: idle ship goto=(%u,%u) want xy=(%u,%u) (COLONY00)\n",
            (unsigned)save.unit[ship_ci].goto_x,
            (unsigned)save.unit[ship_ci].goto_y,
            (unsigned)save.unit[ship_ci].x,
            (unsigned)save.unit[ship_ci].y
          );
          units_set_occupancy_map(NULL);
          col1_save_free(&save);
          map_free(&map);
          assets_msg_free(&names);
          return 1;
        }
      }
      if (native_vis_bad) {
        fprintf(stderr, "fleet export: %d natives with nonzero vis_mask\n", native_vis_bad);
        units_set_occupancy_map(NULL);
        col1_save_free(&save);
        map_free(&map);
        assets_msg_free(&names);
        return 1;
      }
      fprintf(stderr, "fleet export holds/vis ok (ship_ci=%d)\n", ship_ci);
    }
    units_set_occupancy_map(NULL);
    col1_save_free(&save);
    map_free(&map);
    assets_msg_free(&names);
  }

  /*
   * port_bugs.md regression: capture's DOS-hygiene pass must NOT board land units
   * that merely share a LAND tile (colony dock / coastal stack) with a ship —
   * it used to force the whole garrison aboard (orders→Sentry, live pool
   * mutated) on every save. Only a land unit stranded on WATER (an orphan
   * state DOS can't represent) may be auto-boarded.
   */
  {
    ColonizeMsgCatalog names;
    assets_msg_init(&names);
    if (!assets_msg_load_file(&names, "COLONIZE/NAMES.TXT")) {
      fprintf(stderr, "dock-garrison: NAMES.TXT load failed\n");
      return 1;
    }
    ColonizeWorldMap map;
    memset(&map, 0, sizeof(map));
    if (!map_alloc(&map, COLONIZE_COL1_MAP_W_STD, COLONIZE_COL1_MAP_H_STD, err, sizeof(err))) {
      fprintf(stderr, "dock-garrison: map_alloc: %s\n", err);
      assets_msg_free(&names);
      return 1;
    }
    for (size_t i = 0; i < map.tile_count; ++i) {
      map.terrain[i] = 25; /* ocean */
    }
    /* One land tile at (20,20). */
    map.terrain[20 * (int)map.width + 20] = 1;
    ColonizeCol1Save save;
    col1_save_init(&save); /* template init frees first */
    if (!col1_bridge_init_template(&save, map.width, map.height, err, sizeof(err))) {
      fprintf(stderr, "dock-garrison: template: %s\n", err);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    static ColonizeUnitPool units;
    memset(&units, 0, sizeof(units));
    units_reset(&units);
    units_set_occupancy_map(NULL);
    if (!units_load_types(&units, &names)) {
      fprintf(stderr, "dock-garrison: unit types failed\n");
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    units_set_occupancy_map(&map);
    const int freeman = units_find_type(&units, "Free Colonist");
    const int caravel = units_find_type(&units, "Caravel");
    /* Ship docked on the land tile (colony dock stand-in) + no-orders unit. */
    const int ship_id = units_spawn_allow_stack(&units, caravel >= 0 ? caravel : 13, 20, 20);
    const int land_id = units_spawn_allow_stack(&units, freeman >= 0 ? freeman : 0, 20, 20);
    /* Land unit stranded on a WATER tile beside a second ship (orphan). */
    const int ship2_id = units_spawn_allow_stack(&units, caravel >= 0 ? caravel : 13, 22, 20);
    const int orphan_id = units_spawn_allow_stack(&units, freeman >= 0 ? freeman : 0, 22, 20);
    /* port_bugs.md #1059: a hull and a colonist in the Europe park (200,100) —
     * off-map reads as water, so this used to board the whole dock stack. */
    const int euro_ship_id = units_spawn_allow_stack(&units, caravel >= 0 ? caravel : 13, 200, 100);
    const int euro_land_id = units_spawn_allow_stack(&units, freeman >= 0 ? freeman : 0, 200, 100);
    if (ship_id < 0 || land_id < 0 || ship2_id < 0 || orphan_id < 0 || euro_ship_id < 0 ||
        euro_land_id < 0) {
      fprintf(stderr, "dock-garrison: spawns failed\n");
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    {
      ColonizeUnit* lu = units_get(&units, land_id);
      if (lu) {
        lu->orders = UNITS_ORDER_NONE;
      }
    }
    ColonizeColonyPool colonies;
    colonies_init(&colonies);
    colonies_set_occupancy_map(NULL);
    static EuropeScreen europe;
    memset(&europe, 0, sizeof(europe));
    europe.cargo_count = 16;
    if (!col1_bridge_capture_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, 1492, 0, 1, 0, 20, 20, 20, 20, ship_id, ship_id < 0, err, sizeof(err))) {
      fprintf(stderr, "dock-garrison: capture: %s\n", err);
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    const ColonizeUnit* lu = units_get(&units, land_id);
    if (!lu || lu->aboard_ship_id >= 0 || lu->orders != UNITS_ORDER_NONE) {
      fprintf(
        stderr,
        "dock-garrison: land-tile unit boarded by capture (aboard=%d orders=%d)\n",
        lu ? lu->aboard_ship_id : -99,
        lu ? lu->orders : -99
      );
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    const ColonizeUnit* ou = units_get(&units, orphan_id);
    if (!ou || ou->aboard_ship_id != ship2_id) {
      fprintf(
        stderr,
        "dock-garrison: water orphan not boarded (aboard=%d want %d)\n",
        ou ? ou->aboard_ship_id : -99,
        ship2_id
      );
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    const ColonizeUnit* eu = units_get(&units, euro_land_id);
    const ColonizeUnit* es = units_get(&units, euro_ship_id);
    if (!eu || eu->aboard_ship_id >= 0 || !es || es->cargo_count != 0) {
      fprintf(
        stderr,
        "dock-garrison: Europe-park unit boarded by capture (aboard=%d cargo=%d)\n",
        eu ? eu->aboard_ship_id : -99,
        es ? es->cargo_count : -99
      );
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    fprintf(stderr, "dock-garrison capture hygiene ok\n");
    units_set_occupancy_map(NULL);
    col1_save_free(&save);
    map_free(&map);
    assets_msg_free(&names);
  }

  /* A stamped tail (boot_timer / seed) must not hide never-built planes:
   * DOS loads the planes verbatim (FUN_75c2_0288) and never rebuilds them. */
  {
    ColonizeCol1PostMap pm;
    memset(&pm, 0, sizeof(pm));
    pm.boot_timer = 116843;
    pm.prime_resource_seed = 28568;
    if (!col1_post_map_is_blank(&pm)) {
      fprintf(stderr, "post_map blank: stamped tail hid zero planes\n");
      return 1;
    }
    pm.land_connectivity[0] = 1;
    if (col1_post_map_is_blank(&pm)) {
      fprintf(stderr, "post_map blank: built plane read as blank\n");
      return 1;
    }
  }

  /* FUN_67f4_0088 rebuild vs COLONY00: tallies exact; planes near-match. */
  {
    ColonizeCol1Save orig;
    col1_save_init(&orig);
    if (!col1_save_read_file("original_saves/COLONY00.SAV", &orig, err, sizeof(err))) {
      fprintf(stderr, "post_map rebuild: COLONY00 read failed: %s\n", err);
      return 1;
    }
    ColonizeWorldMap map;
    memset(&map, 0, sizeof(map));
    if (!map_alloc(&map, orig.head.map_size_x, orig.head.map_size_y, err, sizeof(err))) {
      fprintf(stderr, "post_map rebuild: map_alloc: %s\n", err);
      col1_save_free(&orig);
      return 1;
    }
    for (size_t i = 0; i < map.tile_count; ++i) {
      map.terrain[i] = col1_tile_to_mp_terrain(orig.map.tile[i]);
      if (map.layer3 && orig.map.path) {
        map.layer3[i] = orig.map.path[i];
      }
    }
    ColonizeCol1PostMap rebuilt;
    memset(&rebuilt, 0, sizeof(rebuilt));
    /* Keep a distinctive tail to prove rebuild preserves it. */
    rebuilt.prime_resource_seed = 0x1234;
    col1_post_map_rebuild_connectivity(&rebuilt, &map);
    if (rebuilt.prime_resource_seed != 0x1234) {
      fprintf(stderr, "post_map rebuild: tail not preserved\n");
      map_free(&map);
      col1_save_free(&orig);
      return 1;
    }
    for (int i = 0; i < 16; ++i) {
      if (rebuilt.continent_tally_a[i] != orig.post_map.continent_tally_a[i] ||
          rebuilt.continent_tally_b[i] != orig.post_map.continent_tally_b[i]) {
        fprintf(
          stderr,
          "post_map rebuild: tally[%d] a=%u/%u b=%u/%u\n",
          i,
          (unsigned)rebuilt.continent_tally_a[i],
          (unsigned)orig.post_map.continent_tally_a[i],
          (unsigned)rebuilt.continent_tally_b[i],
          (unsigned)orig.post_map.continent_tally_b[i]
        );
        map_free(&map);
        col1_save_free(&orig);
        return 1;
      }
    }
    int sea_diff = 0;
    int land_diff = 0;
    for (size_t i = 0; i < COLONIZE_COL1_CONNECT_PLANE_SIZE; ++i) {
      if (rebuilt.sea_connectivity[i] != orig.post_map.sea_connectivity[i]) {
        sea_diff++;
      }
      if (rebuilt.land_connectivity[i] != orig.post_map.land_connectivity[i]) {
        land_diff++;
      }
    }
    /* Exact plane match once 00f2 dest-cost cache is modeled. */
    if (sea_diff != 0 || land_diff != 0) {
      fprintf(
        stderr,
        "post_map rebuild: plane drift sea_diff=%d land_diff=%d\n",
        sea_diff,
        land_diff
      );
      map_free(&map);
      col1_save_free(&orig);
      return 1;
    }
    fprintf(stderr, "COLONY00 post_map rebuild ok (planes+tallies exact)\n");
    /* Stuff census window (FUN_4962_0018) — nation0 unit total matches type row. */
    {
      unsigned type_sum = 0;
      for (int t = 0; t < 19; ++t) {
        type_sum += orig.stuff.unit_type_counts[0][t];
      }
      if (orig.stuff.all_unit_counts[0] != (uint8_t)type_sum) {
        fprintf(
          stderr,
          "stuff census: all_unit_counts[0]=%u type_sum=%u\n",
          (unsigned)orig.stuff.all_unit_counts[0],
          type_sum
        );
        map_free(&map);
        col1_save_free(&orig);
        return 1;
      }
      fprintf(
        stderr,
        "COLONY00 stuff census ok (all_unit_counts[0]=%u)\n",
        (unsigned)orig.stuff.all_unit_counts[0]
      );
    }
    map_free(&map);
    col1_save_free(&orig);
  }

  /* Lategame: connectivity rebuild stays byte-exact; mapped fields already checked above. */
  {
    ColonizeCol1Save orig;
    col1_save_init(&orig);
    const char* late = "original_saves/valid-lategame-saves/COLONY00.SAV";
    if (!col1_save_read_file(late, &orig, err, sizeof(err))) {
      fprintf(stderr, "lategame rebuild: read failed: %s\n", err);
      return 1;
    }
    ColonizeWorldMap map;
    memset(&map, 0, sizeof(map));
    if (!map_alloc(&map, orig.head.map_size_x, orig.head.map_size_y, err, sizeof(err))) {
      fprintf(stderr, "lategame rebuild: map_alloc: %s\n", err);
      col1_save_free(&orig);
      return 1;
    }
    for (size_t i = 0; i < map.tile_count; ++i) {
      map.terrain[i] = col1_tile_to_mp_terrain(orig.map.tile[i]);
      if (map.layer3 && orig.map.path) {
        map.layer3[i] = orig.map.path[i];
      }
    }
    ColonizeCol1PostMap rebuilt;
    memset(&rebuilt, 0, sizeof(rebuilt));
    rebuilt.prime_resource_seed = orig.post_map.prime_resource_seed;
    col1_post_map_rebuild_connectivity(&rebuilt, &map);
    int sea_diff = 0;
    int land_diff = 0;
    for (size_t i = 0; i < COLONIZE_COL1_CONNECT_PLANE_SIZE; ++i) {
      if (rebuilt.sea_connectivity[i] != orig.post_map.sea_connectivity[i]) {
        sea_diff++;
      }
      if (rebuilt.land_connectivity[i] != orig.post_map.land_connectivity[i]) {
        land_diff++;
      }
    }
    for (int i = 0; i < 16; ++i) {
      if (rebuilt.continent_tally_a[i] != orig.post_map.continent_tally_a[i] ||
          rebuilt.continent_tally_b[i] != orig.post_map.continent_tally_b[i]) {
        fprintf(stderr, "lategame rebuild: tally mismatch at %d\n", i);
        map_free(&map);
        col1_save_free(&orig);
        return 1;
      }
    }
    if (sea_diff != 0 || land_diff != 0) {
      fprintf(stderr, "lategame rebuild: plane drift sea=%d land=%d\n", sea_diff, land_diff);
      map_free(&map);
      col1_save_free(&orig);
      return 1;
    }
    if (rebuilt.prime_resource_seed != 541) {
      fprintf(
        stderr,
        "lategame rebuild: unexpected prime_resource_seed %u\n",
        (unsigned)rebuilt.prime_resource_seed
      );
      map_free(&map);
      col1_save_free(&orig);
      return 1;
    }
    fprintf(
      stderr,
      "lategame COLONY00 rebuild ok (year=%u colonies=%u seed=%u)\n",
      (unsigned)orig.head.year,
      (unsigned)orig.head.colony_count,
      (unsigned)orig.post_map.prime_resource_seed
    );
    map_free(&map);
    col1_save_free(&orig);
  }

  /* Original starters already consistent (sanity for the assert helper). */
  {
    ColonizeCol1Save orig;
    col1_save_init(&orig);
    if (!col1_save_read_file("original_saves/COLONY00.SAV", &orig, err, sizeof(err))) {
      fprintf(stderr, "COLONY00 occupancy read failed: %s\n", err);
      return 1;
    }
    if (!assert_mask_occupancy_consistent(&orig, "COLONY00")) {
      col1_save_free(&orig);
      return 1;
    }
    col1_save_free(&orig);
    fprintf(stderr, "COLONY00 occupancy consistent\n");
  }

  /* FUN_75c2_0840 version / map-size probe (cite: @LOADNOT / @LOADOLD / @LOADSIZE). */
  {
    ColonizeCol1Head h;
    memset(&h, 0, sizeof(h));
    col1_save_stamp_head(&h);
    h.map_size_x = 58;
    h.map_size_y = 72;
    if (!col1_save_validate_head(&h, -1, -1, err, sizeof(err))) {
      fprintf(stderr, "valid head rejected: %s\n", err);
      return 1;
    }
    h.save_version = 72;
    if (col1_save_validate_head(&h, -1, -1, err, sizeof(err)) ||
        strstr(err, COL1_ERR_OBSOLETE) == NULL) {
      fprintf(stderr, "expected obsolete reject, got '%s'\n", err);
      return 1;
    }
    h.save_version = 74;
    if (col1_save_validate_head(&h, -1, -1, err, sizeof(err)) ||
        strstr(err, COL1_ERR_NOT_A_SAVE) == NULL) {
      fprintf(stderr, "expected invalid newer reject, got '%s'\n", err);
      return 1;
    }
    h.save_version = 0x8000; /* signed compare vs DS:0x81a -> LOADOLD */
    if (col1_save_validate_head(&h, -1, -1, err, sizeof(err)) ||
        strstr(err, COL1_ERR_OBSOLETE) == NULL) {
      fprintf(stderr, "expected 0x8000 obsolete reject, got '%s'\n", err);
      return 1;
    }
    h.save_version = COLONIZE_COL1_SAVE_VERSION;
    h.sig_eof = 0; /* FUN_1b2c_0004 discards the byte */
    if (!col1_save_validate_head(&h, -1, -1, err, sizeof(err))) {
      fprintf(stderr, "bad eof byte rejected: %s\n", err);
      return 1;
    }
    col1_save_stamp_head(&h);
    h.map_size_x = 58;
    h.map_size_y = 72;
    if (col1_save_validate_head(&h, 40, 50, err, sizeof(err)) ||
        strstr(err, "map size") == NULL) {
      fprintf(stderr, "expected map-size reject, got '%s'\n", err);
      return 1;
    }
    if (!col1_save_validate_head(&h, 72, 58, err, sizeof(err))) { /* W*H product */
      fprintf(stderr, "swapped size rejected: %s\n", err);
      return 1;
    }
    h.map_size_x = 0;
    if (col1_save_validate_head(&h, 58, 72, err, sizeof(err)) ||
        strstr(err, "map size") == NULL) {
      fprintf(stderr, "expected zero-size LOADSIZE, got '%s'\n", err);
      return 1;
    }
    if (col1_save_validate_head(&h, -1, -1, err, sizeof(err)) ||
        strstr(err, COL1_ERR_NOT_A_SAVE) == NULL) {
      fprintf(stderr, "expected zero-size guard, got '%s'\n", err);
      return 1;
    }
    fprintf(stderr, "col1 FUN_75c2_0840 validate ok\n");
  }

  /*
   * Player-reported: already-explored Lost City Rumours still showed on the
   * overland map after loading dutch-reports.SAV. Root cause: rumours are
   * purely procedural (map_procedural_rumour_at, a hash of position + seed)
   * with no dedicated "already explored" bit in the Col1 format itself —
   * map_clear_rumour only ever sets our own runtime-only layer2 bit
   * (MAP_LAYER2_LCR_CONSUMED), which starts zero on every fresh import.
   * Fix: col1_bridge_apply now also seeds that bit from the Col1 `path`
   * field's own visitor-history nibble (0xf = nobody has ever occupied this
   * tile) — resolving a rumour always means a unit physically stood on it,
   * so "has anyone ever visited" implies "any rumour here was already
   * triggered". Assert the general invariant this fix guarantees: no tile
   * anyone has ever visited can still report an active rumour.
   */
  {
    founding_fathers_reset();
    ColonizeCol1Save orig;
    col1_save_init(&orig);
    if (!col1_save_read_file(
          "original_saves/report-screen-goldens/dutch-reports.SAV", &orig, err, sizeof(err)
        )) {
      fprintf(stderr, "dutch-reports.SAV read failed: %s\n", err);
      return 1;
    }
    ColonizeWorldMap map;
    memset(&map, 0, sizeof(map));
    static ColonizeUnitPool units;
    memset(&units, 0, sizeof(units));
    units_reset(&units);
    units_set_occupancy_map(NULL);
    units.type_count = 23;
    for (int t = 0; t < units.type_count; ++t) {
      snprintf(units.types[t].name, sizeof(units.types[t].name), "T%d", t);
      units.types[t].movement = 1;
      units.types[t].domain =
        (t >= 13 && t <= 18) ? COLONIZE_UNIT_DOMAIN_SEA : COLONIZE_UNIT_DOMAIN_LAND;
      units.types[t].cargo = (t >= 13 && t <= 18) ? 6 : 0;
    }
    ColonizeColonyPool colonies;
    colonies_init(&colonies);
    colonies_set_occupancy_map(NULL);
    static EuropeScreen europe;
    memset(&europe, 0, sizeof(europe));
    europe.cargo_count = 16;
    ColonizeCol1BridgeResult br;
    if (!col1_bridge_apply_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&orig), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, &br, err, sizeof(err))) {
      fprintf(stderr, "dutch-reports.SAV bridge apply failed: %s\n", err);
      col1_save_free(&orig);
      return 1;
    }
    int visited_tiles = 0;
    int stale_rumours = 0;
    for (int y = 0; y < (int)map.height; ++y) {
      for (int x = 0; x < (int)map.width; ++x) {
        if ((map_get_layer3(&map, x, y) >> 4) == 0x0fu) {
          continue; /* never visited */
        }
        visited_tiles++;
        if (map_tile_has_rumour(&map, x, y)) {
          stale_rumours++;
        }
      }
    }
    if (visited_tiles == 0) {
      fprintf(stderr, "dutch-reports.SAV LCR test: no visited tiles found (fixture stale?)\n");
      map_free(&map);
      col1_save_free(&orig);
      return 1;
    }
    if (stale_rumours != 0) {
      fprintf(
        stderr,
        "dutch-reports.SAV LCR test: %d already-visited tile(s) still report a rumour\n",
        stale_rumours
      );
      map_free(&map);
      col1_save_free(&orig);
      return 1;
    }
    map_free(&map);
    col1_save_free(&orig);
    fprintf(
      stderr, "dutch-reports.SAV: no stale rumours on any of %d visited tiles ok\n", visited_tiles
    );
  }

  /*
   * Brewster on load: the port's eu->brewster_no_criminals is not in the save,
   * so a loaded save used to refill the recruit pool (Recruit menu, Brewster
   * pick, Fountain of Youth picks) with Petty Criminals / Indentured Servants
   * again. DOS tests the FF bit live; apply now re-derives the flag.
   */
  {
    ColonizeWorldMap map;
    memset(&map, 0, sizeof(map)); /* map_alloc frees first */
    char err[256];
    if (!map_alloc(&map, 32, 32, err, sizeof(err))) {
      fprintf(stderr, "brewster on load: map_alloc: %s\n", err);
      return 1;
    }
    ColonizeCol1Save save;
    col1_save_init(&save); /* template init frees first */
    if (!col1_bridge_init_template(&save, map.width, map.height, err, sizeof(err))) {
      fprintf(stderr, "brewster on load: template: %s\n", err);
      map_free(&map);
      return 1;
    }
    const int hn = save.head.human_player & 3;
    save.nation[hn].recruit[0] = 0x1a; /* Petty Criminals */
    save.nation[hn].recruit[1] = 0x19; /* Indentured Servants */
    save.nation[hn].recruit[2] = 0x13;
    save.nation[hn].founding_fathers[FF_WILLIAM_BREWSTER / 8] |=
      (uint8_t)(1u << (FF_WILLIAM_BREWSTER % 8));

    static ColonizeUnitPool units;
    memset(&units, 0, sizeof(units));
    units_reset(&units);
    units_set_occupancy_map(NULL);
    ColonizeColonyPool colonies;
    colonies_init(&colonies);
    colonies_set_occupancy_map(NULL);
    static EuropeScreen europe;
    memset(&europe, 0, sizeof(europe));
    europe.cargo_count = 16;
    ColonizeCol1BridgeResult br;
    if (!col1_bridge_apply_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, &br, err, sizeof(err))) {
      fprintf(stderr, "brewster on load: apply: %s\n", err);
      col1_save_free(&save);
      map_free(&map);
      return 1;
    }
    if (!europe.brewster_no_criminals) {
      fprintf(stderr, "brewster on load: flag not re-derived from the FF bit\n");
      col1_save_free(&save);
      map_free(&map);
      return 1;
    }
    for (int i = 0; i < EUROPE_POOL_SIZE; ++i) {
      if (europe.pool[i].profession == UNITS_JOB_SERVANT ||
          europe.pool[i].profession == UNITS_JOB_CRIMINAL) {
        fprintf(stderr, "brewster on load: pool slot %d still servant/criminal\n", i);
        col1_save_free(&save);
        map_free(&map);
        return 1;
      }
    }
    /* Same process, next game without Brewster: the flag left over from the
     * previous game must drop, or every crosses spawn takes the Brewster pick
     * and the pool never rolls a criminal or servant again. */
    save.nation[hn].recruit[0] = 0x1a;
    save.nation[hn].recruit[1] = 0x19;
    save.nation[hn].founding_fathers[FF_WILLIAM_BREWSTER / 8] &=
      (uint8_t)~(1u << (FF_WILLIAM_BREWSTER % 8));
    if (!col1_bridge_apply_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, &br, err, sizeof(err))) {
      fprintf(stderr, "brewster on load: re-apply: %s\n", err);
      col1_save_free(&save);
      map_free(&map);
      return 1;
    }
    if (europe.brewster_no_criminals || europe.pool[0].profession != UNITS_JOB_CRIMINAL) {
      fprintf(stderr, "brewster on load: stale flag survived a save without Brewster\n");
      col1_save_free(&save);
      map_free(&map);
      return 1;
    }
    col1_save_free(&save);
    map_free(&map);
    fprintf(stderr, "brewster on load: pool filtered ok\n");
  }

  /*
   * port_bugs.md: nation+6 (the Recruit passage ladder counter) was never bridged,
   * so game_apply_col1_save's europe_reset_campaign dropped it to 0 on every
   * load and the Europe passage price fell back to its opening rung. Round-trip
   * it in both directions, and check apply recomputes the displayed price.
   */
  {
    ColonizeWorldMap map;
    memset(&map, 0, sizeof(map)); /* map_alloc frees first */
    char err[256];
    if (!map_alloc(&map, 32, 32, err, sizeof(err))) {
      fprintf(stderr, "recruit_count roundtrip: map_alloc: %s\n", err);
      return 1;
    }
    ColonizeCol1Save save;
    col1_save_init(&save); /* template init frees first */
    if (!col1_bridge_init_template(&save, map.width, map.height, err, sizeof(err))) {
      fprintf(stderr, "recruit_count roundtrip: template: %s\n", err);
      map_free(&map);
      return 1;
    }
    save.head.difficulty = 3;
    save.nation[save.head.human_player & 3].recruit_count = 6;
    save.nation[save.head.human_player & 3].current_crosses = 0;
    save.nation[save.head.human_player & 3].needed_crosses = 9;

    static ColonizeUnitPool units;
    memset(&units, 0, sizeof(units));
    units_reset(&units);
    units_set_occupancy_map(NULL);
    ColonizeColonyPool colonies;
    colonies_init(&colonies);
    colonies_set_occupancy_map(NULL);
    static EuropeScreen europe;
    memset(&europe, 0, sizeof(europe));
    europe.cargo_count = 16;
    ColonizeCol1BridgeResult br;
    if (!col1_bridge_apply_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, &br, err, sizeof(err))) {
      fprintf(stderr, "recruit_count roundtrip: apply: %s\n", err);
      col1_save_free(&save);
      map_free(&map);
      return 1;
    }
    const int want_passage = europe_compute_recruit_passage(6, 3, 0, 9);
    if (europe.recruit_count != 6 || europe.recruit_passage != want_passage) {
      fprintf(
        stderr,
        "recruit_count roundtrip: apply gave count=%u passage=%d (want 6/%d)\n",
        (unsigned)europe.recruit_count,
        europe.recruit_passage,
        want_passage
      );
      col1_save_free(&save);
      map_free(&map);
      return 1;
    }
    europe.recruit_count = 9;
    if (!col1_bridge_capture_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, br.year, br.autumn, br.turn_number, br.human_nation, br.cursor_x, br.cursor_y, br.view_x, br.view_y, -1, true, err, sizeof(err))) {
      fprintf(stderr, "recruit_count roundtrip: capture: %s\n", err);
      col1_save_free(&save);
      map_free(&map);
      return 1;
    }
    if (save.nation[br.human_nation & 3].recruit_count != 9) {
      fprintf(
        stderr,
        "recruit_count roundtrip: capture kept %u (want 9)\n",
        (unsigned)save.nation[br.human_nation & 3].recruit_count
      );
      col1_save_free(&save);
      map_free(&map);
      return 1;
    }
    col1_save_free(&save);
    map_free(&map);
    fprintf(stderr, "recruit_count survives the col1 bridge both ways ok\n");
  }

  /*
   * port_bugs.md (trade_route_wagon.SAV): a wagon/ship on a trade route came back
   * from a save with no route at all, so game_trade_route_retarget bailed on
   * follow_unit_id == -1 and the unit just sat in the activation queue. DOS
   * keeps the cursor in the profession byte a route-running unit does not
   * use (unit +0x17 = DS:0x315b; FUN_1427_0f64/0f74 low nibble = trade_route
   * slot, FUN_1427_0f8e/0fa0 high nibble = stop index) — bridge both ways.
   */
  {
    ColonizeMsgCatalog names;
    assets_msg_init(&names);
    if (!assets_msg_load_file(&names, "COLONIZE/NAMES.TXT")) {
      fprintf(stderr, "trade-route cursor: NAMES.TXT load failed\n");
      return 1;
    }
    ColonizeWorldMap map;
    memset(&map, 0, sizeof(map));
    if (!map_alloc(&map, COLONIZE_COL1_MAP_W_STD, COLONIZE_COL1_MAP_H_STD, err, sizeof(err))) {
      fprintf(stderr, "trade-route cursor: map_alloc: %s\n", err);
      assets_msg_free(&names);
      return 1;
    }
    for (size_t i = 0; i < map.tile_count; ++i) {
      map.terrain[i] = 1; /* land */
    }
    ColonizeCol1Save save;
    col1_save_init(&save); /* template init frees first */
    if (!col1_bridge_init_template(&save, map.width, map.height, err, sizeof(err))) {
      fprintf(stderr, "trade-route cursor: template: %s\n", err);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    /* Slot 18 (past DOS's 12: divergences.unlimited_routes, slot bit 4 rides in
     * cursor bit 6) is a live two-stop route; slot 3 stays empty. */
    save.head.trade_route_count = 19;
    snprintf(save.trade_route[18].name, sizeof(save.trade_route[18].name), "%s", "Wagon Loop");
    save.trade_route[18].sea = 0;
    save.trade_route[18].dest_count = 2;
    save.trade_route[18].stop[0].colony_index = 0;
    save.trade_route[18].stop[1].colony_index = 1;

    static ColonizeUnitPool units;
    memset(&units, 0, sizeof(units));
    units_reset(&units);
    units_set_occupancy_map(NULL);
    if (!units_load_types(&units, &names)) {
      fprintf(stderr, "trade-route cursor: unit types failed\n");
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    units_set_occupancy_map(&map);
    const int wagon_t = units_find_type(&units, "Wagon Train");
    const int wagon = units_spawn(&units, wagon_t >= 0 ? wagon_t : 12, 20, 20);
    const int stray = units_spawn(&units, wagon_t >= 0 ? wagon_t : 12, 22, 20);
    ColonizeUnit* w = units_get(&units, wagon);
    ColonizeUnit* sv = units_get(&units, stray);
    if (!w || !sv) {
      fprintf(stderr, "trade-route cursor: spawns failed\n");
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    w->nation_id = 0;
    w->orders = UNITS_ORDER_TRADE_ROUTE;
    w->follow_unit_id = 18;
    w->col1_counter16 = 1;
    sv->nation_id = 0;
    sv->orders = UNITS_ORDER_TRADE_ROUTE;
    sv->follow_unit_id = 3; /* route with no stops */
    sv->col1_counter16 = 0;
    w->last_dir = -1; /* port_bugs.md #1046: full signed +0x314f byte round-trips */
    sv->last_dir = 8;
    const int wagon_x = w->x;
    const int wagon_y = w->y;
    const int stray_x = sv->x;
    const int stray_y = sv->y;

    ColonizeColonyPool colonies;
    colonies_init(&colonies);
    colonies_set_occupancy_map(NULL);
    static EuropeScreen europe;
    memset(&europe, 0, sizeof(europe));
    europe.cargo_count = 16;
    if (!col1_bridge_capture_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, 1492, 0, 1, 0, 20, 20, 20, 20, wagon, wagon < 0, err, sizeof(err))) {
      fprintf(stderr, "trade-route cursor: capture: %s\n", err);
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    {
      int packed = -1;
      for (uint16_t i = 0; i < save.head.unit_count; ++i) {
        if (save.unit[i].x == (uint8_t)wagon_x && save.unit[i].y == (uint8_t)wagon_y) {
          packed = (int)save.unit[i].profession;
        }
      }
      if (packed != ((1 << 6) | (1 << 4) | 2)) {
        fprintf(
          stderr, "trade-route cursor: capture packed 0x%02x (want 0x52)\n", (unsigned)packed
        );
        units_set_occupancy_map(NULL);
        col1_save_free(&save);
        map_free(&map);
        assets_msg_free(&names);
        return 1;
      }
    }

    static ColonizeUnitPool units2;
    memset(&units2, 0, sizeof(units2));
    units_reset(&units2);
    units_set_occupancy_map(NULL);
    if (!units_load_types(&units2, &names)) {
      fprintf(stderr, "trade-route cursor: unit types (2) failed\n");
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    ColonizeColonyPool colonies2;
    colonies_init(&colonies2);
    colonies_set_occupancy_map(NULL);
    static EuropeScreen europe2;
    memset(&europe2, 0, sizeof(europe2));
    europe2.cargo_count = 16;
    ColonizeWorldMap map2;
    memset(&map2, 0, sizeof(map2));
    ColonizeCol1BridgeResult br2;
    if (!col1_bridge_apply_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units2), .colonies=(ColonizeColonyPool*)(&colonies2), .map=(ColonizeWorldMap*)(&map2), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe2)}, &br2, err, sizeof(err))) {
      fprintf(stderr, "trade-route cursor: apply: %s\n", err);
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    int rc = 0;
    const ColonizeUnit* w2 = NULL;
    const ColonizeUnit* sv2 = NULL;
    for (int i = 0; i < units_slot_end(&units2); ++i) {
      const ColonizeUnit* u = &units2.units[i];
      if (!u || !u->active) {
        continue;
      }
      if (u->x == wagon_x && u->y == wagon_y) {
        w2 = u;
      } else if (u->x == stray_x && u->y == stray_y) {
        sv2 = u;
      }
    }
    if (!w2 || w2->orders != UNITS_ORDER_TRADE_ROUTE || w2->follow_unit_id != 18 ||
        w2->col1_counter16 != 1) {
      fprintf(
        stderr,
        "trade-route cursor: apply gave orders=%d route=%d stop=%d (want 2/18/1)\n",
        w2 ? w2->orders : -1,
        w2 ? w2->follow_unit_id : -1,
        w2 ? w2->col1_counter16 : -1
      );
      rc = 1;
    }
    if (!w2 || !sv2 || w2->last_dir != -1 || sv2->last_dir != 8) {
      fprintf(stderr, "facing byte: round-trip gave %d/%d (want -1/8)\n",
              w2 ? w2->last_dir : 99, sv2 ? sv2->last_dir : 99);
      rc = 1;
    }
    if (!sv2 || sv2->orders != UNITS_ORDER_NONE || sv2->follow_unit_id != -1) {
      fprintf(
        stderr,
        "trade-route cursor: empty route should drop the order (orders=%d route=%d)\n",
        sv2 ? sv2->orders : -1,
        sv2 ? sv2->follow_unit_id : -1
      );
      rc = 1;
    }
    units_set_occupancy_map(NULL);
    map_free(&map2);
    map_free(&map);
    col1_save_free(&save);
    assets_msg_free(&names);
    if (rc != 0) {
      return 1;
    }
    fprintf(stderr, "trade-route cursor survives the col1 bridge both ways ok\n");
  }

  /*
   * campaign4 trade-route regression: capture restores the raw DOS
   * +0x0c..+0x15 block a unit arrived with (brave counters, pioneer tools,
   * the wagon errand latch) and then overwrites only the hold slots the
   * runtime still fills. A carrier that has unloaded since the save was
   * applied therefore wrote its OLD cargo back out, and the next load handed
   * the wagon phantom goods that blocked every pickup — the route hauled
   * nothing and the source colonies piled up. The emptied carrier's slot
   * count must come back zero.
   */
  {
    ColonizeMsgCatalog names;
    assets_msg_init(&names);
    if (!assets_msg_load_file(&names, "COLONIZE/NAMES.TXT")) {
      fprintf(stderr, "stale hold: NAMES.TXT load failed\n");
      return 1;
    }
    ColonizeWorldMap map;
    memset(&map, 0, sizeof(map));
    if (!map_alloc(&map, COLONIZE_COL1_MAP_W_STD, COLONIZE_COL1_MAP_H_STD, err, sizeof(err))) {
      fprintf(stderr, "stale hold: map_alloc: %s\n", err);
      assets_msg_free(&names);
      return 1;
    }
    for (size_t i = 0; i < map.tile_count; ++i) {
      map.terrain[i] = 1; /* land */
    }
    ColonizeCol1Save save;
    col1_save_init(&save); /* template init frees first */
    if (!col1_bridge_init_template(&save, map.width, map.height, err, sizeof(err))) {
      fprintf(stderr, "stale hold: template: %s\n", err);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    static ColonizeUnitPool units;
    memset(&units, 0, sizeof(units));
    units_reset(&units);
    units_set_occupancy_map(NULL);
    if (!units_load_types(&units, &names)) {
      fprintf(stderr, "stale hold: unit types failed\n");
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    units_set_occupancy_map(&map);
    const int wagon_t = units_find_type(&units, "Wagon Train");
    const int wagon = units_spawn(&units, wagon_t >= 0 ? wagon_t : 12, 20, 20);
    ColonizeUnit* w0 = units_get(&units, wagon);
    if (!w0) {
      fprintf(stderr, "stale hold: wagon spawn failed\n");
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    w0->nation_id = 0;
    w0->hold_goods_type[0] = COLONIZE_CARGO_SILVER;
    w0->hold_goods_amount[0] = 70;
    w0->hold_goods_type[1] = COLONIZE_CARGO_SUGAR;
    w0->hold_goods_amount[1] = 44;

    ColonizeColonyPool colonies;
    colonies_init(&colonies);
    colonies_set_occupancy_map(NULL);
    static EuropeScreen europe;
    memset(&europe, 0, sizeof(europe));
    europe.cargo_count = 16;
    const ColonizeWorld w_out = {.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe)};
    if (!col1_bridge_capture_w(&w_out, 1492, 0, 1, 0, 20, 20, 20, 20, wagon, 0, err, sizeof(err))) {
      fprintf(stderr, "stale hold: capture (loaded): %s\n", err);
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }

    /* Round-trip through apply so the wagon carries the raw +0x0c..+0x15
     * block the capture side restores. */
    static ColonizeUnitPool units2;
    memset(&units2, 0, sizeof(units2));
    units_reset(&units2);
    units_set_occupancy_map(NULL);
    if (!units_load_types(&units2, &names)) {
      fprintf(stderr, "stale hold: unit types (2) failed\n");
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    ColonizeColonyPool colonies2;
    colonies_init(&colonies2);
    colonies_set_occupancy_map(NULL);
    static EuropeScreen europe2;
    memset(&europe2, 0, sizeof(europe2));
    europe2.cargo_count = 16;
    ColonizeWorldMap map2;
    memset(&map2, 0, sizeof(map2));
    ColonizeCol1BridgeResult br2;
    if (!col1_bridge_apply_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units2), .colonies=(ColonizeColonyPool*)(&colonies2), .map=(ColonizeWorldMap*)(&map2), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe2)}, &br2, err, sizeof(err))) {
      fprintf(stderr, "stale hold: apply: %s\n", err);
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    int rc = 0;
    int wid = -1;
    for (int i = 0; i < units_slot_end(&units2); ++i) {
      const ColonizeUnit* u = &units2.units[i];
      if (u && u->active && u->hold_goods_amount[0] == 70) {
        wid = u->id;
        break;
      }
    }
    ColonizeUnit* w2 = wid >= 0 ? units_get(&units2, wid) : NULL;
    if (!w2) {
      fprintf(stderr, "stale hold: apply did not restore the loaded wagon\n");
      rc = 1;
    } else {
      /* The route unloads the whole wagon at its next stop. */
      memset(w2->hold_goods_type, 0, sizeof(w2->hold_goods_type));
      memset(w2->hold_goods_amount, 0, sizeof(w2->hold_goods_amount));
      units_set_occupancy_map(&map2);
      if (!col1_bridge_capture_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units2), .colonies=(ColonizeColonyPool*)(&colonies2), .map=(ColonizeWorldMap*)(&map2), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe2)}, 1492, 0, 1, 0, 20, 20, 20, 20, wid, 0, err, sizeof(err))) {
        fprintf(stderr, "stale hold: capture (emptied): %s\n", err);
        rc = 1;
      } else {
        int found = -1;
        for (uint16_t i = 0; i < save.head.unit_count; ++i) {
          if (save.unit[i].type == 0x0c) {
            found = (int)i;
            break;
          }
        }
        if (found < 0) {
          fprintf(stderr, "stale hold: emptied wagon missing from the capture\n");
          rc = 1;
        } else if (save.unit[found].holds_occupied != 0) {
          /* Only the count: DOS (FUN_15eb_317c) leaves stale slot bytes past
           * it, and every reader gates on it. */
          fprintf(
            stderr,
            "stale hold: emptied wagon saved holds=%u (want 0)\n",
            (unsigned)save.unit[found].holds_occupied
          );
          rc = 1;
        }
      }
    }
    units_set_occupancy_map(NULL);
    map_free(&map2);
    map_free(&map);
    col1_save_free(&save);
    assets_msg_free(&names);
    if (rc != 0) {
      return 1;
    }
    fprintf(stderr, "emptied carrier holds do not resurrect stale cargo ok\n");
  }

  /*
   * Two file-driven decoder bounds, both on raw bytes an untrusted save can
   * carry (smell audit #72/#73):
   *
   *  - the trade-route cursor's low nibble spans 0..15 but only 12 routes
   *    exist, and the capture side writes UNITS_JOB_NONE (0x1c, low nibble
   *    12) into the profession byte of a route unit whose slot went stale —
   *    so nibbles 12..15 must decode to "no route", never index
   *    trade_route[] past its end;
   *  - a human ship docked in Europe must honor holds_occupied like every
   *    other hold decoder (savegame.md "Ship holds_occupied = goods only");
   *    the slots past it keep stale bytes from goods unloaded earlier and
   *    used to surface as phantom cargo in the harbor UI.
   */
  {
    ColonizeMsgCatalog names;
    assets_msg_init(&names);
    if (!assets_msg_load_file(&names, "COLONIZE/NAMES.TXT")) {
      fprintf(stderr, "decoder bounds: NAMES.TXT load failed\n");
      return 1;
    }
    ColonizeWorldMap map;
    memset(&map, 0, sizeof(map));
    if (!map_alloc(&map, COLONIZE_COL1_MAP_W_STD, COLONIZE_COL1_MAP_H_STD, err, sizeof(err))) {
      fprintf(stderr, "decoder bounds: map_alloc: %s\n", err);
      assets_msg_free(&names);
      return 1;
    }
    for (size_t i = 0; i < map.tile_count; ++i) {
      map.terrain[i] = 1; /* land */
    }
    ColonizeCol1Save save;
    col1_save_init(&save); /* template init frees first */
    if (!col1_bridge_init_template(&save, map.width, map.height, err, sizeof(err))) {
      fprintf(stderr, "decoder bounds: template: %s\n", err);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    /* Slot 0 is a live land route so a valid cursor still decodes; the
     * nibbles under test (12..15) point past trade_route[] entirely. */
    save.head.trade_route_count = 1;
    snprintf(save.trade_route[0].name, sizeof(save.trade_route[0].name), "%s", "Loop");
    save.trade_route[0].sea = 0;
    save.trade_route[0].dest_count = 2;
    save.trade_route[0].stop[0].colony_index = 0;
    save.trade_route[0].stop[1].colony_index = 1;

    static ColonizeUnitPool units;
    memset(&units, 0, sizeof(units));
    units_reset(&units);
    units_set_occupancy_map(NULL);
    if (!units_load_types(&units, &names)) {
      fprintf(stderr, "decoder bounds: unit types failed\n");
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    units_set_occupancy_map(&map);
    const int wagon_t = units_find_type(&units, "Wagon Train");
    const int galleon_t = units_find_type(&units, "Galleon");
    if (wagon_t != 0x0c || galleon_t != 0x0f) {
      fprintf(stderr, "decoder bounds: pool types wagon=%d galleon=%d (want 12/15)\n",
              wagon_t, galleon_t);
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    /* Capture allocates the record array; the raw bytes under test are then
     * written straight into it (a hand-edited or older save's contents). */
    const int stray_x[4] = {20, 22, 24, 26};
    const int stray_y = 20;
    for (int k = 0; k < 4; ++k) {
      const int id = units_spawn(&units, wagon_t, stray_x[k], stray_y);
      ColonizeUnit* u = units_get(&units, id);
      if (!u) {
        fprintf(stderr, "decoder bounds: wagon spawn %d failed\n", k);
        units_set_occupancy_map(NULL);
        col1_save_free(&save);
        map_free(&map);
        assets_msg_free(&names);
        return 1;
      }
      u->nation_id = 0;
      u->orders = UNITS_ORDER_NONE;
    }
    const int ship_id = units_spawn(&units, galleon_t, 30, 20);
    ColonizeUnit* shu = units_get(&units, ship_id);
    if (!shu) {
      fprintf(stderr, "decoder bounds: ship spawn failed\n");
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    shu->nation_id = 0;

    ColonizeColonyPool colonies;
    colonies_init(&colonies);
    colonies_set_occupancy_map(NULL);
    static EuropeScreen europe;
    memset(&europe, 0, sizeof(europe));
    europe.cargo_count = 16;
    if (!col1_bridge_capture_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, 1492, 0, 1, 0, 20, 20, 20, 20, -1, true, err, sizeof(err))) {
      fprintf(stderr, "decoder bounds: capture: %s\n", err);
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    if (save.head.unit_count < 5) {
      fprintf(stderr, "decoder bounds: unit_count %u (want >= 5)\n",
              (unsigned)save.head.unit_count);
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    /* Stamp the raw records: four land units on trade-route orders whose
     * cursor nibble is out of range, and the Galleon parked in the Europe
     * port lane (236 + human nation; 228/232 + n are the westbound Bound
     * lanes and 240/244 + n the eastbound Expected ones — port_bugs.md #489) with
     * one real hold and five stale ones. */
    int stamped = 0;
    bool ship_stamped = false;
    for (uint16_t i = 0; i < save.head.unit_count; ++i) {
      ColonizeCol1Unit* r = &save.unit[i];
      if (r->y != (uint8_t)stray_y) {
        continue;
      }
      for (int k = 0; k < 4; ++k) {
        if (r->x == (uint8_t)stray_x[k]) {
          r->orders = (uint8_t)UNITS_ORDER_TRADE_ROUTE;
          r->profession = (uint8_t)(((k & 0x0f) << 4) | (12 + k)); /* nibble 12..15 */
          stamped++;
        }
      }
      if (r->x == 30) {
        r->type = 15; /* Galleon: the 13..18 ship band the lane decoder wants */
        r->nation_id = 0;
        r->x = 236; /* Europe port lane (236 + human nation 0) */
        r->y = 0;
        r->orders = 0;
        r->profession = 0;
        r->holds_occupied = 1;
        r->cargo_item_0 = 4;
        r->cargo_item_1 = 5;
        r->cargo_item_2 = 6;
        r->cargo_item_3 = 7;
        r->cargo_item_4 = 8;
        r->cargo_item_5 = 9;
        r->cargo_hold[0] = 60;
        r->cargo_hold[1] = 11; /* stale bytes past holds_occupied */
        r->cargo_hold[2] = 22;
        r->cargo_hold[3] = 33;
        r->cargo_hold[4] = 44;
        r->cargo_hold[5] = 55;
        ship_stamped = true;
      }
    }
    if (stamped != 4 || !ship_stamped) {
      fprintf(stderr, "decoder bounds: stamped %d wagons ship=%d\n", stamped, (int)ship_stamped);
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }

    static ColonizeUnitPool units2;
    memset(&units2, 0, sizeof(units2));
    units_reset(&units2);
    units_set_occupancy_map(NULL);
    if (!units_load_types(&units2, &names)) {
      fprintf(stderr, "decoder bounds: unit types (2) failed\n");
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    ColonizeColonyPool colonies2;
    colonies_init(&colonies2);
    colonies_set_occupancy_map(NULL);
    static EuropeScreen europe2;
    memset(&europe2, 0, sizeof(europe2));
    europe2.cargo_count = 16;
    ColonizeWorldMap map2;
    memset(&map2, 0, sizeof(map2));
    ColonizeCol1BridgeResult br2;
    if (!col1_bridge_apply_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units2), .colonies=(ColonizeColonyPool*)(&colonies2), .map=(ColonizeWorldMap*)(&map2), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe2)}, &br2, err, sizeof(err))) {
      fprintf(stderr, "decoder bounds: apply: %s\n", err);
      units_set_occupancy_map(NULL);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    int rc = 0;
    int seen = 0;
    for (int i = 0; i < units_slot_end(&units2); ++i) {
      const ColonizeUnit* u = &units2.units[i];
      if (!u || !u->active || u->y != stray_y) {
        continue;
      }
      bool is_stray = false;
      for (int k = 0; k < 4; ++k) {
        if (u->x == stray_x[k]) {
          is_stray = true;
        }
      }
      if (!is_stray) {
        continue;
      }
      seen++;
      if (u->orders != UNITS_ORDER_NONE || u->follow_unit_id != -1) {
        fprintf(stderr,
                "decoder bounds: out-of-range route nibble kept the order at x=%d "
                "(orders=%d route=%d)\n",
                u->x, u->orders, u->follow_unit_id);
        rc = 1;
      }
    }
    if (seen != 4) {
      fprintf(stderr, "decoder bounds: %d of 4 stray wagons came back\n", seen);
      rc = 1;
    }
    if (europe2.harbor_ships != 1) {
      fprintf(stderr, "decoder bounds: harbor_ships %d (want 1)\n", europe2.harbor_ships);
      rc = 1;
    } else {
      const EuropeHarborShip* hs = &europe2.harbor[0];
      if (hs->hold_goods_amount[0] != 60 || hs->hold_goods_type[0] != 4) {
        fprintf(stderr, "decoder bounds: docked hold 0 = %d x type %d (want 60 x 4)\n",
                hs->hold_goods_amount[0], hs->hold_goods_type[0]);
        rc = 1;
      }
      for (int h = 1; h < EUROPE_SHIP_CARGO_MAX; ++h) {
        if (hs->hold_goods_amount[h] != 0 || hs->hold_goods_type[h] != 0) {
          fprintf(stderr,
                  "decoder bounds: docked ship imported stale hold %d (%d x type %d) past "
                  "holds_occupied=1\n",
                  h, hs->hold_goods_amount[h], hs->hold_goods_type[h]);
          rc = 1;
        }
      }
    }
    units_set_occupancy_map(NULL);
    map_free(&map2);
    map_free(&map);
    col1_save_free(&save);
    assets_msg_free(&names);
    if (rc != 0) {
      return 1;
    }
    fprintf(stderr, "col1 decoder bounds (route nibble / docked holds) ok\n");
  }

  /*
   * port_bugs.md #902: a Europe passenger with no assigned profession (the
   * default cargo_professions[] value, -1 — e.g. a founding-father grant
   * pushed without a profession array) must export as UNITS_JOB_NONE
   * (0x1c), the DOS "no skill" sentinel, not @JOB 0 (Expert Farmer).
   */
  {
    ColonizeMsgCatalog names;
    assets_msg_init(&names);
    if (!assets_msg_load_file(&names, "COLONIZE/NAMES.TXT")) {
      fprintf(stderr, "passenger no-profession: NAMES.TXT load failed\n");
      return 1;
    }
    static ColonizeUnitPool units;
    memset(&units, 0, sizeof(units));
    units_reset(&units);
    units_set_occupancy_map(NULL);
    if (!units_load_types(&units, &names)) {
      fprintf(stderr, "passenger no-profession: unit types failed\n");
      assets_msg_free(&names);
      return 1;
    }
    const int colonist_ti = units_kind_type_index(&units, UNITS_KIND_COLONIST);
    if (colonist_ti < 0) {
      fprintf(stderr, "passenger no-profession: no colonist type\n");
      units_set_occupancy_map(NULL);
      assets_msg_free(&names);
      return 1;
    }
    ColonizeColonyPool colonies;
    colonies_init(&colonies);
    colonies_set_occupancy_map(NULL);
    char err[256];
    ColonizeWorldMap map;
    memset(&map, 0, sizeof(map));
    if (!map_alloc(&map, COLONIZE_COL1_MAP_W_STD, COLONIZE_COL1_MAP_H_STD, err, sizeof(err))) {
      fprintf(stderr, "passenger no-profession: map_alloc: %s\n", err);
      units_set_occupancy_map(NULL);
      assets_msg_free(&names);
      return 1;
    }
    for (size_t i = 0; i < map.tile_count; ++i) {
      map.terrain[i] = 1; /* land */
    }
    static EuropeScreen europe;
    memset(&europe, 0, sizeof(europe));
    europe.cargo_count = 16;
    europe.harbor_ships = 1;
    EuropeHarborShip* hs = &europe.harbor[0];
    memset(hs, 0, sizeof(*hs));
    hs->type_index = units_find_type(&units, "Caravel");
    hs->cargo_count = 1;
    hs->cargo_types[0] = colonist_ti;
    hs->cargo_professions[0] = -1; /* unset -- default from europe.c */
    hs->cargo_treasure_gold[0] = 0;
    ColonizeCol1Save save;
    col1_save_init(&save); /* template init frees first */
    if (!col1_bridge_init_template(&save, map.width, map.height, err, sizeof(err))) {
      fprintf(stderr, "passenger no-profession: template: %s\n", err);
      units_set_occupancy_map(NULL);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    if (!col1_bridge_capture_w(
          &(ColonizeWorld){
            .units = (ColonizeUnitPool*)(&units),
            .colonies = (ColonizeColonyPool*)(&colonies),
            .map = (ColonizeWorldMap*)(&map),
            .col1 = (ColonizeCol1Save*)(&save),
            .col1_ok = true,
            .europe = (EuropeScreen*)(&europe),
          },
          1492, 0, 1, 0, 20, 20, 20, 20, -1, true, err, sizeof(err)
        )) {
      fprintf(stderr, "passenger no-profession: capture: %s\n", err);
      units_set_occupancy_map(NULL);
      assets_msg_free(&names);
      return 1;
    }
    int rc = 0;
    int seen = 0;
    for (uint16_t i = 0; i < save.head.unit_count; ++i) {
      const ColonizeCol1Unit* u = &save.unit[i];
      if (u->type == (uint8_t)colonist_ti && u->x == 236) {
        seen++;
        if (u->profession != UNITS_JOB_NONE) {
          fprintf(
            stderr,
            "passenger no-profession: profession=%u want %u (UNITS_JOB_NONE)\n",
            (unsigned)u->profession,
            (unsigned)UNITS_JOB_NONE
          );
          rc = 1;
        }
      }
    }
    if (seen < 1) {
      fprintf(stderr, "passenger no-profession: passenger not found in export\n");
      rc = 1;
    }
    units_set_occupancy_map(NULL);
    map_free(&map);
    col1_save_free(&save);
    assets_msg_free(&names);
    if (rc != 0) {
      return 1;
    }
    fprintf(stderr, "col1 passenger no-profession -> UNITS_JOB_NONE ok\n");
  }

  /*
   * Legacy-port harbor fallback (col1_bridge_apply_w): before the DOS-lane
   * fix, a docked (harbor) human ship was written at 228+n with voyage
   * counter 0 and goto (0,0) — the old, DOS-wrong assignment (228+n is
   * really the last westbound Bound lane; genuine Bound records there always
   * carry a nonzero landfall goto, see COLONY06 above). Live player saves
   * under port_saves/ carry that old shape; the importer must still land
   * them in the harbor, not treat them as "lands next tick". A record at
   * 228+n with a real (nonzero) goto is unambiguous DOS Bound and must stay
   * Bound.
   */
  {
    ColonizeMsgCatalog names;
    assets_msg_init(&names);
    if (!assets_msg_load_file(&names, "COLONIZE/NAMES.TXT")) {
      fprintf(stderr, "legacy harbor fallback: NAMES.TXT load failed\n");
      return 1;
    }
    ColonizeCol1Save save;
    col1_save_init(&save); /* template init frees first */
    if (!col1_bridge_init_template(
          &save, COLONIZE_COL1_MAP_W_STD, COLONIZE_COL1_MAP_H_STD, err, sizeof(err)
        )) {
      fprintf(stderr, "legacy harbor fallback: template: %s\n", err);
      assets_msg_free(&names);
      return 1;
    }
    save.head.unit_count = 1;
    save.unit = calloc(1, sizeof(ColonizeCol1Unit));
    if (!save.unit) {
      fprintf(stderr, "legacy harbor fallback: oom unit\n");
      col1_save_free(&save);
      assets_msg_free(&names);
      return 1;
    }
    save.owned = true;
    ColonizeCol1Unit* r = &save.unit[0];
    r->type = 15; /* Galleon */
    r->nation_id = 0; /* human (Governor control == 0, set by the template) */
    r->x = 228; /* 228+n, n=0 */
    r->y = 0;
    r->col1_counter16 = 0;
    r->goto_x = 0;
    r->goto_y = 0;
    r->transport_chain.prev_unit_idx = -1;
    r->transport_chain.next_unit_idx = -1;

    /* rc = 1: legacy shape (counter 0, goto (0,0)) -> harbor.
     * rc = 2: DOS-shaped Bound (nonzero goto) -> stays bound. */
    for (int variant = 0; variant < 2; ++variant) {
      if (variant == 1) {
        r->goto_x = 53;
        r->goto_y = 56;
      }
      ColonizeWorldMap map;
      memset(&map, 0, sizeof(map));
      if (!map_alloc(&map, COLONIZE_COL1_MAP_W_STD, COLONIZE_COL1_MAP_H_STD, err, sizeof(err))) {
        fprintf(stderr, "legacy harbor fallback: map_alloc: %s\n", err);
        col1_save_free(&save);
        assets_msg_free(&names);
        return 1;
      }
      static ColonizeUnitPool units;
      memset(&units, 0, sizeof(units));
      units_reset(&units);
      units_set_occupancy_map(NULL);
      if (!units_load_types(&units, &names)) {
        fprintf(stderr, "legacy harbor fallback: unit types failed\n");
        map_free(&map);
        col1_save_free(&save);
        assets_msg_free(&names);
        return 1;
      }
      units_set_occupancy_map(&map);
      ColonizeColonyPool colonies;
      colonies_init(&colonies);
      colonies_set_occupancy_map(NULL);
      static EuropeScreen europe;
      memset(&europe, 0, sizeof(europe));
      europe.cargo_count = 16;
      ColonizeCol1BridgeResult br;
      founding_fathers_reset();
      if (!col1_bridge_apply_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, &br, err, sizeof(err))) {
        fprintf(stderr, "legacy harbor fallback: apply variant %d failed: %s\n", variant, err);
        units_set_occupancy_map(NULL);
        map_free(&map);
        col1_save_free(&save);
        assets_msg_free(&names);
        return 1;
      }
      if (variant == 0) {
        if (europe.harbor_ships != 1 || europe.bound_ships != 0) {
          fprintf(stderr, "legacy harbor fallback: variant 0 harbor=%d bound=%d (want 1/0)\n",
                  europe.harbor_ships, europe.bound_ships);
          units_set_occupancy_map(NULL);
          map_free(&map);
          col1_save_free(&save);
          assets_msg_free(&names);
          return 1;
        }
      } else {
        if (europe.harbor_ships != 0 || europe.bound_ships != 1 ||
            europe.bound[0].exit_x != 53 || europe.bound[0].exit_y != 56) {
          fprintf(
            stderr,
            "legacy harbor fallback: variant 1 harbor=%d bound=%d exit=(%d,%d) (want 0/1/53/56)\n",
            europe.harbor_ships, europe.bound_ships, europe.bound[0].exit_x,
            europe.bound[0].exit_y
          );
          units_set_occupancy_map(NULL);
          map_free(&map);
          col1_save_free(&save);
          assets_msg_free(&names);
          return 1;
        }
      }
      units_set_occupancy_map(NULL);
      map_free(&map);
    }
    col1_save_free(&save);
    assets_msg_free(&names);
    fprintf(stderr, "col1 legacy-port harbor fallback ok\n");
  }

  /*
   * C12-B2: a docked hull keeps its own exit tile in +0x314d/+0x314e
   * (original_saves/colony-prod-tests/COLONY01-dutch2-t1.SAV: goto (50,15),
   * nation +0x32 = 52). A ship bought in Europe takes the nation tile at
   * purchase (FUN_38fd_4b50 raw 64895-64896). Both survive capture + apply.
   */
  {
    ColonizeMsgCatalog names;
    assets_msg_init(&names);
    if (!assets_msg_load_file(&names, "COLONIZE/NAMES.TXT")) {
      fprintf(stderr, "docked exit: NAMES.TXT load failed\n");
      return 1;
    }
    ColonizeWorldMap map;
    memset(&map, 0, sizeof(map));
    if (!map_alloc(&map, COLONIZE_COL1_MAP_W_STD, COLONIZE_COL1_MAP_H_STD, err, sizeof(err))) {
      fprintf(stderr, "docked exit: map_alloc: %s\n", err);
      assets_msg_free(&names);
      return 1;
    }
    for (size_t i = 0; i < map.tile_count; ++i) {
      map.terrain[i] = 1;
    }
    static ColonizeUnitPool units;
    memset(&units, 0, sizeof(units));
    units_reset(&units);
    units_set_occupancy_map(NULL);
    if (!units_load_types(&units, &names)) {
      fprintf(stderr, "docked exit: unit types failed\n");
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    ColonizeColonyPool colonies;
    colonies_init(&colonies);
    colonies_set_occupancy_map(NULL);
    EuropeScreen* eu = (EuropeScreen*)calloc(2, sizeof(EuropeScreen));
    ColonizeCol1Save save;
    col1_save_init(&save); /* template init frees first */
    int rc = 0;
    if (!eu || !col1_bridge_init_template(&save, map.width, map.height, err, sizeof(err))) {
      fprintf(stderr, "docked exit: template/oom\n");
      free(eu);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    eu[0].cargo_count = 16;
    eu[0].gold = 5000;
    eu[0].last_exit_x = 2;
    eu[0].last_exit_y = 50;
    eu[0].last_exit_east = false;
    eu[0].last_exit_valid = true;
    eu[0].purchase_count = 1;
    eu[0].purchase[0].is_ship = true;
    eu[0].purchase[0].kind = UNITS_KIND_CARAVEL; /* @UNIT row identity, as europe_pool.c k_purchase_opts fills it */
    snprintf(eu[0].purchase[0].name, sizeof(eu[0].purchase[0].name), "Caravel");
    if (!europe_purchase_commit(&eu[0], 0, 1000, NULL) || eu[0].harbor[0].exit_x != 2 ||
        eu[0].harbor[0].exit_y != 50 || eu[0].harbor[0].exit_east) {
      fprintf(stderr, "docked exit: purchase stamp (%d,%d)\n", eu[0].harbor[0].exit_x,
              eu[0].harbor[0].exit_y);
      rc = 1;
    }
    (void)europe_harbor_push(&eu[0], units_find_type(&units, "Galleon"), "Galleon", NULL, 0,
                             NULL, NULL);
    eu[0].harbor[1].exit_x = 40;
    eu[0].harbor[1].exit_y = 20;
    eu[0].harbor[1].exit_east = true;
    eu[0].harbor[1].damaged = true; /* #1381c: under repair in port */
    eu[0].harbor[1].repair_counter = 6;
    /* +0x314a crosses with the hull: the Galleon is bound to a live colony,
     * the Caravel to none (original_saves: 11/16 human lane ships bound). */
    for (int y = 1; y < (int)map.height - 1 && eu[0].harbor[1].origin_plus1 == 0; ++y) {
      for (int x = 1; x < (int)map.width - 1 && eu[0].harbor[1].origin_plus1 == 0; ++x) {
        if (map_tile_is_land(&map, x, y) && colonies_can_found(&colonies, &map, x, y)) {
          eu[0].harbor[1].origin_plus1 = colonies_found(&colonies, &map, x, y, 0, 0, -1, 0, 0, 0) + 1;
        }
      }
    }
    if (eu[0].harbor[1].origin_plus1 <= 0) {
      fprintf(stderr, "docked exit: no colony for origin\n");
      rc = 1;
    }
    if (rc == 0 &&
        !col1_bridge_capture_w(
          &(ColonizeWorld){.units = &units, .colonies = &colonies, .map = &map, .col1 = &save,
                           .col1_ok = true, .europe = &eu[0]},
          1492, 0, 1, 0, 20, 20, 20, 20, -1, true, err, sizeof(err)
        )) {
      fprintf(stderr, "docked exit: capture: %s\n", err);
      rc = 1;
    }
    if (rc == 0) {
      int seen = 0;
      for (uint16_t i = 0; i < save.head.unit_count; ++i) {
        const ColonizeCol1Unit* u = &save.unit[i];
        if (u->x == 236 && u->type >= 13 && u->type <= 18) {
          seen++;
          const bool galleon = u->type == (uint8_t)units_find_type(&units, "Galleon");
          if (u->goto_x != (galleon ? 40 : 2) || u->goto_y != (galleon ? 20 : 50)) {
            fprintf(stderr, "docked exit: export goto (%u,%u)\n", u->goto_x, u->goto_y);
            rc = 1;
          }
          if (u->origin != (galleon ? 0 : 0xff)) {
            fprintf(stderr, "docked exit: export origin %u\n", u->origin);
            rc = 1;
          }
          if (u->ship_damaged != galleon || u->col1_counter16 != (galleon ? 6 : 0)) {
            fprintf(stderr, "docked exit: export damage %u counter %u\n", u->ship_damaged,
                    u->col1_counter16);
            rc = 1;
          }
        }
      }
      if (seen != 2) {
        fprintf(stderr, "docked exit: %d docked hulls exported (want 2)\n", seen);
        rc = 1;
      }
    }
    if (rc == 0) {
      units_reset(&units);
      (void)units_load_types(&units, &names);
      units_set_occupancy_map(&map);
      colonies_init(&colonies);
      colonies_set_occupancy_map(NULL);
      eu[1].cargo_count = 16;
      ColonizeCol1BridgeResult br;
      founding_fathers_reset();
      if (!col1_bridge_apply_w(
            &(ColonizeWorld){.units = &units, .colonies = &colonies, .map = &map, .col1 = &save,
                             .col1_ok = true, .europe = &eu[1]},
            &br, err, sizeof(err)
          ) ||
          eu[1].harbor_ships != 2) {
        fprintf(stderr, "docked exit: apply: %s harbor %d\n", err, eu[1].harbor_ships);
        rc = 1;
      }
      for (int k = 0; rc == 0 && k < 2; ++k) {
        const EuropeHarborShip* hs = &eu[1].harbor[k];
        const bool galleon = strcmp(hs->name, eu[0].harbor[1].name) == 0;
        if (hs->exit_x != (galleon ? 40 : 2) || hs->exit_y != (galleon ? 20 : 50) ||
            hs->exit_east != galleon || hs->damaged != galleon ||
            hs->repair_counter != (galleon ? 6 : 0) || hs->origin_plus1 != (galleon ? 1 : 0)) {
          fprintf(stderr, "docked exit: import %s (%d,%d)\n", hs->name, hs->exit_x, hs->exit_y);
          rc = 1;
        }
      }
    }
    units_set_occupancy_map(NULL);
    map_free(&map);
    col1_save_free(&save);
    assets_msg_free(&names);
    free(eu);
    if (rc != 0) {
      return 1;
    }
    fprintf(stderr, "col1 docked ship exit tile round-trip ok\n");
  }

  /*
   * Wagon village-errand latch (DOS +0x3158 = unit_index*0x1c + 0x3158, unit
   * array base DS:0x3144 → COL1 record +0x14 = ColonizeCol1Unit.cargo_hold[4])
   * must round-trip: a wagon the 20e6 load matrix put on a village errand
   * (viceroy_unpacked.c:84817 writes 1) still has the errand after save+load,
   * and the same byte on a sea type stays a real cargo hold (DOS only ever
   * touches +0x3158 for type 0x0c — reads at :85154 / :89943 are behind
   * `type == '\f'`, spawn-init clear at :7752 likewise).
   */
  {
    ColonizeMsgCatalog names;
    assets_msg_init(&names);
    if (!assets_msg_load_file(&names, "COLONIZE/NAMES.TXT")) {
      fprintf(stderr, "wagon errand latch: NAMES.TXT load failed\n");
      return 1;
    }
    ColonizeWorldMap map;
    memset(&map, 0, sizeof(map));
    if (!map_alloc(&map, COLONIZE_COL1_MAP_W_STD, COLONIZE_COL1_MAP_H_STD, err, sizeof(err))) {
      fprintf(stderr, "wagon errand latch: map_alloc: %s\n", err);
      assets_msg_free(&names);
      return 1;
    }
    for (size_t i = 0; i < map.tile_count; ++i) {
      map.terrain[i] = 1; /* land */
    }
    ColonizeCol1Save save;
    col1_save_init(&save); /* template init frees first */
    if (!col1_bridge_init_template(&save, map.width, map.height, err, sizeof(err))) {
      fprintf(stderr, "wagon errand latch: template: %s\n", err);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }

    static ColonizeUnitPool units;
    memset(&units, 0, sizeof(units));
    units_reset(&units);
    units_set_occupancy_map(NULL);
    if (!units_load_types(&units, &names)) {
      fprintf(stderr, "wagon errand latch: unit types failed\n");
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    const int wagon_t = units_find_type(&units, "Wagon Train");
    const int galleon_t = units_find_type(&units, "Galleon");
    if (wagon_t != 0x0c || galleon_t != 0x0f) {
      fprintf(
        stderr, "wagon errand latch: NAMES pool types wagon=%d galleon=%d (want 12/15)\n",
        wagon_t, galleon_t
      );
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    const int errand = units_spawn(&units, wagon_t, 20, 20);
    const int plain = units_spawn(&units, wagon_t, 24, 20);
    const int ship = units_spawn(&units, galleon_t, 22, 20);
    ColonizeUnit* we = units_get(&units, errand);
    ColonizeUnit* wp = units_get(&units, plain);
    ColonizeUnit* sh = units_get(&units, ship);
    if (!we || !wp || !sh) {
      fprintf(stderr, "wagon errand latch: spawns failed\n");
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    we->nation_id = 0;
    wp->nation_id = 0;
    sh->nation_id = 0;
    /* Five goods aboard the Galleon: the fifth lands in cargo_hold[4], the
     * very byte the wagon latch claims on land — it must survive untouched. */
    for (int h = 0; h < 5; ++h) {
      sh->hold_goods_type[h] = h;
      sh->hold_goods_amount[h] = (uint8_t)(10 + h * 10);
    }
    /* Simulate the 20e6 load-matrix write (ai_euro.c: s_20e6_wagon_errand). */
    ai_euro_wagon_errand_set(errand, 1);
    ai_euro_wagon_errand_set(plain, 0);

    ColonizeColonyPool colonies;
    colonies_init(&colonies);
    colonies_set_occupancy_map(NULL);
    static EuropeScreen europe;
    memset(&europe, 0, sizeof(europe));
    europe.cargo_count = 16;
    if (!col1_bridge_capture_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, 1492, 0, 1, 0, 20, 20, 20, 20, -1, true, err, sizeof(err))) {
      fprintf(stderr, "wagon errand latch: capture: %s\n", err);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    int rc = 0;
    for (uint16_t i = 0; i < save.head.unit_count; ++i) {
      const ColonizeCol1Unit* cu = &save.unit[i];
      if (cu->x == 20 && cu->y == 20 && cu->cargo_hold[4] != 1) {
        fprintf(
          stderr, "wagon errand latch: capture wrote +0x14=%u on the errand wagon (want 1)\n",
          (unsigned)cu->cargo_hold[4]
        );
        rc = 1;
      }
      if (cu->x == 24 && cu->y == 20 && cu->cargo_hold[4] != 0) {
        fprintf(
          stderr, "wagon errand latch: capture wrote +0x14=%u on the plain wagon (want 0)\n",
          (unsigned)cu->cargo_hold[4]
        );
        rc = 1;
      }
      if (cu->x == 22 && cu->y == 20 && (cu->cargo_hold[4] != 50 || cu->holds_occupied != 5)) {
        fprintf(
          stderr, "wagon errand latch: ship hold[4]=%u holds=%u (want 50/5)\n",
          (unsigned)cu->cargo_hold[4], (unsigned)cu->holds_occupied
        );
        rc = 1;
      }
    }
    if (rc != 0) {
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    /* Poison the live latches so only the save can restore them. */
    ai_euro_wagon_errand_set(errand, 0);
    ai_euro_wagon_errand_set(plain, 1);

    static ColonizeUnitPool units2;
    memset(&units2, 0, sizeof(units2));
    units_reset(&units2);
    units_set_occupancy_map(NULL);
    if (!units_load_types(&units2, &names)) {
      fprintf(stderr, "wagon errand latch: unit types (2) failed\n");
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    ColonizeColonyPool colonies2;
    colonies_init(&colonies2);
    colonies_set_occupancy_map(NULL);
    static EuropeScreen europe2;
    memset(&europe2, 0, sizeof(europe2));
    europe2.cargo_count = 16;
    ColonizeWorldMap map2;
    memset(&map2, 0, sizeof(map2));
    ColonizeCol1BridgeResult br2;
    if (!col1_bridge_apply_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units2), .colonies=(ColonizeColonyPool*)(&colonies2), .map=(ColonizeWorldMap*)(&map2), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe2)}, &br2, err, sizeof(err))) {
      fprintf(stderr, "wagon errand latch: apply: %s\n", err);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    const ColonizeUnit* we2 = NULL;
    const ColonizeUnit* wp2 = NULL;
    const ColonizeUnit* sh2 = NULL;
    for (int i = 0; i < units_slot_end(&units2); ++i) {
      const ColonizeUnit* u = &units2.units[i];
      if (!u || !u->active) {
        continue;
      }
      if (u->x == 20 && u->y == 20) {
        we2 = u;
      } else if (u->x == 24 && u->y == 20) {
        wp2 = u;
      } else if (u->x == 22 && u->y == 20) {
        sh2 = u;
      }
    }
    if (!we2 || !wp2 || !sh2) {
      fprintf(stderr, "wagon errand latch: apply lost a unit\n");
      rc = 1;
    } else {
      if (ai_euro_wagon_errand_get(we2->id) != 1) {
        fprintf(
          stderr, "wagon errand latch: errand dropped by the round trip (got %u)\n",
          (unsigned)ai_euro_wagon_errand_get(we2->id)
        );
        rc = 1;
      }
      if (ai_euro_wagon_errand_get(wp2->id) != 0) {
        fprintf(stderr, "wagon errand latch: plain wagon came back on an errand\n");
        rc = 1;
      }
      if (ai_euro_wagon_errand_get(sh2->id) != 0) {
        fprintf(stderr, "wagon errand latch: ship must never seed the land latch\n");
        rc = 1;
      }
      if (sh2->hold_goods_amount[4] != 50 || sh2->hold_goods_type[4] != 4) {
        fprintf(
          stderr, "wagon errand latch: ship hold 4 came back type=%d amt=%d (want 4/50)\n",
          sh2->hold_goods_type[4], sh2->hold_goods_amount[4]
        );
        rc = 1;
      }
    }
    map_free(&map2);
    map_free(&map);
    col1_save_free(&save);
    assets_msg_free(&names);
    if (rc != 0) {
      return 1;
    }
    fprintf(stderr, "wagon village-errand latch survives the col1 bridge both ways ok\n");
  }

  /*
   * moves_spent (+0x05) for exhausted Euro LAND units — smell #75.
   *
   * DOS clears DS:0x3149 only at the top of a calendar tick (year_loop
   * mid-pass), never when a nation's day ends, so a save taken while the
   * human is in Move Pieces carries live spent bytes: valid-lategame
   * COLONY02 (human = Dutch, nation 3) has AI nation 1 holding 11 Dragoons
   * at 12 thirds and 7 Soldiers at 3 — each unit's full allotment — while
   * the human's own unmoved units sit at 0. Exporting 0 for an exhausted
   * land unit refunded a whole turn of movement on save+reload.
   *
   * Sentry/Fortified keep their real MP overnight (port_bugs.md #715): an
   * overnight park exports what it holds, a zero is a spend.
   */
  {
    ColonizeMsgCatalog names;
    assets_msg_init(&names);
    if (!assets_msg_load_file(&names, "COLONIZE/NAMES.TXT")) {
      fprintf(stderr, "moves_spent export: NAMES.TXT load failed\n");
      return 1;
    }
    ColonizeWorldMap map;
    memset(&map, 0, sizeof(map));
    if (!map_alloc(&map, COLONIZE_COL1_MAP_W_STD, COLONIZE_COL1_MAP_H_STD, err, sizeof(err))) {
      fprintf(stderr, "moves_spent export: map_alloc: %s\n", err);
      assets_msg_free(&names);
      return 1;
    }
    for (size_t i = 0; i < map.tile_count; ++i) {
      map.terrain[i] = 1; /* land */
    }
    ColonizeCol1Save save;
    col1_save_init(&save); /* template init frees first */
    if (!col1_bridge_init_template(&save, map.width, map.height, err, sizeof(err))) {
      fprintf(stderr, "moves_spent export: template: %s\n", err);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }

    static ColonizeUnitPool units;
    memset(&units, 0, sizeof(units));
    units_reset(&units);
    units_set_occupancy_map(NULL);
    if (!units_load_types(&units, &names)) {
      fprintf(stderr, "moves_spent export: unit types failed\n");
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    const int colonist_t = units_find_type(&units, "Colonists");
    const int dragoon_t = units_find_type(&units, "Dragoons");
    if (colonist_t != 0 || dragoon_t != 4) {
      fprintf(
        stderr, "moves_spent export: pool types colonist=%d dragoon=%d (want 0/4)\n",
        colonist_t, dragoon_t
      );
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    const int colonist_mp = units_type_max_mp(units_type(&units, colonist_t));
    const int dragoon_mp = units_type_max_mp(units_type(&units, dragoon_t));
    if (colonist_mp != 3 || dragoon_mp != 12) {
      fprintf(
        stderr, "moves_spent export: max mp colonist=%d dragoon=%d (want 3/12 thirds)\n",
        colonist_mp, dragoon_mp
      );
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }

    /* x is the case id; every unit is nation 0 on its own tile. */
    struct {
      int x;
      int type;
      int orders;
      int moves;
      int want_spent;
      const char* what;
    } cases[] = {
      /* Mid-Move-Pieces exhausted: the whole allotment is gone. */
      {30, 0, UNITS_ORDER_NONE, 0, 3, "exhausted colonist"},
      {31, 4, UNITS_ORDER_NONE, 0, 12, "exhausted dragoon"},
      /* Untouched and partly moved keep working as before. */
      {32, 4, UNITS_ORDER_NONE, 12, 0, "fresh dragoon"},
      {33, 4, UNITS_ORDER_NONE, 5, 7, "partly moved dragoon"},
      /* Parks: overnight = full MP (spent 0), same-turn = spent. */
      {34, 0, UNITS_ORDER_FORTIFIED, 3, 0, "overnight fortified colonist"},
      {35, 0, UNITS_ORDER_SENTRY, 3, 0, "overnight sentried colonist"},
      {36, 0, UNITS_ORDER_FORTIFY, 0, 3, "same-turn fortify colonist"},
      {37, 0, UNITS_ORDER_FORTIFIED, 0, 3, "promotion-night fortified colonist"},
    };
    const int case_count = (int)(sizeof(cases) / sizeof(cases[0]));
    for (int c = 0; c < case_count; ++c) {
      const int id = units_spawn(&units, cases[c].type, cases[c].x, 20);
      ColonizeUnit* u = units_get(&units, id);
      if (!u) {
        fprintf(stderr, "moves_spent export: spawn failed for %s\n", cases[c].what);
        col1_save_free(&save);
        map_free(&map);
        assets_msg_free(&names);
        return 1;
      }
      u->nation_id = 0;
      u->orders = cases[c].orders;
      u->moves = cases[c].moves;
    }

    ColonizeColonyPool colonies;
    colonies_init(&colonies);
    colonies_set_occupancy_map(NULL);
    static EuropeScreen europe;
    memset(&europe, 0, sizeof(europe));
    europe.cargo_count = 16;
    if (!col1_bridge_capture_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, 1492, 0, 1, 0, 30, 20, 30, 20, -1, true, err, sizeof(err))) {
      fprintf(stderr, "moves_spent export: capture: %s\n", err);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }

    int rc = 0;
    for (int c = 0; c < case_count; ++c) {
      const ColonizeCol1Unit* cu = NULL;
      for (uint16_t i = 0; i < save.head.unit_count; ++i) {
        if (save.unit[i].x == (uint8_t)cases[c].x && save.unit[i].y == 20) {
          cu = &save.unit[i];
          break;
        }
      }
      if (!cu) {
        fprintf(stderr, "moves_spent export: %s missing from the save\n", cases[c].what);
        rc = 1;
        continue;
      }
      if ((int)cu->moves != cases[c].want_spent) {
        fprintf(
          stderr, "moves_spent export: %s wrote moves=%u want %d\n",
          cases[c].what, (unsigned)cu->moves, cases[c].want_spent
        );
        rc = 1;
      }
    }
    if (rc != 0) {
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }

    /* Reload: the exhausted units must come back exhausted, not refunded. */
    static ColonizeUnitPool units2;
    memset(&units2, 0, sizeof(units2));
    units_reset(&units2);
    units_set_occupancy_map(NULL);
    if (!units_load_types(&units2, &names)) {
      fprintf(stderr, "moves_spent export: unit types (2) failed\n");
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    ColonizeColonyPool colonies2;
    colonies_init(&colonies2);
    colonies_set_occupancy_map(NULL);
    static EuropeScreen europe2;
    memset(&europe2, 0, sizeof(europe2));
    europe2.cargo_count = 16;
    ColonizeWorldMap map2;
    memset(&map2, 0, sizeof(map2));
    ColonizeCol1BridgeResult br2;
    if (!col1_bridge_apply_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units2), .colonies=(ColonizeColonyPool*)(&colonies2), .map=(ColonizeWorldMap*)(&map2), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe2)}, &br2, err, sizeof(err))) {
      fprintf(stderr, "moves_spent export: apply: %s\n", err);
      col1_save_free(&save);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    for (int c = 0; c < case_count; ++c) {
      const int max_mp = cases[c].type == 4 ? dragoon_mp : colonist_mp;
      const int want_left = max_mp - cases[c].want_spent;
      const ColonizeUnit* u = NULL;
      for (int i = 0; i < units_slot_end(&units2); ++i) {
        const ColonizeUnit* cand = &units2.units[i];
        if (cand && cand->active && cand->x == cases[c].x && cand->y == 20) {
          u = cand;
          break;
        }
      }
      if (!u) {
        fprintf(stderr, "moves_spent export: %s lost by apply\n", cases[c].what);
        rc = 1;
        continue;
      }
      if (u->moves != want_left) {
        fprintf(
          stderr, "moves_spent export: %s reloaded with moves=%d want %d\n",
          cases[c].what, u->moves, want_left
        );
        rc = 1;
      }
    }
    units_set_occupancy_map(NULL);
    map_free(&map2);
    map_free(&map);
    col1_save_free(&save);
    assets_msg_free(&names);
    if (rc != 0) {
      return 1;
    }
    fprintf(stderr, "exhausted Euro land units export their spent allotment ok\n");
  }

  /*
   * Smell audit #76: col1_save_human_nation's failure path used to hand back
   * head.human_player raw (a uint16 straight out of the file), and
   * col1_bridge_apply indexes nation[] with it.
   */
  {
    ColonizeCol1Save probe;
    col1_save_init(&probe);
    for (int n = 0; n < (int)COLONIZE_COL1_NATION_COUNT; ++n) {
      probe.player[n].control = 1; /* nobody is the human */
    }
    probe.head.human_player = 60000u;
    const int hn = col1_save_human_nation(&probe);
    if (hn < 0 || hn >= (int)COLONIZE_COL1_NATION_COUNT) {
      fprintf(stderr, "human-nation clamp: got %d for human_player=60000\n", hn);
      return 1;
    }
    /* A real slot still wins even without a control==0 row. */
    probe.head.human_player = 2u;
    if (col1_save_human_nation(&probe) != 2) {
      fprintf(stderr, "human-nation: in-range stale field should survive\n");
      return 1;
    }
    /* The control table still outranks a disagreeing head field. */
    probe.player[3].control = 0;
    probe.head.human_player = 1u;
    if (col1_save_human_nation(&probe) != 3) {
      fprintf(stderr, "human-nation: control table should win\n");
      return 1;
    }
    fprintf(stderr, "human-nation probe clamps out-of-range head.human_player ok\n");
  }

  /*
   * Smell audit #78/#79/#80/#81/#70: head idle-state stamps, the cursor vs
   * camera word pairs, and the building bits a read-modify-write must carry.
   */
  {
    ColonizeMsgCatalog names;
    assets_msg_init(&names);
    if (!assets_msg_load_file(&names, "COLONIZE/NAMES.TXT")) {
      fprintf(stderr, "head-stamp: NAMES.TXT load failed\n");
      return 1;
    }
    ColonizeCol1Save save;
    col1_save_init(&save);
    /* A real DOS save whose focus tile and camera centre genuinely differ
     * (cursor 40,64 vs viewport 43,67) — see the survey in col1_bridge.c. */
    if (!col1_save_read_file(
          "original_saves/valid-lategame-saves/COLONY02.SAV", &save, err, sizeof(err)
        )) {
      fprintf(stderr, "head-stamp: fixture read: %s\n", err);
      assets_msg_free(&names);
      return 1;
    }
    if (save.head.colony_count == 0 || !save.colony ||
        save.stuff.x == save.stuff.viewport_x) {
      fprintf(stderr, "head-stamp: fixture lacks colonies or a distinct camera\n");
      col1_save_free(&save);
      assets_msg_free(&names);
      return 1;
    }
    /* Bits DOS never sets but the decoder honours, plus the unmodelled pad. */
    const uint8_t probe_cx = save.colony[0].x;
    const uint8_t probe_cy = save.colony[0].y;
    save.colony[0].buildings.capitol = 2u;
    save.colony[0].buildings.town_hall = 5u; /* bit0 set + an upper bit */
    save.colony[0].buildings.unused05 = 0x2au;
    save.colony[0].flags.build_complete = 1u;

    ColonizeWorldMap map;
    memset(&map, 0, sizeof(map));
    static ColonizeUnitPool units;
    memset(&units, 0, sizeof(units));
    units_reset(&units);
    units_set_occupancy_map(NULL);
    if (!units_load_types(&units, &names)) {
      fprintf(stderr, "head-stamp: unit types failed\n");
      col1_save_free(&save);
      assets_msg_free(&names);
      return 1;
    }
    ColonizeColonyPool colonies;
    colonies_init(&colonies);
    if (!colonies_load_buildings(&colonies, &names) ||
        !colonies_load_names(&colonies, "COLONIZE/COLONY.TXT")) {
      fprintf(stderr, "head-stamp: colony types failed\n");
      col1_save_free(&save);
      assets_msg_free(&names);
      return 1;
    }
    static EuropeScreen europe;
    memset(&europe, 0, sizeof(europe));
    europe.cargo_count = 16;
    ColonizeCol1BridgeResult br;
    memset(&br, 0, sizeof(br));
    if (!col1_bridge_apply_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, &br, err, sizeof(err))) {
      fprintf(stderr, "head-stamp: apply: %s\n", err);
      col1_save_free(&save);
      assets_msg_free(&names);
      return 1;
    }
    /* #79: the two DS word pairs import to their own fields. */
    if (br.cursor_x != (int)save.stuff.x || br.cursor_y != (int)save.stuff.y ||
        br.view_x != (int)save.stuff.viewport_x || br.view_y != (int)save.stuff.viewport_y) {
      fprintf(
        stderr,
        "cursor/camera import: cursor (%d,%d) view (%d,%d) vs save (%u,%u)/(%u,%u)\n",
        br.cursor_x, br.cursor_y, br.view_x, br.view_y,
        (unsigned)save.stuff.x, (unsigned)save.stuff.y,
        (unsigned)save.stuff.viewport_x, (unsigned)save.stuff.viewport_y
      );
      goto head_stamp_fail;
    }
    /* #70: the build-complete latch survives import. */
    if ((colonies.colonies[0].colony_flags & COLONIZE_COLONY_FLAG_BUILD_COMPLETE) == 0) {
      fprintf(stderr, "build-complete latch lost on import\n");
      goto head_stamp_fail;
    }
    /* Capture with a deliberately different camera and no active unit. */
    if (!col1_bridge_capture_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, br.year, br.autumn, br.turn_number, br.human_nation, 11, 12, 40, 41, -1, true, err, sizeof(err))) {
      fprintf(stderr, "head-stamp: capture: %s\n", err);
      goto head_stamp_fail;
    }
    if (save.stuff.x != 11u || save.stuff.y != 12u ||
        save.stuff.viewport_x != 40u || save.stuff.viewport_y != 41u) {
      fprintf(
        stderr,
        "cursor/camera export conflated: (%u,%u)/(%u,%u)\n",
        (unsigned)save.stuff.x, (unsigned)save.stuff.y,
        (unsigned)save.stuff.viewport_x, (unsigned)save.stuff.viewport_y
      );
      goto head_stamp_fail;
    }
    /* #78: DS:0x5392 < 0 ⇒ View Pieces + no_unit_selected. */
    if (save.head.active_unit != 0xffffu || save.head.map_mode != 1u ||
        save.head.no_unit_selected != 1u) {
      fprintf(
        stderr,
        "idle stamp (no active unit): au=%u mode=%u nus=%u\n",
        (unsigned)save.head.active_unit, (unsigned)save.head.map_mode,
        (unsigned)save.head.no_unit_selected
      );
      goto head_stamp_fail;
    }
    /* #80/#81/#70: unmodelled building bits and the latch survive the RMW. */
    const ColonizeCol1Colony* back = NULL;
    for (uint16_t ci = 0; ci < save.head.colony_count; ++ci) {
      if (save.colony[ci].x == probe_cx && save.colony[ci].y == probe_cy) {
        back = &save.colony[ci];
        break;
      }
    }
    if (!back) {
      fprintf(stderr, "buildings RMW: probe colony not re-exported\n");
      goto head_stamp_fail;
    }
    if (back->buildings.capitol != 2u ||
        (back->buildings.town_hall & 0x6u) != 0x4u ||
        (back->buildings.town_hall & 0x1u) != 0x1u ||
        back->buildings.unused05 != 0x2au) {
      fprintf(
        stderr,
        "buildings RMW lost bits: capitol=%u hall=%u unused05=%u\n",
        (unsigned)back->buildings.capitol,
        (unsigned)back->buildings.town_hall,
        (unsigned)back->buildings.unused05
      );
      goto head_stamp_fail;
    }
    if (back->flags.build_complete != 1u) {
      fprintf(stderr, "build-complete latch lost on export\n");
      goto head_stamp_fail;
    }
    /* Now with a live active unit: DOS forces Move Pieces and clears the flag. */
    {
      int uid = -1;
      for (int i = 0; i < COLONIZE_UNITS_MAX; ++i) {
        if (units.units[i].active && units_is_on_map(&units.units[i])) {
          uid = units.units[i].id;
          break;
        }
      }
      if (uid < 0) {
        fprintf(stderr, "head-stamp: no on-map unit in fixture\n");
        goto head_stamp_fail;
      }
      if (!col1_bridge_capture_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, br.year, br.autumn, br.turn_number, br.human_nation, 11, 12, 40, 41, uid, uid < 0, err, sizeof(err))) {
        fprintf(stderr, "head-stamp: capture2: %s\n", err);
        goto head_stamp_fail;
      }
      if (save.head.active_unit == 0xffffu || save.head.map_mode != 0u ||
          save.head.no_unit_selected != 0u) {
        fprintf(
          stderr,
          "idle stamp (active unit): au=%u mode=%u nus=%u\n",
          (unsigned)save.head.active_unit, (unsigned)save.head.map_mode,
          (unsigned)save.head.no_unit_selected
        );
        goto head_stamp_fail;
      }
    }
    /* Hot-seat (docs/hotseat.md): capture keeps every control-0 power and
     * DS:0x5398, and stamps DS:0x5394 with the power at the controls (a file
     * load resets DS:0x5394 to DS:0x5398 first, in game_load_col1_loaded).
     * DS:0x5396 is stored (port_bugs.md #1573): the handoff writes it
     * (game_hotseat_begin_turn) and capture keeps it. */
    {
      const int fixed = br.human_nation;
      const int mover = fixed == 0 ? 1 : 0;
      save.head.hotseat_woi_redirect_pending |= 0x80u;
      save.player[mover].control = 0;
      save.head.human_player = (uint16_t)fixed;
      save.head.fixed_nation_map_view = 0xffffu;
      save.head.curr_nation_map_view = (uint16_t)mover;
      if (!col1_bridge_capture_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, br.year, br.autumn, br.turn_number, mover, 11, 12, 40, 41, -1, true, err, sizeof(err))) {
        fprintf(stderr, "hot-seat capture: %s\n", err);
        goto head_stamp_fail;
      }
      if (save.player[fixed].control != 0 || save.player[mover].control != 0 ||
          save.head.human_player != (uint16_t)fixed || save.head.nation_turn != (uint16_t)mover ||
          save.head.curr_nation_map_view != (uint16_t)mover ||
          (save.head.hotseat_woi_redirect_pending & 0x80u) == 0 ||
          col1_save_human_nation(&save) != mover) {
        fprintf(
          stderr, "hot-seat capture: control %u/%u human_player %u nation_turn %u view %u resume %d\n",
          save.player[fixed].control, save.player[mover].control,
          (unsigned)save.head.human_player, (unsigned)save.head.nation_turn,
          (unsigned)save.head.curr_nation_map_view, col1_save_human_nation(&save)
        );
        goto head_stamp_fail;
      }
      /* Single-player keeps the #282 heal: the second 0 becomes AI. */
      save.head.hotseat_woi_redirect_pending &= 0x7fu;
      if (!col1_bridge_capture_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&save), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, br.year, br.autumn, br.turn_number, fixed, 11, 12, 40, 41, -1, true, err, sizeof(err)) ||
          save.player[mover].control != 1 || save.head.nation_turn != (uint16_t)fixed) {
        fprintf(stderr, "single-player capture lost the #282 heal\n");
        goto head_stamp_fail;
      }
    }
    units_set_occupancy_map(NULL);
    colonies_set_occupancy_map(NULL);
    map_free(&map);
    col1_save_free(&save);
    assets_msg_free(&names);
    fprintf(stderr, "head idle stamps + cursor/camera split + buildings RMW ok\n");
    if (0) {
head_stamp_fail:
      units_set_occupancy_map(NULL);
      colonies_set_occupancy_map(NULL);
      map_free(&map);
      col1_save_free(&save);
      assets_msg_free(&names);
      return 1;
    }
  }

  /*
   * Smell audit #82: the slot probe must run DOS's own load-time header check
   * (FUN_7562_0052 -> FUN_2a1f_0d04 -> FUN_75c2_0840), not just the 8-byte
   * signature — an unloadable file must list as "(EMPTY)", not as a
   * selectable slot.
   */
  {
    const char* dir = "build/test_slot_probe";
    ColonizeCol1Save good;
    col1_save_init(&good);
    if (!col1_save_read_file("original_saves/COLONY00.SAV", &good, err, sizeof(err))) {
      fprintf(stderr, "slot probe: fixture read: %s\n", err);
      return 1;
    }
    char path0[512];
    char path1[512];
    char path2[512];
    snprintf(path0, sizeof(path0), "%s/COLONY00.SAV", dir);
    snprintf(path1, sizeof(path1), "%s/COLONY01.SAV", dir);
    snprintf(path2, sizeof(path2), "%s/COLONY02.SAV", dir);
    /* savegame_write_col1 creates the directory; the two corrupted copies go
     * straight through col1_save_write_file, which stamps nothing. */
    if (!savegame_write_col1(dir, 0, &good, err, sizeof(err))) {
      fprintf(stderr, "slot probe: write good: %s\n", err);
      col1_save_free(&good);
      return 1;
    }
    col1_save_free(&good);
    /*
     * The writer always re-stamps a valid head (emit_to_stream ->
     * col1_save_stamp_head), so the two rejects are byte-patched copies:
     * one with the version word bumped past DS:0x81a (@LOADOLD/@LOADNOT) and
     * one with the 0x1A EOF marker cleared (DOS ignores it: still listed).
     */
    {
      FILE* src = fopen(path0, "rb");
      if (!src) {
        fprintf(stderr, "slot probe: reopen %s failed\n", path0);
        return 1;
      }
      fseek(src, 0, SEEK_END);
      const long sz = ftell(src);
      fseek(src, 0, SEEK_SET);
      uint8_t* blob = (uint8_t*)malloc((size_t)sz);
      if (!blob || fread(blob, 1, (size_t)sz, src) != (size_t)sz) {
        fprintf(stderr, "slot probe: read back %s failed\n", path0);
        free(blob);
        fclose(src);
        return 1;
      }
      fclose(src);
      const size_t ver_off = offsetof(ColonizeCol1Head, save_version);
      const size_t eof_off = offsetof(ColonizeCol1Head, sig_eof);
      const uint16_t bad_ver = (uint16_t)(COLONIZE_COL1_SAVE_VERSION + 1u);
      memcpy(blob + ver_off, &bad_ver, sizeof(bad_ver));
      FILE* d1 = fopen(path1, "wb");
      if (!d1 || fwrite(blob, 1, (size_t)sz, d1) != (size_t)sz) {
        fprintf(stderr, "slot probe: write bad-version failed\n");
        if (d1) {
          fclose(d1);
        }
        free(blob);
        return 1;
      }
      fclose(d1);
      const uint16_t good_ver = (uint16_t)COLONIZE_COL1_SAVE_VERSION;
      memcpy(blob + ver_off, &good_ver, sizeof(good_ver));
      blob[eof_off] = 0u;
      FILE* d2 = fopen(path2, "wb");
      if (!d2 || fwrite(blob, 1, (size_t)sz, d2) != (size_t)sz) {
        fprintf(stderr, "slot probe: write bad-eof failed\n");
        if (d2) {
          fclose(d2);
        }
        free(blob);
        return 1;
      }
      fclose(d2);
      free(blob);
    }

    ColonizeSaveSlotInfo info;
    if (!savegame_probe_col1_slot(dir, 0, &info) || !info.occupied) {
      fprintf(stderr, "slot probe: valid save should be occupied\n");
      return 1;
    }
    if (!savegame_probe_col1_slot(dir, 1, &info) || info.occupied) {
      fprintf(stderr, "slot probe: bad save_version should list as empty\n");
      return 1;
    }
    /* FUN_1b2c_0004 reads and discards the byte after the NUL (#1599). */
    if (!savegame_probe_col1_slot(dir, 2, &info) || !info.occupied) {
      fprintf(stderr, "slot probe: missing 0x1A EOF should still list\n");
      return 1;
    }
    remove(path0);
    remove(path1);
    remove(path2);
    fprintf(stderr, "slot probe matches FUN_75c2_0840 (sig + version) ok\n");
  }

  /*
   * port_bugs.md #844/#845 empirical check: load a real brave-bearing Col1 save
   * (dutch-reports.SAV, which has native units with a nonzero +0xc
   * per-settlement counter and +0x15 values in 1..100), round-trip it
   * through apply -> capture with real @UNIT types loaded, and diff every
   * native (nation_id >= 4) unit's holds_occupied (+0xc) and cargo_hold[5]
   * (+0x15) against the original raw bytes. Matched by (x, y, type,
   * nation_id) since capture re-emits records in runtime pool order
   * (port_bugs.md D5), not original slot order.
   */
  {
    founding_fathers_reset();
    ColonizeMsgCatalog names;
    assets_msg_init(&names);
    if (!assets_msg_load_file(&names, "COLONIZE/NAMES.TXT")) {
      fprintf(stderr, "brave roundtrip: NAMES.TXT load failed\n");
      return 1;
    }
    ColonizeCol1Save orig;
    col1_save_init(&orig);
    if (!col1_save_read_file(
          "original_saves/report-screen-goldens/dutch-reports.SAV", &orig, err, sizeof(err)
        )) {
      fprintf(stderr, "brave roundtrip: dutch-reports.SAV read failed: %s\n", err);
      assets_msg_free(&names);
      return 1;
    }
    /* Snapshot original native raw bytes before apply touches anything. */
    typedef struct { int x, y, type, nation_id, holds_occupied, hold5; } BraveSnap;
    BraveSnap orig_snap[256];
    int orig_snap_n = 0;
    for (uint16_t i = 0; i < orig.head.unit_count && orig_snap_n < 256; ++i) {
      const ColonizeCol1Unit* u = &orig.unit[i];
      if ((u->nation_id & 0xF) < 4) {
        continue;
      }
      orig_snap[orig_snap_n].x = u->x;
      orig_snap[orig_snap_n].y = u->y;
      orig_snap[orig_snap_n].type = u->type;
      orig_snap[orig_snap_n].nation_id = u->nation_id;
      orig_snap[orig_snap_n].holds_occupied = u->holds_occupied;
      orig_snap[orig_snap_n].hold5 = u->cargo_hold[5];
      orig_snap_n++;
    }
    if (orig_snap_n == 0) {
      fprintf(stderr, "brave roundtrip: no native units found (fixture stale?)\n");
      col1_save_free(&orig);
      assets_msg_free(&names);
      return 1;
    }
    ColonizeWorldMap map;
    memset(&map, 0, sizeof(map));
    static ColonizeUnitPool units;
    memset(&units, 0, sizeof(units));
    units_reset(&units);
    units_set_occupancy_map(NULL);
    if (!units_load_types(&units, &names)) {
      fprintf(stderr, "brave roundtrip: unit types failed\n");
      col1_save_free(&orig);
      assets_msg_free(&names);
      return 1;
    }
    ColonizeColonyPool colonies;
    colonies_init(&colonies);
    colonies_set_occupancy_map(NULL);
    static EuropeScreen europe;
    memset(&europe, 0, sizeof(europe));
    europe.cargo_count = 16;
    ColonizeCol1BridgeResult br;
    if (!col1_bridge_apply_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&orig), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, &br, err, sizeof(err))) {
      fprintf(stderr, "brave roundtrip: apply: %s\n", err);
      col1_save_free(&orig);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    if (!col1_bridge_capture_w(&(ColonizeWorld){.units=(ColonizeUnitPool*)(&units), .colonies=(ColonizeColonyPool*)(&colonies), .map=(ColonizeWorldMap*)(&map), .col1=(ColonizeCol1Save*)(&orig), .col1_ok=true, .europe=(EuropeScreen*)(&europe)}, orig.head.year, orig.head.autumn, orig.head.turn, orig.head.human_player, 0, 0, 0, 0, -1, false, err, sizeof(err))) {
      fprintf(stderr, "brave roundtrip: capture: %s\n", err);
      col1_save_free(&orig);
      map_free(&map);
      assets_msg_free(&names);
      return 1;
    }
    int mismatches_holds = 0;
    int mismatches_hold5 = 0;
    int matched = 0;
    for (int s = 0; s < orig_snap_n; ++s) {
      bool found = false;
      for (uint16_t i = 0; i < orig.head.unit_count; ++i) {
        const ColonizeCol1Unit* u = &orig.unit[i];
        if (u->x == orig_snap[s].x && u->y == orig_snap[s].y && u->type == orig_snap[s].type &&
            u->nation_id == orig_snap[s].nation_id) {
          found = true;
          matched++;
          if (u->holds_occupied != orig_snap[s].holds_occupied) {
            mismatches_holds++;
            fprintf(
              stderr,
              "brave roundtrip: holds_occupied changed at (%d,%d) type=%d nation=%d: %d -> %d\n",
              orig_snap[s].x, orig_snap[s].y, orig_snap[s].type, orig_snap[s].nation_id,
              orig_snap[s].holds_occupied, u->holds_occupied
            );
          }
          if (u->cargo_hold[5] != orig_snap[s].hold5) {
            mismatches_hold5++;
            fprintf(
              stderr,
              "brave roundtrip: cargo_hold[5] changed at (%d,%d) type=%d nation=%d: %d -> %d\n",
              orig_snap[s].x, orig_snap[s].y, orig_snap[s].type, orig_snap[s].nation_id,
              orig_snap[s].hold5, u->cargo_hold[5]
            );
          }
          break;
        }
      }
      if (!found) {
        fprintf(
          stderr, "brave roundtrip: native unit at (%d,%d) type=%d nation=%d missing after roundtrip\n",
          orig_snap[s].x, orig_snap[s].y, orig_snap[s].type, orig_snap[s].nation_id
        );
      }
    }
    fprintf(
      stderr,
      "brave roundtrip: %d/%d native units matched, holds_occupied mismatches=%d, "
      "cargo_hold[5] mismatches=%d\n",
      matched, orig_snap_n, mismatches_holds, mismatches_hold5
    );
    for (int s = 0; s < orig_snap_n; ++s) {
      if (orig_snap[s].holds_occupied != 0 || (orig_snap[s].hold5 >= 1 && orig_snap[s].hold5 <= 100)) {
        fprintf(
          stderr, "brave roundtrip: nonzero sample (%d,%d) type=%d nation=%d holds=%d hold5=%d\n",
          orig_snap[s].x, orig_snap[s].y, orig_snap[s].type, orig_snap[s].nation_id,
          orig_snap[s].holds_occupied, orig_snap[s].hold5
        );
      }
    }
    col1_save_free(&orig);
    map_free(&map);
    assets_msg_free(&names);
    if (mismatches_holds != 0 || mismatches_hold5 != 0 || matched != orig_snap_n) {
      fprintf(stderr, "brave roundtrip: FAIL — see port_bugs.md #844/#845\n");
      return 1;
    }
  }

  diag_shutdown();
  return 0;
}
