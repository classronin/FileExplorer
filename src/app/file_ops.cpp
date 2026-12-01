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

namespace
{
struct UndoOp
{
	int kind = 0;
	std::wstring a;
	std::wstring b;
	std::vector<std::wstring> list;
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

static bool InRect(const RECT& rect, POINT pt)
{
	return pt.x >= rect.left && pt.x < rect.right && pt.y >= rect.top && pt.y < rect.bottom;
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

static std::wstring CurrentUserSid()
{
	static std::wstring cached;
	if (!cached.empty()) return cached;

	HANDLE token = nullptr;
	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return std::wstring();

	DWORD needed = 0;
	GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
	if (!needed)
	{
		CloseHandle(token);
		return std::wstring();
	}
	std::vector<BYTE> buffer(needed);
	if (!GetTokenInformation(token, TokenUser, buffer.data(), needed, &needed))
	{
		CloseHandle(token);
		return std::wstring();
	}
	CloseHandle(token);

	TOKEN_USER* user = reinterpret_cast<TOKEN_USER*>(buffer.data());
	LPWSTR text = nullptr;
	if (!ConvertSidToStringSidW(user->User.Sid, &text) || !text) return std::wstring();
	cached = text;
	LocalFree(text);
	return cached;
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
{
	if (paths.empty()) return false;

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

	std::vector<std::wstring> destinations;
	std::vector<bool> destinationFree;
	std::vector<bool> sourceDirs;
	destinations.reserve(paths.size());
	destinationFree.reserve(paths.size());
	sourceDirs.reserve(paths.size());
	for (const std::wstring& path : paths)
	{
		std::wstring destination = JoinPath(folder, LeafLabel(path));
		destinations.push_back(destination);
		destinationFree.push_back(!PathExists(destination));
		sourceDirs.push_back(IsDirectory(path));
	}

	bool ok = ShellFileOp(move ? FO_MOVE : FO_COPY, paths, folder);
	g.dropHandled = true;
	if (move)
	{
		// 只记录确实完成且目标名未被占用的移动，撤销时才能原路移回。
		for (size_t i = 0; i < paths.size(); ++i)
		{
			if (!destinationFree[i] || PathExists(paths[i]) || !PathExists(destinations[i])) continue;
			RecordUndo(3, paths[i], destinations[i]);
			MoveThumbCache(paths[i], destinations[i], sourceDirs[i]);
		}
	}
	Refresh(false, true, true);
	if (ok) SetStatus(move ? L"已移动到该文件夹" : L"已复制到该文件夹");
	else SetStatus(move ? L"移动未完成" : L"复制未完成", true);
	return ok;
}

void DeletePathsToRecycle(const std::vector<std::wstring>& paths)
{
	if (paths.empty()) return;
	bool ok = ShellFileOp(FO_DELETE, paths, std::wstring(),
		FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI);
	if (ok)
	{
		std::vector<std::wstring> deleted;
		for (const std::wstring& path : paths)
		{
			if (!PathExists(path)) deleted.push_back(path);
		}
		if (!deleted.empty())
		{
			RecordUndoList(4, deleted);
			RemoveDeletedFromView(deleted);
		}
	}
	if (ok) SetStatus(L"已删除到回收站");
	else SetStatus(L"删除未完成", true);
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
	// 跟随回收站“显示删除确认对话框”：勾选时走本程序自绘确认框，未勾选时直接删除。
	if (ShellConfirmRecycleDelete())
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
	if (PathExists(target))
	{
		SetStatus(L"同名项目已存在", true);
		return false;
	}
	if (!MoveFileW(ApiPath(entry.path).c_str(), ApiPath(target).c_str()))
	{
		SetStatus(L"重命名失败", true);
		return false;
	}
	RecordUndo(1, entry.path, target);
	MoveThumbCache(entry.path, target, entry.isDir);
	if (!UpdateEntryRename(entry.path, target)) Refresh(false, true, true);
	SetStatus(L"已重命名");
	return true;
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

	Entry entry;
	entry.name = LeafLabel(target);
	entry.path = target;
	entry.isDir = true;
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
	SetStatus(L"已新建目录");
	return true;
}

void UndoLast()
{
	if (gUndo.empty())
	{
		SetStatus(L"没有可撤销的操作", true);
		return;
	}
	UndoOp op = gUndo.back();
	gUndo.pop_back();

	bool ok = false;
	bool movedDirectory = false;
	bool restored = false;
	if (op.kind == 1 || op.kind == 3)
	{
		movedDirectory = IsDirectory(op.b);
		ok = MoveFileW(ApiPath(op.b).c_str(), ApiPath(op.a).c_str()) != FALSE;
	}
	else if (op.kind == 2) ok = RemoveDirectoryW(ApiPath(op.a).c_str()) != FALSE;
	else if (op.kind == 4)
	{
		std::vector<std::wstring> failed;
		for (const std::wstring& path : op.list)
		{
			if (RestoreRecycleCopy(path)) restored = true;
			else failed.push_back(path);
		}
		ok = failed.empty();
		if (!ok)
		{
			op.list = std::move(failed);
			gUndo.push_back(op);
		}
	}

	if (ok)
	{
		gRedo.push_back(op);
		if (op.kind == 1 || op.kind == 3)
		{
			MoveThumbCache(op.b, op.a, movedDirectory);
			if (!UpdateEntryRename(op.b, op.a)) Refresh(false, true, true);
		}
		else if (op.kind == 4)
		{
			Refresh(false, true, true);
		}
		else
		{
			Refresh(false, true, true);
		}
		SetStatus(op.kind == 4 ? L"已撤销删除" : L"已撤销");
	}
	else
	{
		if (op.kind == 4 && restored) Refresh(false, true, true);
		SetStatus(restored ? L"部分撤销失败" : L"撤销失败", true);
	}
}

void RedoLast()
{
	if (gRedo.empty())
	{
		SetStatus(L"没有可恢复的操作", true);
		return;
	}
	UndoOp op = gRedo.back();
	gRedo.pop_back();

	bool ok = false;
	bool movedDirectory = false;
	if (op.kind == 1 || op.kind == 3)
	{
		movedDirectory = IsDirectory(op.a);
		ok = MoveFileW(ApiPath(op.a).c_str(), ApiPath(op.b).c_str()) != FALSE;
	}
	else if (op.kind == 2) ok = CreateDirectoryW(ApiPath(op.a).c_str(), nullptr) != FALSE;
	else if (op.kind == 4)
	{
		std::vector<std::wstring> existing;
		for (const std::wstring& path : op.list)
		{
			if (PathExists(path)) existing.push_back(path);
		}
		if (!existing.empty())
		{
			ok = ShellFileOp(FO_DELETE, existing, std::wstring(),
				FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI);
			if (ok) RemoveDeletedFromView(existing);
		}
	}

	if (ok)
	{
		gUndo.push_back(op);
		if (op.kind == 1 || op.kind == 3)
		{
			MoveThumbCache(op.a, op.b, movedDirectory);
			if (!UpdateEntryRename(op.a, op.b)) Refresh(false, true, true);
		}
		else if (op.kind == 4)
		{
			// 删除已在原列表位置就地移除，不再整页刷新。
		}
		else
		{
			Refresh(false, true, true);
		}
		SetStatus(op.kind == 4 ? L"已删除到回收站" : L"已恢复");
	}
	else
	{
		gRedo.push_back(op);
		SetStatus(L"恢复失败", true);
	}
}

