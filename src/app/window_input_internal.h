#pragma once
#include "core/model.h"

// 框选状态机单独放在 marquee.cpp，鼠标事件仍由 window_input.cpp 分发。
void StartMarquee(HWND hwnd, POINT pt, bool add);
void UpdateMarquee(HWND hwnd, POINT pt);
void EndMarquee(HWND hwnd);

// 标签拖动在 tab_drag.cpp。指针越过系统拖动阈值才算开始拖动（幽灵框那一刻才出现），
// 按住不动、单击都不显示幽灵。
void BeginTabDrag(HWND hwnd, POINT pt, int tab);
void MoveTabDrag(HWND hwnd, POINT pt);
void FinishTabDrag(HWND hwnd);
