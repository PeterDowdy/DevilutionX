#include <cstdlib>

#include <gtest/gtest.h>

#include "DiabloUI/hero/hero_panels.hpp"

namespace devilution {
namespace {

using heropanels::DeepLink;
using heropanels::LayOut;
using heropanels::LayOutNameEntry;
using heropanels::MoveFocus;
using heropanels::PanelAt;

bool Overlap(const Rectangle &a, const Rectangle &b)
{
	return a.position.x < b.position.x + b.size.width && b.position.x < a.position.x + a.size.width
	    && a.position.y < b.position.y + b.size.height && b.position.y < a.position.y + a.size.height;
}

bool Same(const Rectangle &a, const Rectangle &b)
{
	return a.position == b.position && a.size == b.size;
}

bool Inside(const Rectangle &inner, Size screen)
{
	return inner.position.x >= 0 && inner.position.y >= 0 && inner.position.x + inner.size.width <= screen.width
	    && inner.position.y + inner.size.height <= screen.height;
}

// The menus' surfaces for the windows the remaster runs in: 1920x1080 and 2560x1440 (both 853x480 with the HD pack's
// upscaling), a 16:10 window, an ultrawide one and a window rendered at its own size.
const Size Screens[] = { { 853, 480 }, { 768, 480 }, { 1120, 480 }, { 1920, 1080 }, { 2560, 1440 }, { 640, 480 } };

TEST(HeroPanelsTest, ThreePanelsSideBySideAtTheShotsAspect)
{
	for (const Size screen : Screens) {
		SCOPED_TRACE(testing::Message() << screen.width << "x" << screen.height);
		const auto layout = LayOut(screen, 3);
		ASSERT_EQ(layout.panels.size(), 3U);
		for (std::size_t i = 0; i < 3; ++i) {
			const Rectangle &panel = layout.panels[i];
			EXPECT_TRUE(Inside(panel, screen));
			// the shot's aspect (1024 x 1600) within a pixel of rounding
			EXPECT_NEAR(panel.size.width * heropanels::ShotHeight, panel.size.height * heropanels::ShotWidth, heropanels::ShotHeight);
			EXPECT_EQ(panel.size, layout.panels[0].size);
			EXPECT_EQ(panel.position.y, layout.panels[0].position.y);
			EXPECT_FALSE(Overlap(panel, layout.title));
			EXPECT_FALSE(Overlap(panel, layout.ok));
			EXPECT_FALSE(Overlap(panel, layout.cancel));
			if (i > 0) {
				EXPECT_GT(panel.position.x, layout.panels[i - 1].position.x + layout.panels[i - 1].size.width) << "a gap between panels";
			}
		}
		// centred: the margins left and right differ by at most a pixel
		const int left = layout.panels.front().position.x;
		const int right = screen.width - (layout.panels.back().position.x + layout.panels.back().size.width);
		EXPECT_LE(std::abs(left - right), 1);
		EXPECT_TRUE(Inside(layout.ok, screen));
		EXPECT_TRUE(Inside(layout.cancel, screen));
		EXPECT_FALSE(Overlap(layout.ok, layout.cancel));
	}
}

TEST(HeroPanelsTest, PanelsFillTheHeightOn16By9)
{
	// 1920x1080 and 2560x1440 windows: 853x480 menus; the panels take the height between title and buttons
	const auto layout = LayOut({ 853, 480 }, 3);
	ASSERT_EQ(layout.panels.size(), 3U);
	EXPECT_GE(layout.panels[0].size.height, 340);
	EXPECT_GE(layout.panels[0].size.width, 217);
}

TEST(HeroPanelsTest, NarrowScreensShrinkPanelsToFitTheWidth)
{
	const Size screen { 400, 480 };
	const auto layout = LayOut(screen, 3);
	ASSERT_EQ(layout.panels.size(), 3U);
	EXPECT_LE(layout.panels.back().position.x + layout.panels.back().size.width, screen.width);
	EXPECT_LT(layout.panels[0].size.height, 300);
}

TEST(HeroPanelsTest, NoPanelsWhenThereIsNoRoom)
{
	EXPECT_TRUE(LayOut({ 853, 480 }, 0).panels.empty());
	EXPECT_TRUE(LayOut({ 80, 480 }, 3).panels.empty());
	EXPECT_TRUE(LayOut({ 853, 90 }, 3).panels.empty());
}

TEST(HeroPanelsTest, HitTestFindsThePanelAndNotTheGaps)
{
	for (const Size screen : Screens) {
		SCOPED_TRACE(testing::Message() << screen.width << "x" << screen.height);
		const auto layout = LayOut(screen, 3);
		ASSERT_EQ(layout.panels.size(), 3U);
		for (std::size_t i = 0; i < 3; ++i) {
			const Rectangle &panel = layout.panels[i];
			EXPECT_EQ(PanelAt(layout, panel.Center()), i);
			EXPECT_EQ(PanelAt(layout, panel.position), i) << "top-left corner";
			EXPECT_EQ(PanelAt(layout, panel.position + Displacement { panel.size.width - 1, panel.size.height - 1 }), i) << "bottom-right corner";
			EXPECT_EQ(PanelAt(layout, panel.position + Displacement { panel.size.width, 0 }), std::nullopt) << "just right of it";
			EXPECT_EQ(PanelAt(layout, panel.position + Displacement { 0, -1 }), std::nullopt) << "just above it";
		}
		EXPECT_EQ(PanelAt(layout, layout.ok.Center()), std::nullopt);
		EXPECT_EQ(PanelAt(layout, { 0, 0 }), std::nullopt);
	}
}

TEST(HeroPanelsTest, FocusMovesAlongTheRow)
{
	EXPECT_EQ(MoveFocus(0, 1, 3, true), 1U);
	EXPECT_EQ(MoveFocus(1, 1, 3, true), 2U);
	EXPECT_EQ(MoveFocus(2, 1, 3, true), 0U) << "right from the last wraps";
	EXPECT_EQ(MoveFocus(0, -1, 3, true), 2U) << "left from the first wraps";
	EXPECT_EQ(MoveFocus(2, 1, 3, false), 2U) << "stops without wrapping";
	EXPECT_EQ(MoveFocus(0, -1, 3, false), 0U);
	EXPECT_EQ(MoveFocus(7, -1, 3, true), 1U) << "past the end counts as the last";
	EXPECT_EQ(MoveFocus(1, 4, 3, true), 2U);
	EXPECT_EQ(MoveFocus(0, 1, 0, true), 0U);
	EXPECT_EQ(MoveFocus(0, 1, 1, true), 0U);
}

TEST(HeroPanelsTest, TextBandSitsAtThePanelsFoot)
{
	const auto layout = LayOut({ 853, 480 }, 3);
	const Rectangle panel = layout.panels[1];
	const Rectangle band = heropanels::TextBand(panel);
	EXPECT_EQ(band.size.height, heropanels::TextBandHeight);
	EXPECT_GE(band.position.x, panel.position.x);
	EXPECT_LE(band.position.x + band.size.width, panel.position.x + panel.size.width);
	EXPECT_LE(band.position.y + band.size.height, panel.position.y + panel.size.height);
	EXPECT_GT(band.position.y, panel.position.y + panel.size.height * 2 / 3) << "under the hero's feet";
}

TEST(HeroPanelsTest, StatCellsAreAsWideAsTheirText)
{
	// A panel of a 480-high screen: "Dexterity 20" (about 70 px) didn't fit half the band and lost its last digit
	for (const Size screen : Screens) {
		SCOPED_TRACE(testing::Message() << screen.width << "x" << screen.height);
		const auto layout = LayOut(screen, 3);
		ASSERT_FALSE(layout.panels.empty());
		const Rectangle band = heropanels::TextBand(layout.panels[0]);
		const std::array<int, 4> widths { 66, 52, 72, 61 };
		const auto cells = heropanels::StatCells(band, 100, 14, widths);
		for (int i = 0; i < 4; ++i) {
			EXPECT_GE(cells[i].size.width, widths[i]) << i;
			EXPECT_EQ(cells[i].size.height, 14) << i;
			EXPECT_GE(cells[i].position.x, band.position.x) << i;
			EXPECT_LE(cells[i].position.x + cells[i].size.width, band.position.x + band.size.width) << i;
		}
		EXPECT_EQ(cells[0].position.x, cells[2].position.x) << "columns";
		EXPECT_EQ(cells[1].position.x, cells[3].position.x) << "columns";
		EXPECT_LE(cells[0].position.x + cells[0].size.width, cells[1].position.x) << "the columns don't overlap";
		EXPECT_EQ(cells[0].position.y, 100);
		EXPECT_EQ(cells[2].position.y, 114);
	}
}

TEST(HeroPanelsTest, StatCellsShareTheBandWhenTheTextCantFit)
{
	// (a 640 x 480 screen's panels: the text is squeezed into each column's share, the columns still apart)
	const Rectangle band { { 10, 0 }, { 100, 64 } };
	const auto cells = heropanels::StatCells(band, 0, 14, { 70, 60, 40, 40 });
	EXPECT_EQ(cells[0].position.x, 10);
	EXPECT_EQ(cells[0].size.width, 51); // the columns' widest texts, 70 and 60, share 100 - StatMinGap: 96 * 70 / 130
	EXPECT_EQ(cells[1].position.x, 10 + 51 + heropanels::StatMinGap);
	EXPECT_EQ(cells[1].size.width, 45);
	// with room to spare, the two columns are centred with a gap of StatGap
	const auto roomy = heropanels::StatCells(band, 0, 14, { 30, 20, 30, 20 });
	EXPECT_EQ(roomy[1].position.x - (roomy[0].position.x + roomy[0].size.width), heropanels::StatGap);
	EXPECT_EQ(roomy[0].position.x - band.position.x, band.position.x + band.size.width - (roomy[1].position.x + roomy[1].size.width));
}

TEST(HeroPanelsTest, NameEntryKeepsTheChosenPanelBesideTheField)
{
	for (const Size screen : Screens) {
		SCOPED_TRACE(testing::Message() << screen.width << "x" << screen.height);
		const auto row = LayOut(screen, 3);
		const auto name = LayOutNameEntry(screen, 3);
		EXPECT_TRUE(Same(name.panel, row.panels.front()));
		EXPECT_TRUE(Inside(name.edit, screen));
		EXPECT_TRUE(Inside(name.label, screen));
		EXPECT_FALSE(Overlap(name.edit, name.panel));
		EXPECT_FALSE(Overlap(name.label, name.panel));
		EXPECT_FALSE(Overlap(name.label, name.edit));
		EXPECT_GT(name.edit.size.width, 100);
		EXPECT_TRUE(Inside(name.stats, screen));
		EXPECT_FALSE(Overlap(name.stats, name.panel));
		EXPECT_FALSE(Overlap(name.stats, name.edit));
		EXPECT_GT(name.stats.position.y, name.edit.position.y) << "stats under the field";
		EXPECT_EQ(name.stats.size.height, heropanels::StatRows * heropanels::StatRowHeight);
		EXPECT_LE(name.stats.position.y + name.stats.size.height, row.ok.position.y) << "clear of the buttons";
	}
	EXPECT_EQ(LayOutNameEntry({ 853, 480 }, 0).edit.size.width, 0);
}

TEST(HeroPanelsTest, ShotPaths)
{
	EXPECT_EQ(heropanels::HeroShotPath("warrior"), "ui/heroselect/warrior.png");
	EXPECT_EQ(heropanels::HeroShotPath("sorcerer"), "ui/heroselect/sorcerer.png");
}

TEST(HeroPanelsTest, DeepLinks)
{
	auto link = heropanels::ParseDeepLink("heroselect:classes:rogue");
	ASSERT_TRUE(link.has_value());
	EXPECT_EQ(link->step, DeepLink::Step::Classes);
	EXPECT_EQ(link->classKey, "rogue");

	link = heropanels::ParseDeepLink("heroselect:name:sorcerer");
	ASSERT_TRUE(link.has_value());
	EXPECT_EQ(link->step, DeepLink::Step::Name);
	EXPECT_EQ(link->classKey, "sorcerer");

	link = heropanels::ParseDeepLink("heroselect:classes");
	ASSERT_TRUE(link.has_value());
	EXPECT_TRUE(link->classKey.empty());

	EXPECT_FALSE(heropanels::ParseDeepLink("").has_value());
	EXPECT_FALSE(heropanels::ParseDeepLink("mainmenu").has_value());
	EXPECT_FALSE(heropanels::ParseDeepLink("heroselect:delete:warrior").has_value());
	EXPECT_FALSE(heropanels::ParseDeepLink("heroselect").has_value());
}

} // namespace
} // namespace devilution
