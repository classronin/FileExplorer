#include "shell/drop_target.h"
#include "ui/pane.h"

#include "app/app.h"
#include "core/model.h"
#include "filesystem/filesystem.h"
#include "navigation/navigation.h"
#include "platform/platform.h"
#include "ui/ui.h"

#include <shlguid.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <urlmon.h>

#include <algorithm>
#include <cwchar>
#include <string>
#include <thread>
#include <new>
#include <vector>

namespace
{
bool InRect(const RECT& rect, POINT pt)
{
	return pt.x >= rect.left && pt.x < rect.right && pt.y >= rect.top && pt.y < rect.bottom;
}

std::wstring TrimPath(const std::wstring& path)
{
	std::wstring result = path;
	while (result.size() > 3 && (result.back() == L'\\' || result.back() == L'/'))
		result.pop_back();
	return result;
}

bool SamePath(const std::wstring& a, const std::wstring& b)
{
	return _wcsicmp(TrimPath(a).c_str(), TrimPath(b).c_str()) == 0;
}

bool IsWithin(const std::wstring& child, const std::wstring& parent)
{
	std::wstring c = TrimPath(child);
	std::wstring p = TrimPath(parent);
	if (p.empty() || c.size() <= p.size()) return false;
	if (_wcsnicmp(c.c_str(), p.c_str(), p.size()) != 0) return false;
	if (p.back() == L'\\' || p.back() == L'/') return true;
	return c[p.size()] == L'\\' || c[p.size()] == L'/';
}

bool ReadHDrop(IDataObject* data, std::vector<std::wstring>& paths)
{
	if (!data) return false;

	FORMATETC format{ CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
	STGMEDIUM medium{};
	if (FAILED(data->GetData(&format, &medium))) return false;

	if (medium.tymed == TYMED_HGLOBAL && medium.hGlobal)
	{
		HDROP drop = (HDROP)GlobalLock(medium.hGlobal);
		if (drop)
		{
			UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
			for (UINT i = 0; i < count; ++i)
			{
				UINT length = DragQueryFileW(drop, i, nullptr, 0);
				if (!length) continue;
				std::wstring path(length + 1, L'\0');
				if (DragQueryFileW(drop, i, &path[0], length + 1))
				{
					path.resize(length);
					paths.push_back(path);
				}
			}
			GlobalUnlock(medium.hGlobal);
		}
	}
	ReleaseStgMedium(&medium);
	return !paths.empty();
}

bool ReadShellIdList(IDataObject* data, std::vector<std::wstring>& paths)
{
	if (!data) return false;
	FORMATETC format{ (CLIPFORMAT)RegisterClipboardFormatW(CFSTR_SHELLIDLIST), nullptr,
		DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
	STGMEDIUM medium{};
	if (FAILED(data->GetData(&format, &medium))) return false;

	if (medium.tymed == TYMED_HGLOBAL && medium.hGlobal)
	{
		const CIDA* cida = (const CIDA*)GlobalLock(medium.hGlobal);
		if (cida)
		{
			PCUIDLIST_ABSOLUTE parent = (PCUIDLIST_ABSOLUTE)((const BYTE*)cida + cida->aoffset[0]);
			for (UINT i = 0; i < cida->cidl; ++i)
			{
				PCUIDLIST_RELATIVE child = (PCUIDLIST_RELATIVE)((const BYTE*)cida + cida->aoffset[i + 1]);
				PIDLIST_ABSOLUTE full = ILCombine(parent, child);
				if (!full) continue;
				// 动态缓冲：长路径（>MAX_PATH）不再被截断。
				DWORD size = MAX_PATH;
				for (int attempt = 0; attempt < 4; ++attempt)
				{
					std::vector<wchar_t> buffer(size);
					if (SHGetPathFromIDListEx(full, buffer.data(), (DWORD)buffer.size(), 0))
					{
						paths.emplace_back(buffer.data());
						break;
					}
					if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) break;
					size *= 4;
				}
				ILFree(full);
			}
			GlobalUnlock(medium.hGlobal);
		}
	}
	ReleaseStgMedium(&medium);
	return !paths.empty();
}

bool ReadPaths(IDataObject* data, std::vector<std::wstring>& paths)
{
	if (ReadHDrop(data, paths)) return true;
	return ReadShellIdList(data, paths);
}

// 来源是"虚拟文件"（压缩包里的条目、回收站、搜索结果的聚合项…）时，它给我们的 CF_HDROP
// 只是一份临时解压目录，真正的选中项在 CFSTR_FILEDESCRIPTOR 里。这种数据不能按路径搬。
// 判据：数据对象是否提供虚拟文件描述表。资源管理器压缩包只给宽字符名的
// FileGroupDescriptorW，7-Zip 等来源给 FileGroupDescriptor，两个都得问。
bool HasVirtualFiles(IDataObject* data)
{
	if (!data) return false;
	const wchar_t* names[] = { CFSTR_FILEDESCRIPTORW, CFSTR_FILEDESCRIPTOR };
	for (const wchar_t* name : names)
	{
		FORMATETC format{ (CLIPFORMAT)RegisterClipboardFormatW(name), nullptr,
			DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
		if (data->QueryGetData(&format) == S_OK) return true;
	}
	return false;
}

// 把数据对象整个交给"目标文件夹"的 Shell 拖放目标，由系统自己解包落地。
// 出处：Explorer++ 的 PasteViaSimulatedDrop()（Helper/ClipboardHelper.cpp:164-187）——
// 它也是 SHBindToObject 目标目录 → CreateViewObject(IID_IDropTarget) → DragEnter/Drop，
// 而不是自己去解释 CF_HDROP。
bool DropViaShell(IDataObject* data, const std::wstring& folder)
{
	if (!data || folder.empty()) return false;
	PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(folder.c_str());
	if (!pidl) return false;

	bool ok = false;
	IShellFolder* shellFolder = nullptr;
	if (SUCCEEDED(SHBindToObject(nullptr, pidl, nullptr, IID_PPV_ARGS(&shellFolder))) && shellFolder)
	{
		IDropTarget* target = nullptr;
		if (SUCCEEDED(shellFolder->CreateViewObject(nullptr, IID_PPV_ARGS(&target))) && target)
		{
			POINTL pt{ 0, 0 };
			DWORD effect = DROPEFFECT_COPY;
			if (SUCCEEDED(target->DragEnter(data, MK_LBUTTON, pt, &effect)) &&
				effect != DROPEFFECT_NONE)
			{
				effect = DROPEFFECT_COPY;
				ok = SUCCEEDED(target->Drop(data, MK_LBUTTON, pt, &effect)) &&
					effect != DROPEFFECT_NONE;
			}
			else
			{
				target->DragLeave();
			}
			target->Release();
		}
		shellFolder->Release();
	}
	ILFree(pidl);
	return ok;
}

bool ResolveTarget(POINTL screen, std::wstring& folder, int& entry, int& tabIndex)
{
	folder.clear();
	entry = -1;
	tabIndex = -1;
	if (!g.hwnd) return false;

	POINT pt{ screen.x, screen.y };
	if (!ScreenToClient(g.hwnd, &pt)) return false;

	int tab = SidebarTabAt(pt);
	if (tab >= 0 && tab < (int)g.tabs.size())
	{
		folder = g.tabs[tab].path;
		tabIndex = tab;
		return !folder.empty();
	}

	RECT list = ListRect();
	if (!InRect(list, pt)) return false;
	if (OverScrollbar(pt) || OverHScrollbar(pt)) return false;

	int visible = ItemAt(pt);
	if (visible >= 0)
	{
		int candidate = EntryFromVisible(visible);
		if (candidate < 0 || candidate >= (int)g.entries.size()) return false;
		if (g.entries[candidate].isDir)
		{
			folder = g.entries[candidate].path;
			entry = candidate;
			return !folder.empty();
		}
		// 压在文件行上：落到当前目录（资源管理器同样这么做），不再当成无效落点。
	}

	if (pt.y < list.top + HeaderH()) return false;
	if (g.path.empty()) return false;
	folder = g.path;
	return true;
}

bool CanDrop(const std::vector<std::wstring>& paths, const std::wstring& folder)
{
	if (paths.empty() || folder.empty() || !IsDirectory(folder)) return false;
	std::wstring target = TrimPath(folder);
	bool hasWork = false;
	for (const std::wstring& raw : paths)
	{
		std::wstring source = TrimPath(raw);
		if (source.empty() || !PathExists(source)) return false;
		if (SamePath(ParentOf(source), target)) continue;
		if (IsDirectory(source) && (SamePath(source, target) || IsWithin(target, source)))
			return false;
		hasWork = true;
	}
	return hasWork;
}

// 两个路径是不是同一个卷。资源管理器的规矩：同卷默认移动，跨卷默认复制。
bool SameVolume(const std::wstring& a, const std::wstring& b)
{
	if (a.empty() || b.empty()) return true;
	auto root = [](const std::wstring& path)
	{
		wchar_t buffer[MAX_PATH * 2] = {};
		if (GetVolumePathNameW(ApiPath(path).c_str(), buffer,
			(DWORD)(sizeof(buffer) / sizeof(buffer[0]))))
			return std::wstring(buffer);
		return std::wstring();
	};
	const std::wstring rootA = root(a);
	const std::wstring rootB = root(b);
	// 取不到卷根（UNC、虚拟目录）时不硬判跨卷，按同卷走移动。
	if (rootA.empty() || rootB.empty()) return true;
	return _wcsicmp(rootA.c_str(), rootB.c_str()) == 0;
}

// Ctrl 强制复制、Shift 强制移动；都不按时同卷移动、跨卷复制。
DWORD PreferredEffect(DWORD keyState, DWORD allowed, bool sameVolume)
{
	DWORD wanted;
	if (keyState & MK_CONTROL) wanted = DROPEFFECT_COPY;
	else if (keyState & MK_SHIFT) wanted = DROPEFFECT_MOVE;
	else wanted = sameVolume ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
	if (!(allowed & wanted)) wanted = allowed & (DROPEFFECT_COPY | DROPEFFECT_MOVE);
	return allowed & wanted;
}

// 只有网址没有文件（浏览器直接拖图片链接）：把 URL 取回来自己写文件。
std::wstring ReadUrl(IDataObject* data)
{
	if (!data) return std::wstring();
	{
		FORMATETC format{ (CLIPFORMAT)RegisterClipboardFormatW(L"UniformResourceLocatorW"), nullptr,
			DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
		STGMEDIUM medium{};
		if (SUCCEEDED(data->GetData(&format, &medium)))
		{
			std::wstring url;
			if (medium.tymed == TYMED_HGLOBAL && medium.hGlobal)
			{
				if (const wchar_t* text = (const wchar_t*)GlobalLock(medium.hGlobal))
				{
					url = text;
					GlobalUnlock(medium.hGlobal);
				}
			}
			ReleaseStgMedium(&medium);
			if (url.rfind(L"http", 0) == 0) return url;
		}
	}
	{
		// Firefox / Chrome 还会给 text/uri-list（一行 URL）。
		FORMATETC format{ (CLIPFORMAT)RegisterClipboardFormatW(L"text/uri-list"), nullptr,
			DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
		STGMEDIUM medium{};
		if (SUCCEEDED(data->GetData(&format, &medium)))
		{
			std::wstring url;
			if (medium.tymed == TYMED_HGLOBAL && medium.hGlobal)
			{
				if (const char* text = (const char*)GlobalLock(medium.hGlobal))
				{
					std::string line(text);
					size_t end = line.find_first_of("\r\n");
					if (end != std::string::npos) line.resize(end);
					int wide = MultiByteToWideChar(CP_UTF8, 0, line.c_str(), (int)line.size(), nullptr, 0);
					if (wide > 0)
					{
						url.resize(wide);
						MultiByteToWideChar(CP_UTF8, 0, line.c_str(), (int)line.size(), &url[0], wide);
					}
					GlobalUnlock(medium.hGlobal);
				}
			}
			ReleaseStgMedium(&medium);
			if (url.rfind(L"http", 0) == 0) return url;
		}
	}
	return std::wstring();
}

struct DropDownload
{
	std::wstring folder;
	std::wstring path;
	bool ok = false;
};

std::wstring NameFromUrl(std::wstring url)
{
	size_t cut = url.find_first_of(L"?#");
	if (cut != std::wstring::npos) url.resize(cut);
	size_t slash = url.find_last_of(L'/');
	std::wstring name = slash == std::wstring::npos ? url : url.substr(slash + 1);
	if (name.empty()) name = L"PasteImage";
	for (wchar_t& ch : name)
	{
		if (ch < 32 || wcschr(L"\\/:*?\"<>|", ch)) ch = L'_';
	}
	if (name.size() > 120) name.resize(120);
	return name;
}

std::wstring UniquePath(const std::wstring& folder, const std::wstring& name)
{
	std::wstring path = JoinPath(folder, name);
	if (!PathExists(path)) return path;
	std::wstring stem = name;
	std::wstring extension;
	size_t dot = name.find_last_of(L'.');
	if (dot != std::wstring::npos && dot > 0)
	{
		stem = name.substr(0, dot);
		extension = name.substr(dot);
	}
	for (int index = 1; index < 1000; ++index)
	{
		wchar_t suffix[32];
		swprintf_s(suffix, L" (%d)", index);
		path = JoinPath(folder, stem + suffix + extension);
		if (!PathExists(path)) return path;
	}
	return JoinPath(folder, name);
}

bool StartUrlDownload(const std::wstring& url, const std::wstring& folder)
{
	if (url.empty() || folder.empty()) return false;
	DropDownload* job = new DropDownload();
	job->folder = folder;
	job->path = UniquePath(folder, NameFromUrl(url));
	HWND hwnd = g.hwnd;
	SetStatus(L"正在下载拖入的图片…");
	std::thread([job, url, hwnd]()
	{
		HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
		job->ok = SUCCEEDED(URLDownloadToFileW(nullptr, url.c_str(), job->path.c_str(), 0, nullptr)) &&
			PathExists(job->path);
		if (SUCCEEDED(hr)) CoUninitialize();
		if (hwnd && IsWindow(hwnd)) PostMessageW(hwnd, kMsgDropDownload, 0, (LPARAM)job);
		else delete job;
	}).detach();
	return true;
}

// 目标目录里现在有多少条目：落盘成败以它为准，不信 HRESULT。
int CountEntries(const std::wstring& folder)
{
	if (folder.empty()) return -1;
	WIN32_FIND_DATAW entry{};
	HANDLE find = FindFirstFileW(JoinPath(folder, L"*").c_str(), &entry);
	if (find == INVALID_HANDLE_VALUE) return -1;
	int count = 0;
	do
	{
		if (wcscmp(entry.cFileName, L".") == 0 || wcscmp(entry.cFileName, L"..") == 0) continue;
		++count;
	} while (FindNextFileW(find, &entry));
	FindClose(find);
	return count;
}

// 自己按 FILEGROUPDESCRIPTORW 的名字 + FILECONTENTS 的内容落盘：
// 名字表 TYMED_HGLOBAL，内容按 lindex 逐条问，先 TYMED_ISTREAM 再 TYMED_HGLOBAL。
// 出处：chromium/ui/base/dragdrop/os_exchange_data_provider_win.cc:756-782
//   SetFileContents()：先 FileDescriptorW，再 FileContents（lindex = 条目序号）。
bool ExtractVirtualFiles(IDataObject* data, const std::wstring& folder, std::vector<std::wstring>& created)
{
	created.clear();
	if (!data || folder.empty()) return false;

	FORMATETC descriptorFormat{ (CLIPFORMAT)RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW), nullptr,
		DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
	STGMEDIUM descriptor{};
	if (FAILED(data->GetData(&descriptorFormat, &descriptor))) return false;
	if (descriptor.tymed != TYMED_HGLOBAL || !descriptor.hGlobal)
	{
		ReleaseStgMedium(&descriptor);
		return false;
	}
	const BYTE* raw = (const BYTE*)GlobalLock(descriptor.hGlobal);
	const SIZE_T total = GlobalSize(descriptor.hGlobal);
	if (!raw || total < sizeof(UINT))
	{
		if (raw) GlobalUnlock(descriptor.hGlobal);
		ReleaseStgMedium(&descriptor);
		return false;
	}
	const UINT count = *(const UINT*)raw;
	if (count == 0 || count > 1024 || sizeof(UINT) + count * sizeof(FILEDESCRIPTORW) > total)
	{
		GlobalUnlock(descriptor.hGlobal);
		ReleaseStgMedium(&descriptor);
		return false;
	}

	bool anyWritten = false;
	for (UINT index = 0; index < count; ++index)
	{
		const FILEDESCRIPTORW* item =
			(const FILEDESCRIPTORW*)(raw + sizeof(UINT) + index * sizeof(FILEDESCRIPTORW));
		std::wstring name = item->cFileName;
		if (name.empty()) continue;
		for (wchar_t& ch : name)
		{
			if (ch < 32 || wcschr(L"\\/:*?\"<>|", ch)) ch = L'_';
		}
		const std::wstring target = UniquePath(folder, name);

		if ((item->dwFlags & FD_ATTRIBUTES) && (item->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
		{
			if (CreateDirectoryW(target.c_str(), nullptr))
			{
				created.push_back(target);
				anyWritten = true;
			}
			continue;
		}

		FORMATETC contents{ (CLIPFORMAT)RegisterClipboardFormatW(CFSTR_FILECONTENTS), nullptr,
			DVASPECT_CONTENT, (LONG)index, TYMED_ISTREAM };
		STGMEDIUM medium{};
		bool haveData = SUCCEEDED(data->GetData(&contents, &medium));
		if (!haveData)
		{
			contents.tymed = TYMED_HGLOBAL;
			haveData = SUCCEEDED(data->GetData(&contents, &medium));
		}
		if (!haveData) continue;

		HANDLE file = CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr,
			CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file == INVALID_HANDLE_VALUE)
		{
			ReleaseStgMedium(&medium);
			continue;
		}

		bool ok = false;
		if (medium.tymed == TYMED_ISTREAM && medium.pstm)
		{
			ok = true;
			std::vector<BYTE> chunk(64 * 1024);
			for (;;)
			{
				ULONG read = 0;
				const HRESULT hr = medium.pstm->Read(chunk.data(), (ULONG)chunk.size(), &read);
				if (read > 0)
				{
					DWORD written = 0;
					if (!WriteFile(file, chunk.data(), read, &written, nullptr) || written != read)
					{
						ok = false;
						break;
					}
				}
				if (hr != S_OK || read == 0) break;
			}
		}
		else if (medium.tymed == TYMED_HGLOBAL && medium.hGlobal)
		{
			if (const BYTE* bytes = (const BYTE*)GlobalLock(medium.hGlobal))
			{
				ULONGLONG declared = ((ULONGLONG)item->nFileSizeHigh << 32) | item->nFileSizeLow;
				SIZE_T size = GlobalSize(medium.hGlobal);
				if (declared > 0 && declared < size) size = (SIZE_T)declared;
				DWORD written = 0;
				ok = WriteFile(file, bytes, (DWORD)size, &written, nullptr) != FALSE && written == size;
				GlobalUnlock(medium.hGlobal);
			}
		}

		CloseHandle(file);
		ReleaseStgMedium(&medium);
		if (ok)
		{
			created.push_back(target);
			anyWritten = true;
		}
		else
		{
			DeleteFileW(target.c_str());
		}
	}

	GlobalUnlock(descriptor.hGlobal);
	ReleaseStgMedium(&descriptor);
	return anyWritten;
}

// 拖放落盘必须在 Drop 里**同步**做完，不能交给后台任务：
// 7-Zip 的临时解压目录在 DoDragDrop() 返回之后立刻删除，源码里写得很明白——
// CPP/7zip/UI/FileManager/PanelDrag.cpp:1663-1665
//   "Also another program can return from DoDragDrop() before files using.
//    But we delete temp folder after DoDragDrop(), and another program can't open
//    input files in that case."
// 我们此前的 DropPathsIntoFolder() 只是把活派给后台线程就返回（file_ops.cpp:699-702），
// 于是 7-Zip 收到 Drop 的返回值就拆了临时目录，后台线程再去搬已经没东西可搬。
// fromOut / toOut 只在真的排进壳操作时追加，两边一一对应，给撤销记录用。
bool CopyPathsNow(const std::vector<std::wstring>& paths, const std::wstring& folder, bool move,
	std::vector<std::wstring>* fromOut = nullptr, std::vector<std::wstring>* toOut = nullptr)
{
	if (paths.empty() || folder.empty()) return false;
	IFileOperation* op = nullptr;
	if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op))) || !op)
		return false;
	op->SetOwnerWindow(g.hwnd);
	op->SetOperationFlags(FOF_NOCONFIRMATION | FOF_NOCONFIRMMKDIR | FOF_NOERRORUI | FOF_SILENT);

	bool queued = true;
	IShellItem* destination = nullptr;
	if (FAILED(SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(&destination))) ||
		!destination)
	{
		op->Release();
		return false;
	}
	for (const std::wstring& raw : paths)
	{
		const std::wstring source = TrimPath(raw);
		if (source.empty() || !PathExists(source))
		{
			queued = false;
			continue;
		}
		IShellItem* item = nullptr;
		if (FAILED(SHCreateItemFromParsingName(source.c_str(), nullptr, IID_PPV_ARGS(&item))) || !item)
		{
			queued = false;
			continue;
		}
		// 蒙版：复制到同名项时换个名字，绝不覆盖；移动保持"冲突就失败"。
		const std::wstring leaf = LeafLabel(source);
		std::wstring newName;
		if (!move && PathExists(JoinPath(folder, leaf)))
			newName = LeafLabel(UniquePath(folder, leaf));
		HRESULT hr = move
			? op->MoveItem(item, destination, newName.empty() ? nullptr : newName.c_str(), nullptr)
			: op->CopyItem(item, destination, newName.empty() ? nullptr : newName.c_str(), nullptr);
		if (FAILED(hr)) queued = false;
		else
		{
			if (fromOut) fromOut->push_back(source);
			if (toOut) toOut->push_back(JoinPath(folder, newName.empty() ? leaf : LeafLabel(newName)));
		}
		item->Release();
	}
	destination->Release();

	BOOL aborted = TRUE;
	HRESULT hr = queued ? op->PerformOperations() : E_FAIL;
	if (SUCCEEDED(hr)) op->GetAnyOperationsAborted(&aborted);
	op->Release();
	return SUCCEEDED(hr) && !aborted;
}

// 把整份拖放交给壳的复制引擎：SHCreateShellItemArrayFromDataObject() 用数据对象里的
// Shell IDList Array 在**本进程**重新绑定条目（压缩包条目就绑到压缩包自己的命名空间），
// 再由 IFileOperation::CopyItems() 复制到目标目录。
// 这条路不碰 CFSTR_FILECONTENTS，所以不依赖源进程在拖放里愿不愿意渲染内容。
// 出处：Explorer++ ApplicationDropper.cpp:116-133（SHCreateShellItemArrayFromDataObject
// + GetCount 之后逐项取名字），IFileOperation::CopyItems 见 sdk-api
// shobjidl_core/nf-shobjidl_core-ifileoperation-copyitems.md。
bool DropShellItems(IDataObject* data, const std::wstring& folder)
{
	if (!data || folder.empty()) return false;
	IShellItemArray* items = nullptr;
	if (FAILED(SHCreateShellItemArrayFromDataObject(data, IID_PPV_ARGS(&items))) || !items)
		return false;

	DWORD count = 0;
	items->GetCount(&count);
	if (count == 0)
	{
		items->Release();
		return false;
	}

	bool ok = false;
	IShellItem* destination = nullptr;
	if (SUCCEEDED(SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(&destination))) &&
		destination)
	{
		IFileOperation* op = nullptr;
		if (SUCCEEDED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL,
			IID_PPV_ARGS(&op))) && op)
		{
			// 不弹任何壳的确认框：拖放本身就是用户的确认。
			op->SetOperationFlags(FOF_NOCONFIRMATION | FOF_NOCONFIRMMKDIR | FOF_SILENT | FOF_NOERRORUI);
			if (SUCCEEDED(op->CopyItems(items, destination)))
			{
				BOOL aborted = TRUE;
				ok = SUCCEEDED(op->PerformOperations()) &&
					SUCCEEDED(op->GetAnyOperationsAborted(&aborted)) && !aborted;
			}
			op->Release();
		}
		destination->Release();
	}
	items->Release();
	return ok;
}

class FileDropTarget : public IDropTarget


{
public:
	FileDropTarget()
	{
		if (FAILED(CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER,
			IID_PPV_ARGS(&helper_))))
			helper_ = nullptr;
	}

	~FileDropTarget()
	{
		if (data_) data_->Release();
		if (helper_) helper_->Release();
	}

	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override
	{
		if (!object) return E_POINTER;
		if (riid == IID_IUnknown || riid == IID_IDropTarget)
		{
			*object = static_cast<IDropTarget*>(this);
			AddRef();
			return S_OK;
		}
		*object = nullptr;
		return E_NOINTERFACE;
	}

	ULONG STDMETHODCALLTYPE AddRef() override
	{
		return (ULONG)InterlockedIncrement(&refs_);
	}

	ULONG STDMETHODCALLTYPE Release() override
	{
		LONG refs = InterlockedDecrement(&refs_);
		if (refs == 0) delete this;
		return (ULONG)refs;
	}

	HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD keyState, POINTL pt, DWORD* effect) override
	{
		if (!effect) return E_POINTER;
		if (data_)
		{
			data_->Release();
			data_ = nullptr;
		}
		paths_.clear();
		hasFiles_ = false;
		virtual_ = false;
		folder_.clear();
		entry_ = -1;
		tab_ = -1;
		allowed_ = *effect;

		if (data)
		{
			data_ = data;
			data_->AddRef();
			// 虚拟来源可能根本没有 CF_HDROP（或只有临时解压目录），照样接受。
			ReadPaths(data, paths_);
			// 压缩包内条目的解析名在盘上并不存在，不能当路径用，剔掉。
			paths_.erase(std::remove_if(paths_.begin(), paths_.end(),
				[](const std::wstring& path) { return !PathExists(TrimPath(path)); }), paths_.end());
			// 有描述表不等于"虚拟"：普通文件的拖放数据对象里 Shell 也会挂一份
			// FileGroupDescriptorW（给"拖成附件"用的）。以前只按它判，结果自己拖自己的文件
			// 被当成压缩包条目，EffectFor 直接返回 COPY——多选拖到目录就成了复制。
			// 真正的判据是"有没有盘上路径"：压缩包条目解析不出路径，才按虚拟处理。
			const bool descriptor = HasVirtualFiles(data_);
			virtual_ = descriptor && paths_.empty();
			hasFiles_ = !paths_.empty() || descriptor;
			if (!hasFiles_) url_ = ReadUrl(data_);
		}

		std::wstring folder;
		int entry = -1;
		int tab = -1;
		if (ResolveTarget(pt, folder, entry, tab) && TargetOk(folder))
		{
			folder_ = folder;
			entry_ = entry;
			tab_ = tab;
		}
		// 拖动过程中不判死。7-Zip 在松开按钮那一瞬看到上一次 effect == DROPEFFECT_NONE
		// 就直接 DRAGDROP_S_CANCEL，Drop 根本不会被调用（PanelDrag.cpp:1324-1331），
		// 界面上就是"拖进去什么都没发生"。落不落由 Drop 决定。
		DWORD wanted = EffectFor(keyState, folder_);
		SetDropItem(entry_);
		SetDropTab(tab_);
		POINT helperPoint{ pt.x, pt.y };
		if (helper_ && data) helper_->DragEnter(g.hwnd, data, &helperPoint, wanted);
		*effect = wanted;
		return S_OK;
	}

	HRESULT STDMETHODCALLTYPE DragOver(DWORD keyState, POINTL pt, DWORD* effect) override
	{
		if (!effect) return E_POINTER;

		std::wstring folder;
		int entry = -1;
		int tab = -1;
		if (ResolveTarget(pt, folder, entry, tab) && TargetOk(folder))
		{
			folder_ = folder;
			entry_ = entry;
			tab_ = tab;
		}
		else
		{
			folder_.clear();
			entry_ = -1;
			tab_ = -1;
		}
		DWORD wanted = EffectFor(keyState, folder_);
		SetDropItem(entry_);
		SetDropTab(tab_);
		POINT helperPoint{ pt.x, pt.y };
		if (helper_) helper_->DragOver(&helperPoint, wanted);
		*effect = wanted;
		return S_OK;
	}

	HRESULT STDMETHODCALLTYPE DragLeave() override
	{
		if (helper_) helper_->DragLeave();
		Clear();
		return S_OK;
	}

	HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD keyState, POINTL pt, DWORD* effect) override
	{
		if (!effect) return E_POINTER;
		IDataObject* source = data ? data : data_;

		std::wstring folder;
		int entry = -1;
		int tab = -1;
		if (!ResolveTarget(pt, folder, entry, tab) || !TargetOk(folder))
		{
			// 压在标题栏、滚动条、文件行这类"不是落点"的位置：落到当前目录，
			// 与资源管理器一致（它也是在文件行上把东西放进当前目录）。
			folder = IsDirectory(g.path) ? g.path : std::wstring();
			entry = -1;
			tab = -1;
		}
		DWORD wanted = (!folder.empty() && PayloadOk()) ? EffectFor(keyState, folder) : DROPEFFECT_NONE;

		POINT helperPoint{ pt.x, pt.y };
		if (helper_ && source) helper_->Drop(source, &helperPoint, wanted);

		if (!(wanted & (DROPEFFECT_COPY | DROPEFFECT_MOVE)))
		{
			*effect = DROPEFFECT_NONE;
			SetStatus(L"拖放无效：请放到文件夹、侧栏标签或空白处", true);
			Clear();
			return S_OK;
		}


		// 路径优先：不管来源是不是"虚拟文件"，落盘这一刻都重新问一次 CF_HDROP / 命名空间路径。
		// 出处：7-Zip 的接收端也只认路径——LoadNames_From_DataObject() 走
		// NShell::DataObject_GetData_HDROP_or_IDLIST_Names()（PanelDrag.cpp:2383-2387，
		// CPP/Windows/Shell.cpp:350-363），拿不到就当场算拒收。
		// 而 7-Zip 的发送端同时准备两份 CF_HDROP（PanelDrag.cpp:459-473）：
		//   m_hGlobal_HDROP_Pre   —— 只给临时解压目录（目录稍后才填满）
		//   m_hGlobal_HDROP_Final —— 给临时目录里的各个条目本身
		// 所以 Drop 里必须重读，才能拿到真正选中的文件。
		std::vector<std::wstring> fresh;
		std::vector<std::wstring> reread;
		if (source && ReadPaths(source, reread)) fresh.swap(reread);
		if (fresh.empty()) fresh = paths_;

		// 源端（7-Zip FileManager）是在拖动过程中把条目解压进临时目录的，解压没完就落盘
		// 会拿不到文件；它把临时目录留到 DoDragDrop 返回之后才删（PanelDrag.cpp:1663-1665），
		// 所以这里短等一下，最多 3 秒，并把最终只有存在的路径留下。
		for (int waited = 0; waited < 3000; waited += 50)
		{
			bool ready = true;
			for (const std::wstring& path : fresh)
			{
				if (PathExists(TrimPath(path))) continue;
				ready = false;
				break;
			}
			if (ready) break;
			if (waited == 0) SetStatus(L"正在接收拖入的文件…");
			Sleep(50);
		}
		fresh.erase(std::remove_if(fresh.begin(), fresh.end(),
			[](const std::wstring& path) { return !PathExists(TrimPath(path)); }), fresh.end());

		// 三条落盘路依次试：真实路径 → 自己按 FILEGROUPDESCRIPTORW / FILECONTENTS 写 →
		// 交给目标目录的 Shell 拖放目标。判成功**以磁盘上真的多出条目为准**，不看 HRESULT：
		// 跨进程拖放里 GetData 与壳的 DragEnter 都可能返回 S_OK，却一个字节都没落下。
		bool ok = false;
		int added = 0;
		// 成功判据是"目录里真的多出条目"，条数顺手记下，给状态栏用。
		auto countNew = [&](int before)
		{
			const int after = CountEntries(folder);
			if (after <= before) return false;
			added = after - before;
			return true;
		};
		if (!fresh.empty())
		{
			const bool move = (wanted & DROPEFFECT_MOVE) != 0;
			const int before = CountEntries(folder);
			std::vector<std::wstring> landedFrom;
			std::vector<std::wstring> landedTo;
			ok = CopyPathsNow(fresh, folder, move, &landedFrom, &landedTo) && countNew(before);
			if (ok)
			{
				// 这次的拖放已经由我们自己搬完，window_input 不用再补一次重扫。
				g.dropHandled = true;
				// 记一条整批记录：撤销一次整组回来，重做一次整组过去（与拖放移动的后台作业同一种）。
				std::vector<std::wstring> from;
				std::vector<std::wstring> to;
				for (size_t i = 0; i < landedTo.size() && i < landedFrom.size(); ++i)
				{
					if (!PathExists(landedTo[i])) continue;   // 只记真的落在盘上的
					from.push_back(landedFrom[i]);
					to.push_back(landedTo[i]);
				}
				if (!from.empty()) RecordDropHistory(move, from, to);
			}
		}
		if (!ok && !url_.empty()) ok = StartUrlDownload(url_, folder);
		if (!ok && virtual_ && source)
		{
			const int before = CountEntries(folder);
			std::vector<std::wstring> created;
			// 首选：把 Shell IDList Array 交给壳自己的复制引擎（不读 FILECONTENTS，
			// 压缩包条目由本进程的压缩包命名空间处理器解出来）。
			if (DropShellItems(source, folder) && countNew(before)) ok = true;
			else if (ExtractVirtualFiles(source, folder, created) && countNew(before)) ok = true;
			else if (DropViaShell(source, folder) && countNew(before)) ok = true;
		}
		if (!ok) SetStatus(L"拖入失败：来源既没有可用路径，也没交出文件内容", true);
		else if (added > 0)
			SetStatus(((wanted & DROPEFFECT_MOVE) ? L"已移动 " : L"已复制 ") +
				std::to_wstring(added) + L" 项到该文件夹");
		else SetStatus(L"已放入该文件夹");
		*effect = ok ? wanted : DROPEFFECT_NONE;
		Clear();
		// 落进当前目录时立刻重扫，并把这次新出现的条目选中：资源管理器也是这样，
		// 拖完一眼就能看出落进去了（走 worker_scan 的 pasteSelect 机制，不按名字猜）。
		if (ok && _wcsicmp(TrimPath(folder).c_str(), TrimPath(g.path).c_str()) == 0)
		{
			g.pasteSelectArmed = true;
			g.pasteSelectPaths.clear();
			Refresh(false, true, true);
		}
		else if (ok && (wanted & DROPEFFECT_MOVE))
		{
			// 移走的是当前目录里的条目（拖进子目录或侧栏标签）：源列表也得立刻重扫，
			// 不能等 ReadDirectoryChangesW 那一路。
			Refresh(false, true, true);
		}
		return S_OK;
	}

private:
	// 这份拖放里到底有没有能落的东西：真实路径、虚拟文件描述表、或者一个网址。
	bool PayloadOk() const { return hasFiles_ || !url_.empty(); }

	// 拖动中回答"我要这份数据"，不回答"这个点能不能放"——后者由 Drop 判。
	// folder 为空时按当前目录算，保证光标效果和 Drop 的落点一致。
	DWORD EffectFor(DWORD keyState, const std::wstring& folder) const
	{
		if (!PayloadOk()) return DROPEFFECT_NONE;
		// 只有压缩包条目这类拿不到路径的来源才一律复制。
		if (virtual_ || paths_.empty()) return DROPEFFECT_COPY;
		const std::wstring target = folder.empty() ? g.path : folder;
		return PreferredEffect(keyState, allowed_, SameVolume(paths_.front(), target));
	}

	// 虚拟来源没有可信的路径清单，能不能落只看目标目录合不合法；
	// 真实来源沿用原来的规则（存在、不在同一目录、不把目录拖进自己里面）。
	bool TargetOk(const std::wstring& folder) const
	{
		if (folder.empty() || !IsDirectory(folder)) return false;
		if (paths_.empty()) return virtual_ || !url_.empty();
		return CanDrop(paths_, folder);
	}


	void SetDropItem(int entry)
	{
		if (g.dropItem == entry) return;
		g.dropItem = entry;
		if (g.hwnd) InvalidateAll();
	}

	void SetDropTab(int tab)
	{
		if (g.dropTab == tab) return;
		g.dropTab = tab;
		if (g.hwnd) InvalidateAll();
	}

	void Clear()
	{
		if (data_)
		{
			data_->Release();
			data_ = nullptr;
		}
		paths_.clear();
		url_.clear();
		hasFiles_ = false;
		virtual_ = false;
		folder_.clear();
		entry_ = -1;
		tab_ = -1;
		allowed_ = DROPEFFECT_NONE;
		SetDropItem(-1);
		SetDropTab(-1);
	}

	LONG refs_ = 1;
	IDataObject* data_ = nullptr;
	IDropTargetHelper* helper_ = nullptr;
	std::vector<std::wstring> paths_;
	std::wstring url_;
	bool hasFiles_ = false;
	bool virtual_ = false;   // 来源是虚拟文件（压缩包条目等），必须由 Shell 解包落地
	std::wstring folder_;
	int entry_ = -1;
	int tab_ = -1;
	DWORD allowed_ = DROPEFFECT_NONE;
};
} // namespace

void HandleDropDownloadMessage(LPARAM lParam)
{
	DropDownload* job = (DropDownload*)lParam;
	if (!job) return;
	if (job->ok)
	{
		SetStatus(L"已下载：" + LeafLabel(job->path));
		if (_wcsicmp(TrimPath(job->folder).c_str(), TrimPath(g.path).c_str()) == 0)
		{
			g.pasteSelectArmed = true;
			g.pasteSelectPaths.clear();
			g.pasteSelectPaths.push_back(job->path);
			Refresh(false, true, true);
		}
	}
	else
	{
		SetStatus(L"下载拖入的图片失败", true);
	}
	delete job;
	if (g.hwnd) InvalidateAll();
}

bool StartFileDropTarget(HWND hwnd)
{
	if (!hwnd) return false;
	FileDropTarget* target = new (std::nothrow) FileDropTarget();
	if (!target) return false;
	HRESULT hr = RegisterDragDrop(hwnd, target);
	target->Release();
	return SUCCEEDED(hr);
}

void StopFileDropTarget(HWND hwnd)
{
	if (hwnd) RevokeDragDrop(hwnd);
}
