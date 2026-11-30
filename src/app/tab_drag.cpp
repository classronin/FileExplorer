#include "app/app.h"
#include "app/window_input.h"
#include "app/window_input_internal.h"
#include "core/model.h"
#include "navigation/navigation.h"
#include "platform/platform.h"
#include "ui/ui.h"
#include "ui/pane.h"

#include <windows.h>

// ---------------------------------------------------------------------------
//  标签拖动：侧栏内拖动标签重排，浮动幽灵框跟随鼠标
// ---------------------------------------------------------------------------

static void ReorderTabs(int from, int slot)
{
	if (from < 0 || from >= (int)g.tabs.size()) return;
	int to = slot;
	if (to > from) to -= 1;
	if (to < 0 || to >= (int)g.tabs.size() || to == from) return;

	Tab moved = g.tabs[from];
	g.tabs.erase(g.tabs.begin() + from);
	g.tabs.insert(g.tabs.begin() + to, moved);

	if (g.tab == from) g.tab = to;
	else if (from < g.tab && to >= g.tab) g.tab -= 1;
	else if (from > g.tab && to <= g.tab) g.tab += 1;
	SaveSession();
}

static RECT TabDragGhostRect(POINT pt)
{
	return RECT{ pt.x + S(12), pt.y + S(6), pt.x + S(172), pt.y + S(32) };
}

// 只刷新新旧幽灵框和标签栏，不再整窗重绘。
static RECT TabDragDirtyRect(POINT from, POINT to)
{
	RECT dirty = SidebarRect();
	RECT ghost = TabDragGhostRect(to);
	RECT oldGhost = TabDragGhostRect(from);
	UnionRect(&dirty, &dirty, &ghost);
	UnionRect(&dirty, &dirty, &oldGhost);
	return dirty;
}

// 拖动真正开始（指针越过系统拖动阈值）时调用：幽灵框从这一刻才出现，
// 按住不动或单击都不进入拖动，也就不会闪一下幽灵。
void BeginTabDrag(HWND hwnd, POINT pt, int tab)
{
	if (tab < 0 || tab >= (int)g.tabs.size()) return;
	g.dragTabActive = true;
	g.dragTab = tab;
	g.dragPoint = pt;
	g.dropSlot = SidebarSlotAt(pt);
	if (!hwnd) return;
	RECT dirty = TabDragDirtyRect(pt, pt);
	InvalidateClientRect(&dirty);
}

void MoveTabDrag(HWND hwnd, POINT pt)
{
	POINT oldPoint = g.dragPoint;
	g.dragPoint = pt;
	g.dropSlot = SidebarSlotAt(pt);
	if (!hwnd) return;
	RECT dirty = TabDragDirtyRect(oldPoint, pt);
	// 幽灵框会跨出侧栏，所以不能只失效主窗口：InvalidateClientRect 先 SyncOverlayPane()，
	// 拖动期间整窗弹层是开着的，于是每次移动都重画弹层，幽灵才跟得住指针（上下也跟）。
	InvalidateClientRect(&dirty);
}

void FinishTabDrag(HWND hwnd)
{
	RECT dirty = TabDragDirtyRect(g.dragPoint, g.dragPoint);
	ReorderTabs(g.dragTab, g.dropSlot);
	g.dragTabActive = false;
	g.dragTab = -1;
	g.dropSlot = -1;
	if (hwnd) InvalidateClientRect(&dirty);
}
