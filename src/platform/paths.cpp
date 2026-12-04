#include "platform/platform.h"
#include "core/model.h"

#include <shlobj.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

std::wstring ExeDirectory()
{
	wchar_t buffer[MAX_PATH * 4] = {};
	DWORD length = GetModuleFileNameW(nullptr, buffer, (DWORD)(sizeof(buffer) / sizeof(buffer[0])));
	if (!length) return L".";
	std::wstring full(buffer, length);
	size_t slash = full.find_last_of(L'\\');
	return slash == std::wstring::npos ? full : full.substr(0, slash);
}

// 六个常用位置：id 是菜单里传下来的 param，顺序一旦发布就别改（改了历史菜单/撤错位）。
// 出处（本地克隆）：E:\source\github.com\MicrosoftDocs\sdk-api\sdk-api-src\content\shlobj_core\
//   nf-shlobj_core-shgetknownfolderpath.md —— 用 FOLDERID_* 而不是拼 %USERPROFILE% 子目录，
//   桌面/文档/下载都可能被用户重定向到别的盘。flags 传 0：文件夹不存在就返回失败，
//   由调用方把这一项从菜单里去掉，不给一条点了没反应的项。
namespace
{
const KNOWNFOLDERID* KnownPlaceId(int id)
{
	switch (id)
	{
	case 0: return &FOLDERID_Desktop;
	case 1: return &FOLDERID_Documents;
	case 2: return &FOLDERID_Downloads;
	case 3: return &FOLDERID_Pictures;
	case 4: return &FOLDERID_Music;
	case 5: return &FOLDERID_Videos;
	default: return nullptr;
	}
}
}

int KnownPlaceCount() { return 6; }

std::wstring KnownPlaceLabel(int id)
{
	switch (id)
	{
	case 0: return L"桌面";
	case 1: return L"文档";
	case 2: return L"下载";
	case 3: return L"图片";
	case 4: return L"音乐";
	case 5: return L"视频";
	default: return std::wstring();
	}
}

std::wstring KnownPlacePath(int id)
{
	const KNOWNFOLDERID* folder = KnownPlaceId(id);
	if (!folder) return std::wstring();
	PWSTR raw = nullptr;
	if (FAILED(SHGetKnownFolderPath(*folder, 0, nullptr, &raw)) || !raw) return std::wstring();
	std::wstring path(raw);
	CoTaskMemFree(raw);
	return path;
}

std::wstring DataDirectory() { return ExeDirectory() + L"\\" + kAppDataDir; }
std::wstring ConfigPath() { return DataDirectory() + L"\\config.ini"; }
std::wstring SessionPath() { return DataDirectory() + L"\\session.ini"; }
std::wstring CacheDirectory() { return DataDirectory() + L"\\cache"; }

bool EnsureDataDirectories()
{
	std::wstring data = DataDirectory();
	CreateDirectoryW(data.c_str(), nullptr);
	CreateDirectoryW(CacheDirectory().c_str(), nullptr);
	return true;
}

// ---------------------------------------------------------------------------
//  File text helpers (UTF-16 with BOM, UTF-8 fallback)
// ---------------------------------------------------------------------------

bool ReadTextFile(const std::wstring& path, std::wstring& out)
{
	out.clear();
	HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
		nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) return false;

	LARGE_INTEGER size{};
	if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > 8 * 1024 * 1024)
	{
		CloseHandle(file);
		return false;
	}

	std::vector<char> bytes((size_t)size.QuadPart);
	// 一次 ReadFile 不保证读满；读失败更不能当成"空文件"返回 true——
	// 那样配置会被读成空串，随后被下一次保存覆盖掉。
	size_t have = 0;
	bool readOk = true;
	while (have < bytes.size())
	{
		DWORD got = 0;
		if (!ReadFile(file, bytes.data() + have, (DWORD)(bytes.size() - have), &got, nullptr) || got == 0)
		{
			readOk = false;
			break;
		}
		have += got;
	}
	CloseHandle(file);
	if (!readOk) return false;
	bytes.resize(have);
	if (bytes.size() >= 2 && (unsigned char)bytes[0] == 0xFF && (unsigned char)bytes[1] == 0xFE)
	{
		out.assign((const wchar_t*)(bytes.data() + 2), (bytes.size() - 2) / sizeof(wchar_t));
		return true;
	}
	if (bytes.size() >= 3 && (unsigned char)bytes[0] == 0xEF && (unsigned char)bytes[1] == 0xBB && (unsigned char)bytes[2] == 0xBF)
	{
		int count = MultiByteToWideChar(CP_UTF8, 0, bytes.data() + 3, (int)bytes.size() - 3, nullptr, 0);
		out.resize(count);
		if (count) MultiByteToWideChar(CP_UTF8, 0, bytes.data() + 3, (int)bytes.size() - 3, &out[0], count);
		return true;
	}
	int count = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), (int)bytes.size(), nullptr, 0);
	out.resize(count);
	if (count) MultiByteToWideChar(CP_UTF8, 0, bytes.data(), (int)bytes.size(), &out[0], count);
	return true;
}

bool WriteTextFile(const std::wstring& path, const std::wstring& text)
{
	// 先写临时文件并刷盘，再原子替换，断电/崩溃只丢本次改动，不会毁掉旧配置。
	std::wstring temp = path + L".tmp";
	HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
		FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) return false;

	const unsigned char bom[2] = { 0xFF, 0xFE };
	DWORD written = 0;
	WriteFile(file, bom, 2, &written, nullptr);
	if (!text.empty())
		WriteFile(file, text.data(), (DWORD)(text.size() * sizeof(wchar_t)), &written, nullptr);
	FlushFileBuffers(file);
	CloseHandle(file);

	if (ReplaceFileW(path.c_str(), temp.c_str(), nullptr, REPLACEFILE_IGNORE_MERGE_ERRORS,
		nullptr, nullptr))
		return true;
	if (MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
		return true;
	DeleteFileW(temp.c_str());
	return false;
}

// ---------------------------------------------------------------------------
//  Deferred writes (background flush on close)
// ---------------------------------------------------------------------------

namespace
{
struct PendingWrite
{
	std::wstring path;
	std::wstring text;
};

std::mutex gWriteMutex;
std::condition_variable gWriteCv;
std::deque<PendingWrite> gWriteQueue;
bool gWriterStarted = false;
bool gWriterStop = false;
int gWritesInFlight = 0;

void WriterLoop()
{
	for (;;)
	{
		PendingWrite job;
		{
			std::unique_lock<std::mutex> lock(gWriteMutex);
			gWriteCv.wait(lock, [] { return gWriterStop || !gWriteQueue.empty(); });
			if (gWriteQueue.empty() && gWriterStop) return;
			job = std::move(gWriteQueue.front());
			gWriteQueue.pop_front();
		}
		WriteTextFile(job.path, job.text);
		{
			std::lock_guard<std::mutex> lock(gWriteMutex);
			--gWritesInFlight;
		}
		gWriteCv.notify_all();
	}
}
}

void WriteTextFileAsync(const std::wstring& path, const std::wstring& text)
{
	std::lock_guard<std::mutex> lock(gWriteMutex);
	if (gWriterStop)
	{
		WriteTextFile(path, text);
		return;
	}
	if (!gWriterStarted)
	{
		std::thread(WriterLoop).detach();
		gWriterStarted = true;
	}
	// 同一个文件还排在队里没写：直接换掉它的内容。
	// 每次改设置都排队会造成"点十次就写十次"，这里天然合并成一次。
	for (PendingWrite& pending : gWriteQueue)
	{
		if (_wcsicmp(pending.path.c_str(), path.c_str()) == 0)
		{
			pending.text = text;
			return;
		}
	}
	gWriteQueue.push_back(PendingWrite{ path, text });
	++gWritesInFlight;
	gWriteCv.notify_all();
}

void FlushTextWrites()
{
	std::unique_lock<std::mutex> lock(gWriteMutex);
	if (!gWriterStarted) return;
	gWriteCv.wait(lock, [] { return gWritesInFlight == 0 && gWriteQueue.empty(); });
	gWriterStop = true;
	lock.unlock();
	gWriteCv.notify_all();
}

std::wstring IniValue(const std::wstring& text, const std::wstring& section,
	const std::wstring& key, const std::wstring& fallback)
{
	// 按区段查找：同名键只在本区段内生效，避免 [window]/[ui] 互相串值。
	bool inside = section.empty();
	size_t pos = 0;
	while (pos < text.size())
	{
		size_t end = text.find(L'\n', pos);
		if (end == std::wstring::npos) end = text.size();
		std::wstring line = text.substr(pos, end - pos);
		if (!line.empty() && line.back() == L'\r') line.pop_back();
		pos = end + 1;

		if (!line.empty() && line.front() == L'[')
		{
			size_t close = line.find(L']');
			std::wstring name = close == std::wstring::npos ? line : line.substr(0, close + 1);
			inside = section.empty() || name == L"[" + section + L"]";
			continue;
		}
		if (!inside) continue;
		if (line.size() > key.size() && line.compare(0, key.size(), key) == 0 && line[key.size()] == L'=')
			return line.substr(key.size() + 1);
	}
	return fallback;
}

// ---------------------------------------------------------------------------
//  Config and window placement
// ---------------------------------------------------------------------------

