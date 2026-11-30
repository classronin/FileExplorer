#include "ui/ui.h"
#include "ui/chrome_parts.h"
#include "platform/platform.h"
#include "navigation/navigation.h"
#include "filesystem/filesystem.h"

#include <algorithm>

bool UpdateHover(POINT pt)
{
	int oldTitle = g.hoverTitle;
	int oldMenu = g.hoverMenu;
	int oldToolbar = g.hoverToolbar;
	int oldAddressPart = g.hoverAddressPart;
	int oldTab = g.hoverTab;
	int oldTabClose = g.hoverTabClose;
	int oldItem = g.hoverItem;
	bool oldScrollbar = g.hoverScrollbar;
	bool oldHScrollbar = g.hoverHScrollbar;
	bool oldSplitter = g.hoverSplitter;

	RECT splitter = SidebarSplitterRect();
	g.hoverSplitter = pt.x >= splitter.left && pt.x < splitter.right &&
		pt.y >= splitter.top && pt.y < splitter.bottom;

	g.hoverTitle = TitleButtonAt(pt);
	g.hoverMenu = MenuIndexAt(pt);
	g.hoverToolbar = ToolbarButtonAt(pt);
	g.hoverAddressPart = g.focus == FocusAddress ? -1 : AddressPartAt(pt);
	int chevron = g.focus == FocusAddress ? -1 : AddressChevronAt(pt);
	if (chevron >= 0) g.hoverAddressPart = chevron;

	int tab = SidebarTabAt(pt);
	g.hoverTab = tab;
	g.hoverTabClose = SidebarCloseAt(pt);

	RECT list = ListRect();
	if (pt.x >= list.left && pt.x < list.right && pt.y >= list.top && pt.y < list.bottom)
	{
		g.hoverItem = g.dragTabActive ? -1 : ItemAt(pt);
		g.hoverScrollbar = OverScrollbar(pt);
		g.hoverHScrollbar = OverHScrollbar(pt);
	}
	else
	{
		g.hoverItem = -1;
		g.hoverScrollbar = false;
		g.hoverHScrollbar = false;
	}

	return oldTitle != g.hoverTitle ||
		oldMenu != g.hoverMenu ||
		oldToolbar != g.hoverToolbar ||
		oldAddressPart != g.hoverAddressPart ||
		oldTab != g.hoverTab ||
		oldTabClose != g.hoverTabClose ||
		oldItem != g.hoverItem ||
		oldScrollbar != g.hoverScrollbar ||
		oldHScrollbar != g.hoverHScrollbar ||
		oldSplitter != g.hoverSplitter;
}

void ClearHover()
{
	g.hoverTitle = -1;
	g.hoverMenu = -1;
	g.hoverToolbar = -1;
	g.hoverAddressPart = -1;
	g.hoverTab = -1;
	g.hoverTabClose = -1;
	g.hoverItem = -1;
	g.hoverScrollbar = false;
	g.hoverHScrollbar = false;
	g.hoverSplitter = false;
}

// ---------------------------------------------------------------------------
//  Small glyphs
// ---------------------------------------------------------------------------

void DrawChrome(HDC dc)
{
	DrawTitle(dc);
	DrawMenuBar(dc);
	DrawToolbar(dc);
	DrawSidebar(dc);
	// 标签与视图之间的分隔线：常驻 1px 边线，悬停/拖动时整条高亮。
	{
		RECT split = SidebarSplitterRect();
		Fill(dc, split, g.sidebarDrag || g.hoverSplitter ? g.cAccent : g.cBorder);
	}
	DrawStatus(dc);
}

// Pane 化之后，各区域由各自的子窗口画，下面是按区域拆开的入口。
void DrawChromeTop(HDC dc)
{
	DrawTitle(dc);
	DrawMenuBar(dc);
	DrawToolbar(dc);
}

void DrawSplitterBar(HDC dc)
{
	RECT split = SidebarSplitterRect();
	Fill(dc, split, g.sidebarDrag || g.hoverSplitter ? g.cAccent : g.cBorder);
}
