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

// 拖动落点（第 166 条）：slot 是**行**空间的插入位。落在某个分组块里就进那个组，
// 落在末尾/顶层就回到顶层；组内顺序按落点算。g.tabs 最终按"组顺序 + 顶层"重新排一遍，
// 面板的行表就是照这个顺序生成的，拖完和眼睛看到的一致。
static void ReorderTabs(int from, int slot)
{
	if (from < 0 || from >= (int)g.tabs.size()) return;
	std::vector<SidebarRowRef> rows = SidebarRows();
	if (slot < 0) slot = 0;
	if (slot > (int)rows.size()) slot = (int)rows.size();

	// 落点属于哪个组（第 166 条）：
	//  slot 那一行是标签 -> 跟着这个标签；
	//  slot 那一行是组头 -> 进这个组，插到最前；
	//  slot 到了末尾（拖到最底）-> 跟着最后一个标签走，别把"往下拖一点"当成"踢出分组"。
	int targetGroup = -1;
	auto groupOfRow = [](const SidebarRowRef& row)
	{
		// 目录行跟着它所属的标签走（第 171 条）；组头就是它自己的组。
		if (row.tab >= 0 && !row.isTab)
		{
			const int owner = g.tabs[row.tab].group;
			return (owner >= 0 && owner < (int)g.tabGroups.size()) ? owner : -1;
		}
		return (row.group >= 0 && row.group < (int)g.tabGroups.size()) ? row.group : -1;
	};
	if (slot < (int)rows.size())
	{
		targetGroup = groupOfRow(rows[slot]);
	}
	else if (!rows.empty())
	{
		targetGroup = groupOfRow(rows.back());
	}

	std::vector<std::vector<int>> grouped(g.tabGroups.size());
	std::vector<int> top;
	std::vector<char> seen(g.tabs.size(), 0);
	for (const SidebarRowRef& row : rows)
	{
		if (row.tab < 0 || row.tab == from) continue;
		if (!row.isTab) continue;   // 目录行不算标签（第 171 条）
		seen[row.tab] = 1;
		if (row.group >= 0 && row.group < (int)grouped.size()) grouped[row.group].push_back(row.tab);
		else top.push_back(row.tab);
	}
	// 折叠起来的组，它的标签不在行表里。它们不能丢：按原顺序补到各自组的末尾，
	// 否则下面"数量对不上就放弃"会让"有折叠组时拖动永远不动"。
	for (int i = 0; i < (int)g.tabs.size(); ++i)
	{
		if (i == from || seen[i]) continue;
		const int gi = g.tabs[i].group;
		if (gi >= 0 && gi < (int)grouped.size()) grouped[gi].push_back(i);
		else top.push_back(i);
	}

	// 插入位置：数一数 slot 之前、同一个目标容器里有几个标签。
	int insertAt = 0;
	for (int i = 0; i < slot && i < (int)rows.size(); ++i)
	{
		const SidebarRowRef& row = rows[i];
		if (row.tab < 0 || row.tab == from) continue;
		if (!row.isTab) continue;   // 目录行不占插入位
		const int rowGroup = (row.group >= 0 && row.group < (int)grouped.size()) ? row.group : -1;
		if (rowGroup == targetGroup) ++insertAt;
	}
	if (targetGroup >= 0)
	{
		std::vector<int>& list = grouped[targetGroup];
		if (insertAt > (int)list.size()) insertAt = (int)list.size();
		list.insert(list.begin() + insertAt, from);
	}
	else
	{
		if (insertAt > (int)top.size()) insertAt = (int)top.size();
		top.insert(top.begin() + insertAt, from);
	}

	std::vector<int> order;
	std::vector<int> newGroup(g.tabs.size(), -1);
	for (int gi = 0; gi < (int)grouped.size(); ++gi)
	{
		for (int index : grouped[gi])
		{
			order.push_back(index);
			newGroup[index] = gi;
		}
	}
	for (int index : top) order.push_back(index);

	if ((int)order.size() != (int)g.tabs.size()) return;   // 缺项就别动（防御：行表不该少标签）

	std::vector<Tab> tabs;
	tabs.reserve(order.size());
	std::vector<int> newIndex(g.tabs.size(), 0);
	for (int i = 0; i < (int)order.size(); ++i)
	{
		Tab tab = g.tabs[order[i]];
		tab.group = newGroup[order[i]];
		tabs.push_back(tab);
		newIndex[order[i]] = i;
	}
	const int oldCurrent = g.tab;
	g.tabs.swap(tabs);
	if (oldCurrent >= 0 && oldCurrent < (int)newIndex.size()) g.tab = newIndex[oldCurrent];
	SaveSession();
}

// 幽灵框跟标签行一个形状（一行，只有名字）。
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
