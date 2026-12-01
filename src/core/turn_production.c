#include "core/internal.h"
#include "core/popup_msg.h"
#include "core/turn.h"
#include "core/turn_internal.h"

#include "core/strutil.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "core/ai.h"
#include "core/units_combat.h"
#include "core/ai_diplo.h"
#include "core/ai_euro.h"
#include "core/ai_king.h"
#include "core/col1_stuff_census.h"
#include "core/colony_craft.h"
#include "core/colony_internal.h"
#include "core/colony_production.h"
#include "core/colony_yield.h"
#include "core/dos_buggy.h"
#include "core/dos_rng.h"
#include "core/europe.h"
#include "core/founding_fathers.h"
#include "core/mods.h"
#include "core/reports.h"
#include "core/reports_names.h"
#include "core/sound.h"
#include "core/woodcut.h"
#include "platform/diagnostics.h"


/*
 * Sections:
 *  - Colony production chrome & popups: SoL, inefficient gov, built, need-tools
 *  - Per-colony production tick
 *  - Colony production logging & per-nation scheduling
 *
 * europe->status is never drawn (the player sees the catalog popups): popup
 * sites copy the first sentence of their GAME.TXT section into it for unit
 * tests (catalog miss = ""; no port-written English, port_bugs.md #1405).
 */

/* ===================== Colony production chrome & popups: SoL, inefficient gov, built, need-tools (turn_emit_inefficient_gov_chrome .. turn_emit_needtools_notice) ===================== */
static bool turn_emit_inefficient_gov_chrome(
  ColonizeColony* colony,
  ColonizeCol1Save* col1,
  EuropeScreen* europe,
  int human_nation,
  int sol_after,
  AiPopupState* ai_popups,
  const ColonizeMsgCatalog* messages
) {
  if (!colony || !col1) {
    return false;
  }
  /* DS:0xa897 — dialogs only for the human's own colonies. */
  const bool chrome = (colony->nation_id == human_nation) && europe != NULL;
  /* colonist_count-first fallback, port-wide (see colony_prod_sol_bonus). */
  int pop = colonies_headcount(colony);
  if (pop < 0) {
    pop = 0;
  }
  int sol = sol_after;
  if (sol < 0) {
    sol = 0;
  }
  if (sol > 100) {
    sol = 100;
  }
  /* DOS-LITERAL FUN_364b_0688 local_82 (raw 57470 area): trunc tories, while the
   * yield penalty (colony_prod_sol_bonus) rounds half-up, so the popup could
   * say "efficient" while the penalty still applied. Fixed: half-up here too
   * (docs/tolerated_dos_bugs.md TB-65). */
  const int tories = dos_buggy_behavior() ? (pop * (100 - sol)) / 100
                                          : (pop * (100 - sol) + 50) / 100;
  /* raw 57470: 10 − difficulty, for every colony (no control test). */
  int diff = (int)col1->head.difficulty;
  if (diff < 0) {
    diff = 0;
  }
  if (diff > 4) {
    diff = 4;
  }
  int thresh = 10 - diff;
  if (ai_euro_improved_nation(col1, human_nation, colony->nation_id)) {
    thresh = 6 + diff; /* MOD_AI_IMPROVEMENTS 4.4 F4: the AI's mirrored threshold */
  }
  if (thresh < 1) {
    thresh = 1;
  }

  const char* cname = colony->name[0] ? colony->name : "";
  const char* section = NULL;

  if (tories < thresh) {
    if ((colony->colony_flags & COLONIZE_COLONY_FLAG_INEFFICIENT_GOV) != 0) {
      colony->colony_flags =
        (uint8_t)(colony->colony_flags & (uint8_t)~COLONIZE_COLONY_FLAG_INEFFICIENT_GOV);
      if (chrome && turn_report_ok_inefficient(col1)) {
        section = "EFFICIENT";
      }
    }
  } else {
    if ((colony->colony_flags & COLONIZE_COLONY_FLAG_INEFFICIENT_GOV) == 0) {
      colony->colony_flags |= COLONIZE_COLONY_FLAG_INEFFICIENT_GOV;
      if (chrome && turn_report_ok_inefficient(col1)) {
        section = "INEFFICIENT";
      }
    }
  }

  if (!section) {
    return false;
  }
  PopupMsgTokens tok;
  memset(&tok, 0, sizeof(tok));
  tok.string0 = cname;
  tok.number0 = thresh;
  tok.has_number0 = true;
  popup_msg_fill_status(messages, section, &tok, europe->status, sizeof(europe->status));
  if (!ai_popups) {
    return true;
  }
  char body[AI_POPUP_BODY_LEN];
  popup_msg_fill(messages, section, &tok, "", body, sizeof(body));
  ai_popup_enqueue_colony_event(ai_popups, colony->id, AI_POPUP_ZOOM_TAB_KEEP, body);
  return true;
}

/*
 * FUN_364b_0688 Phase D: one SoL latch or decade chrome popup for the human.
 * Match decomp nest: latch transitions before decade. Cite: colony_eot_production.md.
 */
static bool turn_emit_sol_phase_d_chrome(
  ColonizeColony* colony,
  ColonizeCol1Save* col1,
  EuropeScreen* europe,
  int human_nation,
  int sol_before,
  uint8_t flags_before,
  int sol_after,
  AiPopupState* ai_popups,
  const ColonizeMsgCatalog* messages
) {
  if (!colony || colony->nation_id != human_nation || !europe) {
    return false;
  }
  const char* section = NULL;
  const char* cname = colony->name[0] ? colony->name : "";
  const int had50 = (flags_before & COLONIZE_COLONY_FLAG_SOL_50) != 0;
  const int had100 = (flags_before & COLONIZE_COLONY_FLAG_SOL_100) != 0;

  if ((sol_after < 50) || had50) {
    if ((sol_after < 100) || had100) {
      if (sol_after < 95 && had100) {
        if (turn_report_ok_rebel_maj(col1)) {
          section = "TORYMINORITY";
        }
      } else if (sol_after < 50 && had50) {
        if (turn_report_ok_rebel_maj(col1)) {
          section = "TORYMAJORITY";
        }
      } else if (sol_before / 10 < sol_after / 10) {
        if (turn_report_ok_sons(col1)) {
          section = "SONSUP";
        }
      } else if ((sol_after + 4) / 10 < sol_before / 10) {
        if (turn_report_ok_sons(col1)) {
          section = "SONSDOWN";
        }
      }
    } else if (turn_report_ok_rebel_maj(col1)) {
      section = "REBELUNANIMOUS";
    }
  } else if (turn_report_ok_rebel_maj(col1)) {
    section = "REBELMAJORITY";
  }

  if (!section) {
    return false;
  }
  PopupMsgTokens tok;
  memset(&tok, 0, sizeof(tok));
  tok.string0 = cname;
  /* FUN_364b_0688 raw 57419-57421: FUN_281f_042e(colony nation, 0) ->
   * FUN_15b3_0144, the @COUNTRY row ("England"), not the player record's
   * new-land name ("New England", playtest C2-B3). */
  tok.string1 = reports_nation_country_phrase(colony->nation_id, 0);
  tok.number0 = sol_after;
  tok.has_number0 = true;
  /* Port status strip: the first sentence of the same catalog section as the popup. */
  popup_msg_fill_status(messages, section, &tok, europe->status, sizeof(europe->status));
  if (!ai_popups) {
    return true;
  }
  char body[AI_POPUP_BODY_LEN];
  popup_msg_fill(messages, section, &tok, "", body, sizeof(body));
  ai_popup_enqueue_colony_event(ai_popups, colony->id, AI_POPUP_ZOOM_TAB_KEEP, body);
  return true;
}

/*
 * LABELS.TXT for status-line wording, set by turn_processor_advance for the
 * duration of a slice. NULL outside the processor (unit tests) — every reader
 * passes a literal fallback.
 */
const ColonizeMsgCatalog* turn_labels = NULL;

static const char* turn_label(const char* section, int idx, const char* fallback) {
  if (turn_labels && section) {
    const ColonizeMsgSection* sec = assets_msg_find(turn_labels, section);
    if (sec && idx >= 0 && idx < sec->line_count && sec->lines[idx][0]) {
      return sec->lines[idx];
    }
  }
  return fallback;
}

/* Header comment on the prototype in turn.h. */
void turn_compose_colony_bells_crosses(
  const ColonizeColonyPool* pool,
  const ColonizeColony* colony,
  const ColonizeCol1Save* col1,
  int sol_bonus,
  int* out_bells,
  int* out_crosses
) {
  int bells = 0;
  int crosses = 0;
  if (pool && colony && colony->active) {
    const int nation_id = colony->nation_id;
    const bool nation_has_penn =
      col1 && founding_fathers_nation_has(col1, nation_id, FF_WILLIAM_PENN);
    bells = colony_prod_colony_bells_nation(pool, colony, col1, sol_bonus);
    crosses = colony_prod_colony_crosses_ff(pool, colony, nation_has_penn, sol_bonus);
  }
  if (out_bells) {
    *out_bells = bells;
  }
  if (out_crosses) {
    *out_crosses = crosses;
  }
}

/*
 * DOS @BUILT — "%STRING0 colony produces {%STRING1}." One emitter for the
 * completion paths (audit CO-11): turn_produce_one_colony's Phase L
 * building completion and turn_colony_unit_construction_one. Callers pass only the human's own
 * colony (DS:0xa897). building_row is the ColonizeBuildingRow, -1 for a unit.
 */
void turn_emit_built_chrome(
  const ColonizeMsgCatalog* messages,
  AiPopupState* ai_popups,
  const ColonizeColony* colony,
  const char* built_name,
  int building_row,
  char* status,
  size_t status_size
) {
  if (!colony) {
    return;
  }
  PopupMsgTokens tok;
  memset(&tok, 0, sizeof(tok));
  tok.string0 = colony->name[0] ? colony->name : "";
  tok.string1 = (built_name && built_name[0]) ? built_name : "";
  if (status && status_size > 0) {
    /* Debug status = @BUILT's first sentence (port_bugs.md #1405). */
    popup_msg_fill_status(messages, "BUILT", &tok, status, status_size);
  }
  /* DOS-LITERAL FUN_364b_0114 raw 56953-56963: FUN_281f_04b6(3) for Armory,
   * Magazine, Printing Press, Newspaper; 04b6(2) for every other building
   * and every unit (port_bugs.md #1401). */
  const bool pool3 = building_row == COLONY_BUILDING_ARMORY ||
                     building_row == COLONY_BUILDING_MAGAZINE ||
                     building_row == COLONY_BUILDING_PRINTING_PRESS ||
                     building_row == COLONY_BUILDING_NEWSPAPER;
  sound_request_bgm(pool3 ? 3 : 2);
  if (!ai_popups) {
    return;
  }
  char body[AI_POPUP_BODY_LEN];
  popup_msg_fill(messages, "BUILT", &tok, "", body, sizeof(body));
  ai_popup_enqueue_colony_event(ai_popups, colony->id, AI_POPUP_ZOOM_TAB_CONSTRUCTION, body);
}

/*
 * DOS-LITERAL FUN_364b_0688 Phase L construction tools check
 * (viceroy_unpacked.c raw 57737-57771). After banking this tick's hammers
 * DOS resolves the current project's cost with `FUN_281f_0ac4(0x281f,
 * colony+0x94, &local_e)` — return = hammers required, `local_e` = tools
 * required — and that resolver covers BOTH real buildings and the
 * unit-type projects (Artillery, Wagon Train, ships). Then:
 *
 *   if (colony->hammers >= hammers_need && project >= 0)          [raw 57739]
 *     if (project is a building already owned) -> @ALREADYHAVE     [raw 57783]
 *     else if (colony+0xb6 (tools) < local_e) {                    [raw 57748]
 *       if (nation < 4 && control byte 0x543f == 0)                 human
 *         if ((*(byte*)0x5384 & 0x10) == 0) {                       report opt
 *           %STRING1 = project name (FUN_281f_0d4e/0416)
 *           %NUMBER0 = tools required, %NUMBER1 = tools on hand
 *           tag = @NEEDTOOLS (DS:0xea1), plus "0" (DS:0xeab) -> @NEEDTOOLS0
 *           when the colony holds no tools at all
 *         }
 *       else colony+0xb6 = local_e;   (AI is handed the tools — ported in
 *                                       colonies_try_complete_unit_construction
 *                                       for unit projects (port_bugs.md #755) and in
 *                                       colonies_try_complete_building_ex for
 *                                       real buildings — FUN_281f_0ac4 resolves
 *                                       both kinds, so the arm is generic.
 *                                       port_bugs.md #1026.)
 *     }
 *
 * No latch: DOS re-runs this every EOT, so the notice repeats each turn the
 * project stays stalled on tools. It is NOT gated on hammers having been
 * produced this tick (DOS adds 0 and falls through), which is why this sits
 * outside turn_produce_one_colony's `hammers_add > 0` block — port_bugs.md #537,
 * where an idle-carpenter or BUY-topped colony (and every unit project) went
 * silent.
 */
/* The Phase L test: the project's hammers are in and its tools are not.
 * Returns the tools required (0 = no shortfall); *out_name = project name. */
static int turn_needtools_cost(
  const ColonizeColonyPool* pool, const ColonizeColony* colony, const char** out_name
) {
  if (!pool || !colony || colony->building_in_production < 0) {
    return 0;
  }
  const int bip = colony->building_in_production;
  const char* pname = NULL;
  int hammers_need = 0;
  int tools_cost = 0;
  if (!colonies_unit_build_info(bip, &pname, &hammers_need, &tools_cost)) {
    const ColonizeBuildingType* bt = colonies_building_type(pool, bip);
    if (!bt) {
      return 0;
    }
    /* Already-owned project takes DOS's @ALREADYHAVE arm instead (09fc bit
     * test, never set for Warehouse Expansion). */
    if (bip < COLONIZE_BUILDING_TYPES_MAX && colony->has_building[bip] &&
        colonies_building_type_row(pool, bip) != COLONY_BUILDING_WAREHOUSE_EXPANSION) {
      return 0;
    }
    pname = colonies_building_name(pool, bip);
    hammers_need = bt->hammers;
    tools_cost = bt->tools_cost;
  }
  if (hammers_need <= 0 || colony->hammers < hammers_need) {
    return 0;
  }
  if (tools_cost <= 0 || colony->stock[COLONIZE_CARGO_TOOLS] >= tools_cost) {
    return 0;
  }
  if (out_name) {
    *out_name = pname;
  }
  return tools_cost;
}

static bool turn_emit_needtools_notice(
  const ColonizeColonyPool* pool,
  const ColonizeColony* colony,
  const ColonizeCol1Save* col1,
  EuropeScreen* europe,
  int human_nation,
  AiPopupState* ai_popups,
  const ColonizeMsgCatalog* messages
) {
  if (!colony || colony->nation_id != human_nation) {
    return false;
  }
  /* Gate !(DS:0x5384 & 0x10). */
  if (col1 && col1->head.colony_report_options.report_tools_needed_for_production) {
    return false;
  }
  const char* pname = NULL;
  const int tools_cost = turn_needtools_cost(pool, colony, &pname);
  const int tools_have = colony->stock[COLONIZE_CARGO_TOOLS];
  if (tools_cost <= 0) {
    return false;
  }
  if (!europe && !ai_popups) {
    return false;
  }
  char body[AI_POPUP_BODY_LEN];
  PopupMsgTokens tok;
  memset(&tok, 0, sizeof(tok));
  tok.string0 = colony->name[0] ? colony->name : "";
  tok.string1 = (pname && pname[0]) ? pname : "";
  tok.number0 = tools_cost;
  tok.has_number0 = true;
  const char* section = "NEEDTOOLS0";
  if (tools_have > 0) {
    section = "NEEDTOOLS";
    tok.number1 = tools_have;
    tok.has_number1 = true;
  }
  popup_msg_fill(messages, section, &tok, "", body, sizeof(body));
  if (europe) {
    popup_msg_fill_status(messages, section, &tok, europe->status, sizeof(europe->status));
  }
  if (ai_popups) {
    ai_popup_enqueue_colony_event(ai_popups, colony->id, AI_POPUP_ZOOM_TAB_CONSTRUCTION, body);
  }
  return europe != NULL;
}

/*
 * MOD_COLONY_GOVERNOR autobuy (not DOS): a human colony with "Autobuy tools"
 * checked pays the Phase L tools shortfall at the colony screen's BUY price
 * (colonies_construction_gold_cost_ex; tools only, the hammers are in)
 * instead of raising @NEEDTOOLS. Returns that price, -1 when it does not
 * apply or the treasury cannot cover it (the notice then fires as usual).
 */
static int turn_autobuy_tools_price(const TurnProduceCtx* pc) {
  const ColonizeColony* colony = pc->colony;
  if (!mods_on(MOD_COLONY_GOVERNOR) || !colony || !colony->governor_autobuy ||
      colony->nation_id != pc->human_nation || turn_needtools_cost(pc->pool, colony, NULL) <= 0) {
    return -1;
  }
  const int price = colonies_construction_gold_cost_ex(pc->pool, colony, pc->col1);
  const long gold = (long)europe_nation_gold(pc->europe, pc->col1, colony->nation_id);
  return price >= 0 && gold >= price ? price : -1;
}

/* The purchase, after this tick's completion attempts, so the project
 * completes next turn as after the player's BUY (game_do_buy_construction).
 * Status strip worded like a Custom House sale: "<colony> buys <n> tools for <gold>." */
static void turn_autobuy_tools(TurnProduceCtx* pc) {
  if (turn_autobuy_tools_price(pc) < 0) {
    return;
  }
  ColonizeColony* colony = pc->colony;
  const int tools_before = colony->stock[COLONIZE_CARGO_TOOLS];
  const int gold_before = (int)europe_nation_gold(pc->europe, pc->col1, colony->nation_id);
  int gold = gold_before;
  if (!colonies_buy_construction_ex(pc->pool, colony->id, pc->col1, &gold)) {
    return;
  }
  europe_nation_gold_add(pc->europe, pc->col1, colony->nation_id, (int64_t)gold - gold_before);
  if (pc->ai_popups) {
    const EuropeScreen* europe = pc->europe;
    const char* cargo_name = (europe && COLONIZE_CARGO_TOOLS < europe->cargo_count)
                               ? europe->cargo[COLONIZE_CARGO_TOOLS].name
                               : reports_cargo_display_name(COLONIZE_CARGO_TOOLS);
    char line[AI_POPUP_BAR_MSG_LEN];
    snprintf(line, sizeof(line), "%s %s %d %s %s %d.", colony->name,
             turn_label("MODGOVERNOR", 9, ""), colony->stock[COLONIZE_CARGO_TOOLS] - tools_before,
             cargo_name, turn_label("MISC", 48, ""), gold_before - gold);
    ai_popup_enqueue_bar_sale(pc->ai_popups, line);
  }
}

/*
 * Per-nation SPECIALTY CENSUS — DOS's DS:0x9430 block (addressed as
 * -0x6bd0), 0x1d bytes, one per @JOB row. Its only writer is
 * `FUN_4962_0606` (raw 78332-78372): zero the block, then count every unit
 * of the nation whose type carries a profession slot (`FUN_281f_0b78` ->
 * FUN_15eb_0902 = units_type_default_job >= 0) by its +0x315b profession,
 * then every colonist of every colony of the nation by its specialty
 * (`FUN_281f_0c54`). The host `FUN_3844_00f2` (raw 58374) calls it through
 * `FUN_291f_0a9e` once per nation, immediately BEFORE that nation's colony
 * production loop, so the census a colony reads is the one the nation
 * started its turn with.
 *
 * The on-the-job learning gate (raw 57595) reads this block: a colonist can
 * learn field job j on the job only while the nation owns ZERO specialists
 * of j anywhere — and a success bumps the byte in place (raw 57605), so the
 * first graduate of the turn also closes the door behind him.
 *
 * (The port used to invent an `s_otj_latch` "one per job per nation per
 * turn" and cite raw 78140 for clearing it; 78140 clears +0x942c, an
 * unrelated per-nation flag block. port_bugs.md #563.)
 */
uint8_t turn_prof_census[COLONIZE_COL1_NATION_COUNT][32];

void turn_take_prof_census(ColonizeTurnContext* ctx, int nation_id) {
  if (!ctx || nation_id < 0 || nation_id > 3) {
    return;
  }
  const ColonizeWorld w = world_from_turn_ctx(ctx);
  turn_tally_professions_w(&w, nation_id, turn_prof_census[nation_id]);
}

/*
 * DOS-LITERAL FUN_364b_033a (raw 56977-57012), reached from Phase Q's
 * `thunk_FUN_291f_0988` whenever a colony's +0x97 depletion counter wraps
 * past 50. DOS does not remember which plot banked the units: it rescans the
 * colony's plots and suppresses the deposit on EVERY tile whose worker's
 * OCCUPATION (`FUN_281f_0c0e` -> FUN_15eb_0e18, colony +0x20 = the job he
 * is working, NOT the specialty at +0x40) is Ore Miner (6) / Silver Miner (7)
 * and whose resource (`FUN_137f_04b0` = map_resource_type_for_yield) is
 * Minerals (6) or Silver Deposit (12), raising one @DEPLETION (DS:0xd75) per
 * tile. A colony working two mines loses both on the same wrap (port_bugs.md
 * #1024; #1145 corrected its specialty reading of 0c0e).
 */
static int turn_deplete_colony_mines(
  const ColonizeColony* colony,
  const ColonizeWorldMap* map,
  EuropeScreen* europe,
  int human_nation,
  AiPopupState* ai_popups,
  const ColonizeMsgCatalog* messages
) {
  if (!colony || !map) {
    return 0;
  }
  int hits = 0;
  ColonizeWorkedTileIter it;
  ColonizeWorkedTile w;
  colony_yield_worked_tiles_begin(&it, colony);
  while (colony_yield_worked_tiles_next(&it, &w)) {
    const ColonizeColonist* c = w.colonist;
    if (!c || (c->field_job != COLONIZE_JOB_ORE_MINER &&
               c->field_job != COLONIZE_JOB_SILVER_MINER)) {
      continue;
    }
    const int res = map_resource_type_for_yield(map, w.x, w.y);
    if (res != 6 && res != 12) {
      continue;
    }
    /* Production API takes a const map; deplete mutates layer2. */
    map_occupancy_set_layer2(
      (ColonizeWorldMap*)(uintptr_t)map, w.x, w.y, MAP_LAYER2_SUPPRESS, true
    );
    hits++;
    if (europe && colony->nation_id == human_nation) {
      /* GAME.TXT @DEPLETION; catalog miss = "" (port_bugs.md #1099). */
      char body[AI_POPUP_BODY_LEN];
      PopupMsgTokens tok;
      memset(&tok, 0, sizeof(tok));
      tok.string0 = colony->name;
      popup_msg_fill(messages, "DEPLETION", &tok, "", body, sizeof(body));
      snprintf(europe->status, sizeof(europe->status), "%s", body);
      if (ai_popups) {
        /* 364b_0000 x,y = the depleted tile (raw 57002, port_bugs.md #1393). */
        ai_popup_enqueue_colony_event_at(
          ai_popups, colony->id, AI_POPUP_ZOOM_TAB_KEEP, body, true, w.x, w.y
        );
      }
    }
  }
  return hits;
}

/* ===================== Per-colony production tick (turn_produce_one_colony) ===================== */
/*
 * FUN_364b_0688 Phase A field composition (FUN_15eb_18ec): town commons plus
 * every worked plot, composed without touching the colony. The EOT tick
 * (turn_produce_one_colony) applies it to stock; colony_preview.c shows it on
 * the Production tab. One body, so the preview cannot drift from the tick
 * (port_bugs.md #1111: the preview used to re-run its own copy of this loop).
 */
void turn_compose_colony_fields(
  const ColonizeColonyPool* pool,
  const ColonizeWorldMap* map,
  const ColonizeCol1Save* col1,
  const ColonizeColony* colony,
  TurnColonyFieldYield* out
) {
  memset(out, 0, sizeof(*out));
  if (!map || !colony) {
    return;
  }
  ColonizeTownCommonsYield tc;
  colony_yield_town_commons(
    map, colony->x, colony->y, colony->colony_flags,
    colony_yield_commons_difficulty(col1, colony->nation_id), &tc
  );
  if (tc.food > 0) {
    out->commons_food = tc.food;
  }
  if (tc.secondary_amount > 0 && tc.secondary_cargo >= 0 &&
      tc.secondary_cargo < COLONIZE_CARGO_COUNT) {
    out->gross[tc.secondary_cargo] += tc.secondary_amount;
  }

  /* Docks (or Drydock/Shipyard) gates Fisherman yield — FUN_15eb_18ec
   * ~11925-11939; coastal placement alone is not enough. One scan shared
   * with colony_screen.c / game_loop.c. */
  const bool has_docks = colony_yield_colony_has_docks(pool, colony);
  /* DOS net SoL/Tory mod (sons_of_liberty.md). Field-specific variant:
   * zeroed outright for AI colonies, unlike manufacturing/bells/crosses/
   * hammers — see colony_prod_sol_bonus_field. Folded into
   * colony_yield_for_worker directly (2026-08-15): DOS applies a *positive*
   * mod before expert doubling (so it gets swept up by an expert's
   * ×2/road-river-unit-doubling, not added flat after — player-confirmed,
   * see colony_yield.c's colony_yield_pipeline comment); a negative mod
   * (Tory penalty) still lands at the very end. */
  const int sol_b_field = colony_prod_sol_bonus_field(col1, colony);
  /* Henry Hudson (@FF 8) doubles Fur Trapper output INSIDE the pipeline,
   * at DOS's own spot (FUN_15eb_18ec 11970-11973) — see colony_yield.c
   * (smell audit #60). */
  const bool has_hudson =
    col1 && founding_fathers_nation_has(col1, colony->nation_id, FF_HENRY_HUDSON);
  ColonizeWorkedTileIter wit;
  ColonizeWorkedTile w;
  colony_yield_worked_tiles_begin(&wit, colony);
  while (colony_yield_worked_tiles_next(&wit, &w)) {
    const ColonizeColonist* c = w.colonist;
    const int yld = colony_yield_for_worker(
      map,
      colony->x + w.dx,
      colony->y + w.dy,
      c->field_job,
      c->profession,
      has_docks,
      sol_b_field,
      has_hudson
    );
    const int cargo = colony_yield_job_cargo(c->field_job);
    /*
     * Col1 +0x97 depletion units — FUN_15eb_18ec raw 11913-11923 (DS
     * 0xa896): Minerals(6)+Ore Miner -> +1, Minerals(6)+Silver Miner -> +2,
     * Silver Deposit(12)+Silver Miner -> +1. DOS tallies this from
     * (resource, job) alone as it walks the 5x5 field loop, BEFORE the
     * silver collapse / improvement stack / negative-SoL tail that can
     * drive `yld` to <= 0 for this same plot — a worked deposit still
     * depletes even on a yield-0 turn (port_bugs.md #894). Hoisted above the
     * `yld <= 0` gate below; nothing else in this block may move.
     */
    if (cargo >= 0 && cargo < COLONIZE_CARGO_COUNT) {
      const int res = map_resource_type_for_yield(map, colony->x + w.dx, colony->y + w.dy);
      if (res == 6 && cargo == COLONIZE_CARGO_ORE) {
        out->depletion_units += 1;
      } else if (res == 6 && cargo == COLONIZE_CARGO_SILVER) {
        out->depletion_units += 2;
      } else if (res == 12 && cargo == COLONIZE_CARGO_SILVER) {
        out->depletion_units += 1;
      }
    }
    if (yld <= 0 || cargo < 0 || cargo >= COLONIZE_CARGO_COUNT) {
      continue;
    }
    out->gross[cargo] += yld;
    if (c->field_job == COLONIZE_JOB_FISHERMAN) {
      out->fish += yld;
    }
  }
}

/* Entry snapshot: +0x90 mask, status strip, stock, population. */
COLONIZE_INTERNAL TurnProduceStatus turn_produce_begin(TurnProduceCtx* pc) {
  ColonizeColony* const colony = pc->colony;
  /* FUN_364b_0688: clear cargo_produced_mask (+0x90) at production start. */
  pc->mask_before_a = colony->cargo_produced_mask;
  colony->cargo_produced_mask = 0;
  for (int c = 0; c < COLONIZE_CARGO_COUNT; ++c) {
    pc->stock_before[c] = colony->stock[c];
  }
  /* Phase I birth food (200) and Phase B Custom House sales, kept apart from
   * the delta so the produced-mask below can see the Phase B net exactly. */
  pc->birth_food_debit = 0;
  pc->ai_food_subsidy = 0;
  memset(pc->ch_sold, 0, sizeof(pc->ch_sold));
  pc->pop = colonies_headcount(colony);
  if (pc->pop <= 0) {
    return TURN_PRODUCE_RETURN;
  }
  return TURN_PRODUCE_CONTINUE;
}

/* Phase A: compose fields, craft, hammers, bells/crosses (one snapshot). */
COLONIZE_INTERNAL void turn_produce_compose(TurnProduceCtx* pc) {
  ColonizeColonyPool* const pool = pc->pool;
  ColonizeColony* const colony = pc->colony;
  const ColonizeWorldMap* const map = pc->map;
  ColonizeCol1Save* const col1 = pc->col1;
  ColonizeColonyProdDelta* const delta = pc->delta;
  int* const craft_unmet_cap = pc->craft_unmet_cap;
  int* const craft_unmet_gross = pc->craft_unmet_gross;
  int* const craft_gross = pc->craft_gross;
  int* const craft_net = pc->craft_net;
  /* Town commons (center tile) + area-view field workers: the shared Phase A
   * field composition (turn_compose_colony_fields, also the Production tab's
   * preview). DOS 0xa896: ore/silver deposit "depletion units" tallied in
   * FUN_15eb_18ec, rolled down in the FUN_364b_0688 epilogue (see bottom of
   * this function). */
  TurnColonyFieldYield fy;
  turn_compose_colony_fields(pool, map, col1, colony, &fy);
  pc->depl_n = fy.depletion_units;
  pc->field_food = fy.commons_food + fy.gross[COLONIZE_CARGO_FOOD];
  if (fy.commons_food > 0) {
    colony->stock[COLONIZE_CARGO_FOOD] =
      clamp_int(colony->stock[COLONIZE_CARGO_FOOD] + fy.commons_food, 0, 65535);
    delta->goods[COLONIZE_CARGO_FOOD] += fy.commons_food;
  }
  for (int cargo = 0; cargo < COLONIZE_CARGO_COUNT; ++cargo) {
    if (fy.gross[cargo] > 0) {
      colony->stock[cargo] = clamp_int(colony->stock[cargo] + fy.gross[cargo], 0, 65535);
      delta->goods[cargo] += fy.gross[cargo];
    }
  }

  /*
   * ---- Phase A composition boundary (smell audit #62 / #63) ----
   *
   * DOS composes EVERY cargo — field yields, settlement manufacturing,
   * hammers, bells, crosses — exactly once, in FUN_364b_0688's prologue
   * (`FUN_281f_0c22` → `15eb_3956` → `15eb_1f72`, viceroy_unpacked.c 57228
   * and 12581-12610: clear the 20-word gross scratch at −0x7238, then the
   * 5x5 `FUN_15eb_18ec` field loop and the per-colonist `FUN_15eb_1d4c`
   * manufacturing loop both accumulate INTO it). Every later phase only
   * *reads* that scratch back through `FUN_281f_0b50`: Phase B applies
   * cargos 0..15 (57238), Phase L banks hammers `0b50(0x10)` (57731), Phase
   * A itself feeds bells `0b50(0x12)` to the nation (57230).
   *
   * So the SoL number (`FUN_15eb_0274` + the +0x1c latch bits), the
   * colonist professions and the population that compose the yields are all
   * read BEFORE Phase C/D update the SoL accumulators and latch bits
   * (57349-57485), before F/G/H education rewrites professions
   * (57502-57614), and before I/J birth and starve-kill change the roster
   * (57615-57695).
   *
   * The port used to call `colony_craft_one_colony` and
   * `colony_prod_colony_hammers` down at the Phase L position with a
   * freshly-read `colony_prod_sol_bonus()` and the already-mutated colonist
   * array: one tick composed field yields from one snapshot and craft/
   * hammers from another (a graduate produced at his new rate the same tick
   * he graduated; a starved Blacksmith's tools vanished retroactively), and
   * the Production preview — which reads everything pre-update — could not
   * structurally match the tick on a latch-crossing turn. Composing here,
   * at the DOS phase point, restores the "one number, two consumers"
   * invariant colony_production.c:419-433 already asserts for bells.
   *
   * Application stays where it was: craft output lands in Phase B (same
   * place DOS applies it), the composed hammer count is banked at Phase L
   * below.
   */
  const int sol_b_phase_a = colony_prod_sol_bonus(col1, colony);
  /*
   * DOS-LITERAL FUN_364b_0688 Phase B raw 57241-57243: the per-cargo net is
   * `FUN_281f_0b50(cargo)` (gross - demand - unmet[input]) only for the
   * human seat; `(3 < uVar7) || byte[uVar7*0x34+0x543f] != 0` — the same
   * control gate the AI food subsidy below reads, polarity 0 = human —
   * swaps in `gross - demand`, dropping the unmet term, so an AI craft
   * building never loses output to a short warehouse (port_bugs.md #898).
   * MOD_AI_IMPROVEMENTS #1915 (not DOS): an improved AI needs its inputs.
   */
  const bool colony_ai_controlled =
    colony_prod_craft_ignores_inputs(col1, pc->human_nation, colony);
  pc->colony_ai_controlled = colony_ai_controlled;
  /*
   * Phase K (port_bugs.md #899/#911) probes two DOS scratch words per craft pair,
   * not the raw good's stock (FUN_364b_0688 raw 57696-57728):
   *
   *   unmet[input]        DS:0x8e5a + 2*cargo — "the staffed worker wanted
   *                       input the warehouse did not have"
   *                       (FUN_15eb_0bd4 `U = D - (stock + gross_in)`). In
   *                       colony_craft.c's pass that is exactly
   *                       `actual_out < total_out` for the recipe, so read
   *                       it off a non-mutating preview over the SAME
   *                       pre-craft stock: capacity_out[o] is total_out and
   *                       gross_out[o] is actual_out. (The preview's
   *                       shortfall[] array cannot be used: it sums the
   *                       output- and input-side shortfalls of DIFFERENT
   *                       recipes into one slot for tools.) ai_controlled
   *                       is deliberately false here — DOS's ledger writes
   *                       the unmet word for every colony; only Phase B's
   *                       net drops the term (port_bugs.md #898).
   *   FUN_281f_0b50(out)  this tick's NET stock change for the finished
   *                       good (gross - demand - unmet[input]) — taken here
   *                       as the stock delta across the craft pass itself,
   *                       which is exactly that for every craft cargo and,
   *                       unlike craft_gross, nets the gunsmith's tools
   *                       consumption out of tools (the @ORE arm compares
   *                       net muskets against net tools).
   */
  {
    ColonizeColony craft_scratch = *colony;
    colony_craft_preview(
      pool, &craft_scratch, NULL, NULL, sol_b_phase_a, craft_unmet_gross,
      craft_unmet_cap, false
    );
  }
  int craft_stock_pre[COLONIZE_CARGO_COUNT];
  for (int c = 0; c < COLONIZE_CARGO_COUNT; ++c) {
    craft_stock_pre[c] = colony->stock[c];
  }
  colony_craft_one_colony_ex(
    pool, colony, delta, sol_b_phase_a, colony_ai_controlled, craft_gross
  );
  for (int c = 0; c < COLONIZE_CARGO_COUNT; ++c) {
    craft_net[c] = colony->stock[c] - craft_stock_pre[c];
  }
  /* Composed here (Phase A), banked at Phase L — DOS `0b50(0x10)`. Every
   * tick: the old "Autumn freeze" gate (port_bugs.md #466) rested on a real-DOS
   * Spring→Autumn pair in which no colony staffed a carpenter at all. */
  const int hammers_phase_a = colony_prod_colony_hammers(pool, colony, sol_b_phase_a, NULL);
  pc->hammers_phase_a = hammers_phase_a;
  /* Bells + crosses composed here too (DOS `0b50(0x12)` / Phase M), stamped
   * for turn_run_nation_ticks — which for AI nations runs after this tick
   * and would otherwise re-tally them off the already-updated SoL latch and
   * the already-educated/starved roster. See ColonizeColony's
   * prod_compose_stamp comment. */
  if (col1 && colony->prod_compose_stamp == (uint32_t)col1->head.turn + 1u) {
    /* Already composed this turn by the pre-election bell step
     * (turn_ai_colony_bell_step). */
  } else if (col1) {
    turn_compose_colony_bells_crosses(
      pool, colony, col1, sol_b_phase_a, &colony->prod_bells_phase_a,
      &colony->prod_crosses_phase_a
    );
    colony->prod_compose_stamp = (uint32_t)col1->head.turn + 1u;
  } else {
    colony->prod_compose_stamp = 0;
  }
}

/* Phase B: AI food subsidy, colonists eat. */
COLONIZE_INTERNAL void turn_produce_food(TurnProduceCtx* pc) {
  ColonizeColony* const colony = pc->colony;
  ColonizeCol1Save* const col1 = pc->col1;
  ColonizeTurnResult* const out = pc->out;
  ColonizeColonyProdDelta* const delta = pc->delta;
  const int pop = pc->pop;
  /*
   * FUN_364b_0688 Phase B: AI Euro food += difficulty>>1 (DS 0x53a6).
   * Cite: colony_eot_production.md; difficulty.md.
   */
  /* MOD_AI_IMPROVEMENTS 4.6 F1 (not DOS): no subsidy; food comes from seating. */
  if (col1 && colony->nation_id >= 0 &&
      colony->nation_id < (int)COLONIZE_COL1_NATION_COUNT &&
      col1->player[colony->nation_id].control != 0 &&
      !ai_euro_improved_nation(col1, pc->human_nation, colony->nation_id)) {
    int diff = (int)col1->head.difficulty;
    if (diff < 0) {
      diff = 0;
    }
    if (diff > 4) {
      diff = 4;
    }
    const int ai_food = diff >> 1;
    if (ai_food > 0) {
      colony->stock[COLONIZE_CARGO_FOOD] =
        clamp_int(colony->stock[COLONIZE_CARGO_FOOD] + ai_food, 0, 65535);
      pc->field_food += ai_food;
      pc->ai_food_subsidy = ai_food;
      if (delta) {
        delta->goods[COLONIZE_CARGO_FOOD] += ai_food;
      }
    }
  }

  const int consumed = pop * TURN_FOOD_PER_COLONIST;
  pc->consumed = consumed;
  colony->stock[COLONIZE_CARGO_FOOD] =
    clamp_int(colony->stock[COLONIZE_CARGO_FOOD] - consumed, 0, 65535);
  if (delta) {
    delta->goods[COLONIZE_CARGO_FOOD] -= consumed;
  }
  if (pc->field_food < consumed && out) {
    out->food_shortages++;
  }
}

/* Phases C / D: rebel accumulators, SoL latch, SoL / gov chrome. */
COLONIZE_INTERNAL void turn_produce_sol(TurnProduceCtx* pc) {
  ColonizeColonyPool* const pool = pc->pool;
  ColonizeColony* const colony = pc->colony;
  ColonizeCol1Save* const col1 = pc->col1;
  EuropeScreen* const europe = pc->europe;
  const int human_nation = pc->human_nation;
  AiPopupState* const ai_popups = pc->ai_popups;
  const ColonizeMsgCatalog* const messages = pc->messages;
  int* const stock_before = pc->stock_before;
  /*
   * ---- Phases C / D — rebel accumulators + SoL latch ----
   *
   * DOS order is C (57349-57414) → D (57415-57485) → E → F/G/H education
   * (57502-57614) → I birth (57615) → J starve-kill (57623-57695); see
   * turn/colony_eot_production.md's phase table. The port used to run I and
   * J here, ahead of C/D, so `rebel_divisor += pop*2`, the accumulator's
   * bells and `colony_prod_sol_bonus`'s Tory head count all read a roster
   * DOS never shows them — one that had already gained a newborn or lost a
   * starved colonist. Phase C reads the population byte `+0x1f` directly
   * (viceroy_unpacked.c:57377), i.e. the pre-birth, pre-starve count, and
   * Phase J's abandon jumps straight to the epilogue (`goto LAB_364b_1ae2`,
   * :57692) with C/D and F/G/H already done. The I/J block now sits below
   * education, at its DOS position.
   */
  /* FUN_43f7_1528 rebind (see g_turn_1528_last_walked_colony): everything 0688 does
   * after the 0a22 call (raw 57231) works on *(DS:0x8542), so C/D and the
   * application below land in that record, fed by this colony's Phase A
   * composition (bells local_ba, the per-cargo net, the 0x8e5a shortfall,
   * hammers, depletion units). The composition inputs read past this point
   * (horses, lumber clip) stay on `colony` until the Phase B switch below. */
  ColonizeColony* const app =
    (g_turn_1528_last_walked_colony && g_turn_1528_last_walked_colony != colony && col1) ? g_turn_1528_last_walked_colony : colony;
  pc->app = app;
  pc->colony_nation_id = colony->nation_id; /* uVar7, raw 57225 */
  pc->food_stock_before = stock_before[COLONIZE_CARGO_FOOD];
  {
    /* Phase C feeds this colony's composed bells (local_ba) to app. */
    const uint32_t app_stamp = app->prod_compose_stamp;
    const int app_bells = app->prod_bells_phase_a;
    app->prod_compose_stamp = colony->prod_compose_stamp;
    app->prod_bells_phase_a = colony->prod_bells_phase_a;
    const int sol_before = colony_prod_sol_percent(col1, app);
    const uint8_t flags_before = app->colony_flags;
    colony_prod_tick_rebel_accumulators(pool, app, col1, human_nation);
    if (app != colony) {
      app->prod_compose_stamp = app_stamp;
      app->prod_bells_phase_a = app_bells;
    }
    const int sol_after = colony_prod_sol_percent(col1, app);
    colony_prod_refresh_sol_flags(app, col1);
    (void)turn_emit_sol_phase_d_chrome(
      app,
      col1,
      europe,
      human_nation,
      sol_before,
      flags_before,
      sol_after,
      ai_popups,
      messages
    );
    (void)turn_emit_inefficient_gov_chrome(
      app, col1, europe, human_nation, sol_after, ai_popups, messages
    );
  }
}

/* Phase B horse breeding (FUN_15eb_1f72 tail). */
COLONIZE_INTERNAL void turn_produce_horses(TurnProduceCtx* pc) {
  ColonizeColonyPool* const pool = pc->pool;
  ColonizeColony* const colony = pc->colony;
  ColonizeColonyProdDelta* const delta = pc->delta;
  const bool colony_ai_controlled = pc->colony_ai_controlled;
  const int pop = pc->pop;
  const int field_food = pc->field_food;
  const int ai_food_subsidy = pc->ai_food_subsidy;
  /*
   * Horse breeding — FUN_15eb_1f72 tail, DOS-confirmed 2026-08-26 against
   * real DOS ground truth (golden_colony_prod01/02, 13/13 Dutch colonies
   * exact) — see colony_prod_horse_breed's header comment in
   * colony_production.h for the full derivation. Replaces the old
   * "manual/fandom" approximation (flat food-surplus/2 capped at 6-or-8)
   * with the DOS-confirmed herd-size-based potential (ceil(horses/divisor)*2,
   * divisor 25 with a Stable else 50), capped by this turn's food surplus
   * and warehouse headroom.
   */
  {
    const bool horse_has_stable = colonies_has_building_row(pool, colony, COLONY_BUILDING_STABLE);
    const int horse_warehouse_cap =
      colonies_warehouse_capacity(pool, colony, COLONIZE_CARGO_HORSES);
    /* FUN_15eb_1f72 reads the Phase A gross DS:0x8dc8; the AI food subsidy
     * is Phase B's (DOSBox independence-seed-100: Plymouth 8dc8 = 46 while
     * its food grows by 47 - 24 - 11). */
    const ColonyProdHorseBreed breed = colony_prod_horse_breed(
      colony->stock[COLONIZE_CARGO_HORSES],
      pop,
      field_food - ai_food_subsidy,
      horse_warehouse_cap,
      horse_has_stable
    );
    /* FUN_15eb_1f72 adds the UNCAPPED potential (local_e) to the horse gross
     * DS:0x8dd8 and only the capped local_22 to food consumption. An AI
     * colony applies gross - consumption (364b_0688 raw 57247), so it gains
     * the whole potential and the warehouse overflow is dump-sold later
     * (DOSBox 1508: Spain's capped herd still +8, horse tonnage +8); the
     * human path (FUN_281f_0b50) applies the capped figure. */
    /* MOD_AI_IMPROVEMENTS 4.1 F3 (not DOS): the AI breeds the capped figure too. */
    const int horses_gain = colony_ai_controlled ? breed.bred + breed.shortfall : breed.bred;
    if (horses_gain > 0) {
      colony->stock[COLONIZE_CARGO_FOOD] =
        clamp_int(colony->stock[COLONIZE_CARGO_FOOD] - breed.bred, 0, 65535);
      colony->stock[COLONIZE_CARGO_HORSES] =
        clamp_int(colony->stock[COLONIZE_CARGO_HORSES] + horses_gain, 0, 65535);
      if (delta) {
        delta->goods[COLONIZE_CARGO_FOOD] -= breed.bred;
        delta->goods[COLONIZE_CARGO_HORSES] += horses_gain;
      }
    }
  }
}

COLONIZE_INTERNAL void turn_produce_lumber(TurnProduceCtx* pc) {
  ColonizeColony* const colony = pc->colony;
  ColonizeColonyProdDelta* const delta = pc->delta;
  const int hammers_phase_a = pc->hammers_phase_a;
  /*
   * DOS-LITERAL FUN_364b_0688 Phase B lumber debit (raw 57238-57253; the
   * demand word comes from `FUN_15eb_0b96(5, DS:0x8de8)`, raw 12684): the
   * Carpenter's lumber is spent inside the Phase B cargo loop, i.e. BEFORE
   * the Custom House arm of that same loop reads the lumber stock, while
   * the hammer bank itself is only added at Phase L (raw 57730). Clipping
   * and debiting here, and banking below, keeps both orders DOS-exact
   * (port_bugs.md #1023).
   */
  const int lumber_before_hammers = colony->stock[COLONIZE_CARGO_LUMBER];
  pc->lumber_before_hammers = lumber_before_hammers;
  int hammers_paid = hammers_phase_a > 0 ? hammers_phase_a : 0;
  if (hammers_paid > lumber_before_hammers) {
    hammers_paid = lumber_before_hammers;
  }
  /* TB-57 fix: the bank stops at COLONIZE_HAMMER_BANK_MAX (no project, or an
   * owned building still selected); carpenters past it spend no lumber. Every
   * project costs <= the cap, so this never delays a completion. */
  if (!dos_buggy_behavior() && hammers_paid > COLONIZE_HAMMER_BANK_MAX - colony->hammers) {
    hammers_paid = colony->hammers < COLONIZE_HAMMER_BANK_MAX
                     ? COLONIZE_HAMMER_BANK_MAX - colony->hammers
                     : 0;
  }
  if (hammers_paid > 0) {
    colony->stock[COLONIZE_CARGO_LUMBER] -= hammers_paid;
    if (delta) {
      delta->goods[COLONIZE_CARGO_LUMBER] -= hammers_paid;
    }
  }
  pc->hammers_paid = hammers_paid;
}

/* Tools the queued project needs (0: none, or a building already owned). */
static int turn_project_tools_cost(const ColonizeColonyPool* pool, const ColonizeColony* colony) {
  const int bip = colony->building_in_production;
  int tools_cost = 0;
  if (bip < 0) {
    return 0;
  }
  if (!colonies_unit_build_info(bip, NULL, NULL, &tools_cost)) {
    const ColonizeBuildingType* bt = colonies_building_type(pool, bip);
    if (!bt || (bip < COLONIZE_BUILDING_TYPES_MAX && colony->has_building[bip])) {
      return 0;
    }
    tools_cost = bt->tools_cost;
  }
  tools_cost = colonies_cost_for(NULL, colony->nation_id, tools_cost); /* #1970 */
  return tools_cost > 0 ? tools_cost : 0;
}

/* Phase B application switch to the 1528 record + Custom House sales. */
COLONIZE_INTERNAL void turn_produce_custom_house(TurnProduceCtx* pc) {
  ColonizeColonyPool* const pool = pc->pool;
  ColonizeColony* colony = pc->colony;
  ColonizeCol1Save* const col1 = pc->col1;
  EuropeScreen* const europe = pc->europe;
  const int human_nation = pc->human_nation;
  ColonizeColonyProdDelta* const delta = pc->delta;
  AiPopupState* const ai_popups = pc->ai_popups;
  ColonizeColony* const app = pc->app;
  const uint16_t mask_before_a = pc->mask_before_a;
  int* const stock_before = pc->stock_before;
  int* const ch_sold = pc->ch_sold;
  int* const craft_gross = pc->craft_gross;
  /*
   * Custom House auto-sell — DOS runs it INSIDE the Phase B cargo loop
   * (raw 57257-57330), so it sits here, after every composed cargo has been
   * applied (fields, craft, the lumber debit above, food eaten, horses bred)
   * and BEFORE Phase I's birth test (raw 57615) and Phase L's construction
   * tools spend (raw 57748-57774). It used to run at the very end of the
   * tick, which let a colony with Food checked in the checklist bank past
   * 200 and birth a colonist DOS would never have given it (the house sells
   * food down to 50 first), and let a Tools-checked colony spend tools DOS
   * had already shipped (port_bugs.md #1023). Needs europe bids; col1 optional
   * (WoI tax skip + nation gold).
   */
  if (app != colony) {
    /* Phase B (raw 57238-57253) adds the composed net to app's stock, clamped
     * at 0; this colony's record gets nothing (its stock and +0x90 stay as
     * they entered). aiStack_ae / local_6c snapshot app's entry stock. */
    for (int c = 0; c < COLONIZE_CARGO_COUNT; ++c) {
      colony->stock[c] = stock_before[c];
      stock_before[c] = app->stock[c];
      app->stock[c] = clamp_int(app->stock[c] + delta->goods[c], 0, 65535);
    }
    colony->cargo_produced_mask = mask_before_a;
    colony = app;
    pc->colony = colony;
  }
  if (europe) {
    /* FUN_364b_0636 raw 57131-57141: an AI Custom House keeps its Ore while
     * the colony has an Armory or this tick made tools / muskets (the gross
     * ledger DS:0x8de4 / 0x8de6). DOSBox independence 6->7: crown Bahia
     * keeps 100 Ore. */
    const bool ch_ore_denied =
      colonies_has_building_row(pool, colony, COLONY_BUILDING_ARMORY) ||
      craft_gross[COLONIZE_CARGO_TOOLS] != 0 || craft_gross[COLONIZE_CARGO_MUSKETS] != 0;
    EuropeCustomHouseSale ch_sales[COLONIZE_CARGO_COUNT];
    int ch_sale_count = 0;
    const ColonizeWorld cw = world_make(NULL, pool, NULL, col1, col1 != NULL, NULL, europe);
    /* dos_bugs.md DB-75: this Phase B sale runs before Phase L spends the
     * project's tools (raw 57748), so DOS's Tools-checked house ships the
     * tools the queued project waits for. The port hides them from the house. */
    int ch_tools_held = turn_project_tools_cost(pool, colony);
    if (ch_tools_held > colony->stock[COLONIZE_CARGO_TOOLS]) {
      ch_tools_held = colony->stock[COLONIZE_CARGO_TOOLS];
    }
    colony->stock[COLONIZE_CARGO_TOOLS] -= ch_tools_held;
    (void)europe_custom_house_autosell_ex_w(&cw, colony, human_nation, ch_sales, COLONIZE_CARGO_COUNT, &ch_sale_count, ch_ore_denied);
    colony->stock[COLONIZE_CARGO_TOOLS] += ch_tools_held;
    for (int si = 0; si < ch_sale_count; ++si) {
      if (ch_sales[si].cargo >= 0 && ch_sales[si].cargo < COLONIZE_CARGO_COUNT) {
        ch_sold[ch_sales[si].cargo] += ch_sales[si].amount;
      }
    }
    /*
     * FUN_364b_0688 assembles ONE line PER CARGO into DS:0x2d54 and arms it
     * with FUN_1009_0092 — that is the map's top-strip STATUS LINE, not a
     * dialog (port_bugs.md #369). Each line replaces the strip's normal content for
     * its dwell and the next one follows; nothing has to be clicked away.
     *
     * Wording is DOS's own: colony name, LABELS @MISC 47 "sells", amount,
     * cargo name, @MISC 48 "for", gross, DS:0xd88 ".", then (peacetime only)
     * tax rate, @CMESSAGE 0x11 "% Tax:", tax paid, @CMESSAGE 0x12 ". Net:",
     * net. The 0088 calls between fields just trim the trailing space every
     * append leaves, so the punctuation closes up.
     * raw 57303-57326: the line is built for every sale of a human colony,
     * proceeds untested, so a 0-gold sale still shows "... for 0." (#1777).
     */
    if (colony->nation_id == human_nation && ai_popups) {
      for (int si = 0; si < ch_sale_count; ++si) {
        const EuropeCustomHouseSale* sale = &ch_sales[si];
        const char* cargo_name =
          (sale->cargo >= 0 && sale->cargo < europe->cargo_count)
            ? europe->cargo[sale->cargo].name
            : reports_cargo_display_name(sale->cargo); /* NAMES @CARGO row; miss "" (#1100) */
        char line[AI_POPUP_BAR_MSG_LEN];
        int n = snprintf(
          line,
          sizeof(line),
          "%s %s %d %s %s %d.",
          colony->name[0] ? colony->name : "",
          turn_label("MISC", 47, ""),
          sale->amount,
          cargo_name,
          turn_label("MISC", 48, ""),
          sale->gross
        );
        /* raw 57311: the tax tail is gated on peacetime ((DS:0x5382 & 1) == 0),
         * not on the rate, so a 0% house still prints "0% Tax: 0. Net:". */
        if (n > 0 && n < (int)sizeof(line) && !(col1 && col1->head.game_options.woi)) {
          snprintf(
            line + n,
            sizeof(line) - (size_t)n,
            " %d%s %d%s %d",
            sale->tax_percent,
            turn_label("CMESSAGE", 0x11, ""),
            sale->tax_paid,
            turn_label("CMESSAGE", 0x12, ""),
            sale->net
          );
        }
        ai_popup_enqueue_bar_sale(ai_popups, line);
      }
    }
  }
  /* DOS-LITERAL FUN_364b_0688 raw 57337-57340: at the Phase B point, after the
   * Custom House sale (local_86 -= sold, raw 57275), aiStack_e4[c] =
   * FUN_281f_035c -> FUN_124c_000c(stock - cap, 0, local_86) = clamp to [0, net];
   * raw 57489-57498 then re-clamps it to [0, stock - cap] (stock and cap do
   * not move in between). Spoilage reads this, not a later stock delta. */
  for (int c = 1; c < COLONIZE_CARGO_COUNT; ++c) {
    const int over = colony->stock[c] - colonies_warehouse_capacity(pool, colony, c);
    const int net = delta->goods[c] - ch_sold[c];
    int e4 = over > 0 ? over : 0;
    if (net < e4) {
      e4 = net;
    }
    if (over < e4) {
      e4 = over;
    }
    pc->spoil_e4[c] = e4 < 0 ? 0 : e4;
  }
}

/* Phases F / G: school graduation (run only with a pool). */
COLONIZE_INTERNAL void turn_produce_education(TurnProduceCtx* pc) {
  ColonizeColonyPool* const pool = pc->pool;
  ColonizeColony* const colony = pc->colony;
  ColonizeCol1Save* const col1 = pc->col1;
  EuropeScreen* const europe = pc->europe;
  const int human_nation = pc->human_nation;
  AiPopupState* const ai_popups = pc->ai_popups;
  const ColonizeMsgCatalog* const messages = pc->messages;
  ColonizeDosRng* const rng = pc->rng;
  /*
   * FUN_364b_0688 phases F–G: Schoolhouse/College/University education.
   * Cite: viceroy_unpacked.c ~57502-57589; GAME.TXT @TRAINFAIL /
   * @TRAINCRIMINAL / @TRAININDENTURED / @TRAINPROFESSION;
   * docs/building_production.md, colony_eot_production.md.
   *
   * port_bugs.md #380 ("has education even been implemented?" — it had not). Every
   * axis of the previous port was wrong, and nothing could ever graduate:
   *   - A TEACHER is a colonist whose WORK SLOT is the school (DOS occupation
   *     0x12, i.e. the @JOB 18 "Teacher" slot, `local_c2 == 0x12`) and whose
   *     SPECIALTY has an @JOB school level of 1..3. The port instead required
   *     `profession == COLONIZE_PROF_TEACHER` (18), which nothing in the game
   *     ever sets, so the teacher list was always empty.
   *   - Required turns come from the TEACHER'S profession level (1 -> 4,
   *     2 -> 6, 3 -> 8), not from the colony's best school building; the
   *     building tier is enforced when the teacher is assigned
   *     (@NEEDCOLLEGE / @NEEDUNIVERSITY, colonies_assign_workplace).
   *   - STUDENTS are colonists working anywhere in the colony, not only ones
   *     placed inside the school — @TRAINFAIL says so in as many words. DOS's
   *     list is profession 0x13 / 0x1c (free colonist), 0x19 (indentured),
   *     0x1a (criminal); Indian Converts (0x1b) are NOT students.
   *   - The graduate takes the TEACHER'S OWN profession — 0cae's third,
   *     register-passed argument, which Ghidra drops, is `aiStack_7e[t]`, the
   *     stored teacher specialty. The port handed out Farmer/Carpenter off
   *     `teacher->field_job`, which is always -1 for a colonist working in a
   *     building, so even a live teacher could not have taught Veteran
   *     Soldiers.
   *   - The student is picked at RANDOM (FUN_281f_04d4(0, n-1)), and at most
   *     3 teachers graduate per colony per tick (`local_6e < 3`).
   * The 0x1a -> 0x19 and 0x19 -> 0x1c ladders take priority over the specialty
   * and consume the teacher's turn, exactly as in DOS.
   *
   * FACULTY CAP (port_bugs.md #580, raw 57510-57535). The tick's cap is the bare
   * literal `local_6e < 3`: it is NOT the colony's owned school tier. The tick
   * selects teachers on `FUN_281f_0c0e(colonist) == 0x12` (the @JOB "teacher"
   * occupation byte) plus the level test alone -- it never calls
   * FUN_1000_8bec / thunk_FUN_1000_9808, so it asks neither which school row
   * the teacher sits in nor which schools the colony owns. The owned-tier cap
   * (University 3 / College 2 / Schoolhouse 1, colonies_school_owned_tier) and
   * the @NEEDCOLLEGE / @NEEDUNIVERSITY level requirement live ONLY in the
   * work-assign validator, overlays.c:60455-60484. Consequence, kept
   * deliberately: a save made in DOS (or edited) that seats more teachers than
   * the owned tier allows, or seats a level-2/3 specialist with only a
   * Schoolhouse, still teaches here -- up to 3 of them per tick. Do not "fix"
   * this by wiring colonies_school_owned_tier into the loop below; the seating
   * path is the only place DOS enforces the tier.
   * The seated-building test below is the port's spelling of occupation 0x12:
   * DOS stores one teacher occupation byte with no row in it, so "seated in
   * any school building" (tier > 0), never "seated in a building of the
   * required tier", is the faithful reading.
   */
  enum { EDU_MAX_TEACHERS = 3 };
  int teach_prof[EDU_MAX_TEACHERS];
  int students[COLONIZE_COLONY_POP_MAX];
  int n_teach = 0;
  int n_stud = 0;
  for (int ci = 0; ci < colony->colonist_count; ++ci) {
    ColonizeColonist* c = &colony->colonists[ci];
    if (!c->active) {
      continue;
    }
    /* DOS 0d1c/0a7e (raw 57505-57538): the +0x60 counter ticks for every
     * colonist; the writer FUN_15eb_0cbc clamps at 15 (raw 10231-10233),
     * so it saturates there instead of running on. MOD_BUILDING_UPKEEP: on an
     * unpaid-upkeep turn a teacher (school seat, level 1..3 specialty, as the
     * teacher test below) does not advance; the counter has no half step. */
    const int prof = c->profession;
    const bool upkeep_paused =
      colonies_upkeep_halved(colony) && c->building_type >= 0 &&
      c->building_type < pool->building_type_count &&
      colonies_school_building_tier(pool, c->building_type) > 0 &&
      colonies_job_school_tier(prof) >= 1 && colonies_job_school_tier(prof) <= 3;
    if (c->turns_in_job < 15 && !upkeep_paused) {
      c->turns_in_job++;
    }
    /* Student whitelist is exactly {0x1a,0x19,0x1c,0x13} (FUN_364b_0688 raw
     * 57510); no `prof < 0` arm in DOS. */
    if (prof == COLONIZE_PROF_FREE_COLONIST || prof == UNITS_JOB_COLONIST ||
        prof == COLONIZE_PROF_INDENTURED || prof == COLONIZE_PROF_CRIMINAL) {
      if (n_stud < (int)(sizeof(students) / sizeof(students[0]))) {
        students[n_stud++] = ci;
      }
      continue; /* level-4 professions never teach; lists are disjoint */
    }
    if (n_teach >= EDU_MAX_TEACHERS || c->building_type < 0 ||
        c->building_type >= pool->building_type_count ||
        colonies_school_building_tier(pool, c->building_type) <= 0) {
      continue;
    }
    const int level = colonies_job_school_tier(prof);
    if (level < 1 || level > 3) {
      continue;
    }
    int need = (level == 1) ? 4 : (level == 2) ? 6 : 8;
    /* MOD_NO_EDUCATION_LIES (not DOS): @REBELUNANIMOUS says colonists "can
     * also be educated more quickly" at 100% SoL, which DOS never does. With
     * the mod the SoL 100 latch (the same bit colony_prod_sol_bonus reads)
     * halves the need: 2 / 3 / 4 turns. */
    if (mods_on(MOD_NO_EDUCATION_LIES) &&
        (colony->colony_flags & COLONIZE_COLONY_FLAG_SOL_100) != 0) {
      need /= 2;
    }
    if ((int)c->turns_in_job < need) {
      continue;
    }
    teach_prof[n_teach++] = prof;
    /* DOS zeroes the counter the moment the teacher qualifies, whether or
     * not a student is available for him this turn. */
    c->turns_in_job = 0;
  }
  for (int t = 0; t < n_teach; ++t) {
    const bool human = europe && colony->nation_id == human_nation;
    const bool tell = human && turn_report_ok_trained(col1);
    const char* cname = colony->name[0] ? colony->name : "";
    char body[AI_POPUP_BODY_LEN];
    PopupMsgTokens tok;
    memset(&tok, 0, sizeof(tok));
    tok.string0 = cname;
    if (n_stud == 0) {
      /* DOS 0xde7 @TRAINFAIL, then out of the graduation loop entirely. No
       * 0x5384 report-option test on this call (ndisasm 0x2DFE9-0x2E00C,
       * port_bugs.md #1400), unlike the three graduation popups below. */
      if (human) {
        popup_msg_fill_status(messages, "TRAINFAIL", &tok, europe->status, sizeof(europe->status));
        if (ai_popups) {
          popup_msg_fill(messages, "TRAINFAIL", &tok, "", body, sizeof(body));
          ai_popup_enqueue_colony_event(ai_popups, colony->id, AI_POPUP_ZOOM_TAB_KEEP, body);
        }
      }
      break;
    }
    /* raw 57546: FUN_281f_0498(2) per graduation, human colony (DS:0xa897)
     * only and ahead of the report-option test (port_bugs.md #1401). */
    if (human) {
      sound_set_bgm_pool(2);
    }
    const int pick = rng ? dos_rng_range(rng, 0, n_stud - 1) : n_stud - 1;
    ColonizeColonist* student = &colony->colonists[students[pick]];
    const int prev_prof = student->profession;
    const char* skill_name = colonies_profession_name(teach_prof[t]);
    const char* chrome_sec;
    if (prev_prof == COLONIZE_PROF_CRIMINAL) {
      /* DOS 0x1a -> 0x19, popup 0xdf1. */
      student->profession = COLONIZE_PROF_INDENTURED;
      chrome_sec = "TRAINCRIMINAL";
    } else if (prev_prof == COLONIZE_PROF_INDENTURED) {
      /* DOS 0x19 -> 0x1c, popup 0xdff. */
      student->profession = COLONIZE_PROF_FREE_COLONIST;
      chrome_sec = "TRAININDENTURED";
    } else {
      /* DOS 0cae(student, aiStack_7e[t]) + 0438(1, jobtable[prof].name),
       * popup 0xe0f. */
      student->profession = teach_prof[t];
      chrome_sec = "TRAINPROFESSION";
      if (pc->n_grad < 3) {
        pc->grad_slot[pc->n_grad] = students[pick];
        pc->grad_prof[pc->n_grad++] = teach_prof[t];
        pc->grad_count = colony->colonist_count;
      }
    }
    /* port_bugs.md #565: DOS's graduation loop (raw 57540-57588) calls 0cae /
     * the ladder writers on the student and never 0a7e — the student keeps
     * his accumulated +0x60 counter, so a fresh graduate whose counter is
     * already >= his own school need can start teaching immediately. */
    for (int k = pick; k < n_stud - 1; ++k) {
      students[k] = students[k + 1];
    }
    n_stud--;
    if (tell) {
      tok.string1 = skill_name;
      popup_msg_fill_status(messages, chrome_sec, &tok, europe->status, sizeof(europe->status));
      if (ai_popups) {
        popup_msg_fill(messages, chrome_sec, &tok, "", body, sizeof(body));
        ai_popup_enqueue_colony_event(ai_popups, colony->id, AI_POPUP_ZOOM_TAB_KEEP, body);
      }
    }
  }
}

/* Phase H: on-the-job field skill discovery. */
COLONIZE_INTERNAL void turn_produce_discover(TurnProduceCtx* pc) {
  ColonizeColony* const colony = pc->colony;
  ColonizeCol1Save* const col1 = pc->col1;
  EuropeScreen* const europe = pc->europe;
  const int human_nation = pc->human_nation;
  AiPopupState* const ai_popups = pc->ai_popups;
  const ColonizeMsgCatalog* const messages = pc->messages;
  ColonizeDosRng* const rng = pc->rng;
  const int colony_nation_id = pc->colony_nation_id;
  /*
   * Phase H — random field skill discover (DOS FUN_364b_0688 ~57590-57614,
   * see colony_eot_production.md Deep H). Raw bytes: skip profession 0x1b
   * (Convert); else roll dos_rng_range(0, N) where N is 99 (base — Free
   * Colonist / unset), 199 (0x19 Indentured Servant), or 299 (0x1a Petty
   * Criminal, the two ifs are sequential, not else-if, so Criminal takes
   * base+200); success on 0 → gain the field profession. Previously this
   * only fired for Free Colonist and used an ad hoc non-DOS PRNG instead
   * of the shared `rng` this function already threads through for the
   * starve-mercy roll a few lines up — fixed to use dos_rng_range(rng, ...)
   * like DOS's own FUN_281f_04d4 call, and to extend the class-scaled odds
   * to Indentured/Criminal (Convert stays excluded — not Free/Indentured/
   * Criminal). The DOS gate is `0 < occupation && occupation < 5` (raw
   * 57595) on `FUN_281f_0c0e` = the colonist's OCCUPATION (work slot),
   * ported as `field_job`: jobs 1..4 (@JOB 1 Sugar, 2 Tobacco, 3 Cotton,
   * 4 Fur Trapper) only, so a colonist farming (job 0) can NEVER become an
   * Expert Farmer on the job. (`FUN_281f_0c54` = specialty, the value the
   * class-scaled odds and the Convert/expert exclusions read; the
   * FUNCTION_CATALOG.md labels for 0c0e/0c54 are swapped.) The remaining
   * gate is the per-nation specialty census — see turn_prof_census.
   */
  for (int ci = 0; ci < colony->colonist_count; ++ci) {
    ColonizeColonist* c = &colony->colonists[ci];
    if (!c->active) {
      continue;
    }
    /* No RNG supplied (e.g. a caller that wants deterministic production
     * with no stochastic side effects) -> skip rather than let
     * dos_rng_range(NULL, 0, N)'s "always returns lo" convention read as
     * a guaranteed hit. */
    if (!rng) {
      continue;
    }
    int discover_denom = 99;
    if (c->profession == COLONIZE_PROF_INDENTURED) {
      discover_denom = 199;
    } else if (c->profession == COLONIZE_PROF_CRIMINAL) {
      discover_denom = 299;
    } else if (c->profession != COLONIZE_PROF_FREE_COLONIST &&
               c->profession != UNITS_JOB_COLONIST /* @JOB 19 free alias */ &&
               c->profession != UNITS_JOB_NONE /* DOS 0x1c, raw 9300-9303 */) {
      /* raw 57594: FUN_281f_0c9a(specialty) == 0 -> FUN_15eb_0002 (raw
       * 9298-9306) is 0 only for {0x1c,0x13,0x19,0x1a,0x1b}; Convert (0x1b)
       * is excluded one line earlier (port_bugs.md #772). */
      continue;
    }
    /* raw 57595: `0 < local_c2 && local_c2 < 5` — Farmer (job 0) never
     * learns on the job, and only the four cash-crop field jobs 1..4 do. */
    if (c->field_job < 1 || c->field_job > COLONIZE_JOB_FUR_TRAPPER) {
      continue;
    }
    /* raw 57596/57605: the specialty-census byte at -0x6bd0 + job must be
     * 0 — the nation may not already own an expert of that job anywhere —
     * and a success bumps it in place. See turn_prof_census. */
    const int census_n =
      (colony_nation_id >= 0 && colony_nation_id < (int)COLONIZE_COL1_NATION_COUNT) ? colony_nation_id : 0;
    if (turn_prof_census[census_n][c->field_job] != 0) {
      continue;
    }
    if (dos_rng_range(rng, 0, discover_denom) == 0) {
      turn_prof_census[census_n][c->field_job]++;
      /* raw 57606-57607: FUN_281f_0cae -> FUN_15eb_0e8c writes only the
       * profession byte; the +0x60 education nibble is untouched (port_bugs.md
       * #771, sibling of #565). DOS raises @TRAINPROFESSION only, no status
       * line, and a catalog miss is the empty string. */
      c->profession = c->field_job;
      if (europe && colony->nation_id == human_nation && turn_report_ok_trained(col1)) {
        if (ai_popups) {
          const char* cname = colony->name;
          const char* skill_name = colony_yield_job_name(c->field_job);
          if (!skill_name) {
            skill_name = "";
          }
          char body[AI_POPUP_BODY_LEN];
          PopupMsgTokens tok;
          memset(&tok, 0, sizeof(tok));
          tok.string0 = cname;
          tok.string1 = skill_name;
          popup_msg_fill(messages, "TRAINPROFESSION", &tok, "", body, sizeof(body));
          ai_popup_enqueue_colony_event(ai_popups, colony->id, AI_POPUP_ZOOM_TAB_KEEP, body);
        }
      }
    }
  }
}

/* Phase I: starvation latch + birth. */
COLONIZE_INTERNAL void turn_produce_birth(TurnProduceCtx* pc) {
  ColonizeColonyPool* const pool = pc->pool;
  ColonizeColony* const colony = pc->colony;
  ColonizeCol1Save* const col1 = pc->col1;
  EuropeScreen* const europe = pc->europe;
  const int human_nation = pc->human_nation;
  ColonizeColonyProdDelta* const delta = pc->delta;
  AiPopupState* const ai_popups = pc->ai_popups;
  const ColonizeMsgCatalog* const messages = pc->messages;
  const int pop = pc->pop;
  const int colony_nation_id = pc->colony_nation_id;
  const int food_stock_before = pc->food_stock_before;
  const int field_food = pc->field_food;
  /*
   * ---- Phases I / J — birth and starve-kill ----
   *
   * Position is load-bearing: DOS runs these last of the roster-changing
   * phases, after C/D and after F/G/H education (see the Phase C/D comment
   * above for the citations), so everything upstream sees the population
   * this colony started the turn with. Birth compares the food stock as it
   * stands after Phase B has applied every composed cargo — horses
   * included, which is why the horse-breeding food cost above is spent
   * before the 200-food test here rather than after it.
   *
   * FUN_364b_0688: starvation latch (+0x1c bit3) from food vs pop need.
   * Phase J kills when still short after this turn *and* food was already 0
   * at turn start (local_6c==0 / local_12e); pop==kills → @VANISH + abandon.
   * Easy-difficulty no-kill mercy ported below. Cite: ~57623–57694.
   */
  const int need = pop * TURN_FOOD_PER_COLONIST;
  /*
   * port_bugs.md (port_orange_starves.SAV): DOS's starve trigger is DS:0x8e5a =
   * max(0, consumption − stock-at-start − production) — the colony must
   * actually have gone NEGATIVE this turn. The old `stock_after < need`
   * latch killed a colony producing exactly what it eats at 0 stores
   * (commons 2 food vs pop 1 eating 2 — net zero, DOS-fine forever).
   */
  colony->food_shortfall_latch =
    (need - food_stock_before - (field_food - pc->ai_food_subsidy) > 0) ? 1u : 0u;

  /*
   * FUN_364b_0688 phase I — birth: food ≥ 200 → Free Colonist in colony;
   * subtract 200 food (docs/building_production.md; decomp ~57615–57622).
   */
  /* TB-47: under !dos_buggy_behavior() a birth refused at the unit cap
   * keeps its 200 food (no debit, no @NEWCOLONIST). DOS raw 57615-57622 has
   * no colony-size gate (the newborn is a map unit); the colonists[] bound
   * only guards the port-only join-the-colony fallback below. */
  const int birth_ct =
    turn_birth_units ? units_kind_type_index(turn_birth_units, UNITS_KIND_COLONIST) : -1;
  if (colony->stock[COLONIZE_CARGO_FOOD] >= 200 &&
      (birth_ct >= 0 ? (dos_buggy_behavior() || units_spawn_room(turn_birth_units, colony_nation_id))
                     : colony->colonist_count < COLONIZE_COLONY_POP_MAX)) {
    colony->stock[COLONIZE_CARGO_FOOD] =
      clamp_int(colony->stock[COLONIZE_CARGO_FOOD] - 200, 0, 65535);
    if (delta) {
      delta->goods[COLONIZE_CARGO_FOOD] -= 200;
    }
    pc->birth_food_debit = 200;
    bool born_on_tile = false;
    if (turn_birth_units) {
      /* port_bugs.md: the newborn stands on the colony tile awaiting orders.
       * DOS raw 57617-57619: food is debited before FUN_281f_095c, so a
       * birth refused at the unit limit loses the 200 food and the colonist
       * (no fallback into the colony); @NEWCOLONIST still follows.
       * DOS bug, reproduced in DOS mode only (docs/tolerated_dos_bugs.md TB-47). */
      const int ct = units_kind_type_index(turn_birth_units, UNITS_KIND_COLONIST);
      born_on_tile = ct >= 0;
      /* raw 57618: FUN_281f_095c(0, uVar7, x, y) -- the ticking nation. */
      if (ct >= 0 && units_spawn_room(turn_birth_units, colony_nation_id)) {
        const int nid =
          units_spawn_allow_stack(turn_birth_units, ct, colony->x, colony->y);
        ColonizeUnit* nu = units_get(turn_birth_units, nid);
        if (nu) {
          units_set_nation(nu, colony_nation_id);
          nu->orders = UNITS_ORDER_NONE;
        }
      }
    }
    if (!born_on_tile) {
      ColonizeColonist* newborn = &colony->colonists[colony->colonist_count];
      memset(newborn, 0, sizeof(*newborn));
      newborn->active = true;
      newborn->unit_type_index = 0;
      newborn->profession = UNITS_JOB_COLONIST; /* Free Colonists */
      newborn->building_type = -1;
      newborn->field_job = -1;
      colony->colonist_count++;
      colony->population = colony->colonist_count;
      /* DOS FUN_15eb_1068 admit body (raw 11311-11314): birth that admits
       * straight into the colony (no map-tile fallback) shares the same
       * pop>2 + FF 9 Stockade grant as a walked-in Join. When
       * turn_birth_units is set the newborn lands on the map tile
       * instead (see units_spawn_allow_stack above) and never enters
       * colonist_count here, so the admit-path check in colony.c already
       * covers it there. */
      (void)founding_fathers_la_salle_check(pool, colony, col1);
    }
    if (europe && colony->nation_id == human_nation) {
      /* DOS 0xe2f @NEWCOLONIST. Cite: colony_eot_production.md Phase I. */
      PopupMsgTokens tok;
      memset(&tok, 0, sizeof(tok));
      tok.string0 = colony->name[0] ? colony->name : "";
      popup_msg_fill_status(messages, "NEWCOLONIST", &tok, europe->status, sizeof(europe->status));
      if (ai_popups) {
        char body[AI_POPUP_BODY_LEN];
        popup_msg_fill(
          messages, "NEWCOLONIST", &tok, "", body, sizeof(body)
        );
        ai_popup_enqueue_colony_event(ai_popups, colony->id, AI_POPUP_ZOOM_TAB_KEEP, body);
      }
    }
  }
}

/* Phase J: starve-kill (may abandon the colony) + food warnings. */
COLONIZE_INTERNAL TurnProduceStatus turn_produce_starve(TurnProduceCtx* pc) {
  ColonizeColonyPool* const pool = pc->pool;
  ColonizeColony* const colony = pc->colony;
  ColonizeCol1Save* const col1 = pc->col1;
  EuropeScreen* const europe = pc->europe;
  const int human_nation = pc->human_nation;
  AiPopupState* const ai_popups = pc->ai_popups;
  const ColonizeMsgCatalog* const messages = pc->messages;
  ColonizeDosRng* const rng = pc->rng;
  const int pop = pc->pop;
  const int colony_nation_id = pc->colony_nation_id;
  const int food_stock_before = pc->food_stock_before;
  const int consumed = pc->consumed;
  const int field_food = pc->field_food;
  int* const stock_before = pc->stock_before;
  const int need = pop * TURN_FOOD_PER_COLONIST;
  const int food_at_start = stock_before[COLONIZE_CARGO_FOOD];
  int starved_this_tick = 0;
  /*
   * Easy-difficulty no-kill mercy (FUN_364b_0688, decomp ~57641-57647):
   * on Discoverer/Explorer (difficulty < 2), the kill below never fires
   * before year 1520; from 1520 on it's a `dos_rng_range(0, 2-difficulty)`
   * roll, nonzero cancels (2/3 odds at Discoverer, 1/2 at Explorer). NULL
   * col1/rng safely fall through to the plain kill (old behavior).
   */
  /* DS:0x8e5a (raw 57623-57625): a non-human colony's shortfall below 3 is
   * forgiven. Only a non-zero shortfall takes the else branch (raw 57638),
   * which reseeds (FUN_281f_04ca(DS:0x83a6)) before the mercy roll. */
  /* The ledger is the tick-top FUN_281f_0c72/0c22 refresh (raw 57228-57229),
   * before Phase B adds the AI `difficulty >> 1` food (raw 57245) to the
   * stock: the subsidy never enters DS:0x8e5a (America seed-100 pair 175:
   * Cayenne, commons 1 + subsidy 2 vs need 4, starves in DOS). */
  int food_shortfall_8e5a =
    need - food_stock_before - (field_food - pc->ai_food_subsidy); /* Phase A composition */
  if (food_shortfall_8e5a < 0) {
    food_shortfall_8e5a = 0;
  }
  /* MOD_AI_IMPROVEMENTS 4.4 F2 (not DOS): an AI colony starves like the player's. */
  if (food_shortfall_8e5a < 3 && (colony_nation_id > 3 ||
                         (col1 && col1->player[colony_nation_id].control != 0)) &&
      !ai_euro_improved_nation(col1, pc->human_nation, colony_nation_id)) {
    food_shortfall_8e5a = 0;
  }
  int starve_mercy = 0;
  if (food_shortfall_8e5a != 0) {
    dos_rng_reseed_83a6(rng);
    if (col1 && col1->head.difficulty < 2) {
      if (col1->head.year < 1520) {
        starve_mercy = 1;
      } else if (dos_rng_range(rng, 0, 2 - col1->head.difficulty) != 0) {
        starve_mercy = 1;
      }
    }
  }

  /*
   * Phase J — starve-kill when still short and started the turn at 0 food.
   * Last colonist → @VANISH + colonies_abandon (DOS 0xe47 / thunk 0254).
   */
  if (food_shortfall_8e5a != 0 && food_at_start == 0 &&
      colony->colonist_count > 0 && !starve_mercy) {
    const int colony_id = colony->id;
    char vanish_name[COLONIZE_COLONY_NAME_MAX];
    snprintf(
      vanish_name,
      sizeof(vanish_name),
      "%s",
      colony->name[0] ? colony->name : ""
    );
    /* DOS-LITERAL raw 57688-57690: the victim is `rand(0, pop - 1)`, drawn
     * after the popup (DOSBox independence 8->9: New Amsterdam loses its
     * colonist 0 on rand(0, 17)). */
    const int kill_i = rng ? dos_rng_range(rng, 0, colony->colonist_count - 1)
                           : colony->colonist_count - 1;
    /* 0a9c = FUN_15eb_0d04, which also takes 100 off the +0xc6 divisor. */
    colonies_kill_colonist(pool, col1, colony, kill_i);
    starved_this_tick = 1;
    if (colony->colonist_count <= 0) {
      if (europe && colony->nation_id == human_nation) {
        /* raw 0x2E248: FUN_281f_04ac(1) before @VANISH (port_bugs.md #1401). */
        sound_set_bgm(1);
        PopupMsgTokens tok;
        memset(&tok, 0, sizeof(tok));
        tok.string0 = vanish_name;
        popup_msg_fill_status(messages, "VANISH", &tok, europe->status, sizeof(europe->status));
        if (ai_popups) {
          /* 364b_0000 with the choice flag 0 (asm 0x2E25B): scroll + MSS, no
           * Continue/Zoom rows. The colony is abandoned below, so pass its tile. */
          char body[AI_POPUP_BODY_LEN];
          popup_msg_fill(messages, "VANISH", &tok, "", body, sizeof(body));
          ai_popup_enqueue_colony_event_at(
            ai_popups, colony->id, AI_POPUP_ZOOM_TAB_KEEP, body, false, colony->x, colony->y
          );
        }
      }
      (void)colonies_abandon(pool, colony_id);
      return TURN_PRODUCE_RETURN;
    }
    if (europe && colony->nation_id == human_nation) {
      /* raw 0x2E26A: FUN_281f_04ac(1) before @STARVE1/2 (port_bugs.md #1401). */
      sound_set_bgm(1);
      const char* sec = (col1 && col1->head.autumn) ? "STARVE2" : "STARVE1";
      PopupMsgTokens tok;
      memset(&tok, 0, sizeof(tok));
      tok.string0 = colony->name[0] ? colony->name : "";
      popup_msg_fill_status(messages, sec, &tok, europe->status, sizeof(europe->status));
      if (ai_popups) {
        char body[AI_POPUP_BODY_LEN];
        popup_msg_fill(messages, sec, &tok, "", body, sizeof(body));
        ai_popup_enqueue_colony_event(ai_popups, colony->id, AI_POPUP_ZOOM_TAB_PRODUCTION, body);
      }
    }
  }

  /*
   * DOS-LITERAL FUN_364b_0688 raw 57626-57681: the shortfall DS:0x8e5a picks
   * the arm. 8e5a == 0 → @FOODLOW (0xe5e) when 8e32 (production short of
   * consumption) != 0 and the post-eat stock < 8e32*4. 8e5a != 0 without a
   * kill (local_12e == 0: food at start, or easy-difficulty mercy) →
   * @FOOD1/@FOOD2 (0xe3b/0xe41), every such turn: there is no latch, and a
   * net-zero colony at 0 stores has 8e5a == 0 so it never nags (#5).
   */
  /* port_bugs.md #1400: DOS tests the food report option (0x5384 & 0x40,
   * ndisasm 0x2E321) only ahead of @FOODLOW; the @FOOD1/@FOOD2 calls
   * (0x2E1ED..0x2E2B3) have none. */
  if (!starved_this_tick && need > 0 && europe && colony->nation_id == human_nation) {
    const int stock = colony->stock[COLONIZE_CARGO_FOOD];
    const int food_shortfall = consumed - field_food; /* DOS 8e32 when >0 */
    if (food_shortfall_8e5a != 0) {
      /* raw 0x2E1ED: FUN_281f_04b6(1) before @FOOD1/2 (port_bugs.md #1401). */
      sound_request_bgm(1);
      const char* sec = (col1 && col1->head.autumn) ? "FOOD2" : "FOOD1";
      PopupMsgTokens tok;
      memset(&tok, 0, sizeof(tok));
      tok.string0 = colony->name[0] ? colony->name : "";
      popup_msg_fill_status(messages, sec, &tok, europe->status, sizeof(europe->status));
      if (ai_popups) {
        char body[AI_POPUP_BODY_LEN];
        popup_msg_fill(messages, sec, &tok, "", body, sizeof(body));
        ai_popup_enqueue_colony_event(ai_popups, colony->id, AI_POPUP_ZOOM_TAB_PRODUCTION, body);
      }
    } else if (food_shortfall > 0 && stock < food_shortfall * 4 && turn_report_ok_food(col1)) {
      /* raw 0x2E328: FUN_281f_0498(1) before @FOODLOW (port_bugs.md #1401). */
      sound_set_bgm_pool(1);
      PopupMsgTokens tok;
      memset(&tok, 0, sizeof(tok));
      tok.string0 = colony->name[0] ? colony->name : "";
      tok.number0 = stock;
      tok.has_number0 = true;
      popup_msg_fill_status(messages, "FOODLOW", &tok, europe->status, sizeof(europe->status));
      if (ai_popups) {
        char body[AI_POPUP_BODY_LEN];
        popup_msg_fill(messages, "FOODLOW", &tok, "", body, sizeof(body));
        ai_popup_enqueue_colony_event(ai_popups, colony->id, AI_POPUP_ZOOM_TAB_KEEP, body);
      }
    }
  }
  return TURN_PRODUCE_CONTINUE;
}

/* Phase L: bank hammers, complete / already-have, tools check. */
COLONIZE_INTERNAL void turn_produce_hammers(TurnProduceCtx* pc) {
  ColonizeColonyPool* const pool = pc->pool;
  ColonizeColony* const colony = pc->colony;
  ColonizeCol1Save* const col1 = pc->col1;
  EuropeScreen* const europe = pc->europe;
  const int human_nation = pc->human_nation;
  ColonizeTurnResult* const out = pc->out;
  ColonizeColonyProdDelta* const delta = pc->delta;
  AiPopupState* const ai_popups = pc->ai_popups;
  const ColonizeMsgCatalog* const messages = pc->messages;
  const int hammers_phase_a = pc->hammers_phase_a;
  const int hammers_paid = pc->hammers_paid;
  /*
   * Carpenter hammers: convert lumber toward current project (or bank if
   * none). sol_b folds into each Carpenter worker individually, inside
   * colony_prod_colony_hammers (matches FUN_15eb_1d4c's Carpenter body —
   * see manufacturing_worker_calc_1d4c.md).
   *
   * Not seasonal (port_bugs.md #466, 2026-09-16): the Spring/Autumn calendar
   * is display only. The former Autumn-freeze gate came from real-DOS
   * original_saves/colony-prod-tests COLONY00→01_no-transports (Spring→
   * Autumn 1680) where hammers stayed put in all 32 colonies — but not one
   * of those colonies had a carpenter staffed (occupation 13), so the pair
   * proves nothing; the dutch2 Autumn→Spring pair banks normally, and
   * FUN_364b_0688 Phase L (raw 57730-57733) reads no season term.
   */
  {
    /* Composed in Phase A (see the composition-boundary comment above);
     * DOS Phase L only reads the scratch word back with `0b50(0x10)`. */
    const int hammers_add = hammers_phase_a;
    if (hammers_add > 0) {
      /*
       * Hammers cost lumber 1:1, capped by lumber actually on hand (this
       * turn's field-yield lumber counts — TURN5→6: a lone Lumberjack+
       * Carpenter pair goes 0 lumber/0 hammers to lumber=3/hammers=+3 in
       * one same turn, so same-turn production *is* spendable). No project
       * queued still banks hammers (TURN5→6). The old code let hammers
       * through *for free* (no lumber debit at all) whenever the clipped
       * amount hit 0 instead of stopping production — that's what's fixed
       * here, not same-turn timing. (The colony-prod-tests Autumn-turn
       * counter-example that once looked like a same-turn-lumber rule had
       * no Carpenter staffed; FUN_15eb_0b52 raw 10122-10138 confirms this
       * turn's gross lumber counts toward the input ledger.)
      */
      /* Lumber was clipped and debited at the Phase B position above
       * (port_bugs.md #1023 — DOS spends it through the lumber demand word in
       * the Phase B cargo loop, raw 57238-57253, and only banks the hammer
       * word here at raw 57730). Phase L just banks what was paid for. */
      const int hammers = hammers_paid;
      /* DOS adds the Phase A net word into the signed 16-bit +0x92 hammer
       * bank and clamps a negative wrapped result to zero (FUN_364b_0688 raw
       * 57730-57738). Keep the word arithmetic explicit; signed overflow in
       * C would be undefined. */
      const uint16_t hammer_sum_word =
        (uint16_t)((uint16_t)colony->hammers + (uint16_t)hammers);
      colony->hammers = (hammer_sum_word & 0x8000u) ? 0 : (int)hammer_sum_word;
      if (delta) {
        delta->hammers_added = hammers;
      }
    }

    if (hammers_add <= 0) {
      /* DOS still adds zero and clamps a negative signed-word bank. */
      const uint16_t hammer_sum_word = (uint16_t)colony->hammers;
      colony->hammers = (hammer_sum_word & 0x8000u) ? 0 : (int)hammer_sum_word;
      if (delta) {
        delta->hammers_added = 0;
      }
    }
  }

  /* DOS Phase L resolves the threshold after adding this tick's hammers,
   * hammers produced or not (FUN_364b_0688 raw 57737-57785): an owned
   * building (09fc, never set for Warehouse Expansion) gets @ALREADYHAVE and
   * keeps the selection; otherwise FUN_364b_0114 completes it here, before
   * the cap re-read (0d3a) and spoilage, so a BUY-topped Warehouse already
   * holds goods this tick (port_bugs.md #1475). Unit projects complete in
   * turn_colony_unit_construction_one. */
  /*
   * Phase L construction tools check — outside the `hammers_add > 0` block
   * above because DOS runs it every EOT, hammers produced or not, and for
   * unit projects as well as buildings (port_bugs.md #537). It precedes the
   * tools debit + FUN_364b_0114 call (raw 57748-57771).
   */
  if (turn_autobuy_tools_price(pc) < 0) {
    (void)turn_emit_needtools_notice(pool, colony, col1, europe, human_nation, ai_popups, messages);
  }
  if (colony->building_in_production >= 0) {
    const int bip = colony->building_in_production;
    const ColonizeBuildingType* bt = colonies_building_type(pool, bip);
    const int brow = colonies_building_type_row(pool, bip);
    const int tools_before = colony->stock[COLONIZE_CARGO_TOOLS];
    if (!bt || colonies_unit_build_info(bip, NULL, NULL, NULL) || bt->hammers <= 0 ||
        colony->hammers < colonies_cost_for(col1, colony->nation_id, bt->hammers) /* #1970 */) {
      /* below threshold or a unit project: nothing here */
    } else if (!colonies_dos_owns_row(pool, colony, brow)) {
      const char* bname = colonies_building_name(pool, bip);
      if (colonies_try_complete_building(pool, colony->id)) {
        if (delta) {
          delta->building_completed = true;
        }
        if (out) {
          out->buildings_completed++;
        }
        if (europe && colony->nation_id == human_nation) {
          turn_emit_built_chrome(
            messages, ai_popups, colony, bname, brow, europe->status, sizeof(europe->status)
          );
        }
      } else if (colony->nation_id == human_nation &&
                 brow == COLONY_BUILDING_WAREHOUSE_EXPANSION && colony->warehouse_level > 1u &&
                 tools_before >= bt->tools_cost) {
        /* FUN_364b_0114 raw 56906-56910: @NOMOREWAREHOUSE each turn it sits
         * complete and the tools were there to spend (raw 57768-57771); the
         * port does not spend them (docs/dos_bugs.md DB-79). */
        colonies_emit_already_have_chrome(colony, bt, ai_popups, messages);
      }
    } else {
      colony->colony_flags |= COLONIZE_COLONY_FLAG_BUILD_COMPLETE;
      if (colony->nation_id == human_nation && europe && ai_popups) {
        char body[AI_POPUP_BODY_LEN];
        PopupMsgTokens tok;
        memset(&tok, 0, sizeof(tok));
        tok.string0 = colony->name[0] ? colony->name : "";
        tok.string1 = colonies_building_name(pool, bip);
        /* Popup only — DOS does not replace the Phase K status line here.
         * GAME.TXT @ALREADYHAVE; catalog miss = "" (port_bugs.md #1100). */
        popup_msg_fill(messages, "ALREADYHAVE", &tok, "", body, sizeof(body));
        ai_popup_enqueue_colony_event(ai_popups, colony->id, AI_POPUP_ZOOM_TAB_CONSTRUCTION, body);
      }
    }
  }

}

/* Phase K: "ran out of X" demand crumbs. */
COLONIZE_INTERNAL void turn_produce_crumbs(TurnProduceCtx* pc) {
  ColonizeColony* const colony = pc->colony;
  ColonizeCol1Save* const col1 = pc->col1;
  EuropeScreen* const europe = pc->europe;
  const int human_nation = pc->human_nation;
  AiPopupState* const ai_popups = pc->ai_popups;
  const ColonizeMsgCatalog* const messages = pc->messages;
  const int hammers_phase_a = pc->hammers_phase_a;
  const int lumber_before_hammers = pc->lumber_before_hammers;
  int* const craft_unmet_cap = pc->craft_unmet_cap;
  int* const craft_unmet_gross = pc->craft_unmet_gross;
  int* const craft_gross = pc->craft_gross;
  int* const craft_net = pc->craft_net;
  /* Phase K demand crumbs: raw / craft empty. */
  /* FUN_364b_0688 raw 57696: gated on DS:0x5384&0x20 only; no other popup
   * this tick suppresses it (port_bugs.md #1461). */
  if (colony->nation_id == human_nation && europe && turn_report_ok_raw(col1)) {
    /*
     * DOS gates each "ran out of X" msg on a demand scratch word (set by
     * FUN_15eb_0bd4/0b96 from the SAME turn's tier-scaled worker output,
     * see colony_eot_production.md Deep K), not on "does the building
     * exist" — a staffed-vs-unstaffed distinction the port used to miss
     * (a colony with e.g. an unstaffed starter Blacksmith's House and 0
     * ore would nag "Need ore." every turn even though nobody was trying
     * to make tools).
     *
     * 2026-09-23 fix (port_bugs.md #899): the other half of the probe is
     * `FUN_281f_0b50(out_cargo) == 0`, i.e. the FINISHED good's net, read
     * against the Phase A demand words. The port tested `stock[in] == 0`
     * instead, on a stock colony_craft_one_colony had already drained at
     * the Phase A position (:668) — so every colony that burned its whole
     * stored raw good nagged each turn while still shipping rum/cigars/
     * cloth/coats. The old note that "net == 0 reduces to stock[in] == 0"
     * assumed the pre-#897 proportional rescale; with DOS's factory-tier
     * back-conversion a partial input still yields a positive net and DOS
     * stays silent. (Superseded in detail by port_bugs.md #911 below: the probe is
     * the NET word, and `unmet[input] != 0` — not the demand mask — is the
     * other half.) 2026-08-24 fix: replaced building-name-substring gates
     * with the craft pass's own words (same recipe pass
     * colony_craft_one_colony already ran this tick, sol_bonus-consistent).
     *
     * 2026-09-10 fix (smell audit B1): "sol_bonus-consistent" was only true
     * until the Phase A composition boundary above (:865) hoisted the craft
     * pass. This mask sits at the Phase K/L position, i.e. AFTER Phase C/D
     * update the SoL accumulator and latch bits, after F/G/H education
     * rewrites professions and after I/J birth/starve-kill rewrite the
     * roster — so a freshly-read `colony_prod_sol_bonus()` here described a
     * DIFFERENT tier scaling than the `colony_craft_one_colony(pool, colony,
     * delta, sol_b_phase_a)` pass it is supposed to mirror, producing
     * spurious/missing "Need X." chrome on exactly the latch-crossing,
     * graduation and starvation turns. Reuse the Phase A snapshot instead:
     * one number, two consumers (colony_production.c:419-433).
     *
     * 2026-09-24 fix (#918): Phase L has already debited lumber here, so the
     * K probe derives unmet lumber from the Phase A hammer demand and the
     * pre-debit stock snapshot. DOS's FUN_281f_0b0c subtracts unmet[lumber]
     * from the Phase A hammer word; using post-debit stock treated partial or
     * exact supply as missing, while the former sol-free out_lumber_use probe
     * could demand lumber after Tory adjustment had reduced actual output to
     * zero.
     */

    /*
     * FUN_364b_0688 raw 57696-57728 (port_bugs.md #911). Seven
     * INDEPENDENT `if`s, in GAME.TXT tag order, all inside one
     * `(DS:0x5384 & 0x20) == 0` chrome gate (the outer report filter above):
     *
     *   57697  unmet[lumber]  (0x8e64) && 0b50(0x10 hammers) == 0  -> 0xe66 @LUMBER
     *   57701  unmet[cotton]  (0x8e60) && 0b50(0x0b cloth)   == 0  -> 0xe6d @COTTON
     *   57705  unmet[tobacco] (0x8e5e) && 0b50(0x0a cigars)  == 0  -> 0xe74 @TOBACCO
     *   57709  unmet[sugar]   (0x8e5c) && 0b50(0x09 rum)     == 0  -> 0xe7c @CANESUGAR
     *   57713  unmet[furs]    (0x8e62) && 0b50(0x0c coats)   == 0  -> 0xe86 @FURS
     *   57717  unmet[ore]     (0x8e66) && 0b50(0x0f muskets) == 0b50(0x0e tools)
     *                                                            -> 0xe8b @ORE
     *          (DOS slip; the port tests gross(tools) == 0: dos_bugs.md DB-6)
     *   57725  unmet[tools]   (0x8e76) && 0b50(0x0f muskets) == 0  -> 0xe8f @TOOLS
     *
     * (unmet base DS:0x8e5a, stride 2, so 0x8e64 = [5] lumber ... 0x8e76 =
     * [14] tools; tag addresses verified against VICEROY.EXE DS, see
     * docs/popup_tag_ids.md's generation note, EXE offset 121248 + addr.)
     *
     * The port used to run these as ONE else-if chain in a different order,
     * so a colony could only ever emit one crumb per turn and @ORE outranked
     * every organic. DOS emits all that match; each is its own popup, and the
     * status line simply ends up carrying the last one (see below).
     *
     * Deleted with this fix: an invented "Need muskets." arm (no DS tag, no
     * GAME.TXT section) and a "Need food." arm spliced into the middle — DOS
     * has no food crumb here at all; its food chrome is the
     * VANISH/STARVE1/STARVE2 (0xe47/0xe4e/0xe56) and @FOODLOW (0xe5e) block
     * further up this function, which is ported and stays where DOS has it.
     *
     * #899 reconciliation: that fix read the second half of the probe as
     * `gross(out) == 0`. The DOS word is 0b50 = gross - demand - unmet[input],
     * i.e. the NET stock change, which only equals gross for goods nothing
     * else consumes. It differs for TOOLS, whose net is docked by the
     * gunsmith's consumption — exactly the cargo the @ORE and @TOOLS arms
     * read. craft_net[] (Phase B) is that net. The @ORE arm alone reads
     * craft_gross[] (DB-6): net tools is docked by the gunsmith, so a net
     * test nags whenever he eats every tool the blacksmiths made.
     */
    struct KCrumb {
      const char* sec;
      bool fire;
    };
    /* FUN_281f_0b0c subtracts unmet[lumber] from Phase A hammers before K
     * tests the net. Compute that shortage from the lumber available before
     * Phase L debits it (FUN_364b_0688 raw 57697, 57730-57733). */
    const int lumber_stock = lumber_before_hammers;
    const int lumber_unmet = hammers_phase_a > lumber_stock
                               ? hammers_phase_a - lumber_stock
                               : 0;
    const int hammers_net =
      (hammers_phase_a < lumber_stock) ? hammers_phase_a : lumber_stock;
    /* unmet[input] != 0 for the recipe that makes `o` (see Phase B). */
#define K_UNMET(o) (craft_unmet_cap[(o)] > 0 && craft_unmet_gross[(o)] < craft_unmet_cap[(o)])
    const struct KCrumb k_crumbs[] = {
      {"LUMBER", lumber_unmet > 0 && hammers_net == 0},
      {"COTTON", K_UNMET(COLONIZE_CARGO_CLOTH) && craft_net[COLONIZE_CARGO_CLOTH] == 0},
      {"TOBACCO", K_UNMET(COLONIZE_CARGO_CIGARS) && craft_net[COLONIZE_CARGO_CIGARS] == 0},
      {"CANESUGAR", K_UNMET(COLONIZE_CARGO_RUM) && craft_net[COLONIZE_CARGO_RUM] == 0},
      {"FURS", K_UNMET(COLONIZE_CARGO_COATS) && craft_net[COLONIZE_CARGO_COATS] == 0},
      /* DOS raw 57717-57724 compares net muskets against net tools here, a
       * copy-paste slip; the port fires when the blacksmiths made no tools,
       * which is what net == 0 means for the arms above, whose output
       * nothing consumes (docs/dos_bugs.md DB-6). */
      {"ORE", K_UNMET(COLONIZE_CARGO_TOOLS) && craft_gross[COLONIZE_CARGO_TOOLS] == 0},
      {"TOOLS", K_UNMET(COLONIZE_CARGO_MUSKETS) && craft_net[COLONIZE_CARGO_MUSKETS] == 0},
    };
#undef K_UNMET
    for (size_t ki = 0; ki < sizeof(k_crumbs) / sizeof(k_crumbs[0]); ++ki) {
      if (!k_crumbs[ki].fire) {
        continue;
      }
      /* port_bugs.md #912: no typed English fallback — the wording lives only in
       * GAME.TXT, miss = empty string, and the status line carries whatever
       * the catalog produced (DOS likewise shows the resolved message). */
      char body[AI_POPUP_BODY_LEN];
      PopupMsgTokens tok;
      memset(&tok, 0, sizeof(tok));
      tok.string0 = colony->name[0] ? colony->name : "";
      popup_msg_fill(messages, k_crumbs[ki].sec, &tok, "", body, sizeof(body));
      str_copy_trunc(europe->status, sizeof(europe->status), body);
      if (ai_popups) {
        ai_popup_enqueue_colony_event(ai_popups, colony->id, AI_POPUP_ZOOM_TAB_PRODUCTION, body);
      }
    }
  }
}

/* Phase B produced mask (+0x90) and the produced-colony count. */
COLONIZE_INTERNAL void turn_produce_produced_mask(TurnProduceCtx* pc) {
  ColonizeColony* const colony = pc->colony;
  ColonizeTurnResult* const out = pc->out;
  ColonizeColonyProdDelta* const delta = pc->delta;
  const int field_food = pc->field_food;
  const int ai_food_subsidy = pc->ai_food_subsidy;
  const int birth_food_debit = pc->birth_food_debit;
  int* const ch_sold = pc->ch_sold;
  if (out) {
    out->colonies_produced++;
  }

  /*
   * FUN_364b_0688 Phase B (raw 57343-57346): cargo_produced_mask (+0x90)
   * bit c is set when the compose scratch (gross production, DS:-0x7238)
   * is non-zero AND the applied net is positive. The net is FUN_281f_0b50's
   * gross minus consumption (colonists' food, craft inputs, the Carpenter's
   * lumber) MINUS what the Custom House shipped in the same loop iteration
   * (raw 57273 `local_86 -= sold`), so a cargo the house sells down to 50
   * never counts as produced. The `net == 0 && surplus != 0` arm is dead:
   * surplus is clamp(0, stock - cap, net), which is 0 whenever net is 0.
   * Phase I's birth food and Phase L/O (hammers already debited above,
   * dump-sell, spoilage) are outside that loop; the net here is taken at
   * the Phase B point. The gross test only matters for food: the AI food
   * subsidy is added to the net, not the scratch, so a colony fed by the
   * subsidy alone does not "produce" food.
   */
  colony->cargo_produced_mask = 0;
  for (int c = 0; c < COLONIZE_CARGO_COUNT; ++c) {
    int net = delta->goods[c] - ch_sold[c];
    if (c == COLONIZE_CARGO_FOOD) {
      net += birth_food_debit;
      if (field_food - ai_food_subsidy <= 0) {
        continue;
      }
    }
    if (net > 0) {
      colony->cargo_produced_mask |= (uint16_t)(1u << c);
    }
  }
}

/* Phases O / P: AI dump-sell, warehouse spoilage. */
COLONIZE_INTERNAL void turn_produce_spoilage(TurnProduceCtx* pc) {
  ColonizeColonyPool* const pool = pc->pool;
  ColonizeColony* const colony = pc->colony;
  ColonizeCol1Save* const col1 = pc->col1;
  EuropeScreen* const europe = pc->europe;
  const int human_nation = pc->human_nation;
  AiPopupState* const ai_popups = pc->ai_popups;
  const ColonizeMsgCatalog* const messages = pc->messages;
  if (europe) {
    /* Phase O: AI dump-sell surplus for gold before spoilage clamp.
     * MOD_AI_IMPROVEMENTS 4.1 G3 (not DOS): no sale without transport; the
     * surplus is hauled to the dock or spoils. */
    if (!ai_euro_improved_nation(col1, human_nation, colony->nation_id)) {
      const ColonizeWorld sw = world_make(NULL, pool, NULL, col1, col1 != NULL, NULL, europe);
      (void)europe_ai_colony_dump_sell_w(&sw, colony, human_nation);
    }
  }
  /* Spoilage after Custom House / AI dump-sell (wiki Custom House before spoilage). */
  {
    int first_spoil = -1;
    int spoil_types = 0;
    const int spoiled =
      colonies_apply_warehouse_spoilage(pool, colony, pc->spoil_e4, &first_spoil, &spoil_types);
    /* Phase P: human spoilage chrome; multi-type → goods phrasing. */
    if (spoiled > 0 && europe && colony->nation_id == human_nation) {
      const char* where = (colony->name[0]) ? colony->name : NULL;
      const char* cargo_name = NULL;
      if (first_spoil >= 0 && first_spoil < europe->cargo_count) {
        cargo_name = europe->cargo[first_spoil].name;
      }
      /* SPOIL1/2 tip warehouse; SPOIL3/4 if expanded (ndisasm 0x2E8D1 adds 2
       * to the tag digit at warehouse level >= 2). Multi → 2/4. */
      const int expanded = colony->warehouse_level > 1u;
      const char* spoil_sec =
        (spoil_types > 1) ? (expanded ? "SPOIL4" : "SPOIL2")
                         : (expanded ? "SPOIL3" : "SPOIL1");
      PopupMsgTokens tok;
      memset(&tok, 0, sizeof(tok));
      tok.string0 = where ? where : "";
      tok.string1 = cargo_name && cargo_name[0] ? cargo_name : "";
      tok.number0 = spoiled;
      tok.has_number0 = true;
      popup_msg_fill_status(messages, spoil_sec, &tok, europe->status, sizeof(europe->status));
      if (ai_popups) {
        char body[AI_POPUP_BODY_LEN];
        popup_msg_fill(messages, spoil_sec, &tok, "", body, sizeof(body));
        ai_popup_enqueue_colony_event(ai_popups, colony->id, AI_POPUP_ZOOM_TAB_PRODUCTION, body);
      }
    }
  }
}

/* Phase P: new-cargo-ready chrome + @TUTORIAL6. */
COLONIZE_INTERNAL void turn_produce_cargo_ready(TurnProduceCtx* pc) {
  ColonizeColonyPool* const pool = pc->pool;
  ColonizeColony* const colony = pc->colony;
  ColonizeCol1Save* const col1 = pc->col1;
  EuropeScreen* const europe = pc->europe;
  const int human_nation = pc->human_nation;
  AiPopupState* const ai_popups = pc->ai_popups;
  const ColonizeMsgCatalog* const messages = pc->messages;
  int* const stock_before = pc->stock_before;
  /*
   * Phase P century tip: stock crosses a 100s boundary upward → @CARGOREADY*.
   * At exact warehouse cap → CARGOREADY1 (tip) / CARGOREADY2 (expanded).
   *
   * DOS runs this as its own `if` after the spoil block, once per crossing
   * cargo, for as long as the "report new cargos available" option is on —
   * it is not an alternative to spoilage, and it does not latch. The
   * once-per-campaign latch DS:0x5387 bit1 (head.tut3.nr6) belongs to the
   * separate @TUTORIAL6 "move a ship in and sell it" hint, emitted below.
   * Food (cargo 0) never triggers it. Cite: viceroy ~57893–57930.
   */
  if (europe && colony->nation_id == human_nation && turn_report_ok_new_cargo(col1)) {
    for (int c = 1; c < COLONIZE_CARGO_COUNT; ++c) {
      const int before = stock_before[c];
      const int after = colony->stock[c];
      if (after < 100 || before / 100 >= after / 100) {
        continue;
      }
      const int cap = colonies_warehouse_capacity(pool, colony, c);
      const char* cargo_name = NULL;
      if (c < europe->cargo_count && europe->cargo[c].name[0]) {
        cargo_name = europe->cargo[c].name;
      }
      const char* sec = "CARGOREADY0";
      if (cap > 0 && after == cap) {
        sec = (colony->warehouse_level > 1u) ? "CARGOREADY2" : "CARGOREADY1";
      }
      PopupMsgTokens tok;
      memset(&tok, 0, sizeof(tok));
      tok.string0 = colony->name[0] ? colony->name : "";
      tok.string1 = cargo_name ? cargo_name : "";
      tok.number0 = cap > 0 ? cap : after;
      tok.has_number0 = true;
      /* raw 57900: FUN_281f_0498(2) per crossing (port_bugs.md #1401). */
      sound_set_bgm_pool(2);
      popup_msg_fill_status(messages, sec, &tok, europe->status, sizeof(europe->status));
      if (!ai_popups) {
        continue;
      }
      char body[AI_POPUP_BODY_LEN];
      popup_msg_fill(messages, sec, &tok, "", body, sizeof(body));
      ai_popup_enqueue_colony_event(ai_popups, colony->id, AI_POPUP_ZOOM_TAB_KEEP, body);

      /* @TUTORIAL6, once per campaign (DS:0x5387 bit1), only with Tutorial
       * Hints on (DS:0x5382 bit 0x80, raw 54317-54319 / 57912-57914), and
       * only in a coastal colony (colony +0x1c & 0x40, raw 57915). */
      if (col1 && col1->head.game_options.tutorial_hints && !col1->head.tut3.nr6 &&
          (colony->colony_flags & COLONIZE_COLONY_FLAG_COASTAL) != 0) {
        col1->head.tut3.nr6 = 1;
        PopupMsgTokens ttok;
        memset(&ttok, 0, sizeof(ttok));
        ttok.number0 = after;
        ttok.has_number0 = true;
        ttok.string0 = cargo_name ? cargo_name : "";
        ttok.string1 = colony->name[0] ? colony->name : "";
        ttok.string2 = europe->nation_name[0] ? europe->nation_name : "";
        popup_chrome_ok(ai_popups, messages, "TUTORIAL6", &ttok, europe->status);
      }
    }
  }
}

/* Phase Q: deposit depletion roll-down. */
COLONIZE_INTERNAL void turn_produce_depletion(TurnProduceCtx* pc) {
  ColonizeColony* const colony = pc->colony;
  const ColonizeWorldMap* const map = pc->map;
  ColonizeCol1Save* const col1 = pc->col1;
  EuropeScreen* const europe = pc->europe;
  const int human_nation = pc->human_nation;
  AiPopupState* const ai_popups = pc->ai_popups;
  const ColonizeMsgCatalog* const messages = pc->messages;
  ColonizeDosRng* const rng = pc->rng;
  const int depl_n = pc->depl_n;
  /*
   * FUN_364b_0688 ~57932 (Deep Q): per depletion unit, `rng(0, diff+1) != 0`
   * bumps Col1 +0x97; wrap past 50 calls thunk_FUN_291f_0988 ->
   * FUN_364b_033a, which rescans the colony's plots (see
   * turn_deplete_colony_mines). Discoverer thus depletes at 1/2 rate,
   * Viceroy at 5/6. Rolled here, after the cargo-ready chrome, to keep the
   * DOS rng order. No rng / col1 (unit tests) -> deterministic bump.
   */
  if (depl_n > 0) {
    int diff = col1 ? (int)col1->head.difficulty : 4;
    if (diff < 0) {
      diff = 0;
    }
    if (diff > 4) {
      diff = 4;
    }
    for (int u = 0; u < depl_n; ++u) {
      if (rng && dos_rng_range(rng, 0, diff + 1) == 0) {
        continue;
      }
      colony->depletion_counter = (uint8_t)(colony->depletion_counter + 1u);
      if (colony->depletion_counter > 0x31u) {
        colony->depletion_counter = (uint8_t)(colony->depletion_counter - 0x32u);
        /* DOS re-enters 033a on every wrap, so a second wrap in the same
         * tick really does re-announce (the suppress bit is idempotent). */
        (void)turn_deplete_colony_mines(
          colony, map, europe, human_nation, ai_popups, messages
        );
      }
    }
  }
}

void turn_produce_one_colony(
  ColonizeColonyPool* pool,
  ColonizeColony* colony,
  const ColonizeWorldMap* map,
  ColonizeCol1Save* col1,
  EuropeScreen* europe,
  int human_nation,
  ColonizeTurnResult* out,
  ColonizeColonyProdDelta* delta,
  AiPopupState* ai_popups,
  const ColonizeMsgCatalog* messages,
  ColonizeDosRng* rng,
  const ColonizeWorld* world
) {
  /* Stage order = FUN_364b_0688's DOS order (port_bugs.md #1107 split). */
  TurnProduceCtx ctx;
  memset(&ctx, 0, sizeof(ctx));
  /* The delta doubles as this tick's per-cargo net ledger (the DOS
   * FUN_281f_0b50 scratch), which the cargo_produced_mask below needs even
   * when the caller wants no delta back. */
  if (!delta) {
    delta = &ctx.local_delta;
  }
  memset(delta, 0, sizeof(*delta));
  if (!pool || !colony || !colony->active) {
    return;
  }
  ctx.pool = pool;
  ctx.colony = colony;
  ctx.map = map;
  ctx.col1 = col1;
  ctx.europe = europe;
  ctx.human_nation = human_nation;
  ctx.out = out;
  ctx.delta = delta;
  ctx.ai_popups = ai_popups;
  ctx.messages = messages;
  ctx.rng = rng;
  ctx.world = world;
  if (turn_produce_begin(&ctx) == TURN_PRODUCE_RETURN) {
    return;
  }
  turn_produce_compose(&ctx);
  turn_produce_food(&ctx);
  turn_produce_sol(&ctx);
  turn_produce_horses(&ctx);
  turn_produce_lumber(&ctx);
  turn_produce_custom_house(&ctx);
  if (pool) {
    turn_produce_education(&ctx);
    turn_produce_discover(&ctx);
  }
  turn_produce_birth(&ctx);
  if (turn_produce_starve(&ctx) == TURN_PRODUCE_RETURN) {
    return;
  }
  /* FUN_364b_0688 runs Phase K (raw 57696-57728) before Phase L (raw 57730+)
   * (port_bugs.md #1461). */
  turn_produce_crumbs(&ctx);
  turn_produce_hammers(&ctx);
  /* FUN_364b_0688 raw 57771-57774: a unit project's tools are spent
   * and FUN_364b_0114 builds it here, before the cap re-read (raw 57743) and
   * the spoilage / AI-sell loop (raw 57807). */
  turn_colony_unit_construction_one(ctx.world, ctx.colony);
  turn_autobuy_tools(&ctx); /* MOD_COLONY_GOVERNOR: completes next turn */
  turn_produce_produced_mask(&ctx);
  turn_produce_spoilage(&ctx);
  turn_produce_cargo_ready(&ctx);
  turn_produce_depletion(&ctx);
  /* MOD_AI_IMPROVEMENTS #1958 (not DOS); a birth or death since leaves the
   * slots stale, so they are skipped. */
  if (ctx.world && ctx.n_grad > 0 && colony->colonist_count == ctx.grad_count) {
    ai_euro_improved_place_graduates(ctx.world, colony, ctx.grad_slot, ctx.grad_prof, ctx.n_grad);
  }
}

/*
 * debug.logs: one summary line per colony per turn — net stock change per
 * cargo, hammers, and what is under construction. Field names come from
 * @CARGO when a Europe screen is loaded (headless callers get the fallback).
 */
/* ===================== Colony production logging & per-nation scheduling (turn_log_cargo_name .. turn_run_colony_production_w) ===================== */
static const char* turn_log_cargo_name(const EuropeScreen* europe, int cargo) {
  if (cargo < 0 || cargo >= COLONIZE_CARGO_COUNT) {
    return "?";
  }
  if (europe && cargo < europe->cargo_count && europe->cargo[cargo].name[0]) {
    return europe->cargo[cargo].name;
  }
  /* No Europe screen loaded: NAMES.TXT @CARGO via reports.c (audit CO-14).
   * The private 16-name fallback array this replaced ignored a renamed
   * catalog, which is the whole point of the accessor. */
  return reports_cargo_display_name(cargo);
}

static void turn_log_colony_production(
  const ColonizeColonyPool* pool,
  const ColonizeColony* colony,
  const ColonizeCol1Save* col1,
  const EuropeScreen* europe,
  const int* stock_before,
  int hammers_before,
  int project_before
) {
  if (!diag_info_enabled() || !colony || !stock_before) {
    return;
  }
  char goods[512];
  goods[0] = '\0';
  size_t at = 0;
  for (int c = 0; c < COLONIZE_CARGO_COUNT; ++c) {
    const int net = colony->stock[c] - stock_before[c];
    if (net == 0) {
      continue;
    }
    const int n = snprintf(
      goods + at, sizeof(goods) - at, "%s%s %+d (%d)",
      at ? ", " : "", turn_log_cargo_name(europe, c), net, colony->stock[c]
    );
    if (n <= 0 || (size_t)n >= sizeof(goods) - at) {
      break;
    }
    at += (size_t)n;
  }
  if (at == 0) {
    snprintf(goods, sizeof(goods), "%s", reports_misc_display_word(32, ""));
  }
  const char* building = "-";
  if (pool && colony->building_in_production >= 0 &&
      colony->building_in_production < pool->building_type_count) {
    building = pool->building_types[colony->building_in_production].name;
  } else {
    /* Artillery / Wagon Train sit above the @BUILDING range. */
    const char* unit_name = NULL;
    if (colonies_unit_build_info(colony->building_in_production, &unit_name, NULL, NULL) &&
        unit_name) {
      building = unit_name;
    }
  }
  diag_info(
    "PROD %s (id=%d nation=%d pop=%d SoL=%d%%): food %+d, hammers %+d (%d) building=%s%s",
    colony->name[0] ? colony->name : "colony",
    colony->id,
    colony->nation_id,
    colonies_headcount(colony),
    colony_prod_sol_percent(col1, colony),
    colony->stock[COLONIZE_CARGO_FOOD] - stock_before[COLONIZE_CARGO_FOOD],
    colony->hammers - hammers_before,
    colony->hammers,
    building,
    project_before != colony->building_in_production ? " (project changed)" : ""
  );
  diag_info("PROD   %s: %s", colony->name[0] ? colony->name : "colony", goods);
}

/*
 * Nation scope for the three colony-EOT passes below.
 *
 * DOS runs FUN_364b_0688 inside each nation's own FUN_3844_00f2, and 00f2
 * runs immediately BEFORE that nation acts (year_loop.c: `nation_eot` then
 * `Move Pieces` for the human slot). So the human's colonies produce — and
 * their construction projects finish, with the @BUILT popup — at the START of
 * the human's turn, not when End Turn is pressed. This port's pipeline is
 * post-human, so it runs every AI nation's colonies in TURN_PROC_SETUP and
 * the human's in TURN_PROC_FINISH, right before control returns.
 *
 * Threaded as slice-scoped statics for the same reason as turn_labels: the
 * public entry points' signatures are pinned by the test call sites. Both
 * filters unset (the default, and what the processor restores after each
 * slice) means "every colony".
 *
 * The armed/disarmed state is its own flag, NOT `nation >= 0`: a headless
 * run (tools, tests, any driver with no human slot) passes human_nation < 0,
 * and reading the sentinel as "no filter" made SETUP skip nothing and FINISH
 * filter nothing — every colony produced in BOTH phases, i.e. twice per turn.
 * With the flags, human_nation < 0 means SETUP's skip matches no colony (all
 * nations are AI, which is exactly what DOS's per-nation FUN_3844_00f2 does
 * for them) and FINISH's only-filter matches none, so production happens
 * exactly once, in the AI-owned phase.
 */
int turn_prod_only_nation = -1;
bool turn_prod_only_set = false;
int turn_prod_skip_nation = -1;
bool turn_prod_skip_set = false;

bool turn_prod_nation_in_scope(int nation_id) {
  if (turn_prod_only_set && nation_id != turn_prod_only_nation) {
    return false;
  }
  if (turn_prod_skip_set && nation_id == turn_prod_skip_nation) {
    return false;
  }
  return true;
}

/*
 * MOD_BUILDING_UPKEEP (not DOS; docs/settings.md "mods"): before a production
 * pass, each human or improved AI (#1916) nation in scope pays its colonies' building upkeep from the
 * treasury, or, short, pays nothing and gets @UPKEEP (GAME.TXT text DOS never
 * shows). Returns the nations whose building workers produce at half this
 * pass. Mod off: no-op, no RNG. The colony-screen Space cheat calls
 * turn_run_one_colony_production_w directly: it neither charges nor halves.
 */
static unsigned turn_charge_building_upkeep(
  const ColonizeWorld* w, AiPopupState* ai_popups, const ColonizeMsgCatalog* messages
) {
  unsigned halved = 0u;
  if (!mods_on(MOD_BUILDING_UPKEEP) || !w->col1) {
    return 0u;
  }
  for (int n = 0; n < 4; ++n) {
    if (turn_prod_nation_in_scope(n)) {
      ai_euro_income_roll(n); /* #1919: once a turn, before this turn's charge */
    }
    const bool human = w->col1->player[n].control == 0;
    if ((!human && !ai_euro_improved_nation(w->col1, -1, n)) || !turn_prod_nation_in_scope(n)) {
      continue;
    }
    const int total = colonies_upkeep_total(w->colonies, n);
    if (total <= 0) {
      continue;
    }
    if (europe_nation_gold(w->europe, w->col1, n) >= (uint32_t)total) {
      europe_nation_gold_add(w->europe, w->col1, n, -(long)total);
      continue;
    }
    halved |= 1u << n;
    if (!human) {
      continue;
    }
    PopupMsgTokens tok;
    memset(&tok, 0, sizeof(tok));
    tok.number0 = total;
    tok.has_number0 = true;
    popup_chrome_ok(ai_popups, messages, "UPKEEP", &tok, "");
  }
  return halved;
}

/*
 * One colony of the FUN_3844_00f2 colony loop = the head of FUN_364b_0688
 * (raw 57224-57229) plus its production body. Shared by the EOT loop below and
 * the colony-screen Space cheat (FUN_2f2b_6372 2f2b:6950 -> FUN_364b_0688).
 */
void turn_run_one_colony_production_w(
  const ColonizeWorld* w,
  ColonizeColony* colony,
  int human_nation,
  ColonizeTurnResult* out,
  AiPopupState* ai_popups,
  const ColonizeMsgCatalog* messages,
  TurnColonyBeforeProduction before,
  void* before_user
) {
  ColonizeColonyPool* pool = w->colonies;
  const ColonizeWorldMap* map = w->map;
  ColonizeCol1Save* col1 = w->col1;
  EuropeScreen* europe = w->europe;
  ColonizeDosRng* rng = w->rng;
  /* port_bugs.md #256: DOS never carries an idle colonist — sweep any
   * job-less colonist (stale saves, non-UI admit paths) into work
   * before producing, so the head count always matches the workers. */
  colonies_auto_assign_idle(pool, colony->id);
  /* FUN_364b_0688 raw 57227: thunk_FUN_291f_09ce = FUN_364b_03f6, the
   * coastal battery, opens each colony's EOT — after the earlier slots'
   * moves (DOSBox independence 5->6: the Dutch fort fires on the crown
   * Man-O-War that parked beside it this turn). */
  (void)units_coastal_fort_fire_colony_w(w, colony->id, human_nation);
  /* FUN_364b_0688 raw 57228: FUN_281f_0c72 -> FUN_15eb_26e4 claim stamp,
   * then raw 57229: FUN_281f_0c22 -> FUN_15eb_3930 before the colony
   * produces (port_bugs.md #1080). */
  colonies_26e4_claim_stamp(w, colony);
  colonies_recompute_plots_w(w, colony->id);
  if (before) {
    before(before_user, colony);
  }
  /* Snapshot for the debug-log summary — production itself keeps the
   * NULL delta it has always had (a non-NULL one changes which branch
   * fills cargo_produced_mask). */
  int stock_before[COLONIZE_CARGO_COUNT];
  int hammers_before = colony->hammers;
  int project_before = colony->building_in_production;
  for (int c = 0; c < COLONIZE_CARGO_COUNT; ++c) {
    stock_before[c] = colony->stock[c];
  }
  turn_produce_one_colony(
    pool, colony, map, col1, europe, human_nation, out, NULL, ai_popups, messages, rng, w
  );
  turn_log_colony_production(
    pool, colony, col1, europe, stock_before, hammers_before, project_before
  );
}

void turn_run_colony_production_with_w(
  const ColonizeWorld* w,
  int human_nation,
  ColonizeTurnResult* out,
  AiPopupState* ai_popups,
  const ColonizeMsgCatalog* messages,
  TurnColonyBeforeProduction before,
  void* before_user
) {
  turn_run_colony_production_from_w(
    w, human_nation, out, ai_popups, messages, before, before_user, NULL
  );
}

void turn_run_colony_production_from_w(
  const ColonizeWorld* w,
  int human_nation,
  ColonizeTurnResult* out,
  AiPopupState* ai_popups,
  const ColonizeMsgCatalog* messages,
  TurnColonyBeforeProduction before,
  void* before_user,
  int* cursor
) {
  ColonizeColonyPool* pool = w->colonies;

  if (!pool) {
    if (cursor) {
      *cursor = -1;
    }
    return;
  }
  /* FUN_4962_0606 via FUN_3844_00f2 (raw 58374): a slot's scoped pass reads
   * the census its 00f2 took before 5e52 (turn_take_prof_census); an
   * unscoped pass (tests, tools) refreshes all four Euro nations here. */
  const int start = cursor ? *cursor : COLONIZE_COLONIES_MAX - 1;
  for (int n = 0; !turn_prod_only_set && start == COLONIZE_COLONIES_MAX - 1 &&
                  n < (int)COLONIZE_COL1_NATION_COUNT && n < 4; ++n) {
    turn_tally_professions_w(w, n, turn_prof_census[n]);
  }
  /* Upkeep is charged once per pass: a pass resumed after a colony's messages
   * (cursor) keeps the halved mask the fresh start set. */
  if (start == COLONIZE_COLONIES_MAX - 1) {
    (void)colonies_upkeep_set_halved(turn_charge_building_upkeep(w, ai_popups, messages));
  }
  /* FUN_3844_00f2 raw 58384 walks colony indices from count - 1 down. */
  for (int i = start; i >= 0 && i < COLONIZE_COLONIES_MAX; --i) {
    ColonizeColony* col = &pool->colonies[i];
    if (col->active && turn_prod_nation_in_scope(col->nation_id)) {
      turn_run_one_colony_production_w(
        w, col, human_nation, out, ai_popups, messages, before, before_user
      );
      /* FUN_364b_0688's colony messages (FUN_364b_0000) are blocking, and
       * "Zoom to colony." opens the screen at its tail (FUN_281f_0608), all
       * before the next colony's coastal battery fires. Yield so the player
       * answers this colony's batch (and takes its zoom) first. */
      if (cursor && col->nation_id == human_nation &&
          ai_popup_colony_has_pending(ai_popups, col->id)) {
        *cursor = i - 1;
        return;
      }
    }
  }
  if (cursor) {
    *cursor = -1;
  }
  (void)colonies_upkeep_set_halved(0u);
}

void turn_run_colony_production_w(
  const ColonizeWorld* w,
  int human_nation,
  ColonizeTurnResult* out,
  AiPopupState* ai_popups,
  const ColonizeMsgCatalog* messages
) {
  turn_run_colony_production_with_w(
    w, human_nation, out, ai_popups, messages, NULL, NULL
  );
}
