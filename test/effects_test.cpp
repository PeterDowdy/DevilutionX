#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "data/file.hpp"
#include "data/record_reader.hpp"
#include "effects.h"
#include "engine/sound_position.hpp"
#include "parse_sfx_id.hpp"
#include "player.h"
#include "tables/textdat.h"
#include "utils/paths.h"

using namespace devilution;

namespace {

constexpr size_t NumDefaultSfxIds = static_cast<size_t>(SfxID::LAST) + 1;

SfxID AddedSfxId(size_t n)
{
	return static_cast<SfxID>(NumDefaultSfxIds + n);
}

void WriteFile(const std::filesystem::path &path, std::string_view text)
{
	std::filesystem::create_directories(path.parent_path());
	std::ofstream(path, std::ios::binary) << text;
}

} // namespace

TEST(EffectsData, ShippedSoundEffectsKeepTheirIds)
{
	paths::SetAssetsPath(paths::BasePath() + "/assets/");
	effects_cleanup_sfx();
	EnsureEffectsDataLoaded();

	// The shipped effects.tsv lists the Diablo sounds in SfxID order, so each keeps the ID of its row (as when rows were
	// loaded by position). It leaves out the Hellfire sounds (the hf mod's effects.tsv has them): the rows after those now
	// go to their own IDs. Rows a build adds take the IDs after SfxID::LAST, in the file's order.
	const std::string_view filename = "txtdata\\sound\\effects.tsv";
	DataFile dataFile = DataFile::loadOrDie(filename);
	dataFile.skipHeaderOrDie(filename);
	size_t row = 0;
	size_t added = 0;
	int previous = -1;
	for (DataFileRecord record : dataFile) {
		RecordReader reader { record, filename };
		std::string id;
		reader.readString("id", id);
		const auto sfxId = ParseSfxId(id);
		ASSERT_TRUE(sfxId.has_value()) << id;
		const int value = static_cast<int>(*sfxId);
		if (value < static_cast<int>(SfxID::ShootBow2)) EXPECT_EQ(value, static_cast<int>(row)) << id;
		EXPECT_GT(value, previous) << id;
		previous = value;
		if (static_cast<size_t>(value) >= NumDefaultSfxIds) ++added;
		++row;
	}
	EXPECT_GE(row, static_cast<size_t>(SfxID::ShootBow2));
	EXPECT_EQ(ParseSfxId("AccessibilityInteract"), SfxID::AccessibilityInteract);
	EXPECT_EQ(NumSfxIds(), NumDefaultSfxIds + added);
	effects_cleanup_sfx();
}

TEST(EffectsData, EffectsTsvAddsSoundEffectsByName)
{
	const std::string savedAssetsPath = paths::AssetsPath();
	const std::filesystem::path dir = paths::BasePath() + "effects_test_assets";
	std::filesystem::remove_all(dir);
	WriteFile(dir / "txtdata" / "sound" / "effects.tsv",
	    "id\tflags\tpath\n"
	    "Walk\tMisc\tsfx\\misc\\walk1.wav\n"
	    "TestVoiceA\tStream\tsfx\\towners\\testa.wav\n"
	    "TestVoiceB\tStream\tsfx\\towners\\testb.wav\n");
	WriteFile(dir / "txtdata" / "text" / "textdat.tsv",
	    "txtstrid\ttxtstr\tscrlltxt\tsfxnr\n"
	    "TEXT_TESTVOICE\tA line with a voice.\ttrue\tTestVoiceB\n"
	    "TEXT_TESTSILENT\tA line with none.\ttrue\tNone\n");
	paths::SetAssetsPath(dir.string() + "/");

	effects_cleanup_sfx();
	EnsureEffectsDataLoaded();
	EXPECT_EQ(ParseSfxId("Walk"), SfxID::Walk);
	EXPECT_EQ(ParseSfxId("TestVoiceA"), AddedSfxId(0));
	EXPECT_EQ(ParseSfxId("TestVoiceB"), AddedSfxId(1));
	EXPECT_EQ(NumSfxIds(), NumDefaultSfxIds + 2);
	EXPECT_FALSE(ParseSfxId("TestVoiceC").has_value());
	EXPECT_FALSE(RegisterSfxId("TestVoiceA").has_value()) << "an added ID is taken once";
	EXPECT_FALSE(RegisterSfxId("None").has_value());

	// textdat.tsv names the added voice
	LoadTextData();
	const auto voiced = ParseSpeechId("TEXT_TESTVOICE");
	ASSERT_TRUE(voiced.has_value());
	EXPECT_EQ(Speeches[*voiced].sfxnr, AddedSfxId(1));
	const auto silent = ParseSpeechId("TEXT_TESTSILENT");
	ASSERT_TRUE(silent.has_value());
	EXPECT_EQ(Speeches[*silent].sfxnr, SfxID::None);

	// loading again gives the same IDs
	effects_cleanup_sfx();
	EnsureEffectsDataLoaded();
	EXPECT_EQ(ParseSfxId("TestVoiceB"), AddedSfxId(1));

	effects_cleanup_sfx();
	paths::SetAssetsPath(savedAssetsPath);
	std::filesystem::remove_all(dir);
}

TEST(Effects, CalculateSoundPosition_center)
{
	Players.resize(1);
	MyPlayer = &Players[0];
	MyPlayer->position.tile = { 50, 50 };
	int plVolume = 0;
	int plPan = 0;
	EXPECT_EQ(CalculateSoundPosition({ 50, 50 }, &plVolume, &plPan), true);
	EXPECT_EQ(plVolume, 0);
	EXPECT_EQ(plPan, 0);
}

TEST(Effects, CalculateSoundPosition_near)
{
	Players.resize(1);
	MyPlayer = &Players[0];
	MyPlayer->position.tile = { 50, 50 };
	int plVolume = 0;
	int plPan = 0;
	EXPECT_EQ(CalculateSoundPosition({ 55, 50 }, &plVolume, &plPan), true);
	EXPECT_EQ(plVolume, -320);
	EXPECT_EQ(plPan, 1280);
}

TEST(Effects, CalculateSoundPosition_out_of_range)
{
	Players.resize(1);
	MyPlayer = &Players[0];
	MyPlayer->position.tile = { 12, 12 };
	int plVolume = 1234;
	int plPan = 0;
	EXPECT_EQ(CalculateSoundPosition({ 112, 112 }, &plVolume, &plPan), false);
	EXPECT_EQ(plVolume, 1234);
	EXPECT_EQ(plPan, 0);
}

TEST(Effects, CalculateSoundPosition_extreme_right)
{
	Players.resize(1);
	MyPlayer = &Players[0];
	MyPlayer->position.tile = { 50, 50 };
	int plVolume = 0;
	int plPan = 0;
	EXPECT_EQ(CalculateSoundPosition({ 75, 25 }, &plVolume, &plPan), true);
	EXPECT_EQ(plVolume, -2176);
	EXPECT_EQ(plPan, 6400);
}

TEST(Effects, CalculateSoundPosition_extreme_left)
{
	Players.resize(1);
	MyPlayer = &Players[0];
	MyPlayer->position.tile = { 50, 50 };
	int plVolume = 0;
	int plPan = 0;
	EXPECT_EQ(CalculateSoundPosition({ 25, 75 }, &plVolume, &plPan), true);
	EXPECT_EQ(plVolume, -2176);
	EXPECT_EQ(plPan, -6400);
}
