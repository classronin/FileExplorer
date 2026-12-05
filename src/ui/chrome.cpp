#include "ui/ui.h"
#include "ui/pane.h"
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
	int oldGroup = g.hoverGroup;
	int oldItem = g.hoverItem;
	bool oldScrollbar = g.hoverScrollbar;
	bool oldHScrollbar = g.hoverHScrollbar;
	bool oldSplitter = g.hoverSplitter;
	bool oldSidebarScroll = g.hoverSidebarScroll;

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
	g.hoverGroup = SidebarGroupAt(pt);
	// 滚动条那块板子自己就是一块热区：只用来点亮滑块，不参与任何滚动。
	g.hoverSidebarScroll = OverSidebarScrollbar(pt);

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

	// 悬停变了就当场只刷"变了的那块"：标签/滑块都在侧栏，扫过一串标签时
	// 不该整窗（标题栏+工具栏+列表+缩略图）重画一遍。别的地方变了才整窗刷。
	// 放在这里做，是因为只有这里同时知道 old / new，调用方漏刷也不会留下残影。
	bool changed = oldTitle != g.hoverTitle ||
		oldMenu != g.hoverMenu ||
		oldToolbar != g.hoverToolbar ||
		oldAddressPart != g.hoverAddressPart ||
		oldTab != g.hoverTab ||
		oldTabClose != g.hoverTabClose ||
		oldGroup != g.hoverGroup ||
		oldItem != g.hoverItem ||
		oldScrollbar != g.hoverScrollbar ||
		oldHScrollbar != g.hoverHScrollbar ||
		oldSplitter != g.hoverSplitter ||
		oldSidebarScroll != g.hoverSidebarScroll;
	if (!changed || !g.hwnd) return false;

	bool sidebarOnly = oldTitle == g.hoverTitle &&
		oldMenu == g.hoverMenu &&
		oldToolbar == g.hoverToolbar &&
		oldAddressPart == g.hoverAddressPart &&
		oldItem == g.hoverItem &&
		oldScrollbar == g.hoverScrollbar &&
		oldHScrollbar == g.hoverHScrollbar &&
		oldSplitter == g.hoverSplitter;
	if (sidebarOnly)
	{
		RECT sidebar = SidebarRect();
		InvalidateClientRect(&sidebar);
		return true;
	}

	// 只在列表里换了一行：只刷离开的那行 + 进入的那行，别整窗重画。
	// 资源管理器也只重画这两行；整窗重画会把可见缩略图全部重绘一遍，
	// 鼠标扫过一列文件时 CPU 就是从这里涨的。
	bool listOnly = oldTitle == g.hoverTitle &&
		oldMenu == g.hoverMenu &&
		oldToolbar == g.hoverToolbar &&
		oldAddressPart == g.hoverAddressPart &&
		oldTab == g.hoverTab &&
		oldTabClose == g.hoverTabClose &&
		oldGroup == g.hoverGroup &&
		oldSplitter == g.hoverSplitter &&
		oldSidebarScroll == g.hoverSidebarScroll;
	if (listOnly)
	{
		int total = TotalVisible();
		if (oldItem >= 0 && oldItem < total)
		{
			RECT row = ItemRect(oldItem);
			InvalidateClientRect(&row);
		}
		if (g.hoverItem >= 0 && g.hoverItem < total)
		{
			RECT row = ItemRect(g.hoverItem);
			InvalidateClientRect(&row);
		}
		// 滚动条的悬停态也在这一格里。
		if (oldScrollbar != g.hoverScrollbar || oldHScrollbar != g.hoverHScrollbar)
		{
			RECT scrollArea = ListRect();
			RECT vbar{ scrollArea.right - ListScrollW(), scrollArea.top, scrollArea.right, scrollArea.bottom };
			RECT hbar{ scrollArea.left, scrollArea.bottom - ListScrollH(), scrollArea.right, scrollArea.bottom };
			InvalidateClientRect(&vbar);
			InvalidateClientRect(&hbar);
		}
		return true;
	}

	InvalidateAll();
	return true;
}

void ClearHover()
{
	g.hoverTitle = -1;
	g.hoverMenu = -1;
	g.hoverToolbar = -1;
	g.hoverAddressPart = -1;
	g.hoverTab = -1;
	g.hoverTabClose = -1;
	g.hoverGroup = -1;
	g.hoverItem = -1;
	g.hoverScrollbar = false;
	g.hoverHScrollbar = false;
	g.hoverSplitter = false;
	g.hoverSidebarScroll = false;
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
