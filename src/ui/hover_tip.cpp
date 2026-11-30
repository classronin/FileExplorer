#include "ui/ui.h"
#include "ui/popup_state.h"
#include "core/model.h"
#include "platform/platform.h"
#include "filesystem/filesystem.h"
#include "navigation/navigation.h"
#include "app/app.h"

#include <windows.h>
#include <cstdio>

// 悬停信息提示。
// 图片：大小 / 分辨率；视频：大小 / 时长；其它：大小。
//
// 提示框是独立的 WS_POPUP 顶层窗口（不是主窗口的子 Pane）：
// 子窗口会跟列表 Pane 争 z 序、还可能被父窗口的裁剪/失效影响，出现
// "第一次不出来、第二次才出来"。顶层 popup 永远画在所有子窗口之上。
// 加 WS_EX_TRANSPARENT：点提示框等于点它下面的行。

namespace
{
HWND gTipHwnd = nullptr;
HBRUSH gTipBrush = nullptr;
HBRUSH gTipBorderBrush = nullptr;
// 刷子是缓存的，所以必须记住它当初是用哪个颜色做的：切换主题后 g.cSurface / g.cBorder
// 会变，刷子不会自己变，于是深→浅→深之后提示框背景还是浅色（白）。
COLORREF gTipBrushColor = 0;
COLORREF gTipBorderColor = 0;

int gTipVisible = -1;      // 当前提示对应的可视索引
POINT gTipAnchor{};        // 触发提示的客户区坐标
bool gTipShown = false;
bool gTipTimerOn = false;
int gTipTries = 0;
ULONGLONG gTipDeadline = 0;
// 大目录统计途中：显示已累加到的下界，而不是干等"计算中…"。
bool gTipPartial = false;
uint64_t gTipPartialSize = 0;
RECT gTipRect{};           // 提示框自身的客户区（0 基），用于绘制
Entry gTipEntry;

constexpr wchar_t kTipClass[] = L"FileExplorerHoverTip";

int TipPad() { return S(9); }

int TipLineHeight()
{
	static int height = 0;
	if (height > 0) return height;
	HFONT font = g.fontUi ? g.fontUi : (HFONT)GetStockObject(DEFAULT_GUI_FONT);
	HDC dc = CreateCompatibleDC(nullptr);
	HGDIOBJ old = SelectObject(dc, font);
	TEXTMETRICW metrics{};
	GetTextMetricsW(dc, &metrics);
	SelectObject(dc, old);
	DeleteDC(dc);
	height = metrics.tmHeight + S(4);
	if (height <= 0) height = S(20);
	return height;
}

bool VideoEntry(const Entry& entry) { return !entry.isDir && IsVideoFile(entry.name); }
bool ImageEntry(const Entry& entry) { return !entry.isDir && IsImageFile(entry.name); }

std::wstring SizeLine(const Entry& entry)
{
	if (!entry.isDir) return L"大小：" + FormatSize(entry.size);
	// 文件夹体积要递归统计，后台算，先给出状态再原地替换。
	uint64_t folderSize = 0;
	if (!FolderSizeCached(entry.path, folderSize))
	{
		// 下界：已累加的部分只会变多，说"≥"永远不会说错。
		if (gTipPartial) return L"大小：≥ " + FormatSize(gTipPartialSize) + L"（统计中…）";
		return L"大小：计算中…";
	}
	return L"大小：" + FormatSize(folderSize);
}

// 第二行：图片给分辨率，视频给时长；其它类型返回空串（不画第二行）。
std::wstring DetailLine(const Entry& entry)
{
	if (VideoEntry(entry))
	{
		if (entry.durationSec < 0) return L"时长：读取中…";
		return L"时长：" + FormatDuration(entry.durationSec);
	}
	if (ImageEntry(entry))
	{
		if (entry.imageW <= 0 || entry.imageH <= 0) return L"分辨率：读取中…";
		wchar_t buffer[48] = {};
		swprintf_s(buffer, L"分辨率：%d × %d", entry.imageW, entry.imageH);
		return buffer;
	}
	return std::wstring();
}

void EnsureTipBrushes()
{
	// 颜色变了就重建（先删旧的，不留句柄）。只在真正要画的时候才做，不占空闲时间。
	if (!gTipBrush || gTipBrushColor != g.cSurface)
	{
		if (gTipBrush) DeleteObject(gTipBrush);
		gTipBrush = CreateSolidBrush(g.cSurface);
		gTipBrushColor = g.cSurface;
	}
	if (!gTipBorderBrush || gTipBorderColor != g.cBorder)
	{
		if (gTipBorderBrush) DeleteObject(gTipBorderBrush);
		gTipBorderBrush = CreateSolidBrush(g.cBorder);
		gTipBorderColor = g.cBorder;
	}
}

void PaintTipContent(HDC dc, const RECT& rect)
{
	if (rect.right <= rect.left || rect.bottom <= rect.top) return;
	EnsureTipBrushes();
	FillRect(dc, &rect, gTipBrush);
	FrameRect(dc, &rect, gTipBorderBrush);

	int pad = TipPad();
	int lineHeight = TipLineHeight();
	RECT first{ rect.left + pad, rect.top + S(3), rect.right - pad, rect.top + S(3) + lineHeight };
	Text(dc, SizeLine(gTipEntry), first, g.cText, g.fontUi, DT_SINGLELINE | DT_LEFT | DT_VCENTER);

	std::wstring second = DetailLine(gTipEntry);
	if (!second.empty())
	{
		RECT line{ rect.left + pad, first.bottom, rect.right - pad, first.bottom + lineHeight };
		Text(dc, second, line, g.cDim, g.fontUi, DT_SINGLELINE | DT_LEFT | DT_VCENTER);
	}
}

void PaintTip(HWND hwnd)
{
	PAINTSTRUCT ps{};
	HDC dc = BeginPaint(hwnd, &ps);
	if (!dc)
	{
		EndPaint(hwnd, &ps);
		return;
	}
	RECT rect{};
	GetClientRect(hwnd, &rect);
	PaintTipContent(dc, rect);
	EndPaint(hwnd, &ps);
}

LRESULT CALLBACK TipProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
	switch (message)
	{
	case WM_ERASEBKGND:
		return 1;
	case WM_PAINT:
		PaintTip(hwnd);
		return 0;
	case WM_NCHITTEST:
		return HTTRANSPARENT;
	case WM_MOUSEACTIVATE:
		return MA_NOACTIVATE;
	case WM_DESTROY:
		gTipHwnd = nullptr;
		gTipShown = false;
		return 0;
	}
	return DefWindowProcW(hwnd, message, wParam, lParam);
}

bool CreateTipWindow()
{
	if (gTipHwnd && IsWindow(gTipHwnd)) return true;

	static bool registered = false;
	if (!registered)
	{
		WNDCLASSEXW windowClass{ sizeof(windowClass) };
		windowClass.style = CS_DBLCLKS;
		windowClass.lpfnWndProc = TipProc;
		windowClass.hInstance = g.instance;
		windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
		windowClass.hbrBackground = nullptr;
		windowClass.lpszClassName = kTipClass;
		if (!RegisterClassExW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
		registered = true;
	}

	std::wstring title = L"";
	HWND hwnd = CreateWindowExW(
		WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
		kTipClass, title.c_str(), WS_POPUP,
		0, 0, 0, 0, g.hwnd, nullptr, g.instance, nullptr);
	if (!hwnd) return false;
	gTipHwnd = hwnd;
	return true;
}

void StopTipTimer()
{
	if (!g.hwnd || !gTipTimerOn) return;
	KillTimer(g.hwnd, kTimerTip);
	gTipTimerOn = false;
}

void ArmTipTimer()
{
	if (!g.hwnd || gTipTimerOn) return;
	// 100ms 轮询，不是一次性 600ms：定时器被清掉一次也能自愈。
	SetTimer(g.hwnd, kTimerTip, 100, nullptr);
	gTipTimerOn = true;
}

void HideTip()
{
	gTipVisible = -1;
	gTipTries = 0;
	gTipPartial = false;
	gTipPartialSize = 0;
	StopTipTimer();
	if (gTipHwnd && gTipShown)
	{
		ShowWindow(gTipHwnd, SW_HIDE);
		gTipShown = false;
	}
}

// 悬停提示只在"没有别的动作"时存在：菜单/设置/确认框开着、行内编辑、
// 拖标签/框选/拖条目，任何一个成立都不许弹，已经弹出来的当场收掉。
bool HoverTipBlocked()
{
	if (!g.hwnd) return true;
	if (PanelOpen() || ConfirmOpen() || EntityPanelOpen() || g.inlineOpen) return true;
	if (g.dragTabActive || g.marqueeActive || g.dragItem >= 0) return true;
	// topmost popup 只在主窗口是前台时出现，被切到后台就不要再弹。
	if (GetForegroundWindow() != g.hwnd) return true;
	return false;
}

void RenderTip()
{
	if (!g.hwnd) return;
	if (HoverTipBlocked()) { HideTip(); return; }
	if (!CreateTipWindow()) return;

	int pad = TipPad();
	int lineHeight = TipLineHeight();
	std::wstring first = SizeLine(gTipEntry);
	std::wstring second = DetailLine(gTipEntry);

	SIZE s1 = MeasureText(first, g.fontUi);
	int width = s1.cx;
	if (!second.empty())
	{
		SIZE s2 = MeasureText(second, g.fontUi);
		if (s2.cx > width) width = s2.cx;
	}
	width += pad * 2;
	int height = lineHeight * (second.empty() ? 1 : 2) + S(6);

	POINT anchor = gTipAnchor;
	ClientToScreen(g.hwnd, &anchor);
	int x = anchor.x + S(16);
	int y = anchor.y + S(20);

	MONITORINFO monitor{ sizeof(monitor) };
	if (GetMonitorInfoW(MonitorFromWindow(g.hwnd, MONITOR_DEFAULTTONEAREST), &monitor))
	{
		const RECT& work = monitor.rcWork;
		if (x + width > work.right - S(4)) x = anchor.x - width - S(8);
		if (y + height > work.bottom - S(4)) y = anchor.y - height - S(8);
		if (x < work.left + S(2)) x = work.left + S(2);
		if (y < work.top + S(2)) y = work.top + S(2);
	}

	gTipRect = RECT{ 0, 0, width, height };
	// 顶层窗口直接按屏幕坐标摆，不参与主窗口的子窗口 z 序。
	SetWindowPos(gTipHwnd, HWND_TOPMOST, x, y, width, height,
		SWP_NOACTIVATE | SWP_SHOWWINDOW);
	// 不等 WM_PAINT：直接往窗口 DC 上画，出像素这件事不依赖消息循环什么时候排到。
	RECT client{ 0, 0, width, height };
	HDC dc = GetDC(gTipHwnd);
	if (dc)
	{
		PaintTipContent(dc, client);
		ReleaseDC(gTipHwnd, dc);
	}
	gTipShown = true;
	InvalidateRect(gTipHwnd, nullptr, FALSE);
	UpdateWindow(gTipHwnd);
}

void ShowTip()
{
	if (!g.hwnd || gTipVisible < 0) return;
	// 驱动器视图没有"大小/创建日期"可讲，别弹空提示。
	if (DrivesView()) { HideTip(); return; }
	// 有别的动作（菜单/右键列表/设置/拖拽…）就不许出现。
	if (HoverTipBlocked()) { HideTip(); return; }
	if (gTipVisible >= (int)g.visible.size()) { HideTip(); return; }
	int entryIndex = g.visible[gTipVisible];
	if (entryIndex < 0 || entryIndex >= (int)g.entries.size()) { HideTip(); return; }
	gTipEntry = g.entries[entryIndex];
	gTipPartial = false;
	gTipPartialSize = 0;

	bool needDimension = false;
	if (gTipEntry.isDir)
	{
		// 每次都提交一次：后台只做 1 次 GetFileAttributesExW 校验缓存是否过期，
		// 过期才重新遍历；没命中缓存时它顺便就是"开始统计"。
		RequestFolderSize(gTipEntry.path);
	}
	else if (VideoEntry(gTipEntry) && gTipEntry.durationSec < 0) needDimension = true;
	else if (ImageEntry(gTipEntry) && (gTipEntry.imageW <= 0 || gTipEntry.imageH <= 0)) needDimension = true;
	if (needDimension && !DimensionPending(gTipEntry.path)) RequestDimension(gTipEntry.path);

	RenderTip();
}
}

void CloseHoverTip()
{
	HideTip();
}

// 启动时就建好提示窗口（隐藏）。首次悬停不再顺带创建窗口，
// 避免"第一次不出、第二次才出"这类只在首次出现的路径问题。
void InitHoverTip()
{
	if (!g.hwnd) return;
	CreateTipWindow();
}

// 系统 WM_MOUSEHOVER（TrackMouseEvent + TME_HOVER）到点调用：
// 这是 Win32 给 tooltip 的标准触发点，不依赖鼠标继续移动，也不依赖自建定时器。
void HoverTipHover(POINT pt)
{
	if (HoverTipBlocked()) return;
	RECT list = ListRect();
	bool over = pt.x >= list.left && pt.x < list.right && pt.y >= list.top && pt.y < list.bottom;
	int vi = over ? ItemAt(pt) : -1;
	if (vi < 0) return;
	if (gTipShown && vi == gTipVisible) return;
	if (vi != gTipVisible) HideTip();
	gTipVisible = vi;
	gTipAnchor = pt;
	gTipDeadline = GetTickCount64() + 600;
	gTipTries = 0;
	gTipPartial = false;
	gTipPartialSize = 0;
	ShowTip();
}

// 鼠标每次移动都调。目标变了才重新计时；同一行内到点还没出就补一次。
void HoverTipMouseMove(POINT pt)
{
	// 拖拽标记可能因为丢失 MouseUp 卡住；左键已抬起就不再算拖拽，
	// 否则这个标记会同时挡掉提示框和后续选中。
	if (g.dragItem >= 0 && (GetKeyState(VK_LBUTTON) & 0x8000) == 0) g.dragItem = -1;
	if (HoverTipBlocked())
	{
		if (gTipVisible >= 0 || gTipShown) HideTip();
		return;
	}
	RECT list = ListRect();
	bool over = pt.x >= list.left && pt.x < list.right && pt.y >= list.top && pt.y < list.bottom;
	int vi = over ? ItemAt(pt) : -1;
	if (vi != gTipVisible)
	{
		HideTip();
		if (vi < 0) return;
		gTipVisible = vi;
		gTipAnchor = pt;
		gTipDeadline = GetTickCount64() + 600;
		gTipTries = 0;
		ArmTipTimer();
		return;
	}
	if (vi < 0) return;
	gTipAnchor = pt;
	if (!gTipShown && GetTickCount64() >= gTipDeadline) ShowTip();
}

void HoverTipTick()
{
	if (!g.hwnd) return;
	if (gTipVisible < 0 || gTipShown)
	{
		StopTipTimer();
		return;
	}
	// 到点时如果这段时间里出现了别的动作（右键菜单、设置、拖拽…），不再弹。
	if (HoverTipBlocked())
	{
		HideTip();
		return;
	}
	if (GetTickCount64() < gTipDeadline) return;
	// 显示失败也不能每 100ms 无限重试。
	if (gTipTries >= 8)
	{
		StopTipTimer();
		return;
	}
	++gTipTries;
	ShowTip();
	if (gTipShown) StopTipTimer();
}

void HoverTipFolderSizeReady(const std::wstring& path, uint64_t size, bool partial)
{
	if (!gTipShown || !gTipEntry.isDir) return;
	if (_wcsicmp(gTipEntry.path.c_str(), path.c_str()) != 0) return;
	if (partial)
	{
		gTipPartial = true;
		gTipPartialSize = size;
	}
	else
	{
		gTipPartial = false;
		gTipPartialSize = 0;
	}
	// 文本宽度变了，按新内容重新排版。
	RenderTip();
}

// 分辨率/时长到达：提示框正显示这一项就原地换掉第二行。
void HoverTipDimensionReady(const std::wstring& path)
{
	if (!gTipShown) return;
	if (_wcsicmp(gTipEntry.path.c_str(), path.c_str()) != 0) return;
	for (int i = 0; i < (int)g.entries.size(); ++i)
	{
		if (_wcsicmp(g.entries[i].path.c_str(), path.c_str()) != 0) continue;
		gTipEntry = g.entries[i];
		break;
	}
	RenderTip();
}

void DestroyHoverTipWindow()
{
	StopTipTimer();
	gTipVisible = -1;
	if (gTipHwnd && IsWindow(gTipHwnd)) DestroyWindow(gTipHwnd);
	gTipHwnd = nullptr;
	gTipShown = false;
	if (gTipBrush) { DeleteObject(gTipBrush); gTipBrush = nullptr; }
	if (gTipBorderBrush) { DeleteObject(gTipBorderBrush); gTipBorderBrush = nullptr; }
	gTipBrushColor = 0;
	gTipBorderColor = 0;
}
