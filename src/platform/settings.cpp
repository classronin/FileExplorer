#include "platform/platform.h"
#include "core/model.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

static void DefaultPlacement(RECT& rect)
{
	RECT work{};
	SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
	int width = work.right - work.left;
	int height = work.bottom - work.top;
	// 默认窗口 1150x700；屏幕工作区比这更小时按工作区收。
	int w = 1150;
	int h = 700;
	if (w > width) w = width;
	if (h > height) h = height;
	if (w < 640) w = 640;
	if (h < 420) h = 420;
	rect.left = work.left + (width - w) / 2;
	rect.top = work.top + (height - h) / 2;
	rect.right = rect.left + w;
	rect.bottom = rect.top + h;
}

void LoadWindowPlacement(RECT& rect, bool& maximized)
{
	maximized = false;
	DefaultPlacement(rect);
	std::wstring text;
	if (!ReadTextFile(ConfigPath(), text)) return;

	std::wstring raw = IniValue(text, L"window", L"rect", L"");
	if (!raw.empty())
	{
		RECT parsed{};
		if (swscanf_s(raw.c_str(), L"%ld,%ld,%ld,%ld", &parsed.left, &parsed.top, &parsed.right, &parsed.bottom) == 4)
		{
			if (parsed.right - parsed.left >= 640 && parsed.bottom - parsed.top >= 420)
				rect = parsed;
		}
	}
	maximized = IniValue(text, L"window", L"max", L"0") == L"1";

	RECT test = rect;
	HMONITOR monitor = MonitorFromRect(&test, MONITOR_DEFAULTTONULL);
	if (!monitor) DefaultPlacement(rect);
}

void SaveWindowPlacement()
{
	if (!g.hwnd) return;
	// 最大化时窗口矩形是工作区，还原矩形要从 WINDOWPLACEMENT 取，否则下次启动还原尺寸就错了。
	WINDOWPLACEMENT placement{};
	placement.length = sizeof(placement);
	if (GetWindowPlacement(g.hwnd, &placement))
	{
		RECT rc = placement.rcNormalPosition;
		if (rc.right - rc.left > 0 && rc.bottom - rc.top > 0) g.restoreRect = rc;
		return;
	}
	RECT rc{};
	GetWindowRect(g.hwnd, &rc);
	g.restoreRect = rc;
}

void LoadConfig()
{
	std::wstring text;
	if (!ReadTextFile(ConfigPath(), text)) return;
	std::wstring theme = IniValue(text, L"ui", L"theme", L"");
	if (!theme.empty())
	{
		g.themeMode = _wtoi(theme.c_str());
	}
	else
	{
		std::wstring legacy = IniValue(text, L"ui", L"dark", L"");
		g.themeMode = legacy.empty() ? 2 : (legacy == L"1" ? 1 : 0);
	}
	if (g.themeMode < 0 || g.themeMode > 2) g.themeMode = 2;
	// 工具栏"终端 v"的默认 shell（第 184 条）：0 cmd / 1 PowerShell / 2 pwsh。
	g.terminalKind = _wtoi(IniValue(text, L"ui", L"terminal", L"0").c_str());
	if (g.terminalKind < 0 || g.terminalKind > 2) g.terminalKind = 0;
	std::wstring face = IniValue(text, L"ui", L"face", L"");
	if (!face.empty()) g.face = face;
	g.pt = _wtoi(IniValue(text, L"ui", L"pt", L"10").c_str());
	if (g.pt < 8) g.pt = 8;
	if (g.pt > 18) g.pt = 18;
	g.viewExplicit = IniValue(text, L"ui", L"view_set", L"0") == L"1";
	int storedView = _wtoi(IniValue(text, L"ui", L"view", L"2").c_str());
	if (storedView < 0 || storedView > 4) storedView = ViewList;
	// 没手动选过视图就不认配置里的旧值，直接落到默认视图。
	g.view = g.viewExplicit ? storedView : ViewList;
	g.viewDefault = g.view;
	g.cacheLimitMB = _wtoi(IniValue(text, L"ui", L"cache_mb", L"0").c_str());
	// 老的单一开关只当迁移来源：新键没写过时才拿它当初始值。
	std::wstring legacyAuto = IniValue(text, L"ui", L"auto_media_view", L"1");
	g.autoImageView = IniValue(text, L"ui", L"auto_image_view", legacyAuto) != L"0";
	g.autoVideoView = IniValue(text, L"ui", L"auto_video_view", legacyAuto) != L"0";
	g.autoImageViewMode = _wtoi(IniValue(text, L"ui", L"auto_image_view_mode", L"0").c_str());
	g.autoVideoViewMode = _wtoi(IniValue(text, L"ui", L"auto_video_view_mode", L"0").c_str());
	// 设置代次 3：默认回到"图像、视频都大图标"。rev<3 的旧配置（包括上一版
	// 把视频默认写成超大的那份）一次性纠正回来，之后完全按用户的选择走。
	if (_wtoi(IniValue(text, L"ui", L"settings_rev", L"0").c_str()) < 3)
	{
		g.autoImageViewMode = ViewLargeIcon;
		g.autoVideoViewMode = ViewLargeIcon;
	}
	if (g.autoImageViewMode != ViewLargeIcon && g.autoImageViewMode != ViewExtraLarge)
		g.autoImageViewMode = ViewLargeIcon;
	if (g.autoVideoViewMode != ViewLargeIcon && g.autoVideoViewMode != ViewExtraLarge)
		g.autoVideoViewMode = ViewLargeIcon;
	// 两个过滤开关默认关：不给配置就是"不显示隐藏项、不隐藏系统项"。
	g.showHidden = IniValue(text, L"ui", L"show_hidden", L"0") == L"1";
	g.hideSystem = IniValue(text, L"ui", L"hide_system", L"0") == L"1";
	g.sidebarWidth = _wtoi(IniValue(text, L"ui", L"sidebar", L"190").c_str());
	if (g.sidebarWidth < 120) g.sidebarWidth = 120;
	if (g.sidebarWidth > 520) g.sidebarWidth = 520;
	if (g.cacheLimitMB < 0) g.cacheLimitMB = 0;
	if (g.cacheLimitMB > 8192) g.cacheLimitMB = 8192;

	g.detailsShowSize = IniValue(text, L"ui", L"details_show_size", L"1") != L"0";
	g.detailsShowDate = IniValue(text, L"ui", L"details_show_date", L"1") != L"0";
	g.detailsShowRes = IniValue(text, L"ui", L"details_show_res", L"0") != L"0";
	g.detailsShowDuration = IniValue(text, L"ui", L"details_show_duration", L"0") != L"0";
	g.detailsNameW = _wtoi(IniValue(text, L"ui", L"details_name_w", L"240").c_str());
	if (g.detailsNameW < 120) g.detailsNameW = 120;
	if (g.detailsNameW > 900) g.detailsNameW = 900;
	g.sortColumn = _wtoi(IniValue(text, L"ui", L"sort_column", L"0").c_str());
	if (g.sortColumn < DetailsName || g.sortColumn >= DetailsColumnCount) g.sortColumn = DetailsName;
	g.sortAscending = IniValue(text, L"ui", L"sort_desc", L"0") != L"1";
	g.detailsSizeW = _wtoi(IniValue(text, L"ui", L"details_size_w", L"90").c_str());
	g.detailsDateW = _wtoi(IniValue(text, L"ui", L"details_date_w", L"150").c_str());
	g.detailsResW = _wtoi(IniValue(text, L"ui", L"details_res_w", L"120").c_str());
	g.detailsDurationW = _wtoi(IniValue(text, L"ui", L"details_duration_w", L"90").c_str());
	if (g.detailsSizeW < 50) g.detailsSizeW = 50;
	if (g.detailsSizeW > 600) g.detailsSizeW = 600;
	if (g.detailsDateW < 50) g.detailsDateW = 50;
	if (g.detailsDateW > 600) g.detailsDateW = 600;
	if (g.detailsResW < 50) g.detailsResW = 50;
	if (g.detailsResW > 600) g.detailsResW = 600;
	if (g.detailsDurationW < 50) g.detailsDurationW = 50;
	if (g.detailsDurationW > 600) g.detailsDurationW = 600;
	int order[4] = { DetailsSize, DetailsDate, DetailsResolution, DetailsDuration };	if (swscanf_s(IniValue(text, L"ui", L"details_order", L"1,2,3,4").c_str(), L"%d,%d,%d,%d",
		&order[0], &order[1], &order[2], &order[3]) == 4)
	{
		bool valid = true;
		for (int i = 0; i < 4; ++i)
		{
			if (order[i] < DetailsSize || order[i] >= DetailsColumnCount) valid = false;
			for (int j = 0; j < i; ++j)
			{
				if (order[i] == order[j]) valid = false;
			}
		}
		if (valid)
		{
			for (int i = 0; i < 4; ++i) g.detailsOrder[i] = order[i];
		}
	}

	// 打开方式表：[openwith] 段，每条 owN=扩展名|显示名|exe|参数模板
	g.openWith.clear();
	int openWithCount = _wtoi(IniValue(text, L"openwith", L"count", L"0").c_str());
	if (openWithCount > 200) openWithCount = 200;
	for (int i = 1; i <= openWithCount; ++i)
	{
		std::wstring value = IniValue(text, L"openwith", L"ow" + std::to_wstring(i), L"");
		if (value.empty()) continue;
		size_t p1 = value.find(L'|');
		if (p1 == std::wstring::npos) continue;
		size_t p2 = value.find(L'|', p1 + 1);
		if (p2 == std::wstring::npos) continue;
		size_t p3 = value.find(L'|', p2 + 1);
		if (p3 == std::wstring::npos) continue;

		OpenWithApp app;
		app.ext = value.substr(0, p1);
		app.name = value.substr(p1 + 1, p2 - p1 - 1);
		app.exe = value.substr(p2 + 1, p3 - p2 - 1);
		app.args = value.substr(p3 + 1);
		if (app.ext.empty() || app.exe.empty()) continue;
		if (app.args.empty()) app.args = L"%1";
		g.openWith.push_back(app);
	}
}

static std::wstring BuildConfigText()
{
	SaveWindowPlacement();
	std::wstring text;
	text += L"[window]\r\n";
	wchar_t line[128] = {};
	swprintf_s(line, L"rect=%ld,%ld,%ld,%ld\r\n", g.restoreRect.left, g.restoreRect.top,
		g.restoreRect.right, g.restoreRect.bottom);
	text += line;
	text += std::wstring(L"max=") + (g.maximized ? L"1" : L"0") + L"\r\n";
	text += L"\r\n[ui]\r\n";
	text += std::wstring(L"theme=") + std::to_wstring(g.themeMode) + L"\r\n";
	text += std::wstring(L"terminal=") + std::to_wstring(g.terminalKind) + L"\r\n";
	text += std::wstring(L"dark=") + (g.dark ? L"1" : L"0") + L"\r\n";
	text += std::wstring(L"face=") + g.face + L"\r\n";
	swprintf_s(line, L"pt=%d\r\n", g.pt);
	text += line;
	swprintf_s(line, L"view=%d\r\n", g.viewDefault);
	text += line;
	swprintf_s(line, L"view_set=%d\r\n", g.viewExplicit ? 1 : 0);
	text += line;
	swprintf_s(line, L"auto_image_view=%d\r\n", g.autoImageView ? 1 : 0);
	text += line;
	swprintf_s(line, L"auto_image_view_mode=%d\r\n", g.autoImageViewMode);
	text += line;
	swprintf_s(line, L"auto_video_view=%d\r\n", g.autoVideoView ? 1 : 0);
	text += line;
	swprintf_s(line, L"auto_video_view_mode=%d\r\n", g.autoVideoViewMode);
	text += line;
	swprintf_s(line, L"settings_rev=3\r\n");
	text += line;
	swprintf_s(line, L"cache_mb=%d\r\n", g.cacheLimitMB);
	text += line;
	swprintf_s(line, L"show_hidden=%d\r\n", g.showHidden ? 1 : 0);
	text += line;
	swprintf_s(line, L"hide_system=%d\r\n", g.hideSystem ? 1 : 0);
	text += line;
	swprintf_s(line, L"sidebar=%d\r\n", g.sidebarWidth);
	text += line;
	swprintf_s(line, L"details_show_size=%d\r\n", g.detailsShowSize ? 1 : 0);
	text += line;
	swprintf_s(line, L"details_show_date=%d\r\n", g.detailsShowDate ? 1 : 0);
	text += line;
	swprintf_s(line, L"details_show_res=%d\r\n", g.detailsShowRes ? 1 : 0);
	text += line;
	swprintf_s(line, L"details_show_duration=%d\r\n", g.detailsShowDuration ? 1 : 0);
	text += line;
	swprintf_s(line, L"details_name_w=%d\r\n", g.detailsNameW);
	text += line;
	swprintf_s(line, L"sort_column=%d\r\n", g.sortColumn);
	text += line;
	swprintf_s(line, L"sort_desc=%d\r\n", g.sortAscending ? 0 : 1);
	text += line;
	swprintf_s(line, L"details_size_w=%d\r\n", g.detailsSizeW);
	text += line;
	swprintf_s(line, L"details_date_w=%d\r\n", g.detailsDateW);
	text += line;
	swprintf_s(line, L"details_res_w=%d\r\n", g.detailsResW);
	text += line;
	swprintf_s(line, L"details_duration_w=%d\r\n", g.detailsDurationW);
	text += line;
	swprintf_s(line, L"details_order=%d,%d,%d,%d\r\n", g.detailsOrder[0], g.detailsOrder[1],
		g.detailsOrder[2], g.detailsOrder[3]);
	text += line;

	// 打开方式：一条一行，字段用 | 分隔（Windows 路径里不会出现 |）。
	text += L"\r\n[openwith]\r\n";
	swprintf_s(line, L"count=%d\r\n", (int)g.openWith.size());
	text += line;
	for (int i = 0; i < (int)g.openWith.size(); ++i)
	{
		const OpenWithApp& app = g.openWith[i];
		text += L"ow" + std::to_wstring(i + 1) + L"=" + app.ext + L"|" + app.name + L"|" +
			app.exe + L"|" + (app.args.empty() ? L"%1" : app.args) + L"\r\n";
	}
	return text;
}

// 设置改动的写盘一律走后台：配置在 exe 同目录，放在慢盘/网络盘/U 盘时
// 同步 WriteFile 会让一次点击掉帧。文本仍在 UI 线程拼，落盘由写线程合并。
// 关窗后 main() 的 FlushTextWrites() 会等它落地。
void SaveConfig() { WriteTextFileAsync(ConfigPath(), BuildConfigText()); }

void SaveConfigAsync() { SaveConfig(); }

// ---------------------------------------------------------------------------
//  Misc
// ---------------------------------------------------------------------------

