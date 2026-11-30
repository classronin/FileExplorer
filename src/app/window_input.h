#pragma once

#include "core/model.h"

int WindowDpi(HWND hwnd);
void HandleMouseMove(HWND hwnd, POINT pt, bool leftDown);
void HandleLeftDown(HWND hwnd, POINT pt);
void HandleLeftUp(HWND hwnd, POINT pt);
void TickMarquee(HWND hwnd);
void HandleRightDown(HWND hwnd, POINT pt);
bool HandleShortcut(HWND hwnd, WPARAM key, bool ctrl, bool shift);
