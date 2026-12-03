#pragma once

#include <windows.h>
#include <string>
#include <vector>

// 以 Shell 数据对象发起 OLE 拖放，返回 DROPEFFECT_*。
// imagePath 为空时用首个路径生成拖影；多选时应传入鼠标按下的那一项。
// imagePx 是拖影想要的长边像素（0 = 用大图标）：给了就先向 Shell 要缩略图，
// 拿不到才退回文件图标——资源管理器拖图片时拖影就是那张缩略图。
DWORD BeginFileDrag(HWND hwnd, const std::wstring& folder, const std::vector<std::wstring>& paths,
	const std::wstring& imagePath = std::wstring(), int imagePx = 0);
