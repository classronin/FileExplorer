#pragma once
#include <windows.h>
#include <string>

// 侧栏操作符（第 170 条）。对应 Blender 的 `wmOperatorType::exec`：
// 只接收**已经解析好的目标**——第几个标签、第几个分组、哪个目录、菜单锚点矩形。
// 这里不做坐标命中、不读键盘鼠标、不判断按下还是抬起；那些是处理器（sidebar_input.cpp）的事。
// 好处是同一个动作既可以从鼠标来、从键盘来、从菜单命令来，行为只有一份。
namespace SidebarOps
{
void ToggleGroup(int group);
// 打开子文件夹。语义照 `Koimsurai/Arke` 的 `workspace/tabs.rs` open_clicked：
// 裸点击是"当前标签进这个目录"，按住 Ctrl 才在旁边开新标签。
void OpenFolder(int ownerTab, const std::wstring& folder, bool openInNewTab);
void ToggleExpand(int tab);
// 展开 / 收起一个目录节点（第 171 条）：任意层，按路径走。
void ToggleDir(const std::wstring& path);
void CloseTabAt(int tab);
// 点标签自己的行。返回 true 表示这次按下要记成"待拖动"。
// 在当前标签上、且正看着它根目录里的子目录时，这一下是"回到根目录"，不开始拖动（模型 B）。
bool ActivateTab(int tab);
void BeginTabPress(int tab, POINT pt, HWND hwnd);
void CancelTabPress();
// 按下后移动：越过系统拖动阈值才起幽灵框（SM_CXDRAG / SM_CYDRAG）。
void TabPressMove(HWND hwnd, POINT pt);
void DragTab(HWND hwnd, POINT pt);
// 抬手收尾。返回 true 表示这一下有侧栏自己的状态要收（拖动/按下）。
bool EndTabPress(HWND hwnd, POINT pt);

void BeginScrollDrag(POINT pt, HWND hwnd);
void DragScroll(POINT pt);
bool EndScrollDrag(HWND hwnd, POINT pt);

void Wheel(int delta, POINT pt);

void MenuGroup(int group, const RECT& anchor);
void MenuTab(int tab, const RECT& anchor);
void MenuBlank(const RECT& anchor);
}
