#include "filesystem/filesystem.h"
#include "core/model.h"

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <map>

#include <propkey.h>
#include <propvarutil.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <winioctl.h>

// 这个 reparse point 到底是"链接"（junction / symlink，资源管理器会画左下角箭头），
// 还是 OneDrive 占位符 / 去重 / AppExecLink 之类（不画箭头）。
// 只有带 FILE_ATTRIBUTE_REPARSE_POINT 的条目才会走到这里，开销可忽略。
static bool IsLinkReparse(const std::wstring& path)
{
	HANDLE handle = CreateFileW(ApiPath(path).c_str(), 0,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
		FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
	if (handle == INVALID_HANDLE_VALUE) return false;

	bool link = false;
	// REPARSE_DATA_BUFFER 的第一个字段就是 tag，只取那 4 个字节，不碰后面的结构布局。
	char buffer[1024] = {};
	DWORD bytes = 0;
	if (DeviceIoControl(handle, FSCTL_GET_REPARSE_POINT, nullptr, 0,
		buffer, sizeof(buffer), &bytes, nullptr) && bytes >= sizeof(DWORD))
	{
		DWORD tag = 0;
		memcpy(&tag, buffer, sizeof(tag));
		link = (tag == IO_REPARSE_TAG_MOUNT_POINT || tag == IO_REPARSE_TAG_SYMLINK);
	}
	CloseHandle(handle);
	return link;
}

std::wstring Trim(const std::wstring& value)
{
	size_t first = 0;
	size_t last = value.size();
	while (first < last && (value[first] == L' ' || value[first] == L'\t' || value[first] == L'\r' || value[first] == L'\n'))
		++first;
	while (last > first && (value[last - 1] == L' ' || value[last - 1] == L'\t' || value[last - 1] == L'\r' || value[last - 1] == L'\n'))
		--last;
	return value.substr(first, last - first);
}

// Win32 文件 API（FindFirstFileEx / GetFileAttributes / CreateFile / MoveFile …）
// 在路径超过 MAX_PATH 且没有 \\?\ 前缀时直接失败，错误码还是"找不到路径"，
// 最容易误判成目录不存在。凡是把路径交给系统的地方都过一次这里。
// 注意只加前缀、不做规范化：前缀一旦加上，系统就不再解析 "." ".." 和短名。
std::wstring ApiPath(const std::wstring& path)
{
	// 只有确实顶到 MAX_PATH 才加前缀：前缀一加，系统就不再解析 "." ".."，
	// 短路径维持原样，避免把本来正常的调用一起改掉。
	if (path.size() < MAX_PATH) return path;
	if (path.compare(0, 4, L"\\\\?\\") == 0) return path;
	if (path.compare(0, 4, L"\\\\.\\") == 0) return path;
	if (path[0] == L'\\' && path[1] == L'\\') return L"\\\\?\\UNC\\" + path.substr(2);
	if (path.size() >= 2 && path[1] == L':') return L"\\\\?\\" + path;
	return path;
}

// 前缀只该出现在交给系统调用的那一刻；一旦进了 g.path，地址栏、面包屑、
// ParentOf 全都不认它，`\\?\C:` 会被当成卷名。所以输入侧统一剥掉。
std::wstring StripApiPrefix(const std::wstring& path)
{
	if (path.compare(0, 8, L"\\\\?\\UNC\\") == 0) return L"\\\\" + path.substr(8);
	if (path.compare(0, 4, L"\\\\?\\") == 0) return path.substr(4);
	if (path.compare(0, 4, L"\\\\.\\") == 0) return path.substr(4);
	return path;
}

bool PathExists(const std::wstring& path)
{
	if (path.empty()) return false;
	return GetFileAttributesW(ApiPath(path).c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool IsDirectory(const std::wstring& path)
{
	if (path.empty()) return false;
	DWORD attributes = GetFileAttributesW(ApiPath(path).c_str());
	return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool PathIsUnder(const std::wstring& root, const std::wstring& path)
{
	if (root.empty() || path.empty()) return false;
	const size_t n = root.size();
	if (path.size() < n) return false;
	if (_wcsnicmp(path.c_str(), root.c_str(), n) != 0) return false;
	if (path.size() == n) return true;
	// 前缀相同还要看边界："C:\a" 是 "C:\ab" 的前缀，但不是它的父目录。
	const wchar_t boundary = root.back();
	if (boundary == L'\\' || boundary == L'/') return true;
	return path[n] == L'\\' || path[n] == L'/';
}

std::wstring JoinPath(const std::wstring& dir, const std::wstring& name)
{
	if (dir.empty()) return name;
	std::wstring result = dir;
	if (result.back() != L'\\' && result.back() != L'/') result.push_back(L'\\');
	result += name;
	return result;
}

std::wstring NormalizeDir(const std::wstring& input)
{
	std::wstring value = Trim(input);
	if (value.size() >= 2 && value.front() == L'"' && value.back() == L'"')
		value = Trim(value.substr(1, value.size() - 2));
	if (value.empty()) return std::wstring();
	// "驱动器"是虚拟目录，不在文件系统里：不能交给 GetFullPathNameW / IsDirectory 判。
	if (IsDrivesPath(value)) return value;

	// 环境变量展开最长可到 32K，别放栈上：这个函数会被地址栏、会话恢复、拖放同时调用。
	std::wstring expanded(32768, L'\0');
	DWORD expandedLength = ExpandEnvironmentStringsW(value.c_str(), &expanded[0], 32768);
	if (expandedLength > 0 && expandedLength < 32768) value.assign(expanded.c_str(), expandedLength - 1);

	// 从资源管理器"复制路径"粘进来的可能带 \\?\，先剥掉再解析。
	value = StripApiPrefix(value);

	if (value.size() == 2 && value[1] == L':') value += L'\\';

	std::wstring candidate = value;
	if (PathIsRelativeW(candidate.c_str()))
	{
		if (g.path.empty()) return std::wstring();
		candidate = JoinPath(g.path, value);
	}

	std::wstring full(32768, L'\0');
	// 实测：311 字符的路径 GetFullPathNameW 照常返回，不需要 \\?\。
	// 真正卡住"打不开"的是下面的 GetFileAttributesW（裸路径 >259 字符一律失败）。
	DWORD length = GetFullPathNameW(candidate.c_str(), 32768, &full[0], nullptr);
	if (!length || length >= 32768) return std::wstring();
	std::wstring result(full.c_str(), length);

	while (result.size() > 3 && (result.back() == L'\\' || result.back() == L'/')) result.pop_back();
	for (wchar_t& ch : result)
	{
		if (ch == L'/') ch = L'\\';
	}
	if (result.size() == 2 && result[1] == L':') result += L'\\';

	// 8.3 短名（IMAGEB~1、第01层~1）和资源管理器对不上，统一换成长名。
	// 换不出来（网络路径没有长名、权限不足）就保持原样，不当作失败。
	std::wstring longName(32768, L'\0');
	DWORD longLength = GetLongPathNameW(ApiPath(result).c_str(), &longName[0], 32768);
	if (longLength > 0 && longLength < 32768)
		result = StripApiPrefix(std::wstring(longName.c_str(), longLength));

	if (!IsDirectory(result)) return std::wstring();
	return result;
}

// 地址栏显示用的路径：超过 MAX_PATH 那种长路径，资源管理器会退化成 8.3 短名
// （E:\GitHub\C\ImageBrowser\...\第10层超长目录名称_abcdefghijklmnop → E:\GitHub\C\IMAGEB~1\...\第10层~1），
// 否则一屏只能露出字头，等于没法看。这里照做，但只用于显示与地址栏编辑框的初值：
// g.path、历史、任何文件 API 仍然全是长名（NormalizeDir 会把短名换回长名）。
// 依据：实测 GetShortPathNameW 裸长路径返回 0 / ERROR_PATH_NOT_FOUND，
// 加 \\?\ 前缀后 311 字符 → 101 字符；不加前缀时 MAX_PATH 以内不受影响。
std::wstring DisplayPath(const std::wstring& path)
{
	if (path.size() < MAX_PATH) return path;

	static std::wstring cachedIn;
	static std::wstring cachedOut;
	if (cachedIn == path) return cachedOut;

	std::wstring api = ApiPath(path);
	std::wstring result = path;
	if (!api.empty())
	{
		std::wstring buffer(MAX_PATH * 2, L'\0');
		for (int attempt = 0; attempt < 4; ++attempt)
		{
			DWORD length = GetShortPathNameW(api.c_str(), &buffer[0], (DWORD)buffer.size());
			if (length == 0 || length >= buffer.size()) 
			{
				if (length == 0) break;
				buffer.assign((size_t)length + 1, L'\0');
				continue;
			}
			result = StripApiPrefix(std::wstring(buffer.c_str(), length));
			break;
		}
	}
	// 换不出短名（卷上关了 8.3、网络路径没有短名）或没变短，就老实显示长路径。
	if (result.size() >= path.size()) result = path;

	cachedIn = path;
	cachedOut = result;
	return result;
}

std::wstring ParentOf(const std::wstring& path)
{
	std::wstring value = StripApiPrefix(path);
	while (value.size() > 3 && (value.back() == L'\\' || value.back() == L'/')) value.pop_back();
	if (value.size() <= 3) return value;

	size_t slash = value.find_last_of(L'\\');
	if (slash == std::wstring::npos) return value;
	std::wstring parent = value.substr(0, slash);
	if (parent.size() == 2 && parent[1] == L':') parent += L'\\';
	if (parent.empty()) return value;
	return parent;
}

std::wstring LeafLabel(const std::wstring& path)
{
	std::wstring value = StripApiPrefix(path);
	while (value.size() > 3 && (value.back() == L'\\' || value.back() == L'/')) value.pop_back();
	if (value.size() <= 3) return value;
	size_t slash = value.find_last_of(L'\\');
	if (slash == std::wstring::npos) return value;
	return value.substr(slash + 1);
}

std::wstring FormatSize(uint64_t size)
{
	wchar_t buffer[64] = {};
	if (size < 1024)
	{
		swprintf_s(buffer, L"%llu B", (unsigned long long)size);
		return buffer;
	}
	double value = (double)size / 1024.0;
	const wchar_t* unit = L"KB";
	if (value >= 1024.0) { value /= 1024.0; unit = L"MB"; }
	if (value >= 1024.0) { value /= 1024.0; unit = L"GB"; }
	if (value >= 1024.0) { value /= 1024.0; unit = L"TB"; }
	swprintf_s(buffer, L"%.2f %s", value, unit);
	return buffer;
}

std::wstring FormatTime(const FILETIME& ft)
{
	FILETIME local{};
	SYSTEMTIME st{};
	if (!FileTimeToLocalFileTime(&ft, &local)) return std::wstring();
	if (!FileTimeToSystemTime(&local, &st)) return std::wstring();
	wchar_t buffer[64] = {};
	swprintf_s(buffer, L"%04d/%02d/%02d %02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
	return buffer;
}

std::wstring ExtensionOf(const std::wstring& name)
{
	size_t dot = name.find_last_of(L'.');
	if (dot == std::wstring::npos || dot == 0) return std::wstring();
	std::wstring ext = name.substr(dot);
	for (wchar_t& ch : ext) ch = (wchar_t)towlower(ch);
	return ext;
}

bool IsImageFile(const std::wstring& name)
{
	static const wchar_t* kExtensions[] = {
		L".png", L".jpg", L".jpeg", L".bmp", L".gif", L".webp",
		L".tif", L".tiff", L".ico", L".heic", L".avif", L".jfif"
	};
	std::wstring extension = ExtensionOf(name);
	for (wchar_t& ch : extension) ch = (wchar_t)towlower(ch);
	for (const wchar_t* candidate : kExtensions)
	{
		if (extension == candidate) return true;
	}
	return false;
}

bool IsVideoFile(const std::wstring& name)
{
	static const wchar_t* kExtensions[] = {
		L".mp4", L".m4v", L".mkv", L".avi", L".mov", L".wmv",
		L".webm", L".flv", L".mpg", L".mpeg", L".ts", L".m2ts"
	};
	std::wstring extension = ExtensionOf(name);
	for (wchar_t& ch : extension) ch = (wchar_t)towlower(ch);
	for (const wchar_t* candidate : kExtensions)
	{
		if (extension == candidate) return true;
	}
	return false;
}

static bool PropertyDimension(IPropertyStore* store, REFPROPERTYKEY key, int& value)
{
	PROPVARIANT var;
	PropVariantInit(&var);
	bool ok = false;
	if (SUCCEEDED(store->GetValue(key, &var)))
	{
		if (var.vt == VT_UI4 && var.ulVal > 0)
		{
			value = (int)var.ulVal;
			ok = true;
		}
		else if (var.vt == VT_UI8 && var.uhVal.QuadPart > 0 && var.uhVal.QuadPart < 100000)
		{
			value = (int)var.uhVal.QuadPart;
			ok = true;
		}
		else if (var.vt == VT_I4 && var.lVal > 0)
		{
			value = (int)var.lVal;
			ok = true;
		}
	}
	PropVariantClear(&var);
	return ok;
}

bool ImageDimensions(const std::wstring& path, int& width, int& height, int* durationSec)
{
	width = 0;
	height = 0;
	if (durationSec) *durationSec = -1;
	if (path.empty()) return false;

	std::wstring name = LeafLabel(path);
	bool video = IsVideoFile(name);
	if (!IsImageFile(name) && !video) return false;

	IPropertyStore* store = nullptr;
	if (SUCCEEDED(SHGetPropertyStoreFromParsingName(path.c_str(), nullptr,
		GPS_DEFAULT, IID_PPV_ARGS(&store))) && store)
	{
		PropertyDimension(store, PKEY_Image_HorizontalSize, width);
		PropertyDimension(store, PKEY_Image_VerticalSize, height);
		if (width <= 0 || height <= 0)
		{
			width = 0;
			height = 0;
			PropertyDimension(store, PKEY_Video_FrameWidth, width);
			PropertyDimension(store, PKEY_Video_FrameHeight, height);
		}
		// 时长只在视频上取：PKEY_Media_Duration 是 100ns 单位的 VT_UI8。
		if (video && durationSec)
		{
			PROPVARIANT var;
			PropVariantInit(&var);
			if (SUCCEEDED(store->GetValue(PKEY_Media_Duration, &var)) &&
				var.vt == VT_UI8 && var.uhVal.QuadPart > 0)
			{
				*durationSec = (int)(var.uhVal.QuadPart / 10000000ULL);
			}
			PropVariantClear(&var);
		}
		store->Release();
	}
	if (width > 0 && height > 0) return true;
	// 视频没有第二条路可走（WIC 不解视频容器）：属性里没有就是没有。
	// 旧写法先 `if (!video) return true;`，图片永远走不到下面的 WIC，
	// 那段退路从来没执行过（属性处理器缺失的 .webp/.svg 就只能永远"未知"）。
	if (video) return durationSec ? *durationSec >= 0 : false;

	// 属性处理器缺失时退回 WIC 读取图片头，不完整解码像素。
	IWICImagingFactory* factory = nullptr;
	IWICBitmapDecoder* decoder = nullptr;
	IWICBitmapFrameDecode* frame = nullptr;
	HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
		IID_PPV_ARGS(&factory));
	if (SUCCEEDED(hr) && factory)
	{
		hr = factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
			WICDecodeMetadataCacheOnDemand, &decoder);
	}
	if (SUCCEEDED(hr) && decoder) hr = decoder->GetFrame(0, &frame);
	UINT w = 0;
	UINT h = 0;
	if (SUCCEEDED(hr) && frame) hr = frame->GetSize(&w, &h);
	if (SUCCEEDED(hr) && w > 0 && h > 0)
	{
		width = (int)w;
		height = (int)h;
	}
	if (frame) frame->Release();
	if (decoder) decoder->Release();
	if (factory) factory->Release();
	return width > 0 && height > 0;
}

std::wstring FormatDuration(int seconds)
{
	if (seconds < 0) return std::wstring();
	int hours = seconds / 3600;
	int minutes = (seconds % 3600) / 60;
	int secs = seconds % 60;
	wchar_t buffer[32] = {};
	if (hours > 0) swprintf_s(buffer, L"%d:%02d:%02d", hours, minutes, secs);
	else swprintf_s(buffer, L"%02d:%02d", minutes, secs);
	return buffer;
}

bool HasInvalidNameChar(const std::wstring& name)
{
	if (name.empty() || name == L"." || name == L"..") return true;
	const wchar_t* invalid = L"\\/:*?\"<>|";
	for (wchar_t ch : name)
	{
		if (ch < 32) return true;
		if (wcschr(invalid, ch)) return true;
	}
	if (name.back() == L' ' || name.back() == L'.') return true;
	return false;
}

std::vector<Entry> ScanDirectory(const std::wstring& path)
{
	std::vector<Entry> result;
	if (path.empty()) return result;

	std::wstring pattern = path;
	if (pattern.back() != L'\\') pattern.push_back(L'\\');
	pattern += L"*";
	pattern = ApiPath(pattern);

	WIN32_FIND_DATAW data{};
	HANDLE find = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data, FindExSearchNameMatch,
		nullptr, FIND_FIRST_EX_LARGE_FETCH);
	if (find == INVALID_HANDLE_VALUE)
	{
		find = FindFirstFileExW(pattern.c_str(), FindExInfoStandard, &data, FindExSearchNameMatch,
			nullptr, 0);
	}
	if (find == INVALID_HANDLE_VALUE) return result;

	do
	{
		if (data.cFileName[0] == L'.' &&
			(data.cFileName[1] == 0 || (data.cFileName[1] == L'.' && data.cFileName[2] == 0)))
			continue;
		// 两级过滤，跟资源管理器那两个勾选框一一对应：
		//   FILE_ATTRIBUTE_HIDDEN  → 由「显示隐藏项目」控制，默认关 = 不显示；
		//   FILE_ATTRIBUTE_SYSTEM  → 由「隐藏受保护系统文件」控制，默认关 = 不隐藏。
		// `.git` 这类目录带的是 HIDDEN，所以开关一开就出来。
		if ((data.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) && !g.showHidden) continue;
		if ((data.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) && g.hideSystem) continue;

		Entry entry;
		entry.name = data.cFileName;
		entry.path = JoinPath(path, entry.name);
		entry.isDir = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
		// reparse point 里只有 junction / symlink 才算"链接"要画箭头；
		// OneDrive 占位符、去重、AppExecLink 也是 reparse，但资源管理器不给它们画箭头。
		if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
			entry.link = IsLinkReparse(entry.path);
		entry.size = ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
		entry.mtime = data.ftLastWriteTime;
		result.push_back(std::move(entry));
	} while (FindNextFileW(find, &data));

	FindClose(find);

	std::sort(result.begin(), result.end(), [](const Entry& a, const Entry& b)
	{
		if (a.isDir != b.isDir) return a.isDir;
		return StrCmpLogicalW(a.name.c_str(), b.name.c_str()) < 0;
	});
	return result;
}

// ---------------------------------------------------------------------------
//  驱动器（自制虚拟目录，只用 Win32，不走 Shell 命名空间）
// ---------------------------------------------------------------------------

static const wchar_t* DriveTypeLabel(UINT type)
{
	switch (type)
	{
	case DRIVE_FIXED: return L"本地磁盘";
	case DRIVE_REMOVABLE: return L"可移动磁盘";
	case DRIVE_REMOTE: return L"网络驱动器";
	case DRIVE_CDROM: return L"光盘驱动器";
	case DRIVE_RAMDISK: return L"RAM 磁盘";
	default: return L"驱动器";
	}
}

std::vector<Entry> ScanDrives()
{
	std::vector<Entry> result;

	wchar_t roots[512] = {};
	DWORD length = GetLogicalDriveStringsW(511, roots);
	if (!length) return result;

	for (const wchar_t* root = roots; *root; root += wcslen(root) + 1)
	{
		UINT type = GetDriveTypeW(root);
		if (type == DRIVE_NO_ROOT_DIR) continue;

		wchar_t letter = root[0];
		wchar_t volume[MAX_PATH] = {};
		DWORD serial = 0, maxComponent = 0, flags = 0;
		wchar_t filesystem[32] = {};
		GetVolumeInformationW(root, volume, MAX_PATH, &serial, &maxComponent, &flags,
			filesystem, 32);

		std::wstring label = volume[0] ? volume : DriveTypeLabel(type);
		wchar_t suffix[8] = { L' ', L'(', letter, L':', L')', 0 };
		label += suffix;

		Entry entry;
		entry.name = label;
		entry.display = label;
		entry.path = root;
		entry.isDir = true;

		// 网络驱动器不查容量：断线时 GetDiskFreeSpaceEx 会卡好几秒，
		// 直接把这一格留成「—」，界面绝不阻塞。
		if (type != DRIVE_REMOTE)
		{
			ULARGE_INTEGER freeBytes{}, totalBytes{}, totalFree{};
			if (GetDiskFreeSpaceExW(root, &freeBytes, &totalBytes, &totalFree))
			{
				entry.totalBytes = totalBytes.QuadPart;
				entry.freeBytes = freeBytes.QuadPart;
			}
		}
		result.push_back(std::move(entry));
	}
	return result;
}

// ---------------------------------------------------------------------------
//  Shell icon lists
// ---------------------------------------------------------------------------


