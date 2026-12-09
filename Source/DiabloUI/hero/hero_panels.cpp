#include "DiabloUI/hero/hero_panels.hpp"

#include <algorithm>
#include <string>

namespace devilution::heropanels {

namespace {

constexpr int TitleHeight = 35;
constexpr int ButtonHeight = 35;
constexpr int OkWidth = 140;
constexpr int CancelWidth = 144;
constexpr int MinPanelWidth = 32;

} // namespace

Layout LayOut(Size screen, std::size_t count)
{
	Layout layout;
	const int w = screen.width;
	const int h = screen.height;
	const int margin = std::max(8, h / 30);
	layout.title = { { 0, margin }, { w, TitleHeight } };
	const int buttonY = h - margin - ButtonHeight;
	const int buttonsWidth = OkWidth + 10 + CancelWidth;
	const int buttonX = (w - buttonsWidth) / 2;
	layout.ok = { { buttonX, buttonY }, { OkWidth, ButtonHeight } };
	layout.cancel = { { buttonX + OkWidth + 10, buttonY }, { CancelWidth, ButtonHeight } };
	if (count == 0) return layout;

	const int n = static_cast<int>(count);
	const int top = layout.title.position.y + TitleHeight + margin / 2;
	const int bottom = buttonY - margin / 2;
	const int gap = std::max(6, w / 64);
	const int availW = w - 2 * margin - (n - 1) * gap;
	const int availH = bottom - top;
	if (availW <= 0 || availH <= 0) return layout;
	// as tall as the space between title and buttons, unless the row would be too wide: then as wide as the screen allows
	int panelH = availH;
	int panelW = panelH * ShotWidth / ShotHeight;
	if (panelW * n > availW) {
		panelW = availW / n;
		panelH = panelW * ShotHeight / ShotWidth;
	}
	if (panelW < MinPanelWidth) return layout;
	const int rowW = panelW * n + gap * (n - 1);
	const int x0 = (w - rowW) / 2;
	const int y0 = top + (availH - panelH) / 2;
	for (int i = 0; i < n; ++i)
		layout.panels.push_back({ { x0 + i * (panelW + gap), y0 }, { panelW, panelH } });
	return layout;
}

std::optional<std::size_t> PanelAt(const Layout &layout, Point point)
{
	for (std::size_t i = 0; i < layout.panels.size(); ++i) {
		if (layout.panels[i].contains(point)) return i;
	}
	return std::nullopt;
}

std::size_t MoveFocus(std::size_t current, int delta, std::size_t count, bool wrap)
{
	if (count == 0) return 0;
	const auto n = static_cast<long long>(count);
	long long next = static_cast<long long>(std::min(current, count - 1)) + delta;
	if (wrap) {
		next %= n;
		if (next < 0) next += n;
	} else {
		next = std::clamp<long long>(next, 0, n - 1);
	}
	return static_cast<std::size_t>(next);
}

Rectangle TextBand(Rectangle panel)
{
	const int inset = 4;
	const int band = std::min(TextBandHeight, panel.size.height / 3);
	return { { panel.position.x + inset, panel.position.y + panel.size.height - band - inset }, { std::max(0, panel.size.width - 2 * inset), band } };
}

std::array<Rectangle, 4> StatCells(Rectangle band, int top, int rowHeight, const std::array<int, 4> &widths)
{
	int left = std::max(widths[0], widths[2]);
	int right = std::max(widths[1], widths[3]);
	int gap = std::clamp(band.size.width - left - right, StatMinGap, StatGap);
	if (left + right + gap > band.size.width) { // (too narrow: each column its share of the band, its text squeezed into it)
		const int room = std::max(0, band.size.width - gap);
		const int total = std::max(1, left + right);
		left = room * left / total;
		right = room - left;
	}
	const int x0 = band.position.x + (band.size.width - left - gap - right) / 2;
	const int x1 = x0 + left + gap;
	return { {
		{ { x0, top }, { left, rowHeight } },
		{ { x1, top }, { right, rowHeight } },
		{ { x0, top + rowHeight }, { left, rowHeight } },
		{ { x1, top + rowHeight }, { right, rowHeight } },
	} };
}

std::string HeroShotPath(std::string_view classKey)
{
	return std::string("ui/heroselect/") + std::string(classKey) + ".png";
}

NameLayout LayOutNameEntry(Size screen, std::size_t count)
{
	NameLayout name;
	name.panel = name.label = name.edit = name.stats = { { 0, 0 }, { 0, 0 } };
	const Layout row = LayOut(screen, count);
	if (row.panels.empty()) return name;
	name.panel = row.panels.front();
	const int margin = std::max(8, screen.height / 30);
	const int left = name.panel.position.x + name.panel.size.width + margin;
	const int right = std::max(left, row.panels.back().position.x + row.panels.back().size.width);
	const int areaW = right - left;
	const int editW = std::min(320, areaW);
	// label, field and stats as one group, centred on the panel
	const int statsH = StatRows * StatRowHeight;
	const int groupH = 33 + 8 + 33 + 28 + statsH;
	const int top = name.panel.position.y + (name.panel.size.height - groupH) / 2;
	name.label = { { left, top }, { areaW, 33 } };
	name.edit = { { left + (areaW - editW) / 2, top + 33 + 8 }, { editW, 33 } };
	const int statsW = std::min(300, areaW);
	name.stats = { { left + (areaW - statsW) / 2, name.edit.position.y + 33 + 28 }, { statsW, statsH } };
	return name;
}

std::optional<DeepLink> ParseDeepLink(std::string_view text)
{
	constexpr std::string_view Screen = "heroselect:";
	if (text.substr(0, Screen.size()) != Screen) return std::nullopt;
	text.remove_prefix(Screen.size());
	const std::size_t colon = text.find(':');
	const std::string_view step = text.substr(0, colon);
	DeepLink link;
	if (step == "classes") {
		link.step = DeepLink::Step::Classes;
	} else if (step == "name") {
		link.step = DeepLink::Step::Name;
	} else {
		return std::nullopt;
	}
	if (colon != std::string_view::npos) link.classKey = std::string(text.substr(colon + 1));
	return link;
}

} // namespace devilution::heropanels
