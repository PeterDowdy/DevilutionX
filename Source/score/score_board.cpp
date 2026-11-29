/**
 * @file score/score_board.cpp
 *
 * Multiplayer scoring: the leader board and the stepped end reveal.
 *
 * Laid out for HD screens (Peter 2026-11-20: "assume a hi-def monitor for all players"): one dark box over the play area
 * above the main panel, a column per player.
 * During play (Peter 2026-11-20): each player's place overall, in each award and in each family lead, and each player's
 * banked points (uniques, Diablo, player-kill transfers; their events are announced in chat anyway). No other count is
 * drawn, the player's own included.
 * At the end: the stepped reveal (banked standings, family leads six a step, the five awards, the final table), about two
 * seconds a step, any arrow key jumps to the last step; afterwards the board key reopens the final table with a Families
 * page and an Awards page that show every player's counts.
 */
#include <algorithm>
#include <string>
#include <vector>

#ifdef USE_SDL3
#include <SDL3/SDL_timer.h>
#else
#include <SDL.h>
#endif

#include "DiabloUI/ui_flags.hpp"
#include "control/control.hpp"
#include "engine/palette.h"
#include "engine/render/hd.hpp"
#include "engine/render/primitive_render.hpp"
#include "engine/render/text_render.hpp"
#include "help.h"
#include "options.h"
#include "qol/chatlog.h"
#include "score/score.h"
#include "score/score_internal.hpp"
#include "score/score_rules.hpp"
#include "tables/playerdat.hpp"
#include "utils/format.hpp"
#include "utils/language.h"
#include "utils/str_cat.hpp"
#include "utils/ui_fwd.h"

namespace devilution {

bool ScoreBoardFlag = false;

namespace {

using score::Award;
using score::EndReason;
using score::NoRow;
using score::RevealStep;
using score::RevealStepKind;
using score::ScoreTable;

constexpr int Margin = 16;
constexpr int MaxBoardWidth = 1200;
constexpr int Padding = 16;
constexpr int LabelWidth = 260;
constexpr int MaxColumnWidth = 200;
constexpr int PlayerIconSize = 28;
constexpr int BankedPlayerIconSize = 24;
constexpr int FamilyIconSize = 24;
constexpr int AwardIconSize = 22;
constexpr int UniqueBadgeSize = 24;
constexpr int IconGap = 6;
constexpr int BadgeGap = 4;
constexpr uint32_t RevealStepMs = 2000;
constexpr uint8_t BorderColor = PAL8_YELLOW + 2;
constexpr uint8_t RuleColor = PAL8_YELLOW + 4;

constexpr std::string_view PlaceIconPath = "ui/score/award/place.png";
constexpr std::string_view BankedIconPath = "ui/score/award/banked.png";
constexpr std::string_view FamiliesIconPath = "ui/score/award/families.png";
constexpr std::string_view AwardsIconPath = "ui/score/award/awards.png";
constexpr std::string_view TotalIconPath = "ui/score/award/total.png";

struct Cell {
	std::string text;
	UiFlags color = UiFlags::ColorWhite;
	std::string icon;
	int iconSize = 0;
	std::vector<std::string> badges;
	int badgeSize = 0;
};

/**
 * One line of the board: a label and either a text, or one cell per player column (a table row).
 * `heading` lines are drawn in blue across the whole width.
 */
struct BoardLine {
	std::string label;
	std::string text;
	UiFlags color = UiFlags::ColorWhite;
	std::vector<Cell> cells;
	bool heading = false;
	std::string icon;
	int iconSize = 0;
	std::vector<std::string> badges;
	int badgeSize = 0;
	std::string iconFallback;
};

enum class FinalPage : uint8_t {
	Table,
	Families,
	Awards,
};

FinalPage EndPage = FinalPage::Table;
size_t SkipLines = 0;
bool Revealing = false;
size_t RevealIndex = 0;
uint32_t RevealStepStart = 0;

int LineHeight()
{
	return IsSmallFontTall() ? 18 : 15;
}

Rectangle BoardRect()
{
	const int screenWidth = GetScreenWidth();
	const int width = std::min(screenWidth - (2 * Margin), MaxBoardWidth);
	const int bottom = GetMainPanel().position.y - Margin;
	return { { (screenWidth - width) / 2, Margin }, { width, std::max(bottom - Margin, 200) } };
}

std::string_view AwardName(Award award)
{
	switch (award) {
	case Award::Identified:
		return _("Items identified");
	case Award::Potions:
		return _("Potions drunk");
	case Award::Gold:
		return _("Gold found");
	case Award::PvpKills:
		return _("Player kills");
	case Award::Kills:
		return _("Monster kills");
	}
	return {};
}

std::string_view AwardIconPath(Award award)
{
	switch (award) {
	case Award::Identified:
		return "ui/score/award/identified.png";
	case Award::Potions:
		return "ui/score/award/potions.png";
	case Award::Gold:
		return "ui/score/award/gold.png";
	case Award::PvpKills:
		return "ui/score/award/pvp.png";
	case Award::Kills:
		return "ui/score/award/kills.png";
	}
	return {};
}

std::string_view PlayerIconPath(uint8_t heroClass)
{
	switch (static_cast<HeroClass>(heroClass)) {
	case HeroClass::Warrior:
		return "ui/score/player/warrior.png";
	case HeroClass::Rogue:
		return "ui/score/player/rogue.png";
	case HeroClass::Sorcerer:
		return "ui/score/player/sorcerer.png";
	case HeroClass::Monk:
		return "ui/score/player/monk.png";
	case HeroClass::Bard:
		return "ui/score/player/bard.png";
	case HeroClass::Barbarian:
		return "ui/score/player/barbarian.png";
	default:
		return {};
	}
}

std::string FamilyIconPath(uint8_t family)
{
	const std::string_view slug = ScoreFamilySlug(family);
	if (slug.empty())
		return {};
	return StrCat("ui/score/family/", slug, ".png");
}

std::string FamilyFallbackIconPath(uint8_t family)
{
	const std::string_view folder = ScoreFamilyFolder(family);
	if (folder.empty() || folder == ScoreFamilySlug(family))
		return {};
	return StrCat("ui/score/family/", folder, ".png");
}

std::vector<std::string> UniqueBadgePaths(const score::ScoreRow &row)
{
	std::vector<std::string> badges;
	badges.reserve(row.uniqueKills.size());
	for (const uint16_t uniqueIdx : row.uniqueKills) {
		const std::string slug = ScoreUniqueSlug(uniqueIdx);
		if (!slug.empty())
			badges.push_back(StrCat("ui/score/unique/", slug, ".png"));
	}
	return badges;
}

bool AnyUniqueKills(const ScoreTable &table, const std::vector<uint8_t> &order)
{
	for (const uint8_t row : order) {
		if (row < table.rows.size() && !table.rows[row].uniqueKills.empty())
			return true;
	}
	return false;
}

BoardLine UniquesSlainRow(const ScoreTable &table, const std::vector<uint8_t> &order)
{
	BoardLine line { std::string(_("Uniques slain")), "", UiFlags::ColorWhite };
	for (const uint8_t row : order) {
		Cell cell;
		if (row < table.rows.size())
			cell.badges = UniqueBadgePaths(table.rows[row]);
		if (cell.badges.empty()) {
			cell.text = "-";
		} else {
			cell.badgeSize = UniqueBadgeSize;
		}
		line.cells.push_back(std::move(cell));
	}
	return line;
}

std::string Ordinal(size_t place)
{
	switch (place) {
	case 0:
		return std::string(_("1st"));
	case 1:
		return std::string(_("2nd"));
	case 2:
		return std::string(_("3rd"));
	default:
		return FormatRuntime(_("{:d}th"), place + 1);
	}
}

std::string RowName(const ScoreTable &table, uint8_t row)
{
	if (row >= table.rows.size())
		return std::string(_("Nobody"));
	return table.rows[row].name;
}

std::string RowLabel(const ScoreTable &table, uint8_t row)
{
	if (row < table.rows.size() && table.rows[row].slot == score::NoSlot)
		return StrCat(table.rows[row].name, " ", _("(left)"));
	return RowName(table, row);
}

std::string JoinRows(const ScoreTable &table, const std::vector<uint8_t> &rows, std::string_view separator)
{
	std::string out;
	for (const uint8_t row : rows) {
		if (!out.empty())
			out += separator;
		out += RowLabel(table, row);
	}
	return out;
}

/** The header row of a table: one column per row of `order`. */
BoardLine NamesRow(const ScoreTable &table, const std::vector<uint8_t> &order)
{
	BoardLine line;
	for (const uint8_t row : order) {
		Cell cell { RowLabel(table, row), UiFlags::ColorWhitegold };
		if (row < table.rows.size()) {
			const std::string_view icon = PlayerIconPath(table.rows[row].heroClass);
			if (!icon.empty()) {
				cell.icon = std::string(icon);
				cell.iconSize = PlayerIconSize;
			}
		}
		line.cells.push_back(std::move(cell));
	}
	return line;
}

/** During play: places, banked points, award places, family leads; columns in overall order. */
std::vector<BoardLine> LiveLines(const ScoreTable &table)
{
	const std::vector<score::LiveRow> live = score::LiveBoard(table);
	std::vector<uint8_t> order;
	for (const score::LiveRow &row : live)
		order.push_back(row.row);
	auto column = [&](uint8_t row) { return static_cast<size_t>(std::find(order.begin(), order.end(), row) - order.begin()); };

	std::vector<BoardLine> lines;
	lines.push_back(NamesRow(table, order));
	BoardLine place { std::string(_("Place")), "", UiFlags::ColorWhite, {}, false, std::string(PlaceIconPath), AwardIconSize };
	BoardLine banked { std::string(_("Banked points")), "", UiFlags::ColorWhite, {}, false, std::string(BankedIconPath), AwardIconSize };
	for (const score::LiveRow &row : live) {
		place.cells.push_back({ Ordinal(row.overallPlace), row.overallPlace == 0 ? UiFlags::ColorGold : UiFlags::ColorWhite });
		banked.cells.push_back({ StrCat(row.banked) });
	}
	lines.push_back(std::move(place));
	lines.push_back(std::move(banked));
	if (AnyUniqueKills(table, order))
		lines.push_back(UniquesSlainRow(table, order));
	lines.push_back({});

	lines.push_back({ "", std::string(_("Awards (places only)")), UiFlags::ColorBlue, {}, true, std::string(AwardsIconPath), AwardIconSize });
	for (size_t a = 0; a < score::NumAwards; a++) {
		const auto award = static_cast<Award>(a);
		BoardLine line { std::string(AwardName(award)), "", UiFlags::ColorWhite, {}, false, std::string(AwardIconPath(award)), AwardIconSize };
		for (const score::LiveRow &row : live) {
			const score::LivePlace &p = row.awards[a];
			if (!p.placed())
				line.cells.push_back({ "-", UiFlags::ColorWhite });
			else if (p.tied)
				line.cells.push_back({ FormatRuntime(_("tied {:s}"), Ordinal(p.place)), UiFlags::ColorWhite });
			else
				line.cells.push_back({ Ordinal(p.place), p.place == 0 ? UiFlags::ColorGold : UiFlags::ColorWhite });
		}
		lines.push_back(std::move(line));
	}
	lines.push_back({});

	lines.push_back({ "", std::string(_("Most kills in a monster family")), UiFlags::ColorBlue, {}, true, std::string(FamiliesIconPath), AwardIconSize });
	const std::vector<score::LiveFamily> families = score::LiveFamilies(table, ScoreFamilyOrder());
	if (families.empty())
		lines.push_back({ "", std::string(_("No family has been hunted yet.")) });
	for (const score::LiveFamily &family : families) {
		BoardLine line { std::string(ScoreFamilyName(family.family)), "", UiFlags::ColorWhite, {}, false, FamilyIconPath(family.family), FamilyIconSize, {}, 0, FamilyFallbackIconPath(family.family) };
		line.cells.assign(order.size(), Cell {});
		for (const uint8_t row : family.rows) {
			const size_t c = column(row);
			if (c < line.cells.size())
				line.cells[c] = family.tied() ? Cell { std::string(_("tied")), UiFlags::ColorWhite } : Cell { std::string(_("leads")), UiFlags::ColorGold };
		}
		lines.push_back(std::move(line));
	}
	return lines;
}

std::string EndReasonText(const ScoreTable &table)
{
	if (table.ended == EndReason::Host)
		return std::string(_("Ended by the host"));
	if (table.endRow != NoRow)
		return FormatRuntime(_("{:s} killed Diablo"), RowLabel(table, table.endRow));
	return std::string(_("Diablo is dead"));
}

void AppendBanked(std::vector<BoardLine> &lines, const ScoreTable &table)
{
	lines.push_back({ "", EndReasonText(table), UiFlags::ColorWhitegold });
	lines.push_back({ "", std::string(_("Banked points (uniques, Diablo, player kills):")), UiFlags::ColorBlue, {}, true, std::string(BankedIconPath), AwardIconSize });
	std::vector<uint8_t> order(table.rows.size());
	for (size_t i = 0; i < order.size(); i++)
		order[i] = static_cast<uint8_t>(i);
	std::stable_sort(order.begin(), order.end(), [&](uint8_t a, uint8_t b) { return table.rows[a].banked > table.rows[b].banked; });
	for (const uint8_t row : order) {
		BoardLine line { RowLabel(table, row), StrCat(table.rows[row].banked) };
		const std::string_view icon = PlayerIconPath(table.rows[row].heroClass);
		if (!icon.empty()) {
			line.icon = std::string(icon);
			line.iconSize = BankedPlayerIconSize;
		}
		line.badges = UniqueBadgePaths(table.rows[row]);
		if (!line.badges.empty())
			line.badgeSize = UniqueBadgeSize;
		lines.push_back(std::move(line));
	}
}

void AppendFamilies(std::vector<BoardLine> &lines, const ScoreTable &table, size_t first, size_t count)
{
	const std::vector<score::FamilyLead> leads = score::FamilyLeads(table, ScoreFamilyOrder());
	for (size_t i = first; i < first + count && i < leads.size(); i++) {
		const score::FamilyLead &lead = leads[i];
		std::string text = lead.tied()
		    ? FormatRuntime(ngettext("tied at {:d} kill, no point", "tied at {:d} kills, no point", lead.count), lead.count)
		    : FormatRuntime(ngettext("{:s}, {:d} kill, +{:d}", "{:s}, {:d} kills, +{:d}", lead.count), RowLabel(table, lead.row), lead.count, lead.points);
		lines.push_back({ std::string(ScoreFamilyName(lead.family)), std::move(text), UiFlags::ColorWhite, {}, false, FamilyIconPath(lead.family), FamilyIconSize, {}, 0, FamilyFallbackIconPath(lead.family) });
	}
}

void AppendAward(std::vector<BoardLine> &lines, const ScoreTable &table, Award award)
{
	lines.push_back({ "", std::string(AwardName(award)), UiFlags::ColorBlue, {}, true, std::string(AwardIconPath(award)), AwardIconSize });
	const std::vector<score::RankEntry> ranks = score::RankAward(table, award);
	if (ranks.empty())
		lines.push_back({ "", std::string(_("Nobody")) });
	for (const score::RankEntry &entry : ranks) {
		std::string text = entry.tied()
		    ? FormatRuntime(_("tied: {:s} at {:d}, no points"), JoinRows(table, entry.rows, ", "), entry.count)
		    : FormatRuntime(_("{:s}, {:d}, +{:d}"), RowLabel(table, entry.rows[0]), entry.count, entry.points);
		lines.push_back({ Ordinal(entry.place), std::move(text) });
	}
}

/** The final table: a column per player (final order), banked + families + awards = total. */
void AppendFinalTable(std::vector<BoardLine> &lines, const ScoreTable &table)
{
	const std::vector<score::RowTotal> totals = score::Totals(table);
	const std::vector<uint8_t> order = score::OverallOrder(totals);
	std::vector<uint8_t> winners;
	for (const uint8_t row : order) {
		if (totals[row].place == 0)
			winners.push_back(row);
	}
	if (winners.size() == 1)
		lines.push_back({ "", FormatRuntime(_("{:s} wins!"), RowLabel(table, winners[0])), UiFlags::ColorWhitegold });
	else if (!winners.empty())
		lines.push_back({ "", FormatRuntime(_("Tied for first: {:s}"), JoinRows(table, winners, ", ")), UiFlags::ColorWhitegold });
	lines.push_back({});
	lines.push_back(NamesRow(table, order));
	BoardLine place { std::string(_("Place")), "", UiFlags::ColorWhite, {}, false, std::string(PlaceIconPath), AwardIconSize };
	BoardLine banked { std::string(_("Banked points")), "", UiFlags::ColorWhite, {}, false, std::string(BankedIconPath), AwardIconSize };
	BoardLine families { std::string(_("Family leads")), "", UiFlags::ColorWhite, {}, false, std::string(FamiliesIconPath), AwardIconSize };
	BoardLine awards { std::string(_("Awards")), "", UiFlags::ColorWhite, {}, false, std::string(AwardsIconPath), AwardIconSize };
	BoardLine total { std::string(_("Total")), "", UiFlags::ColorWhite, {}, false, std::string(TotalIconPath), AwardIconSize };
	for (const uint8_t row : order) {
		const score::RowTotal &t = totals[row];
		place.cells.push_back({ Ordinal(t.place), t.place == 0 ? UiFlags::ColorGold : UiFlags::ColorWhite });
		banked.cells.push_back({ StrCat(t.banked) });
		families.cells.push_back({ StrCat("+", t.families) });
		awards.cells.push_back({ StrCat("+", t.awards) });
		total.cells.push_back({ StrCat(t.total), UiFlags::ColorGold });
	}
	lines.push_back(std::move(place));
	lines.push_back(std::move(banked));
	if (AnyUniqueKills(table, order))
		lines.push_back(UniquesSlainRow(table, order));
	lines.push_back(std::move(families));
	lines.push_back(std::move(awards));
	lines.push_back(std::move(total));
}

/** Every player's kills per family; the leader's count carries the point (final Families page). */
void AppendFamilyCounts(std::vector<BoardLine> &lines, const ScoreTable &table)
{
	const std::vector<uint8_t> order = score::OverallOrder(score::Totals(table));
	lines.push_back(NamesRow(table, order));
	const std::vector<score::FamilyLead> leads = score::FamilyLeads(table, ScoreFamilyOrder());
	if (leads.empty())
		lines.push_back({ "", std::string(_("No family was hunted.")) });
	for (const score::FamilyLead &lead : leads) {
		BoardLine line { std::string(ScoreFamilyName(lead.family)), "", UiFlags::ColorWhite, {}, false, FamilyIconPath(lead.family), FamilyIconSize, {}, 0, FamilyFallbackIconPath(lead.family) };
		for (const uint8_t row : order) {
			const uint16_t count = lead.family < table.rows[row].family.size() ? table.rows[row].family[lead.family] : 0;
			if (!lead.tied() && lead.row == row)
				line.cells.push_back({ StrCat(count, "  +", lead.points), UiFlags::ColorGold });
			else
				line.cells.push_back({ count == 0 ? std::string("-") : StrCat(count) });
		}
		lines.push_back(std::move(line));
	}
}

/** Every player's count per award with the points it earned (final Awards page). */
void AppendAwardCounts(std::vector<BoardLine> &lines, const ScoreTable &table)
{
	const std::vector<uint8_t> order = score::OverallOrder(score::Totals(table));
	lines.push_back(NamesRow(table, order));
	for (size_t a = 0; a < score::NumAwards; a++) {
		const auto award = static_cast<Award>(a);
		const std::vector<score::RankEntry> ranks = score::RankAward(table, award);
		BoardLine line { std::string(AwardName(award)), "", UiFlags::ColorWhite, {}, false, std::string(AwardIconPath(award)), AwardIconSize };
		for (const uint8_t row : order) {
			int points = 0;
			for (const score::RankEntry &entry : ranks) {
				if (!entry.tied() && entry.rows[0] == row)
					points = entry.points;
			}
			const uint32_t count = score::AwardCount(table.rows[row], award);
			if (points > 0)
				line.cells.push_back({ StrCat(count, "  +", points), UiFlags::ColorGold });
			else
				line.cells.push_back({ StrCat(count) });
		}
		lines.push_back(std::move(line));
	}
}

std::vector<BoardLine> RevealLines(const ScoreTable &table, const RevealStep &step)
{
	std::vector<BoardLine> lines;
	switch (step.kind) {
	case RevealStepKind::Banked:
		AppendBanked(lines, table);
		break;
	case RevealStepKind::Families:
		lines.push_back({ "", std::string(_("Most kills in a monster family:")), UiFlags::ColorBlue, {}, true, std::string(FamiliesIconPath), AwardIconSize });
		AppendFamilies(lines, table, step.first, step.count);
		break;
	case RevealStepKind::Award:
		AppendAward(lines, table, step.award);
		break;
	case RevealStepKind::Final:
		AppendFinalTable(lines, table);
		break;
	}
	return lines;
}

std::vector<BoardLine> EndLines(const ScoreTable &table)
{
	std::vector<BoardLine> lines;
	switch (EndPage) {
	case FinalPage::Table:
		AppendFinalTable(lines, table);
		break;
	case FinalPage::Families:
		AppendFamilyCounts(lines, table);
		break;
	case FinalPage::Awards:
		AppendAwardCounts(lines, table);
		break;
	}
	return lines;
}

/** "Anna 12   Bo 9" during the reveal: each total counting up as the steps reveal points. */
std::string RunningTotalsText(const ScoreTable &table, const std::vector<RevealStep> &steps)
{
	const std::vector<int32_t> running = score::RunningTotals(table, ScoreFamilyOrder(), steps, RevealIndex + 1);
	std::string out;
	for (size_t row = 0; row < table.rows.size(); row++)
		StrAppend(out, out.empty() ? "" : "      ", table.rows[row].name, " ", running[row]);
	return out;
}

void AdvanceReveal(size_t stepCount)
{
	if (!Revealing)
		return;
	const uint32_t now = static_cast<uint32_t>(SDL_GetTicks());
	while (RevealIndex + 1 < stepCount && now - RevealStepStart >= RevealStepMs) {
		RevealIndex++;
		RevealStepStart += RevealStepMs;
	}
	if (RevealIndex + 1 >= stepCount)
		Revealing = false;
}

void SkipReveal()
{
	Revealing = false;
	RevealIndex = 0;
	EndPage = FinalPage::Table;
	SkipLines = 0;
}

void DrawBox(const Surface &out, const Rectangle &box)
{
	// Twice half transparent: dark enough to read over the dungeon, the game still shows through a little.
	DrawHalfTransparentRectTo(out, box.position.x, box.position.y, box.size.width, box.size.height);
	DrawHalfTransparentRectTo(out, box.position.x, box.position.y, box.size.width, box.size.height);
	UnsafeDrawBorder2px(out, box, BorderColor);
}

int RowHeight(const BoardLine &line)
{
	const int base = LineHeight();
	if (!hd::Enabled())
		return base;
	int maxIcon = !line.icon.empty() ? line.iconSize : 0;
	if (!line.badges.empty())
		maxIcon = std::max(maxIcon, line.badgeSize);
	for (const Cell &cell : line.cells) {
		if (!cell.icon.empty())
			maxIcon = std::max(maxIcon, cell.iconSize);
		if (!cell.badges.empty())
			maxIcon = std::max(maxIcon, cell.badgeSize);
	}
	return maxIcon > 0 ? std::max(base, maxIcon + 4) : base;
}

void DrawBadgeStrip(const Surface &out, const std::vector<std::string> &badges, int badgeSize, int x, int rowY, int rowH, int maxWidth)
{
	if (badges.empty() || badgeSize <= 0 || maxWidth < badgeSize)
		return;
	const int lineHeight = LineHeight();
	const int badgeY = rowY + (rowH - badgeSize) / 2;
	const int textY = rowY + (rowH - lineHeight) / 2;
	int curX = x;
	size_t drawn = 0;
	size_t attempted = 0;
	for (size_t i = 0; i < badges.size(); i++) {
		const bool hasMore = i + 1 < badges.size();
		const int reserve = hasMore ? 28 : 0;
		if (curX + badgeSize + reserve > x + maxWidth && drawn > 0) {
			const size_t remaining = badges.size() - i;
			DrawString(out, StrCat("+", remaining), { { curX + 2, textY }, { x + maxWidth - curX, lineHeight } }, { .flags = UiFlags::ColorGold });
			return;
		}
		attempted++;
		if (hd::DrawPackIcon(out, badges[i], { { curX, badgeY }, { badgeSize, badgeSize } })) {
			curX += badgeSize + BadgeGap;
			drawn++;
		}
	}
	if (drawn == 0 && attempted > 0)
		DrawString(out, StrCat(badges.size()), { { x, textY }, { maxWidth, lineHeight } }, { .flags = UiFlags::ColorGold });
}

void DrawLines(const Surface &out, const std::vector<BoardLine> &lines, Rectangle area)
{
	const int lineHeight = LineHeight();
	int totalHeight = 0;
	for (const BoardLine &line : lines)
		totalHeight += RowHeight(line);
	size_t maxSkip = 0;
	if (totalHeight > area.size.height) {
		int tail = 0;
		maxSkip = lines.size();
		while (maxSkip > 0 && tail + RowHeight(lines[maxSkip - 1]) <= area.size.height) {
			maxSkip--;
			tail += RowHeight(lines[maxSkip]);
		}
		if (maxSkip >= lines.size() && !lines.empty())
			maxSkip = lines.size() - 1;
	}
	SkipLines = std::min(SkipLines, maxSkip);

	int y = area.position.y;
	const int x = area.position.x;
	for (size_t index = SkipLines; index < lines.size(); index++) {
		const BoardLine &line = lines[index];
		const int rowH = RowHeight(line);
		if (y + rowH > area.position.y + area.size.height && index > SkipLines)
			break;
		const int textY = y + (rowH - lineHeight) / 2;

		int labelX = x;
		int labelW = LabelWidth;
		if (!line.icon.empty() && line.iconSize > 0) {
			const int iconY = y + (rowH - line.iconSize) / 2;
			const Rectangle dest { { x, iconY }, { line.iconSize, line.iconSize } };
			if (hd::DrawPackIcon(out, line.icon, dest)
			    || (!line.iconFallback.empty() && hd::DrawPackIcon(out, line.iconFallback, dest))) {
				labelX += line.iconSize + IconGap;
				labelW = std::max(0, labelW - line.iconSize - IconGap);
			}
		}

		if (!line.cells.empty()) {
			if (!line.label.empty())
				DrawString(out, line.label, { { labelX, textY }, { labelW, lineHeight } }, { .flags = UiFlags::ColorWhitegold });
			const int columns = static_cast<int>(line.cells.size());
			const int columnWidth = std::min(MaxColumnWidth, (area.size.width - LabelWidth) / std::max(columns, 1));
			for (int c = 0; c < columns; c++) {
				const Cell &cell = line.cells[c];
				int cellX = x + LabelWidth + (c * columnWidth);
				int cellW = columnWidth - 8;
				if (!cell.badges.empty() && cell.badgeSize > 0) {
					DrawBadgeStrip(out, cell.badges, cell.badgeSize, cellX, y, rowH, cellW);
					continue;
				}
				if (!cell.icon.empty() && cell.iconSize > 0) {
					const int iconY = y + (rowH - cell.iconSize) / 2;
					if (hd::DrawPackIcon(out, cell.icon, { { cellX, iconY }, { cell.iconSize, cell.iconSize } })) {
						cellX += cell.iconSize + IconGap;
						cellW = std::max(0, cellW - cell.iconSize - IconGap);
					}
				}
				DrawString(out, cell.text, { { cellX, textY }, { cellW, lineHeight } }, { .flags = cell.color });
			}
		} else if (line.label.empty()) {
			const int textW = std::max(0, area.size.width - (labelX - x));
			DrawString(out, line.text, { { labelX, textY }, { textW, lineHeight } }, { .flags = line.color });
		} else {
			DrawString(out, line.label, { { labelX, textY }, { labelW, lineHeight } }, { .flags = UiFlags::ColorWhitegold });
			const int textStart = x + LabelWidth;
			const int textAvail = area.size.width - LabelWidth;
			if (!line.badges.empty() && line.badgeSize > 0) {
				constexpr int BankedScoreWidth = 48;
				DrawString(out, line.text, { { textStart, textY }, { BankedScoreWidth, lineHeight } }, { .flags = line.color });
				DrawBadgeStrip(out, line.badges, line.badgeSize, textStart + BankedScoreWidth + IconGap, y, rowH, std::max(0, textAvail - BankedScoreWidth - IconGap));
			} else {
				DrawString(out, line.text, { { textStart, textY }, { textAvail, lineHeight } }, { .flags = line.color });
			}
		}
		y += rowH;
	}
}

} // namespace

void ScoreBoardStartReveal()
{
	if (!ScoringActive())
		return;
	Revealing = true;
	RevealIndex = 0;
	RevealStepStart = static_cast<uint32_t>(SDL_GetTicks());
	EndPage = FinalPage::Table;
	SkipLines = 0;
	ChatLogFlag = false;
	HelpFlag = false;
	ScoreBoardFlag = true;
}

void ScoreBoardReset()
{
	ScoreBoardFlag = false;
	Revealing = false;
	RevealIndex = 0;
	EndPage = FinalPage::Table;
	SkipLines = 0;
}

void ToggleScoreBoard()
{
	if (!ScoringActive())
		return;
	if (ScoreBoardFlag && Revealing) {
		SkipReveal();
		return;
	}
	ScoreBoardFlag = !ScoreBoardFlag;
	if (ScoreBoardFlag) {
		ChatLogFlag = false;
		HelpFlag = false;
		SkipLines = 0;
	}
}

void ScoreBoardKey(int direction)
{
	if (!ScoreBoardFlag)
		return;
	if (Revealing) {
		SkipReveal();
		return;
	}
	const ScoreTable *table = ScoreTableIfAny();
	const bool ended = table != nullptr && table->ended != EndReason::None;
	switch (direction) {
	case 0:
		if (SkipLines > 0)
			SkipLines--;
		break;
	case 1:
		SkipLines++;
		break;
	case 2:
	case 3:
		if (ended) {
			const int step = direction == 2 ? -1 : 1;
			EndPage = static_cast<FinalPage>((static_cast<int>(EndPage) + 3 + step) % 3);
			SkipLines = 0;
		}
		break;
	default:
		break;
	}
}

void DrawScoreBoard(const Surface &out)
{
	const ScoreTable *table = ScoreTableIfAny();
	const Rectangle box = BoardRect();
	DrawBox(out, box);

	const int lineHeight = LineHeight();
	const int x = box.position.x + Padding;
	const int width = box.size.width - (2 * Padding);

	std::string title;
	std::vector<BoardLine> lines;
	std::string footer;
	std::string totalsLine;
	if (table == nullptr) {
		title = _("Score Board");
		lines.push_back({ "", std::string(_("The score table has not arrived yet.")) });
	} else if (table->ended == EndReason::None) {
		title = _("Score Board");
		lines = LiveLines(*table);
		footer = _("Places and banked points only; the counts are revealed when the game ends. Up/down: scroll.");
	} else {
		const std::vector<RevealStep> steps = score::BuildRevealSteps(*table, ScoreFamilyOrder());
		AdvanceReveal(steps.size());
		if (Revealing) {
			title = StrCat(_("Final Scores"), " (", RevealIndex + 1, "/", steps.size(), ")");
			lines = RevealLines(*table, steps[RevealIndex]);
			totalsLine = RunningTotalsText(*table, steps);
			footer = _("Press an arrow key to see the final table.");
		} else {
			switch (EndPage) {
			case FinalPage::Table:
				title = _("Final Scores");
				break;
			case FinalPage::Families:
				title = _("Final Scores: families");
				break;
			case FinalPage::Awards:
				title = _("Final Scores: awards");
				break;
			}
			lines = EndLines(*table);
			footer = _("Left/right: table, families, awards. Up/down: scroll.");
		}
	}

	int y = box.position.y + Padding;
	DrawString(out, title, { { x, y }, { width, lineHeight } }, { .flags = UiFlags::ColorWhitegold | UiFlags::AlignCenter });
	y += lineHeight + 6;
	DrawHorizontalLine(out, { x, y }, width, RuleColor);
	y += 8;
	if (!totalsLine.empty()) {
		// The totals counting up go at the top of the box: the chat lines of the end are drawn over the bottom of the screen.
		DrawString(out, totalsLine, { { x, y }, { width, lineHeight } }, { .flags = UiFlags::ColorGold | UiFlags::AlignCenter });
		y += lineHeight + (lineHeight / 2);
	}
	const int footerY = box.position.y + box.size.height - Padding - lineHeight;
	DrawLines(out, lines, { { x, y }, { width, footerY - 6 - y } });
	if (!footer.empty()) {
		DrawHorizontalLine(out, { x, footerY - 4 }, width, RuleColor);
		DrawString(out, footer, { { x, footerY }, { width, lineHeight } }, { .flags = UiFlags::ColorWhitegold | UiFlags::AlignCenter });
	}
}

} // namespace devilution
