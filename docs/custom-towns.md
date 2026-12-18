# Custom towns and connected town maps

A mod can add town maps of its own (a second village, a building's interior) and link them to Tristram and to each other with
walk-over transitions. Tristram stays the default: with no mod that registers a town, the game is the 1997 game (same map, same
triggers, same saves).

The game's own example is the Rising Sun (`assets/lua/devilutionx/risingsun.lua`, part of the game, always on): Ogden's tavern built into
Tristram as an interior (see "A building inside a town"
below): a small, candle-lit hall from the street door to a large fireplace, with two tables of four by the fire (a 2-square aisle
between them; eight seats), and a wing with Ogden's short bar (Ogden leans on its end) and, past a half-wall, Garda's kitchen: her stew pot
steaming on the hearth, a dresser, a work table and a ladder (only drawn for now: the loft above is not built). Garda (role `cook`, Ogden's
wife) stands at her pot and speaks her line aloud (`TEXT_GARDA1` names `GardaMenu`, a row that `effects.tsv` adds after the 1997 sounds,
playing `assets/sfx/towners/garda01.wav`; her voice is AI-generated, Qwen3-TTS, and the credits say so); Gillian (`barmaid`) walks a round of the room (`walk`, below). A trophy wall on the hall's west wall (and one plaque by the fire) shows a boss's trophy once its quest is done (`questPieces`: the Butcher's Cleaver, King
Leoric's sword and crown, the Warlord of Blood's blade, Lazarus' staff, Diablo's horn). Its roof fades away for a player whose hero
walks in. It uses this page's API as a mod would and registers no town of its own; the rest of this page describes towns of their own
all the same. It is not a mod: it is run on every (re)load of the mods, before them (`LuaReloadActiveMods`), and cannot be switched
off (tests alone switch it off, `BuiltInTownAdditions`, for Tristram as built in 1997).

A town, or a building's inside, can be dark and lit by the engine, as a dungeon level is (see "Light" below): the example's hall has
an ambient light of 12, a flickering fire, a pair of candles on each table, a lantern on the bar and a sconce, an animated fire in
the hearth, and the heroes carry their own light in. Tristram (and any town without `ambient`) is drawn fully lit, exactly as before;
Tristram (and any town without `ambient`) is drawn fully lit, exactly as before.

## How it fits together

* Every town is **level 0**. Which town the game is in is the *current town* (`GetCurrentTownId()`, the town registry,
  `Source/levels/town_data.{h,cpp}`); each player has a town too (`Player::_pCurrentTownId`): the town they are in, or the one they
  return to from the dungeon.
* Towns are registered from Lua (`devilutionx.towns`). Id 0 is Tristram, built in (`InitializeTristram`); mods use ids 1..99.
* A **town trigger** (`kind = "town"`) is a square: standing on it loads the destination town (`WM_DIABTOWNSWITCH`), and the hero
  arrives at the destination's `townswitch` entry for the town they came from (`fromTown`), else its `townswitch` entry without
  `fromTown`, else its `main` entry. Like stairs, it fires when the hero stands on the square; the cursor on the square or next to
  it shows the label and walks there. Arrival squares must not be trigger squares.
* **Back from the dungeon** (stairs up from level 1, town warps up, a town portal, death) goes to the player's town: the town they
  entered the dungeon from. A town portal's town end stands in the town it was opened from (`Portal::townId`), at that town's portal
  spot for the player.
* **New games** start in Tristram (single player and multiplayer). A **saved game** remembers the town the hero is in; a save from
  before towns loads in Tristram.
* `towns.travel(id)` sends the local player alone to a town, as a trigger does.

## Lua API (`local towns = require("devilutionx.towns")`)

| Function | What it does |
|---|---|
| `towns.register(config)` | registers (or replaces) town `config.townId` (1..99); returns the id or nil |
| `towns.addTrigger(townId, trigger)` | adds a trigger to a town, Tristram (0) included; kept when the town is registered again |
| `towns.addEntry(townId, entry)` | adds an arrival point to a town, Tristram included |
| `towns.moveNpc(townId, role, x, y)` | moves the NPC of a role (default or the town's own) |
| `towns.removeNpc(townId, role)` | takes the NPC of a role out of a town (to have it stand in another) |
| `towns.setNpc(townId, npc)` | moves the NPC of `npc.role` to `npc.x, npc.y` with register's optional NPC fields (`anim`, `frames`, `delay`, `order`, `drawAfter`, `walk`, ...): Ogden leaning on his bar in Tristram |
| `towns.setAssets(townId, assets)` | replaces a town's tileset keys (register's `assets`); `added` appends pieces after the town's own (below) |
| `towns.addSector(townId, { path, x, y })` | places a `.dun` over the town's own sectors; its empty (0) tiles keep their squares |
| `towns.setAutomap(townId, { path, x, y })` | replaces the town's automap `.dun` |
| `towns.addInterior(townId, interior)` | a building's inside under a per-viewer roof (below) |
| `towns.addWalls(townId, walls)` | walls on the grid lines between squares (below, "What blocks the way") |
| `towns.setSolidity(townId, { x, y, rows })` | per-square solidity over the pieces' SOL (below, "What blocks the way") |
| `towns.travel(townId)` | takes the local player to a town |
| `towns.current()`, `towns.exists(id)` | the current town id; whether an id is registered |

Mods are run again whenever the mod list changes; the registry first forgets every mod town and everything mods added to Tristram
(`TownRegistry::ResetModTowns`), so switching a mod off takes its towns with it.

### `register` fields

| Field | Meaning (default) |
|---|---|
| `townId` | 1..99 (required) |
| `name` | display name ("Town"); the default trigger label is "To <name>" |
| `assets` | `dungeonCel`, `megaTile`, `min`, `sol`, `palette`, `specialCels`, `microTileLen` (16), `loadingScreen`, `hdTileset`: the tileset (Tristram's) |
| `bounds` | `{ min = {x, y}, max = {x, y} }`: squares the camera and automap keep to (10..84) |
| `sectors` | `{ { path, x, y }, ... }`: `.dun` files whose tile layer (megatiles of the tileset's `.til`) is placed with its top-left at square x, y |
| `fillPiece`, `emptyPiece` | the piece for squares outside every sector (426) and for a sector's empty (0) tiles (218); a town with its own tileset names a blank solid piece of its own |
| `entries` | `{ type, x, y, warpFrom?, fromTown? }`: `main` (respawn, a hero loaded without a position), `prev` (up from level 1), `twarpup` (`warpFrom` = 5, 9, 13, 17, 21), `townswitch` (`fromTown` = the town left) |
| `triggers` | `{ x, y, kind, label? }`: `nextlevel` (dungeon level 1), `townwarp` (`level`, optional `warp` = catacombs/caves/hell/nest/crypt gate), `town` (`town` = destination id) |
| `portals` | up to 8 `{ x, y }`, one town portal spot per player; with fewer, the others reuse them in turn (Tristram's) |
| `questPieces` | `{ x, y, piece, quest }`: once the quest is done, square x, y is built with that piece (0-based `.min` entry) instead of the sectors' one. `quest` is a name (`butcher`, `skeletonking`/`leoric`, `warlord`, `lazarus`/`betrayer`, `diablo`, `lachdanan`/`veil`, `gharbad`/`garbud`, `snotspill`/`ltbanner`, `zhar`, `anvil`, `blood`, `blind`, `pwater`, `schamb`, `rock`, `mushroom`) or a quest id. Applied when the town is built (entering it, loading a save); quest state is saved and synced in multiplayer, so no message of its own (none) |
| `npcs` | `{ role, x, y, name?, anim?, frames?, delay?, gossip?, walk? }`; role = smith, healer, deadguy, tavern, storyteller, drunk, witch, barmaid, boy, cow, farmer, girl, cowfarmer, cook (Tristram's NPCs when empty; `cook`, Garda, stands nowhere until a town places her) |
| `npcs[].walk` | `{ anim, frames?, delay?, path = { {x, y}, ... }, pauses? = { {x, y, ticks}, ... } }`: the NPC walks a round instead of standing. `anim` is an 8-direction walk sheet (CL2, as a monster's walk, the NPC's own width; one loop of its `frames` (8) is one square, each frame `delay` (2) game ticks); `path` a closed loop of squares, each one step (8-way) from the one before and the last from the first (else the walk is left out); on a pause square it stands (its own animation) for that many ticks. **Cosmetic and local to each client**: a walker is in no square's `dMonster`, so heroes' paths never meet it and no two clients can disagree about one; nothing about it is saved or sent; each client walks it from the start of its round when the town is built, so two players may see it at different places. It waits while a hero stands on its next square, and stands still while the local player points at it, walks up to talk to it or talks to it (so it can always be talked to). It is drawn with the later square of its step and picked by the cursor where it is drawn. |
| `ambient` | 0 (fully lit) .. 15 (dark): the town is lit as a dungeon level, this is its light where no light reaches (none: fully lit, the lights unused) |
| `lights` | `{ x, y, radius, intensity?, flicker?, quest? }`: radius 1..15 (the hero's is 10), intensity 1..15 (15), flicker `none`/`candle`/`fire`, quest: lit once that quest is done (none) |
| `decorations` | `{ x, y, sprite, width, delay?, offsetX?, offsetY?, lit?, patron? }`: an animated CL2 drawn on a square (none); `patron`: a hero class, drawn only while nobody in the game plays it |
| `automap` | `{ path, x, y }`: a `.dun` of automap tiles (as `levels\towndata\automap.dun`) at automap square x, y (none) |
| `music` | a music track path for this town (the stock town music) |

Tristram-only behaviour stays with Tristram: its stairs and warps found by their pieces, the warp gates (catacombs, caves, hell,
Hive, Crypt) opening, the poisoned well, the tree-leaf specials (any town using Tristram's own `.min`).

## Light

A town with `ambient` is lit as a dungeon level is: every square starts at the ambient level (`dLight`/`dPreLight`, 0 = fully lit ..
15 = dark), the game's light tables shade the tiles, the NPCs (drawn through their square's light, as monsters are), items and the other
heroes, and lights brighten it: the town's own `lights`, the local hero's light (`_pLightRad`, 10 plus items, as in the dungeon; the
local hero is drawn fully lit, as in the dungeon) and missiles' lights (a town portal glows). The code is `Source/levels/town.cpp`
(`PrepareTownLighting`, `InitTownLighting`, `ProcessTownLighting`, `TownLightAt`); Tristram and towns without `ambient` never call into
the light list and stay at `dLight` 0.

* **Lights** are the dungeon's (`AddLight` / `ChangeLightRadius`, `DoLighting`'s linear falloff: a light of radius r fades to dark over
  r + 1 squares) with two additions: `intensity` (`Light::intensity`, `DoLighting`'s last argument) dims a light (a level v becomes
  15 - (15 - v) * intensity / 15: a candle of intensity 9 lights its own square to 6, not 0), and a town's light is a fixture
  (`AddFixtureLight`): it lights from a solid square too (a candle on a table, a fire in a hearth; a dungeon's light on a solid square is
  a monster in a wall and stays dark). A dungeon's lights keep intensity 15, so the dungeon is lit exactly as before. 32 lights at most
  (`MAXLIGHTS`), the hero's and missiles' included.
* **Flicker**: `candle` dims a light by a step now and then (a new state every 3 game ticks), `fire` moves its intensity by up to 3
  steps and its radius by one now and then (every 2 ticks). It is a hash of the town, the light's index and the game ticks since the
  town was entered (`TownLightAt`), never the game's random numbers, so it changes nothing in the game state.
* **Level data, no messages**: the lights are placed when the town is built (entering it, a loaded game, a multiplayer join) from the
  mod's config, which every player must run anyway. Nothing about them is saved or sent; light changes nothing but what is drawn. Two
  players in the town see the same light on every square; the flicker's phase starts when each entered the town.
* `quest`: a light that is lit once a quest is done (as `questPieces`, evaluated when the town is built).
* **HD**: a lit town's lights are the HD layer's dynamic lights too, as a dungeon's torches are (`GatherHdDynamicLighting`,
  `TownHdLight`): on the light's square, as far as its game light reaches (radius + 1), as bright as its `intensity`, flickering with its
  `flicker` (the game light's steps move it by half as much, under the layer's own smooth flicker), in its `color = { r, g, b }` or, without
  one, in firelight (`fire`, a dungeon torch's colour), candlelight (`candle`) or white (`none`). They light the HD art through its normal
  maps (the room, the NPCs, the patrons, the heroes, items) on the squares `TownDynamicLightRegion` gives the layer
  (`hd::SetDynamicLightRegion`): every square of a town with its own `ambient`, else the squares of a dark inside while the local view
  has its roof off. There the heroes carry no lantern (their light lifts the game's light only; their casts still light the room).
  What stands elsewhere (the street in daylight, a roof) is graded by its light level as before (`hd.hpp`, "Shading"),
  and so is what the game draws unlit other than a figure (a fire's flames: their own light). A dark town's art is best rendered under an
  even, neutral light (no light baked in), so the engine's lights do the lighting. The example's art is
  (`work/tavern3d/build_tavern.py --light neutral` in the remaster repo).

**Decorations** are animated sprites on squares, drawn after the square's pillar and before what stands on it (as a level's object is),
not objects: nothing to click, nothing in the game state. `sprite` is a CL2 file without `.cl2` (the frames one after the other, `delay`
game ticks each, 2 by default; 20 ticks a second), `width` its frames' width, `offsetX`/`offsetY` from the bottom-left of the square's
pillar to the frame's bottom-left; `lit = true` draws it through the square's light, else fully lit (a flame is the light). Its HD art
is `sprite/<path>/0.<frame>.png` (e.g. `sprite/levels/risingsun/firetown/0.0.png`) with an `image ... town.pal` line, as any sprite's.
The example's fire is 12 frames of 96 x 112 anchored on square 54, 57 (`work/tavern3d/build_tavern.py --fire-frames 12` renders the
flame cards alone, the room as a holdout; `fire_sprite.py` makes `firetown.cl2`, in town.pal's colours, and the HD frames).

**Patrons**: a decoration with `patron = "warrior"` (`rogue`, `sorcerer`, `monk`, `bard`, `barbarian`) is a hero of that class sitting
in the room, drawn only while no player in the game plays that class (`TownPatronShown`: no active `Players[i]` with that `_pClass`,
anywhere in the game, the local hero included). Each client decides from its own player list as it draws, so nothing is saved, sent or
random: a patron leaves the table the moment a hero of its class joins the game and sits down again when that hero leaves. The Rising
Sun seats the three Diablo classes on the far (west) benches, each facing the room: the warrior at 52, 59, the rogue at 55, 60 and the
sorcerer at 52, 60, so a single-player game shows the two classes the hero is not, and a game with all three classes shows none. Each
is one still frame (`levels\risingsun\patrons\<class>.cl2`, 96 x 128, anchored on the table square with offset (-16, 0), lit by the
room) whose HD art (`sprite/levels/risingsun/patrons/<class>/0.0.png`, with its `hdbox` and normal map) is the light-tier hero model
seated, its weapon stowed and a pewter mug in hand, rendered with the table, benches and candles in front of it held out, so it can be
drawn after its square's pillar (`work/tavern3d` and `/games/diablo/tavern-patrons-1210/tools` in the remaster repo).

## A building inside a town (interiors)

`towns.addInterior(0, { squares, roof, fade, ambient, tint, lights, decorations, questPieces })` puts a building's inside into a town (the
example: the Rising Sun in Tristram). Its squares are part of the town's map like any other, the same for every player: their pieces
give the floor, walls, tables and bar, their solidity the paths, the NPCs and items on them are the town's.

* **The roof is render only, per viewer.** `roof = { path, x, y }` is a `.dun` of the town's megatiles giving each inside square its
  *closed* piece: the building as seen from the street (its walls and thatch over that square). While the local hero is outside, each
  inside square draws its closed piece instead of its own, fully lit, and nothing standing on it is drawn or can be picked by the cursor
  (other players, NPCs, items, missiles, corpses, decorations). When the hero stands on an inside square or walks onto one (the doorway
  counts), the roof fades out over `fade` milliseconds (250): the 8-bit frame shows it half see-through all the while (the game's 50 %
  blend: three steps, opaque, half, gone), the HD frame fades it smoothly (`hd::BlendAlphaScope`); the fading roofs are drawn over the
  whole level after it (`DrawTownRoofs`). Each client decides by its own hero; nothing about the roof is saved or sent, so two players
  inside and a third outside each see their own view of the same map. `DEVILUTIONX_ROOF_FORCE=0..1` pins every roof (stills, tests).
* **Light.** `ambient` (0..15) darkens the inside's squares alone (`dPreLight`); the town around stays fully lit. The town is then lit as
  a dungeon level is (`IsTownLit`): its `lights` (added to the town's) and the heroes' own light only ever lift light, so outside nothing
  changes. `tint = { r, g, b }` is the colour of the inside's light (firelight): the light tables take each colour to the nearest one of
  it darkened in that colour (none on a fully lit square, all of it from level 3), and the HD layer lays the same tint over its
  achromatic grades (`hd::SetLightTint`), so a dim room reads warm instead of grey. The light tables are the level's: the town's own
  `tint` (register's, for a lit town of its own), else the first interior's, is the level's.
* **Pieces of its own, added after the town's.** `towns.setAssets(0, { added = { cel, min, sol, til, firstPiece, firstMegaTile } })`
  appends a mod's pieces to the town's own at load, so the mod ships only what it adds (never the game's tiles): the `.cel` holds its
  frames, the `.min` its pieces with frame numbers 1.. into that `.cel` (the engine moves them after the town's frames; a level may now
  have up to 8191 frames, bit 15 of a `.min` word being the 13th frame bit), the `.sol` one byte a piece, the `.til` its megatiles with
  piece numbers of the combined tileset (the town's 0..firstPiece-1, the added firstPiece..). A sector's or roof's megatile numbers count
  on from the town's (1-based, `firstMegaTile + 1` the first added). Tristram has 1258 pieces and 342 megatiles; if the loaded tileset has
  others (a Hellfire Tristram), nothing is added and the interiors and overlay sectors that use them are left out. `MAXTILES` is 2048.
* **Tristram additions** (`setAssets`, `addSector`, `setAutomap`, `addInterior`, `setNpc`) are kept and applied each time Tristram is
  registered (every new and loaded game), and not in a Hellfire game.
* **Saves.** A game saved on a square that is solid now (a save from before the building) starts on the nearest free square.
* **Quest pieces** of an interior (a trophy wall) are applied again when another player's quest state arrives while this one is in town.
* **Multiplayer.** Every player must run the same mods: the building's squares (and so the paths through them) are part of the map.

The example builds the tavern in Tristram, its door facing the town square at 53, 63 (hall 51..56 x 57..63, the wing
45..50 x 61..63: the bar 48..50, the kitchen 45..47; 12-11: the foyer went, a cramped room with clutter on some squares), Ogden leaning on
his bar at 49, 61 (drawn with 49, 62), Garda at her stew pot at 45, 62 (the hearth at 46, 61: a fire light and the `kitchen` decoration,
whose HD art carries the pot's steam as an effect layer), Gillian walking her round from the kitchen past the bar round the tables (her
stand in the square at 43, 66 is empty), the fire, candles and lantern, the trophy wall (51, 57..60 and 56, 57 by the fire), the ladder
at 45, 63 (only drawn). Its tiles are made by `work/tavern3d/tristram_tileset.py` in the remaster repo (the v2 room's renders
moved by +18, +24 and quantised to town.pal, the closed building from the 3D town). Saves from earlier versions of the example that
stand in its retired towns (1, the tavern as a map of its own; 2, a loft) load in Tristram at the tavern's door: a save in a town no
mod registers any more loads at Tristram's town-switch arrival from that town (`towns.addEntry(0, { type = "townswitch", fromTown, ... })`).

## What blocks the way (walls between squares, per-square solidity)

Diablo blocks whole squares: each piece has one SOL byte (solid, blocks light, blocks missiles). A building whose walls are drawn as thin
slabs on the edges of its squares (the floor on both sides of the wall is walkable) needs walls between squares instead:
`towns.addWalls(townId, { { x0, y0, x1, y1 }, { path = { { x, y }, { x, y }, ... } }, ... })` puts walls on grid lines, given by grid
vertices (vertex x, y is the top-left corner of square x, y), each segment horizontal or vertical. Nobody steps across a wall, nor
diagonally past a corner one touches (`CanStep`, `PlrDirOK`); a door is a gap between two walls. Light and missiles are not stopped by
these walls (towns have no fighting).

`towns.setSolidity(townId, { x, y, rows = { "..#+", ... } })` sets squares' solidity over what their pieces say, one character a square
from x, y on: `#` solid and blocking light and missiles, `+` solid only (low things), `.` open, a space keeps the piece's own bits.
Both are level data built with the town (`ApplyTownCollision`, after the sectors and quest pieces), the same on every client; neither is
saved or sent. They are left out when the town's added pieces are (a Hellfire Tristram). The Rising Sun uses walls for its three buildings
and generates its solidity outside them from the drawn art (`work/rs_pathing/rs_solidity.py` in the remaster repo).

## Tileset files of a town of its own

A town with its own look ships the four tile files and a `.dun`:

* `.cel`: level CEL; frames are 32x32 blocks (type 0 raw, type 1 transparent RLE, rows bottom-up; types 2-5 as Diablo's).
* `.min`: `microTileLen` 16-bit words per piece (16 = 2 columns x 8 rows of 32 px: a 64 x 256 pillar), top row first, left block
  first; a word is the 1-based CEL frame | type << 12, 0 = empty block. A square's piece number is the 0-based `.min` entry.
* `.til`: 4 words per megatile (2x2 squares: top-left, top-right, bottom-left, bottom-right) = 0-based piece numbers.
* `.sol`: one byte per piece (1 solid, 2 blocks light, 4 blocks missiles, 8 transparent...).
* `.dun`: width, height, then width x height 1-based megatile numbers (0 = empty -> `emptyPiece`).

The palette is `assets.palette` (Tristram's `levels\towndata\town.pal` unless set). Such tiles can be made as the example's are, by
`work/tavern3d/` in the remaster repo (a Blender scene rendered with Diablo's camera, cut into pillars, quantised to a palette).

## HD art (HD layer, `Source/engine/render/hd.hpp`)

A town's pillars are `tile/<hdTileset>/<piece>.png` in the pack (scale x 64 wide, scale x 256 tall for 8-row pillars), with
`image tile/<hdTileset>/<piece>.png palettes/levels/towndata/town.pal` lines in hd.txt; props are `prop/<hdTileset>/...` and
`tileperiod`/`tilehash`/`propfloor` lines name the tileset the same way. `hdTileset` defaults to `town`/`hftown` (Tristram's art)
while the town uses Tristram's pieces, else `town<id>`. The example's pieces, added after Tristram's, are `tile/town/1258.png` on.

## Saves

* The game save keeps the hero's town (one byte of the player record that was unused, 0 = Tristram) and each portal's town (bits
  8-15 of the portal's level word, 0 in older saves).
* Single player keeps a town's state (items left on the ground) under its own name: `tempt<NN>`/`permt<NN>` for town NN; Tristram
  keeps `templ00`/`perml00`.
* Old saves load in Tristram; a save made in a town whose mod is gone loads in Tristram.

## Multiplayer

* Players can be in different towns. A town other than Tristram is its own multiplayer level (`TownMultiplayerLevelBase` 128 + id)
  for items, deltas and the turn sync, so two towns never see each other's players or floor items.
* `CMD_NEWLVL` carries `WM_DIABTOWNSWITCH` + the destination town; `CMD_PLAYER_JOINLEVEL` and `CMD_ACTIVATEPORTAL` carry the town in
  the high byte of the level word; the player info (`PlayerNetPack::townId`) and the portal deltas (`DPortal::townId`) carry it for a
  joiner. A joiner arrives in Tristram.
* These change the wire format: `RemasterProtocol` is 3 (remaster builds of protocol 2 are refused at the join; stock DevilutionX
  never played with the remaster).
* Every player must run the same mods (a town id the receiver does not know is ignored).
* Multiplayer needs a mod **packed**: loose `*.lua`, `*.tsv` or `*.sol` files under a mods folder turn multiplayer off ("Cannot
  play Multiplayer with overridden ... assets"); a packed mod (`mods/<name>.mpq`) is identified by its hash. The Rising Sun is part of the
  game's own assets (`assets/levels/risingsun/`, `assets/lua/devilutionx/risingsun.lua`, `assets/towners/twnf/twnflean.cel`, in
  `devilutionx.mpq`), so every player of a build has it.
