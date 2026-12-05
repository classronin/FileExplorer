#include "ui/sidebar_ops.h"
#include "app/app.h"
#include "app/window_input_internal.h"
#include "core/model.h"
#include "navigation/navigation.h"
#include "platform/platform.h"
#include "ui/ui.h"

namespace
{
void ReleaseIfOurs(HWND hwnd)
{
	if (hwnd && GetCapture() == hwnd) ReleaseCapture();
}
}

namespace SidebarOps
{
void ToggleGroup(int group)
{
	if (group < 0 || group >= (int)g.tabGroups.size()) return;
	ToggleTabGroup(group);
}

void OpenFolder(int ownerTab, const std::wstring& folder, bool openInNewTab)
{
	if (folder.empty()) return;
	if (openInNewTab)
	{
		OpenPathInNewTab(folder, true);
		return;
	}
	if (ownerTab >= 0 && ownerTab < (int)g.tabs.size() && ownerTab != g.tab) SwitchTab(ownerTab);
	NavigateTo(folder, true);
}

void ToggleExpand(int tab)
{
	if (tab < 0 || tab >= (int)g.tabs.size()) return;
	ToggleTabExpanded(tab);
}

void ToggleDir(const std::wstring& path)
{
	if (path.empty()) return;
	// 空目录的 `>` 常驻、点了不动（第 178 条）：没有下一层就不翻开合态。
	if (!DirExpandable(path)) return;
	ToggleDirOpen(path);
}

void CloseTabAt(int tab)
{
	if (tab < 0 || tab >= (int)g.tabs.size()) return;
	CloseTab(tab);
}

bool ActivateTab(int tab)
{
	if (tab < 0 || tab >= (int)g.tabs.size()) return false;
	// 点标签行只做一件事：激活这个标签（第 177 条）。**绝不改路径**。
	// 曾经有一版"当前视图不在树根就导航回根"：标签名跟着视图走（第 173 条）以后，
	// 这一下等于把视图拽回根、名字同时变成根名，用户看到的是"点一下名字就被偷走"，
	// 所以这个行为整条删掉——名字和视图永远同进同退，点标签不产生任何位移。
	if (tab != g.tab) SwitchTab(tab);
	return true;
}

void BeginTabPress(int tab, POINT pt, HWND hwnd)
{
	g.pressTab = tab;
	g.pressPoint = pt;
	if (hwnd) SetCapture(hwnd);
	// 这里只记住按在哪个标签上；幽灵框要等真的拖动了才出现（见 TabPressMove）。
}

void CancelTabPress()
{
	g.pressTab = -1;
}

void TabPressMove(HWND hwnd, POINT pt)
{
	if (g.pressTab < 0 || g.dragTabActive) return;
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

void DragTab(HWND hwnd, POINT pt)
{
	if (!g.dragTabActive) return;
	MoveTabDrag(hwnd, pt);
}

bool EndTabPress(HWND hwnd, POINT pt)
{
	bool handled = false;
	if (g.dragTabActive) { FinishTabDrag(hwnd); handled = true; }
	if (g.pressTab >= 0) { g.pressTab = -1; handled = true; }
	if (!handled) return false;
	ReleaseIfOurs(hwnd);
	UpdateHover(pt);
	return true;
}

void BeginScrollDrag(POINT pt, HWND hwnd)
{
	if (hwnd) SetCapture(hwnd);
	BeginSidebarScrollDrag(pt);
}

void DragScroll(POINT pt)
{
	if (!g.sidebarScrollDrag) return;
	// 拖动中：滑块顶部直接按光标像素算（Bookmark DragScrollBar 同款）。
	DragSidebarScroll(pt);
}

bool EndScrollDrag(HWND hwnd, POINT pt)
{
	if (!g.sidebarScrollDrag) return false;
	EndSidebarScrollDrag();
	ReleaseIfOurs(hwnd);
	UpdateHover(pt);
	return true;
}

void Wheel(int delta, POINT pt)
{
	// 按像素走：`delta / WHEEL_DELTA` 是整数除法，±60 这类半格会被吞成 0，
	// 精密触控板一格一格推就会"完全不动"。先用乘法再用 MulDiv。
	ScrollSidebar(-MulDiv(delta, TabRowH(), WHEEL_DELTA));
	UpdateHover(pt);
}

void MenuGroup(int group, const RECT& anchor)
{
	OpenSidebarMenu(anchor, -1, group);
}

void MenuTab(int tab, const RECT& anchor)
{
	OpenSidebarMenu(anchor, tab);
}

void MenuBlank(const RECT& anchor)
{
	OpenSidebarMenu(anchor, -1);
}
}
