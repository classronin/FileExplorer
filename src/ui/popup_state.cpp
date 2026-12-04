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
#include <windowsx.h>

PanelState panel;

struct EntityPanelState
{
	HWND hwnd = nullptr;
	EntityPanelKind kind = EntityNone;
	int baseWidth = 0;
	int baseHeight = 0;
	PaintSurface surface;
};

static EntityPanelState entityPanel;
static bool entityClassRegistered = false;
static const wchar_t kEntityPanelClass[] = L"FileExplorerEntityPanel";

static void EntityPanelPlacement(int width, int height, int& x, int& y)
{
	// 居中基准是主窗口客户区，不是文件列表视图区。
	RECT client = ClientRect();
	x = client.left + (client.right - client.left - width) / 2;
	y = client.top + (client.bottom - client.top - height) / 2;
	if (x < client.left + S(6)) x = client.left + S(6);
	if (y < client.top + S(6)) y = client.top + S(6);
	if (x + width > client.right - S(6)) x = client.right - width - S(6);
	if (y + height > client.bottom - S(6)) y = client.bottom - height - S(6);
}

// 隐藏状态下先画一遍：显示时窗口里已经是正确像素，不会先白一帧。
static void PaintEntityPanelNow()
{
	if (!entityPanel.hwnd || !IsWindow(entityPanel.hwnd)) return;
	RECT rc{};
	GetClientRect(entityPanel.hwnd, &rc);
	if (rc.right <= 0 || rc.bottom <= 0) return;
	HDC target = GetDC(entityPanel.hwnd);
	if (!target) return;
	HDC dc = entityPanel.surface.Begin(target, rc);
	if (dc)
	{
		panel.rect = rc;
		if (entityPanel.kind == EntitySettings) DrawSettings(dc);
		else if (entityPanel.kind == EntityAuthor) DrawAuthor(dc);
		entityPanel.surface.End(target);
	}
	ReleaseDC(entityPanel.hwnd, target);
}

static LRESULT CALLBACK EntityPanelProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
	switch (message)
	{
	case WM_CREATE:
	{
		entityPanel.hwnd = hwnd;
		RECT rc = {};
		GetClientRect(hwnd, &rc);
		panel.rect = rc;
		panel.hoverControl = 0;
		return 0;
	}
	case WM_ERASEBKGND:
		return 1;
	case WM_PAINT:
	{
		PAINTSTRUCT ps = {};
		HDC target = BeginPaint(hwnd, &ps);
		if (target)
		{
			RECT rc = {};
			GetClientRect(hwnd, &rc);
			panel.rect = rc;
			HDC dc = entityPanel.surface.Begin(target, rc);
			if (dc)
			{
				if (entityPanel.kind == EntitySettings) DrawSettings(dc);
				else if (entityPanel.kind == EntityAuthor) DrawAuthor(dc);
				entityPanel.surface.End(target);
			}
		}
		EndPaint(hwnd, &ps);
		return 0;
	}
	case WM_NCHITTEST:
		return HTCLIENT;
	case WM_SETCURSOR:
		if (LOWORD(lParam) == HTCLIENT)
		{
			POINT pt = {};
			GetCursorPos(&pt);
			ScreenToClient(hwnd, &pt);
			RECT rc = {};
			GetClientRect(hwnd, &rc);
			RECT closeRect = PanelCloseRect(rc);
			SetCursor(LoadCursorW(nullptr, PtInRect(&closeRect, pt) ? IDC_HAND : IDC_ARROW));
			return TRUE;
		}
		break;
	case WM_MOUSEMOVE:
	{
		POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		RECT rc = {};
		GetClientRect(hwnd, &rc);
		panel.rect = rc;
		panel.hoverControl = 0;
		if (entityPanel.kind == EntitySettings) SettingsMouseMove(pt);
		RECT closeRect = PanelCloseRect(panel.rect);
		if (PtInRect(&closeRect, pt)) panel.hoverControl = 100;
		TRACKMOUSEEVENT track = { sizeof(track), TME_LEAVE, hwnd, 0 };
		TrackMouseEvent(&track);
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	}
	case WM_MOUSELEAVE:
		panel.hoverControl = 0;
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	case WM_MOUSEWHEEL:
		return 0;
	case WM_LBUTTONDOWN:
	{
		SetFocus(hwnd);
		RECT rc = {};
		GetClientRect(hwnd, &rc);
		panel.rect = rc;
		POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		RECT closeRect = PanelCloseRect(panel.rect);
		if (PtInRect(&closeRect, pt))
		{
			DestroyWindow(hwnd);
			return 0;
		}
		if (entityPanel.kind == EntitySettings) SettingsClick(pt);
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	}
	case WM_KEYDOWN:
		if (wParam == VK_ESCAPE)
		{
			DestroyWindow(hwnd);
			return 0;
		}
		break;
	case WM_CLOSE:
		DestroyWindow(hwnd);
		return 0;
	case WM_DESTROY:
		entityPanel.surface.Release();
		if (entityPanel.hwnd == hwnd) entityPanel.hwnd = nullptr;
		entityPanel.kind = EntityNone;
		if (g.hwnd && IsWindow(g.hwnd)) InvalidateAll();
		return 0;
	}
	return DefWindowProcW(hwnd, message, wParam, lParam);
}

void OpenEntityPanel(EntityPanelKind kind, int baseWidth, int baseHeight)
{
	if (!g.hwnd || baseWidth <= 0 || baseHeight <= 0) return;
	ClosePanels();

	if (!entityClassRegistered)
	{
		WNDCLASSEXW windowClass = { sizeof(windowClass) };
		// 不带 CS_HREDRAW/CS_VREDRAW：改尺寸时不整窗失效，避免中间帧。
		windowClass.style = CS_DBLCLKS;
		windowClass.lpfnWndProc = EntityPanelProc;
		windowClass.hInstance = g.instance;
		windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
		windowClass.hbrBackground = nullptr;
		windowClass.lpszClassName = kEntityPanelClass;
		if (!RegisterClassExW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
		entityClassRegistered = true;
	}

	int width = S(baseWidth);
	int height = S(baseHeight);
	int x = 0;
	int y = 0;
	EntityPanelPlacement(width, height, x, y);
	entityPanel.kind = kind;
	entityPanel.baseWidth = baseWidth;
	entityPanel.baseHeight = baseHeight;
	// 建的时候不显示，先画好再显示，并且显式放到最上层：
	// 否则列表 Pane 重绘时会把面板盖掉，出现"一显一隐"。
	HWND hwnd = CreateWindowExW(0, kEntityPanelClass, L"",
		WS_CHILD | WS_CLIPCHILDREN, x, y, width, height,
		g.hwnd, nullptr, g.instance, nullptr);
	if (!hwnd)
	{
		entityPanel.kind = EntityNone;
		entityPanel.hwnd = nullptr;
		return;
	}
	entityPanel.hwnd = hwnd;
	PaintEntityPanelNow();
	SetWindowPos(hwnd, HWND_TOP, x, y, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
	SetFocus(hwnd);
}

bool EntityPanelOpen()
{
	return entityPanel.hwnd != nullptr && IsWindow(entityPanel.hwnd) != FALSE;
}

void CloseEntityPanel()
{
	HWND hwnd = entityPanel.hwnd;
	entityPanel.hwnd = nullptr;
	entityPanel.kind = EntityNone;
	if (hwnd && IsWindow(hwnd)) DestroyWindow(hwnd);
}

void RepositionEntityPanel()
{
	if (!EntityPanelOpen() || entityPanel.baseWidth <= 0 || entityPanel.baseHeight <= 0) return;
	int width = S(entityPanel.baseWidth);
	int height = S(entityPanel.baseHeight);
	int x = 0;
	int y = 0;
	EntityPanelPlacement(width, height, x, y);
	SetWindowPos(entityPanel.hwnd, HWND_TOP, x, y, width, height, SWP_NOACTIVATE);
}

void InvalidateEntityPanel()
{
	if (EntityPanelOpen()) InvalidateRect(entityPanel.hwnd, nullptr, FALSE);
}

RECT PanelCloseRect(const RECT& content)
{
	int size = S(24);
	return { content.right - S(10) - size, content.top + S(8),
		content.right - S(10), content.top + S(8) + size };
}

void DrawPanelClose(HDC dc, const RECT& content, bool hot)
{
	RECT box = PanelCloseRect(content);
	if (hot) RoundFill(dc, box, S(4), g.cHover);
	int cx = (box.left + box.right) / 2;
	int cy = (box.top + box.bottom) / 2;
	int mark = S(4);
	COLORREF color = hot ? g.cText : g.cDim;
	Line(dc, cx - mark, cy - mark, cx + mark, cy + mark, color);
	Line(dc, cx + mark, cy - mark, cx - mark, cy + mark, color);
}

SIZE MeasureText(const std::wstring& text, HFONT font)
{
	SIZE size{};
	HDC dc = GetDC(g.hwnd);
	if (dc)
	{
		HGDIOBJ old = SelectObject(dc, font ? font : g.fontUi);
		GetTextExtentPoint32W(dc, text.c_str(), (int)text.size(), &size);
		SelectObject(dc, old);
		ReleaseDC(g.hwnd, dc);
	}
	return size;
}

int TextCaretX(HDC dc, const std::wstring& text, int caret, HFONT font)
{
	if (caret < 0) caret = 0;
	if (caret > (int)text.size()) caret = (int)text.size();
	HGDIOBJ old = SelectObject(dc, font ? font : g.fontUi);
	SIZE size{};
	std::wstring prefix = text.substr(0, caret);
	GetTextExtentPoint32W(dc, prefix.c_str(), (int)prefix.size(), &size);
	SelectObject(dc, old);
	return size.cx;
}

void PlacePanel(int width, int height, const RECT& anchor)
{
	RECT client = ClientRect();
	int x = anchor.left;
	int y = anchor.bottom + S(2);
	if (x + width > client.right - S(6)) x = client.right - width - S(6);
	if (y + height > client.bottom - S(6)) y = anchor.top - height - S(2);
	if (x < S(6)) x = S(6);
	if (y < S(6)) y = S(6);
	panel.rect = RECT{ x, y, x + width, y + height };
}
// 所有弹层（菜单/地址栏列表/Shell 右键菜单）统一从这里开：
// 弹层一出现就把悬停提示收掉，提示框只在"没有别的动作"的时候存在。
void OpenPanel(PanelType type)
{
	if (type != PNone && panel.type == PNone) CloseHoverTip();
	panel.type = type;
}
bool MenuOpen() { return panel.type == PMenu; }
bool MenuOpenFor(int source) { return panel.type == PMenu && panel.source == source; }
// 只有真正的弹层（菜单/面板/确认框）才需要盖一层全屏子窗口；
// inline 编辑是画在列表 Pane 里的，不算弹层。
bool AnyPanelOpen() { return panel.type != PNone; }
bool PanelOpen() { return panel.type != PNone || g.inlineOpen; }

void RaiseEntityPanel()
{
	if (entityPanel.hwnd && IsWindow(entityPanel.hwnd))
		SetWindowPos(entityPanel.hwnd, HWND_TOP, 0, 0, 0, 0,
			SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void ClosePanels()
{
	// 弹层消失/切换的同一个入口顺带收掉悬停提示：提示只属于"什么都没有"的时刻。
	CloseHoverTip();
	CloseEntityPanel();
	panel.type = PNone;
	panel.items.clear();
	panel.hover = -1;
	panel.hoverRow = -1;
	panel.hoverControl = 0;
	panel.addressEntries.clear();
	panel.addressScroll = 0;
	// 二级菜单跟着一级菜单一起收，不能留一个孤儿浮在那里（第 157 条）。
	panel.subOpen = false;
	panel.subParent = -1;
	panel.subItems.clear();
	panel.subHover = -1;
	if (g.hwnd) InvalidateAll();
}
void DrawPanelFrame(HDC dc, RECT rect)
{
	Fill(dc, RECT{ rect.left + S(2), rect.top + S(2), rect.right + S(2), rect.bottom + S(2) },
		Mix(g.cBg, RGB(0, 0, 0), 14));
	Fill(dc, rect, g.cSurface);
	Frame(dc, rect, g.cBorder);
}

void DrawTick(HDC dc, RECT box, COLORREF color)
{
	int cx = (box.left + box.right) / 2;
	int cy = (box.top + box.bottom) / 2;
	HPEN pen = CreatePen(PS_SOLID, S(2), color);
	HGDIOBJ old = SelectObject(dc, pen);
	MoveToEx(dc, cx - S(4), cy, nullptr);
	LineTo(dc, cx - S(1), cy + S(3));
	LineTo(dc, cx + S(5), cy - S(4));
	SelectObject(dc, old);
	DeleteObject(pen);
}

void DrawChevronSmall(HDC dc, RECT box, int direction, COLORREF color)
{
	int cx = (box.left + box.right) / 2;
	int cy = (box.top + box.bottom) / 2;
	int arm = S(3);
	POINT points[3];
	if (direction < 0)
	{
		points[0] = { cx + arm, cy - arm };
		points[1] = { cx - arm, cy };
		points[2] = { cx + arm, cy + arm };
	}
	else
	{
		points[0] = { cx - arm, cy - arm };
		points[1] = { cx + arm, cy };
		points[2] = { cx - arm, cy + arm };
	}
	HPEN pen = CreatePen(PS_SOLID, S(2), color);
	HGDIOBJ old = SelectObject(dc, pen);
	Polyline(dc, points, 3);
	SelectObject(dc, old);
	DeleteObject(pen);
}

// ---------------------------------------------------------------------------
//  Menus
// ---------------------------------------------------------------------------
