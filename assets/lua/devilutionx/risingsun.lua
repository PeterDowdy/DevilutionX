-- The Rising Sun: Ogden's tavern built into Tristram, part of the game (run on every (re)load of the mods, before them: Source/lua/
-- lua_global.cpp LuaReloadActiveMods; docs/custom-towns.md, "A building inside a town"). Its door faces the town square; inside is
-- a long candle-lit hall running from the street door to a large sooty fireplace, two long low tables down it with a 2-square aisle
-- between them, the trophy wall, and a small wing off the west side with Ogden's short bar and the ladder up to the loft.
-- The building is part of Tristram's map, the same for every player; each player's own view takes its roof away (a quarter second)
-- while that player's hero is inside, and from the street nobody inside can be seen. Light: the inside is dim (ambient) and lit by the
-- engine as a dungeon is (the fire, the candles, the bar lantern, the sconce, the heroes' own), in the warm colour of firelight (tint);
-- the street stays in daylight. The tiles are rendered under an even, neutral light; the fire's flames are an animated decoration.
-- The ladder beside the bar leads up to the loft, which is not built yet: for now the ladder is only drawn.
local towns = require("devilutionx.towns")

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

-- Saves from 12-06..12-09 remaster builds, when the Rising Sun was a mod, may stand in its retired towns (1: the tavern as a map of
-- its own, 2: the loft): such a game loads in Tristram, at the tavern's door.
towns.addEntry(0, { type = "townswitch", fromTown = 1, x = 53, y = 66 })
towns.addEntry(0, { type = "townswitch", fromTown = 2, x = 53, y = 66 })
