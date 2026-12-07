# settings.json (port-only preference file)

DOS Colonization has no options file. `FUN_75c2_235c`
(`viceroy_unpacked_2.c:112401`) hard-codes the new-game words —
`DS:0x5382 = 0xc600`, `DS:0x5384` left at 0, `DS:0x5386 = 0x0e` — and the only
persistence is whatever ends up inside a `COLONY0n.SAV`. Start a fresh game and
every option snaps back to the shipped defaults.

The port keeps those bits and adds `settings.json`, written next to the
executable (`diag_exe_dir()`, the same anchor `savegame_default_dir()` uses;
falls back to `./settings.json`).

Owner: [`src/core/settings.c`](../src/core/settings.c) + `settings.h`.
JSON parsing reuses `src/core/json_min.c` (moved there from `tools/` so
`colonize_core` and `sav_json` share one reader).

## Who wins

Deliberately split, because "the save remembers" and "the program remembers"
answer different questions:

| Moment | Authority |
|--------|-----------|
| Startup | Launch flags (`data_dir`, `save_dir`, `windowed` / `window_scale`, `no_sound`, `seed`, `debug.menu`) and sound options. Precedence, most to least: CLI (if that flag was given), `settings.json` (if that key is present and valid), hardcoded default. Sound mixer options are pushed after `sound_init`. `debug.mouse_coords`, `debug.building_rects`, and `debug.logs` are settings + DEBUG menu only (no CLI). |
| New Game | `ai_init_new_game` seeds the DOS words, then `settings_apply_to_head` overrides them — but **only if `settings_is_loaded()`**. |
| Load | **The save.** Options the player set during that game ride in its head and come back with it; `settings.json` is not applied. Only the audio mixer is re-pointed, since it lives outside the save. |
| Options dialog confirmed | Written to the live save head *and* flushed to `settings.json`, so the next new game and the next process start from it. `colony_borders` also updates the in-progress campaign's RTST flag. |

`settings_is_loaded()` is false unless `settings_init` ran, and only `main.c`
calls it. Every test and golden harness therefore runs on untouched DOS
defaults no matter what file is sitting in the build directory.

## File shape

```json
{
  "version": 1,
  "game_options": {
    "show_indian_moves": true,
    "show_foreign_moves": true,
    "fast_piece_slide": false,
    "end_of_turn": false,
    "autosave": true,
    "combat_analysis": true,
    "water_color_cycling": true,
    "tutorial_hints": true,
    "tiny_colony_names": false,
    "colony_borders": false
  },
  "colony_report_options": { "labels_on_buildings": true, "...": true },
  "sound_options": {
    "background_music": true,
    "event_music": true,
    "sound_effects": true,
    "soundfont": "",
    "midi_backend": ""
  },
  "display": { "windowed": true, "window_scale": 2, "window_log_lines": 0 },
  "debug": {
    "menu": false, "mouse_coords": false, "building_rects": false, "logs": false,
    "trace_autosaves": false, "input_logger": false, "input_logger_directory": "./input_logs"
  },
  "divergences": {
    "unlimited_units": false, "unlimited_colonies": false, "unlimited_routes": false
  },
  "mods": {
    "wagon_loot": false, "goto_native_wait": true, "population_floor": false, "raid_scalps": false,
    "royal_mercy": false, "late_fathers": false, "town_hall_tiers": false, "building_upkeep": false,
    "kings_audience": false, "tribe_mood": false, "scout_spying": false, "treaty_cancel_popup": false,
    "pioneer_plan": false, "scout_autoexplore": false, "ship_autoexplore": false, "hard_king": false,
    "current_vision": false, "modern_prng": false,
    "beg_refusal_alarm": true, "riders_keep_ship": true, "no_education_lies": false,
    "colony_governor": false, "ai_improvements": false, "alternate_map_generator": false,
    "tax_unsigned": true, "pressure_saturates": true
  },
  "data_dir": "./COLONIZE",
  "save_dir": "",
  "no_sound": false,
  "skip_intro": true,
  "seed": null
}
```

Launch keys map 1:1 onto the process flags (`--data-dir`, `--save-dir`,
`--windowed` / `--fullscreen`, `--scale`, `--nosound`, `--seed`,
`--debug-menu` / `--no-debug-menu`).
`sound_options.soundfont` names a GM-compatible `.sf2` file for MIDI; empty
means auto-detect (bundled SC-55, then system banks). Unreadable path falls
back to auto-detect with a logged warning. `sound_options.midi_backend` picks
the synth: `"fluidsynth"`, `"tsf"` (bundled TinySoundFont), or empty = auto
(FluidSynth if built in, else TSF); any other string is ignored at load.
`display.window_log_lines` (default 0, clamped 0..24) adds that many FONTTINY
rows of message log under the 320x200 screen: the window (and the framebuffer)
grows by `2 + lines * 7` px — a 1px black rule against the screen, a 1px
margin, then `WOODTILE.SS` fill with the same screen-aligned grain as the menu
bar and the map sidebar. Newest entry at the bottom, older ones pushed up; each entry starts with a
`*` and its wrapped rows line up after it.
Contents are the popup texts (title + flattened body) as each popup is
presented (`window_log_push` in `ai_popup.c`), `{}` emphasis markup kept: the
strip draws it in the popup's yellow (`popup_draw_text_markup`) and uses it to
decide what survives when a line is too long. `window_log_wrap` (game_loop.c)
flows one entry over as many rows as it needs, capped at half the strip so a
long popup cannot evict every older message; words are re-braced per row, so
emphasis crossing a break stays balanced. Whatever does not fit the last
allowed row goes through `window_log_fit_line`, which keeps the first two
words, the last two and every emphasised one, collapsing each dropped run into
`...`; if that still overflows it gives up the emphasised words
middle-outwards. The store is `src/core/window_log.c` and
the strip is painted by `game_render_window_log`, called by the host loop
*after* `game_render` — every screen renderer clears and centres by
`fb->height`, so the game itself only ever sees 320x200. Windowed mode only:
fullscreen ignores the key (`platform_create` zeroes the extra height), and a
pointer over the strip reads as the bottom screen row.

`divergences` holds deliberate departures from DOS behaviour, all off by
default. `divergences.unlimited_units` (read at startup, `main.c` ->
`units_set_unlimited`) skips the `FUN_1427_06b4` unit limits (292 for AI and
natives, 300 total, 200 per European nation, `@TOOMANYUNITS`); the physical
pool `COLONIZE_UNITS_MAX` (4096) is the only cap left. Records past 300 are
saved in the `UNXT` port extension chunk (docs/savegame.md), so DOS still
loads the first 300 and never sees the rest. Turning the flag off again does
not drop units: a save already above 300 loads whole, and new units wait
until the count falls back under the DOS limit.
`divergences.unlimited_colonies` (read at startup, `main.c` ->
`colonies_set_unlimited`) skips the `FUN_364b_1ba8` founding gate (48
colonies in all, DS:0x539e `< 0x30`), for the player and for the AI's
expansion urgency (`FUN_521d_03d0`, same `0x30` test), and the Build
command's `@TOOMANYCOLONIES` check (48 in all, 38 per nation); the pool size
`COLONIZE_COLONIES_MAX` (200) is the only cap left. Colony records past 48 are
saved in the `COXT` port extension chunk (docs/savegame.md), so DOS still loads
the first 48 and never sees the rest. Turning the flag off again does not drop
colonies: a save already above 48 loads whole, and new colonies wait until the
count falls back under the DOS limit.
`divergences.unlimited_routes` (read at startup, `main.c` ->
`col1_trade_routes_set_unlimited`) raises the Create Trade Route cap
(`@TRADEMANY`, 12 in DOS) to `COLONIZE_COL1_TRADE_ROUTE_MAX` (64, what the
unit's route cursor byte can address: slot bits 4-5 ride in its bits 6-7, which
a 4-stop route never uses). The Begin / Edit / Delete route pickers page like
the stop picker ("(More)" rows, 10 per page) once more than 12 routes exist.
Routes past 12 are saved in the `TRXT` port extension chunk (docs/savegame.md);
DOS loads the first 12 and sees a 12-route head. A unit on a route past 12
carries a cursor DOS cannot follow. Turning the flag off again keeps every
route; new ones wait until the count falls under 12.
`pioneer_plan`, `scout_autoexplore`, `ship_autoexplore`, `hard_king`,
`current_vision`, `modern_prng` and `alternate_map_generator` used to be `divergences` keys; they are per-campaign `mods` now
(below). A file that still has one of them under `divergences` and not under
`mods` seeds that mod's new-game default from it once; the next write keeps only
the `mods` key.

### Mods

`mods` holds per-feature toggles (`src/core/mods.h`, one `ModId` bit each; ids
are stable and append-only). DOS bug fixes default on, gameplay changes default
off. The file holds only the defaults for *new* games: `game_commit_new_campaign`
snapshots them into the campaign mask (`mods_campaign_set`), the mask rides the
save in RTST record 17, and code asks `mods_on(id)`. Changing the defaults never
touches a running campaign. A save without the record (DOS, older port saves)
loads with every mod off, except that an older port save carrying a `PPLN` or
`SAUT` chunk (written only while the old `divergences.pioneer_plan` /
`scout_autoexplore` / `ship_autoexplore` were on) gets those mods back
(`explore_auto_legacy_mods`, col1_bridge.c); `hard_king` and `current_vision`
leave no trace and stay off, and `modern_prng` stays off too: an older save's
RTST record 13 is ignored without the record 17 bit. Leaving to the title clears the mask. With
`dos_buggy_behavior()` on (every test binary) a new game gets mask 0.

The defaults are edited on the title menu only (the in-game GAME pulldown stays
stock): `data/mods/GAME.TXT` `@MODBEGINMENU` adds one row after every
`@BEGINMENU` row (after a data dir's quit row too, so stock rows keep their
numbers). It opens a checklist of four pages, one per kind of change, the
page title naming the group:

1. `@MODOPTIONS` "Restored Cut Content": `kings_audience`, `royal_mercy`,
   `town_hall_tiers`, `tribe_mood`, `treaty_cancel_popup`, `wagon_loot`,
   `raid_scalps`, `scout_spying`.
2. `@MODOPTIONS2` "New Rules and Features": `population_floor`,
   `late_fathers`, `building_upkeep`, `hard_king`, `pioneer_plan`,
   `scout_autoexplore`, `ship_autoexplore`, `current_vision`,
   `modern_prng`, `no_education_lies`, `colony_governor`.
3. `@MODOPTIONS3` "DOS Bug Fixes": `goto_native_wait`, `beg_refusal_alarm`,
   `riders_keep_ship`, `tax_unsigned`, `pressure_saturates`.
4. `@MODOPTIONS4` "Rivals and Maps": `ai_improvements`, `alternate_map_generator`.

Next / Done (the button under the rows, `@MODOPTIONSDONE`, Done on the last page; or Enter) on a page saves
that page's toggles, flushes the file and opens the next page; Esc on any page
stops there and keeps the earlier pages' changes. The stock DOS checklists keep
no button. No overlay, no row. Each page's rows follow its id list in
`options_dialog.c` `k_mods_pages`; a page may hold at most 11 rows, because a
FONTINTR checklist row is 12 px, the button takes two rows, and with a prompt of
up to two lines that is what fits the 200 px screen. `data/mods/*.TXT` is a text overlay that opencol loads from
`<exe>/data/mods` or `./data/mods`: it may add whole sections or append the next
row of a stock section, never replace a stock row (refused with a warning).
`data/mods/COLONY.TXT` (always on, no checklist row) appends 100 names per nation
after the stock COLONY.TXT list (`colonies_load_names`), so a nation does not fall
back to repeating its first name after the stock list runs out.

The Colonizopedia's Game Concept list gets one article per checklist page:
`data/mods/PEDIA.TXT` appends keys 13-16 to `@MISCELLANEOUS` (line 0 is the count,
so these are articles 12-15: "Mods: Restored", "Mods: New Rules", "Mods: Bug Fixes",
"Mods: Rivals and Maps"), bodies `@MODMISC12`-`@MODMISC15` (`pedia_set_misc_catalog`). They are listed only while
the campaign has a mod on; with every mod off the list is the stock 12, as in DOS. The
stock 12 Game Concept pages stay title-only, as in DOS.

| Key | Default | Effect |
|-----|---------|--------|
| `wagon_loot` | off | Natives beating a loaded wagon train roll 1..10: 1-2 destroy it (DOS), 3-6 take every hold of one random good (`data/mods` `@MODWAGONLOOT1`), 7-10 take all goods (stock `@LOOTWAGONS`); the wagon survives. Off, or empty wagon: no extra RNG draw. |
| `goto_native_wait` | on | DOS bug fix (dos_bugs.md DB-77): a human Go To whose goal tile holds a native unit (not a village) stops next to it with the order kept instead of attacking. |
| `population_floor` | off | Every built building's NAMES.TXT min population (not just Stockade/Fort/Fortress at 3) floors voluntary ejects, player and AI (`colonies_eject_colonist`; the AI equip arm checks `colonies_eject_allowed` first, so a colony at its floor neither strips an expert nor ejects); the refusal reads `data/mods` `@MODKEEPSTOCKADE` with the floor as `%NUMBER0`. The Units tab gets an ABANDON button (label `data/mods` LABELS.TXT `@MODABANDON`; it covers the unit icons in that corner of a full pane): stock `@ABANDON`/`@ABANDON2` confirm, then every colonist walks out as a Colonist onto the tile and the colony is deleted; buildings and goods are lost, floor and `@SIEGE` do not apply. A refused spawn (`@TOOMANYUNITS`) stops the walk-out and keeps the colony with whoever is left. Abandoning (the button or moving the last colonist out) shows woodcut 12 the first time, captioned by `data/mods` WOODCUT.TXT `@MODWOODCUT12`. Starvation and capture ignore the floor. Off = DOS Stockade-at-3 refusal; nothing saved, no RNG. |
| `raid_scalps` | off | The colony-raid kind roll (`FUN_5fef_0f14`) becomes rand(1,5); kind 5 kills one victim and shows the dead stock `@RAIDSCALP` (AI victims get the usual `@RAIDWREAK` bulletin). No Fort: any colonist inside or any unarmed unit of the owner on the colony tile (no muskets, attack 0, not a wagon, treasure or ship); Fort: only those units outside; Fortress: the raid does nothing. The last colonist can die: the colony is then abandoned after the popup, and a human victim gets woodcut 11 the first time (DOS's own once-only bit). Abandoning a colony by moving its last colonist out shows woodcut 12 (see `population_floor`). Same early-game grace as burn/ship; alarm -16 like DOS's "unit killed" row; every European colony. Off = the DOS rand(1,4) draw, nothing saved. |
| `royal_mercy` | off | Losing a Royal-flagged unit (`FUN_5fef_0352`) cuts the tax by the matched DS:0x978d row's own byte instead of the next one (Caravel 2, Merchantman 4, Galleon 6, Privateer 3, Frigate 8, Artillery 2), capped at the current rate; a human loser sees the dead stock `@KINGMERCY` in the King's portrait. Off = DOS's one-row-late read (Frigate and Artillery cut nothing), no popup. Nothing saved, no RNG. |
| `late_fathers` | off | Father category and weights (`FUN_4345_0080` / `FUN_4345_06d2`) come from `data/mods` NAMES.TXT `@MODFATHERS` instead of `@FATHERS`. Its optional first line `YEARS, 1600, 1650, 1700` lists band start years (ascending, at most 15; N years give N+1 bands, band k from year k on, by year only); each row is then `name, category, w0, ..., wN`. Without a YEARS line the bands are DOS's (`FUN_4345_005a`: 1600, 1700) with three weights. A bad YEARS line (not ascending, a year outside 1..9999) or any row with the wrong weight count, a non-number, a weight outside 0..255 or a category outside 0..4 leaves the whole section unused: one `diag_warn` per NAMES.TXT load and `@FATHERS` as usual. The shipped section is `@FATHERS` with Stuyvesant, Washington, Jones, Jefferson and Franklin weighted 0 before 1650 and Adam Smith 0 before 1600, so neither Congress nor any AI nation nominates them earlier. A candidate already chosen (save or earlier debate, human or AI) whom `@MODFATHERS` weights 0 this year while `@FATHERS` weights him above 0 in this year's DOS band is dropped and re-rolled, and a stored debate slate holding one is discarded; a stock zero keeps DOS's rule (the candidate stays). Off = DOS `@FATHERS` and bands, same draws; on, the weights and any re-roll change the draws. Nothing saved. |
| `town_hall_tiers` | off | @BUILDING rows 10/11 (the Town Hall upgrades DOS's FUN_15eb_3650 zeroes) become buildable on the tier below (pop 4 / 8); player and AI may build them, the AI cascade never names them. Owning them grows the work radius to 12 / 20 plots through the existing DS:0x329 / FUN_137f_003c path, so production, AI plot choice and the Docks gate follow unchanged code. Colony screen: 5x5 area view, corners and plots outside the radius shaded and refusing colonists, BDARK.SS art per tier, hover label names the tier. Names and Colonizopedia articles come from `data/mods` `@MODBUILDING` (NAMES) and `@MODBUILDING10/11` (PEDIA), read only while on. |
| `building_upkeep` | off | Human colonies pay the NAMES.TXT upkeep column for the top owned tier of each building chain (the Town Hall tiers top their chain while `town_hall_tiers` is on), once per turn before colony production. Short treasury: no payment, `@UPKEEP` popup, every building worker makes half (floor) that turn and teachers do not advance; the colony screen shows the halved figures and a brown rebel line. F6 colony report shows TOTAL UPKEEP (`@MISC` row 92 of LABELS). AI nations never pay, except improved AIs while `ai_improvements` is on (#1916): they pay or halve the same way, without the popup, keep 4 turns of upkeep out of their spending (#1917) and build only what their average income covers (#1918, #1919). |
| `kings_audience` | off | Gives the cut `38fd:4668` chamber a caller: `data/mods/MENU.TXT` appends VIEW row 13 `~King's Audience` (K, a key DOS leaves unbound on the map), hidden while the running campaign has the mod off. Once per turn (nation flag 0x20, cleared by the `FUN_38fd_5e52` tick) the King greets the player (@KINGWELCOME0) and asks @AUDIENCE: his blessing (@KINGBLESS, no effect); a specialist (not DOS, which opened Europe's Train dialog: @KINGSPECIAL offers the Train list's Master and Firebrand Preacher rows only, placed on the docks for no gold but a tax rise of 1%, doubled for every earlier one, counted in the human nation's `unknown23_pad[2]`; @KINGNO past 75%; @KINGSPECIALOK, in @UNREST's shape and portrait, announces it); a grant (`FUN_38fd_44a4`: refused at 60% tax, else `max(1, 6 - (grants+1)/2 - difficulty) x 100` and a @KINGTAX hike of `grants + difficulty/2 + 1` where DOS adds 5; the grant counter is the save's nation +5 byte); lower taxes (`FUN_38fd_4590`: punished, cut or refused); independence (@KINGLAUGH). No "take our leave" row (DOS row 6, a no-op); Esc leaves. A second visit in the same turn gets @KINGGOAWAY. @AUDIENCE, @KINGGOAWAY, @KINGSPECIAL and @KINGSPECIALOK live in `data/mods/GAME.TXT` (no stock GAME.TXT has the first two). The chamber is drawn in the new-game throne room (KINGLSS1 + banners + KING1.SS): the question on the scroll's roll, the King's replies on the sheet in FONTTINY without GAME.TXT's quote marks, the answers as colony-screen style buttons. No audience after the declaration. Human only. |
| `tribe_mood` | off | Restores the cut @PISS0-5 lines. The alarm writers tally each delta per tribe/nation pair by DOS reason code (1 road, 2 forest clearing, 3 mission, 5 population pressure; 4 = an attack on a tribe below alarm 0x4b, wired in `units_move.c` since DOS passes 0). After a human Scout speaks with a chief and survives, the chief names the cause with the largest \|tally\| since the last report (@PISS<reason>, 0 = none) and his mood: alarm/25 picks NAMES @ATTITUDE, (alarm%25)/5 the @ATTITUDINAL modifier (reversed for Content). Two `data/mods` lines follow: @VILLAGEMOOD (this village's tier, the colour of its map marks) and, when a nation's colonies score in FUN_281f_0316, @VILLAGECROWD (that nation). The report clears the pair's tally. Tallies persist in RTST record 15, written only when non-zero. No RNG. |
| `scout_spying` | off | Computer Scouts infiltrate human colonies (`ai_euro_spy.c`). DOS ships the logic (FUN_5f7a_000e, @LOSTTHEIRSCOUTS) but gives a computer Scout "Nothing" (raw 98829). Every 10 turns per human colony (staggered by slot) a 20% roll sends one AI Scout on its continent there (plan byte 'S', a course the turn housekeeping keeps). Arrival uses the DOS threshold without the human-only difficulty term: (Stockade/Fort/Fortress count + 6) * 2, halved for a Seasoned Scout, against 1..36. Caught: @LOSTTHEIRSCOUTS to the human, scout lost, colony +100 horses. Success: that AI knows the colony's defence for 10 turns; otherwise the Soldier/Dragoon colony gate sees it within +-50%. A scouted colony weaker than the AI's land army on its continent becomes a prio-8 MILITARY goal. Rolls hash the turn, nation and slot and never draw from the DOS RNG. Intel persists in RTST record 16, written only when non-empty. |
| `treaty_cancel_popup` | off | A computer nation cancelling its peace treaty with another computer nation (`FUN_5bfb_13b0` runs AI x AI only and pushes `@CANCELTREATY`, shown to the human for every AI pair like `@SIGNTREATY`/`@DECLAREWAR`; no stock GAME.TXT ships it, dos_bugs_ai.md DB-52) is announced like an AI war declaration: `data/mods` `@MODCANCELTREATY` (`%STRING0` the cancelling nation, `%STRING1` the other one, both `ai_diplo_rival_name`) in an OK popup with `@DECLAREWAR`'s MSS2 courtier figure. Without the section, or off: the plain notice (stock `@CANCELTREATY` if present, else the port's DB-52 line, no figure). Nothing saved, no RNG. |
| `pioneer_plan` | off | Adds VIEW Plan Pioneer and ORDERS Automate for Pioneers (docs/pioneer_plan.md). Off = the rows stay hidden, an automated Pioneer drops Automate on its next step, and no `PPLN` chunk is written. |
| `scout_autoexplore` | off | Offers ORDERS Automate (`Q`) to Scouts, which then explore on their own (docs/explore_auto.md). Off (with `ship_autoexplore` off too) = no row for those units and no `SAUT` chunk. |
| `ship_autoexplore` | off | The same for ships (ocean fog only). |
| `hard_king` | off | Makes the War of Independence REF tougher (`ai_king_ref.c`): (1) `ai_king_ref_wave` runs up to difficulty + 1 FUN_43f7_0982 waves a turn (Discoverer 1 .. Viceroy 5), each spending one Man-O-War from the pool; an empty hull or land pool ends the turn's waves, and later waves skip colonies already invaded this turn while another coastal colony is left; (2) the landing sweep (`ai_king_0982_land_troops`) no longer counts the target's own units in a tile's stack, so occupied tiles tie with empty ones and get seized (FUN_43f7_0512, units destroyed); (3) target scoring adds the target's land units with attack > 1 within Chebyshev 2 of the colony (off its tile) to the tile strength and, outside the Fort/Fortress multiplier, to the garrison score; (4) FUN_43f7_06a6 Tory uprisings also run while the REF land pools are not yet empty (before the waves), with up to difficulty + 1 attempts a turn (Discoverer 1 .. Viceroy 5), each with its own roll and a different colony. Off = DOS. Nothing saved. |
| `current_vision` | off | Dithers (1-pixel checkerboard: 1/4 fog blue, palette 60..62, over 3/4 pixel; palette-nearest LUT) every seen map tile that no unit or colony of the viewed nation currently sees: unit tiles from `units_sight_radius` + the `map_sight_each` domain gate, colonies radius 1. The veil covers explored tiles plus a 1-tile ring into the unexplored. Layering, top first: colony names, fog (pixels the terrain pass left as fog are re-stamped, `s_fog_mask`), the veil (`game_render_current_vision`), everything else. Render-only, nothing saved. |
| `modern_prng` | off | Every `dos_rng_next` draw, on any `ColonizeDosRng`, is the top 15 bits of one process-wide xoshiro256** (`src/third_party/xoshiro256starstar.h`, authors' CC0 code) instead of the DOS LCG. `game_commit_new_campaign` seeds it via splitmix64 from the campaign seed (`--seed` / `seed`) if set, else the wall clock, before map generation; DOS reseeds (`dos_rng_seed`, DS:0x83a6, music tick, save/load) then leave the stream alone, so nothing replays. Values re-derived on demand from a stable seed stay on the LCG (`dos_rng_range_lcg`): the colony-screen building layout (every frame) and a village's taught skill (@CHIEFHOWDY, then the visit). The state rides in RTST record 13, written only while on, and a load resumes it (no reseed); a mask without the bit (`mods_campaign_set`) switches the stream off. Off = DOS draws and saves unchanged. |
| `no_education_lies` | off | A colony holding the SoL 100 latch (`COLONIZE_COLONY_FLAG_SOL_100`, the bit behind the +2 production bonus) halves a teacher's turns in `turn_produce_education`: level 1/2/3 need 2/3/4 instead of 4/6/8. `@REBELUNANIMOUS` promises this ("can also be educated more quickly"); DOS FUN_364b_0688 never reads the latch there. Every nation. Off = DOS. Nothing saved. |
| `colony_governor` | off | Port-only colony governor (docs/colony_governor.md, `colony_governor.c`): the colony screen shows `Governor: <setting>` and a CHANGE button (LABELS `@MODGOVERNOR`, `@CTITLE` 3) on the wood above the area view; CHANGE opens GAME `@MODGOVERNOR` (none, Farming, Cash, Industry, Politics, Military). As the human ends the turn (`game_do_end_turn`) each governed colony of that nation is re-seated (a three-turn plan: nobody starves or earns a @FOODLOW popup, goods only up to warehouse room, hammers and tools toward the project and its queue, converts in the fields, teachers kept while there are students; Cash prices after tax and boycott, nothing for sale in the War of Independence without a Custom House) and, when it has "(No Production)" or a project that cannot be built, given one (Warehouse first when storage runs short) or left on "(No Production)". The Colony Advisor report shows `Governor: <setting>` under a governed colony's name. Human colonies only; a capture resets it to none. The setting rides RTST record 18. Off = nothing drawn, nothing run. |
| `beg_refusal_alarm` | on | DOS bug fix (tolerated_dos_bugs_ai.md TB-12): a refused native food beg raises the begging tribe's alarm toward the refuser through the whole `FUN_4cc6_00f2` (`ai_contact_alarm_delta_00f2`: France and Pocahontas halve it, clamp 0..100, at 100 under peace the mission expel roll and `@INDIANBURN`). Off = DOS: the add lands in another tribe's record (`ai_diplo_indian_alarm_word_raw` with the Indian nation as index). |
| `riders_keep_ship` | on | DOS bug fix (dos_bugs.md DB-109): a ship leaving a tile boards its own passengers and the tile's sentried land units, never another own ship's passengers (`units_ship_departure_pickup`, human and AI). Also covers DB-104: a Trade Route ship leaving a colony or Europe boards sentried units like any ship (`europe_set_sail_from_harbor_ex`). Off = DOS: the first ship to leave takes every own rider on the tile that fits, a Trade Route ship at sea lets the other ships there pick first, and one leaving a colony or Europe boards nobody. |
| `tax_unsigned` | on | DOS bug fix (dos_bugs.md DB-78): the nation tax byte reads unsigned (`europe_tax_byte`), and the Europe `]`/`[` cheat keys, sales, the Custom House, de Witt trades and the King's tax changes keep it to 0..100. Off = DOS: every reader takes the byte as a signed char, the cheat keys wrap it (127 -> -128, 0 -> -1), and a negative tax pays more than the gross on every sale, adds up to 655 bells a turn with Paine, makes the Crown's treasure cut negative with Cortes and takes nothing on a Royal unit loss. |
| `pressure_saturates` | on | DOS bug fix (dos_bugs.md DB-115): the Europe market pressure word (`trade.nr`, the screen's `trade_nr`) stops at -32768 / 32767 (`europe_nr_add`, sales and the end-of-turn tick). Off = DOS: it adds in 16 bits, so after enough selling of one cargo (300 silver a turn wraps in about 40 turns) it wraps from a glut to a shortage and the price climbs back to its ceiling. |
| `ai_improvements` | off | Rival Europeans (not the human, not the crown in the WoI) play by the player's rules: no free gold, goods, food or bells, no in-colony experts or promotions, Pioneer units do the tile work (job list in RTST record 19), the colony governor seats their colonists, sites avoid native villages (Spain excepted), and on Governor/Viceroy they start with a Veteran Soldier. Full list and measurements: docs/ai_euro_improvement_spec.md section 7. Off = DOS. |
| `alternate_map_generator` | off | NEW WORLD and CUSTOMIZE maps come from `map_generate_alternate` (`src/core/map_gen_alt.c`): plate tectonics, erosion, prevailing winds, rainfall and temperature instead of the DOS blob passes (docs/map_gen_alt.md). `map_generate` reads the campaign mask, which `game_commit_new_campaign` sets before generating. The Customize New World axes still apply; Original Americas and loaded `.MP` maps are unchanged. The generated map is saved like any other, so the bit matters only at new-game time. Off = DOS `map_generate`. |

Port-only keys, no DOS bit, no head bridge.
`save_dir` empty means the platform default (`<exe>/COLONIZE`). `seed` is
`null` in a first-run file (same as omitting the key): not set, so the campaign
RNG uses elapsed time. `"seed": 0` is a real seed and pins the LCG to 0.
Unseeded, every `FUN_281f_04ca` reseed (nation slots, Lost City Rumours, the
465b overspend move, raids, starvation) reads the wall clock, as VICEROY reads
the BIOS tick (`dos_rng_set_live_ticks`). A set seed pins that tick the way
VR_SEED.EXE does, so a seeded game replays every rumour roll and AI slot stream
(playtest C2-O1).
`debug.menu` shows the DEBUG pulldown on the map navbar (no-op if the binary
was built with `COLONIZE_DEBUG_MENU=OFF`). `debug.mouse_coords` and
`debug.building_rects` are pointer HUD / colony building outlines, toggled
from that pulldown (no CLI flags); the toggles write the keys back.
`debug.logs` (default false) gates `diag_info` lines in `opencol.log`;
WARN/ERROR still always write. `debug.trace_autosaves` (default false) writes
one extra save per turn, `trace_autosave_turn_XXX.sav` in the save directory,
alongside the normal COLONY08/09 autosaves and regardless of the DOS autosave
option bit; the files are never reused or pruned. `debug.input_logger`
(default false, read at startup) records raw keyboard and mouse input to
`input_YYYYMMDD_HHMMSS_mmm.jsonl` (local start time) in
`debug.input_logger_directory` (default `./input_logs`, cwd-relative like
`data_dir`; one directory level is created if missing) — see "Input log"
below. A wrong type, a negative `seed`, or an empty
path is not a valid value and the hardcoded default stays.

### Input log

`platform_poll_input` (`sdl_runtime.c`, "Input log" banner) writes every SDL
keyboard / mouse event before the game folds it into `ColonizeInputState`,
one JSON object per line, flushed once per frame. Every record has `type`,
`t_ms` (SDL's own event timestamp, ms since SDL init, monotonic), `unix_ms`
(the same instant on the wall clock: `t_ms` rebased on the clock read at
open) and `frame` (index of the `platform_poll_input` call that delivered it;
events with the same `frame` reached the game together).

| `type` | Extra fields |
|--------|--------------|
| `session` | first line: `version` (1), `window_scale`, `screen_w`, `screen_h` (logical, at open), `audio` (audio device open) |
| `mouse_move` | `x`,`y` window points; `lx`,`ly` logical screen pixel the game sees (clamped); `dx`,`dy` relative motion; `buttons` held mask |
| `mouse_down` / `mouse_up` | `x`,`y`,`lx`,`ly`; `button` (`left`/`middle`/`right`/`x1`/`x2`); `clicks` (2 = double click) |
| `mouse_wheel` | `dx`,`dy` |
| `key_down` / `key_up` | `key` (SDL key name), `keycode` (SDL_Keycode), `scancode`, `mod` (SDL_Keymod bits), `repeat` |
| `text` | `text` (UTF-8 as SDL delivered it; the game keeps ASCII only) |
| `focus_lost` / `focus_gained` | — (focus loss synthesizes the held-button releases) |
| `resize` | `w`,`h` window points |
| `quit` | — |

`buttons` uses SDL's mask bits: 1 left, 2 middle, 4 right, 8 x1, 16 x2. A
drag is `mouse_down`, then `mouse_move` records with that button's bit set,
then `mouse_up`. Touch-synthesized mouse events are skipped.

Trimmed logs replay as automated regressions (`tests-automated-regression/`,
tests/README.md "Input-replay regressions").

### What `debug.logs` records

Every line carries the screen it happened on (`[map]`, `[colony:Jamestown]`,
`[europe]`, `[report:Colony]`, `[unit stack]`, ...) — `diag_set_context`, kept
current by `game_track_screen` in [`game_loop.c`](../src/core/game_loop.c).
Lines are tagged by kind:

| Tag | Where | Content |
|-----|-------|---------|
| `VIEW` | `game_loop.c` | screen change, `old -> new` (modals included) |
| `COMMAND` | `game_loop.c` | any MENU/hotkey action, with the selected unit |
| `NEWGAME` | `game_loop.c` | leader, nation, difficulty, map, start year |
| `TURN` | `turn.c` | EOT setup line, then each European / native nation |
| `PROD` | `turn.c` | per colony per turn: pop, SoL, food, hammers, project, then net stock change per cargo |
| `COLONY` | `colony.c`, `game_loop.c` | screen open summary, worker assignments, construction picked / bought |
| `CARGO` | `colony.c` | colony ↔ unit goods transfers |
| `EUROPE` | `europe.c`, `turn.c`, `game_loop.c` | screen open (gold/tax/harbor/docks), buy, sell, train, purchase, recruit, sail, dock @ARMOPTIONS arm/equip rows, treasure cash-in, Custom House auto-sell (`EUROPE customs`, per cargo + colony total), AI warehouse dump-sell, crosses immigrant arriving on the docks |
| `ORDER` | `units.c` | orders given (fortify, sentry, goto, follow, plow/road, wake, disband) |
| `MOVE` | `units.c` | every completed unit step, with MP left |
| `COMBAT` | `combat_analysis.c` | both sides' names, baseline and final strength, every Combat Analysis modifier row, odds, roll, winner — logged for AI-vs-AI fights too, not only when the dialog shows |
| `LCR` | `units.c` | lost city rumour outcome, gold, explorer skill |
| `FF` | `founding_fathers.c` | founding father elected |
| `POPUP` | `ai_popup.c`, `europe.c`, `howmuch_dialog.c` | queued / shown / answered, with tag name, kind, the fully interpolated body, the choice list and the picked option. The Europe RECRUIT / TRAIN / PURCHASE / DOCK list dialogs log the same show/answered pair under `tag=EUROPE_<menu>`, and the @HOWMUCHn amount dialog under `tag=HOWMUCH_<kind>` |

`ai_popup_tag_name` and `map_menu_action_name` keep those lines readable —
add a case to both when a tag or menu action is added.

Written on first run so the options are discoverable and hand-editable without
opening a dialog first. Every key is optional: a missing file, section or key
falls back to the DOS / hardcoded default, so an older file keeps working when
fields are added. A file that fails to parse is reported (stderr + diagnostics
log), left on disk untouched — the player's edits are theirs to fix — and the
session runs on defaults. Writes go to `settings.json.tmp` and are `rename()`d
into place.

## Polarity

Everything in `ColonizeSettings` is stored in the player-facing sense: `true`
means the thing happens. Several DOS bits are inverted suppress flags, and
`settings_apply_to_head` / `settings_capture_from_head` do the flipping:

- `water_color_cycling` — `DS:0x5383` bit 0 set = cycling *off*. Wired to the
  real effect: `game_water_cycle_tick` (game_loop.c) rotates map-palette
  entries 0x78–0x7F per `CYCLE.DAT` (~575 ms/step, DOS `FUN_1a0a_007a`) on
  the map screen. Those 8 blues appear in the sea-lane tile (TERRAIN 11),
  PHYS0 rivers + coast corners 150–153, and 2 px of swamp — open-ocean tiles
  (TERRAIN 10) are flat 0x3a–0x3c and never animate, matching DOS.
- All ten colony-report bits — `DS:0x5384`/`0x5385` set = report *suppressed*.
  `FUN_2b5a_223a` sets each bit when its checkbox is **clear**, and the EOT
  reporters fire on `bit == 0` (`turn_report_ok_*` in `turn.c`). A fresh save
  is all-zero, i.e. every report showing. `options_dialog_open_colony` /
  `options_dialog_apply_colony` invert the same way.

## Tutorial hints

`0xc600` does **not** include bit 7. DOS ORs tutorial hints in afterwards only
when the chosen difficulty is 0 / Discoverer (`viceroy_unpacked_2.c:111468`);
`ai_init_new_game` now follows that rule. A preference file has no difficulty
to consult, so `settings.json` ships the Discoverer value and, once present,
is absolute — a stored preference outranking a difficulty default is the point
of the file.

## Tiny colony names (`tiny_colony_names`)

Port-only Game Options checkbox 8, appended to stock `@GAMEOPTIONS` by
`data/mods/GAME.TXT` (no overlay, no row). On, the map draws colony names in
FONTTINY instead of DOS's FONTINTR (`game_colony_name_font`). It has no head
bit: it lives only in `settings.json`, applies live, and a Load does not
change it. Default off.

## Colony borders (`colony_borders`)

Port-only Game Options checkbox 9, appended next to `tiny_colony_names` by
`data/mods/GAME.TXT`. On, the map draws a 1px dotted outline in the owning
nation's map colour around the nine work tiles of each visible colony — the
3x3 square centred on its map tile — and touching same-nation colonies share
one outline (`game_render_map_overlays` traces the union of their footprints,
so no internal line is drawn). Each outline uses its nation's map colour,
except France: its low-contrast DOS blue (`VICEROY.PAL` #9) is lifted to the
bright light blue at #49 so the 1px dots stay visible over land. Hidden by the
Hidden Terrain view and for colonies under fog, matching the settlement/name
pass.

Unlike `tiny_colony_names` this one is **per campaign**: `settings.json` is
only the default for a New Game. The live value is carried in the save's RTST
extension (record 21), confirmed in the Options dialog, and adopted on Load —
so a save that predates the feature (or a DOS save) has no record and loads
with borders off even when `settings.json` says `true`. Default off.

## Intro cinematic (`skip_intro`)

`skip_intro` is a "not the first launch" marker, not a one-shot latch.

A missing `settings.json` is first launch: `OPENING.EXE` plays, and the
created file writes `"skip_intro": true` so the next start goes to the title
menu. After that the key is left alone — set it to `false` to watch the intro
every time. Tests never call `settings_init`, so harnesses never play it.

## What is *not* in the file

The rest of `game_options` (`DS:0x5382` low bits: `woi`, `intervention_announced`,
`woi_crosses_event`, `independence_chrome`, `calendar_latch`,
`independence_force`, `ref_unit_threshold`) is game state, not preference, and
`cheats_enabled` is a per-game Alt-WIN unlock (the map-screen Alt-W/I/N toggle writes it in-session and it is saved with the game). Two CHEAT entries also write the live head, not `settings.json`: Advance Revolution sets `independence_force` on its last stage (port_bugs.md #1171) and Reveal Map > Complete Map clears the live `show_indian_moves` bit (DS:0x5383 bit 7, port_bugs.md #1170); the next Options confirm flushes the latter to `settings.json` like any other change. `settings_apply_to_head` never
touches those bits — `unit_settings` asserts it.

## Adding an option

1. Add the field to `ColonizeSettings` and to `settings_defaults`.
2. Write it in `settings_save_file`, read it in `settings_load_file` (guarded,
   so absence keeps the default).
3. If it maps to a Col1 head bit, extend `settings_apply_to_head` and
   `settings_capture_from_head` — keep them mirror images, and check the DOS
   packer for polarity before assuming the bit means what its name says.
4. Extend `tests/unit/test_settings.c`.

Port-only options with no DOS bit (`data_dir`, `save_dir`, `no_sound`, `seed`,
`display`, `debug`, `skip_intro`, and future ones like key bindings) skip the head bridge
entirely.
