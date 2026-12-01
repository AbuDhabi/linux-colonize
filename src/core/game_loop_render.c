#include "core/internal.h"
#include "core/game_loop.h"

/*
 * Split out of game_loop.c (2026-09-23) — code moved verbatim.
 *
 * Sections:
 *  - Map sprite blitting & zoom helpers
 *  - Europe screen rendering
 *  - Colony screen render, asset/palette loading, game_create/destroy
 *
 * Cross-file seams are declared in core/game_loop_internal.h.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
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
#include "core/runtime_ext.h"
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

/* ===================== Map sprite blitting & zoom helpers (blit_map_sprite_offset .. game_pick_rng_seed) ===================== */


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
) {
  if (!sheet || sprite_index < 0 || sprite_index >= sheet->sprite_count) {
    return;
  }
  const ColonizeSprite* tile = &sheet->sprites[sprite_index];
  if (!tile->pixels || tile->width <= 0 || tile->height <= 0) {
    return;
  }
  const int ox = origin_x + screen_tile_x * tile_w + pixel_ox;
  const int oy = origin_y + screen_tile_y * tile_h + pixel_oy;
  ss_blit_sprite(sheet, sprite_index, framebuffer, ox, oy);
}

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
) {
  if (!sheet || sprite_index < 0 || sprite_index >= sheet->sprite_count) {
    return;
  }
  const ColonizeSprite* tile = &sheet->sprites[sprite_index];
  if (!tile->pixels || tile->width <= 0 || tile->height <= 0) {
    return;
  }
  const int cox = (tile_w - tile->width) / 2;
  const int coy = (tile_h - tile->height) / 2;
  const int ox = origin_x + screen_tile_x * tile_w + cox;
  const int oy = origin_y + screen_tile_y * tile_h + coy;
  ss_blit_sprite_where_dest(sheet, sprite_index, framebuffer, ox, oy, match_color);
}

/*
 * Fill terrain into a fog dither mask's colour-0 holes ONLY — i.e. the pixels
 * the mask sprite itself painted 0, not every colour-0 pixel already in the
 * tile. A plain where-dest==0 fill also hits black pixels inside overlays
 * drawn earlier (resource sprites at the fog edge got neighbour-terrain
 * pixels splattered into their dark outlines — "corrupted palette").
 */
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
) {
  if (!fill_sheet || !mask_sheet || !framebuffer || !framebuffer->pixels ||
      fill_index < 0 || fill_index >= fill_sheet->sprite_count ||
      mask_index < 0 || mask_index >= mask_sheet->sprite_count) {
    return;
  }
  const ColonizeSprite* fill = &fill_sheet->sprites[fill_index];
  const ColonizeSprite* mask = &mask_sheet->sprites[mask_index];
  if (!fill->pixels || !mask->pixels || fill->width <= 0 || mask->width <= 0) {
    return;
  }
  const int tx0 = origin_x + screen_tile_x * tile_w;
  const int ty0 = origin_y + screen_tile_y * tile_h;
  const int mox = (tile_w - mask->width) / 2;
  const int moy = (tile_h - mask->height) / 2;
  const int fox = (tile_w - fill->width) / 2;
  const int foy = (tile_h - fill->height) / 2;
  for (int my = 0; my < mask->height; ++my) {
    const int py = ty0 + moy + my;
    if (py < 0 || py >= framebuffer->height) {
      continue;
    }
    for (int mx = 0; mx < mask->width; ++mx) {
      const int px = tx0 + mox + mx;
      if (px < 0 || px >= framebuffer->width) {
        continue;
      }
      if (mask->pixels[my * mask->width + mx] != 0) {
        continue; /* only the mask's colour-0 holes take fill */
      }
      const int fx = px - (tx0 + fox);
      const int fy = py - (ty0 + foy);
      if (fx < 0 || fy < 0 || fx >= fill->width || fy >= fill->height) {
        continue;
      }
      const uint8_t c = fill->pixels[fy * fill->width + fx];
      if (c == COLONIZE_SS_TRANSPARENT) {
        continue;
      }
      framebuffer->pixels[py * framebuffer->width + px] = c;
    }
  }
}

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
) {
  if (!sheet || sprite_index < 0 || sprite_index >= sheet->sprite_count) {
    return;
  }
  const ColonizeSprite* tile = &sheet->sprites[sprite_index];
  if (!tile->pixels || tile->width <= 0 || tile->height <= 0) {
    return;
  }
  const int cox = (tile_w - tile->width) / 2;
  const int coy = (tile_h - tile->height) / 2;
  blit_map_sprite_offset(
    sheet,
    sprite_index,
    framebuffer,
    screen_tile_x,
    screen_tile_y,
    tile_w,
    tile_h,
    origin_x,
    origin_y,
    cox,
    coy
  );
}

/*
 * VIEW Zoom In/Out/Level N (FUN_2b5a_0f92: DS:0x184 clamped 0..3). DOS redraws
 * the viewport at 16>>zoom px/tile so 15<<zoom × 12<<zoom tiles fit the same
 * 240×192 area (FUN_6ba1_000c: view_w=0xf<<zoom, view_h=0xc<<zoom, tile_px=
 * 0x10>>zoom). The port composites the wider tile grid at native 16px/tile
 * into an offscreen buffer, then nearest-neighbor-decimates it into the fixed
 * on-screen viewport — same visual result, different graphics pipeline.
 */

/*
 * VIEW ~Hidden Terrain (H): brief pause between each of DOS's three peel
 * passes before auto-advancing to the next. Equivalent-information UI
 * convenience, not a timed DOS value — see docs.
 */

int game_map_zoom_clamp(int zoom) {
  if (zoom < 0) {
    return 0;
  }
  if (zoom > MAP_ZOOM_MAX) {
    zoom = MAP_ZOOM_MAX;
  }
  /*
   * Port-only: the offscreen compositor works at native 16px/tile, so the
   * whole zoomed tile grid has to fit MAP_ZOOM_MAX_VIEW_COLS/ROWS. At the DOS
   * 320x200 every tier fits exactly (15<<3 == 120, 12<<3 == 96); a resized
   * window (core/screen_geom.h) already starts wider at zoom 0, so its
   * deepest tiers drop out rather than composite a half-empty buffer.
   */
  while (zoom > 0 &&
         ((MAP_VIEW_TILE_COLS << zoom) > MAP_ZOOM_MAX_VIEW_COLS ||
          (MAP_VIEW_TILE_ROWS << zoom) > MAP_ZOOM_MAX_VIEW_ROWS)) {
    --zoom;
  }
  return zoom;
}

/* Nominal viewport size in tiles at this zoom tier; DOS 0xf<<zoom / 0xc<<zoom. */
void game_map_zoom_view_size(int zoom, int* out_cols, int* out_rows) {
  zoom = game_map_zoom_clamp(zoom);
  if (out_cols) {
    *out_cols = MAP_VIEW_TILE_COLS << zoom;
  }
  if (out_rows) {
    *out_rows = MAP_VIEW_TILE_ROWS << zoom;
  }
}

/* On-screen pixels per tile at this zoom tier; DOS 0x10>>zoom. */
int game_map_zoom_tile_px(int zoom) {
  return MAP_ZOOM_NATIVE_TILE >> game_map_zoom_clamp(zoom);
}

void game_map_zoom_set(ColonizeGameState* game, int zoom) {
  if (!game) {
    return;
  }
  game->map_zoom = game_map_zoom_clamp(zoom);
}


/* CLI --seed / settings.json seed: fixed campaign RNG (DOS DS:0x83a6 timer
 * word; VR_SEED = 100). 0 is valid when rng_seed_set. */
uint32_t game_pick_rng_seed(const ColonizeGameState* game, uint32_t fallback) {
  if (game && game->config.rng_seed_set) {
    return game->config.rng_seed;
  }
  return fallback ? fallback : 1u;
}
/* ===================== Europe screen rendering (europe_draw_box_border .. render_europe_screen) ===================== */



static void europe_draw_box_border(
  ColonizeFramebuffer8* fb,
  int x,
  int y,
  int w,
  int h,
  uint8_t color
) {
  /* Same edge order fb_rect_outline uses (top, bottom, left, right), so the
   * corner pixels still belong to the vertical edges. */
  fb_rect_outline(fb, x, y, w, h, color, color);
}

/* Two-line header + ship icons inside an Expected/Bound/Loading water box. */
/*
 * port_bugs.md #419: a freshly bought hull has type_index = -1 and only
 * kind_plus1, so every harbor-ship type lookup goes through
 * europe_ship_type_index (never the -1 straight to unit_chrome_corner_for_type,
 * which would miss the 0x0d..0x12 ship range: DOS FUN_112b_01ba puts
 * Caravel/Merchantman TOP_LEFT and Galleon..Man-O-War TOP_RIGHT).
 */

/* The icon sprite of that resolved type (audit GL-3/GL-4: one resolver, one
 * europe_ship_icon_sprite). */
int europe_ship_icon_sprite(const ColonizeUnitPool* units, const EuropeHarborShip* ship) {
  const ColonizeUnitType* ut = units_type(units, europe_ship_type_index(units, ship));
  return ut ? ut->icon_sprite : -1;
}

/* DOS FUN_281f_0100 -> FUN_104b_0318: FONTTINY centred as
 * x + (w>>1) - ((width-1)>>1), floored at 0, one pass, ink 0x45. */
static void europe_header_line(
  const ColonizeFont* font, ColonizeFramebuffer8* fb, int x, int w, int y, const char* s
) {
  if (!font || !s || !s[0]) {
    return;
  }
  x += (w >> 1) - ((font_text_width(font, s) - 1) >> 1);
  font_draw_text_shaded(font, fb, x < 0 ? 0 : x, y, s, (const uint8_t[4]){0, 0x45, 0x45, 0x45});
}

static void europe_render_transit_box(
  const ColonizeGameState* game,
  const ColonizeFont* font,
  ColonizeFramebuffer8* framebuffer,
  int box_x,
  int box_y,
  int box_w,
  int box_h,
  int head_x,
  int head_w,
  const char* line1,
  const char* line2,
  const EuropeHarborShip* ships,
  int count,
  int selected_index
) {
  if (!framebuffer) {
    return;
  }
  const int line_h = font ? (font->max_height > 0 ? (int)font->max_height + 2 : 8) : 8;
  /* DOS FUN_38fd_1382 / 127c / 0f8c: line 1 at y 0x78, line 2 at
   * y 0x79 + FONTTINY[0], both centred over (head_x, head_w). port_bugs.md #1282. */
  europe_header_line(font, framebuffer, head_x, head_w, 0x78, line1);
  if (font) {
    europe_header_line(font, framebuffer, head_x, head_w, 0x79 + (int)font->max_height, line2);
  }

  if (!game || !game->unit_icons_ok || !game->units_ok || count <= 0 || !ships) {
    return;
  }
  EuropeIconFlow f;
  if (!europe_icon_flow_begin(&f, box_x, box_y, box_w, box_h, line_h)) {
    return;
  }
  const ColonizePalette* pal =
    (game->europe_ok && game->europe.background.has_palette) ? &game->europe.background.palette
                                                              : NULL;

  for (int i = 0; i < count; ++i) {
    const int sprite = europe_ship_icon_sprite(&game->units, &ships[i]);
    if (sprite < 0 || sprite >= game->unit_icons.sprite_count) {
      continue;
    }
    int sw = 0;
    int sh = 0;
    europe_icon_flow_size(&game->unit_icons, sprite, &sw, &sh);
    if (!europe_icon_flow_place(&f, sw, sh)) {
      break;
    }
    const int ship_ti = europe_ship_type_index(&game->units, &ships[i]);
    int ship_orders = UNITS_ORDER_NONE;
    if (ships[i].damaged) {
      /* port_bugs.md #1381c: a hull under repair in port wears the repair
       * digit (threshold - counter, no halving off the map) and the red X. */
      const ColonizeUnitType* sty = units_type(&game->units, ship_ti);
      const int badge = unit_chrome_repair_badge_index(
        ship_ti, true, sty ? sty->defense : 0, ships[i].repair_counter, false
      );
      if (badge >= 0) {
        ship_orders = badge;
      }
    }
    unit_chrome_blit_unit_for_palette(
      framebuffer,
      font,
      &game->unit_icons,
      sprite,
      f.x,
      f.y,
      ship_ti,
      game->human_nation,
      ship_orders,
      ships[i].cargo_count > 0,
      ships[i].damaged,
      pal
    );
    if (i == selected_index) {
      /* port_bugs.md: same fixed 18x18 cell frame as every other unit selection. */
      int fx = 0;
      int fy = 0;
      int fw = 0;
      int fh = 0;
      unit_chrome_selection_frame(f.x, f.y, sw, sh, &fx, &fy, &fw, &fh);
      europe_draw_box_border(framebuffer, fx, fy, fw, fh, 14);
    }
    europe_icon_flow_advance(&f, sw);

    /*
     * Everyone riding along shows next to their ship — port_bugs.md: "Colonists
     * embarked on ships arriving from or traveling to the new world on the
     * European Status need to be visible alongside ships." They are still
     * cargo, so they get no selection frame of their own — the ship is what
     * the player clicks — but they do carry the Sentry letter: a passenger is
     * a sentried unit (DOS FUN_38fd_0718 stamps orders 1 on every dock unit,
     * and boarding preserves it), so "no orders" was wrong (port_bugs.md).
     */
    for (int c = 0; c < ships[i].cargo_count && c < EUROPE_SHIP_CARGO_MAX; ++c) {
      const int pax_type = europe_pax_type_index(&game->units, ships[i].cargo_types[c]);
      const int pax_sprite =
        europe_passenger_icon_sprite(&game->units, pax_type, ships[i].cargo_professions[c]);
      if (pax_sprite < 0 || pax_sprite >= game->unit_icons.sprite_count) {
        continue;
      }
      int pw = 0;
      int ph = 0;
      europe_icon_flow_size(&game->unit_icons, pax_sprite, &pw, &ph);
      if (!europe_icon_flow_place(&f, pw, ph)) {
        break;
      }
      unit_chrome_blit_unit_for_palette(
        framebuffer,
        font,
        &game->unit_icons,
        pax_sprite,
        f.x,
        f.y,
        pax_type,
        game->human_nation,
        UNITS_ORDER_SENTRY,
        false,
        false,
        pal
      );
      europe_icon_flow_advance(&f, pw);
    }
  }
}

/*
 * Confirm the highlighted row of whichever Europe menu is open. The dock menu
 * goes through europe_dock_menu_apply_selection with the unit pool so an
 * @ARMOPTIONS row that re-types the immigrant (armed, equipped, blessed) also
 * moves its (236,236) mirror unit; everything else is the plain confirm.
 */
bool game_europe_menu_confirm(ColonizeGameState* game) {
  if (!game) {
    return false;
  }
  EuropeScreen* eu = &game->europe;
  if (eu->menu == EUROPE_MENU_DOCK) {
    const ColonizeWorld w = game_world(game);
    const bool ok = europe_dock_menu_apply_selection_ex_w(&w, game->human_nation);
    if (ok) {
      europe_menu_close(eu);
    }
    return ok;
  }
  /* FUN_38fd_41ce raw 64399-64403: an unaffordable Train row is greyed
   * (FUN_291f_01b6(list, row, 1)) and inert — the dialog stays up and no
   * "need gold" answer exists in DOS. port_bugs.md #566. */
  if (eu->menu == EUROPE_MENU_TRAIN && eu->menu_selection > 0 &&
      !europe_train_affordable(eu, eu->menu_selection - 1)) {
    return false;
  }
  /* FUN_38fd_4b50 raw 64858-64862: an unaffordable Purchase row is greyed
   * and inert the same way — no "need gold" answer exists in DOS.
   * port_bugs.md #754. */
  if (eu->menu == EUROPE_MENU_PURCHASE && !eu->purchase_confirming && eu->menu_selection > 0 &&
      !europe_purchase_affordable(eu, eu->menu_selection - 1)) {
    return false;
  }
  /* FUN_1427_06b4 refusal (@TOOMANYUNITS) for a Recruit / Train / Purchase
   * that would create a unit. Recruit (FUN_38fd_4884 raw 64765-64768) has
   * already zeroed the crosses; Train (FUN_38fd_41ce raw 64432) charges
   * nothing; Purchase (FUN_38fd_4b50 raw 64878-64884) debits the price
   * before the create and keeps it. */
  const bool creates =
    (eu->menu == EUROPE_MENU_RECRUIT && eu->menu_selection > 0 &&
     europe_recruit_affordable(eu)) ||
    (eu->menu == EUROPE_MENU_TRAIN && eu->menu_selection > 0) ||
    (eu->menu == EUROPE_MENU_PURCHASE && eu->purchase_confirming && eu->menu_selection == 0);
  if (creates && game->units_ok && !units_spawn_room(&game->units, game->human_nation)) {
    if (eu->menu == EUROPE_MENU_RECRUIT) {
      eu->current_crosses = 0;
      eu->immigration_pressure = 0;
    } else if (eu->menu == EUROPE_MENU_PURCHASE) {
      europe_nation_gold_add(
        eu, game->col1_ok ? &game->col1 : NULL, game->human_nation,
        -(long)eu->purchase_confirm_cost
      );
      eu->purchase_confirming = false;
    }
    europe_menu_close(eu);
    return true;
  }
  /* The RECRUIT row's pool refill is a `46d4` roll DOS takes off the shared
   * game stream — hand the real rng down (smell audit 2026-09-10 G5). */
  return europe_menu_confirm_ex(eu, &game->move_rng);
}

/*
 * Geometry of the RECRUIT/TRAIN/PURCHASE/DOCK wood popup. Shared by the
 * renderer and the click hit-test so a row the player sees and the row a
 * click lands on cannot drift apart. port_bugs.md: those three popups were
 * keyboard-only because the Europe input path swallowed every click while a
 * menu was open.
 */
/*
 * DOS builds all four of these through the one generic list dialog
 * (FUN_291f_0182 -> FUN_6f74_32a4), which takes its font from the far pointer
 * at DS:0x1f9e/0x1fa0. That global's standing value is DS:0x268a — FONTINTR;
 * startup sets it there (75c2:2306) and the one place that swaps it to
 * FONTTINY (DS:0x89e) puts FONTINTR back straight after. So Recruit, Train,
 * Purchase and the dock-orders menu are FONTINTR, not the FONTSMAL this port
 * was drawing them in (port_bugs.md). Same getter feeds the layout and the
 * renderer so the row pitch the hit-test uses is the row pitch drawn.
 */
static const char* europe_menu_section(int menu);

static bool europe_menu_tiny(const ColonizeGameState* game) {
  /* FUN_6f74_32a4 (viceroy_unpacked.c:117304) swaps the list dialog to FONTTINY
   * (DS:0x89e) when the menu's own section carries @smallfont; stock GAME.TXT
   * has it on @KINGRECRUIT (Train) only, the other three stay on FONTINTR. */
  if (!game || !game->colony_font_ok) {
    return false;
  }
  const ColonizeMsgSection* sec =
    assets_msg_find(&game->messages, europe_menu_section(game->europe.menu));
  for (int i = 0; sec && i < sec->line_count; ++i) {
    if (strcmp(sec->lines[i], "@smallfont") == 0) {
      return true;
    }
  }
  return false;
}

static const ColonizeFont* europe_menu_font(const ColonizeGameState* game) {
  if (!game) {
    return NULL;
  }
  if (europe_menu_tiny(game)) {
    return &game->colony_font;
  }
  return game_popup_font(game);
}

/*
 * GAME.TXT section that carries this menu's prose — and, on its @width line,
 * the frame width DOS lays the list dialog out at.
 */
static const char* europe_menu_section(int menu) {
  switch (menu) {
    case EUROPE_MENU_RECRUIT:
      return "RECRUIT";
    case EUROPE_MENU_TRAIN:
      return "KINGRECRUIT";
    case EUROPE_MENU_PURCHASE:
      return "PURCHASE";
    case EUROPE_MENU_DOCK:
      return "EUROPEARM";
    default:
      return NULL;
  }
}

/*
 * Title prose for the open menu, GAME.TXT verbatim with the {highlight}
 * braces kept (drawn in the highlight ink, as DOS does). %NUMBER0 in
 * @RECRUIT is the passage price.
 */
static void europe_menu_title_prose(const ColonizeGameState* game, char* buf, size_t n) {
  const EuropeScreen* eu = &game->europe;
  /* @REALLYBUY confirm (port_bugs.md #753): "Purchase %STRING0 for %NUMBER0$?" */
  if (eu->menu == EUROPE_MENU_PURCHASE && eu->purchase_confirming) {
    const int pi = eu->purchase_confirm_index;
    const char* name = (pi >= 0 && pi < eu->purchase_count) ? eu->purchase[pi].name : "";
    PopupMsgTokens tok = {0};
    tok.string0 = name;
    tok.number0 = eu->purchase_confirm_cost;
    tok.has_number0 = true;
    popup_msg_fill(
      &game->messages, "REALLYBUY", &tok, "", buf, n
    );
    return;
  }
  const char* section = europe_menu_section(eu->menu);
  const char* fallback = "";
  switch (eu->menu) {
    case EUROPE_MENU_RECRUIT:
    case EUROPE_MENU_TRAIN:
    case EUROPE_MENU_PURCHASE:
    case EUROPE_MENU_DOCK:
      fallback = "";
      break;
    default:
      buf[0] = '\0';
      return;
  }
  /* Join the section's prose lines into one flowing paragraph. */
  char prose[512];
  prose[0] = '\0';
  size_t used = 0;
  const ColonizeMsgSection* sec = assets_msg_find(&game->messages, section);
  for (int i = 0; sec && i < sec->line_count; ++i) {
    const char* ln = sec->lines[i];
    if (popup_msg_is_directive(ln) || !ln[0]) {
      continue;
    }
    if (used > 0 && used + 1 < sizeof(prose)) {
      prose[used++] = ' ';
      prose[used] = '\0';
    }
    const size_t len = strlen(ln);
    if (used + len < sizeof(prose)) {
      memcpy(prose + used, ln, len + 1);
      used += len;
    }
  }
  const char* src = prose[0] ? prose : fallback;
  /* Substitute %NUMBER0 (passage) but KEEP the braces for the ink toggle. */
  size_t o = 0;
  for (size_t i = 0; src[i] && o + 1 < n;) {
    if (strncmp(src + i, "%NUMBER0", 8) == 0) {
      char num[16];
      const int len = snprintf(num, sizeof(num), "%d", eu->recruit_passage);
      if (o + (size_t)len < n) {
        memcpy(buf + o, num, (size_t)len);
        o += (size_t)len;
      }
      i += 8;
      continue;
    }
    buf[o++] = src[i++];
  }
  buf[o] = '\0';
}

/* Pixel width of a string with the {} markup skipped. */

#define EUROPE_PROSE_MAX_LINES 24
#define EUROPE_PROSE_LINE_LEN 256

/*
 * Word-wrap and (when fb != NULL) draw prose at (x,y) within w, returning the
 * height used. {…} spans take the highlight ink and the state carries across
 * words and lines, like DOS's dialog text writer (FUN_6f74_0538), shaded like
 * every dialog caption (popup_draw_text_markup, port_bugs.md #1191).
 *
 * Audit GL-8: the wrap engine and the brace-run drawer were private copies of
 * popup_wrap_text / popup_draw_text_markup. They are now those two — verified
 * pixel- and height-identical over the four GAME.TXT strings this screen shows
 * (@RECRUIT, @KINGRECRUIT, @PURCHASE, the dock fallback), the empty string,
 * all four shipped fonts and every width from 60 to 220.
 */
static int europe_draw_prose(
  const ColonizeFont* font,
  ColonizeFramebuffer8* fb,
  int x,
  int y,
  int w,
  const char* text,
  int line_h, /* FUN_6f74_1198 pitch: popup_dos_glyph_h + 1 */
  uint8_t base_color,
  uint8_t hi_color
) {
  if (!font || !text || w <= 0) {
    return 0;
  }
  char lines[EUROPE_PROSE_MAX_LINES][EUROPE_PROSE_LINE_LEN];
  const int n =
    popup_wrap_text(font, text, lines[0], sizeof(lines[0]), NULL, EUROPE_PROSE_MAX_LINES, w);
  bool hi = false;
  for (int i = 0; i < n; ++i) {
    popup_draw_text_markup(font, fb, x, y + i * line_h, lines[i], base_color, hi_color, NULL, &hi);
  }
  return n * line_h;
}

/*
 * MSS popup decoration for the open Europe menu (DOS DS:0x1f5e latch).
 *
 * DOS builds Recruit and Purchase through the same generic list dialog as
 * every GAME.TXT popup (FUN_291f_0182 -> FUN_6f74_32a4, shown by
 * FUN_291f_016a -> FUN_6f74_2580), and latches the decoration index right
 * before it — asm PUSH/LEA pairs, since Ghidra drops these args:
 *
 *   38fd:4948  MOV word [0x1f5e],0x2 / LEA BX,[0x87c] / LEA AX,[0x1109]
 *              -> FUN_38fd_4884(0,0), tag @RECRUIT       -> MSS2 courtier
 *   38fd:4b5d  MOV word [0x1f5e],0x2 / LEA BX,[0x87c] / LEA AX,[0x1111]
 *              -> FUN_38fd_4b50,      tag @PURCHASE      -> MSS2 courtier
 *
 * The two other 4884 arms are already wired through ai_popup (units.c):
 * 38fd:4910 latches 3 with tag 0x10f1 = @LOSTCITY0 (Fountain of Youth) and
 * 38fd:4924 latches 4 with tag 0x10fb = @RECRUITCHOOSE (Brewster). The Train
 * dialog (@KINGRECRUIT) and the dock @ARMOPTIONS menu latch nothing, and DOS
 * accordingly shows them undecorated (original_screenshots/europe/train.png).
 * FUN_6f74_2580 clears all three latches on exit (LAB_6f74_3018), so the
 * decoration never leaks to the next dialog.
 */
static int europe_menu_mss_index(const ColonizeGameState* game) {
  if (!game) {
    return -1;
  }
  switch (game->europe.menu) {
    case EUROPE_MENU_RECRUIT:
    case EUROPE_MENU_PURCHASE:
      return 2;
    default:
      return -1;
  }
}

const ColonizeSpriteSheet* europe_menu_decoration(const ColonizeGameState* game) {
  const int mss = europe_menu_mss_index(game);
  if (mss < 0) {
    return NULL;
  }
  const ColonizeSpriteSheet* sheet = ai_popup_decoration_sheet(mss, -1);
  if (!sheet || sheet->sprite_count <= 0 || !sheet->sprites[0].pixels) {
    return NULL;
  }
  return sheet;
}


/*
 * Geometry of the Europe list dialog, all of it from the generic 6f74 compositor
 * (docs/popups.md "Europe in-screen menus", port_bugs.md #1187):
 *   size       FUN_6f74_14c6 (6f74:1540-16c8), popup_dos_list_height: 12 + prose + rows
 *              * (glyph_h + 3) + the DS:0x1f66 "(F1 for Help)" footer (6 under FONTTINY,
 *              else 3). Frame width = max(0x50, @width) + 6.
 *   prose      FUN_6f74_1198, wrapped to content - 4, at (frame + 5, frame + 6), pitch
 *              glyph_h + 1.
 *   rows       FUN_6f74_1b7c: row k's bar tops at list_y0 = frame_y + 9 + prose_h, pitch
 *              glyph_h + 3, text at (frame + 5 + box[+0x22], bar top + 1). FUN_38fd_4884 /
 *              4b50 / 41ce set box[+0x22] = 8 and DS:0x1f66; the dock list (FUN_38fd_3746)
 *              and the @REALLYBUY confirm (a plain FUN_281f_0652 popup) set neither (box
 *              default +0x22 = 4, FUN_6f74_06d0), and DOS clears DS:0x1f66 when each dialog
 *              exits (FUN_6f74_2580), so they have no footer.
 * DOS shots (original_screenshots/europe/): recruit 196x103 at (62,88), purchase 196x119
 * at (62,80), train 196x180 at (62,10).
 */
bool europe_menu_layout(
  const ColonizeGameState* game,
  int fb_w,
  int fb_h,
  EuropeMenuLayout* out
) {
  if (!game || !out || fb_w <= 0 || fb_h <= 0) {
    return false;
  }
  const EuropeScreen* eu = &game->europe;
  const ColonizeFont* font = europe_menu_font(game);
  memset(out, 0, sizeof(*out));
  out->tiny = europe_menu_tiny(game);
  out->glyph_h = popup_dos_glyph_h(font);
  out->row_h = out->glyph_h + 3;
  switch (eu->menu) {
    case EUROPE_MENU_RECRUIT:
      out->rows = 1 + EUROPE_POOL_SIZE;
      break;
    case EUROPE_MENU_TRAIN:
      out->rows = 1 + eu->train_count;
      break;
    case EUROPE_MENU_PURCHASE:
      /* @REALLYBUY confirm swaps the list for its own 2-row Yes/No
       * (port_bugs.md #753). */
      out->rows = eu->purchase_confirming ? 2 : 1 + eu->purchase_count;
      break;
    case EUROPE_MENU_DOCK:
      /* @ARMOPTIONS rows this immigrant actually gets, no "None" header —
       * DOS's own last row is "No changes." (port_bugs.md). */
      out->rows = eu->dock_menu_count;
      break;
    default:
      return false;
  }
  /* The dock @EUROPEARM list (FUN_38fd_3746) writes neither DS:0x1f66 nor box[+0x22]
   * (no such store in 38fd:3746-3c86), so it keeps the 06d0 default 4 and has no footer. */
  const bool plain = eu->menu == EUROPE_MENU_DOCK ||
                     (eu->menu == EUROPE_MENU_PURCHASE && eu->purchase_confirming);
  out->help_footer = !plain;
  out->row_dx = plain ? 4 : 8;
  /*
   * Width comes from the menu section's own GAME.TXT @width directive, the
   * same directive every other popup honours (popup_msg_section_width):
   * @RECRUIT / @KINGRECRUIT / @PURCHASE / @EUROPEARM all read @width=190.
   * FUN_6f74_14c6's content width is box[+0x28]: @width as given, the 0x50
   * default without one (no section: the same default); the frame adds 3 px of
   * wood per side.
   */
  const ColonizeMsgSection* width_sec =
    assets_msg_find(&game->messages, europe_menu_section(eu->menu));
  int content_w = width_sec ? popup_msg_section_width(width_sec) : 0x50;
  if (content_w + 6 > fb_w) {
    content_w = fb_w - 6;
  }
  out->dialog_w = content_w + 6;
  out->prose_w = content_w - 4;
  /* Prose, measured with the menu's own font so the rows can never drift from it. */
  char prose[512];
  europe_menu_title_prose(game, prose, sizeof(prose));
  out->prose_h =
    prose[0] ? europe_draw_prose(font, NULL, 0, 0, out->prose_w, prose, out->glyph_h + 1, 0, 0)
             : 0;
  out->dialog_h = popup_dos_list_height(
    out->glyph_h, out->prose_h, out->rows, out->help_footer, out->tiny
  );
  if (out->dialog_h > fb_h) {
    out->dialog_h = fb_h;
  }
  /*
   * DOS auto-places the list dialog like every other one (FUN_6f74_14c6, via
   * popup_place_dos: 160 - (w >> 1), 100 - (h >> 1) as arithmetic shifts, and the
   * MSS figure arm that stands the sprite ABOVE the dialog with its bottom
   * overlapping the dialog top by the sheet's place_offset_y; place_mode 0 = at
   * the dialog's left edge, 1 = centred over it, 2 = at the right edge, and DOS
   * drops the sprite when the two together reach the screen height). The port's
   * fixed y=16 was a stand-in, and its halve-the-margin centring sat 1 px up on an
   * odd height. DOS reference shots (original_screenshots/europe/): recruit.png's
   * 103 px dialog under MSS2 lands at y=88, purchase.png's 119 px one at y=80,
   * train.png's 180 px one (no figure) at y=10 (port_bugs.md #1186).
   */
  out->graphic = europe_menu_decoration(game);
  const PopupDosPlace pl =
    popup_place_dos(fb_w, fb_h, out->dialog_w, out->dialog_h, out->graphic);
  out->dialog_x = pl.x;
  out->dialog_y = pl.y;
  if (out->graphic && !pl.figure) {
    out->graphic = NULL;
  }
  if (out->graphic) {
    out->graphic_x = pl.fig_x;
    out->graphic_y = pl.fig_y;
  }
  if (out->dialog_y < 0) {
    out->dialog_y = 0;
  }
  out->text_x = out->dialog_x + POPUP_FRAME_INSET + 2;
  out->prose_y = out->dialog_y + 6;
  out->list_y0 = popup_dos_list_y0(out->dialog_y, out->prose_h);
  return true;
}

/* Row under (mx,my) in the open Europe menu, or -1 when the click misses it. */
int europe_menu_row_at(const ColonizeGameState* game, int mx, int my) {
  EuropeMenuLayout lay;
  if (!europe_menu_layout(game, 320, 200, &lay)) {
    return -1;
  }
  /* Bars span frame + 4 .. frame + w - 5 (FUN_6f74_1b7c: content - 2 wide). */
  if (mx < lay.dialog_x + 4 || mx >= lay.dialog_x + lay.dialog_w - 4 || my < lay.list_y0) {
    return -1;
  }
  const int row = (my - lay.list_y0) / lay.row_h;
  return (row >= 0 && row < lay.rows) ? row : -1;
}

/*
 * DOS-LITERAL FUN_38fd_41ce raw 64391-64396 — the Train/Purchase row's cost
 * suffix. DOS composes the row as @JOB column 1 + ' ' + DS:0x107f ("|   ",
 * the column separator) + DS:0x2dd4 + ' ' + the number + DS:0x2dd6. The two
 * 0x2dxx slots are entries 13 and 14 of the @MISC pointer table loaded at
 * DS:0x2dba (raw 121284-121287 fills 0xdd slots from the "MISC" tag), i.e.
 * LABELS.TXT @MISC lines 13 "(Cost:" and 14 ")". The port draws the suffix in
 * its own column, so only the parenthesised part is composed here.
 * port_bugs.md #602.
 */
static void europe_menu_cost_suffix(char* out, size_t cap, int amount) {
  snprintf(out, cap, "%s %d%s",
           reports_misc_display_word(13, ""), amount, reports_misc_display_word(14, ""));
}

/* Cost column advance end, frame-right-relative: DOS shots (purchase.png, train.png) end the
 * ")" ink at frame + 180 = advance end at frame + w - 13. Measured, not read from the asm. */
#define EUROPE_COST_RIGHT_INSET 13

/* RECRUIT/TRAIN/PURCHASE/DOCK wood popup — chrome via popup_draw. */
static void europe_render_menu_popup(
  const ColonizeGameState* game,
  ColonizeFramebuffer8* framebuffer
) {
  const EuropeScreen* eu = &game->europe;
  if (eu->menu == EUROPE_MENU_NONE) {
    return;
  }
  const ColonizeFont* font = europe_menu_font(game);
  EuropeMenuLayout lay;
  if (!europe_menu_layout(game, framebuffer->width, framebuffer->height, &lay)) {
    return;
  }
  const int rows = lay.rows;

  ColonizePopupColors colors;
  popup_colors_from_ui(&colors);
  int inner_x = 0;
  int inner_y = 0;
  int inner_w = 0;
  int inner_h = 0;
  popup_draw(
    framebuffer,
    lay.dialog_x,
    lay.dialog_y,
    lay.dialog_w,
    lay.dialog_h,
    (eu->wood_tile_ok) ? &eu->wood_tile : NULL,
    &colors,
    &inner_x,
    &inner_y,
    &inner_w,
    &inner_h
  );
  if (inner_w <= 0 || inner_h <= 0) {
    return;
  }

  /*
   * DOS list-dialog styling (original_screenshots/europe/recruit|train|
   * purchase.png): the GAME.TXT prose in the basic text ink (RGB 85,150,52)
   * with {highlight} words in the highlight ink (199,162,32), rows in the
   * same basic ink with the cost right-aligned as "(Cost: N)", a grey row
   * when the treasury cannot cover it, and the "(F1 for Help)" footer
   * bottom-right in the highlight ink. The earlier 10/14/15 indices were
   * the bright EGA greens/yellows of this palette, not DOS's ink.
   */
  char prose[512];
  europe_menu_title_prose(game, prose, sizeof(prose));
  europe_draw_prose(
    font, framebuffer, lay.text_x, lay.prose_y, lay.prose_w, prose, lay.glyph_h + 1,
    COLONIZE_COL_BASIC, COLONIZE_COL_HILITE
  );

  for (int i = 0; i < rows; ++i) {
    const int bar_y = lay.list_y0 + i * lay.row_h;
    const int row_y = bar_y + 1; /* FUN_6f74_1b7c: text one row below the bar top */
    if (bar_y + lay.row_h > framebuffer->height) {
      break;
    }
    if (i == eu->menu_selection) {
      /* Bar: frame + 4, content - 2 wide, glyph_h + 2 tall (FUN_6f74_1b7c 0x1c5b-0x1c9b). */
      fb_fill_rect(framebuffer, lay.dialog_x + 4, bar_y, lay.dialog_w - 8, lay.glyph_h + 2, 138);
    }
    char label[72];
    char cost[24];
    cost[0] = '\0';
    uint8_t color = COLONIZE_COL_BASIC;
    if (eu->menu == EUROPE_MENU_DOCK) {
      if (i < 0 || i >= eu->dock_menu_count) {
        continue;
      }
      snprintf(label, sizeof(label), "%s", eu->dock_menu_label[i]);
      /* DOS greys a row the treasury cannot cover, and omits the ones it
       * disabled outright (europe_build_dock_menu already dropped those). */
      color = eu->dock_menu_greyed[i] ? COLONIZE_COL_GREY : COLONIZE_COL_BASIC;
    } else if (eu->menu == EUROPE_MENU_PURCHASE && eu->purchase_confirming) {
      /* @REALLYBUY Yes/No, GAME.TXT order verbatim (port_bugs.md #753): row 0
       * "Yes", row 1 "No" (raw 64874 `iVar6 == 1` = row 0). */
      char choice_buf[2][POPUP_MSG_CHOICE_LEN];
      const char* choice_labels[2];
      popup_msg_section_labels(
        &game->messages, "REALLYBUY", NULL, "", "", choice_buf, choice_labels
      );
      snprintf(label, sizeof(label), "%s", choice_labels[i]);
    } else if (i == 0) {
      const char* none = assets_msg_line_or(
        game->labels_ok ? &game->labels : NULL, "MISC", 3, ""
      );
      if (eu->menu == EUROPE_MENU_RECRUIT) {
        snprintf(label, sizeof(label), "(%s)", none);
      } else {
        snprintf(label, sizeof(label), "%s", none);
      }
    } else if (eu->menu == EUROPE_MENU_RECRUIT) {
      /* Same choice source as the Brewster / Fountain of Youth pick popups
       * (DOS 4884 draws one list for all three). */
      snprintf(label, sizeof(label), "%s", europe_pool_label(eu, i - 1));
      if (eu->gold < eu->recruit_passage) {
        color = 8; /* cannot pay the passage */
      }
    } else if (eu->menu == EUROPE_MENU_TRAIN) {
      const EuropeTrainOption* t = &eu->train[i - 1];
      snprintf(label, sizeof(label), "%s", t->expert_name);
      europe_menu_cost_suffix(cost, sizeof(cost), t->cost);
      color = (eu->gold >= t->cost) ? COLONIZE_COL_BASIC : COLONIZE_COL_GREY;
    } else if (eu->menu == EUROPE_MENU_PURCHASE) {
      const EuropePurchaseOption* p = &eu->purchase[i - 1];
      /* Artillery escalates +100 per prior purchase (FUN_38fd_4b50). */
      const int row_cost = europe_purchase_cost(eu, i - 1);
      snprintf(label, sizeof(label), "%s", p->name);
      europe_menu_cost_suffix(cost, sizeof(cost), row_cost);
      color = (eu->gold >= row_cost) ? COLONIZE_COL_BASIC : COLONIZE_COL_GREY;
    }
    /* ARMOPTIONS rows carry {} emphasis ("Arm with {Muskets}…"); a greyed
     * row stays all grey like DOS's disabled ink. */
    popup_draw_text_markup(
      font, framebuffer, lay.text_x + lay.row_dx, row_y, label, color,
      color == COLONIZE_COL_GREY ? (uint8_t)COLONIZE_COL_GREY : (uint8_t)COLONIZE_COL_HILITE,
      NULL, NULL
    );
    if (cost[0]) {
      /* FUN_6f74_1b7c: the text after '|' goes through the same writer, right-aligned. */
      const int cw = font_text_width(font, cost);
      popup_draw_text_markup(
        font, framebuffer, lay.dialog_x + lay.dialog_w - EUROPE_COST_RIGHT_INSET - cw, row_y,
        cost, color, color, NULL, NULL
      );
    }
  }

  if (lay.help_footer) {
    /* Highlight ink, no drop shadow (original_screenshots/europe/purchase.png). */
    popup_dos_draw_help_footer(
      framebuffer, game->colony_font_ok ? &game->colony_font : font, lay.dialog_x, lay.dialog_y,
      lay.dialog_w, lay.dialog_h, lay.tiny, reports_misc_display_word(189, ""),
      COLONIZE_COL_HILITE
    );
  }

  /*
   * The MSS figure goes LAST. DOS FUN_6f74_248e blits the decoration sprite
   * before the wood frame only when the portrait latch DS:0x1f5c is set;
   * with 0x1f5c < 0 and 0x1f5e set — which is exactly these two menus — the
   * blit runs after everything, so the courtier's hands overlap the frame
   * (original_screenshots/europe/recruit.png, purchase.png).
   */
  if (lay.graphic) {
    ss_blit_sprite(lay.graphic, 0, framebuffer, lay.graphic_x, lay.graphic_y);
  }
}


static int europe_harbor_open_holds(const ColonizeUnitPool* units, const EuropeHarborShip* ship) {
  if (!units || !ship) {
    return 0;
  }
  const ColonizeUnitType* ut = units_type(units, europe_ship_type_index(units, ship));
  if (!ut || ut->cargo <= 0) {
    return 0;
  }
  return ut->cargo > EUROPE_HOLD_MAX ? EUROPE_HOLD_MAX : ut->cargo;
}

/*
 * The howmuch + name-entry modal overlay pair, drawn on top of whatever screen
 * is underneath (audit GL-13: this block was written out three times and the
 * map-branch copy used a different font fallback, so the same dialog came up
 * in two different fonts depending on the screen below it).
 *
 * DOS draws both through the generic dialog writer in FONTINTR — the same font
 * the map popups use, which is why the map branch's comment calls out "not
 * FONTTINY HUD". intro_font IS FONTINTR, so it is the first choice everywhere;
 * the rest of the chain only matters when FONTINTR failed to load, and the
 * menu font is the closer stand-in than a screen's own FONTTINY
 * (game_popup_font).
 *
 * howmuch and name_entry are never open at the same time (each opener closes
 * the other modal), so the draw order between them is not observable.
 */
COLONIZE_INTERNAL void game_render_modal_overlays(
  const ColonizeGameState* game,
  ColonizeFramebuffer8* framebuffer
) {
  if (!game->howmuch.open && !game->name_entry.open) {
    return;
  }
  const ColonizeSpriteSheet* wood =
    (game->map_panel_ok && game->map_panel.wood_ok) ? &game->map_panel.wood_tile : NULL;
  ColonizePopupColors popup_cols;
  popup_colors_from_ui(&popup_cols);
  const ColonizeFont* popup_font = game_popup_font(game);
  if (game->howmuch.open) {
    howmuch_render(
      (HowmuchDialog*)&game->howmuch, popup_font, wood, &popup_cols, COLONIZE_COL_BASIC,
      COLONIZE_COL_SELECT, framebuffer
    );
  }
  if (game->name_entry.open) {
    name_entry_render(
      (NameEntryDialog*)&game->name_entry, popup_font, wood, &popup_cols, COLONIZE_COL_BASIC,
      COLONIZE_COL_SELECT, framebuffer
    );
  }
}

/*
 * render_europe_screen stages, painted in DOS order: chrome, then the
 * ship holds and dock, then the market row and the three menu buttons.
 */

/* EUROPE.PIK background, the wood top bar with the year/season line, and the
 * three transit boxes (outbound / in-port / inbound). */
static void render_europe_chrome(
  const ColonizeGameState* game, ColonizeFramebuffer8* framebuffer, const ColonizeFont* font,
  const EuropeScreen* eu
) {
  if (game->europe_ok && eu->background_ok) {
    pik_blit(&eu->background, framebuffer, 0, 0);
  }

  /* FUN_38fd_55b6 FUN_281f_00a6(0, 0, 0x140, 7): wood strip (DS:0x14ba tile,
   * solid 0x22 without it) and the colour-0 frame line at y 7. */
  if (eu->wood_tile_ok) {
    map_panel_tile_rect(&eu->wood_tile, 0, 0, framebuffer->width, EUROPE_TOP_BAR_H, framebuffer);
  } else {
    fb_fill_rect(framebuffer, 0, 0, framebuffer->width, EUROPE_TOP_BAR_H, 0x22);
  }
  fb_fill_rect(framebuffer, 0, EUROPE_TOP_SEPARATOR_Y, framebuffer->width, 1, 0);

  /* DOS FUN_38fd_0a26 raw 59258-59288: city ", " nation ".  " season ", " year
   * ".  " @CTITLE 9, tax, "%", "  ", @CTITLE 1, " ", gold, "$"
   * (DS:0x52 / 0x58 / 0x5c / 0x50 / 0x6e). */
  char line[192];
  snprintf(
    line, sizeof(line), "%s, %s.  %s, %u.  %s%d%%  %s %d$", eu->port_city, eu->nation_name,
    reports_season_name(game->game_autumn != 0),
    (unsigned)(game->game_year ? game->game_year : TURN_START_YEAR), reports_ctitle_word(9),
    eu->tax_percent, reports_ctitle_word(1), eu->gold
  );
  {
    /*
     * DOS status line owns this strip while one is armed: FUN_38fd_23c4
     * composes the sale into DS:0x2d54 and FUN_1009_02cc paints it INSTEAD of
     * the strip's normal content, in the arm kind's ink (port_bugs.md #376).
     * FUN_1009_0004: DS:0x4c = 0 (nothing armed) is ink 0x44. FUN_104b_0318
     * centres over (0, 0x140) at y 0 + 1, one FONTTINY pass.
     */
    const char* bar = ai_popup_bar_message(&game->ai_popups);
    const char* text = bar ? bar : line;
    const uint8_t ink = ai_popup_bar_message_color(&game->ai_popups);
    const int tx = (0x140 >> 1) - ((font_text_width(font, text) - 1) >> 1);
    font_draw_text_shaded(font, framebuffer, tx < 0 ? 0 : tx, 1, text, (const uint8_t[4]){0, ink, ink, ink});
  }

  /* Transit boxes: centred DOS headers + ship icons (not text lists). DOS
   * FUN_38fd_1382: @MISC 9 on one line; FUN_38fd_127c: @MISC 10 over the
   * player's country name. */
  europe_render_transit_box(
    game, font, framebuffer, EUROPE_EXPECTED_X, EUROPE_EXPECTED_Y, EUROPE_EXPECTED_W,
    EUROPE_EXPECTED_H, 1, 0x46, reports_misc_display_word(9, ""), NULL, eu->expected,
    eu->expected_ships, -1
  );
  europe_render_transit_box(
    game, font, framebuffer, EUROPE_BOUND_X, EUROPE_BOUND_Y, EUROPE_BOUND_W, EUROPE_BOUND_H,
    0x48, 0x46, reports_misc_display_word(10, ""), eu->colony_region, eu->bound,
    eu->bound_ships, -1
  );

  /* DOS FUN_38fd_0f8c raw 59503-59530: @MISC 11 with no ship, else @MISC 23 +
   * ": " (DS:0x55) + " " (DS:0x50) + the selected ship's @UNIT type name; a
   * Merchantman (0x0e) keeps "Loading: " on line 1 and puts its name on line 2. */
  char load1[64] = "";
  const char* load2 = NULL;
  if (eu->harbor_ships <= 0) {
    snprintf(load1, sizeof(load1), "%s", reports_misc_display_word(11, ""));
  } else {
    const int sel = (eu->selected_harbor >= 0 && eu->selected_harbor < eu->harbor_ships)
                      ? eu->selected_harbor
                      : 0;
    const int ti = game->units_ok ? europe_ship_type_index(&game->units, &eu->harbor[sel]) : -1;
    const ColonizeUnitType* ut = ti >= 0 ? units_type(&game->units, ti) : NULL;
    const char* tname = ut ? ut->name : "";
    const bool split = ti >= 0 && ti == units_kind_type_index(&game->units, UNITS_KIND_MERCHANTMAN);
    snprintf(
      load1, sizeof(load1), "%s: %s", reports_misc_display_word(23, ""), split ? "" : " "
    );
    if (split) {
      load2 = tname;
    } else {
      snprintf(load1 + strlen(load1), sizeof(load1) - strlen(load1), "%s", tname);
    }
  }
  europe_render_transit_box(
    game, font, framebuffer, EUROPE_LOADING_X, EUROPE_LOADING_Y, EUROPE_LOADING_W,
    EUROPE_LOADING_H, 0x8f, 0x51, load1, load2, eu->harbor, eu->harbor_ships,
    eu->selected_harbor
  );

}

/* The selected ship's commodity holds and the two dock-colonist quay rows. */
static void render_europe_holds_and_dock(
  const ColonizeGameState* game, ColonizeFramebuffer8* framebuffer, const ColonizeFont* font,
  const EuropeScreen* eu
) {
  /* Commodity holds — same closed/open cover behavior as colony transport pane.
   * FUN_38fd_0f8c raw 59552-59573: slots below the @UNIT capacity draw only
   * the goods icon, the rest the cover; passengers live in the Loading box
   * (FUN_291f_0df0), never in a hold slot (O-U). */
  {
    const EuropeHarborShip* ship = NULL;
    int open_holds = 0;
    if (eu->selected_harbor >= 0 && eu->selected_harbor < eu->harbor_ships) {
      ship = &eu->harbor[eu->selected_harbor];
      open_holds = game->units_ok ? europe_harbor_open_holds(&game->units, ship) : 0;
    }
    if (ship && open_holds > 0) {
      for (int i = 0; i < open_holds; ++i) {
        const int x = EUROPE_HOLD_X + i * EUROPE_HOLD_PITCH;
        const int hy = EUROPE_HOLD_Y;
        const int amt = ship->hold_goods_amount[i];
        const int gtype = ship->hold_goods_type[i];
        if (amt > 0 && amt < 255 && gtype >= 0 && gtype < COLONIZE_CARGO_COUNT &&
            game->unit_icons_ok) {
          const int sprite =
            (amt >= EUROPE_CARGO_FULL ? EUROPE_CARGO_ICON_BASE : EUROPE_CARGO_GREY_BASE) + gtype;
          if (sprite < game->unit_icons.sprite_count) {
            const ColonizeSprite* sp = &game->unit_icons.sprites[sprite];
            const int ix = x + (EUROPE_HOLD_W - sp->width) / 2;
            ss_blit_sprite(&game->unit_icons, sprite, framebuffer, ix, hy);
          }
        }
      }
    }
    if (game->unit_icons_ok && EUROPE_ICON_EMPTY_HOLD < game->unit_icons.sprite_count) {
      for (int i = open_holds; i < EUROPE_HOLD_MAX; ++i) {
        /* Cover #122 is 10×12; sit over the 9×12 interior plus its left border. */
        const int x = EUROPE_HOLD_X - 1 + i * EUROPE_HOLD_PITCH;
        const int y = EUROPE_HOLD_Y;
        ss_blit_sprite(&game->unit_icons, EUROPE_ICON_EMPTY_HOLD, framebuffer, x, y);
      }
    }
  }

  /* Dock colonists as unit sprites: two quay rows from (233,138)/(233,161). */
  if (game->units_ok && game->unit_icons_ok) {
    for (int i = 0; i < eu->dock_count && i < EUROPE_DOCK_MAX; ++i) {
      int dx = 0;
      int dy = 0;
      /* Two quay rows (DOS FUN_38fd_146c); slots past tier 1 are not drawn. */
      if (!europe_dock_slot_pos(i, &dx, &dy)) {
        break;
      }
      const int sprite = europe_dock_icon_sprite(&game->units, &eu->dock[i]);
      if (sprite >= 0 && sprite < game->unit_icons.sprite_count) {
        const ColonizeSprite* sp = &game->unit_icons.sprites[sprite];
        const int iw = sp->width > 0 ? sp->width : 16;
        const int ih = sp->height > 0 ? sp->height : 16;
        const int orders =
          eu->dock[i].sentry ? UNITS_ORDER_SENTRY : UNITS_ORDER_NONE;
        /*
         * The dock row lays every immigrant out side by side, so no one is
         * ever hidden behind anyone else: the "more units here" tab belongs
         * to a map stack and is always wrong here (port_bugs.md). Singular chrome.
         */
        const bool stacked = false;
        /* Box corner from the @UNIT display type, same rule the map runs
         * (port_bugs.md: the name-first lookup put every armed immigrant's box in
         * the Colonists corner). */
        int dtype = europe_dock_display_type_index(&game->units, &eu->dock[i]);
        if (dtype < 0) {
          dtype = 0;
        }
        unit_chrome_blit_unit_for_palette_fit(
          framebuffer,
          font,
          &game->unit_icons,
          sprite,
          dx,
          dy,
          dtype,
          game->human_nation,
          orders,
          stacked,
          false,
          (game->europe_ok && game->europe.background.has_palette) ? &game->europe.background.palette : NULL,
          16
        );
        if (eu->menu == EUROPE_MENU_DOCK && eu->menu_dock_index == i) {
          int fx = 0;
          int fy = 0;
          int fw = 0;
          int fh = 0;
          unit_chrome_selection_frame(dx, dy, iw, ih, &fx, &fy, &fw, &fh);
          europe_draw_box_border(framebuffer, fx, fy, fw, fh, 14);
        }
      }
    }
  }
}

/* The 20x20 market cells and the RECRUIT / PURCHASE / TRAIN buttons. */
static void render_europe_market_and_buttons(
  const ColonizeGameState* game, ColonizeFramebuffer8* framebuffer, const ColonizeFont* font,
  const EuropeScreen* eu
) {
  char line[192];
  /* FUN_38fd_0b64 selection box ink: 10, or 0xe while a press on the market is held
   * (DS:0x7ee, press region DS:0x9e3a 0) or while the market has the DS:0xf9a focus and
   * the DS:0x9e40 blink is in its on phase. FUN_38fd_55b6 (raw 68170-68178) toggles
   * DS:0x9e40 through FUN_38fd_1960 every 0x14 ticks of the 60.877 Hz FUN_1c0c_0006
   * clock (~328 ms, colony_screen_blink_on's period). Not ported: the DS:0xfa7 hover
   * caption that holds it at 10, and the on-phase restarts (FUN_38fd_199e, key press). */
  const bool market_held =
    ui_drag_active(&game->ui_drag) && game->ui_drag.kind == UI_DRAG_EUROPE_MARKET;
  const bool market_blink_on = eu->focus == 0 && (game->elapsed_ms / 328u) % 2u == 0u;
  const uint8_t sel_ink = (market_held || market_blink_on) ? 0xe : 10;
  /* Market: 20x20 cells sharing borders; selection lights the cell. */
  for (int i = 0; i < eu->cargo_count && i < EUROPE_CARGO_MAX; ++i) {
    const int mx = EUROPE_MARKET_X + i * EUROPE_MARKET_PITCH;
    if (mx + EUROPE_MARKET_CELL > framebuffer->width) {
      break;
    }
    const bool sel = (i == eu->selected_market);
    /* DOS-LITERAL FUN_38fd_0b64 (OVL05 0f64-10fc), port_bugs.md #1853: cell x
     * = 1 + i*0x13; the cargo icon at (x + 9 - w/2, 0xb5); "sell/buy" at
     * (x + 9 - (width+1)/2, 0xc2) in ink 0x2f; a boycotted cargo (FUN_291f_0cd8)
     * gets ICONS 0x38, the red X, at (x + 5, 0xb8). */
    const int cx = mx + 1;
    const int sprite = EUROPE_CARGO_ICON_BASE + i;
    if (game->unit_icons_ok && sprite < game->unit_icons.sprite_count) {
      const ColonizeSprite* sp = &game->unit_icons.sprites[sprite];
      ss_blit_sprite(&game->unit_icons, sprite, framebuffer, cx + 9 - (sp->width >> 1), 0xb5);
    }
    snprintf(line, sizeof(line), "%d/%d", europe_sell_price(eu, i), europe_buy_price(eu, i));
    if (font) {
      const int w = font_text_width_skip(font, line, FONT_SKIP_NONE) + 1;
      font_draw_text(font, framebuffer, cx + 9 - (w >> 1), 0xc2, line, 0x2f);
    }
    if (europe_cargo_boycotted_ex(eu, game->col1_ok ? &game->col1 : NULL, game->human_nation, i) &&
        game->unit_icons_ok && UNIT_CHROME_REPAIR_X_SPRITE < game->unit_icons.sprite_count) {
      ss_blit_sprite(&game->unit_icons, UNIT_CHROME_REPAIR_X_SPRITE, framebuffer, cx + 5, 0xb8);
    }
    if (sel) {
      europe_draw_box_border(
        framebuffer, mx, EUROPE_MARKET_Y, EUROPE_MARKET_CELL, EUROPE_MARKET_CELL + 1, sel_ink
      );
    }
  }

  /* FUN_38fd_0b64 tail (OVL05 110c-1120): "Exit" (@MISC 210, DS:0x2f5e) at
   * (0x132, 0xb3) in ink 0xf over the E icon, as on the colony screen. */
  if (font) {
    font_draw_text_shaded(
      font, framebuffer, 0x132, 0xb3,
      assets_msg_line_or(game->labels_ok ? &game->labels : NULL, "MISC", 210, ""),
      (const uint8_t[4]){0, 0x0f, 0x0f, 0x0f}
    );
  }

  /* RECRUIT / PURCHASE / TRAIN: DOS-LITERAL FUN_38fd_1878 / FUN_38fd_1696
   * (OVL05 1c78 / 1a96), unpressed state. Each button is 0x25 wide and
   * FONTTINY[0]+3 tall; bottom/right drawn first in 0x30, then top/left in
   * 0x39; label centred (SAR) at y+2, first char 0xe, the rest 0xf. */
  if (font) {
    const int bh = (int)font->max_height + 3;
    int by = EUROPE_BTN_Y;
    for (int i = 0; i < 3; ++i) {
      /* LABELS.TXT @EUROLABEL rows 0..2; '~' marks the first char as hotkey. */
      snprintf(
        line, sizeof(line), "~%s",
        assets_msg_line_or(game->labels_ok ? &game->labels : NULL, "EUROLABEL", i, "")
      );
      const int x0 = EUROPE_BTN_X;
      const int x1 = EUROPE_BTN_X + EUROPE_BTN_W - 1;
      fb_hline(framebuffer, by + bh - 1, x0, x1, EUROPE_BTN_LIGHT);
      fb_vline(framebuffer, x1, by, by + bh - 1, EUROPE_BTN_LIGHT);
      fb_hline(framebuffer, by, x0, x1, EUROPE_BTN_DARK);
      fb_vline(framebuffer, x0, by, by + bh - 1, EUROPE_BTN_DARK);
      /* FUN_38fd_1660 measures with FUN_281f_0114 -> FUN_104b_0216 = width - 1. */
      const int tx = x0 + ((EUROPE_BTN_W - (font_text_width(font, line) - 1)) >> 1);
      font_draw_text_hotkey(font, framebuffer, tx, by + 2, line, 15, 14);
      by += bh + 2;
    }
  }
}

void render_europe_screen(const ColonizeGameState* game, ColonizeFramebuffer8* framebuffer) {
  memset(framebuffer->pixels, 0, (size_t)framebuffer->width * (size_t)framebuffer->height);
  /* Main Europe chrome uses FONTTINY; the list popups use FONTINTR, DOS's own
   * dialog default (see europe_menu_font). */
  const ColonizeFont* font = game->colony_font_ok ? &game->colony_font
    : (game->menu_font_ok ? &game->menu_font : NULL);
  EuropeScreen* eu_mut = game->europe_ok ? (EuropeScreen*)&game->europe : NULL;
  const EuropeScreen* eu = &game->europe;
  if (eu_mut) {
    europe_refresh_harbor_selection(eu_mut);
    /* Render-only mirror for chrome (market colour, @ARMOPTIONS rows): the
     * trade gates read the nation word itself through
     * europe_cargo_boycotted_ex (audit G6). ai_king.c tea-party / ai_diplo.c
     * embargo write game->col1.nation[human].boycott_bitmap directly; europe.c
     * has no col1 pointer, so refresh the UI-side copy every render (screen is
     * always rendered at least once before the player can act on it). */
    if (game->col1_ok && game->human_nation >= 0 &&
        game->human_nation < (int)COLONIZE_COL1_NATION_COUNT) {
      /* Keep the import's 0xFFFF heal (col1_bridge_apply): a nation word that
       * still carries the removed all-cargo-embargo fingerprint must not be
       * mirrored back over the healed UI copy on the first frame. */
      const uint16_t nat_boycott = game->col1.nation[game->human_nation].boycott_bitmap;
      eu_mut->boycott_bitmap = (nat_boycott == 0xFFFFu) ? 0u : nat_boycott;
      /* port_bugs.md: Brewster bans criminals/servants from the pool the moment
       * he is owned — reroll stale slots so Recruit and dock agree with the
       * Brewster pick dialog. 46d4 tests the BOUND nation's bit (07b4 on
       * DS:0x9e12), which a CHEAT @SETEUROPE visit moves off the human. */
      europe_apply_brewster(
        eu_mut,
        founding_fathers_nation_has(&game->col1, eu_mut->bound_nation, FF_WILLIAM_BREWSTER)
      );
    }
  }

  render_europe_chrome(game, framebuffer, font, eu);
  render_europe_holds_and_dock(game, framebuffer, font, eu);
  render_europe_market_and_buttons(game, framebuffer, font, eu);

  europe_render_menu_popup(game, framebuffer);

  game_render_modal_overlays(game, framebuffer);

  if (!game->europe_ok) {
    font_draw_text(font, framebuffer, 4, 100, "EUROPE.PIK / NAMES.TXT failed to load", 12);
  }
}
/* ===================== Colony screen render, asset/palette loading, game_create/destroy (render_colony_screen .. activate_menu_selection) ===================== */


void render_colony_screen(const ColonizeGameState* game, ColonizeFramebuffer8* framebuffer) {
  const ColonizeColony* colony = colonies_get(&game->colonies, game->colony_view_id);
  const ColonizeFont* font = game->colony_font_ok
    ? &game->colony_font
    : (game->menu_font_ok ? &game->menu_font : NULL);
  /* View is mutated for UI scratch (deltas / highlight); game pointer stays const. */
  if (game->colony_screen_ok) {
    ((ColonyScreenView*)&game->colony_screen)->blink_ms = game->elapsed_ms;
  }
  const ColonizeWorld w = game_world_const(game);
  /* O6: FUN_2f2b_0fce appends FUN_281f_0b1e(colony+0x1a) = FUN_15eb_0544, the
   * colony OWNER's nation gold (raw 47876), not the viewer's. */
  const int gold = colony ? (int)europe_nation_gold(&game->europe, game->col1_ok ? &game->col1 : NULL,
                                                    colony->nation_id)
                          : game->europe.gold;
  /* FUN_2f2b_0fce raw 47846-47849: name/season/year only when the owner is
   * human (< 4 && DS:0x543f control == 0), in the spy view (DS:0xb98) or in
   * the demo (DS:0x828); any other owner gets the AI planner line. */
  if (game->colony_screen_ok) {
    ColonyScreenView* cv = (ColonyScreenView*)&game->colony_screen;
    cv->ai_title[0] = '\0';
    if (colony && !cv->spy_view && !game->demo &&
        !col1_nation_is_human(&game->col1, colony->nation_id, game->human_nation)) {
      colony_screen_ai_title_line(colony, w.map, gold, cv->ai_title, sizeof(cv->ai_title));
    }
  }
  colony_screen_render_w(&w, game->colony_screen_ok ? (ColonyScreenView*)&game->colony_screen : NULL, colony, game->terrain_ok ? &game->terrain : NULL, game->phys0_ok ? &game->phys0 : NULL, game->game_year, game->game_autumn, gold, font, game->debug_building_rects, game->labels_ok ? &game->labels : NULL, framebuffer);
  game_render_modal_overlays(game, framebuffer);
}

static void fill_fallback_palette(ColonizePalette* palette) {
  for (int i = 0; i < 256; ++i) {
    palette->rgb[i][0] = (uint8_t)i;
    palette->rgb[i][1] = (uint8_t)((i * 3) & 0xff);
    palette->rgb[i][2] = (uint8_t)(255 - i);
  }
}

void game_hof_load(ColonizeGameState* game);
void game_hof_save(const ColonizeGameState* game);

/*
 * CYCLE.DAT: uint16 count + up to 8 records of [length, phase, start, rate]
 * loaded raw to DS:0x929e by DOS FUN_7a9d_0004; FUN_1a0a_0004 zeroes the
 * phase bytes on map-screen entry. rate is in ticks of the 60.877 Hz
 * DS:0x92e8 counter (IRQ0 at PIT divisor 0x7a8 = 608.77 Hz, ÷2 ÷5 in the
 * ISR); one step rotates the `length` palette triples at
 * `start` one index upward (rgb[start] takes rgb[start+length-1]'s place at
 * the top, everything else shifts up by one).
 */
static void game_load_cycle_dat(ColonizeGameState* game) {
  game->water_cycle_count = 0;
  char path[512];
  if (!dos_compat_normalize_asset_path(game->resolved_data_dir, "CYCLE.DAT", path, sizeof(path))) {
    return;
  }
  (void)ai_euro_load_cycle_dat(path);
  FILE* f = fopen(path, "rb");
  if (!f) {
    return;
  }
  uint8_t raw[34];
  const size_t n = fread(raw, 1, sizeof(raw), f);
  fclose(f);
  if (n < 2) {
    return;
  }
  int count = raw[0] | (raw[1] << 8);
  if (count > 8) {
    count = 8;
  }
  for (int i = 0; i < count; ++i) {
    const size_t off = 2 + (size_t)i * 4;
    if (off + 4 > n) {
      break;
    }
    const uint8_t length = raw[off + 0];
    const uint8_t start = raw[off + 2];
    const uint8_t rate = raw[off + 3];
    if (length < 2 || (int)start + (int)length > 256) {
      continue;
    }
    const int slot = game->water_cycle_count++;
    game->water_cycle[slot].start = start;
    game->water_cycle[slot].length = length;
    /*
     * ticks → ms. The IRQ0 fires at 1193182/0x7a8 = 608.77 Hz, but the
     * DS:0x92e8 counter FUN_1c0c_0006 reads (via the DS:0x267a far ptr) only
     * increments on every 2nd IRQ × every 5th pass of the DS:0x376 countdown
     * (ISR at 1a29:0004, bytes 0x15/0x65/0x7b/0xb1) — a 60.877 Hz tick.
     * Retail rate 0x23 → ~575 ms/step.
     */
    game->water_cycle[slot].step_ms = ((uint32_t)rate * 164270u) / 10000u;
    game->water_cycle[slot].last_ms = 0;
  }
  if (game->water_cycle_count > 0) {
    diag_info(
      "Loaded CYCLE.DAT: %d cycle(s), first start=%u len=%u step=%ums",
      game->water_cycle_count,
      game->water_cycle[0].start,
      game->water_cycle[0].length,
      game->water_cycle[0].step_ms
    );
  }
}

/*
 * DOS FUN_1a0a_007a runs from the IRQ0 path whenever DS:0x372 is set —
 * i.e. while the map screen owns the display and 0x5383 bit0 (Water Color
 * Cycling off) is clear — including under popups and during AI turns. Here:
 * rotate the live map palette in place; game_render copies it out per frame,
 * which is this port's DAC write.
 */
/*
 * Asset-load idiom (audit GL-27): normalise the DOS path, load, then log the
 * same "Loaded <desc> …" / "Failed to load <FILE>: <err>" pair every one of
 * these blocks wrote out by hand. desc carries each call's own wording so the
 * log lines are unchanged. Returns true when the asset loaded; the caller sets
 * its own _ok flag and does whatever else that asset needs.
 */
static bool game_load_ss_asset(
  ColonizeGameState* game,
  const char* file,
  ColonizeSpriteSheet* out,
  const char* desc
) {
  if (!ss_load_asset(game->resolved_data_dir, file, out, "Game")) {
    return false;
  }
  diag_info("Loaded %s with %d sprites", desc, out->sprite_count);
  return true;
}

static bool game_load_ff_asset(
  ColonizeGameState* game,
  const char* file,
  ColonizeFont* out,
  const char* desc
) {
  char path[512];
  char err[256];
  if (!dos_compat_normalize_asset_path(game->resolved_data_dir, file, path, sizeof(path))) {
    return false;
  }
  if (!font_file_load(path, out, err, sizeof(err))) {
    diag_warn("Failed to load %s: %s", file, err);
    return false;
  }
  diag_info("Loaded %s %s (%ux%u)", desc, file, out->max_width, out->max_height);
  return true;
}

/*
 * DOS keeps rotating the ramp under a report: FUN_3f41_0000 clears DS:0x372 only
 * around its own DAC write (152..251 from the plate) and restores it, so
 * FUN_1a0a_007a keeps rotating the master palette DS:0x36e and reprogramming the
 * cycle span (AL=[0x92a2], DX=[0x92c2], asm 1a0a:0187) over the plate: one
 * continuous phase across map and report. The port's frame palette is a
 * per-frame copy of the plate palette (game_loop_palette), so the map ramp is
 * copied into that plate's palette. NULL = no report plate.
 */
static ColonizePalette* game_water_cycle_report_palette(ColonizeGameState* game) {
  if (!game->in_report || !game->reports_ok) {
    return NULL;
  }
  ColonizeReportsView* r = &game->reports;
  if (game->report_id == COLONIZE_REPORT_CONGRESS && !game->congress_page2 &&
      r->congress_page1_bg_ok && r->congress_page1_bg.has_palette) {
    return &r->congress_page1_bg.palette;
  }
  /* Page 2's CCBKGD (FUN_4345_024a) programs all 256 entries with its own photo
   * colours, so 120..127 there are hall pixels, not the water ramp. */
  if (game->report_id == COLONIZE_REPORT_CONGRESS && game->congress_page2) {
    return NULL;
  }
  if (r->background_ok[game->report_id] && r->backgrounds[game->report_id].has_palette) {
    return &r->backgrounds[game->report_id].palette;
  }
  return NULL;
}

void game_water_cycle_tick(ColonizeGameState* game) {
  ColonizePalette* report_pal = game_water_cycle_report_palette(game);
  if (game->water_cycle_count == 0 || !game->map_palette_ok) {
    return;
  }
  const bool live =
    !((game_screen_owns_display(game) || game_screen_on_map()) && !report_pal) &&
    !game->woodcut.open && !game->declaration.open && !game->opening.open &&
    !game->closing.open && game->col1.head.game_options.water_color_cycling_off == 0;
  for (int i = 0; i < game->water_cycle_count; ++i) {
    const int start = game->water_cycle[i].start;
    const int len = game->water_cycle[i].length;
    uint8_t (*rgb)[3] = game->map_palette.rgb;
    if (live && game->elapsed_ms - game->water_cycle[i].last_ms >= game->water_cycle[i].step_ms) {
      game->water_cycle[i].last_ms = game->elapsed_ms;
      uint8_t top[3];
      memcpy(top, rgb[start + len - 1], 3);
      memmove(rgb[start + 1], rgb[start], (size_t)(len - 1) * 3);
      memcpy(rgb[start], top, 3);
    }
    /* Cycling off still leaves the master's frozen phase in the DAC span. */
    if (report_pal) {
      memcpy(report_pal->rgb[start], rgb[start], (size_t)len * 3);
    }
  }
}

/*
 * game_create stages, in load order. Each takes the freshly calloc'd state
 * and fills in one family of fields or assets; failures are recorded in the
 * matching *_ok flags rather than aborting (game_create never fails past the
 * allocation).
 */

/* Field defaults and the subsystem init calls (dialogs, pools, atlas). */
static void game_create_reset_fields(ColonizeGameState* game, const ColonizeGameConfig* config) {
  game->config = *config;
  game->demo = config->demo;
  game->ff_pedia_after_report = -1;
  game->found_open_colony_id = -1;
  game->tired_ok_unit = -1;
  game->treaty_break_unit = -1;
  game->foreign_trade_unit = -1;
  game->view_pan_hold_unit = -1;
  game->turn_number = 1;
  game->map_seed = 73;
  game->colony_view_id = -1;
  game->map_cursor_x = 29;
  game->map_cursor_y = 36;
  game->map_view_x = 29;
  game->map_view_y = 36;
  game->in_menu = true;
  game->difficulty = 0;
  game->leader_name[0] = '\0';
  game->game_year = 1492;
  game->game_autumn = 0;
  game->human_nation = 0;
  game->active_turn_nation = 0;
  {
    const uint32_t seed = game_pick_rng_seed(game, 1u);
    dos_rng_seed(&game->move_rng, seed);
    game->ai_rng_seed = seed;
  }
  game->pedia_category = PEDIA_CAT_TERRAIN;
  game->pedia_index = 0;
  game->pedia_hover_entry = -1;
  game->pedia_view = PEDIA_VIEW_LIST;
  game->pedia_return_to_list = false;
  game->debug_show_mouse_coords =
    (config && config->show_mouse_coords_set) ? config->show_mouse_coords : false;
  game->debug_building_rects =
    (config && config->show_building_rects_set) ? config->show_building_rects : false;
  game->debug_logs =
    (config && config->debug_logs_set) ? config->debug_logs : false;
  diag_set_info_enabled(game->debug_logs);
  game->cheat_create_pending_nation = -1;
  game->cheat_unlock_step = 0;
  game->fog_view = -2;
  col1_save_init(&game->col1);
  game->col1_ok = false;

  assets_msg_init(&game->messages);
  assets_msg_init(&game->map_menu_txt);
  assets_msg_init(&game->labels);
  assets_msg_init(&game->debug_txt);
  assets_msg_init(&game->pedia);
  assets_msg_init(&game->names);
  map_menu_init(&game->map_menu);
  pick_music_init(&game->pick_music);
  cheat_list_init(&game->cheat_list);
  howmuch_init(&game->howmuch);
  game->howmuch_move_dst_unit_id = -1;
  name_entry_init(&game->name_entry);
  options_dialog_init(&game->options_dlg);
  combat_analysis_close(&game->combat_analysis);
  game->platform = NULL;
  game_bind_combat_analysis(game);
  game->map_confirm = GAME_MAP_CONFIRM_NONE;
  game->map_confirm_payload = -1;
  game->trade_select_mode = 0;
  trade_screen_init(&game->trade_screen, NULL); /* labels rebound after asset load */
  game->trade_dest_stop = -1;
  game->trade_cargo_stop = -1;
  game->trade_cargo_is_load = false;
  game->trade_last_edited = 0;
  game->trade_create_stage = 0;
  game->trade_create_dest1 = -1;
  game->trade_create_sea = 0;
  game->trade_create_name[0] = '\0';
  game->trade_begin_route_pending = -1;
  game->goto_port_pending_unit = -1;
  ai_popup_init(&game->ai_popups);
  ai_diplo_talk_reset();
  save_load_init(&game->save_load);
  new_game_init(&game->new_game);
  units_reset(&game->units);
  colonies_init(&game->colonies);
  debug_atlas_init(&game->debug_atlas);
}

/* Data-dir resolution, required-file validation, VICEROY.PAL and GAME.TXT. */
static void game_create_resolve_data_dir(ColonizeGameState* game, const ColonizeGameConfig* config) {
  if (!assets_resolve_data_dir(config->data_dir, game->resolved_data_dir, sizeof(game->resolved_data_dir))) {
    /* Keep resolved path even if missing so errors remain actionable. */
  }
  game->config.data_dir = game->resolved_data_dir;

  assets_log_inventory(game->resolved_data_dir);

  char err[256];
  game->assets_ok = assets_validate_required_files(game->resolved_data_dir, err, sizeof(err));
  if (!game->assets_ok) {
    str_copy_trunc(game->assets_error, sizeof(game->assets_error), err);
    set_status(game, "Asset error", err);
    diag_error("Asset validation failed: %s", err);
  } else {
    snprintf(game->status, sizeof(game->status), "OpenCol");
    diag_info("Asset validation succeeded for data_dir=%s", game->resolved_data_dir);
  }
  game_hof_load(game);

  game->palette_ok = assets_load_palette(game->resolved_data_dir, &game->palette);
  if (!game->palette_ok) {
    fill_fallback_palette(&game->palette);
    diag_warn("Using fallback generated palette.");
  }
  ai_popup_set_portrait_source(game->resolved_data_dir);

  char game_txt[512];
  if (dos_compat_normalize_asset_path(game->resolved_data_dir, "GAME.TXT", game_txt, sizeof(game_txt))) {
    if (!assets_msg_load_file(&game->messages, game_txt)) {
      diag_warn("Failed to parse GAME.TXT");
    }
  }
  load_begin_menu(game);
}

/* MENU.TXT / LABELS.TXT / DEBUG.TXT / NAMES.TXT / COLONY.TXT / PEDIA.TXT and
 * the map sidebar panel. */
static void game_create_load_text_assets(ColonizeGameState* game, const ColonizeGameConfig* config) {
  char menu_txt[512];
  if (dos_compat_normalize_asset_path(game->resolved_data_dir, "MENU.TXT", menu_txt, sizeof(menu_txt))) {
    if (assets_msg_load_file(&game->map_menu_txt, menu_txt)) {
      map_menu_load(
        &game->map_menu,
        &game->map_menu_txt,
        (config && config->debug_menu_set) ? config->debug_menu : false
      );
    } else {
      diag_warn("Failed to parse MENU.TXT");
    }
  }

  char labels_txt[512];
  game->labels_ok = false;
  if (dos_compat_normalize_asset_path(
        game->resolved_data_dir, "LABELS.TXT", labels_txt, sizeof(labels_txt)
      )) {
    if (assets_msg_load_file(&game->labels, labels_txt)) {
      game->labels_ok = true;
      diag_info("Loaded LABELS.TXT");
      /* @MISC 34/35 = "Continue turn." / "Zoom to colony." (DS:0x2dfe/0x2e00),
       * the FUN_364b_0000 colony-event choice pair. */
      const ColonizeMsgSection* misc = assets_msg_find(&game->labels, "MISC");
      if (misc && misc->line_count > 35) {
        ai_popup_set_colony_event_labels(misc->lines[34], misc->lines[35]);
      }
      /* EDIT TRADE ROUTE screen strings (@ROUTE + @MISC 46 "OK"). */
      trade_screen_init(&game->trade_screen, &game->labels);
    } else {
      diag_warn("Failed to parse LABELS.TXT");
    }
  }

  /* DEBUG.TXT: cheat dialog strings (@SETVIEW, etc.). Optional — fallbacks exist. */
  game->debug_txt_ok = false;
  char debug_txt_path[512];
  if (dos_compat_normalize_asset_path(
        game->resolved_data_dir, "DEBUG.TXT", debug_txt_path, sizeof(debug_txt_path)
      )) {
    if (assets_msg_load_file(&game->debug_txt, debug_txt_path)) {
      game->debug_txt_ok = true;
      diag_info("Loaded DEBUG.TXT");
    } else {
      diag_warn("Failed to parse DEBUG.TXT");
    }
  }

  game->map_panel_ok = map_panel_load(
    &game->map_panel,
    game->resolved_data_dir,
    game->labels_ok ? &game->labels : NULL
  );
  if (game->map_panel_ok) {
    diag_info("Loaded map right panel (WOODTILE/NAMEPLAT)");
  } else {
    diag_warn("Map right panel assets incomplete");
  }

  /* Colonizopedia list chrome (header, "(Exit)", category names) reads
   * LABELS.TXT / MENU.TXT through this bind — see pedia_set_chrome_catalogs. */
  pedia_set_chrome_catalogs(
    game->labels_ok ? &game->labels : NULL, &game->map_menu_txt
  );

  char names_txt[512];
  if (dos_compat_normalize_asset_path(game->resolved_data_dir, "NAMES.TXT", names_txt, sizeof(names_txt))) {
    if (assets_msg_load_file(&game->names, names_txt)) {
      game->names_ok = true;
      unit_chrome_load_orders(&game->names);
      game->units_ok = units_load_types(&game->units, &game->names);
      if (!colonies_load_buildings(&game->colonies, &game->names)) {
        diag_warn("Failed to load @BUILDING from NAMES.TXT");
      }
    } else {
      diag_warn("Failed to parse NAMES.TXT");
    }
  }

  char colony_txt[512];
  if (dos_compat_normalize_asset_path(game->resolved_data_dir, "COLONY.TXT", colony_txt, sizeof(colony_txt))) {
    game->colonies_ok = colonies_load_names(&game->colonies, colony_txt);
  }

  char pedia_txt[512];
  if (dos_compat_normalize_asset_path(game->resolved_data_dir, "PEDIA.TXT", pedia_txt, sizeof(pedia_txt))) {
    if (assets_msg_load_file(&game->pedia, pedia_txt)) {
      game->pedia_ok = true;
      diag_info("Loaded Colonizopedia text from PEDIA.TXT");
    } else {
      diag_warn("Failed to parse PEDIA.TXT");
    }
  }
  pedia_set_misc_catalog(game->pedia_ok ? &game->pedia : NULL); /* data/mods Game Concept rows */
}

/* OPENMENU / WOODPANL PIKs and the RGB-matched @COLORS remap for the title
 * menu (OPENMENU.PIK embeds a different palette than WOODPANL). */
static void game_create_load_menu_art(ColonizeGameState* game) {
  game->menu_bg_ok = false;
  game->pedia_wood_ok = false;
  char pik_path[512];
  char pik_err[256];
  if (dos_compat_normalize_asset_path(game->resolved_data_dir, "OPENMENU.PIK", pik_path, sizeof(pik_path))) {
    if (pik_load(pik_path, &game->menu_bg, pik_err, sizeof(pik_err))) {
      game->menu_bg_ok = true;
      if (game->menu_bg.has_palette) {
        game->palette = game->menu_bg.palette;
        game->palette_ok = true;
        diag_info("Using palette embedded in OPENMENU.PIK for menu.");
      }
    } else {
      diag_warn("Failed to load menu background OPENMENU.PIK: %s", pik_err);
    }
  }

  game->menu_opentile_ok = false;
  {
    char ss_path_ot[512];
    char ss_err_ot[256];
    if (dos_compat_normalize_asset_path(
          game->resolved_data_dir, "OPENTILE.SS", ss_path_ot, sizeof(ss_path_ot)
        )) {
      if (ss_load(ss_path_ot, &game->menu_opentile, ss_err_ot, sizeof(ss_err_ot))) {
        game->menu_opentile_ok = true;
        diag_info(
          "Loaded title dialog wood OPENTILE.SS (%d sprites)",
          game->menu_opentile.sprite_count
        );
      } else {
        diag_warn("Failed to load OPENTILE.SS: %s", ss_err_ot);
      }
    }
  }
  if (dos_compat_normalize_asset_path(game->resolved_data_dir, "WOODPANL.PIK", pik_path, sizeof(pik_path))) {
    if (pik_load(pik_path, &game->pedia_wood, pik_err, sizeof(pik_err))) {
      game->pedia_wood_ok = true;
      /* FUN_6cb2_0424 loads WOODPANL via FUN_291f_087a -> FUN_7939_000c (pixels only):
       * the DAC stays VICEROY.PAL (port_bugs.md #1851). */
      assets_load_palette(game->resolved_data_dir, &game->pedia_wood.palette);
      diag_info(
        "Loaded Colonizopedia wood panel WOODPANL.PIK (%dx%d)",
        game->pedia_wood.width,
        game->pedia_wood.height
      );
    } else {
      diag_warn("Failed to load WOODPANL.PIK for Colonizopedia: %s", pik_err);
    }
  }

  /* OPENMENU.PIK embeds a different palette than WOODPANL; map @COLORS by RGB so
   * title-menu text matches Colonizopedia link green (basic=68 → often openmenu 254). */
  game->menu_col_basic = COLONIZE_COL_BASIC;
  game->menu_col_hilite = COLONIZE_COL_HILITE;
  game->menu_col_select = COLONIZE_COL_SELECT;
  popup_colors_from_ui(&game->menu_popup_colors);
  if (game->menu_bg_ok && game->menu_bg.has_palette && game->pedia_wood_ok &&
      game->pedia_wood.has_palette) {
    game->menu_col_basic = assets_palette_nearest_rgb(
      &game->menu_bg.palette,
      game->pedia_wood.palette.rgb[COLONIZE_COL_BASIC][0],
      game->pedia_wood.palette.rgb[COLONIZE_COL_BASIC][1],
      game->pedia_wood.palette.rgb[COLONIZE_COL_BASIC][2]
    );
    game->menu_col_hilite = assets_palette_nearest_rgb(
      &game->menu_bg.palette,
      game->pedia_wood.palette.rgb[COLONIZE_COL_HILITE][0],
      game->pedia_wood.palette.rgb[COLONIZE_COL_HILITE][1],
      game->pedia_wood.palette.rgb[COLONIZE_COL_HILITE][2]
    );
    game->menu_col_select = assets_palette_nearest_rgb(
      &game->menu_bg.palette,
      game->pedia_wood.palette.rgb[COLONIZE_COL_SELECT][0],
      game->pedia_wood.palette.rgb[COLONIZE_COL_SELECT][1],
      game->pedia_wood.palette.rgb[COLONIZE_COL_SELECT][2]
    );
    popup_colors_remap(
      &game->menu_popup_colors, &game->pedia_wood.palette, &game->menu_bg.palette
    );
    /* The title set FUN_75c2_024c writes DS:0x1f52 (glyph shade 3) = 0; 47's RGB
     * (12,12,12) has no exact OPENMENU match. */
    game->menu_popup_colors.shadow = 0;
    diag_info(
      "Title menu @COLORS remap: basic %u→%u hilite %u→%u select %u→%u "
      "popup mid/light/dark %u/%u/%u",
      (unsigned)COLONIZE_COL_BASIC,
      (unsigned)game->menu_col_basic,
      (unsigned)COLONIZE_COL_HILITE,
      (unsigned)game->menu_col_hilite,
      (unsigned)COLONIZE_COL_SELECT,
      (unsigned)game->menu_col_select,
      (unsigned)game->menu_popup_colors.mid,
      (unsigned)game->menu_popup_colors.light,
      (unsigned)game->menu_popup_colors.dark
    );
  }
}

/* MADSPACK samples, the .SS sprite sheets and the .FF fonts. */
static void game_create_load_sheets(ColonizeGameState* game) {
  /* Log MADSPACK samples for bring-up. */
  static const char* packed_samples[] = {"WOODPANL.PIK", "COLONY.PIK", "BUILDING.SS"};
  for (size_t i = 0; i < sizeof(packed_samples) / sizeof(packed_samples[0]); ++i) {
    char path[512];
    char info[128];
    if (dos_compat_normalize_asset_path(game->resolved_data_dir, packed_samples[i], path, sizeof(path)) &&
        assets_detect_madspack(path, info, sizeof(info))) {
      diag_info("Packed asset %s: %s", packed_samples[i], info);
    }
  }

  /*
   * Map DAC = VICEROY.PAL. FUN_75c2_2d46 reads it once into DS:0xfc00
   * (FUN_2a1f_0e28 -> FUN_7a7c_000e) and every full-screen picture restores
   * the DAC from that buffer (FUN_281f_03f4(.., 0xfc00) -> FUN_1ade_0004 in
   * FUN_2b5a_20f6 / FUN_41f2_0b70 / FUN_4345_024a). No .SS palette ever reaches
   * the DAC; the DOSBox map dump (dosbox_save_state_2/Vga) is VICEROY.PAL at
   * 0..151 with 120..127 rotated by CYCLE.DAT. TERRAIN.SS's own palette (pink
   * 12, magenta 5/13, a different water ramp) is a fallback only.
   */
  /* Load it directly: game->palette is OPENMENU.PIK's by now
   * (game_create_load_menu_art), not VICEROY.PAL. */
  game->map_palette_ok = assets_load_palette(game->resolved_data_dir, &game->map_palette);
  if (game_load_ss_asset(game, "TERRAIN.SS", &game->terrain, "terrain sheet")) {
    game->terrain_ok = true;
    if (!game->map_palette_ok && game->terrain.has_palette) {
      game->map_palette = game->terrain.palette;
      game->map_palette_ok = true;
    }
  }

  game_load_cycle_dat(game);
  if (game_load_ss_asset(game, "PHYS0.SS", &game->phys0, "PHYS0 overlay sheet")) {
    game->phys0_ok = true;
  }
  if (game_load_ss_asset(game, "CURSOR.SS", &game->cursor, "cursor sheet")) {
    game->cursor_ok = true;
  }
  if (game_load_ss_asset(game, "ICONS.SS", &game->unit_icons, "unit icon sheet")) {
    game->unit_icons_ok = true;
  }

  if (game_load_ff_asset(game, "FONTSMAL.FF", &game->menu_font, "menu font")) {
    game->menu_font_ok = true;
  }
  if (game_load_ff_asset(game, "FONTINTR.FF", &game->intro_font, "intro font")) {
    game->intro_font_ok = true;
  }
  if (game_load_ff_asset(game, "FONTTINY.FF", &game->colony_font, "colony font")) {
    game->colony_font_ok = true;
  }
}

/* AMER2.MP plus the Europe / colony / reports screen assets. */
static void game_create_load_screens(ColonizeGameState* game) {
  char mp_path[512];
  char mp_err[256];
  if (dos_compat_normalize_asset_path(game->resolved_data_dir, "AMER2.MP", mp_path, sizeof(mp_path))) {
    if (map_load_mp(mp_path, &game->world_map, mp_err, sizeof(mp_err))) {
      game->world_map_ok = true;
      game->map_cursor_x = game->world_map.width / 2;
      game->map_cursor_y = game->world_map.height / 2;
      game->map_view_x = game->map_cursor_x;
      game->map_view_y = game->map_cursor_y;
      diag_info(
        "Loaded world map AMER2.MP (%ux%u), cursor at %d,%d",
        game->world_map.width,
        game->world_map.height,
        game->map_cursor_x,
        game->map_cursor_y
      );
    } else {
      diag_warn("Failed to load AMER2.MP: %s", mp_err);
    }
  }

  char europe_err[256];
  if (europe_load(&game->europe, game->resolved_data_dir, europe_err, sizeof(europe_err))) {
    /* One treasury (audit G3): writers that hold only a save — colony-capture
     * plunder, combat ransom/loot — reach the human's live purse through this
     * registration (europe_set_live_screen). */
    europe_set_live_screen(&game->europe);
    europe_set_live_save(game->col1_ok ? &game->col1 : NULL);
    europe_set_popup_queue(&game->ai_popups);
    /* Bound AFTER europe_load: its memset wipes both handles (port_bugs.md #545).
     * @CMESSAGE wording for the Europe sale status line (port_bugs.md #376);
     * GAME.TXT for statuses europe.c composes itself (@KISSSORRY etc). */
    europe_set_labels(&game->europe, game->labels_ok ? &game->labels : NULL);
    europe_set_messages(&game->europe, &game->messages);
    game->europe_ok = true;
  } else {
    game->europe_ok = false;
    diag_warn("Failed to load Europe screen: %s", europe_err);
  }

  char colony_screen_err[256];
  if (colony_screen_load(&game->colony_screen, game->resolved_data_dir, colony_screen_err, sizeof(colony_screen_err))) {
    game->colony_screen_ok = true;
  } else {
    game->colony_screen_ok = false;
    diag_warn("Failed to load colony screen: %s", colony_screen_err);
  }

  char reports_err[256];
  reports_init(&game->reports);
  if (reports_load(&game->reports, game->resolved_data_dir, reports_err, sizeof(reports_err))) {
    game->reports_ok = true;
  } else {
    game->reports_ok = false;
    diag_warn("Failed to load report screens: %s", reports_err);
  }

  {
    char ss_path[512];
    char ss_err[128];
    if (dos_compat_normalize_asset_path(
          game->resolved_data_dir, "BUILDING.SS", ss_path, sizeof(ss_path)
        ) &&
        ss_load(ss_path, &game->pedia_buildings, ss_err, sizeof(ss_err))) {
      game->pedia_buildings_ok = true;
      game->pedia_town_hall_art =
        colony_screen_splice_town_hall_art(&game->pedia_buildings, game->resolved_data_dir);
      diag_info(
        "Loaded BUILDING.SS for Colonizopedia (%d sprites)",
        game->pedia_buildings.sprite_count
      );
    } else {
      game->pedia_buildings_ok = false;
    }
  }
}

static void game_europe_spawn_reservation(
  void* user, int nation, int* out_external, bool* out_human, int* out_census
) {
  const ColonizeGameState* game = user;
  *out_external = europe_offpool_unit_count(&game->europe, &game->units, game->human_nation);
  if (nation >= 0 && nation < 4 && game->col1_ok) {
    *out_human = game->col1.player[nation].control == 0;
  }
  if (out_census && nation >= 0 && nation < 4 && game->col1_ok) {
    *out_census = game->col1.stuff.all_unit_counts[nation];
  }
}

/* FUN_1427_06b4 refusal for a human nation: @TOOMANYUNITS (DS 0x1f3). */
static void game_spawn_refused(void* user, int nation) {
  (void)nation;
  ColonizeGameState* game = user;
  if (!game) {
    return;
  }
  char body[AI_POPUP_BODY_LEN];
  popup_msg_fill(&game->messages, "TOOMANYUNITS", NULL, "", body, sizeof(body));
  ai_popup_enqueue_ok(&game->ai_popups, AI_POPUP_TAG_INFO, NULL, body);
}

void game_register_europe_spawn_reservation(ColonizeGameState* game) {
  units_set_spawn_gate_hook(game_europe_spawn_reservation, game);
  units_set_spawn_refused_hook(game_spawn_refused);
}

ColonizeGameState* game_create(const ColonizeGameConfig* config) {
  ColonizeGameState* game = calloc(1, sizeof(*game));
  if (!game || !config) {
    free(game);
    return NULL;
  }
  game_create_reset_fields(game, config);
  game_register_europe_spawn_reservation(game);
  game_create_resolve_data_dir(game, config);
  game_create_load_text_assets(game, config);
  game_create_load_menu_art(game);
  game_create_load_sheets(game);
  game_create_load_screens(game);

  diag_info("Game config save_dir=%s", config->save_dir ? config->save_dir : "(null)");
  return game;
}

void game_set_platform(ColonizeGameState* game, ColonizePlatform* platform) {
  if (!game) {
    return;
  }
  game->platform = platform;
  units_set_combat_human_nation(game->human_nation);
  /* Window / Dock icon: the Caravel's ICONS.SS sprite, found through its @UNIT
   * row, so the art comes from the player's game data and nothing is shipped. */
  if (platform && game->units_ok && game->unit_icons_ok && game->unit_icons.has_palette) {
    const ColonizeUnitType* t =
      units_type(&game->units, units_kind_type_index(&game->units, UNITS_KIND_CARAVEL));
    if (t && t->icon_sprite >= 0 && t->icon_sprite < game->unit_icons.sprite_count) {
      const ColonizeSprite* sp = &game->unit_icons.sprites[t->icon_sprite];
      const int n = ss_icon_side(sp);
      uint32_t* argb = n > 0 ? malloc((size_t)n * (size_t)n * sizeof(uint32_t)) : NULL;
      if (argb) {
        ss_sprite_to_icon_argb(sp, &game->unit_icons.palette, argb);
        platform_set_window_icon(platform, argb, n, n);
        free(argb);
      }
    }
  }
  units_set_camera_edge_hook(game_camera_edge_center, game);
  ai_popup_set_camera_hook(game_popup_camera, game);
  units_set_phantom_lunge_hook(game_phantom_lunge, game);
}

void game_destroy(ColonizeGameState* game) {
  if (!game) {
    return;
  }
  units_set_move_watch(NULL, NULL);
  ai_popup_set_camera_hook(NULL, NULL);
  units_set_combat_watch(NULL, NULL);
  units_set_combat_dissolve(NULL, NULL);
  units_set_combat_popup_pump(NULL, NULL);
  units_set_camera_edge_hook(NULL, NULL);
  units_set_phantom_lunge_hook(NULL, NULL);
  ai_euro_set_watch(NULL, NULL);
  units_set_spawn_gate_hook(NULL, NULL);
  units_set_spawn_refused_hook(NULL);
  ai_set_native_score_plot(NULL, NULL);
  combat_analysis_set_presenter(NULL, NULL);
  /* pedia keeps pointers to game->labels / map_menu_txt, freed below. */
  pedia_set_chrome_catalogs(NULL, NULL);
  combat_analysis_close(&game->combat_analysis);
  declaration_close(&game->declaration);
  opening_close(&game->opening);
  closing_close(&game->closing);
  woodcut_close(&game->woodcut);
  woodcut_clear_pending();
  pik_free(&game->menu_bg);
  pik_free(&game->pedia_wood);
  /* Unregister before the screen dies (audit G3) — same register-once idiom
   * as the units_set_* watches above. */
  europe_set_live_screen(NULL);
  europe_set_live_save(NULL);
  europe_set_popup_queue(NULL);
  europe_free(&game->europe);
  colony_screen_free(&game->colony_screen);
  reports_free(&game->reports);
  ss_free(&game->exploits_sheet);
  ss_free(&game->menu_opentile);
  ss_free(&game->terrain);
  ss_free(&game->phys0);
  ss_free(&game->cursor);
  ss_free(&game->unit_icons);
  ss_free(&game->pedia_buildings);
  font_file_free(&game->menu_font);
  font_file_free(&game->intro_font);
  font_file_free(&game->colony_font);
  map_free(&game->world_map);
  col1_save_free(&game->col1);
  assets_msg_free(&game->messages);
  assets_msg_free(&game->map_menu_txt);
  assets_msg_free(&game->labels);
  assets_msg_free(&game->debug_txt);
  map_menu_free(&game->map_menu);
  map_panel_free(&game->map_panel);
  pick_music_close(&game->pick_music);
  cheat_list_close(&game->cheat_list);
  new_game_free(&game->new_game);
  assets_msg_free(&game->pedia);
  assets_msg_free(&game->names);
  debug_atlas_free(&game->debug_atlas);
  free(game);
}

void game_commit_new_campaign(ColonizeGameState* game) {
  if (!game) {
    return;
  }
  NewGameWizard* ng = &game->new_game;

  /* The campaign keeps the mod toggles the defaults hold now; the save
   * carries them, later edits of the defaults never reach this game.
   * colony_borders follows the same rule (RTST record 21): a new game seeds
   * it from settings.json, a Load takes the save's own value. */
  mods_campaign_set(settings_mods_new_campaign_mask());
  runtime_ext_colony_borders_set(settings_colony_borders_new_campaign());
  /* DS:0x83a6 still holds the outgoing game's last nation reseed; a new
   * campaign starts from the boot value, as a fresh process does. */
  dos_rng_set_83a6(-1);
  if (mods_on(MOD_MODERN_PRNG)) {
    /* Before map generation, which draws from it too. Campaign seed when one
     * is set, else wall clock mixed with a stack address (ASLR) so two new
     * games in one second still differ. */
    dos_rng_modern_seed(
      game->config.rng_seed_set ? (uint64_t)game->config.rng_seed
                                : (uint64_t)time(NULL) ^ ((uint64_t)(uintptr_t)&ng << 16)
    );
  }

  game->difficulty = ng->difficulty;
  game->human_nation = ng->nation;
  game->active_turn_nation = ng->nation;
  game->fog_view = -2;
  snprintf(game->leader_name, sizeof(game->leader_name), "%s", ng->leader_name);

  char err[256];
  map_free(&game->world_map);
  game->world_map_ok = false;
  units_set_occupancy_map(NULL);
  colonies_set_occupancy_map(NULL);

  char map_label[NEW_GAME_MAP_NAME_MAX];
  map_label[0] = '\0';

  ColonizeDosRng campaign_rng;
  memset(&campaign_rng, 0, sizeof(campaign_rng));
  bool share_campaign_rng = false;

  if (ng->generate_map || ng->path == NEW_GAME_PATH_NEW_WORLD ||
      ng->path == NEW_GAME_PATH_CUSTOMIZE) {
    uint32_t seed = ng->gen_params.seed;
    if (seed == 0) {
      seed = game_pick_rng_seed(game, game->elapsed_ms);
    }
    ng->gen_params.seed = seed;
    /*
     * DOS NEW WORLD: seed LCG → draw customize axes → reseed with same tick
     * before FUN_684c_08c0 (plan hypothesis 1). CUSTOMIZE keeps user axes;
     * only seed the LCG once for generate + tribe stream.
     */
    dos_rng_seed(&campaign_rng, seed);
    ng->gen_params.rng = &campaign_rng;
    ng->gen_params.focus_nation = game->human_nation;
    share_campaign_rng = true;
    if (ng->path == NEW_GAME_PATH_NEW_WORLD) {
      /* Hypothesis 1: draw customize axes, then reseed before FUN_684c_08c0. */
      map_gen_params_random(&ng->gen_params, seed);
      dos_rng_seed(&campaign_rng, seed);
      ng->gen_params.rng = &campaign_rng;
    }
    game->world_map_ok = map_generate(&game->world_map, &ng->gen_params, err, sizeof(err));
    if (!game->world_map_ok) {
      diag_error("new world map_generate failed: %s", err);
    }
    snprintf(
      map_label,
      sizeof(map_label),
      "%s",
      ng->path == NEW_GAME_PATH_CUSTOMIZE ? "CUSTOMIZE" : "NEW WORLD"
    );
  } else {
    char map_path[512];
    if (!dos_compat_normalize_asset_path(game->resolved_data_dir, ng->map_file, map_path, sizeof(map_path))) {
      str_path_join(map_path, sizeof(map_path), game->resolved_data_dir, ng->map_file);
    }
    game->world_map_ok = map_load_mp(map_path, &game->world_map, err, sizeof(err));
    /* DS:0x2174: set by the main menu (FUN_75c2_2778 raw 121815-121818) only when
     * the picked .MP name differs from DS:0x2166 "AMER2.MP". */
    bool picked_map = strcasecmp(ng->map_file, "AMER2.MP") != 0;
    if (!game->world_map_ok) {
      diag_error("new game map load failed (%s): %s", ng->map_file, err);
      if (dos_compat_normalize_asset_path(game->resolved_data_dir, "AMER2.MP", map_path, sizeof(map_path))) {
        game->world_map_ok = map_load_mp(map_path, &game->world_map, err, sizeof(err));
        picked_map = false;
      }
    }
    /*
     * port_bugs.md #2: map_load_mp marks scenario .MP maps fully explored
     * (no fog plane in the file) — fine for the pre-game-start default load,
     * but a real Original Americas/AMER2 campaign start must begin fogged
     * like NEW WORLD/CUSTOMIZE (map_generate's map_alloc zero-inits `seen`).
     * Clear it here; the landfall reveal below uncovers the starting area.
     */
    if (game->world_map_ok && game->world_map.seen) {
      memset(game->world_map.seen, 0, game->world_map.tile_count);
    }
    /* port_bugs.md: DOS runs the FUN_684c_08c0 tail on a loaded map too (HS rings,
     * arctic rows, hill/mountain tiles lose their forest class) — AMER2.MP
     * ships 146 forested hill/mountain tiles that DOS never draws as forest. */
    if (game->world_map_ok && game->world_map.terrain) {
      map_gen_finalize_border_and_forest(
        game->world_map.terrain, (int)game->world_map.width, (int)game->world_map.height
      );
    }
    /* FUN_684c_08c0 draws DS:0x190 before the loaded-map JMP (684c:08e2), so
     * a loaded map gets a seed too. DOS seed-100 Americas saves 365, the first
     * range(1,0x7fff) after seeding 100. The loaded map then falls through to
     * the same HS-rim band pick as a generated one (684c:08e2 -> 17f1 -> 1ad5,
     * raw 107131-107154) with no draws in between; the startup-only @SCENARIO
     * write (raw 121035) is overwritten. Seed 100 gives England (47,28) and
     * Spain (37,14), as the DOS save golden_idle_america_seed-100/000001.SAV. */
    if (game->world_map_ok) {
      ColonizeDosRng seed_rng;
      dos_rng_seed(&seed_rng, game_pick_rng_seed(game, game->elapsed_ms));
      game->world_map.prime_resource_seed = (uint16_t)dos_rng_range(&seed_rng, 1, 0x7fff);
      /* #1466: raw 107083-107130 after the finalize tail: Pacific walk (W-16),
       * offshore suppress (reads DS:0x190, hence after the seed) and AMER2 stamp. */
      map_gen_pacific_and_suppress(&game->world_map, true, picked_map);
      map_gen_assign_euro_landfalls(&game->world_map, &seed_rng, game->human_nation, true);
    }
    snprintf(map_label, sizeof(map_label), "%s", ng->map_file[0] ? ng->map_file : "AMER2.MP");
  }

  col1_save_free(&game->col1);
  game->col1_ok = false;
  game->game_year = 1492;
  game->game_autumn = 0;
  game->turn_number = 0;
  europe_reset_campaign_nation(&game->europe, game->human_nation);
  if (game->names_ok) {
    europe_set_nation(&game->europe, game->human_nation, &game->names);
  }
  /* DOS FUN_38fd_6024 seeds the recruit pool from the chosen difficulty;
   * europe_reset_campaign_nation had to guess Discoverer because it runs
   * before any col1 exists. */
  europe_seed_pool(&game->europe, game->difficulty, true);
  /* Wipe live colonies but restore @BUILDING / COLONY.TXT so founding can grant starters. */
  colonies_init(&game->colonies);
  game->colonies_ok = false;
  if (game->names_ok) {
    if (!colonies_load_buildings(&game->colonies, &game->names)) {
      diag_warn("Failed to reload @BUILDING after new campaign init");
    }
  }
  {
    char colony_txt[512];
    if (dos_compat_normalize_asset_path(
          game->resolved_data_dir, "COLONY.TXT", colony_txt, sizeof(colony_txt)
        )) {
      game->colonies_ok = colonies_load_names(&game->colonies, colony_txt);
    }
  }
  if (!game->colonies_ok) {
    game->colonies_ok = game->colonies.building_type_count > 0;
  }

  int sx = 39, sy = 10;
  if (ng->generate_map || ng->path == NEW_GAME_PATH_NEW_WORLD ||
      ng->path == NEW_GAME_PATH_CUSTOMIZE) {
    /* FUN_684c LAB_684c_1b4c HS-rim landfall for human nation. */
    if (!map_gen_euro_landfall(&game->world_map, game->human_nation, &sx, &sy)) {
      if (!map_gen_pick_start(
            &game->world_map, game->human_nation, -1, -1, 0, &sx, &sy
          )) {
        sx = game->world_map.width / 2;
        sy = game->world_map.height / 2;
      }
    }
  } else if (!map_gen_euro_landfall(&game->world_map, game->human_nation, &sx, &sy)) {
    char stem[64];
    snprintf(stem, sizeof(stem), "%s", ng->map_file);
    char* dot = strrchr(stem, '.');
    if (dot) {
      *dot = '\0';
    }
    new_game_scenario_start(
      game->names_ok ? &game->names : NULL, stem, game->human_nation, &sx, &sy
    );
  }

  if (game->world_map_ok && game->units_ok) {
    units_set_occupancy_map(&game->world_map);
    colonies_set_occupancy_map(&game->world_map);
    units_new_world_start(
      &game->units, &game->world_map, sx, sy, game->human_nation, game->difficulty
    );
    if (game->units.selected_id >= 0) {
      const ColonizeUnit* u = units_get_const(&game->units, game->units.selected_id);
      if (u) {
        game->map_cursor_x = u->x;
        game->map_cursor_y = u->y;
        game->map_view_x = u->x;
        game->map_view_y = u->y;
      }
    } else {
      game->map_cursor_x = sx;
      game->map_cursor_y = sy;
      game->map_view_x = sx;
      game->map_view_y = sy;
    }

    char stem[64];
    stem[0] = '\0';
    if (ng->map_file[0] && ng->path == NEW_GAME_PATH_AMERICA) {
      snprintf(stem, sizeof(stem), "%s", ng->map_file);
      char* dot = strrchr(stem, '.');
      if (dot) {
        *dot = '\0';
      }
    }
    AiNewGameParams ai;
    memset(&ai, 0, sizeof(ai));
    ai.col1 = &game->col1;
    ai.col1_ok = &game->col1_ok;
    ai.map = &game->world_map;
    ai.units = &game->units;
    ai.europe = &game->europe;
    ai.names = game->names_ok ? &game->names : NULL;
    ai.data_dir = game->resolved_data_dir;
    ai.human_nation = game->human_nation;
    ai.human_mask = ng->human_mask;
    ai.difficulty = game->difficulty;
    ai.leader_name = game->leader_name;
    ai.use_tribe_txt = (ng->path == NEW_GAME_PATH_AMERICA);
    ai.customize = (ng->path == NEW_GAME_PATH_CUSTOMIZE);
    ai.map_stem = stem[0] ? stem : NULL;
    ai.human_start_x = sx;
    ai.human_start_y = sy;
    ai.rng_seed = game_pick_rng_seed(game, game->elapsed_ms);
    ai.rng_seed_set = game->config.rng_seed_set || (ai.rng_seed != 0);
    if (ng->path == NEW_GAME_PATH_NEW_WORLD || ng->path == NEW_GAME_PATH_CUSTOMIZE) {
      ai.rng_seed = ng->gen_params.seed;
      ai.rng_seed_set = true;
    }
    if (share_campaign_rng) {
      ai.rng = &campaign_rng;
    }
    char ai_err[256];
    if (!ai_init_new_game(&ai, ai_err, sizeof(ai_err))) {
      diag_warn("ai_init_new_game failed: %s", ai_err[0] ? ai_err : "unknown");
    }
    game_viewpoint_turn_pass(game); /* FUN_75c2 raw 121604-121608: DS:0x5396 (#1573) */
    /* @MULTI start: FUN_75c2_10ae typed the leader name into England's
     * record (DS:0x5398 was 0 then); the fixed power carries its own. */
    if (ng->human_mask != 0 && game->col1_ok) {
      snprintf(game->leader_name, sizeof(game->leader_name), "%s",
               game->col1.player[game->human_nation].name);
    }
    colony_screen_set_layout_seed(&game->colony_screen, game->col1.post_map.boot_timer);
    /* DS:0x336 badge-numbers toggle rides the save (stuff.ui_toggle_336, 0 = off). */
    game->colony_screen.show_production_numbers = game->col1.stuff.ui_toggle_336 != 0;
    /*
     * ai_init_new_game seeds the DOS new-game words; a loaded settings.json
     * then overrides them with the player's remembered options. Gated on
     * settings_is_loaded so harnesses that never call settings_init (tests,
     * goldens) keep the untouched DOS defaults.
     */
    if (game->col1_ok && settings_is_loaded()) {
      settings_apply_to_head(settings_get(), &game->col1.head);
      sound_set_options(settings_sound_options(settings_get()));
    }
    if (share_campaign_rng) {
      game->move_rng = campaign_rng;
    } else {
      dos_rng_seed(&game->move_rng, ai.rng_seed);
    }
    game->ai_rng_seed = ai.rng_seed;
    /* FUN_38fd_6024 — new campaign only: recruit LFSR + pools for all four
     * nations, then the 16 opening prices, on its own stream reseeded from
     * the campaign seed (DOS DS:0x83a6; port_bugs.md #1058). Load path keeps the
     * save's bytes. */
    const ColonizeWorld w = game_world(game);
    europe_seed_campaign_w(
      &w,
      (uint32_t)ai.rng_seed
    );
    /*
     * FUN_3844_00f2 opens turn 0 with nation 0's 5e52, whose first act is
     * FUN_38fd_0058(0, -1): that nation's price track plus the one DS:0x53ea
     * pool decay every DOS save carries before its first EOT (SEED100.SAV,
     * TURN1.SAV; port_bugs.md #1084). The port's batched EOT tick covers later
     * rounds only.
     */
    if (game->col1_ok) {
      const ColonizeWorld mw = game_world(game);
      if (game->human_nation == 0) {
        europe_tick_market_prices_w(&mw, 0, 0u);
      } else {
        europe_nation_tick_market_prices_w(&mw, 0, 0u);
      }
    }
    /*
     * Reveal around owned units and colonies. Was NEW WORLD/CUSTOMIZE-only in
     * practice — scenario .MP starts (Original Americas/AMER2) used to load
     * fully explored, so this loop was a no-op there (port_bugs.md #2, fixed
     * by clearing `seen` after map_load_mp above).
     */
    if (game->world_map_ok) {
      for (int i = 0; i < units_slot_end(&game->units); ++i) {
        const ColonizeUnit* u = &game->units.units[i];
        if (!u->active || !units_is_on_map(u) ||
            !col1_nation_is_human(&game->col1, u->nation_id, game->human_nation)) {
          continue;
        }
        const ColonizeWorld w = game_world(game);
        (void)units_reveal_sight_w(&w, u);
      }
      for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
        const ColonizeColony* c = &game->colonies.colonies[i];
        if (!c->active || !col1_nation_is_human(&game->col1, c->nation_id, game->human_nation)) {
          continue;
        }
        map_reveal_radius(&game->world_map, c->x, c->y, c->nation_id, 2);
      }
    }
    if (game->units.selected_id >= 0) {
      const ColonizeUnit* u = units_get_const(&game->units, game->units.selected_id);
      if (u) {
        game->map_cursor_x = u->x;
        game->map_cursor_y = u->y;
        game->map_view_x = u->x;
        game->map_view_y = u->y;
      }
    }
  }

  sound_set_bgm(1);
  sound_play(0x39); /* FUN_75c2_235c new-game init: Hornpipe first (75c2:2474) */
  const uint8_t human_mask = ng->human_mask;
  new_game_cancel(ng);
  /* Drop the unit hand-off, Land Ho scan, burial tail and colony open the
   * previous campaign left parked, as game_apply_col1_save does. */
  game->turn_flow_deferred = false;
  game->landho_deferred = false;
  game->burial_tail_unit_plus1 = 0;
  game->found_open_colony_id = -1;
  game_unit_group_clear(game); /* its ids named the outgoing game's units */
  game_map_zoom_set(game, 0);  /* DS:0x184 rides a load's save; a new game starts unzoomed */
  game->in_menu = false;
  game->view_pieces_mode = false;
  game->player_had_control = false;
  /* The year loop starts afresh, as on a load: a lost war's throne audience
   * is answered while the end of turn is parked, and its retire chain reaches
   * the title menu through the Hall of Fame without game_end_to_title. */
  memset(&game->turn_proc, 0, sizeof(game->turn_proc));
  /* Hot-seat: the year loop opens at slot 0, so the lowest human moves
   * first, with its @MULTINEXT (FUN_130d_0290 raw 6366-6390). */
  if (game->col1_ok && col1_save_hotseat(&game->col1)) {
    int first = 0;
    while (first < 3 && (human_mask & (1u << first)) == 0) {
      ++first;
    }
    game_hotseat_begin_turn(game, first);
    game_move_pieces_entry(game);
    const ColonizeUnit* u = units_get_const(&game->units, game->units.selected_id);
    if (u && u->nation_id == game->human_nation) {
      game->map_cursor_x = u->x;
      game->map_cursor_y = u->y;
      game_set_view_center(game, u->x, u->y);
    }
  }
  game_demo_after_new_campaign(game);
  game->status[0] = '\0';
  diag_info(
    "NEWGAME %s of %s, difficulty %d, map %s, year %u",
    game->leader_name,
    new_game_nation_name(game->human_nation),
    game->difficulty,
    map_label,
    (unsigned)game->game_year
  );
}

/*
 * GAME.TXT @BEGINMENU option rows, in DOS's own file order. Dispatch is by
 * ROW, never by label: the port compiles none of the game's wording, and a
 * translated or re-worded menu must still work. A sixth row, if a data dir
 * supplies one, is the quit row (DOS has none; Esc quits there).
 */
enum {
  TITLE_MENU_ROW_NEW_WORLD = 0,
  TITLE_MENU_ROW_AMERICA = 1,
  TITLE_MENU_ROW_CUSTOMIZE = 2,
  TITLE_MENU_ROW_LOAD = 3,
  TITLE_MENU_ROW_HALL_OF_FAME = 4,
  TITLE_MENU_ROW_EXIT = 5
};

void activate_menu_selection(ColonizeGameState* game) {
  if (game->menu_selection < 0 || game->menu_selection >= game->menu_option_count) {
    return;
  }
  diag_info("Menu selected: row %d (%s)", game->menu_selection, game->menu_options[game->menu_selection]);

  /* data/mods @MODBEGINMENU: settings.json mods defaults, page 1 of the mods
   * checklist (game_apply_options_result chains the next pages). */
  if (game->menu_selection == game->menu_mods_row) {
    (void)options_dialog_open_mods(
      &game->options_dlg, &game->messages, settings_mods_mask(settings_get()), 0
    );
    return;
  }

  switch (game->menu_selection) {
    case TITLE_MENU_ROW_EXIT: {
    game_enqueue_yes_no(
      game, GAME_MAP_CONFIRM_TITLE_EXIT, -1, "DOS", "", NULL
    );
    return;
    }
    case TITLE_MENU_ROW_LOAD: {
    game_open_save_load(game, SAVE_LOAD_MODE_LOAD);
    return;
    }
    case TITLE_MENU_ROW_HALL_OF_FAME: {
    game->in_menu = false;
    game->in_hall_of_fame = true;
    game->hof_inserted = -1; /* FUN_41f2_0f56(NULL): local_156 stays -1 */
    return;
    }
    case TITLE_MENU_ROW_CUSTOMIZE: {
    game->in_menu = false;
    new_game_begin(
      &game->new_game,
      NEW_GAME_PATH_CUSTOMIZE,
      game->resolved_data_dir,
      &game->messages,
      game->names_ok ? &game->names : NULL
    );
    return;
    }
    case TITLE_MENU_ROW_AMERICA: {
    game->in_menu = false;
    new_game_begin(
      &game->new_game,
      NEW_GAME_PATH_AMERICA,
      game->resolved_data_dir,
      &game->messages,
      game->names_ok ? &game->names : NULL
    );
    return;
    }
    case TITLE_MENU_ROW_NEW_WORLD: {
    game->in_menu = false;
    new_game_begin(
      &game->new_game,
      NEW_GAME_PATH_NEW_WORLD,
      game->resolved_data_dir,
      &game->messages,
      game->names_ok ? &game->names : NULL
    );
    return;
    }
    default:
      break;
  }
}
