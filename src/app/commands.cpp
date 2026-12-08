#include "app/app.h"
#include "ui/pane.h"
#include "core/model.h"
#include "platform/platform.h"
#include "filesystem/filesystem.h"
#include "navigation/navigation.h"
#include "ui/ui.h"

#include <windowsx.h>
#include <shlobj.h>
#include <shobjidl_core.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwctype>

namespace
{
// 新建出来的文件/快捷方式：选中它并直接进内联重命名，跟"新建文件夹"的手感一致。
void StartRenameForCreated(const std::wstring& path)
{
	if (path.empty()) return;
	for (int i = 0; i < (int)g.entries.size(); ++i)
	{
		if (_wcsicmp(g.entries[i].path.c_str(), path.c_str()) != 0) continue;
		SelectSingle(i);
		g.lead = i;
		g.anchor = i;
		BeginRename(i);
		int visibleIndex = VisibleAt(i);
		if (visibleIndex >= 0) EnsureVisible(visibleIndex);
		if (g.hwnd) InvalidateAll();
		return;
	}
}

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
		CancelCut();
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
		// "打开压缩包" / "解压" 只对单选有意义（名字要拼进参数）；
		// "添加到压缩包…" 对多选同样生效（第 182 条），一次把所有选中项交给 7zG。
		if (command == CmdArchiveAdd)
		{
			std::vector<std::wstring> names;
			for (size_t i = 0; i < g.sel.size() && i < g.entries.size(); ++i)
			{
				if (g.sel[i]) names.push_back(g.entries[i].name);
			}
			if (names.empty() && g.lead >= 0 && g.lead < (int)g.entries.size())
				names.push_back(g.entries[g.lead].name);
			if (!names.empty()) ArchiveAddSelection(g.path, names);
			break;
		}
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
		else ArchiveExtractTo(entry.path);
		break;
	}
	case CmdTerminalCmd:
	case CmdTerminalPowerShell:
	case CmdTerminalPwsh:
	{
		// 下拉里选中哪一条，**只**把它记成默认（写进 config.ini），不在这里开窗口（第 187 条）：
		// 开窗口是 `终端` 按钮的事。一个入口只做一件事，选默认不会顺手弹一个终端出来。
		int kind = command == CmdTerminalCmd ? 0 : (command == CmdTerminalPowerShell ? 1 : 2);
		g.terminalKind = kind;
		SaveConfig();
		SetStatus(std::wstring(L"终端默认：") + TerminalLabel(kind));
		if (g.hwnd) InvalidateAll();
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
	case CmdNewMarkdown:
	{
		if (DrivesView()) break;
		std::wstring created;
		if (DoNewMarkdown(created)) StartRenameForCreated(created);
		break;
	}
	case CmdSetWallpaper:
	{
		if (DrivesView()) break;
		int index = g.lead;
		if (index < 0 || index >= (int)g.entries.size() || !IsSelected(index))
		{
			index = -1;
			for (size_t i = 0; i < g.sel.size(); ++i)
			{
				if (g.sel[i]) { index = (int)i; break; }
			}
		}
		if (index < 0) break;
		const std::wstring path = g.entries[index].path;
		if (SetDesktopWallpaperFromFile(path)) SetStatus(L"已设置为桌面背景");
		else SetStatus(L"设置桌面背景失败", true);
		break;
	}
	case CmdCreateShortcut:
	{
		// 只对"单选"有意义：菜单里多选时这一项是灰的，这里再兜一次底。
		if (DrivesView()) break;
		int index = g.lead;
		if (index < 0 || index >= (int)g.entries.size() || !IsSelected(index))
		{
			index = -1;
			for (size_t i = 0; i < g.sel.size(); ++i)
			{
				if (g.sel[i]) { index = (int)i; break; }
			}
		}
		if (index >= 0) DoCreateShortcut(index);
		break;
	}
	case CmdProperties:
		ShowProperties();
		break;
	case CmdFolderProps:
		ShowPropertiesForPath(g.path);
		break;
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
	if (GetFileAttributesW(ApiPath(text).c_str()) != INVALID_FILE_ATTRIBUTES) return false;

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

// shell:Startup / ::{CLSID} 这类是 Shell 命名空间，不是文件系统路径。
// 依据 STR_PARSE_SHELL_PROTOCOL_TO_FILE_OBJECTS：桌面文件夹的 ParseDisplayName
// 支持 "shell:" 前缀，SHParseDisplayName 正是走这一层。
// 解析出的条目如果有文件系统位置（shell:startup → AppData\Roaming\...\Startup），
// 就按普通目录打开；没有文件系统位置的（shell:AppsFolder、控制面板）交回资源管理器。
static bool OpenShellNamespace(const std::wstring& text)
{
	PIDLIST_ABSOLUTE pidl = nullptr;
	if (FAILED(SHParseDisplayName(text.c_str(), nullptr, &pidl, 0, nullptr)) || !pidl) return false;

	std::wstring folder;
	PWSTR name = nullptr;
	if (SUCCEEDED(SHGetNameFromIDList(pidl, SIGDN_FILESYSPATH, &name)) && name)
	{
		folder = name;
		CoTaskMemFree(name);
	}
	ILFree(pidl);

	if (!folder.empty() && IsDirectory(folder))
	{
		NavigateTo(folder, true);
		return true;
	}

	// 只做文件系统树，命名空间留给资源管理器，别在这里假装能浏览。
	std::wstring args = L"\"" + text + L"\"";
	ShellExecuteW(g.hwnd, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
	SetStatus(L"该位置没有文件系统路径，已交给资源管理器");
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
			g.address = DisplayPath(g.path);
			if (g.hwnd) InvalidateAll();
			return;
		}
		// shell: 与 ::{CLSID} 先解析成命名空间条目；能落到文件系统的就走普通目录。
		if (lower.rfind(L"shell:", 0) == 0 || lower.rfind(L"::{", 0) == 0)
		{
			if (OpenShellNamespace(text))
			{
				g.address = DisplayPath(g.path);
				g.addressCaret = (int)g.address.size();
				if (g.hwnd) InvalidateAll();
				return;
			}
		}
		if (lower.rfind(L"http://", 0) == 0 || lower.rfind(L"https://", 0) == 0)
		{
			ShellExecuteW(g.hwnd, L"open", text.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
			g.address = DisplayPath(g.path);
			if (g.hwnd) InvalidateAll();
			return;
		}
		// 无前缀网址：qq.com / www.qq.com / qq.com/a。补 http:// 后交给默认浏览器，
		// 和资源管理器敲地址栏的行为一致。
		if (LooksLikeBareUrl(text))
		{
			std::wstring url = L"http://" + text;
			ShellExecuteW(g.hwnd, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
			g.address = DisplayPath(g.path);
			if (g.hwnd) InvalidateAll();
			return;
		}
		// 先展开 %VAR%（资源管理器地址栏认 %windir%、%TEMP% 这类写法）。
		std::wstring target = text;
		if (text.find(L'%') != std::wstring::npos)
		{
			wchar_t buffer[32768] = {};
			DWORD n = ExpandEnvironmentStringsW(text.c_str(), buffer, 32768);
			if (n > 0 && n <= 32768) target.assign(buffer, n - 1);
		}
		if (NavigateTo(target, true))
		{
			if (g.hwnd) InvalidateAll();
			return;
		}
		// 不是目录，就当"程序名 / 命令行"处理（第 185/186 条）。
		// 第一个词能在 PATH 里找到才算命令：带参数的（`uv python list`、`git status`）开一个终端执行，
		// 输出留在窗口里；只有一个程序名（`notepad`）仍旧直接启动，和双击 exe 一样。
		{
			size_t space = target.find_first_of(L" \t");
			std::wstring token = space == std::wstring::npos ? target : target.substr(0, space);
			bool needsPath = token.find_first_of(L"\\/") != std::wstring::npos ||
				(token.size() >= 2 && token[1] == L':');
			std::wstring found;
			if (!needsPath && !token.empty() && ResolveOnPath(token.c_str(), found))
			{
				if (space != std::wstring::npos)
				{
					if (RunInConsole(target, g.path))
					{
						SetStatus(L"已在终端执行：" + target);
						g.address = DisplayPath(g.path);
						g.addressCaret = (int)g.address.size();
						if (g.hwnd) InvalidateAll();
						return;
					}
				}
				SHELLEXECUTEINFOW info{ sizeof(info) };
				info.fMask = SEE_MASK_FLAG_NO_UI;
				info.lpVerb = L"open";
				info.lpFile = found.c_str();
				info.lpDirectory = g.path.empty() ? nullptr : g.path.c_str();
				info.nShow = SW_SHOWNORMAL;
				if (ShellExecuteExW(&info))
				{
					SetStatus(L"已启动：" + token);
					g.address = DisplayPath(g.path);
					g.addressCaret = (int)g.address.size();
					if (g.hwnd) InvalidateAll();
					return;
				}
				SetStatus(L"启动失败：" + token, true);
				g.address = DisplayPath(g.path);
				g.addressCaret = (int)g.address.size();
				if (g.hwnd) InvalidateAll();
				return;
			}
		}
		// 不是命令名：整串交给 ShellExecute（文档、图片这类按系统关联打开），照样不弹错误框。
		{
			SHELLEXECUTEINFOW info{ sizeof(info) };
			info.fMask = SEE_MASK_FLAG_NO_UI;
			info.lpVerb = L"open";
			info.lpFile = text.c_str();
			info.lpDirectory = g.path.empty() ? nullptr : g.path.c_str();
			info.nShow = SW_SHOWNORMAL;
			if (ShellExecuteExW(&info))
			{
				SetStatus(L"已启动：" + text);
				g.address = DisplayPath(g.path);
				g.addressCaret = (int)g.address.size();
				if (g.hwnd) InvalidateAll();
				return;
			}
		}
		SetStatus(L"找不到该位置：" + text, true);
		g.address = DisplayPath(g.path);
		g.addressCaret = (int)g.address.size();
	}
	else
	{
		g.address = DisplayPath(g.path);
	}
	if (g.hwnd) InvalidateAll();
}

// ---------------------------------------------------------------------------
//  Painting
// ---------------------------------------------------------------------------

