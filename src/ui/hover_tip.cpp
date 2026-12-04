#include "ui/ui.h"
#include "ui/popup_state.h"
#include "core/model.h"
#include "platform/platform.h"
#include "filesystem/filesystem.h"
#include "navigation/navigation.h"
#include "app/app.h"

#include <windows.h>
#include <cstdio>
#include <string>
#include <vector>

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

// 地址栏提示：悬停地址栏时弹整条长路径（8.3 短名显示下唯一能看到全文的地方）。
// gTipVisible 用 -2 当“地址栏”这个特殊的悬停目标，-1 仍然是“没有目标”。
bool gTipAddressMode = false;
constexpr int kTipAddressVisible = -2;

// 后退/前进按钮提示：显示"下一站"是什么，和资源管理器一样。
// 这是唯一能把历史栈看出来的地方——栈里有什么，悬停就知道。
std::wstring gTipChromeText;
constexpr int kTipChromeVisible = -3;

constexpr wchar_t kTipClass[] = L"FileExplorerHoverTip";

int TipPad() { return S(9); }

// 行高 = 字体自身的 tmHeight（含上伸/下伸），不再额外加 4px：
// 原来一行是 tmHeight+4，三行提示比资源管理器的 tooltip 松一截（第 148 条）。
// 也不做 static 缓存：缓存的是当初那个字体的度量，设置里改字号后行高会留在旧值。
int TipLineHeight()
{
	HFONT font = g.fontUi ? g.fontUi : (HFONT)GetStockObject(DEFAULT_GUI_FONT);
	HDC dc = CreateCompatibleDC(nullptr);
	HGDIOBJ old = SelectObject(dc, font);
	TEXTMETRICW metrics{};
	GetTextMetricsW(dc, &metrics);
	SelectObject(dc, old);
	DeleteDC(dc);
	int height = metrics.tmHeight + metrics.tmExternalLeading;
	if (height <= 0) height = S(16);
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

// "读取中…"和"未知"必须分开：gDimensionDone 一旦记过这条路径就不会再问，
// 一直显示"读取中…"就是骗人（第 145 条用户报的就是这个）。
std::wstring DurationLine(const Entry& entry)
{
	if (entry.durationSec >= 0) return L"时长：" + FormatDuration(entry.durationSec);
	return DimensionReading(entry.path) ? std::wstring(L"时长：读取中…") : std::wstring(L"时长：未知");
}

std::wstring ResolutionLine(const Entry& entry)
{
	if (entry.imageW > 0 && entry.imageH > 0)
	{
		wchar_t buffer[48] = {};
		swprintf_s(buffer, L"分辨率：%d × %d", entry.imageW, entry.imageH);
		return buffer;
	}
	return DimensionReading(entry.path) ? std::wstring(L"分辨率：读取中…") : std::wstring(L"分辨率：未知");
}

// 第二行起：图片给分辨率；视频给分辨率、时长。其它类型不画细节行。
void DetailLines(const Entry& entry, std::vector<std::wstring>& lines)
{
	if (VideoEntry(entry))
	{
		lines.push_back(ResolutionLine(entry));
		lines.push_back(DurationLine(entry));
		return;
	}
	if (ImageEntry(entry)) lines.push_back(ResolutionLine(entry));
}

// 提示框的行：条目模式是"大小 / 细节"两行，地址栏模式是整条长路径按 `\` 折行。
// 路径里没有空格，DrawText 的 DT_WORDBREAK 断不开，只能自己按段切。
static const int kTipLineMax = 620;

void TipLines(HDC dc, std::vector<std::wstring>& lines, int& width)
{
	// 宽度统一走 MeasureText（内部常驻 MeasureDc），这里不需要调用方的 DC。
	(void)dc;
	lines.clear();
	width = 0;
	if (!gTipAddressMode)
	{
		if (!gTipChromeText.empty())
		{
			lines.push_back(gTipChromeText);
		}
		else
		{
			lines.push_back(SizeLine(gTipEntry));
			DetailLines(gTipEntry, lines);
		}
	}
	else
	{
		int maxWidth = S(kTipLineMax);
		const std::wstring& path = g.path;
		std::wstring current;
		size_t pos = 0;
		for (;;)
		{
			size_t slash = path.find(L'\\', pos);
			size_t end = slash == std::wstring::npos ? path.size() : slash + 1;
			std::wstring piece = path.substr(pos, end - pos);
			std::wstring candidate = current + piece;
			if (!current.empty() && MeasureText(candidate, g.fontUi).cx > maxWidth)
			{
				lines.push_back(current);
				current = piece;
			}
			else
			{
				current = candidate;
			}
			if (slash == std::wstring::npos) break;
			pos = end;
		}
		if (!current.empty()) lines.push_back(current);
		if (lines.empty()) lines.push_back(path);
	}
	for (const std::wstring& text : lines)
	{
		SIZE size = MeasureText(text, g.fontUi);
		if (size.cx > width) width = size.cx;
	}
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

	// 行内容一律从 TipLines 取，绘制和量尺寸共用一份，三种提示模式不会再走岔。
	std::vector<std::wstring> lines;
	int width = 0;
	TipLines(dc, lines, width);
	// 条目模式第二行（分辨率/时长）用弱色；地址栏和按钮提示是整段话，统一正文色。
	bool dimSecond = !gTipAddressMode && gTipChromeText.empty();
	RECT line = first;
	for (size_t i = 0; i < lines.size(); ++i)
	{
		COLORREF color = (dimSecond && i > 0) ? g.cDim : g.cText;
		Text(dc, lines[i], line, color, g.fontUi, DT_SINGLELINE | DT_LEFT | DT_VCENTER);
		line.top = line.bottom;
		line.bottom = line.top + lineHeight;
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
	if (PanelOpen() || EntityPanelOpen() || ConfirmOpen() || g.inlineOpen) return true;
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
	// 行内容由 TipLines 统一生成，绘制和量尺寸必须用同一份，否则框会跟着字号抖。
	std::vector<std::wstring> lines;
	int contentWidth = 0;
	HDC measure = CreateCompatibleDC(nullptr);
	if (measure)
	{
		TipLines(measure, lines, contentWidth);
		DeleteDC(measure);
	}
	if (lines.empty()) { HideTip(); return; }

	int width = contentWidth + pad * 2;
	int height = lineHeight * (int)lines.size() + S(6);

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

// 地址栏悬停：编辑态不弹（正在改字），驱动器虚拟目录不弹（没有真路径）。
static bool PtInside(const RECT& rect, POINT pt)
{
	return pt.x >= rect.left && pt.x < rect.right && pt.y >= rect.top && pt.y < rect.bottom;
}

static bool AddressTipTarget(POINT pt)
{
	if (g.focus == FocusAddress) return false;
	if (g.path.empty() || IsDrivesPath(g.path)) return false;
	return PtInside(AddressRect(), pt);
}

// 后退/前进按钮的提示文本："后退：目录名"。栈里压着搜索词就一起带上，
// 免得用户看到同一个目录名以为那一步是空的。
static std::wstring ChromeTipText()
{
	Tab* tab = CurrentTab();
	if (!tab) return std::wstring();
	const std::vector<HistoryEntry>* stack = nullptr;
	const wchar_t* label = L"";
	if (g.hoverToolbar == 0) { stack = &tab->back; label = L"后退："; }
	else if (g.hoverToolbar == 1) { stack = &tab->forward; label = L"前进："; }
	else return std::wstring();
	if (!stack || stack->empty()) return std::wstring();
	// 提示要讲"点下去会去的地方"，所以跳过与当前位置等价的记录，和按钮亮不亮一致。
	HistoryEntry entry;
	if (!NextHistoryTarget(*stack, entry)) return std::wstring();
	std::wstring name = IsDrivesPath(entry.path) ? std::wstring(kDrivesLabel) : LeafLabel(entry.path);
	if (name.empty()) name = entry.path;
	if (!entry.filter.empty()) name += L"（搜索：" + entry.filter + L"）";
	return label + name;
}

void ShowTip()
{
	if (!g.hwnd) return;
	if (gTipVisible == kTipAddressVisible)
	{
		// 地址栏提示：只讲"整条长路径"，和列表条目无关。
		if (HoverTipBlocked() || g.path.empty()) { HideTip(); return; }
		gTipChromeText.clear();
		gTipAddressMode = true;
		RenderTip();
		return;
	}
	if (gTipVisible == kTipChromeVisible)
	{
		// 后退/前进提示：内容在 ShowTip 这一刻按栈顶算，不缓存。
		if (HoverTipBlocked()) { HideTip(); return; }
		gTipAddressMode = false;
		gTipChromeText = ChromeTipText();
		if (gTipChromeText.empty()) { HideTip(); return; }
		RenderTip();
		return;
	}
	gTipAddressMode = false;
	gTipChromeText.clear();
	if (gTipVisible < 0) return;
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
	else if (VideoEntry(gTipEntry) &&
		(gTipEntry.durationSec < 0 || gTipEntry.imageW <= 0 || gTipEntry.imageH <= 0))
		needDimension = true;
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
	int vi = -1;
	if (!over && g.hoverToolbar >= 0 && g.hoverToolbar <= 1 && PtInside(ToolbarRect(), pt) && !ChromeTipText().empty())
		vi = kTipChromeVisible;
	else if (!over && AddressTipTarget(pt)) vi = kTipAddressVisible;
	else if (over) vi = ItemAt(pt);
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
	int vi = -1;
	if (!over && g.hoverToolbar >= 0 && g.hoverToolbar <= 1 && PtInside(ToolbarRect(), pt) && !ChromeTipText().empty())
		vi = kTipChromeVisible;
	else if (!over && AddressTipTarget(pt)) vi = kTipAddressVisible;
	else if (over) vi = ItemAt(pt);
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
	// 只有 -1 是"没有目标"；-2（地址栏）/-3（后退前进）同样是有效目标，
	// 之前写成 < 0 会让定时器这条路直接放弃，只能靠 WM_MOUSEHOVER 碰运气。
	if (gTipVisible == -1 || gTipShown)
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
	if (gTipAddressMode) return;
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
	if (gTipAddressMode) return;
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
