-- The Rising Sun: Ogden's tavern built into Tristram, part of the game (run on every (re)load of the mods, before them: Source/lua/
-- lua_global.cpp LuaReloadActiveMods; docs/custom-towns.md, "A building inside a town"). Its door faces the town square; inside is
-- a small candle-lit hall running from the street door to a large sooty fireplace, two tables of four by the fire (eight seats) with a
-- 2-square aisle between them, the trophy wall, and a wing off the west side with Ogden's short bar and, past a half-wall, Garda's
-- kitchen (her stew pot on the hearth, a dresser, a work table) and the ladder up to the loft. Gillian walks a round of the room.
-- The building is part of Tristram's map, the same for every player; each player's own view takes its roof away (a quarter second)
-- while that player's hero is inside, and from the street nobody inside can be seen. Light: the inside is dim (ambient) and lit by the
-- engine as a dungeon is (the fire, the candles, the bar lantern, the sconce, the heroes' own), in the warm colour of firelight (tint);
-- the street stays in daylight. The tiles are rendered under an even, neutral light; the fire's flames are an animated decoration.
-- In HD the same lights are dynamic lights that light the room and everyone in it through their normal maps while the hero is inside
-- (docs/custom-towns.md, "Light": firelight, candlelight, or a light's own color).
-- The ladder in the kitchen leads up to the loft, which is not built yet: for now the ladder is only drawn.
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
-- the old two-storey inn goes (its squares become yard), the new building stands from 45, 57 to 56, 63
towns.addSector(0, { path = "levels\\risingsun\\tavern_town.dun", x = 44, y = 46 })
-- the automap: the new building's outline in place of the old inn's (DevilutionX's own Tristram automap, redrawn there)
towns.setAutomap(0, { path = "levels\\risingsun\\automap.dun", x = 0, y = 0 })

towns.addInterior(0, {
  name = "The Rising Sun",
  -- the hall (6 x 7, the street door at 53, 63) and the wing (6 x 3): the bar (48..50) and the kitchen (45..47) (12-11: the foyer went)
  squares = { { x0 = 51, y0 = 57, x1 = 56, y1 = 63 }, { x0 = 45, y0 = 61, x1 = 50, y1 = 63 } },
  -- the closed building's pieces, square by square
  roof = { path = "levels\\risingsun\\tavern_roof.dun", x = 44, y = 46 },
  fade = 250,
  -- 0 = fully lit .. 15 = dark: where no light reaches, the hall is dim but readable
  ambient = 12,
  -- firelight: the dark takes this colour (none on a fully lit square)
  tint = { 255, 196, 140 },
  -- radius in squares (the hero's light is 10), intensity 1..15 (15 = full light on its own square)
  lights = {
    { x = 54, y = 57, radius = 7, intensity = 15, flicker = "fire" },   -- the fireplace (its flames straddle squares 53 and 54)
    -- the candles on the tables: a pair of melted candles on each
    { x = 52, y = 59, radius = 3, intensity = 11, flicker = "candle" },
    { x = 55, y = 60, radius = 3, intensity = 11, flicker = "candle" },
    { x = 49, y = 62, radius = 4, intensity = 13, flicker = "candle" },  -- the lantern on the bar
    { x = 46, y = 61, radius = 5, intensity = 14, flicker = "fire" },    -- the kitchen hearth's fire under the stew pot
    { x = 53, y = 62, radius = 3, intensity = 8, color = { 200, 214, 235 } }, -- daylight through the street door
  },
  -- the fire's flames: 12 frames (96 x 112) over the firebox, anchored on square 54, 57 (drawn after its pillar), 32 px left of it
  decorations = {
    { x = 54, y = 57, sprite = "levels\\risingsun\\firetown", width = 96, delay = 2, offsetX = -32, offsetY = 0 },
    -- the kitchen hearth: its small fire licking round the stew pot and the pot's steam (the HD art's steam is an effect layer, fx/...),
    -- 16 frames (64 x 160) over the hearth's square, 46, 61
    { x = 46, y = 61, sprite = "levels\\risingsun\\kitchen", width = 64, delay = 3, offsetX = 0, offsetY = 0 },
    -- Patrons: a hero of each class nobody in the game plays, seated on a table's far (west) bench facing the room, a mug at hand
    -- (docs/custom-towns.md, "Patrons"). One still frame (96 x 128) drawn with the table square, 16 px left of its pillar, lit by the
    -- room; its art leaves out what the table, the benches and the candles in front of the hero hide.
    { x = 52, y = 59, sprite = "levels\\risingsun\\patrons\\warrior", width = 96, offsetX = -16, offsetY = 0, lit = true, patron = "warrior" },
    { x = 55, y = 60, sprite = "levels\\risingsun\\patrons\\rogue", width = 96, offsetX = -16, offsetY = 0, lit = true, patron = "rogue" },
    { x = 52, y = 60, sprite = "levels\\risingsun\\patrons\\sorcerer", width = 96, offsetX = -16, offsetY = 0, lit = true, patron = "sorcerer" },
    -- Ogden's 3-state weathered & battle-scarred tavern sign: frame 0 = missing (Q_LTBANNER active),
    -- frame 1 = weathered intact (not avail / init), frame 2 = returned battle-scarred (done); hides when tavern roof opens.
    { x = 54, y = 64, sprite = "levels\\risingsun\\ogden_tavern_sign", width = 96, offsetX = 0, offsetY = 0, lit = true,
      quest = "ltbanner", hideWhenRoofOpen = { 54, 63 } },
  },
  -- The trophy wall: five plaques, four on the hall's west wall (squares 51, 57..60) and one on its north wall by the fire (56, 57)
  -- (12-11: the wall is shorter since the foyer went). Once a quest is done, its slot's square takes the piece
  -- that shows the trophy (quest state is saved and synced, so the wall is the same for every player in a game).
  questPieces = {
    { x = 51, y = 57, piece = 1318, quest = "butcher" },          -- the Butcher's Cleaver
    { x = 51, y = 58, piece = 1319, quest = "skeletonking" },     -- King Leoric's sword and crown
    { x = 51, y = 59, piece = 1320, quest = "warlord" },          -- the Warlord of Blood's Executioner's Blade
    { x = 51, y = 60, piece = 1321, quest = "lazarus" },          -- Arch-Bishop Lazarus' staff
    { x = 56, y = 57, piece = 1322, quest = "diablo" },           -- Diablo's horn (on the north wall, by the fire)
  },
})

-- Ogden leans on the end of his bar (towners\twnf\twnflean.cel, in this mod: 16 frames, 96 wide like his stock twnfn), wiping it with
-- a rag (frames 0-7, one wipe) and now and then glancing up at whoever is at the bar (frames 8-15). He is drawn with the bar's end square
-- (49, 62), so his forearms lie over its counter; his sprite leaves out what the counter's front hides.
towns.setNpc(0, { role = "tavern", x = 49, y = 61, anim = "towners\\twnf\\twnflean", frames = 16, delay = 3,
  order = { 0, 1, 2, 3, 4, 5, 6, 7, 0, 1, 2, 3, 4, 5, 6, 7, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },
  drawAfter = { x = 49, y = 62 } })

-- Garda, Ogden's wife, at her stew pot in the kitchen (towners\garda\garda.cel: 20 frames, 96 wide; she faces the hearth, East):
-- she stirs (frames 0-11, one stir) and now and then straightens up to rest (frames 12-19). Talk: one line, text only (no voice yet).
towns.setNpc(0, { role = "cook", x = 45, y = 62 })

-- Gillian works the room: a round from the kitchen (beside Garda) past the bar's open end, round both tables and back, stopping at the
-- kitchen, at the bar and by the tables. Her stand in the town square is empty. The walk (towners\townwmn1\wmnw.cl2, 8 directions of
-- 8 frames, one square a loop) is cosmetic and each player's own (TownNpcWalk): she is on no square for anyone's path, nothing about her
-- is sent or saved; she stands still while the player points at her or comes to talk.
towns.setNpc(0, { role = "barmaid", x = 46, y = 62,
  walk = { anim = "towners\\townwmn1\\wmnw", frames = 8, delay = 3,
    path = {
      { 46, 62 }, { 47, 63 }, { 48, 63 }, { 49, 63 }, { 50, 63 }, { 50, 62 }, { 51, 61 }, { 52, 61 }, { 53, 61 }, { 53, 60 },
      { 53, 59 }, { 53, 58 }, { 52, 58 }, { 53, 58 }, { 54, 58 }, { 55, 58 }, { 54, 58 }, { 54, 59 }, { 54, 60 }, { 54, 61 },
      { 55, 61 }, { 56, 61 }, { 55, 61 }, { 54, 61 }, { 53, 61 }, { 52, 61 }, { 51, 61 }, { 51, 62 }, { 50, 63 }, { 49, 63 },
      { 48, 63 }, { 47, 63 } },
    pauses = { { 46, 62, 70 }, { 50, 62, 90 }, { 52, 58, 40 }, { 56, 61, 50 } } } })

-- Saves from 12-06..12-09 remaster builds, when the Rising Sun was a mod, may stand in its retired towns (1: the tavern as a map of
-- its own, 2: the loft): such a game loads in Tristram, at the tavern's door.
towns.addEntry(0, { type = "townswitch", fromTown = 1, x = 53, y = 64 })
towns.addEntry(0, { type = "townswitch", fromTown = 2, x = 53, y = 64 })

-- Griswold's Smithy: open-air Forge Yard on the southwest, Personal Quarters behind the stone chimney, and the Armory Showroom
-- displaying live SmithItems on armour stands and weapon racks, and PremiumItems on the velvet counter.
towns.addSector(0, { path = "levels\\risingsun\\smithy_town.dun", x = 56, y = 56 })

towns.addInterior(0, {
  name = "Griswold's Smithy",
  squares = { { x0 = 60, y0 = 56, x1 = 71, y1 = 59 }, { x0 = 65, y0 = 60, x1 = 71, y1 = 62 } },
  exteriorLightSquares = { { x0 = 60, y0 = 59, x1 = 65, y1 = 64 } },
  roof = { path = "levels\\risingsun\\smithy_roof.dun", x = 60, y = 56 },
  fade = 250,
  ambient = 12,
  tint = { 255, 174, 108 },
  lights = {
    { x = 62, y = 60, radius = 7, intensity = 15, flicker = "fire",   color = { 255, 118, 36 } }, -- deep forge-orange exterior hearth
    { x = 62, y = 59, radius = 4, intensity = 11, flicker = "fire",   color = { 255, 130, 48 } }, -- quarters chimney hearth
    { x = 62, y = 56, radius = 4, intensity = 9,  flicker = "candle", color = { 255, 168, 86 } }, -- quarters lantern/candle
    { x = 67, y = 56, radius = 4, intensity = 10, flicker = "candle", color = { 255, 168, 86 } }, -- armory north wall lantern
    { x = 64, y = 58, radius = 4, intensity = 9,  flicker = "candle", color = { 255, 168, 86 } }, -- armory west wall lantern
    { x = 71, y = 58, radius = 4, intensity = 10, flicker = "candle", color = { 255, 168, 86 } }, -- armory east velvet counter lantern
    { x = 67, y = 62, radius = 3, intensity = 7,  color = { 200, 214, 235 } },                    -- door D2 (subtle daylight)
    { x = 65, y = 61, radius = 3, intensity = 8,  color = { 255, 132, 52 } },                     -- door D1 (warm forge spill)
  },
  decorations = {
    { x = 62, y = 60, sprite = "levels\\risingsun\\smithy_fire", width = 96, delay = 2, offsetX = -32, offsetY = 0 },
  },
  -- The showroom's furniture (12-18): armour stands and racks the items hang on (slots = map places, fractions of squares; pictures
  -- sprite/shelf/<rack>/c<curs>.png drawn with the rack's square, or the square in front of a stand against the north wall).
  shelves = {
    { category = "armor", offsetY = 0, draw = "front", sprites = "sprite/shelf/armorstand",
      slots = { { 66.00, 56.62 }, { 68.00, 56.62 }, { 66.67, 56.62 }, { 67.33, 56.62 }, { 65.33, 56.62 }, { 68.67, 56.62 } } },
    { category = "sword", offsetY = 0, draw = "front", sprites = "sprite/shelf/swordrack",
      slots = { { 69.58, 56.40 }, { 70.42, 56.40 }, { 69.86, 56.40 }, { 70.14, 56.40 }, { 69.30, 56.40 }, { 70.70, 56.40 } } },
    { category = "axe", offsetY = 0, draw = "square", sprites = "sprite/shelf/pegrack",
      slots = { { 66.50, 58.55 }, { 66.28, 58.55 }, { 66.72, 58.55 } } },
    { category = "mace", offsetY = 0, draw = "square", sprites = "sprite/shelf/pegrack",
      slots = { { 68.50, 58.55 }, { 68.28, 58.55 }, { 68.72, 58.55 } } },
    { category = "bow", offsetY = 0, draw = "square", sprites = "sprite/shelf/bowrack",
      slots = { { 66.41, 60.47 }, { 66.59, 60.47 }, { 66.23, 60.47 }, { 66.77, 60.47 } } },
    { category = "shield", offsetY = 0, draw = "square", sprites = "sprite/shelf/shieldrack",
      slots = { { 68.22, 60.47 }, { 68.78, 60.47 }, { 68.50, 60.47 } } },
    { category = "helm", offsetY = 0, draw = "square", sprites = "sprite/shelf/helmbench",
      slots = { { 68.28, 62.40 }, { 69.28, 62.40 }, { 68.72, 62.40 }, { 69.72, 62.40 } } },
    { category = "premium", offsetY = 0, draw = "over", sprites = "sprite/shelf/counter",
      slots = { { 71.46, 59.26 }, { 71.46, 60.34 }, { 71.46, 59.62 }, { 71.46, 58.90 }, { 71.46, 59.98 }, { 71.46, 60.70 } } },
  },
  ledgers = {
    { x = 64, y = 56, offsetX = 6,  offsetY = -44, premium = false, sprite = "sprite/shelf/parchment_basic.png",
      title = "Griswold's Stock Ledger",   hint = "Click to browse regular items" },
    { x = 71, y = 56, offsetX = -4, offsetY = -44, premium = true,  sprite = "sprite/shelf/parchment_premium.png",
      title = "Griswold's Premium Ledger", hint = "Click to browse premium items" },
  },
})

-- Griswold works his Forge Yard routine: Hammer Blade (62,62) -> Stand/Rest (63,62) -> Quench Blade (63,61) ->
-- Make Nails & Toss (62,61) -> Pump Bellows (61,61), stowing his tools cleanly on each intro/outro transition.
towns.setNpc(0, { role = "smith", x = 62, y = 62,
  walk = { anim = "towners\\smith\\smithw", frames = 8, delay = 3,
    path = { { 62, 62 }, { 63, 62 }, { 63, 61 }, { 62, 61 }, { 61, 61 } },
    pauses = {
      { x = 62, y = 62, ticks = 144, anim = "towners\\smith\\smith_hammer", frames = 20, delay = 3,
        order = { 0, 1, 2,
          3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
          3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
          3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
          17, 18, 19 } },
      { x = 63, y = 62, ticks = 90 },
      { x = 63, y = 61, ticks = 102, anim = "towners\\smith\\smith_quench", frames = 20, delay = 3,
        order = { 0, 1, 2,
          3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
          3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
          17, 18, 19 } },
      { x = 62, y = 61, ticks = 150, anim = "towners\\smith\\smith_nails", frames = 28, delay = 3,
        order = { 0, 1, 2,
          3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24,
          3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24,
          25, 26, 27 } },
      { x = 61, y = 61, ticks = 120, anim = "towners\\smith\\smith_bellows", frames = 16, delay = 3,
        order = { 0, 1,
          2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13,
          2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13,
          2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13,
          14, 15 } },
    } } })

-- Pepin's Clinic & Home: timber-and-plaster apothecary with live click-to-buy potion/elixir/scroll shelves,
-- clickable Wall Inventory Parchment opening Pepin's store in sync, sickbeds, brick hearth, and herb garden.
-- Preserves Pepin's vanilla spawn (55, 79) and quest-drop tile (55, 80).
towns.addSector(0, { path = "levels\\risingsun\\pepin_town.dun", x = 46, y = 72 })

towns.addInterior(0, {
  name = "Pepin's Clinic",
  squares = { { x0 = 47, y0 = 73, x1 = 54, y1 = 80 } },
  exteriorLightSquares = { { x0 = 55, y0 = 74, x1 = 58, y1 = 80 } },
  roof = { path = "levels\\risingsun\\pepin_roof.dun", x = 46, y = 72 },
  fade = 250,
  ambient = 12,
  tint = { 255, 192, 136 },
  lights = {
    { x = 50, y = 76, radius = 6, intensity = 14, flicker = "fire",   color = { 255, 146, 62 } },  -- L1 Brick Hearth Fire
    { x = 52, y = 76, radius = 5, intensity = 12, flicker = "candle", color = { 255, 184, 102 } }, -- L2 Hanging Iron Lantern (Infirmary)
    { x = 48, y = 78, radius = 4, intensity = 10, flicker = "candle", color = { 255, 178, 96 } },  -- L3 Hanging Iron Lantern (Sickbeds)
    { x = 48, y = 73, radius = 4, intensity = 9,  flicker = "candle", color = { 255, 172, 92 } },  -- L4 Desk Candle (Personal Quarters)
    { x = 55, y = 78, radius = 4, intensity = 10, flicker = "candle", color = { 255, 182, 98 } },  -- L5 Porch Hanging Lantern (Exterior)
    { x = 54, y = 78, radius = 3, intensity = 7,                      color = { 200, 214, 235 } }, -- D1 Main Door Daylight Spill
  },
  shelves = {
    { category = "healing", squares = { { 51, 73 } }, offsetY = -28 },
    { category = "rejuv",   squares = { { 52, 73 } }, offsetY = -28 },
    { category = "elixir",  squares = { { 53, 73 } }, offsetY = -28 },
    { category = "scroll",  offsetY = -28, -- slots on the table top (0.84 x 1.84 squares, x 52.08..52.92, y 76.08..77.92), clear of the mortar, bowl, lantern, bottle, jar and linen roll baked into its art
      slots = { { 52.50, 76.66 }, { 52.55, 77.00 }, { 52.38, 77.28 }, { 52.50, 77.60 } } },
  },
  ledgers = {
    { x = 54, y = 73, offsetX = 4, offsetY = -44, vendor = "healer", sprite = "sprite/shelf/parchment_pepin.png",
      title = "Pepin's Apothecary Ledger", hint = "Click to browse potions, elixirs & scrolls" },
  },
})

-- Griswold's forge lean-to (Peter 12-18): an open-sided clay-tiled shelter over the hearth and the anvil, its roof pieces drawn OVER the
-- yard (openSided: Griswold, the hero and items under it stay visible and clickable); it fades when the hero walks under it, and only it
-- (the smithy's own roof stays as it is). Its three posts stand on square edges: decoration, no solidity.
towns.addInterior(0, {
  name = "Griswold's Forge",
  squares = { { x0 = 60, y0 = 60, x1 = 63, y1 = 62 } },
  roof = { path = "levels\\risingsun\\smithy_leanto.dun", x = 60, y = 60 },
  openSided = true,
  fade = 250,
})

-- Tristram North & Northwest Ruined Quarter + Crude Villager Defensive Wall (7 watch-braziers)
towns.addSector(0, { path = "levels\\risingsun\\ruins_nw.dun", x = 16, y = 32 })

local RUINS_NW_BRAZIERS = {
  { x = 23, y = 41, radius = 5, intensity = 13, fire = "cresset", ox = -5, oy = -67 }, -- Cathedral Gate West Cresset (on the post, off the walkway)
  { x = 27, y = 41, radius = 5, intensity = 13, fire = "cresset", ox = -17, oy = -73 }, -- Cathedral Gate East Cresset (on the post, off the walkway)
  { x = 36, y = 42, radius = 4, intensity = 11 }, -- Cathedral Road Bend Brazier (H6), north verge
  { x = 53, y = 35, radius = 5, intensity = 12 }, -- NE Watch-Gap West Brazier
  { x = 58, y = 35, radius = 5, intensity = 12 }, -- NE Watch-Gap East Brazier
  { x = 26, y = 63, radius = 4, intensity = 11 }, -- NW Sally-Gap Watch-Post Brazier, beside the cart
  { x = 41, y = 51, radius = 4, intensity = 10 }, -- Inner Transition Corner Brazier (H1)
}

-- Flames (12-18): their own looping sprites, levels\risingsun\brazier_fire (the tripods' dished bowl) and cresset_fire (the gate
-- posts' fire baskets), 64 x 96 frames, 24 frames at a frame a tick. The fire bed's centre is the frame's (32, 80): the offset puts
-- it on the bowl, from the square's bottom-left: a bowl in the middle of its square at rim height 1.2 (x 32, y -63) -> 0, -47; the
-- cressets hang off the posts at (23.70, 41.84) / (27.30, 41.84), coals at height 1.96. (They used the forge's smithy_fire, whose
-- frames are only the bits of fire seen through the forge's mouth: a few orange pixels.)
for _, b in ipairs(RUINS_NW_BRAZIERS) do
  towns.addLight(0, { x = b.x, y = b.y, radius = b.radius, intensity = b.intensity, flicker = "fire", color = { 255, 138, 48 }, exterior = true })
  towns.addDecoration(0, { x = b.x, y = b.y, sprite = "levels\\risingsun\\" .. (b.fire or "brazier") .. "_fire", width = 64, delay = 1, offsetX = b.ox or 0, offsetY = b.oy or -47 })
end

-- Walls (12-18). The tavern, the smithy and the clinic draw their walls as thin slabs on the edges of their squares (the squares on
-- both sides are floor), so the walls are lines between squares (towns.addWalls: grid vertices, x, y = the top-left corner of square
-- x, y): nobody walks through them, and a door is the gap between two of them. Their furniture blocks by its pieces' SOL.
-- The doors (work/rs_pathing/CONTRACT.md in the remaster repo keeps the art to them):
--   The Rising Sun: the street door 53, 63 (from 53, 64).
--   Griswold's Smithy: D1 yard -> armory 65, 61 (from 64, 61); D2 street -> armory 67, 62 (from the porch 67, 63); D3 quarters 63, 58 <-> 64, 58.
--   Pepin's Clinic: D1 54, 78 (from the porch 55, 78); D2 (the curtain) quarters 50, 75 <-> infirmary 51, 75.
towns.addWalls(0, {
  -- The Rising Sun: the hall 51..56 x 57..63 and its wing (bar, kitchen) 45..50 x 61..63
  { path = { { 53, 64 }, { 45, 64 }, { 45, 61 }, { 51, 61 }, { 51, 57 }, { 57, 57 }, { 57, 64 }, { 54, 64 } } },
  -- Griswold's Smithy: the quarters 60..63 x 56..59, the armory 64..71 x 56..59 and its south wing 65..71 x 60..62
  { path = { { 65, 61 }, { 65, 60 }, { 60, 60 }, { 60, 56 }, { 72, 56 }, { 72, 63 }, { 68, 63 } } },
  { path = { { 67, 63 }, { 65, 63 }, { 65, 62 } } },
  { 64, 56, 64, 58 }, { 64, 59, 64, 60 },     -- the quarters' partition (D3 between)
  -- Pepin's Clinic: 47..54 x 73..80
  { path = { { 55, 78 }, { 55, 73 }, { 47, 73 }, { 47, 81 }, { 55, 81 }, { 55, 79 } } },
  { 51, 73, 51, 75 }, { 51, 76, 51, 77 },     -- the quarters' partition (D2 between)
  { 47, 77, 50, 77 },                         -- the waist wall between the quarters and the sickbed ward
})

-- Outside the buildings, what blocks the way is what is drawn: work/rs_pathing/rs_solidity.py (remaster repo) reads the HD pillars
-- of every added piece outside the interiors and writes these blocks ('#' tall, '+' low, '.' open, ' ' as the piece's SOL says).

-- BEGIN rs_solidity.py (generated: per-square solidity from the drawn art; do not edit by hand, see CONTRACT.md)
-- tavern yard
towns.setSolidity(0, { x = 44, y = 46, rows = {
  "",
  "",
  "       ..",
  "      ....  .",
  "      ....  .",
  "    .  ..",
  "       ..",
  "",
  "  .........",
  "  ......... ..",
  "  ........+....",
  "  .....      ..",
  "  .....",
  "  .....",
  "  .....",
  "",
  "",
  "",
  "    ....",
  "          ..",
  "          ..",
  "",
  "",
  "",
} })
-- smithy yard and porch
towns.setSolidity(0, { x = 56, y = 56, rows = {
  "...",
  " ..",
  "",
  "",
  "        .",
  "        .",
  "        +",
  "    +........",
  "",
  "",
  "",
  "",
} })
-- Pepin's garden
towns.setSolidity(0, { x = 46, y = 72, rows = {
  "",
  "",
  "         +++",
  "         ....",
  "         ....",
  "         +...",
  "         ....",
  "         ...#",
  "         .++",
  "",
} })
-- N/NW ruins and wall
towns.setSolidity(0, { x = 16, y = 32, rows = {
  "                           ##..#..#",
  "                           +..#######     ##.###",
  "                           #..##### #       #####",
  "                         ###..##++#  #    # ##+# #",
  "                         # +++#####         .#+#  #",
  "                         #   .              ####.  #",
  "                         #                   .      +.",
  " +#####      ++##+#######",
  " #######   ########",
  " #######...## ##++#",
  " ######       ##### #",
  " +#+#+#",
  " ######.         .",
  " ##",
  "  #####                                       #####",
  "  ##..+                                       ##..+",
  "  ##+.+ .                          ..         ##+.+",
  "  #....    .###                   ....  .     #....",
  "  #+.++    ####                   ....  .     #+.++",
  "  #        ####          #      .  ..           .",
  "  #        ####                    ..",
  "   #",
  "   #                .####     .........",
  "    #               .####     ......... ..",
  "    #    .###    +  .####     ........+....",
  "    #    ####       ..###     .....      ..",
  "    +    ##+#      .#####     .....",
  "    .    .#+#                 .....",
  "   #     ####                 .....             .",
  "            #                                   .",
  "          ++                                    +",
  "          #                                 +........",
  "                                ....",
  "                                      ..",
} })
-- END rs_solidity.py
