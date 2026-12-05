#include "navigation/navigation.h"
#include "ui/pane.h"
#include "core/model.h"
#include "platform/platform.h"
#include "filesystem/filesystem.h"

#include <algorithm>
#include <cwctype>

static void LoadCurrentDirectoryView()
{
	int view = ViewDetails;
	// 驱动器页不受"查看"和自动判定影响：固定按进入驱动器时的约定走，
	// 排版由 DrivesView 自己接管。
	if (IsDrivesPath(g.path))
	{
		g.view = ViewDetails;
		if (Tab* tab = CurrentTab()) tab->view = ViewDetails;
		return;
	}
	if (!DirViewLoad(g.path, view))
	{
		// 没有手动记录：启动的这个目录也按内容自动判定。
		g.pendingAutoViewPath = g.path;
		return;
	}
	g.view = view;
	if (Tab* tab = CurrentTab()) tab->view = view;
}

static std::wstring BuildSessionText()
{
	std::wstring text = L"[main]\r\n";
	// 存档版本（第 181 条）：小于 2 的存档里，侧栏树的根与展开态都是历史版本写坏的，
	// 装载时整段丢弃，只保留标签本身（路径、备注、分组、历史）。
	wchar_t line[64] = {};
	text += L"ver=2\r\n";
	swprintf_s(line, L"current=%d\r\n", g.tab);
	text += line;
	// 分组（第 166 条）先写：每个 [group] 一节，顺序就是组头的显示顺序。
	for (const TabGroup& group : g.tabGroups)
	{
		text += L"[group]\r\n";
		swprintf_s(line, L"id=%llu\r\n", group.id);
		text += line;
		text += L"name=" + group.name + L"\r\n";
		text += std::wstring(L"collapsed=") + (group.collapsed ? L"1" : L"0") + L"\r\n";
	}
	for (const Tab& tab : g.tabs)
	{
		text += L"[tab]\r\n";
		// 稳定 ID（第 171 条）：备注、会话恢复都按它认标签，不按下标。
		swprintf_s(line, L"id=%llu\r\n", tab.id);
		text += line;
		text += L"path=" + tab.path + L"\r\n";
		// 所属分组；老文件没有这行，读成 -1（顶层）。
		if (tab.group >= 0) text += L"group=" + std::to_wstring(tab.group) + L"\r\n";
		// 标签钉住的根目录（第 169 条）：它和"当前显示目录"path 是两回事，必须单独存，
		// 否则重启后标签会以为根就是当前目录，名字和树都不对。
		if (!tab.treeRoot.empty()) text += L"root=" + tab.treeRoot + L"\r\n";
		// 展开的目录（第 171 条）：open= 一行一个完整路径，任意层，层序输出。
		// 老文件里的 expanded=1 / child= 只在读的时候兼容，不再写。
		if (!tab.treeRoot.empty())
		{
			std::vector<std::wstring> opens;
			CollectOpenDirs(tab.treeRoot, opens);
			for (const std::wstring& open : opens) text += L"open=" + open + L"\r\n";
		}
		text += std::wstring(L"locked=") + (tab.locked ? L"1" : L"0") + L"\r\n";
		text += std::wstring(L"lockpath=") + (tab.lockPath ? L"1" : L"0") + L"\r\n";
		swprintf_s(line, L"view=%d\r\n", tab.view);
		text += line;
		// 标签备注（第 154 条）：只属于标签，不进文件名；老文件没有这行，读成空。
		text += L"remark=" + tab.remark + L"\r\n";
		// 历史记录 = 路径 TAB 搜索词 TAB 选中项。文件名里不可能有 TAB，用它当分隔符最省事；
		// 老版本的 session.ini 只有路径、没有 TAB，读的时候按"无搜索词、无选中"处理。
		// 第 4、5 段是视口滚动位置（Y、X），第 150 条才开始写；
		// 老文件读到只有 1~3 段时按 0 处理，格式向后兼容。
		auto historyLine = [](const wchar_t* key, const HistoryEntry& item)
		{
			wchar_t tail[48] = {};
			swprintf_s(tail, L"\t%d\t%d", item.scrollY, item.scrollX);
			return std::wstring(key) + item.path + L"\t" + item.filter + L"\t" + item.select + tail + L"\r\n";
		};
		for (const HistoryEntry& item : tab.back) text += historyLine(L"back=", item);
		for (const HistoryEntry& item : tab.forward) text += historyLine(L"forward=", item);
	}
	return text;
}

void SaveSession() { WriteTextFile(SessionPath(), BuildSessionText()); }

void SaveSessionAsync() { WriteTextFileAsync(SessionPath(), BuildSessionText()); }

void LoadSession()
{
	std::wstring text;
	if (!ReadTextFile(SessionPath(), text) || text.empty())
	{
		SeedTabs();
		LoadCurrentDirectoryView();
		return;
	}

	std::vector<Tab> tabs;
	std::vector<TabGroup> groups;
	TabGroup* activeGroup = nullptr;
	// 每个 [tab] 段读到的 open= 路径（第 171 条）；老文件的 expanded=1 单独记一个标记。
	std::vector<std::vector<std::wstring>> tabOpens;
	std::vector<char> tabLegacyExpanded;
	// 树数据按会话重建：旧节点的展开状态不能带进这次启动（目录可能已经被删）。
	g.dirNodes.clear();
	g.tabGroups.clear();
	int current = 0;
	int sessionVersion = 0;
	Tab* active = nullptr;
	size_t pos = 0;
	while (pos < text.size())
	{
		size_t end = text.find(L'\n', pos);
		if (end == std::wstring::npos) end = text.size();
		std::wstring line = text.substr(pos, end - pos);
		if (!line.empty() && line.back() == L'\r') line.pop_back();
		pos = end + 1;

		if (line == L"[main]") { active = nullptr; activeGroup = nullptr; continue; }
		if (line == L"[group]")
		{
			groups.push_back(TabGroup{});
			activeGroup = &groups.back();
			active = nullptr;
			continue;
		}
		if (line == L"[tab]")
		{
			tabs.push_back(Tab{});
			tabOpens.push_back(std::vector<std::wstring>());
			tabLegacyExpanded.push_back(0);
			active = &tabs.back();
			active->view = g.view;
			continue;
		}
		size_t eq = line.find(L'=');
		if (eq == std::wstring::npos) continue;
		std::wstring key = line.substr(0, eq);
		std::wstring value = line.substr(eq + 1);

		if (key == L"ver") sessionVersion = _wtoi(value.c_str());
		else if (key == L"current") current = _wtoi(value.c_str());
		else if (activeGroup && key == L"id") activeGroup->id = wcstoull(value.c_str(), nullptr, 10);
		else if (activeGroup && key == L"name") activeGroup->name = value;
		else if (activeGroup && key == L"collapsed") activeGroup->collapsed = value == L"1";
		else if (active && key == L"group") active->group = _wtoi(value.c_str());
		else if (active && key == L"id") active->id = wcstoull(value.c_str(), nullptr, 10);
		else if (active && key == L"expanded") tabLegacyExpanded.back() = value == L"1" ? 1 : 0;
		else if (active && key == L"root") active->treeRoot = value;
		else if (active && key == L"open") tabOpens.back().push_back(value);
		else if (active && key == L"child") { /* 第 167 条的旧格式：只认 expanded=1，子项重新枚举 */ }
		else if (active && key == L"path") active->path = value;
		else if (active && key == L"locked") active->locked = value == L"1";
		else if (active && key == L"lockpath") active->lockPath = value == L"1";
		else if (active && key == L"remark") active->remark = value;
		else if (active && key == L"view")
		{
			int view = _wtoi(value.c_str());
			if (view >= ViewLargeIcon && view <= ViewExtraLarge) active->view = view;
		}
		else if (active && (key == L"back" || key == L"forward"))
		{
			// "路径 TAB 搜索词 TAB 选中项 TAB 滚动Y TAB 滚动X"。
			// 老文件没有 TAB，或者只有前几段：缺的按 0 / 空处理。
			HistoryEntry entry;
			std::vector<std::wstring> parts;
			size_t start = 0;
			for (;;)
			{
				size_t tabAt = value.find(L'\t', start);
				if (tabAt == std::wstring::npos)
				{
					parts.push_back(value.substr(start));
					break;
				}
				parts.push_back(value.substr(start, tabAt - start));
				start = tabAt + 1;
			}
			entry.path = parts[0];
			if (parts.size() > 1) entry.filter = parts[1];
			if (parts.size() > 2) entry.select = parts[2];
			if (parts.size() > 3)
			{
				entry.scrollY = _wtoi(parts[3].c_str());
				if (entry.scrollY < 0) entry.scrollY = 0;
			}
			if (parts.size() > 4)
			{
				entry.scrollX = _wtoi(parts[4].c_str());
				if (entry.scrollX < 0) entry.scrollX = 0;
			}
			if (key == L"back") active->back.push_back(entry);
			else active->forward.push_back(entry);
		}
	}

	// 第 181 条：ver<2 的存档里，侧栏树的"根"与"展开态"都是历史版本写坏的，一律当脏数据丢掉。
	// 口径是"整版弃用"，不去猜某一行对错，也不看标签和视图长什么样——清完这一层，
	// 标签本身（路径、备注、分组、前进后退）原样保留。
	if (sessionVersion < 2)
	{
		for (std::vector<std::wstring>& opens : tabOpens) opens.clear();
		for (char& legacy : tabLegacyExpanded) legacy = 0;
	}

	// 先落分组：标签的 group 指的是这里的下标。名字空的分组不要（老文件/半截文件）。
	g.tabGroups.clear();
	for (TabGroup& group : groups)
	{
		if (Trim(group.name).empty()) group.name = L"分组";
		g.tabGroups.push_back(group);
	}
	const int groupCount = (int)g.tabGroups.size();
	g.tabs.clear();
	// 旧版本的 session.ini 里可能存着 8.3 短名、尾斜杠或 `\\?\` 前缀。统一成现在的写法，
	// 否则"退回"第一次会点在一个"看着不同、其实就是当前目录"的记录上（第 100 条）。
	auto normalize = [](const std::wstring& raw)
	{
		if (raw.empty() || IsDrivesPath(raw)) return raw;
		std::wstring norm = NormalizeDir(raw);
		// 暂时不可达（离线盘、权限）就保留原样：启动阶段不该把还能用的历史清空。
		return norm.empty() ? raw : norm;
	};
	for (size_t tabIndex = 0; tabIndex < tabs.size(); ++tabIndex)
	{
		Tab& tab = tabs[tabIndex];
		if (tab.path.empty()) continue;
		tab.path = normalize(tab.path);
		if (!IsDrivesPath(tab.path) && !IsDirectory(tab.path)) continue;
		tab.name = IsDrivesPath(tab.path) ? std::wstring(kDrivesLabel) : LeafLabel(tab.path);
		if (tab.group < 0 || tab.group >= groupCount) tab.group = -1;
		// 旧存档里的 root= **不可信**，一律不认，按当前路径重建（第 180 条：修的是存档数据，不是内核）：
		// 这里躺过三种脏根——虚拟"计算机"页当根、根比路径还深、根停在别的分支——
		// 表现就是"点一个空目录的 `>`，展开出来却是 E:\ 的内容"。装载时丢弃它们，
		// 函数末尾会把干净的一份立刻写回，旧数据只有这一次机会影响界面。
		tab.treeRoot = tab.path;
		// 名字只认视图路径的叶子（第 173 条）：以前这里按根算，启动瞬间就出现
		// "视图在 E:\vid、标签却写着 E:\"的错位（第 178 条一并修掉）。
		tab.name = IsDrivesPath(tab.path) ? std::wstring(kDrivesLabel) : LeafLabel(tab.path);
		// 展开的目录（第 171 条）：一行一个路径，任意层；只有还在、且在根目录里的才算。
		if (!IsDrivesPath(tab.treeRoot))
		{
			if (tabIndex < tabLegacyExpanded.size() && tabLegacyExpanded[tabIndex])
				SetDirOpen(tab.treeRoot, true);
			if (tabIndex < tabOpens.size())
			{
				for (const std::wstring& raw : tabOpens[tabIndex])
				{
					std::wstring path = normalize(raw);
					if (path.empty() || !IsDirectory(path)) continue;
					if (!PathIsUnder(tab.treeRoot, path)) continue;
					SetDirOpen(path, true);
				}
			}
		}
		// 历史里的路径同样归一；搜索词是用户输入的原样文本，不动。
		// 顺手去掉"连续两条同一个位置"的重复项（老版本可能存出来过），
		// 否则按钮亮着、点一次却没动静，又是"要点两次"的观感。
		auto tidy = [&](std::vector<HistoryEntry>& stack)
		{
			std::vector<HistoryEntry> kept;
			for (HistoryEntry& entry : stack)
			{
				entry.path = normalize(entry.path);
				if (entry.path.empty()) continue;
				if (!kept.empty() &&
					_wcsicmp(kept.back().path.c_str(), entry.path.c_str()) == 0 &&
					_wcsicmp(kept.back().filter.c_str(), entry.filter.c_str()) == 0)
					continue;
				kept.push_back(entry);
			}
			stack.swap(kept);
		};
		tidy(tab.back);
		tidy(tab.forward);
		g.tabs.push_back(tab);
	}
	if (g.tabs.empty())
	{
		SeedTabs();
		LoadCurrentDirectoryView();
		return;
	}
	// 稳定 ID：老会话没有 id=，按现有顺序补上；新会话沿用读到的值（第 171 条）。
	{
		unsigned long long maxId = 0;
		for (const Tab& tab : g.tabs) maxId = (std::max)(maxId, tab.id);
		if (maxId + 1 > g.nextTabId) g.nextTabId = maxId + 1;
		for (Tab& tab : g.tabs)
		{
			if (tab.id == 0) tab.id = g.nextTabId++;
		}
		for (TabGroup& group : g.tabGroups)
		{
			if (group.id == 0) group.id = g.nextGroupId++;
			else if (group.id >= g.nextGroupId) g.nextGroupId = group.id + 1;
		}
	}
	if (current < 0 || current >= (int)g.tabs.size()) current = 0;
	g.tab = current;
	g.path = g.tabs[current].path;
	g.view = g.tabs[current].view;
	LoadCurrentDirectoryView();
	// 装载时已经把不可信的 root= / 过期 open= 丢掉，这里立刻写回：
	// 脏数据只影响这一次启动，存档本身就是干净的（第 180 条）。
	SaveSession();
}

void PruneMissingTabs()
{
	if (g.tabs.empty()) return;
	bool changed = false;
	int oldCurrent = g.tab;
	for (int i = (int)g.tabs.size() - 1; i >= 0; --i)
	{
		const std::wstring& path = g.tabs[i].path;
		if (IsDrivesPath(path)) continue;
		if (path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\') continue;
		if (path.size() >= 2 && path[1] == L':')
		{
			wchar_t root[4] = { path[0], L':', L'\\', 0 };
			if (GetDriveTypeW(root) == DRIVE_REMOTE) continue;
		}
		if (!IsDirectory(path))
		{
			g.tabs.erase(g.tabs.begin() + i);
			changed = true;
			if (g.tab > i) g.tab -= 1;
			else if (g.tab == i) g.tab = -1;
		}
	}
	if (!changed) return;

	if (g.tabs.empty())
	{
		SeedTabs();
		SwitchTab(0);
	}
	else
	{
		if (g.tab < 0) g.tab = std::min(oldCurrent, (int)g.tabs.size() - 1);
		if (g.tab < 0) g.tab = 0;
		SwitchTab(g.tab);
	}
	SaveSession();
	if (g.hwnd) InvalidateAll();
}

