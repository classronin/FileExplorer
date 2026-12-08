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
#include <vector>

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
// 壁纸：哪些扩展名交给系统壁纸管线。只放 bmp/jpg/jpeg/jfif/png/gif——
// 这几个是 Windows 10 壁纸能吃下的；webp/heic/avif/tif/ico 不在列表里，
// 右键就不给这一条，免得点了静默失败（第 165 条，边界见文档 165.3）。
bool CanSetAsWallpaper(const std::wstring& name)
{
	static const wchar_t* kExtensions[] = { L".bmp", L".jpg", L".jpeg", L".jfif", L".png", L".gif" };
	const std::wstring extension = ExtensionOf(name);
	for (const wchar_t* candidate : kExtensions)
	{
		if (extension == candidate) return true;
	}
	return false;
}

// 出处（本地克隆）：
//   E:\source\github.com\MicrosoftDocs\sdk-api\sdk-api-src\content\winuser\nf-winuser-systemparametersinfow.md
//     SPI_SETDESKWALLPAPER = 0x0014；并写明 "SystemParametersInfo returns TRUE unless there is an error
//     (like when the specified file doesn't exist)"——所以只看返回值，别自己去猜文件能不能用。
//   E:\source\github.com\sylikc\jpegview\src\JPEGView\DesktopWallpaper.cpp:18-30
//     同一个调用：SystemParametersInfo(SPI_SETDESKWALLPAPER, 0, fileName,
//     SPIF_UPDATEINIFILE | SPIF_SENDWININICHANGE)。
// 注意这里**不写** HKCU\Control Panel\Desktop 的 WallpaperStyle/TileWallpaper：
// JPEGView 里出现的 6 / 22 只有它自己的注释作依据，reactos mspaint 那边只有 0 / 2，
// 微软文档里根本没有这串数——写错了就是把用户的"选择契合度"改坏，宁可不碰。
bool SetDesktopWallpaperFromFile(const std::wstring& path)
{
	if (path.empty() || !PathExists(path)) return false;
	if (!SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, (void*)path.c_str(),
		SPIF_UPDATEINIFILE | SPIF_SENDCHANGE))
		return false;
	return true;
}

void OpenPathInNewTab(const std::wstring& path, bool isDir, const std::wstring& remark)
{
	std::wstring dir;
	if (!NewTabTargetDir(path, isDir, dir)) return;

	std::wstring selectName;
	if (!isDir)
	{
		size_t pos = path.find_last_of(L"\\/");
		if (pos != std::wstring::npos) selectName = path.substr(pos + 1);
	}

	AddTab(dir, true, remark);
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
	// 同 RunZipGui：GUI 子进程不给这两个标志之一时，系统会显示"启动反馈"光标
	// （箭头 + 小沙漏）。这里是用户自己挑的外部程序，一样关掉（第 161 条）。
	startup.dwFlags = STARTF_FORCEOFFFEEDBACK;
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

	// 再选一次同一个 exe = 从这张表里移除（老的独立面板有个删除 ×，
	// 面板删掉以后用这条保住那个能力，第 159 条）。
	for (int i = 0; i < (int)g.openWith.size(); ++i)
	{
		const OpenWithApp& existing = g.openWith[i];
		if (_wcsicmp(existing.ext.c_str(), ext.c_str()) == 0 &&
			_wcsicmp(existing.exe.c_str(), exe.c_str()) == 0)
		{
			std::wstring removedName = existing.name;
			RemoveOpenWithApp(i);
			SetStatus(L"已移除打开方式：" + removedName);
			return true;
		}
	}

	OpenWithApp app;
	app.ext = ext;
	app.name = name;
	app.exe = exe;
	app.args = L"%1";
	g.openWith.push_back(app);
	SaveConfig();
	SetStatus(L"已添加打开方式：" + name);
	return true;
}

void RemoveOpenWithApp(int appIndex)
{
	if (appIndex < 0 || appIndex >= (int)g.openWith.size()) return;
	g.openWith.erase(g.openWith.begin() + appIndex);
	SaveConfig();
}

// ---- 终端（第 184 条）----
// 三个 shell 都按名字在 PATH 里找：SearchPathW 依次查当前目录、系统目录、PATH，
// 和"命令行里敲 cmd / powershell / pwsh"是同一套解析。找不到就明确报名字，不猜路径。
const wchar_t* TerminalExeName(int kind)
{
	if (kind == 1) return L"powershell.exe";
	if (kind == 2) return L"pwsh.exe";
	return L"cmd.exe";
}

const wchar_t* TerminalLabel(int kind)
{
	if (kind == 1) return L"PowerShell";
	if (kind == 2) return L"pwsh";
	return L"cmd";
}

static bool FindOnPathImpl(const wchar_t* exe, std::wstring& full)
{
	full.clear();
	std::vector<wchar_t> buffer(32768, L'\0');
	DWORD n = SearchPathW(nullptr, exe, L".exe", (DWORD)buffer.size(), buffer.data(), nullptr);
	if (n == 0 || n >= buffer.size()) return false;
	full.assign(buffer.data(), n);
	return true;
}

bool ResolveOnPath(const wchar_t* exe, std::wstring& full)
{
	return FindOnPathImpl(exe, full);
}

// 在终端里执行一行命令（`uv python list`、`git status` 这种），窗口留着看输出（第 186 条）。
bool RunInConsole(const std::wstring& commandLine, const std::wstring& workDir)
{
	std::wstring cmdExe;
	if (commandLine.empty() || !FindOnPathImpl(L"cmd.exe", cmdExe)) return false;
	// /k：执行完不关窗口，输出留在屏幕上——这正是"弹出终端处理"要的样子。
	std::wstring line = L"\"" + cmdExe + L"\" /k " + commandLine;
	STARTUPINFOW startup{ sizeof(startup) };
	startup.dwFlags = STARTF_FORCEOFFFEEDBACK;
	PROCESS_INFORMATION info{};
	if (!CreateProcessW(cmdExe.c_str(), &line[0], nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr,
		workDir.empty() ? nullptr : workDir.c_str(), &startup, &info))
	{
		return false;
	}
	CloseHandle(info.hThread);
	CloseHandle(info.hProcess);
	return true;
}

void OpenTerminal(int kind)
{
	if (kind < 0 || kind > 2) kind = 0;
	std::wstring exe;
	if (!FindOnPathImpl(TerminalExeName(kind), exe))
	{
		SetStatus(std::wstring(L"PATH 里找不到 ") + TerminalExeName(kind), true);
		return;
	}

	// 工作目录 = 视图现在这一层。驱动器页 / 虚拟目录没有真实目录，退回用户主目录。
	std::wstring workDir = g.path;
	if (workDir.empty() || IsDrivesPath(workDir) || !IsDirectory(workDir))
	{
		wchar_t profile[MAX_PATH] = {};
		DWORD n = GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH);
		workDir.assign(n > 0 && n < MAX_PATH ? profile : L"", n > 0 && n < MAX_PATH ? n : 0);
	}

	std::wstring args;
	if (kind == 0)
	{
		// cmd 不把 UNC 当当前目录（会自己退到 C:\Windows），pushd 会给它临时映射一个盘；
		// 普通盘符路径 pushd 同样照做，不会多出窗口。
		args = L" /k pushd \"" + workDir + L"\"";
	}
	else
	{
		// PowerShell / pwsh：不传 -Command 就是交互式会话；工作目录靠 lpCurrentDirectory 继承。
		// -NoExit 只是防"带了初始化脚本就退"的情况，代价为零。
		args = L" -NoExit";
	}

	std::wstring command = L"\"" + exe + L"\"" + args;
	STARTUPINFOW startup{ sizeof(startup) };
	// 和 RunZipGui 一样关掉"启动反馈"光标（第 161 条）。
	startup.dwFlags = STARTF_FORCEOFFFEEDBACK;
	PROCESS_INFORMATION info{};
	if (CreateProcessW(exe.c_str(), &command[0], nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr,
		workDir.empty() ? nullptr : workDir.c_str(), &startup, &info))
	{
		CloseHandle(info.hThread);
		CloseHandle(info.hProcess);
		SetStatus(std::wstring(L"已打开终端：") + TerminalLabel(kind));
	}
	else
	{
		SetStatus(std::wstring(L"启动终端失败：") + TerminalExeName(kind), true);
	}
}
