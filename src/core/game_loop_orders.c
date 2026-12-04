#include "core/internal.h"
#include "core/game_loop.h"

/*
 * Split out of game_loop.c (2026-09-23) — code moved verbatim.
 *
 * Sections:
 *  - Unit selection & movement dispatch
 *  - Foreign-colony trade (FUN_5f7a_020e)
 *  - Port-only unit group (Shift-pick in the tile stack picker)
 *
 * Cross-file seams are declared in core/game_loop_internal.h.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/resource.h>
#endif

#include "core/assets.h"
#include "core/ai.h"
#include "core/ai_euro.h"
#include "core/ai_contact.h"
#include "core/ai_diplo.h"
#include "core/ai_goals.h"
#include "core/ai_king.h"
#include "core/ai_popup.h"
#include "core/cheat_list_dialog.h"
#include "core/col1_bridge.h"
#include "core/col1_save.h"
#include "core/colony.h"
#include "core/colony_production.h"
#include "core/colony_screen.h"
#include "core/colony_yield.h"
#include "core/combat_strength.h"
#include "core/debug_atlas.h"
#include "core/closing.h"
#include "core/opening.h"
#include "core/declaration.h"
#include "core/dos_rng.h"
#include "core/europe.h"
#include "core/fb.h"
#include "core/font_file.h"
#include "core/font.h"
#include "core/founding_fathers.h"
#include "core/howmuch_dialog.h"
#include "core/map.h"
#include "core/map_gen.h"
#include "core/map_menu.h"
#include "core/map_panel.h"
#include "core/name_entry_dialog.h"
#include "core/new_game.h"
#include "core/options_dialog.h"
#include "core/pedia.h"
#include "core/pik.h"
#include "core/pick_music.h"
#include "core/popup.h"
#include "core/popup_msg.h"
#include "core/reports.h"
#include "core/reports_names.h"
#include "core/save_load_dialog.h"
#include "core/savegame.h"
#include "core/settings.h"
#include "core/sound.h"
#include "core/ss.h"
#include "core/strutil.h"
#include "core/trade_screen.h"
#include "core/turn.h"
#include "core/ui_button.h"
#include "core/ui_colors.h"
#include "core/ui_drag.h"
#include "core/unit_chrome.h"
#include "core/unit_stack.h"
#include "core/units.h"
#include "core/woodcut.h"
#include "core/combat_analysis.h"
#include "core/version.h"
#include "platform/diagnostics.h"

#include "core/game_dialogs.h"
#include "core/game_loop_internal.h"

/* ===================== Unit selection & movement dispatch (game_set_view_center .. game_key_move_delta) ===================== */


void game_set_view_center(ColonizeGameState* game, int x, int y) {
  if (!game) {
    return;
  }
  game->map_view_x = x;
  game->map_view_y = y;
}

void game_do_end_turn(ColonizeGameState* game);
void game_center_on_selected_unit(ColonizeGameState* game);
void game_after_unit_action(ColonizeGameState* game);
void game_after_unit_step(ColonizeGameState* game);
bool game_units_pending_orders(const ColonizeGameState* game);
bool game_select_next_unit_awaiting_orders(ColonizeGameState* game);

/* Tile-select mode: clear unit selection, place blinking cursor, center view. */
void game_select_tile(ColonizeGameState* game, int x, int y) {
  if (!game) {
    return;
  }
  if (game->units_ok) {
    /* A live selection here means the player moved on since any despawn
     * step-back: it no longer applies. With no live selection (the unit just
     * died / joined) the step-back stays for the next scan. */
    if (units_get_const(&game->units, game->units.selected_id)) {
      game->units.rotation_retest_id = -1;
    }
    game->units.selected_id = -1;
  }
  /* FUN_1984_00e8 (raw 13886-13896) writes 0x8540/0x853e only when
   * FUN_137f_000a accepts the tile; DOS never clamps (#1582). */
  if (!game->world_map_ok || map_coords_inset(&game->world_map, x, y)) {
    game->map_cursor_x = x;
    game->map_cursor_y = y;
  }
  game_set_view_center(game, game->map_cursor_x, game->map_cursor_y);
  game->view_pieces_mode = true;
}

/*
 * FUN_2b5a_0902 (raw 42112) sets 0x5390 = 1 and leaves 0x5392 on the active
 * unit, so the next FUN_2b5a_0e52 re-tests that unit first (FUN_281f_07f4 ->
 * FUN_1427_1410, raw 42291) and only then scans on from it (FUN_1427_14a0).
 * The port's View mode clears selected_id, so the unit rides in
 * rotation_retest_id, which turn_select_next_unit tests first.
 */
void game_enter_view_pieces(ColonizeGameState* game, int x, int y) {
  const int left = game && game->units_ok &&
                       units_get_const(&game->units, game->units.selected_id)
                     ? game->units.selected_id
                     : -1;
  game_select_tile(game, x, y);
  if (left > 0) {
    game->units.rotation_retest_id = left;
  }
}

/*
 * V / VIEW "View Pieces": FUN_2b5a_0902 (raw 42105-42141) only sets 0x5390 and redraws the
 * unit tile; the viewport stays put (DOSBox 2026-11-10: V with the active unit off-centre left
 * 0x8328/0x832e and 0x17c/0x17e unchanged, #1755). The clicks do recentre (right-click in Move
 * mode and a View-mode click both moved the centre to the tile), and Find Colony recentres
 * through FUN_281f_0e08 -> FUN_1984_029e, so those keep game_enter_view_pieces.
 */
void game_enter_view_pieces_in_place(ColonizeGameState* game, int x, int y) {
  if (!game) {
    return;
  }
  const int vx = game->map_view_x;
  const int vy = game->map_view_y;
  game_enter_view_pieces(game, x, y);
  game->map_view_x = vx;
  game->map_view_y = vy;
}

/* On-map, or awake passenger (orders cleared) with moves remaining. */
bool game_unit_selectable(const ColonizeGameState* game, const ColonizeUnit* u) {
  if (!game || !u || !u->active || u->nation_id != game->human_nation || u->moves <= 0) {
    return false;
  }
  if (game->col1_ok && col1_all_ai_fixed_nation(&game->col1) >= 0) {
    return false; /* no power at the controls: the AI owns every unit */
  }
  if (units_is_on_map(u)) {
    return true;
  }
  return u->aboard_ship_id >= 0 && u->orders != UNITS_ORDER_SENTRY;
}

/* Select a human unit that still has moves; otherwise select the tile under it. */
void game_select_unit(ColonizeGameState* game, int unit_id) {
  if (!game || !game->units_ok) {
    return;
  }
  const ColonizeUnit* u = units_get_const(&game->units, unit_id);
  if (!u || !u->active) {
    return;
  }
  if (!game_unit_selectable(game, u)) {
    game_select_tile(game, u->x, u->y);
    return;
  }
  game->units.selected_id = unit_id;
  game->view_pieces_mode = false;
  game->map_cursor_x = u->x;
  game->map_cursor_y = u->y;
  /* A player pick (map click, Enter, the stack picker) leaves the view where
   * it was: FUN_2b5a_1b5a (raw 42779) activates the unit through
   * FUN_281f_086c = FUN_1427_08ea, which runs only the FUN_1984_02fc margin
   * test (raw 7843-7863), so a unit off screen or within 2 tiles of a
   * scrollable edge still recentres. The game's own next-unit hand-offs
   * centre through game_center_on_selected_unit. */
  game_camera_edge_center(game, u->x, u->y);
  /* FUN_2b5a_0e52: selecting a piece re-reveals around it (281f_07a0). */
  game_reveal_sight_for_unit(game, u);
  /* units_display_name names the unit purely from its @UNIT row / equipment
   * (port_bugs.md #591) — it does NOT fold profession into the label, so a
   * toolless Pioneer-professioned Colonist still reads "Colonists" here.
   * The Naval report's passenger column deliberately reads the profession
   * instead (port_bugs.md #605), which is a separate, port-side extension. */
  /* FUN_2b5a_0e52 raw 42330-42332: the piece-selected tutorial hint chain
   * FUN_2b5a_0070 (@TUTORIAL1 ... @TUTORIAL19, port_bugs.md #730). */
  game_tutorial_piece_selected(game, unit_id);
}

static bool game_friendly_colony_at(const ColonizeGameState* game, int x, int y) {
  if (!game) {
    return false;
  }
  const int cid = colonies_id_at(&game->colonies, x, y);
  const ColonizeColony* col = colonies_get(&game->colonies, cid);
  return col && col->active && col->nation_id == game->human_nation;
}

/*
 * A failed units_enter_probe/units_try_move reason that DOS shows as a real
 * blocking dialog (not just a status-bar line): @CANNOTATTACK / @SHIPCOMBAT
 * (BOUNCE_FOREIGN, split by the mover's own domain — land vs sea, since the
 * port folds both DOS gates into one reason), @SHIPLAKE (LAKE_BLOCKED) and
 * @LANDFIRST (LANDFIRST). Anything else is refused silently.
 */
static void game_report_enter_reason(
  ColonizeGameState* game, int sid, ColonizeEnterReason reason
) {
  if (!game) {
    return;
  }
  const char* section = NULL;
  const char* fallback = NULL;
  if (reason == COLONIZE_ENTER_BOUNCE_FOREIGN) {
    if (units_is_sea(&game->units, sid)) {
      section = "SHIPCOMBAT";
      fallback = "";
    } else {
      section = "CANNOTATTACK";
      fallback = "";
    }
  } else if (reason == COLONIZE_ENTER_LAKE_BLOCKED) {
    section = "SHIPLAKE";
    fallback = "";
  } else if (reason == COLONIZE_ENTER_LANDFIRST) {
    section = "LANDFIRST";
    fallback = "";
  }
  if (section) {
    char body[AI_POPUP_BODY_LEN];
    popup_msg_fill(&game->messages, section, NULL, fallback, body, sizeof(body));
    ai_popup_enqueue_ok(&game->ai_popups, AI_POPUP_TAG_INFO, NULL, body);
  }
}

/*
 * Commit an eastward in-lane sea step the enter probe refuses with
 * BLOCKED_HS_SAIL (the DOS reason-5 "No, remain in these waters" tail at
 * FUN_4720_049e 0xff5c commits the move). The probe passes movers whose
 * order byte reads as a sail intent (0x314c 2/3), so borrow GOTO orders for
 * the one units_try_move call and restore the unit's real order after.
 */
bool game_commit_sea_lane_step(ColonizeGameState* game, int sid, int dest_x, int dest_y) {
  ColonizeUnit* u = units_get(&game->units, sid);
  if (!u) {
    return false;
  }
  const int prev_orders = u->orders;
  const int prev_gx = u->goto_x;
  const int prev_gy = u->goto_y;
  u->orders = UNITS_ORDER_GOTO;
  u->goto_x = dest_x;
  u->goto_y = dest_y;
  const ColonizeWorld w = game_world(game);
  const bool ok = units_try_move_w(&w, sid, dest_x, dest_y);
  u = units_get(&game->units, sid);
  if (u) {
    u->orders = prev_orders;
    u->goto_x = prev_gx;
    u->goto_y = prev_gy;
  }
  return ok;
}

/*
 * Move selected unit to dest: ship landfall unload, colony dock disembark,
 * awake passenger walking ashore, or normal try_move.
 */
#include "core/game_loop_internal.h" /* GameMoveStep */

/*
 * game_try_unit_move stages, in DOS order: each returns a GameMoveStep the
 * dispatcher honours (CONTINUE = the stage did not claim the move).
 */

/* Awake passenger aboard a ship stepping onto adjacent land. */
COLONIZE_INTERNAL GameMoveStep game_move_passenger_unload(
  ColonizeGameState* game, ColonizeUnit* selected, int sid, int dest_x, int dest_y
) {
  /* Awake passenger: walk onto adjacent land → unload. */
  if (selected->aboard_ship_id >= 0) {
    if (selected->orders == UNITS_ORDER_SENTRY) {
      return GAME_MOVE_RETURN_FALSE;
    }
    const int ship_id = selected->aboard_ship_id;
    const ColonizeWorld w = game_world(game);
    /* Onto an adjacent own ship with room (FUN_4720_015c raw 75988-75995):
     * the same 465b step as walking aboard from shore, and the same focus
     * hand-off to the receiving ship (game_move_land_unit's board arm). */
    if (units_transfer_passenger_w(&w, ship_id, sid, dest_x, dest_y)) {
      const int to_id = game->units.selected_id;
      game_after_unit_step(game);
      const ColonizeUnit* to = units_get_const(&game->units, to_id);
      if (to && to->active && units_is_on_map(to) && to->moves > 0 &&
          game->units.selected_id == to_id) {
        game_camera_edge_center(game, to->x, to->y);
      }
      return GAME_MOVE_RETURN_TRUE;
    }
    /* A lost MP roll already spent the passenger: report it, no unload probe. */
    if (units_last_enter_reason() == COLONIZE_ENTER_NO_MP) {
      game_report_enter_reason(game, sid, COLONIZE_ENTER_NO_MP);
      return GAME_MOVE_RETURN_FALSE;
    }
    /* FUN_465b_0000 raw 75764: the landfall reads 075e before its arrival stamp. */
    const bool rumour = game->world_map_ok && map_tile_has_rumour(&game->world_map, dest_x, dest_y);
    if (!units_unload_passenger_w(&w, ship_id, sid, dest_x, dest_y)) {
      /*
       * port_bugs.md #721: DOS FUN_4720_015c reason 9 (viceroy_unpacked_2.c raw
       * 74720-74728) is a BLOCKING dialog, not a status line — the
       * FUN_4720_049e jump table at 4720:060a maps it to `push 0x1429` =
       * @LANDFIRST ("Land units cannot enter an enemy occupied square from on
       * board a ship."). The probe inside units_unload_passenger_w already
       * raises COLONIZE_ENTER_LANDFIRST; route it through the shared reporter
       * the way every other refused step does.
       */
      game_report_enter_reason(game, sid, units_last_enter_reason());
      return GAME_MOVE_RETURN_FALSE;
    }
    game->units.selected_id = sid;
    g_units_rumour_step_id = rumour ? sid : -1;
    game_after_unit_step(game);
    return GAME_MOVE_RETURN_TRUE;
  }
  return GAME_MOVE_CONTINUE;
}

/* Ship moves: water steps, colony docking, Europe lanes and naval combat. */
COLONIZE_INTERNAL GameMoveStep game_move_sea_unit(
  ColonizeGameState* game, ColonizeUnit* selected, int sid, int dest_x, int dest_y
) {
  if (units_is_sea(&game->units, sid)) {
    const bool dest_water = map_tile_is_water(&game->world_map, dest_x, dest_y);
    const bool dest_land = map_tile_is_land(&game->world_map, dest_x, dest_y);
    /*
     * DOS 4720 reason 4 (port_bugs.md #717): a ship pushed off the east/west rim
     * runs reason 5's own UI body (jump table 4720:060a entries 3 and 4 are
     * the same 0x3FEA6), so it is the SAME @SAILHOME / @EUROPENOTLEAVE
     * question. Only the tail differs (0x3FEEA `cmp [0x9e4e],4` → abort at
     * 0xfff2): "No" must not commit the step. game_commit_sea_lane_step
     * re-probes and the off-map destination refuses it, which is exactly
     * that abort — so the shared handler below needs no reason split.
     */
    const ColonizeWorld w = game_world(game);
    const bool edge_sail =
      !dest_water && !dest_land &&
      units_enter_probe_w(&w, selected->type_index, dest_x, dest_y, sid) == COLONIZE_ENTER_EDGE_SAIL;
    /*
     * DOS 4720 reason 5 (FUN_4720_049e case 4, asm 0x3FEA6): an eastward
     * step deeper into the sea lane without a sail order is NOT a hard deny
     * — it asks @SAILHOME ("Shall we sail for Europe?"). Yes → sail; No →
     * the step commits and the ship remains in these waters (sea lanes are
     * fully traversable, port_bugs.md). During the WoI, @EUROPENOTLEAVE info
     * fires instead and the step still commits (DS:0x5382 bit0 gate).
     */
    if (edge_sail ||
        (dest_water &&
        units_enter_probe_w(&w, selected->type_index, dest_x, dest_y, sid) == COLONIZE_ENTER_BLOCKED_HS_SAIL)) {
      /* port_bugs.md #870 / FUN_479b raw 76477-76484: a crown Man-O-War on the
       * crown's own turn is exempt from the WoI gate and sails as usual. */
      if (game->col1_ok && game->col1.head.game_options.woi &&
          !game_ship_woi_europe_exempt(game, selected)) {
        char body[AI_POPUP_BODY_LEN];
        popup_msg_fill(
          &game->messages, "EUROPENOTLEAVE", NULL,
          "",
          body, sizeof(body)
        );
        ai_popup_enqueue_ok(&game->ai_popups, AI_POPUP_TAG_INFO, NULL, body);
        if (!game_commit_sea_lane_step(game, sid, dest_x, dest_y)) {
          return GAME_MOVE_RETURN_FALSE;
        }
        game_after_unit_step(game);
        return GAME_MOVE_RETURN_TRUE;
      }
      if (game->europe_ok) {
        char body[AI_POPUP_BODY_LEN];
        popup_msg_fill(
          &game->messages, "SAILHOME", NULL,
          "",
          body, sizeof(body)
        );
        char label_buf[2][POPUP_MSG_CHOICE_LEN];
        const char* labels[2];
        (void)popup_msg_section_labels(
          &game->messages, "SAILHOME", NULL, "",
          "", label_buf, labels
        );
        const int ids[2] = {1, 0};
        if (ai_popup_enqueue_choice_ctx(
              &game->ai_popups, AI_POPUP_TAG_SAILHOME, sid, dest_x, dest_y, NULL, body,
              labels, ids, 2
            )) {
          set_status(game, "", NULL);
          return GAME_MOVE_RETURN_TRUE;
        }
      }
      /* No Europe screen (or queue full): just commit the step, DOS "No". */
      if (!game_commit_sea_lane_step(game, sid, dest_x, dest_y)) {
        return GAME_MOVE_RETURN_FALSE;
      }
      game_after_unit_step(game);
      return GAME_MOVE_RETURN_TRUE;
    }
    if (dest_land && game_friendly_colony_at(game, dest_x, dest_y)) {
      /* units_try_move puts passengers ashore on docking (port_bugs.md). */
      const ColonizeWorld w = game_world(game);
      if (!units_try_move_w(&w, sid, dest_x, dest_y)) {
        return GAME_MOVE_RETURN_FALSE;
      }
      game->units.selected_id = sid;
      game_after_unit_step(game);
      return GAME_MOVE_RETURN_TRUE;
    }
    if (dest_land && !dest_water) {
      const ColonizeWorld w = game_world(game);
      const ColonizeEnterReason landfall = units_enter_probe_w(&w, selected->type_index, dest_x, dest_y, sid);
      /* Native village: FUN_4d56_4528 ship abort — never @LANDFALL. */
      if (landfall == COLONIZE_ENTER_VILLAGE_SHIP) {
        if (game->col1_ok) {
          ColonizeTurnContext ctx;
          game_fill_turn_context(game, &ctx);
          if (ai_contact_try_ship_village_unit(&ctx, selected->nation_id, dest_x, dest_y, sid)) {
            /* 4528 returned 1: FUN_465b_0000 LAB_465b_0bd1 (raw 75831-75834) clears
             * the orders; an abort already spent the MP (port_bugs.md #1574). */
            if (units_orders_follow_goto(selected->orders)) {
              units_clear_orders(&game->units, sid);
            }
            game_after_unit_action(game);
            return GAME_MOVE_RETURN_TRUE;
          }
        }
        return GAME_MOVE_RETURN_FALSE;
      }
      /* FUN_4720_015c raw 76005-76006: a settlement owner 0..3 skips the
       * landfall arm, so a ship's step onto a foreign Euro colony is valid and
       * reaches 465b's FUN_5f7a_0662 trade arm (game_move_native_prompts).
       * Playtest C3-B4: the ship stopped here, silently. C18-B1: a garrison
       * on the colony tile makes the probe say BLOCKED_DOMAIN, but 015c never
       * looks at land units for a ship's land step, so it trades too. */
      if (landfall == COLONIZE_ENTER_BLOCKED || landfall == COLONIZE_ENTER_BLOCKED_DOMAIN) {
        const ColonizeColony* fc =
          colonies_get(&game->colonies, colonies_id_at(&game->colonies, dest_x, dest_y));
        if (fc && fc->active && fc->nation_id != selected->nation_id) {
          return GAME_MOVE_CONTINUE;
        }
      }
      if (landfall != COLONIZE_ENTER_LANDFALL) {
        game_report_enter_reason(game, sid, landfall);
        return GAME_MOVE_RETURN_FALSE;
      }
      const int pax_ready = units_first_landfall_cargo(&game->units, sid);
      if (pax_ready < 0) {
        /* DOS FUN_4720_015c writes the landfall reason (2/3) only when some
         * passenger's spent byte is below its max — with none, reason stays 0
         * and the move is simply refused, no @LANDFALL prompt (port_bugs.md #423). */
        return GAME_MOVE_RETURN_FALSE;
      }
      {
        /* GAME.TXT @LANDFALL / @LANDFALL2: Stay With Ships / Make Landfall.
         * DOS FUN_4720_015c (raw ~76017) writes reason 2 for a plain coastal
         * landfall and reason 3 (river-bit 0x40 of the dest tile's terrain
         * flags set) for the river variant; FUN_OVL08_L0040 picks the tag
         * string off that reason (0x13ea LANDFALL vs 0x13f3 LANDFALL2). */
        const char* landfall_section =
          map_tile_has_river(&game->world_map, dest_x, dest_y) ? "LANDFALL2" : "LANDFALL";
        char body[AI_POPUP_BODY_LEN];
        popup_msg_fill(
          &game->messages,
          landfall_section,
          NULL,
          "",
          body,
          sizeof(body)
        );
        char label_buf[2][POPUP_MSG_CHOICE_LEN];
        const char* labels[2];
        (void)popup_msg_section_labels(
          &game->messages, landfall_section, NULL, "", "", label_buf,
          labels
        );
        const int ids[] = {0, 1};
        if (!ai_popup_enqueue_choice_ctx(
              &game->ai_popups,
              AI_POPUP_TAG_LANDFALL,
              sid,
              dest_x,
              dest_y,
              NULL,
              body,
              labels,
              ids,
              2
            )) {
          units_landfall_wake_tile(&game->units, sid);
          const ColonizeWorld w = game_world(game);
          const bool rumour =
            game->world_map_ok && map_tile_has_rumour(&game->world_map, dest_x, dest_y);
          if (!units_unload_passenger_w(&w, sid, pax_ready, dest_x, dest_y)) {
            return GAME_MOVE_RETURN_FALSE;
          }
          g_units_rumour_step_id = rumour ? pax_ready : -1; /* raw 75764 */
          /*
           * port_bugs.md #716: landfall costs the SHIP nothing. DOS's reason 2/3
           * body (FUN_4720_049e, viceroy_ndisasm.asm 0x3FE30-0x3FE6A) takes
           * the CHOICE, and on "Make Landfall" (ax == 2) only pushes the
           * picked passenger index [0x9e50] into FUN_281f_086c to make it the
           * active unit, then walks the ship's cargo chain clearing order
           * bytes — the ship neither moves nor has its spent byte touched.
           * The passenger's own landfall step spends its whole allotment,
           * exactly as game_apply_popup_voyage's twin does.
           */
          {
            ColonizeUnit* pax = units_get(&game->units, pax_ready);
            if (pax) {
              pax->moves = 0;
            }
          }
          game->units.selected_id = pax_ready;
          /* ndisasm 0x3FE56-0x3FEA3: 086c makes the passenger active, then
           * jmp 0xff5c (LAB_4720_061c) commits its step via 2a1f_0142. */
          game_after_unit_step(game);
          return GAME_MOVE_RETURN_TRUE;
        }
      }
      return GAME_MOVE_RETURN_TRUE;
    }
  }
  return GAME_MOVE_CONTINUE;
}

/* ===== Foreign-colony trade (FUN_5f7a_020e) — docs/foreign_colony_trade.md ===== */

/*
 * @GREATLEADER2 line `nation` ("the Queen" / "the King" / …) — the %STRING0 of
 * @TRADEMERCANTILISM (FUN_2a1f_0618(0, DS:0x1aab "LEADER2", owner), raw 98931).
 */
static const char* game_foreign_trade_leader2(const ColonizeGameState* game, int nation) {
  const ColonizeMsgSection* sec =
    (nation >= 0 && nation < 4) ? assets_msg_find(&game->messages, "GREATLEADER2") : NULL;
  int idx = 0;
  for (int i = 0; sec && i < sec->line_count; ++i) {
    const char* line = sec->lines[i];
    if (!line || line[0] == '\0' || line[0] == ';' || line[0] == '@') {
      continue;
    }
    if (idx == nation) {
      return line;
    }
    idx++;
  }
  return ""; /* FUN_5bfb_102a raw 97105-97125: no typed fallback (#1633) */
}

/* A plain GAME.TXT refusal popup (raw 98924-98936 all land here). */
static void game_foreign_trade_refuse(
  ColonizeGameState* game, const char* tag, const PopupMsgTokens* tok, const char* fallback
) {
  char body[AI_POPUP_BODY_LEN];
  popup_msg_fill(&game->messages, tag, tok, fallback, body, sizeof(body));
  ai_popup_enqueue_ok(&game->ai_popups, AI_POPUP_TAG_INFO, NULL, body);
  (void)ai_popup_present_now(&game->ai_popups, AI_POPUP_TAG_INFO);
}

/*
 * raw 98993-99018: price the hold, then either @TRADENOWANT or the @TRADEWITH
 * counter-offer CHOICE. The priced deal is latched on the game state because
 * the gold offer costs one draw off the move rng.
 */
void game_foreign_trade_price_hold(
  ColonizeGameState* game, int unit_id, int colony_id, int hold
) {
  const ColonizeWorld w = game_world(game);
  ColonizeForeignTradeDeal deal;
  if (!colonies_foreign_trade_prepare(&w, &game->move_rng, colony_id, unit_id, hold, &deal)) {
    return;
  }
  PopupMsgTokens tok;
  memset(&tok, 0, sizeof(tok));
  tok.string1 = reports_cargo_display_name(deal.sold_cargo);
  tok.number1 = deal.sold_qty;
  /* @TRADENOWANT prints the refused cargo as %NUMBER0 %STRING0 (raw 99042-99048). */
  tok.string0 = tok.string1;
  tok.number0 = deal.sold_qty;
  tok.has_number0 = tok.has_number1 = tok.has_number2 = true; /* unset flags print 0 (c15) */
  if (deal.offer_cargo < 0) {
    game_foreign_trade_refuse(
      game, "TRADENOWANT", &tok,
      "");
    return;
  }
  tok.string0 = reports_cargo_display_name(deal.offer_cargo);
  tok.number0 = deal.offer_qty;
  tok.number2 = deal.gold;
  char body[AI_POPUP_BODY_LEN];
  popup_msg_fill(
    &game->messages, "TRADEWITH", &tok,
    "",
    body, sizeof(body)
  );
  char choices[AI_POPUP_CHOICE_MAX][AI_POPUP_CHOICE_LEN];
  const ColonizeMsgSection* sec = assets_msg_find(&game->messages, "TRADEWITH");
  const int nch = popup_msg_choices(sec, choices, AI_POPUP_CHOICE_MAX);
  char c0[AI_POPUP_CHOICE_LEN];
  char c1[AI_POPUP_CHOICE_LEN];
  popup_msg_apply_tokens(
    c0, sizeof(c0), nch >= 1 ? choices[0] : "", &tok
  );
  popup_msg_apply_tokens(
    c1, sizeof(c1), nch >= 2 ? choices[1] : "", &tok
  );
  const char* labels[3] = {c0, c1, nch >= 3 ? choices[2] : ""};
  const int ids[3] = {1, 2, 3};
  if (ai_popup_enqueue_choice_ctx(
        &game->ai_popups, AI_POPUP_TAG_FOREIGN_TRADE_OFFER, unit_id, colony_id, hold, NULL,
        body, labels, ids, 3
      )) {
    game->foreign_trade_unit = unit_id;
    game->foreign_trade_colony = colony_id;
    game->foreign_trade_hold = hold;
    game->foreign_trade_deal = deal;
    (void)ai_popup_present_now(&game->ai_popups, AI_POPUP_TAG_FOREIGN_TRADE_OFFER);
  }
}

/*
 * FUN_5f7a_020e head. Returns true when the step is consumed (DOS: 020e always
 * returns 1, so the unit never enters and loses its whole allotment).
 */
bool game_foreign_trade_open(
  ColonizeGameState* game, int unit_id, int colony_id, int dest_x, int dest_y
) {
  const ColonizeWorld w = game_world(game);
  const ColonizeForeignTradeGate gate =
    colonies_foreign_trade_gate(&w, colony_id, unit_id);
  if (gate == COLONIZE_FTRADE_NONE) {
    return false;
  }
  /* Already asking about this unit — hold the step, do not stack a second menu. */
  for (int qi = -1; qi < game->ai_popups.queue_count; ++qi) {
    const AiPopupRequest* r = qi < 0 ? &game->ai_popups.current : &game->ai_popups.queue[qi];
    if (qi < 0 && !game->ai_popups.open) {
      continue;
    }
    if ((r->tag == AI_POPUP_TAG_FOREIGN_TRADE_WHICH ||
         r->tag == AI_POPUP_TAG_FOREIGN_TRADE_OFFER) &&
        r->nation_a == unit_id) {
      /* port_bugs.md #802: no GAME.TXT row and no DOS status-line write here —
       * the "Trading" chrome was invented; the popup itself is the feedback. */
      return true;
    }
  }
  ColonizeUnit* u = units_get(&game->units, unit_id);
  const ColonizeColony* col = colonies_get(&game->colonies, colony_id);
  if (!u || !col) {
    return false;
  }
  /* The move is over either way (FUN_281f_0934 spends the whole allotment). */
  u->moves = 0;
  if (units_orders_follow_goto(u->orders)) {
    units_clear_orders(&game->units, unit_id);
  }
  (void)dest_x;
  (void)dest_y;
  PopupMsgTokens tok;
  memset(&tok, 0, sizeof(tok));
  switch (gate) {
    case COLONIZE_FTRADE_ATWAR:
      game_foreign_trade_refuse(
        game, "TRADEATWAR", NULL,
        "");
      break;
    case COLONIZE_FTRADE_MERCANTILISM:
      /* %STRING0 = @LEADER2[owner] (FUN_2a1f_0618(0, 0x1aab, owner), raw 98931). */
      tok.string0 = game_foreign_trade_leader2(game, col->nation_id);
      game_foreign_trade_refuse(
        game, "TRADEMERCANTILISM", &tok,
        "");
      break;
    case COLONIZE_FTRADE_NOCARGO:
      game_foreign_trade_refuse(
        game, "TRADENOCARGO", NULL,
        "");
      break;
    case COLONIZE_FTRADE_OK:
    default: {
      /* raw 98938-98962: one hold deals straight through; several ask which. */
      const int holds = units_goods_hold_count(&game->units, unit_id);
      int rows = 0;
      char labels_buf[AI_POPUP_CHOICE_MAX][AI_POPUP_CHOICE_LEN];
      const char* labels[AI_POPUP_CHOICE_MAX];
      int ids[AI_POPUP_CHOICE_MAX];
      int only_hold = -1;
      for (int h = 0; h < holds && rows < AI_POPUP_CHOICE_MAX - 1; ++h) {
        const int amt = units_hold_amount(&game->units, unit_id, h);
        if (amt <= 0) {
          continue;
        }
        only_hold = h;
        snprintf(
          labels_buf[rows], sizeof(labels_buf[rows]), "%d %s", amt,
          reports_cargo_display_name(u->hold_goods_type[h])
        );
        labels[rows] = labels_buf[rows];
        ids[rows] = h + 1; /* DOS rows are 1-based (raw 98953) */
        rows++;
      }
      if (rows <= 0) {
        break;
      }
      if (rows == 1) {
        game_foreign_trade_price_hold(game, unit_id, colony_id, only_hold);
        break;
      }
      /* Cancel row text = DS:0x2dfa = LABELS @MISC[32] ((0x2dfa-0x2dba)/2). */
      {
        const char* nothing_live = reports_labels_field("MISC", 32);
        snprintf(
          labels_buf[rows], sizeof(labels_buf[rows]), "%s", nothing_live ? nothing_live : ""
        );
      }
      labels[rows] = labels_buf[rows];
      ids[rows] = 99; /* raw 98957: id 99 = cancel */
      rows++;
      char body[AI_POPUP_BODY_LEN];
      popup_msg_fill(
        &game->messages, "TRADEWHICH", NULL,
        "", body, sizeof(body)
      );
      if (ai_popup_enqueue_choice_ctx(
            &game->ai_popups, AI_POPUP_TAG_FOREIGN_TRADE_WHICH, unit_id, colony_id,
            dest_x | (dest_y << 8), NULL, body, labels, ids, rows
          )) {
        (void)ai_popup_present_now(&game->ai_popups, AI_POPUP_TAG_FOREIGN_TRADE_WHICH);
      }
      break;
    }
  }
  game_after_unit_action(game);
  return true;
}

/* Pre-move native interceptions: village entry, @WHACKINDIANS and the
 * @INDIANLAND land-demand prompt. */
COLONIZE_INTERNAL GameMoveStep game_move_native_prompts(
  ColonizeGameState* game, ColonizeUnit* selected, int sid, int dest_x, int dest_y
) {
  /*
   * FUN_4d56_4528: a land unit moving onto a village tile never enters it;
   * the human gets the @ACTIONS menu (met or not). Cite: indian_settlement_4528.md.
   */
  if (game->col1_ok && !units_is_sea(&game->units, sid) && game->col1.tribe) {
    for (uint16_t ti = 0; ti < game->col1.head.tribe_count; ++ti) {
      const ColonizeCol1Tribe* t = &game->col1.tribe[ti];
      if ((int)t->x != dest_x || (int)t->y != dest_y) {
        continue;
      }
      if (t->nation_id < 4 || t->nation_id > 11) {
        continue;
      }
      ColonizeTurnContext ctx;
      game_fill_turn_context(game, &ctx);
      /* FUN_4d56_4528 human arm opens at 4d56:478a with woodcut 7. */
      if (selected->nation_id == game->human_nation) {
        (void)woodcut_fire(&game->col1, WOODCUT_ENTERING_INDIAN_VILLAGE);
      }
      /*
       * FUN_4d56_4528 human arm: every land unit gets the same NAMES.TXT
       * @ACTIONS menu, rows gated per unit (armed → Demand Tribute / Attack
       * Village; the old invented Attack/Leave "raid warn" is retired).
       * Attack Village is committed in game_apply_ai_popup_result; the
       * move is deferred for combat-role units so it can still be made.
       */
      const int combatish = combat_unit_is_combat_role(&game->units, sid);
      (void)ai_contact_try_village_meet_unit_at(
        &ctx,
        selected->nation_id,
        (int)t->nation_id,
        selected->profession == UNITS_JOB_MISSIONARY,
        t->state.capital,
        sid,
        (int)ti
      );
      if (ai_contact_meet_pending_for_unit(&game->ai_popups, sid)) {
        /*
         * port_bugs.md #722: no step charge here. FUN_465b_0000 dispatches the
         * village tile at raw 75484-75492 — FUN_281f_06f0(dest) >= 0 →
         * FUN_2a1f_016c → FUN_4d56_4528, `goto LAB_465b_0bd1` — which is
         * BEFORE LAB_465b_05ca, the only place local_40 is ever added to
         * +0x3149. The single MP consequence is 4528's own tail
         * (OVL13:0x4c0a), which forfeits the WHOLE allotment and which
         * ai_contact.c already reproduces for every unit kind. The port's
         * extra pre-charge double-billed the non-combat mover.
         */
        (void)combatish;
        game_after_unit_action(game);
        return GAME_MOVE_RETURN_TRUE;
      }
      break;
    }
  }

  /* FUN_465b_0000 @WHACKINDIANS: first attack on a not-yet-hostile tribe's unit asks once. */
  if (game->col1_ok && !units_is_sea(&game->units, sid) &&
      combat_unit_is_combat_role(&game->units, sid)) {
    const int foe_id = units_id_at(&game->units, dest_x, dest_y);
    const ColonizeUnit* foe = foe_id >= 0 ? units_get_const(&game->units, foe_id) : NULL;
    if (foe && foe->nation_id >= 4 && foe->nation_id <= 11 && foe->nation_id != selected->nation_id) {
      ColonizeTurnContext ctx;
      game_fill_turn_context(game, &ctx);
      if (ai_contact_try_whack_confirm(&ctx, selected->nation_id, foe->nation_id, sid, dest_x, dest_y)) {
        return GAME_MOVE_RETURN_TRUE;
      }
    }
  }
  /*
   * port_bugs.md #438 / DOS FUN_5f7a_000e: a SCOUT stepping onto a foreign Euro
   * colony gets the @SCOUTCOLONY menu (Meet With Mayor / Infiltrate Colony /
   * Attack Colony / Nothing) instead of a bare attack. The colony_attack_ok
   * latch doubles as the "Attack Colony" pass-through.
   */
  /* A garrisoned colony still gets the menu: no empty-tile test here, or the
   * step fell through to the @HAVETREATY confirm. */
  if (game->col1_ok && !units_is_sea(&game->units, sid) &&
      !(game->colony_attack_ok_unit == sid &&
        game->colony_attack_ok_payload == (dest_x | (dest_y << 8)))) {
    const ColonizeUnitType* sty = units_type(&game->units, selected->type_index);
    if (sty && units_type_kind(sty) == UNITS_KIND_SCOUT) {
      const int cid = colonies_id_at(&game->colonies, dest_x, dest_y);
      const ColonizeColony* col = colonies_get(&game->colonies, cid);
      if (col && col->active && col->nation_id >= 0 && col->nation_id <= 3 &&
          col->nation_id != selected->nation_id) {
        bool pending = game->ai_popups.open &&
                       game->ai_popups.current.tag == AI_POPUP_TAG_SCOUT_COLONY &&
                       game->ai_popups.current.nation_a == sid;
        for (int qi = 0; !pending && qi < game->ai_popups.queue_count; ++qi) {
          pending = game->ai_popups.queue[qi].tag == AI_POPUP_TAG_SCOUT_COLONY &&
                    game->ai_popups.queue[qi].nation_a == sid;
        }
        if (pending) {
          return GAME_MOVE_RETURN_TRUE;
        }
        PopupMsgTokens tok;
        memset(&tok, 0, sizeof(tok));
        tok.string0 = col->name[0] ? col->name : "";
        char body[AI_POPUP_BODY_LEN];
        popup_msg_fill(
          &game->messages, "SCOUTCOLONY", &tok,
          "",
          body, sizeof(body)
        );
        char choices[AI_POPUP_CHOICE_MAX][AI_POPUP_CHOICE_LEN];
        const ColonizeMsgSection* sec = assets_msg_find(&game->messages, "SCOUTCOLONY");
        const int nch = popup_msg_choices(sec, choices, AI_POPUP_CHOICE_MAX);
        const char* labels[4] = {
          nch >= 1 ? choices[0] : "",
          nch >= 2 ? choices[1] : "",
          nch >= 3 ? choices[2] : "",
          nch >= 4 ? choices[3] : ""
        };
        const int ids[4] = {1, 2, 3, 4};
        const int payload = dest_x | (dest_y << 8);
        if (ai_popup_enqueue_choice_ctx(
              &game->ai_popups, AI_POPUP_TAG_SCOUT_COLONY, sid, cid, payload, NULL, body,
              labels, ids, 4
            )) {
          (void)ai_popup_present_now(&game->ai_popups, AI_POPUP_TAG_SCOUT_COLONY);
          return GAME_MOVE_RETURN_TRUE;
        }
      }
    }
  }
  /*
   * FUN_5f7a_0662's second arm (raw 99060-99062): a unit whose @UNIT cargo
   * column (DS:0x5237) is non-zero — every Wagon Train and every ship — bumping
   * a foreign Euro colony runs FUN_5f7a_020e instead of entering.
   * docs/foreign_colony_trade.md.
   */
  if (game->col1_ok) {
    const ColonizeUnitType* tty = units_type(&game->units, selected->type_index);
    const bool is_scout = tty && units_type_kind(tty) == UNITS_KIND_SCOUT; /* DOS type 5 → 000e */
    const int cid = colonies_id_at(&game->colonies, dest_x, dest_y);
    const ColonizeColony* col = colonies_get(&game->colonies, cid);
    if (!is_scout && col && col->active && col->nation_id >= 0 && col->nation_id <= 3 &&
        col->nation_id != selected->nation_id &&
        units_goods_hold_count(&game->units, sid) > 0 &&
        game_foreign_trade_open(game, sid, cid, dest_x, dest_y)) {
      return GAME_MOVE_RETURN_TRUE;
    }
  }
  /*
   * FUN_5f7a_0662 tail (raw 99069-99080): during the War of Independence a
   * human-controlled Euro unit may not step onto the colony of a Euro power
   * that is neither human-controlled nor the Crown — @NOWARSDURINGREV
   * (DS:0x1af3), abort, full allotment spent.
   */
  if (game->col1_ok && game->col1.head.game_options.woi && selected->nation_id >= 0 &&
      selected->nation_id <= 3 && game->col1.player[selected->nation_id].control == 0) {
    const int cid = colonies_id_at(&game->colonies, dest_x, dest_y);
    const ColonizeColony* col = colonies_get(&game->colonies, cid);
    const int owner = col && col->active ? col->nation_id : -1;
    if (owner >= 0 && owner != selected->nation_id &&
        !(owner <= 3 && game->col1.player[owner].control == 0) &&
        owner != (int)game->col1.head.crown_nation_id) {
      char body[AI_POPUP_BODY_LEN];
      popup_msg_fill(
        &game->messages, "NOWARSDURINGREV", NULL,
        "",
        body, sizeof(body)
      );
      ai_popup_enqueue_ok(&game->ai_popups, AI_POPUP_TAG_INFO, NULL, body);
      (void)ai_popup_present_now(&game->ai_popups, AI_POPUP_TAG_INFO);
      selected->moves = 0;
      if (units_orders_follow_goto(selected->orders)) {
        units_clear_orders(&game->units, sid);
      }
      game_after_unit_action(game);
      return GAME_MOVE_RETURN_TRUE;
    }
  }
  return GAME_MOVE_CONTINUE;
}

/* Pre-move colony / combat interceptions: the attack confirms and the
 * combat-analysis prompts. */
COLONIZE_INTERNAL GameMoveStep game_move_colony_prompts(
  ColonizeGameState* game, ColonizeUnit* selected, int sid, int dest_x, int dest_y
) {
  /*
   * port_bugs.md #985: there is no separate "confirm the attack on a foreign Euro
   * colony" dialog. DOS's only gate is FUN_465b_0000 below — @HAVETREATY when
   * a peace treaty is signed, otherwise the attack simply opens hostilities.
   * The port's own port-authored confirm (port_bugs.md #437) is gone with it.
   */
  /*
   * FUN_465b_0000 Euro peer at peace (port_bugs.md): DOS never refuses the attack —
   * a signed treaty asks @HAVETREATY first, no treaty just opens hostilities.
   * Covers a foreign unit on the tile and an (even undefended) foreign colony.
   */
  if (game->col1_ok && combat_unit_is_combat_role(&game->units, sid)) {
    int target_nation = -1;
    const int foe_id = units_id_at(&game->units, dest_x, dest_y);
    const ColonizeUnit* foe = foe_id >= 0 ? units_get_const(&game->units, foe_id) : NULL;
    if (foe && foe->nation_id >= 0 && foe->nation_id <= 3 &&
        foe->nation_id != selected->nation_id) {
      target_nation = foe->nation_id;
    } else if (!foe && !units_is_sea(&game->units, sid)) {
      const int cid = colonies_id_at(&game->colonies, dest_x, dest_y);
      const ColonizeColony* col = colonies_get(&game->colonies, cid);
      if (col && col->active && col->nation_id >= 0 && col->nation_id <= 3 &&
          col->nation_id != selected->nation_id) {
        target_nation = col->nation_id;
      }
    }
    /* FUN_465b_0000 raw 75545: the prompt and the band key on the
     * attacker's PEACE bit, never on WAR (a PEACE|WAR pair is still asked). */
    if (target_nation >= 0) {
      ColonizeTurnContext ctx;
      game_fill_turn_context(game, &ctx);
      if (ai_contact_try_euro_attack_confirm(
            &ctx, selected->nation_id, target_nation, sid, dest_x, dest_y
          )) {
        return GAME_MOVE_RETURN_TRUE;
      }
    }
  }

  /*
   * FUN_5fef_1b0e @HALF: the attacker has less than one whole movement point
   * left and would fight at remaining/3 strength — DOS asks before committing
   * (port_bugs.md). Last of the pre-move confirms so the treaty / whack questions
   * are settled first, exactly the order 1b0e runs them in.
   */
  if (game->col1_ok && combat_unit_is_combat_role(&game->units, sid)) {
    const int foe_id = units_id_at(&game->units, dest_x, dest_y);
    const ColonizeUnit* foe = foe_id >= 0 ? units_get_const(&game->units, foe_id) : NULL;
    bool attacking = foe && foe->nation_id != selected->nation_id &&
                     units_is_sea(&game->units, sid) == units_is_sea(&game->units, foe_id);
    if (!foe && !units_is_sea(&game->units, sid)) {
      /* Undefended foreign colony: still an attack (the capture entry). */
      const int cid = colonies_id_at(&game->colonies, dest_x, dest_y);
      const ColonizeColony* col = colonies_get(&game->colonies, cid);
      attacking = col && col->active && col->nation_id != selected->nation_id;
      /* port_bugs.md #940: an empty village grows its temporary Brave only inside
       * units_try_move_w, after this pre-move @HALF gate. Treat the village
       * record itself as the defender so a 1/3 or 2/3 strength attack still
       * asks for confirmation. */
      if (!attacking && game->col1.tribe &&
          col1_save_village_at(&game->col1, dest_x, dest_y) != NULL) {
        attacking = true;
      }
    }
    if (attacking &&
        !(game->tired_ok_unit == sid &&
          game->tired_ok_payload == (dest_x | (dest_y << 8)))) {
      ColonizeTurnContext ctx;
      game_fill_turn_context(game, &ctx);
      if (ai_contact_try_tired_attack_confirm(&ctx, sid, dest_x, dest_y)) {
        /* GAME.TXT @HALF popup is enqueued by ai_contact.c. */
        return GAME_MOVE_RETURN_TRUE;
      }
    }
  }
  return GAME_MOVE_CONTINUE;
}

/* The move itself (units_try_move) and its immediate outcomes. */
COLONIZE_INTERNAL GameMoveStep game_move_commit(
  ColonizeGameState* game, ColonizeUnit* selected, int sid, int dest_x, int dest_y
) {
  {
    const int mp_before = selected->moves;
    const ColonizeWorld w = game_world(game);
    if (!units_try_move_w(&w, sid, dest_x, dest_y)) {
      if (units_last_combat_outcome() < 0 || selected->moves < mp_before) {
        /* Combat lost, or DOS charged MP on a failed partial-overspend roll
         * even though the unit stays. */
        game_after_unit_action(game);
      } else {
        game_report_enter_reason(game, sid, units_last_enter_reason());
      }
      return GAME_MOVE_RETURN_FALSE;
    }
    if (units_last_enter_reason() == COLONIZE_ENTER_BOARD) {
      /* units_465b_board_wake_focus left the focus on the ship only if it
       * passes FUN_1427_1330, else on the sentried passenger. FUN_465b_0000
       * raw 75711-75721: a land mover arriving on water makes the destination
       * chain's head, the ship, active through FUN_281f_086c = FUN_1427_08ea,
       * which runs FUN_1984_02fc on its tile (raw 7856), but only when
       * FUN_281f_0966 = FUN_1427_1330 (raw 8741) passes: the ship still has
       * MP. The hand-off below can move the focus on, so read the focused id
       * first and test it only if a ship on the map kept the focus with MP
       * left. */
      const int ship_id = game->units.selected_id;
      game_after_unit_step(game);
      const ColonizeUnit* ship = units_get_const(&game->units, ship_id);
      if (ship && ship->active && units_is_on_map(ship) && ship->moves > 0 &&
          game->units.selected_id == ship_id) {
        game_camera_edge_center(game, ship->x, ship->y);
      }
      return GAME_MOVE_RETURN_TRUE;
    }
    if (units_last_combat_outcome() > 0) {
      game_after_unit_action(game);
      return GAME_MOVE_RETURN_TRUE;
    }
  }
  return GAME_MOVE_CONTINUE;
}

/*
 * The wagon's colony-arrival sound of a committed human step. DOS walks a
 * human Go To through the arrow-key executor (FUN_479b_0972 raw 77074-77080
 * -> FUN_291f_044e -> FUN_4720_049e raw 76122-76124 -> FUN_2a1f_0142 ->
 * FUN_465b_0000), so both game_try_unit_move and the goto pacer run it. The
 * King's Galleon offer runs later, after 3180, in game_after_unit_tail
 * (playtest C2-B2: a Treasure arriving by Go To got no offer).
 */
void game_move_arrival_tail(ColonizeGameState* game, ColonizeUnit* u) {
  if (!game || !u || !u->active) {
    return;
  }
  if (u->type_index >= 0 && u->type_index < game->units.type_count &&
      units_type_kind(&game->units.types[u->type_index]) == UNITS_KIND_WAGON) {
    /* port_bugs.md #440: the wheels (COLDIG 12, event 0x52) roll only when the
     * wagon ARRIVES at a colony, not on every overland step. */
    const int arrive_cid = colonies_id_at(&game->colonies, u->x, u->y);
    const ColonizeColony* arrive_col = colonies_get(&game->colonies, arrive_cid);
    if (arrive_col && arrive_col->active) {
      sound_play(0x52);
    }
  }
}

/*
 * FUN_465b_0000 tail (raw 75800-75816): a Treasure Train (type 0xa) of a
 * human-controlled nation entering a colony tile whose record has the
 * coastal bit (+0x1c & 0x40) fires FUN_2a1f_0186 -> FUN_5fef_1908, the King's
 * Galleon offer, for the unit that just moved, and nowhere else: this is
 * DOS's only trigger (the end-of-turn sweep turn.c used to run was a port
 * invention). game_after_unit_tail runs it after 3180 for every committed
 * step, arrow key and Go To alike. All remaining gates live in the callee.
 */
static void game_treasure_step_offer(ColonizeGameState* game, const ColonizeUnit* u) {
  if (game->col1_ok && u && u->active && u->nation_id == game->human_nation &&
      units_type_is_treasure(units_type(&game->units, u->type_index))) {
    const ColonizeWorld w = game_world(game);
    (void)units_king_galleon_offer_for_unit_w(&w, u->nation_id, u->id, &game->ai_popups, &game->messages);
  }
}

/* Port-only escort column: an Escorting Treasure that stepped onto (x,y) with
 * its leader gets the same arrival offer as if it had moved itself. `ids` is
 * the column taken before the step: the leader's tail runs before the escorts
 * follow, and a Go To arrival releases the column. */
void game_column_treasure_offer(ColonizeGameState* game, const int* ids, int n, int x, int y) {
  for (int k = 0; k < n; ++k) {
    const ColonizeUnit* e = units_get_const(&game->units, ids[k]);
    if (e && e->active && e->x == x && e->y == y) {
      game_treasure_step_offer(game, e);
    }
  }
}

static bool game_try_unit_move_one(ColonizeGameState* game, int dest_x, int dest_y);

/* Port-only escort column (units_column_step_check): the selected leader's
 * escorts on its tile step with it, or the step is refused when one of them
 * would have to roll for it. */
bool game_try_unit_move(ColonizeGameState* game, int dest_x, int dest_y) {
  if (!game || !game->units_ok || !game->world_map_ok) {
    return false;
  }
  const int sid = game->units.selected_id;
  const ColonizeWorld w = game_world(game);
  const UnitsColumnStep col = units_column_step_check(&w, sid, dest_x, dest_y);
  if (col == UNITS_COLUMN_SHORT) {
    return false;
  }
  int column[UNITS_TILE_STACK_MAX];
  const int column_n =
    col == UNITS_COLUMN_OK ? units_column_escorts(&game->units, sid, column, UNITS_TILE_STACK_MAX) : 0;
  const bool moved = game_try_unit_move_one(game, dest_x, dest_y);
  const ColonizeUnit* lead = units_get_const(&game->units, sid);
  if (column_n > 0 && lead && lead->active && lead->x == dest_x && lead->y == dest_y) {
    const ColonizeWorld after = game_world(game);
    units_column_follow_w(&after, column, column_n, dest_x, dest_y);
    game_column_treasure_offer(game, column, column_n, dest_x, dest_y);
  }
  return moved;
}

static bool game_try_unit_move_one(ColonizeGameState* game, int dest_x, int dest_y) {
  const int sid = game->units.selected_id;
  ColonizeUnit* selected = units_get(&game->units, sid);
  if (!selected || selected->moves <= 0) {
    return false;
  }
  /* FF + native settlement fallout for human combat (same as turn_refresh). */
  units_set_ff_col1(game->col1_ok ? &game->col1 : NULL);
      colonies_set_col1_context(game->col1_ok ? &game->col1 : NULL);
      europe_set_live_save(game->col1_ok ? &game->col1 : NULL);
  units_set_combat_human_nation(game->human_nation);
  units_set_combat_popups(&game->ai_popups, &game->messages);
  units_set_combat_europe(&game->europe);
  units_set_occupancy_map(&game->world_map);
  colonies_set_occupancy_map(&game->world_map);
  units_set_native_fallout_context(
    game->col1_ok ? &game->col1 : NULL, &game->world_map);
  GameMoveStep step;

  step = game_move_passenger_unload(game, selected, sid, dest_x, dest_y);
  if (step != GAME_MOVE_CONTINUE) {
    return step == GAME_MOVE_RETURN_TRUE;
  }

  step = game_move_sea_unit(game, selected, sid, dest_x, dest_y);
  if (step != GAME_MOVE_CONTINUE) {
    return step == GAME_MOVE_RETURN_TRUE;
  }

  step = game_move_native_prompts(game, selected, sid, dest_x, dest_y);
  if (step != GAME_MOVE_CONTINUE) {
    return step == GAME_MOVE_RETURN_TRUE;
  }

  step = game_move_colony_prompts(game, selected, sid, dest_x, dest_y);
  if (step != GAME_MOVE_CONTINUE) {
    return step == GAME_MOVE_RETURN_TRUE;
  }

  step = game_move_commit(game, selected, sid, dest_x, dest_y);
  if (step != GAME_MOVE_CONTINUE) {
    return step == GAME_MOVE_RETURN_TRUE;
  }

  game_move_arrival_tail(game, selected);
  game_after_unit_step(game);
  return true;
}

/*
 * Issue a Go To for `uid`. DOS has no separate go-to mover: order 3's tick
 * commits every step through the ordinary move routine (FUN_465b), so a
 * destination one tile away is simply an arrow-key move — landfall off a
 * ship, the village @ACTIONS menu, the @SAILHOME lane prompt and combat all
 * behave exactly as they do for a keyboard step, and no lasting order is
 * left behind. Only a unit with no moves left keeps the order and walks it
 * next turn.
 *
 * Returns 1 = moved now (caller must leave the move's own status alone),
 * 0 = order set, -1 = refused.
 */
int game_issue_goto(ColonizeGameState* game, int uid, int dest_x, int dest_y) {
  if (!game || !game->units_ok || !game->world_map_ok) {
    return -1;
  }
  const ColonizeUnit* u = units_get_const(&game->units, uid);
  if (!u || !u->active) {
    return -1;
  }
  const int dx = dest_x - u->x;
  const int dy = dest_y - u->y;
  /*
   * One exception: DOS's 4720 lane check reads the order byte (2/3 = sail
   * intent), and a Go To onto the lane has already stamped order 3 before
   * the tick steps in — so that ship sails without the @SAILHOME question a
   * bare arrow-key step gets. Keep it on the order path.
   */
  const bool lane_sail = game->europe_ok && units_is_sea(&game->units, uid) &&
    map_tile_is_high_seas(&game->world_map, dest_x, dest_y);
  if (!lane_sail && u->moves > 0 &&
      dx >= -1 && dx <= 1 && dy >= -1 && dy <= 1 && (dx != 0 || dy != 0)) {
    game->units.selected_id = uid;
    const bool moved = game_try_unit_move(game, dest_x, dest_y);
    const ColonizeUnit* lead = units_get_const(&game->units, uid);
    if (lead && lead->active && lead->x == dest_x && lead->y == dest_y) {
      units_column_release(&game->units, uid);
    }
    return moved ? 1 : -1;
  }
  const ColonizeWorld w = game_world(game);
  return units_set_goto_w(&w, uid, dest_x, dest_y)
    ? 0
    : -1;
}

/*
 * FUN_281f_07a0 for one of the human's / any Euro unit plus the human-only
 * chrome that hangs off it: the DISCOVERY OF THE PACIFIC OCEAN woodcut
 * (FUN_13f1_0158 DS:0x1e8 arm → FUN_12fd_006c(6), once per game through the
 * event bit).
 */
void game_reveal_sight_for_unit(ColonizeGameState* game, const ColonizeUnit* u) {
  if (!game || !u || !game->world_map_ok || !units_is_on_map(u)) {
    return;
  }
  const ColonizeWorld w = game_world(game);
  const bool pacific = units_reveal_sight_w(&w, u);
  if (!game->col1_ok || u->nation_id != game->human_nation) {
    return;
  }
  if (pacific) {
    /* FUN_13f1_0158's DS:0x1e8 arm calls FUN_12fd_006c(6) directly — the
     * woodcut is the whole notification, there is no popup behind it. */
    (void)woodcut_fire(&game->col1, WOODCUT_DISCOVERY_OF_THE_PACIFIC_OCEAN);
  }
}

static void game_after_unit_tail_post_lcr(
  ColonizeGameState* game, ColonizeUnit* u, ColonizeUnit* mover, bool stepped,
  bool lcr_count_changed, bool landho_scan, int landho_x, int landho_y
);

/* After spending moves: keep unit, advance to next with moves, or tile-select.
 * `stepped`: the selected unit's action was a committed step (see
 * game_after_unit_step). */
static void game_after_unit_tail(ColonizeGameState* game, bool stepped) {
  if (!game || !game->units_ok) {
    return;
  }
  /* port_bugs.md #285: any unit action ends the manual-pan hold, so game_update
   * again recentres on an active unit left off screen. Steps themselves only
   * edge-scroll (game_move_watch_w). */
  game->view_pan_hold_unit = -1;
  ColonizeUnit* u = units_get(&game->units, game->units.selected_id);
  if (!u || !u->active) {
    /* port_bugs.md #1376: the acting unit is gone (killed, vanished, or a
     * damaged hull sent to Europe). DOS's Move Pieces pass (FUN_2b5a_3b68
     * raw 46840-46848) re-tests the active unit, finds it ineligible and
     * scans on from its slot (FUN_1427_14a0) — the same hand-off as an
     * exhausted unit below, not View Pieces. FUN_1427_0824 (raw 7834-7836)
     * stepped DS:0x5392 back one record on the delete; units_despawn kept
     * that record in rotation_retest_id, so the scan re-tests it first. A
     * hull sent to Europe is no delete (units_despawn_to_europe): the
     * re-test is the slot after it. */
    g_units_wake_deferred_id = -1; /* the mover is gone; drop its held wake */
    if (game->view_pieces_mode) {
      game_select_tile(game, game->map_cursor_x, game->map_cursor_y);
    } else {
      game_wait_next_unit(game);
    }
    return;
  }
  /* @LANDHO belongs to the human move executor's tail (FUN_4720_049e), not to
   * the reveal: it scans the destination only after FUN_2a1f_0142 has returned
   * (raw 76124-76141), i.e. after 465b's LCR, 3180 and treasure arms below
   * (port_bugs.md #1178). DOS scans the destination even when the LCR took the
   * unit, so the tile is captured here. Only a committed step scans: the
   * scan sits in the 2a1f_01ae != 0 arm (raw 76123-76141, destination =
   * 0x5392 x/y + delta, raw 76117-76118); fortify, sentry, combat and the
   * other non-step tails never reach it. */
  /* A board step: the focus is on the ship or, when the ship fails
   * FUN_1427_1330, on the sentried passenger (units_465b_board_wake_focus,
   * raw 75711-75722). Either way 465b's mover is the passenger: 07a0 reveals
   * with param_1 (raw 75783, asm 465b:0aca), so the radius is the
   * passenger's type, at the ship's tile; 3180 gets param_1 too (raw 75797).
   * The port's passenger is off the map, so reveal through an on-map view of
   * it standing on the ship's tile. Every board path (walk-on, ship-to-ship,
   * a Go To step) records its passenger in the sim; it is this tail's mover
   * only if the focus is that passenger or a ship on its tile (the woken
   * tile head need not be the hull it is filed under). */
  ColonizeUnit* mover = u;
  ColonizeUnit board_view;
  const ColonizeUnit* reveal_unit = u;
  const int board_pax_id = units_take_board_passenger();
  ColonizeUnit* pax = stepped ? units_get(&game->units, board_pax_id) : NULL;
  const ColonizeUnit* pax_ship =
    pax && pax->active ? units_get_const(&game->units, pax->aboard_ship_id) : NULL;
  if (pax_ship && (pax == u || (units_is_on_map(u) && units_is_sea(&game->units, u->id) &&
                                u->x == pax_ship->x && u->y == pax_ship->y))) {
    mover = pax;
    board_view = *pax;
    board_view.aboard_ship_id = -1;
    board_view.x = pax_ship->x;
    board_view.y = pax_ship->y;
    reveal_unit = &board_view;
  }
  bool landho_scan = false;
  const int landho_x = reveal_unit->x;
  const int landho_y = reveal_unit->y;
  if (game->world_map_ok && reveal_unit->nation_id >= 0 && reveal_unit->nation_id <= 3 &&
      units_is_on_map(reveal_unit)) {
    game_reveal_sight_for_unit(game, reveal_unit);
    landho_scan = stepped && reveal_unit->nation_id == game->human_nation;
  }
  /* LCR: Scout on rumour clears + rolls a manual outcome (Fountain of Youth,
   * Cibola, treasure, burial mounds, …); de Soto keeps outcomes positive.
   * FUN_465b_0000 raw 75450 / 75792: an LCR that changed the unit count
   * (DS:0x539c) jumps to LAB_465b_0bd1, so none of the FUN_5bfb_3180 contact
   * work below runs on this move. */
  bool lcr_count_changed = false;
  /* The step read FUN_281f_075e before its arrival stamp (raw 75764). */
  if (units_take_rumour_step(u->id) && game->world_map_ok && units_is_on_map(u)) {
    const ColonizeWorld w = game_world(game);
    const int lcr_x = u->x;
    const int lcr_y = u->y;
    const int units_before = units_active_count(&game->units);
    const bool foy_before = ai_popup_pending(
      &game->ai_popups, AI_POPUP_TAG_FOUNTAIN_YOUTH, -1, AI_POPUP_KEY_ANY, 0, 0
    );
    (void)units_resolve_lcr_rumour_w(&w, u->id, game->human_nation);
    /* DOS asks @LOSTCITY4 modally inside FUN_65dd_0004 (65dd:04eb), and a
     * "search" pays out (claim, gold dice, a Treasure via FUN_281f_095c,
     * raw 103653-103715) before the raw-75792 count test. The port's question
     * is queued, so the rest of this tail waits for the answer
     * (game_burial_tail_resume). A rumour step is never a board step, so the
     * mover is u and the Land Ho scan is u's own tile. */
    if (ai_popup_pending(&game->ai_popups, AI_POPUP_TAG_LCR_BURIAL, -1, AI_POPUP_KEY_ANY, 0, 0)) {
      game->burial_tail_unit_plus1 = u->id + 1;
      game->burial_tail_units_before = units_before;
      game->burial_tail_stepped = stepped;
      return;
    }
    lcr_count_changed = units_active_count(&game->units) != units_before;
    /* Fountain of Youth: DOS's eight FUN_291f_0d2c picks (raw 103729-103731)
     * create dock records through FUN_38fd_0718 -> FUN_281f_095c inside the
     * LCR, so the count has changed by raw 75792 unless the create is
     * refused. The port's picks wait behind the popup, and its dock
     * immigrants are not pool units: decide it from the queued pick. */
    if (!foy_before &&
        ai_popup_pending(&game->ai_popups, AI_POPUP_TAG_FOUNTAIN_YOUTH, -1, AI_POPUP_KEY_ANY, 0, 0) &&
        units_spawn_room_quiet(&game->units, game->human_nation)) {
      lcr_count_changed = true;
    }
    if (!u->active) {
      /* @LOSTCITY5: the explorer vanished (its slot is cleared, x/y 0) —
       * keep the view on its tile (port_bugs.md #1377) and hand on. */
      game->map_cursor_x = lcr_x;
      game->map_cursor_y = lcr_y;
      if (landho_scan) {
        game_try_prompt_landho(game, landho_x, landho_y);
      }
      game_after_unit_action(game);
      return;
    }
  }
  game_after_unit_tail_post_lcr(game, u, mover, stepped, lcr_count_changed, landho_scan, landho_x, landho_y);
}

/* FUN_465b_0000 from the raw-75792 count test on, then the FUN_4720_049e
 * Land Ho scan and the unit hand-off. */
static void game_after_unit_tail_post_lcr(
  ColonizeGameState* game, ColonizeUnit* u, ColonizeUnit* mover, bool stepped,
  bool lcr_count_changed, bool landho_scan, int landho_x, int landho_y
) {
  /* The step's 3180 sentry wake, held back by units_move_finish until the LCR
   * has run; a count change skips it (raw 75792). */
  units_465b_deferred_wake(
    &game->units, game->world_map_ok ? &game->world_map : NULL,
    game->colonies_ok ? &game->colonies : NULL, u->id, !lcr_count_changed
  );
  /*
   * FUN_5bfb_3180 (raw 98457-98695): the human's move commits through the same
   * FUN_465b_0000 tail as an AI move (FUN_4720_049e -> 2a1f_0142, raw 76124;
   * 0984 -> 0192 -> 3180, raw 75794-75797), so it runs the same single
   * direction loop: facing stamp, Indian first contact (066c -> 022e), 153e
   * with an AI European (05fc, WoI-gated), one resolved encounter per nation
   * (aiStack_20). Only after a real step: combat, village and colony entries
   * jump to LAB_465b_0bd1 (raw 75489-75526, 75686-75693) and a fortify or
   * build commits no move. A board step's mover is the off-map passenger:
   * its 3180 already ran in the board path (the sentry-wake arm, the only
   * one a land mover on water reaches), so the ship must not stand in for it.
   */
  if (stepped && !lcr_count_changed && game->col1_ok && game->world_map_ok &&
      mover->nation_id >= 0 && mover->nation_id <= 3 && units_is_on_map(mover)) {
    ColonizeTurnContext sctx;
    game_fill_turn_context(game, &sctx);
    ai_euro_3180_after_step(&sctx, mover);
  }
  /* FUN_465b_0000 raw 75800-75816: the King's Galleon offer follows 3180 in
   * the same plain-step arm, behind the same raw-75792 count test. */
  if (stepped && !lcr_count_changed) {
    game_treasure_step_offer(game, mover);
  }
  if (landho_scan) {
    game_try_prompt_landho(game, landho_x, landho_y);
  }
  game->map_cursor_x = u->x;
  game->map_cursor_y = u->y;
  if (u->moves > 0) {
    return;
  }
  /* The reveal / LCR / first-contact work above can raise a popup (@LANDHO
   * naming, @INDIANWELCOME, a rumour outcome). DOS would be sitting inside
   * that dialog right now, so nothing may advance past it here either —
   * park the hand-off and let game_update replay it once it is answered. */
  if (game_defer_turn_flow(game)) {
    return;
  }
  const int exhausted_x = u->x;
  const int exhausted_y = u->y;
  /* Skip-loop hand-off, same as every other site (game_wait_next_unit, ~Move
   * Pieces, the per-frame activation cycle): a bare turn_select_next_unit
   * here could park the selection on a Fortified/Sentried unit for a frame. */
  if (game_select_next_unit_awaiting_orders(game)) {
    game->view_pieces_mode = false;
    game_center_on_selected_unit(game);
    return;
  }
  game_no_unit_left(game, exhausted_x, exhausted_y);
}

void game_burial_tail_resume(ColonizeGameState* game, int lcr_x, int lcr_y) {
  if (!game || game->burial_tail_unit_plus1 <= 0) {
    return;
  }
  ColonizeUnit* u = units_get(&game->units, game->burial_tail_unit_plus1 - 1);
  game->burial_tail_unit_plus1 = 0;
  if (!u || !u->active || u->x != lcr_x || u->y != lcr_y) {
    g_units_wake_deferred_id = -1;
    game_after_unit_action(game);
    return;
  }
  const bool stepped = game->burial_tail_stepped;
  const bool count_changed = units_active_count(&game->units) != game->burial_tail_units_before;
  game_after_unit_tail_post_lcr(
    game, u, u, stepped, count_changed, stepped && u->nation_id == game->human_nation, u->x, u->y
  );
}

void game_after_unit_action(ColonizeGameState* game) {
  game_after_unit_tail(game, false);
}

void game_after_unit_step(ColonizeGameState* game) {
  game_after_unit_tail(game, true);
}

bool game_key_move_delta(ColonizeKey key, int* out_dx, int* out_dy) {
  int dx = 0;
  int dy = 0;
  switch (key) {
    case COLONIZE_KEY_UP:
    case COLONIZE_KEY_KP8:
      dy = -1;
      break;
    case COLONIZE_KEY_DOWN:
    case COLONIZE_KEY_KP2:
      dy = 1;
      break;
    case COLONIZE_KEY_LEFT:
    case COLONIZE_KEY_KP4:
      dx = -1;
      break;
    case COLONIZE_KEY_RIGHT:
    case COLONIZE_KEY_KP6:
      dx = 1;
      break;
    case COLONIZE_KEY_KP7:
      dx = -1;
      dy = -1;
      break;
    case COLONIZE_KEY_KP9:
      dx = 1;
      dy = -1;
      break;
    case COLONIZE_KEY_KP1:
      dx = -1;
      dy = 1;
      break;
    case COLONIZE_KEY_KP3:
      dx = 1;
      dy = 1;
      break;
    default:
      return false;
  }
  if (out_dx) {
    *out_dx = dx;
  }
  if (out_dy) {
    *out_dy = dy;
  }
  return true;
}

/* ===== Port-only unit group (Shift-pick in the tile stack picker) ===== */

static bool game_unit_group_member_ok(const ColonizeGameState* game, const ColonizeUnit* u) {
  return game_unit_selectable(game, u) && u->orders == UNITS_ORDER_NONE && !u->automated;
}

bool game_unit_group_has(const ColonizeGameState* game, int uid) {
  for (int i = 0; i < game->unit_group_count; ++i) {
    if (game->unit_group[i] == uid) {
      return true;
    }
  }
  return false;
}

void game_unit_group_clear(ColonizeGameState* game) {
  game->unit_group_count = 0;
  game->unit_group_escort = false;
  game->unit_group_order = GAME_GROUP_ORDER_NONE;
  game->unit_group_next = 0;
}

/* Drop members that a single order could no longer reach (dead, out of moves,
 * standing orders, Go To under way). */
static void game_unit_group_prune(ColonizeGameState* game) {
  int n = 0;
  for (int i = 0; i < game->unit_group_count; ++i) {
    if (game_unit_group_member_ok(game, units_get_const(&game->units, game->unit_group[i]))) {
      game->unit_group[n++] = game->unit_group[i];
    }
  }
  game->unit_group_count = n;
}

/* The picker's units wake the way a plain pick wakes one (game_click_activate_unit). */
void game_unit_group_set(ColonizeGameState* game, const int* ids, int n, bool escort) {
  game_unit_group_clear(game);
  if (!game->units_ok) {
    return;
  }
  game->unit_group_escort = escort;
  for (int i = 0; i < n && i < UNITS_TILE_STACK_MAX; ++i) {
    units_wake(&game->units, ids[i]);
    game->unit_group[game->unit_group_count++] = ids[i];
  }
  game_unit_group_prune(game);
  if (game->unit_group_count > 0) {
    game_select_unit(game, game->unit_group[0]);
  }
}

/* The next member waits until the previous one's order has played out: its
 * popups answered, its Go To walked, no screen or end of turn in the way. */
static bool game_unit_group_can_step(const ColonizeGameState* game) {
  if (game_modal_open(game) || ai_popup_busy(&game->ai_popups) || game_screen_owns_display(game) ||
      turn_processor_active(&game->turn_proc) || game->turn_flow_deferred) {
    return false;
  }
  /* Only a member's walk holds the fan-out: a non-member the rotation picked
   * next would keep the group order (and its fast slide) alive. */
  const ColonizeUnit* sel = units_get_const(&game->units, game->units.selected_id);
  return !(sel && sel->active && sel->moves > 0 && units_orders_follow_goto(sel->orders) &&
           game_unit_group_has(game, sel->id));
}

static void game_unit_group_step(ColonizeGameState* game) {
  while (game->unit_group_order != GAME_GROUP_ORDER_NONE) {
    if (!game_unit_group_can_step(game)) {
      return;
    }
    if (game->unit_group_next >= game->unit_group_count) {
      game->unit_group_order = GAME_GROUP_ORDER_NONE;
      break;
    }
    const int uid = game->unit_group[game->unit_group_next++];
    const ColonizeUnit* u = units_get_const(&game->units, uid);
    if (!game_unit_group_member_ok(game, u)) {
      continue;
    }
    const int ux = u->x;
    const int uy = u->y;
    game->units.selected_id = uid;
    game->view_pieces_mode = false;
    game->map_cursor_x = ux;
    game->map_cursor_y = uy;
    game->unit_group_dispatching = true;
    switch (game->unit_group_order) {
      case GAME_GROUP_ORDER_ACTION:
        (void)game_apply_map_menu_action(game, (MapMenuAction)game->unit_group_arg0);
        break;
      case GAME_GROUP_ORDER_MOVE:
        (void)game_try_unit_move(game, ux + game->unit_group_arg0, uy + game->unit_group_arg1);
        break;
      case GAME_GROUP_ORDER_GOTO:
        if (ux != game->unit_group_arg0 || uy != game->unit_group_arg1) {
          (void)game_issue_goto(game, uid, game->unit_group_arg0, game->unit_group_arg1);
        }
        break;
      default:
        break;
    }
    game->unit_group_dispatching = false;
  }
  game_unit_group_prune(game);
  if (game->unit_group_count > 0) {
    game_select_unit(game, game->unit_group[0]);
  }
}

/* ORDERS rows that act on the selected unit; Activate / Wait and the trade-route
 * editors do not, and Plan Pioneer turns the improvement rows into plan edits. */
static bool game_unit_group_action_fans_out(const ColonizeGameState* game, int action) {
  return !game->pioneer_plan_view && action >= MAP_MENU_ACTION_BUILD_COLONY &&
    action <= MAP_MENU_ACTION_AUTOMATE && action != MAP_MENU_ACTION_TRADE_CREATE &&
    action != MAP_MENU_ACTION_TRADE_EDIT && action != MAP_MENU_ACTION_TRADE_DELETE;
}

/* Ctrl-pick column: the active member leads and takes the order; every other
 * member of its domain Escorts it (UNITS_ORDER_FOLLOW) and moves with it.
 * Members that cannot escort keep the plain fan-out. */
static void game_unit_group_form_column(ColonizeGameState* game) {
  const int lead_id = game->units.selected_id;
  int n = 0;
  game->unit_group[n++] = lead_id;
  for (int i = 0; i < game->unit_group_count; ++i) {
    const int uid = game->unit_group[i];
    if (uid != lead_id && !units_follow_unit(&game->units, uid, lead_id)) {
      game->unit_group[n++] = uid;
    }
  }
  game->unit_group_count = n;
}

bool game_unit_group_order(ColonizeGameState* game, GameUnitGroupOrder kind, int a, int b) {
  if (!game || game->unit_group_count <= 0 || game->unit_group_dispatching ||
      game->unit_group_order != GAME_GROUP_ORDER_NONE ||
      !game_unit_group_has(game, game->units.selected_id) ||
      (kind == GAME_GROUP_ORDER_ACTION && !game_unit_group_action_fans_out(game, a))) {
    return false;
  }
  if (game->unit_group_escort &&
      (kind == GAME_GROUP_ORDER_GOTO || kind == GAME_GROUP_ORDER_MOVE ||
       (kind == GAME_GROUP_ORDER_ACTION &&
        (a == MAP_MENU_ACTION_GOTO_PLACE || a == MAP_MENU_ACTION_GOTO_PORT)))) {
    game_unit_group_form_column(game);
  }
  game->unit_group_order = kind;
  game->unit_group_arg0 = a;
  game->unit_group_arg1 = b;
  game->unit_group_next = 0;
  game_unit_group_step(game);
  return true;
}

/* Per frame: finish a fan-out parked behind a popup / Go To, else keep the group
 * only while its lead is the active unit (any other pick or View Pieces ends it). */
void game_unit_group_service(ColonizeGameState* game) {
  if (!game || game->unit_group_count <= 0) {
    return;
  }
  if (!game->units_ok || turn_processor_active(&game->turn_proc)) {
    game_unit_group_clear(game);
    return;
  }
  if (game->unit_group_order != GAME_GROUP_ORDER_NONE) {
    game_unit_group_step(game);
    return;
  }
  game_unit_group_prune(game);
  if (!game_unit_group_has(game, game->units.selected_id)) {
    game_unit_group_clear(game);
  }
}
