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

#include <algorithm>
#include <cwchar>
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
// 判据：数据对象是否提供 CFSTR_FILEDESCRIPTOR（虚拟文件描述表）。
bool HasVirtualFiles(IDataObject* data)
{
	if (!data) return false;
	FORMATETC format{ (CLIPFORMAT)RegisterClipboardFormatW(CFSTR_FILEDESCRIPTOR), nullptr,
		DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
	return data->QueryGetData(&format) == S_OK;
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
		if (!g.entries[candidate].isDir) return false;
		folder = g.entries[candidate].path;
		entry = candidate;
		return !folder.empty();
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

DWORD PreferredEffect(DWORD keyState, DWORD allowed)
{
	DWORD wanted = (keyState & MK_CONTROL) ? DROPEFFECT_COPY : DROPEFFECT_MOVE;
	if (!(allowed & wanted)) wanted = allowed & (DROPEFFECT_COPY | DROPEFFECT_MOVE);
	return allowed & wanted;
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
			virtual_ = HasVirtualFiles(data_);
			// 虚拟来源可能根本没有 CF_HDROP（或只有临时解压目录），照样接受。
			hasFiles_ = ReadPaths(data, paths_) || virtual_;
		}

		DWORD wanted = DROPEFFECT_NONE;
		if (hasFiles_)
		{
			std::wstring folder;
			int entry = -1;
			int tab = -1;
			if (ResolveTarget(pt, folder, entry, tab) && TargetOk(folder))
			{
				folder_ = folder;
				entry_ = entry;
				tab_ = tab;
				wanted = WantEffect(keyState);
			}
		}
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

		DWORD wanted = DROPEFFECT_NONE;
		if (hasFiles_)
		{
			std::wstring folder;
			int entry = -1;
			int tab = -1;
			if (ResolveTarget(pt, folder, entry, tab) && TargetOk(folder))
			{
				folder_ = folder;
				entry_ = entry;
				tab_ = tab;
				wanted = WantEffect(keyState);
			}
			else
			{
				folder_.clear();
				entry_ = -1;
				tab_ = -1;
			}
		}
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

		DWORD wanted = DROPEFFECT_NONE;
		std::wstring folder;
		int entry = -1;
		int tab = -1;
		if (source && hasFiles_ && ResolveTarget(pt, folder, entry, tab) && TargetOk(folder))
			wanted = WantEffect(keyState);

		POINT helperPoint{ pt.x, pt.y };
		if (helper_ && source) helper_->Drop(source, &helperPoint, wanted);

		if (!(wanted & (DROPEFFECT_COPY | DROPEFFECT_MOVE)))
		{
			*effect = DROPEFFECT_NONE;
			Clear();
			return S_OK;
		}

		// 落盘这一刻必须**重新问一次** CF_HDROP，不能复用 DragEnter 时缓存的清单。
		// 出处：7-Zip 自己的数据对象同时准备了两份 CF_HDROP（CPP/7zip/UI/FileManager/
		// PanelDrag.cpp:459-473）：
		//   m_hGlobal_HDROP_Pre   —— 只给"临时解压目录"（目录稍后才被填满）
		//   m_hGlobal_HDROP_Final —— 给临时目录里将要出现的各个条目本身
		// 切换点在 IDropSource::QueryContinueDrag，也就是"拖动进行中"之后。
		// 我们在 DragEnter 里拿到的是 Pre 那份（所以才把 7zE82F49152 这个临时目录搬了进去），
		// 在 Drop 里重读就能拿到 Final 那份，也就是你真正选中的文件。
		std::vector<std::wstring> fresh;
		std::vector<std::wstring> reread;
		if (!virtual_ && source && ReadPaths(source, reread)) fresh.swap(reread);
		else fresh = paths_;
		if (fresh.empty()) fresh = paths_;

		// 源端（7-Zip FileManager）是在拖动过程中把条目解压进临时目录的，
		// 解压没完就落盘会拿不到文件；它会把临时目录一直留到 DoDragDrop 返回之后才删
		// （PanelDrag.cpp:1663-1665），所以这里短等一下，最多 3 秒。
		if (!virtual_)
		{
			for (int waited = 0; waited < 3000; waited += 50)
			{
				bool ready = !fresh.empty();
				for (const std::wstring& path : fresh)
				{
					if (PathExists(TrimPath(path))) continue;
					ready = false;
					break;
				}
				if (ready) break;
				Sleep(50);
			}
		}

		bool ok = virtual_ ? DropViaShell(source, folder)
			: DropPathsIntoFolder(fresh, folder, (wanted & DROPEFFECT_MOVE) != 0);
		*effect = ok ? wanted : DROPEFFECT_NONE;
		Clear();
		return S_OK;
	}

private:
	// 虚拟来源没有可信的路径清单，能不能落只看目标目录合不合法；
	// 真实来源沿用原来的规则（存在、不在同一目录、不把目录拖进自己里面）。
	bool TargetOk(const std::wstring& folder) const
	{
		if (folder.empty() || !IsDirectory(folder)) return false;
		if (paths_.empty()) return virtual_;
		return CanDrop(paths_, folder);
	}

	// 压缩包解包落地只能算"复制"：源里的条目并不是磁盘上可移动的文件。
	DWORD WantEffect(DWORD keyState) const
	{
		if (!virtual_) return PreferredEffect(keyState, allowed_);
		if (allowed_ & DROPEFFECT_COPY) return DROPEFFECT_COPY;
		return DROPEFFECT_COPY;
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
	bool hasFiles_ = false;
	bool virtual_ = false;   // 来源是虚拟文件（压缩包条目等），必须由 Shell 解包落地
	std::wstring folder_;
	int entry_ = -1;
	int tab_ = -1;
	DWORD allowed_ = DROPEFFECT_NONE;
};
} // namespace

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
