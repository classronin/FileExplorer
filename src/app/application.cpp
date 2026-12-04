#include "app/app.h"
#include "app/window_input.h"
#include "app/window_frame.h"
#include "core/model.h"
#include "platform/platform.h"
#include "filesystem/filesystem.h"
#include "navigation/navigation.h"
#include "ui/ui.h"
#include "ui/pane.h"
#include "ui/chrome_parts.h"
#include "ui/popup_state.h"
#include "shell/drop_target.h"

#include <windowsx.h>
#include <imm.h>

#include <algorithm>

static bool InRect(const RECT& rect, POINT pt)
{
	return pt.x >= rect.left && pt.x < rect.right && pt.y >= rect.top && pt.y < rect.bottom;
}

static bool gFirstPainted = false;
static bool gDirChangePending = false;
static bool gDirChangeFull = false;
static uint64_t gLastTabPrune = 0;
static bool gTimersPaused = false;   // 最小化时把两个常驻定时器停掉，还原时再挂上
static bool gCaretTimerArmed = false;
PaintSurface gPaint;

// 光标表只在有输入焦点时挂着（Scintilla 同款：失焦就摘 ticker）。
void SyncCaretTimer()
{
	if (!g.hwnd) return;
	bool want = (g.focus != FocusNone) && !gTimersPaused;
	if (want == gCaretTimerArmed) return;
	gCaretTimerArmed = want;
	if (want) SetTimer(g.hwnd, kTimerCaret, 530, nullptr);
	else KillTimer(g.hwnd, kTimerCaret);
}

// 一屏分给几个子窗口，主窗口自己不画像素（Notepad++ 结构）。
PaneWnd gChromePane;
PaneWnd gSidebarPane;
PaneWnd gSplitterPane;
PaneWnd gListPane;
PaneWnd gStatusPane;

// 列表 Pane 的绘制：列表本体 + 内联编辑框（内联编辑属于列表区域，不是弹层）。
void DrawListPane(HDC dc)
{
	DrawList(dc);
	DrawInline(dc);
}

void CreatePanes(HWND hwnd)
{
	if (!hwnd || gChromePane.hwnd) return;
	CreatePane(gChromePane, hwnd, L"chrome", DrawChromeTop);
	CreatePane(gSidebarPane, hwnd, L"sidebar", DrawSidebar);
	CreatePane(gSplitterPane, hwnd, L"split", DrawSplitterBar);
	CreatePane(gListPane, hwnd, L"list", DrawListPane);
	CreatePane(gStatusPane, hwnd, L"status", DrawStatus);
	// 标签面板从菜单栏下沿一直排到状态栏，会和工具栏 Pane 在左上角重叠。
	// 显式把它抬到最上层，标签才不会被工具栏那一层的空白底盖住（第 113 条）。
	SetWindowPos(gSidebarPane.hwnd, HWND_TOP, 0, 0, 0, 0,
		SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
	// 拖放目标要注册到每一个 Pane：OLE 拖放只认光标下那个窗口。
	StartFileDropTarget(gChromePane.hwnd);
	StartFileDropTarget(gSidebarPane.hwnd);
	StartFileDropTarget(gSplitterPane.hwnd);
	StartFileDropTarget(gListPane.hwnd);
	StartFileDropTarget(gStatusPane.hwnd);
}

void LayoutPanes()
{	if (!gChromePane.hwnd) return;
	RECT client = ClientRect();
	int top = TitleH() + MenuH() + ToolbarH();
	MovePane(gChromePane, RECT{ 0, 0, client.right, top });
	MovePane(gSidebarPane, SidebarRect());
	MovePane(gSplitterPane, SidebarSplitterRect());
	// 标签面板/分隔条从菜单栏下沿开始，和"工具栏 Pane"在左上角重叠。
	// 这里每次都显式定一次前后次序（chrome 最下，其次分隔条，标签最上），
	// 否则重排/换 DPI 之后会露出工具栏那层的空白底，看着像一条残留（第 116 条）。
	SetWindowPos(gSidebarPane.hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
	SetWindowPos(gSplitterPane.hwnd, gSidebarPane.hwnd, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
	SetWindowPos(gChromePane.hwnd, gSplitterPane.hwnd, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
	MovePane(gListPane, ListRect());
	MovePane(gStatusPane, StatusRect());
	if (gOverlayShown) MovePane(gOverlayPane, client);
	// 浮层（菜单/面板）永远压在最上面，别被上面的次序调整压到标签下面。
	if (gOverlayShown) SetWindowPos(gOverlayPane.hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void ToggleMaximize(HWND hwnd)
{
	if (!hwnd) return;
	// 结构变了：最大化/还原交给系统一次做完，出帧由各 Pane 自己的 WM_SIZE 负责。
	bool maximized = IsZoomed(hwnd) != FALSE;
	ShowWindow(hwnd, maximized ? SW_RESTORE : SW_MAXIMIZE);
	g.maximized = IsZoomed(hwnd) != FALSE;
}

void DrawAll(HDC dc)
{
	RECT client = ClientRect();
	Fill(dc, client, g.cBg);
	DrawChrome(dc);
	DrawList(dc);
	DrawPanels(dc);
	// 删除确认放在最后：它是模态的，要压在菜单/面板/标签拖影之上。
	DrawConfirm(dc);
}

// ---------------------------------------------------------------------------
//  Window procedure
// ---------------------------------------------------------------------------

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
	switch (message)
	{
	case WM_CREATE:
	{
		g.hwnd = hwnd;
		g.dpi = WindowDpi(hwnd);
		EnsureDataDirectories();
		LoadConfig();
		g.restoreRect = RECT{ 0, 0, 0, 0 };
		ApplyTheme();
		ApplyFonts();
		g.qr = CreateQrBitmap();
		StartWorker();
		StartShellChangeWatch(hwnd, kMsgShell);
		StartDirectoryWatch(hwnd, kMsgDirChange);
		gDirChangePending = false;
		LoadSession();
		if (!g.tabs.empty())
		{
			if (g.tab < 0 || g.tab >= (int)g.tabs.size()) g.tab = 0;
			g.path = g.tabs[g.tab].path;
		}
		SetWindowTextW(hwnd, kAppTitle);
		g.windowReady = true;
		CreatePanes(hwnd);
		StartFileDropTarget(hwnd);
		Refresh(true);
		LayoutPanes();
		// 光标表不在这里挂：启动时没有输入焦点，挂上就是每秒两次空转。
		SetTimer(hwnd, kTimerWatch, 1000, nullptr);
		return 0;
	}

	case WM_ERASEBKGND:
		// 类背景刷已置空，这里一律拦掉，任何一帧都由自绘负责，系统不许插一手。
		return 1;

	case WM_NCPAINT:
		return 0;

	case WM_DEVICECHANGE:
		// U 盘插拔、盘符增删：只在"驱动器"视图里重扫，其他目录不受影响。
		if (g.windowReady && DrivesView()) Refresh(true, true, false);
		return TRUE;

	case WM_PAINT:
	{
		// 主窗口不再画界面：整个客户区由各 Pane 覆盖，这里只兜住 Pane 之间的缝。
		PAINTSTRUCT ps{};
		HDC target = BeginPaint(hwnd, &ps);
		if (target)
		{
			RECT dirty = ps.rcPaint;
			if (dirty.right > dirty.left && dirty.bottom > dirty.top) Fill(target, dirty, g.cBg);
		}
		EndPaint(hwnd, &ps);
		return 0;
	}

	case WM_SIZE:
	{
		// 最小化：上游（Explorer++ MsgHandler.cpp 的 OnSize、reactos internettoolbar.cpp
		// 的 OnSize）都是"直接 return，不重排布局"。布局在还原的那一次 WM_SIZE 补回来。
		// 顺手把两张常驻表停掉：它们的活全是为可见窗口服务的（光标闪烁、缩略图重试），
		// 最小化时每秒唤醒消息泵纯属空跑。
		if (wParam == SIZE_MINIMIZED)
		{
			if (!gTimersPaused)
			{
				gTimersPaused = true;
				KillTimer(hwnd, kTimerWatch);
				SyncCaretTimer();
			}
			return 0;
		}
		if (gTimersPaused)
		{
			gTimersPaused = false;
			SetTimer(hwnd, kTimerWatch, 1000, nullptr);
			// 还原时只有编辑框还占着焦点才把光标表挂回去。
			SyncCaretTimer();
		}
		g.maximized = IsZoomed(hwnd) != FALSE;
		g.listLayoutValid = false;
		g.iconLabelRowsValid = false;
		ClampScroll();
		// 尺寸变了，提示框在客户区里的定位已失效，直接收起等下次悬停。
		CloseHoverTip();
		LayoutPanes();
		RequestVisibleThumbs();
		RepositionEntityPanel();
		return 0;
	}

	case WM_SETTINGCHANGE:
		if (lParam && wcscmp(reinterpret_cast<const wchar_t*>(lParam), L"ImmersiveColorSet") == 0 && g.themeMode == 2)
		{
			ApplyTheme();
			CloseHoverTip();
			InvalidateEntityPanel();
			InvalidateAll();
		}
		break;

	case WM_THEMECHANGED:
		if (g.themeMode == 2)
		{
			ApplyTheme();
			CloseHoverTip();
			InvalidateEntityPanel();
			InvalidateAll();
		}
		break;

	case WM_NCLBUTTONDBLCLK:
		// 标题栏双击：系统按 IsZoomed 判断最大化/还原；我们的最大化也走系统，
		// 这里只做保险，避免 DefWindowProc 在 WS_POPUP 上不发 SC_RESTORE。
		if (wParam == HTCAPTION)
		{
			ToggleMaximize(hwnd);
			return 0;
		}
		break;

	case WM_SYSCOMMAND:
		// 最大化/还原全部交给系统，避免自绘 SetWindowPos 与系统尺寸变化叠加出第二帧。
		break;

	case WM_NCCALCSIZE:
		// 客户区铺满整个窗口：有 WS_THICKFRAME 才能拿到系统的可缩放/最大化语义，
		// 但不让系统画边框，边框由我们自己画。
		if (wParam) return 0;
		break;

	case WM_GETMINMAXINFO:
	{
		MINMAXINFO* info = (MINMAXINFO*)lParam;
		if (!info) break;
		info->ptMinTrackSize.x = S(720);
		info->ptMinTrackSize.y = S(460);
		MONITORINFO monitor{};
		monitor.cbSize = sizeof(monitor);
		if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor))
		{
			info->ptMaxPosition.x = monitor.rcWork.left - monitor.rcMonitor.left;
			info->ptMaxPosition.y = monitor.rcWork.top - monitor.rcMonitor.top;
			info->ptMaxSize.x = monitor.rcWork.right - monitor.rcWork.left;
			info->ptMaxSize.y = monitor.rcWork.bottom - monitor.rcWork.top;
		}
		return 0;
	}

	case WM_NCACTIVATE:
		return TRUE;

	case WM_NCLBUTTONDOWN:
		if (EntityPanelOpen()) CloseEntityPanel();
		break;

	case WM_NCHITTEST:
	{
		POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		POINT client = pt;
		ScreenToClient(hwnd, &client);

		if (client.y < TitleH())
		{
			if (TitleButtonAt(client) >= 0) return HTCLIENT;
			return HTCAPTION;
		}
		return HTCLIENT;
	}

	case WM_SETCURSOR:
	{
		if (LOWORD(lParam) == HTCLIENT)
		{
			POINT pt{};
			GetCursorPos(&pt);
			ScreenToClient(hwnd, &pt);
			int edge = FrameEdgeAt(hwnd, pt);
			// 默认就是箭头：客户区里我们自己回答，绝不再交给 DefWindowProc。
			// 交回去只会把"类光标"重设一遍，系统先前压上的
			// "程序启动中"（IDC_APPSTARTING：箭头 + 小沙漏）就没人收（第 160 条）。
			LPCWSTR cursor = IDC_ARROW;
			if (!PanelOpen() && InRect(SidebarSplitterRect(), pt)) cursor = IDC_SIZEWE;
			else if (!PanelOpen() && g.view == ViewDetails && DetailsDividerAt(pt) >= 0) cursor = IDC_SIZEWE;
			else if (edge == (1 | 4) || edge == (2 | 8)) cursor = IDC_SIZENWSE;
			else if (edge == (2 | 4) || edge == (1 | 8)) cursor = IDC_SIZENESW;
			else if (edge == 1 || edge == 2) cursor = IDC_SIZEWE;
			else if (edge == 4 || edge == 8) cursor = IDC_SIZENS;
			SetCursor(LoadCursorW(nullptr, cursor));
			return TRUE;
		}
		break;
	}

	case WM_CAPTURECHANGED:
		FrameCancelResize();
		// 捕获被人抢走（点了别的窗口、弹了系统对话框）＝这次按下不算数。
		if (g.pressToolbar >= 0)
		{
			g.pressToolbar = -1;
			InvalidateAll();
		}
		if (g.detailsResizeColumn >= 0)
		{
			g.detailsResizeColumn = -1;
			SaveConfig();
		}
		g.detailsDragColumn = -1;
		g.detailsDropSlot = -1;
		g.detailsReordering = false;
		g.detailsPressColumn = -1;
		if (g.marqueeActive && GetCapture() != hwnd)
		{
			g.marqueeActive = false;
			g.marqueeRect = RECT{};
			g.marqueeBase.clear();
			g.marqueeScrollX = 0;
			g.marqueeScrollY = 0;
			KillTimer(hwnd, kTimerMarquee);
			InvalidateAll();
		}
		// 标签拖动中途被抢走捕获（Alt+Tab、弹了别的窗口）：直接取消，不落位，
		// 否则弹层会一直挂着、幽灵框冻在屏幕上。
		if (g.dragTabActive && GetCapture() != hwnd)
		{
			g.dragTabActive = false;
			g.dragTab = -1;
			g.dropSlot = -1;
			g.pressTab = -1;
			InvalidateAll();
		}
		// 上面这些是"能想到的"，下面是同一类漏洞里漏掉的那几个：
		// 标签面板滚动条、侧栏分隔条、列表两个滚动条、行内编辑选区。
		// 少清一个，它就会在捕获被抢走之后继续按"正在拖"处理 WM_MOUSEMOVE——
		// 表现为：不按鼠标，光标一动列表就跟着走。
		if (g.sidebarScrollDrag) EndSidebarScrollDrag();
		if (g.sidebarDrag)
		{
			g.sidebarDrag = false;
			SaveConfig();
		}
		if (g.scrollbarGrab) EndScrollbarDrag();
		if (g.hScrollbarGrab) EndHScrollbarDrag();
		g.editDragging = false;
		g.fileDragging = false;
		g.pressTab = -1;
		// 这两个是"抬手才收口"的待办：捕获被抢走就不会有对应的抬手了，一并作废。
		g.pressItem = -1;
		g.pressItemCtrl = -1;
		break;

	case WM_DPICHANGED:
	{
		g.dpi = (int)HIWORD(wParam);
		if (g.dpi <= 0) g.dpi = WindowDpi(hwnd);
		ApplyFonts();
		RECT* suggested = (RECT*)lParam;
		if (suggested)
			SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
				suggested->right - suggested->left, suggested->bottom - suggested->top,
				SWP_NOZORDER | SWP_NOACTIVATE);
		ClampScroll();
		RequestVisibleThumbs();
		RepositionEntityPanel();
		InvalidateEntityPanel();
		InvalidateAll();
		return 0;
	}

	case WM_ACTIVATE:
		// 激活窗口不是目录变化：不重算图标。否则“打开方式”等系统对话框关闭后
		// 会整批释放并重建图标列表，造成可见闪烁。
		// 失活时收起提示框：它是 topmost popup，不能盖在别的程序上面。
		if (LOWORD(wParam) == WA_INACTIVE) CloseHoverTip();
		break;

	case WM_MOVE:
		CloseHoverTip();
		break;

	case WM_MOUSEMOVE:
	{
		POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		if (FrameResizing())
		{
			FrameUpdateResize(pt);
			return 0;
		}
		// 删除确认是模态的：光标只在它自己的两个按钮上做命中，底下的界面不响应。
		if (ConfirmOpen())
		{
			ConfirmMouseMove(pt);
			return 0;
		}
		HandleMouseMove(hwnd, pt, (wParam & MK_LBUTTON) != 0);
		return 0;
	}

	case WM_MOUSEHOVER:
	{
		// TrackMouseEvent(TME_HOVER) 到点：Win32 给 tooltip 的标准触发路径。
		POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		g.trackingMouse = false;
		HoverTipHover(pt);
		return 0;
	}

	case WM_MOUSELEAVE:
	{
		// 光标进入某个 Pane 时主窗口也会收到 LEAVE，那是窗口内部移动，不能清 hover。
		g.trackingMouse = false;
		POINT screen{};
		GetCursorPos(&screen);
		HWND under = WindowFromPoint(screen);
		if (under == hwnd || IsPaneWindow(under)) return 0;
		CloseHoverTip();
		ClearHover();
		InvalidateAll();
		return 0;
	}

	case WM_LBUTTONDOWN:
	{
		POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		int edge = FrameEdgeAt(hwnd, pt);
		if (edge)
		{
			FrameBeginResize(hwnd, pt, edge);
			return 0;
		}
		if (ConfirmOpen())
		{
			ConfirmLeftClick(pt);
			return 0;
		}
		HandleLeftDown(hwnd, pt);
		return 0;
	}

	case WM_LBUTTONUP:
	{
		POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		if (FrameResizing())
		{
			FrameEndResize(hwnd);
			SaveWindowPlacement();
			return 0;
		}
		HandleLeftUp(hwnd, pt);
		return 0;
	}

	case WM_LBUTTONDBLCLK:
	{
		POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		if (g.inlineOpen) return 0;
		// 弹层开着的时候双击不许"穿透"到列表上把条目打开：
		// 真实菜单窗口有自己的捕获，第一下点击只会关掉菜单。
		if (panel.type != PNone) { ClosePanels(); return 0; }
		if (g.focus == FocusAddress)
		{
			RECT address = AddressRect();
			if (pt.x >= address.left && pt.x < address.right && pt.y >= address.top && pt.y < address.bottom)
			{
				EditSelectAll();
				return 0;
			}
		}
		// 快速连点时第二下是 WM_LBUTTONDBLCLK，不走 WM_LBUTTONDOWN：
		// 工具栏按钮在这里补一次"按下"，抬手才会执行，否则连点的第二下会丢。
		int tool = ToolbarButtonAt(pt);
		if (tool >= 0)
		{
			g.pressToolbar = tool;
			InvalidateAll();
			return 0;
		}
		int visibleIndex = ItemAt(pt);
		if (visibleIndex >= 0)
		{
			int entryIndex = EntryFromVisible(visibleIndex);
			OpenEntry(entryIndex);
		}
		return 0;
	}

	case WM_RBUTTONUP:
	{
		POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		if (ConfirmOpen()) return 0;
		HandleRightDown(hwnd, pt);
		return 0;
	}

	case WM_MOUSEWHEEL:
	{
		int delta = GET_WHEEL_DELTA_WPARAM(wParam);
		CloseHoverTip();
		if (ConfirmOpen()) return 0;
		POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		ScreenToClient(hwnd, &pt);
		if (PanelOpen())
		{
			PanelWheel(delta);
			return 0;
		}
		RECT sidebar = SidebarRect();
		if (InRect(sidebar, pt))
		{
			// 按像素走：`delta / WHEEL_DELTA` 是整数除法，±60 这类半格会被吞成 0，
			// 精密触控板一格一格推就会"完全不动"。先用乘法再用 MulDiv。
			ScrollSidebar(-MulDiv(delta, TabRowH(), WHEEL_DELTA));
			UpdateHover(pt);
			return 0;
		}
		RECT list = ListRect();
		if (InRect(list, pt))
		{
			int step = (IconViewMode()) ? CellH() : RowH() * 3;
			if (g.view == ViewList) ScrollListX(-delta / WHEEL_DELTA * S(120));
			else ScrollList(-delta / WHEEL_DELTA * step);
			UpdateHover(pt);
		}
		return 0;
	}

	case WM_KEYDOWN:
	{
		CloseHoverTip();
		bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
		bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

		// 删除确认优先于一切：Esc 取消、Enter 默认"是"（同 Explorer 的默认按钮）。
		if (ConfirmOpen())
		{
			ConfirmKeyDown(wParam);
			return 0;
		}
		if (MenuOpen())
		{
			PanelKeyDown(wParam);
			return 0;
		}
		if (g.focus != FocusNone)
		{
			if (EditKeyDown(wParam, ctrl, shift)) return 0;
		}
		if (PanelOpen())
		{
			PanelKeyDown(wParam);
			return 0;
		}
		HandleShortcut(hwnd, wParam, ctrl, shift);
		return 0;
	}

	case WM_SYSKEYDOWN:
	{
		bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
		if (alt)
		{
			if (wParam == VK_LEFT) { GoBack(); return 0; }
			if (wParam == VK_RIGHT) { GoForward(); return 0; }
			if (wParam == VK_UP) { GoUp(); return 0; }
			if (wParam == VK_RETURN) { ShowProperties(); return 0; }
		}
		break;
	}

	case WM_CHAR:
		if (ConfirmOpen()) return 0;
		if (MenuOpen()) return 0;
		if (g.focus != FocusNone)
		{
			wchar_t ch = (wchar_t)wParam;
			if (ch >= 32) EditChar(ch);
			return 0;
		}
		break;

	case WM_IME_STARTCOMPOSITION:
		g.composition.clear();
		return 0;

	case WM_IME_ENDCOMPOSITION:
		g.composition.clear();
		InvalidateAll();
		return 0;

	case WM_IME_COMPOSITION:
		if (lParam & GCS_RESULTSTR)
		{
			HIMC context = ImmGetContext(hwnd);
			if (context)
			{
				LONG bytes = ImmGetCompositionStringW(context, GCS_RESULTSTR, nullptr, 0);
				if (bytes > 0)
				{
					std::wstring text(bytes / sizeof(wchar_t), L'\0');
					ImmGetCompositionStringW(context, GCS_RESULTSTR, &text[0], bytes);
					for (wchar_t ch : text)
					{
						if (ch >= 32) EditChar(ch);
					}
				}
				ImmReleaseContext(hwnd, context);
			}
			g.composition.clear();
			{
				RECT caret = EditTextRect();
				if (caret.right > caret.left) InvalidateClientRect(&caret);
				else InvalidateAll();
			}
			return 0;
		}
		if (lParam & GCS_COMPSTR)
		{
			HIMC context = ImmGetContext(hwnd);
			if (context)
			{
				LONG bytes = ImmGetCompositionStringW(context, GCS_COMPSTR, nullptr, 0);
				if (bytes > 0)
				{
					std::wstring text(bytes / sizeof(wchar_t), L'\0');
					ImmGetCompositionStringW(context, GCS_COMPSTR, &text[0], bytes);
					g.composition = text;
				}
				else
				{
					g.composition.clear();
				}
				ImmReleaseContext(hwnd, context);
			}
			{
				RECT caret = EditTextRect();
				if (caret.right > caret.left) InvalidateClientRect(&caret);
				else InvalidateAll();
			}
			return 0;
		}
		break;

	case WM_TIMER:
		if (wParam == kTimerCaret)
		{
			if (g.focus != FocusNone)
			{
				g.caretOn = !g.caretOn;
				RECT caret = EditTextRect();
				if (caret.right > caret.left) InvalidateClientRect(&caret);
				else InvalidateAll();
			}
			return 0;
		}
		if (wParam == kTimerWatch)
		{
			// 只能在真的还没跑完时更新；删除不在这里——删除是系统自己的进度窗口
			// 加"取消"按钮，我们不再编一个只涨不落的秒数（第 120 条）。
			if (g.shellOps > 0 && !g.shellOpLabel.empty())
			{
				uint64_t now = GetTickCount64();
				uint64_t seconds = now > g.shellOpStart ? (now - g.shellOpStart) / 1000 : 0;
				if (seconds >= 3)
				{
					wchar_t text[128];
					swprintf_s(text, L"%s… 已 %llu 秒", g.shellOpLabel.c_str(), (unsigned long long)seconds);
					SetStatus(text);
				}
			}
			// 图标视图里给"只拿到图标兜底"的媒体文件再要一次真缩略图。
			// 视频抽帧第一次失败很常见，这里每秒给一次重试机会。
			RequestVisibleThumbs();
			// 标签目录是否存在不需要每秒探测；把 1s 的系统调用轮询降到 5s。
			if (NowMs() - gLastTabPrune >= 5000)
			{
				gLastTabPrune = NowMs();
				PruneMissingTabs();
			}
			if (!g.status.empty() && NowMs() - g.statusAt >= 4000)
			{
				g.status.clear();
				RECT status = StatusRect();
				InvalidateClientRect(&status);
			}
			return 0;
		}
		if (wParam == kTimerSearch)
		{
			RunScheduledSearch();
			return 0;
		}
		if (wParam == kTimerDirChange)
		{
			if (!gDirChangePending) return 0;
			KillTimer(hwnd, kTimerDirChange);
			if (g.shellOps > 0 || g.shellModal)
			{
				// 后台正在整批删/移/复制，或删除正由系统窗口跑着：这次重扫没有意义，
				// 收尾时统一刷一次。
				gDirChangePending = false;
				gDirChangeFull = false;
				return 0;
			}
			if (ConfirmOpen() || g.inlineOpen)
			{
				SetTimer(hwnd, kTimerDirChange, 500, nullptr);
				return 0;
			}
			gDirChangePending = false;
			bool full = gDirChangeFull;
			gDirChangeFull = false;
			Refresh(false, true, !full);
			return 0;
		}
		if (wParam == kTimerMarquee)
		{
			if (!g.marqueeActive || GetCapture() != hwnd)
			{
				g.marqueeActive = false;
				g.marqueeRect = RECT{};
				g.marqueeBase.clear();
				g.marqueeScrollX = 0;
				g.marqueeScrollY = 0;
				KillTimer(hwnd, kTimerMarquee);
				InvalidateAll();
				return 0;
			}
			TickMarquee(hwnd);
			return 0;
		}
	if (wParam == kTimerTip)
		{
			HoverTipTick();
			return 0;
		}
		break;

	case kMsgScan:
		HandleScanMessage(lParam);
		return 0;

	case kMsgSearch:
		HandleSearchMessage(lParam);
		return 0;

	case kMsgThumb:
		HandleThumbMessage(lParam);
		return 0;

	case kMsgDimension:
		HandleDimensionMessage(lParam);
		return 0;

	case kMsgFolderSize:
		HandleFolderSizeMessage(lParam);
		return 0;

	case kMsgArchive:
		// 7zG 退出了：压缩/解压可能改了当前目录，重扫一次。
		Refresh(false, true, false);
		return 0;

	case kMsgFileOp:
		// 后台移动/复制结束。
		HandleShellOpMessage(lParam);
		return 0;

	case kMsgFastRecycle:
		// 删除快路（自己写回收站）结束：收尾 + 剩下的交回 Windows。
		HandleFastRecycleMessage(lParam);
		return 0;

	case kMsgUndoDone:
		// 后台撤销/重做结束：改栈、挪缩略图缓存、选中、刷新都在这里做。
		HandleUndoDone(lParam);
		return 0;

	case kMsgDropDownload:
		HandleDropDownloadMessage(lParam);
		return 0;

	case kMsgShell:
		if (HandleShellChangeNotify(wParam, lParam))
			RefreshIcons();
		return 0;

	case kMsgDirChange:
		// 后台整批文件操作（移动/复制）或系统删除窗口正在跑，会产生成千上万条通知。它们全是
		// 同一次操作自己弄出来的，正好又是"一边删一边整页重扫"的来路，这里一律不接（第 113 条）。
		if (g.shellOps > 0 || g.shellModal) return 0;
		// 子目录里发生增删（例如在外部删掉某文件夹里的文件）：只作废该文件夹缩略图，
		// 不重扫当前列表，Windows 资源管理器里那种「文件夹预览变了」能对上。
		if (wParam == 2)
		{
			ApplyChildThumbChanges(TakeChangedChildPaths());
			return 0;
		}
		if (wParam) gDirChangeFull = true;
		if (!gDirChangePending)
		{
			gDirChangePending = true;
			SetTimer(hwnd, kTimerDirChange, 100, nullptr);
		}
		return 0;

	case WM_CLOSE:
		// 文本在 UI 线程拼好，磁盘写在后台线程，关窗立刻响应。
		SaveConfigAsync();
		SaveSessionAsync();
		DestroyWindow(hwnd);
		return 0;

	case WM_DESTROY:
		StopFileDropTarget(hwnd);
		ClosePanels();
		StopWorker();
		StopShellChangeWatch();
		StopDirectoryWatch();
		KillTimer(hwnd, kTimerCaret);
		KillTimer(hwnd, kTimerWatch);
		KillTimer(hwnd, kTimerSearch);
		KillTimer(hwnd, kTimerMarquee);
		KillTimer(hwnd, kTimerDirChange);
		DestroyHoverTipWindow();
		ClearThumbs();
		gPaint.Release();
		if (g.qr) { DeleteObject(g.qr); g.qr = nullptr; }
		if (g.iconLarge) { DestroyIcon(g.iconLarge); g.iconLarge = nullptr; }
		if (g.iconSmall) { DestroyIcon(g.iconSmall); g.iconSmall = nullptr; }
		PostQuitMessage(0);
		return 0;

	default:
		break;
	}
	return DefWindowProcW(hwnd, message, wParam, lParam);
}

