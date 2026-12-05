#ifndef _WIN32

#include "app_state.h"
#include <unistd.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <limits.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <X11/extensions/shape.h>

#define CONTEXT_MENU_W 196
#define CONTEXT_MENU_H 174

static Display* gDpy = NULL;
static int gScreen = 0;
static Window gAgustinaWin = 0;
static Window gPopupWin = 0;
static GC gAgustinaGC = 0;
static GC gPopupGC = 0;
static Visual* gArgbVisual = NULL;
static int gArgbDepth = 32;
static Colormap gColormap = 0;
static bool gPopupShown = false;
static bool gInputShapeSupported = false;
static bool gInputShapeDirty = true;
static int gInputShapeFrame = -1;
static uint64_t gLastClickMs = 0;
static uint32_t* gPopupScaledPixels = NULL;
static XRectangle* gInputShapeRects = NULL;
static size_t gInputShapeRectCapacity = 0;
static Window gContextMenuWin = 0;
static GC gContextMenuGC = 0;
static XFontStruct* gContextMenuFont = NULL;
static int gContextMenuHoverRow = -1;
static unsigned long gContextMenuBg = 0;
static unsigned long gContextMenuFg = 0;
static unsigned long gContextMenuBorder = 0;
static unsigned long gContextMenuSelected = 0;
static unsigned long gContextMenuMuted = 0;
static unsigned long gContextMenuSeparator = 0;
static bool gContextMenuColorsReady = false;

uint64_t platform_get_time_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

void platform_sleep_ms(int ms) {
    if (ms > 0) {
        struct timespec req;
        req.tv_sec = ms / 1000;
        req.tv_nsec = (long)(ms % 1000) * 1000000L;
        nanosleep(&req, NULL);
    }
}

void platform_get_exe_dir(char* out, size_t outSz) {
    char buf[1024];
    ssize_t len = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (len <= 0) { copy_str_safe(out, outSz, "."); return; }
    buf[len] = '\0';
    char* sl = strrchr(buf, '/');
    if (sl) *sl = '\0';
    copy_str_safe(out, outSz, buf);
}

void platform_get_default_music_dir(char* out, size_t outSz) {
    const char* home = getenv("HOME");
    if (home && home[0] != '\0') {
        glue_dir_path(out, outSz, home, "Music");
        struct stat st;
        if (stat(out, &st) == 0 && S_ISDIR(st.st_mode)) return;
        copy_str_safe(out, outSz, home);
        return;
    }
    copy_str_safe(out, outSz, appBaseDir);
}

void platform_ensure_dir(const char* path) {
    if (path && path[0] != '\0') mkdir(path, 0755);
}

static bool run_picker_cmd(const char* cmd, char* out, size_t outSz) {
    if (!out || outSz == 0) return false;
    FILE* fp = popen(cmd, "r");
    if (!fp) return false;
    char buf[1024] = "";
    bool ok = (fgets(buf, sizeof(buf), fp) != NULL);
    pclose(fp);
    if (!ok) return false;
    char* nl = strpbrk(buf, "\r\n");
    if (nl) *nl = '\0';
    if (buf[0] == '\0') return false;
    copy_str_safe(out, outSz, buf);
    return true;
}

bool platform_pick_folder(const char* initialDir, char* out, size_t outSz) {
    (void)initialDir;
    return run_picker_cmd("zenity --file-selection --directory --title='select a music folder !!' 2>/dev/null || kdialog --getexistingdirectory . 2>/dev/null", out, outSz);
}

bool platform_pick_image_file(char* out, size_t outSz) {
    return run_picker_cmd("zenity --file-selection --title='select a photo !' --file-filter='Images | *.png *.jpg *.jpeg *.bmp' 2>/dev/null || kdialog --getopenfilename . '*.png *.jpg *.jpeg *.bmp' 2>/dev/null", out, outSz);
}

char* platform_http_get_status(const char* url, int* outStatus, size_t* outLen) {
    if (outStatus) *outStatus = 0;
    if (outLen) *outLen = 0;
    if (!url || url[0] == '\0') return NULL;
    char cmd[2200];
    snprintf(cmd, sizeof(cmd), "curl -sL -A 'FRTN/1.0 (kirb2109@gmail.com)' --max-time 8 -w '\\n%%{http_code}' '%s' 2>/dev/null", url);
    FILE* fp = popen(cmd, "r");
    if (!fp) return NULL;
    size_t cap = 4096, len = 0;
    char* buf = (char*)malloc(cap);
    if (!buf) { pclose(fp); return NULL; }
    size_t n;
    while ((n = fread(buf + len, 1, cap - len - 1, fp)) > 0) {
        len += n;
        if (len + 512 >= cap) {
            cap *= 2;
            if (cap > 2 * 1024 * 1024) break;
            char* nb = (char*)realloc(buf, cap);
            if (!nb) break;
            buf = nb;
        }
    }
    buf[len] = '\0';
    pclose(fp);
    char* nl = strrchr(buf, '\n');
    if (nl) {
        if (outStatus) *outStatus = atoi(nl + 1);
        *nl = '\0';
        len = (size_t)(nl - buf);
    }
    if (outLen) *outLen = len;
    return buf;
}

void platform_open_url(const char* url) {
    if (!url || url[0] == '\0') return;
    pid_t pid = fork();
    if (pid == 0) {
        if (fork() == 0) {
            execlp("xdg-open", "xdg-open", url, (char*)NULL);
            _exit(127);
        }
        _exit(0);
    }
    if (pid > 0) waitpid(pid, NULL, 0);
}

static void scan_linux_struts(Window root, int* outBottom) {
    Atom strutPartial = XInternAtom(gDpy, "_NET_WM_STRUT_PARTIAL", True);
    Atom strutLegacy = XInternAtom(gDpy, "_NET_WM_STRUT", True);
    if (strutPartial == None && strutLegacy == None) return;

    Window rRet, pRet, *children = NULL;
    unsigned int nChildren = 0;
    if (!XQueryTree(gDpy, root, &rRet, &pRet, &children, &nChildren) || !children) return;

    int bestBottom = *outBottom;
    for (unsigned int i = 0; i < nChildren; i++) {
        Atom actualType;
        int actualFmt;
        unsigned long nitems, bytesAfter;
        unsigned char* data = NULL;
        long botStrut = 0;
        if (strutPartial != None &&
            XGetWindowProperty(gDpy, children[i], strutPartial, 0, 12, False, XA_CARDINAL,
                               &actualType, &actualFmt, &nitems, &bytesAfter, &data) == Success && data) {
            if (nitems >= 4) botStrut = ((long*)data)[3];
            XFree(data);
        } else if (strutLegacy != None &&
                   XGetWindowProperty(gDpy, children[i], strutLegacy, 0, 4, False, XA_CARDINAL,
                                      &actualType, &actualFmt, &nitems, &bytesAfter, &data) == Success && data) {
            if (nitems >= 4) botStrut = ((long*)data)[3];
            XFree(data);
        }
        if (botStrut >= 12 && botStrut <= 180) {
            int cand = screenH - (int)botStrut;
            if (cand < bestBottom && cand > screenH / 2) bestBottom = cand;
        }
    }
    XFree(children);
    *outBottom = bestBottom;
}

void platform_update_work_area(void) {
    if (!gDpy) return;
    Window root = RootWindow(gDpy, gScreen);
    screenW = DisplayWidth(gDpy, gScreen);
    screenH = DisplayHeight(gDpy, gScreen);
    workLeft = 0; workTop = 0; workRight = screenW; workBottom = screenH;

    unsigned long curDesk = 0;
    Atom deskAtom = XInternAtom(gDpy, "_NET_CURRENT_DESKTOP", True);
    if (deskAtom != None) {
        Atom actualType; int actualFmt; unsigned long nitems, bytesAfter; unsigned char* data = NULL;
        if (XGetWindowProperty(gDpy, root, deskAtom, 0, 1, False, XA_CARDINAL,
                               &actualType, &actualFmt, &nitems, &bytesAfter, &data) == Success && data) {
            if (nitems >= 1) curDesk = (unsigned long)((long*)data)[0];
            XFree(data);
        }
    }

    Atom prop = XInternAtom(gDpy, "_NET_WORKAREA", True);
    if (prop != None) {
        Atom actualType; int actualFmt; unsigned long nitems, bytesAfter; unsigned char* data = NULL;
        if (XGetWindowProperty(gDpy, root, prop, 0, 64, False, XA_CARDINAL,
                               &actualType, &actualFmt, &nitems, &bytesAfter, &data) == Success && data) {
            unsigned long base = curDesk * 4;
            if (base + 4 > nitems) base = 0;
            if (nitems >= base + 4) {
                long* wa = (long*)data;
                workLeft = (int)wa[base + 0];
                workTop = (int)wa[base + 1];
                workRight = (int)(wa[base + 0] + wa[base + 2]);
                workBottom = (int)(wa[base + 1] + wa[base + 3]);
            }
            XFree(data);
        }
    }
    scan_linux_struts(root, &workBottom);
}

static void set_wm_above(Window win, bool onTop) {
    if (!gDpy || !win) return;
    Atom wmState = XInternAtom(gDpy, "_NET_WM_STATE", False);
    Atom states[2] = {
        XInternAtom(gDpy, "_NET_WM_STATE_ABOVE", False),
        XInternAtom(gDpy, "_NET_WM_STATE_SKIP_TASKBAR", False)
    };
    XChangeProperty(gDpy, win, wmState, XA_ATOM, 32, PropModeReplace, (unsigned char*)states, onTop ? 2 : 1);
}

void platform_apply_always_on_top(bool onTop) {
    set_wm_above(gAgustinaWin, onTop);
    set_wm_above(gPopupWin, onTop);
}

static unsigned long context_menu_color(const char* name, unsigned long fallback) {
    XColor screenColor, exactColor;
    if (XAllocNamedColor(gDpy, DefaultColormap(gDpy, gScreen), name, &screenColor, &exactColor))
        return screenColor.pixel;
    return fallback;
}

static void draw_context_menu(void) {
    if (!gContextMenuWin || !gContextMenuGC) return;
    static const char* sizeLabels[] = { "smol", "default", "bigg" };
    const int rowTops[] = { 4, 58, 82, 106, 143 };
    const int rowHeights[] = { 26, 24, 24, 24, 26 };

    XSetForeground(gDpy, gContextMenuGC, gContextMenuBg);
    XFillRectangle(gDpy, gContextMenuWin, gContextMenuGC, 0, 0, CONTEXT_MENU_W, CONTEXT_MENU_H);
    XSetForeground(gDpy, gContextMenuGC, gContextMenuBorder);
    XDrawRectangle(gDpy, gContextMenuWin, gContextMenuGC, 0, 0, CONTEXT_MENU_W - 1, CONTEXT_MENU_H - 1);

    for (int row = 0; row < 5; row++) {
        if (row != gContextMenuHoverRow) continue;
        XSetForeground(gDpy, gContextMenuGC, gContextMenuSelected);
        XFillRectangle(gDpy, gContextMenuWin, gContextMenuGC, 2, rowTops[row], CONTEXT_MENU_W - 4, rowHeights[row]);
    }

    XSetForeground(gDpy, gContextMenuGC, gContextMenuSeparator);
    XDrawLine(gDpy, gContextMenuWin, gContextMenuGC, 7, 34, CONTEXT_MENU_W - 8, 34);
    XDrawLine(gDpy, gContextMenuWin, gContextMenuGC, 7, 137, CONTEXT_MENU_W - 8, 137);

    XSetForeground(gDpy, gContextMenuGC, gContextMenuFg);
    if (gContextMenuFont) XSetFont(gDpy, gContextMenuGC, gContextMenuFont->fid);
    XDrawString(gDpy, gContextMenuWin, gContextMenuGC, 12, 22,
                popupOpen ? "hide UI" : "open UI", popupOpen ? 7 : 7);

    XSetForeground(gDpy, gContextMenuGC, gContextMenuMuted);
    XDrawString(gDpy, gContextMenuWin, gContextMenuGC, 12, 52, "size", 13);

    XSetForeground(gDpy, gContextMenuGC, gContextMenuFg);
    for (int i = 0; i < 3; i++) {
        int baseline = rowTops[i + 1] + 17;
        XDrawString(gDpy, gContextMenuWin, gContextMenuGC, 30, baseline, sizeLabels[i], (int)strlen(sizeLabels[i]));
        if (agustinaSizePreset == i) {
            XDrawLine(gDpy, gContextMenuWin, gContextMenuGC, 11, baseline - 4, 15, baseline);
            XDrawLine(gDpy, gContextMenuWin, gContextMenuGC, 15, baseline, 22, baseline - 8);
        }
    }
    XDrawString(gDpy, gContextMenuWin, gContextMenuGC, 12, 161, "exit", 4);
}

static void close_context_menu(void) {
    if (!gContextMenuWin) return;
    XDestroyWindow(gDpy, gContextMenuWin);
    XFreeGC(gDpy, gContextMenuGC);
    if (gContextMenuFont) XFreeFont(gDpy, gContextMenuFont);
    gContextMenuWin = 0;
    gContextMenuGC = 0;
    gContextMenuFont = NULL;
    gContextMenuHoverRow = -1;
}

static int context_menu_row_at(int y) {
    if (y >= 4 && y < 30) return 0;
    if (y >= 58 && y < 82) return 1;
    if (y >= 82 && y < 106) return 2;
    if (y >= 106 && y < 130) return 3;
    if (y >= 143 && y < 169) return 4;
    return -1;
}

static void activate_context_menu_row(int row) {
    close_context_menu();
    if (row == 0) {
        popupOpen = !popupOpen;
    } else if (row >= 1 && row <= 3) {
        ui_set_agustina_size(row - 1);
    } else if (row == 4) {
        appRunning = false;
    }
}

void platform_open_context_menu(int screenX, int screenY) {
    if (!gDpy || !gAgustinaWin) return;
    close_context_menu();

    int x = screenX;
    int y = screenY;
    if (x + CONTEXT_MENU_W > screenW) x = screenW - CONTEXT_MENU_W;
    if (y + CONTEXT_MENU_H > screenH) y = screenH - CONTEXT_MENU_H;
    if (x < 0) x = 0;
    if (y < 0) y = 0;

    XSetWindowAttributes attr;
    memset(&attr, 0, sizeof(attr));
    if (!gContextMenuColorsReady) {
        gContextMenuBg = context_menu_color("#f4f4f4", WhitePixel(gDpy, gScreen));
        gContextMenuFg = context_menu_color("#202020", BlackPixel(gDpy, gScreen));
        gContextMenuBorder = context_menu_color("#777777", BlackPixel(gDpy, gScreen));
        gContextMenuSelected = context_menu_color("#cfe4ff", WhitePixel(gDpy, gScreen));
        gContextMenuMuted = context_menu_color("#666666", BlackPixel(gDpy, gScreen));
        gContextMenuSeparator = context_menu_color("#c8c8c8", BlackPixel(gDpy, gScreen));
        gContextMenuColorsReady = true;
    }
    attr.background_pixel = gContextMenuBg;
    attr.border_pixel = gContextMenuBorder;
    attr.override_redirect = True;
    attr.event_mask = ExposureMask | ButtonPressMask | PointerMotionMask;
    gContextMenuWin = XCreateWindow(gDpy, RootWindow(gDpy, gScreen), x, y,
                                    CONTEXT_MENU_W, CONTEXT_MENU_H, 1,
                                    CopyFromParent, InputOutput, CopyFromParent,
                                    CWBackPixel | CWBorderPixel | CWOverrideRedirect | CWEventMask, &attr);
    gContextMenuGC = XCreateGC(gDpy, gContextMenuWin, 0, NULL);
    gContextMenuFont = XLoadQueryFont(gDpy, "fixed");
    gContextMenuHoverRow = 0;
    XMapRaised(gDpy, gContextMenuWin);
    draw_context_menu();
    XFlush(gDpy);
}

static Window create_argb_window(int x, int y, int w, int h) {
    XSetWindowAttributes attr;
    memset(&attr, 0, sizeof(attr));
    attr.colormap = gColormap;
    attr.border_pixel = 0;
    attr.background_pixel = 0;
    attr.override_redirect = True;
    attr.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | KeyPressMask;

    Window win = XCreateWindow(gDpy, RootWindow(gDpy, gScreen), x, y, (unsigned int)w, (unsigned int)h,
                               0, gArgbDepth, InputOutput, gArgbVisual,
                               CWColormap | CWBorderPixel | CWBackPixel | CWOverrideRedirect | CWEventMask, &attr);
    set_wm_above(win, alwaysOnTop);
    return win;
}

static inline int popup_to_logical_x(int x) { return (x * POPUP_W) / popupWindowW; }
static inline int popup_to_logical_y(int y) { return (y * POPUP_H) / popupWindowH; }

static void blit_x11_pixels(Window win, GC gc, uint32_t* pixels, int w, int h) {
    if (!gDpy || !win || !pixels || w <= 0 || h <= 0) return;
    XImage* img = XCreateImage(gDpy, gArgbVisual, (unsigned int)gArgbDepth, ZPixmap, 0,
                               (char*)pixels, (unsigned int)w, (unsigned int)h, 32, 0);
    if (!img) return;
    XPutImage(gDpy, win, gc, img, 0, 0, 0, 0, (unsigned int)w, (unsigned int)h);
    img->data = NULL;
    XDestroyImage(img);
}

static bool agustina_pixel_hit_test(int x, int y) {
    if (!agustinaCanvas.pixels || x < 0 || y < 0 || x >= agustinaCanvas.w || y >= agustinaCanvas.h) return false;
    uint32_t alpha = agustinaCanvas.pixels[(size_t)y * (size_t)agustinaCanvas.w + (size_t)x] >> 24;
    return alpha >= 32;
}

static bool update_agustina_input_shape(void) {
    if (!gInputShapeSupported || !agustinaCanvas.pixels) return false;
    size_t count = 0;
    for (int y = 0; y < agustinaCanvas.h; y++) {
        int x = 0;
        while (x < agustinaCanvas.w) {
            while (x < agustinaCanvas.w && !agustina_pixel_hit_test(x, y)) x++;
            int start = x;
            while (x < agustinaCanvas.w && agustina_pixel_hit_test(x, y)) x++;
            if (start == x) continue;

            if (count == gInputShapeRectCapacity) {
                size_t newCapacity = gInputShapeRectCapacity ? gInputShapeRectCapacity * 2 : 256;
                if (newCapacity > (size_t)INT_MAX || newCapacity > SIZE_MAX / sizeof(*gInputShapeRects)) {
                    fprintf(stderr, "FruitTunes: Agustina input shape is too large; using pixel hit testing\n");
                    XShapeCombineMask(gDpy, gAgustinaWin, ShapeInput, 0, 0, None, ShapeSet);
                    gInputShapeSupported = false;
                    return false;
                }
                XRectangle* grown = (XRectangle*)realloc(gInputShapeRects, newCapacity * sizeof(*gInputShapeRects));
                if (!grown) {
                    fprintf(stderr, "FruitTunes: could not allocate Agustina input shape; using pixel hit testing\n");
                    XShapeCombineMask(gDpy, gAgustinaWin, ShapeInput, 0, 0, None, ShapeSet);
                    gInputShapeSupported = false;
                    return false;
                }
                gInputShapeRects = grown;
                gInputShapeRectCapacity = newCapacity;
            }
            XRectangle* rect = &gInputShapeRects[count++];
            rect->x = (short)start;
            rect->y = (short)y;
            rect->width = (unsigned short)(x - start);
            rect->height = 1;
        }
    }
    XShapeCombineRectangles(gDpy, gAgustinaWin, ShapeInput, 0, 0, gInputShapeRects,
                            (int)count, ShapeSet, YXBanded);
    return true;
}

static void handle_x11_key(XKeyEvent* kev) {
    char buf[8];
    KeySym ks = 0;
    int n = XLookupString(kev, buf, sizeof(buf) - 1, &ks, NULL);
    bool sh = (kev->state & ShiftMask) != 0;
    if (ks == XK_Escape && gContextMenuWin) {
        close_context_menu();
        return;
    }
    bool typing = (searchTyping || deviceRenameTarget != -2);
    if (ks == XK_Escape) ui_pressed_key(FR_KEY_ESC, sh);
    else if (ks == XK_space && !typing) ui_pressed_key(FR_KEY_SPACE, sh);
    else if (ks == XK_Return) {
        if (typing) ui_typed_char(13);
        else ui_pressed_key(FR_KEY_ENTER, sh);
    } else if (ks == XK_BackSpace) {
        if (typing) ui_typed_char(8);
        else ui_pressed_key(FR_KEY_BACKSPACE, sh);
    } else if (ks == XK_Tab) ui_pressed_key(FR_KEY_TAB, sh);
    else if (ks == XK_Left) ui_pressed_key(FR_KEY_LEFT, sh);
    else if (ks == XK_Right) ui_pressed_key(FR_KEY_RIGHT, sh);
    else if (ks == XK_Up) ui_pressed_key(FR_KEY_UP, sh);
    else if (ks == XK_Down) ui_pressed_key(FR_KEY_DOWN, sh);
    else if (n > 0) ui_typed_char((uint32_t)(unsigned char)buf[0]);
}

int platform_run_loop(void) {
    gDpy = XOpenDisplay(NULL);
    if (!gDpy) return 1;
    gScreen = DefaultScreen(gDpy);

    XVisualInfo vinfo;
    if (XMatchVisualInfo(gDpy, gScreen, 32, TrueColor, &vinfo)) {
        gArgbVisual = vinfo.visual; gArgbDepth = 32;
    } else {
        gArgbVisual = DefaultVisual(gDpy, gScreen); gArgbDepth = DefaultDepth(gDpy, gScreen);
    }
    gColormap = XCreateColormap(gDpy, RootWindow(gDpy, gScreen), gArgbVisual, AllocNone);
    platform_update_work_area();

    gAgustinaWin = create_argb_window((int)agustinaX, (int)agustinaY, agustinaCanvas.w, agustinaCanvas.h);
    gPopupWin = create_argb_window(popupScreenX, popupScreenY, popupWindowW, popupWindowH);
    gAgustinaGC = XCreateGC(gDpy, gAgustinaWin, 0, NULL);
    gPopupGC = XCreateGC(gDpy, gPopupWin, 0, NULL);
    int shapeEventBase = 0, shapeErrorBase = 0, shapeMajor = 0, shapeMinor = 0;
    gInputShapeSupported = XShapeQueryExtension(gDpy, &shapeEventBase, &shapeErrorBase) &&
                          XShapeQueryVersion(gDpy, &shapeMajor, &shapeMinor) &&
                          (shapeMajor > 1 || (shapeMajor == 1 && shapeMinor >= 1));
    if (!gInputShapeSupported) {
        fprintf(stderr, "FruitTunes: X11 input shapes unavailable; using pixel hit testing\n");
    }

    XMapWindow(gDpy, gAgustinaWin);
    XFlush(gDpy);

    uint64_t lastMs = platform_get_time_ms();
    int prevMw = agustinaCanvas.w, prevMh = agustinaCanvas.h;
    int prevPopupW = popupWindowW, prevPopupH = popupWindowH;

    while (appRunning) {
        uint64_t frameStart = platform_get_time_ms();
        while (XPending(gDpy) > 0) {
            XEvent ev;
            XNextEvent(gDpy, &ev);
            if (ev.xany.window == gContextMenuWin && gContextMenuWin) {
                if (ev.type == Expose) {
                    draw_context_menu();
                } else if (ev.type == MotionNotify) {
                    int row = context_menu_row_at(ev.xmotion.y);
                    if (row != gContextMenuHoverRow) {
                        gContextMenuHoverRow = row;
                        draw_context_menu();
                    }
                } else if (ev.type == ButtonPress) {
                    int row = ev.xbutton.button == Button1 ? context_menu_row_at(ev.xbutton.y) : -1;
                    if (row >= 0) activate_context_menu_row(row);
                    else close_context_menu();
                }
            } else if (ev.xany.window == gAgustinaWin) {
                if (gContextMenuWin && ev.type == ButtonPress) close_context_menu();
                if (ev.type == ButtonPress) {
                    bool sh = (ev.xbutton.state & ShiftMask) != 0;
                    int btn = (ev.xbutton.button == Button3) ? 2 : ((ev.xbutton.button == Button2) ? 1 : ((ev.xbutton.button == Button1) ? 0 : -1));
                    if (btn >= 0 && agustina_pixel_hit_test(ev.xbutton.x, ev.xbutton.y))
                        poke_agustina_down(ev.xbutton.x_root, ev.xbutton.y_root, btn, sh);
                } else if (ev.type == MotionNotify) {
                    drag_agustina_around(ev.xmotion.x_root, ev.xmotion.y_root);
                } else if (ev.type == ButtonRelease && ev.xbutton.button == Button1) {
                    let_go_of_agustina(ev.xbutton.x_root, ev.xbutton.y_root, 0, (ev.xbutton.state & ShiftMask) != 0);
                } else if (ev.type == KeyPress) {
                    handle_x11_key(&ev.xkey);
                }
            } else if (ev.xany.window == gPopupWin) {
                if (gContextMenuWin && ev.type == ButtonPress) close_context_menu();
                if (ev.type == ButtonPress) {
                    int lx = popup_to_logical_x(ev.xbutton.x);
                    int ly = popup_to_logical_y(ev.xbutton.y);
                    if (ev.xbutton.button == Button1) {
                        uint64_t now = platform_get_time_ms();
                        bool dbl = (now - gLastClickMs < 320);
                        gLastClickMs = now;
                        ui_click_down(lx, ly, 0, dbl);
                    } else if (ev.xbutton.button == Button4) ui_scroll_wheel(lx, ly, 120);
                    else if (ev.xbutton.button == Button5) ui_scroll_wheel(lx, ly, -120);
                } else if (ev.type == MotionNotify) {
                    ui_hover_move(popup_to_logical_x(ev.xmotion.x), popup_to_logical_y(ev.xmotion.y), (ev.xmotion.state & Button1Mask) != 0);
                } else if (ev.type == ButtonRelease && ev.xbutton.button == Button1) {
                    ui_click_up(popup_to_logical_x(ev.xbutton.x), popup_to_logical_y(ev.xbutton.y), 0);
                } else if (ev.type == KeyPress) {
                    handle_x11_key(&ev.xkey);
                }
            }
        }

        float dt = (float)(frameStart - lastMs) / 1000.0f;
        lastMs = frameStart;

        tick_ui_stuff(dt);

        if (agustinaCanvas.w != prevMw || agustinaCanvas.h != prevMh) {
            XResizeWindow(gDpy, gAgustinaWin, (unsigned int)agustinaCanvas.w, (unsigned int)agustinaCanvas.h);
            prevMw = agustinaCanvas.w;
            prevMh = agustinaCanvas.h;
            gInputShapeDirty = true;
        }
        if (popupWindowW != prevPopupW || popupWindowH != prevPopupH) {
            XResizeWindow(gDpy, gPopupWin, (unsigned int)popupWindowW, (unsigned int)popupWindowH);
            free(gPopupScaledPixels);
            gPopupScaledPixels = NULL;
            prevPopupW = popupWindowW;
            prevPopupH = popupWindowH;
        }
        XMoveWindow(gDpy, gAgustinaWin, (int)agustinaX, (int)agustinaY);
        draw_agustina_canvas();
        if (gInputShapeSupported && (gInputShapeDirty || gInputShapeFrame != global10FpsFrame)) {
            update_agustina_input_shape();
            gInputShapeDirty = false;
            gInputShapeFrame = global10FpsFrame;
        }
        blit_x11_pixels(gAgustinaWin, gAgustinaGC, agustinaCanvas.pixels, agustinaCanvas.w, agustinaCanvas.h);

        if (popupAnim > 0.01f) {
            if (!gPopupShown) { XMapWindow(gDpy, gPopupWin); gPopupShown = true; }
            XMoveWindow(gDpy, gPopupWin, popupScreenX, popupScreenY);
            draw_popup_thing();
            if (!gPopupScaledPixels) {
                gPopupScaledPixels = (uint32_t*)calloc((size_t)popupWindowW * (size_t)popupWindowH, sizeof(uint32_t));
            }
            if (gPopupScaledPixels) {
                stretch_canvas_to_buf(gPopupScaledPixels, popupWindowW, popupWindowH, &popupCanvas);
                blit_x11_pixels(gPopupWin, gPopupGC, gPopupScaledPixels, popupWindowW, popupWindowH);
            }
        } else if (gPopupShown) {
            XUnmapWindow(gDpy, gPopupWin);
            gPopupShown = false;
        }

        XFlush(gDpy);
        uint64_t elapsed = platform_get_time_ms() - frameStart;
        if (elapsed < 16) platform_sleep_ms((int)(16 - elapsed));
    }

    free(gPopupScaledPixels); gPopupScaledPixels = NULL;
    free(gInputShapeRects); gInputShapeRects = NULL;
    close_context_menu();
    XFreeGC(gDpy, gAgustinaGC);
    XFreeGC(gDpy, gPopupGC);
    XDestroyWindow(gDpy, gPopupWin);
    XDestroyWindow(gDpy, gAgustinaWin);
    XFreeColormap(gDpy, gColormap);
    XCloseDisplay(gDpy);
    return 0;
}

#endif
