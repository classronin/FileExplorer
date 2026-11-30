#include "navigation/navigation.h"
#include "ui/pane.h"
#include "core/model.h"
#include "platform/platform.h"
#include "filesystem/filesystem.h"
#include "ui/ui.h"

#include <algorithm>
#include <cwctype>

void Refresh(bool fromNavigation, bool preserveScroll, bool keepEntries)
{
	if (g.path.empty()) return;
	const bool drives = IsDrivesPath(g.path);
	// 目录内容变了，正在显示的悬停提示对应的条目可能已经不存在。
	CloseHoverTip();
	if (!drives) WatchDirectory(g.path);
	g.newFolderPath.clear();
	if (!fromNavigation)
	{
		if (!keepEntries) g.selectAfterScan.clear();
		if (!drives) DirCacheInvalidate(g.path);
		// 目录内容可能变了，内存里那份"上次搜索结果"不能再当答案用。
		ForgetSearchMemo();
	}

	g.generation += 1;
	g.searchGeneration += 1;
	// 导航/刷新会把搜索态整个作废，正在跑的递归搜索必须同步停下：
	// 否则扫描要排在它后面，返回目录时列表长时间空白。
	SetLiveSearchGeneration(g.searchGeneration);
	// 目录内容一旦重新加载，列表就不再是搜索结果，行样式回到单行。
	g.searchResults = false;
	if (g.hwnd) KillTimer(g.hwnd, kTimerSearch);
	if (!keepEntries) g.scanning = true;
	if (!keepEntries)
	{
		g.hoverItem = -1;
		g.dropItem = -1;
		g.dropTab = -1;
		g.marqueeActive = false;
		g.marqueeRect = RECT{};
		g.marqueeBase.clear();
	}
	if (!preserveScroll)
	{
		g.scrollY = 0;
		g.scrollX = 0;
	}
	if (!keepEntries)
	{
		g.listLayoutValid = false;
		g.iconLabelRowsValid = false;
	}

	std::vector<Entry> snapshot;
	if (fromNavigation && !drives && DirCacheLoad(g.path, snapshot))
	{
		// 先贴持久化目录快照，后台扫描只做校验；不释放图标列表和缩略图，
		// 避免返回/重进目录时出现先清空再重建的空窗。
		g.directoryEntries = std::move(snapshot);
		ResolveEntryIcons(g.directoryEntries);
		g.entries = g.directoryEntries;
		g.sel.assign(g.entries.size(), 0);
		g.visible.clear();
		g.lead = -1;
		g.anchor = -1;
		if (!g.selectAfterScan.empty())
		{
			bool found = false;
			for (int i = 0; i < (int)g.entries.size(); ++i)
			{
				if (_wcsicmp(g.entries[i].path.c_str(), g.selectAfterScan.c_str()) == 0)
				{
					g.sel[i] = 1;
					g.lead = i;
					g.anchor = i;
					found = true;
					break;
				}
			}
			// 快照里没有目标时保留给后台扫描，扫描完成后再选中。
			if (found) g.selectAfterScan.clear();
		}
		RebuildVisible();
		ClampScroll();
		if (g.lead >= 0)
		{
			int visibleIndex = VisibleAt(g.lead);
			if (visibleIndex >= 0) EnsureVisible(visibleIndex);
		}
		RequestVisibleThumbs();
		RequestScan(g.path, g.generation);
		if (g.hwnd) InvalidateAll();
		return;
	}

	if (!keepEntries)
	{
		ReleaseIconLists();
		g.entries.clear();
		g.directoryEntries.clear();
		g.sel.clear();
		g.visible.clear();
		g.lead = -1;
		g.anchor = -1;
		ClearThumbs();
	}
	RequestScan(g.path, g.generation);
	// 保留条目的刷新不先重绘旧视图；扫描完成后只在确有变化时补丁，
	// 与资源管理器一样，F5 无变化时界面完全不动。
	if (g.hwnd && !keepEntries) InvalidateAll();
}

void RefreshIcons()
{
	ReleaseIconLists();
	ResolveEntryIcons(g.entries);
	if (g.hwnd) InvalidateAll();
}

bool PathLocked()
{
	Tab* tab = CurrentTab();
	return tab && tab->lockPath;
}

bool NavigateTo(const std::wstring& path, bool record, bool force)
{
	// 地址栏里显示的是"驱动器"，面包屑/手敲回来都按虚拟目录处理。
	std::wstring input = path == kDrivesLabel ? std::wstring(kDrivesPath) : path;
	std::wstring full = IsDrivesPath(input) ? std::wstring(kDrivesPath) : NormalizeDir(input);
	if (full.empty())
	{
		SetStatus(L"找不到该位置：" + Trim(path), true);
		return false;
	}
	if (!force && PathLocked() && _wcsicmp(full.c_str(), g.path.c_str()) != 0)
	{
		SetStatus(L"路径已锁定，解锁后才能切换");
		return false;
	}

	bool same = _wcsicmp(full.c_str(), g.path.c_str()) == 0;
	std::wstring previous = g.path;
	bool selectChild = !same && !previous.empty() &&
		_wcsicmp(ParentOf(previous).c_str(), full.c_str()) == 0;
	if (record && !same && !g.path.empty())
	{
		if (Tab* tab = CurrentTab())
		{
			// 同一条路径连续入栈没有意义，只会让"返回"第一次点了没反应
			// （目标就是当前目录），搜索里双击目录再返回就是这个感觉。
			if (tab->back.empty() || _wcsicmp(tab->back.back().c_str(), g.path.c_str()) != 0)
			{
				tab->back.push_back(g.path);
				if (tab->back.size() > 64) tab->back.erase(tab->back.begin());
			}
			tab->forward.clear();
		}
	}

	// 不再"离开就保存当前视图"。那样每个目录都会被写成一条记录，
	// 之后全被当成"用户手动值"，按内容自动判定就永远轮不到。
	// 现在只有用户真的在某个目录里手动换过视图（RunCommand）才落记录。
	g.pendingAutoViewPath.clear();

	g.path = full;
	bool drives = IsDrivesPath(full);
	int storedView = ViewDetails;
	bool hadStoredView = !drives && DirViewLoad(full, storedView);
	// 优先级：手动值 > 按内容自动判定（扫描结果回来时做）> 用户的基础视图。
	// 驱动器视图不受"查看"影响：内部固定走垂直单列布局（绘制由 DrivesView 接管），
	// 离开时 NavigateTo 会按目标目录重新算视图，不会把这里的选择带出去。
	if (drives) g.view = ViewDetails;
	else g.view = hadStoredView ? storedView : g.viewDefault;
	if (!hadStoredView && !drives) g.pendingAutoViewPath = full;
	if (Tab* tab = CurrentTab())
	{
		tab->path = full;
		tab->name = drives ? std::wstring(kDrivesLabel) : LeafLabel(full);
		tab->view = g.view;
	}
	g.filter.clear();
	g.filterCaret = 0;
	g.address = drives ? std::wstring(kDrivesLabel) : full;
	g.addressCaret = (int)g.address.size();
	g.scrollY = 0;
	g.scrollX = 0;
	g.status.clear();
	// 窗口标题固定（kAppTitle），导航时不再 SetWindowText：那一下会让系统重画
	// 标题栏和任务栏按钮文字，纯属白费 CPU；路径由地址栏负责显示。
	g.selectAfterScan = selectChild ? previous : std::wstring();
	Refresh(true);
	SaveSession();
	return true;
}

void GoBack()
{
	if (PathLocked()) return;
	Tab* tab = CurrentTab();
	if (!tab) return;
	// 栈里可能残留"就是当前目录"的记录（旧的重复入栈）：一次点击必须有一次可见跳转，
	// 所以先找到真正不同的那条。注意是"先看成功与否再改栈"——以前的写法先 pop 再
	// NavigateTo，目标目录已经不存在时那条记录就永久丢了，用户得再点一次才退到上一层。
	size_t index = tab->back.size();
	std::wstring target;
	for (size_t i = tab->back.size(); i > 0; --i)
	{
		if (_wcsicmp(tab->back[i - 1].c_str(), g.path.c_str()) != 0)
		{
			target = tab->back[i - 1];
			index = i - 1;
			break;
		}
	}
	if (target.empty()) return;

	std::wstring from = g.path;
	if (!NavigateTo(target, false))
	{
		// 目标已不存在：只丢掉这一条，别让后面的历史跟着一起消失。
		tab->back.erase(tab->back.begin() + index);
		return;
	}
	// 连同中间那些"等于当前目录"的重复项一起清掉，一次点击只算一次跳转。
	tab->back.erase(tab->back.begin() + index, tab->back.end());
	if (!from.empty() && (tab->forward.empty() ||
		_wcsicmp(tab->forward.back().c_str(), from.c_str()) != 0))
		tab->forward.push_back(from);
}

void GoForward()
{
	if (PathLocked()) return;
	Tab* tab = CurrentTab();
	if (!tab) return;
	size_t index = tab->forward.size();
	std::wstring target;
	for (size_t i = tab->forward.size(); i > 0; --i)
	{
		if (_wcsicmp(tab->forward[i - 1].c_str(), g.path.c_str()) != 0)
		{
			target = tab->forward[i - 1];
			index = i - 1;
			break;
		}
	}
	if (target.empty()) return;

	std::wstring from = g.path;
	if (!NavigateTo(target, false))
	{
		tab->forward.erase(tab->forward.begin() + index);
		return;
	}
	tab->forward.erase(tab->forward.begin() + index, tab->forward.end());
	if (!from.empty() && (tab->back.empty() ||
		_wcsicmp(tab->back.back().c_str(), from.c_str()) != 0))
		tab->back.push_back(from);
}

void GoUp()
{
	if (PathLocked()) return;
	if (g.path.empty()) return;
	std::wstring parent = ParentOf(g.path);
	if (parent.empty() || _wcsicmp(parent.c_str(), g.path.c_str()) == 0) return;
	NavigateTo(parent, true);
}

