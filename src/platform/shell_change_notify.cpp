#include "platform/platform.h"
#include "filesystem/filesystem.h"

#include <shlobj.h>

#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

static ULONG gShellWatch = 0;

namespace
{
HWND gDirWatchWindow = nullptr;
UINT gDirWatchMessage = 0;
HANDLE gDirWake = nullptr;
std::thread gDirThread;
std::mutex gDirMutex;
std::condition_variable gDirCv;
std::wstring gDirRequested;
std::wstring gDirActive;
bool gDirStop = false;

bool StartDirectoryRead(HANDLE directory, HANDLE change, OVERLAPPED& overlapped,
	std::vector<BYTE>& buffer)
{
	ResetEvent(change);
	// 监视子树：子文件夹里的增删也要通知，否则父目录里该文件夹的缩略图不会更新。
	BOOL ok = ReadDirectoryChangesW(directory, buffer.data(), (DWORD)buffer.size(), TRUE,
		FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
		FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE,
		nullptr, &overlapped, nullptr);
	return ok != FALSE || GetLastError() == ERROR_IO_PENDING;
}

// 子目录变化的路径由监视线程收集，UI 线程取走后只作废对应文件夹缩略图。
std::mutex gChildMutex;
std::vector<std::wstring> gChildPaths;
bool gChildPosted = false;

void AddChildPath(const std::wstring& path)
{
	std::lock_guard<std::mutex> lock(gChildMutex);
	for (const std::wstring& existing : gChildPaths)
	{
		if (_wcsicmp(existing.c_str(), path.c_str()) == 0) return;
	}
	if (gChildPaths.size() >= 256) gChildPaths.clear();
	gChildPaths.push_back(path);
}

std::vector<std::wstring> SwapChildPaths()
{
	std::lock_guard<std::mutex> lock(gChildMutex);
	std::vector<std::wstring> result;
	result.swap(gChildPaths);
	gChildPosted = false;
	return result;
}

void DirectoryWatchLoop()
{
	for (;;)
	{
		std::wstring path;
		{
			std::unique_lock<std::mutex> lock(gDirMutex);
			gDirCv.wait(lock, [] { return gDirStop || !gDirRequested.empty(); });
			if (gDirStop) break;
			path = gDirRequested;
			gDirRequested.clear();
			gDirActive = path;
			ResetEvent(gDirWake);
		}
		if (path.empty()) continue;

		HANDLE directory = CreateFileW(ApiPath(path).c_str(), FILE_LIST_DIRECTORY,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
			OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
		if (directory == INVALID_HANDLE_VALUE)
		{
			std::lock_guard<std::mutex> lock(gDirMutex);
			if (_wcsicmp(gDirActive.c_str(), path.c_str()) == 0) gDirActive.clear();
			continue;
		}

		HANDLE change = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		OVERLAPPED overlapped = {};
		std::vector<BYTE> buffer(64 * 1024);
		if (!change)
		{
			CloseHandle(directory);
			std::lock_guard<std::mutex> lock(gDirMutex);
			if (_wcsicmp(gDirActive.c_str(), path.c_str()) == 0) gDirActive.clear();
			continue;
		}
		overlapped.hEvent = change;

		bool reading = StartDirectoryRead(directory, change, overlapped, buffer);
		while (reading)
		{
			HANDLE waits[2] = { change, gDirWake };
			DWORD result = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
			if (result == WAIT_OBJECT_0 + 1)
			{
				CancelIoEx(directory, &overlapped);
				break;
			}
			if (result != WAIT_OBJECT_0) break;

			DWORD bytes = 0;
			if (!GetOverlappedResult(directory, &overlapped, &bytes, FALSE)) break;
			// bytes==0 表示变更日志溢出、事件已丢，必须让 UI 做一次全量重扫。
			if (bytes == 0)
			{
				if (gDirWatchWindow && gDirWatchMessage)
					PostMessageW(gDirWatchWindow, gDirWatchMessage, 1, 0);
			}
			else
			{
				// 解析变更名：顶层子项的变化只需作废该文件夹缩略图，不必重扫列表。
				bool direct = false;
				BYTE* base = buffer.data();
				DWORD offset = 0;
				while (offset + sizeof(FILE_NOTIFY_INFORMATION) <= bytes)
				{
					FILE_NOTIFY_INFORMATION* info = (FILE_NOTIFY_INFORMATION*)(base + offset);
					if (info->FileNameLength)
					{
						std::wstring name(info->FileName, info->FileNameLength / sizeof(wchar_t));
						size_t slash = name.find(L'\\');
						if (slash == std::wstring::npos)
							direct = true;
						else
							AddChildPath(path + L"\\" + name.substr(0, slash));
					}
					if (!info->NextEntryOffset) break;
					offset += info->NextEntryOffset;
				}

				bool postChild = false;
				{
					std::lock_guard<std::mutex> lock(gChildMutex);
					if (!gChildPosted && !gChildPaths.empty())
					{
						gChildPosted = true;
						postChild = true;
					}
				}
				if (gDirWatchWindow && gDirWatchMessage)
				{
					if (postChild) PostMessageW(gDirWatchWindow, gDirWatchMessage, 2, 0);
					if (direct) PostMessageW(gDirWatchWindow, gDirWatchMessage, 0, 0);
				}
			}
			reading = StartDirectoryRead(directory, change, overlapped, buffer);
		}

		CancelIoEx(directory, &overlapped);
		CloseHandle(change);
		CloseHandle(directory);
		{
			std::lock_guard<std::mutex> lock(gDirMutex);
			if (_wcsicmp(gDirActive.c_str(), path.c_str()) == 0) gDirActive.clear();
		}
	}
}
}

std::vector<std::wstring> TakeChangedChildPaths()
{
	return SwapChildPaths();
}

bool StartShellChangeWatch(HWND hwnd, UINT message)
{
	if (!hwnd) return false;
	StopShellChangeWatch();

	PIDLIST_ABSOLUTE desktop = nullptr;
	if (FAILED(SHGetSpecialFolderLocation(nullptr, CSIDL_DESKTOP, &desktop)) || !desktop)
		return false;

	SHChangeNotifyEntry entry{ desktop, TRUE };
	gShellWatch = SHChangeNotifyRegister(hwnd,
		SHCNRF_ShellLevel | SHCNRF_InterruptLevel | SHCNRF_NewDelivery,
		SHCNE_ASSOCCHANGED | SHCNE_UPDATEIMAGE, message, 1, &entry);

	CoTaskMemFree(desktop);
	return gShellWatch != 0;
}

void StopShellChangeWatch()
{
	if (!gShellWatch) return;
	SHChangeNotifyDeregister(gShellWatch);
	gShellWatch = 0;
}

bool HandleShellChangeNotify(WPARAM wParam, LPARAM lParam)
{
	PIDLIST_ABSOLUTE* items = nullptr;
	LONG event = 0;
	HANDLE lock = SHChangeNotification_Lock((HANDLE)wParam, (DWORD)lParam, &items, &event);
	if (!lock) return false;
	SHChangeNotification_Unlock(lock);

	return (event & (SHCNE_ASSOCCHANGED | SHCNE_UPDATEIMAGE)) != 0;
}

bool StartDirectoryWatch(HWND hwnd, UINT message)
{
	StopDirectoryWatch();
	if (!hwnd || !message) return false;

	gDirWatchWindow = hwnd;
	gDirWatchMessage = message;
	gDirWake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	if (!gDirWake)
	{
		gDirWatchWindow = nullptr;
		gDirWatchMessage = 0;
		return false;
	}
	{
		std::lock_guard<std::mutex> lock(gDirMutex);
		gDirStop = false;
		gDirRequested.clear();
		gDirActive.clear();
	}
	gDirThread = std::thread(DirectoryWatchLoop);
	return true;
}

void StopDirectoryWatch()
{
	if (gDirThread.joinable())
	{
		{
			std::lock_guard<std::mutex> lock(gDirMutex);
			gDirStop = true;
			gDirRequested.clear();
		}
		if (gDirWake) SetEvent(gDirWake);
		gDirCv.notify_all();
		gDirThread.join();
	}
	if (gDirWake)
	{
		CloseHandle(gDirWake);
		gDirWake = nullptr;
	}
	gDirWatchWindow = nullptr;
	gDirWatchMessage = 0;
}

void WatchDirectory(const std::wstring& path)
{
	if (path.empty() || !gDirWake) return;

	bool request = false;
	{
		std::lock_guard<std::mutex> lock(gDirMutex);
		if (!gDirStop &&
			_wcsicmp(gDirRequested.c_str(), path.c_str()) != 0 &&
			_wcsicmp(gDirActive.c_str(), path.c_str()) != 0)
		{
			gDirRequested = path;
			SetEvent(gDirWake);
			request = true;
		}
	}
	if (!request) return;
	gDirCv.notify_one();
}
