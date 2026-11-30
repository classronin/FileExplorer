#pragma once

#include <windows.h>
#include "platform/platform.h"

// 一屏由若干个子窗口（Pane）拼成，主窗口自己不画任何像素。
// 这是 Notepad++ 的结构：Notepad_plus_Window.cpp 的主窗口没有 WM_PAINT，
// NppBigSwitch.cpp 的 WM_SIZE 只 MoveWindow 子窗口。
// 好处不是"画得好看"，而是不存在"整窗重画"这个事件，也就没有中间帧可闪。

struct PaneWnd
{
	HWND hwnd = nullptr;
	// 在父窗口客户区里的位置；绘制时用 -x,-y 做视口偏移，沿用各处已有的绝对坐标绘制代码。
	int x = 0;
	int y = 0;
	int width = 0;
	int height = 0;
	PaintSurface surface;
	void (*draw)(HDC dc) = nullptr;
};

extern PaneWnd gOverlayPane;
extern bool gOverlayShown;

bool RegisterPaneClass(HINSTANCE instance);
void CreatePane(PaneWnd& pane, HWND parent, const wchar_t* name, void (*draw)(HDC dc));
void MovePane(PaneWnd& pane, const RECT& rect);
void ShowPane(PaneWnd& pane, bool show);
// 窗口隐藏时直接把内容画进它的窗口 DC：先有像素再显示，避免"先显示后绘制"的白帧。
void PaintPaneNow(PaneWnd& pane);
void DestroyPane(PaneWnd& pane);
bool IsPaneWindow(HWND hwnd);

// 失效分流：矩形落到哪个 Pane 就只失效哪个 Pane，弹层可见时只失效弹层。
void InvalidateClientRect(const RECT* rect);
void InvalidateAll();
// 弹层（右键菜单/确认框/各类面板）可见时用一块全客户区子窗口盖在上面，
// 避免子窗口把弹层裁掉；弹层关闭立刻收起。
void SyncOverlayPane();
