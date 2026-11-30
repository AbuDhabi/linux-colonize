/*
 * Headless interactive play driver (tools/README.md "play_driver").
 *
 *   play_driver DIR [--load SAVE] [--seed N] [--live-ticks]
 *
 * --seed N pins the DOS timer word the way VR_SEED.EXE does (FUN_1c0c_0012
 * returns a constant), so every FUN_281f_04ca reseed restarts the same LCG
 * stream: draws right after one (chief's Speak With Chief roll, rumours,
 * 465b, raids) give the same outcome every time. --live-ticks (needs --seed)
 * makes each timer read move instead, as the BIOS tick does in VICEROY.EXE:
 * still reproducible for the same seed + command script, not VR_SEED-exact.
 *
 * Env COLONIZE=MULTI arms the hidden hot-seat picker cell, as for opencol
 * (docs/hotseat.md).
 *
 * Runs the game with the input-replay platform of tests/regression (no SDL
 * window, no audio) and takes commands on stdin, one per line, so an agent or
 * script can play a whole campaign across turns. DIR holds settings.json
 * (created with debug.trace_autosaves + debug.logs on when missing),
 * saves/ (save dir: COLONY0n, trace_autosave_turn_XXX.sav) and
 * shots/ (PPM screenshots). x/y are 320x200 logical pixels.
 *
 *   key NAME [shift|ctrl|alt]   tap: a-z 0-9 - = [ ] ` Return Escape space Backspace
 *                               Tab Delete Up Down Left Right KP_1..KP_9 KP_Enter
 *                               F1..F10 Home End (Escape on the Europe screen with a Yes/No
 *                               up answers it No; every key, `choose` and click after a failed
 *                               `activate` is dropped with SKIP until the next activate / status /
 *                               sync, and so is every map key once the activated unit is no longer
 *                               selected: out of moves, boarded, the game moved on to the next one)
 *   choose N                    answer the open choice popup with row N (arrows + Return; message
 *                               popups queued in front are closed first); also a list dialog
 *                               `status` prints as CHOICES (list ...): Go To port list, trade
 *                               pickers, Europe Recruit / Train / Purchase list (row 0 = none);
 *                               a new-game step's row (map, difficulty, nation; `status` lists them)
 *   type TEXT                   text input, one char per frame (name fields)
 *   click X Y [shift|ctrl|alt]  left click; rclick X Y; dclick X Y
 *   drag X1 Y1 X2 Y2 [shift]    left-button drag
 *   mdown X Y | mup X Y         bare left press / release (hand-paced drag)
 *   move X Y                    pointer move
 *   wait N                      N idle frames
 *   idle [MAX]                  run until the main map has been idle 20 frames
 *                               (no popup, no turn in progress), at most MAX
 *                               frames (default 20000)
 *   auto [MAX|zoom]             play on, answering message popups, woodcuts and colony
 *                               "Continue turn" messages (unless zoom) with Return,
 *                               closes the Congress report and pedia page of a new
 *                               founding father,
 *                               until a choice popup, another screen or modal, or
 *                               the idle main map (default 5000 frames)
 *   shot NAME                   DIR/shots/NAME.ppm (320x200; tools/play.py turns it into a 2x PNG:
 *                               halve PNG pixel coordinates for click)
 *   save NAME                   save into DIR/saves/NAME
 *   status | units | colonies   print state (status repeats an open popup's or list's CHOICES) (colonies: `stock GOOD N(+d)`, d = next turn's net
 *                               change before warehouse waste; food after eating)
 *   govern                      run the colony governors (MOD_COLONY_GOVERNOR) now
 *   advise                      checklist: starving / stalled colonies, idle units, REF size,
 *                               declaration gate, war targets (automated-playtests/RULES.md)
 *   map [R [X Y]]               ASCII map of radius R (default 8) around the cursor (or X,Y)
 *   res [R [X Y]]               seen special resources (fish, ore, ...) within R of the cursor (or X,Y)
 *   near X Y [R]                every unit (any nation) within R (default 2) of X,Y
 *   villages [R [X Y]]          seen native settlements (all, or within R of the cursor / X,Y):
 *                               tribe, capital, visited (chief spoke), taught, mission nation
 *                               (J Jesuit), village tension, tribe alarm toward you (75+ hostile)
 *   goto ID X Y                 Go To order for unit ID to tile X,Y; activates the unit first, as DOS
 *                               gives Go To only to the active unit (ERR when refused, or when
 *                               the pathfinder finds no route: the turn's moves are spent)
 *   declare                     GAME menu Declare Independence (answer its popup with `choose`); runs
 *                               frames until the popup is up (it waits behind a Go To or animation)
 *   option eot|hints on|off     Game Options "End of Turn" (stop at turn end, no auto-end) /
 *                               "Tutorial Hints" (on in a new Discoverer game; a hint eats the next key)
 *   europe                      open the Europe screen and print gold, RECRUIT / TRAIN /
 *                               PURCHASE rows, MARKET (cargo id, prices) and HARBOR ships
 *   recruit N | train N | purchase N   Europe list row N (1-based, as `europe` prints;
 *                               purchase answers its Yes/No itself)
 *   sell H [CARGO [AMT]]        harbor ship H sells every hold of CARGO (default: all holds); with AMT
 *                               only AMT tons of the first CARGO hold (the @HOWMUCH5 partial sale)
 *   buy H CARGO [AMT]           harbor ship H buys AMT (default 100, capped by room) of CARGO
 *   sail H                      harbor ship H sails (answers its own @SAILAWAY Yes; plain messages
 *                               in front, such as a sale's price notice, are closed first); refused while a
 *                               popup is open or queued; another popup opening first is left up
 *                               (WARN; the sail prompt waits behind it)
 *   colony N                    open colony N's screen (index from `colonies`)
 *   field N CI TILE JOB         colonist CI of colony N onto ring tile TILE (0 N .. 7 NW), field job JOB
 *                               (on native land at peace it runs the screen drop: @INDIANLAND asks, `choose`, then `field` again;
 *                               refused on a plot another colonist works, and on what the screen blocks
 *                               (another colony's plot or centre, a village, a foreign guard); water takes only fishing
 *                               (job 8) and needs Docks, land never takes fishing)
 *   work N CI B                 colonist CI of colony N into @BUILDING row B (as `hit` prints)
 *   build N [BID [queue]]       colony N builds BID (@BUILDING row, or unit code 42 artillery..);
 *                               closes the colony screen it opened; no BID or one not in the
 *                               menu prints BUILDABLE rows (BID name)
 *   buybuild N [yes]            colony N's BUY button: prints the cost and the Never mind /
 *                               Complete it choice (`choose`, then `key Escape`); `yes` buys and closes;
 *                               too little gold prints ERR and closes the cost message and the screen
 *   load UID CARGO [AMT]       transport UID in a colony loads AMT (default 100) of CARGO
 *   unload UID [CARGO]          transport UID in a colony unloads every hold (of CARGO); WARN when a
 *                               cargo is over the warehouse cap (the excess spoils at turn end)
 *                               (CARGO for load / unload / buy / sell / export: id or @CARGO name prefix)
 *   export N [CARGO]            toggle CARGO on colony N's Custom House checklist (no CARGO: list the rows on)
 *   equip UID ROLE              unit UID on a colony tile takes role ROLE (COLONIZE_EJECT_*, 4 dragoon)
 *   admit UID                   unit UID on a colony tile joins that colony (prints colonist index)
 *   eject N CI ROLE             colonist CI of colony N leaves as ROLE (COLONIZE_EJECT_*, 0 colonist);
 *                               opens the colony screen, asks @ABANDON for the last one (`choose`);
 *                               a refusal (@KEEPSTOCKADE, @SIEGE) prints ERR with its text,
 *                               closes the message and the screen
 *   endturn                     confirm the End of Turn prompt (error while a unit waits); like `auto`,
 *                               closes an open colony screen first (nothing ends a turn under it)
 *   world                       whole map, one char a tile
 *   fog [N [X Y R]]             land tiles not yet seen: count, then up to N (default 20) of them,
 *                               grouped by 8x8 block ("FOG x0,y0 n"), to aim scouts at; the first
 *                               40 tiles (with X Y R: every tile within R of X,Y) also print as
 *                               "FOGTILE x,y cont C" (C = continent id; land Go To stays on its own,
 *                               printed for X,Y as "FOG continent at")
 *   rumours                     list seen rumour tiles with terrain (h hill, m mountain)
 *   plan X Y clear|plow|road    VIEW Plan Pioneer toggle on tile X,Y (mods.pioneer_plan;
 *                               clear cycles Clear -> Clear+Plow -> none); ORDERS Automate (`key q`)
 *                               then walks a Pioneer through the plan
 *   activate ID                 wake and select unit ID (the stack-list pick by id;
 *                               in game, A on a stack opens the picker); waits up to 60 frames
 *                               for a queued popup / modal to clear; on ERR the following keys
 *                               are SKIPPED (see key)
 *   nestedpick TEXT[|TEXT..]    a choice popup inside a nested modal loop takes the first row
 *                               containing one of the TEXTs instead of the highlighted one; TEXT
 *                               is the rest of the line (`nestedpick Go in peace`), kept until the
 *                               next nestedpick (bare `nestedpick`: off); also accepted while
 *                               NESTED CHOICES waits
 *   sync TAG                    print "@@ TAG" (end-of-batch marker)
 *   quit
 *
 * Every popup / ticker text the game presents is echoed as "LOG: ..." after
 * the command that triggered it; a new status-bar line (game_status_text, e.g.
 * Automate's "Nothing left to explore") as "STATUSBAR: ...". A nested modal loop inside one game_update
 * (Combat Analysis) gets a Return after 300 idle polls ("NESTED:" line); a nested
 * colony message takes "Continue turn."; any other nested choice popup (AI demand,
 * treaty) prints "NESTED CHOICES:" and waits for `choose N` (or a `nestedpick` match).
 * Unit lines print moves left in thirds, 0 when a lucky step overspent them.
 */
#include <SDL2/SDL_keycode.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#include "core/ai_contact.h"
#include "core/ai_king.h"
#include "core/ai_popup.h"
#include "core/assets.h"
#include "core/colony_preview.h"
#include "core/colony_screen.h"
#include "core/colony_production.h"
#include "core/colony_yield.h"
#include "core/dos_buggy.h"
#include "core/dos_rng.h"
#include "core/europe.h"
#include "core/game_dialogs.h"
#include "core/game_loop.h"
#include "core/game_loop_internal.h"
#include "core/map.h"
#include "core/map_panel.h"
#include "core/new_game.h"
#include "core/pioneer_plan.h"
#include "core/reports_names.h"
#include "core/screen_geom.h"
#include "core/settings.h"
#include "core/units.h"
#include "core/window_log.h"
#include "core/colony_governor.h"
#include "platform/diagnostics.h"
#include "platform/platform.h"

/* ===== Input platform ===== */

enum { E_MOVE, E_DOWN, E_UP, E_KEY_DOWN, E_KEY_UP, E_TEXT };

typedef struct {
  uint32_t frame;
  int type;
  int x, y;
  int button; /* 1 left, 3 right */
  int32_t keycode;
  unsigned mod;
  char ch;
} Ev;

struct ColonizePlatform {
  Ev* evs;
  size_t count, cap, next;
  uint32_t frame;  /* frame the next poll serves */
  uint32_t now_ms;
  int mouse_x, mouse_y;
  bool left_down, right_down;
  unsigned mod;
  bool outer_on;
  ColonizePalette outer;
  int outer_x, outer_y, outer_w, outer_h;
};

/* Movement points left, in thirds. A step into terrain that costs more than is left
 * can still succeed (FUN_465b gate) and drive the counter below 0; that is "none left". */
#define MP_LEFT(u) ((u)->moves > 0 ? (u)->moves : 0)

static ColonizePlatform g_p;
static uint32_t g_at; /* frame the next scheduled event lands on */

static void ev(int type, int x, int y, int button, int32_t keycode, unsigned mod, char ch) {
  if (g_p.count == g_p.cap) {
    g_p.cap = g_p.cap ? g_p.cap * 2 : 256;
    g_p.evs = realloc(g_p.evs, g_p.cap * sizeof(Ev));
  }
  g_p.evs[g_p.count++] = (Ev){g_at, type, x, y, button, keycode, mod, ch};
}

static int g_update_polls; /* polls inside the current game_update */
static void tap(int32_t code, int m, char text);
static ColonizeGameState* g_game;
static char g_nested_pick[256]; /* `nestedpick TEXT`: row a nested choice popup takes */
static bool g_skip_keys; /* a failed `activate`: drop `key` until activate / status / sync */
static int g_key_unit = -1; /* unit the last `activate` selected: map keys are meant for it */

static void print_new_log(void);
static bool print_list_choices(void);

/* `nestedpick TEXT[|TEXT..]`: first row of the popup containing one of the TEXTs, -1 none. */
static int nested_pick_row(const AiPopupState* pop) {
  int want = -1;
  for (int i = 0; g_nested_pick[0] && pop && pop->open && want < 0 && i < pop->current.choice_count; ++i) {
    for (const char* t = g_nested_pick; *t && want < 0; t += strcspn(t, "|"), t += *t == '|') {
      const size_t n = strcspn(t, "|");
      for (const char* c = pop->current.choices[i]; n && *c && want < 0; ++c) {
        want = strncmp(c, t, n) == 0 ? i : -1;
      }
    }
  }
  return want;
}

/* `nestedpick` argument: the whole rest of the line, trimmed; empty = off. Kept until
 * the next `nestedpick`. */
static void set_nested_pick(const char* text) {
  text = text ? text + strspn(text, " \t") : "";
  snprintf(g_nested_pick, sizeof(g_nested_pick), "%s", text);
  size_t n = strcspn(g_nested_pick, "\r\n");
  while (n > 0 && (g_nested_pick[n - 1] == ' ' || g_nested_pick[n - 1] == '\t')) {
    --n;
  }
  g_nested_pick[n] = '\0';
  printf("NESTEDPICK %s\n", g_nested_pick[0] ? g_nested_pick : "(off)");
}

/* Nested choice popup: print it, then read stdin until `choose N` (row N). */
static int nested_choose_from_stdin(const AiPopupState* pop) {
  print_new_log();
  printf("NESTED CHOICES:");
  for (int i = 0; i < pop->current.choice_count; ++i) {
    printf(" [%d] %s", i, pop->current.choices[i]);
  }
  printf(" (sel %d): answer with choose N\n", pop->selection);
  fflush(stdout);
  char line[1024];
  while (fgets(line, sizeof(line), stdin)) {
    int n = -1;
    char tag[256];
    if (sscanf(line, "choose %d", &n) == 1 && n >= 0 && n < pop->current.choice_count) {
      return n;
    }
    if (sscanf(line, "sync %255s", tag) == 1) {
      printf("@@ %s\n", tag);
    } else if (strncmp(line, "nestedpick", 10) == 0 && (line[10] == ' ' || line[10] == '\n' || !line[10])) {
      set_nested_pick(line + 10); /* may answer this very popup */
      if (nested_pick_row(pop) >= 0) {
        fflush(stdout);
        return nested_pick_row(pop);
      }
    } else if (strncmp(line, "status", 6) == 0) {
      /* C16: a later `status` hid the question; repeat it. */
      printf("NESTED CHOICES:");
      for (int i = 0; i < pop->current.choice_count; ++i) {
        printf(" [%d] %s", i, pop->current.choices[i]);
      }
      printf(" (sel %d): answer with choose N\n", pop->selection);
    } else if (line[0] != '\n' && line[0] != '#') {
      line[strcspn(line, "\r\n")] = '\0';
      printf("ERR nested choice popup open, \"%s\" dropped: answer with choose N\n", line);
    }
    fflush(stdout);
  }
  return pop->selection; /* stdin closed: keep the highlighted row */
}

bool platform_poll_input(ColonizePlatform* p, ColonizeInputState* out) {
  /* A nested modal loop inside one game_update (Combat Analysis, combat
   * popup pump) cannot see later stdin commands: after 300 idle polls it
   * gets a Return, as a player would press. */
  if (++g_update_polls > 300 && p->next >= p->count) {
    g_update_polls = 0;
    g_at = p->frame;
    const AiPopupState* pop = g_game ? &g_game->ai_popups : NULL;
    int want = nested_pick_row(pop);
    /* A colony EOT message ("Continue turn." / "Zoom to colony.") inside the loop takes
     * Continue, as `auto` answers it on the main loop (campaign 11: it blocked every
     * later command until `choose 0`). */
    if (want < 0 && pop && pop->open && pop->current.tag == AI_POPUP_TAG_COLONY_EVENT) {
      want = 0;
    }
    /* The row read from stdin is kept until the Return: each poll taps one arrow, and
     * re-asking stdin after the first arrow made `choose 2` move the highlight one row
     * per command (c13 D17, c14: three `choose 2` to take the privateer's prize). */
    static int s_stdin_want = -1;
    if (want < 0 && s_stdin_want >= 0 && pop && pop->open && s_stdin_want < pop->current.choice_count) {
      want = s_stdin_want;
    }
    if (want < 0 && pop && pop->open && pop->current.choice_count > 0) {
      /* A choice popup (AI demand, treaty, alliance) must not take a blind Return:
       * its highlighted row is often the provocative one (playtest C10: "We laugh at
       * your puny threats" started a war). Block on stdin for `choose N`; `sync`
       * still releases the client, anything else is dropped with an ERR. */
      want = s_stdin_want = nested_choose_from_stdin(pop);
    }
    if (want >= 0 && pop->selection != want) {
      tap(pop->selection < want ? SDLK_DOWN : SDLK_UP, -1, 0);
    } else {
      s_stdin_want = -1;
      tap(SDLK_RETURN, -1, 0);
      /* c18: a nested message (@SNEAK / @DECLAREWAR) used to vanish with no text. */
      printf("NESTED: Return pressed in a modal loop%s%s | %s\n", want >= 0 ? " on " : "",
             want >= 0 ? pop->current.choices[want] : "",
             /* C22: a closed popup keeps its last body (a stale mercenary offer echoed at a combat). */
             pop && pop->open ? pop->current.body : "(no popup open)");
    }
  }
  out->text_input_len = 0;
  out->text_input[0] = '\0';
  const uint32_t f = p->frame++;
  p->now_ms += 16;
  for (; p->next < p->count && p->evs[p->next].frame <= f; ++p->next) {
    const Ev* e = &p->evs[p->next];
    switch (e->type) {
      case E_MOVE:
        p->mouse_x = e->x;
        p->mouse_y = e->y;
        break;
      case E_DOWN:
      case E_UP: {
        const bool down = e->type == E_DOWN;
        p->mouse_x = e->x;
        p->mouse_y = e->y;
        if (e->button == 1) {
          p->left_down = down;
          *(down ? &out->mouse_left_clicked : &out->mouse_left_released) = true;
        } else {
          p->right_down = down;
          *(down ? &out->mouse_right_clicked : &out->mouse_right_released) = true;
        }
        break;
      }
      case E_KEY_DOWN: {
        const ColonizeKey k = platform_key_from_sdl(e->keycode);
        if (k != COLONIZE_KEY_NONE) {
          out->last_key = k;
        }
        p->mod = e->mod;
        break;
      }
      case E_KEY_UP:
        p->mod = e->mod;
        break;
      case E_TEXT:
        if (out->text_input_len + 1 < COLONIZE_TEXT_INPUT_MAX) {
          out->text_input[out->text_input_len++] = e->ch;
          out->text_input[out->text_input_len] = '\0';
        }
        break;
      default:
        break;
    }
  }
  out->mouse_x = p->mouse_x;
  out->mouse_y = p->mouse_y;
  out->mouse_left_down = p->left_down;
  out->mouse_right_down = p->right_down;
  out->alt_held = (p->mod & KMOD_ALT) != 0;
  out->shift_held = (p->mod & KMOD_SHIFT) != 0;
  out->ctrl_held = (p->mod & KMOD_CTRL) != 0;
  return true;
}

bool platform_present(ColonizePlatform* p, const ColonizeFramebuffer8* fb, const ColonizePalette* pal) {
  (void)p;
  (void)fb;
  (void)pal;
  return true;
}

void platform_set_outer_palette(ColonizePlatform* p, const ColonizePalette* outer, int x, int y, int w, int h) {
  p->outer_on = outer != NULL;
  if (outer) {
    p->outer = *outer;
    p->outer_x = x;
    p->outer_y = y;
    p->outer_w = w;
    p->outer_h = h;
  }
}

/* ===== Commands ===== */

static int32_t keycode(const char* name) {
  static const struct { const char* n; int32_t k; } t[] = {
    {"Return", SDLK_RETURN}, {"Escape", SDLK_ESCAPE}, {"space", SDLK_SPACE},
    {"Backspace", SDLK_BACKSPACE}, {"Tab", SDLK_TAB}, {"Delete", SDLK_DELETE},
    {"Up", SDLK_UP}, {"Down", SDLK_DOWN}, {"Left", SDLK_LEFT}, {"Right", SDLK_RIGHT},
    {"KP_1", SDLK_KP_1}, {"KP_2", SDLK_KP_2}, {"KP_3", SDLK_KP_3}, {"KP_4", SDLK_KP_4},
    {"KP_5", SDLK_KP_5}, {"KP_6", SDLK_KP_6}, {"KP_7", SDLK_KP_7}, {"KP_8", SDLK_KP_8},
    {"KP_9", SDLK_KP_9}, {"KP_Enter", SDLK_KP_ENTER}, {"Home", SDLK_HOME}, {"End", SDLK_END},
    {"F1", SDLK_F1}, {"F2", SDLK_F2}, {"F3", SDLK_F3}, {"F4", SDLK_F4}, {"F5", SDLK_F5},
    {"F6", SDLK_F6}, {"F7", SDLK_F7}, {"F8", SDLK_F8}, {"F9", SDLK_F9}, {"F10", SDLK_F10},
  };
  for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); ++i) {
    if (strcmp(name, t[i].n) == 0) {
      return t[i].k;
    }
  }
  if (strlen(name) == 1 && (unsigned char)name[0] > 32 && (unsigned char)name[0] < 127) {
    return (int32_t)(name[0] >= 'A' && name[0] <= 'Z' ? name[0] - 'A' + 'a' : name[0]);
  }
  return -1;
}

static const struct { const char* n; int32_t k; unsigned bit; } k_mods[] = {
  {"shift", SDLK_LSHIFT, KMOD_LSHIFT}, {"ctrl", SDLK_LCTRL, KMOD_LCTRL}, {"alt", SDLK_LALT, KMOD_LALT},
};

static int mod_index(const char* s) {
  for (int i = 0; s && i < 3; ++i) {
    if (strcmp(s, k_mods[i].n) == 0) {
      return i;
    }
  }
  return -1;
}

static void mod_down(int m) {
  if (m >= 0) {
    ev(E_KEY_DOWN, 0, 0, 0, k_mods[m].k, k_mods[m].bit, 0);
    g_at++;
  }
}

static void mod_up(int m) {
  if (m >= 0) {
    ev(E_KEY_UP, 0, 0, 0, k_mods[m].k, 0, 0);
    g_at++;
  }
}

static void tap(int32_t code, int m, char text) {
  const unsigned bit = m >= 0 ? k_mods[m].bit : 0;
  mod_down(m);
  ev(E_KEY_DOWN, 0, 0, 0, code, bit, 0);
  if (text) {
    ev(E_TEXT, 0, 0, 0, 0, 0, text);
  }
  g_at += 3;
  ev(E_KEY_UP, 0, 0, 0, code, bit, 0);
  g_at++;
  mod_up(m);
}

static void press(int x, int y, int button, int m) {
  mod_down(m);
  ev(E_MOVE, x, y, 0, 0, 0, 0);
  g_at++;
  ev(E_DOWN, x, y, button, 0, 0, 0);
  g_at += 3;
  ev(E_UP, x, y, button, 0, 0, 0);
  g_at++;
  mod_up(m);
}

static ColonizeFramebuffer8 g_fb;
static ColonizePalette g_pal;
static char g_dir[512];
static unsigned g_log_seen;

static const char* off_map_reason(const ColonizeGameState* g) {
  return g->in_menu          ? "title menu"
       : g->in_colony        ? "colony screen"
       : g->in_europe        ? "Europe screen"
       : g->in_pedia         ? "Colonizopedia"
       : g->in_report        ? "report screen"
       : g->in_debug_atlas   ? "debug atlas"
       : game_modal_open(g)  ? "modal open"
       : ai_popup_busy(&g->ai_popups) ? "popup open or queued"
       : game_turn_busy(g)   ? "turn in progress"
                             : NULL;
}

/* A human unit still walking a goto this turn (the map looks idle between
 * its steps). */
static bool goto_pending(void) {
  const ColonizeUnit* sel =
    g_game->units.selected_id >= 0 ? units_get_const(&g_game->units, g_game->units.selected_id) : NULL;
  /* Go To and Trade Route both pace one tile per goto_step_ms (campaign 13
   * D15: a trade-route wagon selected ahead of a Go To galleon made `auto`
   * stop as "map idle" every ~20 frames, so the galleon looked stalled). */
  if (sel && !units_orders_follow_goto(sel->orders)) {
    return false; /* the selected unit waits for orders first */
  }
  for (int i = 0; i < g_game->units.slot_end; ++i) {
    const ColonizeUnit* u = &g_game->units.units[i];
    if (u->active && u->nation_id == g_game->human_nation && units_orders_follow_goto(u->orders) &&
        u->moves > 0 &&
        u->aboard_ship_id < 0) {
      return true;
    }
  }
  return false;
}

static bool run_frame(void) {
  ColonizeInputState input = {0};
  const uint32_t before = g_p.now_ms;
  g_update_polls = 0;
  platform_poll_input(&g_p, &input);
  if (!game_update(g_game, &input, g_p.now_ms - before)) {
    return false;
  }
  game_render(g_game, &g_fb, &g_pal);
  return true;
}

/* Runs frames until every scheduled event has been served, plus `extra`. */
static bool flush_frames(int extra) {
  while (g_p.next < g_p.count || g_p.frame < g_at) {
    if (!run_frame()) {
      return false;
    }
  }
  for (int i = 0; i < extra; ++i) {
    if (!run_frame()) {
      return false;
    }
  }
  g_at = g_p.frame;
  return true;
}

static void print_new_log(void) {
  const unsigned total = window_log_total();
  unsigned n = total - g_log_seen;
  if (n > (unsigned)window_log_count()) {
    printf("LOG: (%u older lines lost)\n", n - (unsigned)window_log_count());
    n = (unsigned)window_log_count();
  }
  for (int age = (int)n - 1; age >= 0; --age) {
    printf("LOG: %s\n", window_log_line(age));
  }
  g_log_seen = total;
  /* C19-T4: Automate's "Nothing left to explore" and the like only reach the status bar
   * (a popup's text lands there too: skip it when LOG lines were just printed). */
  static char bar[sizeof(g_game->status)], dos_bar[sizeof(g_game->map_menu.message)];
  const char* now = game_status_text(g_game);
  if (strcmp(bar, now) != 0) {
    snprintf(bar, sizeof(bar), "%s", now);
    if (n == 0 && bar[0] && strncmp(bar, "Turn ", 5) != 0) { /* not the idle "Turn N Cursor X,Y" line */
      printf("STATUSBAR: %s\n", bar);
    }
  }
  if (strcmp(dos_bar, g_game->map_menu.message) != 0) { /* DOS top-strip line (Custom House sales) */
    snprintf(dos_bar, sizeof(dos_bar), "%s", g_game->map_menu.message);
    if (n == 0 && dos_bar[0]) {
      printf("STATUSBAR: %s\n", dos_bar);
    }
  }
  /* Choice rows once per popup opening, not after every command. */
  static char shown[AI_POPUP_BODY_LEN + 8];
  const AiPopupState* pop = &g_game->ai_popups;
  if (!pop->open) {
    shown[0] = '\0';
  } else if (pop->current.choice_count > 0 && strcmp(shown, pop->current.body) != 0) {
    snprintf(shown, sizeof(shown), "%s", pop->current.body);
    printf("CHOICES:");
    for (int i = 0; i < pop->current.choice_count; ++i) {
      printf(" [%d] %s", i, pop->current.choices[i]);
    }
    printf(" (sel %d)", pop->selection);
    if (pop->current.tag == AI_POPUP_TAG_FORTIFY_TREATY) {
      /* C22-T13: the bare Cancel/Break Treaty rows never said who asked. */
      const ColonizeUnit* fu = units_get(&g_game->units, pop->current.nation_a);
      printf(" -- unit %d fortifying at (%d,%d) next to treaty partner %d's colony", pop->current.nation_a,
             fu ? fu->x : -1, fu ? fu->y : -1, pop->current.nation_b);
    }
    printf("\n");
  }
  static bool list_shown;
  if (!g_game->cheat_list.open && !(g_game->in_europe && g_game->europe.menu != EUROPE_MENU_NONE)) {
    list_shown = false;
  } else if (!list_shown && !pop->open) {
    list_shown = print_list_choices();
  }
}

static void write_shot(const char* name) {
  char path[700];
  snprintf(path, sizeof(path), "%s/shots/%s.ppm", g_dir, name);
  FILE* f = fopen(path, "wb");
  if (!f) {
    printf("ERR cannot write %s\n", path);
    return;
  }
  fprintf(f, "P6\n%d %d\n255\n", g_fb.width, g_fb.height);
  const ColonizePlatform* p = &g_p;
  for (int i = 0; i < g_fb.width * g_fb.height; ++i) {
    const int x = i % g_fb.width;
    const int y = i / g_fb.width;
    const bool outer = p->outer_on &&
      (x < p->outer_x || x >= p->outer_x + p->outer_w || y < p->outer_y || y >= p->outer_y + p->outer_h);
    fwrite((outer ? &p->outer : &g_pal)->rgb[g_fb.pixels[i]], 1, 3, f);
  }
  fclose(f);
  printf("SHOT %s\n", path);
}

static const char* unit_name(const ColonizeUnit* u) {
  return u->type_index >= 0 && u->type_index < COLONIZE_UNIT_TYPES_MAX ? g_game->units.types[u->type_index].name : "?";
}

static void print_status(void) {
  ColonizeGameState* g = g_game;
  int cols = 0, rows = 0, vx = 0, vy = 0;
  game_map_zoom_view_size(g->map_zoom, &cols, &rows);
  map_panel_clamp_view_origin((int)g->world_map.width, (int)g->world_map.height, g->map_view_x, g->map_view_y,
                              cols, rows, &vx, &vy);
  const char* why = off_map_reason(g);
  printf("STATUS turn %u year %u%s; %s; screen: %s (%s); popup tag %d\n", (unsigned)g->turn_number,
         (unsigned)g->game_year, g->game_autumn ? " autumn" : "", game_status_text(g), why ? why : "main map",
         g->log_screen, game_ai_popup_tag(g));
  if (!g->in_menu && g->human_nation >= 0 && g->human_nation < 4) {
    printf("STATUS gold %u; view origin (%d,%d) %dx%d tiles of %dpx, y0 %d; cursor (%d,%d)\n",
           (unsigned)europe_nation_gold(&g->europe, &g->col1, g->human_nation), vx, vy, cols, rows,
           game_map_zoom_tile_px(g->map_zoom), MAP_VIEW_ORIGIN_Y, g->map_cursor_x, g->map_cursor_y);
  }
  /* New-game wizard (campaign 14 D1: every step read "main map (new game)"): the step,
   * its rows and the highlighted one; `choose N` picks a row, Return confirms the rest. */
  const NewGameWizard* ng = &g->new_game;
  if (new_game_active(ng)) {
    static const char* const k_phase[] = {"idle", "map choice", "map file", "customize", "difficulty",
                                           "nation", "leader name", "nation lore", "nation lore",
                                           "hot-seat powers", "king", "sailing", "starting"};
    const int ph = (int)ng->phase;
    printf("STATUS new game: %s", ph >= 0 && ph < (int)(sizeof(k_phase) / sizeof(k_phase[0])) ? k_phase[ph] : "?");
    if (ng->phase == NEW_GAME_PHASE_LEADER_NAME) {
      printf(" \"%s\" (`type` edits, Return accepts)", ng->leader_name);
    } else if (ng->option_count <= 0 || ng->phase == NEW_GAME_PHASE_MULTI) {
      printf(" (Return continues)");
    }
    printf("\n");
    if (ng->option_count > 0 && ng->phase >= NEW_GAME_PHASE_AMERICA_CHOICE && ng->phase <= NEW_GAME_PHASE_NATION &&
        ng->phase != NEW_GAME_PHASE_CUSTOMIZE) {
      printf("CHOICES (new game):");
      for (int i = 0; i < ng->option_count; ++i) {
        printf(" [%d] %s", i, ng->options[i]);
      }
      printf(" (sel %d)\n", ng->selection);
    }
  }
  /* Popups waiting behind a screen (Europe, colony) block `sail` and keys, but show
   * nothing: name them. */
  if (g->ai_popups.open && g->ai_popups.current.choice_count == 0) {
    printf("STATUS message popup %d (Return closes): %s\n", game_ai_popup_tag(g), g->ai_popups.current.body);
  }
  for (int i = 0; !g->ai_popups.open && i < g->ai_popups.queue_count; ++i) {
    printf("STATUS queued popup %d: %s\n", (int)g->ai_popups.queue[i].tag, g->ai_popups.queue[i].body);
  }
  /* An open pull-down showed only as "modal open" (C19: Alt+T looked dead). */
  if (g->map_menu.open_index >= 0 && g->map_menu.open_index < g->map_menu.menu_count) {
    const MapMenuPulldown* pd = &g->map_menu.menus[g->map_menu.open_index];
    printf("STATUS menu open: %s:", pd->title);
    for (int i = 0; i < pd->item_count; ++i) {
      if (pd->items[i].visible && !pd->items[i].separator) {
        printf(" [%s%s]", pd->items[i].label, pd->items[i].enabled ? "" : " (greyed)");
      }
    }
    printf(" (click a row; key Escape closes)\n");
  }
  if (g->ai_popups.has_result) {
    printf("STATUS popup result pending (tag %d)\n", (int)g->ai_popups.result_tag);
  }
  const ColonizeUnit* sel = g->units.selected_id >= 0 ? units_get_const(&g->units, g->units.selected_id) : NULL;
  if (sel) {
    printf("STATUS selected unit %d %s at (%d,%d) moves %d orders %d\n", sel->id, unit_name(sel), sel->x, sel->y,
           MP_LEFT(sel), sel->orders);
  }
}

static void print_units(void) {
  for (int i = 0; i < g_game->units.slot_end; ++i) {
    const ColonizeUnit* u = &g_game->units.units[i];
    if (u->nation_id != g_game->human_nation || (!u->active && u->type_index == 0 && u->x == 0)) {
      continue;
    }
    if (!u->active) {
      continue; /* dead / freed slots printed as "(inactive) UNIT -1 ?" noise (campaign 13 D2) */
    }
    printf("UNIT %d %s at (%d,%d) moves %d orders %d prof %d", u->id, unit_name(u), u->x, u->y, MP_LEFT(u),
           u->orders, u->profession);
    if (u->aboard_ship_id >= 0) {
      printf(" aboard %d", u->aboard_ship_id);
    }
    if (u->orders == UNITS_ORDER_GOTO) {
      printf(" goto %d,%d", u->goto_x, u->goto_y);
    }
    if (u->automated) {
      printf(" automated"); /* ORDERS Automate (pioneer plan / scout / ship explore): orders 0 is not idle */
    }
    if (u->col1_flags15 & 0x80u) {
      printf(" damaged");
    }
    /* units_founder_loot drops the +0x3159 residue byte a non-Pioneer keeps
     * (playtest C3-B2: a colonist reloaded as "tools 100"). */
    int tools = 0, muskets = 0, horses = 0;
    units_founder_loot(&g_game->units, u->id, &tools, &muskets, &horses);
    if (tools || muskets || horses) {
      printf(" tools %d muskets %d horses %d", tools, muskets, horses);
    }
    for (int h = 0; h < COLONIZE_UNIT_CARGO_MAX; ++h) {
      if (u->hold_goods_amount[h] > 0) {
        printf(" hold[%d] %d x%d", h, u->hold_goods_type[h], u->hold_goods_amount[h]);
      }
    }
    printf("\n");
  }
}

/* Every unit (any nation) within `r` tiles of (cx,cy). */
static void print_near(int cx, int cy, int r) {
  for (int i = 0; i < g_game->units.slot_end; ++i) {
    const ColonizeUnit* u = &g_game->units.units[i];
    if (!u->active || u->x < cx - r || u->x > cx + r || u->y < cy - r || u->y > cy + r) {
      continue;
    }
    /* Cargo tons aboard: a privateer hunt wants loaded ships (an empty one only sinks). */
    int cargo = 0;
    for (int h = 0; h < COLONIZE_UNIT_CARGO_MAX; ++h) {
      cargo += u->hold_goods_amount[h];
    }
    /* damaged: a hurt gun that attacks and loses is destroyed (campaign 15 lost 8 at Havana). */
    printf("NEAR %d %s nation %d at (%d,%d) moves %d orders %d%s%s", u->id, unit_name(u), u->nation_id, u->x,
           u->y, MP_LEFT(u), u->orders, u->aboard_ship_id >= 0 ? " aboard" : "",
           (u->col1_flags15 & 0x80u) ? " damaged" : "");
    printf(cargo > 0 ? " cargo %d\n" : "\n", cargo);
  }
}

static void print_europe_ships(const char* what, const EuropeHarborShip* ships, int n) {
  for (int i = 0; i < n; ++i) {
    const EuropeHarborShip* sh = &ships[i];
    printf("EUROPE %s %s turns_left %d passengers", what, sh->name, sh->turns_left);
    for (int c = 0; c < sh->cargo_count; ++c) {
      printf(" prof%d", sh->cargo_professions[c]);
    }
    for (int h = 0; h < EUROPE_SHIP_CARGO_MAX; ++h) {
      if (sh->hold_goods_amount[h] > 0) {
        printf(" hold %d x%d", sh->hold_goods_type[h], sh->hold_goods_amount[h]);
      }
    }
    printf("\n");
  }
}

static void print_europe(void) {
  const EuropeScreen* eu = &g_game->europe;
  print_europe_ships("harbor", eu->harbor, eu->harbor_ships);
  print_europe_ships("to-new-world", eu->bound, eu->bound_ships);
  print_europe_ships("to-europe", eu->expected, eu->expected_ships);
  for (int i = 0; i < eu->dock_count; ++i) {
    if (eu->dock[i].present) {
      printf("EUROPE dock %s prof %d%s\n", eu->dock[i].name, eu->dock[i].profession,
             eu->dock[i].sentry ? " (boards next ship)" : "");
    }
  }
}

/* `europe`: what the Recruit / Train / Purchase lists and the market show,
 * with the row numbers `recruit` / `train` / `purchase` take. */
static void print_europe_screen(bool full) {
  const EuropeScreen* eu = &g_game->europe;
  printf("EUROPE gold %u tax %d%% crosses %d/%d\n", (unsigned)europe_nation_gold(eu, &g_game->col1, g_game->human_nation),
         eu->tax_percent, eu->current_crosses, eu->needed_crosses);
  for (int i = 0; full && i < EUROPE_POOL_SIZE; ++i) {
    printf("RECRUIT %d %s %d$%s\n", i + 1, eu->pool[i].name, eu->recruit_passage,
           europe_recruit_affordable(eu) ? "" : " (cannot afford)");
  }
  for (int i = 0; full && i < eu->train_count; ++i) {
    printf("TRAIN %d %s %d$\n", i + 1, eu->train[i].expert_name, eu->train[i].cost);
  }
  for (int i = 0; full && i < eu->purchase_count; ++i) {
    printf("PURCHASE %d %s %d$\n", i + 1, eu->purchase[i].name, europe_purchase_cost(eu, i));
  }
  for (int i = 0; full && i < eu->cargo_count; ++i) {
    printf("MARKET %d %s sell %d buy %d%s\n", i, eu->cargo[i].name, europe_sell_price(eu, i),
           europe_buy_price(eu, i), (g_game->col1.nation[g_game->human_nation].boycott_bitmap >> i) & 1 ? " BOYCOTT" : "");
  }
  for (int i = 0; i < eu->harbor_ships; ++i) {
    printf("HARBOR %d %s", i, eu->harbor[i].name);
    for (int h = 0; h < EUROPE_SHIP_CARGO_MAX; ++h) {
      if (eu->harbor[i].hold_goods_amount[h] > 0) {
        printf(" hold %d x%d", eu->harbor[i].hold_goods_type[h], eu->harbor[i].hold_goods_amount[h]);
      }
    }
    if (eu->harbor[i].damaged) {
      /* C17: the counter counts UP to the hull's defense (europe_harbor.c raw 58340-58350). */
      const ColonizeUnitType* ty = units_type(&g_game->units, europe_ship_type_index(&g_game->units, &eu->harbor[i]));
      printf(" damaged (repair %d/%d turns)", eu->harbor[i].repair_counter, ty ? ty->defense : 0);
    }
    printf("\n");
  }
}

/* Recruit / Train / Purchase row ROW (1-based) through the list menu's own
 * confirm, as Up/Down + Return on it would; a purchase answers @REALLYBUY Yes. */
static bool europe_menu_pick(EuropeMenu menu, int row) {
  EuropeScreen* eu = &g_game->europe;
  europe_menu_open(eu, menu);
  eu->menu_selection = row;
  bool ok = game_europe_menu_confirm(g_game);
  if (ok && eu->purchase_confirming) {
    eu->menu_selection = 0; /* @REALLYBUY row 0 = Yes */
    ok = game_europe_menu_confirm(g_game);
  }
  if (eu->menu != EUROPE_MENU_NONE) {
    europe_menu_close(eu); /* greyed row: the menu stays up in game */
    ok = false;
  }
  return ok;
}

static void print_colonies(void) {
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &g_game->colonies.colonies[i];
    if (!c->active) {
      continue;
    }
    printf("COLONY %d %s nation %d at (%d,%d) pop %d\n", i, c->name, c->nation_id, c->x, c->y, c->population);
    if (c->nation_id != g_game->human_nation) {
      continue;
    }
    /* Human colonies: build, stock, this turn's production preview, roster. */
    const ColonizeWorld w = game_world(g_game);
    ColonizeColonyPreview pv;
    colony_preview_compute_w(&w, c, &pv);
    const int b = c->building_in_production;
    printf("  build %s hammers %d | SoL %d%% | food %+d bells %d crosses %d hammers +%d | governor %d\n",
           b >= 0 && b < g_game->colonies.building_type_count ? g_game->colonies.building_types[b].name
           : b >= 0 ? "unit" : "-",
           c->hammers, colony_prod_sol_percent(&g_game->col1, c), pv.food_net, pv.bells, pv.crosses, pv.hammers, c->governor);
    for (int q = 0; q < c->build_queue_count; ++q) {
      printf("%s%d", q ? " " : "  queue ", c->build_queue[q]);
      printf(q + 1 == c->build_queue_count ? "\n" : "");
    }
    static const char* const k_cargo[COLONIZE_CARGO_COUNT] = {
      "food", "sugar", "tobacco", "cotton", "furs", "lumber", "ore", "silver",
      "horses", "rum", "cigars", "cloth", "coats", "tradegoods", "tools", "muskets"};
    printf("  stock");
    for (int k = 0; k < COLONIZE_CARGO_COUNT; ++k) {
      if (c->stock[k] || pv.goods[k]) {
        printf(" %s %d(%+d)", k_cargo[k], c->stock[k], k == COLONIZE_CARGO_FOOD ? pv.food_net : pv.goods[k]);
      }
    }
    printf("\n");
    for (int k = 0; k < c->colonist_count; ++k) {
      const ColonizeColonist* p = &c->colonists[k];
      int slot = -1;
      for (int s = 0; s < COLONIZE_COLONY_FIELD_TILES_MAX; ++s) {
        slot = c->tiles[s] == k ? s : slot;
      }
      printf("  colonist %d prof %d %s%s field_job %d slot %d\n", k, p->profession,
             p->building_type >= 0 ? "in " : "",
             p->building_type >= 0 && p->building_type < g_game->colonies.building_type_count
               ? g_game->colonies.building_types[p->building_type].name : "",
             p->field_job, slot);
    }
  }
}

/* `advise`: the RULES.md checks a small-model player forgets, as one checklist
 * (automated-playtests/RULES.md "advise"). WARN = fix this turn, TODO = plan,
 * GATE = declaration condition, WAR = an attack target. Port-only tool text. */
static bool unit_kind_is(const ColonizeUnit* u, ColonizeUnitKind k) {
  return units_type_kind(units_type(&g_game->units, u->type_index)) == k;
}

/* The founding-time flag the REF landing picker reads (ai_king_ref.c), not "any
 * adjacent water": a lake colony is not a REF target. */
static bool colony_coastal(const ColonizeColony* c) {
  return (c->colony_flags & COLONIZE_COLONY_FLAG_COASTAL) != 0;
}

static void print_advise(void) {
  ColonizeGameState* g = g_game;
  const int me = g->human_nation;
  const int diff = g->col1.head.difficulty;
  const bool declared = ai_king_independence_declared(&g->col1);
  /* The Crown holds the slot the succession merger emptied (head.crown_nation_id), not
   * always the fallback nation 1: campaign 13's REF was nation 2 and no WAR line printed. */
  const int crown = ai_king_crown_nation_col1(&g->col1, me);
  const ColonizeColonyPool* pool = &g->colonies;
  int n_cols = 0, dragoons = 0;
  for (int i = 0; i < g->units.slot_end; ++i) {
    const ColonizeUnit* u = &g->units.units[i];
    if (!u->active || u->nation_id != me) {
      continue;
    }
    dragoons += unit_kind_is(u, UNITS_KIND_DRAGOON) || unit_kind_is(u, UNITS_KIND_CONT_CAV);
    if (u->orders == 0 && u->moves > 0 && u->aboard_ship_id < 0 && !u->automated) {
      printf("ADVISE WARN unit %d %s at (%d,%d) has no orders (blocks endturn)\n", u->id, unit_name(u), u->x,
             u->y);
    }
  }
  const int ref_land = g->col1.head.expeditionary_force[0] + g->col1.head.expeditionary_force[1] +
                       g->col1.head.expeditionary_force[3];
  printf("ADVISE REF %d regulars %d cavalry %d artillery %d men-of-war (land %d)%s\n",
         g->col1.head.expeditionary_force[0], g->col1.head.expeditionary_force[1],
         g->col1.head.expeditionary_force[3], g->col1.head.expeditionary_force[2], ref_land,
         declared ? "; independence declared" : "");
  int guns_total = 0, horses = 0, muskets = 0;
  bool fortress_any = false, gate_cols = true, gate_coastal = true;
  for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
    const ColonizeColony* c = &pool->colonies[i];
    if (!c->active || c->nation_id != me) {
      continue;
    }
    ++n_cols;
    const ColonizeWorld w = game_world(g);
    ColonizeColonyPreview pv;
    colony_preview_compute_w(&w, c, &pv);
    const int sol = colony_prod_sol_percent(&g->col1, c);
    const bool coastal = colony_coastal(c);
    horses += c->stock[8];
    muskets += c->stock[15];
    if (pv.food_net < 0) {
      const int left = c->stock[0] / -pv.food_net;
      /* A stock that lasts 10+ turns is a plan item, not a fix-before-endturn. */
      printf("ADVISE %s colony %d %s: food %+d, stock %d: %s\n", left < 10 ? "WARN" : "TODO", i, c->name,
             pv.food_net, c->stock[0], left == 0 ? "a colonist starves this turn" : "move a worker onto food");
    }
    const bool docks = colonies_has_building_row(pool, c, COLONY_BUILDING_DOCKS);
    for (int k = 0; k < c->colonist_count; ++k) {
      if (c->colonists[k].building_type < 0 && c->colonists[k].field_job == COLONIZE_JOB_FISHERMAN && !docks) {
        printf("ADVISE WARN colony %d %s: colonist %d fishes with no Docks (0 food): build Docks (BID %d)\n",
               i, c->name, k, colonies_building_row(pool, COLONY_BUILDING_DOCKS));
      }
    }
    const int b = c->building_in_production;
    int need_h = 0, need_t = 0;
    if (b < 0) {
      printf("ADVISE WARN colony %d %s: nothing in production\n", i, c->name);
    } else if (b >= COLONIZE_UNIT_BUILD_ARTILLERY) {
      colonies_unit_build_info(b, NULL, &need_h, &need_t);
    } else if (b < pool->building_type_count) {
      if (c->has_building[b]) {
        printf("ADVISE WARN colony %d %s: %s already built and still selected: pick the next build\n", i,
               c->name, pool->building_types[b].name);
      }
      need_h = c->has_building[b] ? 0 : pool->building_types[b].hammers;
      need_t = c->has_building[b] ? 0 : pool->building_types[b].tools_cost;
    }
    if (b >= 0 && pv.hammers <= 0 && c->hammers < need_h) {
      printf("ADVISE WARN colony %d %s: hammers +0: put a colonist on lumber and one in the Carpenter's Shop\n",
             i, c->name);
    }
    if (b >= 0 && need_t > c->stock[14]) {
      printf("ADVISE %s colony %d %s: build needs %d tools, stock %d (%+d): buy or make tools\n",
             c->hammers + pv.hammers >= need_h ? "WARN" : "TODO", i, c->name, need_t, c->stock[14],
             pv.goods[14]);
    }
    const int tories = (c->colonist_count * (100 - sol) + 50) / 100;
    if (tories >= 10 - diff) {
      printf("ADVISE WARN colony %d %s: Tory penalty on (%d Tories >= %d): more bells or fewer colonists\n", i,
             c->name, tories, 10 - diff);
    }
    int guns = 0, armed = 0;
    for (int u = 0; u < g->units.slot_end; ++u) {
      const ColonizeUnit* x = &g->units.units[u];
      if (x->active && x->nation_id == me && x->x == c->x && x->y == c->y && x->aboard_ship_id < 0) {
        guns += unit_kind_is(x, UNITS_KIND_ARTILLERY);
        const ColonizeUnitType* ty = units_type(&g->units, x->type_index);
        armed += ty && ty->attack > 0 && !units_is_sea(&g->units, x->id);
      }
    }
    guns_total += guns;
    const bool fortress = colonies_has_building_row(pool, c, COLONY_BUILDING_FORTRESS);
    const bool fort = fortress || colonies_has_building_row(pool, c, COLONY_BUILDING_FORT);
    fortress_any |= fortress;
    if (!declared && (armed == 0 || sol < 50)) {
      printf("ADVISE TODO colony %d %s: SoL %d%%, %d armed: the gate wants SoL 50%%+ and an armed unit\n", i,
             c->name, sol, armed);
    }
    gate_cols &= armed > 0 && sol >= 50;
    if (coastal) {
      gate_coastal &= fort || colonies_has_building_row(pool, c, COLONY_BUILDING_STOCKADE);
      int score = c->colonist_count * (125 - sol) - 75 * armed;
      score = score < 100 - sol ? 100 - sol : score;
      printf("ADVISE colony %d %s coastal: SoL %d%%, %s, %d artillery, %d armed, REF target score %d\n", i,
             c->name, sol, fortress ? "Fortress" : fort ? "Fort" : "no Fort", guns, armed, score);
    }
    if (declared) {
      for (int u = 0; u < g->units.slot_end; ++u) {
        const ColonizeUnit* x = &g->units.units[u];
        if (x->active && x->nation_id == crown && x->aboard_ship_id < 0 && !units_is_sea(&g->units, x->id) &&
            abs(x->x - c->x) <= 2 && abs(x->y - c->y) <= 2) {
          printf("ADVISE WAR crown %d %s at (%d,%d) moves %d near %s%s\n", x->id, unit_name(x), x->x, x->y,
                 x->moves, c->name, x->moves == 0 ? ": landed this turn, attack it now" : "");
        }
      }
    }
  }
  if (n_cols == 0) {
    return;
  }
  const int year = g->game_year;
  if (!declared && year >= 1530 && n_cols < 2) {
    printf("ADVISE TODO %d colony in %d: found a second one (campaign 1 won with 2)\n", n_cols, year);
  }
  const unsigned gold = europe_nation_gold(&g->europe, &g->col1, me);
  if (!declared && gold >= 1500) {
    printf("ADVISE TODO gold %u idle: buy artillery, tools or colonists in Europe\n", gold);
  }
  if (declared) {
    return;
  }
  /* Gate (RULES.md "Before declaring"): guns + mounted >= 0.55 x REF land, each
   * >= 0.25. Calibrated on the user's Viceroy win (port_saves/campaign8: 56 guns +
   * 53 dragoons vs 198, every colony armed at SoL 59%+, 4 Fortresses, Stockade+
   * elsewhere); campaign 1 (19 + 9 vs 23) passes too. */
  const int need_army = (ref_land * 55 + 99) / 100;
  const int need_each = (ref_land * 25 + 99) / 100;
  const bool g1 = guns_total + dragoons >= need_army, g2 = guns_total >= need_each;
  const bool g3 = dragoons >= need_each, g4 = fortress_any, g5 = gate_cols && gate_coastal;
  const bool g6 = horses >= 100 && muskets >= 50;
  printf("ADVISE GATE artillery + dragoons %d / %d (0.55 x REF land) %s\n", guns_total + dragoons, need_army,
         g1 ? "MET" : "NOT MET");
  printf("ADVISE GATE artillery %d / %d (0.25 x REF land) %s\n", guns_total, need_each, g2 ? "MET" : "NOT MET");
  printf("ADVISE GATE dragoons %d / %d (0.25 x REF land) %s\n", dragoons, need_each, g3 ? "MET" : "NOT MET");
  printf("ADVISE GATE a Fortress %s; every colony armed and SoL 50%%+, every coastal colony Stockade+ %s\n",
         g4 ? "MET" : "NOT MET", g5 ? "MET" : "NOT MET");
  printf("ADVISE GATE spare horses %d and muskets %d in stock (100 / 50) %s\n", horses, muskets,
         g6 ? "MET" : "NOT MET");
  if (g1 && g2 && g3 && g4 && g5 && g6) {
    printf("ADVISE GATE ALL MET: declare now, the REF only grows\n");
  } else if (g->turn_number >= 480) {
    printf("ADVISE WARN turn %u: the game ends in 1800 unless declared (declare by turn 507)\n",
           (unsigned)g->turn_number);
  }
}

/* ASCII map around the cursor, two chars a tile: terrain (lower case, upper
 * case = forested; ~ ocean, = high seas, a arctic, blank = unexplored) then
 * an overlay (@ cursor, C colony, V village/other city, u unit, ? rumour,
 * # mountain, n hill, r river, . nothing). */
static void print_map(int radius, int cx, int cy) {
  const ColonizeWorldMap* m = &g_game->world_map;
  printf("MAP x %d..%d (cols), y %d..%d (rows)\n", cx - radius, cx + radius, cy - radius, cy + radius);
  printf("MAP     ");
  for (int x = cx - radius; x <= cx + radius; ++x) {
    printf("%2d", ((x % 100) + 100) % 100);
  }
  printf("\n");
  for (int y = cy - radius; y <= cy + radius; ++y) {
    printf("MAP %3d ", y);
    for (int x = cx - radius; x <= cx + radius; ++x) {
      if (x < 0 || y < 0 || x >= m->width || y >= m->height ||
          !map_tile_seen_by(m, x, y, g_game->human_nation)) {
        printf("  ");
        continue;
      }
      const uint8_t t = m->terrain[(size_t)y * m->width + x];
      const uint8_t l2 = m->layer2[(size_t)y * m->width + x];
      const int base = t & 0x1f;
      char c = base == T_OCEAN ? '~' : base == T_HIGH_SEAS ? '=' : base == T_ARCTIC ? 'a'
             : "tdprgsmw"[base & 7];
      if (base < T_ARCTIC && (base & T_FOREST_BIT)) {
        c = (char)(c - 32);
      }
      bool colony = false;
      for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
        const ColonizeColony* col = &g_game->colonies.colonies[i];
        colony |= col->active && col->x == x && col->y == y;
      }
      const char o = (x == cx && y == cy) ? '@' : colony ? 'C' : (l2 & MAP_OCCUPANCY_HAS_CITY) ? 'V'
                   : (l2 & MAP_OCCUPANCY_HAS_UNIT) ? 'u' : map_tile_has_rumour(m, x, y) ? '?'
                   : (t & F_MOUNTAIN) ? '#' : (t & F_HILL) ? 'n' : (t & F_RIVER) ? 'r' : '.';
      printf("%c%c", c, o);
    }
    printf("\n");
  }
}

/* After a job change: the colony's food balance, flagged when it starves next turn
 * (with End of Turn off the turn can end before the next `colonies`: C10 Montreal). */
static void print_colony_food(int colony_id) {
  ColonizeColony* c = colonies_get_mut(&g_game->colonies, colony_id);
  if (!c) {
    return;
  }
  const ColonizeWorld w = game_world(g_game);
  ColonizeColonyPreview pv;
  colony_preview_compute_w(&w, c, &pv);
  printf("FOOD %s %+d stock %d%s\n", c->name, pv.food_net, c->stock[COLONIZE_CARGO_FOOD],
         pv.food_net < 0 && c->stock[COLONIZE_CARGO_FOOD] + pv.food_net < 0 ? " STARVES NEXT TURN" : "");
}

/* The wood list dialogs that are not ai_popups: the cheat_list family (Go To port
 * list "Select a port to sail to", trade pickers) and the Europe Recruit / Train /
 * Purchase lists. Printed as CHOICES so `choose N` can answer them (C12-O1/O4). */
static const char* europe_list_row(const EuropeScreen* eu, int i) {
  return eu->menu == EUROPE_MENU_RECRUIT ? (i < EUROPE_POOL_SIZE ? eu->pool[i].name : NULL)
       : eu->menu == EUROPE_MENU_TRAIN    ? (i < eu->train_count ? eu->train[i].expert_name : NULL)
       : eu->menu == EUROPE_MENU_PURCHASE ? (i < eu->purchase_count ? eu->purchase[i].name : NULL)
                                          : NULL;
}

static bool print_list_choices(void) {
  const CheatListDialog* cl = &g_game->cheat_list;
  const EuropeScreen* eu = &g_game->europe;
  if (cl->open) {
    printf("CHOICES (list \"%s\"):", cl->prompt);
    for (int i = 0; i < cl->option_count; ++i) {
      printf(" [%d] %s%s", i, cl->options[i], (cl->disabled_mask >> i) & 1 ? " (greyed)" : "");
    }
    printf(" (sel %d)\n", cl->selection);
    return true;
  }
  if (g_game->in_europe && eu->menu != EUROPE_MENU_NONE) {
    printf("CHOICES (Europe list):%s", eu->menu == EUROPE_MENU_DOCK ? " dock menu, close with key Escape" : " [0] (none)");
    for (int i = 0; europe_list_row(eu, i); ++i) {
      printf(" [%d] %s", i + 1, europe_list_row(eu, i));
    }
    printf(" (sel %d)\n", eu->menu_selection);
    return true;
  }
  return false;
}

/* `choose N` on an open list dialog; false = none open (answer the popup instead). */
static bool choose_list_row(int n, bool* ok) {
  CheatListDialog* cl = &g_game->cheat_list;
  EuropeScreen* eu = &g_game->europe;
  if (cl->open && !g_game->ai_popups.open) {
    if (n < 0 || n >= cl->option_count || ((cl->disabled_mask >> n) & 1)) {
      printf("ERR choose %d: list has %d rows (greyed rows cannot be picked)\n", n, cl->option_count);
      return true;
    }
    for (int tries = 0; *ok && cl->open && cl->selection != n && tries < 40; ++tries) {
      tap(cl->selection < n ? SDLK_DOWN : SDLK_UP, -1, 0);
      *ok = flush_frames(2);
    }
    if (cl->open && cl->selection == n) {
      tap(SDLK_RETURN, -1, 0);
      *ok = flush_frames(10);
    } else {
      printf("ERR choose %d: list selection %d\n", n, cl->selection);
    }
    return true;
  }
  if (g_game->in_europe && eu->menu != EUROPE_MENU_NONE && eu->menu != EUROPE_MENU_DOCK &&
      !g_game->ai_popups.open) {
    if (n == 0) {
      europe_menu_close(eu);
    } else if (!europe_list_row(eu, n - 1) || !europe_menu_pick(eu->menu, n)) {
      printf("ERR choose %d refused (%s)\n", n, eu->status);
    }
    *ok = flush_frames(5);
    return true;
  }
  return false;
}

/* Answer the open choice popup with row N: arrow keys to the row, then
 * Return (a bare Return takes whatever row is highlighted). False = game quit. */
/* Plain message popups (no rows) left up after a batch (price notice, gift, mission
 * founded: already echoed as LOG) block activate / field / work / build (C22 T5):
 * Return each away, as a player reading them would. Questions stay up. */
static bool close_message_popups(void) {
  bool ok = true;
  for (int tries = 0; ok && tries < 8 && g_game->ai_popups.open && g_game->ai_popups.current.choice_count == 0;
       ++tries) {
    tap(SDLK_RETURN, -1, 0);
    ok = flush_frames(10);
  }
  print_new_log();
  return ok;
}

static bool choose_popup_row(int a1) {
  bool ok = true;
  const AiPopupState* pop = &g_game->ai_popups;
  ok = flush_frames(10);
  if (!pop->open && strcmp(g_game->log_screen, "woodcut") != 0) {
    /* Nothing to answer (a stale CHOICES line: `auto` already closed it). */
    printf("ERR choose %d: no popup open\n", a1);
    return ok;
  }
  for (int tries = 0; ok && tries < 5 && strcmp(g_game->log_screen, "woodcut") == 0; ++tries) {
    tap(SDLK_RETURN, -1, 0); /* a woodcut in front of the popup */
    ok = flush_frames(10);
  }
  /* Message popups (no rows) queued in front of the question: Return each
   * away first, or Return on one would count as the answer (CN8-O1). */
  for (int tries = 0; ok && pop->open && pop->current.choice_count == 0 && tries < 8; ++tries) {
    tap(SDLK_RETURN, -1, 0);
    ok = flush_frames(10);
  }
  if (pop->open && a1 >= pop->current.choice_count) {
    printf("ERR choose %d: popup has %d rows\n", a1, pop->current.choice_count);
    return ok;
  }
  for (int tries = 0; ok && pop->open && pop->selection != a1 && tries < 40; ++tries) {
    tap(pop->selection < a1 ? SDLK_DOWN : SDLK_UP, -1, 0);
    ok = flush_frames(2);
  }
  if (!pop->open || pop->selection != a1) {
    printf("ERR choose %d: popup %s, selection %d\n", a1, pop->open ? "open" : "closed", pop->selection);
  } else {
    /* Some popups (portraits, a woodcut in front) ignore keys for a while:
     * press again while the same popup is still up. */
    char body[AI_POPUP_BODY_LEN];
    snprintf(body, sizeof(body), "%s", pop->current.body);
    for (int tries = 0; ok && tries < 6; ++tries) {
      tap(SDLK_RETURN, -1, 0);
      ok = flush_frames(10);
      if (!pop->open || strcmp(body, pop->current.body) != 0) {
        break;
      }
    }
  }
  return ok;
}

/* After a failed `activate` (or once the activated unit lost the selection) the rest of
 * the batch was meant for that unit: a queued `choose 0` answered a tax raise and picked a
 * founding father (C19-T1), keys moved the next unit (C12-O9, C19-T2). */
static bool skipped(const char* op, const char* arg) {
  if (g_skip_keys) {
    printf("SKIP %s %s (skipping until activate/status/sync)\n", op, arg ? arg : "");
  }
  return g_skip_keys;
}

/* `endturn` and `auto` do nothing under a colony screen (C19-T3: a turn loop spun). */
static bool close_colony_screen(const char* op) {
  if (!g_game->in_colony || g_game->ai_popups.open) {
    return true;
  }
  tap(SDLK_ESCAPE, -1, 0);
  const bool ok = flush_frames(5);
  printf("%s: closed the colony screen first%s\n", op, g_game->in_colony ? " (FAILED: still open)" : "");
  return ok;
}

/* One command line; false = quit. */
static bool command(char* line) {
  char* argv[8] = {0};
  int argc = 0;
  char* rest = NULL;
  for (char* s = line; *s && argc < 8;) {
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') {
      ++s;
    }
    if (!*s) {
      break;
    }
    argv[argc++] = s;
    while (*s && *s != ' ' && *s != '\t' && *s != '\r' && *s != '\n') {
      ++s;
    }
    if (*s) {
      *s++ = '\0';
    }
    if (strcmp(argv[0], "type") == 0 || strcmp(argv[0], "nestedpick") == 0) {
      rest = s; /* rest of the line is the text */
      break;
    }
  }
  if (argc == 0 || argv[0][0] == '#') {
    return true;
  }
  const char* op = argv[0];
  const int a1 = argc > 1 ? atoi(argv[1]) : 0;
  int a2 = argc > 2 ? atoi(argv[2]) : 0;
  bool ok = true;
  /* load / unload / buy / sell / export take a cargo id or a NAMES.TXT @CARGO name
   * prefix (`load 89 tobacco`); campaign 11 typed a name and loaded food (id 0). */
  if (argc > 2 && (argv[2][0] < '0' || argv[2][0] > '9') &&
      (strcmp(op, "load") == 0 || strcmp(op, "unload") == 0 || strcmp(op, "buy") == 0 ||
       strcmp(op, "sell") == 0 || strcmp(op, "export") == 0)) {
    a2 = -1;
    for (int i = 0; i < (int)COLONIZE_COL1_CARGO_TYPES && a2 < 0; ++i) {
      const char* name = reports_cargo_display_name(i);
      a2 = name[0] && strncasecmp(name, argv[2], strlen(argv[2])) == 0 ? i : -1;
    }
    if (a2 < 0) {
      printf("ERR unknown cargo %s; ids:", argv[2]);
      for (int i = 0; i < (int)COLONIZE_COL1_CARGO_TYPES; ++i) {
        printf(" %d %s", i, reports_cargo_display_name(i));
      }
      printf("\n");
      return true;
    }
  }
  if (strcmp(op, "key") == 0 && argc > 1) {
    const int32_t code = keycode(argv[1]);
    const int m = mod_index(argv[2]);
    if (code < 0) {
      printf("ERR unknown key %s\n", argv[1]);
      return true;
    }
    /* C12-O9: after a failed `activate` the keys would go to whatever unit is selected
     * (a galleon fortified at sea, the wrong ship moved). */
    if (skipped(op, argv[1])) {
      return true;
    }
    if (g_key_unit >= 0 && g_game->units.selected_id != g_key_unit && !g_game->ai_popups.open &&
        !off_map_reason(g_game)) {
      printf("SKIP key %s: activated unit %d is no longer selected (selected %d); keys SKIPPED until "
             "activate/status/sync\n", argv[1], g_key_unit, g_game->units.selected_id);
      g_key_unit = -1;
      g_skip_keys = true;
      return true;
    }
    /* Escape on the Europe screen with a Yes/No up (@SAILAWAY): answer No instead of
     * risking the screen closing under it (C12-B4: the prompt stayed on the map, deaf). */
    if (code == SDLK_ESCAPE && g_game->in_europe && g_game->ai_popups.open &&
        g_game->ai_popups.current.tag == AI_POPUP_TAG_MAP_CONFIRM && g_game->ai_popups.current.choice_count == 2) {
      ok = choose_popup_row(1);
      printf("ESCAPE answered the open Yes/No with row 1 (No)\n");
      print_new_log();
      fflush(stdout);
      return ok;
    }
    /* C22-T12: a stray Escape answered the King's treasure offer with its No row. */
    if (code == SDLK_ESCAPE && !g_game->in_europe && g_game->ai_popups.open &&
        g_game->ai_popups.current.choice_count >= 2) {
      printf("ERR Escape refused: a CHOICES popup is open (Escape picks its cancel row); answer with `choose N`\n");
      return true;
    }
    /* Escape on the bare main map asks @DOSYES (default Yes, C2-B1); the
     * driver's next Return would quit the program. Always refused there; an
     * open map pull-down still takes it (closes the menu). */
    if (code == SDLK_ESCAPE && !off_map_reason(g_game) && !g_game->ai_popups.open &&
        g_game->map_menu.open_index < 0) {
      printf("ERR Escape on the main map refused (asks Exit to DOS)\n");
      return true;
    }
    const bool printable = code >= 32 && code < 127 && m != 1 && m != 2;
    char ch = printable ? (char)code : 0;
    if (printable && m == 0) {
      static const char from[] = "1234567890-=[]`", to[] = "!@#$%^&*()_+{}~";
      const char* hit = strchr(from, ch);
      ch = hit ? to[hit - from] : (ch >= 'a' && ch <= 'z' ? (char)(ch - 32) : ch);
    }
    tap(code, m, ch);
    ok = flush_frames(10);
  } else if (strcmp(op, "choose") == 0 && argc > 1) {
    if (skipped(op, argv[1])) {
      return true;
    }
    NewGameWizard* ng = &g_game->new_game;
    if (new_game_active(ng) && ng->option_count > 0 && ng->phase >= NEW_GAME_PHASE_AMERICA_CHOICE &&
        ng->phase <= NEW_GAME_PHASE_NATION && ng->phase != NEW_GAME_PHASE_CUSTOMIZE &&
        !g_game->ai_popups.open) {
      /* A wizard row: highlight it (what a click on another row does), then Return. */
      if (a1 < 0 || a1 >= ng->option_count) {
        printf("ERR choose %d: the new-game step has rows 0..%d\n", a1, ng->option_count - 1);
        return true;
      }
      ng->selection = a1;
      tap(SDLK_RETURN, -1, 0);
      ok = flush_frames(20);
      print_status();
    } else if (!choose_list_row(a1, &ok)) {
      ok = choose_popup_row(a1);
    }
  } else if (strcmp(op, "type") == 0) {
    const char* text = rest ? rest : "";
    for (const char* c = text; *c && *c != '\n' && *c != '\r'; ++c) {
      ev(E_TEXT, 0, 0, 0, 0, 0, *c);
      g_at += 2;
    }
    ok = flush_frames(5);
  } else if ((strcmp(op, "click") == 0 || strcmp(op, "rclick") == 0) && argc > 2) {
    if (skipped(op, argv[1])) {
      return true;
    }
    press(a1, a2, op[0] == 'r' ? 3 : 1, mod_index(argv[3]));
    ok = flush_frames(10);
  } else if (strcmp(op, "dclick") == 0 && argc > 2) {
    if (skipped(op, argv[1])) {
      return true;
    }
    press(a1, a2, 1, -1);
    g_at += 2;
    press(a1, a2, 1, -1);
    ok = flush_frames(10);
  } else if (strcmp(op, "drag") == 0 && argc > 4) {
    const int x2 = atoi(argv[3]), y2 = atoi(argv[4]);
    const int m = mod_index(argv[5]);
    mod_down(m);
    ev(E_MOVE, a1, a2, 0, 0, 0, 0);
    g_at++;
    ev(E_DOWN, a1, a2, 1, 0, 0, 0);
    g_at += 2;
    for (int i = 1; i <= 8; ++i) {
      ev(E_MOVE, a1 + (x2 - a1) * i / 8, a2 + (y2 - a2) * i / 8, 0, 0, 0, 0);
      g_at++;
    }
    g_at += 2;
    ev(E_UP, x2, y2, 1, 0, 0, 0);
    g_at++;
    mod_up(m);
    ok = flush_frames(10);
  } else if ((strcmp(op, "mdown") == 0 || strcmp(op, "mup") == 0) && argc > 2) {
    /* Bare left press / release (a hand-paced drag: mdown, move..., mup). */
    ev(E_MOVE, a1, a2, 0, 0, 0, 0);
    g_at++;
    ev(op[1] == 'd' ? E_DOWN : E_UP, a1, a2, 1, 0, 0, 0);
    g_at++;
    ok = flush_frames(5);
  } else if (strcmp(op, "endturn") == 0) {
    /* Confirm the End of Turn prompt (what Space / the sidebar click do);
     * refuses while a unit still waits for orders. */
    if (!close_colony_screen(op)) {
      return false;
    }
    if (game_end_turn_prompt_active(g_game)) {
      game_do_end_turn(g_game);
      ok = flush_frames(5);
    } else {
      /* Name the first unit still in the rotation (game_units_pending_orders' walk);
       * the selected id is often -1 while one waits (CN8-B1). */
      int wait_id = -1;
      for (int i = 0; wait_id < 0 && i < units_slot_end(&g_game->units); ++i) {
        const ColonizeUnit* u = &g_game->units.units[i];
        wait_id = turn_unit_in_rotation(&g_game->units, u, g_game->human_nation) && !units_orders_skip_turn(u)
                    ? u->id : -1;
      }
      const ColonizeUnit* wu = units_get_const(&g_game->units, wait_id);
      if (wu) {
        printf("ERR no End of Turn prompt: unit %d %s at (%d,%d) moves %d orders %d waits (selected %d)\n",
               wu->id, unit_name(wu), wu->x, wu->y, wu->moves, wu->orders, g_game->units.selected_id);
      } else {
        printf("ERR no End of Turn prompt (selected unit %d)\n", g_game->units.selected_id);
      }
    }
  } else if (strcmp(op, "hit") == 0 && argc > 2) {
    /* Colony-screen hit test at X,Y (ColonyScreenHit kind + index). */
    const ColonizeColony* c = colonies_get(&g_game->colonies, g_game->colony_view_id);
    if (c) {
      const ColonyScreenHitResult h = colony_screen_hit_test(
        &g_game->colony_screen, &g_game->colonies, c, &g_game->units, a1, a2);
      const ColonyScreenView* csv = &g_game->colony_screen;
      const int outside_id = h.kind == COLONY_HIT_OUTSIDE_UNIT && h.index >= 0 &&
                                 h.index < csv->outside_unit_count
                               ? csv->outside_unit_ids[h.index] : -1;
      printf("HIT kind %d index %d %s", (int)h.kind, h.index,
             h.kind == COLONY_HIT_BUILDING && h.index >= 0 && h.index < g_game->colonies.building_type_count
               ? g_game->colonies.building_types[h.index].name : "");
      if (outside_id >= 0) {
        printf("unit %d", outside_id);
      }
      printf("\n");
    }
  } else if (strcmp(op, "move") == 0 && argc > 2) {
    ev(E_MOVE, a1, a2, 0, 0, 0, 0);
    g_at++;
    ok = flush_frames(2);
  } else if (strcmp(op, "wait") == 0) {
    ok = flush_frames(a1 > 0 ? a1 : 1);
  } else if (strcmp(op, "idle") == 0) {
    const int max = a1 > 0 ? a1 : 20000;
    int settled = 0, n = 0;
    for (; n < max && settled < 20 && ok; ++n) {
      ok = run_frame();
      settled = off_map_reason(g_game) || goto_pending() ? 0 : settled + 1;
    }
    g_at = g_p.frame;
    printf("IDLE %s after %d frames\n", settled >= 20 ? "reached" : "NOT reached", n);
  } else if (strcmp(op, "auto") == 0) {
    /* Play on until a decision is needed: message popups and woodcuts are
     * answered with Return; stops at a popup with 2+ choices, any other
     * screen or modal, or the main map idle for 20 frames. */
    const int max = a1 > 0 ? a1 : 5000;
    int settled = 0, n = 0;
    const char* why = "frame limit";
    ok = close_colony_screen(op);
    for (; n < max && ok; ++n) {
      ok = run_frame();
      const AiPopupState* pop = &g_game->ai_popups;
      const bool busy = g_p.next < g_p.count;
      /* Colony EOT messages ("Continue turn." / "Zoom to colony.") are
       * answered with the default Continue unless `auto zoom`. */
      if (pop->open && pop->current.choice_count >= 2 &&
          (pop->current.tag != AI_POPUP_TAG_COLONY_EVENT || (argc > 1 && strcmp(argv[1], "zoom") == 0))) {
        why = "choice popup";
        break;
      }
      if ((pop->open || strcmp(g_game->log_screen, "woodcut") == 0) && !busy) {
        g_at = g_p.frame;
        /* Some colony messages default to "Zoom to colony.": step up to Continue. */
        tap(pop->open && pop->current.tag == AI_POPUP_TAG_COLONY_EVENT && pop->selection > 0 ? SDLK_UP : SDLK_RETURN,
            -1, 0);
        print_new_log();
        continue;
      }
      /* A founding father's arrival: the Congress report, then his pedia page. */
      if (!pop->open && !busy && (strncmp(g_game->log_screen, "report:CONTINENTAL", 18) == 0 ||
                                  strcmp(g_game->log_screen, "pedia:article") == 0)) {
        g_at = g_p.frame;
        tap(SDLK_ESCAPE, -1, 0);
        continue;
      }
      if (!pop->open && (game_screen_owns_display(g_game) || game_modal_open(g_game)) && !busy) {
        why = g_game->log_screen;
        break;
      }
      settled = off_map_reason(g_game) || goto_pending() ? 0 : settled + 1;
      if (settled >= 20) {
        why = "map idle";
        break;
      }
    }
    g_at = g_p.frame;
    printf("AUTO stopped (%s) after %d frames\n", why, n);
  } else if (strcmp(op, "shot") == 0 && argc > 1) {
    write_shot(argv[1]);
  } else if (strcmp(op, "save") == 0 && argc > 1) {
    char err[256];
    if (game_save_col1_named(g_game, argv[1], err, sizeof(err))) {
      printf("SAVED %s\n", argv[1]);
    } else {
      printf("ERR save failed: %s\n", err);
    }
  } else if (strcmp(op, "status") == 0) {
    g_skip_keys = false;
    g_key_unit = -1;
    print_status();
    const AiPopupState* pop = &g_game->ai_popups;
    if (pop->open && pop->current.choice_count > 0) { /* repeat the open question's rows */
      printf("CHOICES:");
      for (int i = 0; i < pop->current.choice_count; ++i) {
        printf(" [%d] %s", i, pop->current.choices[i]);
      }
      printf(" (sel %d)\n", pop->selection);
    } else {
      print_list_choices();
    }
  } else if (strcmp(op, "units") == 0) {
    print_units();
    print_europe();
  } else if (strcmp(op, "activate") == 0 && argc > 1) {
    /* What picking a unit from the tile's stack list does, by unit id. Behind a
     * popup or another screen the click would not reach the map (CN8-B1, CN8-O2). */
    /* Right after a `choose` a queued message or an animation can still own the modal
     * while `status` shows the map (C12-O7): idle up to 60 frames for it to clear. */
    for (int n = 0; ok && n < 60 && !g_game->ai_popups.open && !game_screen_owns_display(g_game) &&
                    (game_modal_open(g_game) || ai_popup_busy(&g_game->ai_popups));
         ++n) {
      ok = run_frame();
    }
    g_at = g_p.frame;
    print_new_log();
    ok = ok && close_message_popups();
    if (g_game->ai_popups.open || game_screen_owns_display(g_game) || game_modal_open(g_game)) {
      printf("ERR activate %d: %s first (screen %s, popup tag %d); keys SKIPPED until activate/status/sync\n", a1,
             off_map_reason(g_game) ? off_map_reason(g_game) : "popup open", g_game->log_screen,
             game_ai_popup_tag(g_game));
      g_skip_keys = true;
      g_key_unit = -1;
      return ok;
    }
    game_click_activate_unit(g_game, a1);
    ok = flush_frames(5);
    g_skip_keys = g_game->units.selected_id != a1;
    g_key_unit = g_skip_keys ? -1 : a1;
    if (g_skip_keys) {
      const ColonizeUnit* au = units_get_const(&g_game->units, a1);
      printf("ERR activate %d: not selected (selected %d%s); keys SKIPPED until activate/status/sync\n", a1,
             g_game->units.selected_id, !au || !au->active ? ", no such unit" : au->moves <= 0 ? ", unit has 0 moves" : "");
    }
  } else if (strcmp(op, "goto") == 0 && argc > 3) {
    /* Go To order for unit ID to tile X,Y (what a map goto drag sets). */
    const ColonizeUnit* gu = units_get_const(&g_game->units, a1);
    const int gx = gu ? gu->x : -1, gy = gu ? gu->y : -1;
    /* DOS gives Go To only to the active unit (pick it, then G). Setting the order on a
     * Fortified/Sentried unit the rotation has already passed left it waiting with nobody
     * selected: the End of Turn prompt never came and `auto` ran to its frame limit
     * (campaign 11 O1). Activate it first, as the click would. */
    if (gu && gu->active && gu->moves > 0 && gu->nation_id == g_game->human_nation &&
        g_game->units.selected_id != a1 && !g_game->ai_popups.open && !game_screen_owns_display(g_game) &&
        !game_modal_open(g_game)) {
      game_click_activate_unit(g_game, a1);
      if (!flush_frames(2)) {
        return false;
      }
    }
    /* The ORDERS Go To row takes a unit off Automate (game_loop_eot.c: any other order);
     * units_set_goto_w alone left an automated Scout retargeting its own way. */
    if (gu && gu->nation_id == g_game->human_nation) {
      units_get(&g_game->units, a1)->automated = false;
    }
    const ColonizeWorld w = game_world(g_game);
    const int gty = atoi(argv[3]);
    if (a2 < 1 || gty < 1 || a2 >= (int)g_game->world_map.width - 1 || gty >= (int)g_game->world_map.height - 1) {
      /* C22-O5: a border-row target (y 71) was accepted and the ship just sat there. */
      printf("ERR goto refused (%d,%d is off the playable map)\n", a2, gty);
      return true;
    }
    if (!units_set_goto_w(&w, a1, a2, gty)) {
      /* A seen tile the unit cannot enter: land for a ship, water for a land unit,
       * or a tile held by another nation's units or colony. */
      printf("ERR goto refused (tile not enterable for this unit, or held by another nation)\n");
      return true;
    }
    ok = flush_frames(5);
    /* Pathfinder miss (FUN_6662_0f74): DOS spends the turn and drops the order. Run until
     * the first step is taken or refused. */
    gu = units_get_const(&g_game->units, a1);
    for (int n = 0; ok && n < 120 && gu && gu->x == gx && gu->y == gy && gu->orders == 3 && gu->moves > 0 &&
                    !off_map_reason(g_game);
         ++n) {
      ok = run_frame();
    }
    g_at = g_p.frame;
    if (gu && gu->active && gu->x == gx && gu->y == gy && gu->orders == 0 && gu->moves == 0) {
      printf("ERR goto found no path: order dropped, moves spent (aim at a reachable tile)\n");
    }
  } else if (strcmp(op, "declare") == 0) {
    /* GAME menu "Declare Independence": its confirm comes up as a choice popup (`choose`). */
    game_apply_map_menu_action(g_game, MAP_MENU_ACTION_DECLARE_INDEPENDENCE);
    ok = flush_frames(10);
    /* C19-T5: behind a Go To step the question came up only frames later, unseen; a blind
     * Return answered it "Never". Run on until it is up. */
    for (int n = 0; ok && n < 600 && !g_game->ai_popups.open && game_modal_open(g_game); ++n) {
      ok = run_frame();
    }
    g_at = g_p.frame;
    if (!g_game->ai_popups.open) {
      printf("WARN declare: no popup up yet (%s); `status` before answering\n",
             off_map_reason(g_game) ? off_map_reason(g_game) : "main map");
    }
  } else if (strcmp(op, "option") == 0 && argc > 2 && (strcmp(argv[1], "eot") == 0 || strcmp(argv[1], "hints") == 0)) {
    /* Game Options "End of Turn" / "Tutorial Hints": the bits the options dialog's OK writes
     * (a Discoverer game starts with hints on; each hint eats the next key). */
    if (!g_game->col1_ok) {
      printf("ERR no game loaded\n");
      return true;
    }
    const bool on = strcmp(argv[2], "on") == 0;
    if (argv[1][0] == 'e') {
      g_game->col1.head.game_options.end_of_turn = on;
    } else {
      g_game->col1.head.game_options.tutorial_hints = on;
    }
    printf("OPTION %s %s\n", argv[1], on ? "on" : "off");
  } else if (strcmp(op, "europe") == 0) {
    /* VIEW menu Europe (refused on the main map after the declaration), then the lists. */
    if (!g_game->in_europe && g_game->ai_popups.open) {
      /* C17: the screen opened over a native treaty Yes/No; the next Escape on the
       * Europe screen answered it No (war with the Apache). Answer the popup first. */
      printf("ERR europe: a popup is open; answer its CHOICES first\n");
      return true;
    }
    if (!g_game->in_europe) {
      game_apply_map_menu_action(g_game, MAP_MENU_ACTION_EUROPE);
      ok = flush_frames(10);
    }
    if (g_game->in_europe && g_game->europe.menu != EUROPE_MENU_NONE) {
      /* C12-O1: with a Congress popup queued a list dialog came up with the screen and
       * stayed open behind the popup; `europe` only opens the screen. */
      printf("EUROPE closed list menu %d that opened with the screen\n", (int)g_game->europe.menu);
      europe_menu_close(&g_game->europe);
    }
    if (g_game->in_europe) {
      print_europe_screen(true);
    } else {
      printf("ERR Europe screen not open\n");
    }
  } else if ((strcmp(op, "recruit") == 0 || strcmp(op, "train") == 0 || strcmp(op, "purchase") == 0 ||
              strcmp(op, "sell") == 0 || strcmp(op, "buy") == 0 || strcmp(op, "sail") == 0) &&
             argc > 1) {
    /* Europe screen actions: the hotkey handlers' own calls (R / T / P lists, U / '-' sale,
     * L buy, S sail). Ship H is the HARBOR index `europe` prints. */
    EuropeScreen* eu = &g_game->europe;
    if (!g_game->in_europe) {
      printf("ERR Europe screen not open (`europe`)\n");
      return true;
    }
    if (op[0] == 'r' || op[0] == 't' || op[0] == 'p') {
      const EuropeMenu m = op[0] == 'r' ? EUROPE_MENU_RECRUIT : op[0] == 't' ? EUROPE_MENU_TRAIN : EUROPE_MENU_PURCHASE;
      if (a1 < 1 || !europe_menu_pick(m, a1)) {
        printf("ERR %s %d refused (%s)\n", op, a1, eu->status);
      }
    } else if (a1 < 0 || a1 >= eu->harbor_ships) {
      printf("ERR no harbor ship %d\n", a1);
      return true;
    } else if (op[1] == 'a') {
      /* sail H answers its own @SAILAWAY Yes/No (C12-O11: a scripted `choose 0` meant for it
       * declined a mercenary offer that opened first). A second prompt queued behind an open
       * one shares the single map_confirm slot and wedged the screen (C12-B4): refuse. */
      /* Plain messages first (a player clicks them away): each harbor sale queues its
       * "price has fallen" notice, and those blocked the next `sail` (campaign 14 D2). */
      for (int n = 0; n < 40 && ai_popup_busy(&g_game->ai_popups); ++n) {
        const AiPopupState* bp = &g_game->ai_popups;
        if (bp->open && bp->current.choice_count > 0) {
          break;
        }
        if (bp->open) {
          tap(SDLK_RETURN, -1, 0);
        }
        if (!flush_frames(5)) {
          return false;
        }
      }
      if (g_game->ai_popups.open || ai_popup_busy(&g_game->ai_popups)) {
        printf("ERR sail %d: a popup is open or queued: answer it first (`status` names it)\n", a1);
        print_new_log();
        return true;
      }
      game_europe_request_sail(g_game, a1);
      ok = flush_frames(10);
      const AiPopupState* sp = &g_game->ai_popups;
      if (ok && sp->open && sp->current.tag == AI_POPUP_TAG_MAP_CONFIRM &&
          g_game->map_confirm == GAME_MAP_CONFIRM_EUROPE_SAIL) {
        ok = choose_popup_row(0); /* row 0 = Yes */
        printf("SAIL %d %s\n", a1, sp->open ? "prompt still open" : "sailed");
      } else if (sp->open) {
        printf("WARN sail %d: another popup opened first (the sail prompt waits behind it): read CHOICES\n", a1);
      } else {
        /* C17: a damaged hull under repair refuses the sail silently (raw 61023). */
        printf("ERR sail %d: no sail prompt%s\n", a1, eu->harbor[a1].damaged ? " (damaged, under repair)" : "");
      }
    } else if (op[0] == 's' && argc > 3) {
      /* sell H CARGO AMT: the @HOWMUCH5 partial sale (shift-drag onto the market) of AMT
       * tons from the first hold of CARGO; the same europe_sell_hold_partial the dialog runs. */
      eu->selected_harbor = a1;
      int hold = -1;
      for (int h = 0; h < EUROPE_SHIP_CARGO_MAX && hold < 0; ++h) {
        hold = eu->harbor[a1].hold_goods_type[h] == a2 && eu->harbor[a1].hold_goods_amount[h] > 0 ? h : -1;
      }
      if (hold < 0) {
        printf("ERR harbor ship %d has no cargo %d\n", a1, a2);
      } else if (!game_europe_boycott_gate(g_game, a2)) {
        const int amt = atoi(argv[3]);
        europe_sell_hold_partial(eu, &g_game->col1, g_game->human_nation, a1, hold,
                                 amt < 1 ? 1 : amt > 100 ? 100 : amt);
        game_europe_drain_price_events(g_game);
      }
    } else if (op[0] == 's') {
      /* sell H [CARGO]: every hold of CARGO (else every hold, best first); stops at a boycott. */
      eu->selected_harbor = a1;
      for (int tries = 0; tries < EUROPE_SHIP_CARGO_MAX; ++tries) {
        int before = 0, of_cargo = 0;
        for (int h = 0; h < EUROPE_SHIP_CARGO_MAX; ++h) {
          before += eu->harbor[a1].hold_goods_amount[h];
          of_cargo += eu->harbor[a1].hold_goods_type[h] == a2 ? eu->harbor[a1].hold_goods_amount[h] : 0;
        }
        if (tries > 0 && (argc > 2 ? of_cargo : before) == 0) {
          break; /* sold out; a further press only raises "No ... in cargo hold!" */
        }
        if (argc > 2) {
          if (game_europe_boycott_gate(g_game, a2)) {
            break;
          }
          game_europe_sell_first_hold(g_game, a1, a2, false);
        } else {
          game_europe_sell_best_hold(g_game, a1);
        }
        int after = 0;
        for (int h = 0; h < EUROPE_SHIP_CARGO_MAX; ++h) {
          after += eu->harbor[a1].hold_goods_amount[h];
        }
        if (after == before || g_game->ai_popups.open) {
          break;
        }
      }
    } else if (argc > 2) {
      /* buy H CARGO [AMT]: the L amount prompt's commit, AMT capped at the free room (max 100). */
      eu->selected_harbor = a1;
      if (!game_europe_boycott_gate(g_game, a2)) {
        const int room = europe_harbor_cargo_room(eu, &g_game->units, a1, a2);
        const int want = argc > 3 && atoi(argv[3]) < 100 ? atoi(argv[3]) : 100;
        const int amt = want < room ? want : room;
        if (amt <= 0) {
          printf("ERR no room for cargo %d\n", a2);
        } else {
          const ColonizeWorld w = game_world(g_game);
          europe_buy_cargo_w(&w, g_game->human_nation, a1, a2, amt);
          game_europe_drain_price_events(g_game);
        }
      }
    }
    ok = flush_frames(5);
    if (g_game->in_europe) {
      print_europe_screen(false);
      print_europe();
    }
  } else if (strcmp(op, "colony") == 0 && argc > 1) {
    /* Open colony N's screen (index as printed by `colonies`). */
    if (a1 < 0 || a1 >= COLONIZE_COLONIES_MAX || !g_game->colonies.colonies[a1].active ||
        g_game->colonies.colonies[a1].nation_id != g_game->human_nation) {
      printf("ERR no colony %d of yours\n", a1);
      return true;
    }
    game_enter_colony(g_game, g_game->colonies.colonies[a1].id); /* takes the id, not the index */
    ok = flush_frames(10);
  } else if ((strcmp(op, "field") == 0 && argc > 4) || (strcmp(op, "work") == 0 && argc > 3)) {
    /* field N CI TILE JOB: colonist CI of colony N onto ring tile TILE (0 N .. 7 NW) as
     * field @JOB JOB (0 farmer .. 8 fisherman); work N CI B: into @BUILDING row B (`hit`
     * prints it). The same shared writers the colony screen's drops end in. */
    if (a1 < 0 || a1 >= COLONIZE_COLONIES_MAX || !g_game->colonies.colonies[a1].active ||
        g_game->colonies.colonies[a1].nation_id != g_game->human_nation) {
      printf("ERR no colony %d of yours\n", a1);
      return true;
    }
    if (game_ai_popup_tag(g_game) >= 0) {
      ok = close_message_popups();
    }
    if (game_ai_popup_tag(g_game) >= 0) {
      /* C17: a second `field` onto native land queued another @INDIANLAND under the
       * open one; later Escapes/chooses then answered the wrong plot. */
      printf("ERR %s: popup tag %d is open; answer it with `choose` first\n", op, game_ai_popup_tag(g_game));
      return true;
    }
    const int id = g_game->colonies.colonies[a1].id;
    const ColonizeWorld w = game_world(g_game);
    if (op[0] == 'f') {
      /* The writer skips the colony screen's @INDIANLAND gate (game_colony_plot_land_gate)
       * and charges the land-work alarm without asking: refuse a plot whose claim tribe
       * is at peace, as the screen would ask there (campaign5 C5-O2). */
      const ColonizeColony* c = &g_game->colonies.colonies[a1];
      /* The colony screen never drops onto a worked plot (the click selects that
       * worker instead); the shared writer would evict the old worker with no job
       * at all, eating and producing nothing (campaign 11 O2). */
      const int tile = atoi(argv[3]);
      if (tile >= 0 && tile < COLONIZE_COLONY_FIELD_TILES_MAX && c->tiles[tile] >= 0 && c->tiles[tile] != a2) {
        printf("ERR plot %d is worked by colonist %d: move that colonist first\n", tile, c->tiles[tile]);
        return true;
      }
      /* The screen drop refuses what FUN_15eb_23f2 blocks: another colony's plot or
       * centre, a village, a foreign armed guard, outside the radius (campaign 13 D1:
       * Plymouth's farmer sat on Jamestown's plot and was moved off at turn end). */
      const uint8_t blocked = colonies_plot_blocked_mask(&w, c, tile) & 0xf4u;
      if (blocked) {
        printf("ERR plot %d is blocked (mask 0x%02x: 0x40 other colony's plot, 0x20 colony centre, "
               "0x04 village, 0x80 foreign guard, 0x10 off radius)\n", tile, blocked);
        return true;
      }
      int dx = 0;
      int dy = 0;
      /* The screen drop derives the job from the plot (FUN_2f2b_3fa6): water = fisherman,
       * refused with @NODOCKS when the colony has no Docks; land never takes fishing.
       * The shared writer seated a farmer on ocean for +0 food (C12-O2). */
      const int job = atoi(argv[4]);
      if (colonies_field_tile_delta(tile, &dx, &dy)) {
        const bool water = map_tile_is_water(&g_game->world_map, c->x + dx, c->y + dy);
        if (water != (job == COLONIZE_JOB_FISHERMAN)) {
          printf("ERR plot %d is %s: job %d does not work there (fisherman = %d)\n", tile, water ? "water" : "land",
                 job, COLONIZE_JOB_FISHERMAN);
          return true;
        }
        if (water && !colony_yield_colony_has_docks(&g_game->colonies, c)) {
          printf("ERR plot %d is water and %s has no Docks (@NODOCKS)\n", tile, c->name);
          return true;
        }
      }
      const int tribe = colonies_field_tile_delta(atoi(argv[3]), &dx, &dy) && g_game->col1.tribe
        ? colonies_indian_claim_tribe_from_w(&w, g_game->human_nation, c->x, c->y, c->x + dx, c->y + dy)
        : -1;
      if (tribe >= 0 &&
          ai_contact_indian_has_peace(&g_game->col1, g_game->col1.tribe[tribe].nation_id, g_game->human_nation)) {
        /* Run the screen's own plot drop, which asks @INDIANLAND (respect / offer /
         * take): answer with `choose`, then send `field` again for the job. */
        if (!g_game->in_colony || g_game->colony_view_id != id) {
          game_enter_colony(g_game, id);
          flush_frames(10);
        }
        game_colony_select_colonist(g_game, a2);
        game_colony_area_tile_drop(g_game, colonies_get_mut(&g_game->colonies, id),
                                   g_game->world_map_ok ? &g_game->world_map : NULL, tile);
        printf("NATIVE LAND plot %d: answer @INDIANLAND with `choose`, then `field` again for the job\n", tile);
        ok = flush_frames(10);
        return ok;
      }
    }
    const bool done = op[0] == 'f' ? colonies_assign_field_w(&w, id, a2, atoi(argv[3]), atoi(argv[4]))
                                   : colonies_assign_workplace(&g_game->colonies, id, a2, atoi(argv[3]));
    if (!done) {
      printf("ERR %s refused\n", op);
    }
    print_colony_food(id);
    ok = flush_frames(2);
  } else if (strcmp(op, "admit") == 0 && argc > 1) {
    /* admit UID: unit UID standing on one of its colonies joins it (the colony
     * screen's fence-to-colony drop; the fence row only draws the first few units).
     * Prints the new colonist index for `work` / `field`. */
    const ColonizeUnit* u = units_get(&g_game->units, a1);
    const int cid = u ? colonies_id_at(&g_game->colonies, u->x, u->y) : -1;
    const ColonizeWorld w = game_world(g_game);
    const int ci = cid >= 0 ? colonies_admit_unit_w(&w, cid, a1) : -1;
    if (ci < 0) {
      printf("ERR admit refused\n");
    } else {
      printf("ADMIT colonist %d\n", ci);
      print_colony_food(cid);
    }
    ok = flush_frames(2);
  } else if (strcmp(op, "eject") == 0 && argc > 3) {
    /* eject N CI ROLE: colonist CI of colony N leaves as ROLE (COLONIZE_EJECT_*, 0 colonist),
     * the colony screen's colonist-to-fence drop (unreachable when the fence row is full),
     * through the screen's own gates (game_colony_request_eject: Stockade floor, @SIEGE,
     * @ABANDON on the last colonist, answered with `choose`). Opens the colony screen. */
    if (a1 < 0 || a1 >= COLONIZE_COLONIES_MAX || !g_game->colonies.colonies[a1].active ||
        g_game->colonies.colonies[a1].nation_id != g_game->human_nation) {
      printf("ERR no colony %d of yours\n", a1);
      return true;
    }
    const ColonizeColony* c = &g_game->colonies.colonies[a1];
    if (a2 < 0 || a2 >= c->colonist_count) {
      printf("ERR no colonist %d in colony %d\n", a2, a1);
      return true;
    }
    const bool opened = !g_game->in_colony || g_game->colony_view_id != c->id;
    if (opened) {
      game_enter_colony(g_game, c->id);
      flush_frames(10);
    }
    const int before = c->colonist_count;
    game_colony_request_eject(g_game, a2, atoi(argv[3]));
    ok = flush_frames(2);
    if (!c->active || c->colonist_count < before) {
      printf("EJECT unit %d%s\n", g_game->colony_screen.selected_outside_unit,
             c->active ? "" : " (colony abandoned)");
    } else if (g_game->ai_popups.open && g_game->ai_popups.current.choice_count == 0) {
      /* A refusal message (@KEEPSTOCKADE: a fortified colony keeps 3, @SIEGE): say why
       * and close it, or the next command hits it (C12 eject loop). */
      char why[AI_POPUP_BODY_LEN];
      snprintf(why, sizeof(why), "%s", g_game->ai_popups.current.body);
      for (char* q = why; *q; ++q) {
        *q = *q == '\n' ? ' ' : *q;
      }
      print_new_log();
      tap(SDLK_RETURN, -1, 0);
      ok = flush_frames(10);
      printf("ERR eject refused: %s\n", why);
      if (ok && opened && g_game->in_colony && !g_game->ai_popups.open) {
        tap(SDLK_ESCAPE, -1, 0); /* leave the screen this command opened */
        ok = flush_frames(5);
      }
    } else if (g_game->ai_popups.open) {
      printf("EJECT asks: answer the popup\n");
    } else {
      printf("ERR eject refused\n");
    }
  } else if (strcmp(op, "equip") == 0 && argc > 2) {
    /* equip UID ROLE: the colony screen's outside-unit role menu (COLONIZE_EJECT_*: 4 dragoon),
     * for a unit standing on one of its colonies; the screen row only shows the first few. */
    const ColonizeUnit* u = units_get(&g_game->units, a1);
    const int cid = u ? colonies_id_at(&g_game->colonies, u->x, u->y) : -1;
    ColonizeColony* c = cid >= 0 ? colonies_get_mut(&g_game->colonies, cid) : NULL;
    if (!c || !game_colony_apply_outside_role(&g_game->colonies, c, &g_game->units, a1, a2)) {
      printf("ERR equip refused\n");
    }
    ok = flush_frames(2);
  } else if (strcmp(op, "export") == 0 && argc > 2) {
    /* export N CARGO: toggle CARGO on colony N's Custom House checklist (the colony
     * screen's Custom House popup row). */
    if (a1 < 0 || a1 >= COLONIZE_COLONIES_MAX || !g_game->colonies.colonies[a1].active ||
        g_game->colonies.colonies[a1].nation_id != g_game->human_nation) {
      printf("ERR no colony %d of yours\n", a1);
      return true;
    }
    ColonizeColony* c = &g_game->colonies.colonies[a1];
    if (!colonies_toggle_custom_house_cargo(&g_game->colonies, c->id, a2)) {
      printf("ERR export refused\n");
    }
    printf("EXPORT %s cargo %d %s\n", c->name, a2,
           europe_custom_house_cargo_enabled(c->custom_house_bits, a2) ? "on" : "off");
    ok = flush_frames(2);
  } else if (strcmp(op, "export") == 0 && argc == 2) {
    /* export N: list the checklist, so a toggle never flips a row that was already on
     * (campaign 13 D14, campaign 14: tobacco / cotton / silver default on). */
    if (a1 < 0 || a1 >= COLONIZE_COLONIES_MAX || !g_game->colonies.colonies[a1].active ||
        g_game->colonies.colonies[a1].nation_id != g_game->human_nation) {
      printf("ERR no colony %d of yours\n", a1);
      return true;
    }
    const ColonizeColony* c = &g_game->colonies.colonies[a1];
    printf("EXPORT %s on:", c->name);
    for (int i = 0; i < (int)COLONIZE_COL1_CARGO_TYPES; ++i) {
      if (europe_custom_house_cargo_enabled(c->custom_house_bits, i)) {
        printf(" %d %s", i, reports_cargo_display_name(i));
      }
    }
    printf("\n");
  } else if ((strcmp(op, "load") == 0 && argc > 2) || (strcmp(op, "unload") == 0 && argc > 1)) {
    /* load UID CARGO [AMT] / unload UID [CARGO]: cargo between a transport and the colony
     * it stands in, as the colony screen's dock drags do (unload: every hold, or every hold
     * of CARGO; the warehouse-full excess stays aboard). */
    const ColonizeUnit* u = units_get(&g_game->units, a1);
    const int cid = u && u->nation_id == g_game->human_nation ? colonies_id_at(&g_game->colonies, u->x, u->y) : -1;
    if (cid < 0) {
      printf("ERR %s: unit %d is not in a colony of yours\n", op, a1);
      return true;
    }
    int moved = 0;
    if (op[0] == 'l') {
      /* units_load_goods puts the whole remainder in ONE new hold (FUN_15eb_30b8, no
       * 100 clamp); the screen drag never passes more than 100, so load in hold-sized
       * steps (C12: `load UID lumber 300` made a 300 hold that unload then refused). */
      for (int left = argc > 3 ? atoi(argv[3]) : 100, step; left > 0; left -= step) {
        step = colonies_transfer_to_unit(&g_game->colonies, cid, &g_game->units, a1, a2, left < 100 ? left : 100);
        moved += step;
        if (step <= 0) {
          break;
        }
      }
    } else {
      bool full = false;
      for (int h = COLONIZE_UNIT_CARGO_MAX - 1; h >= 0; --h) {
        if (u->hold_goods_amount[h] > 0 && (argc < 3 || u->hold_goods_type[h] == a2)) {
          moved += colonies_transfer_from_unit(&g_game->colonies, cid, &g_game->units, a1, h, &full);
        }
      }
    }
    printf("%s %d moved %d\n", op[0] == 'l' ? "LOAD" : "UNLOAD", a1, moved);
    /* The colony screen's drag asks @WAREHOUSEFULL first; this path does not, so say
     * what the turn end will throw away (campaign 11 lost 100 tools this way). */
    const ColonizeColony* wc = colonies_get(&g_game->colonies, cid);
    for (int c = 1; op[0] == 'u' && wc && c < COLONIZE_CARGO_COUNT; ++c) {
      const int cap = colonies_warehouse_capacity(&g_game->colonies, wc, c);
      if (cap > 0 && wc->stock[c] > cap) {
        printf("WARN %s %s %d over the warehouse cap %d: the excess spoils at turn end (load it back)\n",
               wc->name, reports_cargo_display_name(c), wc->stock[c], cap);
      }
    }
    ok = flush_frames(2);
  } else if (strcmp(op, "build") == 0 && argc > 1) {
    /* build N BID [queue]: colony N's construction pick, as a click (or a Shift-click with
     * `queue`) on that build-menu row does; BID = @BUILDING row or unit code (42 artillery,
     * 43 wagon train ...). Opens the colony screen; `key Escape` closes it. */
    if (a1 < 0 || a1 >= COLONIZE_COLONIES_MAX || !g_game->colonies.colonies[a1].active ||
        g_game->colonies.colonies[a1].nation_id != g_game->human_nation) {
      printf("ERR no colony %d of yours\n", a1);
      return true;
    }
    if (game_ai_popup_tag(g_game) >= 0) {
      ok = close_message_popups();
    }
    if (game_ai_popup_tag(g_game) >= 0) {
      /* C22: the build Escape answered an open village popup (scout lost its visit). */
      printf("ERR %s: popup tag %d is open; answer it with `choose` first\n", op, game_ai_popup_tag(g_game));
      return true;
    }
    /* The build menu lists only FUN_15eb_3650's available rows (no owned building,
     * no cut row 10/11/0x1e): refuse anything else, as a click could not pick it. */
    const ColonizeColony* bc = &g_game->colonies.colonies[a1];
    const ColoniesBuildableOpts bo = game_colony_buildable_opts(g_game);
    int ids[96];
    const int n = colonies_list_buildable(&g_game->colonies, bc->id, ids, 96, &bo);
    bool listed = false;
    for (int i = 0; i < n; ++i) {
      listed = listed || ids[i] == a2;
    }
    if (!listed || argc < 3) {
      if (argc > 2) {
        printf("ERR build %d not in %s's build menu (%s)\n", a2, bc->name,
               a2 >= 0 && a2 < g_game->colonies.building_type_count && bc->has_building[a2]
                 ? "already built" : "cut row, prerequisite, population or founding father");
      }
      /* The menu's rows, so the next try needs no lookup (C12-O3). */
      printf("BUILDABLE %s:", bc->name);
      for (int i = 0; i < n; ++i) {
        const char* nm = NULL;
        if (ids[i] >= 0 && ids[i] < g_game->colonies.building_type_count) {
          nm = g_game->colonies.building_types[ids[i]].name;
        } else {
          colonies_unit_build_info(ids[i], &nm, NULL, NULL);
        }
        /* FUN_15eb_3650 keeps the current project listed after it is built (the menu's
         * "(COMPLETE)" row, colonies_build_keeps_current): say so (c13 D5, c14 D3). */
        const bool done = ids[i] >= 0 && ids[i] < g_game->colonies.building_type_count && bc->has_building[ids[i]];
        printf(" %d %s%s;", ids[i], nm ? nm : "?", done ? " (COMPLETE: pick the next build)" : "");
      }
      printf("\n");
      /* A colony screen left open stalls the next `auto` / `endturn`. */
      if (g_game->in_colony && g_game->colony_view_id == bc->id && !g_game->ai_popups.open) {
        tap(SDLK_ESCAPE, -1, 0);
        ok = flush_frames(5);
      }
      print_new_log();
      fflush(stdout);
      return ok;
    }
    const bool was_in = g_game->in_colony;
    game_enter_colony(g_game, bc->id);
    flush_frames(10);
    if (argc > 3 && strcmp(argv[3], "queue") == 0) {
      game_colony_queue_construction(g_game, a2);
    } else {
      game_colony_commit_construction(g_game, a2);
    }
    printf("BUILD %s now %d", g_game->colonies.colonies[a1].name,
           g_game->colonies.colonies[a1].building_in_production);
    for (int q = 0; q < g_game->colonies.colonies[a1].build_queue_count; ++q) {
      printf("%s%d", q ? " " : " queue ", g_game->colonies.colonies[a1].build_queue[q]);
    }
    printf("\n");
    ok = flush_frames(2);
    /* Leave the screen this command opened (it used to stay up and stall `auto`). */
    if (ok && !was_in && g_game->in_colony && !g_game->ai_popups.open) {
      tap(SDLK_ESCAPE, -1, 0);
      ok = flush_frames(5);
    }
  } else if (strcmp(op, "buybuild") == 0 && argc > 1) {
    /* buybuild N [yes]: the colony screen's BUY button for colony N's current project.
     * Prints the cost line and the Never mind / Complete it choice; `yes` answers
     * Complete it and closes the screen, else answer with `choose` and `key Escape`. */
    if (a1 < 0 || a1 >= COLONIZE_COLONIES_MAX || !g_game->colonies.colonies[a1].active ||
        g_game->colonies.colonies[a1].nation_id != g_game->human_nation) {
      printf("ERR no colony %d of yours\n", a1);
      return true;
    }
    if (game_ai_popup_tag(g_game) >= 0) {
      ok = close_message_popups();
    }
    if (game_ai_popup_tag(g_game) >= 0) {
      printf("ERR %s: popup tag %d is open; answer it with `choose` first\n", op, game_ai_popup_tag(g_game));
      return true;
    }
    const bool was_in = g_game->in_colony;
    game_enter_colony(g_game, g_game->colonies.colonies[a1].id);
    flush_frames(10);
    game_request_buy_construction_confirm(g_game);
    ok = flush_frames(5);
    print_new_log();
    const AiPopupState* bp = &g_game->ai_popups;
    if (ok && bp->open && bp->current.choice_count >= 2) {
      if (argc > 2 && strcmp(argv[2], "yes") == 0) {
        tap(bp->selection < 1 ? SDLK_DOWN : SDLK_RETURN, -1, 0);
        ok = flush_frames(3);
        if (ok && g_game->ai_popups.open && g_game->ai_popups.selection == 1) {
          tap(SDLK_RETURN, -1, 0);
          ok = flush_frames(5);
        }
        print_new_log();
        printf("BUYBUILD %s project %d hammers %d\n", g_game->colonies.colonies[a1].name,
               g_game->colonies.colonies[a1].building_in_production, g_game->colonies.colonies[a1].hammers);
        if (ok && !was_in && g_game->in_colony && !g_game->ai_popups.open) {
          tap(SDLK_ESCAPE, -1, 0);
          ok = flush_frames(5);
        }
      }
    } else if (ok && bp->open) {
      /* Cost line only (@NOTENOUGH-style message, no Complete row): too little gold.
       * Close it and the screen we opened (campaign 13 D13 left both up). */
      printf("ERR buybuild: no Complete choice (too little gold?)\n");
      tap(SDLK_RETURN, -1, 0);
      ok = flush_frames(5);
      if (ok && !was_in && g_game->in_colony && !g_game->ai_popups.open) {
        tap(SDLK_ESCAPE, -1, 0);
        ok = flush_frames(5);
      }
    } else if (ok && !was_in && g_game->in_colony && !bp->open) {
      printf("ERR buybuild: nothing to buy in %s\n", g_game->colonies.colonies[a1].name);
      tap(SDLK_ESCAPE, -1, 0);
      ok = flush_frames(5);
    }
  } else if (strcmp(op, "plan") == 0 && argc > 3) {
    /* plan X Y clear|plow|road: VIEW Plan Pioneer toggle on tile X,Y (pioneer_plan.h). */
    const uint8_t bit = strcmp(argv[3], "clear") == 0 ? PIONEER_PLAN_CLEAR
                      : strcmp(argv[3], "plow") == 0 ? PIONEER_PLAN_PLOW : PIONEER_PLAN_ROAD;
    const ColonizeWorld w = game_world(g_game);
    if (!pioneer_plan_enabled()) {
      printf("ERR plan: mods.pioneer_plan is off\n");
    } else if (!pioneer_plan_toggle(&w, g_game->human_nation, a1, a2, bit)) {
      printf("ERR plan (%d,%d) %s refused\n", a1, a2, argv[3]);
    } else {
      printf("PLAN (%d,%d) bits %u\n", a1, a2, pioneer_plan_at(a1, a2));
    }
  } else if (strcmp(op, "fog") == 0) {
    /* Exploration check: every land tile the human has not seen (the playable
     * interior only), counted per 8x8 block so a scout can be aimed at it. */
    const ColonizeWorldMap* m = &g_game->world_map;
    int blocks[32][32] = {{0}};
    int total = 0;
    for (int y = 1; y + 1 < m->height; ++y) {
      for (int x = 1; x + 1 < m->width; ++x) {
        const int base = m->terrain[(size_t)y * m->width + x] & 0x1f;
        if (base == T_OCEAN || base == T_HIGH_SEAS || map_tile_seen_by(m, x, y, g_game->human_nation)) {
          continue;
        }
        ++total;
        /* `fog N X Y R`: list the tiles within R of X,Y instead of the first 40 (C22). */
        const bool near = argc > 4 && abs(x - a2) <= atoi(argv[4]) && abs(y - atoi(argv[3])) <= atoi(argv[4]);
        if (argc > 4 ? near : total <= 40) {
          printf("FOGTILE %d,%d cont %d\n", x, y, map_continent_id_at(m, x, y));
        }
        if (y / 8 < 32 && x / 8 < 32) {
          ++blocks[y / 8][x / 8];
        }
      }
    }
    printf("FOG %d unseen land tiles\n", total);
    if (argc > 4) {
      /* Land Go To only reaches its own continent (a refused route spends the turn's moves). */
      printf("FOG continent at %d,%d: %d\n", a2, atoi(argv[3]), map_continent_id_at(m, a2, atoi(argv[3])));
    }
    int shown = 0;
    const int limit = argc > 1 ? a1 : 20;
    for (int by = 0; by < 32 && shown < limit; ++by) {
      for (int bx = 0; bx < 32 && shown < limit; ++bx) {
        if (blocks[by][bx] > 0) {
          printf("FOG %d,%d %d\n", bx * 8, by * 8, blocks[by][bx]);
          ++shown;
        }
      }
    }
  } else if (strcmp(op, "world") == 0) {
    /* Whole map, one char a tile: ~ water, C/c own/foreign colony, V village,
     * ? rumour, n/# hill/mountain, else the terrain letter as in `map`. */
    const ColonizeWorldMap* m = &g_game->world_map;
    for (int y = 0; y < m->height; ++y) {
      char row[256];
      int n = 0;
      for (int x = 0; x < m->width && n < 250; ++x) {
        char c = ' ';
        if (map_tile_seen_by(m, x, y, g_game->human_nation)) {
          const uint8_t t = m->terrain[(size_t)y * m->width + x];
          const int base = t & 0x1f;
          c = (base == T_OCEAN || base == T_HIGH_SEAS) ? '~' : base == T_ARCTIC ? 'a' : "tdprgsmw"[base & 7];
          if (base < T_ARCTIC && (base & T_FOREST_BIT)) {
            c = (char)(c - 32);
          }
          if (t & F_MOUNTAIN) {
            c = '#';
          } else if (t & F_HILL) {
            c = 'n';
          }
          if (map_tile_has_city(m, x, y)) {
            c = 'V';
          }
          for (int i = 0; i < COLONIZE_COLONIES_MAX; ++i) {
            const ColonizeColony* col = &g_game->colonies.colonies[i];
            if (col->active && col->x == x && col->y == y) {
              c = col->nation_id == g_game->human_nation ? 'C' : 'c';
            }
          }
          if (map_tile_has_rumour(m, x, y)) {
            c = '?';
          }
        }
        row[n++] = c;
      }
      row[n] = '\0';
      printf("W%3d %s\n", y, row);
    }
  } else if (strcmp(op, "villages") == 0) {
    /* villages [R [X Y]]: every seen native settlement (within R of the cursor or X,Y):
     * tribe, capital, chief visited, mission (nation, J = Jesuit), village tension and the
     * tribe's alarm toward you (75+ = hostile). Read from the save state, like `colonies`. */
    const ColonizeCol1Save* c1 = &g_game->col1;
    const int me = g_game->human_nation;
    const int r = a1 > 0 ? a1 : 9999;
    const int cx = argc > 3 ? a2 : g_game->map_cursor_x, cy = argc > 3 ? atoi(argv[3]) : g_game->map_cursor_y;
    for (int i = 0; g_game->col1_ok && c1->tribe && i < c1->head.tribe_count && me >= 0 && me < 4; ++i) {
      const ColonizeCol1Tribe* t = &c1->tribe[i];
      const int ni = t->nation_id - 4;
      if (ni < 0 || ni >= (int)COLONIZE_COL1_INDIAN_COUNT || abs(t->x - cx) > r || abs(t->y - cy) > r ||
          !map_tile_seen_by(&g_game->world_map, t->x, t->y, me)) {
        continue;
      }
      char mission[8] = "-";
      if (t->mission != COL1_TRIBE_MISSION_NONE) {
        snprintf(mission, sizeof(mission), "%d%s", t->mission & COL1_TRIBE_MISSION_NATION_MASK,
                 (t->mission & COL1_TRIBE_MISSION_JESUIT_BIT) ? "J" : "");
      }
      printf("VILLAGE (%d,%d) %s%s%s%s pop %d mission %s tension %d alarm %d\n", t->x, t->y,
             reports_tribe_display_name(ni), t->state.capital ? " capital" : "", t->state.scouted ? " visited" : "",
             t->state.learned ? " taught" : "", t->population, mission, col1_tribe_attitude(t, me),
             c1->indian[ni].alarm_by_player[me]);
    }
  } else if (strcmp(op, "rumours") == 0) {
    /* Every seen rumour tile: terrain letter as in `map`, h = hill, m = mountain. */
    const ColonizeWorldMap* m = &g_game->world_map;
    for (int y = 0; y < m->height; ++y) {
      for (int x = 0; x < m->width; ++x) {
        if (map_tile_has_rumour(m, x, y) && map_tile_seen_by(m, x, y, g_game->human_nation)) {
          const uint8_t t = m->terrain[(size_t)y * m->width + x];
          const int base = t & 0x1f;
          char c = "tdprgsmw"[base & 7];
          if (base < T_ARCTIC && (base & T_FOREST_BIT)) {
            c = (char)(c - 32);
          }
          printf("RUMOUR (%d,%d) %c%s\n", x, y, c, (t & F_MOUNTAIN) ? " m" : (t & F_HILL) ? " h" : "");
        }
      }
    }
  } else if (strcmp(op, "res") == 0) {
    /* Seen special resources within R (default 8) of the cursor or X,Y. */
    static const char* const k_res[14] = {"depleted", "oasis", "wheat", "cotton", "tobacco", "sugar",
                                          "minerals", "fish", "beaver", "game", "timber", "?11",
                                          "silver", "ore"};
    const ColonizeWorldMap* m = &g_game->world_map;
    const int r = a1 > 0 ? a1 : 8;
    const int cx = argc > 3 ? a2 : g_game->map_cursor_x, cy = argc > 3 ? atoi(argv[3]) : g_game->map_cursor_y;
    for (int y = cy - r; y <= cy + r; ++y) {
      for (int x = cx - r; x <= cx + r; ++x) {
        if (x < 0 || y < 0 || x >= m->width || y >= m->height || !map_tile_seen_by(m, x, y, g_game->human_nation)) {
          continue;
        }
        const int t = map_resource_type_for_yield(m, x, y);
        if (t >= 0 && t < 14) {
          printf("RES (%d,%d) %s\n", x, y, k_res[t]);
        }
      }
    }
  } else if (strcmp(op, "near") == 0 && argc > 2) {
    print_near(a1, a2, argc > 3 ? atoi(argv[3]) : 2);
  } else if (strcmp(op, "map") == 0) {
    print_map(a1 > 0 ? a1 : 8, argc > 3 ? a2 : g_game->map_cursor_x,
              argc > 3 ? atoi(argv[3]) : g_game->map_cursor_y);
  } else if (strcmp(op, "advise") == 0) {
    print_advise();
  } else if (strcmp(op, "colonies") == 0) {
    print_colonies();
  } else if (strcmp(op, "govern") == 0) {
    /* MOD_COLONY_GOVERNOR's end-of-turn pass now, without ending the turn.
     * `govern G` first hands every human colony governor G, and turns the
     * mod on for the campaign if it is off (else the pass does nothing). */
    if (argc > 1 && !mods_on(MOD_COLONY_GOVERNOR)) {
      mods_campaign_set(mods_campaign_mask() | (1u << MOD_COLONY_GOVERNOR));
      printf("NOTE mods.colony_governor turned on for this campaign\n");
    }
    for (int i = 0; argc > 1 && i < COLONIZE_COLONIES_MAX; ++i) {
      ColonizeColony* c = &g_game->colonies.colonies[i];
      if (c->active && c->nation_id == g_game->human_nation) {
        c->governor = a1;
      }
    }
    const ColonizeWorld w = game_world(g_game);
    colony_governor_run_nation_w(&w, g_game->human_nation);
  } else if (strcmp(op, "nestedpick") == 0) {
    set_nested_pick(rest);
  } else if (strcmp(op, "sync") == 0) {
    g_skip_keys = false;
    g_key_unit = -1;
    printf("@@ %s\n", argc > 1 ? argv[1] : "");
  } else if (strcmp(op, "quit") == 0) {
    return false;
  } else {
    printf("ERR bad command %s\n", op);
  }
  print_new_log();
  if (!ok) {
    printf("GAME QUIT\n");
  }
  fflush(stdout);
  return ok;
}

int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: play_driver DIR [--load SAVE] [--seed N] [--live-ticks]\n");
    return 2;
  }
  snprintf(g_dir, sizeof(g_dir), "%s", argv[1]);
  /* Play as opencol does: the test runner's constructor turns the tolerated
   * DOS bugs on for goldens (port_bugs.md #1370, TB-2 ship switch). */
  dos_buggy_behavior_set(false);
  const char* load = NULL;
  bool seed_set = false;
  uint32_t seed = 0;
  bool live_ticks = false;
  for (int i = 2; i < argc; ++i) {
    if (strcmp(argv[i], "--live-ticks") == 0) {
      live_ticks = true;
    } else if (i + 1 < argc && strcmp(argv[i], "--load") == 0) {
      load = argv[++i];
    } else if (i + 1 < argc && strcmp(argv[i], "--seed") == 0) {
      seed = (uint32_t)strtoul(argv[++i], NULL, 0);
      seed_set = true;
    }
  }
  {
    const char* multi = getenv("COLONIZE");
    new_game_set_multi_enabled(multi && strcasecmp(multi, "MULTI") == 0);
  }
  char path[700], saves[600];
  snprintf(saves, sizeof(saves), "%s/saves", g_dir);
  mkdir(g_dir, 0755);
  mkdir(saves, 0755);
  snprintf(path, sizeof(path), "%s/shots", g_dir);
  mkdir(path, 0755);
  diag_init(argc, argv); /* opencol.log next to the binary (tools/play.py runs a copy in DIR/bin) */
  snprintf(path, sizeof(path), "%s/settings.json", g_dir);
  FILE* sf = fopen(path, "r");
  if (sf) {
    fclose(sf);
  } else if ((sf = fopen(path, "w")) != NULL) {
    fputs("{\"version\": 1, \"no_sound\": true, \"skip_intro\": true,\n"
          " \"debug\": {\"trace_autosaves\": true, \"logs\": true}}\n", sf);
    fclose(sf);
  }
  char err[256];
  if (!settings_init(path, err, sizeof(err))) {
    fprintf(stderr, "settings: %s\n", err);
  }
  diag_set_info_enabled(settings_get()->debug_logs);
  units_set_unlimited(settings_get()->unlimited_units);
  colonies_set_unlimited(settings_get()->unlimited_colonies);

  /* Mod text (data/mods), as opencol run from the repo root: without it every
   * data-driven mod (late_fathers, kings_audience, ...) silently runs as off. */
  assets_set_mod_data_dir("./data/mods");
  screen_geom_set(SCREEN_BASE_W, SCREEN_BASE_H);
  ColonizeGameConfig cfg = {
    .data_dir = "./COLONIZE", .save_dir = saves, .rng_seed = seed, .rng_seed_set = seed_set,
    .debug_logs = settings_get()->debug_logs, .debug_logs_set = true,
    .show_building_rects = settings_get()->show_building_rects, .show_building_rects_set = true,
  };
  if (seed_set) {
    dos_rng_set_tick_word((int32_t)(seed & 0x7fffu));
  }
  dos_rng_set_live_ticks(!seed_set || live_ticks); /* same as main.c */
  dos_rng_set_synth_ticks(seed_set && live_ticks);
  g_game = game_create(&cfg);
  if (!g_game || !game_assets_ok(g_game)) {
    fprintf(stderr, "no COLONIZE/ assets (run from the repo root)\n");
    return 1;
  }
  if (load && !game_load_col1_file(g_game, load, err, sizeof(err))) {
    fprintf(stderr, "cannot load %s: %s\n", load, err);
    return 1;
  }
  game_set_platform(g_game, &g_p);
  static uint8_t pixels[SCREEN_BASE_W * SCREEN_BASE_H];
  g_fb = (ColonizeFramebuffer8){.width = SCREEN_BASE_W, .height = SCREEN_BASE_H, .pixels = pixels};
  for (int i = 0; i < 30; ++i) {
    run_frame();
  }
  g_at = g_p.frame;
  print_status();
  print_new_log();
  printf("@@ ready\n");
  fflush(stdout);
  char line[1024];
  while (fgets(line, sizeof(line), stdin) && command(line)) {
  }
  game_destroy(g_game);
  diag_shutdown();
  return 0;
}
