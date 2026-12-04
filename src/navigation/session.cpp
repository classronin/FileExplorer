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
	wchar_t line[64] = {};
	swprintf_s(line, L"current=%d\r\n", g.tab);
	text += line;
	for (const Tab& tab : g.tabs)
	{
		text += L"[tab]\r\n";
		text += L"path=" + tab.path + L"\r\n";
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
	int current = 0;
	Tab* active = nullptr;
	size_t pos = 0;
	while (pos < text.size())
	{
		size_t end = text.find(L'\n', pos);
		if (end == std::wstring::npos) end = text.size();
		std::wstring line = text.substr(pos, end - pos);
		if (!line.empty() && line.back() == L'\r') line.pop_back();
		pos = end + 1;

		if (line == L"[main]") { active = nullptr; continue; }
		if (line == L"[tab]")
		{
			tabs.push_back(Tab{});
			active = &tabs.back();
			active->view = g.view;
			continue;
		}
		size_t eq = line.find(L'=');
		if (eq == std::wstring::npos) continue;
		std::wstring key = line.substr(0, eq);
		std::wstring value = line.substr(eq + 1);

		if (key == L"current") current = _wtoi(value.c_str());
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
	for (Tab& tab : tabs)
	{
		if (tab.path.empty()) continue;
		tab.path = normalize(tab.path);
		if (!IsDrivesPath(tab.path) && !IsDirectory(tab.path)) continue;
		tab.name = IsDrivesPath(tab.path) ? std::wstring(kDrivesLabel) : LeafLabel(tab.path);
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
	if (current < 0 || current >= (int)g.tabs.size()) current = 0;
	g.tab = current;
	g.path = g.tabs[current].path;
	g.view = g.tabs[current].view;
	LoadCurrentDirectoryView();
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

