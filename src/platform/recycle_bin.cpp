#include "platform/platform.h"
#include "filesystem/filesystem.h"

#include <windows.h>
#include <sddl.h>
#include <shlobj.h>

#include <map>
#include <vector>

// ---------------------------------------------------------------------------
//  自己把项移进回收站（快路）
// ---------------------------------------------------------------------------
// Windows 自己的删除引擎（IFileOperation / SHFileOperation，两者一样快）会**逐个文件**
// 走一遍壳的删除流程，装了实时杀毒就每个文件都被扫一次：两万个小文件约 40 秒。
// 同一块盘上的回收站其实只要两步：在 X:\$Recycle.Bin\<SID>\ 里写一条几十字节的 $I 记录，
// 再把项改名成同名的 $R —— Windows 自己也是这么做的。
//
// 做法与判据取自 Arke 的 crates/platform/src/windows/fast_recycle.rs（那份注释逐条写明了
// 每条判据为什么必须有）；$I 版本 2 的字段布局见该文件开头的表格，并与本机回收站里
// Windows 自己写的记录逐字节对过（$I300M6G.local：ver=2、size=126084、len=88）。
//
// 只在确定安全时才走快路，其余一律交回 Windows 引擎：
//   · 本地固定盘、NTFS；
//   · 该用户在这块盘上的回收站目录已经存在（权限是 Windows 建的，我们不造）；
//   · 目录里现有的 $I 记录都是版本 2（见过的布局，才敢往里写）；
//   · 没被“不移到回收站”（NoRecycleFiles / NukeOnDelete）关掉，也没被组策略限容量；
//   · 项不超过这块盘回收站的上限，而且加上已有占用仍然不超；
//   · 不是重解析点（符号链接、junction、OneDrive 占位符都交回引擎，它知道各自要什么）；
//   · $I 先完整写好、再改名；改名失败（文件被占用等）就删掉 $I，什么都不动。
// 超过上限的项**不**自己永久删除，交回 Windows 由它自己问“是否永久删除”。
// ---------------------------------------------------------------------------

namespace
{
bool RegDword(HKEY hive, const std::wstring& key, const wchar_t* name, DWORD& value)
{
	DWORD size = sizeof(DWORD);
	LSTATUS status = RegGetValueW(hive, key.c_str(), name, RRF_RT_REG_DWORD, nullptr, &value, &size);
	return status == ERROR_SUCCESS;
}

// 每个盘一套计划：能不能自己收、回收站目录在哪、上限多少、已经占了多少。
struct DrivePlan
{
	bool usable = false;
	std::wstring bin;
	ULONGLONG maxBytes = 0;
	ULONGLONG used = 0;
};

bool LocalNtfs(const std::wstring& root)
{
	if (GetDriveTypeW(root.c_str()) != DRIVE_FIXED) return false;
	wchar_t fsName[32] = {};
	if (!GetVolumeInformationW(root.c_str(), nullptr, 0, nullptr, nullptr, nullptr, fsName, 32))
		return false;
	return _wcsicmp(fsName, L"NTFS") == 0;
}

// 组策略：“不移到回收站”“限定回收站容量”——这两种情况容量由引擎自己算，我们不插手。
bool PolicyAllows()
{
	const std::wstring key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer";
	const HKEY hives[] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE };
	for (HKEY hive : hives)
	{
		DWORD noRecycle = 0;
		if (RegDword(hive, key, L"NoRecycleFiles", noRecycle) && noRecycle != 0) return false;
		if (RegDword(hive, key, L"RecycleBinSize", noRecycle)) return false;
	}
	return true;
}

// HKCU\...\Explorer\BitBucket\Volume\{GUID} 的 MaxCapacity（MB）与 NukeOnDelete。
// 键不存在（用户从没设置过）就不猜默认值，直接把这块盘交给引擎。
bool BinSettings(const std::wstring& root, DWORD& maxMb, bool& nuke)
{
	wchar_t mount[MAX_PATH] = {};
	if (!GetVolumeNameForVolumeMountPointW(root.c_str(), mount, MAX_PATH)) return false;
	const wchar_t* open = wcschr(mount, L'{');
	const wchar_t* close = open ? wcschr(open, L'}') : nullptr;
	if (!open || !close) return false;
	std::wstring guid(open, close - open + 1);

	std::wstring key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\BitBucket\\Volume\\";
	key += guid;
	if (!RegDword(HKEY_CURRENT_USER, key, L"MaxCapacity", maxMb)) return false;
	DWORD nukeValue = 0;
	nuke = RegDword(HKEY_CURRENT_USER, key, L"NukeOnDelete", nukeValue) && nukeValue != 0;
	return true;
}

// 现有 $I 记录是不是都写着我们认识的布局（版本 2）。一条读不利索就不碰。
bool LayoutKnown(const std::wstring& bin)
{
	std::wstring pattern = bin + L"\\$I*";
	WIN32_FIND_DATAW found{};
	HANDLE search = FindFirstFileExW(ApiPath(pattern).c_str(), FindExInfoBasic, &found,
		FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
	if (search == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
	bool known = true;
	int looked = 0;
	do
	{
		if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
		std::wstring path = bin + L"\\" + found.cFileName;
		HANDLE file = CreateFileW(ApiPath(path).c_str(), GENERIC_READ,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
			FILE_ATTRIBUTE_NORMAL, nullptr);
		BYTE head[8] = {};
		DWORD read = 0;
		BOOL ok = file != INVALID_HANDLE_VALUE && ReadFile(file, head, sizeof(head), &read, nullptr);
		if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
		if (!ok || read != sizeof(head) || *(const LONGLONG*)head != 2)
		{
			known = false;
			break;
		}
		++looked;
	} while (looked < 8 && FindNextFileW(search, &found));
	FindClose(search);
	return known;
}

bool BuildPlan(const std::wstring& root, DrivePlan& plan)
{
	if (!LocalNtfs(root) || !PolicyAllows()) return false;

	DWORD maxMb = 0;
	bool nuke = false;
	if (!BinSettings(root, maxMb, nuke) || nuke || maxMb == 0) return false;

	std::wstring sid = CurrentUserSidText();
	if (sid.empty()) return false;

	std::wstring bin = root + L"$Recycle.Bin\\" + sid;
	DWORD attr = GetFileAttributesW(bin.c_str());
	if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) return false;
	if (!LayoutKnown(bin)) return false;

	SHQUERYRBINFO info{};
	info.cbSize = sizeof(info);
	if (FAILED(SHQueryRecycleBinW(root.c_str(), &info)) || info.i64Size < 0) return false;

	plan.usable = true;
	plan.bin = bin;
	plan.maxBytes = (ULONGLONG)maxMb * 1024 * 1024;
	plan.used = (ULONGLONG)info.i64Size;
	return true;
}

// 目录里所有文件的大小之和；只看目录列表，不打开任何文件（打开就会被实时杀毒扫一遍，
// 那正是 Windows 引擎慢的原因）。读不了某一层就返回 false，整项交回引擎。
// 一旦超过 limit 就不再往下数：反正超了就交回 Windows，没必要把整棵树数完。
bool TreeSize(const std::wstring& dir, ULONGLONG limit, ULONGLONG& total)
{
	std::vector<std::wstring> pending;
	pending.push_back(dir);
	while (!pending.empty())
	{
		std::wstring current = pending.back();
		pending.pop_back();

		std::wstring pattern = current + L"\\*";
		WIN32_FIND_DATAW found{};
		HANDLE search = FindFirstFileExW(ApiPath(pattern).c_str(), FindExInfoBasic, &found,
			FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
		if (search == INVALID_HANDLE_VALUE) return false;
		do
		{
			if (wcscmp(found.cFileName, L".") == 0 || wcscmp(found.cFileName, L"..") == 0) continue;
			if (found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
			if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			{
				pending.push_back(current + L"\\" + found.cFileName);
				continue;
			}
			total += ((ULONGLONG)found.nFileSizeHigh << 32) | found.nFileSizeLow;
			if (total > limit)
			{
				FindClose(search);
				return true;
			}
		} while (FindNextFileW(search, &found));
		FindClose(search);
	}
	return true;
}

// 回收站里那一份保留的扩展名：从最后一个点算起（Windows 的取法）。
std::wstring BinExtension(const std::wstring& path)
{
	size_t slash = path.find_last_of(L"\\/");
	std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
	size_t dot = name.find_last_of(L'.');
	return dot == std::wstring::npos ? std::wstring() : name.substr(dot);
}

ULONGLONG NowFileTime()
{
	FILETIME now{};
	GetSystemTimeAsFileTime(&now);
	return ((ULONGLONG)now.dwHighDateTime << 32) | now.dwLowDateTime;
}

std::wstring RandomTag()
{
	// 名字只需要互不相同，不需要不可预测：xorshift + 时钟 + 进程号 + 计数。
	static ULONGLONG counter = 0;
	ULONGLONG seed = GetTickCount64() ^ ((ULONGLONG)GetCurrentProcessId() << 32) ^
		(++counter * 0x9E3779B97F4A7C15ull);
	static const wchar_t kChars[] = L"ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
	std::wstring tag;
	for (int i = 0; i < 6; ++i)
	{
		seed ^= seed << 13;
		seed ^= seed >> 7;
		seed ^= seed << 17;
		tag.push_back(kChars[seed % 36]);
	}
	return tag;
}

// $I 版本 2：8 字节版本、8 字节原大小、8 字节删除时间（FILETIME）、
// 4 字节路径长度（UTF-16 单元，含结尾 0）、随后是原路径本身。
std::vector<BYTE> EncodeRecord(ULONGLONG size, ULONGLONG deleted, const std::wstring& original)
{
	std::vector<BYTE> out;
	out.resize(28 + (original.size() + 1) * sizeof(wchar_t));
	LONGLONG version = 2;
	memcpy(out.data(), &version, 8);
	memcpy(out.data() + 8, &size, 8);
	LONGLONG when = (LONGLONG)deleted;
	memcpy(out.data() + 16, &when, 8);
	DWORD length = (DWORD)original.size() + 1;
	memcpy(out.data() + 24, &length, 4);
	memcpy(out.data() + 28, original.c_str(), length * sizeof(wchar_t));
	return out;
}

// 写 $I，再改名成 $R。失败一条都不留：$I 删掉，项原地不动，交回引擎。
bool PlaceInBinAt(const std::wstring& path, ULONGLONG size, const std::wstring& info,
	const std::wstring& item)
{
	// 记录必须整条先落地再改名：改名之后即使被杀毒软件扣着不放，记录也是完整的。
	std::vector<BYTE> record = EncodeRecord(size, NowFileTime(), path);
	HANDLE file = CreateFileW(ApiPath(info).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
		FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) return false;
	DWORD written = 0;
	BOOL ok = WriteFile(file, record.data(), (DWORD)record.size(), &written, nullptr) &&
		written == record.size();
	CloseHandle(file);
	// 记录必须整条落地才允许改名：杀毒软件扣着不放时文件可能还没写完，
	// 只读一次元数据（不重新打开，免得又被扫一遍）。
	WIN32_FILE_ATTRIBUTE_DATA placed{};
	ok = ok && GetFileAttributesExW(ApiPath(info).c_str(), GetFileExInfoStandard, &placed) &&
		placed.nFileSizeHigh == 0 && placed.nFileSizeLow == record.size();
	if (!ok)
	{
		DeleteFileW(ApiPath(info).c_str());
		return false;
	}

	// 同一块盘上的改名，不复制、不覆盖；目标名是刚挑的空名。
	if (!MoveFileExW(ApiPath(path).c_str(), ApiPath(item).c_str(), 0))
	{
		DeleteFileW(ApiPath(info).c_str());
		return false;
	}
	return true;
}

bool PlaceInBin(const std::wstring& path, const DrivePlan& plan, ULONGLONG size)
{
	std::wstring ext = BinExtension(path);
	for (int attempt = 0; attempt < 32; ++attempt)
	{
		std::wstring tag = RandomTag();
		std::wstring info = plan.bin + L"\\$I" + tag + ext;
		std::wstring item = plan.bin + L"\\$R" + tag + ext;
		if (GetFileAttributesW(ApiPath(info).c_str()) != INVALID_FILE_ATTRIBUTES) continue;
		if (GetFileAttributesW(ApiPath(item).c_str()) != INVALID_FILE_ATTRIBUTES) continue;
		return PlaceInBinAt(path, size, info, item);
	}
	return false;
}

// 告诉资源管理器窗口和桌面图标：这些项离开了原目录，回收站也变了。
// 出处：Arke fast_recycle.rs 的 notify / notify_bins（超过 64 项就按目录报一次，避免刷爆队列）。
// 项已经不在原位了，所以"是目录还是文件"必须由调用方事先带进来。
void NotifyShell(const std::vector<std::pair<std::wstring, bool>>& moved,
	const std::vector<std::wstring>& bins)
{
	const size_t kNotifyEachMax = 64;
	if (moved.size() <= kNotifyEachMax)
	{
		for (const auto& entry : moved)
		{
			SHChangeNotify(entry.second ? SHCNE_RMDIR : SHCNE_DELETE, SHCNF_PATHW | SHCNF_FLUSHNOWAIT,
				entry.first.c_str(), nullptr);
		}
	}
	else
	{
		std::map<std::wstring, bool> folders;
		for (const auto& entry : moved)
		{
			size_t slash = entry.first.find_last_of(L'\\');
			if (slash == std::wstring::npos || slash == 0) continue;
			folders[entry.first.substr(0, slash)] = true;
		}
		for (const auto& folder : folders)
		{
			SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW | SHCNF_FLUSHNOWAIT,
				folder.first.c_str(), nullptr);
		}
	}

	for (const std::wstring& bin : bins)
	{
		SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, bin.c_str(), nullptr);
	}
	// 桌面那个回收站图标（空/非空）只有这一步会重画；shell32 的未公开导出，
	// 与 recycle-bin.c（sindresorhus）同一做法：GetProcAddress，拿不到就算了。
	typedef HRESULT(WINAPI* UpdateRecycleBinIconFn)(void);
	HMODULE shell32 = GetModuleHandleW(L"shell32.dll");
	if (shell32)
	{
		UpdateRecycleBinIconFn update =
			(UpdateRecycleBinIconFn)GetProcAddress(shell32, "SHUpdateRecycleBinIcon");
		if (update) update();
	}
}
} // namespace

std::wstring CurrentUserSidText()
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

void FastRecyclePaths(const std::vector<std::wstring>& paths, std::vector<std::wstring>& recycled,
	std::vector<std::wstring>& fallback)
{
	recycled.clear();
	fallback.clear();
	if (paths.empty()) return;

	std::map<std::wstring, DrivePlan> drives;
	std::vector<std::pair<std::wstring, bool>> moved;
	std::map<std::wstring, bool> touchedBins;

	for (const std::wstring& path : paths)
	{
		if (path.size() < 3 || path[1] != L':')
		{
			fallback.push_back(path);
			continue;
		}
		std::wstring root = path.substr(0, 3); // "C:\"

		auto found = drives.find(root);
		if (found == drives.end())
		{
			DrivePlan plan;
			BuildPlan(root, plan);
			found = drives.emplace(root, plan).first;
		}
		DrivePlan& plan = found->second;
		if (!plan.usable)
		{
			fallback.push_back(path);
			continue;
		}

		DWORD attr = GetFileAttributesW(ApiPath(path).c_str());
		if (attr == INVALID_FILE_ATTRIBUTES)
		{
			fallback.push_back(path);
			continue;
		}
		if (attr & FILE_ATTRIBUTE_REPARSE_POINT)
		{
			fallback.push_back(path);
			continue;
		}

		ULONGLONG size = 0;
		if (attr & FILE_ATTRIBUTE_DIRECTORY)
		{
			// 上限之外的部分不用数完：超了就是交回 Windows 的那一类。
			ULONGLONG limit = plan.maxBytes > plan.used ? plan.maxBytes - plan.used : 0;
			if (!TreeSize(path, limit, size))
			{
				fallback.push_back(path);
				continue;
			}
		}
		else
		{
			WIN32_FILE_ATTRIBUTE_DATA data{};
			if (!GetFileAttributesExW(ApiPath(path).c_str(), GetFileExInfoStandard, &data))
			{
				fallback.push_back(path);
				continue;
			}
			size = ((ULONGLONG)data.nFileSizeHigh << 32) | data.nFileSizeLow;
		}

		// 比整块回收站能装的还大：Windows 只会永久删除（还要问一句），所以不碰，交回去。
		if (size > plan.maxBytes || plan.used + size > plan.maxBytes)
		{
			fallback.push_back(path);
			continue;
		}

		if (!PlaceInBin(path, plan, size))
		{
			fallback.push_back(path);
			continue;
		}

		plan.used += size;
		recycled.push_back(path);
		moved.emplace_back(path, (attr & FILE_ATTRIBUTE_DIRECTORY) != 0);
		touchedBins[plan.bin] = true;
	}

	if (moved.empty()) return;
	std::vector<std::wstring> bins;
	for (const auto& entry : touchedBins) bins.push_back(entry.first);
	NotifyShell(moved, bins);
}
