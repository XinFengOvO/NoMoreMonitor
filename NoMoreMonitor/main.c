#include <stdio.h>
#include <Windows.h>
#include <string.h>
#include <stdlib.h>
#include "notice.h"
#include "messager.h"
#include "injector.h"
#include "resource.h"
#include "config.h"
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
    /* 开机自启：每次启动按配置同步当前用户 Run 启动项（程序被移动后路径自动刷新） */
    config_apply_autostart(g_config.auto_start);
    /* 控制台：标题 + 显示/隐藏 + 颜色（集中到 config_apply_console） */
    config_apply_console();
    if (g_config.show_console) {
        SetupLogWindow();
    }

    /* 诊断：确认当前进程是否真的以管理员（提权）运行 */
    con_printf(L"[*]Process elevated (admin): %s\n", process_is_elevated() ? L"YES" : L"NO");

    /* 仅在未保存提示模式时询问。 */
    if (g_config.ui_mode != 0 && g_config.ui_mode != 1) {
        int choice = MessageBoxW(NULL,
                                 L"是否以巨幅文本 + 通知的形式来提示？\n\n"
                                 L"选择「否」将仅显示桌面弹窗。程序会记住此次选择。",
                                 L"Lilith is all you need",
                                 MB_YESNO | MB_ICONQUESTION);
        g_config.ui_mode = (choice == IDYES) ? 1 : 0;
        config_save(&g_config, NULL);
    }
    g_use_osd = (g_config.ui_mode == 1);
    con_printf(L"[-]%s\n", g_use_osd ? g_config.console_mode_on : g_config.console_mode_off);
    if (!messager_init()) { con_printf(L"[!]messager init failed\n"); goto MAIN_FAILED; }
    if (!notice_window_init()) { con_printf(L"[!]notice init failed\n"); messager_uninit(); goto MAIN_FAILED; }
    /* 模式选定后立刻弹一次桌面 Toast，两种模式都要能看见 */
    send_toast_notification(
        g_config.tray_tip,
        g_use_osd ? L"巨幅文本 + 通知模式已就绪" : L"仅通知模式已就绪");
    /* 默认隐蔽运行：选完模式即彻底关闭控制台（不再保留日志窗口与 conhost 进程） */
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
        HANDLE target_process = OpenProcess(PROCESS_ALL_ACCESS, FALSE, pid);
        if (!target_process) {
            /* 目标可能刚退出（竞态），重试而不是退出整个监控 */
            con_printf(L"[!]OpenProcess failed (%lu), retrying...\n", GetLastError());
            continue;
        }
        WaitForInputIdle(target_process, 5000);
        wchar_t full_path[MAX_PATH] = { 0 };
        if (GetModuleFileNameW(NULL, full_path, MAX_PATH) == 0) {
            con_printf(L"[!]GetModuleFileNameW failed: %lu\n", GetLastError());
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
            CloseHandle(target_process);
            goto MAIN_FAILED;
        }

        int eject_retries = 10;
        while (ejector(target_process, L"NoMoreMonitor_Dll.dll") && eject_retries-- > 0) {
            con_printf(L"[*]Found existing DLL in target process, ejecting...\n");
            Sleep(100);
        }

        if (!injector(target_process, full_path)) {
            con_printf(L"[!] inject failed\n");
            CloseHandle(target_process);
            continue;
        }

        con_printf(L"[-]%s\n", g_config.console_running);
        bool process_alive = true;
        while (process_alive) {
            DWORD wait_res = MsgWaitForMultipleObjects(1, &target_process, FALSE, INFINITE, QS_ALLINPUT);

            if (wait_res == WAIT_OBJECT_0) {
                con_printf(L"[*]%s\n", g_config.console_target_closed);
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
    messager_uninit();
    osd_shutdown();
    /* 无控制台时不能 pause（隐藏模式静默退出，避免挂死/闪窗） */
    if (g_config.show_console) system("pause");
    return 0;

MAIN_FAILED:
    messager_uninit();
    osd_shutdown();
    if (g_config.show_console) system("pause");
    return -1;
}