#include "core/assets.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "platform/diagnostics.h"
#include "platform/platform.h"
#include "core/bytes.h"
#include "core/strutil.h"

static bool file_exists(const char* path) {
  struct stat st;
  return path && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static bool dir_exists(const char* path) {
  struct stat st;
  return path && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static void strip_crlf(char* line) {
  size_t n = strlen(line);
  while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) {
    line[--n] = '\0';
  }
}

/*
 * DAC byte (6-bit) -> 8-bit channel, uniformly for every input.
 *
 * DOS never scales: FUN_1ade_0004 (raw 15184) and FUN_1c2e_0022 (raw 17588-17630)
 * set the DAC write index at port 0x3c8 and then `out(byte, 0x3c9)` each
 * palette byte verbatim, as does the retrace-free variant at raw 123768 and
 * the read-back at raw 124222. The VGA DAC latches only the low 6 bits of a
 * 0x3c9 write (bits 6-7 are ignored by the hardware), so on real DOS a byte
 * above 63 displays as `v & 0x3f` — never as itself. The old pass-through for
 * v > 63 was an uncited guess that made such a channel ~4x brighter than its
 * neighbours (a hue shift, not an obvious failure); masking first is what the
 * hardware does and keeps the scaling uniform across all three channels.
 *
 * Latent either way: every shipped palette is already 0..63 (VICEROY.PAL and
 * the COL768 sections are DAC dumps), so no live asset takes this branch.
 * `(v << 2) | (v >> 4)` is the standard 6->8 bit replication so 63 maps to
 * 255 rather than 252.
 */
static uint8_t vga6_to8(uint8_t v) {
  const uint8_t dac = (uint8_t)(v & 0x3f);
  return (uint8_t)((dac << 2) | (dac >> 4));
}

bool assets_resolve_data_dir(const char* override_dir, char* out, size_t out_size) {
  if (!out || out_size == 0) {
    return false;
  }
  out[0] = '\0';

  if (override_dir && override_dir[0] != '\0' && dir_exists(override_dir)) {
    snprintf(out, out_size, "%s", override_dir);
    diag_info("Resolved data_dir from override: %s", out);
    return true;
  }

  const char* exe_dir = diag_exe_dir();
  if (exe_dir && exe_dir[0] != '\0') {
    char candidate[1024];
    snprintf(candidate, sizeof(candidate), "%s/COLONIZE", exe_dir);
    if (dir_exists(candidate)) {
      snprintf(out, out_size, "%s", candidate);
      diag_info("Resolved data_dir next to executable: %s", out);
      return true;
    }
  }

  if (dir_exists("./COLONIZE")) {
    snprintf(out, out_size, "%s", "./COLONIZE");
    diag_info("Resolved data_dir from working directory: %s", out);
    return true;
  }

  snprintf(out, out_size, "%s", override_dir && override_dir[0] ? override_dir : "./COLONIZE");
  diag_error("Could not locate COLONIZE data directory (tried override/exe/cwd). Using %s", out);
  return false;
}

bool assets_validate_required_files(const char* data_dir, char* err_buf, size_t err_buf_size) {
  /*
   * Every text catalog the port reads is required, not optional: no MicroProse
   * wording is compiled into the binary any more, so a missing catalog cannot
   * be papered over with a built-in copy — the screen would simply go blank.
   * Fail here, with the port's own error, instead of launching into that.
   */
  static const char* required[] = {
    "MODULES.DB",
    "ERRORS.DB",
    "GAME.TXT",
    "MENU.TXT",
    "LABELS.TXT",
    "NAMES.TXT",
    "PEDIA.TXT",
    "COLONY.TXT",
    "DEBUG.TXT",
    "VICEROY.PAL"
  };
  if (!data_dir) {
    snprintf(err_buf, err_buf_size, "No data directory supplied.");
    return false;
  }
  for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); ++i) {
    char path[512];
    if (!dos_compat_normalize_asset_path(data_dir, required[i], path, sizeof(path))) {
      snprintf(err_buf, err_buf_size, "Missing required asset: %s/%s", data_dir, required[i]);
      diag_error("Asset missing (normalize failed): %s/%s", data_dir, required[i]);
      return false;
    }
    if (!file_exists(path)) {
      snprintf(err_buf, err_buf_size, "Missing required asset: %s", path);
      diag_error("Asset missing: %s", path);
      return false;
    }
    struct stat st;
    if (stat(path, &st) == 0) {
      diag_info("Asset OK: %s size=%lld bytes", path, (long long)st.st_size);
    } else {
      diag_warn("Asset exists check passed but stat failed for %s: %s", path, strerror(errno));
    }
  }
  if (err_buf && err_buf_size > 0) {
    err_buf[0] = '\0';
  }
  return true;
}

void assets_log_inventory(const char* data_dir) {
  if (!data_dir || !dir_exists(data_dir)) {
    diag_warn("Asset inventory skipped; data_dir unavailable.");
    return;
  }

  DIR* dir = opendir(data_dir);
  if (!dir) {
    diag_warn("opendir(%s) failed: %s", data_dir, strerror(errno));
    return;
  }

  int counts[16] = {0};
  const char* labels[16] = {
    ".TXT", ".PIK", ".SS", ".PAL", ".COL", ".DAT", ".DB", ".BIN",
    ".MP", ".MOV", ".EXE", ".FF", ".GIF", ".BAT", ".COM", "OTHER"
  };

  int total = 0;
  struct dirent* ent;
  while ((ent = readdir(dir)) != NULL) {
    if (ent->d_name[0] == '.') {
      continue;
    }
    const char* dot = strrchr(ent->d_name, '.');
    int bucket = 15;
    if (dot) {
      char ext[8];
      snprintf(ext, sizeof(ext), "%s", dot);
      for (char* p = ext; *p; ++p) {
        *p = (char)toupper((unsigned char)*p);
      }
      for (int i = 0; i < 15; ++i) {
        if (strcmp(ext, labels[i]) == 0) {
          bucket = i;
          break;
        }
      }
    }
    counts[bucket]++;
    total++;
  }
  closedir(dir);

  diag_info("Asset inventory for %s: %d files", data_dir, total);
  for (int i = 0; i < 16; ++i) {
    if (counts[i] > 0) {
      diag_info("  %s: %d", labels[i], counts[i]);
    }
  }
}

bool assets_detect_madspack(const char* path, char* info, size_t info_size) {
  FILE* f = fopen(path, "rb");
  if (!f) {
    return false;
  }
  unsigned char hdr[16];
  size_t n = fread(hdr, 1, sizeof(hdr), f);
  fclose(f);
  /* Section count is the LE u16 at offset 14, not 13 -- same field madspack.c
   * reads (read_u16_le(raw + 14)). Verified on COLONIZE/EUROPE.PIK, whose
   * header runs `4d 41 44 53 50 41 43 4b 20 32 2e 30 1a 00 03 00`: 3 sections
   * at offset 14, while offset 13 straddles the two fields and yields 768 --
   * which is exactly what the startup probe used to log for every 3-section
   * .PIK. The guard reads hdr[15], so it needs all 16 bytes; the old `n < 14`
   * was one short of even the offset-14 byte and let n==14 read uninitialised
   * stack. */
  if (n < 16 || memcmp(hdr, "MADSPACK 2.0", 12) != 0) {
    return false;
  }
  uint16_t chunks = rd_u16_le(hdr + 14);
  snprintf(info, info_size, "MADSPACK 2.0 chunks=%u", chunks);
  return true;
}

void assets_palette_from_col768(const uint8_t* raw, size_t raw_size, ColonizePalette* out_palette) {
  if (!raw || !out_palette || raw_size < 768) {
    return;
  }
  for (int i = 0; i < 256; ++i) {
    out_palette->rgb[i][0] = vga6_to8(raw[i * 3 + 0]);
    out_palette->rgb[i][1] = vga6_to8(raw[i * 3 + 1]);
    out_palette->rgb[i][2] = vga6_to8(raw[i * 3 + 2]);
  }
}

/*
 * Nearest-colour remap of a sprite sheet's own palette onto dst_pal: every
 * sheet index is rewritten to the dst_pal index whose RGB is closest (squared
 * distance), the sheet's transparent key is preserved, and the sheet then
 * carries dst_pal as its palette.
 *
 * When to use this and when NOT to: it is right only for sheets that live in
 * the screen palette's SHARED block and reserve nothing of their own — the
 * ordinary game sheets (PARCH/WOODTILE/BUILDING/ICONS all leave DAC 152..251
 * black, exactly like the screens they are drawn over). Popup art sheets
 * (KING/KING2, IND<t>A<n>, MSSn, MYRn, SCORE<nn>) are the opposite case: they
 * ship their own entries for the DAC block the host screen leaves black, and
 * must be MERGED into the presented palette (ai_popup_art_palette_merge,
 * reports_remap_exploits_sheet), never crushed onto the host's colours.
 *
 * The result is baked into the sheet's pixels, so a sheet remapped this way
 * belongs to exactly ONE destination palette: a sheet blitted over several
 * screens needs one remapped instance per screen palette (see reports.c's
 * per-screen ICONS.SS copies), not one shared copy.
 */
uint8_t assets_palette_nearest_rgb(const ColonizePalette* pal, int r, int g, int b) {
  if (!pal) {
    return 0;
  }
  int best = 0;
  int best_d = 1 << 30;
  for (int i = 0; i < 256; ++i) {
    const int dr = r - (int)pal->rgb[i][0];
    const int dg = g - (int)pal->rgb[i][1];
    const int db = b - (int)pal->rgb[i][2];
    const int d = dr * dr + dg * dg + db * db;
    if (d < best_d) {
      best_d = d;
      best = i;
      if (d == 0) {
        break; /* squared distance is never negative: nothing can beat 0 */
      }
    }
  }
  return (uint8_t)best;
}

void assets_sheet_remap_to_palette(ColonizeSpriteSheet* sheet, const ColonizePalette* dst_pal) {
  if (!sheet || !dst_pal || !sheet->has_palette) {
    return;
  }
  uint8_t lut[256];
  for (int i = 0; i < 256; ++i) {
    if (i == COLONIZE_SS_TRANSPARENT) {
      lut[i] = (uint8_t)COLONIZE_SS_TRANSPARENT;
      continue;
    }
    lut[i] = assets_palette_nearest_rgb(
      dst_pal, sheet->palette.rgb[i][0], sheet->palette.rgb[i][1], sheet->palette.rgb[i][2]
    );
  }
  for (int s = 0; s < sheet->sprite_count; ++s) {
    ColonizeSprite* spr = &sheet->sprites[s];
    if (!spr->pixels) {
      continue;
    }
    const size_t n = (size_t)spr->width * (size_t)spr->height;
    for (size_t p = 0; p < n; ++p) {
      spr->pixels[p] = lut[spr->pixels[p]];
    }
  }
  sheet->palette = *dst_pal;
}

bool assets_load_palette(const char* data_dir, ColonizePalette* out_palette) {
  if (!data_dir || !out_palette) {
    return false;
  }

  char path[512];
  if (!dos_compat_normalize_asset_path(data_dir, "VICEROY.PAL", path, sizeof(path))) {
    diag_warn("VICEROY.PAL not found under %s", data_dir);
    return false;
  }

  FILE* f = fopen(path, "rb");
  if (!f) {
    diag_warn("Failed to open palette %s: %s", path, strerror(errno));
    return false;
  }

  /* FUN_7a7c_000e (raw 123967): one 0x300-byte read of plain 6-bit RGB triples
   * (the file is 1024 bytes; DOS ignores the tail). Slots 5 / 12 / 13 are the
   * nation pair (42,18,0) / (63,0,0) / (63,28,0) no PIK or SS palette carries. */
  uint8_t raw[768];
  size_t n = fread(raw, 1, sizeof(raw), f);
  fclose(f);
  if (n != sizeof(raw)) {
    diag_warn("Unexpected VICEROY.PAL size: read %zu expected 768", n);
    return false;
  }

  assets_palette_from_col768(raw, sizeof(raw), out_palette);
  diag_info("Loaded VICEROY.PAL (%s)", path);
  return true;
}

void assets_msg_init(ColonizeMsgCatalog* catalog) {
  if (!catalog) {
    return;
  }
  memset(catalog, 0, sizeof(*catalog));
}

void assets_msg_free(ColonizeMsgCatalog* catalog) {
  if (!catalog) {
    return;
  }
  for (int i = 0; i < catalog->section_count; ++i) {
    free(catalog->sections[i].lines);
    free(catalog->sections[i].blank_before);
  }
  free(catalog->sections);
  catalog->sections = NULL;
  catalog->section_count = 0;
  catalog->section_capacity = 0;
}

static ColonizeMsgSection* msg_add_section(ColonizeMsgCatalog* catalog, const char* name) {
  if (strlen(name) >= sizeof(((ColonizeMsgSection*)0)->name)) {
    return NULL; /* tag too long for the name field: reject the catalog, never truncate */
  }
  if (catalog->section_count >= catalog->section_capacity) {
    int next = catalog->section_capacity == 0 ? 32 : catalog->section_capacity * 2;
    ColonizeMsgSection* resized = realloc(catalog->sections, (size_t)next * sizeof(*resized));
    if (!resized) {
      return NULL;
    }
    catalog->sections = resized;
    catalog->section_capacity = next;
  }
  ColonizeMsgSection* section = &catalog->sections[catalog->section_count++];
  memset(section, 0, sizeof(*section));
  memcpy(section->name, name, strlen(name) + 1);
  /* PEDIA.TXT has a few tags with trailing spaces (e.g. "@JOB12 "). */
  size_t n = strlen(section->name);
  while (n > 0 && (section->name[n - 1] == ' ' || section->name[n - 1] == '\t')) {
    section->name[--n] = '\0';
  }
  return section;
}

static bool msg_push_line(ColonizeMsgSection* section, const char* line, int blank_before) {
  if (section->line_count >= section->line_capacity) {
    const int next = section->line_capacity == 0 ? 16 : section->line_capacity * 2;
    char (*grown)[COLONIZE_MSG_LINE_LEN] = realloc(section->lines, (size_t)next * sizeof(*grown));
    if (!grown) {
      return false;
    }
    section->lines = grown;
    uint8_t* grown_bb = realloc(section->blank_before, (size_t)next * sizeof(uint8_t));
    if (!grown_bb) {
      return false;
    }
    section->blank_before = grown_bb;
    section->line_capacity = next;
  }
  str_copy_trunc(section->lines[section->line_count], COLONIZE_MSG_LINE_LEN, line);
  /* FUN_7314_0106 (raw 117904-117925), DOS's reader for every line after a
   * section header (the 7314_001a seek compares headers raw, so @OTHER_NAMES
   * keeps its '_'): each '_' of the line becomes a space. */
  for (char* p = section->lines[section->line_count]; (p = strchr(p, '_')) != NULL;) {
    *p = ' ';
  }
  section->blank_before[section->line_count] = (uint8_t)(blank_before > 255 ? 255 : blank_before);
  section->line_count++;
  return true;
}

static bool msg_load_raw(ColonizeMsgCatalog* catalog, const char* path) {
  if (!catalog || !path) {
    return false;
  }
  FILE* f = fopen(path, "rb");
  if (!f) {
    diag_error("Failed to open message catalog %s: %s", path, strerror(errno));
    return false;
  }

  ColonizeMsgSection* current = NULL;
  int pending_blank = 0; /* blank lines seen since the last stored line (or the header) */
  char line[512];
  while (fgets(line, sizeof(line), f)) {
    strip_crlf(line);
    if (line[0] == '\0') {
      /* DOS's dialog parser adds 1 to its state on every blank line, leading
       * ones included (FUN_6f74_32a4 raw 117247, port_bugs.md #1769); count
       * the run without storing the lines. */
      if (current) {
        ++pending_blank;
      }
      continue;
    }
    if (line[0] == ';') {
      continue;
    }
    if (line[0] == '@' && (line[1] < 'a' || line[1] > 'z')) {
      /* Only @NAME style opens a section. Lowercase directives (@width=,
       * @options, @smallfont, @default) fail the test above and fall through
       * as ordinary content lines, which is how the screen-side parsers read
       * them (see pick_music.c). Uppercase @FOO=bar is a directive too. */
      const char* body = line + 1;
      bool is_directive = false;
      for (const char* p = body; *p; ++p) {
        if (*p == '=') {
          is_directive = true;
          break;
        }
      }
      if (!is_directive) {
        /* Skip @; comment markers used in PEDIA.TXT / NAMES.TXT. */
        if (body[0] == ';') {
          current = NULL;
          continue;
        }
        current = msg_add_section(catalog, body);
        pending_blank = 0;
        if (!current) {
          fclose(f);
          return false;
        }
        continue;
      }
    }
    if (!current) {
      continue;
    }
    if (!msg_push_line(current, line, pending_blank)) {
      fclose(f);
      return false;
    }
    pending_blank = 0;
  }
  fclose(f);
  diag_info("Loaded message catalog %s (%d sections)", path, catalog->section_count);
  return true;
}

/*
 * Port mod data (docs/settings.md "mods"): tracked text files under data/mods/,
 * one per stock catalog name, merged into that catalog on load. Additive only:
 * a section the stock file lacks is added whole; a section it has takes
 * "N=text" lines where N must equal its row count (append). Any other N would
 * overwrite a stock row and is refused. Empty dir = nothing merged (tests).
 */
static char s_mod_data_dir[1024];

void assets_set_mod_data_dir(const char* dir) {
  snprintf(s_mod_data_dir, sizeof(s_mod_data_dir), "%s", dir ? dir : "");
}

bool assets_mod_data_path(const char* base, char* out, size_t out_size) {
  return s_mod_data_dir[0] && dos_compat_normalize_asset_path(s_mod_data_dir, base, out, out_size);
}

static void msg_apply_mod_data(ColonizeMsgCatalog* catalog, const char* path) {
  const char* base = path;
  for (const char* p = path; *p; ++p) {
    if (*p == '/' || *p == '\\') {
      base = p + 1;
    }
  }
  char ov_path[1200];
  if (!assets_mod_data_path(base, ov_path, sizeof(ov_path))) {
    return; /* mod data off, or none for this catalog */
  }
  ColonizeMsgCatalog ov;
  assets_msg_init(&ov);
  if (!msg_load_raw(&ov, ov_path)) {
    diag_warn("Mod data %s unreadable; %s loaded without it", ov_path, path);
    assets_msg_free(&ov);
    return;
  }
  for (int i = 0; i < ov.section_count; ++i) {
    ColonizeMsgSection* src = &ov.sections[i];
    ColonizeMsgSection* dst = (ColonizeMsgSection*)assets_msg_find(catalog, src->name);
    if (!dst) {
      ColonizeMsgSection* added = msg_add_section(catalog, src->name);
      if (!added) {
        break;
      }
      *added = *src; /* take the lines over; ov no longer owns them */
      memset(&ov.sections[i], 0, sizeof(ov.sections[i]));
      continue;
    }
    for (int k = 0; k < src->line_count; ++k) {
      const char* line = src->lines[k];
      char* eq = NULL;
      const long row = strtol(line, &eq, 10);
      if (eq == line || *eq != '=' || row != dst->line_count) {
        diag_warn(
          "Mod data %s @%s: '%s' is not %d=text (stock rows are never replaced); skipped",
          ov_path, src->name, line, dst->line_count
        );
        continue;
      }
      if (!msg_push_line(dst, eq + 1, 0)) {
        break;
      }
    }
  }
  assets_msg_free(&ov);
  diag_info("Applied mod data %s", ov_path);
}

bool assets_msg_load_file(ColonizeMsgCatalog* catalog, const char* path) {
  if (!msg_load_raw(catalog, path)) {
    return false;
  }
  msg_apply_mod_data(catalog, path);
  return true;
}

const ColonizeMsgSection* assets_msg_find(const ColonizeMsgCatalog* catalog, const char* section_name) {
  if (!catalog || !section_name) {
    return NULL;
  }
  for (int i = 0; i < catalog->section_count; ++i) {
    if (strcmp(catalog->sections[i].name, section_name) == 0) {
      return &catalog->sections[i];
    }
  }
  return NULL;
}

/*
 * Row/field access over a loaded catalog. See the block comment in assets.h
 * for why section->lines[] is already the DOS row ordinal (blank and ';'
 * lines are dropped at load time) and no further skipping is correct.
 */
bool assets_msg_csv_field(const char* line, int n, char* out, size_t out_sz) {
  if (!out || out_sz == 0) {
    return false;
  }
  out[0] = '\0';
  if (!line || n < 0) {
    return false;
  }
  const char* p = line;
  for (int f = 0; f < n; ++f) {
    p = strchr(p, ',');
    if (!p) {
      return false;
    }
    ++p;
  }
  while (*p == ' ' || *p == '\t') {
    ++p;
  }
  const char* end = strchr(p, ',');
  size_t len = end ? (size_t)(end - p) : strlen(p);
  while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\t')) {
    --len;
  }
  if (len >= out_sz) {
    len = out_sz - 1;
  }
  memcpy(out, p, len);
  out[len] = '\0';
  return out[0] != '\0';
}

const char* assets_msg_line_or(
  const ColonizeMsgCatalog* catalog,
  const char* section,
  int idx,
  const char* fallback
) {
  if (!catalog || !section || idx < 0) {
    return fallback;
  }
  const ColonizeMsgSection* sec = assets_msg_find(catalog, section);
  if (!sec || idx >= sec->line_count || sec->lines[idx][0] == '\0') {
    return fallback;
  }
  return sec->lines[idx];
}

bool assets_msg_row_field(
  const ColonizeMsgCatalog* catalog,
  const char* section,
  int row,
  int field,
  char* out,
  size_t out_sz
) {
  const char* line = assets_msg_line_or(catalog, section, row, NULL);
  return assets_msg_csv_field(line, field, out, out_sz);
}
