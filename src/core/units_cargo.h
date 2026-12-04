#ifndef COLONIZE_UNITS_CARGO_H
#define COLONIZE_UNITS_CARGO_H

#include "core/units.h"
#include "core/world.h"

/* Holds, passengers, treasure, boarding: split out of units.h for navigability. */

/*
 * FUN_65dd_0004 thin transcription: Scout on rumour tile clears it via
 * map_clear_rumour, then rolls one of the manual-documented outcomes
 * (nothing / small treasure / chief's gift / burial mounds / trespass anger
 * / survivors join / Fountain of Youth / vanish / Cibola). de Soto (FF 7)
 * restricts the draw to the non-hostile subset (always positive) plus its
 * own reveal-radius bonus. europe/human_nation are optional (NULL/-1 to
 * skip the Fountain-of-Youth Europe-dock sync — AI nations have none).
 */
/* DS:0x1dc6 (rumours explored) / DS:0x1dc7 (Cibola count): RTST carry. */
void units_lcr_counters_export(uint8_t out[2]);
void units_lcr_counters_import(const uint8_t in[2]);
bool units_resolve_lcr_rumour_w(
  const ColonizeWorld* w,
  int unit_id,
  int human_nation
);

/*
 * FUN_65dd_0004 case 4 split (port_bugs.md #956): the burial-mounds payout block
 * (103653-103715) and the @LOSTCITY4 Search / Stay-clear CHOICE that gates it
 * (65dd:04eb `local_3c`). The resolver is what DOS runs on row 1; the apply
 * hook consumes the popup result (row 2 / Esc = nothing rolled at all).
 */
void units_lcr_burial_resolve_w(
  const ColonizeWorld* w,
  int nation,
  int human_nation,
  int x,
  int y,
  int skill,
  int gate
);
bool units_lcr_burial_apply_popup_w(
  const ColonizeWorld* w,
  AiPopupState* popups,
  int human_nation
);


/*
 * Spawn a Treasure Train at (x,y) for nation_id, value stored DOS-style in
 * the `profession` byte (DOS unit +0x315b) as gold/100.
 * Cite: Colonization.pdf Treasure Trains; NAMES "Treasure"; decomp
 * FUN_5fef_31ea post-win native fallout (callers supply gold — no invented
 * rate here). Uses allow_stack (conquest tile may hold the winner).
 * Returns unit id, or -1.
 */
int units_spawn_treasure_train(
  ColonizeUnitPool* pool,
  int x,
  int y,
  int nation_id,
  int gold
);

/*
 * FUN_3844_0004 (raw 58268) EOT tick — port_bugs.md #725. A lone Indian Convert
 * (@UNIT type 0 + @JOB 27) standing in the open, with no settlement on its
 * tile and nothing else in its stack, ages unit +0x16 (col1_counter16) and is
 * removed once that byte exceeds 8. Returns the number removed; the caller
 * raises @DEADCONVERTS (tag 0xee2, mode 4) once per removal when the owner is
 * human-controlled. Nothing here touches Treasure trains — no DOS site expires
 * one.
 */
int units_tick_convert_outside_colony(
  ColonizeUnitPool* pool,
  const ColonizeWorldMap* map,
  int nation_id
);

/*
 * FUN_3844_00f2 ship-build ready: Col1 types 0x0d..0x12 with +0x3148 bit7
 * (OpenCol col1_flags15 bit7; same bit as ship_damaged for Frigate 0x0b —
 * construction gate excludes 0x0b). +1 col1_counter16 (+2 on any colony tile);
 * threshold = type.defense (DOS 0x5235 = NAMES @UNIT combat).
 * Clears bit7 on complete; human status line; *want_europe_open=1 if finished
 * off-colony. Returns ships completed. Cite: nation_eot_ship_spawn.md §A.
 */
int units_tick_ship_build_ready(
  ColonizeUnitPool* pool,
  const ColonizeColonyPool* colonies,
  int nation_id,
  int human_nation,
  char* status,
  size_t status_size,
  int* want_europe_open
);

/*
 * Drydock repair: clear combat-damage bit7 for finished ships on own Drydock
 * colony. Construction (col1_counter16 < defense thresh) stays on ship-build tick.
 * Returns ships repaired. ai_popups/messages optional — human repair emits @REFIT.
 * Walks the slots high to low (FUN_3844_00f2); out_ids (optional) gets the
 * repaired unit ids in that order.
 * Cite: building_production.md; combat.md fort bit7.
 */
int units_tick_drydock_repair(
  ColonizeUnitPool* pool,
  const ColonizeColonyPool* colonies,
  int nation_id,
  int human_nation,
  char* status,
  size_t status_size,
  AiPopupState* ai_popups,
  const ColonizeMsgCatalog* messages,
  int* out_ids,
  int out_max
);
/* The @REFIT popup for a repaired ship (colony name on a colony tile, else the
 * nation's harbour). No-op without ai_popups. */
void units_refit_popup(
  const ColonizeUnitPool* pool,
  const ColonizeColonyPool* colonies,
  int unit_id,
  AiPopupState* ai_popups,
  const ColonizeMsgCatalog* messages
);

/*
 * FUN_5fef_1908 Crown share % for the King's Galleon transport offer:
 * Cortes (FF 10) → current tax rate; otherwise max((difficulty+10)*5, 2*tax);
 * both capped at 90. DS strings "KINGGALLEON"+"3"/"2" at 0x1bed/0x1bf9/0x1bfb.
 */
int units_king_galleon_share_pct(const ColonizeCol1Save* col1, int nation_id);

/*
 * Gold a Treasure unit is worth: DOS-LITERAL `*(byte *)(unit + 0x315b) * 100`
 * — COL1 record +0x17 (`profession`), written by every spawn site as gold/100
 * (FUN_65dd_0004 raw 103543/103686, FUN_5fef_31ea raw 101489) and read that
 * way by FUN_48d3_06ba raw 77986 and FUN_521d_20e6. There is only this one
 * representation (port_bugs.md #736 retired the port's LE16 hold mirror).
 */
int units_treasure_value_gold(const ColonizeUnit* treasure);

/*
 * FUN_521d_20e6 treasure act band, first arm: an AI Treasure standing in an
 * own colony (DOS iStack_2e == 0 — the caller owns that gate) credits its full
 * face value to the nation treasury (nation +0x2a, no Crown cut, no Cortes or
 * galleon term), fires GAME.TXT @LOOTFOREIGN (DOS popup id 0x1786) while
 * DS:0x5382 bit0 (WoI) is clear, and is then destroyed (LAB_0047b9).
 * Returns the gold credited; the unit is despawned either way, as in DOS.
 * crown_pct is 0 in DOS; an improved nation passes the King's galleon cut
 * (units_king_galleon_share_pct, #1984), which is withheld as for a human.
 */
int units_ai_treasure_cash_in_colony(
  ColonizeUnitPool* pool,
  ColonizeCol1Save* col1,
  int nation_id,
  int treasure_id,
  int crown_pct,
  AiPopupState* popups,
  const ColonizeMsgCatalog* game_txt
);

/*
 * FUN_465b_0000 raw 75800-75815 (the only trigger) + FUN_5fef_1908 body, for
 * the single Treasure that just completed a move onto a Euro colony tile.
 * Human nation only (DOS gates on DS:0x543f == 0). Gates, in DOS order: the
 * colony is the nation's own, the nation owns a Galleon and lacks Cortes
 * pre-WoI -> no offer, colony record +0x1c & 0x40 COASTAL. WoI declared ->
 * cash full value at once (@CASHTREASURE); else enqueue the @KINGGALLEON3
 * (Cortes) / @KINGGALLEON2 CHOICE with payload = treasure unit id and the
 * apply step below does the cash. Returns 1 when offered/cashed, else 0.
 * There is no end-of-turn sweep in DOS: a parked or refused Treasure is
 * asked again only when it moves in again.
 */
int units_king_galleon_offer_for_unit_w(
  const ColonizeWorld* w,
  int nation_id,
  int treasure_id,
  AiPopupState* popups,
  const ColonizeMsgCatalog* game_txt
);

/*
 * Apply the pending AI_POPUP_TAG_KING_GALLEON result: choice 1 → Crown share
 * to nation.royal_money (DOS nation+0x22), remainder to gold, @LOOTCASH
 * notify, Treasure despawned. Refuse/cancel → Treasure stays. Returns true
 * when the result was for this tag (consumed).
 */
/*
 * Fountain of Youth (FUN_65dd_0004 case 1): DOS runs the Recruit picker
 * FUN_38fd_4884(1,0) eight times — free passage, player picks among the 3
 * pool slots each time. Enqueue one @RECRUIT CHOICE (payload = picks left);
 * the apply hook recruits the chosen slot and chains the next pick.
 */
void units_fountain_youth_enqueue_pick(
  EuropeScreen* europe, AiPopupState* popups, const ColonizeMsgCatalog* game_txt, int human,
  int remaining
);
/*
 * 5e52 Brewster branch → FUN_38fd_4884(0,1): @RECRUITCHOOSE with the 3 pool
 * names (%COUNTRY = nation, %STRING0 = Europe), passage 0. Apply moves the
 * chosen pool entry to the docks, zeroes crosses and mirrors it as the
 * Europe-map unit; cancel leaves everything (DOS re-asks next turn).
 */
void units_brewster_enqueue_pick(
  EuropeScreen* europe, AiPopupState* popups, const ColonizeMsgCatalog* game_txt, int human
);
/* The `_ex` forms carry the game rng into the 4884 tail's pool refill, whose
 * `46d4` tier rolls DOS takes off the shared stream (w->rng NULL = fixture
 * shorthand). Smell audit 2026-09-10 G5. */
bool units_brewster_apply_popup_ex_w(
  const ColonizeWorld* w,
  AiPopupState* popups
);
/* The 4884 apply for pool `slot`, without a popup (headless: the idle
 * player's Space takes the first option). */
bool units_brewster_apply_slot_w(const ColonizeWorld* w, int human, int slot);
bool units_fountain_youth_apply_popup(
  EuropeScreen* europe, AiPopupState* popups, const ColonizeMsgCatalog* game_txt
);
bool units_fountain_youth_apply_popup_ex(
  EuropeScreen* europe,
  AiPopupState* popups,
  const ColonizeMsgCatalog* game_txt,
  ColonizeDosRng* rng,
  ColonizeUnitPool* units
);
bool units_king_galleon_apply_popup_w(
  const ColonizeWorld* w,
  AiPopupState* popups,
  const ColonizeMsgCatalog* game_txt
);

/*
 * COL1 empty-hold sentinel (DOS FUN_15eb_30b8 / 317c): a hold counts as loaded
 * only when 0 < amount < 255. Returns the amount, or 0 for an empty hold.
 */
int units_hold_amount(const ColonizeUnitPool* pool, int unit_id, int hold);
/* FUN_15eb_317c: remove goods hold `slot`, compact the rest down. */
int units_remove_goods_slot(ColonizeUnit* unit, int slot);
/* DS:0x8dc4: the amount the last hold removal took (FUN_15eb_317c writes it
 * on every removal; never saved, 0 at program start). The 5d04 departing-ship
 * buy gate reads it stale across ships and nations (raw 93041-93046). */
extern int units_last_hold_amount;
/*
 * Goods holds in use = DOS unit +0x3150. GOODS only: boarding parks passengers
 * off-map (FUN_1427_10be) and never bumps the byte, so a troop-laden ship
 * counts as empty here (combat_strength.c FUN_157e_004a peel, viceroy
 * 8957-8959; units.c FUN_5bfb_312e evasion peel, viceroy 98448).
 */
int units_holds_used(const ColonizeUnitPool* pool, int unit_id);
/*
 * Two-pass DOS FUN_15eb_30b8 goods packing on a raw hold pair: top up matching
 * partial holds to 100, then append into free slots (at most max_new_slots of
 * them; pass n_holds for "unbounded"). Returns the amount actually packed.
 */
int goods_pack_into_holds(
  int* hold_types,
  int* hold_amounts,
  int n_holds,
  int cargo_type,
  int amount,
  int max_new_slots
);

/*
 * Dump first non-empty commodity hold overboard (ORDERS Dump Cargo Overboard).
 * Transport only. Returns amount dumped (0 if none/invalid).
 */
int units_dump_cargo_overboard(
  ColonizeUnitPool* pool,
  int unit_id,
  int* out_cargo_type,
  int* out_amount
);

/* Board a land unit onto an adjacent ship. Returns false if capacity/adjacency fails. */
bool units_board(ColonizeUnitPool* pool, int land_unit_id, int ship_id);
/* FUN_465b_0000 raw 75711-75722 after a 465b board: wake a sentried receiving
 * ship; keep the focus on it only if FUN_1427_1330 passes (`handed` = the
 * mover had the focus before units_board). */
void units_465b_board_wake_focus(
  ColonizeUnitPool* pool, int land_unit_id, int ship_id, bool handed
);
/* Board without adjacency check (COL1 import; passenger already stacked on ship tile). */
bool units_board_stacked(ColonizeUnitPool* pool, int land_unit_id, int ship_id);
/*
 * Same, but with no capacity gate: restoring a saved manifest (COL1 load /
 * pre-capture ocean-orphan repair). See units_cargo.c for why a DOS-legit
 * ship can carry more than the boarding gate would pass.
 */
bool units_board_stacked_restore(ColonizeUnitPool* pool, int land_unit_id, int ship_id);
/* A rider leaves its hull's manifest where it stands (DOS has no "aboard":
 * the unit just stays in the tile chain). */
bool units_unboard(ColonizeUnitPool* pool, int unit_id);
/*
 * Own ship on (x,y) with room for `need_space` holds, or -1.
 * Cite: FUN_4720_0006 / 015c land→ocean embark probe; the room test is
 * FUN_4720_00e0's `param_2 <= room` (raw 74637-74644).
 * need_space = the boarding unit's @UNIT size column (DS:0x5238) — 1 for a
 * plain land unit, 6 for a Treasure (which is why only a Galleon-sized hold
 * takes one; DOS has no type-name rule). Values < 1 are treated as 1.
 */
int units_find_boardable_ship(
  const ColonizeUnitPool* pool, int x, int y, int nation_id, int need_space
);
/*
 * Departure pickup (DOS ship-switch bug, docs/dos_bugs.md DB-109): one
 * first-come-first-served sweep boarding sentried land units on (x,y) AND
 * passengers riding other own ships still on (x,y), until the departing ship
 * is full; with mods.h MOD_RIDERS_KEEP_SHIP (never under dos_buggy_behavior)
 * other ships' passengers stay. Each rider is charged its @UNIT size column,
 * so a Treasure only transfers to a hull with six free holds. A Trade Route
 * hull leaving a settlement or its Europe slot (236+n) takes nothing (map:
 * settlement test; NULL = none); elsewhere, the Europe lanes included, DOS
 * mode, the other hulls there pick first and it takes anything only if a
 * unit is left over. Returns units taken.
 */
int units_ship_departure_pickup(
  ColonizeUnitPool* pool, const ColonizeWorldMap* map, int ship_id, int x, int y
);
/*
 * DOS FUN_48d3_064e for hulls already placed on the map (the human's Europe
 * arrivals, rebuilt from their lane slots): ships[0..n) arrived together, in
 * 224+n lane chain order. They go back to the lane tile (lane_x, lane_y);
 * then each hull in order runs units_ship_departure_pickup there and returns,
 * with what it took, to the tile it was placed on. DOS mode only (no-op with
 * MOD_RIDERS_KEEP_SHIP on); fewer than two hulls change nothing.
 */
void units_lane_arrivals_pickup(
  ColonizeUnitPool* pool, const ColonizeWorldMap* map, const int* ships, int n, int lane_x,
  int lane_y
);
/* Unload oldest passenger from ship onto dest (must be enterable land). */
bool units_unload_w(
  const ColonizeWorld* w,
  int ship_id,
  int dest_x,
  int dest_y
);
/* Awake passenger steps onto an adjacent own ship with room (FUN_4720_015c).
 * False = not that case or refused (a lost MP roll still spends the
 * passenger, as in FUN_465b_0000, and leaves COLONIZE_ENTER_NO_MP). */
bool units_transfer_passenger_w(
  const ColonizeWorld* w,
  int ship_id,
  int pax_id,
  int dest_x,
  int dest_y
);
/* Unload a specific passenger onto dest; charges dest terrain MP (no gift). */
bool units_unload_passenger_w(
  const ColonizeWorld* w,
  int ship_id,
  int pax_id,
  int dest_x,
  int dest_y
);
/*
 * DOS FUN_4720_015c landfall eligibility: the passenger's spent byte must be
 * BELOW its max MP. An aboard sentry parked at moves 0 still qualifies
 * (DOS spent == 0); one that burnt its allotment this turn (mp_spent_turn)
 * does not — it stays on the ship (port_bugs.md #423).
 */
bool units_cargo_can_landfall(const ColonizeUnitPool* pool, int unit_id);
/*
 * Landfall passenger pick (FUN_4720_015c): re-runs the hull's FUN_1427_10be
 * pickup (sentries its riders), then the first eligible rider. −1 = nobody
 * may land this turn (DOS then refuses the move outright instead of raising
 * @LANDFALL).
 */
int units_first_landfall_cargo(ColonizeUnitPool* pool, int ship_id);
/* @LANDFALL "Make Landfall": wake every land unit on the ship's tile (FUN_4720_049e). */
void units_landfall_wake_tile(ColonizeUnitPool* pool, int ship_id);
/* DOS FUN_48d3_03d0 dock hop: sink the hull, then put its passengers on the
 * Europe dock tile, nearest first, each under the last. */
void units_lane_dock_arrival(ColonizeUnitPool* pool, int ship_id);
/*
 * Colony dock: remove all passengers from the ship onto (x,y), clear sentry.
 * Does not change ship position. Returns number disembarked.
 */
int units_disembark_all(
  ColonizeUnitPool* pool,
  int ship_id,
  int x,
  int y
);

/* Collect on-map units at tile plus cargo of ships there (for stack popup). */
/* 1024 covers the stack picker on a SCREEN_MAX (1920x1200) screen: 72 rows of
 * 10 + 1000 / 16, in as many columns as fit across. */
#define UNITS_TILE_STACK_MAX 1024
int units_collect_tile_stack(
  const ColonizeUnitPool* pool,
  int x,
  int y,
  int nation_id,
  int* out_ids,
  int out_max
);

int units_ship_capacity(const ColonizeUnitPool* pool, int ship_id);

/* Passenger slots left: capacity − Σ @UNIT size of the riders − holds
 * occupied by goods (goods share the slots passengers ride in).
 * DOS-LITERAL FUN_4720_00e0, raw 74628-74665. */
int units_ship_free_passenger_slots(const ColonizeUnitPool* pool, int ship_id);

/* A sentried own land unit on the ship's tile that fits its free room: DOS
 * Disband refuses such a ship (FUN_1427_10be gather, port_bugs.md #1168). */
bool units_ship_has_sentry_boarder(const ColonizeUnitPool* pool, int ship_id);

/* Ships and wagon trains that can carry commodity holds. */
bool units_is_transport(const ColonizeUnitPool* pool, int unit_id);
/* Number of commodity hold slots (from @UNIT cargo field). */
int units_goods_hold_count(const ColonizeUnitPool* pool, int unit_id);
/*
 * Add goods into an empty hold (or stack into a matching partial hold).
 * amount is clamped to remaining room (max 100 per hold). Returns amount loaded.
 */
int units_load_goods(ColonizeUnitPool* pool, int unit_id, int cargo_type, int amount);
/* FUN_1cf8_000a: DOS's ascending sort of n unsigned words `k`, permuting `order`
 * alongside (equal keys keep their order). */
void units_dos_sort_1cf8(uint16_t* k, int* order, int n);
/*
 * Remove goods from one hold index and shift later holds down (FUN_15eb_317c).
 * Writes type/amount unloaded (optional outs).
 * Returns amount unloaded (0 if empty/invalid).
 */
int units_unload_goods_hold(
  ColonizeUnitPool* pool,
  int unit_id,
  int hold_index,
  int* out_cargo_type,
  int* out_amount
);
/* First non-empty goods hold index, or -1. */
int units_first_goods_hold(const ColonizeUnitPool* pool, int unit_id);
/* Same walk, the passengers' @JOB professions (unset entries = -1) — the
 * companion array europe_harbor_push_ex / europe_enqueue_expected want so a
 * transferred passenger keeps its profession label. */
int units_export_cargo_professions(
  const ColonizeUnitPool* pool,
  int ship_id,
  int* out_profs,
  int out_max
);
/*
 * Despawn ship and all passengers; fills passenger type list and optional
 * commodity hold arrays for Europe harbor transfer.
 */
bool units_despawn_ship_with_cargo(
  ColonizeUnitPool* pool,
  int ship_id,
  int* out_type_index,
  char* out_name,
  size_t out_name_size,
  int* out_cargo_types,
  int* out_cargo_count,
  int cargo_max,
  int* out_hold_goods_type,
  int* out_hold_goods_amount,
  int hold_max
);
/* Spawn ship at (x,y); recreate passengers and optional commodity holds. */
int units_spawn_ship_with_cargo(
  ColonizeUnitPool* pool,
  int ship_type_index,
  int x,
  int y,
  const int* cargo_types,
  int cargo_count,
  const int* hold_goods_type,
  const int* hold_goods_amount
);
/* Transfer already-counted Europe lane units into the runtime pool. */
int units_transfer_ship_from_europe(
  ColonizeUnitPool* pool, int ship_type_index, int x, int y, const int* cargo_types,
  int cargo_count, const int* hold_goods_type, const int* hold_goods_amount
);

#endif
