#include "app/app.h"
#include "core/model.h"
#include "platform/platform.h"
#include "filesystem/filesystem.h"
#include "navigation/navigation.h"
#include "ui/ui.h"

#include <windowsx.h>
#include <commdlg.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwctype>

// 一个条目"在新标签里"会落在哪个目录：目录=它自己；文件=它所在目录。
// 返回 false 表示算不出来（路径不合法）。
bool NewTabTargetDir(const std::wstring& path, bool isDir, std::wstring& dir)
{
	dir.clear();
	if (path.empty()) return false;
	dir = path;
	if (isDir)
	{
		while (dir.size() > 3 && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
		return !dir.empty();
	}
	size_t pos = dir.find_last_of(L"\\/");
	if (pos == std::wstring::npos) return false;
	if (pos == 2 && dir.size() > 2 && dir[1] == L':') dir.resize(3);
	else dir.resize(pos);
	return !dir.empty();
}

// 右键第一个动作：在当前窗口开一个新标签，不离开现在这个标签的内容。
// 目录 = 直接开它；文件 = 开它所在目录，并在新标签里选中它。
// 目标由调用方给定：菜单打开时就算好，点击时不再读选中状态。
void OpenPathInNewTab(const std::wstring& path, bool isDir)
{
	std::wstring dir;
	if (!NewTabTargetDir(path, isDir, dir)) return;

	std::wstring selectName;
	if (!isDir)
	{
		size_t pos = path.find_last_of(L"\\/");
		if (pos != std::wstring::npos) selectName = path.substr(pos + 1);
	}

	AddTab(dir, true);
	// AddTab 里的 NavigateTo 会清掉待选中项，所以新标签切过去之后再补上。
	if (!selectName.empty() && _wcsicmp(g.path.c_str(), dir.c_str()) == 0)
		g.selectAfterScan = selectName;
	// 新标签和当前目录相同时界面看不出变化，状态栏给一句反馈。
	SetStatus(L"已在新标签打开：" + dir, false);
}

void OpenSelectionInNewTab()
{
	int index = g.lead;
	if (index < 0 || index >= (int)g.entries.size() || !IsSelected(index))
	{
		index = -1;
		for (size_t i = 0; i < g.sel.size(); ++i)
		{
			if (g.sel[i]) { index = (int)i; break; }
		}
	}
	if (index < 0 || index >= (int)g.entries.size()) return;
	OpenPathInNewTab(g.entries[index].path, g.entries[index].isDir);
}

// 在资源管理器中打开某条路径并选中它。
// 走 SHOpenFolderAndSelectItems 而不是 `explorer.exe /select,"路径"`：
// 命令行那条拼进去的路径超过 MAX_PATH 就打不开，而 Shell 条目按命名空间解析不受限。
// 依据：SHOpenFolderAndSelectItems 文档 —— cidl 传 0 时 pidlFolder 直接给一个完整条目，
// 函数会打开父目录并选中它；文档同时要求调用前完成 CoInitialize（main.cpp 已 OleInitialize）。
static bool SelectInSystemExplorer(const std::wstring& path)
{
	PIDLIST_ABSOLUTE pidl = nullptr;
	if (FAILED(SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr)) || !pidl)
		return false;
	HRESULT hr = SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
	ILFree(pidl);
	return SUCCEEDED(hr);
}

// 交给系统资源管理器：文件 = 打开父目录并选中它；目录 = 直接打开这个目录。
// 冷门动词（发送到、打开方式、第三方扩展）都从这里走，我们不再碰 IContextMenu。
void OpenInSystemExplorer()
{
	std::wstring target;
	bool isDir = true;
	int selected = 0;
	for (size_t i = 0; i < g.sel.size(); ++i)
	{
		if (!g.sel[i]) continue;
		++selected;
		if (i < g.entries.size() && target.empty()) target = g.entries[i].path;
	}
	if (selected != 1 || target.empty())
	{
		// 多选/没选中：打开当前目录本身。
		// 注意不能拿目录去 SelectInSystemExplorer：那条语义是"打开父目录并选中它"，
		// 这里要的是"进入它"。
		if (g.path.empty() || IsDrivesPath(g.path)) return;
		OpenPathShell(g.path);
		return;
	}

	int index = g.lead;
	if (index >= 0 && index < (int)g.entries.size() &&
		_wcsicmp(g.entries[index].path.c_str(), target.c_str()) == 0)
		isDir = g.entries[index].isDir;
	else
	{
		for (int i = 0; i < (int)g.entries.size(); ++i)
		{
			if (_wcsicmp(g.entries[i].path.c_str(), target.c_str()) == 0)
			{
				isDir = g.entries[i].isDir;
				break;
			}
		}
	}

	// 目录：进入它；文件：打开父目录并选中它。两者语义不同，接口也不同。
	if (isDir) OpenPathShell(target);
	else if (!SelectInSystemExplorer(target))
	{
		std::wstring args = L"/select,\"" + target + L"\"";
		ShellExecuteW(g.hwnd, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
	}
}

// ---------------------------------------------------------------------------
//  打开方式（我们自己的关联表，按扩展名，不写系统注册表）
// ---------------------------------------------------------------------------
static std::wstring LowerExt(const std::wstring& name)
{
	std::wstring ext = ExtensionOf(name);
	for (wchar_t& ch : ext) ch = (wchar_t)towlower(ch);
	return ext;
}

std::wstring OpenWithExtForEntry(int entryIndex)
{
	if (entryIndex < 0 || entryIndex >= (int)g.entries.size()) return std::wstring();
	const Entry& entry = g.entries[entryIndex];
	if (entry.isDir) return std::wstring();
	return LowerExt(entry.name);
}

// 当前扩展名下用户加过的应用（返回 g.openWith 的下标）。
std::vector<int> OpenWithAppsFor(const std::wstring& ext)
{
	std::vector<int> result;
	if (ext.empty()) return result;
	for (int i = 0; i < (int)g.openWith.size(); ++i)
	{
		if (_wcsicmp(g.openWith[i].ext.c_str(), ext.c_str()) == 0) result.push_back(i);
	}
	return result;
}

void LaunchWithApp(int appIndex, const std::wstring& path)
{
	if (appIndex < 0 || appIndex >= (int)g.openWith.size() || path.empty()) return;
	const OpenWithApp& app = g.openWith[appIndex];
	if (app.exe.empty()) return;

	std::wstring quoted = L"\"" + path + L"\"";
	std::wstring args = app.args.empty() ? quoted : app.args;
	size_t pos = args.find(L"%1");
	if (pos == std::wstring::npos) args += L" " + quoted;
	else args.replace(pos, 2, quoted);

	std::wstring workDir = app.exe;
	size_t slash = workDir.find_last_of(L"\\/");
	if (slash != std::wstring::npos) workDir.resize(slash); else workDir.clear();

	std::wstring command = L"\"" + app.exe + L"\"";
	if (!args.empty()) command += L" " + args;

	STARTUPINFOW startup{ sizeof(startup) };
	PROCESS_INFORMATION info{};
	if (CreateProcessW(nullptr, &command[0], nullptr, nullptr, FALSE, 0, nullptr,
		workDir.empty() ? nullptr : workDir.c_str(), &startup, &info))
	{
		CloseHandle(info.hThread);
		CloseHandle(info.hProcess);
	}
	else
	{
		SetStatus(L"启动失败：" + app.name, true);
	}
}

// 添加：让用户挑一个 exe，名字取 exe 文件名，参数模板默认 %1。
bool AddOpenWithApp(const std::wstring& ext, HWND owner)
{
	if (ext.empty()) return false;

	// 64KB 的选文件缓冲放堆上：GetOpenFileName 本来就会在里面写路径，没必要占满一帧栈。
	std::wstring file(32768, L'\0');
	OPENFILENAMEW dialog{ sizeof(dialog) };
	dialog.hwndOwner = owner;
	dialog.lpstrFilter = L"应用程序 (*.exe)\0*.exe\0所有文件 (*.*)\0*.*\0";
	dialog.lpstrFile = &file[0];
	dialog.nMaxFile = 32768;
	dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
	dialog.lpstrTitle = L"选择要用于打开该类型文件的应用";
	if (!GetOpenFileNameW(&dialog)) return false;

	std::wstring exe = file.c_str();
	std::wstring name = exe;
	size_t slash = name.find_last_of(L"\\/");
	if (slash != std::wstring::npos) name = name.substr(slash + 1);
	size_t dot = name.find_last_of(L'.');
	if (dot != std::wstring::npos) name.resize(dot);
	if (name.empty()) name = exe;

	for (const OpenWithApp& existing : g.openWith)
	{
		if (_wcsicmp(existing.ext.c_str(), ext.c_str()) == 0 &&
			_wcsicmp(existing.exe.c_str(), exe.c_str()) == 0)
			return false;   // 同一个应用不重复加
	}

	OpenWithApp app;
	app.ext = ext;
	app.name = name;
	app.exe = exe;
	app.args = L"%1";
	g.openWith.push_back(app);
	SaveConfig();
	return true;
}

void RemoveOpenWithApp(int appIndex)
{
	if (appIndex < 0 || appIndex >= (int)g.openWith.size()) return;
	g.openWith.erase(g.openWith.begin() + appIndex);
	SaveConfig();
}
