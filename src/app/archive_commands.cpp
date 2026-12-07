#include "app/app.h"
#include "core/model.h"
#include "filesystem/filesystem.h"
#include "platform/platform.h"
#include "navigation/navigation.h"

#include <windows.h>

#include <cwctype>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
//  7-Zip：我们只负责"把命令拼好 + 起进程"，界面、进度、覆盖冲突、密码、
//  错误提示全部由 7-Zip 自己的 7zG.exe 负责。
//
//  这不是偷懒，是照抄 7-Zip 自己的做法（CPP/7zip/UI/Common/CompressCall.cpp）：
//    #define k7zGui  "7zG.exe"
//    ExtractArchives(): params = "x -o\"dir\""
//    CompressFiles()  : params = "a" + showDialog?" -ad" + addExtension?" -saa":" -sae"
//  它自己不传 -ao —— 覆盖冲突是 7zG 窗口里的下拉框，不是命令行开关。
//  "打开压缩包"在它那里是 7zFM.exe（7z.exe 是纯命令行，没有界面）。
// ---------------------------------------------------------------------------

namespace
{
bool IsFile(const std::wstring& path)
{
	if (path.empty()) return false;
	DWORD attr = GetFileAttributesW(ApiPath(path).c_str());
	return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::wstring EnsureSlash(std::wstring dir)
{
	while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
	if (dir.empty()) return dir;
	return dir + L'\\';
}

// 带尾部反斜杠的父目录；没有分隔符就返回空。
std::wstring DirOf(const std::wstring& path)
{
	size_t pos = path.find_last_of(L"\\/");
	if (pos == std::wstring::npos) return std::wstring();
	return path.substr(0, pos + 1);
}

std::wstring NameOf(const std::wstring& path)
{
	size_t pos = path.find_last_of(L"\\/");
	return pos == std::wstring::npos ? path : path.substr(pos + 1);
}

std::wstring Quote(const std::wstring& value)
{
	return L"\"" + value + L"\"";
}

std::wstring RegZipDir()
{
	static const wchar_t* kKeys[] = { L"SOFTWARE\\7-Zip", L"SOFTWARE\\WOW6432Node\\7-Zip" };
	static const wchar_t* kValues[] = { L"Path64", L"Path" };
	for (const wchar_t* key : kKeys)
	{
		HKEY hkey = nullptr;
		if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key, 0, KEY_QUERY_VALUE, &hkey) != ERROR_SUCCESS) continue;
		std::wstring dir;
		for (const wchar_t* name : kValues)
		{
			wchar_t buffer[512] = {};
			DWORD size = sizeof(buffer);
			DWORD type = 0;
			if (RegQueryValueExW(hkey, name, nullptr, &type, (LPBYTE)buffer, &size) == ERROR_SUCCESS &&
				type == REG_SZ && size > sizeof(wchar_t))
			{
				dir = buffer;
				break;
			}
		}
		RegCloseKey(hkey);
		if (!dir.empty()) return EnsureSlash(dir);
	}
	return std::wstring();
}

// 7-Zip 安装目录（带尾部反斜杠），空 = 本机没有可用的 7-Zip。
// 顺序：PATH（但必须旁边真有 7zG.exe，scoop 那种只有 7z.exe 的 shim 不算）
//      → 注册表 HKLM\SOFTWARE\7-Zip 的 Path64/Path → %ProgramFiles% 下的 7-Zip 目录
// 只缓存"找到了"：没找到不固化，否则用户在程序开着的时候装了 7-Zip，菜单就永远不出现。
const std::wstring& ZipDir()
{
	static std::wstring dir;
	static uint64_t lastFailMs = 0;
	if (!dir.empty()) return dir;
	// 失败后每 5 秒最多重探一次，避免每次右键都把 PATH / 注册表走一遍。
	uint64_t now = GetTickCount64();
	if (lastFailMs != 0 && now - lastFailMs < 5000) return dir;

	wchar_t found[1024] = {};
	DWORD length = SearchPathW(nullptr, L"7z.exe", nullptr, 1024, found, nullptr);
	if (length > 0 && length < 1024)
	{
		std::wstring candidate = DirOf(found);
		if (IsFile(candidate + L"7zG.exe")) { dir = candidate; return dir; }
	}
	std::wstring candidate = RegZipDir();
	if (!candidate.empty() && IsFile(candidate + L"7zG.exe")) { dir = candidate; return dir; }

	wchar_t programFiles[MAX_PATH] = {};
	if (GetEnvironmentVariableW(L"ProgramFiles", programFiles, MAX_PATH) > 0)
	{
		candidate = EnsureSlash(std::wstring(programFiles) + L"\\7-Zip");
		if (IsFile(candidate + L"7zG.exe")) { dir = candidate; return dir; }
	}
	lastFailMs = now;
	return dir;
}

struct ZipWait
{
	HANDLE process = nullptr;
};

// 7zG 是独立进程，不等它结束就刷新，等于没刷新。
void CALLBACK OnZipFinished(PVOID param, BOOLEAN)
{
	ZipWait* wait = (ZipWait*)param;
	HANDLE process = wait->process;
	delete wait;
	HWND target = g.hwnd;
	if (target) PostMessageW(target, kMsgArchive, 0, 0);
	if (process) CloseHandle(process);
}

void RunZipGui(const std::wstring& exe, const std::wstring& args, const std::wstring& workDir)
{
	if (exe.empty()) return;
	std::wstring command = Quote(exe);
	if (!args.empty()) command += L" " + args;

	// CreateProcessW 要可写缓冲，且不认 const wchar_t*。
	std::vector<wchar_t> buffer(command.begin(), command.end());
	buffer.push_back(0);

	std::vector<wchar_t> cwd;
	if (!workDir.empty())
	{
		cwd.assign(workDir.begin(), workDir.end());
		cwd.push_back(0);
	}

	STARTUPINFOW startup{ sizeof(startup) };
	// 起一个 GUI 子进程时，只要 STARTUPINFO 里既没有 STARTF_FORCEONFEEDBACK
	// 也没有 STARTF_FORCEOFFFEEDBACK，系统就会按"进程启动反馈"给我们显示
	// 箭头 + 小沙漏（IDC_APPSTARTING）。原文（sdk-api
	// processthreadsapi/ns-processthreadsapi-startupinfow.md:394）：
	//   "If a GUI process is being started and neither STARTF_FORCEONFEEDBACK or
	//    STARTF_FORCEOFFFEEDBACK is specified, the process feedback cursor is used."
	// 这个光标归系统管，SetCursor / WM_SETCURSOR 都收不掉它，只能从启动标志上关；
	// 0x00000080 的说明是 "the feedback cursor is forced off ... The Normal Select
	// cursor is displayed."（同文件 168-174 行）。第 161 条。
	startup.dwFlags = STARTF_FORCEOFFFEEDBACK;
	PROCESS_INFORMATION info{};
	if (!CreateProcessW(nullptr, buffer.data(), nullptr, nullptr, FALSE, 0, nullptr,
		cwd.empty() ? nullptr : cwd.data(), &startup, &info))
	{
		SetStatus(L"启动 7-Zip 失败：" + NameOf(exe), true);
		return;
	}
	CloseHandle(info.hThread);

	ZipWait* wait = new ZipWait{ info.hProcess };
	HANDLE registration = nullptr;
	if (!RegisterWaitForSingleObject(&registration, info.hProcess, OnZipFinished, wait,
		INFINITE, WT_EXECUTEONLYONCE))
	{
		delete wait;
		CloseHandle(info.hProcess);
	}
}

// 7-Zip 自己判断"这个文件值不值得给解压项"用的是排除表，不是压缩格式白名单：
// 除了下面这些（图片/文本/代码/音视频的常见纯内容格式），其余都当成可能可解
// （.exe 也在内——自解压包）。表从 ContextMenu.cpp 的
// kExtractExcludeExtensions 原样抄来。
bool InExtractExcludeList(const std::wstring& ext)
{
	static const wchar_t kExclude[] =
		L" 3gp aac ans ape asc asm asp aspx avi awk"
		L" bas bat bmp"
		L" c cs cls clw cmd cpp csproj css ctl cxx"
		L" def dep dlg dsp dsw"
		L" eps"
		L" f f77 f90 f95 fla flac frm"
		L" gif"
		L" h hpp hta htm html hxx"
		L" ico idl inc ini inl"
		L" java jpeg jpg js"
		L" la lnk log"
		L" mak manifest wmv mov mp3 mp4 mpe mpeg mpg m4a"
		L" ofr ogg"
		L" pac pas pdf php php3 php4 php5 phptml pl pm png ps py pyo"
		L" ra rb rc reg rka rm rtf"
		L" sed sh shn shtml sln sql srt swa"
		L" tcl tex tiff tta txt"
		L" vb vcproj vbs"
		L" mkv wav webm wma wv"
		L" xml xsd xsl xslt"
		L" ";

	std::wstring needle = L" " + ext + L" ";
	return std::wstring(kExclude).find(needle) != std::wstring::npos;
}

std::wstring LowerAscii(std::wstring value)
{
	for (wchar_t& ch : value)
	{
		if (ch >= L'A' && ch <= L'Z') ch = (wchar_t)(ch - L'A' + L'a');
	}
	return value;
}

bool IsArchiveInnerExt(const std::wstring& ext)
{
	static const wchar_t* kList[] = {
		L"7z", L"zip", L"rar", L"cab", L"tar", L"gz", L"bz2", L"xz", L"wim", L"iso", L"lzma", L"z"
	};
	for (const wchar_t* item : kList)
	{
		if (ext == item) return true;
	}
	return false;
}

// 和 7-Zip 的 CreateArchiveName() 一致：单文件取"第一个点"之前，目录取原名；
// 目标 .7z 已存在就往后加 _2 / _3，别让用户开局就撞覆盖。
std::wstring UniqueArchiveBase(const std::wstring& dir, const std::wstring& base)
{
	if (!IsFile(dir + base + L".7z")) return base;
	for (int index = 2; index < 1000; ++index)
	{
		std::wstring candidate = base + L"_" + std::to_wstring(index);
		if (!IsFile(dir + candidate + L".7z")) return candidate;
	}
	return base;
}
} // namespace

bool ArchiveGuiReady()
{
	return !ZipDir().empty();
}

bool ArchiveFmReady()
{
	const std::wstring& dir = ZipDir();
	return !dir.empty() && IsFile(dir + L"7zFM.exe");
}

// 目录不给解压项；扩展名在排除表里也不给。
bool ArchiveCanExtract(const std::wstring& name)
{
	size_t dot = name.find_last_of(L'.');
	if (dot == std::wstring::npos || dot + 1 >= name.size()) return false;
	std::wstring ext = LowerAscii(name.substr(dot + 1));
	if (ext.size() > 32) return false;
	return !InExtractExcludeList(ext);
}

// "解压到 "xxx\"" 里的 xxx：去扩展名、去尾部空格，分卷再剥一层。
std::wstring ArchiveExtractFolderName(const std::wstring& name)
{
	size_t dot = name.find_last_of(L'.');
	std::wstring base = (dot == std::wstring::npos) ? name : name.substr(0, dot);
	std::wstring ext = (dot == std::wstring::npos) ? std::wstring() : LowerAscii(name.substr(dot + 1));

	while (!base.empty() && base.back() == L' ') base.pop_back();

	size_t dot2 = base.find_last_of(L'.');
	if (dot2 != std::wstring::npos && dot2 > 0)
	{
		std::wstring inner = LowerAscii(base.substr(dot2 + 1));
		bool strip = false;
		if (ext == L"001" && IsArchiveInnerExt(inner)) strip = true;
		if (ext == L"rar" && (inner == L"part001" || inner == L"part01" || inner == L"part1")) strip = true;
		if (strip)
		{
			base.resize(dot2);
			while (!base.empty() && base.back() == L' ') base.pop_back();
		}
	}

	if (base.empty()) base = name + L"~";   // ".txt" 这种没有主名的
	return base;
}

// "添加到压缩包…" 对话框里预填的名字（不带扩展名，-saa 负责补 .7z）。
std::wstring ArchiveAddBaseName(const std::wstring& path, bool isDir)
{
	std::wstring name = NameOf(path);
	if (!isDir)
	{
		size_t first = name.find(L'.');
		if (first != std::wstring::npos && first > 0 && name.find(L'.', first + 1) == std::wstring::npos)
			name.resize(first);
	}
	if (name.empty()) name = L"Archive";
	return UniqueArchiveBase(DirOf(path), name);
}

void ArchiveOpen(const std::wstring& path)
{
	const std::wstring& dir = ZipDir();
	if (dir.empty() || path.empty()) return;
	if (!ArchiveFmReady())
	{
		SetStatus(L"没有找到 7zFM.exe，无法打开压缩包", true);
		return;
	}
	RunZipGui(dir + L"7zFM.exe", Quote(path), DirOf(path));
}

void ArchiveExtractTo(const std::wstring& path)
{
	const std::wstring& dir = ZipDir();
	if (dir.empty() || path.empty()) return;

	std::wstring parent = DirOf(path);
	std::wstring folder = ArchiveExtractFolderName(NameOf(path));
	if (folder.empty()) return;

	// x 保留完整路径；-o 后面不留空格（7-Zip 的写法）。
	std::wstring args = L"x -o" + Quote(folder) + L" " + Quote(NameOf(path));
	RunZipGui(dir + L"7zG.exe", args, parent);
}

// 多选"添加到压缩包…"（第 182 条）：工作目录仍是这些条目所在的目录，
// `--` 之后一次给足所有名字，7zG 自己弹对话框问归档名、覆盖、密码。
// 单选也走这里：预填名照 7-Zip 的规矩取那条自己的名字，多选取容器的目录名。
void ArchiveAddSelection(const std::wstring& folder, const std::vector<std::wstring>& names)
{
	const std::wstring& dir = ZipDir();
	if (dir.empty() || folder.empty() || names.empty()) return;

	std::wstring base;
	if (names.size() == 1)
	{
		const std::wstring full = JoinPath(folder, names[0]);
		base = ArchiveAddBaseName(full, IsDirectory(full));
	}
	else
	{
		base = NameOf(folder);
		// 盘根没有叶子名（`E:\`），别让对话框空着。
		if (base.empty() || base == folder) base = L"Archive";
		base = UniqueArchiveBase(folder, base);
	}

	std::wstring args = L"a -ad -saa -- " + Quote(base);
	for (const std::wstring& name : names) args += L" " + Quote(name);
	RunZipGui(dir + L"7zG.exe", args, folder);
}
