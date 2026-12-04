/*
 * MOD_AI_IMPROVEMENTS (not DOS; docs/ai_euro_improvement_spec.md): the shared
 * gate and the pieces that have no DOS home.
 *
 *   - ai_euro_improved: the mod applies to this nation's Euro AI turn (the
 *     col1-level test is ai_euro_improved_gate.c, linked by slim tests too).
 *   - Pioneer jobs (4.2): the colony tick's improve and road arms post a
 *     (tile, kind) job per nation instead of running the phantom Pioneer; an
 *     AI Pioneer with tools walks to the nearest open job on its continent and
 *     does it with the player's Clear/Plow/Road bodies. Saved in RTST record 19.
 *   - Forest reserve (4.2, Q1): a colony never clears below the workable
 *     forests it needs for lumberjacks, nor a forest with a resource.
 *   - Sale tax (#1900): Europe hold sales pay the Crown's cut like the player's.
 *   - Treasure (#1984): a Treasure Train is cashed by the King's galleon at a
 *     coastal colony and pays the player's cut (Cortes: the tax rate).
 *
 * Mod off: nothing here is reached and the AI is DOS.
 */
#include <limits.h>

#include "core/internal.h"
#include "core/ai_euro.h"
#include "core/ai_euro_internal.h"
#include "core/ai_diplo.h"
#include "core/ai_king.h"
#include "core/col1_save.h"
#include "core/colony.h"
#include "core/colony_governor.h"
#include "core/colony_production.h"
#include "core/colony_yield.h"
#include "core/europe.h"
#include "core/founding_fathers.h"
#include "core/map.h"
#include "core/mods.h"
#include "core/pioneer_plan.h"
#include "core/units.h"
#include "core/units_move.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool ai_euro_improved(const ColonizeTurnContext* ctx, int nation_id) {
  return ctx && ai_euro_improved_nation(ctx->col1_ok ? ctx->col1 : NULL, ctx->human_nation, nation_id);
}

/* ===== Pioneer jobs ===== */

typedef struct {
  uint8_t x, y, kind; /* kind: one PIONEER_PLAN_* bit */
} AiPioneerJob;

static AiPioneerJob s_jobs[4][AI_EURO_PJOB_MAX];
static int s_job_count[4];

void ai_euro_pjob_reset(void) {
  memset(s_jobs, 0, sizeof(s_jobs));
  memset(s_job_count, 0, sizeof(s_job_count));
}

static void ai_euro_pjob_drop(int nation, int i) {
  s_jobs[nation][i] = s_jobs[nation][--s_job_count[nation]];
}

static uint8_t ai_euro_pjob_kind_at(int nation, int x, int y) {
  for (int i = 0; nation >= 0 && nation < 4 && i < s_job_count[nation]; ++i) {
    if (s_jobs[nation][i].x == x && s_jobs[nation][i].y == y) {
      return s_jobs[nation][i].kind;
    }
  }
  return 0;
}

bool ai_euro_pjob_listed(int nation, int x, int y) {
  return ai_euro_pjob_kind_at(nation, x, y) != 0;
}

void ai_euro_pjob_post(int nation, int x, int y, uint8_t kind) {
  if (nation < 0 || nation > 3 || x < 0 || y < 0 || x > 255 || y > 255 ||
      ai_euro_pjob_listed(nation, x, y) || s_job_count[nation] >= AI_EURO_PJOB_MAX) {
    return;
  }
  s_jobs[nation][s_job_count[nation]++] = (AiPioneerJob){(uint8_t)x, (uint8_t)y, kind};
  if (getenv("AI_IMPROVED_TRACE")) {
    fprintf(stderr, "[pjob] n%d post (%d,%d) kind %u, %d open\n", nation, x, y, kind, s_job_count[nation]);
  }
}

/* The job can still be done: a road where there is none (and no settlement),
 * a clear on forest, a plow on open unplowed land. */
static bool ai_euro_pjob_live(const ColonizeTurnContext* ctx, const AiPioneerJob* j) {
  const ColonizeWorldMap* map = ctx->map;
  if (!map_in_bounds(map, j->x, j->y) || !map_tile_is_land(map, j->x, j->y)) {
    return false;
  }
  if (j->kind == PIONEER_PLAN_ROAD) {
    return !map_tile_has_road(map, j->x, j->y) && !map_tile_has_city(map, j->x, j->y) &&
           (!ctx->colonies || colonies_id_at(ctx->colonies, j->x, j->y) < 0);
  }
  bool clearing = false;
  if (!units_pioneer_tile_can_clear_or_plow(map, j->x, j->y, &clearing)) {
    return false;
  }
  return clearing == (j->kind == PIONEER_PLAN_CLEAR);
}

int ai_euro_pjob_open_on(const ColonizeTurnContext* ctx, int nation, int cid) {
  if (!ctx || !ctx->map || nation < 0 || nation > 3) {
    return 0;
  }
  int n = 0;
  for (int i = 0; i < s_job_count[nation]; ++i) {
    n += map_continent_id_at(ctx->map, s_jobs[nation][i].x, s_jobs[nation][i].y) == cid &&
         ai_euro_pjob_live(ctx, &s_jobs[nation][i]);
  }
  return n;
}

int ai_euro_pjob_open_near(const ColonizeTurnContext* ctx, int nation, int x, int y, int r) {
  if (!ctx || !ctx->map || nation < 0 || nation > 3) {
    return 0;
  }
  const int cid = map_continent_id_at(ctx->map, x, y);
  int n = 0;
  for (int i = 0; i < s_job_count[nation]; ++i) {
    const AiPioneerJob* j = &s_jobs[nation][i];
    n += map_dos_dist(j->x - x, j->y - y) <= r && map_continent_id_at(ctx->map, j->x, j->y) == cid &&
         ai_euro_pjob_live(ctx, j);
  }
  return n;
}

int ai_euro_pioneers_on(const ColonizeTurnContext* ctx, int nation, int cid) {
  if (!ctx || !ctx->map || !ctx->units) {
    return 0;
  }
  int n = 0;
  for (int i = 0; i < units_slot_end(ctx->units); ++i) {
    const ColonizeUnit* u = &ctx->units->units[i];
    n += u->active && u->nation_id == nation && units_is_on_map(u) &&
         u->tools >= UNITS_EQUIP_TOOLS_STEP && units_is_pioneer(ctx->units, u->id) &&
         map_continent_id_at(ctx->map, u->x, u->y) == cid;
  }
  return n;
}

int ai_euro_scouts_on(const ColonizeTurnContext* ctx, int nation, int cid) {
  if (!ctx || !ctx->map || !ctx->units) {
    return 0;
  }
  int n = 0;
  for (int i = 0; i < units_slot_end(ctx->units); ++i) {
    const ColonizeUnit* u = &ctx->units->units[i];
    n += u->active && u->nation_id == nation && units_is_on_map(u) &&
         units_type_kind(units_type(ctx->units, u->type_index)) == UNITS_KIND_SCOUT &&
         map_continent_id_at(ctx->map, u->x, u->y) == cid;
  }
  return n;
}

int ai_euro_missionaries_on(const ColonizeTurnContext* ctx, int nation, int cid) {
  if (!ctx || !ctx->map || !ctx->units) {
    return 0;
  }
  int n = 0;
  for (int i = 0; i < units_slot_end(ctx->units); ++i) {
    const ColonizeUnit* u = &ctx->units->units[i];
    n += u->active && u->nation_id == nation && units_is_on_map(u) &&
         units_type_is_missionary(units_type(ctx->units, u->type_index)) &&
         map_continent_id_at(ctx->map, u->x, u->y) == cid;
  }
  return n;
}

/* A village on (x, y)'s continent within `r` tiles with no mission and no own
 * Missionary already walking to it. */
bool ai_euro_mission_site_near(const ColonizeTurnContext* ctx, int nation, int x, int y, int r) {
  if (!ctx || !ctx->map || !ctx->units || !ctx->col1_ok || !ctx->col1 || !ctx->col1->tribe) {
    return false;
  }
  const int cid = map_continent_id_at(ctx->map, x, y);
  for (uint16_t i = 0; i < ctx->col1->head.tribe_count; ++i) {
    const ColonizeCol1Tribe* t = &ctx->col1->tribe[i];
    if (t->mission == COL1_TRIBE_MISSION_NONE && t->nation_id >= 4 && t->nation_id <= 11 &&
        map_dos_dist(t->x - x, t->y - y) <= r && map_continent_id_at(ctx->map, t->x, t->y) == cid &&
        !ai_euro_mission_claimed(ctx->units, nation, t->x, t->y)) {
      return true;
    }
  }
  return false;
}

bool ai_euro_mission_claimed(const ColonizeUnitPool* pool, int nation, int x, int y) {
  for (int i = 0; i < units_slot_end(pool); ++i) {
    const ColonizeUnit* o = &pool->units[i];
    if (o->active && o->nation_id == nation && o->goto_x == x && o->goto_y == y &&
        units_type_is_missionary(units_type(pool, o->type_index))) {
      return true;
    }
  }
  return false;
}

/* #1891: the nearest place (land steps from (x, y)), seen by `nation`, where
 * its Scout still gains something: a village no Scout has spoken to that
 * would receive one (the 20e6 village arm's gates: attitude 0 and alarm
 * under 0x19), or a Lost City Rumour; (keep_x, keep_y) wins while it still
 * is one, since the AI goto lasts one turn and two equal targets would
 * flip-flop (sh13 campaign8); the skip_n tile indices in `skip` (targets
 * the mover found no path to) are left out. *fog_x/y (nullable): the nearest
 * land on that walk the nation has not seen, -1 if none (#1892). The land walk, not the continent id:
 * that is a 4-bit nibble two islands can share (sc7 campaign8: two French
 * Scouts aimed 150 turns at villages across the water). */
bool ai_euro_scout_target(const ColonizeTurnContext* ctx, int nation, int x, int y, int keep_x, int keep_y,
                          const int* skip, int skip_n, int* tx, int* ty, int* fog_x, int* fog_y) {
  int fog_best = INT_MAX;
  if (fog_x) {
    *fog_x = -1;
    *fog_y = -1;
  }
  if (!ctx || !ctx->map || !ctx->col1_ok || !ctx->col1 || !ctx->col1->tribe ||
      !map_tile_is_land(ctx->map, x, y)) {
    return false;
  }
  static int16_t dist[256 * 256];
  static int queue[256 * 256];
  static uint8_t block[256 * 256];
  const ColonizeWorldMap* map = ctx->map;
  const int w = map->width;
  const int h = map->height;
  for (int i = 0; i < w * h; ++i) {
    dist[i] = -1;
    block[i] = 0;
  }
  /* A village, a foreign colony and a foreign unit end the walk: the mover
   * cannot pass them (sh13 campaign8: two Scouts flipped 100 turns between
   * two villages behind a brave-held neck, never moving). */
  const ColonizeCol1Save* col1 = ctx->col1;
  for (uint16_t i = 0; i < col1->head.tribe_count; ++i) {
    if (col1->tribe[i].x < w && col1->tribe[i].y < h) {
      block[col1->tribe[i].y * w + col1->tribe[i].x] = 1;
    }
  }
  for (int i = 0; ctx->colonies && i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (c->active && c->nation_id != nation && map_coords_inset(map, c->x, c->y)) {
      block[c->y * w + c->x] = 1;
    }
  }
  for (int i = 0; ctx->units && i < units_slot_end(ctx->units); ++i) {
    const ColonizeUnit* o = &ctx->units->units[i];
    if (o->active && o->nation_id != nation && units_is_on_map(o) && map_coords_inset(map, o->x, o->y)) {
      block[o->y * w + o->x] = 1;
    }
  }
  for (int i = 0; i < skip_n; ++i) {
    if (skip[i] >= 0 && skip[i] < w * h) {
      block[skip[i]] |= 2; /* never a target */
    }
  }
  int head = 0;
  int tail = 0;
  dist[y * w + x] = 0;
  queue[tail++] = y * w + x;
  while (head < tail) {
    const int at = queue[head++];
    const int ax = at % w;
    const int ay = at / w;
    for (int dy = -1; dy <= 1; ++dy) {
      for (int dx = -1; dx <= 1; ++dx) {
        const int nx = ax + dx;
        const int ny = ay + dy;
        if (!map_coords_inset(map, nx, ny) || dist[ny * w + nx] >= 0 || !map_tile_is_land(map, nx, ny)) {
          continue;
        }
        dist[ny * w + nx] = (int16_t)(dist[at] + 1);
        if (!(block[ny * w + nx] & 1)) {
          queue[tail++] = ny * w + nx;
        }
      }
    }
  }
  int best = INT_MAX;
  for (uint16_t i = 0; i < col1->head.tribe_count; ++i) {
    const ColonizeCol1Tribe* t = &col1->tribe[i];
    const int ind = (int)t->nation_id - 4;
    if (ind < 0 || ind >= (int)COLONIZE_COL1_INDIAN_COUNT || t->state.scouted || t->x >= w || t->y >= h ||
        dist[t->y * w + t->x] < 0 || (block[t->y * w + t->x] & 2) ||
        (t->x == keep_x && t->y == keep_y ? 0 : dist[t->y * w + t->x]) >= best ||
        col1_tribe_attitude(t, nation) != 0 ||
        col1->indian[ind].alarm_by_player[nation] >= 0x19 || !map_tile_seen_by(map, t->x, t->y, nation)) {
      continue;
    }
    best = t->x == keep_x && t->y == keep_y ? 0 : dist[t->y * w + t->x];
    *tx = t->x;
    *ty = t->y;
  }
  for (int i = 0; i < w * h; ++i) {
    if (dist[i] <= 0 || block[i]) {
      continue;
    }
    const int d = i == keep_y * w + keep_x ? 0 : dist[i];
    if (fog_x && d < fog_best && !map_tile_seen_by(map, i % w, i / w, nation)) {
      fog_best = d;
      *fog_x = i % w;
      *fog_y = i / w;
    }
    if (d < best && map_tile_has_rumour(map, i % w, i / w) && map_tile_seen_by(map, i % w, i / w, nation)) {
      best = d;
      *tx = i % w;
      *ty = i / w;
    }
  }
  return best != INT_MAX;
}

size_t ai_euro_pjob_export(uint8_t* out, size_t cap) {
  size_t n = 0;
  for (int nation = 0; nation < 4; ++nation) {
    for (int i = 0; i < s_job_count[nation] && n + 4 <= cap; ++i) {
      out[n++] = (uint8_t)nation;
      out[n++] = s_jobs[nation][i].x;
      out[n++] = s_jobs[nation][i].y;
      out[n++] = s_jobs[nation][i].kind;
    }
  }
  return n;
}

void ai_euro_pjob_import(const uint8_t* in, size_t len) {
  ai_euro_pjob_reset();
  for (size_t k = 0; k + 4 <= len; k += 4) {
    ai_euro_pjob_post(in[k], in[k + 1], in[k + 2], in[k + 3]);
  }
}

/* Another unit of the nation is already working (x,y) or walking there. */
static bool ai_euro_pjob_claimed(const ColonizeUnitPool* pool, const ColonizeUnit* self, int x, int y) {
  for (int i = 0; i < units_slot_end(pool); ++i) {
    const ColonizeUnit* o = &pool->units[i];
    if (o == self || !o->active || o->nation_id != self->nation_id) {
      continue;
    }
    /* #1871: any Pioneer headed there holds the claim, whatever its orders
     * (a Go To leg clears AI_EURO_ACT_GOAL and two Pioneers met on one tile). */
    if ((o->goto_x == x && o->goto_y == y && units_is_pioneer(pool, o->id)) ||
        ((o->orders == UNITS_ORDER_CLEAR_PLOW || o->orders == UNITS_ORDER_BUILD_ROAD) &&
         o->x == x && o->y == y)) {
      return true;
    }
  }
  return false;
}

/* MOD_AI_IMPROVEMENTS (2026-11-16 expansion gap): while a nation holds fewer
 * than this many colonies on a continent, a Pioneer between jobs is a founder
 * first. DOS lets Pioneers found through the 20e6 explore scan; holding every
 * Pioneer on the job list cut pt5 Pioneer founders from 12 to 3. */
#define AI_EURO_PIONEER_EXPANSION_COLONIES 3

/* True when the Pioneer skips the job list this turn and takes the DOS path:
 * not mid-job, not on a colony tile, and either its continent is still in the
 * expansion phase or the 20e6 ring scan finds a site (2026-11-17: in DOS the
 * nation founds with Pioneers; held on jobs, pt6 France fell 101 -> 77). */
bool ai_euro_pioneer_released(ColonizeTurnContext* ctx, ColonizeUnit* u) {
  if (!ctx || !ctx->map || !ctx->colonies || !u || u->nation_id < 0 || u->nation_id > 3) {
    return false;
  }
  if ((u->orders == AI_EURO_ACT_GOAL && ai_euro_pjob_listed(u->nation_id, u->goto_x, u->goto_y)) ||
      u->orders == UNITS_ORDER_CLEAR_PLOW || u->orders == UNITS_ORDER_BUILD_ROAD ||
      ai_euro_pjob_listed(u->nation_id, u->x, u->y) || /* #1888: arrived, starts next turn */
      colonies_id_at(ctx->colonies, u->x, u->y) >= 0) {
    return false;
  }
  const int cid = map_continent_id_at(ctx->map, u->x, u->y);
  int own = 0;
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    own += c->active && c->nation_id == u->nation_id && map_continent_id_at(ctx->map, c->x, c->y) == cid;
  }
  return own < AI_EURO_PIONEER_EXPANSION_COLONIES || ai_euro_20e6_site_probe(ctx, u, u->nation_id) != 0;
}

/* #1876: a unit of a Euro at war with `nation` or of a tribe alarmed past
 * 0x4a stands next to (x, y) (pt7h: 13 English and 30 Dutch Pioneers died
 * walking to or working jobs). */
static bool ai_euro_pjob_threatened(const ColonizeTurnContext* ctx, int nation, int x, int y) {
  if (!ctx->col1_ok || !ctx->col1) {
    return false;
  }
  for (int d = 0; d < 8; ++d) {
    const int uid = units_id_at(ctx->units, x + MAP_DIR8_DX[d], y + MAP_DIR8_DY[d]);
    const ColonizeUnit* o = uid >= 0 ? units_get_const(ctx->units, uid) : NULL;
    if (!o || o->nation_id == nation || o->nation_id < 0) {
      continue;
    }
    if (o->nation_id < 4 ? (ctx->col1->nation[nation].euro_relation[o->nation_id] & AI_DIPLO_WAR) != 0
                         : o->nation_id <= 11 && ai_diplo_indian_alarm(ctx->col1, o->nation_id, nation) > 0x4a) {
      return true;
    }
  }
  return false;
}

/* ===== Expert placement (#1939) ===== */

#define AI_EURO_EXPERT_FOOD_STEP 4 /* food a walking-in Farmer or Fisherman is counted as */

/* Ring plots a Farmer could work: land that is neither Hills nor Mountains,
 * not taken by another colony or a tribe, and not a forest the colony keeps
 * for lumber (ai_euro_forest_keep). */
static int ai_euro_expert_farm_plots(const ColonizeTurnContext* ctx, const ColonizeWorld* w, const ColonizeColony* c) {
  int n = 0;
  const int ring = colonies_work_plot_count(ctx->colonies, c);
  for (int ti = 0; ti < ring; ++ti) {
    int dx = 0;
    int dy = 0;
    if (!colonies_field_tile_delta(ti, &dx, &dy)) {
      continue;
    }
    const int tx = c->x + dx;
    const int ty = c->y + dy;
    const int pedia = map_pedia_terrain_index_at(ctx->map, tx, ty);
    n += map_tile_is_land(ctx->map, tx, ty) && pedia != 0x1b && pedia != 0x1c &&
         colonies_plot_blocked_mask(w, c, ti) == 0 && !ai_euro_forest_keep(ctx, c, tx, ty);
  }
  return n;
}

/* Open-water ring plots, the most Fishermen the colony can seat. */
static int ai_euro_expert_fish_plots(const ColonizeTurnContext* ctx, const ColonizeWorld* w, const ColonizeColony* c) {
  int n = 0;
  const int ring = colonies_work_plot_count(ctx->colonies, c);
  for (int ti = 0; ti < ring; ++ti) {
    int dx = 0;
    int dy = 0;
    if (colonies_field_tile_delta(ti, &dx, &dy) && map_tile_is_water(ctx->map, c->x + dx, c->y + dy) &&
        map_coords_inset(ctx->map, c->x + dx, c->y + dy) && colonies_plot_blocked_mask(w, c, ti) == 0) {
      ++n;
    }
  }
  return n;
}

/*
 * MOD_AI_IMPROVEMENTS #1939 (not DOS): the own colony on continent `cid` an
 * expert Colonist should join, or -1. A craft, Statesman, Preacher,
 * Carpenter etc. goes to the nearest colony with someone doing his job
 * without the skill (less experts of that job already walking there). A
 * Farmer or Fisherman goes to the colony with the least food to spare (each
 * food expert walking in counts AI_EURO_EXPERT_FOOD_STEP), so they spread
 * out, among colonies with a plot for him: a Fisherman needs Docks and a
 * free water plot (or an unskilled Fisherman to replace), a Farmer a free
 * farmable plot (ai_euro_expert_farm_plots). A Fisherman with no such colony
 * falls back to the nearest one with a water plot and no Fisherman, Docks or
 * not (user, 2026-11-29).
 */
int ai_euro_expert_target(const ColonizeTurnContext* ctx, const ColonizeUnit* u, int cid) {
  if (!ctx || !ctx->colonies || !ctx->map || !ctx->units || !u) {
    return -1;
  }
  const int job = u->profession;
  if (job < 0 || job > COLONIZE_PROF_STATESMAN || !ai_euro_5952_job_is_expert(job)) {
    return -1;
  }
  const bool food = job == COLONIZE_PROF_FARMER || job == COLONIZE_PROF_FISHERMAN;
  const ColonizeWorld w = world_from_turn_ctx(ctx);
  int best = -1;
  int best_score = INT_MAX;
  int fallback = -1; /* nearest colony with water and no Fisherman */
  int fallback_d = INT_MAX;
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (!c->active || c->nation_id != u->nation_id || c->colonist_count >= COLONIZE_COLONY_POP_MAX ||
        map_continent_id_at(ctx->map, c->x, c->y) != cid) {
      continue;
    }
    int amateurs = 0;
    int doing = 0;
    int experts = 0;
    for (int s = 0; s < c->colonist_count && s < COLONIZE_COLONY_POP_MAX; ++s) {
      const ColonizeColonist* m = &c->colonists[s];
      if (!m->active || colonies_colonist_occupation_job(ctx->colonies, m) != job) {
        continue;
      }
      ++doing;
      if (m->profession == job) {
        ++experts;
      } else {
        ++amateurs;
      }
    }
    int walking = 0;
    int food_walking = 0;
    for (int k = 0; k < units_slot_end(ctx->units); ++k) {
      const ColonizeUnit* o = &ctx->units->units[k];
      if (!o->active || o == u || o->nation_id != u->nation_id || o->col1_ai_plan != 0x33 ||
          o->goto_x != c->x || o->goto_y != c->y) {
        continue;
      }
      walking += o->profession == job;
      food_walking += o->profession == COLONIZE_PROF_FARMER || o->profession == COLONIZE_PROF_FISHERMAN;
    }
    const int dist = map_dos_dist(c->x - u->x, c->y - u->y);
    int score = dist;
    if (food) {
      if (job == COLONIZE_PROF_FISHERMAN) {
        if (doing + walking == 0 && dist < fallback_d && ai_euro_expert_fish_plots(ctx, &w, c) > 0) {
          fallback = c->id;
          fallback_d = dist;
        }
        if (!colony_yield_colony_has_docks(ctx->colonies, c) ||
            (amateurs == 0 && doing + walking >= ai_euro_expert_fish_plots(ctx, &w, c))) {
          continue;
        }
      } else if (amateurs == 0 && experts + walking >= ai_euro_expert_farm_plots(ctx, &w, c)) {
        continue;
      }
      int gross[AI_EURO_5952_LEDGER_SLOTS];
      int demand[AI_EURO_5952_LEDGER_SLOTS];
      ai_euro_5952_ledgers(&w, ctx->colonies, c, ctx->col1_ok ? ctx->col1 : NULL, gross, demand);
      const int spare = gross[COLONIZE_CARGO_FOOD] - demand[COLONIZE_CARGO_FOOD] +
                        food_walking * AI_EURO_EXPERT_FOOD_STEP;
      score = spare * 4 + dist;
    } else if (job == COLONIZE_PROF_PREACHER) {
      /* A Firebrand Preacher goes to a mission colony with a Church seat. */
      if (!ai_euro_mission_colony(ctx->colonies, ctx->col1_ok ? ctx->col1 : NULL, c) ||
          experts + walking >= COLONIZE_BUILDING_MAX_WORKERS || !colony_governor_feeds_one_more(&w, c)) {
        continue;
      }
    } else if (amateurs - walking <= 0 || !colony_governor_feeds_one_more(&w, c)) {
      continue;
    }
    if (score < best_score) {
      best_score = score;
      best = c->id;
    }
  }
  return best >= 0 ? best : fallback;
}

/* ===== Mission colonies ===== */

/* Crosses are the nation's, so they are worked where a Firebrand Preacher
 * makes most: a Cathedral doubles him, then a standing Church (so the pick
 * holds while SoL moves), then SoL adds to him, then size. -1: under 3
 * colonists, too few to spare one, or inland. */
static int ai_euro_mission_score(const ColonizeColonyPool* pool, const ColonizeCol1Save* col1, const ColonizeColony* c) {
  const int pop = colonies_headcount(c);
  if (pop < 3 || (c->colony_flags & COLONIZE_COLONY_FLAG_COASTAL) == 0) {
    return -1; /* #1968: coastal only, so hulls can land Preachers there */
  }
  const bool cathedral = colonies_has_building_row(pool, c, COLONY_BUILDING_CATHEDRAL);
  const bool church = cathedral || colonies_has_building_row(pool, c, COLONY_BUILDING_CHURCH);
  return (cathedral ? 100000 : 0) + (church ? 10000 : 0) + (6 + colony_prod_sol_bonus(col1, c)) * 100 + pop;
}

bool ai_euro_mission_colony(const ColonizeColonyPool* pool, const ColonizeCol1Save* col1, const ColonizeColony* col) {
  if (!pool || !col || !col->active) {
    return false;
  }
  const int mine = ai_euro_mission_score(pool, col1, col);
  if (mine < 0) {
    return false;
  }
  int firebrands = 0;
  int better = 0;
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* o = &pool->colonies[i];
    if (!o->active || o->nation_id != col->nation_id) {
      continue;
    }
    for (int s = 0; s < o->colonist_count && s < COLONIZE_COLONY_POP_MAX; ++s) {
      firebrands += o->colonists[s].active && o->colonists[s].profession == COLONIZE_PROF_PREACHER;
    }
    if (o != col) {
      const int sc = ai_euro_mission_score(pool, col1, o);
      better += sc > mine || (sc == mine && o->id < col->id);
    }
  }
  const int want = firebrands > 3 ? (firebrands + 2) / 3 : 1; /* a Church seats three */
  return better < want;
}

#define AI_EURO_GRADUATE_RANGE 8 /* tiles: "a colony nearby" for #1958 */

/*
 * MOD_AI_IMPROVEMENTS #1958 (not DOS): a school graduate whose new skill his
 * colony cannot use (no one there works it unskilled, and the expert pick
 * ai_euro_expert_target names another colony within AI_EURO_GRADUATE_RANGE
 * tiles) leaves as a Colonist instead of staying in a job outside his skill;
 * the 5952 absorb arm leaves him be (#1940) and the labor arm walks him
 * there (#1939). Not below 2 colonists, nor under the #1938 Stockade floor.
 */
void ai_euro_improved_place_graduates(
  const ColonizeWorld* w, ColonizeColony* c, const int* slot, const int* prof, int n
) {
  if (!w || !w->units || !w->colonies || !w->map || !c || !c->active) {
    return;
  }
  ColonizeTurnContext ctx;
  memset(&ctx, 0, sizeof(ctx));
  ctx.units = w->units;
  ctx.colonies = w->colonies;
  ctx.map = w->map;
  ctx.col1 = w->col1;
  ctx.col1_ok = w->col1_ok;
  ctx.human_nation = w->human_nation;
  if (!ai_euro_improved(&ctx, c->nation_id)) {
    return;
  }
  const int cid = map_continent_id_at(w->map, c->x, c->y);
  for (int k = n - 1; k >= 0; --k) { /* high slots first: an eject shifts those above */
    const int i = slot[k];
    if (i < 0 || i >= c->colonist_count || c->colonist_count <= 2 || c->colonists[i].profession != prof[k] ||
        colonies_colonist_occupation_job(w->colonies, &c->colonists[i]) == prof[k] ||
        !colonies_eject_allowed(w->colonies, c) ||
        (colonies_has_fortification(w->colonies, c) && c->colonist_count <= 3)) {
      continue;
    }
    bool amateur = false;
    for (int j = 0; j < c->colonist_count && !amateur; ++j) {
      amateur = c->colonists[j].active && c->colonists[j].profession != prof[k] &&
                colonies_colonist_occupation_job(w->colonies, &c->colonists[j]) == prof[k];
    }
    ColonizeUnit probe;
    memset(&probe, 0, sizeof(probe));
    probe.profession = prof[k];
    probe.nation_id = c->nation_id;
    probe.x = c->x;
    probe.y = c->y;
    const int target = amateur ? -1 : ai_euro_expert_target(&ctx, &probe, cid);
    const ColonizeColony* t = target >= 0 && target != c->id ? colonies_get(w->colonies, target) : NULL;
    if (!t || map_dos_dist(t->x - c->x, t->y - c->y) > AI_EURO_GRADUATE_RANGE) {
      continue;
    }
    if (getenv("AI_IMPROVED_TRACE")) {
      fprintf(stderr, "[graduate] n%d %s -> %s skill %d\n", c->nation_id, c->name, t->name, prof[k]);
    }
    (void)colonies_eject_colonist(w->colonies, c->id, i, w->units, COLONIZE_EJECT_COLONIST);
  }
}

int ai_euro_pioneer_act(ColonizeTurnContext* ctx, ColonizeUnit* u, int nation_id) {
  if (!ctx || !ctx->map || !ctx->units || !u || !u->active || units_is_sea(ctx->units, u->id) ||
      !units_is_on_map(u) || !units_is_pioneer(ctx->units, u->id) ||
      u->tools < UNITS_EQUIP_TOOLS_STEP || u->orders == UNITS_ORDER_CLEAR_PLOW ||
      u->orders == UNITS_ORDER_BUILD_ROAD || nation_id < 0 || nation_id > 3) {
    return 0;
  }
  if (ai_euro_pioneer_released(ctx, u)) {
    return 0;
  }
  const int cid = map_continent_id_at(ctx->map, u->x, u->y);
  int best = -1;
  int best_d = 1 << 30;
  for (int i = 0; i < s_job_count[nation_id]; ++i) {
    const AiPioneerJob* j = &s_jobs[nation_id][i];
    if (!ai_euro_pjob_live(ctx, j)) {
      ai_euro_pjob_drop(nation_id, i--);
      continue;
    }
    const int d = map_dos_dist(j->x - u->x, j->y - u->y);
    if (d < best_d && map_continent_id_at(ctx->map, j->x, j->y) == cid &&
        !ai_euro_pjob_claimed(ctx->units, u, j->x, j->y) &&
        !ai_euro_pjob_threatened(ctx, nation_id, j->x, j->y)) {
      best = i;
      best_d = d;
    }
  }
  const bool trace = getenv("AI_IMPROVED_TRACE") != NULL;
  if (best < 0) {
    if (trace) {
      fprintf(stderr, "[pjob] n%d u%d (%d,%d) tools %d: no job (%d listed)\n", nation_id, u->id, u->x,
              u->y, u->tools, s_job_count[nation_id]);
    }
    if (ai_euro_pjob_open_on(ctx, nation_id, cid) > 0) {
      /* pt2 P5: every job here is taken; the colony keeps this Pioneer out
       * for them (P3), so wait for the next post instead of wandering off. */
      units_mp_exhaust_unit(ctx->units, u->id);
      return 1;
    }
    return 0;
  }
  const AiPioneerJob job = s_jobs[nation_id][best];
  if (trace) {
    fprintf(stderr, "[pjob] n%d u%d (%d,%d) tools %d orders %d -> (%d,%d) kind %u\n", nation_id, u->id,
            u->x, u->y, u->tools, u->orders, job.x, job.y, job.kind);
  }
  if (job.x == u->x && job.y == u->y) {
    const ColonizeWorld w = world_from_turn_ctx(ctx);
    /* Work under way here (the counter is zeroed on completion): 0a60's
     * contact-claim probe overwrote its order with 10 at the nation-turn top,
     * so restore it and let the body resume instead of restarting at 0. */
    u->orders = u->col1_counter16 > 0
      ? (job.kind == PIONEER_PLAN_ROAD ? UNITS_ORDER_BUILD_ROAD : UNITS_ORDER_CLEAR_PLOW)
      : UNITS_ORDER_NONE;
    const bool ok = job.kind == PIONEER_PLAN_ROAD
      ? units_pioneer_road_w(&w, u->id, NULL, NULL, NULL)
      : units_pioneer_plow_w(&w, u->id, NULL, NULL, NULL);
    if (!ok) {
      ai_euro_pjob_drop(nation_id, best); /* the body refused it: forget the job */
      return 0;
    }
    units_mp_exhaust_unit(ctx->units, u->id);
    return 1;
  }
  const int id = u->id;
  const int ox = u->x;
  const int oy = u->y;
  u->orders = AI_EURO_ACT_GOAL;
  u->goto_x = job.x;
  u->goto_y = job.y;
  ai_euro_goal_walk_479b(ctx, u);
  ColonizeUnit* after = units_get(ctx->units, id);
  if (after && after->active && after->x == ox && after->y == oy &&
      !(after->x == job.x && after->y == job.y)) {
    /* No step toward it: unreachable for now; the colony re-posts it later. */
    ai_euro_pjob_drop(nation_id, best);
    after->orders = UNITS_ORDER_NONE;
    return 0;
  }
  return 1;
}

/* ===== Europe training ===== */

int ai_euro_europe_train_expert(ColonizeTurnContext* ctx, int nation, int profession) {
  if (!ctx || !ctx->units || nation < 0 || nation > 3) {
    return 0;
  }
  const int dock = 236 + nation; /* the nation's Europe park tile, as the 5d04 hires use */
  for (int i = 0; i < units_slot_end(ctx->units); ++i) {
    const ColonizeUnit* o = &ctx->units->units[i];
    if (o->active && o->nation_id == nation && o->x == dock && o->y == dock &&
        o->profession == profession) {
      return 0;
    }
  }
  const int lt = ai_euro_5d04_port_type_for(ctx->units, 0);
  if (lt < 0 || !units_spawn_room(ctx->units, nation)) {
    return 0;
  }
  const int id = units_spawn_allow_stack(ctx->units, lt, dock, dock);
  ColonizeUnit* u = units_get(ctx->units, id);
  if (!u) {
    return 0;
  }
  units_set_nation(u, nation);
  u->moves = units_max_mp(ctx->units, id);
  u->orders = UNITS_ORDER_SENTRY; /* parked in the harbour like a 5d04 recruit */
  u->profession = (uint8_t)profession;
  return 1;
}

/* ===== Boycotts (#1982) ===== */

/* #1982 (not DOS): DOS's AI trades boycotted goods freely, ships and buys
 * alike; an improved nation honours its boycotts as a human must. Its Custom
 * Houses still sell them (FUN_364b_0688 has no boycott test). */
bool ai_euro_improved_boycotted(const ColonizeTurnContext* ctx, int nation, int cargo) {
  return ctx && ctx->col1_ok && ctx->col1 && nation >= 0 && nation < 4 && cargo >= 0 &&
         cargo < COLONIZE_CARGO_COUNT && ai_euro_improved(ctx, nation) &&
         (ctx->col1->nation[nation].boycott_bitmap & (1u << cargo)) != 0;
}

/* Back taxes that lift the boycott on `cargo`: 500 times its Europe ask
 * (FUN_38fd_2dfe, without DOS's 16-bit wrap). */
long ai_euro_improved_boycott_lift_cost(const ColonizeTurnContext* ctx, int nation, int cargo) {
  return 500L * europe_nation_buy_price(ctx->europe, ctx->col1, nation, cargo);
}

/* Share (percent) of the nation's stock of `cargo` held in colonies with a
 * Custom House, which keep selling it under a boycott. */
static int ai_euro_improved_custom_share(const ColonizeTurnContext* ctx, int nation, int cargo) {
  const int ch_row = colonies_building_row(ctx->colonies, COLONY_BUILDING_CUSTOM_HOUSE);
  long all = 0;
  long ch = 0;
  for (int i = 0; ctx->colonies && i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (c->active && c->nation_id == nation) {
      all += c->stock[cargo];
      ch += ch_row >= 0 && ch_row < COLONIZE_BUILDING_TYPES_MAX && c->has_building[ch_row] ? c->stock[cargo] : 0;
    }
  }
  return all > 0 ? (int)(ch * 100 / all) : 0;
}

/* Gold a boycott on `cargo` costs the nation over `turns` turns: its average
 * Europe sales of the good per turn so far (trade.gold), less the share its
 * Custom Houses would still sell, plus its average purchases of it, which
 * the boycott stops outright. ponytail: the whole game's average, not a
 * recent window. */
long ai_euro_improved_boycott_loss(const ColonizeTurnContext* ctx, int nation, int cargo, int turns) {
  if (!ctx || !ctx->col1_ok || !ctx->col1 || nation < 0 || nation > 3 || cargo < 0 || cargo >= COLONIZE_CARGO_COUNT) {
    return 0;
  }
  const long played = ctx->col1->head.turn > 0 ? (long)ctx->col1->head.turn : 1L;
  const long gold = (long)ctx->col1->nation[nation].trade.gold[cargo];
  const long sold = gold > 0 ? gold * (100 - ai_euro_improved_custom_share(ctx, nation, cargo)) / 100 : 0;
  const long bought = gold < 0 ? -gold : 0;
  return (sold + bought) * turns / played;
}

/* Raise accepted vs tea party over `cargo` (dumping `tons` of it): the party
 * keeps `delta` percent of tax off every Europe and Custom House sale for
 * AI_EURO_TAX_HORIZON turns (a raise is for good; sales taken at twice the
 * average so far, the current rate when they grew steadily), and costs the
 * goods dumped, at their after-tax Europe value, plus the boycott, which is
 * never dearer than its back taxes: the nation lifts it once it bites
 * (ai_euro_improved_lift_boycotts). */
bool ai_euro_improved_tea_party_worth(const ColonizeTurnContext* ctx, int nation, int delta, int cargo, int tons) {
  if (!ai_euro_improved(ctx, nation) || delta <= 0 || cargo < 0 || cargo >= COLONIZE_CARGO_COUNT) {
    return false;
  }
  const ColonizeCol1Nation* nat = &ctx->col1->nation[nation];
  const long played = ctx->col1->head.turn > 0 ? (long)ctx->col1->head.turn : 1L;
  long sales = 0;
  for (int g = 0; g < COLONIZE_CARGO_COUNT; ++g) {
    sales += nat->trade.gold[g] > 0 ? (long)nat->trade.gold[g] : 0;
  }
  const long saved = 2 * sales * delta / 100 * AI_EURO_TAX_HORIZON / played;
  const int tax = europe_tax_byte(nat->tax_rate);
  const long dumped = europe_net_after_tax(europe_nation_sell_price(ctx->europe, ctx->col1, nation, cargo) * tons, tax);
  long boycott = ai_euro_improved_boycott_loss(ctx, nation, cargo, AI_EURO_TAX_HORIZON);
  const long lift = ai_euro_improved_boycott_lift_cost(ctx, nation, cargo);
  boycott = boycott < lift ? boycott : lift;
  if (getenv("AI_BOYCOTT_TRACE")) {
    fprintf(stderr, "[boycott] n%d t%ld raise %d cargo %d tons %d saved %ld dumped %ld boycott %ld lift %ld\n", nation,
            played, delta, cargo, tons, saved, dumped, boycott, lift);
  }
  return saved > dumped + boycott;
}

/* What the nation's boycotts cost it, the gold Fugger would save: each
 * boycotted good's blocked trade over AI_EURO_TAX_HORIZON turns, capped at
 * its back taxes. */
long ai_euro_improved_boycott_burden(const ColonizeTurnContext* ctx, int nation) {
  if (!ctx || !ctx->col1_ok || !ctx->col1 || nation < 0 || nation > 3) {
    return 0;
  }
  long sum = 0;
  for (int g = 0; g < COLONIZE_CARGO_COUNT; ++g) {
    if ((ctx->col1->nation[nation].boycott_bitmap & (1u << g)) != 0) {
      const long loss = ai_euro_improved_boycott_loss(ctx, nation, g, AI_EURO_TAX_HORIZON);
      const long lift = ai_euro_improved_boycott_lift_cost(ctx, nation, g);
      sum += loss < lift ? loss : lift;
    }
  }
  return sum;
}

/* Pays the back taxes on a boycotted good once the trade it blocks over the
 * next AI_EURO_BOYCOTT_LIFT_TURNS turns is worth more than they cost, out of
 * free gold. */
void ai_euro_improved_lift_boycotts(ColonizeTurnContext* ctx, int nation) {
  if (!ai_euro_improved(ctx, nation) || !ctx->col1_ok || !ctx->col1) {
    return;
  }
  ColonizeCol1Nation* nat = &ctx->col1->nation[nation];
  for (int g = 0; g < COLONIZE_CARGO_COUNT && nat->boycott_bitmap != 0; ++g) {
    if ((nat->boycott_bitmap & (1u << g)) == 0) {
      continue;
    }
    const long cost = ai_euro_improved_boycott_lift_cost(ctx, nation, g);
    if (cost > 0 && ai_euro_improved_boycott_loss(ctx, nation, g, AI_EURO_BOYCOTT_LIFT_TURNS) > cost &&
        ai_euro_gold_free(ctx, nation) >= cost) {
      europe_nation_gold_add(ctx->europe, ctx->col1, nation, -cost);
      nat->boycott_bitmap = (uint16_t)(nat->boycott_bitmap & ~(1u << g));
      if (getenv("AI_BOYCOTT_TRACE")) {
        fprintf(stderr, "[boycott] n%d t%d lifts cargo %d for %ld\n", nation, (int)ctx->col1->head.turn, g, cost);
      }
    }
  }
}

/* ===== Treasure (#1984) ===== */

/* Nearest own coastal colony on continent cid (its id), or -1. */
int ai_euro_improved_treasure_port(const ColonizeTurnContext* ctx, int nation, int x, int y, int cid) {
  int best = -1;
  int best_d = INT_MAX;
  for (int i = 0; ctx && ctx->colonies && ctx->map && i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (!c->active || c->nation_id != nation || (c->colony_flags & COLONIZE_COLONY_FLAG_COASTAL) == 0 ||
        map_continent_id_at(ctx->map, c->x, c->y) != cid) {
      continue;
    }
    const int d = map_dos_dist(c->x - x, c->y - y);
    if (d < best_d) {
      best_d = d;
      best = c->id;
    }
  }
  return best;
}

/* The King's galleon cut the human would pay (FUN_5fef_1908, as
 * units_king_galleon_share_pct), with the difficulty mirrored (4 - level);
 * none after the declaration, when the human cashes at full value too. The
 * AI always takes the galleon, even when it owns one. */
int ai_euro_improved_treasure_crown_pct(const ColonizeTurnContext* ctx, int nation) {
  if (!ctx || !ctx->col1 || nation < 0 || nation > 3 || ctx->col1->head.game_options.woi != 0) {
    return 0;
  }
  int pct = europe_tax_byte(ctx->col1->nation[nation].tax_rate);
  if (!founding_fathers_nation_has(ctx->col1, nation, FF_HERNAN_CORTES)) {
    const int by_diff = (4 - (int)ctx->col1->head.difficulty + 10) * 5;
    pct = by_diff > pct * 2 ? by_diff : pct * 2;
  }
  return pct > 90 ? 90 : pct < 0 ? 0 : pct;
}

/* ===== Sale tax ===== */

int ai_euro_improved_sale_net(ColonizeTurnContext* ctx, int nation, int gross) {
  if (gross <= 0 || !ctx || !ctx->col1 || !ai_euro_improved(ctx, nation)) {
    return gross;
  }
  const int net = europe_net_after_tax(gross, europe_tax_byte(ctx->col1->nation[nation].tax_rate));
  europe_credit_sale_tax(ctx->col1, nation, gross, net);
  return net;
}

/* ===== Wartime front ===== */

/* An armed land unit or, with `colonies`, a colony of a European power at war
 * with `nation` within r tiles of (x, y). Feeds the wartime redeploy, the
 * Artillery sally and the founding-site skip (discard game t300-t355). */
bool ai_euro_improved_war_enemy_near(
  const ColonizeTurnContext* ctx, int nation, int x, int y, int r, bool colonies
) {
  const ColonizeCol1Save* col1 = ctx->col1_ok ? ctx->col1 : NULL;
  if (!col1 || nation < 0 || nation > 3) {
    return false;
  }
  bool war[4] = {false, false, false, false};
  bool any = false;
  for (int n = 0; n < 4; ++n) {
    war[n] = n != nation && ai_diplo_at_war(col1, nation, n);
    any = any || war[n];
  }
  if (!any) {
    return false;
  }
  for (int i = 0; ctx->units && i < units_slot_end(ctx->units); ++i) {
    const ColonizeUnit* u = &ctx->units->units[i];
    if (!u->active || u->nation_id < 0 || u->nation_id >= 4 || !war[u->nation_id] || !units_is_on_map(u) ||
        abs(u->x - x) > r || abs(u->y - y) > r) {
      continue;
    }
    const int dtype = ai_euro_20e6_dos_type(ctx->units, u);
    if (ai_euro_20e6_type_combat(dtype) > 1 && (dtype < 0x0d || dtype > 0x12)) {
      return true;
    }
  }
  for (int i = 0; colonies && ctx->colonies && i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (c->active && c->nation_id >= 0 && c->nation_id < 4 && war[c->nation_id] && abs(c->x - x) <= r &&
        abs(c->y - y) <= r) {
      return true;
    }
  }
  return false;
}

/* ===== Standing army ===== */

/* #1931: armed land units (combat > 1: Soldiers, Dragoons, Artillery,
 * Continentals) the nation owns, in the field, in Europe or aboard. */
int ai_euro_improved_army_count(const ColonizeTurnContext* ctx, int nation) {
  int n = 0;
  for (int i = 0; ctx && ctx->units && i < units_slot_end(ctx->units); ++i) {
    const ColonizeUnit* u = &ctx->units->units[i];
    if (!u->active || u->nation_id != nation) {
      continue;
    }
    const int dtype = ai_euro_20e6_dos_type(ctx->units, u);
    n += ai_euro_20e6_type_combat(dtype) > 1 && (dtype < 0x0d || dtype > 0x12);
  }
  return n;
}

/* #1981: Jan de Witt's Foreign Affairs detail (or the Complete Map) gives an
 * improved nation the true strength of its rivals; without him it knows only
 * the rival units it watches this turn and the colonies it has seen. */
bool ai_euro_improved_has_intel(const ColonizeTurnContext* ctx, int nation) {
  return ctx && ctx->col1_ok && ctx->col1 &&
         (ctx->col1->head.show_entire_map != 0 || founding_fathers_nation_has(ctx->col1, nation, FF_JAN_DE_WITT));
}

/* #1981: rival unit `u` is known to `nation`: de Witt's intel, or `u` stands
 * next to one of its units or colonies (map_nation_watches_tile). */
bool ai_euro_improved_sees_unit(const ColonizeTurnContext* ctx, int nation, const ColonizeUnit* u) {
  return ai_euro_improved_has_intel(ctx, nation) ||
         (ctx->map && units_is_on_map(u) && map_nation_watches_tile(ctx->map, u->x, u->y, nation));
}

/* How much of the full army an improved nation needs on continent `cont`,
 * 0..100. Full (100) at war with a European power that has a colony or armed
 * unit there, and for Spain where villages stand (its conquest army).
 * Otherwise rival strength there — armed land units (a human's count 1.5x,
 * as in DOS's 5952 threat scan) plus one per rival colony, which can arm its
 * colonists — against the full army the nation's own colonists there call
 * for. ponytail: a colony counts as one latent unit, whatever its size.
 * #1981: with de Witt (ai_euro_improved_has_intel) the count is the true one.
 * Without him it sees only colonies it knows (colonies_known_to) and armed
 * units it watches this turn, and guesses each rival fields at least
 * (4 + difficulty) per ten colonists it last saw in those colonies, the army
 * an improved nation keeps itself. */
int ai_euro_improved_threat_pct(const ColonizeTurnContext* ctx, int nation, int cont) {
  if (!ctx || !ctx->map || !ctx->colonies || !ctx->col1_ok || !ctx->col1 || nation < 0 || nation > 3) {
    return 100;
  }
  const ColonizeCol1Save* col1 = ctx->col1;
  if (nation == 2 && col1->tribe) { /* Spain */
    for (uint16_t i = 0; i < col1->head.tribe_count; ++i) {
      const ColonizeCol1Tribe* t = &col1->tribe[i];
      if (t->nation_id >= 4 && t->nation_id <= 11 && map_continent_id_at(ctx->map, t->x, t->y) == cont) {
        return 100;
      }
    }
  }
  bool war[4] = {false, false, false, false};
  for (int n = 0; n < 4; ++n) {
    war[n] = n != nation && ai_diplo_at_war(col1, nation, n);
  }
  const bool intel = ai_euro_improved_has_intel(ctx, nation);
  const int per10 = 4 + (int)col1->head.difficulty;
  int rival2 = 0; /* rival strength, doubled */
  int seen2[4] = {0, 0, 0, 0}; /* armed units known, doubled */
  int guess2[4] = {0, 0, 0, 0}; /* armed units guessed without de Witt, doubled */
  int own_pop = 0;
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (!c->active || c->nation_id < 0 || c->nation_id > 3 || map_continent_id_at(ctx->map, c->x, c->y) != cont) {
      continue;
    }
    if (c->nation_id == nation) {
      own_pop += (int)c->population;
    } else if (!intel && !colonies_known_to(c, nation, false)) {
      continue;
    } else if (war[c->nation_id]) {
      return 100;
    } else {
      rival2 += 2;
      if (!intel) {
        guess2[c->nation_id] += (int)c->pop_on_map[nation] * per10 * (c->nation_id == ctx->human_nation ? 3 : 2) / 10;
      }
    }
  }
  for (int i = 0; ctx->units && i < units_slot_end(ctx->units); ++i) {
    const ColonizeUnit* u = &ctx->units->units[i];
    if (!u->active || u->nation_id < 0 || u->nation_id > 3 || u->nation_id == nation || !units_is_on_map(u) ||
        map_continent_id_at(ctx->map, u->x, u->y) != cont) {
      continue;
    }
    const int dtype = ai_euro_20e6_dos_type(ctx->units, u);
    if (ai_euro_20e6_type_combat(dtype) <= 1 || (dtype >= 0x0d && dtype <= 0x12) ||
        !ai_euro_improved_sees_unit(ctx, nation, u)) {
      continue;
    }
    if (war[u->nation_id]) {
      return 100;
    }
    seen2[u->nation_id] += u->nation_id == ctx->human_nation ? 3 : 2;
  }
  for (int n = 0; n < 4; ++n) {
    rival2 += seen2[n] > guess2[n] ? seen2[n] : guess2[n];
  }
  const int full2 = own_pop * per10 / 5; /* full army, doubled */
  if (full2 <= 0 || rival2 >= full2) {
    return rival2 > 0 || full2 <= 0 ? 100 : 0;
  }
  return rival2 * 100 / full2;
}

/* #1931: the army an improved nation keeps, (4 + difficulty) per ten
 * colonists in its colonies: 0.4 a colonist on Discoverer to 0.8 on Viceroy.
 * DOS's AI fields 0.6 to 0.9 a colonist on its treasury bump and free musket
 * bank (all-AI t300). #1967: per continent, scaled by its threat
 * (ai_euro_improved_threat_pct), never under one per colony. */
int ai_euro_improved_army_target(const ColonizeTurnContext* ctx, int nation) {
  if (!ctx || !ctx->colonies || !ctx->col1_ok || !ctx->col1) {
    return 0;
  }
  enum { CONTS = 32 };
  int cont[CONTS], pop[CONTS], cols[CONTS];
  int nc = 0;
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (!c->active || c->nation_id != nation) {
      continue;
    }
    const int cid = ctx->map ? map_continent_id_at(ctx->map, c->x, c->y) : 0;
    int k = 0;
    while (k < nc && cont[k] != cid) {
      ++k;
    }
    if (k == nc) {
      if (nc == CONTS) {
        k = CONTS - 1; /* ponytail: continents past 32 pool into the last */
      } else {
        cont[nc] = cid;
        pop[nc] = cols[nc] = 0;
        ++nc;
      }
    }
    pop[k] += (int)c->population;
    cols[k]++;
  }
  int target = 0;
  for (int k = 0; k < nc; ++k) {
    const int pct = ctx->map ? ai_euro_improved_threat_pct(ctx, nation, cont[k]) : 100;
    const int t = pop[k] * (4 + (int)ctx->col1->head.difficulty) * pct / 1000;
    target += t > cols[k] ? t : cols[k];
  }
  return target;
}

bool ai_euro_improved_army_short(const ColonizeTurnContext* ctx, int nation) {
  return ai_euro_improved(ctx, nation) && ai_euro_improved_army_count(ctx, nation) < ai_euro_improved_army_target(ctx, nation);
}

/* #1932: Artillery (and damaged Artillery) owned below a third of the army
 * target, while the Europe price (500 + 100 per gun bought) is under the cap. */
bool ai_euro_improved_artillery_wanted(const ColonizeTurnContext* ctx, int nation) {
  if (!ai_euro_improved(ctx, nation) || !ctx->units || !ctx->col1_ok || !ctx->col1 || nation < 0 || nation >= 4 ||
      ai_euro_5d04_artillery_price(&ctx->col1->nation[nation]) >= AI_EURO_ARTILLERY_PRICE_CAP) {
    return false;
  }
  int guns = 0;
  for (int i = 0; i < units_slot_end(ctx->units); ++i) {
    const ColonizeUnit* u = &ctx->units->units[i];
    if (u->active && u->nation_id == nation) {
      const int dtype = ai_euro_20e6_dos_type(ctx->units, u);
      guns += dtype == 0x0b || dtype == 0x0c;
    }
  }
  return guns < ai_euro_improved_army_target(ctx, nation) / 3;
}

/* ===== Colony focus ===== */

/* #1954: an export good at its warehouse cap with no Custom House to sell it:
 * nobody hauls it away, so more of it is wasted. */
static bool ai_euro_colony_exports_stuck(const ColonizeTurnContext* ctx, const ColonizeColony* col) {
  static const int sale[] = {
    COLONIZE_CARGO_SUGAR, COLONIZE_CARGO_TOBACCO, COLONIZE_CARGO_COTTON, COLONIZE_CARGO_FURS, COLONIZE_CARGO_ORE,
    COLONIZE_CARGO_SILVER, COLONIZE_CARGO_RUM, COLONIZE_CARGO_CIGARS, COLONIZE_CARGO_CLOTH, COLONIZE_CARGO_COATS,
  };
  const int ch_row = colonies_building_row(ctx->colonies, COLONY_BUILDING_CUSTOM_HOUSE);
  if (ch_row >= 0 && ch_row < COLONIZE_BUILDING_TYPES_MAX && col->has_building[ch_row]) {
    return false;
  }
  for (size_t k = 0; k < sizeof sale / sizeof sale[0]; ++k) {
    if (col->stock[sale[k]] >= colonies_warehouse_capacity(ctx->colonies, col, sale[k])) {
      return true;
    }
  }
  return false;
}

/* ponytail: flag-driven pick. A small colony works for export (Cash), not
 * growth (Farming): its crops pay for the hulls whose Europe goods buys bring
 * the muskets the 5952 equip arm needs for Soldier and Dragoon founders
 * (spec 7, 2026-11-17: TURN1 hulls 122 -> 144, Dragoon founders 4 -> 7). */
int ai_euro_colony_focus(const ColonizeTurnContext* ctx, const ColonizeColony* col) {
  const ColonizeCol1Save* col1 = ctx->col1_ok ? ctx->col1 : NULL;
  const int pop = colonies_headcount(col);
  /* #1955: Military seats for muskets, walls and artillery; a colony under 8
   * colonists has too few hands for it to pay. */
  if (pop >= 8 && (col->ai_flags & (COLONIZE_COLONY_AI_NEEDS_GARRISON | COLONIZE_COLONY_AI_SHORT_DEFENDERS)) != 0) {
    return COLONY_GOVERNOR_MILITARY;
  }
  const int sol = colony_prod_sol_percent(col1, col);
  const int tories = (pop * (100 - sol)) / 100;
  const int thresh = 6 + (col1 ? (int)col1->head.difficulty : 0); /* the F4 mirror */
  if (tories + 1 >= thresh || (sol < 50 && pop >= 4)) {
    return COLONY_GOVERNOR_POLITICS;
  }
  /* #1868: past 50% tax a small colony's exports pay little (pt7g t528, 75%:
   * ~20 Fur Traders on 2-5 furs a turn, food +3 a colony, no growth);
   * Farming there doubled the 24 small colonies' food surplus at equal
   * bells. ponytail: the 50% line is a guess, not measured. #1954: or when
   * its exports sit at the warehouse cap (the AI rarely reaches 50%).
   * #1956: Industry only from 8 colonists; smaller colonies work Cash or
   * Farming. */
  if (pop < 8) {
    const int tax = col1 && col->nation_id >= 0 && col->nation_id < 4
                      ? europe_tax_byte(col1->nation[col->nation_id].tax_rate) : 0;
    return tax >= 50 || ai_euro_colony_exports_stuck(ctx, col) ? COLONY_GOVERNOR_FARMING : COLONY_GOVERNOR_CASH;
  }
  return COLONY_GOVERNOR_INDUSTRY;
}

/* ===== Upkeep reserve ===== */

long ai_euro_gold_free(const ColonizeTurnContext* ctx, int nation) {
  return (long)(int32_t)europe_nation_gold(ctx->europe, ctx->col1, nation) -
         ai_euro_upkeep_reserve(ctx->col1, ctx->colonies, ctx->human_nation, nation);
}

/* ===== Forest reserve ===== */

static bool ai_euro_is_forest_class(int cls) {
  return cls >= 8 && cls <= 0x17;
}

int ai_euro_forest_workable(const ColonizeTurnContext* ctx, const ColonizeColony* col) {
  if (!ctx || !ctx->map || !ctx->colonies || !col) {
    return 0;
  }
  const ColonizeWorld w = world_from_turn_ctx(ctx);
  const int ring = colonies_work_plot_count(ctx->colonies, col);
  int n = 0;
  for (int ti = 0; ti < ring; ++ti) {
    int dx = 0;
    int dy = 0;
    if (!colonies_field_tile_delta(ti, &dx, &dy)) {
      continue;
    }
    const int tx = col->x + dx;
    const int ty = col->y + dy;
    if (!map_coords_inset(ctx->map, tx, ty) ||
        !ai_euro_is_forest_class(map_dos_terr_class_at(ctx->map, tx, ty)) ||
        colonies_plot_blocked_mask(&w, col, ti) != 0 ||
        colonies_indian_claim_tribe_from_w(&w, col->nation_id, col->x, col->y, tx, ty) >= 0 ||
        ai_euro_pjob_kind_at(col->nation_id, tx, ty) == PIONEER_PLAN_CLEAR) {
      continue; /* already posted for clearing */
    }
    ++n;
  }
  return n;
}

/* ponytail: fixed reserve, 2 forests plus one for a colony of 8+; size it from
 * the build queue's lumber need if colonies still run dry. */
int ai_euro_forest_reserve(const ColonizeColony* col) {
  return 2 + (col && col->population >= 8 ? 1 : 0);
}

bool ai_euro_forest_keep(const ColonizeTurnContext* ctx, const ColonizeColony* col, int tx, int ty) {
  if (!ctx || !ctx->map || !ai_euro_is_forest_class(map_dos_terr_class_at(ctx->map, tx, ty))) {
    return false;
  }
  return map_resource_type_at(ctx->map, tx, ty) != -1 ||
         ai_euro_forest_workable(ctx, col) <= ai_euro_forest_reserve(col);
}
