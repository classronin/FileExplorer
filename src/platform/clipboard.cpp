#include "platform/platform.h"
#include "core/model.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

std::wstring GetClipboardText()
{
	std::wstring result;
	if (!OpenClipboard(g.hwnd)) return result;
	HANDLE data = GetClipboardData(CF_UNICODETEXT);
	if (data)
	{
		const wchar_t* text = (const wchar_t*)GlobalLock(data);
		if (text)
		{
			result = text;
			GlobalUnlock(data);
		}
	}
	CloseClipboard();
	return result;
}

void SetClipboardText(const std::wstring& text)
{
	if (!OpenClipboard(g.hwnd)) return;
	EmptyClipboard();
	SIZE_T bytes = (text.size() + 1) * sizeof(wchar_t);
	HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
	if (memory)
	{
		void* target = GlobalLock(memory);
		if (target)
		{
			memcpy(target, text.c_str(), bytes);
			GlobalUnlock(memory);
			SetClipboardData(CF_UNICODETEXT, memory);
		}
	}
	CloseClipboard();
}
