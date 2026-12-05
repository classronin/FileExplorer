#include "navigation/navigation.h"
#include "ui/pane.h"
#include "core/model.h"
#include "platform/platform.h"
#include "filesystem/filesystem.h"
#include "ui/ui.h"

#include <algorithm>
#include <cwctype>

Tab* CurrentTab()
{
	if (g.tab < 0 || g.tab >= (int)g.tabs.size()) return nullptr;
	return &g.tabs[g.tab];
}

// 离开一个标签前，把它的现场存到它自己身上：多选、焦点项、锚点、滚动位置。
// 正在扫描时不存（那会儿列表还是空的，存下去等于把上一次的现场抹掉）。
static void CaptureTabState(Tab& tab)
{
	if (_wcsicmp(g.path.c_str(), tab.path.c_str()) != 0) return;
	// 正在扫描而列表还是空的时候，选中项没得可存（存下去等于把上一次的现场抹掉）；
	// 但视口滚动位置跟"列表里有没有条目"无关，照存不误（第 153 条）。
	if (!g.scanning || !g.entries.empty())
	{
		tab.selectedPaths.clear();
		tab.leadPath.clear();
		tab.anchorPath.clear();
		for (int i = 0; i < (int)g.entries.size(); ++i)
		{
			if (i == g.lead) tab.leadPath = g.entries[i].path;
			if (i == g.anchor) tab.anchorPath = g.entries[i].path;
			if (i < (int)g.sel.size() && g.sel[i]) tab.selectedPaths.push_back(g.entries[i].path);
		}
		tab.scrollY = g.scrollY;
		tab.scrollX = g.scrollX;
	}
}

// 真正切过去：只管激活 + 恢复目标标签自己的搜索词。
// 谁保存"离开那个标签时"的搜索词，由外层决定（SwitchTab / CloseTab 的时机不同）。
static void ActivateTab(int index)
{
	if (index < 0 || index >= (int)g.tabs.size()) return;
	g.tab = index;
	g.listLayoutValid = false;
	g.iconLabelRowsValid = false;
	EnsureSidebarVisible(index);
	std::wstring target = g.tabs[index].path;
	std::wstring restore = g.tabs[index].filter;
	// 先把现场捞出来：NavigateTo 进新目录会把它清掉（那是"这个标签换了目录"的意思）。
	std::vector<std::wstring> wantSel = g.tabs[index].selectedPaths;
	std::wstring wantLead = g.tabs[index].leadPath;
	std::wstring wantAnchor = g.tabs[index].anchorPath;
	const int wantScrollY = g.tabs[index].scrollY;
	const int wantScrollX = g.tabs[index].scrollX;
	const int wantView = g.tabs[index].view;
	NavigateTo(target, false, true);
	// 视图跟着标签走：NavigateTo 在"目录没有手动记录"时会退回基础视图并排队自动判定，
	// 切回标签时那一下会把视图换掉、同时把滚动位置清零（第 152 条）。
	// 这个标签离开时是什么视图，回来就还是什么视图。
	if (wantView >= ViewLargeIcon && wantView <= ViewDetails)
	{
		g.pendingAutoViewPath.clear();
		if (g.view != wantView)
		{
			g.view = wantView;
			if (Tab* tab = CurrentTab()) tab->view = wantView;
			g.listLayoutValid = false;
			g.iconLabelRowsValid = false;
		}
	}
	// 只在这个标签确实还停在原目录时还原；扫描结果回来时落到列表上。
	if (_wcsicmp(g.path.c_str(), target.c_str()) == 0 &&
		(!wantSel.empty() || !wantLead.empty() || wantScrollY > 0 || wantScrollX > 0))
	{
		g.restoreSel = wantSel;
		g.restoreLead = wantLead;
		g.restoreAnchor = wantAnchor;
		g.restoreScrollY = wantScrollY;
		g.restoreScrollX = wantScrollX;
		// 切标签不是"进子目录"，别再按父目录去选一项。
		g.selectAfterScan.clear();
		// 目录快照已经贴好（列表里已有条目）就当场把视口摆到位，不等后台扫描那一轮，
		// 否则先画一屏顶部再跳下来（第 152 条）。
		if (wantScrollY > 0 && !g.visible.empty())
		{
			g.scrollY = wantScrollY;
			g.scrollX = wantScrollX;
			g.listLayoutValid = false;
			ClampScroll();
		}
	}
	// NavigateTo 一定清空搜索；这里把该标签自己的词接回来，与离开时看到的一致。
	if (!restore.empty() && !IsDrivesPath(g.path))
	{
		g.filter = restore;
		g.filterCaret = (int)g.filter.size();
		g.filterAnchor = g.filterCaret;
		g.historyFilter = g.filter;
		ScheduleSearch();
		RunScheduledSearch();
	}
	if (g.hwnd) InvalidateAll();
}

void SwitchTab(int index)
{
	// 走之前先把当前搜索词、选中项、滚动位置留在原标签上；不这么做，切标签就等于全扔了。
	// 注意只能在 g.tab 还没变的时候保存，CloseTab 那类已经改过下标的不许走这里。
	if (Tab* old = CurrentTab())
	{
		old->filter = g.filter;
		CaptureTabState(*old);
	}
	ActivateTab(index);
}

void AddTab(const std::wstring& path, bool select, const std::wstring& remark)
{
	std::wstring full = NormalizeDir(path);
	if (full.empty())
	{
		SetStatus(L"不能添加该目录：" + Trim(path), true);
		return;
	}
	Tab tab;
	tab.id = g.nextTabId++;
	tab.path = full;
	// 新标签出生就钉在自己的目录上（第 171 条手测修正）：treeRoot 留空的话，
	// 第一次导航前记下的历史条目带的是空根，后退回来就没法把标签名一起退回。
	tab.treeRoot = full;
	tab.name = LeafLabel(full);
	tab.view = g.view;
	g.tabs.push_back(tab);
	if (select || g.tab < 0)
	{
		SwitchTab((int)g.tabs.size() - 1);
	}
	// 备注在新标签切过去之后再落：SwitchTab 里的 NavigateTo 会按"换目录备注不跟着走"的规矩
	// 清掉标签备注，先写等于白写（第 164 条）。
	if (!remark.empty())
	{
		Tab& added = g.tabs.back();
		if (_wcsicmp(g.path.c_str(), added.path.c_str()) == 0) added.remark = remark;
	}
	SaveSession();
	if (g.hwnd) InvalidateAll();
}

void CloseTab(int index)
{
	if (index < 0 || index >= (int)g.tabs.size()) return;
	if (g.tabs[index].locked) return;
	if (g.tabs.size() <= 1) return;

	g.tabs.erase(g.tabs.begin() + index);
	// 关掉的标签不再引用它的树：没人引用的节点一起清（第 171 条）。
	PruneDirNodes();
	if (g.tab > index) g.tab -= 1;
	else if (g.tab == index) g.tab = std::min(index, (int)g.tabs.size() - 1);
	if (g.tab < 0) g.tab = 0;
	// 已经改过下标：这里不能走 SwitchTab（它会把屏幕上这份搜索词写进要激活的标签）。
	ActivateTab(g.tab);
	SaveSession();
	// 标签少了一个：滚动量可能越界，收一下（滚动条画在标签面板里，会自己消失）。
	ClampSidebarScroll();
	if (g.hwnd) InvalidateAll();
}

// ---------------------------------------------------------------------------
//  标签分组（第 166 条）
// ---------------------------------------------------------------------------

int CreateTabGroup(int sourceTab)
{
	if (sourceTab < 0 || sourceTab >= (int)g.tabs.size()) sourceTab = g.tab;
	TabGroup group;
	group.id = g.nextGroupId++;
	group.name = (sourceTab >= 0 && sourceTab < (int)g.tabs.size()) ? g.tabs[sourceTab].name : L"分组";
	g.tabGroups.push_back(group);
	const int index = (int)g.tabGroups.size() - 1;
	if (sourceTab >= 0 && sourceTab < (int)g.tabs.size()) g.tabs[sourceTab].group = index;
	SaveSession();
	if (g.hwnd) InvalidateAll();
	// 建完直接进组名编辑：默认名就是标签名，十有八九要改（"视频 Videos" 这类）。
	BeginTabGroupRename(index);
	return index;
}

void ToggleTabGroup(int groupIndex)
{
	if (groupIndex < 0 || groupIndex >= (int)g.tabGroups.size()) return;
	g.tabGroups[groupIndex].collapsed = !g.tabGroups[groupIndex].collapsed;
	ClampSidebarScroll();
	SaveSession();
	if (g.hwnd) InvalidateAll();
}

void CloseTabGroup(int groupIndex)
{
	if (groupIndex < 0 || groupIndex >= (int)g.tabGroups.size()) return;
	for (const Tab& tab : g.tabs)
	{
		if (tab.group != groupIndex) continue;
		// 用户定的：只提示这一句，不做二次确认、不自动关标签。
		SetStatus(L"分组下有标签，无法关闭", true);
		return;
	}
	g.tabGroups.erase(g.tabGroups.begin() + groupIndex);
	for (Tab& tab : g.tabs)
	{
		if (tab.group > groupIndex) tab.group -= 1;
		else if (tab.group == groupIndex) tab.group = -1;   // 理论上到不了：上面已经拦住
	}
	ClampSidebarScroll();
	SaveSession();
	if (g.hwnd) InvalidateAll();
}

void MoveTabToGroup(int tabIndex, int groupIndex)
{
	if (tabIndex < 0 || tabIndex >= (int)g.tabs.size()) return;
	if (groupIndex < -1 || groupIndex >= (int)g.tabGroups.size()) return;
	g.tabs[tabIndex].group = groupIndex;
	SaveSession();
	if (g.hwnd) InvalidateAll();
}

void ToggleTabExpanded(int tabIndex)
{
	if (tabIndex < 0 || tabIndex >= (int)g.tabs.size()) return;
	Tab& tab = g.tabs[tabIndex];
	// 展开/收起的是"钉住的根目录"这个节点，不是当前显示目录（第 169 条 + 第 171 条）。
	// 判据必须和侧栏行表用同一个根（sidebar.cpp addTab），否则虚拟根上会出现"点了没反应"的箭头（第 176 条）。
	std::wstring root = tab.treeRoot.empty() ? tab.path : tab.treeRoot;
	if (IsDrivesPath(root)) return;
	// 收起不清 treeRoot：根是钉住的，不是"这次展开的产物"。
	tab.treeRoot = root;
	// 空目录的 `>` 常驻但点了不动（第 178 条）：没有下一层就别把开合态翻成 `∨`。
	if (!DirExpandable(root)) return;
	ToggleDirOpen(root);
}

// 新建标签（Ctrl+T / 菜单"新建标签"）的落点：驱动器。
// 桌面是"某个人"的目录，换机器/换账户就没有意义；驱动器页和资源管理器双击"此电脑"一致。
std::wstring DefaultTabPath()
{
	return kDrivesPath;
}

void SeedTabs()
{
	g.tabs.clear();
	// 没有会话可恢复时不能留下上一次残留的组头（第 166 条）。
	g.tabGroups.clear();
	g.tab = -1;

	// 首次启动（没有会话文件）打开"驱动器"；用过之后靠会话恢复上次目录。
	Tab drives;
	drives.id = g.nextTabId++;
	drives.path = kDrivesPath;
	drives.treeRoot = kDrivesPath;
	drives.name = kDrivesLabel;
	// 驱动器页的排版由 DrivesView 自己接管，但视图值仍按进入驱动器时的约定走，
	// 免得标签/会话里存的是"列表"、下次恢复时和别处的状态不一致。
	drives.view = ViewDetails;
	g.tabs.push_back(drives);

	g.tab = 0;
	g.path = kDrivesPath;
	g.view = ViewDetails;
}

// ---------------------------------------------------------------------------
//  Session
// ---------------------------------------------------------------------------

void MoveLead(int delta)
{
	if (g.visible.empty()) return;
	int visibleIndex = VisibleAt(g.lead);
	if (visibleIndex < 0) visibleIndex = 0;
	else visibleIndex += delta;
	if (visibleIndex < 0) visibleIndex = 0;
	if (visibleIndex >= (int)g.visible.size()) visibleIndex = (int)g.visible.size() - 1;
	int entry = EntryFromVisible(visibleIndex);
	if (entry < 0) return;
	SelectSingle(entry);
	EnsureVisible(visibleIndex);
	InvalidateAll();
}
