#include "ui/ui.h"
#include "ui/pane.h"
#include "ui/chrome_parts.h"
#include "platform/platform.h"
#include "navigation/navigation.h"
#include "filesystem/filesystem.h"

#include <algorithm>
#include <cstdio>

RECT SidebarItemRect(int index)
{
	RECT sidebar = SidebarRect();
	int top = sidebar.top + S(8) + index * TabRowH() - g.sidebarScroll;
	return RECT{ sidebar.left + S(6), top, sidebar.right - S(6), top + TabRowH() };
}

static int SidebarContentH()
{
	return S(8) + (int)g.tabs.size() * TabRowH() + S(8);
}

void ClampSidebarScroll()
{
	RECT sidebar = SidebarRect();
	int viewport = sidebar.bottom - sidebar.top;
	int maxScroll = SidebarContentH() - viewport;
	if (maxScroll < 0) maxScroll = 0;
	if (g.sidebarScroll > maxScroll) g.sidebarScroll = maxScroll;
	if (g.sidebarScroll < 0) g.sidebarScroll = 0;
}

void ScrollSidebar(int delta)
{
	int before = g.sidebarScroll;
	g.sidebarScroll += delta;
	ClampSidebarScroll();
	if (g.sidebarScroll != before && g.hwnd) InvalidateAll();
}

void EnsureSidebarVisible(int index)
{
	if (index < 0 || index >= (int)g.tabs.size()) return;
	RECT sidebar = SidebarRect();
	int viewport = sidebar.bottom - sidebar.top;
	int top = S(8) + index * TabRowH();
	int bottom = top + TabRowH();
	if (top < g.sidebarScroll) g.sidebarScroll = top;
	else if (bottom > g.sidebarScroll + viewport) g.sidebarScroll = bottom - viewport;
	ClampSidebarScroll();
}

int SidebarTabAt(POINT pt)
{
	RECT sidebar = SidebarRect();
	if (pt.x < sidebar.left || pt.x >= sidebar.right || pt.y < sidebar.top || pt.y >= sidebar.bottom)
		return -1;
	ClampSidebarScroll();
	int relative = pt.y - sidebar.top - S(8) + g.sidebarScroll;
	if (relative < 0) return -1;
	int index = relative / TabRowH();
	if (index < 0 || index >= (int)g.tabs.size()) return -1;
	return index;
}

int SidebarCloseAt(POINT pt)
{
	int index = SidebarTabAt(pt);
	if (index < 0 || g.tabs[index].locked) return -1;
	RECT box = SidebarItemRect(index);
	if (pt.x >= box.right - S(24) && pt.x < box.right) return index;
	return -1;
}

int SidebarSlotAt(POINT pt)
{
	RECT sidebar = SidebarRect();
	ClampSidebarScroll();
	int relative = pt.y - sidebar.top - S(8) + g.sidebarScroll;
	int slot = (relative + TabRowH() / 2) / TabRowH();
	if (slot < 0) slot = 0;
	if (slot > (int)g.tabs.size()) slot = (int)g.tabs.size();
	return slot;
}

// ---------------------------------------------------------------------------
//  Hover
// ---------------------------------------------------------------------------

void DrawSidebar(HDC dc)
{
	RECT rc = SidebarRect();
	Fill(dc, rc, g.cBg);
	Line(dc, rc.right - 1, rc.top, rc.right - 1, rc.bottom, g.cBorder);

	ClampSidebarScroll();
	int saved = SaveDC(dc);
	IntersectClipRect(dc, rc.left, rc.top, rc.right, rc.bottom);

	for (int i = 0; i < (int)g.tabs.size(); ++i)
	{
		RECT box = SidebarItemRect(i);
		if (box.bottom <= rc.top || box.top >= rc.bottom) continue;
		bool selected = i == g.tab;
		bool hover = i == g.hoverTab;

		if (selected) Fill(dc, box, g.cSurface);
		else if (hover) Fill(dc, box, g.cHover);
		if (i == g.dropTab) Fill(dc, box, Mix(g.cSurface, g.cAccent, 22));
		if (selected) Fill(dc, RECT{ box.left, box.top + S(6), box.left + S(3), box.bottom - S(6) }, g.cAccent);
		if (i == g.dropTab) Frame(dc, box, g.cAccent);

		RECT textRect{ box.left + S(12), box.top, box.right - S(30), box.bottom };
		Text(dc, g.tabs[i].name, textRect, g.cText, selected ? g.fontBold : g.fontUi,
			DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

		RECT iconBox{ box.right - S(24), box.top + (TabRowH() - S(12)) / 2, box.right - S(12), box.top + (TabRowH() + S(12)) / 2 };
		if (g.tabs[i].locked || g.tabs[i].lockPath)
			DrawLock(dc, iconBox, g.cDim);
		else if (hover && g.hoverTabClose == i)
			DrawWindowGlyph(dc, iconBox, 3, g.cDim);
	}

	RestoreDC(dc, saved);

	if (g.dragTabActive)
	{
		RECT sidebar = SidebarRect();
		int y = sidebar.top + S(8) + g.dropSlot * TabRowH() - g.sidebarScroll;
		Fill(dc, RECT{ sidebar.left + S(4), y - S(1), sidebar.right - S(4), y + S(1) }, g.cAccent);

		if (g.dragTab >= 0 && g.dragTab < (int)g.tabs.size())
		{
			RECT ghost{ g.dragPoint.x + S(12), g.dragPoint.y + S(6),
				g.dragPoint.x + S(172), g.dragPoint.y + S(32) };
			RoundFill(dc, ghost, S(4), Mix(g.cSurface, g.cAccent, 28));
			Frame(dc, ghost, g.cAccent);
			RECT text{ ghost.left + S(8), ghost.top, ghost.right - S(8), ghost.bottom };
			Text(dc, g.tabs[g.dragTab].name, text, g.cText, g.fontUi,
				DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
		}
	}
}

