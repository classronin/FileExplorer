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
		for (const std::wstring& item : tab.back) text += L"back=" + item + L"\r\n";
		for (const std::wstring& item : tab.forward) text += L"forward=" + item + L"\r\n";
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
		else if (active && key == L"view")
		{
			int view = _wtoi(value.c_str());
			if (view >= ViewLargeIcon && view <= ViewExtraLarge) active->view = view;
		}
		else if (active && key == L"back") active->back.push_back(value);
		else if (active && key == L"forward") active->forward.push_back(value);
	}

	g.tabs.clear();
	for (Tab& tab : tabs)
	{
		if (tab.path.empty()) continue;
		if (!IsDrivesPath(tab.path) && !IsDirectory(tab.path)) continue;
		tab.name = IsDrivesPath(tab.path) ? std::wstring(kDrivesLabel) : LeafLabel(tab.path);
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

