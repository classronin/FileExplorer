#include "app/app.h"
#include "ui/pane.h"
#include "core/model.h"
#include "platform/platform.h"
#include "filesystem/filesystem.h"
#include "navigation/navigation.h"
#include "ui/ui.h"

#include <windowsx.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwctype>

namespace
{
const wchar_t* kFaces[] = { L"微软雅黑", L"等线", L"宋体", L"Consolas", L"Segoe UI" };
constexpr int kFaceCount = (int)(sizeof(kFaces) / sizeof(kFaces[0]));
}

void SetThemeMode(int mode)
{
	if (mode < 0) mode = 0;
	if (mode > 2) mode = 2;
	g.themeMode = mode;
	ApplyTheme();
	// 提示框是顶层窗口，不跟主窗口一起重绘：主题一换就先收掉，
	// 下次悬停按新配色重建，免得屏幕上留一个旧色块。
	CloseHoverTip();
	// 设置/作者面板是独立子窗口，切主题的入口就在设置面板里，它必须一起重画。
	InvalidateEntityPanel();
	SaveConfig();
	if (g.hwnd) InvalidateAll();
}

void SetTheme(bool dark)
{
	SetThemeMode(dark ? 1 : 0);
}

void CycleFont(int delta)
{
	int index = 0;
	for (int i = 0; i < kFaceCount; ++i)
	{
		if (g.face == kFaces[i]) { index = i; break; }
	}
	index = (index + delta + kFaceCount) % kFaceCount;
	g.face = kFaces[index];
	ApplyFonts();
	ResetDriveTileWidth();
	SaveConfig();
	UpdateImePosition();
	if (g.hwnd) InvalidateAll();
}

void ApplyPointSize(int delta)
{
	g.pt += delta;
	if (g.pt < 8) g.pt = 8;
	if (g.pt > 18) g.pt = 18;
	ApplyFonts();
	ResetDriveTileWidth();
	SaveConfig();
	UpdateImePosition();
	if (g.hwnd) InvalidateAll();
}

void RunCommand(int command)
{
	switch (command)
	{
	case CmdViewExtraLarge:
	case CmdViewLarge:
	case CmdViewMedium:
	case CmdViewList:
	case CmdViewDetails:
	{
		int view = ViewDetails;
		if (command == CmdViewExtraLarge) view = ViewExtraLarge;
		else if (command == CmdViewLarge) view = ViewLargeIcon;
		else if (command == CmdViewMedium) view = ViewMediumIcon;
		else if (command == CmdViewList) view = ViewList;
		// 手动换视图只钉住"当前这个目录"，不碰全局基础视图：
		// 否则在一个目录里切到超大图标，退回上目录时上目录也跟着变超大
		// （上目录没有自己的记录，就会继承被改过的 g.viewDefault）。
		g.pendingAutoViewPath.clear();
		g.viewExplicit = true;
		if (Tab* tab = CurrentTab()) tab->view = view;
		DirViewStore(g.path, view);
		if (g.view != view)
		{
			g.view = view;
			g.scrollY = 0;
			g.scrollX = 0;
			g.listLayoutValid = false;
			g.iconLabelRowsValid = false;
			ResetDriveTileWidth();
			ClampScroll();
			RequestVisibleThumbs();
			if (g.hwnd) InvalidateAll();
		}
		SaveConfig();
		SaveSession();
		break;
	}
	case CmdRefresh:
		Refresh(false, true, true);
		break;
	case CmdThemeLight:
		SetTheme(false);
		break;
	case CmdThemeDark:
		SetTheme(true);
		break;
	case CmdFontNext:
		CycleFont(1);
		break;
	case CmdFontPrev:
		CycleFont(-1);
		break;
	case CmdPtInc:
		ApplyPointSize(1);
		break;
	case CmdPtDec:
		ApplyPointSize(-1);
		break;
	case CmdOpen:
		OpenEntry(g.lead);
		break;
	case CmdOpenNewTab:
		OpenSelectionInNewTab();
		break;
	case CmdOpenInExplorer:
		OpenInSystemExplorer();
		break;
	case CmdArchiveOpen:
	case CmdArchiveExtract:
	case CmdArchiveAdd:
	{
		// 三条都只对"单选"生效（名字要拼进菜单和对话框），多选时菜单里也不给。
		int index = g.lead;
		if (index < 0 || index >= (int)g.entries.size() || !IsSelected(index))
		{
			index = -1;
			for (size_t i = 0; i < g.sel.size(); ++i)
			{
				if (g.sel[i]) { index = (int)i; break; }
			}
		}
		if (index < 0 || index >= (int)g.entries.size()) break;
		const Entry& entry = g.entries[index];
		if (command == CmdArchiveOpen) ArchiveOpen(entry.path);
		else if (command == CmdArchiveExtract) ArchiveExtractTo(entry.path);
		else ArchiveAddTo(entry.path, entry.isDir);
		break;
	}
	case CmdCopy:
		if (!DrivesView()) CopySelection(false);
		break;
	case CmdCut:
		if (!DrivesView()) CopySelection(true);
		break;
	case CmdPaste:
		if (!DrivesView()) PasteClipboard();
		break;
	case CmdDelete:
		DeleteSelection();
		break;
	case CmdRename:
		if (!DrivesView() && g.lead >= 0) BeginRename(g.lead);
		break;
	case CmdNewFolder:
		if (!DrivesView()) BeginNewFolder();
		break;
	case CmdProperties:
		ShowProperties();
		break;
	case CmdFolderProps:
	{
		SHELLEXECUTEINFOW info{};
		info.cbSize = sizeof(info);
		info.fMask = SEE_MASK_INVOKEIDLIST;
		info.hwnd = g.hwnd;
		info.lpVerb = L"properties";
		info.lpFile = g.path.c_str();
		info.nShow = SW_SHOWNORMAL;
		ShellExecuteExW(&info);
		break;
	}
	case CmdSelectAll:
		SelectAll();
		if (g.hwnd) InvalidateAll();
		break;
	case CmdTabNew:
		AddTab(DefaultTabPath(), true);
		break;
	case CmdTabClose:
		CloseTab(g.tab);
		break;
	case CmdTabAddCurrent:
		AddTab(g.path, true);
		break;
	case CmdUndo:
		UndoLast();
		break;
	case CmdRedo:
		RedoLast();
		break;
	default:
		break;
	}
}

// ---------------------------------------------------------------------------
//  Address and search
// ---------------------------------------------------------------------------

// 判断一段输入是不是"裸网址"（qq.com / www.qq.com / qq.com/a/b?x=1）。
// 判定要严：本地路径里也可能有点（a.txt、v1.2 文件夹），所以先看磁盘上是否真存在。
static bool LooksLikeBareUrl(const std::wstring& text)
{
	if (text.empty() || text.size() > 2048) return false;
	if (GetFileAttributesW(text.c_str()) != INVALID_FILE_ATTRIBUTES) return false;

	bool hasDot = false;
	for (size_t i = 0; i < text.size(); ++i)
	{
		wchar_t ch = text[i];
		if (ch == L' ' || ch == L'\t' || ch == L'\\') return false;
		if (ch == L'/' && i == 0) return false;
		if (ch == L':' ) return false;   // 盘符路径、端口都不算裸网址
		if (ch == L'"' || ch == L'<' || ch == L'>' || ch == L'|') return false;
		if (ch == L'.') hasDot = true;
	}
	if (!hasDot) return false;

	// 主机名部分：点之前至少一个字符，且不能以点开头。
	if (text.front() == L'.') return false;

	// 顶级域：最后一个点之后 2~24 个 ASCII 字母。
	size_t dot = text.find_last_of(L'.');
	std::wstring tail = text.substr(dot + 1);
	size_t slash = tail.find_first_of(L"/?#");
	if (slash != std::wstring::npos) tail = tail.substr(0, slash);
	if (tail.size() < 2 || tail.size() > 24) return false;
	for (wchar_t ch : tail)
	{
		if (!((ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z'))) return false;
	}
	return true;
}

void SubmitAddress()
{
	std::wstring text = Trim(g.address);
	g.focus = FocusNone;
	g.caretOn = false;
	SyncCaretTimer();

	if (!text.empty())
	{
		// 地址栏显示的是"驱动器"三个字，敲回来也要能回去。
		if (text == kDrivesLabel)
		{
			NavigateTo(kDrivesPath, true);
			return;
		}
		std::wstring lower = text;
		for (wchar_t& ch : lower) ch = (wchar_t)towlower(ch);

		if (lower == L"cmd" || lower.rfind(L"cmd ", 0) == 0)
		{
			std::wstring extra = Trim(text.size() > 3 ? text.substr(3) : std::wstring());
			std::wstring arguments = L"/K cd /d \"" + g.path + L"\"";
			if (!extra.empty()) arguments += L" && " + extra;
			ShellExecuteW(g.hwnd, L"open", L"cmd.exe", arguments.c_str(), g.path.c_str(), SW_SHOWNORMAL);
			g.address = g.path;
			if (g.hwnd) InvalidateAll();
			return;
		}
		if (lower.rfind(L"http://", 0) == 0 || lower.rfind(L"https://", 0) == 0)
		{
			ShellExecuteW(g.hwnd, L"open", text.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
			g.address = g.path;
			if (g.hwnd) InvalidateAll();
			return;
		}
		// 无前缀网址：qq.com / www.qq.com / qq.com/a。补 http:// 后交给默认浏览器，
		// 和资源管理器敲地址栏的行为一致。
		if (LooksLikeBareUrl(text))
		{
			std::wstring url = L"http://" + text;
			ShellExecuteW(g.hwnd, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
			g.address = g.path;
			if (g.hwnd) InvalidateAll();
			return;
		}
		if (!NavigateTo(text, true))
		{
			g.address = g.path;
			g.addressCaret = (int)g.address.size();
		}
	}
	else
	{
		g.address = g.path;
	}
	if (g.hwnd) InvalidateAll();
}

// ---------------------------------------------------------------------------
//  Painting
// ---------------------------------------------------------------------------

