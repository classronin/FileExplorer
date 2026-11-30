#include "ui/ui.h"
#include "ui/pane.h"
#include "platform/platform.h"
#include "app/app.h"

#include <cstdio>
#include <vector>

static bool s_open = false;
static std::vector<std::wstring> s_paths;
static int s_hover = 0;
static RECT s_panel{};
static RECT s_cancel{};
static RECT s_delete{};

static void LayoutConfirm()
{
	RECT client = ClientRect();
	int width = S(390);
	int height = S(166);
	int left = client.left + (client.right - client.left - width) / 2;
	int top = client.top + (client.bottom - client.top - height) / 2;
	s_panel = RECT{ left, top, left + width, top + height };

	int buttonW = S(84);
	int buttonH = S(28);
	int bottom = s_panel.bottom - S(14);
	s_delete = RECT{ s_panel.right - S(14) - buttonW, bottom - buttonH, s_panel.right - S(14), bottom };
	s_cancel = RECT{ s_delete.left - S(8) - buttonW, bottom - buttonH, s_delete.left - S(8), bottom };
}

void OpenDeleteConfirm(const std::vector<std::wstring>& paths)
{
	if (paths.empty()) return;
	CloseEntityPanel();
	CloseHoverTip();
	s_paths = paths;
	s_open = true;
	s_hover = 0;
	LayoutConfirm();
	if (g.hwnd) InvalidateAll();
}

bool ConfirmOpen()
{
	return s_open;
}

static void AcceptConfirm()
{
	if (!s_open) return;
	std::vector<std::wstring> paths = s_paths;
	s_open = false;
	s_paths.clear();
	s_hover = 0;
	DeletePathsToRecycle(paths);
	if (g.hwnd) InvalidateAll();
}

static void CancelConfirm()
{
	s_open = false;
	s_paths.clear();
	s_hover = 0;
	if (g.hwnd) InvalidateAll();
}

void DrawConfirm(HDC dc)
{
	if (!s_open) return;
	LayoutConfirm();

	Fill(dc, RECT{ s_panel.left + S(3), s_panel.top + S(3), s_panel.right + S(3), s_panel.bottom + S(3) },
		Mix(g.cBg, RGB(0, 0, 0), 24));
	RoundFill(dc, s_panel, S(6), g.cSurface);
	RoundFrame(dc, s_panel, S(6), g.cBorder, 1);

	RECT title{ s_panel.left + S(18), s_panel.top + S(12), s_panel.right - S(18), s_panel.top + S(38) };
	Text(dc, L"删除确认", title, g.cText, g.fontBold, DT_SINGLELINE | DT_VCENTER);

	wchar_t message[160] = {};
	swprintf_s(message, L"确定要将选中的 %d 项移到回收站吗？", (int)s_paths.size());
	RECT body{ s_panel.left + S(18), s_panel.top + S(44), s_panel.right - S(18), s_panel.bottom - S(54) };
	Text(dc, message, body, g.cText, g.fontUi, DT_WORDBREAK | DT_NOPREFIX);

	if (s_hover == 1) RoundFill(dc, s_cancel, S(4), g.cHover);
	RoundFrame(dc, s_cancel, S(4), g.cBorder, 1);
	Text(dc, L"取消", s_cancel, g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_CENTER);

	COLORREF danger = s_hover == 2 ? Mix(g.cDanger, RGB(255, 255, 255), 14) : g.cDanger;
	RoundFill(dc, s_delete, S(4), danger);
	Text(dc, L"删除", s_delete, RGB(255, 255, 255), g.fontUi,
		DT_SINGLELINE | DT_VCENTER | DT_CENTER);
}

bool ConfirmMouseMove(POINT pt)
{
	if (!s_open) return false;
	int hover = 0;
	if (pt.x >= s_cancel.left && pt.x < s_cancel.right && pt.y >= s_cancel.top && pt.y < s_cancel.bottom) hover = 1;
	else if (pt.x >= s_delete.left && pt.x < s_delete.right && pt.y >= s_delete.top && pt.y < s_delete.bottom) hover = 2;
	if (hover != s_hover)
	{
		s_hover = hover;
		if (g.hwnd) InvalidateAll();
	}
	return true;
}

bool ConfirmLeftClick(POINT pt)
{
	if (!s_open) return false;
	if (pt.x >= s_delete.left && pt.x < s_delete.right && pt.y >= s_delete.top && pt.y < s_delete.bottom)
		AcceptConfirm();
	else if (pt.x >= s_cancel.left && pt.x < s_cancel.right && pt.y >= s_cancel.top && pt.y < s_cancel.bottom)
		CancelConfirm();
	else if (!PtInRect(&s_panel, pt))
		CancelConfirm();
	return true;
}

bool ConfirmKeyDown(WPARAM vk)
{
	if (!s_open) return false;
	if (vk == VK_RETURN) AcceptConfirm();
	else if (vk == VK_ESCAPE) CancelConfirm();
	return true;
}
