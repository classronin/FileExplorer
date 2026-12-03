#include "ui/ui.h"
#include "ui/pane.h"
#include "platform/platform.h"
#include "filesystem/filesystem.h"
#include "app/app.h"

#include <cstdio>
#include <vector>

// 删除确认（自绘，第 123 条）。
// 语义照抄 Explorer 的回收站确认框，只把外壳换成自绘：
//   · 默认键是"是"（Enter）——来自 shell32 的 SHELL_YESTOALL_MSGBOX 模板，
//     第一个按钮就是 DEFPUSHBUTTON "&Yes"（wine-mirror/wine dlls/shell32/shell32.rc）；
//   · 只有"是/否"两个键，没有"全部是"——confirm_delete_list() 调
//     SHELL_ConfirmDialogW(…, NULL)，op 为空所以 bYesToAll = FALSE（shlfileop.c:1269）；
//   · 文案同 IDS_TRASHITEM_TEXT / IDS_TRASHMULTIPLE_TEXT：单项带名字，多项只报数量。
// Esc 等同"否"。点面板外也算"否"——关掉不删是安全方向。

static bool s_open = false;
static std::vector<std::wstring> s_paths;
static int s_hover = 0;          // 1 = 取消，2 = 删除
static RECT s_panel{};
static RECT s_cancel{};
static RECT s_delete{};

static bool HitRect(const RECT& rect, POINT pt)
{
	return pt.x >= rect.left && pt.x < rect.right && pt.y >= rect.top && pt.y < rect.bottom;
}

static void LayoutConfirm()
{
	RECT client = ClientRect();
	int width = S(396);
	int height = S(168);
	int left = client.left + (client.right - client.left - width) / 2;
	int top = client.top + (client.bottom - client.top - height) / 2;
	s_panel = RECT{ left, top, left + width, top + height };

	int buttonW = S(86);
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
	if (g.hwnd)
	{
		SyncOverlayPane();
		InvalidateAll();
	}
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
	if (g.hwnd) InvalidateAll();
	DeletePathsToRecycle(paths);
}

static void CancelConfirm()
{
	if (!s_open) return;
	s_open = false;
	s_paths.clear();
	s_hover = 0;
	if (g.hwnd) InvalidateAll();
}

// 单项：把名字带上（太长就截断，面板高度只有两行正文）。
static std::wstring ConfirmMessage()
{
	if (s_paths.size() > 1)
		return L"确实要将这 " + std::to_wstring(s_paths.size()) + L" 个项目放入回收站吗？";

	std::wstring name = LeafLabel(s_paths[0]);
	if (name.size() > 56) name = name.substr(0, 55) + L"…";
	return L"确实要将“" + name + L"”放入回收站吗？";
}

void DrawConfirm(HDC dc)
{
	if (!s_open) return;
	LayoutConfirm();

	// 阴影只往右下丢 4px，和菜单同一档；面板圆角、边框都跟菜单一致。
	Fill(dc, RECT{ s_panel.left + S(4), s_panel.top + S(4), s_panel.right + S(4), s_panel.bottom + S(4) },
		Mix(g.cBg, RGB(0, 0, 0), 26));
	RoundFill(dc, s_panel, S(6), g.cSurface);
	RoundFrame(dc, s_panel, S(6), g.cBorder, 1);

	RECT title{ s_panel.left + S(18), s_panel.top + S(12), s_panel.right - S(18), s_panel.top + S(38) };
	Text(dc, L"删除确认", title, g.cText, g.fontBold, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);

	std::wstring message = ConfirmMessage();
	RECT body{ s_panel.left + S(18), s_panel.top + S(44), s_panel.right - S(18), s_panel.bottom - S(56) };
	Text(dc, message, body, g.cText, g.fontUi, DT_WORDBREAK | DT_NOPREFIX);

	// 取消：描边按钮，悬停只加一层浅底。
	if (s_hover == 1) RoundFill(dc, s_cancel, S(4), g.cHover);
	RoundFrame(dc, s_cancel, S(4), g.cBorder, 1);
	Text(dc, L"取消", s_cancel, g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);

	// 删除：默认键。默认态用内缩一圈的白描边表示——跟 Win32 的
	// DEFPUSHBUTTON 焦点框同一个意思，但不依赖系统主题（暗色下也看得见）。
	COLORREF danger = s_hover == 2 ? Mix(g.cDanger, RGB(255, 255, 255), 14) : g.cDanger;
	RoundFill(dc, s_delete, S(4), danger);
	RECT ring{ s_delete.left + S(2), s_delete.top + S(2), s_delete.right - S(2), s_delete.bottom - S(2) };
	RoundFrame(dc, ring, S(3), Mix(g.cDanger, RGB(255, 255, 255), 62), 1);
	Text(dc, L"删除", s_delete, RGB(255, 255, 255), g.fontUi,
		DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
}

bool ConfirmMouseMove(POINT pt)
{
	if (!s_open) return false;
	int hover = 0;
	if (HitRect(s_cancel, pt)) hover = 1;
	else if (HitRect(s_delete, pt)) hover = 2;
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
	if (HitRect(s_delete, pt)) AcceptConfirm();
	else if (HitRect(s_cancel, pt)) CancelConfirm();
	else if (!HitRect(s_panel, pt)) CancelConfirm();
	return true;
}

bool ConfirmKeyDown(WPARAM vk)
{
	if (!s_open) return false;
	if (vk == VK_RETURN) AcceptConfirm();
	else if (vk == VK_ESCAPE) CancelConfirm();
	return true;
}
