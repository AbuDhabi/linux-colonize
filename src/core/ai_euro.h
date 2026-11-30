#ifndef COLONIZE_AI_EURO_H
#define COLONIZE_AI_EURO_H

#include "core/turn.h"

/*
 * Euro AI dispatcher T0 — FUN_521d_6d8e / 0a60 / 5d04 / 5b66 / 20e6.
 * Called from ai_euro_nation_turn after crosses.
 */

void ai_euro_dispatcher_turn(ColonizeTurnContext* ctx, int nation_id);

/*
 * Port-only watch over FUN_521d_6d8e's unit loop, where DOS reads DS:0x828
 * (demo: a key or click at the top of every pass, raw 93203-93212) and
 * DS:0x826 (autoplay: camera on the unit before its act, a 0x1e-tick pause
 * after it, raw 93258-93311). The game installs it; NULL (tests, goldens)
 * costs nothing. `unit_done`: the act left the unit gone or without MP, the
 * case in which DOS pauses.
 */
typedef enum AiEuroWatchPhase {
  AI_EURO_WATCH_PASS = 0,
  AI_EURO_WATCH_BEFORE_ACT,
  AI_EURO_WATCH_AFTER_ACT
} AiEuroWatchPhase;
typedef void (*AiEuroWatchFn)(
  void* user, int nation_id, int unit_id, AiEuroWatchPhase phase, bool unit_done
);
void ai_euro_set_watch(AiEuroWatchFn fn, void* user);

/*
 * FUN_4962_0018 ship probe (raw 78239-78299): reset the nation's
 * ship-pressure tallies, then per own colony clear + rescan the blockade
 * pair (+0x1b bits 0x01/0x02) and refold the tallies. DOS runs this for
 * EVERY nation each turn via the nation EOT FUN_3844_00f2 (control != 2,
 * human included) — the human entry point is turn.c's TURN_PROC_FINISH;
 * AI nations get the identical probe inside ai_euro_colony_goals. The
 * human Custom House blockade gate (europe.c, ai_flags & 3) reads it.
 */
void ai_euro_census_ship_pressure_refresh(ColonizeTurnContext* ctx, int nation_id);
/* The colony's blockade pair as DOS 4962 counts it, before the DB-76 human
 * filter (dos_bugs.md DB-76); the @KINGFRIGATE gate reads this. */
uint8_t ai_euro_colony_dos_blockade_pair(const ColonizeColonyPool* pool, int colony_index);

/*
 * FUN_48d3_06ba head: tick this AI nation's Europe sailing lanes (port_bugs.md
 * #1056). Runs at the end of the nation's FUN_3844_00f2, before its
 * FUN_521d_6d8e turn. See ai_euro_ship.c.
 */
void ai_euro_europe_lane_tick(ColonizeTurnContext* ctx, int nation_id);

/*
 * FUN_5bfb_3180 after a committed step of `u` (FUN_465b_0000 tail, raw
 * 75794-75797): the human's arrow-key, goto, landfall and boarding steps.
 * Callers run it only for a real step; combat, village and colony entries
 * jump to LAB_465b_0bd1 and skip it. See ai_euro.c.
 */
void ai_euro_3180_after_step(ColonizeTurnContext* ctx, ColonizeUnit* u);

/*
 * FUN_15eb_28c8 — colonist work-plot job scoring, structural reference port
 * (docs/port_plan.md T1.17 / docs/port_plan.md W1.7). See ai_euro.c's own
 * header comment above the definition, and
 * original_sources_annotated/turn/colonist_work_plot_28c8.md, for scope and
 * fidelity notes. The structural entry point scores with plain (non-expert)
 * tile yields so tests/unit/test_ai_euro_28c8_job_score.c stays
 * hand-auditable; the live AI colony tick (ai_euro_colony_tick_5952,
 * W3.1 2026-08-29, DOS FUN_5952_035e) uses the same scorer with the
 * colonist's real profession.
 */
typedef struct AiEuro28c8JobCandidate {
  int job;   /* COLONIZE_JOB_*, or -1 if nothing scored */
  int tile;  /* 0..COLONIZE_COLONY_FIELD_TILES-1 */
  int score;
  int yield; /* winning tile's raw field yield (DOS DS:0x8dbe) */
} AiEuro28c8JobCandidate;

/* ai_euro_28c8_colonist_job_score_structural: test-only, ai_euro_internal.h. */

/*
 * FUN_15eb_2ea0 (raw 13162-13196) — the plot pass of DOS's colony recompute
 * FUN_15eb_3930. Seats a colonist who is not on a plot and is not a building
 * worker on the best-scored work plot (FUN_15eb_28c8), falling back to
 * Carpenter. Runs for HUMAN colonies too. `colonist_slot` >= 0 restricts it to
 * one colonist (the join path); -1 walks the roster.
 * colonies_seat_new_colonist is the sim-side entry point (port_bugs.md #562).
 */
void ai_euro_28c8_auto_assign_plots(ColonizeTurnContext* ctx, int colony_id, int colonist_slot);

/*
 * FUN_2f2b_348c raw 50600-50658: the number the colony-screen jobs menu prints for `job`
 * (< 0x13), colonist `slot` lifted off its plot (FUN_15eb_169c) and trial-assigned
 * (FUN_15eb_1068). A field job is FUN_15eb_28c8(slot, job)'s DS:0x8dbe, the yield of the
 * plot it would seat him on (0 when none scores; param_2 >= 0 gates every weight off, raw
 * 13026-13029, so the score is yld * 8 + 7 - |dx| - |dy|). An indoor job is FUN_281f_0cd6 ->
 * FUN_15eb_1d4c, the Statesman then + Jefferson / Paine / Newspaper or Printing Press.
 * *out_cargo = the @CARGO row DOS names after it (aiStack_c8; -1 = none). Reads only; DOS's
 * committing build-up seats are not reproduced (docs/dos_bugs_ui.md DB-54).
 */
int ai_euro_jobs_menu_estimate(
  const ColonizeColonyPool* pool,
  const ColonizeWorldMap* map,
  const ColonizeCol1Save* col1,
  const ColonizeColony* col,
  int slot,
  int job,
  int* out_cargo
);
/* FUN_2f2b_348c raw 50860-50863: the plot FUN_15eb_28c8(slot, job) elects (FUN_281f_0b6e) for
 * a colonist who picks field `job` from the jobs menu while working indoors; -1 = none
 * scores. Same scorer and context as the estimate above. */
int ai_euro_jobs_menu_plot(
  const ColonizeColonyPool* pool,
  const ColonizeWorldMap* map,
  const ColonizeCol1Save* col1,
  const ColonizeColony* col,
  int slot,
  int job
);
/* CYCLE.DAT, which DOS FUN_7a9d_0004 loads raw to DS:0x929e: the 5952
 * cascade's past-the-table per-nation reads land in it (ai_euro_5952_ds_byte).
 * Returns false (and keeps zeros) when the file cannot be read. */
bool ai_euro_load_cycle_dat(const char* path);


/*
 * FUN_5bfb_10ec — Euro A↔B "war-worthy" eligibility by military balance
 * (static port 2026-08-27, T1.20). Returns 1 when A may reasonably go to
 * war with B. Continent tallies via the 20e6 accessors; the −0x6a9a
 * belligerence term is real since 2026-09-06d (`ai_diplo_leader_trait`),
 * and the DS:0xa153 byte gate is skipped (never resolved).
 */
int ai_euro_10ec_war_worthy(const ColonizeTurnContext* ctx, int a, int b);

/*
 * Wagon Train village-errand latch — DOS byte DS:(unit_index * 0x1c + 0x3158).
 * The unit array base is DS:0x3144 (stride 0x1c = sizeof COL1 unit record),
 * so this is COL1 unit record +0x14 = ColonizeCol1Unit.cargo_hold[4]
 * (record map: holds_occupied +0x0c, cargo_item nibbles +0x0d..+0x0f,
 * cargo_hold[6] +0x10..+0x15 — src/core/col1_save.h ColonizeCol1Unit;
 * cross-check: +0x315b = record +0x17 = `profession`, the Treasure gold/100
 * byte, and +0x314a = record +0x06 = `origin`).
 *
 * DOS touches the byte for type 0x0c (Wagon Train) only:
 *   set 1  — FUN_521d_20e6 load matrix, land arm (viceroy_unpacked.c:84817,
 *            :90364 in the second entry point);
 *   read   — FUN_521d_20e6 dead-end band, guarded by `type == '\f'`
 *            (viceroy_unpacked.c:85154/:89943);
 *   clear  — FUN_4d56_2820 trade entry for non-person types
 *            (viceroy_unpacked.c:82121), and unit spawn init only when
 *            `type == '\f'` (viceroy_unpacked.c:7752).
 * For every sea type +0x14 is a real cargo hold, so the bridge must never
 * reinterpret it there.
 *
 * These accessors let col1_bridge round-trip the latch through the save.
 */
unsigned char ai_euro_wagon_errand_get(int unit_id);
void ai_euro_wagon_errand_set(int unit_id, unsigned char value);
void ai_euro_wagon_errand_clear_all(void);

/*
 * FUN_5952_035e raw 555-563 — the colony `+0x1b` bit 0x10 (NEEDS_COLONISTS)
 * latch, exposed so tests/unit/test_ai_euro_5d04_hire.c can pin the
 * threshold without driving a whole nation turn. See the definition in
 * ai_euro.c for the full citation.
 */
int ai_euro_colony_needs_colonists_5952(
  const ColonizeColonyPool* pool,
  const ColonizeWorldMap* map,
  const ColonizeColony* c
);

/*
 * The 5d04 hire chain's DOS @UNIT view of an OpenCol unit type (NAMES.TXT
 * @UNIT file order; -1 = unknown (ai_euro_20e6_dos_type); test-only ai_euro_5d04_dos_type_code in
 * ai_euro_internal.h), and the DS:0x5238 hull-space column for
 * a DOS @UNIT code. Exposed for tests — both are name-based, because the
 * chain runs on fixture pools whose indices are not DOS indices.
 */
int ai_euro_5d04_dos_type_space(const ColonizeUnitPool* pool, int dos_code);

/*
 * New-game / load hook (sibling of ai_goals_reset / founding_fathers_reset /
 * ai_contact_reset): clears this module's per-unit/colony/nation sticky
 * latches so they don't leak from a previous campaign in the same process.
 */
void ai_euro_reset(void);

/* mods.scout_spying (ai_euro_spy.c): computer Scouts infiltrate the human's
 * colonies. Intel persists in runtime_ext keyed by colony tile. */
void ai_euro_spy_reset(void);

/* MOD_AI_IMPROVEMENTS (docs/ai_euro_improvement_spec.md) applies to `nation`:
 * the mod is on and it is a computer colonial nation, not the human and not
 * the crown slot during the War of Independence. For code without a turn
 * context (production, Europe market); the AI turn uses ai_euro_improved. */
bool ai_euro_improved_nation(const ColonizeCol1Save* col1, int human_nation, int nation);
/* #1958: each of an improved AI colony's skilled graduates `slot[i]` (skill
 * `prof[i]`) not working his skill, whose skill the colony has no use for
 * while a colony nearby does (ai_euro_expert_target), leaves as a Colonist. */
void ai_euro_improved_place_graduates(
  const ColonizeWorld* w, ColonizeColony* c, const int* slot, const int* prof, int n
);
/* Preaching (not DOS): whether `col` is one of its nation's mission
 * colonies, where a Firebrand Preacher makes most crosses (Cathedral, SoL);
 * one per three Firebrand Preachers the nation seats, at least one. */
bool ai_euro_mission_colony(const ColonizeColonyPool* pool, const ColonizeCol1Save* col1, const ColonizeColony* col);
/* #1917: gold an improved nation keeps back for building upkeep
 * (MOD_BUILDING_UPKEEP); 0 for anyone else or with that mod off. */
enum { AI_EURO_UPKEEP_RESERVE_TURNS = 4 };
long ai_euro_upkeep_reserve(
  const ColonizeCol1Save* col1, const ColonizeColonyPool* pool, int human_nation, int nation
);
/* #1919: per-nation trade income, smoothed over about sixteen turns, tracked
 * while MOD_BUILDING_UPKEEP and MOD_AI_IMPROVEMENTS are both on. Note each
 * sale, roll once a turn per nation; export is false when all zero. */
#define AI_EURO_INCOME_SIZE (4 * 8)
void ai_euro_income_note(int nation, int64_t delta);
void ai_euro_income_roll(int nation);
int ai_euro_income_avg(int nation);
void ai_euro_income_reset(void);
bool ai_euro_income_export(uint8_t out[AI_EURO_INCOME_SIZE]);
void ai_euro_income_import(const uint8_t in[AI_EURO_INCOME_SIZE]);
#define AI_EURO_SPY_EXPORT_MAX (4 * COLONIZE_COLONIES_MAX * 8)
size_t ai_euro_spy_export(uint8_t out[AI_EURO_SPY_EXPORT_MAX]); /* bytes written, 0 = none */
void ai_euro_spy_import(const uint8_t* in, size_t len, const ColonizeColonyPool* colonies);

#endif
