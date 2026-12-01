#pragma once
#include "core/model.h"

void RunCommand(int command);
void OpenEntry(int entryIndex);
// 用 Shell 打开一条路径（文件/文件夹通用）：短路径照旧走 ShellExecuteW，
// 长路径由 file_ops.cpp 内部换乘 Shell 条目的默认动词。
void OpenPathShell(const std::wstring& path);
// 打开某条路径的"属性"对话框；长路径换乘 Shell 条目，短路径仍走 ShellExecuteEx。
void ShowPropertiesForPath(const std::wstring& path);
void SubmitAddress();
void DeleteSelection();
void DeletePathsToRecycle(const std::vector<std::wstring>& paths);
void CopySelection(bool cut);
void PasteClipboard();
bool DropPathsIntoFolder(const std::vector<std::wstring>& paths, const std::wstring& folder, bool move);
void ShowProperties();
void UndoLast();
void RedoLast();
bool DoRename(int entryIndex, const std::wstring& newName);
bool DoNewFolder(const std::wstring& name);
void DrawAll(HDC dc);
// 光标闪烁表跟着焦点走：有输入焦点才挂 530ms 表，失焦立即摘掉。
// 出处：Scintilla Editor.cxx:1470-1483 的 ShowCaretAtCurrentPosition() 只在 hasFocus 时
// FineTickerStart(TickReason::caret)，否则 FineTickerCancel；MS Learn "Using Carets" 同理，
// WM_KILLFOCUS 就 DestroyCaret。没有输入框时每秒空转两次消息泵属于纯浪费。
void SyncCaretTimer();
// 分窗：主窗口只创建子窗口、算布局，自己不画像素。
void CreatePanes(HWND hwnd);
void LayoutPanes();
// 自绘最大化：直接 SetWindowPos 到工作区，绕开系统的最大化动画（否则会二次闪）。
void ToggleMaximize(HWND hwnd);
void ApplyPointSize(int delta);
void CycleFont(int delta);
void SetTheme(bool dark);
void SetThemeMode(int mode);
// 右键"打开新标签"：目录在本目录开新标签；文件开它所在目录的新标签并选中它。
void OpenSelectionInNewTab();
// 同上，但目标由调用方给定（右键菜单打开时就算好，避免点击时选中状态已变）。
void OpenPathInNewTab(const std::wstring& path, bool isDir);
// "在新标签里"会落在哪个目录（目录=它自己，文件=它所在目录）。
bool NewTabTargetDir(const std::wstring& path, bool isDir, std::wstring& dir);
// 交给系统资源管理器：文件=父目录并选中它，目录=打开目录，多选=当前目录。
void OpenInSystemExplorer();
// 打开方式：按扩展名记的自建关联表（不写系统注册表）。
std::wstring OpenWithExtForEntry(int entryIndex);
std::vector<int> OpenWithAppsFor(const std::wstring& ext);
void LaunchWithApp(int appIndex, const std::wstring& path);
bool AddOpenWithApp(const std::wstring& ext, HWND owner);
void RemoveOpenWithApp(int appIndex);
// 7-Zip：只拼命令、起 7zG.exe，界面/进度/覆盖冲突由 7-Zip 自己的窗口负责。
bool ArchiveGuiReady();
bool ArchiveFmReady();
bool ArchiveCanExtract(const std::wstring& name);
std::wstring ArchiveExtractFolderName(const std::wstring& name);
std::wstring ArchiveAddBaseName(const std::wstring& path, bool isDir);
void ArchiveOpen(const std::wstring& path);
void ArchiveExtractTo(const std::wstring& path);
void ArchiveAddTo(const std::wstring& path, bool isDir);

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
int WindowDpiFallback();

std::vector<std::wstring> SelectedPaths();
