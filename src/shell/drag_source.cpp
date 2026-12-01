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

static HBITMAP AttachDragImage(IDataObject* data, HWND hwnd, const std::wstring& path)
{
	(void)hwnd;
	SHFILEINFOW info{};
	if (!SHGetFileInfoW(ApiPath(path).c_str(), 0, &info, sizeof(info), SHGFI_ICON | SHGFI_LARGEICON) || !info.hIcon)
		return nullptr;

	int width = 0;
	int height = 0;
	HBITMAP bitmap = IconBitmap(info.hIcon, width, height);
	DestroyIcon(info.hIcon);
	if (!bitmap) return nullptr;

	SHDRAGIMAGE image{};
	// Shell 会按 32bpp alpha 合成；色键只用于兜住完全透明的边角。
	image.crColorKey = RGB(255, 0, 255);
	image.hbmpDragImage = bitmap;
	image.sizeDragImage.cx = width;
	image.sizeDragImage.cy = height;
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
	const std::wstring& imagePath)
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

	HBITMAP dragImage = AttachDragImage(data, hwnd, imagePath.empty() ? paths.front() : imagePath);

	DWORD effect = DROPEFFECT_NONE;
	SHDoDragDrop(hwnd, data, nullptr, DROPEFFECT_COPY | DROPEFFECT_MOVE, &effect);
	if (dragImage) DeleteObject(dragImage);
	data->Release();
	return effect;
}
