#pragma once
#include "core/model.h"

// 标签右键"打开常用位置 >"的六项（第 163 条）：0 桌面 / 1 文档 / 2 下载 / 3 图片 / 4 音乐 / 5 视频。
// 路径走 SHGetKnownFolderPath（不写死 %USERPROFILE%\Desktop：桌面/文档可能被重定向到别处）。
int KnownPlaceCount();
std::wstring KnownPlaceLabel(int id);
std::wstring KnownPlacePath(int id);

int S(int value);
int TitleH();
int MenuH();
int ToolbarH();
int SidebarW();
int SplitterW();
int StatusH();
int TabRowH();

RECT ClientRect();
RECT TitleRect();
RECT MenuBarRect();
RECT ToolbarRect();
RECT SidebarRect();
RECT SidebarSplitterRect();
RECT ListRect();
RECT StatusRect();
RECT ContentRect();

void Fill(HDC dc, const RECT& rect, COLORREF color);
void FillAlpha(HDC dc, const RECT& rect, COLORREF color, BYTE alpha);
void Frame(HDC dc, const RECT& rect, COLORREF color);
void Line(HDC dc, int x1, int y1, int x2, int y2, COLORREF color);
void Text(HDC dc, const std::wstring& value, const RECT& rect, COLORREF color, HFONT font, UINT flags);
void RoundFill(HDC dc, const RECT& rect, int radius, COLORREF color);
void RoundFrame(HDC dc, const RECT& rect, int radius, COLORREF color, int thickness);
COLORREF Mix(COLORREF a, COLORREF b, int percentB);

void ApplyFonts();
void ApplyTheme();
void DrawComposition(HDC dc, const RECT& rect, const std::wstring& base, int caret,
	const std::wstring& composition, HFONT font, int scroll = 0);
HBITMAP CreateQrBitmap();

std::wstring ExeDirectory();
std::wstring DataDirectory();
std::wstring ConfigPath();
std::wstring SessionPath();
std::wstring CacheDirectory();
bool EnsureDataDirectories();

void LoadConfig();
void SaveConfig();
void SaveConfigAsync();
void LoadWindowPlacement(RECT& rect, bool& maximized);
void SaveWindowPlacement();

bool ReadTextFile(const std::wstring& path, std::wstring& out);
bool WriteTextFile(const std::wstring& path, const std::wstring& text);
// 后台线程落盘；关窗时用，避免慢盘/网络盘卡住 UI 线程。
void WriteTextFileAsync(const std::wstring& path, const std::wstring& text);
void FlushTextWrites();
std::wstring IniValue(const std::wstring& text, const std::wstring& section,
	const std::wstring& key, const std::wstring& def);

uint64_t NowMs();
std::wstring GetClipboardText();
void SetClipboardText(const std::wstring& text);

bool StartShellChangeWatch(HWND hwnd, UINT message);
void StopShellChangeWatch();
bool HandleShellChangeNotify(WPARAM wParam, LPARAM lParam);

bool StartDirectoryWatch(HWND hwnd, UINT message);
void StopDirectoryWatch();
void WatchDirectory(const std::wstring& path);
// 取走「子目录发生变化」的路径列表（目录缩略图需要作废）。
std::vector<std::wstring> TakeChangedChildPaths();

// 当前用户的 SID 文本（回收站目录名）；取不到就是空串。
std::wstring CurrentUserSidText();
// 自己把项移进回收站：在 X:\$Recycle.Bin\<SID>\ 里写 $I 记录、把项改名成 $R。
// 只在确定安全时做（见 recycle_bin.cpp 顶部那张判据表），其余放进 fallback 交回 Windows。
// 只在后台线程调用：它要遍历目录算大小，也别在 UI 线程上碰壳的容量查询。
void FastRecyclePaths(const std::vector<std::wstring>& paths,
	std::vector<std::wstring>& recycled, std::vector<std::wstring>& fallback);

struct PaintSurface
{
	HDC dc = nullptr;
	HBITMAP bitmap = nullptr;
	HGDIOBJ old = nullptr;
	int width = 0;
	int height = 0;
	int savedDc = 0;
	bool partial = false;
	RECT dirty{};

	HDC Begin(HDC target, const RECT& rect);
	HDC BeginDirty(HDC target, const RECT& client, const RECT& dirtyRect);
	void End(HDC target);
	void EndDirty(HDC target);
	void Release();
};
