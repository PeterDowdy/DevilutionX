#include "engine/render/hd.hpp"

#include <algorithm> // (CastEnvelope and its kin are built without the HD layer too)

#ifdef DEVILUTIONX_HD_LAYER

#include <array>
#include <atomic>
#include <barrier>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef USE_SDL3
#include <SDL3/SDL.h>
#else
#include <SDL.h>
#endif

#if defined(__GLIBC__)
#include <malloc.h>
#endif

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

#include "appfat.h"
#include "engine/render/dun_render.hpp"
#include "engine/render/hd_archive.hpp"
#include "engine/render/hd_perf.hpp"
#include "engine/render/hd_sysmem.hpp"
#include "engine/render/light_render.hpp"
#include "levels/dun_tile.hpp"
#include "utils/file_util.h"
#include "utils/log.hpp"
#include "utils/palette_blending.hpp"
#include "utils/png.h"

namespace devilution::hd {

PixelProvenance *TrackPlane = nullptr;
const uint8_t *TrackBase = nullptr;
size_t TrackBaseSize = 0;
uint32_t TrackImage = 0;
int16_t TrackLeft = 0;
int16_t TrackTop = 0;
uint8_t TrackFree = 0;
uint32_t TrackSerial = 0;
uint8_t TrackUnder = 0;
uint8_t TrackShade = 0;
uint8_t TrackOutline = 0;            ///< 0 none, 1 HD-alpha outline active (OutlineScope)
uint8_t TrackOutlineColor = 0;       ///< palette index of the HD-alpha outline colour (OutlineScope)
bool TrackOutlineSkipShadow = false; ///< exclude pure-black baked shadow pixels from outline mask
uint8_t TrackFloor = 0;              ///< 1 while DrawFloor draws ground floor tiles (FloorPassScope)

namespace {

#if !defined(USE_SDL1) && !defined(USE_SDL3)
constexpr bool Supported = true;
#else
constexpr bool Supported = false;
#endif

struct HdImage {
	int w = 0; ///< HD size
	int h = 0;
	int loW = 0; ///< the original's size, which the HD art covers
	int loH = 0;
	std::vector<uint32_t> px;      ///< 0xAARRGGBB, for art of more than 256 colours (empty otherwise: see idx)
	std::vector<uint8_t> idx;      ///< art of 256 colours or fewer: per pixel, where its colour is in ``colours`` (StorePixels; read with Pixel)
	std::vector<uint32_t> colours; ///< 0xAARRGGBB
	int storedTop = 0;             ///< the HD rows ``px`` / ``idx`` hold: storedTop .. storedTop + storedRows; every other row is clear (CropRows)
	int storedRows = 0;
	bool cropped = false;         ///< storedTop, storedRows aren't 0, h
	std::array<uint8_t, 768> ref; ///< the palette the art was authored against
	bool hasRef = false;
	bool townRef = false;              ///< ``ref`` is town.pal: in a dungeon its level colours (1..127) are the level's own (RefOf)
	uint32_t palette = 0;              ///< which reference palette (PaletteKeys): pillars are graded by light level and palette
	bool world = false;                ///< art of the game world (monsters, heroes, towners, items, objects, missiles, levels), not of the panels and menus
	bool figure = false;               ///< a monster's, hero's or towner's art (OverEarlierFigure)
	bool monster = false;              ///< a monster's art (MinBright)
	bool font = false;                 ///< a font glyph's art ("sprite/fonts/"): graded per draw even through a text-colour TRN
	bool isTile = false;               ///< a dungeon tile/pillar ("tile/...")
	bool isProp = false;               ///< a 3D prop ("prop/...")
	bool levelArt = false;             ///< a level's own sprite drawn as part of its walls (an arch, a door: "sprite/levels/...", not a patron)
	bool hasShadow2 = false;           ///< PNG tEXt "hdextras" contains "shadow2" (baked ground ellipse beneath feet)
	std::vector<uint8_t> normalRgb;    ///< optional companion normal+roughness map (storedRows*w*3 RGB: R=enc(Nx), G=enc(Ny), B=roughness; 0,0,0 = mask 0)
	std::vector<uint8_t> laidNormal;   ///< a composed frame's normal map as ComposeLayers laid it (w*h RGBA), until LoadNormalMap keeps it as normalRgb
	std::vector<uint8_t> normalKinds;  ///< a pillar's: per Scale x Scale block of its normal map, the share of its pixels that face up (0..250), 255 none with a
	                                   ///< normal
	std::vector<uint8_t> normalRaised; ///< a pillar's: per block, 1 when an upright face of the pillar stands below it, off its floor diamond (a raised top)
	std::vector<uint8_t> cycle;        ///< optional companion cycle map (storedRows*w: per HD pixel the palette index it cycles as, 0 none; LoadCycleMap)
	std::vector<uint8_t> reach;        ///< per original pixel: the art is opaque somewhere in its block (free silhouettes; made when first needed)
	std::vector<uint8_t> artSource;    ///< per original pixel: nearest reference-palette index of the HD art's block (for colour cycling)
	std::vector<uint8_t> outlineAlpha; ///< HD-alpha outline mask, (w + 2*Scale) x (h + 2*Scale), lazily built on first outlined draw
	std::vector<uint8_t> outlineReach; ///< per original pixel in [-1, loW] x [-1, loH]: the art (reach) or outlineAlpha is in its block
	std::vector<uint32_t> lumaHist;    ///< its opaque pixels' channels, 256 bins (LumaHistogram; made the first time a draw is graded by it)
	std::vector<uint32_t> artHist;     ///< how many original pixels have each art index (ArtIndexHistogram; made for a recoloured draw)
	bool outlineSkipShadow = false;    ///< whether outlineAlpha excluded pure-black baked shadow pixels
	bool shadowMarked = false;         ///< its baked shadow is marked (MarkedShadow): drawn opaque, told apart by shadowIndex / shadowMask
	int16_t shadowIndex = -1;          ///< marked indexed art: the entry of ``colours`` the shadow's pixels use (now opaque black)
	std::vector<uint8_t> shadowMask;   ///< marked art of more than 256 colours: per pixel, 1 where it is the shadow (now opaque black)
	uint32_t fx = 0;                   ///< a sprite frame's effect layer ("fx/..."), an image of its own; looked up when the frame is first drawn into the game view
	bool fxLooked = false;
	int fxDx = 0; ///< an effect layer: where its rectangle (loW x loH original pixels) starts, relative to its sprite's top-left
	int fxDy = 0;
	bool boxed = false; ///< a sprite frame whose art covers more than the sprite ("hdbox"): loW x loH is then the art's rectangle
	int boxDx = 0;      ///< where that rectangle starts, relative to the sprite's top-left
	int boxDy = 0;
	int spriteW = 0; ///< the sprite's own size (loW x loH before a box): composed art ("layered/...") is laid out over it again when reloaded
	int spriteH = 0;
	std::string file;       ///< the pack file the picture was loaded from: a palette swap's art finds its own effect layer by it (FxOf)
	bool resident = false;  ///< its pixels are loaded: ImageId loads them, Collect lets go of them (the rest stays, so the id stays the file's)
	bool pending = false;   ///< in PendingRelease
	bool queued = false;    ///< asked of the Decoder and not loaded yet (QueueDecode)
	bool failed = false;    ///< the Decoder couldn't load it: drawn as art without HD until a pack is loaded again
	uint32_t refs = 0;      ///< what holds it: registered sprite frames that drew it (SpriteEntry::images), the tileset (TileHeld), the art whose effect layer it is
	uint32_t lastUse = 0;   ///< UseClock when it was last drawn
	bool untouched = false; ///< preloaded and not drawn since: the budget may let go of it however recently it was loaded (Collect)
	uint32_t letGoView = 0; ///< ViewClock and UseClock when the last holder let go of it (Collect waits a little: GraceViews)
	uint32_t letGoPresent = 0;
	size_t bytes = 0; ///< what its pixels and reach take (ResidentBytes)
};

struct SpriteEntry {
	std::string stem;  ///< "sprite/<path>"
	std::string frame; ///< "/<group>.<frame>.png"
	uint32_t check = 0;
	int w = 0; ///< the sprite's size: what its art covers (unless boxed)
	int h = 0;
	std::string recolour; ///< the named TRN ClxApplyTrans applied ("bluered"), if any
	bool swapArt = false; ///< the pack has this frame's "@<recolour>" art, which already shows it
	bool pending = false; ///< between BeforeRecolour and AfterRecolour
	bool clxBoundsReady = false;
	int16_t clxMinX = 0, clxMaxX = -1, clxMinY = 0, clxMaxY = -1; ///< cached CLX opaque bbox for non-world 6px clip
	mutable const void *uniqueFor = nullptr;                      ///< the last unique item's art (UniqueItemArt) looked for, and what it found (ItemGraphic scopes)
	mutable uint32_t uniqueGeneration = 0;
	mutable uint32_t uniqueImage = 0;
	const void *owner = nullptr;   ///< the data the game frees the sprite with (RegisterSpriteList, ForgetSprites)
	std::vector<uint32_t> images;  ///< the images its draws used, which it holds (HdImage::refs)
	const void *heldFor = nullptr; ///< the held item (HeldChoice) last looked for while a HeldItem lived, for the hero heldWho
	const void *heldWho = nullptr;
	uint32_t heldGeneration = 0;
	uint32_t heldImage = 0; ///< that item's held art for this frame (0: none), which it holds until the hero holds another (LetGoOfHeld)

	/** The pack file of this frame in a swap ("bluered", "bluered+rcrn", "+eth", "+general~moonbender"), or itself for none. */
	[[nodiscard]] std::string Key(std::string_view swap) const
	{
		return swap.empty() ? stem + frame : stem + "@" + std::string(swap) + frame;
	}
};

struct NamedTrn {
	std::string name;
	std::string own; ///< the name with its one monster's after a "~" ("general~moonbender"); empty when the TRN was named without one
	uint32_t check;
};

bool Active = false;
std::string PackDir;                        ///< DEVILUTIONX_HD_PACK: a folder, or one archive (OpenPack)
uint32_t PackGeneration = 0;                ///< moves on with each pack loaded (Init)
MissingArtHandler MissingArtHook = nullptr; ///< SetMissingArtHandler (tests); null: app_fatal
bool LooseFiles = true;                     ///< the pack is a folder: its loose files are read, and win over its archives
/** The pack's archives (*.hdpk in its folder, in name order, or the one it is): a later one's entries replace an earlier one's. */
std::vector<std::unique_ptr<Archive>> Archives;
std::string ArchivesOf; ///< the pack the archives were opened for (OpenPack keeps them while they are unchanged)
int Scale = 4;
std::unordered_map<std::string, std::string> Manifest; ///< image file -> palette file
using ManifestEntry = std::pair<const std::string, std::string>;
/** The manifest's entries in name order (Init), for the files under a path (ForManifestPrefix) without going through all of them. */
std::vector<const ManifestEntry *> ManifestOrder;

/** Calls ``f`` with each entry of the manifest whose file starts with ``prefix``, in name order. */
template <typename F>
void ForManifestPrefix(std::string_view prefix, const F &f)
{
	auto it = std::lower_bound(ManifestOrder.begin(), ManifestOrder.end(), prefix,
	    [](const ManifestEntry *e, std::string_view p) { return std::string_view(e->first) < p; });
	for (; it != ManifestOrder.end() && std::string_view((*it)->first).substr(0, prefix.size()) == prefix; ++it)
		f(**it);
}
/** "monsters/<path>[@<trn>][+<unique trn>[~<slug>]]" -> glow ("glow" lines of hd.txt) */
std::unordered_map<std::string, MonsterGlow> MonsterGlows;
std::unordered_map<std::string, int> MonsterLights; ///< "monsters/<path>[@<trn>]" -> light radius ("light" lines of hd.txt)
std::vector<HdImage> Images(1);                     ///< id 0: none; reserved for the whole manifest when the pack loads, so it never
                                                    ///< reallocates while Compose reads it (the level loader thread adds images)
/**
 * The main and the level loader thread look up, add and load images, register, recolour and forget sprites: Images (but the pixels of the
 * images the PalSurface shows, which only the main thread composes, draws into and lets go of: Collect), ImageIds, Sprites, Owners, TrnNames,
 * TileHeld and PendingRelease are used under it.
 */
std::mutex ImagesMutex;
std::unordered_map<std::string, uint32_t> ImageIds; ///< image file -> id (0: no image)
/** Waits until the frame being composed on the pipeline's thread is composed (main thread; see Pipeline). */
void WaitForCompose();
std::unordered_map<const uint8_t *, SpriteEntry> Sprites;
std::unordered_map<const void *, std::vector<const uint8_t *>> Owners; ///< RegisterSpriteList's owner -> its sprites with art (ForgetSprites)
/** A sprite loaded from a game file whose stem the pack has no art for at all: drawing it stops the game (MissingArt). */
struct BareSprite {
	std::string stem;
	std::string frame;
	uint32_t check = 0;
	const void *owner = nullptr;
};
std::unordered_map<const uint8_t *, BareSprite> BareSprites;               ///< by pixel data, as Sprites
std::unordered_map<const void *, std::vector<const uint8_t *>> BareOwners; ///< RegisterSpriteList's owner -> its BareSprites
std::unordered_set<uint32_t> TileHeld;                                     ///< the pillars' images of the tileset in use, which it holds (SetTileset lets go of them)
std::vector<uint32_t> PendingRelease;                                      ///< images nothing holds any more: Collect lets go of their pixels once nothing on screen shows them
uint32_t CollectEvery = 30;                                                ///< DEVILUTIONX_HD_COLLECT_EVERY: Collect looks for images to let go of every Nth present (1: each)
size_t PreloadThreads = 4;                                                 ///< DEVILUTIONX_HD_PRELOAD_THREADS: threads loading a preload in the background (Preloader)
/**
 * DecodeInBackground: while the game is played, art of the game world that the main thread draws and isn't loaded is loaded by the Decoder,
 * not by the draw (a frame that waited for it held the game's network turns up: the "timing out" warning); the draw shows what it has meanwhile.
 */
std::atomic<bool> DecodeAsync { false };
size_t DecodeThreads = 2;                     ///< DEVILUTIONX_HD_DECODE_THREADS: the Decoder's threads (1..16)
std::atomic<uint32_t> DecodeGeneration { 1 }; ///< changes when the Decoder's work is dropped (CancelPreloads): what it was loading then is let go of
std::atomic<uint32_t> DecodedCount { 0 };     ///< images the Decoder loaded
uint32_t PendingDraws = 0;                    ///< draws of the frame being drawn that showed something else while their art loads (main thread)
std::atomic<uint32_t> LevelEpoch { 0 };       ///< SetTileset: the art of another level follows (LevelArt)
uint32_t TotalPendingDraws = 0;               ///< PendingDraws of the frames presented so far
uint32_t FramesWithout = 0;                   ///< game views presented with any of them
/** The game views of the level being played (main thread): how many showed something else while their art loaded (Present). */
struct LevelArtUse {
	uint32_t epoch = 0;
	uint32_t view = 0;
	uint32_t frames = 0;  ///< game views drawn since the level was set
	uint32_t without = 0; ///< of them, with draws missing their art
	uint32_t last = 0;    ///< the last of those (1: the first view)
	uint32_t draws = 0;   ///< such draws
	bool logged = false;
};
LevelArtUse LevelArt;
/** A picture to load ahead of its draws (PreloadHeroArt, HeroAhead): its pack file, the sprite's size, and the frame (Sprites key) that holds it. */
struct AheadFile {
	std::string file;
	int loW = 0;
	int loH = 0;
	const uint8_t *key = nullptr;
};
size_t UntrimmedBytes = 0;                         ///< what images let go of since the heap was last trimmed (Collect)
uint64_t LowMemoryBytes = uint64_t { 1536 } << 20; ///< DEVILUTIONX_HD_LOW_MEMORY_MB: below this much system memory available, Collect lets go of art (0: never)
constexpr uint32_t LowMemoryEvery = 30;            ///< presents between looks at the system's memory
uint32_t LastMemoryCheck = 0;
uint32_t LowMemoryEvents = 0; ///< times memory was found low (MemLog)
/** A level is loading (SetTileset) and its game view not drawn yet (ViewClock != LevelSwitchView): Collect swaps the art (see Collect). */
std::atomic<bool> LevelSwitch { false };
std::atomic<uint32_t> LevelSwitchView { 0 };
bool CropArt = true;                     ///< SetCropRowsForTest(false): every row of an image kept, the clear ones too (CropRows)
size_t BudgetBytes = 0;                  ///< DEVILUTIONX_HD_MEMORY_MB / "memory <MB>": what held but idle images may take (0: no bound)
constexpr size_t DefaultBudgetMb = 8192; ///< 8 GB (was 4 GB; with monster looks caves level 11 holds 4.16 GB)
constexpr uint32_t IdlePresents = 600;   ///< how long an image must go undrawn before the budget lets go of it
std::atomic<uint32_t> UseClock { 0 };    ///< counts presents: HdImage::lastUse
/**
 * Counts the game view's draws (ForgetView). An image nothing holds is let go of only once the view has been drawn GraceViews times since (or,
 * without a game view, after GracePresents presents): the game frees sprites and loads the same ones again (a hero's graphics on every level
 * change, a monster type that is on the next level too), and the new sprites hold the image again when they first draw. The loading screen
 * draws no view, so what was on the last level waits for the next one's first frames.
 */
std::atomic<uint32_t> ViewClock { 0 };
constexpr uint32_t GraceViews = 8;
constexpr uint32_t GracePresents = 600;
uint32_t LastBudgetScan = 0;
std::atomic<size_t> ResidentBytes { 0 };
std::atomic<size_t> PeakBytes { 0 };
std::atomic<uint32_t> LoadCount { 0 };
std::atomic<uint32_t> ComposedLoads { 0 };   ///< hero frames composed of a body and item layers (ComposeLayers; main thread)
std::atomic<uint32_t> ComposedIndexed { 0 }; ///< of them, kept as 8-bit indices (256 colours or fewer)
std::atomic<uint32_t> UnloadCount { 0 };
std::string MemLog;   ///< DEVILUTIONX_HD_MEMLOG
double ComposeMs = 0; ///< time spent composing, for MemLog
double CollectMs = 0, LockMs = 0, UnlockMs = 0, BetweenMs = 0;
std::chrono::steady_clock::time_point LastPresentEnd {};
std::atomic<uint64_t> LoadMicros { 0 };    ///< time spent loading images (LoadImage), for MemLog
std::atomic<uint32_t> LoadMaxMicros { 0 }; ///< the longest single image load, for MemLog
std::unordered_set<std::string> ArtStems;  ///< "sprite/<path>" with art for any frame, its own or a swap's
std::string RecolourName;                  ///< the TRN ClxApplyTrans is applying, while a NamedRecolour lives
std::unordered_map<const uint8_t *, NamedTrn> TrnNames;
std::string Tileset;
std::unordered_map<std::string, int> TilePeriods; ///< hd.txt "tileperiod <tileset> <P>": pillars may have art per position modulo P
std::unordered_map<std::string, int> TileHashes;  ///< hd.txt "tilehash <tileset> <K>": pillars may have K variants picked by position
/** Props (hd.hpp, "Props"): hd.txt "propfloor <tileset> <pillar>|<a>-<b> ...", by tileset. */
std::unordered_map<std::string, std::vector<std::pair<int, int>>> PropFloorLines;
/** The props of the tileset in use, by file (SetTileset reads them; read-only while the level draws). */
std::unordered_map<std::string, Prop> Props;
constexpr uint8_t PropHas = 1;      ///< PropFlags: the pillar has a prop
constexpr uint8_t PropClears = 2;   ///< its pieces above its floor are not drawn
constexpr uint8_t PropVariants = 4; ///< it has props for some positions
std::vector<uint8_t> PropFlags;     ///< by pillar
std::vector<const Prop *> PropOwn;  ///< by pillar: its own prop (no position's), if any
std::vector<Displacement> PropFeetNow;
bool PropsNow = false;
std::string PropsTileset; ///< what PropFlags were made for ("<tileset>/<rows>"); cleared by Init
int TilesetRows = 0;      ///< SetTileset's rows, for Init to read the props again of a tileset set before the pack loaded
void ReadProps(std::string_view name, int rows);
std::string ItemArt; ///< "c057" while an ItemGraphic lives: the dropped item's own art is looked for first

/** One unique item's art: the pack file name it is under, worked out when the item is first drawn (and again if its table entry changed). */
struct UniqueItemArt {
	int cursor = -1;
	std::string source; ///< the table name it was worked out from
	std::string name;   ///< "c057~the-butcher-s-cleaver"; empty when the pack has no art of this unique's own
};
std::unordered_set<std::string> ItemUniqueNames; ///< the "c<NNN>~<slug>" names the pack has art under
std::deque<UniqueItemArt> ItemUniqueArts;        ///< by unique item index (stable addresses)
uint32_t ItemUniqueGeneration = 1;               ///< changes whenever one of them is worked out again
const UniqueItemArt *ItemUnique = nullptr;       ///< the unique item's art while an ItemGraphic for it lives

/** One sprite file's layers of one item ("plrgfx/warrior/wls/wlsas" in a layer folder's render.json). */
struct HeldKit {
	uint8_t dirs = 0;    ///< the groups (a hero's directions) it has frames of, a bit each
	uint16_t frames = 0; ///< frames in each
};
/** The folder of item layers ("layers <dir>"): one key (an item, or a set's generic item) each. */
struct HeroArtFolder {
	std::string prefix;                                                             ///< what the pack files of its layers start with: "layers/"
	std::string dir;                                                                ///< <dir>/<key>/render.json and its layers; empty: none
	std::string rel;                                                                ///< the same folder in the pack's archives ("layers"); empty when the hd.txt line (or variable) gave an absolute path
	std::unordered_map<std::string, std::unordered_map<std::string, HeldKit>> kits; ///< "c057", "c057~doombringer", "_weapon" -> sprite path -> its kit
	uint32_t kitCount = 0;
};
HeroArtFolder LayerFolder { "layers/", {}, {}, {}, 0 }; ///< DEVILUTIONX_HD_LAYERS: item layers composed over the hero's body ("layers <dir>")
std::string HeldPalette;                                ///< the reference palette of layers whose weapon set's frame the pack lacks: that of the pack's hero art
uint32_t HeldGeneration = 1;                            ///< changes whenever a pack is loaded
size_t HeldImageCount = 0;                              ///< images of composed hero art: not in the manifest, so Images is kept that much larger than the manifest (ImageId)
/** What one hero holds: the composed frames its art is ("layered/<weapon keys>/<shield keys>", see LayersOf). */
struct HeldChoice {
	std::string folder;
};
std::unordered_map<std::string, HeldChoice> HeldChoices; ///< by the folder, made once each (stable addresses)
/** What a hero (HeldItem's ``who``) holds, and its frames that hold held art for it. */
struct HeroHeld {
	const HeldChoice *choice = nullptr;
	std::vector<const uint8_t *> frames; ///< Sprites keys
};
std::unordered_map<const void *, HeroHeld> HeldBy;
const HeldChoice *HeldNow = nullptr; ///< while a HeldItem with composed art lives
HeroHeld *HeldHero = nullptr;
const void *HeldWho = nullptr;

/** The held choices (nullptr: the set's art) whose art was asked for ahead (HeroAhead, PreloadHeroArt), by the sprite data they are of. */
std::unordered_map<const void *, std::vector<const HeldChoice *>> AheadOwners;
void HeroFrameFiles(const HeldChoice *choice, const std::vector<const uint8_t *> &keys, std::vector<AheadFile> &out);
void LoadAhead(const std::vector<AheadFile> &files);

/** Whether ``file`` is an item layer ("layers/..."), or a hero frame composed of layers ("layered/..."). */
bool HeroArtFile(const std::string &file)
{
	return file.compare(0, 7, "layers/") == 0 || file.compare(0, 8, "layered/") == 0;
}

/** Whether ``file`` is a hero frame composed of its body and item layers (ComposeLayers): no file of its own. */
bool LayeredFile(const std::string &file)
{
	return file.compare(0, 8, "layered/") == 0;
}

/** One slot of a monster family's looks ("look <family> <slot> <key>[:<weight>] ..." in hd.txt): its keys ("-": no layer) and their weights. */
struct LookSlot {
	std::string name;
	std::vector<std::string> keys;
	std::vector<uint32_t> weights;
};
std::unordered_map<std::string, std::vector<LookSlot>> LookTables; ///< "monsters/skelsd" -> its slots, in hd.txt's order (Init; read-only after)
bool LookNow = false;                                              ///< a MonsterLook of a monster that may vary lives (main thread)
uint32_t LookSeedNow = 0;                                          ///< its seed
/** Frames composed ahead (PreloadLooks), not drawn yet: by file ("vlayered/..."), with the generation they were made for. */
std::mutex LooksAheadMutex;
std::unordered_map<std::string, std::pair<uint32_t, HdImage>> LooksAhead;
std::atomic<uint32_t> LooksGeneration { 1 }; ///< changes with each level loaded (SetLookLevel) and pack (Init): older frames made ahead are let go of
std::atomic<uint32_t> LooksMadeAhead { 0 };
std::atomic<uint32_t> LooksOnDraw { 0 };
std::atomic<uint32_t> LooksTaken { 0 };
/** Corpses' looks, by level and square (x | y << 16): the seed, and whether the monster was a unique (SetLookLevel, NoteCorpseLook). */
std::mutex CorpseLooksMutex;
std::unordered_map<int, std::unordered_map<uint32_t, std::pair<uint32_t, bool>>> CorpseLooks;
int LookLevel = 0;

/** Whether ``file`` is a monster frame composed of its body and its look's layers (LooksOf): no file of its own. */
bool LookFile(const std::string &file)
{
	return file.compare(0, 9, "vlayered/") == 0;
}

/** PixelProvenance::shade */
constexpr uint8_t ShadeDraw = 0;
constexpr uint8_t ShadeUnlit = 1;
constexpr uint8_t ShadeLevel = ShadeByLevel;
/** SetLightTables */
const uint8_t *LightTablesBegin = nullptr;
const uint8_t *LightTablesEnd = nullptr;
/** SetCycledColors: first | last << 8 (the game may set it from another thread than the one presenting). */
std::atomic<uint16_t> CycledRange { 0x0001 };
/** The indices of CycledRange as the frame being composed sees them (Compose sets it before its threads start). */
std::array<bool, 256> Cycled {};
/** town.pal as the art referencing it was loaded with (the first such image's ``ref``). */
std::array<uint8_t, 768> TownPal {};
std::once_flag TownPalOnce;
std::atomic<bool> HaveTownPal { false };
/**
 * SetLevelColours: town.pal with the level colours 1..127 of the level type being played: the pack's lN_1.pal (the palette the level art is
 * authored against, so a darker random variant of it still grades the art darker, as it does the 1997 pixels), else the palette as loaded.
 * Art whose reference palette is town.pal and that the game draws in level colours (a unique monster's TRN into them, doors, the succubus'
 * swap) is graded against these, not against the town's unrelated colours at those indices (a line through unrelated pairs graded
 * Shadowbite to black).
 */
std::array<uint8_t, 768> TownRefLevel {};
bool TownRefInDungeon = false;
uint32_t TownRefGen = 0;

/*
 * ArtMatch: a draw graded as a whole keeps the brightness the game's light gave the 1997 pixels
 * relative to their unlit colours ON THE HD ART, not on the reference colours. The grade's line (dark colours reach black first) is fitted on
 * the 1997 pairs; its offset was then matched on the reference colours, so art darker or brighter than its 1997 sprite fell off with the
 * light at another rate (12-02 anim audit: HD kept 35/26% at light 4/8 where 1997 kept 24/13%; l3 art fell faster, l2 slower). Now the
 * offset (or, where no offset is dark enough, the slope) is solved on the art's own histogram so its mean is the game's ratio of its mean.
 */

/** The reference palette ``img`` is graded against now (see TownRefLevel). */
inline const uint8_t *RefOf(const HdImage &img)
{
	return img.townRef && TownRefInDungeon ? TownRefLevel.data() : img.ref.data();
}

/** Whether a pixel drawn from the art index ``source`` as ``index`` shows a colour the level animates (SetCycledColors). */
bool IsCycled(uint8_t source, uint8_t index)
{
	return Cycled[source] || Cycled[index];
}

/**
 * A minimum brightness for monsters in dim light (off unless the pack asks for it, and then only monsters' art is touched): the hd.txt line
 * "minbright a 0.20", or DEVILUTIONX_HD_MINBRIGHT="a:0.20" (the variable wins). After the grade of a monster's pixel, each channel is no darker than
 * the art's own (unlit) channel times the strength (0..1), so the art keeps its contrast and its colours, and a monster with dark art stays darker
 * than one with pale art. ("a" names the rule; anything else is off.)
 * The strength fades out with the light level the draw was lit with: full up to level FloorFadeFrom (4), none from FloorFadeTo (6) on, linear between
 * (Peter 2026-12-05: from about light 6 on the fall-off follows 1997, which is near black by 11; until 12-04 it was full to 11 and none at 15,
 * which kept a 0.20 monster visible where 1997 draws black). DEVILUTIONX_HD_MINBRIGHT_FADE="from:to" overrides it ("11:15" = the old rule). The game itself hides monsters on unlit tiles (IsTileLit), so nothing new is ever drawn.
 * A draw through a TRN that isn't a light table (Infravision's red, Stone Curse's grey, a unique's colours) gets no floor: it would bring the art's
 * own colours back into the recolour.
 */
float MinBright = 0;
std::unordered_map<uint32_t, uint8_t> DrawLights; ///< by draw serial, how much of MinBright applies (0..255) to the monsters' draws of this frame
/**
 * By draw serial, the PalSurface row of the floor point a world sprite or prop of this frame stands on (SpriteFootRow; a prop's "foot"): the
 * dynamic lights light its pixels as standing there (SampleBlockDynamicLit), however far its art's box reaches above or below the 1997 frame.
 */
std::unordered_map<uint32_t, int16_t> DrawFeet;
/** By draw serial, the glow of a cast on its caster's draws of this frame (CastGlowScope): SampleBlockDynamicLit adds it to their ambient. */
std::unordered_map<uint32_t, CastGlow> DrawGlows;
CastGlow ActiveCastGlow; ///< the glow of the CastGlowScope alive, while CastGlowOn
bool CastGlowOn = false;
/**
 * SetLightTint: the colour of a lit town's light by light level (x 256 per channel), applied to the grade of what is drawn through the light
 * tables (pillars by their level, sprites by the light table of their draw); off (LightTintOn false) everywhere else.
 */
std::array<std::array<uint16_t, 3>, 16> LightTint {};
std::atomic<bool> LightTintOn { false };
std::atomic<uint32_t> LightTintGen { 0 };
std::unordered_map<uint32_t, uint8_t> DrawLevels; ///< by draw serial, the light level of a sprite drawn through a light table, while LightTintOn
/** BlendAlphaScope: how much of a see-through draw's art shows over what is behind it (1..255 of 255; none: half, the game's blend), by serial. */
std::unordered_map<uint32_t, uint8_t> BlendAlphas;
uint8_t BlendAlphaNow = 0;
struct DrawOutlineInfo {
	uint8_t color = 0;
	bool skipShadow = false;
};
std::unordered_map<uint32_t, DrawOutlineInfo> DrawOutlines; ///< by draw serial, colour and shadow mode of non-black/world HD-alpha outlines

/**
 * The game's palette as last presented (LiveSource, on the main thread; under ImagesMutex): what the art index of art without a reference
 * palette is the nearest colour of (ComputeArtSource).
 */
std::array<uint8_t, 768> GamePalette {};
bool HaveGamePalette = false;

/** Colour-recolour TRN specification for a direct HD draw graded via DrawGrades (runtime TRNs: Stone Curse, Infravision, font colours). */
struct DrawTrnSpec {
	std::array<uint8_t, 256> trn {};
	std::array<uint8_t, 768> ref {};
	bool hasRef = false;
	bool townRef = false;
	std::vector<std::pair<uint8_t, uint32_t>> artCounts; ///< the art's indices and how many original pixels have each (ArtIndexHistogram)
};
std::unordered_map<uint32_t, DrawTrnSpec> DrawTrnSpecs; ///< by draw serial, for PrepareGrades

/** Per-sprite light-table ArtMatch specification for dimmed sprites graded via DrawGrades. */
struct DrawLightSpec {
	uint32_t palette = 0;
	uint8_t light = 0;
	uint32_t image = 0; ///< the art: its lumaHist, made on the main thread before the frame is composed (an id, not a pointer: Images may grow)
};
std::unordered_map<uint32_t, DrawLightSpec> DrawLightSpecs; ///< by draw serial, for PrepareGrades ArtMatch

/** Reference palette data indexed by HdImage::palette (under ImagesMutex). */
struct PaletteRef {
	std::array<uint8_t, 768> rgb {};
	bool hasRef = false;
	bool townRef = false;
};
std::vector<PaletteRef> PaletteRefs;
uint32_t PaletteRefsGen = 0;
std::vector<PaletteRef> LivePaletteRefs; ///< main-thread snapshot of PaletteRefs for non-pipelined LiveSource()
uint32_t LivePaletteRefsGen = ~0U;

void RecordPaletteRef(uint32_t palId, const HdImage &img)
{
	if (!img.hasRef) return;
	if (PaletteRefs.size() <= palId) PaletteRefs.resize(palId + 1);
	if (!PaletteRefs[palId].hasRef) {
		PaletteRefs[palId].rgb = img.ref;
		PaletteRefs[palId].hasRef = true;
		PaletteRefs[palId].townRef = img.townRef;
		++PaletteRefsGen;
	}
}

int FloorFadeFrom = 4;
int FloorFadeTo = 6;

uint8_t FloorWeightOfLevel(uint8_t level)
{
	if (level <= FloorFadeFrom) return 255;
	if (level >= FloorFadeTo) return 0;
	return static_cast<uint8_t>(255 - (level - FloorFadeFrom) * 255 / (FloorFadeTo - FloorFadeFrom));
}
/** Reference palette file -> HdImage::palette (under ImagesMutex), and how many there are. */
std::unordered_map<std::string, uint32_t> PaletteKeys;
std::atomic<uint32_t> PaletteCount { 0 };

SDL_Surface *Target = nullptr; ///< the PalSurface
std::vector<PixelProvenance> Plane;
int PlanePitch = 0;
int PlaneHeight = 0;

/**
 * Free silhouettes: under a sprite draw whose art is free, the pixels it may touch are copied here before it draws, so
 * that art which is transparent over a pixel the sprite drew can show what was behind (one layer deep).
 */
std::vector<PixelProvenance> BehindProv;
std::vector<uint8_t> BehindIdx;
/** Second behind layer: preserves the floor/ground behind a free-silhouette sprite (hero, monster, item) when a tree or transparent wall draws over it. */
std::vector<PixelProvenance> Behind2Prov;
std::vector<uint8_t> Behind2Idx;
/**
 * See-through draws (hd.hpp, "See-through"): for each pixel drawn blended (PixelProvenance::blend), the index its art was lit to, what the same
 * draw would have written opaque. What was behind it is in BehindProv / BehindIdx, as for free silhouettes. Made at the first blended draw.
 */
std::vector<uint8_t> BlendLit;
uint32_t NextSerial = 0;

/** ForgetView: the game view's rectangle, and the last draw before it was drawn anew. */
int ViewX0 = 0, ViewY0 = 0, ViewX1 = 0, ViewY1 = 0;
uint32_t SceneSerial = 0;

/** Whether ``p``, at (``x``, ``y``) of the PalSurface, was drawn before the game view it is in was drawn anew (ForgetView). */
bool Stale(const PixelProvenance &p, int x, int y)
{
	return x >= ViewX0 && x < ViewX1 && y >= ViewY0 && y < ViewY1 && static_cast<int32_t>(p.serial - SceneSerial) <= 0;
}

/** Whether ``p``, the provenance of a pixel that holds ``index``, is a see-through box's (Tint) that still shows: what was behind it is kept. */
bool IsTint(const PixelProvenance &p, uint8_t index)
{
	return p.blend != 0 && p.image == 0 && p.written == index;
}

/** The effect layer of a sprite drawn into the game view since NewScene: composed over the frame (ComposeOverlays). */
struct Overlay {
	uint32_t fx;
	int left, top;             ///< where the layer's rectangle starts, in PalSurface coordinates
	int x0, y0, x1, y1;        ///< the part of it inside the surface the sprite was drawn into
	uint32_t serial;           ///< the sprite's draw: pixels drawn later cover the layer
	std::vector<uint8_t> seen; ///< the PalSurface in x0..x1, y0..y1 as the sprite's draw left it: art without HD leaves no other trace of drawing later
};
std::vector<Overlay> Overlays;

/** Cached RGBA PNG icons loaded on demand from the active HD pack (loose files or .hdpk archives). */
struct PackIcon {
	int w = 0;
	int h = 0;
	std::vector<uint32_t> px; ///< ARGB8888; empty when negatively cached (not found)
};
/**
 * By pack path; a picture DrawPackImage resampled to the size it is shown at under "<path>#<w>x<h>". Shared, so a frame still being
 * composed (pipelining, see Present) keeps its pictures when ForgetPackImages lets go of them.
 */
std::unordered_map<std::string, std::shared_ptr<const PackIcon>> PackIcons;

/** One UI icon queued via DrawPackIcon for compositing at native HD resolution in Compose(). */
struct QueuedIcon {
	std::shared_ptr<const PackIcon> icon;
	int x = 0; ///< PalSurface coordinates
	int y = 0;
	int w = 0;
	int h = 0;
	uint16_t brightness = 256; ///< PackImageOptions
	bool behind = false;
	uint8_t key = 0;
};
std::vector<QueuedIcon> QueuedIcons;

/**
 * Zoom (BeforeZoom, AfterZoom): the game draws the view at half size into the top-left of the PalSurface, then doubles it in place. What the
 * half-size view was (its indices, the plane and what is kept behind it, its effect layers) is kept here, composed in HD on its own at each
 * present (ZoomFrame), and the doubled view's pixels (marked FreeZoomed) show that picture at twice its size.
 */
constexpr uint8_t FreeZoomed = 3; ///< PixelProvenance::free of a pixel of the doubled view (image 0)
struct ZoomCapture {
	uint32_t gen = 0;        ///< which capture (TakeSnapshot copies a new one)
	int pitch = 0, rows = 0; ///< the rows 0 .. rows of the PalSurface, its pitch and width
	int width = 0;
	int srcX = 0, srcY = 0, srcW = 0, srcH = 0; ///< the half-size view
	int dstX = 0, dstY = 0, dstW = 0, dstH = 0; ///< the doubled view
	std::vector<uint8_t> pixels, behindIdx, behind2Idx, blendLit;
	std::vector<PixelProvenance> plane, behind, behind2;
	std::vector<Overlay> overlays;
	SDL_Surface *pal = nullptr; ///< over ``pixels`` (made when composed)
};
ZoomCapture ZoomLive;
/** The half-size view composed in HD (ComposeZoom), rows 0 .. rows, the PalSurface's width times Scale wide; ZoomReady while the frame's main rows compose. */
std::vector<uint32_t> ZoomFrame;
bool ZoomReady = false;

/** Whether ``p``, the provenance of a pixel that holds ``index``, is a pixel of the doubled view (Zoom) that still shows. */
bool IsZoomed(const PixelProvenance &p, uint8_t index)
{
	return p.image == 0 && p.free == FreeZoomed && p.written == index;
}

/**
 * What composing a frame reads besides its PalSurface and the images: the provenance plane and what is kept behind its pixels, the game
 * view's rectangle (Stale), the effect layers, the queued icons and the draws' notes. While Present composes the frame itself, the live ones
 * (LiveSource); while the main thread already draws the next frame (pipelining, see Present), copies of the frame's own.
 */
struct RecordedCaster {
	uint32_t image = 0;
	float footWx = 0.0f;
	float footWy = 0.0f;
	int16_t footSx = 0;
	int16_t footSy = 0;
	int16_t left = 0;
	int16_t top = 0;
	bool hasShadow2 = false;
};

/** Per-frame dynamic lighting inputs snapshotted on the main thread before pipelined compose runs. */
struct DynamicLightSnapshot {
	float camTx = 0.0f;
	float camTy = 0.0f;
	float camCx = 0.0f;
	float camCy = 0.0f;
	bool viewTransformValid = false;
	bool viewIsTown = false;
	uint32_t viewFrameTick = 0;
	std::vector<uint8_t> occlusionGrid;
	int occlusionW = 0;
	int occlusionH = 0;
	uint32_t occlusionGeneration = 1;
	std::vector<uint8_t> dungeonLightGrid;
	int dungeonLightW = 0;
	int dungeonLightH = 0;
	/** SetDynamicLightRegion: the squares the lights light (non-zero); empty: all of them */
	std::vector<uint8_t> regionGrid;
	int regionW = 0;
	int regionH = 0;
	std::vector<DynamicLight> lights;
	std::vector<RecordedCaster> casters;
	/** The game's 16 light tables as the frame was drawn (SetLightTables): Hell cycles its lava by rotating them (CycleBlock). */
	std::array<uint8_t, 16 * 256> lightTables {};
	size_t lightTableBytes = 0;
	bool haveLightTables = false;
};

struct ComposeSource {
	PixelProvenance *plane = nullptr; ///< (PrepareRows clears its stale pixels)
	int pitch = 0;                    ///< PlanePitch
	int height = 0;                   ///< PlaneHeight
	size_t size = 0;
	const PixelProvenance *behind = nullptr; ///< BehindProv / BehindIdx, when kept for the whole plane; else null
	const uint8_t *behindIdx = nullptr;
	const PixelProvenance *behind2 = nullptr; ///< Behind2Prov / Behind2Idx, the same
	const uint8_t *behind2Idx = nullptr;
	const uint8_t *blendLit = nullptr; ///< BlendLit, the same
	int viewX0 = 0, viewY0 = 0, viewX1 = 0, viewY1 = 0;
	uint32_t sceneSerial = 0;
	const std::vector<Overlay> *overlays = nullptr;
	const std::vector<QueuedIcon> *icons = nullptr;
	const std::unordered_map<uint32_t, uint8_t> *drawLights = nullptr;
	const std::unordered_map<uint32_t, int16_t> *drawFeet = nullptr;
	const std::unordered_map<uint32_t, CastGlow> *drawGlows = nullptr;
	const std::unordered_map<uint32_t, uint8_t> *drawLevels = nullptr;
	const std::unordered_map<uint32_t, uint8_t> *blendAlphas = nullptr;
	const std::unordered_map<uint32_t, DrawOutlineInfo> *drawOutlines = nullptr;
	const std::unordered_map<uint32_t, DrawTrnSpec> *drawTrns = nullptr;
	const std::unordered_map<uint32_t, DrawLightSpec> *drawLightSpecs = nullptr;
	const std::vector<PaletteRef> *paletteRefs = nullptr;
	uint32_t paletteRefsGen = 0;
	ZoomCapture *zoom = nullptr;                    ///< the zoomed view's half-size picture (ZoomLive, or the snapshot's copy)
	const DynamicLightSnapshot *dynLight = nullptr; ///< per-frame dynamic lighting inputs (LiveDynLight, or the snapshot's copy)

	/** Stale, for this frame's game view. */
	[[nodiscard]] bool Stale(const PixelProvenance &p, int x, int y) const
	{
		return x >= viewX0 && x < viewX1 && y >= viewY0 && y < viewY1 && static_cast<int32_t>(p.serial - sceneSerial) <= 0;
	}

	/** Whether the pixel ``p`` at ``at`` of the plane was drawn blended, with what was behind it kept. */
	[[nodiscard]] bool Blended(const PixelProvenance &p, size_t at) const
	{
		return p.blend != 0 && blendLit != nullptr && behind != nullptr && at < size;
	}

	/** The index the art of the pixel ``p`` at ``at`` of the plane shows (``index``: the pixel's index now): for a blended pixel, its lit index. */
	[[nodiscard]] uint8_t ShownIndex(const PixelProvenance &p, size_t at, uint8_t index) const
	{
		return p.blend != 0 && blendLit != nullptr && at < size ? blendLit[at] : index;
	}
};
/** What the frame being composed reads: set before its threads start, read-only until they are done. */
ComposeSource Src;
/** Main-thread dynamic lighting inputs for the frame currently being drawn. */
DynamicLightSnapshot LiveDynLight;

std::vector<uint32_t> Frame;
SDL_Texture *FrameTextures[2] = { nullptr, nullptr };
int FrameTexIdx = 0;
int TextureW = 0;
int TextureH = 0;

std::string DumpDir;
int DumpEvery = 0;
bool DumpIds = false; ///< also dump which image each pixel came from (ids-*.png, and ids.txt: id and file)
int PresentCount = 0;
int LastDumpStep = -1;
std::string RequestedDump; ///< a frame to dump under this name at the next present, whatever DumpEvery says

uint32_t Checksum(ClxSprite clx)
{
	uint32_t h = 2166136261U;
	auto mix = [&h](uint32_t v) { h = (h ^ v) * 16777619U; };
	mix(clx.width());
	mix(clx.height());
	mix(clx.pixelDataSize());
	const uint8_t *p = clx.pixelData();
	for (uint32_t i = 0; i < std::min<uint32_t>(64, clx.pixelDataSize()); ++i)
		mix(p[i]);
	return h;
}

uint32_t TrnChecksum(const uint8_t *trn)
{
	uint32_t h = 2166136261U;
	for (int i = 0; i < 256; ++i)
		h = (h ^ trn[i]) * 16777619U;
	return h;
}

/** "Monsters\Zombie\Bluered" -> "bluered": a TRN's name in pack paths. */
std::string TrnStem(std::string_view name)
{
	const size_t slash = name.find_last_of("\\/");
	std::string out(slash == std::string_view::npos ? name : name.substr(slash + 1));
	for (char &c : out)
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

/** "Bonesaw the Litch" -> "bonesaw-the-litch": a unique monster's name in pack paths (letters and digits, anything else a single "-"). */
std::string NameSlug(std::string_view name)
{
	std::string out;
	bool gap = false;
	for (const char c : name) {
		if (std::isalnum(static_cast<unsigned char>(c)) == 0) {
			gap = !out.empty();
			continue;
		}
		if (gap) out += '-';
		gap = false;
		out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	}
	return out;
}

/** The names of a TRN that draws pass, when it was named and hasn't changed since. */
const NamedTrn *TrnNamed(const uint8_t *trn)
{
	if (trn == nullptr) return nullptr;
	const auto found = TrnNames.find(trn);
	if (found == TrnNames.end() || found->second.check != TrnChecksum(trn)) return nullptr;
	return &found->second;
}

/** "Monsters\Zombie\ZombieW.CL2" -> "monsters/zombie/zombiew" */
std::string NormalizePath(std::string_view path)
{
	std::string out(path);
	for (char &c : out)
		c = c == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	const size_t slash = out.rfind('/');
	const size_t dot = out.rfind('.');
	if (dot != std::string::npos && (slash == std::string::npos || dot > slash))
		out.resize(dot);
	return out;
}

/**
 * The widest art whose clear rows are left out (CropRows), and a clear row of either kind for the rows left out: index 0 of cropped indexed
 * art is its clear colour (0).
 */
constexpr int MaxCropWidth = 4096;
const std::array<uint8_t, MaxCropWidth> ClearIndices {};
const std::array<uint32_t, MaxCropWidth> ClearPixels {};

/** The HD row ``v`` of the art's indices (indexed art), whether kept or left out. */
inline const uint8_t *Row8(const HdImage &img, int v)
{
	const auto r = static_cast<unsigned>(v - img.storedTop);
	return r < static_cast<unsigned>(img.storedRows) ? &img.idx[static_cast<size_t>(r) * img.w] : ClearIndices.data();
}

/** The HD row ``v`` of the art's pixels (full-colour art), whether kept or left out. */
inline const uint32_t *Row32(const HdImage &img, int v)
{
	const auto r = static_cast<unsigned>(v - img.storedTop);
	return r < static_cast<unsigned>(img.storedRows) ? &img.px[static_cast<size_t>(r) * img.w] : ClearPixels.data();
}

/** The HD row ``v`` of the art's compact RGB normal+roughness map, or null if absent or outside stored rows. */
inline const uint8_t *RowNormal(const HdImage &img, int v)
{
	if (img.normalRgb.empty()) return nullptr;
	const auto r = static_cast<unsigned>(v - img.storedTop);
	return r < static_cast<unsigned>(img.storedRows) ? &img.normalRgb[static_cast<size_t>(r) * img.w * 3] : nullptr;
}

/** Where the art's pixel ``i`` (of the whole picture, row by row) is kept; SIZE_MAX when its row was left out (it is clear). */
inline size_t StoredAt(const HdImage &img, size_t i)
{
	if (!img.cropped) return i;
	const auto r = static_cast<unsigned>(static_cast<int>(i / img.w) - img.storedTop);
	return r < static_cast<unsigned>(img.storedRows) ? static_cast<size_t>(r) * img.w + i % img.w : SIZE_MAX;
}

/** The art's pixel (``u``, ``v``) (0xAARRGGBB), however it is kept. */
inline uint32_t PixelAt(const HdImage &img, int v, int u)
{
	const auto r = static_cast<unsigned>(v - img.storedTop);
	if (r >= static_cast<unsigned>(img.storedRows)) return 0;
	const size_t at = static_cast<size_t>(r) * img.w + u;
	return img.idx.empty() ? img.px[at] : img.colours[img.idx[at]];
}

/** The art's pixel ``i`` (0xAARRGGBB), however it is kept. */
uint32_t Pixel(const HdImage &img, size_t i)
{
	const size_t at = StoredAt(img, i);
	if (at == SIZE_MAX) return 0;
	return img.idx.empty() ? img.px[at] : img.colours[img.idx[at]];
}

/** The channels of the art's opaque pixels (alpha 128 or more), 256 bins (three counts a pixel: the grade's line clamps each channel on its
 * own): made once (its pixels must be loaded then), kept after. */
const std::vector<uint32_t> &LumaHistogram(HdImage &img)
{
	if (img.lumaHist.empty() && img.resident) {
		img.lumaHist.assign(256, 0);
		for (int r = 0; r < img.storedRows; ++r) {
			for (int u = 0; u < img.w; ++u) {
				const uint32_t c = PixelAt(img, img.storedTop + r, u);
				if ((c >> 24) < 128) continue;
				++img.lumaHist[(c >> 16) & 0xFF];
				++img.lumaHist[(c >> 8) & 0xFF];
				++img.lumaHist[c & 0xFF];
			}
		}
	}
	return img.lumaHist;
}

/** How many original pixels of the art have each art index (artSource, made first), 256 bins: made once, kept after. */
const std::vector<uint32_t> &ArtIndexHistogram(HdImage &img)
{
	if (img.artHist.empty() && !img.artSource.empty()) {
		img.artHist.assign(256, 0);
		for (const uint8_t s : img.artSource)
			if (s != 0) ++img.artHist[s];
	}
	return img.artHist;
}

/**
 * Leaves out the art's clear rows above and below what it draws (perf-fixes-1202: a town pillar's picture is 256 x 1024 HD pixels, mostly
 * clear above its floor; 2,922 of town's 4,960 pillars have more than 256 colours and took 1 MB each in full colour: 3.4 GB for the town's
 * pillars, 0.7 GB without the clear rows). Every pixel draws exactly as before (Row8, Row32, Pixel). Not for effect layers, whose clear
 * pixels keep their colour.
 */
void CropRows(HdImage &img, bool keepClear)
{
	img.storedTop = 0;
	img.storedRows = img.h;
	img.cropped = false;
	if (!CropArt || keepClear || img.w <= 0 || img.w > MaxCropWidth || img.h <= 1) return;
	const auto w = static_cast<size_t>(img.w);
	const bool indexed = !img.idx.empty();
	int clearIndex = -1;
	if (indexed) {
		const auto found = std::find(img.colours.begin(), img.colours.end(), 0U);
		if (found == img.colours.end()) return; // (nothing clear)
		clearIndex = static_cast<int>(found - img.colours.begin());
	}
	const auto rowClear = [&](int y) {
		if (indexed) {
			const uint8_t *row = &img.idx[static_cast<size_t>(y) * w];
			return std::all_of(row, row + w, [clearIndex](uint8_t i) { return i == clearIndex; });
		}
		const uint32_t *row = &img.px[static_cast<size_t>(y) * w];
		return std::all_of(row, row + w, [](uint32_t c) { return c == 0; });
	};
	int top = 0, bottom = img.h;
	while (top < img.h - 1 && rowClear(top))
		++top;
	while (bottom > top + 1 && rowClear(bottom - 1))
		--bottom;
	if (top == 0 && bottom == img.h) return;
	if (indexed && clearIndex != 0) { // the clear colour to index 0, which the rows left out read (ClearIndices)
		std::swap(img.colours[0], img.colours[clearIndex]);
		for (uint8_t &i : img.idx)
			i = i == 0 ? static_cast<uint8_t>(clearIndex) : i == clearIndex ? 0
			                                                                : i;
	}
	const size_t from = static_cast<size_t>(top) * w, to = static_cast<size_t>(bottom) * w;
	// (copied out, not erased and shrunk: built without exceptions, libstdc++'s shrink_to_fit keeps the memory)
	if (indexed)
		std::vector<uint8_t>(img.idx.begin() + from, img.idx.begin() + to).swap(img.idx);
	else
		std::vector<uint32_t>(img.px.begin() + from, img.px.begin() + to).swap(img.px);
	img.storedTop = top;
	img.storedRows = bottom - top;
	img.cropped = true;
}

/**
 * Keeps the pixels of the ARGB surface ``argb`` in ``img``: as 8-bit indices into a palette of the art's own colours when it has 256 or fewer (the
 * pack's art is pixel-filtered to fewer), a quarter of the memory; else in full colour. Every colour is kept exactly, but a fully transparent pixel
 * of a sprite's or a pillar's art is kept as 0: nothing ever shows its colour (SampleBlock blends it away entirely, ComputeReach reads alpha alone).
 * An effect layer's are kept as they are (``keepClear``): its right half adds its colour whatever the alpha.
 */
void StorePixels(const SDL_Surface *argb, bool keepClear, HdImage &img)
{
	const auto w = static_cast<size_t>(img.w), h = static_cast<size_t>(img.h);
	const auto rowOf = [argb](size_t y) { return reinterpret_cast<const uint32_t *>(static_cast<const uint8_t *>(argb->pixels) + y * argb->pitch); };
	const auto fold = [keepClear](uint32_t c) { return keepClear || (c >> 24) != 0 ? c : 0U; };
	img.px.clear();
	img.idx.clear();
	img.colours.clear();
	{
		constexpr size_t Slots = 1024; // open addressing over the colours seen: 256 fill a quarter of it at most
		std::array<uint32_t, Slots> keys;
		std::array<int16_t, Slots> slots;
		slots.fill(-1);
		img.idx.resize(w * h);
		bool fits = true;
		uint32_t last = 0;
		int16_t lastSlot = -1;
		for (size_t y = 0; y < h && fits; ++y) {
			const uint32_t *row = rowOf(y);
			uint8_t *out = &img.idx[y * w];
			for (size_t x = 0; x < w; ++x) {
				const uint32_t c = fold(row[x]);
				if (lastSlot >= 0 && c == last) {
					out[x] = static_cast<uint8_t>(lastSlot);
					continue;
				}
				size_t s = static_cast<uint32_t>(c * 2654435761U) >> 22;
				while (slots[s] >= 0 && keys[s] != c)
					s = (s + 1) & (Slots - 1);
				if (slots[s] < 0) {
					if (img.colours.size() == 256) {
						fits = false;
						break;
					}
					keys[s] = c;
					slots[s] = static_cast<int16_t>(img.colours.size());
					img.colours.push_back(c);
				}
				last = c;
				lastSlot = slots[s];
				out[x] = static_cast<uint8_t>(lastSlot);
			}
		}
		if (fits) {
			img.colours.shrink_to_fit();
			return;
		}
		std::vector<uint8_t>().swap(img.idx);
		std::vector<uint32_t>().swap(img.colours);
	}
	img.px.resize(w * h);
	for (size_t y = 0; y < h; ++y) {
		const uint32_t *row = rowOf(y);
		for (size_t x = 0; x < w; ++x)
			img.px[y * w + x] = fold(row[x]);
	}
}

/** ``n`` more bytes of ``img`` loaded. */
void AddBytes(HdImage &img, size_t n)
{
	img.bytes += n;
	const size_t now = ResidentBytes += n;
	for (size_t peak = PeakBytes; now > peak && !PeakBytes.compare_exchange_weak(peak, now);) { }
}

/** Where the pack file ``file`` is on disk: item layers ("layers/<key>/...") in their folder, the rest in the pack. */
std::string PathOf(const std::string &file)
{
	if (!LayerFolder.dir.empty() && file.compare(0, LayerFolder.prefix.size(), LayerFolder.prefix) == 0) return LayerFolder.dir + file.substr(LayerFolder.prefix.size() - 1);
	return PackDir + "/" + file;
}

bool IsAbsolutePath(std::string_view path)
{
	return !path.empty() && (path[0] == '/' || path[0] == '\\' || (path.size() > 1 && path[1] == ':'));
}

/** The name of the pack file ``file`` in the pack's archives (item layers under their folder's), or nothing: it is only ever loose. */
std::string ArchiveName(const std::string &file)
{
	if (LayeredFile(file)) return {}; // (no file: made of others)
	if (!LayerFolder.dir.empty() && file.compare(0, LayerFolder.prefix.size(), LayerFolder.prefix) == 0)
		return LayerFolder.rel.empty() ? std::string() : LayerFolder.rel + file.substr(LayerFolder.prefix.size() - 1);
	return file;
}

/** Whether the pack file ``file`` may be a loose file (the pack is a folder, or it is in a folder given by an absolute path). */
bool LooseAllowed(const std::string &file)
{
	return LooseFiles || ArchiveName(file).empty();
}

/** The entry of the pack file ``file`` in the latest archive that names it; false when none does, or that one removed it. */
bool ArchiveEntry(const std::string &file, const Archive *&archive, Archive::Entry &entry)
{
	if (Archives.empty()) return false;
	const std::string name = ArchiveName(file);
	if (name.empty()) return false;
	for (auto it = Archives.rbegin(); it != Archives.rend(); ++it) {
		if (!(*it)->Find(name, entry)) continue;
		if (entry.codec == Archive::Removed) return false;
		archive = it->get();
		return true;
	}
	return false;
}

/** The bytes of the pack file ``file`` (hd.txt, a palette, a render.json): the loose file's when there is one, else the archives'. */
bool ReadPackFile(const std::string &file, std::vector<uint8_t> &out)
{
	if (LooseAllowed(file)) {
		std::ifstream in(PathOf(file), std::ios::binary);
		if (in) {
			out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
			return true;
		}
	}
	const Archive *archive = nullptr;
	Archive::Entry entry;
	return ArchiveEntry(file, archive, entry) && archive->Read(entry, out);
}

/**
 * Sets PackDir and opens the pack's archives. DEVILUTIONX_HD_PACK names a folder (its loose files, and its *.hdpk archives in name order
 * under them) or one archive (nothing loose). Archives open for the same pack are kept while they are unchanged on disk (PackScale, Init).
 */
void OpenPack(const std::string &pack)
{
	std::vector<std::string> files;
	LooseFiles = DirectoryExists(pack);
	PackDir = pack;
	if (LooseFiles) {
		while (PackDir.size() > 1 && (PackDir.back() == '/' || PackDir.back() == '\\'))
			PackDir.pop_back();
		for (const std::string &name : ListFiles(PackDir.c_str())) {
			if (name.size() > 5 && name.compare(name.size() - 5, 5, ".hdpk") == 0 && name[0] != '.') files.push_back(PackDir + "/" + name);
		}
		std::sort(files.begin(), files.end());
	} else {
		files.push_back(pack);
	}
	bool same = ArchivesOf == pack && Archives.size() == files.size();
	for (size_t i = 0; same && i < files.size(); ++i)
		same = Archives[i]->Path() == files[i] && Archives[i]->Unchanged();
	if (same) return;
	Archives.clear();
	ArchivesOf = pack;
	for (const std::string &file : files) {
		auto archive = std::make_unique<Archive>();
		if (!archive->Open(file)) continue;
		LogInfo("HD: archive {} ({} entries)", file, archive->Size());
		Archives.push_back(std::move(archive));
	}
}

/** An image's pixels from an Img8 archive entry, kept as StorePixels keeps a surface's. */
void StoreImg8(const Img8Image &pic, bool keepClear, HdImage &img)
{
	img.w = static_cast<int>(pic.width);
	img.h = static_cast<int>(pic.height);
	img.px.clear();
	img.idx.clear();
	img.colours.clear();
	std::vector<uint32_t> colours(pic.colourCount);
	for (size_t i = 0; i < colours.size(); ++i) {
		const uint32_t c = pic.Colour(i);
		colours[i] = keepClear || (c >> 24) != 0 ? c : 0U;
	}
	const size_t n = static_cast<size_t>(pic.width) * pic.height;
	img.colours = std::move(colours);
	img.idx.assign(pic.indices, pic.indices + n);
}

/** Whether the folder ``folder``'s key ``key`` has the frame ``path`` ("plrgfx/warrior/wls/wlsas/0.3.png"): its render.json lists it. */
bool KitHasFrame(const HeroArtFolder &folder, const std::string &key, const std::string &path)
{
	const size_t frameAt = path.rfind('/');
	if (frameAt == std::string::npos) return false;
	const auto kits = folder.kits.find(key);
	if (kits == folder.kits.end()) return false;
	const auto kit = kits->second.find(path.substr(0, frameAt));
	if (kit == kits->second.end()) return false;
	unsigned group = 0, frame = 0;
	char tail[8] = {};
	if (std::sscanf(path.c_str() + frameAt + 1, "%u.%u.%4s", &group, &frame, tail) != 3 || std::strcmp(tail, "png") != 0) return false;
	return group < 8 && (kit->second.dirs & (1U << group)) != 0 && frame < kit->second.frames;
}

/**
 * A composed hero frame, "layered/<weapon keys>/<shield keys>/plrgfx/<path>/<group>.<frame>.png" (see "layers <dir>" in hd.hpp): its body, the
 * set's frame "sprite/plrgfx/<path>/<group>.<frame>.png" (which the pack must have), and per hand the first of its keys (a comma-separated list,
 * most specific first; "-" for none) whose layer folder has the frame, "layers/<key>/plrgfx/...". False when the body is missing or no key has
 * a layer for the frame (then the set's frame is drawn as it is).
 */
bool LayersOf(const std::string &file, std::string &body, std::vector<std::string> &layers)
{
	layers.clear();
	const size_t weaponAt = 8; // after "layered/"
	const size_t shieldAt = file.find('/', weaponAt);
	if (shieldAt == std::string::npos) return false;
	const size_t pathAt = file.find('/', shieldAt + 1);
	if (pathAt == std::string::npos) return false;
	const std::string path = file.substr(pathAt + 1); // "plrgfx/..."
	if (path.compare(0, 7, "plrgfx/") != 0) return false;
	body = "sprite/" + path;
	if (Manifest.count(body) == 0) return false;
	for (const auto &[from, to] : { std::pair { weaponAt, shieldAt }, std::pair { shieldAt + 1, pathAt } }) {
		const std::string keys = file.substr(from, to - from);
		for (size_t at = 0; at < keys.size();) {
			size_t end = keys.find(',', at);
			if (end == std::string::npos) end = keys.size();
			const std::string key = keys.substr(at, end - at);
			if (key != "-" && KitHasFrame(LayerFolder, key, path)) {
				layers.push_back(LayerFolder.prefix + key + "/" + path);
				break;
			}
			at = end + 1;
		}
	}
	return !layers.empty();
}

/**
 * A composed monster frame, "vlayered/<key>.<key>.../<mpq path>[@<swap>]/<group>.<frame>.png" (see "look" in hd.hpp): its body,
 * "sprite/<mpq path>[@<swap>]%body/<group>.<frame>.png" (which the pack must have), and per slot of the family's table whose key is not "-"
 * the slot's layer: the swap's own ("sprite/<mpq path>@<swap>%<slot>.<key>/..."), else the plain path's; a slot without one has none.
 */
bool LooksOf(const std::string &file, std::string &body, std::vector<std::string> &layers)
{
	layers.clear();
	const size_t comboAt = 9; // after "vlayered/"
	const size_t pathAt = file.find('/', comboAt);
	const size_t frameAt = file.rfind('/');
	if (pathAt == std::string::npos || frameAt <= pathAt) return false;
	const std::string stem = file.substr(pathAt + 1, frameAt - pathAt - 1); // "monsters/skelsd/sklsra@white"
	const std::string frame = file.substr(frameAt);
	const size_t dirAt = stem.rfind('/');
	if (dirAt == std::string::npos) return false;
	const auto table = LookTables.find(stem.substr(0, dirAt));
	if (table == LookTables.end()) return false;
	body = "sprite/" + stem + "%body" + frame;
	if (Manifest.count(body) == 0) return false;
	const size_t swapAt = stem.find('@', dirAt);
	const std::string plain = stem.substr(0, swapAt);
	size_t at = comboAt;
	for (const LookSlot &slot : table->second) {
		if (at > pathAt) return false; // (fewer keys than slots)
		size_t end = file.find('.', at);
		if (end == std::string::npos || end > pathAt) end = pathAt;
		const std::string key = file.substr(at, end - at);
		at = end + 1;
		if (key == "-") continue;
		const std::string own = "sprite/" + stem + "%" + slot.name + "." + key + frame;
		if (Manifest.count(own) != 0) {
			layers.push_back(own);
		} else if (swapAt != std::string::npos) {
			const std::string shared = "sprite/" + plain + "%" + slot.name + "." + key + frame;
			if (Manifest.count(shared) != 0) layers.push_back(shared);
		}
	}
	return at == pathAt + 1;
}

/**
 * Whether ``file`` is one of the pack's images, and the reference palette it was made against: the manifest's, a composed frame's body's, or
 * an item layer that its folder's render.json lists ("layers/<key>/plrgfx/<path>/<group>.<frame>.png"), with the palette of the weapon set's
 * frame it is laid over.
 */
bool PackImage(const std::string &file, std::string &palette);

/**
 * Stops the game: a draw the pack has art for found none for this picture (see "Art that is missing" in hd.hpp). ``what``: what was being drawn,
 * ``file``: the pack file looked for, ``reason``: why there is none. Through app_fatal (or the test's handler, SetMissingArtHandler).
 */
void MissingArt(const std::string &what, const std::string &file, const std::string &reason)
{
	const std::string message = "HD art missing: " + what + " -> " + file + " in " + PackDir + " (" + reason + ")";
	LogError("{}", message);
	if (MissingArtHook != nullptr) {
		MissingArtHook(message);
		return;
	}
	app_fatal(message);
}

/** What a sprite frame is, for MissingArt: "sprite monsters/skelbow/sklbws frame 3 dir 7" ("UI sprite ..." for the panels' and menus'). */
std::string SpriteWhat(const std::string &stem, const std::string &frameFile)
{
	unsigned group = 0, frame = 0;
	std::sscanf(frameFile.c_str(), "/%u.%u", &group, &frame);
	const bool ui = stem.compare(0, 14, "sprite/plrgfx/") != 0 && stem.compare(0, 16, "sprite/monsters/") != 0 && stem.compare(0, 15, "sprite/towners/") != 0
	    && stem.compare(0, 15, "sprite/objects/") != 0 && stem.compare(0, 13, "sprite/items/") != 0 && stem.compare(0, 16, "sprite/missiles/") != 0;
	return std::string(ui ? "UI sprite " : "sprite ") + stem.substr(7) + " frame " + std::to_string(frame) + " dir " + std::to_string(group);
}

/** Why the pack file ``file`` gives no picture to draw. Under ImagesMutex. */
std::string MissingReason(const std::string &file)
{
	std::string palette;
	if (!PackImage(file, palette)) return "file not found";
	std::vector<uint8_t> bytes;
	if (!LayeredFile(file) && !LookFile(file) && !ReadPackFile(file, bytes)) return "listed in hd.txt, file not found";
	const auto found = ImageIds.find(file);
	if (found == ImageIds.end() || found->second == 0) return "failed to load or decode";
	const HdImage &img = Images[found->second];
	if (img.failed || !img.resident) return "failed to load or decode";
	if (img.w <= 0 || img.h <= 0 || img.loW <= 0 || img.loH <= 0) return "wrong size: " + std::to_string(img.w) + " x " + std::to_string(img.h);
	return "not drawable";
}

bool PackImage(const std::string &file, std::string &palette)
{
	if (const auto entry = Manifest.find(file); entry != Manifest.end()) {
		palette = entry->second;
		return true;
	}
	if (LayeredFile(file)) { // the body's palette: the layers are made against it
		std::string body;
		std::vector<std::string> layers;
		if (!LayersOf(file, body, layers)) return false;
		palette = Manifest[body];
		return true;
	}
	if (LookFile(file)) {
		std::string body;
		std::vector<std::string> layers;
		if (!LooksOf(file, body, layers)) return false;
		palette = Manifest.find(body)->second;
		return true;
	}
	if (LayerFolder.kits.empty() || file.compare(0, LayerFolder.prefix.size(), LayerFolder.prefix) != 0) return false;
	const size_t keyAt = LayerFolder.prefix.size();
	const size_t keyEnd = file.find('/', keyAt);
	if (keyEnd == std::string::npos || !KitHasFrame(LayerFolder, file.substr(keyAt, keyEnd - keyAt), file.substr(keyEnd + 1))) return false;
	const auto generic = Manifest.find("sprite/" + file.substr(keyEnd + 1));
	palette = generic != Manifest.end() ? generic->second : HeldPalette;
	return true;
}

/** A PNG from a file (``path``) or from memory (``data``). */
SDL_Surface *LoadPng(const std::string &path, const std::vector<uint8_t> *data)
{
	// open and close the file here: IMG_LoadPNG(path) leaves its file open, one descriptor per HD image, until the process
	// runs out of them (Peter, 2026-11-01: crashed in the dungeon with "Too many open files")
#ifdef USE_SDL3
	SDL_IOStream *src = data != nullptr ? SDL_IOFromConstMem(data->data(), data->size()) : SDL_IOFromFile(path.c_str(), "rb");
	SDL_Surface *loaded = src != nullptr ? IMG_LoadPNG_IO(src) : nullptr;
	if (src != nullptr) SDL_CloseIO(src);
#else
	SDL_RWops *src = data != nullptr ? SDL_RWFromConstMem(data->data(), static_cast<int>(data->size())) : SDL_RWFromFile(path.c_str(), "rb");
	SDL_Surface *loaded = src != nullptr ? IMG_LoadPNG_RW(src) : nullptr;
	if (src != nullptr) SDL_RWclose(src);
#endif
	return loaded;
}

/** Adds the time from its making to its end to LoadMicros (and LoadMaxMicros). */
struct LoadTimer {
	std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
	~LoadTimer()
	{
		const auto us = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
		LoadMicros += us;
		for (uint32_t most = LoadMaxMicros; us > most && !LoadMaxMicros.compare_exchange_weak(most, us);) { }
	}
};

/** The companion normal+roughness PNG of the pack image ``file`` (``normal/<file>``) as RGBA bytes, w x h; false without one. */
bool ReadNormalRgba(const std::string &file, std::vector<uint8_t> &rgba, int &w, int &h)
{
	SDL_Surface *loaded = nullptr;
	const std::string normalFile = "normal/" + file;
	if (LooseFiles) {
		const std::string loosePath = PackDir + "/" + normalFile;
		if (FileExists(loosePath)) loaded = LoadPng(loosePath, nullptr);
	}
	if (loaded == nullptr) {
		const Archive *archive = nullptr;
		Archive::Entry entry;
		std::vector<uint8_t> bytes;
		if (ArchiveEntry(normalFile, archive, entry) && archive->Read(entry, bytes)) {
			if (entry.codec != Archive::Img8) loaded = LoadPng(normalFile, &bytes);
		}
	}
	if (loaded == nullptr) return false;
	SDL_Surface *conv = SDL_ConvertSurfaceFormat(loaded, SDL_PIXELFORMAT_RGBA32, 0);
	SDL_FreeSurface(loaded);
	if (conv == nullptr) return false;
	w = conv->w;
	h = conv->h;
	rgba.resize(static_cast<size_t>(w) * h * 4);
	for (int y = 0; y < h; ++y)
		std::memcpy(&rgba[static_cast<size_t>(y) * w * 4], static_cast<const uint8_t *>(conv->pixels) + static_cast<size_t>(y) * conv->pitch, static_cast<size_t>(w) * 4);
	SDL_FreeSurface(conv);
	return true;
}

/** Keeps the stored rows of the normal map ``rgba`` (the art's size, RGBA) as the art's compact 3-byte/px ``img.normalRgb``. */
void KeepNormalMap(const std::vector<uint8_t> &rgba, HdImage &img)
{
	img.normalRgb.resize(static_cast<size_t>(img.w) * img.storedRows * 3);
	for (int r = 0; r < img.storedRows; ++r) {
		const uint8_t *sRow = &rgba[static_cast<size_t>(img.storedTop + r) * img.w * 4];
		uint8_t *dRow = &img.normalRgb[static_cast<size_t>(r) * img.w * 3];
		for (int x = 0; x < img.w; ++x) {
			const uint8_t a = sRow[x * 4 + 3];
			if (a == 0) {
				dRow[x * 3] = 0;
				dRow[x * 3 + 1] = 0;
				dRow[x * 3 + 2] = 0;
			} else {
				const uint8_t nx = sRow[x * 4];
				const uint8_t ny = sRow[x * 4 + 1];
				dRow[x * 3] = (nx == 0 && ny == 0) ? 1 : nx;
				dRow[x * 3 + 1] = ny;
				dRow[x * 3 + 2] = sRow[x * 4 + 2];
			}
		}
	}
}

/**
 * Notes, per Scale x Scale block of a pillar's normal map, the share of its pixels that face up (nz > 0.85: the dynamic lights' floor
 * model; the rest the wall model). SampleBlockDynamicLit lights each HD pixel by both models in that share, the shares of the blocks round
 * it interpolated, so where a surface turns the light follows it smoothly instead of in blocks, and a noisy normal map makes no speckle.
 * Made once with the map: a block of one kind costs nothing.
 */
void KeepNormalKinds(HdImage &img)
{
	img.normalKinds.clear();
	const int n = Scale;
	if (n <= 0 || img.w % n != 0 || img.h % n != 0 || img.normalRgb.empty()) return;
	const int bw = img.w / n;
	const int bh = img.h / n;
	std::vector<uint16_t> up(static_cast<size_t>(bw) * bh, 0), all(static_cast<size_t>(bw) * bh, 0);
	for (int r = 0; r < img.storedRows; ++r) {
		const uint8_t *row = &img.normalRgb[static_cast<size_t>(r) * img.w * 3];
		const size_t at = static_cast<size_t>((img.storedTop + r) / n) * bw;
		for (int x = 0; x < img.w; ++x) {
			const uint8_t *rn = &row[x * 3];
			if (rn[0] == 0 && rn[1] == 0) continue;
			const float nx = rn[0] * (2.0f / 255.0f) - 1.0f, ny = rn[1] * (2.0f / 255.0f) - 1.0f;
			++all[at + x / n];
			if (nx * nx + ny * ny < 0.2775f) ++up[at + x / n]; // (nz > 0.85: nx^2 + ny^2 < 1 - 0.85^2)
		}
	}
	img.normalKinds.resize(up.size());
	for (size_t i = 0; i < up.size(); ++i)
		img.normalKinds[i] = all[i] == 0 ? 255 : static_cast<uint8_t>((up[i] * 250 + all[i] / 2) / all[i]);
	// A raised top: a block with an upright face of the pillar below it in its column, that face off the floor diamond (a wall's cap over its
	// face, a bone ridge). A top over ground only (a dirt fill's, a cave's) is not.
	img.normalRaised.assign(up.size(), 0);
	for (int bx = 0; bx < bw; ++bx) {
		bool wallBelow = false;
		for (int by = bh - 1; by >= 0; --by) {
			const size_t i = static_cast<size_t>(by) * bw + bx;
			img.normalRaised[i] = wallBelow ? 1 : 0;
			const float up2 = static_cast<float>(bh - by) - 0.5f; // (original pixels up from the bottom row, at the block's centre)
			const bool onDiamond = std::abs(bx + 0.5f - 32.0f) * (1.0f / 32.0f) + std::abs(up2 - 16.0f) * (1.0f / 16.0f) <= 1.0f;
			if (!onDiamond && img.normalKinds[i] != 255 && img.normalKinds[i] < 125) wallBelow = true;
		}
	}
}

/**
 * Loads an optional companion normal+roughness PNG from ``normal/<file>`` into compact 3-byte/px ``img.normalRgb``. A composed frame has no
 * file of its own: its normal map is the one ComposeLayers laid from its pieces' (``img.laidNormal``).
 */
void LoadNormalMap(const std::string &file, HdImage &img)
{
	img.normalRgb.clear();
	img.normalKinds.clear();
	img.normalRaised.clear();
	std::vector<uint8_t> composed;
	composed.swap(img.laidNormal);
	if (img.w <= 0 || img.h <= 0 || img.storedRows <= 0) return;
	if (!composed.empty()) {
		if (composed.size() == static_cast<size_t>(img.w) * img.h * 4) KeepNormalMap(composed, img);
		return;
	}
	if (file.compare(0, 3, "fx/") == 0) return;
	const bool eligible = file.compare(0, 5, "tile/") == 0 || file.compare(0, 5, "prop/") == 0
	    || file.compare(0, 7, "sprite/") == 0 || file.compare(0, 5, "held/") == 0 || file.compare(0, 6, "pairs/") == 0;
	if (!eligible) return;
	std::vector<uint8_t> rgba;
	int w = 0, h = 0;
	if (!ReadNormalRgba(file, rgba, w, h)) return;
	if (w == img.w && h == img.h) {
		KeepNormalMap(rgba, img);
		if (file.compare(0, 5, "tile/") == 0) KeepNormalKinds(img);
	} else {
		LogWarn("HD: ignoring normal map normal/{} ({}x{} does not match albedo {}x{})", file, w, h, img.w, img.h);
	}
}

/**
 * Loads an optional companion cycle map from ``cycle/<file>`` (a level's pillars and props only) into ``img.cycle``: per HD pixel, the palette
 * index whose colour cycling the art follows there, the red channel of a picture the art's size (0, or clear: the pixel doesn't cycle). Left
 * empty without one, or when it names no index.
 */
void LoadCycleMap(const std::string &file, HdImage &img)
{
	std::vector<uint8_t>().swap(img.cycle);
	if (img.w <= 0 || img.h <= 0 || img.storedRows <= 0) return;
	if (file.compare(0, 5, "tile/") != 0 && file.compare(0, 5, "prop/") != 0) return;
	const std::string cycleFile = "cycle/" + file;
	std::vector<uint8_t> values;
	int w = 0, h = 0;
	SDL_Surface *loaded = nullptr;
	if (LooseFiles) {
		const std::string loosePath = PackDir + "/" + cycleFile;
		if (FileExists(loosePath)) loaded = LoadPng(loosePath, nullptr);
	}
	if (loaded == nullptr) {
		const Archive *archive = nullptr;
		Archive::Entry entry;
		std::vector<uint8_t> bytes;
		if (!ArchiveEntry(cycleFile, archive, entry) || !archive->Read(entry, bytes)) return;
		if (entry.codec == Archive::Img8) {
			Img8Image pic;
			if (!ParseImg8(bytes, pic)) return;
			w = static_cast<int>(pic.width);
			h = static_cast<int>(pic.height);
			values.resize(static_cast<size_t>(w) * h);
			for (size_t i = 0; i < values.size(); ++i) {
				const uint32_t c = pic.indices[i] < pic.colourCount ? pic.Colour(pic.indices[i]) : 0;
				values[i] = (c >> 24) == 0 ? 0 : static_cast<uint8_t>((c >> 16) & 0xFF);
			}
		} else {
			loaded = LoadPng(cycleFile, &bytes);
			if (loaded == nullptr) return;
		}
	}
	if (loaded != nullptr) {
		SDL_Surface *rgba = SDL_ConvertSurfaceFormat(loaded, SDL_PIXELFORMAT_RGBA32, 0);
		SDL_FreeSurface(loaded);
		if (rgba == nullptr) return;
		w = rgba->w;
		h = rgba->h;
		values.resize(static_cast<size_t>(w) * h);
		const auto *src = static_cast<const uint8_t *>(rgba->pixels);
		for (int y = 0; y < h; ++y) {
			const uint8_t *row = src + static_cast<size_t>(y) * rgba->pitch;
			for (int x = 0; x < w; ++x)
				values[static_cast<size_t>(y) * w + x] = row[x * 4 + 3] == 0 ? 0 : row[x * 4];
		}
		SDL_FreeSurface(rgba);
	}
	if (w != img.w || h != img.h || values.size() != static_cast<size_t>(w) * h) {
		LogWarn("HD: ignoring cycle map {} ({}x{} does not match the art's {}x{})", cycleFile, w, h, img.w, img.h);
		return;
	}
	const auto first = values.begin() + static_cast<ptrdiff_t>(img.storedTop) * w;
	const auto last = first + static_cast<ptrdiff_t>(img.storedRows) * w;
	if (std::all_of(first, last, [](uint8_t v) { return v == 0; })) return;
	img.cycle.assign(first, last);
}

/**
 * Whether the art marks its baked ground shadow: any pixel pure black of alpha ShadowMarkAlpha (the shadow baker's mark; no unmarked art of
 * the world has one) makes those pixels the shadow and every other opaque pixel the figure (OutlineMask). Font glyphs are never marked.
 */
void MarkedShadow(const std::string &file, HdImage &img)
{
	img.shadowMarked = false;
	img.shadowIndex = -1;
	std::vector<uint8_t>().swap(img.shadowMask);
	if (file.rfind("sprite/fonts/", 0) == 0) return;
	// The mark is only a mark: the shadow's pixels become opaque black, as the shadow was before it, so every way of drawing the art draws
	// them as before; which pixels they are is kept aside (OutlineMask, SampleBlock)
	constexpr uint32_t Mark = static_cast<uint32_t>(ShadowMarkAlpha) << 24;
	if (!img.idx.empty()) {
		const auto found = std::find(img.colours.begin(), img.colours.end(), Mark);
		if (found == img.colours.end()) return;
		*found = 0xFF000000U;
		img.shadowIndex = static_cast<int16_t>(found - img.colours.begin());
		img.shadowMarked = true;
		return;
	}
	if (std::find(img.px.begin(), img.px.end(), Mark) == img.px.end()) return;
	img.shadowMask.assign(img.px.size(), 0);
	for (size_t i = 0; i < img.px.size(); ++i) {
		if (img.px[i] != Mark) continue;
		img.px[i] = 0xFF000000U;
		img.shadowMask[i] = 1;
	}
	img.shadowMarked = true;
}

/** Whether the pixel ``i`` of marked art (MarkedShadow) is its shadow's. */
bool IsMarkedShadow(const HdImage &img, size_t i)
{
	const size_t at = StoredAt(img, i);
	if (at == SIZE_MAX) return false; // (a clear row)
	return img.shadowIndex >= 0 ? img.idx[at] == static_cast<uint8_t>(img.shadowIndex) : !img.shadowMask.empty() && img.shadowMask[at] != 0;
}

bool ComposeLayers(const std::string &file, HdImage &img);
void FinishLoad(const std::string &file, const std::string &palette, bool keepClear, HdImage &img);

/** A monster frame of a look composed ahead (PreloadLooks) for the level now loaded: its pixels moved into ``img``. */
bool TakeLookAhead(const std::string &file, HdImage &img)
{
	const std::lock_guard<std::mutex> lock(LooksAheadMutex);
	const auto found = LooksAhead.find(file);
	if (found == LooksAhead.end()) return false;
	const bool current = found->second.first == LooksGeneration.load();
	if (current) img = std::move(found->second.second);
	LooksAhead.erase(found);
	if (current) ++LooksTaken;
	return current;
}

/** Loads the pixels of the pack image ``file``: its loose file when there is one, else its archive entry (a composed frame: ComposeLayers). */
bool LoadImage(const std::string &file, const std::string &palette, HdImage &img)
{
	const LoadTimer timer;
	if (LayeredFile(file)) {
		if (!ComposeLayers(file, img)) return false;
		FinishLoad(file, palette, false, img);
		return true;
	}
	if (LookFile(file)) {
		if (TakeLookAhead(file, img)) return true;
		if (!ComposeLayers(file, img)) return false;
		FinishLoad(file, palette, false, img);
		++LooksOnDraw;
		return true;
	}
	const bool keepClear = file.compare(0, 3, "fx/") == 0;
	const std::string path = PathOf(file);
	SDL_Surface *loaded = nullptr;
	if (LooseAllowed(file) && FileExists(path)) {
		loaded = LoadPng(path, nullptr);
		if (loaded == nullptr) {
			LogError("HD: can't load {}: {}", path, SDL_GetError());
			return false;
		}
	} else {
		const Archive *archive = nullptr;
		Archive::Entry entry;
		std::vector<uint8_t> bytes;
		if (!ArchiveEntry(file, archive, entry)) {
			LogError("HD: can't load {}: the pack has no such file", file);
			return false;
		}
		if (!archive->Read(entry, bytes)) return false;
		if (entry.codec == Archive::Img8) {
			Img8Image pic;
			if (!ParseImg8(bytes, pic)) {
				LogError("HD: can't load {} from {}: malformed", file, archive->Path());
				return false;
			}
			StoreImg8(pic, keepClear, img);
		} else {
			loaded = LoadPng(path, &bytes);
			if (loaded == nullptr) {
				LogError("HD: can't load {} from {}: {}", file, archive->Path(), SDL_GetError());
				return false;
			}
		}
	}
	if (loaded != nullptr) {
		SDL_Surface *argb = SDL_ConvertSurfaceFormat(loaded, SDL_PIXELFORMAT_ARGB8888, 0);
		SDL_FreeSurface(loaded);
		if (argb == nullptr) return false;
		img.w = argb->w;
		img.h = argb->h;
		StorePixels(argb, keepClear, img);
		SDL_FreeSurface(argb);
	}
	FinishLoad(file, palette, keepClear, img);
	return true;
}

/** What LoadImage does once an image's pixels are stored: its reference palette, the clear rows left out, the marked shadow, the counts. */
void FinishLoad(const std::string &file, const std::string &palette, bool keepClear, HdImage &img)
{
	if (!palette.empty()) {
		std::vector<uint8_t> pal;
		img.hasRef = ReadPackFile(palette, pal) && pal.size() >= img.ref.size();
		if (img.hasRef) std::copy_n(pal.begin(), img.ref.size(), img.ref.begin());
		img.townRef = img.hasRef && palette.size() >= 8 && palette.compare(palette.size() - 8, 8, "town.pal") == 0;
		if (img.townRef) {
			std::call_once(TownPalOnce, [&img]() {
				TownPal = img.ref;
				HaveTownPal.store(true, std::memory_order_release);
			});
		}
	}
	CropRows(img, keepClear);
	MarkedShadow(file, img);
	img.reach.clear();
	img.artSource.clear();
	img.outlineAlpha.clear();
	img.outlineReach.clear();
	LoadNormalMap(file, img);
	LoadCycleMap(file, img);
	img.bytes = 0;
	AddBytes(img, img.px.size() * sizeof(uint32_t) + img.idx.size() + img.colours.size() * sizeof(uint32_t) + img.normalRgb.size() + img.normalKinds.size() + img.normalRaised.size() + img.cycle.size() + img.shadowMask.size());
	img.resident = true;
	++LoadCount;
}

void ComputeReach(HdImage &img);
void ComputeArtSource(HdImage &img);
bool OnMainThread();
bool DecodeLater(const HdImage &img);
void QueueDecode(uint32_t id, bool urgent);

/**
 * What the first draws of an image loaded for draws to come (Decoder, LoadAhead) would work out on the main thread (its reach, its art
 * source indices), worked out where it was loaded. (Not for a level's or a monster type's preload: most of those images are never drawn.)
 */
void Precompute(HdImage &img)
{
	if (!img.resident || img.loW <= 0 || img.loH <= 0) return;
	if (img.reach.empty()) ComputeReach(img);
	if (img.hasRef && img.artSource.empty()) ComputeArtSource(img);
}

/** The pixels ``src`` loaded (LoadImage, off ImagesMutex) become those of ``dst``, which has none. Under ImagesMutex. */
void InstallPixels(HdImage &dst, HdImage &src)
{
	dst.w = src.w;
	dst.h = src.h;
	dst.loW = src.loW;
	dst.loH = src.loH;
	dst.boxed = src.boxed;
	dst.boxDx = src.boxDx;
	dst.boxDy = src.boxDy;
	dst.px = std::move(src.px);
	dst.idx = std::move(src.idx);
	dst.colours = std::move(src.colours);
	dst.storedTop = src.storedTop;
	dst.storedRows = src.storedRows;
	dst.cropped = src.cropped;
	dst.shadowMarked = src.shadowMarked;
	dst.shadowIndex = src.shadowIndex;
	dst.shadowMask = std::move(src.shadowMask);
	dst.normalRgb = std::move(src.normalRgb);
	dst.normalKinds = std::move(src.normalKinds);
	dst.normalRaised = std::move(src.normalRaised);
	dst.cycle = std::move(src.cycle);
	dst.hasRef = src.hasRef;
	dst.townRef = src.townRef;
	dst.ref = src.ref;
	dst.reach = std::move(src.reach);
	dst.artSource = std::move(src.artSource);
	dst.outlineAlpha.clear();
	dst.outlineReach.clear();
	RecordPaletteRef(dst.palette, dst);
	if (dst.lumaHist.empty()) dst.lumaHist = std::move(src.lumaHist);
	if (dst.artHist.empty()) dst.artHist = std::move(src.artHist);
	dst.bytes = src.bytes;
	src.bytes = 0;
	src.resident = false;
	dst.resident = true;
	dst.queued = false;
	dst.failed = false;
}

/** Lets go of an image's pixels (and reach): only on the main thread, while nothing on screen shows it (Collect). */
void Unload(HdImage &img)
{
	if (!img.resident) return;
	ResidentBytes -= img.bytes;
	img.bytes = 0;
	std::vector<uint32_t>().swap(img.px);
	std::vector<uint8_t>().swap(img.idx);
	std::vector<uint32_t>().swap(img.colours);
	std::vector<uint8_t>().swap(img.reach);
	std::vector<uint8_t>().swap(img.artSource);
	std::vector<uint8_t>().swap(img.outlineAlpha);
	std::vector<uint8_t>().swap(img.outlineReach);
	std::vector<uint8_t>().swap(img.normalRgb);
	std::vector<uint8_t>().swap(img.normalKinds);
	std::vector<uint8_t>().swap(img.normalRaised);
	std::vector<uint8_t>().swap(img.cycle);
	std::vector<uint8_t>().swap(img.shadowMask);
	img.resident = false;
	++UnloadCount;
}

/** One more holder of the image ``id``. */
void Hold(uint32_t id)
{
	if (id != 0) ++Images[id].refs;
}

/** One holder fewer: an image nothing holds goes to PendingRelease. */
void LetGo(uint32_t id)
{
	if (id == 0 || Images[id].refs == 0) return;
	HdImage &img = Images[id];
	if (--img.refs != 0) return;
	img.letGoView = ViewClock.load(std::memory_order_relaxed);
	img.letGoPresent = UseClock.load(std::memory_order_relaxed);
	if (!img.pending) {
		img.pending = true;
		PendingRelease.push_back(id);
	}
}

std::string ReadPngText(const std::string &path, std::string_view keyword);

/** The tEXt chunk ``keyword`` of the pack image ``file``: its loose file's, else its archive entry's (kept in the archive's index). */
std::string PackText(const std::string &file, std::string_view keyword)
{
	if (LooseAllowed(file)) {
		const std::string path = PathOf(file);
		if (FileExists(path)) return ReadPngText(path, keyword);
	}
	const Archive *archive = nullptr;
	Archive::Entry entry;
	return ArchiveEntry(file, archive, entry) ? Archive::Text(entry, keyword) : std::string();
}

/**
 * A sprite frame's art may cover more than the sprite (a raised sword's tip above it, a foot below): its tEXt chunk "hdbox" =
 * "<dx> <dy> <w> <h>" is then the rectangle the picture covers, in original pixels relative to the sprite's top-left.
 */
void ReadBox(const std::string &file, HdImage &img)
{
	const std::string text = PackText(file, "hdbox");
	if (text.empty()) return;
	constexpr int Most = 4096;
	int dx = 0, dy = 0, w = 0, h = 0;
	std::istringstream words(text);
	if (!(words >> dx >> dy >> w >> h) || w <= 0 || h <= 0 || w > Most || h > Most || std::abs(dx) > Most || std::abs(dy) > Most) {
		LogError("HD: {} doesn't say what it covers (tEXt hdbox \"{}\")", file, text);
		return;
	}
	img.boxed = true;
	img.boxDx = dx;
	img.boxDy = dy;
	img.loW = w;
	img.loH = h;
}

/** The pixels of the pack image ``file`` as 0xAARRGGBB, w x h: its loose file when there is one, else its archive entry (a layer of a composed frame). */
bool DecodeArgb(const std::string &file, std::vector<uint32_t> &px, int &w, int &h)
{
	const std::string path = PathOf(file);
	SDL_Surface *loaded = nullptr;
	if (LooseAllowed(file) && FileExists(path)) {
		loaded = LoadPng(path, nullptr);
	} else {
		const Archive *archive = nullptr;
		Archive::Entry entry;
		std::vector<uint8_t> bytes;
		if (!ArchiveEntry(file, archive, entry) || !archive->Read(entry, bytes)) return false;
		if (entry.codec == Archive::Img8) {
			Img8Image pic;
			if (!ParseImg8(bytes, pic)) return false;
			w = static_cast<int>(pic.width);
			h = static_cast<int>(pic.height);
			px.resize(static_cast<size_t>(w) * h);
			for (size_t i = 0; i < px.size(); ++i)
				px[i] = pic.Colour(pic.indices[i]);
			return true;
		}
		loaded = LoadPng(path, &bytes);
	}
	if (loaded == nullptr) return false;
	SDL_Surface *argb = SDL_ConvertSurfaceFormat(loaded, SDL_PIXELFORMAT_ARGB8888, 0);
	SDL_FreeSurface(loaded);
	if (argb == nullptr) return false;
	w = argb->w;
	h = argb->h;
	px.resize(static_cast<size_t>(w) * h);
	for (int y = 0; y < h; ++y)
		std::memcpy(&px[static_cast<size_t>(y) * w], static_cast<const uint8_t *>(argb->pixels) + static_cast<size_t>(y) * argb->pitch, static_cast<size_t>(w) * 4);
	SDL_FreeSurface(argb);
	return true;
}

/**
 * ``src`` laid over ``dst`` (0xAARRGGBB) without making a colour of its own, so a composed frame has only its layers' colours (the hero
 * renders' fixed palette split keeps those at 256 or fewer: body 127, weapon 64, shield 63, transparent and the shadow mark shared) and stays
 * 8-bit (StorePixels): ``src`` where it is opaque or nothing is under it, else the more opaque of the two (a translucent edge of an item over
 * the body: the body).
 */
bool PickTakes(uint32_t dst, uint32_t src)
{
	if (src == static_cast<uint32_t>(ShadowMarkAlpha) << 24) return (dst >> 24) == 0; // a marked shadow's pixel: under every figure, and a shadow over a shadow stays one
	const uint32_t sa = src >> 24, da = dst >> 24;
	if (sa == 0) return false;
	if (sa == 255 || da == 0) return true;
	return sa >= da;
}

uint32_t Pick(uint32_t dst, uint32_t src)
{
	return PickTakes(dst, src) ? src : dst;
}

/**
 * The pixels of a composed hero frame (see "layers <dir>" in hd.hpp): the body and the layers of the items in its hands (LayersOf), each where
 * its own box puts it ("hdbox", else the sprite's rectangle), laid over each other in the order their "hdlayer" chunks give ("<hand> <order>":
 * the body is 0, a layer below 0 goes under it; without the chunk the weapon's is 1 and the shield's 2), at the body's resolution. The frame
 * covers the union of their boxes (a box of its own where that is not the sprite's rectangle). The layers are made with the body held out
 * (cut away where the body is in front of the item), so laying them over it is exact; their order only matters where they overlap each other.
 * They are laid without blending (Pick), so the frame has only their colours.
 * Their normal maps (``normal/<piece>``, each the size of its piece) are laid the same way: each pixel's normal is that of the piece whose
 * colour won the pixel, none where that piece has no normal map (``img.laidNormal``; LoadNormalMap keeps it).
 */
bool ComposeLayers(const std::string &file, HdImage &img)
{
	std::string body;
	std::vector<std::string> layers;
	if (!(LookFile(file) ? LooksOf(file, body, layers) : LayersOf(file, body, layers))) return false;
	const int spriteW = img.spriteW > 0 ? img.spriteW : img.loW, spriteH = img.spriteH > 0 ? img.spriteH : img.loH;
	if (spriteW <= 0 || spriteH <= 0) return false;
	struct Piece {
		std::vector<uint32_t> px;
		std::vector<uint8_t> normal; ///< its normal map (RGBA, w x h), empty without one
		int w = 0, h = 0;
		int dx = 0, dy = 0, bw = 0, bh = 0; ///< the rectangle it covers, in original pixels relative to the sprite's top-left
		int order = 0;
		size_t index = 0;
	};
	std::vector<Piece> pieces(1 + layers.size());
	for (size_t i = 0; i < pieces.size(); ++i) {
		const std::string &name = i == 0 ? body : layers[i - 1];
		Piece &p = pieces[i];
		p.index = i;
		if (!DecodeArgb(name, p.px, p.w, p.h) || p.w <= 0 || p.h <= 0) {
			LogError("HD: can't load {} for {}", name, file);
			if (i == 0) return false;
			p.w = p.h = 0;
			continue;
		}
		int nw = 0, nh = 0;
		if (ReadNormalRgba(name, p.normal, nw, nh) && (nw != p.w || nh != p.h)) {
			LogWarn("HD: ignoring normal map normal/{} ({}x{} does not match albedo {}x{})", name, nw, nh, p.w, p.h);
			p.normal.clear();
		}
		HdImage box;
		box.loW = spriteW;
		box.loH = spriteH;
		ReadBox(name, box);
		p.dx = box.boxDx;
		p.dy = box.boxDy;
		p.bw = box.loW;
		p.bh = box.loH;
		if (i == 0) continue;
		p.order = static_cast<int>(i);
		std::istringstream words(PackText(name, "hdlayer"));
		std::string hand;
		int order = 0;
		if (words >> hand >> order) p.order = order;
	}
	pieces.erase(std::remove_if(pieces.begin(), pieces.end(), [](const Piece &p) { return p.w == 0; }), pieces.end());
	std::stable_sort(pieces.begin(), pieces.end(), [](const Piece &a, const Piece &b) { return a.order != b.order ? a.order < b.order : a.index < b.index; });
	const Piece &b = *std::find_if(pieces.begin(), pieces.end(), [](const Piece &p) { return p.index == 0; });
	int x0 = b.dx, y0 = b.dy, x1 = b.dx + b.bw, y1 = b.dy + b.bh;
	for (const Piece &p : pieces) {
		x0 = std::min(x0, p.dx);
		y0 = std::min(y0, p.dy);
		x1 = std::max(x1, p.dx + p.bw);
		y1 = std::max(y1, p.dy + p.bh);
	}
	const double fx = static_cast<double>(b.w) / b.bw, fy = static_cast<double>(b.h) / b.bh; // HD pixels per original pixel: the body's
	const int w = static_cast<int>(std::lround((x1 - x0) * fx)), h = static_cast<int>(std::lround((y1 - y0) * fy));
	if (w <= 0 || h <= 0 || w > 16384 || h > 16384) return false;
	std::vector<uint32_t> out(static_cast<size_t>(w) * h, 0U);
	const bool normals = std::any_of(pieces.begin(), pieces.end(), [](const Piece &p) { return !p.normal.empty(); });
	std::vector<uint8_t> normal(normals ? static_cast<size_t>(w) * h * 4 : 0, 0);
	std::vector<int> cols(w), rows(h);
	for (const Piece &p : pieces) {
		// which of the piece's pixels each output pixel shows (its centre, in original pixels, into the piece's rectangle), -1 outside it
		for (int x = 0; x < w; ++x) {
			const double u = x0 + (x + 0.5) / fx - p.dx;
			const int c = static_cast<int>(std::floor(u * p.w / p.bw));
			cols[x] = u >= 0 && c >= 0 && c < p.w ? c : -1;
		}
		for (int y = 0; y < h; ++y) {
			const double v = y0 + (y + 0.5) / fy - p.dy;
			const int r = static_cast<int>(std::floor(v * p.h / p.bh));
			rows[y] = v >= 0 && r >= 0 && r < p.h ? r : -1;
		}
		for (int y = 0; y < h; ++y) {
			if (rows[y] < 0) continue;
			const uint32_t *src = &p.px[static_cast<size_t>(rows[y]) * p.w];
			uint32_t *dst = &out[static_cast<size_t>(y) * w];
			const uint8_t *nSrc = p.normal.empty() ? nullptr : &p.normal[static_cast<size_t>(rows[y]) * p.w * 4];
			uint8_t *nDst = normals ? &normal[static_cast<size_t>(y) * w * 4] : nullptr;
			for (int x = 0; x < w; ++x) {
				if (cols[x] < 0 || !PickTakes(dst[x], src[cols[x]])) continue;
				dst[x] = src[cols[x]];
				if (nDst == nullptr) continue;
				if (nSrc != nullptr)
					std::memcpy(&nDst[x * 4], &nSrc[cols[x] * 4], 4);
				else
					std::memset(&nDst[x * 4], 0, 4); // the winning piece has no normal map: none here
			}
		}
	}
	SDL_Surface *argb = SDL_CreateRGBSurfaceWithFormatFrom(out.data(), w, h, 32, w * 4, SDL_PIXELFORMAT_ARGB8888);
	if (argb == nullptr) return false;
	img.w = w;
	img.h = h;
	StorePixels(argb, false, img);
	SDL_FreeSurface(argb);
	img.laidNormal = std::move(normal);
	img.boxed = x0 != 0 || y0 != 0 || x1 != spriteW || y1 != spriteH;
	img.boxDx = img.boxed ? x0 : 0;
	img.boxDy = img.boxed ? y0 : 0;
	img.loW = x1 - x0;
	img.loH = y1 - y0;
	if (!LookFile(file)) { // (a look's are counted by who made it: LooksMadeAhead, LooksOnDraw)
		++ComposedLoads;
		if (!img.idx.empty()) ++ComposedIndexed;
	}
	return true;
}

/** The pixels of an image that were let go, loaded again (the file may have changed since; what it covers stays as first read). */
bool Reload(uint32_t id)
{
	HdImage &img = Images[id];
	std::string palette;
	if (PackImage(img.file, palette) && LoadImage(img.file, palette, img)) {
		RecordPaletteRef(img.palette, img);
		return true;
	}
	img.w = img.h = 0;
	img.failed = true;
	return false;
}
/** A level's own sprite drawn as part of its walls and arches ("sprite/levels/...", "sprite/nlevels/..."; a tavern's patrons are figures). */
bool LevelArtFile(std::string_view file)
{
	return (file.rfind("sprite/levels/", 0) == 0 || file.rfind("sprite/nlevels/", 0) == 0) && file.find("/patrons/") == std::string_view::npos;
}

/** An image of the pack file ``file`` (PackImage: its reference palette ``palette``) for a sprite of ``loW`` x ``loH``, its pixels not loaded. */
HdImage DescribeImage(const std::string &file, const std::string &palette, int loW, int loH)
{
	HdImage img;
	img.loW = img.spriteW = loW; // (before the load: a composed frame's box is worked out over the sprite's own rectangle)
	img.loH = img.spriteH = loH;
	img.file = file;
	const auto key = PaletteKeys.emplace(palette, static_cast<uint32_t>(PaletteKeys.size()));
	img.palette = key.first->second;
	PaletteCount = static_cast<uint32_t>(PaletteKeys.size());
	const bool held = HeroArtFile(file); // a hero's art (a layer, or composed)
	const bool look = LookFile(file);    // a monster's look (composed)
	for (const char *world : { "sprite/monsters/", "sprite/plrgfx/", "sprite/towners/", "sprite/items/", "sprite/objects/", "sprite/missiles/", "sprite/levels/", "sprite/nlevels/", "tile/", "prop/" })
		img.world = img.world || held || look || file.rfind(world, 0) == 0;
	for (const char *figure : { "sprite/monsters/", "sprite/plrgfx/", "sprite/towners/" })
		img.figure = img.figure || held || look || file.rfind(figure, 0) == 0;
	// a tavern's patron (a town decoration, sprite/levels/<town>/patrons/...) is a seated hero: lit as one
	img.figure = img.figure || (file.rfind("sprite/levels/", 0) == 0 && file.find("/patrons/") != std::string::npos);
	img.monster = look || file.rfind("sprite/monsters/", 0) == 0;
	img.font = file.rfind("sprite/fonts/", 0) == 0;
	img.isTile = file.rfind("tile/", 0) == 0;
	img.isProp = file.rfind("prop/", 0) == 0;
	img.levelArt = LevelArtFile(file);
	if (file.compare(0, 7, "sprite/") == 0 || (held && !LayeredFile(file))) {
		ReadBox(file, img); // (a composed frame's box is its layers')
		const std::string extras = PackText(file, "hdextras");
		img.hasShadow2 = extras.find("shadow2") != std::string::npos;
	}
	img.lastUse = UseClock.load(std::memory_order_relaxed);
	return img;
}

/** Whether held art can be added to Images on this thread: on any but the main thread only where it doesn't reallocate (see AddImage). */
bool RoomForHeld()
{
	return OnMainThread() || Images.capacity() >= Manifest.size() + 2 + HeldImageCount;
}

/** Adds ``img`` (DescribeImage) to Images and ImageIds: its id. Under ImagesMutex. */
uint32_t AddImage(HdImage &&img)
{
	if (HeroArtFile(img.file) || LookFile(img.file)) { // (a look's frames: added by the main thread drawing a monster, as held art)
		// Images is reserved for the manifest so that it never reallocates while Compose reads it: the level loader thread adds the
		// manifest's images while the main thread composes the loading screen. Held art is added by the main thread drawing a hero in the game
		// view, which grows Images here keeping room for the whole manifest besides, and by the level loader only where that room is left
		// (RoomForHeld)
		++HeldImageCount;
		const size_t need = Manifest.size() + 1 + HeldImageCount;
		if (Images.capacity() < need) {
			WaitForCompose(); // (it reads Images)
			Images.reserve(need + 16384);
		}
	}
	const std::string file = img.file;
	RecordPaletteRef(img.palette, img);
	Images.push_back(std::move(img));
	const auto id = static_cast<uint32_t>(Images.size() - 1);
	ImageIds.emplace(file, id);
	if (DumpIds) std::ofstream(DumpDir + "/ids.txt", std::ios::app) << id << ' ' << file << '\n';
	return id;
}

/**
 * The image of the pack file ``file``, its pixels loaded; 0 when the pack has none. Under ImagesMutex. On the main thread during play its
 * pixels may be loading in the background instead (DecodeLater): the draw then shows something else (EnsureResident).
 */
uint32_t ImageId(const std::string &file, int loW, int loH)
{
	const auto found = ImageIds.find(file);
	if (found != ImageIds.end()) {
		const uint32_t known = found->second;
		if (known != 0 && !Images[known].resident) {
			if (Images[known].failed) return 0;
			if (DecodeLater(Images[known])) {
				QueueDecode(known, true);
				return known;
			}
			if (!Reload(known)) return 0;
		}
		if (known != 0) {
			Images[known].lastUse = UseClock.load(std::memory_order_relaxed);
			Images[known].untouched = false;
			if (Images[known].resident) RecordPaletteRef(Images[known].palette, Images[known]);
		}
		return known;
	}
	uint32_t id = 0;
	std::string palette;
	if (PackImage(file, palette)) {
		HdImage img = DescribeImage(file, palette, loW, loH);
		const bool later = DecodeLater(img);
		if (later || LoadImage(file, palette, img)) {
			id = AddImage(std::move(img));
			if (later) QueueDecode(id, true);
			return id;
		}
	}
	ImageIds.emplace(file, id);
	return id;
}

/**
 * Whether the pixels of the image ``id`` are loaded, loading them if not: now, or, on the main thread during play (DecodeLater), by the
 * Decoder, the draw showing something else meanwhile (its sprite's other art, else the 1997 sprite). Under ImagesMutex.
 */
bool EnsureResident(uint32_t id)
{
	HdImage &img = Images[id];
	if (img.resident) return true;
	if (img.failed) return false;
	if (DecodeLater(img)) {
		QueueDecode(id, true);
		++PendingDraws;
		return false;
	}
	return Reload(id);
}

/**
 * Whether the pixels of ``id`` are loaded for a draw now, loading them at once if not: a sprite or pillar is never drawn as a hole, nor as the
 * 1997 picture, while its art loads. Only composed art (a hero's frame with what it holds, a monster's look: ComposeLayers) is left to the
 * Decoder during play (DecodeLater), its draw showing the art it is composed over meanwhile (the hero's set, the monster type's). False when
 * the art can't be loaded (DrawSprite then draws the next art it has). Under ImagesMutex.
 */
bool ResidentForDraw(uint32_t id)
{
	HdImage &img = Images[id];
	if (img.resident) {
		RecordPaletteRef(img.palette, img);
		return true;
	}
	if (img.failed) return false;
	if ((LayeredFile(img.file) || LookFile(img.file)) && DecodeLater(img)) return EnsureResident(id);
	return Reload(id);
}

/** A picture the Decoder loads: Images[id], asked for while DecodeGeneration was ``generation``. */
struct DecodeJob {
	uint32_t id = 0;
	uint32_t generation = 0;
};

/**
 * Loads the pictures the main thread's draws find missing during play (EnsureResident: first, in the order asked) and those asked for ahead of
 * their draws (LoadAhead: after), on threads of its own (DEVILUTIONX_HD_DECODE_THREADS), so that no frame waits for an image to load.
 */
struct Decoder {
	std::mutex mtx;
	std::condition_variable cv;
	std::condition_variable idle;
	std::deque<DecodeJob> urgent;
	std::deque<DecodeJob> ahead;
	size_t busy = 0;
	bool stop = false;
	std::vector<std::thread> threads;

	explicit Decoder(size_t n)
	{
		for (size_t i = 0; i < n; ++i) {
			threads.emplace_back([this]() {
			// below the game's threads: what the main thread and the compose threads need comes first
#ifdef USE_SDL3
				SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_LOW);
#else
				SDL_SetThreadPriority(SDL_THREAD_PRIORITY_LOW);
#endif
				Loop();
			});
		}
	}

	void Add(DecodeJob job, bool first)
	{
		{
			const std::lock_guard<std::mutex> lk(mtx);
			(first ? urgent : ahead).push_back(job);
		}
		cv.notify_one();
	}

	void Loop()
	{
		for (;;) {
			DecodeJob job;
			bool isAhead = false;
			{
				std::unique_lock<std::mutex> lk(mtx);
				cv.wait(lk, [&]() { return stop || !urgent.empty() || !ahead.empty(); });
				if (stop) return;
				isAhead = urgent.empty();
				std::deque<DecodeJob> &from = isAhead ? ahead : urgent;
				job = from.front();
				from.pop_front();
				++busy;
			}
			Decode(job, isAhead);
			{
				const std::lock_guard<std::mutex> lk(mtx);
				--busy;
			}
			idle.notify_all();
		}
	}

	static void Decode(const DecodeJob &job, bool isAhead)
	{
		std::string file;
		std::string palette;
		HdImage loaded;
		{
			const std::lock_guard<std::mutex> lock(ImagesMutex);
			if (job.id >= Images.size()) return;
			HdImage &img = Images[job.id];
			if (!img.queued) return;
			if (job.generation != DecodeGeneration.load()) {
				img.queued = false;
				return;
			}
			// ahead of its draws, only within the budget (beyond it, it loads when drawn)
			if (img.resident || (isAhead && BudgetBytes != 0 && ResidentBytes.load(std::memory_order_relaxed) > BudgetBytes) || !PackImage(img.file, palette)) {
				img.queued = false;
				return;
			}
			file = img.file;
			loaded.loW = img.loW;
			loaded.loH = img.loH;
			loaded.spriteW = img.spriteW;
			loaded.spriteH = img.spriteH;
			loaded.boxed = img.boxed;
			loaded.boxDx = img.boxDx;
			loaded.boxDy = img.boxDy;
		}
		const bool ok = LoadImage(file, palette, loaded);
		if (ok) Precompute(loaded);
		const std::lock_guard<std::mutex> lock(ImagesMutex);
		if (job.id >= Images.size()) {
			if (ok) Unload(loaded);
			return;
		}
		HdImage &img = Images[job.id];
		img.queued = false;
		const bool current = job.generation == DecodeGeneration.load();
		if (!current || img.resident || !ok) {
			if (ok) Unload(loaded);
			if (!ok && current && !img.resident) {
				img.failed = true;
				img.w = img.h = 0; // drawn as art without HD
			}
			return;
		}
		InstallPixels(img, loaded);
		img.lastUse = UseClock.load(std::memory_order_relaxed);
		img.untouched = isAhead;
		++DecodedCount;
	}

	/** Drops what isn't started (returned), and waits for what is. */
	std::vector<DecodeJob> Drop()
	{
		std::vector<DecodeJob> dropped;
		std::unique_lock<std::mutex> lk(mtx);
		dropped.assign(urgent.begin(), urgent.end());
		dropped.insert(dropped.end(), ahead.begin(), ahead.end());
		urgent.clear();
		ahead.clear();
		idle.wait(lk, [&]() { return busy == 0; });
		return dropped;
	}

	~Decoder()
	{
		{
			const std::lock_guard<std::mutex> lk(mtx);
			urgent.clear();
			ahead.clear();
			stop = true;
		}
		cv.notify_all();
		for (std::thread &t : threads)
			t.join();
	}
};

std::atomic<Decoder *> TheDecoder { nullptr }; ///< made at the first QueueDecode

Decoder &GetDecoder()
{
	static Decoder decoder(DecodeThreads);
	TheDecoder = &decoder;
	return decoder;
}

/** Asks the Decoder for the pixels of the image ``id`` (once; ``urgent``: a draw is missing them, else ahead of its draws). Under ImagesMutex. */
void QueueDecode(uint32_t id, bool urgent)
{
	HdImage &img = Images[id];
	if (img.queued || img.resident || img.failed) return;
	img.queued = true;
	GetDecoder().Add(DecodeJob { id, DecodeGeneration.load() }, urgent);
}

/** Drops the Decoder's work (Init: a pack is loaded again), waiting for what it is loading. */
void CancelDecodes()
{
	Decoder *decoder = TheDecoder.load();
	if (decoder == nullptr) return;
	++DecodeGeneration;
	const std::vector<DecodeJob> dropped = decoder->Drop();
	const std::lock_guard<std::mutex> lock(ImagesMutex);
	for (const DecodeJob &job : dropped)
		if (job.id < Images.size()) Images[job.id].queued = false;
}

/** The text of the PNG's tEXt chunk ``keyword`` (ahead of the pixel data), or nothing. */
std::string ReadPngText(const std::string &path, std::string_view keyword)
{
	std::ifstream in(path, std::ios::binary);
	char head[8];
	if (!in.read(head, 8)) return {};
	while (in.read(head, 8)) {
		const auto *b = reinterpret_cast<const uint8_t *>(head);
		const uint32_t size = (static_cast<uint32_t>(b[0]) << 24) | (static_cast<uint32_t>(b[1]) << 16) | (static_cast<uint32_t>(b[2]) << 8) | b[3];
		const std::string_view type(head + 4, 4);
		if (type == "IDAT" || type == "IEND") break;
		if (type != "tEXt" || size > 4096) {
			in.seekg(static_cast<std::streamoff>(size) + 4, std::ios::cur);
			continue;
		}
		std::string data(size, '\0');
		if (!in.read(data.data(), size)) break;
		in.seekg(4, std::ios::cur);
		if (data.size() > keyword.size() && data.compare(0, keyword.size(), keyword) == 0 && data[keyword.size()] == '\0')
			return data.substr(keyword.size() + 1);
	}
	return {};
}

/**
 * The effect layer of the sprite frame ``entry``, drawn with the art ``image``: "fx/<path>/<group>.<frame>.png" beside
 * "sprite/<path>/<group>.<frame>.png". Art of a palette swap ("sprite/<path>@<swap>/...") may have a layer of its own, "fx/<path>@<swap>/...",
 * which then replaces the body's; a swap without one shows the body's. 0 when the pack has none, or the file doesn't say where it goes.
 */
uint32_t FxOf(uint32_t image, const SpriteEntry &entry)
{
	if (Images[image].fxLooked) {
		const uint32_t fx = Images[image].fx;
		if (fx == 0) return 0;
		if (!EnsureResident(fx) || Images[fx].w < 2) return 0; // let go of by the budget while its art was held (or loading)
		Images[fx].lastUse = UseClock.load(std::memory_order_relaxed);
		Images[fx].untouched = false;
		return fx;
	}
	Images[image].fxLooked = true;
	std::string file = "fx" + entry.Key({}).substr(std::strlen("sprite"));
	const std::string artFile = Images[image].file; // (a copy: ImageId below may grow Images)
	if (artFile.compare(0, 7, "sprite/") == 0 && artFile != entry.Key({})) {
		const std::string swapFile = "fx" + artFile.substr(std::strlen("sprite"));
		if (Manifest.count(swapFile) != 0) file = swapFile;
	}
	if (Manifest.count(file) == 0) return 0;
	int dx = 0, dy = 0, w = 0, h = 0;
	std::istringstream words(PackText(file, "hdfx"));
	if (!(words >> dx >> dy >> w >> h) || w <= 0 || h <= 0) {
		LogError("HD: {} doesn't say where it goes (tEXt hdfx)", file);
		return 0;
	}
	const uint32_t fx = ImageId(file, w, h);
	if (fx == 0 || (Images[fx].resident && Images[fx].w < 2)) return 0;
	Images[fx].fxDx = dx;
	Images[fx].fxDy = dy;
	Images[image].fx = fx;
	Hold(fx); // until the art it lights is let go of
	return EnsureResident(fx) && Images[fx].w >= 2 ? fx : 0;
}

/** The sprite frame ``entry`` drew with the image ``id``: it holds it until the game frees the sprite. */
void HoldFor(SpriteEntry &entry, uint32_t id)
{
	if (id == 0 || std::find(entry.images.begin(), entry.images.end(), id) != entry.images.end()) return;
	entry.images.push_back(id);
	Hold(id);
}

/** The sprite frame ``entry`` lets go of the held art it holds (its hero holds another item, or the game frees the frame). */
void LetGoOfHeld(SpriteEntry &entry)
{
	LetGo(entry.heldImage);
	entry.heldImage = 0;
	entry.heldFor = nullptr;
	entry.heldWho = nullptr;
}

/** Every frame of the hero ``who`` lets go of the held art it holds. Under ImagesMutex. */
void LetGoOfHeld(const void *who, HeroHeld &hero)
{
	for (const uint8_t *key : hero.frames) {
		const auto found = Sprites.find(key);
		if (found != Sprites.end() && found->second.heldWho == who) LetGoOfHeld(found->second);
	}
	hero.frames.clear();
	hero.choice = nullptr;
}

/** The sprite frame ``entry`` is forgotten: lets go of the images it held. */
void LetGoOf(SpriteEntry &entry)
{
	for (const uint32_t id : entry.images)
		LetGo(id);
	entry.images.clear();
	LetGoOfHeld(entry);
}

bool EnsurePlane()
{
	if (Target == nullptr) return false;
	if (PlanePitch != Target->pitch || PlaneHeight != Target->h) {
		PlanePitch = Target->pitch;
		PlaneHeight = Target->h;
		Plane.assign(static_cast<size_t>(PlanePitch) * PlaneHeight, PixelProvenance {});
		Overlays.clear();
		QueuedIcons.clear();
		BehindProv.assign(Plane.size(), PixelProvenance {});
		BehindIdx.assign(Plane.size(), 0);
		Behind2Prov.assign(Plane.size(), PixelProvenance {});
		Behind2Idx.assign(Plane.size(), 0);
		if (!BlendLit.empty()) BlendLit.assign(Plane.size(), 0);
	}
	return true;
}

/** What composing the frame on screen now reads: the live plane and notes (see ComposeSource). */
ComposeSource LiveSource()
{
	ComposeSource s;
	s.plane = Plane.data();
	s.pitch = PlanePitch;
	s.height = PlaneHeight;
	s.size = Plane.size();
	if (!Plane.empty() && BehindProv.size() == Plane.size()) {
		s.behind = BehindProv.data();
		s.behindIdx = BehindIdx.data();
	}
	if (!Plane.empty() && Behind2Prov.size() == Plane.size()) {
		s.behind2 = Behind2Prov.data();
		s.behind2Idx = Behind2Idx.data();
	}
	if (!Plane.empty() && BlendLit.size() == Plane.size()) s.blendLit = BlendLit.data();
	s.viewX0 = ViewX0;
	s.viewY0 = ViewY0;
	s.viewX1 = ViewX1;
	s.viewY1 = ViewY1;
	s.sceneSerial = SceneSerial;
	s.overlays = &Overlays;
	s.icons = &QueuedIcons;
	s.drawLights = &DrawLights;
	s.drawFeet = &DrawFeet;
	s.drawGlows = &DrawGlows;
	s.drawLevels = &DrawLevels;
	s.blendAlphas = &BlendAlphas;
	s.drawOutlines = &DrawOutlines;
	s.drawTrns = &DrawTrnSpecs;
	s.drawLightSpecs = &DrawLightSpecs;
	{
		// (on the main thread: what PrepareGrades reads of the images' palettes is copied here, so the compose thread never locks ImagesMutex)
		const std::lock_guard<std::mutex> lock(ImagesMutex);
		if (LivePaletteRefsGen != PaletteRefsGen || LivePaletteRefs.size() != PaletteRefs.size()) {
			LivePaletteRefs = PaletteRefs;
			LivePaletteRefsGen = PaletteRefsGen;
		}
		s.paletteRefsGen = PaletteRefsGen;
		if (Target != nullptr && Target->format != nullptr && Target->format->palette != nullptr && Target->format->palette->ncolors >= 256) {
			const SDL_Color *colors = Target->format->palette->colors;
			for (int i = 0; i < 256; ++i) {
				GamePalette[i * 3] = colors[i].r;
				GamePalette[i * 3 + 1] = colors[i].g;
				GamePalette[i * 3 + 2] = colors[i].b;
			}
			HaveGamePalette = true;
		}
	}
	s.paletteRefs = &LivePaletteRefs;
	s.zoom = &ZoomLive;
	s.dynLight = &LiveDynLight;
	return s;
}

struct SavedTrack {
	PixelProvenance *plane;
	const uint8_t *base;
	size_t baseSize;
	uint32_t image;
	int16_t left, top;
	uint8_t free;
	uint8_t shade;
	uint32_t serial;
};
std::thread::id MainThreadId {};
SavedTrack Saved;

/** Whether this is the main thread (SetTarget's), which alone draws into the PalSurface; before SetTarget, any thread is. */
bool OnMainThread()
{
	return MainThreadId == std::thread::id {} || std::this_thread::get_id() == MainThreadId;
}

/**
 * Whether the main thread, drawing ``img`` during play (DecodeInBackground), leaves loading it to the Decoder: art of the game world and its
 * effect layers (a brazier's glow: drawn without it meanwhile), but a prop's (a pillar without its prop would leave a hole).
 */
bool DecodeLater(const HdImage &img)
{
	return DecodeAsync.load(std::memory_order_relaxed) && (img.world || img.file.compare(0, 3, "fx/") == 0)
	    && img.file.compare(0, 5, "prop/") != 0 && MainThreadId != std::thread::id {} && std::this_thread::get_id() == MainThreadId;
}

std::recursive_mutex OffThreadMutex; ///< held by another thread than the main thread while it draws into a tracked off-screen buffer (DrawSprite)

/** The sprite draw in progress, when its art has an effect layer: DrawSprite adds it to Overlays (AddOverlay). */
struct FxDraw {
	uint32_t fx = 0;
	int left = 0, top = 0;              ///< the sprite's top-left (its art's may be elsewhere: "hdbox")
	int x0 = 0, y0 = 0, x1 = 0, y1 = 0; ///< the surface the sprite is drawn into
};
FxDraw Fx;

/** A tracked off-screen buffer (TrackOffscreen) and its provenance plane, indexed like its pixels (row pitch). */
struct Offscreen {
	SDL_Surface *surface;
	std::vector<PixelProvenance> plane;
};
std::vector<Offscreen> Offscreens;

Offscreen *FindOffscreen(const SDL_Surface *surface)
{
	for (Offscreen &o : Offscreens)
		if (o.surface == surface) return &o;
	return nullptr;
}

/** SurfaceBlitHook: a copy into the PalSurface takes the provenance of what it copies (none, from an untracked source). */
void CopyProvenance(const Surface &src, SDL_Rect r, const Surface &dst, Point at, bool skipZero)
{
	if (!Active || dst.surface != Target || src.surface == nullptr || !EnsurePlane()) return;
	const Offscreen *off = FindOffscreen(src.surface);
	const bool self = src.surface == Target;
	const int sx = src.region.x + r.x, sy = src.region.y + r.y;
	const int dx = dst.region.x + at.x, dy = dst.region.y + at.y;
	const auto *pixels = static_cast<const uint8_t *>(src.surface->pixels);
	const int srcPitch = src.surface->pitch;
	if (skipZero && BehindProv.size() != Plane.size()) {
		BehindProv.assign(Plane.size(), PixelProvenance {});
		BehindIdx.assign(Plane.size(), 0);
		Behind2Prov.assign(Plane.size(), PixelProvenance {});
		Behind2Idx.assign(Plane.size(), 0);
	}
	const bool haveBehind = skipZero && BehindProv.size() == Plane.size();
	const bool haveBehind2 = haveBehind && Behind2Prov.size() == Plane.size();
	const bool haveBlendLit = !BlendLit.empty();
	std::vector<PixelProvenance> row;
	const uint32_t serial = ++NextSerial; // a copy is a draw of its own: it covers the effect layers of the sprites drawn before it
	for (int y = 0; y < r.h; ++y) {
		const int ty = dy + (self && dy > sy ? r.h - 1 - y : y), fy = sy + (self && dy > sy ? r.h - 1 - y : y);
		const size_t dstRowAt = static_cast<size_t>(ty) * PlanePitch + dx;
		PixelProvenance *to = &Plane[dstRowAt];
		const uint8_t *idx = pixels + static_cast<size_t>(fy) * srcPitch + sx;
		if (self) row.assign(&Plane[static_cast<size_t>(fy) * PlanePitch + sx], &Plane[static_cast<size_t>(fy) * PlanePitch + sx] + r.w);
		for (int x = 0; x < r.w; ++x) {
			if (skipZero && idx[x] == 0) continue;
			if (off == nullptr && !self) {
				to[x] = {};
				to[x].serial = serial;
				continue;
			}
			PixelProvenance p = self ? row[x] : off->plane[static_cast<size_t>(fy) * srcPitch + sx + x];
			if (self && (Stale(p, sx + x, fy) || p.blend != 0)) p = {}; // (what was behind a blended pixel stays where it was)
			if (p.image != 0) {
				p.left = static_cast<int16_t>(p.left + dx - sx);
				p.top = static_cast<int16_t>(p.top + dy - sy);
				if (haveBehind) {
					const size_t atIdx = dstRowAt + x;
					PixelProvenance behind = to[x];
					uint8_t behindIndex = behind.written;
					if (behind.blend != 0 && !IsTint(behind, behindIndex)) {
						if (behind.image != 0 && haveBlendLit && atIdx < BlendLit.size()) behindIndex = behind.written = BlendLit[atIdx];
						behind.blend = 0;
					}
					if ((behind.free != 0 || behind.blend != 0) && haveBehind2) {
						Behind2Prov[atIdx] = BehindProv[atIdx];
						Behind2Idx[atIdx] = BehindIdx[atIdx];
					}
					BehindProv[atIdx] = behind;
					BehindIdx[atIdx] = behindIndex;
					p.free = 1;
				}
			}
			p.serial = serial;
			to[x] = p;
		}
	}
}

/**
 * A tracked draw into the PalSurface (or a tracked off-screen buffer) begins (PillarScope): the Track* globals say whose pixels the draw writes
 * (DrawTile, Mark), until End puts back what they said before. The main thread's alone.
 */
void Begin(const Surface &out, uint32_t image, int left, int top)
{
	if (!Active || !OnMainThread()) return;
	Saved = { TrackPlane, TrackBase, TrackBaseSize, TrackImage, TrackLeft, TrackTop, TrackFree, TrackShade, TrackSerial };
	TrackShade = ShadeDraw;
	if (out.surface != Target) {
		Offscreen *off = FindOffscreen(out.surface);
		if (off == nullptr) return;
		TrackPlane = off->plane.data();
		TrackBase = static_cast<const uint8_t *>(out.surface->pixels);
		TrackBaseSize = static_cast<size_t>(out.surface->pitch) * out.surface->h;
	} else {
		if (!EnsurePlane()) return;
		TrackPlane = Plane.data();
		TrackBase = static_cast<const uint8_t *>(Target->pixels);
		TrackBaseSize = static_cast<size_t>(Target->pitch) * Target->h;
	}
	TrackImage = image;
	TrackLeft = static_cast<int16_t>(left);
	TrackTop = static_cast<int16_t>(top);
	TrackFree = 0;
	TrackSerial = ++NextSerial;
}

/** Per original pixel: whether the art is opaque (alpha 32 or more) anywhere in the pixel's block. */
void ComputeReach(HdImage &img)
{
	const int n = Scale;
	img.reach.assign(static_cast<size_t>(img.loW) * img.loH, 0);
	const bool exactScale = (img.w == img.loW * n && img.h == img.loH * n);
	const bool indexed = !img.idx.empty();
	const uint32_t *cols = img.colours.data();
	if (exactScale) {
		for (int ly = 0; ly < img.loH; ++ly) {
			uint8_t *reachRow = &img.reach[static_cast<size_t>(ly) * img.loW];
			const int v0 = ly * n;
			for (int lx = 0; lx < img.loW; ++lx) {
				const int u0 = lx * n;
				bool hit = false;
				if (!indexed) {
					for (int j = 0; j < n && !hit; ++j) {
						const uint32_t *src = Row32(img, v0 + j) + u0;
						for (int i = 0; i < n; ++i) {
							if ((src[i] >> 24) >= 32) {
								hit = true;
								break;
							}
						}
					}
				} else {
					for (int j = 0; j < n && !hit; ++j) {
						const uint8_t *src = Row8(img, v0 + j) + u0;
						for (int i = 0; i < n; ++i) {
							if ((cols[src[i]] >> 24) >= 32) {
								hit = true;
								break;
							}
						}
					}
				}
				reachRow[lx] = hit ? 1 : 0;
			}
		}
	} else {
		for (int ly = 0; ly < img.loH; ++ly) {
			for (int lx = 0; lx < img.loW; ++lx) {
				uint32_t best = 0;
				for (int j = 0; j < n; ++j) {
					const int v = std::min(img.h - 1, (ly * n + j) * img.h / (img.loH * n));
					for (int i = 0; i < n; ++i) {
						const int u = std::min(img.w - 1, (lx * n + i) * img.w / (img.loW * n));
						best = std::max(best, PixelAt(img, v, u) >> 24);
					}
				}
				img.reach[static_cast<size_t>(ly) * img.loW + lx] = best >= 32 ? 1 : 0;
			}
		}
	}
	AddBytes(img, img.reach.size());
}

/** Cached 5-bit RGB -> nearest reference palette index LUTs (for ComputeArtSource). */
constexpr int NearBlackSum = 24; ///< r + g + b below which an entry of 1-31 is no art index (RefColorLut)
std::mutex RefLutMutex;
std::unordered_map<uint64_t, std::shared_ptr<std::array<uint8_t, 32768>>> RefLuts;

uint64_t HashBytes(const uint8_t *data, size_t len)
{
	uint64_t h = 14695981039346656037ULL;
	for (size_t i = 0; i < len; ++i) {
		h ^= data[i];
		h *= 1099511628211ULL;
	}
	return h;
}

std::shared_ptr<std::array<uint8_t, 32768>> RefColorLut(const std::array<uint8_t, 768> &ref)
{
	const uint64_t key = HashBytes(ref.data(), ref.size());
	{
		const std::lock_guard<std::mutex> lock(RefLutMutex);
		const auto it = RefLuts.find(key);
		if (it != RefLuts.end()) return it->second;
	}
	auto lut = std::make_shared<std::array<uint8_t, 32768>>();
	std::vector<uint8_t> valid;
	valid.reserve(254);
	for (int i = 1; i < 255; ++i) {
		const int sum = ref[i * 3] + ref[i * 3 + 1] + ref[i * 3 + 2];
		// (the near-black entries among those a level may animate, 1-31: Hell's ramp ends, which its rotating light tables light bright red. Dark
		// art is never given them, so it stays dark instead of flashing as the blood walls do)
		if (sum != 0 && (i > 31 || sum >= NearBlackSum)) valid.push_back(static_cast<uint8_t>(i));
	}
	if (valid.empty()) {
		lut->fill(1);
	} else {
		for (int r5 = 0; r5 < 32; ++r5) {
			const int r = (r5 << 3) | (r5 >> 2);
			for (int g5 = 0; g5 < 32; ++g5) {
				const int g = (g5 << 3) | (g5 >> 2);
				const int base = (r5 << 10) | (g5 << 5);
				for (int b5 = 0; b5 < 32; ++b5) {
					const int b = (b5 << 3) | (b5 >> 2);
					uint8_t best = valid[0];
					int bestD = 1 << 30;
					for (uint8_t idx : valid) {
						const int dr = ref[idx * 3] - r;
						const int dg = ref[idx * 3 + 1] - g;
						const int db = ref[idx * 3 + 2] - b;
						const int d = dr * dr * 2 + dg * dg * 4 + db * db * 3;
						if (d < bestD) {
							bestD = d;
							best = idx;
						}
					}
					(*lut)[base | b5] = best;
				}
			}
		}
	}
	const std::lock_guard<std::mutex> lock(RefLutMutex);
	RefLuts.emplace(key, lut);
	return lut;
}

/**
 * The art index of each original pixel (``artSource``): the index of the reference palette nearest the mean colour of the HD art in the
 * pixel's block (by alpha), 0 where the block is clear (reach 0), never 0 or 255 elsewhere. It is all the layer knows of the art in palette
 * terms, made from the HD art alone (never from the 1997 CEL/CL2): the draws write it to the PalSurface through their light table, TRN or
 * lightmap (what the game's 8-bit picture shows of the art: see DrawSprite), and it is the pixel's ``source``, so colour cycling (IsCycled) and
 * the per-pixel grade see the colours of the art. Art without a reference palette takes the game's palette as last presented (GamePalette:
 * then under ImagesMutex, on the main thread).
 */
void ComputeArtSource(HdImage &img)
{
	if (img.w <= 0 || img.h <= 0 || img.loW <= 0 || img.loH <= 0) return;
	if (img.reach.empty()) ComputeReach(img);
	const auto lut = RefColorLut(img.hasRef ? img.ref : HaveGamePalette ? GamePalette
	                                                                    : std::array<uint8_t, 768> {});
	const uint8_t *lutPtr = lut->data();
	const int n = Scale;
	img.artSource.assign(static_cast<size_t>(img.loW) * img.loH, 0);
	const bool exactScale = (img.w == img.loW * n && img.h == img.loH * n);
	for (int ly = 0; ly < img.loH; ++ly) {
		const uint8_t *reachRow = &img.reach[static_cast<size_t>(ly) * img.loW];
		uint8_t *srcRow = &img.artSource[static_cast<size_t>(ly) * img.loW];
		for (int lx = 0; lx < img.loW; ++lx) {
			if (reachRow[lx] == 0) continue;
			uint32_t sumA = 0, sumR = 0, sumG = 0, sumB = 0;
			for (int j = 0; j < n; ++j) {
				const int v = exactScale ? (ly * n + j) : std::min(img.h - 1, (ly * n + j) * img.h / (img.loH * n));
				for (int i = 0; i < n; ++i) {
					const int u = exactScale ? (lx * n + i) : std::min(img.w - 1, (lx * n + i) * img.w / (img.loW * n));
					const uint32_t c = PixelAt(img, v, u);
					const uint32_t a = c >> 24;
					if (a == 0) continue;
					sumA += a;
					sumR += ((c >> 16) & 0xFF) * a;
					sumG += ((c >> 8) & 0xFF) * a;
					sumB += (c & 0xFF) * a;
				}
			}
			if (sumA > 0) {
				const uint32_t r = (sumR / sumA) >> 3;
				const uint32_t g = (sumG / sumA) >> 3;
				const uint32_t b = (sumB / sumA) >> 3;
				srcRow[lx] = lutPtr[(r << 10) | (g << 5) | b];
			}
		}
	}
	AddBytes(img, img.artSource.size());
}

/**
 * Chamfer distance (5-7-11: 5 per pixel, within about 2% of the Euclidean) from every cell of a ``w`` x ``h`` grid to the nearest cell where
 * ``mask`` is non-zero, in two passes; FarDistance where the mask has none.
 */
constexpr int32_t FarDistance = 1 << 28;
void ChamferDistances(const std::vector<uint8_t> &mask, int w, int h, std::vector<int32_t> &out)
{
	// (cells within 2 of the grid's edge keep 0 or FarDistance: the grids here leave them free and out of reach)
	out.resize(static_cast<size_t>(w) * h);
	for (size_t i = 0; i < out.size(); ++i)
		out[i] = mask[i] != 0 ? 0 : FarDistance;
	if (w < 5 || h < 5) return;
	const ptrdiff_t step[8] = { -1, -w, -w - 1, -w + 1, -w - 2, -w + 2, -2 * w - 1, -2 * w + 1 };
	constexpr int32_t Cost[8] = { 5, 5, 7, 7, 11, 11, 11, 11 };
	int32_t *d = out.data();
	for (int y = 2; y < h - 2; ++y) {
		for (ptrdiff_t i = static_cast<ptrdiff_t>(y) * w + 2, end = static_cast<ptrdiff_t>(y) * w + w - 2; i < end; ++i) {
			int32_t v = d[i];
			if (v == 0) continue;
			for (int k = 0; k < 8; ++k)
				v = std::min(v, d[i + step[k]] + Cost[k]);
			d[i] = v;
		}
	}
	for (int y = h - 3; y >= 2; --y) {
		for (ptrdiff_t i = static_cast<ptrdiff_t>(y) * w + w - 3, end = static_cast<ptrdiff_t>(y) * w + 2; i >= end; --i) {
			int32_t v = d[i];
			if (v == 0) continue;
			for (int k = 0; k < 8; ++k)
				v = std::min(v, d[i - step[k]] + Cost[k]);
			d[i] = v;
		}
	}
}

/**
 * ``mask`` closed by a disk of radius ``r`` + 1/2 (dilated, then eroded) into ``closed``; the grid must leave more than ``r`` + 1 cells free round
 * the mask. (The half keeps a notch's last row closed and a straight edge where it is.)
 */
void CloseMask(const std::vector<uint8_t> &mask, int w, int h, int r, std::vector<uint8_t> &closed, std::vector<int32_t> &dist)
{
	const int32_t reach = 5 * r + 2; // (in chamfer units: r + 1/2 pixels)
	ChamferDistances(mask, w, h, dist);
	std::vector<uint8_t> outside(mask.size());
	for (size_t i = 0; i < mask.size(); ++i)
		outside[i] = dist[i] > reach ? 1 : 0;
	ChamferDistances(outside, w, h, dist);
	closed.resize(mask.size());
	for (size_t i = 0; i < mask.size(); ++i)
		closed[i] = dist[i] > reach ? 1 : 0;
}

/**
 * CloseMask on the grid at half resolution (each cell a 2 x 2 block: set where ``all`` / any of its cells is), radius ``r`` / 2, read back at
 * full resolution: four times less work, for closings that only decide which side of the line a region falls (r of 4 or more).
 */
void CloseMaskCoarse(const std::vector<uint8_t> &mask, int w, int h, int r, bool all, std::vector<uint8_t> &closed, std::vector<int32_t> &dist)
{
	if (r < 4) {
		CloseMask(mask, w, h, r, closed, dist);
		return;
	}
	const int hw = (w + 1) / 2, hh = (h + 1) / 2;
	std::vector<uint8_t> half(static_cast<size_t>(hw) * hh, all ? 1 : 0);
	for (int y = 0; y < hh * 2; ++y) {
		for (int x = 0; x < hw * 2; ++x) {
			const uint8_t v = x < w && y < h ? mask[static_cast<size_t>(y) * w + x] : 0;
			uint8_t &b = half[static_cast<size_t>(y / 2) * hw + x / 2];
			b = all ? (b & (v != 0 ? 1 : 0)) : (b | (v != 0 ? 1 : 0));
		}
	}
	std::vector<uint8_t> closedHalf;
	CloseMask(half, hw, hh, r / 2, closedHalf, dist);
	closed.resize(mask.size());
	for (int y = 0; y < h; ++y)
		for (int x = 0; x < w; ++x)
			closed[static_cast<size_t>(y) * w + x] = closedHalf[static_cast<size_t>(y / 2) * hw + x / 2];
}

/**
 * The HD sprite's outline mask (OutlineMask: round the figure's outer silhouette, padded by Scale HD pixels = 1 original pixel on each
 * side), plus per-original-pixel reach over [-1, loW] x [-1, loH]. With ``skipShadow`` true the baked ground shadow is left out, so hover/pickup
 * outlines trace the item or monster itself.
 */
void ComputeOutline(HdImage &img, bool skipShadow)
{
	if (!img.outlineAlpha.empty() && img.outlineSkipShadow == skipShadow) return;
	WaitForCompose(); // (a frame being composed may read the outline)
	if (!img.outlineAlpha.empty()) {
		const size_t oldBytes = img.outlineAlpha.size() + img.outlineReach.size();
		if (img.bytes >= oldBytes) img.bytes -= oldBytes;
		if (ResidentBytes >= oldBytes) ResidentBytes -= oldBytes;
		img.outlineAlpha.clear();
		img.outlineReach.clear();
	}
	img.outlineSkipShadow = skipShadow;
	if (img.reach.empty()) ComputeReach(img);
	const int n = Scale;
	std::vector<uint32_t> argb(static_cast<size_t>(img.w) * img.h);
	for (int y = 0; y < img.h; ++y) {
		for (int x = 0; x < img.w; ++x) {
			const size_t i = static_cast<size_t>(y) * img.w + x;
			argb[i] = img.shadowMarked && IsMarkedShadow(img, i) ? static_cast<uint32_t>(ShadowMarkAlpha) << 24 : PixelAt(img, y, x);
		}
	}
	img.outlineAlpha = OutlineMask(argb.data(), img.w, img.h, n, skipShadow, img.shadowMarked ? ShadowMarkAlpha : 0);
	const int ow = img.w + 2 * n;
	const int rw = img.loW + 2;
	const int rh = img.loH + 2;
	img.outlineReach.assign(static_cast<size_t>(rw) * rh, 0);
	for (int ly = -1; ly <= img.loH; ++ly) {
		for (int lx = -1; lx <= img.loW; ++lx) {
			uint8_t best = 0;
			for (int j = 0; j < n; ++j) {
				const int ov = ly < 0 ? j : ly >= img.loH ? img.h + n + j
				                                          : n + std::min(img.h - 1, (ly * n + j) * img.h / (img.loH * n));
				for (int i = 0; i < n; ++i) {
					const int ou = lx < 0 ? i : lx >= img.loW ? img.w + n + i
					                                          : n + std::min(img.w - 1, (lx * n + i) * img.w / (img.loW * n));
					best = std::max(best, img.outlineAlpha[static_cast<size_t>(ov) * ow + ou]);
				}
			}
			// (the art's own blocks too: outlineAlpha is clear on the figure, and an outlined draw extends the art by this alone)
			const bool art = lx >= 0 && ly >= 0 && lx < img.loW && ly < img.loH && img.reach[static_cast<size_t>(ly) * img.loW + lx] != 0;
			img.outlineReach[static_cast<size_t>(ly + 1) * rw + (lx + 1)] = best >= 8 || art ? 1 : 0;
		}
	}
	AddBytes(img, img.outlineAlpha.size() + img.outlineReach.size());
}

/** The sprite just drawn has an effect layer: composed over the frame from now on, where the sprite's surface lets it. */
void AddOverlay()
{
	const HdImage &img = Images[Fx.fx];
	Overlay o { Fx.fx, Fx.left + img.fxDx, Fx.top + img.fxDy, 0, 0, 0, 0, TrackSerial, {} };
	o.x0 = std::max(o.left, Fx.x0);
	o.y0 = std::max(o.top, Fx.y0);
	o.x1 = std::min(o.left + img.loW, Fx.x1);
	o.y1 = std::min(o.top + img.loH, Fx.y1);
	if (o.x0 >= o.x1 || o.y0 >= o.y1) return;
	const int w = o.x1 - o.x0;
	o.seen.resize(static_cast<size_t>(w) * (o.y1 - o.y0));
	for (int y = o.y0; y < o.y1; ++y)
		std::memcpy(&o.seen[static_cast<size_t>(y - o.y0) * w], static_cast<const uint8_t *>(Target->pixels) + static_cast<size_t>(y) * Target->pitch + o.x0, w);
	for (Overlay &earlier : Overlays) {
		if (earlier.fx == o.fx && earlier.left == o.left && earlier.top == o.top) { // the same sprite drawn again: one layer, at its later draw
			earlier = std::move(o);
			return;
		}
	}
	Overlays.push_back(std::move(o));
}

void End()
{
	if (!Active || !OnMainThread()) return;
	TrackPlane = Saved.plane;
	TrackBase = Saved.base;
	TrackBaseSize = Saved.baseSize;
	TrackImage = Saved.image;
	TrackLeft = Saved.left;
	TrackTop = Saved.top;
	TrackFree = Saved.free;
	TrackShade = Saved.shade;
	TrackSerial = Saved.serial;
}

/**
 * How one channel of an HD pixel follows the game's picture: times factor (16.16 fixed point), plus offset, clamped. A light table steps each
 * colour down its ramp, which takes about the same brightness off every colour and stops at black (dim light crushes the shadows), so a
 * draw's grade is the line through its pixels' (reference, live) pairs above black: factor below 1 and a negative offset.
 */
struct ChannelGrade {
	int32_t factor = 1 << 16;
	int32_t offset = 0;

	ChannelGrade() = default;

	/**
	 * The per-pixel grade (colours the level animates, a light level without a light table), exactly as it always was: times live / ref
	 * (rounded up, so that ref itself maps exactly to live), or plus live - ref when ref is too dark for a ratio. That ratio's 0 meant "use the offset", so a pixel lit to black (live 0) took
	 * the offset -ref instead: dark monsters kept most of their art.
	 */
	ChannelGrade(uint8_t ref, uint8_t live)
	{
		const int32_t ratio = ref >= 16 ? static_cast<int32_t>(((live << 16) + ref - 1) / ref) : 0;
		if (ratio != 0)
			factor = ratio;
		else
			offset = live - ref;
	}

	/** Times ``scale``, plus ``shift``. */
	static ChannelGrade Line(double scale, double shift)
	{
		ChannelGrade g;
		g.factor = static_cast<int32_t>(std::lround(std::clamp(scale, 0.0, 8.0) * 65536.0));
		g.offset = static_cast<int32_t>(std::lround(std::clamp(shift, -255.0, 255.0)));
		return g;
	}

	/**
	 * Over ``n`` pixels: the sum of their live colours over the sum of their reference colours, or the mean offset when the references are too
	 * dark for a ratio. A sum lit to black grades to black.
	 */
	static ChannelGrade OfSums(uint64_t ref, uint64_t live, uint32_t n)
	{
		if (n == 0) return {};
		if (live == 0) return Line(0, 0);
		if (ref >= 16U * n) return Line(static_cast<double>(live) / static_cast<double>(ref), 0);
		return Line(1, (static_cast<double>(live) - static_cast<double>(ref)) / n);
	}

	[[nodiscard]] inline uint32_t apply(uint32_t c) const
	{
		const int32_t v = ((static_cast<int32_t>(c) * factor) >> 16) + offset;
		return static_cast<uint32_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
	}
};

/** How an HD pixel's three channels follow the game's picture. */
struct Grade {
	ChannelGrade r, g, b;
};

/** Least-squares sums of (reference, live) pairs: a line through them. */
struct LineSums {
	uint64_t n = 0, x = 0, y = 0, xx = 0, xy = 0;

	void Add(uint32_t ref, uint32_t live, uint32_t count = 1)
	{
		n += count;
		x += static_cast<uint64_t>(ref) * count;
		y += static_cast<uint64_t>(live) * count;
		xx += static_cast<uint64_t>(ref) * ref * count;
		xy += static_cast<uint64_t>(ref) * live * count;
	}

	void Merge(const LineSums &o)
	{
		n += o.n;
		x += o.x;
		y += o.y;
		xx += o.xx;
		xy += o.xy;
	}

	/** The line, when there are enough pairs spread widely enough (references with a spread of 4 levels or more): its scale and shift. */
	[[nodiscard]] bool Fit(double &scale, double &shift) const
	{
		if (n < 6) return false;
		const auto nn = static_cast<int64_t>(n), sx = static_cast<int64_t>(x), sy = static_cast<int64_t>(y);
		const int64_t den = nn * static_cast<int64_t>(xx) - sx * sx;
		if (den < 16 * nn * nn) return false;
		scale = static_cast<double>(nn * static_cast<int64_t>(xy) - sx * sy) / static_cast<double>(den);
		if (scale < 0) return false;
		shift = (static_cast<double>(sy) - scale * static_cast<double>(sx)) / static_cast<double>(nn);
		return true;
	}
};

/** The line a channel's pairs above black give (its own, else the grey ones'), else the ratio of all its pairs' sums. */
ChannelGrade LineOf(const LineSums *lit, int k, uint64_t ref, uint64_t live, uint32_t n)
{
	double scale, shift;
	if (lit[k].Fit(scale, shift)) return ChannelGrade::Line(scale, shift);
	if (lit[3].Fit(scale, shift)) return ChannelGrade::Line(scale, shift / 3);
	return ChannelGrade::OfSums(ref, live, n);
}

/**
 * A channel's line comes from its pairs above black only. Where the light takes many colours to black (deep shadow), the line leaves the art
 * brighter than the game draws it: shifts the line until the pairs' reference values come out as bright, in all, as the game drew them
 * (``live``, the sum of their live values; ``forEach(f)`` calls f(value, count) for the reference values). A line that already does (no
 * colour taken to black) is left as it is.
 */
template <typename ForEach>
void MatchBrightness(ChannelGrade &c, uint64_t live, uint32_t n, uint64_t aboveBlack, const ForEach &forEach)
{
	if (aboveBlack == n) return; // no pixel lit to black: the line goes through them all already
	const auto predicted = [&](double shift) {
		const double scale = c.factor / 65536.0, add = c.offset + shift;
		double total = 0;
		forEach([&](uint32_t value, uint32_t count) { total += count * std::clamp(value * scale + add, 0.0, 255.0); });
		return total;
	};
	const auto target = static_cast<double>(live);
	if (std::abs(predicted(0) - target) <= 0.01 * target + 0.5 * n) return;
	double lo = -255, hi = 255;
	for (int i = 0; i < 10; ++i) {
		const double mid = (lo + hi) / 2;
		(predicted(mid) < target ? lo : hi) = mid;
	}
	c.offset += static_cast<int32_t>(std::lround((lo + hi) / 2));
}

/** GradeSums::Add's weight for one palette entry in a palette-wide fit (see GradeSums::Add). */
constexpr uint32_t PaletteEntryWeight = 4;

/**
 * The pixels of one draw, or of one light level of one reference palette (see the top of hd.hpp), by the art's colour index: how many there
 * are of each and what the game drew them as. Within one draw (one light table) and one light level the drawn colour is a function of the
 * art's, so counting is all a pixel costs; the grade is made from the 256 counts (ToGrade), not from every pixel.
 */
struct GradeSums {
	const uint8_t *palette = nullptr;    ///< the reference palette of the art (the first's: a draw's art shares one)
	bool chromatic = false;              ///< font TRN tinting: keep per-channel grade; false: achromatic luma dimming (no colour pops)
	std::array<uint32_t, 256> count {};  ///< how many pixels have each reference index
	std::array<uint8_t, 256> written {}; ///< the index the game drew them as (the last one seen)

	/**
	 * ``weight``: how many pixels the pair stands for. The palette-wide fits (PrepareGrades) add each palette entry once with a weight of
	 * PaletteEntryWeight, so that a light table or TRN changing only a couple of entries still has enough pairs for a line (LineSums::Fit).
	 */
	void Add(const uint8_t *refPalette, uint8_t source, uint8_t index, bool isChromatic = false, uint32_t weight = 1)
	{
		if (palette == nullptr) palette = refPalette;
		chromatic = chromatic || isChromatic;
		count[source] += weight;
		written[source] = index;
	}

	[[nodiscard]] Grade ToGrade(const SDL_Color *live, const std::vector<uint32_t> *artHist = nullptr) const
	{
		if (palette == nullptr) return {};
		LineSums lit[4];
		uint64_t liveSum[3] {}, refSum[3] {};
		uint64_t above[3] {};
		uint32_t n = 0;
		for (int s = 0; s < 256; ++s) {
			const uint32_t c = count[s];
			if (c == 0) continue;
			const SDL_Color l = live[written[s]];
			const uint8_t lv[3] = { l.r, l.g, l.b };
			const uint8_t *ref3 = &palette[s * 3];
			for (int k = 0; k < 3; ++k) {
				liveSum[k] += static_cast<uint64_t>(lv[k]) * c;
				refSum[k] += static_cast<uint64_t>(ref3[k]) * c;
				if (lv[k] != 0) {
					lit[k].Add(ref3[k], lv[k], c);
					above[k] += c;
				}
			}
			if (l.r + l.g + l.b != 0) lit[3].Add(ref3[0] + ref3[1] + ref3[2], l.r + l.g + l.b, c);
			n += c;
		}
		if (chromatic) {
			Grade g { LineOf(lit, 0, refSum[0], liveSum[0], n), LineOf(lit, 1, refSum[1], liveSum[1], n), LineOf(lit, 2, refSum[2], liveSum[2], n) };
			ChannelGrade *channels[3] = { &g.r, &g.g, &g.b };
			for (int k = 0; k < 3; ++k) {
				MatchBrightness(*channels[k], liveSum[k], n, above[k], [&](const auto &f) {
					for (int s = 0; s < 256; ++s)
						if (count[s] != 0) f(palette[s * 3 + k], count[s]);
				});
			}
			return g;
		}
		// Achromatic luma grade (dimness-audit-1127): eliminates per-channel hue flips, slope blow-ups, and dark-channel neon pops
		const uint64_t refLuma = refSum[0] + refSum[1] + refSum[2];
		const uint64_t liveLuma = liveSum[0] + liveSum[1] + liveSum[2];
		if (n == 0 || liveLuma == 0) {
			const ChannelGrade black = ChannelGrade::Line(0, 0);
			return { black, black, black };
		}
		double scale = 1.0, shift = 0.0;
		ChannelGrade g;
		if (lit[3].Fit(scale, shift)) {
			g = ChannelGrade::Line(std::clamp(scale, 0.0, 1.0), std::clamp(shift / 3.0, -255.0, 0.0));
		} else {
			const double ratio = refLuma > 0 ? std::clamp(static_cast<double>(liveLuma) / static_cast<double>(refLuma), 0.0, 1.0) : 1.0;
			g = ChannelGrade::Line(ratio, 0.0);
		}
		if (lit[3].n < n) {
			const auto predicted = [&](double delta) {
				const double sc = g.factor / 65536.0, add = g.offset + delta;
				double total = 0;
				for (int s = 0; s < 256; ++s) {
					const uint32_t c = count[s];
					if (c == 0) continue;
					const uint8_t *ref3 = &palette[s * 3];
					total += c * (std::clamp(ref3[0] * sc + add, 0.0, 255.0) + std::clamp(ref3[1] * sc + add, 0.0, 255.0) + std::clamp(ref3[2] * sc + add, 0.0, 255.0));
				}
				return total;
			};
			const auto target = static_cast<double>(liveLuma);
			if (std::abs(predicted(0) - target) > 0.01 * target + 1.5 * n) {
				double lo = -255.0, hi = 255.0;
				for (int i = 0; i < 10; ++i) {
					const double mid = (lo + hi) / 2.0;
					(predicted(mid) < target ? lo : hi) = mid;
				}
				g.offset = std::min<int32_t>(0, g.offset + static_cast<int32_t>(std::lround((lo + hi) / 2.0)));
			}
		}
		if (artHist != nullptr && artHist->size() == 256 && refLuma > 0)
			MatchOnArt(g, std::min(1.0, static_cast<double>(liveLuma) / static_cast<double>(refLuma)), *artHist);
		return { g, g, g };
	}

	/** ArtMatch: ``g`` re-solved so the art's mean comes out ``k`` times its own (offset in -255..0, else the slope up to 1 with no offset). */
	static void MatchOnArt(ChannelGrade &g, double k, const std::vector<uint32_t> &h)
	{
		if (h.size() != 256) return;
		double total = 0;
		for (int v = 0; v < 256; ++v)
			total += static_cast<double>(h[v]) * v;
		if (total <= 0) return;
		const double target = k * total;
		const auto predicted = [&](double sc, double add) {
			double t = 0;
			for (int v = 0; v < 256; ++v)
				if (h[v] != 0) t += h[v] * std::clamp(v * sc + add, 0.0, 255.0);
			return t;
		};
		double sc = g.factor / 65536.0;
		double off = 0;
		if (predicted(sc, 0) < target) {
			double lo = sc, hi = 1.0;
			for (int i = 0; i < 16; ++i) {
				const double mid = (lo + hi) / 2;
				(predicted(mid, 0) < target ? lo : hi) = mid;
			}
			sc = (lo + hi) / 2;
		} else {
			double lo = -255.0, hi = 0.0;
			for (int i = 0; i < 14; ++i) {
				const double mid = (lo + hi) / 2;
				(predicted(sc, mid) < target ? lo : hi) = mid;
			}
			off = (lo + hi) / 2;
		}
		g = ChannelGrade::Line(sc, off);
	}
};

/** The grade of each draw graded as a whole (shade 0), by its serial: made by PrepareGrades before the frame is composed. */
std::unordered_map<uint32_t, Grade> DrawGrades;
/**
 * The grades of one reference palette (by HdImage::palette), fitted on the palette's own entries (1..254, black ones left out, and colours the
 * level animates: IsCycled) against the live palette:
 *   - ``unlit`` (shade 1: a sprite drawn without a light table or the lightmap, the panels): each entry as itself, so the art follows the
 *     palette's fades and nothing else;
 *   - ``level[l]`` / ``sums[l]`` (shade 3: pillars, props, sprites lit by the lightmap; and ArtMatch for a sprite drawn through a light table,
 *     DrawLightSpecs): each entry through the game's light table of level ``l``, over the entries the table changes (all of them where it
 *     changes none: a level that lights nothing, such as level 0). A level with no light table of the game's is not graded here (``levelOk``
 *     0): its pixels are graded one by one from live[written] / ref[source] (GradeOf). Nothing is invented for it (no ramp to black).
 * Made the first time a pixel of the frame being composed asks for them (GradesOf: only palettes on screen), on whichever compose thread that
 * is, and kept for later frames while GradeKey stays the same (GradesGen).
 */
struct PaletteGrades {
	std::atomic<uint32_t> gen { 0 }; ///< the GradesGen they were made for (0: never)
	std::mutex making;
	Grade unlit;
	bool unlitOk = false;
	std::array<Grade, 16> level {};
	std::array<GradeSums, 16> sums {};
	std::array<uint8_t, 16> levelOk {};
};
std::vector<std::unique_ptr<PaletteGrades>> PaletteGradeCache; ///< by palette; grown by PrepareGrades (before the compose threads start)

/** What every palette's grades depend on besides the palette itself: when any of it changes, GradesGen moves on and they are made again. */
struct GradeKey {
	uint64_t liveHash = 0;   ///< the live palette (its colours: fades, colour cycling)
	uint64_t tablesHash = 0; ///< the game's light tables as the frame was drawn (Hell rotates them)
	size_t tableBytes = 0;
	uint16_t cycled = 0;
	bool townRefInDungeon = false;
	uint32_t townRefGen = 0;
	bool lightTintOn = false;
	uint32_t lightTintGen = 0;
	uint32_t paletteRefsGen = 0;

	bool operator==(const GradeKey &o) const
	{
		return liveHash == o.liveHash && tablesHash == o.tablesHash && tableBytes == o.tableBytes && cycled == o.cycled
		    && townRefInDungeon == o.townRefInDungeon && townRefGen == o.townRefGen && lightTintOn == o.lightTintOn
		    && lightTintGen == o.lightTintGen && paletteRefsGen == o.paletteRefsGen;
	}
};
GradeKey LastGradeKey;
uint32_t GradesGen = 0;                        ///< the generation of the frame being composed (PrepareGrades; read-only while it composes)
const SDL_Color *GradesLive = nullptr;         ///< its live palette
std::atomic<uint32_t> PaletteGradesMade { 0 }; ///< how many palettes' grades were made (PaletteGradesMadeForTest)

/** A grade made brighter or darker by a lit town's light at ``level`` (SetLightTint). */
void ApplyTint(Grade &g, uint8_t level)
{
	const std::array<uint16_t, 3> &t = LightTint[level & 15];
	ChannelGrade *channels[3] = { &g.r, &g.g, &g.b };
	for (int k = 0; k < 3; ++k) {
		channels[k]->factor = static_cast<int32_t>(static_cast<int64_t>(channels[k]->factor) * t[k] / 256);
		channels[k]->offset = static_cast<int32_t>(static_cast<int64_t>(channels[k]->offset) * t[k] / 256);
	}
}

/** Makes ``out`` the grades of the palette ``palId`` for the frame being composed (see PaletteGrades). */
void MakePaletteGrades(size_t palId, PaletteGrades &out)
{
	out.unlitOk = false;
	out.levelOk.fill(0);
	const std::vector<PaletteRef> &refs = *Src.paletteRefs;
	if (palId >= refs.size() || !refs[palId].hasRef) return;
	const SDL_Color *live = GradesLive;
	const uint8_t *ref = refs[palId].townRef && TownRefInDungeon ? TownRefLevel.data() : refs[palId].rgb.data();
	const DynamicLightSnapshot *dl = Src.dynLight;
	const size_t tableBytes = dl != nullptr && dl->haveLightTables ? dl->lightTableBytes : 0;
	const bool tintOn = LightTintOn.load(std::memory_order_relaxed);
	const auto shown = [&](int s) { return ref[s * 3] != 0 || ref[s * 3 + 1] != 0 || ref[s * 3 + 2] != 0; };
	{
		GradeSums unlit;
		for (int s = 1; s < 255; ++s) {
			const auto idx = static_cast<uint8_t>(s);
			if (IsCycled(idx, idx) || !shown(s)) continue;
			unlit.Add(ref, idx, idx, false, PaletteEntryWeight);
		}
		out.unlit = unlit.ToGrade(live);
		out.unlitOk = true;
	}
	for (int level = 0; level < 16; ++level) {
		if (tableBytes < static_cast<size_t>(level + 1) * 256) continue;
		const uint8_t *tbl = dl->lightTables.data() + static_cast<size_t>(level) * 256;
		GradeSums sums;
		for (int s = 1; s < 255; ++s) {
			const auto idx = static_cast<uint8_t>(s);
			const uint8_t written = tbl[idx];
			if (written == idx || IsCycled(idx, written) || !shown(s)) continue;
			sums.Add(ref, idx, written, false, PaletteEntryWeight);
		}
		if (sums.palette == nullptr) { // (the table changes none of them: every entry as it draws it)
			for (int s = 1; s < 255; ++s) {
				const auto idx = static_cast<uint8_t>(s);
				if (IsCycled(idx, tbl[idx]) || !shown(s)) continue;
				sums.Add(ref, idx, tbl[idx], false, PaletteEntryWeight);
			}
		}
		out.sums[level] = sums;
		out.level[level] = sums.ToGrade(live);
		if (tintOn) ApplyTint(out.level[level], static_cast<uint8_t>(level));
		out.levelOk[level] = 1;
	}
	if (tableBytes == 0) { // no light tables at all (menus, tests): level 0 is the palette as it is
		out.sums[0] = {};
		for (int s = 1; s < 255; ++s) {
			const auto idx = static_cast<uint8_t>(s);
			if (IsCycled(idx, idx) || !shown(s)) continue;
			out.sums[0].Add(ref, idx, idx, false, PaletteEntryWeight);
		}
		out.level[0] = out.sums[0].ToGrade(live);
		out.levelOk[0] = 1;
	}
	++PaletteGradesMade;
}

/** The grades of the palette ``palId`` for the frame being composed, made now if they aren't (any compose thread); null for none. */
const PaletteGrades *GradesOf(uint32_t palId)
{
	if (palId >= PaletteGradeCache.size()) return nullptr;
	PaletteGrades &g = *PaletteGradeCache[palId];
	if (g.gen.load(std::memory_order_acquire) == GradesGen) return &g;
	const std::lock_guard<std::mutex> lock(g.making);
	if (g.gen.load(std::memory_order_relaxed) != GradesGen) {
		MakePaletteGrades(palId, g);
		g.gen.store(GradesGen, std::memory_order_release);
	}
	return &g;
}

/** Before the rows ``y0`` to ``y1`` are composed: clears the pixels drawn before the game view was drawn anew (Stale). */
void PrepareRows(int y0, int y1)
{
	const ComposeSource &s = Src;
	for (int y = std::max(y0, s.viewY0); y < std::min(y1, s.viewY1); ++y) {
		for (int x = s.viewX0; x < s.viewX1; ++x) {
			PixelProvenance &p = s.plane[static_cast<size_t>(y) * s.pitch + x];
			if (p.image != 0 && s.Stale(p, x, y)) p = {};
		}
	}
}

/**
 * Before the frame is composed (the Merge phase): moves GradesGen on when anything the palettes' grades depend on changed (GradeKey: they are
 * then made again as pixels ask for them, GradesOf), and makes the grades of the draws graded as a whole (DrawGrades): a sprite drawn through
 * a light table (ArtMatch on its art: Src.drawLightSpecs) and one drawn through a TRN that isn't one (Stone Curse, Infravision, a font's
 * colour: Src.drawTrns, fitted on the entries the TRN changes). Reads only what the main thread copied for the frame (Src.paletteRefs, the
 * light tables of Src.dynLight): it never takes ImagesMutex.
 */
void PrepareGrades(const SDL_Color *live)
{
	const DynamicLightSnapshot *dl = Src.dynLight;
	const bool haveTables = dl != nullptr && dl->haveLightTables && dl->lightTableBytes > 0;
	GradeKey key;
	key.liveHash = 14695981039346656037ULL;
	for (int i = 0; i < 256; ++i) {
		key.liveHash = (key.liveHash ^ live[i].r) * 1099511628211ULL;
		key.liveHash = (key.liveHash ^ live[i].g) * 1099511628211ULL;
		key.liveHash = (key.liveHash ^ live[i].b) * 1099511628211ULL;
	}
	key.tableBytes = haveTables ? dl->lightTableBytes : 0;
	key.tablesHash = haveTables ? HashBytes(dl->lightTables.data(), key.tableBytes) : 0;
	key.cycled = CycledRange.load(std::memory_order_relaxed);
	key.townRefInDungeon = TownRefInDungeon;
	key.townRefGen = TownRefGen;
	key.lightTintOn = LightTintOn.load(std::memory_order_relaxed);
	key.lightTintGen = LightTintGen.load(std::memory_order_relaxed);
	key.paletteRefsGen = Src.paletteRefsGen;
	if (GradesGen == 0 || !(key == LastGradeKey)) {
		LastGradeKey = key;
		if (++GradesGen == 0) GradesGen = 1;
	}
	GradesLive = live;
	const size_t palettes = Src.paletteRefs != nullptr ? Src.paletteRefs->size() : 0;
	while (PaletteGradeCache.size() < palettes)
		PaletteGradeCache.push_back(std::make_unique<PaletteGrades>());

	if (Src.drawLightSpecs != nullptr && !Src.drawLightSpecs->empty()) {
		DrawGrades.reserve(DrawGrades.size() + Src.drawLightSpecs->size());
		for (const auto &[serial, spec] : *Src.drawLightSpecs) {
			const PaletteGrades *pg = GradesOf(spec.palette);
			const uint8_t level = spec.light & 15;
			if (pg == nullptr || pg->levelOk[level] == 0) continue;
			const std::vector<uint32_t> &hist = Images[spec.image].lumaHist;
			Grade g = pg->sums[level].ToGrade(live, hist.empty() ? nullptr : &hist);
			if (key.lightTintOn) ApplyTint(g, level);
			DrawGrades.emplace(serial, g);
		}
	}

	if (Src.drawTrns != nullptr && !Src.drawTrns->empty()) {
		DrawGrades.reserve(DrawGrades.size() + Src.drawTrns->size());
		for (const auto &[serial, spec] : *Src.drawTrns) {
			if (!spec.hasRef) continue;
			const uint8_t *ref = spec.townRef && TownRefInDungeon ? TownRefLevel.data() : spec.ref.data();
			GradeSums changed;
			// fitted on the art's own indices through the TRN, as many as the art has of each (a font's glyphs use one ramp of the many a font
			// TRN changes: a line through all of them lifts the glyphs' dark edges into a halo); without them, on the entries the TRN changes
			for (const auto &[idx, n] : spec.artCounts) {
				if (idx == 255 || IsCycled(idx, spec.trn[idx])) continue;
				changed.Add(ref, idx, spec.trn[idx], true, n);
			}
			for (int s = 1; s < 255 && changed.palette == nullptr; ++s) {
				const auto idx = static_cast<uint8_t>(s);
				const uint8_t mapped = spec.trn[idx];
				if (mapped == idx || IsCycled(idx, mapped)) continue;
				if (ref[s * 3] == 0 && ref[s * 3 + 1] == 0 && ref[s * 3 + 2] == 0) continue;
				changed.Add(ref, idx, mapped, true, PaletteEntryWeight);
			}
			if (changed.palette == nullptr) { // (a TRN changing nothing: the palette as it is)
				for (int s = 1; s < 255; ++s) {
					const auto idx = static_cast<uint8_t>(s);
					if (IsCycled(idx, idx)) continue;
					if (ref[s * 3] == 0 && ref[s * 3 + 1] == 0 && ref[s * 3 + 2] == 0) continue;
					changed.Add(ref, idx, idx, true, PaletteEntryWeight);
				}
			}
			Grade g = changed.ToGrade(live);
			if (key.lightTintOn && Src.drawLevels != nullptr) {
				const auto found = Src.drawLevels->find(serial);
				if (found != Src.drawLevels->end()) ApplyTint(g, found->second);
			}
			DrawGrades.emplace(serial, g);
		}
	}
}

/** The last draw whose grade GradeOf looked up. */
struct GradeCache {
	uint32_t serial = 0;
	const Grade *grade = nullptr;
};

/**
 * The grade of the pixel ``p`` at (``x``, ``y``) of ``plane`` (its indices ``idx``, ``pitch`` apart), as its shade says; null
 * for art without a reference palette (drawn as it is). ``scratch`` holds a grade made for this pixel, ``cache`` the last draw's.
 */
const Grade *GradeOf(const PixelProvenance &p, const PixelProvenance *plane, const uint8_t *idx, int pitch, int x, int y,
    const SDL_Color *live, Grade &scratch, GradeCache &cache)
{
	const HdImage &img = Images[p.image];
	if (!img.hasRef) return nullptr;
	const size_t pos = static_cast<size_t>(y) * pitch + x;
	const uint8_t index = plane == Src.plane ? Src.ShownIndex(p, pos, idx[pos]) : idx[pos]; // (a blended pixel: graded by its lit index)
	// a colour the level animates follows the animation, not the light: graded on its own, as no grade of the rest fits it (art with a cycle
	// map cycles by its own indices, CycleBlock: the rest of it takes the grade of its draw or light level, not the 1997 pixel's animation)
	const bool cycled = IsCycled(p.source, index) && img.cycle.empty();
	if (!cycled && p.shade == ShadeDraw) {
		if (cache.grade != nullptr && cache.serial == p.serial) return cache.grade;
		const auto found = DrawGrades.find(p.serial);
		if (found != DrawGrades.end()) {
			cache = { p.serial, &found->second };
			return cache.grade;
		}
	} else if (!cycled && p.shade == ShadeUnlit) {
		const PaletteGrades *pg = GradesOf(img.palette);
		if (pg != nullptr && pg->unlitOk) return &pg->unlit;
	} else if (!cycled && p.shade == ShadeLevel) {
		const PaletteGrades *pg = GradesOf(img.palette);
		if (pg != nullptr && pg->levelOk[p.light] != 0) return &pg->level[p.light];
	}
	const uint8_t *ref = &RefOf(img)[p.source * 3];
	const SDL_Color c = live[index];
	if (cycled)
		scratch = { ChannelGrade(ref[0], c.r), ChannelGrade(ref[1], c.g), ChannelGrade(ref[2], c.b) };
	else // no grade made for its draw or light level (a light level without a light table): this pixel alone
		scratch = { ChannelGrade::OfSums(ref[0], c.r, 1), ChannelGrade::OfSums(ref[1], c.g, 1), ChannelGrade::OfSums(ref[2], c.b, 1) };
	return &scratch;
}

/** The minimum brightness (MinBright) on a graded monster pixel: each channel no darker than the art's (``ar``...) times ``factor``. */
void ApplyFloor(float factor, uint32_t ar, uint32_t ag, uint32_t ab, uint32_t &r, uint32_t &g, uint32_t &b)
{
	r = std::max(r, static_cast<uint32_t>(ar * factor + 0.5F));
	g = std::max(g, static_cast<uint32_t>(ag * factor + 0.5F));
	b = std::max(b, static_cast<uint32_t>(ab * factor + 0.5F));
}

/** The factor of the floor for the monster draw ``p`` is part of (0 for anything else, and always without MinBright); ``last`` caches the last draw. */
struct FloorCache {
	uint32_t serial = 0;
	float factor = 0;
	uint32_t footSerial = 0; ///< FootRowOf's: the draw whose foot ``footRow`` is (``footKnown``)
	int footRow = 0;
	bool footKnown = false;
};
float FloorFactorOf(const PixelProvenance &p, FloorCache &last)
{
	if (MinBright <= 0 || !Images[p.image].monster) return 0;
	if (last.serial != p.serial) {
		const auto found = Src.drawLights->find(p.serial);
		last = { p.serial, found != Src.drawLights->end() ? MinBright * (found->second / 255.0F) : 0 };
	}
	return last.factor;
}

constexpr int NoFoot = INT16_MIN;

/** The row of the floor point the draw of ``p`` stands on (DrawFeet), else (a draw that didn't record one) 12 rows above its rectangle's bottom. */
int FootRowOf(const HdImage &img, const PixelProvenance &p, const std::unordered_map<uint32_t, int16_t> &feet)
{
	const auto found = feet.find(p.serial);
	return found != feet.end() ? found->second : p.top + img.loH - 12;
}

/** FootRowOf for the frame being composed, looked up once for each draw (``last``). */
int FootRowOf(const HdImage &img, const PixelProvenance &p, FloorCache &last)
{
	if (!last.footKnown || last.footSerial != p.serial) {
		const auto found = Src.drawFeet->find(p.serial);
		last.footSerial = p.serial;
		last.footKnown = true;
		last.footRow = found != Src.drawFeet->end() ? found->second : NoFoot;
	}
	return last.footRow != NoFoot ? last.footRow : p.top + img.loH - 12;
}

void FillBlock(uint32_t *dst, int outW, int n, uint32_t color)
{
	for (int j = 0; j < n; ++j)
		std::fill_n(dst + static_cast<size_t>(j) * outW, n, color);
}

/** Exact floor(x / 255) for x in [0, 65025] without hardware division. */
inline uint32_t Div255(uint32_t x)
{
	return (x + 1 + (x >> 8)) >> 8;
}

/** Exact round(x / 255) = floor((x + 127) / 255) for x in [0, 65025] without hardware division. */
inline uint32_t Div255Round(uint32_t x)
{
	x += 128;
	return (x + (x >> 8)) >> 8;
}

struct OutlineCache {
	uint32_t serial = 0;
	bool valid = false;
	uint8_t color = 0;
	bool skipShadow = false;
};

struct GradedPaletteCache {
	uint32_t image = 0;
	Grade grade {};
	float floorFactor = -1.0F;
	uint32_t colours[256] {};

	const uint32_t *Get(uint32_t imgId, const HdImage &img, const Grade &g, float floor)
	{
		if (image != imgId || floorFactor != floor
		    || grade.r.factor != g.r.factor || grade.r.offset != g.r.offset
		    || grade.g.factor != g.g.factor || grade.g.offset != g.g.offset
		    || grade.b.factor != g.b.factor || grade.b.offset != g.b.offset) {
			image = imgId;
			grade = g;
			floorFactor = floor;
			const size_t cnt = std::min<size_t>(img.colours.size(), 256);
			for (size_t k = 0; k < cnt; ++k) {
				const uint32_t s = img.colours[k];
				const uint32_t a = s >> 24;
				if (a == 0) {
					colours[k] = 0;
				} else {
					const uint32_t artR = (s >> 16) & 0xFF;
					const uint32_t artG = (s >> 8) & 0xFF;
					const uint32_t artB = s & 0xFF;
					uint32_t r = g.r.apply(artR);
					uint32_t gr = g.g.apply(artG);
					uint32_t b = g.b.apply(artB);
					if (floor > 0) ApplyFloor(floor, artR, artG, artB, r, gr, b);
					colours[k] = (a << 24) | (r << 16) | (gr << 8) | b;
				}
			}
		}
		return colours;
	}
};

/** Fast check whether every HD pixel in the n x n block of ``img`` at (``x``, ``y``) is fully opaque (alpha == 255). */
inline bool BlockAllOpaque(const HdImage &img, const PixelProvenance &p, int x, int y, int n)
{
	if (p.outline != 0 && !img.outlineAlpha.empty()) return false;
	const int sx = x - p.left;
	const int sy = y - p.top;
	if (sx < 0 || sy < 0 || sx >= img.loW || sy >= img.loH) return false;
	if (img.w != img.loW * n || img.h != img.loH * n) return false;
	const int u0 = sx * n;
	const int v0 = sy * n;
	uint32_t mask = 0xFF000000U;
	if (img.idx.empty()) {
		for (int j = 0; j < n; ++j) {
			const uint32_t *src = Row32(img, v0 + j) + u0;
			for (int i = 0; i < n; ++i)
				mask &= src[i];
		}
	} else {
		const uint32_t *cols = img.colours.data();
		for (int j = 0; j < n; ++j) {
			const uint8_t *src = Row8(img, v0 + j) + u0;
			for (int i = 0; i < n; ++i)
				mask &= cols[src[i]];
		}
	}
	return mask >= 0xFF000000U;
}

/**
 * Draws the HD block of the pixel (``x``, ``y``), live colour ``c``, from ``img`` into ``dst`` (n rows of n, ``outW`` apart), graded
 * by ``grade`` (GradeOf; null: as it is). Where the art is not opaque it blends over ``under`` (n x n, packed) or, without it, over ``c``.
 * False when the pixel is outside the art.
 */
/**
 * One grade (and monster floor) as three tables of 256: a channel's graded value is a function of the art's value in that channel alone, the floor
 * included, so a table gives exactly what ChannelGrade::apply and ApplyFloor give. For full-colour art (more than 256 colours: no graded palette),
 * whose every pixel was graded with three multiplies and clamps (perf-1201: a fifth of the compose time). A few grades at once (a row crosses
 * pillars of a few light levels and a few draws), keyed by the grade's address: only grades that stay put while the frame is composed.
 */
struct ChannelLutCache {
	struct Entry {
		const Grade *grade = nullptr;
		float floor = -1;
		std::array<uint8_t, 768> lut;
	};
	std::array<Entry, 16> entries;
	int next = 0;

	const uint8_t *For(const Grade *g, float floorFactor)
	{
		for (const Entry &e : entries)
			if (e.grade == g && e.floor == floorFactor) return e.lut.data();
		Entry &e = entries[next];
		next = (next + 1) % static_cast<int>(entries.size());
		for (uint32_t v = 0; v < 256; ++v) {
			uint32_t r = g->r.apply(v), gg = g->g.apply(v), b = g->b.apply(v);
			if (floorFactor > 0) ApplyFloor(floorFactor, v, v, v, r, gg, b);
			e.lut[v] = static_cast<uint8_t>(r);
			e.lut[256 + v] = static_cast<uint8_t>(gg);
			e.lut[512 + v] = static_cast<uint8_t>(b);
		}
		e.grade = g;
		e.floor = floorFactor;
		return e.lut.data();
	}
};

bool SampleBlock(const HdImage &img, const PixelProvenance &p, int x, int y, SDL_Color c, const Grade *grade, uint32_t *dst, int outW, const uint32_t *under,
    float floorFactor = 0, const SDL_Color *live = nullptr, OutlineCache *outlineCache = nullptr, GradedPaletteCache *palCache = nullptr,
    const uint8_t *channelLut = nullptr)
{
	const int n = Scale;
	const int sx = x - p.left;
	const int sy = y - p.top;
	const bool outlined = p.outline != 0 && !img.outlineAlpha.empty();
	const int pad = outlined ? 1 : 0;
	if (sx < -pad || sy < -pad || sx >= img.loW + pad || sy >= img.loH + pad) return false;
	const bool inArt = sx >= 0 && sy >= 0 && sx < img.loW && sy < img.loH;
	const bool exactScale = (img.w == img.loW * n && img.h == img.loH * n);
	const bool indexed = !img.idx.empty();
	const uint32_t *colours = img.colours.data();

	// Fast path: inside art, un-outlined, exact 1:n scale (handles monsters with floorFactor > 0 too!). Graded indexed art needs the
	// palette cache (without one it takes the general path below, which reads the indices)
	if (inArt && !outlined && exactScale && (!indexed || grade == nullptr || palCache != nullptr)) {
		const int u0 = sx * n;
		const int v0 = sy * n;
		const uint32_t flat = 0xFF000000U | (c.r << 16) | (c.g << 8) | c.b;
		if (indexed && grade != nullptr && palCache == nullptr) {
			// A grade made for this pixel alone (a local or per-pixel grade, GradeOf's scratch): grading the block's n x n pixels costs less
			// than a graded palette of up to 256 colours, which the next pixel's grade would throw away (perf-1201). The same values as the
			// palette's: a clear pixel shows what is under it, the rest graded, floored and blended as GradedPaletteCache does.
			const ChannelGrade gr = grade->r, gg = grade->g, gb = grade->b;
			const bool hasFloor = floorFactor > 0;
			for (int j = 0; j < n; ++j) {
				const uint8_t *src = Row8(img, v0 + j) + u0;
				uint32_t *out = dst + static_cast<size_t>(j) * outW;
				for (int i = 0; i < n; ++i) {
					const uint32_t s = colours[src[i]];
					const uint32_t a = s >> 24;
					if (a == 0) {
						out[i] = under != nullptr ? under[j * n + i] : flat;
						continue;
					}
					const uint32_t artR = (s >> 16) & 0xFF, artG = (s >> 8) & 0xFF, artB = s & 0xFF;
					uint32_t r = gr.apply(artR), g = gg.apply(artG), b = gb.apply(artB);
					if (hasFloor) ApplyFloor(floorFactor, artR, artG, artB, r, g, b);
					if (a < 255) {
						uint32_t br = c.r, bg = c.g, bb = c.b;
						if (under != nullptr) {
							const uint32_t u = under[j * n + i];
							br = (u >> 16) & 0xFF;
							bg = (u >> 8) & 0xFF;
							bb = u & 0xFF;
						}
						const uint32_t ia = 255 - a;
						r = Div255(r * a + br * ia);
						g = Div255(g * a + bg * ia);
						b = Div255(b * a + bb * ia);
					}
					out[i] = 0xFF000000U | (r << 16) | (g << 8) | b;
				}
			}
			return true;
		}
		if (indexed) {
			const uint32_t *lut = (grade != nullptr && palCache != nullptr) ? palCache->Get(p.image, img, *grade, floorFactor) : colours;
			if (grade == nullptr || palCache != nullptr) {
				for (int j = 0; j < n; ++j) {
					const uint8_t *src = Row8(img, v0 + j) + u0;
					uint32_t *out = dst + static_cast<size_t>(j) * outW;
					if (n == 4) {
						const uint32_t s0 = lut[src[0]], s1 = lut[src[1]], s2 = lut[src[2]], s3 = lut[src[3]];
						if ((s0 & s1 & s2 & s3) >= 0xFF000000U) {
							out[0] = s0;
							out[1] = s1;
							out[2] = s2;
							out[3] = s3;
							continue;
						}
					}
					for (int i = 0; i < n; ++i) {
						const uint32_t s = lut[src[i]];
						const uint32_t a = s >> 24;
						if (a == 255) {
							out[i] = s;
						} else if (a == 0) {
							out[i] = under != nullptr ? under[j * n + i] : flat;
						} else {
							uint32_t br = c.r, bg = c.g, bb = c.b;
							if (under != nullptr) {
								const uint32_t u = under[j * n + i];
								br = (u >> 16) & 0xFF;
								bg = (u >> 8) & 0xFF;
								bb = u & 0xFF;
							}
							const uint32_t ia = 255 - a;
							const uint32_t r = Div255(((s >> 16) & 0xFF) * a + br * ia);
							const uint32_t g = Div255(((s >> 8) & 0xFF) * a + bg * ia);
							const uint32_t b = Div255((s & 0xFF) * a + bb * ia);
							out[i] = 0xFF000000U | (r << 16) | (g << 8) | b;
						}
					}
				}
				return true;
			}
		}
		if (grade == nullptr) {
			for (int j = 0; j < n; ++j) {
				const uint32_t *src = Row32(img, v0 + j) + u0;
				uint32_t *out = dst + static_cast<size_t>(j) * outW;
				if (n == 4 && ((src[0] & src[1] & src[2] & src[3]) >= 0xFF000000U)) {
					out[0] = src[0];
					out[1] = src[1];
					out[2] = src[2];
					out[3] = src[3];
					continue;
				}
				for (int i = 0; i < n; ++i) {
					const uint32_t s = src[i];
					const uint32_t a = s >> 24;
					if (a == 255) {
						out[i] = s;
					} else if (a == 0) {
						out[i] = under != nullptr ? under[j * n + i] : flat;
					} else {
						uint32_t br = c.r, bg = c.g, bb = c.b;
						if (under != nullptr) {
							const uint32_t u = under[j * n + i];
							br = (u >> 16) & 0xFF;
							bg = (u >> 8) & 0xFF;
							bb = u & 0xFF;
						}
						const uint32_t ia = 255 - a;
						const uint32_t r = Div255(((s >> 16) & 0xFF) * a + br * ia);
						const uint32_t g = Div255(((s >> 8) & 0xFF) * a + bg * ia);
						const uint32_t b = Div255((s & 0xFF) * a + bb * ia);
						out[i] = 0xFF000000U | (r << 16) | (g << 8) | b;
					}
				}
			}
			return true;
		}
		// Graded non-indexed fast path (supports monster brightness floor too)
		const ChannelGrade gr = grade->r, gg = grade->g, gb = grade->b;
		const bool hasFloor = floorFactor > 0;
		for (int j = 0; j < n; ++j) {
			const uint32_t *src = Row32(img, v0 + j) + u0;
			uint32_t *out = dst + static_cast<size_t>(j) * outW;
			for (int i = 0; i < n; ++i) {
				const uint32_t s = src[i];
				const uint32_t a = s >> 24;
				if (a == 0) {
					out[i] = under != nullptr ? under[j * n + i] : flat;
					continue;
				}
				const uint32_t artR = (s >> 16) & 0xFF;
				const uint32_t artG = (s >> 8) & 0xFF;
				const uint32_t artB = s & 0xFF;
				uint32_t r, g, b;
				if (channelLut != nullptr) { // (ChannelLutCache: the same values)
					r = channelLut[artR];
					g = channelLut[256 + artG];
					b = channelLut[512 + artB];
				} else {
					r = gr.apply(artR);
					g = gg.apply(artG);
					b = gb.apply(artB);
					if (hasFloor) ApplyFloor(floorFactor, artR, artG, artB, r, g, b);
				}
				if (a < 255) {
					uint32_t br = c.r, bg = c.g, bb = c.b;
					if (under != nullptr) {
						const uint32_t u = under[j * n + i];
						br = (u >> 16) & 0xFF;
						bg = (u >> 8) & 0xFF;
						bb = u & 0xFF;
					}
					const uint32_t ia = 255 - a;
					r = Div255(r * a + br * ia);
					g = Div255(g * a + bg * ia);
					b = Div255(b * a + bb * ia);
				}
				out[i] = 0xFF000000U | (r << 16) | (g << 8) | b;
			}
		}
		return true;
	}

	int us[8];
	if (sx >= 0 && sx < img.loW) {
		if (exactScale) {
			for (int i = 0; i < n; ++i)
				us[i] = sx * n + i;
		} else {
			for (int i = 0; i < n; ++i)
				us[i] = std::min(img.w - 1, (sx * n + i) * img.w / (img.loW * n));
		}
	}
	SDL_Color oc { 0, 0, 0, 255 };
	bool skipShadow = false;
	if (outlined && !Src.drawOutlines->empty()) {
		if (outlineCache != nullptr && outlineCache->serial == p.serial) {
			if (outlineCache->valid) {
				if (live != nullptr) oc = live[outlineCache->color];
				skipShadow = outlineCache->skipShadow;
			}
		} else {
			const auto found = Src.drawOutlines->find(p.serial);
			if (found != Src.drawOutlines->end()) {
				if (live != nullptr) oc = live[found->second.color];
				skipShadow = found->second.skipShadow;
				if (outlineCache != nullptr) *outlineCache = { p.serial, true, found->second.color, found->second.skipShadow };
			} else if (outlineCache != nullptr) {
				*outlineCache = { p.serial, false, 0, false };
			}
		}
	}
	const int ow = img.w + 2 * n;
	for (int j = 0; j < n; ++j) {
		const int v = inArt ? (exactScale ? (sy * n + j) : std::min(img.h - 1, (sy * n + j) * img.h / (img.loH * n))) : 0;
		const size_t rowAt = static_cast<size_t>(v) * img.w;
		const uint32_t *row = inArt && !indexed ? Row32(img, v) : nullptr;
		const uint8_t *indices = inArt && indexed ? Row8(img, v) : nullptr;
		const int ov = outlined ? (sy < 0 ? j : sy >= img.loH ? img.h + n + j
		                                                      : n + v)
		                        : 0;
		const uint8_t *outRow = outlined ? &img.outlineAlpha[static_cast<size_t>(ov) * ow] : nullptr;
		uint32_t *out = dst + static_cast<size_t>(j) * outW;
		for (int i = 0; i < n; ++i) {
			uint32_t a = 0, r = 0, g = 0, b = 0;
			bool isShadow = false;
			if (inArt) {
				const uint32_t s = indexed ? colours[indices[us[i]]] : row[us[i]];
				a = s >> 24;
				if (img.shadowMarked)
					isShadow = outlined && skipShadow && IsMarkedShadow(img, rowAt + us[i]);
				else
					isShadow = outlined && skipShadow && a > 0 && (s & 0x00FFFFFFU) == 0;
				r = (s >> 16) & 0xFF;
				g = (s >> 8) & 0xFF;
				b = s & 0xFF;
				if (grade != nullptr) {
					const uint32_t artR = r, artG = g, artB = b;
					r = grade->r.apply(r);
					g = grade->g.apply(g);
					b = grade->b.apply(b);
					if (floorFactor > 0) ApplyFloor(floorFactor, artR, artG, artB, r, g, b);
				}
			}
			if (a < 255 || isShadow) {
				uint32_t br = c.r, bg = c.g, bb = c.b;
				if (isShadow) {
					br = bg = bb = 0;
				} else if (under != nullptr) {
					const uint32_t u = under[j * n + i];
					br = (u >> 16) & 0xFF;
					bg = (u >> 8) & 0xFF;
					bb = u & 0xFF;
				}
				if (outlined) {
					const int ou = sx < 0 ? i : sx >= img.loW ? img.w + n + i
					                                          : n + us[i];
					const uint32_t outA = outRow[ou];
					const uint32_t fgA = isShadow ? 0 : a;
					const uint32_t outW2 = Div255Round((255 - fgA) * outA);
					const uint32_t bgW = Div255Round((255 - fgA) * (255 - outA));
					r = Div255Round(r * fgA + oc.r * outW2 + br * bgW);
					g = Div255Round(g * fgA + oc.g * outW2 + bg * bgW);
					b = Div255Round(b * fgA + oc.b * outW2 + bb * bgW);
				} else {
					const uint32_t ia = 255 - a;
					r = Div255(r * a + br * ia);
					g = Div255(g * a + bg * ia);
					b = Div255(b * a + bb * ia);
				}
			}
			out[i] = 0xFF000000U | (r << 16) | (g << 8) | b;
		}
	}
	return true;
}

uint32_t FadeLevel(const SDL_Color *live);

// ---------------------------------------------------------------------------
// 2.5D Normal-Mapped Dynamic Colored Lighting + Tier 1 & Tier 2 Shadows
// ---------------------------------------------------------------------------

struct ColorSpaceLuts {
	struct RoughnessEntry {
		float specPow;
		float kSpec;
		float metalMix;
		float diel;
		float wWrap0;
		float invWrap0;
		float wWrapFig;
		float invWrapFig;
	};
	float srgbToLin[256] {};
	uint8_t linToSrgb[4096] {};
	float normalComp[256] {};
	float sqrtOneMinus[1025] {};
	RoughnessEntry roughLut[256] {};
	ColorSpaceLuts()
	{
		for (int i = 0; i < 256; ++i) {
			const float c = static_cast<float>(i) * (1.0f / 255.0f);
			srgbToLin[i] = c <= 0.04045f ? c * (1.0f / 12.92f) : std::pow((c + 0.055f) * (1.0f / 1.055f), 2.4f);
			normalComp[i] = static_cast<float>(i) * (2.0f / 255.0f) - 1.0f;
			const float sm = 1.0f - c;
			const float s2 = sm * sm;
			const float metalMix = sm * std::sqrt(sm);
			const float w0 = 0.12f * c;
			const float wf = 0.22f + w0;
			roughLut[i] = {
				6.0f + 90.0f * s2,
				0.85f * s2,
				metalMix,
				0.04f * (1.0f - metalMix),
				w0,
				1.0f / (1.0f + w0),
				wf,
				1.0f / (1.0f + wf),
			};
		}
		for (int i = 0; i <= 1024; ++i) {
			sqrtOneMinus[i] = std::sqrt(std::max(0.0f, 1.0f - static_cast<float>(i) * (1.0f / 1024.0f)));
		}
		for (int i = 0; i < 4096; ++i) {
			const float c = static_cast<float>(i) * (1.0f / 4095.0f);
			const float s = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
			linToSrgb[i] = static_cast<uint8_t>(std::clamp(static_cast<int>(s * 255.0f + 0.5f), 0, 255));
		}
	}
};

const ColorSpaceLuts &GetColorLuts()
{
	static const ColorSpaceLuts luts;
	return luts;
}

// Fast Schlick spherical-Gaussian approximation of pow(x, p) for specular highlights (zero transcendentals).
inline float FastSpecPow(float x, float p)
{
	return x / (p - p * x + x);
}

struct PendingCasterScope {
	bool active = false;
	float footWx = 0.0f;
	float footWy = 0.0f;
	int16_t footSx = 0;
	int16_t footSy = 0;
};
PendingCasterScope ActiveCasterScope;

constexpr int VisSub = 2; ///< 2x sub-tile resolution (0.5 tile cells)
struct VisGrid {
	int ox = 0; ///< world tile origin X
	int oy = 0; ///< world tile origin Y
	int gw = 0; ///< width in sub-tile cells
	int gh = 0; ///< height in sub-tile cells
	std::vector<uint8_t> vis;
};
std::unordered_map<uint64_t, VisGrid> StaticVisCache;
uint32_t StaticVisCacheGen = 0;

struct PreparedLight {
	DynamicLight l;
	const VisGrid *visGrid = nullptr;
	int shadowLayer = -1; ///< index into ShadowLayers, or -1 if none
};
std::vector<PreparedLight> FrameLights;
std::deque<VisGrid> DynamicVisGrids;
size_t DynamicVisGridCount = 0;
std::vector<uint8_t> VisRawScratch;
std::vector<uint8_t> VisSolidScratch;
std::vector<uint8_t> VisTmpScratch;

constexpr int LightBinShift = 4; ///< 16x16 1x-screen-pixel bins
constexpr int MaxLightsPerBin = 8;
struct LightBin {
	uint8_t count = 0;
	uint8_t idx[MaxLightsPerBin] {};
};
std::vector<LightBin> LightBins;
int LightBinW = 0;
int LightBinH = 0;

constexpr int MaxShadowLayers = 4;
constexpr int ShadowScale = 2; ///< 2x original resolution for Tier 1 sprite ground shadows
struct ShadowLayer {
	int lightIndex = -1;
	int minX = 0, minY = 0, maxX = -1, maxY = -1;
	int prevMinX = 0, prevMinY = 0, prevMaxX = -1, prevMaxY = -1;
	std::vector<uint8_t> map;
};
std::array<ShadowLayer, MaxShadowLayers> ShadowLayers;
std::vector<uint8_t> ShadowBlurTmp;
int ShadowLayerCount = 0;
int ShadowW = 0;
int ShadowH = 0;

bool DynamicLightingActive = false;
bool RegionHasDarkInterior = true;
float FrameFadeFactor = 1.0f;

bool IsTileSolidAt(const uint8_t *solidGrid, int width, int height, int tx, int ty)
{
	if (solidGrid == nullptr || tx < 0 || ty < 0 || tx >= width || ty >= height) return true;
	return solidGrid[static_cast<size_t>(ty) * width + tx] != 0;
}

/** True when (tx, ty) is an isolated freestanding pillar (solid tile with all 4 cardinal neighbors open). */
bool IsFreestandingPillarAt(const uint8_t *solidGrid, int width, int height, int tx, int ty)
{
	if (!IsTileSolidAt(solidGrid, width, height, tx, ty)) return false;
	return !IsTileSolidAt(solidGrid, width, height, tx - 1, ty)
	    && !IsTileSolidAt(solidGrid, width, height, tx + 1, ty)
	    && !IsTileSolidAt(solidGrid, width, height, tx, ty - 1)
	    && !IsTileSolidAt(solidGrid, width, height, tx, ty + 1);
}

/** 2D ray-vs-AABB intersection for shrinking freestanding pillar blockers to their inner pedestal core. */
bool SegmentIntersectsBox(float x0, float y0, float x1, float y1, float minX, float minY, float maxX, float maxY)
{
	const float dx = x1 - x0;
	const float dy = y1 - y0;
	float tMin = 0.0f;
	float tMax = 1.0f;
	if (std::abs(dx) < 1e-6f) {
		if (x0 < minX || x0 > maxX) return false;
	} else {
		float t1 = (minX - x0) / dx;
		float t2 = (maxX - x0) / dx;
		if (t1 > t2) std::swap(t1, t2);
		tMin = std::max(tMin, t1);
		tMax = std::min(tMax, t2);
		if (tMin > tMax) return false;
	}
	if (std::abs(dy) < 1e-6f) {
		if (y0 < minY || y0 > maxY) return false;
	} else {
		float t1 = (minY - y0) / dy;
		float t2 = (maxY - y0) / dy;
		if (t1 > t2) std::swap(t1, t2);
		tMin = std::max(tMin, t1);
		tMax = std::min(tMax, t2);
		if (tMin > tMax) return false;
	}
	return tMax >= tMin && tMin <= 1.0f && tMax >= 0.0f;
}

float TraceWallVisibilityDDAImpl(const uint8_t *solidGrid, int width, int height, float x0, float y0, float x1, float y1)
{
	if (solidGrid == nullptr || width <= 0 || height <= 0) return 1.0f;
	int ix = static_cast<int>(std::floor(x0));
	int iy = static_cast<int>(std::floor(y0));
	const int tx = static_cast<int>(std::floor(x1));
	const int ty = static_cast<int>(std::floor(y1));
	if (ix == tx && iy == ty) return 1.0f;

	const float dx = x1 - x0;
	const float dy = y1 - y0;
	const int stepX = dx > 0.0f ? 1 : -1;
	const int stepY = dy > 0.0f ? 1 : -1;
	const float tDeltaX = std::abs(dx) > 1e-6f ? std::abs(1.0f / dx) : 1e30f;
	const float tDeltaY = std::abs(dy) > 1e-6f ? std::abs(1.0f / dy) : 1e30f;
	float tMaxX = std::abs(dx) > 1e-6f ? ((dx > 0.0f ? (std::floor(x0) + 1.0f - x0) : (x0 - std::floor(x0))) * tDeltaX) : 1e30f;
	float tMaxY = std::abs(dy) > 1e-6f ? ((dy > 0.0f ? (std::floor(y0) + 1.0f - y0) : (y0 - std::floor(y0))) * tDeltaY) : 1e30f;

	for (int step = 0; step < 64 && (ix != tx || iy != ty); ++step) {
		if (std::abs(tMaxX - tMaxY) < 1e-4f) {
			// Prevent diagonal light leak between two touching solid wall corners
			if (IsTileSolidAt(solidGrid, width, height, ix + stepX, iy) && IsTileSolidAt(solidGrid, width, height, ix, iy + stepY))
				return 0.0f;
		}
		if (tMaxX < tMaxY) {
			ix += stepX;
			tMaxX += tDeltaX;
		} else {
			iy += stepY;
			tMaxY += tDeltaY;
		}
		if (ix == tx && iy == ty) return 1.0f; // allow corridor-facing surface of destination tile to be lit
		if (IsTileSolidAt(solidGrid, width, height, ix, iy)) {
			// Freestanding pillars only block light in their inner stone pedestal core (0.56 x 0.56) so their cobblestone floor skirt stays cleanly lit
			if (IsFreestandingPillarAt(solidGrid, width, height, ix, iy)) {
				constexpr float Pad = 0.22f;
				if (!SegmentIntersectsBox(x0, y0, x1, y1, ix + Pad, iy + Pad, ix + 1.0f - Pad, iy + 1.0f - Pad))
					continue;
			}
			return 0.0f;
		}
	}
	return 1.0f;
}

void BuildVisGrid(const DynamicLightSnapshot &dl, const DynamicLight &light, VisGrid &out, int clipMinTx = 0, int clipMaxTx = 0, int clipMinTy = 0, int clipMaxTy = 0, bool useClip = false)
{
	const uint8_t *occ = dl.occlusionGrid.data();
	const int occW = dl.occlusionW;
	const int occH = dl.occlusionH;
	const int rTiles = std::clamp(static_cast<int>(std::ceil(light.radius)) + 1, 2, 16);
	int minTx = static_cast<int>(std::floor(light.wx)) - rTiles;
	int maxTx = static_cast<int>(std::floor(light.wx)) + rTiles;
	int minTy = static_cast<int>(std::floor(light.wy)) - rTiles;
	int maxTy = static_cast<int>(std::floor(light.wy)) + rTiles;
	if (useClip) {
		minTx = std::max(minTx, clipMinTx);
		maxTx = std::min(maxTx, clipMaxTx);
		minTy = std::max(minTy, clipMinTy);
		maxTy = std::min(maxTy, clipMaxTy);
		if (minTx >= maxTx || minTy >= maxTy) {
			out.ox = minTx;
			out.oy = minTy;
			out.gw = 0;
			out.gh = 0;
			out.vis.clear();
			return;
		}
	}
	out.ox = minTx;
	out.oy = minTy;
	out.gw = (maxTx - minTx) * VisSub + 1;
	out.gh = (maxTy - minTy) * VisSub + 1;
	const size_t total = static_cast<size_t>(out.gw) * out.gh;
	VisRawScratch.assign(total, 0);
	VisSolidScratch.resize(total);
	VisTmpScratch.resize(total);
	out.vis.resize(total);

	const float maxR2 = (light.radius + 1.5f) * (light.radius + 1.5f);
	constexpr float InvSub = 1.0f / VisSub;

	// Fast 1-tap DDA + 3x3 separable [1, 2, 1]/4 tent blur over open cells (~0.5-tile soft penumbra at 5x lower DDA cost)
	for (int gy = 0; gy < out.gh; ++gy) {
		const float cy = out.oy + (gy + 0.5f) * InvSub;
		const float dy = cy - light.wy;
		const float dy2 = dy * dy;
		const int ty = static_cast<int>(std::floor(cy));
		const size_t rowBase = static_cast<size_t>(gy) * out.gw;
		for (int gx = 0; gx < out.gw; ++gx) {
			const float cx = out.ox + (gx + 0.5f) * InvSub;
			const float dx = cx - light.wx;
			const int tx = static_cast<int>(std::floor(cx));
			const bool solid = IsTileSolidAt(occ, occW, occH, tx, ty)
			    && !IsFreestandingPillarAt(occ, occW, occH, tx, ty);
			VisSolidScratch[rowBase + gx] = solid ? 1 : 0;
			if (dx * dx + dy2 > maxR2) continue;
			VisRawScratch[rowBase + gx] = TraceWallVisibilityDDAImpl(occ, occW, occH, light.wx, light.wy, cx, cy) > 0.5f ? 255 : 0;
		}
	}

	auto divWsum = [](int acc, int wsum) -> uint8_t {
		if (wsum == 4) return static_cast<uint8_t>(acc >> 2);
		if (wsum == 2) return static_cast<uint8_t>(acc >> 1);
		return static_cast<uint8_t>((acc * 341 + 512) >> 10); // wsum == 3
	};

	// Single 3x3 separable [1, 2, 1]/4 soft-penumbra blur over open cells only (solid-behind-wall cells stay strictly 0 -> zero wall bleed!)
	const uint8_t *raw = VisRawScratch.data();
	const uint8_t *solidCell = VisSolidScratch.data();
	uint8_t *tmp = VisTmpScratch.data();
	uint8_t *dst = out.vis.data();
	for (int gy = 0; gy < out.gh; ++gy) {
		const size_t rowBase = static_cast<size_t>(gy) * out.gw;
		for (int gx = 0; gx < out.gw; ++gx) {
			const size_t idx = rowBase + gx;
			if (solidCell[idx] != 0) {
				tmp[idx] = raw[idx];
				continue;
			}
			int acc = raw[idx] * 2;
			int wsum = 2;
			if (gx > 0 && solidCell[idx - 1] == 0) {
				acc += raw[idx - 1];
				wsum += 1;
			}
			if (gx + 1 < out.gw && solidCell[idx + 1] == 0) {
				acc += raw[idx + 1];
				wsum += 1;
			}
			tmp[idx] = divWsum(acc, wsum);
		}
	}
	for (int gy = 0; gy < out.gh; ++gy) {
		const size_t rowBase = static_cast<size_t>(gy) * out.gw;
		for (int gx = 0; gx < out.gw; ++gx) {
			const size_t idx = rowBase + gx;
			if (solidCell[idx] != 0) {
				dst[idx] = tmp[idx];
				continue;
			}
			int acc = tmp[idx] * 2;
			int wsum = 2;
			if (gy > 0 && solidCell[idx - out.gw] == 0) {
				acc += tmp[idx - out.gw];
				wsum += 1;
			}
			if (gy + 1 < out.gh && solidCell[idx + out.gw] == 0) {
				acc += tmp[idx + out.gw];
				wsum += 1;
			}
			dst[idx] = divWsum(acc, wsum);
		}
	}
}

inline float SampleVisGrid(const VisGrid *grid, float tx, float ty)
{
	if (grid == nullptr || grid->vis.empty()) return 1.0f;
	const float fx = (tx - grid->ox) * VisSub - 0.5f;
	const float fy = (ty - grid->oy) * VisSub - 0.5f;
	if (fx < 0.0f || fy < 0.0f) return 0.0f;
	const int x0 = static_cast<int>(fx);
	const int y0 = static_cast<int>(fy);
	if (x0 + 1 >= grid->gw || y0 + 1 >= grid->gh) return 0.0f;
	const float u = fx - x0;
	const float v = fy - y0;
	const size_t r0 = static_cast<size_t>(y0) * grid->gw + x0;
	const size_t r1 = r0 + grid->gw;
	const uint8_t *vis = grid->vis.data();
	const float c00 = vis[r0];
	const float c10 = vis[r0 + 1];
	const float c01 = vis[r1];
	const float c11 = vis[r1 + 1];
	const float top = c00 + (c10 - c00) * u;
	const float bot = c01 + (c11 - c01) * u;
	return (top + (bot - top) * v) * (1.0f / 255.0f);
}

inline float SampleDLightBilinear(const DynamicLightSnapshot &dl, float tx, float ty)
{
	if (dl.dungeonLightGrid.empty() || dl.dungeonLightW <= 0 || dl.dungeonLightH <= 0) return 0.0f;
	const float fx = tx - 0.5f;
	const float fy = ty - 0.5f;
	if (fx >= 0.0f && fy >= 0.0f) {
		const int x0 = static_cast<int>(fx);
		const int y0 = static_cast<int>(fy);
		if (x0 + 1 < dl.dungeonLightW && y0 + 1 < dl.dungeonLightH) {
			const float u = fx - x0;
			const float v = fy - y0;
			const size_t r0 = static_cast<size_t>(y0) * dl.dungeonLightW + x0;
			const size_t r1 = r0 + dl.dungeonLightW;
			const uint8_t *g = dl.dungeonLightGrid.data();
			const float c00 = g[r0];
			const float c10 = g[r0 + 1];
			const float c01 = g[r1];
			const float c11 = g[r1 + 1];
			const float top = c00 + (c10 - c00) * u;
			const float bot = c01 + (c11 - c01) * u;
			return top + (bot - top) * v;
		}
	}
	const int x0 = static_cast<int>(std::floor(fx));
	const int y0 = static_cast<int>(std::floor(fy));
	const float u = fx - x0;
	const float v = fy - y0;
	auto at = [&](int x, int y) -> float {
		if (x < 0 || y < 0 || x >= dl.dungeonLightW || y >= dl.dungeonLightH) return 15.0f;
		return static_cast<float>(dl.dungeonLightGrid[static_cast<size_t>(y) * dl.dungeonLightW + x]);
	};
	const float c00 = at(x0, y0);
	const float c10 = at(x0 + 1, y0);
	const float c01 = at(x0, y0 + 1);
	const float c11 = at(x0 + 1, y0 + 1);
	const float top = c00 + (c10 - c00) * u;
	const float bot = c01 + (c11 - c01) * u;
	return top + (bot - top) * v;
}

void ProjectShadowPointImpl(float fx, float fy, float lx, float ly, float lz, float h, float &dsx, float &dsy)
{
	const float denom = std::max(lz, 0.65f);
	float dtx = (fx - lx) / denom;
	float dty = (fy - ly) / denom;
	const float len = std::sqrt(dtx * dtx + dty * dty);
	if (len > 1.8f) {
		const float s = 1.8f / len;
		dtx *= s;
		dty *= s;
	}
	dtx *= h;
	dty *= h;
	dsx = (dtx - dty) * 32.0f;
	dsy = (dtx + dty) * 16.0f;
}

void PrepareTier1Shadows(const DynamicLightSnapshot &dl, int palW, int palH)
{
	ShadowLayerCount = 0;
	const int newW = palW * ShadowScale;
	const int newH = palH * ShadowScale;
	const bool sizeChanged = (newW != ShadowW || newH != ShadowH);
	ShadowW = newW;
	ShadowH = newH;
	if (dl.casters.empty() || FrameLights.empty()) return;

	const size_t mapBytes = static_cast<size_t>(ShadowW) * ShadowH;
	auto getOrAllocLayer = [&](int lightIdx) -> int {
		if (FrameLights[lightIdx].shadowLayer >= 0) return FrameLights[lightIdx].shadowLayer;
		if (ShadowLayerCount >= MaxShadowLayers) return -1;
		const int li = ShadowLayerCount++;
		ShadowLayer &layer = ShadowLayers[li];
		layer.lightIndex = lightIdx;
		layer.minX = ShadowW;
		layer.minY = ShadowH;
		layer.maxX = -1;
		layer.maxY = -1;
		if (sizeChanged || layer.map.size() != mapBytes) {
			layer.map.assign(mapBytes, 255);
		} else if (layer.prevMaxX >= layer.prevMinX && layer.prevMaxY >= layer.prevMinY) {
			const int cx0 = std::max(0, layer.prevMinX - 2);
			const int cy0 = std::max(0, layer.prevMinY - 2);
			const int cx1 = std::min(ShadowW - 1, layer.prevMaxX + 2);
			const int cy1 = std::min(ShadowH - 1, layer.prevMaxY + 2);
			const size_t rowBytes = static_cast<size_t>(cx1 - cx0 + 1);
			for (int y = cy0; y <= cy1; ++y)
				std::memset(&layer.map[static_cast<size_t>(y) * ShadowW + cx0], 255, rowBytes);
		}
		layer.prevMinX = ShadowW;
		layer.prevMinY = ShadowH;
		layer.prevMaxX = -1;
		layer.prevMaxY = -1;
		FrameLights[lightIdx].shadowLayer = li;
		return li;
	};

	for (const RecordedCaster &c : dl.casters) {
		if (c.image == 0 || c.image >= Images.size()) continue;
		const HdImage &img = Images[c.image];
		if (!img.resident || img.w <= 0 || img.h <= 0 || img.loW <= 0 || img.loH <= 0) continue;

		// Select top 1-2 dominant shadow-casting lights for this caster
		int bestIdx[2] = { -1, -1 };
		float bestScore[2] = { 0.08f, 0.08f };
		for (int li = 0; li < static_cast<int>(FrameLights.size()); ++li) {
			const PreparedLight &pl = FrameLights[li];
			if ((pl.l.flags & LightFlagSpriteShadow) == 0) continue;
			const float dx = pl.l.wx - c.footWx;
			const float dy = pl.l.wy - c.footWy;
			const float dz = pl.l.wz;
			const float d2 = dx * dx + dy * dy + dz * dz;
			const float r2 = pl.l.radius * pl.l.radius;
			if (d2 >= r2) continue;
			const float u = 1.0f - d2 / r2;
			const float atten = (u * u) / (1.0f + 0.35f * d2);
			const float vis = SampleVisGrid(pl.visGrid, c.footWx, c.footWy);
			const float score = pl.l.intensity * atten * vis;
			if (score > bestScore[0]) {
				bestScore[1] = bestScore[0];
				bestIdx[1] = bestIdx[0];
				bestScore[0] = score;
				bestIdx[0] = li;
			} else if (score > bestScore[1]) {
				bestScore[1] = score;
				bestIdx[1] = li;
			}
		}

		const bool indexed = !img.idx.empty();
		const int step = std::max(1, Scale / ShadowScale);
		const float invScaleW = static_cast<float>(img.loW) / static_cast<float>(img.w);
		const float invScaleH = static_cast<float>(img.loH) / static_cast<float>(img.h);
		const float stepX2 = invScaleW * ShadowScale;

		for (int k = 0; k < 2; ++k) {
			if (bestIdx[k] < 0) continue;
			const int layerIdx = getOrAllocLayer(bestIdx[k]);
			if (layerIdx < 0) continue;
			ShadowLayer &layer = ShadowLayers[layerIdx];
			const DynamicLight &light = FrameLights[bestIdx[k]].l;
			const float baseStrength = std::clamp(bestScore[k] * 0.72f, 0.18f, 0.68f);

			// Hoist shadow projection direction (constant for all rows of this caster)
			const float denom = std::max(light.wz, 0.65f);
			float dtx = (c.footWx - light.wx) / denom;
			float dty = (c.footWy - light.wy) / denom;
			const float len2 = dtx * dtx + dty * dty;
			if (len2 > 1.8f * 1.8f) {
				const float s = 1.8f / std::sqrt(len2);
				dtx *= s;
				dty *= s;
			}
			const float dirSx = (dtx - dty) * 32.0f;
			const float dirSy = (dtx + dty) * 16.0f;

			const int vStart = std::max(0, img.storedTop);
			const int vEnd = std::min(img.h, img.storedTop + img.storedRows);
			for (int v = vStart; v < vEnd; v += step) {
				const float sy1 = c.top + v * invScaleH;
				const float h = std::max(0.0f, (c.footSy - sy1) * (1.0f / 32.0f));
				if (h <= 0.0f && sy1 > c.footSy + 6.0f) continue;
				const float dsx = dirSx * h;
				const float dsy = dirSy * h;
				const int ty2 = static_cast<int>((c.footSy + dsy) * ShadowScale);
				if (ty2 < 0 || ty2 >= ShadowH) continue;

				const float baseTx2 = (c.left + dsx) * ShadowScale;
				int uStart = 0;
				int uEnd = img.w;
				if (baseTx2 < 0.0f) {
					uStart = static_cast<int>(std::ceil(-baseTx2 / stepX2));
					uStart = ((uStart + step - 1) / step) * step;
				}
				if (baseTx2 + static_cast<float>(uEnd - 1) * stepX2 >= static_cast<float>(ShadowW)) {
					uEnd = std::min(uEnd, static_cast<int>(std::floor((static_cast<float>(ShadowW) - baseTx2) / stepX2)) + 1);
				}
				if (uStart >= uEnd) continue;

				const float tipFade = std::clamp(1.0f - h * 0.28f, 0.25f, 1.0f);
				const uint8_t sVal = static_cast<uint8_t>(std::clamp(1.0f - baseStrength * tipFade, 0.25f, 1.0f) * 255.0f);
				const uint8_t *indices = indexed ? Row8(img, v) : nullptr;
				const uint32_t *row32 = indexed ? nullptr : Row32(img, v);
				uint8_t *dstRow = &layer.map[static_cast<size_t>(ty2) * ShadowW];
				int rowMinX = ShadowW;
				int rowMaxX = -1;
				for (int u = uStart; u < uEnd; u += step) {
					const uint32_t px = indexed ? img.colours[indices[u]] : row32[u];
					if ((px >> 24) < 180) continue; // exclude baked shadow2 soft ellipse (alpha <= 165)
					const int tx2 = static_cast<int>(baseTx2 + u * stepX2);
					if (tx2 >= 0 && tx2 < ShadowW) {
						if (sVal < dstRow[tx2]) dstRow[tx2] = sVal;
						if (tx2 + 1 < ShadowW && sVal < dstRow[tx2 + 1]) dstRow[tx2 + 1] = sVal;
						if (tx2 < rowMinX) rowMinX = tx2;
						const int txEnd = tx2 + 1 < ShadowW ? tx2 + 1 : ShadowW - 1;
						if (txEnd > rowMaxX) rowMaxX = txEnd;
					}
				}
				if (rowMaxX >= rowMinX) {
					if (rowMinX < layer.minX) layer.minX = rowMinX;
					if (rowMaxX > layer.maxX) layer.maxX = rowMaxX;
					if (ty2 < layer.minY) layer.minY = ty2;
					if (ty2 > layer.maxY) layer.maxY = ty2;
				}
			}

			// Tight contact AO ellipse right under the caster's feet (r ~ 0.22 tiles = 14x7 orig px -> 28x14 at 2x)
			const int fx2 = c.footSx * ShadowScale;
			const int fy2 = c.footSy * ShadowScale;
			constexpr int AoRx = 14;
			constexpr int AoRy = 7;
			if (fx2 + AoRx >= 0 && fx2 - AoRx < ShadowW && fy2 + AoRy >= 0 && fy2 - AoRy < ShadowH) {
				for (int dy = -AoRy; dy <= AoRy; ++dy) {
					const int py = fy2 + dy;
					if (py < 0 || py >= ShadowH) continue;
					const float ny = static_cast<float>(dy) * (1.0f / AoRy);
					const float ny2 = ny * ny;
					uint8_t *dstRow = &layer.map[static_cast<size_t>(py) * ShadowW];
					const int dx0 = std::max(-AoRx, -fx2);
					const int dx1 = std::min(AoRx, ShadowW - 1 - fx2);
					for (int dx = dx0; dx <= dx1; ++dx) {
						const float nx = static_cast<float>(dx) * (1.0f / AoRx);
						const float r2 = nx * nx + ny2;
						if (r2 >= 1.0f) continue;
						const float ao = 1.0f - (1.0f - r2) * 0.42f;
						const uint8_t aoByte = static_cast<uint8_t>(std::clamp(ao, 0.45f, 1.0f) * 255.0f);
						const int px = fx2 + dx;
						if (aoByte < dstRow[px]) dstRow[px] = aoByte;
					}
				}
				layer.minX = std::min(layer.minX, std::max(0, fx2 - AoRx));
				layer.maxX = std::max(layer.maxX, std::min(ShadowW - 1, fx2 + AoRx));
				layer.minY = std::min(layer.minY, std::max(0, fy2 - AoRy));
				layer.maxY = std::max(layer.maxY, std::min(ShadowH - 1, fy2 + AoRy));
			}
		}
	}

	// Fast 1-tap separable [1, 2, 1]/4 penumbra blur over each layer's dirty bbox
	for (int li = 0; li < ShadowLayerCount; ++li) {
		ShadowLayer &layer = ShadowLayers[li];
		if (layer.maxX < layer.minX || layer.maxY < layer.minY) continue;
		layer.prevMinX = layer.minX;
		layer.prevMinY = layer.minY;
		layer.prevMaxX = layer.maxX;
		layer.prevMaxY = layer.maxY;
		const int x0 = std::max(1, layer.minX - 1);
		const int y0 = std::max(1, layer.minY - 1);
		const int x1 = std::min(ShadowW - 2, layer.maxX + 1);
		const int y1 = std::min(ShadowH - 2, layer.maxY + 1);
		const int bw = x1 - x0 + 1;
		const int bh = y1 - y0 + 1;
		if (bw <= 0 || bh <= 0) continue;
		ShadowBlurTmp.resize(static_cast<size_t>(bw) * bh);
		uint8_t *tmp = ShadowBlurTmp.data();
		for (int y = y0; y <= y1; ++y) {
			const uint8_t *src = &layer.map[static_cast<size_t>(y) * ShadowW];
			uint8_t *dst = &tmp[static_cast<size_t>(y - y0) * bw];
			for (int x = x0; x <= x1; ++x)
				dst[x - x0] = static_cast<uint8_t>((src[x - 1] + src[x] * 2 + src[x + 1]) >> 2);
		}
		for (int y = y0 + 1; y < y1; ++y) {
			const uint8_t *r0 = &tmp[static_cast<size_t>(y - 1 - y0) * bw];
			const uint8_t *r1 = &tmp[static_cast<size_t>(y - y0) * bw];
			const uint8_t *r2 = &tmp[static_cast<size_t>(y + 1 - y0) * bw];
			uint8_t *dst = &layer.map[static_cast<size_t>(y) * ShadowW];
			for (int x = x0; x <= x1; ++x) {
				const int bx = x - x0;
				dst[x] = static_cast<uint8_t>((r0[bx] + r1[bx] * 2 + r2[bx]) >> 2);
			}
		}
	}
}

void PrepareDynamicLighting(SDL_Surface *pal)
{
	DynamicLightingActive = false;
	FrameLights.clear();
	DynamicVisGridCount = 0;
	ShadowLayerCount = 0;

	if (Src.dynLight == nullptr) return;
	const DynamicLightSnapshot &dl = *Src.dynLight;
	if (!dl.viewTransformValid || dl.viewIsTown || dl.lights.empty())
		return;

	if (dl.occlusionGeneration != StaticVisCacheGen) {
		StaticVisCache.clear();
		StaticVisCacheGen = dl.occlusionGeneration;
	}

	FrameFadeFactor = static_cast<float>(FadeLevel(pal->format->palette->colors)) * (1.0f / 256.0f);
	if (FrameFadeFactor <= 0.001f) return;

	const int w = pal->w;
	const int h = pal->h;
	LightBinW = (w + (1 << LightBinShift) - 1) >> LightBinShift;
	LightBinH = (h + (1 << LightBinShift) - 1) >> LightBinShift;
	LightBins.assign(static_cast<size_t>(LightBinW) * LightBinH, LightBin {});

	// Compute visible viewport world-tile bounding box (with margin for tall walls/pillars & blur) for clipping dynamic light VisGrids
	const float vx0 = static_cast<float>(std::max(0, Src.viewX0));
	const float vx1 = static_cast<float>(std::min(w, Src.viewX1));
	const float vy0 = static_cast<float>(std::max(0, Src.viewY0));
	const float vy1 = static_cast<float>(std::min(h, Src.viewY1));
	auto screenToTx = [&](float sx, float sy) {
		return dl.camTx + (sx - dl.camCx) * (1.0f / 64.0f) + (sy - dl.camCy) * (1.0f / 32.0f);
	};
	auto screenToTy = [&](float sx, float sy) {
		return dl.camTy - (sx - dl.camCx) * (1.0f / 64.0f) + (sy - dl.camCy) * (1.0f / 32.0f);
	};
	const float cTx0 = screenToTx(vx0, vy0);
	const float cTx1 = screenToTx(vx1, vy0);
	const float cTx2 = screenToTx(vx0, vy1);
	const float cTx3 = screenToTx(vx1, vy1);
	const float cTy0 = screenToTy(vx0, vy0);
	const float cTy1 = screenToTy(vx1, vy0);
	const float cTy2 = screenToTy(vx0, vy1);
	const float cTy3 = screenToTy(vx1, vy1);
	const int clipMinTx = static_cast<int>(std::floor(std::min({ cTx0, cTx1, cTx2, cTx3 }))) - 3;
	const int clipMaxTx = static_cast<int>(std::ceil(std::max({ cTx0, cTx1, cTx2, cTx3 }))) + 4;
	const int clipMinTy = static_cast<int>(std::floor(std::min({ cTy0, cTy1, cTy2, cTy3 }))) - 3;
	const int clipMaxTy = static_cast<int>(std::ceil(std::max({ cTy0, cTy1, cTy2, cTy3 }))) + 4;

	const float t = static_cast<float>(dl.viewFrameTick) * 0.18f;
	for (const DynamicLight &src : dl.lights) {
		if (src.radius <= 0.1f || src.intensity <= 0.001f) continue;
		PreparedLight pl;
		pl.l = src;
		if ((pl.l.flags & LightFlagFlicker) != 0) {
			const float phase = static_cast<float>(pl.l.id * 2654435761U & 0xFFFFU) * (6.283185f / 65536.0f);
			const float wave = 0.65f * std::sin(t * 1.13f + phase) + 0.35f * std::sin(t * 2.71f + phase * 1.7f);
			pl.l.intensity *= (1.0f + 0.07f * wave);
		}
		// Screen-space bounding box of this light in 1x pixels
		const float lsx = dl.camCx + (pl.l.wx - dl.camTx) * 32.0f - (pl.l.wy - dl.camTy) * 32.0f;
		const float lsy = dl.camCy + (pl.l.wx - dl.camTx) * 16.0f + (pl.l.wy - dl.camTy) * 16.0f;
		const float radPxX = pl.l.radius * 36.0f + 48.0f;
		const float radPxY = pl.l.radius * 22.0f + 128.0f; // extra headroom above for tall walls/pillars
		const int bx0 = std::clamp(static_cast<int>(std::floor(lsx - radPxX)) >> LightBinShift, 0, LightBinW - 1);
		const int bx1 = std::clamp(static_cast<int>(std::ceil(lsx + radPxX)) >> LightBinShift, 0, LightBinW - 1);
		const int by0 = std::clamp(static_cast<int>(std::floor(lsy - radPxY)) >> LightBinShift, 0, LightBinH - 1);
		const int by1 = std::clamp(static_cast<int>(std::ceil(lsy + radPxY * 0.65f)) >> LightBinShift, 0, LightBinH - 1);
		if (lsx + radPxX < 0 || lsx - radPxX > w || lsy + radPxY * 0.65f < 0 || lsy - radPxY > h)
			continue; // off-screen

		if ((pl.l.flags & LightFlagWallShadow) != 0 && !dl.occlusionGrid.empty()) {
			if ((pl.l.flags & LightFlagStatic) != 0) {
				const uint64_t key = (static_cast<uint64_t>(pl.l.id) << 32)
				    ^ (static_cast<uint64_t>(static_cast<int>(pl.l.wx * 16.0f) & 0xFFFF) << 16)
				    ^ static_cast<uint64_t>(static_cast<int>(pl.l.wy * 16.0f) & 0xFFFF)
				    ^ (static_cast<uint64_t>(dl.occlusionGeneration) * 0x9E3779B97F4A7C15ULL);
				auto it = StaticVisCache.find(key);
				if (it == StaticVisCache.end()) {
					VisGrid g;
					BuildVisGrid(dl, pl.l, g);
					it = StaticVisCache.emplace(key, std::move(g)).first;
				}
				pl.visGrid = &it->second;
			} else {
				if (DynamicVisGridCount >= DynamicVisGrids.size())
					DynamicVisGrids.emplace_back();
				VisGrid &g = DynamicVisGrids[DynamicVisGridCount++];
				BuildVisGrid(dl, pl.l, g, clipMinTx, clipMaxTx, clipMinTy, clipMaxTy, true);
				pl.visGrid = &g;
			}
		}

		const uint8_t lightIdx = static_cast<uint8_t>(FrameLights.size());
		FrameLights.push_back(pl);
		for (int by = by0; by <= by1; ++by) {
			for (int bx = bx0; bx <= bx1; ++bx) {
				LightBin &bin = LightBins[static_cast<size_t>(by) * LightBinW + bx];
				if (bin.count < MaxLightsPerBin) {
					bin.idx[bin.count++] = lightIdx;
				} else {
					// Replace lowest-intensity light in this bin if current light is brighter
					int weakest = 0;
					for (int k = 1; k < MaxLightsPerBin; ++k)
						if (FrameLights[bin.idx[k]].l.intensity < FrameLights[bin.idx[weakest]].l.intensity) weakest = k;
					if (pl.l.intensity > FrameLights[bin.idx[weakest]].l.intensity)
						bin.idx[weakest] = lightIdx;
				}
			}
		}
		if (FrameLights.size() >= 64) break;
	}

	if (FrameLights.empty()) return;
	RegionHasDarkInterior = dl.regionGrid.empty()
	    || std::find(dl.regionGrid.begin(), dl.regionGrid.end(), uint8_t { 1 }) != dl.regionGrid.end();
	PrepareTier1Shadows(dl, w, h);
	DynamicLightingActive = true;
}

inline DecodedNormal DecodeNormalFast(uint8_t r, uint8_t g, uint8_t b, const ColorSpaceLuts &luts)
{
	DecodedNormal out;
	float nx = luts.normalComp[r];
	float ny = luts.normalComp[g];
	const float xy2 = nx * nx + ny * ny;
	if (xy2 > 1.0f) {
		const float inv = 1.0f / std::sqrt(xy2);
		nx *= inv;
		ny *= inv;
		out.nz = 0.0f;
	} else {
		out.nz = luts.sqrtOneMinus[static_cast<int>(xy2 * 1024.0f + 0.5f)];
	}
	out.nx = nx;
	out.ny = ny;
	out.roughness = static_cast<float>(b) * (1.0f / 255.0f);
	return out;
}

// (the per-block light models and the 4-wide shading below are lambdas for clarity; they must cost what the inline code did)
#if defined(__GNUC__) || defined(__clang__)
#define HD_INLINE_LAMBDA __attribute__((always_inline))
#else
#define HD_INLINE_LAMBDA
#endif

bool SampleBlockDynamicLit(const HdImage &img, const PixelProvenance &p, int x, int y, SDL_Color c, uint32_t *dst, int outW, const uint32_t *under,
    float floorFactor, int footRow, const SDL_Color *live, OutlineCache *outlineCache, bool daylightAdditive = false, bool *daylightUnlit = nullptr)
{
	const int n = Scale;
	const int sx = x - p.left;
	const int sy = y - p.top;
	const bool outlined = p.outline != 0 && !img.outlineAlpha.empty();
	const int pad = outlined ? 1 : 0;
	if (sx < -pad || sy < -pad || sx >= img.loW + pad || sy >= img.loH + pad) return false;
	const bool inArt = sx >= 0 && sy >= 0 && sx < img.loW && sy < img.loH;
	const bool exactScale = (img.w == img.loW * n && img.h == img.loH * n);
	const bool indexed = !img.idx.empty();
	const bool hasNormal = !img.normalRgb.empty();
	const uint32_t *colours = img.colours.data();
	const DynamicLightSnapshot &dl = *Src.dynLight;
	const ColorSpaceLuts &luts = GetColorLuts();

	int us[8];
	if (sx >= 0 && sx < img.loW) {
		if (exactScale) {
			for (int i = 0; i < n; ++i)
				us[i] = sx * n + i;
		} else {
			for (int i = 0; i < n; ++i)
				us[i] = std::min(img.w - 1, (sx * n + i) * img.w / (img.loW * n));
		}
	}

	SDL_Color oc { 0, 0, 0, 255 };
	bool skipShadow = false;
	if (outlined && !Src.drawOutlines->empty()) {
		if (outlineCache != nullptr && outlineCache->serial == p.serial) {
			if (outlineCache->valid) {
				if (live != nullptr) oc = live[outlineCache->color];
				skipShadow = outlineCache->skipShadow;
			}
		} else {
			const auto found = Src.drawOutlines->find(p.serial);
			if (found != Src.drawOutlines->end()) {
				if (live != nullptr) oc = live[found->second.color];
				skipShadow = found->second.skipShadow;
				if (outlineCache != nullptr) *outlineCache = { p.serial, true, found->second.color, found->second.skipShadow };
			} else if (outlineCache != nullptr) {
				*outlineCache = { p.serial, false, 0, false };
			}
		}
	}

	const int bx = std::clamp(x >> LightBinShift, 0, LightBinW - 1);
	const int by = std::clamp(y >> LightBinShift, 0, LightBinH - 1);
	const LightBin &bin = LightBins[static_cast<size_t>(by) * LightBinW + bx];
	if (daylightAdditive && bin.count == 0) {
		if (daylightUnlit != nullptr) *daylightUnlit = true;
		return false;
	}
	const int ow = img.w + 2 * n;
	const float invN = 1.0f / static_cast<float>(n);
	const bool suppressShadow2 = ShadowLayerCount > 0 && img.hasShadow2 && sy > img.loH - 14;
	const DecodedNormal fallbackFloor { 0.0f, 0.0f, 1.0f, 0.88f };
	const DecodedNormal fallbackTile { 0.30f, 0.30f, 0.905f, 0.85f };
	const DecodedNormal fallbackSprite { 0.38f, 0.38f, 0.84f, 0.72f };

	// Precompute smooth per-1x-pixel world position, dLight fog-of-war envelope, and active light vectors once for the entire n x n HD block.
	// A pillar's pixel lies on the ground under it when its normal faces up (a floor, a table top, a beam's top), else on a wall standing on
	// the pillar's own square: the two give the light different places in the world. A block whose HD pixels are of both kinds (where a
	// surface turns, a beam's top against the wall's face) gets both (LightModel), and each HD pixel takes the one its own normal says, so the
	// light follows the art's edges, not the 1x blocks.
	const float cx1 = static_cast<float>(x) + 0.5f;
	const float cy1 = static_cast<float>(y) + 0.5f;
	DecodedNormal repNrm = p.floor != 0 ? fallbackFloor : (img.isTile ? fallbackTile : fallbackSprite);
	uint8_t repRoughByte = p.floor != 0 ? 224 : (img.isTile ? 217 : 184);
	if (inArt && hasNormal) {
		const int cu = exactScale ? (sx * n + (n >> 1)) : std::min(img.w - 1, (sx * n + (n >> 1)) * img.w / (img.loW * n));
		const int cv = exactScale ? (sy * n + (n >> 1)) : std::min(img.h - 1, (sy * n + (n >> 1)) * img.h / (img.loH * n));
		if (const uint8_t *rnRow = RowNormal(img, cv); rnRow != nullptr) {
			const uint8_t *rn = &rnRow[cu * 3];
			if (rn[0] != 0 || rn[1] != 0) {
				repNrm = DecodeNormalFast(rn[0], rn[1], rn[2], luts);
				repRoughByte = rn[2];
			}
		}
	}
	const bool isFloorBlock = p.floor != 0 || (img.isTile && repNrm.nz > 0.85f);
	// A pillar's ground is its floor diamond (the bottom 32 rows' diamond of its picture). Above it, a pixel that faces up may be ground of
	// the squares behind drawn over them (a cave's or a dirt fill's top) or a raised top (a wall's cap, a bone ridge): the floor model lights
	// it as the ground behind, which for a raised top can lie in the dark. On a raised top (normalRaised: an upright face of the pillar below
	// it, off the diamond) the floor model may only add light to the wall model's
	// (each HD pixel: wall + share * max(0, floor - wall)), never take it away; on the diamond the two mix as they are. The change from one
	// rule to the other fades over DiamondFade (diamond units: 1/16 is one original pixel up).
	constexpr float DiamondFade = 0.125f;
	const auto diamondDist = [&](float px, float py) { // (pillar picture coordinates, original pixels from its top-left)
		const float up = static_cast<float>(img.loH) - py;
		return std::abs(px - 32.0f) * (1.0f / 32.0f) + std::abs(up - 16.0f) * (1.0f / 16.0f);
	};
	int groundState = 1; // 1 the block lies wholly on the diamond, or isn't a raised top; 0 wholly off it (and its fade); 2 across its edge
	if (img.isTile && p.floor == 0 && inArt && img.normalRaised.size() == static_cast<size_t>(img.loW) * img.loH
	    && img.normalRaised[static_cast<size_t>(sy) * img.loW + sx] != 0) {
		float dmin = 1e9f, dmax = 0.0f;
		for (const float cy : { 0.0f, 1.0f })
			for (const float cx : { 0.0f, 1.0f }) {
				const float d = diamondDist(static_cast<float>(sx) + cx, static_cast<float>(sy) + cy);
				dmin = std::min(dmin, d);
				dmax = std::max(dmax, d);
			}
		// (the diamond's tips can lie inside a block whose corners are all off it)
		const float tipX = std::clamp(32.0f, static_cast<float>(sx), static_cast<float>(sx + 1));
		const float tipY = std::clamp(static_cast<float>(img.loH - 16), static_cast<float>(sy), static_cast<float>(sy + 1));
		dmin = std::min(dmin, diamondDist(tipX, tipY));
		groundState = dmin >= 1.0f + DiamondFade ? 0 : (dmax <= 1.0f ? 1 : 2);
	}

	// Each HD pixel's share of the floor model (upShare), from the blocks' shares (normalKinds) interpolated at the pixel; a block whose
	// pixels all have its own model's share is lit by that model alone, as before. ``otherNrm``: the other model's normal.
	bool mixed = false;
	float upShare[64];
	float onGround[64]; // (per HD pixel: 1 on the floor diamond, 0 off it: see groundState)
	DecodedNormal otherNrm = isFloorBlock ? fallbackTile : fallbackFloor;
	if (img.isTile && p.floor == 0 && inArt && hasNormal && exactScale && n <= 8 && img.normalKinds.size() == static_cast<size_t>(img.loW) * img.loH
	    && img.normalKinds[static_cast<size_t>(sy) * img.loW + sx] != 255) {
		const uint8_t *kinds = img.normalKinds.data();
		const float own = kinds[static_cast<size_t>(sy) * img.loW + sx] * (1.0f / 250.0f);
		const auto shareAt = [&](int bx2, int by2) {
			if (bx2 < 0 || by2 < 0 || bx2 >= img.loW || by2 >= img.loH) return own;
			const uint8_t k = kinds[static_cast<size_t>(by2) * img.loW + bx2];
			return k == 255 ? own : k * (1.0f / 250.0f);
		};
		const float target = isFloorBlock ? 1.0f : 0.0f;
		// (most blocks: they and the eight round them are all of the block's own kind: nothing to interpolate)
		const uint8_t pure = isFloorBlock ? 250 : 0;
		bool allPure = true;
		for (int dy = -1; dy <= 1 && allPure; ++dy)
			for (int dx = -1; dx <= 1; ++dx) {
				const int bx2 = sx + dx, by2 = sy + dy;
				if (bx2 < 0 || by2 < 0 || bx2 >= img.loW || by2 >= img.loH) continue;
				const uint8_t k = kinds[static_cast<size_t>(by2) * img.loW + bx2];
				if (k != pure && k != 255) {
					allPure = false;
					break;
				}
			}
		for (int j = 0; j < n && !(allPure && (groundState == 1 || !isFloorBlock)); ++j) {
			const float fy = (j + 0.5f) / n - 0.5f; // (from the block's centre, in blocks)
			const int ny2 = fy < 0 ? sy - 1 : sy + 1;
			const float wy = std::abs(fy);
			for (int i = 0; i < n; ++i) {
				const float fx = (i + 0.5f) / n - 0.5f;
				const int nx2 = fx < 0 ? sx - 1 : sx + 1;
				const float wx = std::abs(fx);
				const float top = own + (shareAt(nx2, sy) - own) * wx;
				const float bottom = shareAt(sx, ny2) + (shareAt(nx2, ny2) - shareAt(sx, ny2)) * wx;
				const float share = allPure ? target : top + (bottom - top) * wy;
				float ground = 1.0f;
				if (groundState == 0) {
					ground = 0.0f;
				} else if (groundState == 2) {
					const float d = diamondDist(static_cast<float>(sx) + (i + 0.5f) / n, static_cast<float>(sy) + (j + 0.5f) / n);
					ground = std::clamp((1.0f + DiamondFade - d) * (1.0f / DiamondFade), 0.0f, 1.0f);
				}
				upShare[j * n + i] = share;
				onGround[j * n + i] = ground;
				if (std::abs(share - target) > 0.004f || (share > 0.004f && ground < 1.0f)) mixed = true;
			}
		}
	}
	if (mixed) { // (its other kind's normal: the first pixel of it, else the plain one)
		bool found = false;
		for (int j = 0; j < n && !found; ++j) {
			const int v = exactScale ? (sy * n + j) : std::min(img.h - 1, (sy * n + j) * img.h / (img.loH * n));
			const uint8_t *rnRow = RowNormal(img, v);
			if (rnRow == nullptr) break;
			for (int i = 0; i < n; ++i) {
				const uint8_t *rn = &rnRow[us[i] * 3];
				if (rn[0] == 0 && rn[1] == 0) continue;
				// (nz > 0.85 is nx^2 + ny^2 < 1 - 0.85^2: no square root for the pixels that agree with the block)
				const float nx = luts.normalComp[rn[0]], ny = luts.normalComp[rn[1]];
				if ((nx * nx + ny * ny < 0.2775f) != isFloorBlock) {
					otherNrm = DecodeNormalFast(rn[0], rn[1], rn[2], luts);
					found = true;
					break;
				}
			}
		}
	}

	// A caster's pixels (CastGlowScope): its spell lights them from all sides, even where the dungeon is dark
	const CastGlow *glow = nullptr;
	if (!Src.drawGlows->empty()) {
		const auto found = Src.drawGlows->find(p.serial);
		if (found != Src.drawGlows->end()) glow = &found->second;
	}

	constexpr float Vx = 0.6123724f;
	constexpr float Vy = 0.6123724f;
	constexpr float Vz = 0.5000000f;
	constexpr int MaxBlockLights = 4;

	struct BlockLight {
		float lx, ly, lz;
		float hx, hy, hz;
		float wr, wg, wb;
		int shadowLayer;
	};
	struct LightModel {
		float dLightVal = 15.0f;
		float ambR = 0, ambG = 0, ambB = 0;
		BlockLight lights[MaxBlockLights];
		int count = 0;
		bool anyShadow = false;
	};
	const auto buildModel = [&](bool floorModel, const DecodedNormal &mn, LightModel &m) HD_INLINE_LAMBDA {
		float footSy = cy1;
		float pz = 0.0f;
		if (!floorModel) {
			if (img.isTile) {
				const float wallSlope = 0.5f * std::clamp(mn.ny - mn.nx, -1.0f, 1.0f);
				footSy = static_cast<float>(p.top + img.loH - 16) + wallSlope * (cx1 - static_cast<float>(p.left + 32));
			} else {
				footSy = static_cast<float>(footRow); // (the draw's own floor point: FootRowOf)
			}
			pz = std::max(0.0f, (footSy - cy1) * (1.0f / 32.0f));
		}
		const float dxCam = cx1 - dl.camCx;
		const float dyCam = footSy - dl.camCy;
		const float tx = dl.camTx + dxCam * (1.0f / 64.0f) + dyCam * (1.0f / 32.0f);
		const float ty = dl.camTy - dxCam * (1.0f / 64.0f) + dyCam * (1.0f / 32.0f);

		const float dlTx = floorModel ? tx : tx + mn.nx * 0.35f;
		const float dlTy = floorModel ? ty : ty + mn.ny * 0.35f;
		m.dLightVal = dl.dungeonLightGrid.empty() ? static_cast<float>(p.light) : SampleDLightBilinear(dl, dlTx, dlTy);
		if (p.shade == ShadeLevel && p.light == 15 && m.dLightVal >= 14.5f) m.dLightVal = 15.0f;
		const bool black = m.dLightVal >= 14.95f && glow == nullptr;

		// Use dLight strictly as the dark-edge fog-of-war envelope (dLight >= 11.5..15) so interior lit tiles are not double-darkened.
		const float fogMask = daylightAdditive ? 1.0f : std::clamp((15.0f - m.dLightVal) * (1.0f / 3.5f), 0.0f, 1.0f);
		// (the glow is non-directional: it adds to the ambient, which no normal turns away)
		m.ambR = daylightAdditive ? 1.0f : ((img.figure ? 0.42f : 0.30f) * fogMask + (glow != nullptr ? glow->r : 0.0f));
		m.ambG = daylightAdditive ? 1.0f : ((img.figure ? 0.42f : 0.30f) * fogMask + (glow != nullptr ? glow->g : 0.0f));
		m.ambB = daylightAdditive ? 1.0f : ((img.figure ? 0.44f : 0.32f) * fogMask + (glow != nullptr ? glow->b : 0.0f));

		m.count = 0;
		m.anyShadow = false;
		if (black || bin.count == 0) return;
		struct CandLight {
			float score;
			float dx, dy, dz, d2, weight;
			uint8_t lightIdx;
		};
		CandLight cands[MaxBlockLights];
		int candCount = 0;
		const float visTx = floorModel ? tx : tx + mn.nx * 0.45f;
		const float visTy = floorModel ? ty : ty + mn.ny * 0.45f;
		for (uint8_t k = 0; k < bin.count; ++k) {
			const uint8_t li = bin.idx[k];
			const PreparedLight &pl = FrameLights[li];
			const DynamicLight &L = pl.l;
			if (glow != nullptr && L.id == glow->lightId) continue; // (the cast's own light: its glow lights its caster instead)
			const float dx = L.wx - tx;
			const float dy = L.wy - ty;
			const float dz = L.wz - pz;
			const float d2 = dx * dx + dy * dy + dz * dz;
			const float r2 = L.radius * L.radius;
			if (d2 >= r2) continue;
			const float u = 1.0f - d2 / r2;
			const float atten = (u * u) / (1.0f + 0.35f * d2);
			const float baseWeight = L.intensity * atten * fogMask * (daylightAdditive ? 0.55f : 1.0f);
			if (baseWeight <= 0.015f) continue;
			const float vWall = SampleVisGrid(pl.visGrid, visTx, visTy);
			const float weight = baseWeight * vWall;
			if (weight <= 0.015f) continue;
			const float score = weight * std::max({ L.r, L.g, L.b });
			if (candCount < MaxBlockLights) {
				cands[candCount++] = { score, dx, dy, dz, d2, weight, li };
			} else {
				int weakest = 0;
				for (int q = 1; q < MaxBlockLights; ++q)
					if (cands[q].score < cands[weakest].score) weakest = q;
				if (score > cands[weakest].score)
					cands[weakest] = { score, dx, dy, dz, d2, weight, li };
			}
		}

		const bool canShadow = floorModel || img.isTile;
		const int blkSx0 = x * ShadowScale;
		const int blkSy0 = y * ShadowScale;
		const int blkSx1 = blkSx0 + ShadowScale - 1;
		const int blkSy1 = blkSy0 + ShadowScale - 1;
		for (int k = 0; k < candCount; ++k) {
			const CandLight &cl = cands[k];
			const PreparedLight &pl = FrameLights[cl.lightIdx];
			const DynamicLight &L = pl.l;
			const float invD = 1.0f / std::max(std::sqrt(cl.d2), 0.001f);
			const float lx = cl.dx * invD;
			const float ly = cl.dy * invD;
			const float lz = cl.dz * invD;
			const float hx = lx + Vx;
			const float hy = ly + Vy;
			const float hz = lz + Vz;
			const float invH = 1.0f / std::max(std::sqrt(hx * hx + hy * hy + hz * hz), 1e-4f);
			int sLayer = -1;
			if (canShadow && pl.shadowLayer >= 0) {
				const ShadowLayer &sl = ShadowLayers[pl.shadowLayer];
				if (sl.maxX >= sl.minX && blkSx1 >= sl.minX - 1 && blkSx0 <= sl.maxX + 1 && blkSy1 >= sl.minY - 1 && blkSy0 <= sl.maxY + 1) {
					sLayer = pl.shadowLayer;
					m.anyShadow = true;
				}
			}
			m.lights[m.count++] = { lx, ly, lz, hx * invH, hy * invH, hz * invH, L.r * cl.weight, L.g * cl.weight, L.b * cl.weight, sLayer };
		}
	};

	LightModel primary, other;
	buildModel(isFloorBlock, repNrm, primary);
	if (mixed) buildModel(!isFloorBlock, otherNrm, other);
	const float dLightVal = mixed ? std::min(primary.dLightVal, other.dLightVal) : primary.dLightVal;
	const bool pitchBlack = dLightVal >= 14.95f && glow == nullptr;
	if (pitchBlack && !outlined && inArt && !suppressShadow2 && BlockAllOpaque(img, p, x, y, n)) {
		FillBlock(dst, outW, n, 0xFF000000U);
		return true;
	}
	// the floor model and the wall model, for a pixel whose normal faces up (nz > 0.85) or not
	const LightModel &floorModel = isFloorBlock ? primary : other;
	const LightModel &wallModel = isFloorBlock ? other : primary;
	const float ambR = primary.ambR, ambG = primary.ambG, ambB = primary.ambB;
	const BlockLight *blkLights = primary.lights;
	const int blkCount = primary.count;
	const bool anyShadow = primary.anyShadow || (mixed && other.anyShadow);

	// Fast path for daylight exterior pixels (mode == 2) where no dynamic light actually contributes:
	// fall back cleanly to the fast HD Sample() path (avoids 16x normal decode + tone-map on outer brazier/yard pixels).
	if (daylightAdditive && blkCount == 0 && (!mixed || other.count == 0)) {
		if (daylightUnlit != nullptr) *daylightUnlit = true;
		return false;
	}

	// Fast path for images without normal maps OR ambient-only blocks (blkCount == 0): compute irradiance ONCE per 1x PalSurface pixel!
	const bool flatLit = !hasNormal || (blkCount == 0 && !mixed);
	float flatGainR = ambR, flatGainG = ambG, flatGainB = ambB;
	float flatAddR = 0.0f, flatAddG = 0.0f, flatAddB = 0.0f;
	if (!hasNormal && !pitchBlack && blkCount > 0) {
		float diffR = ambR, diffG = ambG, diffB = ambB;
		float specR = 0.0f, specG = 0.0f, specB = 0.0f;
		const ColorSpaceLuts::RoughnessEntry &re = luts.roughLut[repRoughByte];
		const float wWrap = img.figure ? re.wWrapFig : re.wWrap0;
		const float invWrap = img.figure ? re.invWrapFig : re.invWrap0;
		const int csx2 = x * ShadowScale;
		const int csy2 = y * ShadowScale;
		const bool cShadowValid = anyShadow && isFloorBlock && csx2 >= 0 && csx2 < ShadowW && csy2 >= 0 && csy2 < ShadowH;
		const size_t cShadowIdx = cShadowValid ? static_cast<size_t>(csy2) * ShadowW + csx2 : 0;

		for (int k = 0; k < blkCount; ++k) {
			const BlockLight &bl = blkLights[k];
			float vSprite = 1.0f;
			if (cShadowValid && bl.shadowLayer >= 0)
				vSprite = ShadowLayers[bl.shadowLayer].map[cShadowIdx] * (1.0f / 255.0f);
			const float ndotlRaw = repNrm.nx * bl.lx + repNrm.ny * bl.ly + repNrm.nz * bl.lz;
			const float ndotlDiff = std::clamp((ndotlRaw + wWrap) * invWrap, 0.0f, 1.0f) * vSprite;
			diffR += ndotlDiff * bl.wr;
			diffG += ndotlDiff * bl.wg;
			diffB += ndotlDiff * bl.wb;
			if (ndotlRaw > 0.0f && re.kSpec > 0.02f) {
				const float ndoth = repNrm.nx * bl.hx + repNrm.ny * bl.hy + repNrm.nz * bl.hz;
				if (ndoth > 0.15f) {
					const float tSmooth = std::clamp(ndotlRaw * (1.0f / 0.15f), 0.0f, 1.0f);
					const float smooth = tSmooth * tSmooth * (3.0f - 2.0f * tSmooth);
					const float spec = re.kSpec * FastSpecPow(ndoth, re.specPow) * smooth * vSprite;
					specR += spec * bl.wr;
					specG += spec * bl.wg;
					specB += spec * bl.wb;
				}
			}
		}
		flatGainR = diffR + re.metalMix * specR;
		flatGainG = diffG + re.metalMix * specG;
		flatGainB = diffB + re.metalMix * specB;
		flatAddR = re.diel * specR;
		flatAddG = re.diel * specG;
		flatAddB = re.diel * specB;
	}

	const bool hasFloor = floorFactor > 0.0f;
	const bool hasFade = FrameFadeFactor < 0.999f;
	const bool isFloorProv = p.floor != 0;
	const bool isTileImg = img.isTile;
	const bool isFigureImg = img.figure;
	const bool fastShadowCoords = (n == 4 && ShadowScale == 2);

#if defined(__SSE2__)
	// 4-wide SSE2 fast path for Scale == 4 (handles 95%+ of dungeon world pixels: 4 HD subpixels per row in lockstep)
	if (inArt && !outlined && !suppressShadow2 && !pitchBlack && exactScale && n == 4 && !hasFloor && !hasFade) {
		const int u0 = sx * 4;
		const int v0 = sy * 4;
		const __m128 vZero = _mm_setzero_ps();
		const __m128 vOne = _mm_set1_ps(1.0f);
		const __m128 v022 = _mm_set1_ps(0.22f);
		const __m128 v4095 = _mm_set1_ps(4095.0f);
		const __m128 vGainR = _mm_set1_ps(flatGainR);
		const __m128 vGainG = _mm_set1_ps(flatGainG);
		const __m128 vGainB = _mm_set1_ps(flatGainB);
		const __m128 vAddR = _mm_set1_ps(flatAddR);
		const __m128 vAddG = _mm_set1_ps(flatAddG);
		const __m128 vAddB = _mm_set1_ps(flatAddB);

		auto store4ToneMapped = [&](__m128 vCr, __m128 vCg, __m128 vCb, uint32_t *outPtr) {
			const __m128 vPeak = _mm_max_ps(vCr, _mm_max_ps(vCg, vCb));
			const __m128 vTm = daylightAdditive
			    ? _mm_div_ps(v4095, _mm_add_ps(vOne, _mm_mul_ps(_mm_set1_ps(0.65f), _mm_max_ps(vZero, _mm_sub_ps(vPeak, vOne)))))
			    : _mm_div_ps(v4095, _mm_add_ps(vOne, _mm_mul_ps(v022, vPeak)));
			const __m128i vRi = _mm_cvtps_epi32(_mm_min_ps(v4095, _mm_max_ps(vZero, _mm_mul_ps(vCr, vTm))));
			const __m128i vGi = _mm_cvtps_epi32(_mm_min_ps(v4095, _mm_max_ps(vZero, _mm_mul_ps(vCg, vTm))));
			const __m128i vBi = _mm_cvtps_epi32(_mm_min_ps(v4095, _mm_max_ps(vZero, _mm_mul_ps(vCb, vTm))));
			alignas(16) int32_t ri[4], gi[4], bi[4];
			_mm_store_si128(reinterpret_cast<__m128i *>(ri), vRi);
			_mm_store_si128(reinterpret_cast<__m128i *>(gi), vGi);
			_mm_store_si128(reinterpret_cast<__m128i *>(bi), vBi);
			outPtr[0] = 0xFF000000U | (static_cast<uint32_t>(luts.linToSrgb[ri[0]]) << 16) | (static_cast<uint32_t>(luts.linToSrgb[gi[0]]) << 8) | luts.linToSrgb[bi[0]];
			outPtr[1] = 0xFF000000U | (static_cast<uint32_t>(luts.linToSrgb[ri[1]]) << 16) | (static_cast<uint32_t>(luts.linToSrgb[gi[1]]) << 8) | luts.linToSrgb[bi[1]];
			outPtr[2] = 0xFF000000U | (static_cast<uint32_t>(luts.linToSrgb[ri[2]]) << 16) | (static_cast<uint32_t>(luts.linToSrgb[gi[2]]) << 8) | luts.linToSrgb[bi[2]];
			outPtr[3] = 0xFF000000U | (static_cast<uint32_t>(luts.linToSrgb[ri[3]]) << 16) | (static_cast<uint32_t>(luts.linToSrgb[gi[3]]) << 8) | luts.linToSrgb[bi[3]];
		};

		const int sx2_0 = (x << 1);
		const int sx2_1 = sx2_0 + 1;
		const bool sx2InBounds = anyShadow && sx2_0 >= 0 && sx2_1 < ShadowW;
		const __m128 v070 = _mm_set1_ps(0.70f);
		const __m128 v085 = _mm_set1_ps(0.85f);
		const __m128 v015 = _mm_set1_ps(0.15f);
		const __m128 vInv015 = _mm_set1_ps(1.0f / 0.15f);
		const __m128 vThree = _mm_set1_ps(3.0f);
		const __m128 vTwo = _mm_set1_ps(2.0f);

		bool handledAll = true;
		for (int j = 0; j < 4; ++j) {
			const int v = v0 + j;
			uint32_t s0, s1, s2, s3;
			if (indexed) {
				const uint8_t *indices = Row8(img, v) + u0;
				s0 = colours[indices[0]];
				s1 = colours[indices[1]];
				s2 = colours[indices[2]];
				s3 = colours[indices[3]];
			} else {
				const uint32_t *row = Row32(img, v) + u0;
				s0 = row[0];
				s1 = row[1];
				s2 = row[2];
				s3 = row[3];
			}
			if ((s0 & s1 & s2 & s3) < 0xFF000000U) {
				handledAll = false;
				break;
			}
			uint32_t *out = dst + static_cast<size_t>(j) * outW;
			const __m128 vAr = _mm_set_ps(luts.srgbToLin[(s3 >> 16) & 0xFF], luts.srgbToLin[(s2 >> 16) & 0xFF], luts.srgbToLin[(s1 >> 16) & 0xFF], luts.srgbToLin[(s0 >> 16) & 0xFF]);
			const __m128 vAg = _mm_set_ps(luts.srgbToLin[(s3 >> 8) & 0xFF], luts.srgbToLin[(s2 >> 8) & 0xFF], luts.srgbToLin[(s1 >> 8) & 0xFF], luts.srgbToLin[(s0 >> 8) & 0xFF]);
			const __m128 vAb = _mm_set_ps(luts.srgbToLin[s3 & 0xFF], luts.srgbToLin[s2 & 0xFF], luts.srgbToLin[s1 & 0xFF], luts.srgbToLin[s0 & 0xFF]);

			if (flatLit) {
				store4ToneMapped(
				    _mm_add_ps(_mm_mul_ps(vAr, vGainR), vAddR),
				    _mm_add_ps(_mm_mul_ps(vAg, vGainG), vAddG),
				    _mm_add_ps(_mm_mul_ps(vAb, vGainB), vAddB),
				    out);
				continue;
			}

			const uint8_t *nrmRow = RowNormal(img, v);
			if (nrmRow == nullptr) {
				handledAll = false;
				break;
			}
			const uint8_t *rn = nrmRow + u0 * 3;
			if (((rn[0] | rn[1]) == 0) || ((rn[3] | rn[4]) == 0) || ((rn[6] | rn[7]) == 0) || ((rn[9] | rn[10]) == 0)) {
				handledAll = false;
				break;
			}
			__m128 vNx = _mm_set_ps(luts.normalComp[rn[9]], luts.normalComp[rn[6]], luts.normalComp[rn[3]], luts.normalComp[rn[0]]);
			__m128 vNy = _mm_set_ps(luts.normalComp[rn[10]], luts.normalComp[rn[7]], luts.normalComp[rn[4]], luts.normalComp[rn[1]]);
			__m128 vXy2 = _mm_add_ps(_mm_mul_ps(vNx, vNx), _mm_mul_ps(vNy, vNy));
			if (_mm_movemask_ps(_mm_cmpgt_ps(vXy2, vOne)) != 0) {
				const __m128 vOver = _mm_cmpgt_ps(vXy2, vOne);
				const __m128 vInv = _mm_div_ps(vOne, _mm_sqrt_ps(_mm_max_ps(vXy2, vOne)));
				vNx = _mm_or_ps(_mm_and_ps(vOver, _mm_mul_ps(vNx, vInv)), _mm_andnot_ps(vOver, vNx));
				vNy = _mm_or_ps(_mm_and_ps(vOver, _mm_mul_ps(vNy, vInv)), _mm_andnot_ps(vOver, vNy));
				vXy2 = _mm_min_ps(vXy2, vOne);
			}
			__m128 vNz = _mm_sqrt_ps(_mm_max_ps(vZero, _mm_sub_ps(vOne, vXy2)));
			if (isFloorProv && _mm_movemask_ps(_mm_cmplt_ps(vNz, v070)) != 0) {
				const __m128 vLow = _mm_cmplt_ps(vNz, v070);
				const __m128 vNx2 = _mm_mul_ps(vNx, v022);
				const __m128 vNy2 = _mm_mul_ps(vNy, v022);
				const __m128 vNz2 = _mm_sqrt_ps(_mm_max_ps(vZero, _mm_sub_ps(vOne, _mm_add_ps(_mm_mul_ps(vNx2, vNx2), _mm_mul_ps(vNy2, vNy2)))));
				vNx = _mm_or_ps(_mm_and_ps(vLow, vNx2), _mm_andnot_ps(vLow, vNx));
				vNy = _mm_or_ps(_mm_and_ps(vLow, vNy2), _mm_andnot_ps(vLow, vNy));
				vNz = _mm_or_ps(_mm_and_ps(vLow, vNz2), _mm_andnot_ps(vLow, vNz));
			}

			const ColorSpaceLuts::RoughnessEntry &re0 = luts.roughLut[rn[2]];
			const ColorSpaceLuts::RoughnessEntry &re1 = luts.roughLut[rn[5]];
			const ColorSpaceLuts::RoughnessEntry &re2 = luts.roughLut[rn[8]];
			const ColorSpaceLuts::RoughnessEntry &re3 = luts.roughLut[rn[11]];
			const __m128 vWWrap = isFigureImg ? _mm_set_ps(re3.wWrapFig, re2.wWrapFig, re1.wWrapFig, re0.wWrapFig)
			                                  : _mm_set_ps(re3.wWrap0, re2.wWrap0, re1.wWrap0, re0.wWrap0);
			const __m128 vInvWrap = isFigureImg ? _mm_set_ps(re3.invWrapFig, re2.invWrapFig, re1.invWrapFig, re0.invWrapFig)
			                                    : _mm_set_ps(re3.invWrap0, re2.invWrap0, re1.invWrap0, re0.invWrap0);

			const int sy2 = anyShadow ? ((y << 1) + (j >> 1)) : 0;
			const bool rowShadowValid = sx2InBounds && sy2 >= 0 && sy2 < ShadowH;
			const size_t rowShadowOff = rowShadowValid ? static_cast<size_t>(sy2) * ShadowW + sx2_0 : 0;
			const __m128 vAllLanes = _mm_cmpeq_ps(vZero, vZero);
			const __m128 vUpLanes = _mm_cmpgt_ps(vNz, v085); // (the HD pixels whose normal faces up: the floor model's, in a mixed block)
			const bool matte = rn[2] >= 216 && rn[5] >= 216 && rn[8] >= 216 && rn[11] >= 216;
			// the four pixels' linear colour lit by the light model ``m`` (``floorLit``: the floor model, which sprite shadows fall on)
			const auto shade4 = [&](const LightModel &m, bool floorLit, __m128 &oR, __m128 &oG, __m128 &oB) HD_INLINE_LAMBDA {
				const __m128 vFloorMask = floorLit ? vAllLanes : (isTileImg ? vUpLanes : vZero);
				__m128 vDiffR = _mm_set1_ps(m.ambR);
				__m128 vDiffG = _mm_set1_ps(m.ambG);
				__m128 vDiffB = _mm_set1_ps(m.ambB);
				if (matte) {
					// Fast matte SSE2 path (stone floors, walls, dirt, wood)
					for (int k = 0; k < m.count; ++k) {
						const BlockLight &bl = m.lights[k];
						const __m128 vNdotl = _mm_add_ps(_mm_add_ps(_mm_mul_ps(vNx, _mm_set1_ps(bl.lx)), _mm_mul_ps(vNy, _mm_set1_ps(bl.ly))), _mm_mul_ps(vNz, _mm_set1_ps(bl.lz)));
						__m128 vDiff = _mm_min_ps(vOne, _mm_max_ps(vZero, _mm_mul_ps(_mm_add_ps(vNdotl, vWWrap), vInvWrap)));
						if (rowShadowValid && bl.shadowLayer >= 0) {
							const uint8_t *sp = &ShadowLayers[bl.shadowLayer].map[rowShadowOff];
							const float vs0 = sp[0] * (1.0f / 255.0f);
							const float vs1 = sp[1] * (1.0f / 255.0f);
							const __m128 vS = _mm_set_ps(vs1, vs1, vs0, vs0);
							const __m128 vSprite = _mm_or_ps(_mm_and_ps(vFloorMask, vS), _mm_andnot_ps(vFloorMask, vOne));
							vDiff = _mm_mul_ps(vDiff, vSprite);
						}
						vDiffR = _mm_add_ps(vDiffR, _mm_mul_ps(vDiff, _mm_set1_ps(bl.wr)));
						vDiffG = _mm_add_ps(vDiffG, _mm_mul_ps(vDiff, _mm_set1_ps(bl.wg)));
						vDiffB = _mm_add_ps(vDiffB, _mm_mul_ps(vDiff, _mm_set1_ps(bl.wb)));
					}
					oR = _mm_mul_ps(vAr, vDiffR);
					oG = _mm_mul_ps(vAg, vDiffG);
					oB = _mm_mul_ps(vAb, vDiffB);
					return;
				}
				// Full SSE2 diffuse + specular path (metal armor, weapons, glossy surfaces)
				const __m128 vSpecPow = _mm_set_ps(re3.specPow, re2.specPow, re1.specPow, re0.specPow);
				const __m128 vKSpec = _mm_set_ps(re3.kSpec, re2.kSpec, re1.kSpec, re0.kSpec);
				const __m128 vMetal = _mm_set_ps(re3.metalMix, re2.metalMix, re1.metalMix, re0.metalMix);
				const __m128 vDiel = _mm_set_ps(re3.diel, re2.diel, re1.diel, re0.diel);
				__m128 vSpecR = vZero;
				__m128 vSpecG = vZero;
				__m128 vSpecB = vZero;
				for (int k = 0; k < m.count; ++k) {
					const BlockLight &bl = m.lights[k];
					const __m128 vNdotl = _mm_add_ps(_mm_add_ps(_mm_mul_ps(vNx, _mm_set1_ps(bl.lx)), _mm_mul_ps(vNy, _mm_set1_ps(bl.ly))), _mm_mul_ps(vNz, _mm_set1_ps(bl.lz)));
					__m128 vSprite = vOne;
					if (rowShadowValid && bl.shadowLayer >= 0) {
						const uint8_t *sp = &ShadowLayers[bl.shadowLayer].map[rowShadowOff];
						const float vs0 = sp[0] * (1.0f / 255.0f);
						const float vs1 = sp[1] * (1.0f / 255.0f);
						const __m128 vS = _mm_set_ps(vs1, vs1, vs0, vs0);
						vSprite = _mm_or_ps(_mm_and_ps(vFloorMask, vS), _mm_andnot_ps(vFloorMask, vOne));
					}
					const __m128 vDiff = _mm_mul_ps(_mm_min_ps(vOne, _mm_max_ps(vZero, _mm_mul_ps(_mm_add_ps(vNdotl, vWWrap), vInvWrap))), vSprite);
					const __m128 vWr = _mm_set1_ps(bl.wr);
					const __m128 vWg = _mm_set1_ps(bl.wg);
					const __m128 vWb = _mm_set1_ps(bl.wb);
					vDiffR = _mm_add_ps(vDiffR, _mm_mul_ps(vDiff, vWr));
					vDiffG = _mm_add_ps(vDiffG, _mm_mul_ps(vDiff, vWg));
					vDiffB = _mm_add_ps(vDiffB, _mm_mul_ps(vDiff, vWb));

					const __m128 vNdotH = _mm_add_ps(_mm_add_ps(_mm_mul_ps(vNx, _mm_set1_ps(bl.hx)), _mm_mul_ps(vNy, _mm_set1_ps(bl.hy))), _mm_mul_ps(vNz, _mm_set1_ps(bl.hz)));
					const __m128 vSpecMask = _mm_and_ps(_mm_cmpgt_ps(vNdotl, vZero), _mm_cmpgt_ps(vNdotH, v015));
					if (_mm_movemask_ps(vSpecMask) != 0) {
						const __m128 vTSm = _mm_min_ps(vOne, _mm_max_ps(vZero, _mm_mul_ps(vNdotl, vInv015)));
						const __m128 vSmooth = _mm_mul_ps(_mm_mul_ps(vTSm, vTSm), _mm_sub_ps(vThree, _mm_mul_ps(vTwo, vTSm)));
						const __m128 vPow = _mm_div_ps(vNdotH, _mm_add_ps(_mm_sub_ps(vSpecPow, _mm_mul_ps(vSpecPow, vNdotH)), vNdotH));
						const __m128 vSpec = _mm_and_ps(vSpecMask, _mm_mul_ps(_mm_mul_ps(_mm_mul_ps(vKSpec, vPow), vSmooth), vSprite));
						vSpecR = _mm_add_ps(vSpecR, _mm_mul_ps(vSpec, vWr));
						vSpecG = _mm_add_ps(vSpecG, _mm_mul_ps(vSpec, vWg));
						vSpecB = _mm_add_ps(vSpecB, _mm_mul_ps(vSpec, vWb));
					}
				}
				oR = _mm_add_ps(_mm_mul_ps(vAr, _mm_add_ps(vDiffR, _mm_mul_ps(vMetal, vSpecR))), _mm_mul_ps(vDiel, vSpecR));
				oG = _mm_add_ps(_mm_mul_ps(vAg, _mm_add_ps(vDiffG, _mm_mul_ps(vMetal, vSpecG))), _mm_mul_ps(vDiel, vSpecG));
				oB = _mm_add_ps(_mm_mul_ps(vAb, _mm_add_ps(vDiffB, _mm_mul_ps(vMetal, vSpecB))), _mm_mul_ps(vDiel, vSpecB));
			};
			__m128 vCr, vCg, vCb;
			shade4(primary, isFloorBlock, vCr, vCg, vCb);
			if (mixed) {
				__m128 vOr, vOg, vOb;
				shade4(other, !isFloorBlock, vOr, vOg, vOb);
				// each lane by both models in its share (upShare: the floor model's)
				const __m128 vUp = _mm_loadu_ps(&upShare[j * 4]);
				const __m128 vGround = _mm_loadu_ps(&onGround[j * 4]);
				// wall + share * (floor - wall), off the diamond only what the floor adds (see groundState)
				const auto mixChannel = [&](__m128 vPrim, __m128 vOth) HD_INLINE_LAMBDA {
					const __m128 vFloor = isFloorBlock ? vPrim : vOth;
					const __m128 vWall = isFloorBlock ? vOth : vPrim;
					const __m128 vD = _mm_sub_ps(vFloor, vWall);
					const __m128 vDPos = _mm_max_ps(vD, vZero);
					const __m128 vDUsed = _mm_add_ps(vDPos, _mm_mul_ps(vGround, _mm_sub_ps(vD, vDPos)));
					return _mm_add_ps(vWall, _mm_mul_ps(vUp, vDUsed));
				};
				vCr = mixChannel(vCr, vOr);
				vCg = mixChannel(vCg, vOg);
				vCb = mixChannel(vCb, vOb);
			}
			store4ToneMapped(vCr, vCg, vCb, out);
		}
		if (handledAll) return true;
	}
#endif

	for (int j = 0; j < n; ++j) {
		const int v = inArt ? (exactScale ? (sy * n + j) : std::min(img.h - 1, (sy * n + j) * img.h / (img.loH * n))) : 0;
		const uint32_t *row = inArt && !indexed ? Row32(img, v) : nullptr;
		const uint8_t *indices = inArt && indexed ? Row8(img, v) : nullptr;
		const uint8_t *nrmRow = inArt && !flatLit ? RowNormal(img, v) : nullptr;
		const int ov = outlined ? (sy < 0 ? j : sy >= img.loH ? img.h + n + j
		                                                      : n + v)
		                        : 0;
		const uint8_t *outRow = outlined ? &img.outlineAlpha[static_cast<size_t>(ov) * ow] : nullptr;
		uint32_t *out = dst + static_cast<size_t>(j) * outW;
		const int sy2 = anyShadow ? (fastShadowCoords ? ((y << 1) + (j >> 1)) : static_cast<int>((static_cast<float>(y) + (static_cast<float>(j) + 0.5f) * invN) * ShadowScale)) : 0;
		const bool sy2Valid = anyShadow && sy2 >= 0 && sy2 < ShadowH;
		const size_t sy2Row = sy2Valid ? static_cast<size_t>(sy2) * ShadowW : 0;

		for (int i = 0; i < n; ++i) {
			uint32_t a = 0, r = 0, g = 0, b = 0;
			bool isShadow = false;
			if (inArt) {
				const int u = us[i];
				const uint32_t s = indexed ? colours[indices[u]] : row[u];
				a = s >> 24;
				if (suppressShadow2 && a < 180) a = 0;
				isShadow = outlined && skipShadow && a > 0 && (s & 0x00FFFFFFU) == 0;
				if (a > 0 && !isShadow && !pitchBlack) {
					const uint8_t artR = static_cast<uint8_t>((s >> 16) & 0xFF);
					const uint8_t artG = static_cast<uint8_t>((s >> 8) & 0xFF);
					const uint8_t artB = static_cast<uint8_t>(s & 0xFF);
					const float ar = luts.srgbToLin[artR];
					const float ag = luts.srgbToLin[artG];
					const float ab = luts.srgbToLin[artB];
					float cr, cg, cb;
					if (flatLit) {
						cr = ar * flatGainR + flatAddR;
						cg = ag * flatGainG + flatAddG;
						cb = ab * flatGainB + flatAddB;
					} else {
						DecodedNormal nrm = repNrm;
						uint8_t roughByte = repRoughByte;
						if (nrmRow != nullptr) {
							const uint8_t *rn = &nrmRow[u * 3];
							if (rn[0] != 0 || rn[1] != 0) {
								nrm = DecodeNormalFast(rn[0], rn[1], rn[2], luts);
								roughByte = rn[2];
							}
						}
						if (isFloorProv && nrm.nz < 0.70f) {
							// Pillar/arch floor-triangle skirt (LeftTriangle/RightTriangle) is geometrically flat floor (z=0);
							// re-project any mis-baked vertical wall normal back onto the horizontal floor hemisphere
							nrm.nx *= 0.22f;
							nrm.ny *= 0.22f;
							const float xy2 = nrm.nx * nrm.nx + nrm.ny * nrm.ny;
							nrm.nz = luts.sqrtOneMinus[static_cast<int>(std::min(xy2, 1.0f) * 1024.0f + 0.5f)];
						}

						const ColorSpaceLuts::RoughnessEntry &re = luts.roughLut[roughByte];
						const float wWrap = isFigureImg ? re.wWrapFig : re.wWrap0;
						const float invWrap = isFigureImg ? re.invWrapFig : re.invWrap0;
						const bool s2Valid = sy2Valid && (isFloorBlock || (isTileImg && nrm.nz > 0.85f));
						const int sx2 = s2Valid ? (fastShadowCoords ? ((x << 1) + (i >> 1)) : static_cast<int>((static_cast<float>(x) + (static_cast<float>(i) + 0.5f) * invN) * ShadowScale)) : 0;
						const bool pxShadowValid = s2Valid && sx2 >= 0 && sx2 < ShadowW;
						const size_t pxShadowIdx = pxShadowValid ? sy2Row + sx2 : 0;

						// lit by the light model ``lm`` (a mixed block: each pixel by the model its own normal says, see below)
						const auto shadePx = [&](const LightModel &lm, float &cr, float &cg, float &cb) HD_INLINE_LAMBDA {
							float diffR = lm.ambR;
							float diffG = lm.ambG;
							float diffB = lm.ambB;
							if (re.kSpec <= 0.02f) {
								// Fast matte path (most stone floors, walls, dirt, wood): skip specular entirely
								for (int k = 0; k < lm.count; ++k) {
									const BlockLight &bl = lm.lights[k];
									float vSprite = 1.0f;
									if (pxShadowValid && bl.shadowLayer >= 0)
										vSprite = ShadowLayers[bl.shadowLayer].map[pxShadowIdx] * (1.0f / 255.0f);
									const float ndotlRaw = nrm.nx * bl.lx + nrm.ny * bl.ly + nrm.nz * bl.lz;
									const float ndotlDiff = std::clamp((ndotlRaw + wWrap) * invWrap, 0.0f, 1.0f) * vSprite;
									diffR += ndotlDiff * bl.wr;
									diffG += ndotlDiff * bl.wg;
									diffB += ndotlDiff * bl.wb;
								}
								cr = ar * diffR;
								cg = ag * diffG;
								cb = ab * diffB;
							} else {
								float specR = 0.0f;
								float specG = 0.0f;
								float specB = 0.0f;
								for (int k = 0; k < lm.count; ++k) {
									const BlockLight &bl = lm.lights[k];
									float vSprite = 1.0f;
									if (pxShadowValid && bl.shadowLayer >= 0)
										vSprite = ShadowLayers[bl.shadowLayer].map[pxShadowIdx] * (1.0f / 255.0f);
									const float ndotlRaw = nrm.nx * bl.lx + nrm.ny * bl.ly + nrm.nz * bl.lz;
									const float ndotlDiff = std::clamp((ndotlRaw + wWrap) * invWrap, 0.0f, 1.0f) * vSprite;
									diffR += ndotlDiff * bl.wr;
									diffG += ndotlDiff * bl.wg;
									diffB += ndotlDiff * bl.wb;
									if (ndotlRaw > 0.0f) {
										const float ndoth = nrm.nx * bl.hx + nrm.ny * bl.hy + nrm.nz * bl.hz;
										if (ndoth > 0.15f) {
											const float tSmooth = std::clamp(ndotlRaw * (1.0f / 0.15f), 0.0f, 1.0f);
											const float smooth = tSmooth * tSmooth * (3.0f - 2.0f * tSmooth);
											const float spec = re.kSpec * FastSpecPow(ndoth, re.specPow) * smooth * vSprite;
											specR += spec * bl.wr;
											specG += spec * bl.wg;
											specB += spec * bl.wb;
										}
									}
								}
								cr = ar * (diffR + re.metalMix * specR) + re.diel * specR;
								cg = ag * (diffG + re.metalMix * specG) + re.diel * specG;
								cb = ab * (diffB + re.metalMix * specB) + re.diel * specB;
							}
						};
						if (!mixed) {
							shadePx(primary, cr, cg, cb);
						} else {
							const float up = upShare[j * n + i]; // (the floor model's share)
							const float ground = onGround[j * n + i];
							if (up >= 1.0f && ground >= 1.0f) {
								shadePx(floorModel, cr, cg, cb);
							} else if (up <= 0.0f) {
								shadePx(wallModel, cr, cg, cb);
							} else {
								// wall + share * (floor - wall), off the diamond only what the floor adds (see groundState)
								float fr, fg, fb;
								shadePx(floorModel, fr, fg, fb);
								shadePx(wallModel, cr, cg, cb);
								const auto add = [&](float f, float w) { const float d = f - w, dp = std::max(d, 0.0f); return w + up * (dp + ground * (d - dp)); };
								cr = add(fr, cr);
								cg = add(fg, cg);
								cb = add(fb, cb);
							}
						}
					}

					const float peak = std::max({ cr, cg, cb });
					const float tm = daylightAdditive
					    ? 4095.0f / (1.0f + 0.65f * std::max(0.0f, peak - 1.0f))
					    : 4095.0f / (1.0f + 0.22f * peak);
					r = luts.linToSrgb[std::clamp(static_cast<int>(cr * tm + 0.5f), 0, 4095)];
					g = luts.linToSrgb[std::clamp(static_cast<int>(cg * tm + 0.5f), 0, 4095)];
					b = luts.linToSrgb[std::clamp(static_cast<int>(cb * tm + 0.5f), 0, 4095)];
					if (hasFloor) ApplyFloor(floorFactor, artR, artG, artB, r, g, b);
					if (hasFade) {
						r = static_cast<uint32_t>(r * FrameFadeFactor);
						g = static_cast<uint32_t>(g * FrameFadeFactor);
						b = static_cast<uint32_t>(b * FrameFadeFactor);
					}
				}
			}
			if (a < 255 || isShadow) {
				uint32_t br = c.r, bg = c.g, bb = c.b;
				if (isShadow) {
					br = bg = bb = 0;
				} else if (under != nullptr) {
					const uint32_t uPx = under[j * n + i];
					br = (uPx >> 16) & 0xFF;
					bg = (uPx >> 8) & 0xFF;
					bb = uPx & 0xFF;
				}
				if (outlined) {
					const int ou = sx < 0 ? i : sx >= img.loW ? img.w + n + i
					                                          : n + us[i];
					const uint32_t outA = outRow[ou];
					const uint32_t fgA = isShadow ? 0 : a;
					const uint32_t outW2 = Div255Round((255 - fgA) * outA);
					const uint32_t bgW = Div255Round((255 - fgA) * (255 - outA));
					r = Div255Round(r * fgA + oc.r * outW2 + br * bgW);
					g = Div255Round(g * fgA + oc.g * outW2 + bg * bgW);
					b = Div255Round(b * fgA + oc.b * outW2 + bb * bgW);
				} else {
					const uint32_t ia = 255 - a;
					r = Div255(r * a + br * ia);
					g = Div255(g * a + bg * ia);
					b = Div255(b * a + bb * ia);
				}
			}
			out[i] = 0xFF000000U | (r << 16) | (g << 8) | b;
		}
	}
	return true;
}

bool ShouldDynamicLight(const HdImage &img, const PixelProvenance &p, int x, int y, uint8_t index)
{
	if (!DynamicLightingActive || !img.world) return false;
	if (x < Src.viewX0 || x >= Src.viewX1 || y < Src.viewY0 || y >= Src.viewY1) return false;
	if (!RegionHasDarkInterior) {
		const int bx = std::clamp(x >> LightBinShift, 0, LightBinW - 1);
		const int by = std::clamp(y >> LightBinShift, 0, LightBinH - 1);
		if (LightBins[static_cast<size_t>(by) * LightBinW + bx].count == 0) return false;
	}
	if (IsCycled(p.source, index) && img.cycle.empty()) return false;                                        // (art with a cycle map: its cycling pixels are left out by CycleBlock)
	if (p.shade == ShadeDraw && Src.drawTrns != nullptr && Src.drawTrns->count(p.serial) != 0) return false; // runtime chromatic TRNs (Stone Curse, Infravision)
	return true;
}

/**
 * Whether the square the HD art of ``p`` at pixel (``x``, ``y``) stands on is one the dynamic lights light (SetDynamicLightRegion): a pillar's
 * own square (its floor diamond's centre, 16 rows above its bottom), a floor pixel's own, a sprite's the square its draw stands on (its foot
 * row ``footRow``, below its middle). Without a region, every square; with one, what the game drew unlit other than a figure (a fire's
 * flames) is never lit.
 */
struct RegionCache {
	uint32_t serial = 0;
	uint8_t mode = 0;
	int footRow = 0;
};

uint8_t DynamicLightRegionMode(const HdImage &img, const PixelProvenance &p, int x, int y, FloorCache &fc, RegionCache &rc, int &outFootRow)
{
	const DynamicLightSnapshot &dl = *Src.dynLight;
	if (dl.regionGrid.empty()) {
		outFootRow = FootRowOf(img, p, fc);
		return 1;
	}
	if (p.shade == ShadeUnlit && !img.figure) return 0; // (a fire's flames, a missile: their own light; a hero drawn fully lit is lit)
	if (p.floor == 0 && p.serial != 0 && rc.serial == p.serial) {
		outFootRow = rc.footRow;
		return rc.mode;
	}
	float sx = static_cast<float>(x) + 0.5f;
	float sy = static_cast<float>(y) + 0.5f;
	int footRow = 0;
	if (p.floor == 0) {
		if (img.isTile) {
			sx = static_cast<float>(p.left + 32);
			sy = static_cast<float>(p.top + img.loH - 16);
			footRow = FootRowOf(img, p, fc);
		} else {
			footRow = FootRowOf(img, p, fc);
			sx = static_cast<float>(p.left) + static_cast<float>(img.loW) * 0.5f;
			sy = static_cast<float>(footRow);
		}
	}
	const float dx = sx - dl.camCx;
	const float dy = sy - dl.camCy;
	const int tx = static_cast<int>(std::floor(dl.camTx + dx * (1.0f / 64.0f) + dy * (1.0f / 32.0f)));
	const int ty = static_cast<int>(std::floor(dl.camTy - dx * (1.0f / 64.0f) + dy * (1.0f / 32.0f)));
	const uint8_t mode = (tx < 0 || ty < 0 || tx >= dl.regionW || ty >= dl.regionH)
	    ? 0
	    : dl.regionGrid[static_cast<size_t>(ty) * dl.regionW + tx];
	if (p.floor == 0 && p.serial != 0) {
		rc.serial = p.serial;
		rc.mode = mode;
		rc.footRow = footRow;
	}
	outFootRow = footRow;
	return mode;
}

/**
 * Art with a cycle map (HdImage::cycle, "cycle/<file>"): each opaque pixel of the block of (``x``, ``y``) at ``dst`` (``outW`` apart) the map
 * gives an index is graded on its own, by the colour the game would draw that index in there, live[the light table of the pixel's light
 * level][index] (palette cycling, as in the caves, moves live; Hell rotates its light tables). The art is drawn as the pixel looks at the
 * brightest of the animated colours, so the grade is the brightness of that live colour over the brightest animated reference colour (r + g
 * + b), on every channel alike: the art keeps its own hues (Hell's ramp is pure red), and its precision, however dark the index. So the art
 * cycles in its own shapes, not in the 1997 pixels' under it. It glows: the dynamic lights never light it, and the grade of its block's other
 * pixels stays theirs.
 */
void CycleBlock(const HdImage &img, const PixelProvenance &p, int x, int y, uint32_t *dst, int outW, const SDL_Color *live)
{
	if (img.cycle.empty() || !img.hasRef || live == nullptr) return;
	const int n = Scale;
	const int sx = x - p.left, sy = y - p.top;
	if (sx < 0 || sy < 0 || sx >= img.loW || sy >= img.loH || img.w != img.loW * n || img.h != img.loH * n) return;
	uint8_t level = p.shade == ShadeLevel ? p.light : 0;
	if (p.shade != ShadeLevel && Src.drawLevels != nullptr) {
		const auto found = Src.drawLevels->find(p.serial);
		if (found != Src.drawLevels->end()) level = found->second & 15;
	}
	const DynamicLightSnapshot *dl = Src.dynLight;
	const uint8_t *table = dl != nullptr && dl->haveLightTables ? &dl->lightTables[static_cast<size_t>(level) * 256] : nullptr;
	const uint8_t *ref = RefOf(img);
	int brightest = 0;
	for (int i = 1; i < 256; ++i) {
		if (Cycled[i]) brightest = std::max(brightest, ref[i * 3] + ref[i * 3 + 1] + ref[i * 3 + 2]);
	}
	for (int j = 0; j < n; ++j) {
		const int v = sy * n + j;
		const auto r = static_cast<unsigned>(v - img.storedTop);
		if (r >= static_cast<unsigned>(img.storedRows)) continue;
		const uint8_t *cycle = &img.cycle[static_cast<size_t>(r) * img.w + static_cast<size_t>(sx) * n];
		uint32_t *out = dst + static_cast<size_t>(j) * outW;
		for (int i = 0; i < n; ++i) {
			const uint8_t index = cycle[i];
			if (index == 0) continue;
			const uint32_t art = PixelAt(img, v, sx * n + i);
			if ((art >> 24) != 255) continue;
			const SDL_Color c = live[table != nullptr ? table[index] : index];
			const int bright = std::max({ brightest, ref[index * 3] + ref[index * 3 + 1] + ref[index * 3 + 2], 48 });
			const auto factor = static_cast<uint32_t>(((c.r + c.g + c.b) << 16) / bright);
			const uint32_t cr = std::min<uint32_t>(255, (((art >> 16) & 0xFF) * factor) >> 16);
			const uint32_t cg = std::min<uint32_t>(255, (((art >> 8) & 0xFF) * factor) >> 16);
			const uint32_t cb = std::min<uint32_t>(255, ((art & 0xFF) * factor) >> 16);
			out[i] = 0xFF000000U | (cr << 16) | (cg << 8) | cb;
		}
	}
}

/** The ``count`` pixels at ``block`` blended half with ``c``, ``times`` times over (a see-through box, Tint; per channel as BlendColors). */
void TintBlock(uint32_t *block, int count, SDL_Color c, int times)
{
	const uint32_t tint = (static_cast<uint32_t>(c.r) << 16) | (c.g << 8) | c.b;
	for (int i = 0; i < count; ++i) {
		uint32_t a = block[i] & 0xFFFFFFU;
		for (int k = 0; k < times; ++k)
			a = (a & tint) + (((a ^ tint) & 0xFEFEFEU) >> 1);
		block[i] = 0xFF000000U | a;
	}
}

/**
 * Edge smoothing between pillars. The layer picks the picture of each N x N block by the original pixel, so where two pillars meet the HD
 * art changes along the 1997 masks: a straight edge of the art (a wall cap against what is behind it, a table against the floor, a lintel
 * against the ground) is drawn as a staircase of N-pixel steps (8 x 4 for a 2:1 edge at scale 4, 16 x 8 in the Z zoom), as is the line
 * where a wall's see-through part starts (the 1997 see-through masks) and a pillar's edge against the black the game fills unlit squares
 * with. ComposeRows notes each pixel's owner (EdgeOwner: the pillar draw and whether it is its see-through part, or that black); afterwards
 * (EdgeBlockRows, EdgeWriteRows, a band of rows per compose thread) every block of an owner with another owner beside it is drawn again:
 * the owners of its 3 x 3 neighbourhood, smoothed with a Gaussian of one original pixel (EdgeTables), say how much of each HD pixel lies on
 * its own side of the smooth edge, and the pixel is blended with the other owner's colour there (its nearest block's nearest HD pixel).
 * Left alone: a block with another owner on two opposite sides (a feature one original pixel wide, a rope, a hanging sack: it would melt),
 * a straight edge (owners that change along rows only or columns only: a wall's vertical side, a piece's level top or bottom), two floor pieces (a floor's diamond borders are its texture, not an edge), two owners of about the same colour (a floor that continues
 * across), and anything that isn't a pillar (sprites, props and the panels keep their own edges). DEVILUTIONX_HD_EDGEAA=0 turns it off.
 */
constexpr uint32_t EdgeFloorBit = 1U << 30;
constexpr uint32_t EdgeVoid = 0xFFFFFFFFU;
std::vector<uint32_t> EdgeOwner; ///< per original pixel of the picture being composed (ComposeRows): 0 none, EdgeVoid, else a pillar draw
int EdgeOwnerW = 0;              ///< its width, 0 while edge smoothing is off for the picture
struct EdgeBlock {
	uint32_t at; ///< frame index of the block's top-left HD pixel
	uint32_t px[64];
};
std::vector<std::vector<EdgeBlock>> EdgeBlocks; ///< per compose thread: the blocks drawn again, written after every thread is done
struct EdgeTables {
	int n = 0;
	std::vector<float> own;       ///< [n * n][512]: the smoothed share of the block's owner at each HD pixel, by which of the 3 x 3 are its
	std::vector<uint8_t> nearest; ///< [n * n][256]: of the 8 neighbours (bit k), the one nearest each HD pixel (its index 0..8, 4 = none)
};
EdgeTables EdgeTab;

bool EdgeAAEnabled()
{
	static const bool on = [] { const char *e = std::getenv("DEVILUTIONX_HD_EDGEAA"); return e == nullptr || std::atoi(e) != 0; }();
	return on;
}

void PrepareEdgeTables(int n)
{
	if (EdgeTab.n == n) return;
	EdgeTab.n = n;
	EdgeTab.own.assign(static_cast<size_t>(n) * n * 512, 0.0f);
	EdgeTab.nearest.assign(static_cast<size_t>(n) * n * 256, 4);
	for (int j = 0; j < n; ++j) {
		for (int i = 0; i < n; ++i) {
			const float px = (i + 0.5f) / n - 0.5f, py = (j + 0.5f) / n - 0.5f;
			float wt[9], dist[9];
			float tot = 0;
			for (int k = 0; k < 9; ++k) {
				const float dx = px - (k % 3 - 1), dy = py - (k / 3 - 1);
				dist[k] = dx * dx + dy * dy;
				wt[k] = std::exp(-dist[k] / 2.0f); // (sigma: one original pixel)
				tot += wt[k];
			}
			const size_t at = static_cast<size_t>(j * n + i);
			for (int mask = 0; mask < 512; ++mask) {
				float own = 0;
				for (int k = 0; k < 9; ++k)
					if ((mask >> k) & 1) own += wt[k];
				EdgeTab.own[at * 512 + mask] = own / tot;
			}
			for (int mask = 0; mask < 256; ++mask) {
				float best = 1e9f;
				uint8_t pick = 4;
				for (int b = 0; b < 8; ++b) {
					if (((mask >> b) & 1) == 0) continue;
					const int k = b < 4 ? b : b + 1; // (bit b of the 8 neighbours, the centre 4 left out)
					if (dist[k] < best) {
						best = dist[k];
						pick = static_cast<uint8_t>(k);
					}
				}
				EdgeTab.nearest[at * 256 + mask] = pick;
			}
		}
	}
}

/** The owner ComposeRows notes for a pixel: its pillar draw (and see-through part and floor pass), the black of an unlit square, or none. */
inline uint32_t EdgeOwnerOf(const HdImage *img, const PixelProvenance *p, uint8_t index)
{
	if (img != nullptr) {
		if ((!img->isTile && !img->levelArt) || p->serial == 0) return 0;
		const uint32_t draw = ((p->serial << 1) | (p->blend != 0 ? 1U : 0U)) & (EdgeFloorBit - 1);
		return (draw != 0 ? draw : 2U) | (p->floor != 0 ? EdgeFloorBit : 0U);
	}
	return index == 0 && (p == nullptr || p->blend == 0) ? EdgeVoid : 0;
}

void EdgeBlockRows(const uint32_t *frame, int stride, int w, int h, int y0, int y1, std::vector<EdgeBlock> &out)
{
	const int n = EdgeTab.n;
	constexpr float Gate = 6.0f;   // mean luma (0..255) difference across the edge below which the two sides count as one surface
	constexpr float Width = 0.15f; // half the width of the soft edge, as a share of the smoothed owner weight (about one HD pixel each side)
	const uint32_t *own = EdgeOwner.data();
	const auto ownerAt = [&](int x, int y) -> uint32_t { return (x < 0 || y < 0 || x >= w || y >= h) ? 0 : own[static_cast<size_t>(y) * EdgeOwnerW + x]; };
	const auto luma = [](uint32_t c) -> int64_t { return 299 * ((c >> 16) & 0xFF) + 587 * ((c >> 8) & 0xFF) + 114 * (c & 0xFF); };
	for (int by = y0; by < y1; ++by) {
		const uint32_t *row = own + static_cast<size_t>(by) * EdgeOwnerW;
		for (int bx = 0; bx < w; ++bx) {
			const uint32_t a = row[bx];
			if (a == 0) continue;
			const uint32_t l = bx > 0 ? row[bx - 1] : 0, r = bx + 1 < w ? row[bx + 1] : 0;
			const uint32_t u = ownerAt(bx, by - 1), d = ownerAt(bx, by + 1);
			const bool dl = l != a && l != 0, dr = r != a && r != 0, du = u != a && u != 0, dd = d != a && d != 0;
			if (!(dl || dr || du || dd)) continue;
			if ((l != a && r != a) || (u != a && d != a)) continue; // one original pixel wide: kept as it is
			uint32_t nb[9];
			for (int k = 0; k < 9; ++k)
				nb[k] = ownerAt(bx + k % 3 - 1, by + k / 3 - 1);
			// the other owner: the one beside it most (sides count twice, corners once)
			uint32_t b = 0;
			int bestW = 0;
			for (int k = 0; k < 9; ++k) {
				const uint32_t o = nb[k];
				if (o == 0 || o == a) continue;
				int wsum = 0;
				for (int k2 = 0; k2 < 9; ++k2)
					if (nb[k2] == o) wsum += (k2 % 2 == 1) ? 2 : 1;
				if (wsum > bestW) {
					bestW = wsum;
					b = o;
				}
			}
			if (b == 0) continue;
			const bool floorPair = (a != EdgeVoid && (a & EdgeFloorBit) != 0) && (b != EdgeVoid && (b & EdgeFloorBit) != 0);
			int maskA = 0, maskB = 0;
			for (int k = 0; k < 9; ++k) {
				if (nb[k] == a) maskA |= 1 << k;
				if (k != 4 && nb[k] == b) maskB |= 1 << (k < 4 ? k : k - 1);
			}
			// a straight edge (the owners round it change along rows only, or columns only) is drawn as it is: only a staircase is smoothed
			const auto uniform = [&](int a0, int step) {
				const int bits = ((maskA >> a0) & 1) | (((maskA >> (a0 + step)) & 1) << 1) | (((maskA >> (a0 + 2 * step)) & 1) << 2);
				return bits == 0 || bits == 7;
			};
			if ((uniform(0, 1) && uniform(3, 1) && uniform(6, 1)) || (uniform(0, 3) && uniform(1, 3) && uniform(2, 3))) continue;
			// the two sides' colours: this block and the nearest side block of b
			const uint32_t *blk = frame + static_cast<size_t>(by) * n * stride + static_cast<size_t>(bx) * n;
			int side = -1;
			for (const int k : { 1, 3, 5, 7, 0, 2, 6, 8 })
				if (nb[k] == b) {
					side = k;
					break;
				}
			const uint32_t *oblk = frame + static_cast<size_t>(by + side / 3 - 1) * n * stride + static_cast<size_t>(bx + side % 3 - 1) * n;
			// how much the two differ where they meet: the HD pixels on either side of the shared edge (a side block), pixel by pixel, so a
			// change of texture counts as much as a change of brightness; a corner block: the two blocks' means
			int64_t diff = 0;
			if (side % 2 == 1) {
				const int dx = side % 3 - 1, dy = side / 3 - 1;
				for (int t = 0; t < n; ++t) {
					const int ai = dx < 0 ? 0 : dx > 0 ? n - 1
					                                   : t,
					          aj = dy < 0 ? 0 : dy > 0 ? n - 1
					                                   : t;
					const int bi = dx < 0 ? n - 1 : dx > 0 ? 0
					                                       : t,
					          bj = dy < 0 ? n - 1 : dy > 0 ? 0
					                                       : t;
					diff += std::abs(luma(blk[static_cast<size_t>(aj) * stride + ai]) - luma(oblk[static_cast<size_t>(bj) * stride + bi]));
				}
				diff *= n; // (as if over n x n pixels)
			} else {
				int64_t lumA = 0, lumB = 0;
				for (int j = 0; j < n; ++j)
					for (int i = 0; i < n; ++i) {
						lumA += luma(blk[static_cast<size_t>(j) * stride + i]);
						lumB += luma(oblk[static_cast<size_t>(j) * stride + i]);
					}
				diff = std::abs(lumA - lumB);
			}
			// (two floor pieces: their diamond borders are texture, kept unless what meets there is a real edge, a parapet's top against
			// the dark floor beside it: three times the gate)
			if (diff < static_cast<int64_t>((floorPair ? 3.0f : 1.0f) * Gate * 1000.0f) * n * n) continue;
			EdgeBlock eb;
			eb.at = static_cast<uint32_t>(blk - frame);
			bool changed = false;
			for (int j = 0; j < n; ++j) {
				for (int i = 0; i < n; ++i) {
					const size_t t = static_cast<size_t>(j * n + i);
					const uint32_t mine = blk[static_cast<size_t>(j) * stride + i];
					const float cov = std::clamp((EdgeTab.own[t * 512 + maskA] - 0.5f) / (2 * Width) + 0.5f, 0.0f, 1.0f);
					if (cov >= 1.0f) {
						eb.px[t] = mine;
						continue;
					}
					const int k = EdgeTab.nearest[t * 256 + maskB];
					const int sx = std::clamp(bx * n + i, (bx + k % 3 - 1) * n, (bx + k % 3 - 1) * n + n - 1);
					const int sy = std::clamp(by * n + j, (by + k / 3 - 1) * n, (by + k / 3 - 1) * n + n - 1);
					const uint32_t theirs = frame[static_cast<size_t>(sy) * stride + sx];
					const uint32_t c8 = static_cast<uint32_t>(cov * 256.0f + 0.5f);
					const auto mix = [&](int s) { return ((((mine >> s) & 0xFF) * c8 + ((theirs >> s) & 0xFF) * (256 - c8) + 128) >> 8) << s; };
					eb.px[t] = 0xFF000000U | mix(16) | mix(8) | mix(0);
					changed = true;
				}
			}
			if (changed) out.push_back(eb);
		}
	}
}

void EdgeWriteRows(uint32_t *frame, int stride, const std::vector<EdgeBlock> &blocks)
{
	const int n = EdgeTab.n;
	for (const EdgeBlock &eb : blocks)
		for (int j = 0; j < n; ++j)
			std::memcpy(frame + eb.at + static_cast<size_t>(j) * stride, eb.px + j * n, sizeof(uint32_t) * n);
}

void ComposeRows(SDL_Surface *pal, int y0, int y1, uint32_t *frameBuf, int frameStride, std::atomic<int> *nextRow = nullptr, int chunk = 0)
{
	const int w = pal->w;
	const int h = pal->h;
	const int n = Scale;
	const int outW = frameStride;
	const SDL_Color *live = pal->format->palette->colors;
	const auto *pixels = static_cast<const uint8_t *>(pal->pixels);
	const bool havePlane = Src.pitch == pal->pitch && Src.height == pal->h;
	const bool haveBehind = havePlane && Src.behind != nullptr;
	const bool haveBehind2 = haveBehind && Src.behind2 != nullptr;
	Grade scratch, behindScratch, behind2Scratch;
	GradeCache cache, behindCache, behind2Cache;
	FloorCache floorCache, behindFloorCache, behind2FloorCache;
	RegionCache regionCache, behindRegionCache, behind2RegionCache;
	OutlineCache outlineCache, behindOutlineCache, behind2OutlineCache;
	GradedPaletteCache palCache, behindPalCache, behind2PalCache;
	// SampleBlock with a graded palette (GradedPaletteCache) only for a grade that stays put for its draw or light level, not for GradeOf's
	// scratch, made anew for each pixel: its palette was rebuilt for nearly every block (perf-1201)
	ChannelLutCache channelLuts;
	const auto Sample = [&channelLuts](const HdImage &im, const PixelProvenance &pp, int px, int py, SDL_Color cc, const Grade *grade, uint32_t *d, int stride,
	                        const uint32_t *und, float floorFactor, const SDL_Color *lv, OutlineCache *oc, GradedPaletteCache *pc, const Grade *scratchGrade) {
		const bool stable = grade != scratchGrade;
		const uint8_t *lut = stable && grade != nullptr && im.idx.empty() ? channelLuts.For(grade, floorFactor) : nullptr;
		if (!SampleBlock(im, pp, px, py, cc, grade, d, stride, und, floorFactor, lv, oc, stable ? pc : nullptr, lut)) return false;
		CycleBlock(im, pp, px, py, d, stride, lv);
		return true;
	};
	const auto sampleOne = [&](const HdImage &im, const PixelProvenance &pr, const PixelProvenance *planePtr, const uint8_t *idxPtr,
	                           int x, int y, uint8_t idxByte, SDL_Color col, Grade &sc, GradeCache &gc, uint32_t *outPtr, int stride,
	                           const uint32_t *underPtr, FloorCache &fc, RegionCache &rc, OutlineCache &oc, GradedPaletteCache &pc) -> bool {
		if (ShouldDynamicLight(im, pr, x, y, idxByte)) {
			int footRow = 0;
			const uint8_t regionMode = DynamicLightRegionMode(im, pr, x, y, fc, rc, footRow);
			if (regionMode != 0) {
				if (pr.floor != 0) footRow = FootRowOf(im, pr, fc);
				bool daylightUnlit = false;
				if (SampleBlockDynamicLit(im, pr, x, y, col, outPtr, stride, underPtr, FloorFactorOf(pr, fc), footRow, live, &oc, regionMode == 2, &daylightUnlit)) {
					CycleBlock(im, pr, x, y, outPtr, stride, live);
					return true;
				}
				if (!daylightUnlit) return false;
			}
		}
		return Sample(im, pr, x, y, col, GradeOf(pr, planePtr, idxPtr, pal->pitch, x, y, live, sc, gc), outPtr, stride, underPtr,
		    FloorFactorOf(pr, fc), live, &oc, &pc, &sc);
	};
	// The HD block of a pixel of the doubled view (x, y) (IsZoomed): its half-size view's picture (ZoomFrame) at twice its size, into ``out``
	const ZoomCapture *zoom = Src.zoom;
	const auto zoomed = [&](const PixelProvenance &q, uint8_t index, int x, int y) {
		return ZoomReady && IsZoomed(q, index) && !Src.Stale(q, x, y);
	};
	const auto zoomBlock = [&](int x, int y, uint32_t *out, int stride) {
		const int zStride = zoom->width * n;
		// Zoom doubles from the bottom right: an odd width or height leaves the first column or row a single pixel
		const int d = x - zoom->dstX + (zoom->dstW & 1), r = y - zoom->dstY + (zoom->dstH & 1);
		for (int j = 0; j < n; ++j) {
			const int v = zoom->srcY * n + std::clamp((r * n + j) / 2, 0, zoom->srcH * n - 1);
			const uint32_t *row = &ZoomFrame[static_cast<size_t>(v) * zStride];
			for (int i = 0; i < n; ++i)
				out[static_cast<size_t>(j) * stride + i] = row[zoom->srcX * n + std::clamp((d * n + i) / 2, 0, zoom->srcW * n - 1)];
		}
	};
	// The HD block of what was behind the pixel at ``at`` (BehindProv / BehindIdx), graded as its own draw, or its plain colour, into ``under``
	const auto behindBlock = [&](size_t at, int x, int y, uint32_t *under) {
		const uint8_t behind = Src.behindIdx[at];
		const SDL_Color bc = live[behind];
		const PixelProvenance &bp = Src.behind[at];
		if (zoomed(bp, behind, x, y)) { // the doubled view behind (a box or the cursor over it)
			zoomBlock(x, y, under, n);
			return;
		}
		if (haveBehind2 && IsTint(bp, behind) && !Src.Stale(bp, x, y)) { // a see-through box behind: its own behind, darkened (Tint)
			const uint8_t b2 = Src.behind2Idx[at];
			const SDL_Color b2c = live[b2];
			const PixelProvenance &bp2 = Src.behind2[at];
			const HdImage *b2Img = bp2.image != 0 && bp2.written == b2 && !Src.Stale(bp2, x, y) ? &Images[bp2.image] : nullptr;
			if (zoomed(bp2, b2, x, y))
				zoomBlock(x, y, under, n);
			else if (b2Img == nullptr || b2Img->w == 0
			    || !Sample(*b2Img, bp2, x, y, b2c, GradeOf(bp2, Src.behind2, Src.behind2Idx, pal->pitch, x, y, live, behind2Scratch, behind2Cache), under, n, nullptr, FloorFactorOf(bp2, behind2FloorCache), live, &behind2OutlineCache, &behind2PalCache, &behind2Scratch))
				FillBlock(under, n, n, 0xFF000000U | (b2c.r << 16) | (b2c.g << 8) | b2c.b);
			TintBlock(under, n * n, live[bp.source], bp.light);
			return;
		}
		const HdImage *behindImg = bp.image != 0 && bp.written == behind && !Src.Stale(bp, x, y) ? &Images[bp.image] : nullptr;
		if (behindImg == nullptr || behindImg->w == 0) {
			FillBlock(under, n, n, 0xFF000000U | (bc.r << 16) | (bc.g << 8) | bc.b);
			return;
		}
		const uint32_t *under2Ptr = nullptr;
		uint32_t under2[64];
		if (bp.free != 0 && haveBehind2 && ((DynamicLightingActive && ShadowLayerCount > 0 && behindImg->hasShadow2 && (y - bp.top) > behindImg->loH - 14) || !BlockAllOpaque(*behindImg, bp, x, y, n))) {
			const uint8_t b2 = Src.behind2Idx[at];
			const SDL_Color b2c = live[b2];
			const PixelProvenance &bp2 = Src.behind2[at];
			const HdImage *b2Img = bp2.image != 0 && bp2.written == b2 && !Src.Stale(bp2, x, y) ? &Images[bp2.image] : nullptr;
			if (b2Img == nullptr || b2Img->w == 0
			    || !sampleOne(*b2Img, bp2, Src.behind2, Src.behind2Idx, x, y, b2, b2c, behind2Scratch, behind2Cache, under2, n, nullptr, behind2FloorCache, behind2RegionCache, behind2OutlineCache, behind2PalCache))
				FillBlock(under2, n, n, 0xFF000000U | (b2c.r << 16) | (b2c.g << 8) | b2c.b);
			under2Ptr = under2;
		}
		if (!sampleOne(*behindImg, bp, Src.behind, Src.behindIdx, x, y, behind, bc, behindScratch, behindCache, under, n, under2Ptr, behindFloorCache, behindRegionCache, behindOutlineCache, behindPalCache))
			FillBlock(under, n, n, 0xFF000000U | (bc.r << 16) | (bc.g << 8) | bc.b);
	};
	auto runRange = [&](int ry0, int ry1) {
		for (int y = ry0; y < ry1; ++y) {
			uint32_t *ownerRow = EdgeOwnerW == w ? &EdgeOwner[static_cast<size_t>(y) * EdgeOwnerW] : nullptr; // (edge smoothing: each pixel's owner)
			for (int x = 0; x < w; ++x) {
				const size_t at = static_cast<size_t>(y) * pal->pitch + x;
				const uint8_t index = pixels[at];
				const SDL_Color c = live[index];
				const uint32_t flat = 0xFF000000U | (c.r << 16) | (c.g << 8) | c.b;
				uint32_t *dst = &frameBuf[static_cast<size_t>(y) * n * outW + static_cast<size_t>(x) * n];
				const PixelProvenance *p = havePlane ? &Src.plane[at] : nullptr; // (PrepareRows cleared the pixels drawn before the view was drawn anew)
				const HdImage *img = p != nullptr && p->image != 0 && p->written == index ? &Images[p->image] : nullptr;
				if (ownerRow != nullptr) ownerRow[x] = EdgeOwnerOf(img, p, index);
				if (img == nullptr && p != nullptr && zoomed(*p, index, x, y)) {
					if (ownerRow != nullptr) ownerRow[x] = 0;
					zoomBlock(x, y, dst, outW);
					continue;
				}
				if (img == nullptr && p != nullptr && haveBehind && IsTint(*p, index) && !Src.Stale(*p, x, y)) {
					// A see-through box (Tint): the HD block of what was behind it, blended half with the box's colour as often as the box went over it
					uint32_t under[64];
					behindBlock(at, x, y, under);
					TintBlock(under, n * n, live[p->source], p->light);
					for (int j = 0; j < n; ++j)
						std::copy_n(&under[j * n], n, dst + static_cast<size_t>(j) * outW);
					continue;
				}
				if (img == nullptr || img->w == 0) {
					FillBlock(dst, outW, n, flat);
					continue;
				}
				if (p->blend != 0 && Src.Blended(*p, at)) {
					// See-through: the art, graded by the index it was lit to, half over what was behind it (paletteTransparencyLookup's rule, in
					// true colour); where the art has no pixel, the pixel's own colour, as the game blended it
					uint32_t under[64];
					behindBlock(at, x, y, under);
					const SDL_Color lc = live[Src.blendLit[at]];
					if (!sampleOne(*img, *p, Src.plane, pixels, x, y, Src.blendLit[at], lc, scratch, cache, dst, outW, under, floorCache, regionCache, outlineCache, palCache)) {
						FillBlock(dst, outW, n, flat);
						continue;
					}
					uint32_t alpha = 0; // (BlendAlphaScope: the art's own share, a fading roof; else half)
					if (Src.blendAlphas != nullptr && !Src.blendAlphas->empty()) {
						if (const auto found = Src.blendAlphas->find(p->serial); found != Src.blendAlphas->end()) alpha = found->second;
					}
					for (int j = 0; j < n; ++j) {
						uint32_t *row = dst + static_cast<size_t>(j) * outW;
						for (int i = 0; i < n; ++i) {
							const uint32_t a = row[i], b = under[j * n + i];
							if (alpha != 0) {
								const auto mix = [&](int shift) { return ((((a >> shift) & 0xFF) * alpha + ((b >> shift) & 0xFF) * (255 - alpha) + 127) / 255) << shift; };
								row[i] = 0xFF000000U | mix(16) | mix(8) | mix(0);
								continue;
							}
							row[i] = 0xFF000000U | ((a & b & 0xFFFFFFU) + (((a ^ b) & 0xFEFEFEU) >> 1)); // per channel (a + b) / 2, as BlendColors
						}
					}
					continue;
				}
				if (p->free != 0 && haveBehind) {
					// Free silhouette: only sample behindBlock when the foreground block has any non-opaque pixel (or shadow2 suppression in bottom 14 rows)
					const bool needBehind = (DynamicLightingActive && ShadowLayerCount > 0 && img->hasShadow2 && (y - p->top) > img->loH - 14) || !BlockAllOpaque(*img, *p, x, y, n);
					if (!needBehind) {
						if (!sampleOne(*img, *p, Src.plane, pixels, x, y, index, c, scratch, cache, dst, outW, nullptr, floorCache, regionCache, outlineCache, palCache))
							FillBlock(dst, outW, n, flat);
						continue;
					}
					uint32_t under[64];
					behindBlock(at, x, y, under);
					if (!sampleOne(*img, *p, Src.plane, pixels, x, y, index, c, scratch, cache, dst, outW, under, floorCache, regionCache, outlineCache, palCache))
						FillBlock(dst, outW, n, flat);
					continue;
				}
				if (!sampleOne(*img, *p, Src.plane, pixels, x, y, index, c, scratch, cache, dst, outW, nullptr, floorCache, regionCache, outlineCache, palCache))
					FillBlock(dst, outW, n, flat);
			}
		}
	};
	if (nextRow != nullptr && chunk > 0) {
		for (;;) {
			const int cy0 = nextRow->fetch_add(chunk, std::memory_order_relaxed);
			if (cy0 >= h) break;
			runRange(cy0, std::min(h, cy0 + chunk));
		}
	} else {
		runRange(y0, y1);
	}
}

/** How far the palette is faded in, 0..256: the game fades by scaling the whole palette, and a palette that isn't faded has a full-bright entry. */
uint32_t FadeLevel(const SDL_Color *live)
{
	int top = 0;
	for (int i = 0; i < 256; ++i)
		top = std::max({ top, static_cast<int>(live[i].r), static_cast<int>(live[i].g), static_cast<int>(live[i].b) });
	return top >= 248 ? 256 : static_cast<uint32_t>(top) * 256 / 248;
}

/**
 * Draws the effect layers over the composed frame: the left half of each by its alpha, the right half added. A pixel takes its part only
 * while nothing was drawn there after the layer's sprite: no HD art with a later serial (foliage aside, as for the art a free silhouette
 * adds), and no art without HD, which shows as a pixel that no longer holds what it held when the sprite had drawn (a wall in front, a
 * missile, the automap's lines, the panels, the cursor). Art without HD that writes the very index that was there goes unnoticed.
 */
void ComposeOverlays(SDL_Surface *pal, uint32_t *frameBuf, int frameStride, int bandY0 = 0, int bandY1 = 1 << 30)
{
	if (Src.pitch != pal->pitch || Src.height != pal->h) return;
	const uint32_t fade = FadeLevel(pal->format->palette->colors);
	if (fade == 0) return;
	const int n = Scale;
	const int outW = frameStride;
	const auto *pixels = static_cast<const uint8_t *>(pal->pixels);
	for (const Overlay &o : *Src.overlays) {
		const HdImage &img = Images[o.fx];
		const int half = img.w / 2;
		for (int y = std::max({ o.y0, 0, bandY0 }); y < std::min({ o.y1, pal->h, bandY1 }); ++y) { // (a band of rows per compose thread)
			const int sy = y - o.top;
			for (int x = std::max(o.x0, 0); x < std::min(o.x1, pal->w); ++x) {
				const size_t at = static_cast<size_t>(y) * pal->pitch + x;
				const PixelProvenance &p = Src.plane[at];
				if (p.written == pixels[at] && static_cast<int32_t>(p.serial - o.serial) > 0) {
					if (p.image == 0 || p.under == 0) continue;
				} else if (pixels[at] != o.seen[static_cast<size_t>(y - o.y0) * (o.x1 - o.x0) + (x - o.x0)]) {
					continue;
				}
				const int sx = x - o.left;
				int us[8];
				for (int i = 0; i < n; ++i)
					us[i] = std::min(half - 1, (sx * n + i) * half / (img.loW * n));
				for (int j = 0; j < n; ++j) {
					const int v = std::min(img.h - 1, (sy * n + j) * img.h / (img.loH * n));
					const size_t rowAt = static_cast<size_t>(v) * img.w;
					uint32_t *out = &frameBuf[(static_cast<size_t>(y) * n + j) * outW + static_cast<size_t>(x) * n];
					for (int i = 0; i < n; ++i) {
						const uint32_t over = Pixel(img, rowAt + us[i]);
						const uint32_t glow = Pixel(img, rowAt + half + us[i]) & 0xFFFFFFU;
						const uint32_t a = over >> 24;
						if (a == 0 && glow == 0) continue;
						uint32_t c[3] = { (out[i] >> 16) & 0xFF, (out[i] >> 8) & 0xFF, out[i] & 0xFF };
						for (int k = 0; k < 3; ++k) {
							const int shift = 16 - 8 * k;
							c[k] = (c[k] * (255 - a) + ((((over >> shift) & 0xFF) * fade) >> 8) * a) / 255;
							c[k] = std::min<uint32_t>(255, c[k] + ((((glow >> shift) & 0xFF) * fade) >> 8));
						}
						out[i] = 0xFF000000U | (c[0] << 16) | (c[1] << 8) | c[2];
					}
				}
			}
		}
	}
}

/** Whether a malloc_trim runs (TrimAfterUnloads), and whether another was asked for meanwhile. */
std::atomic<bool> Trimming { false };
std::atomic<bool> TrimAgain { false };

/**
 * The C library's heap gives the memory of the images let go of back to the system (glibc: malloc_trim) once they took 256 MB or more since it
 * last did: freed, the pixels of thousands of images (a level's tiles, a monster type's frames) stayed with the process (perf-1201: RSS 9 GB
 * where the images took 2.3 GB). On a thread of its own: trimming a heap of several GB takes a quarter of a second. ``now``: whatever was let go
 * of (after a level load, whose decoding left memory too, or with memory low).
 */
void TrimAfterUnloads(size_t freed, bool now = false)
{
	UntrimmedBytes += freed;
#if defined(__GLIBC__)
	if (!now && UntrimmedBytes < (size_t { 256 } << 20)) return;
	UntrimmedBytes = 0;
	bool idle = false;
	if (!Trimming.compare_exchange_strong(idle, true)) {
		TrimAgain = true; // (the running trim goes on with it)
		return;
	}
	std::thread([]() {
		for (;;) {
			TrimAgain = false;
			malloc_trim(0);
			if (!TrimAgain.load()) break;
		}
		Trimming = false;
	}).detach();
#endif
}

/** Whether ``img`` is a hero's art (the weapon set's, a layer or composed): the game frees a hero's sprites and loads them again at every level. */
bool HeroArtImage(const HdImage &img)
{
	return img.file.compare(0, 14, "sprite/plrgfx/") == 0 || HeroArtFile(img.file);
}

/**
 * Low system memory (best effort): how many bytes Collect should let go of now, 0 when memory isn't low (or wasn't looked at: every
 * LowMemoryEvery presents). Below LowMemoryBytes available (DEVILUTIONX_HD_LOW_MEMORY_MB), what brings it back above them, and 256 MB more.
 */
size_t LowMemoryWant(uint32_t now)
{
	if (LowMemoryBytes == 0 || now - LastMemoryCheck < LowMemoryEvery) return 0;
	LastMemoryCheck = now;
	const uint64_t available = AvailableSystemMemory();
	if (available == 0 || available >= LowMemoryBytes) return 0;
	++LowMemoryEvents;
	return static_cast<size_t>(LowMemoryBytes - available) + (size_t { 256 } << 20);
}

/**
 * Before a frame is composed (main thread): lets go of the pixels of the images nothing holds any more (PendingRelease), and, above the
 * budget, of the images held but not drawn for longest. Neither while a pixel of the PalSurface, of what free silhouettes keep behind, of a
 * tracked off-screen buffer or an effect layer still shows it: those are kept for a later frame. Above the budget, images nothing holds go
 * without waiting out their grace, and images preloaded but never drawn (untouched) count as unused however recently they were loaded: the
 * budget bounds preloads too.
 *
 * A level loading (SetTileset, until the game view is drawn again): every present, the last level's art nothing holds goes without waiting
 * out its grace (but the heroes', which the new level holds again), and the heap is trimmed: the loading screen swaps the art. Memory low
 * (LowMemoryWant): images nothing holds, then held images not drawn in this frame, untouched ones first, then the longest undrawn, until
 * enough is let go of; then the heap is trimmed. They are loaded again when drawn.
 */
void Collect()
{
	const uint32_t now = UseClock.load(std::memory_order_relaxed);
	const bool switching = LevelSwitch.load(std::memory_order_relaxed);
	const size_t lowWant = LowMemoryWant(now);
	if (!switching && lowWant == 0 && CollectEvery > 1 && now % CollectEvery != 0) return;
	const std::lock_guard<std::mutex> lock(ImagesMutex);
	size_t freed = 0;
	const uint32_t view = ViewClock.load(std::memory_order_relaxed);
	const bool over = BudgetBytes != 0 && ResidentBytes > BudgetBytes && now - LastBudgetScan >= 30;
	const bool low = lowWant != 0;
	const auto due = [now, view, over, low, switching](const HdImage &img) {
		return over || low || (switching && !HeroArtImage(img)) || view - img.letGoView >= GraceViews || now - img.letGoPresent >= GracePresents;
	};
	const bool switched = switching && view != LevelSwitchView; // (the new level's view is drawn: this is the last sweep)
	if (switched) LevelSwitch = false;
	if (!over && !low && std::none_of(PendingRelease.begin(), PendingRelease.end(), [&due](uint32_t id) { return Images[id].refs == 0 && due(Images[id]); })) {
		if (switched) TrimAfterUnloads(0, true);
		return;
	}
	std::vector<uint8_t> shown(Images.size(), 0);
	const auto mark = [&shown](const std::vector<PixelProvenance> &plane) {
		for (const PixelProvenance &p : plane)
			if (p.image != 0 && p.image < shown.size()) shown[p.image] = 1;
	};
	mark(Plane);
	for (size_t i = 0; i < BehindProv.size() && i < Plane.size(); ++i) { // what is behind a pixel shows only behind a free or blended one
		const PixelProvenance &p = BehindProv[i];
		if ((p.image != 0 || p.blend != 0) && p.image < shown.size() && (Plane[i].free != 0 || Plane[i].blend != 0)) {
			shown[p.image] = 1; // (0 for a see-through box behind: its own behind shows)
			if ((p.free != 0 || p.blend != 0) && i < Behind2Prov.size()) {
				const PixelProvenance &p2 = Behind2Prov[i];
				if (p2.image != 0 && p2.image < shown.size()) shown[p2.image] = 1;
			}
		}
	}
	for (const Offscreen &o : Offscreens)
		mark(o.plane);
	mark(ZoomLive.plane); // (the zoomed view's half-size picture, composed at every present)
	mark(ZoomLive.behind);
	mark(ZoomLive.behind2);
	for (const Overlay &o : ZoomLive.overlays)
		if (o.fx < shown.size()) shown[o.fx] = 1;
	for (const Overlay &o : Overlays)
		shown[o.fx] = 1;
	std::vector<uint32_t> keep;
	for (size_t i = 0; i < PendingRelease.size(); ++i) { // (letting go of an image lets go of its effect layer: added at the end)
		const uint32_t id = PendingRelease[i];
		HdImage &img = Images[id];
		if (img.refs != 0) { // held again
			img.pending = false;
			continue;
		}
		if (shown[id] != 0 || !due(img)) {
			keep.push_back(id);
			continue;
		}
		img.pending = false;
		freed += img.bytes;
		Unload(img);
		if (img.fx != 0) LetGo(img.fx);
		img.fx = 0;
		img.fxLooked = false;
	}
	PendingRelease = std::move(keep);
	if (over || low) {
		if (over) LastBudgetScan = now;
		std::vector<uint32_t> idle;
		for (uint32_t id = 1; id < Images.size(); ++id) {
			const HdImage &img = Images[id];
			if (!img.resident || shown[id] != 0) continue;
			if (img.untouched || now - img.lastUse >= IdlePresents || (low && img.lastUse != now)) idle.push_back(id);
		}
		// what was preloaded and never drawn first, then the longest undrawn
		std::sort(idle.begin(), idle.end(), [](uint32_t a, uint32_t b) {
			return Images[a].untouched != Images[b].untouched ? Images[a].untouched : Images[a].lastUse < Images[b].lastUse;
		});
		for (const uint32_t id : idle) {
			const bool overNow = over && ResidentBytes > BudgetBytes;
			const bool lowNow = low && freed < lowWant;
			if (!overNow && !lowNow) break;
			HdImage &img = Images[id];
			if (!lowNow && !img.untouched && now - img.lastUse < IdlePresents) continue; // (the budget takes idle art alone)
			freed += img.bytes;
			Unload(img); // still held: drawn again, it is loaded again
		}
	}
	if (low && freed != 0) LogInfo("HD: system memory low: let go of {} MB of art", freed >> 20);
	if (freed != 0 || switched) TrimAfterUnloads(freed, low || switching);
}

/** Loads an RGBA PNG icon from the active HD pack (loose file or .hdpk archive) and caches it by packPath. */
std::shared_ptr<const PackIcon> LoadPackIcon(std::string_view packPath)
{
	std::string key(packPath);
	const auto [it, inserted] = PackIcons.try_emplace(key);
	if (!inserted)
		return it->second != nullptr && it->second->w > 0 ? it->second : nullptr;
	auto loadedIcon = std::make_shared<PackIcon>();
	it->second = loadedIcon;
	PackIcon &icon = *loadedIcon;

	const std::string path = PathOf(key);
	SDL_Surface *loaded = nullptr;
	if (LooseAllowed(key) && FileExists(path)) {
		loaded = LoadPng(path, nullptr);
	} else {
		const Archive *archive = nullptr;
		Archive::Entry entry;
		std::vector<uint8_t> bytes;
		if (ArchiveEntry(key, archive, entry) && archive->Read(entry, bytes)) {
			if (entry.codec == Archive::Img8) {
				Img8Image pic;
				if (ParseImg8(bytes, pic)) {
					icon.w = static_cast<int>(pic.width);
					icon.h = static_cast<int>(pic.height);
					const size_t count = static_cast<size_t>(pic.width) * pic.height;
					icon.px.resize(count);
					for (size_t i = 0; i < count; ++i)
						icon.px[i] = pic.Colour(pic.indices[i]);
				}
			} else {
				loaded = LoadPng(path, &bytes);
			}
		}
	}
	if (loaded != nullptr) {
		SDL_Surface *argb = SDL_ConvertSurfaceFormat(loaded, SDL_PIXELFORMAT_ARGB8888, 0);
		SDL_FreeSurface(loaded);
		if (argb != nullptr) {
			icon.w = argb->w;
			icon.h = argb->h;
			icon.px.resize(static_cast<size_t>(icon.w) * icon.h);
			for (int y = 0; y < icon.h; ++y) {
				const auto *src = reinterpret_cast<const uint32_t *>(static_cast<const uint8_t *>(argb->pixels) + static_cast<size_t>(y) * argb->pitch);
				std::copy_n(src, icon.w, icon.px.data() + static_cast<size_t>(y) * icon.w);
			}
			SDL_FreeSurface(argb);
		}
	}
	return icon.w > 0 && icon.h > 0 ? it->second : nullptr;
}

} // namespace

PackIconPixels ResamplePackPicture(const PackIconPixels &src, int dstW, int dstH)
{
	PackIconPixels out;
	if (src.w <= 0 || src.h <= 0 || dstW <= 0 || dstH <= 0 || src.px.size() != static_cast<size_t>(src.w) * src.h) return out;
	out.w = dstW;
	out.h = dstH;
	out.px.assign(static_cast<size_t>(dstW) * dstH, 0);
	for (int dy = 0; dy < dstH; ++dy) {
		// each output pixel averages the source pixels it covers (premultiplied, so transparent pixels add no colour); where the source is
		// smaller than the output, that is the one source pixel under the output pixel's centre
		const int sy0 = std::min(src.h - 1, (dy * src.h) / dstH);
		const int sy1 = std::max(sy0 + 1, std::min(src.h, ((dy + 1) * src.h) / dstH));
		for (int dx = 0; dx < dstW; ++dx) {
			const int sx0 = std::min(src.w - 1, (dx * src.w) / dstW);
			const int sx1 = std::max(sx0 + 1, std::min(src.w, ((dx + 1) * src.w) / dstW));
			uint64_t sumA = 0, sumR = 0, sumG = 0, sumB = 0, count = 0;
			for (int sy = sy0; sy < sy1; ++sy) {
				const uint32_t *row = &src.px[static_cast<size_t>(sy) * src.w];
				for (int sx = sx0; sx < sx1; ++sx) {
					const uint32_t p = row[sx];
					const uint32_t a = p >> 24;
					sumA += a;
					sumR += ((p >> 16) & 0xFFU) * a;
					sumG += ((p >> 8) & 0xFFU) * a;
					sumB += (p & 0xFFU) * a;
					++count;
				}
			}
			const auto a = static_cast<uint32_t>((sumA + count / 2) / count);
			if (a == 0) continue;
			const auto r = static_cast<uint32_t>((sumR + sumA / 2) / sumA);
			const auto g = static_cast<uint32_t>((sumG + sumA / 2) / sumA);
			const auto b = static_cast<uint32_t>((sumB + sumA / 2) / sumA);
			out.px[static_cast<size_t>(dy) * dstW + dx] = (a << 24) | (r << 16) | (g << 8) | b;
		}
	}
	return out;
}

namespace {

/**
 * Composites queued UI pack icons (DrawPackIcon) onto the HD frame at native HD resolution.
 * Uses premultiplied area averaging when downscaling and bilinear sampling when upscaling,
 * respecting palette fade and screen scale.
 */
void ComposePackIcons(SDL_Surface *pal, uint32_t *frameBuf, int frameStride, int bandY0 = 0, int bandY1 = 1 << 30)
{
	const uint32_t fade = FadeLevel(pal->format->palette->colors);
	if (fade == 0) return;
	const int n = Scale;
	const int outW = pal->w * n;
	const int outH = pal->h * n;
	for (const QueuedIcon &q : *Src.icons) {
		if (q.icon == nullptr || q.icon->w <= 0 || q.icon->h <= 0 || q.w <= 0 || q.h <= 0) continue;
		const PackIcon &icon = *q.icon;
		const uint32_t shade = (fade * std::min<uint32_t>(q.brightness, 256U)) >> 8;
		const int dstX0 = q.x * n;
		const int dstY0 = q.y * n;
		const int dstW = q.w * n;
		const int dstH = q.h * n;
		const int y0 = std::max({ 0, dstY0, bandY0 * n });
		const int y1 = std::min({ outH, dstY0 + dstH, bandY1 >= (1 << 30) / n ? outH : bandY1 * n });
		const int x0 = std::max(0, dstX0);
		const int x1 = std::min(outW, dstX0 + dstW);
		if (x0 >= x1 || y0 >= y1) continue;

		const bool downscale = icon.w > dstW || icon.h > dstH;
		const bool exact = icon.w == dstW && icon.h == dstH;
		for (int py = y0; py < y1; ++py) {
			uint32_t *outRow = &frameBuf[static_cast<size_t>(py) * frameStride];
			const int dy = py - dstY0;
			const uint8_t *palRow = static_cast<const uint8_t *>(pal->pixels) + static_cast<size_t>(py / n) * pal->pitch;
			if (exact) {
				// DrawPackImage resampled the picture to this size already: one source pixel per output pixel
				const uint32_t *srcRow = &icon.px[static_cast<size_t>(dy) * icon.w];
				for (int px = x0; px < x1; ++px) {
					if (q.behind && palRow[px / n] != q.key) continue;
					const uint32_t p = srcRow[px - dstX0];
					const uint32_t sa = p >> 24;
					if (sa == 0) continue;
					const uint32_t sr = (((p >> 16) & 0xFFU) * shade) >> 8;
					const uint32_t sg = (((p >> 8) & 0xFFU) * shade) >> 8;
					const uint32_t sb = ((p & 0xFFU) * shade) >> 8;
					if (sa == 255) {
						outRow[px] = 0xFF000000U | (sr << 16) | (sg << 8) | sb;
						continue;
					}
					const uint32_t dst = outRow[px];
					const uint32_t invA = 255U - sa;
					const uint32_t r = (((dst >> 16) & 0xFFU) * invA + sr * sa + 127U) / 255U;
					const uint32_t g = (((dst >> 8) & 0xFFU) * invA + sg * sa + 127U) / 255U;
					const uint32_t b = ((dst & 0xFFU) * invA + sb * sa + 127U) / 255U;
					outRow[px] = 0xFF000000U | (r << 16) | (g << 8) | b;
				}
				continue;
			}
			const int sy0 = downscale ? (dy * icon.h) / dstH : 0;
			const int sy1 = downscale ? std::max(sy0 + 1, ((dy + 1) * icon.h) / dstH) : 0;
			const float fy = downscale ? 0.0f : std::clamp(((dy + 0.5f) * icon.h) / dstH - 0.5f, 0.0f, static_cast<float>(icon.h - 1));
			const int iy0 = static_cast<int>(fy);
			const int iy1 = std::min(icon.h - 1, iy0 + 1);
			const float wy = fy - static_cast<float>(iy0);

			for (int px = x0; px < x1; ++px) {
				if (q.behind && palRow[px / n] != q.key) continue;
				const int dx = px - dstX0;
				uint32_t sr = 0, sg = 0, sb = 0, sa = 0;
				if (downscale) {
					const int sx0 = (dx * icon.w) / dstW;
					const int sx1 = std::max(sx0 + 1, ((dx + 1) * icon.w) / dstW);
					uint64_t sumA = 0, sumR = 0, sumG = 0, sumB = 0;
					uint64_t count = 0;
					for (int sy = sy0; sy < sy1; ++sy) {
						const uint32_t *srcRow = &icon.px[static_cast<size_t>(sy) * icon.w];
						for (int sx = sx0; sx < sx1; ++sx) {
							const uint32_t p = srcRow[sx];
							const uint32_t a = p >> 24;
							sumA += a;
							sumR += ((p >> 16) & 0xFFU) * a;
							sumG += ((p >> 8) & 0xFFU) * a;
							sumB += (p & 0xFFU) * a;
							++count;
						}
					}
					sa = static_cast<uint32_t>((sumA + count / 2) / count);
					if (sa == 0) continue;
					sr = static_cast<uint32_t>((sumR + sumA / 2) / sumA);
					sg = static_cast<uint32_t>((sumG + sumA / 2) / sumA);
					sb = static_cast<uint32_t>((sumB + sumA / 2) / sumA);
				} else {
					const float fx = std::clamp(((dx + 0.5f) * icon.w) / dstW - 0.5f, 0.0f, static_cast<float>(icon.w - 1));
					const int ix0 = static_cast<int>(fx);
					const int ix1 = std::min(icon.w - 1, ix0 + 1);
					const float wx = fx - static_cast<float>(ix0);
					const uint32_t p00 = icon.px[static_cast<size_t>(iy0) * icon.w + ix0];
					const uint32_t p10 = icon.px[static_cast<size_t>(iy0) * icon.w + ix1];
					const uint32_t p01 = icon.px[static_cast<size_t>(iy1) * icon.w + ix0];
					const uint32_t p11 = icon.px[static_cast<size_t>(iy1) * icon.w + ix1];
					const float w00 = (1.0f - wx) * (1.0f - wy);
					const float w10 = wx * (1.0f - wy);
					const float w01 = (1.0f - wx) * wy;
					const float w11 = wx * wy;
					const float a00 = (p00 >> 24) * w00;
					const float a10 = (p10 >> 24) * w10;
					const float a01 = (p01 >> 24) * w01;
					const float a11 = (p11 >> 24) * w11;
					const float sumA = a00 + a10 + a01 + a11;
					sa = static_cast<uint32_t>(std::clamp(sumA + 0.5f, 0.0f, 255.0f));
					if (sa == 0 || sumA <= 0.0f) continue;
					const auto blendCh = [&](int shift) {
						const float v = (((p00 >> shift) & 0xFFU) * a00 + ((p10 >> shift) & 0xFFU) * a10 + ((p01 >> shift) & 0xFFU) * a01 + ((p11 >> shift) & 0xFFU) * a11) / sumA;
						return static_cast<uint32_t>(std::clamp(v + 0.5f, 0.0f, 255.0f));
					};
					sr = blendCh(16);
					sg = blendCh(8);
					sb = blendCh(0);
				}

				sr = (sr * shade) >> 8;
				sg = (sg * shade) >> 8;
				sb = (sb * shade) >> 8;
				const uint32_t dst = outRow[px];
				const uint32_t invA = 255U - sa;
				const uint32_t r = (((dst >> 16) & 0xFFU) * invA + sr * sa + 127U) / 255U;
				const uint32_t g = (((dst >> 8) & 0xFFU) * invA + sg * sa + 127U) / 255U;
				const uint32_t b = ((dst & 0xFFU) * invA + sb * sa + 127U) / 255U;
				outRow[px] = 0xFF000000U | (r << 16) | (g << 8) | b;
			}
		}
	}
}

/** Where the compose phases' times go (DEVILUTIONX_PERF_LOG): the frame timers, or, while the pipeline's thread composes, its own (PipelineThread). */
double *PhaseSink = nullptr;

/** perf::Timer for the compose phases (see PhaseSink). */
class PhaseTimer {
public:
	explicit PhaseTimer(perf::Phase phase)
	    : phase_(phase)
	{
		if (perf::On) start_ = std::chrono::steady_clock::now();
	}
	~PhaseTimer()
	{
		if (!perf::On) return;
		const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_).count();
		if (PhaseSink != nullptr)
			PhaseSink[phase_] += ms;
		else
			perf::AddMs(phase_, ms);
	}
	PhaseTimer(const PhaseTimer &) = delete;
	PhaseTimer &operator=(const PhaseTimer &) = delete;

private:
	perf::Phase phase_;
	std::chrono::steady_clock::time_point start_;
};

void SnapshotRows(SDL_Surface *live, int y0, int y1);

/** DEVILUTIONX_HD_COMPOSE_THREADS: how many threads compose a frame (0: half the hardware threads, at most 16). */
int ComposeThreads = 0;

struct ComposePool {
	static constexpr int DynamicChunkRows = 16;
	int numThreads = 1;
	std::vector<std::thread> workers;
	std::mutex mtx;
	std::condition_variable cvStart;
	std::condition_variable cvDone;
	std::atomic<int> nextRow { 0 };
	uint64_t gen = 0;
	int phase = 0;
	int remaining = 0;
	bool stop = false;

	SDL_Surface *curPal = nullptr;
	uint32_t *curBuf = nullptr;
	int curStride = 0;
	int curRows = 0;
	bool curGrading = false;

	void EnsureStarted()
	{
		if (!workers.empty() || numThreads > 1) return;
		// Pipelined, the main thread draws the next frame while these compose: half the hardware's threads leave it a core of its own (with all
		// of them, the draw took half as long again and the frame as long as without pipelining)
		const unsigned cores = std::max(1U, std::thread::hardware_concurrency());
		const unsigned wanted = ComposeThreads > 0 ? static_cast<unsigned>(ComposeThreads) : std::max(1U, cores / 2);
		numThreads = static_cast<int>(std::clamp(wanted, 1U, 16U));
		for (int t = 1; t < numThreads; ++t) {
			workers.emplace_back([this, t]() { WorkerLoop(t); });
		}
	}

	static void RunBand(int p, SDL_Surface *pal, uint32_t *buf, int stride, int y0, int y1)
	{
		if (p == 1)
			PrepareRows(y0, y1);
		else if (p == 2)
			ComposeRows(pal, y0, y1, buf, stride);
		else if (p == 3)
			ComposeOverlays(pal, buf, stride, y0, y1);
		else if (p == 4)
			SnapshotRows(pal, y0, y1);
		else if (p == 5)
			ComposePackIcons(pal, buf, stride, y0, y1);
	}

	void RunWork(int t, int myPhase, SDL_Surface *pal, uint32_t *buf, int stride, int rows)
	{
		if (myPhase == 2) {
			// Dynamic 16-row work-stealing eliminates thread tail imbalance between pitch-black/HUD rows and lit dungeon center rows
			ComposeRows(pal, 0, pal->h, buf, stride, &nextRow, DynamicChunkRows);
			return;
		}
		const int y0 = t * rows;
		const int y1 = std::min(pal->h, y0 + rows);
		if (myPhase == 6) { // edge smoothing (EdgeBlockRows): this thread's band, read only
			if (y0 < y1) EdgeBlockRows(buf, stride, pal->w, pal->h, y0, y1, EdgeBlocks[t]);
			return;
		}
		if (myPhase == 7) { // ... and its blocks written, once every band is read
			EdgeWriteRows(buf, stride, EdgeBlocks[t]);
			return;
		}
		if (y0 < y1) RunBand(myPhase, pal, buf, stride, y0, y1);
	}

	void WorkerLoop(int t)
	{
		uint64_t myGen = 0;
		for (;;) {
			int myPhase = 0;
			SDL_Surface *pal = nullptr;
			uint32_t *buf = nullptr;
			int stride = 0, rows = 0;
			{
				std::unique_lock<std::mutex> lk(mtx);
				cvStart.wait(lk, [&]() { return stop || gen != myGen; });
				if (stop) return;
				myGen = gen;
				myPhase = phase;
				pal = curPal;
				buf = curBuf;
				stride = curStride;
				rows = curRows;
			}
			RunWork(t, myPhase, pal, buf, stride, rows);
			{
				std::lock_guard<std::mutex> lk(mtx);
				if (--remaining == 0) cvDone.notify_one();
			}
		}
	}

	/**
	 * Runs the phase ``p`` over ``pal``'s rows (static bands of ``rows`` or dynamic 16-row chunks for ComposeRows), the first on the calling thread:
	 * 1 PrepareRows, 2 ComposeRows, 3 ComposeOverlays, 4 SnapshotRows, 5 ComposePackIcons.
	 * One caller at a time (the main thread, or the pipeline's thread while the main thread draws).
	 */
	void Dispatch(int p, SDL_Surface *pal, uint32_t *buf, int stride, int rows, bool grading)
	{
		if (p == 2) nextRow.store(0, std::memory_order_relaxed);
		if (numThreads > 1) {
			{
				std::lock_guard<std::mutex> lk(mtx);
				curPal = pal;
				curBuf = buf;
				curStride = stride;
				curRows = rows;
				curGrading = grading;
				phase = p;
				remaining = numThreads - 1;
				++gen;
			}
			cvStart.notify_all();
		}
		RunWork(0, p, pal, buf, stride, rows);
		if (numThreads > 1) {
			std::unique_lock<std::mutex> lk(mtx);
			cvDone.wait(lk, [&]() { return remaining == 0; });
		}
	}

	~ComposePool()
	{
		if (workers.empty()) return;
		{
			std::lock_guard<std::mutex> lk(mtx);
			stop = true;
		}
		cvStart.notify_all();
		for (std::thread &w : workers)
			w.join();
	}
};

ComposePool &GetComposePool()
{
	static ComposePool pool;
	pool.EnsureStarted();
	return pool;
}

void ComposePass(SDL_Surface *pal, uint32_t *frameBuf, int frameStride);

/** Copies the capture ``from`` into ``to`` (its own surface aside). */
void CopyZoom(ZoomCapture &to, const ZoomCapture &from)
{
	SDL_Surface *const keep = to.pal;
	to = from;
	to.pal = keep;
}

/** Composes the zoomed view's half-size picture (Src.zoom) into ZoomFrame, as a frame of its own, for the doubled view's pixels (IsZoomed). */
void ComposeZoom(SDL_Surface *pal)
{
	ZoomReady = false;
	ZoomCapture *zoom = Src.zoom;
	if (zoom == nullptr || zoom->rows <= 0 || zoom->pitch != pal->pitch || zoom->width != pal->w || zoom->srcW <= 0 || zoom->srcH <= 0
	    || zoom->pixels.size() != static_cast<size_t>(zoom->pitch) * zoom->rows || zoom->plane.size() != zoom->pixels.size())
		return;
	if (zoom->pal != nullptr && (zoom->pal->pixels != zoom->pixels.data() || zoom->pal->h != zoom->rows || zoom->pal->w != zoom->width)) {
		SDL_FreeSurface(zoom->pal);
		zoom->pal = nullptr;
	}
	if (zoom->pal == nullptr) zoom->pal = SDL_CreateRGBSurfaceWithFormatFrom(zoom->pixels.data(), zoom->width, zoom->rows, 8, zoom->pitch, SDL_PIXELFORMAT_INDEX8);
	if (zoom->pal == nullptr) return;
	const SDL_Palette *palette = pal->format->palette;
	SDL_SetPaletteColors(zoom->pal->format->palette, palette->colors, 0, std::min(palette->ncolors, zoom->pal->format->palette->ncolors));
	static const std::vector<QueuedIcon> NoIcons;
	const ComposeSource main = Src;
	const size_t size = zoom->plane.size();
	Src.plane = zoom->plane.data();
	Src.pitch = zoom->pitch;
	Src.height = zoom->rows;
	Src.size = size;
	const bool behind = zoom->behind.size() == size && zoom->behindIdx.size() == size;
	Src.behind = behind ? zoom->behind.data() : nullptr;
	Src.behindIdx = behind ? zoom->behindIdx.data() : nullptr;
	const bool behind2 = behind && zoom->behind2.size() == size && zoom->behind2Idx.size() == size;
	Src.behind2 = behind2 ? zoom->behind2.data() : nullptr;
	Src.behind2Idx = behind2 ? zoom->behind2Idx.data() : nullptr;
	Src.blendLit = zoom->blendLit.size() == size ? zoom->blendLit.data() : nullptr;
	Src.overlays = &zoom->overlays;
	Src.icons = &NoIcons;
	ZoomFrame.resize(static_cast<size_t>(zoom->width) * Scale * zoom->rows * Scale);
	ComposePass(zoom->pal, ZoomFrame.data(), zoom->width * Scale);
	Src = main;
	ZoomReady = true;
}

/** Composes the frame ``pal`` (with Src, set by the caller) into ``frameBuf`` (``frameStride`` pixels a row), or into Frame. */
void Compose(SDL_Surface *pal, uint32_t *frameBuf = nullptr, int frameStride = 0)
{
	if (frameBuf == nullptr) {
		Frame.resize(static_cast<size_t>(pal->w) * Scale * pal->h * Scale);
		frameBuf = Frame.data();
		frameStride = pal->w * Scale;
	}
	ComposeZoom(pal); // (the zoomed view's picture first: the frame's doubled view shows it)
	ComposePass(pal, frameBuf, frameStride);
	ZoomReady = false;
}

/** Compose's work on one picture (the frame, or the zoomed view's half-size picture). */
void ComposePass(SDL_Surface *pal, uint32_t *frameBuf, int frameStride)
{
	ComposePool &pool = GetComposePool();
	const int threads = pool.numThreads;
	const int rows = (pal->h + threads - 1) / threads;
	const bool havePlane = Src.pitch == pal->pitch && Src.height == pal->h;
	const bool grading = havePlane;
	const uint16_t cycled = CycledRange.load(std::memory_order_relaxed);
	for (int i = 0; i < 256; ++i)
		Cycled[i] = i >= (cycled & 0xFF) && i <= (cycled >> 8);
	DrawGrades.clear();
	if (havePlane) {
		if (Src.plane == Plane.data()) {
			const PhaseTimer timer(perf::Prepare);
			pool.Dispatch(1, pal, frameBuf, frameStride, rows, false);
		}
		const PhaseTimer timer(perf::Merge);
		PrepareGrades(pal->format->palette->colors);
	}
	PrepareDynamicLighting(pal);
	const bool edges = havePlane && EdgeAAEnabled() && Scale >= 2 && Scale <= 8;
	if (edges) {
		PrepareEdgeTables(Scale);
		EdgeOwner.resize(static_cast<size_t>(pal->w) * pal->h); // (ComposeRows writes every pixel's)
		EdgeOwnerW = pal->w;
	}
	{
		const PhaseTimer timer(perf::Rows);
		pool.Dispatch(2, pal, frameBuf, frameStride, rows, grading);
	}
	if (edges) {
		const PhaseTimer timer(perf::Edges);
		EdgeBlocks.resize(std::max(threads, 1));
		for (auto &v : EdgeBlocks)
			v.clear();
		pool.Dispatch(6, pal, frameBuf, frameStride, rows, grading);
		pool.Dispatch(7, pal, frameBuf, frameStride, rows, grading);
		EdgeOwnerW = 0;
	}
	if (!Src.overlays->empty()) {
		// by bands of rows on the compose threads (perf-1201: 30-55 ms on the main thread in a fight); each band takes the layers in their
		// order, so a later layer still goes over an earlier one, as before
		const PhaseTimer timer(perf::Overlays);
		pool.Dispatch(3, pal, frameBuf, frameStride, rows, grading);
	}
	if (!Src.icons->empty()) {
		// by bands of rows too: the hero select panels cover most of the screen
		const PhaseTimer timer(perf::Icons);
		pool.Dispatch(5, pal, frameBuf, frameStride, rows, grading);
	}
}

/** Writes the frame composed into Frame from ``pal`` (with Src) as hd-``name``.png, low-``name``.png (and ids-``name``.png). */
void WriteDump(SDL_Surface *pal, const std::string &name)
{
	SDL_Surface *hdSurface = SDL_CreateRGBSurfaceWithFormatFrom(Frame.data(), pal->w * Scale, pal->h * Scale, 32,
	    pal->w * Scale * 4, SDL_PIXELFORMAT_ARGB8888);
	if (hdSurface != nullptr) {
		IMG_SavePNG(hdSurface, (DumpDir + "/hd-" + name + ".png").c_str());
		SDL_FreeSurface(hdSurface);
	}
	IMG_SavePNG(pal, (DumpDir + "/low-" + name + ".png").c_str());
	if (DumpIds && Src.pitch == pal->pitch && Src.height == pal->h) {
		std::vector<uint32_t> ids(static_cast<size_t>(pal->w) * pal->h);
		const auto *pixels = static_cast<const uint8_t *>(pal->pixels);
		for (int y = 0; y < pal->h; ++y)
			for (int x = 0; x < pal->w; ++x) {
				const PixelProvenance &p = Src.plane[static_cast<size_t>(y) * pal->pitch + x];
				// A = the art's source index, RGB = the image id (0 when the pixel no longer holds what it wrote)
				ids[static_cast<size_t>(y) * pal->w + x] = (static_cast<uint32_t>(p.source) << 24) | (p.written == pixels[static_cast<size_t>(y) * pal->pitch + x] && !Src.Stale(p, x, y) ? p.image : 0);
			}
		SDL_Surface *idSurface = SDL_CreateRGBSurfaceWithFormatFrom(ids.data(), pal->w, pal->h, 32, pal->w * 4, SDL_PIXELFORMAT_ARGB8888);
		if (idSurface != nullptr) {
			IMG_SavePNG(idSurface, (DumpDir + "/ids-" + name + ".png").c_str());
			SDL_FreeSurface(idSurface);
		}
	}
}

/** The names the frame of the present ``dumpStep`` is to be dumped under (DEVILUTIONX_HD_DUMP, RequestDump): none, one or two. */
std::vector<std::string> DumpNames(int dumpStep)
{
	std::vector<std::string> names;
	if (DumpDir.empty()) return names;
	if (!RequestedDump.empty()) {
		names.push_back(RequestedDump);
		RequestedDump.clear();
	}
	if (DumpEvery <= 0) return names;
	const int step = dumpStep >= 0 ? dumpStep : PresentCount;
	if (step % DumpEvery != 0 || step == LastDumpStep) return names;
	LastDumpStep = step;
	char name[32];
	std::snprintf(name, sizeof(name), "%05d", step / DumpEvery);
	names.emplace_back(name);
	return names;
}

void Dump(SDL_Surface *pal, int dumpStep)
{
	for (const std::string &name : DumpNames(dumpStep))
		WriteDump(pal, name);
}

/**
 * Pipelining: with a renderer to show the frame, Present no longer composes it while the main thread waits. It copies what composing reads (the PalSurface and its palette, the provenance plane and what is kept behind its pixels, the effect
 * layers, the icons, the draws' notes: Snapshot, ComposeSource) and hands that to a thread of its own, which composes it while the main
 * thread draws the next frame; the next Present shows it. Each frame is composed exactly as before, and shown one present later: the frame
 * takes about the longer of drawing and composing instead of both. Without a renderer (dumps only, as the tests run) frames are composed in
 * place. What the main thread changes while a frame is composed is never what composing reads: images are let go of (Collect) and
 * Images grows past its room only once it is done (WaitForCompose), and a draw's outline is made anew only then.
 */

/** A frame handed to the pipeline's thread: copies of what composing it reads, and where it goes. */
struct Snapshot {
	std::vector<uint8_t> pixels;
	SDL_Surface *pal = nullptr; ///< over ``pixels``: the PalSurface's size and pitch, its palette's colours
	std::vector<PixelProvenance> plane, behind, behind2;
	std::vector<uint8_t> behindIdx, behind2Idx, blendLit;
	bool havePlane = false, haveBehind = false, haveBehind2 = false, haveBlendLit = false;
	ZoomCapture zoom; ///< the last ZoomLive copied (by its gen)
	std::vector<Overlay> overlays;
	std::vector<QueuedIcon> icons;
	std::unordered_map<uint32_t, uint8_t> drawLights;
	std::unordered_map<uint32_t, int16_t> drawFeet;
	std::unordered_map<uint32_t, CastGlow> drawGlows;
	std::unordered_map<uint32_t, uint8_t> drawLevels;
	std::unordered_map<uint32_t, uint8_t> blendAlphas;
	std::unordered_map<uint32_t, DrawOutlineInfo> drawOutlines;
	std::unordered_map<uint32_t, DrawTrnSpec> drawTrns;
	std::unordered_map<uint32_t, DrawLightSpec> drawLightSpecs;
	std::vector<PaletteRef> paletteRefs;
	uint32_t paletteRefsGen = 0;
	DynamicLightSnapshot dynLight;
	ComposeSource src;
	SDL_Texture *texture = nullptr; ///< the texture it is composed into (locked) or uploaded to (from Frame, when dumped)
	bool locked = false;
	uint32_t *buf = nullptr; ///< null: Frame
	int stride = 0;
	std::vector<std::string> dumps; ///< DumpNames
};

/** The pipeline's thread, and the frame it composes (``job``) or composed (``pending``, until FinishFrame). */
struct Pipeline {
	std::mutex mtx;
	std::condition_variable cv;
	bool job = false;
	bool stop = false;
	Snapshot snap;
	double phases[perf::PhaseCount] {}; ///< its compose phases' times (PhaseSink), added to the frame timers when the frame is shown
	bool pending = false;               ///< (main thread) a frame was handed over and not finished yet
	SDL_Texture *lastShown = nullptr;   ///< (main thread) the texture last shown: shown again while there is no newer frame
	std::thread thread;

	Pipeline()
	{
		GetComposePool(); // made first, so that it outlives this thread
		thread = std::thread([this]() { Loop(); });
	}

	void Loop()
	{
		for (;;) {
			{
				std::unique_lock<std::mutex> lk(mtx);
				cv.wait(lk, [&]() { return job || stop; });
				if (!job) return;
			}
			PhaseSink = phases;
			Compose(snap.pal, snap.buf, snap.stride);
			PhaseSink = nullptr;
			{
				const std::lock_guard<std::mutex> lk(mtx);
				job = false;
			}
			cv.notify_all();
		}
	}

	void Kick()
	{
		{
			const std::lock_guard<std::mutex> lk(mtx);
			job = true;
		}
		cv.notify_all();
		pending = true;
	}

	void Wait()
	{
		std::unique_lock<std::mutex> lk(mtx);
		cv.wait(lk, [&]() { return !job; });
	}

	~Pipeline()
	{
		Wait();
		{
			const std::lock_guard<std::mutex> lk(mtx);
			stop = true;
		}
		cv.notify_all();
		thread.join();
		if (pending && snap.pal != nullptr) { // (the game ended without Flush: its last frame's dumps all the same)
			for (const std::string &name : snap.dumps)
				WriteDump(snap.pal, name);
		}
	}
};

Pipeline *ThePipeline = nullptr; ///< made at the first pipelined present

Pipeline &GetPipeline()
{
	static Pipeline pipeline;
	ThePipeline = &pipeline;
	return pipeline;
}

/** SnapshotRows' target (set while the copy runs). */
Snapshot *SnapshotTarget = nullptr;

/**
 * The rows ``y0`` to ``y1`` of the PalSurface ``live`` and of the plane and what is kept behind its pixels, copied into SnapshotTarget; the
 * plane's pixels drawn before the game view was drawn anew are cleared first, as composing it in place (PrepareRows) clears them.
 */
void SnapshotRows(SDL_Surface *live, int y0, int y1)
{
	Snapshot &snap = *SnapshotTarget;
	const auto pitch = static_cast<size_t>(live->pitch);
	const size_t from = static_cast<size_t>(y0) * pitch, to = static_cast<size_t>(y1) * pitch;
	std::memcpy(snap.pixels.data() + from, static_cast<const uint8_t *>(live->pixels) + from, to - from);
	if (!snap.havePlane) return;
	for (int y = y0; y < y1; ++y) {
		const size_t row = static_cast<size_t>(y) * pitch;
		PixelProvenance *live = &Plane[row];
		PixelProvenance *copy = &snap.plane[row];
		if (y < ViewY0 || y >= ViewY1 || ViewX0 >= ViewX1) {
			std::copy(live, live + pitch, copy);
			continue;
		}
		std::copy(live, live + ViewX0, copy);
		for (int x = ViewX0; x < ViewX1; ++x) {
			PixelProvenance &p = live[x];
			if (p.image != 0 && Stale(p, x, y)) p = {};
			copy[x] = p;
		}
		std::copy(live + ViewX1, live + pitch, copy + ViewX1);
	}
	if (snap.haveBehind) {
		std::copy(BehindProv.begin() + from, BehindProv.begin() + to, snap.behind.begin() + from);
		std::copy(BehindIdx.begin() + from, BehindIdx.begin() + to, snap.behindIdx.begin() + from);
	}
	if (snap.haveBehind2) {
		std::copy(Behind2Prov.begin() + from, Behind2Prov.begin() + to, snap.behind2.begin() + from);
		std::copy(Behind2Idx.begin() + from, Behind2Idx.begin() + to, snap.behind2Idx.begin() + from);
	}
	if (snap.haveBlendLit) std::copy(BlendLit.begin() + from, BlendLit.begin() + to, snap.blendLit.begin() + from);
}

/** Copies what composing the PalSurface ``live`` reads into ``snap`` (main thread; the compose threads idle). */
void TakeSnapshot(Snapshot &snap, SDL_Surface *live)
{
	if (snap.pal == nullptr || snap.pal->w != live->w || snap.pal->h != live->h || snap.pal->pitch != live->pitch) {
		if (snap.pal != nullptr) SDL_FreeSurface(snap.pal);
		snap.pixels.assign(static_cast<size_t>(live->pitch) * live->h, 0);
		snap.pal = SDL_CreateRGBSurfaceWithFormatFrom(snap.pixels.data(), live->w, live->h, 8, live->pitch, SDL_PIXELFORMAT_INDEX8);
	}
	const SDL_Palette *palette = live->format->palette;
	SDL_SetPaletteColors(snap.pal->format->palette, palette->colors, 0, std::min(palette->ncolors, snap.pal->format->palette->ncolors));
	const ComposeSource live0 = LiveSource();
	snap.havePlane = !Plane.empty() && PlanePitch == live->pitch && PlaneHeight == live->h;
	snap.haveBehind = snap.havePlane && live0.behind != nullptr;
	snap.haveBehind2 = snap.havePlane && live0.behind2 != nullptr;
	snap.haveBlendLit = snap.havePlane && live0.blendLit != nullptr;
	const auto fit = [](auto &v, size_t n, bool want) {
		if (!want) return;
		if (v.size() != n) v.resize(n);
	};
	fit(snap.plane, Plane.size(), snap.havePlane);
	fit(snap.behind, Plane.size(), snap.haveBehind);
	fit(snap.behindIdx, Plane.size(), snap.haveBehind);
	fit(snap.behind2, Plane.size(), snap.haveBehind2);
	fit(snap.behind2Idx, Plane.size(), snap.haveBehind2);
	fit(snap.blendLit, Plane.size(), snap.haveBlendLit);
	ComposePool &pool = GetComposePool();
	SnapshotTarget = &snap;
	pool.Dispatch(4, live, nullptr, 0, (live->h + pool.numThreads - 1) / pool.numThreads, false);
	SnapshotTarget = nullptr;
	snap.overlays = Overlays;
	snap.icons = std::move(QueuedIcons);
	QueuedIcons.clear();
	snap.drawLights = DrawLights;
	snap.drawFeet = DrawFeet;
	snap.drawGlows = DrawGlows;
	snap.drawLevels = DrawLevels;
	snap.blendAlphas = BlendAlphas;
	snap.drawOutlines = DrawOutlines;
	snap.drawTrns = DrawTrnSpecs;
	snap.drawLightSpecs = DrawLightSpecs;
	snap.paletteRefs = LivePaletteRefs;
	snap.paletteRefsGen = live0.paletteRefsGen;
	snap.dynLight.camTx = LiveDynLight.camTx;
	snap.dynLight.camTy = LiveDynLight.camTy;
	snap.dynLight.camCx = LiveDynLight.camCx;
	snap.dynLight.camCy = LiveDynLight.camCy;
	snap.dynLight.viewTransformValid = LiveDynLight.viewTransformValid;
	snap.dynLight.viewIsTown = LiveDynLight.viewIsTown;
	snap.dynLight.viewFrameTick = LiveDynLight.viewFrameTick;
	snap.dynLight.lights = LiveDynLight.lights;
	snap.dynLight.casters = LiveDynLight.casters;
	snap.dynLight.dungeonLightGrid = LiveDynLight.dungeonLightGrid;
	snap.dynLight.dungeonLightW = LiveDynLight.dungeonLightW;
	snap.dynLight.dungeonLightH = LiveDynLight.dungeonLightH;
	snap.dynLight.regionGrid = LiveDynLight.regionGrid;
	snap.dynLight.regionW = LiveDynLight.regionW;
	snap.dynLight.regionH = LiveDynLight.regionH;
	if (LightTablesBegin != nullptr && LightTablesEnd > LightTablesBegin) {
		const size_t n = std::min(static_cast<size_t>(LightTablesEnd - LightTablesBegin), LiveDynLight.lightTables.size());
		std::copy_n(LightTablesBegin, n, LiveDynLight.lightTables.begin());
		LiveDynLight.lightTableBytes = n;
		LiveDynLight.haveLightTables = true;
	}
	snap.dynLight.lightTables = LiveDynLight.lightTables;
	snap.dynLight.lightTableBytes = LiveDynLight.lightTableBytes;
	snap.dynLight.haveLightTables = LiveDynLight.haveLightTables;
	if (snap.dynLight.occlusionGeneration != LiveDynLight.occlusionGeneration || snap.dynLight.occlusionW != LiveDynLight.occlusionW || snap.dynLight.occlusionH != LiveDynLight.occlusionH) {
		snap.dynLight.occlusionGrid = LiveDynLight.occlusionGrid;
		snap.dynLight.occlusionW = LiveDynLight.occlusionW;
		snap.dynLight.occlusionH = LiveDynLight.occlusionH;
		snap.dynLight.occlusionGeneration = LiveDynLight.occlusionGeneration;
	}
	if (snap.zoom.gen != ZoomLive.gen) CopyZoom(snap.zoom, ZoomLive);
	ComposeSource &s = snap.src;
	s = live0;
	s.zoom = &snap.zoom;
	s.dynLight = &snap.dynLight;
	s.plane = snap.havePlane ? snap.plane.data() : nullptr;
	s.behind = snap.haveBehind ? snap.behind.data() : nullptr;
	s.behindIdx = snap.haveBehind ? snap.behindIdx.data() : nullptr;
	s.behind2 = snap.haveBehind2 ? snap.behind2.data() : nullptr;
	s.behind2Idx = snap.haveBehind2 ? snap.behind2Idx.data() : nullptr;
	s.blendLit = snap.haveBlendLit ? snap.blendLit.data() : nullptr;
	s.overlays = &snap.overlays;
	s.icons = &snap.icons;
	s.drawLights = &snap.drawLights;
	s.drawFeet = &snap.drawFeet;
	s.drawGlows = &snap.drawGlows;
	s.drawLevels = &snap.drawLevels;
	s.blendAlphas = &snap.blendAlphas;
	s.drawOutlines = &snap.drawOutlines;
	s.drawTrns = &snap.drawTrns;
	s.drawLightSpecs = &snap.drawLightSpecs;
	s.paletteRefs = &snap.paletteRefs;
	s.paletteRefsGen = snap.paletteRefsGen;
}

/**
 * The frame handed to the pipeline's thread at the last present, once composed: its dumps written, its texture unlocked (or uploaded from
 * Frame). Returns that texture, to be shown. Main thread.
 */
SDL_Texture *FinishFrame()
{
	Pipeline &pipe = GetPipeline();
	{
		const perf::Timer timer(perf::Wait);
		pipe.Wait();
	}
	pipe.pending = false;
	if (perf::On) {
		for (int ph = 0; ph < perf::PhaseCount; ++ph) {
			if (pipe.phases[ph] != 0) perf::AddMs(static_cast<perf::Phase>(ph), pipe.phases[ph]);
			pipe.phases[ph] = 0;
		}
	}
	Snapshot &snap = pipe.snap;
	if (!snap.dumps.empty()) {
		const perf::Timer timer(perf::Dump);
		for (const std::string &name : snap.dumps)
			WriteDump(snap.pal, name);
		snap.dumps.clear();
	}
	SDL_Texture *texture = snap.texture;
	if (texture != nullptr) {
		const perf::Timer timer(perf::Upload);
		if (snap.locked)
			SDL_UnlockTexture(texture);
		else
			SDL_UpdateTexture(texture, nullptr, Frame.data(), snap.pal->w * Scale * 4);
	}
	snap.texture = nullptr;
	snap.locked = false;
	return texture;
}

/** Waits until the frame the pipeline's thread composes is composed (main thread, before changing what it reads). */
void WaitForCompose()
{
	if (ThePipeline == nullptr || !ThePipeline->pending || !OnMainThread()) return;
	const perf::Timer timer(perf::Wait);
	ThePipeline->Wait();
}

/** Finishes the frame the pipeline's thread composes, if any (FinishFrame), without showing it. */
void FlushPipeline()
{
	if (ThePipeline == nullptr || !ThePipeline->pending) return;
	FinishFrame();
	ThePipeline->lastShown = nullptr;
}

} // namespace

bool Enabled()
{
	return Active;
}

bool HasCursorArt()
{
	return Active && Manifest.count("sprite/data/inv/objcurs/0.0.png") != 0;
}

namespace {
/** "zombie\\zombie" -> "monsters/zombie/zombie": a monster's sprite path as the pack's "light" lines name it. */
std::string LightBody(std::string_view spritePath)
{
	std::string body = "monsters/";
	for (const char c : spritePath)
		body += c == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return body;
}
} // namespace

int MonsterLight(std::string_view spritePath, std::string_view trnFile)
{
	if (!Active || MonsterLights.empty() || spritePath.empty()) return 0;
	const std::string body = LightBody(spritePath);
	if (!trnFile.empty()) {
		const auto own = MonsterLights.find(body + "@" + TrnStem(trnFile));
		if (own != MonsterLights.end()) return own->second;
	}
	const auto it = MonsterLights.find(body);
	return it != MonsterLights.end() ? it->second : 0;
}

int UniqueMonsterLight(std::string_view spritePath, std::string_view trnFile, std::string_view uniqueTrn, std::string_view uniqueName)
{
	if (!Active || MonsterLights.empty() || spritePath.empty() || uniqueTrn.empty()) return 0;
	// The keys of his own art (SpriteScope): the type's swap ("" for none), "+" his TRN, and his slug when he has one
	const std::string shared = LightBody(spritePath) + "@" + (trnFile.empty() ? std::string() : TrnStem(trnFile)) + "+" + TrnStem(uniqueTrn);
	if (const std::string slug = NameSlug(uniqueName); !slug.empty()) {
		const auto own = MonsterLights.find(shared + "~" + slug);
		if (own != MonsterLights.end()) return own->second;
	}
	const auto it = MonsterLights.find(shared);
	return it != MonsterLights.end() ? it->second : 0;
}

MonsterGlow TypeGlow(std::string_view spritePath, std::string_view trnFile)
{
	if (!Active || MonsterGlows.empty() || spritePath.empty()) return {};
	const auto it = MonsterGlows.find(trnFile.empty() ? LightBody(spritePath) : LightBody(spritePath) + "@" + TrnStem(trnFile));
	return it != MonsterGlows.end() ? it->second : MonsterGlow {};
}

MonsterGlow UniqueGlow(std::string_view spritePath, std::string_view trnFile, std::string_view uniqueTrn, std::string_view uniqueName)
{
	if (!Active || MonsterGlows.empty() || spritePath.empty()) return {};
	if (!uniqueTrn.empty()) {
		const std::string shared = LightBody(spritePath) + "@" + (trnFile.empty() ? std::string() : TrnStem(trnFile)) + "+" + TrnStem(uniqueTrn);
		if (const std::string slug = NameSlug(uniqueName); !slug.empty()) {
			const auto own = MonsterGlows.find(shared + "~" + slug);
			if (own != MonsterGlows.end()) return own->second;
		}
		const auto it = MonsterGlows.find(shared);
		if (it != MonsterGlows.end()) return it->second;
	}
	return TypeGlow(spritePath, trnFile);
}

namespace {
std::string ConfiguredPack; ///< SetPackPath
} // namespace

void SetPackPath(std::string_view path, std::string_view base)
{
	ConfiguredPack.clear();
	if (path.empty()) return;
	if (IsAbsolutePath(path) || base.empty()) {
		ConfiguredPack = std::string(path);
		return;
	}
	ConfiguredPack = std::string(base);
	if (ConfiguredPack.back() != '/' && ConfiguredPack.back() != '\\') ConfiguredPack += '/';
	ConfiguredPack += path;
}

std::string PackPath()
{
	const char *env = std::getenv("DEVILUTIONX_HD_PACK");
	if (env != nullptr && *env != '\0') return env;
	return ConfiguredPack;
}

int PackScale()
{
	const std::string dir = PackPath();
	if (!Supported || dir.empty()) return 1;
	OpenPack(dir);
	std::vector<uint8_t> text;
	if (!ReadPackFile("hd.txt", text)) return 1;
	std::istringstream index(std::string(text.begin(), text.end()));
	std::string line;
	while (std::getline(index, line)) {
		std::istringstream words(line);
		std::string kind;
		int scale = 0;
		if (words >> kind >> scale && kind == "scale") return std::clamp(scale, 1, 8);
	}
	return 1;
}

namespace {
/** The rule "a" (anything else: off), with its strength. */
void SetMinBright(std::string_view mode, double strength)
{
	MinBright = mode == "a" ? static_cast<float>(std::clamp(strength, 0.0, 1.0)) : 0;
}

/** Just enough JSON for a held folder's render.json: "sprites" at the top, each {"dirs": [...], "frames": n}; everything else skipped. */
class HeldJson {
public:
	explicit HeldJson(const std::string &text)
	    : s(text)
	{
	}

	bool Read(std::unordered_map<std::string, HeldKit> &kits)
	{
		bool ok = Object([&](const std::string &key) {
			if (key != "sprites") return Skip();
			return Object([&](const std::string &path) {
				HeldKit kit;
				const bool read = Object([&](const std::string &field) {
					if (field == "frames") {
						const long n = Number();
						if (n < 0) return false;
						kit.frames = static_cast<uint16_t>(std::min(n, 4096L));
						return true;
					}
					if (field != "dirs") return Skip();
					return Array([&]() {
						const long d = Number();
						if (d < 0) return false;
						if (d < 8) kit.dirs |= static_cast<uint8_t>(1U << d);
						return true;
					});
				});
				if (!read) return false;
				// a path the game loads hero art from, nothing that leaves the folder
				if (path.compare(0, 7, "plrgfx/") == 0 && path.find("..") == std::string::npos && path.find('\\') == std::string::npos && kit.dirs != 0 && kit.frames != 0)
					kits[path] = kit;
				return true;
			});
		});
		return ok;
	}

private:
	const std::string &s;
	size_t i = 0;

	void Space()
	{
		while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i])) != 0)
			++i;
	}

	bool Is(char c)
	{
		Space();
		if (i < s.size() && s[i] == c) {
			++i;
			return true;
		}
		return false;
	}

	bool String(std::string *out)
	{
		if (!Is('"')) return false;
		while (i < s.size() && s[i] != '"') {
			if (s[i] == '\\') ++i; // an escape: the names that matter here have none
			if (i < s.size() && out != nullptr) out->push_back(s[i]);
			++i;
		}
		return i++ < s.size();
	}

	long Number()
	{
		Space();
		const char *begin = s.c_str() + i;
		char *end = nullptr;
		const long n = std::strtol(begin, &end, 10);
		if (end == begin) return -1;
		i += end - begin;
		while (i < s.size() && (std::isdigit(static_cast<unsigned char>(s[i])) != 0 || s[i] == '.' || s[i] == 'e' || s[i] == 'E' || s[i] == '+' || s[i] == '-'))
			++i;
		return n;
	}

	template <typename Field>
	bool Object(const Field &field)
	{
		if (!Is('{')) return false;
		if (Is('}')) return true;
		do {
			std::string key;
			if (!String(&key) || !Is(':') || !field(key)) return false;
		} while (Is(','));
		return Is('}');
	}

	template <typename Element>
	bool Array(const Element &element)
	{
		if (!Is('[')) return false;
		if (Is(']')) return true;
		do {
			if (!element()) return false;
		} while (Is(','));
		return Is(']');
	}

	bool Skip()
	{
		Space();
		if (i >= s.size()) return false;
		if (s[i] == '{') return Object([this](const std::string &) { return Skip(); });
		if (s[i] == '[') return Array([this]() { return Skip(); });
		if (s[i] == '"') return String(nullptr);
		const size_t start = i;
		while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']' && std::isspace(static_cast<unsigned char>(s[i])) == 0)
			++i;
		return i > start;
	}
};

/**
 * Reads the folders under ``folder``'s dir (see "layers <dir>" in hd.hpp): each one's render.json, which says what frames it has. ``line`` is
 * its hd.txt line, ``override`` its environment variable (set: it wins, empty: none).
 */
void LoadHeroArt(HeroArtFolder &folder, std::string line, const char *override)
{
	folder.dir.clear();
	folder.rel.clear();
	folder.kits.clear();
	folder.kitCount = 0;
	if (const char *dir = std::getenv(override); dir != nullptr) line = dir;
	if (line.empty()) return;
	const bool absolute = IsAbsolutePath(line);
	folder.dir = absolute ? line : PackDir + "/" + line;
	while (folder.dir.size() > 1 && (folder.dir.back() == '/' || folder.dir.back() == '\\'))
		folder.dir.pop_back();
	if (!absolute) {
		folder.rel = line;
		while (folder.rel.compare(0, 2, "./") == 0)
			folder.rel.erase(0, 2);
		while (!folder.rel.empty() && (folder.rel.back() == '/' || folder.rel.back() == '\\'))
			folder.rel.pop_back();
		if (folder.rel.empty() || folder.rel == ".") folder.dir.clear(); // the pack itself isn't a folder of hero art
		if (folder.dir.empty()) return;
	}
	if (HeldPalette.empty()) {
		for (const auto &[file, palette] : Manifest) {
			if (file.compare(0, 14, "sprite/plrgfx/") != 0) continue;
			HeldPalette = palette;
			break;
		}
	}
	uint32_t items = 0;
	std::vector<std::string> keys;
	if (LooseFiles || absolute) keys = ListDirectories(folder.dir.c_str());
	if (!absolute) {
		for (const auto &archive : Archives)
			archive->ListDirectories(folder.rel, keys);
	}
	std::sort(keys.begin(), keys.end());
	keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
	for (const std::string &key : keys) {
		if (key.empty() || key[0] == '.' || key.find_first_of("/\\") != std::string::npos) continue;
		std::vector<uint8_t> json;
		if (!ReadPackFile(folder.prefix + key + "/render.json", json)) continue; // unfinished (the renderer writes render.json last)
		const std::string text(json.begin(), json.end());
		std::unordered_map<std::string, HeldKit> kits;
		if (!HeldJson(text).Read(kits)) {
			LogError("HD: can't read {}/{}/render.json", folder.dir, key);
			continue;
		}
		if (kits.empty()) continue;
		for (const auto &[path, kit] : kits)
			ArtStems.insert("sprite/" + path); // the game's sprites of that file are registered (RegisterSpriteList) even without art of the set's
		folder.kitCount += static_cast<uint32_t>(kits.size());
		folder.kits[key] = std::move(kits);
		++items;
	}
	LogInfo("HD: {} art of {} keys ({} sprite files) in {}", folder.prefix.substr(0, folder.prefix.size() - 1), items, folder.kitCount, folder.dir);
}
} // namespace

void PreloadTileset(std::string_view name, int rows);
void PreloadRegisteredSprites(const std::string &stem, ClxSpriteListOrSheet sprites, const std::string *swap = nullptr);
namespace {
void CancelPreloads();
} // namespace

void Init()
{
	CancelPreloads(); // (they read what loading a pack replaces)
	++PackGeneration;
	const std::string dir = PackPath();
	if (!Supported || dir.empty()) return;
	FlushPipeline(); // (the frame being composed reads what loading a pack replaces)
	const auto initStart = std::chrono::steady_clock::now();
	OpenPack(dir);
	std::vector<uint8_t> text;
	if (!ReadPackFile("hd.txt", text)) {
		LogError("HD: no hd.txt in {}", PackDir);
		return;
	}
	std::istringstream index(std::string(text.begin(), text.end()));
	std::string line;
	std::string layers;
	PackIcons.clear();
	QueuedIcons.clear();
	MonsterLights.clear();
	MonsterGlows.clear();
	MinBright = 0;
	TilePeriods.clear();
	TileHashes.clear();
	PropFloorLines.clear();
	LookTables.clear();
	++LooksGeneration;
	{
		const std::lock_guard<std::mutex> lock(LooksAheadMutex);
		for (auto &[file, made] : LooksAhead)
			Unload(made.second);
		LooksAhead.clear();
	}
	{
		const std::lock_guard<std::mutex> lock(RefLutMutex);
		RefLuts.clear();
	}
	PaletteGradeCache.clear();
	GradesGen = 0;
	{
		const std::lock_guard<std::mutex> lock(ImagesMutex);
		PaletteKeys.clear();
		PaletteRefs.clear();
		++PaletteRefsGen;
		PaletteCount = 0;
		PropsTileset.clear(); // read again at the next SetTileset
		Props.clear();
		PropFlags.clear();
		PropOwn.clear();
		PropFeetNow.clear();
		PropsNow = false;
	}
	BudgetBytes = DefaultBudgetMb << 20;
	while (std::getline(index, line)) {
		std::istringstream words(line);
		std::string kind;
		words >> kind;
		if (kind == "scale") {
			words >> Scale;
		} else if (kind == "minbright") {
			std::string mode;
			double strength = 0;
			words >> mode >> strength;
			SetMinBright(mode, strength);
		} else if (kind == "image") {
			std::string file, palette;
			words >> file >> palette;
			Manifest[file] = palette == "-" ? "" : palette;
		} else if (kind == "light") {
			std::string who;
			int radius = 0;
			if (words >> who >> radius && radius > 0) MonsterLights[who] = std::min(radius, 15);
		} else if (kind == "glow") {
			std::string who;
			MonsterGlow glow;
			if (words >> who >> glow.radius >> glow.r >> glow.g >> glow.b >> glow.intensity && glow.radius > 0 && glow.intensity > 0) {
				glow.radius = std::min(glow.radius, 15.0f);
				glow.r = std::clamp(glow.r, 0.0f, 1.0f);
				glow.g = std::clamp(glow.g, 0.0f, 1.0f);
				glow.b = std::clamp(glow.b, 0.0f, 1.0f);
				glow.intensity = std::min(glow.intensity, 4.0f);
				MonsterGlows[who] = glow;
			}
		} else if (kind == "memory") {
			double mb = 0;
			if (words >> mb) BudgetBytes = static_cast<size_t>(std::max(0.0, mb) * (1 << 20));
		} else if (kind == "tileperiod" || kind == "tilehash") {
			std::string tileset;
			int n = 0;
			if (words >> tileset >> n && n > 0) (kind == "tileperiod" ? TilePeriods : TileHashes)[tileset] = n;
		} else if (kind == "propfloor") {
			std::string tileset, range;
			words >> tileset;
			while (words >> range) {
				int a = -1, b = -1;
				const size_t dash = range.find('-');
				a = std::atoi(range.c_str());
				b = dash == std::string::npos ? a : std::atoi(range.c_str() + dash + 1);
				if (a >= 0 && b >= a && b < 65536) PropFloorLines[tileset].emplace_back(a, b);
			}
		} else if (kind == "layers") {
			words >> layers;
		} else if (kind == "look") {
			std::string family, slotName, key;
			if (words >> family >> slotName) {
				LookSlot slot { slotName, {}, {} };
				while (words >> key) {
					const size_t colon = key.find(':');
					const long weight = colon == std::string::npos ? 1 : std::strtol(key.c_str() + colon + 1, nullptr, 10);
					key.resize(std::min(colon, key.size()));
					if (key.empty() || key.find_first_of("./") != std::string::npos || weight <= 0) continue;
					slot.keys.push_back(key);
					slot.weights.push_back(static_cast<uint32_t>(std::min<long>(weight, 1 << 16)));
				}
				if (!slot.keys.empty()) LookTables[family].push_back(std::move(slot));
			}
		} else if (!kind.empty() && kind[0] != '#') {
			LogWarn("HD: ignoring unknown hd.txt directive '{}'", kind);
		}
	}
	Scale = std::clamp(Scale, 1, 8);
	ManifestOrder.clear();
	ManifestOrder.reserve(Manifest.size());
	for (const ManifestEntry &entry : Manifest)
		ManifestOrder.push_back(&entry);
	std::sort(ManifestOrder.begin(), ManifestOrder.end(), [](const ManifestEntry *a, const ManifestEntry *b) { return a->first < b->first; });
	Images.reserve(Manifest.size() + 1 + HeldImageCount);
	ItemUniqueNames.clear();
	ItemUniqueArts.clear();
	++ItemUniqueGeneration;
	for (const auto &[file, palette] : Manifest) {
		if (file.rfind("sprite/", 0) != 0) continue;
		std::string stem = file.substr(0, file.rfind('/'));
		const size_t swap = stem.find_first_of("@%", stem.rfind('/')); // (a swap's "@<swap>", a look's piece "%body" / "%<slot>.<key>")
		if (swap != std::string::npos) {
			if (stem.size() > swap + 6 && stem[swap + 1] == 'c' && stem[swap + 5] == '~') ItemUniqueNames.insert(stem.substr(swap + 1)); // "@c057~<slug>"
			ArtStems.insert(stem);                                                                                                       // files registered under an "@" name of their own: Hellfire's menu files ("ui_art/heros@hf", load_pcx.cpp)
			stem.resize(swap);
		}
		ArtStems.insert(std::move(stem));
	}
	{
		const std::lock_guard<std::mutex> lock(ImagesMutex);
		LayerFolder.dir.clear();
		LayerFolder.rel.clear();
		LayerFolder.kits.clear();
		LayerFolder.kitCount = 0;
		HeldBy.clear();
		++HeldGeneration;
	}
	HeldPalette.clear();
	LoadHeroArt(LayerFolder, layers, "DEVILUTIONX_HD_LAYERS");
	if (const char *dump = std::getenv("DEVILUTIONX_HD_DUMP"); dump != nullptr) {
		DumpDir = dump;
		const char *every = std::getenv("DEVILUTIONX_HD_DUMP_EVERY");
		DumpEvery = every != nullptr ? std::max(0, std::atoi(every)) : 60;
		DumpIds = std::getenv("DEVILUTIONX_HD_DUMP_IDS") != nullptr;
	}
	if (const char *floor = std::getenv("DEVILUTIONX_HD_MINBRIGHT"); floor != nullptr && *floor != '\0') {
		const std::string text = floor;
		const size_t colon = text.find(':');
		SetMinBright(text.substr(0, colon), colon == std::string::npos ? 0 : std::atof(text.c_str() + colon + 1));
	}
	FloorFadeFrom = 4;
	FloorFadeTo = 6;
	if (const char *fade = std::getenv("DEVILUTIONX_HD_MINBRIGHT_FADE"); fade != nullptr && *fade != '\0') {
		const std::string text = fade;
		const size_t colon = text.find(':');
		if (colon != std::string::npos) {
			FloorFadeFrom = std::clamp(std::atoi(text.c_str()), 0, 15);
			FloorFadeTo = std::clamp(std::atoi(text.c_str() + colon + 1), FloorFadeFrom + 1, 16);
		}
	}
	if (MinBright > 0)
		LogInfo("HD: minimum brightness for monsters, {} (full to light {}, none from {})", MinBright, FloorFadeFrom, FloorFadeTo);
	CollectEvery = 30;
	if (const char *every = std::getenv("DEVILUTIONX_HD_COLLECT_EVERY"); every != nullptr && *every != '\0') CollectEvery = static_cast<uint32_t>(std::max(1, std::atoi(every)));
	PreloadThreads = std::clamp<size_t>(std::thread::hardware_concurrency() / 2, 1, 8);
	if (const char *threads = std::getenv("DEVILUTIONX_HD_PRELOAD_THREADS"); threads != nullptr && *threads != '\0') PreloadThreads = static_cast<size_t>(std::clamp(std::atoi(threads), 1, 64));
	DecodeThreads = 2;
	if (const char *threads = std::getenv("DEVILUTIONX_HD_DECODE_THREADS"); threads != nullptr && *threads != '\0') DecodeThreads = static_cast<size_t>(std::clamp(std::atoi(threads), 1, 16));
	{
		const std::lock_guard<std::mutex> lock(ImagesMutex);
		for (HdImage &img : Images)
			img.failed = false;
	}
	LevelSwitch = false;
	LowMemoryBytes = uint64_t { 1536 } << 20;
	if (const char *low = std::getenv("DEVILUTIONX_HD_LOW_MEMORY_MB"); low != nullptr && *low != '\0') LowMemoryBytes = static_cast<uint64_t>(std::max(0.0, std::atof(low)) * (1 << 20));
	if (const char *budget = std::getenv("DEVILUTIONX_HD_MEMORY_MB"); budget != nullptr && *budget != '\0') BudgetBytes = static_cast<size_t>(std::max(0.0, std::atof(budget)) * (1 << 20));
	if (const char *log = std::getenv("DEVILUTIONX_HD_MEMLOG"); log != nullptr) MemLog = log;
	if (const char *threads = std::getenv("DEVILUTIONX_HD_COMPOSE_THREADS"); threads != nullptr && *threads != '\0') ComposeThreads = std::max(0, std::atoi(threads));
	Active = true;
	{
		// a level may have set its tileset before the pack loaded (or another pack): its props are this pack's
		const std::lock_guard<std::mutex> lock(ImagesMutex);
		PropsTileset = Tileset + "/" + std::to_string(TilesetRows);
		ReadProps(Tileset, TilesetRows);
	}
	PreloadTileset(Tileset, TilesetRows);
	SurfaceBlitHook = &CopyProvenance;
	if (ClxFreeHook == nullptr) {
		ClxFreeHook = [](const uint8_t *data) { ForgetSprites(data); };
		std::atexit([]() { ClxFreeHook = nullptr; }); // sprite data freed at exit may outlive the maps here
	}
	LogInfo("HD: pack {} ({} images, {} archives{}, {}x)", PackDir, Manifest.size(), Archives.size(), LooseFiles ? " under its loose files" : "", Scale);
	LogInfo("HD: pack read in {:.0f} ms", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - initStart).count());
	LogInfo("HD: idle art bounded at {} MB", BudgetBytes >> 20);
}

void Flush()
{
	FlushPipeline();
}

void Shutdown()
{
	CancelPreloads();
	FlushPipeline();
}

namespace {

/** RegisterSprites; a monster type's sprites (``swap``: its TRN's name, "" for none) preload only the art of its own swap. */
void RegisterAndPreload(std::string_view path, ClxSpriteListOrSheet sprites, const void *owner, const std::string *swap)
{
	if (!Active) return;
	if (sprites.isSheet()) {
		const ClxSpriteSheet sheet = sprites.sheet();
		for (uint16_t g = 0; g < sheet.numLists(); ++g)
			RegisterSpriteList(path, g, sheet[g], owner != nullptr ? owner : sheet.data());
	} else {
		RegisterSpriteList(path, 0, sprites.list(), owner);
	}
	{
		const std::string stem = "sprite/" + NormalizePath(path);
		if (stem.compare(0, 16, "sprite/monsters/") == 0
		    || stem.compare(0, 15, "sprite/towners/") == 0
		    || stem.compare(0, 15, "sprite/objects/") == 0
		    || stem.compare(0, 16, "sprite/missiles/") == 0) {
			PreloadRegisteredSprites(stem, sprites, swap);
		}
	}
}

} // namespace

void RegisterSprites(std::string_view path, ClxSpriteListOrSheet sprites, const void *owner)
{
	RegisterAndPreload(path, sprites, owner, nullptr);
}

void RegisterMonsterSprites(std::string_view path, ClxSpriteListOrSheet sprites, const void *owner, std::string_view trnFile)
{
	const std::string swap = trnFile.empty() ? std::string() : TrnStem(trnFile);
	RegisterAndPreload(path, sprites, owner, &swap);
}

void RegisterSpriteList(std::string_view path, uint16_t group, ClxSpriteList list, const void *owner)
{
	if (!Active) return;
	if (owner == nullptr) owner = list.data();
	const std::string stem = "sprite/" + NormalizePath(path);
	const bool art = ArtStems.count(stem) != 0;
	const std::lock_guard<std::mutex> lock(ImagesMutex);
	for (uint32_t f = 0; f < list.numSprites(); ++f) {
		const ClxSprite sprite = list[f];
		if (sprite.width() == 0 || sprite.height() == 0) continue;
		const auto found = Sprites.find(sprite.pixelData());
		if (found != Sprites.end()) { // a buffer reused at the same address (one freed without telling, as before ClxFreeHook)
			LetGoOf(found->second);
			if (!art) Sprites.erase(found);
		}
		if (!art) {
			BareSprites[sprite.pixelData()] = { stem, "/" + std::to_string(group) + "." + std::to_string(f) + ".png", Checksum(sprite), owner };
			BareOwners[owner].push_back(sprite.pixelData());
			continue;
		}
		BareSprites.erase(sprite.pixelData());
		SpriteEntry &entry = Sprites[sprite.pixelData()];
		entry = SpriteEntry {};
		entry.stem = stem;
		entry.frame = "/" + std::to_string(group) + "." + std::to_string(f) + ".png";
		entry.check = Checksum(sprite);
		entry.w = sprite.width();
		entry.h = sprite.height();
		entry.owner = owner;
		Owners[owner].push_back(sprite.pixelData());
	}
}

void ForgetSprites(const void *owner)
{
	if (!Active || owner == nullptr) return;
	const std::lock_guard<std::mutex> lock(ImagesMutex);
	if (const auto bare = BareOwners.find(owner); bare != BareOwners.end()) {
		for (const uint8_t *key : bare->second) {
			const auto entry = BareSprites.find(key);
			if (entry != BareSprites.end() && entry->second.owner == owner) BareSprites.erase(entry);
		}
		BareOwners.erase(bare);
	}
	const auto found = Owners.find(owner);
	if (found == Owners.end()) return;
	for (const uint8_t *key : found->second) {
		const auto entry = Sprites.find(key);
		if (entry == Sprites.end() || entry->second.owner != owner) continue; // registered again since, for data of its own
		LetGoOf(entry->second);
		Sprites.erase(entry);
	}
	Owners.erase(found);
	AheadOwners.erase(owner);
}

MemoryUse Memory()
{
	const std::lock_guard<std::mutex> lock(ImagesMutex);
	MemoryUse use;
	use.bytes = ResidentBytes;
	use.peak = PeakBytes;
	use.loads = LoadCount;
	use.unloads = UnloadCount;
	for (const HdImage &img : Images) {
		use.images += img.resident ? 1 : 0;
		use.indexed += img.resident && !img.idx.empty() ? 1 : 0;
	}
	return use;
}

MemoryUse Memory(std::string_view file)
{
	const std::lock_guard<std::mutex> lock(ImagesMutex);
	MemoryUse use;
	const auto found = ImageIds.find(std::string(file));
	if (found == ImageIds.end() || found->second == 0 || !Images[found->second].resident) return use;
	const HdImage &img = Images[found->second];
	use.bytes = img.bytes;
	use.images = 1;
	use.indexed = img.idx.empty() ? 0 : 1;
	return use;
}

bool Loaded(std::string_view file)
{
	const std::lock_guard<std::mutex> lock(ImagesMutex);
	const auto found = ImageIds.find(std::string(file));
	return found != ImageIds.end() && found->second != 0 && Images[found->second].resident;
}

void BeforeRecolour(ClxSprite sprite, const uint8_t * /*trn*/)
{
	if (!Active) return;
	const std::lock_guard<std::mutex> lock(ImagesMutex);
	const auto found = Sprites.find(sprite.pixelData());
	if (found == Sprites.end() || found->second.check != Checksum(sprite)) return;
	SpriteEntry &entry = found->second;
	entry.pending = true;
	if (entry.swapArt) { // recoloured again: its swap's art no longer shows it
		entry.swapArt = false;
		entry.recolour.clear();
	} else if (!RecolourName.empty() && entry.recolour.empty()) {
		entry.recolour = RecolourName;
		entry.swapArt = Manifest.count(entry.Key(RecolourName)) != 0;
	}
}

void AfterRecolour(ClxSprite sprite)
{
	if (!Active) return;
	const std::lock_guard<std::mutex> lock(ImagesMutex);
	const auto found = Sprites.find(sprite.pixelData());
	if (found != Sprites.end() && found->second.pending) {
		found->second.check = Checksum(sprite);
		found->second.pending = false;
	}
}

NamedRecolour::NamedRecolour(std::string_view name)
{
	RecolourName = TrnStem(name);
}

NamedRecolour::~NamedRecolour()
{
	RecolourName.clear();
}

void NameTrn(const uint8_t *trn, std::string_view name, std::string_view owner)
{
	if (!Active || trn == nullptr) return;
	std::string stem = TrnStem(name);
	const std::string slug = NameSlug(owner);
	std::string own = slug.empty() ? std::string() : stem + "~" + slug;
	const std::lock_guard<std::mutex> lock(ImagesMutex);
	TrnNames[trn] = { std::move(stem), std::move(own), TrnChecksum(trn) };
}

ItemGraphic::ItemGraphic(int cursorGraphic)
    : ItemGraphic(cursorGraphic, true, -1, {})
{
}

ItemGraphic::ItemGraphic(int cursorGraphic, bool dropped, int uniqueIndex, std::string_view uniqueName)
{
	if (!Active || cursorGraphic < 0) return;
	char name[16];
	std::snprintf(name, sizeof(name), "c%03d", cursorGraphic);
	if (dropped) ItemArt = name;
	if (ItemUniqueNames.empty() || uniqueIndex < 0 || uniqueIndex >= 4096 || uniqueName.empty()) return;
	if (ItemUniqueArts.size() <= static_cast<size_t>(uniqueIndex)) ItemUniqueArts.resize(uniqueIndex + 1);
	UniqueItemArt &art = ItemUniqueArts[uniqueIndex];
	if (art.cursor != cursorGraphic || art.source != uniqueName) {
		art.cursor = cursorGraphic;
		art.source = uniqueName;
		art.name = std::string(name) + "~" + NameSlug(uniqueName);
		if (ItemUniqueNames.count(art.name) == 0) art.name.clear();
		++ItemUniqueGeneration;
	}
	if (!art.name.empty()) ItemUnique = &art;
}

ItemGraphic::~ItemGraphic()
{
	ItemArt.clear();
	ItemUnique = nullptr;
}

HeldItem::HeldItem(const void *who, int cursorGraphic, int uniqueIndex, std::string_view uniqueName)
    : HeldItem(who, HeldPiece { cursorGraphic, uniqueIndex, uniqueName }, HeldPiece {})
{
}

namespace {

/**
 * The composed frames of a hero holding ``weapon`` and ``shield`` ("layered/<weapon keys>/<shield keys>", see HeldItem): per hand the keys
 * the layer folder has, the item's own (the unique's, then its picture's) before the set's generic item ("_weapon", "_shield"). Empty: the
 * set's art. A frame without a layer for either hand is the set's art as it is (ComposeLayers, LayersOf).
 */
std::string HeldFolderFor(HeldPiece weapon, HeldPiece shield)
{
	// The names an item's art may be under, most specific first: its unique's own ("c057~doombringer"), its picture's ("c057")
	const auto names = [](const HeldPiece &piece) {
		std::vector<std::string> out;
		if (piece.cursorGraphic < 0) return out;
		char name[16];
		std::snprintf(name, sizeof(name), "c%03d", piece.cursorGraphic);
		if (piece.uniqueIndex >= 0 && !piece.uniqueName.empty()) out.push_back(std::string(name) + "~" + NameSlug(piece.uniqueName));
		out.emplace_back(name);
		return out;
	};
	if (LayerFolder.kits.empty()) return {};
	const auto keys = [](const std::vector<std::string> &own, const char *generic) {
		std::string list;
		for (const std::string &key : own)
			if (LayerFolder.kits.count(key) != 0) list += (list.empty() ? "" : ",") + key;
		if (LayerFolder.kits.count(generic) != 0) list += (list.empty() ? "" : ",") + std::string(generic);
		return list.empty() ? std::string("-") : list;
	};
	const std::string w = keys(names(weapon), "_weapon");
	const std::string s = keys(names(shield), "_shield");
	if (w == "-" && s == "-") return {};
	return "layered/" + w + "/" + s;
}

/** The HeldChoice of ``folder`` (HeldFolderFor), made once; nullptr for none. Under ImagesMutex. */
const HeldChoice *HeldChoiceOf(std::string folder)
{
	if (folder.empty()) return nullptr;
	auto found = HeldChoices.find(folder);
	if (found == HeldChoices.end()) found = HeldChoices.emplace(folder, HeldChoice { folder }).first;
	return &found->second;
}

} // namespace

HeldItem::HeldItem(const void *who, HeldPiece weapon, HeldPiece shield)
{
	if (!Active || who == nullptr || LayerFolder.kits.empty()) return;
	std::string folder = HeldFolderFor(weapon, shield); // empty: the set's art, as before
	const std::lock_guard<std::mutex> lock(ImagesMutex);
	const HeldChoice *choice = HeldChoiceOf(std::move(folder));
	HeroHeld &hero = HeldBy[who];
	if (hero.choice != choice) LetGoOfHeld(who, hero); // another item (or none): what the frames drew of the last one is let go of
	hero.choice = choice;
	if (choice == nullptr) return;
	HeldNow = choice;
	HeldHero = &hero;
	HeldWho = who;
}

HeldItem::~HeldItem()
{
	HeldNow = nullptr;
	HeldHero = nullptr;
	HeldWho = nullptr;
}

void LetGoOfHeldArt(const void *who)
{
	if (!Active) return;
	const std::lock_guard<std::mutex> lock(ImagesMutex);
	const auto found = HeldBy.find(who);
	if (found != HeldBy.end()) LetGoOfHeld(who, found->second);
}

std::string HeldArt(const void *who)
{
	const std::lock_guard<std::mutex> lock(ImagesMutex);
	const auto found = HeldBy.find(who);
	if (found == HeldBy.end() || found->second.choice == nullptr) return {};
	const std::string &folder = found->second.choice->folder;
	return folder.substr(folder.find('/') + 1);
}

HeldUse Held()
{
	const std::lock_guard<std::mutex> lock(ImagesMutex);
	HeldUse use;
	use.layers = static_cast<uint32_t>(LayerFolder.kits.size());
	use.layerKits = LayerFolder.kitCount;
	use.composed = ComposedLoads;
	use.composedIndexed = ComposedIndexed;
	for (const auto &[key, entry] : Sprites)
		use.frames += entry.heldImage != 0 && entry.heldGeneration == HeldGeneration ? 1 : 0; // (of this pack)
	return use;
}

void PreloadHeroArt(HeldPiece weapon, HeldPiece shield, const std::vector<ClxSpriteSheet> &sheets)
{
	if (!Active || sheets.empty()) return;
	std::string folder = HeldFolderFor(weapon, shield);
	std::vector<AheadFile> files;
	{
		const std::lock_guard<std::mutex> lock(ImagesMutex);
		const HeldChoice *choice = HeldChoiceOf(std::move(folder));
		std::vector<const uint8_t *> keys;
		for (const ClxSpriteSheet &sheet : sheets) {
			for (uint16_t g = 0; g < sheet.numLists(); ++g) {
				const ClxSpriteList list = sheet[g];
				for (uint32_t f = 0; f < list.numSprites(); ++f)
					keys.push_back(list[f].pixelData());
			}
			std::vector<const HeldChoice *> &done = AheadOwners[sheet.data()];
			if (std::find(done.begin(), done.end(), choice) == done.end()) done.push_back(choice);
		}
		HeroFrameFiles(choice, keys, files);
	}
	LoadAhead(files);
}

void DecodeInBackground(bool on)
{
	DecodeAsync = on;
}

void SetCropRowsForTest(bool on)
{
	CropArt = on;
}

uint32_t PaletteGradesMadeForTest()
{
	return PaletteGradesMade.load(std::memory_order_relaxed);
}

std::array<uint8_t, 3> NormalAtForTest(std::string_view file, int x, int y)
{
	const std::lock_guard<std::mutex> lock(ImagesMutex);
	const auto found = ImageIds.find(std::string(file));
	if (found == ImageIds.end() || found->second == 0 || !Images[found->second].resident) return {};
	const HdImage &img = Images[found->second];
	if (x < 0 || x >= img.w) return {};
	const uint8_t *row = RowNormal(img, y);
	if (row == nullptr) return {};
	return { row[x * 3], row[x * 3 + 1], row[x * 3 + 2] };
}

DecodeUse Decoding()
{
	DecodeUse use;
	use.decoded = DecodedCount.load();
	use.pendingDraws = TotalPendingDraws + PendingDraws;
	use.framesWithout = FramesWithout;
	use.levelFrames = LevelArt.frames;
	use.levelFramesWithout = LevelArt.without;
	use.levelLastWithout = LevelArt.last;
	return use;
}

uint32_t LookHash(uint32_t seed, uint32_t slot)
{
	uint32_t h = seed ^ (0x9E3779B9U * (slot + 1)) ^ 0x6A09E667U; // (murmur3's finaliser over the seed and the slot)
	h ^= h >> 16;
	h *= 0x7FEB352DU;
	h ^= h >> 15;
	h *= 0x846CA68BU;
	h ^= h >> 16;
	return h;
}

size_t LookPick(uint32_t hash, const std::vector<uint32_t> &weights)
{
	uint64_t total = 0;
	for (const uint32_t w : weights)
		total += w;
	if (total == 0) return 0;
	uint64_t at = hash % total;
	for (size_t i = 0; i < weights.size(); ++i) {
		if (at < weights[i]) return i;
		at -= weights[i];
	}
	return weights.size() - 1;
}

std::string LookOf(std::string_view family, uint32_t seed)
{
	const auto table = LookTables.find(std::string(family));
	if (table == LookTables.end()) return {};
	std::string keys;
	for (size_t i = 0; i < table->second.size(); ++i) {
		const LookSlot &slot = table->second[i];
		if (i != 0) keys += '.';
		keys += slot.keys[LookPick(LookHash(seed, static_cast<uint32_t>(i)), slot.weights)];
	}
	return keys;
}

bool HasLooks()
{
	return Active && !LookTables.empty();
}

namespace {

/** The look of the corpse on ``tile`` of the level now loaded: the one noted (NoteCorpseLook), else one picked from the square (seed, unique). */
std::pair<uint32_t, bool> CorpseLookAt(Point tile)
{
	const uint32_t at = static_cast<uint32_t>(tile.x & 0xFFFF) | (static_cast<uint32_t>(tile.y & 0xFFFF) << 16);
	const std::lock_guard<std::mutex> lock(CorpseLooksMutex);
	if (const auto level = CorpseLooks.find(LookLevel); level != CorpseLooks.end()) {
		if (const auto found = level->second.find(at); found != level->second.end()) return found->second;
	}
	return { LookHash(at, 0xC0FFEEU ^ static_cast<uint32_t>(LookLevel)), false };
}

/** A monster frame of a look to compose ahead: its file ("vlayered/..."), its body's palette and its sprite's size. */
struct LookWork {
	std::string file;
	std::string palette;
	int w = 0;
	int h = 0;
	HdImage img;
	bool ok = false;
};

/** Adds to ``work`` the looks of ``seeds`` for the registered frame ``sprite`` that are neither loaded nor made ahead. Under ImagesMutex. */
void CollectLooks(ClxSprite sprite, const std::vector<uint32_t> &seeds, std::vector<LookWork> &work, std::unordered_set<std::string> &seen)
{
	if (sprite.width() == 0 || sprite.height() == 0) return;
	const auto found = Sprites.find(sprite.pixelData());
	if (found == Sprites.end() || found->second.check != Checksum(sprite)) return;
	const SpriteEntry &entry = found->second;
	if (entry.stem.compare(0, 16, "sprite/monsters/") != 0) return;
	const std::string family = entry.stem.substr(7, entry.stem.rfind('/') - 7);
	if (LookTables.count(family) == 0) return;
	std::vector<std::string> keys;
	for (const uint32_t seed : seeds) {
		std::string k = LookOf(family, seed);
		if (std::find(keys.begin(), keys.end(), k) == keys.end()) keys.push_back(std::move(k));
	}
	for (const std::string &k : keys) {
		std::string file = "vlayered/" + k + "/" + entry.stem.substr(7) + (entry.swapArt ? "@" + entry.recolour : std::string()) + entry.frame;
		if (!seen.insert(file).second) continue;
		if (const auto known = ImageIds.find(file); known != ImageIds.end() && (known->second == 0 || Images[known->second].resident)) continue;
		{
			const std::lock_guard<std::mutex> lock(LooksAheadMutex);
			if (LooksAhead.count(file) != 0) continue;
		}
		LookWork item;
		if (!PackImage(file, item.palette)) continue; // (no body for this frame: the type's art)
		item.file = std::move(file);
		item.w = sprite.width();
		item.h = sprite.height();
		work.push_back(std::move(item));
	}
}

/**
 * Composes ``work`` on up to ``threads`` threads and keeps what was made for the level of ``generation`` (LooksAhead), within the budget.
 * ``cancel`` (LookWorker::Cancel): the rest is dropped as soon as it is set; the threads are joined before this returns.
 */
void MakeLooksAhead(std::vector<LookWork> &work, size_t threads, uint32_t generation, const std::atomic<bool> *cancel = nullptr)
{
	std::atomic<size_t> next { 0 };
	const auto worker = [&]() {
		for (;;) {
			if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) break;
			if (LooksGeneration.load(std::memory_order_relaxed) != generation) break;
			if (BudgetBytes != 0 && ResidentBytes.load(std::memory_order_relaxed) > BudgetBytes) break; // (the rest: when first drawn)
			const size_t i = next.fetch_add(1, std::memory_order_relaxed);
			if (i >= work.size()) break;
			LookWork &item = work[i];
			item.img.loW = item.img.spriteW = item.w;
			item.img.loH = item.img.spriteH = item.h;
			if (ComposeLayers(item.file, item.img)) {
				FinishLoad(item.file, item.palette, false, item.img);
				item.ok = true;
			}
		}
	};
	const size_t n = std::min(work.size(), std::max<size_t>(1, threads));
	std::vector<std::thread> pool;
	for (size_t t = 1; t < n; ++t)
		pool.emplace_back(worker);
	worker();
	for (std::thread &t : pool)
		t.join();
	const std::lock_guard<std::mutex> lock(LooksAheadMutex);
	for (LookWork &item : work) {
		if (!item.ok) continue;
		if (LooksGeneration.load() != generation || LooksAhead.count(item.file) != 0) {
			Unload(item.img);
			continue;
		}
		LooksAhead.emplace(item.file, std::pair<uint32_t, HdImage> { generation, std::move(item.img) });
		++LooksMadeAhead;
	}
}

/**
 * Looks composed ahead in the background (a monster spawned during play), one request after the other on a thread of its own. A request
 * can be thousands of frames (11.7k after a showcase's "spawn" + "looks"): Cancel (CancelPreloads: Init, Shutdown) stops the one running
 * and waits for it, as Preloader::Cancel, so that it never runs on while SDL quits or the process's static objects go (engine-pin-1209:
 * SIGFPE in SDL_ConvertSurfaceFormat, a corrupted heap, SIGSEGV at quit).
 */
struct LookWorker {
	std::mutex mtx;
	std::condition_variable cv;
	std::deque<std::pair<std::vector<LookWork>, uint32_t>> jobs;
	bool busy = false;
	bool stop = false;
	std::atomic<bool> cancel { false };
	std::thread thread;

	LookWorker()
	    : thread([this]() { Loop(); })
	{
	}

	void Loop()
	{
		for (;;) {
			std::pair<std::vector<LookWork>, uint32_t> job;
			{
				std::unique_lock<std::mutex> lk(mtx);
				cv.wait(lk, [&]() { return stop || !jobs.empty(); });
				if (stop) return;
				job = std::move(jobs.front());
				jobs.pop_front();
				busy = true;
			}
			MakeLooksAhead(job.first, 2, job.second, &cancel);
			{
				const std::lock_guard<std::mutex> lk(mtx);
				busy = false;
			}
			cv.notify_all();
		}
	}

	void WaitIdle()
	{
		std::unique_lock<std::mutex> lk(mtx);
		cv.wait(lk, [&]() { return jobs.empty() && !busy; });
	}

	/** Drops the requests not started, stops the one running and waits for it (its threads joined). */
	void Cancel()
	{
		{
			const std::lock_guard<std::mutex> lk(mtx);
			jobs.clear();
			cancel = true;
		}
		WaitIdle();
		cancel = false;
	}

	void Add(std::vector<LookWork> &&work, uint32_t generation)
	{
		{
			const std::lock_guard<std::mutex> lk(mtx);
			jobs.emplace_back(std::move(work), generation);
		}
		cv.notify_all();
	}

	~LookWorker()
	{
		{
			const std::lock_guard<std::mutex> lk(mtx);
			jobs.clear();
			stop = true;
			cancel = true;
		}
		cv.notify_all();
		thread.join();
	}
};

std::atomic<LookWorker *> TheLookWorker { nullptr }; ///< made at the first request in the background

void RunLookWork(std::vector<LookWork> &&work, bool background)
{
	if (work.empty()) return;
	const uint32_t generation = LooksGeneration.load();
	if (background) {
		static LookWorker lookWorker;
		TheLookWorker = &lookWorker;
		lookWorker.Add(std::move(work), generation);
		return;
	}
	MakeLooksAhead(work, std::clamp<size_t>(std::thread::hardware_concurrency(), 1, 16), generation);
}

} // namespace

MonsterLook::MonsterLook(uint32_t seed, bool fixed)
{
	if (!Active || fixed || LookTables.empty()) return;
	active_ = true;
	prevOn_ = LookNow;
	prevSeed_ = LookSeedNow;
	LookNow = true;
	LookSeedNow = seed;
}

MonsterLook::MonsterLook(Point corpseTile, bool fixed)
{
	if (!Active || fixed || LookTables.empty()) return;
	const auto [seed, unique] = CorpseLookAt(corpseTile);
	if (unique) return;
	active_ = true;
	prevOn_ = LookNow;
	prevSeed_ = LookSeedNow;
	LookNow = true;
	LookSeedNow = seed;
}

MonsterLook::~MonsterLook()
{
	if (!active_) return;
	LookNow = prevOn_;
	LookSeedNow = prevSeed_;
}

void PreloadLooks(ClxSpriteListOrSheet sprites, const std::vector<uint32_t> &seeds, bool background)
{
	if (!Active || LookTables.empty() || seeds.empty()) return;
	std::vector<LookWork> work;
	std::unordered_set<std::string> seen;
	{
		const std::lock_guard<std::mutex> lock(ImagesMutex);
		const auto addList = [&](ClxSpriteList list) {
			for (uint32_t f = 0; f < list.numSprites(); ++f)
				CollectLooks(list[f], seeds, work, seen);
		};
		if (sprites.isSheet()) {
			const ClxSpriteSheet sheet = sprites.sheet();
			for (uint16_t g = 0; g < sheet.numLists(); ++g)
				addList(sheet[g]);
		} else {
			addList(sprites.list());
		}
	}
	RunLookWork(std::move(work), background);
}

void PreloadLook(ClxSprite sprite, Point tile)
{
	if (!Active || LookTables.empty()) return;
	const auto [seed, unique] = CorpseLookAt(tile);
	if (unique) return;
	std::vector<LookWork> work;
	std::unordered_set<std::string> seen;
	{
		const std::lock_guard<std::mutex> lock(ImagesMutex);
		CollectLooks(sprite, { seed }, work, seen);
	}
	RunLookWork(std::move(work), false);
}

void SetLookLevel(int level, bool newGame)
{
	{
		const std::lock_guard<std::mutex> lock(CorpseLooksMutex);
		if (newGame) CorpseLooks.clear();
		LookLevel = level;
	}
	++LooksGeneration;
	const std::lock_guard<std::mutex> lock(LooksAheadMutex);
	for (auto &[file, made] : LooksAhead)
		Unload(made.second);
	LooksAhead.clear();
}

void NoteCorpseLook(Point tile, uint32_t seed, bool fixed)
{
	if (!Active || LookTables.empty()) return;
	const uint32_t at = static_cast<uint32_t>(tile.x & 0xFFFF) | (static_cast<uint32_t>(tile.y & 0xFFFF) << 16);
	const std::lock_guard<std::mutex> lock(CorpseLooksMutex);
	CorpseLooks[LookLevel][at] = { seed, fixed };
}

LookUse Looks()
{
	LookUse use;
	use.families = static_cast<uint32_t>(LookTables.size());
	use.ahead = LooksMadeAhead;
	use.onDraw = LooksOnDraw;
	use.taken = LooksTaken;
	{
		const std::lock_guard<std::mutex> lock(LooksAheadMutex);
		use.waiting = static_cast<uint32_t>(LooksAhead.size());
		for (const auto &[file, made] : LooksAhead)
			use.waitingBytes += made.second.bytes;
	}
	{
		const std::lock_guard<std::mutex> lock(CorpseLooksMutex);
		if (const auto level = CorpseLooks.find(LookLevel); level != CorpseLooks.end()) use.corpses = static_cast<uint32_t>(level->second.size());
	}
	return use;
}

void SetTarget(SDL_Surface *palSurface)
{
	MainThreadId = std::this_thread::get_id();
	Target = palSurface;
}

void TrackOffscreen(SDL_Surface *buffer)
{
	if (!Active || buffer == nullptr) return;
	// The level loader thread tracks the panel's buffers (InitMainPanel, on a game's first level) while the main thread presents the loading
	// screen, and Collect (under ImagesMutex) reads every tracked plane: adding to Offscreens moved them under it.
	const std::lock_guard<std::mutex> lock(ImagesMutex);
	Offscreen *off = FindOffscreen(buffer);
	if (off == nullptr) off = &Offscreens.emplace_back(Offscreen { buffer, {} });
	off->plane.assign(static_cast<size_t>(buffer->pitch) * buffer->h, PixelProvenance {});
}

void ForgetOffscreen(SDL_Surface *buffer)
{
	const std::lock_guard<std::mutex> lock(ImagesMutex); // (see TrackOffscreen)
	Offscreens.erase(std::remove_if(Offscreens.begin(), Offscreens.end(), [buffer](const Offscreen &o) { return o.surface == buffer; }), Offscreens.end());
}

namespace {

/** Reads the props of the tileset ``name`` (pillars of ``rows`` rows) from the pack: PropFlags, PropOwn, PropFeetNow. Under ImagesMutex. */
void ReadProps(std::string_view name, int rows)
{
	Props.clear();
	PropFlags.clear();
	PropOwn.clear();
	PropFeetNow.clear();
	PropsNow = false;
	if (!Active || name.empty()) return;
	const std::string prefix = "prop/" + std::string(name) + "/";
	const auto flag = [](size_t pillar, uint8_t bits) {
		if (pillar >= PropFlags.size()) PropFlags.resize(pillar + 1, 0);
		PropFlags[pillar] |= bits;
	};
	std::vector<const ManifestEntry *> entries;
	ForManifestPrefix(prefix, [&entries](const ManifestEntry &entry) { entries.push_back(&entry); });
	for (const ManifestEntry *entry : entries) {
		const std::string &file = entry->first;
		const char *stem = file.c_str() + prefix.size();
		char *end = nullptr;
		const unsigned long pillar = std::strtoul(stem, &end, 10);
		if (end == stem || pillar >= 65536 || (*end != '@' && std::strcmp(end, ".png") != 0)) continue;
		const std::string text = PackText(file, "hdprop");
		Prop prop;
		if (!ParseProp(text, rows, prop)) {
			LogError("HD: {} doesn't say where it goes (tEXt hdprop \"{}\")", file, text);
			continue;
		}
		prop.file = file;
		const Prop &kept = Props.emplace(file, std::move(prop)).first->second;
		flag(pillar, PropHas | (kept.keep ? 0 : PropClears) | (*end == '@' ? PropVariants : 0));
		if (*end != '@') {
			if (pillar >= PropOwn.size()) PropOwn.resize(pillar + 1, nullptr);
			PropOwn[pillar] = &kept;
		}
		if (std::find(PropFeetNow.begin(), PropFeetNow.end(), kept.foot) == PropFeetNow.end()) PropFeetNow.push_back(kept.foot);
	}
	if (const auto lines = PropFloorLines.find(std::string(name)); lines != PropFloorLines.end())
		for (const auto &[a, b] : lines->second)
			for (int pillar = a; pillar <= b; ++pillar)
				flag(static_cast<size_t>(pillar), PropClears);
	// the same order every time (the manifest's isn't): props whose pillars are further back first
	std::sort(PropFeetNow.begin(), PropFeetNow.end(), [](Displacement a, Displacement b) {
		return a.deltaX + a.deltaY != b.deltaX + b.deltaY ? a.deltaX + a.deltaY > b.deltaX + b.deltaY : a.deltaX > b.deltaX;
	});
	PropsNow = !PropFlags.empty();
	if (PropsNow) LogInfo("HD: {} props for {} ({} squares they stand on)", Props.size(), name, PropFeetNow.size());
}

} // namespace

namespace {

/** A frame of sprites the game registered (RegisterSprites): its sprite's pixel data (the Sprites key) and size. */
struct PreloadFrame {
	const uint8_t *px = nullptr;
	int w = 0;
	int h = 0;
};

/** The frames of one sprite file to preload: "sprite/<path>" and "/<group>.<frame>.png" -> the frame. */
struct PreloadJob {
	std::string stem;
	std::unordered_map<std::string, PreloadFrame> frames;
	bool ownSwap = false; ///< a monster type's: only the art of its own swap (``swap``), and of the uniques on top of it
	std::string swap;
};

/**
 * Whether ``file`` (under a stem of ``stem`` characters) is a monster look's piece ("...%body/", "...%<slot>.<key>/", see "look" in hd.hpp),
 * or a frame of a family with looks that has a body ("...[@<swap>]/<group>.<frame>.png" beside "...[@<swap>]%body/..."): what is drawn of
 * it is composed (PreloadLooks), and uniques and frames without a body load the type's own art when first drawn.
 */
bool LookPiece(const std::string &file, size_t stem)
{
	if (LookTables.empty() || file.size() <= stem) return false;
	const size_t slash = file.rfind('/');
	if (slash == std::string::npos || slash < stem) return false;
	if (file.find('%', stem) < slash) return true;
	const size_t dir = file.rfind('/', stem - 1);
	if (dir == std::string::npos || dir < 7 || LookTables.count(file.substr(7, dir - 7)) == 0) return false;
	return Manifest.count(file.substr(0, slash) + "%body" + file.substr(slash)) != 0;
}

/**
 * Whether ``file`` (under the job's stem, or under ``stem`` of that length: its effect layers') is art the job preloads: its frames, and its
 * palette swaps' (with ownSwap, only its own).
 */
bool PreloadsFile(const PreloadJob &job, const std::string &file, size_t stem = 0)
{
	if (stem == 0) stem = job.stem.size();
	if (LookPiece(file, stem)) return false; // (looks: PreloadLooks)
	if (!job.ownSwap || file[stem] != '@') return true;
	const size_t at = stem + 1;
	const size_t end = file.find('/', at);
	const std::string_view swap = std::string_view(file).substr(at, end == std::string::npos ? std::string::npos : end - at);
	if (swap == job.swap) return true;
	// a unique monster's art on top of the type's swap ("bluered+rcrn", "+eth" for a type without one)
	return swap.size() > job.swap.size() && swap.compare(0, job.swap.size(), job.swap) == 0 && swap[job.swap.size()] == '+';
}

/**
 * Loads the frames of ``job`` that the pack has art for (and their palette swaps' art) and are not loaded yet, on up to ``threads`` threads,
 * and has each frame's sprite hold its art (as a draw would). With ``budgeted`` it stops once the images take more than the budget
 * (BudgetBytes; what isn't loaded is loaded when first drawn). ``cancel``: stop as soon as it is set.
 */
void RunSpritePreload(const PreloadJob &job, size_t threads, bool budgeted, const std::atomic<bool> *cancel)
{
	struct PreloadItem {
		std::string file;
		std::string palette;
		std::string frame;
		const uint8_t *spritePx = nullptr;
		int loW = 0;
		int loH = 0;
		HdImage img;
		bool ok = false;
		bool fx = false; ///< an effect layer ("fx/..."): ``loW`` x ``loH`` and where it goes as its "hdfx" says (FxOf)
		int fxDx = 0;
		int fxDy = 0;
	};
	std::vector<PreloadItem> work;
	const std::string &stem = job.stem;
	const uint32_t now = UseClock.load(std::memory_order_relaxed);
	// (the sprite may have been freed since, and its data's address reused: only a frame of this very file holds the art)
	auto holdOnEntry = [&](const uint8_t *spritePx, const std::string &frame, uint32_t id) {
		const auto it = Sprites.find(spritePx);
		if (it == Sprites.end() || it->second.stem != stem || it->second.frame != frame) return;
		auto &imgs = it->second.images;
		if (std::find(imgs.begin(), imgs.end(), id) == imgs.end()) {
			imgs.push_back(id);
			Hold(id);
		}
	};
	{
		const std::lock_guard<std::mutex> lock(ImagesMutex);
		const auto consider = [&](const ManifestEntry &entry) {
			const std::string &file = entry.first;
			if (!PreloadsFile(job, file)) return;
			const size_t slash = file.rfind('/');
			if (slash == std::string::npos) return;
			const std::string frame = file.substr(slash);
			const auto fr = job.frames.find(frame);
			if (fr == job.frames.end()) return;
			const auto found = ImageIds.find(file);
			if (found != ImageIds.end()) {
				const uint32_t known = found->second;
				if (known == 0) return;
				if (Images[known].resident) {
					Images[known].lastUse = now;
					holdOnEntry(fr->second.px, frame, known);
					return;
				}
			}
			work.push_back(PreloadItem { file, entry.second, frame, fr->second.px, fr->second.w, fr->second.h, HdImage {}, false });
		};
		ForManifestPrefix(stem + "/", consider);
		ForManifestPrefix(stem + "@", consider);
		// and their effect layers ("fx/<path>/...", a swap's own "fx/<path>@<swap>/..."): a brazier's glow, the first time each frame is drawn
		const std::string fxStem = "fx" + stem.substr(std::strlen("sprite"));
		const auto considerFx = [&](const ManifestEntry &entry) {
			const std::string &file = entry.first;
			if (!PreloadsFile(job, file, fxStem.size())) return;
			const size_t slash = file.rfind('/');
			if (slash == std::string::npos) return;
			const std::string frame = file.substr(slash);
			const auto fr = job.frames.find(frame);
			if (fr == job.frames.end()) return;
			const auto found = ImageIds.find(file);
			if (found != ImageIds.end() && (found->second == 0 || Images[found->second].resident)) {
				if (found->second != 0) holdOnEntry(fr->second.px, frame, found->second);
				return;
			}
			int dx = 0, dy = 0, w = 0, h = 0;
			std::istringstream words(PackText(file, "hdfx"));
			if (!(words >> dx >> dy >> w >> h) || w <= 0 || h <= 0) return; // (FxOf says so when the frame is drawn)
			PreloadItem item { file, entry.second, frame, fr->second.px, w, h, HdImage {}, false };
			item.fx = true;
			item.fxDx = dx;
			item.fxDy = dy;
			work.push_back(std::move(item));
		};
		ForManifestPrefix(fxStem + "/", considerFx);
		ForManifestPrefix(fxStem + "@", considerFx);
	}
	if (work.empty()) return;

	const bool isMonster = stem.compare(0, 16, "sprite/monsters/") == 0;
	const bool isFigure = isMonster || stem.compare(0, 15, "sprite/towners/") == 0;
	const size_t nThreads = std::min<size_t>(work.size(), std::max<size_t>(1, threads));
	std::atomic<size_t> next { 0 };
	auto worker = [&]() {
		for (;;) {
			if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) break;
			if (budgeted && BudgetBytes != 0 && ResidentBytes.load(std::memory_order_relaxed) > BudgetBytes) break;
			const size_t i = next.fetch_add(1, std::memory_order_relaxed);
			if (i >= work.size()) break;
			if (LoadImage(work[i].file, work[i].palette, work[i].img)) {
				work[i].img.loW = work[i].loW;
				work[i].img.loH = work[i].loH;
				if (!work[i].fx) ReadBox(work[i].file, work[i].img);
				work[i].ok = true;
			}
		}
	};
	if (nThreads <= 1) {
		worker();
	} else {
		std::vector<std::thread> pool;
		pool.reserve(nThreads - 1);
		for (size_t t = 1; t < nThreads; ++t)
			pool.emplace_back(worker);
		worker();
		for (auto &t : pool)
			t.join();
	}
	{
		const std::lock_guard<std::mutex> lock(ImagesMutex);
		const uint32_t finishNow = UseClock.load(std::memory_order_relaxed);
		for (auto &item : work) {
			if (!item.ok) continue;
			const auto found = ImageIds.find(item.file);
			if (found != ImageIds.end()) {
				const uint32_t known = found->second;
				if (known == 0 || Images[known].resident) {
					Unload(item.img);
					if (known != 0) {
						Images[known].lastUse = finishNow;
						holdOnEntry(item.spritePx, item.frame, known);
					}
					continue;
				}
				HdImage &dst = Images[known];
				InstallPixels(dst, item.img);
				dst.lastUse = finishNow;
				dst.untouched = true;
				if (item.fx) {
					dst.fxDx = item.fxDx;
					dst.fxDy = item.fxDy;
				}
				holdOnEntry(item.spritePx, item.frame, known);
				continue;
			}
			item.img.file = item.file;
			const auto key = PaletteKeys.emplace(item.palette, static_cast<uint32_t>(PaletteKeys.size()));
			item.img.palette = key.first->second;
			PaletteCount = static_cast<uint32_t>(PaletteKeys.size());
			RecordPaletteRef(item.img.palette, item.img);
			item.img.world = !item.fx; // (as ImageId has them)
			item.img.figure = isFigure && !item.fx;
			item.img.monster = isMonster && !item.fx;
			item.img.levelArt = !item.fx && LevelArtFile(item.file);
			item.img.fxDx = item.fxDx;
			item.img.fxDy = item.fxDy;
			item.img.lastUse = finishNow;
			item.img.untouched = true;
			Images.push_back(std::move(item.img));
			const uint32_t id = static_cast<uint32_t>(Images.size() - 1);
			ImageIds.emplace(item.file, id);
			holdOnEntry(item.spritePx, item.frame, id);
			if (DumpIds) std::ofstream(DumpDir + "/ids.txt", std::ios::app) << id << ' ' << item.file << '\n';
		}
	}
}

/**
 * Preloads that the main thread asked for (a monster type spawned in the game: RegisterSprites), one after the other on a thread of their own,
 * so that the frame the game loads the sprites in isn't held up by loading thousands of images (perf-1201: 1.2 s); its first frames load
 * what they draw and the preload hasn't reached yet, as without preloading.
 */
struct Preloader {
	std::mutex mtx;
	std::condition_variable cv;
	std::deque<PreloadJob> jobs;
	bool busy = false;
	bool stop = false;
	std::atomic<bool> cancel { false };
	std::thread thread;

	Preloader()
	    : thread([this]() { Loop(); })
	{
	}

	void Loop()
	{
		for (;;) {
			PreloadJob job;
			{
				std::unique_lock<std::mutex> lk(mtx);
				cv.wait(lk, [&]() { return stop || !jobs.empty(); });
				if (stop) return;
				job = std::move(jobs.front());
				jobs.pop_front();
				busy = true;
			}
			RunSpritePreload(job, PreloadThreads, true, &cancel);
			{
				const std::lock_guard<std::mutex> lk(mtx);
				busy = false;
			}
			cv.notify_all();
		}
	}

	void Add(PreloadJob &&job)
	{
		{
			const std::lock_guard<std::mutex> lk(mtx);
			jobs.push_back(std::move(job));
		}
		cv.notify_all();
	}

	void WaitIdle()
	{
		std::unique_lock<std::mutex> lk(mtx);
		cv.wait(lk, [&]() { return jobs.empty() && !busy; });
	}

	/** Drops the preloads not started, stops the one running and waits for it. */
	void Cancel()
	{
		{
			const std::lock_guard<std::mutex> lk(mtx);
			jobs.clear();
			cancel = true;
		}
		WaitIdle();
		cancel = false;
	}

	~Preloader()
	{
		{
			const std::lock_guard<std::mutex> lk(mtx);
			jobs.clear();
			stop = true;
			cancel = true;
		}
		cv.notify_all();
		thread.join();
	}
};

Preloader *ThePreloader = nullptr; ///< made at the first preload in the background

Preloader &GetPreloader()
{
	static Preloader preloader;
	ThePreloader = &preloader;
	return preloader;
}

/** Drops the preloads in the background not started (sprites, looks composed ahead), and stops the ones running (Init, Shutdown). */
void CancelPreloads()
{
	if (LookWorker *lookWorker = TheLookWorker.load(); lookWorker != nullptr) lookWorker->Cancel();
	if (ThePreloader != nullptr) ThePreloader->Cancel();
	CancelDecodes();
}

} // namespace

/**
 * Preloads the frames of a sprite file the game registered (RegisterSprites): in the background when the main thread registered them (see
 * Preloader), right away on any other thread (the level loader: the level then starts with its monsters' art loaded).
 */
void PreloadRegisteredSprites(const std::string &stem, ClxSpriteListOrSheet sprites, const std::string *swap)
{
	if (!Active || ArtStems.count(stem) == 0) return;
	PreloadJob job;
	job.stem = stem;
	job.ownSwap = swap != nullptr;
	if (swap != nullptr) job.swap = *swap;
	auto addList = [&](uint16_t g, ClxSpriteList list) {
		for (uint32_t f = 0; f < list.numSprites(); ++f) {
			const ClxSprite sp = list[f];
			if (sp.width() == 0 || sp.height() == 0) continue;
			job.frames.emplace("/" + std::to_string(g) + "." + std::to_string(f) + ".png", PreloadFrame { sp.pixelData(), sp.width(), sp.height() });
		}
	};
	if (sprites.isSheet()) {
		const ClxSpriteSheet sheet = sprites.sheet();
		for (uint16_t g = 0; g < sheet.numLists(); ++g)
			addList(g, sheet[g]);
	} else {
		addList(0, sprites.list());
	}
	if (job.frames.empty()) return;
	const bool mainThread = MainThreadId != std::thread::id {} && std::this_thread::get_id() == MainThreadId;
	if (mainThread) {
		GetPreloader().Add(std::move(job));
		return;
	}
	RunSpritePreload(job, std::min<size_t>(std::max<size_t>(1, std::thread::hardware_concurrency()), 16), false, nullptr);
}

void WaitForPreloads()
{
	if (ThePreloader != nullptr) ThePreloader->WaitIdle();
}

void PreloadTileset(std::string_view name, int rows)
{
	if (!Active || name.empty() || rows <= 0) return;
	struct PreloadItem {
		std::string file;
		std::string palette;
		int loW = 0;
		int loH = 0;
		HdImage img;
		bool ok = false;
	};
	std::vector<PreloadItem> work;
	const std::string tilePrefix = "tile/" + std::string(name) + "/";
	const uint32_t now = UseClock.load(std::memory_order_relaxed);
	{
		const std::lock_guard<std::mutex> lock(ImagesMutex);
		if (name != Tileset) return;
		auto enqueue = [&](const std::string &file, const std::string &palette, int loW, int loH) {
			const auto found = ImageIds.find(file);
			if (found != ImageIds.end()) {
				const uint32_t known = found->second;
				if (known == 0) return;
				if (Images[known].resident) {
					Images[known].lastUse = now;
					if (TileHeld.insert(known).second) Hold(known);
					return;
				}
			}
			work.push_back(PreloadItem { file, palette, loW, loH, HdImage {}, false });
		};
		ForManifestPrefix(tilePrefix, [&](const ManifestEntry &entry) { enqueue(entry.first, entry.second, 64, rows * 32); });
		for (const auto &[file, prop] : Props) {
			const auto it = Manifest.find(file);
			enqueue(file, it != Manifest.end() ? it->second : std::string(), prop.w, prop.h);
		}
	}
	if (work.empty()) return;
	const auto t0 = std::chrono::steady_clock::now();
	const size_t nThreads = std::min<size_t>({ work.size(), std::max<size_t>(1, std::thread::hardware_concurrency()), 16 });
	std::atomic<size_t> next { 0 };
	auto worker = [&]() {
		for (;;) {
			const size_t i = next.fetch_add(1, std::memory_order_relaxed);
			if (i >= work.size()) break;
			work[i].ok = LoadImage(work[i].file, work[i].palette, work[i].img);
			if (work[i].ok) {
				work[i].img.loW = work[i].loW;
				work[i].img.loH = work[i].loH;
			}
		}
	};
	if (nThreads <= 1) {
		worker();
	} else {
		std::vector<std::thread> threads;
		threads.reserve(nThreads - 1);
		for (size_t t = 1; t < nThreads; ++t)
			threads.emplace_back(worker);
		worker();
		for (auto &t : threads)
			t.join();
	}
	size_t loaded = 0;
	{
		const std::lock_guard<std::mutex> lock(ImagesMutex);
		const bool sameTileset = (name == Tileset);
		const uint32_t finishNow = UseClock.load(std::memory_order_relaxed);
		for (auto &item : work) {
			if (!item.ok) continue;
			if (!sameTileset) {
				Unload(item.img);
				continue;
			}
			const auto found = ImageIds.find(item.file);
			if (found != ImageIds.end()) {
				const uint32_t known = found->second;
				if (known == 0 || Images[known].resident) {
					Unload(item.img);
					if (known != 0) {
						Images[known].lastUse = finishNow;
						if (TileHeld.insert(known).second) Hold(known);
					}
					continue;
				}
				HdImage &dst = Images[known];
				InstallPixels(dst, item.img);
				dst.lastUse = finishNow;
				dst.untouched = true;
				if (TileHeld.insert(known).second) Hold(known);
				++loaded;
				continue;
			}
			item.img.loW = item.loW;
			item.img.loH = item.loH;
			item.img.file = item.file;
			const auto key = PaletteKeys.emplace(item.palette, static_cast<uint32_t>(PaletteKeys.size()));
			item.img.palette = key.first->second;
			PaletteCount = static_cast<uint32_t>(PaletteKeys.size());
			RecordPaletteRef(item.img.palette, item.img);
			item.img.world = true;
			// (as ImageId has them: without, a preloaded pillar is lit by the dynamic lights as a sprite standing on its picture's bottom row,
			// so neighbouring pillars disagree on where their pixels are and the light steps along their 1997 outlines)
			item.img.isTile = item.file.rfind("tile/", 0) == 0;
			item.img.isProp = item.file.rfind("prop/", 0) == 0;
			item.img.lastUse = finishNow;
			item.img.untouched = true;
			Images.push_back(std::move(item.img));
			const uint32_t id = static_cast<uint32_t>(Images.size() - 1);
			ImageIds.emplace(item.file, id);
			if (TileHeld.insert(id).second) Hold(id);
			if (DumpIds) std::ofstream(DumpDir + "/ids.txt", std::ios::app) << id << ' ' << item.file << '\n';
			++loaded;
		}
	}
	const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
	LogInfo("HD: preloaded {} tiles/props for {} in {:.0f} ms ({} threads)", loaded, name, ms, nThreads);
}

void SetTileset(std::string_view name, int rows)
{
	++LevelEpoch;
	LevelSwitchView = ViewClock.load();
	LevelSwitch = Active && !name.empty();
	{
		const std::lock_guard<std::mutex> lock(ImagesMutex);
		if (name != Tileset) { // the pillars of the last tileset are no longer drawn
			for (const uint32_t id : TileHeld)
				LetGo(id);
			TileHeld.clear();
		}
		Tileset = name;
		TilesetRows = rows;
		const std::string key = std::string(name) + "/" + std::to_string(rows);
		if (key != PropsTileset) {
			PropsTileset = key;
			ReadProps(name, rows);
		}
	}
	PreloadTileset(name, rows);
}

uint8_t LightLevelOf(const uint8_t *table)
{
	if (table == nullptr || table < LightTablesBegin || table >= LightTablesEnd) return 0;
	return static_cast<uint8_t>(std::min<ptrdiff_t>((table - LightTablesBegin) / 256, 15));
}

void SetCycledColors(uint8_t first, uint8_t last)
{
	CycledRange.store(static_cast<uint16_t>(first | (last << 8)), std::memory_order_relaxed);
}

BlendAlphaScope::BlendAlphaScope(uint8_t alpha)
    : prev_(BlendAlphaNow)
{
	BlendAlphaNow = OnMainThread() ? std::max<uint8_t>(alpha, 1) : 0;
}

BlendAlphaScope::~BlendAlphaScope()
{
	BlendAlphaNow = prev_;
}

void SetLightTint(const uint16_t *tint)
{
	if (tint != nullptr) {
		for (size_t l = 0; l < LightTint.size(); ++l)
			for (size_t k = 0; k < 3; ++k)
				LightTint[l][k] = tint[l * 3 + k];
	}
	LightTintOn.store(tint != nullptr, std::memory_order_relaxed);
	LightTintGen.fetch_add(1, std::memory_order_relaxed);
}

void SetLightTables(const uint8_t *tables, size_t size)
{
	LightTablesBegin = tables;
	LightTablesEnd = tables != nullptr ? tables + size : nullptr;
	// (a copy: the game rotates Hell's tables in place while a pipelined frame is still being composed)
	LiveDynLight.haveLightTables = tables != nullptr && size > 0;
	LiveDynLight.lightTableBytes = LiveDynLight.haveLightTables ? std::min(size, LiveDynLight.lightTables.size()) : 0;
	if (LiveDynLight.haveLightTables) {
		const size_t n = LiveDynLight.lightTableBytes;
		std::copy_n(tables, n, LiveDynLight.lightTables.begin());
		for (size_t i = n; i < LiveDynLight.lightTables.size(); ++i)
			LiveDynLight.lightTables[i] = static_cast<uint8_t>(i % 256);
	}
}

void SetLevelColours(const SDL_Color *palette, int levelType)
{
	static int cachedType = -1;
	static std::array<uint8_t, 768> levelPal {};
	static bool haveLevelPal = false;
	const bool prevDungeon = TownRefInDungeon;
	TownRefInDungeon = levelType != 0 && palette != nullptr && HaveTownPal.load(std::memory_order_acquire);
	if (!TownRefInDungeon) {
		if (prevDungeon) ++TownRefGen;
		return;
	}
	if (levelType != cachedType) {
		cachedType = levelType;
		haveLevelPal = false;
		if (levelType >= 1 && levelType <= 4) {
			const std::string n = std::to_string(levelType);
			std::vector<uint8_t> pal;
			if (ReadPackFile("palettes/levels/l" + n + "data/l" + n + "_1.pal", pal) && pal.size() >= levelPal.size()) {
				std::copy_n(pal.begin(), levelPal.size(), levelPal.begin());
				haveLevelPal = true;
			}
		}
	}
	TownRefLevel = TownPal;
	for (int i = 1; i < 128; ++i) {
		TownRefLevel[i * 3] = haveLevelPal ? levelPal[i * 3] : palette[i].r;
		TownRefLevel[i * 3 + 1] = haveLevelPal ? levelPal[i * 3 + 1] : palette[i].g;
		TownRefLevel[i * 3 + 2] = haveLevelPal ? levelPal[i * 3 + 2] : palette[i].b;
	}
	++TownRefGen;
}

void ClearSpan(const uint8_t *dst, unsigned n)
{
	if (!Active || !OnMainThread() || Target == nullptr || Plane.empty() || n == 0) return;
	const uintptr_t off = reinterpret_cast<uintptr_t>(dst) - reinterpret_cast<uintptr_t>(Target->pixels);
	if (off >= Plane.size()) return;
	const size_t count = std::min<size_t>(n, Plane.size() - off);
	std::fill_n(Plane.data() + off, count, PixelProvenance {});
}

void ClearRect(SDL_Surface *surface, const SDL_Rect &rect)
{
	if (!Active || !OnMainThread() || surface == nullptr || surface != Target || Plane.empty()) return;
	if (rect.w <= 0 || rect.h <= 0) return;
	const int x0 = std::max(0, rect.x);
	const int y0 = std::max(0, rect.y);
	const int x1 = std::min(Target->w, rect.x + rect.w);
	const int y1 = std::min(Target->h, rect.y + rect.h);
	if (x0 >= x1 || y0 >= y1) return;
	const size_t count = static_cast<size_t>(x1 - x0);
	for (int y = y0; y < y1; ++y) {
		std::fill_n(Plane.data() + static_cast<size_t>(y) * PlanePitch + x0, count, PixelProvenance {});
	}
}

bool Tint(const Surface &out, Rectangle rect, uint8_t color, const uint8_t *lut)
{
	if (!Active || out.surface != Target || !OnMainThread() || !EnsurePlane()) return false;
	if (BehindProv.size() != Plane.size()) {
		BehindProv.assign(Plane.size(), PixelProvenance {});
		BehindIdx.assign(Plane.size(), 0);
		Behind2Prov.assign(Plane.size(), PixelProvenance {});
		Behind2Idx.assign(Plane.size(), 0);
	}
	const uint32_t serial = ++NextSerial; // (a draw of its own: it covers the effect layers of the sprites under it)
	auto *pixels = static_cast<uint8_t *>(Target->pixels);
	const int x0 = out.region.x + std::max(rect.position.x, 0), y0 = out.region.y + std::max(rect.position.y, 0);
	const int x1 = out.region.x + std::min(rect.position.x + rect.size.width, out.w());
	const int y1 = out.region.y + std::min(rect.position.y + rect.size.height, out.h());
	for (int y = y0; y < y1; ++y) {
		for (int x = x0; x < x1; ++x) {
			const size_t at = static_cast<size_t>(y) * PlanePitch + x;
			PixelProvenance p = Plane[at];
			const uint8_t index = pixels[at];
			if (IsTint(p, index) && !Stale(p, x, y)) {
				p.light = static_cast<uint8_t>(std::min(p.light + 1, 15)); // the box again (the info boxes go over their pixels three times)
			} else {
				uint8_t behind = index; // what was behind, as KeepBehind keeps it
				if (p.blend != 0) {
					if (p.image != 0 && p.written == index && at < BlendLit.size()) behind = p.written = BlendLit[at];
					p.blend = 0;
				}
				if (p.free != 0) {
					Behind2Prov[at] = BehindProv[at];
					Behind2Idx[at] = BehindIdx[at];
				}
				BehindProv[at] = p;
				BehindIdx[at] = behind;
				p = {};
				p.blend = 1;
				p.light = 1;
			}
			p.source = color;
			p.written = lut[index];
			p.serial = serial;
			Plane[at] = p;
			pixels[at] = p.written;
		}
	}
	return true;
}

void BeforeZoom(const Surface &out, Rectangle src)
{
	if (!Active || out.surface != Target || !OnMainThread() || !EnsurePlane()) return;
	ZoomCapture &z = ZoomLive;
	z.srcX = out.region.x + src.position.x;
	z.srcY = out.region.y + src.position.y;
	z.srcW = src.size.width;
	z.srcH = src.size.height;
	z.pitch = PlanePitch;
	z.width = Target->w;
	z.rows = std::clamp(z.srcY + z.srcH, 0, PlaneHeight);
	const size_t n = static_cast<size_t>(z.pitch) * z.rows;
	const auto *pixels = static_cast<const uint8_t *>(Target->pixels);
	z.pixels.assign(pixels, pixels + n);
	z.plane.assign(Plane.begin(), Plane.begin() + n);
	const bool behind = BehindProv.size() == Plane.size();
	if (behind) {
		z.behind.assign(BehindProv.begin(), BehindProv.begin() + n);
		z.behindIdx.assign(BehindIdx.begin(), BehindIdx.begin() + n);
	} else {
		z.behind.clear();
		z.behindIdx.clear();
	}
	if (behind && Behind2Prov.size() == Plane.size()) {
		z.behind2.assign(Behind2Prov.begin(), Behind2Prov.begin() + n);
		z.behind2Idx.assign(Behind2Idx.begin(), Behind2Idx.begin() + n);
	} else {
		z.behind2.clear();
		z.behind2Idx.clear();
	}
	if (BlendLit.size() == Plane.size())
		z.blendLit.assign(BlendLit.begin(), BlendLit.begin() + n);
	else
		z.blendLit.clear();
	z.overlays = Overlays; // (the view's effect layers go with its picture)
	z.dstW = z.dstH = 0;
	++z.gen;
}

void AfterZoom(const Surface &out, Rectangle dst)
{
	ZoomCapture &z = ZoomLive;
	if (!Active || out.surface != Target || !OnMainThread() || !EnsurePlane() || z.rows == 0) return;
	z.dstX = out.region.x + dst.position.x;
	z.dstY = out.region.y + dst.position.y;
	z.dstW = dst.size.width;
	z.dstH = dst.size.height;
	const uint32_t serial = ++NextSerial;
	const auto *pixels = static_cast<const uint8_t *>(Target->pixels);
	const int x0 = std::max(z.dstX, 0), x1 = std::min(z.dstX + z.dstW, Target->w);
	const int y0 = std::max(z.dstY, 0), y1 = std::min(z.dstY + z.dstH, PlaneHeight);
	for (int y = y0; y < y1; ++y) {
		for (int x = x0; x < x1; ++x) {
			const size_t at = static_cast<size_t>(y) * PlanePitch + x;
			PixelProvenance p {};
			p.free = FreeZoomed;
			p.written = pixels[at];
			p.serial = serial;
			Plane[at] = p;
		}
	}
}

void NewScene()
{
	Overlays.clear();
	QueuedIcons.clear();
}

void ForgetView(const Surface &out)
{
	if (!Active || out.surface != Target || !EnsurePlane()) return;
	// Not cleared here (a few MB every frame): the pixels drawn before now are told apart by their serial (Stale) and cleared as the frame
	// is composed
	ZoomLive.rows = 0; // (a zoomed view captures its picture anew: BeforeZoom)
	ZoomLive.plane.clear();
	ZoomLive.behind.clear();
	ZoomLive.behind2.clear();
	ZoomLive.overlays.clear();
	++ZoomLive.gen;
	ViewX0 = std::max(out.region.x, 0);
	ViewY0 = std::max(out.region.y, 0);
	ViewX1 = std::min(out.region.x + out.region.w, Target->w);
	ViewY1 = std::min(out.region.y + out.region.h, Target->h);
	SceneSerial = NextSerial;
	DrawLights.clear();
	DrawFeet.clear();
	DrawGlows.clear();
	DrawLevels.clear();
	BlendAlphas.clear();
	DrawOutlines.clear();
	DrawTrnSpecs.clear();
	DrawLightSpecs.clear();
	LiveDynLight.casters.clear();
	++ViewClock;
}

namespace {

/** The pack file of the hero frame ``path`` ("plrgfx/warrior/wls/wlsas/0.3.png") holding ``choice``: its composed frame, if it has one (as SpriteScope looks). */
std::string HeldFileOf(const HeldChoice &choice, const std::string &path)
{
	std::string palette;
	std::string file = choice.folder + "/" + path;
	return PackImage(file, palette) ? file : std::string();
}

/** The pictures the hero frames ``keys`` (Sprites keys) of a hero holding ``choice`` (nullptr: none) are drawn with, as SpriteScope picks them. Under ImagesMutex. */
void HeroFrameFiles(const HeldChoice *choice, const std::vector<const uint8_t *> &keys, std::vector<AheadFile> &out)
{
	for (const uint8_t *key : keys) {
		const auto found = Sprites.find(key);
		if (found == Sprites.end()) continue;
		const SpriteEntry &entry = found->second;
		if (entry.w <= 0 || entry.h <= 0 || entry.stem.compare(0, 14, "sprite/plrgfx/") != 0) continue;
		std::string file;
		if (choice != nullptr) file = HeldFileOf(*choice, entry.stem.substr(7) + entry.frame);
		if (file.empty()) file = entry.Key(entry.swapArt ? entry.recolour : std::string());
		out.push_back(AheadFile { std::move(file), entry.w, entry.h, key });
	}
}

/**
 * The image of ``want``, added (not loaded) if new and its frame holding it (as a draw would: let go of when the game frees the sprite); 0
 * when the pack has none, or it is held art the level loader can't add (RoomForHeld). Under ImagesMutex.
 */
uint32_t AheadImage(const AheadFile &want, std::string &palette)
{
	uint32_t id = 0;
	const auto found = ImageIds.find(want.file);
	if (found != ImageIds.end()) {
		id = found->second;
		if (id != 0 && !PackImage(want.file, palette)) id = 0;
	} else if (!PackImage(want.file, palette)) {
		ImageIds.emplace(want.file, 0);
	} else if (!HeroArtFile(want.file) || RoomForHeld()) { // (else drawn first, then loaded: see AddImage)
		id = AddImage(DescribeImage(want.file, palette, want.loW, want.loH));
	}
	if (id == 0) return 0;
	const auto entry = Sprites.find(want.key);
	if (entry != Sprites.end()) HoldFor(entry->second, id);
	return id;
}

/**
 * Loads ``files`` ahead of their first draws: on a loader's thread (the level loader: before its loading screen ends) right away, on threads
 * of its own, within the budget; on the main thread by the Decoder, after what draws are missing.
 */
void LoadAhead(const std::vector<AheadFile> &files)
{
	if (files.empty()) return;
	if (OnMainThread()) {
		const std::lock_guard<std::mutex> lock(ImagesMutex);
		for (const AheadFile &want : files) {
			std::string palette;
			const uint32_t id = AheadImage(want, palette);
			if (id != 0) QueueDecode(id, false);
		}
		return;
	}
	struct Item {
		uint32_t id = 0;
		std::string file;
		std::string palette;
		HdImage img;
		bool ok = false;
	};
	std::vector<Item> work;
	{
		const std::lock_guard<std::mutex> lock(ImagesMutex);
		std::unordered_set<uint32_t> seen;
		for (const AheadFile &want : files) {
			std::string palette;
			const uint32_t id = AheadImage(want, palette);
			if (id == 0 || Images[id].resident || Images[id].failed || !seen.insert(id).second) continue;
			Item item;
			item.id = id;
			item.file = want.file;
			item.palette = std::move(palette);
			item.img.loW = Images[id].loW;
			item.img.loH = Images[id].loH;
			item.img.spriteW = Images[id].spriteW;
			item.img.spriteH = Images[id].spriteH;
			item.img.boxed = Images[id].boxed;
			item.img.boxDx = Images[id].boxDx;
			item.img.boxDy = Images[id].boxDy;
			work.push_back(std::move(item));
		}
	}
	if (work.empty()) return;
	const size_t nThreads = std::min<size_t>({ work.size(), std::max<size_t>(1, std::thread::hardware_concurrency()), 16 });
	std::atomic<size_t> next { 0 };
	auto worker = [&]() {
		for (;;) {
			if (BudgetBytes != 0 && ResidentBytes.load(std::memory_order_relaxed) > BudgetBytes) break;
			const size_t i = next.fetch_add(1, std::memory_order_relaxed);
			if (i >= work.size()) break;
			work[i].ok = LoadImage(work[i].file, work[i].palette, work[i].img);
			if (work[i].ok) Precompute(work[i].img);
		}
	};
	std::vector<std::thread> pool;
	for (size_t t = 1; t < nThreads; ++t)
		pool.emplace_back(worker);
	worker();
	for (std::thread &t : pool)
		t.join();
	const std::lock_guard<std::mutex> lock(ImagesMutex);
	const uint32_t now = UseClock.load(std::memory_order_relaxed);
	for (Item &item : work) {
		if (!item.ok) continue;
		HdImage &dst = Images[item.id];
		if (dst.resident) {
			Unload(item.img);
			continue;
		}
		InstallPixels(dst, item.img);
		dst.lastUse = now;
		dst.untouched = true;
	}
}

/**
 * A hero frame is drawn on the main thread during play: the other frames of its sprite file (each direction's), with what the hero holds
 * now, are loaded ahead by the Decoder, once (a hero the level loader didn't see: one who came to the level, or changed what it holds).
 * Under ImagesMutex.
 */
void HeroAhead(const SpriteEntry &entry)
{
	if (!DecodeAsync.load(std::memory_order_relaxed) || !OnMainThread() || entry.owner == nullptr) return;
	std::vector<const HeldChoice *> &done = AheadOwners[entry.owner];
	if (std::find(done.begin(), done.end(), HeldNow) != done.end()) return;
	done.push_back(HeldNow);
	const auto owned = Owners.find(entry.owner);
	if (owned == Owners.end()) return;
	std::vector<AheadFile> files;
	HeroFrameFiles(HeldNow, owned->second, files);
	for (const AheadFile &want : files) {
		std::string palette;
		const uint32_t id = AheadImage(want, palette);
		if (id != 0) QueueDecode(id, false);
	}
}

/** Computes and caches the opaque bounding box of a non-world CLX sprite from its RLE run lengths (without decoding pixel values). */
void ComputeClxBounds(ClxSprite clx, SpriteEntry &entry)
{
	if (entry.clxBoundsReady) return;
	entry.clxBoundsReady = true;
	const int w = clx.width();
	const int h = clx.height();
	if (w <= 0 || h <= 0) return;
	const uint8_t *src = clx.pixelData();
	const uint8_t *end = src + clx.pixelDataSize();
	int minX = w, maxX = -1, minY = h, maxY = -1;
	int x = 0, y = h - 1;
	while (src < end && y >= 0) {
		const uint8_t control = *src;
		if (control < 0x80) {
			++src;
			int rem = control;
			while (rem > 0 && y >= 0) {
				const int take = std::min(rem, w - x);
				x += take;
				rem -= take;
				if (x >= w) {
					x = 0;
					--y;
				}
			}
		} else {
			int len = 0;
			if (control < 0xBE) {
				len = 0xBE - control;
				src += 2;
			} else {
				len = 256 - control;
				src += 1 + len;
			}
			int rem = len;
			while (rem > 0 && y >= 0) {
				const int take = std::min(rem, w - x);
				if (take > 0) {
					minX = std::min(minX, x);
					maxX = std::max(maxX, x + take - 1);
					minY = std::min(minY, y);
					maxY = std::max(maxY, y);
				}
				x += take;
				rem -= take;
				if (x >= w) {
					x = 0;
					--y;
				}
			}
		}
	}
	entry.clxMinX = static_cast<int16_t>(minX);
	entry.clxMaxX = static_cast<int16_t>(maxX);
	entry.clxMinY = static_cast<int16_t>(minY);
	entry.clxMaxY = static_cast<int16_t>(maxY);
}

} // namespace

bool DrawSprite(const Surface &out, Point position, ClxSprite clx, const uint8_t *drawTrn, const Lightmap *lightmap, bool blended)
{
	if (!Active || out.surface == nullptr) return false;
	if (!OnMainThread() || out.surface != Target) {
		std::unique_lock<std::recursive_mutex> offLock(OffThreadMutex, std::defer_lock);
		if (!OnMainThread()) offLock.lock();
		if (FindOffscreen(out.surface) == nullptr) return false; // untracked temporary surface (e.g. LoadCharPanel SurfaceToClx)
	}
	uint32_t image = 0;
	bool hasOwnSwapArt = false;
	uint32_t fx = 0;
	int clipMinX = 0, clipMaxX = -1, clipMinY = 0, clipMaxY = -1;
	bool applyNonWorldClip = false;
	{
		std::unique_lock<std::mutex> lock(ImagesMutex);
		const auto found = Sprites.find(clx.pixelData());
		if (found == Sprites.end() || found->second.check != Checksum(clx)) {
			// A sprite of a game file the pack has no art for at all stops the game (unless the frame is blank); one the game made at run time
			// (SurfaceToClx: never registered) is drawn as the game draws it
			const auto bare = BareSprites.find(clx.pixelData());
			if (bare == BareSprites.end() || bare->second.check != Checksum(clx)) return false;
			SpriteEntry probe;
			ComputeClxBounds(clx, probe);
			if (probe.clxMaxX < probe.clxMinX) return true;
			const BareSprite what = bare->second;
			lock.unlock(); // (app_fatal shuts the game down)
			MissingArt(SpriteWhat(what.stem, what.frame), what.stem + what.frame, "the pack has no art for this sprite");
			return true; // (only a test's handler returns: nothing drawn)
		}
		SpriteEntry &entry = found->second;
		if (entry.stem.compare(0, 14, "sprite/plrgfx/") == 0) HeroAhead(entry);
		bool held = false;
		if (HeldNow != nullptr && entry.stem.compare(0, 14, "sprite/plrgfx/") == 0) {
			if (entry.heldFor != HeldNow || entry.heldWho != HeldWho || entry.heldGeneration != HeldGeneration) {
				LetGoOfHeld(entry);
				const std::string path = entry.stem.substr(7) + entry.frame;
				const uint32_t art = ImageId(HeldNow->folder + "/" + path, clx.width(), clx.height());
				entry.heldFor = HeldNow;
				entry.heldWho = HeldWho;
				entry.heldGeneration = HeldGeneration;
				entry.heldImage = art;
				if (art != 0) {
					Hold(art);
					std::vector<const uint8_t *> &frames = HeldHero->frames;
					if (frames.size() >= 1024 && (frames.size() & (frames.size() - 1)) == 0) {
						frames.erase(std::remove_if(frames.begin(), frames.end(), [](const uint8_t *key) {
							const auto other = Sprites.find(key);
							return other == Sprites.end() || other->second.heldWho != HeldWho || other->second.heldImage == 0;
						}),
						    frames.end());
					}
					frames.push_back(clx.pixelData());
				}
			}
			image = entry.heldImage;
			if (image != 0 && !ResidentForDraw(image)) image = 0; // (composing in the background: the set's art meanwhile)
			held = image != 0;
		}
		// The most specific art the pack has (and can load): a unique item's own, a dropped item graphic's own, the unique monster's its TRN
		// names, the monster's look, the sprite's swap, itself. Each is loaded for this draw if it isn't (ResidentForDraw); one that can't
		// be gives way to the next.
		const auto drawable = [](uint32_t id) { return id != 0 && ResidentForDraw(id) ? id : 0U; };
		if (image == 0 && ItemUnique != nullptr && entry.recolour.empty()) {
			if (entry.uniqueFor != ItemUnique || entry.uniqueGeneration != ItemUniqueGeneration) {
				entry.uniqueImage = ImageId(entry.Key(ItemUnique->name), clx.width(), clx.height());
				entry.uniqueFor = ItemUnique;
				entry.uniqueGeneration = ItemUniqueGeneration;
			}
			image = drawable(entry.uniqueImage);
		}
		if (image == 0 && !ItemArt.empty() && entry.recolour.empty())
			image = drawable(ImageId(entry.Key(ItemArt), clx.width(), clx.height()));
		if (const NamedTrn *unique = image == 0 ? TrnNamed(drawTrn) : nullptr; unique != nullptr) {
			if (!unique->own.empty())
				image = drawable(ImageId(entry.Key(entry.recolour + "+" + unique->own), clx.width(), clx.height()));
			if (image == 0)
				image = drawable(ImageId(entry.Key(entry.recolour + "+" + unique->name), clx.width(), clx.height()));
			hasOwnSwapArt = image != 0;
		}
		if (image == 0 && LookNow && !LookTables.empty() && entry.stem.compare(0, 16, "sprite/monsters/") == 0) {
			const std::string family = entry.stem.substr(7, entry.stem.rfind('/') - 7);
			const std::string keys = LookOf(family, LookSeedNow);
			if (!keys.empty())
				image = drawable(ImageId("vlayered/" + keys + "/" + entry.stem.substr(7) + (entry.swapArt ? "@" + entry.recolour : std::string()) + entry.frame, clx.width(), clx.height()));
		}
		if (image == 0 && entry.swapArt)
			image = drawable(ImageId(entry.Key(entry.recolour), clx.width(), clx.height()));
		if (image == 0)
			image = drawable(ImageId(entry.Key({}), clx.width(), clx.height()));
		if (image == 0 || Images[image].w == 0 || Images[image].loW <= 0 || Images[image].loH <= 0) {
			// A frame of a sprite the pack has art for, without art of its own: a blank frame (no opaque pixel: nothing to draw) needs none;
			// any other stops the game, naming what is missing
			ComputeClxBounds(clx, entry);
			if (entry.clxMaxX < entry.clxMinX) return true;
			const std::string file = entry.Key({});
			const std::string what = SpriteWhat(entry.stem, entry.frame);
			const std::string reason = MissingReason(file);
			lock.unlock(); // (app_fatal shuts the game down)
			MissingArt(what, file, reason);
			return true; // (only a test's handler returns: nothing drawn)
		}
		HdImage &img = Images[image];
		img.lastUse = UseClock.load(std::memory_order_relaxed);
		img.untouched = false;
		if (!held) HoldFor(entry, image);
		if (img.reach.empty()) ComputeReach(img);
		if (img.artSource.empty()) ComputeArtSource(img);
		if (OnMainThread() && out.surface == Target) {
			fx = FxOf(image, entry);
			if (!img.world && fx == 0 && !img.boxed) {
				ComputeClxBounds(clx, entry);
				if (entry.clxMaxX >= entry.clxMinX) {
					clipMinX = entry.clxMinX - 6;
					clipMaxX = entry.clxMaxX + 6;
					clipMinY = entry.clxMinY - 6;
					clipMaxY = entry.clxMaxY + 6;
					applyNonWorldClip = true;
				}
			}
		}
	}

	HdImage &img = Images[image];
	const int left = out.region.x + position.x;
	const int top = out.region.y + position.y - clx.height() + 1;
	const int spriteW = clx.width();
	const int spriteH = clx.height();
	const int drawLeft = left + (img.boxed ? img.boxDx : 0);
	const int drawTop = top + (img.boxed ? img.boxDy : 0);

	const bool lightTable = drawTrn != nullptr && drawTrn >= LightTablesBegin && drawTrn < LightTablesEnd;
	const bool recoloured = !hasOwnSwapArt && drawTrn != nullptr && !lightTable;
	const bool useArtMatch = lightTable && !recoloured && img.hasRef && lightmap == nullptr;
	uint8_t shade = ShadeLevel;
	if (recoloured || useArtMatch) {
		shade = ShadeDraw;
	} else if (!lightTable && lightmap == nullptr) {
		shade = ShadeUnlit;
	}
	const uint8_t fixedLight = lightTable ? LightLevelOf(drawTrn) : 0;

	if (!OnMainThread() || out.surface != Target) {
		std::unique_lock<std::recursive_mutex> offLock(OffThreadMutex, std::defer_lock);
		if (!OnMainThread()) offLock.lock();
		Offscreen *off = FindOffscreen(out.surface);
		if (off == nullptr) return false;
		const int x0 = std::max({ drawLeft, out.region.x, 0 });
		const int y0 = std::max({ drawTop, out.region.y, 0 });
		const int x1 = std::min({ drawLeft + img.loW, out.region.x + out.region.w, out.surface->w });
		const int y1 = std::min({ drawTop + img.loH, out.region.y + out.region.h, out.surface->h });
		if (x0 >= x1 || y0 >= y1) return true;
		const uint32_t serial = ++NextSerial;
		auto *pixels = static_cast<uint8_t *>(out.surface->pixels);
		const int pitch = out.surface->pitch;
		const uint8_t *map = hasOwnSwapArt ? nullptr : drawTrn;
		for (int y = y0; y < y1; ++y) {
			const int sy = y - drawTop;
			const uint8_t *reachRow = &img.reach[static_cast<size_t>(sy) * img.loW];
			const uint8_t *srcRow = &img.artSource[static_cast<size_t>(sy) * img.loW];
			const size_t rowAt = static_cast<size_t>(y) * pitch;
			for (int x = x0; x < x1; ++x) {
				const int sx = x - drawLeft;
				if (reachRow[sx] == 0) continue;
				const size_t at = rowAt + x;
				const uint8_t srcIdx = srcRow[sx];
				const uint8_t lit = map != nullptr ? map[srcIdx] : srcIdx;
				off->plane[at] = { image, static_cast<int16_t>(drawLeft), static_cast<int16_t>(drawTop), srcIdx, lit, 0, 0,
					ShadeUnlit, fixedLight, 0, 0, 0, serial };
				pixels[at] = lit;
			}
		}
		return true;
	}

	if (!EnsurePlane()) return true;
	if (BehindProv.size() != Plane.size()) {
		BehindProv.assign(Plane.size(), PixelProvenance {});
		BehindIdx.assign(Plane.size(), 0);
		Behind2Prov.assign(Plane.size(), PixelProvenance {});
		Behind2Idx.assign(Plane.size(), 0);
	}
	if (blended && BlendLit.size() != Plane.size()) BlendLit.assign(Plane.size(), 0);

	const bool outlined = TrackOutline != 0;
	if (outlined) ComputeOutline(img, TrackOutlineSkipShadow);
	const int pad = outlined ? 1 : 0;
	int x0 = std::max({ drawLeft - pad, out.region.x, 0 });
	int y0 = std::max({ drawTop - pad, out.region.y, 0 });
	int x1 = std::min({ drawLeft + img.loW + pad, out.region.x + out.region.w, Target->w });
	int y1 = std::min({ drawTop + img.loH + pad, out.region.y + out.region.h, Target->h });
	if (applyNonWorldClip) {
		x0 = std::max(x0, left + clipMinX);
		x1 = std::min(x1, left + clipMaxX + 1);
		y0 = std::max(y0, top + clipMinY);
		y1 = std::min(y1, top + clipMaxY + 1);
	}
	if (x0 >= x1 || y0 >= y1) return true;

	const uint32_t serial = ++NextSerial;
	if (ActiveCasterScope.active) {
		LiveDynLight.casters.push_back({ image, ActiveCasterScope.footWx, ActiveCasterScope.footWy,
		    ActiveCasterScope.footSx, ActiveCasterScope.footSy, static_cast<int16_t>(drawLeft), static_cast<int16_t>(drawTop),
		    img.hasShadow2 });
	}
	if (BlendAlphaNow != 0) BlendAlphas[serial] = BlendAlphaNow;
	if (outlined && (TrackOutlineColor != 0 || TrackOutlineSkipShadow)) {
		DrawOutlines[serial] = { TrackOutlineColor, TrackOutlineSkipShadow };
	}
	if (img.world && !img.isTile) DrawFeet[serial] = static_cast<int16_t>(SpriteFootRow(out.region.y + position.y));
	if (CastGlowOn && img.figure) DrawGlows[serial] = ActiveCastGlow;
	if (MinBright > 0 && img.monster) {
		uint8_t weight = 0;
		if (drawTrn == nullptr) {
			weight = 255;
		} else if (lightTable) {
			weight = FloorWeightOfLevel(fixedLight);
		}
		DrawLights[serial] = weight;
	}
	if (recoloured) {
		DrawTrnSpec spec;
		std::copy_n(drawTrn, 256, spec.trn.begin());
		spec.hasRef = img.hasRef;
		spec.townRef = img.townRef;
		if (img.hasRef) spec.ref = img.ref;
		const std::vector<uint32_t> &hist = ArtIndexHistogram(img);
		for (size_t s = 1; s < hist.size(); ++s)
			if (hist[s] != 0) spec.artCounts.emplace_back(static_cast<uint8_t>(s), hist[s]);
		DrawTrnSpecs[serial] = spec;
		if (LightTintOn.load(std::memory_order_relaxed) && lightTable) DrawLevels[serial] = fixedLight;
	} else if (useArtMatch) {
		if (img.lumaHist.empty()) LumaHistogram(img);
		DrawLightSpecs[serial] = { img.palette, fixedLight, image };
	}

	auto *pixels = static_cast<uint8_t *>(Target->pixels);
	const int pitch = Target->pitch;
	const bool haveBehind2 = Behind2Prov.size() == Plane.size();
	const bool haveBlendLit = !BlendLit.empty();
	const uint8_t blendBit = blended ? 1 : 0;
	const uint8_t outlineBit = outlined ? 1 : 0;
	const int reachOff = outlined ? (drawLeft - 1) : drawLeft;
	const int reachStride = outlined ? (img.loW + 2) : img.loW;
	const uint8_t *reachBase = outlined ? img.outlineReach.data() : img.reach.data();
	const int reachTop = outlined ? (drawTop - 1) : drawTop;
	const uint8_t *artSrc = img.artSource.data();
	// What the game's 8-bit picture shows of each pixel: its art index through the draw's TRN or light table (art of the TRN's own already
	// shows it), or the lightmap's light, and half over what was there for a see-through draw (paletteTransparencyLookup, as the game blends).
	// An outline pixel beyond the art shows the outline's colour.
	const uint8_t *map = hasOwnSwapArt ? nullptr : drawTrn;
	const uint8_t outlineIndex = TrackOutlineColor;

	for (int y = y0; y < y1; ++y) {
		const uint8_t *reachRow = reachBase + static_cast<size_t>(y - reachTop) * reachStride;
		const int sy = y - drawTop;
		const uint8_t *srcRow = (sy >= 0 && sy < img.loH) ? artSrc + static_cast<size_t>(sy) * img.loW : nullptr;
		const size_t rowAt = static_cast<size_t>(y) * pitch;
		const uint8_t *rowLights = lightmap != nullptr ? lightmap->getLightingAt(pixels + rowAt + x0) : nullptr;
		const bool inSpriteY = (y >= top && y < top + spriteH);
		for (int x = x0; x < x1; ++x) {
			if (reachRow[x - reachOff] == 0) continue;
			const size_t at = rowAt + x;
			const uint8_t current = pixels[at];
			PixelProvenance behind = Plane[at];
			uint8_t index = current;
			if (behind.blend != 0 && !IsTint(behind, index)) {
				if (behind.image != 0 && behind.written == index && haveBlendLit && at < BlendLit.size()) index = behind.written = BlendLit[at];
				behind.blend = 0;
			}
			if ((behind.free != 0 || behind.blend != 0) && haveBehind2) {
				Behind2Prov[at] = BehindProv[at];
				Behind2Idx[at] = BehindIdx[at];
			}
			BehindProv[at] = behind;
			BehindIdx[at] = index;
			const int sx = x - drawLeft;
			const uint8_t srcIdx = (srcRow != nullptr && sx >= 0 && sx < img.loW) ? srcRow[sx] : 0;
			const uint8_t light = rowLights != nullptr ? static_cast<uint8_t>(rowLights[x - x0] & 15) : fixedLight;
			uint8_t lit = outlineIndex;
			if (srcIdx != 0) {
				lit = map != nullptr ? map[srcIdx] : srcIdx;
				if (rowLights != nullptr) lit = lightmap->adjustColor(lit, light);
			}
			uint8_t written = lit;
			if (blended) {
				BlendLit[at] = lit;
				written = paletteTransparencyLookup[current][lit];
			}
			// Foliage covers sprites inside their own rectangle (free == 1); box extensions outside stay over foliage (free == 2)
			const uint8_t freeBit = (inSpriteY && x >= left && x < left + spriteW) ? 1 : 2;
			Plane[at] = { image, static_cast<int16_t>(drawLeft), static_cast<int16_t>(drawTop), srcIdx, written, freeBit, 0,
				shade, light, blendBit, outlineBit, 0, serial };
			pixels[at] = written;
		}
	}

	if (fx != 0) {
		Fx = { fx, left, top, std::max(out.region.x, 0), std::max(out.region.y, 0),
			std::min(out.region.x + out.region.w, Target->w), std::min(out.region.y + out.region.h, Target->h) };
		const uint32_t savedSerial = TrackSerial;
		TrackSerial = serial;
		AddOverlay();
		TrackSerial = savedSerial;
		Fx.fx = 0;
	}
	return true;
}

void SetMissingArtHandler(MissingArtHandler handler)
{
	MissingArtHook = handler;
}

uint32_t NextUiSerial()
{
	return OnMainThread() ? ++NextSerial : 0;
}

void MarkUi(const uint8_t *dst, unsigned n, uint32_t serial)
{
	if (!Active || serial == 0 || !OnMainThread() || Target == nullptr || Plane.empty()) return;
	const uintptr_t off = reinterpret_cast<uintptr_t>(dst) - reinterpret_cast<uintptr_t>(Target->pixels);
	if (off >= Plane.size() || n > Plane.size() - off) return;
	PixelProvenance *p = Plane.data() + off;
	for (unsigned i = 0; i < n; ++i) {
		p[i] = {};
		p[i].written = dst[i];
		p[i].serial = serial;
	}
}

std::vector<uint8_t> OutlineMask(const uint32_t *argb, int w, int h, int scale, bool skipShadow, uint8_t shadowAlpha)
{
	const int n = std::max(scale, 1);
	const int ow = w + 2 * n;
	const int oh = h + 2 * n;
	std::vector<uint8_t> result(static_cast<size_t>(ow) * oh, 0);
	// The picture's opaque pixels, and the box round them that the work is done in (the outline reaches n pixels out)
	int bx0 = w, by0 = h, bx1 = -1, by1 = -1;
	for (int y = 0; y < h; ++y) {
		for (int x = 0; x < w; ++x) {
			if ((argb[static_cast<size_t>(y) * w + x] >> 24) == 0) continue;
			bx0 = std::min(bx0, x);
			by0 = std::min(by0, y);
			bx1 = std::max(bx1, x);
			by1 = std::max(by1, y);
		}
	}
	if (bx1 < 0) return result;
	const int bridgeBlack = skipShadow ? 4 * n : 0;  // pure black this close to the coloured figure (closing) is the figure's own
	const int bridgeGap = skipShadow ? 2 * n : 0;    // gaps this narrow (closing radius) are the figure's
	const int minHole = skipShadow ? 64 * n * n : 1; // enclosed holes this large are outlined like the outside
	const int pad = std::max(bridgeBlack, bridgeGap) + n + 2;
	const int gx0 = bx0 - pad, gy0 = by0 - pad; // grid cell (0, 0) in picture coordinates
	const int gw = bx1 - bx0 + 1 + 2 * pad;
	const int gh = by1 - by0 + 1 + 2 * pad;
	const size_t cells = static_cast<size_t>(gw) * gh;
	std::vector<uint8_t> solid(cells, 0), black(cells, 0), alpha(cells, 0);
	bool anyBlack = false;
	for (int y = by0; y <= by1; ++y) {
		for (int x = bx0; x <= bx1; ++x) {
			const uint32_t px = argb[static_cast<size_t>(y) * w + x];
			const uint8_t a = static_cast<uint8_t>(px >> 24);
			if (a == 0) continue;
			const size_t g = static_cast<size_t>(y - gy0) * gw + (x - gx0);
			alpha[g] = a;
			if (skipShadow && shadowAlpha != 0) {
				// marked: the shadow is exactly the pixels of its alpha (opaque, as drawn); black elsewhere is the figure's
				if (a == shadowAlpha) {
					black[g] = 1;
					alpha[g] = 255;
				} else {
					solid[g] = 1;
				}
			} else if (skipShadow && (px & 0x00FFFFFFU) == 0) {
				black[g] = 1;
				anyBlack = true;
			} else {
				solid[g] = 1;
			}
		}
	}
	std::vector<int32_t> dist;
	std::vector<uint8_t> closed;
	if (anyBlack) {
		// Pure black is both the baked ground shadow and the figure's darkest shading: the black within the coloured figure's closing is the
		// figure's (else the shadow, flooded as outside, carries the outline into dark legs, armour and crevices)
		CloseMaskCoarse(solid, gw, gh, bridgeBlack, /*all=*/false, closed, dist);
		for (size_t i = 0; i < cells; ++i)
			if (black[i] != 0 && closed[i] != 0) solid[i] = 1;
	}
	if (bridgeGap > 0) {
		CloseMaskCoarse(solid, gw, gh, bridgeGap, /*all=*/true, closed, dist);
		for (size_t i = 0; i < cells; ++i)
			solid[i] |= closed[i];
	}
	// Outside: what is not the figure, flooded from the grid's edge; an enclosed hole of minHole cells or more counts as outside too
	std::vector<uint8_t> outside(cells, 0);
	std::vector<int> queue;
	std::vector<int> component;
	const auto flood = [&](int start, uint8_t mark, std::vector<int> &visited) {
		visited.clear();
		outside[start] = mark;
		visited.push_back(start);
		for (size_t head = 0; head < visited.size(); ++head) {
			const int c = visited[head];
			const int cx = c % gw, cy = c / gw;
			const int next[4] = { cx > 0 ? c - 1 : -1, cx + 1 < gw ? c + 1 : -1, cy > 0 ? c - gw : -1, cy + 1 < gh ? c + gw : -1 };
			for (const int q : next) {
				if (q < 0 || solid[q] != 0 || outside[q] != 0) continue;
				outside[q] = mark;
				visited.push_back(q);
			}
		}
	};
	flood(0, 1, queue); // (the grid's edge is free: pad > the closings' reach)
	for (size_t i = 0; i < cells; ++i) {
		if (solid[i] != 0 || outside[i] != 0) continue;
		flood(static_cast<int>(i), 2, component);
		if (static_cast<int>(component.size()) >= minHole) {
			for (const int c : component)
				outside[c] = 1;
		}
	}
	// The figure: every cell not outside. The outline: the anti-aliased disk of radius n - 1/2 round each of the figure's edge cells (a cell next
	// to an outside or partly transparent one), kept on outside cells and on the figure's own partly transparent pixels (as before); a source
	// cell weighs its alpha (a cell filled in: 255)
	const float radius = std::max(1.0F, static_cast<float>(n) - 0.5F);
	struct Tap {
		int dx, dy;
		uint32_t weight; // 0..256
	};
	std::vector<Tap> kernel;
	for (int dy = -n; dy <= n; ++dy) {
		for (int dx = -n; dx <= n; ++dx) {
			const float d = std::sqrt(static_cast<float>(dx * dx + dy * dy));
			const float wt = std::clamp(radius + 0.5F - d, 0.0F, 1.0F);
			if (wt > 0.0F) kernel.push_back({ dx, dy, static_cast<uint32_t>(wt * 256.0F + 0.5F) });
		}
	}
	const auto takes = [&](size_t g) { return outside[g] == 1 || (alpha[g] > 0 && alpha[g] < 255); };
	for (int gy = 1; gy < gh - 1; ++gy) {
		for (int gx = 1; gx < gw - 1; ++gx) {
			const size_t g = static_cast<size_t>(gy) * gw + gx;
			if (outside[g] == 1) continue;
			if (!takes(g - 1) && !takes(g + 1) && !takes(g - gw) && !takes(g + gw) && !takes(g - gw - 1) && !takes(g - gw + 1) && !takes(g + gw - 1) && !takes(g + gw + 1) && !takes(g))
				continue;
			const uint32_t a = alpha[g] != 0 && black[g] == 0 ? alpha[g] : 255U;
			for (const Tap &t : kernel) {
				const int tx = gx + t.dx, ty = gy + t.dy;
				if (tx < 0 || ty < 0 || tx >= gw || ty >= gh) continue;
				const int ox = tx + gx0 + n, oy = ty + gy0 + n;
				if (ox < 0 || oy < 0 || ox >= ow || oy >= oh) continue;
				if (!takes(static_cast<size_t>(ty) * gw + tx)) continue;
				uint8_t &dst = result[static_cast<size_t>(oy) * ow + ox];
				dst = std::max(dst, static_cast<uint8_t>((a * t.weight + 128U) >> 8));
			}
		}
	}
	return result;
}

OutlineScope::OutlineScope(const Surface &out, ClxSprite clx, bool enabled, uint8_t color, bool skipShadow, const uint8_t *drawTrn)
{
	if (!enabled || !Active || out.surface != Target || !EnsurePlane() || BehindProv.size() != Plane.size())
		return;
	bool hasArt = false;
	{
		const std::lock_guard<std::mutex> lock(ImagesMutex);
		const auto found = Sprites.find(clx.pixelData());
		if (found != Sprites.end() && found->second.check == Checksum(clx)) {
			const SpriteEntry &entry = found->second;
			if (HeldNow != nullptr && entry.stem.compare(0, 14, "sprite/plrgfx/") == 0) {
				const std::string path = entry.stem.substr(7) + entry.frame;
				std::string pal;
				hasArt = PackImage(HeldNow->folder + "/" + path, pal);
			}
			if (!hasArt && ItemUnique != nullptr && entry.recolour.empty())
				hasArt = Manifest.count(entry.Key(ItemUnique->name)) != 0;
			if (!hasArt && !ItemArt.empty() && entry.recolour.empty())
				hasArt = Manifest.count(entry.Key(ItemArt)) != 0;
			if (!hasArt && drawTrn != nullptr) {
				if (const NamedTrn *unique = TrnNamed(drawTrn); unique != nullptr) {
					if (!unique->own.empty())
						hasArt = Manifest.count(entry.Key(entry.recolour + "+" + unique->own)) != 0;
					if (!hasArt)
						hasArt = Manifest.count(entry.Key(entry.recolour + "+" + unique->name)) != 0;
				}
			}
			if (!hasArt && entry.swapArt)
				hasArt = Manifest.count(entry.Key(entry.recolour)) != 0;
			if (!hasArt)
				hasArt = Manifest.count(entry.Key({})) != 0;
		}
	}
	if (!hasArt) return;
	active_ = true;
	prev_ = TrackOutline;
	prevColor_ = TrackOutlineColor;
	TrackOutline = 1;
	TrackOutlineColor = color;
	TrackOutlineSkipShadow = skipShadow;
}

void OutlineScope::finish()
{
	if (!active_) return;
	TrackOutline = prev_;
	TrackOutlineColor = prevColor_;
	TrackOutlineSkipShadow = false;
	active_ = false;
}

OutlineScope::~OutlineScope()
{
	finish();
}

namespace {

/** TileVariantFile for art under ``kind`` ("tile", "prop"). */
std::string VariantFile(std::string_view kind, std::string_view tileset, uint16_t pillar, Point tile, int period, int hashes)
{
	if (tile.x < 0 || tile.y < 0) return {};
	const std::string stem = std::string(kind) + "/" + std::string(tileset) + "/" + std::to_string(pillar) + "@";
	if (period > 0) return stem + std::to_string(tile.x % period) + "-" + std::to_string(tile.y % period) + ".png";
	if (hashes > 0) {
		uint32_t h = static_cast<uint32_t>(tile.x) * 73856093U ^ static_cast<uint32_t>(tile.y) * 19349663U;
		h ^= h >> 13;
		h *= 0x5bd1e995U;
		h ^= h >> 15;
		return stem + "h" + std::to_string(h % static_cast<uint32_t>(hashes)) + ".png";
	}
	return {};
}

} // namespace

std::string TileVariantFile(std::string_view tileset, uint16_t pillar, Point tile, int period, int hashes)
{
	return VariantFile("tile", tileset, pillar, tile, period, hashes);
}

namespace {

std::string PillarMissing;       ///< what the open PillarScope draws, when the pack has no art for it (DrawTile stops the game)
std::string PillarMissingFile;   ///< the file it looked for
std::string PillarMissingReason; ///< and why there is none

/** Whether the pack has art for any pillar of the level's tileset (a tileset it has none for is drawn as the game draws it). Under ImagesMutex. */
bool TilesetHasArt()
{
	static std::string known;
	static uint32_t knownGeneration = 0;
	static bool has = false;
	if (known != Tileset || knownGeneration != PackGeneration) {
		known = Tileset;
		knownGeneration = PackGeneration;
		const std::string prefix = "tile/" + Tileset + "/";
		const auto at = std::lower_bound(ManifestOrder.begin(), ManifestOrder.end(), prefix, [](const ManifestEntry *e, const std::string &p) { return e->first < p; });
		has = !Tileset.empty() && at != ManifestOrder.end() && (*at)->first.compare(0, prefix.size(), prefix) == 0;
	}
	return has;
}

} // namespace

PillarScope::PillarScope(const Surface &out, Point bottomLeft, uint16_t pillar, int rows, Point tile)
{
	uint32_t image = 0;
	if (Active && !Tileset.empty()) {
		const std::lock_guard<std::mutex> lock(ImagesMutex);
		if (!TilePeriods.empty() || !TileHashes.empty()) { // art for this position first, when the pack has some for the tileset
			const auto period = TilePeriods.find(Tileset);
			const auto hashes = TileHashes.find(Tileset);
			const std::string variant = TileVariantFile(Tileset, pillar, tile, period == TilePeriods.end() ? 0 : period->second,
			    hashes == TileHashes.end() ? 0 : hashes->second);
			if (!variant.empty() && Manifest.count(variant) != 0) image = ImageId(variant, 64, rows * 32);
		}
		const std::string own = "tile/" + Tileset + "/" + std::to_string(pillar) + ".png";
		if (image == 0) image = ImageId(own, 64, rows * 32);
		if (image != 0 && TileHeld.insert(image).second) Hold(image);
		if (image != 0 && !ResidentForDraw(image)) image = 0;
		if (image != 0 && (Images[image].w <= 0 || Images[image].loW <= 0 || Images[image].loH <= 0)) image = 0;
		if (image != 0) {
			if (Images[image].reach.empty()) ComputeReach(Images[image]);
			if (Images[image].artSource.empty()) ComputeArtSource(Images[image]);
		} else { // (reported when one of its pieces is drawn: DrawTile)
			PillarMissing = "pillar " + std::to_string(pillar) + " of tileset " + Tileset + " at " + std::to_string(tile.x) + "," + std::to_string(tile.y);
			PillarMissingFile = own;
			PillarMissingReason = TilesetHasArt() ? MissingReason(own) : "the pack has no art for tileset " + Tileset;
		}
	}
	Begin(out, image, out.region.x + bottomLeft.x, out.region.y + bottomLeft.y - rows * 32 + 1);
	TrackShade = ShadeLevel; // lit per piece or per pixel: DrawTile marks each pixel's light level
}

PillarScope::~PillarScope()
{
	PillarMissing.clear();
	End();
}

bool DrawTile(const Surface &out, const Lightmap &lightmap, Point position, TileType tile, int height, MaskType maskType)
{
	if (!Active || out.surface != Target || Target == nullptr || !EnsurePlane()) return false;
	if (!PillarMissing.empty()) {
		MissingArt(PillarMissing, PillarMissingFile, PillarMissingReason);
		return true; // (only a test's handler returns: nothing drawn)
	}
	if (TrackImage == 0 || TrackPlane != Plane.data()) {
		MissingArt("tile piece outside a pillar" + (Tileset.empty() ? std::string(" (no tileset set)") : " of tileset " + Tileset),
		    "tile/" + Tileset + "/<pillar>.png", "no pillar being drawn");
		return true;
	}

	const int clipTop = position.y + 1 < height ? height - (position.y + 1) : 0;
	const int clipBottom = position.y + 1 > out.h() ? (position.y + 1) - out.h() : 0;
	const int clipLeft = position.x < 0 ? -position.x : 0;
	const int clipRight = position.x + 32 > out.w() ? position.x + 32 - out.w() : 0;
	if (clipLeft + clipRight >= 32 || clipTop + clipBottom >= height) return true;

	auto *pixels = static_cast<uint8_t *>(Target->pixels);
	const int pitch = Target->pitch;
	const int regX = out.region.x;
	const int regY = out.region.y;
	const int surfW = Target->w;
	const int surfH = Target->h;
	const int xClipL = clipLeft;
	const int xClipR = 32 - clipRight;

	if (Images[TrackImage].reach.empty() || Images[TrackImage].artSource.empty()) return true; // (PillarScope makes both)

	const HdImage &img = Images[TrackImage];
	const bool needBehind = (maskType != MaskType::Solid) || (TrackFloor == 0);
	if (needBehind && BehindProv.size() != Plane.size()) {
		BehindProv.assign(Plane.size(), PixelProvenance {});
		BehindIdx.assign(Plane.size(), 0);
		Behind2Prov.assign(Plane.size(), PixelProvenance {});
		Behind2Idx.assign(Plane.size(), 0);
	}
	if (maskType != MaskType::Solid && BlendLit.size() != Plane.size()) BlendLit.assign(Plane.size(), 0);

	const bool haveBehind2 = Behind2Prov.size() == Plane.size();
	const bool haveBlendLit = !BlendLit.empty();
	const uint32_t image = TrackImage;
	const int16_t tLeft = TrackLeft;
	const int16_t tTop = TrackTop;
	const uint8_t under = TrackUnder;
	const uint8_t floorBit = TrackFloor;
	const uint32_t serial = TrackSerial;
	const uint8_t *artSrc = img.artSource.data();

	for (int k = clipBottom; k < height - clipTop; ++k) {
		const int y = regY + position.y - k;
		if (y < 0 || y >= surfH) continue;
		const int sy = y - tTop;
		if (sy < 0 || sy >= img.loH) continue;

		int spanL = 0;
		int spanR = 32;
		switch (tile) {
		case TileType::Square:
		case TileType::TransparentSquare:
			break;
		case TileType::LeftTriangle:
			spanL = k < 16 ? (30 - 2 * k) : (2 * (k - 15));
			break;
		case TileType::RightTriangle:
			spanR = k < 16 ? (2 * k + 2) : (32 - 2 * (k - 15));
			break;
		case TileType::LeftTrapezoid:
			if (k < 16) spanL = 30 - 2 * k;
			break;
		case TileType::RightTrapezoid:
			if (k < 16) spanR = 2 * k + 2;
			break;
		}
		const int xL = std::max(spanL, xClipL);
		const int xR = std::min(spanR, xClipR);
		if (xL >= xR) continue;

		const size_t rowAt = static_cast<size_t>(y) * pitch;
		const uint8_t *reachRow = &img.reach[static_cast<size_t>(sy) * img.loW];
		const uint8_t *srcRow = artSrc + static_cast<size_t>(sy) * img.loW;
		const int rowStartX = regX + position.x + xL;
		const uint8_t *rowLights = lightmap.getLightingAt(pixels + rowAt + rowStartX);
		int prefix = 0;
		if (maskType == MaskType::Left) {
			prefix = -32 + 2 * k;
		} else if (maskType == MaskType::Right) {
			prefix = 64 - 2 * k;
		}

		for (int xOff = xL; xOff < xR; ++xOff) {
			const int x = regX + position.x + xOff;
			if (x < 0 || x >= surfW) continue;
			const int sx = x - tLeft;
			if (sx < 0 || sx >= img.loW || reachRow[sx] == 0) continue;
			const size_t at = rowAt + x;
			if (under != 0 && Plane[at].free == 2) continue;

			bool isBlended = false;
			if (maskType == MaskType::Transparent) {
				isBlended = true;
			} else if (maskType == MaskType::Left) {
				isBlended = xOff < prefix;
			} else if (maskType == MaskType::Right) {
				isBlended = xOff >= prefix;
			}

			const uint8_t freeBit = (!isBlended && floorBit == 0) ? 1 : 0;
			const uint8_t current = pixels[at];
			if (isBlended || freeBit != 0) {
				PixelProvenance behind = Plane[at];
				uint8_t index = current;
				if (behind.blend != 0 && !IsTint(behind, index)) {
					if (behind.image != 0 && behind.written == index && haveBlendLit && at < BlendLit.size()) index = behind.written = BlendLit[at];
					behind.blend = 0;
				}
				if ((behind.free != 0 || behind.blend != 0) && haveBehind2) {
					Behind2Prov[at] = BehindProv[at];
					Behind2Idx[at] = BehindIdx[at];
				}
				BehindProv[at] = behind;
				BehindIdx[at] = index;
			}
			// (the 8-bit picture: the art index lit by the lightmap, half over what was there where the piece is see-through)
			const uint8_t srcIdx = srcRow[sx];
			const uint8_t light = static_cast<uint8_t>(rowLights[xOff - xL] & 15);
			const uint8_t lit = lightmap.adjustColor(srcIdx, light);
			uint8_t written = lit;
			if (isBlended) {
				BlendLit[at] = lit;
				written = paletteTransparencyLookup[current][lit];
			}
			Plane[at] = { image, tLeft, tTop, srcIdx, written, freeBit, under, ShadeLevel, light,
				static_cast<uint8_t>(isBlended ? 1 : 0), 0, floorBit, serial };
			pixels[at] = written;
		}
	}
	return true;
}

bool ParseProp(std::string_view text, int rows, Prop &prop)
{
	constexpr int Most = 4096;
	rows = std::max(rows, 1);
	std::istringstream words { std::string(text) };
	if (!(words >> prop.dx >> prop.dy >> prop.w >> prop.h) || prop.w <= 0 || prop.h <= 0 || prop.w > Most || prop.h > Most || std::abs(prop.dx) > Most
	    || std::abs(prop.dy) > Most)
		return false;
	prop.footX = 32; // the centre of the pillar's own square
	prop.footY = 32 * rows - 16;
	prop.keep = false;
	std::string word;
	while (words >> word) {
		if (word == "keep") {
			prop.keep = true;
		} else if (word == "foot") {
			if (!(words >> prop.footX >> prop.footY) || std::abs(prop.footX) > Most || std::abs(prop.footY) > Most) return false;
		}
	}
	prop.foot = SquareUnder(prop.footX, prop.footY, rows);
	return true;
}

Displacement SquareUnder(int x, int y, int rows)
{
	// from the centre of the pillar's own square: one square on x is (32, 16) on screen, one on y (-32, 16)
	const double sx = (x - 32) / 32.0;
	const double sy = (y - (32 * std::max(rows, 1) - 16)) / 16.0;
	return { static_cast<int>(std::floor((sy + sx) / 2 + 0.5)), static_cast<int>(std::floor((sy - sx) / 2 + 0.5)) };
}

bool HasProps()
{
	return Active && PropsNow;
}

bool PropFloorOnly(uint16_t pillar)
{
	return pillar < PropFlags.size() && (PropFlags[pillar] & PropClears) != 0;
}

const std::vector<Displacement> &PropFeet()
{
	return PropFeetNow;
}

const Prop *PropAt(uint16_t pillar, Point tile, Displacement foot)
{
	if (pillar >= PropFlags.size() || (PropFlags[pillar] & PropHas) == 0) return nullptr;
	const Prop *prop = pillar < PropOwn.size() ? PropOwn[pillar] : nullptr;
	if ((PropFlags[pillar] & PropVariants) != 0) {
		const auto period = TilePeriods.find(Tileset);
		const auto hashes = TileHashes.find(Tileset);
		const std::string variant = VariantFile("prop", Tileset, pillar, tile, period == TilePeriods.end() ? 0 : period->second, hashes == TileHashes.end() ? 0 : hashes->second);
		if (const auto found = Props.find(variant); found != Props.end()) prop = &found->second;
	}
	return prop != nullptr && prop->foot == foot ? prop : nullptr;
}

void DrawProp(const Surface &out, const Prop &prop, Point pillarTopLeft, const uint8_t *levels, const uint8_t *lightTables, int numLevels,
    const uint8_t (*blend)[256])
{
	if (!Active || out.surface == nullptr || levels == nullptr || lightTables == nullptr || numLevels <= 0) return;
	uint32_t image = 0;
	{
		const std::lock_guard<std::mutex> lock(ImagesMutex);
		image = ImageId(prop.file, prop.w, prop.h);
		if (image != 0 && Images[image].w == 0) image = 0;
		if (image == 0) return;
		if (TileHeld.insert(image).second) Hold(image); // the tileset holds its props as it holds its pillars' art
		if (Images[image].reach.empty()) ComputeReach(Images[image]);
		if (Images[image].artSource.empty()) ComputeArtSource(Images[image]);
	}
	const HdImage &img = Images[image];
	const int left = out.region.x + pillarTopLeft.x + prop.dx;
	const int top = out.region.y + pillarTopLeft.y + prop.dy;
	const int x0 = std::max({ left, out.region.x, 0 });
	const int y0 = std::max({ top, out.region.y, 0 });
	const int x1 = std::min({ left + img.loW, out.region.x + out.region.w, out.surface->w });
	const int y1 = std::min({ top + img.loH, out.region.y + out.region.h, out.surface->h });
	if (x0 >= x1 || y0 >= y1) return;
	const bool tracked = out.surface == Target && EnsurePlane();
	if (tracked) {
		if (BehindProv.size() != Plane.size()) {
			BehindProv.assign(Plane.size(), PixelProvenance {});
			BehindIdx.assign(Plane.size(), 0);
			Behind2Prov.assign(Plane.size(), PixelProvenance {});
			Behind2Idx.assign(Plane.size(), 0);
		}
		if (blend != nullptr && BlendLit.size() != Plane.size()) BlendLit.assign(Plane.size(), 0);
	}
	const uint32_t serial = tracked ? ++NextSerial : 0;
	if (tracked) DrawFeet[serial] = static_cast<int16_t>(top - prop.dy + prop.footY); // (the point it stands on, from its pillar's top-left)
	const uint8_t shade = ShadeLevel;
	auto *pixels = static_cast<uint8_t *>(out.surface->pixels);
	const int pitch = out.surface->pitch;
	const uint8_t *artSrc = img.artSource.data();
	for (int y = y0; y < y1; ++y) {
		const uint8_t *reachRow = &img.reach[static_cast<size_t>(y - top) * img.loW];
		const uint8_t *srcRow = artSrc + static_cast<size_t>(y - top) * img.loW;
		for (int x = x0; x < x1; ++x) {
			if (reachRow[x - left] == 0) continue;
			const int level = std::min<int>(levels[x - left], numLevels - 1);
			const size_t at = static_cast<size_t>(y) * pitch + x;
			const uint8_t current = pixels[at];
			// the 8-bit picture: the art index through the light table of the prop's light, half over what was there when see-through
			const uint8_t srcIdx = srcRow[x - left];
			const uint8_t lit = lightTables[static_cast<size_t>(level) * 256 + srcIdx];
			const uint8_t written = blend != nullptr ? blend[current][lit] : lit;
			pixels[at] = written;
			if (!tracked) continue; // (no provenance to keep: the 8-bit picture alone)
			// what was behind the pixel stays to show where the art is transparent (as under a free silhouette), or half behind it
			PixelProvenance behind = Plane[at];
			uint8_t index = current;
			if (behind.blend != 0 && !IsTint(behind, index)) { // a blended pixel behind: its art as drawn opaque (one layer deep)
				if (behind.image != 0 && behind.written == index && at < BlendLit.size()) index = behind.written = BlendLit[at];
				behind.blend = 0;
			}
			if (behind.free != 0 && Behind2Prov.size() == Plane.size()) {
				Behind2Prov[at] = BehindProv[at];
				Behind2Idx[at] = BehindIdx[at];
			}
			BehindProv[at] = behind;
			BehindIdx[at] = index;
			// free == 2: foliage drawn later goes under it
			Plane[at] = { image, static_cast<int16_t>(left), static_cast<int16_t>(top), srcIdx, written, 2, 0, shade,
				static_cast<uint8_t>(std::min(level, 15)), static_cast<uint8_t>(blend != nullptr ? 1 : 0), 0, 0, serial };
			if (blend != nullptr) BlendLit[at] = lit;
		}
	}
}

bool DrawShelfSprite(const Surface &out, std::string_view packPath, Point anchor, int lightLevel,
    const uint8_t *lightTables, int numLevels, bool outline, uint8_t outlineColor, Rectangle &outBounds)
{
	if (!Active || out.surface == nullptr || lightTables == nullptr || numLevels <= 0 || packPath.empty())
		return false;
	uint32_t image = 0;
	{
		const std::string file(packPath);
		const std::lock_guard<std::mutex> lock(ImagesMutex);
		const auto known = ImageIds.find(file);
		if (known != ImageIds.end()) {
			image = known->second;
			if (image != 0 && !Images[image].resident) {
				if (Images[image].failed || !Reload(image))
					image = 0;
			}
		} else {
			std::string palette;
			if (PackImage(file, palette)) {
				HdImage img = DescribeImage(file, palette, 0, 0);
				if (LoadImage(file, palette, img)) {
					if (img.loW <= 0)
						img.loW = std::max(1, img.w / std::max(1, Scale));
					if (img.loH <= 0)
						img.loH = std::max(1, img.h / std::max(1, Scale));
					img.spriteW = img.loW;
					img.spriteH = img.loH;
					image = AddImage(std::move(img));
				}
			}
			if (image == 0)
				ImageIds.emplace(file, 0);
		}
		if (image == 0 || Images[image].w == 0 || Images[image].loW <= 0 || Images[image].loH <= 0)
			return false;
		if (TileHeld.insert(image).second)
			Hold(image);
		if (Images[image].reach.empty())
			ComputeReach(Images[image]);
		if (Images[image].artSource.empty())
			ComputeArtSource(Images[image]);
		Images[image].lastUse = UseClock.load(std::memory_order_relaxed);
		Images[image].untouched = false;
	}

	const HdImage &img = Images[image];
	// Shelf sprites (160x224 at 4x = 40x56 at 1x) have their stand foot at row 50 (6 px above the bottom edge).
	const int footMargin = img.loH >= 32 ? (img.loH * 6 + 28) / 56 : 0;
	const int leftInOut = anchor.x - img.loW / 2;
	const int topInOut = anchor.y - (img.loH - footMargin) + 1;
	outBounds = Rectangle { { leftInOut, topInOut }, { img.loW, img.loH } };

	const int left = out.region.x + leftInOut;
	const int top = out.region.y + topInOut;
	const int x0 = std::max({ left, out.region.x, 0 });
	const int y0 = std::max({ top, out.region.y, 0 });
	const int x1 = std::min({ left + img.loW, out.region.x + out.region.w, out.surface->w });
	const int y1 = std::min({ top + img.loH, out.region.y + out.region.h, out.surface->h });
	if (x0 >= x1 || y0 >= y1)
		return true;

	const bool tracked = out.surface == Target && EnsurePlane();
	if (tracked && BehindProv.size() != Plane.size()) {
		BehindProv.assign(Plane.size(), PixelProvenance {});
		BehindIdx.assign(Plane.size(), 0);
		Behind2Prov.assign(Plane.size(), PixelProvenance {});
		Behind2Idx.assign(Plane.size(), 0);
	}
	const uint32_t serial = tracked ? ++NextSerial : 0;
	if (tracked) {
		DrawFeet[serial] = static_cast<int16_t>(out.region.y + anchor.y);
		if (outline)
			DrawOutlines[serial] = { outlineColor, true };
	}
	const uint8_t shade = ShadeLevel;
	const int clampedLevel = std::clamp(lightLevel, 0, numLevels - 1);
	const uint8_t lightByte = static_cast<uint8_t>(std::min(clampedLevel, 15));
	const uint8_t outlineBit = outline ? 1 : 0;
	auto *pixels = static_cast<uint8_t *>(out.surface->pixels);
	const int pitch = out.surface->pitch;
	const uint8_t *artSrc = img.artSource.data();
	for (int y = y0; y < y1; ++y) {
		const uint8_t *reachRow = &img.reach[static_cast<size_t>(y - top) * img.loW];
		const uint8_t *srcRow = artSrc + static_cast<size_t>(y - top) * img.loW;
		for (int x = x0; x < x1; ++x) {
			if (reachRow[x - left] == 0)
				continue;
			const size_t at = static_cast<size_t>(y) * pitch + x;
			const uint8_t current = pixels[at];
			const uint8_t srcIdx = srcRow[x - left];
			const uint8_t lit = lightTables[static_cast<size_t>(clampedLevel) * 256 + srcIdx];
			pixels[at] = lit;
			if (!tracked)
				continue;
			PixelProvenance behind = Plane[at];
			uint8_t index = current;
			if (behind.blend != 0 && !IsTint(behind, index)) {
				if (behind.image != 0 && behind.written == index && at < BlendLit.size())
					index = behind.written = BlendLit[at];
				behind.blend = 0;
			}
			if (behind.free != 0 && Behind2Prov.size() == Plane.size()) {
				Behind2Prov[at] = BehindProv[at];
				Behind2Idx[at] = BehindIdx[at];
			}
			BehindProv[at] = behind;
			BehindIdx[at] = index;
			Plane[at] = { image, static_cast<int16_t>(left), static_cast<int16_t>(top), srcIdx, lit, 2, 0, shade,
				lightByte, 0, outlineBit, 0, serial };
		}
	}
	return true;
}

bool InFloorDiamond(int x, int k)
{
	if (x < 0 || x >= 64 || k < 0 || k > 30) return false;
	if (x < 32) return k < 16 ? x >= 30 - 2 * k : x >= 2 * (k - 15);
	const int r = x - 32;
	return k < 16 ? r < 2 * k + 2 : r < 32 - 2 * (k - 15);
}

FloorOnlyScope::FloorOnlyScope(const Surface &out, Point bottomLeft, const uint8_t *tbl)
    : out_(out)
    , x0_(out.region.x + bottomLeft.x)
    , y0_(out.region.y + bottomLeft.y - 31)
    , tbl_(tbl)
    , image_(TrackImage)
    , serial_(TrackSerial)
    , left_(TrackLeft)
    , top_(TrackTop)
{
	if (out.surface == nullptr) return;
	const bool tracked = Active && out.surface == Target && EnsurePlane() && TrackPlane == Plane.data();
	idx_.resize(64 * 32);
	if (tracked) prov_.resize(64 * 32);
	const auto *pixels = static_cast<const uint8_t *>(out.surface->pixels);
	for (int j = 0; j < 32; ++j) {
		const int y = y0_ + j;
		if (y < 0 || y >= out.surface->h) continue;
		for (int i = 0; i < 64; ++i) {
			const int x = x0_ + i;
			if (x < 0 || x >= out.surface->w) continue;
			const size_t at = static_cast<size_t>(y) * out.surface->pitch + x;
			idx_[j * 64 + i] = pixels[at];
			if (tracked) prov_[j * 64 + i] = Plane[at];
		}
	}
}

FloorOnlyScope::~FloorOnlyScope()
{
	if (out_.surface == nullptr || idx_.empty()) return;
	const bool tracked = !prov_.empty() && out_.surface == Target && Plane.size() == static_cast<size_t>(PlanePitch) * PlaneHeight && PlanePitch == out_.surface->pitch;
	auto *pixels = static_cast<uint8_t *>(out_.surface->pixels);
	const HdImage *art = nullptr;
	if (tracked && tbl_ != nullptr && image_ != 0) {
		const std::lock_guard<std::mutex> lock(ImagesMutex);
		HdImage &img = Images[image_];
		if (img.resident && img.w != 0) {
			if (img.reach.empty()) ComputeReach(img);
			if (img.artSource.empty()) ComputeArtSource(img);
			art = &img;
		}
	}
	const uint8_t light = LightLevelOf(tbl_);
	const uint8_t shade = ShadeLevel;
	// the diamond's pixels the pillar's own pieces left undrawn, from its art (left to right within the region: x0_.., the region of out_)
	const int rx0 = std::max(out_.region.x, 0), ry0 = std::max(out_.region.y, 0);
	const int rx1 = std::min(out_.region.x + out_.region.w, out_.surface->w), ry1 = std::min(out_.region.y + out_.region.h, out_.surface->h);
	const uint8_t *artSrc = art != nullptr ? art->artSource.data() : nullptr;
	for (int j = 0; art != nullptr && j < 32; ++j) {
		const int y = y0_ + j;
		if (y < ry0 || y >= ry1) continue;
		const int sy = y - top_;
		if (sy < 0 || sy >= art->loH) continue;
		for (int i = 0; i < 64; ++i) {
			const int x = x0_ + i;
			if (x < rx0 || x >= rx1 || !InFloorDiamond(i, 31 - j)) continue;
			const size_t at = static_cast<size_t>(y) * out_.surface->pitch + x;
			if (Plane[at].serial == serial_) continue; // drawn by its pieces
			const int sx = x - left_;
			if (sx < 0 || sx >= art->loW) continue;
			const size_t artAt = static_cast<size_t>(sy) * art->loW + sx;
			if (art->reach[artAt] == 0) continue;
			const uint8_t srcIdx = artSrc[artAt];
			const uint8_t lit = tbl_[srcIdx];
			pixels[at] = lit;
			Plane[at] = { image_, left_, top_, srcIdx, lit, 0, 0, shade, light, 0, 0, 1, serial_ };
		}
	}
	for (int j = 0; j < 32; ++j) {
		const int y = y0_ + j;
		if (y < 0 || y >= out_.surface->h) continue;
		for (int i = 0; i < 64; ++i) {
			const int x = x0_ + i;
			if (x < 0 || x >= out_.surface->w || InFloorDiamond(i, 31 - j)) continue;
			const size_t at = static_cast<size_t>(y) * out_.surface->pitch + x;
			pixels[at] = idx_[j * 64 + i];
			if (tracked) Plane[at] = prov_[j * 64 + i];
		}
	}
}

int LightFootRowAt(int x, int y)
{
	if (!Active || Target == nullptr || Plane.size() != static_cast<size_t>(Target->pitch) * Target->h || x < 0 || y < 0 || x >= Target->w || y >= Target->h)
		return -1;
	const PixelProvenance &p = Plane[static_cast<size_t>(y) * Target->pitch + x];
	if (p.image == 0 || p.image >= Images.size()) return -1;
	const HdImage &img = Images[p.image];
	if (!img.world || img.isTile) return -1;
	return FootRowOf(img, p, DrawFeet);
}

void SetViewTransform(Point firstTile, Displacement offset, bool isTown, uint32_t frameTick)
{
	LiveDynLight.camTx = static_cast<float>(firstTile.x) + 0.5f;
	LiveDynLight.camTy = static_cast<float>(firstTile.y) + 0.5f;
	LiveDynLight.camCx = static_cast<float>(offset.deltaX) + 32.0f;
	LiveDynLight.camCy = static_cast<float>(offset.deltaY) - 16.0f;
	LiveDynLight.viewTransformValid = true;
	LiveDynLight.viewIsTown = isTown;
	LiveDynLight.viewFrameTick = frameTick;
}

void SetOcclusionGrid(const uint8_t *solidGrid, int width, int height)
{
	if (solidGrid == nullptr || width <= 0 || height <= 0) {
		if (!LiveDynLight.occlusionGrid.empty()) {
			LiveDynLight.occlusionGrid.clear();
			LiveDynLight.occlusionW = LiveDynLight.occlusionH = 0;
			++LiveDynLight.occlusionGeneration;
		}
		return;
	}
	const size_t n = static_cast<size_t>(width) * height;
	if (LiveDynLight.occlusionW != width || LiveDynLight.occlusionH != height || LiveDynLight.occlusionGrid.size() != n
	    || std::memcmp(LiveDynLight.occlusionGrid.data(), solidGrid, n) != 0) {
		LiveDynLight.occlusionGrid.assign(solidGrid, solidGrid + n);
		LiveDynLight.occlusionW = width;
		LiveDynLight.occlusionH = height;
		++LiveDynLight.occlusionGeneration;
	}
}

void SetDungeonLightGrid(const uint8_t *dLightGrid, int width, int height)
{
	if (dLightGrid == nullptr || width <= 0 || height <= 0) {
		LiveDynLight.dungeonLightGrid.clear();
		LiveDynLight.dungeonLightW = LiveDynLight.dungeonLightH = 0;
		return;
	}
	const size_t n = static_cast<size_t>(width) * height;
	LiveDynLight.dungeonLightGrid.assign(dLightGrid, dLightGrid + n);
	LiveDynLight.dungeonLightW = width;
	LiveDynLight.dungeonLightH = height;
}

void SetDynamicLights(const DynamicLight *lights, size_t count)
{
	LiveDynLight.lights.clear();
	if (lights != nullptr && count > 0) LiveDynLight.lights.assign(lights, lights + count);
}

void SetDynamicLightRegion(const uint8_t *squares, int width, int height)
{
	if (squares == nullptr || width <= 0 || height <= 0) {
		LiveDynLight.regionGrid.clear();
		LiveDynLight.regionW = LiveDynLight.regionH = 0;
		return;
	}
	LiveDynLight.regionGrid.assign(squares, squares + static_cast<size_t>(width) * height);
	LiveDynLight.regionW = width;
	LiveDynLight.regionH = height;
}

ShadowCasterScope::ShadowCasterScope(float footWx, float footWy, int footSx, int footSy)
{
	if (!Active || LiveDynLight.viewIsTown) return;
	active_ = true;
	ActiveCasterScope = { true, footWx, footWy, static_cast<int16_t>(footSx), static_cast<int16_t>(footSy) };
}

ShadowCasterScope::~ShadowCasterScope()
{
	if (active_) ActiveCasterScope.active = false;
}

CastGlowScope::CastGlowScope(const CastGlow &glow)
{
	if (!Active || std::max({ glow.r, glow.g, glow.b }) <= 0.0f) return;
	active_ = true;
	ActiveCastGlow = glow;
	CastGlowOn = true;
}

CastGlowScope::~CastGlowScope()
{
	if (active_) CastGlowOn = false;
}

DecodedNormal DecodeNormalRoughness(uint8_t r, uint8_t g, uint8_t b)
{
	return DecodeNormalFast(r, g, b, GetColorLuts());
}

float TraceWallVisibilityDDA(const uint8_t *solidGrid, int width, int height, float x0, float y0, float x1, float y1)
{
	return TraceWallVisibilityDDAImpl(solidGrid, width, height, x0, y0, x1, y1);
}

void ProjectShadowPoint(float fx, float fy, float lx, float ly, float lz, float h, float &dsx, float &dsy)
{
	ProjectShadowPointImpl(fx, fy, lx, ly, lz, h, dsx, dsy);
}

uint32_t ShadeNormalPixel(uint8_t albedoR, uint8_t albedoG, uint8_t albedoB, const DecodedNormal &nrm,
    float px, float py, float pz, float dLightVal, const DynamicLight *lights, const float *visibilities, size_t lightCount)
{
	if (dLightVal >= 14.95f) return 0xFF000000U;
	const ColorSpaceLuts &luts = GetColorLuts();
	const float ar = luts.srgbToLin[albedoR];
	const float ag = luts.srgbToLin[albedoG];
	const float ab = luts.srgbToLin[albedoB];

	const float darkFrac = std::clamp(1.0f - dLightVal * (1.0f / 15.0f), 0.0f, 1.0f);
	const float eDark = darkFrac * std::sqrt(darkFrac);
	const float fogMask = std::clamp((15.0f - dLightVal) * 0.45f, 0.0f, 1.0f);

	float cr = ar * 0.14f * eDark;
	float cg = ag * 0.15f * eDark;
	float cb = ab * 0.18f * eDark;

	constexpr float Vx = 0.6123724f;
	constexpr float Vy = 0.6123724f;
	constexpr float Vz = 0.5000000f;

	const float s = 1.0f - nrm.roughness;
	const float s2 = s * s;
	const float specPow = 6.0f + 90.0f * s2;
	const float kSpec = 0.85f * s2;
	const float metalMix = s * std::sqrt(s);
	const float f0r = 0.04f + (ar - 0.04f) * metalMix;
	const float f0g = 0.04f + (ag - 0.04f) * metalMix;
	const float f0b = 0.04f + (ab - 0.04f) * metalMix;
	const float wWrap = 0.12f * nrm.roughness;
	const float invWrap = 1.0f / (1.0f + wWrap);

	for (size_t i = 0; i < lightCount; ++i) {
		const DynamicLight &L = lights[i];
		const float vis = visibilities != nullptr ? visibilities[i] : 1.0f;
		if (vis <= 0.002f) continue;
		const float dx = L.wx - px;
		const float dy = L.wy - py;
		const float dz = L.wz - pz;
		const float d2 = dx * dx + dy * dy + dz * dz;
		const float r2 = L.radius * L.radius;
		if (d2 >= r2) continue;
		const float u = 1.0f - d2 / r2;
		const float atten = (u * u) / (1.0f + 0.35f * d2);
		const float invD = 1.0f / std::max(std::sqrt(d2), 0.001f);
		const float lx = dx * invD;
		const float ly = dy * invD;
		const float lz = dz * invD;
		const float ndotlRaw = nrm.nx * lx + nrm.ny * ly + nrm.nz * lz;
		const float ndotlDiff = std::clamp((ndotlRaw + wWrap) * invWrap, 0.0f, 1.0f);
		float spec = 0.0f;
		if (ndotlRaw > 0.0f && kSpec > 0.005f) {
			const float hx = lx + Vx;
			const float hy = ly + Vy;
			const float hz = lz + Vz;
			const float hLen = std::sqrt(hx * hx + hy * hy + hz * hz);
			if (hLen > 1e-4f) {
				const float ndoth = std::max(0.0f, (nrm.nx * hx + nrm.ny * hy + nrm.nz * hz) / hLen);
				if (ndoth > 0.05f) {
					const float tSmooth = std::clamp(ndotlRaw * (1.0f / 0.15f), 0.0f, 1.0f);
					const float smooth = tSmooth * tSmooth * (3.0f - 2.0f * tSmooth);
					spec = kSpec * FastSpecPow(ndoth, specPow) * smooth;
				}
			}
		}
		const float weight = L.intensity * atten * vis * fogMask;
		cr += (ar * ndotlDiff + f0r * spec) * L.r * weight;
		cg += (ag * ndotlDiff + f0g * spec) * L.g * weight;
		cb += (ab * ndotlDiff + f0b * spec) * L.b * weight;
	}

	const float peak = std::max({ cr, cg, cb });
	const float tm = 1.0f / (1.0f + 0.28f * peak);
	const uint32_t outR = luts.linToSrgb[std::clamp(static_cast<int>(cr * tm * 4095.0f + 0.5f), 0, 4095)];
	const uint32_t outG = luts.linToSrgb[std::clamp(static_cast<int>(cg * tm * 4095.0f + 0.5f), 0, 4095)];
	const uint32_t outB = luts.linToSrgb[std::clamp(static_cast<int>(cb * tm * 4095.0f + 0.5f), 0, 4095)];
	return 0xFF000000U | (outR << 16) | (outG << 8) | outB;
}

void RequestDump(std::string_view name)
{
	if (Active && !DumpDir.empty()) RequestedDump = name;
}

bool DrawPackIcon(const Surface &out, std::string_view packPath, Rectangle dest)
{
	if (!Active || out.surface != Target || dest.size.width <= 0 || dest.size.height <= 0 || packPath.empty())
		return false;
	std::shared_ptr<const PackIcon> icon = LoadPackIcon(packPath);
	if (icon == nullptr)
		return false;
	const int x = out.region.x + dest.position.x;
	const int y = out.region.y + dest.position.y;
	QueuedIcons.push_back({ std::move(icon), x, y, dest.size.width, dest.size.height });
	return true;
}

bool DrawPackImage(const Surface &out, std::string_view packPath, Rectangle dest, const PackImageOptions &options)
{
	if (!Active || out.surface != Target || dest.size.width <= 0 || dest.size.height <= 0 || packPath.empty())
		return false;
	std::shared_ptr<const PackIcon> icon = LoadPackIcon(packPath);
	if (icon == nullptr)
		return false;
	const int w = dest.size.width * Scale;
	const int h = dest.size.height * Scale;
	if (icon->w != w || icon->h != h) {
		// resampled once for the size it is shown at, kept beside the picture (ForgetPackImages lets go of both)
		const std::string key = std::string(packPath) + "#" + std::to_string(w) + "x" + std::to_string(h);
		std::shared_ptr<const PackIcon> &sized = PackIcons[key];
		if (sized == nullptr) {
			PackIconPixels src { icon->w, icon->h, icon->px };
			PackIconPixels scaled = ResamplePackPicture(src, w, h);
			auto made = std::make_shared<PackIcon>();
			made->w = scaled.w;
			made->h = scaled.h;
			made->px = std::move(scaled.px);
			sized = std::move(made);
		}
		icon = sized;
	}
	const int x = out.region.x + dest.position.x;
	const int y = out.region.y + dest.position.y;
	QueuedIcons.push_back({ std::move(icon), x, y, dest.size.width, dest.size.height, options.brightness, options.behind, options.key });
	return true;
}

bool HasPackImage(std::string_view packPath)
{
	return Active && !packPath.empty() && LoadPackIcon(packPath) != nullptr;
}

size_t ForgetPackImages(std::string_view prefix)
{
	size_t forgotten = 0;
	for (auto it = PackIcons.begin(); it != PackIcons.end();) {
		if (std::string_view(it->first).substr(0, prefix.size()) == prefix) {
			it = PackIcons.erase(it);
			++forgotten;
		} else {
			++it;
		}
	}
	return forgotten;
}

size_t PackImagesLoaded(std::string_view prefix)
{
	size_t loaded = 0;
	for (const auto &[key, icon] : PackIcons) {
		if (icon != nullptr && icon->w > 0 && std::string_view(key).substr(0, prefix.size()) == prefix) ++loaded;
	}
	return loaded;
}

bool Present(SDL_Renderer *renderer, SDL_Surface *palSurface, int dumpStep)
{
	const auto presentStart = std::chrono::steady_clock::now();
	if (LastPresentEnd.time_since_epoch().count() != 0)
		BetweenMs += std::chrono::duration<double, std::milli>(presentStart - LastPresentEnd).count();
	if (!Active || palSurface == nullptr || palSurface->format->palette == nullptr) {
		FlushPipeline();
		QueuedIcons.clear();
		return false;
	}
	Target = palSurface;
	perf::Init();
	// Pipelined: the frame handed over at the last present has been composed while this one was drawn; it is shown now
	SDL_Texture *ready = ThePipeline != nullptr && ThePipeline->pending ? FinishFrame() : nullptr;
	const auto collectStart = std::chrono::steady_clock::now();
	if (perf::On) {
		const perf::Timer timer(perf::Collect);
		Collect();
	} else {
		Collect();
	}
	CollectMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - collectStart).count();
	const bool pipelined = renderer != nullptr;
	const int w = palSurface->w * Scale;
	const int h = palSurface->h * Scale;
	bool directLocked = false;
	uint32_t *lockedBuf = nullptr;
	int lockedStride = 0;
	SDL_Texture *curTex = nullptr;
	if (renderer != nullptr) {
		const auto lockStart = std::chrono::steady_clock::now();
		if (FrameTextures[0] == nullptr || TextureW != w || TextureH != h) {
			for (SDL_Texture *&t : FrameTextures) {
				if (t != nullptr) SDL_DestroyTexture(t);
				t = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
			}
			ready = nullptr; // (destroyed: its frame was another size)
			if (ThePipeline != nullptr) ThePipeline->lastShown = nullptr;
			TextureW = w;
			TextureH = h;
			if (FrameTextures[0] == nullptr || FrameTextures[1] == nullptr) {
				LogError("HD: can't create a {}x{} texture: {}", w, h, SDL_GetError());
				Active = false;
				QueuedIcons.clear();
				return false;
			}
		}
		FrameTexIdx ^= 1;
		curTex = FrameTextures[FrameTexIdx];
		if (DumpDir.empty()) {
			void *pixels = nullptr;
			int pitch = 0;
			if (SDL_LockTexture(curTex, nullptr, &pixels, &pitch) == 0 && pixels != nullptr && (pitch & 3) == 0) {
				directLocked = true;
				lockedBuf = static_cast<uint32_t *>(pixels);
				lockedStride = pitch / 4;
			}
		}
		LockMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - lockStart).count();
		if (perf::On) perf::Add(perf::Upload, lockStart);
	}
	if (pipelined) {
		// Hand this frame to the pipeline's thread (see Pipeline) and show the one it composed meanwhile
		Pipeline &pipe = GetPipeline();
		Snapshot &snap = pipe.snap;
		{
			const perf::Timer timer(perf::Snap);
			TakeSnapshot(snap, palSurface);
		}
		snap.texture = curTex;
		snap.locked = directLocked;
		snap.buf = directLocked ? lockedBuf : nullptr;
		snap.stride = directLocked ? lockedStride : 0;
		snap.dumps = DumpNames(dumpStep);
		Src = snap.src;
		pipe.Kick();
		++PresentCount;
		++UseClock;
		if (ready != nullptr) pipe.lastShown = ready;
		if (pipe.lastShown != nullptr) {
			const perf::Timer timer(perf::Copy);
			SDL_RenderCopy(renderer, pipe.lastShown, nullptr, nullptr);
		}
	} else {
		// without a renderer (tests, dumps): composed in place
		const auto composeStart = std::chrono::steady_clock::now();
		Src = LiveSource();
		Compose(palSurface, nullptr, 0);
		QueuedIcons.clear();
		ComposeMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - composeStart).count();
		{
			const perf::Timer timer(perf::Dump);
			Dump(palSurface, dumpStep);
		}
		++PresentCount;
		++UseClock;
	}
	{
		// (the level's first game views: how many drew without some of their art, see LoadAhead and EnsureResident)
		const uint32_t epoch = LevelEpoch.load();
		if (epoch != LevelArt.epoch) {
			LevelArt = {};
			LevelArt.epoch = epoch;
			LevelArt.view = ViewClock.load();
		}
		const uint32_t view = ViewClock.load();
		if (view != LevelArt.view) {
			LevelArt.view = view;
			++LevelArt.frames;
			if (PendingDraws != 0) {
				++LevelArt.without;
				LevelArt.last = LevelArt.frames;
				LevelArt.draws += PendingDraws;
				++FramesWithout;
			}
			if (LevelArt.frames == 300 && !LevelArt.logged) {
				LevelArt.logged = true;
				LogInfo("HD: a level's first {} views: {} drew {} pictures without their art yet (the last, view {}); {} loaded in the background so far",
				    LevelArt.frames, LevelArt.without, LevelArt.draws, LevelArt.last, DecodedCount.load());
			}
		}
		TotalPendingDraws += PendingDraws;
		PendingDraws = 0;
	}
	if (!MemLog.empty() && PresentCount % 300 == 0) {
		const MemoryUse use = Memory();
		SDL_RendererInfo rinfo {};
		if (renderer != nullptr) SDL_GetRendererInfo(renderer, &rinfo);
		std::ofstream(MemLog, std::ios::app) << "present " << PresentCount << " pal " << palSurface->w << "x" << palSurface->h
		                                     << " drv " << (rinfo.name ? rinfo.name : "none")
		                                     << " bytes " << use.bytes << " peak " << use.peak << " images " << use.images << " indexed " << use.indexed
		                                     << " loads " << use.loads << " unloads " << use.unloads
		                                     << " composeMs " << ComposeMs << " collectMs " << CollectMs
		                                     << " lockMs " << LockMs << " unlockMs " << UnlockMs
		                                     << " betweenMs " << BetweenMs << " loadMs " << LoadMicros / 1000.0 << " loadMaxMs " << LoadMaxMicros / 1000.0
		                                     << " decoded " << DecodedCount.load() << " pendingDraws " << TotalPendingDraws << " framesWithout " << FramesWithout << '\n';
		if (!LookTables.empty()) {
			const LookUse looks = Looks();
			std::ofstream(MemLog, std::ios::app) << "looks " << PresentCount << " ahead " << looks.ahead << " taken " << looks.taken << " onDraw " << looks.onDraw
			                                     << " waiting " << looks.waiting << " waitingBytes " << looks.waitingBytes << " corpses " << looks.corpses << '\n';
		}
	}
	LastPresentEnd = std::chrono::steady_clock::now();
	return renderer != nullptr;
}

void PerfEndFrame()
{
	if (!perf::On) return;
	perf::EndFrame(LoadCount.load(), LoadMicros.load() / 1000.0, ResidentBytes.load(), UnloadCount.load());
}

} // namespace devilution::hd

#else

namespace devilution::hd {

PixelProvenance *TrackPlane = nullptr;
const uint8_t *TrackBase = nullptr;
size_t TrackBaseSize = 0;
uint32_t TrackImage = 0;
int16_t TrackLeft = 0;
int16_t TrackTop = 0;
uint8_t TrackFree = 0;
uint32_t TrackSerial = 0;
uint8_t TrackUnder = 0;
uint8_t TrackShade = 0;
uint8_t TrackOutline = 0;
uint8_t TrackFloor = 0;

uint8_t LightLevelOf(const uint8_t * /*table*/) { return 0; }
void ClearSpan(const uint8_t * /*dst*/, unsigned /*n*/) { }
void ClearRect(SDL_Surface * /*surface*/, const SDL_Rect & /*rect*/) { }
bool Tint(const Surface & /*out*/, Rectangle /*rect*/, uint8_t /*color*/, const uint8_t * /*lut*/) { return false; }
void BeforeZoom(const Surface & /*out*/, Rectangle /*src*/) { }
void AfterZoom(const Surface & /*out*/, Rectangle /*dst*/) { }
bool Enabled() { return false; }
bool HasCursorArt() { return false; }
void WaitForPreloads() { }
void Init() { }
int PackScale() { return 1; }
void SetPackPath(std::string_view /*path*/, std::string_view /*base*/) { }
std::string PackPath() { return {}; }
int MonsterLight(std::string_view /*spritePath*/, std::string_view /*trnFile*/) { return 0; }
int UniqueMonsterLight(std::string_view /*spritePath*/, std::string_view /*trnFile*/, std::string_view /*uniqueTrn*/, std::string_view /*uniqueName*/) { return 0; }
MonsterGlow TypeGlow(std::string_view /*spritePath*/, std::string_view /*trnFile*/) { return {}; }
MonsterGlow UniqueGlow(std::string_view /*spritePath*/, std::string_view /*trnFile*/, std::string_view /*uniqueTrn*/, std::string_view /*uniqueName*/) { return {}; }
void RegisterSprites(std::string_view /*path*/, ClxSpriteListOrSheet /*sprites*/, const void * /*owner*/) { }
void RegisterMonsterSprites(std::string_view /*path*/, ClxSpriteListOrSheet /*sprites*/, const void * /*owner*/, std::string_view /*trnFile*/) { }
void RegisterSpriteList(std::string_view /*path*/, uint16_t /*group*/, ClxSpriteList /*list*/, const void * /*owner*/) { }
void ForgetSprites(const void * /*owner*/) { }
MemoryUse Memory() { return {}; }
MemoryUse Memory(std::string_view /*file*/) { return {}; }
bool Loaded(std::string_view /*file*/) { return false; }
void BeforeRecolour(ClxSprite /*sprite*/, const uint8_t * /*trn*/) { }
void AfterRecolour(ClxSprite /*sprite*/) { }
NamedRecolour::NamedRecolour(std::string_view /*name*/) { }
NamedRecolour::~NamedRecolour() = default;
void NameTrn(const uint8_t * /*trn*/, std::string_view /*name*/, std::string_view /*owner*/) { }
void TrackOffscreen(SDL_Surface * /*buffer*/) { }
void ForgetOffscreen(SDL_Surface * /*buffer*/) { }
ItemGraphic::ItemGraphic(int /*cursorGraphic*/) { }
ItemGraphic::ItemGraphic(int /*cursorGraphic*/, bool /*dropped*/, int /*uniqueIndex*/, std::string_view /*uniqueName*/) { }
ItemGraphic::~ItemGraphic() = default;
HeldItem::HeldItem(const void * /*who*/, int /*cursorGraphic*/, int /*uniqueIndex*/, std::string_view /*uniqueName*/) { }
HeldItem::HeldItem(const void * /*who*/, HeldPiece /*weapon*/, HeldPiece /*shield*/) { }
HeldItem::~HeldItem() = default;
void LetGoOfHeldArt(const void * /*who*/) { }
std::string HeldArt(const void * /*who*/) { return {}; }
HeldUse Held() { return {}; }
MonsterLook::MonsterLook(uint32_t /*seed*/, bool /*fixed*/) { }
MonsterLook::MonsterLook(Point /*corpseTile*/, bool /*fixed*/) { }
MonsterLook::~MonsterLook() = default;
uint32_t LookHash(uint32_t seed, uint32_t slot)
{
	uint32_t h = seed ^ (0x9E3779B9U * (slot + 1)) ^ 0x6A09E667U; // (murmur3's finaliser over the seed and the slot)
	h ^= h >> 16;
	h *= 0x7FEB352DU;
	h ^= h >> 15;
	h *= 0x846CA68BU;
	h ^= h >> 16;
	return h;
}

size_t LookPick(uint32_t hash, const std::vector<uint32_t> &weights)
{
	uint64_t total = 0;
	for (const uint32_t w : weights)
		total += w;
	if (total == 0) return 0;
	uint64_t at = hash % total;
	for (size_t i = 0; i < weights.size(); ++i) {
		if (at < weights[i]) return i;
		at -= weights[i];
	}
	return weights.size() - 1;
}
std::string LookOf(std::string_view /*family*/, uint32_t /*seed*/) { return {}; }
bool HasLooks() { return false; }
void PreloadLooks(ClxSpriteListOrSheet /*sprites*/, const std::vector<uint32_t> & /*seeds*/, bool /*background*/) { }
void PreloadLook(ClxSprite /*sprite*/, Point /*tile*/) { }
void SetLookLevel(int /*level*/, bool /*newGame*/) { }
void NoteCorpseLook(Point /*tile*/, uint32_t /*seed*/, bool /*fixed*/) { }
LookUse Looks() { return {}; }
void SetTarget(SDL_Surface * /*palSurface*/) { }
void RequestDump(std::string_view /*name*/) { }
void NewScene() { }
void ForgetView(const Surface & /*out*/) { }
void SetTileset(std::string_view /*name*/, int /*rows*/) { }
void SetCycledColors(uint8_t /*first*/, uint8_t /*last*/) { }
void SetLightTables(const uint8_t * /*tables*/, size_t /*size*/) { }
void SetLightTint(const uint16_t * /*tint*/) { }
BlendAlphaScope::BlendAlphaScope(uint8_t /*alpha*/) { }
BlendAlphaScope::~BlendAlphaScope() = default;
void SetLevelColours(const SDL_Color * /*palette*/, int /*levelType*/) { }
bool DrawSprite(const Surface & /*out*/, Point /*position*/, ClxSprite /*clx*/, const uint8_t * /*drawTrn*/, const Lightmap * /*lightmap*/, bool /*blended*/) { return false; }
void SetMissingArtHandler(MissingArtHandler /*handler*/) { }
uint32_t NextUiSerial() { return 0; }
void MarkUi(const uint8_t * /*dst*/, unsigned /*n*/, uint32_t /*serial*/) { }
std::vector<uint8_t> OutlineMask(const uint32_t * /*argb*/, int /*w*/, int /*h*/, int /*scale*/, bool /*skipShadow*/) { return {}; }
OutlineScope::OutlineScope(const Surface & /*out*/, ClxSprite /*clx*/, bool /*enabled*/, uint8_t /*color*/, bool /*skipShadow*/, const uint8_t * /*drawTrn*/) { }
void OutlineScope::finish() { }
OutlineScope::~OutlineScope() = default;
std::string TileVariantFile(std::string_view /*tileset*/, uint16_t /*pillar*/, Point /*tile*/, int /*period*/, int /*hashes*/) { return {}; }
PillarScope::PillarScope(const Surface & /*out*/, Point /*bottomLeft*/, uint16_t /*pillar*/, int /*rows*/, Point /*tile*/) { }
PillarScope::~PillarScope() = default;
bool DrawTile(const Surface & /*out*/, const Lightmap & /*lightmap*/, Point /*position*/, TileType /*tile*/, int /*height*/, MaskType /*maskType*/) { return false; }
bool ParseProp(std::string_view /*text*/, int /*rows*/, Prop & /*prop*/) { return false; }
Displacement SquareUnder(int /*x*/, int /*y*/, int /*rows*/) { return {}; }
bool HasProps() { return false; }
bool PropFloorOnly(uint16_t /*pillar*/) { return false; }
const std::vector<Displacement> &PropFeet()
{
	static const std::vector<Displacement> empty;
	return empty;
}
const Prop *PropAt(uint16_t /*pillar*/, Point /*tile*/, Displacement /*foot*/) { return nullptr; }
void DrawProp(const Surface & /*out*/, const Prop & /*prop*/, Point /*pillarTopLeft*/, const uint8_t * /*levels*/, const uint8_t * /*lightTables*/,
    int /*numLevels*/, const uint8_t (* /*blend*/)[256])
{
}
bool DrawShelfSprite(const Surface & /*out*/, std::string_view /*packPath*/, Point /*anchor*/, int /*lightLevel*/,
    const uint8_t * /*lightTables*/, int /*numLevels*/, bool /*outline*/, uint8_t /*outlineColor*/, Rectangle & /*outBounds*/)
{
	return false;
}
FloorOnlyScope::FloorOnlyScope(const Surface &out, Point /*bottomLeft*/, const uint8_t * /*tbl*/)
    : out_(out)
    , x0_(0)
    , y0_(0)
    , tbl_(nullptr)
    , image_(0)
    , serial_(0)
    , left_(0)
    , top_(0)
{
}
FloorOnlyScope::~FloorOnlyScope() = default;
bool InFloorDiamond(int /*x*/, int /*k*/) { return false; }
int LightFootRowAt(int /*x*/, int /*y*/) { return -1; }
void SetViewTransform(Point /*firstTile*/, Displacement /*offset*/, bool /*isTown*/, uint32_t /*frameTick*/) { }
void SetOcclusionGrid(const uint8_t * /*solidGrid*/, int /*width*/, int /*height*/) { }
void SetDungeonLightGrid(const uint8_t * /*dLightGrid*/, int /*width*/, int /*height*/) { }
void SetDynamicLights(const DynamicLight * /*lights*/, size_t /*count*/) { }
void SetDynamicLightRegion(const uint8_t * /*squares*/, int /*width*/, int /*height*/) { }
ShadowCasterScope::ShadowCasterScope(float /*footWx*/, float /*footWy*/, int /*footSx*/, int /*footSy*/) { }
ShadowCasterScope::~ShadowCasterScope() = default;
CastGlowScope::CastGlowScope(const CastGlow & /*glow*/) { }
CastGlowScope::~CastGlowScope() = default;
DecodedNormal DecodeNormalRoughness(uint8_t /*r*/, uint8_t /*g*/, uint8_t /*b*/) { return {}; }
float TraceWallVisibilityDDA(const uint8_t * /*solidGrid*/, int /*width*/, int /*height*/, float /*x0*/, float /*y0*/, float /*x1*/, float /*y1*/) { return 1.0f; }
void ProjectShadowPoint(float /*fx*/, float /*fy*/, float /*lx*/, float /*ly*/, float /*lz*/, float /*h*/, float &dsx, float &dsy) { dsx = dsy = 0.0f; }
uint32_t ShadeNormalPixel(uint8_t /*albedoR*/, uint8_t /*albedoG*/, uint8_t /*albedoB*/, const DecodedNormal & /*nrm*/,
    float /*px*/, float /*py*/, float /*pz*/, float /*dLightVal*/, const DynamicLight * /*lights*/, const float * /*visibilities*/, size_t /*lightCount*/)
{
	return 0xFF000000U;
}
bool DrawPackIcon(const Surface & /*out*/, std::string_view /*packPath*/, Rectangle /*dest*/) { return false; }
bool DrawPackImage(const Surface & /*out*/, std::string_view /*packPath*/, Rectangle /*dest*/, const PackImageOptions & /*options*/) { return false; }
bool HasPackImage(std::string_view /*packPath*/) { return false; }
size_t ForgetPackImages(std::string_view /*prefix*/) { return 0; }
size_t PackImagesLoaded(std::string_view /*prefix*/) { return 0; }
PackIconPixels ResamplePackPicture(const PackIconPixels & /*src*/, int /*dstW*/, int /*dstH*/) { return {}; }
bool Present(SDL_Renderer * /*renderer*/, SDL_Surface * /*palSurface*/, int /*dumpStep*/) { return false; }
void PreloadHeroArt(HeldPiece /*weapon*/, HeldPiece /*shield*/, const std::vector<ClxSpriteSheet> & /*sheets*/) { }
void DecodeInBackground(bool /*on*/) { }
void SetCropRowsForTest(bool /*on*/) { }
uint32_t PaletteGradesMadeForTest() { return 0; }
std::array<uint8_t, 3> NormalAtForTest(std::string_view /*file*/, int /*x*/, int /*y*/) { return {}; }
DecodeUse Decoding() { return {}; }
void PerfEndFrame() { }
void Flush() { }
void Shutdown() { }

} // namespace devilution::hd

#endif

namespace devilution::hd {

namespace {

/** A cast's light at full strength, by its kind: the colour, reach and strength of its spell's missiles' lights. */
struct CastLook {
	LightColour colour;
	float radius;
	float intensity;
};

CastLook CastLookOf(CastKind kind)
{
	switch (kind) {
	case CastKind::Fire:
		return { FireLightColour, 6.0f, 1.55f };
	case CastKind::Lightning:
		return { LightningLightColour, 6.5f, 1.65f };
	case CastKind::Magic:
	default:
		return { MagicCastLightColour, 5.5f, 2.2f }; // (violet is dimmer to the eye than orange or blue: more of it)
	}
}

/** How much of a cast light's strength its caster's glow adds to the caster's ambient light. */
constexpr float CastGlowShare = 0.36f;

} // namespace

float CastEnvelope(float progress, float release)
{
	release = std::clamp(release, 0.1f, 0.9f);
	progress = std::clamp(progress, 0.0f, 1.0f);
	const float t = progress < release ? progress / release : (1.0f - progress) / (1.0f - release);
	return t * t * (3.0f - 2.0f * t);
}

DynamicLight CastLight(CastKind kind, float envelope, float wx, float wy, uint32_t id)
{
	const CastLook look = CastLookOf(kind);
	DynamicLight light;
	light.wx = wx;
	light.wy = wy;
	light.wz = 1.0f; // (the hands)
	light.radius = look.radius;
	light.r = look.colour.r;
	light.g = look.colour.g;
	light.b = look.colour.b;
	light.intensity = look.intensity * std::clamp(envelope, 0.0f, 1.0f);
	light.flags = LightFlagWallShadow; // (no ground shadows: it stands in its caster)
	light.id = id;
	return light;
}

CastGlow CastGlowOf(CastKind kind, float envelope, uint32_t lightId)
{
	const CastLook look = CastLookOf(kind);
	const float strength = CastGlowShare * look.intensity * std::clamp(envelope, 0.0f, 1.0f);
	return { look.colour.r * strength, look.colour.g * strength, look.colour.b * strength, lightId };
}

} // namespace devilution::hd
