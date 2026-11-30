#pragma once

#include "core/model.h"

int FrameEdgeAt(HWND hwnd, POINT pt);
bool FrameResizing();
void FrameBeginResize(HWND hwnd, POINT pt, int edge);
void FrameUpdateResize(POINT pt);
void FrameEndResize(HWND hwnd);
void FrameCancelResize();
