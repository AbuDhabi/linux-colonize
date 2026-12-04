#ifndef COLONIZE_EUROPE_H
#define COLONIZE_EUROPE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core/col1_save_layout.h"
#include "core/pik.h"
#include "core/ss.h"
#include "core/units_cargo.h"
#include "core/world.h"

#define EUROPE_CARGO_MAX 16
/* Europe status-line ring (DOS DS:0x2d54 lines produced by a sale). */
#define EUROPE_BAR_EVENT_MAX 8
#define EUROPE_BAR_EVENT_LEN 96
/* EUROPE_DOCK_MAX -- see docs/europe.md#europe_dock_max */
#define EUROPE_DOCK_MAX 1024 /* > the 300-unit DOS cap; see docs/europe.md */
#define EUROPE_CLASS_MAX 8
#define EUROPE_HARBOR_MAX 1024 /* per lane; > the 300-unit DOS cap */
/* Europe park tile: DOS parks nation n's dock/harbor units at the byte
 * (n - 0x14) = EUROPE_PARK_XY + n in both coordinates (FUN_38fd_0718 raw
 * 59133); the port's own dock mirror units sit at the nation-0 value
 * (EUROPE_PARK_XY, EUROPE_PARK_XY). port_bugs.md #1111. */
#define EUROPE_PARK_XY 236
#define EUROPE_SHIP_CARGO_MAX 6 /* matches COLONIZE_UNIT_CARGO_MAX */
#define EUROPE_POOL_SIZE 3
#define EUROPE_TRAIN_MAX 24
#define EUROPE_PURCHASE_MAX 8
#define EUROPE_DOCK_MENU_MAX 12 /* GAME.TXT @ARMOPTIONS row count */

/* @ARMOPTIONS row ids, 1-based, exactly DOS's switch order. */
#define EUROPE_ARM_ROW_NO_BOARD 1
#define EUROPE_ARM_ROW_BOARD 2
#define EUROPE_ARM_ROW_TO_FRONT 3
#define EUROPE_ARM_ROW_BUY_MUSKETS 4
#define EUROPE_ARM_ROW_SELL_MUSKETS 5
#define EUROPE_ARM_ROW_BUY_TOOLS 6
#define EUROPE_ARM_ROW_SELL_TOOLS 7
#define EUROPE_ARM_ROW_BUY_HORSES 8
#define EUROPE_ARM_ROW_SELL_HORSES 9
#define EUROPE_ARM_ROW_BLESS 10
#define EUROPE_ARM_ROW_UNBLESS 11
#define EUROPE_ARM_ROW_NO_CHANGES 12

/* Quantities DOS moves per row (38fd:408b / 40ea / 4131). */
#define EUROPE_ARM_MUSKETS 50
#define EUROPE_ARM_TOOLS 100
#define EUROPE_ARM_HORSES 50

/*
 * Layout calibrated to EUROPE.PIK / original_screenshots/europe/ (320×200).
 * Transit boxes sit on the water; holds under Loading; market along the bottom.
 */
#define EUROPE_TOP_BAR_H 7 /* FUN_38fd_55b6 FUN_281f_00a6(0, 0, 0x140, 7) */
#define EUROPE_TOP_SEPARATOR_Y EUROPE_TOP_BAR_H

#define EUROPE_EXPECTED_X 2
#define EUROPE_EXPECTED_Y 118
#define EUROPE_EXPECTED_W 70 /* (2,118)–(72,160); shares edge with Bound */
#define EUROPE_EXPECTED_H 42
#define EUROPE_BOUND_X 72
#define EUROPE_BOUND_Y 118
#define EUROPE_BOUND_W 70 /* (72,118)–(142,160) */
#define EUROPE_BOUND_H 42
#define EUROPE_LOADING_X 144
#define EUROPE_LOADING_Y 118
#define EUROPE_LOADING_W 78 /* (144,118)–(222,160) */
#define EUROPE_LOADING_H 42
#define EUROPE_TRANSIT_HEADER_LINES 2
/* Same painted 9×12 interiors / 12px pitch as colony transport (EUROPE.PIK). */
#define EUROPE_HOLD_X 148
#define EUROPE_HOLD_Y 165
#define EUROPE_HOLD_W 9
#define EUROPE_HOLD_H 12
#define EUROPE_HOLD_PITCH 12
#define EUROPE_HOLD_MAX 6
#define EUROPE_ICON_EMPTY_HOLD 122 /* ICONS.SS — closed hold cover (colony transport) */
/* EUROPE_DOCK_X dock layout -- see docs/europe.md#europe_dock_x-dock-layout */
#define EUROPE_DOCK_X 233
#define EUROPE_DOCK_Y 138  /* upper quay row (FUN_38fd_146c tier 0) */
#define EUROPE_DOCK_Y2 161 /* lower quay row (tier 1) */
#define EUROPE_DOCK_PITCH 17
#define EUROPE_DOCK_ROW0 3 /* slots before the row wraps */
#define EUROPE_DOCK_ROW1 5
#define EUROPE_DOCK_UNIT_W 16
#define EUROPE_DOCK_UNIT_H 16
/* RECRUIT / PURCHASE / TRAIN column: FUN_38fd_1878 draws three FUN_38fd_1696
 * buttons at x 0x119 from y 0x59, each 0x25 wide and FONTTINY[0]+3 tall
 * (FUN_38fd_1660), stacked height+2 apart. Hit test: panel rect
 * (0x119,0x59,0x25,0x20) = FUN_38fd_1aba region 5, button =
 * clamp(mouse_y-0x59, 0, 0x20) / 0xb (raw 0x35344). */
#define EUROPE_BTN_X 0x119
#define EUROPE_BTN_Y 0x59
#define EUROPE_BTN_W 0x25
#define EUROPE_BTN_PANEL_H 0x20
#define EUROPE_BTN_PITCH 0xb /* hit-test divisor only; draw pitch is height+2 */
#define EUROPE_MARKET_X 0
#define EUROPE_MARKET_Y 179 /* EUROPE.PIK blue cargo strip */
#define EUROPE_MARKET_CELL 20 /* outer size; adjacent cells share the 1px border */
#define EUROPE_MARKET_PITCH 19
#define EUROPE_MARKET_H EUROPE_MARKET_CELL
#define EUROPE_CARGO_ICON_BASE 22
/* Grey (part-load) commodity icons; same split the map sidebar and the colony
 * transport pane already use — a hold shows the coloured icon only at a full
 * 100, the grey one below that (port_bugs.md). */
#define EUROPE_CARGO_GREY_BASE 38
#define EUROPE_CARGO_FULL 100
#define EUROPE_EXIT_X 306 /* same painted Exit as colony / EUROPE.PIK */
#define EUROPE_EXIT_Y 179
#define EUROPE_SCREEN_W 320
#define EUROPE_SCREEN_H 200

/* FUN_38fd_1696 unpressed bevel: top/left 0x39, bottom/right 0x30 (drawn
 * first, so the TR / BL corners take 0x39); label 0xf, hotkey (first char) 0xe. */
#define EUROPE_BTN_DARK 0x39
#define EUROPE_BTN_LIGHT 0x30

/* Voyage delays — Unverified vs DOS (manual: 1–4 turns; east usually shorter). */
/* FUN_48d3_0002: a crossing takes 1 turn; 2 when RNG(1,100)>89, the nation
 * has >2 ships and does not own Magellan (FF 5). Same roll both directions
 * (48d3_007a sail-to-Europe, 48d3_0346 sail-from-Europe). */
#define EUROPE_VOYAGE_TURNS_MAX 2

typedef struct EuropeCargoQuote {
  char name[32];
  int bid; /* port pays this when you sell */
  int ask; /* you pay this when you buy */
  /* @CARGO columns 0/1: new-campaign opening-bid band (FUN_38fd_6024
   * rolls RNG(start_lo..start_hi) per cargo; smell audit #55). */
  int start_lo;
  int start_hi;
  /* @CARGO dynamics — FUN_38fd_0058 / 1d80 / 1dfa. */
  int low;
  int high;
  int burden;
  int rise;
  int fall;
  int attrition;
  int volatility;
} EuropeCargoQuote;

/* EUROPE_DOCK_TYPE_* -- see docs/europe.md#europe_dock_type_ */
#define EUROPE_DOCK_TYPE_COLONISTS 0
#define EUROPE_DOCK_TYPE_SOLDIERS 1
#define EUROPE_DOCK_TYPE_PIONEERS 2
#define EUROPE_DOCK_TYPE_MISSIONARIES 3
#define EUROPE_DOCK_TYPE_DRAGOONS 4
#define EUROPE_DOCK_TYPE_SCOUTS 5
#define EUROPE_DOCK_TYPE_COUNT 6

typedef struct EuropeDockImmigrant {
  char name[40];
  int profession; /* NAMES.TXT @JOB index; -1 unknown */
  bool present;
  bool sentry; /* board next outbound ship (default true) */
  int dos_type; /* EUROPE_DOCK_TYPE_*; what the @ARMOPTIONS rows move around */
  /* Unit id of the (236,236) mirror unit behind this row; 0 = not linked yet
   * (bound lazily by europe_dock_mirror_unit_of) or no mirror (a row made by
   * recruit/train/purchase has none until capture writes one). */
  int mirror_unit_id;
  /* Tools a Pioneer row carries (DOS +0x3159 stays on the dock record); 0 =
   * the kit its type is given (europe_apply_dock_row_kit). */
  int tools;
  /* @UNIT row 11 (UNITS_KIND_ARTILLERY): an Artillery piece has no dos_type of
   * its own. Set from the unit's kind by the purchase and by each dock-push caller
   * that has one (never from the row's name). */
  bool artillery;
  /* Damage bit7 (+0x3148 0x80) of an Artillery record: DOS relinks the same
   * record onto the dock, so a damaged gun stays damaged in Europe. */
  bool damaged;
} EuropeDockImmigrant;

typedef struct EuropeRecruitClass {
  char name[40];
  int cost; /* @CLASS transport table (RE reference; dialog uses passage_gold) */
} EuropeRecruitClass;

typedef struct EuropePoolSlot {
  char name[40];
  int profession; /* @JOB index */
  bool filled;
} EuropePoolSlot;

typedef struct EuropeTrainOption {
  char expert_name[40];
  int job_index;
  int cost;
} EuropeTrainOption;

typedef struct EuropePurchaseOption {
  ColonizeUnitKind kind; /* @UNIT row identity — never a name-string key */
  char name[32]; /* display only; filled live from NAMES.TXT @UNIT */
  int gold;
  bool is_ship; /* false = artillery → docks */
} EuropePurchaseOption;

typedef struct EuropeHarborShip {
  int type_index; /* into ColonizeUnitPool types; -1 = purchased hull, see kind_plus1 */
  /* ColonizeUnitKind + 1 of a purchased hull (europe_purchase_commit has no
   * pool to resolve type_index with); 0 = unset. europe_ship_type_index. */
  int kind_plus1;
  char name[32];
  int cargo_types[EUROPE_SHIP_CARGO_MAX]; /* passenger unit type indices */
  int cargo_professions[EUROPE_SHIP_CARGO_MAX]; /* @JOB per passenger */
  /* EuropeHarborShip cargo_treasure_gold -- see docs/europe.md#europeharborship-cargo_treasure_gold */
  int cargo_treasure_gold[EUROPE_SHIP_CARGO_MAX];
  /* Tools a passenger carries (DOS +0x3159 rides on the unit record across the
   * lane); 0 = the kit its type is given on arrival. */
  int cargo_tools[EUROPE_SHIP_CARGO_MAX];
  /* A passenger Artillery's damage bit7 (+0x3148 0x80), carried like the tools. */
  bool cargo_damaged[EUROPE_SHIP_CARGO_MAX];
  int cargo_count;
  int hold_goods_type[EUROPE_SHIP_CARGO_MAX];
  int hold_goods_amount[EUROPE_SHIP_CARGO_MAX];
  int turns_left; /* 0 when in harbor; >0 while in transit */
  /* Total crossing length rolled at departure; 0 = unknown (loaded mid-voyage). TB-48 fix. */
  int voyage_turns;
  /* EuropeHarborShip departed_this_turn -- see docs/europe.md#europeharborship-departed_this_turn */
  bool departed_this_turn;
  int exit_x;
  int exit_y;
  bool exit_east; /* true = left via east edge (usually shorter) */
  /* EuropeHarborShip trade_route_plus1 -- see docs/europe.md#europeharborship-trade_route_plus1 */
  int trade_route_plus1;
  int trade_stop;
  /* A combat-damaged hull under repair in port (DOS +0x3148 bit7 on a 236+n
   * record, port_bugs.md #1381c): shown with the repair digit, cannot sail.
   * repair_counter is DOS +0x315a, ticked +1 per turn up to the @UNIT
   * defense column (europe_harbor_repair_tick). Harbor ships only. */
  bool damaged;
  int repair_counter;
  /* DOS +0x314a home colony the hull carries across the Atlantic (no lane
   * hop rewrites it), as ColonizeUnit.col1_origin + 1; 0 = unbound (0xff). */
  int origin_plus1;
  /* Hull +0x3148 bit 0x40: the Crown's @KINGFRIGATE gift (FUN_3844_00f2 raw
   * 58419). DOS never clears it (only FUN_1427_06b4's creation zero, raw
   * 7728), so it crosses every lane; the map unit gets it back on arrival. */
  bool royal_gift;
  /* Save provenance (col1_bridge, port_bugs.md #1572): DOS works on the hull's record in
   * place, so the import keeps the save record this hull was read from (index + 1; 0 =
   * made this session), its raw bytes and the pool unit the record followed (-1 = it was
   * the first record, 0 = none); capture writes it back there with its unmodelled bytes. */
  int col1_src_plus1;
  int col1_anchor_id;
  ColonizeCol1Unit col1_raw;
} EuropeHarborShip;

typedef enum EuropeHit {
  EUROPE_HIT_NONE = 0,
  EUROPE_HIT_HARBOR_SHIP,
  EUROPE_HIT_HOLD,
  EUROPE_HIT_MARKET,
  EUROPE_HIT_BTN_RECRUIT,
  EUROPE_HIT_BTN_PURCHASE,
  EUROPE_HIT_BTN_TRAIN,
  EUROPE_HIT_DOCK,
  EUROPE_HIT_EXPECTED,
  EUROPE_HIT_BOUND,
  EUROPE_HIT_EXIT
} EuropeHit;

typedef struct EuropeHitResult {
  EuropeHit kind;
  int index;
} EuropeHitResult;

typedef enum EuropeMenu {
  EUROPE_MENU_NONE = 0,
  EUROPE_MENU_RECRUIT,
  EUROPE_MENU_TRAIN,
  EUROPE_MENU_PURCHASE,
  EUROPE_MENU_DOCK
} EuropeMenu;

/*
 * Europe / home-port screen: market, docks, harbor + transit lanes,
 * recruit pool / train / purchase, buy/sell helpers.
 */
typedef struct EuropeScreen {
  ColonizePikImage background;
  bool background_ok;
  ColonizeSpriteSheet wood_tile; /* WOODTILE.SS remapped to Europe palette */
  bool wood_tile_ok;
  char port_city[48];
  char nation_name[48];
  char colony_region[48]; /* @COLONYNAME — "Bound For …" */
  int gold;
  int tax_percent;
  /* EuropeScreen current_crosses -- see docs/europe.md#europescreen-current_crosses */
  uint16_t current_crosses;
  uint16_t needed_crosses;
  bool crosses_immigrant_seen; /* true after at least one dock immigrant */
  uint16_t liberty_bells_pool;
  uint16_t liberty_bells_last_turn;
  EuropeCargoQuote cargo[EUROPE_CARGO_MAX];
  int cargo_count;
  /* FUN_38fd trade.nr[16] stand-in — volume traffic for rise/fall thresholds. */
  int16_t trade_nr[EUROPE_CARGO_MAX];
  EuropeRecruitClass classes[EUROPE_CLASS_MAX];
  int class_count;
  EuropeDockImmigrant dock[EUROPE_DOCK_MAX];
  int dock_count;
  EuropeHarborShip harbor[EUROPE_HARBOR_MAX];
  int harbor_ships;
  EuropeHarborShip expected[EUROPE_HARBOR_MAX];
  int expected_ships;
  EuropeHarborShip bound[EUROPE_HARBOR_MAX];
  int bound_ships;
  int selected_harbor; /* -1 none; index into harbor[] */
  int selected_market; /* cargo type highlight */
  /* DS:0xf9a: the panel F1 reads (FUN_38fd_4f6e raw 66119-66135): 0 market, 1 harbor
   * ships, 2 dock; set by the press on that panel, never reset. */
  int focus;
  /* DS:0x9e2c: dock[] row of the last press on the dock (FUN_38fd_3c86 raw 64104). */
  int dock_selected;
  EuropePoolSlot pool[EUROPE_POOL_SIZE];
  /* EuropeScreen pool_force_expert -- see docs/europe.md#europescreen-pool_force_expert */
  bool pool_force_expert;
  int recruit_passage; /* current dialog gold; see europe_compute_recruit_passage */
  /*
   * DOS Europe+6: recruit count this era, capped 180 (0xb4). Bumped only by
   * a real interactive Recruit (FUN_38fd_4884 tail, param_1==0&&param_2==0)
   * — NOT by crosses-driven dock immigrants (separate 0718 harbor-spawn
   * path). Cite: viceroy_unpacked.c 64778-64784.
   */
  uint8_t recruit_count;
  /* Cached 0-8 clamp of col1->head.difficulty (0x53a6); refreshed each EOT
   * tick so europe_recruit_from_pool can recompute passage without a col1
   * pointer. */
  uint8_t difficulty;
  /* EuropeScreen bound_nation -- see docs/europe.md#europescreen-bound_nation */
  uint8_t bound_nation;
  /* EuropeScreen bound_human -- see docs/europe.md#europescreen-bound_human */
  bool bound_human;
  EuropeTrainOption train[EUROPE_TRAIN_MAX];
  int train_count;
  EuropePurchaseOption purchase[EUROPE_PURCHASE_MAX];
  int purchase_count;
  EuropeMenu menu;
  int menu_selection; /* 0 = None / cancel for list menus */
  int menu_dock_index;
  /* EuropeScreen purchase_confirming -- see docs/europe.md#europescreen-purchase_confirming */
  bool purchase_confirming;
  int purchase_confirm_index;
  int purchase_confirm_cost;
  /* Debug log only: set by the confirm paths so europe_menu_close can tell a
   * cancel (Esc / click-away) from the close that follows a pick. */
  bool menu_answered;
  /* EuropeScreen dock_menu_label -- see docs/europe.md#europescreen-dock_menu_label */
  char dock_menu_label[EUROPE_DOCK_MENU_MAX][72];
  uint8_t dock_menu_row[EUROPE_DOCK_MENU_MAX];
  bool dock_menu_greyed[EUROPE_DOCK_MENU_MAX];
  int dock_menu_count;
  int last_exit_x;
  int last_exit_y;
  bool last_exit_east;
  bool last_exit_valid;
  /* EuropeScreen price_event_cargo -- see docs/europe.md#europescreen-price_event_cargo */
  int price_event_cargo[EUROPE_CARGO_MAX];
  int price_event_dir[EUROPE_CARGO_MAX];
  int price_event_count;
  bool open_on_dock; /* set when Expected→Harbor this tick */
  /* EuropeScreen docked_with_goods -- see docs/europe.md#europescreen-docked_with_goods */
  bool docked_with_goods;
  /* William Brewster: exclude Petty Criminals / Indentured Servants from pool. */
  bool brewster_no_criminals;
  /*
   * FUN_38fd_5e52 / 584a immigration pressure: +0x30 score, +0x2e accumulate.
   * Cite: europe_nation_eot.md phase 4–5.
   */
  /* Mirrors of needed_crosses / current_crosses after each 584a tick (compat). */
  int16_t immigration_score;
  int16_t immigration_pressure;
  /* EuropeScreen boycott_bitmap -- see docs/europe.md#europescreen-boycott_bitmap */
  uint16_t boycott_bitmap;
  /* Mirrors ColonizeCol1Nation.artillery_count (nation+0x1e) for the human —
   * DOS FUN_38fd_4b50 prices Artillery (type 0xb) at base + count*100 and
   * bumps the count on every purchase. Synced by col1_bridge apply/capture. */
  int artillery_bought;
  char status[160];
  /* EuropeScreen bar_event -- see docs/europe.md#europescreen-bar_event */
  char bar_event[EUROPE_BAR_EVENT_MAX][EUROPE_BAR_EVENT_LEN];
  int bar_event_count;
  bool bar_event_red[EUROPE_BAR_EVENT_MAX]; /* DOS arm kind 3 (refusal ink) */
  /* LABELS.TXT for that wording (@CMESSAGE). NULL → built-in fallbacks. */
  const struct ColonizeMsgCatalog* labels;
  /* GAME.TXT (europe_set_messages) — sections like @KISSSORRY that this
   * screen composes itself rather than leaving to a game_dialogs.c popup.
   * NULL → those statuses stay blank, same as a missing labels catalog. */
  const struct ColonizeMsgCatalog* messages;
} EuropeScreen;

bool europe_load(EuropeScreen* eu, const char* data_dir, char* err, size_t err_size);
void europe_free(EuropeScreen* eu);
void europe_reset_campaign(EuropeScreen* eu);
void europe_reset_campaign_nation(EuropeScreen* eu, int nation);
/* Port / region / old-world nation from NAMES.TXT (@HOMEPORT / @COLONYNAME).
 * Does not wipe harbor, dock, or gold. nation clamped 0..3. */
void europe_set_nation(EuropeScreen* eu, int nation, const struct ColonizeMsgCatalog* names);

/* LABELS.TXT used for the sale status line's @CMESSAGE wording (port_bugs.md #376). */
void europe_set_labels(EuropeScreen* eu, const struct ColonizeMsgCatalog* labels);

/* GAME.TXT used for statuses this screen composes itself (e.g. @KISSSORRY). */
void europe_set_messages(EuropeScreen* eu, const struct ColonizeMsgCatalog* game_txt);

/* Europe sale status line -- see docs/europe.md#europe-sale-status-line */

/* europe_voyage_turns_roll -- see docs/europe.md#europe_voyage_turns_roll */
int europe_voyage_turns_roll(
  struct ColonizeDosRng* rng, bool magellan, int ship_count, int new_world_x
);

/* europe_compute_recruit_passage -- see docs/europe.md#europe_compute_recruit_passage */
int europe_compute_recruit_passage(
  int recruit_count, int difficulty, int current_crosses, int needed_crosses
);

/* Pool refill RNG stream -- see docs/europe.md#pool-refill-rng-stream */
/* FUN_38fd_4884(1,0): pool pick at no passage, no recruit-count bump (Fountain of Youth). */
bool europe_recruit_free_from_pool_ex(
  EuropeScreen* eu, int pool_index, struct ColonizeDosRng* rng
);
/* europe_immigrant_from_pool -- see docs/europe.md#europe_immigrant_from_pool */
bool europe_immigrant_from_pool(EuropeScreen* eu, struct ColonizeDosRng* rng);
/* Brewster (FF 20) arrival: FUN_38fd_4884(0,1) pick applied — free
 * dock transfer of pool[pool_index], then crosses zeroed (no +6 bump). */
bool europe_brewster_pick_from_pool_ex(
  EuropeScreen* eu, int pool_index, struct ColonizeDosRng* rng
);
/* Brewster owned (FUN_4345_0342 case 0x14): criminal/servant pool slots are
 * overwritten with Free Colonists in place — a substitution, not a reroll. */
void europe_apply_brewster(EuropeScreen* eu, int owned);
/* Same refill with DOS `FUN_38fd_46d4`'s param_1: non-zero skips the
 * criminal/servant/free tier roll and goes straight to the expert half.
 * The end-of-turn crosses spawn passes ((turn & 3) == 0). */
/* europe_refill_pool_slot_rng -- see docs/europe.md#europe_refill_pool_slot_rng */
void europe_refill_pool_slot_rng(
  EuropeScreen* eu, int slot, bool force_expert, struct ColonizeDosRng* rng
);
/* Restore a pool slot from a saved nation+2..+4 job byte (0x1c = empty). */
void europe_set_pool_slot(EuropeScreen* eu, int slot, int profession);
/* Game-start pool (DOS `FUN_38fd_6024`): fixed bottom-tier slot 0, two
 * expert-biased rolls, then the human's easy-difficulty override. */
void europe_seed_pool(EuropeScreen* eu, int difficulty, bool human);
/* europe_seed_campaign_prices -- see docs/europe.md#europe_seed_campaign_prices */
void europe_seed_campaign_prices(EuropeScreen* eu, struct ColonizeDosRng* rng);
/*
 * The whole of FUN_38fd_6024's price work: the 16 rolls above, broadcast to
 * ALL FOUR nation records (DOS writes `cargo + nation*0x13c - 0x77ac` for
 * n = 0..3, raw 68645-68654), then its per-nation 0058(1, -1) tail. Without
 * the broadcast every AI nation starts a port campaign with euro_price 0.
 * port_bugs.md #1011/#1016.
 */
void europe_seed_campaign_prices_w(const ColonizeWorld* w, struct ColonizeDosRng* rng);
/*
 * FUN_38fd_6024's RNG work, all on one stream reseeded from `seed` (DOS
 * DS:0x83a6, the new-game timer word; the port's campaign seed): per nation
 * 0..3 the +0x44/+0x45 recruit LFSR seed and the three opening pool slots
 * (two 46d4 rolls, human easy opener, Spain slot 0), then the price work
 * above. The bound nation's EuropeScreen pool mirrors its record. port_bugs.md
 * #1058; matches original_saves/mapgen/SEED100.SAV.
 */
void europe_seed_campaign_w(const ColonizeWorld* w, uint32_t seed);
/* Shared recruit-choice source: DOS FUN_38fd_4884 draws the same three pool
 * slots for the Recruit menu, the Brewster @RECRUITCHOOSE pick and the
 * Fountain of Youth @RECRUIT picks. Ensure fills empty slots; label is the
 * row text every one of those lists must use. */
void europe_pool_ensure_filled(EuropeScreen* eu);
const char* europe_pool_label(const EuropeScreen* eu, int slot);

/* Europe dock arrival Dragoon roll (_ex forms) -- see docs/europe.md#europe-dock-arrival-dragoon-roll-_ex-forms */
/* Recruit pool row enabled? DOS greys every pool row when the purse cannot
 * cover the passage (FUN_38fd_4884 raw 64736-64741) — port_bugs.md #588. */
bool europe_recruit_affordable(const EuropeScreen* eu);
/* Train dialog row enabled? DOS greys the row when the purse is short
 * (FUN_38fd_41ce raw 64399-64403) — port_bugs.md #566. */
bool europe_train_affordable(const EuropeScreen* eu, int train_index);
bool europe_train(EuropeScreen* eu, int train_index);
bool europe_train_ex(EuropeScreen* eu, int train_index, struct ColonizeDosRng* rng);
/* The dock half of europe_train_ex, no gold moved (mods.kings_audience specialist). */
bool europe_train_place(EuropeScreen* eu, int train_index, struct ColonizeDosRng* rng);
bool europe_purchase(EuropeScreen* eu, int purchase_index);
bool europe_purchase_ex(EuropeScreen* eu, int purchase_index, struct ColonizeDosRng* rng);
/* Purchase row enabled? DOS greys the row when the purse is short
 * (FUN_38fd_4b50 raw 64858-64862) — port_bugs.md #754. */
bool europe_purchase_affordable(const EuropeScreen* eu, int purchase_index);
/* europe_purchase_open_confirm -- see docs/europe.md#europe_purchase_open_confirm */
bool europe_purchase_open_confirm(EuropeScreen* eu, int purchase_index);
/* Commit a previously-confirmed purchase at the frozen price (the Yes arm
 * of @REALLYBUY, raw 64876-64887). port_bugs.md #753. */
bool europe_purchase_commit(
  EuropeScreen* eu, int purchase_index, int cost, struct ColonizeDosRng* rng
);

/* europe_dock_caption -- see docs/europe.md#europe_dock_caption */
bool europe_dock_caption(
  const EuropeScreen* eu, int dock_index, char* out, size_t cap
);

/* Live cost of a purchase-menu row — the table price plus DOS's Artillery
 * escalation (FUN_38fd_4b50: +100 gold per Artillery already purchased,
 * eu->artillery_bought = nation+0x1e). Returns -1 on a bad index. */
int europe_purchase_cost(const EuropeScreen* eu, int purchase_index);

/* europe_dock_push_load -- see docs/europe.md#europe_dock_push_load */
/* Fresh dock slot at index 0 (DOS's newest-first dock chain), NULL if full.
 * Every colonist created in Europe goes here; arrivals from the New World use
 * europe_dock_push_load (back of the queue). See europe.c. */
EuropeDockImmigrant* europe_dock_insert_front(EuropeScreen* eu);
bool europe_dock_push_load(EuropeScreen* eu, const char* name, int profession);

/*
 * Screen position of dock slot `index` (DOS FUN_38fd_146c). False when the slot
 * is past the drawable tiers — DOS silently omits those immigrants.
 */
bool europe_dock_slot_pos(int index, int* out_x, int* out_y);

/* europe_dock_mirror_unit_of -- see docs/europe.md#europe_dock_mirror_unit_of */
int europe_dock_mirror_unit_of(
  EuropeScreen* eu, ColonizeUnitPool* units, int nation_id, int dock_index
);
/* Disband the mirror unit behind dock[dock_index] (none: nothing). Call before
 * the row leaves the array. */
void europe_dock_remove_mirror_unit(
  EuropeScreen* eu, ColonizeUnitPool* units, int nation_id, int dock_index
);

struct ColonizeMsgCatalog;

/* europe_build_dock_menu -- see docs/europe.md#europe_build_dock_menu */
void europe_build_dock_menu(
  EuropeScreen* eu,
  const struct ColonizeMsgCatalog* messages,
  int dock_index
);

/*
 * Apply one @ARMOPTIONS row id (EUROPE_ARM_ROW_*) to dock[dock_index].
 * `units` may be NULL; when given, the (236,236) mirror unit follows.
 * Cite: DOS's action switch at 38fd:3ade..3c49.
 */
bool europe_apply_dock_menu_row(
  EuropeScreen* eu,
  ColonizeUnitPool* units,
  int nation_id,
  int dock_index,
  int row
);

/* Europe dock menu row with col1 ledger -- see docs/europe.md#europe-dock-menu-row-with-col1-ledger */

/* europe_dock_unit_dos_type -- see docs/europe.md#europe_dock_unit_dos_type */
int europe_dock_unit_dos_type(int profession, int difficulty, bool human, struct ColonizeDosRng* rng);

/* Pool type_index for a DOS @UNIT type code 0..5, or -1. */
int europe_dock_unit_type_index(const ColonizeUnitPool* units, int dos_type);
/* europe_dock_unit_type_index_ex -- see docs/europe.md#europe_dock_unit_type_index_ex */
int europe_dock_unit_type_index_ex(
  const ColonizeUnitPool* units, int dos_type, bool with_singular_fallback
);

/* Europe purchase table -- see docs/europe.md#europe-purchase-table */
const EuropePurchaseOption* europe_purchase_option_at(int index);
int europe_purchase_price(ColonizeUnitKind kind);

/* europe_dock_type_for -- see docs/europe.md#europe_dock_type_for */
int europe_dock_type_for(const char* name, int profession);
/* port_bugs.md #669: 0..5 or a Continental kind (7 / 9). */
bool europe_dock_dos_type_is_valid(int dos_type);

/* europe_dock_icon_sprite -- see docs/europe.md#europe_dock_icon_sprite */
int europe_dock_icon_sprite(const ColonizeUnitPool* units, const EuropeDockImmigrant* d);

/* europe_passenger_icon_sprite -- see docs/europe.md#europe_passenger_icon_sprite */
int europe_passenger_icon_sprite(const ColonizeUnitPool* units, int type_index, int profession);

/* europe_pax_type_index -- see docs/europe.md#europe_pax_type_index */
int europe_pax_type_index(const ColonizeUnitPool* units, int tag);

/* EuropeIconFlow -- see docs/europe.md#europeiconflow */
typedef struct EuropeIconFlow {
  int box_x;
  int box_y;
  int box_w;
  int box_h;
  int x; /* top-left of the icon most recently placed */
  int y;
  int row_h;
} EuropeIconFlow;
/* False when the box has no room for a ship row under its two header lines. */
bool europe_icon_flow_begin(
  EuropeIconFlow* f, int box_x, int box_y, int box_w, int box_h, int line_h
);
/* Place the next w×h icon (wrapping rows); false when it would leave the box. */
bool europe_icon_flow_place(EuropeIconFlow* f, int w, int h);
/* Step past the icon just placed. */
void europe_icon_flow_advance(EuropeIconFlow* f, int w);
/* Sprite size with the 14×16 fallback the transit boxes always used. */
void europe_icon_flow_size(const ColonizeSpriteSheet* icons, int sprite, int* w, int* h);

/* Pool type slot of a harbor ship: type_index, else its purchased kind; -1. */
int europe_ship_type_index(const ColonizeUnitPool* units, const EuropeHarborShip* ship);
/* A harbor/Expected/Bound hull of `type_index` for the nation bound to `eu`.
 * DOS's FUN_4962_0018 tally counts these lane units; the port's census walks
 * only the unit pool, so census-based "owns a ship of type" gates add this. */
bool europe_nation_has_lane_ship(
  const EuropeScreen* eu, const ColonizeUnitPool* units, int nation, int type_index
);
/* Lane side of a map column: east half (x >= width/2) sails the east lane.
 * No map (or width 0) = east, the default every lane writer used. */
bool europe_exit_east_of(const ColonizeWorldMap* map, int x);
/* europe_dock_display_type_index -- see docs/europe.md#europe_dock_display_type_index */
int europe_dock_display_type_index(
  const ColonizeUnitPool* units, const EuropeDockImmigrant* d
);

/* A (236,236) dock mirror unit of the nation (it stands for a dock row). */
bool europe_is_dock_mirror(const ColonizeUnitPool* units, const ColonizeUnit* u, int nation_id);
/* The bound nation's Europe-side unit records that live only in this screen
 * (DOS keeps every one as an ordinary unit record): present dock rows, then
 * each harbor/bound/expected hull (is_hull) and its passengers, in the order
 * col1_bridge_capture_europe_lanes writes them. profession is the record's
 * +0x315b byte: an unset passenger profession (-1) is UNITS_JOB_NONE, as the
 * capture writes it; a hull passes -1. A pool walk that adds these must not
 * also count the dock mirrors. */
typedef void (*EuropeRecordFn)(void* user, int type_index, int profession, bool is_hull);
void europe_for_each_offpool_record(
  const EuropeScreen* eu, const ColonizeUnitPool* units, EuropeRecordFn fn, void* user
);

/* Kit implied by a dock entry's type, for the mirror unit and for landing. */

/* europe_spawn_dock_mirror_unit -- see docs/europe.md#europe_spawn_dock_mirror_unit */
int europe_spawn_dock_mirror_unit(
  ColonizeUnitPool* units,
  int nation_id,
  int profession,
  int difficulty,
  bool human,
  struct ColonizeDosRng* rng
);

/* The FUN_38fd_0718 kit for an already-spawned unit of a known DOS type. */
void europe_apply_dock_unit_kit(ColonizeUnit* u, int dos_type);
/* The row's kit: its type's, with the row's own tools when it carries any. */
void europe_apply_dock_row_kit(ColonizeUnit* u, const EuropeDockImmigrant* d);


bool europe_harbor_push(
  EuropeScreen* eu,
  int type_index,
  const char* name,
  const int* cargo_types,
  int cargo_count,
  const int* hold_goods_type,
  const int* hold_goods_amount
);
/* Same, carrying the passengers' @JOB professions through like the Expected
 * mirror europe_enqueue_expected does (smell audit 2026-09-10 G10). The
 * plain form above is this with cargo_professions = NULL (every profession
 * -1), which is right only for a push with no passengers. */
bool europe_harbor_push_ex(
  EuropeScreen* eu,
  int type_index,
  const char* name,
  const int* cargo_types,
  const int* cargo_professions,
  int cargo_count,
  const int* hold_goods_type,
  const int* hold_goods_amount
);

/*
 * A combat-damaged hull with no repair port goes straight into the harbor,
 * under repair (DOS FUN_5fef_0352: x = y = nation - 0x14 with bit7 and the
 * +0x315a preset kept; port_bugs.md #1381c). It keeps its goods holds, its
 * repair counter (u->col1_counter16) and its re-export tile (u->goto_*, the
 * nation return tile 0352 stamped). It goes in as harbor slot 0 (DOS links it
 * at the head of the in-port chain). Returns false when the harbor is full.
 */
bool europe_harbor_push_damaged(EuropeScreen* eu, const ColonizeUnit* u, const char* name, bool exit_east);

/*
 * DOS FUN_3844_00f2's repair arm for the human's hulls in port: each damaged
 * harbor ship's counter +1 (no colony bonus off the map); at the @UNIT
 * defense column it is repaired. Writes up to `max` repaired harbor indices
 * into `out` (for @REFIT) and returns how many.
 */
int europe_harbor_repair_tick(EuropeScreen* eu, const ColonizeUnitPool* units, int* out, int max);

/* Map→Europe: enqueue Expected Soon (not instant harbor). */
bool europe_enqueue_expected(
  EuropeScreen* eu,
  int type_index,
  const char* name,
  const int* cargo_types,
  const int* cargo_professions,
  int cargo_count,
  const int* hold_goods_type,
  const int* hold_goods_amount,
  int exit_x,
  int exit_y,
  bool exit_east,
  int voyage_turns
);

/* Harbor→Bound for New World; auto-boards sentry dockers into free holds. */
bool europe_set_sail_from_harbor(
  EuropeScreen* eu,
  int harbor_index,
  int voyage_turns,
  ColonizeUnitPool* units,
  int nation_id
);
/* As above; board_dockers false = Trade Route departure: the route is kept;
 * with mods.riders_keep_ship off or under dos_buggy_behavior() no boarding and
 * the riders go back to the dock (DB-104), otherwise sentried dockers board as
 * for the manual Sail. */
bool europe_set_sail_from_harbor_ex(
  EuropeScreen* eu,
  int harbor_index,
  int voyage_turns,
  ColonizeUnitPool* units,
  int nation_id,
  bool board_dockers
);

/*
 * A hull that starts out already sailing for the New World: straight into
 * Bound, no harbor stop, nobody boarded (John Paul Jones, FUN_4345_0342 case
 * 0xe). Exit tile from last_exit_* like a ship bought in Europe.
 */
bool europe_bound_push(EuropeScreen* eu, int type_index, const char* name, int voyage_turns);
/* Index of the 232+n chain head in bound[] (after every 228+n hull), where
 * a sailing, turned-back or new hull is linked; bound_ships if none. */
int europe_bound_far_head(const EuropeScreen* eu);

/* Expected↔Bound reverse: DOS 38fd:3228 relinks the lane, keeps the turn counter, clears the hull's orders (trade route). */
bool europe_reverse_transit(EuropeScreen* eu, bool from_expected, int index);

bool europe_harbor_pop(
  EuropeScreen* eu,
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

/* Pop oldest Bound ship that has arrived (turns_left==0 after tick). */
bool europe_bound_pop_arrived(
  EuropeScreen* eu,
  int* out_type_index,
  char* out_name,
  size_t out_name_size,
  int* out_cargo_types,
  int* out_cargo_count,
  int cargo_max,
  int* out_hold_goods_type,
  int* out_hold_goods_amount,
  int hold_max,
  int* out_exit_x,
  int* out_exit_y,
  bool* out_exit_east
);

void europe_refresh_harbor_selection(EuropeScreen* eu);
/* Every FUN_291f_0dd4 repaint (open, Sail answer, box drag, purchase, article
 * return) ends in FUN_38fd_081c (raw 59178-59179), which zeroes the harbor
 * selection DS:0x9e20/0x9e1c: back to harbor slot 0. */
void europe_reset_harbor_selection(EuropeScreen* eu);

/*
 * Decrement transit; move Expected→Harbor when due (passengers → dock front);
 * leave Bound at 0 for caller to spawn. Sets open_on_dock when a ship docks.
 */
void europe_tick_voyages(EuropeScreen* eu, const ColonizeUnitPool* units);

/* europe_cash_treasure -- see docs/europe.md#europe_cash_treasure */
int europe_cash_treasure(EuropeScreen* eu, int treasure_value);

/* ONE treasury per nation -- see docs/europe.md#one-treasury-per-nation */
uint32_t europe_nation_gold(
  const EuropeScreen* eu, const struct ColonizeCol1Save* col1, int nation
);
void europe_nation_gold_add(
  EuropeScreen* eu, struct ColonizeCol1Save* col1, int nation, int64_t delta
);

/* Crown cut of a sale/cash-in: nation+0x22 += gross-net, +0x26 += net
 * (FUN_38fd_23c4 raw 60562-60570). The one implementation; see europe.c. */
void europe_credit_sale_tax(
  struct ColonizeCol1Save* col1, int nation, int gross, int net
);

/* europe_set_live_screen -- see docs/europe.md#europe_set_live_screen */
void europe_set_live_screen(EuropeScreen* eu);

/* europe_set_live_save -- see docs/europe.md#europe_set_live_save */
void europe_set_live_save(struct ColonizeCol1Save* col1);
struct AiPopupState;
void europe_set_popup_queue(struct AiPopupState* popups);

/* europe_gold_stamp_record -- see docs/europe.md#europe_gold_stamp_record */
void europe_gold_stamp_record(const EuropeScreen* eu, struct ColonizeCol1Save* col1);

/* europe_cargo_boycotted_ex -- see docs/europe.md#europe_cargo_boycotted_ex */
int europe_cargo_boycotted_ex(
  const EuropeScreen* eu, const struct ColonizeCol1Save* col1, int nation, int cargo_type
);
int europe_cargo_boycotted(const EuropeScreen* eu, int cargo_type);

/* europe_buyback_boycott -- see docs/europe.md#europe_buyback_boycott */
int europe_buyback_boycott(
  EuropeScreen* eu, struct ColonizeCol1Save* col1, int human_nation, int cargo_type
);
/* europe_buyback_boycott_cost -- see docs/europe.md#europe_buyback_boycott_cost */
int europe_buyback_boycott_cost(
  const EuropeScreen* eu, const struct ColonizeCol1Save* col1, int human_nation, int cargo_type
);

/* Europe price accessors -- see docs/europe.md#europe-price-accessors */
void europe_set_sound_hook(void (*play_fn)(int id));
void europe_set_bgm_hook(void (*set_bgm_fn)(int pool));
void europe_notify_immigrant_sound(EuropeScreen* eu);
int europe_sell_price(const EuropeScreen* eu, int cargo_type);
int europe_buy_price(const EuropeScreen* eu, int cargo_type);
/* Same, for `nation`'s own track: the screen when it is bound to `nation`,
 * else col1->nation[nation].trade.euro_price. port_bugs.md #1049. */
int europe_nation_sell_price(
  const EuropeScreen* eu, const struct ColonizeCol1Save* col1, int nation, int cargo_type
);
int europe_nation_buy_price(
  const EuropeScreen* eu, const struct ColonizeCol1Save* col1, int nation, int cargo_type
);
/* europe_cargo_burden -- see docs/europe.md#europe_cargo_burden */
int europe_cargo_burden(int cargo_type);
/* gross − gross·tax/100 (FUN_364b_0688 Custom House arm; same rounding as
 * the harbor sale). Returns the net treasury credit. */
int europe_net_after_tax(int gross, int tax_percent);
/* The nation tax byte (Col1 nation +1) as DOS reads it: a signed char, so 128
 * or more is negative (dos_bugs.md DB-78). With mods.tax_unsigned on (never
 * under dos_buggy_behavior()) it reads unsigned and europe_tax_signed() is
 * false; the port's 0..100 clamps apply only then. */
bool europe_tax_signed(void);
int europe_tax_byte(uint8_t tax_rate);
int europe_sell_proceeds(const EuropeScreen* eu, int cargo_type, int amount);
/*
 * Harbor sell of one hold. Net proceeds go to eu->gold; the withheld tax goes
 * to col1->nation[seller_nation].royal_money — DOS writes `nation+0x22 += tax`
 * on every sale arm (same write as the Custom House arm and the boycott
 * buy-back). `col1` may be NULL (tests / no save bound), in which case only
 * gold moves. Smell audit #51.
 */
int europe_sell_hold(
  EuropeScreen* eu,
  struct ColonizeCol1Save* col1,
  int seller_nation,
  int harbor_index,
  int hold_index
);
/* europe_sell_hold_partial -- see docs/europe.md#europe_sell_hold_partial */
int europe_sell_hold_partial(
  EuropeScreen* eu,
  struct ColonizeCol1Save* col1,
  int seller_nation,
  int harbor_index,
  int hold_index,
  int amount
);
/* europe_apply_trade_volume -- see docs/europe.md#europe_apply_trade_volume */
void europe_apply_trade_volume(
  EuropeScreen* eu,
  struct ColonizeCol1Save* col1,
  int seller_nation,
  int human_nation,
  int cargo_type,
  int amount,
  int is_buy,
  int immediate_threshold
);
/* Harbor buy/sell wrapper: the bound nation (`eu->bound_nation`, DS:0x9e12 —
 * always the human in this port) trades with itself, so the 1d44 term takes
 * the human arm and a Dutch human gets the 1dfa (term·2)/3 damping.
 * Immediate FUN_38fd_0058 step. Smell audit #57/#58. */
void europe_apply_volume_price(EuropeScreen* eu, int cargo_type, int amount, int is_buy);
/* europe_tick_market_prices_w -- see docs/europe.md#europe_tick_market_prices_w */
void europe_tick_market_prices_w(
  const ColonizeWorld* w,
  int human_nation,
  uint32_t turn
);
/*
 * The same FUN_38fd_0058(0, -1) tick for a nation with no EuropeScreen — its
 * own price track is the col1 record (bid +0x4c, pressure +0x5c). DOS runs one
 * per nation out of 5e52 every EOT; silent, since every price dialog in 0058
 * is gated on the bound nation being human. port_bugs.md #1012.
 */
void europe_nation_tick_market_prices_w(const ColonizeWorld* w, int nation, uint32_t turn);
/*
 * FUN_38fd_0058(1, -1) — the FUN_38fd_6024 campaign tail, which rewrites
 * cargos 9..12 from the (still empty) trade ledger right after the opening
 * roll. One call per nation. port_bugs.md #1016.
 */
void europe_market_seed_tail_w(const ColonizeWorld* w, int nation, uint32_t turn);
/* DOS unit records of the bound nation with no unit in the pool: harbor and
 * lane ships with their passengers, plus dock rows without a (236,236) mirror. */
int europe_offpool_unit_count(
  const EuropeScreen* eu, const ColonizeUnitPool* units, int nation_id
);
/*
 * FUN_38fd_584a score: (pop+units)<<1 if <4000, +8, cap 4000;
 * AI ((8-diff)*score)>>3; English (nation 0) *2/3.
 */
int europe_compute_immigration_score_w(
  const ColonizeWorld* w,
  int nation_id
);
/* europe_tick_immigration_pressure_w design -- see docs/europe.md#europe_tick_immigration_pressure_w-design */
/* Returns 1 when an immigrant was moved to the docks, 2 when Brewster is
 * owned and the caller must offer the @RECRUITCHOOSE pick instead
 * (units_brewster_enqueue_pick / europe_brewster_pick_from_pool), else 0. */
int europe_tick_immigration_pressure_w(
  const ColonizeWorld* w,
  int nation_id
);

/* europe_nation_immigration_tick_w -- see docs/europe.md#europe_nation_immigration_tick_w */
int europe_nation_immigration_tick_w(const ColonizeWorld* w, int nation_id);

/* FUN_38fd_46d4 on a nation record's pool byte; returns the @JOB stored. */
int europe_nation_refill_pool_slot(
  struct ColonizeCol1Save* col1, int nation_id, int slot, bool force_expert,
  struct ColonizeDosRng* rng
);

/* FUN_38fd_0718 for a nation record: unit id parked in the Europe limbo, or -1. */
int europe_nation_harbor_spawn(const ColonizeWorld* w, int nation_id, int profession);

/* Forward decls — avoid pulling colony/col1 into every europe consumer. */
struct ColonizeColonyPool;
struct ColonizeColony;
struct ColonizeCol1Save;
struct ColonizeDosRng;

/* europe_custom_house_autosell_w -- see docs/europe.md#europe_custom_house_autosell_w */
int europe_custom_house_autosell_w(
  const ColonizeWorld* w,
  ColonizeColony* colony,
  int human_nation
);

/* One cargo type's Custom House sale — the numbers DOS puts in its status line. */
typedef struct EuropeCustomHouseSale {
  int cargo;       /* cargo type index */
  int amount;      /* units shipped */
  int gross;       /* price x amount, before tax */
  int tax_percent; /* 0 while independence is declared */
  int tax_paid;
  int net;         /* gold actually credited */
} EuropeCustomHouseSale;

/* europe_custom_house_autosell_ex_w -- see docs/europe.md#europe_custom_house_autosell_ex_w */
int europe_custom_house_autosell_ex_w(
  const ColonizeWorld* w,
  ColonizeColony* colony,
  int human_nation,
  EuropeCustomHouseSale* out,
  int out_max,
  int* out_count,
  bool ai_ore_denied
);

/* europe_ai_colony_dump_sell_w -- see docs/europe.md#europe_ai_colony_dump_sell_w */
int europe_ai_colony_dump_sell_w(
  const ColonizeWorld* w,
  ColonizeColony* colony,
  int human_nation
);

/* europe_custom_house_cargo_enabled -- see docs/europe.md#europe_custom_house_cargo_enabled */
bool europe_custom_house_cargo_enabled(uint16_t custom_house_bits, int cargo_type);

/* europe_harbor_cargo_room -- see docs/europe.md#europe_harbor_cargo_room */
int europe_harbor_cargo_room(
  const EuropeScreen* eu,
  const ColonizeUnitPool* units,
  int harbor_index,
  int cargo_type
);
/* The FUN_38fd_1fa2 no-room refusal: red bar "@CMESSAGE 4 <cargo>!". */
void europe_buy_no_room_bar(EuropeScreen* eu, int cargo_type);

/* Harbor buy; col1+buyer_nation feed the 1d80 nation trade ledger (smell
 * audit #50) — NULL col1 keeps the price move but skips the ledger. `units`
 * resolves the ship's hold capacity (smell audit #83); NULL = six holds. */
int europe_buy_cargo_w(
  const ColonizeWorld* w,
  int buyer_nation,
  int harbor_index,
  int cargo_type,
  int amount
);
/* Occupied hold slots, k-th in DOS's compacted order (FUN_15eb_2ff2); -1 past the end. */
int europe_hold_slot_kth(const EuropeHarborShip* ship, int k);
/* FUN_479b_0f60 mode-1 pick behind the Europe `U` key: hold slot of the LOWEST
 * (price << 4) * qty key (Muskets/Tools 0, Horses 1) after DOS's ascending sort;
 * -1 for an empty ship. `col1` may be NULL (the screen's own track is used). */
int europe_dos_0f60_pick(
  const EuropeScreen* eu, const struct ColonizeCol1Save* col1, int nation, int harbor_index
);
/* Same pick over a raw (types, amounts) hold pair of n_slots: the colony-screen
 * `U` (mode 0) runs it on a unit's goods holds. Returns the slot index or -1. */
int europe_dos_0f60_pick_holds(
  const EuropeScreen* eu,
  const struct ColonizeCol1Save* col1,
  int nation,
  const int* hold_types,
  const int* hold_amounts,
  int n_slots
);
/* FUN_479b_11a4 pick behind the colony-screen `L` (port_bugs.md #1184): over the 16
 * colony stock words, the cargo of the HIGHEST (price << 4) * min(stock, 100) key
 * (Muskets/Tools weight 1, Horses 0 under 0x66 stock) with stock > 0; -1 = none. */
int europe_dos_11a4_pick(
  const EuropeScreen* eu, const struct ColonizeCol1Save* col1, int nation, const int* stock
);
/* Move harbor ship `harbor_index` to the front of the harbor list and select it
 * (FUN_281f_089e, the ship menu's "Move to front" row). */
bool europe_harbor_move_to_front(EuropeScreen* eu, int harbor_index);
/* Harbor ship whose OWN icon (not a passenger, not empty box space) is under
 * (mx,my), else -1 -- the exact test FUN_38fd_2edc runs; europe_hit_test_ex
 * falls back to the selected ship on empty space. */
int europe_harbor_ship_icon_at(
  const EuropeScreen* eu,
  const ColonizeUnitPool* units,
  const ColonizeSpriteSheet* unit_icons,
  int transit_line_h,
  int mx,
  int my
);

EuropeHitResult europe_hit_test(const EuropeScreen* eu, int mx, int my);

/* europe_hit_test_ex -- see docs/europe.md#europe_hit_test_ex */
EuropeHitResult europe_hit_test_ex(
  const EuropeScreen* eu,
  int mx,
  int my,
  const ColonizeUnitPool* units,
  const ColonizeSpriteSheet* unit_icons,
  int transit_line_h
);

/* Ship icon index under (mx,my) inside a transit box, or -1. */

void europe_menu_open(EuropeScreen* eu, EuropeMenu menu);
void europe_menu_close(EuropeScreen* eu);
/* Apply current menu_selection (0 = cancel). Returns true if acted.
 * `_ex` carries the game rng for the RECRUIT row's pool refill (see
 * europe_recruit_from_pool_ex); the plain form passes NULL. */
bool europe_menu_confirm(EuropeScreen* eu);
bool europe_menu_confirm_ex(EuropeScreen* eu, struct ColonizeDosRng* rng);

/* Apply the highlighted dock-menu row; `units` keeps the mirror unit in step. */

/* Same, plus the col1 save the arm buy/sell rows book their trade ledger into
 * — see europe_apply_dock_menu_row_ex. The game loop should call this form. */
bool europe_dock_menu_apply_selection_ex_w(
  const ColonizeWorld* w,
  int nation_id
);

void europe_cheat_add_gold(EuropeScreen* eu, int amount);
void europe_cheat_adjust_tax(EuropeScreen* eu, int delta);

/* Opens the Recruit menu (was europe_recruit). */
bool europe_open_recruit_menu(EuropeScreen* eu);

#endif
