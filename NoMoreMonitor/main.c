#include <stdio.h>
#include <Windows.h>
#include <string.h>
#include <stdlib.h>
#include "notice.h"
#include "messager.h"
#include "injector.h"
#include "resource.h"
#include "config.h"
#include "logger.h"
#include "osd_render.h"
#include <tchar.h>
#include <shlobj.h>

#include <psapi.h>
#pragma comment(lib, "psapi.lib")

void set_console_icon() {
    HWND hConsole = GetConsoleWindow();
    if (hConsole != NULL) {
        HINSTANCE hInstance = GetModuleHandle(NULL);
        HICON hIconBig = LoadIcon(hInstance, MAKEINTRESOURCE(IDI_ICON1));

        HICON hIconSmall = (HICON)LoadImageW(
            hInstance,
            MAKEINTRESOURCEW(IDI_ICON1),
            IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON),
            GetSystemMetrics(SM_CYSMICON),
            LR_DEFAULTCOLOR
        );

        SendMessage(hConsole, WM_SETICON, ICON_BIG, (LPARAM)hIconBig);
        SendMessage(hConsole, WM_SETICON, ICON_SMALL, (LPARAM)hIconSmall);
    }
}

void SetupLogWindow() {
    HWND hwndConsole = GetConsoleWindow();
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (hwndConsole == NULL || hOut == INVALID_HANDLE_VALUE) {
        con_printf(L"[!]can't get the console handle\n");
        return;
    }

    RECT workArea;
    SystemParametersInfo(SPI_GETWORKAREA, 0, &workArea, 0);

    int windowWidth = (workArea.right - workArea.left) / 5;
    int windowHeight = (workArea.bottom - workArea.top) / 5;

    /* 先把屏幕缓冲区按字体大小缩到目标行列，否则 SetWindowPos 缩不动窗口（只会出滚动条） */
    CONSOLE_FONT_INFO cfi = { 0 };
    if (GetCurrentConsoleFont(hOut, FALSE, &cfi)) {
        COORD fs = GetConsoleFontSize(hOut, cfi.nFont);
        if (fs.X > 0 && fs.Y > 0) {
            int cols = windowWidth / fs.X;
            int rows = windowHeight / fs.Y;
            if (cols < 10) cols = 10;
            if (rows < 5) rows = 5;
            COORD sz = { (SHORT)cols, (SHORT)rows };
            SetConsoleScreenBufferSize(hOut, sz);
        }
    }

    /* 放到工作区右上角 */
    int x = workArea.right - windowWidth;
    int y = workArea.top;
    SetWindowPos(hwndConsole,
        HWND_NOTOPMOST,
        x,
        y,
        windowWidth,
        windowHeight,
        SWP_SHOWWINDOW);
}

BOOL WINAPI console_ctrl_handler(DWORD signal) {
    switch (signal) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
    case CTRL_CLOSE_EVENT:   
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT:
        log_info(L"收到控制台退出信号 (%lu)，清理并退出", signal);
        notice_cleanup_tray();
        messager_uninit();
        osd_shutdown();
        return TRUE;
    }
    return FALSE;
}


DWORD FindProcessByEnum(const TCHAR* processName)
{
    DWORD pids[1024], cbNeeded;
    if (!EnumProcesses(pids, sizeof(pids), &cbNeeded)) return 0;

    DWORD count = cbNeeded / sizeof(DWORD);
    for (DWORD i = 0; i < count; i++) {
        if (pids[i] == 0) continue;
        HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, pids[i]);
        if (hProc) {
            TCHAR name[MAX_PATH] = { 0 };
            if (GetModuleBaseName(hProc, NULL, name, MAX_PATH)) {
                if (_tcsicmp(name, processName) == 0) {
                    CloseHandle(hProc);
                    return pids[i];
                }
            }
            CloseHandle(hProc);
        }
    }
    return 0;
}

/* 可靠的“是否已提权”判断（TokenElevation，比 IsUserAnAdmin 更准确） */
static bool process_is_elevated(void) {
    bool elevated = false;
    HANDLE token = NULL;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        TOKEN_ELEVATION elev = { 0 };
        DWORD size = 0;
        if (GetTokenInformation(token, TokenElevation, &elev, sizeof(elev), &size)) {
            elevated = (elev.TokenIsElevated != 0);
        }
        CloseHandle(token);
    }
    return elevated;
}

/* 未处理异常：先把崩溃原因写进日志（异常码 + 出错地址 + 所属模块），再交回系统 */
static LONG WINAPI crash_filter(EXCEPTION_POINTERS* ep) {
    DWORD code = (ep && ep->ExceptionRecord) ? ep->ExceptionRecord->ExceptionCode : 0;
    void* addr = (ep && ep->ExceptionRecord) ? ep->ExceptionRecord->ExceptionAddress : NULL;
    wchar_t module_path[MAX_PATH] = L"<unknown>";
    HMODULE mod = NULL;
    if (addr && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   (LPCWSTR)addr, &mod) && mod) {
        GetModuleFileNameW(mod, module_path, MAX_PATH);
    }
    log_error(L"程序崩溃: 异常码=0x%08lX 地址=%p 模块=%ls", code, addr, module_path);
    log_shutdown();
    return EXCEPTION_CONTINUE_SEARCH;
}

int main() {
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);
    con_init();
    config_load(&g_config, NULL);
    {
        /* 首次运行生成一份默认配置文件，方便用户手动编辑 */
        wchar_t cfg_path[MAX_PATH] = { 0 };
        config_get_path(cfg_path, MAX_PATH, NULL);
        if (GetFileAttributesW(cfg_path) == INVALID_FILE_ATTRIBUTES) {
            config_save(&g_config, NULL);
        }
    }
    /* 日志系统：写入数据目录 NoMoreMonitor.log，便于排查运行问题 */
    {
        wchar_t log_dir[MAX_PATH] = { 0 };
        config_get_data_dir(log_dir, MAX_PATH, NULL);
        config_ensure_data_dir(NULL);
        log_init(log_dir);
    }
    log_info(L"==== NoMoreMonitor 启动 ====");
    SetUnhandledExceptionFilter(crash_filter);
    log_info(L"配置文件: %ls", g_config.data_dir[0] ? g_config.data_dir : L"(默认目录)");
    log_info(L"参数: pause=%dms 时长=%dms 位置=(%d%%,%d%%) 尺寸=%d%% 图片=%d 缩放=%d%% 控制台=%d",
             g_config.pause_seconds, g_config.toast_duration_ms,
             g_config.toast_pos_x, g_config.toast_pos_y, g_config.toast_scale,
             g_config.show_image ? 1 : 0, g_config.image_scale,
             g_config.show_console ? 1 : 0);

    /* 开机自启：每次启动按配置同步当前用户 Run 启动项（程序被移动后路径自动刷新） */
    config_apply_autostart(g_config.auto_start);
    log_info(L"开机自启同步: %s", g_config.auto_start ? L"已启用" : L"已关闭");
    /* 控制台：标题 + 显示/隐藏 + 颜色（集中到 config_apply_console） */
    config_apply_console();
    if (g_config.show_console) {
        SetupLogWindow();
    }

    /* 诊断：确认当前进程是否真的以管理员（提权）运行 */
    con_printf(L"[*]Process elevated (admin): %s\n", process_is_elevated() ? L"YES" : L"NO");
    log_info(L"管理员权限: %s", process_is_elevated() ? L"是" : L"否");

    con_printf(L"[-]NoMoreMonitor ready\n");
    if (!messager_init()) {
        con_printf(L"[!]messager init failed\n");
        log_error(L"messager 初始化失败（共享内存/事件创建失败）");
        goto MAIN_FAILED;
    }
    if (!notice_window_init()) {
        con_printf(L"[!]notice init failed\n");
        log_error(L"通知窗口初始化失败");
        messager_uninit();
        goto MAIN_FAILED;
    }
    log_info(L"通知窗口与消息通道就绪");
    /* 启动后立刻弹一次桌面 Toast */
    send_toast_notification(g_config.tray_tip, L"监控已就绪");
    /* 默认隐蔽运行：启动完成后彻底关闭控制台（不再保留日志窗口与 conhost 进程） */
    if (!g_config.show_console) FreeConsole();
    while (1) {
        con_printf(L"[-]%s\n", g_config.console_waiting);
        DWORD pid = 0;
        while ((pid = FindProcessByEnum(L"media_capture.exe")) == 0) {
            DWORD wait_start = GetTickCount();
            for (;;) {
                MSG msg;
                while (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE)) {
                    if (msg.message == WM_QUIT) {
                        con_printf(L"[!]Window closed before target process started.\n");
                        goto EXIT_CLEANUP;
                    }
                    TranslateMessage(&msg);
                    DispatchMessage(&msg);
                }
                DWORD elapsed = GetTickCount() - wait_start;
                if (elapsed >= 50) break;
                MsgWaitForMultipleObjects(0, NULL, FALSE, 50 - elapsed, QS_ALLINPUT);
            }
        }

        con_printf(L"[*]%s\n", g_config.console_target_appeared);
        log_info(L"发现目标进程 media_capture.exe (pid=%lu)", pid);
        HANDLE target_process = OpenProcess(PROCESS_ALL_ACCESS, FALSE, pid);
        if (!target_process) {
            /* 目标可能刚退出（竞态），重试而不是退出整个监控 */
            con_printf(L"[!]OpenProcess failed (%lu), retrying...\n", GetLastError());
            log_warn(L"OpenProcess 失败 (pid=%lu, err=%lu)，稍后重试", pid, GetLastError());
            continue;
        }
        WaitForInputIdle(target_process, 5000);
        wchar_t full_path[MAX_PATH] = { 0 };
        if (GetModuleFileNameW(NULL, full_path, MAX_PATH) == 0) {
            con_printf(L"[!]GetModuleFileNameW failed: %lu\n", GetLastError());
            log_error(L"GetModuleFileNameW 失败 (err=%lu)", GetLastError());
            CloseHandle(target_process);
            goto MAIN_FAILED;
        }

        wchar_t* last_slash = wcsrchr(full_path, L'\\');
        if (last_slash) {
            size_t remaining_space = MAX_PATH - (last_slash - full_path) - 1;
            wcscpy_s(last_slash + 1, remaining_space, L"NoMoreMonitor_Dll.dll");
        }
        else {
            con_printf(L"[!]Invalid execution path\n");
            log_error(L"程序路径无效: %ls", full_path);
            CloseHandle(target_process);
            goto MAIN_FAILED;
        }

        int eject_retries = 10;
        while (ejector(target_process, L"NoMoreMonitor_Dll.dll") && eject_retries-- > 0) {
            con_printf(L"[*]Found existing DLL in target process, ejecting...\n");
            log_warn(L"目标进程中已存在旧 DLL，正在卸载 (剩余重试 %d)", eject_retries);
            Sleep(100);
        }

        if (!injector(target_process, full_path)) {
            con_printf(L"[!] inject failed\n");
            log_error(L"注入 DLL 失败: %ls", full_path);
            CloseHandle(target_process);
            continue;
        }
        log_info(L"DLL 注入成功: %ls", full_path);

        con_printf(L"[-]%s\n", g_config.console_running);
        bool process_alive = true;
        while (process_alive) {
            DWORD wait_res = MsgWaitForMultipleObjects(1, &target_process, FALSE, INFINITE, QS_ALLINPUT);

            if (wait_res == WAIT_OBJECT_0) {
                con_printf(L"[*]%s\n", g_config.console_target_closed);
                log_info(L"目标进程已退出，返回等待状态");
                PostMessage(hwnd, WM_IPC_STATE, status_waiting, 0);
                process_alive = false;
            }
            else if (wait_res == WAIT_OBJECT_0 + 1) {
                MSG msg;
                while (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE)) {
                    if (msg.message == WM_QUIT) {
                        CloseHandle(target_process);
                        goto EXIT_CLEANUP;
                    }
                    TranslateMessage(&msg);
                    DispatchMessage(&msg);
                }
            }
        }

        CloseHandle(target_process);
    }

EXIT_CLEANUP:
    con_printf(L"[*]%s\n", g_config.console_mission_completed);
    log_info(L"程序退出（正常清理）");
    messager_uninit();
    osd_shutdown();
    log_shutdown();
    /* 无控制台时不能 pause（隐藏模式静默退出，避免挂死/闪窗） */
    if (g_config.show_console) system("pause");
    return 0;

MAIN_FAILED:
    log_error(L"程序异常退出");
    messager_uninit();
    osd_shutdown();
    log_shutdown();
    if (g_config.show_console) system("pause");
    return -1;
}