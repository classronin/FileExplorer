#include "platform/platform.h"
#include "core/model.h"

int S(int value)
{
	return MulDiv(value, g.dpi, 96);
}

int TitleH() { return S(34); }
int MenuH() { return S(28); }
int ToolbarH() { return S(42); }
int SidebarW() { return S(g.sidebarWidth); }
int SplitterW() { return S(5); }
int StatusH() { return S(26); }
int TabRowH() { return S(30); }

RECT ClientRect()
{
	RECT rc{};
	if (g.hwnd) GetClientRect(g.hwnd, &rc);
	return rc;
}

RECT TitleRect()
{
	RECT rc = ClientRect();
	return RECT{ 0, 0, rc.right, TitleH() };
}

RECT MenuBarRect()
{
	RECT rc = ClientRect();
	return RECT{ 0, TitleH(), rc.right, TitleH() + MenuH() };
}

// 工具栏只占"视图面板"那一段宽度（第 113 条）：左边让给标签面板，
// 所以起点是侧栏 + 分隔线，而不是 0。侧栏自己往上长到菜单栏下沿。
RECT ToolbarRect()
{
	RECT rc = ClientRect();
	int top = TitleH() + MenuH();
	int left = SidebarW() + SplitterW();
	return RECT{ left, top, rc.right, top + ToolbarH() };
}

RECT SidebarRect()
{
	RECT rc = ClientRect();
	// 侧栏一通到底：状态栏只占视图那段宽度，左边这块归标签面板（资源管理器的样子）。
	return RECT{ 0, TitleH() + MenuH(), SidebarW(), rc.bottom };
}

RECT SidebarSplitterRect()
{
	RECT rc = ClientRect();
	int left = SidebarW();
	return RECT{ left, TitleH() + MenuH(), left + SplitterW(), rc.bottom };
}

RECT ListRect()
{
	RECT rc = ClientRect();
	return RECT{ SidebarW() + SplitterW(), TitleH() + MenuH() + ToolbarH(), rc.right, rc.bottom - StatusH() };
}

RECT StatusRect()
{
	RECT rc = ClientRect();
	// 状态栏的左边界就是视图（列表）的左边界；左边让给标签面板，不再铺满整窗。
	return RECT{ SidebarW() + SplitterW(), rc.bottom - StatusH(), rc.right, rc.bottom };
}

RECT ContentRect()
{
	RECT rc = ClientRect();
	return RECT{ 0, TitleH() + MenuH(), rc.right, rc.bottom - StatusH() };
}

// ---------------------------------------------------------------------------
//  GDI primitives
// ---------------------------------------------------------------------------
