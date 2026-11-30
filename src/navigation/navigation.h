#pragma once
#include "core/model.h"

Tab* CurrentTab();
void SetStatus(const std::wstring& text, bool error = false);
void ClearStatus();

// 当前标签是否锁定路径。
bool PathLocked();
// force=true 时忽略路径锁（切标签、关闭标签这类内部切换用）。
bool NavigateTo(const std::wstring& path, bool record, bool force = false);
void GoBack();
void GoForward();
void GoUp();
void Refresh(bool fromNavigation = false, bool preserveScroll = false, bool keepEntries = false);
void RefreshIcons();

void AddTab(const std::wstring& path, bool select);
void CloseTab(int index);
void SwitchTab(int index);
void SeedTabs();
void PruneMissingTabs();
std::wstring DefaultTabPath();

void SaveSession();
void SaveSessionAsync();
void LoadSession();

void RebuildVisible();
// 扫描结果回来后按目录内容决定是否切大图标（手动值优先）。
void ApplyAutoMediaView();
void ScheduleSearch();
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
