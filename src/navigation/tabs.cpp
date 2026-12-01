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
	NavigateTo(target, false, true);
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
	// 走之前先把当前搜索词留在原标签上；不这么做，切标签就等于把搜索扔了。
	// 注意只能在 g.tab 还没变的时候保存，CloseTab 那类已经改过下标的不许走这里。
	if (Tab* old = CurrentTab()) old->filter = g.filter;
	ActivateTab(index);
}

void AddTab(const std::wstring& path, bool select)
{
	std::wstring full = NormalizeDir(path);
	if (full.empty())
	{
		SetStatus(L"不能添加该目录：" + Trim(path), true);
		return;
	}
	Tab tab;
	tab.path = full;
	tab.name = LeafLabel(full);
	tab.view = g.view;
	g.tabs.push_back(tab);
	if (select || g.tab < 0)
	{
		SwitchTab((int)g.tabs.size() - 1);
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
	if (g.tab > index) g.tab -= 1;
	else if (g.tab == index) g.tab = std::min(index, (int)g.tabs.size() - 1);
	if (g.tab < 0) g.tab = 0;
	// 已经改过下标：这里不能走 SwitchTab（它会把屏幕上这份搜索词写进要激活的标签）。
	ActivateTab(g.tab);
	SaveSession();
}

static void KnownFolder(int csidl, std::wstring& out)
{
	wchar_t buffer[MAX_PATH] = {};
	if (SUCCEEDED(SHGetFolderPathW(nullptr, csidl, nullptr, SHGFP_TYPE_CURRENT, buffer)) && buffer[0])
		out = buffer;
}

std::wstring DefaultTabPath()
{
	std::wstring desktop;
	KnownFolder(CSIDL_DESKTOPDIRECTORY, desktop);
	if (!desktop.empty() && IsDirectory(desktop)) return desktop;

	std::wstring profile;
	KnownFolder(CSIDL_PROFILE, profile);
	if (!profile.empty())
	{
		std::wstring candidate = profile;
		if (candidate.back() != L'\\') candidate.push_back(L'\\');
		candidate += L"Desktop";
		if (IsDirectory(candidate)) return candidate;
	}
	return L"C:\\Users\\Administrator\\Desktop";
}

void SeedTabs()
{
	g.tabs.clear();
	g.tab = -1;

	// 首次启动（没有会话文件）打开"驱动器"；用过之后靠会话恢复上次目录。
	Tab drives;
	drives.path = kDrivesPath;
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
