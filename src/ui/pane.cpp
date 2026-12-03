#include "ui/pane.h"
#include "ui/ui.h"
#include "ui/popup_state.h"
#include "core/model.h"
#include "platform/platform.h"
#include "app/app.h"

#include <windowsx.h>
#include <algorithm>

namespace
{
constexpr wchar_t kPaneClass[] = L"FileExplorerPane";
constexpr int kMaxPanes = 8;
PaneWnd* gPanes[kMaxPanes]{};
int gPaneCount = 0;
bool gClassRegistered = false;

PaneWnd* PaneOf(HWND hwnd)
{
	return reinterpret_cast<PaneWnd*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

LRESULT CALLBACK PaneProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
	PaneWnd* pane = PaneOf(hwnd);
	switch (message)
	{
	case WM_ERASEBKGND:
		return 1;

	case WM_PAINT:
	{
		PAINTSTRUCT ps{};
		HDC target = BeginPaint(hwnd, &ps);
		if (target && pane && pane->draw)
		{
			RECT rc{};
			GetClientRect(hwnd, &rc);
			HDC dc = pane->surface.Begin(target, rc);
			if (dc)
			{
				int saved = SaveDC(dc);
				SetViewportOrgEx(dc, -pane->x, -pane->y, nullptr);
				IntersectClipRect(dc, pane->x, pane->y, pane->x + rc.right, pane->y + rc.bottom);
				pane->draw(dc);
				RestoreDC(dc, saved);
				pane->surface.End(target);
			}
			else
			{
				Fill(target, rc, g.cBg);
			}
		}
		EndPaint(hwnd, &ps);
		return 0;
	}

	case WM_SIZE:
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;

	case WM_NCHITTEST:
		// Pane 只管画，不参与命中：整个区域对鼠标透明，消息落回主窗口，
		// 现有的 hover/点击/拖拽/框选/缩放逻辑因此只有一份，不会被拆成两套。
		return HTTRANSPARENT;

	case WM_PRINTCLIENT:
		if (pane && pane->draw)
		{
			RECT rc{};
			GetClientRect(hwnd, &rc);
			int saved = SaveDC((HDC)wParam);
			SetViewportOrgEx((HDC)wParam, -pane->x, -pane->y, nullptr);
			pane->draw((HDC)wParam);
			RestoreDC((HDC)wParam, saved);
		}
		return 0;
	}

	return DefWindowProcW(hwnd, message, wParam, lParam);
}
}

PaneWnd gOverlayPane;
bool gOverlayShown = false;

bool RegisterPaneClass(HINSTANCE instance)
{
	if (gClassRegistered) return true;
	WNDCLASSEXW windowClass{ sizeof(windowClass) };
	// 只有 CS_DBLCLKS：没有 CS_HREDRAW/CS_VREDRAW，系统就不会在改尺寸时自己失效整窗。
	windowClass.style = CS_DBLCLKS;
	windowClass.lpfnWndProc = PaneProc;
	windowClass.hInstance = instance;
	windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	windowClass.hbrBackground = nullptr;
	windowClass.lpszClassName = kPaneClass;
	if (!RegisterClassExW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
	gClassRegistered = true;
	return true;
}

void CreatePane(PaneWnd& pane, HWND parent, const wchar_t* name, void (*draw)(HDC dc))
{
	if (!parent) return;
	static int created = 0;
	wchar_t title[64];
	swprintf_s(title, L"pane%d", ++created);
	HWND hwnd = CreateWindowExW(0, kPaneClass, title,
		WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
		0, 0, 0, 0, parent, nullptr, g.instance, nullptr);
	if (!hwnd) return;
	pane.hwnd = hwnd;
	pane.draw = draw;
	SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&pane));
	if (gPaneCount < kMaxPanes) gPanes[gPaneCount++] = &pane;
	(void)name;
}

void MovePane(PaneWnd& pane, const RECT& rect)
{
	if (!pane.hwnd) return;
	pane.x = rect.left;
	pane.y = rect.top;
	pane.width = rect.right - rect.left;
	pane.height = rect.bottom - rect.top;
	if (pane.width < 0) pane.width = 0;
	if (pane.height < 0) pane.height = 0;
	SetWindowPos(pane.hwnd, nullptr, pane.x, pane.y, pane.width, pane.height,
		SWP_NOZORDER | SWP_NOACTIVATE);
}

void ShowPane(PaneWnd& pane, bool show)
{
	if (!pane.hwnd) return;
	ShowWindow(pane.hwnd, show ? SW_SHOWNA : SW_HIDE);
}

// 隐藏状态下也能画：拿窗口自己的 DC 直接画一遍，显示时已经是正确像素，没有白帧。
void PaintPaneNow(PaneWnd& pane)
{
	if (!pane.hwnd || !pane.draw) return;
	RECT rc{};
	GetClientRect(pane.hwnd, &rc);
	if (rc.right <= 0 || rc.bottom <= 0) return;
	HDC target = GetDC(pane.hwnd);
	if (!target) return;
	HDC dc = pane.surface.Begin(target, rc);
	if (dc)
	{
		int saved = SaveDC(dc);
		SetViewportOrgEx(dc, -pane.x, -pane.y, nullptr);
		IntersectClipRect(dc, pane.x, pane.y, pane.x + rc.right, pane.y + rc.bottom);
		pane.draw(dc);
		RestoreDC(dc, saved);
		pane.surface.End(target);
	}
	ReleaseDC(pane.hwnd, target);
	if (IsWindowVisible(pane.hwnd)) ValidateRect(pane.hwnd, nullptr);
}

void DestroyPane(PaneWnd& pane)
{
	for (int i = 0; i < gPaneCount; ++i)
	{
		if (gPanes[i] != &pane) continue;
		for (int j = i; j < gPaneCount - 1; ++j) gPanes[j] = gPanes[j + 1];
		--gPaneCount;
		break;
	}
	if (pane.hwnd)
	{
		SetWindowLongPtrW(pane.hwnd, GWLP_USERDATA, 0);
		DestroyWindow(pane.hwnd);
		pane.hwnd = nullptr;
	}
	pane.surface.Release();
}

bool IsPaneWindow(HWND hwnd)
{
	if (!hwnd) return false;
	wchar_t cls[64]{};
	if (!GetClassNameW(hwnd, cls, 64)) return false;
	return wcscmp(cls, kPaneClass) == 0;
}

void InvalidateClientRect(const RECT* rect)
{
	SyncOverlayPane();
	if (gOverlayShown)
	{
		if (gOverlayPane.hwnd) InvalidateRect(gOverlayPane.hwnd, nullptr, FALSE);
		return;
	}
	// 设置/关于面板是独立子窗口，重绘底下任何 Pane 之前先把它顶回最上层，
	// 否则列表整片重画时会盖住它（表现为面板一显一隐）。
	if (EntityPanelOpen()) RaiseEntityPanel();
	RECT rc{};
	if (rect) rc = *rect;
	else
	{
		if (!g.hwnd) return;
		GetClientRect(g.hwnd, &rc);
	}
	for (int i = 0; i < gPaneCount; ++i)
	{
		PaneWnd* pane = gPanes[i];
		if (!pane || !pane->hwnd) continue;
		int left = rc.left > pane->x ? rc.left : pane->x;
		int top = rc.top > pane->y ? rc.top : pane->y;
		int right = rc.right < pane->x + pane->width ? rc.right : pane->x + pane->width;
		int bottom = rc.bottom < pane->y + pane->height ? rc.bottom : pane->y + pane->height;
		if (right <= left || bottom <= top) continue;
		RECT local{ left - pane->x, top - pane->y, right - pane->x, bottom - pane->y };
		InvalidateRect(pane->hwnd, &local, FALSE);
	}
	// 父窗口只负责 Pane 没盖到的缝，通常为空。
	if (g.hwnd) InvalidateRect(g.hwnd, &rc, FALSE);
}

void InvalidateAll()
{
	SyncOverlayPane();
	if (gOverlayShown)
	{
		if (gOverlayPane.hwnd) InvalidateRect(gOverlayPane.hwnd, nullptr, FALSE);
		return;
	}
	if (EntityPanelOpen()) RaiseEntityPanel();
	for (int i = 0; i < gPaneCount; ++i)
	{
		if (gPanes[i] && gPanes[i]->hwnd) InvalidateRect(gPanes[i]->hwnd, nullptr, FALSE);
	}
	if (g.hwnd) InvalidateRect(g.hwnd, nullptr, FALSE);
}

void SyncOverlayPane()
{
	// 标签拖拽的幽灵框会跨出侧栏（画在 DrawSidebar 里），同样需要一层整窗覆盖才不会被裁掉。
	// 删除确认是居中的模态面板，同理：要整窗重画，否则只刷脏区会被列表裁掉。
	bool want = AnyPanelOpen() || ConfirmOpen() || g.dragTabActive;
	if (want == gOverlayShown) return;
	if (!gOverlayPane.hwnd)
	{
		if (!want) return;
		CreatePane(gOverlayPane, g.hwnd, L"overlay", DrawAll);
		if (!gOverlayPane.hwnd) return;
	}
	gOverlayShown = want;
	if (want)
	{
		RECT rc = ClientRect();
		MovePane(gOverlayPane, rc);
		SetWindowPos(gOverlayPane.hwnd, HWND_TOP, 0, 0, 0, 0,
			SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
		// 设置/作者面板本身就是子窗口，别被弹层压住。
		if (EntityPanelOpen()) RaiseEntityPanel();
		InvalidateRect(gOverlayPane.hwnd, nullptr, FALSE);
	}
	else
	{
		ShowWindow(gOverlayPane.hwnd, SW_HIDE);
		// 弹层收起，底下的 Pane 需要恢复成当前状态。
		for (int i = 0; i < gPaneCount; ++i)
		{
			if (gPanes[i] && gPanes[i]->hwnd && gPanes[i] != &gOverlayPane)
				InvalidateRect(gPanes[i]->hwnd, nullptr, FALSE);
		}
	}
}
