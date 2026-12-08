#include "app/app.h"
#include "ui/pane.h"
#include "app/file_ops_internal.h"
#include "core/model.h"
#include "platform/platform.h"
#include "filesystem/filesystem.h"
#include "navigation/navigation.h"
#include "ui/ui.h"

#include <windowsx.h>
#include <sddl.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <memory>
#include <thread>

namespace
{
struct UndoOp
{
	int kind = 0;
	std::wstring a;
	std::wstring b;
	std::vector<std::wstring> list;
	// kind 5（整批移动）用：list = 原位置，list2 = 现在的位置，一一对应。
	// 一次拖放/一次移动只算一条记录，撤销时整组一起回来。
	std::vector<std::wstring> list2;
};
std::vector<UndoOp> gUndo;
std::vector<UndoOp> gRedo;
}

static void RecordUndo(int kind, const std::wstring& a, const std::wstring& b)
{
	UndoOp op;
	op.kind = kind;
	op.a = a;
	op.b = b;
	gUndo.push_back(op);
	if (gUndo.size() > 32) gUndo.erase(gUndo.begin());
	gRedo.clear();
}

static void RecordUndoList(int kind, const std::vector<std::wstring>& list)
{
	if (list.empty()) return;
	UndoOp op;
	op.kind = kind;
	op.list = list;
	gUndo.push_back(op);
	if (gUndo.size() > 32) gUndo.erase(gUndo.begin());
	gRedo.clear();
}

// 整批移动：sources[i] 原来是 sources[i]，现在在 destinations[i]。
// 一次操作只压一条记录——多选拖 5 个文件，撤销一次就该 5 个一起回来。
static void RecordUndoPairs(int kind, const std::vector<std::wstring>& sources,
	const std::vector<std::wstring>& destinations)
{
	if (sources.empty() || sources.size() != destinations.size()) return;
	UndoOp op;
	op.kind = kind;
	op.list = sources;
	op.list2 = destinations;
	gUndo.push_back(op);
	if (gUndo.size() > 32) gUndo.erase(gUndo.begin());
	gRedo.clear();
}


// 拖放落盘用的整批记录：move 走 kind 5（原位置 ↔ 现在位置），
// 复制走 kind 6（撤销 = 把复制出来的删进回收站，重做 = 再复制一次）。
void RecordDropHistory(bool move, const std::vector<std::wstring>& sources,
	const std::vector<std::wstring>& destinations)
{
	RecordUndoPairs(move ? 5 : 6, sources, destinations);
}

void MoveThumbCache(const std::wstring& oldPath, const std::wstring& newPath, bool directory)
{
	RenameThumbPathsInMemory(oldPath, newPath, directory);
	ThumbCacheRenamePath(oldPath, newPath, directory);
}

std::vector<std::wstring> SelectedPaths()
{
	std::vector<std::wstring> paths;
	for (int i = 0; i < (int)g.entries.size() && i < (int)g.sel.size(); ++i)
	{
		if (g.sel[i]) paths.push_back(g.entries[i].path);
	}
	return paths;
}

static std::wstring NormalizeForCompare(std::wstring path)
{
	for (wchar_t& ch : path)
	{
		if (ch == L'/') ch = L'\\';
	}
	while (path.size() > 3 && path.back() == L'\\') path.pop_back();
	return path;
}

static bool SamePath(const std::wstring& left, const std::wstring& right)
{
	return _wcsicmp(NormalizeForCompare(left).c_str(), NormalizeForCompare(right).c_str()) == 0;
}

bool SamePathText(const std::wstring& left, const std::wstring& right)
{
	return SamePath(left, right);
}

static std::wstring CurrentUserSid()
{
	// SID 取法只有一份，在 platform/recycle_bin.cpp（自己写回收站那边也要用）。
	return CurrentUserSidText();
}

static bool ReadRecycleInfo(const std::wstring& infoPath, std::wstring& originalPath)
{
	HANDLE file = CreateFileW(ApiPath(infoPath).c_str(), GENERIC_READ,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) return false;

	LARGE_INTEGER size{};
	if (!GetFileSizeEx(file, &size) || size.QuadPart < 28 || size.QuadPart > 64 * 1024)
	{
		CloseHandle(file);
		return false;
	}

	std::vector<BYTE> data((size_t)size.QuadPart);
	DWORD read = 0;
	bool ok = ReadFile(file, data.data(), (DWORD)data.size(), &read, nullptr) != FALSE;
	CloseHandle(file);
	if (!ok || read < 28) return false;

	// $I 结构：8 字节版本、8 字节原大小、8 字节删除时间；
	// 版本 2 在 24 偏移处多一个 4 字节名称长度，原始路径从 28 开始。
	DWORD version = *reinterpret_cast<const DWORD*>(data.data());
	size_t offset = version >= 2 ? 28 : 24;
	if (data.size() <= offset + sizeof(wchar_t)) return false;

	const wchar_t* text = reinterpret_cast<const wchar_t*>(data.data() + offset);
	size_t maxChars = (data.size() - offset) / sizeof(wchar_t);
	size_t length = 0;
	while (length < maxChars && text[length]) ++length;
	if (!length) return false;

	std::wstring path(text, length);
	if (path.rfind(L"\\??\\", 0) == 0) path.erase(0, 4);
	originalPath = std::move(path);
	return true;
}

static bool FindRecycleCopy(const std::wstring& originalPath, std::wstring& infoPath, std::wstring& dataPath)
{
	wchar_t volume[MAX_PATH] = {};
	if (!GetVolumePathNameW(originalPath.c_str(), volume, MAX_PATH)) return false;
	if (volume[0] == 0 || volume[1] != L':') return false;

	std::wstring sid = CurrentUserSid();
	if (sid.empty()) return false;

	std::wstring folder = std::wstring(volume) + L"$Recycle.Bin\\" + sid;
	std::wstring pattern = folder + L"\\$I*";
	WIN32_FIND_DATAW found{};
	HANDLE search = FindFirstFileW(pattern.c_str(), &found);
	if (search == INVALID_HANDLE_VALUE) return false;

	FILETIME newest{};
	bool matched = false;
	do
	{
		if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
		std::wstring candidateInfo = folder + L"\\" + found.cFileName;
		std::wstring candidateOriginal;
		if (!ReadRecycleInfo(candidateInfo, candidateOriginal)) continue;
		if (!SamePath(candidateOriginal, originalPath)) continue;

		if (!matched || CompareFileTime(&found.ftLastWriteTime, &newest) > 0)
		{
			std::wstring candidateData = found.cFileName;
			candidateData.replace(0, 2, L"$R");
			candidateData = folder + L"\\" + candidateData;
			if (!PathExists(candidateData)) continue;
			infoPath = candidateInfo;
			dataPath = candidateData;
			newest = found.ftLastWriteTime;
			matched = true;
		}
	} while (FindNextFileW(search, &found));
	FindClose(search);
	return matched;
}

static bool RestoreRecycleCopy(const std::wstring& originalPath)
{
	std::wstring infoPath;
	std::wstring dataPath;
	if (!FindRecycleCopy(originalPath, infoPath, dataPath)) return false;
	if (PathExists(originalPath)) return false;
	if (!MoveFileW(ApiPath(dataPath).c_str(), ApiPath(originalPath).c_str())) return false;

	// $I 只是回收站元数据；$R 移回原位后同步清掉，避免留下孤立记录。
	DeleteFileW(ApiPath(infoPath).c_str());
	return true;
}

static bool IsInList(const std::wstring& path, const std::vector<std::wstring>& paths)
{
	for (const std::wstring& candidate : paths)
	{
		if (SamePath(path, candidate)) return true;
	}
	return false;
}

static void RemoveDeletedFromView(const std::vector<std::wstring>& deleted)
{
	if (deleted.empty()) return;

	std::vector<Entry> entries;
	std::vector<char> selection;
	std::vector<int> remap(g.entries.size(), -1);
	entries.reserve(g.entries.size());
	selection.reserve(g.entries.size());

	for (int i = 0; i < (int)g.entries.size(); ++i)
	{
		if (IsInList(g.entries[i].path, deleted)) continue;
		remap[i] = (int)entries.size();
		entries.push_back(g.entries[i]);
		selection.push_back(i < (int)g.sel.size() ? g.sel[i] : 0);
	}

	g.entries.swap(entries);
	g.sel.swap(selection);
	g.lead = (g.lead >= 0 && g.lead < (int)remap.size()) ? remap[g.lead] : -1;
	g.anchor = (g.anchor >= 0 && g.anchor < (int)remap.size()) ? remap[g.anchor] : -1;

	g.directoryEntries.erase(std::remove_if(g.directoryEntries.begin(), g.directoryEntries.end(),
		[&](const Entry& entry) { return IsInList(entry.path, deleted); }), g.directoryEntries.end());

	g.listLayoutValid = false;
	g.iconLabelRowsValid = false;
	RebuildVisible();
	// 条目下标整体前移了，任何还指着旧下标的交互状态都要作废。
	if (g.hoverItem >= (int)g.visible.size()) g.hoverItem = -1;
	g.dragItem = -1;
	g.dropItem = -1;
	g.marqueeBase.clear();
	ClampScroll();
	DirCacheInvalidate(g.path);
	RequestVisibleThumbs();
	if (g.hwnd) InvalidateAll();
}

// SHFileOperationW 不支持超过 MAX_PATH 的路径（文档要求这类场景改用 IFileOperation）。
// 长路径走这里：FOF_* 标志同义，逐条下发给 Shell，回收站 / 撤销语义不变。
static bool ShellFileOpLong(UINT function, const std::vector<std::wstring>& paths,
	const std::wstring& destination, FILEOP_FLAGS extraFlags, bool* aborted)
{
	IFileOperation* op = nullptr;
	if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op))) || !op)
		return false;
	op->SetOperationFlags(FOF_ALLOWUNDO | FOF_WANTNUKEWARNING | extraFlags);

	bool ok = true;
	IShellItem* target = nullptr;
	if (function != FO_DELETE && !destination.empty())
	{
		if (FAILED(SHCreateItemFromParsingName(destination.c_str(), nullptr,
			IID_PPV_ARGS(&target))))
			ok = false;
	}
	for (size_t i = 0; ok && i < paths.size(); ++i)
	{
		IShellItem* item = nullptr;
		if (FAILED(SHCreateItemFromParsingName(paths[i].c_str(), nullptr,
			IID_PPV_ARGS(&item))))
		{
			ok = false;
			break;
		}
		HRESULT hr = E_FAIL;
		if (function == FO_DELETE) hr = op->DeleteItem(item, nullptr);
		else if (target && function == FO_MOVE) hr = op->MoveItem(item, target, nullptr, nullptr);
		else if (target) hr = op->CopyItem(item, target, nullptr, nullptr);
		item->Release();
		if (FAILED(hr)) ok = false;
	}
	if (target) target->Release();

	BOOL anyAborted = FALSE;
	if (ok) ok = SUCCEEDED(op->PerformOperations());
	if (ok) op->GetAnyOperationsAborted(&anyAborted);
	op->Release();
	if (aborted) *aborted = anyAborted != FALSE;
	return ok && !anyAborted;
}

bool ShellFileOp(UINT function, const std::vector<std::wstring>& paths, const std::wstring& destination,
	FILEOP_FLAGS extraFlags, bool* aborted)
{	if (paths.empty()) return false;

	// 只要有一条（或目标目录）超过 MAX_PATH，SHFileOperation 必定失败。
	bool tooLong = destination.size() >= MAX_PATH;
	for (const std::wstring& path : paths)
	{
		if (path.size() >= MAX_PATH) tooLong = true;
	}
	if (tooLong) return ShellFileOpLong(function, paths, destination, extraFlags, aborted);

	std::wstring from;
	for (const std::wstring& path : paths)
	{
		from += path;
		from.push_back(L'\0');
	}
	from.push_back(L'\0');

	std::wstring folder = destination;
	if (!folder.empty() && folder.back() != L'\\') folder.push_back(L'\\');

	std::wstring to;
	if (!folder.empty())
	{
		to = folder;
		to.push_back(L'\0');
		to.push_back(L'\0');
	}

	SHFILEOPSTRUCTW op{};
	op.hwnd = g.hwnd;
	op.wFunc = function;
	op.pFrom = from.c_str();
	op.pTo = folder.empty() ? nullptr : to.c_str();
	op.fFlags = FOF_ALLOWUNDO | FOF_WANTNUKEWARNING | extraFlags;
	int result = SHFileOperationW(&op);
	if (aborted) *aborted = op.fAnyOperationsAborted != FALSE;
	return result == 0 && !op.fAnyOperationsAborted;
}

// ---------------------------------------------------------------------------
//  后台整批文件操作
// ---------------------------------------------------------------------------

// 在后台 STA 线程里跑一遍 IFileOperation（长路径也吃，不用再拼双 \0 字符串）。
// 全部静默：不弹进度、不弹确认、不弹错误——界面上的"正在复制/移动…"由状态栏负责。
// 删除不走这里（见下面的 DeleteWithShellWindow / DeletePathsToRecycle）。
static bool RunShellOp(ShellOpJob& job)
{
	IFileOperation* op = nullptr;
	if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op))) || !op)
		return false;

	DWORD flags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT | FOF_NOCONFIRMMKDIR;
	op->SetOperationFlags(flags);

	IShellItem* target = nullptr;
	if (!job.folder.empty())
		SHCreateItemFromParsingName(job.folder.c_str(), nullptr, IID_PPV_ARGS(&target));

	bool ok = true;
	for (size_t i = 0; ok && i < job.paths.size(); ++i)
	{
		IShellItem* item = nullptr;
		if (FAILED(SHCreateItemFromParsingName(job.paths[i].c_str(), nullptr, IID_PPV_ARGS(&item))))
		{
			ok = false;
			break;
		}
		HRESULT hr = E_FAIL;
		if (!target) hr = E_FAIL;
		else if (job.kind == ShellOpMove)
		{
			// 移动遇到同名项：不静默覆盖，直接失败，由收尾消息说清是哪一项。
			if (!job.destinationFree[i]) hr = HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
			else hr = op->MoveItem(item, target, nullptr, nullptr);
		}
		else
		{
			const wchar_t* newName = i < job.newNames.size() && !job.newNames[i].empty()
				? job.newNames[i].c_str() : nullptr;
			hr = op->CopyItem(item, target, newName, nullptr);
		}
		item->Release();
		if (FAILED(hr)) ok = false;
	}
	if (target) target->Release();

	BOOL anyAborted = FALSE;
	if (ok) ok = SUCCEEDED(op->PerformOperations());
	if (ok) op->GetAnyOperationsAborted(&anyAborted);
	op->Release();
	job.aborted = anyAborted != FALSE;

	// 批量里有一条失败，IFileOperation 会把整批的返回值拉成失败；但通常只有个别项
	// 真的没落成。这里逐条对账：目标不存在的单独重试一次（pTo 直接给"目标全路径"，
	// 这也是 Windows 自己的"复制并改名"形态，probe7 实测 ret=0），仍不成的记进 failed。
	// 用户按了"取消"就绝不重试——取消是用户的决定。
	if (!job.aborted)
	{
		for (size_t i = 0; i < job.paths.size(); ++i)
		{
			if (PathExists(job.destinations[i])) continue;
			std::wstring from = job.paths[i];
			from.push_back(L'\0');
			from.push_back(L'\0');
			std::wstring dest = job.destinations[i];
			dest.push_back(L'\0');
			dest.push_back(L'\0');
			SHFILEOPSTRUCTW one{};
			one.wFunc = job.kind == ShellOpMove ? FO_MOVE : FO_COPY;
			one.pFrom = from.c_str();
			one.pTo = dest.c_str();
			one.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT | FOF_NOCONFIRMMKDIR;
			int result = SHFileOperationW(&one);
			if (result != 0 || one.fAnyOperationsAborted || !PathExists(job.destinations[i]))
				job.failed.push_back(job.paths[i]);
		}
	}

	job.ok = !job.aborted && job.failed.empty();
	return job.ok;
}

// ---------------------------------------------------------------------------
//  删除：整批交给 Windows 自己的窗口
// ---------------------------------------------------------------------------
// 标志 FOF_ALLOWUNDO | FOF_WANTNUKEWARNING | FOF_NOCONFIRMATION：
// "是否删除"这一问已经由自绘面板问过（confirm_dialog.cpp），这里再弹一次就是重复确认；
// 而 NOCONFIRMATION 不会吞掉"文件太大，无法放入回收站，是否永久删除"——按 SHFILEOPSTRUCT
// 文档，FOF_WANTNUKEWARNING "partially overrides FOF_NOCONFIRMATION"
//（MicrosoftDocs/sdk-api shellapi/ns-shellapi-shfileopstructw.md:248）。
// 剩下的系统 UI：进度窗口（带"取消"）、真删警告、"文件正在使用：重试 / 跳过"。
// 这也是资源管理器按 Delete 的次序：先问一次，放不进回收站时再问一次。
// 必须在 UI 线程调用：IFileOperation 只允许 STA（main.cpp:24 已 OleInitialize）；
// 系统的模态窗口自带消息循环，所以本窗口在这期间仍然重画，只是不接受点击。
namespace
{
bool DeleteWithShellWindow(const std::vector<std::wstring>& paths)
{
	if (paths.empty()) return true;
	IFileOperation* op = nullptr;
	if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op))) || !op)
		return false;
	op->SetOwnerWindow(g.hwnd);
	op->SetOperationFlags(FOF_ALLOWUNDO | FOF_WANTNUKEWARNING | FOF_NOCONFIRMATION | FOF_NOCONFIRMMKDIR);
	bool queued = true;
	for (const std::wstring& path : paths)
	{
		IShellItem* item = nullptr;
		if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item)))) continue;
		if (FAILED(op->DeleteItem(item, nullptr))) queued = false;
		item->Release();
	}
	BOOL aborted = FALSE;
	HRESULT hr = queued ? op->PerformOperations() : E_FAIL;
	if (SUCCEEDED(hr)) op->GetAnyOperationsAborted(&aborted);
	op->Release();
	if (FAILED(hr)) return false;
	return aborted == FALSE;
}
}

// 同目录复制/粘贴时的新名字：名字 - 副本、名字 - 副本 (2)…
std::wstring UniqueCopyName(const std::wstring& folder, const std::wstring& leaf)
{
	size_t dot = leaf.find_last_of(L'.');
	std::wstring base = leaf;
	std::wstring ext;
	if (dot != std::wstring::npos && dot > 0)
	{
		base = leaf.substr(0, dot);
		ext = leaf.substr(dot);
	}
	for (int n = 1; n < 1000; ++n)
	{
		std::wstring candidate = base + L" - 副本";
		if (n > 1)
		{
			wchar_t suffix[32];
			swprintf_s(suffix, L" (%d)", n);
			candidate += suffix;
		}
		candidate += ext;
		if (!PathExists(JoinPath(folder, candidate))) return candidate;
	}
	return base + L" - 副本" + ext;
}

bool StartShellOp(ShellOpJob* job)
{
	if (!job) return false;
	// 移动/复制在后台静默跑（快、且不该为一次拖动弹进度框）；删除不经过这里，
	// 它直接交给 Windows 的窗口（DeletePathsToRecycle）。
	g.shellOps += 1;
	if (g.shellOps == 1)
	{
		g.shellOpLabel = job->kind == ShellOpMove ? L"正在移动" : L"正在复制";
		g.shellOpStart = GetTickCount64();
	}
	SetStatus(g.shellOpLabel + L"…");
	HWND hwnd = g.hwnd;
	if (hwnd) InvalidateAll();

	std::thread([job, hwnd]()
	{
		// IFileOperation 只允许 STA（官方文档），MTA 上必须退回 SHFileOperation。
		HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
		job->ok = RunShellOp(*job);
		if (SUCCEEDED(hr)) CoUninitialize();
		if (hwnd && IsWindow(hwnd)) PostMessageW(hwnd, kMsgFileOp, 0, (LPARAM)job);
		else delete job;
	}).detach();
	return true;
}

void HandleShellOpMessage(LPARAM lParam)
{
	ShellOpJob* job = (ShellOpJob*)lParam;
	if (!job) return;
	if (g.shellOps > 0) g.shellOps -= 1;
	if (g.shellOps == 0) g.shellOpLabel.clear();

	const bool ok = job->ok;
	const bool cut = job->cut;
	std::vector<std::wstring> remaining;


	// 移动/复制：算一遍"到底变了什么"，撤销、缩略图迁移、自动选中都靠它。
	bool changed = false;
	for (size_t i = 0; i < job->paths.size(); ++i)
	{
		bool sourceExists = PathExists(job->paths[i]);
		bool destinationExists = PathExists(job->destinations[i]);
		if (!sourceExists || (job->destinationFree[i] && destinationExists)) changed = true;
		if (sourceExists) remaining.push_back(job->paths[i]);
	}

	if (job->kind == ShellOpMove && ok)
	{
		// 先把"这次真的搬成功的那几项"收成一对一对，再压一条记录：
		// 以前每项压一条，多选移动后要按 N 次撤销，用户看到的就是"一个一个回来"。
		std::vector<std::wstring> sources;
		std::vector<std::wstring> destinations;
		for (size_t i = 0; i < job->paths.size(); ++i)
		{
			if (PathExists(job->paths[i]) || !PathExists(job->destinations[i])) continue;
			if (!job->fromPaste)
			{
				// 拖放移动才进撤销栈；粘贴的"移动"由壳自己管，撤销栈会串。
				if (!job->destinationFree[i]) continue;
				sources.push_back(job->paths[i]);
				destinations.push_back(job->destinations[i]);
			}
			MoveThumbCache(job->paths[i], job->destinations[i], job->sourceDirs[i]);
		}
		if (!job->fromPaste) RecordUndoPairs(5, sources, destinations);
		g.dropHandled = true;
	}

	if (job->fromPaste)
	{
		if (cut && job->aborted)
		{
			g.clip = remaining;
			g.cut = !remaining.empty();
			g.clipVersion += 1;
		}
		else if (cut && ok)
		{
			g.clip.clear();
			g.cut = false;
			g.clipVersion += 1;
		}
		g.pasteSelectArmed = (changed || ok);
		g.pasteSelectPaths.clear();
		for (const std::wstring& destination : job->destinations)
		{
			if (PathExists(destination)) g.pasteSelectPaths.push_back(destination);
		}
		if (changed || ok) Refresh(false, true, true);
	}
	else if (changed || ok)
	{
		Refresh(false, true, true);
	}

	if (job->kind == ShellOpMove)
	{
		if (ok) SetStatus(L"已移动到该文件夹");
		else if (job->aborted) SetStatus(L"已取消移动", true);
		else if (!job->failed.empty()) SetStatus(L"未能移动 " + LeafLabel(job->failed.front()), true);
		else SetStatus(L"移动未完成", true);
	}
	else
	{
		if (ok) SetStatus(L"已复制到该文件夹");
		else if (job->aborted) SetStatus(L"已取消复制", true);
		else if (!job->failed.empty()) SetStatus(L"未能复制 " + LeafLabel(job->failed.front()), true);
		else SetStatus(L"复制未完成", true);
	}

	delete job;
	if (g.shellOps > 0) SetStatus(g.shellOpLabel + L"…");
	if (g.hwnd) InvalidateAll();
}



// ---------------------------------------------------------------------------
//  Commands
// ---------------------------------------------------------------------------

// ShellExecute 走的是老接口，长路径它不认；换成 Shell 条目执行动词，
// 和资源管理器双击 / 右键"属性"是同一条路（条目按 shell 命名空间解析，不受 MAX_PATH 限制）。
// CMINVOKECOMMANDINFO 的 lpVerb 是 ANSI 字符串，动词只能是 "open" / "properties" 这类 ASCII。
static bool InvokeShellVerb(const std::wstring& path, const char* verb)
{
	IShellItem* item = nullptr;
	if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item))) || !item)
		return false;
	bool ok = false;
	IContextMenu* menu = nullptr;
	if (SUCCEEDED(item->BindToHandler(nullptr, BHID_SFUIObject, IID_PPV_ARGS(&menu))) && menu)
	{
		CMINVOKECOMMANDINFO info{};
		info.cbSize = sizeof(info);
		info.hwnd = g.hwnd;
		info.lpVerb = verb;
		info.nShow = SW_SHOWNORMAL;
		ok = SUCCEEDED(menu->InvokeCommand(&info));
		menu->Release();
	}
	item->Release();
	return ok;
}

void OpenPathShell(const std::wstring& path)
{
	if (path.empty()) return;
	auto invoked = [](const std::wstring& target)
	{
		return (INT_PTR)ShellExecuteW(g.hwnd, L"open", target.c_str(), nullptr, nullptr,
			SW_SHOWNORMAL) > 32;
	};
	if (invoked(path)) return;
	if (path.size() >= MAX_PATH && invoked(ApiPath(path))) return;
	if (!InvokeShellVerb(path, "open")) SetStatus(L"打开失败", true);
}

void OpenEntry(int entryIndex)
{
	if (entryIndex < 0 || entryIndex >= (int)g.entries.size()) return;
	const Entry& entry = g.entries[entryIndex];
	if (entry.isDir)
	{
		NavigateTo(entry.path, true);
		return;
	}
	OpenPathShell(entry.path);
}

bool DropPathsIntoFolder(const std::vector<std::wstring>& paths, const std::wstring& folder, bool move)
{
	if (paths.empty() || folder.empty()) return false;

	ShellOpJob* job = new ShellOpJob();
	job->kind = move ? ShellOpMove : ShellOpCopy;
	job->folder = folder;
	job->paths = paths;
	job->destinations.reserve(paths.size());
	job->destinationFree.reserve(paths.size());
	job->sourceDirs.reserve(paths.size());
	job->newNames.reserve(paths.size());
	for (const std::wstring& path : paths)
	{
		const std::wstring leaf = LeafLabel(path);
		std::wstring destination = JoinPath(folder, leaf);
		std::wstring newName;
		// 复制到同名项时改名（名字 - 副本），移动则保持"冲突就失败、绝不覆盖"。
		if (!move && PathExists(destination))
		{
			newName = UniqueCopyName(folder, leaf);
			destination = JoinPath(folder, newName);
		}
		job->destinations.push_back(destination);
		job->destinationFree.push_back(!PathExists(destination));
		job->sourceDirs.push_back(IsDirectory(path));
		job->newNames.push_back(newName);
	}
	// 拖放的落盘在后台跑：这里先把"这次拖放已经有人管了"记下来，
	// 免得拖动返回后 window_input 再补一次重扫。
	g.dropHandled = true;
	return StartShellOp(job);
}

void DeletePathsToRecycle(const std::vector<std::wstring>& paths)
{
	if (paths.empty()) return;

	std::vector<std::wstring> todo;
	for (const std::wstring& path : paths)
	{
		if (PathExists(path)) todo.push_back(path);
	}
	if (todo.empty()) return;

	// 先走快路：自己往 X:\$Recycle.Bin\<SID>\ 里写 $I + 把项改名成 $R（platform/recycle_bin.cpp）。
	// Windows 的引擎要逐个文件过一遍壳的删除流程，实时杀毒每个文件都扫一次——这就是"太慢"。
	// 快路只是同一块盘上的两次元数据操作，几万个文件也是瞬间。
	// 快路不收的（超过回收站上限、被占用、网络盘、重解析点、策略限制）在收尾时整批交回
	// Windows 自己的窗口，由它去问"是否永久删除""重试还是跳过"。
	//
	// 确认已经在 DeleteSelection() 里问过了（自绘面板，第 123 条）：走到这里就是"已经答应删"。
	FastRecycleJob* job = new FastRecycleJob();
	job->requested = todo;
	SetStatus(L"正在移到回收站…");
	// 这期间目录变更监视不要驱动整页重扫：一边搬一边刷，屏幕会跳。
	g.shellModal = true;
	if (g.hwnd) InvalidateAll();

	HWND hwnd = g.hwnd;
	std::thread([job, hwnd]()
	{
		FastRecyclePaths(job->requested, job->recycled, job->fallback);
		if (hwnd && IsWindow(hwnd)) PostMessageW(hwnd, kMsgFastRecycle, 0, (LPARAM)job);
		else delete job;
	}).detach();
}

void HandleFastRecycleMessage(LPARAM lParam)
{
	FastRecycleJob* job = (FastRecycleJob*)lParam;
	if (!job) return;

	if (!job->recycled.empty())
	{
		RemoveDeletedFromView(job->recycled);
	}

	// 快路没搬的那些，再确认一次还在原地（期间可能已被别人删掉）。
	std::vector<std::wstring> left;
	for (const std::wstring& path : job->fallback)
	{
		if (PathExists(path)) left.push_back(path);
	}
	const size_t fast = job->recycled.size();
	// 一次删除动作只能压一条撤销记录：快路搬走的 + 回退给引擎删掉的合成一条，
	// 否则 Ctrl+Z 要按两次（和"多选移动撤销一个一个回来"是同一类错误）。
	// 注意必须在 delete job 之前把名单拷出来。
	std::vector<std::wstring> undone = job->recycled;
	delete job;

	int goneLeft = 0;
	bool queued = true;
	if (!left.empty())
	{
		// 剩下的整批交给 Windows：进度窗口、"是否永久删除"、"重试/跳过"都是它的。
		queued = DeleteWithShellWindow(left);
		std::vector<std::wstring> gone;
		for (const std::wstring& path : left)
		{
			if (!PathExists(path)) gone.push_back(path);
		}
		goneLeft = (int)gone.size();
		if (!gone.empty())
		{
			undone.insert(undone.end(), gone.begin(), gone.end());
			RemoveDeletedFromView(gone);
		}
	}
	RecordUndoList(4, undone);

	g.shellModal = false;
	const int total = (int)(fast + left.size());
	const int done = (int)fast + goneLeft;
	if (done == total) SetStatus(L"已删除到回收站");
	else if (done == 0) SetStatus(queued ? L"已取消删除" : L"删除未完成", true);
	else SetStatus(L"已删除 " + std::to_wstring(done) + L" 项，" +
		std::to_wstring(total - done) + L" 项留在原处", true);
	Refresh(false, true, true);
	if (g.hwnd) InvalidateAll();
}

void DeleteSelection()
{
	// 驱动器视图里"选中"的是盘符本身：绝不允许走到删除路径。
	if (DrivesView())
	{
		SetStatus(L"驱动器不能删除", true);
		return;
	}
	std::vector<std::wstring> paths = SelectedPaths();
	if (paths.empty()) return;
	// 要不要确认，只看系统设置（同 Explorer）：SSF_NOCONFIRMRECYCLE 为 0 就自己弹一次。
	// 弹的是本程序自绘的面板，不再走 MessageBoxW——系统框的字体、DPI、暗色主题都和界面打架。
	// 默认键"是"（Enter）、只有是/否、单项带名字，语义照 shell32 的回收站确认框，见 confirm_dialog.cpp。
	SHELLFLAGSTATE flags{};
	SHGetSettings(&flags, SSF_NOCONFIRMRECYCLE);
	if (!flags.fNoConfirmRecycle)
	{
		OpenDeleteConfirm(paths);
		return;
	}
	DeletePathsToRecycle(paths);
}

void ShowProperties()
{
	int entryIndex = g.lead;
	if (entryIndex < 0 && !g.entries.empty()) entryIndex = 0;
	if (entryIndex < 0 || entryIndex >= (int)g.entries.size()) return;
	ShowPropertiesForPath(g.entries[entryIndex].path);
}

void ShowPropertiesForPath(const std::wstring& path)
{
	if (path.empty()) return;
	if (path.size() >= MAX_PATH)
	{
		if (!InvokeShellVerb(path, "properties")) SetStatus(L"打开属性失败", true);
		return;
	}

	SHELLEXECUTEINFOW info{};
	info.cbSize = sizeof(info);
	info.fMask = SEE_MASK_INVOKEIDLIST;
	info.hwnd = g.hwnd;
	info.lpVerb = L"properties";
	info.lpFile = path.c_str();
	info.nShow = SW_SHOWNORMAL;
	ShellExecuteExW(&info);
}

static std::wstring RenameDisplay(const std::wstring& path)
{
	std::wstring root = g.path;
	if (!root.empty() && root.back() != L'\\') root.push_back(L'\\');
	if (_wcsnicmp(path.c_str(), root.c_str(), root.size()) == 0) return path.substr(root.size());
	return LeafLabel(path);
}

static bool UpdateEntryRename(const std::wstring& oldPath, const std::wstring& newPath)
{
	bool found = false;
	auto apply = [&](std::vector<Entry>& entries, bool keepDisplay)
	{
		for (Entry& entry : entries)
		{
			if (_wcsicmp(entry.path.c_str(), oldPath.c_str()) != 0) continue;
			found = true;
			entry.path = newPath;
			entry.name = LeafLabel(newPath);
			entry.icon = CachedIconIndex(entry, false);
			entry.iconLarge = CachedIconIndex(entry, true);
			if (keepDisplay && !entry.display.empty()) entry.display = RenameDisplay(newPath);
			else entry.display.clear();
		}
	};
	apply(g.entries, true);
	apply(g.directoryEntries, false);
	if (!found) return false;

	int oldScrollX = g.scrollX;
	g.hoverItem = -1;
	RebuildVisible();
	g.scrollX = oldScrollX;
	ClampScroll();
	DirCacheStore(g.path, g.directoryEntries);
	RequestVisibleThumbs();
	if (g.hwnd) InvalidateAll();
	return true;
}

bool DoRename(int entryIndex, const std::wstring& newName)
{
	if (entryIndex < 0 || entryIndex >= (int)g.entries.size()) return false;
	if (HasInvalidNameChar(newName))
	{
		SetStatus(L"名称无效", true);
		return false;
	}
	const Entry entry = g.entries[entryIndex];
	if (newName == entry.name) return true;

	std::wstring target = JoinPath(ParentOf(entry.path), newName);
	// 只改大小写的重命名（`resvg` → `reSVG`）：`PathExists(target)` 命中的其实就是源自己，
	// 不能当成"同名项目已存在"挡掉（第 183 条）。NTFS 的 MoveFileW 支持这种改名，
	// 一次调用就把磁盘上的大小写换掉，之后刷新才看得到新写法。
	const bool caseOnly = _wcsicmp(entry.path.c_str(), target.c_str()) == 0;
	if (!caseOnly && PathExists(target))
	{
		SetStatus(L"同名项目已存在", true);
		return false;
	}
	if (!MoveFileW(ApiPath(entry.path).c_str(), ApiPath(target).c_str()))
	{
		// 兜底：只改大小写时，先挪到一个临时名再挪回目标名。
		// MoveFileW 在 NTFS 上一般能直接改名，但遇到被占用/网络卷/大小写不敏感的共享时会失败；
		// 两步走不改变任何别的东西，只是为了把名字的写法换掉（第 183 条）。
		bool ok = false;
		if (caseOnly)
		{
			for (int attempt = 0; attempt < 8 && !ok; ++attempt)
			{
				std::wstring temp = target + L".~rename" + std::to_wstring(attempt);
				if (PathExists(temp)) continue;
				if (MoveFileW(ApiPath(entry.path).c_str(), ApiPath(temp).c_str()))
				{
					if (MoveFileW(ApiPath(temp).c_str(), ApiPath(target).c_str())) ok = true;
					else MoveFileW(ApiPath(temp).c_str(), ApiPath(entry.path).c_str());   // 挪回去，别留下半截
				}
			}
		}
		if (!ok)
		{
			SetStatus(L"重命名失败", true);
			return false;
		}
	}
	RecordUndo(1, entry.path, target);
	MoveThumbCache(entry.path, target, entry.isDir);
	if (!UpdateEntryRename(entry.path, target)) Refresh(false, true, true);
	SetStatus(L"已重命名");
	return true;
}

// 新建出来的东西怎么"进列表"：目录、空文件、快捷方式走同一套收尾。
static void AdoptNewEntry(const std::wstring& target, bool isDir)
{
	Entry entry;
	entry.name = LeafLabel(target);
	entry.path = target;
	entry.isDir = isDir;
	std::vector<Entry> resolved{ entry };
	ResolveEntryIcons(resolved);
	entry = resolved[0];

	// 新建后立即进入列表末尾并保持在原地命名；不再等待异步扫描重建整页。
	if (!g.filter.empty())
	{
		g.filter.clear();
		g.filterCaret = 0;
		g.filterAnchor = 0;
		// 这里清词是为了拿到完整目录列表，不算用户退出搜索：
		// historyFilter 一起清掉，免得多压一条重复的历史记录。
		g.historyFilter.clear();
		g.entries = g.directoryEntries;
	}
	g.directoryEntries.push_back(entry);
	g.entries.push_back(entry);
	g.sel.assign(g.entries.size(), 0);
	DirCacheStore(g.path, g.directoryEntries);
	RebuildVisible();
}

// 目录里没被占用的名字：base / base-1 / base-2 …（扩展名在外面拼，比较时按完整名字）。
static std::wstring UniqueChildBase(const std::wstring& base, const std::wstring& ext)
{
	auto taken = [&ext](const std::wstring& stem)
	{
		return PathExists(JoinPath(g.path, stem + ext));
	};
	if (!taken(base)) return base;
	for (int index = 1; index < 100000; ++index)
	{
		std::wstring candidate = base + L"-" + std::to_wstring(index);
		if (!taken(candidate)) return candidate;
	}
	return base;
}

static bool CreateEmptyFileAt(const std::wstring& path)
{
	HANDLE file = CreateFileW(ApiPath(path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
		FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) return false;
	CloseHandle(file);
	return true;
}

// 落一个 .lnk：IShellLinkW 描述目标 + IPersistFile::Save 写盘。
// 出处（本地克隆）：E:\source\github.com\MicrosoftDocs\sdk-api\sdk-api-src\content\shobjidl_core\
//   nn-shobjidl_core-ishelllinkw.md（SetPath / SetWorkingDirectory 的用途）、
//   nn-shobjidl_core-ipersistfile.md（Save 才是真正写文件的那一步）。
// 注意：壳的链接对象不认 \\?\ 前缀，目标与落地路径都先剥掉（长路径的 .lnk 这里不保证）。
// 这个函数会被 UI 线程和撤销线程同时用到，两边都是 STA（见 StartUndoJob 的 CoInitializeEx）。
static bool CreateShortcutFile(const std::wstring& lnkPath, const std::wstring& target)
{
	if (lnkPath.empty() || target.empty()) return false;
	if (PathExists(lnkPath)) return false;   // 重做时已经有同名 .lnk：别覆盖用户的东西
	IShellLinkW* link = nullptr;
	HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
		IID_PPV_ARGS(&link));
	if (FAILED(hr) || !link) return false;

	bool ok = false;
	const std::wstring plainTarget = StripApiPrefix(target);
	link->SetPath(plainTarget.c_str());
	std::wstring workDir = IsDirectory(target) ? target : ParentOf(target);
	if (!workDir.empty()) link->SetWorkingDirectory(StripApiPrefix(workDir).c_str());
	IPersistFile* file = nullptr;
	if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file))) && file)
	{
		ok = SUCCEEDED(file->Save(StripApiPrefix(lnkPath).c_str(), TRUE));
		file->Release();
	}
	link->Release();
	return ok && PathExists(lnkPath);
}

// 快捷方式的基础名：资源管理器对文件是 "<去扩展名的名字> - 快捷方式"，对目录是 "<目录名> - 快捷方式"。
static std::wstring ShortcutBaseName(const std::wstring& name, bool isDir)
{
	if (isDir) return name;
	const std::wstring ext = ExtensionOf(name);
	if (ext.empty() || ext.size() >= name.size()) return name;
	return name.substr(0, name.size() - ext.size());
}

bool DoNewFolder(const std::wstring& name)
{
	if (HasInvalidNameChar(name))
	{
		SetStatus(L"名称无效", true);
		return false;
	}
	std::wstring target = JoinPath(g.path, name);
	if (PathExists(target))
	{
		SetStatus(L"同名项目已存在", true);
		return false;
	}
	if (!CreateDirectoryW(ApiPath(target).c_str(), nullptr))
	{
		SetStatus(L"新建目录失败", true);
		return false;
	}
	RecordUndo(2, target, std::wstring());
	AdoptNewEntry(target, true);
	SetStatus(L"已新建目录");
	return true;
}

bool DoNewMarkdown(std::wstring& createdPath)
{
	if (g.path.empty()) return false;
	std::wstring stem = UniqueChildBase(L"新建 Markdown 文档", L".md");
	std::wstring target = JoinPath(g.path, stem + L".md");
	if (!CreateEmptyFileAt(target))
	{
		SetStatus(L"新建文件失败", true);
		return false;
	}
	// kind 7：撤销 = 删掉这个文件，重做 = 再建一个同名空文件（内容本来就是空的）。
	RecordUndo(7, target, std::wstring());
	AdoptNewEntry(target, false);
	createdPath = target;
	SetStatus(L"已新建 Markdown 文档");
	return true;
}


bool DoCreateShortcut(int entryIndex)
{
	if (entryIndex < 0 || entryIndex >= (int)g.entries.size()) return false;
	// 拷一份：后面 AdoptNewEntry 会重建列表，引用会失效。
	const std::wstring target = g.entries[entryIndex].path;
	const bool isDir = g.entries[entryIndex].isDir;
	if (g.path.empty() || target.empty()) return false;
	std::wstring base = ShortcutBaseName(LeafLabel(target), isDir) + L" - 快捷方式";
	base = UniqueChildBase(base, L".lnk");
	const std::wstring lnk = JoinPath(g.path, base + L".lnk");
	if (!CreateShortcutFile(lnk, target))
	{
		SetStatus(L"创建快捷方式失败", true);
		return false;
	}
	// kind 8：a = 落地的 .lnk，b = 它指向的目标。撤销删 .lnk，重做按 b 重建。
	RecordUndo(8, lnk, target);
	AdoptNewEntry(lnk, false);
	SetStatus(L"已创建快捷方式");
	return true;
}

// 撤销/重做专用的移动。两级：
//  1. MoveFileExW + MOVEFILE_COPY_ALLOWED：同卷是纯改名；跨卷的**文件**会退化成复制+删源。
//  2. 跨卷的**目录**上面那条一定失败——文档写死 "When moving a directory, the destination
//     must be on the same drive"（winbase/nf-winbase-movefileexw.md），
//     这时退回壳的 FO_MOVE（资源管理器搬目录就是这条路，带长路径处理）。
static bool MovePath(const std::wstring& from, const std::wstring& to)
{
	if (from.empty() || to.empty()) return false;
	if (MoveFileExW(ApiPath(from).c_str(), ApiPath(to).c_str(), MOVEFILE_COPY_ALLOWED)) return true;
	if (PathExists(to)) return false;   // 目标已存在：不是跨卷问题，别再让壳去覆盖
	const std::wstring parent = ParentOf(to);
	if (parent.empty()) return false;
	bool done = ShellFileOp(FO_MOVE, std::vector<std::wstring>{ from }, parent,
		FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI);
	return done && PathExists(to);
}

// ---- 撤销 / 重做（第 129 条：移到后台线程）----
//
// 为什么搬后台：同卷撤销就是一次改名，本来不慢；但跨卷撤销一个目录，壳要整棵树复制，
// 几万个文件能在 UI 线程上冻到"未响应"。结构照删除快路（第 122 条）：
// UI 线程只建 job、起线程；干完 PostMessage 回来。
//
// 线程边界：磁盘上的事全在后台；栈的增删、缩略图缓存、选中、刷新、状态栏全回 UI 线程做，
// 这些都不线程安全，也不该从后台摸 g。
struct UndoJob
{
	int mode = 0;                      // 0 = 撤销，1 = 重做
	UndoOp op;
	bool ok = false;
	bool touched = false;              // 磁盘上真的动过东西（失败时决定刷不刷）
	std::vector<std::wstring> movedA;  // 成功的对：从哪儿搬的
	std::vector<std::wstring> movedB;  // 成功的对：搬到哪儿
	std::vector<std::wstring> failedA;
	std::vector<std::wstring> failedB;
	std::vector<std::wstring> deleted; // 重做删除：确认磁盘上已经不在的
};

static void RunUndoJob(UndoJob* job)
{
	UndoOp& op = job->op;
	const bool undo = job->mode == 0;
	bool ok = false;

	if (op.kind == 1 || op.kind == 3)
	{
		ok = undo ? MovePath(op.b, op.a) : MovePath(op.a, op.b);
		job->touched = ok;
	}
	else if (op.kind == 2)
	{
		ok = undo ? RemoveDirectoryW(ApiPath(op.a).c_str()) != FALSE
		          : CreateDirectoryW(ApiPath(op.a).c_str(), nullptr) != FALSE;
		job->touched = ok;
	}
	else if (op.kind == 7)
	{
		// 新建普通文件：撤销 = 删掉，重做 = 再建一个空文件。
		ok = undo ? DeleteFileW(ApiPath(op.a).c_str()) != FALSE : CreateEmptyFileAt(op.a);
		job->touched = ok;
	}
	else if (op.kind == 8)
	{
		// 新建快捷方式：撤销 = 删掉 .lnk，重做 = 按记下的目标重建（不是造空文件，见第 162 条）。
		ok = undo ? DeleteFileW(ApiPath(op.a).c_str()) != FALSE : CreateShortcutFile(op.a, op.b);
		job->touched = ok;
	}
	else if (op.kind == 4)
	{
		if (undo)
		{
			for (const std::wstring& path : op.list)
			{
				if (RestoreRecycleCopy(path)) job->touched = true;
				else job->failedA.push_back(path);
			}
			ok = job->failedA.empty();
		}
		else
		{
			std::vector<std::wstring> existing;
			for (const std::wstring& path : op.list)
			{
				if (PathExists(path)) existing.push_back(path);
			}
			ok = true;
			if (!existing.empty())
			{
				// 和第一次删除一样进回收站：少了 FOF_ALLOWUNDO 就是永久删除。
				ShellFileOp(FO_DELETE, existing, std::wstring(),
					FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI);
				// 壳报失败也可能已经删掉一部分：按磁盘上的事实对账，别信返回值。
				for (const std::wstring& path : existing)
				{
					if (PathExists(path)) job->failedA.push_back(path);
					else job->deleted.push_back(path);
				}
				job->touched = !job->deleted.empty();
				ok = job->failedA.empty();
			}
		}
	}
	else if (op.kind == 5)
	{
		for (size_t i = 0; i < op.list.size() && i < op.list2.size(); ++i)
		{
			const std::wstring& from = undo ? op.list2[i] : op.list[i];
			const std::wstring& to = undo ? op.list[i] : op.list2[i];
			if (!PathExists(from)) continue;   // 已经不在了：没什么可搬
			if (MovePath(from, to))
			{
				job->movedA.push_back(from);
				job->movedB.push_back(to);
				job->touched = true;
			}
			else
			{
				job->failedA.push_back(op.list[i]);
				job->failedB.push_back(op.list2[i]);
			}
		}
		ok = job->failedA.empty();
	}
	else if (op.kind == 6)
	{
		// 复制型拖放：撤销 = 把复制出来的那些条目删进回收站；重做 = 从原位置再复制一次。
		if (undo)
		{
			std::vector<std::wstring> existing;
			for (const std::wstring& path : op.list2)
			{
				if (PathExists(path)) existing.push_back(path);
			}
			ok = true;
			if (!existing.empty())
			{
				ShellFileOp(FO_DELETE, existing, std::wstring(),
					FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI);
				for (const std::wstring& path : existing)
				{
					if (PathExists(path)) job->failedA.push_back(path);
					else job->deleted.push_back(path);
				}
				job->touched = !job->deleted.empty();
				ok = job->failedA.empty();
			}
		}
		else
		{
			for (size_t i = 0; i < op.list.size() && i < op.list2.size(); ++i)
			{
				if (!PathExists(op.list[i])) continue;   // 源没了，重做不了
				if (PathExists(op.list2[i])) continue;   // 目标还在（撤销没删掉），跳过
				const std::wstring folder = ParentOf(op.list2[i]);
				ShellFileOp(FO_COPY, std::vector<std::wstring>{ op.list[i] }, folder,
					FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI);
				if (PathExists(op.list2[i]))
				{
					job->movedB.push_back(op.list2[i]);
					job->touched = true;
				}
				else job->failedB.push_back(op.list2[i]);
			}
			ok = job->failedB.empty() && job->touched;
		}
	}

	job->ok = ok;
}

static void StartUndoJob(int mode)
{
	const bool undo = mode == 0;
	if (g.undoRunning)
	{
		SetStatus(undo ? L"正在撤销，请稍候" : L"正在恢复，请稍候", true);
		return;
	}
	// 有别的文件操作在跑时不接：磁盘上还在变，硬撤会把"正在搬的那一项"两边各动一遍。
	if (g.shellOps > 0 || g.shellModal)
	{
		SetStatus(undo ? L"正在处理文件操作，稍后再撤销" : L"正在处理文件操作，稍后再恢复", true);
		return;
	}

	std::vector<UndoOp>& stack = undo ? gUndo : gRedo;
	if (stack.empty())
	{
		SetStatus(undo ? L"没有可撤销的操作" : L"没有可恢复的操作", true);
		return;
	}

	UndoJob* job = new UndoJob();
	job->mode = mode;
	job->op = stack.back();
	stack.pop_back();

	g.undoRunning = true;
	// 搬的过程中别让目录监视驱动整页重扫：一边搬一边刷，屏幕会跳（和删除快路同一个理由）。
	g.shellModal = true;
	SetStatus(undo ? L"正在撤销…" : L"正在恢复…");
	if (g.hwnd) InvalidateAll();

	HWND hwnd = g.hwnd;
	std::thread([job, hwnd]()
	{
		// 跨卷搬目录要退回壳（SHFileOperation / IFileOperation），这两条都要 COM；
		// 裸 std::thread 上没有 COM，不初始化就是 CO_E_NOTINITIALIZED 一路失败。
		const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
		RunUndoJob(job);
		if (hwnd && IsWindow(hwnd)) PostMessageW(hwnd, kMsgUndoDone, 0, (LPARAM)job);
		else delete job;
		if (SUCCEEDED(hrCo)) CoUninitialize();
	}).detach();
}

void UndoLast()
{
	StartUndoJob(0);
}

void RedoLast()
{
	StartUndoJob(1);
}

void HandleUndoDone(LPARAM lParam)
{
	UndoJob* job = (UndoJob*)lParam;
	if (!job) return;

	const bool undo = job->mode == 0;
	UndoOp op = job->op;
	const bool ok = job->ok;
	const bool touched = job->touched;

	g.undoRunning = false;
	g.shellModal = false;

	if (ok)
	{
		(undo ? gRedo : gUndo).push_back(op);

		if (op.kind == 1 || op.kind == 3)
		{
			const std::wstring& from = undo ? op.b : op.a;
			const std::wstring& to = undo ? op.a : op.b;
			MoveThumbCache(from, to, IsDirectory(to));
			if (!UpdateEntryRename(from, to)) Refresh(false, true, true);
		}
		else if (op.kind == 4)
		{
			if (undo) Refresh(false, true, true);
			else RemoveDeletedFromView(job->deleted);
		}
		else if (op.kind == 6)
		{
			if (undo) RemoveDeletedFromView(job->deleted);
			Refresh(false, true, true);
		}
		else
		{
			// kind 2 / kind 5：缩略图缓存按真正搬成功的对挪
			for (size_t i = 0; i < job->movedA.size() && i < job->movedB.size(); ++i)
			{
				MoveThumbCache(job->movedA[i], job->movedB[i], IsDirectory(job->movedB[i]));
			}
			if (op.kind == 5 && undo)
			{
				// 整批搬回来之后把它们选中（资源管理器撤销移动也是这样），
				// 用粘贴那套"扫描完再选"的机制，别在旧列表上硬选。
				g.pasteSelectArmed = true;
				g.pasteSelectPaths = op.list;
			}
			Refresh(false, true, true);
		}

		if (op.kind == 4)
		{
			if (undo) SetStatus(L"已撤销删除");
			else SetStatus(job->deleted.empty() ? L"要删除的项已不在原处" : L"已删除到回收站");
		}
		else if (op.kind == 5 && undo) SetStatus(L"已撤销 " + std::to_wstring(op.list.size()) + L" 项");
		else if (op.kind == 6 && undo) SetStatus(L"已撤销复制");
		else SetStatus(undo ? L"已撤销" : L"已恢复");
	}
	else
	{
		// 只把失败项压回栈顶：已经成功的部分不能再被下次撤销搬一遍。
		if (op.kind == 4 && undo) op.list = job->failedA;
		else if (op.kind == 5)
		{
			op.list = job->failedA;
			op.list2 = job->failedB;
		}
		else if (op.kind == 6)
		{
			// 只把没落定的那一对压回去：撤销时"还存在的目标"，重做时"还没复制的目标"。
			std::vector<std::wstring> keepA;
			std::vector<std::wstring> keepB;
			for (size_t i = 0; i < op.list.size() && i < op.list2.size(); ++i)
			{
				const bool settled = undo ? !PathExists(op.list2[i]) : PathExists(op.list2[i]);
				if (settled) continue;
				keepA.push_back(op.list[i]);
				keepB.push_back(op.list2[i]);
			}
			op.list = keepA;
			op.list2 = keepB;
		}
		(undo ? gUndo : gRedo).push_back(op);
		if (touched) Refresh(false, true, true);
		SetStatus(touched ? (undo ? L"部分撤销失败" : L"部分恢复失败")
		                  : (undo ? L"撤销失败" : L"恢复失败"), true);
	}

	delete job;
}
