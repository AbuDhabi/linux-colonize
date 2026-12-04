#include "core/units.h"

/*
 * Land/naval combat resolution, coastal fort fire, capture setup.
 *
 * Sections:
 *  - Land & naval combat resolution (FF-aware) (units_resolve_land_combat .. units_resolve_naval_combat_ff)
 *  - Coastal fort fire, ship-slowing & foreign-colony capture setup (units_coastal_fort_attack_strength .. units_capture_claim_ring)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/ai_contact.h"
#include "core/ai_diplo.h"
#include "core/col1_save.h"
#include "core/combat_analysis.h"
#include "core/combat_strength.h"
#include "core/europe.h"
#include "core/founding_fathers.h"
#include "core/popup_msg.h"
#include "core/reports.h"
#include "core/reports_names.h"
#include "core/sound.h"
#include "core/strutil.h"
#include "core/unit_chrome.h"
#include "core/village_trade_intel.h"
#include "core/woodcut.h"
#include "platform/diagnostics.h"
#include "core/units_internal.h"

/* ===================== Land & naval combat resolution (FF-aware) (units_resolve_land_combat .. units_resolve_naval_combat_ff) ===================== */


bool units_resolve_land_combat(
  ColonizeUnitPool* pool,
  int attacker_id,
  int defender_id,
  ColonizeDosRng* rng
) {
  /*
   * Use g_units_ff_col1 so AI/king/contact callers (ai_euro_try_attack,
   * units_resolve_land_combat) get Washington promote when
   * turn_refresh_moves_for_nation → units_set_ff_col1 has run.
   * Cite: PEDIA/wiki George Washington; docs/fandom_col1994.md; FF elect
   * comment in founding_fathers.c (FF_GEORGE_WASHINGTON).
   */
  ColonizeCol1Save* const col1 = units_world_col1(NULL);
  const ColonizeWorld w = world_make(pool, NULL, NULL, col1, col1 != NULL, rng, NULL);
  return units_resolve_land_combat_ff_w(&w, attacker_id, defender_id);
}

/*
 * DOS 1b0e's `local_ca` (viceroy_unpacked.c 100573-100577, immediately after
 * the FUN_281f_04d4 roll):
 *
 *   bVar8 = iVar23 <= local_92;
 *   if (3 < uVar16 && uVar15 < 4 && *(char *)(uVar15 * 0x34 + 0x543f) == 0 &&
 *       uVar19 == 0x13 && uVar20 == 0xb) { bVar8 = false; local_ca = 1; }
 *
 * A **plain Brave** (@UNIT type 0x13 — not Armed Braves 0x14 / Mtd. 0x15 /
 * Mtd. Warriors 0x16) attacking the Artillery (@UNIT type 0xb) of a
 * HUMAN-controlled European (nation < 4, DS:0x543f + nation*0x34 control byte
 * == 0) never wins, whatever the roll said. The same predicate is DOS's
 * one and only write of `local_ca`, which it later hands FUN_5fef_0f14 as
 * param_4 (the raid resolver's walls-check bypass) at raw 101142 — so the
 * auto-loss and the raid flag are the same latch, computed once.
 *
 * @UNIT type ids are the NAMES.TXT @UNIT line order (Colonists 0 … Artillery
 * 0xb … Braves 0x13), but an OpenCol POOL INDEX is not a DOS @UNIT id — synthetic
 * fixtures and modded rosters place types at arbitrary slots, and the raw
 * `type_index == 0x13/0x0b` test silently no-opped there (smell audit
 * 2026-09-09 #8). Match by type-name family, the rule combat_strength.c
 * already states for the veteran gate (`combat_type_is_soldier_or_dragoon`,
 * combat_strength.c:78-81): plain "Braves" only — NOT Armed Braves 0x14 /
 * Mtd. Braves 0x15 / Mtd. Warriors 0x16 — versus the artillery family.
 * On the stock roster the two spellings are identical.
 */
static int units_combat_type_is_plain_brave(const ColonizeUnitType* t) {
  return units_type_kind(t) == UNITS_KIND_BRAVE ? 1 : 0;
}

static int units_combat_brave_vs_human_arty(
  const ColonizeUnitPool* pool,
  const ColonizeCol1Save* col1,
  const ColonizeUnit* atk,
  const ColonizeUnit* def
) {
  if (!col1 || !atk || !def) {
    return 0;
  }
  if (atk->nation_id <= 3 || def->nation_id < 0 || def->nation_id > 3) {
    return 0;
  }
  if (col1->player[def->nation_id].control != 0) {
    return 0;
  }
  const ColonizeUnitType* at = units_type(pool, atk->type_index);
  const ColonizeUnitType* dt = units_type(pool, def->type_index);
  /* A Braves body that picked up muskets/horses in the port's kit model is
   * the DOS Armed/Mtd. type, not the plain 0x13 the latch demands. */
  if (atk->muskets > 0 || atk->horses > 0) {
    return 0;
  }
  return units_combat_type_is_plain_brave(at) && dt &&
         combat_type_is_artillery(dt);
}

/*
 * Shared pre-roll of units_resolve_land_combat_ff / units_resolve_naval_combat_ff
 * (UN-8): the DOS 1b0e difficulty-handicap group (raw 100534-100556; raw
 * 100563's defender bump feeds the 100571 total) -> the roll itself -> Combat
 * Analysis -> the attack bump. DOS rolls BEFORE the dialog (raw 100571 draws
 * FUN_281f_04d4(1, def + atk), then FUN_2a1f_0704 gets the final weights and
 * the roll as its last three arguments); the dialog's rows still read only
 * the flags, and only the cheat footer shows the weights and the roll
 * (port_bugs.md #1177c). Moving the draw ahead of the dialog leaves the RNG
 * stream alone (the presenter draws nothing); its popup pump runs first so
 * answered popups still precede the roll. Writes atk_strength / def_strength
 * / roll / atk_wins into eng.
 */
static void units_combat_present_and_roll(
  ColonizeUnitPool* pool,
  ColonizeCombatStrengthCtx* sctx,
  ColonizeCombatEngagement* eng,
  ColonizeCombatEngageResult* er,
  int attacker_id,
  int defender_id,
  int atk_nation,
  int def_nation,
  int def_x,
  int def_y,
  ColonizeDosRng* rng,
  const ColonizeCol1Save* col1
) {
  if (combat_analysis_should_show(col1, atk_nation, def_nation, g_units_combat_human_nation)) {
    units_combat_pump_popups();
  }
  combat_apply_1b0e_resolve_handicaps(sctx, attacker_id, defender_id, er);
  eng->atk_strength = er->atk_strength;
  eng->def_strength = er->def_strength;

  const int total = eng->atk_strength + eng->def_strength;
  if (total <= 0) {
    eng->atk_wins = true;
    eng->roll = 0;
  } else if (!rng) {
    eng->atk_wins = eng->atk_strength >= eng->def_strength;
    eng->roll = eng->atk_wins ? eng->atk_strength : eng->atk_strength + 1;
  } else {
    eng->roll = dos_rng_range(rng, 1, total);
    eng->atk_wins = eng->roll <= eng->atk_strength;
  }
  eng->cheat_footer = col1 && col1->head.game_options.cheats_enabled;
  eng->w_atk = eng->atk_strength;
  eng->w_def = eng->def_strength;
  eng->cheat_roll = eng->roll;
  units_combat_maybe_present_analysis(col1, eng, atk_nation, def_nation);
  /* port_bugs.md #233: the attack "bump" plays AFTER the analysis is dismissed —
   * analysis → bump → outcome popups, each blocking, per combat. */
  if (g_units_combat_watch) {
    g_units_combat_watch(g_units_combat_watch_user, pool, attacker_id, def_x, def_y, true);
  }
}

bool units_resolve_land_combat_ff_w(
  const ColonizeWorld* w,
  int attacker_id,
  int defender_id
) {
  ColonizeUnitPool* pool = w->units;
  ColonizeDosRng* rng = w->rng;
  const ColonizeCol1Save* col1 = w->col1;

  g_units_last_combat = 0;
  ColonizeUnit* atk = units_get(pool, attacker_id);
  ColonizeUnit* def = units_get(pool, defender_id);
  if (!atk || !def || !atk->active || !def->active) {
    return false;
  }
  if (units_is_sea(pool, attacker_id) || units_is_sea(pool, defender_id)) {
    return false;
  }
  const ColonizeUnitType* at = units_type(pool, atk->type_index);
  const ColonizeUnitType* dt = units_type(pool, def->type_index);
  if (!at || !dt) {
    return false;
  }
  const bool combat_audible = units_combat_is_visible(pool, attacker_id, defender_id);
  g_units_combat_param4 = combat_audible ? 1 : 0; /* reset on every exit below */
  bool suppress_generic = false;
  int fire_id = UNITS_SFX_ATTACK_FIRE;
  if (combat_audible) {
    units_combat_music_sting();
    /* FUN_5fef_1b0e 5fef:2271 and 232e-23a7: these are two separate calls.
     * The typed cue precedes the generic attack cue on a visible native attack
     * against a human European defender. DOS even forwards typed ids below the event range to the music
     * dispatcher. */
    if (atk->nation_id >= 4 && def->nation_id >= 0 && def->nation_id <= 3 &&
        (!col1 || col1->player[def->nation_id].control == 0)) {
      /* 5fef:229e tests the once-only bit before 0524 sets it. The Combat
       * Analysis animation path at 5fef:22e3 resets local_4 to zero. */
      suppress_generic = col1 && col1->head.event.indian_raid &&
        !col1->head.game_options.combat_analysis;
      /* port_bugs.md #765: the DOS operand is the @UNIT ROW, not a pool slot.
       * units_type_dos_code resolves the row from the catalog and returns -1
       * for a hand-built / synthetic type table, where the typed variant is
       * simply skipped. */
      int dos_row = units_type_dos_code(at);
      if (dos_row < 0 && pool->type_count >= 19 && atk->type_index >= 0 &&
          atk->type_index < pool->type_count) {
        dos_row = atk->type_index; /* NAMES-loaded pool: index == @UNIT row */
      }
      if (dos_row >= 0) {
        units_play_event_sound(0x3b + dos_row);
      }
      /* FUN_5fef_1b0e 5fef:229a-22b1 arms Indian Raid woodcut 13 once. */
      if (col1) {
        (void)woodcut_fire((ColonizeCol1Save*)col1, WOODCUT_INDIAN_RAID);
      }
    }
    const int atk_row = units_type_dos_code(at);
    const int def_row = units_type_dos_code(dt);
    if (atk_row == 11 || def_row == 11) {
      fire_id = 0x42;
    } else if (atk_row == 4 || atk_row == 5 || atk_row == 7 || atk_row == 8) {
      fire_id = 0x4c;
    } else if (at->attack > 1 || dt->attack > 1) {
      fire_id = 0x41;
    }
  }
  /* FUN_5fef_1b0e entry (raw ~100384, [bp-0xd4]): 06be = FUN_137f_03e4, the
   * owner of a settlement (colony or village) on the target, read before the
   * fight; the win-limb cue selector below tests it (asm 0x5D500). */
  const ColonizeWorldMap* cue_map = w->map ? w->map : g_units_fallout_map;
  const bool target_settled = cue_map && map_tile_has_city(cue_map, def->x, def->y) &&
    units_tile_owner_nibble(cue_map, def->x, def->y) >= 0;

  /*
   * FUN_5fef_1b0e / FUN_157e: attacker 004a(mode=1); defender 015e + peels.
   * Cite: viceroy_unpacked.c FUN_157e_004a / 015e / 5fef_1b0e; combat_strength.c.
   */
  ColonizeCombatStrengthCtx sctx = units_combat_strength_ctx(col1);
  sctx.units = pool;
  ColonizeCombatEngageResult er;
  combat_land_engage(&sctx, attacker_id, defender_id, &er);
  /* FUN_5fef_1b0e raw 100568-100569: `FUN_281f_0916(atk); FUN_281f_089e(atk)`
   * park the attacker off map at (-2,-2) (12f6 -> 0362) for the fight. 0948
   * puts a survivor back on its tile after the outcome (raw 100750 on a win,
   * 100764-100768 on a loss), so it becomes the latest arrival there, after
   * any unit it captured. DOSBox 1554: a Spanish Dragoon that attacked a
   * village ended on the `next` end of its chain; DOSBox 1594: a French
   * Dragoon that captured a colonist sits ahead of it. */
  const bool atk_parked = units_is_on_map(atk);

  ColonizeCombatEngagement eng;
  memset(&eng, 0, sizeof(eng));
  eng.attacker_id = attacker_id;
  eng.defender_id = defender_id;
  eng.is_naval = false;
  eng.atk_strength = er.atk_strength;
  eng.def_strength = er.def_strength;
  eng.atk_flags = er.atk_flags;
  eng.def_flags = er.def_flags;
  /*
   * DOS 1b0e undefended-colony arm (viceroy_unpacked.c:100418-100431, asm
   * 5fef:1d2f-1d5f): the token defender is built with `OR [0x8d03],2`, and
   * when the colony's owner holds Founding Father 12 (Paul Revere,
   * FUN_281f_07b4(owner, 0xc)) AND the colony record's Muskets word (+0xb8)
   * is > 0x31, DOS swaps the defender graphic to 0x4b, adds +1 to its base
   * combat level, and sets `OR [0x8d03],4` — bit 0x400 of the DEFENDER
   * analysis word 0x8d02, i.e. COMBAT_FLAG_MUSKETS, the panel's Muskets row.
   * The strength half of that override rides on the phantom's unit type,
   * which units_spawn_colony_temp_defender picks as "Soldiers" (2/2) instead
   * of "Colonists" (defense 1) for the Revere arm — DOS's scratch row 0x17 is
   * written with the same 2/2 and graphic 0x4b = sprite 74
   * (UNITS_ICON_SOLDIER). Only the analysis bit needs this latch.
   */
  if (g_units_revere_muskets_latch) {
    eng.def_flags.flags |= COMBAT_FLAG_MUSKETS;
  }
  g_units_revere_muskets_latch = 0;
  if (g_units_colony_autodefender) {
    eng.def_flags.flags |= COMBAT_FLAG_MILITIA; /* 0x8d03 |= 2, raw 100418-100431 */
  }

  /* The colony-tile tail inside the handicap group (raw 100557-100564) also
   * moves the DEFENDER — `local_a8 = local_a8 + (0x53a6 - 4) * -4` — and raw
   * 100571 rolls FUN_281f_04d4(1, local_a8 + local_92) off the bumped value,
   * so both sides come back. (local_a8 stays bumped for the promotion calls
   * at raw 100728 / 100758 too.) */
  units_combat_present_and_roll(
    pool, &sctx, &eng, &er, attacker_id, defender_id, atk->nation_id, def->nation_id, def->x,
    def->y, rng, col1
  );
  /*
   * DOS 1b0e raw 100573-100577, kept in DOS's own place: the roll is drawn
   * first (RNG stream unchanged), then a plain Brave attacking a
   * human-controlled European's Artillery has `bVar8` forced false and
   * `local_ca` latched. DOS leaves `iVar23` (eng.roll) alone here, so the
   * analysis log keeps the roll that was actually drawn.
   */
  const int brave_vs_human_arty = units_combat_brave_vs_human_arty(pool, col1, atk, def);
  if (brave_vs_human_arty) {
    eng.atk_wins = false;
  }
  /* FUN_5fef_1b0e asm 0x5D29E-0x5D317: the generic attack cue follows the
   * roll, the typed cue and the Combat Analysis dialog (port_bugs.md #1814). */
  if (combat_audible && !suppress_generic) {
    units_play_event_sound(fire_id);
  }
  combat_analysis_log_engagement(pool, &eng, true);

  const int ambush = (er.atk_flags.flags & COMBAT_FLAG_AMBUSH) != 0;

  /* DOS 1b0e tail: outcome redraw is presented via the fizzle (FUN_281f_03ea
   * duration 8) — snapshot the "before" frame while both pieces stand.
   * Live DOSBox 2026-11-22 (ca_colony_realdef2.SAV): when the defender stands
   * on a colony tile, its icon is printed over the settlement sprite in that
   * frame (and pixelated away on a loss), so reveal just this id for the
   * paired frames instead of applying the idle-garrison hiding rule. */
  units_combat_reveal_set(defender_id);
  units_dissolve_notify(0);

  if (eng.atk_wins) {
    /* FUN_5fef_1b0e asm 0x5D4E7-0x5D50F (port_bugs.md #1814): on the
     * attacker-win limb outside the temporary-defender limb, before the
     * defender's outcome: 0x43 for a ship or Artillery (row 0xb) attacker,
     * else 0x49 when a settlement stands on the target, else 0x40. The
     * temporary-defender limb's 0x4a / 0x4b / 0x48 are the caller's. */
    if (combat_audible && !units_defender_is_dos_scratch_row()) {
      units_play_event_sound(units_type_dos_code(at) == 11 ? 0x43 : target_settled ? 0x49 : 0x40);
    }
    const int def_x = def->x;
    const int def_y = def->y;
    const int def_nation = def->nation_id;
    const int atk_nation = atk->nation_id;
    /* port_bugs.md #660: a beaten Treasure Train CHANGES HANDS in DOS
     * (FUN_5fef_0352 raw 99392-99413) — see the capture arm in
     * units_apply_land_loss_outcome. The ransom CHOICE and the gold
     * credit that stood here were port inventions; 0352 credits no gold.
     */
    /* port_bugs.md #240: loss outcome (demote/damage/capture popups) FIRST, then
     * @EUROPEWIN — DOS 1b0e order. Snapshots keep labels past a despawn. */
    {
      const ColonizeUnit win_snap = *atk;
      const ColonizeUnit lose_snap = *def;
      /*
       * DOS raw 100636-100639 deletes the bVar28 phantom before the outcome
       * branch, and the `if (bVar28)` win limb runs the colony/village
       * consequences instead of FUN_5fef_0352 — so the scratch 0x17 row is
       * never captured, never demoted, and shows neither popup. The caller
       * (units_revere_defend_colony_tile / units_finish_village_temp_defender)
       * still evaporates it, exactly as FUN_291f_0a06 does.
       */
      if (!units_defender_is_dos_scratch_row()) {
        (void)units_apply_land_loss_outcome(pool, defender_id, attacker_id, col1, 1, rng);
      }
      units_combat_outcome_popups(
        pool, &win_snap, &lose_snap, 1, atk_nation, def_nation, 0, ambush, col1
      );
    }
    /*
     * DOS 5fef land tail (~0x2532): on a DEFENDER loss the 0ec0 stack sweep
     * runs only when the attacker's type attack byte is 0 or a ship (type
     * 0xd..0x12) is party to the fight — ships never reach this land-only
     * resolver, so a normal land attack touches ONLY the picked defender.
     * Stackmates / colony bystanders are not captured while the colony still
     * stands; they fall with the colony (entry seizure) instead. The
     * attacker-loss sweep below stays unconditional, as in DOS.
     *
     * port_bugs.md: the raw type byte is not the faithful test in THIS port. DOS
     * stores a colony-armed colonist as @UNIT type 1 "Soldiers" (attack 2);
     * the port keeps the colonist body and hangs muskets/horses on it, so its
     * type byte is 0. Reading `at->attack` alone therefore made every armed
     * colonist (including a Tory one that changed hands with a captured port)
     * sweep and capture the whole defending stack — wagon trains and all —
     * on a single won attack, while armed defenders were still standing.
     * Test the DOS combat role instead: attack 0 AND no carried kit — which
     * is exactly `units_is_combat_role` (:6092, the BODY predicate of the two
     * documented there). Spelled through the helper rather than open-coded,
     * so the type-byte-only reading cannot creep back (audit 2026-09-10 A6).
     */
    if (!units_is_combat_role(pool, atk)) {
      units_sweep_stack_after_loss(pool, def_x, def_y, def_nation, attacker_id, defender_id, col1);
    }
    atk = units_get(pool, attacker_id);
    if (atk_parked && atk && atk->active && units_is_on_map(atk)) {
      units_tile_stack_arrive(pool, attacker_id); /* 0948, raw 100750 */
    }
    if (atk) {
      (void)units_promote_on_win(pool, atk, col1, eng.atk_strength, eng.def_strength, rng);
    }
    /* DS:0x54f6 discharge, DOS 1b0e site 1 (raw 101039-101041). */
    units_indian_attack_tension_clear(
      col1,
      g_units_combat_colonies,
      atk_nation,
      atk ? atk->home_tribe_index : -1,
      def_nation,
      def_x,
      def_y,
      1
    );
    /*
     * `local_a6` = difficulty/2 − 5, DOS's "!bVar28 && bVar8" row: a native
     * that wins an ordinary field fight against a European. When the defender
     * was the auto-spawned stand-in for an undefended colony (DOS bVar28) the
     * row is a different one — difficulty − 10, or −50 if the town fell — and
     * belongs to the walk-in that follows, in
     * units_try_capture_foreign_colony's Indian arm.
     */
    if (atk_nation >= 4 && atk_nation <= 11 && def_nation >= 0 && def_nation <= 3 &&
        !g_units_colony_autodefender) {
      units_indian_attack_alarm_vent(
        col1, atk_nation, def_nation, units_indian_attack_alarm_vent_amount(col1, def_nation, 5, 1)
      );
      g_units_indian_combat_vent_done = true;
    }
    /*
     * Village destroy / pop drain is NOT "no Brave left on tile". DOS only
     * drains dwelling population when the empty-village temp Brave arm wins
     * (units_finish_village_temp_defender). Killing a map Brave on the tile
     * leaves the dwelling intact. Cite: FUN_5fef_1b0e bVar28 path.
     */
    g_units_last_combat = 1;
    units_dissolve_notify(1);
    units_combat_pump_popups();
    /* FUN_5fef_1b0e raw 100390-100395 + 100753: an Indian attacker that beats
     * a colony's defender (population > 1, or a real defender) sets local_6,
     * and FUN_281f_083a -> FUN_1427_0f30 destroys it instead of putting it
     * back on its tile. */
    if (atk_nation >= 4 && atk_nation <= 11 && g_units_combat_colonies) {
      const int vcid = colonies_id_at(g_units_combat_colonies, def_x, def_y);
      const ColonizeColony* vc = vcid >= 0 ? colonies_get(g_units_combat_colonies, vcid) : NULL;
      if (vc && (vc->population > 1 || !g_units_colony_autodefender)) {
        /* FUN_5fef_1b0e raw 100680-100692: the bVar28 colony loss uses
         * local_b0 before FUN_1427_0f30 removes the winning Brave. */
        if (g_units_colony_autodefender) {
          units_try_capture_foreign_colony_at(
            pool, (ColonizeColonyPool*)g_units_combat_colonies,
            attacker_id, def_x, def_y
          );
        }
        units_despawn(pool, attacker_id);
      }
    }
    g_units_combat_param4 = -1;
    return true;
  }
  /* The attacker-loss limb (asm 0x5D7A4-0x5D857) plays no cue (#1814). */
  {
    const int atk_nation = atk->nation_id;
    const int def_nation = def->nation_id;
    const ColonizeUnit win_snap = *def;
    const ColonizeUnit lose_snap = *atk;
    /* port_bugs.md #240: loss outcome popups first, then @EUROPELOSE (DOS order). */
    /*
     * DOS 1b0e raw 100753-100758: on an attacker loss (`!bVar8`) the winner's
     * FUN_5fef_172c promotion roll (thunk_FUN_2a1f_06d4) runs BEFORE the loss
     * outcome (caseD_14) and the raid handoff (raw 101142) — the reverse of the
     * attacker-win order above (America seed-100 save 28: promote `1 30`, then
     * the loss `0 1`, then the raid `0 12`). FUN_5fef_172c's first gate is
     * `unit type byte == 1 || == 4`; the bVar28 phantom carries the scratch
     * type 0x17, so it returns before the FUN_281f_04d4 roll and draws nothing.
     */
    {
      ColonizeUnit* winner = units_get(pool, defender_id);
      if (winner && !units_defender_is_dos_scratch_row()) {
        (void)units_promote_on_win(pool, winner, col1, eng.def_strength, eng.atk_strength, rng);
      }
    }
    g_units_loss_winner_attacked = 0;
    (void)units_apply_land_loss_outcome(pool, attacker_id, defender_id, col1, 1, rng);
    g_units_loss_winner_attacked = 1;
    units_combat_outcome_popups(
      pool, &win_snap, &lose_snap, 0, atk_nation, def_nation, 0, ambush, col1
    );
    {
      const ColonizeUnit* back = units_get_const(pool, attacker_id);
      if (atk_parked && back && back->active && units_is_on_map(back)) {
        units_tile_stack_arrive(pool, attacker_id); /* 0948, raw 100764-100768 */
      }
    }
    /*
     * port_bugs.md #473: NO sweep of the attacker's origin tile. DOS 1b0e does run
     * 0ec0 on the attacker after a loss (raw 100759-100760), but before the
     * roll it has already lifted the attacker off its tile: raw 100568
     * FUN_281f_0916(param_1) = FUN_1427_12f6, which for a land unit is
     * FUN_1427_0362(unit, -2, -2) — unlink from the tile stack (1427_023a)
     * and relink at the off-map park (1427_02ca). 0ec0 walks the stack the
     * loser is IN (02ee/02e4 over +0x315c/+0x315e), so the origin tile —
     * a colony's docked ships, wagons and colonists — is never touched;
     * the survivor is put back at the saved (uVar21, uVar22) by 0948 at raw
     * 100764-100768. The old port sweep here sent a Galleon berthed in
     * Isabella to Seville for repairs after an Artillery sortie lost to a
     * Scout. (12f6 parks a hull the same way, through FUN_1427_10be at raw
     * 8650, with its riders relinked behind it; the naval attacker-loss
     * path below sweeps the attacker and its passengers only.)
     */
    /* DS:0x54f6 discharge, DOS 1b0e site 1 (raw 101039-101041). A native
     * attacker that LOSES at a colony is DOS's raid handoff and is skipped
     * here — the tension clear rides FUN_5fef_0f14 on that limb. */
    units_indian_attack_tension_clear(
      col1,
      g_units_combat_colonies,
      atk_nation,
      lose_snap.home_tribe_index,
      def_nation,
      win_snap.x,
      win_snap.y,
      0
    );
    /*
     * DOS's colony-raid handoff (raw 101142). The `else` limb of the
     * alarm/tension block: a native attacker (nation >= 4) beaten by a
     * European (nation < 4) whose tile carries a colony is NOT simply dead —
     * 1b0e skips its whole alarm/tension block and calls
     * `thunk_FUN_2a1f_06c8(indian_nation, colony, home_tribe, local_ca,
     * attacker_type)` = FUN_5fef_0f14, the full raid resolver, which brings
     * its own loot roll and its own DS:0x54f6 clear. `local_a6` stays 0 on
     * this limb, so there is no alarm vent here either.
     *
     * `local_ca` (0f14's param_4, bypasses the walls check) is the
     * Brave-versus-human-Artillery latch set at the roll above (raw
     * 100573-100577) — the same predicate that forced this loss, computed
     * once as DOS does.
     */
    if (atk_nation >= 4 && atk_nation <= 11 && def_nation >= 0 && def_nation <= 3 &&
        g_units_combat_colonies) {
      const int raid_cid = colonies_id_at(g_units_combat_colonies, win_snap.x, win_snap.y);
      if (raid_cid >= 0) {
        const int forced = brave_vs_human_arty;
        if (g_units_raid_repelled) {
          ColonizeWorld raid_w = world_make(
            pool,
            (ColonizeColonyPool*)g_units_combat_colonies,
            units_occupancy_map ? units_occupancy_map : g_units_fallout_map,
            (ColonizeCol1Save*)col1,
            col1 != NULL,
            rng,
            g_units_combat_europe
          );
          /* 0f14's human-victim chrome + @RAIDWREAK need the queue (#1093). */
          raid_w.ai_popups = g_units_combat_popups;
          raid_w.messages = g_units_combat_game_txt;
          (void)g_units_raid_repelled(
            &raid_w,
            atk_nation,
            def_nation,
            raid_cid,
            lose_snap.home_tribe_index,
            forced,
            g_units_combat_human_nation
          );
        }
      }
    }
  }
  g_units_last_combat = -1;
  g_units_combat_param4 = -1;
  units_dissolve_notify(1);
  units_combat_pump_popups();
  return false;
}


/* FUN_1cf8_000a (raw 18654-18738) over n unsigned words: from the cursor find
 * the next descent, pull it out and reinsert it before the first key >= it.
 * Shared by the plunder pick below and the Europe `U` pick (FUN_479b_0f60,
 * europe_dos_0f60_pick): `order` carries the permutation. */
void units_dos_sort_1cf8(uint16_t* k, int* order, int n) {
  int i = 0;
  for (;;) {
    while (i < n - 1 && k[i + 1] >= k[i]) {
      ++i;
    }
    if (i >= n - 1) {
      return;
    }
    const uint16_t v = k[i + 1];
    const int id = order[i + 1];
    for (int m = i + 1; m < n - 1; ++m) {
      k[m] = k[m + 1];
      order[m] = order[m + 1];
    }
    int j = 0;
    while (j < n - 1 && k[j] < v) {
      ++j;
    }
    for (int m = n - 1; m > j; --m) {
      k[m] = k[m - 1];
      order[m] = order[m - 1];
    }
    k[j] = v;
    order[j] = id;
  }
}

/* @PICKACARGO answer, filled by units_plunder_pick_apply_popup from inside
 * the combat popup pump; -2 = not answered. */
static int s_plunder_pick = -2;

bool units_plunder_pick_apply_popup(const AiPopupState* popups) {
  if (!popups || popups->result_tag != AI_POPUP_TAG_PLUNDER_PICK) {
    return false;
  }
  /* FUN_291f_016a = FUN_6f74_2580 returns -1 on Esc (docs/dos_bugs_ui.md DB-55). */
  s_plunder_pick = popups->result_cancelled ? -1 : popups->result_choice_id;
  return true;
}

/*
 * DOS-LITERAL FUN_5fef_016c raw 99234-99269 (asm 5fef:01de-02d7), the human
 * winner's arm. FUN_291f_0182 opens GAME.TXT @PICKACARGO (`LEA AX,[0x1b08]`,
 * dropped by Ghidra); its first row is FUN_281f_0022(DS:0x2dfa) = LABELS
 * @MISC[32] with value 99, then one "<amount> <cargo>" row per loser hold
 * (281f_0182 number, 0178 " ", 016e DS:0x97c0 name) with value hold + 1.
 * FUN_291f_016a's answer: 99 returns -1 (no hold, the plunder ends); < 1,
 * Esc included, returns hold 0 with DS:0xa154 still set; a hold row returns
 * that hold and clears DS:0xa154 (*notice). Headless (no pump) the menu
 * cannot be answered and hold 0 is taken, as on Esc.
 */
static int units_plunder_ask_human(const ColonizeUnit* lose, const int* live, int n, int* notice) {
  if (!g_units_combat_popups || !g_units_popup_pump) {
    return 0;
  }
  char labels_buf[AI_POPUP_CHOICE_MAX][AI_POPUP_CHOICE_LEN];
  const char* labels[AI_POPUP_CHOICE_MAX];
  int ids[AI_POPUP_CHOICE_MAX];
  const char* nothing = reports_labels_field("MISC", 32);
  snprintf(labels_buf[0], sizeof(labels_buf[0]), "%s", nothing ? nothing : "");
  ids[0] = 99;
  int rows = 1;
  for (int k = 0; k < n && rows < AI_POPUP_CHOICE_MAX; ++k) {
    snprintf(
      labels_buf[rows], sizeof(labels_buf[rows]), "%d %s", units_unit_hold_amount(lose, live[k]),
      reports_cargo_display_name(lose->hold_goods_type[live[k]])
    );
    ids[rows++] = k + 1;
  }
  for (int r = 0; r < rows; ++r) {
    labels[r] = labels_buf[r];
  }
  char body[AI_POPUP_BODY_LEN];
  popup_msg_fill(g_units_combat_game_txt, "PICKACARGO", NULL, "", body, sizeof(body));
  if (!ai_popup_enqueue_choice_ctx(
        g_units_combat_popups, AI_POPUP_TAG_PLUNDER_PICK, lose->nation_id, -1, 0, NULL, body,
        labels, ids, rows
      )) {
    return 0;
  }
  s_plunder_pick = -2;
  units_combat_pump_popups();
  if (s_plunder_pick == -2) {
    /* The pump could not run (nested): never leave the question behind. */
    (void)ai_popup_drop_tag(g_units_combat_popups, AI_POPUP_TAG_PLUNDER_PICK);
    return 0;
  }
  if (s_plunder_pick == 99) {
    return -1;
  }
  if (s_plunder_pick < 1) {
    return 0;
  }
  *notice = 0;
  return s_plunder_pick - 1;
}

/*
 * DOS-LITERAL FUN_5fef_0352 raw 99496-99515: while the winner has room
 * (FUN_4720_0006) it takes the hold FUN_5fef_016c picks, out of the loser
 * through 317c (0aec) and into the winner through 30b8 (0d58); with param_3
 * (show_popups) and DS:0xa154 set, each pass raises @CARGOCAPTURE (0x1b69).
 * 016c takes hold 0 when every hold fits; otherwise a human winner picks from
 * @PICKACARGO (units_plunder_ask_human) and a computer winner takes its most
 * valuable one, price byte DS:0x84bc[winner nation][cargo] * amount sorted
 * by FUN_1cf8_000a, last element (america2 save 39: a French Privateer took
 * a Dutch Merchantman's sugar before its horses).
 */
int units_plunder_ship_holds(
  ColonizeUnitPool* pool, int winner_id, int loser_id, const ColonizeCol1Save* col1,
  int show_popups
) {
  if (!pool || winner_id < 0 || loser_id < 0 || winner_id == loser_id) {
    return 0;
  }
  ColonizeUnit* win = units_get(pool, winner_id);
  ColonizeUnit* lose = units_get(pool, loser_id);
  if (!win || !lose || !win->active || !lose->active) {
    return 0;
  }
  if (!units_is_sea(pool, winner_id) || !units_is_sea(pool, loser_id)) {
    return 0;
  }
  const int wn = win->nation_id;
  int moved = 0;
  for (;;) {
    int live[COLONIZE_UNIT_CARGO_MAX];
    int n = 0;
    for (int i = 0; i < COLONIZE_UNIT_CARGO_MAX; ++i) {
      const int amt = units_unit_hold_amount(lose, i);
      const int ctype = lose->hold_goods_type[i];
      if (amt > 0 && ctype >= 0 && ctype < COLONIZE_CARGO_COUNT) {
        live[n++] = i;
      }
    }
    const int room = units_ship_free_passenger_slots(pool, winner_id);
    if (room <= 0 || n == 0) {
      break;
    }
    int pick = 0;
    int notice = 1; /* DS:0xa154 */
    /* 016c raw 99240: the winner's control byte, so a hot-seat defender
     * away from the controls picks too. */
    if (room < n && col1_nation_is_human(col1, wn, g_units_combat_human_nation)) {
      pick = units_plunder_ask_human(lose, live, n, &notice);
      win = units_get(pool, winner_id);
      lose = units_get(pool, loser_id);
      if (pick < 0 || !win || !lose) {
        break;
      }
    } else if (room < n) {
      uint16_t key[COLONIZE_UNIT_CARGO_MAX];
      int order[COLONIZE_UNIT_CARGO_MAX];
      for (int k = 0; k < n; ++k) {
        const int ctype = lose->hold_goods_type[live[k]];
        int price = 0;
        if (col1 && wn >= 0 && wn < (int)COLONIZE_COL1_NATION_COUNT) {
          price = (int)col1->nation[wn].trade.euro_price[ctype] - 1;
          price = price < 0 ? 0 : price;
        }
        key[k] = (uint16_t)(price * units_unit_hold_amount(lose, live[k]));
        order[k] = k;
      }
      units_dos_sort_1cf8(key, order, n);
      pick = order[n - 1];
    }
    const int ctype = lose->hold_goods_type[live[pick]];
    const int amt = units_remove_goods_slot(lose, live[pick]);
    moved += units_load_goods(pool, winner_id, ctype, amt);
    if (show_popups && notice) {
      /* raw 99505-99512: loser adjective, 0x8dc4 amount, cargo name, winner
       * adjective + type name. */
      const ColonizeUnitType* wt = units_type(pool, win->type_index);
      PopupMsgTokens tok;
      memset(&tok, 0, sizeof(tok));
      tok.string0 = units_combat_nation_label(col1, lose->nation_id);
      tok.number0 = amt;
      tok.has_number0 = true;
      tok.string1 = reports_cargo_display_name(ctype);
      tok.string2 = units_combat_nation_label(col1, wn);
      tok.string3 = wt ? wt->name : "";
      units_combat_enqueue_tok(
        AI_POPUP_TAG_COMBAT_CAPTURE, "CARGOCAPTURE", wn, lose->nation_id, amt, &tok, ""
      );
    }
  }
  return moved;
}

bool units_resolve_naval_combat_ff_w(
  const ColonizeWorld* w,
  int attacker_id,
  int defender_id
) {
  ColonizeUnitPool* pool = w->units;
  ColonizeDosRng* rng = w->rng;
  const ColonizeCol1Save* col1 = w->col1;

  g_units_last_combat = 0;
  ColonizeUnit* atk = units_get(pool, attacker_id);
  ColonizeUnit* def = units_get(pool, defender_id);
  if (!atk || !def || !atk->active || !def->active) {
    return false;
  }
  if (!units_is_sea(pool, attacker_id) || !units_is_sea(pool, defender_id)) {
    return false;
  }
  const ColonizeUnitType* at = units_type(pool, atk->type_index);
  const ColonizeUnitType* dt = units_type(pool, def->type_index);
  if (!at || !dt) {
    return false;
  }
  const bool combat_audible = units_combat_is_visible(pool, attacker_id, defender_id);
  g_units_combat_param4 = combat_audible ? 1 : 0; /* reset on every exit below */
  if (combat_audible) {
    units_combat_music_sting();
  }

  /* FUN_157e_004a + 1b0e difficulty peels for both sides. */
  ColonizeCombatStrengthCtx sctx = units_combat_strength_ctx(col1);
  sctx.units = pool;
  ColonizeCombatEngageResult er;
  combat_naval_engage(&sctx, attacker_id, defender_id, &er);

  ColonizeCombatEngagement eng;
  memset(&eng, 0, sizeof(eng));
  eng.attacker_id = attacker_id;
  eng.defender_id = defender_id;
  eng.is_naval = true;
  eng.atk_strength = er.atk_strength;
  eng.def_strength = er.def_strength;
  eng.atk_flags = er.atk_flags;
  eng.def_flags = er.def_flags;

  /* Same 1b0e handicap group as land — DOS's single resolver covers naval,
   * defender bump included (raw 100563 feeds the 100571 roll total). */
  units_combat_present_and_roll(
    pool, &sctx, &eng, &er, attacker_id, defender_id, atk->nation_id, def->nation_id, def->x,
    def->y, rng, col1
  );
  /* FUN_5fef_1b0e 5fef:2332-234c (asm 0x5D2A4-0x5D317): every ship attack
   * selects 0x42, after the roll and the Combat Analysis dialog (#1814). */
  if (combat_audible) {
    units_play_event_sound(0x42);
  }
  combat_analysis_log_engagement(pool, &eng, true);

  /*
   * Evasion (DOS 1b0e 5fef:~2532, after the main roll and preempting its
   * outcome): a defender whose type attack is BELOW the attacker's may slip
   * away — power per FUN_5bfb_312e (movement+3, Privateer ×2, Galleon +3,
   * −4 per occupied hold, min 1); it escapes on roll(1, atk+def) <= def.
   * No outcome is applied; @EVASIVE popup. The attacker's MP surcharge is
   * charged by the caller like any failed attack.
   */
  if (dt->attack < at->attack) {
    const int ap = units_naval_evade_power(pool, attacker_id);
    const int dp = units_naval_evade_power(pool, defender_id);
    int evades;
    if (rng) {
      evades = dos_rng_range(rng, 1, ap + dp) <= dp;
    } else {
      evades = 0; /* no-RNG (deterministic test) path: always fight */
    }
    if (evades) {
      /* 1b0e shows 0x1c0b whenever param_4 is set (port_bugs.md #1791). */
      if (combat_audible) {
        PopupMsgTokens tok;
        memset(&tok, 0, sizeof(tok));
        tok.string0 = units_combat_nation_label(col1, def->nation_id);
        tok.string1 = dt->name[0] ? dt->name : "";
        tok.string2 = units_combat_nation_label(col1, atk->nation_id);
        tok.string3 = at->name[0] ? at->name : "";
        /* GAME.TXT @EVASIVE only; a catalog miss is "" (port_bugs.md #1099). */
        units_combat_enqueue_tok(
          AI_POPUP_TAG_COMBAT_SHIP, "EVASIVE", def->nation_id, atk->nation_id, 0, &tok, ""
        );
      }
      g_units_combat_param4 = -1;
      units_combat_pump_popups();
      return false;
    }
  }

  /* DOS 1b0e tail fizzle (FUN_281f_03ea, duration 8) — sunk/seized ships
   * pixelate away like land losers do. Snapshot before the outcome. */
  units_dissolve_notify(0);

  if (eng.atk_wins) {
    /* FUN_5fef_1b0e asm 0x5D4ED-0x5D4FB: the attacker-win limb selects 0x43
     * for a ship attacker, before the defender's outcome (#1814). */
    if (combat_audible) {
      units_play_event_sound(0x43);
    }
    const int def_x = def->x;
    const int def_y = def->y;
    const int def_nation = def->nation_id;
    const int atk_nation = atk->nation_id;
    const ColonizeUnit lose_snap = *def;
    /* DOS 0ec0: every unit on the loser tile, in chain order, takes its own loss. */
    (void)units_sweep_naval_stack_after_loss(
      pool, def_x, def_y, def_nation, attacker_id, defender_id, col1, rng
    );
    /* port_bugs.md #1793: 0352's @SHIPDAMAGE / @SHIPSUNK first, then the
     * 1b0e tail @EUROPEWIN (raw 100810). Snapshot keeps the label past a sink. */
    units_combat_outcome_popups(
      pool, NULL, &lose_snap, 1, atk_nation, def_nation, 1, 0, col1
    );
    /* No captured/seized cue for a ship-vs-ship win (port_bugs.md #1383): DOS
     * pushes @SEIZURESEA (0x1297) only from the Crown seizure FUN_43f7_0512;
     * FUN_5fef_1b0e and FUN_5fef_0352 never do. */
    g_units_last_combat = 1;
    g_units_combat_param4 = -1;
    units_dissolve_notify(1);
    units_combat_pump_popups();
    return true;
  }
  /* The attacker-loss limb plays no cue (asm 0x5D7A4-0x5D857, #1814). */
  const int atk_nation = atk->nation_id;
  const int def_nation = def->nation_id;
  const ColonizeUnit win_snap = *def;
  /*
   * DOS 1b0e raw 100759: 0ec0(attacker, defender) walks the chain the
   * attacker is IN. Before the roll (raw 100568) FUN_281f_0916 = 1427_12f6
   * ran 1427_10be on the hull, which relinks the hull itself at (-2,-2)
   * (raw 8650 `FUN_1427_0362(param_1, -2, -2)`) and boards its riders
   * after it. So the sweep covers the attacker and its passengers only;
   * stackmate hulls on the origin tile are never touched (independence
   * 12 -> 13: the crown '9' Man-O-War beside the sinking 'B' stays
   * intact). Passengers go with units_ship_lose_holds inside 0352.
   */
  g_units_naval_attacker_lost = true;
  (void)units_apply_naval_loss_outcome(
    pool, attacker_id, defender_id, 0, 0, 1, col1, rng
  );
  g_units_naval_attacker_lost = false;
  /* port_bugs.md #1793: @EUROPELOSE after the 0352 popups (raw 100810). */
  units_combat_outcome_popups(
    pool, &win_snap, NULL, 0, atk_nation, def_nation, 1, 0, col1
  );
  g_units_last_combat = -1;
  g_units_combat_param4 = -1;
  units_dissolve_notify(1);
  units_combat_pump_popups();
  return false;
}

/* ===================== Coastal fort fire, ship-slowing & foreign-colony capture setup (units_coastal_fort_attack_strength .. units_capture_claim_ring) ===================== */


/* Live @BUILDING name (NAMES.TXT) of the firing tier: Fortress if its bit is
 * owned, else Fort; "" if unset. */
static const char* units_fort_fire_name(const ColonizeColonyPool* colonies, const ColonizeColony* col) {
  const int row = (colonies_fort_bits(colonies, col) & COLONY_FORT_BIT_FORTRESS)
    ? colonies_building_row(colonies, COLONY_BUILDING_FORTRESS)
    : colonies_building_row(colonies, COLONY_BUILDING_FORT);
  return row >= 0 ? colonies->building_types[row].name : "";
}

int units_coastal_fort_attack_strength(
  const ColonizeColonyPool* colonies,
  const ColonizeColony* colony,
  const ColonizeUnitPool* units
) {
  if (!colonies || !colony || !colony->active || !units) {
    return 0;
  }
  /*
   * DOS-LITERAL FUN_364b_03f6 raw 57040-57058 (port_bugs.md #764): the tier is a
   * SUM of two independent stockade-level probes, not an either/or —
   *   local_c  = (FUN_281f_09fc(1) != 0);            // Fort level
   *   if (FUN_281f_09fc(2) != 0) local_c++;          // Fortress level
   * 09fc is FUN_15eb_038e, a literal bit test (port_bugs.md #1342): a grown
   * Fortress colony keeps its Fort bit (completion never clears the tier
   * below), so local_c is 2 there and 1 for a plain Fort; a lone Fortress bit
   * left by a raid burn counts 1, as in DOS.
   */
  const unsigned bits = colonies_fort_bits(colonies, colony);
  const int tier = ((bits & COLONY_FORT_BIT_FORT) ? 1 : 0) + ((bits & COLONY_FORT_BIT_FORTRESS) ? 1 : 0);
  if (tier <= 0) {
    return 0;
  }
  int arty = 0;
  /* DOS-LITERAL raw 57053-57057: the chain walk counts EVERY unit on the tile
   * with type byte 0x0b; there is no nation test and no damaged-bit test. The
   * port-side `u->nation_id != colony->nation_id` filter was removed
   * 2026-09-23 (port_bugs.md #764). The chain holds Artillery aboard a
   * docked ship too (port_bugs.md #1642). */
  for (int i = 0; i < units_slot_end(units); ++i) {
    const ColonizeUnit* u = &units->units[i];
    if (!units_in_tile_chain(units, u, colony->x, colony->y)) {
      continue;
    }
    const ColonizeUnitType* t = units_type(units, u->type_index);
    if (!t) {
      continue;
    }
    if (units_type_is_artillery(t)) {
      arty++;
    }
  }
  /* DOS-LITERAL raw 57058: `local_12 * local_c * 4`, local_12 starting at 1
   * → 4 * tier * (1 + arty). */
  return 4 * tier * (1 + arty);
}

/*
 * port_bugs.md #465. FUN_364b_03f6 raw 57082-57083 (DOS-LITERAL except the
 * unmet-nation case, dos_bugs.md DB-43):
 *
 *     rel = FUN_281f_0a38(colony_nation, ship_nation);
 *     if ((rel & 0x40) == 0 || ship_type == 0x10) { fire; }
 *
 * "the PEACE bit is clear, OR the target is a Privateer". The F8 Foreign
 * Affairs report reads the very same byte and bit (reports.c
 * REPORTS_FOREIGN_PEACE_BIT), so what the player sees as Peace/War there is
 * exactly what the battery obeys. The earlier port spelling gated on the
 * OpenCol WAR bit (0x02) instead: a treaty writer that set PEACE without
 * clearing WAR left a pair reading "peace" in F8 while the fort still fired
 * (user-observed: Spanish Caravel shot at while F8 showed Spain at peace).
 * An unmet nation (byte 0, not listed in F8) is not fired on: DOS does, and
 * since first contact needs land adjacency, a passing ship never "meets".
 */
static int units_fort_fire_is_hostile(
  const ColonizeCol1Save* col1,
  int owner_nation,
  const ColonizeUnit* ship,
  const ColonizeUnitType* st
) {
  if (!ship || ship->nation_id == owner_nation) {
    return 0;
  }
  if (units_type_is_privateer(st)) {
    return 1;
  }
  if (!col1 || owner_nation < 0 || owner_nation > 3) {
    return 0;
  }
  if (ship->nation_id >= 0 && ship->nation_id <= 3) {
    /* dos_bugs.md DB-43: DOS also fires on an unmet nation (byte 0); the
     * port needs the MET bit. */
    const uint8_t rel = ai_diplo_read(col1, owner_nation, ship->nation_id);
    return (rel & AI_DIPLO_MET) != 0 && (rel & AI_DIPLO_PEACE) == 0;
  }
  if (ship->nation_id >= 4 && ship->nation_id <= 11) {
    return ai_diplo_indian_at_war(col1, owner_nation, ship->nation_id - 4);
  }
  return 0;
}

/*
 * FUN_5fef_0352 for one hull beaten by 03f6's temporary fort attacker (row
 * 0x17, whose guns byte 0x537d = 0x523b + 0x17*0xe is set to the battery
 * strength at raw 57096). port_bugs.md #249: the hull takes the same outcome
 * as any naval loser: holds lost, damage-vs-sink with the fort strength as
 * guns, the raw 99527-99570 gate, the sink census (raw 99570-99579), then the
 * repair tail or the sinking with its popups. Returns true if sunk.
 * `show` is 1b0e's param_4 (03f6 passes local_8, raw 57109), which 0ec0
 * hands to 0352 as param_3: it gates the repair notice (raw 99645) and the
 * @SHIPSUNK block (raw 99657).
 */
static bool units_fort_hull_loss(
  ColonizeUnitPool* pool,
  ColonizeUnit* def,
  int attack_str,
  int fort_nation,
  ColonizeDosRng* rng,
  const ColonizeCol1Save* col1,
  const char* fort_name,
  bool show
) {
  const ColonizeUnitType* dt = units_type(pool, def->type_index);
  units_ship_lose_holds(pool, def->id);
  const int lhull = dt && dt->hull > 0 ? dt->hull : 0;
  /* Same DOS 0352 roll as the naval path — fort strength stands in for the
   * winner's @UNIT guns column. See units_ship_damage_vs_sink. */
  int damaged = units_ship_damage_vs_sink(rng, attack_str, lhull);
  /* port_bugs.md #867: `wt` NULL = the winner is not a unit type (only the
   * Frigate-vs-Frigate clause reads it). */
  damaged = units_naval_damage_gate(pool, col1, def, NULL, fort_nation, damaged);
  if (!damaged) {
    units_naval_sink_census(pool, col1, def);
  }
  const ColonizeColony* home = NULL;
  if (damaged) {
    home = units_nearest_own_drydock_colony(
      g_units_combat_colonies, def->nation_id, def->x, def->y
    );
    if (!home && col1 && col1->head.game_options.woi &&
        def->nation_id == (int)col1->head.human_player) {
      damaged = 0; /* WoI human with no drydock port: she goes down */
    }
  }
  if (damaged) {
    /* One repair path for both call sites: the fort has no unit of its own,
     * so DOS's "winner is not a ship" doubling of the @UNIT combat column
     * (0352 raw 99626-99628) is applied to the battery strength here. */
    units_ship_enter_repair(pool, def, attack_str << 1, home, col1, show, fort_nation);
    return false;
  }
  if (show) {
    PopupMsgTokens tok;
    memset(&tok, 0, sizeof(tok));
    tok.string0 = units_combat_nation_label(col1, def->nation_id);
    tok.string1 = dt ? dt->name : "";
    /*
     * %STRING2 %STRING3 = the winner nation + unit name (0352 raw 99654-99658:
     * *(winner type * 0xe + 0x5230)). The fort's winner is the 03f6 phantom,
     * row 0x17, whose +0 name word DS:0x5372 = local_18 = the Fort/Fortress
     * building name (raw 57097), so %STRING3 is the structure name.
     */
    tok.string2 = units_combat_nation_label(col1, fort_nation);
    tok.string3 = fort_name ? fort_name : "";
    units_combat_enqueue_tok(
      AI_POPUP_TAG_COMBAT_SHIP, "SHIPSUNK", def->nation_id, -1, 0, &tok, ""
    );
    units_play_event_sound(0x57);
    /* raw 99662-99672 (inside the param_3 gate): 04b6(1) for a human loser,
     * 04b6(4) for a human winner (port_bugs.md #1816). */
    if (col1) {
      if (def->nation_id >= 0 && def->nation_id <= 3 &&
          col1->player[def->nation_id].control == 0) {
        units_set_bgm_pool(1);
      }
      if (fort_nation >= 0 && fort_nation <= 3 && col1->player[fort_nation].control == 0) {
        units_set_bgm_pool(4);
      }
    }
  }
  /* FUN_5fef_0352 raw 99653-99690: Royal-flagged hull lost → tax cut (port_bugs.md #659). */
  (void)units_royal_loss_tax_cut((ColonizeCol1Save*)col1, pool, def);
  units_despawn(pool, def->id);
  return true;
}

/*
 * Fort battery vs the ships on one tile: attack strength vs the picked ship's
 * defense (Drake scales Privateer defense); a win sweeps the whole tile.
 */
bool units_fort_vs_ship(
  ColonizeUnitPool* pool,
  int attack_str,
  int fort_nation,
  int fort_x,
  int fort_y,
  int defender_id,
  ColonizeDosRng* rng,
  const ColonizeCol1Save* col1,
  const char* atk_label,
  const char* fort_name,
  bool show
) {
  ColonizeUnit* def = units_get(pool, defender_id);
  if (!def || !def->active || !units_is_sea(pool, defender_id) || attack_str <= 0) {
    return false;
  }
  const ColonizeUnitType* dt = units_type(pool, def->type_index);
  if (!dt) {
    return false;
  }
  /*
   * DOS-LITERAL FUN_5fef_1b0e on 03f6's temporary attacker (raw 100455-100466):
   * FUN_157e_004a scales both sides x8, the attack takes
   * ((DS:0x8d04 + 4) * atk >> 2) * 3 >> 1 (0x8d04 = 0: a ship's mode-0 call
   * stashes no terrain), and a human side loses (difficulty - 4). DOSBox
   * independence 5->6: Fortress + 1 Artillery (16) vs the crown Man-O-War
   * (24) rolls rand(1, 194 + 192).
   */
  ColonizeCombatStrengthCtx sctx = units_combat_strength_ctx(col1);
  sctx.units = pool;
  int atk = ((4 * (attack_str * 8)) >> 2) * 3 >> 1;
  int defense = combat_unit_base_x8(&sctx, defender_id, 0, NULL);
  if (col1) {
    const int adj = (int)col1->head.difficulty - 4;
    if (fort_nation >= 0 && fort_nation <= 3 && col1->player[fort_nation].control == 0) {
      atk -= adj;
    }
    if (def->nation_id >= 0 && def->nation_id <= 3 && col1->player[def->nation_id].control == 0) {
      defense -= adj;
    }
    /*
     * DOS-LITERAL FUN_5fef_1b0e difficulty handicaps, raw 100535-100556. 03f6 only fires at
     * water tiles, so iVar18 (FUN_281f_07be colony on the target, raw 100386) is -1: the
     * `diff < 2` gate always opens, and the colony-only -25%/-50% clause and the raw 100557
     * colony tail never fire. The temp attacker's nation is the colony owner (raw 57094),
     * always < 4, so the halving needs no turn test. Same rules as
     * combat_apply_1b0e_resolve_handicaps, which needs a real attacker unit.
     */
    const int diff = (int)col1->head.difficulty;
    if (diff < 2 && def->nation_id >= 0 && def->nation_id <= 3 &&
        col1->player[def->nation_id].control == 0) {
      atk >>= 1; /* raw 100549-100551 */
    }
    if (diff == 0 && fort_nation >= 0 && fort_nation <= 3 &&
        col1->player[fort_nation].control == 0) {
      atk <<= 1; /* raw 100554-100555 */
    }
  }
  if (atk < 0) {
    atk = 0;
  }
  if (defense < 0) {
    defense = 0;
  }
  /* port_bugs.md #261: DOS engages through the real resolver (temp attacker →
   * FUN_5fef_1b0e), so a fort firing on a human-visible ship shows the
   * Combat Analysis dialog before the roll, same as any naval fight. 1b0e
   * draws it (FUN_2a1f_0704) only inside `if (param_4 != 0)` (raw 100578),
   * and 03f6 passes local_8 there: `show`, not ownership alone. */
  if (show && combat_analysis_should_show(col1, fort_nation, def->nation_id, g_units_combat_human_nation)) {
    units_combat_pump_popups(); /* answered popups precede the roll, as before */
  }
  const int fort_total = atk + defense;
  int fort_roll = 0;
  bool atk_wins = false;
  if (!rng || fort_total <= 0) {
    atk_wins = atk >= defense;
  } else {
    /* DOS rolls before the dialog (FUN_5fef_1b0e raw 100571): the roll is the
     * Combat Analysis cheat footer's last argument (port_bugs.md #1177c). */
    fort_roll = dos_rng_range(rng, 1, fort_total);
    atk_wins = fort_roll <= atk; /* 1b0e bVar8 = roll <= local_92 */
  }
  if (show) {
    ColonizeCombatEngagement eng;
    memset(&eng, 0, sizeof(eng));
    eng.attacker_id = -1;
    eng.defender_id = defender_id;
    eng.is_naval = true;
    eng.atk_strength = atk;
    eng.def_strength = defense;
    eng.cheat_footer = col1 && col1->head.game_options.cheats_enabled;
    eng.w_atk = atk;
    eng.w_def = defense;
    eng.cheat_roll = fort_roll;
    eng.atk_flags.base_combat = attack_str;
    eng.def_flags.base_combat = dt->defense > 0 ? dt->defense : 0;
    /* NAMES.TXT @BUILDING tier 1 ("Fort"): only caller always passes its own
     * fort_label, this is the defensive default for a NULL/empty one. */
    snprintf(
      eng.atk_label, sizeof(eng.atk_label), "%s",
      atk_label && atk_label[0] ? atk_label : reports_fort_tier_name(1)
    );
    units_combat_maybe_present_analysis(col1, &eng, fort_nation, def->nation_id);
  }
  /* 1b0e bumps the attacker toward the defender after the analysis (as
   * units_combat_present_and_roll does). 03f6's attacker is the FUN_478c_002c
   * phantom whose graphic byte is *DS:0x52cc = @UNIT row 11 (Artillery) icon
   * (FUN_478c_0002 stamps it into row 0x17 +2), made at the colony tile and
   * removed by FUN_291f_0a06 after the fight. The port has no row 0x17 and
   * never puts the phantom in the pool (a spawn could hit @TOOMANYUNITS and
   * the destroy touches the census / settlement bits), so the UI draws the
   * Artillery row's lunge from the colony tile directly. 03f6 passes its
   * local_8 as 1b0e's show flag (raw 57109), the same test that gates
   * @FORTFIRE, so the caller hands it in as `show`. */
  if (g_units_combat_watch && show) {
    const int ati = units_kind_type_index(pool, UNITS_KIND_ARTILLERY);
    if (g_units_phantom_lunge && ati >= 0) {
      g_units_phantom_lunge(
        g_units_phantom_lunge_user, pool, ati, fort_nation, fort_x, fort_y, def->x, def->y
      );
    } else {
      g_units_combat_watch(g_units_combat_watch_user, pool, -1, def->x, def->y, false);
    }
  }
  if (atk_wins) {
    /* port_bugs.md #464: 364b_03f6 resolves through the real combat resolver
     * (FUN_291f_0a14 = FUN_5fef_1b0e, raw 57095), so the fort's kill gets
     * 1b0e's own outcome redraw — the FUN_281f_03ea fizzle, once per 1b0e
     * call. Snapshot the "before" frame while the ships are still on their
     * tile. 1b0e gates that fizzle on param_4 (raw 100716; decomp
     * `if (param_4 != 0) { ... FUN_281f_03ea(8); }`), i.e. on `show`. */
    if (show) {
      units_dissolve_notify(0);
    }
    /*
     * The defender is a hull, so 1b0e's win calls caseD_14 = FUN_5fef_0ec0
     * (raw 100720-100722), which walks the defender's tile chain from its head
     * (FUN_281f_02ee -> FUN_1427_0002) and runs 0352 on every unit there (raw
     * 99718-99729). Each hull rolls its own damage-vs-sink in chain order, and
     * a sink's census decrement feeds the next hull's gate.
     * 0ec0 has no nation test; the port skips other nations as a guard only,
     * since units of two nations should never share a sea tile.
     */
    const int nat = def->nation_id;
    const ColonizeUnit lose_snap = *def;
    bool primary_sunk = false;
    for (int id = units_tile_head_id_at(pool, def->x, def->y); id >= 0;) {
      const int next = units_tile_chain_next_id(pool, id);
      ColonizeUnit* u = units_get(pool, id);
      if (u && u->nation_id == nat) {
        const bool sunk = units_is_sea(pool, id)
          ? units_fort_hull_loss(pool, u, attack_str, fort_nation, rng, col1, fort_name, show)
          /* 0352 on water: local_2a set (raw 99356-99363) bars capture and
           * demote (raw 99381-99384, 99434-99435), so a land loser is
           * destroyed. */
          : units_despawn(pool, id);
        if (id == defender_id) {
          primary_sunk = sunk;
        }
      }
      id = next;
    }
    /* port_bugs.md #1793: 03f6's phantom is the colony owner (< 4) with
     * bVar28 false, so the 1b0e tail (raw 100810) runs @EUROPEWIN. */
    units_combat_outcome_popups(pool, NULL, &lose_snap, 1, fort_nation, nat, 1, 0, col1);
    if (show) {
      units_dissolve_notify(1);
    }
    return primary_sunk;
  }
  /* port_bugs.md #249: fort loses the exchange → NOTHING happens (DOS undoes the
   * temp attacker and the ship sails on; the old ship-slow was invented),
   * except the 1b0e tail's @EUROPELOSE + 04ac(4) for a human ship (#1793). */
  units_combat_outcome_popups(pool, def, NULL, 0, fort_nation, def->nation_id, 1, 0, col1);
  return false;
}

/*
 * FUN_5bfb_3180 ship-slow (decomp 98519-98624), the naval half of the
 * post-step 8-neighbour scan that 465b's commit tail runs for every mover,
 * human or AI, per STEP. Two independent branches, each gated on: mover is
 * a ship (type 0x0d..0x12), mover still has MP (`spent < 090c max`), and the
 * pair is not at PEACE (`0a38 & 0x40 == 0`) OR the mover is a Privateer
 * (0x10) — so a Privateer is slowed by everyone and, via the neighbour's
 * own scan, slows everyone.
 *
 *   A. Foreign ship on an adjacent WATER tile (0768 != 0; a ship docked in
 *      a colony is on land and falls to B): for each unit in that tile's
 *      stack that is a ship, drain = by the NEIGHBOUR's type — Privateer 4,
 *      Frigate 6, Man-O-War 8; other hulls 0 (skipped). Roll
 *      `04d4(1, 312e(mover) + 312e(neighbour) + 2)`: roll < mover power →
 *      no slow (+ @SHIPRUN "slips past" if either side is human), roll ==
 *      power → half drain, else full. Slow → `spent += drain`, @SHIPSLOW
 *      (0x1a51) when the mover is human. Loop stops once the mover is out
 *      of MP.
 *   B. Foreign colony adjacent (07be >= 0): no roll. Fortress (09fc(2)) →
 *      `spent += 50` (dead stop), else Fort (09fc(1)) → `spent += 2`,
 *      Stockade/none → nothing. @SHIPSLOW (0x1a5a) with the building name
 *      when the mover is human. Independent of fort fire (that is the
 *      end-of-turn 5fef_1b0e temp-attacker path; port_bugs.md #249).
 *
 * 312e power = max MP thirds + 3, ×2 for a Privateer (0x10), +3 for a
 * Galleon (0x0f), −4 per hold in use, floor 1. Type ids: 13 Caravel .. 18
 * Man-O-War (docs/units.md). Port keeps Euro ships' countdown in
 * moves, so `spent += n` is `moves -= n` floored at 0.
 */
/* port_bugs.md #868/#869: 312e has exactly ONE port spelling —
 * units_naval_evade_power (units_combat.c). The copy that used to live here
 * subtracted 4 per PASSENGER (`cargo_count`) where DOS raw 98448 reads
 * +0x3150, the goods-hold count. */
static int units_ship_slow_power(const ColonizeUnitPool* pool, const ColonizeUnit* u) {
  return units_naval_evade_power(pool, u->id);
}

static int units_ship_slow_drain_for(ColonizeUnitKind k) {
  switch (k) {
    case UNITS_KIND_PRIVATEER: return 4;
    case UNITS_KIND_FRIGATE: return 6;
    case UNITS_KIND_MAN_O_WAR: return 8;
    default: return 0;
  }
}

static void units_ship_slow_popup(
  const ColonizeUnitPool* pool,
  const ColonizeUnit* mover,
  const char* tag,
  int other_nation,
  const char* other_thing,
  const char* other_thing2
) {
  if (!g_units_combat_popups || !g_units_combat_game_txt) {
    return;
  }
  const ColonizeCol1Save* col1 = g_units_fallout_col1;
  PopupMsgTokens tok;
  memset(&tok, 0, sizeof(tok));
  char body[AI_POPUP_BODY_LEN];
  body[0] = '\0';
  const char* mover_name = units_display_name(pool, mover);
  const char* other_adj = units_combat_nation_label(col1, other_nation);
  if (strcmp(tag, "SHIPRUN") == 0) {
    /* {%STRING2 %STRING0} slips past {%STRING1 %STRING3}! */
    tok.string0 = mover_name;
    tok.string1 = other_adj;
    tok.string2 = units_combat_nation_label(col1, mover->nation_id);
    tok.string3 = other_thing;
  } else {
    /* {%STRING0}'s progress slowed by presence of {%STRING1 %STRING2}. */
    tok.string0 = mover_name;
    tok.string1 = other_adj;
    tok.string2 = other_thing;
  }
  (void)other_thing2;
  popup_msg_fill(g_units_combat_game_txt, tag, &tok, "", body, sizeof(body));
  if (body[0]) {
    ai_popup_enqueue_ok(g_units_combat_popups, AI_POPUP_TAG_INFO, NULL, body);
  }
}

static int units_ship_slow_gate(const ColonizeCol1Save* col1, int mover_nation, int other_nation,
                                ColonizeUnitKind mover_kind) {
  if (mover_kind == UNITS_KIND_PRIVATEER) {
    return 1;
  }
  if (!col1) {
    return 1; /* no relation table: nobody is at PEACE (bit 0x40 clear) */
  }
  return (ai_diplo_read(col1, mover_nation, other_nation) & AI_DIPLO_PEACE) == 0;
}

void units_ship_slow_scan_w(
  const ColonizeWorld* w,
  int unit_id
) {
  ColonizeUnitPool* pool = w->units;
  const ColonizeWorldMap* map = w->map;
  const ColonizeColonyPool* colonies = w->colonies;
  ColonizeDosRng* rng = w->rng;

  ColonizeUnit* u = units_get(pool, unit_id);
  if (!u || !u->active || !map || !units_is_on_map(u) || !units_is_sea(pool, unit_id) ||
      u->nation_id < 0 || u->nation_id > 3) {
    return;
  }
  /* local_36: branch A needs the mover itself on water; B does not. */
  const int mover_on_water = map_tile_is_water(map, u->x, u->y);
  const ColonizeCol1Save* col1 = g_units_fallout_col1;
  const ColonizeUnitKind mover_kind = units_type_kind(units_type(pool, u->type_index));
  const int mover_human = units_combat_human_involved(col1, u->nation_id, -1);
  for (int d = 0; d < 8; ++d) {
    const int nx = u->x + MAP_DIR8_DX[d];
    const int ny = u->y + MAP_DIR8_DY[d];
    if (nx < 0 || ny < 0 || nx >= map->width || ny >= map->height) {
      continue;
    }
    /* DOS-LITERAL FUN_5bfb_3180 raw 98510-98521 (port_bugs.md #1817): local_44 =
     * 07e0 chain head, local_46 = its nation, else the settlement owner
     * local_42 = 06be; both branches need local_46 >= 0 and != the mover's
     * nation, and test the treaty against local_46 (98526, 98597). */
    const int top = units_tile_head_id_at(pool, nx, ny);
    const ColonizeUnit* topu = top >= 0 ? units_get_const(pool, top) : NULL;
    if (topu && !topu->active) {
      topu = NULL;
    }
    const int cid = colonies ? colonies_id_at(colonies, nx, ny) : -1;
    const ColonizeColony* col = cid >= 0 ? colonies_get(colonies, cid) : NULL;
    if (col && !col->active) {
      col = NULL;
    }
    const ColonizeCol1Tribe* ntribe = col1 ? col1_save_tribe_at(col1, nx, ny) : NULL;
    const int settle_owner = col ? col->nation_id : ntribe ? (int)ntribe->nation_id : -1;
    const int other_nation = topu ? topu->nation_id : settle_owner;
    if (other_nation < 0 || other_nation == u->nation_id ||
        !units_ship_slow_gate(col1, u->nation_id, other_nation, mover_kind)) {
      continue;
    }
    /* Branch A: foreign ship stack on an adjacent water tile. */
    if (mover_on_water && topu && map_tile_is_water(map, nx, ny)) {
      /*
       * DOS-LITERAL FUN_5bfb_3180 raw 98530-98588: the inner walk is the
       * TILE CHAIN (`local_44 = FUN_281f_02e4(...)`) filtered only on type
       * 0x0d..0x12. `local_46` (the top unit's nation) is read for the gate
       * and the popup, never as a per-link filter — port_bugs.md #878(i). The
       * port used to skip stackmates of a different nation than the tile's
       * top unit.
       */
      /* Chain order from the 07e0 head (newest arrival), as DOS walks it
       * (DOSBox independence 6->7: the Dutch Frigate rolls before the
       * Privateer that reached the tile first). */
      for (int fid = units_tile_head_id_at(pool, nx, ny); fid >= 0 && u->moves > 0;
           fid = units_tile_chain_next_id(pool, fid)) {
        const ColonizeUnit* f = units_get_const(pool, fid);
        if (!f || !f->active || !units_is_sea(pool, f->id)) {
          continue;
        }
        const char* fname = units_display_name(pool, f);
        int drain = units_ship_slow_drain_for(units_type_kind(units_type(pool, f->type_index)));
        if (drain == 0) {
          continue;
        }
        const int self_power = units_ship_slow_power(pool, u);
        const int foe_power = units_ship_slow_power(pool, f) + 2;
        const int roll = rng ? dos_rng_range(rng, 1, self_power + foe_power) : self_power + foe_power;
        if (roll < self_power) {
          drain = 0;
        } else if (roll == self_power) {
          drain >>= 1;
        }
        if (drain == 0) {
          if (mover_human || units_combat_human_involved(col1, other_nation, -1)) {
            units_ship_slow_popup(pool, u, "SHIPRUN", other_nation, fname, NULL);
          }
          continue;
        }
        /* viceroy_overlays.asm:151448 (FUN_5bfb_3180): `ADD [unit+0x3149],
         * drain` on the spent byte, so the overspend is kept (branch B). */
        units_mp_charge(pool, u, drain);
        if (diag_info_enabled()) {
          diag_info("SHIPSLOW unit %d by %s (%d) drain %d -> %d", unit_id, fname, f->id, drain, u->moves);
        }
        if (mover_human) {
          units_ship_slow_popup(pool, u, "SHIPSLOW", other_nation, fname, NULL);
        }
      }
    }
    /* Branch B: adjacent colony with a Fort / Fortress (98593-98600). */
    if (col && u->moves > 0) {
      const unsigned fbits = colonies_fort_bits(colonies, col);
      const int drain = (fbits & COLONY_FORT_BIT_FORTRESS) ? 50 : (fbits & COLONY_FORT_BIT_FORT) ? 2 : 0;
      const char* bname = drain > 0 ? units_fort_fire_name(colonies, col) : NULL;
      if (drain > 0) {
        /* DOS-LITERAL viceroy_overlays.asm:151576 / 151586: `ADD [unit+0x3149], 0x32`
         * (Fortress) / `, 0x2` (Fort) on the spent byte, no clamp — DOSBox
         * independence 5->6: the crown Man-O-War (max 15) reaches New
         * Amsterdam at spent 6 and saves 56. */
        units_mp_charge(pool, u, drain);
        if (diag_info_enabled()) {
          diag_info("SHIPSLOW unit %d by %s %s drain %d -> %d", unit_id, col->name, bname, drain, u->moves);
        }
        if (mover_human) {
          units_ship_slow_popup(pool, u, "SHIPSLOW", other_nation, bname, NULL); /* local_4 */
        }
      }
    }
  }
}

/*
 * FUN_5bfb_3180 sentry-wake half (decomp 98628-98646) — the third independent
 * branch of the post-step 8-neighbour scan that 465b's commit tail runs for
 * EVERY mover, human or AI, once per STEP (the naval half is
 * units_ship_slow_scan_w above).
 *
 * Rule: for each of the 8 neighbours of the mover's destination whose unit
 * stack belongs to another nation (`local_46 != uVar7`, raw 98521 — there is
 * NO war/treaty gate and no sight radius; plain adjacency of a foreign unit),
 * every SENTRY unit in that stack has its order byte cleared
 * (`*(undefined1 *)(local_44 * 0x1c + 0x314c) = 0`, raw 98640). Only order 1
 * is touched; Fortify/Fortified stay put (their own wake is FUN_5bfb_12d0,
 * ai_diplo_wake_border_garrisons).
 *
 * Two DOS gates, both literal:
 *   - domain (raw 98628-98630): the mover must stand on a Euro colony tile
 *     (`local_34` = FUN_281f_0696(dest) >= 0), OR the neighbour tile must
 *     carry a settlement (`local_42` = FUN_281f_06be(n) >= 0, rebound to a
 *     boolean at raw 98591), OR the neighbour's water-ness must equal the
 *     destination's (`FUN_281f_0768(n) == local_36`). So a ship sailing past
 *     open coast does not wake the sentries ashore and a land march does not
 *     wake anchored ships, unless a settlement is involved.
 *   - aboard (raw 98635-98638): a NON-ship type (outside 0x0d..0x12) standing
 *     on a water tile is a passenger in a hold and is left asleep.
 *
 * The same pass carries 3180's facing write (raw 98648-98651, inline below)
 * for native movers only. A European mover's facing write is owned by
 * ai_euro_3180_euro_side, which interleaves it with the real encounter
 * returns that close aiStack_20 (a closed 153e gate returns 0, raw 97426).
 *
 * DOS writes the order byte only; the port routes through units_wake so its
 * hold-passenger MP rule stays the single owner of that.
 * port_bugs.md #539 (REF landfall left the garrison's Sentry units asleep).
 */

void units_sentry_wake_scan(
  ColonizeUnitPool* pool,
  const ColonizeWorldMap* map,
  const ColonizeColonyPool* colonies,
  int unit_id
) {
  ColonizeUnit* u = units_get(pool, unit_id);
  if (!pool || !map || !u || !u->active || !units_is_on_map(u) || u->nation_id < 0) {
    return;
  }
  const ColonizeCol1Save* col1 = g_units_fallout_col1;
  const int mover_nation = u->nation_id;
  const int dest_x = u->x;
  const int dest_y = u->y;
  /* local_36 / local_34 (raw 98502-98504). */
  const bool dest_water = map_tile_is_water(map, dest_x, dest_y);
  const bool mover_in_colony = colonies && colonies_id_at(colonies, dest_x, dest_y) >= 0;
  int contact_latched[12] = {0}; /* aiStack_20 */
  for (int d = 0; d < 8; ++d) {
    const int nx = dest_x + MAP_DIR8_DX[d];
    const int ny = dest_y + MAP_DIR8_DY[d];
    if (nx < 0 || ny < 0 || nx >= map->width || ny >= map->height) {
      continue;
    }
    /* local_44 = FUN_281f_07e0(n) stack head; local_46 = its nation nibble,
     * else the settlement owner FUN_281f_06be(n) (raw 98510-98520). */
    const int top = units_tile_head_id_at(pool, nx, ny); /* 07e0 -> 1427_0002: chain tail */
    ColonizeUnit* topu = top >= 0 ? units_get(pool, top) : NULL;
    if (topu && !topu->active) {
      topu = NULL;
    }
    const int cid = colonies ? colonies_id_at(colonies, nx, ny) : -1;
    const ColonizeColony* ncol = cid >= 0 ? colonies_get(colonies, cid) : NULL;
    const ColonizeCol1Tribe* ntribe = col1 ? col1_save_tribe_at(col1, nx, ny) : NULL;
    const bool nb_settlement = ncol != NULL || ntribe != NULL;
    const int owner = topu ? topu->nation_id
                    : ncol ? ncol->nation_id
                    : ntribe ? (int)ntribe->nation_id
                    : -1;
    if (owner < 0 || owner > 11 || owner == mover_nation) {
      continue;
    }
    /*
     * DOS-LITERAL FUN_5bfb_3180 raw 98648-98651: with mover and neighbour
     * both on land, the neighbour's stack head turns to face away from the
     * mover (+0x314f = the scan direction), once per nation until that
     * nation's encounter latches aiStack_20. A native mover latches every
     * nation on its first tile: Indian x Indian is the herd-share arm (1),
     * and 022e with an Indian param_3 returns 1 on first contact; an
     * already-met visit's real result lives in ai_native_step_first_contact,
     * which turns the remaining heads itself.
     */
    if (mover_nation >= 4 && !dest_water && !map_tile_is_water(map, nx, ny) &&
        !contact_latched[owner]) {
      if (topu) {
        topu->last_dir = (int8_t)d;
      }
      if (owner >= 4 && g_units_fallout_col1) {
        /* DOS-LITERAL FUN_5bfb_3180 raw 98684-98689: two native nations
         * meeting share horses — both herds become the larger (DS:0x5ade =
         * indian[].horse_herds). America resync 82 / 96. */
        ColonizeCol1Indian* a = &g_units_fallout_col1->indian[mover_nation - 4];
        ColonizeCol1Indian* b = &g_units_fallout_col1->indian[owner - 4];
        int8_t herds = (int8_t)a->horse_herds;
        if (herds < (int8_t)b->horse_herds) {
          herds = (int8_t)b->horse_herds;
        }
        a->horse_herds = (uint8_t)herds;
        b->horse_herds = (uint8_t)herds;
      }
      contact_latched[owner] = 1;
    }
    if (!topu) {
      continue;
    }
    if (!mover_in_colony && !nb_settlement && map_tile_is_water(map, nx, ny) != dest_water) {
      continue;
    }
    /* FUN_281f_02e4 chain walk: riders of a ship on (nx,ny) are in it, and
     * DOS reads the rider's own tile (= the ship's) through 0768, so a rider
     * on a ship docked in a colony wakes (port_bugs.md #1642). */
    for (int si = 0; si < units_slot_end(pool); ++si) {
      ColonizeUnit* f = &pool->units[si];
      if (!units_in_tile_chain(pool, f, nx, ny) || f->orders != UNITS_ORDER_SENTRY) {
        continue;
      }
      if (!units_is_sea(pool, f->id) && map_tile_is_water(map, nx, ny)) {
        continue; /* land unit on water: riding in a hold (raw 98635-98638) */
      }
      /* This automatic wake writes only +0x314c in DOS (raw 98640); so does
       * units_wake, keeping the AI landfall goal (#530, #1380). */
      units_wake(pool, f->id);
    }
  }
}

static int units_coastal_fort_fire_impl(
  const ColonizeWorld* w,
  int only_colony_id,
  int human_nation
) {
  ColonizeUnitPool* units = w->units;
  const ColonizeColonyPool* colonies = w->colonies;
  const ColonizeWorldMap* map = w->map;
  const ColonizeCol1Save* col1 = w->col1;
  ColonizeDosRng* rng = w->rng;

  if (!units || !colonies || !map) {
    return 0;
  }
  int sunk = 0;
  for (int ci = 0; ci < COLONIZE_COLONIES_MAX; ++ci) {
    const ColonizeColony* col = &colonies->colonies[ci];
    if (!col->active || (only_colony_id >= 0 && col->id != only_colony_id)) {
      continue;
    }
    const int atk = units_coastal_fort_attack_strength(colonies, col, units);
    if (atk <= 0) {
      continue;
    }
    /* port_bugs.md #261: analysis header for the unit-less attacker. */
    char fort_label[80];
    const char* bname = units_fort_fire_name(colonies, col);
    {
      snprintf(
        fort_label, sizeof(fort_label), "%s %s",
        col->name[0] ? col->name : "", bname
      );
    }
    for (int d = 0; d < 8; ++d) {
      const int nx = col->x + MAP_DIR8_DX[d];
      const int ny = col->y + MAP_DIR8_DY[d];
      if (!map_tile_is_water(map, nx, ny)) {
        continue;
      }
      /*
       * port_bugs.md #465: ONE shot per neighbour tile, at the first SHIP in that
       * tile's stack — FUN_364b_03f6 (raw 57073-57077) walks the tile chain,
       * newest arrival first (FUN_281f_07e0 head, then FUN_281f_02e4 next, not
       * pool order), only until the type byte lands in 0x0d..0x12, then
       * tests that one unit's nation nibble and fires. A tile whose stack
       * head is a ship of the colony's own nation is skipped entirely; the
       * port used to snapshot every hostile hull on the tile and fire at all
       * of them, so a fleet took one salvo per hull per turn.
       */
      int targets[1];
      int target_count = 0;
      for (int id = units_tile_head_id_at(units, nx, ny); id >= 0;
           id = units_tile_chain_next_id(units, id)) {
        if (!units_is_sea(units, id)) {
          continue;
        }
        const ColonizeUnit* u = units_get_const(units, id);
        const ColonizeUnitType* st = units_type(units, u->type_index);
        if (units_fort_fire_is_hostile(col1, col->nation_id, u, st)) {
          targets[target_count++] = id;
        }
        break; /* first ship in the stack, hostile or not */
      }
      for (int t = 0; t < target_count; ++t) {
        const ColonizeUnit* before = units_get(units, targets[t]);
        const int ship_nation = before ? before->nation_id : -1;
        /* FUN_364b_03f6 local_8 (raw 57085-57092): the human watches the
         * colony tile (FUN_281f_0970 = FUN_1427_0bfe, map_nation_watches_tile)
         * or the ship carries the human's visibility bit (0x10 << DS:0x5396 on
         * +0x3147). It alone gates the scroll and @FORTFIRE (raw 57100-57108);
         * owning the fort or the ship does not. */
        const bool human_chrome =
          human_nation >= 0 && human_nation <= 3 &&
          (map_nation_watches_tile(map, col->x, col->y, human_nation) ||
           (before && (before->col1_vis_mask & (1u << human_nation)) != 0));
        if (human_chrome) {
          /* FUN_364b_03f6 raw 57101: FUN_281f_0352(colony, colony) = edge-test
           * camera scroll onto the firing colony, before the dialog. */
          if (g_units_camera_edge) {
            g_units_camera_edge(g_units_camera_edge_user, col->x, col->y);
          }
          /* GAME.TXT @FORTFIRE: "{%STRING0} at {%STRING1} opens fire on
           * {%STRING2 %STRING3}!" — announced whenever the fort/fortress
           * fires on a hostile ship, hit or miss (FUN_364b_03f6 tail). */
          const ColonizeUnitType* ship_type = before ? units_type(units, before->type_index) : NULL;
          PopupMsgTokens tok;
          memset(&tok, 0, sizeof(tok));
          tok.string0 = units_fort_fire_name(colonies, col);
          tok.string1 = col->name[0] ? col->name : "";
          /* Port divergence (user 2026-12-04, port_bugs.md #1979): DOS names the
           * ship's nation here even for a Privateer; the port shrouds it like
           * the map does, unless the human owns it or Complete Map is on. */
          const bool shroud = units_type_is_privateer(ship_type) && ship_nation != human_nation &&
                              !(col1 && col1->head.show_entire_map);
          tok.string2 = shroud ? "" : units_combat_nation_label(col1, ship_nation);
          tok.string3 = ship_type && ship_type->name[0] ? ship_type->name : "";
          units_combat_enqueue_tok(
            AI_POPUP_TAG_COMBAT_SHIP, "FORTFIRE", col->nation_id, ship_nation, 0, &tok, ""
          );
          /*
           * port_bugs.md #535: DOS announces and THEN resolves, one fort at a
           * time - raw 57107 fires the blocking @FORTFIRE dialog
           * (FUN_281f_0652, tag 0xd7f) and only once it is answered calls
           * FUN_291f_0a14 (= FUN_5fef_1b0e, raw 57109), which draws the Combat
           * Analysis and rolls. The port's announcement goes to the
           * deferred ai_popup queue while the analysis is a nested modal,
           * so with several forts firing the two channels batched apart.
           * Pump here, as every other combat site does, so the
           * announcement is answered before this fort's analysis opens.
           */
          units_combat_pump_popups();
        }
        /* The shot itself is 1b0e's: it fights FUN_5fef_0000's best defender
         * on the tile (raw 100353-100354), not the first hull 03f6 tested
         * and named in @FORTFIRE above. */
        int def_id = units_best_defender_vs_nation_at_sea(units, col1, nx, ny, col->nation_id);
        if (def_id < 0) {
          def_id = targets[t];
        }
        if (units_fort_vs_ship(units, atk, col->nation_id, col->x, col->y, def_id, rng, col1, fort_label, bname,
                               human_chrome)) {
          sunk++;
        }
        /* Drain this fort's own outcome chrome (@SHIPSUNK / repair notice)
         * before the next fort fires - the pump this pulse was missing
         * (port_bugs.md #535); units_fort_vs_ship has none of its own. */
        units_combat_pump_popups();
        /* port_bugs.md #249: fort loss/miss → nothing happens, no chrome. */
      }
    }
  }
  return sunk;
}

int units_coastal_fort_fire_pulse_w(const ColonizeWorld* w, int human_nation) {
  return units_coastal_fort_fire_impl(w, -1, human_nation);
}

int units_coastal_fort_fire_colony_w(const ColonizeWorld* w, int colony_id, int human_nation) {
  return colony_id < 0 ? 0 : units_coastal_fort_fire_impl(w, colony_id, human_nation);
}


/*
 * TWO combat-role predicates, two different questions (smell audit
 * 2026-09-09 #12 — they were being picked by name similarity):
 *
 *   combat_strength.c `combat_unit_is_combat_role(pool, id)` — "does this
 *     unit's @UNIT TYPE row carry the combat flag?", i.e. the literal
 *     DS:0x5236 column read (`type[*0xe + 0x5236] != 0`, spelled
 *     `type->attack > 0` here). That is the byte FUN_5fef_0000 skips on.
 *     Use it whenever DOS reads the type table AND the port's body model
 *     cannot disagree with it.
 *     (FUN_5fef_0352's WINNER-may-capture gate, viceroy_unpacked.c 99378-80,
 *     reads the same DOS byte but is spelled with the BODY predicate below —
 *     smell audit 2026-09-10 #5: DOS's armed colonist is type 1 Soldiers, so
 *     the type read is the wrong half of the split for that unit.)
 *
 *   units.c `units_is_combat_role(pool, u)` (this one) — "can this BODY
 *     fight?", the same question asked of a port unit. DOS stores a
 *     colony-armed colonist as @UNIT type 1 "Soldiers" (attack 2); this port
 *     keeps the Colonists body and hangs muskets/horses on it, so its type
 *     byte is 0 and the type-table read alone answers NO for a unit DOS
 *     would have called a soldier. Carried kit therefore counts. Use it for
 *     "is this unit a combatant" gameplay gates (move bounce, defender
 *     ranking); the two agree on every stock typed military unit.
 *
 * Non-combat movers bounce off foreign stacks instead of fighting.
 */
bool units_is_combat_role(const ColonizeUnitPool* pool, const ColonizeUnit* u) {
  if (!pool || !u) {
    return false;
  }
  if (u->muskets > 0 || u->horses > 0) {
    return true;
  }
  const ColonizeUnitType* t = units_type(pool, u->type_index);
  return t && t->attack > 0;
}

static bool units_at_war_for_move_target(
  const ColonizeCol1Save* col1, int nation_a, int nation_b, const ColonizeUnit* target
) {
  if (nation_a < 0 || nation_b < 0 || nation_a == nation_b) {
    return false;
  }
  /*
   * port_bugs.md: an INDIAN mover walking into a Euro must not open combat on a
   * wander — that made Indians attack units with zero alarm. A native
   * attack now needs real hostility: the Indian×Euro war flag, or alarm at
   * the "already hostile" cut (0x4b). No Treasure exception: DOS has no
   * `type == 0x0a` term in the move/attack chain; the treasure pull is the
   * FUN_4d56_021a scorer's +0x10 tile weight (ai.c:3520). A Euro attacking a
   * native stays
   * always fightable (the @WHACKINDIANS confirm gates the human side).
   */
  if (nation_a >= 4 && nation_a <= 11 && nation_b >= 0 && nation_b <= 3) {
    if (!col1) {
      return true;
    }
    (void)target;
    if (ai_diplo_indian_at_war(col1, nation_b, nation_a - 4)) {
      return true;
    }
    const ColonizeCol1Indian* ind = &col1->indian[nation_a - 4];
    return (int)ind->alarm_by_player[nation_b] >= 0x4b;
  }
  /* Euro mover vs native, or native vs native: always fightable. */
  if (nation_a >= 4 || nation_b >= 4) {
    return true;
  }
  if (!col1) {
    return true; /* tests / no diplo: allow combat */
  }
  /*
   * Smell #106: DOS FUN_465b_0000 has NO war-state test on the Euro×Euro
   * attack path — the only relation gate anywhere is the human-only
   * @HAVETREATY prompt on the signed-treaty bit 0x40 (viceroy 75545-75551),
   * and war is declared as a side effect of the attack (75567-75593). The
   * port's at-war requirement made AI nations essentially unable to open a
   * Euro war (@SNEAK near-dead). AI movers now fight unless a signed treaty
   * stands. The human mover fights once its own row carries no 0x40: the
   * confirm chain (ai_contact_try_euro_attack_confirm, @HAVETREATY + the
   * 465b band) runs before the probe and is what clears it, so no treaty
   * partner is ever hit unasked. No WAR bit is needed (port_bugs.md #1256:
   * DOS writes none for a no-treaty attack), and none is read: raw
   * 75545-75557 test only the attacker's PEACE bit, so a pair carrying
   * PEACE|WAR still asks @HAVETREATY / waits out the cooldown.
   */
  if (col1_nation_is_human(col1, nation_a, g_units_combat_human_nation)) { /* raw 75545 control byte */
    return (ai_diplo_read(col1, nation_a, nation_b) & AI_DIPLO_PEACE) == 0;
  }
  /* FUN_465b_0000 raw 75553-75557: under a treaty the attack aborts only
   * while the attacker's encounter cooldown (nation +0x40+peer, the
   * FUN_5bfb_153e LAB_30de refresh) still runs. The band itself is
   * ai_diplo_465b_band in the mover's entry head. */
  return (ai_diplo_read(col1, nation_a, nation_b) & AI_DIPLO_PEACE) == 0 ||
         col1->nation[nation_a].treaty_timer[nation_b] == 0;
}

bool units_at_war_for_move(const ColonizeCol1Save* col1, int nation_a, int nation_b) {
  return units_at_war_for_move_target(col1, nation_a, nation_b, NULL);
}

/*
 * port_bugs.md #439: refusing an Indian demand writes +0x80 into the VILLAGE's own
 * attitude word (LAB_5bfb_0ff2), and DOS treats a village grudge over 0x7f as
 * hostility in its own right (the same `0x7f <` test FUN_521d_0906 uses on
 * DS:0x54f6). The nation-level gate above never sees that word, so a refused
 * demand could never be answered with an attack. A native mover with a home
 * village holding such a grudge fights the offender.
 */
bool units_native_village_grudge(
  const ColonizeCol1Save* col1, const ColonizeUnit* mover, int euro_nation
) {
  if (!mover || !col1 || !col1->tribe || euro_nation < 0 ||
      euro_nation > 3) {
    return false;
  }
  const int home = mover->home_tribe_index;
  if (home < 0 || home >= (int)col1->head.tribe_count) {
    return false;
  }
  return col1_tribe_attitude(&col1->tribe[home], euro_nation) > 0x7f;
}

bool units_village_squat_illegal(
  const ColonizeUnitPool* pool,
  const ColonizeUnitType* type,
  const ColonizeUnit* mover,
  const ColonizeWorldMap* map,
  int x,
  int y,
  int mover_nation,
  const ColonizeColonyPool* colonies
) {
  if (!pool || !type || !map || !map->layer2 || mover_nation < 0 || mover_nation >= 4) {
    return false;
  }
  const size_t idx = (size_t)y * (size_t)map->width + (size_t)x;
  if (idx >= (size_t)map->width * (size_t)map->height) {
    return false;
  }
  if ((map->layer2[idx] & MAP_OCCUPANCY_HAS_CITY) == 0) {
    return false;
  }
  const int cid = colonies ? colonies_id_at(colonies, x, y) : -1;
  if (cid >= 0) {
    return false;
  }
  const ColonizeUnitKind k = units_type_kind(type);
  const int missionary = k == UNITS_KIND_MISSIONARY;
  /* Old set was {Soldier, Scout, Dragoon, Regular, Army, Cavalry, Artillery};
   * units_kind_is_military adds Cont. Cav., which the type->attack > 0 term
   * below already claimed (@UNIT Cont. Cav. attack 5), so the fold is inert. */
  const int combatish =
    (mover && (mover->muskets > 0 || mover->horses > 0)) ||
    units_kind_is_military(k) || k == UNITS_KIND_SCOUT || (type->attack > 0);
  return !missionary && !combatish;
}

int units_colony_plunder_stock_sum(const ColonizeColony* col) {
  if (!col) {
    return 0;
  }
  int sum = 0;
  for (int i = 0; i < COLONIZE_CARGO_COUNT; ++i) {
    if (col->stock[i] > 0) {
      sum += col->stock[i];
    }
  }
  return sum;
}

/*
 * FUN_5fef_1b0e capture arm, raw viceroy_unpacked.c:100937-100948 — the ring
 * the prize brings with it. For each of the 8 neighbours (DS:0xb4 / DS:0xbe
 * dir8 tables):
 *
 *   if (FUN_281f_06d2(x, y) < 0) FUN_281f_0704(x, y, new_owner);
 *
 * `06d2` = `FUN_137f_0428` = `03e4` (layer2 settlement bit 0x02 → its owner
 * nibble) falling back to `0314` (layer2 unit bit 0x01 → its owner nibble),
 * so the test reads "no settlement and no unit stands here"; `0704` =
 * `FUN_137f_0228` is the owner-nibble stamp (units_map_set_owner_nibble).
 * Same idiom ai.c already carries for FUN_4d56_4528's worked-tile claim.
 *
 * `0228`'s own @SEIZURE arm cannot fire from here: it needs a native
 * settlement on the tile (`FUN_137f_0392`), which the `06d2` gate has already
 * excluded. The centre tile's own stamp (raw 100901, right after the 0948
 * relink) is made here too: the captor's step onto an occupied colony square
 * does not stamp it (FUN_1427_02ca stamps only an empty tile, port_bugs.md #1840).
 *
 * NOT gated on DOS's `param_4` (the animate/interactive flag): this is map
 * state, and an AI capture stamps the ring exactly the same way.
 */
void units_capture_claim_ring(ColonizeWorldMap* map, int x, int y, int new_owner) {
  if (!map || !map->layer2 || !map->layer3) {
    return;
  }
  map_set_owner_nibble(map, x, y, new_owner); /* raw 100901 */
  for (int d = 0; d < 8; ++d) {
    const int tx = x + MAP_DIR8_DX[d];
    const int ty = y + MAP_DIR8_DY[d];
    if (tx < 0 || ty < 0 || tx >= map->width || ty >= map->height) {
      continue;
    }
    const uint8_t l2 = map->layer2[(size_t)ty * (size_t)map->width + (size_t)tx];
    if ((l2 & (MAP_OCCUPANCY_HAS_UNIT | MAP_OCCUPANCY_HAS_CITY)) != 0) {
      continue; /* FUN_137f_0428 returned an owner — DOS leaves the tile alone */
    }
    map_set_owner_nibble(map, tx, ty, new_owner);
  }
}
