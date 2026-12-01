/*
 * Euro AI — ai_euro_unit_act stage functions (ai_euro_act_*) and the DOS ship-act path
 *
 * Split out of ai_euro.c (2026-09-23) verbatim; shared symbols are declared
 * in ai_euro_internal.h. See ai_euro.c for the dispatcher entry point.
 *
 * Sections:
 *   FUN_5952_035e equip pick (shared with the goals equip arm)
 *   Land band stages: treasure, roles
 *   ai_euro_act_land band driver
 *   DOS ship-act path: 09dc gate, 20e6 ship dos, 479b goal walk
 */

#include "core/internal.h"
#include "core/ai_euro.h"

#include "core/ai.h"
#include "core/ai_internal.h"
#include "core/ai_contact.h"
#include "core/ai_diplo.h"
#include "core/ai_goals.h"
#include "core/assets.h"
#include "core/ai_euro_internal.h"
#include "core/colony.h"
#include "core/colony_craft.h"
#include "core/colony_yield.h"
#include "core/colony_production.h"
#include "core/col1_save.h"
#include "core/combat_strength.h"
#include "core/dos_rng.h"
#include "core/europe.h"
#include "core/founding_fathers.h"
#include "core/map.h"
#include "core/popup_msg.h"
#include "core/reports.h"
#include "core/reports_names.h"
#include "core/units.h"
#include "core/combat_analysis.h"
#include "core/units_internal.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * FUN_5952_035e equip-arm candidate scorer (raw 94318-94345; annotated
 * colony_tick_5952_035e.md:667-691). DOS-LITERAL. `target` is local_1b4,
 * i.e. local_8e with 0x17 (Dragoon) mapped to 0x15 (Soldier), so it is
 * always 0x15 at the one live call site.
 *
 *   score = 0
 *   prof == target                       -> score = 4
 *   else if !FUN_281f_0c9a(prof)         -> score += 1      (not an expert)
 *   else if target == 0x15 && !(+0x1b & 0x40) -> score = 0xff9d  (= -99)
 *   prof == 0x19 (Indentured Servant)    -> score += 1
 *   prof == 0x1a (Petty Criminal)        -> score += 2
 *   prof != 0x1b (Indian Convert) && best <= score -> take it
 *
 * `local_16e` starts at 0xffff and is compared as a signed 16-bit int, so
 * best starts at -1; `<=` means later ties win. Returns the colonist slot,
 * or -1 when every slot is an Indian Convert (or the colony is empty).
 */
int ai_euro_5952_equip_pick(const ColonizeColony* c, int target) {
  if (!c) {
    return -1;
  }
  int best = -1;
  int pick = -1;
  const int pop = (int)c->population;
  for (int i = 0; i < pop && i < COLONIZE_COLONY_POP_MAX; ++i) {
    const int prof = (int)c->colonists[i].profession;
    int score = 0;
    if (prof == target) {
      score = 4;
    } else if (!ai_euro_5952_job_is_expert(prof)) {
      score += 1;
    } else if (target == UNITS_JOB_SOLDIER &&
               (c->ai_flags & COLONIZE_COLONY_AI_NEEDS_GARRISON) == 0) {
      score = -99;
    }
    if (prof == UNITS_JOB_SERVANT) {
      score += 1;
    }
    if (prof == UNITS_JOB_CRIMINAL) {
      score += 2;
    }
    /* #1872: the Missionary target is mod-only (MOD_AI_IMPROVEMENTS); a
     * Criminal or Servant converts poorly and an expert loses its skill. */
    if (target == UNITS_JOB_MISSIONARY && prof != target &&
        (prof == UNITS_JOB_SERVANT || prof == UNITS_JOB_CRIMINAL ||
         ai_euro_5952_job_is_expert(prof))) {
      score = -1;
    }
    if (prof != UNITS_JOB_CONVERT && best <= score) {
      best = score;
      pick = i;
    }
  }
  return pick;
}

/*
 * Land stage 2: Treasure Train routing (coast / board / cash) and the
 * 20e6 47b9 dead-end bail.
 */
COLONIZE_INTERNAL AiEuroActStatus ai_euro_act_land_treasure(struct ai_euro_act_ctx* a) {
  ColonizeTurnContext* const ctx = a->ctx;
  ColonizeUnit* u = a->u;
  const int nation_id = a->nation_id;
  const int is_treasure = a->is_treasure;
  int treasure_routed = a->treasure_routed;

  /*
   * DOS-LITERAL FUN_521d_20e6 raw 89997-90040 — the whole (and only) AI
   * treasure band, in DOS order:
   *   arm 1  iStack_2e == 0 (standing on ANY own colony): cash
   *          `+0x315b * 100` into the nation purse untaxed, @LOOTFOREIGN
   *          popup while (DS:0x5382 & 1) == 0, then LAB_47b9 destroy.
   *   arm 2  else nearest own colony on this landmass
   *          (iStack_2c == iStack_38) → FUN_281f_09e6 bind + LAB_4701/4567
   *          walk to it.
   *   arm 3  else nearest own unit on this landmass (FUN_281f_08a8) →
   *          LAB_27f5 walk to it; else, when the adjacent-claim probe names
   *          the human (DS:0x5398), LAB_47b9 destroy.
   * Arms 2/3 live in ai_euro_20e6_47b9_dead_end below.
   *
   * The coast-target / board-and-sail / Europe-cash chain that stood between
   * arm 1 and the rest was deleted 2026-09-23 (port_bugs.md #745/#746): no DOS
   * site boards an AI treasure, prefers a coastal colony, or gives the AI
   * Cortes' free King galleon (FUN_465b_0000 raw 75800 is human-control
   * gated, port_bugs.md #478).
   */
  if (is_treasure) {
    if (ai_euro_20e6_treasure_cash_in(ctx, u, nation_id)) {
      return AI_EURO_ACT_RETURN;
    }
  }
  /*
   * LAB_521d_457e/47b9 treasure dead end: nothing above bound a course and the
   * treasure is cut off from every own colony and own unit on its landmass —
   * DOS destroys it. Wagons and Treasure defer the 20e6 gate (see the
   * defer_gate list), so this band runs act-level here instead.
   */
  if (is_treasure && !treasure_routed) {
    const int r = ai_euro_20e6_47b9_dead_end(ctx, u, nation_id);
    if (r == 2) {
      return AI_EURO_ACT_RETURN; /* destroyed */
    }
    if (r == 1) {
      treasure_routed = 1; /* LAB_4701 / LAB_27f5 course bound */
    }
  }

  /* The band's next arm in DOS order: the Missionary village pick. */
  if (!is_treasure && ai_euro_20e6_missionary_arm(ctx, u, nation_id)) {
    treasure_routed = 1; /* LAB_27f5 course bound: the walker steps it this act */
  }
  /* 20e6 returned with a bound course: FUN_521d_5b66 cases 0x0b/0x0c walk it
   * with FUN_479b_0972 (arrival on a 0x0b goal exhausts MP, raw 77098). */
  if (treasure_routed && (u->orders == AI_EURO_ACT_GOAL || u->orders == AI_EURO_ACT_STEP)) {
    /* Every 27f5 bind leaves through `goto LAB_5a78` (raw 90225-90227), whose
     * at-goal test (raw 90423-90431) exhausts a unit bound to its own tile
     * (treasure arm 3 with the nearest own unit at d = 0) before 5b66 walks. */
    if (u->orders == AI_EURO_ACT_GOAL && u->goto_x == u->x && u->goto_y == u->y) {
      u->moves = 0; /* FUN_281f_0934 */
    }
    ai_euro_goal_walk_479b(ctx, u);
    return AI_EURO_ACT_RETURN;
  }

  a->treasure_routed = treasure_routed;
  a->u = u;
  return AI_EURO_ACT_CONTINUE;
}

/*
 * Land stage 3: wagon haul, Pioneer improve job, the six field-expert
 * admit/assign arms, and the indoor expert workplace assign.
 */
COLONIZE_INTERNAL AiEuroActStatus ai_euro_act_land_roles(struct ai_euro_act_ctx* a) {
  ColonizeTurnContext* const ctx = a->ctx;
  ColonizeUnit* u = a->u;
  const int nation_id = a->nation_id;
  int treasure_routed = a->treasure_routed;
  const ColonizeUnitKind ukind = a->ukind;

  /*
   * Wagon Train haul (act-level): the FUN_521d_20e6 wagon band (arrival
   * dump + load matrix + 457e origin walk). No fortify gate: a parked wagon
   * sits at act_state 5/6 with +0x314b = 0x55 (the 589e stay tail), and DOS
   * runs the band again every turn from there (DOSBox independence 13 -> 14:
   * Bahia's parked wagon draws the load matrix's two rand(0,3) and re-parks
   * at orders 6); the old fortified-unit gate (since deleted) skipped it
   * for good after its first park.
   */
  if (!treasure_routed && ai_euro_is_wagon_kind(ukind)) {
    const int haul = ai_euro_try_wagon_haul(ctx, nation_id, u);
    /* (The wagon Europe-export feeder — a thin OpenCol-only arm — was retired
     * 2026-09-07b: DOS's 457e origin walk owns every off-errand wagon beat,
     * so wagons never fed the coastal export leg in DOS. Surplus reaches
     * Europe through the ships-only 4393 pickup queue.) */
    /* The wagon 47b9 destroy lives inside the origin walk now (the haul beat
     * above owns the whole 457e wagon arm) — stop touching a despawned unit. */
    if (!u->active || haul == 2) {
      return AI_EURO_ACT_RETURN; /* 2: the errand's adjacency trade already ran 5a78 + the step */
    }
    /* Every other wagon band exit is 20e6's LAB_5a78 (OVL14 0x5a98-0x5b57: the
     * 0/10 -> 5 demotion, the peace 5 -> 0 drop, the goal-is-own-tile
     * exhaust) and then FUN_521d_5b66's dispatch: a 0x0b / 0x0c course is
     * walked by FUN_479b_0972 (DOSBox independence-seed-100 3->4: Bahia's
     * captured wagon follows the roads to its village goal), any state
     * outside 7..12 is exhausted (raw 90580-90584: a parked wagon draws its
     * matrix once a turn). The caller runs both, so the band just returns
     * CONTINUE; it used to walk / exhaust here and skip the tail
     * (port_bugs.md #1629). */
  }

  a->treasure_routed = treasure_routed;
  a->u = u;
  return AI_EURO_ACT_CONTINUE;
}

/*
 * Land stage 4 (ai_euro_act_land_fortify) is gone: every arm it held was
 * invented and has been deleted. Tombstones:
 *
 * (Deleted 2026-10-02, port_bugs.md #1032.) A "peace fortify" arm stood here:
 * any idle armed land unit on its own colony tile was FORTIFY-ed and spent
 * one garrison_quota. It cited FUN_521d_20e6 raw 89011-89013, but that
 * `+0x314b = 0x46` write also needs local_ea != 0, the unit alone on its
 * tile and a foreign neighbour -- it is the border park, ported as
 * ai_euro_20e6_border_park_arm. DOS's own-colony garrison is the LAB_5899
 * arm (raw 88584-88612, ai_euro_20e6_land_arms: 'G', spends colony +0x8e,
 * not +0x1e), and the fortify order itself comes from the shared stay tail
 * (raw 90378-90386, ai_euro_20e6_stay_tail_589e). Gated off it moved
 * nothing in golden_ai_turns / golden_ai_joint; the unit tests that pinned
 * it (manual-cited) went with it. The "peace fortify fallback" (military
 * name + ai_euro_fortify_with_quota) in the goto-advance else branch went
 * too, same reasons.
 *
 * No Artillery-specific siege hunt. DOS has no artillery target band: in
 * FUN_521d_20e6 type 0x0b appears exactly once in the shared tile scorer
 * (raw 88911-88913) as a score *modifier* — `type == 0x0b && no colony and
 * no village on the tile -> score = 0` — and FUN_465b_0000 (raw 75417) is
 * type-agnostic. The "Artillery siege hunt" arm that used to sit here cited
 * only Colonization.pdf / king_ref and was deleted (port_bugs.md #513).
 *
 * (Retired 2026-09-23, port_bugs.md #760.) An "Artillery fortify" arm sat here:
 * idle Artillery on its own colony was FORTIFY-ed through the garrison quota.
 * Manual-only citation (euro_unit_act §2d3 / Colonization.pdf / king_ref) and
 * FUN_521d_20e6 has no `+0x3146 == 0x0b` branch in the act path at all
 * (raw 88266-90445). DOS's own-colony arm is the type-agnostic LAB_5899
 * (raw 88584-88612, ported in ai_euro_20e6_land_arms): attack > 1, type
 * outside [0xd,0x12], not 4, not 8 → labor_shortage--, order_code = 0x47,
 * stay. Artillery satisfies every one of those tests, so the DOS path already
 * handles exactly the case this arm was covering. Same invention class as the
 * already-deleted "Artillery siege hunt" above.
 *
 * (Retired 2026-09-22, port_bugs.md #557.) A missionary CONTACT goal arm sat
 * here (prio 3 goto of the nearest mission-less tribe). The claim that
 * FUN_521d_20e6 has no `+0x3146 == 3` arm was wrong: the DOS arm is
 * ai_euro_20e6_missionary_arm (alarm-weighted village pick, plan 'J'),
 * called from the treasure stage; arrival is FUN_4d56_4528's non-human
 * switch (ai_contact_ai_missionary_village).
 */

/*
 * Land stages 5 / 6 (goal_consume, goal_dispatch) are gone (2026-10-26): a
 * port-only tail that re-read the 0a60 goal and walked it with an invented
 * scorer (ai_euro_score_move), with a MILITARY / CONTACT attack and colony
 * capture arm no band type can reach (@UNIT attack 0; DS:0x523d rows 0x00 /
 * 0x20 / 0x00, so 0a60 never binds those goals to them). DOS consumes a goal
 * only through FUN_479b_0972's walk, and a declined band arm falls into the
 * pre-LAB_4d2e gate (ai_euro_20e6_treasure_fallthrough). Earlier tombstones
 * from those stages: the threatened-Stockade LABOR override (2026-09-18) and
 * the LABOR bind (port_bugs.md #1034(b)) had no DOS writer (goals come only
 * from FUN_521d_0a60, construction only from FUN_5952_035e); the wagon /
 * Pioneer tools delivery and wagon Europe sell (2026-09-18) are DOS's 20e6
 * arrival dump + load matrix (ai_euro_try_wagon_haul); the LABOR/COLONY
 * "join on arrival" arm has no 20e6 outcome (absorption is FUN_5952_035e's
 * ai_euro_5952_absorb_equip).
 */

/*
 * Land band driver (case 0x0b), run in place of the 20e6 gate for Treasure /
 * Missionary / Wagon (ai_euro_unit_act). Binds the per-unit role flags the
 * stages share, then runs the land stages in DOS order. RETURN = an arm ended
 * the act; CONTINUE = 20e6 is at LAB_5a78 and the caller runs that tail and
 * FUN_521d_5b66's dispatch, as for every other land unit.
 */
AiEuroActStatus ai_euro_act_land(struct ai_euro_act_ctx* a) {
  ColonizeTurnContext* const ctx = a->ctx;
  const ColonizeUnitKind ukind = ai_euro_unit_kind(ctx->units, a->u);

  a->ukind = ukind;
  a->is_treasure = ai_euro_is_treasure_kind(ukind);
  a->treasure_routed = 0;

  /* 20e6's two entry bails run before the Treasure / Missionary / Wagon
   * bands (port_bugs.md #1628): raw 88404-88406, a course other than
   * 0/5/6/>=10 goes straight to LAB_5a78; raw 88410-88414, an off-inset tile
   * (FUN_281f_0302) stamps '@' and goes there. CONTINUE = the caller's 5a78
   * tail, as for ai_euro_move_scoring_gate's same bail. */
  {
    ColonizeUnit* u = a->u;
    if (u->orders != 0 && u->orders != 5 && u->orders != 6 && u->orders < 10) {
      return AI_EURO_ACT_CONTINUE;
    }
    if (!map_coords_inset(ctx->map, u->x, u->y)) {
      u->col1_ai_plan = 0x40; /* '@' */
      return AI_EURO_ACT_CONTINUE;
    }
  }

  /* No LCR stage here: DOS resolves a rumour only inside the mover,
   * FUN_465b_0000 raw 75788-75791 (units_move.c); the act-level LCR roll
   * that stood first was an OpenCol invention. */
  if (ai_euro_act_land_treasure(a) == AI_EURO_ACT_RETURN ||
      ai_euro_act_land_roles(a) == AI_EURO_ACT_RETURN) {
    return AI_EURO_ACT_RETURN;
  }
  if (a->is_treasure && !a->treasure_routed) {
    ai_euro_20e6_treasure_fallthrough(ctx, a->u, a->nation_id);
  }
  return AI_EURO_ACT_CONTINUE;
}

/*
 * FUN_521d_5b66 — scoring gate + case 0x0b arms; case 7 hire economy thin
 * (Pioneer tools-delivery here; wagon/tools dock hire lives in 5d04 planning).
 *
 * Correction (2026-08-13, see euro_unit_act.md): `FUN_521d_5b66` itself is a
 * tiny 198-byte `switch(unit.orders_or_state)` dispatcher (cases
 * 7/8/9/0xb/0xc/default calling out to `FUN_1000_93ea` / `func_0x000193b2` /
 * `FUN_1000_9406` / `FUN_1000_8b24` / `FUN_1000_96aa`), not the ~1815-line
 * body this file's "5b66 case N" comments were written against — that
 * estimate came from a Ghidra disassembly-fault-corrupted read of the
 * canonical export (real root cause: false adjacency to the next RTLink
 * overlay segment in the flattened file, see `docs/rtlink_decode_v2_gap.md`).
 * The case *numbers* below are still meaningful — they match the real
 * dispatcher's cases 1:1 — but the elaborate bodies live in the callees
 * above, not literally inside `5b66`. Re-attributing each "5b66 case N"
 * comment throughout this function to its real DOS home is not done (large,
 * mostly cosmetic given the case-shape framing still holds); treat "5b66
 * case N" comments here as "the game behavior DOS dispatches via 5b66's
 * case N", not "literally transcribed from 5b66's own bytes".
 */
/* ======================================================================
 * DOS ship act: FUN_521d_5b66 + the FUN_521d_20e6 hull path (port_bugs.md #530)
 * ======================================================================
 *
 * FUN_521d_5b66 (viceroy_overlays.asm OVL14 0x5b66-0x5c37, byte-read):
 *   if (+0x3149 != 0 && +0x314c == 0x0b) {
 *     if (!(DS:0x523d[type] & 1)) goto walk;          // transports never re-score
 *     if (!FUN_1000_8b74(x, y, nation)) goto walk;    // warship, no foreigner adjacent
 *     if (+0x314b == 'E') DS:0x9456[nation]--;
 *   }
 *   if (FUN_521d_20e6(unit)) return;
 *   walk: switch (+0x314c) { 7 found; 8 plow; 9 road;
 *                            0x0b, 0x0c: FUN_479b_0972 (one pathfinder step);
 *                            default: FUN_1000_8b24 exhaust MP }
 *
 * The 20e6 hull path, in DOS order (raw 88400-90404; ships take the
 * LAB_277a -> LAB_2912 -> LAB_304c chain straight to LAB_3558 at sea, or the
 * berth block at an own colony):
 *   entry bail (raw 88402-88405) -> LAB_3558 unload mask + unload loop
 *   (raw 89440-89612) -> colony-sail pick (raw 89614-89711) -> goods
 *   delivery / sell / Europe (raw 89717-89872) -> LAB_4393 work-queue haul
 *   -> LAB_457e (tasked hull bails; High Seas cadence) -> pre-LAB_4d2e gate
 *   (raw 90210-90219) -> LAB_4d2e ship far roam (raw 88632-88664) and the
 *   8-direction scorer -> LAB_589e commit (0x0c one step, or 5/6 stay)
 *   -> LAB_5a78 tail.
 */

/* LAB_521d_5a78 tail (raw 90399-90436), hull subset. */
static void ai_euro_20e6_ship_tail_5a78(ColonizeTurnContext* ctx, ColonizeUnit* u, int nation_id) {
  if (u->orders == AI_EURO_ACT_ADJACENT || u->orders == UNITS_ORDER_NONE) {
    u->col1_ai_plan = 0x30;          /* '0' */
    u->orders = UNITS_ORDER_FORTIFY; /* 5 */
  }
  if (u->orders == UNITS_ORDER_FORTIFY && ctx->col1_ok && ctx->col1) {
    /* raw 90406-90420: an idle unit next to a settlement of a nation it is
     * at peace with (FUN_281f_0a38 & 0x40) drops back to act state 0. */
    for (int d = 0; d < 8; ++d) {
      const int owner = ai_euro_20e6_colony_owner_at(ctx, u->x + MAP_DIR8_DX[d], u->y + MAP_DIR8_DY[d]);
      if (owner >= 0 && owner != nation_id && owner < 4 &&
          (ai_diplo_read(ctx->col1, nation_id, owner) & AI_DIPLO_PEACE)) {
        u->orders = UNITS_ORDER_NONE;
        break;
      }
    }
  }
  if (u->orders == AI_EURO_ACT_GOAL && u->goto_x == u->x && u->goto_y == u->y) {
    if (u->col1_ai_plan == '1') {
      u->col1_ai_plan = 0x42; /* 'B' — raw 90428-90431, hulls only */
    }
    u->moves = 0; /* FUN_281f_0934 */
  }
}

/*
 * FUN_521d_20e6 for a hull. Returns 1 when 20e6 itself ends the act
 * (non-zero return in DOS, or the unit is gone).
 */
static int ai_euro_20e6_ship_dos(ColonizeTurnContext* ctx, ColonizeUnit* u, int nation_id) {
  const int id = u->id;
  /* raw 88402-88405: courses other than 0/5/6/>=10 skip the body. */
  if (u->orders != UNITS_ORDER_NONE && u->orders != UNITS_ORDER_FORTIFY &&
      u->orders != UNITS_ORDER_FORTIFIED && u->orders < AI_EURO_ACT_ADJACENT) {
    ai_euro_20e6_ship_tail_5a78(ctx, u, nation_id);
    return 0;
  }
  if (!map_coords_inset(ctx->map, u->x, u->y)) {
    u->col1_ai_plan = 0x40; /* '@', raw 88410-88414 */
    ai_euro_20e6_ship_tail_5a78(ctx, u, nation_id);
    return 0;
  }
  const int tasked = u->col1_ai_plan == 't' || u->col1_ai_plan == 'i'; /* local_6 */

  /* FUN_1427_0d38 mode 2 counts the whole tile stack (including passengers
   * linked through ships), then 20e6 subtracts the acting hull. Snapshot it
   * before LAB_3558 unloads anyone: the dock-demand gate and 457e cadence
   * still see the entry stack for the rest of this act. */
  int tile_stack_count = 0;
  for (int i = 0; i < units_slot_end(ctx->units); ++i) {
    const ColonizeUnit* member = &ctx->units->units[i];
    if (member->active && member->x == u->x && member->y == u->y) {
      ++tile_stack_count;
    }
  }
  int tile_stack_others_at_entry = tile_stack_count > 0 ? tile_stack_count - 1 : 0; /* DOS local_a8 */
  int delivery_tally[COLONIZE_CARGO_COUNT];
  /* DOS local_44; re-tallied below after an own-berth dump + load (LAB_3558
   * follows the arrival block, 20e6 raw 90371). */
  int delivery_at_entry = ai_euro_20e6_delivery_tallies(ctx, u, delivery_tally);
  int roam_military_founders = -1;
  int unload_mask = 0;
  const int at_own_colony = colonies_id_at(ctx->colonies, u->x, u->y) >= 0 &&
                            ctx->colonies->colonies[colonies_id_at(ctx->colonies, u->x, u->y)]
                                .nation_id == nation_id;
  if (at_own_colony) {
    /* At an own berth FUN_281f_0920 (FUN_1427_10be) has parked the hull and its
     * boarded members at (-2,-2) before 0d38 counts (raw 89412-89413), so
     * local_a8 is the carrier stack, not the colony's residents (America
     * seed-100 save 19: an emptied hull takes the 457e sail-home arm). This
     * pre-arrival count stands only until the berth band below refreshes it
     * from the post-assemble load. */
    tile_stack_others_at_entry = u->cargo_count;
  } else {
    /* LAB_3558 unload mask + loop. The loop exhausts every unloaded
     * passenger and then the hull (FUN_281f_0934), but 20e6 runs on. */
    AiEuroShipBandCounts band = {0};
    const int entry_unload_mask = ai_euro_20e6_unload_mask_snapshot(ctx, u, nation_id, &band);
    tile_stack_others_at_entry = band.stack_other;
    roam_military_founders = band.military + band.pioneers;
    unload_mask = entry_unload_mask;
    if (getenv("AI_SHIP_TRACE") && entry_unload_mask) {
      fprintf(stderr, "[shipdos] unit %d n%d (%d,%d) unload mask 0x%x\n", id, nation_id, u->x, u->y, entry_unload_mask);
    }
    if (entry_unload_mask != 0 && ai_euro_20e6_unload_by_mask(ctx, u, nation_id, entry_unload_mask) > 0) {
      u = units_get(ctx->units, id);
      if (!u || !u->active) {
        return 1;
      }
      u->moves = 0;
    }
    /* Colony-sail pick (raw 89614-89711). */
    if (!tasked) {
      const int pioneers = band.pioneers;
      const int mil = band.military;
      const int civ = band.civilians;
      const int tile_stack_others = band.stack_other;
      const int pioneers_b4 = band.pioneers_before_fold;
      const int urgency = ai_euro_0a60_work_registered(nation_id);
      int cx = 0;
      int cy = 0;
      if (getenv("AI_SHIP_TRACE")) {
        fprintf(stderr, "[sailgate] unit %d n%d (%d,%d) stack_other %d civ %d pioneers %d mil %d urgency %d mask 0x%x\n",
                id, nation_id, u->x, u->y, tile_stack_others, civ, pioneers, mil, urgency, entry_unload_mask);
      }
      const bool sail_gate =
        tile_stack_others > 0 && (civ != 0 || ((pioneers != tile_stack_others || urgency > 0x18) && entry_unload_mask == 0));
      if (ai_euro_pioneer_ferry_dest(ctx, u, nation_id, true, &cx, &cy) || /* #1887 */
          ai_euro_preacher_ferry_dest(ctx, u, nation_id, &cx, &cy) ||     /* #1968 */
          (sail_gate && ai_euro_20e6_colony_sail_pick(ctx, u, nation_id, mil, pioneers_b4, urgency, &cx, &cy))) {
        u->col1_ai_plan = 0x34; /* -> 27f5 -> 20c6 with DX = '4' (OVL14 0x3f47) */
        ai_euro_set_goto(u, AI_EURO_ACT_GOAL, cx, cy);
        ai_euro_20e6_ship_tail_5a78(ctx, u, nation_id);
        return 0;
      }
      /* MOD_AI_IMPROVEMENTS (pt7d): a loaded hull whose sea borders none of
       * the nation's colonies (it has some: not the first landing) takes its
       * load home; ai_euro_ship_leave_europe then lands it on a sea that does
       * (a Dutch hull with a Colonist roamed a bay for 200 turns, its
       * colonies on the far coast). */
      if (tile_stack_others > 0 && ai_euro_improved(ctx, nation_id) &&
          colonies_count_for_nation(ctx->colonies, nation_id) > 0 &&
          !ai_euro_sea_has_own_colony(ctx, u->x, u->y, nation_id) &&
          ai_euro_20e6_3fa6_sail_home(ctx, u, nation_id)) {
        ai_euro_20e6_ship_tail_5a78(ctx, u, nation_id);
        return 0;
      }
    }
    /* FUN_521d_20e6 raw 89725-89728: dock demand precedes goods delivery
     * when the hull has not entered the own-colony berth block. */
    if (ai_euro_20e6_europe_dock_demand(ctx, u, nation_id, tile_stack_others_at_entry)) {
      ai_euro_20e6_ship_tail_5a78(ctx, u, nation_id);
      return 0;
    }
  }
  /* Berth block / goods delivery / sell / LAB_4393 haul. The berth's
   * LAB_3558 (reached from the arrival block, raw 90371) fills berth_band and
   * unload_mask (local_9c); stack_other stays -1 when it was not entered. */
  AiEuroShipBandCounts berth_band = {.stack_other = -1};
  if (tasked && at_own_colony) {
    /* Raw 2996-3138 is above LAB_3558's local_6 gates: a FOUND/MIL_EXPAND
     * transport services its berth first, then resumes the stored goal. */
    if (ai_euro_20e6_tasked_ship_berth_arrival(ctx, nation_id, u, &berth_band, &unload_mask)) {
      return 1; /* the hull is gone */
    }
  } else if (!tasked) {
    const int ox = u->goto_x;
    const int oy = u->goto_y;
    const int oo = u->orders;
    const int haul = ai_euro_try_ship_trade_haul_snapshot(
      ctx, nation_id, u, at_own_colony ? -1 : tile_stack_others_at_entry, &delivery_at_entry,
      at_own_colony ? &berth_band : NULL, &unload_mask
    );
    if (haul) {
      u = units_get(ctx->units, id);
      if (!u || !u->active) {
        return 1;
      }
      /* Every nonzero result is a DOS exit to 5a78: the berth park
       * (LAB_5899), the dock demand, and the 27f5 -> 20c6 bind, which
       * leaves through `goto LAB_5a78` even when the queue tip is the hull's
       * current goal (ref 12 -> 13: the crown Man-O-War re-picks St. Louis
       * beside a Dutch hull and must not fall to 4d2e). */
      (void)oo; (void)ox; (void)oy;
      ai_euro_20e6_ship_tail_5a78(ctx, u, nation_id);
      return 0;
    }
  }
  if (berth_band.stack_other >= 0) {
    /* raw 89411-89444: local_a8 = 08bc(ship, 2) - 1 after 0920's park and
     * 10be boarding, and post-fold local_4a + local_48 for the 4d2e roam. */
    tile_stack_others_at_entry = berth_band.stack_other;
    roam_military_founders = berth_band.military + berth_band.pioneers;
  }
  /* LAB_457e: a tasked hull leaves 20e6 here. */
  if (tasked) {
    ai_euro_20e6_ship_tail_5a78(ctx, u, nation_id);
    return 0;
  }
  /* LAB_457e reads the entry snapshot local_a8. A hull that disembarked its
   * last passenger in LAB_3558 is still nonempty for this call. */
  if (tile_stack_others_at_entry == 0 && ai_euro_20e6_hs_cadence_enabled() &&
      ai_euro_20e6_457e_hs_cadence_snapshot(
        ctx, u, nation_id, tile_stack_others_at_entry, delivery_at_entry
      )) {
    u = units_get(ctx->units, id);
    if (!u || !u->active) {
      return 1;
    }
    ai_euro_20e6_ship_tail_5a78(ctx, u, nation_id);
    return 0;
  }
  /* No Europe-export arm here: DOS sails a hull home only through LAB_3fa6
   * (full or 2+ holds, inside ai_euro_try_ship_trade_haul). The port's
   * ">= 50 export goods" arm sent half-loaded hulls to Europe (DOSBox 1505:
   * the Spanish caravel with 78 ore took the far-roam arm instead). */
  /* Pre-LAB_4d2e gate, raw 90210-90219. */
  const int idle = u->orders == UNITS_ORDER_NONE || u->orders == AI_EURO_ACT_ADJACENT ||
                   u->orders == UNITS_ORDER_FORTIFY || u->orders == UNITS_ORDER_FORTIFIED ||
                   (u->orders == AI_EURO_ACT_GOAL && u->goto_x == u->x && u->goto_y == u->y);
  if (!idle && !ai_euro_20e6_adjacent_foreign_09dc(ctx, u->x, u->y, nation_id)) {
    ai_euro_20e6_ship_tail_5a78(ctx, u, nation_id);
    return 0;
  }
  /* LAB_4d2e. */
  Ai20e6Unit s;
  ai_euro_20e6_prologue(ctx, u, nation_id, &s);
  if (ai_euro_20e6_ship_far_roam(ctx, u, &s, roam_military_founders, unload_mask)) {
    ai_euro_20e6_ship_tail_5a78(ctx, u, nation_id);
    return 0;
  }
  int attack = 0;
  const int dir = ai_euro_20e6_wander_step(ctx, u, &s, &attack, NULL);
  if (getenv("AI_SHIP_TRACE")) {
    fprintf(stderr, "[shipdos] unit %d n%d (%d,%d) mp %d 4d2e dir %d attack %d\n", id, nation_id,
            u->x, u->y, u->moves, dir, attack);
  }
  if (dir >= 0 && dir < 8 && attack) {
    /* LAB_589e commits the step at the foe's tile (orders 0x0c, goto there)
     * and the step is the attack, so a hull that advances stands on its goal
     * and walks no further (DOSBox independence 4->5: the Man-O-War saves
     * orders 0x0c at (51,52) and draws nothing after the fight). */
    /* The attack pick still falls through raw 89040 ('9') to LAB_589e, and
     * 465b's LAB_0bd1 tail clears the step and bumps +0x315a when the fight
     * removed no unit (DOSBox independence 9->10: the crown Man-O-War's
     * attack on the Dutch Frigate ends with nothing sunk; it saves '9',
     * orders 0, +0x315a 1). */
    const int units_before = units_active_count(ctx->units);
    u->col1_ai_plan = 0x39;
    u->last_dir = dir;
    u->orders = AI_EURO_ACT_STEP;
    u->goto_x = u->x + MAP_DIR8_DX[dir];
    u->goto_y = u->y + MAP_DIR8_DY[dir];
    ai_euro_try_attack(ctx, u, u->x + MAP_DIR8_DX[dir], u->y + MAP_DIR8_DY[dir]);
    units_465b_0bd1_tail(ctx->units, id, units_before, false);
    return 1; /* the attack spent the hull */
  }
  /* The park arms sit inside `local_ce == 0` (raw 88983); an attack pick
   * held for want of MP stays with '9'. */
  if (!attack && ai_euro_20e6_park_arms_4d2e(ctx, u, &s)) {
    ai_euro_20e6_ship_tail_5a78(ctx, u, nation_id);
    return 0;
  }
  u->col1_ai_plan = 0x39; /* '9' — raw 89040 fallthrough */
  /* LAB_589e commit. */
  if (dir < 0 || dir > 7) {
    ai_euro_20e6_stay_tail_589e(u);
  } else {
    u->last_dir = dir;
    const int nx = u->x + MAP_DIR8_DX[dir];
    const int ny = u->y + MAP_DIR8_DY[dir];
    if (map_coords_inset(ctx->map, nx, ny)) {
      u->orders = AI_EURO_ACT_STEP;
      u->goto_x = nx;
      u->goto_y = ny;
    }
  }
  ai_euro_20e6_ship_tail_5a78(ctx, u, nation_id);
  return 0;
}

/* FUN_479b_0972: one pathfinder step toward +0x314d/e. */
/*
 * FUN_465b_0000 raw 75483-75490 -> FUN_4d56_4528 non-human arm (OVL13
 * 0x463c-0x4764 type switch, 0x4bdb tail, 0x4bf0 return): a computer Euro
 * land unit stepping onto a village tile. Soldier / Dragoon / Artillery take
 * code 9 (attack bit, units_try_move_w) and 4528 returns 0, so the move goes
 * on into the attack. Every other type returns [bp-0x58] = 1: FUN_1000_8b24
 * exhausts its MP and 465b abandons the step. Scout = code 6 (speak with
 * chief), Missionary = codes 3/4/7, a colonist-class unit with profession
 * 0x1c/0x19 under alarm 0x4b = code 5 (live among). Wagon Train (code 1,
 * trade) is left to the existing move path. Returns 1 when the step was
 * consumed.
 */
static int ai_euro_4528_ai_village_entry(ColonizeTurnContext* ctx, ColonizeUnit* u, int tx, int ty) {
  if (!ctx->col1_ok || !ctx->col1 || !ctx->col1->tribe || u->nation_id < 0 || u->nation_id > 3 ||
      ctx->col1->player[u->nation_id].control == 0 || units_is_sea(ctx->units, u->id)) {
    return 0;
  }
  int tribe_index = -1;
  for (uint16_t ti = 0; ti < ctx->col1->head.tribe_count; ++ti) {
    const ColonizeCol1Tribe* t = &ctx->col1->tribe[ti];
    if ((int)t->x == tx && (int)t->y == ty && t->nation_id >= 4 && t->nation_id <= 11) {
      tribe_index = (int)ti;
      break;
    }
  }
  const int type = u->type_index;
  if (tribe_index < 0 || type == 1 || type == 4 || type == 0x0b) {
    return 0;
  }
  const int e = u->nation_id;
  const int id = u->id;
  if (type == 0x0c) {
    /* 4528 code 1: the wagon's step onto the village is the 2820 trade;
     * the caller's LAB_0bd1 tail follows (DOSBox independence 5->6: the
     * crown wagon from Bahia walks to the village and trades in one act). */
    const int ind = (int)ctx->col1->tribe[tribe_index].nation_id;
    ai_euro_wagon_errand_set(id, 0); /* bounded (port_bugs.md #1094) */
    (void)ai_contact_ai_wagon_village_trade_at(ctx, ind, e, id, tribe_index);
    ColonizeUnit* wg = units_get(ctx->units, id);
    if (wg && wg->active) {
      wg->moves = 0; /* FUN_1000_8b24 */
    }
    return 1;
  }
  if (type == 5) {
    (void)ai_contact_ai_scout_visit_village(ctx, e, tribe_index, id);
  } else if (type == 3) {
    (void)ai_contact_ai_missionary_village(ctx, e, tribe_index, id);
  } else if ((type == 0 || type == 2 || type == 7 || type == 9) &&
             (u->profession == UNITS_JOB_NONE || u->profession == UNITS_JOB_SERVANT) &&
             ai_diplo_indian_alarm(ctx->col1, (int)ctx->col1->tribe[tribe_index].nation_id, e) <
               0x4b) {
    (void)ai_contact_ai_live_among_village(ctx, e, tribe_index, id);
  }
  ColonizeUnit* after = units_get(ctx->units, id);
  if (after && after->active) {
    after->moves = 0; /* FUN_1000_8b24 */
  }
  return 1;
}

/*
 * FUN_465b_0000 raw 75466-75481 + 75505-75507: bVar4 = the destination's
 * settlement owner (FUN_281f_06be), overridden by the nation heading its
 * stack (FUN_281f_07e0), is someone else; a computer (DS:0x543f) or native
 * mover with < 3 thirds left then takes LAB_465b_01ce. The village (2a1f_016c
 * -> 4528) and foreign-colony (2a1f_015e -> 0662) hand-offs at raw 75483-
 * 75500 sit on bVar4 tiles too and also leave through LAB_0bd1 with no roll.
 * Same owner rule as ai_brave.c ai_465b_dest_owner (static outside tests).
 */
static bool ai_euro_465b_01ce_stop(const ColonizeTurnContext* ctx, const ColonizeUnit* u, int x, int y) {
  const int n = u->nation_id;
  if (n < 0 || (n <= 3 && ctx->col1_ok && ctx->col1 && ctx->col1->player[n].control == 0) ||
      units_remaining_mp(ctx->units, u->id) >= UNITS_MP_PER_TILE) {
    return false;
  }
  int owner = ai_021a_settle_owner(ctx->map, x, y);
  const ColonizeUnit* head = units_get_const(ctx->units, units_tile_head_id_at(ctx->units, x, y));
  if (head) {
    owner = head->nation_id;
  }
  return owner >= 0 && owner != n;
}

void ai_euro_goal_walk_479b(ColonizeTurnContext* ctx, ColonizeUnit* u) {
  const int id = u->id;
  const int state = u->orders;
  int px = 0;
  int py = 0;
  int ok = 0;
  ColonizeWorld w = world_from_turn_ctx(ctx);
  /* FUN_465b_0000 raw 75649: partial-MP moves reseed before rolling. */
  w.rng_reseed = ai_turn_seed(ctx);
  w.rng_reseed_set = true;
  if (u->x != u->goto_x || u->y != u->goto_y) {
    bool flood = false;
    ok = units_next_goto_step_with_flood_w(&w, id, &px, &py, &flood);
    /* DOS 6662_00f2 asm 00f9 saves SI at SS:e7c4, the next 20e6's
     * local_ea (BP-e8). 521d_6d8e asm 6fa4 leaves SI = nation*0x13c.
     * Fresh 1558 watch: unit 42's flood writes 632 before unit 41 parks.
     * Adjacent sign steps skip 00f2 entirely. */
    if (flood && u->nation_id >= 0 && u->nation_id < 4) {
      ctx->ai_euro_wander_stack_word = u->nation_id * 0x13c;
      if (getenv("AI_EA_TRACE")) {
        fprintf(stderr, "[ea-w] flood u%d (%d,%d) n%d -> %d\n", id, u->x, u->y, u->nation_id, ctx->ai_euro_wander_stack_word);
      }
    }
  }
  /* FUN_6662_0f74 LAB_1599, raw 104758: the pathfinder writes +0x314f
   * on EVERY return, including -1 when already at the goal. Keeping the
   * previous step here fed a stale facing penalty into 20e6's next score
   * (port_bugs.md #530: Spain's second step became W instead of SW). */
  int dir = -1;
  if (ok) {
    for (int d = 0; d < 8; ++d) {
      if (px == u->x + MAP_DIR8_DX[d] && py == u->y + MAP_DIR8_DY[d]) {
        dir = d;
        break;
      }
    }
  }
  u->last_dir = dir;
  if (!ok) {
    /* A Euro miss with an inset goal ends in 0f74's own FUN_281f_0934 (the
     * scored-fallback exits, raw 104738/104746; OVL20 0x1541/0x1575), so the
     * unit is spent before 0972 clears the order (port_bugs.md #1842,
     * DOSBox: England's Caravel at Port Royal is exhausted by the 0x1575
     * call, so the drain never re-runs its 20e6). Off-inset goals and
     * Indian flood misses leave through LAB_1599 unspent, and so do a unit
     * at its goal (raw 104550) and an adjacent goal's 059c miss (raw
     * 104562-104563): the drain re-acts those. */
    if (u->nation_id >= 0 && u->nation_id <= 3 && ctx->map &&
        map_coords_inset(ctx->map, u->goto_x, u->goto_y) &&
        (abs(u->x - u->goto_x) > 1 || abs(u->y - u->goto_y) > 1)) {
      units_mp_exhaust(ctx->units, u);
    }
    u->orders = UNITS_ORDER_NONE; /* FUN_2a1f_0210 found no direction */
    /* mods.scout_spying: no path to its colony, so a spy Scout drops 'S'
     * instead of being re-aimed at it every turn (the kept course). */
    ai_euro_spy_drop(u);
    return;
  }
  const int units_before = units_active_count(ctx->units);
  if (ai_euro_4528_ai_village_entry(ctx, u, px, py) ||
      ai_euro_spy_try_infiltrate(ctx, u, px, py)) { /* mods.scout_spying */
    /* 465b's common exit: the unit did not move into the village tile, so
     * LAB_465b_0bd1 clears +0x314c and bumps +0x315a (raw 75832-75840). */
    units_465b_0bd1_tail(ctx->units, id, units_before, false);
    return;
  }
  /* FUN_479b_0972 -> FUN_465b_0000 runs for a spent unit too (e.g. a hull
   * the LAB_3558 unload exhausted): cost > left with spent != 0 takes the
   * raw 75649 reseed and the raw 75825 roll, which can never pass at 0 left.
   * The port's mover refuses 0 MP up front, so burn the draw here. DOSBox
   * 1591: the French Merchantman's failed step drew 365. */
  if (units_remaining_mp(ctx->units, id) <= 0 && ai_euro_465b_01ce_stop(ctx, u, px, py)) {
    /* LAB_465b_01ce: FUN_281f_0934 then LAB_0bd1, no spent add (raw 75638),
     * no reseed (75649), no roll (75825). port_bugs.md #1442. */
    units_mp_exhaust(ctx->units, u);
    units_465b_0bd1_tail(ctx->units, id, units_before, false);
    return;
  }
  if (units_remaining_mp(ctx->units, id) <= 0 && w.rng) {
    const int cost = units_move_cost(ctx->units, id, ctx->map, px, py);
    dos_rng_seed(w.rng, w.rng_reseed);
    (void)dos_rng_range(w.rng, 1, cost > 0 ? cost : 1);
    /* 465b adds the step cost to the spent byte before the roll decides
     * (raw 75639-75648), so the lost gamble still saves spent > max (tr9
     * 11 -> 12: the sticky-cleared Scout saves spent 13). */
    units_mp_charge(ctx->units, u, cost);
  }
  /* FUN_465b_0000 raw 75698 runs FUN_281f_0916 -> FUN_1427_12f6 before the
   * unit leaves its tile (02d0 then animates old -> new), so 12f6 re-sorts
   * the ORIGIN stack; count it now. */
  const int origin_stack = units_count_at(ctx->units, u->x, u->y) + u->cargo_count;
  const bool moved = units_try_move_w(&w, id, px, py);
  if (!g_units_465b_settled) {
    units_465b_0bd1_tail(ctx->units, id, units_before, false);
  }
  if (!moved) {
    /* A refused step is not an exhaust: 465b's LAB_0bd1 exit (raw 75832-
     * 75840) only clears +0x314c and bumps +0x315a, and FUN_521d_6d8e's
     * drain then acts the unit again with its MP intact, so 5b66 runs 20e6
     * on the courseless unit (America seed-100 save 50: the French Dragoon
     * refused at Fort Orange re-acts beside it, border-parks 'F' with
     * facing 8, and 5b66's default arm exhausts it). The old port clamp
     * (`moves = 0`) ended the act here instead. */
    return;
  }
  u = units_get(ctx->units, id);
  if (!u || !u->active) {
    return;
  }
  /* FUN_465b_0000 raw 75698: a hull's plain step runs FUN_281f_0916 ->
   * FUN_1427_12f6 -> 10be -> 04d6's re-place loop -> 0362 -> 02ca -> 005c ->
   * FUN_137f_0314 -> 0200, whose near call to 01ac (137f:020b) pushes its
   * return offset 0x020e at SS:e7c4, after this step's 00f2 flood wrote
   * nation*0x13c there (DOSBox VR_SOUND from-loads america 156 and 137, BPM
   * on e7c4, 2026-10-23; port_bugs.md #1135). Land units take 12f6's
   * shallower 0362 arm, which does not reach e7c4. 04d6 lifts the whole
   * stack first (023a clears the presence bit) and 0314 calls 0200 only on a
   * tile whose bit is set, so a hull alone on its origin tile re-places
   * without the call (DOS 137: only the step off the shared tile wrote);
   * passengers sit in the tile chain in DOS. */
  if (g_units_465b_settled && units_is_sea(ctx->units, id) && origin_stack >= 2) {
    ctx->ai_euro_wander_stack_word = 0x20e;
    if (getenv("AI_EA_TRACE")) {
      fprintf(stderr, "[ea-w] 12f6 u%d (%d,%d) n%d -> %d\n", id, u->x, u->y, u->nation_id, 0x20e);
    }
  }
  ai_euro_sync_aboard_cargo_xy(ctx->units, u);
  /* raw 77089: `if (iVar3 != DS:0x539c) goto LAB_479b_0b1d` — a step that
   * changed the unit count (an LCR spawn on the goal tile, a unit lost)
   * skips the whole arrival block, the +0x314c clear included
   * (port_bugs.md #1627). */
  if (units_active_count(ctx->units) != units_before) {
    return;
  }
  if (u->x != u->goto_x || u->y != u->goto_y) {
    return;
  }
  /* FUN_479b_0972 raw 77091-77098: an AI goto that ends on High Seas
   * (class 0x1a) under plan 'E' crosses at once (FUN_291f_0208 -> 007a);
   * after the declaration only the crown's Man-O-War on its own slot
   * (`0x5394 == 0x53d2`, the raw word: no human-peer fallback). */
  if (state != AI_EURO_ACT_STEP && u->col1_ai_plan == AI_EURO_PLAN_EUROPE_BOUND &&
      ctx->col1_ok && ctx->col1) {
    const ColonizeCol1Save* col1 = ctx->col1;
    const int mow = units_kind_type_index(ctx->units, UNITS_KIND_MAN_O_WAR);
    const bool open = !col1->head.game_options.woi ||
      (u->nation_id == (int)col1->head.crown_nation_id &&
       mow >= 0 && u->type_index == mow);
    if (open && ai_euro_ship_enter_europe(ctx, u)) {
      return;
    }
  }
  /* DOS-LITERAL FUN_479b_0972 raw 77099-77103: arriving pioneers
   * discard their explorer hop countdown and slot (+0x3155/+0x3156). */
  if (ai_euro_unit_kind(ctx->units, u) == UNITS_KIND_PIONEER) {
    uint8_t* sc = ai_euro_20e6_hold_scratch(u);
    sc[1] = 0;
    sc[2] = 0xff;
  }
  if (state == AI_EURO_ACT_GOAL) {
    u->moves = 0; /* FUN_281f_0934 on arrival */
  }
  if (state != AI_EURO_ACT_STEP) {
    u->orders = UNITS_ORDER_NONE;
  }
}

/* MOD_AI_IMPROVEMENTS #1965 (not DOS): an empty improved Frigate guards its
 * nation's shipping. It attacks another nation's Privateer next to it (a
 * Privateer opens no war) and chases one within AI_EURO_HUNT_RANGE tiles,
 * or from any range one off an own Custom House colony when it is the
 * nearest empty Frigate (#1966);
 * else it escorts the richest own loaded cargo hull within
 * AI_EURO_ESCORT_RANGE that no other Frigate is beside, sharing its tile so a
 * raider meets the Frigate as the stack's defender. The DOS ship act only
 * wanders, parks or hauls: 19 of 123 Frigates at sea had a rival Privateer
 * within 8 tiles at t300. True when the Frigate acted. */
#define AI_EURO_HUNT_RANGE 8
#define AI_EURO_ESCORT_RANGE 20

/* Goods aboard plus 100 a passenger. */
static int ai_euro_hull_load(const ColonizeUnit* s) {
  int v = 100 * s->cargo_count;
  for (int k = 0; k < COLONIZE_UNIT_CARGO_MAX; ++k) {
    v += s->hold_goods_amount[k];
  }
  return v;
}

static int ai_euro_cheb(int ax, int ay, int bx, int by) {
  const int dx = abs(ax - bx);
  const int dy = abs(ay - by);
  return dx > dy ? dx : dy;
}

/* #1966: a Privateer within AI_EURO_BLOCKADE_RANGE tiles of a colony of
 * `nation` with a Custom House (DOS shuts a human Custom House while a foreign
 * warship lies within 5 sea moves). ponytail: straight-line range, not the
 * census sea-route cost. */
#define AI_EURO_BLOCKADE_RANGE 5
static bool ai_euro_blockades_custom_house(const ColonizeTurnContext* ctx, const ColonizeUnit* p, int nation) {
  for (int i = 0; ctx->colonies && i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &ctx->colonies->colonies[i];
    if (c->active && c->nation_id == nation && ai_euro_cheb(c->x, c->y, p->x, p->y) <= AI_EURO_BLOCKADE_RANGE &&
        colonies_has_building_row(ctx->colonies, c, COLONY_BUILDING_CUSTOM_HOUSE)) {
      return true;
    }
  }
  return false;
}

/* The id of `nation`'s empty Frigate on the map nearest (x, y), or -1. */
static int ai_euro_nearest_free_frigate(const ColonizeTurnContext* ctx, int nation, int x, int y) {
  int best = INT_MAX;
  int id = -1;
  for (int i = 0; i < units_slot_end(ctx->units); ++i) {
    const ColonizeUnit* g = &ctx->units->units[i];
    if (!g->active || g->nation_id != nation || !map_in_bounds(ctx->map, g->x, g->y) ||
        ai_euro_unit_kind(ctx->units, g) != UNITS_KIND_FRIGATE || ai_euro_hull_load(g) != 0) {
      continue;
    }
    const int d = ai_euro_cheb(g->x, g->y, x, y);
    if (d < best) {
      best = d;
      id = g->id;
    }
  }
  return id;
}

static bool ai_euro_improved_frigate_guard(ColonizeTurnContext* ctx, ColonizeUnit* u, int nation_id) {
  if (!ai_euro_improved(ctx, nation_id) || ai_euro_unit_kind(ctx->units, u) != UNITS_KIND_FRIGATE ||
      units_remaining_mp(ctx->units, u->id) <= 0 || !ctx->map || !map_in_bounds(ctx->map, u->x, u->y) ||
      ai_euro_hull_load(u) != 0 || (ctx->col1_ok && ctx->col1 && ctx->col1->head.game_options.woi)) {
    return false;
  }
  int best = AI_EURO_HUNT_RANGE + 1;
  int bx = -1;
  int by = -1;
  int blockade = INT_MAX;
  for (int i = 0; i < units_slot_end(ctx->units); ++i) {
    const ColonizeUnit* p = &ctx->units->units[i];
    if (!p->active || p->nation_id == nation_id || p->nation_id < 0 || p->nation_id > 3 ||
        !map_in_bounds(ctx->map, p->x, p->y) || ai_euro_unit_kind(ctx->units, p) != UNITS_KIND_PRIVATEER) {
      continue;
    }
    const int d = ai_euro_cheb(p->x, p->y, u->x, u->y);
    /* A Privateer off an own Custom House colony draws the nearest empty
     * Frigate from any range; it outranks the hunt and the escort. */
    if (d < blockade && ai_euro_blockades_custom_house(ctx, p, nation_id) &&
        ai_euro_nearest_free_frigate(ctx, nation_id, p->x, p->y) == u->id) {
      blockade = d;
      best = d;
      bx = p->x;
      by = p->y;
      continue;
    }
    if (blockade == INT_MAX && d < best) {
      best = d;
      bx = p->x;
      by = p->y;
    }
  }
  if (bx < 0) {
    /* No raider near: escort. */
    int top = 0;
    for (int i = 0; i < units_slot_end(ctx->units); ++i) {
      const ColonizeUnit* s = &ctx->units->units[i];
      if (!s->active || s->nation_id != nation_id || !map_in_bounds(ctx->map, s->x, s->y) ||
          !ai_euro_is_cargo_ship_kind(ai_euro_unit_kind(ctx->units, s)) ||
          ai_euro_cheb(s->x, s->y, u->x, u->y) > AI_EURO_ESCORT_RANGE) {
        continue;
      }
      const int load = ai_euro_hull_load(s);
      if (load <= top) {
        continue;
      }
      bool guarded = false;
      for (int k = 0; k < units_slot_end(ctx->units) && !guarded; ++k) {
        const ColonizeUnit* g = &ctx->units->units[k];
        guarded = g != u && g->active && g->nation_id == nation_id &&
                  ai_euro_unit_kind(ctx->units, g) == UNITS_KIND_FRIGATE && map_in_bounds(ctx->map, g->x, g->y) &&
                  ai_euro_cheb(g->x, g->y, s->x, s->y) <= 1;
      }
      if (!guarded) {
        top = load;
        bx = s->x;
        by = s->y;
      }
    }
    if (bx < 0) {
      return false;
    }
    best = -1; /* escort: share the hull's tile */
  }
  const int id = u->id;
  const int mp = units_remaining_mp(ctx->units, id);
  if (best == -1 && u->x == bx && u->y == by) {
    units_mp_exhaust(ctx->units, u); /* on station */
  } else if (best >= 0 && best <= 1) {
    ai_euro_try_attack(ctx, u, bx, by);
  } else {
    ai_euro_set_goto(u, AI_EURO_ACT_GOAL, bx, by);
    ai_euro_goal_walk_479b(ctx, u);
  }
  u = units_get(ctx->units, id);
  if (u && u->active && u->orders == AI_EURO_ACT_GOAL && u->goto_x == bx && u->goto_y == by) {
    u->orders = UNITS_ORDER_NONE; /* the chase is re-aimed every act */
  }
  if (u && u->active && units_remaining_mp(ctx->units, id) == mp) {
    units_mp_exhaust(ctx->units, u); /* no step and no attack: never re-act forever */
  }
  return true;
}

/* FUN_521d_5b66 for a hull. */
void ai_euro_act_ship_dos(ColonizeTurnContext* ctx, ColonizeUnit* u, int nation_id) {
  const int id = u->id;
  /* No Europe-park arm: the wave pass never acts a hull at x >= 128 (13b0's
   * signed +0x3144 test, ai_euro.c), so a dock / lane hull never gets here. */
  if (ai_euro_improved_frigate_guard(ctx, u, nation_id)) {
    return;
  }
  const int fresh = u->moves >= units_max_mp(ctx->units, id);
  int run_20e6 = 1;
  if (!fresh && u->orders == AI_EURO_ACT_GOAL) {
    Ai20e6Unit s;
    ai_euro_20e6_prologue(ctx, u, nation_id, &s);
    run_20e6 = (s.flags & 1) && ai_euro_20e6_adjacent_foreign_09dc(ctx, u->x, u->y, nation_id); /* FUN_1000_8b74 */
    if (run_20e6 && u->col1_ai_plan == AI_EURO_PLAN_EUROPE_BOUND && nation_id >= 0 &&
        nation_id < 4) {
      ai_euro_s_9456[nation_id]--; /* OVL14 0x5b6d-0x5bc8, raw 90573-90576 (#1626) */
    }
  }
  if (run_20e6 && ai_euro_20e6_ship_dos(ctx, u, nation_id)) {
    return;
  }
  u = units_get(ctx->units, id);
  /* FUN_521d_5b66 5bda..5c0e (overlay asm 139925): dispatch the
   * resulting order even when unloading exhausted MP. An arrived step
   * still clears its order and facing through FUN_479b_0972 (#530). */
  if (!u || !u->active) {
    return;
  }
  if (u->orders == AI_EURO_ACT_GOAL || u->orders == AI_EURO_ACT_STEP) {
    ai_euro_goal_walk_479b(ctx, u);
  } else {
    u->moves = 0; /* FUN_1000_8b24 */
  }
}
