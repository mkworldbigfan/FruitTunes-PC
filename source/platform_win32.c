#ifdef _WIN32

#include "app_state.h"
#include <windows.h>
#include <windowsx.h>
#include <mmsystem.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commdlg.h>
#include <winhttp.h>
#include <direct.h>

static HWND agustinaHwnd = NULL;
static HWND gPopupHwnd = NULL;
static bool gPopupShown = false;

static HBITMAP agustinaBmp = NULL;
static void* agustinaBits = NULL;
static int agustinaBmpW = 0;
static int agustinaBmpH = 0;

static HBITMAP gPopupBmp = NULL;
static void* gPopupBits = NULL;
static int gPopupBmpW = 0;
static int gPopupBmpH = 0;

#define MENU_TOGGLE_POPUP 1001
#define MENU_EXIT_APP     1004
#define MENU_SIZE_SMALL   1010
#define MENU_SIZE_BIGGER  1012

uint64_t platform_get_time_ms(void) {
    return (uint64_t)GetTickCount64();
}

void platform_sleep_ms(int ms) {
    if (ms > 0) Sleep((DWORD)ms);
}

void platform_get_exe_dir(char* out, size_t outSz) {
    char buf[1024];
    DWORD len = GetModuleFileNameA(NULL, buf, (DWORD)sizeof(buf));
    if (len == 0 || len >= sizeof(buf)) {
        copy_str_safe(out, outSz, ".");
        return;
    }
    char* sl = strrchr(buf, '\\');
    if (sl) *sl = '\0';
    copy_str_safe(out, outSz, buf);
}

void platform_get_default_music_dir(char* out, size_t outSz) {
    char path[MAX_PATH];
    if (SUCCEEDED(SHGetFolderPathA(NULL, CSIDL_MYMUSIC, NULL, 0, path))) {
        copy_str_safe(out, outSz, path);
        return;
    }
    copy_str_safe(out, outSz, appBaseDir);
}

void platform_ensure_dir(const char* path) {
    if (path && path[0] != '\0') _mkdir(path);
}

bool platform_pick_folder(const char* initialDir, char* out, size_t outSz) {
    (void)initialDir;
    BROWSEINFOA bi;
    memset(&bi, 0, sizeof(bi));
    bi.hwndOwner = gPopupHwnd ? gPopupHwnd : agustinaHwnd;
    bi.lpszTitle = "select a music folder !!";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    LPITEMIDLIST pidl = SHBrowseForFolderA(&bi);
    if (!pidl) return false;
    char path[MAX_PATH];
    bool ok = (SHGetPathFromIDListA(pidl, path) != FALSE);
    CoTaskMemFree(pidl);
    if (ok) {
        copy_str_safe(out, outSz, path);
        return true;
    }
    return false;
}

bool platform_pick_image_file(char* out, size_t outSz) {
    if (!out || outSz == 0) return false;
    char fileBuf[MAX_PATH] = "";
    OPENFILENAMEA ofn;
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = gPopupHwnd ? gPopupHwnd : agustinaHwnd;
    ofn.lpstrFilter = "image files (*.png;*.jpg;*.jpeg;*.bmp)\0*.png;*.jpg;*.jpeg;*.bmp\0everythin (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = sizeof(fileBuf);
    ofn.lpstrTitle = "select a photo !";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameA(&ofn)) {
        copy_str_safe(out, outSz, fileBuf);
        return true;
    }
    return false;
}

char* platform_http_get_status(const char* url, int* outStatus, size_t* outLen) {
    if (outStatus) *outStatus = 0;
    if (outLen) *outLen = 0;
    if (!url || url[0] == '\0') return NULL;

    wchar_t wUrl[2048];
    if (MultiByteToWideChar(CP_UTF8, 0, url, -1, wUrl, 2048) <= 0) return NULL;

    URL_COMPONENTSW uc;
    memset(&uc, 0, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = { 0 };
    wchar_t path[2048] = { 0 };
    wchar_t extra[2048] = { 0 };
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2048;
    uc.lpszExtraInfo = extra;
    uc.dwExtraInfoLength = 2048;
    if (!WinHttpCrackUrl(wUrl, 0, 0, &uc)) return NULL;
    size_t pathLen = wcslen(path);
    size_t extraLen = wcslen(extra);
    if (pathLen + extraLen >= 4096) return NULL;
    wchar_t requestPath[4096];
    memcpy(requestPath, path, pathLen * sizeof(wchar_t));
    memcpy(requestPath + pathLen, extra, (extraLen + 1) * sizeof(wchar_t));

    HINTERNET hSession = WinHttpOpen(L"FRTN/1.0 (kirb2109@gmail.com)", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return NULL;
    WinHttpSetTimeouts(hSession, 5000, 5000, 5000, 7000);

    HINTERNET hConn = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (!hConn) { WinHttpCloseHandle(hSession); return NULL; }

    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", requestPath, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hReq) { WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSession); return NULL; }

    char* result = NULL;
    if (WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(hReq, NULL)) {
        DWORD statusCode = 0, statusSz = sizeof(statusCode);
        if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSz, WINHTTP_NO_HEADER_INDEX)) {
            if (outStatus) *outStatus = (int)statusCode;
        }
        size_t cap = 4096, len = 0;
        result = (char*)malloc(cap);
        if (result) {
            DWORD avail = 0;
            while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
                if (len + avail + 1 > cap) {
                    cap = (len + avail + 1) * 2;
                    if (cap > 2 * 1024 * 1024) break;
                    char* nb = (char*)realloc(result, cap);
                    if (!nb) break;
                    result = nb;
                }
                DWORD readNow = 0;
                if (!WinHttpReadData(hReq, result + len, avail, &readNow) || readNow == 0) break;
                len += readNow;
            }
            result[len] = '\0';
            if (outLen) *outLen = len;
        }
    }

    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSession);
    return result;
}

void platform_open_url(const char* url) {
    if (url && url[0] != '\0') ShellExecuteA(NULL, "open", url, NULL, NULL, SW_SHOWNORMAL);
}

static void ensure_dpi_aware(void) {
    static bool done = false;
    if (done) return;
    done = true;
    HMODULE u32 = GetModuleHandleA("user32.dll");
    if (u32) {
        typedef BOOL (WINAPI *SetDpiCtxFn)(void*);
        SetDpiCtxFn fn = (SetDpiCtxFn)(void*)GetProcAddress(u32, "SetProcessDpiAwarenessContext");
        if (fn && fn((void*)(intptr_t)-4)) return;
        typedef BOOL (WINAPI *SetDpiFn)(void);
        SetDpiFn fnOld = (SetDpiFn)(void*)GetProcAddress(u32, "SetProcessDPIAware");
        if (fnOld) fnOld();
    }
}

void platform_update_work_area(void) {
    ensure_dpi_aware();
    POINT refPt = { 0, 0 };
    if (agustinaCanvas.w > 0 && agustinaCanvas.h > 0) {
        refPt.x = (LONG)(agustinaX + (float)agustinaCanvas.w * 0.5f);
        refPt.y = (LONG)(agustinaY + (float)agustinaCanvas.h * 0.5f);
    }
    HMONITOR hMon = MonitorFromPoint(refPt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    memset(&mi, 0, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (hMon && GetMonitorInfoA(hMon, &mi)) {
        screenW = mi.rcMonitor.right - mi.rcMonitor.left;
        screenH = mi.rcMonitor.bottom;
        workLeft = mi.rcWork.left;
        workTop = mi.rcWork.top;
        workRight = mi.rcWork.right;
        workBottom = mi.rcWork.bottom;

        HWND hTray = FindWindowA("Shell_TrayWnd", NULL);
        if (hTray && IsWindowVisible(hTray)) {
            RECT tb;
            if (GetWindowRect(hTray, &tb)) {
                int tbH = tb.bottom - tb.top;
                if (tbH >= 16 && tbH <= 180 &&
                    tb.left <= mi.rcMonitor.left + 12 &&
                    tb.right >= mi.rcMonitor.right - 12 &&
                    tb.bottom >= mi.rcMonitor.bottom - 8 &&
                    tb.top > mi.rcMonitor.top + 100 &&
                    tb.top < mi.rcMonitor.bottom - 4) {
                    workBottom = tb.top;
                }
            }
        }
        return;
    }

    screenW = GetSystemMetrics(SM_CXSCREEN);
    screenH = GetSystemMetrics(SM_CYSCREEN);
    RECT rc;
    if (SystemParametersInfoA(SPI_GETWORKAREA, 0, &rc, 0)) {
        workLeft = rc.left; workTop = rc.top; workRight = rc.right; workBottom = rc.bottom;
    } else {
        workLeft = 0; workTop = 0; workRight = screenW; workBottom = screenH - 40;
    }
}

static bool is_window_below_taskbar(HWND hwnd) {
    if (!hwnd) return false;
    HWND hTray = FindWindowA("Shell_TrayWnd", NULL);
    HWND hSecTray = FindWindowA("Shell_SecondaryTrayWnd", NULL);
    if (!hTray && !hSecTray) return false;
    HWND cur = GetWindow(hwnd, GW_HWNDPREV);
    int steps = 0;
    while (cur && ++steps < 128) {
        if ((hTray && cur == hTray) || (hSecTray && cur == hSecTray)) return true;
        cur = GetWindow(cur, GW_HWNDPREV);
    }
    return false;
}

void platform_apply_always_on_top(bool onTop) {
    HWND insertAfter = onTop ? HWND_TOPMOST : HWND_NOTOPMOST;
    UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
    if (agustinaHwnd) SetWindowPos(agustinaHwnd, insertAfter, 0, 0, 0, 0, flags);
    if (gPopupHwnd)   SetWindowPos(gPopupHwnd,   insertAfter, 0, 0, 0, 0, flags);
}

void platform_open_context_menu(int screenX, int screenY) {
    if (!agustinaHwnd) return;
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) {
        fprintf(stderr, "Fruit-Tunes: could not create Win menu shit (%lu)\n",
                (unsigned long)GetLastError());
        return;
    }

    AppendMenuA(hMenu, MF_STRING, MENU_TOGGLE_POPUP, popupOpen ? "hide UI" : "open UI");
    AppendMenuA(hMenu, MF_SEPARATOR, 0, NULL);

    HMENU sizeMenu = CreatePopupMenu();
    if (!sizeMenu) {
        DWORD error = GetLastError();
        DestroyMenu(hMenu);
        fprintf(stderr, "Fruit-Tunes: could not create menu (%lu)\n",
                (unsigned long)error);
        return;
    }

    static const char* const sizeLabels[] = { "smol", "default", "bigg" };
    for (int i = 0; i < 3; i++) {
        UINT flags = MF_STRING | (agustinaSizePreset == i ? MF_CHECKED : 0);
        if (!AppendMenuA(sizeMenu, flags, MENU_SIZE_SMALL + (UINT)i, sizeLabels[i])) {
            DWORD error = GetLastError();
            DestroyMenu(sizeMenu);
            DestroyMenu(hMenu);
            fprintf(stderr, "Fruit-Tunes: could not add agustina size (%lu)\n",
                    (unsigned long)error);
            return;
        }
    }

    if (!AppendMenuA(hMenu, MF_POPUP, (UINT_PTR)sizeMenu, "size")) {
        DWORD error = GetLastError();
        DestroyMenu(sizeMenu);
        DestroyMenu(hMenu);
        fprintf(stderr, "Fruit-Tunes: could not add agustina size menu (%lu)\n",
                (unsigned long)error);
        return;
    }

    AppendMenuA(hMenu, MF_SEPARATOR, 0, NULL);
    AppendMenuA(hMenu, MF_STRING, MENU_EXIT_APP, "exit");

    SetForegroundWindow(agustinaHwnd);
    int cmd = TrackPopupMenu(hMenu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenX, screenY, 0, agustinaHwnd, NULL);
    DestroyMenu(hMenu);

    if (cmd == MENU_TOGGLE_POPUP) {
        popupOpen = !popupOpen;
    } else if (cmd >= MENU_SIZE_SMALL && cmd <= MENU_SIZE_BIGGER) {
        ui_set_agustina_size(cmd - MENU_SIZE_SMALL);
    } else if (cmd == MENU_EXIT_APP) {
        appRunning = false;
        PostQuitMessage(0);
    }
}

static void handle_wm_dropfiles(HDROP hDrop) {
    UINT cnt = DragQueryFileA(hDrop, 0xFFFFFFFF, NULL, 0);
    if (cnt == 0) { DragFinish(hDrop); return; }
    if (cnt > 128) cnt = 128;
    const char* ptrs[128];
    char bufs[128][1024];
    int valid = 0;
    for (UINT i = 0; i < cnt; i++) {
        if (DragQueryFileA(hDrop, i, bufs[valid], 1024) > 0) {
            ptrs[valid] = bufs[valid];
            valid++;
        }
    }
    DragFinish(hDrop);
    if (valid > 0) catch_dropped_filezz(ptrs, valid);
}

static void ensure_dib_section(HBITMAP* bmp, void** bits, int* bw, int* bh, int w, int h) {
    if (w <= 0 || h <= 0) return;
    if (*bmp && *bw == w && *bh == h) return;
    if (*bmp) { DeleteObject(*bmp); *bmp = NULL; *bits = NULL; }
    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC hdc = GetDC(NULL);
    *bmp = CreateDIBSection(hdc, &bi, DIB_RGB_COLORS, bits, NULL, 0);
    ReleaseDC(NULL, hdc);
    *bw = w;
    *bh = h;
}

static void present_layered(HWND hwnd, HBITMAP bmp, void* bits, int bw, int bh, const FrCanvas* canvas, int screenX, int screenY, uint8_t masterAlpha) {
    if (!hwnd || !bmp || !bits || !canvas || !canvas->pixels || bw <= 0 || bh <= 0) return;
    stretch_canvas_to_buf((uint32_t*)bits, bw, bh, canvas);

    HDC hdcScreen = GetDC(NULL);
    HDC hdcMem = CreateCompatibleDC(hdcScreen);
    HGDIOBJ oldObj = SelectObject(hdcMem, bmp);

    POINT ptDst = { screenX, screenY }, ptSrc = { 0, 0 };
    SIZE sz = { bw, bh };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, masterAlpha, AC_SRC_ALPHA };

    UpdateLayeredWindow(hwnd, hdcScreen, &ptDst, &sz, hdcMem, &ptSrc, 0, &bf, ULW_ALPHA);

    SelectObject(hdcMem, oldObj);
    DeleteDC(hdcMem);
    ReleaseDC(NULL, hdcScreen);
}

static int translate_vk(WPARAM wp) {
    switch (wp) {
        case VK_ESCAPE: return FR_KEY_ESC;
        case VK_SPACE:  return FR_KEY_SPACE;
        case VK_RETURN: return FR_KEY_ENTER;
        case VK_BACK:   return FR_KEY_BACKSPACE;
        case VK_TAB:    return FR_KEY_TAB;
        case VK_LEFT:   return FR_KEY_LEFT;
        case VK_RIGHT:  return FR_KEY_RIGHT;
        case VK_UP:     return FR_KEY_UP;
        case VK_DOWN:   return FR_KEY_DOWN;
        default:        return 0;
    }
}

static LRESULT CALLBACK agustina_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_LBUTTONDOWN: {
            SetFocus(hwnd);
            SetCapture(hwnd);
            POINT pt; GetCursorPos(&pt);
            poke_agustina_down(pt.x, pt.y, 0, (GetKeyState(VK_SHIFT) & 0x8000) != 0);
            return 0;
        }
        case WM_MBUTTONDOWN: {
            POINT pt; GetCursorPos(&pt);
            poke_agustina_down(pt.x, pt.y, 1, false);
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (agustinaPointerDown) {
                POINT pt; GetCursorPos(&pt);
                drag_agustina_around(pt.x, pt.y);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            ReleaseCapture();
            POINT pt; GetCursorPos(&pt);
            let_go_of_agustina(pt.x, pt.y, 0, (GetKeyState(VK_SHIFT) & 0x8000) != 0);
            return 0;
        }
        case WM_RBUTTONUP: {
            POINT pt; GetCursorPos(&pt);
            poke_agustina_down(pt.x, pt.y, 2, false);
            return 0;
        }
        case WM_CHAR:
            ui_typed_char((uint32_t)wp);
            return 0;
        case WM_KEYDOWN: {
            int k = translate_vk(wp);
            if (k != 0) ui_pressed_key(k, (GetKeyState(VK_SHIFT) & 0x8000) != 0);
            return 0;
        }
        case WM_DROPFILES:
            handle_wm_dropfiles((HDROP)wp);
            return 0;
        case WM_DISPLAYCHANGE:
        case WM_SETTINGCHANGE:
            platform_update_work_area();
            return 0;
        case WM_POWERBROADCAST:
            if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND) {
                kick_audio_device_reinit();
            }
            return TRUE;
        case WM_DESTROY:
            appRunning = false;
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static inline int popup_to_logical_x(int x) { return (x * POPUP_W) / popupWindowW; }
static inline int popup_to_logical_y(int y) { return (y * POPUP_H) / popupWindowH; }

static LRESULT CALLBACK popup_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_LBUTTONDOWN:
            SetFocus(hwnd);
            SetCapture(hwnd);
            ui_click_down(popup_to_logical_x(GET_X_LPARAM(lp)), popup_to_logical_y(GET_Y_LPARAM(lp)), 0, false);
            return 0;
        case WM_LBUTTONDBLCLK:
            SetFocus(hwnd);
            ui_click_down(popup_to_logical_x(GET_X_LPARAM(lp)), popup_to_logical_y(GET_Y_LPARAM(lp)), 0, true);
            return 0;
        case WM_MOUSEMOVE:
            ui_hover_move(popup_to_logical_x(GET_X_LPARAM(lp)), popup_to_logical_y(GET_Y_LPARAM(lp)), (wp & MK_LBUTTON) != 0);
            return 0;
        case WM_LBUTTONUP:
            ReleaseCapture();
            ui_click_up(popup_to_logical_x(GET_X_LPARAM(lp)), popup_to_logical_y(GET_Y_LPARAM(lp)), 0);
            return 0;
        case WM_MOUSEWHEEL: {
            POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ScreenToClient(hwnd, &pt);
            ui_scroll_wheel(popup_to_logical_x(pt.x), popup_to_logical_y(pt.y), GET_WHEEL_DELTA_WPARAM(wp));
            return 0;
        }
        case WM_CHAR:
            ui_typed_char((uint32_t)wp);
            return 0;
        case WM_KEYDOWN: {
            int k = translate_vk(wp);
            if (k != 0) ui_pressed_key(k, (GetKeyState(VK_SHIFT) & 0x8000) != 0);
            return 0;
        }
        case WM_DROPFILES:
            handle_wm_dropfiles((HDROP)wp);
            return 0;
        case WM_CLOSE:
            popupOpen = false;
            return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

int platform_run_loop(void) {
    timeBeginPeriod(1);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    HINSTANCE hInst = GetModuleHandleA(NULL);

    HICON appIcon = LoadIconA(hInst, MAKEINTRESOURCEA(101));

    WNDCLASSA wcM;
    memset(&wcM, 0, sizeof(wcM));
    wcM.lpfnWndProc = agustina_wnd_proc;
    wcM.hInstance = hInst;
    wcM.lpszClassName = "agustinaWindow";
    wcM.hIcon = appIcon;
    wcM.hCursor = LoadCursor(NULL, IDC_HAND);
    RegisterClassA(&wcM);

    WNDCLASSA wcP;
    memset(&wcP, 0, sizeof(wcP));
    wcP.style = CS_DBLCLKS;
    wcP.lpfnWndProc = popup_wnd_proc;
    wcP.hInstance = hInst;
    wcP.lpszClassName = "uiWindow";
    wcP.hIcon = appIcon;
    wcP.hCursor = LoadCursor(NULL, IDC_ARROW);
    RegisterClassA(&wcP);

    DWORD exStyle = WS_EX_LAYERED | WS_EX_TOOLWINDOW | (alwaysOnTop ? WS_EX_TOPMOST : 0);

    agustinaHwnd = CreateWindowExA(exStyle, wcM.lpszClassName, "Fruit-Tunes!",
                                   WS_POPUP | WS_VISIBLE,
                                   (int)agustinaX, (int)agustinaY, agustinaCanvas.w, agustinaCanvas.h,
                                   NULL, NULL, hInst, NULL);
    DragAcceptFiles(agustinaHwnd, TRUE);
    smtc_init(agustinaHwnd);

    gPopupHwnd = CreateWindowExA(exStyle, wcP.lpszClassName, "Fruit-Tunes! ui thing",
                                 WS_POPUP,
                                 popupScreenX, popupScreenY, popupWindowW, popupWindowH,
                                 NULL, NULL, hInst, NULL);
    DragAcceptFiles(gPopupHwnd, TRUE);

    ensure_dib_section(&gPopupBmp, &gPopupBits, &gPopupBmpW, &gPopupBmpH, popupWindowW, popupWindowH);

    uint64_t lastMs = platform_get_time_ms();
    uint64_t lastTopmostCheckMs = lastMs;
    MSG msg;

    while (appRunning) {
        uint64_t frameStart = platform_get_time_ms();
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { appRunning = false; break; }
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        if (!appRunning) break;

        if (alwaysOnTop && frameStart - lastTopmostCheckMs >= 100) {
            lastTopmostCheckMs = frameStart;
            if (is_window_below_taskbar(agustinaHwnd) || (gPopupShown && is_window_below_taskbar(gPopupHwnd))) {
                platform_apply_always_on_top(true);
            }
        }

        uint64_t deltaMs = frameStart - lastMs;
        if (deltaMs > 2500) kick_audio_device_reinit();
        float dt = (float)deltaMs / 1000.0f;
        lastMs = frameStart;

        tick_ui_stuff(dt);
        smtc_tick();

        ensure_dib_section(&agustinaBmp, &agustinaBits, &agustinaBmpW, &agustinaBmpH, agustinaCanvas.w, agustinaCanvas.h);
        draw_agustina_canvas();
        present_layered(agustinaHwnd, agustinaBmp, agustinaBits, agustinaBmpW, agustinaBmpH, &agustinaCanvas, (int)agustinaX, (int)agustinaY, 255);

        if (popupAnim > 0.01f) {
            if (!gPopupShown) {
                ShowWindow(gPopupHwnd, SW_SHOWNOACTIVATE);
                platform_apply_always_on_top(alwaysOnTop);
                gPopupShown = true;
            }
            ensure_dib_section(&gPopupBmp, &gPopupBits, &gPopupBmpW, &gPopupBmpH, popupWindowW, popupWindowH);
            draw_popup_thing();
            present_layered(gPopupHwnd, gPopupBmp, gPopupBits, gPopupBmpW, gPopupBmpH, &popupCanvas, popupScreenX, popupScreenY, (uint8_t)(popupAnim * 255.0f));
        } else if (gPopupShown) {
            ShowWindow(gPopupHwnd, SW_HIDE);
            gPopupShown = false;
        }

        uint64_t elapsed = platform_get_time_ms() - frameStart;
        if (elapsed < 16) Sleep((DWORD)(16 - elapsed));
    }

    smtc_shutdown();
    if (agustinaBmp) DeleteObject(agustinaBmp);
    if (gPopupBmp) DeleteObject(gPopupBmp);
    if (gPopupHwnd) DestroyWindow(gPopupHwnd);
    if (agustinaHwnd) DestroyWindow(agustinaHwnd);
    CoUninitialize();
    timeEndPeriod(1);
    return 0;
}

#endif
