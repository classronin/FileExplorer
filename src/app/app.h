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
// 拖放落盘之后记一条撤销记录（move = true 走整批移动，false 走复制）。
void RecordDropHistory(bool move, const std::vector<std::wstring>& sources,
	const std::vector<std::wstring>& destinations);

// ---------------------------------------------------------------------------
//  整批文件操作（删除/移动/复制）
//  同步做会卡住消息泵：大目录删除时窗口既不重画也不响应，目录变更通知又在
//  SHELL 自己的消息泵里插进来触发整页重扫，最后表现为"假死"。所以统一丢到
//  后台 STA 线程去跑（IFileOperation 官方文档写明只允许 STA，MTA 必须退回
//  SHFileOperation），完成后再 PostMessage 回 UI 线程收尾。
//  出处：MicrosoftDocs/sdk-api nn-shobjidl_core-ifileoperation.md
//  "IFileOperation can only be applied in a single-threaded apartment (STA)"。
// ---------------------------------------------------------------------------
// 路径：删除先走"自己写回收站"的快路（platform/recycle_bin.cpp），快路收不了的
// 才交回 Windows 自己的窗口（file_ops.cpp 的 DeleteWithShellWindow）；
// 后台作业负责移动/复制（静默、无弹框）与删除快路。
enum ShellOpKind
{
	ShellOpMove = 2,
	ShellOpCopy = 3,
};

struct ShellOpJob
{
	int kind = ShellOpCopy;
	std::wstring folder;                    // 目标目录
	std::vector<std::wstring> paths;        // 源
	std::vector<std::wstring> destinations; // 每条算好的目标全路径
	std::vector<bool> destinationFree;      // 落盘前目标是否不存在（撤销/选中用）
	std::vector<bool> sourceDirs;
	std::vector<std::wstring> newNames;     // 复制时改用的新名字（空=沿用原名）
	bool fromPaste = false;                 // 粘贴发起：完成后要处理剪贴状态与自动选中
	bool cut = false;
	// 后台线程填写
	bool ok = false;
	bool aborted = false;
	std::vector<std::wstring> failed;       // 落盘后仍然不存在的那几条（源路径），用于如实报名字
};

bool StartShellOp(ShellOpJob* job);
void HandleShellOpMessage(LPARAM lParam);

// 删除快路（自己写 $Recycle.Bin）跑完的结果：后台线程填，PostMessage(kMsgFastRecycle) 收尾。
struct FastRecycleJob
{
	std::vector<std::wstring> requested;   // 这次要删的全部（事后对账用）
	std::vector<std::wstring> recycled;    // 已经进回收站的
	std::vector<std::wstring> fallback;    // 快路不适用，交回 Windows 引擎的
};
void HandleFastRecycleMessage(LPARAM lParam);
void HandleUndoDone(LPARAM lParam);
// 同目录粘贴/复制时的改名候选：Windows 资源管理器中文版用 "名字 - 副本.ext"。
std::wstring UniqueCopyName(const std::wstring& folder, const std::wstring& leaf);
// 拖入的图片链接下载完成（drop_target.cpp）。
void HandleDropDownloadMessage(LPARAM lParam);
// Ctrl+X 之后按 Esc / F5 撤销"剪切"态（和资源管理器一致：剪贴板改回复制语义）。
void CancelCut();

void CopySelection(bool cut);
void PasteClipboard();
bool DropPathsIntoFolder(const std::vector<std::wstring>& paths, const std::wstring& folder, bool move);
void ShowProperties();
void UndoLast();
void RedoLast();
bool DoRename(int entryIndex, const std::wstring& newName);
bool DoNewFolder(const std::wstring& name);
// 新建 Markdown 文档：建 "<名字>.md" 空文件，返回落地的全路径。
bool DoNewMarkdown(std::wstring& createdPath);
// 给第 entryIndex 项在当前目录建快捷方式：名字 "<名> - 快捷方式.lnk"（文件先去扩展名），
// 记撤销 kind 8（撤销=删 .lnk，重做=按记下的目标重建），第 162 条。
bool DoCreateShortcut(int entryIndex);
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
// remark：新标签自带的备注（"打开常用位置"用它写子菜单名，第 164 条）。
void OpenPathInNewTab(const std::wstring& path, bool isDir, const std::wstring& remark = std::wstring());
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
// 把一张图片设成桌面背景：SystemParametersInfoW(SPI_SETDESKWALLPAPER)（第 165 条）。
bool SetDesktopWallpaperFromFile(const std::wstring& path);
// 这张图能不能当壁纸：只认系统壁纸管线吃得下的扩展名（第 165 条）。
bool CanSetAsWallpaper(const std::wstring& name);
// 7-Zip：只拼命令、起 7zG.exe，界面/进度/覆盖冲突由 7-Zip 自己的窗口负责。
bool ArchiveGuiReady();
bool ArchiveFmReady();
bool ArchiveCanExtract(const std::wstring& name);
std::wstring ArchiveExtractFolderName(const std::wstring& name);
std::wstring ArchiveAddBaseName(const std::wstring& path, bool isDir);
void ArchiveOpen(const std::wstring& path);
void ArchiveExtractTo(const std::wstring& path);
// 多选"添加到压缩包…"（第 182 条）：folder 是这些条目所在的目录，names 是条目名；单选也走这条。
void ArchiveAddSelection(const std::wstring& folder, const std::vector<std::wstring>& names);
// 终端（第 184 条）：kind 0 = cmd，1 = PowerShell，2 = pwsh；都按名字从 PATH 里找。
const wchar_t* TerminalExeName(int kind);
const wchar_t* TerminalLabel(int kind);
void OpenTerminal(int kind);
// 按名字在 PATH 里找一个可执行文件（SearchPathW 语义），找到给完整路径（第 186 条）。
bool ResolveOnPath(const wchar_t* exe, std::wstring& full);
// 在终端里执行一行命令（`uv python list` 这种），窗口留着看输出。
bool RunInConsole(const std::wstring& commandLine, const std::wstring& workDir);

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
int WindowDpiFallback();

std::vector<std::wstring> SelectedPaths();
