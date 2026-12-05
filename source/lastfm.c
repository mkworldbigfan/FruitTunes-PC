#include "app_state.h"
#include <time.h>

//lastfmmm
#ifdef _WIN32
#include <windows.h>
static CRITICAL_SECTION gLfmLock;
static HANDLE gLfmThread = NULL;
#else
#include <pthread.h>
static pthread_mutex_t gLfmLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t gLfmThread;
static bool gLfmThreadStarted = false;
#endif

char lastfm_username[64] = "";
bool lastfm_has_session = false;
bool g_lastfm_login_active = false;

static char lastfm_session_key[128] = "";
static bool lastfm_scrobbled_track = false;
static float lastfm_played_seconds = 0.0f;
static uint32_t lastfm_track_start_ts = 0;

static uint8_t lfm_qrcode[qrcodegen_BUFFER_LEN_FOR_VERSION(10)];
static bool lfm_qr_ready = false;
static char lfm_auth_token[128] = "";
static char lfm_auth_url[256] = "";
static float lfm_poll_timer = 0.0f;
static float lfm_done_timer = 0.0f;
static bool g_lastfm_login_done = false;
static char g_lastfm_login_status[64] = "";

static volatile bool gLfmRun = false;
static bool gLfmLockReady = false;
static bool gStartAuthReq = false;
static bool gPollAuthReq = false;
static bool gFlushQueueReq = false;
static char gPendingNpUrl[1536] = "";
static char gPendingScUrl[1536] = "";

static void lfm_lock(void) {
    if (!gLfmLockReady) return;
#ifdef _WIN32
    EnterCriticalSection(&gLfmLock);
#else
    pthread_mutex_lock(&gLfmLock);
#endif
}

static void lfm_unlock(void) {
    if (!gLfmLockReady) return;
#ifdef _WIN32
    LeaveCriticalSection(&gLfmLock);
#else
    pthread_mutex_unlock(&gLfmLock);
#endif
}

static bool extract_json_field(const char* json, const char* key, char* out, size_t outSz) {
    if (!json || !key || !out || outSz == 0) return false;
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char* p = strstr(json, pat);
    if (!p) return false;
    p = strchr(p + strlen(pat), '"');
    if (!p) return false;
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < outSz) out[i++] = *p++;
    out[i] = '\0';
    return (i > 0);
}

static void load_lfm_cfg(void) {
    char p[1152];
    glue_dir_path(p, sizeof(p), appDataDir, "lastfm.cfg");
    lfm_lock();
    FILE* f = fopen(p, "r");
    if (f) {
        char k[128] = "", u[64] = "";
        if (fscanf(f, "key=%127s\nuser=%63s", k, u) >= 1 && k[0] != '\0') {
            copy_str_safe(lastfm_session_key, sizeof(lastfm_session_key), k);
            copy_str_safe(lastfm_username, sizeof(lastfm_username), u);
            lastfm_has_session = true;
        }
        fclose(f);
    }
    lfm_unlock();
}

static void save_lfm_cfg(const char* key, const char* user) {
    platform_ensure_dir(appDataDir);
    char p[1152];
    glue_dir_path(p, sizeof(p), appDataDir, "lastfm.cfg");
    lfm_lock();
    FILE* f = fopen(p, "w");
    if (f) {
        fprintf(f, "key=%s\nuser=%s\n", key, user);
        fclose(f);
    }
    copy_str_safe(lastfm_session_key, sizeof(lastfm_session_key), key);
    copy_str_safe(lastfm_username, sizeof(lastfm_username), user);
    lastfm_has_session = true;
    lfm_unlock();
}

static void stash_offline_scrobble(const char* url) { //help, mys ogns are like 3 hours later
    if (!url || url[0] == '\0') return;
    platform_ensure_dir(appDataDir);
    char p[1152];
    glue_dir_path(p, sizeof(p), appDataDir, "lfm_queue.txt");
    lfm_lock();
    FILE* f = fopen(p, "a");
    if (f) {
        fprintf(f, "%s\n", url);
        fclose(f);
    }
    lfm_unlock();
}

static void flush_offline_scrobbles(void) {
    if (!lastfm_has_session) return;
    char p[1152];
    glue_dir_path(p, sizeof(p), appDataDir, "lfm_queue.txt");
    lfm_lock();
    FILE* f = fopen(p, "r");
    if (!f) { lfm_unlock(); return; }

    char line[1536];
    char remaining[8192];
    size_t remLen = 0;
    bool anyFailed = false;

    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (!anyFailed) {
            if (strncmp(line, "http", 4) != 0) continue;
            lfm_unlock();
            int st = 0;
            size_t bl = 0;
            char* body = platform_http_get_status(line, &st, &bl);
            free(body);
            lfm_lock();
            if (st == 200) continue;
            anyFailed = true;
        }
        if (!line[0]) continue;
        size_t l = strlen(line);
        if (remLen + l + 2 < sizeof(remaining)) {
            memcpy(remaining + remLen, line, l);
            remLen += l;
            remaining[remLen++] = '\n';
        }
    }
    fclose(f);

    FILE* fw = fopen(p, "w");
    if (fw) {
        if (remLen > 0) fwrite(remaining, 1, remLen, fw);
        fclose(fw);
    }
    lfm_unlock();
}

static void do_lfm_start_auth(void) {
    char url[256];
    snprintf(url, sizeof(url), "%s/lastfm/start", LASTFM_WORKER_BASE);
    int st = 0;
    size_t bl = 0;
    char* resp = platform_http_get_status(url, &st, &bl);
    if (!resp || st != 200 || resp[0] == '\0') {
        free(resp);
        lfm_lock();
        lfm_qr_ready = false;
        copy_str_safe(g_lastfm_login_status, sizeof(g_lastfm_login_status), "QR Err");
        lfm_unlock();
        return;
    }

    char tok[128] = "", aUrl[256] = "";
    bool ok = extract_json_field(resp, "token", tok, sizeof(tok)) &&
              extract_json_field(resp, "authUrl", aUrl, sizeof(aUrl));
    free(resp);
    if (!ok) {
        lfm_lock();
        lfm_qr_ready = false;
        copy_str_safe(g_lastfm_login_status, sizeof(g_lastfm_login_status), "QR Err");
        lfm_unlock();
        return;
    }

    uint8_t tempBuf[qrcodegen_BUFFER_LEN_FOR_VERSION(10)];
    uint8_t qrBuf[qrcodegen_BUFFER_LEN_FOR_VERSION(10)];
    bool qrOk = qrcodegen_encodeText(aUrl, tempBuf, qrBuf, qrcodegen_Ecc_LOW,
                                     qrcodegen_VERSION_MIN, 10, qrcodegen_Mask_AUTO, true);

    lfm_lock();
    copy_str_safe(lfm_auth_token, sizeof(lfm_auth_token), tok);
    copy_str_safe(lfm_auth_url, sizeof(lfm_auth_url), aUrl);
    if (qrOk) {
        memcpy(lfm_qrcode, qrBuf, sizeof(lfm_qrcode));
        lfm_qr_ready = true;
    } else {
        lfm_qr_ready = false;
    }
    g_lastfm_login_status[0] = '\0';
    lfm_unlock();

    platform_open_url(aUrl);
}

static void do_lfm_poll_auth(void) {
    char tok[128] = "";
    lfm_lock();
    copy_str_safe(tok, sizeof(tok), lfm_auth_token);
    lfm_unlock();
    if (!tok[0]) return;

    char url[384];
    snprintf(url, sizeof(url), "%s/lastfm/poll?token=%s", LASTFM_WORKER_BASE, tok);
    int st = 0;
    size_t bl = 0;
    char* resp = platform_http_get_status(url, &st, &bl);
    if (st == 202 || st == 0) { free(resp); return; }
    if (!resp || st != 200 || resp[0] == '\0') {
        free(resp);
        lfm_lock();
        copy_str_safe(g_lastfm_login_status, sizeof(g_lastfm_login_status), "Auth err");
        lfm_unlock();
        return;
    }

    char newKey[128] = "", newUser[64] = "";
    bool ok = extract_json_field(resp, "session_key", newKey, sizeof(newKey)) &&
              extract_json_field(resp, "username", newUser, sizeof(newUser));
    free(resp);
    if (ok) {
        save_lfm_cfg(newKey, newUser);
        lfm_lock();
        snprintf(g_lastfm_login_status, sizeof(g_lastfm_login_status), "ok! welcome %.48s!", newUser);
        g_lastfm_login_done = true;
        lfm_done_timer = 0.0f;
        lfm_unlock();
        if (isPlaying && !isPaused && !lanControlRemote && currentTrackTitle[0]) {
            reset_lastfm_track_timer();
            tell_lastfm_im_listening();
        }
    }
}

static void lfm_worker_loop(void) {
    while (gLfmRun) {
        bool doStart = false, doPoll = false, doFlush = false;
        char npUrl[1536] = "", scUrl[1536] = "";

        lfm_lock();
        if (gStartAuthReq)  { doStart = true; gStartAuthReq = false; }
        if (gPollAuthReq)   { doPoll = true;  gPollAuthReq = false; }
        if (gFlushQueueReq) { doFlush = true; gFlushQueueReq = false; }
        if (gPendingNpUrl[0]) { copy_str_safe(npUrl, sizeof(npUrl), gPendingNpUrl); gPendingNpUrl[0] = '\0'; }
        if (gPendingScUrl[0]) { copy_str_safe(scUrl, sizeof(scUrl), gPendingScUrl); gPendingScUrl[0] = '\0'; }
        lfm_unlock();

        if (!doStart && !doPoll && !doFlush && !npUrl[0] && !scUrl[0]) {
            platform_sleep_ms(120);
            continue;
        }
        if (doStart) do_lfm_start_auth();
        if (doPoll)  do_lfm_poll_auth();
        if (doFlush) flush_offline_scrobbles();
        if (npUrl[0]) {
            int st = 0; size_t bl = 0;
            char* body = platform_http_get_status(npUrl, &st, &bl);
            free(body);
        }
        if (scUrl[0]) {
            int st = 0; size_t bl = 0;
            char* body = platform_http_get_status(scUrl, &st, &bl);
            free(body);
            if (st != 200) stash_offline_scrobble(scUrl);
        }
    }
}

#ifdef _WIN32
static DWORD WINAPI lfm_thread_proc(LPVOID arg) { (void)arg; lfm_worker_loop(); return 0; }
#else
static void* lfm_thread_proc(void* arg) { (void)arg; lfm_worker_loop(); return NULL; }
#endif

void wake_up_lastfm(void) {
#ifdef _WIN32
    InitializeCriticalSection(&gLfmLock);
#endif
    gLfmLockReady = true;
    load_lfm_cfg();
    gLfmRun = true;
    if (lastfm_has_session) {
        lfm_lock();
        gFlushQueueReq = true;
        lfm_unlock();
    }
#ifdef _WIN32
    gLfmThread = CreateThread(NULL, 0, lfm_thread_proc, NULL, 0, NULL);
#else
    if (pthread_create(&gLfmThread, NULL, lfm_thread_proc, NULL) == 0) gLfmThreadStarted = true;
#endif
}

void kill_lastfm(void) {
    gLfmRun = false;
#ifdef _WIN32
    if (gLfmThread) {
        WaitForSingleObject(gLfmThread, 1500);
        CloseHandle(gLfmThread);
        gLfmThread = NULL;
    }
    if (gLfmLockReady) {
        DeleteCriticalSection(&gLfmLock);
        gLfmLockReady = false;
    }
#else
    if (gLfmThreadStarted) {
        pthread_join(gLfmThread, NULL);
        gLfmThreadStarted = false;
    }
    gLfmLockReady = false;
#endif
}

void open_lastfm_qr_thing(void) {
    lfm_lock();
    g_lastfm_login_active = true;
    g_lastfm_login_done = false;
    g_lastfm_login_status[0] = '\0';
    lfm_qr_ready = false;
    lfm_auth_token[0] = '\0';
    lfm_auth_url[0] = '\0';
    lfm_poll_timer = 0.0f;
    lfm_done_timer = 0.0f;
    gStartAuthReq = true;
    lfm_unlock();
}

void close_lastfm_qr_thing(void) {
    lfm_lock();
    g_lastfm_login_active = false;
    gStartAuthReq = false;
    gPollAuthReq = false;
    lfm_unlock();
}

void open_lastfm_in_browser(void) {
    char url[256] = "";
    lfm_lock();
    copy_str_safe(url, sizeof(url), lfm_auth_url);
    lfm_unlock();
    if (url[0] != '\0') platform_open_url(url);
}

void reset_lastfm_track_timer(void) {
    lastfm_scrobbled_track = false;
    lastfm_played_seconds = 0.0f;
    lastfm_track_start_ts = (uint32_t)time(NULL);
}

static void queue_lfm_ping(bool isScrobble) {
    if (!lastfm_has_session || currentTrackTitle[0] == '\0') return;
    char encSk[256], encArtist[384], encTrack[384], encAlbum[384];
    url_encode_stuff(lastfm_session_key, encSk, sizeof(encSk));
    url_encode_stuff(currentTrackArtist[0] ? currentTrackArtist : "Unknown Artist", encArtist, sizeof(encArtist));
    url_encode_stuff(currentTrackTitle, encTrack, sizeof(encTrack));
    url_encode_stuff(currentTrackAlbum[0] ? currentTrackAlbum : "", encAlbum, sizeof(encAlbum));

    lfm_lock();
    if (isScrobble) {
        uint32_t ts = (lastfm_track_start_ts > 0) ? lastfm_track_start_ts : (uint32_t)time(NULL);
        snprintf(gPendingScUrl, sizeof(gPendingScUrl),
                 "%s/lastfm/scrobble?sk=%s&artist=%s&track=%s&album=%s&timestamp=%lu&duration=%d",
                 LASTFM_WORKER_BASE, encSk, encArtist, encTrack, encAlbum,
                 (unsigned long)ts, (int)songDuration);
    } else {
        snprintf(gPendingNpUrl, sizeof(gPendingNpUrl),
                 "%s/lastfm/nowplaying?sk=%s&artist=%s&track=%s&album=%s&duration=%d",
                 LASTFM_WORKER_BASE, encSk, encArtist, encTrack, encAlbum, (int)songDuration);
    }
    lfm_unlock();
}

void tell_lastfm_im_listening(void) { queue_lfm_ping(false); }
void snitch_song_to_lastfm(void)    { queue_lfm_ping(true); }

void tick_lastfm_stuff(float dt) {
    if (isPlaying && !isPaused && !lanControlRemote && lastfm_has_session) {
        lastfm_played_seconds += dt;
        if (!lastfm_scrobbled_track &&
            lastfm_played_seconds >= 30.0f &&
            (songDuration <= 0.0f || lastfm_played_seconds >= songDuration * 0.5f || lastfm_played_seconds >= 240.0f)) {
            snitch_song_to_lastfm();
            lastfm_scrobbled_track = true;
        }
    }

    if (g_lastfm_login_active) {
        if (g_lastfm_login_done) {
            lfm_done_timer += dt;
            if (lfm_done_timer >= 1.5f) g_lastfm_login_active = false;
        } else if (lfm_qr_ready) {
            lfm_poll_timer += dt;
            if (lfm_poll_timer >= 2.5f) {
                lfm_poll_timer = 0.0f;
                lfm_lock();
                gPollAuthReq = true;
                lfm_unlock();
            }
        }
    }
}

static void draw_da_qr_code(FrCanvas* c, float cx, float topY, int targetPx) {
    if (!c || !lfm_qr_ready) return;
    int qrSize = qrcodegen_getSize(lfm_qrcode);
    if (qrSize <= 0) return;
    int cell = targetPx / qrSize;
    if (cell < 2) cell = 2;
    int qrW = qrSize * cell;
    int px = (int)(cx - (float)qrW * 0.5f);
    int py = (int)topY;

    draw_rect(c, px - 8, py - 8, qrW + 16, qrW + 16, fr_rgba(255, 255, 255, 255));
    for (int row = 0; row < qrSize; row++) {
        for (int col = 0; col < qrSize; col++) {
            if (qrcodegen_getModule(lfm_qrcode, col, row)) {
                draw_rect(c, px + col * cell, py + row * cell, cell, cell, fr_rgba(0, 0, 0, 255));
            }
        }
    }
}

//fuck this
void draw_lastfm_login_box(int fx, int fy, int fw, int fh) {
    int inX = fx + 8, inY = fy + 8, inW = fw - 16, inH = fh - 16;
    draw_round_box(&popupCanvas, inX, inY, inW, inH, 16, fr_rgba(8, 9, 12, 225));
    fr_canvas_set_clip(&popupCanvas, inX + 2, inY + 2, inX + inW - 2, inY + inH - 2);

    float cx = (float)(fx + fw / 2);
    draw_da_font_centered(&popupCanvas, cx, (float)(fy + 20), 0.72f, fr_rgba(255, 255, 255, 255), "Last.FM login");

    lfm_lock();
    bool ready = lfm_qr_ready;
    char stBuf[64];
    copy_str_safe(stBuf, sizeof(stBuf), g_lastfm_login_status);
    lfm_unlock();

    if (ready) draw_da_qr_code(&popupCanvas, cx, (float)(fy + 68), 166);
    else draw_da_font_centered(&popupCanvas, cx, (float)(fy + 140), 0.80f, fr_rgba(240, 240, 240, 255), "loading Qr code,,,");

    draw_da_font_centered(&popupCanvas, cx, (float)(fy + 252), 0.76f, fr_rgba(255, 255, 255, 255), "continue from browser or ur phone!");
    const char* lfmHint = "click qr to reopen Link";
    float hw = how_wide_is_text(0.60f, lfmHint);
    draw_da_font(&popupCanvas, cx - (hw + 66.0f) * 0.5f, (float)(fy + 292), 0.60f, fr_rgba(205, 205, 205, 240), lfmHint);
    draw_back_icon_pc(cx + (hw + 66.0f) * 0.5f - 26.0f, (float)(fy + 300), 58.0f, fr_rgba(220, 220, 220, 255));

    if (stBuf[0] != '\0') {
        FrColor stCol = (strncmp(stBuf, "ok", 2) == 0) ? fr_rgba(255, 255, 255, 255) : fr_rgba(220, 220, 220, 240);
        draw_da_font_centered(&popupCanvas, cx, (float)(fy + 328), 0.72f, stCol, stBuf);
    }

    fr_canvas_reset_clip(&popupCanvas);
}
