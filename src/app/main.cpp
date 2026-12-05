#include "app/app.h"
#include "core/model.h"
#include "filesystem/filesystem.h"
#include "navigation/navigation.h"
#include "platform/platform.h"
#include "ui/pane.h"
#include "ui/ui.h"
#include "ui/sidebar_input.h"

#include <windows.h>
#include <ole2.h>

int WINAPI wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE, _In_ LPWSTR, _In_ int)
{
	g.instance = instance;

	HMODULE user32 = GetModuleHandleW(L"user32.dll");
	if (user32)
	{
		typedef BOOL (WINAPI* SetDpiAwarenessContextFn)(HANDLE);
		SetDpiAwarenessContextFn setContext =
			(SetDpiAwarenessContextFn)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
		if (setContext) setContext((HANDLE)-4);
	}

	HRESULT ole = OleInitialize(nullptr);
	INITCOMMONCONTROLSEX controls{ sizeof(INITCOMMONCONTROLSEX), ICC_STANDARD_CLASSES };
	InitCommonControlsEx(&controls);

	EnsureDataDirectories();
	LoadConfig();
	ApplyTheme();   // 在创建窗口前定下深浅色
	g.dpi = WindowDpiFallback();

	g.iconLarge = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(101), IMAGE_ICON,
		GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR);
	g.iconSmall = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(101), IMAGE_ICON,
		GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);

	WNDCLASSEXW windowClass{};
	windowClass.cbSize = sizeof(windowClass);
	// 不用 CS_HREDRAW/CS_VREDRAW：否则系统每改一次尺寸都会自己把整窗失效并立刻重画，
	// 那正好是「尺寸还没定就画一帧」的来源。尺寸和出帧时机全部由我们自己控制。
	windowClass.style = CS_DBLCLKS;
	windowClass.lpfnWndProc = MainWndProc;
	windowClass.hInstance = instance;
	windowClass.hIcon = g.iconLarge;
	windowClass.hIconSm = g.iconSmall;
	windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	// 不设类背景刷：任何一次系统擦除都会先用它铺满整窗，浅色主题下就是那一下白闪。
	// 全部交给自绘，WM_ERASEBKGND 一律拦掉。
	windowClass.hbrBackground = nullptr;
	windowClass.lpszClassName = kMainClass;
	if (!RegisterClassExW(&windowClass)) return 1;
	if (!RegisterPaneClass(instance)) return 1;

	RECT placement{};
	bool maximized = false;
	LoadWindowPlacement(placement, maximized);

	DWORD style = WS_POPUP | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_CLIPCHILDREN;
	HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW, kMainClass, kAppTitle, style,
		placement.left, placement.top,
		placement.right - placement.left, placement.bottom - placement.top,
		nullptr, nullptr, instance, nullptr);
	if (!hwnd) return 1;

	// 提示框窗口先建好（隐藏），首次悬停只做显示。
	InitHoverTip();
	// 体积缓存预热：后台线程读 sizes.db，第一次悬停文件夹就能直接出数。
	StartFolderSizeCache();

	// 输入处理器在窗口建立前挂好：区域（侧栏）自己声明关心哪些事件（第 170 条）。
	SidebarRegisterHandlers();
	// 隐藏状态下把各 Pane 排好（Pane 自己的首帧在窗口显示后才画：隐藏窗口的失效会被系统丢掉）。
	LayoutPanes();

	ShowWindow(hwnd, maximized ? SW_SHOWMAXIMIZED : SW_SHOW);
	if (maximized) g.maximized = true;

	if (FAILED(ole))
	{
		// COM 起不来时拖放、缩略图、属性面板会一起静默失效；先说一句，别让人以为是路径问题。
		SetStatus(L"COM 初始化失败：拖放、缩略图、属性面板不可用", true);
	}

	MSG message{};
	while (GetMessageW(&message, nullptr, 0, 0) > 0)
	{
		TranslateMessage(&message);
		DispatchMessageW(&message);
	}

	// 等后台写盘收尾，确保关窗时的配置/会话真的落到磁盘。
	FlushTextWrites();

	if (SUCCEEDED(ole)) OleUninitialize();
	return 0;
}
