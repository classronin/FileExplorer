#include "ui/ui.h"
#include "ui/popup_state.h"
#include "platform/platform.h"
#include "filesystem/filesystem.h"

#include <shlwapi.h>

#include <algorithm>
#include <utility>
#include <vector>

struct AddressPart
{
	std::wstring label;
	std::wstring target;
	RECT box{};
	RECT chevron{};
};

static std::vector<AddressPart> s_parts;

RECT AddressRect()
{
	RECT toolbar = ToolbarRect();
	int left = toolbar.left + S(10) + 3 * (S(28) + S(4)) + S(10);
	// 右边让给"终端"和它的 `v`（第 184 条），不再直接顶到搜索框。
	int right = TerminalButtonRect().left - S(10);
	if (right <= left) right = left;
	int height = S(26);
	int top = toolbar.top + (toolbar.bottom - toolbar.top - height) / 2;
	return RECT{ left, top, right, top + height };
}

static std::vector<std::pair<std::wstring, std::wstring>> SplitPathParts(const std::wstring& path)
{
	std::vector<std::pair<std::wstring, std::wstring>> parts;
	if (path.empty()) return parts;

	// "驱动器"是自制的虚拟目录：界面上只露名称，::drives 不出现。
	if (path == kDrivesPath)
	{
		parts.push_back(std::make_pair(std::wstring(kDrivesLabel), std::wstring(kDrivesPath)));
		return parts;
	}

	const wchar_t* rest = PathSkipRootW(path.c_str());
	if (!rest || rest <= path.c_str())
	{
		parts.push_back(std::make_pair(path, path));
		return parts;
	}

	size_t length = (size_t)(rest - path.c_str());
	std::wstring root = path.substr(0, length);
	std::wstring rootLabel = root;
	if (rootLabel.size() == 3 && rootLabel[1] == L':' && rootLabel[2] == L'\\')
		rootLabel.pop_back();
	// 盘符路径统一挂一个可点的"驱动器"根：驱动器 › C: › Users，
	// 点第一段直接回驱动器视图，不用退回桌面再找。
	if (root.size() >= 2 && root[1] == L':' && root[0] != L'\\')
		parts.push_back(std::make_pair(std::wstring(kDrivesLabel), std::wstring(kDrivesPath)));
	parts.push_back(std::make_pair(rootLabel, root));

	size_t pos = length;
	while (pos < path.size())
	{
		while (pos < path.size() && (path[pos] == L'\\' || path[pos] == L'/')) pos += 1;
		if (pos >= path.size()) break;
		size_t end = path.find_first_of(L"\\/", pos);
		if (end == std::wstring::npos) end = path.size();
		std::wstring target = path.substr(0, end);
		if (target.size() == 2 && target[1] == L':') target += L'\\';
		parts.push_back(std::make_pair(path.substr(pos, end - pos), target));
		pos = end;
	}
	return parts;
}

// 面包屑：目标一律用长路径（点击、入库都不许出现短名），
// 只有标签在长路径超过 MAX_PATH 时换成 8.3 短名，跟资源管理器一致。
// 短名只换名字不改层级，段数必然相同，所以按下标对齐即可。
static std::vector<std::pair<std::wstring, std::wstring>> BuildAddressParts(const std::wstring& path)
{
	std::vector<std::pair<std::wstring, std::wstring>> parts = SplitPathParts(path);
	if (parts.empty()) return parts;
	std::wstring display = DisplayPath(path);
	if (display == path) return parts;
	std::vector<std::pair<std::wstring, std::wstring>> labels = SplitPathParts(display);
	if (labels.size() != parts.size()) return parts;
	for (size_t i = 0; i < parts.size(); ++i) parts[i].first = labels[i].first;
	return parts;
}

static int MeasureText(HDC dc, const std::wstring& text)
{
	HGDIOBJ oldFont = SelectObject(dc, g.fontUi);
	SIZE size{};
	GetTextExtentPoint32W(dc, text.c_str(), (int)text.size(), &size);
	SelectObject(dc, oldFont);
	return size.cx;
}

static int CaretX(HDC dc, const std::wstring& text, int caret)
{
	if (caret < 0) caret = 0;
	if (caret > (int)text.size()) caret = (int)text.size();
	HGDIOBJ oldFont = SelectObject(dc, g.fontUi);
	SIZE size{};
	std::wstring prefix = text.substr(0, caret);
	GetTextExtentPoint32W(dc, prefix.c_str(), (int)prefix.size(), &size);
	SelectObject(dc, oldFont);
	return size.cx;
}

// 地址栏编辑态的水平滚动量。
// 只有"插入符离可视区边缘还差一点点"时才挪字，插入符不动就绝不动字，
// 这样在三百多字符的长路径里按住左键左右拖选时，字是钉住的，只有选区在长。
int AddressTextScroll(HDC dc, const RECT& text)
{
	if (g.focus != FocusAddress) return 0;
	int view = (int)(text.right - text.left);
	if (!dc || view <= 0) return 0;

	int length = (int)g.address.size();
	int caret = g.addressCaret;
	if (caret < 0) caret = 0;
	if (caret > length) caret = length;

	int total = CaretX(dc, g.address, length);
	int maxScroll = total - view + S(2);
	if (maxScroll < 0) maxScroll = 0;

	if (g.addressTextScrollCaret != caret && !(g.editDragging && g.focus == FocusAddress))
	{
		int caretX = CaretX(dc, g.address, caret);
		int margin = S(4);
		int scroll = g.addressTextScroll;
		if (caretX < scroll + margin) scroll = caretX - margin;
		else if (caretX > scroll + view - margin) scroll = caretX - (view - margin);
		if (scroll < 0) scroll = 0;
		if (scroll > maxScroll) scroll = maxScroll;
		g.addressTextScroll = scroll;
		g.addressTextScrollCaret = caret;
	}
	if (g.addressTextScroll > maxScroll) g.addressTextScroll = maxScroll;
	if (g.addressTextScroll < 0) g.addressTextScroll = 0;
	return g.addressTextScroll;
}

static void DrawBreadcrumb(HDC dc, const RECT& address)
{
	s_parts.clear();

	RECT area{ address.left + S(9), address.top, address.right - S(8), address.bottom };
	auto parts = BuildAddressParts(g.path);
	if (parts.empty()) return;

	int count = (int)parts.size();
	std::vector<int> widths(count);
	int total = 0;
	for (int i = 0; i < count; ++i)
	{
		widths[i] = MeasureText(dc, parts[i].first) + S(14);
		total += widths[i];
	}
	int separator = MeasureText(dc, L"\u203A") + S(8);
	total += separator * count;
	int available = area.right - area.left;
	int ellipsis = MeasureText(dc, L"\u2026") + S(4);

	int start = 0;
	while (start < count - 1 && total + (start > 0 ? ellipsis : 0) > available)
	{
		total -= widths[start];
		total -= separator;
		start += 1;
	}

	int x = area.left;
	if (start > 0)
	{
		RECT text{ x + S(2), area.top, x + ellipsis, area.bottom };
		Text(dc, L"\u2026", text, g.cDim, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
		x += ellipsis;
	}

	for (int i = start; i < count; ++i)
	{
		int right = x + widths[i];
		if (right > area.right) right = area.right;
		if (right < x) right = x;
		RECT box{ x, area.top + S(2), right, area.bottom - S(2) };
		bool hover = g.hoverAddressPart == i - start;
		if (hover) RoundFill(dc, box, S(4), g.cHover);
		RECT text{ box.left + S(7), box.top, box.right - S(2), box.bottom };
		Text(dc, parts[i].first, text, g.cText, g.fontUi,
			DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);

		RECT chevron{ right, area.top, right + separator, area.bottom };
		if (chevron.right > area.right) chevron.right = area.right;
		if (chevron.right < chevron.left) chevron.right = chevron.left;
		if (chevron.right > chevron.left)
		{
			RECT mark{ chevron.left, chevron.top, chevron.right, chevron.bottom };
			Text(dc, L"\u203A", mark, g.cDim, g.fontUi,
				DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
		}

		AddressPart part;
		part.label = parts[i].first;
		part.target = parts[i].second;
		part.box = box;
		part.chevron = chevron;
		s_parts.push_back(part);

		x = chevron.right;
	}
}

void DrawAddressBar(HDC dc)
{
	RECT address = AddressRect();
	RoundFill(dc, address, S(4), g.cSurface);
	RoundFrame(dc, address, S(4), g.focus == FocusAddress ? g.cAccent : g.cBorder, 1);

	if (g.focus != FocusAddress)
	{
		DrawBreadcrumb(dc, address);
		return;
	}

	RECT text = EditTextRect();
	int scroll = AddressTextScroll(dc, text);
	// 选区用系统高亮蓝 + 高亮前景色，和重命名框（inline_editor）一致；
	// 灰色 cSelect 是列表行选中的底色，编辑框里用它会看着像"没选中"。
	int selStart = 0;
	int selEnd = 0;
	int selLeft = 0;
	int selRight = 0;
	if (EditHasSelection())
	{
		EditSelectionRange(selStart, selEnd);
		selLeft = text.left + CaretX(dc, g.address, selStart) - scroll;
		selRight = text.left + CaretX(dc, g.address, selEnd) - scroll;
		selLeft = (std::max)(selLeft, (int)text.left);
		selRight = (std::min)(selRight, (int)text.right);
		if (selRight > selLeft)
			Fill(dc, RECT{ selLeft, text.top + S(3), selRight, text.bottom - S(3) }, g.cEditSelect);
	}

	if (scroll > 0)
	{
		// 已经滚过：整段字往左挪 scroll，超出编辑框的部分裁掉（不再画省略号）。
		RECT draw = text;
		draw.left -= scroll;
		draw.right = draw.left + CaretX(dc, g.address, (int)g.address.size()) + S(8);
		int saved = SaveDC(dc);
		if (saved)
		{
			IntersectClipRect(dc, text.left, text.top, text.right, text.bottom);
			Text(dc, g.address, draw, g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER);
			RestoreDC(dc, saved);
		}
	}
	else
	{
		Text(dc, g.address, text, g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
	}

	// 选中那一截单独用高亮前景色再画一次，只裁在选区里。
	// 不这么做就得把整行拆成三段画，字距会和基础绘制对不齐。
	if (selRight > selLeft)
	{
		std::wstring part = g.address.substr(selStart, selEnd - selStart);
		int partX = text.left + CaretX(dc, g.address, selStart) - scroll;
		RECT box{ partX, text.top, partX + CaretX(dc, part, (int)part.size()), text.bottom };
		int saved = SaveDC(dc);
		if (saved)
		{
			IntersectClipRect(dc, selLeft, text.top, selRight, text.bottom);
			Text(dc, part, box, g.cEditSelectText, g.fontUi, DT_SINGLELINE | DT_VCENTER);
			RestoreDC(dc, saved);
		}
	}

	if (g.caretOn)
	{
		int x = text.left + CaretX(dc, g.address, g.addressCaret) - scroll;
		if (x > address.right - S(4)) x = address.right - S(4);
		if (x < text.left) x = text.left;
		Line(dc, x, address.top + S(5), x, address.bottom - S(5), g.cText);
	}
	DrawComposition(dc, text, g.address, g.addressCaret, g.composition, g.fontUi, scroll);
}

int AddressPartAt(POINT pt)
{
	for (int i = 0; i < (int)s_parts.size(); ++i)
	{
		const RECT& box = s_parts[i].box;
		if (pt.x >= box.left && pt.x < box.right && pt.y >= box.top && pt.y < box.bottom) return i;
	}
	return -1;
}

int AddressChevronAt(POINT pt)
{
	for (int i = 0; i < (int)s_parts.size(); ++i)
	{
		const RECT& box = s_parts[i].chevron;
		if (pt.x >= box.left && pt.x < box.right && pt.y >= box.top && pt.y < box.bottom) return i;
	}
	return -1;
}

RECT AddressChevronRect(int index)
{
	if (index < 0 || index >= (int)s_parts.size()) return RECT{};
	return s_parts[index].chevron;
}

int AddressPartCount()
{
	return (int)s_parts.size();
}

std::wstring AddressPartTarget(int index)
{
	if (index < 0 || index >= (int)s_parts.size()) return std::wstring();
	return s_parts[index].target;
}

void OpenAddressMenu(const RECT& anchor)
{
	std::vector<PanelItem> items;
	items.push_back({ L"剪切", 1, false, false });
	items.push_back({ L"复制", 2, false, false });
	items.push_back({ L"粘贴", 3, false, false });
	items.push_back({ L"", 0, false, true });
	items.push_back({ L"全选", 4, false, false });
	// 长路径下编辑框里显示的是 8.3 短名（DisplayPath），复制它带出去是短名；
	// 这一项专门给"要带走完整长路径"的场合。
	items.push_back({ L"复制完整路径", 5, false, false });
	OpenMenu(items, anchor, 3, -1);
}
