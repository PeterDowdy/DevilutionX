#include <gtest/gtest.h>

#include "stores.h"

using namespace devilution;

namespace {

/** Helper to find the options vector for a towner by short name, or nullptr. */
std::vector<TownerDialogOption> *FindOptions(std::string_view name)
{
	for (auto &[key, opts] : ExtraTownerOptions) {
		if (key == name)
			return &opts;
	}
	return nullptr;
}

TEST(Stores, TownerNameForTalkID_knownTowners)
{
	EXPECT_STREQ(TownerNameForTalkID(TalkID::Smith), "griswold");
	EXPECT_STREQ(TownerNameForTalkID(TalkID::Witch), "adria");
	EXPECT_STREQ(TownerNameForTalkID(TalkID::Boy), "wirt");
	EXPECT_STREQ(TownerNameForTalkID(TalkID::Healer), "pepin");
	EXPECT_STREQ(TownerNameForTalkID(TalkID::Storyteller), "cain");
	EXPECT_STREQ(TownerNameForTalkID(TalkID::Tavern), "ogden");
	EXPECT_STREQ(TownerNameForTalkID(TalkID::Drunk), "farnham");
	EXPECT_STREQ(TownerNameForTalkID(TalkID::Barmaid), "gillian");
}

TEST(Stores, TownerNameForTalkID_subPagesReturnNull)
{
	// Sub-pages (recharge, identify, gossip) should not fire StoreOpened
	EXPECT_EQ(TownerNameForTalkID(TalkID::None), nullptr);
	EXPECT_EQ(TownerNameForTalkID(TalkID::SmithRepair), nullptr);
	EXPECT_EQ(TownerNameForTalkID(TalkID::SmithSell), nullptr);
	EXPECT_EQ(TownerNameForTalkID(TalkID::SmithReturn), nullptr);
	EXPECT_EQ(TownerNameForTalkID(TalkID::WitchRecharge), nullptr);
	EXPECT_EQ(TownerNameForTalkID(TalkID::Gossip), nullptr);
	EXPECT_EQ(TownerNameForTalkID(TalkID::StorytellerIdentify), nullptr);
	EXPECT_EQ(TownerNameForTalkID(TalkID::StorytellerIdentifyShow), nullptr);
}

TEST(Stores, ClearTownerDialogOptions_removesRegistrations)
{
	RegisterTownerDialogOption("farnham", []() { return std::string("A"); }, []() {});
	ASSERT_FALSE(ExtraTownerOptions.empty());

	ClearTownerDialogOptions();

	EXPECT_TRUE(ExtraTownerOptions.empty());
}

TEST(Stores, RegisterTownerDialogOption_afterClearDoesNotAccumulate)
{
	RegisterTownerDialogOption("farnham", []() { return std::string("First"); }, []() {});
	ClearTownerDialogOptions();
	RegisterTownerDialogOption("farnham", []() { return std::string("Second"); }, []() {});

	auto *opts = FindOptions("farnham");
	ASSERT_NE(opts, nullptr);
	ASSERT_EQ(opts->size(), 1u);
	EXPECT_EQ((*opts)[0].getLabel(), "Second");

	ClearTownerDialogOptions();
}

TEST(Stores, RegisterTownerDialogOption_storesOption)
{
	ClearTownerDialogOptions();

	RegisterTownerDialogOption("farnham", []() { return std::string("Go to Tiny Town"); }, []() {});

	auto *opts = FindOptions("farnham");
	ASSERT_NE(opts, nullptr);
	ASSERT_EQ(opts->size(), 1u);
	EXPECT_EQ((*opts)[0].getLabel(), "Go to Tiny Town");

	ClearTownerDialogOptions();
}

TEST(Stores, RegisterTownerDialogOption_callsOnSelect)
{
	ClearTownerDialogOptions();

	bool called = false;
	RegisterTownerDialogOption("farnham", []() { return std::string("Travel"); }, [&called]() { called = true; });

	auto *opts = FindOptions("farnham");
	ASSERT_NE(opts, nullptr);
	ASSERT_EQ(opts->size(), 1u);
	(*opts)[0].onSelect();
	EXPECT_TRUE(called);

	ClearTownerDialogOptions();
}

TEST(Stores, RegisterTownerDialogOption_emptyLabelHidesOption)
{
	ClearTownerDialogOptions();

	RegisterTownerDialogOption("farnham", []() { return std::string(""); }, []() {});

	auto *opts = FindOptions("farnham");
	ASSERT_NE(opts, nullptr);
	ASSERT_EQ(opts->size(), 1u);
	EXPECT_TRUE((*opts)[0].getLabel().empty());

	ClearTownerDialogOptions();
}

TEST(Stores, RegisterTownerDialogOption_multipleTowners)
{
	ClearTownerDialogOptions();

	RegisterTownerDialogOption("farnham", []() { return std::string("A"); }, []() {});
	RegisterTownerDialogOption("griswold", []() { return std::string("B"); }, []() {});

	auto *farnhamOpts = FindOptions("farnham");
	auto *griswoldOpts = FindOptions("griswold");
	ASSERT_NE(farnhamOpts, nullptr);
	ASSERT_NE(griswoldOpts, nullptr);
	EXPECT_EQ(farnhamOpts->size(), 1u);
	EXPECT_EQ(griswoldOpts->size(), 1u);
	EXPECT_EQ((*farnhamOpts)[0].getLabel(), "A");
	EXPECT_EQ((*griswoldOpts)[0].getLabel(), "B");

	ClearTownerDialogOptions();
}

} // namespace
