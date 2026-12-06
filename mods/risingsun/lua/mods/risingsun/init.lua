-- The Rising Sun: Ogden's tavern as a town map of its own (docs/custom-towns.md).
-- Tristram's tavern door takes the hero inside; the street door inside takes them back to the same spot.
-- Ogden stands inside, at the open end of his bar (his square in Tristram was the doorway).
local towns = require("devilutionx.towns")

local TAVERN = 1

towns.register({
  townId = TAVERN,
  name = "The Rising Sun",
  -- The interior's own tileset (built by work/tavern3d in the remaster repo: a 3D room rendered with Diablo's camera,
  -- 1x pillars quantised to town.pal); Tristram's palette.
  assets = {
    dungeonCel = "levels\\risingsun\\tavern.cel",
    megaTile = "levels\\risingsun\\tavern.til",
    min = "levels\\risingsun\\tavern.min",
    sol = "levels\\risingsun\\tavern.sol",
    microTileLen = 16,
    hdTileset = "tavern",
  },
  -- Piece 0 of the tileset is blank and solid: everything outside the room
  fillPiece = 0,
  emptyPiece = 0,
  bounds = { min = { x = 28, y = 28 }, max = { x = 44, y = 42 } },
  sectors = { { path = "levels\\risingsun\\tavern.dun", x = 30, y = 30 } },
  entries = {
    { type = "main", x = 35, y = 38 },
    { type = "townswitch", x = 35, y = 38 },
  },
  triggers = {
    { kind = "town", town = 0, x = 35, y = 39, label = "Out to Tristram" },
  },
  -- Town portals never end here (a portal returns to the town it was opened from, and the dungeon is entered from Tristram),
  -- but every town names its spots.
  portals = { { x = 34, y = 35 }, { x = 36, y = 35 }, { x = 38, y = 35 }, { x = 40, y = 35 } },
  npcs = {
    { role = "tavern", x = 36, y = 33 },
  },
})

-- Tristram: Ogden moves inside, and his doorway becomes the way in
towns.removeNpc(0, "tavern")
towns.addTrigger(0, { kind = "town", town = TAVERN, x = 55, y = 62, label = "Enter the Rising Sun" })
towns.addEntry(0, { type = "townswitch", fromTown = TAVERN, x = 55, y = 63 })
