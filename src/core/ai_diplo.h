#ifndef COLONIZE_AI_DIPLO_H
#define COLONIZE_AI_DIPLO_H

#include <stdint.h>
#include <stdbool.h>

#include "core/col1_save.h"
#include "core/turn.h"

/*
 * Euro diplomacy — partial structural port of FUN_15b3_* + FUN_5bfb war/ally.
 * Thin map: original_sources_annotated/ai/euro_diplo.md
 */

/*
 * FUN_15dc_00a2: the relation/alarm quartile bucketer — <25 → 0, <50 → 1,
 * <75 → 2, else 3. DOS uses the same four bands for Indian relation, Indian
 * alarm and the 20e6 Euro scorer alike.
 *
 * Audit AK-22 / AC-13: written out three times (ai.c's
 * ai_indian_152e_quartile, ai_diplo.c's ai_diplo_indian_relation_quartile,
 * ai_euro.c's ai_euro_20e6_quartile), each with a comment explaining the
 * duplication was deliberate "to avoid cross-module coupling", plus a fourth
 * and fifth spelling inside ai_contact.c (ai_contact_2820_quartile as a
 * ternary chain, ai_contact_alarm_quartile as ifs). All five were verified
 * identical for every input before this was extracted — same thresholds,
 * same return values, no clamping on either side.
 */
static inline int ai_relation_quartile(int v) {
  if (v < 25) {
    return 0;
  }
  if (v < 50) {
    return 1;
  }
  if (v < 75) {
    return 2;
  }
  return 3;
}

/*
 * nation.euro_relation[peer] bit map — re-derived 2026-08-27 from the DOS
 * writers (T1.19): 0x20 MET (FUN_5bfb_022e/3180 first contact), 0x40 PEACE
 * (FUN_5bfb_0182 / 13b0 peace branch / 3844_0442; cleared at every attack
 * site), 0x02 WAR (FUN_465b_0000, 5fef_1b0e, 684c_08c0, 6cb2_24b8 attacks;
 * 13b0 paid @SMITE*), 0x01 planner war-intent (FUN_521d_6d8e, 1-in-4 roll
 * while bit 0x08 is up; cleared by 465b after the attack), 0x10 crown-arms
 * event (FUN_38fd_5930). Same encoding as indian.euro_diplo. Real saves show
 * 00/20/22/60/a0/e0/e2/e8 and the bits are directional (a→b ≠ b→a).
 * AI_DIPLO_ATTACK_CONFIRMED (0x04, ex-ALLY) is never SET on Euro pairs (DOS uses 0x04 only on
 * Indian pairs as "attack-village confirmed"; the OpenCol-only alliance
 * machinery that set it was retired T2.4 2026-09-06). Readers left: the
 * self-pair virtual in ai_diplo_read, and ai_king 2244's byte-faithful
 * eligibility check (reduces to self-only, as in DOS). 0x08 AMICABLE and
 * 0x80 TREASURE_ALERT are DOS bits too — see the block below.
 */
#define AI_DIPLO_WAR 0x02
#define AI_DIPLO_PEACE 0x40
/* 0x04: DOS sets it only on Indian pairs ("attack-village confirmed"); the
 * self-pair virtual in ai_diplo_read still returns it. Was AI_DIPLO_ALLY. */
#define AI_DIPLO_ATTACK_CONFIRMED 0x04
#define AI_DIPLO_MET 0x20
#define AI_DIPLO_WAR_INTENT 0x01
#define AI_DIPLO_CROWN_ARMED 0x10 /* FUN_38fd_5930 @KINGNEWWAR: Crown cancelled our peace with this peer */
/*
 * Treasure Train tension bump (euro_unit_act.md). Writer corrected
 * 2026-09-09 to FUN_465b_0000 (viceroy_unpacked.c:75527-75545); the old
 * FUN_4720_049e citation was wrong. DOS sets the real bit 0x80 there
 * (confirmed transient alert, set/cleared elsewhere in FUN_15b3_153e)
 * plus a weaker/stronger follow-up bit, DOS-LITERAL "2"/"8".
 *
 * The weaker-target follow-up is DOS literal `2` = 0x02 = `AI_DIPLO_WAR`
 * (viceroy_unpacked.asm 119153-119159 `OR byte [BX+SI+0x883c],0x2`). A
 * 2026-08-15 pass had read it as `AI_DIPLO_PEACE` (0x40); corrected
 * 2026-10-22 (port_bugs.md #1137). `FUN_1000_8c28` (= `FUN_0000_5b34`) is a
 * raw-byte accessor: nation < 4 reads `euro_relation`, >= 4 reads
 * `indian[t].euro_diplo` (see ai_diplo.c's quadrant map).
 *
 * 2026-08-27 static close: DOS bit 0x08 = "amicable-negotiation latch".
 * Set at 153e's common tail (viceroy_unpacked.c:98415) when the pair is
 * already MET and (peace kept or target weaker). Consumed by
 * FUN_521d_6d8e: when the pair's cooldown (nation +0x40.. treaty_timer) reads 0 and
 * the latch is set, 1-in-3 per turn → `rel = (rel & 0xb7) | WAR` (clears
 * 0x08|0x40, declares war) — a random relapse after a truce cools off.
 * Also read by the 0a60 continent-stance gate (ai_euro.c) and cleared by
 * FUN_43f7_0108's 0x0b mask. Also listed by the foreign-affairs report
 * (string 0x42).
 *
 * 2026-09-09 collision reconciled (smell #99), citation corrected again
 * 2026-09-23 (port_bugs.md #747). The follow-up bits were once carried as a
 * OpenCol-only `AI_DIPLO_TREASURE_STRONGER` stand-in; **REFUTED — the write is
 * DOS's own.** The writer is `FUN_465b_0000` (viceroy_unpacked.c:75527-75545),
 * and the acting unit is a **Privateer** (`+0x3146 == 0x10` = @UNIT row 16;
 * the earlier note here read that constant as "a Treasure", which was wrong —
 * a Treasure Train is `'\n'` = 0x0a). The band fires when a European's
 * Privateer moves onto a tile held by another European whose unit there is
 * not itself a Privateer, and does
 * `nation[target].euro_relation[actor] |= 0x80`, then on
 * `rng(0,100) < difficulty+1` compares `land_combat_strength` (`-0x6be4`)
 * and ORs **`2` when the target is weaker, `8` when it is not** — the same
 * literal 0x08 the 153e tail sets. So DOS itself writes this bit from two
 * sites into one latch with one consumer; there is no double-booking to
 * split. Renamed `AI_DIPLO_AMICABLE` to stop the name asserting otherwise.
 *
 * The bit's only consumer is ai_diplo.c's @PIRACY talk stage, which reads it
 * next to `unit_type_counts[h][16]` — the speaker's Privateer count — which
 * is what pinned the type constant.
 */
/* DOS bit 0x80: "your Privateer was seen" — FUN_465b_0000 raw 75527-75545. */
#define AI_DIPLO_PRIVATEER_SIGHTED 0x80

/* DOS bit 0x08: amicable-negotiation latch (153e tail + 465b Privateer arm). */
#define AI_DIPLO_AMICABLE 0x08

/*
 * FUN_465b_0000 raw 75527-75545 — the Privateer-sighting relation bit above.
 * Defined in ai_diplo.c (so SLIM test targets link) and called
 * from the shared move handler when a mover enters a tile held by a
 * differently-owned unit, before the attack resolves.
 */
void ai_euro_465b_privateer_sighting(
  ColonizeCol1Save* col1,
  const ColonizeUnitPool* units,
  ColonizeDosRng* rng,
  int mover_id,
  int occupant_id
);


/*
 * FUN_5bfb_153e phase 1 — negotiation worthiness score for the human-self
 * diplomacy encounter (FUN_5bfb_3180 caller). Real terms as of 2026-08-27:
 * G-table continent tallies (colonies / land units / exposed combat /
 * skilled), the per-colony FUN_5bfb_0000 border probe, the DS:0x53c8
 * cooldown stamp (refreshed to `turn` as a side effect), DS:0xa153 top-
 * ranked nation, Franklin, the treasury clamp. Only the AI-self entry
 * branch (13b0) runs for AI nations — DOS never scores an AI self here.
 * The commit / demand / flavor phases (raw ~594+) live in the
 * ai_diplo_153e_encounter talk machine (@WANTSTUFF included, 2026-09-06).
 */
typedef struct Ai153eWorthinessScore {
  int handled;         /* raw uStack_8e - did the phase run to completion */
  int worthy;           /* raw bVar12/iStack_a8 at phase end */
  int dominance_bonus;  /* raw iStack_ce */
  int score;             /* raw uStack_68 - feeds the (unported) commit phase */
  int at_war;            /* raw uStack_ae: euro_relation[target][self] bit 0x02,
                             direct (non-accessor) read = WAR (T1.19 bit map;
                             the older "consistent with PEACE" reading is retired) */
  int old_stamp;         /* raw local_8c: DS:0x53c8[target] before the refresh */
  int own_border;        /* raw local_8: Σ border-probe value where the human's units matched.
                             2026-09-06 asm note (OVL16 0x1BED-0x1C7B): the probe call site
                             pushes param_3 (target) fixed, and FUN_5bfb_0000 only ever writes
                             param_4 or -1 into its matched-out — so the matched==param_2
                             branch is DEAD in DOS and own_border is always 0. OpenCol
                             reproduces that under dos_buggy_behavior(); the fix probes
                             target colonies for self's units (tolerated_dos_bugs_ai.md
                             TB-61). */
  int border_value;      /* raw local_b2: Σ (doubled off-continent) target-matched probe value */
  int any_border;        /* raw local_62: any target-matched colony probe */
  int forced;            /* raw iStack_c: forced-conflict flag AFTER the Franklin /
                             difficulty-threshold overrides — phase 2's rival-tally
                             demotion is skipped while it is set (raw :97650). */
} Ai153eWorthinessScore;

Ai153eWorthinessScore ai_diplo_153e_worthiness_score(
  ColonizeTurnContext* ctx, int self, int target, int encounter_unit, int forced_gate
);

/* FUN_5bfb_00f8 rank table: DS:0xa153, the top-ranked Euro nation (-1 if no col1). */
int ai_diplo_00f8_top_ranked_nation(const ColonizeCol1Save* col1);

/*
 * DS:0x9566 (`−0x6a9a`), stride 3, indexed by Euro nation — the per-leader
 * trait triple. **Resolved 2026-09-06d**: the writer is the NAMES.TXT
 * loader (`viceroy_unpacked.c:120960-120977`), whose `@LEADERNAME` pass
 * reads one name string into `DS:0x540e + nation*0x34` and then three
 * numbers into `−0x6a9a[nation*3 + 0..2]`. In the shipped NAMES.TXT:
 *
 *   Walter Raleigh        1, -1,  0     (England)
 *   Jacques Cartier       0,  1,  0     (France)
 *   Christopher Columbus  1,  0, -1     (Spain)
 *   Michiel De Ruyter    -1,  0,  1     (Netherlands)
 *
 * Signed bytes in {−1, 0, +1}. Column 0 is the belligerence term: it is
 * subtracted from the "how many rivals am I already at odds with" tally in
 * `FUN_5bfb_10ec` (war-worthiness) and in `FUN_521d_153e`'s peace-pressure
 * count, so a higher value means "declares war on thinner grounds".
 * Column 1 feeds `FUN_521d_03d0` (`4 − t1` divisor, `t1*3 − 7`), column 2
 * `FUN_5952_035e`'s `(t2 + 2) * 50`; those two are read but not yet wired
 * in this port. Live copy confirmed in every DOS save (Stuff file-off 0,
 * OpenCol `unknown34_pad`) and in the `original_memory_dumps` DOSBox-X
 * `Memory` blobs at DS:237D + 0x9566.
 *
 * `column` 0..2, `nation` 0..3; 0 when unavailable.
 */
int ai_diplo_leader_trait(const ColonizeTurnContext* ctx, int nation, int column);

/*
 * FUN_5bfb_3180 Euro x Euro branch -> FUN_5bfb_153e phases 2-4: the human's
 * unit `unit_id` stands next to a unit of AI nation `target`. Runs phase 1
 * (unmet pair / 16-turn cooldown gate) and, when it opens, drives the
 * encounter dialog through ctx->ai_popups (AI_POPUP_TAG_DIPLO_TALK).
 * Returns 1 when a talk started. `dir` = DOS param_5, the 3180 direction
 * index (MAP_DIR8 order) from unit_id to the encountered tile; the @WANTSTUFF
 * source colony is read only there (raw 97598-97601). -1 = none.
 */
int ai_diplo_153e_encounter(
  ColonizeTurnContext* ctx, int human, int target, int unit_id, int dir
);

/*
 * Same talk with DOS param_6 = 1: FUN_5f7a_000e's Meet With Mayor pushes 1
 * (asm `PUSH 0x1` ahead of the 6662_0086 direction arg), so the unmet /
 * 16-turn cooldown gate always opens and the port's per-turn pair latch is
 * skipped. port_bugs.md #453.
 */
int ai_diplo_153e_encounter_forced(
  ColonizeTurnContext* ctx, int human, int target, int unit_id, int dir
);

/*
 * FUN_15b3_0004 / 0032 / 0066 / 00d0 (decomp 9056-9117). Byte-audited
 * 2026-09-08: both sides take the FULL 0..11 nation space (4 Euro + 8
 * Indian) and the pair resolves to one of four OpenCol fields —
 * nation[].euro_relation[] / nation[].relation_by_indian[] /
 * indian[].euro_diplo[] / indian[].unknown33_pad[] — see the quadrant map
 * on ai_diplo_flag_byte in ai_diplo.c. Out-of-range reads 0 / writes nothing.
 * Self-pair is an OpenCol virtual (read → PEACE|ALLY, write → no-op); DOS has
 * no self case, so byte-faithful callers must go to the field directly.
 */
uint8_t ai_diplo_read(const ColonizeCol1Save* col1, int nation_a, int nation_b);
void ai_diplo_write(ColonizeCol1Save* col1, int nation_a, int nation_b, uint8_t value);
void ai_diplo_or_both(ColonizeCol1Save* col1, int nation_a, int nation_b, uint8_t bits);
void ai_diplo_clear_both(ColonizeCol1Save* col1, int nation_a, int nation_b, uint8_t bits);
/* FUN_465b_0000 raw 75567-75593, computer attacker: returns 1 when a treaty
 * (0x40 either way) was broken. */
int ai_diplo_465b_band(ColonizeCol1Save* col1, int attacker, int defender);
/* The same band with its @SNEAK / @CANCELPEACE / @DECLAREWAR chrome (human a
 * party); returns 1 when the caller must set BGM pool 4 (FUN_281f_04ac(4)). */
int ai_diplo_465b_band_ctx(ColonizeTurnContext* ctx, int attacker, int defender);
/* FUN_2b5a_1112 raw 42410-42413: fortify Break Treaty relation writes. */
void ai_diplo_2b5a_1112_break_treaty(ColonizeCol1Save* col1, int self, int partner);

int ai_diplo_at_war(const ColonizeCol1Save* col1, int nation_a, int nation_b);
/* Declare: clear PEACE, or WAR|MET both ways, zero DS:0x53c8 for Euro pairs.
 * No sting, no Franklin gate (port_bugs.md #472). */
void ai_diplo_declare_war(ColonizeCol1Save* col1, int nation_a, int nation_b);
/* Test fixture helper: clear WAR both ways, set PEACE|MET (no production
 * caller; DOS treaties are signed by FUN_5bfb_13b0). */
void ai_diplo_make_peace(ColonizeCol1Save* col1, int nation_a, int nation_b);

/* NAMES.TXT @NATIONALITY adjective (WoI-aware); else Col1 country_name; else "". */
const char* ai_diplo_rival_name(const ColonizeCol1Save* col1, int nation);

/* 6d8e step 4: decrement per-rival treaty timer bytes (before planning);
 * also thin peaceful Indian relation drift when not at Euro war. */
void ai_diplo_treaty_timers(ColonizeTurnContext* ctx, int nation_id);

/* FUN_5bfb_13b0 from an AI mover's 3180 land encounter with another AI. */
void ai_diplo_13b0_encounter(ColonizeTurnContext* ctx, int mover, int other);

/*
 * DOS-native Indian nation alarm (FUN_15dc_00e0 read / FUN_4cc6_00f2 write):
 * indian[idx].alarm_by_player[euro], 0..100, HIGH = HOSTILE. Map-gen seeds
 * RNG(0,14); first contact clamps <= 20; no per-turn decay (TURN3-7 saves).
 * Use these at sites transcribed from DOS (152e, 1816, 2820, 417e, 0x4b gates).
 */
int ai_diplo_indian_alarm(const ColonizeCol1Save* col1, int indian_nation, int euro_nation);
/* FUN_4cc6_00f2 minus its alarm==100 mission-burn tail. Unreachable for
 * delta < 0, so a bare call is the whole DOS body only for negative deltas
 * (Pocahontas, the 1b0e vent); delta >= 0 goes through
 * ai_contact_alarm_delta_00f2 / _w. */
void ai_diplo_indian_alarm_delta(
  ColonizeCol1Save* col1,
  int indian_nation,
  int euro_nation,
  int delta
);
/* FUN_4cc6_00f2 with a non-European "euro" index: the clamped word add lands
 * in the flat table DS:0x5b1c + (tribe*0x27 + index)*2, i.e. wherever that
 * word falls in the Indian records (alarm_by_player = words 35..38 of each
 * 0x4e-byte record). No halving (France / Pocahontas test euro 0..3). */
void ai_diplo_indian_alarm_word_raw(ColonizeCol1Save* col1, int indian_nation, int index, int delta);

/*
 * OpenCol-side "relation" view of the same store: relation = 100 - alarm
 * (high = friendly), delta d == alarm_delta(-d). Kept for the fandom-derived
 * sites written in relation terms. nation.relation_by_indian is NOT this
 * scalar — in every DOS save it is the 0x60 (MET|PEACE) flag byte.
 */
void ai_diplo_indian_relation_delta(
  ColonizeCol1Save* col1,
  int indian_nation,
  int euro_nation,
  int delta
);

/* Read-only pair of relation_delta: indian_nation 4..11 → Euro cell.
 * Contact/king consumers; does not invent combat %. */
uint8_t ai_diplo_indian_relation(
  const ColonizeCol1Save* col1,
  int indian_nation,
  int euro_nation
);

/* Relation (100-alarm) for a met slot, 0 when unmet (euro_diplo MET bit clear). */
uint8_t ai_diplo_indian_read(const ColonizeCol1Save* col1, int euro_nation, int indian_idx);

/* At war with an Indian nation when met and either the euro_diplo WAR bit is
 * set or relation < AI_DIPLO_INDIAN_AT_WAR_REL (26), i.e. DOS alarm > 0x4a —
 * the FUN_5bfb_153e hostile tier. (Comment said 50 until 2026-09-09, smell
 * #57; the live constant has been 26 since the 153e band was ported.) */
int ai_diplo_indian_at_war(const ColonizeCol1Save* col1, int euro_nation, int indian_idx);

/*
 * FUN_5fef_1b0e LAB_5fef_362a capital-razed block: alarm clamped down to 15
 * (via the 4cc6_00f2 delta, which clears WAR) and the dwellings' friction /
 * attack counters zeroed. No peace or capital bit write.
 */
void ai_diplo_indian_capital_surrender(
  ColonizeCol1Save* col1,
  int indian_nation,
  int euro_nation
);

/* Apply a human choice from a map AI diplomacy popup. No-op if tag mismatch,
 * cancelled, or OK (choice_id 0). DOS treaty notices are OK popups; the full
 * FA 3f41 peace audience remains parked. */
void ai_diplo_apply_popup_result(ColonizeTurnContext* ctx, const AiPopupState* popup);
/* Drop any in-flight 153e talk (new game / load: its popups are gone with the
 * old queue, and a stuck talk blocks every later encounter). */
void ai_diplo_talk_reset(void);

/* MOD_AI_IMPROVEMENTS #1913 war ledger (ai_diplo.c): per Euro pair at war, its
 * first turn, net fights, last peace test and colonies taken (#1975); the improved 13b0
 * peace test reads ai_diplo_war_momentum (> 0 = `a` wants to fight on), on an
 * encounter or after 30 turns without one (#1914). Saved in RTST 20. */
#define AI_DIPLO_WAR_LEDGER_PAIR 20 /* #1975 v2: start, fights, checked, 7 capture turns */
#define AI_DIPLO_WAR_LEDGER_SIZE (4 * 4 * AI_DIPLO_WAR_LEDGER_PAIR)
#define AI_DIPLO_WAR_LEDGER_V1_SIZE (4 * 4 * 8)
void ai_diplo_war_ledger_reset(void);
void ai_diplo_war_note_fight(int winner, int loser);
void ai_diplo_war_note_capture(int captor, int loser, int turn);
int ai_diplo_war_momentum(const ColonizeTurnContext* ctx, int a, int b);
bool ai_diplo_war_ledger_export(uint8_t out[AI_DIPLO_WAR_LEDGER_SIZE]); /* false = no war */
void ai_diplo_war_ledger_import(const uint8_t* in, size_t len);

#endif
