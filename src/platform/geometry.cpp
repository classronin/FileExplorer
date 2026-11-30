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

RECT ToolbarRect()
{
	RECT rc = ClientRect();
	int top = TitleH() + MenuH();
	return RECT{ 0, top, rc.right, top + ToolbarH() };
}

RECT SidebarRect()
{
	RECT rc = ClientRect();
	return RECT{ 0, TitleH() + MenuH() + ToolbarH(), SidebarW(), rc.bottom - StatusH() };
}

RECT SidebarSplitterRect()
{
	RECT rc = ClientRect();
	int left = SidebarW();
	return RECT{ left, TitleH() + MenuH() + ToolbarH(), left + SplitterW(), rc.bottom - StatusH() };
}

RECT ListRect()
{
	RECT rc = ClientRect();
	return RECT{ SidebarW() + SplitterW(), TitleH() + MenuH() + ToolbarH(), rc.right, rc.bottom - StatusH() };
}

RECT StatusRect()
{
	RECT rc = ClientRect();
	return RECT{ 0, rc.bottom - StatusH(), rc.right, rc.bottom };
}

RECT ContentRect()
{
	RECT rc = ClientRect();
	return RECT{ 0, TitleH() + MenuH(), rc.right, rc.bottom - StatusH() };
}

// ---------------------------------------------------------------------------
//  GDI primitives
// ---------------------------------------------------------------------------
