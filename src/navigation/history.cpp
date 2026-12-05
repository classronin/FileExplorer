#include "navigation/navigation.h"
#include "ui/pane.h"
#include "core/model.h"
#include "platform/platform.h"
#include "filesystem/filesystem.h"
#include "ui/ui.h"

#include <algorithm>
#include <cwctype>

// 两条记录是不是同一个目录。栈里的字符串可能是旧版本 session.ini 留下的 8.3 短名，
// 也可能带尾斜杠、\\?\ 前缀或不同大小写。只按字符串比会把它当成"能退的目标"，
// 点下去其实还在同一个目录里 —— 就是"退回要点两次"里最难抓的那类。
// NormalizeDir 会把短名展开成长名；目录暂时不可达就退回字符串比较。
static bool SameDir(const std::wstring& a, const std::wstring& b)
{
	if (a.empty() || b.empty()) return false;
	if (_wcsicmp(a.c_str(), b.c_str()) == 0) return true;
	if (IsDrivesPath(a) || IsDrivesPath(b)) return false;
	// 两边都要归一化：只归一化一边时，"b 带尾斜杠 / b 是 E: 这种写法"会被判成
	// 两个地方，点下去画面没变化，看着就像白点一次。
	std::wstring normA = NormalizeDir(a);
	std::wstring normB = NormalizeDir(b);
	if (!normA.empty() && _wcsicmp(normA.c_str(), b.c_str()) == 0) return true;
	if (!normB.empty() && _wcsicmp(a.c_str(), normB.c_str()) == 0) return true;
	if (normA.empty() || normB.empty()) return false;
	return _wcsicmp(normA.c_str(), normB.c_str()) == 0;
}

// 这个历史条目是不是真的没了。父目录都摸不到（离线网络盘、权限不足）时一律不判死，
// 宁可在点击时停住，也不要把还能用的历史删掉。
static bool DefinitelyGone(const std::wstring& path)
{
	if (path.empty()) return false;
	if (IsDrivesPath(path)) return false;
	if (IsDirectory(path)) return false;
	std::wstring parent = ParentOf(path);
	if (parent.empty() || _wcsicmp(parent.c_str(), path.c_str()) == 0) return false;
	return IsDirectory(parent);
}

// 两条历史记录是不是同一个"位置"：目录相同，且搜索词相同。
// 搜索词也算位置的一部分——"A 里搜 abc"和"A 本身"是两处不同的地方（同资源管理器）。
static bool SameState(const HistoryEntry& a, const HistoryEntry& b)
{
	if (_wcsicmp(a.filter.c_str(), b.filter.c_str()) != 0) return false;
	return SameDir(a.path, b.path);
}

static HistoryEntry CurrentState()
{
	HistoryEntry state;
	state.path = g.path;
	state.filter = g.filter;
	// 记下列表里的"当前项"，回来时重新选上（资源管理器后退也是这样）。
	if (g.lead >= 0 && g.lead < (int)g.entries.size()) state.select = g.entries[g.lead].path;
	state.scrollY = g.scrollY;
	state.scrollX = g.scrollX;
	return state;
}

// 只往返回栈压一条，不动前进栈（前进/后退时用：跨栈搬运不能把对向历史清掉）。
static void PushBackNoClear(const HistoryEntry& entry)
{
	Tab* tab = CurrentTab();
	if (!tab) return;
	if (tab->back.empty() || !SameState(tab->back.back(), entry))
	{
		tab->back.push_back(entry);
		if (tab->back.size() > 64) tab->back.erase(tab->back.begin());
	}
}

// 入栈：与栈顶相同的位置不重复压；新走一步就清掉前进栈。
void PushHistoryBack(const HistoryEntry& entry)
{
	PushBackNoClear(entry);
	if (Tab* tab = CurrentTab()) tab->forward.clear();
}

static void PushHistoryForward(const HistoryEntry& entry)
{
	Tab* tab = CurrentTab();
	if (!tab) return;
	if (tab->forward.empty() || !SameState(tab->forward.back(), entry))
	{
		tab->forward.push_back(entry);
		if (tab->forward.size() > 64) tab->forward.erase(tab->forward.begin());
	}
}

void Refresh(bool fromNavigation, bool preserveScroll, bool keepEntries, const DirIdentity* identity)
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
	// 只有导航进来才需要快照；此时才去拿身份（句柄不能白开）。
	bool snapshotHit = false;
	if (fromNavigation && !drives)
		snapshotHit = DirCacheLoad(g.path, identity ? *identity : QueryDirIdentity(g.path), snapshot);
	if (snapshotHit)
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

// 离开一个目录之前，把它的滚动位置与选中项按目录名记下来（第 169 条）。
// 只记"屏幕上确实是这个目录"的那一份：扫描还没回来时不记，否则等于把上一次的现场抹掉。
static void SaveDirSnapshot(const std::wstring& path)
{
	if (path.empty()) return;
	if (_wcsicmp(g.path.c_str(), path.c_str()) != 0) return;
	if (g.scanning && g.entries.empty()) return;

	DirSnapshot snap;
	snap.path = path;
	snap.scrollY = g.scrollY;
	snap.scrollX = g.scrollX;
	for (int i = 0; i < (int)g.entries.size(); ++i)
	{
		if (i == g.lead) snap.lead = g.entries[i].path;
		if (i < (int)g.sel.size() && g.sel[i]) snap.selected.push_back(g.entries[i].path);
	}
	for (DirSnapshot& item : g.dirSnapshots)
	{
		if (_wcsicmp(item.path.c_str(), snap.path.c_str()) != 0) continue;
		item = snap;
		return;
	}
	g.dirSnapshots.push_back(snap);
	if (g.dirSnapshots.size() > 256) g.dirSnapshots.erase(g.dirSnapshots.begin());
}

static const DirSnapshot* FindDirSnapshot(const std::wstring& path)
{
	for (const DirSnapshot& item : g.dirSnapshots)
	{
		if (_wcsicmp(item.path.c_str(), path.c_str()) == 0) return &item;
	}
	return nullptr;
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
	// 这一处要离开了：先把它自己的现场记到它名下，之后再回来就照原样摆回去。
	if (!same) SaveDirSnapshot(previous);
	bool selectChild = !same && !previous.empty() &&
		_wcsicmp(ParentOf(previous).c_str(), full.c_str()) == 0;
	if (record && !same && !g.path.empty())
	{
		// 记的是"离开时那一处位置"，搜索词一起记：搜索里点进某个结果目录，
		// 后退要回到这次搜索，而不是回到干净的目录（与资源管理器一致）。
		PushHistoryBack(CurrentState());
	}

	// 不再"离开就保存当前视图"。那样每个目录都会被写成一条记录，
	// 之后全被当成"用户手动值"，按内容自动判定就永远轮不到。
	// 现在只有用户真的在某个目录里手动换过视图（RunCommand）才落记录。
	g.pendingAutoViewPath.clear();

	g.path = full;
	bool drives = IsDrivesPath(full);
	// 一次导航只取一次目录身份：视图表与目录快照共用，别各开一个句柄。
	const DirIdentity identity = drives ? DirIdentity() : QueryDirIdentity(full);
	int storedView = ViewDetails;
	bool hadStoredView = !drives && DirViewLoad(full, identity, storedView);
	// 优先级：手动值 > 按内容自动判定（扫描结果回来时做）> 用户的基础视图。
	// 驱动器视图不受"查看"影响：内部固定走垂直单列布局（绘制由 DrivesView 接管），
	// 离开时 NavigateTo 会按目标目录重新算视图，不会把这里的选择带出去。
	if (drives) g.view = ViewDetails;
	else g.view = hadStoredView ? storedView : g.viewDefault;
	if (!hadStoredView && !drives) g.pendingAutoViewPath = full;
	if (Tab* tab = CurrentTab())
	{
		tab->path = full;
		// 树根是标签出生时钉住的那一层，导航**永不改动**（第 169/174 条，第 179 条改回）：
		// 它只描述侧栏那棵树从哪儿展开，点进子目录不会把树挪走，侧栏那一支始终在原处。
		// 根为空（老会话、没有根的入口）时补一次，但补的是**进这一层之前树显示的那一层**（`previous`），
		// 不是新路径：拿新路径当根，第一次点子目录就把根钉死在子目录上（第 175 条踩过这个坑）。
		if (tab->treeRoot.empty())
			tab->treeRoot = previous.empty() ? (drives ? std::wstring(kDrivesPath) : full) : previous;
		// 根是虚拟"计算机"页时，一旦进到真实目录，根就换成这一层（第 176 条）：
		// 虚拟根没有子目录可展开，留着只会让这一行既没有箭头、下面也永远是空的。
		else if (IsDrivesPath(tab->treeRoot) && !drives)
			tab->treeRoot = full;
		// 视图走出了这棵树（上移到根的上一级、跳到别的分支）：根跟过去（第 181 条）。
		// 不跟的话，标签那个 `>` 指着的是一个和当前视图无关的目录，点下去像死按钮。
		else if (!drives && !IsDrivesPath(tab->treeRoot) && !PathIsUnder(tab->treeRoot, full))
			tab->treeRoot = full;
		// 标签名永远来自当前视图路径（第 173 条）：`Tab::name = LeafLabel(Tab::path)`。
		// 不再有"名字停在某一层"的状态，也就不存在退回后名字不刷新：名字和路径是同一次赋值的两个视图。
		tab->name = drives ? std::wstring(kDrivesLabel) : LeafLabel(full);
		// 重新生根以后，旧根下面的节点可能没人引用了：顺手清掉（第 171 条）。
		PruneDirNodes();
		tab->view = g.view;
		// 进了新目录，这个标签的搜索就作废了；不清的话切走再切回来会把旧词套到新目录上。
		tab->filter.clear();
		// 现场同理：旧目录的选中项/滚动位置套到新目录上只会乱选（第 149 条）。
		tab->selectedPaths.clear();
		tab->leadPath.clear();
		tab->anchorPath.clear();
		tab->scrollY = 0;
		tab->scrollX = 0;
	}
	g.filter.clear();
	g.filterCaret = 0;
	g.historyFilter.clear();
	// 换了目录，上一次粘贴留下的"待选中"标记不能再算数。
	g.pasteSelectArmed = false;
	g.pasteSelectPaths.clear();
	g.address = drives ? std::wstring(kDrivesLabel) : full;
	g.addressCaret = (int)g.address.size();
	g.scrollY = 0;
	g.scrollX = 0;
	// 上一次导航留下的"待还原现场"只对那一次有效，别串到这一次来（第 150 条）。
	g.restoreSel.clear();
	g.restoreLead.clear();
	g.restoreAnchor.clear();
	g.restoreScrollY = -1;
	g.restoreScrollX = 0;
	// 这个目录以前留下过现场就照原样摆回去（第 169 条）：滚动位置、选中项、焦点项。
	// 没有记录时保持上面这些"归零"的值，等于从顶部、不选中开始。
	if (const DirSnapshot* snap = FindDirSnapshot(full))
	{
		g.restoreSel = snap->selected;
		g.restoreLead = snap->lead;
		g.restoreScrollY = snap->scrollY;
		g.restoreScrollX = snap->scrollX;
	}
	g.status.clear();
	// 窗口标题固定（kAppTitle），导航时不再 SetWindowText：那一下会让系统重画
	// 标题栏和任务栏按钮文字，纯属白费 CPU；路径由地址栏负责显示。
	g.selectAfterScan = selectChild ? previous : std::wstring();
	Refresh(true, false, false, &identity);
	SaveSession();
	return true;
}

// 从栈顶往下找第一条"能真的跳过去"的记录：
//  - 与当前位置相同（同一目录的另一种写法 + 同一搜索词）→ 删掉，继续往前；
//  - 已经确实不存在的目录 → 删掉，继续往前；
//  - 暂时进不去的（离线盘、权限）→ 保留，作为目标返回，由调用方报"暂时进不去"。
// 返回 false 表示这一次点击没有任何可跳转的目标。
static bool PickHistoryTarget(std::vector<HistoryEntry>& stack, HistoryEntry& target)
{
	const HistoryEntry here = CurrentState();
	for (;;)
	{
		while (!stack.empty() && SameState(stack.back(), here))
			stack.pop_back();
		if (stack.empty()) return false;

		target = stack.back();
		if (!DefinitelyGone(target.path)) return true;

		// 目录真没了：这一条永久作废，别留着每次点击都白查一遍。
		stack.pop_back();
		target = HistoryEntry();
	}
}

// 跳到一条历史记录：目录、搜索词、当时选中的那项一起恢复，
// 与资源管理器"后退回到那次搜索、并把当初那项重新选上"一致。
static bool ApplyHistoryState(const HistoryEntry& entry)
{
	if (!NavigateTo(entry.path, false)) return false;
	// 选址要等结果回来才找得到，交给扫描完成那一轮（NavigateTo 刚清过它，
	// 这里补上；搜索恢复的情况下同样有效）。
	if (!entry.select.empty()) g.selectAfterScan = entry.select;
	// 视口回到当时滚到的位置：否则退回去只是"同一个目录"，刚才看的那一段还得重找。
	if (entry.scrollY > 0 || entry.scrollX > 0)
	{
		g.restoreScrollY = entry.scrollY;
		g.restoreScrollX = entry.scrollX;
	}
	if (entry.filter.empty() || IsDrivesPath(entry.path)) return true;

	// 搜索词不是白恢复的：先按内存备忘立刻贴结果，再让后台按当前内容重算。
	g.filter = entry.filter;
	g.filterCaret = (int)g.filter.size();
	g.filterAnchor = g.filterCaret;
	g.historyFilter = g.filter;
	ScheduleSearch();
	RunScheduledSearch();
	if (g.hwnd) InvalidateAll();
	return true;
}

// 栈里与"当前位置"等价的记录全部摘掉。跳转成功后正反两个栈都要清一遍：
// 留着它们只会让下一次点击落在"其实还在这儿"的条目上，看起来就是要按两下。
static void PruneSameState(std::vector<HistoryEntry>& stack)
{
	const HistoryEntry here = CurrentState();
	stack.erase(std::remove_if(stack.begin(), stack.end(),
		[&](const HistoryEntry& entry) { return SameState(entry, here); }), stack.end());
}

bool NextHistoryTarget(const std::vector<HistoryEntry>& stack, HistoryEntry& out)
{
	const HistoryEntry here = CurrentState();
	for (size_t i = stack.size(); i > 0; --i)
	{
		const HistoryEntry& entry = stack[i - 1];
		if (SameState(entry, here)) continue;
		out = entry;
		return true;
	}
	return false;
}

// 绘制按钮用：栈里是否真有一条"跳过去会换一处地方"的记录。
// 只要全是与当前等价的记录，按钮就画成灰的 —— 亮着却点不动比点两次更难受。
bool HasHistoryTarget(const std::vector<HistoryEntry>& stack)
{
	HistoryEntry target;
	return NextHistoryTarget(stack, target);
}

// 一次点击必须有一次可见变化。这里把"死记录""与当前位置等价的记录"一路跳过去，
// 跳过去之后还停在同一处（写法不同、只差搜索词大小写）也算空点，继续往栈里找。
// 返回 false 表示这一下确实没有可去的地方，调用方不要动另一侧的栈。
static bool WalkHistory(std::vector<HistoryEntry>& stack, const HistoryEntry& from)
{
	for (int guard = 0; guard < 64; ++guard)
	{
		HistoryEntry target;
		if (!PickHistoryTarget(stack, target)) return false;
		if (!ApplyHistoryState(target))
		{
			// 不是"没了"，是暂时进不去（离线盘、权限）：历史保留，但要说明为什么没动。
			SetStatus(L"暂时进不去：" + target.path, true);
			return false;
		}
		stack.pop_back();
		if (SameState(CurrentState(), from)) continue;
		return true;
	}
	return false;
}

void GoBack()
{
	if (PathLocked()) return;
	Tab* tab = CurrentTab();
	if (!tab) return;
	// 一次点击必须有一次可见跳转：上面那些"与当前位置相同"和"已经删掉的目录"
	// 都在 PickHistoryTarget 里被跳过，不再让用户点第二次。
	const HistoryEntry from = CurrentState();
	if (!WalkHistory(tab->back, from)) return;
	PushHistoryForward(from);
	PruneSameState(tab->forward);
	PruneSameState(tab->back);
	// 回执：状态栏写清这一下退到了哪一站。一次点击有没有生效，看这一行就够，
	// 不必再靠"再点一下试试"来判断。
	SetStatus(std::wstring(L"后退 → ") +
		(IsDrivesPath(g.path) ? std::wstring(kDrivesLabel) : LeafLabel(g.path)));
	SaveSessionAsync();
}

void GoForward()
{
	if (PathLocked()) return;
	Tab* tab = CurrentTab();
	if (!tab) return;
	const HistoryEntry from = CurrentState();
	if (!WalkHistory(tab->forward, from)) return;
	PushBackNoClear(from);
	PruneSameState(tab->back);
	PruneSameState(tab->forward);
	SetStatus(std::wstring(L"前进 → ") +
		(IsDrivesPath(g.path) ? std::wstring(kDrivesLabel) : LeafLabel(g.path)));
	SaveSessionAsync();
}

void GoUp()
{
	if (PathLocked()) return;
	if (g.path.empty()) return;
	std::wstring parent = ParentOf(g.path);
	if (parent.empty() || _wcsicmp(parent.c_str(), g.path.c_str()) == 0) return;
	NavigateTo(parent, true);
}

// 搜索的开始与结束各算一次位置变化。资源管理器里搜索本身是一处"地点"：
// 从目录进搜索、从搜索退回目录，两次都能用后退/前进走。这里只在
// "有没有搜索词"发生变化时压一条，不会每敲一个字就多一条。
void PushSearchHistoryState()
{
	if (g.path.empty()) return;
	const bool wasSearching = !g.historyFilter.empty();
	const bool nowSearching = !g.filter.empty();
	if (wasSearching == nowSearching) return;

	HistoryEntry previous;
	previous.path = g.path;
	previous.filter = g.historyFilter;
	PushHistoryBack(previous);
	g.historyFilter = g.filter;
}

// 死历史清理：进程内只做一次，时机是第一次后台扫描把结果交回来的那一刻。
// 不放在启动瞬间，是因为那时逐个 GetFileAttributes 会把首帧拖慢；扫描回来时进程已跑热，
// 而且待清理的条目就几十个，代价可以忽略。
void PruneDeadHistoryOnce()
{
	static bool done = false;
	if (done) return;
	done = true;

	bool changed = false;
	auto sweep = [&](std::vector<HistoryEntry>& stack)
	{
		for (size_t i = stack.size(); i > 0; --i)
		{
			// 判死用 DefinitelyGone：父目录都摸不到的（离线盘、权限）不算死，留着。
			if (DefinitelyGone(stack[i - 1].path))
			{
				stack.erase(stack.begin() + (i - 1));
				changed = true;
			}
		}
	};
	for (Tab& tab : g.tabs)
	{
		sweep(tab.back);
		sweep(tab.forward);
	}
	if (changed) SaveSessionAsync();
}

