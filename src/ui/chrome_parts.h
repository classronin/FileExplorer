#pragma once

#include "core/model.h"

void DrawTitle(HDC dc);
void DrawMenuBar(HDC dc);
void DrawToolbar(HDC dc);
void DrawSidebar(HDC dc);
void DrawStatus(HDC dc);
void DrawChromeTop(HDC dc);
void DrawSplitterBar(HDC dc);

void DrawLock(HDC dc, RECT box, COLORREF color);
// 方向：0=左 "<"、1=右 ">"、2=上 "^"、3=下 "∨"（侧栏展开态用 3，第 171 条）。
void DrawChevron(HDC dc, RECT box, int direction, COLORREF color, bool enabled);
void DrawWindowGlyph(HDC dc, RECT box, int kind, COLORREF color);
