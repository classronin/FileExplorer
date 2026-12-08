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
		// 带子项的项右边要画 ">"，文字区多让出 18px（第 157 条）。
		int need = size.cx + (item.children.empty() ? S(58) : S(76));
		if (need > width) width = need;
	}

	int height = S(8);
	for (const PanelItem& item : items)
		height += item.separator ? S(9) : S(28);
	height += S(6);

	OpenPanel(PMenu);
	panel.items = items;
	panel.hover = -1;
	panel.subOpen = false;
	panel.subParent = -1;
	panel.subItems.clear();
	panel.subHover = -1;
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

void OpenSidebarMenu(const RECT& anchor, int tabIndex, int groupIndex)
{
	const bool hasTab = tabIndex >= 0 && tabIndex < (int)g.tabs.size();
	const bool hasGroup = groupIndex >= 0 && groupIndex < (int)g.tabGroups.size();
	panel.tabIndex = hasTab ? tabIndex : -1;
	panel.groupIndex = hasGroup ? groupIndex : -1;

	std::vector<PanelItem> items;
	if (hasGroup)
	{
		// 分组菜单（第 166 条）：组头不是标签，没有"备注/锁定"这些标签专属动作。
		items.push_back({ L"重命名分组", CmdRenameGroup, false, false });
		items.push_back({ L"关闭分组", CmdCloseGroup, false, false });
	}
	else if (hasTab)
	{
		// "备注"放第一位（第 154 条）：标签上最常改的就是它。
		items.push_back({ L"备注", CmdTabRemark, false, false });
		bool locked = g.tabs[tabIndex].locked;
		items.push_back({ locked ? L"解锁" : L"锁定", CmdTabLock, false, false });
		bool pathLocked = g.tabs[tabIndex].lockPath;
		items.push_back({ pathLocked ? L"解锁路径" : L"锁定路径", CmdTabLockPath, false, false });
	}

	// 分组动作自成一段：移入/移出 + 新建。
	if (hasTab)
	{
		const int group = g.tabs[tabIndex].group;
		if (!g.tabGroups.empty())
		{
			items.push_back({ L"", 0, false, true });
			if (group >= 0 && group < (int)g.tabGroups.size())
			{
				items.push_back({ L"移出分组", CmdUngroupTab, false, false });
			}
			else
			{
				PanelItem into;
				into.label = L"移入分组";
				for (int gi = 0; gi < (int)g.tabGroups.size(); ++gi)
					into.children.push_back({ g.tabGroups[gi].name, CmdMoveToGroup, false, false, true, gi });
				items.push_back(into);
			}
			items.push_back({ L"新建分组", CmdNewGroup, false, false });
		}
		else
		{
			items.push_back({ L"", 0, false, true });
			items.push_back({ L"新建分组", CmdNewGroup, false, false });
		}
	}

	items.push_back({ L"", 0, false, true });
	items.push_back({ L"新建标签", CmdTabNew, false, false });
	// "打开常用位置 >"贴着"新建标签"放（第 163 条）：两者都是"开一个新标签"，
	// 区别只是落点——一个是当前目录，一个是系统已知文件夹。
	// 名字不用"打开位置"：那句话在标签面板里更像"打开这个标签所在的位置"，容易被读成定位；
	// 也不用"快速访问"：那是资源管理器的侧栏词，这里只是一个子菜单。
	PanelItem places;
	places.label = L"打开常用位置";
	for (int id = 0; id < KnownPlaceCount(); ++id)
	{
		// 文件夹不存在（重定向失败/被删）就不给这一条，不留点了没反应的项。
		if (KnownPlacePath(id).empty()) continue;
		places.children.push_back({ KnownPlaceLabel(id), CmdOpenKnownFolder, false, false, true, id });
	}
	if (!places.children.empty()) items.push_back(places);
	if (hasGroup) items.push_back({ L"新建分组", CmdNewGroup, false, false });
	if (hasTab) items.push_back({ L"关闭标签", CmdTabClose, false, false });
	items.push_back({ L"", 0, false, true });
	items.push_back({ L"添加当前目录", CmdTabAddCurrent, false, false });
	OpenMenu(items, anchor, 1, panel.tabIndex);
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

	// 一级菜单的顺序按用户给的设计定死（第 162 条）：
	//   打开 / 打开方式 / 7-Zip / ─ / 剪切 复制 / ─ / 创建快捷方式 删除 重命名 /
	//   ─ / 在资源管理器中打开 / ─ / 新建 / 属性
	// "粘贴"不放在条目上：条目右键的"粘贴"只能解释成"粘到这一项里面"，
	// 那层语义既不属于资源管理器，也容易误操作；粘贴只留在空白处（见 OpenBackgroundMenu）。
	std::vector<PanelItem> items;
	items.push_back({ L"打开", CmdOpen, false, false });
	if (canNewTab) items.push_back({ L"打开新标签", CmdOpenNewTab, false, false });
	if (single && index >= 0 && index < (int)g.entries.size() && !g.entries[index].isDir &&
		!OpenWithExtForEntry(index).empty())
	{
		// "打开方式 >"：列出这个扩展名登记过的应用，末尾一条"添加应用…"（第 159 条）。
		// 原来那个贴着菜单右侧的独立面板（POpenWith）已经删掉，改走二级菜单。
		panel.openWithPath = g.entries[index].path;
		panel.openWithExt = OpenWithExtForEntry(index);
		PanelItem openWith;
		openWith.label = L"打开方式";
		for (int app : OpenWithAppsFor(panel.openWithExt))
			openWith.children.push_back({ g.openWith[app].name, CmdOpenWithApp, false, false, true, app });
		if (!openWith.children.empty())
			openWith.children.push_back({ L"", 0, false, true });
		openWith.children.push_back({ L"添加应用…", CmdOpenWithAdd, false, false });
		items.push_back(openWith);
	}

	// "设置为桌面背景"（第 165 条）：只对单张图片给。位置放在"打开方式"之后、"7-Zip"之前——
	// 它和"打开方式"同属"拿这张图做什么"这一类，和压缩包无关，别混进 7-Zip 那一组。
	if (single && index >= 0 && index < (int)g.entries.size() && !g.entries[index].isDir &&
		CanSetAsWallpaper(g.entries[index].name))
	{
		items.push_back({ L"设置为桌面背景", CmdSetWallpaper, false, false });
	}

	// 7-Zip（第 157 / 182 条）：
	//   单选：打开压缩包 / 解压到 "xxx\" / 添加到压缩包…
	//   多选：只留"添加到压缩包…"——另外两条的名字要写进菜单，多选时没有意义。
	// 没有 7zG.exe 就整组不出现，不给"灰条"——一组都点不动的灰行只是脏。
	std::vector<PanelItem> zipItems;
	if (!drives && selected > 0 && index >= 0 && index < (int)g.entries.size())
	{
		if (single)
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
		else if (ArchiveGuiReady())
		{
			zipItems.push_back({ L"添加到压缩包…", CmdArchiveAdd, false, false });
		}
	}
	if (!zipItems.empty())
	{
		// 和资源管理器一致：一级菜单只有 "7-Zip"，压上去向右展开那三条（第 157 条）。
		PanelItem group;
		group.label = L"7-Zip";
		group.children = zipItems;
		items.push_back(group);
	}

	items.push_back({ L"", 0, false, true });
	if (!drives)
	{
		// 顺序照资源管理器（Win10 中文版）：剪切在前、复制在后。
		items.push_back({ L"剪切", CmdCut, false, false });
		items.push_back({ L"复制", CmdCopy, false, false });
		items.push_back({ L"", 0, false, true });
		// "创建快捷方式"：对选中的那一项建 .lnk（第 162 条）。多选时灰掉。
		items.push_back({ L"创建快捷方式", CmdCreateShortcut, false, false, single });
		items.push_back({ L"删除", CmdDelete, false, false });
		items.push_back({ L"重命名", CmdRename, false, false, single });
		items.push_back({ L"", 0, false, true });
		items.push_back({ L"在资源管理器中打开", CmdOpenInExplorer, false, false });
		items.push_back({ L"", 0, false, true });
		// "新建 >"：和资源管理器一样收成二级菜单（第 158 条）。
		PanelItem createItem;
		createItem.label = L"新建";
		createItem.children.push_back({ L"新文件夹", CmdNewFolder, false, false });
		createItem.children.push_back({ L"MD 文件", CmdNewMarkdown, false, false });
		items.push_back(createItem);
	}
	items.push_back({ L"属性", CmdProperties, false, false });
	OpenMenu(items, anchor, 2, -1);
}

// 工具栏"终端 v"的下拉（第 184/186 条）：三条 shell，打勾的是当前默认；
// 选任意一条 = 设为默认 + 立刻按当前目录开一个（一次点击两件事）。
void OpenTerminalMenu(const RECT& anchor)
{
	std::vector<PanelItem> items;
	items.push_back({ TerminalLabel(0), CmdTerminalCmd, g.terminalKind == 0, false });
	items.push_back({ TerminalLabel(1), CmdTerminalPowerShell, g.terminalKind == 1, false });
	items.push_back({ TerminalLabel(2), CmdTerminalPwsh, g.terminalKind == 2, false });
	OpenMenu(items, anchor, 0, -1);
}

// 列表空白处右键：也是自绘菜单。以前这里走的是 Shell 的 IContextMenu
// （慢，还得跟着第三方扩展的脾气走），现在整条 Shell 菜单链已经删掉。
void OpenBackgroundMenu(const RECT& anchor)
{
	// 空白处菜单（第 162 条）：粘贴 / ─ / 在资源管理器中打开 / ─ / 新建 / ─ / 属性。
	// "刷新"整条删掉：F5 已经够用，重复一项只是多一个要维护的入口（用户明确要求移除）。
	const bool drives = DrivesView();
	std::vector<PanelItem> items;
	// 剪贴板空着就是灰的：这条命令此刻确实没有可粘的东西（第 162 条）。
	// 驱动器视图是虚拟目录，粘贴无处可落，同样灰掉。
	items.push_back({ L"粘贴", CmdPaste, false, false, !drives && !g.clip.empty() });
	items.push_back({ L"", 0, false, true });
	items.push_back({ L"在资源管理器中打开", CmdOpenInExplorer, false, false });
	items.push_back({ L"", 0, false, true });
	// 驱动器视图是虚拟目录：不能在这里新建目录。
	if (!drives)
	{
		PanelItem createItem;
		createItem.label = L"新建";
		createItem.children.push_back({ L"新文件夹", CmdNewFolder, false, false });
		createItem.children.push_back({ L"MD 文件", CmdNewMarkdown, false, false });
		items.push_back(createItem);
		items.push_back({ L"", 0, false, true });
	}
	// 驱动器视图没有"当前文件夹"可看属性，这一项灰掉而不是藏掉：
	// 菜单位置稳定，用户不会因为少一行去猜。
	items.push_back({ L"属性", CmdFolderProps, false, false, !drives });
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
static void DrawMenuItems(HDC dc, const std::vector<PanelItem>& items, const RECT& box, int hover)
{
	int y = box.top + S(4);
	for (int i = 0; i < (int)items.size(); ++i)
	{
		const PanelItem& item = items[i];
		if (item.separator)
		{
			Line(dc, box.left + S(10), y + S(4), box.right - S(10), y + S(4), g.cBorder);
			y += S(9);
			continue;
		}
		RECT row{ box.left + S(4), y, box.right - S(4), y + S(28) };
		if (item.enabled && hover == i)
			RoundFill(dc, row, S(3), g.cHover);

		RECT tick{ row.left + S(4), row.top, row.left + S(24), row.bottom };
		if (item.checked) DrawTick(dc, tick, g.cAccent);

		RECT text{ row.left + S(28), row.top, row.right - (item.children.empty() ? S(8) : S(24)), row.bottom };
		Text(dc, item.label, text, item.enabled ? g.cText : g.cDim, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
		if (!item.children.empty())
		{
			RECT arrow{ row.right - S(22), row.top, row.right - S(6), row.bottom };
			DrawChevronSmall(dc, arrow, 1, item.enabled ? g.cText : g.cDim);
		}
		y += S(28);
	}
}

void DrawMenu(HDC dc)
{
	DrawPanelFrame(dc, panel.rect);
	DrawMenuItems(dc, panel.items, panel.rect, panel.hover);
	if (panel.subOpen)
	{
		DrawPanelFrame(dc, panel.subRect);
		DrawMenuItems(dc, panel.subItems, panel.subRect, panel.subHover);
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

// ---------------------------------------------------------------------------
//  二级菜单（第 157 条）
// ---------------------------------------------------------------------------
static bool HasSubmenu(const PanelItem& item) { return !item.children.empty(); }

static int MenuItemsHeight(const std::vector<PanelItem>& items)
{
	int height = S(8);
	for (const PanelItem& item : items) height += item.separator ? S(9) : S(28);
	return height + S(6);
}

static int MenuItemsWidth(const std::vector<PanelItem>& items, int extra)
{
	int width = S(150);
	for (const PanelItem& item : items)
	{
		if (item.separator) continue;
		SIZE size = MeasureText(item.label, g.fontUi);
		int need = size.cx + extra;
		if (need > width) width = need;
	}
	return width;
}

void CloseSubmenu()
{
	if (!panel.subOpen) return;
	panel.subOpen = false;
	panel.subParent = -1;
	panel.subItems.clear();
	panel.subHover = -1;
	if (g.hwnd) InvalidateAll();
}

static void OpenSubmenu(int index)
{
	if (index < 0 || index >= (int)panel.items.size()) return;
	if (!HasSubmenu(panel.items[index])) return;
	RECT row = MenuRowRect(index);
	int width = MenuItemsWidth(panel.items[index].children, S(58));
	int height = MenuItemsHeight(panel.items[index].children);
	RECT client = ClientRect();
	// 贴父项右侧；右边放不下就翻到左边，和资源管理器一样。
	int x = row.right - S(2);
	if (x + width > client.right - S(6)) x = row.left - width + S(2);
	if (x < S(6)) x = S(6);
	int y = row.top - S(2);
	if (y + height > client.bottom - S(6)) y = client.bottom - height - S(6);
	if (y < S(6)) y = S(6);
	panel.subOpen = true;
	panel.subParent = index;
	panel.subItems = panel.items[index].children;
	panel.subHover = -1;
	panel.subRect = RECT{ x, y, x + width, y + height };
	if (g.hwnd) InvalidateAll();
}

static int SubmenuIndexAtY(int y)
{
	int top = panel.subRect.top + S(4);
	for (int i = 0; i < (int)panel.subItems.size(); ++i)
	{
		const PanelItem& item = panel.subItems[i];
		int height = item.separator ? S(9) : S(28);
		if (y >= top && y < top + height) return item.separator ? -1 : i;
		top += height;
	}
	return -1;
}

static bool InRectPt(const RECT& rc, POINT pt)
{
	return pt.x >= rc.left && pt.x < rc.right && pt.y >= rc.top && pt.y < rc.bottom;
}

// 菜单项执行；"打开方式"要在这里拦（需要这一行的位置）。
static void RunPanelCommand(int command, int param = -1);
static void ActivateMenuItem(int index)
{
	if (index < 0 || index >= (int)panel.items.size()) return;
	const PanelItem& item = panel.items[index];
	int command = item.command;
	bool enabled = item.enabled;
	ClosePanels();
	// 菜单关掉之后光标归我们：把系统可能留下的"程序启动中"直接换回箭头。
	SetCursor(LoadCursorW(nullptr, IDC_ARROW));
	if (!enabled) return;
	RunPanelCommand(command);
}

static void RunPanelCommand(int command, int param)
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
	// "打开方式 >"的两条：param 是 g.openWith 的下标，路径在开菜单时就存好了。
	if (command == CmdOpenWithApp)
	{
		LaunchWithApp(param, panel.openWithPath);
		return;
	}
	if (command == CmdOpenWithAdd)
	{
		AddOpenWithApp(panel.openWithExt, g.hwnd);
		return;
	}
	if (command == CmdOpenKnownFolder)
	{
		// 走和"打开新标签"同一条路：新标签落在那个目录，当前标签不动。
		const std::wstring path = KnownPlacePath(param);
		// 备注就写子菜单名：标签显示成 "桌面 Desktop"（第 164 条）。
		if (!path.empty()) OpenPathInNewTab(path, true, KnownPlaceLabel(param));
		return;
	}
	// 分组四条（第 166 条）。
	if (command == CmdNewGroup)
	{
		int source = panel.tabIndex;
		if (source < 0 || source >= (int)g.tabs.size()) source = g.tab;
		CreateTabGroup(source);
		return;
	}
	if (command == CmdRenameGroup)
	{
		if (panel.groupIndex >= 0) BeginTabGroupRename(panel.groupIndex);
		return;
	}
	if (command == CmdCloseGroup)
	{
		if (panel.groupIndex >= 0) CloseTabGroup(panel.groupIndex);
		return;
	}
	if (command == CmdMoveToGroup)
	{
		MoveTabToGroup(panel.tabIndex, param);
		return;
	}
	if (command == CmdUngroupTab)
	{
		MoveTabToGroup(panel.tabIndex, -1);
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
	bool inside = InRectPt(panel.rect, pt);
	int hover = inside ? MenuIndexAtY(pt.y) : -1;
	if (hover >= 0 && hover < (int)panel.items.size() && !panel.items[hover].enabled) hover = -1;
	panel.hover = hover;

	const bool inSub = panel.subOpen && InRectPt(panel.subRect, pt);
	if (inSub)
	{
		panel.subHover = SubmenuIndexAtY(pt.y);
		if (panel.subHover >= 0 && panel.subHover < (int)panel.subItems.size() &&
			!panel.subItems[panel.subHover].enabled)
			panel.subHover = -1;
	}
	else
	{
		panel.subHover = -1;
		// 压在带子项的那一项上就展开（同一项不重开，免得一路重排重画）。
		if (hover >= 0 && HasSubmenu(panel.items[hover]))
		{
			if (!panel.subOpen || panel.subParent != hover) OpenSubmenu(hover);
		}
		else if (panel.subOpen)
		{
			CloseSubmenu();
		}
	}
	if (g.hwnd) InvalidateAll();
}

// 按下：只记"按在哪一行"，不执行任何命令。
// 系统的菜单就是这样：按下只是选中，抬手才算选中完成（about-menus.md 的 ENTER 说明）；
// 我们以前在按下时直接起进程，鼠标还按着就把焦点交给了 7zFM，
// 系统那一下的"程序启动中"光标（箭头+小沙漏）就挂在我们窗口上没处收（第 160 条）。
bool MenuClickInside(POINT pt)
{
	panel.pressLevel = 0;
	panel.pressIndex = -1;
	if (panel.subOpen && InRectPt(panel.subRect, pt))
	{
		int index = SubmenuIndexAtY(pt.y);
		if (index < 0 || index >= (int)panel.subItems.size() || !panel.subItems[index].enabled) return true;
		panel.pressLevel = 2;
		panel.pressIndex = index;
		// 菜单自己抓鼠标：这样在菜单上按下、拖到窗口外面松手也能收到 WM_LBUTTONUP，
		// 不会留下"按着不放"的悬空状态（系统菜单同样是捕获鼠标的）。
		if (g.hwnd) SetCapture(g.hwnd);
		return true;
	}
	int index = MenuIndexAtY(pt.y);
	if (index < 0 || index >= (int)panel.items.size()) return true;
	if (!panel.items[index].enabled) return true;
	panel.pressLevel = 1;
	panel.pressIndex = index;
	if (g.hwnd) SetCapture(g.hwnd);
	return true;
}

bool MenuReleaseInside(POINT pt)
{
	int level = panel.pressLevel;
	int pressed = panel.pressIndex;
	panel.pressLevel = 0;
	panel.pressIndex = -1;
	if (GetCapture() == g.hwnd) ReleaseCapture();
	if (pressed < 0 || level == 0) return true;

	if (level == 2)
	{
		// 抬手必须还压在按下的那一行上，拖出去＝取消。
		if (!panel.subOpen || !InRectPt(panel.subRect, pt)) return true;
		int index = SubmenuIndexAtY(pt.y);
		if (index != pressed || index < 0 || index >= (int)panel.subItems.size()) return true;
		if (!panel.subItems[index].enabled) return true;
		int command = panel.subItems[index].command;
		int param = panel.subItems[index].param;
		ClosePanels();
		SetCursor(LoadCursorW(nullptr, IDC_ARROW));
		RunPanelCommand(command, param);
		return true;
	}

	int index = MenuIndexAtY(pt.y);
	if (index != pressed || index < 0 || index >= (int)panel.items.size()) return true;
	// 带子项的那一项：抬手只是把子菜单展开，不执行、也不关菜单。
	if (HasSubmenu(panel.items[index]))
	{
		OpenSubmenu(index);
		return true;
	}
	ActivateMenuItem(index);
	return true;
}

bool MenuKey(WPARAM vk)
{
	if (panel.subOpen)
	{
		int subCount = (int)panel.subItems.size();
		if (vk == VK_DOWN || vk == VK_UP)
		{
			int start = panel.subHover;
			for (int step = 0; step < subCount; ++step)
			{
				start += (vk == VK_DOWN) ? 1 : -1;
				if (start < 0) start = subCount - 1;
				if (start >= subCount) start = 0;
				if (!panel.subItems[start].separator && panel.subItems[start].enabled) { panel.subHover = start; break; }
			}
			if (g.hwnd) InvalidateAll();
			return true;
		}
		if (vk == VK_LEFT)
		{
			CloseSubmenu();
			return true;
		}
		if (vk == VK_RETURN && panel.subHover >= 0 && panel.subHover < subCount &&
			panel.subItems[panel.subHover].enabled)
		{
			int command = panel.subItems[panel.subHover].command;
			int param = panel.subItems[panel.subHover].param;
			ClosePanels();
			RunPanelCommand(command, param);
			return true;
		}
	}
	if ((vk == VK_RIGHT || vk == VK_RETURN) && panel.hover >= 0 &&
		panel.hover < (int)panel.items.size() && HasSubmenu(panel.items[panel.hover]))
	{
		OpenSubmenu(panel.hover);
		return true;
	}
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
