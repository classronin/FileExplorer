#include "app/window_input.h"
#include "ui/pane.h"
#include "app/window_input_internal.h"
#include "app/app.h"
#include "core/model.h"
#include "platform/platform.h"
#include "filesystem/filesystem.h"
#include "navigation/navigation.h"
#include "ui/ui.h"
#include "ui/popup_state.h"
#include "shell/drag_source.h"

#include <windowsx.h>

#include <algorithm>

static bool InRect(const RECT& rect, POINT pt)
{
	return pt.x >= rect.left && pt.x < rect.right && pt.y >= rect.top && pt.y < rect.bottom;
}

int WindowDpi(HWND hwnd)
{
	typedef UINT (WINAPI* GetDpiForWindowFn)(HWND);
	static GetDpiForWindowFn proc = nullptr;
	static bool loaded = false;
	if (!loaded)
	{
		loaded = true;
		HMODULE user32 = GetModuleHandleW(L"user32.dll");
		if (user32) proc = (GetDpiForWindowFn)GetProcAddress(user32, "GetDpiForWindow");
	}
	if (proc)
	{
		UINT dpi = proc(hwnd);
		if (dpi) return (int)dpi;
	}
	HDC dc = GetDC(hwnd);
	int dpi = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
	if (dc) ReleaseDC(hwnd, dc);
	return dpi > 0 ? dpi : 96;
}



void HandleMouseMove(HWND hwnd, POINT pt, bool leftDown)
{
	// 鼠标已经松开（在窗口外抬手等）就撤销"按下"，免得下一次任意抬手误触发导航。
	if (!leftDown) g.pressToolbar = -1;
	if (g.sidebarDrag)
	{
		// 分隔条宽度拖动同样只认物理按键：捕获丢了以后光标路过侧栏边不许改宽度。
		if (!leftDown || (GetKeyState(VK_LBUTTON) & 0x8000) == 0)
		{
			g.sidebarDrag = false;
			if (GetCapture() == hwnd) ReleaseCapture();
			SaveConfig();
			UpdateHover(pt);
			return;
		}
		int width = MulDiv(pt.x, 96, g.dpi ? g.dpi : 96);
		if (width < 120) width = 120;
		if (width > 520) width = 520;
		if (width != g.sidebarWidth)
		{
			g.sidebarWidth = width;
			g.listLayoutValid = false;
			ClampScroll();
			// 侧栏宽度变了，Pane 的矩形也要跟着变，否则标签栏/列表还是老宽度。
			LayoutPanes();
			if (hwnd) InvalidateAll();
		}
		return;
	}

	if (g.sidebarScrollDrag)
	{
		if (!leftDown)
		{
			// 在窗口外抬手，捕获丢了：立刻收尾，别让滑块继续跟着光标跑。
			EndSidebarScrollDrag();
			UpdateHover(pt);
			return;
		}
		// 拖动中：滑块顶部直接按光标像素算（Bookmark DragScrollBar 同款）。
		DragSidebarScroll(pt);
		return;
	}

	if (g.detailsResizeColumn >= 0)
	{
		if (leftDown) DragDetailsResize(pt);
		else EndDetailsResize();
		return;
	}
	if (g.detailsDragColumn > DetailsName)
	{
		if (leftDown) DragDetailsColumn(pt);
		else EndDetailsColumnDrag();
		return;
	}

	if (g.hScrollbarGrab)
	{
		if (!leftDown || (GetKeyState(VK_LBUTTON) & 0x8000) == 0)
		{
			EndHScrollbarDrag();
			UpdateHover(pt);
			return;
		}
		DragHScrollbar(pt);
		return;
	}

	if (g.scrollbarGrab)
	{
		if (!leftDown || (GetKeyState(VK_LBUTTON) & 0x8000) == 0)
		{
			EndScrollbarDrag();
			UpdateHover(pt);
			return;
		}
		DragScrollbar(pt);
		return;
	}

	if (g.editDragging)
	{
		if (!leftDown) EditMouseUp();
		else EditMouseMove(pt);
		return;
	}

	if (g.marqueeActive)
	{
		if (leftDown) UpdateMarquee(hwnd, pt);
		else
		{
			EndMarquee(hwnd);
			if (GetCapture() == hwnd) ReleaseCapture();
		}
		return;
	}

	if (leftDown && g.pressTab >= 0)
	{
		// 幽灵框只在"按住并真的拖了"之后才出现：按住不动、单击都不显示。
		// 阈值用系统的拖动阈值（SM_CXDRAG/SM_CYDRAG），拿不到再退回 S(4)。
		if (!g.dragTabActive)
		{
			int dx = pt.x - g.pressPoint.x;
			int dy = pt.y - g.pressPoint.y;
			if (dx < 0) dx = -dx;
			if (dy < 0) dy = -dy;
			int tx = GetSystemMetrics(SM_CXDRAG);
			int ty = GetSystemMetrics(SM_CYDRAG);
			if (tx <= 0) tx = S(4);
			if (ty <= 0) ty = S(4);
			if (dx >= tx || dy >= ty) BeginTabDrag(hwnd, pt, g.pressTab);
		}
		if (g.dragTabActive)
		{
			MoveTabDrag(hwnd, pt);
			return;
		}
	}

	if (PanelMouseMove(pt))
	{
		// 刷新由 UpdateHover 自己按"变了哪块"决定（侧栏只刷侧栏），这里不再整窗刷。
		UpdateHover(pt);
		return;
	}

	if (leftDown && !g.fileDragging && g.dragItem >= 0)
	{
		int dx = pt.x - g.dragItemPoint.x;
		int dy = pt.y - g.dragItemPoint.y;
		if (dx > S(4) || dx < -S(4) || dy > S(4) || dy < -S(4))
		{
			g.fileDragging = true;
			// 真的拖起来了：抬手时不许再把多选收成单选（那会把拖过去的整组变成一项）。
			g.pressItem = -1;
			g.pressItemCtrl = -1;
			if (GetCapture() == hwnd) ReleaseCapture();
			std::vector<std::wstring> paths = SelectedPaths();
			std::wstring imagePath;
			if (g.dragItem >= 0 && g.dragItem < (int)g.entries.size())
				imagePath = g.entries[g.dragItem].path;
			g.dropHandled = false;
			// 拖影尺寸跟着当前视图：图标视图用格子尺寸（就是屏幕上那张缩略图），
			// 明细/列表用 48——和资源管理器拖一行时看到的大小一致。
			int dragPx = IconViewMode() ? IconPx() : S(48);
			DWORD effect = BeginFileDrag(hwnd, g.path, paths, imagePath, dragPx);
			bool handled = g.dropHandled;
			g.dropHandled = false;
			g.fileDragging = false;
			g.dragItem = -1;
			g.dropItem = -1;
			if ((effect & DROPEFFECT_MOVE) && !handled) Refresh();
			else if (hwnd) InvalidateAll();
			return;
		}
	}

	UpdateHover(pt);
	if (!g.trackingMouse)
	{
		// TME_HOVER：由系统在光标停住后给 WM_MOUSEHOVER，tooltip 的标准触发点。
		TRACKMOUSEEVENT track{ sizeof(TRACKMOUSEEVENT), TME_LEAVE | TME_HOVER, hwnd, 600 };
		TrackMouseEvent(&track);
		g.trackingMouse = true;
	}
	HoverTipMouseMove(pt);
}

void HandleLeftDown(HWND hwnd, POINT pt)
{
	SetFocus(hwnd);
	CloseHoverTip();
	if (EntityPanelOpen()) CloseEntityPanel();
	g.caretOn = true;
	g.dragItem = -1;
	g.detailsResizeColumn = -1;
	g.detailsDragColumn = -1;
	g.detailsDropSlot = -1;
	g.detailsReordering = false;
	g.detailsPressColumn = -1;

	if (!PanelOpen() && InRect(SidebarSplitterRect(), pt))
	{
		g.sidebarDrag = true;
		SetCapture(hwnd);
		return;
	}

	if (g.inlineOpen)
	{
		if (!InRect(g.inlineRect, pt))
		{
			// 先记住点击目标。提交重命名后列表可能重新排序，不能再按坐标
			// 找目标，否则会点错成相邻项。
			std::wstring clickPath;
			int clickVisible = ItemAt(pt);
			if (clickVisible >= 0)
			{
				int clickEntry = EntryFromVisible(clickVisible);
				if (clickEntry >= 0 && clickEntry < (int)g.entries.size())
					clickPath = g.entries[clickEntry].path;
			}

			// Windows 在重命名时点击别处：同一次点击先提交名称，再继续处理
			// 这次点击，不能吞掉点击让用户再点第二次。
			CommitInline(true);
			UpdateHover(pt);
			InvalidateAll();

			if (!clickPath.empty())
			{
				for (int i = 0; i < (int)g.entries.size(); ++i)
				{
					if (_wcsicmp(g.entries[i].path.c_str(), clickPath.c_str()) != 0) continue;
					SelectSingle(i);
					g.lead = i;
					g.anchor = i;
					g.dragItem = i;
					g.dragItemPoint = pt;
					g.hoverItem = VisibleAt(i);
					SetCapture(hwnd);
					InvalidateAll();
					return;
				}
			}
		}
		else
		{
			EditMouseDown(pt);
			return;
		}
	}

	if (!PanelOpen())
	{
		if (g.focus == FocusAddress && !InRect(AddressRect(), pt)) BlurEdit();
		if (g.focus == FocusSearch && !InRect(SearchRect(), pt)) BlurEdit();
	}

	if (MenuOpenFor(MenuIndexAt(pt)))
	{
		ClosePanels();
		return;
	}

	if (PanelOpen())
	{
		if (PanelLeftClick(pt))
		{
			UpdateHover(pt);
			InvalidateAll();
			return;
		}
	}

	int title = TitleButtonAt(pt);
	if (title >= 0)
	{
		if (title == 0) ShowWindow(hwnd, SW_MINIMIZE);
		else if (title == 1) ToggleMaximize(hwnd);
		else PostMessageW(hwnd, WM_CLOSE, 0, 0);
		return;
	}

	int menu = MenuIndexAt(pt);
	if (menu >= 0)
	{
		if (menu == 0) OpenViewMenu(MenuItemRect(0));
		else if (menu == 1) OpenSettingsPanel(MenuItemRect(1));
		else OpenAuthorPanel(MenuItemRect(2));
		return;
	}

	int tool = ToolbarButtonAt(pt);
	if (tool >= 0)
	{
		// 按下只记"按在哪个按钮上"，抬手才执行 —— 和系统工具栏一致。
		// 以前按下即执行：万一这次按下被激活/提示窗之类的路径吃掉一次，用户就只
		// 能再点第二下（后退/前进"要点两次"）。改成抬手判定后，一次点击只依赖一次抬手。
		g.pressToolbar = tool;
		SetCapture(hwnd);
		InvalidateAll();
		return;
	}

	if (InRect(AddressRect(), pt))
	{
		if (g.focus == FocusAddress)
		{
			EditMouseDown(pt);
			return;
		}
		int chevron = AddressChevronAt(pt);
		if (chevron >= 0)
		{
			std::wstring target = AddressPartTarget(chevron);
			if (!target.empty()) OpenAddressContents(target, AddressChevronRect(chevron));
			return;
		}
		int part = AddressPartAt(pt);
		int count = AddressPartCount();
		if (part >= 0 && part + 1 < count)
		{
			std::wstring target = AddressPartTarget(part);
			if (!target.empty()) NavigateTo(target, true);
			return;
		}
		// 点击最后一级路径或空白处：整段路径进入编辑并全选。
		FocusEdit(FocusAddress, true);
		return;
	}
	if (InRect(SearchRect(), pt))
	{
		FocusEdit(FocusSearch);
		EditMouseDown(pt);
		return;
	}

	// 标签面板滚动条先吃点击，否则会被当成标签行/空白区。
	if (OverSidebarScrollbar(pt))
	{
		SetCapture(hwnd);
		BeginSidebarScrollDrag(pt);
		return;
	}

	int tab = SidebarTabAt(pt);
	if (tab >= 0)
	{
		if (SidebarCloseAt(pt) == tab)
		{
			CloseTab(tab);
			return;
		}
		SwitchTab(tab);
		g.pressTab = tab;
		g.pressPoint = pt;
		SetCapture(hwnd);
		// 这里只记住按在哪个标签上；幽灵框要等真的拖动了才出现（见 HandleMouseMove）。
		return;
	}

	if (g.focus != FocusNone) BlurEdit();

	if (OverScrollbar(pt))
	{
		BeginScrollbarDrag(pt);
		SetCapture(hwnd);
		return;
	}
	if (OverHScrollbar(pt))
	{
		BeginHScrollbarDrag(pt);
		SetCapture(hwnd);
		return;
	}

	if (g.view == ViewDetails)
	{
		int divider = DetailsDividerAt(pt);
		if (divider >= 0)
		{
			BeginDetailsResize(divider, pt);
			SetCapture(hwnd);
			return;
		}
		int column = DetailsColumnAt(pt);
		if (column >= 0)
		{
			// 按下表头立刻排序（不等 MouseUp，链路更短）；若接着拖动换列，排序会回滚。
			BeginHeaderSort(column, pt);
			if (column != DetailsName) BeginDetailsColumnDrag(column, pt);
			SetCapture(hwnd);
			return;
		}
	}

	int visibleIndex = ItemAt(pt);
	if (visibleIndex >= 0)
	{
		int entryIndex = EntryFromVisible(visibleIndex);
		bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
		bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
		// 点在行上就选中这一行，不管落在名称/图标还是大小、日期那些列里。
		// 以前要求"没选中任何项 + 没点到名称/图标"才开始框选，结果删完文件
		// （选择被清空）后点别的行的空白列只会拉起橡皮筋，看起来"点了没反应"。
		// 点在一个已经多选中的项上时不能当场塌成单选：那会让 SelectedPaths()
		// 只剩一项，多选就拖不动。Windows 的列表控件是"抬手且没拖动"才收口。
		bool alreadySelected = !ctrl && !shift && IsSelected(entryIndex);
		bool ctrlOnSelected = ctrl && IsSelected(entryIndex);
		if (ctrl)
		{
			// 未选中的先加上（这一下要能直接拖出去）；已选中的取消动作留到抬手。
			if (!ctrlOnSelected) ToggleSelect(entryIndex);
		}
		else if (shift) SelectRange(entryIndex);
		else if (!alreadySelected) SelectSingle(entryIndex);
		g.pressItem = alreadySelected ? entryIndex : -1;
		g.pressItemCtrl = ctrlOnSelected ? entryIndex : -1;
		g.hoverItem = visibleIndex;
		g.dragItem = entryIndex;
		g.dragItemPoint = pt;
		SetCapture(hwnd);
		InvalidateAll();
		return;
	}

	RECT list = ListRect();
	if (InRect(list, pt) && pt.y >= list.top + HeaderH() &&
		!OverScrollbar(pt) && !OverHScrollbar(pt))
	{
		bool add = (GetKeyState(VK_CONTROL) & 0x8000) != 0 ||
			(GetKeyState(VK_SHIFT) & 0x8000) != 0;
		StartMarquee(hwnd, pt, add);
		g.hoverItem = -1;
		return;
	}
}

void HandleLeftUp(HWND hwnd, POINT pt)
{
	// 弹层优先：菜单的命令在抬手时才执行（菜单可能在这一下里自己关掉）。
	if (PanelOpen())
	{
		PanelLeftUp(pt);
		UpdateHover(pt);
		InvalidateAll();
		return;
	}
	if (g.pressToolbar >= 0)
	{
		// 抬手时指针还在同一个按钮上才算点击（按在按钮上拖出去松手＝取消）。
		int pressed = g.pressToolbar;
		g.pressToolbar = -1;
		if (GetCapture() == hwnd) ReleaseCapture();
		int over = ToolbarButtonAt(pt);
		InvalidateAll();
		if (over == pressed)
		{
			if (pressed == 0) GoBack();
			else if (pressed == 1) GoForward();
			else if (pressed == 2) GoUp();
		}
		UpdateHover(pt);
		return;
	}
	if (g.sidebarScrollDrag)
	{
		EndSidebarScrollDrag();
		if (GetCapture() == hwnd) ReleaseCapture();
		UpdateHover(pt);
		return;
	}
	if (g.sidebarDrag)
	{
		g.sidebarDrag = false;
		if (GetCapture() == hwnd) ReleaseCapture();
		SaveConfig();
		UpdateHover(pt);
		return;
	}
	if (g.detailsResizeColumn >= 0)
	{
		EndDetailsResize();
		if (GetCapture() == hwnd) ReleaseCapture();
		UpdateHover(pt);
		return;
	}
	if (g.detailsPressColumn >= 0)
	{
		// 排序已经在按下时做过了；这里只收尾拖动换列。
		g.detailsPressColumn = -1;
		if (g.detailsDragColumn > DetailsName) EndDetailsColumnDrag();
		if (GetCapture() == hwnd) ReleaseCapture();
		UpdateHover(pt);
		return;
	}

	if (g.marqueeActive)
	{
		EndMarquee(hwnd);
		if (GetCapture() == hwnd) ReleaseCapture();
		UpdateHover(pt);
		return;
	}

	if (g.dragTabActive) FinishTabDrag(hwnd);
	g.pressTab = -1;
	// 按在已选中的项上、又没拖出去：这一下才算"只选它"（Windows 的抬手收口）。
	if (g.pressItem >= 0)
	{
		SelectSingle(g.pressItem);
		g.pressItem = -1;
		InvalidateAll();
	}
	// Ctrl 点已选中的项、没拖出去：抬手才真的取消它。
	if (g.pressItemCtrl >= 0)
	{
		ToggleSelect(g.pressItemCtrl);
		g.pressItemCtrl = -1;
		InvalidateAll();
	}
	g.dragItem = -1;
	if (g.scrollbarGrab) EndScrollbarDrag();
	if (g.hScrollbarGrab) EndHScrollbarDrag();
	EditMouseUp();
	if (GetCapture() == hwnd) ReleaseCapture();
	UpdateHover(pt);
}

void HandleRightDown(HWND hwnd, POINT pt)
{
	SetFocus(hwnd);
	if (EntityPanelOpen()) CloseEntityPanel();
	if (g.inlineOpen)
	{
		CommitInline(true);
		return;
	}
	if (PanelOpen())
	{
		bool inside = pt.x >= panel.rect.left && pt.x < panel.rect.right &&
			pt.y >= panel.rect.top && pt.y < panel.rect.bottom;
		ClosePanels();
		// 点在弹层外面：关掉它之后，这一次右键继续往下面走（选中 B、弹 B 的菜单）。
		// 以前这里一律 return，于是"A 的菜单开着时右键 B"要点两次：
		// 第一次只负责关菜单，第二次才轮到 B。
		if (inside) return;
	}

	if (InRect(AddressRect(), pt))
	{
		if (g.focus != FocusAddress) FocusEdit(FocusAddress, true);
		RECT anchor{ pt.x, pt.y, pt.x, pt.y };
		OpenAddressMenu(anchor);
		return;
	}

	int tab = SidebarTabAt(pt);
	if (tab >= 0)
	{
		OpenSidebarMenu(SidebarItemRect(tab), tab);
		return;
	}
	RECT sidebar = SidebarRect();
	if (InRect(sidebar, pt))
	{
		RECT anchor{ pt.x, pt.y, pt.x, pt.y };
		OpenSidebarMenu(anchor, -1);
		return;
	}

	RECT list = ListRect();
	if (InRect(list, pt))
	{
		if (g.view == ViewDetails && pt.y >= list.top && pt.y < list.top + HeaderH())
		{
			RECT anchor{ pt.x, pt.y, pt.x, pt.y };
			OpenDetailsHeaderMenu(anchor);
			return;
		}
		int visibleIndex = ItemAt(pt);
		RECT anchor{ pt.x, pt.y, pt.x, pt.y };
		if (visibleIndex >= 0)
		{
			int entryIndex = EntryFromVisible(visibleIndex);
			if (!IsSelected(entryIndex)) SelectSingle(entryIndex);
			g.lead = entryIndex;
			InvalidateAll();

			// 条目右键一律用我们自己的菜单：不再构建 Shell 的 IContextMenu。
			// 那一步是右键最慢的地方（第三方扩展、网络盘能堵到几百毫秒），
			// 冷门动词统一从菜单最后一条"在资源管理器中打开"去系统里做。
			OpenListMenu(anchor);
			return;
		}

		OpenBackgroundMenu(anchor);
		return;
	}
}

bool HandleShortcut(HWND hwnd, WPARAM key, bool ctrl, bool shift)
{
	// 现在没有用到窗口句柄；保留参数是为了调用点固定。
	(void)hwnd;
	switch (key)
	{
	case VK_F5:
		// 和资源管理器一致：刷新一次，剪贴板里那份"剪切"就作废（Esc 同理）。
		CancelCut();
		Refresh(false, true, true);
		return true;
	case VK_ESCAPE:
		if (g.cut)
		{
			CancelCut();
			return true;
		}
		return false;
	case VK_F2:
		if (g.lead >= 0) BeginRename(g.lead);
		return true;
	case VK_DELETE:
		DeleteSelection();
		return true;
	case VK_RETURN:
		if (g.lead >= 0) OpenEntry(g.lead);
		return true;
	case VK_BACK:
		GoUp();
		return true;
	case VK_UP:
	case VK_DOWN:
	{
		int step = 1;
		if (IconViewMode()) step = IconColumns();
		else if (DrivesView()) step = DriveColumns();
		MoveLead(key == VK_UP ? -step : step);
		return true;
	}
	case VK_LEFT:
		if (IconViewMode() || DrivesView())
		{
			MoveLead(-1);
			return true;
		}
		if (g.view == ViewList)
		{
			MoveLead(-ListRows());
			return true;
		}
		return false;
	case VK_RIGHT:
		if (IconViewMode() || DrivesView())
		{
			MoveLead(1);
			return true;
		}
		if (g.view == ViewList)
		{
			MoveLead(ListRows());
			return true;
		}
		return false;
	case VK_HOME:
		if (!g.visible.empty())
		{
			SelectSingle(EntryFromVisible(0));
			EnsureVisible(0);
			InvalidateAll();
		}
		return true;
	case VK_END:
		if (!g.visible.empty())
		{
			int last = (int)g.visible.size() - 1;
			SelectSingle(EntryFromVisible(last));
			EnsureVisible(last);
			InvalidateAll();
		}
		return true;
	case VK_PRIOR:
		if (g.view == ViewList) ScrollListX(-ListViewportW());
		else ScrollList(-ViewportH());
		return true;
	case VK_NEXT:
		if (g.view == ViewList) ScrollListX(ListViewportW());
		else ScrollList(ViewportH());
		return true;
	default:
		break;
	}

	if (ctrl)
	{
		switch (key)
		{
		case 'C': CopySelection(false); return true;
		case 'X': CopySelection(true); return true;
		case 'V': PasteClipboard(); return true;
		case 'A': SelectAll(); InvalidateAll(); return true;
		case 'Z': UndoLast(); return true;
		case 'Y': RedoLast(); return true;
		case 'L': FocusEdit(FocusAddress, true); return true;
		case 'F': FocusEdit(FocusSearch); return true;
		case 'N':
			if (shift) { BeginNewFolder(); return true; }
			break;
		case 'W': CloseTab(g.tab); return true;
		case 'T': AddTab(g.path, true); return true;
		default: break;
		}
	}
	return false;
}

int WindowDpiFallback() { return 96; }

