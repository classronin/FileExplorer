#include "platform/platform.h"
#include "core/model.h"
#include "vendor/qr_code.h"

#include <cstring>

HBITMAP CreateQrBitmap()
{
	BITMAPINFO info{};
	info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	info.bmiHeader.biWidth = ClassRonin::QRCode::Width;
	info.bmiHeader.biHeight = ClassRonin::QRCode::Height;
	info.bmiHeader.biPlanes = 1;
	info.bmiHeader.biBitCount = 24;
	info.bmiHeader.biCompression = BI_RGB;

	void* bits = nullptr;
	HBITMAP bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
	if (!bitmap || !bits) return nullptr;

	const int stride = ((ClassRonin::QRCode::Width * 24 + 31) / 32) * 4;
	if (!ClassRonin::QRCode::Decode((std::uint8_t*)bits, stride,
		ClassRonin::QRCode::PixelFormat::Bgr24, ClassRonin::QRCode::RowOrder::BottomUp))
	{
		DeleteObject(bitmap);
		return nullptr;
	}
	return bitmap;
}

// ---------------------------------------------------------------------------
//  Double buffer
// ---------------------------------------------------------------------------
