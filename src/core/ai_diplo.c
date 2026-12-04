#include "core/ai_diplo.h"
#include "core/internal.h"

/*
 * Sections:
 *  - Forward declarations & retired war-friction notes (~line 114)
 *  - Indian diplomacy status bits, hostility sync, capital surrender (~line 130)
 *  - Diplomacy byte accessors, war/peace declarations & sound hook (~line 300)
 *  - Border garrison wake, 153e stack probes & worthiness scoring (~line 643)
 *  - AI talk session helpers: names, gold, rng, unit recall & choice UI (~line 1336)
 *  - AI talk stage machine: peace offer, tribute, worthiness, alliance (~line 1529)
 *  - Leader traits & 153e encounter gating (~line 2290)
 *  - Treaty timers, military scoring & 13b0 encounter (~line 2585)
 *  - Indian tension tier, alarm delta & relation accessors (~line 2879)
 *  - Talk reset, popup result application & privateer sighting (~line 3036)
 *  - War ledger: improved peace momentum (~line 3215)
 */

#include "core/ai_contact.h"
#include "core/ai_euro.h"
#include "core/ai_euro_internal.h" /* ai_euro_improved */
#include "core/ai_internal.h" /* test-seam prototypes of this file's externs */

#include "core/ai_popup.h"
#include "core/colony.h"
#include "core/combat_analysis.h" /* units_internal.h: ColonizeCombatEngagement */
#include "core/combat_strength.h"
#include "core/dos_buggy.h"
#include "core/europe.h"
#include "core/founding_fathers.h"
#include "core/map.h"
#include "core/mods.h"
#include "core/popup_msg.h"
#include "core/reports.h"
#include "core/reports_names.h"
#include "core/sound.h"
#include "core/strutil.h"
#include "core/units.h"
#include "core/units_internal.h"
#include "core/woodcut.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * FUN_15b3_* bilateral Euro×Euro bytes + 6d8e timers + 5bfb war/ally.
 * Thin map: original_sources_annotated/ai/euro_diplo.md
 *
 * Peer flags: `nation[a].euro_relation[b]` (DS −0x77c4 / Col1 mapped).
 * Do NOT use unknown26[4..7] for flags — those save bytes are unrelated and
 * false-triggered WAR (Privateer spam on seed-100 TURN1→2).
 * Nation +0x40..+0x4b (the old `unknown26[12]`) carries no OpenCol stand-in
 * any more: every byte is a named DOS field in col1_save_layout.h —
 * +0x40-43 treaty_timer (DS -0x77b8; FUN_5bfb_13b0 / 153e tail write,
 * FUN_521d_6d8e prelude raw 93173-93188 decrements, ai_diplo_treaty_timers),
 * +0x44/45 recruit LFSR, +0x46 last_colony_founded_turn, +0x48
 * king_grace_counter, +0x49 musket_bank_lots (the old "Privateer spawn mask"
 * slot), +0x4a/4b carry word (the old "Indian sticky" slot; the sticky itself
 * was invention and is gone). DOS saves round-trip these bytes verbatim.
 * The 15b3 relation quartet (0004 read / 0032 write / 0066 or_both / 00d0
 * clear_both, raw 9056-9117) is ported over the full 12x12 range, Indian
 * rows included (ai_diplo_flag_byte's quadrant map); 15b3_0144..0274 are
 * name/adjective/leader table getters, not relations. The Indian×Euro
 * scalar is indian[].alarm_by_player, written only by FUN_4cc6_00f2
 * (ai_diplo_indian_alarm_delta + ai_contact_alarm_delta_00f2*). The old
 * "thin feeler / war-hit / sticky" Indian layer had no DOS body and is
 * retired (port_bugs.md #965, #1104).
 * Phase 1 deepen (T3 roadmap): unmet euro_relation==0 no longer stamped;
 * relation==0 is unmet not war; a met tribe's Euro-side row is 0x60 = 96 =
 * MET|PEACE (seed-100 TURN3+) — a bitfield, never a scalar floor (audit #16).
 */

/* Retired: AI_DIPLO_FLAG_BASE/INDIAN_HOSTILE_STICKY/PRIVATEER_SPAWN_SLOT (raw
 * unknown26 indices; every site now names the col1_save.h union member) —
 * docs/archive/smell_audit_2026-09-09.md #22. */
/* Off-map Europe tile (turn / ai_euro Europe gate x|y >= 200). */
#define AI_DIPLO_EUROPE_X EUROPE_PARK_XY
#define AI_DIPLO_EUROPE_Y EUROPE_PARK_XY
/* Same gate as ai_euro_in_europe — naval war hunt skips Europe until HS. */
#define AI_DIPLO_IN_EUROPE(x, y) ((x) >= 200 || (y) >= 200)

/* FUN_5bfb_153e declare-war side effects. The whole "friction" stand-in layer
 * this block once carried — −100 gold + 1 tax on both sides (smell #47), a
 * colony-gap −25 trade sting (follow-up A), a Tools embargo — is retired:
 * DOS charges nothing on a declare. What remains is the relation/PEACE/WAR
 * bit work only.
 * FA 3f41 full body/UI PARKED. OpenCol-only alliance machinery (ally-aid,
 * FA gift, break trust) retired T2.4 2026-09-06.
 * Euro×Euro war does NOT boycott Europe cargos (DOS tea-party / king refuse
 * only). An invented wartime all-16-bit embargo was removed after
 * all_boycotted.SAV (1516, tax 0, boycott_bitmap 0xFFFF); the peace-side
 * lift of those bits went with it (port_bugs.md #1104: DOS has no peace writer of
 * nation+0x20 — FUN_5bfb_13b0 touches only the treaty timer). The full per-rival 153e
 * audience is LIVE (ai_diplo_153e_encounter below, 2026-09-06 close-out). */

/* Retired: AI_DIPLO_WAR_GOLD_STING/TAX_BUMP/TAX_CAP. A war declare charges
 * nothing in DOS — the only tax_rate writer is FUN_38fd_44a4 @TAXRAISE
 * (viceroy 64481/64502), and every gold move beside a war-bit write is a
 * TRANSFER (153e paid-@SMITE viceroy 98387-98397; 5fef_1b0e plunder viceroy
 * 100995-101002), never a symmetric drain.
 * docs/archive/smell_audit_2026-09-09.md #47.
 * Retired 2026-09-28 (port_bugs.md #965): AI_DIPLO_WAR_UPKEEP_GOLD, the 5 gold/turn
 * "thin ongoing 153e friction" drain, was the same invention one step removed —
 * FUN_5bfb_153e's gold moves are one-shot audience outcomes, so a recurring
 * per-turn charge has no DOS trace and compounds over a long war (conventions
 * "No per-turn drip effects without a DOS trace"). The human status-line chrome
 * that hung off it went with it. */
/* Retired: AI_DIPLO_WAR_TRADE_STING/WAR_COLONY_GAP. A sweep of all 103 gold
 * writes (`n * 0x13c + -0x77ce`) finds no constant-valued treasury decrement
 * anywhere in the game. docs/archive/smell_audit_2026-09-09.md follow-up A. */
/* DOS has no per-turn Euro war-fatigue peace roll. 10ec is only a war-worthiness
 * predicate; 13b0 signs or cancels treaties on an encounter and skips active wars. */
/* Retired: AI_DIPLO_INDIAN_DRIFT_CAP (no DOS per-turn alarm decay,
 * docs/archive/smell_audit_2026-09-10.md #16) and AI_DIPLO_WAR_INDIAN_HIT (fed only
 * the OpenCol-only Euro-alliance hit, gone with T2.4). */
/* At-war gate: relation < 26, i.e. DOS alarm > 0x4a. */
#define AI_DIPLO_INDIAN_AT_WAR_REL 26 /* alarm > 0x4a (FUN_5bfb_153e hostile tier) */
/* Retired: AI_DIPLO_INDIAN_HARASS_GOLD (invented −2g/turn native-war drain).
 * No native machinery (FUN_4d56_152e, 4cc6_00f2, 5952_035e, 465b_0000) touches
 * a Euro treasury. docs/archive/smell_audit_2026-09-09.md #49. */
/* Retired: AI_DIPLO_INDIAN_PEACE_MEET (96) / _CONTENT_FLOOR / _FEELER_HEAL.
 * 96 == 0x60 is the MET|PEACE bitfield of the 12x12 15b3 matrix, not a scalar
 * floor; DOS never assigns the byte (surrender idiom FUN_43f7_0108,
 * viceroy_unpacked.c:73555-73557 = clear_both(0xb) then or_both(0x60)), so both
 * writes go through ai_diplo_or_both. docs/archive/smell_audit_2026-09-10.md #16. */

/* ===================== Forward declarations & retired war-friction notes ===================== */
static void ai_diplo_war_ledger_sync(const ColonizeCol1Save* col1, int a, int b);
static bool ai_diplo_war_quiet_due(const ColonizeCol1Save* col1, int a, int b);
static void ai_diplo_war_decay(const ColonizeCol1Save* col1, int a, int b);
static void ai_diplo_war_mark_checked(const ColonizeCol1Save* col1, int a, int b);
static void ai_diplo_13b0_treaty_tick(ColonizeTurnContext* ctx, int a, int b, bool quiet);
static uint8_t* ai_diplo_timer_byte(ColonizeCol1Save* col1, int nation, int peer);
static void ai_diplo_popup_ok(
  ColonizeTurnContext* ctx,
  AiPopupTag tag,
  int nation_a,
  int nation_b,
  const char* body
);

/* Retired here: ai_diplo_war_treasury_sting, ai_diplo_war_tax_bump,
 * ai_diplo_col1_colony_count, ai_diplo_war_trade_score_sting — the fandom
 * declare-friction layer; evidence of absence on the constants block above.
 * Trap the tax bump carried: it wrote nation.tax_rate raw, bypassing
 * ai_king_audience_apply_delta and its europe->tax_percent mirror. */

/* ===================== Indian diplomacy status bits, hostility sync, capital surrender (ai_diplo_indian_read .. ai_diplo_indian_capital_surrender) ===================== */
uint8_t ai_diplo_indian_read(const ColonizeCol1Save* col1, int euro_nation, int indian_idx) {
  if (!col1 || euro_nation < 0 || euro_nation >= 4 || indian_idx < 0 || indian_idx >= 8) {
    return 0;
  }
  if ((col1->indian[indian_idx].euro_diplo[euro_nation] & COL1_INDIAN_MET_BIT) == 0) {
    return 0; /* unmet */
  }
  const int r = 100 - ai_diplo_indian_alarm(col1, 4 + indian_idx, euro_nation);
  return (uint8_t)(r < 1 ? 1 : r);
}

int ai_diplo_indian_at_war(const ColonizeCol1Save* col1, int euro_nation, int indian_idx) {
  const uint8_t r = ai_diplo_indian_read(col1, euro_nation, indian_idx);
  if (r == 0) {
    return 0; /* unmet */
  }
  /* FUN_5bfb_153e: alarm > 0x4a, or the diplo WAR bit (FUN_1000_8c28 & 2). */
  if ((col1->indian[indian_idx].euro_diplo[euro_nation] & COL1_INDIAN_WAR_BIT) != 0) {
    return 1;
  }
  return r < AI_DIPLO_INDIAN_AT_WAR_REL;
}

COLONIZE_INTERNAL int ai_diplo_indian_any_at_war(const ColonizeCol1Save* col1, int euro_nation) {
  if (!col1 || euro_nation < 0 || euro_nation >= 4) {
    return 0;
  }
  for (int idx = 0; idx < 8; ++idx) {
    if (ai_diplo_indian_at_war(col1, euro_nation, idx)) {
      return 1;
    }
  }
  return 0;
}

void ai_diplo_indian_capital_surrender(
  ColonizeCol1Save* col1,
  int indian_nation,
  int euro_nation
) {
  if (!col1 || euro_nation < 0 || euro_nation > 3) {
    return;
  }
  const int idx = indian_nation - 4;
  if (idx < 0 || idx >= 8) {
    return;
  }
  ColonizeCol1Indian* ind = &col1->indian[idx];
  /*
   * FUN_5fef_1b0e capital-razed arm (viceroy_unpacked.c:101289-101298; Ghidra
   * re-emits the same block at :101508-101533): alarm is clamped DOWN to 15
   * when above, not zeroed, and DOS applies that clamp as a NEGATIVE DELTA via
   * FUN_281f_0d6c(indian, euro, -(alarm-15), 0) — never as a direct store.
   *
   * The routing is load-bearing, and it is where "razing the capital forces
   * peace" actually comes from. FUN_281f_0d6c is a thunk straight to
   * FUN_4cc6_00f2 (viceroy_unpacked.c:33910-33913), whose negative-delta arm
   * (viceroy_unpacked.c:80856-80866) runs
   *     FUN_281f_0a10(indian+4, euro, 4);                       // clear-both 0x04
   *     if (new_alarm < 0x4b) FUN_281f_0a10(indian+4, euro, 2); // clear-both WAR
   * (0a10 = FUN_15b3_00d0 clear-BOTH-directions). The clamp lands alarm at
   * exactly 15, which is < 0x4b, so a razed capital ALWAYS clears the
   * Indian<->Euro WAR bit both ways. DOS writes no peace bit at this site — it
   * simply drops alarm far enough that 4cc6_00f2's own war-clear fires.
   *
   * So: route the clamp through ai_diplo_indian_alarm_delta (which already
   * ports that 4cc6_00f2 arm), do not re-store the value here.
   */
  const int alarm_now = (int)ind->alarm_by_player[euro_nation];
  if (alarm_now > 15) {
    ai_diplo_indian_alarm_delta(col1, indian_nation, euro_nation, 15 - alarm_now);
  }
  if (col1->tribe) {
    for (uint16_t ti = 0; ti < col1->head.tribe_count; ++ti) {
      ColonizeCol1Tribe* t = &col1->tribe[ti];
      /* FUN_5fef_1b0e raw 101293-101298: the zeroing loop compares each
       * settlement's +2 nation byte (4..11) with the TRIBE index at DS:0x8d52
       * (0..7). DOS bug not reproduced (docs/dos_bugs_ai.md DB-22): DOS thereby
       * clears the dwellings of the wrong tribe (America seed-100 resync 236:
       * Sioux capital razed, three dwellings kept 32); the port clears the
       * razed tribe's own (nation byte == tribe index + 4). */
      if ((int)t->nation_id == idx + 4) {
        t->alarm[euro_nation].friction = 0;
        t->alarm[euro_nation].attacks = 0;
      }
    }
  }
  /* Nothing else: LAB_5fef_362a (raw 101288-101309) writes no capital bit on
   * the surviving dwellings and no PEACE/MET bit (its only other act is the
   * @INDIANBOW popup, the caller's). The alarm clamp's 4cc6_00f2 arm clears
   * WAR; a peace bit 4cc6_0092 broke stays broken. */
}

/* ===================== Diplomacy byte accessors, war/peace declarations & sound hook (ai_diplo_timer_byte .. ai_diplo_make_peace) ===================== */
static uint8_t* ai_diplo_timer_byte(ColonizeCol1Save* col1, int nation, int peer) {
  if (!col1 || nation < 0 || nation >= 4 || peer < 0 || peer >= 4 || nation == peer) {
    return NULL;
  }
  return &col1->nation[nation].treaty_timer[peer];
}

/*
 * FUN_15b3_0004 / FUN_15b3_0032 (decomp 9056-9082; older comments in this
 * tree cite 7752-7761 — line drift, same bodies) are dual-mode accessors
 * over the FULL 0..11 nation space (4 Euro + 8 Indian) on BOTH sides of the
 * pair. The peer argument is a raw byte index into a 12-wide row, so the
 * four quadrants land in four different OpenCol fields — byte-audited
 * 2026-09-08:
 *
 *   nation < 4  : *(peer + nation*0x13c − 0x77c4).
 *     The nation record base is DS −0x77f8 (col1_save.h nation_flags, +0),
 *     so −0x77c4 == +0x34 == nation[].euro_relation[].
 *     peer 0..3  → nation[nation].euro_relation[peer].
 *     peer 4..11 → the SAME row runs straight past euro_relation[4] into
 *                  +0x38 == nation[nation].relation_by_indian[peer−4].
 *                  Live in DOS: viceroy_overlays.c:55515
 *                  `FUN_1000_8c28(self, tribe+4) & 0x20` (has this Euro
 *                  nation met any tribe) and euro_diplo_153e_full.md's
 *                  `FUN_1000_8c28(self, tribe+4) & 2` war-bit read. This is
 *                  why every DOS save shows relation_by_indian as exactly
 *                  0x60 (MET|PEACE) once contacted and 0 before.
 *                  (FUN_1000_8c28 == FUN_281f_0a38 == this accessor's thunk:
 *                  FUN_1000_X = 281f_(X−0x81f0), 0x8c28−0x81f0 = 0xa38.)
 *
 *   nation >= 4 : *(peer + nation*0x4e + 23000).
 *     DS:0x8d4e holds the pointer to the 78-byte (0x4e) indian[] array,
 *     which sits at 23254, and 23000 + (t+4)*0x4e == 23254 + t*0x4e + 0x3a,
 *     i.e. euro_diplo (+0x3a) of indian[t]. sizeof(ColonizeCol1Indian)
 *     == 0x4e exactly, so the stride matches byte for byte.
 *     peer 0..3  → indian[nation−4].euro_diplo[peer].
 *     peer 4..11 → indian[nation−4].unknown33_pad[peer−4] (+0x3e..+0x45) —
 *                  the Indian×Indian quadrant. No DOS call site reaches it
 *                  (the pad is confirmed-dead, 2026-08-24), but the
 *                  addressing is transcribed rather than rejected so the
 *                  accessor is total over 0..11 the way DOS is.
 *
 * DOS does no bounds check at all; the port keeps one at 0..11 because the
 * four backing arrays are separate objects here, not one flat DS window.
 */
#define AI_DIPLO_SLOT_COUNT 12

static const uint8_t* ai_diplo_flag_byte_const(const ColonizeCol1Save* col1, int nation, int peer) {
  if (!col1 || nation < 0 || nation >= AI_DIPLO_SLOT_COUNT || peer < 0 ||
      peer >= AI_DIPLO_SLOT_COUNT || nation == peer) {
    return NULL;
  }
  if (nation < 4) {
    return peer < 4 ? &col1->nation[nation].euro_relation[peer]
                    : &col1->nation[nation].relation_by_indian[peer - 4];
  }
  return peer < 4 ? &col1->indian[nation - 4].euro_diplo[peer]
                  : &col1->indian[nation - 4].unknown33_pad[peer - 4];
}

/* Mutable spelling of the same quadrant computation. */
static uint8_t* ai_diplo_flag_byte(ColonizeCol1Save* col1, int nation, int peer) {
  return (uint8_t*)ai_diplo_flag_byte_const(col1, nation, peer);
}


uint8_t ai_diplo_read(const ColonizeCol1Save* col1, int nation_a, int nation_b) {
  /* decomp 9056-9066 (FUN_15b3_0004): both sides span 0..11, see the
   * four-quadrant map on ai_diplo_flag_byte. 2026-09-08: the range was 0..3
   * before this pass, so the Indian half of the accessor was unreachable. */
  if (!col1 || nation_a < 0 || nation_a >= AI_DIPLO_SLOT_COUNT || nation_b < 0 ||
      nation_b >= AI_DIPLO_SLOT_COUNT) {
    return 0;
  }
  if (nation_a == nation_b) {
    /* OpenCol virtual: DOS has no self-pair case (it would address
     * euro_relation[n][n], which nothing ever writes and every DOS save
     * leaves 0). Kept because live callers read "self is at peace/allied"
     * off it; ai_goals.c's 20e6 land-claim gate deliberately bypasses this
     * accessor for the byte-faithful read. */
    return AI_DIPLO_PEACE | AI_DIPLO_ATTACK_CONFIRMED;
  }
  const uint8_t* f = ai_diplo_flag_byte_const(col1, nation_a, nation_b);
  if (!f) {
    return 0;
  }
  /* Raw byte. 2026-08-27: the old "unwritten = PEACE|MET" synthesis is gone —
   * DOS reads DS:-0x77c4 directly and an unmet pair is 0 there. */
  return *f;
}

void ai_diplo_write(ColonizeCol1Save* col1, int nation_a, int nation_b, uint8_t value) {
  /* decomp 9069-9082 (FUN_15b3_0032): stores the LOW BYTE of the word arg at
   * the same dual-mode address FUN_15b3_0004 reads, and returns the word
   * unchanged. No caller of the port needs the return, so this stays void. */
  if (!col1 || nation_a < 0 || nation_a >= AI_DIPLO_SLOT_COUNT || nation_b < 0 ||
      nation_b >= AI_DIPLO_SLOT_COUNT) {
    return;
  }
  if (nation_a == nation_b) {
    /* Paired with ai_diplo_read's self virtual — see there. */
    return;
  }
  uint8_t* f = ai_diplo_flag_byte(col1, nation_a, nation_b);
  if (!f) {
    return;
  }
  *f = value;
  ai_diplo_war_ledger_sync(col1, nation_a, nation_b);
  /* DOS FUN_15b3_0032 raw 9069-9080 writes only this relation byte.
   * The former player.diplomacy OR-summary was an unsupported save writer. */
}

/*
 * decomp 9084-9099 (FUN_15b3_0066). DOS order is read(a,b) → write(a,b) →
 * read(b,a) → write(b,a); the two addresses never alias for a != b, so the
 * port's ordering is free, but it is transcribed literally anyway.
 *
 * The tail `if ((uVar2 & bits) != (bits & uVar1)) FUN_281f_077e(0x15b3,
 * 0x202, ...)` is a dead symmetry assert: both operands are the *written*
 * values (FUN_15b3_0032 returns its word argument), so after OR-ing the same
 * mask into both directions the masked halves are always equal. Nothing to
 * port. Same for 00d0's 0x212 assert.
 *
 * DOS returns the (a,b) post-value; every call site discards it (42413,
 * 73554/73555, 74825, 75593, 80819, 80858/80861), so this stays void.
 */
void ai_diplo_or_both(ColonizeCol1Save* col1, int nation_a, int nation_b, uint8_t bits) {
  if (!col1 || nation_a == nation_b) {
    return;
  }
  ai_diplo_write(col1, nation_a, nation_b, (uint8_t)(ai_diplo_read(col1, nation_a, nation_b) | bits));
  ai_diplo_write(col1, nation_b, nation_a, (uint8_t)(ai_diplo_read(col1, nation_b, nation_a) | bits));
}

/* decomp 9102-9117 (FUN_15b3_00d0): the AND-NOT twin of 0066, same shape. */
void ai_diplo_clear_both(ColonizeCol1Save* col1, int nation_a, int nation_b, uint8_t bits) {
  if (!col1 || nation_a == nation_b) {
    return;
  }
  /* Store the raw result (0 = unwritten/unmet on the next read), same as the
   * OR side — 2026-09-08 this stopped hand-rolling the store so both
   * directions pick up ai_diplo_write's dual-mode addressing. */
  ai_diplo_write(
    col1, nation_a, nation_b, (uint8_t)(ai_diplo_read(col1, nation_a, nation_b) & (uint8_t)~bits)
  );
  ai_diplo_write(
    col1, nation_b, nation_a, (uint8_t)(ai_diplo_read(col1, nation_b, nation_a) & (uint8_t)~bits)
  );
}

/*
 * DOS-LITERAL FUN_465b_0000 raw 75567-75593, computer Euro attacker vs Euro
 * target (the caller has excluded Privateers, raw 75528-75529): a treaty in
 * either byte is cleared both ways (FUN_281f_0a10 -> FUN_15b3_00d0, 0x40) and
 * the attacker's war-intent bit 0x01 drops. No WAR bit and no DS:0x53c8
 * write: only the human attacker's arm ORs 0x02 into the defender's byte, so
 * an AI pair is left MET-only (0x20) until FUN_5bfb_13b0 re-signs it
 * (America seed-100 saves 43/46/56/59).
 */
int ai_diplo_465b_band(ColonizeCol1Save* col1, int attacker, int defender) {
  if (!col1 || attacker < 0 || attacker > 3 || defender < 0 || defender > 3 ||
      attacker == defender) {
    return 0;
  }
  const int treaty = ((ai_diplo_read(col1, attacker, defender) |
                       ai_diplo_read(col1, defender, attacker)) & AI_DIPLO_PEACE) != 0;
  if (treaty) {
    ai_diplo_clear_both(col1, attacker, defender, AI_DIPLO_PEACE);
  }
  col1->nation[attacker].euro_relation[defender] &= (uint8_t)~AI_DIPLO_WAR_INTENT;
  return treaty;
}

/*
 * DOS-LITERAL FUN_2b5a_1112 raw 42410-42413: the fortify @HAVETREATY prompt
 * (tag 0x932) answered 2 ORs WAR into the PARTNER's byte toward the
 * fortifier, unconditionally, then clears PEACE both ways (FUN_281f_0a10).
 * No 0x01 clear, no DS:0x53c8 write, no message. The one-row WAR is
 * tolerated_dos_bugs.md TB-54; fixed (WAR both ways) under
 * !dos_buggy_behavior().
 */
void ai_diplo_2b5a_1112_break_treaty(ColonizeCol1Save* col1, int self, int partner) {
  if (!col1 || self < 0 || self > 3 || partner < 0 || partner > 3 || self == partner) {
    return;
  }
  if (dos_buggy_behavior()) {
    ai_diplo_write(
      col1, partner, self, (uint8_t)(ai_diplo_read(col1, partner, self) | AI_DIPLO_WAR)
    );
  } else {
    ai_diplo_or_both(col1, self, partner, AI_DIPLO_WAR); /* TB-54 */
  }
  ai_diplo_clear_both(col1, self, partner, AI_DIPLO_PEACE);
}

int ai_diplo_at_war(const ColonizeCol1Save* col1, int nation_a, int nation_b) {
  return (ai_diplo_read(col1, nation_a, nation_b) & AI_DIPLO_WAR) != 0;
}

void ai_diplo_declare_war(ColonizeCol1Save* col1, int nation_a, int nation_b) {
  /*
   * No Franklin gate here (port_bugs.md #472): DOS tests FF 0x13 at exactly eight
   * sites -- the @KINGNEWWAR crown declaration FUN_38fd_5930 (raw 68336,
   * ai_king.c) and seven arms of the FUN_5bfb_153e negotiation (raw 97524-
   * 98422). No attack/declare site (5fef_1b0e, 465b, 684c_08c0, 6cb2_24b8)
   * reads it; the old refusal here was a fandom-sourced invention.
   */
  /* DOS attack/declare sites (5fef_1b0e, 684c_08c0, 6cb2_24b8): DS:0x53c8[a]=[b]=0. */
  if (nation_a >= 0 && nation_a < 4 && nation_b >= 0 && nation_b < 4) {
    col1->head.nation_relation[nation_a] = 0;
    col1->head.nation_relation[nation_b] = 0;
  }
  ai_diplo_clear_both(col1, nation_a, nation_b, AI_DIPLO_PEACE);
  ai_diplo_or_both(col1, nation_a, nation_b, (uint8_t)(AI_DIPLO_WAR | AI_DIPLO_MET));
  /* No extra first-declare effects: DOS writes the relation and WAR|MET bits
   * here. */
}

/*
 * port_bugs.md #468: DOS fills every diplomacy %STRING with FUN_281f_09a4 →
 * FUN_15b3_01e0, the NAMES.TXT @NATIONALITY adjective ("Dutch", "Spanish";
 * independence remap inside) — never the New World country name
 * ("New Netherlands"), which the old spelling here returned.
 */
const char* ai_diplo_rival_name(const ColonizeCol1Save* col1, int nation) {
  if (nation < 0 || nation >= 4) {
    return "";
  }
  const char* adj = reports_nation_adjective_woi(col1, nation);
  if (adj && adj[0] != '\0') {
    return adj;
  }
  if (col1 && col1_player_country_name(col1, nation)[0] != '\0') {
    return col1_player_country_name(col1, nation);
  }
  return ""; /* catalog miss: empty, never typed text (port_bugs.md #1100) */
}

/*
 * Also enqueue map AI OK popup (FUN_15b3 / 5bfb 102a/1092 stand-in) when
 * ctx->ai_popups is set. Status line stays; full VGA dialog PARKED.
 * War re-declare uses !already (no spam).
 */
/*
 * No title: ai_popup draws req->title as an extra heading line above the body
 * (ai_popup.c:1541), and no GAME.TXT @-section carries a heading row — a DOS
 * dialog is the wood frame plus the section text. Every other emitter in the
 * port passes NULL for the same reason. The three call sites here used to pass
 * "Natives"/"Diplomacy" literals that the body then `(void)`-discarded; the
 * parameter went with them 2026-09-14.
 */
static void ai_diplo_popup_ok(
  ColonizeTurnContext* ctx,
  AiPopupTag tag,
  int nation_a,
  int nation_b,
  const char* body
) {
  if (!ctx || !ctx->ai_popups || !body || body[0] == '\0') {
    return;
  }
  (void)ai_popup_enqueue_ok_ctx(
    ctx->ai_popups, tag, nation_a, nation_b, 0, NULL, body
  );
}

/* One 465b band message: OK popup + status line. No human gate: each arm's
 * FUN_281f_0652 is ungated (raw 75576-75585), so an AI x AI @DECLAREWAR is
 * news for the human; @SNEAK / @CANCELPEACE carry their own human tests. */
static void ai_diplo_465b_say(
  ColonizeTurnContext* ctx, AiPopupTag tag, const char* section, int atk, int def,
  const char* s0, const char* s1
) {
  PopupMsgTokens tok = {0};
  tok.string0 = s0;
  tok.string1 = s1;
  char body[AI_POPUP_BODY_LEN];
  popup_msg_fill(ctx->messages, section, &tok, "", body, sizeof(body));
  ai_diplo_popup_ok(ctx, tag, atk, def, body);
  if (ctx->status && ctx->status_size > 0 && body[0]) {
    snprintf(ctx->status, ctx->status_size, "%s", body);
    popup_msg_strip_markup(ctx->status); /* status line: no {} coloring */
  }
}

/*
 * DOS-LITERAL FUN_465b_0000 raw 75558-75595, Euro attacker vs Euro defender
 * after the @HAVETREATY answer and the cooldown abort (callers own those and
 * the Privateer exclusion):
 *   defender human && def row 0x40       -> @SNEAK (STRING0 = 0a1a(atk));
 *   0x40 in either row, attacker human   -> @CANCELPEACE (0a1a(def), 0a1a(atk)),
 *                                           def row |= WAR when it had 0x40;
 *   0x40 in either row, attacker AI      -> @DECLAREWAR (09a4(atk), 09a4(def));
 *   then 0x40 cleared both ways and the attacker's 0x01 dropped
 *   (ai_diplo_465b_band). No WAR|MET write and no DS:0x53c8 write otherwise.
 *   The AI arm's missing WAR write is tolerated_dos_bugs_ai.md TB-52.
 *   TB-53: the no-treaty arm writes nothing in DOS; fixed under !dos_buggy_behavior().
 * Returns 1 when DOS also calls FUN_281f_04ac(4) (the @SNEAK / @CANCELPEACE
 * arms): the caller sets BGM pool 4 (this file links without sound.c).
 */
int ai_diplo_465b_band_ctx(ColonizeTurnContext* ctx, int attacker, int defender) {
  if (!ctx || !ctx->col1 || attacker < 0 || attacker > 3 || defender < 0 || defender > 3 ||
      attacker == defender) {
    return 0;
  }
  ColonizeCol1Save* col1 = ctx->col1;
  const uint8_t rel_ad = ai_diplo_read(col1, attacker, defender);
  const uint8_t rel_da = ai_diplo_read(col1, defender, attacker);
  /* Both arms test the control byte (raw 75560 / 75570). */
  const bool atk_human = col1_nation_is_human(col1, attacker, ctx->human_nation);
  int music = 0;
  if (col1_nation_is_human(col1, defender, ctx->human_nation) && (rel_da & AI_DIPLO_PEACE)) {
    ai_diplo_465b_say(
      ctx, AI_POPUP_TAG_DIPLO_SNEAK, "SNEAK", attacker, defender,
      reports_nation_plural_woi(col1, attacker), NULL
    );
    music = 1;
  }
  if ((rel_ad | rel_da) & AI_DIPLO_PEACE) {
    if (atk_human) {
      ai_diplo_465b_say(
        ctx, AI_POPUP_TAG_DIPLO_BREAK, "CANCELPEACE", attacker, defender,
        reports_nation_plural_woi(col1, defender), reports_nation_plural_woi(col1, attacker)
      );
      music = 1;
      if (!dos_buggy_behavior()) {
        ai_diplo_or_both(col1, attacker, defender, AI_DIPLO_WAR); /* TB-54 */
      } else if (rel_da & AI_DIPLO_PEACE) {
        ai_diplo_write(col1, defender, attacker, (uint8_t)(rel_da | AI_DIPLO_WAR));
      }
    } else {
      ai_diplo_465b_say(
        ctx, AI_POPUP_TAG_DIPLO_WAR, "DECLAREWAR", attacker, defender,
        ai_diplo_rival_name(col1, attacker), ai_diplo_rival_name(col1, defender)
      );
      /* TB-52: DOS writes no WAR here; fixed under !dos_buggy_behavior(). */
      if (!dos_buggy_behavior()) {
        ai_diplo_or_both(col1, attacker, defender, AI_DIPLO_WAR);
      }
    }
  } else if (!dos_buggy_behavior() && ((rel_ad & rel_da) & AI_DIPLO_WAR) == 0) {
    /* TB-53: with no treaty DOS writes nothing and the pair fights while
     * neither at peace nor at war. Fixed: the attack is a war declaration. */
    if (((rel_ad | rel_da) & AI_DIPLO_WAR) == 0) {
      ai_diplo_465b_say(
        ctx, AI_POPUP_TAG_DIPLO_WAR, "DECLAREWAR", attacker, defender,
        ai_diplo_rival_name(col1, attacker), ai_diplo_rival_name(col1, defender)
      );
    }
    ai_diplo_declare_war(col1, attacker, defender);
  }
  (void)ai_diplo_465b_band(col1, attacker, defender);
  return music;
}

/*
 * Test fixture helper: clear WAR both ways, set PEACE|MET. No production
 * caller — every DOS treaty is signed by FUN_5bfb_13b0
 * (ai_diplo_13b0_treaty_tick). The old boycott lift, sticky re-sync and
 * @SIGNTREATY/"Tools embargo lifted." chrome had no DOS counterpart and were
 * deleted (port_bugs.md #1104).
 */
void ai_diplo_make_peace(ColonizeCol1Save* col1, int nation_a, int nation_b) {
  if (!col1 || nation_a < 0 || nation_a >= 4 || nation_b < 0 || nation_b >= 4 ||
      nation_a == nation_b) {
    return;
  }
  ai_diplo_clear_both(col1, nation_a, nation_b, AI_DIPLO_WAR);
  ai_diplo_or_both(col1, nation_a, nation_b, (uint8_t)(AI_DIPLO_PEACE | AI_DIPLO_MET));
}

/*
 * FUN_5bfb_12d0, full port (euro_diplo_153e_full.md, resolved 2026-08-19):
 * for every combat-capable land unit belonging to `nation_b` sitting
 * adjacent to a settlement owned by `nation_a`, cancel a pending
 * Fortify/Fortified order (DOS order-state 5/6 -> 0) so the unit re-plans
 * next act instead of sitting garrisoned against a neighbor whose
 * diplomatic status just changed. Decomp calls this (A,B) then (B,A) from
 * the 13b0 treaty-sign path (both sides' border garrisons refreshed).
 */
/* ===================== Border garrison wake, 153e stack probes & worthiness scoring (ai_diplo_wake_border_garrisons .. ai_diplo_153e_worthiness_score) ===================== */
static void ai_diplo_wake_border_garrisons(
  ColonizeTurnContext* ctx, int nation_a, int nation_b
) {
  if (!ctx || !ctx->units || !ctx->colonies) {
    return;
  }
  /*
   * Slot walk, `u->id` to the id-taking accessors. `units_get` /
   * `units_get_const` / `units_is_sea` / `combat_unit_base_x8` all take a
   * unit ID, and ids are handed out monotonically from 1 and never recycled
   * (units.c:337), so `i` is not a unit id: an `i`-as-id walk over
   * COLONIZE_UNITS_MAX dropped every unit with id >= 256 in a long game and
   * the highest slot in a short one. DOS walks the unit ARRAY in record
   * order, which a slot walk reproduces. Fixed 2026-09-10 (audit Leads 1).
   */
  for (int i = 0; i < units_slot_end(ctx->units); ++i) {
    ColonizeUnit* u = &ctx->units->units[i];
    if (!u->active || u->nation_id != nation_b || units_is_sea(ctx->units, u->id)) {
      continue;
    }
    if (u->orders != UNITS_ORDER_FORTIFY && u->orders != UNITS_ORDER_FORTIFIED) {
      continue;
    }
    const ColonizeUnitType* ut = units_type(ctx->units, u->type_index);
    if (!ut || ut->attack <= 1) {
      continue;
    }
    for (int d = 0; d < 8; ++d) {
      const int cid = colonies_id_at(ctx->colonies, u->x + MAP_DIR8_DX[d], u->y + MAP_DIR8_DY[d]);
      if (cid < 0) {
        continue;
      }
      const ColonizeColony* c = colonies_get(ctx->colonies, cid);
      if (c && c->active && c->nation_id == nation_a) {
        /* `units_clear_orders` takes a unit ID, not a slot: with the old
         * `i`-as-id walk this woke whichever unit happened to hold id == the
         * matched unit's slot index (id = slot + 1 on a fresh load, so
         * consistently the unit one slot BELOW the border garrison) and woke
         * nothing at all once ids passed 255. Fixed 2026-09-10 (Leads 1). */
        /* FUN_5bfb_12d0 raw 97248-97250 writes +0x314c = 0 only: the goto
         * (+0x314d/e) survives (America seed-100 saves 57/60). */
        u->orders = UNITS_ORDER_NONE;
        break;
      }
    }
  }
}

/*
 * FUN_5bfb_153e — outcome-table selector, resolved 2026-08-19 (was
 * "genuinely open," euro_diplo_153e_full.md). There is NO runtime
 * index-selector variable. The perceived "outcome jump table"
 * (OVL16_L0040:3bcb-3bf8, 10 entries, 5-byte JMPF stride each) is DOS's
 * own inter-overlay call linkage: every `FUN_OVL16_L0040__003bXX` symbol
 * Ghidra printed inside 153e's body is a COMPILE-TIME-FIXED call site
 * bound to exactly one table slot. Confirmed directly, not inferred —
 * cross-referenced `tools/address_mapping.csv`'s `OVL16_L0040` offset
 * column (rows 2360-2369) against the 10 trivial 2-line resident thunks
 * at `viceroy_unpacked.c:38150-38246`
 * (`FUN_210d_0dab(0x2a1f); FUN_5bfb_XXXX(); return;`). 153e's body only
 * ever reaches 5 of the 10 slots (never 312e, 0182, or 022e — those are
 * reached by other callers):
 */
/* The FUN_5bfb_153e selector-slot table (which OVL16_L0040:3bcb-3bf8 slot
 * binds to which FUN_5bfb_XXXX, and where each target lives in the port) was
 * prose-only C with no reader; moved 2026-09-14 to
 * original_sources_annotated/ai/euro_diplo_153e_full.md, "153e selector slots". */

/*
 * FUN_5bfb_0000 (selector idx4) — colony-border stack probe, full port
 * (2026-08-27). DOS is called once per colony (DS:0x8542 = the colony
 * selected by FUN_281f_09e6 in 153e's loop over DS:0x539e colonies) with
 * `param_4 = target`. Body: stack-query opcode 0xa (# military land units,
 * FUN_1427_0d38) on the colony tile's own stack -> *out_colony_military;
 * then for each of the 8 neighbours: the stack there, its owner nibble,
 * its opcode-0xa count; when the owner is `target`: ret += opcode 0xb
 * (Σ FUN_157e_004a(unit,1) over the stack) >> 3, *out_adjacent_military
 * += count, and *out_matched = target whenever count >= running max
 * (max starts at 0, so any adjacent target stack matches).
 * Earlier this was an inert stub; the "not independently ported" note is
 * retired — the body above is the decompile at viceroy_unpacked.c:96448.
 */
typedef struct Ai153eBorderProbe {
  int value;             /* raw local_a: Σ (adjacent target stack combat >> 3) */
  int matched_target;    /* raw local_10: target, or -1 */
  int colony_military;   /* raw local_4: opcode 0xa on the colony tile stack */
  int adjacent_military; /* raw local_16: Σ opcode 0xa over adjacent target stacks */
} Ai153eBorderProbe;

/* FUN_1427_0d38 opcode 0xb: Σ 004a(unit, mode 1) for units whose domain matches the tile. */
static int ai_diplo_stack_attack_sum(const ColonizeTurnContext* ctx, int x, int y) {
  const ColonizeCombatStrengthCtx sctx = combat_strength_ctx_from_turn(ctx);
  const int tile_land = ctx->map ? map_tile_is_land(ctx->map, x, y) : 1;
  int sum = 0;
  /* Slot walk — `i` is not a unit id; see ai_diplo_wake_border_garrisons. */
  for (int i = 0; i < units_slot_end(ctx->units); ++i) {
    const ColonizeUnit* u = &ctx->units->units[i];
    if (!units_in_tile_chain(ctx->units, u, x, y)) {
      continue; /* 0d38 walks the tile chain, riders included (port_bugs.md #1642) */
    }
    const int is_sea = units_is_sea(ctx->units, u->id);
    if ((tile_land && is_sea) || (!tile_land && !is_sea)) {
      continue;
    }
    sum += combat_unit_base_x8(&sctx, u->id, 1, NULL);
  }
  return sum;
}

static Ai153eBorderProbe ai_diplo_153e_border_probe(
  const ColonizeTurnContext* ctx, int colony_x, int colony_y, int target
) {
  Ai153eBorderProbe r;
  r.value = 0;
  r.matched_target = -1;
  r.colony_military = 0;
  r.adjacent_military = 0;
  if (!ctx || !ctx->units) {
    return r;
  }
  if (units_id_at(ctx->units, colony_x, colony_y) >= 0) {
    r.colony_military = units_military_count_at(ctx->units, colony_x, colony_y);
  }
  int best = 0;
  for (int d = 0; d < 8; ++d) {
    const int nx = colony_x + MAP_DIR8_DX[d];
    const int ny = colony_y + MAP_DIR8_DY[d];
    const int uid = units_id_at(ctx->units, nx, ny);
    if (uid < 0) {
      continue;
    }
    const ColonizeUnit* u = units_get_const(ctx->units, uid);
    if (!u) {
      continue;
    }
    const int mil = units_military_count_at(ctx->units, nx, ny);
    if (u->nation_id == target) {
      r.value += ai_diplo_stack_attack_sum(ctx, nx, ny) >> 3;
      r.adjacent_military += mil;
      if (best <= mil) {
        best = mil;
        r.matched_target = target;
      }
    }
  }
  return r;
}

/*
 * FUN_5bfb_00f8 — nation rank table (DS:0xa150..0xa153). score[n] =
 * gold/100 + colony_counts*2 + census_pop_proxy + land_combat_strength;
 * the 4 indices are sorted ascending by score (FUN_291f_0ed0), so
 * DS:0xa153 is the top-ranked nation. Ties: stable ascending sort keeps
 * index order, so the highest index among equal scores lands on top.
 */
int ai_diplo_00f8_top_ranked_nation(const ColonizeCol1Save* col1) {
  if (!col1) {
    return -1;
  }
  int idx[4] = {0, 1, 2, 3};
  /* DOS-LITERAL raw 96518-96522: `int local_a[4]`, gold/100 taken as the low
   * word, compared unsigned by FUN_1cf8_000a (as turn_rank_euro_nations). */
  uint16_t score[4];
  for (int n = 0; n < 4; ++n) {
    /* Live purse for the human (eu->gold via the registered live screen),
     * record for the rest — port_bugs.md #1095. */
    score[n] = (uint16_t)((unsigned)(europe_nation_gold(NULL, col1, n) / 100u) +
                          (unsigned)col1->stuff.colony_counts[n] * 2u +
                          (unsigned)col1->stuff.census_pop_proxy[n] +
                          (unsigned)col1->stuff.land_combat_strength[n]);
  }
  for (int i = 1; i < 4; ++i) { /* insertion sort, stable */
    const int v = idx[i];
    int j = i - 1;
    while (j >= 0 && score[idx[j]] > score[v]) {
      idx[j + 1] = idx[j];
      j--;
    }
    idx[j + 1] = v;
  }
  return idx[3];
}

/*
 * The -0x6a4e (DS:0x95b2 field_combat_strength_by_continent) and -0x6ada
 * (DS:0x9526 skilled_unit_counts_by_continent) rows 153e reads are
 * FUN_4962_0018 census rows (col1_stuff_census.c: the unit loop and, for
 * -0x6ada, the colony population from raw 78238-78303), read from
 * col1->stuff, not live recounts. See ai_diplo_153e_census_at.
 */

/*
 * FUN_5bfb_153e — worthiness-score phase, structural reference port
 * (2026-08-19; euro_diplo_153e_full.md's "phase 1", raw lines ~405-594).
 * Mirrors the DOS control flow and arithmetic shape end to end. Every DS
 * global this project has NOT independently resolved elsewhere is an
 * honest stub (neutral/inert value, never an invented formula/constant)
 * — see each stub call's own comment for the raw offset it stands in
 * for.
 *
 * 2026-08-20 (T2.1 precedent, T2.2 delta catalog): **unlike the `5d04`
 * hire-ladder tail, this function is NOT inert-by-construction.** Traced
 * the full control flow with every current stub at its neutral value:
 * `dominance_bonus` and the continent/unit-ownership loops genuinely
 * cancel to zero end to end (confirmed, not assumed — `target_land_units
 * < self_exposed(stub=0)` can never be true since counts are ≥0, so
 * `dominance_bonus` never leaves 0; the unit-score stub never matches).
 * That no longer holds: self_exposed now reads the -0x6a4e census row,
 * so `dominance_bonus` is live and picks the free peace-menu @WITHDRAW
 * (raw 98098, see ai_talk_resume). `combat_delta_sum` likewise nets to exactly 0 through every stubbed
 * term — **except** `peace_bit_0x10` (`ai_diplo_read(self,target)&0x10`,
 * raw `uStack_9e`), the one non-stub, live-data read in this whole
 * function. If that bit is ever set for a real nation pair, it directly
 * sets `worthy=1` (raw line ~527) *and* adds `(difficulty+1)*500` to
 * `combat_delta_sum` (raw ~566), which is otherwise the sole thing
 * standing between "always inert" (line ~589's `combat_delta_sum==0 →
 * worthy=0` catches every other path) and a real war-worthiness
 * assertion. So: today, wiring this live is safe only because *nothing
 * calls it* — the function itself would already react to live DOS
 * diplomatic state via this one bit, not just to stubs, unlike `5d04`'s
 * fully-gated tail. Bit `0x10` on this accessor (same family as the
 * already-resolved `AI_DIPLO_MET`==`0x40`) has **not** been independently
 * named anywhere in this project — genuinely open, not just unattempted;
 * resolving it (or explicitly stubbing `peace_bit_0x10` to 0 to make this
 * function fully inert like `5d04`, if wiring is wanted before that RE
 * lands) is the real next step before this is a Tier 3 candidate.
 *
 * 2026-08-20 (T1.11, write-trigger resolved): traced `FUN_0000_5b62`
 * (the raw byte-setter) via Ghidra's own XREF index (not a text grep) to
 * its only two callers — `FUN_0000_5b96` (OR-set a mask into the
 * relation byte, both directions) and `FUN_0000_5c00` (AND-clear a mask,
 * both directions) — then searched the canonical export for every
 * literal `,0x10)` call into their overlay-side wrappers
 * (`switchD_2000:da9f::caseD_10` / `FUN_281f_0a10`). Exactly one call
 * site sets `0x10`: `FUN_38fd_5930` (raw ~67030-67141), a periodic
 * per-nation event — gated on turn×wealth-rank threshold, not already
 * crown-controlled (the `0x543f` field) — that, once per qualifying
 * check, RNG-picks one already-met, not-at-war rival nation the acting
 * nation is *behind* in colonial development, grants it up to a handful
 * of free Veteran Soldiers plus a treasury bump scaled by the
 * development gap, then sets both `AI_DIPLO_MET` (redundantly) and this
 * bit on that specific (self, rival) pair. Reads as a scripted "the
 * crown arms a struggling colony against a specific stronger rival"
 * event — `peace_bit_0x10` is the marker that this just happened for
 * this pair, which coheres with its role here (a flat, unconditional
 * `worthy=1` + score bump): having just been armed against nation X is a
 * legitimate independent reason to consider declaring on X. Not
 * independently confirmed against any other source (no live capture, no
 * cross-reference to a second DOS function) — structural/mechanical
 * confidence, not full semantic certainty, same caveat this project's
 * method notes always flag. **Still not wired live** — this only answers
 * "what sets the bit," not "is `153e` safe to flip" (T3.2, needs user
 * confirm regardless). Full trace: `euro_diplo_153e_full.md`'s 2026-08-20
 * T1.11 update.
 *
 * LIVE since the 2026-08-27 deepen (ai_diplo_153e_encounter, fired from
 * FUN_5bfb_3180's both move sides — game_loop for the human, ai_euro
 * post-act for AI units since 2026-09-06). The old "not safe to flip"
 * caution is resolved: bit 0x10 is AI_DIPLO_CROWN_ARMED (FUN_38fd_5930),
 * read as real data below.
 *
 * Real inputs used: euro_relation[] peace bit (resolved, DS -0x77c4),
 * turn/difficulty (col1->head, resolved), the human-nation entry gate
 * (resolved, see the selector table above), and the G-table's already-
 * resolved per-continent colony/land-unit counts (-0x6b1a/-0x6b5a),
 * recomputed locally the same cheap way ai_euro_refresh_continent_stance
 * does rather than reaching into that file's static tables.
 *
 * Genuinely unresolved DS globals stubbed here (documented, not
 * guessed — see euro_diplo_153e_full.md for the full raw citations):
 *   -0x77f8  per-nation flags byte, bit2 (raw 432) - NOT -0x77c4/euro_
 *            relation, a distinct field this project hasn't named
 *   -0x6d68  per-nation "tension" byte (raw 441, 556, 590)
 *   -0x6a4e  per-continent EXPOSED combat value (raw 442+) - distinct
 *            from the already-resolved -0x6e74/-0x6a8e sums this file's
 *            G-table exposes. WIRED 2026-09-09 (audit follow-up B):
 *            the census row (col1_stuff_census.c) carries DOS's real gate
 *            from FUN_4962_0018 (4962:022f-026e) — a unit leaves the row
 *            only when it stands on a settlement AND (ai_plan is 'A'/'G'
 *            OR its nation is human-controlled, the 0x543f class gate).
 *            The earlier reading of "not fortified" as an ORDERS test was
 *            wrong: the byte is +0x314b (ai_plan), not +0x314c (orders).
 *   -0x6ada  per-continent skilled-unit count (raw 454)
 *   0x53c8[] per-nation declare-war cooldown timer (raw 421-424, 436-437)
 *   0xa153   single unresolved byte (raw 509) - no match anywhere else
 *            in this project's docs or tools/address_mapping.csv
 *   0x84fc   indirect royal/crown treasury record, +0x2a/+0x2c halves
 *            (raw 570-584) - the affordability clamp this gates never
 *            fires here (stub keeps the score unclamped by this gate)
 *   FUN_1000_89a4 (table -0x77f1, idx 0x13) - per-nation FF/feature-bit
 *            test (FUNCTION_CATALOG.md: "nation feature/FF bit test");
 *            which specific FF isn't identified, stub reads "absent"
 *   FUN_1000_8714/86b0/8772 - raw 419/430/435, dialog-name-prep side
 *            effects that only feed phase 4's flavor text (out of this
 *            phase's scope); no-ops here
 */

/* Raw 97437-97492 read the FUN_4962_0018 census rows (-0x6b1a colonies,
 * -0x6b5a land units, -0x6a4e exposed combat, -0x6ada skilled units plus
 * colony population), not live recounts. `row` is a [nation*16+cid] table in
 * col1->stuff, filled at each nation's EOT by col1_stuff_census.c. */
static int ai_diplo_153e_census_at(const uint8_t* row, int nation, int continent_id) {
  if (nation < 0 || nation > 3 || continent_id < 0 || continent_id > 15) {
    return 0;
  }
  return row[nation * 16 + continent_id];
}

/*
 * Franklin (FF 0x13) for `n` facing `other`. DOS reads only n's ownership.
 * MOD_AI_IMPROVEMENTS #1986 (not DOS): when either side is an improved nation
 * and `other` holds him too, the two cancel out and normal diplomacy runs.
 */
static int ai_diplo_franklin_edge(const ColonizeTurnContext* ctx, int n, int other) {
  const ColonizeCol1Save* col1 = ctx->col1;
  if (!founding_fathers_nation_has(col1, n, FF_BENJAMIN_FRANKLIN)) {
    return 0;
  }
  return !(founding_fathers_nation_has(col1, other, FF_BENJAMIN_FRANKLIN) &&
           (ai_euro_improved(ctx, n) || ai_euro_improved(ctx, other)));
}

/* #1986: an improved nation's Franklin edge over `other`. The side without
 * him must seek peace; the holder alone decides between war and peace. */
static int ai_diplo_franklin_holds(const ColonizeTurnContext* ctx, int n, int other) {
  return ai_euro_improved(ctx, n) && ai_diplo_franklin_edge(ctx, n, other);
}

Ai153eWorthinessScore ai_diplo_153e_worthiness_score(
  ColonizeTurnContext* ctx, int self, int target, int encounter_unit, int forced_gate
) {
  Ai153eWorthinessScore out;
  out.handled = 0;
  out.worthy = 0;
  out.dominance_bonus = 0;
  out.score = 0;
  out.at_war = 0;
  out.old_stamp = 0;
  out.own_border = 0;
  out.border_value = 0;
  out.any_border = 0;
  out.forced = 0;
  (void)encounter_unit; /* DOS param_4: only read by the demand-goods phase (not ported) */
  if (!ctx || !ctx->col1_ok || !ctx->col1 || !ctx->map || !ctx->colonies || !ctx->units ||
      self < 0 || self >= 4 || target < 0 || target >= 4 || self == target) {
    return out;
  }
  ColonizeCol1Save* col1 = ctx->col1;

  /* raw :97406 entry gate: self > 3 or 0x543f[self] != 0 (an AI self) routes to
   * FUN_5bfb_13b0 (ai_diplo_13b0_treaty_tick) and never scores. */
  if (!col1_nation_is_human(col1, self, ctx->human_nation)) {
    out.handled = 1;
    return out;
  }
  if (col1->head.game_options.woi) {
    return out; /* DS:0x5382 bit0 */
  }

  const ColonizeCol1Nation* nat_target = &col1->nation[target];
  const int difficulty = col1->head.difficulty;
  const int turn = col1->head.turn;

  /* raw 412-428: gate cascade. Unmet pair forces the talk (first contact);
   * a Crown-war stamp (DS:0x53c8[target]) older than 16 turns forces it too
   * and clears the crown-armed bit 0x10 both ways. */
  int gate = forced_gate;
  if ((ai_diplo_read(col1, self, target) & AI_DIPLO_MET) == 0) {
    gate = 1;
  }
  if ((int)col1->head.nation_relation[target] + 0x10 <= turn) {
    gate = 1;
    ai_diplo_clear_both(col1, self, target, AI_DIPLO_CROWN_ARMED);
  }
  const int crown_armed = (ai_diplo_read(col1, self, target) & AI_DIPLO_CROWN_ARMED) != 0;
  if (gate == 0) {
    return out; /* raw: goto LAB_OVL16_L0040__0034de, nothing computed */
  }
  out.handled = 1;

  /* raw 432-438: nation_flags bit 0x04 only feeds phase-4 flavor text; the
   * cooldown stamp is refreshed to the current turn (old value kept). */
  out.old_stamp = (int)col1->head.nation_relation[target];
  col1->head.nation_relation[target] = (int16_t)turn;

  /* raw 439-475: continent loop over the G-table tallies. */
  int dominance_bonus = 0;   /* raw iStack_ce (stack local, asm 5bfb:16c9) */
  int combat_delta_sum = 0;  /* raw local_68 */
  int worthy = 0;             /* raw local_a8 */
  const int target_threshold = (col1->stuff.colony_counts[target] > 1) ? 1 : 0;
  for (int cid = 1; cid < 0xf; ++cid) {
    const ColonizeCol1Stuff* st = &col1->stuff;
    const int target_colonies = ai_diplo_153e_census_at(st->colony_counts_by_continent, target, cid);
    const int target_land_units = ai_diplo_153e_census_at(st->land_unit_counts_by_continent, target, cid);
    const int self_colonies = ai_diplo_153e_census_at(st->colony_counts_by_continent, self, cid);
    const int self_exposed = ai_diplo_153e_census_at(st->field_combat_strength_by_continent, self, cid);
    const int target_exposed = ai_diplo_153e_census_at(st->field_combat_strength_by_continent, target, cid);
    const int self_skilled = ai_diplo_153e_census_at(st->skilled_unit_counts_by_continent, self, cid);
    if (target_threshold < target_colonies && target_land_units < self_exposed) {
      /* OVL16 5bfb:16bd `cmp [0x53a6],1; sbb cl,cl; and cl,1; add cl,1`: shift 2 at difficulty 0, else 1 (port_bugs.md #1136). */
      dominance_bonus += (self_exposed / (target_land_units + 1)) << (difficulty == 0 ? 2 : 1);
    } else {
      if (self_exposed != 0 && target_exposed != 0) {
        worthy = 1;
      }
      if (target_exposed != 0 && self_skilled > 4) {
        worthy = 1;
      }
      int delta;
      if (self_colonies == 0) {
        /* OVL16 5bfb:1786, same idiom: shift 2 when target_colonies == 0, else 1 (#1136). */
        delta = (target_exposed - self_exposed) >> (target_colonies == 0 ? 2 : 1);
      } else if (target_colonies < 2) {
        delta = target_exposed;
      } else {
        delta = target_exposed - self_exposed;
      }
      combat_delta_sum += delta;
    }
  }

  /* raw 476-508: colony loop (DS:0x539e / 0x8542 are the colony count and
   * the selected colony record, +0x1a its owner) — every colony owned by
   * self or target gets the FUN_5bfb_0000 border probe against `target`. */
  int border_value_sum = 0;  /* raw local_b2 */
  int own_border_sum = 0;    /* raw local_8 */
  int any_border = 0;        /* raw local_62 */
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (!c->active || (c->nation_id != self && c->nation_id != target)) {
      continue;
    }
    /* DOS bug (docs/tolerated_dos_bugs_ai.md TB-61): asm 0x1BED-0x1BFF
     * pushes `target` for every colony, so the probe never matches `self`,
     * own_border stays 0 and SIEGES is asked whenever the target's colonies
     * hold fewer than 4 people. The fix probes a target colony for the
     * human's units, as the matched == self branch reads. */
    const int probe_nation = (!dos_buggy_behavior() && c->nation_id == target) ? self : target;
    Ai153eBorderProbe s = ai_diplo_153e_border_probe(ctx, c->x, c->y, probe_nation);
    int value = s.value;
    if (s.matched_target == target) {
      combat_delta_sum += value * 2;
      if (s.colony_military == 0 || s.adjacent_military > 1) {
        if (dominance_bonus != 0) {
          dominance_bonus -= 1;
        }
        worthy = 1;
      }
      const int cid = map_continent_id_at(ctx->map, c->x, c->y);
      if (ai_diplo_153e_census_at(col1->stuff.colony_counts_by_continent, target, cid) == 0) {
        value <<= 1;
      }
      border_value_sum += value;
      any_border = 1;
    }
    if (s.matched_target == self) {
      own_border_sum += value;
      combat_delta_sum += -(s.adjacent_military * 2);
    }
  }
  out.own_border = own_border_sum;
  out.border_value = border_value_sum;
  out.any_border = any_border;

  /* raw 509-521: forced-conflict override. DS:0xa153 = top-ranked nation
   * (FUN_5bfb_00f8 rank table). */
  const int top_ranked = ai_diplo_00f8_top_ranked_nation(col1);
  int forced_conflict = top_ranked == self && turn > 0x4f &&
                        col1->stuff.colony_counts[self] > 3 &&
                        col1->stuff.colony_counts[target] > 1;
  /* raw uStack_ae: direct -0x77c4 read, bit 0x02 = WAR (T1.19 bit map). */
  const int at_war = (nat_target->euro_relation[self] & AI_DIPLO_WAR) != 0;
  const uint8_t self_totals = col1->stuff.field_combat_totals[self];
  const uint8_t target_totals_x3 = (uint8_t)(col1->stuff.field_combat_totals[target] * 3);
  if (forced_conflict || (at_war && self_totals < target_totals_x3)) {
    worthy = 1;
    dominance_bonus = 0;
    const int lo = difficulty * 200 + 100;
    const int hi = 0x26ac;
    if (combat_delta_sum < lo) combat_delta_sum = lo;
    if (combat_delta_sum > hi) combat_delta_sum = hi;
  }

  /* raw 522-527: crown-armed bit (FUN_38fd_5930 @KINGNEWWAR marker). */
  if (crown_armed) {
    worthy = 1;
  }
  if (dominance_bonus != 0) {
    worthy = 0;
  }

  /* raw 528-535: FUN_1000_89a4(self, 0x13) = Franklin owned (#1986: unless
   * an improved target's own Franklin cancels his). */
  const int franklin = ai_diplo_franklin_edge(ctx, self, target);
  int old_stamp = out.old_stamp;
  if (franklin) {
    forced_conflict = 0;
    worthy = 0;
    if (old_stamp < 0) {
      old_stamp = 0;
    }
  }

  /* raw 536-544: difficulty-threshold override, only when not at war. */
  if (!at_war) {
    const int thr = (difficulty - 10) * -10;
    if (thr != turn && turn <= thr) {
      forced_conflict = 0;
      worthy = 0;
      if (old_stamp < 0) {
        old_stamp = 0;
      }
    }
  }
  out.forced = forced_conflict; /* raw iStack_c survives to phase 2's tally gate */

  /* raw 545-563: final scaling. 32-bit here; DOS wraps at 16 bits
   * (dos_bugs_ai.md DB-68). */
  int scaled = ((difficulty + 8) * combat_delta_sum * 10) / 100;
  if (!at_war) {
    combat_delta_sum = scaled >> 2;
    if (old_stamp >= 0) {
      if (turn < 0x32) {
        scaled >>= 1;
      } else if (turn < 100) {
        scaled -= combat_delta_sum;
      }
      combat_delta_sum = scaled;
      if (col1->stuff.colony_counts[self] < 3 && col1->stuff.census_pop_proxy[self] < 8) {
        combat_delta_sum >>= 1;
      }
    }
  } else {
    combat_delta_sum = scaled << 1;
  }

  /* raw 564-566 */
  {
    int v = (int)(((difficulty + 1) * combat_delta_sum) >> 3);
    if (v < 0) v = 0;
    if (v > 400) v = 400;
    combat_delta_sum = v * 50;
  }
  if (crown_armed) {
    combat_delta_sum += (difficulty + 1) * 500;
  }

  /* raw 570-584: affordability clamp against self's own treasury
   * (*0x84fc = the record FUN_281f_0582(self) selected, +0x2a/+0x2c = gold):
   * when the score exceeds the treasury but stays under twice it, and the
   * treasury holds at least 300, round the score down to the treasury in 50s.
   * Strict: asm 5bfb:1a52 `CMP CX,AX; JBE skip` skips when 2*gold <= score. */
  {
    const long gold = (long)europe_nation_gold(ctx->europe, col1, self); /* live purse, #1095 */
    if (gold < (long)combat_delta_sum) {
      if ((long)combat_delta_sum < gold * 2 && gold >= 300) {
        combat_delta_sum = (int)((gold / 50) * 50);
      }
    }
  }

  /* raw 585-588 */
  if (franklin) {
    combat_delta_sum >>= 1;
  }

  /* raw 589-593 */
  if (combat_delta_sum == 0 || target_totals_x3 < self_totals) {
    worthy = 0;
  }

  out.worthy = worthy;
  out.dominance_bonus = dominance_bonus;
  out.score = combat_delta_sum;
  out.at_war = at_war;
  return out;
}

/* ======================================================================
 * FUN_5bfb_153e phases 2-4 — the human x AI-Euro encounter dialog
 * (raw viceroy_unpacked.c:97594-98430), ported 2026-08-27 as a popup
 * state machine: every DOS FUN_2a1f_0688 dialog becomes one
 * AI_POPUP_TAG_DIPLO_TALK popup (payload = stage), its answer resumes the
 * flow in ai_diplo_153e_talk_resume. GAME.TXT tags are the DOS strcpy/
 * strcat products (HELLO+FIRST/AHOY/MEEK/MANLY, PEACE+MEEK/MANLY, ...).
 * @WANTSTUFF goods demand ported 2026-09-06 (see the want_* fields and
 * AI_TALK_ST_WANTSTUFF; incl. the byte-verified DOS Furs stale-index bug).
 * The worthy cascade's other two legs (@WARMANLY post-tribute and @RID)
 * ported 2026-09-08 — see AI_TALK_ST_WORTHY and ai/fa_3f41_recon.md.
 * USA (post-independence) text variants: ai_talk_usa_tag. Still not modeled: the
 * LEADER/KINGS/DEEDS name-prep prefixes are still folded into single-tag
 * bodies (LEADER2 is now resolved and used by the @RID/@WARMANLY/WAR+tone
 * legs, see ai_talk_great_line); unit "encounter direction" stamps (+0x314f).
 * ====================================================================== */
enum {
  AI_TALK_ST_THIRD = 1,
  AI_TALK_ST_PIRACY,
  AI_TALK_ST_SIEGES,
  AI_TALK_ST_TRIBUTE,
  AI_TALK_ST_WANTSTUFF,
  AI_TALK_ST_WORTHY,
  AI_TALK_ST_GIVECASH,
  AI_TALK_ST_PEACEMENU,
  AI_TALK_ST_WITHDRAW,
  AI_TALK_ST_ALLY_PICK,
  AI_TALK_ST_ALLY_PAY,
  AI_TALK_ST_DONE
};

typedef struct Ai153eTalk {
  int active;
  int self;
  int target;
  int unit_id;
  int stage;
  int worthy;      /* raw local_a8 (live) */
  int worthy_end;  /* raw local_94: worthy at the end of phase 1 */
  int manly;       /* raw iVar6 */
  int latch;       /* raw local_b0 */
  int score;       /* raw local_68 */
  int at_war;      /* raw local_ae */
  int old_peace;   /* raw iVar17 (:98056): 0a38(h,t)&0x40 already set at the :97985 check */
  int crown_armed; /* raw local_9e */
  int usa;         /* raw local_9c: target nation_flags & 0x04 (won its independence) */
  int dominance;   /* raw iVar16 */
  int own_border;
  int border_value;
  int any_border;
  int sieges_paid; /* raw local_be */
  int third;       /* raw iVar17: third party to gang up on (-1 none) */
  int forced;      /* raw local_c */
  int ally_pick;
  int ally_cost;
  int withdraw_cost;
  int pending_gold; /* GIVECASH / GIFTS amount */
  /* @WANTSTUFF demand-goods pick (raw :97562-97593): armed only when the
   * encounter's moving unit (DOS param_4) belongs to `target`. */
  int want_cargo;  /* raw iStack_b4: picked cargo index, -1 none */
  int want_amount; /* raw iStack_8a: demanded amount (deficit capped to source stock) */
  int want_src;    /* raw iStack_88: colony on the encounter tile (the human's) */
  int want_dst;    /* raw iStack_64: target's nearest colony (the receiver) */
  int pending; /* stage the last queued talk popup answers (0 = an OK) */
} Ai153eTalk;
static Ai153eTalk s_talk;

/*
 * The ai_contact_* weak fallbacks (tribe_name / alarm_delta_00f2) lived here.
 * Moved to ai_contact_link_stubs.c 2026-09-10: a weak definition in this
 * translation unit shadows the real ai_contact.c one in any static-archive
 * link where nothing else pulls ai_contact.o (unit_ai_diplo via
 * colonize_core), so the "fallback" silently replaced the real function.
 * The slim targets that genuinely build without ai_contact.c now compile the
 * strong stubs file instead.
 */

/*
 * DOS name-prep thunk `FUN_2a1f_0618(slot, base, nation)` — resolved
 * 2026-09-08. The DS bases it is called with are the bare words "LEADER",
 * "LEADER2", "KINGS" and "DEEDS" (VICEROY.EXE DS 0x18bb/0x18c1/0x1938/
 * 0x1949/0x197c, EXE offset 121248+addr); the thunk prepends "GREAT", so
 * they resolve to the GAME.TXT sections @GREATLEADER / @GREATLEADER2 /
 * @GREATKINGS / @GREATDEEDS — four lines each, one per Euro nation
 * (GAME.TXT:2160-2190). @GREATLEADER2 is "the Queen / the King / the Pope /
 * the Stadtholder", which is what @RID's and @WARMANLY's %STRING0 is.
 * Returns NULL when the section is absent (test fixtures ship a stub
 * GAME.TXT) so callers fall back to the folded nation name.
 */
/* ===================== AI talk session helpers: names, gold, rng, unit recall & choice UI (ai_talk_great_line .. ai_talk_choice) ===================== */
static const char* ai_talk_great_line(ColonizeTurnContext* ctx, const char* section, int nation) {
  if (!ctx || !ctx->messages || nation < 0 || nation >= 4) {
    return NULL;
  }
  /* dos_bugs_ai.md DB-116: a free nation's @WORTHY / @WAR* name their
   * President (data/mods @MODGREATLEADER2USA), not the European crown. */
  if (s_talk.usa && nation == s_talk.target && strcmp(section, "GREATLEADER2") == 0) {
    const char* pres = assets_msg_line_or(ctx->messages, "MODGREATLEADER2USA", 0, NULL);
    if (pres && pres[0]) {
      return pres;
    }
  }
  const ColonizeMsgSection* sec = assets_msg_find(ctx->messages, section);
  if (!sec) {
    return NULL;
  }
  int idx = 0;
  for (int i = 0; i < sec->line_count; ++i) {
    const char* line = sec->lines[i];
    if (!line || line[0] == '\0' || line[0] == ';' || line[0] == '@') {
      continue;
    }
    if (idx == nation) {
      return line;
    }
    idx++;
  }
  return NULL;
}

static const char* ai_talk_name(ColonizeTurnContext* ctx, int n) {
  if (n >= 4 && n <= 11) {
    return ai_contact_tribe_name(n);
  }
  return ai_diplo_rival_name(ctx->col1, n);
}
/* FUN_281f_0a1a form: tribe plural (@TRIBES column 0) / WoI-aware Euro plural. */
static const char* ai_talk_plural(ColonizeTurnContext* ctx, int n) {
  if (n >= 4 && n <= 11) {
    return reports_tribe_display_name(n - 4);
  }
  return reports_nation_plural_woi(ctx->col1, n);
}
static void ai_talk_gold(ColonizeTurnContext* ctx, int from, int to, int amount) {
  if (amount <= 0) {
    return;
  }
  /* Audit G3: deltas on both nations through the one door; the old
   * ai_talk_sync_gold copied the record over the live purse. Both ids are
   * Euro nations here (ai_diplo_153e_encounter rejects target > 3). */
  europe_nation_gold_add(ctx->europe, ctx->col1, from, -(long)amount);
  europe_nation_gold_add(ctx->europe, ctx->col1, to, (long)amount);
}
static int ai_talk_franklin(ColonizeTurnContext* ctx, int n, int other) {
  return ai_diplo_franklin_edge(ctx, n, other);
}
static int ai_talk_peace(ColonizeTurnContext* ctx, int a, int b) {
  return (ai_diplo_read(ctx->col1, a, b) & AI_DIPLO_PEACE) != 0;
}
/* 0a38(a, b) & 0x20 for Euro and tribe peers alike (raw 97726, 98266-98274,
 * 98302): a tribe peer reads nation[a].relation_by_indian[b - 4]. */
static int ai_talk_met(ColonizeTurnContext* ctx, int a, int b) {
  return (ai_diplo_read(ctx->col1, a, b) & AI_DIPLO_MET) != 0;
}
static int ai_talk_rng(ColonizeTurnContext* ctx, int lo, int hi) {
  return ctx->rng ? dos_rng_range(ctx->rng, lo, hi) : lo;
}

/* Send a unit to Europe (FUN_281f_0880/0920+0948 teleport to the nation's
 * Europe tile). Human ships/dock units go through the Europe screen. */
static void ai_talk_unit_to_europe(ColonizeTurnContext* ctx, int unit_id) {
  ColonizeUnit* u = units_get(ctx->units, unit_id);
  if (!u || !u->active) {
    return;
  }
  const int human = ctx->human_nation;
  if (u->nation_id == human && ctx->europe) {
    if (units_is_sea(ctx->units, unit_id)) {
      int types[COLONIZE_UNIT_CARGO_MAX];
      int profs[COLONIZE_UNIT_CARGO_MAX];
      int hold_t[COLONIZE_UNIT_CARGO_MAX];
      int hold_a[COLONIZE_UNIT_CARGO_MAX];
      int n = 0;
      int type_index = -1;
      char name[48];
      /* Snapshot the passengers' professions BEFORE the despawn frees them —
       * same order as the type export, so europe_harbor_push_ex can carry
       * the @JOB through the way the Expected mirror does (smell audit
       * 2026-09-10 G10; without it a gifted ship's passengers arrived
       * labelled with the bare unit name). */
      units_export_cargo_professions(ctx->units, unit_id, profs, COLONIZE_UNIT_CARGO_MAX);
      /* FUN_281f_0880 -> FUN_1427_0362 only moves the hull (023a/02ca); its own
       * +0x314d/+0x314e return tile stays, and FUN_48d3_0346 later sails from it
       * (port_bugs #1312/#1361). Keep it on the harbor slot. */
      const int gx = u->goto_x;
      const int gy = u->goto_y;
      /* +0x3148 0x40 (the Crown's gift) rides the record too; DOS never clears it. */
      const bool royal_gift = (u->col1_flags15 & 0x40u) != 0;
      if (ctx->europe->harbor_ships < EUROPE_HARBOR_MAX && units_despawn_ship_with_cargo(
            ctx->units, unit_id, &type_index, name, sizeof(name), types, &n,
            COLONIZE_UNIT_CARGO_MAX, hold_t, hold_a, COLONIZE_UNIT_CARGO_MAX
          ) && europe_harbor_push_ex(
            ctx->europe, type_index, name, types, profs, n, hold_t, hold_a
          )) {
        EuropeHarborShip* hs = &ctx->europe->harbor[ctx->europe->harbor_ships - 1];
        hs->royal_gift = royal_gift;
        if (gx > 0 && gy > 0 && gx != UNITS_GOTO_NONE && gy != UNITS_GOTO_NONE) {
          hs->exit_x = gx;
          hs->exit_y = gy;
          hs->exit_east = europe_exit_east_of(ctx->map, gx);
        }
      }
      return;
    }
    if (europe_dock_push_load(ctx->europe, units_display_name(ctx->units, u), u->profession)) {
      ctx->europe->dock[ctx->europe->dock_count - 1].artillery =
        units_type_kind(units_type(ctx->units, u->type_index)) == UNITS_KIND_ARTILLERY;
      /* FUN_281f_0880 relinks the record itself: its +0x3148 bit7 stays. */
      ctx->europe->dock[ctx->europe->dock_count - 1].damaged = (u->col1_flags15 & 0x80u) != 0;
      (void)units_despawn(ctx->units, unit_id);
    }
    return;
  }
  /* DOS-LITERAL FUN_5bfb_153e raw 98203-98207 (asm 5bfb:2bfa-2c10):
   * FUN_281f_0880(unit, n - 0x14, n - 0x14) relinks it as the newest record
   * on the nation's Europe dock (236+n), then +0x314d/e = the nation's
   * landfall (-0x77c6/-0x77c5). Orders and MP are left alone. A passenger
   * leaves its hull first (DOS unlinks it from the hull's tile chain). */
  if (u->aboard_ship_id >= 0) {
    (void)units_unboard(ctx->units, unit_id);
  }
  const int ox = u->x;
  const int oy = u->y;
  u->x = EUROPE_PARK_XY + u->nation_id;
  u->y = EUROPE_PARK_XY + u->nation_id;
  if (ctx->col1 && u->nation_id >= 0 && u->nation_id < 4) {
    u->goto_x = (int)ctx->col1->nation[u->nation_id].return_from_europe_x;
    u->goto_y = (int)ctx->col1->nation[u->nation_id].return_from_europe_y;
  }
  units_tile_stack_arrive(ctx->units, unit_id);
  units_occupancy_notify_placed(ctx->units, ox, oy, u->x, u->y);
}

/* Land units of `who` adjacent to a colony of `near` go to Europe. Returns
 * the count moved. FUN_5bfb_153e has two such loops:
 *   SIEGES  raw 97857-97884 (human units): only attack byte > 1 (raw 97862);
 *   peace-menu withdraw raw 98181-98212 (AI units, asm 5bfb:2c17-2c40): any
 *   non-ship type, no attack test (`armed_only` = 0).
 * Both gate on FUN_281f_0302 (on-map) at the unit's own x/y; a passenger
 * shares its hull's tile in DOS, so it passes in both loops (neither tests
 * the chain). */
static int ai_talk_withdraw(ColonizeTurnContext* ctx, int who, int near_nation, int armed_only) {
  int moved = 0;
  /* Slot walk, `u->id` to units_is_sea — see ai_diplo_wake_border_garrisons. */
  for (int i = 0; i < units_slot_end(ctx->units); ++i) {
    const ColonizeUnit* u = &ctx->units->units[i];
    if (!u->active || u->nation_id != who || units_is_sea(ctx->units, u->id)) {
      continue;
    }
    /* A passenger's x/y mirror its hull's (units_move.c), as in DOS. */
    if (u->x >= 200 || u->y >= 200) {
      continue;
    }
    const ColonizeUnitType* t = units_type(ctx->units, u->type_index);
    if (!t || (armed_only && t->attack <= 1)) {
      continue;
    }
    int adjacent = 0;
    for (int d = 0; d < 8 && !adjacent; ++d) {
      const int cid = colonies_id_at(ctx->colonies, u->x + MAP_DIR8_DX[d], u->y + MAP_DIR8_DY[d]);
      const ColonizeColony* c = cid >= 0 ? colonies_get(ctx->colonies, cid) : NULL;
      if (c && c->active && c->nation_id == near_nation) {
        adjacent = 1;
      }
    }
    if (adjacent) {
      ai_talk_unit_to_europe(ctx, u->id);
      moved++;
    }
  }
  return moved;
}

static void ai_talk_body(
  ColonizeTurnContext* ctx, const char* tag, const PopupMsgTokens* tok,
  char* out, size_t out_size
) {
  popup_msg_fill(ctx->messages, tag, tok, "", out, out_size);
}

/*
 * The USA text leg (raw local_9c, set when the target nation won its own
 * independence). FUN_5bfb_153e swaps the GAME.TXT tag and, per site, %STRING0:
 *   HELLO*            strcpy 0x18d8 HELLOUSA (raw :97720)
 *   APOSTATES, RID    strcat 0x17e8 "USA" (raw :97736, :97968)
 *   HEATHEN, PIRACY, SIEGES, TRIBUTE, WANTSTUFF
 *                     strcat "USA" + 0416(0, target country) (raw :97749, :97787,
 *                     :97844, :97907, :97939)
 *   [OLD]PEACE*       strcpy 0x198d PEACEUSA + 0416(0, target country),
 *                     0438(1, 0a1a(human)) (raw :98082-98086)
 * Every other tag passes unchanged.
 */
static const char* ai_talk_usa_tag(
  ColonizeTurnContext* ctx, const char* tag, PopupMsgTokens* tok, char* buf, size_t buf_size
) {
  if (!s_talk.usa || !tag) {
    return tag;
  }
  const char* country = col1_player_country_name(ctx->col1, s_talk.target);
  if (strncmp(tag, "HELLO", 5) == 0) {
    return "HELLOUSA";
  }
  if (strncmp(tag, "PEACE", 5) == 0 || strncmp(tag, "OLDPEACE", 8) == 0) {
    tok->string0 = country;
    tok->string1 = ai_talk_plural(ctx, s_talk.self);
    return "PEACEUSA";
  }
  static const char* const k_country0[] = {"HEATHEN", "PIRACY", "SIEGES", "TRIBUTE", "WANTSTUFF"};
  for (size_t i = 0; i < sizeof(k_country0) / sizeof(k_country0[0]); ++i) {
    if (strcmp(tag, k_country0[i]) == 0) {
      tok->string0 = country;
      snprintf(buf, buf_size, "%sUSA", tag);
      return buf;
    }
  }
  if (strcmp(tag, "APOSTATES") == 0 || strcmp(tag, "RID") == 0) {
    snprintf(buf, buf_size, "%sUSA", tag);
    return buf;
  }
  return tag;
}

static void ai_talk_ok(
  ColonizeTurnContext* ctx, const char* tag, const PopupMsgTokens* tok_in
) {
  PopupMsgTokens usa_tok = *tok_in;
  char usa_tag[32];
  tag = ai_talk_usa_tag(ctx, tag, &usa_tok, usa_tag, sizeof(usa_tag));
  const PopupMsgTokens* tok = &usa_tok;
  char body[AI_POPUP_BODY_LEN];
  ai_talk_body(ctx, tag, tok, body, sizeof(body));
  s_talk.pending = 0;
  (void)ai_popup_enqueue_ok_ctx(
    ctx->ai_popups, AI_POPUP_TAG_DIPLO_TALK, s_talk.self, s_talk.target, 0,
    NULL, body
  );
  /* DOS FUN_2a1f_0688: every 153e audience popup wears the ruler MYR{nation}
   * — except sections DOS shows via FUN_281f_0652 with their own MSS figure
   * (e.g. @DECLAREWAR), which keep it. */
  if (popup_msg_mss_index_for_section(tag) < 0) {
    ai_popup_set_last_graphic_myr(ctx->ai_popups, s_talk.target);
  }
}

/* Enqueue a CHOICE for `stage`; labels from GAME.TXT when present. */
static void ai_talk_choice(
  ColonizeTurnContext* ctx, const char* tag, const PopupMsgTokens* tok_in,
  const char* const* fallback_labels, int count, int stage
) {
  PopupMsgTokens usa_tok = *tok_in;
  char usa_tag[32];
  tag = ai_talk_usa_tag(ctx, tag, &usa_tok, usa_tag, sizeof(usa_tag));
  const PopupMsgTokens* tok = &usa_tok;
  char body[AI_POPUP_BODY_LEN];
  ai_talk_body(ctx, tag, tok, body, sizeof(body));
  char buf[AI_POPUP_CHOICE_MAX][AI_POPUP_CHOICE_LEN];
  const ColonizeMsgSection* sec = ctx->messages ? assets_msg_find(ctx->messages, tag) : NULL;
  const int nch = sec ? popup_msg_choices(sec, buf, AI_POPUP_CHOICE_MAX) : 0;
  const char* labels[AI_POPUP_CHOICE_MAX];
  int ids[AI_POPUP_CHOICE_MAX];
  char filled[AI_POPUP_CHOICE_MAX][AI_POPUP_CHOICE_LEN];
  for (int i = 0; i < count && i < AI_POPUP_CHOICE_MAX; ++i) {
    const char* src = (nch >= count) ? buf[i] : fallback_labels[i];
    popup_msg_apply_tokens(filled[i], sizeof(filled[i]), src, tok);
    labels[i] = filled[i];
    ids[i] = i + 1;
  }
  s_talk.pending = stage;
  (void)ai_popup_enqueue_choice_ctx(
    ctx->ai_popups, AI_POPUP_TAG_DIPLO_TALK, s_talk.self, s_talk.target, stage,
    NULL, body, labels, ids, count
  );
  if (popup_msg_mss_index_for_section(tag) < 0) {
    ai_popup_set_last_graphic_myr(ctx->ai_popups, s_talk.target);
  }
}

/* ===================== AI talk stage machine: peace offer, tribute, worthiness, alliance (ai_talk_finish .. ai_talk_resume) ===================== */
static void ai_talk_advance(ColonizeTurnContext* ctx);

/* DOS-LITERAL FUN_5bfb_153e raw 98414-98425: shared audience exit,
 * including the AI branch that calls 13b0 then jumps to LAB_30de. */
static void ai_diplo_153e_finish_timer(ColonizeTurnContext* ctx, int self, int target) {
  if (!ctx || !ctx->col1 || self < 0 || self >= 4 || target < 0 || target >= 4)
    return;
  if (ai_talk_peace(ctx, self, target)) {
    int cool = (6 - (int)ctx->col1->head.difficulty) * 2;
    if (ai_talk_franklin(ctx, self, target)) cool >>= 1;
    ctx->col1->nation[target].treaty_timer[self] = (uint8_t)cool;
  }
}

static void ai_talk_finish(ColonizeTurnContext* ctx) {
  Ai153eTalk* k = &s_talk;
  ColonizeCol1Save* col1 = ctx->col1;
  /* raw LAB_5bfb_30ca/30de: amicable latch + treaty cooldown. */
  if (k->latch) {
    uint8_t* f = ai_diplo_flag_byte(col1, k->target, k->self);
    if (f) {
      *f = (uint8_t)(*f | 0x08);
    }
  }
  ai_diplo_153e_finish_timer(ctx, k->self, k->target);
  k->active = 0;
}

/* @WORTHY accepted (local_a == 1, raw 97995-98004). */
static void ai_talk_sign_worthy(ColonizeTurnContext* ctx) {
  Ai153eTalk* k = &s_talk;
  /* FUN_5bfb_153e raw 98003: caseD_10(h, t, 0x40) only. WAR 0x02
   * survives the treaty and drives the next audience (raw 97509). The
   * fort (FUN_364b_03f6 raw 57082) and move gates read PEACE, so
   * port_bugs.md #465 needs no clear here. */
  ai_diplo_or_both(ctx->col1, k->self, k->target, (uint8_t)(AI_DIPLO_PEACE | AI_DIPLO_MET));
  ctx->col1->head.nation_relation[k->target] = (int16_t)(ctx->col1->head.turn + 0x10);
  k->stage = AI_TALK_ST_PEACEMENU;
}

/* The "not worthy" peace negotiation (raw :98060-98170) after the demands. */
static void ai_talk_peace_offer(ColonizeTurnContext* ctx) {
  Ai153eTalk* k = &s_talk;
  PopupMsgTokens tok;
  memset(&tok, 0, sizeof(tok));
  /* port_bugs.md #474: raw :97987-97992 — %STRING0 = 0618(0, "LEADER2", target)
   * = @GREATLEADER2 ("rightfully ours by order of the Queen"), not the
   * nation adjective; %STRING1/2 = 09a4(human) / 09a4(target). */
  const char* leader2 = ai_talk_great_line(ctx, "GREATLEADER2", k->target);
  tok.string0 = leader2 ? leader2 : "";
  tok.string1 = ai_talk_name(ctx, k->self);
  tok.string2 = ai_talk_name(ctx, k->target);
  if (ai_talk_peace(ctx, k->self, k->target)) {
    k->stage = AI_TALK_ST_PEACEMENU;
    return;
  }
  if (k->usa && !ai_talk_franklin(ctx, k->self, k->target)) {
    /* raw 97991-97994: the USA leg sets local_a = 1 without the dialog.
     * Not when Franklin forced the offer: the human is asked (dos_bugs_ai.md DB-116). */
    ai_talk_sign_worthy(ctx);
    return;
  }
  static const char* const no_fallback[2] = {"", ""};
  k->stage = AI_TALK_ST_WORTHY;
  /* #1986: an improved target holding Franklin over the human offers this
   * partition as his choice; the human may only accept ("Yes"). */
  const int count = ai_diplo_franklin_holds(ctx, k->target, k->self) ? 1 : 2;
  ai_talk_choice(ctx, "WORTHY", &tok, no_fallback, count, AI_TALK_ST_WORTHY);
}

/* ai_talk_advance is a state machine over Ai153eTalk stages; each stage below
 * mirrors one `case` arm from the original monolithic switch, split out for
 * the big-function rule. A helper returns AI_TALK_STEP_RETURN where the
 * original case body executed `return;` (a popup was queued) and
 * AI_TALK_STEP_CONTINUE where it executed `break;` (fall through to the next
 * stage in the same guarded loop iteration). No logic moved or reordered. */
typedef enum {
  AI_TALK_STEP_CONTINUE = 0,
  AI_TALK_STEP_RETURN,
} AiTalkStepStatus;

static AiTalkStepStatus ai_talk_stage_third(
  ColonizeTurnContext* ctx, Ai153eTalk* k, const PopupMsgTokens* tok, int h, int t
) {
  k->stage = AI_TALK_ST_PIRACY;
  /* raw :97662: `(-1 < iStack_ca) && (uStack_9e == 0)` — the crown-armed
   * marker suppresses the third-party demand too. */
  if (k->third >= 0 && !k->crown_armed && ai_talk_met(ctx, h, k->third)) {
    PopupMsgTokens third_party_tokens = *tok;
    /* HEATHEN (raw 97741-97748): %STRING1 = 09a4(tribe), %STRING0 = the
     * FUN_281f_0a1a plural ("The {Sioux} are a harmless..."); the USA leg
     * swaps %STRING0 for the target country (ai_talk_usa_tag). */
    third_party_tokens.string0 = k->third >= 4 ? ai_talk_plural(ctx, k->third)
                                               : ai_talk_name(ctx, k->third);
    /* GAME.TXT @MEEKNESS: row 0 = "request", row 1 = "demand". */
    third_party_tokens.string1 = k->third >= 4
      ? ai_talk_name(ctx, k->third)
      : assets_msg_line_or(ctx->messages, "MEEKNESS", k->manly ? 1 : 0, "");
    static const char* const lab_a[2] = {"", ""};
    if (k->third < 4) {
      ai_talk_choice(ctx, "APOSTATES", &third_party_tokens, lab_a, 2, AI_TALK_ST_THIRD);
    } else {
      ai_talk_choice(ctx, "HEATHEN", &third_party_tokens, lab_a, 2, AI_TALK_ST_THIRD);
    }
    return AI_TALK_STEP_RETURN;
  }
  return AI_TALK_STEP_CONTINUE;
}

/* FUN_5bfb_153e raw 97778-97781 / 97833-97837 / 97898-97902: PIRACY, SIEGES and TRIBUTE
 * set %STRING0 = 0618(0, "LEADER", target) = @GREATLEADER ("Our King"), %STRING1 =
 * 09a4(human); %STRING2 = the target's player.country_name ("New France") for PIRACY
 * and TRIBUTE, 09a4(target) for SIEGES. */
static PopupMsgTokens ai_talk_leader_tok(
  ColonizeTurnContext* ctx, const PopupMsgTokens* tok, int t, bool country
) {
  PopupMsgTokens lt = *tok;
  const char* leader = ai_talk_great_line(ctx, "GREATLEADER", t);
  lt.string0 = leader ? leader : "";
  /* PIRACY / SIEGES %STRING3: thunk_FUN_2a1f_0642(3, local_d4) (asm 5bfb
   * listing 164188 / 164329) passes the tone flag itself, where APOSTATES
   * passes (local_d4 < 1) (164056). FUN_5bfb_1092 reads @MEEKNESS row 0
   * for a nonzero flag, so a MANLY AI "request"s here and a MEEK one
   * "demand"s. TRIBUTE has no %STRING3. */
  lt.string3 = assets_msg_line_or(ctx->messages, "MEEKNESS", s_talk.manly ? 0 : 1, "");
  if (country) {
    lt.string2 = col1_player_country_name(ctx->col1, t);
  }
  return lt;
}

static AiTalkStepStatus ai_talk_stage_piracy(
  ColonizeTurnContext* ctx, Ai153eTalk* k, const PopupMsgTokens* tok, int h, int t
) {
  ColonizeCol1Save* col1 = ctx->col1;
  k->stage = AI_TALK_ST_SIEGES;
  const int alert = (ai_diplo_read(col1, t, h) & AI_DIPLO_PRIVATEER_SIGHTED) != 0;
  if (alert && !k->crown_armed && col1->stuff.unit_type_counts[h][16] != 0) {
    static const char* const lab[2] = {"", ""};
    const PopupMsgTokens lt = ai_talk_leader_tok(ctx, tok, t, true);
    ai_talk_choice(ctx, "PIRACY", &lt, lab, 2, AI_TALK_ST_PIRACY);
    return AI_TALK_STEP_RETURN;
  }
  return AI_TALK_STEP_CONTINUE;
}

static AiTalkStepStatus ai_talk_stage_sieges(
  ColonizeTurnContext* ctx, Ai153eTalk* k, const PopupMsgTokens* tok, int h, int t
) {
  ColonizeCol1Save* col1 = ctx->col1;
  k->stage = AI_TALK_ST_TRIBUTE;
  if (!k->crown_armed) {
    const int quarter = (int)col1->stuff.colony_pop_totals[t] >> 2;
    /* TB-61: with no human force next to its colonies (own_border 0) the
     * fix never asks; a colony total under 4 makes the quarter 0. */
    int ask = k->own_border >= quarter && (dos_buggy_behavior() || k->own_border > 0);
    if (!ask && k->own_border > 12 && ai_talk_rng(ctx, 0, 4) == 0) {
      ask = 1;
    }
    if (ask) {
      static const char* const lab[2] = {"", ""};
      const PopupMsgTokens lt = ai_talk_leader_tok(ctx, tok, t, false);
      ai_talk_choice(ctx, "SIEGES", &lt, lab, 2, AI_TALK_ST_SIEGES);
      return AI_TALK_STEP_RETURN;
    }
  }
  return AI_TALK_STEP_CONTINUE;
}

static AiTalkStepStatus ai_talk_stage_tribute(
  ColonizeTurnContext* ctx, Ai153eTalk* k, const PopupMsgTokens* tok, int h, int t
) {
  k->stage = AI_TALK_ST_WANTSTUFF;
  if (k->score != 0 && k->manly &&
      /* OVL16 5bfb:240b-241e (raw 97894-97897): gold strictly above the score (#1138). */
      europe_nation_gold(ctx->europe, ctx->col1, h) > (uint32_t)k->score) {
    PopupMsgTokens tt = ai_talk_leader_tok(ctx, tok, t, true);
    tt.number0 = k->score;
    tt.has_number0 = true;
    static const char* const lab[2] = {"", ""};
    ai_talk_choice(ctx, "TRIBUTE", &tt, lab, 2, AI_TALK_ST_TRIBUTE);
    return AI_TALK_STEP_RETURN;
  }
  return AI_TALK_STEP_CONTINUE;
}

static AiTalkStepStatus ai_talk_stage_wantstuff(
  ColonizeTurnContext* ctx, Ai153eTalk* k, const PopupMsgTokens* tok, int h, int t
) {
  /*
   * @WANTSTUFF (raw :97896-97930, msg ids 0x191e LEADER2 + 0x1926):
   * gate = manly && score != 999 (tribute dialog not shown — raw sets
   * uStack_68 = 999 unconditionally after TRIBUTE) && a cargo was
   * picked in the encounter's demand phase (only armed when the
   * encounter's moving unit belongs to `target`). Tokens: NUMBER0 =
   * amount, STRING1 = the picked @CARGO name, STRING2 = target.
   */
  k->stage = AI_TALK_ST_WORTHY;
  if (k->manly && k->score != 999 && k->want_cargo >= 0 && ctx->colonies) {
    PopupMsgTokens tw = *tok;
    /* port_bugs.md #474: raw :97931 — %STRING0 = 0618(0, "LEADER2", target) =
     * @GREATLEADER2 ("rightfully ours by order of the King"). */
    const char* wl2 = ai_talk_great_line(ctx, "GREATLEADER2", t);
    tw.string0 = wl2 ? wl2 : "";
    tw.number0 = k->want_amount;
    tw.has_number0 = true;
    /* reports_cargo_display_name hands back reports.c's shared NAMES
     * scratch and ai_talk_name looks a name up too, so copy first. */
    char want_nm[32];
    str_copy_trunc(want_nm, sizeof(want_nm), reports_cargo_display_name(k->want_cargo));
    tw.string1 = want_nm;
    tw.string2 = ai_talk_name(ctx, t);
    static const char* const lab[2] = {
      "",
      ""
    };
    ai_talk_choice(ctx, "WANTSTUFF", &tw, lab, 2, AI_TALK_ST_WANTSTUFF);
    return AI_TALK_STEP_RETURN;
  }
  return AI_TALK_STEP_CONTINUE;
}

static AiTalkStepStatus ai_talk_stage_worthy(
  ColonizeTurnContext* ctx, Ai153eTalk* k, const PopupMsgTokens* tok, int h, int t
) {
  ColonizeCol1Save* col1 = ctx->col1;
  /* raw :98047-98062 provoke; then the peace negotiation for !worthy. */
  /* Franklin: DOS tests FF 0x13 on param_2 only (raw 97524 zeroes worthy for
   * the owner, ported in the kernel); the old "either side" peace arm here
   * was invented (port_bugs.md #472). */
  if (k->worthy) {
    /*
     * The three-leg "worthy" cascade, raw :97954-97982 (cross-checked
     * against the OVL16 listing, `LAB_OVL16_L0040__0029fc`, in
     * euro_diplo_153e_full.md:1313-1340). Ghidra inverts the guard
     * (`if (local_a8 == 0) { if (local_a8 != 0) ... }`); the real shape
     * is:
     *   if (worthy && at_peace && score >= 0x65)  -> @PROVOKE, war
     *   else if (worthy && score == 999)          -> @WARMANLY, war
     *   else if (worthy)                          -> @RID, no war
     * Only the @PROVOKE leg was ported before 2026-09-08, so a worthy
     * AI that had run a @TRIBUTE dialog (which latches score = 999)
     * silently skipped its war declaration and @RID never fired at all.
     *
     * Tokens for the two new legs, from the DOS operands:
     *   %STRING0 = FUN_2a1f_0618(0, "LEADER2", target) = @GREATLEADER2
     *              line for the target ("the King", ...)
     *   %STRING1 = FUN_281f_0416(1, target*0x34 + 0x5426) = the TARGET's
     *              player.country_name. DS players base is 0x540e
     *              (player.name; the greeting appends
     *              param_2*0x34 + 0x540e at raw :97700) and country_name
     *              sits at +0x18 = 0x5426; anchored independently on
     *              unknown06 at nation*0x34 + 0x543e (col1_save.h) and
     *              on COLONY00.SAV (head 158 bytes, players at file
     *              0x9e, country_name at 0xb6, DS base 0x5370).
     *              (raw 97702 pushes 1, target*0x34+0x5426). ai_talk_name
     *              would give the @NATIONALITY adjective instead
     *              (port_bugs.md #1123), so read the record field directly.
     */
    const char* leader2 = ai_talk_great_line(ctx, "GREATLEADER2", t);
    PopupMsgTokens tr = *tok;
    tr.string0 = leader2 ? leader2 : ai_talk_name(ctx, t);
    tr.string1 = (t >= 0 && t < 4 && col1) ? col1_player_country_name(col1, t) : ai_talk_name(ctx, t);
    if (ai_talk_peace(ctx, h, t) && k->score >= 0x65) {
      ai_talk_ok(ctx, "PROVOKE", tok);
      ai_diplo_clear_both(col1, h, t, AI_DIPLO_PEACE);
    } else if (k->score == 999) {
      /*
       * Post-@TRIBUTE war declaration. DOS pushes the literal DS tag
       * 0x1940 "WARMANLY" here — no MEEK variant and no +USA suffix,
       * unlike the WAR+tone site in the @GIVECASH tail.
       */
      sound_set_bgm(4); /* asm 164668: PUSH 4; CALLF 281f_04ac (war music) */
      ai_talk_ok(ctx, "WARMANLY", &tr);
      ai_diplo_clear_both(col1, h, t, AI_DIPLO_PEACE);
    } else {
      /*
       * @RID (+ "USA" when the target won its own independence:
       * ai_talk_usa_tag).  Ultimatum only: DOS changes no relation bit
       * on this leg.
       */
      ai_talk_ok(ctx, "RID", &tr);
    }
    k->stage = AI_TALK_ST_PEACEMENU;
    return AI_TALK_STEP_CONTINUE;
  }
  if (ai_talk_peace(ctx, h, t)) {
    /* raw :97985-97988 -> LAB_5bfb_286c: the treaty predates this audience,
     * the only path that sets the DS:0x1984 "OLDPEACE" prefix (#1473). */
    k->old_peace = 1;
    k->stage = AI_TALK_ST_PEACEMENU;
    return AI_TALK_STEP_CONTINUE;
  }
  ai_talk_peace_offer(ctx);
  if (k->stage == AI_TALK_ST_WORTHY) {
    return AI_TALK_STEP_RETURN; /* CHOICE queued */
  }
  return AI_TALK_STEP_CONTINUE;
}

static AiTalkStepStatus ai_talk_stage_givecash(
  ColonizeTurnContext* ctx, Ai153eTalk* k, const PopupMsgTokens* tok, int h, int t
) {
  /* reached only via a "No" to WORTHY: offer cash when not at war. */
  k->stage = AI_TALK_ST_PEACEMENU;
  if (!k->at_war) {
    int offer = (k->dominance - 2) * 2;
    const int cap = (int)(europe_nation_gold(ctx->europe, ctx->col1, t) / 100u);
    if (offer < 0) offer = 0;
    if (offer > cap) offer = cap;
    offer *= 100;
    if (offer > 0) {
      PopupMsgTokens tt = *tok;
      tt.number0 = offer;
      tt.has_number0 = true;
      k->pending_gold = offer;
      static const char* const lab[2] = {"", ""};
      ai_talk_choice(ctx, "GIVECASH", &tt, lab, 2, AI_TALK_ST_GIVECASH);
      return AI_TALK_STEP_RETURN;
    }
  }
  if (!ai_talk_peace(ctx, h, t)) {
    /*
     * WAR+tone tail, raw :98040-98047. DOS pushes the same operand pair
     * as the @RID/@WARMANLY legs above — 0618(0,"LEADER2",target) and
     * 0416(1, target*0x34 + 0x5426) — so %STRING1 is the TARGET's
     * country_name ("...drive you from the shores of {%STRING1}"), not
     * the human's (which is what the shared `tok` carries). Fixed
     * 2026-09-08 with the cascade port.
     */
    const char* wl2 = ai_talk_great_line(ctx, "GREATLEADER2", t);
    PopupMsgTokens tw = *tok;
    tw.string0 = wl2 ? wl2 : ai_talk_name(ctx, t);
    tw.string1 = (t >= 0 && t < 4 && ctx->col1) ? col1_player_country_name(ctx->col1, t) : ai_talk_name(ctx, t);
    sound_set_bgm(4); /* asm 164865: PUSH 4; CALLF 281f_04ac (war music) */
    ai_talk_ok(ctx, k->manly ? "WARMANLY" : "WARMEEK", &tw);
  }
  return AI_TALK_STEP_CONTINUE;
}

static AiTalkStepStatus ai_talk_stage_peacemenu(
  ColonizeTurnContext* ctx, Ai153eTalk* k, const PopupMsgTokens* tok, int h, int t
) {
  k->stage = AI_TALK_ST_DONE;
  if (ai_talk_peace(ctx, h, t)) {
    ai_diplo_wake_border_garrisons(ctx, h, t);
    ai_diplo_wake_border_garrisons(ctx, t, h);
    if (!k->worthy) {
      /* raw :98053-98057/:98075: "OLDPEACE" (0x1984) only when the treaty
       * existed on entry, else "PEACE" (0x1964, a treaty signed this
       * audience); the WAR bit plays no part (port_bugs.md #1473). */
      const char* tag = !k->old_peace ? (k->manly ? "PEACEMANLY" : "PEACEMEEK")
                                      : (k->manly ? "OLDPEACEMANLY" : "OLDPEACEMEEK");
      static const char* const lab[4] = {"", "", "", ""};
      /* raw :98071-98074: 0438(0, 09a4(self)), 0438(1, 09a4(target)) — the
       * reverse of the shared tok ("Go in peace, {target} brothers"). */
      PopupMsgTokens tp = *tok;
      tp.string0 = ai_talk_name(ctx, h);
      tp.string1 = ai_talk_name(ctx, t);
      /* port_bugs.md #474: raw :98076-98079 — the OLDPEACE* leg (iVar17, set with
       * the DS:0x1984 "OLD" prefix at raw :98056) also fills %STRING2 = the
       * difficulty title (`*(0x53a6*2 - 0x7c6c)`) and %STRING3 = the HUMAN's
       * player.name (param_2*0x34 + 0x540e): "their wise leader Viceroy
       * Christopher Columbus". The shared tok's target name / @MEEKNESS word
       * used to leak in ("their wise leader English request"). */
      if (k->old_peace) {
        const int diff = (int)ctx->col1->head.difficulty;
        tp.string2 = reports_difficulty_title((diff >= 0 && diff < 5) ? diff : 0);
        tp.string3 = ctx->col1->player[h].name;
      }
      ai_talk_choice(ctx, tag, &tp, lab, 4, AI_TALK_ST_PEACEMENU);
      return AI_TALK_STEP_RETURN;
    }
  }
  return AI_TALK_STEP_CONTINUE;
}

static AiTalkStepStatus ai_talk_stage_ally_pick(
  ColonizeTurnContext* ctx, Ai153eTalk* k, const PopupMsgTokens* tok, int h, int t
) {
  ColonizeCol1Save* col1 = ctx->col1;
  k->stage = AI_TALK_ST_DONE;
  /* 5bfb:2d59 (raw 98258): FUN_291f_0182 opens the list on GAME.TXT @MILITARY
   * (lea bx 0x87c "GAME", lea ax 0x19fa "MILITARY", dropped by Ghidra); the
   * section prose is the list's prompt. Rows 2d75-2e19: every met nation /
   * living tribe as FUN_281f_0a1a(p), value p+1. No row = no dialog (2e1c). */
  const char* labels[AI_POPUP_CHOICE_MAX];
  int picks[AI_POPUP_CHOICE_MAX];
  int n = 0;
  for (int p = 0; p < 12 && n < AI_POPUP_CHOICE_MAX; ++p) {
    if (p == h || p == t) {
      continue;
    }
    if (p >= 4 && p <= 11 &&
        /* DOS hands 0a42 the unshifted id here: dos_bugs_ai.md DB-67. */
        (col1->tribe == NULL || col1->indian[p - 4].extinct)) { /* 5bfb:2da9 test [0x8d4e+3],0x80 */
      continue;
    }
    if (!ai_talk_met(ctx, h, p)) { /* raw 98266-98274: 0a38(h, p) & 0x20 */
      continue;
    }
    labels[n] = ai_talk_plural(ctx, p);
    picks[n] = p + 1;
    n++;
  }
  if (n == 0) {
    /* asm 5bfb:2e1c-2e2f (raw 98285-98288): an empty list jumps to
     * LAB_5bfb_30de, past the 30ca latch write. */
    k->latch = 0;
    return AI_TALK_STEP_CONTINUE;
  }
  char body[AI_POPUP_BODY_LEN];
  ai_talk_body(ctx, "MILITARY", tok, body, sizeof(body));
  s_talk.pending = AI_TALK_ST_ALLY_PICK;
  /* No MYR figure: nothing between 2d50 and the 2e32 show sets DS:0x1f60. */
  (void)ai_popup_enqueue_choice_ctx(
    ctx->ai_popups, AI_POPUP_TAG_DIPLO_TALK, h, t, AI_TALK_ST_ALLY_PICK,
    NULL, body, labels, picks, n
  );
  return AI_TALK_STEP_RETURN;
}

static AiTalkStepStatus ai_talk_stage_ally_pay(
  ColonizeTurnContext* ctx, Ai153eTalk* k, const PopupMsgTokens* tok, int h, int t
) {
  ColonizeCol1Save* col1 = ctx->col1;
  k->stage = AI_TALK_ST_DONE;
  const int p = k->ally_pick;
  if (p < 0) {
    return AI_TALK_STEP_CONTINUE;
  }
  PopupMsgTokens tp = *tok;
  tp.string0 = ai_talk_plural(ctx, p); /* OVL16 asm 150895/150935: 0a1a(pick) */
  if (!ai_talk_met(ctx, t, p)) {
    ai_talk_ok(ctx, "NOCONTACT", &tp);
    return AI_TALK_STEP_CONTINUE;
  }
  const int t_peace_p = ai_talk_peace(ctx, t, p); /* raw 98310: 0a38(t, p) & 0x40 */
  if (!t_peace_p) {
    ai_talk_ok(ctx, "ALREADYSMITE", &tp);
    return AI_TALK_STEP_CONTINUE;
  }
  long base;
  const long gold50 = (long)(europe_nation_gold(ctx->europe, col1, h) / 50u);
  if (p < 4) {
    base = ((long)col1->stuff.field_combat_totals[p] + (long)col1->stuff.land_combat_strength[p]) * gold50 / 50;
  } else {
    base = (long)col1->stuff.tribe_data_9184[p - 4] * gold50 * 3 / 50; /* -0x6e7c */
  }
  if (base < 10) base = 10;
  if (base > 200) base = 200;
  int cost = (int)base * 50;
  if (ai_talk_franklin(ctx, h, t)) {
    cost >>= 1;
  }
  k->ally_cost = cost;
  tp.number0 = cost;
  tp.has_number0 = true;
  static const char* const lab[2] = {"", ""};
  ai_talk_choice(ctx, p < 4 ? "SMITEEUROPE" : "SMITEINDIANS", &tp, lab, 2, AI_TALK_ST_ALLY_PAY);
  return AI_TALK_STEP_RETURN;
}

static void ai_talk_advance(ColonizeTurnContext* ctx) {
  Ai153eTalk* k = &s_talk;
  const int h = k->self;
  const int t = k->target;
  PopupMsgTokens tok;
  memset(&tok, 0, sizeof(tok));
  tok.string0 = ai_talk_name(ctx, t);
  tok.string1 = ai_talk_name(ctx, h);
  tok.string2 = ai_talk_name(ctx, t);
  /* GAME.TXT @MEEKNESS: row 0 = "request", row 1 = "demand". */
  tok.string3 = assets_msg_line_or(ctx->messages, "MEEKNESS", k->manly ? 1 : 0, "");
  for (int guard = 0; guard < 16; ++guard) {
    switch (k->stage) {
      case AI_TALK_ST_THIRD:
        if (ai_talk_stage_third(ctx, k, &tok, h, t) == AI_TALK_STEP_RETURN) return;
        break;
      case AI_TALK_ST_PIRACY:
        if (ai_talk_stage_piracy(ctx, k, &tok, h, t) == AI_TALK_STEP_RETURN) return;
        break;
      case AI_TALK_ST_SIEGES:
        if (ai_talk_stage_sieges(ctx, k, &tok, h, t) == AI_TALK_STEP_RETURN) return;
        break;
      case AI_TALK_ST_TRIBUTE:
        if (ai_talk_stage_tribute(ctx, k, &tok, h, t) == AI_TALK_STEP_RETURN) return;
        break;
      case AI_TALK_ST_WANTSTUFF:
        if (ai_talk_stage_wantstuff(ctx, k, &tok, h, t) == AI_TALK_STEP_RETURN) return;
        break;
      case AI_TALK_ST_WORTHY:
        if (ai_talk_stage_worthy(ctx, k, &tok, h, t) == AI_TALK_STEP_RETURN) return;
        break;
      case AI_TALK_ST_GIVECASH:
        if (ai_talk_stage_givecash(ctx, k, &tok, h, t) == AI_TALK_STEP_RETURN) return;
        break;
      case AI_TALK_ST_PEACEMENU:
        if (ai_talk_stage_peacemenu(ctx, k, &tok, h, t) == AI_TALK_STEP_RETURN) return;
        break;
      case AI_TALK_ST_WITHDRAW: {
        k->stage = AI_TALK_ST_DONE;
        break;
      }
      case AI_TALK_ST_ALLY_PICK:
        if (ai_talk_stage_ally_pick(ctx, k, &tok, h, t) == AI_TALK_STEP_RETURN) return;
        break;
      case AI_TALK_ST_ALLY_PAY:
        if (ai_talk_stage_ally_pay(ctx, k, &tok, h, t) == AI_TALK_STEP_RETURN) return;
        break;
      case AI_TALK_ST_DONE:
      default:
        ai_talk_finish(ctx);
        return;
    }
  }
  ai_talk_finish(ctx);
}

/* FUN_5bfb_153e "WAR" + tone popup (raw 98040-98046 / 98159-98166):
 * %STRING0 = 0618(0, "LEADER2", target), %STRING1 = 0416(1, target*0x34 +
 * 0x5426) = target player.country_name. */
static void ai_talk_say_war(ColonizeTurnContext* ctx, const PopupMsgTokens* tok, int t, int manly) {
  const char* gl2 = ai_talk_great_line(ctx, "GREATLEADER2", t);
  PopupMsgTokens tw = *tok;
  /* FUN_5bfb_102a (raw 97105-97125) has no fallback: a missing section
   * leaves the tag buffer; the port's catalog-miss rule makes that "". */
  tw.string0 = gl2 ? gl2 : "";
  tw.string1 = (t >= 0 && t < 4 && ctx->col1) ? col1_player_country_name(ctx->col1, t)
                                              : ai_talk_name(ctx, t);
  /* asm 164865 / 165150: PUSH 4; CALLF 281f_04ac (war music) before the box. */
  sound_set_bgm(4);
  ai_talk_ok(ctx, manly ? "WARMANLY" : "WARMEEK", &tw);
}

/* Popup answer for stage `stage` (choice ids are 1-based). */
static void ai_talk_resume(ColonizeTurnContext* ctx, int stage, int choice) {
  Ai153eTalk* k = &s_talk;
  if (!k->active || !ctx || !ctx->col1) {
    return;
  }
  ColonizeCol1Save* col1 = ctx->col1;
  const int h = k->self;
  const int t = k->target;
  PopupMsgTokens tok;
  memset(&tok, 0, sizeof(tok));
  tok.string0 = ai_talk_name(ctx, t);
  tok.string1 = ai_talk_name(ctx, h);
  switch (stage) {
    case AI_TALK_ST_THIRD:
      if (choice == 2) {
        k->worthy = 0;
        if (ai_talk_rng(ctx, 0, 1) != 0) {
          k->score = 0;
        }
        if (k->third < 4) {
          ai_diplo_clear_both(col1, h, k->third, AI_DIPLO_PEACE);
          uint8_t* f = ai_diplo_flag_byte(col1, k->third, h);
          if (!dos_buggy_behavior()) {
            ai_diplo_or_both(col1, h, k->third, AI_DIPLO_WAR); /* TB-54 */
          } else if (f) {
            *f = (uint8_t)(*f | AI_DIPLO_WAR);
          }
        } else {
          /*
           * raw :97768-97770 (`FUN_281f_0d6c(0x281f, iVar17 + -4, param_2,
           * 100, 0)`, the else-arm of the same `local_a == 2` the Euro branch
           * above takes): joining the crusade enrages the tribe at US. 0d6c is
           * a thunk to the WHOLE of FUN_4cc6_00f2, so it carries the
           * escalation tail as well as the clamped delta — and +100 is the one
           * site guaranteed to land the pair at alarm 100, where that tail's
           * rng(0,10) mission expel / @INDIANBURN lives. Hence
           * ai_contact_alarm_delta_00f2, not the half-writer.
           */
          ai_contact_alarm_delta_00f2(ctx, k->third, h, 100);
        }
      }
      break;
    case AI_TALK_ST_PIRACY:
      if (choice == 2) {
        int on_map = 0;
        /* Slot walk — `i` is not a unit id; see
         * ai_diplo_wake_border_garrisons. (`ai_talk_unit_to_europe` below
         * already took `u->id`, so this loop reached only the Privateers
         * whose id happened to fall under COLONIZE_UNITS_MAX.) */
        for (int i = 0; i < units_slot_end(ctx->units); ++i) {
          const ColonizeUnit* u = &ctx->units->units[i];
          if (!u->active || u->nation_id != h) {
            continue;
          }
          const ColonizeUnitType* ty = units_type(ctx->units, u->type_index);
          if (!units_type_is_privateer(ty)) {
            continue;
          }
          if (u->x < 200) {
            on_map++;
          }
          ai_talk_unit_to_europe(ctx, u->id);
        }
        uint8_t* f = ai_diplo_flag_byte(col1, t, h);
        if (f) {
          *f = (uint8_t)(*f & 0x7f);
        }
        if (on_map != 0 && ai_talk_rng(ctx, 0, on_map) != 0) {
          k->worthy = 0;
        }
        k->score = k->score / (on_map + 1);
      }
      break;
    case AI_TALK_ST_SIEGES:
      /* raw :97850 tests local_a == 2 for both texts, but @SIEGESUSA lists
       * "withdraw" first, so DOS withdrew on "shall stay" (DB-117). */
      if (choice == (k->usa ? 1 : 2)) {
        k->score -= k->own_border * 100;
        if (k->score < 0) {
          k->score = 0;
        }
        k->sieges_paid = 1;
        k->worthy = 0;
        (void)ai_talk_withdraw(ctx, h, t, 1);
      }
      break;
    case AI_TALK_ST_TRIBUTE:
      if (choice == 2) {
        ai_talk_gold(ctx, h, t, k->score);
        k->worthy = 0;
      }
      /* raw :97894: uStack_68 = 999 unconditionally after the TRIBUTE dialog
       * (decline included) — marks "tribute asked" so @WANTSTUFF is skipped
       * and the worthy/PROVOKE arm reads score >= 0x65. */
      k->score = 999;
      break;
    case AI_TALK_ST_WANTSTUFF:
      if (choice == 2) {
        /*
         * DOS (OVL16 asm 0x2995-0x29B2) indexes the colony stock rows with
         * [bp-0xa2], the loop counter left at 4 by the euro rival-tally
         * do-while, not the picked cargo [bp-0xb2], so it always moves Furs.
         * The port moves the named cargo (docs/dos_bugs_ai.md DB-8). want_amount
         * was capped to the source stock when picked; the floor is a guard.
         * Receiver is uncapped like DOS.
         */
        ColonizeColony* cs = colonies_get_mut(ctx->colonies, k->want_src);
        ColonizeColony* cd = colonies_get_mut(ctx->colonies, k->want_dst);
        const int wc = k->want_cargo;
        if (cs && cd && cs->active && cd->active && wc >= 0 && wc < COLONIZE_CARGO_COUNT) {
          cs->stock[wc] -= k->want_amount;
          if (cs->stock[wc] < 0) {
            cs->stock[wc] = 0;
          }
          cd->stock[wc] += k->want_amount;
        }
        k->worthy = 0; /* raw :97928 iStack_a8 = 0 */
      }
      k->stage = AI_TALK_ST_WORTHY;
      ai_talk_advance(ctx);
      return;
    case AI_TALK_ST_WORTHY:
      if (choice == 1 || ai_diplo_franklin_holds(ctx, t, h)) { /* #1986: Yes only */
        ai_talk_sign_worthy(ctx);
      } else {
        k->stage = AI_TALK_ST_GIVECASH;
      }
      ai_talk_advance(ctx);
      return;
    case AI_TALK_ST_GIVECASH:
      if (choice == 1) {
        /* FUN_5bfb_153e raw 98023-98025: PUSH 0x40 before caseD_10, PEACE
         * only; 0x02 untouched. */
        ai_diplo_or_both(col1, h, t, (uint8_t)(AI_DIPLO_PEACE | AI_DIPLO_MET));
        ai_talk_gold(ctx, t, h, k->pending_gold);
      } else if (!ai_talk_peace(ctx, h, t)) {
        /*
         * raw :98017 (`FUN_1d1d_07e4(local_80, 0x196a)`, same line in the
         * OVL16 listing at euro_diplo_153e_full.md:1377): showing the
         * @GIVECASH offer overwrites the shared tone buffer with "MEEK", so
         * DOS's refusal after an offer is always @WARMEEK. The port keeps the
         * encounter tone, as the no-offer path does (dos_bugs_ai.md DB-51).
         * %STRING0/1 per the 0618/0416 operands, as in the cascade legs.
         */
        ai_talk_say_war(ctx, &tok, t, k->manly);
      }
      k->stage = AI_TALK_ST_PEACEMENU;
      ai_talk_advance(ctx);
      return;
    case AI_TALK_ST_PEACEMENU: {
      const int diff = (int)col1->head.difficulty;
      if (choice == 2) {
        /* withdraw demand by the human (raw :98252-98330) */
        if (!k->any_border) {
          ai_talk_ok(ctx, "NOTHINGWITHDRAW", &tok);
        } else if (k->dominance == 0 || k->latch) {
          /* FUN_5bfb_153e raw 98098 (asm 5bfb:29b6-29c2): the cost path when the
           * dominance accumulator (iVar16 / local_ce) is 0 or local_b0 is set,
           * otherwise the free @WITHDRAW. The AI's tone is not read here. */
          int cost = (diff + 2) * k->border_value * (k->at_war ? 0x32 : 0x19);
          if (k->worthy_end) {
            cost += cost >> 1;
          }
          if (k->sieges_paid) {
            cost -= k->own_border * 0x32;
          }
          if (ai_talk_franklin(ctx, h, t)) {
            cost >>= 1;
          }
          if (cost < 100) {
            cost = 100;
          }
          k->withdraw_cost = cost;
          if (europe_nation_gold(ctx->europe, col1, h) < (uint32_t)cost || k->latch) {
            ai_talk_ok(ctx, "NOTWITHDRAW", &tok);
          } else {
            PopupMsgTokens tc = tok;
            tc.number0 = cost;
            tc.has_number0 = true;
            static const char* const lab[3] = {"", "", ""};
            k->stage = AI_TALK_ST_WITHDRAW;
            ai_talk_choice(ctx, "MAYBEWITHDRAW", &tc, lab, 3, AI_TALK_ST_WITHDRAW);
            return;
          }
        } else {
          ai_talk_ok(ctx, "WITHDRAW", &tok);
          (void)ai_talk_withdraw(ctx, t, h, 0);
        }
      } else if (choice == 3) {
        /* tribute demand by the human (raw :98360-98395) */
        int tribute_gold = k->dominance; /* hundreds until the *= 100 below */
        if (ai_talk_franklin(ctx, h, t) && ai_talk_rng(ctx, 0, 2) == 0) {
          tribute_gold++;
        }
        const int cap = (int)(europe_nation_gold(ctx->europe, col1, t) / 100u);
        if (tribute_gold < 0) tribute_gold = 0;
        if (tribute_gold > cap) tribute_gold = cap;
        tribute_gold *= 100;
        if (tribute_gold <= 0) {
          if (!k->worthy_end) {
            ai_talk_ok(ctx, "THREATS", &tok);
          } else {
            sound_set_bgm(4); /* asm 165306 (LAB_5bfb_2d18): war music */
            ai_talk_ok(ctx, "PROVOKE", &tok);
            ai_diplo_clear_both(col1, h, t, AI_DIPLO_PEACE);
          }
        } else {
          PopupMsgTokens tg = tok;
          tg.number0 = tribute_gold;
          tg.has_number0 = true;
          ai_talk_ok(ctx, "GIFTS", &tg);
          ai_talk_gold(ctx, t, h, tribute_gold);
        }
      } else if (choice == 4) {
        /* Military Assistance pick (5bfb:2d59): @MILITARY is the body of
         * the ally list itself, not a separate OK box (ai_talk_stage_ally_pick). */
        k->stage = AI_TALK_ST_ALLY_PICK;
        ai_talk_advance(ctx);
        return;
      }
      k->stage = AI_TALK_ST_DONE;
      ai_talk_advance(ctx);
      return;
    }
    case AI_TALK_ST_WITHDRAW:
      if (choice == 1) {
        ai_talk_gold(ctx, h, t, k->withdraw_cost);
        (void)ai_talk_withdraw(ctx, t, h, 0);
      } else if (choice == 2) {
        int span = (int)col1->stuff.field_combat_totals[t] + (int)col1->stuff.field_combat_totals[h];
        if (k->at_war) {
          span *= 2;
        }
        /* raw asm OVL16 0x2EF2-0x2EFA: `cmp cx(=totals[self]), ax(=roll); jl
         * refuse` — roll <= the HUMAN's field-combat total → they back down.
         * (Was inverted here before 2026-09-06.) */
        if (ai_talk_rng(ctx, 0, span) <= (int)col1->stuff.field_combat_totals[h]) {
          ai_talk_ok(ctx, "WITHDRAW", &tok);
          (void)ai_talk_withdraw(ctx, t, h, 0);
        } else {
          /* raw 98159-98168: "WAR" + the tone buffer local_80 (the USA leg
           * strcpys "MANLY" into it first), %STRING0 = @GREATLEADER2[target],
           * %STRING1 = target country_name; then 0a10(h, t, 0x40). The tone
           * is the encounter's, as at the @GIVECASH refusal (DB-51). */
          ai_talk_say_war(ctx, &tok, t, k->manly || k->usa);
          ai_diplo_clear_both(col1, h, t, AI_DIPLO_PEACE);
        }
      }
      k->stage = AI_TALK_ST_DONE;
      ai_talk_advance(ctx);
      return;
    case AI_TALK_ST_ALLY_PICK:
      k->ally_pick = choice - 1;
      k->stage = AI_TALK_ST_ALLY_PAY;
      ai_talk_advance(ctx);
      return;
    case AI_TALK_ST_ALLY_PAY:
      if (choice == 1) {
        const int p = k->ally_pick;
        if (europe_nation_gold(ctx->europe, col1, h) < (uint32_t)k->ally_cost) {
          ai_talk_ok(ctx, "UNFORTUNATE", &tok);
        } else {
          /* decomp 98373-98379: 0a10(t, p, 0x40) clear-both runs for BOTH
           * victim kinds (the port used to clear only on the Euro arm). */
          ai_diplo_clear_both(col1, t, p, AI_DIPLO_PEACE);
          if (p < 4) {
            /* raw :98393: nation[pick].euro_relation[target] |= WAR — the
             * PICKED nation's byte toward the hired smiter, same direction
             * as the APOSTATES arm (was written (t,p) before 2026-09-06). */
            uint8_t* f = ai_diplo_flag_byte(col1, p, t);
            if (!dos_buggy_behavior()) {
              ai_diplo_or_both(col1, t, p, AI_DIPLO_WAR); /* TB-54 */
            } else if (f) {
              *f = (uint8_t)(*f | AI_DIPLO_WAR);
            }
          } else {
            /* decomp 98378: or_both(t, p, 2) — WAR set in BOTH directions,
             * including nation[t].relation_by_indian[p-4]. This is the
             * Euro-side Indian war-bit SETTER the 153e `& 2` read pairs
             * with (the 2026-09-08 single-side euro_diplo write undersold
             * it). */
            ai_diplo_or_both(col1, t, p, AI_DIPLO_WAR);
          }
          /* OVL16 asm 151125-151132: %STRING0 = 0a1a(t), %STRING1 = 0a1a(p). */
          PopupMsgTokens tm = tok;
          tm.string0 = ai_talk_plural(ctx, t);
          tm.string1 = ai_talk_plural(ctx, p);
          sound_set_bgm(4); /* asm 165630: war music before @MERCENARY */
          ai_talk_ok(ctx, "MERCENARY", &tm);
          ai_talk_gold(ctx, h, t, k->ally_cost);
        }
      }
      k->stage = AI_TALK_ST_DONE;
      ai_talk_advance(ctx);
      return;
    default:
      break;
  }
  ai_talk_advance(ctx);
}

/*
 * NAMES.TXT `@LEADERNAME` trailing columns — DOS's own writer for the
 * DS:0x9566 (`−0x6a9a`) trait table (`viceroy_unpacked.c:120960-120977`:
 * `FUN_291f_0928(...,"LEADERNAME")`, then 4 × { read name string ->
 * DS:0x540e+n*0x34; read 3 numbers -> −0x6a9a[n*3+0..2] }). Line format is
 * `Name, t0, t1, t2`; blank/`;`/`@` lines are skipped, matching
 * `new_game_default_leader_name`'s own ordinal walk over this section.
 */
/* ===================== Leader traits & 153e encounter gating (ai_diplo_leader_trait_from_names .. ai_diplo_153e_encounter_gated) ===================== */
static int ai_diplo_leader_trait_from_names(
  const ColonizeMsgCatalog* names, int nation, int column
) {
  if (!names) {
    return 0;
  }
  const ColonizeMsgSection* section = assets_msg_find(names, "LEADERNAME");
  if (!section) {
    return 0;
  }
  int idx = 0;
  for (int i = 0; i < section->line_count; ++i) {
    const char* line = section->lines[i];
    if (!line || line[0] == '\0' || line[0] == ';' || line[0] == '@') {
      continue;
    }
    if (idx == nation) {
      const char* p = line;
      for (int field = 0; field <= column; ++field) {
        p = strchr(p, ',');
        if (!p) {
          return 0;
        }
        p++;
      }
      return (int)strtol(p, NULL, 10);
    }
    idx++;
  }
  return 0;
}

int ai_diplo_leader_trait(const ColonizeTurnContext* ctx, int nation, int column) {
  if (!ctx || nation < 0 || nation > 3 || column < 0 || column > 2) {
    return 0;
  }
  /*
   * DOS load order: NAMES.TXT seeds DS:0x9566 at startup, and loading a save
   * overwrites it from the save's own copy (Stuff file-off 0). So the save's
   * bytes win whenever they carry a table at all; an all-zero window is a
   * port-made blank (`col1_stuff_census_fill_blank` never writes this field),
   * not a real DOS one — every DOS save on disk carries the same non-zero
   * 01 FF 00 / 00 01 00 / 01 00 FF / FF 00 01.
   */
  if (ctx->col1_ok && ctx->col1) {
    const uint8_t* t = ctx->col1->stuff.unknown34_pad;
    for (int i = 0; i < 12; ++i) {
      if (t[i] != 0) {
        return (int)(int8_t)t[nation * 3 + column];
      }
    }
  }
  return ai_diplo_leader_trait_from_names(ctx->names, nation, column);
}

static int ai_diplo_153e_encounter_gated(
  ColonizeTurnContext* ctx, int human, int target, int unit_id, int dir, int forced_gate
);

int ai_diplo_153e_encounter(
  ColonizeTurnContext* ctx, int human, int target, int unit_id, int dir
) {
  turn_refresh_euro_rank(ctx);
  return ai_diplo_153e_encounter_gated(ctx, human, target, unit_id, dir, 0);
}

int ai_diplo_153e_encounter_forced(
  ColonizeTurnContext* ctx, int human, int target, int unit_id, int dir
) {
  turn_refresh_euro_rank(ctx);
  return ai_diplo_153e_encounter_gated(ctx, human, target, unit_id, dir, 1);
}

static int ai_diplo_153e_encounter_gated(
  ColonizeTurnContext* ctx, int human, int target, int unit_id, int dir, int forced_gate
) {
  if (!ctx || !ctx->col1_ok || !ctx->col1 || !ctx->units || !ctx->map ||
      !ctx->colonies || human < 0 || human > 3 || target < 0 || target > 3 || human == target ||
      !col1_nation_is_human(ctx->col1, human, ctx->human_nation)) { /* raw 97405, 0x543f */
    return 0;
  }
  ColonizeCol1Save* col1 = ctx->col1;
  if (s_talk.active) {
    return 0;
  }
  /* No per-pair/per-turn latch: FUN_5bfb_153e has none (raw 97411-97426). A
   * repeat encounter in the same turn finds the gate closed (MET, fresh
   * stamp) and takes the shared exit below like any other closed gate. */
  Ai153eWorthinessScore w =
    ai_diplo_153e_worthiness_score(ctx, human, target, unit_id, forced_gate);
  if (!w.handled) {
    /* A closed gate (met, stamp under 16 turns old) jumps to LAB_5bfb_30de,
     * the shared exit, which still re-arms the treaty cooldown when at peace
     * (DOSBox independence-seed-100: Spain's timer toward the Dutch reads 4
     * after every turn while the stamp stays 264). WoI (0x5382 & 1) jumps
     * there too (raw 97411), so the re-arm runs under WoI as well. */
    ai_diplo_153e_finish_timer(ctx, human, target);
    return 0;
  }
  /* raw 97427-97429 (asm 5bfb:161e-1633): once the gate is open, the target
   * nation's chord 0x8020 + target (0..3) through FUN_281f_04c0, before any
   * dialog. Negative as int16, so no sound option silences it. */
  units_play_event_sound(0x8020 + target);
  memset(&s_talk.self, 0, sizeof(s_talk) - offsetof(Ai153eTalk, self));
  Ai153eTalk* k = &s_talk;
  k->active = 1;
  k->self = human;
  k->target = target;
  k->unit_id = unit_id;
  k->worthy = w.worthy;
  k->worthy_end = w.worthy;
  k->score = w.score;
  k->at_war = w.at_war;
  k->crown_armed = (ai_diplo_read(col1, human, target) & AI_DIPLO_CROWN_ARMED) != 0;
  k->dominance = w.dominance_bonus;
  k->own_border = w.own_border;
  k->border_value = w.border_value;
  k->any_border = w.any_border;
  k->third = -1;
  k->ally_pick = -1;
  k->want_cargo = -1;
  k->forced = w.forced;
  k->manly = w.worthy ? 1 : 0;
  /* raw :97431 (5bfb): `(nation[param_3] -0x77f8) & 4` -> local_9c, the +USA text leg. */
  k->usa = (col1->nation[target].nation_flags & 0x04u) != 0;

  /*
   * @WANTSTUFF demand pick (raw :97562-97593): only when the encounter's
   * moving unit (DOS param_4, from FUN_5bfb_3180) belongs to `target` — an
   * AI unit walked up to the human side. Receiver = target's nearest colony
   * (FUN_15eb_0142: max + min/2, last colony wins a tie); source =
   * the colony on the encounter tile (unit + dir[param_5], `dir` here).
   * value = min(warehouse-capacity deficit at receiver, source stock) ×
   * DS:0x84bc[target][cargo] (-0x7b44), kept when >= (score/10)*(diff-2)
   * + score/2 and >= the running best.
   */
  {
    const ColonizeUnit* eu = units_get_const(ctx->units, unit_id);
    if (eu && eu->active && eu->nation_id == target && ctx->colonies) {
      /* raw 97596: FUN_281f_0614 = FUN_15eb_0142(x, y, target, -1) (raw
       * 9380-9421): max + min/2, `<=` so the last colony wins a tie. */
      const ColonizeColony* near =
        units_nearest_colony_dos(ctx->colonies, eu->x, eu->y, target, NULL);
      const int dst = near ? near->id : -1; /* an id: colonies_get looks up by id */
      /* raw 97598-97601: source = FUN_281f_07be at unit + DS:0xb4/0xbe
       * [param_5], the 3180 direction; no colony there = no demand. */
      const int src = (dir >= 0 && dir < 8)
                        ? colonies_id_at(ctx->colonies, eu->x + MAP_DIR8_DX[dir],
                                         eu->y + MAP_DIR8_DY[dir])
                        : -1;
      const ColonizeColony* cd = dst >= 0 ? colonies_get(ctx->colonies, dst) : NULL;
      const ColonizeColony* cs = src >= 0 ? colonies_get(ctx->colonies, src) : NULL;
      if (cd && cs && cd->active && cs->active) {
        const int thr = (w.score / 10) * ((int)col1->head.difficulty - 2) + (w.score >> 1);
        int best_v = 0; /* raw iStack_c2 */
        for (int c = 0; c < COLONIZE_CARGO_COUNT; ++c) {
          /* FUN_1000_8f2a = warehouse capacity (FUN_15eb_0a50). */
          int amount = colonies_warehouse_capacity(ctx->colonies, cd, c) - cd->stock[c];
          if (cs->stock[c] < amount) {
            amount = cs->stock[c];
          }
          /* raw 97615 byte[-0x7b44] = DS:0x84bc, whose writers (raw
           * 6316-6320 / 51962-51966 / 58996-59000) store euro_price - 1
           * floored at 0. */
          const int price = (int)col1->nation[target].trade.euro_price[c] - 1;
          const int v = amount * (price > 0 ? price : 0);
          if (v >= thr && v >= best_v) {
            best_v = v;
            k->want_cargo = c;
            k->want_amount = amount;
            k->want_src = src;
            k->want_dst = dst;
          }
        }
      }
    }
  }

  /* raw :97594-97650: rival tally (local_ba) + the third-party candidate. */
  int ba = k->at_war ? -2 : 0;
  for (int tr = 0; tr < 8; ++tr) {
    const ColonizeCol1Indian* ind = &col1->indian[tr];
    if (ind->extinct) {
      continue; /* asm 0x202B: test [0x8d4e+3], 0x80 */
    }
    /* asm 0x2035-0x205E: alarm(tribe→target) > 0x4a OR the SELF↔tribe WAR
     * bit (FUN_1000_8c28(self, tribe+4) & 2 — the earlier `target` read here
     * was a decompile-arg misread, fixed 2026-09-06 against the raw pushes). */
    const int hostile_to_t = ind->alarm_by_player[target] > 0x4a ||
                             (ai_diplo_read(col1, human, tr + 4) & COL1_INDIAN_WAR_BIT) != 0;
    if (!hostile_to_t) {
      continue;
    }
    if (col1->stuff.land_combat_strength[target] < col1->stuff.tribe_data_9184[tr]) {
      ba++; /* -0x6e7c per-tribe Brave combat sum */
    }
    ba++;
    /* raw 97642: 0a38(self, tribe+4), the Euro-side byte again. */
    if (ind->alarm_by_player[human] < 0x4b && (ai_diplo_read(col1, human, tr + 4) & COL1_INDIAN_WAR_BIT) == 0) {
      k->third = tr + 4;
    }
  }
  for (int n = 0; n < 4; ++n) {
    if (n == human || n == target || n == (int)col1->head.crown_nation_id) {
      continue;
    }
    if ((ai_diplo_read(col1, target, n) & (AI_DIPLO_PEACE | AI_DIPLO_MET)) != AI_DIPLO_MET) {
      continue;
    }
    if (col1->stuff.land_combat_strength[target] < col1->stuff.land_combat_strength[n] * 4) {
      ba++;
    }
    if (col1->stuff.land_combat_strength[target] < col1->stuff.land_combat_strength[n]) {
      ba++;
    }
    if (ai_diplo_read(col1, human, n) & AI_DIPLO_PEACE) {
      k->third = n;
    }
  }
  /* raw :97648: ba -= (char)(-0x6a9a[target*3]) — real since 2026-09-06d:
   * the ×3-stride per-nation table is the NAMES.TXT @LEADERNAME trait
   * triple, column 0 = belligerence (see ai_diplo_leader_trait). */
  ba -= ai_diplo_leader_trait(ctx, target, 0);
  if (col1->stuff.land_combat_strength[human] < col1->stuff.land_combat_strength[target]) {
    ba--;
  }
  const int peace_ht = ai_talk_peace(ctx, human, target);
  if (!k->forced && (peace_ht ? 0 : 1) < ba) {
    k->worthy = 0;
    if (ai_talk_rng(ctx, 0, 1) != 0) {
      k->score = 0;
    }
  }
  if (!forced_gate && !k->worthy && k->dominance != 0 && peace_ht) {
    /* raw 97676-97680: nothing to say (param_6 == 0 only, a forced Meet With
     * Mayor encounter always talks) -> goto LAB_5bfb_30de, the shared exit:
     * peace holds, so the treaty timer re-arms (raw 98418-98425), and
     * local_8e is already 1 (raw 97436), so 3180 stamps MET (raw 98676). */
    k->active = 0;
    ai_diplo_153e_finish_timer(ctx, human, target);
    ai_diplo_or_both(col1, human, target, AI_DIPLO_MET);
    return 1;
  }
  if (k->worthy && peace_ht &&
      (k->at_war || col1->stuff.land_combat_strength[target] < col1->stuff.land_combat_strength[human])) {
    k->latch = 1;
    k->worthy = 0;
    k->manly = 0;
  }

  /* Greeting (HELLO + FIRST/AHOY/MEEK/MANLY). */
  /*
   * Greeting tokens, raw :97696-97704 (port_bugs.md #545):
   *   %STRING0 = DS:0x8394[difficulty] title + " " (FUN_281f_0178 appends
   *              DS:0x50) + the human's player.name (param_2*0x34 + 0x540e)
   *   %STRING1 = target player.country_name (param_3*0x34 + 0x5426)
   *   %STRING2 = @GREATKINGS line[target]  (0618(2, "KINGS", target))
   *   %STRING3 = @GREATDEEDS line[target]  (0618(3, "DEEDS", target))
   * The previous English literals ("the New World", "spread the faith")
   * were invented; empty on a catalog miss.
   */
  PopupMsgTokens tok;
  memset(&tok, 0, sizeof(tok));
  char hello_addressee[64];
  {
    const int d = (int)col1->head.difficulty;
    snprintf(
      hello_addressee, sizeof(hello_addressee), "%s %s",
      reports_difficulty_title(d >= 0 && d < 5 ? d : 0), col1->player[human].name
    );
  }
  const char* great_kings = ai_talk_great_line(ctx, "GREATKINGS", target);
  const char* great_deeds = ai_talk_great_line(ctx, "GREATDEEDS", target);
  tok.string0 = hello_addressee;
  tok.string1 = col1_player_country_name(col1, target); /* "New England" (port_bugs.md #474) */
  tok.string2 = great_kings ? great_kings : "";
  tok.string3 = great_deeds ? great_deeds : "";
  const char* hello = k->manly ? "HELLOMANLY" : "HELLOMEEK";
  if ((ai_diplo_read(col1, human, target) & AI_DIPLO_MET) == 0) {
    const ColonizeUnit* u = units_get_const(ctx->units, unit_id);
    hello = (u && units_is_sea(ctx->units, unit_id)) ? "HELLOAHOY" : "HELLOFIRST";
    /* 5bfb:15cf: the same "MET (0x20) still clear" test gates woodcut 10. */
    (void)woodcut_fire(col1, WOODCUT_MEETING_FELLOW_EUROPEANS);
  }
  ai_talk_ok(ctx, hello, &tok);
  k->stage = AI_TALK_ST_THIRD;
  ai_talk_advance(ctx);
  /* Headless (no popup queue): the idle player answers every audience
   * popup with its first option, as DOS's Space does (independence-seed-100:
   * Spain's treaty timer toward the Dutch is re-set to 4 each turn). */
  for (int guard = 0; !ctx->ai_popups && k->active && guard < 32; ++guard) {
    ai_talk_resume(ctx, k->pending, 1);
  }
  /* FUN_5bfb_3180 :98530: a nonzero 153e return stamps MET (0x20) both
   * directions (switchD_2000:da9f::caseD_10(a, b, 0x20)) — the greeting
   * above read the pre-stamp value for FIRST/AHOY. */
  ai_diplo_or_both(col1, human, target, AI_DIPLO_MET);
  return 1;
}

/* ===================== Treaty timers, military scoring & 13b0 encounter (ai_diplo_treaty_timers .. ai_diplo_13b0_encounter) ===================== */
void ai_diplo_treaty_timers(ColonizeTurnContext* ctx, int nation_id) {
  if (!ctx || !ctx->col1_ok || !ctx->col1 || nation_id < 0 || nation_id >= 4) {
    return;
  }
  /*
   * 6d8e prelude, raw 93173-93188 (verified against the decomp 2026-09-07g;
   * the old expiry arm here was backwards). Per rival slot, DOS does two
   * things, in this order:
   *   1. flags bit 0x08 set AND timer byte already 0 AND RNG(0,3)==0 →
   *      clear 0x08|0x40 (PEACE) and set 0x01 (WAR_INTENT) — on the acting
   *      nation's OWN direction byte only. Treaty expiry breeds war intent;
   *      it never makes peace (peace only happens in the 3180→153e→13b0
   *      encounter chain, which 6d8e cannot reach).
   *   2. timer byte nonzero → decrement.
   * DOS's loop includes the self slot; the port skips it (the self byte is
   * the virtual ALLY pair and carries neither bit 0x08 nor a timer).
   */
  for (int other = 0; other < 4; ++other) {
    if (other == nation_id) {
      continue;
    }
    uint8_t* t = ai_diplo_timer_byte(ctx->col1, nation_id, other);
    uint8_t* f = ai_diplo_flag_byte(ctx->col1, nation_id, other);
    if (!t || !f) {
      continue;
    }
    /* #1986: no war intent toward an improved nation's Franklin edge. */
    if ((*f & 0x08) != 0 && *t == 0 && ctx->rng && !ai_diplo_franklin_holds(ctx, other, nation_id) &&
        dos_rng_range(ctx->rng, 0, 3) == 0) {
      *f = (uint8_t)((*f & 0xb7) | AI_DIPLO_WAR_INTENT);
      if (!dos_buggy_behavior()) {
        ai_diplo_clear_both(ctx->col1, nation_id, other, AI_DIPLO_PEACE); /* TB-54 */
      }
    }
    if (*t > 0) {
      (*t)--;
    }
  }
  /* No peaceful Indian relation drift: DOS has no per-turn alarm decay
   * (alarm_by_player is byte-stable across the seed-100 TURN3..7 saves; the
   * only ±1 moves come from the FUN_4d56_152e accumulator in ai.c). The no-op
   * stub that used to be called here was deleted 2026-09-14. */
  /* MOD_AI_IMPROVEMENTS #1914 (not DOS): a war whose sides have not met for
   * AI_WAR_QUIET_TURNS still gets the 13b0 peace test (once per pair). */
  for (int other = nation_id + 1; other < 4; ++other) {
    ai_diplo_war_decay(ctx->col1, nation_id, other); /* #1975 */
    if (ai_diplo_war_quiet_due(ctx->col1, nation_id, other)) {
      ai_diplo_13b0_treaty_tick(ctx, nation_id, other, true);
    }
  }
}


/*
 * FUN_5bfb_13b0 — AI-initiated treaty sign/cancel (static port 2026-08-27,
 * T1.20). Replaces the invented 1-in-40 "alliance offer". DOS: skip if WoI;
 * cadence (a+turn+b)%3==0 unless unmet; skip if WAR either way. If neither
 * side is war-worthy (FUN_5bfb_10ec) and no PEACE → @SIGNTREATY, PEACE both
 * ways, wake border garrisons both ways, cooldown=1. Else if PEACE or unmet
 * → @DECLAREWAR (no PEACE) / @CANCELTREATY, cooldown=0, clear PEACE (war
 * proper starts when someone attacks). Notices only — no CHOICE.
 */
/* The ai_euro_10ec_war_worthy weak fallback lived here — moved to
 * ai_contact_link_stubs.c 2026-09-10 (see the note there: a weak definition
 * in this file shadowed the real ai_euro.c one out of colonize_core). */

static void ai_diplo_13b0_treaty_tick(ColonizeTurnContext* ctx, int a, int b, bool quiet) {
  if (!ctx || !ctx->col1_ok || !ctx->col1 || !ctx->turn_number || a < 0 || a > 3 || b < 0 ||
      b > 3 || a == b) {
    return;
  }
  ColonizeCol1Save* col1 = ctx->col1;
  if (col1->head.game_options.woi) {
    return;
  }
  /* No adjacency rescan: FUN_5bfb_13b0 (raw 97260-97316) trusts its only
   * caller, the FUN_5bfb_3180 encounter (ai_diplo_13b0_encounter). */
  uint8_t rel_ab = col1->nation[a].euro_relation[b];
  uint8_t rel_ba = col1->nation[b].euro_relation[a];
  if (!quiet && (a + (int)*ctx->turn_number + b) % 3 != 0 && (rel_ab & AI_DIPLO_MET)) {
    return;
  }
  if ((rel_ab & AI_DIPLO_WAR) || (rel_ba & AI_DIPLO_WAR)) {
    /* MOD_AI_IMPROVEMENTS #1873 (not DOS): DOS AI pairs never leave a war;
     * two improved nations sign peace once neither wants to fight on
     * (#1913: worthiness plus the war's length, fights and colonies). */
    /* #1986: an improved Franklin holder alone decides; the other side's
     * will to fight on does not count. */
    const bool fa = ai_diplo_franklin_holds(ctx, a, b) != 0;
    const bool fb = ai_diplo_franklin_holds(ctx, b, a) != 0;
    const bool improved = (ai_euro_improved(ctx, a) && ai_euro_improved(ctx, b)) || fa || fb;
    if (improved) {
      ai_diplo_war_mark_checked(col1, a, b);
    }
    if (improved && (fb || ai_diplo_war_momentum(ctx, a, b) <= 0) &&
        (fa || ai_diplo_war_momentum(ctx, b, a) <= 0)) {
      ai_diplo_clear_both(col1, a, b, AI_DIPLO_WAR | AI_DIPLO_WAR_INTENT);
      rel_ab = col1->nation[a].euro_relation[b];
      rel_ba = col1->nation[b].euro_relation[a];
    } else {
      return;
    }
  }
  /* 13b0 is reached only AI x AI (153e sends a human self to the audience),
   * and its FUN_281f_0652(tag, 2) news popups (raw 97286 / 97304) have no
   * human or MET gate: the human reads every AI pair's treaty and war. */
  const char* na = ai_diplo_rival_name(col1, a);
  const char* nb = ai_diplo_rival_name(col1, b);
  PopupMsgTokens tok;
  memset(&tok, 0, sizeof(tok));
  tok.string0 = na;
  tok.string1 = nb;
  char body[AI_POPUP_BODY_LEN];
  /* #1986: the side facing an improved nation's Franklin must seek peace. */
  const int worthy = (!ai_diplo_franklin_holds(ctx, b, a) && ai_euro_10ec_war_worthy(ctx, a, b)) ||
                     (!ai_diplo_franklin_holds(ctx, a, b) && ai_euro_10ec_war_worthy(ctx, b, a));
  if (!worthy) {
    if ((rel_ab & AI_DIPLO_PEACE) == 0) {
      popup_msg_fill(ctx->messages, "SIGNTREATY", &tok, "", body, sizeof(body));
      /* FUN_5bfb_13b0 raw 97288: caseD_10(a, b, 0x40) only; the WAR gate
       * above (raw 97278) already guarantees 0x02 is clear both ways. */
      ai_diplo_or_both(col1, a, b, AI_DIPLO_PEACE);
      ai_diplo_wake_border_garrisons(ctx, a, b);
      ai_diplo_wake_border_garrisons(ctx, b, a);
      col1->nation[a].treaty_timer[b] = 1;
      col1->nation[b].treaty_timer[a] = 1;
      if (ctx->ai_popups) {
        (void)ai_popup_enqueue_ok_ctx(ctx->ai_popups, AI_POPUP_TAG_DIPLO_PEACE, a, b, 0, NULL, body);
      }
      if (ctx->status && ctx->status_size > 0) {
        snprintf(ctx->status, ctx->status_size, "%s", body);
      }
    }
    return;
  }
  if ((rel_ab & AI_DIPLO_PEACE) || (rel_ab & AI_DIPLO_MET) == 0) {
    const int is_cancel = (rel_ab & AI_DIPLO_PEACE) != 0;
    /*
     * DOS 13b0 cancel branch shows tag 0x1898 = "CANCELTREATY" — but
     * GAME.TXT ships NO @CANCELTREATY section, so the dialog open fails and
     * real DOS cancels the treaty silently (bits/timers only, no popup).
     * That is a data bug (dos_bugs_ai.md DB-52): the port shows a
     * port-authored notice when the section is missing.
     */
    body[0] = '\0';
    if (!is_cancel) {
      popup_msg_fill(ctx->messages, "DECLAREWAR", &tok, "", body, sizeof(body));
    } else if (mods_on(MOD_TREATY_CANCEL_POPUP) && ctx->messages &&
               assets_msg_find(ctx->messages, "MODCANCELTREATY")) {
      /* mods.treaty_cancel_popup: data/mods text, drawn with @DECLAREWAR's
       * MSS2 courtier (popup_msg.c k_popup_msg_mss). */
      popup_msg_fill(ctx->messages, "MODCANCELTREATY", &tok, NULL, body, sizeof(body));
    } else if (ctx->messages && assets_msg_find(ctx->messages, "CANCELTREATY")) {
      popup_msg_fill(ctx->messages, "CANCELTREATY", &tok, NULL, body, sizeof(body));
    } else {
      /* dos_bugs_ai.md DB-52: port-authored notice for the missing section. */
      snprintf(body, sizeof(body), "The %s cancel their treaty with the %s.",
               na ? na : "", nb ? nb : "");
    }
    col1->nation[a].treaty_timer[b] = 0;
    col1->nation[b].treaty_timer[a] = 0;
    ai_diplo_clear_both(col1, a, b, AI_DIPLO_PEACE);
    if (ctx->ai_popups && body[0]) {
      (void)ai_popup_enqueue_ok_ctx(ctx->ai_popups, AI_POPUP_TAG_DIPLO_BREAK, a, b, 0, NULL, body);
    }
    if (ctx->status && ctx->status_size > 0 && body[0]) {
      snprintf(ctx->status, ctx->status_size, "%s", body);
    }
  }
}

/* ai_diplo_euro_balance (the per-turn "Euro diplomacy balance" pass) is gone:
 * every arm it carried was port invention — war-fatigue peace roll, free
 * wartime Privateer, war upkeep drain, 10ec eligibility roll, standing
 * alliances, and last the Indian matrix tick with its "Natives grow hostile."
 * INFO popups (port_bugs.md #965, #1104). DOS's Euro treaty work is 6d8e's treaty
 * timers (ai_diplo_treaty_timers) and 13b0 on an encounter (below). */

/* FUN_5bfb_3180 -> 153e with an AI self (raw 97406) -> 13b0. */
void ai_diplo_13b0_encounter(ColonizeTurnContext* ctx, int mover, int other) {
  /* 153e raw 97404 refreshes 00f8 before branching to the AI audience. */
  turn_refresh_euro_rank(ctx);
  /* Raw 97406-97411: an AI self goes straight to 2a1f_065e = 13b0. The port's
   * "deep Indian hostility" skip that stood here has no DOS counterpart
   * (DOSBox 1557: Spain and France signed on first contact). */
  ai_diplo_13b0_treaty_tick(ctx, mover, other, false);
  ai_diplo_153e_finish_timer(ctx, mover, other);
  /* 153e returns local_8e = 1 on the AI branch, so 3180 (raw 98676-98678)
   * ORs MET (0x20) into both relation bytes. */
  if (ctx && ctx->col1) {
    ai_diplo_or_both(ctx->col1, mover, other, AI_DIPLO_MET);
  }
}

/*
 * DS:0x54f6 grudge/tension tier-crossing update — FUN_4cc6_00f2's second
 * half (viceroy_unpacked.c:80864-80900), never wired before this pass
 * (docs/archive/mysteries_catalog.md: "still no OpenCol accessor or struct field").
 *
 * Raw DOS body (only the reachable arm, see below):
 *   if (iVar5 < 100 || !(peace bit set)) {          // most calls take this
 *     if (iVar5 > 99) iVar5 = 99;
 *     if (iVar5/-5 != iVar2/-5) {                    // 5-pt tier crossing
 *       if (delta < 0) {
 *         for each tribe of this Indian nation:
 *           if ((iVar3>>1)-(iVar6>>1) < 2)            // always true, see below
 *             *(0x54f6 slot) = min(*(0x54f6 slot), iVar6>>1==0 ? 0x20 : 0x60);
 *           else
 *             *(0x54f6 slot) = 0;                     // DEAD, see below
 *       }
 *     }
 *   }
 * where iVar2/iVar5 are the OLD/NEW relation values (0..100 DOS scale,
 * same storage as ai_diplo_indian_relation_delta's own clamp) and
 * iVar3/iVar6 = ai_relation_quartile(iVar2)/(iVar5) — the
 * *same* FUN_281f_0a60 quartile bucketer ai.c already ported for 152e,
 * not a separate "combat strength" stat (archive/mysteries_catalog.md's framing
 * of this branch was a misreading of what FUN_281f_0a60 was bucketing —
 * flagging for doc correction, not changing that shared file here).
 *
 * The `else` branch (hard reset to 0 on a >=2-tier gap) is DEAD CODE:
 * quartile() only returns 0..3, so `>>1` is always 0 or 1, so the gap
 * `(iVar3>>1)-(iVar6>>1)` is always in {-1,0,1} — never >=2. Verified by
 * direct read of both call sites' value ranges, not assumed. Only the
 * clamp-down arm is implemented below.
 *
 * DOS reads iVar2/iVar5 already clamped to [0,100] from the same storage
 * this function's caller writes (0x5b1c == indian[].alarm_by_player, 0..100
 * in the port too); only the NEW value is capped to 99 for this tier check,
 * matching DOS's own `if (iVar5>99) iVar5=99`; storage itself is untouched.
 */
/* ===================== Indian tension tier, alarm delta & relation accessors (ai_diplo_indian_tension_tier_update .. ai_diplo_indian_relation) ===================== */
static void ai_diplo_indian_tension_tier_update(
  ColonizeCol1Save* col1,
  int indian_nation,
  int euro_nation,
  int old_relation,
  int new_relation,
  int delta
) {
  /* Operands are DOS alarm values (0..100), not the OpenCol relation view. */
  if (!col1 || !col1->tribe || delta >= 0 || euro_nation < 0 || euro_nation > 3) {
    return;
  }
  /* raw 80866-80868: only the NEW value is capped at 99; the old one stays
   * 0..100 (035c), so cooling from 100 to 99 counts as a tier crossing. */
  const int old100 = old_relation > 100 ? 100 : (old_relation < 0 ? 0 : old_relation);
  const int new99 = new_relation > 99 ? 99 : (new_relation < 0 ? 0 : new_relation);
  if (old100 / -5 == new99 / -5) {
    return; /* no tier boundary crossed */
  }
  const int cap = (ai_relation_quartile(new99) >> 1) == 0 ? 0x20 : 0x60;
  for (uint16_t ti = 0; ti < col1->head.tribe_count; ++ti) {
    if ((int)col1->tribe[ti].nation_id != indian_nation) {
      continue;
    }
    /*
     * The slot is the settlement record's own attitude[euro] word
     * (`(ti*9 + euro)*2 + 0x54f6` == `ti*0x12 + 0x54ec + 10 + euro*2`) =
     * ColonizeCol1Tribe.alarm[euro] {friction, attacks}. Repointed
     * 2026-09-08 off the phantom `indian_tension` array, which was never
     * saved and never non-zero, so this clamp was a no-op until now.
     * DOS compares signed (`if (cap < w) w = cap;`).
     */
    ColonizeCol1Tribe* t = &col1->tribe[ti];
    if (col1_tribe_attitude(t, euro_nation) > cap) {
      col1_tribe_attitude_set(t, euro_nation, cap);
    }
  }
}

static int ai_diplo_indian_slot(const ColonizeCol1Save* col1, int indian_nation, int euro_nation) {
  if (!col1 || euro_nation < 0 || euro_nation >= 4) {
    return -1;
  }
  const int idx = indian_nation - 4;
  return (idx < 0 || idx >= 8) ? -1 : idx;
}

int ai_diplo_indian_alarm(const ColonizeCol1Save* col1, int indian_nation, int euro_nation) {
  const int idx = ai_diplo_indian_slot(col1, indian_nation, euro_nation);
  if (idx < 0) {
    return 0;
  }
  const int a = (int)col1->indian[idx].alarm_by_player[euro_nation];
  return a > 100 ? 100 : a;
}

void ai_diplo_indian_alarm_delta(
  ColonizeCol1Save* col1,
  int indian_nation,
  int euro_nation,
  int delta
) {
  /*
   * FUN_4cc6_00f2: table[0x5b1c + (tribe*0x27+euro)*2] = clamp(old + delta, 0, 100);
   * on a 5-point tier crossing after a negative delta, clamp the tribes'
   * DS:0x54f6 tension slots (ai_diplo_indian_tension_tier_update), and clear
   * relation bit 4 (any cooling) / WAR bit 2 (below 75) both ways (281f_0a10).
   *
   * This is the whole of 00f2 EXCEPT its escalation tail (raw 80864-80915:
   * new alarm == 100 && PEACE bit -> RNG(0,10) mission burn via 2a1f_0398),
   * which lives in ai_contact_alarm_delta_00f2(_w). The tail needs the
   * post-add alarm to be 100, which a NEGATIVE delta can never produce (old
   * <= 100), so a bare call with delta < 0 IS the whole DOS body — the only
   * production callers left (Pocahontas FUN_4345_0342 case 0x10, the 1b0e
   * native-attack vent) pass negative deltas only. Any delta >= 0 must go
   * through the ai_contact wrapper.
   *
   * 2026-09-07d: the positive-delta halving moved here from the call sites —
   * DOS does it INSIDE 00f2 (raw 80844-80850): France (euro 1) halves, then
   * Founding Father 0x10 = Pocahontas halves again (quarter when both).
   * Callers must pass the RAW delta (ai_contact_alarm_bump_amount pre-halving
   * at alarm_delta call sites was retired the same pass; the helper itself was
   * deleted 2026-09-09 with its last caller, smell #72).
   */
  const int idx = ai_diplo_indian_slot(col1, indian_nation, euro_nation);
  if (idx < 0) {
    return;
  }
  if (delta > 0 && euro_nation == 1) {
    delta >>= 1; /* French national bonus */
  }
  /* euro_nation is 0..3 here: ai_diplo_indian_slot rejects anything else. */
  if (delta > 0 && founding_fathers_nation_has(col1, euro_nation, FF_POCAHONTAS)) {
    delta >>= 1;
  }
  const int old_v = (int)col1->indian[idx].alarm_by_player[euro_nation];
  int v = old_v + delta;
  if (v < 0) {
    v = 0;
  }
  if (v > 100) {
    v = 100;
  }
  col1->indian[idx].alarm_by_player[euro_nation] = (uint16_t)v;
  if (delta < 0) {
    /*
     * FUN_4cc6_00f2: 281f_0a10(tribe+4, euro, 4) on any cooling; (…, 2)
     * below 75. 0a10 = FUN_15b3_00d0 clear-BOTH-directions — until
     * 2026-09-08 the port cleared only the Indian-side euro_diplo byte and
     * left nation[].relation_by_indian stale (dual-mode accessor landed the
     * same day). Golden-neutral: relation_by_indian is 0x60 post-contact and
     * neither bit 4 nor bit 2 is set in it there.
     */
    ai_diplo_clear_both(col1, idx + 4, euro_nation, COL1_INDIAN_ATTACK_CONFIRMED_BIT);
    if (v < 0x4b) {
      ai_diplo_clear_both(col1, idx + 4, euro_nation, COL1_INDIAN_WAR_BIT);
    }
  }
  ai_diplo_indian_tension_tier_update(col1, indian_nation, euro_nation, old_v, v, delta);
}

void ai_diplo_indian_alarm_word_raw(ColonizeCol1Save* col1, int indian_nation, int index, int delta) {
  const int tribe = indian_nation - 4;
  if (!col1 || tribe < 0 || tribe >= 8 || index < 0) {
    return;
  }
  const size_t off = offsetof(ColonizeCol1Indian, alarm_by_player) +
                     ((size_t)tribe * 0x27u + (size_t)index) * 2u;
  if (off + 2 > sizeof(col1->indian)) {
    return; /* past the Indian records: not modelled */
  }
  uint8_t* p = (uint8_t*)col1->indian + off;
  int v = (int16_t)(p[0] | p[1] << 8);
  v += delta;
  if (v < 0) {
    v = 0;
  }
  if (v > 100) {
    v = 100;
  }
  p[0] = (uint8_t)(v & 0xff);
  p[1] = (uint8_t)((v >> 8) & 0xff);
}

void ai_diplo_indian_relation_delta(
  ColonizeCol1Save* col1,
  int indian_nation,
  int euro_nation,
  int delta
) {
  ai_diplo_indian_alarm_delta(col1, indian_nation, euro_nation, -delta);
}

uint8_t ai_diplo_indian_relation(
  const ColonizeCol1Save* col1,
  int indian_nation,
  int euro_nation
) {
  if (ai_diplo_indian_slot(col1, indian_nation, euro_nation) < 0) {
    return 0;
  }
  return (uint8_t)(100 - ai_diplo_indian_alarm(col1, indian_nation, euro_nation));
}

/* ===================== Talk reset, popup result application & privateer sighting (ai_diplo_talk_reset .. ai_euro_465b_privateer_sighting) ===================== */
void ai_diplo_talk_reset(void) {
  s_talk.active = 0;
}

COLONIZE_INTERNAL void ai_diplo_153e_test_peacemenu(
  ColonizeTurnContext* ctx, int human, int target, int dominance, int manly, int latch, int choice
) {
  memset(&s_talk.self, 0, sizeof(s_talk) - offsetof(Ai153eTalk, self));
  s_talk.active = 1;
  s_talk.self = human;
  s_talk.target = target;
  s_talk.dominance = dominance;
  s_talk.manly = manly;
  s_talk.latch = latch;
  s_talk.any_border = 1;
  s_talk.third = -1;
  s_talk.ally_pick = -1;
  s_talk.want_cargo = -1;
  s_talk.stage = AI_TALK_ST_PEACEMENU;
  ai_talk_resume(ctx, AI_TALK_ST_PEACEMENU, choice);
}

COLONIZE_INTERNAL void ai_diplo_153e_test_sieges(
  ColonizeTurnContext* ctx, int human, int target, int choice
) {
  memset(&s_talk.self, 0, sizeof(s_talk) - offsetof(Ai153eTalk, self));
  s_talk.active = 1;
  s_talk.self = human;
  s_talk.target = target;
  s_talk.usa = (ctx->col1->nation[target].nation_flags & 0x04u) != 0;
  s_talk.third = -1;
  s_talk.ally_pick = -1;
  s_talk.want_cargo = -1;
  s_talk.stage = AI_TALK_ST_SIEGES;
  ai_talk_resume(ctx, AI_TALK_ST_SIEGES, choice);
}

void ai_diplo_apply_popup_result(ColonizeTurnContext* ctx, const AiPopupState* popup) {
  if (!ctx || !popup || !popup->has_result) {
    return;
  }
  if (popup->result_cancelled) {
    /*
     * Esc on a 153e talk CHOICE (port_bugs.md #1636): FUN_6f74_2580 returns
     * -1 on Esc in every arm (LAB_6f74_2b9a, raw 116781), and every 153e
     * test is `local_a == N` (raw 97756..98363) except the @MILITARY list's
     * `local_a < 1` -> LAB_5bfb_30ca (raw 98297), so Esc answers the
     * stage as a non-match and the audience goes on (@WORTHY Esc ->
     * @GIVECASH / WAR). Resuming with -1 keeps the #462 guarantee: every
     * stage advances, so s_talk.active cannot wedge.
     */
    if (popup->result_tag == AI_POPUP_TAG_DIPLO_TALK && s_talk.active && popup->result_payload > 0) {
      ai_talk_resume(ctx, popup->result_payload, -1);
    }
    return;
  }
  /* DOS treaty notices (DIPLO_WAR / DIPLO_PEACE / DIPLO_BREAK) are OK popups:
   * no action on dismiss. The old choice_id 1/2 accept/refuse handlers for
   * DIPLO_WAR / DIPLO_PEACE were unreachable and carried invented "... refused
   * with %s" lines (port_bugs.md #1104). */
  if (popup->result_tag == AI_POPUP_TAG_DIPLO_TALK) {
    if (popup->result_choice_id > 0) {
      ai_talk_resume(ctx, popup->result_payload, popup->result_choice_id);
    }
    return;
  }
}

/* Lives here (not ai_euro.c) so the SLIM unit targets that compile ai_diplo.c
 * without ai_euro.c still link units.c's 465b move hook. */
/*
 * DOS-LITERAL FUN_465b_0000 raw 75527-75545 — the Privateer-sighting relation
 * bit.
 *
 * Re-verified 2026-09-23 (port_bugs.md #747). The old reading ("a Treasure Train
 * ending its move next to a foreigner") was a misread of the type constant:
 * the band is
 *
 *   if ((int)local_4 < 4) {                                  // tile owner is Euro
 *     if ((3 < uVar11) || (*(char *)(iVar12 * 0x1c + 0x3146) != '\x10')) {
 *       if ((uVar11 < 4) && (*(char *)(param_1 * 0x1c + 0x3146) == '\x10')) {
 *         nation[local_4].euro_relation[uVar11] |= 0x80;
 *         if (FUN_281f_04d4(0,100) < DS:0x53a6 + 1) {
 *           if (land_combat_strength[local_4] < land_combat_strength[uVar11])
 *                 |= 2;  else  |= 8;
 *
 * `param_1` is the MOVER entering (param_2,param_3), `uVar11` its owner
 * nibble (+0x3147 & 0xf), `iVar12` the occupant unit (FUN_281f_07e0) and
 * `local_4` the occupant's / tile's owner. Type 0x10 is @UNIT row 16 =
 * Privateer (the same function's ship band is 0xd..0x12 = Caravel..Man-O-War,
 * and the 20e6 census reads 0x10/0x11/0x12 as Privateer/Frigate/Man-O-War),
 * NOT a Treasure Train ('\n' = 0x0a). So the trigger is: a European's
 * Privateer moves onto a tile held by another European whose unit there is
 * not itself a Privateer.
 *
 * That also reconciles the only consumer: ai_diplo.c's @PIRACY talk stage
 * reads this bit together with `unit_type_counts[h][16]` — the speaker's
 * Privateer count.
 *
 * No war skip (the old "own addition" is gone — DOS ORs unconditionally), and
 * the roll is the literal inclusive `rng(0,100)`.
 *
 * 0x02 = AI_DIPLO_WAR when the sighting nation is the weaker of the two,
 * 0x08 = AI_DIPLO_AMICABLE otherwise (`-0x6be4` = land_combat_strength[4];
 * asm 465b `OR byte [BX+SI+0x883c],0x2`, viceroy_unpacked.asm 119153-119159).
 * Was AI_DIPLO_PEACE (0x40) until port_bugs.md #1137.
 */
void ai_euro_465b_privateer_sighting(
  ColonizeCol1Save* col1,
  const ColonizeUnitPool* units,
  ColonizeDosRng* rng,
  int mover_id,
  int occupant_id
) {
  if (!col1 || !units || mover_id < 0 || occupant_id < 0) {
    return;
  }
  const ColonizeUnit* mover = units_get_const(units, mover_id);
  const ColonizeUnit* occ = units_get_const(units, occupant_id);
  if (!mover || !mover->active || !occ || !occ->active) {
    return;
  }
  const int mn = mover->nation_id;
  const int tn = occ->nation_id;
  /* uVar11 < 4 && (int)local_4 < 4 && local_4 != uVar11 (bVar4). */
  if (mn < 0 || mn >= 4 || tn < 0 || tn >= 4 || mn == tn) {
    return;
  }
  /* mover type == 0x10 (Privateer); occupant type != 0x10. */
  if (units_type_kind(units_type(units, mover->type_index)) != UNITS_KIND_PRIVATEER) {
    return;
  }
  if (units_type_kind(units_type(units, occ->type_index)) == UNITS_KIND_PRIVATEER) {
    return;
  }
  const uint8_t before = ai_diplo_read(col1, tn, mn);
  ai_diplo_write(col1, tn, mn, (uint8_t)(before | AI_DIPLO_PRIVATEER_SIGHTED));
  if (rng && dos_rng_range(rng, 0, 100) < (int)col1->head.difficulty + 1) {
    const int their_strength = col1->stuff.land_combat_strength[tn];
    const int our_strength = col1->stuff.land_combat_strength[mn];
    const uint8_t follow =
      (their_strength < our_strength) ? AI_DIPLO_WAR : AI_DIPLO_AMICABLE;
    const uint8_t cur = ai_diplo_read(col1, tn, mn);
    ai_diplo_write(col1, tn, mn, (uint8_t)(cur | follow));
    /* TB-54 mirror, but not onto a human victim: the human's own row takes
     * DOS's WAR, while mirroring it would put the AI at war with the player
     * with no contact and no declaration (playtest pt4 L6). */
    if (follow == AI_DIPLO_WAR && !dos_buggy_behavior() &&
        !col1_nation_is_human(col1, tn, (int16_t)col1->head.human_player)) {
      ai_diplo_or_both(col1, tn, mn, AI_DIPLO_WAR); /* TB-54 */
    }
  }
}

/* ===================== War ledger: improved peace momentum (ai_diplo_war_ledger_reset .. ai_diplo_war_momentum) ===================== */

/* MOD_AI_IMPROVEMENTS #1913 (not DOS; docs/ai_euro_improvement_spec.md "Wars
 * stick"): per ordered Euro pair, the war's first turn (+1, 0 = not at war),
 * the fights `a` won minus lost against `b` and the colonies `a` took from `b`
 * minus lost to it, since the war began, and the turn (+1) of the last 13b0
 * peace test (#1914). Kept only with the mod on, cleared when the pair's WAR
 * bits are; saved in RTST record 20. */
enum { AI_WAR_TOOK_MAX = 7 };
typedef struct {
  uint16_t start;
  int16_t fights;
  uint16_t checked;
  uint16_t took[AI_WAR_TOOK_MAX]; /* #1975: turn + 1 of colonies `a` took from `b`, newest replacing oldest */
} AiDiploWar;

static AiDiploWar s_war[4][4];

/* A fresh war is worth AI_WAR_FRESH; that falls by one every AI_WAR_TIRE_TURNS
 * turns, without a floor (#1975: by ~70 turns it outweighs every other term,
 * so any war ends at its next peace test). */
enum {
  AI_WAR_WORTHY_WEIGHT = 4,
  AI_WAR_FRESH = 3,
  AI_WAR_TIRE_TURNS = 4,
  AI_WAR_FIGHTS_CAP = 4,   /* net fights / 2 */
  AI_WAR_COLONIES_CAP = 6, /* net colonies * 2 */
  AI_WAR_QUIET_TURNS = 30, /* #1914: peace test without an encounter */
  AI_WAR_DECAY_TURNS = 10, /* #1975: fights halve */
  AI_WAR_TOOK_TURNS = 30,  /* #1975: colonies taken count this long */
};

void ai_diplo_war_ledger_reset(void) {
  memset(s_war, 0, sizeof s_war);
}

static void ai_diplo_war_ledger_sync(const ColonizeCol1Save* col1, int a, int b) {
  if (!mods_on(MOD_AI_IMPROVEMENTS) || a < 0 || a > 3 || b < 0 || b > 3 || a == b) {
    return;
  }
  const bool war = ((col1->nation[a].euro_relation[b] | col1->nation[b].euro_relation[a]) &
                    AI_DIPLO_WAR) != 0;
  if (!war) {
    memset(&s_war[a][b], 0, sizeof s_war[a][b]);
    memset(&s_war[b][a], 0, sizeof s_war[b][a]);
  } else if (!s_war[a][b].start) {
    s_war[a][b].start = s_war[b][a].start = (uint16_t)(col1->head.turn + 1u);
    s_war[a][b].checked = s_war[b][a].checked = s_war[a][b].start;
  }
}

static void ai_diplo_war_mark_checked(const ColonizeCol1Save* col1, int a, int b) {
  if (a >= 0 && a < 4 && b >= 0 && b < 4 && a != b && s_war[a][b].start) {
    s_war[a][b].checked = s_war[b][a].checked = (uint16_t)(col1->head.turn + 1u);
  }
}

static bool ai_diplo_war_quiet_due(const ColonizeCol1Save* col1, int a, int b) {
  return a >= 0 && a < 4 && b >= 0 && b < 4 && a != b && s_war[a][b].start &&
         (int)col1->head.turn + 1 - (int)s_war[a][b].checked >= AI_WAR_QUIET_TURNS;
}

static bool ai_diplo_war_pair(int a, int b) {
  return a >= 0 && a < 4 && b >= 0 && b < 4 && a != b && s_war[a][b].start != 0;
}

/* #1975: every AI_WAR_DECAY_TURNS the fights tally halves, and a colony
 * taken counts for AI_WAR_TOOK_TURNS, so momentum weighs recent progress: a
 * winner that kept fights it won and colonies it took 100 turns ago scored +4
 * forever and never made peace (all-AI replays: wars of 100 and 180 turns
 * with no capture after the first 70). */
static void ai_diplo_war_decay(const ColonizeCol1Save* col1, int a, int b) {
  if (ai_diplo_war_pair(a, b) && col1->head.turn % AI_WAR_DECAY_TURNS == 0) {
    s_war[a][b].fights /= 2;
    s_war[b][a].fights /= 2;
  }
}

void ai_diplo_war_note_fight(int winner, int loser) {
  if (ai_diplo_war_pair(winner, loser)) {
    s_war[winner][loser].fights++;
    s_war[loser][winner].fights--;
  }
}

void ai_diplo_war_note_capture(int captor, int loser, int turn) {
  if (ai_diplo_war_pair(captor, loser)) {
    uint16_t* took = s_war[captor][loser].took;
    int slot = 0;
    for (int i = 1; i < AI_WAR_TOOK_MAX; ++i) {
      if (took[i] < took[slot]) {
        slot = i;
      }
    }
    took[slot] = (uint16_t)(turn + 1);
  }
}

/* Colonies `a` took from `b` in the last AI_WAR_TOOK_TURNS turns. */
static int ai_diplo_war_took_recent(const AiDiploWar* w, int turn) {
  int n = 0;
  for (int i = 0; i < AI_WAR_TOOK_MAX; ++i) {
    n += w->took[i] && turn + 1 - (int)w->took[i] < AI_WAR_TOOK_TURNS;
  }
  return n;
}

static int ai_diplo_war_clamp(int v, int cap) {
  return v < -cap ? -cap : v > cap ? cap : v;
}

int ai_diplo_war_momentum(const ColonizeTurnContext* ctx, int a, int b) {
  int m = ai_euro_10ec_war_worthy(ctx, a, b) ? AI_WAR_WORTHY_WEIGHT : 0;
  if (!ctx || !ctx->col1 || !ai_diplo_war_pair(a, b)) {
    return m;
  }
  const AiDiploWar* w = &s_war[a][b];
  const int turns = (int)ctx->col1->head.turn + 1 - (int)w->start;
  const int fresh = AI_WAR_FRESH - (turns > 0 ? turns : 0) / AI_WAR_TIRE_TURNS;
  const int turn = (int)ctx->col1->head.turn;
  const int colonies = ai_diplo_war_took_recent(w, turn) - ai_diplo_war_took_recent(&s_war[b][a], turn);
  return m + fresh + ai_diplo_war_clamp(w->fights / 2, AI_WAR_FIGHTS_CAP) +
         ai_diplo_war_clamp(colonies * 2, AI_WAR_COLONIES_CAP);
}

bool ai_diplo_war_ledger_export(uint8_t out[AI_DIPLO_WAR_LEDGER_SIZE]) {
  bool any = false;
  for (int a = 0; a < 4; ++a) {
    for (int b = 0; b < 4; ++b) {
      const AiDiploWar* w = &s_war[a][b];
      uint8_t* p = out + (a * 4 + b) * AI_DIPLO_WAR_LEDGER_PAIR;
      const uint16_t v[3 + AI_WAR_TOOK_MAX] = {w->start, (uint16_t)w->fights, w->checked,
                                               w->took[0], w->took[1], w->took[2], w->took[3],
                                               w->took[4], w->took[5], w->took[6]};
      for (int k = 0; k < 3 + AI_WAR_TOOK_MAX; ++k) {
        p[2 * k] = (uint8_t)v[k];
        p[2 * k + 1] = (uint8_t)(v[k] >> 8);
      }
      any = any || w->start != 0;
    }
  }
  return any;
}

/* v2 (#1975): 16 x {start, fights, checked, took[7]}; v1 (#1913): 16 x
 * {start, fights, colonies, checked}, its net colonies dropped. */
void ai_diplo_war_ledger_import(const uint8_t* in, size_t len) {
  const bool v1 = len == AI_DIPLO_WAR_LEDGER_V1_SIZE;
  if (!v1 && len != AI_DIPLO_WAR_LEDGER_SIZE) {
    return;
  }
  memset(s_war, 0, sizeof s_war);
  for (int a = 0; a < 4; ++a) {
    for (int b = 0; b < 4; ++b) {
      const uint8_t* p = in + (a * 4 + b) * (v1 ? 8 : AI_DIPLO_WAR_LEDGER_PAIR);
      AiDiploWar* w = &s_war[a][b];
      w->start = (uint16_t)(p[0] | p[1] << 8);
      w->fights = (int16_t)(uint16_t)(p[2] | p[3] << 8);
      if (v1) {
        w->checked = (uint16_t)(p[6] | p[7] << 8);
        continue;
      }
      w->checked = (uint16_t)(p[4] | p[5] << 8);
      for (int k = 0; k < AI_WAR_TOOK_MAX; ++k) {
        w->took[k] = (uint16_t)(p[6 + 2 * k] | p[7 + 2 * k] << 8);
      }
    }
  }
}
