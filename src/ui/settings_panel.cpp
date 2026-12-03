#include "ui/popup_state.h"
#include "ui/pane.h"
#include "ui/ui.h"
#include "platform/platform.h"
#include "filesystem/filesystem.h"
#include "navigation/navigation.h"
#include "app/app.h"

#include <algorithm>
#include <cstdio>
#include <imm.h>

static const int kSettingsRowHeight = 42;
static const int kSettingsHeaderHeight = 48;
static const int kSettingsSectionHeight = 30;
static const int kSettingsBaseWidth = 360;
// 基础行：主题 / 字体 / 字号 / 缓存上限 / 显示隐藏项目 / 隐藏受保护系统文件。
static const int kSettingsBaseRows = 6;
// 基础行 + 两组「图像 / 视频」（每组 = 小标题 + 一行）
static const int kSettingsBaseHeight = kSettingsHeaderHeight + kSettingsRowHeight * kSettingsBaseRows +
	(kSettingsSectionHeight + kSettingsRowHeight) * 2 + 10;

void OpenSettingsPanel(const RECT&)
{
	OpenEntityPanel(EntitySettings, kSettingsBaseWidth, kSettingsBaseHeight);
}

static RECT SettingsRowRect(int index)
{
	RECT r = panel.rect;
	int top = r.top + S(kSettingsHeaderHeight) + index * S(kSettingsRowHeight);
	return RECT{ r.left + S(16), top, r.right - S(16), top + S(kSettingsRowHeight) };
}

static RECT ThemePill(int which)
{
	RECT row = SettingsRowRect(0);
	int width = S(46);
	int gap = S(6);
	int height = S(22);
	int top = row.top + (row.bottom - row.top - height) / 2;
	int right = row.right - (2 - which) * (width + gap);
	return RECT{ right - width, top, right, top + height };
}

static RECT RowArrow(int rowIndex, int direction)
{
	RECT row = SettingsRowRect(rowIndex);
	int box = S(20);
	int top = row.top + (row.bottom - row.top - box) / 2;
	if (direction < 0)
		return RECT{ row.right - S(130), top, row.right - S(130) + box, top + box };
	return RECT{ row.right - box, top, row.right, top + box };
}

static RECT RowValueRect(int rowIndex)
{
	RECT row = SettingsRowRect(rowIndex);
	return RECT{ row.right - S(108), row.top, row.right - S(24), row.bottom };
}

// 开关行（显示隐藏项目 / 隐藏受保护系统文件）右侧的拨动开关盒子。
static RECT SettingsSwitch(int rowIndex)
{
	RECT row = SettingsRowRect(rowIndex);
	int width = S(38);
	int height = S(20);
	int top = row.top + (row.bottom - row.top - height) / 2;
	return RECT{ row.right - width, top, row.right, top + height };
}

// 开关行的行号与控件号，动手改顺序时两处一起动。
static const int kShowHiddenRow = 4;
static const int kHideSystemRow = 5;
static const int kShowHiddenControl = 10;
static const int kHideSystemControl = 11;

// 媒体分组：which 0 = 图像，1 = 视频。
static int SectionTop(int which)
{
	int top = panel.rect.top + S(kSettingsHeaderHeight) + kSettingsBaseRows * S(kSettingsRowHeight);
	return top + which * (S(kSettingsSectionHeight) + S(kSettingsRowHeight));
}

static RECT SectionHeaderRect(int which)
{
	int top = SectionTop(which);
	return RECT{ panel.rect.left + S(16), top, panel.rect.right - S(16),
		top + S(kSettingsSectionHeight) };
}

static RECT MediaRowRect(int which)
{
	int top = SectionTop(which) + S(kSettingsSectionHeight);
	return RECT{ panel.rect.left + S(16), top, panel.rect.right - S(16),
		top + S(kSettingsRowHeight) };
}

// 视图选择：index 0 = 大图标，1 = 超大图标。
static RECT MediaPill(int which, int index)
{
	RECT row = MediaRowRect(which);
	int widths[2] = { S(58), S(70) };
	int gap = S(6);
	int height = S(22);
	int top = row.top + (row.bottom - row.top - height) / 2;
	int right = row.right;
	if (index == 1) return RECT{ right - widths[1], top, right, top + height };
	int left = right - widths[1] - gap - widths[0];
	return RECT{ left, top, left + widths[0], top + height };
}

// 开关（滑块样式）：不是"开/关"按钮，避免被当成确定键。
static RECT MediaSwitch(int which)
{
	RECT row = MediaRowRect(which);
	int width = S(38);
	int height = S(20);
	int top = row.top + (row.bottom - row.top - height) / 2;
	int right = MediaPill(which, 0).left - S(18);
	return RECT{ right - width, top, right, top + height };
}

static int MediaSwitchControl(int which)
{
	return 20 + which * 10;
}

static int MediaPillControl(int which, int index)
{
	return 21 + which * 10 + index;
}

static bool* MediaAutoFlag(int which)
{
	return which == 0 ? &g.autoImageView : &g.autoVideoView;
}

static int* MediaAutoMode(int which)
{
	return which == 0 ? &g.autoImageViewMode : &g.autoVideoViewMode;
}

static void DrawSwitch(HDC dc, const RECT& box, bool on, bool hover)
{
	COLORREF track = on ? g.cAccent : (hover ? Mix(g.cBorder, g.cHover, 60) : g.cBorder);
	int radius = (box.bottom - box.top) / 2;
	RoundFill(dc, box, radius, track);
	int knob = radius * 2 - S(4);
	int top = box.top + (box.bottom - box.top - knob) / 2;
	int left = on ? box.right - knob - S(2) : box.left + S(2);
	RECT dot{ left, top, left + knob, top + knob };
	RoundFill(dc, dot, knob / 2, RGB(255, 255, 255));
}

static void DrawRowArrow(HDC dc, int rowIndex, int direction, int control)
{
	RECT box = RowArrow(rowIndex, direction);
	if (panel.hoverControl == control) RoundFill(dc, box, S(3), g.cHover);
	DrawChevronSmall(dc, box, direction, g.cDim);
}

static void ApplyCacheLimit(int delta)
{
	int mb = g.cacheLimitMB;
	if (mb < 0) mb = 0;
	mb += delta * 128;
	if (mb < 0) mb = 0;
	if (mb > 8192) mb = 8192;
	if (mb == g.cacheLimitMB) return;

	g.cacheLimitMB = mb;
	SaveConfig();
	ThumbCachePruneNow();
	if (g.hwnd) InvalidateAll();
}

// 两个过滤开关共用一套收尾：存盘、作废全部目录快照、重扫当前目录。
// 快照里存的是按旧开关筛过的条目，不作废就会拿旧列表顶上。
// 条目多（超过一屏的好几倍）时保留旧列表，等扫描回来走 MergeScanEntries 合并，
// 免得清空后白等；小目录瞬间就回来，清空重扫反而更干净。
static void ToggleHiddenFilter(bool system)
{
	if (system) g.hideSystem = !g.hideSystem;
	else g.showHidden = !g.showHidden;
	SaveConfig();
	DirCacheClearAll();
	const bool keepEntries = (int)g.entries.size() > 500;
	Refresh(false, keepEntries, keepEntries);
	if (g.hwnd) InvalidateAll();
}

// ---------------------------------------------------------------------------
//  Drawing
// ---------------------------------------------------------------------------
void DrawSettings(HDC dc)
{
	DrawPanelFrame(dc, panel.rect);

	RECT title{ panel.rect.left + S(16), panel.rect.top, panel.rect.right - S(44),
		panel.rect.top + S(kSettingsHeaderHeight) };
	Text(dc, L"设置", title, g.cText, g.fontTitle, DT_SINGLELINE | DT_VCENTER);
	DrawPanelClose(dc, panel.rect, panel.hoverControl == 100);

	RECT line{ panel.rect.left + S(12), panel.rect.top + S(kSettingsHeaderHeight) - S(2),
		panel.rect.right - S(12), panel.rect.top + S(kSettingsHeaderHeight) - S(1) };
	HBRUSH brush = CreateSolidBrush(g.cBorder);
	FillRect(dc, &line, brush);
	DeleteObject(brush);

	RECT themeRow = SettingsRowRect(0);
	Text(dc, L"主题", RECT{ themeRow.left, themeRow.top, themeRow.left + S(70), themeRow.bottom },
		g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER);

	RECT light = ThemePill(0);
	RECT dark = ThemePill(1);
	RECT system = ThemePill(2);
	RoundFill(dc, light, S(11), g.themeMode == 0 ? g.cAccent : g.cHover);
	RoundFill(dc, dark, S(11), g.themeMode == 1 ? g.cAccent : g.cHover);
	RoundFill(dc, system, S(11), g.themeMode == 2 ? g.cAccent : g.cHover);
	Text(dc, L"浅色", light, g.themeMode == 0 ? RGB(255, 255, 255) : g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
	Text(dc, L"深色", dark, g.themeMode == 1 ? RGB(255, 255, 255) : g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
	Text(dc, L"跟随", system, g.themeMode == 2 ? RGB(255, 255, 255) : g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_CENTER);

	RECT fontRow = SettingsRowRect(1);
	Text(dc, L"字体", RECT{ fontRow.left, fontRow.top, fontRow.left + S(70), fontRow.bottom },
		g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER);
	DrawRowArrow(dc, 1, -1, 4);
	DrawRowArrow(dc, 1, 1, 5);
	RECT fontValue = RowValueRect(1);
	Text(dc, g.face, fontValue, g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_END_ELLIPSIS);

	RECT pointRow = SettingsRowRect(2);
	Text(dc, L"字号", RECT{ pointRow.left, pointRow.top, pointRow.left + S(70), pointRow.bottom },
		g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER);
	DrawRowArrow(dc, 2, -1, 6);
	DrawRowArrow(dc, 2, 1, 7);
	RECT pointValue = RowValueRect(2);
	wchar_t buffer[16] = {};
	swprintf_s(buffer, L"%d", g.pt);
	Text(dc, buffer, pointValue, g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_CENTER);

	RECT cacheRow = SettingsRowRect(3);
	Text(dc, L"缓存上限", RECT{ cacheRow.left, cacheRow.top, cacheRow.left + S(90), cacheRow.bottom },
		g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER);
	DrawRowArrow(dc, 3, -1, 8);
	DrawRowArrow(dc, 3, 1, 9);
	RECT cacheValue = RowValueRect(3);
	if (g.cacheLimitMB <= 0)
		Text(dc, L"不限制", cacheValue, g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
	else
	{
		swprintf_s(buffer, L"%d MB", g.cacheLimitMB);
		Text(dc, buffer, cacheValue, g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
	}

	// 列表过滤：两个开关都默认关，跟资源管理器那两个勾选框同义。
	RECT hiddenRow = SettingsRowRect(kShowHiddenRow);
	Text(dc, L"显示隐藏项目",
		RECT{ hiddenRow.left, hiddenRow.top, hiddenRow.right - S(50), hiddenRow.bottom },
		g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER);
	DrawSwitch(dc, SettingsSwitch(kShowHiddenRow), g.showHidden,
		panel.hoverControl == kShowHiddenControl);

	RECT systemRow = SettingsRowRect(kHideSystemRow);
	Text(dc, L"隐藏受保护系统文件",
		RECT{ systemRow.left, systemRow.top, systemRow.right - S(50), systemRow.bottom },
		g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER);
	DrawSwitch(dc, SettingsSwitch(kHideSystemRow), g.hideSystem,
		panel.hoverControl == kHideSystemControl);

	// 图像 / 视频：各自一个开关 + 目标视图，互不影响。
	for (int which = 0; which < 2; ++which)
	{
		RECT header = SectionHeaderRect(which);
		Text(dc, which == 0 ? L"图像" : L"视频",
			RECT{ header.left, header.top, header.right, header.bottom - S(4) },
			g.cDim, g.fontUi, DT_SINGLELINE | DT_BOTTOM);

		RECT row = MediaRowRect(which);
		RECT label{ row.left, row.top, row.left + S(44), row.bottom };
		Text(dc, L"自动", label, g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER);

		bool on = *MediaAutoFlag(which);
		DrawSwitch(dc, MediaSwitch(which), on, panel.hoverControl == MediaSwitchControl(which));

		int mode = *MediaAutoMode(which);
		for (int index = 0; index < 2; ++index)
		{
			RECT pill = MediaPill(which, index);
			bool active = (index == 0) == (mode == ViewLargeIcon);
			int control = MediaPillControl(which, index);
			bool hovered = panel.hoverControl == control;
			COLORREF fill = active ? g.cAccent : (hovered ? Mix(g.cHover, g.cBorder, 50) : g.cHover);
			RoundFill(dc, pill, S(11), fill);
			Text(dc, index == 0 ? L"大图标" : L"超大图标", pill,
				active ? RGB(255, 255, 255) : g.cText, g.fontUi,
				DT_SINGLELINE | DT_VCENTER | DT_CENTER);
		}
	}
}

void SettingsMouseMove(POINT pt)
{
	panel.hoverControl = 0;
	bool inside = pt.x >= panel.rect.left && pt.x < panel.rect.right &&
		pt.y >= panel.rect.top && pt.y < panel.rect.bottom;
	if (inside)
	{
		for (int i = 0; i < 3; ++i)
		{
			RECT pill = ThemePill(i);
			if (PtInRect(&pill, pt)) panel.hoverControl = i + 1;
		}
		RECT box = RowArrow(1, -1);
		if (PtInRect(&box, pt)) panel.hoverControl = 4;
		box = RowArrow(1, 1);
		if (PtInRect(&box, pt)) panel.hoverControl = 5;
		box = RowArrow(2, -1);
		if (PtInRect(&box, pt)) panel.hoverControl = 6;
		box = RowArrow(2, 1);
		if (PtInRect(&box, pt)) panel.hoverControl = 7;
		box = RowArrow(3, -1);
		if (PtInRect(&box, pt)) panel.hoverControl = 8;
		box = RowArrow(3, 1);
		if (PtInRect(&box, pt)) panel.hoverControl = 9;
		box = SettingsSwitch(kShowHiddenRow);
		if (PtInRect(&box, pt)) panel.hoverControl = kShowHiddenControl;
		box = SettingsSwitch(kHideSystemRow);
		if (PtInRect(&box, pt)) panel.hoverControl = kHideSystemControl;
		for (int which = 0; which < 2; ++which)
		{
			box = MediaSwitch(which);
			if (PtInRect(&box, pt)) panel.hoverControl = MediaSwitchControl(which);
			for (int index = 0; index < 2; ++index)
			{
				box = MediaPill(which, index);
				if (PtInRect(&box, pt)) panel.hoverControl = MediaPillControl(which, index);
			}
		}
		RECT closeRect = PanelCloseRect(panel.rect);
		if (PtInRect(&closeRect, pt)) panel.hoverControl = 100;
	}
}

bool SettingsClick(POINT pt)
{
	RECT box = ThemePill(0);
	if (PtInRect(&box, pt)) { SetThemeMode(0); return true; }
	box = ThemePill(1);
	if (PtInRect(&box, pt)) { SetThemeMode(1); return true; }
	box = ThemePill(2);
	if (PtInRect(&box, pt)) { SetThemeMode(2); return true; }
	box = RowArrow(1, -1);
	if (PtInRect(&box, pt)) { CycleFont(-1); return true; }
	box = RowArrow(1, 1);
	if (PtInRect(&box, pt)) { CycleFont(1); return true; }
	box = RowArrow(2, -1);
	if (PtInRect(&box, pt)) { ApplyPointSize(-1); return true; }
	box = RowArrow(2, 1);
	if (PtInRect(&box, pt)) { ApplyPointSize(1); return true; }
	box = RowArrow(3, -1);
	if (PtInRect(&box, pt)) { ApplyCacheLimit(-1); return true; }
	box = RowArrow(3, 1);
	if (PtInRect(&box, pt)) { ApplyCacheLimit(1); return true; }
	box = SettingsSwitch(kShowHiddenRow);
	if (PtInRect(&box, pt)) { ToggleHiddenFilter(false); return true; }
	box = SettingsSwitch(kHideSystemRow);
	if (PtInRect(&box, pt)) { ToggleHiddenFilter(true); return true; }
	for (int which = 0; which < 2; ++which)
	{
		box = MediaSwitch(which);
		if (PtInRect(&box, pt))
		{
			bool* flag = MediaAutoFlag(which);
			*flag = !*flag;
			SaveConfig();
			// 打开后立刻按当前目录判定一次，不用等下次进目录。
			if (*flag)
			{
				g.pendingAutoViewPath = g.path;
				ApplyAutoMediaView();
			}
			if (g.hwnd) InvalidateAll();
			return true;
		}
		for (int index = 0; index < 2; ++index)
		{
			box = MediaPill(which, index);
			if (PtInRect(&box, pt))
			{
				int mode = index == 0 ? ViewLargeIcon : ViewExtraLarge;
				int* target = MediaAutoMode(which);
				if (*target != mode)
				{
					*target = mode;
					SaveConfig();
					// 当前目录如果正走自动判定，换了目标就立刻重判一次。
					g.pendingAutoViewPath = g.path;
					ApplyAutoMediaView();
					if (g.hwnd) InvalidateAll();
				}
				return true;
			}
		}
	}
	return true;
}
