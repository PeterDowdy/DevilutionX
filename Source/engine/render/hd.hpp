#pragma once

/**
 * HD presentation layer.
 *
 * One renderer: wherever the pack has art, the game's sprites, pillars and props are drawn from it alone; the 1997 CEL/CL2 pixels of art the
 * pack covers are never decoded (clx_render.cpp, dun_render.cpp hand those draws to DrawSprite / DrawTile). The game still renders at its own
 * resolution into the 8-bit PalSurface, and alongside it the HD layer keeps a *provenance plane*: for each 8-bit pixel, which HD image (if
 * any) drew it, where that image's top-left was on screen, the art's index there and the index written.
 *
 * The art index (``source``): per original pixel of an image, the index of its reference palette nearest the mean colour of the HD art in that
 * pixel's block (hd.cpp ComputeArtSource), made from the HD art once, when the image is loaded or first drawn. A draw writes to the PalSurface
 * what the game's own picture would show of it: the art index through the draw's light table or TRN, or the lightmap's light, blended half
 * over what is there for a see-through draw (paletteTransparencyLookup). So the 8-bit picture stays a picture of the art, a 2D primitive drawn
 * over the art is seen as a pixel that no longer holds what the draw wrote (and primitives that write over art say so too: ClearSpan,
 * ClearRect), and colour cycling and the grades see the art's own colours.
 *
 * At presentation time each 8-bit pixel becomes an N x N block: sampled from the HD image when the pixel still holds what the HD draw wrote,
 * otherwise the pixel's live palette colour (nearest). HD colours are graded (true colour) by how the game's palette and light tables treat
 * the reference palette the art was authored against: that carries lighting, recolours, fades and palette cycling over to the art.
 *
 * Shading: the grade is never taken pixel by pixel from the art index (a light table darkens each palette ramp by a different share, and a
 * recolour moves some indices and not others, so a per-pixel ratio would stamp the palette's quantisation into the art). Instead, fitted on
 * the reference palette's own entries (hd.cpp PaletteGrades, cached until the live palette, the light tables or the light's tint change, and
 * made only for palettes on screen):
 *   - a sprite drawn without a light table (the panels, menus, a sprite the game doesn't light) takes its palette's unlit grade: each entry as
 *     itself, so it follows the palette's fades;
 *   - a sprite drawn through one of the game's light tables (monsters, players, items, missiles, objects) takes one grade per draw: per
 *     channel, the line through the (reference[entry], live[table[entry]]) pairs above black, applied to the art and clamped at black (a light
 *     table steps each colour down its ramp, which takes about the same brightness off every colour and stops at black, so dim light crushes
 *     the shadows as in the original), its offset solved on the art's own histogram so the art keeps the share of its brightness the light
 *     leaves the palette (ArtMatch);
 *   - pillars, props and sprites lit by the per-pixel lightmap take the grade of each pixel's light level;
 *   - a sprite drawn through a TRN that isn't a light table (Stone Curse, Infravision, a font's colour) takes the line through the entries the
 *     TRN changes, chromatic. (Monsters and uniques have art of their own for every colour variant: no palette swap is graded.)
 *   - colours the level animates on its own (SetCycledColors: the lava and water of the caves, which colour cycling moves through the
 *     palette, and Hell's lava and blood walls, which its light tables light apart from the ramps and rotate) are left out of every fit above,
 *     and a pixel whose art index (or written index) is one of them is graded on its own, by live[written] / reference[source]: it follows the
 *     animation, and is never lit by the dynamic lights;
 *   - art with a cycle map ("cycle/<file>") animates in its own shapes: each HD pixel the map gives an index is graded by the colour the game
 *     would draw that index in there (live[light table of the pixel's light level][index]): its art is drawn as it looks at the brightest
 *     animated colour, and is scaled by that live colour's r + g + b over the brightest animated reference colour's (its hues kept). It is
 *     never lit by the dynamic lights (lava glows); the art's other pixels take the grade of their draw or light level;
 *   - a light level without a light table of the game's is graded pixel by pixel (live[written] / reference[source]); nothing is invented
 *     for it;
 *   - a sum lit to black grades to black.
 *
 * See-through (blended) draws: the game draws walls near the hero, and some sprites (the arches over a see-through wall, spell effects),
 * half over what is behind them. Such a pixel (``blend``) keeps the index the art was lit to (what the same draw would write opaque) and what
 * was under it (its index and provenance, one layer deep). Its art is graded by the lit index, as the opaque draw would be, and composed half
 * over the HD block of what was behind (that art graded as its own draw, or the plain colour where there was none): the game's rule, in true
 * colour and without the rounding to the palette. A pixel blended over a blended pixel keeps that one as its art drawn opaque (one layer deep).
 *
 * Art that is missing or still loading is never a hole and never the 1997 picture: a level's pillars are loaded before its first frame
 * (PreloadTileset), a sprite frame's art by its first draw (only composed art, a hero's frame with what it holds or a monster's look, is
 * composed in the background, the art it is composed over drawn meanwhile). Art that is missing stops the game (app_fatal, Peter 12-10:
 * "Crash with a helpful error if anything is missing"): a frame of a sprite the pack has art for, without art of its own (or whose art can't
 * be loaded or decoded, or has no size) or of a game file the pack has no art for at all, unless the frame is blank (no opaque pixel), and a
 * pillar piece drawn without art for its pillar (its tileset's art, or none at all). Only what the game draws is checked, when it draws it:
 * art it never draws (Hellfire's levels in Diablo) costs nothing. The message names what was drawn, the pack file looked for, the pack and
 * why ("HD art missing: sprite monsters/skelbow/sklbws frame 3 dir 7 -> sprite/monsters/skelbow/sklbws/7.3.png in /path/to/pack (file not
 * found)"). Only the pictures the game makes at run time, not from a file (SurfaceToClx: the character panel, the panel's pressed buttons,
 * the talk buttons, the party frame), are drawn as the game draws them. Art the pack format lets fall back is not missing: a swap's,
 * unique's, item graphic's, look's or held composite's own art (the plain frame is drawn), a position's tile variant (the pillar's own).
 *
 * See-through boxes (Tint): a dialogue's backdrop (a store, a towner's or a quest's text, the help, chat, messages, the score board, the info
 * boxes, the minimap) is no art, only the pixels behind it blended half with a colour (black: paletteTransparencyLookup[0], once or a few
 * times over). The index it writes held nothing the layer drew, so the box showed the 1997 picture, darkened, over the HD one. Such a pixel
 * keeps what was behind it (as a blended one does) and how often the box went over it (``light``); it is composed as the HD block of what was
 * behind, blended half with the box's colour (``source``) that many times. A draw over the box (its text, a sprite) keeps the box as what is
 * behind it, and the box's own behind one layer further (as for free silhouettes), so art transparent there still shows the darkened HD
 * picture. Without a pack, or on any other surface, the game's pixels are written exactly as before.
 *   - "minbright a <0..1>" in hd.txt (or DEVILUTIONX_HD_MINBRIGHT="a:<0..1>") keeps monsters readable in dim light: after the grade, no channel
 *     of a monster's art is darker than its own unlit value times that strength. It fades out over light levels 12-15, so a monster lit to
 *     black stays black. Off without the line.
 *
 * Which pack: DEVILUTIONX_HD_PACK when set and not empty, else diablo.ini's [Graphics] "HD Pack" (relative to the config folder; PackPath).
 *
 * Archives: the pack may name one archive (".hdpk", written by tools/hdpak.py) instead of a folder: the same files, under the
 * same names, in one file (the images as 8-bit indexed pictures where they have 256 colours or fewer, their tEXt chunks in the archive's
 * index). A folder may hold archives too (every *.hdpk in it, read in name order: a later one's entries replace an earlier one's, and its
 * tombstones remove them), and its loose files win over all of them, so art can be dropped into a packed pack without repacking. A layers
 * folder named by a relative path is looked for in the archives under that path as well; one named by an absolute path is loose only.
 * Archives are written by appending, then switching their header to a new index: a running game keeps the index it opened with until the
 * pack is loaded again (loose files are read again whenever an image is, as before).
 *
 * Pack layout (a folder, given by DEVILUTIONX_HD_PACK, or an archive of the same files):
 *   hd.txt                                    "scale N", then one "image <file> <palette file>" per line (and the lines
 *                                             described below; any other line is ignored)
 *   sprite/<mpq path without ext>/<group>.<frame>.png   a CEL/CL2 frame, any size (sampled proportionally)
 *   sprite/<mpq path without ext>@<swap>/<group>.<frame>.png   the frame in a palette swap of its own: a monster
 *                                             type's TRN ("@bluered"), a unique monster's on top ("@bluered+rcrn",
 *                                             or "@+eth" on a type without one). Drawn as it is where the pack has
 *                                             it; otherwise the frame without the swap is graded as usual.
 *                                             Several unique monsters share one TRN (and some one type as well), so
 *                                             each may have art that is its alone, under its name after a "~":
 *                                             "@+general~moonbender", "@thinv3+general~bonesaw-the-litch" (the name
 *                                             in unique_monstdat.tsv in lower case, letters and digits kept, each run
 *                                             of anything else a "-"). That art is looked for first; a unique without
 *                                             it shows the art its TRN's monsters share ("@+general").
 *   sprite/<mpq path without ext>@c<NNN>/<group>.<frame>.png   a dropped item's own art: every item of a drop class shares one
 *                                             drop animation ("items/swrdflip" for all swords), so each item graphic (its inventory
 *                                             cursor graphic, three digits: "items/swrdflip@c057" for the Bastard Sword's) may have
 *                                             art of its own for that animation. Looked for first while the item draws (ItemGraphic);
 *                                             an item without it shows the drop class's art ("items/swrdflip").
 *   sprite/<mpq path without ext>@c<NNN>~<slug>/<group>.<frame>.png   the art of one unique item, over its item graphic's: the
 *                                             same <NNN> and the unique item's name in unique_itemdat.tsv in lower case, letters and
 *                                             digits kept, each run of anything else a "-" ("items/swrdflip@c057~the-butcher-s-cleaver" is
 *                                             the drop animation, "data/inv/objcurs@c057~the-butcher-s-cleaver/0.68.png" the inventory,
 *                                             belt, stash, store and cursor picture; <NNN> is the unique's own item graphic, and the
 *                                             inventory frame number is NNN + 11 as for any item). Looked for first; a unique without it
 *                                             shows what its item graphic shows. A unique item that shares its base item's picture
 *                                             shows it only once identified (the 1997 game gives nothing away before); one with a
 *                                             picture of its own of its own accord.
 *   layers <dir> (a line of hd.txt)           where the item layers are that a hero frame is composed of (an absolute path, or one relative
 *                                             to the pack: "layers layers" for <pack>/layers; DEVILUTIONX_HD_LAYERS overrides it): the pack's
 *                                             set frame ("sprite/plrgfx/...") is the hero's BODY alone (its hands gripping, no item), and each
 *                                             item in its hands is a layer of its own laid over it. <dir>/<key>/render.json says what one key's
 *                                             folder has ("sprites": {"plrgfx/warrior/wls/wlsas": {"dirs": [0, ..., 7], "frames": 16}, ...}, the
 *                                             rest ignored; a folder without it is unfinished and left alone), and
 *                                             <dir>/<key>/plrgfx/<class>/<set>/<anim>/<group>.<frame>.png are the layers, named as the frames
 *                                             under sprite/plrgfx/ are. <key> is an item's picture as for a dropped item, "c<NNN>", a unique
 *                                             item's "c<NNN>~<slug>", or a set's generic item, "_weapon" (every sword alike) or "_shield".
 *                                             A layer is the item alone, rendered over the
 *                                             body in that very pose with the body held out: cut away wherever the body is in front of it (the
 *                                             hand round the grip, the arm across the shield, a blade swung behind the back), so it is laid
 *                                             over the body as it is. Its own box ("hdbox", relative to the sprite as for any frame; without
 *                                             it the sprite's rectangle) and resolution; its tEXt chunk "hdlayer" = "<hand> <order>"
 *                                             ("weapon 1", "shield 2") orders the layers where they overlap each other: ascending, the body
 *                                             being 0 (below 0: under the body); without it the weapon's comes before the shield's. The
 *                                             composed frame covers the union of the boxes and is kept like any frame (8-bit where it has 256
 *                                             colours or fewer); its effect layer and reference palette are the set frame's. Per hand the
 *                                             first key that has a layer for the frame: the unique's own, its picture's, the set's generic
 *                                             item; a frame no hand has a layer for is the set's frame as it is. The folders are read when
 *                                             the pack loads; nothing of them is listed in hd.txt.
 *   look <family> <slot> <key>[:<weight>] ... (lines of hd.txt)   monster looks: every monster of a family ("monsters/skelsd") that is not a
 *                                             unique is drawn as its BODY with a layer per slot ("weapon", "shield", "helmet"; one line per slot,
 *                                             in the order the layers go on), each slot's key picked by weight from a hash of the monster's
 *                                             item seed (MonsterLook: no random number is drawn, so every client and every replay sees the
 *                                             same; the first key is the 1997 look, "-" no layer; weight 1 when not given). The art, beside the
 *                                             type's own (which uniques and any frame without a body keep drawing):
 *   sprite/<mpq path>[@<swap>]%body/<group>.<frame>.png        the body (no gear), the type's swap's as its art is (a type without a swap
 *                                             of its own: the plain path's, graded through its TRN as the plain art is)
 *   sprite/<mpq path>[@<swap>]%<slot>.<key>/<group>.<frame>.png  a slot's layer: rendered over the body in that pose with the body held out,
 *                                             as hero layers are ("hdbox", "hdlayer" "<slot> <order>"); the swap's own first, else the plain
 *                                             path's (one layer for every swap that shares the body's mesh). A frame without it: no layer.
 *                                             The composed frame ("vlayered/<key>.<key>.../<mpq path>[@<swap>]/<group>.<frame>.png", no file
 *                                             of its own) is made as hero layers are (ComposeLayers), ahead of the level's first frame for the
 *                                             looks of the monsters on it (PreloadLooks), else when first drawn; a baked shadow's pixel lands
 *                                             only where nothing is yet (it stays the shadow's under every layer).
 *
 *   sprite/<mpq path without ext>@hf/<group>.<frame>.png   a menu PCX that a Hellfire archive supplies under Diablo's path
 *                                             (ui_art/heros: Hellfire adds the monk as frame 3, Diablo's new hero): Hellfire's
 *                                             art only, it never falls back to the plain path's (Diablo's) art.
 *   tile/<tileset>/<pillar>.png               a level pillar (.min entry): 64 x 32*rows original pixels
 *   cycle/tile/<tileset>/<pillar>.png         (or cycle/prop/...) the pillar's (prop's) cycle map, its art's size: per HD pixel the palette
 *                                             index the art cycles as there (red channel; 0 or clear: none), see "Shading"
 *   palettes/<mpq path>.pal                   768-byte RGB reference palettes
 *   fx/<mpq path without ext>/<group>.<frame>.png   an effect layer for that sprite frame (a spell cast's glow), see below
 *
 * Free silhouettes: sprite art is not bound to the footprint of the original sprite. It is drawn wherever it is opaque, lit as its draw is,
 * and where it is transparent what was behind the sprite shows, HD art of whatever was behind included (one layer deep). Pillars (tiles) are
 * not affected. (Packs made before this was the only way may still say "silhouette free" in hd.txt; the line is ignored.)
 * The art of the game world (monsters, heroes, towners, items, objects, missiles, level sprites), and art with a box or an effect layer of
 * its own, is drawn wherever it is opaque within its rectangle (the sprite's, or its box), however far from the sprite's own pixels; the
 * panels' and menus' art only within 6 original pixels of the sprite's opaque pixels' bounding box (DrawSprite: its CLX's run lengths, not
 * its colours), so padding or bleed in UI art never overdraws the UI beside it. Foliage drawn after a sprite (the tile beside it) covers
 * the sprite's pixels inside its own rectangle, and goes under the art outside it (a box's: free == 2).
 *
 * Effect layers ("fx/..."): light that a frame's art gives off, drawn in true colour over the composed frame wherever the sprite is drawn in
 * the game view. The file holds two pictures side by side: the left half is laid over the frame by its alpha, the right half is added to it
 * (black adds nothing). Its tEXt chunk "hdfx" = "<dx> <dy> <w> <h>" places it in original pixels relative to the sprite's top-left, so it can
 * reach beyond the sprite's own rectangle (above it, too); the picture is sampled proportionally over that rectangle. Neither half is shaded
 * by the game's lighting (it is light), only by palette fades. Whatever is drawn after the sprite (a wall in front, a later sprite, the
 * panels, the cursor) covers the layer as it covers the sprite; parts of the effect behind the figure are left out of the file by whoever
 * makes it. A frame with an effect layer is also free of the limit on how far outside the original footprint its art may be drawn,
 * since a cast's pose is not bound to the original's. A palette swap's art ("sprite/<path>@<swap>/...") may have a layer
 * of its own ("fx/<path>@<swap>/...", with its own "hdfx"), which then replaces the body's for that swap; a swap without one shows the body's.
 *
 * Marked shadows: the ground shadow baked into a world sprite's art is opaque pure black, as are the figure's darkest tones, so the hover
 * outline has to guess which black is which (OutlineMask). Art may say exactly: the baker writes its shadow pixels as pure black of alpha
 * 254 (ShadowMarkAlpha; lossless through indexed PNGs and img8, whose palettes are ARGB), and art that has any such pixel is marked. Its
 * shadow pixels are drawn opaque; the outline goes over them and never round them, and every other pixel, black or not, is
 * the figure's (the engine keeps which pixels were marked aside and draws them as opaque black, exactly as unmarked art). Art without the
 * mark (none of the world's art before it has a pixel of alpha 254) is drawn and outlined as before.
 *
 * Art larger than its sprite ("hdbox"): a sprite frame's picture may cover a rectangle other than the sprite's own, so that a figure that
 * reaches past the original's canvas (a raised sword's tip, a foot) is drawn whole instead of being cut at it. Its tEXt chunk "hdbox" =
 * "<dx> <dy> <w> <h>" is the rectangle the picture covers, in original pixels relative to the sprite's top-left ("-8 -12 112 108" on a
 * 96 x 96 sprite: 8 more on either side, 12 more on top; words after the four numbers are for tools and ignored here); the picture is
 * sampled proportionally over it. Inside the sprite's footprint
 * nothing else changes. The art outside the footprint is drawn as a free silhouette (above), the part beyond the sprite's
 * rectangle included, and without the limit on how far from the sprite's own pixels (as for a frame with an effect layer); it is clipped
 * to the surface the sprite is drawn into, covered by whatever is drawn after the sprite, and absent while the sprite itself draws no
 * pixel (clipped away at the edge of the view). Effect layers stay
 * relative to the sprite's top-left. A frame without the chunk is drawn exactly as before.
 *
 * Props ("prop/..."): a level's free-standing things (a plant, a tree, stairs, a fence) drawn whole from a 3D render, not bound to the 1997
 * pillar's shape, and in front of or behind heroes, monsters, missiles and objects by where they stand. A pillar's art ("tile/...") is drawn only
 * inside the 1997 pillar's pixels, and the 1997 pixels decide what covers a hero; a model that doesn't match the 1997 outline is then cut off
 * where it goes beyond it, and floor shows where the 1997 prop was drawn and the model isn't. A prop is a picture of its own:
 *   prop/<tileset>/<pillar>.png               the prop of the pillar <pillar> (.min entry, as for tile/...), and per position, as tiles have
 *   prop/<tileset>/<pillar>@<x>-<y>.png       ("tileperiod") or
 *   prop/<tileset>/<pillar>@h<k>.png          ("tilehash"); a position without one of its own shows the pillar's prop.
 * Its tEXt chunk "hdprop" = "<dx> <dy> <w> <h> [foot <fx> <fy>] [keep]" says where it goes: the rectangle the picture covers, in original pixels
 * relative to the top-left of the pillar's own picture (tile/..., 64 x 32 * rows: the pillar's square is the diamond in its bottom 32 rows),
 * any size and anywhere (the picture is sampled proportionally; at scale N it is w * N x h * N to be pixel for pixel). Words after these
 * are for tools and ignored. "foot": the point the prop stands on, in the same coordinates (default: the centre of the pillar's own square):
 * the prop is drawn in the place of the dungeon square under that point in the game's back-to-front drawing of the level (DrawDungeon, square
 * by square): after the squares behind it and everything standing on them, before what stands on its square or in front of it. So a hero
 * behind the prop is covered by it as far as it reaches, one in front is drawn over it; where it is transparent what is behind it shows
 * (in HD, blended by its alpha; one layer deep, as for free silhouettes), and foliage drawn later goes under it. A big prop that a hero walks
 * into (stairs under a ribcage) is best cut into one prop per square, each picture holding the part of the model standing over its square.
 * "keep": the pillar is drawn as before (its art inside its 1997 shape) and the prop over it in its place (a lamp on a wall). Without it the
 * pillar's 1997 pieces above its floor are not drawn at all (nor its foliage), only its floor diamond with its tile art (in the floor's pass,
 * so what stands behind it is not cut off there): the prop alone stands on the square. hd.txt "propfloor <tileset> <pillar> ..." (a pillar,
 * or a range "304-307") does the same for pillars without a prop of their own (the other squares of a prop drawn whole from one).
 * Lighting: the prop is lit as the floor it stands on: by the light of its foot's square, or with per-pixel lighting column by column by the
 * light of the floor at its foot's row; it is graded by that light level's grade of its tileset's reference palette, as the pillars are. The
 * game's 8-bit frame shows it too: each of its pixels the colour of the reference palette nearest its art's (its art index, see the top),
 * through the light table. See-through: a prop is drawn half over what is behind it while its pillar would be (a wall near the hero), else
 * opaque. A tileset without any "prop/" file or "propfloor" line draws exactly as before.
 *
 * Preloading: a level's pillars and props (SetTileset) and every frame of a monster type, towner, object or missile the game loads, with its
 * effect layer (RegisterSprites; a monster type's own palette swap alone: RegisterMonsterSprites) are loaded up front, so that their first draws don't
 * load them. The level loader's preloads are done before its loading screen ends, and while it shows the last
 * level's art nothing holds any more is let go of at once (the heroes' aside) and the heap trimmed: the loading screen swaps the art. A
 * monster type the game loads while a level runs (a spawn) is preloaded in the background, on its own threads (DEVILUTIONX_HD_PRELOAD_THREADS,
 * default half the cores, at most 8), and its frames drawn before
 * that load as they are drawn. Preloaded images count against the budget: above it, images preloaded and not drawn since go first, images
 * nothing holds go without waiting out their grace, and a preload in the background stops. On glibc the memory of images let go of is given
 * back to the system (malloc_trim, on a thread of its own). An image keeps only the rows between its first and
 * its last that aren't wholly clear (a pillar's picture is mostly clear above its floor).
 * Loading in the background: while the game is played (DecodeInBackground), the art the main thread draws is mostly loaded ahead of its draws
 * by the Decoder, on threads of its own (DEVILUTIONX_HD_DECODE_THREADS, 1-16, default 2), so that few frames wait for art (in a multiplayer game
 * a long frame holds every player's game up: "Player X is timing out!"). A sprite frame drawn before its art is loaded loads it at once (no
 * hole, no 1997 sprite); composed art (a hero's frame with what it holds, a monster's look) and effect layers are left to the Decoder, the
 * draw showing the art they are composed over (or the sprite without its glow) meanwhile. The level loader also loads the heroes' art ahead
 * (PreloadHeroArt: the frames of every animation the game loaded for a hero on the level, with what it holds), and a hero frame drawn on the
 * main thread has the Decoder load the other frames of its sprite file ahead. Where the loading happens, what the image works out on its first
 * draws (its reach, its art indices) is worked out too. Each level logs how many of its first 300 views drew some picture without its
 * composed art or effect layer yet (and DEVILUTIONX_HD_MEMLOG the counts).
 * Low memory: every 30 presents the system's available memory is looked at (Linux MemAvailable, Windows ullAvailPhys); below
 * DEVILUTIONX_HD_LOW_MEMORY_MB (default 1536; 0: never) the art not drawn in this frame and not on screen is let go of, what was preloaded and
 * never drawn first, then the longest undrawn, until that much is back (and 256 MB more), and the heap trimmed. It is loaded again when drawn.
 *
 * Memory: an image is loaded when a sprite frame (or pillar) is first drawn with it, and belongs to the sprite data it was registered for
 * (RegisterSprites): when the game frees that data (a hero's graphics swapped for another weapon or armour, a level's monsters, missiles),
 * the images only it held are let go, as soon as no pixel of the screen (or of a tracked off-screen buffer, or an effect layer) still shows
 * them; drawn again, they are loaded again, the same. Pillars belong to their tileset, an effect layer to the art it lights. As a safety net,
 * DEVILUTIONX_HD_MEMORY_MB (or "memory <MB>" in hd.txt) bounds what images that are still held but haven't been drawn for a while may take:
 * above it the longest unused are let go first (0: no bound). Images of 256 colours or fewer (the pack's pixel-filtered art) are kept as
 * 8-bit indices into a palette of their own colours, a quarter of the memory; others in full colour. Either way every pixel draws exactly as
 * it would from full colour. DEVILUTIONX_HD_MEMLOG=<file> logs what the images take every 300 presents.
 *
 * Pipelining: with a renderer, Present copies what composing the frame reads and composes it on a thread of its own while the game draws the
 * next frame, and shows it at the next present (one present later; each frame exactly as composed in place). Without a renderer (tests,
 * dumps) a frame is composed in place. DEVILUTIONX_HD_COMPOSE_THREADS=<n> sets how many threads compose (default half the cores, at most 16).
 */

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "engine/clx_sprite.hpp"
#include "engine/point.hpp"
#include "engine/rectangle.hpp"
#include "engine/surface.hpp"
#include "utils/attributes.h"

/**
 * Whether this build has the HD layer: it needs SDL 2 and the C++ thread library (std::thread, std::mutex, std::condition_variable).
 * SDL 1 and SDL 3 builds, and toolchains without threads (the MinGW that targets Windows XP), get hd.cpp's no-op stubs instead.
 */
#if !defined(USE_SDL1) && !defined(USE_SDL3) && (!defined(__GLIBCXX__) || defined(_GLIBCXX_HAS_GTHREADS))
#define DEVILUTIONX_HD_LAYER
#endif

struct SDL_Surface;
#ifndef USE_SDL1
struct SDL_Renderer;
#endif

namespace devilution {
class Lightmap;
enum class TileType : uint8_t;
enum class MaskType : uint8_t;
} // namespace devilution

namespace devilution::hd {

struct PixelProvenance {
	uint32_t image; ///< 1-based HD image id, 0 when the pixel was drawn by art without HD
	int16_t left;   ///< where the image's top-left was, in PalSurface coordinates
	int16_t top;
	uint8_t source;      ///< the art's own colour index, before lighting, TRN or blending
	uint8_t written;     ///< the index written to the PalSurface
	uint8_t free : 2;    ///< drawn with a free silhouette: what was under the pixel is kept (see hd.cpp); 2 = outside the sprite's own rectangle
	uint8_t under : 1;   ///< drawn as foliage (TrackUnder): ground cover, which effect layers stay on top of
	uint8_t shade : 2;   ///< how the art is graded (see "Shading" at the top of this file): 0 per draw (a light table's ArtMatch, a TRN),
	                     ///< 1 its palette's unlit grade, 3 by light level (pillars, props, the lightmap)
	uint8_t light : 4;   ///< the light level the game lit the pixel with (0 full light .. 15 dark), where the draw knows it (pillars);
	                     ///< for a see-through box's pixel (Tint): how many times the box went over it
	uint8_t blend : 1;   ///< drawn half over what was behind it (see "See-through" at the top of this file)
	uint8_t outline : 1; ///< drawn with an HD-alpha outline around the art (text outlines; OutlineScope)
	uint8_t floor : 1;   ///< drawn during the floor pass (FloorPassScope): eligible to receive Tier 1 ground shadows
	uint32_t serial;     ///< which draw wrote the pixel
};

/**
 * Set while a tracked draw into the PalSurface runs (PillarScope): the plane, and the PalSurface pixel it starts at (TrackBaseSize: the
 * tracked surface's size in bytes). The main thread's (SetTarget's thread) alone: another thread's sprite draws into a tracked off-screen
 * buffer (the panel and flasks, InitMainPanel) are recorded by DrawSprite itself. (Not thread_local: on MinGW that is a call per access.)
 */
extern PixelProvenance *TrackPlane;
extern const uint8_t *TrackBase;
extern size_t TrackBaseSize;
extern uint32_t TrackImage;
extern int16_t TrackLeft;
extern int16_t TrackTop;
extern uint8_t TrackFree;
extern uint32_t TrackSerial;
/**
 * Set while a floor tile's foliage draws (DrawCell, FoliageScope). Foliage is ground cover drawn after the sprites of its row; the original
 * sprites never reach into the next tile, but free-silhouette art does, and the foliage of the tile beside it (grass, a house's shadow) then
 * cut notches out of it. Pixels a sprite's art adds outside the sprite's own rectangle (free == 2) therefore stay on top of foliage; those
 * inside it (free == 1) do not, as the 1997 sprite was covered.
 */
extern uint8_t TrackUnder;
/** How the draw in progress is graded (PixelProvenance::shade). */
extern uint8_t TrackShade;
/** Set while an outlined font glyph draws with HD art (OutlineScope): its outline is generated from the HD glyph's alpha channel. */
extern uint8_t TrackOutline;
/** Set while DrawFloor draws ground floor tiles (FloorPassScope): tags pixels as ground-plane for Tier 1 shadows. */
extern uint8_t TrackFloor;
/** PixelProvenance::shade of a draw graded by light level: it alone needs each pixel's light level (LightLevelOf). */
constexpr uint8_t ShadeByLevel = 3;

/**
 * Records ``n`` pixels just written at ``dst`` from the art indices ``src``, lit with the light level ``light``, as the tracked draw's (the Track*
 * globals, set by PillarScope): the provenance DrawTile and DrawSprite write for their own pixels. Nothing outside the tracked surface.
 */
inline void Mark(const uint8_t *dst, const uint8_t *src, unsigned n, uint8_t light = 0)
{
	PixelProvenance *plane = TrackPlane;
	const uintptr_t off = reinterpret_cast<uintptr_t>(dst) - reinterpret_cast<uintptr_t>(TrackBase);
	if (plane == nullptr || off >= TrackBaseSize || n > TrackBaseSize - off) return;
	PixelProvenance *p = plane + off;
	const uint32_t img = TrackImage;
	const int16_t left = TrackLeft, top = TrackTop;
	const uint8_t free = TrackFree, under = TrackUnder, shade = TrackShade, outline = TrackOutline, floor = TrackFloor;
	const uint32_t serial = TrackSerial;
	for (unsigned i = 0; i < n; ++i) {
		if (under != 0 && p[i].free == 2) {
			const_cast<uint8_t *>(dst)[i] = p[i].written; // foliage goes under a free sprite's extension
			continue;
		}
		p[i] = { img, left, top, src[i], dst[i], free, under, shade, light, 0, outline, floor, serial };
	}
}

/** The light level of ``table`` among the game's light tables (SetLightTables), 0 for any other. */
uint8_t LightLevelOf(const uint8_t *table);

/**
 * Clears HD provenance for ``n`` contiguous pixels at ``dst`` on PalSurface (e.g. a 2D primitive writing directly to PalSurface,
 * such as the cut2 loading bar, whose index may equal what the art wrote there).
 */
void ClearSpan(const uint8_t *dst, unsigned n);

/** Clears HD provenance for ``rect`` on ``surface`` (when ``surface`` is PalSurface). */
void ClearRect(SDL_Surface *surface, const SDL_Rect &rect);

/**
 * Blends the pixels of ``rect`` (in ``out``'s coordinates, inside it) half with the colour ``color``, ``lut`` being paletteTransparencyLookup[color],
 * as a see-through box without art draws them (DrawHalfTransparentRectTo), and keeps the HD picture under them (see "See-through boxes" at the
 * top of this file). False, having written nothing, when ``out`` isn't the PalSurface or no pack is loaded: the caller blends as before.
 */
bool Tint(const Surface &out, Rectangle rect, uint8_t color, const uint8_t *lut);

/**
 * Zoom: the game draws the view at half size into the top-left of the PalSurface (``src``, in ``out``'s coordinates) and doubles it in place
 * over ``dst``. BeforeZoom, before the doubling, keeps what the half-size view is (its indices, provenance, what is behind its pixels and its
 * effect layers); AfterZoom marks the doubled view's pixels. At presentation the half-size view is composed in HD as a frame of its own, and
 * each pixel of the doubled view that still holds what the doubling wrote shows that picture at twice its size (each HD pixel 2 x 2), so the
 * zoomed view is the HD picture enlarged, not the 1997 one; what is drawn over it later (the panels, boxes, the cursor) as usual. Kept until
 * the view is drawn anew (ForgetView). Without a pack, nothing.
 */
void BeforeZoom(const Surface &out, Rectangle src);
void AfterZoom(const Surface &out, Rectangle dst);

/** Whether an HD pack is loaded. */
bool Enabled();

/**
 * Whether the loaded pack has art for the game's cursor (objcurs frame 0, the hand): the hardware cursor is then left off (it is made from
 * the 1x sprite and never shows the pack's art), so the cursor is drawn into the frame with its HD art like any sprite.
 */
bool HasCursorArt();

/** Loads the pack PackPath names (DEVILUTIONX_HD_PACK, else diablo.ini's "HD Pack"), if any. */
void Init();

/** The pack's scale ("scale N" in its hd.txt), read without loading it; 1 when there is no pack. For sizing the window before Init. */
int PackScale();

/**
 * The pack Init and PackScale load when DEVILUTIONX_HD_PACK isn't set (or is empty): diablo.ini's "HD Pack", a folder or an .hdpk archive.
 * A relative ``path`` is taken relative to ``base`` (the config folder). Empty: no pack.
 */
void SetPackPath(std::string_view path, std::string_view base);

/** The pack Init loads: DEVILUTIONX_HD_PACK when it is set and not empty, else SetPackPath's; empty: none. */
std::string PackPath();

/**
 * The light radius a monster type carries in this pack ("light monsters/<sprite path>[@<trn>] <radius>" in hd.txt; e.g. a creature
 * with burning wings): 0 when the pack names none. ``spritePath`` is monstdat's assetsSuffix ("mega\mega"), ``trnFile`` its TRN
 * ("mega\balr", or empty): the swap's own line first, then the body's.
 */
int MonsterLight(std::string_view spritePath, std::string_view trnFile);

/**
 * The light radius the pack gives one unique monster of his own, under the keys of his own art: "light monsters/<sprite path>@<type
 * trn>+<unique trn>~<slug> <radius>" (his alone) first, then "...@<type trn>+<unique trn>" (the uniques of that type that share his TRN);
 * "@+<unique trn>..." for a type without a TRN. 0 when the pack names neither: then his type's line applies (MonsterLight), as his art falls
 * back on his type's. A unique's line never lights his type: MonsterLight doesn't read it. ``uniqueTrn`` is his TRN ("blf"), ``uniqueName``
 * the table's name ("Blightfire", made a slug as NameTrn does).
 */
int UniqueMonsterLight(std::string_view spritePath, std::string_view trnFile, std::string_view uniqueTrn, std::string_view uniqueName);

/**
 * The glow a monster gives off in the HD lights alone ("glow <who> <radius> <r> <g> <b> <intensity>" in hd.txt; e.g. a burning skeleton's
 * embers): a DynamicLight of that linear colour and peak intensity, ``radius`` tiles wide, that follows him. The game's lights, its light
 * radius and what the heroes see are left as they are. ``radius`` 0: no glow (a pack that names none: no monster glows).
 */
struct MonsterGlow {
	float radius = 0.0f;
	float r = 0.0f;
	float g = 0.0f;
	float b = 0.0f;
	float intensity = 0.0f;
};

/**
 * A monster type's glow, under the key of its own art only: "monsters/<sprite path>@<trn stem>" for a swap, "monsters/<sprite path>" for a
 * type without a TRN. Unlike MonsterLight a body's line doesn't reach its swaps: they are other monsters with art of their own.
 */
MonsterGlow TypeGlow(std::string_view spritePath, std::string_view trnFile);

/**
 * A unique monster's glow: his own key ("...+<unique trn>~<slug>") first, then his TRN's ("...+<unique trn>"; "@+<unique trn>" for a type
 * without a TRN), then his type's (TypeGlow), as his art falls back on his type's.
 */
MonsterGlow UniqueGlow(std::string_view spritePath, std::string_view trnFile, std::string_view uniqueTrn, std::string_view uniqueName);

/** The share of his glow a dying monster still gives off, ``progress`` (0..1) through his death animation: all at first, none at the end. */
constexpr float DyingGlow(float progress)
{
	const float left = progress <= 0.0f ? 1.0f : (progress >= 1.0f ? 0.0f : 1.0f - progress);
	return left * left * (3.0f - 2.0f * left);
}

/**
 * Remembers which file, group and frame each sprite of a freshly loaded CEL/CL2 file is. ``path`` may carry an extension. ``owner``: the start
 * of the data the game will free (ClxFreeHook, ForgetSprites), when the sprites are part of a larger buffer (a sheet read from several files,
 * a monster type's animations read together); by default the sprites' own data.
 */
void RegisterSprites(std::string_view path, ClxSpriteListOrSheet sprites, const void *owner = nullptr);
void RegisterSpriteList(std::string_view path, uint16_t group, ClxSpriteList list, const void *owner = nullptr);
/**
 * RegisterSprites for a monster type's sprites, drawn through its TRN ``trnFile`` (monstdat's, "" for none): its preload takes the art of
 * that palette swap alone (and of the unique monsters on top of it), not every swap the pack has for the sprite file.
 */
void RegisterMonsterSprites(std::string_view path, ClxSpriteListOrSheet sprites, const void *owner, std::string_view trnFile);

/**
 * The game frees the sprite data registered with ``owner``: forgets its sprites, and lets go of the HD images only they held (see "Memory" at
 * the top of this file). Owned CLX lists and sheets call it as they are freed (ClxFreeHook); other buffers (monster.cpp) call it themselves.
 */
void ForgetSprites(const void *owner);

/** Waits until the preloads in the background (see "Preloading" at the top of this file) are done. */
void WaitForPreloads();

/**
 * The game is played (true) or not: while it is, the main thread's draws of the game world don't load art, the Decoder does (see "Loading in
 * the background" at the top of this file).
 */
void DecodeInBackground(bool on);

/** Tests only: false keeps every row of an image, the clear ones too (to compare with the cropped rows; on by default, see "Preloading"). */
DVL_API_FOR_TEST void SetCropRowsForTest(bool on);

/** How many times a reference palette's grades were made (hd.cpp PaletteGrades): only for palettes on screen, again only when they change. */
DVL_API_FOR_TEST uint32_t PaletteGradesMadeForTest();

/** Tests only: the normal map of the loaded pack image ``file`` at HD pixel (``x``, ``y``) as kept (R, G, roughness); 0, 0, 0 for none. */
DVL_API_FOR_TEST std::array<uint8_t, 3> NormalAtForTest(std::string_view file, int x, int y);

/** What the Decoder did, and the draws that showed something else meanwhile (see "Loading in the background" at the top of this file). */
struct DecodeUse {
	uint32_t decoded = 0;            ///< images the Decoder loaded
	uint32_t pendingDraws = 0;       ///< draws that showed something else while their art loaded
	uint32_t framesWithout = 0;      ///< game views with any such draw
	uint32_t levelFrames = 0;        ///< game views of the level being played (since SetTileset)
	uint32_t levelFramesWithout = 0; ///< of them, with any such draw
	uint32_t levelLastWithout = 0;   ///< the last of those (1: its first view; 0: none)
};
DecodeUse Decoding();

/** What the HD images take (see "Memory" at the top of this file). */
struct MemoryUse {
	size_t bytes = 0;     ///< the loaded images' pixels (and free-silhouette reach) now
	size_t peak = 0;      ///< the most they took at once
	uint32_t images = 0;  ///< images loaded now
	uint32_t indexed = 0; ///< of those, kept as 8-bit indices
	uint32_t loads = 0;   ///< images loaded since the pack loaded (again after being let go included)
	uint32_t unloads = 0; ///< images let go since the pack loaded
};
MemoryUse Memory();
/** The same for the pack image ``file`` alone ("sprite/<path>/<group>.<frame>.png"): all 0 when it isn't loaded. */
MemoryUse Memory(std::string_view file);

/** Whether the pixels of the pack image ``file`` ("sprite/<path>/<group>.<frame>.png") are loaded now. */
bool Loaded(std::string_view file);

/**
 * ClxApplyTrans recolours sprites in place: the TRN NamedRecolour names is noted for the sprite, so its draws show the pack's art of that
 * colour variant ("@<swap>"). (The recoloured pixels themselves are never drawn while the pack has art.)
 */
void BeforeRecolour(ClxSprite sprite, const uint8_t *trn);
void AfterRecolour(ClxSprite sprite);

/** While it lives, names the TRN that ClxApplyTrans applies (a monster type's: "bluered"), for "@<swap>" art. */
class NamedRecolour {
public:
	explicit NamedRecolour(std::string_view name);
	~NamedRecolour();
};

/**
 * Names a TRN that sprites are drawn through (a unique monster's: "rcrn"), for "@<swap>+<name>" art, and with ``owner`` the one monster
 * whose TRN it is ("Bonesaw the Litch"), for that monster's own "@<swap>+<name>~<owner in lower case, with dashes>" art.
 */
void NameTrn(const uint8_t *trn, std::string_view name, std::string_view owner = {});

/**
 * Off-screen 8-bit buffers the game composes once and then copies to the screen (the control panel's BottomBuffer, the flask buffers): draws
 * into a registered buffer are tracked in a plane of its own, and Surface blits from it into the PalSurface carry that provenance along, so the
 * panel's art gets its HD image too. Blits from a buffer the layer does not track clear the provenance they cover. Forget a buffer before it is
 * freed.
 */
void TrackOffscreen(SDL_Surface *buffer);
void ForgetOffscreen(SDL_Surface *buffer);

/**
 * While it lives, the sprite draws are those of a dropped item with the cursor graphic ``cursorGraphic`` (Item::_iCurs): a frame looks for
 * the art of that item graphic ("sprite/<path>@c<NNN>/...", see the pack layout above) before the art its drop animation shares.
 */
class ItemGraphic {
public:
	explicit ItemGraphic(int cursorGraphic);
	/**
	 * An item drawn in the game world (``dropped``) or as an inventory picture. For a unique item whose own art may show, ``uniqueIndex``
	 * (its place in the unique item table, a cache key) and ``uniqueName`` (the table's English name): a frame looks for that unique's art
	 * ("@c<NNN>~<slug>") before all else. A pack without any of it costs nothing here. An inventory picture is the sprite's own frame, so
	 * only the unique's art is looked for then, not the item graphic's.
	 */
	ItemGraphic(int cursorGraphic, bool dropped, int uniqueIndex, std::string_view uniqueName);
	~ItemGraphic();
	ItemGraphic(const ItemGraphic &) = delete;
	ItemGraphic &operator=(const ItemGraphic &) = delete;
};

/** One item in a hero's hands: its item graphic (Item::_iCurs; -1: none), and for a unique whose own art may show its index and name. */
struct HeldPiece {
	int cursorGraphic = -1;
	int uniqueIndex = -1;
	std::string_view uniqueName;
};

/**
 * While it lives, the sprite draws are those of the hero ``who`` (any address that stays the hero's: its Player) holding ``weapon`` and
 * ``shield`` (either may be none; for a unique item whose own art may show, its index and name as for ItemGraphic): with a layer folder
 * ("layers <dir>" above), a hero frame ("sprite/plrgfx/...") is drawn composed of the body and a layer for each hand, else the weapon
 * set's art. The one-item constructor is a weapon alone (``cursorGraphic`` -1: nothing in the hands that has a layer).
 *
 * It also notes what the hero holds now: when that differs from what it held when last noted, every frame of the hero lets go of the
 * composed art it drew (see "Memory" at the top of this file), whether or not it is drawn again. A hero's sprite files are kept while it
 * swaps two items of one weapon class, so without this each frame would keep every item's art it ever drew until the file is freed.
 * Construct one (and let it go) where the hero's gear changes, too (CalcPlrInv). A pack without layers costs nothing here.
 */
class HeldItem {
public:
	HeldItem(const void *who, int cursorGraphic, int uniqueIndex = -1, std::string_view uniqueName = {});
	HeldItem(const void *who, HeldPiece weapon, HeldPiece shield);
	~HeldItem();
	HeldItem(const HeldItem &) = delete;
	HeldItem &operator=(const HeldItem &) = delete;
};

/** The frames of the hero ``who`` let go of the composed art they drew (as when it holds another item; see HeldItem). */
void LetGoOfHeldArt(const void *who);

/**
 * The art a hero holding ``weapon`` and ``shield`` (as for HeldItem) draws the frames of its animations ``sheets`` with (those the game loaded
 * for it), loaded ahead of their first draws (see "Loading in the background" at the top of this file): on the level loader's thread before
 * the loading screen ends, on the main thread by the Decoder. Which picture each frame draws is worked out as DrawSprite does (composed
 * art, else the set's).
 */
void PreloadHeroArt(HeldPiece weapon, HeldPiece shield, const std::vector<ClxSpriteSheet> &sheets);

/**
 * The art the hero ``who`` was last noted holding (HeldItem): a composed frame's layer keys per hand ("c057~doombringer,c057,_weapon/c083,_shield";
 * "-" for none), or nothing (the set's art).
 */
std::string HeldArt(const void *who);

/** The layer folder the pack loaded (render.json read): its keys and the sprite files (kits) they have layers for. */
struct HeldUse {
	uint32_t frames = 0;          ///< frames of the hero holding composed art now (all heroes)
	uint32_t layers = 0;          ///< keys of the layer folder ("layers <dir>"): items, and the sets' generic "_weapon" / "_shield"
	uint32_t layerKits = 0;       ///< their sprite files
	uint32_t composed = 0;        ///< hero frames composed of a body and layers so far (loaded again after being let go of included)
	uint32_t composedIndexed = 0; ///< of them, kept as 8-bit indices
};
HeldUse Held();

/**
 * Monster looks ("look" lines of hd.txt, see the top of this file). While it lives, the monster sprites drawn are those of the look the
 * item seed ``seed`` picks (each slot's key: LookPick of LookHash(seed, slot)); ``fixed`` (a unique) draws the type's own art as before.
 * The corpse form: the look noted for the corpse on that square of the level (NoteCorpseLook), else one picked from the square itself (a
 * corpse of a game loaded again: its weapon may change; nothing of it is saved). Main thread.
 */
class MonsterLook {
public:
	MonsterLook(uint32_t seed, bool fixed);
	MonsterLook(Point corpseTile, bool fixed);
	~MonsterLook();
	MonsterLook(const MonsterLook &) = delete;
	MonsterLook &operator=(const MonsterLook &) = delete;

private:
	bool active_ = false;
	bool prevOn_ = false;
	uint32_t prevSeed_ = 0;
};

/** The hash a look is picked by: the item seed ``seed`` and the slot's index, mixed (no random number is drawn). */
uint32_t LookHash(uint32_t seed, uint32_t slot);
/** The index of the key that ``hash`` picks from keys of the weights ``weights`` (each key's share: its weight over their sum). */
size_t LookPick(uint32_t hash, const std::vector<uint32_t> &weights);
/** The keys of the look of ``seed`` for the family ``family`` ("monsters/skelsd"), one per slot joined by "."; empty without a table. */
std::string LookOf(std::string_view family, uint32_t seed);
/** Whether the pack has any look table. */
bool HasLooks();

/**
 * Composes ahead the frames of ``sprites`` (a monster type's animation, registered) for the looks of the item seeds ``seeds`` (its monsters
 * on the level that are not uniques): their first draw then finds them made. Right away on its own threads (the level loader), or with
 * ``background`` on a thread of its own (a monster spawned during play: until it is done, a first draw composes what it needs itself).
 */
void PreloadLooks(ClxSpriteListOrSheet sprites, const std::vector<uint32_t> &seeds, bool background = false);
/** The same for one frame: a corpse's, of the look of the corpse on ``tile`` (see MonsterLook). */
void PreloadLook(ClxSprite sprite, Point tile);
/**
 * The level now loaded (``level``: its number, a set level's 1000 + its number): corpses are noted per level (kept while the game runs,
 * so a level visited again keeps its corpses' looks; ``newGame`` forgets them all). Frames composed ahead and never drawn are let go of.
 */
void SetLookLevel(int level, bool newGame);
/** A monster of the item seed ``seed`` (``fixed``: a unique) left its corpse on ``tile`` of the level now loaded. */
void NoteCorpseLook(Point tile, uint32_t seed, bool fixed);

/** What looks did so far (tests, MEMLOG). */
struct LookUse {
	uint32_t families = 0; ///< families with a look table
	uint32_t ahead = 0;    ///< frames composed ahead (PreloadLooks)
	uint32_t onDraw = 0;   ///< frames composed when first drawn (none composed ahead), or loaded again
	uint32_t taken = 0;    ///< frames composed ahead that a draw then took
	uint32_t waiting = 0;  ///< frames composed ahead, not drawn yet
	size_t waitingBytes = 0;
	uint32_t corpses = 0; ///< corpses noted on the level now loaded
};
LookUse Looks();

/** The 8-bit surface the game renders into (the one to track). */
void SetTarget(SDL_Surface *palSurface);

/**
 * Dumps the next presented frame as hd-<name>.png, low-<name>.png (and ids-<name>.png with DEVILUTIONX_HD_DUMP_IDS) into DEVILUTIONX_HD_DUMP,
 * whatever DEVILUTIONX_HD_DUMP_EVERY says (0 there turns the periodic dumps off). Does nothing without DEVILUTIONX_HD_DUMP.
 */
void RequestDump(std::string_view name);

/**
 * The game view is about to be drawn anew (DrawGame), or the screen was cleared: forgets the effect layers of the sprites drawn into the last
 * one. Until then they are composed into every presented frame, as the pixels of their sprites are.
 */
void NewScene();

/**
 * The game view ``out`` is about to be drawn anew: from now on, what drew its pixels before counts for nothing (a pixel in it not drawn again
 * shows its own colour). The game fills what it doesn't draw (unlit and unexplored tiles, the space outside the map) without the layer seeing
 * it, and those pixels mostly keep the very index (black) they held, so without this they kept showing art drawn there frames ago, and art kept
 * behind free silhouettes from frames ago.
 */
void ForgetView(const Surface &out);

/** The level tileset whose pillars DrawCell draws: "town", "hftown", "l1".."l6"; ``rows``: its pillars' rows of 32 pixels (for its props). */
void SetTileset(std::string_view name, int rows = 0);

/**
 * The palette indices ``first`` to ``last`` (none when first > last) are animated by the level (CycledColors): pixels whose art or drawn index
 * is one of them are graded pixel by pixel and left out of the grades of their draw and light level (see the top of this file).
 */
void SetCycledColors(uint8_t first, uint8_t last);

/**
 * The game's light tables (``size`` bytes from ``tables``): a sprite drawn through one of them is only lit, and takes one grade for the whole
 * draw; through any other TRN it is recoloured, and is graded locally (see the top of this file).
 */
void SetLightTables(const uint8_t *tables, size_t size);
/**
 * The colour of a lit town's light (its inside's fires and candles): 16 light levels x 3 channels, x 256 each (256 = unchanged), laid over
 * the grade of every pixel drawn through a light table (pillars by their level, sprites by their draw's table); nullptr = none (the default,
 * and every level without a lit inside).
 */
void SetLightTint(const uint16_t *tint);

/**
 * While it lives, the see-through draws begun (a pillar drawn half over what is behind it: the game's 50 % blend) show this much of their art
 * in the HD frame (1..255 of 255) instead of half: the smooth fade of a town interior's roof, whose 8-bit frame has the three steps alone.
 */
class BlendAlphaScope {
public:
	explicit BlendAlphaScope(uint8_t alpha);
	~BlendAlphaScope();
	BlendAlphaScope(const BlendAlphaScope &) = delete;
	BlendAlphaScope &operator=(const BlendAlphaScope &) = delete;

private:
	uint8_t prev_ = 0;
};

/**
 * The colours of the level being played (``palette``: its palette as loaded, before fades and gamma; ``levelType``: the dungeon type, 0 for
 * the town). Art whose reference palette is town.pal takes the level type's colours 1..127 (the pack's lN_1.pal, else ``palette``) as its
 * reference there: town.pal's are the town's own, unrelated colours.
 */
void SetLevelColours(const SDL_Color *palette, int levelType);

/**
 * Draws a CLX sprite of a stem the pack has art for from its HD art alone into ``out`` (the PalSurface or a tracked off-screen buffer): the
 * most specific art the pack has for the frame (a hero's composed frame, a unique item's or item graphic's own, a unique monster's, a
 * monster's look, the colour variant's, the frame's own), loaded now if it isn't (see "Art that is missing or still loading" at the top of
 * this file). ``drawTrn``: the draw's light table or TRN; ``lightmap``: per-pixel light; ``blended``: drawn half over what is there. True when
 * handled (a frame without art stops the game: MissingArt); false for an untracked temporary surface or a CLX the game made at run time
 * (SurfaceToClx): the caller draws those as the game does.
 */
bool DrawSprite(const Surface &out, Point position, ClxSprite clx, const uint8_t *drawTrn = nullptr,
    const Lightmap *lightmap = nullptr, bool blended = false);

/** Called with the message instead of app_fatal when art is missing (see "Art that is missing" at the top of this file); tests only. */
using MissingArtHandler = void (*)(const std::string &message);
void SetMissingArtHandler(MissingArtHandler handler);

/** Allocates a draw serial for a runtime-synthesized UI CLX draw (SurfaceToClx) so it occludes earlier fx/ overlays. */
uint32_t NextUiSerial();

/** Marks ``n`` opaque UI pixels written at ``dst`` on PalSurface with ``serial`` so earlier fx/ overlays do not bleed through. */
void MarkUi(const uint8_t *dst, unsigned n, uint32_t serial);

/**
 * The HD-alpha outline of an ARGB8888 picture (``w`` x ``h``, row by row) at ``scale`` HD pixels per original pixel: the alpha (0-255) of the
 * outline at each pixel of the picture padded by ``scale`` pixels on every side ((w + 2 scale) x (h + 2 scale), row by row).
 * The outline is ``scale`` pixels wide round the figure's outer silhouette and drawn only outside the figure, never into it. With
 * ``skipShadow`` (world sprites, whose baked ground shadow is opaque pure black, as are their darkest tones):
 * - art whose shadow is marked (``shadowAlpha`` = ShadowMarkAlpha, see "Marked shadows" above): the pixels of exactly that alpha are the
 *   ground shadow, every other opaque pixel is the figure, pure black included;
 * - otherwise (art from before the mark) pure-black pixels within 4 scale of the coloured figure's closing are the figure's (dark armour,
 *   ink, crevice shading), the others its ground shadow, which the outline goes over but not round;
 * - gaps in the figure narrower than about 4 scale (between an arm and the body, notches) are bridged: no outline in them;
 * - a hole enclosed by the figure is outlined like the outside only when it is (8 scale)^2 pixels or larger; smaller ones are left alone.
 * Without ``skipShadow`` (font glyphs) every transparent pixel is outside and gets the outline.
 */
/** The alpha of a marked baked shadow's pixels (pure black): see "Marked shadows" above. */
constexpr uint8_t ShadowMarkAlpha = 254;

std::vector<uint8_t> OutlineMask(const uint32_t *argb, int w, int h, int scale, bool skipShadow, uint8_t shadowAlpha = 0);

/**
 * While it lives, a sprite drawn into ``out`` with ``enabled`` true gets its outline (palette index ``color``) from the HD
 * sprite's alpha channel instead of the 1x ClxDrawOutline ring (when the sprite has HD art on the tracked surface with free
 * silhouettes). With ``skipShadow`` true (ClxDrawOutlineSkipColorZero), pure-black baked shadow pixels are excluded from the
 * outline mask. ``drawTrn`` is the unique monster's TRN if any, for "@swap+unique" art lookup.
 */
class OutlineScope {
public:
	OutlineScope(const Surface &out, ClxSprite clx, bool enabled, uint8_t color = 0, bool skipShadow = false, const uint8_t *drawTrn = nullptr);
	~OutlineScope();

	[[nodiscard]] bool active() const { return active_; }
	void finish();

	OutlineScope(const OutlineScope &) = delete;
	OutlineScope &operator=(const OutlineScope &) = delete;

private:
	bool active_ = false;
	uint8_t prev_ = 0;
	uint8_t prevColor_ = 0;
};

/**
 * The pack file of a pillar's art for one dungeon position (``tile``, dPiece coordinates), when hd.txt asks for art by position:
 * "tile/<tileset>/<pillar>@<x mod period>-<y mod period>.png" for ``period`` > 0 (a texture that repeats every ``period`` squares), else
 * "tile/<tileset>/<pillar>@h<k>.png" with k one of ``hashes`` picked from the position; empty when neither (or for no position).
 */
std::string TileVariantFile(std::string_view tileset, uint16_t pillar, Point tile, int period, int hashes);

/**
 * Tracks the pixels of one pillar: ``bottomLeft`` is the bottom-left pixel of its lowest pieces, ``tile`` the dungeon position it is drawn
 * at. Its art is the pack's art for that position when there is some (see TileVariantFile), else the pillar's own.
 */
class PillarScope {
public:
	PillarScope(const Surface &out, Point bottomLeft, uint16_t pillar, int rows, Point tile = { -1, -1 });
	~PillarScope();
};

/**
 * Draws a dungeon tile piece (``tile``, ``height`` rows, ``maskType``) of the pillar the active PillarScope draws from its HD art alone, lit by
 * ``lightmap``: the piece's own shape (the 1997 tile types and masks) is filled with the art where it is opaque. True when handled: a pillar
 * without art stops the game (see "Art that is missing" at the top of this file). False for a surface other than the PalSurface: the caller
 * draws the piece as the game does.
 */
bool DrawTile(const Surface &out, const Lightmap &lightmap, Point position, TileType tile, int height, MaskType maskType);

/** A prop ("prop/...", see "Props" at the top of this file): where it is drawn, relative to its pillar. */
struct Prop {
	std::string file;
	int dx = 0, dy = 0, w = 0, h = 0; ///< the rectangle its picture covers, original pixels from the top-left of its pillar's picture
	int footX = 0, footY = 0;         ///< the point it stands on, the same way
	Displacement foot;                ///< the square under that point, from the pillar's own square (dPiece coordinates)
	bool keep = false;                ///< the pillar is drawn as well
};

/** Reads "hdprop" text (see "Props" at the top of this file) for a pillar of ``rows`` rows. False when it doesn't say where the prop goes. */
bool ParseProp(std::string_view text, int rows, Prop &prop);

/** The square under the point (``x``, ``y``) of a pillar's picture of ``rows`` rows, from the pillar's own square. */
Displacement SquareUnder(int x, int y, int rows);

/** Whether the tileset in use has props, or pillars whose pieces it leaves to props: without, nothing below is ever needed. */
bool HasProps();

/** Whether the pillar ``pillar`` of the tileset in use is drawn as its floor diamond alone, what stands on it left to props. */
bool PropFloorOnly(uint16_t pillar);

/** The squares, from their pillars, that the props of the tileset in use stand on (Prop::foot, each once). */
const std::vector<Displacement> &PropFeet();

/**
 * The prop of the pillar ``pillar`` drawn at the dungeon position ``tile`` (its art for that position first) when it stands on the square
 * ``foot`` from it; null when there is none, or it stands elsewhere.
 */
const Prop *PropAt(uint16_t pillar, Point tile, Displacement foot);

/**
 * Draws the prop ``prop`` of the pillar whose picture's top-left is ``pillarTopLeft`` (in ``out``) into ``out``, and its HD art: its pixels
 * through the light table of ``levels[i]`` (light level of its picture's column i; ``lightTables``: ``numLevels`` tables of 256 one after
 * the other), half over what is behind them through ``blend`` (paletteTransparencyLookup) unless it is null.
 */
void DrawProp(const Surface &out, const Prop &prop, Point pillarTopLeft, const uint8_t *levels, const uint8_t *lightTables, int numLevels,
    const uint8_t (*blend)[256] = nullptr);

/**
 * Draws a world-space 3D shelf sprite (e.g. "sprite/shelf/c057.png") with its companion 3D normal map ("normal/sprite/shelf/c057.png"),
 * anchored with its bottom-center at ``anchor`` (in ``out`` coordinates), lit by ``lightLevel`` and the interior's dynamic lights,
 * and optionally outlined with an HD-alpha silhouette outline in ``outlineColor``.
 * Writes the drawn 1x bounding box (in ``out`` coordinates) to ``outBounds`` and returns true if the sprite exists in the pack.
 */
bool DrawShelfSprite(const Surface &out, std::string_view packPath, Point anchor, int lightLevel,
    const uint8_t *lightTables, int numLevels, bool outline, uint8_t outlineColor, Rectangle &outBounds);

/**
 * While it lives (inside the pillar's PillarScope), the pillar drawn at ``bottomLeft`` is drawn as its floor diamond alone (PropFloorOnly):
 * what its pieces draw outside the diamond in its bottom 32 rows is put back as it was, its HD art included; and the part of the diamond
 * its own pieces leave undrawn (the 1997 art had other pillars' pieces cover it, which are props' now) is drawn from its HD art, through
 * ``tbl`` (its light table), as its pieces would be.
 */
class FloorOnlyScope {
public:
	FloorOnlyScope(const Surface &out, Point bottomLeft, const uint8_t *tbl = nullptr);
	~FloorOnlyScope();
	FloorOnlyScope(const FloorOnlyScope &) = delete;
	FloorOnlyScope &operator=(const FloorOnlyScope &) = delete;

private:
	const Surface &out_;
	int x0_, y0_;
	const uint8_t *tbl_;
	uint32_t image_, serial_;
	int16_t left_, top_;
	std::vector<uint8_t> idx_;
	std::vector<PixelProvenance> prov_;
};

/** Whether the pixel (``x``, ``k`` rows up from the bottom row) of a pillar's bottom 32 rows is inside its floor diamond (x 0..63). */
bool InFloorDiamond(int x, int k);

/** While it lives, the pillar draw in progress is a floor tile's foliage (see TrackUnder). */
class FoliageScope {
public:
	FoliageScope() { TrackUnder = 1; }
	~FoliageScope() { TrackUnder = 0; }
	FoliageScope(const FoliageScope &) = delete;
	FoliageScope &operator=(const FoliageScope &) = delete;
};

/** While it lives, draws are tagged as floor-pass ground pixels (eligible to receive Tier 1 projected shadows). */
class FloorPassScope {
public:
	FloorPassScope() { TrackFloor = 1; }
	~FloorPassScope() { TrackFloor = 0; }
	FloorPassScope(const FloorPassScope &) = delete;
	FloorPassScope &operator=(const FloorPassScope &) = delete;
};

/** Flags for DynamicLight::flags. */
constexpr uint8_t LightFlagWallShadow = 1 << 0;   ///< Tier 2 2D DDA wall/pillar occlusion & shadows
constexpr uint8_t LightFlagSpriteShadow = 1 << 1; ///< Tier 1 projected 2D sprite ground shadows
constexpr uint8_t LightFlagFlicker = 1 << 2;      ///< Subtle organic flicker
constexpr uint8_t LightFlagStatic = 1 << 3;       ///< Static world light (caches Tier 2 DDA visibility across frames)

/** One dynamic colored light source in Diablo world tile coordinates (tx, ty, z). */
struct DynamicLight {
	float wx = 0.0f;     ///< World X in tile units (sub-tile accurate)
	float wy = 0.0f;     ///< World Y in tile units (sub-tile accurate)
	float wz = 1.0f;     ///< Height in tile units (+Z up)
	float radius = 5.0f; ///< Falloff radius in tile units
	float r = 1.0f;      ///< Linear RGB tint
	float g = 1.0f;
	float b = 1.0f;
	float intensity = 1.0f; ///< Peak brightness multiplier
	uint8_t flags = LightFlagWallShadow | LightFlagSpriteShadow;
	uint32_t id = 0; ///< Stable key for Tier 2 static caching and deterministic flicker
};

/**
 * The PalSurface row of the floor point a world sprite whose 1997 frame's bottom row is ``bottomRow`` (the y ClxDraw takes) stands on: the
 * centre of its tile's floor diamond, half a tile (16 rows) above the bottom of the frame, where the frame's art box ("hdbox") may reach.
 */
constexpr int SpriteFootRow(int bottomRow)
{
	return bottomRow + 1 - 16;
}

/**
 * The PalSurface row the dynamic lights stand the HD art drawn at pixel (``x``, ``y``) on, as the frame drawn so far has it: its draw's floor
 * point (SpriteFootRow; a prop's "foot"). -1 where no world sprite or prop drew the pixel.
 */
int LightFootRowAt(int x, int y);

/**
 * Records the current frame's isometric camera mapping (DrawGame): ``firstTile`` at screen ``offset``. ``isTown``: a town in daylight, which
 * the dynamic lights never light (a town lit as a dungeon, with a lit inside, passes false and its lit squares: SetDynamicLightRegion).
 */
void SetViewTransform(Point firstTile, Displacement offset, bool isTown, uint32_t frameTick);

/** Uploads the dungeon's light-blocking tile grid (width x height, non-zero = blocks light) for Tier 2 2D DDA occlusion. */
void SetOcclusionGrid(const uint8_t *solidGrid, int width, int height);

/** Uploads the dungeon's dLight visibility grid (width x height, 0 = bright .. 15 = pitch black) for smooth bilinear fog-of-war envelope. */
void SetDungeonLightGrid(const uint8_t *dLightGrid, int width, int height);

/** Uploads the active dynamic colored lights for the current frame. */
void SetDynamicLights(const DynamicLight *lights, size_t count);

/**
 * The squares the dynamic lights light this frame (width x height, as SetDungeonLightGrid; non-zero = lit by them), or nullptr: every square
 * (a dungeon). A town in daylight with a lit inside (a tavern lit by its fire and candles) passes the inside's squares while the local view
 * has its roof off: the HD art standing on them (pillars by their own square, figures and objects by the square they stand on, floor pixels
 * by their own) is lit through its normal maps as in a dungeon, and what the game draws unlit there other than a figure (a fire's flames)
 * stays as drawn; elsewhere the art is graded by the game's light as before.
 */
void SetDynamicLightRegion(const uint8_t *squares, int width, int height);

/**
 * While it lives, the next tracked HD sprite draw records itself as a Tier 1 projected ground-shadow caster
 * anchored at world tile position (``footWx``, ``footWy``) and 1x screen pixel (``footSx``, ``footSy``).
 */
class ShadowCasterScope {
public:
	ShadowCasterScope(float footWx, float footWy, int footSx, int footSy);
	~ShadowCasterScope();
	ShadowCasterScope(const ShadowCasterScope &) = delete;
	ShadowCasterScope &operator=(const ShadowCasterScope &) = delete;

private:
	bool active_ = false;
};

/** The colour of a light in linear RGB. The missiles' lights and the casts' lights share them (GatherHdDynamicLighting, CastLight). */
struct LightColour {
	float r = 1.0f;
	float g = 1.0f;
	float b = 1.0f;
};
constexpr LightColour FireLightColour { 1.00f, 0.38f, 0.08f };      ///< Firebolt, Fireball, Fire Wall, ...
constexpr LightColour LightningLightColour { 0.32f, 0.68f, 1.00f }; ///< Lightning, Chain Lightning, Charged Bolt, Nova, ...
constexpr LightColour HolyLightColour { 1.00f, 0.94f, 0.68f };      ///< Holy Bolt, Healing, Heal Other, Resurrect
/** The casts of other magic (qm): the violet of their cast effect's glow (hd-live/fx/plrgfx/<class>/<set>/<set>qm, hue 264 degrees, sampled 12-10). */
constexpr LightColour MagicCastLightColour { 0.37f, 0.14f, 1.00f };

/** The cast animation a hero plays: its spell's magic type picks it (qm: magic, fm: fire, lm: lightning). */
enum class CastKind : uint8_t {
	Magic,
	Fire,
	Lightning,
};

/**
 * How strongly a cast glows ``progress`` (0..1) through its animation: none at its start, full at ``release`` (the share of the animation
 * at which the spell leaves the hands), none again at its end, eased in between, so that the light ramps up and down and never pops.
 */
float CastEnvelope(float progress, float release);

/**
 * The light a cast throws on the scene around a caster standing at (``wx``, ``wy``): a point light in its spell's colour, ``envelope``
 * (CastEnvelope) of its full strength. It lights tiles, props, monsters and objects by their normals as any other light does; its caster's
 * own pixels it leaves to the caster's glow (CastGlowOf). ``id`` keys it (and the glow that goes with it).
 */
DynamicLight CastLight(CastKind kind, float envelope, float wx, float wy, uint32_t id);

/**
 * A cast's glow on its caster: added to the ambient light of every pixel of the caster's draws, whatever way the pixel's normal faces, so
 * the whole figure brightens evenly in its spell's colour. ``lightId`` is the id of the cast's own light (CastLight), which the caster's
 * pixels then don't take as well.
 */
struct CastGlow {
	float r = 0.0f;
	float g = 0.0f;
	float b = 0.0f;
	uint32_t lightId = 0;
};

/** The glow of a cast of ``kind`` on its caster, ``envelope`` (CastEnvelope) of its full strength; its light is the one keyed ``lightId``. */
CastGlow CastGlowOf(CastKind kind, float envelope, uint32_t lightId);

/**
 * While it lives, the HD figure art drawn (a hero's body and the layers of what it holds) is its caster's: lit by ``glow`` (CastGlow) on top
 * of the dynamic lights. A glow of no colour does nothing. Cosmetic only: nothing of the game's state is read back from it.
 */
class CastGlowScope {
public:
	explicit CastGlowScope(const CastGlow &glow);
	~CastGlowScope();
	CastGlowScope(const CastGlowScope &) = delete;
	CastGlowScope &operator=(const CastGlowScope &) = delete;

private:
	bool active_ = false;
};

/** Decoded world-space surface normal (Nx, Ny, Nz) and roughness in [0, 1]. */
struct DecodedNormal {
	float nx = 0.0f;
	float ny = 0.0f;
	float nz = 1.0f;
	float roughness = 0.88f;
};

/** Decodes packed linear RGBA normal+roughness bytes (R=enc(Nx), G=enc(Ny), B=roughness) with hemisphere Nz reconstruction. */
DecodedNormal DecodeNormalRoughness(uint8_t r, uint8_t g, uint8_t b);

/** 2D Amanatides-Woo DDA visibility test between (x0, y0) and (x1, y1) through ``solidGrid`` (width x height); returns 1.0f if clear, 0.0f if blocked. */
float TraceWallVisibilityDDA(const uint8_t *solidGrid, int width, int height, float x0, float y0, float x1, float y1);

/** Computes 2D ground-plane shadow projection offset (dsx, dsy) in 1x pixels for a sprite pixel at height ``h`` tiles above foot (fx, fy). */
void ProjectShadowPoint(float fx, float fy, float lx, float ly, float lz, float h, float &dsx, float &dsy);

/** Evaluates normal-mapped ambient + wrapped Lambert diffuse + metallic Blinn-Phong specular + Reinhard tone map for one pixel (returns 0xFFRRGGBB). */
uint32_t ShadeNormalPixel(uint8_t albedoR, uint8_t albedoG, uint8_t albedoB, const DecodedNormal &nrm,
    float px, float py, float pz, float dLightVal, const DynamicLight *lights, const float *visibilities, size_t lightCount);

/**
 * Draws an RGBA PNG from the active HD pack (loose file or .hdpk archive) into ``dest`` (in ``out``'s coordinates),
 * compositing crisply at native HD resolution during Present(). Cached by ``packPath``; returns false if HD is off or
 * the image is not found in the pack.
 */
bool DrawPackIcon(const Surface &out, std::string_view packPath, Rectangle dest);

/** How DrawPackImage composes a picture. */
struct PackImageOptions {
	/** Multiplies the picture's colour, 256 = as it is (a menu dims the pictures that do not have the focus). */
	uint16_t brightness = 256;
	/**
	 * Composed only where the PalSurface pixel under it is the index ``key``: whatever the menu draws into the 8-bit frame over the picture's
	 * rectangle in another colour (text, a frame, the cursor) stays on top of it. The menu clears the rectangle to ``key`` first.
	 */
	bool behind = false;
	uint8_t key = 0;
};

/**
 * DrawPackIcon for large menu pictures (the hero select panels, "ui/heroselect/<class>.png"): the picture is resampled once to the size it
 * is shown at (``dest`` x the pack's scale) and kept beside it, so each frame composes one source pixel per HD pixel. Loaded on the first
 * draw (or HasPackImage) and kept until ForgetPackImages.
 */
bool DrawPackImage(const Surface &out, std::string_view packPath, Rectangle dest, const PackImageOptions &options);

/** Whether the shown pack has the picture ``packPath`` (loads it, as the first DrawPackImage would). False while HD art is off. */
bool HasPackImage(std::string_view packPath);

/** Lets go of the pack pictures whose path starts with ``prefix`` and of their resampled copies (a menu leaving its screen); how many. */
size_t ForgetPackImages(std::string_view prefix);

/** How many pack pictures (resampled copies included) under ``prefix`` are loaded now. */
size_t PackImagesLoaded(std::string_view prefix);

/** An ARGB8888 picture. */
struct PackIconPixels {
	int w = 0;
	int h = 0;
	std::vector<uint32_t> px;
};

/** ``src`` resampled to ``dstW`` x ``dstH``: each pixel the premultiplied mean of the source pixels it covers (DrawPackImage). */
PackIconPixels ResamplePackPicture(const PackIconPixels &src, int dstW, int dstH);

/**
 * Composes the HD frame from ``palSurface`` and draws it with ``renderer`` (when not null).
 * Returns false when the HD layer is off, so the caller presents as usual.
 * ``dumpStep``: DEVILUTIONX_HD_DUMP names its frames by this (every DUMP_EVERY steps) instead of by the count of presents. The number of presents
 * per game tick differs from run to run, so only a number tied to the game itself (the demo's tick) lets frames of two builds be compared.
 */
bool Present(SDL_Renderer *renderer, SDL_Surface *palSurface, int dumpStep = -1);

/** After the frame was presented: the frame timers' line (DEVILUTIONX_PERF_LOG, hd_perf.hpp). */
void PerfEndFrame();

/**
 * Finishes the frame still being composed (pipelining: with a renderer, Present hands each frame to a thread of its own, which
 * composes it while the game draws the next, and shows it at the next present): waits for it, writes its dumps and lets go of its texture
 * without showing it. Call before the renderer goes away.
 */
void Flush();

/**
 * Stops the work the HD layer does in the background (images decoded ahead, sprites preloaded, monster looks composed ahead: workers that
 * load PNGs through SDL and fill the layer's tables) and waits for what is running, so that none of it outlives what it uses. Call before
 * SDL quits and before the process exits (its static objects go then). Another Init starts over.
 */
void Shutdown();

} // namespace devilution::hd
