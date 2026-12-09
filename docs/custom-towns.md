# Custom towns and connected town maps

A mod can add town maps of its own (a second village, a building's interior) and link them to Tristram and to each other with
walk-over transitions. Tristram stays the default: with no mod that registers a town, the game is the 1997 game (same map, same
triggers, same saves).

The example is `mods/risingsun`: Ogden's tavern, the Rising Sun, as an interior. Standing in its doorway in Tristram takes the
hero inside; the street door inside (the room's only door) takes them back out to the same spot. The room is a long, candle-lit
hall from the street door to a large fireplace, with two long low tables down it and a 2-square aisle between them, and a small
wing with Ogden's bar (Ogden stands behind its end) and a ladder up to a hatch (no upper floor yet: its link is in `init.lua`,
commented out). A trophy wall on the hall's west wall shows a boss's trophy once its quest is done (`questPieces`: the Butcher's
Cleaver, King Leoric's sword and crown, the Warlord of Blood's blade, Lazarus' staff, Diablo's horn).

A town can be dark and lit by the engine, as a dungeon level is (see "Light" below): the example's hall has an ambient light of 10,
a flickering fire, ten pairs of candles on the tables, a lantern on the bar and a sconce, an animated fire in the hearth, and the
heroes carry their own light in. Tristram (and any town without `ambient`) is drawn fully lit, exactly as before.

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
| `npcs` | `{ role, x, y, name?, anim?, frames?, delay?, gossip? }`; role = smith, healer, deadguy, tavern, storyteller, drunk, witch, barmaid, boy, cow, farmer, girl, cowfarmer (Tristram's NPCs when empty) |
| `ambient` | 0 (fully lit) .. 15 (dark): the town is lit as a dungeon level, this is its light where no light reaches (none: fully lit, the lights unused) |
| `lights` | `{ x, y, radius, intensity?, flicker?, quest? }`: radius 1..15 (the hero's is 10), intensity 1..15 (15), flicker `none`/`candle`/`fire`, quest: lit once that quest is done (none) |
| `decorations` | `{ x, y, sprite, width, delay?, offsetX?, offsetY?, lit? }`: an animated CL2 drawn on a square (none) |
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
* **HD**: the pack's pillars are graded by their light level as a dungeon's are (`hd.hpp`, "Shading"); a dark town's art is best
  rendered under an even, neutral light (no light baked in), so the engine's lights do the lighting. The example's art is
  (`work/tavern3d/build_tavern.py --light neutral`).

**Decorations** are animated sprites on squares, drawn after the square's pillar and before what stands on it (as a level's object is),
not objects: nothing to click, nothing in the game state. `sprite` is a CL2 file without `.cl2` (the frames one after the other, `delay`
game ticks each, 2 by default; 20 ticks a second), `width` its frames' width, `offsetX`/`offsetY` from the bottom-left of the square's
pillar to the frame's bottom-left; `lit = true` draws it through the square's light, else fully lit (a flame is the light). Its HD art
is `sprite/<path>/0.<frame>.png` (e.g. `sprite/levels/risingsun/fire/0.0.png`) with an `image ... town.pal` line, as any sprite's.
The example's fire is 12 frames of 96 x 112 anchored on square 36, 26 (`work/tavern3d/build_tavern.py --fire-frames 12` renders the
flame cards alone, the room as a holdout; `fire_sprite.py` makes `fire.cl2` and the HD frames).

## Tileset files of a town of its own

A town with its own look ships the four tile files and a `.dun` (the example's are in `mods/risingsun/levels/risingsun/`):

* `.cel`: level CEL; frames are 32x32 blocks (type 0 raw, type 1 transparent RLE, rows bottom-up; types 2-5 as Diablo's).
* `.min`: `microTileLen` 16-bit words per piece (16 = 2 columns x 8 rows of 32 px: a 64 x 256 pillar), top row first, left block
  first; a word is the 1-based CEL frame | type << 12, 0 = empty block. A square's piece number is the 0-based `.min` entry.
* `.til`: 4 words per megatile (2x2 squares: top-left, top-right, bottom-left, bottom-right) = 0-based piece numbers.
* `.sol`: one byte per piece (1 solid, 2 blocks light, 4 blocks missiles, 8 transparent...).
* `.dun`: width, height, then width x height 1-based megatile numbers (0 = empty -> `emptyPiece`).

The palette is `assets.palette` (Tristram's `levels\towndata\town.pal` unless set). The example's tiles are made by
`work/tavern3d/` in the remaster repo (a Blender scene rendered with Diablo's camera, cut into pillars, quantised to town.pal).

## HD art (HD layer, `Source/engine/render/hd.hpp`)

A town's pillars are `tile/<hdTileset>/<piece>.png` in the pack (scale x 64 wide, scale x 256 tall for 8-row pillars), with
`image tile/<hdTileset>/<piece>.png palettes/levels/towndata/town.pal` lines in hd.txt; props are `prop/<hdTileset>/...` and
`tileperiod`/`tilehash`/`propfloor` lines name the tileset the same way. `hdTileset` defaults to `town`/`hftown` (Tristram's art)
while the town uses Tristram's pieces, else `town<id>`. The example's key is `tavern`: `tile/tavern/1.png` .. `tile/tavern/108.png`.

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
* Multiplayer needs the mod **packed**: loose `*.lua`, `*.tsv` or `*.sol` files under a mods folder turn multiplayer off ("Cannot
  play Multiplayer with overridden ... assets"). Put `risingsun.mpq` in the `mods` folder of the save/settings folder (where loose
  mods go) and switch it on in the Mods settings (`[Mods] risingsun=1` in diablo.ini). With `BUILD_ASSETS_MPQ` (smpq installed)
  the build makes it, as it makes `mods/hf.mpq`: `<build>/mods/risingsun.mpq` (`CMake/Mods.cmake`; the example is not built in: the game
  lists it only once it is in that mods folder). Without smpq:
  `cd mods/risingsun && smpq -A -M 1 -C BZIP2 -c ../../risingsun.mpq manifest.ini lua/mods/risingsun/init.lua levels/risingsun/*`
  (`tavern.*` and the fire's `fire.cl2`).
