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

int ToolbarButtonAt(POINT pt)
{
	for (int i = 0; i < 3; ++i)
	{
		RECT box = ToolbarButtonRect(i);
		if (pt.x >= box.left && pt.x < box.right && pt.y >= box.top && pt.y < box.bottom) return i;
	}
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
		canBack = !locked && !tab->back.empty();
		canForward = !locked && !tab->forward.empty();
	}
	bool canUp = !locked && !g.path.empty() && ParentOf(g.path) != g.path;

	for (int i = 0; i < 3; ++i)
	{
		RECT box = ToolbarButtonRect(i);
		bool enabled = i == 0 ? canBack : (i == 1 ? canForward : canUp);
		if (enabled && g.hoverToolbar == i)
			RoundFill(dc, box, S(4), g.cHover);
		DrawChevron(dc, box, i, g.cText, enabled);
	}

	DrawAddressBar(dc);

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
		if (g.focus == FocusSearch && EditHasSelection())
		{
			int start = 0;
			int end = 0;
			EditSelectionRange(start, end);
			int x1 = searchText.left + TextCaretX(dc, g.filter, start, g.fontUi);
			int x2 = searchText.left + TextCaretX(dc, g.filter, end, g.fontUi);
			x1 = (std::max)(x1, (int)searchText.left);
			x2 = (std::min)(x2, (int)searchText.right);
			if (x2 > x1)
				Fill(dc, RECT{ x1, searchText.top + S(3), x2, searchText.bottom - S(3) }, g.cSelect);
		}
		Text(dc, g.filter, searchText, g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
	}

	if (g.focus == FocusSearch && g.caretOn)
	{
		int x = searchText.left + TextCaretX(dc, g.filter, g.filterCaret, g.fontUi);
		if (x > search.right - S(6)) x = search.right - S(6);
		Line(dc, x, search.top + S(5), x, search.bottom - S(5), g.cText);
	}
	if (g.focus == FocusSearch)
		DrawComposition(dc, searchText, g.filter, g.filterCaret, g.composition, g.fontUi);

	Line(dc, 0, rc.bottom - 1, rc.right, rc.bottom - 1, g.cBorder);
}

