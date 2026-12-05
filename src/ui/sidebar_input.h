#pragma once
#include <windows.h>
#include <string>

// 侧栏输入层（第 170 条）。
// 这里只有两样东西：**命中**（光标压在哪一行/哪个部件）和**处理器**（谁关心哪种事件）。
// 命中不做动作，处理器不做几何；动作全部落到 sidebar_ops.cpp 的操作符上。
// 窗口层（window_input.cpp / application.cpp）不再出现一处 Sidebar* 的坐标判断。
enum SidebarHitKind
{
	SidebarHitNone = 0,
	SidebarHitScroll,     // 面板滚动条（含滑块/轨道）
	SidebarHitGroup,      // 分组头
	SidebarHitFolder,     // 子文件夹行
	SidebarHitExpand,     // 展开箭头（标签行 = 根目录，目录行 = 那个目录）
	SidebarHitNode,       // 目录行（标签展开出来的某一层）
	SidebarHitTab,        // 标签行
	SidebarHitTabClose,   // 标签行右端的关闭叉
	SidebarHitBlank,      // 面板内的空白
};

struct SidebarHit
{
	SidebarHitKind kind = SidebarHitNone;
	int index = -1;              // Group/Tab/TabClose/Expand/Folder 用：分组或标签下标
	std::wstring folder;         // Folder/Node/Expand(目录行) 用：完整目录路径
	RECT row{ 0, 0, 0, 0 };      // 命中行的矩形（菜单锚点）；空白处是点矩形
};

SidebarHit SidebarHitAt(POINT pt);

// 把侧栏的处理器挂到 UiDispatch 的链上。进程启动时调一次（main.cpp）。
void SidebarRegisterHandlers();
