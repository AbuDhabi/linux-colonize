#ifndef COLONIZE_CORE_GAME_LOOP_INTERNAL_H
#define COLONIZE_CORE_GAME_LOOP_INTERNAL_H

/*
 * Stage seams for game_loop.c's three dispatchers:
 *   game_update  -> game_update_* stages (GameUpdateStep)
 *   game_try_unit_move -> game_move_* stages (GameMoveStep)
 *   game_render  -> game_render_* stages (mostly void, some bool "claimed?")
 * ColonizeGameState is fully defined in core/game_dialogs.h (included by
 * game_loop.c), so tests can build a real instance. See core/internal.h for
 * the COLONIZE_INTERNAL / COLONIZE_TESTING pattern this follows.
 */

#include "core/ai_euro.h"
#include "core/dos_rng.h"
#include "core/game_dialogs.h"
#include "core/internal.h"
#include "core/world.h"
#include "core/window_log.h"

/*
 * The live game's ColonizeWorld view (port_bugs.md #1110): every game_loop_* /
 * game_dialogs sim call builds its world here instead of a hand-written
 * literal. A pool whose load flag is false is NULL (units_ok, world_map_ok,
 * col1_ok, europe_ok); the colony pool is embedded storage and always set.
 * rng is the human move stream with the FUN_465b reseed word (raw 75649).
 * ai_popups / messages stay NULL: callees that show dialogs take the queue
 * as their own argument.
 */
static inline ColonizeWorld game_world(ColonizeGameState* game) {
  ColonizeWorld w = world_make(
    game->units_ok ? &game->units : NULL, &game->colonies,
    game->world_map_ok ? &game->world_map : NULL, game->col1_ok ? &game->col1 : NULL,
    game->col1_ok, &game->move_rng, game->europe_ok ? &game->europe : NULL
  );
  w.rng_reseed = dos_rng_04ca_word(game->ai_rng_seed); /* 465b overspend 04ca */
  w.rng_reseed_set = true;
  w.human_nation = game->human_nation;
  return w;
}

/* DS:0x5383 bit 5 (head.game_options.cheats_enabled): the DOS cheat gate
 * (FUN_2b5a_3094 toggles it; FUN_74a4_0000 / FUN_75c2_0940 derive the CHEAT
 * menu from it; FUN_38fd_4f6e gates the Europe $ [ ] keys). port_bugs.md #1169. */
static inline bool game_cheats_enabled(const ColonizeGameState* game) {
  return game->col1_ok && game->col1.head.game_options.cheats_enabled;
}

/* Render paths hold a const game; their callees only read the pools. */
static inline ColonizeWorld game_world_const(const ColonizeGameState* game) {
  return game_world((ColonizeGameState*)game);
}

typedef enum GameMoveStep {
  GAME_MOVE_CONTINUE = 0,  /* fall through to the next stage of game_try_unit_move */
  GAME_MOVE_RETURN_TRUE,   /* game_try_unit_move returns true immediately */
  GAME_MOVE_RETURN_FALSE   /* game_try_unit_move returns false immediately */
} GameMoveStep;

typedef enum GameUpdateStep {
  GAME_UPDATE_CONTINUE = 0, /* fall through to the next step of game_update */
  GAME_UPDATE_RETURN_TRUE, /* game_update returns true immediately */
  GAME_UPDATE_RETURN_FALSE /* game_update returns false immediately (quit) */
} GameUpdateStep;

#ifdef COLONIZE_TESTING
bool game_move_is_near_human(
  const ColonizeGameState* game, const ColonizeUnit* mover, const ColonizeWorldMap* map,
  int x, int y
);
COLONIZE_INTERNAL void game_move_watch_w(
  const ColonizeWorld* w,
  void* user,
  int unit_id,
  int from_x,
  int from_y,
  int to_x,
  int to_y
);
/* Compat shim: kept — registered by name as the ColonizeUnitsMoveWatchFn
 * callback (units_set_move_watch), so its signature is fixed by that
 * typedef and cannot move to ColonizeWorld. */
COLONIZE_INTERNAL void game_move_watch(
  void* user,
  const ColonizeUnitPool* pool,
  const ColonizeWorldMap* map,
  const ColonizeColonyPool* colonies,
  int unit_id,
  int from_x,
  int from_y,
  int to_x,
  int to_y
);
void game_render_modal_overlays(const ColonizeGameState* game, ColonizeFramebuffer8* framebuffer);
GameMoveStep game_move_passenger_unload(
  ColonizeGameState* game, ColonizeUnit* selected, int sid, int dest_x, int dest_y
);
GameMoveStep game_move_sea_unit(
  ColonizeGameState* game, ColonizeUnit* selected, int sid, int dest_x, int dest_y
);
GameMoveStep game_move_native_prompts(
  ColonizeGameState* game, ColonizeUnit* selected, int sid, int dest_x, int dest_y
);
GameMoveStep game_move_colony_prompts(
  ColonizeGameState* game, ColonizeUnit* selected, int sid, int dest_x, int dest_y
);
GameMoveStep game_move_commit(
  ColonizeGameState* game, ColonizeUnit* selected, int sid, int dest_x, int dest_y
);
GameUpdateStep game_update_services(
  ColonizeGameState* game, const ColonizeInputState* input, uint32_t dt_ms
);
void game_quit_ask_service(ColonizeGameState* game);
GameUpdateStep game_update_unit_pacer(
  ColonizeGameState* game, const ColonizeInputState* input, uint32_t dt_ms
);
GameUpdateStep game_update_report_screen(ColonizeGameState* game, const ColonizeInputState* input);
GameUpdateStep game_update_colony_screen(ColonizeGameState* game, const ColonizeInputState* input);
GameUpdateStep game_update_europe_screen(ColonizeGameState* game, const ColonizeInputState* input);
GameUpdateStep game_update_pedia_screen(ColonizeGameState* game, const ColonizeInputState* input);
GameUpdateStep game_update_debug_atlas_screen(ColonizeGameState* game, const ColonizeInputState* input);
GameUpdateStep game_update_title_menu(ColonizeGameState* game, const ColonizeInputState* input);
GameUpdateStep game_update_map_menu_bar(ColonizeGameState* game, const ColonizeInputState* input);
GameUpdateStep game_update_map_keys(ColonizeGameState* game, const ColonizeInputState* input);
void game_render_begin_menu(const ColonizeGameState* game, ColonizeFramebuffer8* framebuffer);
/* Window log strip line fitter: drops the least interesting words (keeping the
 * first two, the last two and any {emphasised} one) until the line fits
 * `avail` px, collapsing each dropped run into "...". */
void window_log_fit_line(
  const ColonizeFont* font, const char* text, int avail, char* out, size_t out_size
);
/* Word-wraps one log entry over at most max_lines rows of `avail` px, eliding
 * whatever is left into the last row. Returns the rows used. */
int window_log_wrap(
  const ColonizeFont* font, const char* text, int avail, int max_lines,
  char out[][WINDOW_LOG_LINE_LEN]
);
bool game_render_fullscreen_takeover(
  const ColonizeGameState* game, ColonizeFramebuffer8* framebuffer, ColonizePalette* palette
);
void game_render_select_palette(
  const ColonizeGameState* game, const ColonizeFramebuffer8* framebuffer, ColonizePalette* palette,
  uint32_t render_log_counter
);
bool game_render_screen(
  const ColonizeGameState* game, ColonizeFramebuffer8* framebuffer, ColonizePalette* palette
);
void game_render_map_composite(
  const ColonizeGameState* game, ColonizeFramebuffer8* framebuffer, int map_zoom, int view_x,
  int view_y, int view_cols, int view_rows
);
void game_render_map_overlays(
  const ColonizeGameState* game, ColonizeFramebuffer8* framebuffer, int view_x, int view_y,
  int view_cols, int view_rows, int screen_tile_px
);
void game_render_map_panel(
  const ColonizeGameState* game, ColonizeFramebuffer8* framebuffer, int view_x, int view_y,
  int view_cols, int view_rows
);
void game_render_map_dialogs(
  const ColonizeGameState* game, ColonizeFramebuffer8* framebuffer, ColonizePalette* palette
);
void game_render_map(
  const ColonizeGameState* game, ColonizeFramebuffer8* framebuffer, ColonizePalette* palette
);
#endif /* COLONIZE_TESTING */


/* ===== Cross-file seams of the game_loop.c split (2026-09-23) =====
 * game_loop.c was 15k lines; it is now split into game_loop{,_menus,_saveload,
 * _render,_orders,_colony,_eot,_update}.c. The declarations below are the
 * symbols used across those files; everything else stayed `static` in its own
 * file. Code moved verbatim — these are the only de-static'd names.
 * ===================================================================== */

/* Map-zoom geometry + hidden-terrain pacing, shared by the split files. */
#define MAP_ZOOM_MAX 3
#define MAP_ZOOM_NATIVE_TILE 16
#define MAP_ZOOM_MAX_VIEW_COLS (15 << MAP_ZOOM_MAX)
#define MAP_ZOOM_MAX_VIEW_ROWS (12 << MAP_ZOOM_MAX)
#define HIDDEN_TERRAIN_STEP_MS 700u

void blit_map_sprite(
  const ColonizeSpriteSheet* sheet,
  int sprite_index,
  ColonizeFramebuffer8* framebuffer,
  int screen_tile_x,
  int screen_tile_y,
  int tile_w,
  int tile_h,
  int origin_x,
  int origin_y
);
void blit_map_sprite_fill_mask_holes(
  const ColonizeSpriteSheet* fill_sheet,
  int fill_index,
  const ColonizeSpriteSheet* mask_sheet,
  int mask_index,
  ColonizeFramebuffer8* framebuffer,
  int screen_tile_x,
  int screen_tile_y,
  int tile_w,
  int tile_h,
  int origin_x,
  int origin_y
);
void blit_map_sprite_offset(
  const ColonizeSpriteSheet* sheet,
  int sprite_index,
  ColonizeFramebuffer8* framebuffer,
  int screen_tile_x,
  int screen_tile_y,
  int tile_w,
  int tile_h,
  int origin_x,
  int origin_y,
  int pixel_ox,
  int pixel_oy
);
void blit_map_sprite_where_dest(
  const ColonizeSpriteSheet* sheet,
  int sprite_index,
  ColonizeFramebuffer8* framebuffer,
  int screen_tile_x,
  int screen_tile_y,
  int tile_w,
  int tile_h,
  int origin_x,
  int origin_y,
  uint8_t match_color
);
const ColonizeSpriteSheet* europe_menu_decoration(const ColonizeGameState* game);
/*
 * Geometry of the open Europe list dialog (Recruit / Train / Purchase / dock, and the
 * @REALLYBUY confirm): the FUN_6f74_14c6 sizes and the FUN_6f74_1b7c / 1198 / 1a78 row,
 * prose and footer positions (docs/popups.md "Europe in-screen menus"). Shared by the
 * renderer, the click hit-test and tests/smoke/test_ai_popup.c.
 */
typedef struct EuropeMenuLayout {
  int rows;
  int dialog_x;
  int dialog_y;
  int dialog_w;
  int dialog_h;
  int glyph_h; /* FUN_6f74_0f16 of the dialog font */
  int row_h; /* option pitch, glyph_h + box[+0x46] */
  int row_dx; /* box[+0x22]: row text indent past the margin (8 list menus, 4 default) */
  int text_x; /* prose origin x = frame + 3 wood + box[+0x48] = 2 */
  int prose_y;
  int prose_w; /* wrap width, content - 4 */
  int prose_h;
  int list_y0; /* top of row 0's selection bar; row text sits one px lower */
  bool tiny; /* dialog font is FONTTINY (@smallfont) */
  bool help_footer; /* DS:0x1f66: "(F1 for Help)" line */
  /* MSS decoration, NULL when this menu has none or it does not fit. */
  const ColonizeSpriteSheet* graphic;
  int graphic_x;
  int graphic_y;
} EuropeMenuLayout;
bool europe_menu_layout(
  const ColonizeGameState* game, int fb_w, int fb_h, EuropeMenuLayout* out
);
int europe_menu_row_at(const ColonizeGameState* game, int mx, int my);
int europe_ship_icon_sprite(const ColonizeUnitPool* units, const EuropeHarborShip* ship);
bool game_apply_map_menu_action(ColonizeGameState* game, MapMenuAction action);
/* Port-only Shift-pick unit group (game_loop_orders.c): an order given while the
 * group's lead is active is replayed to each member in turn. */
typedef enum GameUnitGroupOrder {
  GAME_GROUP_ORDER_NONE = 0,
  GAME_GROUP_ORDER_ACTION, /* a = MapMenuAction (ORDERS row or hotkey) */
  GAME_GROUP_ORDER_MOVE,   /* a, b = direction key delta */
  GAME_GROUP_ORDER_GOTO    /* a, b = go-to drag target tile */
} GameUnitGroupOrder;
void game_unit_group_set(ColonizeGameState* game, const int* ids, int n, bool escort);
void game_unit_group_clear(ColonizeGameState* game);
bool game_unit_group_has(const ColonizeGameState* game, int uid);
/* False: no group order (the caller issues it to the selected unit alone). */
bool game_unit_group_order(ColonizeGameState* game, GameUnitGroupOrder kind, int a, int b);
void game_unit_group_service(ColonizeGameState* game);
void game_bind_combat_analysis(ColonizeGameState* game);
void game_center_on_selected_unit(ColonizeGameState* game);
void game_cheat_advance_revolution(ColonizeGameState* game);
void game_cheat_memory_check(ColonizeGameState* game);
void game_cheat_test_routine(ColonizeGameState* game);
void game_cheat_toggle_colony_sites(ColonizeGameState* game);
void game_cheat_toggle_strategy(ColonizeGameState* game);
void game_colony_apply_dock_order(
  ColonizeGameState* game,
  ColonyScreenView* csv,
  ColonyDockOrderAction action
);
bool game_colony_apply_outside_role(
  const ColonizeColonyPool* pool,
  ColonizeColony* colony,
  ColonizeUnitPool* units,
  int unit_id,
  int role
);
void game_colony_area_tile_drop(
  ColonizeGameState* game,
  ColonizeColony* colony,
  const ColonizeWorldMap* cmap,
  int tile_index
);
/* @INDIANLAND answered (offer / take): re-run the plot drop past the gate. */
void game_colony_plot_land_resume(ColonizeGameState* game, int tile_index);
/* MOD_COLONY_GOVERNOR: the @MODGOVERNOR picker for the viewed colony. */
void game_colony_open_governor(ColonizeGameState* game, const ColonizeColony* colony);
void game_colony_assign_building_drop(ColonizeGameState* game, int building_index);
ColoniesBuildableOpts game_colony_buildable_opts(const ColonizeGameState* game);
void game_colony_commit_construction(ColonizeGameState* game, int bid);
/* Shift pick: queue behind the current project, keep the picker open. */
void game_colony_queue_construction(ColonizeGameState* game, int bid);
void game_colony_relist_construction(ColonizeGameState* game, int bid);
void game_colony_commit_job(ColonizeGameState* game, ColonizeColony* colony, int job);
/* The jobs menu (FUN_2f2b_348c, param 0) for the selected colonist, `tile_index` his plot or
 * -1, with its build-up side effects (port_bugs.md #1205). */
void game_colony_open_jobs(
  ColonizeGameState* game, ColonizeColony* colony, const ColonizeWorldMap* cmap, int tile_index
);
void game_colony_drag_begin_cargo(ColonizeGameState* game, int cargo_type);
/* @HOWMUCH2 for unloading hold `hold` of the selected transport (FUN_2f2b_4da6 '_'). */
void game_colony_open_unload_prompt(
  ColonizeGameState* game, const ColonizeColony* colony, int hold
);
/* FUN_2f2b_4da6: unload the first hold of `cargo` from the selected transport into the
 * viewed colony (ask_amount: @HOWMUCH2 first), then its gold bar. */
void game_colony_unload_cargo(
  ColonizeGameState* game, const ColonizeColony* colony, int cargo, bool ask_amount
);
/* 4da6's gold bar "qty cargo @CMESSAGE 2 colony" for `moved` (> 0) units ashore. */
void game_colony_unload_bar(ColonizeGameState* game, int cargo, int moved);
void game_colony_drag_begin_colonist(ColonizeGameState* game, int colonist_index);
void game_colony_drag_begin_hold(ColonizeGameState* game, int hold_index);
void game_colony_drag_begin_outside(ColonizeGameState* game, int unit_id);
bool game_colony_drag_drop(
  ColonizeGameState* game,
  ColonizeColony* colony,
  const ColonizeWorldMap* cmap,
  int mx,
  int my,
  bool shift
);
void game_colony_fence_drop(ColonizeGameState* game, ColonizeColony* colony);
/* The drag-drop stockade arm; unit_id = the dragged fence unit, -1 for a colonist. */
void game_colony_stockade_drop(ColonizeGameState* game, ColonizeColony* colony, int unit_id);
bool game_colony_request_eject(
  ColonizeGameState* game,
  int colonist_index,
  int role
);
void game_colony_select_colonist(ColonizeGameState* game, int colonist_index);
void game_colony_select_outside(ColonizeGameState* game, int unit_id);
/* Colony-screen cheat keys, FUN_2f2b_6372 tail (game_loop_colony.c). */
bool game_colony_cheat_key(
  ColonizeGameState* game, ColonizeColony* colony, ColonyScreenView* csv, char ch
);
bool game_colony_cheat_produce(ColonizeGameState* game, ColonizeColony* colony);
void game_commit_new_campaign(ColonizeGameState* game);
void game_do_end_turn(ColonizeGameState* game);
/* Autoplay / demo (game_loop_demo.c). FUN_1c0c_0006 counts 60.877 Hz ticks;
 * under DS:0x826 a key wait or dialog gives up after 0x78 of them
 * (FUN_1262_0060 raw 2917-2920, FUN_6f74_2580 raw 117068-117074). */
#define GAME_DEMO_TICKS_MS(t) ((uint32_t)((uint64_t)(t) * 1000000u / 60877u))
#define GAME_AUTOPLAY_DIALOG_MS GAME_DEMO_TICKS_MS(0x78u)
void game_autoplay_watch(
  void* user, int nation_id, int unit_id, AiEuroWatchPhase phase, bool unit_done
);
const ColonizeInputState* game_autoplay_filter_input(
  ColonizeGameState* game, const ColonizeInputState* input, ColonizeInputState* scratch
);
void game_autoplay_after_turn(ColonizeGameState* game);
void game_demo_start(ColonizeGameState* game);
void game_demo_after_new_campaign(ColonizeGameState* game);
bool game_end_turn_prompt_active(const ColonizeGameState* game);
void game_enqueue_war_scored_choice(ColonizeGameState* game);
void game_enter_colony_at_cursor(ColonizeGameState* game);
void game_europe_deliver_bound_ships(ColonizeGameState* game);
void game_register_europe_spawn_reservation(ColonizeGameState* game);
bool game_europe_drag_drop(ColonizeGameState* game, int mx, int my, bool shift);
EuropeHitResult game_europe_hit(const ColonizeGameState* game, int mx, int my);
bool game_europe_menu_confirm(ColonizeGameState* game);
void game_europe_request_sail(ColonizeGameState* game, int hidx);
void game_finish_end_turn(ColonizeGameState* game, const ColonizeTurnResult* result);
int game_fog_nation(const ColonizeGameState* game);
/* mods.current_vision: the veil is drawn this frame (game_loop.c). */
bool game_current_vision_on(const ColonizeGameState* game);
/* CHEAT Set Human Player (DOS case 0x66), nation 0..3; see game_loop_saveload.c. */
bool game_cheat_set_human(ColonizeGameState* game, int n, char* err, size_t err_size);
/* Capture the live world into game->col1 / reload it in place (the Set Human and hot-seat
 * rebind; game_loop_saveload.c). */
bool game_capture_col1(ColonizeGameState* game, char* err, size_t err_size);
bool game_reload_live_col1(ColonizeGameState* game, char* err, size_t err_size);
/* Hot-seat: rebind to turn_proc.handoff_nation (docs/hotseat.md). */
void game_hotseat_handoff(ColonizeGameState* game);
/* Hot-seat: power n takes the controls (rebind unless already bound) and
 * gets its @MULTINEXT. Also the first turn of a new hot-seat game. */
void game_hotseat_begin_turn(ColonizeGameState* game, int n);
bool game_fortify_treaty_confirm(ColonizeGameState* game, int uid);
void game_handle_report_fkey(ColonizeGameState* game, ColonizeKey key);
void game_open_score_report(ColonizeGameState* game);
void game_apply_set_report(ColonizeGameState* game, int nation);
const ColonizeSpriteSheet* game_icons(const ColonizeGameState* game);
int game_issue_goto(ColonizeGameState* game, int uid, int dest_x, int dest_y);
void game_join_colony_order(ColonizeGameState* game);
char game_key_letter(ColonizeKey key);
bool game_key_move_delta(ColonizeKey key, int* out_dx, int* out_dy);
const char* game_labels_misc_or(int row, const char* fallback);
void game_map_click_dispatch(ColonizeGameState* game, int mx, int my);
int game_map_zoom_clamp(int zoom);
void game_map_zoom_set(ColonizeGameState* game, int zoom);
int game_map_zoom_tile_px(int zoom);
void game_map_zoom_view_size(int zoom, int* out_cols, int* out_rows);
bool game_names_row(
  const ColonizeGameState* game,
  const char* section,
  int row,
  char* out,
  size_t out_size
);
void game_open_cheat_create_unit(ColonizeGameState* game);
void game_open_cheat_debug_flags(ColonizeGameState* game);
void game_open_cheat_kill_indians(ColonizeGameState* game);
void game_open_cheat_set_human(ColonizeGameState* game);
void game_open_cheat_setview(ColonizeGameState* game);
void game_open_cheat_sound_test(ColonizeGameState* game);
void game_open_debug_atlas(ColonizeGameState* game);
void game_open_pedia_list(ColonizeGameState* game, PediaCategory category);
void game_open_save_load(ColonizeGameState* game, SaveLoadMode mode);
void game_open_terrain_pedia_at_cursor(ColonizeGameState* game);
bool game_order_fortify(ColonizeGameState* game, int uid);
void game_order_return_europe(ColonizeGameState* game);
int game_owned_unit_at(const ColonizeGameState* game, int x, int y);
const ColonizeFont* game_pedia_font(const ColonizeGameState* game);
const ColonizeFont* game_popup_font(const ColonizeGameState* game);
const ColonizeFont* save_load_font(const ColonizeGameState* game);
uint32_t game_pick_rng_seed(const ColonizeGameState* game, uint32_t fallback);
void game_refresh_orders_menu(ColonizeGameState* game);
void game_retire_after_score(ColonizeGameState* game);
bool game_screen_owns_display(const ColonizeGameState* game);
void game_select_tile(ColonizeGameState* game, int x, int y);
/* The View Pieces command (FUN_2b5a_0902): tile select that keeps the left
 * unit as the next scan's re-test (rotation_retest_id). */
void game_enter_view_pieces(ColonizeGameState* game, int x, int y);
/* The V key / VIEW menu row alone: FUN_2b5a_0902 never scrolls (#1755). */
void game_enter_view_pieces_in_place(ColonizeGameState* game, int x, int y);
void game_status_from_menu_row(
  ColonizeGameState* game,
  const char* section,
  int row,
  char* out,
  size_t out_size
);
void set_status_menu_row(ColonizeGameState* game, const char* section, int row, const char* detail);
void game_trade_route_retarget(ColonizeGameState* game, ColonizeUnit* u);
bool game_trade_route_lane_sail(ColonizeGameState* game, ColonizeUnit* u);
void game_move_arrival_tail(ColonizeGameState* game, ColonizeUnit* u);
void game_column_treasure_offer(ColonizeGameState* game, const int* ids, int n, int x, int y);
void game_ui_drag_clear(ColonizeGameState* game);
void game_ui_drag_set_icon(ColonizeGameState* game, int sprite);
bool game_unit_selectable(const ColonizeGameState* game, const ColonizeUnit* u);
bool game_units_pending_orders(const ColonizeGameState* game);
int game_voyage_ship_count(const ColonizeGameState* game);
int game_voyage_turns(ColonizeGameState* game, int new_world_x);
int game_voyage_turns_for(ColonizeGameState* game, int ships, int new_world_x);
void game_water_cycle_tick(ColonizeGameState* game);
void load_begin_menu(ColonizeGameState* game);
void render_colony_screen(const ColonizeGameState* game, ColonizeFramebuffer8* framebuffer);
void render_europe_screen(const ColonizeGameState* game, ColonizeFramebuffer8* framebuffer);
void render_pedia_screen(const ColonizeGameState* game, ColonizeFramebuffer8* framebuffer);

void game_camera_edge_center(void* user, int x, int y);
/* FUN_112b_0eb6 pacing for the move slide and the combat lunge: 16 frames;
 * total_ms is the time from the first to the last; wait_next waits until a
 * frame after f is due and returns it. */
#define GAME_SLIDE_STEPS 16
COLONIZE_INTERNAL uint32_t game_slide_total_ms(const ColonizeGameState* game);
COLONIZE_INTERNAL int game_slide_wait_next(uint32_t t0, uint32_t total_ms, int f);
void game_popup_camera(void* user, const AiPopupRequest* req);
void game_phantom_lunge(
  void* user, const ColonizeUnitPool* pool, int type_index, int nation_id,
  int from_x, int from_y, int def_x, int def_y
);
void game_combat_watch(
  void* user, const ColonizeUnitPool* pool, int attacker_id, int def_x, int def_y,
  bool lunge_1b0e
);
void game_combat_dissolve(void* user, int phase);
/* DOS FUN_281f_03ea fizzle present, shared by combat outcomes and the two
 * "un-dissolve" reveals (colony building, Continental Congress father). */
/* Centring offset of the last rendered DOS-sized screen (0,0 on the map). */
void game_screen_offset(int* out_x, int* out_y);
/* True when that screen sits on the overland map (game on, big window): a
 * click outside it closes it (game_update). */
bool game_screen_on_map(void);
/* game_modal_open minus the trade route editor, which draws as a screen. */
bool game_modal_over_screen_open(const ColonizeGameState* game);
/* game_modal_open minus the ai popup (a window close puts its confirm in front of it). */
bool game_modal_besides_popup_open(const ColonizeGameState* game);

/* Render + present the current state into *buf, growing it to the live screen
 * size (core/screen_geom.h) first. Pass the same buf/cap statics to
 * game_fizzle_present afterwards. */
bool game_fizzle_snapshot_present(ColonizeGameState* game, uint8_t** buf, size_t* cap);
void game_fizzle_present(ColonizeGameState* game, const uint8_t* before);
void game_congress_reveal_new_father(ColonizeGameState* game, int ff_index);
/* FUN_6f30_0062 tail: present the frame + plate (FUN_281f_00e2), then fizzle
 * the picture in (FUN_281f_03ea(8)). Call right after woodcut_open. */
void game_woodcut_fizzle_in(ColonizeGameState* game);
void game_combat_popup_pump(void* user);

void game_hof_load(ColonizeGameState* game);
void game_hof_save(const ColonizeGameState* game);
int game_hof_insert(ColonizeGameState* game, const ColonizeHofEntry* entry);

/* FUN_479b raw 76477-76484: crown Man-O-War exemption from the WoI Europe
 * gate (port_bugs.md #870). */
bool game_ship_woi_europe_exempt(const ColonizeGameState* game, const ColonizeUnit* ship);

#endif /* COLONIZE_CORE_GAME_LOOP_INTERNAL_H */
