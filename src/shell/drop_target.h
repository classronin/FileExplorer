#pragma once

#include <windows.h>

// 注册/注销主窗口的 OLE 拖放接收目标。
bool StartFileDropTarget(HWND hwnd);
void StopFileDropTarget(HWND hwnd);
