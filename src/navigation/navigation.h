#pragma once
#include "core/model.h"
#include "filesystem/filesystem.h"

Tab* CurrentTab();
void SetStatus(const std::wstring& text, bool error = false);
void ClearStatus();

// 当前标签是否锁定路径。
bool PathLocked();
// force=true 时忽略路径锁（切标签、关闭标签这类内部切换用）。
bool NavigateTo(const std::wstring& path, bool record, bool force = false);
void GoBack();
void GoForward();
// 绘制按钮用：这个栈里有没有"跳过去真的会换一处地方"的记录。
// 只看路径/搜索词，不碰磁盘：栈里有记录但不等于"点一下会动"。
bool HasHistoryTarget(const std::vector<HistoryEntry>& stack);
// 栈顶往下第一条"与当前位置不等价"的记录（不碰磁盘，供提示文字与按钮状态共用）。
bool NextHistoryTarget(const std::vector<HistoryEntry>& stack, HistoryEntry& out);
void GoUp();
// identity 非空时直接复用调用方取好的目录身份，避免一次导航多开一次句柄。
void Refresh(bool fromNavigation = false, bool preserveScroll = false, bool keepEntries = false,
	const DirIdentity* identity = nullptr);
void RefreshIcons();

// remark 非空时给新标签写上备注（画在标签名前面）："打开常用位置"就是这样，
// 标签显示成 "<备注> <文件夹名>"（如 "桌面 Desktop"），第 164 条。
void AddTab(const std::wstring& path, bool select, const std::wstring& remark = std::wstring());
void CloseTab(int index);
void SwitchTab(int index);
void SeedTabs();
void PruneMissingTabs();
// 启动后第一次扫描回来时清一次返回/前进栈里的死目录（进程内只做一次）。
// 放在扫描之后：那时进程已经跑热，且只挑"确实不是目录"的条目，离线盘与盘符视图都留着。
void PruneDeadHistoryOnce();
std::wstring DefaultTabPath();

void SaveSession();
void SaveSessionAsync();
void LoadSession();

void RebuildVisible();
// 扫描结果回来后按目录内容决定是否切大图标（手动值优先）。
void ApplyAutoMediaView();
// 把"切标签时记下的现场"落到刚建好的列表上；返回是否还原了滚动位置。
bool ApplyPendingTabRestore();
void ScheduleSearch();
// 搜索开始/结束时各算一次位置变化，压一条历史（与资源管理器一致：
// 搜索本身进历史，"搜索→清空"能后退回搜索结果）。
void PushSearchHistoryState();
void RunScheduledSearch();
// 把一批搜索结果摆成搜索视图（搜索结果回来、或贴搜索备忘时共用）。
void ApplySearchEntries(std::vector<Entry>&& entries);
// 目录内容变了：内存里的搜索备忘全部作废（不落盘，只活在本次运行里）。
void ForgetSearchMemo();
int EntryFromVisible(int visibleIndex);
int VisibleAt(int entryIndex);
int SelectedCount();
uint64_t SelectedBytes();
bool IsSelected(int entryIndex);
void SelectSingle(int entryIndex);
void ToggleSelect(int entryIndex);
void SelectRange(int entryIndex);
void SelectAll();
void ClearSelection();
void MoveLead(int delta);
