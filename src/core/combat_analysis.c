#include "core/combat_analysis.h"

#include <stdio.h>
#include <string.h>

#include "core/colony.h"
#include "core/reports.h"
#include "core/reports_names.h"
#include "core/ui_colors.h"
#include "core/unit_chrome.h"
#include "platform/diagnostics.h"

static ColonizeCombatAnalysisPresenter g_combat_analysis_presenter = NULL;
static void* g_combat_analysis_presenter_user = NULL;

void combat_analysis_set_presenter(ColonizeCombatAnalysisPresenter fn, void* user) {
  g_combat_analysis_presenter = fn;
  g_combat_analysis_presenter_user = user;
}

void combat_analysis_present_if_hooked(const ColonizeCombatEngagement* eng) {
  if (g_combat_analysis_presenter && eng) {
    g_combat_analysis_presenter(eng, g_combat_analysis_presenter_user);
  }
}

void combat_analysis_close(CombatAnalysisDialog* dlg) {
  if (!dlg) {
    return;
  }
  dlg->open = false;
  dlg->arm_input = 0;
  dlg->atk_line_count = 0;
  dlg->def_line_count = 0;
  memset(&dlg->atk_chrome, 0, sizeof(dlg->atk_chrome));
  memset(&dlg->def_chrome, 0, sizeof(dlg->def_chrome));
  dlg->atk_chrome.sprite = -1;
  dlg->def_chrome.sprite = -1;
}

bool combat_analysis_should_show(
  const ColonizeCol1Save* col1,
  int atk_nation,
  int def_nation,
  int human_nation
) {
  if (!col1 || !col1->head.game_options.combat_analysis) {
    return false;
  }
  /* Human side: player.control==0, or matches human_nation. */
  const int atk_human =
    (atk_nation >= 0 && atk_nation <= 3 && col1->player[atk_nation].control == 0) ||
    (human_nation >= 0 && atk_nation == human_nation);
  const int def_human =
    (def_nation >= 0 && def_nation <= 3 && col1->player[def_nation].control == 0) ||
    (human_nation >= 0 && def_nation == human_nation);
  return atk_human || def_human;
}

static void combat_analysis_push_row(
  CombatAnalysisRow* rows,
  int* count,
  const char* label,
  int signed_pct
) {
  if (!rows || !count || !label || *count >= COMBAT_ANALYSIS_LINES_MAX) {
    return;
  }
  CombatAnalysisRow* row = &rows[*count];
  snprintf(row->label, sizeof(row->label), "%s", label);
  snprintf(
    row->value, sizeof(row->value), "%+d%%", signed_pct
  );
  row->icon_kind = COMBAT_ROW_ICON_NONE;
  row->icon_sprite = -1;
  row->icon_nation = -1;
  row->icon_tile_x = -1;
  row->icon_tile_y = -1;
  row->label_indent = 0;
  (*count)++;
}

/* One cheat-footer row (port_bugs.md #1177c): label left, "+<n>" right. */
static void combat_analysis_push_cheat_row(
  CombatAnalysisRow* rows, int* count, const char* label, int n
) {
  const int at = *count;
  combat_analysis_push_row(rows, count, label, 0);
  if (*count > at) {
    snprintf(rows[at].value, sizeof(rows[at].value), "+%d", n);
  }
}

/*
 * Same row, plus the picture DOS blits at the column's left edge before the
 * label (FUN_636c_0000 draws the icon at the row's top-left and then bumps
 * local_76 — its label pen — by `indent`).
 */
static void combat_analysis_push_row_icon(
  CombatAnalysisRow* rows,
  int* count,
  const char* label,
  int signed_pct,
  int icon_kind,
  int icon_sprite,
  int icon_nation,
  int indent
) {
  const int at = count ? *count : 0;
  combat_analysis_push_row(rows, count, label, signed_pct);
  if (!count || *count <= at) {
    return; /* row list full */
  }
  CombatAnalysisRow* row = &rows[at];
  if (icon_sprite < 0) {
    return; /* row still prints, just without chrome */
  }
  row->icon_kind = icon_kind;
  row->icon_sprite = icon_sprite;
  row->icon_nation = icon_nation;
  row->label_indent = indent;
}

/*
 * NAMES.TXT @LEVELS column 1 (verified COLONIZE/NAMES.TXT rows 0-4: "Camp",
 * "Village", "City", "City", "Capital" — row 4's tech column is "<Any>",
 * i.e. the capital override rather than a fifth tech tier). No existing
 * accessor reads this column (reports_tribe_level_display_name reads column 0, the tech
 * name); `row` here is 0-3 for the tech-indexed noun, or 4 for "Capital".
 */
static const char* combat_analysis_village_noun(int row, const char* fallback) {
  const char* live = reports_names_field("LEVELS", row, 1);
  return live ? live : fallback;
}

/*
 * Modifier rows only (FUN_636c_0000 flag walk, DOS check order). Labels match
 * the LABELS.TXT Combat Analysis block.
 *
 * attack_bonus: print the "Attack Bonus" (+50%) row, i.e. DS:0x8d00 bit 0 —
 * set for every mode != 0 evaluation, whatever the domain (FUN_157e_004a,
 * viceroy_unpacked.c 8926-8928: `*puVar1 |= (param_2 != 0)` with puVar1 =
 * 0x8d00), and 636c walks that one bit with no domain test (101874-101891).
 * Was called `land_attack_bonus` and documented as "land engage ×3/2" — the
 * naval suppression it named was removed (both callers, :370 and :468-480,
 * now pass the plain mode bit for either domain). The ×3/2 itself is
 * unconditional in 1b0e (100458, `* 3 >> 1`, ahead of the is-ship flags
 * computed at 100451-100455).
 */
static void combat_analysis_fill_mods(
  CombatAnalysisRow* rows,
  int* count,
  const ColonizeCombatSideFlags* flags,
  int attack_bonus,
  bool is_attacker
) {
  *count = 0;
  if (!flags) {
    return;
  }

  /*
   * DOS 636c bit 0x400 (asm 636c:01d4-0288) is the FIRST modifier row, ahead
   * of Veteran: FUN_281f_0254 blits ICONS.SS sprite 0x26 (the literal AX the
   * asm loads — DOS's 1-based icon space, so 37 here, the @CARGO 15 Muskets
   * icon, ICONS.SS #22-37 = @CARGO0-15), bumps the label pen by 8, then
   * labels the row from the pointer at DS:0x97de — the same global the Indian
   * Adviser (FUN_3f41_010a, asm 3f41:...ff36de97) prints its Muskets tally
   * with, i.e. NAMES.TXT @CARGO 15 "Muskets".
   *
   * The value is 0146 (sign) + 0182 (number 1) and, uniquely on this row, NO
   * 010a percent suffix — so DOS prints a bare "+1", an additive point of
   * base combat, not a percentage.
   *
   * Trigger (DOS FUN_5fef_1b0e, asm 5fef:1d2f-1d5f): the defender of an
   * undefended colony is auto-spawned; if the colony's nation has Founding
   * Father 12 (Paul Revere, FUN_281f_07b4 → FUN_15eb_3960(nation, 0xc)) and
   * the colony's Muskets stock (colony record +0xb8 = stock[15]) is >= 0x32
   * (50), DOS swaps the defender graphic to 0x4b, does INC on the base combat
   * byte and sets 0x8d03 bit 2 = flags bit 0x400. The port models Revere by
   * arming the phantom temp defender (units_spawn_colony_temp_defender), and
   * the g_units_revere_muskets_latch feeds this flag — see docs/combat.md.
   */
  if (flags->flags & COMBAT_FLAG_MUSKETS) {
    /* NAMES.TXT @CARGO row 15 "Muskets" (0-based; Food=0 .. Muskets=15). */
    combat_analysis_push_row_icon(
      rows, count, reports_cargo_display_name(15), 1, COMBAT_ROW_ICON_UNIT,
      COMBAT_ANALYSIS_MUSKETS_ICON, -1, 8
    );
    if (*count > 0) {
      /* Bare "+1": this row has no FUN_281f_010a, so no trailing '%'. */
      snprintf(rows[*count - 1].value, sizeof(rows[*count - 1].value), "%+d", 1);
    }
  }
  if (flags->flags & COMBAT_FLAG_VETERAN) {
    /* LABELS.TXT @MISC row 65 "Veteran". */
    combat_analysis_push_row(rows, count, reports_misc_display_word(65, ""), 50);
  }
  if (flags->flags & COMBAT_FLAG_HOLDS) {
    const int pct = flags->holds_occupied > 0 ? (flags->holds_occupied * 100) >> 3 : 0;
    /* LABELS.TXT @MISC row 62 "Cargo" (DS:0x2e36), then FUN_281f_01be
     * DS:0x55 ": ", FUN_281f_0178 DS:0x50 " " and FUN_281f_0182 the +0x3150
     * hold count (asm 0x5ED0D-0x5ED50). */
    char cargo_label[48];
    snprintf(cargo_label, sizeof(cargo_label), "%s:  %d", reports_misc_display_word(62, ""),
             flags->holds_occupied);
    combat_analysis_push_row(rows, count, cargo_label, -pct);
  }
  /*
   * DOS 636c fatigue rows — bit 0x100 (asm 636c:02ff, value 0x21 = 33) and
   * a156 bit 3 (asm 636c:03da, value 0x42 = 66), both labelled DS:0x2e52
   * ("Fatigue", LABELS.TXT line 91). Both use FUN_281f_015a (the minus
   * formatter, same one Cargo and Artillery In Open take) rather than 0146.
   * They sit between Cargo and Attack Bonus in DOS's bit walk, not at the end
   * of the column, and DOS tests them as two independent ifs. Live since the
   * strength calc models the @HALF penalty: 2 thirds left = x2/3, 1 = x1/3.
   * Attacker side only — a defender is never charged for being tired.
   */
  /* LABELS.TXT @MISC row 76 "Fatigue" (both thirds-left rows share it). */
  if (flags->flags & COMBAT_FLAG_FATIGUE_33) {
    combat_analysis_push_row(rows, count, reports_misc_display_word(76, ""), -33);
  }
  if (flags->flags2 & COMBAT_FLAG_FATIGUE_66) {
    combat_analysis_push_row(rows, count, reports_misc_display_word(76, ""), -66);
  }
  /*
   * LABELS line 92 "Attack Bonus" (DS:0x2e54), value +50%. DOS FUN_636c_0000
   * (viceroy_unpacked.c 101874-101891) walks `local_78 & 1` = bit 0 of the
   * attacker's flag word DS:0x8d00, and FUN_157e_004a sets exactly that bit on
   * every mode != 0 (attack) evaluation: `*puVar1 = *puVar1 | (param_2 != 0)`
   * with puVar1 = 0x8d00 (viceroy_unpacked.c 8926-8928). No domain test — see
   * the ×3/2 itself at FUN_5fef_1b0e viceroy_unpacked.c 100457-100458, which
   * 1b0e applies to naval attackers too (1b0e is the single resolver for both
   * domains; its is-ship flags bVar9/bVar10 gate other clauses, not this one).
   */
  if (attack_bonus) {
    /* LABELS.TXT @MISC row 77 "Attack Bonus". */
    combat_analysis_push_row(rows, count, reports_misc_display_word(77, ""), 50);
  }
  /* port_bugs.md #242: DOS 636c bit 0x8000 label ptr DS:0x2e8a = @MISC 104
   * "Bombard" (the WoI colony-attack support bonus), not "Expeditionary
   * Force" (@MISC 91, the Congress force row). */
  if (flags->flags & COMBAT_FLAG_REF) {
    /* LABELS.TXT @MISC row 104 "Bombard". */
    combat_analysis_push_row_icon(
      rows, count, reports_misc_display_word(104, ""), 50, COMBAT_ROW_ICON_UNIT,
      flags->bombard_icon, -1, 0x10
    );
  }
  /*
   * WoI popular-support rows. DOS 636c reads DS:0x2ec2 (a156 bit 1, asm
   * 636c:0f56) and DS:0x2ec4 (a156 bit 2, asm 636c:0ff0); by the LABELS
   * pointer-table base 0x2d9c (addr = 0x2d9c + 2*line, anchored on 0x2e52 =
   * line 91 "Fatigue" and 0x2e8a = line 119 "Bombard") those are LABELS.TXT
   * lines 147 / 148 = "Tory Unrest" / "Rebel Unrest". The port used to print
   * "Tories" / "Rebels" (lines 101 / 102), which 636c never reads.
   */
  /* LABELS.TXT @MISC row 132 "Tory Unrest" / row 133 "Rebel Unrest". */
  if (flags->flags2 & COMBAT_FLAG_TORIES) {
    combat_analysis_push_row(
      rows, count, reports_misc_display_word(132, ""), flags->sol_percent
    );
  } else if (flags->flags2 & COMBAT_FLAG_REBELS) {
    combat_analysis_push_row(
      rows, count, reports_misc_display_word(133, ""), flags->sol_percent
    );
  }
  /*
   * DOS 0x2e56/0x2e58: attacker terrain line reads "Ambush", defender
   * "Terrain". 636c blits the engagement tile itself in front of the label
   * (FUN_281f_033a → FUN_1baa_0006, asm 636c:08c4-0921) and indents by 0x11.
   */
  if (flags->flags & COMBAT_FLAG_TERRAIN) {
    /* LABELS.TXT @MISC row 78 "Ambush" (attacker) / row 79 "Terrain" (defender). */
    combat_analysis_push_row_icon(
      rows,
      count,
      is_attacker
        ? reports_misc_display_word(78, "")
        : reports_misc_display_word(79, ""),
      flags->terrain_byte * 25,
      COMBAT_ROW_ICON_TERRAIN,
      flags->terrain_sprite,
      -1,
      0x11
    );
    if (*count > 0) {
      /* DOS blits the tile off the map surface, overlays included. */
      rows[*count - 1].icon_tile_x = flags->terrain_x;
      rows[*count - 1].icon_tile_y = flags->terrain_y;
    }
  }
  /*
   * DOS 636c colony row (bit 0x40, asm 636c:09db-0a05): the settlement marker
   * is blitted first (FUN_281f_02a8 → 112b_0c64 at scale 100, indent 0x14),
   * then the label is the topmost built fortification's own name
   * (FUN_281f_0bdc = FUN_15eb_0434(0) walking the Stockade→Fort→Fortress
   * chain through DS:0x8f82+4), or LABELS "Colony" (DS:0x2e5a) when the colony
   * has none; the value is (FUN_157e_0008 + 1) * 50 — so Fort finally prints
   * its own +150% tier instead of collapsing into Stockade's +100%.
   */
  if (flags->flags & COMBAT_FLAG_COLONY) {
    int tier = flags->fort_tier;
    if (tier < 0) {
      tier = 0;
    }
    if (tier > 3) {
      tier = 3;
    }
    /* Tier 0: LABELS.TXT @MISC row 80 "Colony" (no fortification built yet).
     * Tiers 1-3: NAMES.TXT @BUILDING rows 0-2 (Stockade/Fort/Fortress) via
     * the existing live-backed accessor. */
    const int nt = flags->fort_name_tier;
    const char* tier_label = nt <= 0
      ? reports_misc_display_word(80, "")
      : reports_fort_tier_name(nt > 3 ? 2 : nt - 1);
    combat_analysis_push_row_icon(
      rows,
      count,
      tier_label,
      (tier + 1) * 50,
      COMBAT_ROW_ICON_SETTLEMENT,
      flags->colony_icon,
      flags->colony_nation,
      0x14
    );
  }
  /*
   * DOS 636c village row (bit 8): label = NAMES @LEVELS noun by tribe tech
   * (Camp / Village / City), overridden to "Capital" (@LEVELS row 5) when the
   * dwelling is a capital; pct = 50 ×2 for tech>1 (bit 0x10) ×2 for capital
   * (bit 0x20). It never prints the tribe name (bugs: "Aztec +150%").
   */
  if (flags->flags & COMBAT_FLAG_VILLAGE) {
    const bool capital = (flags->flags2 & COMBAT_FLAG_VILLAGE_CAPITAL) != 0;
    /* NAMES.TXT @LEVELS column 1: rows 0-3 Camp/Village/City/City by tech,
     * row 4 "Capital" override. */
    const char* label = capital
      ? combat_analysis_village_noun(4, "")
      : (flags->village_n > 1
          ? combat_analysis_village_noun(2, "")
          : (flags->village_n == 1
              ? combat_analysis_village_noun(1, "")
              : combat_analysis_village_noun(0, "")));
    int pct = flags->village_n > 1 ? 100 : 50;
    if (capital) {
      pct *= 2;
    }
    /*
     * 636c blits the dwelling first (FUN_281f_02b2 → 112b_0790 at scale 100,
     * asm 636c:0add-0b03, indent 0x14). 112b_0790 reads the marker id out of
     * the DS:0x84c per-tech table, which is the same ICONS.SS #10-13 run the
     * map draws (map_panel.c MAP_PANEL_TRIBE_ICON_BASE).
     */
    const int tech = flags->village_n < 0 ? 0 : (flags->village_n > 3 ? 3 : flags->village_n);
    combat_analysis_push_row_icon(
      rows, count, label, pct, COMBAT_ROW_ICON_VILLAGE, 10 + tech, -1, 0x14
    );
  }
  if (flags->flags & COMBAT_FLAG_ARTILLERY) {
    /* LABELS.TXT @MISC row 84 "Artillery In Open". */
    combat_analysis_push_row(
      rows, count, reports_misc_display_word(84, ""), -75
    );
  }
  if (flags->flags2 & COMBAT_FLAG_ARTY_COLONY) {
    /* LABELS.TXT @MISC row 129 "Artillery Vs. Raid". */
    combat_analysis_push_row(
      rows, count, reports_misc_display_word(129, ""), 100
    );
  }
  if (flags->flags & COMBAT_FLAG_FORTIFY) {
    /* LABELS.TXT @MISC row 81 "Fortified". */
    combat_analysis_push_row(rows, count, reports_misc_display_word(81, ""), 50);
  }
  if (flags->flags & COMBAT_FLAG_AMBUSH) {
    /* LABELS.TXT @MISC row 82 "Spain Bonus". */
    combat_analysis_push_row(rows, count, reports_misc_display_word(82, ""), 50);
  }
  if (flags->flags_hi & COMBAT_FLAG_DRAKE) {
    /* LABELS.TXT @MISC row 90 "Drake". */
    combat_analysis_push_row(rows, count, reports_misc_display_word(90, ""), 50);
  }
}

/* "Veteran +50% Fortified +50%" for one side's rows. */
static void combat_analysis_join_rows(
  char* out,
  size_t out_size,
  const CombatAnalysisRow* rows,
  int count
) {
  if (!out || out_size == 0) {
    return;
  }
  out[0] = '\0';
  size_t at = 0;
  for (int i = 0; i < count && i < COMBAT_ANALYSIS_LINES_MAX; ++i) {
    const int n = snprintf(
      out + at, out_size - at, "%s%s %s", i ? " " : "", rows[i].label, rows[i].value
    );
    if (n <= 0 || (size_t)n >= out_size - at) {
      break;
    }
    at += (size_t)n;
  }
  if (count <= 0) {
    snprintf(out, out_size, "-");
  }
}

/*
 * UN-44: attacker/defender header names, shared by the dialog header and the
 * debug.logs line. DOS 636c reads the NAMES type string via the DS:0x5230
 * table; port_bugs.md #261 adds the eng->atk_label fallback for the unit-less
 * coastal Fort/Fortress battery attacker. `fallback` is what a side with no
 * name gets: "?" in the log, "" (empty header slot) in the dialog.
 */
static void combat_analysis_side_names(
  const ColonizeUnitPool* pool,
  const ColonizeCombatEngagement* eng,
  char* atk_out,
  size_t atk_size,
  char* def_out,
  size_t def_size,
  const char* fallback
) {
  if (!eng) {
    return;
  }
  if (!fallback) {
    fallback = "";
  }
  const ColonizeUnit* atk_u = pool ? units_get_const(pool, eng->attacker_id) : NULL;
  const ColonizeUnit* def_u = pool ? units_get_const(pool, eng->defender_id) : NULL;
  if (atk_out && atk_size > 0) {
    if (atk_u && atk_u->active) {
      snprintf(atk_out, atk_size, "%s", units_display_name(pool, atk_u));
    } else if (eng->atk_label[0]) {
      snprintf(atk_out, atk_size, "%s", eng->atk_label);
    } else {
      snprintf(atk_out, atk_size, "%s", fallback);
    }
  }
  if (def_out && def_size > 0) {
    if (def_u && def_u->active) {
      /* Militia phantom (0x200): profession name of the stand-in colonist. */
      snprintf(def_out, def_size, "%s",
               (eng->def_flags.flags & COMBAT_FLAG_MILITIA)
                 ? colonies_profession_name(def_u->profession)
                 : units_display_name(pool, def_u));
    } else {
      snprintf(def_out, def_size, "%s", fallback);
    }
  }
}

void combat_analysis_log_engagement(
  const ColonizeUnitPool* pool,
  const ColonizeCombatEngagement* eng,
  bool resolved
) {
  if (!diag_info_enabled() || !eng) {
    return;
  }
  const ColonizeUnit* atk_u = pool ? units_get_const(pool, eng->attacker_id) : NULL;
  const ColonizeUnit* def_u = pool ? units_get_const(pool, eng->defender_id) : NULL;
  char atk_name[COMBAT_ANALYSIS_LINE_LEN];
  char def_name[COMBAT_ANALYSIS_LINE_LEN];
  combat_analysis_side_names(
    pool, eng, atk_name, sizeof(atk_name), def_name, sizeof(def_name), "?"
  );

  CombatAnalysisRow atk_rows[COMBAT_ANALYSIS_LINES_MAX];
  CombatAnalysisRow def_rows[COMBAT_ANALYSIS_LINES_MAX];
  int atk_count = 0;
  int def_count = 0;
  const int atk_bonus = (eng->atk_flags.flags & COMBAT_FLAG_MODE_ATK) != 0;
  combat_analysis_fill_mods(atk_rows, &atk_count, &eng->atk_flags, atk_bonus, true);
  combat_analysis_fill_mods(def_rows, &def_count, &eng->def_flags, 0, false);
  char atk_mods[256];
  char def_mods[256];
  combat_analysis_join_rows(atk_mods, sizeof(atk_mods), atk_rows, atk_count);
  combat_analysis_join_rows(def_mods, sizeof(def_mods), def_rows, def_count);

  const int total = eng->atk_strength + eng->def_strength;
  diag_info(
    "COMBAT %s attacker=%s (nation %d, id %d) defender=%s (nation %d, id %d) at (%d,%d)",
    eng->is_naval ? "naval" : "land",
    atk_name,
    atk_u ? atk_u->nation_id : -1,
    eng->attacker_id,
    def_name,
    def_u ? def_u->nation_id : -1,
    eng->defender_id,
    def_u ? def_u->x : -1,
    def_u ? def_u->y : -1
  );
  diag_info(
    "COMBAT   attacker base=%d strength=%d mods: %s",
    eng->atk_flags.base_combat, eng->atk_strength, atk_mods
  );
  diag_info(
    "COMBAT   defender base=%d strength=%d mods: %s",
    eng->def_flags.base_combat, eng->def_strength, def_mods
  );
  if (resolved) {
    diag_info(
      "COMBAT   odds %d/%d (%d%%) roll=%d -> %s wins",
      eng->atk_strength,
      total,
      total > 0 ? (eng->atk_strength * 100) / total : 100,
      eng->roll,
      eng->atk_wins ? "attacker" : "defender"
    );
  }
}

static void combat_analysis_snap_chrome(
  CombatAnalysisSideChrome* chrome,
  const ColonizeUnitPool* pool,
  int unit_id
) {
  memset(chrome, 0, sizeof(*chrome));
  chrome->sprite = -1;
  chrome->display_type = -1;
  chrome->nation_id = -1;
  if (!pool || unit_id < 0) {
    return;
  }
  const ColonizeUnit* u = units_get_const(pool, unit_id);
  if (!u || !u->active) {
    return;
  }
  chrome->sprite = units_map_sprite(pool, unit_id);
  chrome->display_type = units_display_type_index(pool, unit_id);
  chrome->nation_id = u->nation_id;
  /* #1177a: the header chrome is FUN_112b_01ba too (FUN_281f_02bc, 636c:00f9), so the
   * AI plan glyph shows, a foreign hull its holds digit and a foreign Privateer its
   * 'X' with no flag (#1979). The game loop sets the viewer every frame. */
  chrome->orders = unit_chrome_unit_badge_index(
    u, units_render_viewer_badge(pool, u, -1, &chrome->privateer_mask)
  );
  /* DOS FUN_112b_01ba's 4th badge arm is Artillery + the damaged bit
   * (+0x3148 bit7), not "aboard a ship" — see unit_chrome.h. */
  chrome->damaged = (u->col1_flags15 & 0x80u) != 0;
}

bool combat_analysis_open(
  CombatAnalysisDialog* dlg,
  const ColonizeUnitPool* pool,
  const ColonizeCombatEngagement* eng
) {
  if (!dlg || !pool || !eng) {
    return false;
  }
  dlg->open = true;
  dlg->eng = *eng;
  /* Pre-roll: ignore any roll/victor the caller may have left set. */
  dlg->eng.roll = 0;
  dlg->eng.atk_wins = false;
  /* Village Attack CHOICE click must not dismiss analysis on the same press. */
  dlg->arm_input = 0;

  combat_analysis_snap_chrome(&dlg->atk_chrome, pool, eng->attacker_id);
  combat_analysis_snap_chrome(&dlg->def_chrome, pool, eng->defender_id);

  /* Header names (DOS NAMES type string via 0x5230 table); empty when absent. */
  combat_analysis_side_names(
    pool, eng, dlg->atk_name, sizeof(dlg->atk_name), dlg->def_name, sizeof(dlg->def_name), ""
  );

  /*
   * Every attacker — land or naval — carries the ×3/2 standing attack factor
   * (FUN_5fef_1b0e 100458) and DOS 636c prints its Attack Bonus row off the
   * same DS:0x8d00 bit 0 for both domains. Suppressing it at sea made the
   * displayed rows stop summing to the shown strengths.
   */
  const int atk_bonus = (eng->atk_flags.flags & COMBAT_FLAG_MODE_ATK) != 0;
  combat_analysis_fill_mods(
    dlg->atk_rows, &dlg->atk_line_count, &eng->atk_flags, atk_bonus, true
  );
  combat_analysis_fill_mods(
    dlg->def_rows, &dlg->def_line_count, &eng->def_flags, 0, false
  );
  if (eng->cheat_footer) {
    /* FUN_636c_0000 636c:0f00-1088, per column, two more 0x14-pitch rows: the
     * header's own name with "+" final weight, then an empty label with "+" the
     * roll (attacker column) / the weight sum (defender column) - the 0146
     * sign prefix and 0182 number, no percent suffix. */
    combat_analysis_push_cheat_row(
      dlg->atk_rows, &dlg->atk_line_count, dlg->atk_name, eng->w_atk
    );
    combat_analysis_push_cheat_row(dlg->atk_rows, &dlg->atk_line_count, "", eng->cheat_roll);
    combat_analysis_push_cheat_row(
      dlg->def_rows, &dlg->def_line_count, dlg->def_name, eng->w_def
    );
    combat_analysis_push_cheat_row(
      dlg->def_rows, &dlg->def_line_count, "", eng->w_atk + eng->w_def
    );
  }
  return true;
}

bool combat_analysis_handle_input(CombatAnalysisDialog* dlg, const ColonizeInputState* input) {
  if (!dlg || !dlg->open || !input) {
    return false;
  }
  /*
   * Arm after mouse buttons are up and no edge click/key this frame — so the
   * Attack CHOICE click that opened village combat cannot dismiss analysis.
   */
  if (!dlg->arm_input) {
    if (!input->mouse_left_down && !input->mouse_right_down && !input->mouse_left_clicked &&
        !input->mouse_right_clicked && input->last_key == 0) {
      dlg->arm_input = 1;
    }
    return true;
  }
  if (input->last_key == COLONIZE_KEY_ESCAPE || input->last_key == COLONIZE_KEY_ENTER ||
      input->last_key == COLONIZE_KEY_SPACE) {
    combat_analysis_close(dlg);
    return true;
  }
  if (input->mouse_left_clicked || input->mouse_right_clicked) {
    combat_analysis_close(dlg);
    return true;
  }
  return true; /* consume while open */
}
