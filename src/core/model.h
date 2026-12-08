#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <commctrl.h>
#include <commoncontrols.h>

#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "imm32.lib")
#pragma comment(lib, "msimg32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

constexpr wchar_t kMainClass[] = L"FileExplorerMainWindow";
constexpr wchar_t kAppDataDir[] = L"FileExplorer.data";
// 窗口标题固定成一个常量：以前每次导航都 SetWindowTextW(路径)，
// 会牵动系统重画标题栏/任务栏按钮文字，纯属白费 CPU。路径由地址栏显示。
constexpr wchar_t kAppTitle[] = L"FileExplorer";
// "驱动器"是自制的虚拟目录，不落在真实文件系统上。
// 用 :: 开头，任何真实路径都不可能长这样，判断代价是零。
constexpr wchar_t kDrivesPath[] = L"::drives";
constexpr wchar_t kDrivesLabel[] = L"驱动器";
inline bool IsDrivesPath(const std::wstring& path) { return path == kDrivesPath; }

constexpr UINT kMsgScan = WM_APP + 1;
constexpr UINT kMsgThumb = WM_APP + 2;
constexpr UINT kMsgShell = WM_APP + 3;
constexpr UINT kMsgSearch = WM_APP + 4;
constexpr UINT kMsgDirChange = WM_APP + 5;
constexpr UINT kMsgDimension = WM_APP + 6;
constexpr UINT kMsgFolderSize = WM_APP + 7;
constexpr UINT kMsgArchive = WM_APP + 8;
// 后台文件操作（删除/移动/复制）完成：lParam = ShellOpJob*。
constexpr UINT kMsgFileOp = WM_APP + 9;
// 浏览器拖进来的图片下载完成：lParam = DropDownload*。
constexpr UINT kMsgDropDownload = WM_APP + 10;
// 自己把项移进回收站的那一路跑完：lParam = FastRecycleJob*。
constexpr UINT kMsgFastRecycle = WM_APP + 11;
constexpr UINT kMsgUndoDone = WM_APP + 12;

constexpr UINT_PTR kTimerCaret = 1;
constexpr UINT_PTR kTimerWatch = 2;
constexpr UINT_PTR kTimerSearch = 3;
constexpr UINT_PTR kTimerMarquee = 4;
constexpr UINT_PTR kTimerDirChange = 5;
constexpr UINT_PTR kTimerResize = 6;
constexpr UINT_PTR kTimerTip = 7;

constexpr COLORREF kBrandOrange = RGB(242, 126, 38);

enum ViewMode
{
	ViewLargeIcon = 0,
	ViewMediumIcon = 1,
	ViewList = 2,
	ViewDetails = 3,
	ViewExtraLarge = 4,
};

enum DetailsColumn
{
	DetailsName = 0,
	DetailsSize = 1,
	DetailsDate = 2,
	DetailsResolution = 3,
	DetailsDuration = 4,
	DetailsColumnCount = 5,
};

enum FocusTarget
{
	FocusNone = 0,
	FocusAddress = 1,
	FocusSearch = 2,
	FocusInline = 3,
};

enum Command
{
	CmdViewLarge = 1001,
	CmdViewMedium,
	CmdViewList,
	CmdViewDetails,
	CmdViewExtraLarge,
	CmdRefresh,
	CmdThemeLight,
	CmdThemeDark,
	CmdFontNext,
	CmdFontPrev,
	CmdPtInc,
	CmdPtDec,
	CmdAuthor,
	CmdOpen,
	CmdCopy,
	CmdCut,
	CmdPaste,
	CmdDelete,
	CmdRename,
	CmdNewFolder,
	// "新建 >" 里的 Markdown 文档（第 158 条）。快捷方式已按用户要求从"新建"里移除（第 159 条），
	// 第 162 条又以"选中项 -> 创建快捷方式"这个独立项回到一级菜单。
	CmdNewMarkdown,
	// 一级菜单"创建快捷方式"：给选中的那一项在当前目录建 .lnk（第 162 条）。
	CmdCreateShortcut,
	// 标签右键"打开常用位置 >"的六项，param = 0..5（桌面/文档/下载/图片/音乐/视频，第 163 条）。
	CmdOpenKnownFolder,
	// 图片右键"设置为桌面背景"（第 165 条）。
	CmdSetWallpaper,
	// 标签右键的分组四条（第 166 条）：新建分组 / 重命名分组 / 关闭分组 / 移入分组 > / 移出分组。
	// 分组不是标签：它没有路径，只占标签面板的一行，永远不成为当前标签。
	CmdNewGroup,
	CmdRenameGroup,
	CmdCloseGroup,
	CmdMoveToGroup,
	CmdUngroupTab,
	CmdProperties,
	CmdFolderProps,
	CmdSelectAll,
	CmdTabNew,
	CmdTabClose,
	CmdTabLock,
	CmdTabLockPath,
	// 右键标签"备注"：给这个标签写一段说明，显示在标签名前面，不改文件夹名。
	CmdTabRemark,
	CmdTabAddCurrent,
	CmdUndo,
	CmdRedo,
	CmdColSize,
	CmdColDate,
	CmdColResolution,
	CmdColDuration,
	// 右键"打开新标签"：目录原样开新标签，文件开它所在目录的新标签。
	CmdOpenNewTab,
	// 右键"在资源管理器中打开"：交给系统 explorer.exe，冷门/第三方动作在那里做。
	CmdOpenInExplorer,
	// 右键"打开方式 >"子菜单里的两条（第 159 条）。
	CmdOpenWithApp,
	CmdOpenWithAdd,
	// 右键 7-Zip 三条：打开压缩包 / 解压到 "xxx\" / 添加到压缩包…
	CmdArchiveOpen,
	CmdArchiveExtract,
	CmdArchiveAdd,
	// 工具栏"终端 v"下拉的三条（第 184/186 条）：选中即设为默认并立刻开一个终端。
	CmdTerminalCmd,
	CmdTerminalPowerShell,
	CmdTerminalPwsh,
};

struct Entry
{
	std::wstring name;
	std::wstring path;
	std::wstring display;
	bool isDir = false;
	// mklink 出来的联接点/符号链接（只认这两种 reparse tag，不含 OneDrive 占位符）：
	// 图标要带左下角箭头，所以不能和普通目录共用同一个 <dir> 图标键。
	bool link = false;
	uint64_t size = 0;
	FILETIME mtime{};
	int imageW = -1;
	int imageH = -1;
	int durationSec = -1;   // 视频时长（秒），-1 = 未知/未取
	// 只在"驱动器"视图里有意义：容量与可用空间，0 = 未知。
	uint64_t totalBytes = 0;
	uint64_t freeBytes = 0;
	int icon = 0;
	int iconLarge = 0;
};

// 一条历史记录：位置 + 当时的搜索词 + 当时选中的条目。
// 只看路径不够：资源管理器里"在 A 里搜了 xxx，点进结果里的目录，再后退"会回到
// A 的搜索结果，并且把当初选中/进入的那一项重新选上，而不是干净的 A。
// 搜索词为空就是普通的目录位置。
struct HistoryEntry
{
	std::wstring path;
	std::wstring filter;
	std::wstring select;   // 离开时列表里"当前项"的完整路径，回来时尽量重新选中
	// 离开时视口滚到哪。滚动位置也是"那一眼"的一部分：只还原目录和选中，
	// 退回去还是得自己再找一遍刚才看到的东西（第 150 条）。
	int scrollY = 0;
	int scrollX = 0;
};

// 标签分组（第 166 条）：一行组头 + 它下面的标签。组本身没有路径、没有视图，
// 只提供名字与折叠状态；组里没有标签时才能关闭（关闭时只提示，不做确认）。
struct TabGroup
{
	// 稳定 ID（第 171 条）：分组下标会随新建/删除/排序变动，名字、会话要按 ID 记，
	// 否则拖动一次就等于换了分组。
	unsigned long long id = 0;
	std::wstring name;
	bool collapsed = false;
};

// 目录树节点（第 171 条）：一个路径一份，挂在 App 上而不是标签上。
// 理由：两个标签可以钉在同一个根目录，展开状态必须共享，不能各存一份。
struct DirNode
{
	std::vector<std::wstring> children;   // 直接子目录（完整路径，按名字排）
	bool loaded = false;                  // children 是否已经枚举过
	bool open = false;                    // 是否展开
	bool probed = false;                  // hasChildren 是否探测过
	bool hasChildren = false;             // 有没有子目录：决定这一行画不画箭头
	unsigned revision = 0;                // 每次枚举 +1，行表缓存键用它，改名也能察觉
};

// 路径键大小写不敏感（Windows 同一个目录写成 `C:\A` 和 `c:\a` 是一回事）。
struct DirNodeLess
{
	bool operator()(const std::wstring& left, const std::wstring& right) const
	{
		return _wcsicmp(left.c_str(), right.c_str()) < 0;
	}
};

struct Tab
{
	// 稳定 ID（第 171 条）：备注、会话恢复都按 ID 认这个标签，不按下标。
	unsigned long long id = 0;
	std::wstring path;
	std::wstring name;
	// 所属分组（g.tabGroups 的下标）；-1 = 顶层。组内标签在面板里缩进一行。
	int group = -1;
	// treeRoot = 这个标签钉住的根目录（第 169 条，模型 B）：标签名、侧栏那棵树都挂在它上面。
	// tab.path 是"当前显示目录"：进到根目录里面只换 path，名字与树都不动；
	// "上移"走到根的祖先也只换 path（第 171 条手测修正：重新生根会让标签名变成父目录路径，
	// 退回原来目录时名字就停在父目录上）；只有跳到与根无关的地方才重新生根、改名。
	// 树本身（哪些目录展开、每层有哪些子目录）不在这里，在 App::dirNodes（第 171 条）。
	std::wstring treeRoot;
	// 标签备注（第 154 条）：给这个标签起的说明字，画在标签名前面。
	// 它只属于标签，不改文件夹名，换目录时也不跟着走（NavigateTo 会清掉）。
	std::wstring remark;
	// 该标签自己的搜索词。搜索状态是"每个标签一份"：在搜索里右键打开新标签，
	// 原来那个标签的结果必须还在，切回来不该变成空目录（第 103 条）。
	std::wstring filter;
	bool locked = false;      // 锁定标签：禁止关闭
	bool lockPath = false;    // 锁定路径：禁止前进/后退/上移/双击进入文件夹
	int view = ViewDetails;
	std::vector<HistoryEntry> back;
	std::vector<HistoryEntry> forward;
	// 离开这个标签时的现场（第 149 条）：多选、焦点项、锚点、滚动位置。
	// 切回来时按路径重新落到列表上；目录内容变了，找不到的条目自动跳过。
	std::vector<std::wstring> selectedPaths;
	std::wstring leadPath;
	std::wstring anchorPath;
	int scrollY = 0;
	int scrollX = 0;
};

// 我们自己维护的"打开方式"：按扩展名记，用户自己挑的应用，不碰系统关联。
struct OpenWithApp
{
	std::wstring ext;            // ".png"（小写）
	std::wstring name;           // 菜单里显示的名字
	std::wstring exe;            // 可执行文件全路径
	std::wstring args = L"%1";   // 参数模板，%1 = 文件全路径（带引号替换）
};

struct Thumb{
	std::wstring path;
	int size = 0;
	uint64_t stamp = 0;   // 文件大小 ^ 修改时间；目录内容变化后旧缩略图自动作废
	HBITMAP bitmap = nullptr;
	int contentX = 0;
	int contentY = 0;
	int contentW = 0;
	int contentH = 0;
	// 这张是"抽不出缩略图时退回的文件图标"，不是真预览：显示时不能放大。
	bool iconFallback = false;
	// 最近一次被画到的时间刻度。淘汰时挑最小的那张（LRU），
	// 不再按"先进先出"：翻过 320 项再翻回来，FIFO 会全部重新抽（第 151 条）。
	ULONGLONG used = 0;
};

// 目录快照（第 169 条）：一个目录离开时记住自己的滚动位置与选中项，回来时照原样摆回去。
// 只有内存里这一份，不落盘；超过容量按先进先出丢最老的。
struct DirSnapshot
{
	std::wstring path;
	int scrollY = 0;
	int scrollX = 0;
	std::wstring lead;
	std::vector<std::wstring> selected;
};

struct App
{
	HINSTANCE instance = nullptr;
	HWND hwnd = nullptr;
	HICON iconLarge = nullptr;
	HICON iconSmall = nullptr;
	HBITMAP qr = nullptr;
	int dpi = 96;

	HFONT fontUi = nullptr;
	HFONT fontBold = nullptr;
	HFONT fontTitle = nullptr;

	bool dark = false;
	int themeMode = 2;
	// 工具栏"终端"按钮默认开的 shell（第 184 条）：0 = cmd，1 = PowerShell，2 = pwsh。
	// 三个都按名字在 PATH 里找，不认死路径。
	int terminalKind = 0;
	std::wstring face = L"微软雅黑";
	int pt = 10;
	int view = ViewList;
	// 用户手动定的基础视图；自动判定只改 g.view，不动这个，
	// 否则在图片目录里自动切成大图标后，下次启动的默认视图也会变成大图标。
	int viewDefault = ViewList;
	// 用户是否手动选过视图：没选过就忽略配置里的 view，按默认值走，
	// 免得旧版本存下的默认值把新默认值顶掉。
	bool viewExplicit = false;
	int cacheLimitMB = 0;
	// 按内容自动切视图：图像、视频各一套开关和目标视图（大图标 / 超大图标），
	// 手动改过的目录优先用手动值。
	bool autoImageView = true;
	int autoImageViewMode = ViewLargeIcon;
	bool autoVideoView = true;
	// 两组都默认大图标：256 每张多解 7 倍像素，一屏十几张时滚动开销明显；
	// 想看更大的在设置里单独给那组选超大图标。
	int autoVideoViewMode = ViewLargeIcon;
	// 进入目录后等扫描结果回来再判定；空 = 不待判定。
	std::wstring pendingAutoViewPath;
	// 列表过滤两级，对应用户设置里的两个开关，默认都关：
	// showHidden 关 = 带 FILE_ATTRIBUTE_HIDDEN 的项不列（`.git` 这类也在其中）；
	// hideSystem 关 = 带 FILE_ATTRIBUTE_SYSTEM 的项也不隐藏。
	bool showHidden = false;
	bool hideSystem = false;
	int detailsNameW = 240;
	int detailsSizeW = 90;
	int detailsDateW = 150;
	int detailsResW = 120;
	int detailsDurationW = 90;
	bool detailsShowSize = true;
	bool detailsShowDate = true;
	bool detailsShowRes = false;
	bool detailsShowDuration = false;
	int detailsOrder[4] = { DetailsSize, DetailsDate, DetailsResolution, DetailsDuration };
	int detailsResizeColumn = -1;
	int detailsResizeStartX = 0;
	int detailsResizeStartW = 0;
	int detailsDragColumn = -1;
	int detailsDragStartX = 0;
	int detailsDropSlot = -1;
	int detailsPressColumn = -1;
	POINT detailsPressPoint{};
	// 详细信息排序：列 + 方向（true = 升序），点表头切换。
	int sortColumn = DetailsName;
	bool sortAscending = true;
	// 按下表头时先排序；真开始拖动换列就回滚到这一份状态。
	int sortBeforeColumn = DetailsName;
	bool sortBeforeAscending = true;
	bool detailsReordering = false;
	int iconLabelRows = 0;
	bool iconLabelRowsValid = false;
	std::vector<int> iconRowHeights;
	std::vector<int> iconRowTops;

	// 标签钉住的根目录 → 当前显示目录，这套"目录快照"（第 169 条）。
	std::vector<DirSnapshot> dirSnapshots;
	std::vector<Tab> tabs;
	// 标签分组（第 166 条）：组头的顺序就是显示顺序；组内标签在面板里缩进一行。
	std::vector<TabGroup> tabGroups;
	int tab = -1;
	std::wstring path;
	std::wstring selectAfterScan;
	// 粘贴之后要自动选中"这次新增的条目"。置位后下一次目录扫描回来做差集：
	// 扫描结果里旧列表没有的条目就是刚粘进来的（重名被改成"文件 (2)"也不会选错）。
	bool pasteSelectArmed = false;
	// 粘贴目标路径（仅覆盖粘贴时用得上：路径没变，扫描里不算"新增"，但用户要看到它被选中）。
	std::vector<std::wstring> pasteSelectPaths;

	// 切标签时记下、等扫描结果回来再落的现场。存在这里是因为切换标签一定重新扫描，
	// 结果回来之前列表里还没有那些条目（见 navigation/tabs.cpp 与 ApplyPendingTabRestore）。
	std::vector<std::wstring> restoreSel;
	std::wstring restoreLead;
	std::wstring restoreAnchor;
	int restoreScrollY = -1;
	int restoreScrollX = 0;

	std::vector<Entry> entries;
	std::vector<Entry> directoryEntries;
	std::vector<int> visible;
	std::vector<char> sel;
	int lead = -1;
	int anchor = -1;

	uint64_t searchGeneration = 0;
	// 当前列表是搜索结果的快照：条目来自全盘搜索，名称不再是"目录里的名字"，
	// 行样式改成 名称在上、所在路径在下。任何一次目录加载都会清掉它。
	bool searchResults = false;

	int scrollY = 0;
	int scrollX = 0;
	int scrollbarGrab = 0;
	int scrollbarOffset = 0;
	int hScrollbarGrab = 0;
	int hScrollbarOffset = 0;
	bool listLayoutValid = false;
	std::vector<int> listColumnWidths;
	std::vector<int> listColumnLefts;
	int listRows = 1;
	int listContentW = 0;
	bool listHasHScroll = false;

	std::vector<Thumb> thumbs;
	// 「小写路径|尺寸」→ thumbs 下标。绘制时 O(1) 查，
	// 原先是每帧对整张表线性扫（可见数 × 320 次 wstring 比较，第 151 条）。
	std::unordered_map<std::wstring, size_t> thumbIndex;
	// "打开方式"表：配置里的 [openwith] 段，读写见 platform/settings.cpp。
	std::vector<OpenWithApp> openWith;

	std::wstring filter;
	int filterCaret = 0;
	int filterAnchor = 0;
	// 最近一次入栈/导航时的搜索词。搜索开始与结束各算一次位置变化（进历史），
	// 靠它判断"这次变化是从有词到没词，还是反过来"。
	std::wstring historyFilter;
	std::wstring address;
	int addressCaret = 0;
	int addressAnchor = 0;
	// 地址栏编辑态的水平滚动量（像素）。只在插入符被拖出可视区时改变，
	// 与 popup_state 里地址下拉的 addressScroll 是两回事。
	int addressTextScroll = 0;
	// 上一次算滚动量时插入符的位置；插入符没动就不重算，保证"字不动"。
	int addressTextScrollCaret = -1;
	std::wstring composition;
	int focus = FocusNone;
	bool caretOn = true;
	bool editDragging = false;

	bool inlineOpen = false;
	bool inlineNewFolder = false;
	// 这一轮内联编辑框编辑的是标签备注，不是文件/文件夹名（第 154 条）。
	bool inlineTabRemark = false;
	// 这一轮编辑的是分组名（第 166 条），inlineTarget 是 g.tabGroups 的下标。
	bool inlineTabGroup = false;
	std::wstring inlineText;
	int inlineCaret = 0;
	int inlineAnchor = 0;
	int inlineTarget = -1;
	int inlineAnchorX = 0;
	std::wstring newFolderPath;
	RECT inlineRect{};

	int hoverTitle = -1;
	int hoverMenu = -1;
	int hoverToolbar = -1;
	int pressToolbar = -1;       // 工具栏上已按下、等抬手的按钮；抬手时才真正执行
	int hoverAddressPart = -1;
	// 目录树（第 171 条）：按路径存，跨标签共享。标签只钉根目录，树的展开状态在这里。
	std::map<std::wstring, DirNode, DirNodeLess> dirNodes;
	unsigned long long nextTabId = 1;
	unsigned long long nextGroupId = 1;
	int hoverTab = -1;
	int hoverTabClose = -1;
	int hoverGroup = -1;          // 光标压在哪个分组头上（只影响组头底色）
	int sidebarScroll = 0;
	// 标签面板滚动条的拖动状态（参考 E:\GitHub\C\Bookmark 的 DragScrollBar）：
	// 拖动期间滑块顶部用**像素**位置做准（sidebarScrollThumbY），滚动量由它反算，
	// 这样画出来的滑块和光标是同一行像素，不会因整数取整而差半格。
	bool sidebarScrollDrag = false;
	int sidebarScrollThumbY = -1;   // >=0 表示拖动中，单位是客户区 y
	int sidebarScrollGrab = 0;      // 按下点距滑块顶部的偏移
	// 光标停在标签面板滚动条那块板子上（只影响滑块的悬停配色，绝不参与滚动）。
	bool hoverSidebarScroll = false;
	// 按在"已经选中的项"上时先不塌成单选（否则多选拖不动）：记在这里，
	// 抬起且没拖动才收成单选。Windows 的列表控件就是这么分两步的。
	int pressItem = -1;
	// Ctrl 点在一个已选中的项上：取消选中也要等抬手——不然 Ctrl 拖着复制时，
	// 被按住的那一项会先被取消选中，复制出去的整组少一个。
	int pressItemCtrl = -1;
	int sidebarWidth = 190;      // 侧栏宽度（逻辑像素），分隔线可拖动
	bool sidebarDrag = false;
	bool hoverSplitter = false;
	int hoverItem = -1;
	bool hoverScrollbar = false;
	bool hoverHScrollbar = false;
	bool trackingMouse = false;

	int dragTab = -1;
	bool dragTabActive = false;
	int dropSlot = -1;
	POINT dragPoint{};
	int pressTab = -1;
	POINT pressPoint{};
	int dragItem = -1;
	POINT dragItemPoint{};
	bool fileDragging = false;
	bool dropHandled = false;
	int dropItem = -1;
	int dropTab = -1;

	bool marqueeActive = false;
	POINT marqueeStart{};
	POINT marqueePoint{};
	RECT marqueeRect{};
	std::vector<char> marqueeBase;
	bool marqueeAdd = false;
	int marqueeScrollX = 0;
	int marqueeScrollY = 0;

	std::vector<std::wstring> clip;
	bool cut = false;
	int clipVersion = 0;   // clip/cut 每次变化递增，供绘制侧缓存剪切集合

	std::wstring status;
	bool statusError = false;
	uint64_t statusAt = 0;
	// 后台正在跑的文件操作数（删除/移动/复制）。>0 时不响应"目录变了"驱动的重扫：
	// 一边删一边整页重扫会把界面拖成假死（第 113 条）。
	// 用计数而不是布尔：删除大目录可能跑几十秒，期间粘贴/移动不能因此被挡住（第 116 条）。
	int shellOps = 0;
	std::wstring shellOpLabel;   // 状态栏"正在复制/移动…"里的动作名
	uint64_t shellOpStart = 0;   // 第一项开始的时刻
	// 删除走 Windows 自己的窗口（系统模态），这期间不响应"目录变了"驱动的重扫。
	bool shellModal = false;
	// 撤销/重做在后台线程搬东西（第 129 条）。>0 时再按 Ctrl+Z/Ctrl+Y 只提示"稍后再试"：
	// 同一份栈被两个线程同时读写会搬两遍。
	bool undoRunning = false;

	uint64_t generation = 0;
	bool scanning = false;

	COLORREF cBg = 0;
	COLORREF cSurface = 0;
	COLORREF cChrome = 0;
	COLORREF cHover = 0;
	COLORREF cBorder = 0;
	COLORREF cText = 0;
	COLORREF cDim = 0;
	COLORREF cAccent = 0;
	COLORREF cDanger = 0;
	COLORREF cSelect = 0;
	COLORREF cEditSelect = 0;
	COLORREF cEditSelectText = 0;

	RECT restoreRect{};
	bool maximized = false;
	bool windowReady = false;
	// 上一次绘制时的客户区尺寸；尺寸变了必须整窗重画，否则复用的后台位图会留旧画面。
	int lastPaintWidth = -1;
	int lastPaintHeight = -1;
};

extern App g;
