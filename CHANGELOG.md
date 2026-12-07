# Changelog

Player-facing changes. Bracketed numbers are [docs/port_bugs.md](docs/port_bugs.md) row ids (closed
rows live in [docs/archive/bugs_closed.md](docs/archive/bugs_closed.md)).

## 1.2.5 — 2026-12-07

Covers `1.2` (2026-11-16) to 2026-12-07: 179 commits. Not exhaustive.

### New

- Mod: AI improvements, much extended. Improved AIs pay building upkeep
  and stop cheating on inputs; they recruit and steer experts, teach,
  preach, pioneer (roads, centre-tile plowing), build shops and
  warehouses, arm and defend by threat, run privateers and frigate
  escorts, haul with wagons and ships, use governors, and play Cortes,
  Brewster, Franklin, de Witt, Fugger and boycotts like the player.
- Mod: colony governors gain teaching, projects, Custom House, docks,
  expert use, stable/stockade values and Industry/Balanced modes.
- Mod: alternate map generator keeps off map edges, makes 1-tile islands,
  better rain and rivers, no trees on tundra next to arctic.
- Hard King: Tory uprisings also strike before the REF lands, up to
  difficulty + 1 a turn.
- Option: colony borders (dotted outline of each colony's work tiles, in
  the nation's colour; per campaign).
- Option: unlimited trade routes (past DOS's 12; extra routes saved in a
  port extension chunk).
- Escort columns: Ctrl+click units in the stack picker, then give a move
  order; the group moves together at its slowest member's pace. Treasure
  trains can be escorted.
- 100 more colony names per nation.
- Faster slides for groups, automated units and trade-route runners.
- DOS-bug fix toggles: signed tax byte and Europe market pressure wrap
  (fixed by default, DOS behaviour available).

### Fixes

- Free nations: Franklin's peace now asks the player; "our forces shall
  stay" no longer withdraws them; leader title reads "the President".
- Privateer allegiance and visibility.
- Artillery repaired when withdrawn to Europe.
- Units in a colony stay hidden after combat there.
- Ships accept a Go To ending at landfall.
- AI wagon no longer demands from an empty colony.
- Load / retire / new game no longer leaks state into the next game.
- Arsenal gets the Adam Smith factory input discount (DOS bug DB-113).
- "Efficient government" popup no longer shows while the Tory penalty
  still applies.
- Governor no longer seats an expert in a dry building every turn.
- Ships landing from Europe together share their riders as DOS; trade
  route ships skip captured stops; succession keeps the heir's SoL
  divisor; burial-mounds answer runs the rest of the move.

## 1.2 — 2026-11-16

Covers `1.1.5` (2026-11-10) to 2026-11-16: 105 commits. Not exhaustive.

### New

- Mod: colony governors (Farming, Cash, Industry, Politics, Military),
  set from the colony screen's CHANGE button. They seat colonists, pick
  builds, teach, and can autobuy missing tools; shown on the Colony
  Advisor report.
- Mod: AI improvements. Rival Europeans play by the player's rules (no
  free gold, goods or experts), use pioneers and governors, avoid native
  village sites.
- Mod: alternate map generator (plate tectonics, erosion, winds, rainfall,
  temperature) for NEW WORLD and CUSTOMIZE.
- Mod: passengers keep their ship (DOS ship switch now a toggle).
- Option: unlimited colonies (past DOS's 48; extra colonies saved in a
  port extension chunk DOS ignores).
- Option: tiny colony names.
- Construction queue: always available, clearer queue display.
- Wagon Trains can Fortify from the colony screen.
- Score screen fits empires with very many colonists.
- Faster unit moves with Fast Piece Slide on.
- Ask before quitting on window close, from reports or over open popups.
- Window icon.

### Fixes

- Screens closer to DOS: sidebar minimap, orders lines, wood grain, menu
  bar, colony centre tile, Europe buttons and market strip, Colonizopedia
  lists. [1844]-[1853]
- Ship winning a high-seas attack kept its moves. [1854]
- AI land units froze in long sessions until reload. [1855]
- Silent war after an AI Privateer seized cargo. [1856]
- Join Colony works after the declaration of independence.
- Break Treaty no longer sticks when the attack is called off.
- Buying a project no longer cuts hammers already past its cost.
- Trade routes: skip stops another nation captured, pick up passengers,
  boycott fix; wagon routing and pathfinding fixes.
- Census counts Europe-side units; Europe arrival with a full high seas
  destroys nothing.
- Event zoom works for colonies past the 64th; stuck drags after a quick
  click.

## 1.1.5 — 2026-11-10

Covers `1.1` (2026-11-06) to 2026-11-10: 77 commits, 382 bug rows
resolved, mostly from a DOS-fidelity audit. Not exhaustive.

### New

- Mods: GAME > Mods for New Games checklist on the title menu. Each mod
  is stored per campaign; all are off by default except the Go To fix.
  Former `divergences` QoL options (Plan Pioneer, scout/ship auto-explore,
  hard King, current vision) moved here. Also new: construction queue
  (Shift-click), native wagon loot, raid scalps, building population
  floor and colony ABANDON button, Royal mercy tax cut, late Founding
  Fathers, Town Hall tiers, building upkeep, King's Audience chamber
  (VIEW menu), tribe mood reports, computer scouts spying, AI treaty
  cancel notices. Extra text lives in `data/mods/`.
- Construction picker shows, in grey, projects only a queued one unlocks
  (Drydock behind Docks).
- Unit slide and combat lunge animate like DOS (16 one-pixel steps).
- Faster map rendering.

### Divergences (DOS bugs no longer reproduced)

- A ship Go To no longer bounces between two tiles forever. [1576]
- More DOS bugs documented and kept out (Esc at scout/trade prompts
  acting as a choice, Warehouse Expansion tools drain, ...). [1521] [1563]
  [1602] [1608] [1615] [1625] [1649] [1670] [1720] [1727] [1728] [1748]
  [1764] [1767]

### Gameplay

- European AI follows DOS more closely: colony jobs, pioneers,
  missionaries, scouts, Europe trade, ship plans, landings. [1455] [1456]
  [1479] [1494]-[1498] [1585] [1600] [1621]-[1629] [1647]-[1657]
  [1667]-[1669] [1837] [1842]
- Native contact and diplomacy: village trade, Speak With Chief, Live
  Among the Natives, missions, incite, land claims. [1459] [1460] [1473]
  [1480]-[1482] [1501]-[1514] [1594] [1616]-[1620] [1630] [1635]-[1641]
  [1644] [1680] [1694]
- King and WoI: REF landing tiles, intervention, Continental Army, the
  Declare gate, Tory uprisings; free-Frigate offer restored. [1454] [1457]
  [1458] [1471] [1472] [1500] [1593] [1646] [1658] [1660] [1662]-[1664]
  [1666]
- Combat: fort fire target, Revere militia, capture plunder, raid damage
  to ships. [1483]-[1486] [1524] [1681] [1791] [1792] [1794] [1817] [1839]
- Movement and ships: map Load/Unload Cargo work, Sentry/Fortify keep a
  Go To, boarding with two ships on a tile, DOS hold order. [1452] [1493]
  [1574] [1588] [1589] [1606] [1730] [1778] [1780]-[1783] [1803]-[1805]
  [1838] [1840] [1841]
- B no longer founds colonies with Converts, artillery, wagons or
  treasure; H no longer sails ships to Europe. [1453] [1476] [1496] [1527]
  [1529] [1648]
- Colonies: births not capped at 32 colonists, burnt Church/Schoolhouse
  workers become Carpenters, Founding Father elections, warnings repeat
  as in DOS. [1461] [1462] [1475] [1516]-[1520] [1523] [1557] [1591] [1683]
  [1684] [1692]-[1696] [1700]-[1702] [1733] [1777] [1821] [1822]
- Europe: dock order, Fountain of Youth cancel recruits nobody, manual
  Sail drops the trade route, voyage length and boycott cost. [1463] [1477]
  [1492] [1525] [1587] [1677] [1679] [1707] [1709] [1722] [1815] [1823]
- Trade routes: correct High Seas tile for Europe stops, no stop
  serviced with 0 moves, stop deletion. [1469] [1682] [1718] [1719] [1721]
  [1746] [1750] [1753]
- Map generation and custom maps follow DOS. [1466] [1540] [1541] [1559]
  [1645] [1673] [1674] [1762] [1763]
- Saves: zoom kept, holds and tools written as DOS, loading accepts what
  DOS accepts. [1572] [1575] [1599] [1601] [1798] [1809] [1810]
- Score uses DOS 16-bit math. [1598] [1807] [1808]

### User Interface

- Europe: dragging goods to the market sells the right hold; ship-to-ship
  transfer in the harbor. [1550] [1704]-[1706] [1731] [1732] [1739]-[1742]
- Map sidebar, colony screen, reports and map drawing match DOS. [1467]
  [1468] [1488] [1530] [1542]-[1549] [1554] [1568] [1569] [1595]-[1597]
  [1675] [1676] [1686]-[1691] [1697] [1698] [1710]-[1717] [1735]-[1738]
  [1770]-[1773] [1775] [1785] [1786] [1799]-[1802] [1806] [1829] [1830]
  [1832]-[1835]
- Input: either mouse button confirms dialogs, Esc keeps option toggles,
  Enter opens colonies. [1474] [1526] [1539] [1562] [1566] [1582] [1672]
  [1724] [1743] [1745] [1755] [1757] [1758] [1812] [1828] [1843]
- Popup order and wording, cinematics, music cues, Cheat menu and MAPEDIT
  follow DOS. [1464] [1465] [1487] [1489] [1491] [1499] [1503]-[1505]
  [1522] [1531]-[1538] [1551]-[1556] [1564] [1565] [1567] [1573] [1583]
  [1590] [1603] [1609]-[1614] [1617] [1619] [1620] [1632] [1633] [1640]
  [1659] [1661] [1665] [1671] [1678] [1702] [1752] [1754] [1756]
  [1759] [1760] [1768] [1769] [1774] [1779] [1793] [1811] [1814] [1816]
  [1824]-[1827]

## 1.1 — 2026-11-06

Covers `1.0` (2026-11-01) to 2026-11-06: 247 commits, 85 bug rows
resolved. Not exhaustive.

### New

- macOS (Apple Silicon) release build.
- Unit groups (QoL): hold Shift in the stack picker and click units; orders
  then go to every marked unit.
- Stack picker grows to fit at high resolutions.
- `divergences.hard_king` (off by default): REF lands several waves a turn
  by difficulty, seizes occupied landing tiles, weighs nearby defenders.

### Divergences (DOS bugs no longer reproduced)

- Surplus hammers, liberty bells and crosses carry over instead of being
  thrown away.
- Custom House keeps tools the queued project needs and is not shut by any
  passing foreign warship; a failed Europe purchase refunds the gold.
- Assorted AI fixes: Military Assistance tribe pick, int16 overflows in
  diplomacy, missionary revisit gate, Brave despawn walk, early AI Artillery
  price.

### Gameplay

- Large DOS-fidelity pass on movement, boarding, sentries and wake-ups,
  Indian visits and demands, native raids, Europe arrivals, trade routes,
  fort fire, succession, Tory uprisings and the REF. [1433]-[1448]
- Attacking a colony's militia and losing now costs the attacker. [1375]
- Ship passengers no longer leave with the wrong ship. [1370]
- Units running a Go To no longer take other orders; a refused Go To keeps
  its moves; Sentry no longer spends moves. [1414] [1439] [1447]
- A ship bumping a garrisoned foreign colony gets the trade menu. [1415]
- Ship-to-ship partial transfers keep the rest of the hold; gunless winners
  cannot sink ships. [1417] [1418]
- Europe buy with too little gold is refused, not partly filled; full dock
  no longer crashes. [1018] [1416]
- King's retirement and war warnings fire at the DOS point of the turn and
  repeat each turn; losing the WoI with no colonies shows the defeat. [1387]
  [1389] [1391] [1392]
- Score (F10) counts live units and colonists. [1431]
- Automated Scouts no longer stall or loop. [1369] [1385] [1449] [1450]
- Saves: connectivity planes, damaged-ship state and DOS bytes written
  correctly; Col1 lane hulls round-trip. [1368] [1381] [1409] [1429]

### User Interface

- Colony events and war popups scroll the map to the scene; missing music
  switches added. [1393] [1394] [1401] [1402]
- Indian alarm marks during the WoI show the crown in white.
- More invented English replaced by DOS text or removed. [1405] [1410] [1413]
- Europe buy keys and colony dock orders follow DOS. [1395] [1412]

## 1.0 — 2026-11-01

Covers `0.9-beta` (2026-10-27) to 2026-11-01: 66 commits, 60 bug rows
resolved. Not exhaustive.

### New (port-only, off by default in `settings.json` `divergences`)

- Pioneer plan: VIEW Plan Pioneer marks tiles to clear, plow or road;
  ORDERS Automate (`Q`) works the plan.
- Scout and ship Automate: explore until nothing unseen is in reach.
- Current vision: fog veil over tiles none of your units or colonies see
  now.

### Gameplay

- Foreign units show only when your units or colonies could see them.
- Natives visit colonies again: gifts, food begging, demands. [1322]
- RNG streaks no longer run ~18x longer than in DOS. [1324]
- Speak With Chief rolls fairly and plays the village tune. [1311] [1320]
- Ships from Europe sail to their own exit tile, also after save/load;
  John Paul Jones' Frigate spawns in the right lane. [1312] [1319] [1328]
  [1361]
- Captured colony takes the loser's ships in port. [1313]
- Mercenary arrival names the seller. [1314]
- Make Landfall puts every unit ashore. [1326]
- A criminal blessed in Europe sails back as a missionary. [1317]
- La Salle's Stockade goes to the admitted colony only; ship repair needs a
  Drydock. [1329] [1330]
- DOS bugs fixed: one-sided wars, Go To ping-pong, Custom House in a
  captured colony exporting nothing.

### Controls

- Mouse wheel on the map zooms in and out.
- Europe Sail Away Yes/No no longer goes deaf. [1360]
- Automated Pioneer out of tools leaves Automate at once. [1318]

### User Interface

- Colopedia: terrain titles fixed; Game Concept pages are title-only as in
  DOS. [1327] [1331]
- Native food offer no longer cut off; more typed English removed.
  [1332] [1337] [1362]

### Map editor

- Dialogs, help font, minimap box, name labels, ESC and window close fixed.
  [1303]-[1310]

### Windows

- Settings save after the first one works. [1338]

## 0.9-beta — 2026-10-27

Covers `0.8-beta-bugfix-1` (2026-10-22) to 2026-10-27: 103 commits, 139 bug
rows resolved. Not exhaustive.

### New

- Map editor: `opencol-mapedit`, port of MAPEDIT.EXE, ships in the packages.
- Hot-seat multiplayer (`-K` or env `COLONIZE=MULTI`); DOS hot-seat saves
  load and save back. [1290]
- Self-running demo (`-D`) and CHEAT Set Human → None autoplay.
- Cheat mode complete: Alt-W/I/N unlock, Reveal Map, Advance Revolution, Set
  Human, Kill Indians, Create Unit, colony and Europe cheat keys.
  [1169]-[1173] [1177] [1178] [1221]
- F1 on the colony and Europe screens opens the article for the focused
  panel. Europe ship menu added. [1176]
- Hall of Fame lives in DOS `HALLFAME.DAT`. [1289]

### Gameplay

- Lost City Rumours no longer roll the same outcome all game. [1253]
- Pioneer tools no longer refill to 100 after a trip to Europe. [1238] [1247]
- Native land, first contact and Attack Village do what the original does;
  Pioneer P/R ask about native land. [1174] [1175] [1214] [1228] [1230] [1233]
- Treaty breaks, sneak attacks and Rebel/Tory war messages fixed; ships
  entering a foreign colony act again. [1252] [1256] [1258] [1259] [1261]
  [1300]
- Rival AI no longer runs human colonies. [1263] [1291] [1297]
- Build Colony uses the selected unit; Activate reaches any unit in a stack;
  Treasure under Go To gets the galleon offer. [1234] [1241] [1249]
- Removing a colony keeps trade routes right; construction list and Disband
  follow the original. [1168] [1179] [1218] [1223]
- Game end: 1850 wartime end scores; ending screens take clicks and keys as
  the original. [1227] [1231] [1232] [1245] [1273]

### Controls

- Esc on the map asks before quitting; Q, S, L, D, U, =, + do what the
  original does. [1182] [1184] [1248] [1257] [1294] [1298] [1299]
- Turn no longer stalls after loading a save or leaving a colony; End of
  Turn prompt appears when units run out. [1236] [1237] [1239] [1301] [1302]

### User Interface

- Dialogs wrap, centre, size, page and highlight like the original; Up/Down
  wrap; Go to Place, Find Colony and Custom House use the original dialogs.
  [1180]-[1183] [1186]-[1203] [1208]-[1217] [1222] [1224]
- Colony screen matches the original: tabs, Exit label, ship header, Tory
  figure, Stable badge, roster order, focus blink. [1274]-[1286] [1293]
  [1295] [1296]
- Europe top bar, Loading box and dialog sizes fixed. [1187] [1282] [1292]
- Text fixes in many popups. [1164] [1225]-[1226] [1229] [1250] [1251]
  [1262] [1265] [1287] [1288]

### Saves

- Reloaded colonies keep their building layout; Set Human no longer corrupts
  the picked nation. [1166] [1172] [1266]

## 0.8-beta-bugfix-1 — 2026-10-22

- Map around report, colony and other screens now keeps its own colours
  instead of being tinted by the screen's palette.
- No more Lost City Rumour popups and tunes for rumours explored by AI
  Europeans. [1163]

## 0.8-beta — 2026-10-22

Covers `0.7-alpha` (2026-09-29) to 2026-10-22: 260 commits, 167 bug rows
resolved. Not exhaustive.

Headline: with the human idle, the AI and natives now play byte-identical to
the 1994 binary under the same seed: 1492-1599 on a random map, 1501-1569 on
the Americas map, and a War of Independence. Save+reload no longer changes how
a game continues.

### Gameplay

- Natives: alarm, raids, gifts, demands, mission burning and Brave colony
  visits follow the original. [1000]-[1008] [1010] [1060] [1133]
- Europe market prices, drift and AI trade pressure match the original for all
  four nations; Sell All skips boycotted goods. [1011]-[1017] [1022] [1047]
  [1050] [1051] [1058] [1084]
- Europe docks: queue order fixed, invented 8-ship / 32-colonist caps removed,
  unit limits and "too many units" match the original. [999] [1067]-[1073]
- Privateer attacks no longer start wars; capturing a colony really ends peace.
  [992]-[995]
- Naval combat, drydock choice and unit rotation (sentried, fortified,
  repairing) fixed. [715] [996] [997] [1140] [1141]
- Colony production order, Custom House, mine depletion, spoilage, Bolivar and
  tea party fixed. [1014] [1023]-[1025] [1089] [1143] [1145]
- War of Independence: victory sequence, intervention, rebel/tory freeze,
  succession and REF landings fixed. [878] [1054] [1055] [1144] [1162]
- Americas maps no longer lose most Lost City Rumours to Braves. [1160]
- Optional `divergences.unlimited_units` setting lifts the original's unit cap
  (off by default; see docs/settings.md).
- 36 bugs of the original are no longer reproduced, listed in
  docs/dos_bugs.md.

### AI

- Rival Europeans found, staff and run colonies, sail, trade and path as the
  original does; invented behaviour removed. [530] [711] [712] [964] [971]
  [1027]-[1046] [1048]-[1053] [1056] [1062] [1074] [1093] [1095] [1130]
  [1134]-[1138]

### Saves

- Save+reload keeps all live state, including Europe docks, and new games no
  longer inherit the previous game's leftovers. [1071] [1087] [1103] [1128]
  [1129] [1150]
- Hall of Fame and settings.json writes fixed. [1086] [1115]

### User Interface

- More invented English text replaced by the original's own. [1083] [1099]-[1101]
  [1123] [1156]
- Map menu is modal; popups no longer dropped in big empires. [1077] [1091]
- Colony screen, Go to Port, trade-route editor and village menu fixes. [998]
  [1075] [1078]-[1080] [1139] [1148] [1151] [1153]-[1155]
- Ship sinking dissolve works in resized windows; rival alarm marks draw
  correctly. [1061] [1161]

### Stability

- Exit crash in audio fixed; very long games no longer disable AI latches.
  [1092] [1094]

## 0.7-alpha — 2026-09-29

Covers `0.6-alpha` (2026-09-20) to 2026-09-29: 156 commits, ~520 bug rows
resolved. The lists below are **not exhaustive** — they pick the changes a
player is most likely to notice.

Two themes: a per-feature audit pass that walked every unit, job, building and
sound cue against the 1994 binary (and deleted the port's invented behaviour
wherever the two disagreed), and a save/load overhaul that fixed a long tail of
state which silently reset on reload. The project is now called **OpenCol**; the
binary is `opencol`.

### Gameplay

- Rival European AI plays properly: it expands, its colonies pick real build
  projects, its Pioneers plow, clear and road, and its ships no longer idle in
  Europe or circle the map. [953] [954]
- AI colonies seat workers sensibly — food tiles get farmers and fishermen,
  building jobs are not abandoned, and colonies stop starving for no reason.
  [562] [567] [568] [569] [572]
- Braves attack units caught in the open instead of standing next to them, and
  raids burn the lowest owned building tier as the original does. [822] [925]
- Factory-tier production math matches the original when inputs run short —
  Rum, Cigars, Cloth, Tools and Muskets. [897] [910]
- Coastal forts no longer fire on neutral or allied ships. [465]
- Treasure Trains need the right Galleon capacity and cash in correctly,
  including the King's transport offer. [484] [736] [738]
- Veteran Dragoons harden into Continental Cavalry, not Continental Army. [534]
- Founding Father effects corrected (Bolivar, Brebeuf, Las Casas, Pocahontas);
  more invented effects removed. [476] [477]
- Trade routes actually carry their configured cargo instead of running empty.
  [949] [982]
- Wagon Trains can no longer board ships. [482]

### Graphics

- Damaged and sunk ships pixelate away inside the dissolve animation, whether
  the kill came from combat or from a coastal fort. [462] [464]
- Your own winning unit no longer plays the death dissolve. [533]
- Map draw order fixed so plowed fields sit correctly under roads and rivers.
  [622]
- Units outside a colony keep the original's fixed position as the
  fortification is upgraded. [536]
- Damaged Artillery uses its damaged icon, and the sidebar shows a repair
  countdown instead of a stale order letter. [763] [705]

### Sound

- Every sound cue in the original was traced and wired: combat now picks the
  attacker- and defender-specific shot, loss and sinking cues, native attacks
  get their own stings, and colony, Europe, mission, tea-party and raid events
  all fire the right sound.
- Title-menu music is back — the menu opens on the Natives theme and then
  cycles tunes like the map does.
- The three original option flags (Background Music, Event Music, Sound
  Effects) now gate exactly what they gate in the original.
- Scout and native-encounter cue order fixed. [502] [729] [765] [849]

### User Interface

- Report screens repaired: Religious, Congress, Economic and Naval Adviser had
  wrong fonts, missing columns and mis-formatted numbers. [973]-[979]
- Popups that showed blank choice labels now show their text, and a batch of
  invented English popup strings was replaced with the original's own text (or
  removed). [541] [542] [543] [983]-[990]
- Unit and sidebar names corrected, including Continental Cavalry showing as
  "Soldier". [538] [591]
- Diplomacy text no longer substitutes a nation name for a leader's name. [468]
  [474]
- The colony jobs popup lists indoor jobs, not just the nine field jobs. [900]
- Trade route editor regained its table headers; long cargo names stop
  overflowing. [945] [946]
- Simultaneous fortress fire resolves one combat at a time instead of stacking
  every announcement ahead of every result. [535]
- "This unit cannot attack" no longer wedges input during a Go To. [469]

### Quality of Life

- Optional message log strip under the screen (`display.window_log_lines` in
  settings.json, 0-24 rows) keeps the popups you just dismissed readable.
- Placing a colonist from the fence picks a job that makes sense for the tile.
  [944]
- Sentried units wake for approaching enemies, including REF landings. [539]
- Popups raised inside a colony are no longer held back by a detour to the map
  or the Colonopedia, and the docks-required warning appears at once. [950]
  [951]
- Confirmation prompt restored before attacking a village on reduced movement.
  [940]

### Technical Improvements

- Save/load: a long list of state that used to reset on reload now survives —
  cargo on trade-route carriers, ships' passengers, Brewster's immigration
  filter, and more. [972] [981] [982]
- The original's music driver is emulated rather than approximated, so song
  selection and the tune pools behave as the DOS build does.
- `docs/known_divergences.md` records the deliberate differences from the
  original, so they stop being re-reported as bugs.
- The largest source files were split by feature (AI, colony, Europe, units,
  reports, turn, game loop) with matching test targets.

## 0.6-alpha — 2026-09-20

Covers `0.5-alpha` (2026-09-05) to 2026-09-20: 160 commits, ~130 user-reported
bug rows resolved.

Two themes dominate. First, the rival-European and native AI stopped being an
approximation: the original's own decision logic now runs end to end, and around
five thousand lines of OpenCol-only invented AI behaviour were deleted. Second, a
long audit pass removed invented rules throughout the game — Founding Father
effects, native mechanics, combat rules and trade flows that came from wikis and
guesswork rather than the 1994 binary — and replaced them with what the original
actually does. Expect rival nations to behave noticeably differently, and expect
a handful of familiar "features" to be gone because they were never real.

### Highlights

- Colonies with a Shipyard can build ships — Caravel, Merchantman, Galleon,
  Privateer and Frigate, at the original's costs. Previously the build list held
  only Artillery and Wagon Trains. [481]
- Rival AI ships no longer sail in visible loops or wobble in place for dozens of
  turns; idle ships roam and warships engage. [449] [451]
- Rival AI land forces are no longer passive during the War of Independence; the
  war now actually resolves. [522]
- Trading with a foreign European colony works the way the original does: a
  loaded ship or wagon bumping the colony opens the real trade dialogs, where
  they name the cargo they want and you choose goods or gold. It now requires
  Jan de Witt (otherwise you are refused for mercantilism), is blocked during
  war, and is human-only — the AI never attempts it. The old invented "dock
  inside a foreign colony and transfer cargo freely" flow is gone. [475]
- Difficulty affects combat again, as in the original: beginner handicaps that
  were missing are in, on Discoverer an undefended colony of yours cannot be
  taken in the first 80 turns and your own attacks hit twice as hard, and a
  fabricated Discoverer penalty on your attacks is gone.
- Turn order follows the original's interleaving — some rivals, then the natives,
  then the remaining rivals, then the King — rather than a simplified
  human-first order.

### Colonies and production

- Hammer production now debits lumber every turn. Lumber used to drop correctly
  one turn and then bounce back to full the next while carpenters kept working.
  [466]
- Production previews now match what the turn actually produces (food, hammers,
  and the lumber consumed).
- Sons of Liberty percentage updates the moment a colonist joins or leaves,
  instead of at end of turn. [447]
- Schoolhouse teaching progress survives save and reload, and exported colonists
  no longer look fully trained when they are not. [506]
- Specialists in a colonist's job menu gained the **Clear Specialty** option,
  returning them to Free Colonist. [431]
- Running out of tools now reverts the right specialists instead of flattening
  them to plain Colonists, and on-the-job skill learning happens at most once per
  job. [509]
- Cargo can be dragged straight from one docked ship into another's hold, without
  a detour through the warehouse; shift-dragging performs a real transfer with an
  amount prompt instead of being misrouted through warehouse logic. [432]
- A colony's "enemy ship blockading the port" flag, which gates the Custom House,
  no longer gets stuck — it refreshes every turn.
- Clicking an already-built Carpenter's Shop (and some other buildings) no longer
  claims it has not been built. [430]
- The warehouse-full spoilage warning quotes the correct existing stock, capacity
  and deposited amounts. [433]
- Opening a colony lands on the Construction view rather than Production. [443]
- The construction cost popup uses green text, right-aligns hammer and tool
  costs, and pages through long lists instead of splitting into columns. [436]
- The build preview no longer shows a hammers restriction that does not exist in
  the original.

- Units standing outside a colony's fence, stockade, fort or fortress are drawn
  at the original's fixed position instead of shifting down as the fortification
  is upgraded. [536]
- "Need tools to finish construction" warnings are back; they had gone silent
  when the colony produced no hammers that turn, or when the project was a unit
  (Artillery, Wagon Train, ship) rather than a building. [537]
- A single ton of pre-existing warehouse overflow now stays in store instead of
  being silently clamped away, matching the original's rounding.

### Combat

- Attacking a foreign colony always asks for confirmation, including an
  undefended one. [437]
- Destroyed, sunk and demoted units pixelate away with the original's dissolve
  effect instead of vanishing or leaving a stale sprite. Damaged ships now
  disappear inside that animation instead of sitting visible on the map until
  your next turn. [462]
- Ships sunk by coastal forts play the sink animation. [464]
- Coastal forts fire only on enemies and Privateers — no longer on nations you
  are at peace with. [465]
- Ships sailing past enemy warships, Forts and Fortresses are slowed or stopped
  and lose movement points, with the original's escape messages. This replaces an
  AI-only invented "naval ambush". [455]
- Native raids were badly broken: villages could attack and gift in the same
  encounter, raid without ever reporting losses, and re-raid the same colony free
  of charge every turn. Fixed. [442]
- A ship that loses to a coastal fort sails on undamaged; the port used to freeze
  its movement.
- Paul Revere's colony auto-defender no longer spends 50 muskets from the
  warehouse — that was invented. It swaps in a temporary Soldier that always
  disappears after the fight.
- Braves attacking Artillery auto-lose, as in the original; the port matched that
  rule too broadly before.
- Post-battle promotion checks the right nation, and only converts soldiers to
  Continental Army under the right conditions. [504]
- The Combat Analysis dialog shows icons beside the bombardment, ambush/terrain,
  fort tier and village-type rows, and the mislabelled "Tories"/"Rebels" rows now
  read "Tory Unrest"/"Rebel Unrest".

- Winning an attack against a Tory stack no longer plays the dissolve death
  animation on your own attacking unit. [533]
- When several coastal forts fire in one turn, each fort's announcement and its
  Combat Analysis resolve one at a time, instead of every announcement arriving
  first and every analysis afterwards. [535]
- Sentried land units wake and drop their orders when an enemy moves adjacent;
  previously they could sleep through a Royal landing beside them. [539]

### War of Independence

- The King's reinforcements generate Regulars and Cavalry for the correct side.
  [505]
- Royal Expeditionary Force units move under the full rival-nation turn logic
  instead of a special-case hunting routine.
- The Crown's invasion force is seeded at the start of the game rather than at
  your declaration, at the original's per-difficulty sizes, and grows by a saved
  royal purse that buys units periodically — replacing an invented
  growth-on-tax-event rule.
- When the Crown's land force runs dry it falls back to a difficulty-scaled Tory
  uprising against one of your colonies, with the original's trigger chance and
  targeting.
- The intervention force is sized from your ally's actual military strength with
  a fixed composition per landing, replacing an invented "three landings on hard"
  rule.
- The King's Man-O-War sails back out to the high seas after a naval battle
  instead of disappearing.
- A tribe defecting to the Crown shows the original's text, and its musket and
  horse adjustment uses the right value instead of over- or under-arming it.
- Trying to sail for Europe after declaring independence explains itself in a
  popup rather than a status-bar line.
- Popups about rival monarchs weighing independence no longer appear absurdly
  early in the game. [424]

- Continental Army mustering happens at the start of the turn after you declare
  independence, not instantly on the declaration turn. [532]
- The foreign intervention force no longer lands twice in one turn; the
  announcement and the arrival are separate events, as in the original. [540]

### Europe, trade and the Crown

- The King's tax audience was rebuilt from a fabricated schedule onto the
  original's turn- and year-based system, with the real scoring formula — rebel
  sentiment, tax rate, treasury, population, turn count — deciding whether and by
  how much taxes move. It shows the real text for each trigger too: victory,
  royal wedding, war, Naval Act, Stamp Act, instead of one generic message.
- Negotiations gained the original's **Military Assistance** request.
- The trade-route sea-stop picker shows a proper destination list.
- Paying back taxes on a boycotted good raises the original's Pay/Cancel dialog
  quoting the sum, and tells you when you cannot afford it, rather than silently
  doing nothing.
- Veteran Soldiers recruited, trained or bought in Europe can arrive already
  mounted as Dragoons, as in the original. [508]
- Damaged ships with no repair port go straight to Europe for repairs instead of
  loitering on the map. [463]
- Custom House and European Status sale lines scroll three times faster. [425]
- The Merchantman's order box is drawn in the right place, and Master Carpenters
  carrying tools look like colonists rather than Hardy Pioneers. [419] [452]

### Natives and diplomacy

- Cancelling a talk popup with Escape no longer wedges diplomacy permanently —
  every later meeting used to fail silently until you restarted. [461]
- Contact and encounter popups for different tribes or nations no longer
  interleave; one meeting finishes before the next starts. [427]
- Moving into a native settlement walks all the way in and opens the menu instead
  of stopping a tile short. [418]
- The village menu lists its options in the original's order, with Attack near the
  end. [501]
- A village holding a grudge follows through and attacks after you refuse a
  demand; distant villages with no grievance can no longer demand anything at
  all; and gifts or demands happen once per real encounter rather than back to
  back. [417] [439] [441]
- Trade, haggle and demand dialogs show the chief's portrait. [422] [426]
- A chief's tales of nearby lands reveal land on the same continent only, instead
  of also uncovering ocean and other landmasses. [492]
- Treaty and diplomacy messages use the correct nationality ("Dutch", "Spanish")
  instead of wrong or post-independence country names. [468]
- Buying horses from a village tops the wagon's hold up to 100 and spills the rest
  into a free slot, instead of producing an illegal 135-horse stack. [471]
- A stray map marker could prompt you to meet a tribe you had never approached.
  Fixed. [416]
- Disturbing a burial ground checks whether you have actually met the tribe
  before applying the relations penalty. [497]
- Removed an invented mechanic where villages could randomly displace or kill
  your Scouts. [499]
- Speaking with a chief who turns hostile plays its sound effect, and a failed
  Cibola search no longer counts against your treasure limit. [502]
- The Incite Indians target menu lists every nation; it used to hide ones you
  supposedly could not afford, which is not how the original behaves.
- Villages breed horses over time, and a village's herd decides whether it can
  field Mounted Braves rather than plain ones.
- Fixed relations disagreeing between how you see a tribe and how the tribe sees
  you.
- The surprise-raid warning is tied to actual war state rather than an internal
  attack counter, and native aggression build-up now reads the right data.
- Razing a native capital, or a village hosting your mission, announces itself;
  the mechanic worked but was silent. Wiping out a tribe's last village now
  announces the tribe's extinction.
- A new sidebar readout — an addition, not in the original — shows what a village
  buys and sells once you have visited it.

### Rival European AI

- The rival-European and native AI now run the original's own logic for goal
  selection, Europe hiring and buying, land unit orders, colony management,
  village growth and Brave movement.
- Rival ships no longer loop endlessly or wobble near one spot for dozens of
  turns. [449] [451]
- Rival ships flee coastal fort fire correctly instead of dawdling beside
  batteries and getting sunk. [470]
- Rival nations can no longer attack you right after signing a treaty without
  declaring war; a sneak attack now triggers the declaration (Privateers
  excepted). [472]
- Rival nations receive cross-driven immigrants and draw from their Europe
  recruit pool; previously they accumulated crosses to no effect. [479]
- Rival colonies staff indoor jobs with the original's logic, choose to build
  units as well as buildings, and Jefferson correctly doubles their bell output.
  [480] [483]
- Rival Scouts explore, patrol and visit villages using the original's behaviour
  instead of an invented wander that left them idle, stay exploring in wartime,
  and are properly mounted when hired in Europe. [493] [494] [495] [498]
- Rival garrisons stop disbanding themselves into colonists. [512] [515]
- Rival Privateers now unload, deliver and sell captured cargo properly. [518]
- Rival nations no longer over-recruit Veteran Soldiers and other experts from
  Europe, and no longer send Soldiers, Pioneers or Colonists on ship-only
  missions such as founding overseas colonies. [510] [511]
- Scenario starts (America and similar) sail their fleets in from Europe and land
  their colonists, instead of stalling on an order to sail to the tile they were
  already on. [490]
- Rival Europeans no longer form or break alliances with each other — that
  machinery was a port invention the 1994 game never had.
- Removed, as inventions with no basis in the original: land units auto-boarding
  transports, Artillery hunting siege targets, evacuating threatened troops,
  ships attacking neighbours on their own initiative, hunting distant enemies,
  building special forts under threat, hand-picking colonists for expert jobs,
  and special-case tool delivery and Europe selling. [513] [516] [517] [519]
  [520]
- The Discoverer trait's free Veteran Soldier is human-only again, and AI Cortes
  no longer collects an invented treasure windfall. [478] [488]

- Rival European ships judge an empty hold correctly (passengers were being
  counted as cargo), which fixes their opening moves and war-transport threat
  checks. [527]

### Map, movement and exploration

- Ships bought in Europe reveal fog on arrival instead of sitting blind until
  moved. [421]
- A "this unit cannot attack" warning during a Go To order no longer traps you in
  a popup loop. [469]
- A unit that has spent its moves cannot disembark until next turn. [423]
- Wagon Trains can no longer be loaded onto ships. [482]
- A Treasure Train fills a Galleon: one per ship, not six. [484]
- Units aboard a ship cannot attack an adjacent enemy unit, village or colony
  from the deck — land first. [485]
- Ships can no longer sail onto the unreachable strip past the western sea lane.
  [429]
- Rival ship movement is visible only near your own units and colonies, not on
  every tile you have ever explored. [450]
- Hills and mountains on the Americas map no longer show forest underneath. [446]
- New-game fleet starting positions are correct; a fleet could previously start
  many tiles from its intended landing spot. [487]
- The Fountain of Youth ruin grants immigrants to rival nations too. [496]
- **Go to Port** and **Go to Place** now open a real destination picker listing
  your coastal colonies plus Europe, with the original's titles and rows.

### Founding Fathers

- Elections resolve at the start of your turn rather than only after you end it.
  [434]
- John Paul Jones' Frigate starts docked in Europe and sails over like a
  purchase, instead of appearing beside a colony. [467]
- Added missing election effects: Bolivar's loyalty boost, Brebeuf upgrading
  existing missions, Las Casas' conversions and Pocahontas' anger reset. [477]
- Removed effects that never existed: Franklin's instant peace, Magellan's extra
  movement bonus, La Salle's yearly stockade re-sweep and Fugger's automatic
  boycott clearing. [476]

### Interface and presentation

- Nearly every message drawn from the game's own text file is now wired with its
  real wording and choices; rows still using approximate or port-written text
  dropped from roughly 190 to 2.
- The Continental Congress bell bar, the Religion cross bar and the chief
  portraits on the report screens match the original pixel for pixel. The bell
  bar no longer collapses into a solid black block, the Indian Adviser's mood
  headband uses the right sprite and position, and the chief portrait in meet and
  diplomacy dialogs sits where it should.
- Aztec and Inca settlements show their proper city (and capital) icon in the
  sidebar instead of a generic village. [414]
- Fixed a palette glitch that put grey patches in the Iroquois chief portrait and
  others. [415]
- Unskilled missionaries wear their own plain sprite rather than the expert
  Jesuit's. [420]
- The Indian Advisor report uses the correct small font for tribe names and
  advancement level. [428]
- The colony sidebar shows singular job titles ("Veteran", "Expert") as the
  original does. [507]
- A Scout entering a foreign colony gets its own menu — meet the mayor,
  infiltrate, attack, or nothing — and both "Meet with Mayor" and "Nothing" now
  work instead of redisplaying the dialog. [438] [453] [454]

### Sound

- The wagon-wheels effect plays when a Wagon Train reaches a colony, not on every
  step. [440]

### Packaging and platform

These landed in commits made a few hours after the `0.5-alpha` tag itself, so
they are already present in the published 0.5-alpha downloads; they are listed
here because they are not in the tagged tree.

- A Windows build: a standalone `colonize.exe` bundling SDL2, FluidSynth and the
  soundfont. You still supply the original game data.
- The Linux release is a single self-contained binary requiring only glibc 2.17
  or newer (any 64-bit distro from roughly 2014) plus X11 or Wayland, rather than
  a folder of libraries.
- Music plays through a bundled TinySoundFont synthesizer when FluidSynth is
  unavailable, instead of dropping to square-wave beeps.
- Soundfont selection moved from an environment variable into `settings.json`,
  which also gained a setting to force which synthesizer is used.
- The window scale option is clamped to a sane 1–8.
- Releases ship third-party license texts and source URLs for every bundled
  library.

### Under the hood

- The codebase was split into a simulation library and a UI library, with the
  dependency direction enforced at link time.
- Three code-smell audits and two duplication audits drove the
  invention-removal and de-duplication passes above.
- Documentation was consolidated: the AI plans merged into one port plan,
  oversized documents split, and conventions / debug-variable / archive indexes
  added.
- A machine-readable map of the rival-European AI control flow was added, with a
  tool that renders it and checks it against the source.
- A naming audit renamed misleading identifiers; the largest source files gained
  section indexes.
- Debug logging now covers Custom House sales, European money movements, Europe
  recruiting and training, and which option you picked in a popup. [410] [411]
  [412] [413]
- Substantial test growth (unit plus golden and smoke AI gates); obsolete DOSBox
  tracing tooling removed.
- Fidelity work with no visible effect in play: a stray dice roll removed from
  chief meetings, a veteran-status check tightened, a mismatched ship-bump
  message corrected, and the rival AI's course-setting and goal-walk rewired onto
  the original's own saved unit fields. [486] [491] [503] [523] [525] [526]

### Investigated, no change

Reports checked against the original and found already correct: native alarm
under Pocahontas [435], Brave wander range [444], horse gifts [445], the odds of
a chief sharing tales [448], the attack/defense stat pairing [514], rival Scouts
visiting your colonies [500], and turn-1 nation placement [489] — though that
last one turned up and fixed a save-compatibility bug for ships en route to
Europe.

Also confirmed as the original's own behaviour: muskets spoiling out of a full
warehouse after a native gift forces two extra tons in [531]; Veteran Dragoons
promoting to "Continental Army" text rather than "Continental Cavalry" [534];
and the sidebar reading "Soldier" under a Continental Cavalry unit, because that
line shows the profession field, which promotion does not rewrite [538].

### Still open

[473] bogus ship-damaged popup after a land combat; [474] diplomacy text filling
the wrong name tokens; [521] [524] [528] [529] [530] rival-AI fidelity residue.
All seven have since been fixed or refuted (docs/archive/bugs_closed.md).
