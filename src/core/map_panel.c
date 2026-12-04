#include "core/map_panel.h"
#include "core/map_panel_internal.h"
#include "core/unit_chrome_draw.h"

/*
 * Map right sidebar & minimap.
 *
 * Sections:
 *  - Tile rect, load/free, view clamp & minimap rect/click (map_panel_tile_rect .. map_panel_minimap_click)
 *  - Name/label helpers & tribe tint/chrome on the map (map_panel_section_line .. map_panel_render_tribes_on_map_w)
 *  - Stack detail text, ranking, collect & cargo icons (map_panel_tile_flag .. map_panel_draw_cargo_icons)
 *  - Village trade intel, orders text, stack rows & panel render (map_panel_draw_village_trade_intel .. map_panel_render_w)
 */

#include "core/ai.h"

#include <stdio.h>
#include <string.h>

#include "core/colony.h"
#include "core/fb.h"
#include "core/map_menu.h"
#include "core/reports.h"
#include "core/reports_names.h"
#include "core/ss.h"
#include "core/strutil.h"
#include "core/turn.h"
#include "core/ui_colors.h"
#include "core/units_cargo.h"
#include "core/unit_chrome.h"
#include "core/village_trade_intel.h"
#include "platform/diagnostics.h"
#include "platform/platform.h"

/* ICONS.SS #22–37 match NAMES.TXT @CARGO (same as colony warehouse strip). */
#define MAP_PANEL_CARGO_ICON_BASE 22
/* World-map / sidebar markers: ICONS.SS European colonies #0–3, Indian villages #10–13. */
#define MAP_PANEL_COLONY_ICON_NONE 3
#define MAP_PANEL_TRIBE_ICON_BASE 10
#define MAP_PANEL_TRIBE_ICON_COUNT 4

enum {
  MAP_PANEL_COL_VIEW_RECT = 15,
  MAP_PANEL_COL_TEXT = COLONIZE_COL_BASIC,
  MAP_PANEL_COL_EMPHASIS = COLONIZE_COL_HILITE,
  MAP_PANEL_COL_LINE = 0,
  /* Dark orange on TERRAIN/WOODTILE palettes (index 90 is muted tan). */
  MAP_PANEL_COL_MINIMAP_BORDER = 6
};

void map_panel_tile_rect(
  const ColonizeSpriteSheet* sheet,
  int origin_x,
  int origin_y,
  int rect_w,
  int rect_h,
  ColonizeFramebuffer8* framebuffer
) {
  ss_tile_rect(sheet, origin_x, origin_y, rect_w, rect_h, framebuffer);
}

/* FUN_6a9f_0034 / FUN_6a9f_0000: byte 0x88 of a 16x16 sprite = its centre pixel (8,8). */
static uint8_t map_panel_sprite_centre(const ColonizeSpriteSheet* sheet, int idx) {
  if (idx < 0 || idx >= sheet->sprite_count) {
    return 0;
  }
  const ColonizeSprite* sp = &sheet->sprites[idx];
  if (!sp->pixels || sp->width <= 8 || sp->height <= 8) {
    return 0;
  }
  return sp->pixels[8 * sp->width + 8];
}

/* FUN_6a9f_0068 (DS:0xa576): TERRAIN sprite i for classes i, i+8, i+16 (i 0..7) and 24..26,
 * PHYS0 0x21 / 0x31 (1-based) for the 0x1b / 0x1c hill / mountain pseudo-classes. Same table
 * as MAPEDIT FUN_1b56_006c (me_build_minimap_colors). */
static void map_panel_load_minimap_colors(MapPanel* panel, const char* data_dir) {
  char path[512];
  char err[256];
  ColonizeSpriteSheet sheet;
  if (dos_compat_normalize_asset_path(data_dir, "TERRAIN.SS", path, sizeof(path)) &&
      ss_load(path, &sheet, err, sizeof(err))) {
    for (int i = 0; i < 27; ++i) {
      panel->minimap_color[i] =
        map_panel_sprite_centre(&sheet, map_terrain_index_to_sprite(i < 24 ? (i & 7) : i));
    }
    ss_free(&sheet);
  }
  if (dos_compat_normalize_asset_path(data_dir, "PHYS0.SS", path, sizeof(path)) &&
      ss_load(path, &sheet, err, sizeof(err))) {
    panel->minimap_color[0x1b] = map_panel_sprite_centre(&sheet, 0x21 - 1);
    panel->minimap_color[0x1c] = map_panel_sprite_centre(&sheet, 0x31 - 1);
    ss_free(&sheet);
  }
}

bool map_panel_load(MapPanel* panel, const char* data_dir, const ColonizeMsgCatalog* labels) {
  if (!panel || !data_dir) {
    return false;
  }
  memset(panel, 0, sizeof(*panel));
  str_copy_trunc(panel->label_moves, sizeof(panel->label_moves), "");
  str_copy_trunc(panel->label_locat, sizeof(panel->label_locat), "");
  str_copy_trunc(panel->label_with, sizeof(panel->label_with), "");

  if (labels) {
    const ColonizeMsgSection* info = assets_msg_find(labels, "INFO");
    if (info && info->line_count >= 1) {
      str_copy_trunc(panel->label_moves, sizeof(panel->label_moves), info->lines[0]);
    }
    if (info && info->line_count >= 2) {
      str_copy_trunc(panel->label_locat, sizeof(panel->label_locat), info->lines[1]);
    }
    if (info && info->line_count >= 3) {
      str_copy_trunc(panel->label_with, sizeof(panel->label_with), info->lines[2]);
    }
  }

  char path[512];
  char err[256];
  if (dos_compat_normalize_asset_path(data_dir, "WOODTILE.SS", path, sizeof(path))) {
    if (ss_load(path, &panel->wood_tile, err, sizeof(err))) {
      panel->wood_ok = true;
    } else {
      diag_warn("map_panel: WOODTILE.SS: %s", err);
    }
  }
  map_panel_load_minimap_colors(panel, data_dir);
  /* NAMEPLAT.SS belongs to the Europe / colony screens: DOS FUN_49dd_0424
   * draws the selected unit straight onto the wood panel, no plate. */
  return true;
}

void map_panel_free(MapPanel* panel) {
  if (!panel) {
    return;
  }
  ss_free(&panel->wood_tile);
  memset(panel, 0, sizeof(*panel));
}

bool map_panel_contains_xy(int mouse_x, int mouse_y) {
  return mouse_x >= MAP_PANEL_X && mouse_x < screen_geom_w() && mouse_y >= MAP_MENU_BAR_H &&
         mouse_y < screen_geom_h();
}

void map_panel_clamp_view_origin(
  int map_w,
  int map_h,
  int center_x,
  int center_y,
  int view_cols,
  int view_rows,
  int* out_view_x,
  int* out_view_y
) {
  /* FUN_6ba1_000c zoom-0: origin ≥ 1 and ≤ map − view − 1 (never show rim). */
  int ox = center_x - (view_cols > 0 ? view_cols / 2 : 0);
  int oy = center_y - (view_rows > 0 ? view_rows / 2 : 0);
  const int min_o = 1;
  int max_ox = map_w - view_cols - 1;
  int max_oy = map_h - view_rows - 1;
  if (max_ox < min_o) {
    ox = min_o;
  } else {
    ox = clamp_int(ox, min_o, max_ox);
  }
  if (max_oy < min_o) {
    oy = min_o;
  } else {
    oy = clamp_int(oy, min_o, max_oy);
  }
  if (out_view_x) {
    *out_view_x = ox;
  }
  if (out_view_y) {
    *out_view_y = oy;
  }
}

void map_panel_view_pixel_shift(
  int map_w,
  int map_h,
  int view_x,
  int view_y,
  int view_cols,
  int view_rows,
  int* out_sx,
  int* out_sy
) {
  const int max_ox = map_w - view_cols - 1;
  const int max_oy = map_h - view_rows - 1;
  if (out_sx) {
    *out_sx = (max_ox >= 1 && view_x == max_ox)
      ? MAP_VIEW_TILE_COLS * MAP_VIEW_TILE_W - MAP_VIEW_W
      : 0;
  }
  if (out_sy) {
    *out_sy = (max_oy >= 1 && view_y == max_oy)
      ? MAP_VIEW_TILE_ROWS * MAP_VIEW_TILE_H - MAP_VIEW_H
      : 0;
  }
}

void map_panel_minimap_rect(
  const ColonizeWorldMap* map,
  int view_x,
  int view_y,
  int view_cols,
  int view_rows,
  int* out_x,
  int* out_y,
  int* out_w,
  int* out_h,
  int* out_origin_x,
  int* out_origin_y
) {
  const int map_w = (map && map->width > 0) ? (int)map->width : 58;
  const int map_h = (map && map->height > 0) ? (int)map->height : 72;
  /* Window covers the visible interior (w−2 / h−2), never the 1-tile rim. */
  const int interior_w = map_w >= 2 ? map_w - 2 : map_w;
  const int interior_h = map_h >= 2 ? map_h - 2 : map_h;
  int w = interior_w < MAP_PANEL_MINIMAP_W ? interior_w : MAP_PANEL_MINIMAP_W;
  int h = interior_h < MAP_PANEL_MINIMAP_H ? interior_h : MAP_PANEL_MINIMAP_H;

  /* FUN_6a9f_0118 (OVL22 0x58a): screen x = tile - origin + 0xfc, y = tile - origin + 9;
   * 0xfc is MAP_PANEL_X + 12 at 320 wide (port_bugs.md #1844). */
  const int px = MAP_PANEL_X + 0xfc - 0xf0;
  /* Brown top border at MAP_MENU_BAR_H touches the menu black rule above. */
  const int py = MAP_PANEL_MINIMAP_ORIGIN_Y;

  const int view_cx = view_x + (view_cols > 0 ? view_cols / 2 : 0);
  const int view_cy = view_y + (view_rows > 0 ? view_rows / 2 : 0);
  int origin_x = view_cx - w / 2;
  int origin_y = view_cy - h / 2;
  const int min_o = 1;
  int max_ox = map_w - 1 - w;
  int max_oy = map_h - 1 - h;
  if (max_ox < min_o) {
    origin_x = min_o;
  } else {
    origin_x = clamp_int(origin_x, min_o, max_ox);
  }
  if (max_oy < min_o) {
    origin_y = min_o;
  } else {
    origin_y = clamp_int(origin_y, min_o, max_oy);
  }

  if (out_w) {
    *out_w = w;
  }
  if (out_h) {
    *out_h = h;
  }
  if (out_x) {
    *out_x = px;
  }
  if (out_y) {
    *out_y = py;
  }
  if (out_origin_x) {
    *out_origin_x = origin_x;
  }
  if (out_origin_y) {
    *out_origin_y = origin_y;
  }
}

bool map_panel_minimap_click(
  const ColonizeWorldMap* map,
  int view_x,
  int view_y,
  int view_cols,
  int view_rows,
  int mouse_x,
  int mouse_y,
  int* out_tile_x,
  int* out_tile_y
) {
  if (!map || map->width == 0 || map->height == 0) {
    return false;
  }
  int ox, oy, mw, mh, origin_x, origin_y;
  map_panel_minimap_rect(
    map, view_x, view_y, view_cols, view_rows, &ox, &oy, &mw, &mh, &origin_x, &origin_y
  );
  if (mouse_x < ox || mouse_y < oy || mouse_x >= ox + mw || mouse_y >= oy + mh) {
    return false;
  }
  int tx = origin_x + (mouse_x - ox);
  int ty = origin_y + (mouse_y - oy);
  if (!map_coords_inset(map, tx, ty)) {
    return false;
  }
  if (out_tile_x) {
    *out_tile_x = tx;
  }
  if (out_tile_y) {
    *out_tile_y = ty;
  }
  return true;
}


static const char* map_panel_section_line(
  const ColonizeMsgCatalog* names, const char* section, int index
) {
  if (!names || !section || index < 0) {
    return NULL;
  }
  const ColonizeMsgSection* sec = assets_msg_find(names, section);
  if (!sec || index >= sec->line_count) {
    return NULL;
  }
  return sec->lines[index];
}

static void map_panel_terrain_name(
  const ColonizeMsgCatalog* names, int pedia_index, char* out, size_t out_size
) {
  const char* line = NULL;
  if (pedia_index >= 0 && pedia_index <= 7) {
    line = map_panel_section_line(names, "UNFORESTED", pedia_index);
  } else if (pedia_index >= 8 && pedia_index <= 15) {
    line = map_panel_section_line(names, "FORESTED", pedia_index - 8);
  } else if (pedia_index == 24) {
    line = map_panel_section_line(names, "OTHER", 0);
  } else if (pedia_index == 25) {
    line = map_panel_section_line(names, "OTHER", 1);
  } else if (pedia_index == 26) {
    line = map_panel_section_line(names, "OTHER", 2);
  } else if (pedia_index == 27) {
    line = map_panel_section_line(names, "OTHER", 3);
  } else if (pedia_index == 28) {
    line = map_panel_section_line(names, "OTHER", 4);
  }
  assets_msg_csv_field(line ? line : "", 0, out, out_size);
  if (pedia_index >= 8 && pedia_index <= 15 && out[0]) {
    /* FUN_281f_01e6 appends the shared @OTHER_NAMES row 0 suffix after the
     * @FORESTED stem. NAMES stores "Tropical" + "Forest" separately; the
     * sidebar used to stop after the first half (port_bugs.md #943). */
    const char* forest_line = map_panel_section_line(names, "OTHER_NAMES", 0);
    char forest[24];
    assets_msg_csv_field(forest_line ? forest_line : "", 0, forest, sizeof(forest));
    if (forest[0]) {
      const size_t used = strlen(out);
      snprintf(out + used, out_size > used ? out_size - used : 0, " %s", forest);
    }
  }
}

/*
 * DOS `FUN_2f2b_0842`: an Ocean square that is not part of the open sea is
 * described as "Lake" (LABELS.TXT @MISC 40) rather than through the
 * NAMES.TXT @OTHER terrain table. `map` may be NULL for callers that only
 * have a terrain index.
 */
static void map_panel_terrain_name_at(
  const ColonizeMsgCatalog* names,
  const ColonizeMsgCatalog* labels,
  const ColonizeWorldMap* map,
  int x,
  int y,
  int pedia_index,
  char* out,
  size_t out_size
) {
  if (map && map_tile_is_lake(map, x, y)) {
    const char* lake = map_panel_section_line(labels, "MISC", 40);
    snprintf(out, out_size, "%s", lake ? lake : "");
    return;
  }
  map_panel_terrain_name(names, pedia_index, out, out_size);
}

static void map_panel_resource_name(
  const ColonizeMsgCatalog* names, int resource_type, char* out, size_t out_size
) {
  const char* line = map_panel_section_line(names, "RESOURCE", resource_type);
  assets_msg_csv_field(line ? line : "", 0, out, out_size);
}

/* @TRIBES field 1, the singular tribe word ("Inca") the sidebar names one
 * settlement with; reports_tribe_singular_name reads the live NAMES.TXT and
 * falls back to the same literals. */
static const char* map_panel_tribe_short(int nation_id) {
  const int idx = nation_id - 4;
  if (idx < 0 || idx >= 8) {
    return "";
  }
  return reports_tribe_singular_name(idx);
}

static const char* map_panel_euro_country(
  const ColonizeCol1Save* col1, const char* nation_name, int nation_id, int human_nation
) {
  if (nation_id >= 0 && nation_id < 4 && col1) {
    if (col1_player_country_name(col1, nation_id)[0]) {
      return col1_player_country_name(col1, nation_id);
    }
  }
  /* nation_name is the HUMAN nation's name — only valid for their own tiles
   * (was keyed to nation 0, which mislabeled colonies for non-English play). */
  if (nation_name && nation_name[0] && nation_id == human_nation) {
    return nation_name;
  }
  if (nation_id >= 0 && nation_id < 4) {
    return reports_nation_country_name(nation_id);
  }
  return "";
}

static void map_panel_parenthesized(char* out, size_t out_size, const char* word) {
  snprintf(out, out_size, word && word[0] ? "(%s)" : "%s", word ? word : "");
}


/*
 * Native-settlement map chrome — alarm marks and the mission cross, straight
 * off FUN_112b_0790's disassembly (CODE_5:112b:09c4..0b8c). Ghidra drops the
 * register arguments to FUN_1b9e_000a, so the geometry below comes from the
 * raw instruction stream: the fill takes colour and height on the stack, x in
 * AX, y in DX and width in BX, and the function's own incoming DX/BX are the
 * tile's screen x/y.
 *
 * Alarm marks. `FUN_281f_0316` (ai_indian_village_threat) yields the
 * threatening nation and a score. Nothing is drawn when no nation scores.
 * When the threat *is* the viewing nation, the colour comes from the alarm
 * tier — `tribe.alarm[nation] >> 5` clamped 0..3, forced to 3 once
 * alarm_by_player reaches 0x4a — as 0x0a / 0x0b / 0x0e / 0x0c, over a black
 * surround. When it is some other European, one mark is drawn in *that*
 * nation's colour instead (DS:0x848), telling you who they are angry at:
 * surround in the bright shade, bar in the dark one.
 *
 * The count is the score, not the tier: the loop runs while a counter seeded
 * with the score stays >= 0, subtracting 4 each pass, so it is score/4 + 1
 * marks stepping 2px (they overlap, being 3px wide). The final mark is dimmed
 * by 8 whenever that counter has dropped to 2 or less — a partial-step read on
 * the last one.
 *
 * Each mark: a 3x7 surround, a 1x5 coloured bar inset (1,1), then a single
 * surround-coloured pixel four rows down that splits the bar into stem + dot.
 *
 * Mission cross. Drawn just right of the marks whenever the settlement's
 * mission byte is non-negative: a 5x6 black pad, a 1x4 vertical bar at pad+2,
 * and a 3x1 horizontal bar at pad+1 one row below the bar's top — a Latin
 * cross, not an exclamation mark. Colour is the owning nation's (DS:0x848 =
 * {12, 9, 14, 13}) less 8 for a plain mission, full brightness for a Jesuit
 * one (`CMP CX,1; SBB AL,AL; AND AL,0xf8` = -8 exactly when the 0x10 bit is
 * clear).
 */
static const uint8_t k_map_panel_nation_color[4] = {12u, 9u, 14u, 13u};

/*
 * port_bugs.md #364 ("Dutch mission cross is pink"): DS:0x848's indices are
 * ICONS.SS-native, and the map is drawn through TERRAIN.SS's palette, which
 * puts plain EGA magenta back in slots 13 (bright) and 5 (index-8 dark) —
 * the two the Dutch use. Ask unit_chrome for the nearest match to the real
 * (255,113,0)/(170,73,0) pair in whatever palette is actually active; with
 * no palette (tests, headless renders) fall back to the raw DOS index.
 */
static uint8_t map_panel_nation_shade(
  int nation_id, const ColonizePalette* active_palette, bool dim
) {
  const uint8_t raw = k_map_panel_nation_color[nation_id];
  const uint8_t raw_dim = raw >= 8u ? (uint8_t)(raw - 8u) : raw;
  int bright = -1;
  int dark = -1;
  unit_chrome_nation_shades_for_palette(nation_id, active_palette, &bright, &dark);
  if (dim) {
    return dark >= 0 ? (uint8_t)dark : raw_dim;
  }
  return bright >= 0 ? (uint8_t)bright : raw;
}

/* Alarm marks name who the tribe is angry at, so during the WoI the crown
 * slot is the REF: white/grey like its unit badges (unit_chrome_draw.c),
 * not the borrowed peer's shade. Mission crosses keep the founder's shade. */
static uint8_t map_panel_alarm_shade(
  int nation_id, const ColonizePalette* active_palette, bool dim
) {
  if (nation_id == unit_chrome_crown_nation()) {
    if (!active_palette) {
      return dim ? 7u : 15u;
    }
    return dim ? assets_palette_nearest_rgb(active_palette, 180, 180, 180)
               : assets_palette_nearest_rgb(active_palette, 255, 255, 255);
  }
  return map_panel_nation_shade(nation_id, active_palette, dim);
}

/*
 * Tribe tint dots on the low-tech village sprites — DOS FUN_112b_0790
 * (CODE_5:112b:0815..0999). ICONS.SS #10 (nomadic camp, tech 0) and #11
 * (aboriginal village, tech 1) are shared by several tribes, so DOS paints a
 * few pixels of the tribe's own @TRIBES colour (DS:0x84c, indexed by
 * tribe = nation_id - 4) onto the sprite. Tech >= 2 (#12/#13) gets nothing.
 *
 * Marks are FUN_1b9e_000a rect fills (x in AX, y in DX, width in BX, colour
 * and height on the stack — height is 1 for every one of these), offsets
 * relative to the tile's screen origin (local_66 = x, local_64 = y):
 *
 *   scale 100   tech 0: (+3,+4,w1) (+12,+4,w1) (+9,+6,w1)
 *               tech 1: (+4,+9,w2) (+9,+11,w3)
 *   scale 50    tech 0: (+2,+2,w1) (+6,+2,w1)  (+5,+3,w1)
 *               tech 1: (+2,+4,w1) (+5,+5,w1)
 *
 * The viewport draws at scale 100; the 50 rows are kept for the half-scale
 * caller DOS shares this body with.
 */
typedef struct {
  int8_t dx;
  int8_t dy;
  int8_t w;
} MapPanelTribeDot;

static const MapPanelTribeDot k_tribe_dots_100_tech0[3] = {
  {3, 4, 1}, {12, 4, 1}, {9, 6, 1}
};
static const MapPanelTribeDot k_tribe_dots_100_tech1[2] = {{4, 9, 2}, {9, 11, 3}};

static void map_panel_draw_tribe_tint(
  ColonizeFramebuffer8* framebuffer,
  const ColonizeCol1Tribe* t,
  int tech,
  int tile_px,
  int tile_py
) {
  if (!framebuffer || !framebuffer->pixels) {
    return;
  }
  const MapPanelTribeDot* dots = NULL;
  int count = 0;
  if (tech == 0) {
    dots = k_tribe_dots_100_tech0;
    count = 3;
  } else if (tech == 1) {
    dots = k_tribe_dots_100_tech1;
    count = 2;
  } else {
    return;
  }
  const uint8_t color = unit_chrome_names_color((int)t->nation_id);
  for (int i = 0; i < count; ++i) {
    fb_fill_rect(framebuffer, tile_px + dots[i].dx, tile_py + dots[i].dy, dots[i].w, 1, color);
  }
}

/* DS:0x5396 viewer: the fog nation, else the save's map-view nation, else
 * head.human_player (Complete Map hands out fog_nation -1). */
static int map_panel_view_nation(const ColonizeCol1Save* col1, int fog_nation) {
  int n = fog_nation;
  if ((n < 0 || n > 3) && col1) {
    n = (int)col1->head.curr_nation_map_view;
  }
  if ((n < 0 || n > 3) && col1) {
    n = (int)col1->head.human_player;
  }
  return (n < 0 || n > 3) ? 0 : n;
}

/* FUN_281f_0a1a (FUN_15b3_0198): WoI-aware Euro plural, @TRIBES plural for 4.. */
static const char* map_panel_plural_0a1a(const ColonizeCol1Save* col1, int nation) {
  return nation > 3 ? reports_tribe_display_name(nation - 4) : reports_nation_plural_woi(col1, nation);
}

static void map_panel_draw_tribe_chrome(
  const ColonizeCol1Save* col1,
  const ColonizeWorldMap* map,
  const ColonizeUnitPool* units,
  const ColonizeColonyPool* colonies,
  ColonizeFramebuffer8* framebuffer,
  int tribe_index,
  const ColonizeCol1Tribe* t,
  int fog_nation,
  int tile_px,
  int tile_py,
  const ColonizePalette* active_palette
) {
  if (!col1 || !framebuffer || !framebuffer->pixels) {
    return;
  }
  if (t->nation_id < 4 || t->nation_id >= 12) {
    return;
  }

  /*
   * DOS 112b:09a1 keys the alarm marks off DS:0x5396 (head.curr_nation_map_view)
   * — a real nation 0..3 at all times. "Complete Map" is a separate flag
   * (head.show_entire_map / DS:0x5382), not a −1 view nation, and the mission
   * cross below sits outside the DS:0x5396 branch entirely. The port's
   * game_fog_nation() hands out −1 for Complete Map, so keying the chrome off
   * it made village alarm bars and mission crosses vanish while the villages
   * still drew (smell_audit_2026-09-09 #100). Resolve the sentinel back to the
   * save's own map-view nation, then head.human_player (DS:0x5398).
   */
  const int mark_nation = map_panel_view_nation(col1, fog_nation);

  int x = tile_px + 6; /* local_4 = local_66 + 6 */

  int score = 0;
  const ColonizeWorld tw = world_make(
    (ColonizeUnitPool*)units, (ColonizeColonyPool*)colonies, (ColonizeWorldMap*)map,
    (ColonizeCol1Save*)col1, col1 != NULL, NULL, NULL
  );
  const int threat = ai_indian_village_threat_w(&tw, mark_nation, tribe_index, &score);
  if (threat >= 0) {
    uint8_t color;
    uint8_t surround;
    int n;
    if (threat == mark_nation) {
      static const uint8_t k_tier_color[4] = {0x0au, 0x0bu, 0x0eu, 0x0cu};
      color = k_tier_color[ai_indian_village_alarm_tier(col1, t, mark_nation)];
      surround = 0u;
      n = score;
    } else {
      /* Another European's mark: their nation shade, palette-adapted. */
      color = map_panel_alarm_shade(threat, active_palette, false);
      surround = color;
      n = 1;
    }
    /* DOS dims the last mark by 8 (the @COUNTRY table's own dark twin);
     * with the nation shades palette-adapted that pairing is the
     * bright/dark pair unit_chrome hands back, so pick it up front. */
    const uint8_t dim_color = (threat == mark_nation)
      ? (color >= 8u ? (uint8_t)(color - 8u) : color)
      : map_panel_alarm_shade(threat, active_palette, true);
    const int y = tile_py + 4; /* local_6 = local_64 + 4 */
    while (n >= 0) {
      /* Only the bar dims (local_a -= 8); the surround local_9 keeps its
       * colour, so another European's mark is a bright box with a dark bang. */
      if (n <= 2) {
        color = dim_color;
      }
      /* FUN_1b9e_000a solid-colour rect fill (now fb_fill_rect). */
      fb_fill_rect(framebuffer, x, y, 3, 7, surround);
      fb_fill_rect(framebuffer, x + 1, y + 1, 1, 5, color);
      fb_fill_rect(framebuffer, x + 1, y + 4, 1, 1, surround);
      x += 2;
      n -= 4;
    }
    x += 2;
  }

  if ((int)(int8_t)t->mission >= 0) {
    const int owner = (int)(t->mission & COL1_TRIBE_MISSION_NATION_MASK);
    if (owner >= 0 && owner < 4) {
      /* Jesuit = the bright nation shade, plain mission = its dark twin
       * (DOS's index-8). Palette-adapted: port_bugs.md #364. */
      const uint8_t color = map_panel_nation_shade(
        owner, active_palette, (t->mission & COL1_TRIBE_MISSION_JESUIT_BIT) == 0
      );
      fb_fill_rect(framebuffer, x, tile_py + 5, 5, 6, 0u);
      fb_fill_rect(framebuffer, x + 2, tile_py + 6, 1, 4, color);
      fb_fill_rect(framebuffer, x + 1, tile_py + 7, 3, 1, color);
    }
  }
}

/*
 * One village, DOS FUN_112b_0790 (281f_02b2) at a tile origin: the tech sprite centred,
 * the tribe tint dots (112b:0815), the capital starburst, then the alarm / mission chrome
 * (112b:09a1). The map and the sidebar village row (asm 49dd:1123-1146, scale 100) share it.
 */
static void map_panel_draw_village(
  const ColonizeCol1Save* col1,
  const ColonizeWorldMap* map,
  const ColonizeUnitPool* units,
  const ColonizeColonyPool* colonies,
  const ColonizeSpriteSheet* icons,
  ColonizeFramebuffer8* framebuffer,
  int tribe_index,
  const ColonizeCol1Tribe* t,
  int tech,
  int fog_nation,
  int tile_px,
  int tile_py,
  int tile_w,
  int tile_h,
  const ColonizePalette* active_palette
) {
  const int sprite = MAP_PANEL_TRIBE_ICON_BASE + tech;
  const ColonizeSprite* sp = &icons->sprites[sprite];
  const int px = tile_px + (tile_w - sp->width) / 2;
  const int py = tile_py + (tile_h - sp->height) / 2;
  ss_blit_sprite(icons, sprite, framebuffer, px, py);
  /* DOS 112b:0815: tribe tint dots over the shared low-tech sprites,
   * drawn before the capital starburst. */
  map_panel_draw_tribe_tint(framebuffer, t, tech, tile_px, tile_py);
  /* DOS FUN_112b_0790 (asm 112b:09a1): tribe state bit 0x04 (capital)
   * draws sprite 0x12 1-based = ICONS.SS #17 — the starburst — centred
   * over the village icon, before the alarm/mission chrome. */
  if (t->state.capital && 17 < icons->sprite_count) {
    const ColonizeSprite* cap = &icons->sprites[17];
    ss_blit_sprite(
      icons, 17, framebuffer,
      tile_px + (tile_w - cap->width) / 2,
      tile_py + (tile_h - cap->height) / 2
    );
  }
  map_panel_draw_tribe_chrome(
    col1, map, units, colonies, framebuffer, tribe_index, t, fog_nation, tile_px, tile_py,
    active_palette);
}

void map_panel_render_tribes_on_map_w(
  const ColonizeWorld* w,
  const ColonizeSpriteSheet* icons,
  ColonizeFramebuffer8* framebuffer,
  int view_x,
  int view_y,
  int view_cols,
  int view_rows,
  int tile_w,
  int tile_h,
  int origin_x,
  int origin_y,
  int fog_nation,
  const ColonizePalette* active_palette
) {
  const ColonizeCol1Save* col1 = w->col1;
  const ColonizeUnitPool* units = w->units;
  const ColonizeColonyPool* colonies = w->colonies;
  const ColonizeWorldMap* fog_map = w->map;

  if (!col1 || !col1->tribe || !framebuffer || !icons ||
      icons->sprite_count < MAP_PANEL_TRIBE_ICON_BASE + MAP_PANEL_TRIBE_ICON_COUNT) {
    return;
  }

  for (uint16_t i = 0; i < col1->head.tribe_count; ++i) {
    const ColonizeCol1Tribe* t = &col1->tribe[i];
    if (fog_map && !map_tile_seen_by(fog_map, (int)t->x, (int)t->y, fog_nation)) {
      continue;
    }
    const int sx = (int)t->x - view_x;
    const int sy = (int)t->y - view_y;
    if (sx < 0 || sy < 0 || sx >= view_cols || sy >= view_rows) {
      continue;
    }

    int tech = 0;
    if (t->nation_id >= 4 && t->nation_id < 12) {
      tech = (int)col1->indian[t->nation_id - 4].tech;
    }
    if (tech < 0) {
      tech = 0;
    }
    if (tech >= MAP_PANEL_TRIBE_ICON_COUNT) {
      tech = MAP_PANEL_TRIBE_ICON_COUNT - 1;
    }
    map_panel_draw_village(
      col1, fog_map, units, colonies, icons, framebuffer, (int)i, t, tech, fog_nation,
      origin_x + sx * tile_w, origin_y + sy * tile_h, tile_w, tile_h, active_palette
    );
  }
}

/*
 * "Plowed?" / "Road?" for the tile line: the live improve plane when the map
 * is bridged, otherwise the raw Col1 mask byte (bit 0x40 plow, 0x08 road).
 */
static bool map_panel_tile_flag(
  const ColonizeWorldMap* map,
  const ColonizeCol1Save* col1,
  int x,
  int y,
  bool (*map_fn)(const ColonizeWorldMap*, int, int),
  uint8_t mask_bit
) {
  if (map && map->improve) {
    return map_fn(map, x, y);
  }
  if (!col1 || !col1->map.mask || x < 0 || y < 0 || x >= (int)col1->map.width ||
      y >= (int)col1->map.height) {
    return false;
  }
  return (col1->map.mask[y * col1->map.width + x] & mask_bit) != 0;
}

static const char* map_panel_order_label(const ColonizeMsgCatalog* names, int orders_index) {
  const char* line = map_panel_section_line(names, "ORDERS", orders_index);
  static char buf[24];
  assets_msg_csv_field(line ? line : "", 0, buf, sizeof(buf));
  return buf;
}

/*
 * ---------------------------------------------------------------------------
 * Information sidebar body — DOS FUN_49dd_0424 (`Compose map unit/tile status
 * panel`), reached from the map through FUN_281f_055e.
 *
 * Fixed geometry taken from the DOS frame (all values are literals in the
 * function's prologue / row loops):
 *
 *   text column      x = 0xf2 (242)          [bp-0x6e]
 *   first text row   y = 0x33 (51)           [bp-0x72], just under the minimap
 *   line pitch       font height + 1         [bp-0x06]
 *   icon-row pitch   0x12 (18)               unit chrome rows
 *   text beside icon x = 242 + 0x12 = 260    [bp-0x86]
 *   stack cutoff     y >= 0xb8 (184)         draw the "more units" marker, stop
 *   End-of-Turn row  y = min(y, 0xc6 - font height)
 * ---------------------------------------------------------------------------
 */

/* Text column and the indented column beside a 16px unit-chrome icon. */
#define MAP_PANEL_TEXT_X (MAP_PANEL_X + MAP_PANEL_TEXT_MARGIN)
#define MAP_PANEL_ICON_INDENT 0x12
/* First sidebar text row (DOS-LITERAL 0x33), just below the minimap frame. */
#define MAP_PANEL_TEXT_TOP 0x33
/* One unit-chrome row. */
#define MAP_PANEL_ROW_H 0x12
/* Stop listing the tile stack once a row would start at/after this y.
 * DOS-LITERAL FUN_49dd_0424: the absolute 0xb8 (184), measured 16px up from the
 * 200px screen bottom. Port-only rebasing onto the live screen height so the
 * stack list grows with the window; == 0xb8 at h = 200. */
#define MAP_PANEL_STACK_Y_LIMIT (screen_geom_h() - 16)
/* "End of Turn" never sits lower than this minus one text line.
 * DOS-LITERAL FUN_49dd_0424: absolute 0xc6 (198) = 2px up from the 200px screen
 * bottom; port-only rebasing as above; == 0xc6 at h = 200. */
#define MAP_PANEL_EOT_Y_MAX (screen_geom_h() - 2)
/* Grey (partially loaded) commodity icons; colored set is CARGO_ICON_BASE. */
#define MAP_PANEL_CARGO_GREY_BASE 38
/* DOS: a hold shows the colored icon at 100, the grey one below that. */
#define MAP_PANEL_CARGO_FULL 100
/* @UNIT type indices the panel special-cases (DOS compares 0x3146 literally). */
#define MAP_PANEL_UNIT_PIONEERS 2
#define MAP_PANEL_UNIT_TREASURE 10
/* port_bugs.md #788: no MAP_PANEL_UNIT_WAGON — FUN_49dd_0424 has no type==0x0c arm;
 * the cargo strip is driven by the generic @UNIT cargo column (DS:0x5237). */


static int map_panel_draw_line(
  const ColonizeFont* font,
  ColonizeFramebuffer8* fb,
  int x,
  int* y,
  int line_h,
  int y_limit,
  const char* text,
  uint8_t color
) {
  if (!text || !text[0] || *y + line_h > y_limit) {
    return 0;
  }
  font_draw_text(font, fb, x, *y, text, color);
  *y += line_h;
  return 1;
}

/* NAMES.TXT @NATIONALITY for Europeans, @TRIBES short name for natives — the
 * DOS 16-entry pointer table at DS:0x97f0 the unit line indexes by nibble. */
static const char* map_panel_nationality(int nation_id) {
  if (nation_id >= 0 && nation_id < 4) {
    /* port_bugs.md: crown slot = the REF during the WoI, never the peer name;
     * the adjective is "Tory" ("Tory Cavalry"), not "Royal". */
    if (nation_id == unit_chrome_crown_nation()) {
      return reports_misc_display_word(70, "");
    }
    /* port_bugs.md #239: rebel side's units read @MISC row 69 during WoI. */
    if (nation_id == unit_chrome_rebel_nation()) {
      return reports_misc_display_word(69, "");
    }
    return reports_nation_adjective_display_name(nation_id);
  }
  return map_panel_tribe_short(nation_id);
}

/*
 * port_bugs.md #702: FUN_49dd_0424 prints the @UNIT name of the unit's live TYPE
 * byte (`0x5230 + type*0xe`, raw 78859-78861 / 79215-79219). DOS rewrites
 * that byte when a colonist is armed or mounted, so the sidebar says
 * "Dragoons", not the stored base row. The port keeps arming in separate
 * muskets/horses fields, and units_display_name is the accessor that folds
 * them back into the DOS display type.
 */
static const char* map_panel_unit_type_name(const ColonizeUnitPool* units, const ColonizeUnit* u) {
  const char* n = (units && u) ? units_display_name(units, u) : NULL;
  return (n && n[0]) ? n : "";
}

/* NAMES.TXT @CARGO name, for the Pioneers tool line (DS:0x97dc). */
static const char* map_panel_cargo_name(const ColonizeMsgCatalog* names, int cargo) {
  const char* line = map_panel_section_line(names, "CARGO", cargo);
  if (!line) {
    return "";
  }
  static char buf[32];
  assets_msg_csv_field(line, 0, buf, sizeof(buf));
  return buf;
}

/*
 * Type-specific detail line: DOS gives Pioneers their tool count (0x3159) and
 * a Treasure Train its gold (0x315b x 100) in the highlight ink, between the
 * profession and the orders.
 *
 * The two DOS sites inside FUN_49dd_0424 spell it differently, so `stack`
 * picks which one is wanted:
 *  - selected-unit block, raw 78897-78918: FUN_281f_011e "(" ... FUN_281f_0128
 *    ")" around the text, and no "Expert" word.
 *  - stack row, raw 79185-79196: no parentheses, and when the profession byte
 *    (+0x315b) is 0x14 (Hardy Pioneer) the LABELS @MISC row 4 word at
 *    DS:0x2dc2 ("Expert") is prepended (port_bugs.md #630).
 */
static bool map_panel_type_detail_mode(
  const ColonizeUnitPool* units,
  const ColonizeUnit* u,
  const ColonizeMsgCatalog* names,
  bool stack,
  char* out,
  size_t out_size
) {
  (void)units;
  /* DOS-LITERAL FUN_49dd_0424 raw 78896: the tools row is gated on the @UNIT
   * type byte (+0x3146 == 2) ALONE - a type-2 unit with 0 tools still prints
   * "0 Tools" (port_bugs.md #643). */
  if (u->type_index == MAP_PANEL_UNIT_PIONEERS) {
    if (stack) {
      const char* expert =
        (u->profession == UNITS_JOB_PIONEER) ? reports_misc_display_word(4, "") : "";
      if (!expert) {
        expert = "";
      }
      snprintf(
        out, out_size, "%s%s%d %s", expert, expert[0] ? " " : "", u->tools,
        map_panel_cargo_name(names, COLONIZE_CARGO_TOOLS)
      );
    } else {
      snprintf(out, out_size, "(%d %s)", u->tools, map_panel_cargo_name(names, COLONIZE_CARGO_TOOLS));
    }
    return true;
  }
  if (u->type_index == MAP_PANEL_UNIT_TREASURE) {
    /* The word is the LABELS @CTITLE row 1 the DOS slot DS:0x93a0 points at -
     * the same string the sidebar header gold line uses (raw 78727); catalog
     * miss = "" (port_bugs.md #642). */
    const char* gold = reports_ctitle_word(1);
    snprintf(
      out, out_size, stack ? "%s %d" : "(%s %d)", gold, units_treasure_value_gold(u)
    );
    return true;
  }
  return false;
}

bool map_panel_stack_detail_text(
  const ColonizeUnitPool* units,
  const ColonizeUnit* u,
  const ColonizeMsgCatalog* names,
  char* out,
  size_t out_size
) {
  if (!u || !out || out_size == 0) {
    return false;
  }
  out[0] = 0;
  return map_panel_type_detail_mode(units, u, names, true, out, out_size);
}

static bool map_panel_type_detail(
  const ColonizeUnitPool* units,
  const ColonizeUnit* u,
  const ColonizeMsgCatalog* names,
  char* out,
  size_t out_size
) {
  return map_panel_type_detail_mode(units, u, names, false, out, out_size);
}

/*
 * DOS FUN_1427_04d6 (the sidebar calls it with param_2 == 0 through
 * FUN_281f_07ea): the tile's unit chain is re-ordered before it is walked —
 * transports first, then Treasure (@UNIT 10), then by descending @UNIT "size"
 * class 6 → 1. Ranking a copied id list reproduces the same visible order
 * without touching the pool.
 */
static int map_panel_stack_rank(const ColonizeUnitPool* units, const ColonizeUnit* u) {
  const ColonizeUnitType* t = units ? units_type(units, u->type_index) : NULL;
  if (t && t->cargo > 0) {
    return 1000;
  }
  if (u->type_index == MAP_PANEL_UNIT_TREASURE) {
    return 500;
  }
  return t ? t->space : 0;
}

/*
 * Every unit the sidebar lists for a tile: the ones standing on it plus the
 * ones aboard a transport standing on it. COL1 keeps carried units in the same
 * per-tile chain, so FUN_281f_02ee / FUN_281f_02e4 walk straight through them
 * and each passenger gets its own row under its ship — which is how "units
 * loaded onto a ship" are shown. `units_is_on_map` deliberately excludes
 * passengers, so they have to be gathered through their carrier here.
 */
int map_panel_collect_stack(
  const ColonizeUnitPool* units, int x, int y, int* out_ids, int max
) {
  if (!units || !out_ids || max <= 0) {
    return 0;
  }
  int n = 0;
  for (int i = 0; i < units_slot_end(units) && n < max; ++i) {
    const ColonizeUnit* u = &units->units[i];
    if (!u->active || u->id < 0) {
      continue;
    }
    if (u->aboard_ship_id >= 0) {
      const ColonizeUnit* ship = units_get_const(units, u->aboard_ship_id);
      if (!ship || !units_is_on_map(ship) || ship->x != x || ship->y != y) {
        continue;
      }
    } else if (!units_is_on_map(u) || u->x != x || u->y != y) {
      continue;
    }
    out_ids[n++] = u->id;
  }

  /* Stable insertion sort, rank descending; within a rank the DOS tile-chain order that
   * FUN_1427_04d6 keeps and 02e4 walks (raw 7612-7677): newest arrival first
   * (tile_stack_order descending), lower slot first on a tie, as units_tile_head_id_at /
   * units_tile_chain_next_id order it (port_bugs.md #1771). */
  for (int i = 1; i < n; ++i) {
    const int id = out_ids[i];
    const ColonizeUnit* u = units_get_const(units, id);
    const int rank = u ? map_panel_stack_rank(units, u) : 0;
    const uint64_t order = u ? u->tile_stack_order : 0;
    int j = i - 1;
    while (j >= 0) {
      const ColonizeUnit* p = units_get_const(units, out_ids[j]);
      const int prank = p ? map_panel_stack_rank(units, p) : 0;
      if (prank > rank || (prank == rank && (p ? p->tile_stack_order : 0) >= order)) {
        break;
      }
      out_ids[j + 1] = out_ids[j];
      --j;
    }
    out_ids[j + 1] = id;
  }
  return n;
}

/* DS:0x84bc row = max(0, euro_price - 1) (port_bugs.md #797). */
static int map_panel_84bc_price(const ColonizeCol1Save* col1, int nation_id, int cargo) {
  if (!col1 || nation_id < 0 || nation_id >= (int)COLONIZE_COL1_NATION_COUNT || cargo < 0 ||
      cargo >= (int)COLONIZE_COL1_CARGO_TYPES) {
    return 0;
  }
  const int p = (int)col1->nation[nation_id].trade.euro_price[cargo] - 1;
  return p > 0 ? p : 0;
}

/*
 * DOS FUN_49dd_01aa raw 78508-78562: commodity holds only — passengers are
 * chain entries, not hold slots (FUN_15eb_2ff2 reads packed goods nibbles).
 * Key per hold = (DS:0x84bc price << 4) * amount (16-bit), Tools/Muskets 0,
 * Horses 1; FUN_291f_0ed0 (FUN_1cf8_000a) sorts ascending and the icons are
 * drawn left to right from index 0 (asm 49dd:0254-02ca), so the cheapest
 * stores lead (O9). A hold below 100 draws the grey icon.
 */
COLONIZE_INTERNAL int map_panel_ship_cargo_order(
  const ColonizeUnit* carrier, const ColonizeCol1Save* col1, int out_slot[COLONIZE_UNIT_CARGO_MAX]
) {
  uint16_t key[COLONIZE_UNIT_CARGO_MAX];
  int n = 0;
  for (int i = 0; i < COLONIZE_UNIT_CARGO_MAX; ++i) {
    const int amt = carrier->hold_goods_amount[i];
    const int gtype = carrier->hold_goods_type[i];
    if (amt <= 0 || amt >= 255 || gtype < 0 || gtype >= COLONIZE_CARGO_COUNT) {
      continue;
    }
    int w = map_panel_84bc_price(col1, carrier->nation_id, gtype) << 4;
    if (gtype == COLONIZE_CARGO_MUSKETS || gtype == COLONIZE_CARGO_TOOLS) {
      w = 0;
    }
    if (gtype == COLONIZE_CARGO_HORSES) {
      w = 1;
    }
    key[n] = (uint16_t)(w * amt);
    out_slot[n] = i;
    n++;
  }
  units_dos_sort_1cf8(key, out_slot, n);
  return n;
}

static int map_panel_draw_cargo_icons(
  const ColonizeUnit* carrier,
  const ColonizeCol1Save* col1,
  const ColonizeSpriteSheet* icons,
  ColonizeFramebuffer8* fb,
  int x,
  int y,
  int x_limit
) {
  if (!carrier || !icons) {
    return x;
  }
  int slot[COLONIZE_UNIT_CARGO_MAX];
  const int n = map_panel_ship_cargo_order(carrier, col1, slot);

  for (int i = 0; i < n; ++i) {
    const int amt = carrier->hold_goods_amount[slot[i]];
    const int gtype = carrier->hold_goods_type[slot[i]];
    const int sprite =
      (amt >= MAP_PANEL_CARGO_FULL ? MAP_PANEL_CARGO_ICON_BASE : MAP_PANEL_CARGO_GREY_BASE) + gtype;
    if (sprite < 0 || sprite >= icons->sprite_count) {
      continue;
    }
    const ColonizeSprite* sp = &icons->sprites[sprite];
    const int w = sp->width > 0 ? sp->width : 8;
    if (x + w > x_limit) {
      break;
    }
    ss_blit_sprite(icons, sprite, fb, x, y);
    x += w + 1;
  }
  return x;
}

/*
 * OpenCol-only "Buys:" / "Sells:" / "Skill:" rows under a native settlement
 * — what the settlement has told the player in trade / chief / teaching
 * dialogs (village_trade_intel.h). Each row is skipped until known. Trade
 * icons share one column so those two rows line up; skill always follows.
 */
#define MAP_PANEL_INTEL_ROW_H 13

static void map_panel_draw_village_trade_intel(
  const ColonizeFont* font,
  const ColonizeSpriteSheet* icons,
  ColonizeFramebuffer8* fb,
  int euro_nation,
  int village_x,
  int village_y,
  int x,
  int* io_y,
  int y_limit,
  int x_limit
) {
  int buys[VILLAGE_TRADE_INTEL_GOODS];
  int sells[VILLAGE_TRADE_INTEL_GOODS];
  int buys_n = 0;
  int sells_n = 0;
  int skill = -1;
  const bool has_trade = village_trade_intel_get(
    euro_nation, village_x, village_y, buys, &buys_n, sells, &sells_n
  );
  const bool has_skill = village_trade_intel_get_skill(
    euro_nation, village_x, village_y, &skill
  );
  if (!icons || !io_y || (!has_trade && !has_skill)) {
    return;
  }
  static const char* const k_labels[2] = {"Buys: ", "Sells: "};
  const int* const goods[2] = {buys, sells};
  const int counts[2] = {buys_n, sells_n};
  int icon_x = x;
  for (int r = 0; r < 2; ++r) {
    if (counts[r] > 0) {
      const int w = font ? font_text_width(font, k_labels[r]) : 24;
      if (x + w > icon_x) {
        icon_x = x + w;
      }
    }
  }
  for (int r = 0; r < 2; ++r) {
    if (counts[r] <= 0 || *io_y + MAP_PANEL_INTEL_ROW_H > y_limit) {
      continue;
    }
    font_draw_text(font, fb, x, *io_y + 2, k_labels[r], MAP_PANEL_COL_TEXT);
    int gx = icon_x;
    for (int i = 0; i < counts[r]; ++i) {
      const int sprite = MAP_PANEL_CARGO_ICON_BASE + goods[r][i];
      if (sprite < 0 || sprite >= icons->sprite_count) {
        continue;
      }
      const int w = icons->sprites[sprite].width > 0 ? icons->sprites[sprite].width : 8;
      if (gx + w > x_limit) {
        break;
      }
      ss_blit_sprite(icons, sprite, fb, gx, *io_y);
      gx += w + 1;
    }
    *io_y += MAP_PANEL_INTEL_ROW_H;
  }
  if (has_skill && *io_y + MAP_PANEL_INTEL_ROW_H <= y_limit) {
    char line[48];
    snprintf(line, sizeof(line), "Skill: %s", reports_job_short_name(skill));
    font_draw_text(font, fb, x, *io_y + 2, line, MAP_PANEL_COL_TEXT);
    *io_y += MAP_PANEL_INTEL_ROW_H;
  }
}

/*
 * DOS-LITERAL FUN_49dd_02d0 (raw 78567-78603, via 291f_0f82) with param_5 = 1: off the
 * FUN_281f_0302 inset, x = 236 + n ((char)(n - x) == 0x14) names the nation's port
 * [DS:0x838c + n*2], anything else [DS:0x2e32] "High Seas"; a Sea Lane tile (078c == 0x1a)
 * names the port too; else the colony on the tile, else "(" x ", " y ")" (011e 0182 01b4
 * 0182 0128). Never a terrain name (port_bugs.md #1770).
 */
static void map_panel_place_name(
  const ColonizeColonyPool* colonies,
  const ColonizeWorldMap* map,
  int x,
  int y,
  int nation,
  char* out,
  size_t out_size
) {
  if (map && !map_coords_inset(map, x, y)) {
    const bool home = nation >= 0 && (int8_t)(nation - x) == 0x14;
    snprintf(
      out, out_size, "%s", home ? reports_home_port_name(nation) : reports_misc_display_word(60, "")
    );
    return;
  }
  if (map && map_tile_is_high_seas(map, x, y)) {
    snprintf(out, out_size, "%s", reports_home_port_name(nation));
    return;
  }
  const ColonizeColony* c = colonies ? colonies_find_at_xy(colonies, x, y) : NULL;
  if (c) {
    snprintf(out, out_size, "%s", c->name);
    return;
  }
  snprintf(out, out_size, "(%d, %d)", x, y);
}

/*
 * Orders text. Selected-unit block (asm 49dd:097e-0a40, raw 78918-78938):
 * @ORDERS[o] + " " (0178), then for o == 3 the 02d0 destination, for o == 2 the route
 * number (+0x315b & 0xf, 0182) + 1, "(" destination ")". A tile-stack row (raw 79222-79245)
 * is the destination alone for o == 3 / 0xb / 0xc / 2, else @ORDERS[o], and o == 2 then
 * appends " (" number ")". (port_bugs.md #1770)
 */
static void map_panel_orders_text(
  const ColonizeUnitPool* units,
  const ColonizeUnit* u,
  const ColonizeColonyPool* colonies,
  const ColonizeWorldMap* map,
  const ColonizeMsgCatalog* names,
  bool stack_row,
  char* out,
  size_t out_size
) {
  (void)units;
  const int o = u->orders;
  const int route = (u->follow_unit_id & 0xf) + 1;
  char dest[64];
  map_panel_place_name(colonies, map, u->goto_x, u->goto_y, u->nation_id, dest, sizeof(dest));
  if (stack_row) {
    if (o == UNITS_ORDER_GOTO || o == UNITS_ORDER_AI_SAIL || o == UNITS_ORDER_AI_MOVE) {
      snprintf(out, out_size, "%s", dest);
    } else if (o == UNITS_ORDER_TRADE_ROUTE) {
      snprintf(out, out_size, "%s (%d)", dest, route);
    } else {
      snprintf(out, out_size, "%s", map_panel_order_label(names, o));
    }
    return;
  }
  const char* label = map_panel_order_label(names, o);
  if (o == UNITS_ORDER_GOTO) {
    snprintf(out, out_size, "%s %s", label, dest);
  } else if (o == UNITS_ORDER_TRADE_ROUTE) {
    snprintf(out, out_size, "%s %d(%s)", label, route, dest);
  } else {
    snprintf(out, out_size, "%s ", label);
  }
}

/*
 * port_bugs.md #1177b — FUN_49dd_0424's cheat / special-view lines.
 * `special` (asm 0x43712 / 0x4339a / 0x433a1: cmp [0x53a2],0 ; cmp [0x53a4],0)
 * is `show_entire_map != 0 || fixed_nation_map_view != 0` on the raw u16s, so
 * the 0xffff "none" of a normal game counts and only a fixed view of nation 0
 * skips it. B1 (tile-only block, raw 77501) appends " <layer3 & 0xf>" (FUN_137f_01ca,
 * the raw region id, 1 = open ocean, water included) to the Locat line with NO
 * cheat test; B2 (raw 77586, unit block) is the same suffix behind the cheat bit;
 * B3 (raw 77596) prefixes the Nationality/Type line, and B4 (raw 77950) each
 * stack row's orders line, with "<unit index> " when the cheat bit and
 * show_entire_map are both set.
 */
static bool map_panel_special_view(const ColonizeCol1Save* col1) {
  return col1 && (col1->head.show_entire_map != 0 || col1->head.fixed_nation_map_view != 0);
}

static bool map_panel_cheat_bit(const ColonizeCol1Save* col1) {
  return col1 && col1->head.game_options.cheats_enabled;
}

/* FUN_49dd_0424 raw 78786-78815 (#1468): the seen-land owner line reads the
 * layer3 owner nibble (FUN_281f_06dc, 0xf = -1): "<Tribe> Land" for 4..,
 * the country for 0..3 (FUN_281f_0a2e), "Wilderness" (LABELS.TXT @MISC 17)
 * only when unowned. */
COLONIZE_INTERNAL void map_panel_format_owner(
  char* out,
  size_t size,
  const ColonizeCol1Save* col1,
  const ColonizeWorldMap* map,
  int x,
  int y,
  const char* nation_name,
  int human_nation
) {
  const int owner = (int)((map_get_layer3(map, x, y) >> MAP_L3_OWNER_SHIFT) & MAP_L3_OWNER_MASK);
  if (owner == 0x0f) {
    snprintf(out, size, "%s", reports_misc_display_word(17, ""));
  } else if (owner > 3) {
    snprintf(out, size, "%s %s", map_panel_tribe_short(owner), reports_misc_display_word(18, ""));
  } else {
    snprintf(out, size, "%s", map_panel_euro_country(col1, nation_name, owner, human_nation));
  }
}

/* "<label> (x,y)" plus the B1/B2 region suffix: `need_cheat` false = B1 (the
 * tile-only block), true = B2 (the unit block). */
COLONIZE_INTERNAL void map_panel_format_locat(
  char* out,
  size_t size,
  const char* label,
  const ColonizeCol1Save* col1,
  const ColonizeWorldMap* map,
  int x,
  int y,
  bool need_cheat
) {
  const int n = snprintf(out, size, "%s (%d,%d)", label ? label : "", x, y);
  if (n > 0 && (size_t)n + 1 < size && map_panel_special_view(col1) &&
      (!need_cheat || map_panel_cheat_bit(col1))) {
    snprintf(
      out + n, size - (size_t)n, " %u", (unsigned)(map_get_layer3(map, x, y) & MAP_L3_CONTINENT_MASK)
    );
  }
}

/* B3 / B4: the unit's DOS record index when the cheat bit and show_entire_map
 * are both set, else -1 (no prefix). */
COLONIZE_INTERNAL int map_panel_cheat_index(
  const ColonizeCol1Save* col1, const ColonizeUnitPool* units, int unit_id
) {
  return map_panel_cheat_bit(col1) && col1->head.show_entire_map
           ? units_dos_index(units, unit_id)
           : -1;
}

/* One tile-stack row: chrome icon at the text column, then the row's text
 * (cargo icons instead, for a loaded transport). Advances *y by one row.
 * `cheat_index` >= 0 prefixes the orders line with "<index> " (B4). */
static void map_panel_draw_stack_row(
  const ColonizeUnitPool* units,
  const ColonizeUnit* u,
  const ColonizeColonyPool* colonies,
  const ColonizeWorldMap* map,
  const ColonizeCol1Save* col1,
  const ColonizeSpriteSheet* icons,
  const ColonizeFont* font,
  const ColonizeMsgCatalog* names,
  const ColonizeMsgCatalog* labels,
  const ColonizePalette* active_palette,
  ColonizeFramebuffer8* fb,
  int stack_n,
  int cheat_index,
  int* y
) {
  const int sprite = units_map_sprite(units, u->id);
  int x = MAP_PANEL_TEXT_X;
  if (icons && sprite >= 0) {
    unit_chrome_blit_unit_for_palette_fit(
      fb,
      font,
      icons,
      sprite,
      x,
      *y,
      units_display_type_index(units, u->id),
      u->nation_id,
      unit_chrome_unit_badge_index(u, u->orders),
      false, /* DOS passes 0 here: every unit in the stack gets its own row */
      /* DOS's 4th badge arm is Artillery + damaged (+0x3148 bit7), not
       * "aboard a ship" — unit_chrome_corner_for_type. */
      (u->col1_flags15 & 0x80u) != 0,
      active_palette,
      16
    );
  }
  (void)stack_n;
  x += MAP_PANEL_ICON_INDENT;

  const ColonizeUnitType* type = units_type(units, u->type_index);
  /*
   * DOS-LITERAL FUN_49dd_0424 raw 79184-79246: one 0x12-tall stack entry holds
   * TWO text rows at the post-icon column - the type detail at local_74 + 4
   * (LAB_49dd_1451) and, unconditionally, the orders string at
   * local_74 + 0x10 - <font height byte at DS:0x89e> (LAB_49dd_1572). The port
   * drew the orders only when no detail applied (port_bugs.md #623).
   */
  const int detail_y = *y + 4;
  const int orders_y = *y + 0x10 - (font ? (int)font->max_height : 6);
  const int right = MAP_PANEL_X + MAP_PANEL_W - 2;
  char line[72];

  /* DOS detail precedence: Pioneers' tools, then profession, then Treasure
   * gold, then a loaded transport's holds, else the @UNIT type name. */
  /* port_bugs.md #507: DOS FUN_49dd_0424 stack-list row passes param_3 = 0 (raw 79205). */
  const char* prof = units_profession_line(names, u->type_index, u->profession, false);
  int goods = 0;
  for (int g = 0; g < COLONIZE_UNIT_CARGO_MAX; ++g) {
    if (u->hold_goods_amount[g] > 0 && u->hold_goods_amount[g] < 255) {
      goods++;
    }
  }
  if (u->type_index == MAP_PANEL_UNIT_PIONEERS) { /* raw 78896: type-only, port_bugs.md #643 */
    map_panel_type_detail_mode(units, u, names, true, line, sizeof(line));
    font_draw_text(font, fb, x, detail_y, line, MAP_PANEL_COL_EMPHASIS);
  } else if (prof) {
    font_draw_text(font, fb, x, detail_y, prof, MAP_PANEL_COL_EMPHASIS);
  } else if (u->type_index == MAP_PANEL_UNIT_TREASURE) {
    map_panel_type_detail_mode(units, u, names, true, line, sizeof(line));
    font_draw_text(font, fb, x, detail_y, line, MAP_PANEL_COL_EMPHASIS);
  } else if (type && type->cargo > 0 && goods > 0) {
    /* Loaded transport: its holds are drawn inline, exactly as DOS does with
     * thunk_FUN_2a1f_028a on this row (raw 79220) - and that arm alone skips
     * the detail draw, never the orders row below. */
    map_panel_draw_cargo_icons(u, col1, icons, fb, x, *y, right);
  } else {
    /* raw 79215-79219: the plain arm draws the @UNIT name (0x5230 + type*0xe). */
    font_draw_text(
      font, fb, x, detail_y, map_panel_unit_type_name(units, u), MAP_PANEL_COL_EMPHASIS
    );
  }

  size_t pre = 0;
  if (cheat_index >= 0) {
    pre = (size_t)snprintf(line, sizeof(line), "%d ", cheat_index);
  }
  map_panel_orders_text(units, u, colonies, map, names, true, line + pre, sizeof(line) - pre);
  /* port_bugs.md #1845: stack-row orders line uses DS:0x836 too (asm 0x441c2). */
  font_draw_text(font, fb, x, orders_y, line, MAP_PANEL_COL_EMPHASIS);
  *y += MAP_PANEL_ROW_H;
}

/* Wood-tile panel fill (WOODTILE.SS), or a flat fill when it failed to load. */
COLONIZE_INTERNAL void map_panel_render_backdrop(MapPanelRenderCtx* c) {
  const MapPanel* panel = c->panel;
  ColonizeFramebuffer8* framebuffer = c->framebuffer;
  const int panel_y = c->panel_y;
  const int panel_h = framebuffer->height - panel_y;
  if (panel && panel->wood_ok) {
    /* port_bugs.md #1846: DOS tiles the sidebar wood from screen (0,0), like the menu bar. */
    map_menu_tile_rect_screen_phase(&panel->wood_tile, MAP_PANEL_X, panel_y, MAP_PANEL_W, panel_h, framebuffer);
  } else {
    fb_fill_rect(framebuffer, MAP_PANEL_X, panel_y, framebuffer->width - MAP_PANEL_X, panel_h, 4);
  }
}

/* DS:0x848[owner]: European shades palette-adapted like the map chrome (crown slot white),
 * tribes from @TRIBES; 12..15 keep the EXE's static image (7 11 9 10). */
static uint8_t map_panel_minimap_owner_color(int owner, const ColonizePalette* active_palette) {
  static const uint8_t k_848_hi[4] = {7, 11, 9, 10};
  if (owner < 4) {
    return map_panel_alarm_shade(owner, active_palette, false);
  }
  return owner < 12 ? unit_chrome_names_color(owner) : k_848_hi[owner - 12];
}

/* Minimap: border, fog-gated DOS tile colours, view rect,
 * then the section rule under it and the panel's left edge. */
COLONIZE_INTERNAL void map_panel_render_minimap(MapPanelRenderCtx* c) {
  const MapPanel* panel = c->panel;
  const ColonizeWorldMap* map = c->map;
  const ColonizeUnitPool* units = c->units;
  const ColonizeCol1Save* col1 = c->col1;
  const int view_x = c->view_x;
  const int view_y = c->view_y;
  const int view_cols = c->view_cols;
  const int view_rows = c->view_rows;
  const int fog_nation = c->fog_nation;
  ColonizeFramebuffer8* framebuffer = c->framebuffer;
  const int panel_y = c->panel_y;
  int mx, my, mw, mh, origin_x, origin_y;
  map_panel_minimap_rect(
    map, view_x, view_y, view_cols, view_rows, &mx, &my, &mw, &mh, &origin_x, &origin_y
  );

  fb_hline(framebuffer, my - 1, mx - 1, mx + mw, MAP_PANEL_COL_MINIMAP_BORDER);
  fb_hline(framebuffer, my + mh, mx - 1, mx + mw, MAP_PANEL_COL_MINIMAP_BORDER);
  fb_vline(framebuffer, mx - 1, my - 1, my + mh, MAP_PANEL_COL_MINIMAP_BORDER);
  fb_vline(framebuffer, mx + mw, my - 1, my + mh, MAP_PANEL_COL_MINIMAP_BORDER);

  if (map && map->terrain && map->width > 0 && map->height > 0) {
    /* DOS FUN_6a9f_0118 (OVL22 0x518), the per-tile minimap writer: unexplored = 0; a
     * settlement (layer2 0x02) or a shown unit (layer2 0x01, tile-chain head) takes
     * DS:0x848[layer3 owner nibble]; a lone foreign Privateer is grey 8; else the
     * terrain class colour (DS:0xa576). */
    const bool entire_map = col1 && col1->head.show_entire_map != 0;
    for (int ly = 0; ly < mh; ++ly) {
      for (int lx = 0; lx < mw; ++lx) {
        const int tx = origin_x + lx;
        const int ty = origin_y + ly;
        if (!map_tile_seen_by(map, tx, ty, fog_nation)) {
          fb_put(framebuffer, mx + lx, my + ly, 0);
          continue;
        }
        const size_t idx = (size_t)ty * map->width + (size_t)tx;
        const uint8_t l2 = map->layer2 ? map->layer2[idx] : 0;
        const int owner = (map_get_layer3(map, tx, ty) >> MAP_L3_OWNER_SHIFT) & MAP_L3_OWNER_MASK;
        uint8_t color = 0;
        if (l2 & MAP_OCCUPANCY_HAS_CITY) {
          color = map_panel_minimap_owner_color(owner, c->active_palette);
        } else if ((l2 & MAP_OCCUPANCY_HAS_UNIT) && units) {
          const int head = units_tile_head_id_at(units, tx, ty);
          const ColonizeUnit* u = head >= 0 ? units_get_const(units, head) : NULL;
          /* DOS tests the head's vis bit (0x10 << nation); the port's display sight is
           * units_shown_to (dos_bugs.md DB-65). */
          if (u && (units_shown_to(u, fog_nation) || entire_map)) {
            color = map_panel_minimap_owner_color(owner, c->active_palette);
            if (units_type_is_privateer(units_type(units, u->type_index)) &&
                u->nation_id != fog_nation &&
                !entire_map && units_tile_chain_next_id(units, head) < 0) {
              color = 8;
            }
          }
        }
        if (color == 0) {
          uint8_t t = map->terrain[idx];
          t = (t & 0x20) ? ((t & 0x80) ? 0x1b : 0x1c) : (t & 0x1f);
          color = (panel && t < 29) ? panel->minimap_color[t] : 0;
        }
        fb_put(framebuffer, mx + lx, my + ly, color);
      }
    }
    /* FUN_1984_010a: each blink tick redraws the map cursor's minimap tile (inset tiles only,
     * FUN_137f_000a) through FUN_6a9f_0360 with param_6 = DS:0x929c, i.e. white (0xf) on the
     * on-phase, its normal colour on the off-phase and while the blink is stopped. */
    const int clx = c->cursor_x - origin_x;
    const int cly = c->cursor_y - origin_y;
    if (panel && panel->minimap_cursor_white && map_coords_inset(map, c->cursor_x, c->cursor_y) && clx >= 0 &&
        cly >= 0 && clx < mw && cly < mh) {
      fb_put(framebuffer, mx + clx, my + cly, 15);
    }
    if (view_cols > 0 && view_rows > 0) {
      const int lx0 = view_x - origin_x;
      const int ly0 = view_y - origin_y;
      const int lx1 = lx0 + view_cols - 1;
      const int ly1 = ly0 + view_rows - 1;
      for (int lx = lx0; lx <= lx1; ++lx) {
        if (lx >= 0 && lx < mw) {
          if (ly0 >= 0 && ly0 < mh) {
            fb_put(framebuffer, mx + lx, my + ly0, MAP_PANEL_COL_VIEW_RECT);
          }
          if (ly1 >= 0 && ly1 < mh) {
            fb_put(framebuffer, mx + lx, my + ly1, MAP_PANEL_COL_VIEW_RECT);
          }
        }
      }
      for (int ly = ly0; ly <= ly1; ++ly) {
        if (ly >= 0 && ly < mh) {
          if (lx0 >= 0 && lx0 < mw) {
            fb_put(framebuffer, mx + lx0, my + ly, MAP_PANEL_COL_VIEW_RECT);
          }
          if (lx1 >= 0 && lx1 < mw) {
            fb_put(framebuffer, mx + lx1, my + ly, MAP_PANEL_COL_VIEW_RECT);
          }
        }
      }
    }
  }

  const int section_bottom = my + mh + 1;
  c->section_bottom = section_bottom;
  fb_hline(
    framebuffer, section_bottom, MAP_PANEL_X, framebuffer->width - 1, MAP_PANEL_COL_LINE
  );
  fb_vline(
    framebuffer, MAP_PANEL_X, panel_y, framebuffer->height - 1, MAP_PANEL_COL_LINE
  );
}

/* Text cursor start below the minimap, then the date / gold / tax header. */
COLONIZE_INTERNAL void map_panel_render_header(MapPanelRenderCtx* c) {
  const ColonizeFont* font = c->font;
  const ColonizeMsgCatalog* labels = c->labels;
  const uint16_t game_year = c->game_year;
  const uint16_t game_autumn = c->game_autumn;
  const int gold = c->gold;
  const int tax_percent = c->tax_percent;
  ColonizeFramebuffer8* framebuffer = c->framebuffer;
  const int section_bottom = c->section_bottom;
  const int text_x = c->text_x;
  const int line_h = c->line_h;
  const int y_limit = c->y_limit;
  c->text_y = MAP_PANEL_TEXT_TOP;
  if (c->text_y < section_bottom + 2) {
    c->text_y = section_bottom + 2;
  }

  /*
   * Header, drawn in every mode (DOS keeps composing these two rows even
   * while an AI nation is moving):
   *   "<Season> <Year>"
   *   "Gold:<n>$  Tax: <n>%"   — note the DOS spacing: the gold amount butts
   *   straight against its label (FUN_281f_016e then FUN_281f_00d8, no
   *   separator), two spaces before "Tax:", one after it.
   */
  {
    char date[48];
    turn_format_date(game_year, game_autumn, date, sizeof(date));
    map_panel_draw_line(font, framebuffer, text_x, &c->text_y, line_h, y_limit, date, MAP_PANEL_COL_TEXT);

    /* @CTITLE row 1 = DS:0x93a0 ("Gold:", shared with the Treasure detail
     * row), row 9 = "Tax:". Read through the one accessor so both sites use
     * the same catalog row (port_bugs.md #642). */
    const char* gold_label = "";
    const char* tax_label = "";
    if (labels) {
      const ColonizeMsgSection* ct = assets_msg_find(labels, "CTITLE");
      if (ct && ct->line_count > 9) {
        gold_label = ct->lines[1];
        tax_label = ct->lines[9];
      }
    } else {
      gold_label = reports_ctitle_word(1);
      tax_label = reports_ctitle_word(9);
    }
    char gold_line[64];
    snprintf(gold_line, sizeof(gold_line), "%s%d$  %s %d%%", gold_label, gold, tax_label, tax_percent);
    map_panel_draw_line(font, framebuffer, text_x, &c->text_y, line_h, y_limit, gold_line, MAP_PANEL_COL_TEXT);
  }

  /* Half-line gap between the header and the unit/tile body. */
  c->text_y += line_h / 2;
}

/* Move Pieces: the selected unit's own block. */
COLONIZE_INTERNAL void map_panel_render_selected_block(MapPanelRenderCtx* c) {
  const ColonizeWorldMap* map = c->map;
  const ColonizeUnitPool* units = c->units;
  const ColonizeColonyPool* colonies = c->colonies;
  const MapPanel* panel = c->panel;
  const ColonizeSpriteSheet* icons = c->icons;
  const ColonizeFont* font = c->font;
  const ColonizeMsgCatalog* names = c->names;
  const ColonizePalette* active_palette = c->active_palette;
  ColonizeFramebuffer8* framebuffer = c->framebuffer;
  const int text_x = c->text_x;
  const int indent_x = c->indent_x;
  const int line_h = c->line_h;
  const int y_limit = c->y_limit;
  const ColonizeUnit* selected = c->selected;
  /*
   * Selected-unit block. DOS lays it out as one 18px icon row whose right
   * column carries Moves/Locat, then full-width lines underneath:
   *   [chrome]  Moves: n
   *             Locat: (x, y)
   *   <Nationality> <Type>
   *   <Profession>                (highlight ink, expert skills only)
   *   <Orders>
   */
  const int icon_y = c->text_y;
  const int sel_sprite = units_map_sprite(units, selected->id);
  if (icons && sel_sprite >= 0) {
    unit_chrome_blit_unit_for_palette_fit(
      framebuffer,
      font,
      icons,
      sel_sprite,
      text_x,
      icon_y,
      units_display_type_index(units, selected->id),
      selected->nation_id,
      unit_chrome_unit_badge_index(selected, selected->orders),
      false,
      (selected->col1_flags15 & 0x80u) != 0,
      active_palette,
      16
    );
  }

  int side_y = icon_y + 2;
  char line[72];
  char mp_text[16];
  /* port_bugs.md #703: raw 78817-78824 prints FUN_281f_090c(unit) (the @UNIT
   * moves allotment in thirds) minus the unit's spent byte +0x3149,
   * clamped at 0 — not the raw field. `->moves` holds REMAINING for Euros
   * but SPENT for natives in this port, so the raw read was inverted for
   * every Brave. units_remaining_mp is that DOS subtraction. */
  units_format_mp(units_remaining_mp(units, selected->id), mp_text, sizeof(mp_text));
  snprintf(line, sizeof(line), "%s %s", panel ? panel->label_moves : "", mp_text);
  map_panel_draw_line(font, framebuffer, indent_x, &side_y, line_h, y_limit, line, MAP_PANEL_COL_TEXT);
  /* B2: the region id on the Locat line, behind the cheat bit. */
  map_panel_format_locat(
    line, sizeof(line), panel ? panel->label_locat : "", c->col1, map, selected->x, selected->y, true
  );
  map_panel_draw_line(font, framebuffer, indent_x, &side_y, line_h, y_limit, line, MAP_PANEL_COL_TEXT);

  c->text_y = icon_y + MAP_PANEL_ROW_H;

  /* B3: "<unit index> " ahead of the Nationality / Type line (cheat + Complete Map). */
  size_t idx_len = 0;
  const int sel_index = map_panel_cheat_index(c->col1, units, selected->id);
  if (sel_index >= 0) {
    idx_len = (size_t)snprintf(line, sizeof(line), "%d ", sel_index);
  }
  snprintf(
    line + idx_len,
    sizeof(line) - idx_len,
    "%s %s",
    map_panel_nationality(selected->nation_id),
    map_panel_unit_type_name(units, selected)
  );
  map_panel_draw_line(font, framebuffer, text_x, &c->text_y, line_h, y_limit, line, MAP_PANEL_COL_TEXT);

  /* port_bugs.md #507: DOS selected-unit block passes param_3 = 1 (raw 78892). */
  const char* prof =
    units_profession_line(names, selected->type_index, selected->profession, true);
  if (prof) {
    map_panel_draw_line(
      font, framebuffer, text_x, &c->text_y, line_h, y_limit, prof, MAP_PANEL_COL_EMPHASIS
    );
  }
  if (map_panel_type_detail(units, selected, names, line, sizeof(line))) {
    map_panel_draw_line(
      font, framebuffer, text_x, &c->text_y, line_h, y_limit, line, MAP_PANEL_COL_EMPHASIS
    );
  }

  map_panel_orders_text(units, selected, colonies, map, names, false, line, sizeof(line));
  /* port_bugs.md #1845: FUN_49dd_0424 draws the orders line with DS:0x836 (asm 0x43690). */
  map_panel_draw_line(font, framebuffer, text_x, &c->text_y, line_h, y_limit, line, MAP_PANEL_COL_EMPHASIS);
}

/* View Pieces / no selection: cursor position and tile owner. */
COLONIZE_INTERNAL void map_panel_render_cursor_block(MapPanelRenderCtx* c) {
  const ColonizeWorldMap* map = c->map;
  const ColonizeCol1Save* col1 = c->col1;
  const MapPanel* panel = c->panel;
  const ColonizeFont* font = c->font;
  const int cursor_x = c->cursor_x;
  const int cursor_y = c->cursor_y;
  const char* nation_name = c->nation_name;
  ColonizeFramebuffer8* framebuffer = c->framebuffer;
  const int resolved_human = c->resolved_human;
  const int text_x = c->text_x;
  const int line_h = c->line_h;
  const int y_limit = c->y_limit;
  const int info_x = c->info_x;
  const int info_y = c->info_y;
  const bool tile_seen = c->tile_seen;
  /*
   * View-Pieces / no selection: cursor position, then the tile's owner
   * (only on explored land — DOS skips the line over water and fog).
   */
  char line[72];
  /* B1: the raw layer3 region id follows the position, no cheat test (the user
   * saw "1" at sea in View mode on real DOS). */
  map_panel_format_locat(
    line, sizeof(line), panel ? panel->label_locat : "", col1, map, cursor_x, cursor_y, false
  );
  map_panel_draw_line(font, framebuffer, text_x, &c->text_y, line_h, y_limit, line, MAP_PANEL_COL_TEXT);

  if (tile_seen && map && map_tile_is_land(map, info_x, info_y)) {
    map_panel_format_owner(line, sizeof(line), col1, map, info_x, info_y, nation_name, resolved_human);
    map_panel_draw_line(font, framebuffer, text_x, &c->text_y, line_h, y_limit, line, MAP_PANEL_COL_TEXT);
  }
}

/* Terrain name and feature lines (or "(Unexplored)"). */
COLONIZE_INTERNAL void map_panel_render_tile_details(MapPanelRenderCtx* c) {
  const ColonizeWorldMap* map = c->map;
  const ColonizeCol1Save* col1 = c->col1;
  const ColonizeFont* font = c->font;
  const ColonizeMsgCatalog* names = c->names;
  const ColonizeMsgCatalog* labels = c->labels;
  ColonizeFramebuffer8* framebuffer = c->framebuffer;
  const int text_x = c->text_x;
  const int line_h = c->line_h;
  const int y_limit = c->y_limit;
  const int info_x = c->info_x;
  const int info_y = c->info_y;
  const bool tile_seen = c->tile_seen;
  /* Tile details. DOS draws a single "(Unexplored)" line for fogged tiles and
   * the terrain/feature stack for explored ones. */
  if (map && map->terrain && info_x >= 0 && info_y >= 0 && info_x < map->width &&
      info_y < map->height) {
    char line[72];
    if (!tile_seen) {
      map_panel_parenthesized(
        line, sizeof(line), map_panel_section_line(names, "OTHER_NAMES", 4)
      );
      map_panel_draw_line(font, framebuffer, text_x, &c->text_y, line_h, y_limit, line, MAP_PANEL_COL_TEXT);
    } else {
      {
        char tname[40];
        map_panel_terrain_name_at(
          names, labels, map, info_x, info_y,
          map_pedia_terrain_index_at(map, info_x, info_y), tname, sizeof(tname)
        );
        map_panel_parenthesized(line, sizeof(line), tname);
        map_panel_draw_line(font, framebuffer, text_x, &c->text_y, line_h, y_limit, line, MAP_PANEL_COL_TEXT);
      }

      /* O3: FUN_49dd_0424 raw 78943-79017 order is terrain, river, road,
       * plowed. River = FUN_49dd_00f6 on DS:0x2db0 @OTHER_NAMES row 2 (bit 0x80
       * set) or row 3 "Minor" (clear); road = FUN_281f_0754 & 0x0a (road OR
       * settlement); plowed = 0754 & 0x40. */
      if (map_tile_has_river(map, info_x, info_y)) {
        map_panel_parenthesized(
          line, sizeof(line),
          map_panel_section_line(names, "OTHER_NAMES",
                                 map_tile_has_major_river(map, info_x, info_y) ? 2 : 3)
        );
        map_panel_draw_line(font, framebuffer, text_x, &c->text_y, line_h, y_limit, line, MAP_PANEL_COL_TEXT);
      }
      if ((map && map->improve) ? (map_tile_has_road(map, info_x, info_y) ||
                                   map_tile_has_city(map, info_x, info_y))
                                : map_panel_tile_flag(NULL, col1, info_x, info_y, NULL, 0x0au)) {
        map_panel_parenthesized(
          line, sizeof(line), map_panel_section_line(labels, "MISC", 31)
        );
        map_panel_draw_line(font, framebuffer, text_x, &c->text_y, line_h, y_limit, line, MAP_PANEL_COL_TEXT);
      }
      if (map_panel_tile_flag(map, col1, info_x, info_y, map_tile_is_plowed, 0x40u)) {
        map_panel_parenthesized(
          line, sizeof(line), map_panel_section_line(labels, "MISC", 83)
        );
        map_panel_draw_line(font, framebuffer, text_x, &c->text_y, line_h, y_limit, line, MAP_PANEL_COL_TEXT);
      }
      {
        const int rtype = map_resource_type_at(map, info_x, info_y);
        if (rtype >= 0) {
          char rname[40];
          map_panel_resource_name(names, rtype, rname, sizeof(rname));
          map_panel_parenthesized(line, sizeof(line), rname);
          map_panel_draw_line(font, framebuffer, text_x, &c->text_y, line_h, y_limit, line, MAP_PANEL_COL_TEXT);
        }
      }
      if (map_tile_rumour_drawn(map, info_x, info_y)) {
        map_panel_parenthesized(
          line, sizeof(line), map_panel_section_line(labels, "MISC", 15)
        );
        map_panel_draw_line(font, framebuffer, text_x, &c->text_y, line_h, y_limit, line, MAP_PANEL_COL_TEXT);
      }
    }
  }
}

/* Selected transport's "With:" hold icons. */
COLONIZE_INTERNAL void map_panel_render_holds(MapPanelRenderCtx* c) {
  const ColonizeUnitPool* units = c->units;
  const ColonizeCol1Save* col1 = c->col1;
  const MapPanel* panel = c->panel;
  const ColonizeSpriteSheet* icons = c->icons;
  const ColonizeFont* font = c->font;
  ColonizeFramebuffer8* framebuffer = c->framebuffer;
  const int text_x = c->text_x;
  const int panel_right = c->panel_right;
  const int line_h = c->line_h;
  const int y_limit = c->y_limit;
  const ColonizeUnit* selected = c->selected;
  /* Half-line gap, then the selected transport's holds: "With:" and the
   * commodity icons on the SAME row, starting one pixel past the label
   * (FUN_49dd_0424 takes the drawn label's width back from FUN_281f_0132).
   * Passengers are not icons here — they are rows in the stack list below. */
  c->text_y += line_h / 2;
  if (selected && icons) {
    const ColonizeUnitType* stype = units_type(units, selected->type_index);
    int goods = 0;
    for (int g = 0; g < COLONIZE_UNIT_CARGO_MAX; ++g) {
      if (selected->hold_goods_amount[g] > 0 && selected->hold_goods_amount[g] < 255) {
        goods++;
      }
    }
    if (stype && stype->cargo > 0 && goods > 0 && c->text_y + MAP_PANEL_ROW_H <= y_limit) {
      const char* with = panel ? panel->label_with : "";
      font_draw_text(font, framebuffer, text_x, c->text_y + 2, with, MAP_PANEL_COL_TEXT);
      const int label_w = font ? font_text_width(font, with) : 24;
      map_panel_draw_cargo_icons(
        selected, col1, icons, framebuffer, text_x + label_w + 1, c->text_y, panel_right
      );
      /* FUN_49dd_0424 raw 79031: advance by the ICONS 0x17 sprite height (DS:0x83e
       * +0x154) + 1, the same pitch as the colony goods row (#1775). */
      c->text_y += icons->sprite_count > MAP_PANEL_CARGO_ICON_BASE
                     ? icons->sprites[MAP_PANEL_CARGO_ICON_BASE].height + 1
                     : MAP_PANEL_ROW_H;
    }
  }
}

/*
 * FUN_49dd_0424 raw 79035-79069 (asm 49dd:0f08-0fe6, #1467): the "With:" goods
 * strip of a colony. Key per cargo = min(stock,100) * (DS:0x84bc price << 4),
 * Tools/Muskets weight 1, Horses 0 below 150 (colony+0xaa); FUN_291f_0ed0
 * ascending sort over all 16, then walked from the top: up to 5 cargos with
 * stock > 0. Returns the count written to out_cargo.
 */
COLONIZE_INTERNAL int map_panel_colony_goods_strip(
  const ColonizeColony* col, const ColonizeCol1Save* col1, int out_cargo[5]
) {
  uint16_t key[COLONIZE_CARGO_COUNT];
  int order[COLONIZE_CARGO_COUNT];
  for (int g = 0; g < COLONIZE_CARGO_COUNT; ++g) {
    order[g] = g;
    int weight = 0;
    if (col1 && col->nation_id >= 0 && col->nation_id < (int)COLONIZE_COL1_NATION_COUNT) {
      weight = map_panel_84bc_price(col1, col->nation_id, g) << 4;
    }
    if (g == COLONIZE_CARGO_MUSKETS || g == COLONIZE_CARGO_TOOLS) {
      weight = 1;
    }
    if (g == COLONIZE_CARGO_HORSES && col->stock[COLONIZE_CARGO_HORSES] < 0x96) {
      weight = 0;
    }
    const int amt = col->stock[g] > 100 ? 100 : col->stock[g];
    key[g] = (uint16_t)(amt * weight); /* 16-bit IMUL */
  }
  units_dos_sort_1cf8(key, order, COLONIZE_CARGO_COUNT);
  int n = 0;
  for (int i = COLONIZE_CARGO_COUNT - 1; i >= 0 && n < 5; --i) {
    if (col->stock[order[i]] > 0) {
      out_cargo[n++] = order[i];
    }
  }
  return n;
}

/* Colony under the cursor (only on a seen tile). */
COLONIZE_INTERNAL void map_panel_render_colony_row(MapPanelRenderCtx* c) {
  const ColonizeColonyPool* colonies = c->colonies;
  const ColonizeSpriteSheet* icons = c->icons;
  const ColonizeFont* font = c->font;
  const ColonizePalette* active_palette = c->active_palette;
  ColonizeFramebuffer8* framebuffer = c->framebuffer;
  const int text_x = c->text_x;
  const int y_limit = c->y_limit;
  const int info_x = c->info_x;
  const int info_y = c->info_y;
  /* Colony under the cursor. */
  if (colonies) {
    const int cid = colonies_id_at(colonies, info_x, info_y);
    const ColonizeColony* col = colonies_get(colonies, cid);
    /* FUN_49dd_0424 raw 79021-79025: the row needs FUN_291f_0996(colony, DS:0x5396) =
     * FUN_364b_1b76 too: own colony, Complete Map, or colony[+0xba + viewer] != 0
     * (port_bugs.md #1772). */
    const bool known =
      col && colonies_known_to(
               col, map_panel_view_nation(c->col1, c->fog_nation),
               c->col1 && c->col1->head.show_entire_map
             );
    if (col && col->active && known && c->text_y + MAP_PANEL_ROW_H <= y_limit) {
      int colony_icon = MAP_PANEL_COLONY_ICON_NONE;
      const int fortress = colonies_building_row(colonies, COLONY_BUILDING_FORTRESS);
      const int fort = colonies_building_row(colonies, COLONY_BUILDING_FORT);
      const int stockade = colonies_building_row(colonies, COLONY_BUILDING_STOCKADE);
      if (fortress >= 0 && col->has_building[fortress]) {
        colony_icon = 2;
      } else if (fort >= 0 && col->has_building[fort]) {
        colony_icon = 1;
      } else if (stockade >= 0 && col->has_building[stockade]) {
        colony_icon = 0;
      }
      /* asm 49dd:0e82-0efa: FUN_281f_02a8 icon at (x+2, y), FUN_281f_0132 name at
       * (x+0x14, y+10), then y += font height + 0x11 (= line_h + 0x10). */
      if (icons && icons->sprite_count > MAP_PANEL_COLONY_ICON_NONE) {
        colonies_blit_settlement_icon(
          icons, colony_icon, framebuffer, text_x + 2, c->text_y, col->nation_id, active_palette
        );
      }
      font_draw_text(
        font,
        framebuffer,
        text_x + 0x14,
        c->text_y + 10,
        col->name[0] ? col->name : "",
        MAP_PANEL_COL_TEXT
      );
      c->text_y += c->line_h + 0x10;

      /* #1467 raw 79035-79098: the viewer's own colony (or Complete Map) gets
       * @INFO[3] at (x, y+2) and the goods icons from its end + 1 (0x17+g at
       * >= 100, grey 0x27+g below); the row then advances icon 0x17 height + 1. */
      int cargo[5];
      const bool own_view = c->fog_nation < 0 || col->nation_id == c->fog_nation;
      const int n = own_view ? map_panel_colony_goods_strip(col, c->col1, cargo) : 0;
      if (n > 0 && icons && icons->sprite_count > MAP_PANEL_CARGO_GREY_BASE + COLONIZE_CARGO_COUNT - 1) {
        const char* with = map_panel_section_line(c->labels, "INFO", 3);
        with = with ? with : "";
        font_draw_text(font, framebuffer, text_x, c->text_y + 2, with, MAP_PANEL_COL_TEXT);
        int x = text_x + (font ? font_text_width(font, with) : 0) + 1;
        for (int i = 0; i < n; ++i) {
          const int sprite =
            (col->stock[cargo[i]] >= 100 ? MAP_PANEL_CARGO_ICON_BASE : MAP_PANEL_CARGO_GREY_BASE) + cargo[i];
          ss_blit_sprite(icons, sprite, framebuffer, x, c->text_y);
          x += icons->sprites[sprite].width + 1;
        }
        c->text_y += icons->sprites[MAP_PANEL_CARGO_ICON_BASE].height + 1;
      }
      /* O10 raw 79104-79117 (asm 49dd:1072-1109): Complete Map or a fixed
       * nation view (DS:0x53a4 >= 0) and a specialty cargo (+0x8d >= 0) add
       * "Ask:" (LABELS @MISC 68) at (x, y+2) and that cargo's 0x17 icon from
       * its end + 1; the row then advances icon 0x17 height + 1. */
      const ColonizeCol1Save* col1 = c->col1;
      if (own_view && col1 &&
          (col1->head.show_entire_map != 0 || (int16_t)col1->head.fixed_nation_map_view >= 0) &&
          (int8_t)col->specialty_cargo >= 0 && col->specialty_cargo < COLONIZE_CARGO_COUNT &&
          icons && icons->sprite_count > MAP_PANEL_CARGO_ICON_BASE + COLONIZE_CARGO_COUNT - 1) {
        const char* ask = map_panel_section_line(c->labels, "MISC", 68);
        ask = ask ? ask : "";
        font_draw_text(font, framebuffer, text_x, c->text_y + 2, ask, MAP_PANEL_COL_TEXT);
        const int x = text_x + (font ? font_text_width(font, ask) : 0) + 1;
        ss_blit_sprite(icons, MAP_PANEL_CARGO_ICON_BASE + col->specialty_cargo, framebuffer, x,
                       c->text_y);
        c->text_y += icons->sprites[MAP_PANEL_CARGO_ICON_BASE].height + 1;
      }
    }
  }
}

/* Native settlement under the cursor, then its trade intel (seen tile). */
COLONIZE_INTERNAL void map_panel_render_village_row(MapPanelRenderCtx* c) {
  const ColonizeCol1Save* col1 = c->col1;
  const ColonizeSpriteSheet* icons = c->icons;
  const ColonizeFont* font = c->font;
  const ColonizeMsgCatalog* names = c->names;
  ColonizeFramebuffer8* framebuffer = c->framebuffer;
  const int resolved_human = c->resolved_human;
  const int text_x = c->text_x;
  const int panel_right = c->panel_right;
  const int y_limit = c->y_limit;
  const int info_x = c->info_x;
  const int info_y = c->info_y;
  /* Native settlement under the cursor. */
  {
    const ColonizeCol1Tribe* tribe = col1_save_tribe_at(col1, info_x, info_y);
    if (tribe && c->text_y + MAP_PANEL_ROW_H <= y_limit) {
      const char* tshort = map_panel_tribe_short(tribe->nation_id);
      const char* settlement = "";
      /* `col1 && col1->indian[..].tech` was a logical AND — every tribe with
       * a tech above 0 collapsed to 1, so Aztec (2) and Inca (3) drew the
       * Village icon and read the Village @LEVELS row. port_bugs.md. */
      int tech = (col1 && tribe->nation_id >= 4 && tribe->nation_id < 12)
                   ? (int)col1->indian[tribe->nation_id - 4].tech
                   : 0;
      if (names) {
        const ColonizeMsgSection* levels = assets_msg_find(names, "LEVELS");
        /* DOS 49dd:115b: a capital forces the @LEVELS row to 4 ("Capital"),
         * whatever the tribe's tech level is. */
        const int level_row = tribe->state.capital ? 4 : tech;
        if (levels && level_row >= 0 && level_row < levels->line_count) {
          const char* lp = strchr(levels->lines[level_row], ',');
          if (lp) {
            ++lp;
            while (*lp == ' ') {
              ++lp;
            }
            static char settle[24];
            size_t n = 0;
            while (*lp && *lp != ',' && n + 1 < sizeof(settle)) {
              settle[n++] = *lp++;
            }
            while (n > 0 && settle[n - 1] == ' ') {
              --n;
            }
            settle[n] = '\0';
            if (settle[0]) {
              settlement = settle;
            }
          }
        }
      }
      if (tech < 0) {
        tech = 0;
      }
      if (tech >= MAP_PANEL_TRIBE_ICON_COUNT) {
        tech = MAP_PANEL_TRIBE_ICON_COUNT - 1;
      }
      /* asm 49dd:1123-1146: FUN_281f_02b2 = FUN_112b_0790 at scale 100, the full map
       * chrome — tint dots, starburst, alarm marks, mission cross (port_bugs.md #1773). */
      if (icons && icons->sprite_count >= MAP_PANEL_TRIBE_ICON_BASE + MAP_PANEL_TRIBE_ICON_COUNT) {
        map_panel_draw_village(
          col1, c->map, c->units, c->colonies, icons, framebuffer, (int)(tribe - col1->tribe),
          tribe, tech, c->fog_nation, text_x, c->text_y, 16, 16, c->active_palette
        );
      }
      /* O4 FUN_49dd_0424 raw 79121-79162 (asm 49dd:1123-12b7): @TRIBES col 1
       * (DS:0x8d14) at (x+0x14, y+4), the @LEVELS col 1 row (DS:0x9634) at
       * (x+0x14, y+10), y += font height + 0x11. Then, at x: a mission
       * (+0x54f1 >= 0) reads "<0a1a(nation)> Mission" (LABELS @MISC 27), or
       * "Expert Mission" (@MISC 4) for the viewer's Jesuit one; a threat
       * (FUN_281f_0316) reads "Alarmed by <0a1a(nation)>" (@MISC 39). */
      font_draw_text(font, framebuffer, text_x + 0x14, c->text_y + 4, tshort, MAP_PANEL_COL_TEXT);
      font_draw_text(font, framebuffer, text_x + 0x14, c->text_y + 10, settlement,
                     MAP_PANEL_COL_TEXT);
      c->text_y += c->line_h + 0x10;
      char line[72];
      const char* misc_mission = map_panel_section_line(c->labels, "MISC", 27);
      const int viewer = map_panel_view_nation(col1, c->fog_nation);
      if ((int8_t)tribe->mission >= 0) {
        const int mnat = tribe->mission & 0x0f;
        const char* word = (mnat == viewer && (tribe->mission & 0x10) != 0)
                             ? map_panel_section_line(c->labels, "MISC", 4)
                             : map_panel_plural_0a1a(col1, mnat);
        snprintf(line, sizeof(line), "%s %s", word ? word : "", misc_mission ? misc_mission : "");
        map_panel_draw_line(font, framebuffer, text_x, &c->text_y, c->line_h, y_limit, line,
                            MAP_PANEL_COL_TEXT);
      }
      {
        const ColonizeWorld tw = world_make(
          (ColonizeUnitPool*)c->units, (ColonizeColonyPool*)c->colonies, (ColonizeWorldMap*)c->map,
          (ColonizeCol1Save*)col1, col1 != NULL, NULL, NULL
        );
        const int threat =
          ai_indian_village_threat_w(&tw, viewer, (int)(tribe - col1->tribe), NULL);
        if (threat >= 0) {
          const char* by = map_panel_section_line(c->labels, "MISC", 39);
          snprintf(line, sizeof(line), "%s %s", by ? by : "", map_panel_plural_0a1a(col1, threat));
          map_panel_draw_line(font, framebuffer, text_x, &c->text_y, c->line_h, y_limit, line,
                              MAP_PANEL_COL_TEXT);
        }
      }
      map_panel_draw_village_trade_intel(
        font, icons, framebuffer, resolved_human, tribe->x, tribe->y, text_x, &c->text_y, y_limit,
        panel_right
      );
    }
  }
}

/* The stack listing's overflow row. O8 FUN_49dd_0424 raw 79177-79180: once
 * y > 0xb7 the row is DS:0x2e8c = LABELS @MISC 105 ("+ More +") at (x, y) and
 * the loop breaks without advancing y (no extra bottom-of-panel stop). */
static void map_panel_draw_more(MapPanelRenderCtx* c) {
  const char* more = map_panel_section_line(c->labels, "MISC", 105);
  font_draw_text(c->font, c->framebuffer, c->text_x, c->text_y, more ? more : "",
                 MAP_PANEL_COL_TEXT);
}

static bool map_panel_stack_full(const MapPanelRenderCtx* c) {
  return c->text_y >= MAP_PANEL_STACK_Y_LIMIT;
}

/* Port-only: the Shift-pick unit group, one stack row per member. Port UI text,
 * not a MicroProse string (no catalog row exists for it). */
static void map_panel_render_group(MapPanelRenderCtx* c) {
  font_draw_text(c->font, c->framebuffer, c->text_x, c->text_y, "Selected:", MAP_PANEL_COL_TEXT);
  c->text_y += c->line_h;
  for (int i = 0; i < c->panel->group_count; ++i) {
    const ColonizeUnit* u = units_get_const(c->units, c->panel->group_ids[i]);
    if (!u || !u->active) {
      continue;
    }
    if (map_panel_stack_full(c)) {
      map_panel_draw_more(c);
      break;
    }
    map_panel_draw_stack_row(
      c->units, u, c->colonies, c->map, c->col1, c->icons, c->font, c->names, c->labels,
      c->active_palette, c->framebuffer, c->panel->group_count,
      map_panel_cheat_index(c->col1, c->units, u->id), &c->text_y
    );
  }
}

/* Tile stack rows (seen tile). */
COLONIZE_INTERNAL void map_panel_render_stack(MapPanelRenderCtx* c) {
  if (c->units && c->panel && c->panel->group_count > 0) {
    map_panel_render_group(c);
    return;
  }
  const ColonizeWorldMap* map = c->map;
  const ColonizeUnitPool* units = c->units;
  const ColonizeColonyPool* colonies = c->colonies;
  const ColonizeCol1Save* col1 = c->col1;
  const ColonizeSpriteSheet* icons = c->icons;
  const ColonizeFont* font = c->font;
  const ColonizeMsgCatalog* names = c->names;
  const ColonizeMsgCatalog* labels = c->labels;
  const int fog_nation = c->fog_nation;
  const ColonizePalette* active_palette = c->active_palette;
  ColonizeFramebuffer8* framebuffer = c->framebuffer;
  const int text_x = c->text_x;
  const int indent_x = c->indent_x;
  const int y_limit = c->y_limit;
  const ColonizeUnit* selected = c->selected;
  const int info_x = c->info_x;
  const int info_y = c->info_y;
  /*
   * Tile stack. In Move Pieces the selected unit is skipped (it already has
   * its own block above); in View Pieces every unit on the tile is listed.
   * A foreign-owned stack collapses to a single "<Nationality> <Type>" row
   * for whatever is on top, and only when the tile's visibility bit for the
   * human nation is set. Listing stops at y >= 0xb8 with a "more" marker.
   */
  if (units) {
    int ids[COLONIZE_UNITS_MAX];
    const int stack_n = map_panel_collect_stack(units, info_x, info_y, ids, COLONIZE_UNITS_MAX);
    const ColonizeUnit* top = stack_n > 0 ? units_get_const(units, ids[0]) : NULL;
    /* DOS FUN_49dd_0424 asm 0x43f1b-0x43f2e: the stack lists in full unless
     * `top.nation != curr_nation_map_view (DS:0x5396) && !show_entire_map` -
     * i.e. the VIEWER's own units (fog_nation is that nation; -1 = Complete
     * Map), not the save's human (port_bugs.md #1177b). */
    const bool own_stack = top && (fog_nation < 0 || top->nation_id == fog_nation);

    if (top && !own_stack) {
      const bool visible = units_shown_to(top, fog_nation);
      if (visible && c->text_y + MAP_PANEL_ROW_H <= y_limit) {
        const int sprite = units_map_sprite(units, top->id);
        /* FUN_49dd_0424 draws the icon through FUN_281f_02bc = FUN_112b_01ba,
         * the map's unit draw: a foreign hull shows its holds digit and a
         * Privateer its black flag + white 'X' (units_render_viewer_badge). */
        bool privateer_mask = false;
        const int badge = unit_chrome_unit_badge_index(
          top, units_render_viewer_badge(units, top, fog_nation, &privateer_mask)
        );
        if (icons && sprite >= 0 && privateer_mask) {
          const int white =
            active_palette ? assets_palette_nearest_rgb(active_palette, 255, 255, 255) : 15;
          unit_chrome_blit(
            framebuffer, font, icons, sprite, text_x, c->text_y, UNIT_CHROME_SPRITE_ORDERS, 0,
            units_display_type_index(units, top->id), top->nation_id, badge, stack_n > 1,
            (top->col1_flags15 & 0x80u) != 0, 0, white
          );
        } else if (icons && sprite >= 0) {
          unit_chrome_blit_unit_for_palette_fit(
            framebuffer,
            font,
            icons,
            sprite,
            text_x,
            c->text_y,
            units_display_type_index(units, top->id),
            top->nation_id,
            badge,
            stack_n > 1,
            (top->col1_flags15 & 0x80u) != 0,
            active_palette,
            16
          );
        }
        /*
         * DOS-LITERAL FUN_49dd_0424 raw 79266 (asm 49dd:1606-16a9, O5): two
         * rows at icon x + 0x12 - the FUN_281f_09a4 nationality at y + 4,
         * skipped when the top unit's type byte is 0x10 (a foreign Privateer
         * flies no flag), then, unconditionally, the @UNIT name at y + 10.
         */
        const bool flagless = units_type_is_privateer(
          units_type(units, units_display_type_index(units, top->id))
        );
        if (!flagless) {
          font_draw_text(font, framebuffer, indent_x, c->text_y + 4,
                         map_panel_nationality(top->nation_id), MAP_PANEL_COL_TEXT);
        }
        font_draw_text(font, framebuffer, indent_x, c->text_y + 10,
                       map_panel_unit_type_name(units, top), MAP_PANEL_COL_TEXT);
        c->text_y += MAP_PANEL_ROW_H;
      }
    } else if (top) {
      for (int i = 0; i < stack_n; ++i) {
        const ColonizeUnit* u = units_get_const(units, ids[i]);
        if (!u) {
          continue;
        }
        if (selected && u->id == selected->id) {
          continue; /* already shown as the selected-unit block */
        }
        if (map_panel_stack_full(c)) {
          map_panel_draw_more(c);
          break;
        }
        map_panel_draw_stack_row(
          units,
          u,
          colonies,
          map,
          col1,
          icons,
          font,
          names,
          labels,
          active_palette,
          framebuffer,
          stack_n,
          map_panel_cheat_index(col1, units, u->id),
          &c->text_y
        );
      }
    }
  }
}

/* FUN_49dd_0424 raw 79285-79292 (asm 49dd:16b3-1740): FUN_15dc_0006(t) binds
 * DS:0x8d50 = t + 4; the row is FUN_281f_0a1a plural + DS:0x50 " " +
 * FUN_15dc_00e0(t, DS:0x5396) through FUN_1d1d_08fa (signed, radix 10). */
COLONIZE_INTERNAL bool map_panel_format_debug_tribe(
  char* out, size_t size, const ColonizeCol1Save* col1, int tribe, int view_nation
) {
  if (!out || size == 0) {
    return false;
  }
  out[0] = '\0';
  if (!col1 || tribe < 0 || tribe >= 8 || col1->indian[tribe].extinct) {
    return false; /* raw 79285: DS:0x5ad9 + 0x4e*t & 0x80 */
  }
  const int view = (view_nation < 0 || view_nation > 3) ? 0 : view_nation;
  snprintf(out, size, "%s %d", map_panel_plural_0a1a(col1, tribe + 4),
           (int)(int16_t)col1->indian[tribe].alarm_by_player[view]);
  return true;
}

/* Trailing line gap and the blinking "End of Turn" row. */
COLONIZE_INTERNAL void map_panel_render_end_of_turn(MapPanelRenderCtx* c) {
  const ColonizeFont* font = c->font;
  const ColonizeMsgCatalog* labels = c->labels;
  const bool end_turn_active = c->end_turn_active;
  const bool end_turn_blink_white = c->end_turn_blink_white;
  ColonizeFramebuffer8* framebuffer = c->framebuffer;
  const int text_x = c->text_x;
  const int line_h = c->line_h;
  c->text_y += line_h;

  /* FUN_49dd_0424 raw 79282-79297: DEBUG.TXT @OPTIONS "Anger & Friction
   * Levels" (DS:0x894 & 1, no cheat test) lists every live tribe's alarm word
   * toward the map-view nation, one line each at x 0xf2, ahead of End of Turn.
   * Not modelled: the DS:0x8d4e/0x8d50/0x8d52 binds FUN_15dc_0006 leaves set. */
  if (c->debug_flags & 1u) {
    const int view = map_panel_view_nation(c->col1, c->fog_nation);
    for (int t = 0; t < 8; ++t) {
      char line[64];
      if (map_panel_format_debug_tribe(line, sizeof(line), c->col1, t, view)) {
        font_draw_text(font, framebuffer, text_x, c->text_y, line, MAP_PANEL_COL_TEXT);
        c->text_y += line_h;
      }
    }
  }

  /*
   * "End of Turn" (LABELS @MISC). DOS keeps it in the text flow rather than
   * pinned to the panel's foot: y is the running text cursor, clamped so the
   * row never starts below 0xc6 minus the font height. It alternates white / black on
   * the same blink the map's tile cursor uses (DS:0x929c, toggled by
   * FUN_1984_010a, which redraws just this strip).
   * O7 raw 79300-79304: the clamp is 0xc6 minus the DS:0x89e font height
   * byte (line_h - 1), not minus a whole line.
   */
  if (end_turn_active) {
    const uint8_t flash_color = end_turn_blink_white ? 15 : 0;
    int eot_y = c->text_y;
    const int eot_max = MAP_PANEL_EOT_Y_MAX - (font ? (int)font->max_height : line_h - 1);
    if (eot_y > eot_max) {
      eot_y = eot_max;
    }
    const char* eot = "";
    if (labels) {
      const ColonizeMsgSection* misc = assets_msg_find(labels, "MISC");
      if (misc && misc->line_count > 2) {
        eot = misc->lines[2];
      }
    }
    font_draw_text(font, framebuffer, text_x, eot_y, eot, flash_color);
  }
}

void map_panel_render_w(
  const ColonizeWorld* w,
  const MapPanel* panel,
  const ColonizeSpriteSheet* icons,
  const ColonizeFont* font,
  const ColonizeMsgCatalog* names,
  const ColonizeMsgCatalog* labels,
  int view_x,
  int view_y,
  int view_cols,
  int view_rows,
  int cursor_x,
  int cursor_y,
  int selected_unit_id,
  int fog_nation,
  uint16_t game_year,
  uint16_t game_autumn,
  int gold,
  int tax_percent,
  const char* nation_name,
  const ColonizePalette* active_palette,
  bool end_turn_active,
  bool end_turn_blink_white,
  ColonizeFramebuffer8* framebuffer
) {
  if (!framebuffer || !framebuffer->pixels) {
    return;
  }

  MapPanelRenderCtx ctx = {
    .map = w->map,
    .units = w->units,
    .colonies = w->colonies,
    .col1 = w->col1,
    .panel = panel,
    .icons = icons,
    .font = font,
    .names = names,
    .labels = labels,
    .view_x = view_x,
    .view_y = view_y,
    .view_cols = view_cols,
    .view_rows = view_rows,
    .cursor_x = cursor_x,
    .cursor_y = cursor_y,
    .fog_nation = fog_nation,
    .game_year = game_year,
    .game_autumn = game_autumn,
    .gold = gold,
    .tax_percent = tax_percent,
    .nation_name = nation_name,
    .active_palette = active_palette,
    .end_turn_active = end_turn_active,
    .end_turn_blink_white = end_turn_blink_white,
    .framebuffer = framebuffer,
    .debug_flags = panel ? panel->debug_flags : 0,
  };
  MapPanelRenderCtx* c = &ctx;
  const ColonizeWorldMap* map = c->map;
  const ColonizeUnitPool* units = c->units;
  const ColonizeCol1Save* col1 = c->col1;

  /*
   * fog_nation is the map's fog view, not the player: game_fog_nation() hands
   * out −1 under Complete Map and a foreign nation 0..3 under SETVIEW. It was
   * called human_nation until this comment was written, which is how the leak
   * below happened twice.
   * Every fog read below (map_tile_seen_by, the col1_vis_mask tests) wants
   * exactly that and must keep using the raw value (the stack listing too since
   * #1177b: DOS collapses a stack that is not the VIEWER's, unless Complete
   * Map). The consumers that ask "is this the actual human player?" — the
   * colony country name and the tribe chrome — must not, or the player's custom
   * country name never appears on their own colonies (smell audit 2026-09-10
   * §H #1; the same sentinel leak #100 fixed inside map_panel_draw_tribe_chrome).
   * Resolve it here once.
   *
   * Note this is a different question from the one the tribe chrome asks:
   * that one wants the map-VIEW nation (DS:0x5396), so a SETVIEW nation is
   * the right answer there; here only the save's control==0 slot will do.
   */
  int resolved_human = fog_nation;
  if (col1) {
    resolved_human = col1_save_human_nation(col1); /* always 0..3 */
  } else if (resolved_human < 0 || resolved_human > 3) {
    resolved_human = -1; /* no save to probe: stay "nobody's own" */
  }
  c->resolved_human = resolved_human;

  c->panel_y = MAP_MENU_BAR_H;
  map_panel_render_backdrop(c);
  map_panel_render_minimap(c);

  c->text_x = MAP_PANEL_TEXT_X;
  c->indent_x = c->text_x + MAP_PANEL_ICON_INDENT;
  c->panel_right = MAP_PANEL_X + MAP_PANEL_W - 2;
  /* DOS line pitch is the font's own height + 1 (DS:0x89e → height byte). */
  c->line_h = font ? (font->max_height + 1) : 8;
  c->y_limit = framebuffer->height - 2;
  map_panel_render_header(c);

  const ColonizeUnit* selected =
    (units && selected_unit_id >= 0) ? units_get_const(units, selected_unit_id) : NULL;
  if (selected && !selected->active) {
    selected = NULL;
  }
  /*
   * port_bugs.md #704: raw 78751-78755. DOS arms the selected-unit block with
   * `local_4 = (*(int*)0x5390 == 0)` and then clears it again when
   * `(unit.nation & 0xf) != *(byte*)0x5396 && *(int*)0x53a2 == 0` — another
   * nation's unit falls through to the plain tile-info block unless the
   * Complete Map cheat is on. fog_nation IS DS:0x5396 here, and
   * game_fog_nation() hands out -1 for Complete Map (= 0x53a2 set).
   */
  if (selected && fog_nation >= 0 && fog_nation <= 3 && selected->nation_id != fog_nation) {
    selected = NULL;
  }
  const int info_x = selected ? selected->x : cursor_x;
  const int info_y = selected ? selected->y : cursor_y;
  const bool tile_seen = map ? map_tile_seen_by(map, info_x, info_y, fog_nation) : true;
  c->selected = selected;
  c->info_x = info_x;
  c->info_y = info_y;
  c->tile_seen = tile_seen;

  if (selected) {
    map_panel_render_selected_block(c);
  } else {
    map_panel_render_cursor_block(c);
  }
  map_panel_render_tile_details(c);
  map_panel_render_holds(c);
  if (tile_seen) {
    map_panel_render_colony_row(c);
    map_panel_render_village_row(c);
    map_panel_render_stack(c);
  }
  map_panel_render_end_of_turn(c);
}
