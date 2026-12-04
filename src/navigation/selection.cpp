#include "navigation/navigation.h"
#include "ui/pane.h"
#include "core/model.h"
#include "platform/platform.h"
#include "filesystem/filesystem.h"
#include "ui/ui.h"

#include <algorithm>
#include <cwctype>

void SetStatus(const std::wstring& text, bool error)
{
	g.status = text;
	g.statusError = error;
	g.statusAt = NowMs();
	if (g.hwnd)
	{
		RECT rc = StatusRect();
		InvalidateClientRect(&rc);
	}
}

void ClearStatus()
{
	if (g.status.empty()) return;
	g.status.clear();
	g.statusError = false;
	if (g.hwnd)
	{
		RECT rc = StatusRect();
		InvalidateClientRect(&rc);
	}
}
// 复用缓冲，避免每个条目都分配一个 wstring。
static void LowerInto(const std::wstring& value, std::wstring& out)
{
	out.resize(value.size());
	for (size_t i = 0; i < value.size(); ++i) out[i] = (wchar_t)towlower(value[i]);
}

void RebuildVisible()
{
	// 换目录/改筛选/排序时横向位置该回最左；但切标签带回来的现场要留住（第 153 条）。
	if (g.restoreScrollY < 0) g.scrollX = 0;
	g.listLayoutValid = false;
	g.iconLabelRowsValid = false;
	ResetDriveTileWidth();
	g.visible.clear();
	std::wstring needle;
	LowerInto(g.filter, needle);
	std::wstring lowered;
	for (int i = 0; i < (int)g.entries.size(); ++i)
	{
		if (needle.empty())
		{
			g.visible.push_back(i);
			continue;
		}
		LowerInto(g.entries[i].name, lowered);
		if (lowered.find(needle) != std::wstring::npos) g.visible.push_back(i);
	}

	if (g.sel.size() != g.entries.size()) g.sel.assign(g.entries.size(), 0);
	std::vector<char> shown(g.entries.size(), 0);
	for (int entry : g.visible) shown[entry] = 1;
	for (size_t i = 0; i < g.sel.size(); ++i)
	{
		if (!shown[i]) g.sel[i] = 0;
	}
	if (g.lead >= 0 && (g.lead >= (int)shown.size() || !shown[g.lead])) g.lead = -1;
	if (g.anchor >= 0 && (g.anchor >= (int)shown.size() || !shown[g.anchor])) g.anchor = -1;

	auto less = [](int a, int b)
	{
		const Entry& ea = g.entries[a];
		const Entry& eb = g.entries[b];
		// 新建文件夹在命名完成前固定排在末尾，避免默认中文名跳到目录区最前。
		if (!g.newFolderPath.empty())
		{
			bool aNew = _wcsicmp(ea.path.c_str(), g.newFolderPath.c_str()) == 0;
			bool bNew = _wcsicmp(eb.path.c_str(), g.newFolderPath.c_str()) == 0;
			if (aNew != bNew) return bNew;
		}
		// 文件夹永远在前，且文件夹之间始终按名称排（与资源管理器一致）。
		if (ea.isDir != eb.isDir) return ea.isDir;

		auto byName = [](const Entry& left, const Entry& right)
		{
			int cmpName = StrCmpLogicalW(left.name.c_str(), right.name.c_str());
			if (cmpName != 0) return cmpName < 0;
			const std::wstring& la = left.display.empty() ? left.name : left.display;
			const std::wstring& lb = right.display.empty() ? right.name : right.display;
			return StrCmpLogicalW(la.c_str(), lb.c_str()) < 0;
		};

		// 文件夹永远在前（上一行已保证），但文件夹之间也要按所选列排，
		// 和资源管理器一致：点"修改日期"时文件夹也会跟着倒序。
		// 以前这里写成 `ea.isDir ||` 直接按名称，结果是文件夹多的目录里
		// 点大小/日期"完全没反应"——不是排序没生效，是没有任何可见变化。
		// 名称列也必须认 sortAscending：以前这里直接 return byName()，
		// 点"名称"只是把方向翻了，比较结果永远升序 —— 看起来就是"点了没反应"。
		if (g.sortColumn == DetailsName)
			return g.sortAscending ? byName(ea, eb) : byName(eb, ea);

		int cmp = 0;
		switch (g.sortColumn)
		{
		case DetailsSize:
			if (ea.size != eb.size) cmp = ea.size < eb.size ? -1 : 1;
			break;
		case DetailsDate:
			cmp = CompareFileTime(&ea.mtime, &eb.mtime);
			break;
		case DetailsResolution:
		{
			long long pa = (ea.imageW > 0 && ea.imageH > 0) ? (long long)ea.imageW * ea.imageH : -1;
			long long pb = (eb.imageW > 0 && eb.imageH > 0) ? (long long)eb.imageW * eb.imageH : -1;
			if (pa != pb) cmp = pa < pb ? -1 : 1;
			break;
		}
		case DetailsDuration:
			if (ea.durationSec != eb.durationSec) cmp = ea.durationSec < eb.durationSec ? -1 : 1;
			break;
		default:
			break;
		}
		if (cmp != 0) return g.sortAscending ? cmp < 0 : cmp > 0;
		// 值相同再按名称，方向跟随当前排序方向，避免倒序时同值项仍旧升序。
		return g.sortAscending ? byName(ea, eb) : byName(eb, ea);
	};
	std::sort(g.visible.begin(), g.visible.end(), less);
}

// 按目录内容判定图标视图。
// 规则：图片 + 视频合计 ≥60%，且非目录文件 ≥4 个 → 大图标（不切超大）。
// 只有"这个目录没有手动值"时才动；判定过的目录不落手动记录，内容变了下次还会重算。
void ApplyAutoMediaView()
{
	if (g.pendingAutoViewPath.empty()) return;
	if (_wcsicmp(g.pendingAutoViewPath.c_str(), g.path.c_str()) != 0) return;
	g.pendingAutoViewPath.clear();
	if (!g.autoImageView && !g.autoVideoView) return;

	int manual = ViewDetails;
	if (DirViewLoad(g.path, manual)) return;   // 手动值优先

	// 非媒体文件到这个数就不再自动切：装了 3 个以上文档/压缩包/程序的目录
	// 是工作目录，切过去只会让列表变成一片图标。
	constexpr int kAutoViewNonMediaLimit = 3;

	int images = 0;
	int videos = 0;
	int others = 0;
	for (const Entry& entry : g.entries)
	{
		if (entry.isDir) continue;
		if (IsImageFile(entry.name)) ++images;
		else if (IsVideoFile(entry.name)) ++videos;
		else ++others;
	}
	if (others >= kAutoViewNonMediaLimit) return;

	// 阈值：图像、视频各 1 个就切，两档视图（大图标 / 超大图标）共用这一条。
	// 旧规则是"文件数 ≥ 4 且媒体占 60%"，只有一整目录截图才进得去。
	const bool imageHit = g.autoImageView && images > 0;
	const bool videoHit = g.autoVideoView && videos > 0;
	int target = -1;
	if (imageHit && videoHit)
		target = images >= videos ? g.autoImageViewMode : g.autoVideoViewMode;
	else if (imageHit) target = g.autoImageViewMode;
	else if (videoHit) target = g.autoVideoViewMode;
	if (target < 0) return;
	if (g.view == target) return;

	g.view = target;
	if (Tab* tab = CurrentTab()) tab->view = g.view;
	// 切标签带回来的滚动现场优先：图片目录每次进来都会自动切视图，
	// 这里顺手把 scrollY 清零的话，滚到 250.jpg 切走再切回又回到顶部（第 152 条）。
	if (g.restoreScrollY < 0)
	{
		g.scrollY = 0;
		g.scrollX = 0;
	}
	g.listLayoutValid = false;
	g.iconLabelRowsValid = false;
	ResetDriveTileWidth();
	ClampScroll();
	RequestVisibleThumbs();
	if (g.hwnd) InvalidateAll();
}

static void ResetSearchView()
{
	g.entries = g.directoryEntries;
	g.searchResults = false;
	g.sel.assign(g.entries.size(), 0);
	g.visible.clear();
	g.lead = -1;
	g.anchor = -1;
	g.hoverItem = -1;
	g.dropItem = -1;
	g.marqueeActive = false;
	g.marqueeRect = RECT{};
	g.marqueeBase.clear();
	g.scrollY = 0;
	g.scrollX = 0;
	g.listLayoutValid = false;
	RebuildVisible();
	ClampScroll();
	RequestVisibleThumbs();
	if (g.hwnd) InvalidateAll();
}

void ScheduleSearch()
{
	if (!g.hwnd) return;
	PushSearchHistoryState();
	g.searchGeneration += 1;
	// 改了词/清空了词，旧搜索立刻作废：不必再白跑完那棵树。
	SetLiveSearchGeneration(g.searchGeneration);

	if (g.filter.empty())
	{
		KillTimer(g.hwnd, kTimerSearch);
		ResetSearchView();
		return;
	}

	ResetSearchView();
	SetTimer(g.hwnd, kTimerSearch, 250, nullptr);
}

// 搜索结果只在内存里记几份：Explorer++ 的搜索对话框与 Notepad++ 的查找都只把
// "输入过的词"写进配置，**从不把结果落盘**（第 80 条记录的查证）。所以这里不碰
// 磁盘；目录内容一变（非导航的 Refresh）就整批丢掉，宁可从头再搜一次。
// 目的只有一个：同一个词连续按两下、或离开又回到同一目录时，不必等递归遍历。
struct SearchMemoEntry
{
	std::wstring key;
	std::vector<Entry> entries;
};
std::vector<SearchMemoEntry> gSearchMemo;
constexpr size_t kSearchMemoLimit = 8;

std::wstring SearchMemoKey(const std::wstring& path, const std::wstring& query)
{
	std::wstring key;
	LowerInto(path, key);
	key.push_back(L'\n');
	std::wstring lowered;
	LowerInto(query, lowered);
	key += lowered;
	return key;
}

void ForgetSearchMemo()
{
	gSearchMemo.clear();
}

static void RememberSearchResult(const std::wstring& path, const std::wstring& query,
	const std::vector<Entry>& entries)
{
	if (path.empty() || query.empty()) return;
	std::wstring key = SearchMemoKey(path, query);
	for (SearchMemoEntry& memo : gSearchMemo)
	{
		if (memo.key == key)
		{
			memo.entries = entries;
			return;
		}
	}
	if (gSearchMemo.size() >= kSearchMemoLimit) gSearchMemo.erase(gSearchMemo.begin());
	gSearchMemo.push_back(SearchMemoEntry{ key, entries });
}

static bool RecallSearchResult(const std::wstring& path, const std::wstring& query,
	std::vector<Entry>& entries)
{
	std::wstring key = SearchMemoKey(path, query);
	for (const SearchMemoEntry& memo : gSearchMemo)
	{
		if (memo.key == key)
		{
			entries = memo.entries;
			return true;
		}
	}
	return false;
}

// 切标签留下的现场落到列表上：多选、焦点、锚点按路径重新找；滚动位置直接还原。
// 返回 true 表示这次真的还原了滚动位置（调用方据此决定别再自动滚到选中项）。
bool ApplyPendingTabRestore()
{
	const bool wantScroll = g.restoreScrollY >= 0 && !g.pasteSelectArmed;
	const bool wantSel = !g.restoreSel.empty() || !g.restoreLead.empty();
	if (!wantSel && !wantScroll)
	{
		g.restoreSel.clear();
		g.restoreLead.clear();
		g.restoreAnchor.clear();
		g.restoreScrollY = -1;
		return false;
	}

	bool restoredScroll = false;
	if (wantSel)
	{
		g.sel.assign(g.entries.size(), 0);
		g.lead = -1;
		g.anchor = -1;
		for (const std::wstring& path : g.restoreSel)
		{
			for (int i = 0; i < (int)g.entries.size(); ++i)
			{
				if (_wcsicmp(g.entries[i].path.c_str(), path.c_str()) != 0) continue;
				g.sel[i] = 1;
				break;
			}
		}
		for (int i = 0; i < (int)g.entries.size() && !g.restoreLead.empty(); ++i)
		{
			if (_wcsicmp(g.entries[i].path.c_str(), g.restoreLead.c_str()) != 0) continue;
			g.lead = i;
			break;
		}
		for (int i = 0; i < (int)g.entries.size() && !g.restoreAnchor.empty(); ++i)
		{
			if (_wcsicmp(g.entries[i].path.c_str(), g.restoreAnchor.c_str()) != 0) continue;
			g.anchor = i;
			break;
		}
		if (g.anchor < 0) g.anchor = g.lead;
	}
	if (wantScroll)
	{
		g.scrollY = g.restoreScrollY;
		g.scrollX = g.restoreScrollX;
		restoredScroll = true;
	}

	g.restoreSel.clear();
	g.restoreLead.clear();
	g.restoreAnchor.clear();
	// 滚动位置不在这里作废：调用点后面还会自动判定视图（ApplyAutoMediaView），
	// 那一手要能看见"这次是切标签带回来的现场"从而不清零（第 153 条）。
	// 真正作废的时机是 NavigateTo（换目录）和用户自己滚动。
	return restoredScroll;
}

void ApplySearchEntries(std::vector<Entry>&& entries)
{
	// 结果集重算不该把已经选中的项弄丢：先按路径记下来，落地后再选回去。
	// （切标签的现场在下面 ApplyPendingTabRestore 里盖过这一层，优先级更高。）
	std::vector<std::wstring> keepSelected;
	std::wstring keepLead;
	for (int i = 0; i < (int)g.entries.size(); ++i)
	{
		if (i == g.lead) keepLead = g.entries[i].path;
		if (i < (int)g.sel.size() && g.sel[i]) keepSelected.push_back(g.entries[i].path);
	}
	// 结果落进内存备忘（下次同一个词直接用），然后才搬给视图。
	RememberSearchResult(g.path, g.filter, entries);
	g.entries = std::move(entries);
	g.searchResults = true;
	ResolveEntryIcons(g.entries);
	g.sel.assign(g.entries.size(), 0);
	g.visible.clear();
	g.lead = -1;
	g.anchor = -1;
	g.hoverItem = -1;
	g.dropItem = -1;
	g.marqueeActive = false;
	g.marqueeRect = RECT{};
	g.marqueeBase.clear();
	g.scrollY = 0;
	g.scrollX = 0;
	for (const std::wstring& path : keepSelected)
	{
		for (int i = 0; i < (int)g.entries.size(); ++i)
		{
			if (_wcsicmp(g.entries[i].path.c_str(), path.c_str()) != 0) continue;
			g.sel[i] = 1;
			if (g.lead < 0) g.lead = i;
			break;
		}
	}
	if (g.lead < 0 && !keepLead.empty())
	{
		for (int i = 0; i < (int)g.entries.size(); ++i)
		{
			if (_wcsicmp(g.entries[i].path.c_str(), keepLead.c_str()) != 0) continue;
			g.lead = i;
			break;
		}
	}
	if (g.lead >= 0) g.anchor = g.lead;
	RebuildVisible();
	ClampScroll();
	// 切标签进来的搜索视图：把当时选中的那几项还回去。
	if (ApplyPendingTabRestore())
	{
		g.listLayoutValid = false;
		ClampScroll();
	}
	RequestVisibleThumbs();
	if (g.hwnd) InvalidateAll();
}

void RunScheduledSearch()
{
	if (!g.hwnd) return;
	KillTimer(g.hwnd, kTimerSearch);
	if (g.filter.empty() || g.path.empty()) return;
	// 先贴内存里上次同一目录、同一搜索词的结果：大目录的递归搜索要几秒，
	// 有备忘就先把结果摆出来，再让后台按本次内容覆盖。
	std::vector<Entry> cached;
	if (RecallSearchResult(g.path, g.filter, cached) && !cached.empty())
		ApplySearchEntries(std::move(cached));
	RequestSearch(g.path, g.filter, g.searchGeneration);
}

int EntryFromVisible(int visibleIndex)
{
	if (visibleIndex < 0 || visibleIndex >= (int)g.visible.size()) return -1;
	return g.visible[visibleIndex];
}

int VisibleAt(int entryIndex)
{
	for (int i = 0; i < (int)g.visible.size(); ++i)
		if (g.visible[i] == entryIndex) return i;
	return -1;
}

bool IsSelected(int entryIndex)
{
	return entryIndex >= 0 && entryIndex < (int)g.sel.size() && g.sel[entryIndex] != 0;
}

void SelectSingle(int entryIndex)
{
	g.sel.assign(g.entries.size(), 0);
	if (entryIndex >= 0 && entryIndex < (int)g.entries.size())
	{
		g.sel[entryIndex] = 1;
		g.lead = entryIndex;
		g.anchor = entryIndex;
	}
}

void ToggleSelect(int entryIndex)
{
	if (entryIndex < 0 || entryIndex >= (int)g.entries.size()) return;
	if (g.sel.size() != g.entries.size()) g.sel.assign(g.entries.size(), 0);
	g.sel[entryIndex] = g.sel[entryIndex] ? 0 : 1;
	g.lead = entryIndex;
	g.anchor = entryIndex;
}

void SelectRange(int entryIndex)
{
	if (entryIndex < 0 || entryIndex >= (int)g.entries.size()) return;
	if (g.anchor < 0) g.anchor = entryIndex;
	int from = VisibleAt(g.anchor);
	int to = VisibleAt(entryIndex);
	if (from < 0) from = to;
	if (to < 0) return;
	if (from > to) std::swap(from, to);
	g.sel.assign(g.entries.size(), 0);
	for (int i = from; i <= to; ++i)
	{
		int entry = EntryFromVisible(i);
		if (entry >= 0) g.sel[entry] = 1;
	}
	g.lead = entryIndex;
}

void SelectAll()
{
	g.sel.assign(g.entries.size(), 0);
	for (int i = 0; i < (int)g.visible.size(); ++i) g.sel[g.visible[i]] = 1;
	g.lead = g.visible.empty() ? -1 : g.visible.front();
	g.anchor = g.lead;
}

void ClearSelection()
{
	g.sel.assign(g.entries.size(), 0);
	g.lead = -1;
	g.anchor = -1;
}

int SelectedCount()
{
	int count = 0;
	for (char flag : g.sel) if (flag) ++count;
	return count;
}

uint64_t SelectedBytes()
{
	uint64_t total = 0;
	for (int i = 0; i < (int)g.entries.size() && i < (int)g.sel.size(); ++i)
	{
		if (g.sel[i] && !g.entries[i].isDir) total += g.entries[i].size;
	}
	return total;
}

