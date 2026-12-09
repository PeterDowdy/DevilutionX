-- The Rising Sun: Ogden's tavern built into Tristram (docs/custom-towns.md, "Interiors"). Its door faces the town square; inside is
-- a long candle-lit hall running from the street door to a large sooty fireplace, two long low tables down it with a 2-square aisle
-- between them, the trophy wall, and a small wing off the west side with Ogden's short bar and the ladder up to the loft.
-- The building is part of Tristram's map, the same for every player; each player's own view takes its roof away (a quarter second)
-- while that player's hero is inside, and from the street nobody inside can be seen. Light: the inside is dim (ambient) and lit by the
-- engine as a dungeon is (the fire, the candles, the bar lantern, the sconce, the heroes' own), in the warm colour of firelight (tint);
-- the street stays in daylight. The tiles are rendered under an even, neutral light; the fire's flames are an animated decoration.
-- The ladder leads to the loft, a town of its own (townId 2). The older separate room (townId 1) stays registered below, but nothing
-- leads there any more (kept until it is decided what becomes of it).
local towns = require("devilutionx.towns")

local TAVERN = 1
local LOFT = 2

-- Tristram's tiles with the tavern's after them (built by work/tavern3d/tristram_tileset.py in the remaster repo): its inside (the v2
-- room moved by +18, +24 and quantised to town.pal), the closed building seen from the street, and the ground freed around it. Only the
-- added pieces are here; the engine puts them after Tristram's own 1258 pieces and 342 megatiles (not in a Hellfire game).
towns.setAssets(0, {
  added = {
    cel = "levels\\risingsun\\tavern_add.cel",
    min = "levels\\risingsun\\tavern_add.min",
    sol = "levels\\risingsun\\tavern_add.sol",
    til = "levels\\risingsun\\tavern_add.til",
    firstPiece = 1258,
    firstMegaTile = 342,
  },
})
-- the old two-storey inn goes (its squares become yard), the new building stands from 48, 50 to 56, 65
towns.addSector(0, { path = "levels\\risingsun\\tavern_town.dun", x = 44, y = 46 })
-- the automap: the new building's outline in place of the old inn's (DevilutionX's own Tristram automap, redrawn there)
towns.setAutomap(0, { path = "levels\\risingsun\\automap.dun", x = 0, y = 0 })

towns.addInterior(0, {
  name = "The Rising Sun",
  -- the hall (6 x 16, the street door at 53, 65) and the bar wing (3 x 4)
  squares = { { x0 = 51, y0 = 50, x1 = 56, y1 = 65 }, { x0 = 48, y0 = 58, x1 = 50, y1 = 61 } },
  -- the closed building's pieces, square by square
  roof = { path = "levels\\risingsun\\tavern_roof.dun", x = 44, y = 46 },
  fade = 250,
  -- 0 = fully lit .. 15 = dark: where no light reaches, the hall is dim but readable
  ambient = 12,
  -- firelight: the dark takes this colour (none on a fully lit square)
  tint = { 255, 196, 140 },
  -- radius in squares (the hero's light is 10), intensity 1..15 (15 = full light on its own square)
  lights = {
    { x = 54, y = 50, radius = 7, intensity = 15, flicker = "fire" },   -- the fireplace (its flames straddle squares 53 and 54)
    -- the candles on the tables: a pair of melted candles every other square
    { x = 52, y = 52, radius = 3, intensity = 11, flicker = "candle" },
    { x = 52, y = 54, radius = 3, intensity = 11, flicker = "candle" },
    { x = 52, y = 56, radius = 3, intensity = 11, flicker = "candle" },
    { x = 52, y = 58, radius = 3, intensity = 11, flicker = "candle" },
    { x = 52, y = 60, radius = 3, intensity = 11, flicker = "candle" },
    { x = 55, y = 53, radius = 3, intensity = 11, flicker = "candle" },
    { x = 55, y = 55, radius = 3, intensity = 11, flicker = "candle" },
    { x = 55, y = 57, radius = 3, intensity = 11, flicker = "candle" },
    { x = 55, y = 59, radius = 3, intensity = 11, flicker = "candle" },
    { x = 55, y = 61, radius = 3, intensity = 11, flicker = "candle" },
    { x = 49, y = 59, radius = 4, intensity = 13, flicker = "candle" },  -- the lantern on the bar
    { x = 48, y = 61, radius = 3, intensity = 10, flicker = "candle" },  -- the sconce by the ladder
    { x = 53, y = 64, radius = 3, intensity = 8 },                       -- daylight through the street door
  },
  -- the fire's flames: 12 frames (96 x 112) over the firebox, anchored on square 54, 50 (drawn after its pillar), 32 px left of it
  decorations = {
    { x = 54, y = 50, sprite = "levels\\risingsun\\firetown", width = 96, delay = 2, offsetX = -32, offsetY = 0 },
  },
  -- The trophy wall: five plaques on the hall's west wall (squares 51, 53..57). Once a quest is done, its slot's square takes the piece
  -- that shows the trophy (quest state is saved and synced, so the wall is the same for every player in a game).
  questPieces = {
    { x = 51, y = 53, piece = 1366, quest = "butcher" },      -- the Butcher's Cleaver
    { x = 51, y = 54, piece = 1367, quest = "skeletonking" }, -- King Leoric's sword and crown
    { x = 51, y = 55, piece = 1368, quest = "warlord" },      -- the Warlord of Blood's Executioner's Blade
    { x = 51, y = 56, piece = 1369, quest = "lazarus" },      -- Arch-Bishop Lazarus' staff
    { x = 51, y = 57, piece = 1370, quest = "diablo" },       -- Diablo's horn
  },
})

-- Ogden leans on the end of his bar (towners\twnf\twnflean.cel, in this mod: 16 frames, 96 wide like his stock twnfn), wiping it with
-- a rag (frames 0-7, one wipe) and now and then glancing up at whoever is at the bar (frames 8-15). He is drawn with the bar's end square
-- (49, 59), so his forearms lie over its counter; his sprite leaves out what the counter's front hides.
towns.setNpc(0, { role = "tavern", x = 49, y = 58, anim = "towners\\twnf\\twnflean", frames = 16, delay = 3,
  order = { 0, 1, 2, 3, 4, 5, 6, 7, 0, 1, 2, 3, 4, 5, 6, 7, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },
  drawAfter = { x = 49, y = 59 } })

-- The Rising Sun's loft: the attic under the hall's thatch, reached by the ladder in the bar wing (Tristram 48, 60).
-- A town map of its own (docs/custom-towns.md), townId 2: climbing the ladder is a town switch, standing on the hatch takes the hero
-- back down. The room (work/tavern3d/loft_layout.py in the remaster repo): 5 squares across (33..37) and 13 long (27..39); the west
-- slope of the roof seen from inside with the eaves storage under it (column 33, solid), the back gable with the chimney stack and a
-- shuttered window, a rough bed, two straw pallets, a lodger's chest, crates and sacks; the east slope and the front gable cut away low.
-- Light: dim (ambient), lit by the engine: the lantern on the crate by the hatch, a candle stub by the bed, daylight from the window.
-- The tileset is rendered under an even, neutral light (no lantern glow baked in); 1x pillars use the room's own palette loft.pal
-- (8 ramps of 16 in 0..127, town.pal's shared colours in 128..255).

towns.register({
  townId = LOFT,
  name = "The Loft",
  assets = {
    dungeonCel = "levels\\risingsun\\loft.cel",
    megaTile = "levels\\risingsun\\loft.til",
    min = "levels\\risingsun\\loft.min",
    sol = "levels\\risingsun\\loft.sol",
    microTileLen = 16,
    hdTileset = "loft",
    palette = "levels\\risingsun\\loft.pal",
  },
  -- Piece 0 of the tileset is blank and solid: everything outside the room
  fillPiece = 0,
  emptyPiece = 0,
  bounds = { min = { x = 30, y = 24 }, max = { x = 40, y = 42 } },
  -- the room is squares 33..37 x 27..39; the .dun covers 32..37 x 26..39 (megatiles of 2 x 2)
  sectors = { { path = "levels\\risingsun\\loft.dun", x = 32, y = 26 } },
  entries = {
    { type = "main", x = 35, y = 37 },
    { type = "townswitch", fromTown = 0, x = 35, y = 37 },
  },
  triggers = {
    -- the hatch, the ladder's top: standing on it takes the hero down into the bar wing
    { kind = "town", town = 0, x = 34, y = 37, label = "Down the ladder" },
  },
  portals = { { x = 35, y = 30 }, { x = 36, y = 30 }, { x = 35, y = 35 }, { x = 36, y = 35 } },
  -- 0 = fully lit .. 15 = dark
  ambient = 10,
  -- lantern and candle light: the dark takes this colour
  tint = { 255, 196, 140 },
  lights = {
    { x = 33, y = 36, radius = 5, intensity = 12, flicker = "candle" },  -- the lantern on the crate by the hatch
    { x = 33, y = 30, radius = 3, intensity = 9, flicker = "candle" },   -- the candle stub by the bed
    { x = 34, y = 28, radius = 3, intensity = 7 },                       -- daylight through the shutters' gap
  },
  -- nobody lives up here (an empty list: no NPCs, not Tristram's)
  npcs = {},
})

-- Tristram: the ladder's foot in the bar wing takes the hero up; coming down he stands beside it
towns.addTrigger(0, { kind = "town", town = LOFT, x = 48, y = 60, label = "Up the ladder" })
towns.addEntry(0, { type = "townswitch", fromTown = LOFT, x = 49, y = 60 })

-- The separate room (12-06..12-08: the tavern as a town map of its own). Nothing leads here any more since the tavern stands in
-- Tristram (12-09); it stays registered, with its tiles, until it is decided what becomes of it.
towns.register({
  townId = TAVERN,
  name = "The Rising Sun",
  -- The interior's own tileset (built by work/tavern3d in the remaster repo: a 3D room rendered with Diablo's camera under an even
  -- light, 1x pillars quantised to the room's own palette tavern.pal).
  assets = {
    dungeonCel = "levels\\risingsun\\tavern.cel",
    megaTile = "levels\\risingsun\\tavern.til",
    min = "levels\\risingsun\\tavern.min",
    sol = "levels\\risingsun\\tavern.sol",
    microTileLen = 16,
    hdTileset = "tavern",
    -- the room's own palette: 8 ramps of 16 shades of its colours (0..127) and the colours every level shares (128..255), so the
    -- engine's light tables darken each colour along its own hue (town.pal has no such ramps)
    palette = "levels\\risingsun\\tavern.pal",
  },
  -- Piece 0 of the tileset is blank and solid: everything outside the room
  fillPiece = 0,
  emptyPiece = 0,
  bounds = { min = { x = 28, y = 24 }, max = { x = 41, y = 44 } },
  -- the hall is squares 33..38 x 26..41, the wing 30..32 x 34..37; the .dun covers 30..39 x 26..41
  sectors = { { path = "levels\\risingsun\\tavern.dun", x = 30, y = 26 } },
  entries = {
    { type = "main", x = 35, y = 40 },
    { type = "townswitch", x = 35, y = 40 },
  },
  triggers = {
    { kind = "town", town = 0, x = 35, y = 41, label = "Out to Tristram" },
    -- The ladder in the wing (its foot at 30, 36) leads up to a hatch. There is no upper floor yet; when there is one, register it
    -- (e.g. townId 2) and switch this on, with a townswitch entry fromTown = 2 next to the ladder (e.g. 31, 36):
    -- { kind = "town", town = 2, x = 30, y = 36, label = "Up the ladder" },
  },
  -- Town portals never end here (a portal returns to the town it was opened from, and the dungeon is entered from Tristram),
  -- but every town names its spots.
  -- The trophy wall: five plaques on the hall's west wall (squares 33, 29..33). Once a quest is done, its slot's square is built
  -- with the piece that shows the trophy (pieces 109..113 of the tileset; the empty plaques are the room's own pieces).
  -- Quest state is saved and synced, so the wall is the same for every player in a game; it is built when the room is entered.
  questPieces = {
    { x = 33, y = 29, piece = 109, quest = "butcher" },      -- the Butcher's Cleaver
    { x = 33, y = 30, piece = 110, quest = "skeletonking" }, -- King Leoric's sword and crown
    { x = 33, y = 31, piece = 111, quest = "warlord" },      -- the Warlord of Blood's Executioner's Blade
    { x = 33, y = 32, piece = 112, quest = "lazarus" },      -- Arch-Bishop Lazarus' staff
    { x = 33, y = 33, piece = 113, quest = "diablo" },       -- Diablo's horn
  },
  portals = { { x = 33, y = 39 }, { x = 34, y = 39 }, { x = 37, y = 39 }, { x = 38, y = 39 } },
  -- 0 = fully lit .. 15 = dark: where no light reaches, the hall is dim but readable
  ambient = 10,
  -- radius in squares (the hero's light is 10), intensity 1..15 (15 = full light on its own square)
  lights = {
    { x = 36, y = 26, radius = 9, intensity = 15, flicker = "fire" },   -- the fireplace (its flames straddle squares 35 and 36)
    -- the candles on the tables: a pair of melted candles every other square
    { x = 34, y = 28, radius = 3, intensity = 9, flicker = "candle" },
    { x = 34, y = 30, radius = 3, intensity = 9, flicker = "candle" },
    { x = 34, y = 32, radius = 3, intensity = 9, flicker = "candle" },
    { x = 34, y = 34, radius = 3, intensity = 9, flicker = "candle" },
    { x = 34, y = 36, radius = 3, intensity = 9, flicker = "candle" },
    { x = 37, y = 29, radius = 3, intensity = 9, flicker = "candle" },
    { x = 37, y = 31, radius = 3, intensity = 9, flicker = "candle" },
    { x = 37, y = 33, radius = 3, intensity = 9, flicker = "candle" },
    { x = 37, y = 35, radius = 3, intensity = 9, flicker = "candle" },
    { x = 37, y = 37, radius = 3, intensity = 9, flicker = "candle" },
    { x = 31, y = 35, radius = 4, intensity = 12, flicker = "candle" },  -- the lantern on the bar
    { x = 30, y = 37, radius = 3, intensity = 10, flicker = "candle" },  -- the sconce by the ladder
  },
  -- the fire's flames: 12 frames (96 x 112) over the firebox, anchored on square 36, 26 (drawn after its pillar), 32 px left of it
  decorations = {
    { x = 36, y = 26, sprite = "levels\\risingsun\\fire", width = 96, delay = 2, offsetX = -32, offsetY = 0 },
  },
  npcs = {
    -- Ogden leans on the end of his bar (towners\twnf\twnflean.cel, in this mod: 16 frames, 96 wide like his stock twnfn), wiping
    -- it with a rag (frames 0-7, one wipe) and now and then glancing up at whoever is at the bar (frames 8-15). He is drawn with
    -- the bar's end square (31, 35), so his forearms lie over its counter; his sprite leaves out what the counter's front hides.
    -- Tristram keeps his stock animation.
    { role = "tavern", x = 31, y = 34, anim = "towners\\twnf\\twnflean", frames = 16, delay = 3,
      order = { 0, 1, 2, 3, 4, 5, 6, 7, 0, 1, 2, 3, 4, 5, 6, 7, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },
      drawAfter = { x = 31, y = 35 } },
  },
})
