#include "shell/drag_source.h"
#include "filesystem/filesystem.h"

#include <shlobj.h>
#include <shobjidl.h>

#include <cstring>
#include <vector>

// 从 HICON 取出带 alpha 的位图，避免用色键生成拖影时留下方形底或彩色描边。
static HBITMAP IconBitmap(HICON icon, int& width, int& height)
{
	width = 0;
	height = 0;
	ICONINFO info{};
	if (!GetIconInfo(icon, &info)) return nullptr;

	HBITMAP result = nullptr;
	BITMAP color{};
	HDC dc = nullptr;
	if (info.hbmColor && GetObjectW(info.hbmColor, sizeof(color), &color) &&
		color.bmWidth > 0 && color.bmHeight > 0)
	{
		width = color.bmWidth;
		height = color.bmHeight;

		BITMAPINFO bmi{};
		bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
		bmi.bmiHeader.biWidth = width;
		bmi.bmiHeader.biHeight = -height;
		bmi.bmiHeader.biPlanes = 1;
		bmi.bmiHeader.biBitCount = 32;
		bmi.bmiHeader.biCompression = BI_RGB;

		std::vector<uint32_t> pixels((size_t)width * height, 0);
		dc = CreateCompatibleDC(nullptr);
		if (dc && GetDIBits(dc, info.hbmColor, 0, (UINT)height, pixels.data(), &bmi, DIB_RGB_COLORS))
		{
			bool hasAlpha = false;
			for (uint32_t pixel : pixels)
			{
				if ((pixel >> 24) != 0)
				{
					hasAlpha = true;
					break;
				}
			}

			bool maskApplied = false;
			if (!hasAlpha && info.hbmMask)
			{
				BITMAP mask{};
				if (GetObjectW(info.hbmMask, sizeof(mask), &mask))
				{
					int stride = ((width + 31) / 32) * 4;
					std::vector<uint8_t> bits((size_t)stride * height, 0);
					BITMAPINFO maskInfo{};
					maskInfo.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
					maskInfo.bmiHeader.biWidth = width;
					maskInfo.bmiHeader.biHeight = -height;
					maskInfo.bmiHeader.biPlanes = 1;
					maskInfo.bmiHeader.biBitCount = 1;
					maskInfo.bmiHeader.biCompression = BI_RGB;
					if (GetDIBits(dc, info.hbmMask, 0, (UINT)height, bits.data(), &maskInfo, DIB_RGB_COLORS))
					{
						maskApplied = true;
						for (int y = 0; y < height; ++y)
						{
							for (int x = 0; x < width; ++x)
							{
								bool transparent = (bits[(size_t)y * stride + x / 8] & (0x80 >> (x % 8))) != 0;
								uint32_t& pixel = pixels[(size_t)y * width + x];
								pixel = transparent ? (pixel & 0x00FFFFFF) : (pixel | 0xFF000000);
							}
						}
					}
				}
			}

			// 没有 alpha 也没有掩码时，至少保留非黑色画布内容。
			if (!hasAlpha && !maskApplied)
			{
				for (uint32_t& pixel : pixels)
				{
					if ((pixel & 0x00FFFFFF) != 0) pixel |= 0xFF000000;
				}
			}

			void* bits = nullptr;
			HDC out = CreateCompatibleDC(nullptr);
			if (out)
			{
				HBITMAP bitmap = CreateDIBSection(out, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
				if (bitmap && bits)
				{
					memcpy(bits, pixels.data(), pixels.size() * sizeof(uint32_t));
					result = bitmap;
				}
				else if (bitmap)
				{
					DeleteObject(bitmap);
				}
				DeleteDC(out);
			}
		}
	}

	if (dc) DeleteDC(dc);
	if (info.hbmColor) DeleteObject(info.hbmColor);
	if (info.hbmMask) DeleteObject(info.hbmMask);
	return result;
}

// 向 Shell 要一张真缩略图（不带 SIIGBF_ICONONLY，就拿不到图标冒充预览）。
// 资源管理器拖图片、拖视频、拖文件夹时，拖影就是这张图；只有拿不到才退回文件图标。
// 返回 32bpp 带 alpha 的位图，调用方负责 DeleteObject。
static HBITMAP ShellThumbBitmap(const std::wstring& path, int longEdge)
{
	IShellItem* item = nullptr;
	if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item))) || !item)
		return nullptr;

	HBITMAP bitmap = nullptr;
	IShellItemImageFactory* factory = nullptr;
	if (SUCCEEDED(item->QueryInterface(IID_PPV_ARGS(&factory))) && factory)
	{
		SIZE size{ longEdge, longEdge };
		// BIGGERSIZEOK：壳手里只有更大的图时允许它给大的，缩放到拖影大小由我们自己来。
		factory->GetImage(size, SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK, &bitmap);
		factory->Release();
	}
	item->Release();
	return bitmap;
}


// 把 Shell 缩略图整理成"能直接交给 IDragSourceHelper"的位图。
// 两件事必须做对，否则拖影会发白或发黑：
//   1. Shell 的缩略图是**预乘 alpha**，而 InitializeFromBitmap 会再做一次 RGB 乘法
//      （文档原话："always pass a bitmap without premultiplied alpha blending…
//        this method will multiply it again, doubling the resulting alpha value"，
//        sdk-api shobjidl_core/nf-shobjidl_core-idragsourcehelper-initializefrombitmap.md）。
//      所以先把 RGB 除回 alpha。
//   2. 长边超过目标就缩到目标（HALFTONE），免得一个 4K 图的拖影盖住半个屏幕。
// 返回自己拥有的 DIBSection，调用方 DeleteObject。
static HBITMAP PrepareDragBitmap(HBITMAP source, int longEdge, int& width, int& height)
{
	width = 0;
	height = 0;
	BITMAP info{};
	if (!source || !GetObjectW(source, sizeof(info), &info) || info.bmWidth <= 0 || info.bmHeight <= 0)
		return nullptr;

	int sourceLong = info.bmWidth > info.bmHeight ? info.bmWidth : info.bmHeight;
	int targetLong = longEdge > 0 ? longEdge : sourceLong;
	int w = info.bmWidth;
	int h = info.bmHeight;
	if (targetLong < sourceLong)
	{
		w = (std::max)(1, MulDiv(info.bmWidth, targetLong, sourceLong));
		h = (std::max)(1, MulDiv(info.bmHeight, targetLong, sourceLong));
	}

	BITMAPINFO bmi{};
	bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	bmi.bmiHeader.biWidth = w;
	bmi.bmiHeader.biHeight = -h;      // 自上而下，和 Shell 给的像素序一致
	bmi.bmiHeader.biPlanes = 1;
	bmi.bmiHeader.biBitCount = 32;
	bmi.bmiHeader.biCompression = BI_RGB;

	HDC dc = CreateCompatibleDC(nullptr);
	if (!dc) return nullptr;
	void* bits = nullptr;
	HBITMAP result = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
	if (!result || !bits)
	{
		if (result) DeleteObject(result);
		DeleteDC(dc);
		return nullptr;
	}

	bool drawn = false;
	HDC src = CreateCompatibleDC(dc);
	HGDIOBJ oldSrc = src ? SelectObject(src, source) : nullptr;
	HGDIOBJ oldDst = SelectObject(dc, result);
	if (oldDst)
	{
		if (w == info.bmWidth && h == info.bmHeight)
		{
			// 同尺寸直接拷，别过一次混合（省一次舍入）。
			drawn = BitBlt(dc, 0, 0, w, h, src, 0, 0, SRCCOPY) != FALSE;
		}
		else
		{
			// 缩略图是预乘的，正好适合 AlphaBlend 的缩放；缩完再整体去预乘。
			SetStretchBltMode(dc, HALFTONE);
			SetBrushOrgEx(dc, 0, 0, nullptr);
			BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
			drawn = AlphaBlend(dc, 0, 0, w, h, src, 0, 0, info.bmWidth, info.bmHeight, blend) != FALSE;
		}
	}
	if (oldDst) SelectObject(dc, oldDst);
	if (oldSrc) SelectObject(src, oldSrc);
	if (src) DeleteDC(src);
	DeleteDC(dc);

	if (!drawn)
	{
		DeleteObject(result);
		return nullptr;
	}

	// 去预乘：RGB = RGB * 255 / A。A=0 的像素无所谓（拖影里它就是全透明）。
	uint32_t* pixels = (uint32_t*)bits;
	const size_t count = (size_t)w * h;
	for (size_t i = 0; i < count; ++i)
	{
		uint32_t pixel = pixels[i];
		uint32_t alpha = pixel >> 24;
		if (alpha == 0 || alpha == 255) continue;
		uint32_t r = (pixel >> 16) & 0xFF;
		uint32_t greenCh = (pixel >> 8) & 0xFF;
		uint32_t b = pixel & 0xFF;
		r = (std::min)(255u, r * 255u / alpha);
		greenCh = (std::min)(255u, greenCh * 255u / alpha);
		b = (std::min)(255u, b * 255u / alpha);
		pixels[i] = (alpha << 24) | (r << 16) | (greenCh << 8) | b;
	}

	width = w;
	height = h;
	return result;
}

static HBITMAP AttachDragImage(IDataObject* data, HWND hwnd, const std::wstring& path, int imagePx)
{
	(void)hwnd;
	int width = 0;
	int height = 0;
	HBITMAP bitmap = nullptr;

	if (imagePx > 0)
	{
		// 先问 Shell 要真缩略图（图片/视频/文件夹都有，普通文件没有）。
		// 这正是资源管理器拖图片时看到的那张图。
		HBITMAP thumb = ShellThumbBitmap(path, imagePx);
		if (thumb)
		{
			bitmap = PrepareDragBitmap(thumb, imagePx, width, height);
			DeleteObject(thumb);
		}
	}

	if (!bitmap)
	{
		// 没有缩略图（或这一项本来就是普通文件）：退回 32px 大图标，和以前一样。
		SHFILEINFOW info{};
		if (!SHGetFileInfoW(path.c_str(), 0, &info, sizeof(info), SHGFI_ICON | SHGFI_LARGEICON) || !info.hIcon)
			return nullptr;
		bitmap = IconBitmap(info.hIcon, width, height);
		DestroyIcon(info.hIcon);
	}
	if (!bitmap) return nullptr;

	SHDRAGIMAGE image{};
	// Shell 会按 32bpp alpha 合成；色键只用于兜住完全透明的边角。
	image.crColorKey = RGB(255, 0, 255);
	image.hbmpDragImage = bitmap;
	image.sizeDragImage.cx = width;
	image.sizeDragImage.cy = height;
	// 光标钉在拖影中心（Explorer 拖缩略图时也是中心跟手）。
	image.ptOffset.x = width / 2;
	image.ptOffset.y = height / 2;

	HRESULT hr = E_FAIL;
	IDragSourceHelper* helper = nullptr;
	if (SUCCEEDED(CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER,
		IID_PPV_ARGS(&helper))) && helper)
	{
		hr = helper->InitializeFromBitmap(&image, data);
		helper->Release();
	}
	if (FAILED(hr))
	{
		DeleteObject(bitmap);
		return nullptr;
	}
	return bitmap;
}

DWORD BeginFileDrag(HWND hwnd, const std::wstring& folder, const std::vector<std::wstring>& paths,
	const std::wstring& imagePath, int imagePx)
{
	if (!hwnd || folder.empty() || paths.empty()) return DROPEFFECT_NONE;

	PIDLIST_ABSOLUTE folderPidl = nullptr;
	if (FAILED(SHParseDisplayName(folder.c_str(), nullptr, &folderPidl, 0, nullptr)) || !folderPidl)
		return DROPEFFECT_NONE;

	std::vector<PIDLIST_ABSOLUTE> absolute;
	absolute.reserve(paths.size());
	std::vector<PCUITEMID_CHILD> children;
	children.reserve(paths.size());
	for (const std::wstring& path : paths)
	{
		PIDLIST_ABSOLUTE pidl = nullptr;
		if (SUCCEEDED(SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr)))
		{
			absolute.push_back(pidl);
			children.push_back(ILFindLastID(pidl));
		}
	}

	IDataObject* data = nullptr;
	HRESULT hr = E_FAIL;
	if (!children.empty())
		hr = SHCreateDataObject(folderPidl, (UINT)children.size(), children.data(), nullptr,
			IID_PPV_ARGS(&data));

	CoTaskMemFree(folderPidl);
	for (PIDLIST_ABSOLUTE pidl : absolute) CoTaskMemFree(pidl);
	if (FAILED(hr) || !data) return DROPEFFECT_NONE;

	HBITMAP dragImage = AttachDragImage(data, hwnd, imagePath.empty() ? paths.front() : imagePath, imagePx);

	DWORD effect = DROPEFFECT_NONE;
	SHDoDragDrop(hwnd, data, nullptr, DROPEFFECT_COPY | DROPEFFECT_MOVE, &effect);
	if (dragImage) DeleteObject(dragImage);
	data->Release();
	return effect;
}
