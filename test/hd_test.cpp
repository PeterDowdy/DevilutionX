#include "engine/render/hd.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <SDL.h>
#include <gtest/gtest.h>
#include <zlib.h>

#include "engine/clx_sprite.hpp"
#include "engine/render/clx_render.hpp"
#include "engine/render/dun_render.hpp"
#include "engine/render/hd_archive.hpp"
#include "engine/render/light_render.hpp"
#include "engine/render/primitive_render.hpp"
#include "engine/surface.hpp"
#include "utils/palette_blending.hpp"
#include "utils/png.h"

namespace devilution {
namespace {

namespace fs = std::filesystem;

/**
 * What the HD layer reported as missing art (hd.hpp "Art that is missing"): in the game app_fatal, here recorded so the test binary carries on.
 * A report a test doesn't expect (MissingArtExpected) fails it.
 */
std::vector<std::string> MissingArtMessages;
bool ExpectingMissingArt = false;

void RecordMissingArt(const std::string &message)
{
	if (!ExpectingMissingArt) ADD_FAILURE() << "unexpected " << message;
	MissingArtMessages.push_back(message);
}

const bool MissingArtHandlerInstalled = (hd::SetMissingArtHandler(&RecordMissingArt), true);

/** While it lives, missing art is expected: its reports are collected in MissingArtMessages (cleared when it starts). */
struct MissingArtExpected {
	MissingArtExpected()
	{
		MissingArtMessages.clear();
		ExpectingMissingArt = true;
	}
	~MissingArtExpected() { ExpectingMissingArt = false; }
};

/** Expects exactly one report of missing art since the last MissingArtExpected, and that it says ``what`` and names ``file``. */
void ExpectMissingArt(const std::string &what, const std::string &file, const std::string &reason)
{
	ASSERT_EQ(MissingArtMessages.size(), 1U) << what;
	const std::string &m = MissingArtMessages[0];
	EXPECT_EQ(m.rfind("HD art missing: " + what + " -> " + file + " in ", 0), 0U) << m;
	EXPECT_NE(m.find("(" + reason + ")"), std::string::npos) << m;
	MissingArtMessages.clear();
}

#ifdef _WIN32
int setenv(const char *name, const char *value, int /*overwrite*/)
{
	return _putenv_s(name, value);
}

int unsetenv(const char *name)
{
	return _putenv_s(name, "");
}
#endif

/**
 * A PNG file read and closed again. png.h's IMG_LoadPNG(path) leaves its file open; on Windows an open file can't be deleted, so the
 * tests' fs::remove_all of their pack (which holds the dumped frames) would throw.
 */
SDL_Surface *ReadPng(const char *file)
{
	SDL_RWops *src = SDL_RWFromFile(file, "rb");
	if (src == nullptr) return nullptr;
	SDL_Surface *loaded = IMG_LoadPNG_RW(src);
	SDL_RWclose(src);
	return loaded;
}

// Palette indices: the sprites' own colour, a monster type's swap of it, and a unique monster's on top
constexpr uint8_t Own = 10;
constexpr uint8_t Swapped = 20;
constexpr uint8_t Unique = 30;

/** A CLX list of one 4x4 sprite, every pixel ``Own``. */
std::vector<uint8_t> Sprite()
{
	std::vector<uint8_t> data = { 1, 0, 0, 0, 12, 0, 0, 0, 38, 0, 0, 0, 6, 0, 4, 0, 4, 0 };
	for (int row = 0; row < 4; ++row)
		data.insert(data.end(), { 0xFC, Own, Own, Own, Own });
	return data;
}

std::array<SDL_Color, 256> Palette()
{
	std::array<SDL_Color, 256> colors;
	colors.fill({ 100, 100, 100, 255 });
	colors[Own] = { 200, 50, 50, 255 };
	colors[Swapped] = { 50, 50, 200, 255 };
	colors[Unique] = { 50, 200, 50, 255 };
	return colors;
}

/**
 * The art index the layer gives art of the flat colour ``c`` against the reference palette ``colors`` (hd.cpp ComputeArtSource): the entry of
 * 1..254 nearest the colour at 5 bits a channel (weights 2, 4, 3), black entries (and near-black ones of 1..31) left out. What the PalSurface shows of the art, unlit.
 */
uint8_t ArtIndex(const std::array<SDL_Color, 256> &colors, SDL_Color c)
{
	const auto five = [](uint8_t v) { return ((v >> 3) << 3) | (v >> 5); };
	const int r = five(c.r), g = five(c.g), b = five(c.b);
	uint8_t best = 1;
	int bestD = 1 << 30;
	for (int i = 1; i < 255; ++i) {
		const SDL_Color e = colors[i];
		if (e.r == 0 && e.g == 0 && e.b == 0) continue;
		if (i <= 31 && e.r + e.g + e.b < 24) continue; // (near-black entries a level may animate: never an art index)
		const int d = 2 * (e.r - r) * (e.r - r) + 4 * (e.g - g) * (e.g - g) + 3 * (e.b - b) * (e.b - b);
		if (d < bestD) {
			bestD = d;
			best = static_cast<uint8_t>(i);
		}
	}
	return best;
}

/** One HD image, 8x8 of one colour. */
void WriteArt(const fs::path &pack, const std::string &file, SDL_Color c, std::ofstream &index)
{
	fs::create_directories((pack / file).parent_path());
	SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 32, SDL_PIXELFORMAT_ARGB8888);
	SDL_FillRect(s, nullptr, SDL_MapRGBA(s->format, c.r, c.g, c.b, 255));
	IMG_SavePNG(s, (pack / file).string().c_str());
	SDL_FreeSurface(s);
	index << "image " << file << " palettes/test.pal\n";
}

SDL_Color At(SDL_Surface *hd, int x, int y)
{
	SDL_Color c;
	SDL_GetRGB(static_cast<uint32_t *>(hd->pixels)[y * (hd->pitch / 4) + x], hd->format, &c.r, &c.g, &c.b);
	return c;
}

void ExpectColor(SDL_Color got, int r, int g, int b, const char *what)
{
	EXPECT_EQ(got.r, r) << what;
	EXPECT_EQ(got.g, g) << what;
	EXPECT_EQ(got.b, b) << what;
}

TEST(HdTest, DrawsTheArtOfEachPaletteSwap)
{
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_test";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteArt(pack, "sprite/test/a/0.0.png", { 120, 60, 60 }, index);
		WriteArt(pack, "sprite/test/a@+u/0.0.png", { 60, 60, 120 }, index);
		WriteArt(pack, "sprite/test/b/0.0.png", { 120, 60, 60 }, index);
		WriteArt(pack, "sprite/test/b@swap/0.0.png", { 60, 120, 60 }, index);
		WriteArt(pack, "sprite/test/b@swap+u/0.0.png", { 120, 120, 60 }, index);
		WriteArt(pack, "sprite/test/b@swap+u~bonesaw-the-litch/0.0.png", { 200, 120, 60 }, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 48, 8, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 0);
	hd::SetTarget(pal);
	const Surface out(pal);

	std::array<uint8_t, 256> typeTrn, uniqueTrn, otherTrn;
	for (int i = 0; i < 256; ++i)
		typeTrn[i] = uniqueTrn[i] = otherTrn[i] = static_cast<uint8_t>(i);
	typeTrn[Own] = Swapped;
	otherTrn[Own] = Swapped;
	uniqueTrn[Own] = Swapped;
	uniqueTrn[Swapped] = Unique;
	hd::NameTrn(uniqueTrn.data(), "Monsters\\Monsters\\U");
	// Two more unique monsters with that same TRN (each loads a copy of its own): one with art that is its alone, one without
	std::array<uint8_t, 256> bonesawTrn = uniqueTrn, stormbaneTrn = uniqueTrn;
	hd::NameTrn(bonesawTrn.data(), "Monsters\\Monsters\\U", "Bonesaw the Litch");
	hd::NameTrn(stormbaneTrn.data(), "Monsters\\Monsters\\U", "Stormbane");

	std::vector<uint8_t> a = Sprite();
	std::vector<uint8_t> b = Sprite();
	hd::RegisterSpriteList("Test\\A.CL2", 0, ClxSpriteList { a.data() });
	hd::RegisterSpriteList("Test\\B.CL2", 0, ClxSpriteList { b.data() });
	{
		const hd::NamedRecolour swap("Test\\Swap"); // as InitMonsterTRN applies a type's TRN
		ClxApplyTrans(ClxSpriteList { b.data() }, typeTrn.data());
	}

	ClxDrawTRN(out, { 0, 3 }, ClxSpriteList { a.data() }[0], otherTrn.data()); // an unnamed TRN: graded
	ClxDrawTRN(out, { 8, 3 }, ClxSpriteList { a.data() }[0], uniqueTrn.data());
	ClxDraw(out, { 16, 3 }, ClxSpriteList { b.data() }[0]);
	ClxDrawTRN(out, { 24, 3 }, ClxSpriteList { b.data() }[0], uniqueTrn.data());
	ClxDrawTRN(out, { 32, 3 }, ClxSpriteList { b.data() }[0], bonesawTrn.data());
	ClxDrawTRN(out, { 40, 3 }, ClxSpriteList { b.data() }[0], stormbaneTrn.data());
	hd::Present(nullptr, pal);

	SDL_Surface *hd = ReadPng((dump / "hd-00000.png").string().c_str());
	ASSERT_NE(hd, nullptr);
	SDL_Surface *argb = SDL_ConvertSurfaceFormat(hd, SDL_PIXELFORMAT_ARGB8888, 0);
	// Own art graded by live[Swapped] / ref[Own], as before swaps had art
	ExpectColor(At(argb, 2, 2), 30, 60, 240, "a through an unnamed TRN");
	// A swap's art shows it already: drawn as it is, so its pixels must record the swapped indices
	ExpectColor(At(argb, 18, 2), 60, 60, 120, "a through the unique's TRN");
	ExpectColor(At(argb, 34, 2), 60, 120, 60, "b in its type's swap");
	ExpectColor(At(argb, 50, 2), 120, 120, 60, "b in its type's swap, through the unique's TRN");
	ExpectColor(At(argb, 66, 2), 200, 120, 60, "b through the TRN of a unique with art of its own");
	ExpectColor(At(argb, 82, 2), 120, 120, 60, "b through the TRN of a unique without: the art its TRN's monsters share");
	SDL_FreeSurface(argb);
	SDL_FreeSurface(hd);
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

/** A CLX list of one 4x4 sprite whose left column is transparent: the other three, every pixel ``Own``. */
std::vector<uint8_t> NarrowSprite()
{
	std::vector<uint8_t> data = { 1, 0, 0, 0, 12, 0, 0, 0, 38, 0, 0, 0, 6, 0, 4, 0, 4, 0 };
	for (int row = 0; row < 4; ++row)
		data.insert(data.end(), { 1, 0xFD, Own, Own, Own });
	return data;
}

/** One 8x8 HD image: opaque ``c`` everywhere except a transparent 2x2 hole at (2, 2) when ``hole``. */
void WriteArtWithHole(const fs::path &pack, const std::string &file, SDL_Color c, bool hole, std::ofstream &index)
{
	fs::create_directories((pack / file).parent_path());
	SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 32, SDL_PIXELFORMAT_ARGB8888);
	for (int y = 0; y < 8; ++y) {
		for (int x = 0; x < 8; ++x) {
			const bool clear = hole && x >= 2 && x < 4 && y >= 2 && y < 4;
			static_cast<uint32_t *>(s->pixels)[y * (s->pitch / 4) + x] = clear ? 0U : (0xFF000000U | (c.r << 16) | (c.g << 8) | c.b);
		}
	}
	IMG_SavePNG(s, (pack / file).string().c_str());
	SDL_FreeSurface(s);
	index << "image " << file << " palettes/test.pal\n";
}

/** One 8x8 HD image: opaque ``c`` except its left two columns (the first pixel of a 4x4 sprite at scale 2), which are transparent. */
void WriteArtLeftClear(const fs::path &pack, const std::string &file, SDL_Color c, std::ofstream &index)
{
	fs::create_directories((pack / file).parent_path());
	SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 32, SDL_PIXELFORMAT_ARGB8888);
	for (int y = 0; y < 8; ++y)
		for (int x = 0; x < 8; ++x)
			static_cast<uint32_t *>(s->pixels)[y * (s->pitch / 4) + x] = x < 2 ? 0U : (0xFF000000U | (c.r << 16) | (c.g << 8) | c.b);
	IMG_SavePNG(s, (pack / file).string().c_str());
	SDL_FreeSurface(s);
	index << "image " << file << " palettes/test.pal\n";
}

/**
 * The newest HD frame in ``dump``: the highest numbered "hd-NNNNN.png" (or, with none, the last "hd-" file by name).
 * Directory order is unspecified (ext4 hashes names), so a test that presents more than once must not take the first entry.
 */
SDL_Surface *LoadFrame(const fs::path &dump)
{
	fs::path numbered;
	fs::path named;
	for (const fs::directory_entry &entry : fs::directory_iterator(dump)) {
		const std::string file = entry.path().filename().string();
		if (file.rfind("hd-", 0) != 0) continue;
		const bool isNumbered = file.size() > 3 && std::isdigit(static_cast<unsigned char>(file[3])) != 0;
		fs::path &best = isNumbered ? numbered : named;
		if (best.empty() || best.filename().string() < file) best = entry.path();
	}
	const fs::path &newest = numbered.empty() ? named : numbered;
	if (newest.empty()) return nullptr;
	SDL_Surface *loaded = ReadPng(newest.string().c_str());
	if (loaded == nullptr) return nullptr;
	SDL_Surface *argb = SDL_ConvertSurfaceFormat(loaded, SDL_PIXELFORMAT_ARGB8888, 0);
	SDL_FreeSurface(loaded);
	return argb;
}

constexpr SDL_Color Background = { 100, 100, 100, 255 };
constexpr SDL_Color FrontArt = { 120, 60, 60, 255 };
constexpr SDL_Color BackArt = { 60, 120, 60, 255 };
constexpr uint8_t BackgroundIndex = 5;

/**
 * Draws, on a surface ``width`` wide, a sprite whose left column is transparent (at lo pixels x 8..11, y 4..7), and one over another
 * sprite with art of its own (x 16..19, y 4..7), in a pack that is ``free`` or not. The art of the first covers the whole sprite,
 * the art of the front sprite of the second has a hole over its pixel (17, 5). ``after`` runs before the frame is presented.
 * Returns the HD frame; the PalSurface comes back in ``palOut``.
 */
SDL_Surface *DrawFreeScenario(const std::string &name, int width, SDL_Surface **palOut, const std::function<void(SDL_Surface *)> &after = {}, bool overlap = false)
{
	const fs::path pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteArtWithHole(pack, "sprite/" + name + "/a/0.0.png", FrontArt, false, index);
		WriteArtWithHole(pack, "sprite/" + name + "/back/0.0.png", BackArt, false, index);
		WriteArtWithHole(pack, "sprite/" + name + "/front/0.0.png", FrontArt, true, index);
		WriteArtLeftClear(pack, "sprite/" + name + "/overlap/0.0.png", FrontArt, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	EXPECT_TRUE(hd::Enabled());

	// Not the size of any other test's surface, so that the provenance plane starts clean
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, width, 12, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	const Surface out(pal);

	// Sprites are found by the address of their pixel data: keep these alive and in place
	static std::vector<uint8_t> narrow, back, front, later;
	narrow = NarrowSprite();
	back = Sprite();
	front = Sprite();
	later = NarrowSprite();
	hd::RegisterSpriteList(name + "\\A.CL2", 0, ClxSpriteList { narrow.data() });
	hd::RegisterSpriteList(name + "\\Back.CL2", 0, ClxSpriteList { back.data() });
	hd::RegisterSpriteList(name + "\\Front.CL2", 0, ClxSpriteList { front.data() });
	hd::RegisterSpriteList(name + "\\Overlap.CL2", 0, ClxSpriteList { later.data() });
	ClxDraw(out, { 8, 7 }, ClxSpriteList { narrow.data() }[0]);
	ClxDraw(out, { 16, 7 }, ClxSpriteList { back.data() }[0]);
	ClxDraw(out, { 16, 7 }, ClxSpriteList { front.data() }[0]);
	// A later sprite whose art rectangle covers the front sprite's hole (lo pixel (17, 5)), though its own left column, with that pixel, is
	// transparent, in the original and in its art
	if (overlap) ClxDraw(out, { 17, 7 }, ClxSpriteList { later.data() }[0]);
	if (after) after(pal);
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	fs::remove_all(pack);
	*palOut = pal;
	return frame;
}

TEST(HdTest, FreeSilhouetteDrawsOutsideTheFootprintAndRevealsWhatWasBehind)
{
	SDL_Surface *pal = nullptr;
	SDL_Surface *frame = DrawFreeScenario("free", 40, &pal);
	ASSERT_NE(frame, nullptr);
	// The art covers the transparent left column of the first sprite (lo pixel (8, 4) is HD (16, 8))
	ExpectColor(At(frame, 16, 8), FrontArt.r, FrontArt.g, FrontArt.b, "the art outside the footprint");
	ExpectColor(At(frame, 17, 9), FrontArt.r, FrontArt.g, FrontArt.b, "the art outside the footprint, its last pixel");
	ExpectColor(At(frame, 18, 8), FrontArt.r, FrontArt.g, FrontArt.b, "the art inside the footprint");
	ExpectColor(At(frame, 14, 8), Background.r, Background.g, Background.b, "outside the art's rectangle");
	EXPECT_EQ(static_cast<uint8_t *>(pal->pixels)[4 * pal->pitch + 8], Own) << "the extension takes the art's index (Own: the colour nearest FrontArt)";
	// The front sprite's hole shows the back sprite's art, not the front sprite's own pixel
	ExpectColor(At(frame, 34, 10), BackArt.r, BackArt.g, BackArt.b, "the hole shows what was behind");
	ExpectColor(At(frame, 35, 11), BackArt.r, BackArt.g, BackArt.b, "the hole shows what was behind, its last pixel");
	ExpectColor(At(frame, 32, 10), FrontArt.r, FrontArt.g, FrontArt.b, "the front art beside the hole");
	SDL_FreeSurface(frame);
	SDL_FreeSurface(pal);
}

TEST(HdTest, ASeeThroughDrawOverAFreeSilhouetteKeepsWhatWasBehindTheSilhouette)
{
	// The front sprite's hole (lo (17, 5)) shows the back sprite's art. A see-through draw over the front sprite then takes the front sprite
	// as what is behind it; the second behind layer keeps the back sprite under the front sprite's hole, so the hole still shows the back
	// art through the see-through draw instead of the front sprite's own 1x colour
	SDL_Surface *pal = nullptr;
	static std::vector<uint8_t> over;
	over = Sprite();
	SDL_Surface *frame = DrawFreeScenario("behind2", 56, &pal, [](SDL_Surface *s) {
		hd::RegisterSpriteList("behind2\\Back.CL2", 0, ClxSpriteList { over.data() }); // the back art (BackArt, whole)
		ClxDrawBlended(Surface(s), { 16, 7 }, ClxSpriteList { over.data() }[0]);
	});
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 34, 10), BackArt.r, BackArt.g, BackArt.b, "the hole: half the back art over the back art behind the front sprite");
	ExpectColor(At(frame, 35, 11), BackArt.r, BackArt.g, BackArt.b, "the hole, its last pixel");
	ExpectColor(At(frame, 32, 10), (BackArt.r + FrontArt.r) / 2, (BackArt.g + FrontArt.g) / 2, (BackArt.b + FrontArt.b) / 2,
	    "beside the hole: half the back art over the front art");
	SDL_FreeSurface(frame);
	SDL_FreeSurface(pal);
}

/** ``art`` blended half with ``box`` ``times`` times over, per channel as the HD layer does (BlendColors: (a + b) / 2, rounded down). */
SDL_Color Boxed(SDL_Color art, SDL_Color box, int times)
{
	for (int i = 0; i < times; ++i)
		art = { static_cast<uint8_t>((art.r + box.r) / 2), static_cast<uint8_t>((art.g + box.g) / 2), static_cast<uint8_t>((art.b + box.b) / 2), 255 };
	return art;
}

TEST(HdTest, ASeeThroughBoxDarkensTheHdPictureNotThe1997One)
{
	// A dialogue's backdrop (a store, a towner's text, the help) is no art: DrawHalfTransparentRectTo blends what is under it with black. Its
	// pixels held nothing the layer drew, so the box showed the 1997 picture, darkened, instead of the HD one
	SDL_Surface *pal = nullptr;
	std::array<uint8_t, 2> under {};
	SDL_Surface *frame = DrawFreeScenario("tint", 60, &pal, [&under](SDL_Surface *s) {
		under = { static_cast<uint8_t *>(s->pixels)[5 * s->pitch + 9], static_cast<uint8_t *>(s->pixels)[5 * s->pitch + 18] };
		const Surface out(s);
		DrawHalfTransparentRectTo(out, 8, 4, 4, 4); // over the first sprite, once
		for (int i = 0; i < 3; ++i)
			DrawHalfTransparentRectTo(out, 16, 4, 4, 4);            // over the second, three times (the info boxes)
		DrawHalfTransparentRectTo(out, 24, 4, 2, 2, Unique);        // a box of a colour (the party panel's red) over nothing drawn in HD
		static_cast<uint8_t *>(s->pixels)[7 * s->pitch + 11] = Own; // a draw without HD over the box (its text)
	});
	ASSERT_NE(frame, nullptr);
	const std::array<SDL_Color, 256> colors = Palette();
	const SDL_Color black = colors[0];
	EXPECT_EQ(static_cast<uint8_t *>(pal->pixels)[5 * pal->pitch + 9], paletteTransparencyLookup[0][under[0]]) << "the PalSurface as without HD";
	EXPECT_EQ(static_cast<uint8_t *>(pal->pixels)[5 * pal->pitch + 18], paletteTransparencyLookup[0][paletteTransparencyLookup[0][paletteTransparencyLookup[0][under[1]]]])
	    << "the PalSurface as without HD, three boxes";
	SDL_Color c = Boxed(FrontArt, black, 1);
	ExpectColor(At(frame, 18, 10), c.r, c.g, c.b, "the HD art under the box, darkened");
	ExpectColor(At(frame, 16, 8), c.r, c.g, c.b, "the art a free silhouette adds, under the box");
	c = Boxed(FrontArt, black, 3);
	ExpectColor(At(frame, 32, 10), c.r, c.g, c.b, "the HD art under three boxes");
	c = Boxed(BackArt, black, 3);
	ExpectColor(At(frame, 34, 10), c.r, c.g, c.b, "the back art in the front sprite's hole, under three boxes");
	c = Boxed(Background, colors[Unique], 1);
	ExpectColor(At(frame, 48, 8), c.r, c.g, c.b, "a box of a colour over a pixel without HD");
	const SDL_Color own = colors[Own];
	ExpectColor(At(frame, 22, 14), own.r, own.g, own.b, "a draw without HD over the box shows as drawn");
	ExpectColor(At(frame, 24, 8), Background.r, Background.g, Background.b, "beside the box");
	SDL_FreeSurface(frame);
	SDL_FreeSurface(pal);
}

TEST(HdTest, ArtDrawnOverASeeThroughBoxShowsTheDarkenedHdPictureWhereItIsTransparent)
{
	// What is drawn over a dialogue's box (a sprite of its own, the cursor's item) keeps the box as what is behind it, and the box what was
	// behind the box: where that art is transparent, the darkened HD picture shows, not the 1997 one
	SDL_Surface *pal = nullptr;
	static std::vector<uint8_t> over;
	over = Sprite();
	SDL_Surface *frame = DrawFreeScenario("tintover", 68, &pal, [](SDL_Surface *s) {
		const Surface out(s);
		DrawHalfTransparentRectTo(out, 8, 4, 4, 4);
		hd::RegisterSpriteList("tintover\\Front.CL2", 0, ClxSpriteList { over.data() }); // the front art: a hole at lo (9, 5)
		ClxDraw(out, { 8, 7 }, ClxSpriteList { over.data() }[0]);
	});
	ASSERT_NE(frame, nullptr);
	const SDL_Color c = Boxed(FrontArt, Palette()[0], 1);
	ExpectColor(At(frame, 18, 10), c.r, c.g, c.b, "the hole: the first sprite's art under the box, darkened");
	ExpectColor(At(frame, 19, 11), c.r, c.g, c.b, "the hole, its last pixel");
	ExpectColor(At(frame, 16, 8), FrontArt.r, FrontArt.g, FrontArt.b, "the art drawn over the box");
	SDL_FreeSurface(frame);
	SDL_FreeSurface(pal);
}

TEST(HdTest, TheZoomedViewShowsItsHdPictureAtTwiceItsSize)
{
	// Zoom draws the view at half size and doubles it in place (scrollrt.cpp Zoom): the doubled pixels held nothing the layer drew, so the
	// whole zoomed view showed the 1997 picture enlarged. Now it shows the half-size view's HD picture, each HD pixel 2 x 2
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_zoom";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	constexpr SDL_Color A = { 200, 40, 40, 255 };
	constexpr SDL_Color B = { 40, 40, 200, 255 };
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		// 8 x 8 for a 4 x 4 sprite: HD columns A, B, A, B, ... (each original pixel A on its left, B on its right)
		fs::create_directories(pack / "sprite/zoom/a");
		SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 32, SDL_PIXELFORMAT_ARGB8888);
		for (int y = 0; y < 8; ++y)
			for (int x = 0; x < 8; ++x) {
				const SDL_Color c = (x % 2) == 0 ? A : B;
				static_cast<uint32_t *>(s->pixels)[y * (s->pitch / 4) + x] = 0xFF000000U | (c.r << 16) | (c.g << 8) | c.b;
			}
		IMG_SavePNG(s, (pack / "sprite/zoom/a/0.0.png").string().c_str());
		SDL_FreeSurface(s);
		index << "image sprite/zoom/a/0.0.png palettes/test.pal\n";
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 36, 18, 8, SDL_PIXELFORMAT_INDEX8); // (a size no other test uses)
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	const Surface out(pal);
	static std::vector<uint8_t> sprite;
	sprite = Sprite();
	hd::RegisterSpriteList("zoom\\A.CL2", 0, ClxSpriteList { sprite.data() });
	const Surface view = out.subregionY(0, 16);
	hd::ForgetView(view);
	ClxDraw(view, { 0, 7 }, ClxSpriteList { sprite.data() }[0]); // the half-size view: the sprite at (0..3, 4..7)
	// Zoom's doubling of the 8 x 8 half-size view over 16 x 16
	hd::BeforeZoom(view, { { 0, 0 }, { 8, 8 } });
	std::vector<uint8_t> half(64);
	for (int y = 0; y < 8; ++y)
		for (int x = 0; x < 8; ++x)
			half[y * 8 + x] = view[{ x, y }];
	for (int y = 0; y < 16; ++y)
		for (int x = 0; x < 16; ++x)
			view[{ x, y }] = half[(y / 2) * 8 + x / 2];
	hd::AfterZoom(view, { { 0, 0 }, { 16, 16 } });
	DrawHalfTransparentRectTo(out, 4, 12, 2, 2); // a box over the zoomed view
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	ASSERT_NE(frame, nullptr);
	// The sprite's first original pixel (0, 4) is zoomed to (0..1, 8..9): HD (0..3, 16..19), its left half A over two HD columns, then B
	ExpectColor(At(frame, 0, 16), A.r, A.g, A.b, "the zoomed art's first HD column, doubled");
	ExpectColor(At(frame, 1, 17), A.r, A.g, A.b, "the zoomed art's first HD column, doubled (2)");
	ExpectColor(At(frame, 2, 16), B.r, B.g, B.b, "the zoomed art's second HD column, doubled");
	ExpectColor(At(frame, 3, 19), B.r, B.g, B.b, "the zoomed art's second HD column, doubled (2)");
	ExpectColor(At(frame, 14, 30), B.r, B.g, B.b, "the zoomed art's last pixel");
	ExpectColor(At(frame, 16, 16), Background.r, Background.g, Background.b, "beside the zoomed sprite");
	const SDL_Color boxedA = Boxed(A, colors[0], 1);
	const SDL_Color boxedB = Boxed(B, colors[0], 1);
	ExpectColor(At(frame, 8, 24), boxedA.r, boxedA.g, boxedA.b, "a box over the zoomed view darkens its HD picture");
	ExpectColor(At(frame, 10, 24), boxedB.r, boxedB.g, boxedB.b, "a box over the zoomed view darkens its HD picture (2)");
	EXPECT_EQ((view[{ 2, 9 }]), half[4 * 8 + 1]) << "the PalSurface as Zoom doubled it";
	EXPECT_EQ(half[4 * 8 + 1], ArtIndex(colors, { 120, 40, 120, 255 })) << "the half-size view: the art's index (its blocks' mean colour)";
	SDL_FreeSurface(frame);
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

TEST(HdTest, FreeSilhouetteGivesWayToLaterDraws)
{
	SDL_Surface *pal = nullptr;
	// Draws that don't know the HD layer overwrite an extension pixel and a pixel of the sprite after it has drawn
	SDL_Surface *frame = DrawFreeScenario("later", 48, &pal, [](SDL_Surface *s) {
		static_cast<uint8_t *>(s->pixels)[4 * s->pitch + 8] = Unique;
		static_cast<uint8_t *>(s->pixels)[5 * s->pitch + 9] = Unique;
	});
	ASSERT_NE(frame, nullptr);
	const SDL_Color unique = Palette()[Unique];
	ExpectColor(At(frame, 16, 8), unique.r, unique.g, unique.b, "an extension pixel overwritten later");
	ExpectColor(At(frame, 18, 10), unique.r, unique.g, unique.b, "a sprite pixel overwritten later");
	ExpectColor(At(frame, 18, 8), FrontArt.r, FrontArt.g, FrontArt.b, "its neighbour");
	SDL_FreeSurface(frame);
	SDL_FreeSurface(pal);
}

TEST(HdTest, ALaterSpritesRectangleLeavesWhatIsBehindAnEarlierOneAlone)
{
	// The town's buildings are drawn after the hero and their art rectangles cover him, with nothing drawn over most of it. Every pixel of
	// such a rectangle used to take the sprite under it as its "ground": the hero's transparent art then blended over his own original
	// pixels (the 1997 warrior behind the new one). Now a draw keeps the record only of the pixels it wrote.
	SDL_Surface *pal = nullptr;
	SDL_Surface *frame = DrawFreeScenario("rect", 52, &pal, {}, true);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 34, 10), BackArt.r, BackArt.g, BackArt.b, "the hole still shows what was behind the front sprite");
	ExpectColor(At(frame, 35, 11), BackArt.r, BackArt.g, BackArt.b, "the hole still shows what was behind, its last pixel");
	ExpectColor(At(frame, 32, 10), FrontArt.r, FrontArt.g, FrontArt.b, "the front art beside the hole");
	SDL_FreeSurface(frame);
	SDL_FreeSurface(pal);
}

TEST(HdTest, OffscreenBuffersCarryTheirArtToTheScreen)
{
	// The control panel is drawn once into BottomBuffer and blitted to the screen every frame: its art must survive the copy
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_offscreen";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteArt(pack, "sprite/panel/a/0.0.png", FrontArt, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 36, 10, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	SDL_Surface *buffer = SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_FillRect(buffer, nullptr, BackgroundIndex);
	SDL_Surface *plain = SDL_CreateRGBSurfaceWithFormat(0, 4, 4, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_FillRect(plain, nullptr, Own);
	hd::TrackOffscreen(buffer);

	static std::vector<uint8_t> sprite;
	sprite = Sprite();
	hd::RegisterSpriteList("Panel\\A.CL2", 0, ClxSpriteList { sprite.data() });
	const Surface out(pal);
	ClxDraw(Surface(buffer), { 2, 5 }, ClxSpriteList { sprite.data() }[0]); // buffer x 2..5, y 2..5
	out.BlitFrom(Surface(buffer), MakeSdlRect(0, 0, 8, 8), { 10, 1 });      // screen x 12..15, y 3..6
	ClxDraw(out, { 24, 6 }, ClxSpriteList { sprite.data() }[0]);            // screen x 24..27, y 3..6
	out.BlitFrom(Surface(plain), MakeSdlRect(0, 0, 4, 4), { 24, 3 });       // ... then covered by a copy from an untracked buffer
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 24, 6), FrontArt.r, FrontArt.g, FrontArt.b, "the buffer's art after the blit");
	ExpectColor(At(frame, 31, 13), FrontArt.r, FrontArt.g, FrontArt.b, "the buffer's art after the blit, its last pixel");
	ExpectColor(At(frame, 22, 6), Background.r, Background.g, Background.b, "beside it");
	const SDL_Color own = Palette()[Own];
	ExpectColor(At(frame, 50, 8), own.r, own.g, own.b, "a copy from an untracked buffer shows its own pixels");
	hd::ForgetOffscreen(buffer);
	SDL_FreeSurface(frame);
	SDL_FreeSurface(plain);
	SDL_FreeSurface(buffer);
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

TEST(HdTest, OffscreenBuffersDrawnByTheLoaderCarryTheirArtToTheScreen)
{
	// InitMainPanel runs on the level loader's thread: the panel and flasks it composes into their tracked buffers keep their art, while the
	// main thread has a draw of its own open
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_offscreen_loader";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteArt(pack, "sprite/loaderpanel/a/0.0.png", FrontArt, index);
		WriteArt(pack, "sprite/loaderpanel/b/0.0.png", BackArt, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 38, 10, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	SDL_Surface *buffer = SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_FillRect(buffer, nullptr, BackgroundIndex);
	hd::TrackOffscreen(buffer);

	static std::vector<uint8_t> panel, other;
	panel = Sprite();
	other = Sprite();
	hd::RegisterSpriteList("LoaderPanel\\A.CL2", 0, ClxSpriteList { panel.data() });
	hd::RegisterSpriteList("LoaderPanel\\B.CL2", 0, ClxSpriteList { other.data() });
	const Surface out(pal);
	{
		const hd::PillarScope pillar(out, { 0, 11 }, 0, 1); // the main thread's draw, open meanwhile
		const hd::PixelProvenance *mainPlane = hd::TrackPlane;
		std::thread loader([&]() { ClxDraw(Surface(buffer), { 2, 5 }, ClxSpriteList { panel.data() }[0]); });
		loader.join();
		EXPECT_EQ(hd::TrackPlane, mainPlane) << "the main thread's draw is still open, as it was";
	}
	EXPECT_EQ(hd::TrackPlane, nullptr);
	ClxDraw(out, { 24, 6 }, ClxSpriteList { other.data() }[0]);
	out.BlitFrom(Surface(buffer), MakeSdlRect(0, 0, 8, 8), { 10, 1 }); // screen x 12..15, y 3..6
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 24, 6), FrontArt.r, FrontArt.g, FrontArt.b, "the art the loader drew into the buffer, after the blit");
	ExpectColor(At(frame, 31, 13), FrontArt.r, FrontArt.g, FrontArt.b, "its last pixel");
	ExpectColor(At(frame, 48, 6), BackArt.r, BackArt.g, BackArt.b, "and the main thread's draws keep their own art");
	hd::ForgetOffscreen(buffer);
	SDL_FreeSurface(frame);
	SDL_FreeSurface(buffer);
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

TEST(HdTest, HellfireMenuArtIsKeptApartFromDiablos)
{
	// LoadPcxSpriteList names a menu file that a Hellfire archive supplies "<name>@hf" (Hellfire's ui_art\heros.pcx has the monk as frame 3,
	// where Diablo's has the new-hero portrait): each name draws its own art only, never the other game's
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_menus";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteArt(pack, "sprite/ui_art/heros/0.0.png", { 120, 60, 60 }, index);
		WriteArt(pack, "sprite/ui_art/heros@hf/0.0.png", { 60, 120, 60 }, index);
		WriteArt(pack, "sprite/ui_art/title/0.0.png", { 60, 60, 120 }, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 24, 8, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 0);
	hd::SetTarget(pal);
	const Surface out(pal);
	std::vector<uint8_t> diablo = Sprite();
	std::vector<uint8_t> hellfire = Sprite();
	std::vector<uint8_t> title = Sprite();
	hd::RegisterSpriteList("ui_art\\heros.pcx", 0, ClxSpriteList { diablo.data() });
	hd::RegisterSpriteList("ui_art\\heros@hf", 0, ClxSpriteList { hellfire.data() });
	hd::RegisterSpriteList("ui_art\\title@hf", 0, ClxSpriteList { title.data() }); // Hellfire's own title, no art of its own: drawing it stops the game
	ClxDraw(out, { 0, 3 }, ClxSpriteList { diablo.data() }[0]);
	ClxDraw(out, { 8, 3 }, ClxSpriteList { hellfire.data() }[0]);
	{
		const MissingArtExpected missing;
		ClxDraw(out, { 16, 3 }, ClxSpriteList { title.data() }[0]);
		ExpectMissingArt("UI sprite ui_art/title@hf frame 0 dir 0", "sprite/ui_art/title@hf/0.0.png", "the pack has no art for this sprite");
	}
	hd::Present(nullptr, pal);

	SDL_Surface *argb = LoadFrame(dump);
	ASSERT_NE(argb, nullptr);
	ExpectColor(At(argb, 2, 2), 120, 60, 60, "Diablo's file draws Diablo's art");
	ExpectColor(At(argb, 18, 2), 60, 120, 60, "Hellfire's file draws Hellfire's art");
	ExpectColor(At(argb, 34, 2), colors[0].r, colors[0].g, colors[0].b, "a Hellfire file without art: missing, never Diablo's art nor its pixels");
	SDL_FreeSurface(argb);
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

TEST(HdTest, TrackingBelongsToTheThreadThatDraws)
{
	// The loading thread draws art into surfaces of its own (the virtual gamepad's potions) while the main thread has a tracked
	// draw open or is presenting; its draws must not be recorded in the main thread's provenance plane
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_threads";
	fs::remove_all(pack);
	fs::create_directories(pack / "palettes");
	{
		const std::array<SDL_Color, 256> colors = Palette();
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	unsetenv("DEVILUTIONX_HD_DUMP");
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	const std::array<SDL_Color, 256> colors = Palette();
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 52, 12, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	hd::SetTarget(pal);
	static std::vector<uint8_t> sprite;
	sprite = Sprite();
	const ClxSprite clx = ClxSpriteList { sprite.data() }[0];
	{
		const hd::PillarScope scope(Surface(pal), { 0, 11 }, 0, 1);
		EXPECT_NE(hd::TrackPlane, nullptr) << "the main thread's draw is tracked";
		// The tracking state is shared (plain globals: thread_local costs a call per access on MinGW), so the other thread sees the main
		// thread's draw open; its own draws neither open nor close one (Begin/End belong to SetTarget's thread), and its pixels lie
		// outside the tracked surface, so nothing of them is recorded
		const size_t planeSize = static_cast<size_t>(pal->pitch) * pal->h;
		const hd::PixelProvenance *mainPlane = hd::TrackPlane;
		const std::vector<hd::PixelProvenance> before(mainPlane, mainPlane + planeSize);

		bool otherThreadLeftItAlone = false;
		bool otherSurfaceDrawn = false;
		std::thread loader([&]() {
			SDL_Surface *own = SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 8, SDL_PIXELFORMAT_INDEX8);
			SDL_FillRect(own, nullptr, 0);
			otherThreadLeftItAlone = hd::TrackPlane == mainPlane;
			ClxDraw(Surface(own), { 1, 5 }, clx);
			otherSurfaceDrawn = static_cast<uint8_t *>(own->pixels)[2 * own->pitch + 2] == Own;
			otherThreadLeftItAlone = otherThreadLeftItAlone && hd::TrackPlane == mainPlane;
			SDL_FreeSurface(own);
		});
		loader.join();
		EXPECT_TRUE(otherThreadLeftItAlone) << "another thread's draw doesn't change what the main thread tracks";
		EXPECT_TRUE(otherSurfaceDrawn) << "and draws into its own surface";
		EXPECT_EQ(hd::TrackPlane, mainPlane) << "the main thread's draw is still tracked afterwards";
		size_t changed = 0;
		for (size_t i = 0; i < planeSize; ++i)
			changed += before[i].image != mainPlane[i].image || before[i].serial != mainPlane[i].serial || before[i].written != mainPlane[i].written ? 1 : 0;
		EXPECT_EQ(changed, 0U) << "and nothing of the other thread's draw is in its plane";
	}
	EXPECT_EQ(hd::TrackPlane, nullptr) << "and ends untracked";
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

/** Adds a tEXt chunk to a PNG file, right after its header chunk. */
void AddPngText(const fs::path &file, const std::string &keyword, const std::string &text)
{
	std::ifstream in(file, std::ios::binary);
	std::string png((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	in.close();
	const std::string body = "tEXt" + keyword + std::string(1, '\0') + text;
	uint32_t crc = 0xFFFFFFFFU;
	for (const char ch : body) {
		crc ^= static_cast<uint8_t>(ch);
		for (int bit = 0; bit < 8; ++bit)
			crc = (crc >> 1) ^ ((crc & 1) != 0 ? 0xEDB88320U : 0);
	}
	crc = ~crc;
	const auto size = static_cast<uint32_t>(body.size() - 4);
	std::string chunk;
	for (int shift = 24; shift >= 0; shift -= 8)
		chunk.push_back(static_cast<char>(size >> shift));
	chunk += body;
	for (int shift = 24; shift >= 0; shift -= 8)
		chunk.push_back(static_cast<char>(crc >> shift));
	png.insert(33, chunk); // the 8 bytes of the signature and the 25 of IHDR
	std::ofstream(file, std::ios::binary) << png;
}

/** An effect layer: the two pictures side by side (laid over, added), ``w`` x ``h`` each, every pixel clear but those of ``set`` (x, y, ARGB). */
void WriteEffect(const fs::path &pack, const std::string &file, int w, int h, const std::string &where, const std::vector<std::array<uint32_t, 3>> &set, std::ofstream &index)
{
	fs::create_directories((pack / file).parent_path());
	SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 2 * w, h, 32, SDL_PIXELFORMAT_ARGB8888);
	SDL_FillRect(s, nullptr, 0);
	for (const auto &px : set)
		static_cast<uint32_t *>(s->pixels)[px[1] * (s->pitch / 4) + px[0]] = px[2];
	IMG_SavePNG(s, (pack / file).string().c_str());
	SDL_FreeSurface(s);
	if (!where.empty()) AddPngText(pack / file, "hdfx", where);
	index << "image " << file << " -\n";
}

constexpr SDL_Color OtherArt = { 60, 120, 60, 255 };

/**
 * A 4x4 sprite at lo pixels x 8..11, y 8..11 with art of one colour and (``withFx``) an effect layer over lo pixels x 6..13, y 4..11, one
 * file pixel per lo pixel: laid over at (6, 4) opaque, (7, 4) half see-through and (9, 9) (on the sprite); added at (8, 4), (10, 10) and
 * (11, 10) (on the sprite), (12, 5). A second sprite with art is there for ``after``, which runs once the first has drawn. The palette has a
 * full-bright entry when ``bright``. Returns the HD frame; ``again`` gets the frame presented after a NewScene.
 */
SDL_Surface *DrawEffectScenario(const std::string &name, bool withFx, bool bright, int width, const std::function<void(SDL_Surface *, ClxSprite)> &after = {}, SDL_Surface **again = nullptr)
{
	const fs::path pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	std::array<SDL_Color, 256> colors = Palette();
	if (bright) colors[255] = { 255, 255, 255, 255 };
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteArt(pack, "sprite/" + name + "/a/0.0.png", FrontArt, index);
		WriteArt(pack, "sprite/" + name + "/b/0.0.png", OtherArt, index);
		if (withFx) {
			WriteEffect(pack, "fx/" + name + "/a/0.0.png", 8, 8, "-2 -4 8 8",
			    { { 0, 0, 0xFF0A141EU }, { 1, 0, 0x80C86400U }, { 3, 5, 0xFF010203U },
			        { 8 + 2, 0, 0xFF323C46U }, { 8 + 4, 6, 0xFF282828U }, { 8 + 5, 6, 0xFFC8C8C8U }, { 8 + 6, 1, 0xFF323C46U } },
			    index);
		}
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	EXPECT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, width, 16, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	hd::NewScene();
	const Surface out(pal);

	static std::vector<uint8_t> a, b;
	a = Sprite();
	b = Sprite();
	hd::RegisterSpriteList(name + "\\A.CL2", 0, ClxSpriteList { a.data() });
	hd::RegisterSpriteList(name + "\\B.CL2", 0, ClxSpriteList { b.data() });
	ClxDraw(out, { 8, 11 }, ClxSpriteList { a.data() }[0]);
	if (after) after(pal, ClxSpriteList { b.data() }[0]);
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	if (again != nullptr) {
		fs::remove_all(dump);
		fs::create_directories(dump);
		hd::NewScene();
		hd::Present(nullptr, pal);
		*again = LoadFrame(dump);
	}
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
	return frame;
}

TEST(HdTest, EffectLayerIsLaidOverAndAddedBeyondTheSprite)
{
	SDL_Surface *again = nullptr;
	SDL_Surface *frame = DrawEffectScenario("fx", true, true, 56, {}, &again);
	ASSERT_NE(frame, nullptr);
	ASSERT_NE(again, nullptr);
	// lo pixel (x, y) is the HD block at (2x, 2y)
	ExpectColor(At(frame, 12, 8), 10, 20, 30, "laid over, opaque, above and left of the sprite");
	ExpectColor(At(frame, 13, 9), 10, 20, 30, "its last pixel");
	ExpectColor(At(frame, 14, 8), 150, 100, 49, "laid over by its alpha");
	ExpectColor(At(frame, 16, 8), 150, 160, 170, "added to the background");
	ExpectColor(At(frame, 24, 10), 150, 160, 170, "added right of the sprite");
	ExpectColor(At(frame, 18, 18), 1, 2, 3, "laid over the sprite's art");
	ExpectColor(At(frame, 20, 20), 160, 100, 100, "added to the sprite's art");
	ExpectColor(At(frame, 22, 20), 255, 255, 255, "added up to white");
	ExpectColor(At(frame, 16, 16), FrontArt.r, FrontArt.g, FrontArt.b, "the art where the layer is clear");
	ExpectColor(At(frame, 18, 8), Background.r, Background.g, Background.b, "the background where the layer is clear");
	// A new scene in which the sprite is not drawn has no layer
	ExpectColor(At(again, 12, 8), Background.r, Background.g, Background.b, "gone with the next scene");
	ExpectColor(At(again, 18, 18), FrontArt.r, FrontArt.g, FrontArt.b, "the art is still there");
	SDL_FreeSurface(frame);
	SDL_FreeSurface(again);
}

TEST(HdTest, WithoutAnEffectLayerNothingChanges)
{
	SDL_Surface *frame = DrawEffectScenario("nofx", false, true, 60);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 12, 8), Background.r, Background.g, Background.b, "no layer above the sprite");
	ExpectColor(At(frame, 18, 18), FrontArt.r, FrontArt.g, FrontArt.b, "the art");
	ExpectColor(At(frame, 20, 20), FrontArt.r, FrontArt.g, FrontArt.b, "the art, unlit");
	SDL_FreeSurface(frame);
}

TEST(HdTest, EffectLayerGivesWayToLaterDraws)
{
	// After the sprite: a draw that doesn't know the HD layer changes lo pixel (6, 4), and a sprite with art covers lo pixels x 8..11, y 4..7
	SDL_Surface *frame = DrawEffectScenario("fxlater", true, true, 64, [](SDL_Surface *s, ClxSprite other) {
		static_cast<uint8_t *>(s->pixels)[4 * s->pitch + 6] = Unique;
		ClxDraw(Surface(s), { 8, 7 }, other);
	});
	ASSERT_NE(frame, nullptr);
	const SDL_Color unique = Palette()[Unique];
	ExpectColor(At(frame, 12, 8), unique.r, unique.g, unique.b, "a pixel drawn later without HD art covers the layer");
	ExpectColor(At(frame, 16, 8), OtherArt.r, OtherArt.g, OtherArt.b, "a sprite drawn later covers the layer");
	ExpectColor(At(frame, 14, 8), 150, 100, 49, "the layer beside them");
	ExpectColor(At(frame, 24, 10), 150, 160, 170, "and further off");
	SDL_FreeSurface(frame);
}

TEST(HdTest, EffectLayerFadesWithThePalette)
{
	// No full-bright entry: the palette's brightest channel is 200, so the layer shows at 200 / 248 (206 / 256)
	SDL_Surface *frame = DrawEffectScenario("fxfade", true, false, 68);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 12, 8), 8, 16, 24, "laid over, faded");
	ExpectColor(At(frame, 16, 8), 140, 148, 156, "added, faded");
	SDL_FreeSurface(frame);
}

TEST(HdTest, EffectLayerWithoutItsPlaceIsIgnored)
{
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_fxbad";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteArt(pack, "sprite/fxbad/a/0.0.png", FrontArt, index);
		WriteEffect(pack, "fx/fxbad/a/0.0.png", 4, 4, "", { { 0, 0, 0xFF0A141EU }, { 1, 1, 0xFF0A141EU } }, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 72, 16, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	hd::NewScene();
	std::vector<uint8_t> a = Sprite();
	hd::RegisterSpriteList("fxbad\\A.CL2", 0, ClxSpriteList { a.data() });
	ClxDraw(Surface(pal), { 8, 11 }, ClxSpriteList { a.data() }[0]);
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 16, 16), FrontArt.r, FrontArt.g, FrontArt.b, "the art, with no layer over it");
	ExpectColor(At(frame, 18, 18), FrontArt.r, FrontArt.g, FrontArt.b, "the art, with no layer over it");
	SDL_FreeSurface(frame);
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

TEST(HdTest, EffectLayerOfAPaletteSwapIsItsOwnWhenThePackHasOne)
{
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_fxswap";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	std::array<SDL_Color, 256> colors = Palette();
	colors[255] = { 255, 255, 255, 255 };
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		// a: a body and its swap, each with an effect layer; b: the same, but the swap has none; c: a body with a layer, drawn without its swap
		for (const char *name : { "a", "b", "c" })
			WriteArt(pack, std::string("sprite/fxswap/") + name + "/0.0.png", FrontArt, index);
		WriteArt(pack, "sprite/fxswap/a@swap/0.0.png", OtherArt, index);
		WriteArt(pack, "sprite/fxswap/b@swap/0.0.png", OtherArt, index);
		const std::vector<std::array<uint32_t, 3>> body = { { 0, 0, 0xFF0A141EU } };
		const std::vector<std::array<uint32_t, 3>> own = { { 0, 0, 0xFF8C1E1EU } };
		WriteEffect(pack, "fx/fxswap/a/0.0.png", 8, 8, "-2 -4 8 8", body, index);
		WriteEffect(pack, "fx/fxswap/a@swap/0.0.png", 8, 8, "-2 -4 8 8", own, index);
		WriteEffect(pack, "fx/fxswap/b/0.0.png", 8, 8, "-2 -4 8 8", body, index);
		WriteEffect(pack, "fx/fxswap/c/0.0.png", 8, 8, "-2 -4 8 8", body, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 64, 16, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	hd::NewScene();
	const Surface out(pal);

	std::array<uint8_t, 256> typeTrn;
	for (int i = 0; i < 256; ++i)
		typeTrn[i] = static_cast<uint8_t>(i);
	typeTrn[Own] = Swapped;
	std::vector<uint8_t> a = Sprite();
	std::vector<uint8_t> b = Sprite();
	std::vector<uint8_t> c = Sprite();
	hd::RegisterSpriteList("FxSwap\\A.CL2", 0, ClxSpriteList { a.data() });
	hd::RegisterSpriteList("FxSwap\\B.CL2", 0, ClxSpriteList { b.data() });
	hd::RegisterSpriteList("FxSwap\\C.CL2", 0, ClxSpriteList { c.data() });
	{
		const hd::NamedRecolour swap("FxSwap\\Swap"); // as InitMonsterTRN applies a type's TRN
		ClxApplyTrans(ClxSpriteList { a.data() }, typeTrn.data());
		ClxApplyTrans(ClxSpriteList { b.data() }, typeTrn.data());
	}
	ClxDraw(out, { 8, 11 }, ClxSpriteList { a.data() }[0]);
	ClxDraw(out, { 24, 11 }, ClxSpriteList { b.data() }[0]);
	ClxDraw(out, { 40, 11 }, ClxSpriteList { c.data() }[0]);
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	ASSERT_NE(frame, nullptr);
	// each layer's first pixel is laid over at lo pixel (x - 2, 4), the HD block at (2x - 4, 8)
	ExpectColor(At(frame, 12, 8), 140, 30, 30, "a swap's own layer replaces the body's");
	ExpectColor(At(frame, 44, 8), 10, 20, 30, "a swap without a layer of its own shows the body's");
	ExpectColor(At(frame, 76, 8), 10, 20, 30, "a body drawn without its swap shows its own layer");
	SDL_FreeSurface(frame);
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

/** A CLX list of one 16x4 sprite of which only the right column is drawn. */
std::vector<uint8_t> ThinSprite()
{
	std::vector<uint8_t> data = { 1, 0, 0, 0, 12, 0, 0, 0, 30, 0, 0, 0, 6, 0, 16, 0, 4, 0 };
	for (int row = 0; row < 4; ++row)
		data.insert(data.end(), { 15, 0xFF, Own });
	return data;
}

/** In a free pack: the thin sprite at lo pixels x 8..23, y 4..7 with art over its whole rectangle, and an (empty) effect layer or none. */
SDL_Surface *DrawReachScenario(const std::string &name, bool withFx, int width)
{
	const fs::path pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteArt(pack, "sprite/" + name + "/a/0.0.png", FrontArt, index);
		if (withFx) WriteEffect(pack, "fx/" + name + "/a/0.0.png", 1, 1, "0 0 1 1", {}, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	EXPECT_TRUE(hd::Enabled());
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, width, 12, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	hd::NewScene();
	static std::vector<uint8_t> thin;
	thin = ThinSprite();
	hd::RegisterSpriteList(name + "\\A.CL2", 0, ClxSpriteList { thin.data() });
	ClxDraw(Surface(pal), { 8, 7 }, ClxSpriteList { thin.data() }[0]);
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
	return frame;
}

TEST(HdTest, ArtWithAnEffectLayerIsDrawnWhole)
{
	SDL_Surface *bound = DrawReachScenario("reach", false, 76);
	SDL_Surface *whole = DrawReachScenario("reachfx", true, 80);
	ASSERT_NE(bound, nullptr);
	ASSERT_NE(whole, nullptr);
	// The sprite's own pixels are at lo x 23; lo x 8 is 15 pixels from them
	ExpectColor(At(bound, 44, 8), FrontArt.r, FrontArt.g, FrontArt.b, "art next to the sprite's pixels");
	ExpectColor(At(bound, 16, 8), Background.r, Background.g, Background.b, "art far from the sprite's pixels is left out");
	ExpectColor(At(whole, 44, 8), FrontArt.r, FrontArt.g, FrontArt.b, "art next to the sprite's pixels, with an effect layer");
	ExpectColor(At(whole, 16, 8), FrontArt.r, FrontArt.g, FrontArt.b, "art far from the sprite's pixels shows with an effect layer");
	SDL_FreeSurface(bound);
	SDL_FreeSurface(whole);
}

constexpr SDL_Color TipArt = { 60, 60, 120, 255 };
constexpr SDL_Color CornerArt = { 120, 120, 60, 255 };

/**
 * Art for the 4x4 sprite that covers more than it: 12 x 14 original pixels starting 4 left of and 8 above the sprite's top-left (24 x 28 at
 * scale 2). Clear but for the sprite's own rectangle (``FrontArt``, its top-left pixel ``CornerArt``), a tip above it (the sprite's second
 * column, all 8 rows above), a foot below it (its third column, 2 rows) and one pixel 4 left of its second row, all ``TipArt``.
 */
void WriteBoxedArt(const fs::path &pack, const std::string &file, const std::string &box, std::ofstream &index)
{
	fs::create_directories((pack / file).parent_path());
	SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 24, 28, 32, SDL_PIXELFORMAT_ARGB8888);
	SDL_FillRect(s, nullptr, 0);
	const auto fill = [s](int x, int y, int w, int h, SDL_Color c) {
		SDL_Rect r = { 2 * x, 2 * y, 2 * w, 2 * h };
		SDL_FillRect(s, &r, SDL_MapRGBA(s->format, c.r, c.g, c.b, 255));
	};
	fill(4, 8, 4, 4, FrontArt);
	fill(4, 8, 1, 1, CornerArt);
	fill(5, 0, 1, 8, TipArt);
	fill(6, 12, 1, 2, TipArt);
	fill(0, 9, 1, 1, TipArt);
	IMG_SavePNG(s, (pack / file).string().c_str());
	SDL_FreeSurface(s);
	if (!box.empty()) AddPngText(pack / file, "hdbox", box);
	index << "image " << file << " palettes/test.pal\n";
}

/**
 * The 4x4 sprite at lo pixels x 8..11, y 8..11 of a surface 16 high, with the boxed art above (its tip at lo x 9, y 0..7; its foot at x 10,
 * y 12..13; its far pixel at (4, 9)), in a pack that is ``free`` or not, drawn into the rows from ``clipTop`` down. ``withFx`` adds the
 * effect layer of DrawEffectScenario; a second sprite with art is there for ``after``, which runs once the first has drawn.
 */
SDL_Surface *DrawBoxScenario(const std::string &name, const std::string &box, int width, bool withFx = false, int clipTop = 0, const std::function<void(SDL_Surface *, ClxSprite)> &after = {}, SDL_Surface **palOut = nullptr)
{
	const fs::path pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	std::array<SDL_Color, 256> colors = Palette();
	colors[255] = { 255, 255, 255, 255 };
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteBoxedArt(pack, "sprite/" + name + "/a/0.0.png", box, index);
		WriteArt(pack, "sprite/" + name + "/b/0.0.png", OtherArt, index);
		if (withFx) WriteEffect(pack, "fx/" + name + "/a/0.0.png", 8, 8, "-2 -4 8 8", { { 0, 0, 0xFF0A141EU }, { 8 + 6, 1, 0xFF323C46U } }, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	EXPECT_TRUE(hd::Enabled());
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, width, 16, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	hd::NewScene();
	static std::vector<uint8_t> a, b;
	a = Sprite();
	b = Sprite();
	hd::RegisterSpriteList(name + "\\A.CL2", 0, ClxSpriteList { a.data() });
	hd::RegisterSpriteList(name + "\\B.CL2", 0, ClxSpriteList { b.data() });
	ClxDraw(Surface(pal).subregionY(clipTop, 16 - clipTop), { 8, 11 - clipTop }, ClxSpriteList { a.data() }[0]);
	if (after) after(pal, ClxSpriteList { b.data() }[0]);
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	if (palOut != nullptr)
		*palOut = pal;
	else
		SDL_FreeSurface(pal);
	fs::remove_all(pack);
	return frame;
}

TEST(HdTest, BoxedArtIsDrawnWholeBeyondTheSprite)
{
	SDL_Surface *pal = nullptr;
	SDL_Surface *frame = DrawBoxScenario("box", "-4 -8 12 14", 84, false, 0, {}, &pal);
	ASSERT_NE(frame, nullptr);
	// lo pixel (x, y) is the HD block at (2x, 2y)
	ExpectColor(At(frame, 16, 16), CornerArt.r, CornerArt.g, CornerArt.b, "the sprite's top-left pixel shows its own part of the picture");
	ExpectColor(At(frame, 18, 16), FrontArt.r, FrontArt.g, FrontArt.b, "the art inside the sprite");
	ExpectColor(At(frame, 23, 23), FrontArt.r, FrontArt.g, FrontArt.b, "the art inside the sprite, its last pixel");
	ExpectColor(At(frame, 18, 14), TipArt.r, TipArt.g, TipArt.b, "the tip right above the sprite");
	ExpectColor(At(frame, 18, 0), TipArt.r, TipArt.g, TipArt.b, "the tip 8 pixels above the sprite");
	ExpectColor(At(frame, 19, 1), TipArt.r, TipArt.g, TipArt.b, "the tip, its last pixel");
	ExpectColor(At(frame, 20, 26), TipArt.r, TipArt.g, TipArt.b, "the foot below the sprite");
	ExpectColor(At(frame, 8, 18), TipArt.r, TipArt.g, TipArt.b, "the pixel left of the sprite");
	ExpectColor(At(frame, 16, 0), Background.r, Background.g, Background.b, "beside the tip, where the picture is clear");
	ExpectColor(At(frame, 20, 14), Background.r, Background.g, Background.b, "above the sprite, where the picture is clear");
	ExpectColor(At(frame, 6, 18), Background.r, Background.g, Background.b, "outside the box");
	ExpectColor(At(frame, 32, 18), Background.r, Background.g, Background.b, "outside the box, right");
	EXPECT_EQ(static_cast<uint8_t *>(pal->pixels)[0 * pal->pitch + 9], ArtIndex(Palette(), TipArt)) << "the extension takes its art's index";
	EXPECT_EQ(static_cast<uint8_t *>(pal->pixels)[0 * pal->pitch + 8], BackgroundIndex) << "the PalSurface beside the tip is as the game drew it";
	SDL_FreeSurface(frame);
	SDL_FreeSurface(pal);
}

TEST(HdTest, BoxedArtGivesWayToLaterDrawsAndToTheSurfacesEdge)
{
	// After the sprite: a draw that doesn't know the HD layer changes lo pixel (9, 6), and a sprite with art covers lo pixels x 8..11, y 0..3
	SDL_Surface *frame = DrawBoxScenario("boxlater", "-4 -8 12 14", 92, false, 0, [](SDL_Surface *s, ClxSprite other) {
		static_cast<uint8_t *>(s->pixels)[6 * s->pitch + 9] = Unique;
		ClxDraw(Surface(s), { 8, 3 }, other);
	});
	ASSERT_NE(frame, nullptr);
	const SDL_Color unique = Palette()[Unique];
	ExpectColor(At(frame, 18, 12), unique.r, unique.g, unique.b, "a pixel drawn later without HD art covers the tip");
	ExpectColor(At(frame, 18, 2), OtherArt.r, OtherArt.g, OtherArt.b, "a sprite drawn later covers the tip");
	ExpectColor(At(frame, 18, 10), TipArt.r, TipArt.g, TipArt.b, "the tip between them");
	SDL_FreeSurface(frame);
	// Drawn into the rows from 4 down: the tip stops at the surface's edge
	SDL_Surface *clipped = DrawBoxScenario("boxclip", "-4 -8 12 14", 96, false, 4);
	ASSERT_NE(clipped, nullptr);
	ExpectColor(At(clipped, 18, 6), Background.r, Background.g, Background.b, "no tip above the surface the sprite is drawn into");
	ExpectColor(At(clipped, 18, 8), TipArt.r, TipArt.g, TipArt.b, "the tip from its first row");
	ExpectColor(At(clipped, 16, 16), CornerArt.r, CornerArt.g, CornerArt.b, "the sprite");
	SDL_FreeSurface(clipped);
}

TEST(HdTest, EffectLayerOfBoxedArtStaysRelativeToTheSprite)
{
	SDL_Surface *frame = DrawBoxScenario("boxfx", "-4 -8 12 14", 100, true);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 12, 8), 10, 20, 30, "laid over at the layer's top-left, 2 left of and 4 above the sprite");
	ExpectColor(At(frame, 24, 10), 150, 160, 170, "added right of the sprite");
	ExpectColor(At(frame, 18, 0), TipArt.r, TipArt.g, TipArt.b, "the tip");
	ExpectColor(At(frame, 16, 16), CornerArt.r, CornerArt.g, CornerArt.b, "the sprite");
	SDL_FreeSurface(frame);
}

TEST(HdTest, ABoxThatCantBeReadIsIgnored)
{
	// The picture is then taken to cover the sprite, as any art without a box: nothing is drawn beyond the sprite's rectangle
	SDL_Surface *frame = DrawBoxScenario("boxbad", "-4 -8 0 14", 104);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 18, 14), Background.r, Background.g, Background.b, "nothing above the sprite");
	ExpectColor(At(frame, 18, 0), Background.r, Background.g, Background.b, "nothing far above the sprite");
	ExpectColor(At(frame, 8, 18), Background.r, Background.g, Background.b, "nothing left of the sprite");
	SDL_FreeSurface(frame);
}

// Shading (hd.hpp, "Shading"): two palette ramps that a light table darkens by different shares, and a recolour
constexpr uint8_t Other = 40;
constexpr uint8_t OwnLit = 50;
constexpr uint8_t OtherLit = 60;
constexpr uint8_t OwnDim = 70;
constexpr uint8_t OtherDim = 80;
constexpr uint8_t Black = 0;

std::array<SDL_Color, 256> ShadingPalette()
{
	std::array<SDL_Color, 256> colors = Palette();
	colors[Black] = { 0, 0, 0, 255 };
	colors[Other] = { 100, 150, 100, 255 };
	colors[OwnLit] = { 100, 25, 25, 255 };  // Own at half light
	colors[OtherLit] = { 25, 37, 25, 255 }; // Other at a quarter
	colors[OwnDim] = { 160, 10, 10, 255 };  // Own and Other 40 darker, as a light table steps a colour down its ramp
	colors[OtherDim] = { 60, 110, 60, 255 };
	return colors;
}

/** A CLX list of one 8x4 sprite: the left half of every row ``Own``, the right half ``Other``. */
std::vector<uint8_t> TwoToneSprite()
{
	std::vector<uint8_t> data = { 1, 0, 0, 0, 12, 0, 0, 0, 54, 0, 0, 0, 6, 0, 8, 0, 4, 0 };
	for (int row = 0; row < 4; ++row)
		data.insert(data.end(), { 0xF8, Own, Own, Own, Own, Other, Other, Other, Other });
	return data;
}

/**
 * Draws the two-tone sprite (lo pixels x 4..11, y 1..4 of a surface 6 high) through ``trn`` (none: ClxDraw), with flat art ``FrontArt`` (or,
 * ``twoTone``, art of Own's colour on its left half and Other's on its right),
 * in a pack with ``extra`` lines; ``lightTable``: ``trn`` is one of the game's light tables (the one of light level ``level``). ``between``
 * runs after the draw, before the frame is presented. Returns the HD frame (scale 2).
 */
SDL_Surface *DrawShadingScenario(const std::string &name, const std::string &extra, const uint8_t *trn, bool lightTable,
    const std::function<void(SDL_Surface *, const Surface &)> &between = {}, int level = 0, bool twoTone = false)
{
	const fs::path pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = ShadingPalette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n"
		      << extra;
		// A monster's art: the game world's (the panels' recoloured art keeps the per-pixel grade)
		fs::create_directories(pack / "sprite/monsters" / name / "two");
		SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 16, 8, 32, SDL_PIXELFORMAT_ARGB8888);
		SDL_FillRect(s, nullptr, SDL_MapRGBA(s->format, FrontArt.r, FrontArt.g, FrontArt.b, 255));
		if (twoTone) { // the art of the sprite's own two colours: Own's on the left half, Other's on the right
			SDL_Rect left = { 0, 0, 8, 8 }, right = { 8, 0, 8, 8 };
			SDL_FillRect(s, &left, SDL_MapRGBA(s->format, colors[Own].r, colors[Own].g, colors[Own].b, 255));
			SDL_FillRect(s, &right, SDL_MapRGBA(s->format, colors[Other].r, colors[Other].g, colors[Other].b, 255));
		}
		IMG_SavePNG(s, (pack / "sprite/monsters" / name / "two/0.0.png").string().c_str());
		SDL_FreeSurface(s);
		index << "image sprite/monsters/" << name << "/two/0.0.png palettes/test.pal\n";
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	EXPECT_TRUE(hd::Enabled());
	static std::vector<uint8_t> tables;
	if (lightTable && level > 0) {
		tables.assign(16 * 256, 0);
		std::copy_n(trn, 256, tables.begin() + level * 256);
		trn = tables.data() + level * 256;
		hd::SetLightTables(tables.data(), tables.size());
	} else {
		hd::SetLightTables(lightTable ? trn : nullptr, lightTable ? 256 : 0);
	}

	// Not the size of any other test's surface (nor of this scenario's other calls), so that the provenance plane starts clean
	static int calls = 0;
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 16 + 4 * calls++, 6, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	const Surface out(pal);
	static std::vector<uint8_t> two;
	two = TwoToneSprite();
	hd::RegisterSpriteList("Monsters\\" + name + "\\Two.CL2", 0, ClxSpriteList { two.data() });
	if (trn != nullptr)
		ClxDrawTRN(out, { 4, 4 }, ClxSpriteList { two.data() }[0], trn);
	else
		ClxDraw(out, { 4, 4 }, ClxSpriteList { two.data() }[0]);
	if (between) between(pal, out);
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	hd::SetLightTables(nullptr, 0);
	fs::remove_all(pack);
	SDL_FreeSurface(pal);
	return frame;
}

std::array<uint8_t, 256> Identity()
{
	std::array<uint8_t, 256> t;
	for (int i = 0; i < 256; ++i)
		t[i] = static_cast<uint8_t>(i);
	return t;
}

TEST(HdTest, ALitSpriteIsShadedAsAWholeNotPixelByPixel)
{
	// The light table darkens Own to half and Other to a quarter: per pixel that would draw the original's two halves into the flat art
	std::array<uint8_t, 256> light = Identity();
	light[Own] = OwnLit;
	light[Other] = OtherLit;
	SDL_Surface *frame = DrawShadingScenario("shadewhole", "", light.data(), true);
	ASSERT_NE(frame, nullptr);
	const SDL_Color left = At(frame, 9, 4), right = At(frame, 22, 4);
	ExpectColor(right, left.r, left.g, left.b, "both halves alike");
	// Both Own (200,50,50) and Other (50,150,100) have luma 300; OwnLit (100,25,25 -> 150) and OtherLit (12,37,25 -> 74)
	// average to luma ratio (150 + 62) / 600 = 0.353 -> FrontArt (120,60,60) dims achromatically and proportionally.
	EXPECT_EQ(left.g, left.b) << "achromatic luma grade keeps equal channels equal";
	EXPECT_GT(left.r, 0);
	EXPECT_LT(left.r, FrontArt.r);
	EXPECT_NEAR(left.r, left.g * 2, 2) << "achromatic luma grade preserves FrontArt R:G ratio (2:1)";
	SDL_FreeSurface(frame);
}

TEST(HdTest, DimLightTakesTheSameBrightnessOffEveryColour)
{
	// A light table that steps both colours 40 down: the art loses 40 too (a ratio would take less off its dark channels, 0.73 x 60 = 44)
	std::array<uint8_t, 256> dim = Identity();
	dim[Own] = OwnDim;
	dim[Other] = OtherDim;
	// ArtMatch: the line's offset is solved on the art, which keeps the share of its brightness the light left the 1997 colours (here 30
	// off the art's channels: the art is darker than its reference colours, so the same 40 would take a larger share)
	SDL_Surface *frame = DrawShadingScenario("shadedim", "", dim.data(), true);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 9, 4), FrontArt.r - 30, FrontArt.g - 30, FrontArt.b - 30, "the 1997 share, on the art");
	ExpectColor(At(frame, 22, 4), FrontArt.r - 30, FrontArt.g - 30, FrontArt.b - 30, "the 1997 share, on the art, both halves alike");
	SDL_FreeSurface(frame);
}

TEST(HdTest, ASpriteLitToBlackIsBlack)
{
	// A factor of 0 used to mean "add the offset": art lit to black kept most of its colour (monsters showing in the dark)
	std::array<uint8_t, 256> dark {};
	SDL_Surface *frame = DrawShadingScenario("shadeblack", "", dark.data(), true);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 9, 4), 0, 0, 0, "lit to black");
	ExpectColor(At(frame, 22, 4), 0, 0, 0, "lit to black");
	SDL_FreeSurface(frame);
}

TEST(HdTest, AMonsterInDimLightKeepsAMinimumBrightnessWhenThePackAsks)
{
	// "minbright a 0.25": no channel of a monster's art is darker than a quarter of its own, so art lit to black keeps a quarter of its colour
	std::array<uint8_t, 256> dark {};
	SDL_Surface *frame = DrawShadingScenario("minbright", "minbright a 0.25\n", dark.data(), true);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 9, 4), FrontArt.r / 4, FrontArt.g / 4, FrontArt.b / 4, "a quarter of the art");
	ExpectColor(At(frame, 22, 4), FrontArt.r / 4, FrontArt.g / 4, FrontArt.b / 4, "a quarter of the art, both halves alike");
	SDL_FreeSurface(frame);

	// Art that the light leaves brighter than that is as it was
	std::array<uint8_t, 256> dim = Identity();
	dim[Own] = OwnDim;
	dim[Other] = OtherDim;
	frame = DrawShadingScenario("minbrightdim", "minbright a 0.25\n", dim.data(), true);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 9, 4), FrontArt.r - 30, FrontArt.g - 30, FrontArt.b - 30, "the 1997 share of the light (ArtMatch), above the minimum");
	SDL_FreeSurface(frame);
}

TEST(HdTest, TheMinimumBrightnessFadesOutAtTheEdgeOfTheLight)
{
	// Full up to light level 4, half at 5, nothing from 6 on (from there the fall-off follows 1997's light tables)
	std::array<uint8_t, 256> dark {};
	SDL_Surface *frame = DrawShadingScenario("minbrighthalf", "minbright a 0.25\n", dark.data(), true, {}, 5);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 9, 4), 15, 8, 8, "half of the minimum at level 5 (0.25 x 128/255 of the art)");
	SDL_FreeSurface(frame);
	frame = DrawShadingScenario("minbrightedge", "minbright a 0.25\n", dark.data(), true, {}, 6);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 9, 4), 0, 0, 0, "black from level 6");
	SDL_FreeSurface(frame);
	frame = DrawShadingScenario("minbrightedge15", "minbright a 0.25\n", dark.data(), true, {}, 15);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 9, 4), 0, 0, 0, "black at level 15");
	SDL_FreeSurface(frame);
}

TEST(HdTest, TheMinimumBrightnessLeavesARecolouredMonsterAlone)
{
	// A TRN that isn't a light table (Infravision, Stone Curse, a unique's colours) is a recolour, not dim light: the minimum doesn't apply
	std::array<uint8_t, 256> recolour {};
	SDL_Surface *plain = DrawShadingScenario("minbrightrecolourplain", "", recolour.data(), false);
	ASSERT_NE(plain, nullptr);
	const SDL_Color left = At(plain, 9, 4);
	const SDL_Color right = At(plain, 22, 4);
	SDL_FreeSurface(plain);
	SDL_Surface *frame = DrawShadingScenario("minbrightrecolour", "minbright a 0.25\n", recolour.data(), false);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 9, 4), left.r, left.g, left.b, "as without the minimum");
	ExpectColor(At(frame, 22, 4), right.r, right.g, right.b, "as without the minimum, both halves alike");
	SDL_FreeSurface(frame);
}

TEST(HdTest, ARuntimeRecolourFollowsTheArtsOwnColours)
{
	// A TRN applied as the sprite draws (Stone Curse, Infravision, a font's colour) that isn't a light table: one chromatic grade, fitted on
	// the art's own indices through the TRN (as many pairs as the art has pixels of each), not on every entry the TRN changes. Art of Own's
	// colour on the left half and Other's on the right, the TRN drawing them as OwnLit and OtherLit (and the rest of the palette as Swapped,
	// which the art doesn't use): the line through the art's two pairs draws each half as the TRN draws its colour
	const std::array<SDL_Color, 256> colors = ShadingPalette();
	std::array<uint8_t, 256> recolour;
	recolour.fill(Swapped);
	recolour[0] = 0;
	recolour[Own] = OwnLit;
	recolour[Other] = OtherLit;
	SDL_Surface *frame = DrawShadingScenario("shaderecolour", "", recolour.data(), false, {}, 0, true);
	ASSERT_NE(frame, nullptr);
	const auto near = [](SDL_Color got, SDL_Color want, const char *what) { // (within the line's rounding)
		EXPECT_NEAR(got.r, want.r, 1) << what;
		EXPECT_NEAR(got.g, want.g, 1) << what;
		EXPECT_NEAR(got.b, want.b, 1) << what;
	};
	near(At(frame, 9, 4), colors[OwnLit], "Own's art: as OwnLit");
	near(At(frame, 22, 4), colors[OtherLit], "Other's art: as OtherLit");
	SDL_FreeSurface(frame);
}

TEST(HdTest, RetiredFlagLinesInHdTxtAreIgnored)
{
	// "shading pixel" (the old per-pixel grade) and "silhouette free" (free silhouettes are the only way now): packs made before may still
	// have them, and draw as without them
	std::array<uint8_t, 256> light = Identity();
	light[Own] = OwnLit;
	light[Other] = OtherLit;
	SDL_Surface *plain = DrawShadingScenario("shadeplain", "", light.data(), true);
	SDL_Surface *old = DrawShadingScenario("shadeold", "shading pixel\nsilhouette free\n", light.data(), true);
	ASSERT_NE(plain, nullptr);
	ASSERT_NE(old, nullptr);
	for (const int x : { 9, 22 }) {
		const SDL_Color want = At(plain, x, 4);
		ExpectColor(At(old, x, 4), want.r, want.g, want.b, "as without the lines");
	}
	const SDL_Color left = At(old, 9, 4);
	ExpectColor(At(old, 22, 4), left.r, left.g, left.b, "graded as a whole, not pixel by pixel");
	SDL_FreeSurface(plain);
	SDL_FreeSurface(old);
}

TEST(HdTest, ColoursTheLevelAnimatesAreGradedOnTheirOwn)
{
	// Hell's light tables light its blood walls apart from the ramps and rotate them (colour cycling): art of Own's colour (index 10, its art
	// index) is drawn as OwnLit, art of Other's as itself. Without the cycled colours both halves take one grade that fits neither; with them
	// Other keeps its art and Own alone follows the animation, pixel by pixel
	const std::array<SDL_Color, 256> colors = ShadingPalette();
	std::array<uint8_t, 256> light = Identity();
	light[Own] = OwnLit;
	SDL_Surface *whole = DrawShadingScenario("cyclednone", "", light.data(), true, {}, 0, true);
	ASSERT_NE(whole, nullptr);
	const SDL_Color skewed = At(whole, 22, 4);
	EXPECT_FALSE(skewed.r == colors[Other].r && skewed.g == colors[Other].g && skewed.b == colors[Other].b) << "the animated half pulls the other off";
	SDL_FreeSurface(whole);

	hd::SetCycledColors(1, 31);
	SDL_Surface *frame = DrawShadingScenario("cycled", "", light.data(), true, {}, 0, true);
	hd::SetCycledColors(1, 0);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 22, 4), colors[Other].r, colors[Other].g, colors[Other].b, "Other: lit by nothing, as it is");
	ExpectColor(At(frame, 9, 4), colors[Own].r / 2, colors[Own].g / 2, colors[Own].b / 2, "Own: times OwnLit / Own (a half), per pixel");
	SDL_FreeSurface(frame);
}

TEST(HdTest, TheViewForgetsArtDrawnInEarlierFrames)
{
	// The game fills what it doesn't draw (unlit tiles) without the layer seeing it; a pixel that keeps its index must not keep its art
	SDL_Surface *frame = DrawShadingScenario("shadeforget", "", nullptr, false, [](SDL_Surface *, const Surface &out) { hd::ForgetView(out); });
	ASSERT_NE(frame, nullptr);
	const SDL_Color own = ShadingPalette()[ArtIndex(ShadingPalette(), FrontArt)];
	ExpectColor(At(frame, 9, 4), own.r, own.g, own.b, "the pixel's own colour, no art");
	SDL_FreeSurface(frame);
}

TEST(HdTest, DroppedItemsDrawTheArtOfTheirOwnItemGraphic)
{
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_items";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteArt(pack, "sprite/items/swrdflip/0.0.png", { 120, 60, 60 }, index);      // what every sword's drop shares
		WriteArt(pack, "sprite/items/swrdflip@c057/0.0.png", { 60, 120, 60 }, index); // the Bastard Sword's own
		WriteArt(pack, "sprite/items/axe@c144/0.0.png", { 60, 60, 120 }, index);      // an item graphic's own, no shared art
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 48, 8, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 0);
	hd::SetTarget(pal);
	const Surface out(pal);

	std::vector<uint8_t> sword = Sprite();
	std::vector<uint8_t> axe = Sprite();
	hd::RegisterSpriteList("Items\\Swrdflip.CEL", 0, ClxSpriteList { sword.data() });
	hd::RegisterSpriteList("Items\\Axe.CEL", 0, ClxSpriteList { axe.data() });
	ClxDraw(out, { 0, 3 }, ClxSpriteList { sword.data() }[0]); // no item named: the shared art
	{
		const hd::ItemGraphic bastardSword(57);
		ClxDraw(out, { 8, 3 }, ClxSpriteList { sword.data() }[0]);
	}
	{
		const hd::ItemGraphic shortSword(64); // no art of its own: the shared art
		ClxDraw(out, { 16, 3 }, ClxSpriteList { sword.data() }[0]);
	}
	{
		const hd::ItemGraphic axeGraphic(144);
		ClxDraw(out, { 24, 3 }, ClxSpriteList { axe.data() }[0]);
	}
	{
		const hd::ItemGraphic battleAxe(101); // neither: the art is missing, which stops the game
		const MissingArtExpected missing;
		ClxDraw(out, { 32, 3 }, ClxSpriteList { axe.data() }[0]);
		ExpectMissingArt("sprite items/axe frame 0 dir 0", "sprite/items/axe/0.0.png", "file not found");
	}
	ClxDraw(out, { 40, 3 }, ClxSpriteList { sword.data() }[0]); // the item's scope has ended
	hd::Present(nullptr, pal);

	SDL_Surface *argb = LoadFrame(dump);
	ASSERT_NE(argb, nullptr);
	ExpectColor(At(argb, 2, 2), 120, 60, 60, "a sword drawn without an item graphic");
	ExpectColor(At(argb, 18, 2), 60, 120, 60, "the Bastard Sword: its own art");
	ExpectColor(At(argb, 34, 2), 120, 60, 60, "the Short Sword: the art swords share");
	ExpectColor(At(argb, 50, 2), 60, 60, 120, "an axe graphic with art of its own");
	ExpectColor(At(argb, 66, 2), Background.r, Background.g, Background.b, "an axe graphic without: never the original pixels");
	ExpectColor(At(argb, 82, 2), 120, 60, 60, "after the item's draw");
	SDL_FreeSurface(argb);
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

TEST(HdTest, AUniqueItemCanHaveArtOfItsOwn)
{
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_unique_items";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteArt(pack, "sprite/items/uniqflip@c057/0.0.png", { 60, 120, 60 }, index);                          // the Bastard Sword's
		WriteArt(pack, "sprite/items/uniqflip@c057~the-butcher-s-cleaver/0.0.png", { 60, 60, 120 }, index);    // one unique's with that picture
		WriteArt(pack, "sprite/data/inv/objcurs@c057~the-butcher-s-cleaver/0.0.png", { 120, 120, 60 }, index); // the same unique's inventory picture
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 64, 8, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 0);
	hd::SetTarget(pal);
	const Surface out(pal);

	std::vector<uint8_t> sword = Sprite();
	std::vector<uint8_t> picture = Sprite();
	hd::RegisterSpriteList("Items\\Uniqflip.CEL", 0, ClxSpriteList { sword.data() });
	hd::RegisterSpriteList("Data\\Inv\\Objcurs.CEL", 0, ClxSpriteList { picture.data() });
	const std::string_view cleaver = "The Butcher's Cleaver";
	{
		const hd::ItemGraphic scope(57, true, 5, cleaver); // the unique on the floor
		ClxDraw(out, { 0, 3 }, ClxSpriteList { sword.data() }[0]);
	}
	{
		const hd::ItemGraphic scope(57, true, 6, "A Unique Without Art"); // another unique with that picture: the picture's art
		ClxDraw(out, { 8, 3 }, ClxSpriteList { sword.data() }[0]);
	}
	{
		const hd::ItemGraphic scope(57, true, -1, {}); // a plain item: the picture's art
		ClxDraw(out, { 16, 3 }, ClxSpriteList { sword.data() }[0]);
	}
	{
		const hd::ItemGraphic scope(58, true, 5, cleaver); // the table entry changed under the same index: no art at all, which stops the game
		const MissingArtExpected missing;
		ClxDraw(out, { 24, 3 }, ClxSpriteList { sword.data() }[0]);
		ExpectMissingArt("sprite items/uniqflip frame 0 dir 0", "sprite/items/uniqflip/0.0.png", "file not found");
	}
	{
		const hd::ItemGraphic scope(57, false, 5, cleaver); // the unique's inventory picture
		ClxDraw(out, { 32, 3 }, ClxSpriteList { picture.data() }[0]);
	}
	{
		const hd::ItemGraphic scope(57, false, -1, {}); // a plain item's: no art for the picture here, which stops the game
		const MissingArtExpected missing;
		ClxDraw(out, { 40, 3 }, ClxSpriteList { picture.data() }[0]);
		ExpectMissingArt("UI sprite data/inv/objcurs frame 0 dir 0", "sprite/data/inv/objcurs/0.0.png", "file not found");
	}
	{
		const hd::ItemGraphic scope(57, true, 5, cleaver); // drawn again: what was looked up before
		ClxDraw(out, { 48, 3 }, ClxSpriteList { sword.data() }[0]);
	}
	hd::Present(nullptr, pal);

	SDL_Surface *argb = LoadFrame(dump);
	ASSERT_NE(argb, nullptr);
	ExpectColor(At(argb, 2, 2), 60, 60, 120, "the unique on the floor: its own art");
	ExpectColor(At(argb, 18, 2), 60, 120, 60, "another unique: its picture's art");
	ExpectColor(At(argb, 34, 2), 60, 120, 60, "a plain item: its picture's art");
	ExpectColor(At(argb, 50, 2), Background.r, Background.g, Background.b, "another picture: never the original pixels");
	ExpectColor(At(argb, 66, 2), 120, 120, 60, "the unique in the inventory: its own art");
	ExpectColor(At(argb, 82, 2), Background.r, Background.g, Background.b, "a plain item in the inventory: never the original pixels");
	ExpectColor(At(argb, 98, 2), 60, 60, 120, "the unique again");
	SDL_FreeSurface(argb);
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

/** An owned copy of a CLX list, as the game loads them: freeing it tells the HD layer (ClxFreeHook). */
OwnedClxSpriteList Owned(const std::vector<uint8_t> &data)
{
	std::unique_ptr<uint8_t[]> copy { new uint8_t[data.size()] };
	std::copy(data.begin(), data.end(), copy.get());
	return OwnedClxSpriteList { std::move(copy) };
}

/** The pixels of the dumped HD frame ``name``. */
std::vector<uint32_t> DumpedFrame(const fs::path &dump, const std::string &name)
{
	SDL_Surface *loaded = ReadPng((dump / ("hd-" + name + ".png")).string().c_str());
	if (loaded == nullptr) return {};
	SDL_Surface *argb = SDL_ConvertSurfaceFormat(loaded, SDL_PIXELFORMAT_ARGB8888, 0);
	SDL_FreeSurface(loaded);
	std::vector<uint32_t> pixels;
	for (int y = 0; y < argb->h; ++y) {
		const auto *row = reinterpret_cast<const uint32_t *>(static_cast<const uint8_t *>(argb->pixels) + static_cast<size_t>(y) * argb->pitch);
		pixels.insert(pixels.end(), row, row + argb->w);
	}
	SDL_FreeSurface(argb);
	return pixels;
}

/** A pack of one sprite's art (``file``: 8 x 8 of 64 colours, so that a frame drawn from it shows whether every pixel came back the same). */
struct MemoryPack {
	fs::path pack;
	fs::path dump;
	SDL_Surface *pal = nullptr;

	MemoryPack(const std::string &name, const std::string &file, const char *budgetMb = nullptr)
	{
		pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
		dump = pack / "dump";
		fs::remove_all(pack);
		fs::create_directories(dump);
		fs::create_directories(pack / "palettes");
		const std::array<SDL_Color, 256> colors = Palette();
		{
			std::ofstream palFile(pack / "palettes/test.pal", std::ios::binary);
			for (const SDL_Color &c : colors)
				palFile << c.r << c.g << c.b;
			std::ofstream index(pack / "hd.txt");
			index << "scale 2\n";
			fs::create_directories((pack / file).parent_path());
			SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 32, SDL_PIXELFORMAT_ARGB8888);
			for (int y = 0; y < 8; ++y)
				for (int x = 0; x < 8; ++x)
					static_cast<uint32_t *>(s->pixels)[y * (s->pitch / 4) + x] = SDL_MapRGBA(s->format, 40 + 20 * x, 40 + 20 * y, 90, 255);
			IMG_SavePNG(s, (pack / file).string().c_str());
			SDL_FreeSurface(s);
			index << "image " << file << " palettes/test.pal\n";
		}
		setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
		setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
		setenv("DEVILUTIONX_HD_DUMP_EVERY", "0", 1);
		setenv("DEVILUTIONX_HD_COLLECT_EVERY", "1", 1); // let go of as soon as due, as the frame counts below expect
		if (budgetMb != nullptr)
			setenv("DEVILUTIONX_HD_MEMORY_MB", budgetMb, 1);
		else
			unsetenv("DEVILUTIONX_HD_MEMORY_MB");
		hd::Init();
		pal = SDL_CreateRGBSurfaceWithFormat(0, 16, 8, 8, SDL_PIXELFORMAT_INDEX8);
		SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
		SDL_FillRect(pal, nullptr, 0);
		hd::SetTarget(pal);
	}

	~MemoryPack()
	{
		unsetenv("DEVILUTIONX_HD_MEMORY_MB");
		SDL_FreeSurface(pal);
		fs::remove_all(pack);
	}

	/** Frames of the game view drawn anew with nothing in it (the hero's gone elsewhere), ``n`` times. */
	void EmptyFrames(int n) const
	{
		for (int i = 0; i < n; ++i) {
			hd::ForgetView(Surface(pal));
			hd::Present(nullptr, pal);
		}
	}

	/** A frame of the game view showing ``sprites`` side by side, dumped as ``name``. */
	std::vector<uint32_t> Frame(const std::string &name, const std::vector<ClxSprite> &sprites) const
	{
		const Surface out(pal);
		hd::ForgetView(out);
		for (size_t i = 0; i < sprites.size(); ++i)
			ClxDraw(out, { static_cast<int>(i) * 8, 3 }, sprites[i]);
		hd::RequestDump(name);
		hd::Present(nullptr, pal);
		return DumpedFrame(dump, name);
	}
};

TEST(HdTest, ArtIsLetGoOfWhenTheGameFreesItsSpritesAndDrawsTheSameWhenLoadedAgain)
{
	const MemoryPack pack("unload", "sprite/unload/a/0.0.png");
	ASSERT_TRUE(hd::Enabled());
	const hd::MemoryUse before = hd::Memory();

	// Two heroes in the same gear: two copies of one file, one image
	std::optional<OwnedClxSpriteList> first = Owned(Sprite());
	std::optional<OwnedClxSpriteList> second = Owned(Sprite());
	hd::RegisterSpriteList("Unload\\A.CL2", 0, *first);
	hd::RegisterSpriteList("Unload\\A.CL2", 0, *second);
	EXPECT_FALSE(hd::Loaded("sprite/unload/a/0.0.png")) << "loaded when first drawn";
	const std::vector<uint32_t> drawn = pack.Frame("drawn", { (*first)[0], (*second)[0] });
	ASSERT_FALSE(drawn.empty());
	EXPECT_TRUE(hd::Loaded("sprite/unload/a/0.0.png"));
	EXPECT_EQ(hd::Memory().loads, before.loads + 1);

	first.reset(); // one hero changes gear: the other still draws the image
	pack.EmptyFrames(20);
	EXPECT_TRUE(hd::Loaded("sprite/unload/a/0.0.png"));

	second.reset(); // nothing draws it any more
	pack.EmptyFrames(20);
	EXPECT_FALSE(hd::Loaded("sprite/unload/a/0.0.png"));

	// Loaded again (perhaps at the same address), it draws exactly as before
	const OwnedClxSpriteList again = Owned(Sprite());
	hd::RegisterSpriteList("Unload\\A.CL2", 0, again);
	const std::vector<uint32_t> redrawn = pack.Frame("redrawn", { again[0], again[0] });
	EXPECT_TRUE(hd::Loaded("sprite/unload/a/0.0.png"));
	EXPECT_EQ(hd::Memory().loads, before.loads + 2);
	EXPECT_TRUE(redrawn == drawn);
}

TEST(HdTest, ArtStaysWhileTheSameSpritesAreLoadedAgainRightAway)
{
	const MemoryPack pack("unload_grace", "sprite/unloadgrace/a/0.0.png");
	const hd::MemoryUse before = hd::Memory();
	std::optional<OwnedClxSpriteList> sprites = Owned(Sprite());
	hd::RegisterSpriteList("UnloadGrace\\A.CL2", 0, *sprites);
	const std::vector<uint32_t> drawn = pack.Frame("drawn", { (*sprites)[0] });
	// A level change: the hero's graphics are freed, the loading screen shows for a while, and the same ones are loaded for the new level
	sprites.reset();
	for (int i = 0; i < 100; ++i)
		hd::Present(nullptr, pack.pal);
	sprites = Owned(Sprite());
	hd::RegisterSpriteList("UnloadGrace\\A.CL2", 0, *sprites);
	const std::vector<uint32_t> redrawn = pack.Frame("redrawn", { (*sprites)[0] });
	pack.EmptyFrames(1);
	EXPECT_EQ(hd::Memory().loads, before.loads + 1) << "drawn from the image it had";
	EXPECT_TRUE(hd::Loaded("sprite/unloadgrace/a/0.0.png"));
	EXPECT_TRUE(redrawn == drawn);
}

TEST(HdTest, TheBudgetLetsGoOfIdleArtThatIsLoadedAgainWhenDrawn)
{
	const MemoryPack pack("unload_budget", "sprite/unloadbudget/a/0.0.png", "0.0001"); // about 100 bytes: less than the image
	const hd::MemoryUse before = hd::Memory();
	const OwnedClxSpriteList sprites = Owned(Sprite());
	hd::RegisterSpriteList("UnloadBudget\\A.CL2", 0, sprites);
	const std::vector<uint32_t> drawn = pack.Frame("drawn", { sprites[0] });
	EXPECT_EQ(hd::Memory().loads, before.loads + 1);
	pack.EmptyFrames(100); // not idle for long enough
	const std::vector<uint32_t> soon = pack.Frame("soon", { sprites[0] });
	EXPECT_EQ(hd::Memory().loads, before.loads + 1) << "still loaded";
	pack.EmptyFrames(700); // idle, and the budget is exceeded: let go of, though its sprite is still registered
	EXPECT_FALSE(hd::Loaded("sprite/unloadbudget/a/0.0.png"));
	const std::vector<uint32_t> redrawn = pack.Frame("redrawn", { sprites[0] });
	EXPECT_EQ(hd::Memory().loads, before.loads + 2) << "loaded again";
	EXPECT_TRUE(soon == drawn);
	EXPECT_TRUE(redrawn == drawn);
}

/**
 * Draws art 16 pixels wide and ``rows`` high (at scale 4 over a 4 x 4 sprite: one art pixel per HD pixel across, rows sampled down to 16),
 * every pixel opaque and of a colour of its own but the last, which is fully transparent with a colour of its own, through no palette (as
 * it is). Returns the HD frame's 16 x 16 block, what it should show, and how the art was kept (``indexed``).
 */
void DrawManyColours(const std::string &name, int rows, std::vector<uint32_t> &shown, std::vector<uint32_t> &expected, bool &indexed)
{
	const fs::path pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::string file = "sprite/" + name + "/a/0.0.png";
	std::vector<uint32_t> art(static_cast<size_t>(16) * rows);
	for (size_t i = 0; i < art.size(); ++i)
		art[i] = 0xFF000000U | static_cast<uint32_t>((i * 37) & 0xFF) << 16 | static_cast<uint32_t>(i & 0xFF) << 8 | static_cast<uint32_t>(i >> 8);
	art.back() = 0x0012AB34U; // transparent: its colour is never seen
	{
		std::ofstream index(pack / "hd.txt");
		index << "scale 4\nimage " << file << " -\n";
		fs::create_directories((pack / file).parent_path());
		SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 16, rows, 32, SDL_PIXELFORMAT_ARGB8888);
		for (int y = 0; y < rows; ++y)
			std::copy_n(&art[static_cast<size_t>(y) * 16], 16, reinterpret_cast<uint32_t *>(static_cast<uint8_t *>(s->pixels) + static_cast<size_t>(y) * s->pitch));
		IMG_SavePNG(s, (pack / file).string().c_str());
		SDL_FreeSurface(s);
	}
	expected.clear();
	for (int y = 0; y < 16; ++y)
		for (int x = 0; x < 16; ++x) {
			const uint32_t c = art[static_cast<size_t>(y * rows / 16) * 16 + x];
			expected.push_back((c >> 24) == 0 ? 0xFF646464U : c); // a transparent pixel shows what was behind the sprite (free silhouettes)
		}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "0", 1);
	hd::Init();
	const std::array<SDL_Color, 256> colors = Palette();
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 0);
	hd::SetTarget(pal);
	const Surface out(pal);
	hd::ForgetView(out);
	const OwnedClxSpriteList sprite = Owned(Sprite());
	hd::RegisterSpriteList(name + "\\A.CL2", 0, sprite);
	ClxDraw(out, { 0, 3 }, sprite[0]);
	hd::RequestDump("many");
	hd::Present(nullptr, pal);
	indexed = hd::Memory(file).indexed != 0;
	const std::vector<uint32_t> frame = DumpedFrame(dump, "many"); // 32 x 32
	shown.clear();
	for (int y = 0; y < 16 && !frame.empty(); ++y)
		shown.insert(shown.end(), &frame[static_cast<size_t>(y) * 32], &frame[static_cast<size_t>(y) * 32] + 16);
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

TEST(HdTest, ArtOf256ColoursIsKeptAs8BitAndDrawsExactly)
{
	std::vector<uint32_t> shown, expected;
	bool indexed = false;
	DrawManyColours("colours256", 16, shown, expected, indexed); // 255 opaque colours and a transparent one
	EXPECT_TRUE(indexed);
	EXPECT_TRUE(shown == expected);
}

TEST(HdTest, ArtOfMoreColoursIsKeptInFullColourAndDrawsExactly)
{
	std::vector<uint32_t> shown, expected;
	bool indexed = true;
	DrawManyColours("colours272", 17, shown, expected, indexed); // 271 opaque colours and a transparent one
	EXPECT_FALSE(indexed);
	EXPECT_TRUE(shown == expected);
}

/** One picture, 8 x 8 of one colour, that hd.txt doesn't list (held art is found through its folder's render.json). */
void WritePicture(const fs::path &file, SDL_Color c)
{
	fs::create_directories(file.parent_path());
	SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 32, SDL_PIXELFORMAT_ARGB8888);
	SDL_FillRect(s, nullptr, SDL_MapRGBA(s->format, c.r, c.g, c.b, 255));
	IMG_SavePNG(s, file.string().c_str());
	SDL_FreeSurface(s);
}

/** A held folder's render.json as the renderer writes it: what it has (``sprites``: path -> frames, every direction) and much else. */
void WriteHeldJson(const fs::path &folder, const std::vector<std::pair<std::string, int>> &sprites)
{
	fs::create_directories(folder);
	std::ofstream json(folder / "render.json");
	json << "{\n \"key\": \"" << folder.filename().string() << "\",\n \"names\": [\"A \\\"name\\\", quoted\"],\n \"set\": \"s\",\n"
	     << " \"per_kit\": {\"plrgfx/warrior/wls\": {\"seat\": {\"docs\": {\"wlsas\": {\"dirs\": [9], \"frames\": -1, \"roll_deg\": [45.0, -1.5e1]}}}, \"on\": true, \"off\": null}},\n"
	     << " \"sprites\": {";
	for (size_t i = 0; i < sprites.size(); ++i)
		json << (i > 0 ? "," : "") << "\n  \"" << sprites[i].first << "\": {\"dirs\": [0, 1, 2, 3, 4, 5, 6, 7], \"frames\": " << sprites[i].second << "}";
	json << "\n },\n \"rendered\": \"2026-11-21T00:00:00-07:00\"\n}\n";
}

/** A layer of a composed hero frame: w x h HD pixels, clear but for the rectangles ``fills`` (x, y, w, h in HD pixels, colour). */
void WriteLayer(const fs::path &file, int w, int h, const std::vector<std::pair<SDL_Rect, SDL_Color>> &fills, const std::string &box = {}, const std::string &order = {})
{
	fs::create_directories(file.parent_path());
	SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
	SDL_FillRect(s, nullptr, 0);
	for (const auto &[rect, c] : fills)
		SDL_FillRect(s, &rect, SDL_MapRGBA(s->format, c.r, c.g, c.b, c.a));
	IMG_SavePNG(s, file.string().c_str());
	SDL_FreeSurface(s);
	if (!box.empty()) AddPngText(file, "hdbox", box);
	if (!order.empty()) AddPngText(file, "hdlayer", order);
}

constexpr SDL_Color BodyArt = { 120, 60, 60, 255 };
constexpr SDL_Color GenericSword = { 60, 120, 60, 255 };
constexpr SDL_Color BastardSword = { 200, 200, 60, 255 };
constexpr SDL_Color DoombringerArt = { 200, 60, 200, 255 };
constexpr SDL_Color GenericShield = { 60, 60, 120, 255 };
constexpr SDL_Color KiteShield = { 30, 140, 140, 255 };

/** A pack of one hero frame (an animation ``anim`` of the sword and shield set, 4x4 at scale 2) as a body, with layers ("layers layers"). */
fs::path LayerPack(const std::string &name, const std::string &anim)
{
	const fs::path pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
	fs::remove_all(pack);
	fs::create_directories(pack / "dump");
	fs::create_directories(pack / "palettes");
	{
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : Palette())
			pal << c.r << c.g << c.b;
	}
	std::ofstream index(pack / "hd.txt");
	index << "scale 2\nlayers layers\n";
	WriteArt(pack, "sprite/plrgfx/warrior/wld/wld" + anim + "/0.0.png", BodyArt, index); // the body: what the set's art is with layers
	// (each test its own animation: the images of a file once loaded stay known by its name across packs)
	return pack;
}

/** Draws the heroes ``scopes`` names (each its own copy of the frame), one every 12 original pixels from x 4, and returns the HD frame. */
SDL_Surface *DrawLayeredHeroes(const fs::path &pack, const std::string &anim, const std::vector<std::function<std::optional<hd::HeldItem>(const void *)>> &scopes, std::vector<std::vector<uint8_t>> &heroes)
{
	unsetenv("DEVILUTIONX_HD_LAYERS");
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", (pack / "dump").string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	EXPECT_TRUE(hd::Enabled());
	const std::array<SDL_Color, 256> colors = Palette();
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 12 * static_cast<int>(scopes.size()) + 4, 8, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 0);
	hd::SetTarget(pal);
	hd::NewScene();
	const Surface out(pal);
	heroes.assign(scopes.size(), Sprite());
	for (std::vector<uint8_t> &hero : heroes)
		hd::RegisterSpriteList("PlrGFX\\Warrior\\WLD\\WLD" + anim + ".CL2", 0, ClxSpriteList { hero.data() });
	for (size_t i = 0; i < scopes.size(); ++i) {
		const std::optional<hd::HeldItem> held = scopes[i](heroes[i].data());
		ClxDraw(out, { 4 + 12 * static_cast<int>(i), 5 }, ClxSpriteList { heroes[i].data() }[0]);
	}
	hd::Present(nullptr, pal);
	SDL_FreeSurface(pal);
	return LoadFrame(pack / "dump");
}

TEST(HdTest, HeroesDrawTheirBodyWithALayerForEachItemTheyHold)
{
	const fs::path pack = LayerPack("layers", "as");
	const std::string frame = "/plrgfx/warrior/wld/wldas/0.0.png";
	// each layer: the item alone, clear where the body is (the sword in the first original column, the shield in the last)
	const SDL_Rect sword = { 0, 0, 2, 8 }, shield = { 6, 0, 2, 8 };
	for (const auto &[key, rect, c] : { std::tuple { "_weapon", sword, GenericSword }, std::tuple { "c057", sword, BastardSword },
	         std::tuple { "c057~doombringer", sword, DoombringerArt }, std::tuple { "_shield", shield, GenericShield }, std::tuple { "c083", shield, KiteShield } }) {
		WriteHeldJson(pack / "layers" / key, { { "plrgfx/warrior/wld/wldas", 1 } });
		WriteLayer(pack / "layers" / key / frame.substr(1), 8, 8, { { rect, c } });
	}
	WriteLayer(pack / "layers/c058" / frame.substr(1), 8, 8, { { sword, { 30, 30, 30, 255 } } }); // unfinished: no render.json yet
	std::vector<std::vector<uint8_t>> heroes;
	using Scope = std::optional<hd::HeldItem>;
	SDL_Surface *argb = DrawLayeredHeroes(pack, "as",
	    {
	        [](const void *) { return Scope {}; },                                                                                      // 0: nothing noted
	        [](const void *who) { return Scope { std::in_place, who, hd::HeldPiece { 57 }, hd::HeldPiece { 83 } }; },                   // 1
	        [](const void *who) { return Scope { std::in_place, who, hd::HeldPiece { 64 }, hd::HeldPiece { 84 } }; },                   // 2: no layers of their own
	        [](const void *who) { return Scope { std::in_place, who, hd::HeldPiece { 57, 3, "Doombringer" }, hd::HeldPiece { 83 } }; }, // 3
	        [](const void *who) { return Scope { std::in_place, who, hd::HeldPiece { 58 }, hd::HeldPiece { 83 } }; },                   // 4: unfinished
	        [](const void *who) { return Scope { std::in_place, who, hd::HeldPiece { 57, 5, "The Grandfather" }, hd::HeldPiece {} }; }, // 5
	    },
	    heroes);
	ASSERT_NE(argb, nullptr);
	EXPECT_EQ(hd::Held().layers, 5U);
	EXPECT_EQ(hd::Held().layerKits, 5U);
	EXPECT_EQ(hd::HeldArt(heroes[1].data()), "c057,_weapon/c083,_shield");
	EXPECT_EQ(hd::HeldArt(heroes[2].data()), "_weapon/_shield");
	EXPECT_EQ(hd::HeldArt(heroes[3].data()), "c057~doombringer,c057,_weapon/c083,_shield");
	// hero i's sprite: lo x 4 + 12 i .. + 3, y 2..5; HD (scale 2) x 8 + 24 i .., y 4 ..
	const auto expect = [&](int hero, int col, SDL_Color c, const char *what) { ExpectColor(At(argb, 8 + 24 * hero + 2 * col, 6), c.r, c.g, c.b, what); };
	expect(0, 0, BodyArt, "nothing noted: the set's art (the body)");
	expect(0, 3, BodyArt, "nothing noted: the set's art (the body), right");
	expect(1, 0, BastardSword, "the Bastard Sword's layer");
	expect(1, 1, BodyArt, "the body between the layers");
	expect(1, 3, KiteShield, "the Kite Shield's layer");
	expect(2, 0, GenericSword, "an item without a layer: the set's generic sword");
	expect(2, 3, GenericShield, "a shield without a layer: the set's generic shield");
	expect(3, 0, DoombringerArt, "a unique's own layer");
	expect(3, 3, KiteShield, "with its shield's");
	expect(4, 0, GenericSword, "an unfinished folder: the generic sword");
	expect(5, 0, BastardSword, "a unique without a layer of its own: its picture's");
	expect(5, 3, GenericShield, "no shield noted: the set's own (the set says what is held)");
	EXPECT_GE(hd::Held().composed, 5U);
	SDL_FreeSurface(argb);

	fs::remove_all(pack);
}

TEST(HdTest, LayersAreLaidInTheirOrderOverTheBodyAndBeyondTheSprite)
{
	const fs::path pack = LayerPack("layers_order", "at");
	const std::string frame = "plrgfx/warrior/wld/wldat/0.0.png";
	const SDL_Color under = { 250, 20, 20, 255 };
	for (const char *key : { "_weapon", "_shield", "c057" })
		WriteHeldJson(pack / "layers" / key, { { "plrgfx/warrior/wld/wldat", 1 } });
	// the generic sword over the shield where they overlap (original column 1), the shield alone in column 2
	WriteLayer(pack / "layers/_weapon" / frame, 8, 8, { { { 2, 0, 2, 8 }, GenericSword } }, {}, "weapon 3");
	WriteLayer(pack / "layers/_shield" / frame, 8, 8, { { { 2, 0, 4, 8 }, GenericShield } }, {}, "shield 2");
	// the Bastard Sword: boxed 2 original pixels wider on the left (its tip beyond the sprite), and a part under the body (order -1)
	WriteLayer(pack / "layers/c057" / frame, 12, 8, { { { 0, 0, 2, 8 }, BastardSword }, { { 4, 0, 2, 8 }, under } }, "-2 0 6 4", "weapon -1");
	std::vector<std::vector<uint8_t>> heroes;
	using Scope = std::optional<hd::HeldItem>;
	SDL_Surface *argb = DrawLayeredHeroes(pack, "at",
	    {
	        [](const void *who) { return Scope { std::in_place, who, hd::HeldPiece { 64 }, hd::HeldPiece { 83 } }; },
	        [](const void *who) { return Scope { std::in_place, who, hd::HeldPiece { 57 }, hd::HeldPiece { 83 } }; },
	    },
	    heroes);
	ASSERT_NE(argb, nullptr);
	const auto expect = [&](int hero, int col, SDL_Color c, const char *what) { ExpectColor(At(argb, 8 + 24 * hero + 2 * col, 6), c.r, c.g, c.b, what); };
	expect(0, 0, BodyArt, "the body where no layer is");
	expect(0, 1, GenericSword, "the weapon's layer (3) over the shield's (2)");
	expect(0, 2, GenericShield, "the shield's layer");
	expect(1, -2, BastardSword, "the Bastard Sword's tip beyond the sprite (its box)");
	expect(1, -1, Background, "clear in the box");
	expect(1, 0, BodyArt, "a layer ordered below 0 goes under the body");
	expect(1, 1, GenericShield, "the shield's layer");
	SDL_FreeSurface(argb);
	fs::remove_all(pack);
}

TEST(HdTest, LayersOf256ColoursOrFewerComposeIntoAn8BitFrameOfTheirColours)
{
	const fs::path pack = LayerPack("layers_split", "ah");
	const std::string frame = "plrgfx/warrior/wld/wldah/0.0.png";
	for (const char *key : { "_weapon", "_shield" })
		WriteHeldJson(pack / "layers" / key, { { "plrgfx/warrior/wld/wldah", 1 } });
	const SDL_Color edge = { 10, 250, 10, 160 }; // a translucent edge of the sword over the body (original column 1)
	WriteLayer(pack / "layers/_weapon" / frame, 8, 8, { { { 0, 0, 2, 8 }, GenericSword }, { { 2, 0, 2, 8 }, edge } });
	WriteLayer(pack / "layers/_shield" / frame, 8, 8, { { { 6, 0, 2, 8 }, GenericShield } });
	std::vector<std::vector<uint8_t>> heroes;
	using Scope = std::optional<hd::HeldItem>;
	SDL_Surface *argb = DrawLayeredHeroes(pack, "ah", { [](const void *who) { return Scope { std::in_place, who, hd::HeldPiece { 64 }, hd::HeldPiece { 84 } }; } }, heroes);
	ASSERT_NE(argb, nullptr);
	const auto expect = [&](int col, SDL_Color c, const char *what) { ExpectColor(At(argb, 8 + 2 * col, 6), c.r, c.g, c.b, what); };
	expect(0, GenericSword, "the weapon's layer");
	expect(1, BodyArt, "a translucent edge over the body: the body (no colour of its own)");
	expect(3, GenericShield, "the shield's layer");
	EXPECT_EQ(hd::HeldArt(heroes[0].data()), "_weapon/_shield");
	const hd::MemoryUse use = hd::Memory("layered/_weapon/_shield/" + frame);
	EXPECT_EQ(use.images, 1U) << "the composed frame loaded";
	EXPECT_EQ(use.indexed, 1U) << "the composed frame kept as 8-bit indices";
	SDL_FreeSurface(argb);
	fs::remove_all(pack);
}

TEST(HdTest, AComposedFrameTakesEachPixelsNormalFromTheLayerThatWonIt)
{
	const fs::path pack = LayerPack("layers_normals", "ab");
	const std::string frame = "plrgfx/warrior/wld/wldab/0.0.png";
	for (const char *key : { "_weapon", "_shield" })
		WriteHeldJson(pack / "layers" / key, { { "plrgfx/warrior/wld/wldab", 1 } });
	const SDL_Color edge = { 10, 250, 10, 160 }; // a translucent edge of the sword over the body (original column 1): the body wins it
	WriteLayer(pack / "layers/_weapon" / frame, 8, 8, { { { 0, 0, 2, 8 }, GenericSword }, { { 2, 0, 2, 8 }, edge } });
	WriteLayer(pack / "layers/_shield" / frame, 8, 8, { { { 6, 0, 2, 8 }, GenericShield } });
	// normal maps (R, G = the normal, B = roughness): the body's and the sword's; the shield has none
	const SDL_Color bodyNormal = { 100, 150, 200, 255 }, swordNormal = { 30, 60, 90, 255 };
	WriteLayer(pack / "normal/sprite" / frame, 8, 8, { { { 0, 0, 8, 8 }, bodyNormal } });
	WriteLayer(pack / "normal/layers/_weapon" / frame, 8, 8, { { { 0, 0, 2, 8 }, swordNormal }, { { 2, 0, 2, 8 }, swordNormal } });
	std::vector<std::vector<uint8_t>> heroes;
	using Scope = std::optional<hd::HeldItem>;
	SDL_Surface *argb = DrawLayeredHeroes(pack, "ab", { [](const void *who) { return Scope { std::in_place, who, hd::HeldPiece { 64 }, hd::HeldPiece { 84 } }; } }, heroes);
	ASSERT_NE(argb, nullptr);
	const std::string composed = "layered/_weapon/_shield/" + frame;
	ASSERT_TRUE(hd::Loaded(composed));
	const auto expect = [&](int col, std::array<uint8_t, 3> want, const char *what) {
		const std::array<uint8_t, 3> got = hd::NormalAtForTest(composed, 2 * col, 3);
		EXPECT_EQ(got, want) << what << " (column " << col << ")";
	};
	expect(0, { 30, 60, 90 }, "the sword won the pixel: the sword's normal");
	expect(1, { 100, 150, 200 }, "the body won the sword's translucent edge: the body's normal");
	expect(2, { 100, 150, 200 }, "the body alone: the body's normal");
	expect(3, { 0, 0, 0 }, "the shield won the pixel and has no normal map: none");
	SDL_FreeSurface(argb);
	fs::remove_all(pack);
}

TEST(HdTest, WithoutALayerFolderHeroesDrawAsBefore)
{
	const fs::path pack = LayerPack("layers_none", "aw");
	{
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n"; // no "layers" line
		index << "image sprite/plrgfx/warrior/wld/wldaw/0.0.png palettes/test.pal\n";
	}
	WriteHeldJson(pack / "layers/c057", { { "plrgfx/warrior/wld/wldaw", 1 } });
	WriteLayer(pack / "layers/c057/plrgfx/warrior/wld/wldaw/0.0.png", 8, 8, { { { 0, 0, 2, 8 }, BastardSword } });
	std::vector<std::vector<uint8_t>> heroes;
	using Scope = std::optional<hd::HeldItem>;
	SDL_Surface *argb = DrawLayeredHeroes(pack, "aw", { [](const void *who) { return Scope { std::in_place, who, hd::HeldPiece { 57 }, hd::HeldPiece { 83 } }; } }, heroes);
	ASSERT_NE(argb, nullptr);
	EXPECT_EQ(hd::Held().layers, 0U);
	ExpectColor(At(argb, 8, 6), BodyArt.r, BodyArt.g, BodyArt.b, "the set's art as it is");
	EXPECT_EQ(hd::HeldArt(heroes[0].data()), "");
	SDL_FreeSurface(argb);
	fs::remove_all(pack);
}

/** A pack with a weapon set's stand and attack art and two items' layers for both (64 colours each, so frames compare exactly). */
struct HeldPack {
	fs::path pack;
	fs::path dump;
	SDL_Surface *pal = nullptr;

	static void Write(const fs::path &file, int shade)
	{
		fs::create_directories(file.parent_path());
		SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 32, SDL_PIXELFORMAT_ARGB8888);
		for (int y = 0; y < 8; ++y)
			for (int x = 0; x < 8; ++x)
				static_cast<uint32_t *>(s->pixels)[y * (s->pitch / 4) + x] = SDL_MapRGBA(s->format, 40 + 20 * x, 40 + 20 * y, shade, 255);
		IMG_SavePNG(s, file.string().c_str());
		SDL_FreeSurface(s);
	}

	explicit HeldPack(const std::string &name)
	{
		pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
		dump = pack / "dump";
		fs::remove_all(pack);
		fs::create_directories(dump);
		fs::create_directories(pack / "palettes");
		const std::array<SDL_Color, 256> colors = Palette();
		{
			std::ofstream palFile(pack / "palettes/test.pal", std::ios::binary);
			for (const SDL_Color &c : colors)
				palFile << c.r << c.g << c.b;
			std::ofstream index(pack / "hd.txt");
			index << "scale 2\n";
			for (const char *anim : { "wlswl", "wlsht" }) {
				const std::string file = std::string("sprite/plrgfx/warrior/wls/") + anim + "/0.0.png";
				Write(pack / file, 10);
				index << "image " << file << " palettes/test.pal\n";
			}
		}
		for (const char *key : { "c060", "c061" }) { // layers elsewhere (DEVILUTIONX_HD_LAYERS), each covering the whole frame
			WriteHeldJson(pack / "elsewhere" / key, { { "plrgfx/warrior/wls/wlswl", 1 }, { "plrgfx/warrior/wls/wlsht", 1 } });
			for (const char *anim : { "wlswl", "wlsht" })
				Write(pack / "elsewhere" / key / "plrgfx/warrior/wls" / anim / "0.0.png", key[3] == '0' ? 150 : 250);
		}
		setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
		setenv("DEVILUTIONX_HD_LAYERS", (pack / "elsewhere").string().c_str(), 1);
		setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
		setenv("DEVILUTIONX_HD_DUMP_EVERY", "0", 1);
		setenv("DEVILUTIONX_HD_COLLECT_EVERY", "1", 1); // let go of as soon as due, as the frame counts below expect
		unsetenv("DEVILUTIONX_HD_MEMORY_MB");
		hd::Init();
		pal = SDL_CreateRGBSurfaceWithFormat(0, 16, 8, 8, SDL_PIXELFORMAT_INDEX8);
		SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
		SDL_FillRect(pal, nullptr, 0);
		hd::SetTarget(pal);
	}

	~HeldPack()
	{
		unsetenv("DEVILUTIONX_HD_LAYERS");
		SDL_FreeSurface(pal);
		fs::remove_all(pack);
	}

	static std::string Held(const char *key, const char *anim)
	{
		return std::string("layered/") + key + "/-/plrgfx/warrior/wls/" + anim + "/0.0.png";
	}

	void EmptyFrames(int n) const
	{
		for (int i = 0; i < n; ++i) {
			hd::ForgetView(Surface(pal));
			hd::Present(nullptr, pal);
		}
	}

	/** A frame of the game view showing the hero ``who`` holding the item graphic ``item``: ``sprites`` side by side. */
	std::vector<uint32_t> Frame(const std::string &name, const void *who, int item, const std::vector<ClxSprite> &sprites) const
	{
		const Surface out(pal);
		hd::ForgetView(out);
		{
			const hd::HeldItem held(who, item);
			for (size_t i = 0; i < sprites.size(); ++i)
				ClxDraw(out, { static_cast<int>(i) * 8, 3 }, sprites[i]);
		}
		hd::RequestDump(name);
		hd::Present(nullptr, pal);
		return DumpedFrame(dump, name);
	}
};

TEST(HdTest, HeldArtIsLetGoOfWhenTheHeroHoldsAnotherItem)
{
	const HeldPack pack("held_swap");
	ASSERT_TRUE(hd::Enabled());
	ASSERT_EQ(hd::Held().layers, 2U);
	const hd::MemoryUse before = hd::Memory();
	const int hero = 0; // (the address names the hero)
	std::optional<OwnedClxSpriteList> stand = Owned(Sprite());
	std::optional<OwnedClxSpriteList> attack = Owned(Sprite());
	hd::RegisterSpriteList("PlrGFX\\Warrior\\WLS\\WLSWL.CL2", 0, *stand);
	hd::RegisterSpriteList("PlrGFX\\Warrior\\WLS\\WLSHT.CL2", 0, *attack);

	const std::vector<uint32_t> first = pack.Frame("c060", &hero, 60, { (*stand)[0], (*attack)[0] });
	ASSERT_FALSE(first.empty());
	EXPECT_TRUE(hd::Loaded(HeldPack::Held("c060", "wlswl")));
	EXPECT_TRUE(hd::Loaded(HeldPack::Held("c060", "wlsht")));
	EXPECT_EQ(hd::Memory().loads, before.loads + 2);
	EXPECT_EQ(hd::Held().frames, 2U);

	// The hero takes the other sword (same weapon class: its sprite files stay), as CalcPlrInv tells the layer, and stands about
	{
		const hd::HeldItem noted(&hero, 61);
	}
	EXPECT_EQ(hd::Held().frames, 0U) << "the frames let go of the last sword's art at once";
	const std::vector<uint32_t> other = pack.Frame("c061", &hero, 61, { (*stand)[0] });
	pack.EmptyFrames(20);
	EXPECT_FALSE(hd::Loaded(HeldPack::Held("c060", "wlswl")));
	EXPECT_FALSE(hd::Loaded(HeldPack::Held("c060", "wlsht"))) << "let go of, though the attack wasn't drawn again";
	EXPECT_TRUE(hd::Loaded(HeldPack::Held("c061", "wlswl")));
	EXPECT_FALSE(hd::Loaded(HeldPack::Held("c061", "wlsht"))) << "loaded only when drawn";
	EXPECT_TRUE(other != first);

	// The first sword again: loaded again, drawn exactly as before
	const std::vector<uint32_t> again = pack.Frame("c060-again", &hero, 60, { (*stand)[0], (*attack)[0] });
	EXPECT_TRUE(again == first);
	EXPECT_TRUE(hd::Loaded(HeldPack::Held("c060", "wlswl")));

	// A shield instead: the set's art, the sword's let go of
	const std::vector<uint32_t> shield = pack.Frame("shield", &hero, -1, { (*stand)[0], (*attack)[0] });
	pack.EmptyFrames(20);
	EXPECT_FALSE(hd::Loaded(HeldPack::Held("c060", "wlswl")));
	EXPECT_TRUE(hd::Loaded("sprite/plrgfx/warrior/wls/wlswl/0.0.png"));
	EXPECT_TRUE(shield != first);

	// Two heroes holding the same sword: one lets go, the other still draws it
	const int otherHero = 0;
	const OwnedClxSpriteList stand2 = Owned(Sprite());
	hd::RegisterSpriteList("PlrGFX\\Warrior\\WLS\\WLSWL.CL2", 0, stand2);
	pack.Frame("both", &hero, 61, { (*stand)[0] });
	pack.Frame("both2", &otherHero, 61, { stand2[0] });
	{
		const hd::HeldItem noted(&hero, 60);
	}
	pack.EmptyFrames(20);
	EXPECT_TRUE(hd::Loaded(HeldPack::Held("c061", "wlswl"))) << "the other hero still holds it";
	hd::LetGoOfHeldArt(&otherHero);
	pack.EmptyFrames(20);
	EXPECT_FALSE(hd::Loaded(HeldPack::Held("c061", "wlswl")));

	// The game frees the hero's sprite files (a level change, another weapon class): its held art goes with them
	pack.Frame("freed", &hero, 60, { (*stand)[0], (*attack)[0] });
	EXPECT_TRUE(hd::Loaded(HeldPack::Held("c060", "wlsht")));
	stand.reset();
	attack.reset();
	pack.EmptyFrames(20);
	EXPECT_FALSE(hd::Loaded(HeldPack::Held("c060", "wlswl")));
	EXPECT_FALSE(hd::Loaded(HeldPack::Held("c060", "wlsht")));
	EXPECT_EQ(hd::Held().frames, 0U);
}

TEST(HdTest, TileVariantFileNamesArtByPosition)
{
	EXPECT_EQ(hd::TileVariantFile("l1", 5, { 18, 23 }, 4, 0), "tile/l1/5@2-3.png");
	EXPECT_EQ(hd::TileVariantFile("l1", 5, { 18, 23 }, 0, 0), "") << "no variants asked for";
	EXPECT_EQ(hd::TileVariantFile("l1", 5, { -1, -1 }, 4, 0), "") << "no position";
	const std::string a = hd::TileVariantFile("l1", 5, { 18, 23 }, 0, 6);
	EXPECT_EQ(a, hd::TileVariantFile("l1", 5, { 18, 23 }, 0, 6)) << "the same position picks the same variant";
	std::array<bool, 6> seen {};
	for (int x = 16; x < 48; ++x) {
		for (int y = 16; y < 48; ++y) {
			const std::string f = hd::TileVariantFile("l1", 5, { x, y }, 0, 6);
			ASSERT_EQ(f.rfind("tile/l1/5@h", 0), 0U);
			seen[std::stoi(f.substr(11))] = true;
		}
	}
	for (int k = 0; k < 6; ++k)
		EXPECT_TRUE(seen[k]) << "variant " << k << " is used";
}

/** One pillar's HD image of one colour, ``w`` x ``h`` pixels. */
void WriteTileArt(const fs::path &pack, const std::string &file, SDL_Color c, int w, int h, std::ofstream &index)
{
	fs::create_directories((pack / file).parent_path());
	SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
	SDL_FillRect(s, nullptr, SDL_MapRGBA(s->format, c.r, c.g, c.b, 255));
	IMG_SavePNG(s, (pack / file).string().c_str());
	SDL_FreeSurface(s);
	index << "image " << file << " palettes/test.pal\n";
}

/** A pillar's HD image, ``w`` x ``h`` pixels of ``c``, with the HD rectangles ``regions`` of colours of their own. */
void WriteTileArtRegions(const fs::path &pack, const std::string &file, SDL_Color c, int w, int h, const std::vector<std::pair<SDL_Rect, SDL_Color>> &regions, std::ofstream &index)
{
	fs::create_directories((pack / file).parent_path());
	SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
	SDL_FillRect(s, nullptr, SDL_MapRGBA(s->format, c.r, c.g, c.b, 255));
	for (const auto &[rect, colour] : regions)
		SDL_FillRect(s, &rect, SDL_MapRGBA(s->format, colour.r, colour.g, colour.b, 255));
	IMG_SavePNG(s, (pack / file).string().c_str());
	SDL_FreeSurface(s);
	index << "image " << file << " palettes/test.pal\n";
}

/** The game's lightmap over ``pal`` lighting every pixel at level 0, through identity light tables (``level0``: level 0's instead). */
class FullLight {
public:
	explicit FullLight(SDL_Surface *pal, const uint8_t *level0 = nullptr)
	    : buffer_(static_cast<size_t>(pal->pitch) * pal->h, 0)
	{
		for (auto &t : tables_)
			for (size_t i = 0; i < LightTableSize; ++i)
				t[i] = static_cast<uint8_t>(i);
		if (level0 != nullptr) std::copy_n(level0, LightTableSize, tables_[0].begin());
		map_.emplace(static_cast<const uint8_t *>(pal->pixels), buffer_, static_cast<uint16_t>(pal->pitch), tables_, tables_[0].data(), tables_[15].data());
	}
	[[nodiscard]] const Lightmap &map() const { return *map_; }

private:
	std::vector<uint8_t> buffer_;
	std::array<std::array<uint8_t, LightTableSize>, NumLightingLevels> tables_ {};
	std::optional<Lightmap> map_;
};

TEST(HdTest, FreeSilhouetteStaysOverFoliage)
{
	// Foliage drawn after a sprite (the tile beside it, DrawCell) covers the sprite's own rectangle, as the 1997 sprite was covered, and goes
	// under the art the sprite's box adds outside it (free == 2), which the 1997 sprite never reached: grass doesn't cut notches out of a tip
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_foliage_box";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteBoxedArt(pack, "sprite/foliagebox/a/0.0.png", "-4 -8 12 14", index); // the tip at lo (9, 0..7), above the sprite's rectangle
		WriteTileArt(pack, "tile/fol/1.png", BackArt, 128, 64, index);            // the foliage
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 36, 16, 8, SDL_PIXELFORMAT_INDEX8); // (a size no other test uses)
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	hd::SetTileset("fol");
	static std::vector<uint8_t> sprite;
	sprite = Sprite();
	hd::RegisterSpriteList("foliagebox\\A.CL2", 0, ClxSpriteList { sprite.data() });
	const Surface out(pal);
	ClxDraw(out, { 8, 11 }, ClxSpriteList { sprite.data() }[0]); // the sprite's rectangle: lo x 8..11, y 8..11
	{
		// the foliage over the top 16 rows, x 0..31: the tip at (9, 5) and the sprite's own pixel (9, 9)
		const FullLight light(pal);
		const hd::PillarScope pillar(out, { 0, 15 }, 1, 1);
		const hd::FoliageScope foliage;
		hd::DrawTile(out, light.map(), { 0, 15 }, TileType::Square, 16, MaskType::Solid);
	}
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 18, 10), TipArt.r, TipArt.g, TipArt.b, "an extension pixel stays over foliage");
	ExpectColor(At(frame, 18, 18), BackArt.r, BackArt.g, BackArt.b, "foliage still covers the sprite's own pixel");
	ExpectColor(At(frame, 2, 2), BackArt.r, BackArt.g, BackArt.b, "the foliage elsewhere");
	EXPECT_EQ(static_cast<uint8_t *>(pal->pixels)[5 * pal->pitch + 9], ArtIndex(colors, TipArt)) << "the extension's index is put back";
	hd::SetTileset("");
	SDL_FreeSurface(frame);
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

/** Draws pillar 7 of tileset "t" (one 64x32 row) at dungeon position ``tile`` in a pack with ``periodLine`` and returns the HD frame. */
SDL_Surface *DrawPillarAt(const std::string &name, const std::string &periodLine, Point tile)
{
	const fs::path pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n"
		      << periodLine;
		WriteTileArt(pack, "tile/t/7.png", FrontArt, 128, 64, index);
		WriteTileArt(pack, "tile/t/7@1-0.png", BackArt, 128, 64, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	if (!hd::Enabled()) return nullptr;
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 64, 32, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 0);
	hd::SetTarget(pal);
	hd::SetTileset("t");
	{
		const Surface out(pal);
		const FullLight light(pal);
		const hd::PillarScope pillar(out, { 0, 31 }, 7, 1, tile);
		hd::DrawTile(out, light.map(), { 0, 31 }, TileType::Square, 32, MaskType::Solid);
	}
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	hd::SetTileset("");
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
	return frame;
}

/**
 * Draws pillar 7 of tileset "t" lit at level 0 through a light table that draws Own (an animated colour) as OwnLit, as Hell's rotated light
 * table may draw it: the pillar's art is Own's colour at lo (4..11, 4) and Other's at (4..5, 8), FrontArt elsewhere; with the cycled colours
 * 1-31 when ``cycled``. Returns the HD frame.
 */
SDL_Surface *DrawCycledPillar(const std::string &name, const std::string &extra, bool cycled)
{
	const fs::path pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = ShadingPalette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n"
		      << extra;
		WriteTileArtRegions(pack, "tile/t/7.png", FrontArt, 128, 64, { { { 8, 8, 16, 2 }, colors[Own] }, { { 8, 16, 4, 2 }, colors[Other] } }, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	if (!hd::Enabled()) return nullptr;
	std::array<uint8_t, 256> table;
	for (int i = 0; i < 256; ++i)
		table[i] = static_cast<uint8_t>(i);
	table[Own] = OwnLit;
	hd::SetLightTables(table.data(), table.size());
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 64, 32, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 0);
	hd::SetTarget(pal);
	hd::SetTileset("t");
	hd::SetCycledColors(1, cycled ? 31 : 0);
	{
		const Surface out(pal);
		const FullLight light(pal, table.data());
		const hd::PillarScope pillar(out, { 0, 31 }, 7, 1);
		hd::DrawTile(out, light.map(), { 0, 31 }, TileType::Square, 32, MaskType::Solid);
	}
	EXPECT_EQ(static_cast<uint8_t *>(pal->pixels)[4 * pal->pitch + 4], OwnLit) << "the art index Own, through the light table";
	EXPECT_EQ(static_cast<uint8_t *>(pal->pixels)[8 * pal->pitch + 4], Other);
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	hd::SetCycledColors(1, 0);
	hd::SetLightTables(nullptr, 0);
	hd::SetTileset("");
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
	return frame;
}

TEST(HdTest, ColoursTheLevelAnimatesStayOutOfAPillarsLightLevel)
{
	// A pillar's grade is its light level's: the blood walls of Hell, lit apart from the ramps, drew the rest of the pillar red and dark. Left
	// out of the level's grade and graded on their own, every pixel is as the per-pixel grade draws it: Other as it is, Own at OwnLit / Own (a half)
	const std::array<SDL_Color, 256> colors = ShadingPalette();
	const SDL_Color own = { static_cast<uint8_t>(colors[Own].r / 2), static_cast<uint8_t>(colors[Own].g / 2), static_cast<uint8_t>(colors[Own].b / 2), 255 };
	const SDL_Color other = colors[Other];

	SDL_Surface *before = DrawCycledPillar("cycled_pillar_none", "", false);
	ASSERT_NE(before, nullptr);
	const SDL_Color skewed = At(before, 8, 16);
	EXPECT_FALSE(skewed.r == other.r && skewed.g == other.g && skewed.b == other.b) << "without the cycled colours Other is pulled off";
	SDL_FreeSurface(before);

	SDL_Surface *frame = DrawCycledPillar("cycled_pillar", "", true);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 8, 16), other.r, other.g, other.b, "Other: as the per-pixel grade draws it");
	ExpectColor(At(frame, 8, 8), own.r, own.g, own.b, "Own: as the per-pixel grade draws it");
	ExpectColor(At(frame, 22, 9), own.r, own.g, own.b, "Own, the last pixel: as the per-pixel grade draws it");
	SDL_FreeSurface(frame);
}

/**
 * Draws pillar 9 of tileset "c" (FrontArt; art no other test loads) with a cycle map giving its left half (HD x < 64) the animated index Own,
 * through light tables whose
 * level 0 draws Own as ``ownAs`` (Hell rotates them to cycle its lava): Other at (4..11, 4), under the mapped half, and Own drawn as OwnLit at
 * (40..47, 4), under the unmapped half. Returns the HD frame.
 */
SDL_Surface *DrawCycleMappedPillar(const std::string &name, uint8_t ownAs)
{
	const fs::path pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = ShadingPalette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteTileArt(pack, "tile/c/9.png", FrontArt, 128, 64, index);
		fs::create_directories(pack / "cycle/tile/c");
		SDL_Surface *map = SDL_CreateRGBSurfaceWithFormat(0, 128, 64, 32, SDL_PIXELFORMAT_ARGB8888);
		SDL_FillRect(map, nullptr, SDL_MapRGBA(map->format, 0, 0, 0, 0));
		SDL_Rect left { 0, 0, 64, 64 };
		SDL_FillRect(map, &left, SDL_MapRGBA(map->format, Own, 0, 0, 255));
		IMG_SavePNG(map, (pack / "cycle/tile/c/9.png").string().c_str());
		SDL_FreeSurface(map);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	if (!hd::Enabled()) return nullptr;
	static std::array<uint8_t, 16 * 256> tables;
	for (size_t i = 0; i < tables.size(); ++i)
		tables[i] = static_cast<uint8_t>(i % 256);
	tables[Own] = ownAs;
	hd::SetLightTables(tables.data(), tables.size());
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 64, 32, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 0);
	hd::SetTarget(pal);
	hd::SetTileset("c");
	hd::SetCycledColors(1, 31);
	{
		const Surface out(pal);
		const hd::PillarScope pillar(out, { 0, 31 }, 9, 1);
		const auto draw = [&](int x, int y, uint8_t art, uint8_t written) {
			uint8_t *dst = static_cast<uint8_t *>(pal->pixels) + y * pal->pitch + x;
			*dst = written;
			hd::Mark(dst, &art, 1, 0);
		};
		for (int x = 4; x < 12; ++x)
			draw(x, 4, Other, Other);
		for (int x = 40; x < 48; ++x)
			draw(x, 4, Own, OwnLit);
	}
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	hd::SetCycledColors(1, 0);
	hd::SetLightTables(nullptr, 0);
	hd::SetTileset("");
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
	return frame;
}

TEST(HdTest, ArtWithACycleMapCyclesInItsOwnShapes)
{
	// The mapped half cycles as Own through the light table, whatever the 1997 pixel under it (Other, which doesn't cycle); the unmapped half
	// takes its light level's grade (Other's: as it is), not the animation of the 1997 Own under it
	SDL_Surface *dim = DrawCycleMappedPillar("cycle_map_dim", OwnLit);
	ASSERT_NE(dim, nullptr);
	ExpectColor(At(dim, 8, 9), FrontArt.r / 2, FrontArt.g / 2, FrontArt.b / 2, "mapped, over Other: Own drawn as OwnLit (a half)");
	ExpectColor(At(dim, 23, 8), FrontArt.r / 2, FrontArt.g / 2, FrontArt.b / 2, "mapped, the last pixel");
	ExpectColor(At(dim, 80, 9), FrontArt.r, FrontArt.g, FrontArt.b, "unmapped, over Own drawn as OwnLit: its light level's grade");
	SDL_FreeSurface(dim);

	SDL_Surface *bright = DrawCycleMappedPillar("cycle_map_bright", Own);
	ASSERT_NE(bright, nullptr);
	ExpectColor(At(bright, 8, 9), FrontArt.r, FrontArt.g, FrontArt.b, "mapped: the table rotated on, Own drawn as itself");
	ExpectColor(At(bright, 80, 9), FrontArt.r, FrontArt.g, FrontArt.b, "unmapped: unchanged");
	SDL_FreeSurface(bright);
}

// See-through draws (hd.hpp, "See-through"): paletteTransparencyLookup gives the pair the index Blend, a colour of neither
constexpr uint8_t Blend = 99;
constexpr SDL_Color BlendColor = { 150, 75, 75, 255 };

/** A CLX list of one 4x4 sprite, every pixel ``index``. */
std::vector<uint8_t> SpriteOf(uint8_t index)
{
	std::vector<uint8_t> data = { 1, 0, 0, 0, 12, 0, 0, 0, 38, 0, 0, 0, 6, 0, 4, 0, 4, 0 };
	for (int row = 0; row < 4; ++row)
		data.insert(data.end(), { 0xFC, index, index, index, index });
	return data;
}

/**
 * Draws a sprite of Other with the art BackArt at lo pixels (4..7, 1..4), and over it, blended, a sprite of Own with the art FrontArt: through
 * ``light`` (one of the game's light tables: ClxDrawBlendedTRN), or plainly (ClxDrawBlended). paletteTransparencyLookup gives Blend for the
 * pair of their art indices. Returns the HD frame (scale 2); the PalSurface comes back in ``palOut``.
 */
SDL_Surface *DrawBlendedSprites(const std::string &name, const uint8_t *light, int width, SDL_Surface **palOut, uint8_t alpha = 0)
{
	const fs::path pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	std::array<SDL_Color, 256> colors = ShadingPalette();
	colors[Blend] = BlendColor;
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteArt(pack, "sprite/" + name + "/back/0.0.png", BackArt, index);
		WriteArt(pack, "sprite/" + name + "/front/0.0.png", FrontArt, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	EXPECT_TRUE(hd::Enabled());
	hd::SetLightTables(light, light != nullptr ? 256 : 0);
	// (the indices the layer writes for the art: the palette colours nearest it, ArtIndex; the front's through the light table)
	const uint8_t behind = ArtIndex(colors, BackArt);
	const uint8_t front = light != nullptr ? light[ArtIndex(colors, FrontArt)] : ArtIndex(colors, FrontArt);
	const uint8_t saved[2] = { paletteTransparencyLookup[behind][front], paletteTransparencyLookup[front][behind] };
	paletteTransparencyLookup[behind][front] = paletteTransparencyLookup[front][behind] = Blend;

	// Not the size of any other test's surface, so that the provenance plane starts clean
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, width, 9, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	const Surface out(pal);
	static std::vector<uint8_t> back, over;
	back = SpriteOf(Other);
	over = SpriteOf(Own);
	hd::RegisterSpriteList(name + "\\Back.CL2", 0, ClxSpriteList { back.data() });
	hd::RegisterSpriteList(name + "\\Front.CL2", 0, ClxSpriteList { over.data() });
	ClxDraw(out, { 4, 4 }, ClxSpriteList { back.data() }[0]);
	{
		std::optional<hd::BlendAlphaScope> share;
		if (alpha != 0) share.emplace(alpha);
		if (light != nullptr)
			ClxDrawBlendedTRN(out, { 4, 4 }, ClxSpriteList { over.data() }[0], light);
		else
			ClxDrawBlended(out, { 4, 4 }, ClxSpriteList { over.data() }[0]);
	}
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	paletteTransparencyLookup[behind][front] = saved[0];
	paletteTransparencyLookup[front][behind] = saved[1];
	hd::SetLightTables(nullptr, 0);
	fs::remove_all(pack);
	*palOut = pal;
	return frame;
}

TEST(HdTest, ABlendAlphaScopeGivesTheSeeThroughArtItsShareInTheHdFrame)
{
	// a fading roof (town interiors): the 8-bit frame keeps the game's half blend, the HD frame shows the art's own share over what is behind
	SDL_Surface *pal = nullptr;
	SDL_Surface *frame = DrawBlendedSprites("blendalpha", nullptr, 26, &pal, 64);
	ASSERT_NE(frame, nullptr);
	EXPECT_EQ(static_cast<uint8_t *>(pal->pixels)[2 * pal->pitch + 5], Blend) << "the game's own picture is the half blend";
	const auto mix = [](uint8_t a, uint8_t b) { return static_cast<uint8_t>((a * 64 + b * (255 - 64) + 127) / 255); };
	ExpectColor(At(frame, 8, 2), mix(FrontArt.r, BackArt.r), mix(FrontArt.g, BackArt.g), mix(FrontArt.b, BackArt.b), "a quarter of the front art");
	SDL_FreeSurface(frame);
	SDL_FreeSurface(pal);
}

TEST(HdTest, ABlendedSpriteIsDrawnHalfOverWhatIsBehindItInTrueColour)
{
	// The game writes Blend, the palette colour nearest the mean of the two. The layer used to grade the front art by the pair (Own, Blend):
	// times 0.75, 1.5, 1.5 per channel, so art of colours of its own came out tinted (yellow and purple specks on see-through walls), and drawn
	// whole, the sprite behind gone. Now: the front art as the same draw opaque grades it, half over the art behind
	SDL_Surface *pal = nullptr;
	SDL_Surface *frame = DrawBlendedSprites("blendplain", nullptr, 30, &pal);
	ASSERT_NE(frame, nullptr);
	EXPECT_EQ(static_cast<uint8_t *>(pal->pixels)[2 * pal->pitch + 5], Blend) << "the game's own picture is as it was";
	const SDL_Color half = { static_cast<uint8_t>((FrontArt.r + BackArt.r) / 2), static_cast<uint8_t>((FrontArt.g + BackArt.g) / 2), static_cast<uint8_t>((FrontArt.b + BackArt.b) / 2), 255 };
	ExpectColor(At(frame, 8, 2), half.r, half.g, half.b, "half the front art over the back art");
	ExpectColor(At(frame, 15, 9), half.r, half.g, half.b, "half the front art over the back art, the last pixel");
	ExpectColor(At(frame, 7, 2), Background.r, Background.g, Background.b, "beside the sprites");
	SDL_FreeSurface(frame);
	SDL_FreeSurface(pal);

	// Through a light table that draws Own at half (OwnLit): the front art is graded by the lit index, as the opaque draw would be
	std::array<uint8_t, 256> light = Identity();
	light[Own] = OwnLit;
	frame = DrawBlendedSprites("blendlit", light.data(), 34, &pal);
	ASSERT_NE(frame, nullptr);
	EXPECT_EQ(static_cast<uint8_t *>(pal->pixels)[2 * pal->pitch + 5], Blend) << "the game's own picture is as it was";
	ExpectColor(At(frame, 8, 2), (FrontArt.r / 2 + BackArt.r) / 2, (FrontArt.g / 2 + BackArt.g) / 2, (FrontArt.b / 2 + BackArt.b) / 2,
	    "the front art at half light, half over the back art");
	SDL_FreeSurface(frame);
	SDL_FreeSurface(pal);
}

/**
 * Draws pillar 7 of tileset "seethrough" (FrontArt; art no other test loads) lit at level 0 as dun_render draws a wall: rows 0..7 of its
 * left half opaque, and rows 8..15 see-through when ``blended`` (MaskType::Transparent, half over the background), opaque otherwise. Returns
 * the HD frame.
 */
SDL_Surface *DrawSeeThroughPillar(const std::string &name, bool blended, int height)
{
	const fs::path pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	std::array<SDL_Color, 256> colors = Palette();
	colors[Blend] = { 60, 60, 60, 255 }; // darker than Own (luma 180 vs 300) so an un-excluded blended row pulls the level's grade dark
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteTileArt(pack, "tile/seethrough/7.png", FrontArt, 128, 64, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	if (!hd::Enabled()) return nullptr;
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 64, height, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	hd::SetTileset("seethrough");
	{
		const Surface out(pal);
		const hd::PillarScope pillar(out, { 0, 31 }, 7, 1);
		std::vector<uint8_t> lmBuf(static_cast<size_t>(pal->pitch) * pal->h, 0);
		std::array<std::array<uint8_t, LightTableSize>, NumLightingLevels> lmTables {};
		for (auto &t : lmTables)
			for (size_t i = 0; i < LightTableSize; ++i)
				t[i] = static_cast<uint8_t>(i);
		const Lightmap lm(static_cast<const uint8_t *>(pal->pixels), lmBuf, static_cast<uint16_t>(pal->pitch), lmTables, lmTables[0].data(), lmTables[15].data());
		hd::DrawTile(out, lm, { 0, 7 }, TileType::Square, 8, MaskType::Solid);
		hd::DrawTile(out, lm, { 0, 15 }, TileType::Square, 8, blended ? MaskType::Transparent : MaskType::Solid);
	}
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	hd::SetTileset("");
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
	return frame;
}

TEST(HdTest, ASeeThroughWallShowsWhatIsBehindItAndLeavesItsLightLevelAlone)
{
	// Palette-driven LevelGrades: see-through walls never skew the opaque wall's light level and compose half over what is behind
	SDL_Surface *frame = DrawSeeThroughPillar("seethrough", true, 29);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 8, 8), FrontArt.r, FrontArt.g, FrontArt.b, "the opaque part: lit by nothing, as it is");
	ExpectColor(At(frame, 8, 16), (FrontArt.r + Background.r) / 2, (FrontArt.g + Background.g) / 2, (FrontArt.b + Background.b) / 2,
	    "the see-through part: half over what was behind it (no art there: its colour)");
	ExpectColor(At(frame, 23, 17), (FrontArt.r + Background.r) / 2, (FrontArt.g + Background.g) / 2, (FrontArt.b + Background.b) / 2,
	    "the see-through part, the last pixel");
	SDL_FreeSurface(frame);
}

/** Pillar 7 (BackArt) drawn whole, and pillar 8 (FrontArt) over it as a left triangle: the 1997 staircase edge between two pillars. */
SDL_Surface *DrawStaircaseBetweenPillars(const std::string &name)
{
	const fs::path pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteTileArt(pack, "tile/stair/7.png", BackArt, 128, 64, index);
		WriteTileArt(pack, "tile/stair/8.png", FrontArt, 128, 64, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	if (!hd::Enabled()) return nullptr;
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 64, 32, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 0);
	hd::SetTarget(pal);
	hd::SetTileset("stair"); // (a tileset of its own: pillar art by file name outlives hd::Init)
	{
		const Surface out(pal);
		const FullLight light(pal);
		{
			const hd::PillarScope pillar(out, { 0, 31 }, 7, 1);
			hd::DrawTile(out, light.map(), { 0, 31 }, TileType::Square, 32, MaskType::Solid);
		}
		const hd::PillarScope pillar(out, { 0, 31 }, 8, 1);
		hd::DrawTile(out, light.map(), { 0, 31 }, TileType::LeftTriangle, 32, MaskType::Solid);
	}
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	hd::SetTileset("");
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
	return frame;
}

TEST(HdTest, TheStaircaseBetweenTwoPillarsIsDrawnAsASmoothEdge)
{
	SDL_Surface *frame = DrawStaircaseBetweenPillars("staircase");
	ASSERT_NE(frame, nullptr);
	// away from the edge each pillar is its own art
	ExpectColor(At(frame, 4, 62), BackArt.r, BackArt.g, BackArt.b, "the pillar behind, away from the edge");
	ExpectColor(At(frame, 62, 46), FrontArt.r, FrontArt.g, FrontArt.b, "the pillar in front, away from the edge");
	// along the staircase (original row 23: the front pillar from x 14) the HD pixels blend the two: a smooth edge, not 2 x 2 steps
	int mixed = 0;
	for (int y = 40; y < 56; ++y) {
		for (int x = 0; x < 64; ++x) {
			const SDL_Color c = At(frame, x, y);
			const bool front = c.r == FrontArt.r && c.g == FrontArt.g && c.b == FrontArt.b;
			const bool back = c.r == BackArt.r && c.g == BackArt.g && c.b == BackArt.b;
			if (!front && !back) {
				++mixed;
				EXPECT_GE(c.g, FrontArt.g) << "a blend of the two at " << x << "," << y;
				EXPECT_LE(c.g, BackArt.g) << "a blend of the two at " << x << "," << y;
			}
		}
	}
	EXPECT_GT(mixed, 16) << "the staircase's HD pixels are blended along the edge";
	SDL_FreeSurface(frame);
}

TEST(HdTest, APillarDrawsItsArtForThePositionWhenThePackHasSome)
{
	SDL_Surface *variant = DrawPillarAt("tile_variant", "tileperiod t 2\n", { 17, 20 }); // 17 % 2 = 1, 20 % 2 = 0: 7@1-0
	ASSERT_NE(variant, nullptr);
	ExpectColor(At(variant, 8, 8), BackArt.r, BackArt.g, BackArt.b, "the art for x % 2 = 1, y % 2 = 0");
	SDL_FreeSurface(variant);

	SDL_Surface *fallback = DrawPillarAt("tile_fallback", "tileperiod t 2\n", { 16, 20 }); // 7@0-0 is not in the pack
	ASSERT_NE(fallback, nullptr);
	ExpectColor(At(fallback, 8, 8), FrontArt.r, FrontArt.g, FrontArt.b, "no art for this position: the pillar's own");
	SDL_FreeSurface(fallback);

	SDL_Surface *off = DrawPillarAt("tile_off", "", { 17, 20 }); // the pack does not ask for art by position
	ASSERT_NE(off, nullptr);
	ExpectColor(At(off, 8, 8), FrontArt.r, FrontArt.g, FrontArt.b, "without tileperiod the variant files are not looked at");
	SDL_FreeSurface(off);
}

TEST(HdTest, PropTextSaysWhereThePropGoesAndWhereItStands)
{
	hd::Prop prop;
	ASSERT_TRUE(hd::ParseProp("-26 120 90 61", 6, prop));
	EXPECT_EQ(prop.dx, -26);
	EXPECT_EQ(prop.dy, 120);
	EXPECT_EQ(prop.w, 90);
	EXPECT_EQ(prop.h, 61);
	EXPECT_EQ(prop.footX, 32) << "by default it stands on the centre of its own square";
	EXPECT_EQ(prop.footY, 6 * 32 - 16);
	EXPECT_EQ(prop.foot, Displacement(0, 0));
	EXPECT_FALSE(prop.keep);

	ASSERT_TRUE(hd::ParseProp("0 0 64 64 foot 32 208 keep made-by tool", 6, prop)) << "words for tools are ignored";
	EXPECT_EQ(prop.foot, Displacement(1, 1)) << "32 pixels below its own square's centre: the square in front";
	EXPECT_TRUE(prop.keep);
	ASSERT_TRUE(hd::ParseProp("0 0 8 8 foot 64 192", 6, prop));
	EXPECT_EQ(prop.foot, Displacement(1, 0)) << "(32, 16) from the centre: one square on x";
	ASSERT_TRUE(hd::ParseProp("0 0 8 8 foot 0 192", 6, prop));
	EXPECT_EQ(prop.foot, Displacement(0, 1)) << "(-32, 16) from the centre: one square on y";
	ASSERT_TRUE(hd::ParseProp("0 0 8 8 foot 32 144", 6, prop));
	EXPECT_EQ(prop.foot, Displacement(-1, -1)) << "32 pixels above: the square behind";

	EXPECT_FALSE(hd::ParseProp("", 6, prop));
	EXPECT_FALSE(hd::ParseProp("1 2 3", 6, prop));
	EXPECT_FALSE(hd::ParseProp("0 0 0 10", 6, prop)) << "covers nothing";
	EXPECT_FALSE(hd::ParseProp("0 0 10 10 foot 3", 6, prop)) << "a foot without its y";
}

TEST(HdTest, TheFloorDiamondIsWhatTheFloorTrianglesDraw)
{
	int inside = 0;
	for (int k = 0; k < 32; ++k)
		for (int x = 0; x < 64; ++x)
			inside += hd::InFloorDiamond(x, k) ? 1 : 0;
	EXPECT_EQ(inside, 2 * (2 * 16 * 17 / 2 + 2 * 15 * 16 / 2)) << "two triangles of 16 + 15 rows, 2 pixels more each row";
	EXPECT_TRUE(hd::InFloorDiamond(30, 0)) << "the bottom tip";
	EXPECT_TRUE(hd::InFloorDiamond(33, 0));
	EXPECT_FALSE(hd::InFloorDiamond(29, 0));
	EXPECT_TRUE(hd::InFloorDiamond(0, 15)) << "the widest row";
	EXPECT_TRUE(hd::InFloorDiamond(63, 15));
	EXPECT_FALSE(hd::InFloorDiamond(1, 16));
	EXPECT_TRUE(hd::InFloorDiamond(31, 30)) << "the top tip";
	EXPECT_FALSE(hd::InFloorDiamond(32, 31));
}

constexpr SDL_Color PropArt = { 140, 110, 80, 255 };

/**
 * A prop picture of 16 x 16 original pixels at scale 2 (32 x 32): its left half PropArt, its right half transparent; ``indexed``: an 8-bit
 * picture with a palette, its right half BackArt (SDL_image writes no transparency for a palette).
 */
void WritePropArt(const fs::path &pack, const std::string &file, const std::string &hdprop, bool indexed, std::ofstream &index)
{
	fs::create_directories((pack / file).parent_path());
	SDL_Surface *s;
	if (indexed) {
		s = SDL_CreateRGBSurfaceWithFormat(0, 32, 32, 8, SDL_PIXELFORMAT_INDEX8);
		const SDL_Color colours[2] = { BackArt, PropArt };
		SDL_SetPaletteColors(s->format->palette, colours, 0, 2);
		SDL_FillRect(s, nullptr, 0);
		SDL_Rect left { 0, 0, 16, 32 };
		SDL_FillRect(s, &left, 1);
	} else {
		s = SDL_CreateRGBSurfaceWithFormat(0, 32, 32, 32, SDL_PIXELFORMAT_ARGB8888);
		SDL_FillRect(s, nullptr, SDL_MapRGBA(s->format, 0, 0, 0, 0));
		SDL_Rect left { 0, 0, 16, 32 };
		SDL_FillRect(s, &left, SDL_MapRGBA(s->format, PropArt.r, PropArt.g, PropArt.b, 255));
	}
	IMG_SavePNG(s, (pack / file).string().c_str());
	SDL_FreeSurface(s);
	AddPngText(pack / file, "hdprop", hdprop);
	index << "image " << file << " palettes/test.pal\n";
}

/**
 * Draws, on a 64 x 64 surface, the prop of pillar 7 of tileset ``name`` (pillars of 2 rows: the picture's top-left is (0, 0)) at (8..23, 8..23):
 * opaque at x 8..15, transparent at 16..23; and a sprite (4 x 4, art FrontArt) at x 10..13 and one at x 18..21 (y 10..13), before the prop
 * when ``spritesFirst``, else after it. Returns the HD frame (scale 2), and the 8-bit pixel at (11, 11) in ``low``.
 */
SDL_Surface *DrawPropScene(const std::string &name, bool spritesFirst, bool indexed, uint8_t *low = nullptr, const std::string &extra = "", bool keepPack = false)
{
	const fs::path pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n"
		      << extra;
		WriteArt(pack, "sprite/test/a/0.0.png", FrontArt, index);
		WritePropArt(pack, "prop/" + name + "/7.png", "8 8 16 16", indexed, index); // (a tileset of its own: images are known by their file name)
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	if (!hd::Enabled()) return nullptr;
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 64, 64, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	hd::SetTileset(name, 2);
	std::vector<uint8_t> a = Sprite();
	hd::RegisterSpriteList("Test\\A.CL2", 0, ClxSpriteList { a.data() });
	std::array<uint8_t, 256> identity;
	for (int i = 0; i < 256; ++i)
		identity[i] = static_cast<uint8_t>(i);
	const std::array<uint8_t, 16> levels {};
	{
		const Surface out(pal);
		const auto sprites = [&]() {
			ClxDraw(out, { 10, 13 }, ClxSpriteList { a.data() }[0]);
			ClxDraw(out, { 18, 13 }, ClxSpriteList { a.data() }[0]);
		};
		if (spritesFirst) sprites();
		const hd::Prop *prop = hd::PropAt(7, { 5, 5 }, { 0, 0 });
		if (prop != nullptr) hd::DrawProp(out, *prop, { 0, 0 }, levels.data(), identity.data(), 1);
		if (!spritesFirst) sprites();
	}
	if (low != nullptr) *low = static_cast<uint8_t *>(pal->pixels)[11 * pal->pitch + 11];
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	SDL_FreeSurface(pal);
	if (!keepPack) {
		hd::SetTileset("");
		fs::remove_all(pack);
	}
	return frame;
}

TEST(HdTest, APropIsFoundForItsPillarAndTheSquareItStandsOn)
{
	SDL_Surface *frame = DrawPropScene("prop_found", false, false, nullptr, "propfloor prop_found 9-11 13\n", true);
	ASSERT_NE(frame, nullptr);
	SDL_FreeSurface(frame);
	EXPECT_TRUE(hd::HasProps());
	EXPECT_TRUE(hd::PropFloorOnly(7)) << "a prop without keep: its pillar's pieces above its floor are left to it";
	EXPECT_FALSE(hd::PropFloorOnly(8));
	EXPECT_TRUE(hd::PropFloorOnly(9)) << "propfloor, a range";
	EXPECT_TRUE(hd::PropFloorOnly(11));
	EXPECT_FALSE(hd::PropFloorOnly(12));
	EXPECT_TRUE(hd::PropFloorOnly(13));
	ASSERT_EQ(hd::PropFeet().size(), 1U);
	EXPECT_EQ(hd::PropFeet()[0], Displacement(0, 0));
	EXPECT_NE(hd::PropAt(7, { 5, 5 }, { 0, 0 }), nullptr);
	EXPECT_EQ(hd::PropAt(7, { 5, 5 }, { 1, 0 }), nullptr) << "it stands on its own square, not this one";
	EXPECT_EQ(hd::PropAt(9, { 5, 5 }, { 0, 0 }), nullptr) << "floor only, no prop";
	EXPECT_EQ(hd::PropAt(400, { 5, 5 }, { 0, 0 }), nullptr);
	hd::SetTileset("u", 2);
	EXPECT_FALSE(hd::HasProps()) << "another tileset: none";
	EXPECT_EQ(hd::PropAt(7, { 5, 5 }, { 0, 0 }), nullptr);
	hd::SetTileset("");
	fs::remove_all(fs::temp_directory_path() / "devilutionx_hd_prop_found");
}

TEST(HdTest, APropCoversWhatWasDrawnBeforeItAndShowsItWhereItIsTransparent)
{
	uint8_t low = 0;
	SDL_Surface *frame = DrawPropScene("prop_over", true, false, &low);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 2 * 11, 2 * 11), PropArt.r, PropArt.g, PropArt.b, "a sprite behind the prop: covered by it, drawn whole");
	ExpectColor(At(frame, 2 * 9, 2 * 20), PropArt.r, PropArt.g, PropArt.b, "the prop outside any pillar shape");
	ExpectColor(At(frame, 2 * 19, 2 * 11), FrontArt.r, FrontArt.g, FrontArt.b, "where the prop is transparent, the sprite behind it");
	ExpectColor(At(frame, 2 * 30, 2 * 30), Background.r, Background.g, Background.b, "outside it, as it was");
	EXPECT_NE(low, Own) << "the game's own frame shows the prop over the sprite too";
	SDL_FreeSurface(frame);
}

TEST(HdTest, WhatIsDrawnAfterAPropIsDrawnOverIt)
{
	SDL_Surface *frame = DrawPropScene("prop_under", false, false);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 2 * 11, 2 * 11), FrontArt.r, FrontArt.g, FrontArt.b, "a sprite in front of the prop: over it");
	ExpectColor(At(frame, 2 * 9, 2 * 11), PropArt.r, PropArt.g, PropArt.b, "the prop beside it");
	ExpectColor(At(frame, 2 * 19, 2 * 11), FrontArt.r, FrontArt.g, FrontArt.b, "");
	SDL_FreeSurface(frame);
}

TEST(HdTest, AnIndexedPropDrawsAsItsFullColourPicture)
{
	SDL_Surface *frame = DrawPropScene("prop_indexed", true, true);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 2 * 11, 2 * 11), PropArt.r, PropArt.g, PropArt.b, "8-bit picture with a palette: the same");
	ExpectColor(At(frame, 2 * 19, 2 * 11), BackArt.r, BackArt.g, BackArt.b, "its other colour, over the sprite there");
	SDL_FreeSurface(frame);
}

TEST(HdTest, APropHasArtPerPositionAsPillarsHave)
{
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_prop_variant";
	fs::remove_all(pack);
	fs::create_directories(pack / "palettes");
	{
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : Palette())
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\ntileperiod prop_variant 2\n";
		WritePropArt(pack, "prop/prop_variant/7.png", "8 8 16 16", false, index);
		WritePropArt(pack, "prop/prop_variant/7@1-0.png", "4 2 16 16 foot 32 80", false, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());
	hd::SetTileset("prop_variant", 2);
	ASSERT_EQ(hd::PropFeet().size(), 2U) << "the variant stands on the square in front";
	const hd::Prop *own = hd::PropAt(7, { 16, 20 }, { 0, 0 }); // 7@0-0 is not in the pack: its own
	ASSERT_NE(own, nullptr);
	EXPECT_EQ(own->dx, 8);
	EXPECT_EQ(hd::PropAt(7, { 17, 20 }, { 0, 0 }), nullptr) << "at x % 2 = 1, y % 2 = 0 the variant, which stands elsewhere";
	const hd::Prop *variant = hd::PropAt(7, { 17, 20 }, { 1, 1 });
	ASSERT_NE(variant, nullptr);
	EXPECT_EQ(variant->dx, 4);
	EXPECT_EQ(variant->file, "prop/prop_variant/7@1-0.png");
	hd::SetTileset("");
	fs::remove_all(pack);
}

TEST(HdTest, WithoutPropsNothingIsLeftToThem)
{
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_no_props";
	fs::remove_all(pack);
	fs::create_directories(pack / "palettes");
	{
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : Palette())
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteTileArt(pack, "tile/t/7.png", FrontArt, 128, 64, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());
	hd::SetTileset("t", 2);
	EXPECT_FALSE(hd::HasProps()) << "the level draws exactly as before (DrawFloor, DrawCell and DrawDungeon ask this first)";
	EXPECT_FALSE(hd::PropFloorOnly(7));
	EXPECT_TRUE(hd::PropFeet().empty());
	EXPECT_EQ(hd::PropAt(7, { 1, 1 }, { 0, 0 }), nullptr);
	hd::SetTileset("");
	fs::remove_all(pack);
}

TEST(HdTest, AFloorOnlyPillarPutsBackWhatItDrewOutsideItsFloor)
{
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 64, 64, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	{
		const Surface out(pal);
		const hd::FloorOnlyScope floorOnly(out, { 0, 63 });
		SDL_Rect square { 0, 32, 64, 32 };
		SDL_FillRect(pal, &square, Own); // the pillar's bottom pieces: their whole squares
	}
	const auto at = [pal](int x, int y) { return static_cast<uint8_t *>(pal->pixels)[y * pal->pitch + x]; };
	EXPECT_EQ(at(32, 48), Own) << "the floor's centre";
	EXPECT_EQ(at(30, 63), Own) << "its bottom tip";
	EXPECT_EQ(at(1, 33), BackgroundIndex) << "above the diamond, put back";
	EXPECT_EQ(at(62, 62), BackgroundIndex) << "below it, put back";
	EXPECT_EQ(at(5, 20), BackgroundIndex) << "above the square: never touched";
	SDL_FreeSurface(pal);
}

TEST(HdTest, AFloorOnlyPillarDrawsTheRestOfItsDiamondFromItsArt)
{
	// The 1997 art of a prop square may draw only half its floor (the pillars in front drew the rest): drawn as floor only, the whole
	// diamond shows, the half its pieces left from its HD art
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_floor_fill";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\npropfloor f 7\n";
		WriteTileArt(pack, "tile/f/7.png", FrontArt, 128, 128, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 64, 64, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	hd::SetTileset("f", 2); // (a tileset of its own: images are known by their file name across packs)
	EXPECT_TRUE(hd::PropFloorOnly(7));
	std::array<uint8_t, 256> identity;
	for (int i = 0; i < 256; ++i)
		identity[i] = static_cast<uint8_t>(i);
	{
		const Surface out(pal);
		const hd::PillarScope pillar(out, { 0, 63 }, 7, 2);
		const hd::FloorOnlyScope floorOnly(out, { 0, 63 }, identity.data());
		const FullLight light(pal);
		hd::DrawTile(out, light.map(), { 0, 63 }, TileType::Square, 32, MaskType::Solid); // its pieces: the left half of the square only
	}
	const auto low = [pal](int x, int y) { return static_cast<uint8_t *>(pal->pixels)[y * pal->pitch + x]; };
	EXPECT_EQ(low(20, 48), Own) << "its own half (Own: the colour nearest FrontArt)";
	EXPECT_NE(low(44, 48), BackgroundIndex) << "the other half of the diamond: drawn";
	EXPECT_EQ(low(62, 34), BackgroundIndex) << "outside the diamond: as it was";
	EXPECT_EQ(low(1, 33), BackgroundIndex) << "outside the diamond, where its pieces drew: put back";
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 2 * 44, 2 * 48), FrontArt.r, FrontArt.g, FrontArt.b, "the half it didn't draw shows its art");
	ExpectColor(At(frame, 2 * 20, 2 * 48), FrontArt.r, FrontArt.g, FrontArt.b, "its own half too");
	SDL_FreeSurface(frame);
	hd::SetTileset("");
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

TEST(HdTest, FontGlyphsAreGradedPerDrawThroughTextTrns)
{
	// A font glyph ("sprite/fonts/...") drawn through a text-colour TRN is graded once per draw (ShadeDraw), not pixel by pixel.
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_font_grade";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	std::array<SDL_Color, 256> colors = Palette();
	// Greyscale ramp at 192..207, and a gold target ramp at 160..175
	for (int i = 0; i < 16; ++i) {
		const uint8_t v = static_cast<uint8_t>(240 - i * 14);
		colors[192 + i] = { v, v, v, 255 };
		colors[160 + i] = { v, static_cast<uint8_t>(v * 3 / 4), static_cast<uint8_t>(v / 4), 255 };
	}
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/town.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		fs::create_directories(pack / "sprite/fonts/12-00");
		// 8x8 HD glyph: uniform mid-ramp grey (200, 200, 200)
		SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 32, SDL_PIXELFORMAT_ARGB8888);
		SDL_FillRect(s, nullptr, SDL_MapRGBA(s->format, 200, 200, 200, 255));
		IMG_SavePNG(s, (pack / "sprite/fonts/12-00/0.0.png").string().c_str());
		SDL_FreeSurface(s);
		index << "image sprite/fonts/12-00/0.0.png palettes/town.pal\n";
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 16, 16, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 0);
	hd::SetTarget(pal);
	const Surface out(pal);

	// 4x4 sprite with left half = 192 (bright), right half = 200 (darker)
	std::vector<uint8_t> data = { 1, 0, 0, 0, 12, 0, 0, 0, 38, 0, 0, 0, 6, 0, 4, 0, 4, 0 };
	for (int row = 0; row < 4; ++row)
		data.insert(data.end(), { 0xFC, 192, 192, 200, 200 });
	const ClxSpriteList list(data.data());
	hd::RegisterSpriteList("fonts\\12-00.clx", 0, list);

	std::array<uint8_t, 256> goldTrn;
	for (int i = 0; i < 256; ++i)
		goldTrn[i] = static_cast<uint8_t>(i);
	for (int i = 0; i < 16; ++i)
		goldTrn[192 + i] = static_cast<uint8_t>(160 + i);

	ClxDrawTRN(out, { 4, 7 }, list[0], goldTrn.data());
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	ASSERT_NE(frame, nullptr);
	// Both left and right halves of the uniform HD glyph must receive the SAME gold grade (per-draw, not per-pixel!)
	const SDL_Color leftPx = At(frame, 2 * 4 + 1, 2 * 4 + 1);
	const SDL_Color rightPx = At(frame, 2 * 7 + 1, 2 * 4 + 1);
	EXPECT_EQ(leftPx.r, rightPx.r);
	EXPECT_EQ(leftPx.g, rightPx.g);
	EXPECT_EQ(leftPx.b, rightPx.b);
	EXPECT_GT(leftPx.r, leftPx.g);
	EXPECT_GT(leftPx.g, leftPx.b);
	SDL_FreeSurface(frame);
	hd::ForgetSprites(data.data());
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

TEST(HdTest, OutlinedFontGlyphDrawsSmoothOutlineFromHdAlpha)
{
	// Outlined font glyphs generate their black outline from the HD glyph's alpha channel, extending up to 1 original pixel around it.
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_font_outline";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	std::array<SDL_Color, 256> colors = Palette();
	colors[1] = { 120, 120, 120, 255 }; // mid-grey background
	colors[192] = { 240, 240, 240, 255 };
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/town.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		fs::create_directories(pack / "sprite/fonts/24-00");
		// 8x8 HD glyph (scale 2 over 4x4): solid white 8x8 so outline extends 1 original px (2 HD px) outside on all sides
		SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 32, SDL_PIXELFORMAT_ARGB8888);
		SDL_FillRect(s, nullptr, SDL_MapRGBA(s->format, 240, 240, 240, 255));
		IMG_SavePNG(s, (pack / "sprite/fonts/24-00/0.0.png").string().c_str());
		SDL_FreeSurface(s);
		index << "image sprite/fonts/24-00/0.0.png palettes/town.pal\n";
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 16, 16, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 1); // grey background
	hd::SetTarget(pal);
	const Surface out(pal);

	std::vector<uint8_t> data = { 1, 0, 0, 0, 12, 0, 0, 0, 38, 0, 0, 0, 6, 0, 4, 0, 4, 0 };
	for (int row = 0; row < 4; ++row)
		data.insert(data.end(), { 0xFC, 192, 192, 192, 192 });
	const ClxSpriteList list(data.data());
	hd::RegisterSpriteList("fonts\\24-00.clx", 0, list);

	{
		const hd::OutlineScope hdOutline(out, list[0], true);
		EXPECT_TRUE(hdOutline.active());
		ClxDraw(out, { 6, 9 }, list[0]); // top-left at (6, 6), covers [6..9] x [6..9]
	}
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	ASSERT_NE(frame, nullptr);
	// Inside glyph (6..9, 6..9) -> HD [12..19, 12..19]: white
	ExpectColor(At(frame, 14, 14), 240, 240, 240, "inside glyph");
	// 1 HD px left of glyph edge (x = 11, y = 14): black outline from HD alpha
	ExpectColor(At(frame, 11, 14), 0, 0, 0, "HD-alpha outline just left of glyph");
	// 1 HD px right of glyph edge (x = 20, y = 14): black outline from HD alpha
	ExpectColor(At(frame, 20, 14), 0, 0, 0, "HD-alpha outline just right of glyph");
	// Farther outside (x = 8, y = 14): untouched grey background
	ExpectColor(At(frame, 8, 14), 120, 120, 120, "background outside outline");
	SDL_FreeSurface(frame);
	hd::ForgetSprites(data.data());
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

TEST(HdTest, DimnessGradingIsAchromaticAndPitchBlackStaysBlack)
{
	// Warm/brown sprite dimmed through a light table must dim achromatically (neutral HD steel stays neutral, no blue/cyan pop),
	// and a pitch-black sprite (live == 0 even when ref_B < 16) must grade strictly to black (0, 0, 0).
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_dimness_achromatic";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	std::array<SDL_Color, 256> colors = Palette();
	colors[0] = { 0, 0, 0, 255 };
	// Warm brown ramp (R > G > B, with B < 16 on dark entries)
	colors[50] = { 180, 120, 40, 255 };
	colors[51] = { 140, 90, 20, 255 };
	colors[52] = { 90, 55, 8, 255 };
	colors[53] = { 50, 30, 4, 255 };
	// Dimmed equivalents: R drops much more than B (the exact pattern that triggered per-channel blue pops)
	colors[60] = { 60, 45, 25, 255 };
	colors[61] = { 35, 28, 12, 255 };
	colors[62] = { 15, 12, 4, 255 };
	colors[63] = { 0, 0, 0, 255 };
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		fs::create_directories(pack / "sprite/monsters/skel");
		// 8x8 HD sprite: left half neutral steel (180,180,180), right half bright blue (40,80,220) to expose dark-channel scale=1 bugs
		SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 32, SDL_PIXELFORMAT_ARGB8888);
		SDL_Rect left { 0, 0, 4, 8 };
		SDL_Rect right { 4, 0, 4, 8 };
		SDL_FillRect(s, &left, SDL_MapRGBA(s->format, 180, 180, 180, 255));
		SDL_FillRect(s, &right, SDL_MapRGBA(s->format, 40, 80, 220, 255));
		IMG_SavePNG(s, (pack / "sprite/monsters/skel/0.0.png").string().c_str());
		SDL_FreeSurface(s);
		index << "image sprite/monsters/skel/0.0.png palettes/test.pal\n";
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 24, 12, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 0);
	hd::SetTarget(pal);
	const Surface out(pal);

	std::array<uint8_t, 512> lightTables;
	for (int i = 0; i < 256; ++i) {
		lightTables[i] = static_cast<uint8_t>(i);
		lightTables[256 + i] = 0; // pitch black light level
	}
	lightTables[50] = 60;
	lightTables[51] = 61;
	lightTables[52] = 62;
	lightTables[53] = 63;
	hd::SetLightTables(lightTables.data(), lightTables.size());

	// 4x4 sprite with indices 50..53
	std::vector<uint8_t> data = { 1, 0, 0, 0, 12, 0, 0, 0, 38, 0, 0, 0, 6, 0, 4, 0, 4, 0 };
	for (int row = 0; row < 4; ++row)
		data.insert(data.end(), { 0xFC, 50, 51, 52, 53 });
	const ClxSpriteList list(data.data());
	hd::RegisterSpriteList("monsters\\skel.cl2", 0, list);

	// Draw 1: dimmed warm sprite at (2, 7)
	ClxDrawTRN(out, { 2, 7 }, list[0], &lightTables[0]);
	// Draw 2: pitch-black sprite at (12, 7)
	ClxDrawTRN(out, { 12, 7 }, list[0], &lightTables[256]);
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	ASSERT_NE(frame, nullptr);

	// Neutral steel on dimmed sprite must stay strictly achromatic (r == g == b) and dimmer than 180
	const SDL_Color steel = At(frame, 2 * 2 + 1, 2 * 4 + 1);
	EXPECT_EQ(steel.r, steel.g) << "neutral steel must not shift hue when dimmed";
	EXPECT_EQ(steel.g, steel.b) << "neutral steel must not shift hue when dimmed";
	EXPECT_GT(steel.r, 0);
	EXPECT_LT(steel.r, 180);

	// Pitch-black sprite must be strictly (0, 0, 0) even on bright-blue HD pixels
	ExpectColor(At(frame, 2 * 14 + 1, 2 * 4 + 1), 0, 0, 0, "pitch-black sprite stays pure black");

	SDL_FreeSurface(frame);
	hd::SetLightTables(nullptr, 0);
	hd::ForgetSprites(data.data());
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

TEST(HdTest, DroppedItemOutlineUsesSwapArtColorAndSkipsShadow)
{
	// Dropped item pickup/hover outline uses the swapped item's HD alpha, draws in the requested palette color,
	// and excludes pure-black baked shadow pixels.
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_item_outline";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	std::array<SDL_Color, 256> colors = Palette();
	colors[1] = { 80, 80, 80, 255 };    // floor background
	colors[40] = { 255, 220, 60, 255 }; // gold hover outline color
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		fs::create_directories(pack / "sprite/items/goldflip@c006");
		// 8x8 HD sprite over 4x4: top 4 HD rows = gold item (220,180,40), bottom 4 HD rows = baked black shadow (0,0,0,a=255)
		SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 32, SDL_PIXELFORMAT_ARGB8888);
		SDL_Rect top { 0, 0, 8, 4 };
		SDL_Rect bot { 0, 4, 8, 4 };
		SDL_FillRect(s, &top, SDL_MapRGBA(s->format, 220, 180, 40, 255));
		SDL_FillRect(s, &bot, SDL_MapRGBA(s->format, 0, 0, 0, 255));
		IMG_SavePNG(s, (pack / "sprite/items/goldflip@c006/0.0.png").string().c_str());
		SDL_FreeSurface(s);
		index << "image sprite/items/goldflip@c006/0.0.png palettes/test.pal\n";
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 16, 16, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 1);
	hd::SetTarget(pal);
	const Surface out(pal);

	std::vector<uint8_t> data = Sprite();
	const ClxSpriteList list(data.data());
	hd::RegisterSpriteList("items\\goldflip.cel", 0, list);

	{
		const hd::ItemGraphic itemGraphic(6);
		const hd::OutlineScope hdOutline(out, list[0], true, 40, /*skipShadow=*/true);
		EXPECT_TRUE(hdOutline.active());
		ClxDraw(out, { 6, 9 }, list[0]); // covers [6..9] x [6..9] -> HD [12..19] x [12..19]
	}
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	ASSERT_NE(frame, nullptr);

	// 1 HD px above top of item (x=15, y=11): gold outline
	ExpectColor(At(frame, 15, 11), 255, 220, 60, "colored outline above item body");
	// 1 HD px below bottom of baked shadow (x=15, y=20): untouched floor background (NO outline around shadow!)
	ExpectColor(At(frame, 15, 20), 80, 80, 80, "no outline below baked shadow");
	// 1 HD px left of baked shadow's bottom row (x=11, y=19): untouched floor background
	ExpectColor(At(frame, 11, 19), 80, 80, 80, "no outline beside baked shadow");

	SDL_FreeSurface(frame);
	hd::ForgetSprites(data.data());
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

TEST(HdTest, SwappedMonsterOutlineTracesSwappedModelNotBaseSprite)
{
	// A swapped monster (e.g. Toad Demon fat@fatb vs Overlord fat) traces its swapped HD art's alpha, not the base model.
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_monster_swap_outline";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	std::array<SDL_Color, 256> colors = Palette();
	colors[1] = { 70, 70, 70, 255 };   // floor background
	colors[41] = { 240, 60, 60, 255 }; // red monster hover outline
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		fs::create_directories(pack / "sprite/monsters/fat/fatn");
		fs::create_directories(pack / "sprite/monsters/fat/fatn@fatb");
		// Base Overlord fills whole 8x8; swapped Toad Demon fills ONLY right half (x=4..7)
		SDL_Surface *base = SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 32, SDL_PIXELFORMAT_ARGB8888);
		SDL_FillRect(base, nullptr, SDL_MapRGBA(base->format, 120, 120, 120, 255));
		IMG_SavePNG(base, (pack / "sprite/monsters/fat/fatn/0.0.png").string().c_str());
		SDL_FreeSurface(base);

		SDL_Surface *swap = SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 32, SDL_PIXELFORMAT_ARGB8888);
		SDL_FillRect(swap, nullptr, SDL_MapRGBA(swap->format, 0, 0, 0, 0));
		SDL_Rect right { 4, 0, 4, 8 };
		SDL_FillRect(swap, &right, SDL_MapRGBA(swap->format, 80, 180, 80, 255));
		IMG_SavePNG(swap, (pack / "sprite/monsters/fat/fatn@fatb/0.0.png").string().c_str());
		SDL_FreeSurface(swap);

		index << "image sprite/monsters/fat/fatn/0.0.png palettes/test.pal\n";
		index << "image sprite/monsters/fat/fatn@fatb/0.0.png palettes/test.pal\n";
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 16, 16, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 1);
	hd::SetTarget(pal);
	const Surface out(pal);

	std::vector<uint8_t> data = Sprite();
	const ClxSpriteList list(data.data());
	hd::RegisterSpriteList("monsters\\fat\\fatn.cl2", 0, list);
	std::array<uint8_t, 256> fatbTrn;
	for (int i = 0; i < 256; ++i)
		fatbTrn[i] = static_cast<uint8_t>(i);
	fatbTrn[Own] = Swapped;
	{
		const hd::NamedRecolour swap("fatb");
		ClxApplyTrans(list, fatbTrn.data());
	}

	{
		const hd::OutlineScope hdOutline(out, list[0], true, 41, /*skipShadow=*/true);
		EXPECT_TRUE(hdOutline.active());
		ClxDraw(out, { 6, 9 }, list[0]); // HD [12..19] x [12..19]; Toad Demon body is at HD x=16..19
	}
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	ASSERT_NE(frame, nullptr);

	// 1 HD px left of Toad Demon's body (x=15, y=15): red outline
	ExpectColor(At(frame, 15, 15), 240, 60, 60, "red outline hugs swapped Toad Demon's left edge");
	// 1 HD px left of base Overlord's edge (x=11, y=15): untouched background (NO base Overlord outline!)
	ExpectColor(At(frame, 11, 15), 70, 70, 70, "no outline at base Overlord's left edge");

	SDL_FreeSurface(frame);
	hd::ForgetSprites(data.data());
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

/** A ``w`` x ``h`` ARGB picture, all transparent, and a rectangle of one colour in it. */
struct Picture {
	int w, h;
	std::vector<uint32_t> px;
	Picture(int width, int height)
	    : w(width)
	    , h(height)
	    , px(static_cast<size_t>(width) * height, 0)
	{
	}
	void Fill(int x0, int y0, int x1, int y1, uint32_t argb) // [x0, x1) x [y0, y1)
	{
		for (int y = y0; y < y1; ++y)
			for (int x = x0; x < x1; ++x)
				px[static_cast<size_t>(y) * w + x] = argb;
	}
	/** The outline's alpha at picture pixel (x, y) (the mask is padded by ``scale``). */
	static uint8_t At(const std::vector<uint8_t> &mask, const Picture &p, int scale, int x, int y)
	{
		return mask[static_cast<size_t>(y + scale) * (p.w + 2 * scale) + (x + scale)];
	}
};
constexpr uint32_t PicGrey = 0xFF808080U;
constexpr uint32_t PicBlack = 0xFF000000U;

TEST(HdTest, OutlineStaysOutOfDarkCrevicesJoinedToTheShadow)
{
	// Peter 2026-12-01: "monster highlights continue to have crevices". The baked ground shadow is opaque pure black, and so is the
	// figure's darkest shading; a black crease running down to the feet joined the shadow, the shadow was flooded as "outside", and the
	// outline ran up the crease into the figure. PicBlack within the coloured figure is the figure's.
	constexpr int Scale = 4;
	Picture p(64, 64);
	p.Fill(16, 8, 48, 48, PicGrey);   // the figure
	p.Fill(30, 20, 34, 48, PicBlack); // a dark crease down to its feet
	p.Fill(2, 48, 48, 60, PicBlack);  // its ground shadow, touching the feet
	const std::vector<uint8_t> mask = hd::OutlineMask(p.px.data(), p.w, p.h, Scale, /*skipShadow=*/true);
	ASSERT_EQ(mask.size(), static_cast<size_t>(p.w + 2 * Scale) * (p.h + 2 * Scale));
	EXPECT_EQ(Picture::At(mask, p, Scale, 31, 30), 0) << "no outline inside the crease";
	EXPECT_EQ(Picture::At(mask, p, Scale, 32, 46), 0) << "no outline at the crease's foot";
	EXPECT_EQ(Picture::At(mask, p, Scale, 32, 8), 0) << "no outline on the figure";
	EXPECT_GT(Picture::At(mask, p, Scale, 32, 6), 200) << "outline above the figure";
	EXPECT_GT(Picture::At(mask, p, Scale, 14, 30), 200) << "outline left of the figure";
	EXPECT_GT(Picture::At(mask, p, Scale, 20, 49), 200) << "outline over the shadow, along the feet";
	EXPECT_EQ(Picture::At(mask, p, Scale, 4, 60), 0) << "no outline round the shadow";
	EXPECT_EQ(Picture::At(mask, p, Scale, 4, 50), 0) << "no outline on the shadow away from the figure";
}

TEST(HdTest, OutlineBridgesNarrowGapsAndRingsOnlyLargeHoles)
{
	// Enclosed transparent holes were filled solid with the outline colour (a red blob between an arm and the body); notches drew the
	// outline into the figure. Holes of (8 scale)^2 pixels or more are outlined like the outside, smaller ones and narrow gaps are left alone.
	constexpr int Scale = 4;
	Picture p(120, 90);
	p.Fill(10, 10, 110, 80, PicGrey);
	p.Fill(20, 20, 26, 26, 0); // a small hole (36 px)
	p.Fill(50, 20, 95, 70, 0); // a large hole (2250 px)
	p.Fill(30, 74, 34, 80, 0); // a notch, 4 px wide, from the bottom edge
	p.Fill(10, 40, 16, 44, 0); // a notch from the left edge
	const std::vector<uint8_t> mask = hd::OutlineMask(p.px.data(), p.w, p.h, Scale, /*skipShadow=*/true);
	EXPECT_EQ(Picture::At(mask, p, Scale, 22, 22), 0) << "small hole: no outline in it";
	EXPECT_EQ(Picture::At(mask, p, Scale, 31, 77), 0) << "notch: no outline in it";
	EXPECT_EQ(Picture::At(mask, p, Scale, 12, 42), 0) << "left notch: no outline in it";
	EXPECT_GT(Picture::At(mask, p, Scale, 51, 40), 200) << "large hole: outlined along its edge";
	EXPECT_GT(Picture::At(mask, p, Scale, 72, 21), 200) << "large hole: outlined along its top";
	EXPECT_EQ(Picture::At(mask, p, Scale, 72, 45), 0) << "large hole: clear in its middle";
	EXPECT_GT(Picture::At(mask, p, Scale, 31, 81), 200) << "outline below the figure, across the notch";
	EXPECT_EQ(Picture::At(mask, p, Scale, 60, 45), 0) << "nothing on the figure";
}

TEST(HdTest, GlyphOutlineRingsEveryHole)
{
	// Without skipShadow (font glyphs) every transparent pixel is outside: the counter of an "o" gets its outline, black stays the glyph's
	constexpr int Scale = 2;
	Picture p(20, 20);
	p.Fill(4, 4, 16, 16, PicBlack);
	p.Fill(9, 9, 11, 11, 0);
	const std::vector<uint8_t> mask = hd::OutlineMask(p.px.data(), p.w, p.h, Scale, /*skipShadow=*/false);
	EXPECT_GT(Picture::At(mask, p, Scale, 9, 9), 200) << "the counter is outlined";
	EXPECT_GT(Picture::At(mask, p, Scale, 3, 10), 200) << "outline left of the glyph";
	EXPECT_EQ(Picture::At(mask, p, Scale, 6, 6), 0) << "no outline on the glyph (black is not a shadow here)";
	EXPECT_EQ(Picture::At(mask, p, Scale, 0, 0) == 0 ? 0 : 1, 0) << "nothing far from the glyph";
}

TEST(HdTest, OutlineEmptyPictureIsClear)
{
	Picture p(8, 8);
	const std::vector<uint8_t> mask = hd::OutlineMask(p.px.data(), p.w, p.h, 2, true);
	ASSERT_EQ(mask.size(), static_cast<size_t>(12 * 12));
	EXPECT_TRUE(std::all_of(mask.begin(), mask.end(), [](uint8_t v) { return v == 0; }));
}

TEST(HdTest, HoveredMonsterOutlineStaysOutOfItsDarkCrease)
{
	// End to end: a hovered monster whose black crease joins its baked shadow shows the crease black, not in the outline colour
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_monster_crease_outline";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	std::array<SDL_Color, 256> colors = Palette();
	colors[1] = { 70, 70, 70, 255 };   // floor background
	colors[41] = { 240, 60, 60, 255 }; // red monster hover outline
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 4\n";
		fs::create_directories(pack / "sprite/monsters/crease");
		// 16x16 HD over the 4x4 sprite: the figure in rows 0-9 with a black crease at x 7-8 from row 3 down, the shadow in rows 10-15
		SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 16, 16, 32, SDL_PIXELFORMAT_ARGB8888);
		SDL_FillRect(s, nullptr, SDL_MapRGBA(s->format, 0, 0, 0, 255));
		SDL_Rect figure { 0, 0, 16, 10 };
		SDL_FillRect(s, &figure, SDL_MapRGBA(s->format, 150, 150, 150, 255));
		SDL_Rect crease { 7, 3, 2, 7 };
		SDL_FillRect(s, &crease, SDL_MapRGBA(s->format, 0, 0, 0, 255));
		IMG_SavePNG(s, (pack / "sprite/monsters/crease/0.0.png").string().c_str());
		SDL_FreeSurface(s);
		index << "image sprite/monsters/crease/0.0.png palettes/test.pal\n";
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 16, 16, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 1);
	hd::SetTarget(pal);
	const Surface out(pal);

	std::vector<uint8_t> data = Sprite();
	const ClxSpriteList list(data.data());
	hd::RegisterSpriteList("monsters\\crease.cl2", 0, list);
	{
		const hd::OutlineScope hdOutline(out, list[0], true, 41, /*skipShadow=*/true);
		EXPECT_TRUE(hdOutline.active());
		ClxDraw(out, { 6, 9 }, list[0]); // HD [24..39] x [24..39]
	}
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	ASSERT_NE(frame, nullptr);

	ExpectColor(At(frame, 24 + 7, 24 + 6), 0, 0, 0, "the crease stays black");
	ExpectColor(At(frame, 24 + 8, 24 + 9), 0, 0, 0, "the crease's foot stays black");
	ExpectColor(At(frame, 24 + 7, 23), 240, 60, 60, "red outline above the monster");

	SDL_FreeSurface(frame);
	hd::ForgetSprites(data.data());
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

TEST(HdTest, HoveredMonsterArtFillsItsOwnFootprintGaps)
{
	// A hovered monster's HD art reached past the original sprite's pixels only as far as the outline ring: the figure's own blocks where the
	// 1997 sprite had no pixel (its pose differs) showed the floor in 1x blocks while hovered. The art's own blocks extend it too.
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_monster_hover_gaps";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	std::array<SDL_Color, 256> colors = Palette();
	colors[1] = { 70, 70, 70, 255 };   // floor background
	colors[41] = { 240, 60, 60, 255 }; // red monster hover outline
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteArt(pack, "sprite/monsters/gappy/0.0.png", { 150, 150, 150, 255 }, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 16, 16, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 1);
	hd::SetTarget(pal);
	const Surface out(pal);

	// The 4x4 sprite with a 2x2 hole in its middle (rows 1 and 2: Own, two transparent, Own); its HD art covers all of it
	std::vector<uint8_t> data = { 1, 0, 0, 0, 12, 0, 0, 0, 38, 0, 0, 0, 6, 0, 4, 0, 4, 0 };
	data.insert(data.end(), { 0xFC, Own, Own, Own, Own });
	for (int row = 0; row < 2; ++row)
		data.insert(data.end(), { 0xFF, Own, 0x02, 0xFF, Own });
	data.insert(data.end(), { 0xFC, Own, Own, Own, Own });
	const ClxSpriteList list(data.data());
	hd::RegisterSpriteList("monsters\\gappy.cl2", 0, list);
	{
		const hd::OutlineScope hdOutline(out, list[0], true, 41, /*skipShadow=*/true);
		EXPECT_TRUE(hdOutline.active());
		ClxDraw(out, { 6, 9 }, list[0]); // [6..9] x [6..9], the hole [7..8] x [7..8]: HD [14..17] x [14..17]
	}
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	ASSERT_NE(frame, nullptr);

	ExpectColor(At(frame, 15, 15), 150, 150, 150, "the art fills the sprite's hole");
	ExpectColor(At(frame, 16, 17), 150, 150, 150, "the art fills the sprite's hole");
	ExpectColor(At(frame, 15, 11), 240, 60, 60, "outline above the monster");

	SDL_FreeSurface(frame);
	hd::ForgetSprites(data.data());
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

TEST(HdTest, BundledClxUiPathsResolveWithoutAssetsPrefixAndLowercase)
{
	// Bundled CLX files loaded via LoadClx/LoadOptionalClx (e.g. "data\\stash.clx", "ui_art\\mainmenuw.clx", "data\\tabBtnUp.clx")
	// register under "sprite/data/stash/0.0.png", "sprite/ui_art/mainmenuw/0.0.png", and "sprite/data/tabbtnup/0.0.png" (lowercased, no assets/ prefix).
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_clx_ui_paths";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteArt(pack, "sprite/data/stash/0.0.png", { 20, 180, 200, 255 }, index);
		WriteArt(pack, "sprite/ui_art/mainmenuw/0.0.png", { 200, 140, 20, 255 }, index);
		WriteArt(pack, "sprite/data/tabbtnup/0.0.png", { 180, 40, 200, 255 }, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 24, 8, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 0);
	hd::SetTarget(pal);
	const Surface out(pal);

	std::vector<uint8_t> d1 = Sprite(), d2 = Sprite(), d3 = Sprite();
	const ClxSpriteList l1(d1.data()), l2(d2.data()), l3(d3.data());
	hd::RegisterSpriteList("data\\stash.clx", 0, l1);
	hd::RegisterSpriteList("ui_art\\mainmenuw.clx", 0, l2);
	hd::RegisterSpriteList("data\\tabBtnUp.clx", 0, l3);

	ClxDraw(out, { 2, 5 }, l1[0]);
	ClxDraw(out, { 10, 5 }, l2[0]);
	ClxDraw(out, { 18, 5 }, l3[0]);
	hd::Present(nullptr, pal);

	SDL_Surface *frame = LoadFrame(dump);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 2 * 3, 2 * 3), 20, 180, 200, "data\\stash.clx -> sprite/data/stash/0.0.png");
	ExpectColor(At(frame, 2 * 11, 2 * 3), 200, 140, 20, "ui_art\\mainmenuw.clx -> sprite/ui_art/mainmenuw/0.0.png");
	ExpectColor(At(frame, 2 * 19, 2 * 3), 180, 40, 200, "data\\tabBtnUp.clx -> sprite/data/tabbtnup/0.0.png");
	SDL_FreeSurface(frame);

	hd::ForgetSprites(d1.data());
	hd::ForgetSprites(d2.data());
	hd::ForgetSprites(d3.data());
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

// ---------------------------------------------------------------- HD pack archives (.hdpk, tools/hdpak.py)

/** One file of a test archive: ``blob`` as the archive keeps it (see tools/hdpak.py for the codecs). */
struct ArchiveFile {
	std::string name;
	uint8_t codec;
	std::vector<uint8_t> blob;
	uint32_t raw;
	std::string meta;
};

void Put16(std::vector<uint8_t> &v, uint32_t x)
{
	v.push_back(static_cast<uint8_t>(x));
	v.push_back(static_cast<uint8_t>(x >> 8));
}

void Put32(std::vector<uint8_t> &v, uint32_t x)
{
	for (int i = 0; i < 4; ++i)
		v.push_back(static_cast<uint8_t>(x >> (8 * i)));
}

void Put64(std::vector<uint8_t> &v, uint64_t x)
{
	Put32(v, static_cast<uint32_t>(x));
	Put32(v, static_cast<uint32_t>(x >> 32));
}

std::vector<uint8_t> Deflated(const std::vector<uint8_t> &raw)
{
	uLongf size = compressBound(static_cast<uLong>(raw.size()));
	std::vector<uint8_t> out(size);
	compress2(out.data(), &size, raw.data(), static_cast<uLong>(raw.size()), 6);
	out.resize(size);
	return out;
}

ArchiveFile ZlibFile(const std::string &name, const std::string &text)
{
	const std::vector<uint8_t> raw(text.begin(), text.end());
	return { name, 1, Deflated(raw), static_cast<uint32_t>(raw.size()), {} };
}

/** An img8 image of ``argb`` (0xAARRGGBB, rows top to bottom). */
ArchiveFile Img8File(const std::string &name, uint32_t w, uint32_t h, const std::vector<uint32_t> &argb, const std::string &meta = {})
{
	std::vector<uint32_t> colours;
	std::vector<uint8_t> indices;
	for (const uint32_t c : argb) {
		auto it = std::find(colours.begin(), colours.end(), c);
		if (it == colours.end()) it = colours.insert(colours.end(), c);
		indices.push_back(static_cast<uint8_t>(it - colours.begin()));
	}
	std::vector<uint8_t> raw;
	Put32(raw, w);
	Put32(raw, h);
	Put16(raw, static_cast<uint32_t>(colours.size()));
	Put16(raw, 0);
	for (const uint32_t c : colours)
		Put32(raw, c);
	raw.insert(raw.end(), indices.begin(), indices.end());
	return { name, 2, Deflated(raw), static_cast<uint32_t>(raw.size()), meta };
}

/** 8 x 8 of one opaque colour, as img8. */
ArchiveFile SolidArt(const std::string &name, SDL_Color c)
{
	return Img8File(name, 8, 8, std::vector<uint32_t>(64, 0xFF000000U | (c.r << 16) | (c.g << 8) | c.b));
}

/** 8 x 8 of one opaque colour, as a PNG kept as it is. */
ArchiveFile StoredPng(const std::string &name, SDL_Color c, const fs::path &scratch)
{
	const fs::path file = scratch / "stored.png";
	WritePicture(file, c);
	std::ifstream in(file, std::ios::binary);
	std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	const auto size = static_cast<uint32_t>(bytes.size());
	return { name, 0, std::move(bytes), size, {} };
}

ArchiveFile Removed(const std::string &name)
{
	return { name, 255, {}, 0, {} };
}

ArchiveFile TestPalette()
{
	std::vector<uint8_t> raw;
	for (const SDL_Color &c : Palette())
		raw.insert(raw.end(), { c.r, c.g, c.b });
	return { "palettes/test.pal", 0, raw, static_cast<uint32_t>(raw.size()), {} };
}

/**
 * Appends ``files`` and an index of exactly them to the archive ``path`` (made when missing), then points header slot ``slot`` at that index
 * as ``generation``: what tools/hdpak.py does for a spot rewrite (it lists the entries it keeps as well).
 */
void WriteArchive(const fs::path &path, std::vector<ArchiveFile> files, uint32_t generation = 1, int slot = 0)
{
	std::vector<uint8_t> data;
	{
		std::ifstream in(path, std::ios::binary);
		if (in) data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	}
	if (data.size() < 128) data.resize(128, 0);
	const auto split = [](const std::string &name) {
		const size_t slash = name.rfind('/');
		return slash == std::string::npos ? std::make_pair(std::string(), name) : std::make_pair(name.substr(0, slash), name.substr(slash + 1));
	};
	std::sort(files.begin(), files.end(), [&](const ArchiveFile &a, const ArchiveFile &b) { return split(a.name) < split(b.name); });
	std::string strings;
	std::vector<uint8_t> dirs, records;
	uint32_t dirCount = 0;
	std::string dir = "\x01"; // none yet
	size_t dirAt = 0;
	for (uint32_t i = 0; i < files.size(); ++i) {
		const ArchiveFile &f = files[i];
		const auto [d, leaf] = split(f.name);
		if (d != dir) {
			dir = d;
			dirAt = dirs.size();
			Put32(dirs, static_cast<uint32_t>(strings.size()));
			Put32(dirs, static_cast<uint32_t>(d.size()));
			Put32(dirs, i);
			Put32(dirs, 0);
			strings += d;
			++dirCount;
		}
		const uint32_t count = dirs[dirAt + 12] + 1U; // (fewer than 256 a folder here)
		dirs[dirAt + 12] = static_cast<uint8_t>(count);
		const uint64_t offset = data.size();
		data.insert(data.end(), f.blob.begin(), f.blob.end());
		Put32(records, static_cast<uint32_t>(strings.size()));
		Put16(records, static_cast<uint32_t>(leaf.size()));
		strings += leaf;
		records.push_back(f.codec);
		records.push_back(0);
		Put64(records, offset);
		Put32(records, static_cast<uint32_t>(f.blob.size()));
		Put32(records, f.raw);
		Put32(records, static_cast<uint32_t>(strings.size()));
		Put32(records, static_cast<uint32_t>(f.meta.size()));
		strings += f.meta;
	}
	std::vector<uint8_t> index;
	Put32(index, dirCount);
	Put32(index, static_cast<uint32_t>(files.size()));
	Put32(index, static_cast<uint32_t>(strings.size()));
	Put32(index, 0);
	index.insert(index.end(), dirs.begin(), dirs.end());
	index.insert(index.end(), records.begin(), records.end());
	index.insert(index.end(), strings.begin(), strings.end());
	const std::vector<uint8_t> packed = Deflated(index);
	const uint64_t indexAt = data.size();
	data.insert(data.end(), packed.begin(), packed.end());
	std::vector<uint8_t> head = { 'H', 'D', 'P', 'K', '\r', '\n', 0x1a, '\n' };
	Put32(head, 1);
	Put32(head, generation);
	Put64(head, indexAt);
	Put32(head, static_cast<uint32_t>(packed.size()));
	Put32(head, static_cast<uint32_t>(index.size()));
	head.resize(60, 0);
	Put32(head, static_cast<uint32_t>(crc32(0, head.data(), 60)));
	std::copy(head.begin(), head.end(), data.begin() + slot * 64);
	std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
}

/** Draws one 4x4 sprite of each of ``files`` side by side at scale 2 and gives back the HD frame (16 pixels a sprite). */
std::vector<uint32_t> DrawEach(const fs::path &dump, const std::vector<std::string> &files)
{
	const std::array<SDL_Color, 256> colors = Palette();
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, static_cast<int>(files.size()) * 8, 8, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 0);
	hd::SetTarget(pal);
	const Surface out(pal);
	hd::ForgetView(out);
	std::vector<OwnedClxSpriteList> sprites;
	for (size_t i = 0; i < files.size(); ++i) {
		sprites.push_back(Owned(Sprite()));
		hd::RegisterSpriteList(files[i], 0, sprites.back());
		ClxDraw(out, { static_cast<int>(i) * 8, 3 }, sprites.back()[0]);
	}
	hd::RequestDump("each");
	hd::Present(nullptr, pal);
	SDL_FreeSurface(pal);
	return DumpedFrame(dump, "each");
}

void ExpectPixel(const std::vector<uint32_t> &frame, size_t width, size_t x, int r, int g, int b, const char *what)
{
	ASSERT_LT(2 * width + x, frame.size()) << what;
	const uint32_t c = frame[2 * width + x];
	EXPECT_EQ(static_cast<int>((c >> 16) & 0xFF), r) << what;
	EXPECT_EQ(static_cast<int>((c >> 8) & 0xFF), g) << what;
	EXPECT_EQ(static_cast<int>(c & 0xFF), b) << what;
}

TEST(HdTest, APackCanBeOneArchive)
{
	const fs::path dir = fs::temp_directory_path() / "devilutionx_hd_archive";
	const fs::path dump = dir / "dump";
	fs::remove_all(dir);
	fs::create_directories(dump);
	const fs::path archive = dir / "pack.hdpk";
	WriteArchive(archive,
	    { ZlibFile("hd.txt", "scale 2\nlayers layers\n"
	                         "image sprite/arc/img8/0.0.png palettes/test.pal\n"
	                         "image sprite/arc/stored/0.0.png palettes/test.pal\n"
	                         "image sprite/plrgfx/sorcerer/sms/smsat/0.0.png palettes/test.pal\n"),
	        TestPalette(),
	        SolidArt("sprite/arc/img8/0.0.png", { 120, 60, 60 }),
	        StoredPng("sprite/arc/stored/0.0.png", { 60, 120, 60 }, dir),
	        SolidArt("sprite/plrgfx/sorcerer/sms/smsat/0.0.png", { 90, 90, 90 }),
	        ZlibFile("layers/c057/render.json", R"({"sprites": {"plrgfx/sorcerer/sms/smsat": {"dirs": [0, 1, 2, 3, 4, 5, 6, 7], "frames": 1}}})"),
	        SolidArt("layers/c057/plrgfx/sorcerer/sms/smsat/0.0.png", { 60, 60, 120 }),
	        SolidArt("layers/c058/plrgfx/sorcerer/sms/smsat/0.0.png", { 30, 30, 30 }) }); // unfinished: no render.json
	fs::remove(dir / "stored.png");
	WritePicture(dir / "sprite/arc/img8/0.0.png", { 250, 250, 250 }); // beside the archive: not read, the pack is the archive alone
	unsetenv("DEVILUTIONX_HD_LAYERS");
	setenv("DEVILUTIONX_HD_PACK", archive.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "0", 1);
	EXPECT_EQ(hd::PackScale(), 2);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());
	EXPECT_EQ(hd::Held().layers, 1U);

	std::vector<uint8_t> hero = Sprite();
	hd::RegisterSpriteList("PlrGFX\\Sorcerer\\SMS\\SMSAT.CL2", 0, ClxSpriteList { hero.data() });
	const std::vector<uint32_t> frame = [&]() {
		const std::array<SDL_Color, 256> colors = Palette();
		SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 32, 8, 8, SDL_PIXELFORMAT_INDEX8);
		SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
		SDL_FillRect(pal, nullptr, 0);
		hd::SetTarget(pal);
		const Surface out(pal);
		hd::ForgetView(out);
		const OwnedClxSpriteList a = Owned(Sprite()), b = Owned(Sprite());
		hd::RegisterSpriteList("Arc\\Img8.CL2", 0, a);
		hd::RegisterSpriteList("Arc\\Stored.CL2", 0, b);
		ClxDraw(out, { 0, 3 }, a[0]);
		ClxDraw(out, { 8, 3 }, b[0]);
		ClxDraw(out, { 16, 3 }, ClxSpriteList { hero.data() }[0]);
		{
			const hd::HeldItem sword(hero.data(), 57);
			ClxDraw(out, { 24, 3 }, ClxSpriteList { hero.data() }[0]);
		}
		hd::RequestDump("archive");
		hd::Present(nullptr, pal);
		SDL_FreeSurface(pal);
		return DumpedFrame(dump, "archive");
	}();
	ExpectPixel(frame, 64, 2, 120, 60, 60, "img8 art");
	ExpectPixel(frame, 64, 18, 60, 120, 60, "a PNG kept as it is");
	ExpectPixel(frame, 64, 34, 90, 90, 90, "a hero without a held item: the set's art");
	ExpectPixel(frame, 64, 50, 60, 60, 120, "a layer, found through the archive's layers folder");
	hd::ForgetSprites(hero.data());
	fs::remove_all(dir);
}

TEST(HdTest, LooseFilesAndLaterArchivesWin)
{
	const fs::path dir = fs::temp_directory_path() / "devilutionx_hd_archive_layers";
	const fs::path dump = dir / "dump";
	fs::remove_all(dir);
	fs::create_directories(dump);
	std::string index = "scale 2\n";
	for (const char *s : { "a", "b", "c", "d" })
		index += std::string("image sprite/layers/") + s + "/0.0.png palettes/test.pal\n";
	WriteArchive(dir / "1-base.hdpk",
	    { ZlibFile("hd.txt", index), TestPalette(),
	        SolidArt("sprite/layers/a/0.0.png", { 120, 60, 60 }),
	        SolidArt("sprite/layers/b/0.0.png", { 120, 60, 60 }),
	        SolidArt("sprite/layers/c/0.0.png", { 120, 60, 60 }),
	        SolidArt("sprite/layers/d/0.0.png", { 120, 60, 60 }) });
	WriteArchive(dir / "2-patch.hdpk",
	    { SolidArt("sprite/layers/a/0.0.png", { 60, 120, 60 }), Removed("sprite/layers/c/0.0.png") });
	WritePicture(dir / "sprite/layers/b/0.0.png", { 60, 60, 120 });
	setenv("DEVILUTIONX_HD_PACK", dir.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "0", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());
	std::vector<uint32_t> frame;
	{
		const MissingArtExpected missing;
		frame = DrawEach(dump, { "Layers\\A.CL2", "Layers\\B.CL2", "Layers\\C.CL2", "Layers\\D.CL2" });
		ExpectMissingArt("UI sprite layers/c frame 0 dir 0", "sprite/layers/c/0.0.png", "listed in hd.txt, file not found");
	}
	ExpectPixel(frame, 64, 2, 60, 120, 60, "a: the later archive's");
	ExpectPixel(frame, 64, 18, 60, 60, 120, "b: the loose file's");
	ExpectPixel(frame, 64, 34, Background.r, Background.g, Background.b, "c: removed by the later archive: missing, never the original pixels");
	ExpectPixel(frame, 64, 50, 120, 60, 60, "d: the first archive's");
	fs::remove_all(dir);
}

TEST(HdTest, AnArchiveReadsItsIndexAndFollowsSpotRewrites)
{
	const fs::path dir = fs::temp_directory_path() / "devilutionx_hd_archive_index";
	fs::remove_all(dir);
	fs::create_directories(dir);
	const fs::path file = dir / "pack.hdpk";
	WriteArchive(file,
	    { ZlibFile("hd.txt", "scale 2\n"),
	        Img8File("sprite/x/0.0.png", 2, 1, { 0xFF102030U, 0x00000000U }, std::string("hdbox\0-1 -2 6 7 tools\0other\0x\0", 30)),
	        ZlibFile("layers/c057/render.json", "{}"),
	        ZlibFile("layers/c057~doombringer/plrgfx/a/0.0.png", "-"),
	        ZlibFile("layers/c083/x/y/z.png", "-") });
	hd::Archive archive;
	ASSERT_TRUE(archive.Open(file.string()));
	EXPECT_EQ(archive.Size(), 5U);
	EXPECT_TRUE(archive.Unchanged());
	hd::Archive::Entry entry;
	EXPECT_FALSE(archive.Find("sprite/x/0.1.png", entry));
	EXPECT_FALSE(archive.Find("sprite/0.0.png", entry));
	ASSERT_TRUE(archive.Find("hd.txt", entry));
	std::vector<uint8_t> bytes;
	ASSERT_TRUE(archive.Read(entry, bytes));
	EXPECT_EQ(std::string(bytes.begin(), bytes.end()), "scale 2\n");
	ASSERT_TRUE(archive.Find("sprite/x/0.0.png", entry));
	EXPECT_EQ(hd::Archive::Text(entry, "hdbox"), "-1 -2 6 7 tools");
	EXPECT_EQ(hd::Archive::Text(entry, "other"), "x");
	EXPECT_EQ(hd::Archive::Text(entry, "hdfx"), "");
	ASSERT_TRUE(archive.Read(entry, bytes));
	hd::Img8Image pic;
	ASSERT_TRUE(hd::ParseImg8(bytes, pic));
	EXPECT_EQ(pic.width, 2U);
	EXPECT_EQ(pic.height, 1U);
	EXPECT_EQ(pic.Colour(pic.indices[0]), 0xFF102030U);
	EXPECT_EQ(pic.Colour(pic.indices[1]), 0U);
	std::vector<std::string> keys;
	archive.ListDirectories("layers", keys);
	EXPECT_EQ(keys, (std::vector<std::string> { "c057", "c057~doombringer", "c083" }));
	keys.clear();
	archive.ListDirectories("layers/c083/x", keys);
	EXPECT_EQ(keys, (std::vector<std::string> { "y" }));

	// A spot rewrite: new blobs and a new index appended, the other header slot pointed at it
	WriteArchive(file, { ZlibFile("hd.txt", "scale 3\n") }, 2, 1);
	EXPECT_FALSE(archive.Unchanged());
	ASSERT_TRUE(archive.Find("hd.txt", entry)); // the open archive still reads what it opened, whose blobs are where they were
	ASSERT_TRUE(archive.Read(entry, bytes));
	EXPECT_EQ(std::string(bytes.begin(), bytes.end()), "scale 2\n");
	hd::Archive again;
	ASSERT_TRUE(again.Open(file.string()));
	EXPECT_EQ(again.Size(), 1U);
	ASSERT_TRUE(again.Find("hd.txt", entry));
	ASSERT_TRUE(again.Read(entry, bytes));
	EXPECT_EQ(std::string(bytes.begin(), bytes.end()), "scale 3\n");

	// A torn header write: the slot being written is ignored, the other one is read
	{
		std::fstream f(file, std::ios::in | std::ios::out | std::ios::binary);
		f.seekp(64 + 20);
		f.put('\x7f');
	}
	hd::Archive torn;
	ASSERT_TRUE(torn.Open(file.string()));
	EXPECT_EQ(torn.Size(), 5U);
	fs::remove_all(dir);
}

TEST(HdTest, ADamagedArchiveIsLeftAlone)
{
	const fs::path dir = fs::temp_directory_path() / "devilutionx_hd_archive_damaged";
	fs::remove_all(dir);
	fs::create_directories(dir);
	{
		std::ofstream(dir / "junk.hdpk", std::ios::binary) << std::string(300, 'x');
	}
	hd::Archive archive;
	EXPECT_FALSE(archive.Open((dir / "junk.hdpk").string()));
	hd::Archive::Entry entry;
	EXPECT_FALSE(archive.Find("hd.txt", entry));
	std::vector<uint8_t> bad = { 2, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0xFF, 0, 0, 0, 0 };
	hd::Img8Image pic;
	EXPECT_FALSE(hd::ParseImg8(bad, pic)) << "a payload shorter than its pixels";
	bad = { 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0xFF, 0, 0, 0, 5 };
	EXPECT_FALSE(hd::ParseImg8(bad, pic)) << "an index past the colours";
	fs::remove_all(dir);
}

TEST(HdTest, ThePackCanBeSetInTheIni)
{
	const fs::path dir = fs::temp_directory_path() / "devilutionx_hd_archive_ini";
	fs::remove_all(dir);
	fs::create_directories(dir / "packs");
	WriteArchive(dir / "packs/mine.hdpk", { ZlibFile("hd.txt", "scale 3\n") });
	unsetenv("DEVILUTIONX_HD_PACK");
	hd::SetPackPath("packs/mine.hdpk", dir.string()); // as diablo.ini's "HD Pack", relative to the config folder
	EXPECT_EQ(hd::PackPath(), dir.string() + "/packs/mine.hdpk");
	EXPECT_EQ(hd::PackScale(), 3);
	hd::SetPackPath((dir / "packs/mine.hdpk").string(), "/elsewhere"); // absolute: as it is
	EXPECT_EQ(hd::PackPath(), (dir / "packs/mine.hdpk").string());
	setenv("DEVILUTIONX_HD_PACK", "/the/variable/wins", 1);
	EXPECT_EQ(hd::PackPath(), "/the/variable/wins");
	setenv("DEVILUTIONX_HD_PACK", "", 1); // empty: the ini's
	EXPECT_EQ(hd::PackPath(), (dir / "packs/mine.hdpk").string());
	hd::SetPackPath("", dir.string());
	unsetenv("DEVILUTIONX_HD_PACK");
	EXPECT_EQ(hd::PackPath(), "");
	EXPECT_EQ(hd::PackScale(), 1);
	fs::remove_all(dir);
}

TEST(HdTest, AnArchiveIsReadFromManyThreadsAtOnce)
{
	const fs::path dir = fs::temp_directory_path() / "devilutionx_hd_archive_threads";
	fs::remove_all(dir);
	fs::create_directories(dir);
	std::vector<ArchiveFile> files;
	for (int i = 0; i < 64; ++i)
		files.push_back(ZlibFile("t/" + std::to_string(i) + ".txt", std::string(1000 + i * 37, static_cast<char>('a' + i % 26)) + std::to_string(i)));
	WriteArchive(dir / "t.hdpk", files);
	hd::Archive archive;
	ASSERT_TRUE(archive.Open((dir / "t.hdpk").string()));
	std::atomic<int> wrong { 0 };
	std::vector<std::thread> threads;
	for (int t = 0; t < 8; ++t) {
		threads.emplace_back([&, t]() {
			std::vector<uint8_t> bytes;
			hd::Archive::Entry entry;
			for (int round = 0; round < 200; ++round) {
				const int i = (round * 7 + t * 13) % 64;
				const std::string want = std::string(1000 + i * 37, static_cast<char>('a' + i % 26)) + std::to_string(i);
				if (!archive.Find("t/" + std::to_string(i) + ".txt", entry) || !archive.Read(entry, bytes) || std::string(bytes.begin(), bytes.end()) != want) ++wrong;
			}
		});
	}
	for (std::thread &thread : threads)
		thread.join();
	EXPECT_EQ(wrong, 0);
	fs::remove_all(dir);
}

TEST(HdTest, DrawPackIconCompositesCrisplyAndFallsBackWhenMissing)
{
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_pack_icon_test";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	std::array<SDL_Color, 256> colors = Palette();
	colors[255] = { 255, 255, 255, 255 }; // full-bright palette entry so FadeLevel == 256 (un-faded)
	{
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		// Write a 16x16 RGBA icon: left half opaque gold, right half transparent.
		const fs::path iconPath = pack / "ui/score/award/gold.png";
		fs::create_directories(iconPath.parent_path());
		SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 16, 16, 32, SDL_PIXELFORMAT_ARGB8888);
		for (int y = 0; y < 16; ++y) {
			for (int x = 0; x < 16; ++x) {
				static_cast<uint32_t *>(s->pixels)[y * (s->pitch / 4) + x] = x < 8 ? 0xFFDC961EU : 0x00000000U;
			}
		}
		IMG_SavePNG(s, iconPath.string().c_str());
		SDL_FreeSurface(s);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 32, 16, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	const Surface out(pal);

	// Missing icon returns false cleanly.
	EXPECT_FALSE(hd::DrawPackIcon(out, "ui/score/award/does-not-exist.png", { { 0, 0 }, { 8, 8 } }));
	// Existing icon returns true and queues for Present().
	EXPECT_TRUE(hd::DrawPackIcon(out, "ui/score/award/gold.png", { { 4, 2 }, { 8, 8 } }));
	hd::Present(nullptr, pal);

	SDL_Surface *frame = LoadFrame(dump);
	ASSERT_NE(frame, nullptr);
	// At scale 2, dest (4, 2, 8, 8) maps to HD pixels [8..24) x [4..20).
	// Left half [8..16) is opaque (220, 150, 30); right half [16..24) is transparent -> Background (100, 100, 100).
	ExpectColor(At(frame, 10, 10), 220, 150, 30, "opaque half of pack icon");
	ExpectColor(At(frame, 20, 10), Background.r, Background.g, Background.b, "transparent half of pack icon");
	ExpectColor(At(frame, 2, 2), Background.r, Background.g, Background.b, "outside pack icon");
	SDL_FreeSurface(frame);

	// Next Present without DrawPackIcon does not redraw stale icon.
	fs::remove_all(dump);
	fs::create_directories(dump);
	hd::Present(nullptr, pal);
	SDL_Surface *frame2 = LoadFrame(dump);
	ASSERT_NE(frame2, nullptr);
	ExpectColor(At(frame2, 10, 10), Background.r, Background.g, Background.b, "cleared after previous Present");
	SDL_FreeSurface(frame2);

	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

TEST(HdTest, NormalDecodeAndHemisphereReconstruction)
{
	// Flat floor: R=128, G=128 -> Nx~0, Ny~0, Nz~1, roughness=0.88
	const hd::DecodedNormal floor = hd::DecodeNormalRoughness(128, 128, 224);
	EXPECT_NEAR(floor.nx, 0.0f, 0.01f);
	EXPECT_NEAR(floor.ny, 0.0f, 0.01f);
	EXPECT_NEAR(floor.nz, 1.0f, 0.01f);
	EXPECT_NEAR(floor.roughness, 224.0f / 255.0f, 0.005f);

	// NW wall facing SE (+X): R=255, G=128 -> Nx~1, Ny~0, Nz~0
	const hd::DecodedNormal nwWall = hd::DecodeNormalRoughness(255, 128, 200);
	EXPECT_NEAR(nwWall.nx, 1.0f, 0.01f);
	EXPECT_NEAR(nwWall.ny, 0.0f, 0.01f);
	EXPECT_NEAR(nwWall.nz, 0.0f, 0.05f);

	// NE wall facing SW (+Y): R=128, G=255 -> Nx~0, Ny~1, Nz~0
	const hd::DecodedNormal neWall = hd::DecodeNormalRoughness(128, 255, 100);
	EXPECT_NEAR(neWall.nx, 0.0f, 0.01f);
	EXPECT_NEAR(neWall.ny, 1.0f, 0.01f);
	EXPECT_NEAR(neWall.nz, 0.0f, 0.05f);

	// Out-of-unit-disk corner (255, 255) clamps cleanly to unit length with Nz = 0
	const hd::DecodedNormal corner = hd::DecodeNormalRoughness(255, 255, 50);
	EXPECT_NEAR(corner.nx * corner.nx + corner.ny * corner.ny + corner.nz * corner.nz, 1.0f, 1e-4f);
	EXPECT_NEAR(corner.nz, 0.0f, 1e-4f);
}

TEST(HdTest, NormalShadingDiffuseSpecularAndDarkEnvelope)
{
	hd::DynamicLight cyanLight;
	cyanLight.wx = 12.0f;
	cyanLight.wy = 10.0f;
	cyanLight.wz = 1.0f;
	cyanLight.radius = 6.0f;
	cyanLight.r = 0.25f;
	cyanLight.g = 0.70f;
	cyanLight.b = 1.00f;
	cyanLight.intensity = 1.6f;
	const float vis = 1.0f;

	// Surface facing the light (+X) vs facing away (-X)
	const hd::DecodedNormal facing { 1.0f, 0.0f, 0.0f, 0.85f };
	const hd::DecodedNormal away { -1.0f, 0.0f, 0.0f, 0.85f };
	const uint32_t litFacing = hd::ShadeNormalPixel(180, 180, 180, facing, 10.0f, 10.0f, 0.5f, 2.0f, &cyanLight, &vis, 1);
	const uint32_t litAway = hd::ShadeNormalPixel(180, 180, 180, away, 10.0f, 10.0f, 0.5f, 2.0f, &cyanLight, &vis, 1);
	const uint32_t bFacing = litFacing & 0xFF;
	const uint32_t rFacing = (litFacing >> 16) & 0xFF;
	const uint32_t bAway = litAway & 0xFF;
	EXPECT_GT(bFacing, bAway + 40U) << "facing normal must be much brighter than away normal";
	EXPECT_GT(bFacing, rFacing + 25U) << "cyan light must tint blue > red";

	// Metallic steel (low roughness) produces stronger specular highlight than dead-matte stone at half-vector alignment
	const hd::DecodedNormal steel { 0.65f, 0.45f, 0.61f, 0.20f };
	const hd::DecodedNormal matte { 0.65f, 0.45f, 0.61f, 0.92f };
	const uint32_t litSteel = hd::ShadeNormalPixel(160, 160, 160, steel, 10.5f, 10.0f, 0.5f, 2.0f, &cyanLight, &vis, 1);
	const uint32_t litMatte = hd::ShadeNormalPixel(160, 160, 160, matte, 10.5f, 10.0f, 0.5f, 2.0f, &cyanLight, &vis, 1);
	EXPECT_GT((litSteel & 0xFF), (litMatte & 0xFF)) << "polished steel must show specular boost over matte stone";

	// Fog of war envelope: dLight == 15 stays strictly pitch black
	const uint32_t unlit = hd::ShadeNormalPixel(220, 220, 220, facing, 10.0f, 10.0f, 0.5f, 15.0f, &cyanLight, &vis, 1);
	EXPECT_EQ(unlit & 0x00FFFFFFU, 0U) << "dLight == 15 must remain pitch black";
}

TEST(HdTest, Tier2DdaWallOcclusionBlocksBleedAndLightsFrontFace)
{
	// 10x10 room with a solid dividing wall at x == 5 (all y)
	constexpr int W = 10;
	constexpr int H = 10;
	std::array<uint8_t, W * H> solid {};
	for (int y = 0; y < H; ++y)
		solid[y * W + 5] = 1;

	// Light at (3.5, 5.5) on left side of wall
	// Open corridor on same side -> visible (1.0)
	EXPECT_FLOAT_EQ(hd::TraceWallVisibilityDDA(solid.data(), W, H, 3.5f, 5.5f, 4.5f, 5.5f), 1.0f);
	// Corridor-facing wall face itself (5.5, 5.5) -> visible (1.0) so front of wall is lit
	EXPECT_FLOAT_EQ(hd::TraceWallVisibilityDDA(solid.data(), W, H, 3.5f, 5.5f, 5.5f, 5.5f), 1.0f);
	// Room behind solid wall (6.5, 5.5) -> strictly blocked (0.0, zero bleed!)
	EXPECT_FLOAT_EQ(hd::TraceWallVisibilityDDA(solid.data(), W, H, 3.5f, 5.5f, 6.5f, 5.5f), 0.0f);
	EXPECT_FLOAT_EQ(hd::TraceWallVisibilityDDA(solid.data(), W, H, 3.5f, 5.5f, 7.5f, 6.5f), 0.0f);

	// Diagonal corner pinch: two solid walls touching at corner must block diagonal ray
	std::array<uint8_t, W * H> corner {};
	corner[4 * W + 5] = 1;
	corner[5 * W + 4] = 1;
	EXPECT_FLOAT_EQ(hd::TraceWallVisibilityDDA(corner.data(), W, H, 4.5f, 4.5f, 5.5f, 5.5f), 0.0f);

	// Isolated freestanding pillar at (5, 5): blocks ray through inner pedestal core,
	// but lets grazing ray over outer cobblestone floor skirt pass cleanly
	std::array<uint8_t, W * H> pillar {};
	pillar[5 * W + 5] = 1;
	EXPECT_FLOAT_EQ(hd::TraceWallVisibilityDDA(pillar.data(), W, H, 3.5f, 5.5f, 7.5f, 5.5f), 0.0f);
	EXPECT_FLOAT_EQ(hd::TraceWallVisibilityDDA(pillar.data(), W, H, 3.5f, 5.1f, 7.5f, 5.1f), 1.0f);
}

TEST(HdTest, Tier1ShadowProjectionDirectionAndLengthClamp)
{
	// Light to the NW of foot (fx=10, fy=10, lx=8, ly=10, lz=1.0) -> shadow stretches toward +tx (SE: +dx, +dy)
	float dsx = 0.0f, dsy = 0.0f;
	hd::ProjectShadowPoint(10.0f, 10.0f, 8.0f, 10.0f, 1.0f, 1.0f, dsx, dsy);
	EXPECT_GT(dsx, 0.0f);
	EXPECT_GT(dsy, 0.0f);

	// Low fireball far away must clamp shadow length factor <= 1.8 (max |dsx| <= 1.8 * 32 = 57.6 at h=1)
	float dsxFar = 0.0f, dsyFar = 0.0f;
	hd::ProjectShadowPoint(10.0f, 10.0f, 0.0f, 10.0f, 0.2f, 1.0f, dsxFar, dsyFar);
	EXPECT_LE(std::abs(dsxFar), 58.0f);
	EXPECT_LE(std::abs(dsyFar), 29.0f);
}

TEST(HdTest, ResamplePackPictureAveragesPremultiplied)
{
	// 4x2: an opaque red 2x2 block, then a block half transparent white, half opaque blue
	hd::PackIconPixels src { 4, 2, { 0xFFFF0000U, 0xFFFF0000U, 0x00FFFFFFU, 0xFF0000FFU, 0xFFFF0000U, 0xFFFF0000U, 0x00FFFFFFU, 0xFF0000FFU } };
	const hd::PackIconPixels half = hd::ResamplePackPicture(src, 2, 1);
	ASSERT_EQ(half.w, 2);
	ASSERT_EQ(half.h, 1);
	ASSERT_EQ(half.px.size(), 2U);
	EXPECT_EQ(half.px[0], 0xFFFF0000U);
	// the transparent white adds no colour: pure blue at half alpha
	EXPECT_EQ(half.px[1], 0x800000FFU);
	// at the same size, the same picture (fully transparent pixels written as 0)
	const hd::PackIconPixels same = hd::ResamplePackPicture(src, 4, 2);
	const std::vector<uint32_t> want { 0xFFFF0000U, 0xFFFF0000U, 0, 0xFF0000FFU, 0xFFFF0000U, 0xFFFF0000U, 0, 0xFF0000FFU };
	EXPECT_EQ(same.px, want);
	EXPECT_TRUE(hd::ResamplePackPicture(src, 0, 2).px.empty());
}

TEST(HdTest, DrawPackImageGoesBehindTheMenuAndDims)
{
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_pack_image_test";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	std::array<SDL_Color, 256> colors = Palette();
	colors[255] = { 255, 255, 255, 255 };
	colors[0] = { 0, 0, 0, 255 };
	{
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		// a 32x32 shot (twice the HD size it is shown at), opaque (200, 100, 40) all over
		const fs::path shotPath = pack / "ui/heroselect/warrior.png";
		fs::create_directories(shotPath.parent_path());
		SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 32, 32, 32, SDL_PIXELFORMAT_ARGB8888);
		for (int y = 0; y < 32; ++y) {
			for (int x = 0; x < 32; ++x)
				static_cast<uint32_t *>(s->pixels)[y * (s->pitch / 4) + x] = 0xFFC86428U;
		}
		IMG_SavePNG(s, shotPath.string().c_str());
		SDL_FreeSurface(s);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 32, 16, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	const Surface out(pal);

	EXPECT_FALSE(hd::HasPackImage("ui/heroselect/monk.png"));
	EXPECT_TRUE(hd::HasPackImage("ui/heroselect/warrior.png"));
	// the menu clears the panel (index 0) and writes text into it (index 255 at (5, 5))
	const SDL_Rect panel { 2, 2, 8, 8 };
	SDL_FillRect(pal, &panel, 0);
	static_cast<uint8_t *>(pal->pixels)[5 * pal->pitch + 5] = 255;
	hd::PackImageOptions behind;
	behind.behind = true;
	EXPECT_TRUE(hd::DrawPackImage(out, "ui/heroselect/warrior.png", { { 2, 2 }, { 8, 8 } }, behind));
	// a second, dimmed copy at (16, 2), not behind
	hd::PackImageOptions dim;
	dim.brightness = 128;
	EXPECT_TRUE(hd::DrawPackImage(out, "ui/heroselect/warrior.png", { { 16, 2 }, { 8, 8 } }, dim));
	hd::Present(nullptr, pal);

	SDL_Surface *frame = LoadFrame(dump);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 6, 6), 200, 100, 40, "the shot where the panel is clear");
	ExpectColor(At(frame, 10, 10), 255, 255, 255, "the text drawn over the panel stays on top");
	ExpectColor(At(frame, 2, 2), Background.r, Background.g, Background.b, "outside the panel");
	ExpectColor(At(frame, 34, 6), 100, 50, 20, "half brightness");
	ExpectColor(At(frame, 40, 10), 100, 50, 20, "half brightness, over the background too");
	SDL_FreeSurface(frame);

	// the shot and its copy resampled to 16x16 HD pixels are loaded until the screen lets go of them
	EXPECT_EQ(hd::PackImagesLoaded("ui/heroselect/"), 2U);
	EXPECT_GE(hd::ForgetPackImages("ui/heroselect/"), 2U);
	EXPECT_EQ(hd::PackImagesLoaded("ui/heroselect/"), 0U);
	// and load again when drawn again
	EXPECT_TRUE(hd::DrawPackImage(out, "ui/heroselect/warrior.png", { { 2, 2 }, { 8, 8 } }, behind));
	EXPECT_EQ(hd::PackImagesLoaded("ui/heroselect/"), 2U);
	hd::Present(nullptr, pal);
	hd::ForgetPackImages("ui/heroselect/");

	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

/** A pack with a monster's art (sprite/monsters/<name>/a, frame 0.0) and pillar 7 of tileset <name>. */
struct PreloadPack {
	fs::path pack;
	std::string monster, tile;
	explicit PreloadPack(const std::string &name)
	    : monster("sprite/monsters/" + name + "/a/0.0.png")
	    , tile("tile/" + name + "/7.png")
	{
		pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
		fs::remove_all(pack);
		fs::create_directories(pack / "palettes");
		const std::array<SDL_Color, 256> colors = Palette();
		{
			std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
			for (const SDL_Color &c : colors)
				pal << c.r << c.g << c.b;
			std::ofstream index(pack / "hd.txt");
			index << "scale 2\n";
			WriteArt(pack, monster, FrontArt, index);
			WriteTileArt(pack, tile, FrontArt, 128, 64, index);
		}
		setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
		unsetenv("DEVILUTIONX_HD_DUMP");
		hd::Init();
	}
	~PreloadPack()
	{
		hd::SetTileset("");
		fs::remove_all(pack);
	}
};

/** RegisterSprites on a thread of its own, as the level loader does: its preload is done when it returns (on the main thread, a spawn's runs in the background). */
void RegisterOnLoaderThread(std::string_view path, ClxSpriteListOrSheet sprites)
{
	std::thread([&]() { hd::RegisterSprites(path, sprites); }).join();
}

TEST(HdTest, AMonstersArtAndALevelsTilesAreLoadedBeforeTheyAreDrawn)
{
	const PreloadPack pack("preload");
	ASSERT_TRUE(hd::Enabled());
	EXPECT_FALSE(hd::Loaded(pack.monster)) << "nothing is loaded before the game loads the sprites";
	static std::vector<uint8_t> sprite;
	sprite = Sprite();
	hd::RegisterSprites("Monsters\\Preload\\A.CL2", ClxSpriteListOrSheet { sprite.data(), 0 });
	hd::WaitForPreloads(); // (registered by the main thread: preloaded in the background)
	EXPECT_TRUE(hd::Loaded(pack.monster)) << "a monster's frames load with its sprites";
	EXPECT_FALSE(hd::Loaded(pack.tile));
	hd::SetTileset("preload", 2);
	EXPECT_TRUE(hd::Loaded(pack.tile)) << "a tileset's pillars load with the level";
	hd::ForgetSprites(sprite.data());
}

TEST(HdTest, APreloadTakesTheFilesOfItsSpriteAndItsSwapsAlone)
{
	// The preload looks the sprite's files up by name (ForManifestPrefix) instead of going through the whole manifest: its frames and its
	// palette swaps' frames, not those of a file whose name merely starts the same
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_preload_index";
	fs::remove_all(pack);
	fs::create_directories(pack / "palettes");
	{
		const std::array<SDL_Color, 256> colors = Palette();
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		for (const char *file : { "sprite/monsters/pidx/a/0.0.png", "sprite/monsters/pidx/a@red/0.0.png", "sprite/monsters/pidx/ab/0.0.png",
		         "sprite/monsters/pidx/a/0.1.png" })
			WriteArt(pack, file, FrontArt, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	unsetenv("DEVILUTIONX_HD_DUMP");
	hd::Init();
	ASSERT_TRUE(hd::Enabled());
	static std::vector<uint8_t> sprite;
	sprite = Sprite(); // (one frame: 0.0)
	hd::RegisterSprites("Monsters\\Pidx\\A.CL2", ClxSpriteListOrSheet { sprite.data(), 0 });
	hd::WaitForPreloads();
	EXPECT_TRUE(hd::Loaded("sprite/monsters/pidx/a/0.0.png")) << "its frame";
	EXPECT_TRUE(hd::Loaded("sprite/monsters/pidx/a@red/0.0.png")) << "its frame in a palette swap";
	EXPECT_FALSE(hd::Loaded("sprite/monsters/pidx/ab/0.0.png")) << "another file's frame";
	EXPECT_FALSE(hd::Loaded("sprite/monsters/pidx/a/0.1.png")) << "a frame the sprite file doesn't have";
	hd::ForgetSprites(sprite.data());
	fs::remove_all(pack);
}

TEST(HdTest, TheBudgetBoundsPreloadedArtThatIsNeverDrawn)
{
	// Preloaded images were held and counted as just used, so the budget never let go of them (perf-1201: 6-7 GB under a 1 GB budget).
	// Above the budget, art preloaded and not drawn since goes first; drawn again, it is loaded again.
	setenv("DEVILUTIONX_HD_MEMORY_MB", "0.00001", 1); // (10 bytes: less than the one image)
	setenv("DEVILUTIONX_HD_COLLECT_EVERY", "1", 1);
	{
		const PreloadPack pack("preload_budget");
		ASSERT_TRUE(hd::Enabled());
		static std::vector<uint8_t> sprite;
		sprite = Sprite();
		RegisterOnLoaderThread("Monsters\\Preload_budget\\A.CL2", ClxSpriteListOrSheet { sprite.data(), 0 });
		EXPECT_TRUE(hd::Loaded(pack.monster)) << "preloaded";
		SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 20, 13, 8, SDL_PIXELFORMAT_INDEX8);
		const std::array<SDL_Color, 256> colors = Palette();
		SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
		SDL_FillRect(pal, nullptr, BackgroundIndex);
		hd::SetTarget(pal);
		for (int i = 0; i < 64; ++i)
			hd::Present(nullptr, pal);
		EXPECT_FALSE(hd::Loaded(pack.monster)) << "let go of above the budget, though held and loaded a moment ago";
		const Surface out(pal);
		hd::ForgetView(out);
		ClxDraw(out, { 4, 7 }, ClxSpriteList { sprite.data() }[0]);
		EXPECT_TRUE(hd::Loaded(pack.monster)) << "loaded again when drawn";
		hd::ForgetSprites(sprite.data());
		SDL_FreeSurface(pal);
	}
	unsetenv("DEVILUTIONX_HD_MEMORY_MB");
	unsetenv("DEVILUTIONX_HD_COLLECT_EVERY");
}

/**
 * A 4x4 sprite at scale 8 whose 32x32 art is clear in its top and bottom 8 rows, with 512 colours between (full colour) or 4 (``indexed``),
 * drawn at lo (2, 6) on a ``width`` x 13 PalSurface, its clear rows cropped or not (``crop``, hd::SetCropRowsForTest). Returns the HD frame's first 21 x 13 lo pixels' blocks;
 * ``bytes``: what the image takes.
 */
std::vector<uint32_t> DrawCropScenario(const std::string &name, bool indexed, bool crop, int width, size_t &bytes)
{
	const fs::path pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	const std::string file = "sprite/" + name + "/a/0.0.png";
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 8\n";
		fs::create_directories((pack / file).parent_path());
		SDL_Surface *art = SDL_CreateRGBSurfaceWithFormat(0, 32, 32, 32, SDL_PIXELFORMAT_ARGB8888);
		for (int y = 0; y < 32; ++y) {
			for (int x = 0; x < 32; ++x) {
				uint32_t c = 0;
				if (y >= 8 && y < 24) {
					const uint32_t k = static_cast<uint32_t>((y - 8) * 32 + x);
					c = indexed ? 0xFF000000U | ((k & 3) * 0x402010U + 0x204060U) : 0xFF000000U | (k * 0x10307U & 0xFFFFFFU);
					if (x == 5) c = 0x80000000U | (c & 0xFFFFFFU); // half see-through
				}
				static_cast<uint32_t *>(art->pixels)[y * (art->pitch / 4) + x] = c;
			}
		}
		IMG_SavePNG(art, (pack / file).string().c_str());
		SDL_FreeSurface(art);
		index << "image " << file << " palettes/test.pal\n";
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::SetCropRowsForTest(crop);
	hd::Init();
	EXPECT_TRUE(hd::Enabled());
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, width, 13, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	hd::NewScene();
	static std::vector<uint8_t> sprite;
	sprite = Sprite();
	hd::RegisterSpriteList(name + "\\A.CL2", 0, ClxSpriteList { sprite.data() });
	ClxDraw(Surface(pal), { 2, 6 }, ClxSpriteList { sprite.data() }[0]);
	bytes = hd::Memory(file).bytes;
	hd::Present(nullptr, pal);
	std::vector<uint32_t> frame;
	if (SDL_Surface *hd = LoadFrame(dump); hd != nullptr) {
		for (int y = 0; y < 13 * 8; ++y)
			for (int x = 0; x < 21 * 8; ++x)
				frame.push_back(static_cast<uint32_t *>(hd->pixels)[y * (hd->pitch / 4) + x]);
		SDL_FreeSurface(hd);
	}
	hd::SetCropRowsForTest(true);
	hd::ForgetSprites(sprite.data());
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
	return frame;
}

TEST(HdTest, ArtWithoutItsClearRowsDrawsExactlyAsWithThem)
{
	// An image keeps only the rows between its first and last that aren't wholly clear (a town pillar's picture is mostly clear above its
	// floor: 3.4 GB of town's pillars were clear rows), and draws exactly as with all of them
	for (const bool indexed : { true, false }) {
		size_t whole = 0, cropped = 0;
		const auto all = DrawCropScenario(indexed ? "crop_all8" : "crop_all32", indexed, false, 21, whole);
		const auto some = DrawCropScenario(indexed ? "crop_some8" : "crop_some32", indexed, true, 25, cropped);
		ASSERT_EQ(all.size(), static_cast<size_t>(21 * 8 * 13 * 8)) << indexed;
		EXPECT_EQ(all, some) << (indexed ? "indexed" : "full colour");
		EXPECT_GT(whole, 0U) << indexed;
		EXPECT_LT(cropped, whole) << (indexed ? "indexed" : "full colour") << ": the clear rows take nothing";
		const uint32_t behind = 0xFF000000U | (Background.r << 16) | (Background.g << 8) | Background.b;
		EXPECT_EQ(all[(3 * 8 + 1) * 21 * 8 + 2 * 8 + 1], behind) << "a clear row shows what was behind the sprite (free silhouettes)";
		EXPECT_NE(all[(4 * 8 + 1) * 21 * 8 + 2 * 8 + 1], behind) << "the art";
	}
}

TEST(HdTest, LowSystemMemoryLetsGoOfArtThatIsLoadedAgainWhenDrawn)
{
	// Below DEVILUTIONX_HD_LOW_MEMORY_MB of available system memory (here: more than any machine has), art not drawn in the frame and not on
	// screen is let go of, preloaded art first; drawn again, it is loaded again and the game goes on
	setenv("DEVILUTIONX_HD_LOW_MEMORY_MB", "100000000", 1);
	{
		const PreloadPack pack("preload_lowmem");
		ASSERT_TRUE(hd::Enabled());
		static std::vector<uint8_t> sprite;
		sprite = Sprite();
		RegisterOnLoaderThread("Monsters\\Preload_lowmem\\A.CL2", ClxSpriteListOrSheet { sprite.data(), 0 });
		EXPECT_TRUE(hd::Loaded(pack.monster)) << "preloaded";
		SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 22, 13, 8, SDL_PIXELFORMAT_INDEX8);
		const std::array<SDL_Color, 256> colors = Palette();
		SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
		SDL_FillRect(pal, nullptr, BackgroundIndex);
		hd::SetTarget(pal);
		for (int i = 0; i < 64; ++i)
			hd::Present(nullptr, pal);
		EXPECT_FALSE(hd::Loaded(pack.monster)) << "let go of while memory is low";
		const Surface out(pal);
		hd::ForgetView(out);
		ClxDraw(out, { 4, 7 }, ClxSpriteList { sprite.data() }[0]);
		EXPECT_TRUE(hd::Loaded(pack.monster)) << "loaded again when drawn";
		for (int i = 0; i < 64; ++i)
			hd::Present(nullptr, pal);
		EXPECT_TRUE(hd::Loaded(pack.monster)) << "kept while it is on screen";
		hd::ForgetSprites(sprite.data());
		SDL_FreeSurface(pal);
	}
	unsetenv("DEVILUTIONX_HD_LOW_MEMORY_MB");
}

TEST(HdTest, ALevelLoadLetsGoOfTheLastLevelsArtAtOnce)
{
	// The loading screen swaps the art: the last level's art nothing holds any more goes at the next present, its grace not waited out
	setenv("DEVILUTIONX_HD_COLLECT_EVERY", "1000", 1); // (only the level load lets go of it here)
	{
		const PreloadPack pack("preload_switch");
		ASSERT_TRUE(hd::Enabled());
		static std::vector<uint8_t> sprite;
		sprite = Sprite();
		RegisterOnLoaderThread("Monsters\\Preload_switch\\A.CL2", ClxSpriteListOrSheet { sprite.data(), 0 });
		ASSERT_TRUE(hd::Loaded(pack.monster));
		SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 23, 13, 8, SDL_PIXELFORMAT_INDEX8);
		const std::array<SDL_Color, 256> colors = Palette();
		SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
		SDL_FillRect(pal, nullptr, BackgroundIndex);
		hd::SetTarget(pal);
		hd::Present(nullptr, pal);
		hd::ForgetSprites(sprite.data()); // the game frees the level's monsters
		hd::Present(nullptr, pal);
		EXPECT_TRUE(hd::Loaded(pack.monster)) << "without a level load, it waits out its grace";
		hd::SetTileset("preload_switch", 2); // the next level loads
		hd::Present(nullptr, pal);
		EXPECT_FALSE(hd::Loaded(pack.monster)) << "the loading screen lets go of it";
		EXPECT_TRUE(hd::Loaded(pack.tile)) << "and the new level's pillars are loaded";
		SDL_FreeSurface(pal);
	}
	unsetenv("DEVILUTIONX_HD_COLLECT_EVERY");
}

TEST(HdTest, WorldArtIsDrawnWholeFarFromItsSprite)
{
	// hd-cutoff 2026-12-01: a monster's art farther than 6 original px from the 1997 sprite's pixels was never drawn (the black knight's
	// raised sword, a gargoyle's wings, a reaper's scythe): 8650 of 14569 unboxed monster frames lost 200 HD px or more. The art of the game
	// world is now drawn wherever it is opaque within its rectangle; the panels' and menus' art keeps the 6 px.
	SDL_Surface *panel = DrawReachScenario("reachpanel", false, 108);
	SDL_Surface *monster = DrawReachScenario("monsters/reachmonster", false, 112);
	ASSERT_NE(panel, nullptr);
	ASSERT_NE(monster, nullptr);
	// The sprite's own pixels are at lo x 23; lo x 8 is 15 pixels from them
	ExpectColor(At(panel, 16, 8), Background.r, Background.g, Background.b, "a panel's art far from the sprite's pixels is left out");
	ExpectColor(At(monster, 16, 8), FrontArt.r, FrontArt.g, FrontArt.b, "a monster's art far from the sprite's pixels is drawn");
	ExpectColor(At(monster, 17, 15), FrontArt.r, FrontArt.g, FrontArt.b, "a monster's art far from the sprite's pixels, its last row");
	ExpectColor(At(monster, 44, 8), FrontArt.r, FrontArt.g, FrontArt.b, "a monster's art next to the sprite's pixels");
	SDL_FreeSurface(panel);
	SDL_FreeSurface(monster);
	fs::remove_all(fs::temp_directory_path() / "devilutionx_hd_monsters");
}

constexpr uint32_t PicMarkedShadow = static_cast<uint32_t>(hd::ShadowMarkAlpha) << 24; // the shadow baker's mark

TEST(HdTest, MarkedShadowLeavesAllOfTheBlackToTheFigure)
{
	// The baked shadow and the figure's black were both opaque (0, 0, 0): a figure black where it meets its shadow (the black knight's
	// death, the succubus' skirt) could not be told from it. Marked art says which pixels are the shadow.
	constexpr int Scale = 4;
	Picture p(64, 64);
	p.Fill(16, 8, 48, 48, PicBlack);        // an all-black figure
	p.Fill(2, 48, 48, 60, PicMarkedShadow); // its marked shadow, touching the feet
	const std::vector<uint8_t> marked = hd::OutlineMask(p.px.data(), p.w, p.h, Scale, /*skipShadow=*/true, hd::ShadowMarkAlpha);
	EXPECT_EQ(Picture::At(marked, p, Scale, 32, 30), 0) << "no outline on the black figure";
	EXPECT_EQ(Picture::At(marked, p, Scale, 17, 47), 0) << "no outline on the figure's foot";
	EXPECT_GT(Picture::At(marked, p, Scale, 32, 6), 200) << "outline above the black figure";
	EXPECT_GT(Picture::At(marked, p, Scale, 14, 30), 200) << "outline left of the black figure";
	EXPECT_GT(Picture::At(marked, p, Scale, 20, 49), 200) << "outline over the shadow, along the feet";
	EXPECT_EQ(Picture::At(marked, p, Scale, 4, 60), 0) << "no outline round the shadow";
	EXPECT_EQ(Picture::At(marked, p, Scale, 4, 50), 0) << "no outline on the shadow away from the figure";
	// Unmarked (old art), all of it opaque black: the guess takes the whole figure for shadow, and it gets no outline
	Picture old(64, 64);
	old.Fill(16, 8, 48, 48, PicBlack);
	old.Fill(2, 48, 48, 60, PicBlack);
	const std::vector<uint8_t> guessed = hd::OutlineMask(old.px.data(), old.w, old.h, Scale, /*skipShadow=*/true);
	EXPECT_EQ(Picture::At(guessed, old, Scale, 14, 30), 0) << "the guess: no outline round an all-black figure";
	// A mark on art outlined without skipShadow (font glyphs) means nothing: every opaque pixel is the glyph
	const std::vector<uint8_t> glyph = hd::OutlineMask(p.px.data(), p.w, p.h, Scale, /*skipShadow=*/false, hd::ShadowMarkAlpha);
	EXPECT_GT(Picture::At(glyph, p, Scale, 4, 61), 200) << "without skipShadow the marked pixels are outlined as any";
}

/**
 * A 4x4 monster sprite drawn at lo (6, 6) over a white floor, its 16x16 HD art all pure black: the figure in rows 0-9, the shadow in rows
 * 10-15 of alpha ``shadowAlpha`` (hd::ShadowMarkAlpha: marked; 255: unmarked); ``hovered`` with the red outline.
 */
SDL_Surface *DrawMarkedShadowScenario(const std::string &name, uint8_t shadowAlpha, bool hovered)
{
	const fs::path pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	std::array<SDL_Color, 256> colors = Palette();
	colors[1] = { 255, 255, 255, 255 }; // floor background
	colors[41] = { 240, 60, 60, 255 };  // red monster hover outline
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 4\n";
		fs::create_directories(pack / "sprite/monsters" / name);
		SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 16, 16, 32, SDL_PIXELFORMAT_ARGB8888);
		SDL_FillRect(s, nullptr, SDL_MapRGBA(s->format, 0, 0, 0, shadowAlpha));
		SDL_Rect figure { 0, 0, 16, 10 };
		SDL_FillRect(s, &figure, SDL_MapRGBA(s->format, 0, 0, 0, 255));
		const fs::path file = pack / "sprite/monsters" / name / "0.0.png";
		IMG_SavePNG(s, file.string().c_str());
		SDL_FreeSurface(s);
		index << "image sprite/monsters/" << name << "/0.0.png palettes/test.pal\n";
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	EXPECT_TRUE(hd::Enabled());
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 16, 16, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 1);
	hd::SetTarget(pal);
	const Surface out(pal);
	std::vector<uint8_t> data = Sprite();
	const ClxSpriteList list(data.data());
	hd::RegisterSpriteList("monsters\\" + name + ".cl2", 0, list);
	{
		const hd::OutlineScope hdOutline(out, list[0], hovered, 41, /*skipShadow=*/true);
		ClxDraw(out, { 6, 9 }, list[0]); // HD [24..39] x [24..39]
	}
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	hd::ForgetSprites(data.data());
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
	return frame;
}

TEST(HdTest, HoveredMonsterWithAMarkedShadowIsOutlinedRoundItsBlackFigure)
{
	SDL_Surface *marked = DrawMarkedShadowScenario("markedshadow", hd::ShadowMarkAlpha, true);
	SDL_Surface *old = DrawMarkedShadowScenario("unmarkedshadow", 255, true);
	SDL_Surface *plain = DrawMarkedShadowScenario("markedplain", hd::ShadowMarkAlpha, false);
	SDL_Surface *badMark = DrawMarkedShadowScenario("notamark", 253, false);
	ASSERT_NE(marked, nullptr);
	ASSERT_NE(old, nullptr);
	ASSERT_NE(plain, nullptr);
	ASSERT_NE(badMark, nullptr);
	ExpectColor(At(marked, 24 + 7, 23), 240, 60, 60, "red outline above the black figure");
	ExpectColor(At(marked, 24 + 7, 24 + 4), 0, 0, 0, "the figure stays black");
	ExpectColor(At(marked, 24 + 7, 24 + 11), 240, 60, 60, "the outline goes over the shadow along the feet");
	ExpectColor(At(marked, 24 + 7, 24 + 15), 0, 0, 0, "the shadow away from the feet stays black");
	ExpectColor(At(old, 24 + 7, 23), 255, 255, 255, "unmarked: the all-black figure is taken for shadow, no outline round it");
	// Not hovered: the marked shadow is drawn opaque, not blended 1/255 with the floor
	ExpectColor(At(plain, 24 + 7, 24 + 12), 0, 0, 0, "the marked shadow is opaque");
	ExpectColor(At(badMark, 24 + 7, 24 + 12), 2, 2, 2, "alpha 253 is no mark: it blends as any alpha");
	SDL_FreeSurface(marked);
	SDL_FreeSurface(old);
	SDL_FreeSurface(plain);
	SDL_FreeSurface(badMark);
}

/** The pixels of the dumped frame ``file`` (ARGB), or none. */
std::vector<uint32_t> DumpedPixels(const fs::path &file)
{
	SDL_Surface *loaded = ReadPng(file.string().c_str());
	if (loaded == nullptr) return {};
	SDL_Surface *argb = SDL_ConvertSurfaceFormat(loaded, SDL_PIXELFORMAT_ARGB8888, 0);
	SDL_FreeSurface(loaded);
	std::vector<uint32_t> px;
	for (int y = 0; y < argb->h; ++y) {
		const auto *row = reinterpret_cast<const uint32_t *>(static_cast<const uint8_t *>(argb->pixels) + static_cast<size_t>(y) * argb->pitch);
		px.insert(px.end(), row, row + argb->w);
	}
	SDL_FreeSurface(argb);
	return px;
}

/**
 * Two frames presented with ``renderer`` (pipelined; none: composed in place): a free sprite at lo x 4, then, the screen cleared and the
 * view drawn anew, at lo x 20. Returns the two dumped HD frames; ``firstEarly``: whether the first was dumped by its own present.
 */
std::array<std::vector<uint32_t>, 2> DrawTwoFrames(SDL_Renderer *renderer, const std::string &name, int width, bool &firstEarly)
{
	const fs::path pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteArt(pack, "sprite/" + name + "/a/0.0.png", FrontArt, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	EXPECT_TRUE(hd::Enabled());
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, width, 13, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	hd::NewScene();
	static std::vector<uint8_t> narrow;
	narrow = NarrowSprite();
	hd::RegisterSpriteList(name + "\\A.CL2", 0, ClxSpriteList { narrow.data() });
	const Surface out(pal);
	hd::ForgetView(out);
	ClxDraw(out, { 4, 7 }, ClxSpriteList { narrow.data() }[0]);
	hd::Present(renderer, pal, 0);
	firstEarly = fs::exists(dump / "hd-00000.png");
	// the next frame: what the first one read is drawn over before it is shown
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::NewScene();
	hd::ForgetView(out);
	ClxDraw(out, { 20, 7 }, ClxSpriteList { narrow.data() }[0]);
	hd::Present(renderer, pal, 1);
	hd::Flush();
	std::array<std::vector<uint32_t>, 2> frames { DumpedPixels(dump / "hd-00000.png"), DumpedPixels(dump / "hd-00001.png") };
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
	return frames;
}

TEST(HdTest, APipelinedFrameIsTheFrameComposedInPlaceOnePresentLater)
{
	// Pipelined, a frame is composed while the next is drawn, from copies of what it read: the second frame's drawing must not reach it
	static SDL_Surface *screen = SDL_CreateRGBSurfaceWithFormat(0, 256, 32, 32, SDL_PIXELFORMAT_ARGB8888);
	static SDL_Renderer *renderer = SDL_CreateSoftwareRenderer(screen); // (kept: the layer's textures are the renderer's)
	ASSERT_NE(renderer, nullptr);
	bool inPlaceEarly = false, pipelinedEarly = true;
	const auto inPlace = DrawTwoFrames(nullptr, "pipe_off", 61, inPlaceEarly);
	const auto pipelined = DrawTwoFrames(renderer, "pipe_on", 65, pipelinedEarly);
	EXPECT_TRUE(inPlaceEarly) << "composed in place, a frame is dumped by its own present";
	EXPECT_FALSE(pipelinedEarly) << "pipelined, a frame is dumped by the next present";
	for (int f = 0; f < 2; ++f) {
		ASSERT_EQ(inPlace[f].size(), static_cast<size_t>(61 * 2 * 13 * 2)) << f;
		ASSERT_EQ(pipelined[f].size(), static_cast<size_t>(65 * 2 * 13 * 2)) << f;
		// the same pictures (the pipelined surface is wider: the columns past the in-place one's are background)
		for (int y = 0; y < 26; ++y)
			for (int x = 0; x < 122; ++x)
				ASSERT_EQ(inPlace[f][y * 122 + x], pipelined[f][y * 130 + x]) << "frame " << f << " at " << x << ", " << y;
	}
	const uint32_t art = 0xFF000000U | (FrontArt.r << 16) | (FrontArt.g << 8) | FrontArt.b;
	const uint32_t background = 0xFF000000U | (Background.r << 16) | (Background.g << 8) | Background.b;
	EXPECT_EQ(pipelined[0][10 * 130 + 8], art) << "the first frame's sprite, its transparent column drawn from the art";
	EXPECT_EQ(pipelined[0][10 * 130 + 40], background) << "the first frame without the second's sprite";
	EXPECT_EQ(pipelined[1][10 * 130 + 8], background) << "the second frame without the first's sprite";
	EXPECT_EQ(pipelined[1][10 * 130 + 40], art) << "the second frame's sprite";
}

/** A CLX list of two 4x4 sprites (frames 0 and 1), every pixel ``Own``. */
std::vector<uint8_t> TwoFrames()
{
	std::vector<uint8_t> data = { 2, 0, 0, 0, 16, 0, 0, 0, 42, 0, 0, 0, 68, 0, 0, 0 };
	for (int f = 0; f < 2; ++f) {
		data.insert(data.end(), { 6, 0, 4, 0, 4, 0 });
		for (int row = 0; row < 4; ++row)
			data.insert(data.end(), { 0xFC, Own, Own, Own, Own });
	}
	return data;
}

/** ``list`` as a sheet of one list (as a hero's animation: one list per direction). */
std::vector<uint8_t> SheetOf(const std::vector<uint8_t> &list)
{
	std::vector<uint8_t> data = { 4, 0, 0, 0 };
	data.insert(data.end(), list.begin(), list.end());
	return data;
}

/** Waits (a few seconds at most) until the pack image ``file`` is loaded. */
bool LoadedSoon(const std::string &file)
{
	for (int i = 0; i < 500 && !hd::Loaded(file); ++i)
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	return hd::Loaded(file);
}

/** A pack of hero art ("sprite/plrgfx/<name>/a/0.<f>.png", f = 0, 1; 8 x 8 of 64 colours each), set up as the game's (SetTarget). */
struct DecodePack {
	fs::path pack;
	fs::path dump;
	SDL_Surface *pal = nullptr;
	std::string frame0, frame1;

	explicit DecodePack(const std::string &name, bool broken = false)
	    : frame0("sprite/plrgfx/" + name + "/a/0.0.png")
	    , frame1("sprite/plrgfx/" + name + "/a/0.1.png")
	{
		pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
		dump = pack / "dump";
		fs::remove_all(pack);
		fs::create_directories(dump);
		fs::create_directories(pack / "palettes");
		const std::array<SDL_Color, 256> colors = Palette();
		{
			std::ofstream palFile(pack / "palettes/test.pal", std::ios::binary);
			for (const SDL_Color &c : colors)
				palFile << c.r << c.g << c.b;
			std::ofstream index(pack / "hd.txt");
			index << "scale 2\n";
			for (const std::string &file : { frame0, frame1 }) {
				fs::create_directories((pack / file).parent_path());
				if (broken) {
					std::ofstream(pack / file, std::ios::binary) << "not a picture";
				} else {
					SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 32, SDL_PIXELFORMAT_ARGB8888);
					for (int y = 0; y < 8; ++y)
						for (int x = 0; x < 8; ++x)
							static_cast<uint32_t *>(s->pixels)[y * (s->pitch / 4) + x] = SDL_MapRGBA(s->format, 40 + 20 * x, 40 + 20 * y, 90, 255);
					IMG_SavePNG(s, (pack / file).string().c_str());
					SDL_FreeSurface(s);
				}
				index << "image " << file << " palettes/test.pal\n";
			}
		}
		setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
		setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
		setenv("DEVILUTIONX_HD_DUMP_EVERY", "0", 1);
		hd::Init();
		pal = SDL_CreateRGBSurfaceWithFormat(0, 16, 8, 8, SDL_PIXELFORMAT_INDEX8);
		SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
		SDL_FillRect(pal, nullptr, 0);
		hd::SetTarget(pal);
	}

	~DecodePack()
	{
		hd::DecodeInBackground(false);
		SDL_FreeSurface(pal);
		fs::remove_all(pack);
	}

	/** A frame of the game view showing ``sprite``, dumped as ``name``. */
	std::vector<uint32_t> Frame(const std::string &name, ClxSprite sprite) const
	{
		const Surface out(pal);
		hd::ForgetView(out);
		ClxDraw(out, { 0, 3 }, sprite);
		hd::RequestDump(name);
		hd::Present(nullptr, pal);
		return DumpedFrame(dump, name);
	}
};

TEST(HdTest, DuringPlayAFrameIsDrawnWithItsArtTheFirstTimeNeverAsAHole)
{
	// A sprite frame whose art isn't loaded yet used to be drawn without it (the 1997 sprite) while the Decoder loaded it. With no 1997 sprite
	// to fall back on, the draw loads it at once (ResidentForDraw): the first frame already shows the art, as when not played
	std::vector<uint32_t> loadedByTheDraw;
	{
		const DecodePack reference("bgdecode_ref"); // (not played: the draw loads the art, as before)
		ASSERT_TRUE(hd::Enabled());
		const OwnedClxSpriteList sprite = Owned(Sprite());
		hd::RegisterSpriteList("PlrGFX\\BgDecode_ref\\A.CL2", 0, sprite);
		loadedByTheDraw = reference.Frame("drawn", sprite[0]);
		ASSERT_FALSE(loadedByTheDraw.empty());
	}
	const DecodePack pack("bgdecode");
	ASSERT_TRUE(hd::Enabled());
	const OwnedClxSpriteList sprite = Owned(Sprite());
	hd::RegisterSpriteList("PlrGFX\\BgDecode\\A.CL2", 0, sprite);
	hd::DecodeInBackground(true);
	const hd::DecodeUse start = hd::Decoding();
	EXPECT_FALSE(hd::Loaded(pack.frame0)) << "not preloaded";
	const std::vector<uint32_t> first = pack.Frame("first", sprite[0]);
	EXPECT_TRUE(hd::Loaded(pack.frame0)) << "loaded by its first draw";
	EXPECT_EQ(hd::Decoding().pendingDraws, start.pendingDraws) << "never drawn without its art";
	EXPECT_EQ(first, loadedByTheDraw) << "the art at once, as when the draws load it";
	const std::vector<uint32_t> second = pack.Frame("second", sprite[0]);
	EXPECT_EQ(second, first);
}

TEST(HdTest, ArtThatCantBeLoadedIsTriedOnce)
{
	// A frame whose file is broken: its first draw tries to load it and fails, which stops the game (here: each draw reports it); later
	// draws don't try to load it again (nor wait for the Decoder)
	const DecodePack pack("bgbroken", true);
	ASSERT_TRUE(hd::Enabled());
	const OwnedClxSpriteList sprite = Owned(Sprite());
	hd::RegisterSpriteList("PlrGFX\\BgBroken\\A.CL2", 0, sprite);
	hd::DecodeInBackground(true);
	const hd::DecodeUse start = hd::Decoding();
	const MissingArtExpected missing;
	const std::vector<uint32_t> first = pack.Frame("first", sprite[0]);
	ASSERT_FALSE(first.empty());
	ExpectMissingArt("sprite plrgfx/bgbroken/a frame 0 dir 0", "sprite/plrgfx/bgbroken/a/0.0.png", "failed to load or decode");
	EXPECT_TRUE(std::all_of(first.begin(), first.end(), [&](uint32_t c) { return c == first[0]; })) << "nothing drawn: never the original pixels";
	for (int i = 0; i < 5; ++i) {
		EXPECT_EQ(pack.Frame("again", sprite[0]), first);
		ExpectMissingArt("sprite plrgfx/bgbroken/a frame 0 dir 0", "sprite/plrgfx/bgbroken/a/0.0.png", "failed to load or decode");
	}
	EXPECT_EQ(hd::Decoding().pendingDraws, start.pendingDraws) << "never left to the Decoder";
	EXPECT_EQ(hd::Decoding().decoded, start.decoded) << "tried by the draw, once";
	EXPECT_FALSE(hd::Loaded(pack.frame0));
}

TEST(HdTest, TheLevelLoaderLoadsAHerosArtBeforeItsLoadingScreenEnds)
{
	const DecodePack pack("ahead");
	ASSERT_TRUE(hd::Enabled());
	static std::vector<uint8_t> sheet;
	sheet = SheetOf(TwoFrames());
	hd::RegisterSprites("PlrGFX\\Ahead\\A.CL2", ClxSpriteListOrSheet { sheet.data(), 1 });
	EXPECT_FALSE(hd::Loaded(pack.frame0)) << "a hero's sprites aren't preloaded when the game loads them";
	std::thread loader([]() { hd::PreloadHeroArt({}, {}, { ClxSpriteSheet { sheet.data(), 1 } }); });
	loader.join();
	EXPECT_TRUE(hd::Loaded(pack.frame0)) << "loaded by the loader's call";
	EXPECT_TRUE(hd::Loaded(pack.frame1));
	hd::ForgetSprites(sheet.data());
}

TEST(HdTest, AHeroFrameDrawnDuringPlayHasItsOtherFramesLoadedAhead)
{
	const DecodePack pack("ahead_play");
	ASSERT_TRUE(hd::Enabled());
	static std::vector<uint8_t> sheet;
	sheet = SheetOf(TwoFrames());
	hd::RegisterSprites("PlrGFX\\Ahead_play\\A.CL2", ClxSpriteListOrSheet { sheet.data(), 1 });
	hd::DecodeInBackground(true);
	const ClxSpriteSheet hero { sheet.data(), 1 };
	pack.Frame("first", hero[0][0]);
	EXPECT_TRUE(LoadedSoon(pack.frame1)) << "the frame not drawn yet, loaded ahead";
	EXPECT_TRUE(LoadedSoon(pack.frame0));
	const hd::DecodeUse start = hd::Decoding();
	pack.Frame("next", hero[0][1]);
	EXPECT_EQ(hd::Decoding().pendingDraws, start.pendingDraws) << "the next frame drawn with its art at once";
	hd::ForgetSprites(sheet.data());
}

/**
 * A frame of an object sprite with art and an effect layer ("objects/<leaf>"), drawn as the game would during play (``play``: its art loaded by
 * the Decoder, drawn again until it is) or not. ``pending``: the draws that showed something else meanwhile.
 */
std::vector<uint32_t> DrawEffectDuringPlay(const std::string &leaf, bool play, uint32_t &pending)
{
	const std::string name = "objects/" + leaf;
	const fs::path pack = fs::temp_directory_path() / ("devilutionx_hd_" + leaf);
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteArt(pack, "sprite/" + name + "/a/0.0.png", FrontArt, index);
		WriteEffect(pack, "fx/" + name + "/a/0.0.png", 8, 8, "-2 -4 8 8", { { 0, 0, 0xFF0A141EU }, { 3, 5, 0xFF010203U } }, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "0", 1);
	hd::Init();
	EXPECT_TRUE(hd::Enabled());
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 32, 16, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	static std::vector<uint8_t> a;
	a = Sprite();
	hd::RegisterSpriteList(name + "\\A.CL2", 0, ClxSpriteList { a.data() });
	hd::DecodeInBackground(play);
	const uint32_t start = hd::Decoding().pendingDraws;
	std::vector<uint32_t> last;
	for (int i = 0; i < 300; ++i) {
		hd::NewScene();
		hd::ForgetView(Surface(pal));
		ClxDraw(Surface(pal), { 8, 11 }, ClxSpriteList { a.data() }[0]);
		hd::RequestDump("f");
		hd::Present(nullptr, pal);
		last = DumpedFrame(dump, "f");
		if (hd::Loaded("sprite/" + name + "/a/0.0.png") && hd::Loaded("fx/" + name + "/a/0.0.png") && hd::Decoding().pendingDraws == pending + start) break;
		pending = hd::Decoding().pendingDraws - start;
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	pending = hd::Decoding().pendingDraws - start;
	hd::DecodeInBackground(false);
	hd::ForgetSprites(a.data());
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
	return last;
}

TEST(HdTest, AnEffectLayerDrawnDuringPlayIsLaidOverOnceTheDecoderHasLoadedIt)
{
	// The sprite's art is loaded by its draw (never a hole); its effect layer, light laid over it, is left to the Decoder during play
	uint32_t pendingNow = 0, pendingPlay = 0;
	const std::vector<uint32_t> now = DrawEffectDuringPlay("fxnow", false, pendingNow);
	const std::vector<uint32_t> played = DrawEffectDuringPlay("fxplay", true, pendingPlay);
	ASSERT_FALSE(now.empty());
	EXPECT_EQ(pendingNow, 0U) << "not played: the draws load the art";
	EXPECT_GE(pendingPlay, 1U) << "played: drawn without its effect layer until it is loaded";
	EXPECT_EQ(played, now) << "then drawn as when the draws loaded them";
}

TEST(HdTest, APreloadTakesTheEffectLayersOfItsFramesToo)
{
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_preload_fx";
	fs::remove_all(pack);
	fs::create_directories(pack / "palettes");
	{
		const std::array<SDL_Color, 256> colors = Palette();
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteArt(pack, "sprite/objects/pfx/a/0.0.png", FrontArt, index);
		WriteEffect(pack, "fx/objects/pfx/a/0.0.png", 8, 8, "-2 -4 8 8", { { 0, 0, 0xFF0A141EU } }, index);
		WriteEffect(pack, "fx/objects/pfxb/a/0.0.png", 8, 8, "-2 -4 8 8", { { 0, 0, 0xFF0A141EU } }, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	unsetenv("DEVILUTIONX_HD_DUMP");
	hd::Init();
	ASSERT_TRUE(hd::Enabled());
	static std::vector<uint8_t> sprite;
	sprite = Sprite();
	hd::RegisterSprites("Objects\\Pfx\\A.CL2", ClxSpriteListOrSheet { sprite.data(), 0 });
	hd::WaitForPreloads();
	EXPECT_TRUE(hd::Loaded("sprite/objects/pfx/a/0.0.png")) << "its frame";
	EXPECT_TRUE(hd::Loaded("fx/objects/pfx/a/0.0.png")) << "its frame's effect layer";
	EXPECT_FALSE(hd::Loaded("fx/objects/pfxb/a/0.0.png")) << "another file's";
	hd::ForgetSprites(sprite.data());
}

// --- Monster looks ("look" lines of hd.txt, hd::MonsterLook) -----------------------------------------------------------------------------

constexpr SDL_Color TypeArt = { 120, 120, 60, 255 };
constexpr SDL_Color SwordLayer = { 60, 120, 60, 255 };
constexpr SDL_Color AxeLayer = { 200, 200, 60, 255 };
constexpr SDL_Color RoundLayer = { 60, 60, 120, 255 };
constexpr SDL_Color SwapSword = { 30, 140, 140, 255 };
constexpr SDL_Color SwapBody = { 140, 40, 100, 255 };

/** A look piece, 8 x 8 HD pixels (a 4 x 4 sprite at scale 2): each original column (2 HD pixels) its 0xAARRGGBB (0: clear). */
void WriteLookPiece(const fs::path &pack, const std::string &file, const std::array<uint32_t, 4> &cols, std::ofstream &index)
{
	fs::create_directories((pack / file).parent_path());
	SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 32, SDL_PIXELFORMAT_ARGB8888);
	for (int y = 0; y < 8; ++y)
		for (int x = 0; x < 8; ++x)
			static_cast<uint32_t *>(s->pixels)[y * (s->pitch / 4) + x] = cols[x / 2];
	IMG_SavePNG(s, (pack / file).string().c_str());
	SDL_FreeSurface(s);
	index << "image " << file << " palettes/test.pal\n";
}

uint32_t Argb(SDL_Color c)
{
	return 0xFF000000U | (static_cast<uint32_t>(c.r) << 16) | (static_cast<uint32_t>(c.g) << 8) | c.b;
}

/**
 * A pack of a monster family ``family`` ("monsters/<family>") with looks: the type's art of its file "a" (TypeArt), its body (BodyArt, the
 * third column clear), a weapon layer "sword" (SwordLayer, first column; a marked shadow pixel in the second and third) and "axe" (AxeLayer),
 * and a shield layer "round" (RoundLayer, last column). ``looks``: write the "look" lines (weapon sword axe, shield - round).
 */
fs::path LookPack(const std::string &family, bool looks)
{
	const fs::path pack = fs::temp_directory_path() / ("devilutionx_hd_look_" + family);
	fs::remove_all(pack);
	fs::create_directories(pack / "dump");
	fs::create_directories(pack / "palettes");
	{
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : Palette())
			pal << c.r << c.g << c.b;
	}
	std::ofstream index(pack / "hd.txt");
	index << "scale 2\n";
	if (looks) index << "look monsters/" << family << " weapon sword axe\nlook monsters/" << family << " shield -:1 round:1\n";
	const std::string stem = "sprite/monsters/" + family + "/a";
	const uint32_t mark = static_cast<uint32_t>(hd::ShadowMarkAlpha) << 24;
	WriteLookPiece(pack, stem + "/0.0.png", { Argb(TypeArt), Argb(TypeArt), Argb(TypeArt), Argb(TypeArt) }, index);
	WriteLookPiece(pack, stem + "%body/0.0.png", { Argb(BodyArt), Argb(BodyArt), 0, Argb(BodyArt) }, index);
	WriteLookPiece(pack, stem + "%weapon.sword/0.0.png", { Argb(SwordLayer), mark, mark, 0 }, index);
	WriteLookPiece(pack, stem + "%weapon.axe/0.0.png", { Argb(AxeLayer), 0, 0, 0 }, index);
	WriteLookPiece(pack, stem + "%shield.round/0.0.png", { 0, 0, 0, Argb(RoundLayer) }, index);
	return pack;
}

/** A seed whose look of ``family`` is ``keys`` (searched from 1). */
uint32_t SeedFor(const std::string &family, const std::string &keys)
{
	for (uint32_t seed = 1; seed < 100000; ++seed)
		if (hd::LookOf("monsters/" + family, seed) == keys) return seed;
	ADD_FAILURE() << "no seed for " << keys;
	return 0;
}

/** Draws the monster frame of ``family`` once per scope (one every 8 original pixels from x 4) and returns the HD frame. */
SDL_Surface *DrawMonsterLooks(const fs::path &pack, const std::string &family, std::vector<uint8_t> &sprite,
    const std::vector<std::function<std::optional<hd::MonsterLook>()>> &scopes, const std::function<void()> &before = {})
{
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", (pack / "dump").string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	EXPECT_TRUE(hd::Enabled());
	const std::array<SDL_Color, 256> colors = Palette();
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 8 * static_cast<int>(scopes.size()) + 4, 8, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 0);
	hd::SetTarget(pal);
	hd::NewScene();
	const Surface out(pal);
	sprite = Sprite();
	hd::RegisterSpriteList("Monsters\\" + family + "\\A.CL2", 0, ClxSpriteList { sprite.data() });
	if (before) before();
	for (size_t i = 0; i < scopes.size(); ++i) {
		const std::optional<hd::MonsterLook> look = scopes[i]();
		ClxDraw(out, { 4 + 8 * static_cast<int>(i), 3 }, ClxSpriteList { sprite.data() }[0]);
	}
	hd::Present(nullptr, pal);
	SDL_FreeSurface(pal);
	return LoadFrame(pack / "dump");
}

TEST(HdTest, LookPicksAreAPureFunctionOfTheItemSeed)
{
	// the same seed and slot: the same hash, on every client and every run (pinned: a change here changes every monster's look)
	EXPECT_EQ(hd::LookHash(0, 0), hd::LookHash(0, 0));
	EXPECT_NE(hd::LookHash(12345, 0), hd::LookHash(12345, 1)) << "each slot its own pick";
	EXPECT_EQ(hd::LookHash(0x12345678U, 0), 0xEBF611E1U);
	EXPECT_EQ(hd::LookHash(0x12345678U, 2), 0x296393D3U);
	const std::vector<uint32_t> weights { 2, 1, 1 };
	EXPECT_EQ(hd::LookPick(0, weights), 0U);
	EXPECT_EQ(hd::LookPick(1, weights), 0U);
	EXPECT_EQ(hd::LookPick(2, weights), 1U);
	EXPECT_EQ(hd::LookPick(3, weights), 2U);
	EXPECT_EQ(hd::LookPick(4, weights), 0U);
	EXPECT_EQ(hd::LookPick(7, { 0, 0 }), 0U) << "no weight: the first";
	// weights 2:1:1 over many seeds: the first (the 1997 look) about half, the others a quarter each; slots independent
	std::array<int, 3> counts {};
	int allFirst = 0;
	constexpr int N = 40000;
	for (uint32_t seed = 0; seed < N; ++seed) {
		++counts[hd::LookPick(hd::LookHash(seed * 2654435761U, 0), weights)];
		bool first = true;
		for (uint32_t slot = 0; slot < 3; ++slot)
			first = first && hd::LookPick(hd::LookHash(seed * 2654435761U, slot), weights) == 0;
		allFirst += first ? 1 : 0;
	}
	EXPECT_NEAR(counts[0] / double(N), 0.5, 0.015);
	EXPECT_NEAR(counts[1] / double(N), 0.25, 0.015);
	EXPECT_NEAR(counts[2] / double(N), 0.25, 0.015);
	EXPECT_NEAR(allFirst / double(N), 0.125, 0.01) << "every slot the 1997 look: 1/8";
}

TEST(HdTest, MonstersDrawTheLookTheirItemSeedPicks)
{
	const fs::path pack = LookPack("looka", true);
	std::vector<uint8_t> sprite;
	SDL_Surface *argb = nullptr;
	uint32_t swordBare = 0, axeRound = 0, swordRound = 0;
	argb = DrawMonsterLooks(pack, "looka", sprite,
	    {
	        []() { return std::optional<hd::MonsterLook> {}; },                                    // 0: no look scope
	        [&]() { return std::optional<hd::MonsterLook> { std::in_place, swordBare, false }; },  // 1
	        [&]() { return std::optional<hd::MonsterLook> { std::in_place, axeRound, false }; },   // 2
	        [&]() { return std::optional<hd::MonsterLook> { std::in_place, swordRound, false }; }, // 3
	        [&]() { return std::optional<hd::MonsterLook> { std::in_place, axeRound, true }; },    // 4: a unique
	    },
	    [&]() {
		    EXPECT_TRUE(hd::HasLooks());
		    swordBare = SeedFor("looka", "sword.-");
		    axeRound = SeedFor("looka", "axe.round");
		    swordRound = SeedFor("looka", "sword.round");
	    });
	ASSERT_NE(argb, nullptr);
	EXPECT_EQ(hd::Looks().families, 1U);
	// monster i: HD x 8 + 16 i + 2 col, y 6
	const auto expect = [&](int m, int col, SDL_Color c, const char *what) { ExpectColor(At(argb, 8 + 16 * m + 2 * col, 6), c.r, c.g, c.b, what); };
	expect(0, 0, TypeArt, "no look: the type's art");
	expect(1, 0, SwordLayer, "the sword's layer");
	expect(1, 1, BodyArt, "a marked shadow pixel stays under the body");
	ExpectColor(At(argb, 8 + 16 * 1 + 4, 6), 0, 0, 0, "a marked shadow pixel where nothing is: the shadow (black)");
	expect(1, 3, BodyArt, "no shield: the body");
	expect(2, 0, AxeLayer, "the axe's layer");
	expect(2, 3, RoundLayer, "the round shield's layer");
	expect(3, 0, SwordLayer, "the sword");
	expect(3, 3, RoundLayer, "with the round shield");
	expect(4, 0, TypeArt, "a unique: the type's art");
	expect(4, 3, TypeArt, "a unique: the type's art, right");
	EXPECT_GE(hd::Looks().onDraw, 3U) << "composed when first drawn (nothing ahead)";
	SDL_FreeSurface(argb);
	fs::remove_all(pack);
}

TEST(HdTest, ALooksBodyIsItsSwapsAndItsLayerTheSwapsOwnElseThePlainOne)
{
	const fs::path pack = LookPack("lookswap", true);
	{
		std::ofstream index(pack / "hd.txt", std::ios::app);
		const std::string stem = "sprite/monsters/lookswap/a";
		WriteLookPiece(pack, stem + "@sw/0.0.png", { Argb(TypeArt), Argb(TypeArt), Argb(TypeArt), Argb(TypeArt) }, index);
		WriteLookPiece(pack, stem + "@sw%body/0.0.png", { Argb(SwapBody), Argb(SwapBody), Argb(SwapBody), Argb(SwapBody) }, index);
		WriteLookPiece(pack, stem + "@sw%weapon.sword/0.0.png", { Argb(SwapSword), 0, 0, 0 }, index); // the swap's own sword; its axe: the plain one
	}
	std::array<uint8_t, 256> typeTrn;
	for (int i = 0; i < 256; ++i)
		typeTrn[i] = static_cast<uint8_t>(i);
	typeTrn[Own] = Swapped;
	std::vector<uint8_t> sprite;
	uint32_t sword = 0, axe = 0;
	SDL_Surface *argb = DrawMonsterLooks(pack, "lookswap", sprite,
	    {
	        [&]() { return std::optional<hd::MonsterLook> { std::in_place, sword, false }; },
	        [&]() { return std::optional<hd::MonsterLook> { std::in_place, axe, false }; },
	        [&]() { return std::optional<hd::MonsterLook> { std::in_place, axe, true }; },
	    },
	    [&]() {
		    sword = SeedFor("lookswap", "sword.-");
		    axe = SeedFor("lookswap", "axe.round");
		    const hd::NamedRecolour swap("Monsters\\lookswap\\SW"); // as InitMonsterTRN applies a type's TRN
		    ClxApplyTrans(ClxSpriteList { sprite.data() }, typeTrn.data());
	    });
	ASSERT_NE(argb, nullptr);
	const auto expect = [&](int m, int col, SDL_Color c, const char *what) { ExpectColor(At(argb, 8 + 16 * m + 2 * col, 6), c.r, c.g, c.b, what); };
	expect(0, 0, SwapSword, "the swap's own layer");
	expect(0, 2, SwapBody, "the swap's body");
	expect(1, 0, AxeLayer, "no layer of the swap's own: the plain path's");
	expect(1, 3, RoundLayer, "the plain path's shield");
	expect(2, 1, TypeArt, "a unique: its type's swap art");
	SDL_FreeSurface(argb);
	fs::remove_all(pack);
}

TEST(HdTest, WithoutLookLinesMonstersDrawAsBefore)
{
	const fs::path pack = LookPack("lookoff", false);
	std::vector<uint8_t> sprite;
	SDL_Surface *argb = DrawMonsterLooks(pack, "lookoff", sprite,
	    {
	        []() { return std::optional<hd::MonsterLook> { std::in_place, 7U, false }; },
	        []() { return std::optional<hd::MonsterLook> {}; },
	    },
	    [&]() {
		    EXPECT_FALSE(hd::HasLooks());
		    EXPECT_EQ(hd::LookOf("monsters/lookoff", 7), "");
		    hd::PreloadLooks(ClxSpriteListOrSheet { sprite.data(), 0 }, { 1, 2, 3 }); // (nothing to do)
	    });
	ASSERT_NE(argb, nullptr);
	EXPECT_EQ(hd::Looks().families, 0U);
	EXPECT_EQ(hd::Looks().waiting, 0U);
	for (int m = 0; m < 2; ++m)
		for (int col = 0; col < 4; ++col)
			ExpectColor(At(argb, 8 + 16 * m + 2 * col, 6), TypeArt.r, TypeArt.g, TypeArt.b, "no look lines: the type's art");
	SDL_FreeSurface(argb);
	fs::remove_all(pack);
}

TEST(HdTest, ACorpseKeepsTheLookOfItsMonsterOnItsLevel)
{
	const fs::path pack = LookPack("lookdead", true);
	std::vector<uint8_t> sprite;
	uint32_t axe = 0;
	std::string unnoted;
	SDL_Surface *argb = DrawMonsterLooks(pack, "lookdead", sprite,
	    {
	        []() { return std::optional<hd::MonsterLook> { std::in_place, Point { 5, 6 }, false }; },  // 0: noted
	        []() { return std::optional<hd::MonsterLook> { std::in_place, Point { 7, 8 }, false }; },  // 1: noted a unique
	        []() { return std::optional<hd::MonsterLook> { std::in_place, Point { 9, 10 }, false }; }, // 2: not noted: picked from the square
	        []() { return std::optional<hd::MonsterLook> { std::in_place, Point { 5, 6 }, true }; },   // 3: a unique's corpse (its TRN)
	    },
	    [&]() {
		    axe = SeedFor("lookdead", "axe.round");
		    hd::SetLookLevel(3, true);
		    hd::NoteCorpseLook({ 5, 6 }, axe, false);
		    hd::NoteCorpseLook({ 7, 8 }, axe, true);
		    EXPECT_EQ(hd::Looks().corpses, 2U);
		    hd::SetLookLevel(4, false); // another level: its own corpses
		    EXPECT_EQ(hd::Looks().corpses, 0U);
		    hd::NoteCorpseLook({ 5, 6 }, SeedFor("lookdead", "sword.-"), false);
		    hd::SetLookLevel(3, false); // back: the corpses noted there are still there
		    EXPECT_EQ(hd::Looks().corpses, 2U);
		    unnoted = hd::LookOf("monsters/lookdead", hd::LookHash(9U | (10U << 16), 0xC0FFEEU ^ 3U));
	    });
	ASSERT_NE(argb, nullptr);
	const auto expect = [&](int m, int col, SDL_Color c, const char *what) { ExpectColor(At(argb, 8 + 16 * m + 2 * col, 6), c.r, c.g, c.b, what); };
	expect(0, 0, AxeLayer, "the corpse's monster's look");
	expect(0, 3, RoundLayer, "the corpse's monster's look, right");
	expect(1, 0, TypeArt, "a unique's corpse: the type's art");
	const SDL_Color weapon = unnoted.compare(0, 3, "axe") == 0 ? AxeLayer : SwordLayer;
	expect(2, 0, weapon, "a corpse not noted (a game loaded again): a look picked from its square");
	expect(3, 0, TypeArt, "a unique's corpse (drawn through its TRN): the type's art");
	hd::SetLookLevel(3, true); // a new game: every corpse forgotten
	EXPECT_EQ(hd::Looks().corpses, 0U);
	SDL_FreeSurface(argb);
	fs::remove_all(pack);
}

TEST(HdTest, TheLooksOfTheLevelAreComposedAheadAndTakenByTheirFirstDraw)
{
	const fs::path pack = LookPack("lookahead", true);
	std::vector<uint8_t> sprite;
	uint32_t a = 0, b = 0;
	hd::LookUse before {}, afterPreload {};
	SDL_Surface *argb = DrawMonsterLooks(pack, "lookahead", sprite,
	    {
	        [&]() { return std::optional<hd::MonsterLook> { std::in_place, a, false }; },
	        [&]() { return std::optional<hd::MonsterLook> { std::in_place, b, false }; },
	    },
	    [&]() {
		    a = SeedFor("lookahead", "axe.round");
		    b = SeedFor("lookahead", "sword.-");
		    hd::SetLookLevel(1, true);
		    before = hd::Looks();
		    hd::PreloadLooks(ClxSpriteListOrSheet { sprite.data(), 0 }, { a, b, a, 12345U }); // (12345: a monster not drawn)
		    afterPreload = hd::Looks();
	    });
	ASSERT_NE(argb, nullptr);
	const std::string third = hd::LookOf("monsters/lookahead", 12345U);
	const uint32_t distinct = third == "axe.round" || third == "sword.-" ? 2U : 3U;
	EXPECT_EQ(afterPreload.ahead - before.ahead, distinct) << "each distinct look of the frame composed once";
	EXPECT_EQ(afterPreload.waiting, distinct);
	EXPECT_GT(afterPreload.waitingBytes, 0U);
	const hd::LookUse drawn = hd::Looks();
	EXPECT_EQ(drawn.taken - afterPreload.taken, 2U) << "the drawn looks took what was composed ahead";
	EXPECT_EQ(drawn.onDraw, afterPreload.onDraw) << "nothing composed by a draw";
	ExpectColor(At(argb, 8, 6), AxeLayer.r, AxeLayer.g, AxeLayer.b, "composed ahead: the axe");
	ExpectColor(At(argb, 8 + 6, 6), RoundLayer.r, RoundLayer.g, RoundLayer.b, "composed ahead: the round shield");
	ExpectColor(At(argb, 8 + 16, 6), SwordLayer.r, SwordLayer.g, SwordLayer.b, "composed ahead: the sword");
	hd::SetLookLevel(2, false); // the next level: what was made ahead and never drawn is let go of
	EXPECT_EQ(hd::Looks().waiting, 0U);
	SDL_FreeSurface(argb);
	fs::remove_all(pack);
}

TEST(HdTest, CroppedArtRendersCleanlyUnderDynamicLight)
{
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_cropped_dynlight";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		// Write a 8x32 HD image whose top 24 rows are completely transparent so CropRows trims it to storedTop=24, storedRows=8.
		fs::create_directories(pack / "sprite/monsters/crop");
		SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 8, 32, 32, SDL_PIXELFORMAT_ARGB8888);
		SDL_FillRect(s, nullptr, 0);
		SDL_Rect bottom { 0, 24, 8, 8 };
		SDL_FillRect(s, &bottom, SDL_MapRGBA(s->format, 200, 180, 160, 255));
		IMG_SavePNG(s, (pack / "sprite/monsters/crop/0.0.png").string().c_str());
		SDL_FreeSurface(s);
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		index << "image sprite/monsters/crop/0.0.png palettes/test.pal\n";
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 48, 32, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 0);
	hd::SetTarget(pal);
	const Surface out(pal);

	// 4x16 1x sprite (bottom 4 rows opaque, top 12 rows transparent)
	std::vector<uint8_t> clx = { 1, 0, 0, 0, 12, 0, 0, 0, 0, 0, 0, 0, 10, 0, 4, 0, 16, 0 };
	for (int row = 0; row < 12; ++row)
		clx.push_back(4); // 4 transparent pixels
	for (int row = 0; row < 4; ++row)
		clx.insert(clx.end(), { 0xFC, Own, Own, Own, Own });
	const uint32_t endOff = static_cast<uint32_t>(clx.size());
	clx[8] = static_cast<uint8_t>(endOff & 0xFF);
	clx[9] = static_cast<uint8_t>((endOff >> 8) & 0xFF);
	clx[10] = static_cast<uint8_t>((endOff >> 16) & 0xFF);
	clx[11] = static_cast<uint8_t>((endOff >> 24) & 0xFF);

	hd::RegisterSpriteList("Monsters\\Crop.CL2", 0, ClxSpriteList { clx.data() });
	hd::ForgetView(out);
	hd::SetViewTransform({ 10, 10 }, { 16, 20 }, false, 1);
	std::vector<uint8_t> dLight(24 * 24, 2);
	hd::SetDungeonLightGrid(dLight.data(), 24, 24);
	hd::DynamicLight light;
	light.wx = 10.5f;
	light.wy = 10.5f;
	light.wz = 1.2f;
	light.radius = 6.0f;
	light.r = 1.0f;
	light.g = 0.85f;
	light.b = 0.65f;
	light.intensity = 1.8f;
	light.flags = hd::LightFlagSpriteShadow;
	hd::SetDynamicLights(&light, 1);

	{
		const hd::ShadowCasterScope caster(10.0f, 10.0f, 18, 23);
		ClxDraw(out, { 16, 23 }, ClxSpriteList { clx.data() }[0]);
	}
	hd::RequestDump("cropped");
	hd::Present(nullptr, pal);

	SDL_Surface *hd = ReadPng((dump / "hd-cropped.png").string().c_str());
	ASSERT_NE(hd, nullptr);
	SDL_Surface *argb = SDL_ConvertSurfaceFormat(hd, SDL_PIXELFORMAT_ARGB8888, 0);
	SDL_FreeSurface(hd);
	// Opaque bottom rows of the sprite (1x y=20..23 -> HD y=40..47, x=32..39) must be dynamically lit and non-black
	const SDL_Color litPx = At(argb, 35, 44);
	EXPECT_GT(litPx.r, 80) << "cropped sprite opaque rows must render dynamically lit without corruption";
	EXPECT_GT(litPx.r, litPx.b) << "warm dynamic light should tint red > blue";
	// Transparent cropped top rows (1x y=8..19 -> HD y=16..39) must stay background (palette[0] = 100,100,100)
	const SDL_Color topPx = At(argb, 35, 20);
	ExpectColor(topPx, 100, 100, 100, "cropped transparent rows must not read out of bounds");

	SDL_FreeSurface(argb);
	SDL_FreeSurface(pal);
	hd::SetDynamicLights(nullptr, 0);
	hd::SetDungeonLightGrid(nullptr, 0, 0);
	fs::remove_all(pack);
}

TEST(HdTest, TheDynamicLightsStandABoxedObjectOnItsTile)
{
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_light_foot";
	fs::remove_all(pack);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		// an object's art box as the pack makes them: 16 pixels beside and below its 8 x 40 frame, 24 above (40 x 80, at scale 2)
		const std::string file = "sprite/objects/foot/0.0.png";
		fs::create_directories((pack / file).parent_path());
		SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 80, 160, 32, SDL_PIXELFORMAT_ARGB8888);
		SDL_FillRect(s, nullptr, SDL_MapRGBA(s->format, 200, 180, 160, 255));
		IMG_SavePNG(s, (pack / file).string().c_str());
		SDL_FreeSurface(s);
		AddPngText(pack / file, "hdbox", "-16 -24 40 80");
		index << "image " << file << " palettes/test.pal\n";
		WriteArt(pack, "sprite/monsters/foot/0.0.png", { 120, 60, 60, 255 }, index); // without a box
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	unsetenv("DEVILUTIONX_HD_DUMP");
	hd::Init();
	ASSERT_TRUE(hd::Enabled());
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 64, 100, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 0);
	hd::SetTarget(pal);
	hd::NewScene();
	const Surface out(pal);
	hd::ForgetView(out);
	// one 8 x 40 frame, every pixel Own
	std::vector<uint8_t> clx = { 1, 0, 0, 0, 12, 0, 0, 0, 0, 0, 0, 0, 6, 0, 8, 0, 40, 0 };
	for (int row = 0; row < 40; ++row)
		clx.insert(clx.end(), { 0xF8, Own, Own, Own, Own, Own, Own, Own, Own });
	const auto end = static_cast<uint32_t>(clx.size());
	for (int i = 0; i < 4; ++i)
		clx[8 + i] = static_cast<uint8_t>(end >> (8 * i));
	std::vector<uint8_t> monster = clx;
	hd::RegisterSpriteList("Objects\\Foot.CL2", 0, ClxSpriteList { clx.data() });
	hd::RegisterSpriteList("Monsters\\Foot.CL2", 0, ClxSpriteList { monster.data() });
	ClxDraw(out, { 2, 50 }, ClxSpriteList { monster.data() }[0]); // its frame's rows 11..50
	ClxDraw(out, { 28, 80 }, ClxSpriteList { clx.data() }[0]);    // rows 41..80; its art box 17..96

	// The tile's floor centre is 16 rows above the bottom of the 1997 frame, wherever the art's box ends
	EXPECT_EQ(hd::SpriteFootRow(80), 65);
	EXPECT_EQ(hd::LightFootRowAt(30, 60), hd::SpriteFootRow(80)) << "the object's pixels stand on its tile, not 12 rows above its box's bottom (85)";
	EXPECT_EQ(hd::LightFootRowAt(30, 41), hd::SpriteFootRow(80)) << "its top row, too";
	EXPECT_EQ(hd::LightFootRowAt(5, 30), hd::SpriteFootRow(50)) << "a sprite without a box stands on its tile as well";
	EXPECT_EQ(hd::LightFootRowAt(60, 5), -1) << "where no art was drawn";

	hd::Present(nullptr, pal);
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

/** An 8 x 8 (or ``w`` x ``h``) picture of ``c``, and its normal map: the normal (``nx``, ``ny``, in the world's tile axes) left of ``split``, (``nx2``, ``ny2``) from it on. */
void WriteLitArt(const fs::path &pack, const std::string &file, SDL_Color c, int w, int h, int split, float nx, float ny, float nx2, float ny2, std::ofstream &index)
{
	WriteTileArt(pack, file, c, w, h, index);
	const auto enc = [](float v) { return static_cast<uint8_t>(std::lround((v + 1.0f) * 127.5f)); };
	fs::create_directories((pack / "normal" / file).parent_path());
	SDL_Surface *n = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
	SDL_Rect left { 0, 0, split, h };
	SDL_Rect right { split, 0, w - split, h };
	SDL_FillRect(n, &left, SDL_MapRGBA(n->format, enc(nx), enc(ny), 200, 255)); // (roughness 200: matte)
	SDL_FillRect(n, &right, SDL_MapRGBA(n->format, enc(nx2), enc(ny2), 200, 255));
	IMG_SavePNG(n, (pack / "normal" / file).string().c_str());
	SDL_FreeSurface(n);
}

constexpr SDL_Color CastArt = { 180, 180, 180, 255 };
constexpr uint32_t CastLightId = 0x6000;

/**
 * Draws a dungeon scene lit dynamically (scale 2, the view's first tile 10,10): a wall (pillar 7 of tileset "castwall") at the top, its pixels at
 * (24, 8) facing the caster and at (40, 8) facing away; a caster at (20..23, 37..40) and another monster at (52..55, 37..40), each figure's
 * left half facing screen-left and its right half screen-right. With ``cast``, the caster casts a spell of that kind ``envelope`` of the way
 * up (its light stands at the caster's feet, tile 10.75, 11.5). One more light, far from all of them, keeps the dynamic lights on. Returns
 * the HD frame.
 */
SDL_Surface *DrawCastScene(const std::string &name, std::optional<hd::CastKind> cast, float envelope)
{
	const fs::path pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		constexpr float D = 0.7f;
		WriteLitArt(pack, "sprite/monsters/caster/0.0.png", CastArt, 8, 8, 4, -D, D, D, -D, index);
		WriteLitArt(pack, "sprite/monsters/other/0.0.png", CastArt, 8, 8, 4, -D, D, D, -D, index);
		WriteLitArt(pack, "tile/castwall/7.png", CastArt, 128, 64, 64, D, D, -D, -D, index); // (the wall's left half faces the room, its right half away)
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	if (!hd::Enabled()) return nullptr;
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 64, 64, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 0);
	hd::SetTarget(pal);
	hd::NewScene();
	const Surface out(pal);
	hd::ForgetView(out);
	hd::SetViewTransform({ 10, 10 }, { 16, 20 }, false, 1);
	hd::SetOcclusionGrid(nullptr, 0, 0);
	std::vector<uint8_t> dLight(24 * 24, 2);
	hd::SetDungeonLightGrid(dLight.data(), 24, 24);
	std::vector<hd::DynamicLight> lights(1);
	lights[0].wx = 16.0f;
	lights[0].wy = 16.0f;
	lights[0].radius = 0.5f;
	lights[0].flags = 0;
	if (cast) lights.push_back(hd::CastLight(*cast, envelope, 10.75f, 11.5f, CastLightId));
	hd::SetDynamicLights(lights.data(), lights.size());

	hd::SetTileset("castwall"); // (a tileset of its own: the pillar tests' "t" leaves its pillar 7 behind in the layer)
	{
		const hd::PillarScope pillar(out, { 0, 31 }, 7, 1, { 10, 10 });
		const uint8_t art = Own;
		for (const int x : { 24, 40 }) {
			uint8_t *dst = static_cast<uint8_t *>(pal->pixels) + 8 * pal->pitch + x;
			*dst = Own;
			hd::Mark(dst, &art, 1);
		}
	}
	std::vector<uint8_t> caster = Sprite();
	std::vector<uint8_t> other = Sprite();
	hd::RegisterSpriteList("Monsters\\Caster.CL2", 0, ClxSpriteList { caster.data() });
	hd::RegisterSpriteList("Monsters\\Other.CL2", 0, ClxSpriteList { other.data() });
	{
		const hd::CastGlowScope glow(cast ? hd::CastGlowOf(*cast, envelope, CastLightId) : hd::CastGlow {});
		ClxDraw(out, { 20, 40 }, ClxSpriteList { caster.data() }[0]);
	}
	ClxDraw(out, { 52, 40 }, ClxSpriteList { other.data() }[0]);
	hd::RequestDump(name);
	hd::Present(nullptr, pal);

	SDL_Surface *frame = ReadPng((dump / ("hd-" + name + ".png")).string().c_str());
	SDL_Surface *argb = frame != nullptr ? SDL_ConvertSurfaceFormat(frame, SDL_PIXELFORMAT_ARGB8888, 0) : nullptr;
	if (frame != nullptr) SDL_FreeSurface(frame);
	hd::SetTileset("");
	hd::SetDynamicLights(nullptr, 0);
	hd::SetDungeonLightGrid(nullptr, 0, 0);
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
	return argb;
}

// HD pixels of DrawCastScene (scale 2): the caster's left and right halves, the other monster's, and the wall's two
constexpr Point CasterLeft { 41, 77 };
constexpr Point CasterRight { 46, 77 };
constexpr Point OtherLeft { 105, 77 };
constexpr Point OtherRight { 110, 77 };
constexpr Point WallFacing { 49, 17 };
constexpr Point WallAway { 81, 17 };

SDL_Color At(SDL_Surface *hd, Point p)
{
	return At(hd, p.x, p.y);
}

TEST(HdTest, ACastersPixelsBrightenEvenlyInItsSpellsColourWhateverWayTheyFace)
{
	SDL_Surface *none = DrawCastScene("cast_none", std::nullopt, 0.0f);
	SDL_Surface *fire = DrawCastScene("cast_fire", hd::CastKind::Fire, 1.0f);
	SDL_Surface *lightning = DrawCastScene("cast_lightning", hd::CastKind::Lightning, 1.0f);
	ASSERT_NE(none, nullptr);
	ASSERT_NE(fire, nullptr);
	ASSERT_NE(lightning, nullptr);

	const SDL_Color before = At(none, CasterLeft);
	ExpectColor(At(none, CasterRight), before.r, before.g, before.b, "without a cast both halves of the caster take the same ambient light");
	for (SDL_Surface *frame : { fire, lightning }) {
		const SDL_Color left = At(frame, CasterLeft);
		const SDL_Color right = At(frame, CasterRight);
		EXPECT_NEAR(left.r, right.r, 1) << "the glow lights the caster from all sides: its halves facing apart brighten alike";
		EXPECT_NEAR(left.g, right.g, 1);
		EXPECT_NEAR(left.b, right.b, 1);
	}
	const SDL_Color warm = At(fire, CasterLeft);
	EXPECT_GT(warm.r, before.r + 30) << "a fire cast brightens its caster";
	EXPECT_GT(warm.r - before.r, warm.b - before.b + 20) << "in fire's warm orange";
	const SDL_Color cold = At(lightning, CasterLeft);
	EXPECT_GT(cold.b, before.b + 30) << "a lightning cast brightens its caster";
	EXPECT_GT(cold.b - before.b, cold.r - before.r + 20) << "in lightning's cold blue";

	// The same light on a figure that isn't its caster lights it by its normals, as every light does
	const SDL_Color otherLeft = At(fire, OtherLeft);
	const SDL_Color otherRight = At(fire, OtherRight);
	EXPECT_GT(std::abs(otherLeft.r - otherRight.r), 15) << "the cast's light is a point light for everyone but its caster";
	EXPECT_GT(otherLeft.r, otherRight.r) << "the half facing the caster is the brighter";

	SDL_FreeSurface(none);
	SDL_FreeSurface(fire);
	SDL_FreeSurface(lightning);
}

TEST(HdTest, ACastLightsTheWallFacingItsCaster)
{
	SDL_Surface *none = DrawCastScene("cast_wall_none", std::nullopt, 0.0f);
	SDL_Surface *fire = DrawCastScene("cast_wall_fire", hd::CastKind::Fire, 1.0f);
	ASSERT_NE(none, nullptr);
	ASSERT_NE(fire, nullptr);
	const SDL_Color facingBefore = At(none, WallFacing);
	const SDL_Color facing = At(fire, WallFacing);
	const SDL_Color awayBefore = At(none, WallAway);
	const SDL_Color away = At(fire, WallAway);
	EXPECT_GT(facing.r, facingBefore.r + 20) << "the wall facing the caster takes the cast's light";
	EXPECT_GT(facing.r - facingBefore.r, facing.b - facingBefore.b) << "in fire's colour";
	EXPECT_GT(facing.r - facingBefore.r, away.r - awayBefore.r + 20) << "the wall facing away takes much less of it";
	SDL_FreeSurface(none);
	SDL_FreeSurface(fire);
}

TEST(HdTest, AMagicCastIsVioletLikeItsEffect)
{
	const hd::CastGlow glow = hd::CastGlowOf(hd::CastKind::Magic, 1.0f, CastLightId);
	EXPECT_GT(glow.b, glow.r) << "violet: blue first";
	EXPECT_GT(glow.r, glow.g) << "then red, little green";
	const hd::DynamicLight light = hd::CastLight(hd::CastKind::Magic, 1.0f, 10.0f, 10.0f, CastLightId);
	EXPECT_EQ(light.b, hd::MagicCastLightColour.b);
	EXPECT_NE(light.g, hd::HolyLightColour.g) << "not Holy Bolt's and Healing's pale gold";
}

TEST(HdTest, OutsideACastAnimationNothingGlowsOrIsLit)
{
	// The light ramps up to the frame the spell is released and down to the animation's end: none at either end, never a step
	EXPECT_EQ(hd::CastEnvelope(0.0f, 0.5f), 0.0f);
	EXPECT_EQ(hd::CastEnvelope(1.0f, 0.5f), 0.0f);
	EXPECT_FLOAT_EQ(hd::CastEnvelope(0.6f, 0.6f), 1.0f);
	float last = 0.0f;
	for (int i = 1; i <= 12; ++i) {
		const float e = hd::CastEnvelope(0.6f * static_cast<float>(i) / 12.0f, 0.6f);
		EXPECT_GT(e, last) << "rising, step " << i;
		EXPECT_LT(e - last, 0.2f) << "smoothly, step " << i;
		last = e;
	}
	for (int i = 1; i <= 8; ++i) {
		const float e = hd::CastEnvelope(0.6f + 0.4f * static_cast<float>(i) / 8.0f, 0.6f);
		EXPECT_LT(e, last) << "falling, step " << i;
		EXPECT_LT(last - e, 0.3f) << "smoothly, step " << i;
		last = e;
	}
	const hd::CastGlow dark = hd::CastGlowOf(hd::CastKind::Fire, 0.0f, CastLightId);
	EXPECT_EQ(dark.r + dark.g + dark.b, 0.0f);
	EXPECT_EQ(hd::CastLight(hd::CastKind::Lightning, 0.0f, 10.0f, 10.0f, CastLightId).intensity, 0.0f);

	// A cast at the very start (or end) of its animation draws exactly what no cast draws
	SDL_Surface *none = DrawCastScene("cast_off_none", std::nullopt, 0.0f);
	SDL_Surface *start = DrawCastScene("cast_off_start", hd::CastKind::Fire, hd::CastEnvelope(0.0f, 0.5f));
	ASSERT_NE(none, nullptr);
	ASSERT_NE(start, nullptr);
	ASSERT_EQ(none->w, start->w);
	ASSERT_EQ(none->h, start->h);
	int differing = 0;
	for (int y = 0; y < none->h; ++y)
		for (int x = 0; x < none->w; ++x) {
			const SDL_Color a = At(none, x, y);
			const SDL_Color b = At(start, x, y);
			if (a.r != b.r || a.g != b.g || a.b != b.b) ++differing;
		}
	EXPECT_EQ(differing, 0);
	SDL_FreeSurface(none);
	SDL_FreeSurface(start);
}

/** A sprite list of ``frames`` frames, each as Sprite()'s (4 x 4 of Own). */
std::vector<uint8_t> SpriteListOf(uint32_t frames)
{
	std::vector<uint8_t> data;
	const auto le32 = [&](uint32_t v) {
		for (int i = 0; i < 4; ++i)
			data.push_back(static_cast<uint8_t>(v >> (8 * i)));
	};
	const uint32_t header = 4 + 4 * (frames + 1);
	le32(frames);
	for (uint32_t f = 0; f <= frames; ++f)
		le32(header + 26 * f);
	for (uint32_t f = 0; f < frames; ++f) {
		data.insert(data.end(), { 6, 0, 4, 0, 4, 0 });
		for (int row = 0; row < 4; ++row)
			data.insert(data.end(), { 0xFC, Own, Own, Own, Own });
	}
	return data;
}

/**
 * Draws a scene of two monsters and a flame (an object drawn unlit, as a town's fire is) at scale 2, the view's first tile 10,10: the
 * monster "in" on square 10, 11 (1x 20..23 x 37..40), the monster "out" and the flame on square 11, 11 (52..55 and 44..47 x 37..40). With
 * ``lights``, a light by the monsters; ``region``: the squares the lights light (24 x 24, hd::SetDynamicLightRegion), none: all of them.
 * Returns the HD frame.
 */
SDL_Surface *DrawRegionScene(const std::string &name, bool lights, const std::vector<uint8_t> *region)
{
	const fs::path pack = fs::temp_directory_path() / ("devilutionx_hd_" + name);
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteLitArt(pack, "sprite/monsters/in/0.0.png", CastArt, 8, 8, 4, 0.0f, 0.0f, 0.0f, 0.0f, index);
		WriteLitArt(pack, "sprite/monsters/out/0.0.png", CastArt, 8, 8, 4, 0.0f, 0.0f, 0.0f, 0.0f, index);
		WriteLitArt(pack, "sprite/objects/flame/0.0.png", CastArt, 8, 8, 4, 0.0f, 0.0f, 0.0f, 0.0f, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	if (!hd::Enabled()) return nullptr;
	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 64, 64, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, 0);
	hd::SetTarget(pal);
	hd::NewScene();
	const Surface out(pal);
	hd::ForgetView(out);
	hd::SetViewTransform({ 10, 10 }, { 16, 20 }, false, 1);
	hd::SetOcclusionGrid(nullptr, 0, 0);
	std::vector<uint8_t> dLight(24 * 24, 2);
	hd::SetDungeonLightGrid(dLight.data(), 24, 24);
	hd::SetDynamicLightRegion(region != nullptr ? region->data() : nullptr, 24, 24);
	hd::DynamicLight light;
	light.wx = 11.0f;
	light.wy = 12.0f;
	light.wz = 1.0f;
	light.radius = 6.0f;
	light.intensity = 1.5f;
	light.flags = 0;
	hd::SetDynamicLights(lights ? &light : nullptr, lights ? 1 : 0);

	std::vector<uint8_t> in = Sprite();
	std::vector<uint8_t> outside = Sprite();
	std::vector<uint8_t> flame = Sprite();
	hd::RegisterSpriteList("Monsters\\In.CL2", 0, ClxSpriteList { in.data() });
	hd::RegisterSpriteList("Monsters\\Out.CL2", 0, ClxSpriteList { outside.data() });
	hd::RegisterSpriteList("Objects\\Flame.CL2", 0, ClxSpriteList { flame.data() });
	ClxDraw(out, { 20, 40 }, ClxSpriteList { in.data() }[0]);
	ClxDraw(out, { 52, 40 }, ClxSpriteList { outside.data() }[0]);
	ClxDraw(out, { 44, 40 }, ClxSpriteList { flame.data() }[0]);
	hd::RequestDump(name);
	hd::Present(nullptr, pal);

	SDL_Surface *frame = ReadPng((dump / ("hd-" + name + ".png")).string().c_str());
	SDL_Surface *argb = frame != nullptr ? SDL_ConvertSurfaceFormat(frame, SDL_PIXELFORMAT_ARGB8888, 0) : nullptr;
	if (frame != nullptr) SDL_FreeSurface(frame);
	hd::SetDynamicLights(nullptr, 0);
	hd::SetDynamicLightRegion(nullptr, 0, 0);
	hd::SetDungeonLightGrid(nullptr, 0, 0);
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
	return argb;
}

bool SameColor(SDL_Color a, SDL_Color b)
{
	return a.r == b.r && a.g == b.g && a.b == b.b;
}

TEST(HdTest, TheDynamicLightsLightOnlyTheSquaresOfTheirRegion)
{
	// (a lit town: its dark inside's squares are lit by its fires and candles, the street around it stays in daylight)
	constexpr Point InPx { 42, 77 }, OutPx { 106, 77 }, FlamePx { 90, 77 };
	SDL_Surface *graded = DrawRegionScene("region_graded", false, nullptr); // no lights: graded by the game's light
	SDL_Surface *dungeon = DrawRegionScene("region_dungeon", true, nullptr);
	std::vector<uint8_t> inside(24 * 24, 0);
	inside[11 * 24 + 10] = 1; // square 10, 11
	SDL_Surface *room = DrawRegionScene("region_room", true, &inside);
	std::vector<uint8_t> everywhere(24 * 24, 1);
	SDL_Surface *all = DrawRegionScene("region_all", true, &everywhere);
	std::vector<uint8_t> none(24 * 24, 0);
	SDL_Surface *closed = DrawRegionScene("region_closed", true, &none);
	ASSERT_NE(graded, nullptr);
	ASSERT_NE(dungeon, nullptr);
	ASSERT_NE(room, nullptr);
	ASSERT_NE(all, nullptr);
	ASSERT_NE(closed, nullptr);

	EXPECT_FALSE(SameColor(At(dungeon, InPx.x, InPx.y), At(graded, InPx.x, InPx.y))) << "the lights light a monster";
	EXPECT_TRUE(SameColor(At(room, InPx.x, InPx.y), At(dungeon, InPx.x, InPx.y))) << "on a square of the region, as in a dungeon";
	EXPECT_TRUE(SameColor(At(room, OutPx.x, OutPx.y), At(graded, OutPx.x, OutPx.y))) << "off it, graded as without lights";
	EXPECT_TRUE(SameColor(At(all, OutPx.x, OutPx.y), At(dungeon, OutPx.x, OutPx.y)));
	EXPECT_FALSE(SameColor(At(dungeon, FlamePx.x, FlamePx.y), At(graded, FlamePx.x, FlamePx.y))) << "a dungeon lights what it draws unlit";
	EXPECT_TRUE(SameColor(At(all, FlamePx.x, FlamePx.y), At(graded, FlamePx.x, FlamePx.y))) << "a region never lights a flame drawn unlit";
	for (const Point p : { InPx, OutPx, FlamePx })
		EXPECT_TRUE(SameColor(At(closed, p.x, p.y), At(graded, p.x, p.y))) << "an empty region: nothing is lit " << p;

	for (SDL_Surface *s : { graded, dungeon, room, all, closed })
		SDL_FreeSurface(s);
}

TEST(HdTest, LooksComposedInTheBackgroundStopAtShutdown)
{
	// a monster spawned during play: thousands of frames composed ahead on the look worker's threads (engine-pin-1209: 11.7k still to do
	// at quit, which crashed in SDL and the heap); Shutdown stops them and waits, however much is left, and a pack loaded again works
	constexpr uint32_t Frames = 300;
	const std::string family = "lookstop";
	const fs::path pack = fs::temp_directory_path() / ("devilutionx_hd_look_" + family);
	fs::remove_all(pack);
	fs::create_directories(pack / "palettes");
	{
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : Palette())
			pal << c.r << c.g << c.b;
	}
	{
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\nsilhouette free\n";
		index << "look monsters/" << family << " weapon sword axe\nlook monsters/" << family << " shield -:1 round:1\n";
		const std::string stem = "sprite/monsters/" + family + "/a";
		for (uint32_t f = 0; f < Frames; ++f) {
			const std::string frame = "/0." + std::to_string(f) + ".png";
			WriteLookPiece(pack, stem + frame, { Argb(TypeArt), Argb(TypeArt), Argb(TypeArt), Argb(TypeArt) }, index);
			WriteLookPiece(pack, stem + "%body" + frame, { Argb(BodyArt), Argb(BodyArt), 0, Argb(BodyArt) }, index);
			WriteLookPiece(pack, stem + "%weapon.sword" + frame, { Argb(SwordLayer), 0, 0, 0 }, index);
			WriteLookPiece(pack, stem + "%weapon.axe" + frame, { Argb(AxeLayer), 0, 0, 0 }, index);
			WriteLookPiece(pack, stem + "%shield.round" + frame, { 0, 0, 0, Argb(RoundLayer) }, index);
		}
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	unsetenv("DEVILUTIONX_HD_DUMP");
	const std::vector<uint8_t> list = SpriteListOf(Frames);
	std::vector<uint32_t> seeds;
	for (uint32_t seed = 1; seed <= 64; ++seed)
		seeds.push_back(seed);
	const auto start = [&](int level) {
		hd::Init();
		ASSERT_TRUE(hd::Enabled());
		hd::RegisterSpriteList("Monsters\\" + family + "\\A.CL2", 0, ClxSpriteList { list.data() });
		hd::SetLookLevel(level, true);
	};

	for (int round = 0; round < 3; ++round) {
		start(round + 1);
		const uint32_t before = hd::Looks().ahead;
		// several requests queued on the worker, the first running on its threads, then an early shutdown
		for (int request = 0; request < 3; ++request)
			hd::PreloadLooks(ClxSpriteListOrSheet { list.data(), 0 }, seeds, /*background=*/true);
		if (round == 1) std::this_thread::sleep_for(std::chrono::milliseconds(5)); // (one of them part way through)
		hd::Shutdown();
		const uint32_t stopped = hd::Looks().ahead;
		EXPECT_LE(stopped - before, Frames * 4) << "each look of each frame at most once";
		// (what a request made is counted when it ends: one still running after Shutdown would show within a second)
		for (int wait = 0; wait < 20 && hd::Looks().ahead == stopped; ++wait)
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		EXPECT_EQ(hd::Looks().ahead, stopped) << "nothing composed after Shutdown";
		hd::Shutdown(); // (again: nothing to stop)
	}

	// after a Shutdown, the pack loaded again composes ahead as before: every look of every frame, once
	start(10);
	std::vector<std::string> keys;
	for (const uint32_t seed : seeds) {
		const std::string key = hd::LookOf("monsters/" + family, seed);
		if (std::find(keys.begin(), keys.end(), key) == keys.end()) keys.push_back(key);
	}
	const uint32_t before = hd::Looks().ahead;
	hd::PreloadLooks(ClxSpriteListOrSheet { list.data(), 0 }, seeds);
	EXPECT_EQ(hd::Looks().ahead - before, Frames * keys.size());
	EXPECT_EQ(hd::Looks().waiting, Frames * keys.size());
	hd::Shutdown();
	hd::SetLookLevel(11, true);
	fs::remove_all(pack);
}

TEST(HdTest, DrawTileAllShapesAndMasks)
{
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_drawtile_shapes";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream palFile(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			palFile << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteTileArt(pack, "tile/dt/1.png", FrontArt, 128, 64, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());
	hd::SetTileset("dt");

	std::array<std::array<uint8_t, LightTableSize>, NumLightingLevels> lmTables {};
	for (auto &t : lmTables)
		for (size_t i = 0; i < LightTableSize; ++i)
			t[i] = static_cast<uint8_t>(i);

	// Test all 6 TileTypes x Solid / Transparent / Left / Right
	const TileType allTypes[] = {
		TileType::Square,
		TileType::TransparentSquare,
		TileType::LeftTriangle,
		TileType::RightTriangle,
		TileType::LeftTrapezoid,
		TileType::RightTrapezoid,
	};
	const MaskType allMasks[] = { MaskType::Solid, MaskType::Transparent, MaskType::Left, MaskType::Right };
	for (const TileType tt : allTypes) {
		for (const MaskType mt : allMasks) {
			SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 64, 32, 8, SDL_PIXELFORMAT_INDEX8);
			SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
			SDL_FillRect(pal, nullptr, BackgroundIndex);
			hd::SetTarget(pal);
			std::vector<uint8_t> lmBuf(static_cast<size_t>(pal->pitch) * pal->h, 0);
			const Lightmap lm(static_cast<const uint8_t *>(pal->pixels), lmBuf, static_cast<uint16_t>(pal->pitch), lmTables, lmTables[0].data(), lmTables[15].data());
			{
				const Surface out(pal);
				const hd::PillarScope pillar(out, { 0, 31 }, 1, 1);
				hd::DrawTile(out, lm, { 0, 31 }, tt, 32, mt);
			}
			hd::Present(nullptr, pal);
			SDL_Surface *frame = LoadFrame(dump);
			ASSERT_NE(frame, nullptr);
			// Center of right half (lo x=20, y=16 -> HD x=40, y=32) is inside Square/TransparentSquare/LeftTrapezoid/RightTrapezoid
			// and for LeftTriangle (k=15 -> spanL=0..32) and RightTriangle (k=15 -> spanR=32) all 32 px of row y=16 are inside!
			const SDL_Color got = At(frame, 40, 32);
			if (mt == MaskType::Solid) {
				ExpectColor(got, FrontArt.r, FrontArt.g, FrontArt.b, "Solid tile pixel");
			} else if (mt == MaskType::Transparent) {
				ExpectColor(got, (FrontArt.r + Background.r) / 2, (FrontArt.g + Background.g) / 2, (FrontArt.b + Background.b) / 2, "Transparent tile pixel");
			} else if (mt == MaskType::Left) {
				// k=15: prefix = -32 + 30 = -2 -> xOff=20 is opaque! At k=25 (y=6, HD y=12): prefix = 18 -> xOff=10 (HD x=20) is blended (for Square/Trapezoid)
				ExpectColor(got, FrontArt.r, FrontArt.g, FrontArt.b, "MaskType::Left opaque region");
			} else {
				// MaskType::Right: k=15: prefix = 64 - 30 = 34 -> xOff=20 is opaque; at k=25 (y=6): prefix = 14 -> xOff=20 is blended
				ExpectColor(got, FrontArt.r, FrontArt.g, FrontArt.b, "MaskType::Right opaque lower half");
			}
			// Verify triangle cutout outside span: LeftTriangle at k=0 (y=31, HD y=62) has spanL=30, so lo x=2 (HD x=4) must stay Background
			if (tt == TileType::LeftTriangle || tt == TileType::LeftTrapezoid) {
				ExpectColor(At(frame, 4, 62), Background.r, Background.g, Background.b, "Left cutout stays Background");
			}
			if (tt == TileType::RightTriangle || tt == TileType::RightTrapezoid) {
				ExpectColor(At(frame, 60, 62), Background.r, Background.g, Background.b, "Right cutout stays Background");
			}
			SDL_FreeSurface(frame);
			SDL_FreeSurface(pal);
		}
	}
	hd::SetTileset("");
	fs::remove_all(pack);
}

TEST(HdTest, MissingPillarArtStopsTheGame)
{
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_missing_pillar";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream palFile(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			palFile << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteTileArt(pack, "tile/mp/1.png", FrontArt, 128, 64, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());
	hd::SetTileset("mp");

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 64, 32, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	std::vector<uint8_t> lmBuf(static_cast<size_t>(pal->pitch) * pal->h, 0);
	std::array<std::array<uint8_t, LightTableSize>, NumLightingLevels> lmTables {};
	const Lightmap lm(static_cast<const uint8_t *>(pal->pixels), lmBuf, static_cast<uint16_t>(pal->pitch), lmTables, lmTables[0].data(), lmTables[15].data());
	{
		const Surface out(pal);
		const MissingArtExpected missing;
		{
			const hd::PillarScope pillar(out, { 0, 31 }, 99, 1, { 12, 34 }); // pillar 99 of a tileset the pack has art for: none of its own
			EXPECT_TRUE(hd::DrawTile(out, lm, { 0, 31 }, TileType::Square, 32, MaskType::Solid));
		}
		ExpectMissingArt("pillar 99 of tileset mp at 12,34", "tile/mp/99.png", "file not found");
		{
			const hd::PillarScope pillar(out, { 0, 31 }, 1, 1); // its art: no report
			EXPECT_TRUE(hd::DrawTile(out, lm, { 0, 31 }, TileType::Square, 32, MaskType::Solid));
		}
		EXPECT_TRUE(MissingArtMessages.empty());
		hd::SetTileset("nothing"); // a tileset the pack has no art for at all: drawing it stops the game too
		{
			const hd::PillarScope pillar(out, { 0, 31 }, 99, 1, { 5, 6 });
			EXPECT_TRUE(hd::DrawTile(out, lm, { 0, 31 }, TileType::Square, 32, MaskType::Solid));
		}
		ExpectMissingArt("pillar 99 of tileset nothing at 5,6", "tile/nothing/99.png", "the pack has no art for tileset nothing");
	}
	hd::SetTileset("");
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

TEST(HdTest, PrimitiveWritingIndex254OverHdArtIsVisible)
{
	// Regression test for cut2 loading bar (interfac.cpp BarColor[2] = 254): palette index 254 must never collide with HdSentinel (0xFE)
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_prim254";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	std::array<SDL_Color, 256> colors = Palette();
	colors[254] = { 220, 40, 210, 255 }; // distinct magenta-pink for index 254
	{
		fs::create_directories(pack / "palettes");
		std::ofstream palFile(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			palFile << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteArt(pack, "sprite/cut2/bg/0.0.png", FrontArt, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 32, 16, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	static std::vector<uint8_t> sp;
	sp = Sprite();
	hd::RegisterSpriteList("Cut2\\Bg.CL2", 0, ClxSpriteList { sp.data() });
	const Surface out(pal);
	ClxDraw(out, { 4, 7 }, ClxSpriteList { sp.data() }[0]); // covers x=4..7, y=4..7

	// Draw a 2D bar of palette index 254 via SDL_FillRect + hd::ClearRect (as interfac.cpp does) and via DrawHorizontalLine
	SDL_Rect bar { 4, 4, 2, 2 };
	SDL_FillRect(pal, &bar, 254);
	hd::ClearRect(pal, bar);
	DrawHorizontalLine(out, { 4, 6 }, 2, 254);

	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 8, 8), 220, 40, 210, "ClearRect: index 254 bar visible over HD art");
	ExpectColor(At(frame, 8, 12), 220, 40, 210, "DrawHorizontalLine: index 254 line visible over HD art");
	ExpectColor(At(frame, 14, 14), FrontArt.r, FrontArt.g, FrontArt.b, "uncovered HD art remains intact");
	SDL_FreeSurface(frame);
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

TEST(HdTest, MarkUiOccludesEarlierFxOverlay)
{
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_markui_fx";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> colors = Palette();
	{
		fs::create_directories(pack / "palettes");
		std::ofstream palFile(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			palFile << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteArt(pack, "sprite/uifx/a/0.0.png", FrontArt, index);
		WriteEffect(pack, "fx/uifx/a/0.0.png", 8, 8, "0 0 4 4", { { 0, 0, 0xFF00F000U }, { 6, 0, 0xFF00F000U } }, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 24, 16, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	hd::NewScene();
	static std::vector<uint8_t> sp;
	sp = Sprite();
	hd::RegisterSpriteList("UiFx\\A.CL2", 0, ClxSpriteList { sp.data() });
	ClxDraw(Surface(pal), { 4, 7 }, ClxSpriteList { sp.data() }[0]);

	// Mark UI over left half (lo x=4..5, y=4..7) with Unique colour: earlier fx/ overlay must not bleed through
	const uint32_t uiSerial = hd::NextUiSerial();
	ASSERT_NE(uiSerial, 0U);
	for (int y = 4; y < 8; ++y) {
		uint8_t *dst = static_cast<uint8_t *>(pal->pixels) + y * pal->pitch + 4;
		dst[0] = Unique;
		dst[1] = Unique;
		hd::MarkUi(dst, 2, uiSerial);
	}
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	ASSERT_NE(frame, nullptr);
	const SDL_Color u = colors[Unique];
	ExpectColor(At(frame, 8, 8), u.r, u.g, u.b, "MarkUi pixels occlude earlier fx/ overlay");
	const SDL_Color unoccluded = At(frame, 14, 8);
	EXPECT_GT(unoccluded.g, FrontArt.g + 50) << "uncovered right half still receives green fx/ overlay";
	SDL_FreeSurface(frame);
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

TEST(HdTest, TintInventorySlotOverDirectHdArt)
{
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_tint_inv";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	std::array<SDL_Color, 256> colors = Palette();
	colors[197] = { 200, 40, 40, 255 };
	{
		fs::create_directories(pack / "palettes");
		std::ofstream palFile(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			palFile << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteArt(pack, "sprite/invslot/a/0.0.png", FrontArt, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 24, 16, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, colors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	static std::vector<uint8_t> sp;
	sp = Sprite();
	hd::RegisterSpriteList("InvSlot\\A.CL2", 0, ClxSpriteList { sp.data() });
	const Surface out(pal);
	ClxDraw(out, { 4, 7 }, ClxSpriteList { sp.data() }[0]);
	std::array<uint8_t, 256> lut {};
	lut.fill(197);
	EXPECT_TRUE(hd::Tint(out, { { 4, 4 }, { 2, 4 } }, 197, lut.data()));
	hd::Present(nullptr, pal);
	SDL_Surface *frame = LoadFrame(dump);
	ASSERT_NE(frame, nullptr);
	ExpectColor(At(frame, 8, 8), (FrontArt.r + 200) / 2, (FrontArt.g + 40) / 2, (FrontArt.b + 40) / 2, "tinted slot blends red over HD art");
	ExpectColor(At(frame, 14, 8), FrontArt.r, FrontArt.g, FrontArt.b, "untinted half stays original HD art");
	SDL_FreeSurface(frame);
	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

TEST(HdTest, PaletteDrivenPrepareGradesCacheInvalidatesOnPaletteChange)
{
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_gradecache";
	const fs::path dump = pack / "dump";
	fs::remove_all(pack);
	fs::create_directories(dump);
	const std::array<SDL_Color, 256> fullColors = Palette();
	std::array<SDL_Color, 256> halfColors = fullColors;
	for (SDL_Color &c : halfColors) {
		c.r /= 2;
		c.g /= 2;
		c.b /= 2;
	}
	{
		fs::create_directories(pack / "palettes");
		std::ofstream palFile(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : fullColors)
			palFile << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteArt(pack, "sprite/gcache/a/0.0.png", FrontArt, index);
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP", dump.string().c_str(), 1);
	setenv("DEVILUTIONX_HD_DUMP_EVERY", "1", 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	SDL_Surface *pal = SDL_CreateRGBSurfaceWithFormat(0, 24, 16, 8, SDL_PIXELFORMAT_INDEX8);
	SDL_SetPaletteColors(pal->format->palette, fullColors.data(), 0, 256);
	SDL_FillRect(pal, nullptr, BackgroundIndex);
	hd::SetTarget(pal);
	static std::vector<uint8_t> sp;
	sp = Sprite();
	hd::RegisterSpriteList("GCache\\A.CL2", 0, ClxSpriteList { sp.data() });
	ClxDraw(Surface(pal), { 4, 7 }, ClxSpriteList { sp.data() }[0]);

	// Frame 1: full brightness
	hd::Present(nullptr, pal);
	SDL_Surface *f1 = LoadFrame(dump);
	ASSERT_NE(f1, nullptr);
	ExpectColor(At(f1, 8, 8), FrontArt.r, FrontArt.g, FrontArt.b, "frame 1 full brightness");
	SDL_FreeSurface(f1);

	// Frame 2: palette faded to half -> cache must invalidate and output half brightness
	SDL_SetPaletteColors(pal->format->palette, halfColors.data(), 0, 256);
	hd::Present(nullptr, pal);
	SDL_Surface *f2 = LoadFrame(dump);
	ASSERT_NE(f2, nullptr);
	ExpectColor(At(f2, 8, 8), FrontArt.r / 2, FrontArt.g / 2, FrontArt.b / 2, "frame 2 half brightness after cache invalidation");
	SDL_FreeSurface(f2);

	SDL_FreeSurface(pal);
	fs::remove_all(pack);
}

TEST(HdTest, AMonsterTypeOrUniqueGlowsAsThePackSays)
{
	const fs::path pack = fs::temp_directory_path() / "devilutionx_hd_glow";
	fs::remove_all(pack);
	fs::create_directories(pack / "palettes");
	const std::array<SDL_Color, 256> colors = Palette();
	{
		std::ofstream pal(pack / "palettes/test.pal", std::ios::binary);
		for (const SDL_Color &c : colors)
			pal << c.r << c.g << c.b;
		std::ofstream index(pack / "hd.txt");
		index << "scale 2\n";
		WriteArt(pack, "sprite/panel/a/0.0.png", FrontArt, index);
		index << "glow monsters/skelaxe/sklax 3 0.6 0.17 0.12 0.55\n"      // the body, a type without a TRN
		      << "glow monsters/skelbow/sklbw@+bashtb 4 0.7 0.2 0.1 0.8\n" // a unique of a type without a TRN
		      << "glow monsters/goatbow/goatb@red 20 2 -1 0.5 9\n"         // a swap's own; out of range: clamped
		      << "glow monsters/zombie/zombie 3 0.5 0.5\n"                 // too few numbers: no glow
		      << "glow monsters/fallen/fallen 0 1 1 1 1\n";                // no radius: no glow
	}
	setenv("DEVILUTIONX_HD_PACK", pack.string().c_str(), 1);
	hd::Init();
	ASSERT_TRUE(hd::Enabled());

	const hd::MonsterGlow body = hd::TypeGlow("SkelAxe\\SklAx", "");
	EXPECT_FLOAT_EQ(body.radius, 3.0f);
	EXPECT_FLOAT_EQ(body.r, 0.6f);
	EXPECT_FLOAT_EQ(body.g, 0.17f);
	EXPECT_FLOAT_EQ(body.b, 0.12f);
	EXPECT_FLOAT_EQ(body.intensity, 0.55f);
	// The body's line doesn't reach its swaps: they are monsters of their own
	EXPECT_EQ(hd::TypeGlow("SkelAxe\\SklAx", "SkelAxe\\White").radius, 0.0f);
	EXPECT_EQ(hd::TypeGlow("Zombie\\Zombie", "").radius, 0.0f);
	EXPECT_EQ(hd::TypeGlow("Fallen\\Fallen", "").radius, 0.0f);

	const hd::MonsterGlow swap = hd::TypeGlow("GoatBow\\GoatB", "GoatBow\\Red");
	EXPECT_FLOAT_EQ(swap.radius, 15.0f);
	EXPECT_FLOAT_EQ(swap.r, 1.0f);
	EXPECT_FLOAT_EQ(swap.g, 0.0f);
	EXPECT_FLOAT_EQ(swap.intensity, 4.0f);
	EXPECT_EQ(hd::TypeGlow("GoatBow\\GoatB", "").radius, 0.0f);

	// A unique: his own line, else his type's (as his art falls back on it), else none
	EXPECT_FLOAT_EQ(hd::UniqueGlow("SkelBow\\SklBw", "", "bashtb", "Blackash the Burning").intensity, 0.8f);
	EXPECT_FLOAT_EQ(hd::UniqueGlow("SkelAxe\\SklAx", "", "mtd", "Madeye the Dead").intensity, 0.55f);
	EXPECT_EQ(hd::UniqueGlow("SkelAxe\\SklAx", "SkelAxe\\Skelt", "bhka", "Bonehead Keenaxe").radius, 0.0f);
	EXPECT_EQ(hd::UniqueGlow("SkelBow\\SklBw", "", "", "").radius, 0.0f);

	// A dying monster's glow fades out with his death animation, without a step
	EXPECT_FLOAT_EQ(hd::DyingGlow(0.0f), 1.0f);
	EXPECT_FLOAT_EQ(hd::DyingGlow(0.5f), 0.5f);
	EXPECT_FLOAT_EQ(hd::DyingGlow(1.0f), 0.0f);
	EXPECT_GT(hd::DyingGlow(0.25f), hd::DyingGlow(0.5f));
	EXPECT_GT(hd::DyingGlow(0.9f), 0.0f);
	EXPECT_LT(hd::DyingGlow(0.9f), 0.05f);

	hd::Shutdown();
	unsetenv("DEVILUTIONX_HD_PACK");
	fs::remove_all(pack);
}

} // namespace
} // namespace devilution
