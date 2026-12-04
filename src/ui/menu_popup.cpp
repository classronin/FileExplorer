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

void OpenMenu(const std::vector<PanelItem>& items, const RECT& anchor, int source, int tabIndex)
{
	int width = S(150);
	for (const PanelItem& item : items)
	{
		if (item.separator) continue;
		SIZE size = MeasureText(item.label, g.fontUi);
		int need = size.cx + S(58);
		if (need > width) width = need;
	}

	int height = S(8);
	for (const PanelItem& item : items)
		height += item.separator ? S(9) : S(28);
	height += S(6);

	OpenPanel(PMenu);
	panel.items = items;
	panel.hover = -1;
	panel.source = source;
	panel.tabIndex = tabIndex;
	PlacePanel(width, height, anchor);
	if (g.hwnd) InvalidateAll();
}

static int AddressRowH() { return S(28); }
static int AddressContentH() { return (int)panel.addressEntries.size() * AddressRowH() + S(8); }
static int AddressInnerH() { return (std::max)(0, (int)(panel.rect.bottom - panel.rect.top) - S(8)); }
static int AddressMaxScroll()
{
	return (std::max)(0, AddressContentH() - AddressInnerH());
}

void OpenAddressContents(const std::wstring& path, const RECT& anchor)
{
	if (path.empty()) return;

	std::vector<Entry> entries = ScanDirectory(path);
	ResolveEntryIcons(entries);

	OpenPanel(PAddress);
	panel.source = 4;
	panel.tabIndex = -1;
	panel.addressEntries = std::move(entries);
	panel.addressScroll = 0;
	panel.hover = -1;
	panel.hoverRow = -1;
	panel.items.clear();

	int maxLabel = 0;
	for (const Entry& entry : panel.addressEntries)
	{
		SIZE size = MeasureText(entry.name, g.fontUi);
		if (size.cx > maxLabel) maxLabel = size.cx;
		panel.items.push_back({ entry.name, (int)panel.items.size(), false, false });
	}

	if (panel.items.empty())
	{
		panel.items.push_back({ L"此文件夹为空", -1, false, false });
	}

	int width = (std::max)(S(240), maxLabel + S(64));
	if (width > S(560)) width = S(560);

	int content = (std::max)(S(36), AddressContentH());
	RECT client = ClientRect();
	int maxHeight = client.bottom - S(16);
	if (maxHeight < S(84)) maxHeight = S(84);
	if (maxHeight > S(420)) maxHeight = S(420);
	int height = (std::min)(content, maxHeight);

	PlacePanel(width, height, anchor);
	if (g.hwnd) InvalidateAll();
}
void OpenViewMenu(const RECT& anchor)
{
	// 驱动器视图没有"视图"概念：五个视图项置灰（command = -1，菜单自身按禁用绘制并不响应点击），
	// 只留"刷新"可用。
	const bool drives = DrivesView();
	auto viewItem = [drives](const wchar_t* label, int command, bool checked)
	{
		return PanelItem{ label, drives ? -1 : command, checked && !drives, false };
	};
	std::vector<PanelItem> items;
	items.push_back(viewItem(L"超大图标", CmdViewExtraLarge, g.view == ViewExtraLarge));
	items.push_back(viewItem(L"大图标", CmdViewLarge, g.view == ViewLargeIcon));
	items.push_back(viewItem(L"中图标", CmdViewMedium, g.view == ViewMediumIcon));
	items.push_back(viewItem(L"列表", CmdViewList, g.view == ViewList));
	items.push_back(viewItem(L"详细信息", CmdViewDetails, g.view == ViewDetails));
	items.push_back({ L"", 0, false, true });
	items.push_back({ L"刷新", CmdRefresh, false, false });
	OpenMenu(items, anchor, 0, -1);
}

void OpenSidebarMenu(const RECT& anchor, int tabIndex)
{
	std::vector<PanelItem> items;
	if (tabIndex >= 0 && tabIndex < (int)g.tabs.size())
	{
		// "备注"放第一位（第 154 条）：标签上最常改的就是它。
		items.push_back({ L"备注", CmdTabRemark, false, false });
		bool locked = g.tabs[tabIndex].locked;
		items.push_back({ locked ? L"解锁" : L"锁定", CmdTabLock, false, false });
		bool pathLocked = g.tabs[tabIndex].lockPath;
		items.push_back({ pathLocked ? L"解锁路径" : L"锁定路径", CmdTabLockPath, false, false });
	}
	items.push_back({ L"新建标签", CmdTabNew, false, false });
	if (tabIndex >= 0 && tabIndex < (int)g.tabs.size())
		items.push_back({ L"关闭标签", CmdTabClose, false, false });
	items.push_back({ L"", 0, false, true });
	items.push_back({ L"添加当前目录", CmdTabAddCurrent, false, false });
	OpenMenu(items, anchor, 1, tabIndex);
}

void OpenListMenu(const RECT& anchor)
{
	// 这是唯一的条目右键菜单：不再构建 Shell 的 IContextMenu
	// （那一步是右键最慢的地方，还得跟着第三方扩展的脾气走）。
	// 自己的动词放这里，冷门/第三方动作统一走最后一条"在资源管理器中打开"。
	const bool drives = DrivesView();
	int index = g.lead;
	if (index < 0 || index >= (int)g.entries.size() || !IsSelected(index))
	{
		index = -1;
		for (size_t i = 0; i < g.sel.size(); ++i)
		{
			if (g.sel[i]) { index = (int)i; break; }
		}
	}
	int selected = 0;
	for (size_t i = 0; i < g.sel.size(); ++i)
	{
		if (g.sel[i]) ++selected;
	}
	bool single = index >= 0 && selected <= 1;
	bool canNewTab = false;
	if (index >= 0 && index < (int)g.entries.size())
	{
		std::wstring dir;
		canNewTab = NewTabTargetDir(g.entries[index].path, g.entries[index].isDir, dir) &&
			_wcsicmp(dir.c_str(), g.path.c_str()) != 0;
	}

	std::vector<PanelItem> items;
	items.push_back({ L"打开", CmdOpen, false, false });
	if (canNewTab) items.push_back({ L"打开新标签", CmdOpenNewTab, false, false });
	if (single && index >= 0 && index < (int)g.entries.size() && !g.entries[index].isDir &&
		!OpenWithExtForEntry(index).empty())
		items.push_back({ L"打开方式", CmdOpenWith, false, false });
	items.push_back({ L"", 0, false, true });
	if (!drives)
	{
		items.push_back({ L"复制", CmdCopy, false, false });
		items.push_back({ L"剪切", CmdCut, false, false });
		items.push_back({ L"粘贴", CmdPaste, false, false, !g.clip.empty() });
		items.push_back({ L"", 0, false, true });
		items.push_back({ L"删除", CmdDelete, false, false });
		items.push_back({ L"重命名", CmdRename, false, false, single });
		items.push_back({ L"新建目录", CmdNewFolder, false, false });
		items.push_back({ L"", 0, false, true });
	}
	items.push_back({ L"属性", CmdProperties, false, false });

	// 7-Zip 三条：只对单选生效（名字要写进菜单）。没有 7zG.exe 就整组不出现，
	// 不给"灰条"——一组都点不动的灰行只是脏。
	std::vector<PanelItem> zipItems;
	if (single && index >= 0 && index < (int)g.entries.size() && !drives)
	{
		const Entry& entry = g.entries[index];
		bool needExtract = !entry.isDir && ArchiveCanExtract(entry.name);
		if (needExtract && ArchiveFmReady())
			zipItems.push_back({ L"打开压缩包", CmdArchiveOpen, false, false });
		if (needExtract && ArchiveGuiReady())
			zipItems.push_back({ L"解压到 \"" + ArchiveExtractFolderName(entry.name) + L"\\\"", CmdArchiveExtract, false, false });
		if (ArchiveGuiReady())
			zipItems.push_back({ L"添加到压缩包…", CmdArchiveAdd, false, false });
	}
	if (!zipItems.empty())
	{
		items.push_back({ L"", 0, false, true });
		items.insert(items.end(), zipItems.begin(), zipItems.end());
	}

	items.push_back({ L"", 0, false, true });
	items.push_back({ L"在资源管理器中打开", CmdOpenInExplorer, false, false });
	OpenMenu(items, anchor, 2, -1);
}

// 列表空白处右键：也是自绘菜单。以前这里走的是 Shell 的 IContextMenu
// （慢，还得跟着第三方扩展的脾气走），现在整条 Shell 菜单链已经删掉。
void OpenBackgroundMenu(const RECT& anchor)
{
	std::vector<PanelItem> items;
	items.push_back({ L"刷新", CmdRefresh, false, false });
	// 驱动器视图是虚拟目录：不能在这里新建目录，也没有"属性"可看。
	if (!DrivesView())
	{
		items.push_back({ L"新建目录", CmdNewFolder, false, false });
		items.push_back({ L"", 0, false, true });
		items.push_back({ L"属性", CmdFolderProps, false, false });
		items.push_back({ L"", 0, false, true });
		items.push_back({ L"在资源管理器中打开", CmdOpenInExplorer, false, false });
	}
	OpenMenu(items, anchor, 6, -1);
}

void OpenDetailsHeaderMenu(const RECT& anchor)
{
	std::vector<PanelItem> items;
	items.push_back({ L"大小", CmdColSize, g.detailsShowSize, false });
	items.push_back({ L"修改日期", CmdColDate, g.detailsShowDate, false });
	items.push_back({ L"分辨率", CmdColResolution, g.detailsShowRes, false });
	items.push_back({ L"时长", CmdColDuration, g.detailsShowDuration, false });
	OpenMenu(items, anchor, 5, -1);
}
// ---------------------------------------------------------------------------
//  打开方式（POpenWith）：贴着右键菜单项右侧展开的一列，带滚动、带删除 ×
// ---------------------------------------------------------------------------
static int OpenWithRowH(const OpenWithRow& row) { return row.separator ? S(9) : S(28); }

static int OpenWithContentH()
{
	int height = S(8);
	for (const OpenWithRow& row : panel.openWithRows) height += OpenWithRowH(row);
	return height;
}

static int OpenWithMaxH()
{
	RECT client = ClientRect();
	int limit = client.bottom * 3 / 5;
	if (limit < S(140)) limit = S(140);
	return limit;
}

static void OpenWithLayout();
static void RebuildOpenWithRows();

static int OpenWithRowAt(int y)
{
	int top = panel.openWithRect.top + S(4) - panel.openWithScroll;
	for (int i = 0; i < (int)panel.openWithRows.size(); ++i)
	{
		int height = OpenWithRowH(panel.openWithRows[i]);
		if (y >= top && y < top + height) return panel.openWithRows[i].separator ? -1 : i;
		top += height;
	}
	return -1;
}

static void OpenWithLayout()
{
	RECT client = ClientRect();
	int width = S(180);
	HDC dc = GetDC(g.hwnd);
	if (dc)
	{
		HGDIOBJ old = SelectObject(dc, g.fontUi);
		for (const OpenWithRow& row : panel.openWithRows)
		{
			if (row.separator || row.label.empty()) continue;
			SIZE size{};
			if (GetTextExtentPoint32W(dc, row.label.c_str(), (int)row.label.size(), &size) &&
				size.cx + S(76) > width)
				width = size.cx + S(76);
		}
		SelectObject(dc, old);
		ReleaseDC(g.hwnd, dc);
	}
	if (width > S(460)) width = S(460);

	int content = OpenWithContentH();
	int height = content;
	int limit = OpenWithMaxH();
	if (height > limit) height = limit;

	RECT anchor = panel.openWithAnchor;
	int left = anchor.right - S(2);
	int top = anchor.top - S(4);
	if (left + width > client.right - S(6)) left = anchor.left - width + S(2);
	if (left < S(6)) left = S(6);
	if (left + width > client.right - S(6)) left = client.right - width - S(6);
	if (top + height > client.bottom - S(6)) top = client.bottom - height - S(6);
	if (top < S(6)) top = S(6);

	panel.openWithRect = RECT{ left, top, left + width, top + height };
	panel.rect = panel.openWithRect;

	int maxScroll = content - height;
	if (maxScroll < 0) maxScroll = 0;
	if (panel.openWithScroll > maxScroll) panel.openWithScroll = maxScroll;
	if (panel.openWithScroll < 0) panel.openWithScroll = 0;
}

void OpenOpenWithPanel(const RECT& anchor, int entryIndex)
{
	if (entryIndex < 0 || entryIndex >= (int)g.entries.size()) return;
	const Entry entry = g.entries[entryIndex];
	std::wstring ext = OpenWithExtForEntry(entryIndex);
	if (ext.empty()) return;   // 目录没有"打开方式"

	panel.openWithAnchor = anchor;
	panel.openWithEntry = entryIndex;
	panel.openWithPath = entry.path;
	panel.openWithExt = ext;
	panel.openWithHover = -1;
	panel.openWithHotClose = -1;
	panel.openWithScroll = 0;
	RebuildOpenWithRows();
	OpenWithLayout();
	OpenPanel(POpenWith);
	if (g.hwnd) InvalidateAll();
}

static void RebuildOpenWithRows()
{
	panel.openWithRows.clear();
	for (int app : OpenWithAppsFor(panel.openWithExt))
	{
		OpenWithRow row;
		row.label = g.openWith[app].name;
		row.app = app;
		panel.openWithRows.push_back(row);
	}

	OpenWithRow separator;
	separator.separator = true;
	panel.openWithRows.push_back(separator);

	OpenWithRow add;
	add.label = L"添加应用…";
	add.action = 1;
	panel.openWithRows.push_back(add);
}

void DrawOpenWith(HDC dc)
{
	RECT rect = panel.openWithRect;
	DrawPanelFrame(dc, rect);

	RECT inner = rect;
	inner.left += S(2);
	inner.right -= S(2);
	int saved = SaveDC(dc);
	IntersectClipRect(dc, inner.left, inner.top, inner.right, inner.bottom);

	int y = rect.top + S(4) - panel.openWithScroll;
	for (int i = 0; i < (int)panel.openWithRows.size(); ++i)
	{
		const OpenWithRow& row = panel.openWithRows[i];
		int height = OpenWithRowH(row);
		if (row.separator)
		{
			if (y + height > rect.top + S(4) && y < rect.bottom - S(4))
				Line(dc, rect.left + S(10), y + S(4), rect.right - S(10), y + S(4), g.cBorder);
			y += height;
			continue;
		}

		RECT box{ rect.left + S(4), y, rect.right - S(4), y + height };
		if (panel.openWithHover == i && row.app >= 0)
			RoundFill(dc, box, S(3), g.cHover);

		RECT close{ box.right - S(24), box.top, box.right, box.bottom };
		if (panel.openWithHotClose == i && row.app >= 0)
			RoundFill(dc, close, S(3), g.cHover);

		int reserved = row.app >= 0 ? S(30) : S(10);
		RECT text{ box.left + S(12), box.top, box.right - reserved, box.bottom };
		bool actionRow = row.action != 0;
		Text(dc, row.label, text, actionRow ? g.cDim : g.cText, g.fontUi,
			DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

		// 每一行应用右侧一个 ×：任何能加的东西必须能删。
		if (row.app >= 0)
		{
			int cx = close.left + (close.right - close.left) / 2;
			int cy = close.top + (close.bottom - close.top) / 2;
			int arm = S(4);
			COLORREF color = panel.openWithHotClose == i ? g.cText : g.cDim;
			Line(dc, cx - arm, cy - arm, cx + arm, cy + arm, color);
			Line(dc, cx + arm, cy - arm, cx - arm, cy + arm, color);
		}
		y += height;
	}
	RestoreDC(dc, saved);

	if (OpenWithContentH() > (rect.bottom - rect.top))
	{
		// 有滚动时画一条细指示条，避免"下面的应用看不见"。
		int track = rect.bottom - rect.top - S(8);
		int content = OpenWithContentH();
		int barH = track * (rect.bottom - rect.top) / content;
		if (barH < S(20)) barH = S(20);
		int travel = track - barH;
		int maxScroll = content - (rect.bottom - rect.top);
		int offset = maxScroll <= 0 ? 0 : panel.openWithScroll * travel / maxScroll;
		RECT bar{ rect.right - S(5), rect.top + S(4) + offset, rect.right - S(3),
			rect.top + S(4) + offset + barH };
		RoundFill(dc, bar, S(1), Mix(g.cSurface, g.cText, 40));
	}
}

void OpenWithMouseMove(POINT pt)
{
	int index = OpenWithRowAt(pt.y);
	panel.openWithHover = index;
	int hotClose = -1;
	if (index >= 0)
	{
		RECT rect = panel.openWithRect;
		if (pt.x >= rect.right - S(28)) hotClose = index;
	}
	panel.openWithHotClose = hotClose;
	if (g.hwnd) InvalidateAll();
}

bool OpenWithClick(POINT pt)
{
	RECT rect = panel.openWithRect;
	if (pt.x < rect.left || pt.x >= rect.right || pt.y < rect.top || pt.y >= rect.bottom)
	{
		ClosePanels();
		return true;
	}

	int index = OpenWithRowAt(pt.y);
	if (index < 0) return true;

	OpenWithRow row = panel.openWithRows[index];
	std::wstring path = panel.openWithPath;
	std::wstring ext = panel.openWithExt;
	bool onClose = pt.x >= rect.right - S(28);

	if (row.app >= 0)
	{
		if (onClose)
		{
			RemoveOpenWithApp(row.app);
			RebuildOpenWithRows();
			panel.openWithHover = -1;
			panel.openWithHotClose = -1;
			panel.openWithScroll = 0;
			OpenWithLayout();
			if (g.hwnd) InvalidateAll();
			return true;
		}
		ClosePanels();
		LaunchWithApp(row.app, path);
		return true;
	}

	if (row.action == 1)
	{
		bool had = AddOpenWithApp(ext, g.hwnd);
		if (had)
		{
			RebuildOpenWithRows();
			panel.openWithHover = -1;
			panel.openWithHotClose = -1;
			panel.openWithScroll = 0;
			OpenWithLayout();
			if (g.hwnd) InvalidateAll();
			return true;
		}
		ClosePanels();
		if (g.hwnd) InvalidateAll();
		return true;
	}

	return true;
}

bool OpenWithKey(WPARAM vk)
{
	int count = (int)panel.openWithRows.size();
	if (count == 0) return true;
	if (vk == VK_DOWN || vk == VK_UP)
	{
		int start = panel.openWithHover;
		for (int step = 0; step < count; ++step)
		{
			start += (vk == VK_DOWN) ? 1 : -1;
			if (start < 0) start = count - 1;
			if (start >= count) start = 0;
			if (!panel.openWithRows[start].separator)
			{
				panel.openWithHover = start;
				break;
			}
		}
		if (g.hwnd) InvalidateAll();
		return true;
	}
	if (vk == VK_RETURN && panel.openWithHover >= 0 && panel.openWithHover < count)
	{
		OpenWithRow row = panel.openWithRows[panel.openWithHover];
		std::wstring path = panel.openWithPath;
		std::wstring ext = panel.openWithExt;
		if (row.app >= 0)
		{
			ClosePanels();
			LaunchWithApp(row.app, path);
		}
		else if (row.action == 1)
		{
			if (AddOpenWithApp(ext, g.hwnd))
			{
				RebuildOpenWithRows();
				OpenWithLayout();
				if (g.hwnd) InvalidateAll();
			}
			else
			{
				ClosePanels();
			}
		}
		return true;
	}
	return false;
}

void OpenWithWheel(int delta)
{
	int content = OpenWithContentH();
	int view = panel.openWithRect.bottom - panel.openWithRect.top;
	int maxScroll = content - view;
	if (maxScroll <= 0) return;
	panel.openWithScroll -= delta / WHEEL_DELTA * S(28);
	if (panel.openWithScroll > maxScroll) panel.openWithScroll = maxScroll;
	if (panel.openWithScroll < 0) panel.openWithScroll = 0;
	panel.openWithHover = -1;
	panel.openWithHotClose = -1;
	if (g.hwnd) InvalidateAll();
}

void DrawMenu(HDC dc)
{
	DrawPanelFrame(dc, panel.rect);
	int y = panel.rect.top + S(4);
	for (int i = 0; i < (int)panel.items.size(); ++i)
	{
		const PanelItem& item = panel.items[i];
		if (item.separator)
		{
			Line(dc, panel.rect.left + S(10), y + S(4), panel.rect.right - S(10), y + S(4), g.cBorder);
			y += S(9);
			continue;
		}
		RECT row{ panel.rect.left + S(4), y, panel.rect.right - S(4), y + S(28) };
		if (item.enabled && panel.hover == i)
			RoundFill(dc, row, S(3), g.cHover);

		RECT tick{ row.left + S(4), row.top, row.left + S(24), row.bottom };
		if (item.checked) DrawTick(dc, tick, g.cAccent);

		RECT text{ row.left + S(28), row.top, row.right - S(8), row.bottom };
		Text(dc, item.label, text, item.enabled ? g.cText : g.cDim, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
		y += S(28);
	}
}

static void DrawAddressIcon(HDC dc, const Entry& entry, RECT box)
{
	HIMAGELIST list = SmallIcons();
	if (!list) return;
	int cx = 0;
	int cy = 0;
	ImageList_GetIconSize(list, &cx, &cy);
	int x = box.left + ((box.right - box.left) - cx) / 2;
	int y = box.top + ((box.bottom - box.top) - cy) / 2;
	ImageList_DrawEx(list, entry.icon, dc, x, y, 0, 0, CLR_NONE, CLR_NONE, ILD_TRANSPARENT);
	// 地址栏下拉里遇到 junction 也要有箭头。
	RECT iconBox{ x, y, x + cx, y + cy };
	DrawEntryIconOverlay(dc, entry, cx, iconBox);
}

void DrawAddressPopup(HDC dc)
{
	DrawPanelFrame(dc, panel.rect);
	int scroll = panel.addressScroll;
	int maxScroll = AddressMaxScroll();
	bool scrolled = maxScroll > 0;
	int innerTop = panel.rect.top + S(4);
	int innerBottom = panel.rect.bottom - S(4);
	int innerRight = panel.rect.right - S(4) - (scrolled ? S(9) : 0);
	int rowHeight = AddressRowH();

	int saved = SaveDC(dc);
	IntersectClipRect(dc, panel.rect.left + S(4), innerTop, innerRight, innerBottom);
	int y = innerTop - scroll;
	for (int i = 0; i < (int)panel.items.size(); ++i)
	{
		RECT row{ panel.rect.left + S(4), y, innerRight, y + rowHeight };
		if (row.bottom > innerTop && row.top < innerBottom)
		{
			if (panel.hover == i && panel.items[i].command >= 0)
				RoundFill(dc, row, S(3), g.cHover);

			RECT iconBox{ row.left + S(4), row.top, row.left + S(24), row.bottom };
			if (i < (int)panel.addressEntries.size())
				DrawAddressIcon(dc, panel.addressEntries[i], iconBox);

			RECT text{ row.left + S(30), row.top, row.right - S(6), row.bottom };
			COLORREF color = panel.items[i].command >= 0 ? g.cText : g.cDim;
			Text(dc, panel.items[i].label, text, color, g.fontUi,
				DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
		}
		y += rowHeight;
	}
	RestoreDC(dc, saved);

	if (scrolled)
	{
		RECT track{ panel.rect.right - S(10), panel.rect.top + S(4), panel.rect.right - S(2), panel.rect.bottom - S(4) };
		Fill(dc, track, Mix(g.cSurface, g.cBorder, 35));
		int innerHeight = AddressInnerH();
		int trackHeight = track.bottom - track.top;
		int thumbHeight = (std::max)(S(24), innerHeight * innerHeight / (std::max)(1, AddressContentH()));
		if (thumbHeight > trackHeight) thumbHeight = trackHeight;
		int offset = maxScroll > 0 ? scroll * (trackHeight - thumbHeight) / maxScroll : 0;
		RoundFill(dc, RECT{ track.left + S(1), track.top + offset + S(1), track.right - S(1), track.top + offset + thumbHeight - S(1) },
			S(3), Mix(g.cDim, g.cAccent, 30));
	}
}


// ---------------------------------------------------------------------------
//  Shell 右键菜单（内容来自 IContextMenu，绘制为自绘）
// ---------------------------------------------------------------------------
static int MenuIndexAtY(int y)
{
	int top = panel.rect.top + S(4);
	for (int i = 0; i < (int)panel.items.size(); ++i)
	{
		const PanelItem& item = panel.items[i];
		int height = item.separator ? S(9) : S(28);
		if (y >= top && y < top + height) return item.separator ? -1 : i;
		top += height;
	}
	return -1;
}

// 某一行的矩形：打开"打开方式"时要拿这条的位置去贴右侧展开。
static RECT MenuRowRect(int index)
{
	int top = panel.rect.top + S(4);
	for (int i = 0; i < index && i < (int)panel.items.size(); ++i)
		top += panel.items[i].separator ? S(9) : S(28);
	int height = S(28);
	if (index >= 0 && index < (int)panel.items.size() && panel.items[index].separator) height = S(9);
	return RECT{ panel.rect.left, top, panel.rect.right, top + height };
}

// 菜单项执行；"打开方式"要在这里拦（需要这一行的位置）。
static void RunPanelCommand(int command);
static void ActivateMenuItem(int index)
{
	if (index < 0 || index >= (int)panel.items.size()) return;
	const PanelItem& item = panel.items[index];
	int command = item.command;
	bool enabled = item.enabled;
	RECT row = MenuRowRect(index);
	int lead = g.lead;
	ClosePanels();
	if (!enabled) return;
	if (command == CmdOpenWith) OpenOpenWithPanel(row, lead);
	else RunPanelCommand(command);
}

static void RunPanelCommand(int command)
{
	if (panel.source == 3)
	{
		if (command == 1) EditCopy(true);
		else if (command == 2) EditCopy(false);
		else if (command == 3) EditPaste();
		else if (command == 4) EditSelectAll();
		else if (command == 5) SetClipboardText(g.path);
		return;
	}
	if (panel.source == 5)
	{
		if (command == CmdColSize) g.detailsShowSize = !g.detailsShowSize;
		else if (command == CmdColDate) g.detailsShowDate = !g.detailsShowDate;
		else if (command == CmdColResolution) g.detailsShowRes = !g.detailsShowRes;
		else if (command == CmdColDuration) g.detailsShowDuration = !g.detailsShowDuration;
		g.listLayoutValid = false;
		SaveConfig();
		if (g.hwnd) InvalidateAll();
		return;
	}
	if (command == CmdTabRemark)
	{
		if (panel.tabIndex >= 0 && panel.tabIndex < (int)g.tabs.size()) BeginTabRemark(panel.tabIndex);
		return;
	}
	if (command == CmdTabLock)
	{
		if (panel.tabIndex >= 0 && panel.tabIndex < (int)g.tabs.size())
		{
			g.tabs[panel.tabIndex].locked = !g.tabs[panel.tabIndex].locked;
			SaveSession();
			if (g.hwnd) InvalidateAll();
		}
		return;
	}
	if (command == CmdTabLockPath)
	{
		if (panel.tabIndex >= 0 && panel.tabIndex < (int)g.tabs.size())
		{
			g.tabs[panel.tabIndex].lockPath = !g.tabs[panel.tabIndex].lockPath;
			SaveSession();
			if (g.hwnd) InvalidateAll();
		}
		return;
	}
	if (command == CmdTabClose)
	{
		CloseTab(panel.tabIndex);
		return;
	}
	RunCommand(command);
}

void MenuMouseMove(POINT pt)
{
	bool inside = pt.x >= panel.rect.left && pt.x < panel.rect.right &&
		pt.y >= panel.rect.top && pt.y < panel.rect.bottom;
	int hover = inside ? MenuIndexAtY(pt.y) : -1;
	if (hover >= 0 && hover < (int)panel.items.size() && !panel.items[hover].enabled) hover = -1;
	panel.hover = hover;
	if (g.hwnd) InvalidateAll();
}

bool MenuClickInside(POINT pt)
{
	int index = MenuIndexAtY(pt.y);
	if (index >= 0 && index < (int)panel.items.size())
	{
		if (!panel.items[index].enabled)
		{
			ClosePanels();
			return true;
		}
		ActivateMenuItem(index);
	}
	return true;
}

bool MenuKey(WPARAM vk)
{
	int count = (int)panel.items.size();
	if (vk == VK_DOWN || vk == VK_UP)
	{
		int start = panel.hover;
		for (int step = 0; step < count; ++step)
		{
			start += (vk == VK_DOWN) ? 1 : -1;
			if (start < 0) start = count - 1;
			if (start >= count) start = 0;
			if (!panel.items[start].separator && panel.items[start].enabled) { panel.hover = start; break; }
		}
		if (g.hwnd) InvalidateAll();
		return true;
	}
	if (vk == VK_RETURN && panel.hover >= 0 && panel.hover < count)
	{
		if (panel.items[panel.hover].enabled) ActivateMenuItem(panel.hover);
		else ClosePanels();
	}
	return true;
}

static int AddressIndexAt(POINT pt)
{
	if (pt.x < panel.rect.left + S(4) || pt.x >= panel.rect.right - S(4)) return -1;
	int top = panel.rect.top + S(4);
	int bottom = panel.rect.bottom - S(4);
	if (pt.y < top || pt.y >= bottom) return -1;
	if (AddressMaxScroll() > 0 && pt.x >= panel.rect.right - S(12)) return -1;
	int index = (pt.y - top + panel.addressScroll) / AddressRowH();
	if (index < 0 || index >= (int)panel.items.size()) return -1;
	return index;
}

static void AddressEnsureVisible(int index)
{
	int top = index * AddressRowH();
	int bottom = top + AddressRowH();
	int view = AddressInnerH();
	if (top < panel.addressScroll) panel.addressScroll = top;
	else if (bottom > panel.addressScroll + view) panel.addressScroll = bottom - view;
	int maxScroll = AddressMaxScroll();
	if (panel.addressScroll < 0) panel.addressScroll = 0;
	if (panel.addressScroll > maxScroll) panel.addressScroll = maxScroll;
}

static void OpenAddressEntry(int index)
{
	if (index < 0 || index >= (int)panel.addressEntries.size()) return;
	Entry entry = panel.addressEntries[index];
	ClosePanels();
	if (entry.isDir) NavigateTo(entry.path, true);
	else OpenPathShell(entry.path);
}

void AddressMouseMove(POINT pt)
{
	panel.hover = AddressIndexAt(pt);
	if (g.hwnd) InvalidateAll();
}

bool AddressClick(POINT pt)
{
	int maxScroll = AddressMaxScroll();
	if (maxScroll > 0)
	{
		RECT track{ panel.rect.right - S(10), panel.rect.top + S(4), panel.rect.right - S(2), panel.rect.bottom - S(4) };
		if (pt.x >= track.left && pt.x < track.right && pt.y >= track.top && pt.y < track.bottom)
		{
			int inner = AddressInnerH();
			panel.addressScroll += pt.y < track.top + (track.bottom - track.top) / 2 ? -inner : inner;
			if (panel.addressScroll < 0) panel.addressScroll = 0;
			if (panel.addressScroll > maxScroll) panel.addressScroll = maxScroll;
			if (g.hwnd) InvalidateAll();
			return true;
		}
	}

	int index = AddressIndexAt(pt);
	if (index >= 0 && index < (int)panel.items.size() && panel.items[index].command >= 0)
		OpenAddressEntry(index);
	return true;
}

bool AddressKey(WPARAM vk)
{
	int count = (int)panel.items.size();
	if (vk == VK_DOWN || vk == VK_UP)
	{
		if (count <= 0) return true;
		int next = panel.hover;
		if (next < 0) next = vk == VK_DOWN ? 0 : count - 1;
		else next += vk == VK_DOWN ? 1 : -1;
		if (next < 0) next = count - 1;
		if (next >= count) next = 0;
		panel.hover = next;
		AddressEnsureVisible(next);
		if (g.hwnd) InvalidateAll();
		return true;
	}
	if (vk == VK_HOME || vk == VK_END)
	{
		if (count > 0)
		{
			panel.hover = vk == VK_HOME ? 0 : count - 1;
			AddressEnsureVisible(panel.hover);
			if (g.hwnd) InvalidateAll();
		}
		return true;
	}
	if (vk == VK_RETURN && panel.hover >= 0 && panel.hover < count)
	{
		int index = panel.hover;
		OpenAddressEntry(index);
	}
	return true;
}

void AddressWheel(int delta)
{
	if (AddressMaxScroll() <= 0) return;
	panel.addressScroll -= delta * S(84) / WHEEL_DELTA;
	int maxScroll = AddressMaxScroll();
	if (panel.addressScroll < 0) panel.addressScroll = 0;
	if (panel.addressScroll > maxScroll) panel.addressScroll = maxScroll;
	if (g.hwnd) InvalidateAll();
}
