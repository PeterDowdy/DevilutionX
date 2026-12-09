-- The Rising Sun: Ogden's tavern as a town map of its own (docs/custom-towns.md).
-- Tristram's tavern door takes the hero inside; the street door inside (the room's only door) takes them back to the same spot.
-- The room: a long candle-lit hall running from the street door to a large fireplace, two long low tables down it with a
-- 2-square aisle between them, and a small wing off the west side with Ogden's bar and a ladder up to a hatch.
-- Ogden stands in the wing behind the end of his bar (his square in Tristram was the doorway).
-- Light: the room is dark (ambient) and lit by the engine, as a dungeon level is: the fire, the candles on the tables, the bar lantern and
-- the sconce are lights placed here (the fire and candles flicker), the heroes carry their own. The tileset's art is rendered under an even,
-- neutral light (no fire or candle glow baked in), and the fire's flames are an animated decoration (levels\risingsun\fire.cl2).
local towns = require("devilutionx.towns")

local TAVERN = 1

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

-- Tristram: Ogden moves inside, and his doorway becomes the way in
towns.removeNpc(0, "tavern")
towns.addTrigger(0, { kind = "town", town = TAVERN, x = 55, y = 62, label = "Enter the Rising Sun" })
towns.addEntry(0, { type = "townswitch", fromTown = TAVERN, x = 55, y = 63 })
