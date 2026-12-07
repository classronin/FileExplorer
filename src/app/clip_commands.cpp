#include "app/app.h"
#include "ui/pane.h"
#include "app/file_ops_internal.h"
#include "core/model.h"
#include "filesystem/filesystem.h"
#include "navigation/navigation.h"
#include "platform/platform.h"
#include "ui/ui.h"

#include <shlobj.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;

// ---------------------------------------------------------------------------
//  剪贴板里的位图 -> 目录里的 PNG
// ---------------------------------------------------------------------------

static bool EncodePngStraight(const std::vector<uint32_t>& bgra, int width, int height,
	std::vector<uint8_t>& png)
{
	png.clear();
	if (width <= 0 || height <= 0 || bgra.size() != (size_t)width * (size_t)height) return false;

	ComPtr<IWICImagingFactory> factory;
	if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
		IID_PPV_ARGS(&factory)))) return false;

	ComPtr<IStream> stream;
	if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, stream.GetAddressOf()))) return false;

	ComPtr<IWICBitmapEncoder> encoder;
	ComPtr<IWICBitmapFrameEncode> frame;
	ComPtr<IPropertyBag2> properties;
	if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder))) return false;
	if (FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) return false;
	if (FAILED(encoder->CreateNewFrame(&frame, &properties))) return false;
	if (FAILED(frame->Initialize(properties.Get()))) return false;

	WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
	if (FAILED(frame->SetSize((UINT)width, (UINT)height))) return false;
	if (FAILED(frame->SetPixelFormat(&format))) return false;
	if (!IsEqualGUID(format, GUID_WICPixelFormat32bppBGRA)) return false;
	if (FAILED(frame->WritePixels((UINT)height, (UINT)width * 4,
		(UINT)(bgra.size() * sizeof(uint32_t)), (BYTE*)bgra.data()))) return false;
	if (FAILED(frame->Commit())) return false;
	if (FAILED(encoder->Commit())) return false;

	STATSTG stat{};
	if (FAILED(stream->Stat(&stat, STATFLAG_NONAME))) return false;
	LARGE_INTEGER zero{};
	if (FAILED(stream->Seek(zero, STREAM_SEEK_SET, nullptr))) return false;
	png.resize((size_t)stat.cbSize.QuadPart);
	ULONG read = 0;
	if (png.empty()) return false;
	if (FAILED(stream->Read(png.data(), (ULONG)png.size(), &read))) return false;
	png.resize(read);
	return !png.empty();
}

// CF_DIB / CF_DIBV5 -> 自上而下的 32bpp BGRA（alpha 全 0 的当成不透明）。
static bool DibToBgra(const BYTE* bits, const BITMAPINFOHEADER& header,
	std::vector<uint32_t>& pixels, int& width, int& height)
{
	width = (int)header.biWidth;
	height = header.biHeight < 0 ? -header.biHeight : header.biHeight;
	if (width <= 0 || height <= 0 || width > 20000 || height > 20000) return false;
	if (header.biCompression != BI_RGB) return false;
	if (header.biBitCount != 32 && header.biBitCount != 24) return false;
	if (!bits) return false;

	int stride = ((width * header.biBitCount + 31) / 32) * 4;
	pixels.assign((size_t)width * (size_t)height, 0);
	bool anyAlpha = false;
	for (int y = 0; y < height; ++y)
	{
		int sourceRow = header.biHeight < 0 ? y : (height - 1 - y);
		const BYTE* row = bits + (size_t)sourceRow * stride;
		uint32_t* out = pixels.data() + (size_t)y * width;
		for (int x = 0; x < width; ++x)
		{
			const BYTE* pixel = row + (size_t)x * (header.biBitCount / 8);
			uint32_t b = pixel[0];
			uint32_t greenCh = pixel[1];
			uint32_t r = pixel[2];
			uint32_t a = header.biBitCount == 32 ? pixel[3] : 255;
			if (a) anyAlpha = true;
			out[x] = (a << 24) | (r << 16) | (greenCh << 8) | b;
		}
	}
	// 从剪贴板来的 32bpp DIB 常常把 alpha 位填 0，实际是整幅不透明。
	if (!anyAlpha)
	{
		for (uint32_t& pixel : pixels) pixel |= 0xFF000000u;
	}
	return true;
}

static bool ClipboardImage(std::vector<uint32_t>& pixels, int& width, int& height,
	std::vector<uint8_t>& rawPng)
{
	UINT pngFormat = RegisterClipboardFormatW(L"PNG");
	if (!OpenClipboard(g.hwnd)) return false;

	bool ok = false;
	HANDLE handle = pngFormat ? GetClipboardData(pngFormat) : nullptr;
	if (handle)
	{
		// 别的程序已经编好 PNG 了，原样落盘最省事也最忠实。
		if (const BYTE* bytes = (const BYTE*)GlobalLock(handle))
		{
			SIZE_T size = GlobalSize(handle);
			if (size > 8 && bytes[0] == 0x89 && bytes[1] == 'P' && bytes[2] == 'N' && bytes[3] == 'G')
			{
				rawPng.assign(bytes, bytes + size);
				ok = true;
			}
			GlobalUnlock(handle);
		}
	}
	if (!ok)
	{
		HANDLE dib = GetClipboardData(CF_DIBV5);
		if (!dib) dib = GetClipboardData(CF_DIB);
		if (dib)
		{
			const BYTE* raw = (const BYTE*)GlobalLock(dib);
			if (raw)
			{
				BITMAPINFOHEADER header{};
				memcpy(&header, raw, sizeof(BITMAPINFOHEADER));
				if (header.biSize >= sizeof(BITMAPINFOHEADER) && header.biSize <= GlobalSize(dib))
				{
					ok = DibToBgra(raw + header.biSize, header, pixels, width, height);
				}
				GlobalUnlock(dib);
			}
		}
	}
	CloseClipboard();
	return ok;
}

// PasteImage-0.png / PasteImage-1.png …… 取最小的没被占用的编号（第 113 条）。
static std::wstring NextPasteImageName(const std::wstring& folder)
{
	for (int index = 0; index < 100000; ++index)
	{
		wchar_t name[64];
		swprintf_s(name, L"PasteImage-%d.png", index);
		std::wstring path = JoinPath(folder, name);
		if (!PathExists(path)) return path;
	}
	return std::wstring();
}

// 剪贴板里是图片（浏览器"复制图像"、截图工具、聊天软件）时落成 PNG。
static bool PasteClipboardImage()
{
	if (IsDrivesPath(g.path)) return false;
	std::vector<uint32_t> pixels;
	std::vector<uint8_t> png;
	int width = 0;
	int height = 0;
	if (!ClipboardImage(pixels, width, height, png)) return false;
	if (png.empty() && (pixels.empty() || width <= 0 || height <= 0)) return false;
	if (png.empty() && !EncodePngStraight(pixels, width, height, png)) return false;

	std::wstring target = NextPasteImageName(g.path);
	if (target.empty())
	{
		SetStatus(L"粘贴图片失败：文件名已用尽", true);
		return true;
	}

	HANDLE file = CreateFileW(ApiPath(target).c_str(), GENERIC_WRITE, 0, nullptr,
		CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE)
	{
		SetStatus(L"粘贴图片失败：写文件被拒绝", true);
		return true;
	}
	DWORD written = 0;
	bool ok = WriteFile(file, png.data(), (DWORD)png.size(), &written, nullptr) != FALSE &&
		written == (DWORD)png.size();
	CloseHandle(file);
	if (!ok)
	{
		DeleteFileW(ApiPath(target).c_str());
		SetStatus(L"粘贴图片失败", true);
		return true;
	}

	// 走同一条"扫描回来按新增项选中"的路，粘贴完就能直接看到/改名。
	g.pasteSelectArmed = true;
	g.pasteSelectPaths.clear();
	g.pasteSelectPaths.push_back(target);
	Refresh(false, true, true);
	SetStatus(L"已粘贴图片：" + LeafLabel(target));
	return true;
}


void SetFileClipboard(const std::vector<std::wstring>& paths, bool cut)
{
	if (paths.empty()) return;

	size_t characters = 1;
	for (const std::wstring& path : paths) characters += path.size() + 1;
	SIZE_T bytes = sizeof(DROPFILES) + characters * sizeof(wchar_t);

	HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
	if (!memory) return;

	DROPFILES* drop = (DROPFILES*)GlobalLock(memory);
	if (!drop)
	{
		GlobalFree(memory);
		return;
	}
	drop->pFiles = sizeof(DROPFILES);
	drop->fWide = TRUE;

	wchar_t* cursor = (wchar_t*)((BYTE*)drop + sizeof(DROPFILES));
	for (const std::wstring& path : paths)
	{
		memcpy(cursor, path.c_str(), (path.size() + 1) * sizeof(wchar_t));
		cursor += path.size() + 1;
	}
	*cursor = 0;
	GlobalUnlock(memory);

	if (OpenClipboard(g.hwnd))
	{
		EmptyClipboard();
		if (!SetClipboardData(CF_HDROP, memory)) GlobalFree(memory);
		// 资源管理器把"这次是剪切还是复制"记在 CFSTR_PREFERREDDROPEFFECT 里：
		// 别的程序（包括系统）粘过去才会按移动/复制处理，我们的 ESC 取消剪切也改这一格。
		UINT effectFormat = RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
		if (effectFormat)
		{
			HGLOBAL effect = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
			if (effect)
			{
				if (DWORD* value = (DWORD*)GlobalLock(effect))
				{
					*value = cut ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
					GlobalUnlock(effect);
					if (!SetClipboardData(effectFormat, effect)) GlobalFree(effect);
				}
				else
				{
					GlobalFree(effect);
				}
			}
		}
		CloseClipboard();
	}
	else
	{
		GlobalFree(memory);
	}
}

// 只改"剪切/复制"这一格，不动文件清单（第 113 条：Esc / F5 取消剪切）。
static void SetClipboardDropEffect(DWORD effect)
{
	UINT format = RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
	if (!format) return;
	if (!OpenClipboard(g.hwnd)) return;
	// 只有剪贴板还是我们自己的才改：被别人接管了就别动人家的数据。
	if (GetClipboardOwner() != g.hwnd)
	{
		CloseClipboard();
		return;
	}
	if (IsClipboardFormatAvailable(CF_HDROP))
	{
		HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
		if (memory)
		{
			if (DWORD* value = (DWORD*)GlobalLock(memory))
			{
				*value = effect;
				GlobalUnlock(memory);
				if (!SetClipboardData(format, memory)) GlobalFree(memory);
			}
			else
			{
				GlobalFree(memory);
			}
		}
	}
	CloseClipboard();
}

void CancelCut()
{
	if (!g.cut) return;
	g.cut = false;
	g.clipVersion += 1;
	// 剪贴板里那一份也改回"复制"：从别的程序粘过去时同样不会把源文件搬走。
	SetClipboardDropEffect(DROPEFFECT_COPY);
	SetStatus(L"已取消剪切");
	if (g.hwnd) InvalidateAll();
}

std::vector<std::wstring> ClipboardFileList()
{
	std::vector<std::wstring> paths;
	if (!OpenClipboard(g.hwnd)) return paths;
	HANDLE data = GetClipboardData(CF_HDROP);
	if (data)
	{
		HDROP drop = (HDROP)data;
		UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
		for (UINT i = 0; i < count; ++i)
		{
			UINT length = DragQueryFileW(drop, i, nullptr, 0);
			std::wstring path(length + 1, L'\0');
			DragQueryFileW(drop, i, &path[0], length + 1);
			path.resize(length);
			paths.push_back(path);
		}
	}
	CloseClipboard();
	return paths;
}

void CopySelection(bool cut)
{
	std::vector<std::wstring> paths = SelectedPaths();
	if (paths.empty()) return;
	g.clip = paths;
	g.cut = cut;
	g.clipVersion += 1;
	SetFileClipboard(paths, cut);
	SetStatus(cut ? L"已剪切" : L"已复制");
	if (g.hwnd) InvalidateAll();
}

// 剪贴板里写的是 DROPEFFECT_MOVE 就说明来源按了"剪切"（资源管理器、7-Zip、我们自己的剪切都写这一格）。
// 以前只认 `g.cut && paths == g.clip`，于是从资源管理器剪过来的东西被当成复制：粘完源还在（第 182 条）。
static bool ClipboardPrefersMove()
{
	UINT format = RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
	if (!format) return false;
	if (!OpenClipboard(g.hwnd)) return false;
	bool move = false;
	if (HANDLE data = GetClipboardData(format))
	{
		if (DWORD* value = (DWORD*)GlobalLock(data))
		{
			move = (*value & DROPEFFECT_MOVE) != 0;
			GlobalUnlock(data);
		}
	}
	CloseClipboard();
	return move;
}

void PasteClipboard()
{
	std::vector<std::wstring> paths = ClipboardFileList();
	if (paths.empty())
	{
		// 剪贴板里没有文件，但有图片（浏览器"复制图像"、截图、聊天软件）：落成 PNG。
		if (PasteClipboardImage()) return;
		SetStatus(L"剪贴板里没有文件", true);
		return;
	}
	if (IsDrivesPath(g.path))
	{
		SetStatus(L"驱动器页不能粘贴", true);
		return;
	}

	// 剪切来源有两种：我们自己剪的（`g.cut` + 清单一致），或者别的程序剪的
	// （资源管理器 Ctrl+X → CFSTR_PREFERREDDROPEFFECT = DROPEFFECT_MOVE）。
	// 只认前者的话，从资源管理器剪过来的东西会被当成复制，粘完源文件还在（第 182 条）。
	bool cut = (g.cut && paths == g.clip) || ClipboardPrefersMove();

	// 逐条算目标。同目录粘贴在资源管理器里是"复制出一份副本"：Ctrl+X、Esc 取消剪切、
	// 再 Ctrl+V，落在原目录时必须改名复制，不能拿"自己"当目标再报冲突失败（第 118 条）。
	std::vector<std::wstring> sources;
	std::vector<std::wstring> destinations;
	std::vector<bool> freeFlags;
	std::vector<bool> dirFlags;
	std::vector<std::wstring> newNames;
	int skipped = 0;
	for (const std::wstring& path : paths)
	{
		std::wstring leaf = LeafLabel(path);
		std::wstring destination = JoinPath(g.path, leaf);
		if (cut && SamePathText(path, destination))
		{
			// 剪切后原地粘贴：源就是目标，什么都不用做（资源管理器同样不动手）。
			++skipped;
			continue;
		}
		std::wstring newName;
		if (!cut && PathExists(destination))
		{
			newName = UniqueCopyName(g.path, leaf);
			destination = JoinPath(g.path, newName);
		}
		sources.push_back(path);
		destinations.push_back(destination);
		freeFlags.push_back(!PathExists(destination));
		dirFlags.push_back(IsDirectory(path));
		newNames.push_back(newName);
	}
	if (sources.empty())
	{
		SetStatus(skipped > 0 ? L"源和目标在同一目录，无需粘贴" : L"没有可粘贴的项", skipped == 0);
		return;
	}

	ShellOpJob* job = new ShellOpJob();
	job->kind = cut ? ShellOpMove : ShellOpCopy;
	job->folder = g.path;
	job->fromPaste = true;
	job->cut = cut;
	job->paths = sources;
	job->destinations = destinations;
	job->destinationFree = freeFlags;
	job->sourceDirs = dirFlags;
	job->newNames = newNames;
	// 落盘在后台线程；完成后的选中、剪贴状态、状态栏回执都在 HandleShellOpMessage 里。
	StartShellOp(job);
}

