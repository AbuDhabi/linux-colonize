#include "core/ai_king.h"
#include "core/ai_euro.h"
#include "core/ai_euro_internal.h" /* ai_euro_improved_boycott_burden */
#include "core/founding_fathers.h"

#include "core/ai_diplo.h"
#include "core/ai_popup.h"
#include "core/colony.h"
#include "core/colony_production.h"
#include "core/dos_buggy.h"
#include "core/dos_rng.h"
#include "core/mods.h"
#include "core/popup_msg.h"
#include "core/reports.h"
#include "core/reports_names.h"
#include "platform/diagnostics.h"
#include "core/units.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Sections:
 *  - Reset, bell pool & bells-needed, per-father query predicates (founding_fathers_reset .. revere_should_auto_arm)
 *  - Candidate availability, century band & weighted category picks (ff_available_to .. founding_fathers_improved_pick)
 *  - WOI bell pool, debate popups & next-candidate bookkeeping (consume_woi_bell_pool .. ensure_next_candidate)
 *  - Per-father election effects & apply_effect dispatcher (effect_coronado_reveal .. apply_effect)
 *  - Election commit, popup results & per-turn tick (elect_commit .. try_elect)
 *
 * FF election (FUN_4345_0a22 / 0982 / 0342).
 * head.founding_father[i]: -1 unclaimed; 0..3 = owning European nation.
 * nation.founding_fathers[4]: bit i set when nation elected FF i.
 *
 * Effect authority: Colonization.pdf (FF ~pp. 83–94) + docs/fandom_col1994.md.
 * No invented treasury/crosses/tools fiction when the real rule is known.
 */

/*
 * port_bugs.md #933 — COL1 nation +0xc IS the live FF bell pool.
 * DOS-LITERAL FUN_4345_0a22 (raw 73341-73342): `*(iVar1+0xc) += param_2;
 * *(iVar1+0xe) += param_2;` then, on a successful elect, raw 73370:
 * `*(+0xc) = 0`. FUN_43f7_1a26 (raw 74738) zeroes +0xc at the declaration of
 * independence. +0xe is "bells this turn": FUN_3844_00f2 (raw 58382) zeroes it
 * before the per-colony loop, and nothing ever reads it back.
 * There is therefore no side table, no save-time stash and no reconstruction
 * heuristic: the pool is the save field.
 */

/*
 * port_bugs.md: the Congress debate is persistent in DOS — escaping the popup
 * re-presents it immediately with the SAME candidates, so the pseudorandom
 * slate cannot be rerolled by cancelling (or by waiting a turn: the old
 * code rolled a fresh slate on every enqueue). The rolled slate is kept
 * here until a candidate is actually chosen.
 */
static int s_ff_debate_slate[AI_POPUP_CHOICE_MAX];
static int s_ff_debate_slate_n;
static int s_ff_debate_slate_nation = -1;

void founding_fathers_reset(void) {
  s_ff_debate_slate_n = 0;
  s_ff_debate_slate_nation = -1;
}

unsigned founding_fathers_bells_pool(const ColonizeCol1Save* col1, int nation_id) {
  if (!col1 || nation_id < 0 || nation_id >= (int)COLONIZE_COL1_NATION_COUNT) {
    return 0u;
  }
  return (unsigned)col1->nation[nation_id].liberty_bells_pool;
}

/*
 * DOS-LITERAL FUN_4345_0a22 raw 73370 / FUN_43f7_1a26 raw 74738: the pool
 * word is set to zero outright (any surplus over the threshold is discarded).
 * The human's Europe mirror holds the same word, so both are cleared.
 */
void founding_fathers_reset_bells_pool(ColonizeTurnContext* ctx, int nation_id) {
  if (!ctx || !ctx->col1 || nation_id < 0 || nation_id >= (int)COLONIZE_COL1_NATION_COUNT) {
    return;
  }
  ctx->col1->nation[nation_id].liberty_bells_pool = 0;
  if (ctx->europe && nation_id == ctx->human_nation) {
    ctx->europe->liberty_bells_pool = 0;
  }
}

/* TB-58 fix: an election spends only the threshold; the surplus stays in the
 * pool (and the human's Europe mirror) toward the next Father. */
static void ff_spend_bells_pool(ColonizeTurnContext* ctx, int nation_id, unsigned needed) {
  uint16_t* pool = &ctx->col1->nation[nation_id].liberty_bells_pool;
  *pool = *pool > needed ? (uint16_t)(*pool - needed) : 0;
  if (ctx->europe && nation_id == ctx->human_nation) {
    ctx->europe->liberty_bells_pool = *pool;
  }
}


#define FF_BOLIVAR_SOL_BONUS 20
#define FF_LA_SALLE_STOCKADE_POP 3

unsigned founding_fathers_bells_needed(const ColonizeCol1Save* col1, int nation) {
  /*
   * FUN_4345_0982 — next liberty-bell threshold.
   * Human (control==0): base=(diff+3)*2; else AI: base=14-diff; then *8.
   * Year >1599/1649/1699/1749 each add +50%. Threshold (count+1)*base+1,
   * halved when count==0. WoI (0x5382&1): diff*0x5dc+2000.
   */
  if (!col1 || nation < 0 || nation >= (int)COLONIZE_COL1_NATION_COUNT) {
    return 40u;
  }
  const unsigned elected_count = col1->nation[nation].founding_father_count;
  if (col1->head.game_options.woi) {
    const unsigned diff = (unsigned)col1->head.difficulty;
    return diff * 0x5dcu + 2000u;
  }
  const int human = (nation < 4 && col1->player[nation].control == 0);
  const unsigned diff = (unsigned)col1->head.difficulty;
  unsigned base = human ? (diff + 3u) * 2u : (14u - diff);
  base *= 8u;
  const unsigned year = (unsigned)col1->head.year;
  if (year > 0x63fu) {
    base += base >> 1;
  }
  if (year > 0x671u) {
    base += base >> 1;
  }
  if (year > 0x6a3u) {
    base += base >> 1;
  }
  if (year > 0x6d5u) {
    base += base >> 1;
  }
  unsigned need = (elected_count + 1u) * base + 1u;
  if (elected_count == 0u) {
    need >>= 1;
  }
  return need;
}

int founding_fathers_bolivar_sol_bonus(const ColonizeCol1Save* col1, int nation) {
  /* FUN_15eb_0274: FF 0x12 + owner < 4 + player[owner].control == 0 → +20.
   * MOD_AI_IMPROVEMENTS #1894 (not DOS): an improved computer nation gets
   * the +20 too; DOS lets the AI elect Bolivar for nothing. */
  if (!col1 || nation < 0 || nation >= 4) {
    return 0;
  }
  if (col1->player[nation].control != 0 && !ai_euro_improved_nation(col1, -1, nation)) {
    return 0;
  }
  if (!founding_fathers_nation_has(col1, nation, FF_SIMON_BOLIVAR)) {
    return 0;
  }
  return FF_BOLIVAR_SOL_BONUS;
}

/*
 * DOS ownership test = FUN_15eb_3960 (reached as FUN_281f_07b4):
 *
 *   if (idx < 0) return 1;
 *   if (nation > 3) return 0;
 *   return *(byte *)((idx >> 3) + nation * 0x13c + -0x77f1) & (1 << (idx & 7));
 *
 * i.e. the per-nation bitmask and nothing else — the exact inverse of
 * ff_available_to, and the gate behind all ~90 effect call sites. The
 * head.founding_father[] array (DS:0x53a9) is written once by FUN_4345_0342
 * (`if (entry < 0) entry = nation`), filled with -1 at init, and never read
 * back anywhere in the binary. Smell audit #83: reading head equality here
 * granted effects to a nation that only happened to be the first claimer
 * (and, with zero-filled heads from bugs 288, to nation 0 wholesale) while
 * ff_available_to still listed the father as electable — a second election
 * re-ran apply_effect (Jones's Frigate twice, Magellan re-bump, Coronado
 * re-reveal). reports.c:717 reached the same conclusion from dutch-reports.SAV.
 */
bool founding_fathers_nation_has(const ColonizeCol1Save* col1, int nation, int ff_index) {
  if (!col1) {
    return false;
  }
  /* FUN_15eb_3960 raw 13837-13839: `if (param_2 < 0) return 1`, before the nation test. */
  if (ff_index < 0) {
    return true;
  }
  if (nation < 0 || nation >= (int)COLONIZE_COL1_NATION_COUNT ||
      ff_index >= (int)COLONIZE_COL1_FF_COUNT) {
    return false;
  }
  const uint8_t byte = col1->nation[nation].founding_fathers[ff_index / 8];
  return (byte & (uint8_t)(1u << (ff_index % 8))) != 0;
}

bool founding_fathers_brebeuf_missionaries_are_experts(
  const ColonizeCol1Save* col1,
  int nation
) {
  /*
   * docs/fandom_col1994.md Father Jean de Brebeuf — all missionaries function
   * as experts. Ownership via founding_fathers_nation_has (nation bitmask).
   * No elect crosses; ai_contact Jesuit-grade mid convert consumes the gate.
   */
  return founding_fathers_nation_has(col1, nation, FF_JEAN_DE_BREBEUF);
}

bool founding_fathers_sepulveda_convert_join_bonus(
  const ColonizeCol1Save* col1,
  int nation
) {
  /*
   * docs/fandom_col1994.md / PEDIA @FATHER23 — higher convert-join chance.
   * Wired: units_try_native_settlement_fallout FUN_5fef_31ea threshold +4.
   */
  return founding_fathers_nation_has(col1, nation, FF_JUAN_DE_SEPULVEDA);
}

bool founding_fathers_de_soto_lcr_always_positive(
  const ColonizeCol1Save* col1,
  int nation
) {
  /*
   * docs/fandom_col1994.md Hernando de Soto; decomp FUN_65dd_0004 FF index 7.
   * Ownership gate; resolve via units_resolve_lcr_rumour (thin positive-only).
   */
  return founding_fathers_nation_has(col1, nation, FF_HERNANDO_DE_SOTO);
}

bool founding_fathers_de_witt_allows_foreign_colony_trade(
  const ColonizeCol1Save* col1,
  int nation
) {
  /*
   * docs/fandom_col1994.md Jan de Witt — foreign-colony trade allowed.
   * Ownership gate; cargo via colonies_de_witt_transfer_* (no gold invent).
   */
  return founding_fathers_nation_has(col1, nation, FF_JAN_DE_WITT);
}

bool founding_fathers_cortes_guarantees_conquest_treasure(
  const ColonizeCol1Save* col1,
  int nation
) {
  /*
   * docs/fandom_col1994.md Hernan Cortes — conquered native settlements always
   * yield more treasure. Ownership gate; amount via units_conquest_treasure_gold
   * (FUN_5fef_31ea peel) when fallout gold_amount<=0.
   */
  return founding_fathers_nation_has(col1, nation, FF_HERNAN_CORTES);
}

bool founding_fathers_cortes_free_king_galleon(const ColonizeCol1Save* col1, int nation) {
  /*
   * docs/fandom_col1994.md Hernan Cortes — king's galleons transport treasure
   * free. GAME.TXT @KINGGALLEON3: Crown share = current tax rate (already
   * europe_cash_treasure); "for no extra charge" — do NOT invent KINGGALLEON2
   * non-Cortes royal-galleon extra %.
   * KINGGALLEON2 resolved 2026-08-27: FUN_5fef_1908 builds "KINGGALLEON"+"2"/"3"
   * at runtime (DS 0x1bed/0x1bfb/0x1bf9); non-Cortes share =
   * max((difficulty+10)*5, 2*tax) cap 90 — see units_king_galleon_share_pct.
   * Human-only: `units_king_galleon_offer_for_unit_w` (CHOICE,
   * DOS-shaped) is the sole caller — FUN_465b_0000 raw 75798 gates the whole
   * colony-arrival King-galleon/Cortes offer on the mover's nation being
   * human-controlled (`nation*0x34-0x543f == 0`), so AI never reaches it; an
   * AI-side "auto-cash via Cortes" stand-in (removed 2026-09-17,
   * units_cortes_cash_coastal_treasures) had no DOS counterpart and shorted
   * AI treasuries by the tax rate on coastal colonies for nothing — AI
   * treasure cash-in is the unconditional, untaxed FUN_521d_20e6 in-colony
   * band (units_ai_treasure_cash_in_colony). MOD_AI_IMPROVEMENTS #1984 (not
   * DOS): an improved nation pays the human's galleon cut (difficulty
   * mirrored) at a coastal colony.
   */
  return founding_fathers_nation_has(col1, nation, FF_HERNAN_CORTES);
}

bool founding_fathers_revere_should_auto_arm(
  const ColonizeCol1Save* col1,
  int nation,
  bool colony_has_soldier_defender,
  int muskets_stock
) {
  /* PEDIA: "When a colony with no standing soldiers is attacked, a colonist
   * automatically takes up any stockpiled muskets in defense of the colony."
   * Equip step matches colony arm path (UNITS_EQUIP_MUSKETS = 50). */
  if (!founding_fathers_nation_has(col1, nation, FF_PAUL_REVERE)) {
    return false;
  }
  if (colony_has_soldier_defender) {
    return false;
  }
  return muskets_stock >= UNITS_EQUIP_MUSKETS;
}

/*
 * There is deliberately no `founding_fathers_revere_auto_arm` any more.
 * DOS never ejects a real Soldier for Revere: FUN_5fef_1b0e's undefended-
 * colony arm (viceroy_unpacked.c 100417-100432) spawns the SAME phantom
 * defender it spawns without Revere, and the Father only overrides that
 * phantom's graphic (0x4b) and base combat (+1). The colonist stays at work,
 * the warehouse muskets are never debited (1b0e reads colony +0xb8 twice and
 * writes it never), and the phantom is deleted after the roll by
 * FUN_291f_0a06. See units_spawn_colony_temp_defender /
 * units_revere_defend_colony_tile in src/core/units.c — the gate above is
 * still the only piece of Revere that lives here.
 */

/*
 * Pocahontas elect: all native tension → content for this European nation.
 * DOS FUN_4345_0342 case 0x10 (raw 73093-73113) is TWO separate loops, not
 * one uniform zero:
 *   - 8 ColonizeCol1Indian records (0a42 selects DS:0x8d4e base): delta =
 *     -(alarm_by_player[nation]); when negative, routed through
 *     FUN_281f_0d6c -> FUN_4cc6_00f2 (ai_diplo_indian_alarm_delta) rather
 *     than stored directly, so the war/attack-confirmed bit clears and the
 *     tension-tier update runs exactly as any other alarm cooling would.
 *     (ai_diplo_indian_alarm_delta only halves POSITIVE deltas — see its own
 *     comment — so this negative reset always lands the field at exactly 0
 *     regardless of whether Pocahontas's own FF bit is already set, which it
 *     is here since elect_commit writes it before apply_effect runs.)
 *   - tribe_count ColonizeCol1Tribe records (0a4c selects DS:0x8d4a base,
 *     field +10 = alarm[nation]): unconditional hard zero, no delta call.
 */
static void effect_pocahontas_reset_alarm(ColonizeCol1Save* col1, int nation_id) {
  if (!col1 || nation_id < 0 || nation_id > 3) {
    return;
  }
  for (int ind = 0; ind < 8; ++ind) {
    const int old_v = (int)col1->indian[ind].alarm_by_player[nation_id];
    if (old_v > 0) {
      /* ai_diplo_indian_alarm_delta's `indian_nation` is the DOS player-slot
       * id (4..11), not the 0..7 record index — ai_diplo_indian_slot
       * subtracts 4 back off. */
      ai_diplo_indian_alarm_delta(col1, ind + 4, nation_id, -old_v);
    }
  }
  if (col1->tribe) {
    for (uint16_t i = 0; i < col1->head.tribe_count; ++i) {
      col1->tribe[i].alarm[nation_id].friction = 0;
      col1->tribe[i].alarm[nation_id].attacks = 0;
    }
  }
}

/*
 * DOS FUN_0000_9810 (reached as FUN_281f_07b4): can this NATION still elect
 * Father idx? The only test is that nation's own +7..+0xa bitfield.
 *
 * port_bugs.md ("fewer than one Founding Father per category"): this used to read
 * head.founding_father[idx] < 0, i.e. "nobody anywhere has him". Fathers are
 * not globally exclusive in DOS — every power runs its own Congress, and
 * head.founding_father[] is only a first-claimer record (FUN_4345_0342 writes
 * it once, `if (entry < 0) entry = nation`, and nothing ever reads it back as
 * a gate; reports.c had already noticed the same thing against
 * dutch-reports.SAV). Reading it as a lock deleted a candidate from the human's
 * slate every time an AI elected someone, which is exactly how categories went
 * missing.
 */
static bool ff_available_to(const ColonizeCol1Save* col1, int nation, int idx) {
  if (!col1 || idx < 0 || idx >= (int)COLONIZE_COL1_FF_COUNT) {
    return false;
  }
  if (nation < 0 || nation >= (int)COLONIZE_COL1_NATION_COUNT) {
    return false;
  }
  /* The one per-nation bitmask read (audit SC-4): "available" is exactly
   * "not already elected by this nation". */
  return !founding_fathers_nation_has(col1, nation, idx);
}

/*
 * NAMES.TXT @FATHERS columns: name, type (0=Trade … 4=Religious), then the
 * three century weights. FUN_75c2_1770 (raw 121229-121246) seeks "FATHERS"
 * (DS:0x229f) and fills 25 six-byte records at DS:-0x69ae: name word, type
 * byte at -0x69ac, weight bytes at -0x69ab..-0x69a9 (FUN_2a1f_088a per field).
 * FUN_4345_06d2 (raw 73213-73214, 73223-73224) compares the type as a char
 * and reads the byte at -0x69ab + band, the band coming from FUN_4345_005a
 * (raw 73201, via thunk_FUN_2a1f_0046). A missing row or field reads as
 * type -1 (no category) and weight 0, so that Father is never offered, as
 * colonies_job_school_tier answers 0 for a missing @JOB field.
 */
static int ff_names_number(int idx, int col, int miss) {
  if (idx < 0 || idx >= (int)COLONIZE_COL1_FF_COUNT) {
    return miss;
  }
  const char* field = reports_names_field("FATHERS", idx, col);
  char* end = NULL;
  const long v = field ? strtol(field, &end, 10) : 0;
  if (!field || end == field) {
    /* Once per row and column: the roll reads these every turn. */
    static uint8_t s_warned[COLONIZE_COL1_FF_COUNT];
    if (!(s_warned[idx] & (1u << col))) {
      s_warned[idx] |= (uint8_t)(1u << col);
      diag_warn("NAMES.TXT @FATHERS row %d column %d missing or not a number", idx, col);
    }
    return miss;
  }
  return (int)v;
}

/* ===== MOD_LATE_FATHERS: data/mods NAMES.TXT @MODFATHERS ===== */
/*
 * Not DOS (docs/settings.md "mods"). With the mod on, category and weights
 * come from @MODFATHERS when NAMES.TXT has a well-formed one. Its optional
 * first line `YEARS, y1, ..., yN` gives the band start years (ascending):
 * band 0 is before y1, band k is year >= yk, so each row carries N+1 weights.
 * Without a YEARS line the bands are DOS's (1600, 1700, three weights). A bad
 * YEARS line (not ascending, a year outside 1..9999) or any row with the
 * wrong weight count, a weight outside 0..255 or a category outside
 * 0..FF_CATEGORY_COUNT-1 leaves the whole section unused (@FATHERS, one
 * warning per NAMES.TXT load), never half of it. Off = @FATHERS below.
 */
#define FF_MOD_MAX_YEARS 15

/* The five @FATHERS categories FUN_4345_015a loops over (raw 72928). */
#define FF_CATEGORY_COUNT 5

static struct {
  bool parsed;
  bool ok;
  unsigned generation;
  int n_years;
  int years[FF_MOD_MAX_YEARS];
  int type[COLONIZE_COL1_FF_COUNT];
  uint8_t weight[COLONIZE_COL1_FF_COUNT][FF_MOD_MAX_YEARS + 1];
} s_ff_mod;
static int s_ff_mod_warnings;

/* A whole field as an integer; a trailing `; comment` is allowed. */
static bool ff_parse_int(const char* field, long* out) {
  if (!field) {
    return false;
  }
  char* end = NULL;
  const long v = strtol(field, &end, 10);
  if (end == field) {
    return false;
  }
  while (*end == ' ' || *end == '\t') {
    ++end;
  }
  if (*end != '\0' && *end != ';') {
    return false;
  }
  *out = v;
  return true;
}

static bool ff_mod_reject(const char* what, int row) {
  s_ff_mod_warnings++;
  diag_warn("NAMES.TXT @MODFATHERS %s (data row %d) unreadable; using @FATHERS", what, row);
  return false;
}

static bool ff_mod_parse(void) {
  long v = 0;
  int row0 = 0;
  s_ff_mod.n_years = 2;
  s_ff_mod.years[0] = 1600;
  s_ff_mod.years[1] = 1700;
  const char* first = reports_names_field("MODFATHERS", 0, 0);
  if (first && strncmp(first, "YEARS", 5) == 0 && strchr(" \t;", first[5])) {
    row0 = 1;
    int n = 0;
    for (int c = 1;; ++c) {
      const char* f = reports_names_field("MODFATHERS", 0, c);
      if (!f) {
        break;
      }
      if (n == FF_MOD_MAX_YEARS || !ff_parse_int(f, &v) || v < 1 || v > 9999 ||
          (n > 0 && v <= s_ff_mod.years[n - 1])) {
        return ff_mod_reject("YEARS line", 0);
      }
      s_ff_mod.years[n++] = (int)v;
      if (strchr(f, ';')) {
        break;
      }
    }
    if (n == 0) {
      return ff_mod_reject("YEARS line", 0);
    }
    s_ff_mod.n_years = n;
  }
  const int last = 2 + s_ff_mod.n_years;
  for (int i = 0; i < (int)COLONIZE_COL1_FF_COUNT; ++i) {
    const int row = row0 + i;
    bool comment = false;
    for (int c = 1; c <= last; ++c) {
      const char* f = reports_names_field("MODFATHERS", row, c);
      if (!ff_parse_int(f, &v) || (c == 1 && (v < 0 || v >= FF_CATEGORY_COUNT)) ||
          (c > 1 && (v < 0 || v > 255))) {
        return ff_mod_reject("Father row", row);
      }
      comment = strchr(f, ';') != NULL;
      if (c == 1) {
        s_ff_mod.type[i] = (int)v;
      } else {
        s_ff_mod.weight[i][c - 2] = (uint8_t)v; /* a byte, as in DOS; range checked above */
      }
    }
    if (!comment && reports_names_field("MODFATHERS", row, last + 1)) {
      return ff_mod_reject("Father row", row);
    }
  }
  return true;
}

/* True when the mod is on and NAMES.TXT has a well-formed @MODFATHERS. */
static bool ff_mod_active(void) {
  if (!mods_on(MOD_LATE_FATHERS) || !reports_names_has_section("MODFATHERS")) {
    return false;
  }
  const unsigned gen = reports_names_generation();
  if (!s_ff_mod.parsed || s_ff_mod.generation != gen) {
    s_ff_mod.parsed = true;
    s_ff_mod.generation = gen;
    s_ff_mod.ok = ff_mod_parse();
  }
  return s_ff_mod.ok;
}

#ifdef COLONIZE_TESTING
int founding_fathers_mod_warnings(void) {
  return s_ff_mod_warnings;
}
#endif
/* ===== end MOD_LATE_FATHERS parse ===== */

/* DOS stores the weight as a byte (FUN_2a1f_088a into -0x69ab + band). */
static int ff_stock_weight(int ff_index, int band) {
  if (band < 0 || band > 2) {
    return 0;
  }
  return (int)(uint8_t)ff_names_number(ff_index, 2 + band, 0);
}

int founding_fathers_category(int ff_index) {
  if (ff_mod_active()) {
    return ff_index >= 0 && ff_index < (int)COLONIZE_COL1_FF_COUNT ? s_ff_mod.type[ff_index] : -1;
  }
  const int v = ff_names_number(ff_index, 1, -1);
  return v < 0 ? -1 : (int)(int8_t)v;
}

int founding_fathers_century_weight(int ff_index, int band) {
  if (ff_mod_active()) {
    if (ff_index < 0 || ff_index >= (int)COLONIZE_COL1_FF_COUNT || band < 0 ||
        band > s_ff_mod.n_years) {
      return 0;
    }
    return s_ff_mod.weight[ff_index][band];
  }
  return ff_stock_weight(ff_index, band);
}

static unsigned ff_year(const ColonizeCol1Save* col1) {
  return col1 ? (unsigned)col1->head.year : 1600u;
}

/* FUN_4345_005a: century band for @FATHERS weight column. */
static int ff_century_band(const ColonizeCol1Save* col1) {
  const unsigned year = ff_year(col1);
  if (year <= 1599u) {
    return 0;
  }
  if (year <= 1699u) {
    return 1;
  }
  return 2;
}

/* @MODFATHERS band: how many YEARS boundaries this year has reached. */
static int ff_mod_band(const ColonizeCol1Save* col1) {
  const long year = (long)ff_year(col1);
  int band = 0;
  while (band < s_ff_mod.n_years && year >= s_ff_mod.years[band]) {
    band++;
  }
  return band;
}

/* Weight column for this year in the table founding_fathers_century_weight reads. */
static int ff_band(const ColonizeCol1Save* col1) {
  return ff_mod_active() ? ff_mod_band(col1) : ff_century_band(col1);
}

/*
 * MOD_LATE_FATHERS: a candidate locked in earlier (save, earlier band, stored
 * slate) must not join while the mod zeroes him: @MODFATHERS weight 0 in
 * this year's mod band where @FATHERS has a weight in this year's DOS band.
 * A stock zero (Minuit or Hudson after 1699) keeps DOS's rule: a locked-in
 * candidate stays. Mod off = never.
 */
static bool ff_mod_blocks(const ColonizeCol1Save* col1, int idx) {
  if (!ff_mod_active()) {
    return false;
  }
  return founding_fathers_century_weight(idx, ff_mod_band(col1)) == 0 &&
         ff_stock_weight(idx, ff_century_band(col1)) > 0;
}

/*
 * This century's @FATHERS weight for candidate `i`, or 0 when it is not an
 * eligible pick for `nation` at all (wrong category, or already elected).
 * The single predicate FUN_4345_0080 and FUN_4345_06d2 share (audit SC-43,
 * where it was spelled out four times).
 */
static int ff_eligible_weight(
  const ColonizeCol1Save* col1, int nation, int i, int type, int band
) {
  if (founding_fathers_category(i) != type || !ff_available_to(col1, nation, i)) {
    return 0;
  }
  return founding_fathers_century_weight(i, band);
}

/* FUN_4345_0080: count unclaimed FFs of type with non-zero weight this century. */
static int ff_count_eligible_of_type(const ColonizeCol1Save* col1, int nation, int type) {
  const int band = ff_band(col1);
  int count = 0;
  for (int i = 0; i < (int)COLONIZE_COL1_FF_COUNT; ++i) {
    if (ff_eligible_weight(col1, nation, i, type, band) > 0) {
      count++;
    }
  }
  return count;
}

/*
 * FUN_4345_06d2 weighted pick within one @FATHERS category (RNG(1, sum)).
 * Returns FF index or -1 when none eligible.
 */
static int ff_pick_weighted_of_type(
  const ColonizeCol1Save* col1,
  int nation,
  int type,
  ColonizeDosRng* rng
) {
  const int band = ff_band(col1);
  int total = 0;
  for (int i = 0; i < (int)COLONIZE_COL1_FF_COUNT; ++i) {
    total += ff_eligible_weight(col1, nation, i, type, band);
  }
  if (total <= 0) {
    return -1;
  }
  if (!rng) {
    /* Deterministic fallback when no RNG context (should not happen in tick). */
    for (int i = 0; i < (int)COLONIZE_COL1_FF_COUNT; ++i) {
      if (ff_eligible_weight(col1, nation, i, type, band) > 0) {
        return i;
      }
    }
    return -1;
  }
  int roll = dos_rng_range(rng, 1, total);
  for (int i = 0; i < (int)COLONIZE_COL1_FF_COUNT; ++i) {
    const int w = ff_eligible_weight(col1, nation, i, type, band);
    if (w <= 0) {
      continue;
    }
    roll -= w;
    if (roll < 1) {
      return i;
    }
  }
  return -1;
}

/* FUN_4345_015a: @FATHERS category with the most eligible unclaimed Fathers. */
static int ff_pick_strongest_category(const ColonizeCol1Save* col1, int nation) {
  if (col1->nation[nation].founding_father_count > 0x18) {
    return 5; /* raw 72923: all 25 elected */
  }
  int best_type = -1;
  int best_count = -1;
  for (int type = 0; type < 5; ++type) {
    const int n = ff_count_eligible_of_type(col1, nation, type);
    if (best_count <= n) { /* raw 72928: ties go to the later category */
      best_count = n;
      best_type = type;
    }
  }
  return best_type;
}

/*
 * MOD_AI_IMPROVEMENTS #1894 (not DOS): an improved nation sees the slate a
 * human's Congress debate shows (one weighted roll per category, the DOS
 * rolls FUN_4345_06d2 makes for every nation) and takes the row worth most
 * to it, where DOS keeps the roll of the category with the most Fathers left
 * (FUN_4345_015a) whatever he does: 26 of 48 all-AI nations had Henry Hudson
 * first with no Fur Trapper to double, and only 4-6 ever got Stuyvesant.
 * de Witt's foreign-colony trade is human-only (FUN_5f7a_020e), but the mod
 * gives an improved nation his intel on rival armies (#1981, 40); Bolivar's
 * +20 SoL is human-only too, and the mod extends it. Fugger counts the
 * trade his boycott lift frees (#1983); Hudson, de Brebeuf and Las Casas
 * count Fur Trappers, own missions or Converts. Cortes and Sepulveda rise for Spain, whose native-combat and
 * convert bonuses (units_combat.c, nation 2) they stack on, and Cortes for
 * each village the nation burned: Spain burned 48 of 56 villages in the
 * replays and no Spanish nation took Cortes. A tie keeps the earlier row, as
 * an idle human's Space does.
 */
/* Spain's DOS nation id (the native-combat and convert arms of units_combat.c). */
#define FF_SPAIN 2

int founding_fathers_improved_pick(const ColonizeTurnContext* ctx, int nation, const int slate[5]) {
  static const int base[COLONIZE_COL1_FF_COUNT] = {
    [FF_ADAM_SMITH] = 65, [FF_JAKOB_FUGGER] = 0, [FF_PETER_MINUIT] = 45,
    [FF_PETER_STUYVESANT] = 80, [FF_JAN_DE_WITT] = 40, [FF_FERDINAND_MAGELLAN] = 60,
    [FF_FRANCISCO_CORONADO] = 15, [FF_HERNANDO_DE_SOTO] = 65, [FF_HENRY_HUDSON] = 30,
    [FF_SIEUR_DE_LA_SALLE] = 50, [FF_HERNAN_CORTES] = 20, [FF_GEORGE_WASHINGTON] = 50,
    [FF_PAUL_REVERE] = 40, [FF_FRANCIS_DRAKE] = 20, [FF_JOHN_PAUL_JONES] = 70,
    [FF_THOMAS_JEFFERSON] = 100, [FF_POCAHONTAS] = 35, [FF_THOMAS_PAINE] = 55,
    [FF_SIMON_BOLIVAR] = 70, [FF_BENJAMIN_FRANKLIN] = 75, [FF_WILLIAM_BREWSTER] = 40,
    [FF_WILLIAM_PENN] = 75, [FF_JEAN_DE_BREBEUF] = 30, [FF_JUAN_DE_SEPULVEDA] = 30,
    [FF_BARTOLOME_DE_LAS_CASAS] = 10,
  };
  const ColonizeCol1Save* col1 = ctx ? ctx->col1 : NULL;
  if (!col1 || !slate || nation < 0 || nation >= (int)COLONIZE_COL1_NATION_COUNT) {
    return -1;
  }
  int trappers = 0;
  int converts = 0;
  for (int i = 0; ctx->colonies && i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (!c->active || c->nation_id != nation) {
      continue;
    }
    for (int k = 0; k < COLONIZE_COLONY_POP_MAX; ++k) {
      const ColonizeColonist* m = &c->colonists[k];
      trappers += m->active && m->field_job == COLONIZE_JOB_FUR_TRAPPER;
      converts += m->active && m->profession == UNITS_JOB_CONVERT;
    }
  }
  int missions = 0;
  for (int i = 0; col1->tribe && i < (int)col1->head.tribe_count; ++i) {
    const uint8_t m = col1->tribe[i].mission;
    missions += m != COL1_TRIBE_MISSION_NONE && (int)(m & COL1_TRIBE_MISSION_NATION_MASK) == nation;
  }
  int best = -1;
  int best_score = -1;
  for (int t = 0; t < 5; ++t) {
    const int i = slate[t];
    if (i < 0 || i >= (int)COLONIZE_COL1_FF_COUNT) {
      continue;
    }
    int score = base[i];
    if (i == FF_JAKOB_FUGGER) {
      /* #1983: one point per 50 gold his boycott lift saves, up to 95. */
      const long burden = ai_euro_improved_boycott_burden(ctx, nation) / 50;
      score = burden < 95 ? (int)burden : 95;
    } else if (i == FF_HENRY_HUDSON) {
      score += 10 * (trappers < 6 ? trappers : 6);
    } else if (i == FF_JEAN_DE_BREBEUF) {
      score += 5 * (missions < 8 ? missions : 8);
    } else if (i == FF_BARTOLOME_DE_LAS_CASAS) {
      score += 10 * (converts < 6 ? converts : 6);
    } else if (i == FF_HERNAN_CORTES) {
      const int burned = col1->nation[nation].villages_burned;
      score += (nation == FF_SPAIN ? 40 : 0) + 10 * (burned < 4 ? burned : 4);
    } else if (i == FF_JUAN_DE_SEPULVEDA && nation == FF_SPAIN) {
      score += 30;
    }
    if (score > best_score) {
      best = i;
      best_score = score;
    }
  }
  return best;
}

void founding_fathers_consume_woi_bell_pool(ColonizeTurnContext* ctx, int nation_id) {
  founding_fathers_reset_bells_pool(ctx, nation_id);
}

static int ff_debate_pending(const AiPopupState* p) {
  if (!p) {
    return 0;
  }
  if (p->open && p->current.tag == AI_POPUP_TAG_FF_CONGRESS &&
      p->current.kind == AI_POPUP_KIND_CHOICE) {
    return 1;
  }
  for (int i = 0; i < p->queue_count; ++i) {
    if (p->queue[i].tag == AI_POPUP_TAG_FF_CONGRESS &&
        p->queue[i].kind == AI_POPUP_KIND_CHOICE) {
      return 1;
    }
  }
  return 0;
}

/*
 * DOS Congress-debate option row (FUN_4345_06d2, OVL07_L0040 0xc72..0xcfb —
 * Ghidra drops the pushed string pointers, ndisasm recovers them):
 *
 *   buf[0] = 0
 *   281f_016e(buf, DS:0x9652 + ff*6)   @FATHERS name
 *   281f_0178(buf)                     strcat DS:0x50 = " "
 *   281f_011e(buf)                     strcat DS:0x5e = "("
 *   281f_016e(buf, DS:0x96e8 + type*2) @FOUNDING category word
 *   281f_0178(buf)                     " "
 *   281f_016e(buf, DS:0x2e88)          @MISC 103 = "Adviser"
 *   281f_0128(buf)                     strcat DS:0x60 = ")"
 *
 * i.e. "Adam Smith (Trade Adviser)". The DS word at 0x2e88 is @MISC index
 * (0x2e88 − 0x2dba)/2 = 103 under the pointer base in docs/popup_tag_ids.md.
 * Each live lookup returns reports.c's shared scratch buffer, so the parts
 * are copied out before they are composed.
 */
static void ff_debate_row_label(int idx, char* out, size_t out_size) {
  if (!out || out_size == 0) {
    return;
  }
  if (idx < 0 || idx >= (int)COLONIZE_COL1_FF_COUNT) {
    out[0] = '\0';
    return;
  }
  /* Piece buffers sized so the composed row (<= 62 bytes) always fits a 64-byte choice slot. */
  char name[32];
  char category[16];
  char adviser[12];
  snprintf(name, sizeof(name), "%s", reports_ff_display_name(idx));
  snprintf(category, sizeof(category), "%s", reports_ff_category_display_name(founding_fathers_category(idx)));
  snprintf(adviser, sizeof(adviser), "%s", reports_misc_display_word(103, ""));
  if (category[0] == '\0') {
    snprintf(out, out_size, "%s", name);
    return;
  }
  snprintf(out, out_size, "%s (%s %s)", name, category, adviser);
}

/* Enqueue the Congress debate CHOICE from the stored slate (dropping any
 * candidate elected elsewhere since). False when no usable slate remains. */
static bool ff_enqueue_debate_from_slate(
  ColonizeTurnContext* ctx,
  AiPopupState* popups,
  int nation_id
) {
  if (!ctx || !ctx->col1 || !popups || s_ff_debate_slate_nation != nation_id) {
    return false;
  }
  /* MOD_LATE_FATHERS: a slate holding a blocked Father is discarded and re-rolled. */
  for (int i = 0; i < s_ff_debate_slate_n; ++i) {
    if (ff_mod_blocks(ctx->col1, s_ff_debate_slate[i])) {
      s_ff_debate_slate_n = 0;
      s_ff_debate_slate_nation = -1;
      return false;
    }
  }
  char labels[AI_POPUP_CHOICE_MAX][AI_POPUP_CHOICE_LEN];
  const char* choice_ptrs[AI_POPUP_CHOICE_MAX];
  int ids[AI_POPUP_CHOICE_MAX];
  int n = 0;
  for (int i = 0; i < s_ff_debate_slate_n && n < AI_POPUP_CHOICE_MAX; ++i) {
    const int idx = s_ff_debate_slate[i];
    if (idx < 0 || idx >= (int)COLONIZE_COL1_FF_COUNT ||
        !ff_available_to(ctx->col1, nation_id, idx)) {
      continue;
    }
    ff_debate_row_label(idx, labels[n], sizeof(labels[n]));
    choice_ptrs[n] = labels[n];
    ids[n] = idx;
    n++;
  }
  if (n < 1) {
    s_ff_debate_slate_n = 0;
    s_ff_debate_slate_nation = -1;
    return false;
  }
  char body[AI_POPUP_BODY_LEN];
  popup_msg_fill(
    ctx->messages,
    "WHICHFREEDOM",
    NULL,
    /* Empty fallback (no DOS text in the binary); popup_msg_fill uses the
     * live section, including its @width=190, whenever assets load. */
    "",
    body,
    sizeof(body)
  );
  return ai_popup_enqueue_choice_ctx(
    popups, AI_POPUP_TAG_FF_CONGRESS, nation_id, -1, 1, NULL, body, choice_ptrs, ids, n
  );
}

/*
 * DOS FUN_4345_0a22 / 06d2: when next_founding_father < 0, open Congress debate
 * (one unclaimed candidate per @FATHERS type) or AI auto-pick into next.
 * Does not elect — elect waits until bells >= threshold with next locked in.
 */
static void ensure_next_candidate(ColonizeTurnContext* ctx, int nation_id) {
  if (!ctx || !ctx->col1 || nation_id < 0 || nation_id >= (int)COLONIZE_COL1_NATION_COUNT) {
    return;
  }
  ColonizeCol1Save* col1 = ctx->col1;
  /* FUN_4345_0a22 phase 2: Congress nominate only in peacetime. */
  if (col1->head.game_options.woi) {
    return;
  }
  ColonizeCol1Nation* nat = &col1->nation[nation_id];
  const int next = (int)nat->next_founding_father;
  if (next >= 0 && next < (int)COLONIZE_COL1_FF_COUNT &&
      ff_available_to(col1, nation_id, next) && !ff_mod_blocks(col1, next)) {
    return;
  }
  nat->next_founding_father = -1;

  if (nation_id == ctx->human_nation && ctx->ai_popups) {
    if (ff_debate_pending(ctx->ai_popups)) {
      return;
    }
    /* A slate already rolled (and escaped, or carried over) re-presents
     * verbatim — cancelling or waiting a turn must not reroll it. */
    if (ff_enqueue_debate_from_slate(ctx, ctx->ai_popups, nation_id)) {
      return;
    }
    int ids[AI_POPUP_CHOICE_MAX];
    int n = 0;
    for (int type = 0; type < 5 && n < AI_POPUP_CHOICE_MAX; ++type) {
      const int idx = ff_pick_weighted_of_type(col1, nation_id, type, ctx->rng);
      if (idx < 0) {
        continue;
      }
      ids[n] = idx;
      n++;
    }
    /* DOS FUN_4345_06d2 opens the debate whenever ANY category still has a
     * candidate (`local_4 != 0`) — a one-row Congress is a real DOS state, not
     * a reason to skip the ask and pick for the player. */
    if (n >= 1) {
      memcpy(s_ff_debate_slate, ids, sizeof(ids[0]) * (size_t)n);
      s_ff_debate_slate_n = n;
      s_ff_debate_slate_nation = nation_id;
      (void)ff_enqueue_debate_from_slate(ctx, ctx->ai_popups, nation_id);
    }
    return;
  }

  /* FUN_4345_06d2 raw 73195-73219: every category with a candidate rolls
   * (one 04d4 draw each) before 2a1f_001c = FUN_4345_015a picks which roll
   * the AI keeps (raw 73267). */
  int rolled[5];
  for (int type = 0; type < 5; ++type) {
    rolled[type] = ff_pick_weighted_of_type(col1, nation_id, type, ctx->rng);
  }
  if (nation_id == ctx->human_nation) {
    /* Headless human: the debate lists the rolls in category order and an
     * idle player's Space takes the first row (independence-seed-100
     * 000002: father 1). */
    for (int t = 0; t < 5; ++t) {
      if (rolled[t] >= 0) {
        nat->next_founding_father = (int16_t)rolled[t];
        return;
      }
    }
    return;
  }
  if (ai_euro_improved_nation(col1, ctx->human_nation, nation_id)) {
    const int pick = founding_fathers_improved_pick(ctx, nation_id, rolled);
    if (pick >= 0) {
      nat->next_founding_father = (int16_t)pick;
    }
    return;
  }
  const int type = ff_pick_strongest_category(col1, nation_id);
  if (type >= 0 && type < 5 && rolled[type] >= 0) {
    nat->next_founding_father = (int16_t)rolled[type];
  }
}

/*
 * Coronado: DOS FUN_4345_0342 case `param_2 == 6` (viceroy_unpacked.c
 * 73155-73159) sweeps EVERY colony on the board — the loop runs over
 * 0..colony_count (DS:0x539e) with no owner test — and calls FUN_13f1_00a6
 * (viceroy_unpacked.c 7096), the ±5 square reveal that also seeds
 * pop_on_map=1 / fort_on_map=0 on colonies inside it. Delegated to
 * colonies_reveal_all_for_nation so both call sites share the one sweep.
 */
static void effect_coronado_reveal(
  ColonizeWorldMap* map,
  ColonizeColonyPool* colonies,
  int nation_id
) {
  if (!map || !map->seen || !colonies) {
    return;
  }
  colonies_reveal_all_for_nation(map, colonies, nation_id);
}

/* La Salle: Stockade for every owned colony at pop >= 3 (FUN_4345_0342
 * case 9, raw 73084-73092: the elect sweep). */
static int effect_la_salle_stockades(ColonizeColonyPool* colonies, int nation_id) {
  if (!colonies) {
    return 0;
  }
  const int stock_idx = colonies_building_row(colonies, COLONY_BUILDING_STOCKADE);
  if (stock_idx < 0 || stock_idx >= COLONIZE_BUILDING_TYPES_MAX) {
    return 0;
  }
  int touched = 0;
  /* Pool bound (colonies_abandon leaves holes and shrinks colony_count). */
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    ColonizeColony* col = &colonies->colonies[i];
    if (!col->active || col->nation_id != nation_id) {
      continue;
    }
    if (col->population < FF_LA_SALLE_STOCKADE_POP) {
      continue;
    }
    if (!col->has_building[stock_idx]) {
      col->has_building[stock_idx] = true;
      touched++;
    }
  }
  return touched;
}

/*
 * Brebeuf elect: DOS FUN_4345_0342 case 0x16 (raw 73113-73121) sweeps every
 * village record (0a4c/DS:0x8d4a, tribe_count) and, where mission byte +5 is
 * present (>=0, i.e. not COL1_TRIBE_MISSION_NONE) and its low nibble equals
 * this nation, ORs in bit 0x10 (Jesuit-grade). Existing missions upgrade in
 * place at election; the ongoing per-establish gate
 * (founding_fathers_brebeuf_missionaries_are_experts, consumed by
 * ai_contact_is_jesuit_grade) is separately real — confirmed at the mission-
 * establish site itself, viceroy_overlays.c raw ~75863-75867:
 * `if (profession==0x18 (Jesuit) || FUN_1000_89a4(nation, 0x16) != 0)` sets
 * the +5 bit0x10, i.e. DOS tests FF 0x16 (Brebeuf) right there. Both sites
 * are real and independent; neither substitutes for the other.
 */
static void effect_brebeuf_grade_missions(ColonizeCol1Save* col1, int nation_id) {
  if (!col1 || !col1->tribe || nation_id < 0 || nation_id > 3) {
    return;
  }
  for (uint16_t i = 0; i < col1->head.tribe_count; ++i) {
    ColonizeCol1Tribe* t = &col1->tribe[i];
    if ((int8_t)t->mission < 0) {
      continue;
    }
    if ((int)(t->mission & COL1_TRIBE_MISSION_NATION_MASK) == nation_id) {
      t->mission |= COL1_TRIBE_MISSION_JESUIT_BIT;
    }
  }
}

/*
 * Admit-time La Salle grant (Join / birth admit). DOS FUN_15eb_1068 raw
 * 11311-11314: pop>2 && *(int*)0x35c==0 && FF 9 -> Stockade (FUN_15eb_1030)
 * on the admitted colony (DS:0x8542) only (port_bugs.md #1329). 0x35c is the
 * jobs-menu trial-admit flag (FUN_2f2b_348c raw 50590/50842); the port has
 * no trial admits, so the term needs no port.
 */
int founding_fathers_la_salle_check(
  ColonizeColonyPool* colonies,
  ColonizeColony* col,
  const ColonizeCol1Save* col1
) {
  if (!colonies || !col || !col1 ||
      !founding_fathers_nation_has(col1, col->nation_id, FF_SIEUR_DE_LA_SALLE)) {
    return 0;
  }
  const int stock_idx = colonies_building_row(colonies, COLONY_BUILDING_STOCKADE);
  if (stock_idx < 0 || stock_idx >= COLONIZE_BUILDING_TYPES_MAX ||
      col->population < FF_LA_SALLE_STOCKADE_POP || col->has_building[stock_idx]) {
    return 0;
  }
  col->has_building[stock_idx] = true;
  return 1;
}

/* Bolivar: SoL +20% is display-time via founding_fathers_bolivar_sol_bonus
 * (FUN_15eb_0274). Elect records FF only — no rebel_dividend mutation. */

/*
 * Brewster: no Petty Criminals / Indentured Servants in Europe recruit pool
 * or dock. (Pick-among-pool arrival lives in europe.c / units.c.)
 */
/*
 * DOS FUN_4345_0342 case 0x14 (raw 73160-73168): nation+2..+4 (recruit[3])
 * bytes 0x19 (Indentured Servant) / 0x1a (Petty Criminal) -> 0x1c, for
 * WHICHEVER nation elects Brewster -- no human gate. Keep the save-side
 * recruit[] live for every nation; the human EuropeScreen mirror is a
 * separate write (effect_brewster_filter_pool below).
 */
static void effect_brewster_filter_recruit(ColonizeCol1Save* col1, int nation_id) {
  if (!col1 || nation_id < 0 || nation_id >= 4) {
    return;
  }
  ColonizeCol1Nation* nat = &col1->nation[nation_id];
  for (int i = 0; i < 3; ++i) {
    if (nat->recruit[i] == 0x19 || nat->recruit[i] == 0x1a) {
      nat->recruit[i] = 0x1c;
    }
  }
}

static void effect_brewster_filter_pool(EuropeScreen* europe) {
  if (!europe) {
    return;
  }
  /* Pool substitution shared with the immigration tick (DOS 4345_0342 case
   * 0x14: servant/criminal slot bytes overwritten with 0x1c in place). */
  europe_apply_brewster(europe, 1);
  /* port_bugs.md #728: FUN_4345_0342 case 0x14 (raw 73160-73168) rewrites ONLY the
   * three recruit slots at nation*0x13c-0x77f6 (0x19/0x1a -> 0x1c). It does
   * not walk the docks, so colonists who already emigrated keep being
   * Indentured Servants / Petty Criminals. The dock sweep that used to sit
   * here was invented. */
}

/*
 * Las Casas: existing Indian converts → free colonists (profession only).
 * Cite: COLONIZE/PEDIA.TXT @FATHER24; docs/fandom_col1994.md Religious table.
 * Representation: NAMES @JOB Convert (27) / Free Colonists (19) — no separate
 * @UNIT; map units use Colonists type + convert profession.
 */
static int effect_las_casas_assimilate(
  ColonizeColonyPool* colonies,
  ColonizeUnitPool* units,
  EuropeScreen* europe,
  int nation_id
) {
  int touched = 0;
  if (nation_id < 0 || nation_id >= (int)COLONIZE_COL1_NATION_COUNT) {
    return 0;
  }

  /*
   * port_bugs.md #880 — Europe dock half.
   *
   * DOS FUN_4345_0342 case 0x18 (raw 73123-73151) walks EVERY unit record in
   * *(int*)0x539c; a colonist waiting in Europe is an ordinary unit record
   * there, so a Convert on the docks is assimilated like any other. The port
   * splits that state: the dock immigrant lives in EuropeDockImmigrant
   * (europe.h) with a mirror unit parked at (236,236)
   * (europe_spawn_dock_mirror_unit), and the mirror carries the dock's @JOB,
   * not the DOS 0x1c "no profession" byte. So the map-unit half below cannot
   * express the dock case and the dock is swept here, FIRST, so it owns its
   * own mirror before the map half sees it.
   *
   * Value written: the port's dock convention for a plain Free Colonist is
   * NAMES.TXT @JOB row 19 with the matching label (europe_dock.c:247-248,
   * europe_pool.c:326-329), NOT the 0x1c/28 that colony colonists and map
   * units use — europe_dock_mirror_unit_of pairs dock entry and
   * mirror by that same profession value, so both are rewritten together.
   *
   * Human gate: there is no per-nation EuropeScreen in the port
   * (docs/architecture.md), so like the Brewster pool mirror above this half
   * runs only for the nation that owns the screen; the caller passes NULL for
   * an AI elector.
   */
  if (europe) {
    const int dock_free_colonist = 19; /* EUROPE_POOL_JOB_FREE_COLONIST */
    for (int i = 0; i < europe->dock_count && i < EUROPE_DOCK_MAX; ++i) {
      EuropeDockImmigrant* d = &europe->dock[i];
      if (!d->present || d->profession != COLONIZE_PROF_CONVERT) {
        continue;
      }
      if (units) {
        /* Retarget this immigrant's mirror unit before the map half runs. */
        for (int u = 0; u < units_slot_end(units); ++u) {
          ColonizeUnit* mu = &units->units[u];
          if (!mu->active || mu->nation_id != nation_id || mu->x != 236 || mu->y != 236) {
            continue;
          }
          if (mu->profession != COLONIZE_PROF_CONVERT) {
            continue;
          }
          mu->profession = dock_free_colonist;
          break;
        }
      }
      d->profession = dock_free_colonist;
      snprintf(d->name, sizeof(d->name), "%s", reports_job_display_name(dock_free_colonist));
      touched++;
    }
  }

  if (colonies) {
    for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
      ColonizeColony* col = &colonies->colonies[i];
      if (!col->active || col->nation_id != nation_id) {
        continue;
      }
      for (int c = 0; c < col->colonist_count; ++c) {
        ColonizeColonist* person = &col->colonists[c];
        if (!person->active) {
          continue;
        }
        if (person->profession == COLONIZE_PROF_CONVERT) {
          person->profession = COLONIZE_PROF_FREE_COLONIST;
          touched++;
        }
      }
    }
  }

  if (units) {
    for (int i = 0; i < units_slot_end(units); ++i) {
      ColonizeUnit* u = &units->units[i];
      if (!u->active || u->nation_id != nation_id) {
        continue;
      }
      /*
       * DOS FUN_4345_0342 case 0x18 map-unit half (raw 73123-73125) gates on
       * THREE tests together: owner nibble (+0x3147 & 0xf) == nation,
       * unit TYPE byte (+0x3146) == 0 (the base "Colonists" @UNIT code —
       * an actual Indian Convert on the map is still type 0, just with
       * profession 0x1b; a Soldier/Dragoon/etc carrying profession 0x1b as
       * a former-Convert veteran is NOT touched), and profession (+0x315b)
       * == 0x1b. Without the type==0 gate this loop reassigned profession
       * on any unit kind that happened to carry job 27.
       */
      const ColonizeUnitType* ut = units_type(units, u->type_index);
      bool changed = false;
      if (u->profession == COLONIZE_PROF_CONVERT && units_type_is_colonist(ut)) {
        u->profession = COLONIZE_PROF_FREE_COLONIST;
        changed = true;
      }
      if (changed) {
        touched++;
      }
    }
  }
  return touched;
}

/*
 * John Paul Jones: free Frigate. Returns true on spawn.
 *
 * DOS FUN_4345_0342 case 0xe (raw 73093-73100):
 *   FUN_281f_095c(0x11, nation, nation - 0x18, nation - 0x18)  spawn a
 *   Frigate at x=y=232+n, the westbound lane FUN_48d3_0346 puts ships
 *   leaving Europe on (lane chain, port_bugs.md #489); then order (+0x314c)
 *   = 0, goto (+0x314d/e) = the nation's landfall tile (nation +0x32/+0x33),
 *   counter (+0x315a) = 0.
 * So the Frigate is already sailing to America and arrives by itself
 * (port_bugs.md #1328; #467 had read the lane as the Europe dock). Counter 0
 * at 232+n hops on the next 06ba tick exactly like a 1-turn departure, so
 * the human's hull goes into Bound with voyage 1. Any other nation gets the
 * DOS hull itself on 232+n, which ai_euro_europe_lane_tick hops to 228+n /
 * 224+n and places off the landfall goto like any departing AI ship.
 */
static bool effect_jones_frigate(
  ColonizeCol1Save* col1,
  ColonizeUnitPool* units,
  EuropeScreen* europe,
  int nation_id
) {
  if (!units || nation_id < 0 || nation_id > 3) {
    return false;
  }
  /* DOS-LITERAL FUN_4345_0342 case 0xe (raw 73044ff): `095c(0x11, ...)` —
   * type 0x11 (Frigate) and nothing else. The Man-O-War fallback that used to
   * sit here was invented (port_bugs.md #876); with no Frigate row there is no
   * effect. */
  const int ship_ty = units_kind_type_index(units, UNITS_KIND_FRIGATE);
  if (ship_ty < 0) {
    return false;
  }
  if (!units_spawn_room(units, nation_id)) {
    return false;
  }
  if (europe) {
    const ColonizeUnitType* ty = units_type(units, ship_ty);
    return europe_bound_push(europe, ship_ty, ty && ty->name[0] ? ty->name : "", 1);
  }
  /* 095c(0x11, n, n - 0x18, n - 0x18): x = y = 232+n as a byte. */
  const int lane = 232 + nation_id;
  const int sid = units_spawn_allow_stack_nation(units, ship_ty, lane, lane, nation_id);
  ColonizeUnit* ship = units_get(units, sid);
  if (!ship) {
    return false;
  }
  units_set_nation(ship, nation_id);
  ship->orders = UNITS_ORDER_NONE; /* +0x314c = 0 */
  if (col1) {
    /* +0x314d/e = nation +0x32/+0x33 (-0x77c6/-0x77c5). */
    ship->goto_x = col1->nation[nation_id].return_from_europe_x;
    ship->goto_y = col1->nation[nation_id].return_from_europe_y;
  }
  ship->col1_counter16 = 0; /* +0x315a */
  return true;
}

/*
 * Apply manual/wiki FF effect. Prefer real gates/hooks; PARK when missing —
 * never invent gold/crosses/tools as a substitute power.
 */
static void apply_effect(
  ColonizeTurnContext* ctx,
  ColonizeCol1Save* col1,
  ColonizeCol1Nation* nat,
  EuropeScreen* europe,
  int nation_id,
  int human_nation,
  int ff_index
) {
  ColonizeWorldMap* map = ctx ? ctx->map : NULL;
  ColonizeColonyPool* colonies = ctx ? ctx->colonies : NULL;
  ColonizeUnitPool* units = ctx ? ctx->units : NULL;
  (void)nat;

  switch (ff_index) {
    case FF_ADAM_SMITH:
      /* Manual/wiki: unlock factory-tier + 1.5× factory throughput.
       * Gate already via game_nation_has_ff → ColoniesBuildableOpts.has_adam_smith;
       * factory 6→9 in colony_production. No elect treasury fiction. */
      break;
    case FF_JAKOB_FUGGER:
      /*
       * Manual/wiki: clear all Europe boycotts (no back taxes).
       *
       * nation+0x20 is the authoritative word every trade path now reads
       * (europe_cargo_boycotted_ex, smell audit G6); europe->boycott_bitmap is
       * only the Europe-screen render mirror, so drop it too for the human —
       * same pair europe_buyback_boycott clears, and it keeps the market strip
       * from painting red rows for one frame after the elect.
       */
      nat->boycott_bitmap = 0;
      if (nation_id == human_nation) {
        if (europe) {
          europe->boycott_bitmap = 0;
        }
        /* No DOS write ties the king's tax-refuse latch (AI_KING_BOYCOTT_BYTE,
         * an OpenCol-only bit) to Fugger's elect case — FUN_4345_0342 case 1
         * (raw 73079-73081) only ever zeroes nation+0x20. The latch
         * self-clears next king tick via ai_king_sync_boycott_refuse once it
         * observes boycott_bitmap==0 (ai_king.c), so an explicit clear here
         * would only race that, not port real behaviour. */
      }
      break;
    case FF_PETER_MINUIT:
      /* Manual/wiki: Indians no longer demand payment for land.
       * Decomp FUN_4cc6_07c2 zeros land-buy gold when FF 2 owned.
       * Wired via founding_fathers_nation_has → colonies_indian_land_purchase_gold
       * / colonies_found_with_indian_land (**Done**). */
      break;
    case FF_PETER_STUYVESANT:
      /* Manual/wiki: unlock Custom House — gated via has_peter_stuyvesant.
       * Auto-sell: europe_custom_house_autosell from turn_produce (FUN_364b_0688
       * stock>99 leave 50; FUN_364b_0636 denylist). */
      break;
    case FF_JAN_DE_WITT:
      /* docs/fandom_col1994.md: trade with foreign colonies; FA more revealing.
       * Ownership gate: founding_fathers_de_witt_allows_foreign_colony_trade.
       * FA detailed strength gate: reports.c:3184 tests the per-nation bitmask
     * via reports_ff_owned_by_nation(&nation[human], DE_WITT) (or the
     * show-entire-map cheat) — head.founding_father[] is the first-claimer
     * stamp only, never an ownership read (audit #82/#83 unification).
       * Cargo: colonies_de_witt_transfer_* (colony_goods.c; stock only, no
       * gold invent). */
      break;
    case FF_FERDINAND_MAGELLAN:
      /* Manual/wiki: all naval vessels +1 movement (permanent). DOS
       * FUN_4345_0342 (raw 73044-73160) has no `param_2 == 5` case — electing
       * Magellan bumps nothing by itself. The ongoing per-turn refresh
       * (turn_refresh_moves_for_nation, turn.c) is the only real site; the
       * one-shot elect-time bump here was a fandom-sourced invention and is
       * removed (matches the Franklin/de Soto pattern above).
       *
       * Representation only: DOS keeps MP *spent* and reads the allotment live
       * (FUN_1427_065a, +3 for ship types 0x0d..0x12 once bit 5 is set), so a
       * nation electing Magellan in its 00f2 colony loop moves its ships one
       * tile further that very turn (DOSBox 1534: a French caravel spent 15).
       * The port stores MP remaining, refreshed before the election. */
      if (units) {
        for (int i = 0; i < units_slot_end(units); ++i) {
          ColonizeUnit* u = &units->units[i];
          if (u->active && u->nation_id == nation_id && units_is_sea(units, u->id)) {
            u->moves += UNITS_MP_PER_TILE;
          }
        }
      }
      break;
    case FF_FRANCISCO_CORONADO:
      /* Manual/wiki: "all existing colonies and the area around them become
       * visible" — DOS FUN_4345_0342 case 6 (viceroy_unpacked.c 73155-73159):
       * ±5 sweep (FUN_13f1_00a6) around EVERY colony, foreign ones included. */
      effect_coronado_reveal(map, colonies, nation_id);
      break;
    case FF_HERNANDO_DE_SOTO:
      /* PEDIA @FATHER7: LCR always positive + extended sight. Both halves are
       * ONGOING, not elect-time: FUN_4345_0342 (viceroy_unpacked.c
       * 73044-73160) has no `param_2 == 7` case at all, so electing de Soto
       * reveals nothing by itself.
       *   Sight: FUN_13f1_02f8 (viceroy_unpacked.c, units_sight_radius) gives
       *   every non-ship unit radius 2 while owned — each subsequent unit
       *   reveal picks it up (13f1:0321).
       *   LCR: units_resolve_lcr_rumour ← FUN_65dd_0004 (full port, reroll
       *   loop at 65dd:00a6 on FF bit 7). */
      break;
    case FF_HENRY_HUDSON:
      /* Manual/wiki: fur trapper output +100% — applied in turn harvest
       * when founding_fathers_nation_has(..., FF_HENRY_HUDSON). */
      break;
    case FF_SIEUR_DE_LA_SALLE:
      /* FUN_4345_0342 case 9 (raw 73084-73092): Stockade for every owned
       * colony at pop >= 3; later colonies get it at admit time
       * (founding_fathers_la_salle_check). */
      (void)effect_la_salle_stockades(colonies, nation_id);
      break;
    case FF_HERNAN_CORTES:
      /* API ready (docs/fandom_col1994.md Hernan Cortes; Colonization.pdf FF):
       * founding_fathers_cortes_guarantees_conquest_treasure +
       * units_conquest_treasure_gold (FUN_5fef_31ea peel) +
       * units_spawn_treasure_train; free king-galleon via
       * founding_fathers_cortes_free_king_galleon. Fallout wired from
       * units_resolve_land_combat_ff when fallout context set. rich_capital
       * (-0xcc) ← tribe.state.capital. */
      break;
    case FF_GEORGE_WASHINGTON:
      /* PEDIA/wiki: non-veteran soldiers/dragoons who win combat always upgrade.
       * Ownership bit; promote-on-win in units_resolve_land_combat_ff.
       * AI/contact path: units_resolve_land_combat passes g_units_ff_col1
       * (units_set_ff_col1 from turn_refresh_moves_for_nation). */
      break;
    case FF_PAUL_REVERE:
      /* PEDIA/wiki: colony with no soldiers auto-arms from musket stock when
       * attacked. Ownership bit only; the gate is
       * founding_fathers_revere_should_auto_arm and it merely upgrades the
       * phantom militia defender units_try_move already spawns when FF col1
       * context is set (turn_refresh_moves_for_nation → units_set_ff_col1).
       * The stock is a threshold, not a cost — DOS never spends it. */
      break;
    case FF_FRANCIS_DRAKE:
      /* PEDIA/wiki: Privateer combat strength +50%.
       * Ownership bit; multiplier in combat_unit_base_x8 (*3/2); callers
       * pass col1 in the world. */
      break;
    case FF_JOHN_PAUL_JONES:
      /* Manual/wiki: free Frigate. No gold fallback. */
      (void)effect_jones_frigate(col1, units, europe, nation_id);
      break;
    case FF_THOMAS_JEFFERSON:
      /* Wiki: liberty bell production of statesmen +50%.
       * Ownership bit; applied in colony_prod_colony_bells_ff via turn nation ticks. */
      break;
    case FF_POCAHONTAS:
      /* Wiki/fandom: all native tension → content; Indian alarm half as fast.
       * Elect: zero this nation's tribe friction/attacks + alarm_by_player.
       * Half-rate ongoing growth: ai_diplo_indian_alarm_delta, which halves
       * inside the delta exactly as DOS FUN_4cc6_00f2 does (viceroy
       * 80844-80850). (The old pre-call ai_contact_alarm_bump_amount helper
       * went with its last caller, smell #72.) */
      effect_pocahontas_reset_alarm(col1, nation_id);
      break;
    case FF_THOMAS_PAINE:
      /* Wiki: liberty bell production in all colonies + current tax rate %.
       * Ownership bit; applied in colony_prod_colony_bells_ff via turn nation ticks. */
      break;
    case FF_SIMON_BOLIVAR:
      /* FUN_15eb_0274: SoL +20% on every read while owned (human) — display-
       * time via founding_fathers_bolivar_sol_bonus, no storage bump there.
       * DOS FUN_4345_0342 case 0x12 (raw 73101-73108) is a SEPARATE elect
       * write: nation<4 && human-controlled (nation*0x34+0x543f)=='\0' ->
       * rebel_sentiment_report (DS:0x53d0) += 20, clamp <=100. Both are real
       * and additive (this is a global report field, not per-nation SoL). */
      if (col1 && nation_id >= 0 && nation_id < 4 &&
          col1->player[nation_id].control == 0) {
        int v = (int)col1->head.rebel_sentiment_report + 20;
        if (v > 100) {
          v = 100;
        }
        col1->head.rebel_sentiment_report = (int16_t)v;
      }
      break;
    case FF_BENJAMIN_FRANKLIN:
      /* docs/fandom_col1994.md: king's European wars no longer affect NW
       * relations; Europeans in the New World always offer peace.
       * DOS FUN_4345_0342 (raw 73044-73160) has no `param_2 == 19` case at
       * all — the elect-time make_peace sweep was a fandom-sourced
       * invention and is removed. Ongoing: DOS reads FF 0x13 at eight sites
       * only, @KINGNEWWAR FUN_38fd_5930 (raw 68336, ai_king_war.c) and the
       * FUN_5bfb_153e negotiation (raw 97524-98422, ai_diplo.c); no declare /
       * war-hit gate (#472) and nothing in the Foreign Affairs report. */
      break;
    case FF_WILLIAM_BREWSTER:
      /* PEDIA @FATHER20: no criminals/servants on docks + recruit pool.
       * DOS FUN_4345_0342 case 0x14 (raw 73160-73168) rewrites the
       * ELECTING nation's own recruit[3] bytes (0x19/0x1a -> 0x1c) with no
       * human gate — real for AI electors too. effect_brewster_filter_recruit
       * ports that for any nation_id. The human EuropeScreen (dock/pool
       * mirror + @RECRUITCHOOSE pick, europe_tick_immigration_pressure()==2
       * + units_brewster_enqueue_pick) is a separate, human-only UI model —
       * no per-nation EuropeScreen exists (docs/architecture.md) — so that
       * mirror still applies only when nation_id == human_nation. */
      effect_brewster_filter_recruit(col1, nation_id);
      if (nation_id == human_nation) {
        effect_brewster_filter_pool(europe);
      }
      break;
    case FF_WILLIAM_PENN:
      /* Wiki: cross production in all colonies +50%.
       * Ownership bit; applied in colony_prod_colony_crosses_ff via turn nation ticks. */
      break;
    case FF_JEAN_DE_BREBEUF:
      /* docs/fandom_col1994.md: all missionaries function as experts.
       * DOS FUN_4345_0342 case 0x16: elect-time sweep upgrades every
       * existing mission of this nation to Jesuit-grade (bit 0x10) —
       * effect_brebeuf_grade_missions. Ongoing gate (real, confirmed at the
       * mission-establish site, see that function's comment):
       * founding_fathers_brebeuf_missionaries_are_experts → ai_contact
       * Jesuit-grade mid convert for plain Missionary. */
      effect_brebeuf_grade_missions(col1, nation_id);
      break;
    case FF_JUAN_DE_SEPULVEDA:
      /* PEDIA @FATHER23 / fandom: higher chance subjugated Indians convert/join.
       * Ownership gate + FUN_5fef_31ea peel in units_try_native_settlement_fallout
       * (threshold +4). Missionary convert pulse is a different path. */
      break;
    case FF_BARTOLOME_DE_LAS_CASAS:
      /* PEDIA @FATHER24 / fandom_col1994.md: existing Indian converts
       * assimilate as free colonists. Elect: profession Convert→Free
       * Colonist on owned colony colonists + map units, once at elect. No
       * ownership tick: original_saves/colony-prod-tests COLONY00 -> COLONY01
       * keep the Dutch Converts under Las Casas. No gold/crosses. */
      (void)effect_las_casas_assimilate(
        colonies, units, nation_id == human_nation ? europe : NULL, nation_id
      );
      break;
    default:
      break;
  }
}

/* Returns true if a founding father was elected for this nation. */
static bool elect_commit(
  ColonizeTurnContext* ctx,
  int nation_id,
  int idx
) {
  if (!ctx || !ctx->col1 || idx < 0 || idx >= (int)COLONIZE_COL1_FF_COUNT) {
    return false;
  }
  if (!ff_available_to(ctx->col1, nation_id, idx)) {
    return false;
  }
  ColonizeCol1Save* col1 = ctx->col1;
  ColonizeCol1Nation* nat = &col1->nation[nation_id];
  /* Threshold of this election, read before the count bump below. */
  const unsigned needed = founding_fathers_bells_needed(col1, nation_id);
  /* Write-once first-claimer record: DOS FUN_4345_0342 does `if (entry < 0)
   * entry = nation` (verified vs dutch-reports.SAV); smell audit #82. The
   * per-nation bitmask below is the real ownership. */
  if (col1->head.founding_father[idx] < 0) {
    col1->head.founding_father[idx] = (int8_t)nation_id;
  }
  nat->founding_fathers[idx / 8] |= (uint8_t)(1u << (idx % 8));
  if (nat->founding_father_count < 65535u) {
    nat->founding_father_count++;
  }
  /* DOS FUN_4345_0342: after elect, next_founding_father = -1 (re-debate). */
  nat->next_founding_father = -1;

  /* FUN_4345_0342 raw 73064-73075: @FREEDOM (then the 0f74 Congress page and
   * the pedia) is shown before the effects run (port_bugs.md #1702). */
  if (ctx->ai_popups && nation_id == ctx->human_nation) {
    char body[AI_POPUP_BODY_LEN];
    PopupMsgTokens tok;
    memset(&tok, 0, sizeof(tok));
    /* Audit SC-3: the player-visible @FREEDOM popup used the hardcoded
     * English name while every other FF string went through NAMES.TXT.
     * Copied out: reports_ff_display_name hands back a shared scratch
     * buffer, and `tok` outlives this statement. */
    char ff_name[48];
    snprintf(ff_name, sizeof(ff_name), "%s", reports_ff_display_name(idx));
    tok.string0 = ff_name;
    /* FUN_4345_0342 raw 73071: %STRING1 = FUN_281f_09a4(nation) —
     * "Spanish Founding Fathers", "Rebel" after the declaration. */
    tok.string1 = reports_nation_adjective_woi(ctx->col1, nation_id);
    popup_msg_fill(
      ctx->messages,
      "FREEDOM",
      &tok,
      "",
      body,
      sizeof(body)
    );
    /* nation_b carries the elected FF index so the shell can chain the
     * Continental Congress page 2 + Colonizopedia entry after the OK
     * (game_apply_ai_popup_result). payload -1 = announce, not debate. */
    (void)ai_popup_enqueue_ok_ctx(
      ctx->ai_popups,
      AI_POPUP_TAG_FF_CONGRESS,
      nation_id,
      idx,
      -1, /* payload -1: announce OK, not debate apply */
      NULL,
      body
    );
  }
  EuropeScreen* europe = (nation_id == ctx->human_nation) ? ctx->europe : NULL;
  apply_effect(ctx, col1, nat, europe, nation_id, ctx->human_nation, idx);

  diag_info(
    "FF nation %d elected #%d %s (count=%u)",
    nation_id, idx, reports_ff_display_name(idx), (unsigned)nat->founding_father_count
  );
  /* TB-58: DOS zeroes the pool (FUN_4345_0a22 raw 73370), discarding the
   * surplus over the threshold. The declaration-time zero stays in both modes. */
  if (dos_buggy_behavior()) {
    founding_fathers_reset_bells_pool(ctx, nation_id);
  } else {
    ff_spend_bells_pool(ctx, nation_id, needed);
  }

  return true;
}

/* Returns true if a founding father was elected. */
bool founding_fathers_try_elect(ColonizeTurnContext* ctx, int nation_id) {
  if (!ctx || !ctx->col1 || nation_id < 0 || nation_id >= (int)COLONIZE_COL1_NATION_COUNT) {
    return false;
  }

  ColonizeCol1Save* col1 = ctx->col1;
  ColonizeCol1Nation* nat = &col1->nation[nation_id];

  /*
   * DOS-LITERAL FUN_4345_0a22 (asm 4345:0a3c-0a4f): every call (one per
   * colony) debates while next < 0, pool 0 or not (port_bugs.md #1701;
   * DOSBox 1538->1539: Dutch pool 0, next -1 -> 06d2 -> next 22), then
   * elects when the pool reaches the threshold and next >= 0.
   */
  const unsigned pool = founding_fathers_bells_pool(col1, nation_id);

  /* Peacetime only — WoI bell spend runs from turn.c (ai_king hook). */
  if (col1->head.game_options.woi) {
    return false;
  }

  ensure_next_candidate(ctx, nation_id);

  const unsigned needed = founding_fathers_bells_needed(col1, nation_id);
  if (pool < needed) {
    return false;
  }

  const int idx = (int)nat->next_founding_father;
  if (idx < 0 || idx >= (int)COLONIZE_COL1_FF_COUNT ||
      !ff_available_to(col1, nation_id, idx)) {
    /* Waiting on the human's debate CHOICE (DOS asks synchronously). */
    if (nation_id == ctx->human_nation && ctx->ai_popups && ff_debate_pending(ctx->ai_popups)) {
      return false;
    }
    /* No candidate left: FUN_4345_0a22 (asm 4345:0aad-0aef) still zeroes
     * +0xc at the threshold (port_bugs.md #1700); TB-58 as in elect_commit. */
    if (dos_buggy_behavior()) {
      founding_fathers_reset_bells_pool(ctx, nation_id);
    } else {
      ff_spend_bells_pool(ctx, nation_id, needed);
    }
    return false;
  }
  return elect_commit(ctx, nation_id, idx);
}

void founding_fathers_apply_popup_result(ColonizeTurnContext* ctx, AiPopupState* popups) {
  if (!ctx || !popups || !popups->has_result) {
    return;
  }
  if (popups->result_tag != AI_POPUP_TAG_FF_CONGRESS) {
    return;
  }
  if (popups->result_cancelled) {
    /* DOS: escaping the debate re-presents it at once, same candidates —
     * the choice is persistent and cannot be rerolled (port_bugs.md). */
    if (popups->result_payload > 0) {
      const int nation =
        popups->result_nation_a >= 0 ? popups->result_nation_a : ctx->human_nation;
      (void)ff_enqueue_debate_from_slate(ctx, popups, nation);
    }
    return;
  }
  /* Peacetime only — Congress debate is gated in ensure_next_candidate. */
  if (ctx->col1 && ctx->col1->head.game_options.woi) {
    return;
  }
  /* Debate CHOICE stores payload >0. Announce OK uses -1. */
  if (popups->result_payload <= 0) {
    return;
  }
  const int idx = popups->result_choice_id;
  const int nation = popups->result_nation_a >= 0 ? popups->result_nation_a : ctx->human_nation;
  if (!ctx->col1 || nation < 0 || nation >= (int)COLONIZE_COL1_NATION_COUNT) {
    return;
  }
  if (idx < 0 || idx >= (int)COLONIZE_COL1_FF_COUNT ||
      !ff_available_to(ctx->col1, nation, idx)) {
    return;
  }
  /* Lock candidate first (choose → accumulate → join). Elect if already funded. */
  ColonizeCol1Nation* nat = &ctx->col1->nation[nation];
  nat->next_founding_father = (int16_t)idx;
  /* Debate answered — the persistent slate is spent. */
  s_ff_debate_slate_n = 0;
  s_ff_debate_slate_nation = -1;
  const unsigned needed = founding_fathers_bells_needed(ctx->col1, nation);
  const unsigned pool = founding_fathers_bells_pool(ctx->col1, nation);
  if (pool >= needed) {
    (void)elect_commit(ctx, nation, idx);
  }
}

