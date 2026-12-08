#include "ui/ui.h"
#include "ui/chrome_parts.h"
#include "platform/platform.h"
#include "navigation/navigation.h"
#include "filesystem/filesystem.h"

#include <algorithm>
#include <cstdio>

static RECT ToolbarButtonRect(int index)
{
	RECT toolbar = ToolbarRect();
	int size = S(28);
	int gap = S(4);
	int left = toolbar.left + S(10) + index * (size + gap);
	int top = toolbar.top + (toolbar.bottom - toolbar.top - size) / 2;
	return RECT{ left, top, left + size, top + size };
}

// 工具栏右侧那两个按钮（第 184 条）：`终端` 和它的 `v` 下拉，夹在地址栏和搜索框之间。
// 从搜索框往左排：`v` 紧贴搜索框，`终端` 再往左一个间距。
static RECT RightToolButtonRect(int width, int right)
{
	RECT toolbar = ToolbarRect();
	int height = S(26);
	int top = toolbar.top + (toolbar.bottom - toolbar.top - height) / 2;
	return RECT{ right - width, top, right, top + height };
}

RECT TerminalDropRect()
{
	RECT search = SearchRect();
	return RightToolButtonRect(S(24), search.left - S(8));
}

RECT TerminalButtonRect()
{
	RECT drop = TerminalDropRect();
	return RightToolButtonRect(S(54), drop.left - S(6));
}

int ToolbarButtonAt(POINT pt)
{
	for (int i = 0; i < 3; ++i)
	{
		RECT box = ToolbarButtonRect(i);
		// 按钮之间只隔 S(4)：两边各放宽 S(2) 刚好补满空隙，点缝隙也算点按钮。
		InflateRect(&box, S(2), S(2));
		if (pt.x >= box.left && pt.x < box.right && pt.y >= box.top && pt.y < box.bottom) return i;
	}
	// 右侧两个：3 = 终端，4 = `v` 下拉。命中区就是画出来的框，不外扩——
	// 它们紧挨着地址栏和搜索框，扩出去会把两边的点击抢走。
	RECT terminal = TerminalButtonRect();
	if (pt.x >= terminal.left && pt.x < terminal.right && pt.y >= terminal.top && pt.y < terminal.bottom) return 3;
	RECT drop = TerminalDropRect();
	if (pt.x >= drop.left && pt.x < drop.right && pt.y >= drop.top && pt.y < drop.bottom) return 4;
	return -1;
}

RECT SearchRect()
{
	RECT toolbar = ToolbarRect();
	int width = S(210);
	int height = S(26);
	int right = toolbar.right - S(10);
	int top = toolbar.top + (toolbar.bottom - toolbar.top - height) / 2;
	return RECT{ right - width, top, right, top + height };
}

static int TextCaretX(HDC dc, const std::wstring& text, int caret, HFONT font)
{
	if (caret < 0) caret = 0;
	if (caret > (int)text.size()) caret = (int)text.size();
	HGDIOBJ oldFont = SelectObject(dc, font ? font : g.fontUi);
	SIZE size{};
	std::wstring prefix = text.substr(0, caret);
	GetTextExtentPoint32W(dc, prefix.c_str(), (int)prefix.size(), &size);
	SelectObject(dc, oldFont);
	return size.cx;
}

void DrawToolbar(HDC dc)
{
	RECT rc = ToolbarRect();
	Fill(dc, rc, g.cBg);
	bool canBack = false;
	bool canForward = false;
	bool locked = PathLocked();
	if (Tab* tab = CurrentTab())
	{
		canBack = !locked && HasHistoryTarget(tab->back);
		canForward = !locked && HasHistoryTarget(tab->forward);
	}
	bool canUp = !locked && !g.path.empty() && ParentOf(g.path) != g.path;

	for (int i = 0; i < 3; ++i)
	{
		RECT box = ToolbarButtonRect(i);
		bool enabled = i == 0 ? canBack : (i == 1 ? canForward : canUp);
		if (enabled && g.pressToolbar == i)
			RoundFill(dc, box, S(4), Mix(g.cHover, g.cText, 15));
		else if (enabled && g.hoverToolbar == i)
			RoundFill(dc, box, S(4), g.cHover);
		DrawChevron(dc, box, i, g.cText, enabled);
	}

	DrawAddressBar(dc);

	// 终端按钮 + `v` 下拉（第 184 条）：默认 shell 在 `v` 里改，按钮本身只负责"开一个"。
	{
		RECT terminal = TerminalButtonRect();
		bool hot = g.hoverToolbar == 3;
		bool down = hot && g.pressToolbar == 3;
		RoundFill(dc, terminal, S(4), down ? Mix(g.cSurface, g.cText, 15) : (hot ? g.cHover : g.cSurface));
		RoundFrame(dc, terminal, S(4), g.cBorder, 1);
		Text(dc, L"终端", terminal, g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_CENTER);

		RECT drop = TerminalDropRect();
		bool dropHot = g.hoverToolbar == 4;
		bool dropDown = dropHot && g.pressToolbar == 4;
		RoundFill(dc, drop, S(4), dropDown ? Mix(g.cSurface, g.cText, 15) : (dropHot ? g.cHover : g.cSurface));
		RoundFrame(dc, drop, S(4), g.cBorder, 1);
		DrawChevron(dc, drop, 3, g.cText, true);   // 3 = 向下 ∨，这里表示"展开这个下拉"
	}

	RECT search = SearchRect();
	RoundFill(dc, search, S(4), g.cSurface);
	RoundFrame(dc, search, S(4), g.focus == FocusSearch ? g.cAccent : g.cBorder, 1);

	int glyph = S(12);
	RECT glass{ search.left + S(9), (search.top + search.bottom - glyph) / 2, search.left + S(9) + glyph, (search.top + search.bottom + glyph) / 2 };
	HPEN pen = CreatePen(PS_SOLID, 1, g.cDim);
	HGDIOBJ oldPen = SelectObject(dc, pen);
	HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
	Ellipse(dc, glass.left, glass.top, glass.left + glyph - S(3), glass.top + glyph - S(3));
	MoveToEx(dc, glass.left + glyph - S(4), glass.top + glyph - S(4), nullptr);
	LineTo(dc, glass.right, glass.bottom);
	SelectObject(dc, oldBrush);
	SelectObject(dc, oldPen);
	DeleteObject(pen);

	RECT searchText{ search.left + S(28), search.top, search.right - S(8), search.bottom };
	if (g.filter.empty() && g.focus != FocusSearch)
		Text(dc, L"搜索（含子目录）", searchText, g.cDim, g.fontUi, DT_SINGLELINE | DT_VCENTER);
	else
	{
		int selLeft = 0;
		int selRight = 0;
		int selStart = 0;
		int selEnd = 0;
		if (g.focus == FocusSearch && EditHasSelection())
		{
			EditSelectionRange(selStart, selEnd);
			int x1 = searchText.left + TextCaretX(dc, g.filter, selStart, g.fontUi);
			int x2 = searchText.left + TextCaretX(dc, g.filter, selEnd, g.fontUi);
			selLeft = (std::max)(x1, (int)searchText.left);
			selRight = (std::min)(x2, (int)searchText.right);
			// 和地址栏/重命名框一致：系统高亮蓝。灰色 cSelect 是列表行选中的底色。
			if (selRight > selLeft)
				Fill(dc, RECT{ selLeft, searchText.top + S(3), selRight, searchText.bottom - S(3) }, g.cEditSelect);
		}
		Text(dc, g.filter, searchText, g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
		// 选中那一截用高亮前景色再画一次，只裁在选区里：整行不拆段，字距才对得齐。
		if (selRight > selLeft)
		{
			std::wstring part = g.filter.substr(selStart, selEnd - selStart);
			int partX = searchText.left + TextCaretX(dc, g.filter, selStart, g.fontUi);
			RECT box{ partX, searchText.top, partX + TextCaretX(dc, part, (int)part.size(), g.fontUi), searchText.bottom };
			int saved = SaveDC(dc);
			if (saved)
			{
				IntersectClipRect(dc, selLeft, searchText.top, selRight, searchText.bottom);
				Text(dc, part, box, g.cEditSelectText, g.fontUi, DT_SINGLELINE | DT_VCENTER);
				RestoreDC(dc, saved);
			}
		}
	}

	if (g.focus == FocusSearch && g.caretOn)
	{
		int x = searchText.left + TextCaretX(dc, g.filter, g.filterCaret, g.fontUi);
		if (x > search.right - S(6)) x = search.right - S(6);
		Line(dc, x, search.top + S(5), x, search.bottom - S(5), g.cText);
	}
	if (g.focus == FocusSearch)
		DrawComposition(dc, searchText, g.filter, g.filterCaret, g.composition, g.fontUi);

	// 底边线只画在视图面板这一段：左边是标签面板，不归工具栏管。
	Line(dc, rc.left, rc.bottom - 1, rc.right, rc.bottom - 1, g.cBorder);
}

