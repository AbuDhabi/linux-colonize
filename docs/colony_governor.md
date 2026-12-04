# Colony governor

Port-only, `mods.colony_governor` (docs/settings.md), `colony_governor.c`.
`ColonizeColony.governor` is a `ColonyGovernor` (none, Farming, Cash,
Industry, Politics, Military, Balanced), set from the colony screen's CHANGE button above the
area view (`colony_screen_draw_governor`, `AI_POPUP_TAG_COLONY_GOVERNOR`) and
saved in RTST record 18. `game_do_end_turn` runs
`colony_governor_run_nation_w` for the human ending the turn, before the
turn processor starts, so the changes land as that human's own last moves.
The Colony Advisor report (both pages) lifts a governed colony's name by 4 px
and prints "Governor: <setting>" in white under it (`reports_render_colony_sidebar`);
ungoverned rows keep the DOS layout.

Autobuy tools: a checkbox line (@MODGOVERNOR row 7, FONTTINY's ']' / '['
glyphs) in the wood under the area view, mirroring the governor line, shown
whenever the mod is on, governor or not; `ColonizeColony.governor_autobuy`,
bit 7 of the RTST record 18 byte. At EOT, where Phase L would raise
@NEEDTOOLS (hammers in, tools short; the Colony Report option does not
matter), a checked human colony that can pay the BUY price
(`colonies_construction_gold_cost_ex`) skips the notice and, after that
tick's completion attempts, buys the tools through
`colonies_buy_construction_ex`, so the project completes next turn as after
the player's BUY. The status strip says "<colony> buys <n> tools for <gold>."
(@MODGOVERNOR row 9, @MISC 48), like a Custom House sale. Short of gold, the
notice fires as before (`turn_autobuy_tools`, turn_production.c).

Order: the project is picked first (below), then the colonists are seated
to serve it.

Seating: a hill climb on a copy of the colony. Each colonist tries every free
unblocked plot (`colonies_plot_blocked_mask` 0, and no tribal land unless the
colony already works it) with every field job that yields there, and every
indoor job 9..18 the jobs menu offers (`colonies_job_row_offered`, three per
building, the faculty cap for teachers); then every pair tries trading seats;
then every pair tries a chain: one onto the best free plot for a raw job
(sugar .. ore), the other into the workplace that processes it (@JOB 9..14),
since a lumberjack without a carpenter, or a carpenter without lumber, is
worth little alone. A change is kept when the score rises. Tribal land is a
plot the @INDIANLAND table claims, or any unbought plot inside a village's
radius (`colonies_indian_land_purchase_gold` > 0) even before the tribe is
met, where DOS seats without asking and stamps the plot bought: clearing it
(or Peter Minuit) is the player's call.

Score: three turns (`GOV_HORIZON`) of `colony_preview_compute_w` on a scratch
copy, each turn's net goods stocked into its warehouse before the next, so a
stored input runs out and a good stops counting once it reaches capacity
(none for Food, none for a good this colony's Custom House exports). Each
turn adds the goods that went in times per-governor weights, plus bells and
crosses, plus 0.01 per unit of any output (goods gained, bells, crosses,
hammers), so a worker idle in a building with no input moves to anything
that makes something, even output weighted 0. Food: the net counts at its weight (2.5, a colonist per 200),
deficits included; a stock below zero (starvation), or a shortfall with
under four turns of it left in store (`turn_produce_food`'s @FOODLOW, unless
the Colony Report option hides it), costs 1000 a unit, so a stocked colony may
run a deficit but never earns the popup. Likewise a staffed processor that makes nothing
for want of its input (Phase K's "ran out of X", `turn_produce_crumbs`, unless
the Colony Report option hides it) costs 20 a turn each, so a carpenter seated
to burn the last few lumber leaves once it is gone (human governors only; the
AI's `colony_governor_seat_w` gets no popup). Hammers count while there is a
project: fully up to its and the queue's remaining cost, half beyond (the
surplus carries over, TB-57; none under `dos_buggy_behavior`). Every governor
weights hammers (2, Industry 4, Military and Balanced 3); under Cash, while a human colony's project is the Custom House, a hammer weighs twice the dearest good the colony makes now (food and horses aside), or the fields always outbid the carpenters, listed project or not. AI colonies
(`colony_governor_seat_w`, MOD_AI_IMPROVEMENTS) double that, and a building
project that changes the seating (Docks with fishermen to seat, say) prices
its hammers by the per-turn score gain of seating as if it stood, times 20
turns, over its cost, when that beats the flat weight (#1895). A tool the project
still lacks is worth a tool plus a hammer. A convert seated indoors costs 3 a
turn (a third of the output there, +1 in the field). Sale value
(`gov_sale_value`) is the Europe sell price after the nation's tax, 0 for a
boycotted good or during the War of Independence unless one of the nation's
colonies has a Custom House. Cash weights goods at sale value; the others at
a quarter of it plus their own goods (horses always 1.5x the governor's food weight, so breeding pays): Farming food, Industry
hammers, tools, muskets, ore, lumber and a bonus per added tool matched by an
added musket (so blacksmiths feed a gunsmith rather than either working
alone); tools and muskets past 100 in store (a hold) weigh only their sale
share, and the bonus stops there, so the project's hammers come first; each musket from the one that ties the net tools added on loses its own weight, so the net tools stay ahead of the muskets; Politics bells and crosses (bells 1, Farming 0.75, Politics 6; crosses 0.5, Politics 5, for an improved AI mission colony or one with a Church a colonist's 500 over the nation's crosses needed (#1959), 0 during the War of Independence, when Europe sends no immigrants), Military food 3.5 (growth, so horses 5.25), muskets, the tools and ore for them, hammers 3; Balanced, a blend, goods at three quarters of sale value (half for a human's colony; rum, cigars, cloth and coats in full for the improved AI, as for all), food 3 (horses 4.5), bells 1.5 (at 2 it seated three of four colonists in the Town Hall and ran a food deficit), crosses 1, hammers 3, tools and muskets 2 each (100 in store as Industry, with Industry's musket rule but no pairing bonus), ore 0.5. Bells are weighted by SoL: x1.5 under
50%, x1 from 50%. At 100%, the 2 x pop a turn that keeps the colony there
weigh x1.5; at less, SoL slipped to 99% and called the statesman back every
other turn (seat churn only: the +2 latch holds down to 95%,
`colony_prod_refresh_sol_flags`). Bells past that upkeep
only feed the nation's pool (DOS clamps the rebel dividend to the divisor,
FUN_364b_0688), so they get half weight. They get none once every Father is
elected before the declaration, or once intervention is announced and the
pool's signed score word is full. On top, every governor values each bell a
turn, up to 2 x pop, for the SoL it holds: SoL moves every worker's output a
step (+1 at the 50% and 100% latches, -1 per `thresh` Tories,
`colony_prod_sol_bonus` / `colony_prod_tory_thresh`), and the rebel pair's
steady state is bells / (2 x pop), so a bell is worth (1/(2 thresh) + 1/pop)
steps for each colonist, at the average weight of what the colony makes now,
times 0.5 (`GOV_SOL_SHARE`: the steady state is far off). A Cash colony that
made one bell a turn now seats statesmen toward 100%. A specialist out-produces anyone on his
own job, so the swaps seat him there unless his output is unwanted or has no
room, and then he works elsewhere. Where trading seats changes no output (a
master carpenter and a free colonist in a Lumber Mill with more hands than
lumber), 0.005 per expert on his own job breaks the tie, so the expert takes
it and the next pass moves the spare hand to productive work.

Stickiness: a free colonist, servant or criminal already on a sugar, tobacco,
cotton or fur plot whose expert the nation lacks (`turn_produce_discover`'s
on-the-job roll, census by `turn_tally_professions_w`) scores a bonus for
staying. Teaching: a teacher scores per turn for each teacher up to the
number of free colonists, servants and criminals in the colony, more for each
non-expert working his expert job (less one for each expert of his kind
working elsewhere, who could take that place instead), and more the dearer his expert is on
the Europe Train list (@JOB column 3, `colonies_job_train_cost`; untrainable
rows count 0, and the widest price gap is worth less than one such
non-expert), so with no real need the school takes the dearest expert to spare. Only a teacher the school accepts is seated (`colonies_assign_workplace`: @NOTEACHER, @NEEDCOLLEGE, @NEEDUNIVERSITY), by a move or a swap; a refused seat left the colonist to `colonies_auto_assign_idle`, which put an expert blacksmith back in a dry Lumber Mill every turn.
A field expert teacher (farmer, fisherman, ...) also scores his graduates'
future surplus: his yield over a non-expert's on the best open plot for the
job, at the governor's weight for it, times the turns left to 1850 after he graduates over the turns he takes (`gov_teach_payback`: 4 / 6 / 8 by school level; #1957), while
the colony has more such plots than experts (a fisherman needs the Docks). An indoor expert teacher (Carpenter, Statesman, craftsmen; #1958) scores the same payback on a flat surplus of 3 (`GOV_TEACH_INDOOR`) at the weight of his output (hammers, bells, crosses, or the good), while the colony has his workplace and fewer than three experts of his kind. Under
Military (Balanced: half) a Veteran Soldier teacher also scores his graduates as 50 muskets
each over the College's six turns (`GOV_VETERAN_MUSKETS`, about 42 a turn),
so a veteran with students teaches, and the College probe builds the College
for him; a seated teacher is not moved while there
is a student, and is free to work once none is left. Unseated workers
(`idle_job1`) are not moved; no one enters or leaves the colony. The result is
committed through `colonies_assign_field_w` / `colonies_assign_workplace`, the
player's own calls, for the colonists that move.

Construction: only when no project is queued and the current one is "(No
Production)", a built building, or no longer startable. Cash puts the Custom
House first of all once it can be built (Peter Stuyvesant). When a good has no
room left, or fills within three turns at its current rate, Warehouse and
Warehouse Expansion go first; then the Docks, the next unbuilt tier of the
school chain (Schoolhouse, College, University) and of the church chain
(Church, Cathedral), and the Custom House, each when the seating, rerun as if
it stood, scores over 2 a turn more (`gov_probe_rows`: fishermen for sea plots
that beat what the colonists do now, teachers for spare students, preachers
for hands whose best job is worth little; the Custom House is probed with the
weights rerun, exporting what the colony exports now or every good if none,
so it pays through sales past a boycott or the War of Independence and stock
that no longer fills the warehouse); only Industry also lists the Docks, for its ships;
then the governor's list (Cash first tries every
crop chain that pays, most valuable first, each through all its tiers, house,
shop and factory, the Fur Trading Post included: a chain is worth the crop
the colony grows now, or its best seatable plot if more, at the processed
good's sale value, so a boycotted good with no Custom House drops out; Industry ends with Artillery and ships; Military puts Stockade, Armory, Fort, Stable, Fortress first, builds the
Blacksmith's Shop and Iron Works for the musket line, and ends with Artillery
and the Privateer, which like every ship needs a Shipyard; Balanced lists Docks, Lumber Mill, Warehouse, Printing Press, Schoolhouse, Stable, Blacksmith's Shop, Newspaper, Custom House, Church, Warehouse Expansion, Armory, then Cash's crop chains, and never the Stockade, which stops the colony being abandoned).
The first startable row is picked; with none, "(No Production)", and the
hammers bank for a later turn. A unit project (Artillery, Wagon Train, ships)
repeats after each unit; when one completes and no queued plan takes over,
`colonies_try_complete_unit_construction` sets `governor_rethink` (bit 6 of
the record 18 byte), and the next governor run picks anew once, as if the
slot were empty, keeping the unit when nothing listed is wanted. On that pick
the unit just built goes last, so the list's units take turns (Artillery,
Privateer, Artillery, ...; Industry's Artillery and ships likewise). Kept, it
then runs on until the next unit completes. A capture (`colonies_capture_show_ex`) resets
the governor to none. Covered by `unit_colony_governor`.
