#include "app_state.h"

#ifdef _WIN32
#define strcasecmp _stricmp
#endif

#define BTN_NONE     (-1)
#define BTN_SETTINGS 0
#define BTN_LYRICS   1
#define BTN_FILES    2
#define BTN_CLOSE    3
#define BTN_PREV     4
#define BTN_PLAY     5
#define BTN_NEXT     6

#define LM_VOLBAR_H  36
#define LM_CX_OFF    216
#define LM_CW        194

typedef enum {
    GUSTINA_NOTHING,
    GUSTINA_BOP_LEFT,
    GUSTINA_BOP_RIGHT,
    GUSTINA_IDLE
} GustinaState;

typedef struct {
    bool active;
    float x, y;
    float vx, vy;
    float angle, angVel;
    float scale;
    float age, life;
    int frameOff;
} TouchStar;

typedef struct {
    TouchStar items[MAX_TOUCH_STARS];
    int next;
} StarPool;

// Agustina fisica R_μν - (1/2) R g_μν + Λ g_μν = (8πG / c⁴) T_μν
static float agustinaScale = 0.65f;
static float agustinaVx = 0.0f;
static bool agustinaDragging = false;
static int dragStartMouseX = 0, dragStartMouseY = 0;
static float dragOffsetX = 0.0f, dragOffsetY = 0.0f;
static float lastDragMouseX = 0.0f, lastDragMouseY = 0.0f;
static float gustinaSquashTime = 0.0f;
static GustinaState gustinaState = GUSTINA_NOTHING;
static int gustinaFrame = 0;
static float gustinaFrameTimer = 0.0f;
static float beatPulseVal = 0.0f;
static float agustinaDragStarDist = 0.0f;

// popuop cosa
static bool popupOnLeft = true;
static float uiElapsedTime = 0.0f;
static float global10FpsTimer = 0.0f;
static float bgScrollX = 0.0f, bgScrollY = 0.0f;
static float coverBgPanX = 0.0f, coverBgPanY = 0.0f;
static float repeatFade = 0.0f;
static float noLyricsFocus = 0.0f;
static float longBreakFocus = 0.0f;
static float idleDimFocus = 0.0f;
static float idleTimer = 0.0f;
static float appStateSaveTimer = 0.0f;

static StarPool popupStars;
static StarPool agustinaStars;

static float menuSlideProgress = 0.0f;
static int activeSubView = 1;
static float subCrossX = 0.0f;
static float filesTabSlideX = 0.0f;
static float filesSelY = 80.0f;
static bool filesSelYInit = false;
static int lastPreviewSelIdx = -1;
static float filesPreviewFade = 1.0f;
static int settingsCursor = 0;
static int settingsScroll = 0;
static float settingsBracketY = 122.0f;
static float settingsSelY = 86.0f;
static float settingsTogglePop = 0.0f;
static int settingsPopRow = -1;
static FrImage gHaloGlowImg = { 0, 0, NULL };

// controles
static int pressedButton = BTN_NONE;
static bool scrubbingWave = false;
static bool volBarDragging = false;
static bool deviceMenuOpen = false;
static float volMenuAnim = 0.0f;
static bool devicePairTab = false;
static float volSubAnim = 0.0f;
static int deviceListScroll = 0;
static char deviceEditBuf[40] = "";
static char pairNoticeText[64] = "";
static float pairNoticeTimer = 0.0f;
static bool pairNoticeIsFav = false;
static float pairNoticeElapsed = 0.0f;

static bool plPickerOpen = false;
static char plPickerTrackPath[1024] = "";
static char plPickerTrackTitle[256] = "";
static PlaylistInfo plPickerList[MAX_MANAGED_PLAYLISTS];
static int plPickerCount = 0;
static int plPickerScroll = 0;

static int plNameModalMode = 0;
static char plNameEditBuf[64] = "";
static char plEditTargetPath[1024] = "";

static bool plAddSongMode = false;
static char plAddSongTargetPath[1024] = "";
static char plAddSongTargetName[128] = "";
static FrImage plAddTargetCover = { 0, 0, NULL };
static bool plAddHasCover = false;

static float rand_unit_f(void) {
    return (float)(rand() & 0x7FFF) / 32767.0f;
}

static bool hit_circle(int x, int y, float cx, float cy, float r) {
    float dx = (float)x - cx;
    float dy = (float)y - cy;
    return (dx * dx + dy * dy) <= (r * r);
}

void pop_lil_toast(const char* msg, float dur) {
    if (!msg) return;
    copy_str_safe(pairNoticeText, sizeof(pairNoticeText), msg);
    pairNoticeIsFav = false;
    pairNoticeElapsed = 0.0f;
    float tw = how_wide_is_text(0.76f, pairNoticeText);
    if (tw > 160.0f) {
        float need = 2.2f + (tw - 160.0f) / 36.0f;
        if (need > 5.0f) need = 5.0f;
        if (dur < need) dur = need;
    }
    pairNoticeTimer = dur;
}

static void pop_fav_toast(float dur) {
    pairNoticeText[0] = '\0';
    pairNoticeIsFav = true;
    pairNoticeElapsed = 0.0f;
    pairNoticeTimer = dur;
}

static void load_pl_add_cover(const char* m3uPath) {
    fr_image_free(&plAddTargetCover);
    plAddHasCover = false;
    if (!m3uPath || m3uPath[0] == '\0') return;
    FILE* f = fopen(m3uPath, "r");
    if (!f) return;
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        char* nl = strpbrk(line, "\r\n");
        if (nl) *nl = '\0';
        if (strncmp(line, "#EXTIMG:", 8) == 0 && line[8] != '\0') {
            if (yoink_pic_file(line + 8, &plAddTargetCover)) plAddHasCover = true;
            break;
        }
    }
    fclose(f);
}

static int files_list_top(int fy) {
    if (plAddSongMode) return fy + 124;
    if (searchTyping || searchFilter[0] != '\0') return fy + 108;
    return fy + 80;
}

static int files_vis_rows(void) {
    if (plAddSongMode || searchTyping || searchFilter[0] != '\0') return 7;
    return 8;
}

static void submit_device_rename(void) {
    if (deviceRenameTarget == -1) rename_my_pc(deviceEditBuf);
    else if (deviceRenameTarget >= 0) rename_lan_device(deviceRenameTarget, deviceEditBuf);
    deviceRenameTarget = -2;
}

// ESTRELLITASSSS
static void yeet_stars_into_pool(StarPool* pool, float x, float y, int count, bool bigSpread) {
    if (!touchStarsEnabled || !pool || count <= 0) return;
    for (int i = 0; i < count; i++) {
        TouchStar* s = &pool->items[pool->next];
        pool->next = (pool->next + 1) % MAX_TOUCH_STARS;
        float t = ((float)i + 0.5f) / (float)count;
        float spread = (t - 0.5f) * 2.0f + (rand_unit_f() - 0.5f) * (bigSpread ? 0.50f : 0.45f);
        float speedX = spread * (115.0f + rand_unit_f() * (bigSpread ? 75.0f : 65.0f));
        if (fabsf(speedX) < 25.0f) speedX = (speedX >= 0.0f) ? 33.0f : -33.0f;

        s->active = true;
        s->x = x + (rand_unit_f() - 0.5f) * (bigSpread ? 14.0f : 10.0f);
        s->y = y + (rand_unit_f() - 0.5f) * (bigSpread ? 14.0f : 10.0f);
        s->vx = speedX;
        s->vy = -(bigSpread ? (105.0f + rand_unit_f() * 105.0f) : (95.0f + rand_unit_f() * 95.0f));
        s->angle = (rand_unit_f() - 0.5f) * (bigSpread ? 1.6f : 1.4f);
        s->angVel = (rand_unit_f() - 0.5f) * (bigSpread ? 11.0f : 10.0f);
        s->scale = (bigSpread ? 0.26f : 0.24f) + rand_unit_f() * (bigSpread ? 0.14f : 0.12f);
        s->age = 0.0f;
        s->life = (bigSpread ? 0.58f : 0.55f) + rand_unit_f() * (bigSpread ? 0.32f : 0.30f);
        s->frameOff = rand() & 1;
    }
}

static void tick_star_pool(StarPool* pool, float dt, float drag, float maxY) {
    for (int i = 0; i < MAX_TOUCH_STARS; i++) {
        TouchStar* s = &pool->items[i];
        if (!s->active) continue;
        s->age += dt;
        if (s->age >= s->life || s->y > maxY) { s->active = false; continue; }
        s->vx *= drag;
        s->vy += 480.0f * dt;
        s->x += s->vx * dt;
        s->y += s->vy * dt;
        s->angle += s->angVel * dt;
    }
}

static void draw_star_pool(const StarPool* pool, FrCanvas* c) {
    for (int i = 0; i < MAX_TOUCH_STARS; i++) {
        const TouchStar* s = &pool->items[i];
        if (!s->active) continue;
        float u = s->age / s->life;
        if (u > 1.0f) u = 1.0f;
        float alpha = (u < 0.55f) ? 1.0f : (1.0f - (u - 0.55f) / 0.45f);
        float popSc = (u < 0.12f) ? (0.45f + (u / 0.12f) * 0.55f) : (1.0f - u * 0.25f);
        const FrImage* st = &gAssets.iconStar[(global10FpsFrame ^ s->frameOff) & 1];
        spin_and_slap_pic(c, st, s->x, s->y, s->scale * popSc, s->angle, alpha);
    }
}

void pop_click_stars(float x, float y) {
    yeet_stars_into_pool(&popupStars, x, y, 3 + (rand() % 3), false);
}

void squish_agustina(void) {
    gustinaSquashTime = 0.001f;
    bonk_squash_sfx();
}

// estoy viendo smiling friends mientras hago esto ESE ES JARED FOGLE????
static bool draw_icon_pair(const FrImage pair[2], float cx, float cy, float targetPx, float alpha, const FrColor* tint, float tintMix) {
    const FrImage* img = &pair[global10FpsFrame & 1];
    if (!img->pixels) img = &pair[0];
    if (img->pixels && img->w > 0 && img->h > 0) {
        int m = (img->w > img->h) ? img->w : img->h;
        float sc = targetPx / (float)m;
        slap_pic_centered(&popupCanvas, img, cx, cy, sc, sc, false, alpha, tint, tintMix);
        return true;
    }
    return false;
}

void draw_back_icon_pc(float cx, float cy, float targetPx, FrColor col) {
    draw_icon_pair(gAssets.iconBack, cx, cy, targetPx, (float)col.a / 255.0f, &col, 1.0f);
}

static void draw_icon_or_txt(const FrImage pair[2], float cx, float cy, float targetPx, float alpha,
                             const char* fallbackTxt, float fbScale, float fbOffY) {
    if (!draw_icon_pair(pair, cx, cy, targetPx, alpha, NULL, 0.0f)) {
        draw_da_font_centered(&popupCanvas, cx, cy + fbOffY, fbScale, fr_rgba(255, 255, 255, (uint8_t)(255.0f * alpha)), fallbackTxt);
    }
}

static void draw_playlist_icon(float cx, float cy, float targetPx, float alpha) {
    if (!draw_icon_pair(gAssets.iconPlaylist, cx, cy, targetPx, alpha, NULL, 0.0f)) {
        uint8_t a = (uint8_t)(255.0f * alpha);
        int x0 = (int)(cx - targetPx * 0.42f);
        int y0 = (int)(cy - targetPx * 0.34f);
        int w = (int)(targetPx * 0.84f);
        draw_rect(&popupCanvas, x0, y0, w, 3, fr_rgba(255, 255, 255, a));
        draw_rect(&popupCanvas, x0, y0 + 7, w, 3, fr_rgba(255, 255, 255, a));
        draw_rect(&popupCanvas, x0, y0 + 14, w * 2 / 3, 3, fr_rgba(255, 255, 255, a));
    }
}

static const FrImage* dev_icon_img(FrDeviceType t) {
    int f = global10FpsFrame & 1;
    if (t == DEV_TYPE_3DS)   return &gAssets.icon3ds[f];
    if (t == DEV_TYPE_WII)   return &gAssets.iconWii[f];
    if (t == DEV_TYPE_PHONE) return &gAssets.iconPhone[f];
    return &gAssets.iconPc[f];
}

static float fit_icon_scale(const FrImage* img, float targetSize) {
    if (!img || img->w <= 0 || img->h <= 0) return 0.50f;
    int m = (img->w > img->h) ? img->w : img->h;
    return targetSize / (float)m;
}

static const char* dev_short_tag(FrDeviceType t) {
    if (t == DEV_TYPE_3DS) return "3DS";
    if (t == DEV_TYPE_WII) return "WII";
    if (t == DEV_TYPE_PHONE) return "PHN";
    return "PC";
}

// agustina fisicas
static float agustina_size_factor(int preset) {
    if (preset == 0) return 0.75f;
    if (preset == 2) return 1.25f;
    return 1.0f;
}

static int agustina_win_w(void) {
    int baseW = (gAssets.gustinaIdle[0].w > 0) ? gAssets.gustinaIdle[0].w : 482;
    return (int)((float)baseW * agustinaScale) + (int)(96.0f * agustina_size_factor(agustinaSizePreset));
}

static int agustina_win_h(void) {
    int baseH = (gAssets.gustinaIdle[0].h > 0) ? gAssets.gustinaIdle[0].h : 612;
    return (int)((float)baseH * agustinaScale) + (int)(80.0f * agustina_size_factor(agustinaSizePreset));
}

static const char* agustina_size_name(int preset) {
    static const char* const names[] = { "small", "default", "bigger" };
    if (preset < 0 || preset >= 3) preset = 1;
    return names[preset];
}

static float agustina_anchor_frac(void) {
    return (workBottom >= screenH - 4) ? 0.930f : 0.750f;
}

static float agustina_pivot_local_y(void) {
    int baseH = (gAssets.gustinaIdle[0].h > 0) ? gAssets.gustinaIdle[0].h : 612;
    float drawH = (float)baseH * agustinaScale;
    float spriteTopLocal = (float)agustinaCanvas.h - 24.0f * agustina_size_factor(agustinaSizePreset) - drawH;
    return spriteTopLocal + drawH * agustina_anchor_frac();
}

static float agustina_floor_y(void) {
    return (float)workBottom - agustina_pivot_local_y();
}

static void get_frame_rect(int* fx, int* fy, int* fw, int* fh) {
    *fw = 520;
    *fh = 400;
    *fx = popupOnLeft ? 20 : 80;
    *fy = 44;
}

static void place_popup_next_to_agustina(void) {
    int mw = agustina_win_w();
    int mh = agustina_win_h();
    float sizeFactor = agustina_size_factor(agustinaSizePreset);
    popupOnLeft = ((agustinaX + (float)mw * 0.5f) >= (float)(workLeft + workRight) * 0.5f);

    popupScreenX = popupOnLeft ? (int)(agustinaX - (float)popupWindowW + 108.0f * sizeFactor)
                               : (int)(agustinaX + (float)mw - 108.0f * sizeFactor);
    popupScreenY = (int)(agustinaY + (float)mh - 14.0f * sizeFactor - (float)popupWindowH - 8.0f * sizeFactor);

    if (popupScreenX < workLeft + 4) popupScreenX = workLeft + 4;
    if (popupScreenX + popupWindowW > workRight - 4) popupScreenX = workRight - popupWindowW - 4;
    if (popupScreenY < workTop + 4) popupScreenY = workTop + 4;
    if (popupScreenY + popupWindowH > workBottom + 34) popupScreenY = workBottom + 34 - popupWindowH;
}

static void nuke_open_overlays(void) {
    if (g_lastfm_login_active) close_lastfm_qr_thing();
    searchTyping = false;
    deviceMenuOpen = false;
    deviceRenameTarget = -2;
    plPickerOpen = false;
    plNameModalMode = 0;
}

// playlista
static void open_playlist_picker(const char* trackPath, const char* trackTitle) {
    if (!trackPath || trackPath[0] == '\0') return;
    copy_str_safe(plPickerTrackPath, sizeof(plPickerTrackPath), trackPath);
    copy_str_safe(plPickerTrackTitle, sizeof(plPickerTrackTitle), (trackTitle && trackTitle[0]) ? trackTitle : just_the_filename(trackPath));
    plPickerCount = grab_all_playlists(plPickerList, MAX_MANAGED_PLAYLISTS);
    plPickerScroll = 0;
    plPickerOpen = true;
    plNameModalMode = 0;
    plNameEditBuf[0] = '\0';
    deviceMenuOpen = false;
}

static void submit_playlist_name(void) {
    if (plNameEditBuf[0] == '\0') { plNameModalMode = 0; return; }
    if (plNameModalMode == 1 || plNameModalMode == 2) {
        char resPath[1024] = "";
        bool ok = (plNameModalMode == 1)
            ? make_new_playlist(plNameEditBuf, resPath, sizeof(resPath))
            : rename_da_playlist(plEditTargetPath, plNameEditBuf, resPath, sizeof(resPath));
        if (ok) {
            pop_lil_toast((plNameModalMode == 1) ? "created playlist!" : "playlist renamed !!", 1.6f);
            if (filesTab == 1 && !inPlaylistView) {
                switch_filezz_tab(1);
                for (int i = 0; i < fileCount; i++) {
                    if (strcasecmp(fileList[i].fullPath, resPath) == 0) {
                        selectedFile = i;
                        if (plNameModalMode == 1 && selectedFile >= 8) scrollOffset = selectedFile - 7;
                        break;
                    }
                }
                previewIdx = -1;
                update_lil_preview();
            }
        } else {
            pop_lil_toast((plNameModalMode == 1) ? "uhm... invalid..." : "failed rename uhmm,,,,", 1.5f);
        }
    } else if (plNameModalMode == 3) {
        char created[1024] = "";
        if (make_new_playlist(plNameEditBuf, created, sizeof(created))) {
            if (plPickerTrackPath[0] != '\0') shove_song_in_playlist(created, plPickerTrackPath);
            plPickerCount = grab_all_playlists(plPickerList, MAX_MANAGED_PLAYLISTS);
            pop_lil_toast("created and added track !", 1.6f);
        } else {
            pop_lil_toast("uhm... invalid...", 1.5f);
        }
    }
    plNameModalMode = 0;
    plNameEditBuf[0] = '\0';
}

static void flip_play_pause(void) {
    if (lanControlRemote) { yeet_lan_cmd("PLAYPAUSE"); return; }
    if (isPlaying) {
        pause_or_unpause_song(!isPaused);
        if (!isPaused) dibs_local_playback();
    } else if (playCount > 0) {
        float resPos = savedResumePos;
        savedResumePos = 0.0f;
        dibs_local_playback();
        int idx = (playingFileIdx >= 0 && playingFileIdx < playCount) ? playingFileIdx : 0;
        play_queue_idx(idx, TRANS_NONE);
        if (resPos > 0.5f && (songDuration <= 0.0f || resPos < songDuration - 0.5f)) {
            skip_song_to_sec(resPos);
        }
    } else {
        popupView = 1;
        pop_lil_toast("choose a sogn!!", 1.5f);
    }
}

static void skip_prev_song(void) {
    if (lanControlRemote) { yeet_lan_cmd("PREV"); return; }
    if (isPlaying && songTime > 3.0f) { skip_song_to_sec(0.0f); return; }
    savedResumePos = 0.0f;
    int cur = (playingFileIdx >= 0 && playingFileIdx < playCount) ? playingFileIdx : 0;
    int prv = next_song_idx(cur, -1);
    if (prv >= 0) { dibs_local_playback(); play_queue_idx(prv, TRANS_PREV); }
}

static void skip_next_song(void) {
    if (lanControlRemote) { yeet_lan_cmd("NEXT"); return; }
    savedResumePos = 0.0f;
    int cur = (playingFileIdx >= 0 && playingFileIdx < playCount) ? playingFileIdx : 0;
    int nxt = next_song_idx(cur, 1);
    if (nxt >= 0) { dibs_local_playback(); play_queue_idx(nxt, TRANS_NEXT); }
}

void do_media_key_cmd(int cmd) {
    bool playingNow = lanControlRemote ? (lanPeerPlaying && !lanPeerPaused) : (isPlaying && !isPaused);
    switch (cmd) {
        case 0: if (!playingNow) flip_play_pause(); break;
        case 1: if (playingNow)  flip_play_pause(); break;
        case 2: skip_next_song(); break;
        case 3: skip_prev_song(); break;
        default: break;
    }
}

static void jump_song_to_sec(float target) {
    float dur = lanControlRemote ? lanRemoteDuration : songDuration;
    if (dur <= 0.0f) return;
    if (target < 0.0f) target = 0.0f;
    if (target > dur) target = dur;
    if (lanControlRemote) {
        lanRemoteTime = target;
        char cmd[32];
        snprintf(cmd, sizeof(cmd), "SEEK|%.2f", target);
        yeet_lan_cmd(cmd);
    } else if (isPlaying) {
        skip_song_to_sec(target);
    } else if (songDuration > 0.0f) {
        songTime = target;
        savedResumePos = target;
        appStateDirty = true;
    }
}

static void nudge_song_sec(float deltaSec) {
    jump_song_to_sec((lanControlRemote ? lanRemoteTime : songTime) + deltaSec);
}

static void nudge_volume(float delta) {
    if (lanControlRemote) {
        float prev = lanRemoteVolume;
        lanRemoteVolume += delta;
        if (lanRemoteVolume < 0.0f) lanRemoteVolume = 0.0f;
        if (lanRemoteVolume > 2.5f) lanRemoteVolume = 2.5f;
        if (lanRemoteVolume != prev) {
            beep_vol_sfx();
            char cmd[32];
            snprintf(cmd, sizeof(cmd), "VOL|%.2f", lanRemoteVolume);
            yeet_lan_cmd(cmd);
        }
        return;
    }
    float prev = volumeGain;
    crank_da_volume(volumeGain + delta);
    if (volumeGain != prev) beep_vol_sfx();
}

static void set_vol_from_slider_x(int x, int fx) {
    int bx = fx + LM_CX_OFF + 8;
    int bw = LM_CW - 72;
    float frac = (float)(x - bx) / (float)bw;
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    float maxVol = lanControlRemote ? 2.5f : 1.0f;
    float target = floorf(frac * maxVol / 0.05f + 0.5f) * 0.05f;
    float cur = lanControlRemote ? lanRemoteVolume : volumeGain;
    if (fabsf(target - cur) > 0.001f) nudge_volume(target - cur);
}

static void open_selected_filezz_item(int idx, const char* dupToast) {
    if (idx < 0 || idx >= fileCount) return;
    FileEntry* e = &fileList[idx];
    if (e->is_dir) {
        if (strcmp(e->name, "..") == 0) {
            if (go_back_a_folder()) filesTabSlideX = -160.0f;
        } else {
            open_da_folder(e->fullPath);
            filesTabSlideX = 160.0f;
        }
    } else if (e->is_playlist) {
        open_da_playlist(e->fullPath);
        filesTabSlideX = 160.0f;
    } else if (plAddSongMode) {
        bool added = shove_song_in_playlist(plAddSongTargetPath, e->fullPath);
        pop_lil_toast(added ? "added !" : dupToast, 1.4f);
    } else if (lanControlRemote) {
        send_lan_remote_play(e->name, e->title);
        popupView = 0;
    } else {
        play_from_da_list(idx);
        popupView = 0;
    }
}

// mi evento de fnf
static void make_halo_glow_if_needed(void) {
    if (gHaloGlowImg.pixels) return;
    const int sz = 64;
    uint32_t* px = (uint32_t*)calloc((size_t)(sz * sz), sizeof(uint32_t));
    if (!px) return;
    for (int y = 0; y < sz; y++) {
        float dy = ((float)y + 0.5f - (float)sz * 0.5f) / ((float)sz * 0.5f);
        for (int x = 0; x < sz; x++) {
            float dx = ((float)x + 0.5f - (float)sz * 0.5f) / ((float)sz * 0.5f);
            float r2 = dx * dx + dy * dy;
            float v = (r2 < 1.0f) ? (expf(-r2 * 1.9f) * (1.0f - r2)) : 0.0f;
            if (v > 1.0f) v = 1.0f;
            px[y * sz + x] = fr_pack_premul(255, 255, 255, (uint8_t)(v * 255.0f));
        }
    }
    gHaloGlowImg.w = sz;
    gHaloGlowImg.h = sz;
    gHaloGlowImg.pixels = px;
}

static void draw_spotlight_mask(int x, int y, int w, int h, int radius,
                                float lx1, float ly1, float lx2, float ly2,
                                float r, uint8_t baseAlpha) {
    if (!popupCanvas.pixels || baseAlpha == 0 || w <= 0 || h <= 0) return;
    int rad = (radius < w / 2) ? radius : (w / 2);
    if (rad > h / 2) rad = h / 2;
    int y0 = (y > popupCanvas.clipY0) ? y : popupCanvas.clipY0;
    int y1 = (y + h < popupCanvas.clipY1) ? (y + h) : popupCanvas.clipY1;
    if (y0 >= y1) return;

    float rIn = (r > 3.0f) ? (r - 3.0f) : 0.0f;
    float rOut = r + 3.0f;
    float rIn2 = rIn * rIn, rOut2 = rOut * rOut;
    float invSpan = (rOut > rIn) ? (1.0f / (rOut - rIn)) : 1.0f;

    for (int py = y0; py < y1; py++) {
        int inset = rounded_row_inset(py - y, h, rad);
        int rx0 = (x + inset > popupCanvas.clipX0) ? (x + inset) : popupCanvas.clipX0;
        int rx1 = (x + w - inset < popupCanvas.clipX1) ? (x + w - inset) : popupCanvas.clipX1;
        if (rx0 >= rx1) continue;

        uint32_t* dstRow = popupCanvas.pixels + py * popupCanvas.w;
        float fy1 = (float)py - ly1, fy2 = (float)py - ly2;
        float fy1Sq = fy1 * fy1, fy2Sq = fy2 * fy2;

        for (int px = rx0; px < rx1; px++) {
            float fx1 = (float)px - lx1, fx2 = (float)px - lx2;
            float d1 = fx1 * fx1 + fy1Sq;
            float d2 = fx2 * fx2 + fy2Sq;
            float d2m = (d1 < d2) ? d1 : d2;
            uint32_t a;
            if (d2m <= rIn2) continue;
            if (d2m < rOut2) {
                a = (uint32_t)((float)baseAlpha * (sqrtf(d2m) - rIn) * invSpan);
                if (a == 0) continue;
            } else {
                a = baseAlpha;
            }
            uint32_t dst = dstRow[px];
            uint32_t invA = 255 - a;
            uint32_t oa = a + ((((dst >> 24) & 0xFF) * invA + 127) / 255);
            if (oa > 255) oa = 255;
            uint32_t or_ = (((dst >> 16) & 0xFF) * invA + 127) / 255;
            uint32_t og  = (((dst >> 8)  & 0xFF) * invA + 127) / 255;
            uint32_t ob  = (( dst        & 0xFF) * invA + 127) / 255;
            dstRow[px] = (oa << 24) | (or_ << 16) | (og << 8) | ob;
        }
    }
}

void setup_ui_stuff(void) {
    if (agustinaSizePreset < 0 || agustinaSizePreset > 2) agustinaSizePreset = 1;
    agustinaScale = 0.65f * agustina_size_factor(agustinaSizePreset);
    popupWindowW = (int)((float)POPUP_WIN_W * agustina_size_factor(agustinaSizePreset) + 0.5f);
    popupWindowH = (int)((float)POPUP_WIN_H * agustina_size_factor(agustinaSizePreset) + 0.5f);
    platform_update_work_area();
    int mw = agustina_win_w();
    int mh = agustina_win_h();
    fr_canvas_init(&agustinaCanvas, mw, mh);
    fr_canvas_init(&popupCanvas, POPUP_W, POPUP_H);

    if (agustinaX <= (float)workLeft || agustinaX > (float)(workRight - mw)) {
        agustinaX = (float)(workRight - mw - 36);
    }
    agustinaY = agustina_floor_y();
    settingsBracketY = 122.0f;
    repeatFade = repeatEnabled ? 1.0f : 0.0f;
    place_popup_next_to_agustina();
}

void ui_set_agustina_size(int preset) {
    if (preset < 0 || preset > 2 || preset == agustinaSizePreset) return;

    float oldScale = agustinaScale;
    int oldPreset = agustinaSizePreset;
    float oldCenterX = agustinaX + (float)agustinaCanvas.w * 0.5f;
    float oldAnchorY = agustinaY + agustina_pivot_local_y();
    agustinaScale = 0.65f * agustina_size_factor(preset);
    agustinaSizePreset = preset;

    FrCanvas resizedCanvas = { 0 };
    fr_canvas_init(&resizedCanvas, agustina_win_w(), agustina_win_h());
    if (!resizedCanvas.pixels) {
        agustinaScale = oldScale;
        agustinaSizePreset = oldPreset;
        fprintf(stderr, "FruitTunes: could not allocate canvas for the requested size\n");
        return;
    }

    FrCanvas oldCanvas = agustinaCanvas;
    agustinaCanvas = resizedCanvas;
    fr_canvas_free(&oldCanvas);
    popupWindowW = (int)((float)POPUP_WIN_W * agustina_size_factor(preset) + 0.5f);
    popupWindowH = (int)((float)POPUP_WIN_H * agustina_size_factor(preset) + 0.5f);

    agustinaX = oldCenterX - (float)agustinaCanvas.w * 0.5f;
    if (agustinaCanvas.w >= workRight - workLeft) {
        agustinaX = (float)workLeft;
    } else {
        if (agustinaX < (float)workLeft) agustinaX = (float)workLeft;
        if (agustinaX + (float)agustinaCanvas.w > (float)workRight) {
            agustinaX = (float)(workRight - agustinaCanvas.w);
        }
    }
    agustinaY = agustinaAirborne ? oldAnchorY - agustina_pivot_local_y() : agustina_floor_y();
    place_popup_next_to_agustina();
    appStateDirty = true;
}

void cleanup_ui_stuff(void) {
    fr_image_free(&gHaloGlowImg);
    fr_image_free(&plAddTargetCover);
    plAddHasCover = false;
}

void tick_ui_stuff(float dt) {
    if (dt > 0.05f) dt = 0.05f;
    uiElapsedTime += dt;
    global10FpsTimer += dt;
    if (global10FpsTimer >= 0.10f) {
        global10FpsTimer = 0.0f;
        global10FpsFrame ^= 1;
    }

    bgScrollX += 16.0f * dt;
    bgScrollY += 10.0f * dt;
    float panT = isPlaying ? songTime : uiElapsedTime;
    coverBgPanX = sinf(panT * 0.35f) * 18.0f;
    coverBgPanY = cosf(panT * 0.28f) * 14.0f;

    if (coverTransDir != TRANS_NONE) {
        coverTransProgress += dt * 3.1f;
        if (coverTransProgress >= 1.0f) { coverTransProgress = 1.0f; coverTransDir = TRANS_NONE; }
    }

    repeatFade      = step_toward_f(repeatFade, (lanControlRemote ? lanRemoteRepeat : repeatEnabled) ? 1.0f : 0.0f, dt * 4.5f);
    popupAnim       = step_toward_f(popupAnim, popupOpen ? 1.0f : 0.0f, dt * (popupOpen ? 8.0f : 9.0f));
    volMenuAnim     = step_toward_f(volMenuAnim, (deviceMenuOpen && popupView == 0) ? 1.0f : 0.0f, dt * 6.5f);
    volSubAnim      = step_toward_f(volSubAnim, devicePairTab ? 1.0f : 0.0f, dt * 7.5f);
    pairNoticeTimer = step_toward_f(pairNoticeTimer, 0.0f, dt);
    if (pairNoticeTimer > 0.0f) pairNoticeElapsed += dt;
    beatPulseVal    = step_toward_f(beatPulseVal, 0.0f, dt * 3.2f);
    settingsTogglePop = step_toward_f(settingsTogglePop, 0.0f, dt * 7.0f);

    static float playSaveAccum = 0.0f;
    if (isPlaying && !isPaused) {
        playSaveAccum += dt;
        if (playSaveAccum >= 8.0f) { playSaveAccum = 0.0f; appStateDirty = true; }
    } else {
        playSaveAccum = 0.0f;
    }

    if (gustinaSquashTime > 0.0f) {
        gustinaSquashTime += dt;
        if (gustinaSquashTime >= 0.22f) gustinaSquashTime = 0.0f;
    }

    static float workAreaCheckTimer = 0.0f;
    if (!agustinaDragging) {
        workAreaCheckTimer += dt;
        if (workAreaCheckTimer >= 1.0f) { workAreaCheckTimer = 0.0f; platform_update_work_area(); }
    }

    // agustina fisicas parte 2
    int mw = agustinaCanvas.w;
    float groundY = agustina_floor_y();
    if (!agustinaDragging) {
        if (agustinaAirborne || fabsf(agustinaVx) > 2.0f || agustinaY < groundY - 0.5f) {
            agustinaVy += 1950.0f * dt;
            agustinaX += agustinaVx * dt;
            agustinaY += agustinaVy * dt;

            if (agustinaX < (float)workLeft) {
                agustinaX = (float)workLeft;
                agustinaVx = -agustinaVx * 0.45f;
            } else if (agustinaX + (float)mw > (float)workRight) {
                agustinaX = (float)(workRight - mw);
                agustinaVx = -agustinaVx * 0.45f;
            }
            if (agustinaY < (float)workTop) {
                agustinaY = (float)workTop;
                if (agustinaVy < 0.0f) agustinaVy = -agustinaVy * 0.25f;
            }
            if (agustinaY >= groundY) {
                agustinaY = groundY;
                if (agustinaVy > 220.0f) {
                    squish_agustina();
                    yeet_stars_into_pool(&agustinaStars, (float)agustinaCanvas.w * 0.5f, agustina_pivot_local_y(), 4, true);
                    agustinaVy = -agustinaVy * 0.22f;
                    agustinaVx *= 0.65f;
                    if (fabsf(agustinaVy) < 90.0f) { agustinaVy = 0.0f; agustinaAirborne = false; }
                } else {
                    agustinaVy = 0.0f;
                    agustinaAirborne = false;
                }
            }
            if (!agustinaAirborne) {
                agustinaVx *= expf(-dt * 9.0f);
                if (fabsf(agustinaVx) < 4.0f) agustinaVx = 0.0f;
            }
        } else {
            agustinaY = groundY;
        }
    }

    place_popup_next_to_agustina(); //gautiasn

    static float remoteBeatNext = -1.0f;
    if (isPlaying && !isPaused && !lanControlRemote) {
        remoteBeatNext = -1.0f;
        bool side = false;
        if (tick_beat_bop_thingy(songTime, &side)) {
            gustinaState = side ? GUSTINA_BOP_RIGHT : GUSTINA_BOP_LEFT;
            gustinaFrame = 0;
            gustinaFrameTimer = 0.0f;
            beatPulseVal = 1.0f;
        }
    } else if (lanControlRemote && lanPeerPlaying && !lanPeerPaused) {
        float rBpm = (lanRemoteBpm >= 40.0f && lanRemoteBpm <= 240.0f) ? lanRemoteBpm : 120.0f;
        float rPeriod = 60.0f / rBpm;
        if (remoteBeatNext < 0.0f || lanRemoteTime < remoteBeatNext - rPeriod * 1.5f || lanRemoteTime > remoteBeatNext + rPeriod * 2.5f) {
            remoteBeatNext = floorf(lanRemoteTime / rPeriod) * rPeriod + rPeriod;
        }
        if (lanRemoteTime >= remoteBeatNext) {
            remoteBeatNext += rPeriod;
            beatPulseVal = 1.0f;
        }
    } else {
        remoteBeatNext = -1.0f;
    }
    if (gustinaState == GUSTINA_BOP_LEFT || gustinaState == GUSTINA_BOP_RIGHT) {
        gustinaFrameTimer += dt;
        if (gustinaFrameTimer >= 0.055f) {
            gustinaFrameTimer = 0.0f;
            if (++gustinaFrame > 2) { gustinaState = GUSTINA_IDLE; gustinaFrame = 0; }
        }
    }

    if (popupView != 0) {
        if (activeSubView != popupView && menuSlideProgress > 0.05f) {
            subCrossX = (popupView > activeSubView) ? 260.0f : -260.0f;
        }
        activeSubView = popupView;
    }
    menuSlideProgress = step_toward_f(menuSlideProgress, (popupView != 0) ? 1.0f : 0.0f, dt * 5.6f);
    subCrossX = (fabsf(subCrossX) > 0.5f) ? (subCrossX * expf(-dt * 16.0f)) : 0.0f;
    filesTabSlideX = (fabsf(filesTabSlideX) > 0.5f) ? (filesTabSlideX * expf(-dt * 15.0f)) : 0.0f;

    if (selectedFile != lastPreviewSelIdx) { lastPreviewSelIdx = selectedFile; filesPreviewFade = 0.0f; }
    filesPreviewFade = step_toward_f(filesPreviewFade, 1.0f, dt * 7.5f);

    int listTopBase = files_list_top(44);
    float targetFilesY = (float)(listTopBase + (selectedFile - scrollOffset) * 38);
    if (!filesSelYInit) { filesSelY = targetFilesY; filesSelYInit = true; }
    else filesSelY += (targetFilesY - filesSelY) * (1.0f - expf(-dt * 22.0f));

    float targetSetY = (float)(44 + 86 + (settingsCursor - settingsScroll) * 48);
    settingsBracketY += (targetSetY - settingsBracketY) * (1.0f - expf(-dt * 18.0f));
    settingsSelY     += (targetSetY - settingsSelY) * (1.0f - expf(-dt * 20.0f));

    float drag = 1.0f - 1.1f * dt;
    if (drag < 0.80f) drag = 0.80f;
    tick_star_pool(&popupStars, dt, drag, (float)POPUP_H + 30.0f);
    tick_star_pool(&agustinaStars, dt, drag, (float)agustinaCanvas.h + 30.0f);

    tick_audio_thingy(dt);
    tick_lyrics_thingy(dt);
    tick_lastfm_stuff(dt);
    tick_lan_thingy(dt);
    tick_discord_rpc(dt);

    //evento fnf 2 (local o remoto sincronizado)
    bool effPlaying = lanControlRemote ? lanPeerPlaying : isPlaying;
    float effDur = lanControlRemote ? lanRemoteDuration : songDuration;
    bool hasNonEmptyLrc = (effPlaying && lrcLineCount > 0 && currentLrcIndex >= 0 && lrcLines[currentLrcIndex].text[0] != '\0');
    bool lrcEmptyNow = (effPlaying && lyricsEnabled && lrcLineCount > 0 && currentLrcIndex >= 0 &&
                        lrcLines[currentLrcIndex].text[0] == '\0');
    bool lrcLongBreakNow = false;
    if (lrcEmptyNow) {
        float startEmptyTime = lrcLines[currentLrcIndex].timestamp;
        for (int k = currentLrcIndex - 1; k >= 0 && lrcLines[k].text[0] == '\0'; k--) {
            startEmptyTime = lrcLines[k].timestamp;
        }
        float nextTextTime = (effDur > 0.0f) ? effDur : (startEmptyTime + 20.0f);
        for (int k = currentLrcIndex + 1; k < lrcLineCount; k++) {
            if (lrcLines[k].text[0] != '\0') { nextTextTime = lrcLines[k].timestamp; break; }
        }
        if ((nextTextTime - startEmptyTime) > 15.0f) lrcLongBreakNow = true;
    }
    if (!lanControlRemote) {
        lanLocalVisFlags = (uint8_t)((lrcEmptyNow ? 1u : 0u) | (lrcLongBreakNow ? 2u : 0u));
    } else {
        lanLocalVisFlags = 0;
    }
    bool remoteEmptyNow = (lanControlRemote && lanPeerPlaying && lyricsEnabled && !hasNonEmptyLrc && ((lanRemoteVisFlags & 1u) != 0));
    bool remoteLongBreakNow = (lanControlRemote && lanPeerPlaying && !hasNonEmptyLrc && ((lanRemoteVisFlags & 2u) != 0));
    bool targetEmptyLyrics = lrcEmptyNow || remoteEmptyNow;
    bool targetLongBreak = lightEventEnabled && (lrcLongBreakNow || remoteLongBreakNow);

    bool anyActivePlay = lanControlRemote ? (lanPeerPlaying && !lanPeerPaused) : (isPlaying && !isPaused);
    if (!afkModeEnabled || !anyActivePlay || g_lastfm_login_active || popupView != 0 || deviceMenuOpen || plPickerOpen || plNameModalMode != 0) {
        idleTimer = 0.0f;
    } else {
        idleTimer += dt;
    }
    bool targetIdleDim = (afkModeEnabled && idleTimer >= 30.0f && anyActivePlay && !g_lastfm_login_active && popupView == 0 && !deviceMenuOpen && !plPickerOpen && plNameModalMode == 0 && !targetLongBreak);
    bool targetCenterFocus = targetEmptyLyrics || targetIdleDim;
    noLyricsFocus  = step_toward_f(noLyricsFocus,  targetCenterFocus ? 1.0f : 0.0f, dt * (targetCenterFocus ? 2.4f : 2.8f));
    longBreakFocus = step_toward_f(longBreakFocus, targetLongBreak   ? 1.0f : 0.0f, dt * (targetLongBreak   ? 0.9f : 1.4f));
    idleDimFocus   = step_toward_f(idleDimFocus,   targetIdleDim     ? 1.0f : 0.0f, dt * (targetIdleDim     ? 1.4f : 2.8f));

    if (appStateDirty) {
        appStateSaveTimer += dt;
        if (appStateSaveTimer >= 2.0f) { appStateSaveTimer = 0.0f; save_ur_stuff(); }
    }
}

void draw_agustina_canvas(void) { //DIBUAJR GUSTIAN
    fr_canvas_clear(&agustinaCanvas, 0);

    const FrImage* spr = &gAssets.gustinaNothing[global10FpsFrame & 1];
    if (agustinaDragging) {
        spr = &gAssets.agustinaGrab[global10FpsFrame & 1];
    } else if (agustinaAirborne) {
        spr = &gAssets.agustinaFalling;
    } else if (lanControlRemote && lanActiveRemoteType == DEV_TYPE_3DS) {
        spr = &gAssets.agustina3ds[global10FpsFrame & 1];
    } else if (!isPlaying || isPaused) {
        spr = &gAssets.gustinaNothing[global10FpsFrame & 1];
    } else if (gustinaState == GUSTINA_BOP_LEFT) {
        spr = &gAssets.gustinaBopLeft[gustinaFrame % 3];
    } else if (gustinaState == GUSTINA_BOP_RIGHT) {
        spr = &gAssets.gustinaBopRight[gustinaFrame % 3];
    } else {
        spr = &gAssets.gustinaIdle[global10FpsFrame & 1];
    }
    if (!spr || !spr->pixels) return;

    float sqX = 1.0f, sqY = 1.0f;
    if (gustinaSquashTime > 0.0f) {
        float t = gustinaSquashTime;
        if (t < 0.06f) {
            sqX = 1.18f; sqY = 0.84f;
        } else if (t < 0.145f) {
            float u = (t - 0.06f) / 0.085f;
            sqX = 1.18f + (0.96f - 1.18f) * u;
            sqY = 0.84f + (1.04f - 0.84f) * u;
        } else {
            float u = (t - 0.145f) / 0.075f;
            if (u > 1.0f) u = 1.0f;
            sqX = 0.96f + (1.0f - 0.96f) * u;
            sqY = 1.04f + (1.0f - 1.04f) * u;
        }
    }

    float scX = agustinaScale * sqX, scY = agustinaScale * sqY;
    float drawW = (float)spr->w * scX, drawH = (float)spr->h * scY;
    float pivotY = agustina_pivot_local_y();
    slap_pic(&agustinaCanvas, spr, ((float)agustinaCanvas.w - drawW) * 0.5f, pivotY - drawH * agustina_anchor_frac(),
             scX, scY, false, 1.0f, NULL, 0.0f);
    draw_star_pool(&agustinaStars, &agustinaCanvas);
}

static void draw_peek_cover(const FrImage* img, float cx, float cy, float size, float alpha) {
    if (!img || !img->pixels || img->w <= 0 || img->h <= 0 || alpha <= 0.02f || size <= 4.0f) return;
    FrColor dim = fr_rgba(120, 125, 138, 255);
    slap_pic_centered(&popupCanvas, img, cx, cy, size / (float)img->w, size / (float)img->h, false, alpha, &dim, 0.42f);
}

static void draw_white_header_bar(int x, int y, int w, int h) {
    if (!popupCanvas.pixels || w <= 0 || h <= 0) return;
    int gfx, gfy, gfw, gfh;
    get_frame_rect(&gfx, &gfy, &gfw, &gfh);

    int y0 = (y > popupCanvas.clipY0) ? y : popupCanvas.clipY0;
    int y1 = (y + h < popupCanvas.clipY1) ? (y + h) : popupCanvas.clipY1;
    if (y0 >= y1) return;

    uint32_t whitePx = fr_pack_premul(255, 255, 255, 255);
    uint32_t divPx = fr_pack_premul(220, 220, 220, 255);
    int divY = y + h - 2;

    for (int py = y0; py < y1; py++) {
        int lyr = py - (gfy + 8);
        int rowInset = (lyr >= 0 && lyr < 16) ? rounded_row_inset(lyr, 64, 16) : 0;
        int rx0 = gfx + 8 + rowInset;
        int rx1 = gfx + gfw - 8 - rowInset;
        if (rx0 < x) rx0 = x;
        if (rx1 > x + w) rx1 = x + w;
        if (rx0 < popupCanvas.clipX0) rx0 = popupCanvas.clipX0;
        if (rx1 > popupCanvas.clipX1) rx1 = popupCanvas.clipX1;
        if (rx0 >= rx1) continue;

        uint32_t col = (py >= divY) ? divPx : whitePx;
        uint32_t* dstRow = popupCanvas.pixels + py * popupCanvas.w;
        for (int px = rx0; px < rx1; px++) dstRow[px] = col;
    }
}

static void reveal_tx_meta_text(const char* src, char* out, size_t outSz, float prog, float minP, float maxP) {
    if (!out || outSz == 0) return;
    out[0] = '\0';
    if (!src || src[0] == '\0') return;
    float span = (maxP > minP) ? (maxP - minP) : 1.0f;
    float t = (prog - minP) / span;
    if (t <= 0.0f) return;
    if (t >= 1.0f) { copy_str_safe(out, outSz, src); return; }
    int totalCp = 0;
    const unsigned char* p = (const unsigned char*)src;
    while (*p) {
        if ((*p & 0xC0) != 0x80) totalCp++;
        p++;
    }
    int keep = (int)ceilf((float)totalCp * t);
    if (keep <= 0) return;
    if (keep >= totalCp) { copy_str_safe(out, outSz, src); return; }
    int seen = 0;
    size_t bytes = 0;
    p = (const unsigned char*)src;
    while (*p && bytes + 1 < outSz) {
        if ((*p & 0xC0) != 0x80) {
            if (seen >= keep) break;
            seen++;
        }
        out[bytes++] = (char)(*p++);
    }
    out[bytes] = '\0';
}

static void draw_da_player(int fx, int fy, int fw, int fh) {
    int inX = fx + 8, inY = fy + 8, inW = fw - 16, inH = fh - 16;
    const FrImage* bgCov = (lanControlRemote && hasLanCoverImg) ? &lanCoverBlurImg : &currentCoverBlur;
    const FrImage* mainCov = (lanControlRemote && hasLanCoverImg) ? &lanCoverImg : &currentCover;
    draw_blurry_pan_pic(&popupCanvas, bgCov, inX, inY, inW, inH, 16, coverBgPanX, coverBgPanY, 1.22f);
    if (lanTxActive && lanTxShowCover && !lanTxIsUpload && lanTxCoverBlurImg.pixels) {
        float progress = lanTxProgress;
        if (progress < 0.0f) progress = 0.0f;
        if (progress > 1.0f) progress = 1.0f;
        progress = smoothstep01(progress);
        draw_blurry_pan_pic_alpha(&popupCanvas, &lanTxCoverBlurImg, inX, inY, inW, inH, 16,
                                  coverBgPanX, coverBgPanY, 1.22f, progress);
    }
    draw_round_box(&popupCanvas, inX, inY, inW, inH, 16, fr_rgba(12, 13, 18, 125));

    bool effRep = lanControlRemote ? lanRemoteRepeat : repeatEnabled;
    bool effShuf = lanControlRemote ? lanRemoteShuffle : shuffleEnabled;
    float effVol = lanControlRemote ? lanRemoteVolume : volumeGain;
    float effTime = lanControlRemote ? lanRemoteTime : songTime;
    float effDur = lanControlRemote ? lanRemoteDuration : songDuration;
    const char* dispTitle = lanControlRemote ? lanRemoteTitle : currentTrackTitle;
    const char* dispArtist = lanControlRemote ? lanRemoteArtist : currentTrackArtist;
    const char* dispAlbum = lanControlRemote ? lanRemoteAlbum : currentTrackAlbum;
    char txTitleBuf[128], txArtistBuf[128], txAlbumBuf[128];
    if (lanTxShowCover && lanTxActive) {
        float tp = (lanTxProgress < 0.0f) ? 0.0f : ((lanTxProgress > 1.0f) ? 1.0f : lanTxProgress);
        reveal_tx_meta_text(lanTxTitle, txTitleBuf, sizeof(txTitleBuf), tp, 0.0f, 0.65f);
        reveal_tx_meta_text(lanTxArtist, txArtistBuf, sizeof(txArtistBuf), tp, 0.15f, 0.82f);
        reveal_tx_meta_text(lanTxAlbum, txAlbumBuf, sizeof(txAlbumBuf), tp, 0.30f, 1.0f);
        dispTitle = txTitleBuf;
        dispArtist = txArtistBuf;
        dispAlbum = txAlbumBuf;
    }

    fr_canvas_set_clip(&popupCanvas, inX + 2, inY + 2, inX + inW - 2, inY + inH - 2);

    float nlEase = (lanTxShowCover && lanTxActive) ? 0.0f : smoothstep01(noLyricsFocus);
    float lbEase = smoothstep01(longBreakFocus);
    float idleEase = smoothstep01(idleDimFocus);
    if (idleEase > 0.01f && lbEase < 0.99f) {
        draw_round_box(&popupCanvas, inX, inY, inW, inH, 16, fr_rgba(0, 0, 0, (uint8_t)(165.0f * idleEase * (1.0f - lbEase))));
    }
    float audioKick = (isPlaying && !isPaused && !lanControlRemote) ? (beatPrevBass * 0.7f + fabsf(beatLpBass) * 0.45f) : (beatPulseVal * 0.55f);
    if (audioKick > 1.0f) audioKick = 1.0f;
    float cx = (float)(fx + fw / 2);
    float centerY = (float)(fy + 140) + sinf(uiElapsedTime * 1.6f) * 4.5f * nlEase;
    float halfSz = 72.0f + (beatPulseVal * 4.5f + audioKick * 8.5f) * lbEase;

    if (lbEase > 0.01f && mainCov && mainCov->pixels) {
        make_halo_glow_if_needed();
        bool useLanAvg = (lanControlRemote && hasLanCoverImg);
        uint8_t hr = useLanAvg ? lanCoverAvgR : currentCoverAvgR;
        uint8_t hg = useLanAvg ? lanCoverAvgG : currentCoverAvgG;
        uint8_t hb = useLanAvg ? lanCoverAvgB : currentCoverAvgB;
        uint8_t hmax = (hr > hg) ? ((hr > hb) ? hr : hb) : ((hg > hb) ? hg : hb);
        if (hmax > 0 && hmax < 210) {
            float boost = 210.0f / (float)hmax;
            hr = (uint8_t)(((float)hr * boost > 255.0f) ? 255.0f : ((float)hr * boost));
            hg = (uint8_t)(((float)hg * boost > 255.0f) ? 255.0f : ((float)hg * boost));
            hb = (uint8_t)(((float)hb * boost > 255.0f) ? 255.0f : ((float)hb * boost));
        }
        FrColor haloCol = fr_rgba(hr, hg, hb, 255);
        float haloAlpha = ((185.0f + beatPulseVal * 70.0f) / 255.0f) * lbEase;
        if (haloAlpha > 1.0f) haloAlpha = 1.0f;
        float haloSc = (halfSz * (3.55f + beatPulseVal * 0.35f) * (0.75f + 0.25f * lbEase)) / 64.0f;
        slap_pic_centered(&popupCanvas, &gHaloGlowImg, cx, centerY, haloSc, haloSc, false, haloAlpha, &haloCol, 1.0f);
    }

    float qx0 = (float)(fx + 26) * (1.0f - nlEase) + (cx - halfSz) * nlEase;
    float qy0 = (float)(fy + 58) * (1.0f - nlEase) + (centerY - halfSz) * nlEase;
    float qx1 = (float)(fx + 186) * (1.0f - nlEase) + (cx + halfSz) * nlEase;
    float qy1 = (float)(fy + 82) * (1.0f - nlEase) + (centerY - halfSz) * nlEase;
    float qy2 = (float)(fy + 242) * (1.0f - nlEase) + (centerY + halfSz) * nlEase;
    float qy3 = (float)(fy + 266) * (1.0f - nlEase) + (centerY + halfSz) * nlEase;

    float peekCx = (float)(fx + 106), peekTopY = (float)(fy + 20), peekBotY = (float)(fy + 290), peekSize = 104.0f;
    float peekFade = lanControlRemote ? 0.0f : (1.0f - nlEase) * (1.0f - smoothstep01(repeatFade));

    if (lanTxShowCover && lanTxActive) {
        const FrImage* txCov = NULL;
        if (!lanTxIsUpload) {
            if (hasLanTxCoverImg && lanTxCoverImg.pixels) txCov = &lanTxCoverImg;
        } else {
            if (hasLanTxCoverImg && lanTxCoverImg.pixels) txCov = &lanTxCoverImg;
            else if (currentCover.pixels) txCov = &currentCover;
            else txCov = mainCov;
        }
        float prog = (lanTxProgress < 0.0f) ? 0.0f : ((lanTxProgress > 1.0f) ? 1.0f : lanTxProgress);
        if (txCov && txCov->pixels) {
            draw_tilted_cover_progress(&popupCanvas, txCov, qx0, qy0, qx1, qy1, qy2, qy3, 1.0f, true, prog);
        }
        float splitV = 1.0f - prog;
        float yLeft = qy0 + splitV * (qy3 - qy0);
        int pct = (int)(prog * 100.0f);
        if (pct < 0) pct = 0; else if (pct > 100) pct = 100;
        char pctStr[16];
        snprintf(pctStr, sizeof(pctStr), "%d%%", pct);
        float pctScale = 0.34f;
        float pctW = how_wide_is_text(pctScale, pctStr);
        float pctX = qx0 - pctW - 4.0f;
        if (pctX < (float)inX + 3.0f) pctX = (float)inX + 3.0f;
        float pctY = yLeft - 7.5f;
        if (pctY < qy0) pctY = qy0;
        if (pctY > qy3 - 14.0f) pctY = qy3 - 14.0f;
        draw_round_box(&popupCanvas, (int)pctX - 3, (int)pctY - 1, (int)pctW + 6, 15, 0, fr_rgba(0, 0, 0, 185));
        draw_da_font(&popupCanvas, pctX, pctY, pctScale, fr_rgba(255, 255, 255, 255), pctStr);
    } else if (!lanControlRemote && coverTransDir != TRANS_NONE && nlEase > 0.5f) {
        float e = smoothstep01(coverTransProgress);
        if (hasOldCover) draw_tilted_cover(&popupCanvas, &oldCover, qx0, qy0, qx1, qy1, qy2, qy3, 1.0f - e, false);
        draw_tilted_cover(&popupCanvas, &currentCover, qx0, qy0, qx1, qy1, qy2, qy3, e, true);
    } else if (!lanControlRemote && (coverTransDir == TRANS_NEXT || coverTransDir == TRANS_PREV)) {
        bool isNext = (coverTransDir == TRANS_NEXT);
        float e = smoothstep01(coverTransProgress);
        float hs = peekSize * 0.5f;
        float fromY = isNext ? peekBotY : peekTopY;
        float toY   = isNext ? peekTopY : peekBotY;
        if (peekFade > 0.02f) {
            if (isNext && hasNextCover) draw_peek_cover(&nextCover, peekCx, peekBotY, peekSize * e, 0.72f * e * peekFade);
            if (!isNext && hasPrevCover) draw_peek_cover(&prevCover, peekCx, peekTopY, peekSize * e, 0.72f * e * peekFade);
        }
        if (hasOldCover) {
            draw_tilted_cover(&popupCanvas, &oldCover,
                              qx0 * (1.0f - e) + (peekCx - hs) * e, qy0 * (1.0f - e) + (toY - hs) * e,
                              qx1 * (1.0f - e) + (peekCx + hs) * e, qy1 * (1.0f - e) + (toY - hs) * e,
                              qy2 * (1.0f - e) + (toY + hs) * e,    qy3 * (1.0f - e) + (toY + hs) * e,
                              1.0f - e * 0.35f, false);
        }
        draw_tilted_cover(&popupCanvas, &currentCover,
                          (peekCx - hs) * (1.0f - e) + qx0 * e, (fromY - hs) * (1.0f - e) + qy0 * e,
                          (peekCx + hs) * (1.0f - e) + qx1 * e, (fromY - hs) * (1.0f - e) + qy1 * e,
                          (fromY + hs) * (1.0f - e) + qy2 * e,  (fromY + hs) * (1.0f - e) + qy3 * e,
                          1.0f, true);
    } else {
        if (hasPrevCover && peekFade > 0.02f) draw_peek_cover(&prevCover, peekCx, peekTopY, peekSize, 0.72f * peekFade);
        if (hasNextCover && peekFade > 0.02f) draw_peek_cover(&nextCover, peekCx, peekBotY, peekSize, 0.72f * peekFade);
        draw_tilted_cover(&popupCanvas, mainCov, qx0, qy0, qx1, qy1, qy2, qy3, 1.0f, true);
    }

    if (lbEase > 0.01f) {
        float ang = uiElapsedTime * 1.15f;
        float orbitX = 54.0f + 18.0f * lbEase, orbitY = 42.0f + 14.0f * lbEase;
        float r = (66.0f + beatPulseVal * 28.0f + audioKick * 18.0f) * lbEase;
        if (r < 2.0f) r = 2.0f;
        draw_spotlight_mask(inX, inY, inW, inH, 16,
                            cx + cosf(ang) * orbitX, centerY + sinf(ang) * orbitY,
                            cx + cosf(ang + 3.14159265f) * orbitX, centerY + sinf(ang + 3.14159265f) * orbitY,
                            r, (uint8_t)(170.0f * lbEase));
    }

    if (lanControlRemote) {
        const char* rName = (activeRemoteIdx >= 0 && activeRemoteIdx < pairedDeviceCount) ? pairedDevices[activeRemoteIdx].name : "remote";
        char rBadge[48];
        snprintf(rBadge, sizeof(rBadge), "on %s", rName);
        const FrImage* devImg = &gAssets.iconDevice[global10FpsFrame & 1];
        if (devImg->pixels && devImg->w > 0 && devImg->h > 0) {
            float bh = 54.0f;
            float sc = bh / (float)devImg->h;
            float bw = (float)devImg->w * sc;
            float bx = (float)(fx + 16), by = (float)(fy + 14);
            draw_round_box(&popupCanvas, (int)(bx + bw * 0.18f), (int)(by + bh * 0.21f), (int)(bw * 0.77f), (int)(bh * 0.58f), 6, fr_rgba(32, 42, 36, 232));
            slap_pic(&popupCanvas, devImg, bx, by, sc, sc, false, 1.0f, NULL, 0.0f);
            float fSc = 0.76f;
            draw_scrollin_text(&popupCanvas, bx + bw * 0.22f, by + bh * 0.50f - 14.0f * fSc, bw * 0.70f, fSc, fr_rgba(245, 245, 245, 255), rBadge, uiElapsedTime);
        } else {
            draw_rect(&popupCanvas, fx + 24, fy + 30, 160, 24, fr_rgba(42, 18, 36, 215));
            draw_scrollin_text(&popupCanvas, (float)(fx + 32), (float)(fy + 31), 144.0f, 0.54f, fr_rgba(245, 245, 245, 255), rBadge, uiElapsedTime);
        }
    }

    int barY = fy + 40;
    int f = global10FpsFrame & 1;
    FrColor activeCol = fr_rgba(120, 255, 175, 255);

    if (deviceMenuOpen) draw_rect(&popupCanvas, fx + 198, barY - 15, 110, 30, fr_rgba(95, 42, 76, 185));
    slap_pic_centered(&popupCanvas, &gAssets.iconVolume[f], (float)(fx + 218), (float)barY, 0.64f, 0.64f, false, 1.0f, NULL, 0.0f);
    char volTxt[16];
    int pct = (int)(effVol * 100.0f + 0.5f);
    snprintf(volTxt, sizeof(volTxt), "%d%%", pct);
    draw_da_font(&popupCanvas, (float)(fx + 236), (float)(barY - 12), 0.70f, fr_rgba(255, 255, 255, 255), volTxt);

    slap_pic_centered(&popupCanvas, &gAssets.iconRepeat[f],  (float)(fx + 340), (float)barY, 0.58f, 0.58f, false, effRep  ? 1.0f : 0.52f, effRep  ? &activeCol : NULL, effRep  ? 0.55f : 0.0f);
    slap_pic_centered(&popupCanvas, &gAssets.iconShuffle[f], (float)(fx + 382), (float)barY, 0.60f, 0.60f, false, effShuf ? 1.0f : 0.52f, effShuf ? &activeCol : NULL, effShuf ? 0.55f : 0.0f);

    bool curFav = (!lanControlRemote && currentTrackPath[0] != '\0') ? is_song_a_fav(currentTrackPath) : false;
    slap_pic_centered(&popupCanvas, curFav ? &gAssets.iconFav[f] : &gAssets.iconNotFav[f], (float)(fx + 424), (float)barY, 0.74f, 0.74f, false, 1.0f, NULL, 0.0f);
    draw_playlist_icon((float)(fx + 464), (float)barY, 26.0f, (!lanControlRemote && currentTrackPath[0] != '\0') ? 1.0f : 0.45f);

    float effLrcMix = lyricsViewMix;
    float metaAlpha = smoothstep01((effLrcMix < 0.5f) ? (1.0f - effLrcMix * 2.0f) : 0.0f);
    float lrcAlpha  = smoothstep01((effLrcMix > 0.5f) ? ((effLrcMix - 0.5f) * 2.0f) : 0.0f);
    bool hasLrc = (lrcLineCount > 0 && currentLrcIndex >= 0 && lrcLines[currentLrcIndex].text[0] != '\0');

    if (nlEase > 0.02f) {
        float centerLrcA = nlEase * lrcAlpha, centerMetaA = nlEase * metaAlpha;
        if (centerLrcA > 0.01f && hasLrc) {
            float scrollPos = (lyricScrollPos >= 0.0f) ? lyricScrollPos : (float)currentLrcIndex;
            float rel = (float)currentLrcIndex - scrollPos;
            if (rel > 1.0f) rel = 1.0f; else if (rel < -1.0f) rel = -1.0f;
            if (currentLrcIndex > 0 && rel > 0.04f && lrcLines[currentLrcIndex - 1].text[0] != '\0') {
                draw_wrapped_lyric_lines(&popupCanvas, cx, (float)(fy + 236) - (1.0f - rel) * 12.0f, 390.0f,
                                         0.66f - (1.0f - rel) * 0.08f, fr_rgba(255, 255, 255, (uint8_t)(255.0f * rel * centerLrcA)),
                                         lrcLines[currentLrcIndex - 1].text);
            }
            float inA = (1.0f - fabsf(rel) * 0.75f) * 255.0f * centerLrcA;
            draw_wrapped_lyric_lines(&popupCanvas, cx, (float)(fy + 236) + rel * 12.0f, 390.0f,
                                     0.66f - fabsf(rel) * 0.06f + beatPulseVal * 0.018f, fr_rgba(255, 255, 255, (uint8_t)inA),
                                     lrcLines[currentLrcIndex].text);
        }
        if (centerMetaA > 0.01f) {
            float titleW = how_wide_is_text(0.72f, dispTitle);
            float shownW = (titleW < 300.0f) ? titleW : 300.0f;
            float startX = cx - (26.0f + shownW) * 0.5f;
            slap_pic_centered(&popupCanvas, &gAssets.iconSong[f], startX + 10.0f, (float)(fy + 238), 0.68f, 0.68f, false, centerMetaA, NULL, 0.0f);
            draw_scrollin_text(&popupCanvas, startX + 26.0f, (float)(fy + 225), 300.0f, 0.72f, fr_rgba(255, 255, 255, (uint8_t)(255.0f * centerMetaA)), dispTitle, uiElapsedTime);
        }
    }

    float sideVis = 1.0f - nlEase;
    float sideLrcA = (lanTxShowCover && lanTxActive) ? 0.0f : (sideVis * lrcAlpha);
    float sideMetaA = (lanTxShowCover && lanTxActive) ? 1.0f : (sideVis * metaAlpha);

    if (sideLrcA > 0.02f && hasLrc) {
        float scrollPos = (lyricScrollPos >= 0.0f) ? lyricScrollPos : (float)currentLrcIndex;
        int i0 = (int)floorf(scrollPos);
        if (i0 < 0) i0 = 0;
        if (i0 >= lrcLineCount) i0 = lrcLineCount - 1;
        float frac = scrollPos - (float)i0;
        if (frac < 0.0f) frac = 0.0f; else if (frac > 1.0f) frac = 1.0f;

        float centerX = (float)(fx + 354), baseY = (float)(fy + 156), maxLrcW = 286.0f, gap = 14.0f;
        int winStart = i0 - 2;
        float scArr[6], hArr[6], yArr[6];
        for (int k = 0; k < 6; k++) {
            int idx = winStart + k;
            float dist = fabsf((float)idx - scrollPos);
            scArr[k] = (dist < 1.0f) ? (0.84f - dist * 0.22f) : 0.60f;
            hArr[k] = (idx >= 0 && idx < lrcLineCount && lrcLines[idx].text[0] != '\0')
                ? how_tall_is_lyric(maxLrcW, scArr[k], lrcLines[idx].text) : 28.0f;
        }
        float step01 = 0.5f * (hArr[2] + hArr[3]) + gap;
        yArr[2] = baseY - frac * step01;
        yArr[3] = yArr[2] + step01;
        yArr[1] = yArr[2] - (0.5f * (hArr[2] + hArr[1]) + gap);
        yArr[0] = yArr[1] - (0.5f * (hArr[1] + hArr[0]) + gap);
        yArr[4] = yArr[3] + (0.5f * (hArr[3] + hArr[4]) + gap);
        yArr[5] = yArr[4] + (0.5f * (hArr[4] + hArr[5]) + gap);

        fr_canvas_set_clip(&popupCanvas, fx + 202, fy + 64, fx + fw - 18, fy + 246);
        for (int k = 0; k < 6; k++) {
            int idx = winStart + k;
            if (idx < 0 || idx >= lrcLineCount || lrcLines[idx].text[0] == '\0') continue;
            float rel = (float)idx - scrollPos;
            if (rel <= -1.9f || rel >= 2.0f) continue;
            float dist = fabsf(rel);
            float a = ((dist < 1.0f) ? (255.0f - dist * 130.0f) : (125.0f * (1.0f - (dist - 1.0f)))) * sideLrcA;
            if (a >= 10.0f) draw_wrapped_lyric_lines(&popupCanvas, centerX, yArr[k], maxLrcW, scArr[k], fr_rgba(255, 255, 255, (uint8_t)a), lrcLines[idx].text);
        }
        fr_canvas_set_clip(&popupCanvas, inX + 2, inY + 2, inX + inW - 2, inY + inH - 2);
    }

    if (sideMetaA > 0.02f) {
        uint8_t ma = (uint8_t)(255.0f * sideMetaA);
        float icX = (float)(fx + 220), tx = (float)(fx + 246), maxW = (float)(fw - 266);
        slap_pic_centered(&popupCanvas, &gAssets.iconSong[f],   icX, (float)(fy + 108), 0.78f, 0.78f, false, sideMetaA, NULL, 0.0f);
        draw_scrollin_text(&popupCanvas, tx, (float)(fy + 93),  maxW, 0.96f, fr_rgba(255, 255, 255, ma), dispTitle, uiElapsedTime);
        slap_pic_centered(&popupCanvas, &gAssets.iconArtist[f], icX, (float)(fy + 162), 0.78f, 0.78f, false, sideMetaA, NULL, 0.0f);
        draw_scrollin_text(&popupCanvas, tx, (float)(fy + 150), maxW, 0.78f, fr_rgba(232, 232, 232, ma), dispArtist, uiElapsedTime);
        slap_pic_centered(&popupCanvas, &gAssets.iconAlbum[f],  icX, (float)(fy + 214), 0.68f, 0.68f, false, sideMetaA, NULL, 0.0f);
        draw_scrollin_text(&popupCanvas, tx, (float)(fy + 203), maxW, 0.72f, fr_rgba(205, 205, 205, ma), dispAlbum, uiElapsedTime);
    }

    char timeBuf[32];
    snprintf(timeBuf, sizeof(timeBuf), "%d:%02d/%d:%02d", (int)effTime / 60, (int)effTime % 60, (int)effDur / 60, (int)effDur % 60);
    draw_da_font(&popupCanvas, (float)(fx + fw - 26) - how_wide_is_text(0.72f, timeBuf), (float)(fy + 256), 0.72f, fr_rgba(255, 255, 255, 248), timeBuf);

    int waveX = fx + 22, waveW = fw - 44, waveCy = fy + 306;
    float prog = (effDur > 0.0f) ? (effTime / effDur) : 0.0f;
    if (prog < 0.0f) prog = 0.0f; else if (prog > 1.0f) prog = 1.0f;
    int totalCols = waveW / 5;
    int activeBarCol = (int)(prog * (float)totalCols);
    for (int c = 0; c < totalCols; c++) {
        int wIdx = (c * NUM_WAVE_SAMPLES) / totalCols;
        if (wIdx >= NUM_WAVE_SAMPLES) wIdx = NUM_WAVE_SAMPLES - 1;
        float h = fullSongWaveform[wIdx] * 22.0f;
        if (h < 2.0f) h = 2.0f;
        FrColor col = (c <= activeBarCol) ? fr_rgba(255, 255, 255, 255) : fr_rgba(120, 126, 142, 145);
        draw_rect(&popupCanvas, waveX + c * 5, waveCy - (int)h, 3, (int)(h * 2.0f), col);
    }
    const FrImage* wbImg = &gAssets.iconWavebar[f];
    if (wbImg->pixels && wbImg->h > 0) {
        float sc = 52.0f / (float)wbImg->h;
        slap_pic_centered(&popupCanvas, wbImg, (float)waveX + prog * (float)waveW, (float)waveCy, sc, sc, false, 1.0f, NULL, 0.0f);
    } else {
        draw_rect(&popupCanvas, waveX + (int)(prog * (float)waveW) - 1, waveCy - 25, 3, 50, fr_rgba(255, 255, 255, 255));
    }
    fr_canvas_reset_clip(&popupCanvas);
}

static void fill_popup_tail(int fx, int fy, int fw, int fh, float sx, float sy) {
    const FrImage* t = &gAssets.popupTail[0];
    if (!t->pixels || t->w <= 0 || t->h <= 0 || t->w > 96) return;
    int tw = t->w, th = t->h, twS = (int)((float)tw * sx);
    float tailX = popupOnLeft ? (float)(fx + fw - 12) : (float)(fx - twS + 12);
    float tailY = (float)(fy + fh - 46);
    int sampleX = popupOnLeft ? (fx + fw - 26) : (fx + 26);

    int intTop[96], intBot[96], diagStart = -1;
    for (int c = 0; c < tw; c++) {
        intTop[c] = -1; intBot[c] = -1;
        int runs = 0, firstEnd = -1, lastStart = -1, firstStart = -1;
        bool in = false;
        for (int r = 0; r < th; r++) {
            bool op = ((t->pixels[r * tw + c] >> 24) > 60);
            if (op && !in) { runs++; lastStart = r; if (runs == 1) firstStart = r; }
            if (!op && in && runs == 1) firstEnd = r;
            in = op;
        }
        if (runs >= 2) { intTop[c] = firstEnd; intBot[c] = lastStart; if (diagStart < 0) diagStart = firstStart; }
    }
    if (diagStart < 0) return;
    int firstGood = -1;
    for (int c = 0; c < tw; c++) if (intBot[c] >= 0) { firstGood = c; break; }
    if (firstGood < 0) return;
    for (int c = 0; c < firstGood; c++) { intTop[c] = diagStart; intBot[c] = intBot[firstGood]; }
    for (int c = firstGood; c < tw; c++) if (intTop[c] < 0 || intBot[c] < 0) { intTop[c] = intBot[c] = -1; }

    int ya = (int)(tailY + (float)diagStart * sy), yb = fy + fh - 8;
    int xa = popupOnLeft ? (fx + fw - 24) : (int)tailX;
    int xb = popupOnLeft ? ((int)tailX + twS) : (fx + 24);
    if (xa < 0) xa = 0;
    if (xb > popupCanvas.w) xb = popupCanvas.w;
    if (ya < 0) ya = 0;
    if (yb > popupCanvas.h) yb = popupCanvas.h;

    for (int py = ya; py < yb; py++) {
        int r = (int)floorf(((float)py - tailY) / sy);
        uint32_t col = popupCanvas.pixels[py * popupCanvas.w + sampleX];
        for (int px = xa; px < xb; px++) {
            int rawC = (int)floorf(((float)px - tailX) / sx);
            int c = popupOnLeft ? rawC : (tw - 1 - rawC);
            int top, bot;
            if (c < 0 || c >= tw) {
                if (popupOnLeft ? (c >= 0) : (c < tw)) continue;
                top = diagStart; bot = th;
            } else {
                top = intTop[c]; bot = intBot[c];
                if (top < 0) continue;
            }
            if (r >= top && r < bot) popupCanvas.pixels[py * popupCanvas.w + px] = col;
        }
    }
}

static void draw_lil_menu(int fx, int fy, int fw, int fh) {
    if (volMenuAnim <= 0.01f) return;

    float m = smoothstep01(volMenuAnim);
    int mx = fx + 206, my = fy + 46;
    float lmSc = 1.50f;
    float scX = lmSc * (0.90f + 0.10f * m), scY = lmSc * (0.86f + 0.14f * m);
    int mwFull = (int)(144.0f * lmSc), mhFull = (int)(194.0f * lmSc);
    int bgX = mx + (int)(5.0f * scX), bgY = my + (int)(18.0f * scY);
    int bgW = (int)(134.0f * scX), bgH = (int)(172.0f * scY);

    {
        const FrImage* bgCov = (lanControlRemote && hasLanCoverImg) ? &lanCoverBlurImg : &currentCoverBlur;
        int inX = fx + 8, inY = fy + 8, inW = fw - 16, inH = fh - 16;
        fr_canvas_set_clip(&popupCanvas, bgX + 1, bgY + 1, bgX + bgW - 1, bgY + bgH - 1);
        draw_blurry_pan_pic(&popupCanvas, bgCov, inX, inY, inW, inH, 16, coverBgPanX, coverBgPanY, 1.22f);
        draw_round_box(&popupCanvas, inX, inY, inW, inH, 16, fr_rgba(12, 13, 18, 125));
        fr_canvas_reset_clip(&popupCanvas);
    }

    int f = global10FpsFrame & 1;
    slap_pic(&popupCanvas, &gAssets.lilMenu[f], (float)mx, (float)my, scX, scY, false, m, NULL, 0.0f);
    if (m <= 0.35f) return;

    float cAlpha = (m - 0.35f) / 0.65f;
    if (cAlpha > 1.0f) cAlpha = 1.0f;
    float subVis = (volSubAnim < 0.5f) ? (1.0f - volSubAnim * 2.0f) : ((volSubAnim - 0.5f) * 2.0f);
    if (subVis < 0.0f) subVis = 0.0f; else if (subVis > 1.0f) subVis = 1.0f;
    float effA = cAlpha * subVis;

    fr_canvas_set_clip(&popupCanvas, bgX + 2, bgY + 2, bgX + bgW - 2, bgY + bgH - 2);
    int cX = mx + 10, cW = mwFull - 22, cTop = my + 74, cBot = my + mhFull - 12;

    {
        float vNow = lanControlRemote ? lanRemoteVolume : volumeGain;
        int bw = cW - 72, bx = cX + 8, by = cTop + 13;
        float maxBar = lanControlRemote ? 2.5f : 1.0f;
        float fr1 = vNow / maxBar;
        if (fr1 < 0.0f) fr1 = 0.0f; else if (fr1 > 1.0f) fr1 = 1.0f;
        int fillW = (int)(fr1 * (float)bw);
        draw_rect(&popupCanvas, bx, by, bw, 10, fr_rgba(255, 255, 255, (uint8_t)(55.0f * cAlpha)));
        if (lanControlRemote) {
            int capW = (int)((1.0f / maxBar) * (float)bw);
            draw_rect(&popupCanvas, bx, by, (fillW < capW) ? fillW : capW, 10, fr_rgba(140, 240, 255, (uint8_t)(235.0f * cAlpha)));
            if (fillW > capW) draw_rect(&popupCanvas, bx + capW, by, fillW - capW, 10, fr_rgba(255, 110, 110, (uint8_t)(235.0f * cAlpha)));
            draw_rect(&popupCanvas, bx + capW - 1, by - 4, 2, 18, fr_rgba(255, 255, 255, (uint8_t)(230.0f * cAlpha)));
        } else {
            draw_rect(&popupCanvas, bx, by, fillW, 10, fr_rgba(140, 240, 255, (uint8_t)(235.0f * cAlpha)));
        }
        draw_rect(&popupCanvas, bx + fillW - 2, by - 3, 5, 16, fr_rgba(255, 255, 255, (uint8_t)(255.0f * cAlpha)));
        char vb[16];
        snprintf(vb, sizeof(vb), "%d%%", (int)(vNow * 100.0f + 0.5f));
        draw_da_font_centered(&popupCanvas, (float)(cX + cW - 30), (float)(by - 6), 0.46f, fr_rgba(255, 255, 255, (uint8_t)(255.0f * cAlpha)), vb);
        draw_rect(&popupCanvas, cX + 2, cTop + LM_VOLBAR_H - 4, cW - 4, 2, fr_rgba(255, 255, 255, (uint8_t)(200.0f * cAlpha)));
        cTop += LM_VOLBAR_H;
    }

    if (effA > 0.02f) {
        FrColor whiteInk = fr_rgba(245, 245, 245, 255);
        if (volSubAnim < 0.5f) {
            const char* selfIpTxt = lanLocalIp[0] ? lanLocalIp : "sleeping,,";
            FrColor selfSubCol = !lanControlRemote ? fr_rgba(255, 255, 255, (uint8_t)(255.0f * effA)) : fr_rgba(200, 200, 200, (uint8_t)(215.0f * effA));
            const FrImage* icoPc = &gAssets.iconPc[f];
            const FrImage* icoPair = &gAssets.iconPair[f];

            if (pairedDeviceCount == 0) {
                int midY = cTop + (cBot - cTop) / 2;
                if (!lanControlRemote) draw_rect(&popupCanvas, cX, cTop, cW, midY - cTop - 2, fr_rgba(130, 255, 185, (uint8_t)(42.0f * effA)));
                float pcSc = fit_icon_scale(icoPc, 34.0f);
                slap_pic_centered(&popupCanvas, icoPc, (float)(cX + 26), (float)(cTop + (midY - cTop) / 2), pcSc, pcSc, false, effA, NULL, 0.0f);
                draw_scrollin_text(&popupCanvas, (float)(cX + 52), (float)(cTop + 14), 94.0f, 0.56f, fr_rgba(255, 255, 255, (uint8_t)(255.0f * effA)), myDeviceName, uiElapsedTime);
                draw_scrollin_text(&popupCanvas, (float)(cX + 52), (float)(cTop + 44), 132.0f, 0.44f, selfSubCol, selfIpTxt, uiElapsedTime);
                draw_icon_or_txt(gAssets.iconRename, (float)(cX + cW - 20), (float)(cTop + 22), 20.0f, effA, "Ren", 0.40f, -10.0f);
                draw_rect(&popupCanvas, cX + 2, midY, cW - 4, 2, fr_rgba(255, 255, 255, (uint8_t)(210.0f * effA)));

                int addCy = midY + (cBot - midY) / 2;
                slap_pic_centered(&popupCanvas, icoPair, (float)(cX + cW / 2), (float)(addCy - 16), 0.68f, 0.68f, false, effA, NULL, 0.0f);
                FrColor addCol = (nearbyDeviceCount > 0) ? fr_rgba(255, 255, 255, (uint8_t)(255.0f * effA)) : fr_rgba(225, 225, 225, (uint8_t)(255.0f * effA));
                draw_da_font_centered(&popupCanvas, (float)(cX + cW / 2), (float)(addCy + 8), 0.62f, addCol, "add");
            } else {
                int selfH = 46;
                if (!lanControlRemote) draw_rect(&popupCanvas, cX, cTop, cW, selfH - 2, fr_rgba(130, 255, 185, (uint8_t)(42.0f * effA)));
                float pcSc = fit_icon_scale(icoPc, 30.0f);
                slap_pic_centered(&popupCanvas, icoPc, (float)(cX + 20), (float)(cTop + selfH / 2), pcSc, pcSc, false, effA, NULL, 0.0f);
                draw_scrollin_text(&popupCanvas, (float)(cX + 42), (float)(cTop + 5), 104.0f, 0.50f, fr_rgba(255, 255, 255, (uint8_t)(255.0f * effA)), myDeviceName, uiElapsedTime);
                draw_scrollin_text(&popupCanvas, (float)(cX + 42), (float)(cTop + 28), 144.0f, 0.40f, selfSubCol, selfIpTxt, uiElapsedTime);
                draw_icon_or_txt(gAssets.iconRename, (float)(cX + cW - 18), (float)(cTop + 18), 19.0f, effA, "Ren", 0.38f, -10.0f);

                int div1Y = cTop + selfH, botH = 36, div2Y = cBot - botH;
                draw_rect(&popupCanvas, cX + 2, div1Y, cW - 4, 2, fr_rgba(255, 255, 255, (uint8_t)(200.0f * effA)));

                int listTopY = div1Y + 4;
                int rH = (div2Y - listTopY - 2) / 2;
                if (rH < 38) rH = 38;
                int maxSc = (pairedDeviceCount > 2) ? (pairedDeviceCount - 2) : 0;
                if (deviceListScroll > maxSc) deviceListScroll = maxSc;
                if (deviceListScroll < 0) deviceListScroll = 0;

                for (int slot = 0; slot < 2; slot++) {
                    int idx = deviceListScroll + slot;
                    if (idx >= pairedDeviceCount) break;
                    FrDevice* d = &pairedDevices[idx];
                    int ry = listTopY + slot * rH;
                    bool isAct = (lanControlRemote && activeRemoteIdx == idx);
                    if (isAct) draw_rect(&popupCanvas, cX, ry, cW, rH - 2, fr_rgba(130, 255, 185, (uint8_t)(46.0f * effA)));
                    if (slot == 1) draw_rect(&popupCanvas, cX + 2, ry - 1, cW - 4, 1, fr_rgba(255, 255, 255, (uint8_t)(100.0f * effA)));

                    const FrImage* dIco = dev_icon_img(d->type);
                    float dSc = fit_icon_scale(dIco, 30.0f);
                    slap_pic_centered(&popupCanvas, dIco, (float)(cX + 20), (float)(ry + rH / 2), dSc, dSc, false, (d->online ? 1.0f : 0.55f) * effA, NULL, 0.0f);
                    draw_scrollin_text(&popupCanvas, (float)(cX + 42), (float)(ry + 5), 94.0f, 0.48f, fr_rgba(255, 255, 255, (uint8_t)(255.0f * effA)), d->name, uiElapsedTime);
                    const char* st = isAct ? "activv!" : (d->online ? "online" : "sleepin");
                    FrColor sc = isAct ? fr_rgba(255, 255, 255, (uint8_t)(255.0f * effA)) : (d->online ? fr_rgba(225, 225, 225, (uint8_t)(255.0f * effA)) : fr_rgba(175, 175, 175, (uint8_t)(195.0f * effA)));
                    draw_da_font(&popupCanvas, (float)(cX + 42), (float)(ry + 26), 0.38f, sc, st);

                    draw_icon_or_txt(gAssets.iconRename, (float)(cX + cW - 38), (float)(ry + rH / 2), 18.0f, effA, "R", 0.40f, -9.0f);
                    draw_icon_or_txt(gAssets.iconDelete, (float)(cX + cW - 13), (float)(ry + rH / 2), 19.0f, effA, "X", 0.40f, -9.0f);
                }

                draw_rect(&popupCanvas, cX + 2, div2Y, cW - 4, 2, fr_rgba(255, 255, 255, (uint8_t)(200.0f * effA)));
                FrColor addCol = (nearbyDeviceCount > 0) ? fr_rgba(255, 255, 255, (uint8_t)(255.0f * effA)) : fr_rgba(225, 225, 225, (uint8_t)(255.0f * effA));
                int bCy = div2Y + botH / 2;
                if (pairedDeviceCount > 2) {
                    draw_icon_pair(gAssets.iconLeft, (float)(cX + 14), (float)bCy, 18.0f, effA, &whiteInk, 1.0f);
                    draw_icon_pair(gAssets.iconRight, (float)(cX + cW - 14), (float)bCy, 18.0f, effA, &whiteInk, 1.0f);
                    slap_pic_centered(&popupCanvas, icoPair, (float)(cX + 68), (float)bCy, 0.52f, 0.52f, false, effA, NULL, 0.0f);
                    draw_da_font(&popupCanvas, (float)(cX + 94), (float)(bCy - 12), 0.56f, addCol, "add");
                } else {
                    slap_pic_centered(&popupCanvas, icoPair, (float)(cX + 60), (float)bCy, 0.58f, 0.58f, false, effA, NULL, 0.0f);
                    draw_da_font(&popupCanvas, (float)(cX + 88), (float)(bCy - 13), 0.60f, addCol, "add");
                }
            }
        } else {
            draw_icon_pair(gAssets.iconBack, (float)(cX + 42), (float)(cTop + 16), 68.0f, effA, &whiteInk, 1.0f);
            if (nearbyDeviceCount > 3) {
                draw_icon_pair(gAssets.iconLeft, (float)(cX + cW - 39), (float)(cTop + 14), 16.0f, effA, &whiteInk, 1.0f);
                draw_icon_pair(gAssets.iconRight, (float)(cX + cW - 13), (float)(cTop + 14), 16.0f, effA, &whiteInk, 1.0f);
            }
            int divY = cTop + 30;
            draw_rect(&popupCanvas, cX + 2, divY, cW - 4, 2, fr_rgba(255, 255, 255, (uint8_t)(210.0f * effA)));

            if (nearbyDeviceCount == 0) {
                draw_da_font_centered(&popupCanvas, (float)(cX + cW / 2), (float)(divY + 10), 0.56f, fr_rgba(245, 245, 245, (uint8_t)(255.0f * effA)), "searching,,,");
                const FrImage* icons[4] = { &gAssets.icon3ds[f], &gAssets.iconPc[f], &gAssets.iconWii[f], &gAssets.iconPhone[f] };
                int ox[4] = { 52, 142, 52, 142 }, oy[4] = { 60, 60, 108, 108 };
                for (int k = 0; k < 4; k++) {
                    float s = fit_icon_scale(icons[k], 38.0f);
                    slap_pic_centered(&popupCanvas, icons[k], (float)(cX + ox[k]), (float)(divY + oy[k]), s, s, false, effA, NULL, 0.0f);
                }
            } else {
                int maxSc = (nearbyDeviceCount > 3) ? (nearbyDeviceCount - 3) : 0;
                if (deviceListScroll > maxSc) deviceListScroll = maxSc;
                if (deviceListScroll < 0) deviceListScroll = 0;

                int rH = (cBot - divY - 6) / 3;
                for (int slot = 0; slot < 3; slot++) {
                    int idx = deviceListScroll + slot;
                    if (idx >= nearbyDeviceCount) break;
                    FrDevice* d = &nearbyDevices[idx];
                    int ry = divY + 4 + slot * rH;
                    if (slot > 0) draw_rect(&popupCanvas, cX + 2, ry - 1, cW - 4, 1, fr_rgba(255, 255, 255, (uint8_t)(110.0f * effA)));

                    const FrImage* dIco = dev_icon_img(d->type);
                    float dSc = fit_icon_scale(dIco, 30.0f);
                    slap_pic_centered(&popupCanvas, dIco, (float)(cX + 22), (float)(ry + rH / 2), dSc, dSc, false, effA, NULL, 0.0f);
                    draw_scrollin_text(&popupCanvas, (float)(cX + 44), (float)(ry + 5), 90.0f, 0.48f, fr_rgba(255, 255, 255, (uint8_t)(255.0f * effA)), d->name, uiElapsedTime);
                    draw_da_font(&popupCanvas, (float)(cX + 44), (float)(ry + 26), 0.38f, fr_rgba(215, 215, 215, (uint8_t)(235.0f * effA)), dev_short_tag(d->type));
                    draw_icon_or_txt(gAssets.iconCreate, (float)(cX + cW - 20), (float)(ry + rH / 2), 22.0f, effA, "add", 0.42f, -9.0f);
                }
            }
        }
    }
    fr_canvas_reset_clip(&popupCanvas);
}

static void draw_da_files(int fx, int fy, int fw, int fh, int barY, int crossX) {
    int inX = fx + 8, inY = fy + 8, inW = fw - 16, inH = fh - 16;
    int hdrH = 58, clipY0 = (barY + hdrH > inY) ? (barY + hdrH) : inY, clipY1 = inY + inH;
    int f = global10FpsFrame & 1;

    if (clipY0 < clipY1) {
        fr_canvas_set_clip(&popupCanvas, inX + 2, clipY0, inX + inW - 2, clipY1 - 2);
        draw_scrollin_bg(&popupCanvas, &gAssets.bgTile, inX, inY, inW, inH, 16, bgScrollX, bgScrollY);
        draw_round_box(&popupCanvas, inX, inY, inW, inH, 16, fr_rgba(10, 6, 14, 125));

        int sx = (int)filesTabSlideX + crossX;
        if (plAddSongMode) {
            const FrImage* addImg = &gAssets.iconPlaylistAdding[f];
            const FrImage* doneImg = &gAssets.iconDone[f];
            if (addImg->pixels && addImg->h > 0) {
                float ah = 50.0f;
                float asc = ah / (float)addImg->h;
                float aw = (float)addImg->w * asc;
                float ax = (float)(fx + 22 + sx), ay = (float)(fy + 69);
                int cx0 = (int)(ax + aw * 0.545f), cy0 = (int)(ay + ah * 0.165f);
                int cw = (int)(aw * 0.370f), ch = (int)(ah * 0.697f);
                draw_rect(&popupCanvas, cx0, cy0, cw, ch, fr_rgba(45, 20, 38, 220));
                if (plAddHasCover && plAddTargetCover.pixels) {
                    draw_round_pic(&popupCanvas, &plAddTargetCover, cx0, cy0, cw, ch, 0, 1.0f);
                } else {
                    draw_playlist_icon((float)(cx0 + cw / 2), (float)(cy0 + ch / 2), (float)cw * 0.72f, 1.0f);
                }
                slap_pic(&popupCanvas, addImg, ax, ay, asc, asc, false, 1.0f, NULL, 0.0f);
            }
            if (doneImg->pixels && doneImg->h > 0) {
                float dh = 42.0f;
                float dsc = dh / (float)doneImg->h;
                slap_pic(&popupCanvas, doneImg, (float)(fx + 132 + sx), (float)(fy + 74), dsc, dsc, false, 1.0f, NULL, 0.0f);
            }
        } else if (searchTyping || searchFilter[0] != '\0') {
            draw_rect(&popupCanvas, fx + 18 + sx, fy + 76, 246, 26, fr_rgba(24, 10, 22, 225));
            char sb[80];
            snprintf(sb, sizeof(sb), "search: %s%s", searchFilter, searchTyping ? "_" : "");
            draw_da_font(&popupCanvas, (float)(fx + 24 + sx), (float)(fy + 77), 0.48f, fr_rgba(255, 255, 255, 255), sb);
        }

        int listTop = files_list_top(fy);
        int visRows = files_vis_rows();
        int rowH = 38, listW = 246;

        draw_rect(&popupCanvas, fx + 276 + sx, fy + 78, 2, fh - 94, fr_rgba(255, 255, 255, 235));

        if (fileCount == 0) {
            static const char* const emptyMsgs[4] = {
                "nothingburger :(", "can u uhmm,,\ncreate a playlist?",
                "can u like\nadd a fav song?", "hear somethign,,,\nplease,,,"
            };
            draw_da_font(&popupCanvas, (float)(fx + 24 + sx), (float)(listTop + 66), 0.56f, fr_rgba(232, 232, 232, 245), emptyMsgs[filesTab & 3]);
        } else if (selectedFile >= scrollOffset && selectedFile < scrollOffset + visRows) {
            int hlY = (int)(filesSelY + 0.5f);
            if (hlY >= listTop - rowH && hlY < listTop + visRows * rowH) {
                draw_rect(&popupCanvas, fx + 16 + sx, hlY, listW, rowH - 4, fr_rgba(75, 28, 56, 195));
                draw_rect(&popupCanvas, fx + 16 + sx, hlY, 3, rowH - 4, fr_rgba(255, 255, 255, 245));
                slap_pic_centered(&popupCanvas, &gAssets.iconCursor[f], (float)(fx + 29 + sx), (float)(hlY + 16), 0.50f, 0.50f, false, 1.0f, NULL, 0.0f);
            }
        }

        for (int i = 0; i < visRows; i++) {
            int idx = scrollOffset + i;
            if (idx >= fileCount) break;
            int ry = listTop + i * rowH;
            FileEntry* e = &fileList[idx];
            bool isSel = (idx == selectedFile);
            bool isCur = (isPlaying && !e->is_dir && !e->is_playlist && strcmp(e->fullPath, currentTrackPath) == 0);
            if (!isSel && isCur) draw_rect(&popupCanvas, fx + 16 + sx, ry, listW, rowH - 4, fr_rgba(55, 165, 130, 115));

            float textX = (float)(fx + 44 + sx);
            if (e->is_dir) {
                slap_pic_centered(&popupCanvas, &gAssets.iconFolder[f], textX + 9.0f, (float)(ry + 16), 0.46f, 0.46f, false, 1.0f, NULL, 0.0f);
                textX += 24.0f;
            } else if (e->is_playlist) {
                FrColor plTint = fr_rgba(255, 195, 235, 255);
                slap_pic_centered(&popupCanvas, &gAssets.iconSong[f], textX + 8.0f, (float)(ry + 16), 0.44f, 0.44f, false, 1.0f, &plTint, 0.45f);
                textX += 22.0f;
            }

            char disp[256];
            if (e->is_dir) copy_str_safe(disp, sizeof(disp), e->name);
            else chop_file_ext(e->name, disp, sizeof(disp));

            FrColor col = isCur ? fr_rgba(255, 255, 255, 255) : (e->is_playlist ? fr_rgba(230, 230, 230, 250) : fr_rgba(242, 242, 242, 245));
            float maxTw = (float)(fx + 16 + sx + listW - 8) - textX;
            if (isSel) {
                draw_scrollin_text(&popupCanvas, textX, (float)(ry + 6), maxTw, 0.66f, col, disp, uiElapsedTime);
            } else {
                int c0 = ((int)textX > inX + 2) ? (int)textX : (inX + 2);
                int c1 = (fx + 16 + sx + listW - 6 < inX + inW - 2) ? (fx + 16 + sx + listW - 6) : (inX + inW - 2);
                int cy0 = (ry > clipY0) ? ry : clipY0;
                int cy1 = (ry + rowH < clipY1 - 2) ? (ry + rowH) : (clipY1 - 2);
                if (c0 < c1 && cy0 < cy1) {
                    fr_canvas_set_clip(&popupCanvas, c0, cy0, c1, cy1);
                    draw_da_font(&popupCanvas, textX, (float)(ry + 6), 0.66f, col, disp);
                    fr_canvas_set_clip(&popupCanvas, inX + 2, clipY0, inX + inW - 2, clipY1 - 2);
                }
            }
        }

        if (fileCount > visRows) {
            int barX = fx + 266 + sx, barH = visRows * rowH - 6;
            draw_rect(&popupCanvas, barX, listTop, 5, barH, fr_rgba(255, 255, 255, 55));
            int thumbH = (barH * visRows) / fileCount;
            if (thumbH < 24) thumbH = 24;
            int maxSc = fileCount - visRows;
            int thumbY = listTop + ((maxSc > 0) ? ((scrollOffset * (barH - thumbH)) / maxSc) : 0);
            draw_rect(&popupCanvas, barX, thumbY, 5, thumbH, fr_rgba(255, 255, 255, 235));
        }

        int px = fx + 292 + sx, py = fy + 108, covS = 156;
        const char* folderLabel = inPlaylistView ? just_the_filename(activePlaylistPath)
                                : (filesTab == 1 ? "playlists" : (filesTab == 2 ? "favorites" : (filesTab == 3 ? "recent" : just_the_filename(currentDir))));
        draw_scrollin_text(&popupCanvas, (float)px, (float)(fy + 77), 160.0f, 0.56f, fr_rgba(255, 255, 255, 252), folderLabel, uiElapsedTime);
        if (filesTab == 1 && !inPlaylistView) {
            draw_icon_or_txt(gAssets.iconCreate, (float)(fx + fw - 34 + sx), (float)(fy + 89), 26.0f, 1.0f, "+", 0.48f, -12.0f);
        } else if (inPlaylistView) {
            draw_icon_or_txt(gAssets.iconAddSong, (float)(fx + fw - 34 + sx), (float)(fy + 89), 28.0f, 1.0f, "+", 0.46f, -12.0f);
        } else {
            const FrImage* hdrIco = (filesTab == 2 && !inPlaylistView) ? &gAssets.iconFav[f] : &gAssets.iconFolder[f];
            slap_pic_centered(&popupCanvas, hdrIco, (float)(fx + fw - 34 + sx), (float)(fy + 89), 0.62f, 0.62f, false, 1.0f, NULL, 0.0f);
        }

        float pf = smoothstep01(filesPreviewFade);
        int inset = (int)((1.0f - pf) * 5.0f);
        draw_rect(&popupCanvas, px, py, covS, covS, fr_rgba(45, 20, 38, 220));

        bool selIsDir = (fileCount == 0 || selectedFile < 0 || selectedFile >= fileCount || fileList[selectedFile].is_dir);
        bool selIsPl = (!selIsDir && fileList[selectedFile].is_playlist);
        if (selIsDir) {
            if (filesTab == 1 && !inPlaylistView) {
                draw_playlist_icon((float)(px + covS / 2), (float)(py + covS / 2), 68.0f * (0.90f + 0.10f * pf), 0.35f + 0.65f * pf);
            } else {
                float sc = 1.45f * (0.90f + 0.10f * pf);
                slap_pic_centered(&popupCanvas, &gAssets.iconFolder[f], (float)(px + covS / 2), (float)(py + covS / 2), sc, sc, false, 0.35f + 0.65f * pf, NULL, 0.0f);
            }
        } else if (selIsPl) {
            if (previewHasPlCover && previewCover.pixels) {
                draw_round_pic(&popupCanvas, &previewCover, px + inset, py + inset, covS - inset * 2, covS - inset * 2, 0, 0.35f + 0.65f * pf);
            } else {
                draw_playlist_icon((float)(px + covS / 2), (float)(py + covS / 2), 72.0f * (0.90f + 0.10f * pf), 0.35f + 0.65f * pf);
            }
        } else {
            draw_round_pic(&popupCanvas, &previewCover, px + inset, py + inset, covS - inset * 2, covS - inset * 2, 0, 0.35f + 0.65f * pf);
            slap_pic_centered(&popupCanvas, previewIsFav ? &gAssets.iconFav[f] : &gAssets.iconNotFav[f], (float)(px + covS + 26), (float)(py + covS - 20), 0.92f, 0.92f, false, 1.0f, NULL, 0.0f);
            draw_playlist_icon((float)(px + covS + 26), (float)(py + covS - 64), 28.0f, 1.0f);
            if (inPlaylistView) draw_icon_or_txt(gAssets.iconDelete, (float)(px + covS + 26), (float)(py + covS - 106), 26.0f, 1.0f, "-", 0.56f, -8.0f);
        }
        draw_icon_pair(gAssets.iconCoverFrame, (float)(px + covS / 2), (float)(py + covS / 2), (float)covS / 0.90f, 1.0f, NULL, 0.0f);

        if (selIsPl && !inPlaylistView) {
            char plHdr[540];
            snprintf(plHdr, sizeof(plHdr), "%s (%s)", previewTitle, previewArtist);
            draw_scrollin_text(&popupCanvas, (float)px, (float)(py + covS + 10), 200.0f, 0.56f, fr_rgba(255, 255, 255, 255), plHdr, uiElapsedTime);

            float actY = (float)(py + covS + 64);
            draw_icon_or_txt(gAssets.iconChangePhoto, (float)(px + 25),  actY, 32.0f, 1.0f, "img", 0.44f, -10.0f);
            draw_icon_or_txt(gAssets.iconRename,      (float)(px + 75),  actY, 28.0f, 1.0f, "ren", 0.44f, -10.0f);
            draw_icon_or_txt(gAssets.iconAddSong,     (float)(px + 125), actY, 32.0f, 1.0f, "+",   0.44f, -10.0f);
            draw_icon_or_txt(gAssets.iconDelete,      (float)(px + 175), actY, 28.0f, 1.0f, "del", 0.44f, -10.0f);
        } else {
            slap_pic_centered(&popupCanvas, &gAssets.iconSong[f],   (float)(px + 10), (float)(py + covS + 26), 0.52f, 0.52f, false, 1.0f, NULL, 0.0f);
            draw_scrollin_text(&popupCanvas, (float)(px + 28), (float)(py + covS + 16), 182.0f, 0.60f, fr_rgba(255, 255, 255, 255), previewTitle, uiElapsedTime);
            slap_pic_centered(&popupCanvas, &gAssets.iconArtist[f], (float)(px + 10), (float)(py + covS + 54), 0.52f, 0.52f, false, 1.0f, NULL, 0.0f);
            draw_scrollin_text(&popupCanvas, (float)(px + 28), (float)(py + covS + 45), 182.0f, 0.54f, fr_rgba(232, 232, 232, 240), previewArtist, uiElapsedTime);
            slap_pic_centered(&popupCanvas, &gAssets.iconAlbum[f],  (float)(px + 10), (float)(py + covS + 82), 0.44f, 0.44f, false, 1.0f, NULL, 0.0f);
            draw_scrollin_text(&popupCanvas, (float)(px + 28), (float)(py + covS + 73), 182.0f, 0.54f, fr_rgba(205, 205, 205, 228), previewAlbum, uiElapsedTime);
        }
    }

    fr_canvas_set_clip(&popupCanvas, inX, inY, inX + inW, inY + inH);
    if (barY < inY + inH) {
        draw_white_header_bar(inX, barY, inW, hdrH);
        FrColor inkDark = fr_rgba(36, 36, 36, 255), inkAccent = fr_rgba(64, 64, 64, 255);
        float cy = (float)(barY + 40), textY = cy - 11.0f, midX = (float)(fx + fw / 2);

        draw_icon_pair(gAssets.iconLeft, (float)(fx + 32), cy, 24.0f, 1.0f, NULL, 0.0f);
        static const char* const tabNames[4] = { "FILES", "PLAYLISTS", "FAVS", "RECENT" };
        draw_icon_pair(gAssets.iconQ, midX - 104.0f, cy, 24.0f, 1.0f, NULL, 0.0f);
        draw_da_font_centered(&popupCanvas, midX, textY, 0.68f, inkDark, tabNames[filesTab & 3]);
        draw_icon_pair(gAssets.iconE, midX + 104.0f, cy, 24.0f, 1.0f, NULL, 0.0f);

        const FrImage* sortImgs[5] = { &gAssets.iconNameUp[f], &gAssets.iconNameDown[f], &gAssets.iconArtist[f], &gAssets.iconAlbum[f], &gAssets.iconShuffle[f] };
        const float sortSc[5]      = { 0.68f, 0.68f, 0.58f, 0.48f, 0.52f };
        int sm = (fileSortMode >= 0 && fileSortMode < 5) ? fileSortMode : 0;
        slap_pic_centered(&popupCanvas, sortImgs[sm], (float)(fx + 434), cy, sortSc[sm], sortSc[sm], false, 1.0f, &inkDark, 1.0f);

        int srchX = fx + 480;
        if (searchTyping) draw_rect(&popupCanvas, srchX - 17, (int)cy - 15, 34, 30, fr_rgba(212, 212, 212, 185));
        slap_pic_centered(&popupCanvas, &gAssets.iconSearch[f], (float)srchX, cy, 0.46f, 0.46f, false, 1.0f, NULL, 0.0f);
        if (searchFilter[0] != '\0') draw_rect(&popupCanvas, srchX + 11, (int)cy - 12, 7, 7, inkAccent);
    }
    fr_canvas_reset_clip(&popupCanvas);
}

static void draw_da_settings(int fx, int fy, int fw, int fh, int barY, int crossX) {
    int inX = fx + 8, inY = fy + 8, inW = fw - 16, inH = fh - 16;
    int hdrH = 58, clipY0 = (barY + hdrH > inY) ? (barY + hdrH) : inY, clipY1 = inY + inH;
    int f = global10FpsFrame & 1;

    if (clipY0 < clipY1) {
        fr_canvas_set_clip(&popupCanvas, inX + 2, clipY0, inX + inW - 2, clipY1 - 2);
        draw_scrollin_bg(&popupCanvas, &gAssets.bgTile, inX, inY, inW, inH, 16, bgScrollX, bgScrollY);
        draw_round_box(&popupCanvas, inX, inY, inW, inH, 16, fr_rgba(10, 6, 14, 125));

        static const char* const labels[CFG_SETTINGS_COUNT] = {
            "Last.FM", "music folder", "UI sounds", "afk mode", "spotlight event",
            "pause bgm", "touch stars", "always on top", "Discord RPC", "Agustina size"
        };
        bool toggleVals[7] = { uiSfxEnabled, afkModeEnabled, lightEventEnabled, pauseBgmEnabled, touchStarsEnabled, alwaysOnTop, discordRpcEnabled };

        int startY = fy + 86, rowH = 48;
        draw_rect(&popupCanvas, fx + 46 + crossX, (int)(settingsSelY + 0.5f), fw - 96, 40, fr_rgba(75, 26, 56, 185));

        for (int v = 0; v < CFG_SETTINGS_VIS; v++) {
            int i = settingsScroll + v;
            if (i >= CFG_SETTINGS_COUNT) break;
            int ry = startY + v * rowH;
            bool isSel = (i == settingsCursor);
            if (!isSel) draw_rect(&popupCanvas, fx + 52 + crossX, ry + 40, fw - 108, 1, fr_rgba(255, 255, 255, 70));

            float icX = (float)(fx + 74 + crossX), icY = (float)(ry + 20);
            if (i == 0) {
                FrColor lfmOn = fr_rgba(120, 255, 160, 255);
                float lSc = fit_icon_scale(&gAssets.iconLastfm[f], 28.0f);
                slap_pic_centered(&popupCanvas, &gAssets.iconLastfm[f], icX, icY, lSc, lSc, false, 1.0f, lastfm_has_session ? &lfmOn : NULL, lastfm_has_session ? 0.60f : 0.0f);
            } else if (i == 1) {
                slap_pic_centered(&popupCanvas, &gAssets.iconFolder[f], icX, icY, 0.58f, 0.58f, false, 1.0f, NULL, 0.0f);
            } else if (i == 2) {
                slap_pic_centered(&popupCanvas, &gAssets.iconVolume[f], icX, icY, 0.60f, 0.60f, false, 1.0f, NULL, 0.0f);
            } else if (i == 3) {
                draw_icon_pair(gAssets.iconAfkMode, icX, icY, 26.0f, 1.0f, NULL, 0.0f);
            } else if (i == 4) {
                draw_icon_pair(gAssets.iconSpotlight, icX, icY, 28.0f, 1.0f, NULL, 0.0f);
            } else if (i == 5) {
                draw_icon_pair(gAssets.iconBgm, icX, icY, 34.0f, 1.0f, NULL, 0.0f);
            } else if (i == 6) {
                draw_icon_pair(gAssets.iconStar, icX, icY, 26.0f, 1.0f, NULL, 0.0f);
            } else if (i == 7) {
                draw_icon_pair(alwaysOnTop ? gAssets.iconLock : gAssets.iconUnlock, icX, icY, 24.0f, 1.0f, NULL, 0.0f);
            } else if (i == 8) {
                draw_icon_pair(gAssets.iconPair, icX, icY, 26.0f, 1.0f, NULL, 0.0f);
            } else if (i == 9) {
                draw_icon_pair(gAssets.iconWindow, icX, icY, 26.0f, 1.0f, NULL, 0.0f);
            }

            FrColor lblCol = isSel ? fr_rgba(255, 255, 255, 255) : fr_rgba(228, 228, 228, 232);
            draw_da_font(&popupCanvas, (float)(fx + 106 + crossX), (float)(ry + 8), 0.70f, lblCol, labels[i]);
            float popSc = (i == settingsPopRow && settingsTogglePop > 0.0f) ? (1.0f + 0.18f * settingsTogglePop) : 1.0f;

            if (i == 0) {
                char val[48] = "";
                FrColor vCol = fr_rgba(205, 205, 205, 225);
                if (lastfm_has_session && lastfm_username[0] != '\0') {
                    snprintf(val, sizeof(val), "%.12s", lastfm_username);
                    vCol = fr_rgba(255, 255, 255, 255);
                } else {
                    copy_str_safe(val, sizeof(val), "login!");
                }
                float vScale = 0.66f * popSc;
                draw_da_font(&popupCanvas, (float)(fx + fw - 66 + crossX) - how_wide_is_text(vScale, val),
                             (float)(ry + 9) - (popSc - 1.0f) * 10.0f, vScale, vCol, val);
            } else if (i == 1) {
                draw_icon_pair(gAssets.iconOpenFolder, (float)(fx + fw - 96 + crossX), icY, 66.0f * popSc, 1.0f, NULL, 0.0f);
            } else if (i == 9) {
                const char* val = agustina_size_name(agustinaSizePreset);
                float vScale = 0.66f * popSc;
                draw_da_font(&popupCanvas, (float)(fx + fw - 66 + crossX) - how_wide_is_text(vScale, val),
                             (float)(ry + 9) - (popSc - 1.0f) * 10.0f, vScale,
                             fr_rgba(255, 255, 255, 255), val);
            } else {
                bool on = toggleVals[i - 2];
                draw_icon_pair(on ? gAssets.iconOn : gAssets.iconOff, (float)(fx + fw - 88 + crossX), icY, 46.0f * popSc, 1.0f, NULL, 0.0f);
            }
        }

        slap_pic_centered(&popupCanvas, &gAssets.iconBracketUp[f],   (float)(fx + 36 + crossX),      settingsBracketY + 4.0f,  0.80f, 0.80f, false, 1.0f, NULL, 0.0f);
        slap_pic_centered(&popupCanvas, &gAssets.iconBracketDown[f], (float)(fx + fw - 44 + crossX), settingsBracketY + 34.0f, 0.80f, 0.80f, false, 1.0f, NULL, 0.0f);

        int barX = fx + fw - 22 + crossX, barH = CFG_SETTINGS_VIS * rowH - 8;
        draw_rect(&popupCanvas, barX, startY, 6, barH, fr_rgba(255, 255, 255, 55));
        int thumbH = (barH * CFG_SETTINGS_VIS) / CFG_SETTINGS_COUNT;
        int maxSc = CFG_SETTINGS_COUNT - CFG_SETTINGS_VIS;
        int thumbY = startY + ((maxSc > 0) ? ((settingsScroll * (barH - thumbH)) / maxSc) : 0);
        draw_rect(&popupCanvas, barX, thumbY, 6, thumbH, fr_rgba(255, 255, 255, 235));
    }

    fr_canvas_set_clip(&popupCanvas, inX, inY, inX + inW, inY + inH);
    if (barY < inY + inH) {
        draw_white_header_bar(inX, barY, inW, hdrH);
        FrColor inkDark = fr_rgba(36, 36, 36, 255);
        float cy = (float)(barY + 40);
        draw_icon_pair(gAssets.iconLeft, (float)(fx + 32), cy, 24.0f, 1.0f, NULL, 0.0f);
        draw_da_font_centered(&popupCanvas, (float)(fx + fw / 2), cy - 11.0f, 0.68f, inkDark, "SETTINGS");
    }
    fr_canvas_reset_clip(&popupCanvas);
}

void draw_popup_thing(void) {
    fr_canvas_clear(&popupCanvas, 0);
    if (popupAnim <= 0.01f) return;

    int fx, fy, fw, fh;
    get_frame_rect(&fx, &fy, &fw, &fh);
    float e = smoothstep01(menuSlideProgress);
    int curBarY = (fy + fh - 10) - (int)(e * (float)(fh - 18));

    if (g_lastfm_login_active) {
        const FrImage* bgCov = (lanControlRemote && hasLanCoverImg) ? &lanCoverBlurImg : &currentCoverBlur;
        draw_blurry_pan_pic(&popupCanvas, bgCov, fx + 8, fy + 8, fw - 16, fh - 16, 16, coverBgPanX, coverBgPanY, 1.22f);
        draw_lastfm_login_box(fx, fy, fw, fh);
    } else {
        if (e < 0.999f) draw_da_player(fx, fy, fw, fh);
        if (e > 0.001f) {
            if (activeSubView == 1) draw_da_files(fx, fy, fw, fh, curBarY, (int)subCrossX);
            else draw_da_settings(fx, fy, fw, fh, curBarY, (int)subCrossX);
        }
    }

    int f = global10FpsFrame & 1;
    float sx = (gAssets.popupFrame[0].w > 0) ? ((float)fw / (float)gAssets.popupFrame[0].w) : 1.0f;
    float sy = (gAssets.popupFrame[0].h > 0) ? ((float)fh / (float)gAssets.popupFrame[0].h) : 1.0f;
    fr_canvas_reset_clip(&popupCanvas);
    fill_popup_tail(fx, fy, fw, fh, sx, sy);
    slap_pic(&popupCanvas, &gAssets.popupFrame[f], (float)fx, (float)fy, sx, sy, !popupOnLeft, 1.0f, NULL, 0.0f);
    draw_rect(&popupCanvas, popupOnLeft ? (fx + fw - 22) : (fx + 8), fy + fh - 15, 14, 8, fr_rgba(255, 255, 255, 255));

    float tailX = popupOnLeft ? (float)(fx + fw - 12) : (float)(fx - (int)((float)gAssets.popupTail[0].w * sx) + 12);
    slap_pic(&popupCanvas, &gAssets.popupTail[f], tailX, (float)(fy + fh - 46), sx, sy, !popupOnLeft, 1.0f, NULL, 0.0f);

    float topBtnY = (float)(fy + 2);
    slap_pic_centered(&popupCanvas, &gAssets.settingsBtn[(pressedButton == BTN_SETTINGS || popupView == 2) ? 1 : 0], (float)(fx + 40), topBtnY, 0.98f, 0.98f, false, 1.0f, NULL, 0.0f);
    slap_pic_centered(&popupCanvas, &gAssets.lyricsBtn[(pressedButton == BTN_LYRICS || (popupView == 0 && lyricsEnabled)) ? 1 : 0], (float)(fx + 104), topBtnY, 0.94f, 0.94f, false, 1.0f, NULL, 0.0f);
    slap_pic_centered(&popupCanvas, &gAssets.filesBtn[(pressedButton == BTN_FILES || popupView == 1) ? 1 : 0], (float)(fx + 168), topBtnY, 0.94f, 0.94f, false, 1.0f, NULL, 0.0f);
    slap_pic_centered(&popupCanvas, &gAssets.closeBtn[(pressedButton == BTN_CLOSE) ? 1 : 0], (float)(fx + fw - 36), topBtnY, 0.96f, 0.96f, false, 1.0f, NULL, 0.0f);

    if (e < 0.98f && !g_lastfm_login_active) {
        float btnVis = 1.0f - e, btnSc = 0.78f + 0.22f * btnVis;
        float botY = (float)(fy + fh - 6) + e * 22.0f;
        bool effPlaying = lanControlRemote ? (lanPeerPlaying && !lanPeerPaused) : (isPlaying && !isPaused);
        const FrImage* playI = effPlaying ? &gAssets.pausedBtn[(pressedButton == BTN_PLAY) ? 1 : 0]
                                          : &gAssets.playBtn[(pressedButton == BTN_PLAY) ? 1 : 0];
        slap_pic_centered(&popupCanvas, &gAssets.prevBtn[(pressedButton == BTN_PREV) ? 1 : 0], (float)(fx + 140), botY,        0.78f * btnSc, 0.78f * btnSc, false, btnVis, NULL, 0.0f);
        slap_pic_centered(&popupCanvas, playI,                                                 (float)(fx + 260), botY - 2.0f, 0.80f * btnSc, 0.80f * btnSc, false, btnVis, NULL, 0.0f);
        slap_pic_centered(&popupCanvas, &gAssets.nextBtn[(pressedButton == BTN_NEXT) ? 1 : 0], (float)(fx + 380), botY,        0.78f * btnSc, 0.78f * btnSc, false, btnVis, NULL, 0.0f);
    }

    if (volMenuAnim > 0.01f && !g_lastfm_login_active) draw_lil_menu(fx, fy, fw, fh);

    if (plPickerOpen && !g_lastfm_login_active) {
        int ww = 430, wh = 263;
        int wx = fx + (fw - ww) / 2, wy = fy + (fh - wh) / 2;
        draw_rect(&popupCanvas, fx + 8, fy + 8, fw - 16, fh - 16, fr_rgba(0, 0, 0, 155));
        draw_rect(&popupCanvas, wx + 17, wy + 38, ww - 44, wh - 55, fr_rgba(52, 38, 72, 242));
        const FrImage* winImg = &gAssets.iconWindow[f];
        if (winImg->pixels && winImg->w > 0 && winImg->h > 0) {
            slap_pic(&popupCanvas, winImg, (float)wx, (float)wy, (float)ww / (float)winImg->w, (float)wh / (float)winImg->h, false, 1.0f, NULL, 0.0f);
        }

        draw_da_font(&popupCanvas, (float)(wx + 24), (float)(wy + 41), 0.72f, fr_rgba(255, 255, 255, 255), "add to playlist");
        draw_scrollin_text(&popupCanvas, (float)(wx + 228), (float)(wy + 46), 124.0f, 0.54f, fr_rgba(225, 215, 238, 240), plPickerTrackTitle, uiElapsedTime);

        int listY = wy + 81, rowH = 29, vis = 4;
        if (plPickerCount == 0) {
            draw_da_font_centered(&popupCanvas, (float)(wx + ww / 2 - 8), (float)(listY + 42), 0.66f, fr_rgba(235, 230, 245, 240), "js a lot of NOTHING :(");
        } else {
            int maxSc = (plPickerCount > vis) ? (plPickerCount - vis) : 0;
            if (plPickerScroll > maxSc) plPickerScroll = maxSc;
            if (plPickerScroll < 0) plPickerScroll = 0;
            for (int r = 0; r < vis; r++) {
                int idx = plPickerScroll + r;
                if (idx >= plPickerCount) break;
                int ry = listY + r * rowH;
                bool hasIt = is_song_in_playlist(plPickerList[idx].path, plPickerTrackPath);
                draw_rect(&popupCanvas, wx + 22, ry, ww - 54, rowH - 3, hasIt ? fr_rgba(128, 66, 114, 195) : fr_rgba(255, 255, 255, 28));
                if (hasIt) {
                    draw_icon_pair(gAssets.iconCheck, (float)(wx + 39), (float)(ry + (rowH - 3) / 2), 22.0f, 1.0f, NULL, 0.0f);
                } else {
                    draw_icon_pair(gAssets.iconCreate, (float)(wx + 39), (float)(ry + (rowH - 3) / 2), 16.0f, 0.44f, NULL, 0.0f);
                }
                draw_scrollin_text(&popupCanvas, (float)(wx + 58), (float)(ry + 2), (float)(ww - 146), 0.64f, fr_rgba(255, 255, 255, 255), plPickerList[idx].name, uiElapsedTime);
                char cntB[16];
                snprintf(cntB, sizeof(cntB), "(%d)", plPickerList[idx].trackCount);
                draw_da_font(&popupCanvas, (float)(wx + ww - 84), (float)(ry + 3), 0.56f, fr_rgba(225, 220, 235, 240), cntB);
            }
        }

        int botY = wy + 206;
        if (plNameModalMode == 3) {
            draw_rect(&popupCanvas, wx + 22, botY, ww - 98, 34, fr_rgba(16, 10, 24, 225));
            char eb[80];
            snprintf(eb, sizeof(eb), "%s_", plNameEditBuf);
            draw_scrollin_text(&popupCanvas, (float)(wx + 28), (float)(botY + 5), (float)(ww - 112), 0.68f, fr_rgba(255, 255, 255, 255), eb, uiElapsedTime);
            draw_icon_pair(gAssets.iconSave, (float)(wx + ww - 54), (float)(botY + 17), 30.0f, 1.0f, NULL, 0.0f);
        } else {
            draw_icon_pair(gAssets.iconCreate, (float)(wx + 42), (float)(botY + 17), 26.0f, 1.0f, NULL, 0.0f);
            draw_da_font(&popupCanvas, (float)(wx + 64), (float)(botY + 4), 0.68f, fr_rgba(255, 255, 255, 255), "create new playlist");
        }
    } else if ((plNameModalMode == 1 || plNameModalMode == 2 || deviceRenameTarget >= -1) && !g_lastfm_login_active) {
        int ww = 410, wh = 251;
        int wx = fx + (fw - ww) / 2, wy = fy + (fh - wh) / 2;
        draw_rect(&popupCanvas, fx + 8, fy + 8, fw - 16, fh - 16, fr_rgba(0, 0, 0, 155));
        draw_rect(&popupCanvas, wx + 16, wy + 36, ww - 42, wh - 52, fr_rgba(52, 38, 72, 242));
        const FrImage* winImg = &gAssets.iconWindow[f];
        if (winImg->pixels && winImg->w > 0 && winImg->h > 0) {
            slap_pic(&popupCanvas, winImg, (float)wx, (float)wy, (float)ww / (float)winImg->w, (float)wh / (float)winImg->h, false, 1.0f, NULL, 0.0f);
        }
        bool isDevRen = (deviceRenameTarget >= -1 && plNameModalMode == 0);
        const char* hdrTxt = isDevRen ? "rename device" : ((plNameModalMode == 1) ? "create new playlist" : "rename playlist");
        draw_da_font(&popupCanvas, (float)(wx + 24), (float)(wy + 39), 0.74f, fr_rgba(255, 255, 255, 255), hdrTxt);
        draw_rect(&popupCanvas, wx + 22, wy + 92, ww - 54, 80, fr_rgba(16, 10, 24, 232));
        char eb[80];
        snprintf(eb, sizeof(eb), "%s_", isDevRen ? deviceEditBuf : plNameEditBuf);
        draw_scrollin_text(&popupCanvas, (float)(wx + 32), (float)(wy + 115), (float)(ww - 74), 0.94f, fr_rgba(255, 255, 255, 255), eb, uiElapsedTime);
        int botCy = wy + 215;
        draw_icon_pair(gAssets.iconSave, (float)(wx + ww / 2 - 36), (float)botCy, 30.0f, 1.0f, NULL, 0.0f);
        draw_da_font(&popupCanvas, (float)(wx + ww / 2 - 12), (float)(botCy - 14), 0.74f, fr_rgba(255, 255, 255, 255), "save");
    }

    draw_star_pool(&popupStars, &popupCanvas);

    if (pairNoticeTimer > 0.0f) {
        float a = (pairNoticeTimer < 0.35f) ? (pairNoticeTimer / 0.35f) : 1.0f;
        if (pairNoticeIsFav && gAssets.iconFavNotif[f].pixels && gAssets.iconFavNotif[f].w > 0) {
            const FrImage* fn = &gAssets.iconFavNotif[f];
            float nw = 248.0f;
            float sc = nw / (float)fn->w;
            float nh = (float)fn->h * sc;
            float nx = (float)(fx + fw / 2) - nw * 0.5f;
            float ny = (float)(fy + fh - 86) - nh * 0.5f;
            draw_round_box(&popupCanvas, (int)(nx + nw * 0.21f), (int)(ny + nh * 0.17f), (int)(nw * 0.73f), (int)(nh * 0.65f), 8, fr_rgba(24, 14, 24, (uint8_t)(235.0f * a)));
            slap_pic(&popupCanvas, fn, nx, ny, sc, sc, false, a, NULL, 0.0f);
        } else if (gAssets.iconNotif[f].pixels && gAssets.iconNotif[f].w > 0) {
            const FrImage* nf = &gAssets.iconNotif[f];
            float nw = 264.0f;
            float sc = nw / (float)nf->w;
            float nh = (float)nf->h * sc;
            float nx = (float)(fx + fw / 2) - nw * 0.5f;
            float ny = (float)(fy + fh - 86) - nh * 0.5f;
            draw_round_box(&popupCanvas, (int)(nx + nw * 0.25f), (int)(ny + nh * 0.35f), (int)(nw * 0.69f), (int)(nh * 0.39f), 8, fr_rgba(24, 16, 28, (uint8_t)(235.0f * a)));
            slap_pic(&popupCanvas, nf, nx, ny, sc, sc, false, a, NULL, 0.0f);
            float fSc = 0.76f;
            float tx = nx + nw * 0.305f;
            float tw = nw * 0.605f;
            float ty = ny + nh * 0.545f - 18.0f * fSc;
            draw_scrollin_text(&popupCanvas, tx, ty, tw, fSc, fr_rgba(255, 255, 255, (uint8_t)(255.0f * a)), pairNoticeText, pairNoticeElapsed + 1.0f);
        } else {
            float tw = how_wide_is_text(0.54f, pairNoticeText) + 30.0f;
            if (tw < 160.0f) tw = 160.0f;
            int tx = fx + (fw - (int)tw) / 2, ty = fy + fh - 96;
            draw_rect(&popupCanvas, tx, ty, (int)tw, 34, fr_rgba(24, 10, 22, (uint8_t)(175.0f * a)));
            draw_da_font_centered(&popupCanvas, (float)(tx + (int)tw / 2), (float)(ty + 4), 0.54f, fr_rgba(255, 255, 255, (uint8_t)(255.0f * a)), pairNoticeText);
        }
    }
}

void poke_agustina_down(int screenX, int screenY, int button, bool shiftHeld) {
    (void)shiftHeld;
    if (button == 2) { platform_open_context_menu(screenX, screenY); return; }
    if (button == 1) {
        squish_agustina();
        yeet_stars_into_pool(&agustinaStars, (float)screenX - agustinaX, (float)screenY - agustinaY, 5, true);
        return;
    }
    if (button != 0) return;

    agustinaPointerDown = true;
    agustinaDragging = false;
    agustinaDragStarDist = 0.0f;
    dragStartMouseX = screenX; dragStartMouseY = screenY;
    lastDragMouseX = (float)screenX; lastDragMouseY = (float)screenY;
    dragOffsetX = (float)screenX - agustinaX;
    dragOffsetY = (float)screenY - agustinaY;
    squish_agustina();
    yeet_stars_into_pool(&agustinaStars, (float)screenX - agustinaX, (float)screenY - agustinaY, 5, true);
}

void drag_agustina_around(int screenX, int screenY) {
    if (!agustinaPointerDown) return;
    int dx = screenX - dragStartMouseX, dy = screenY - dragStartMouseY;
    if (!agustinaDragging && (dx * dx + dy * dy > 100)) {
        agustinaDragging = true;
        agustinaAirborne = false;
        agustinaVx = 0.0f; agustinaVy = 0.0f;
        agustinaDragStarDist = 0.0f;
        yeet_stars_into_pool(&agustinaStars, (float)screenX - agustinaX, (float)screenY - agustinaY, 5, true);
    }
    if (!agustinaDragging) return;

    float stepX = (float)screenX - lastDragMouseX;
    float stepY = (float)screenY - lastDragMouseY;
    agustinaVx = stepX * 28.0f;
    agustinaVy = stepY * 28.0f;
    if (agustinaVx > 1400.0f) agustinaVx = 1400.0f; else if (agustinaVx < -1400.0f) agustinaVx = -1400.0f;
    if (agustinaVy > 1400.0f) agustinaVy = 1400.0f; else if (agustinaVy < -1400.0f) agustinaVy = -1400.0f;
    lastDragMouseX = (float)screenX; lastDragMouseY = (float)screenY;

    agustinaX = (float)screenX - dragOffsetX;
    agustinaY = (float)screenY - dragOffsetY;

    agustinaDragStarDist += sqrtf(stepX * stepX + stepY * stepY);
    if (agustinaDragStarDist >= 42.0f) {
        agustinaDragStarDist = 0.0f;
        yeet_stars_into_pool(&agustinaStars, (float)screenX - agustinaX, (float)screenY - agustinaY, 2, true);
    }
    place_popup_next_to_agustina();
}

void let_go_of_agustina(int screenX, int screenY, int button, bool shiftHeld) {
    (void)screenX; (void)screenY;
    if (button != 0 || !agustinaPointerDown) return;
    agustinaPointerDown = false;

    if (!agustinaDragging) {
        if (!shiftHeld) {
            popupOpen = !popupOpen;
            if (!popupOpen && g_lastfm_login_active) close_lastfm_qr_thing();
            if (popupOpen) { place_popup_next_to_agustina(); update_lil_preview(); }
        }
    } else {
        agustinaDragging = false;
        platform_update_work_area();
        float groundY = agustina_floor_y();
        if (agustinaY < groundY - 4.0f) {
            agustinaAirborne = true;
        } else {
            agustinaY = groundY;
            agustinaAirborne = false;
            squish_agustina();
        }
        appStateDirty = true;
    }
}

static void poke_settings_row(int row) { //para
    beep_click_sfx();
    settingsPopRow = row;
    settingsTogglePop = 1.0f;
    if (row == 0) {
        if (g_lastfm_login_active) close_lastfm_qr_thing();
        else open_lastfm_qr_thing();
    } else if (row == 1) {
        char picked[1024] = "";
        if (platform_pick_folder(musicRootDir, picked, sizeof(picked))) {
            copy_str_safe(musicRootDir, sizeof(musicRootDir), picked);
            filesTab = 0;
            open_da_folder(musicRootDir);
            appStateDirty = true;
            pop_lil_toast("folder updated !", 1.8f);
        }
    } else if (row == 9) {
        ui_set_agustina_size((agustinaSizePreset + 1) % 3);
    } else if (row >= 2 && row <= 8) {
        bool* toggles[7] = { &uiSfxEnabled, &afkModeEnabled, &lightEventEnabled, &pauseBgmEnabled, &touchStarsEnabled, &alwaysOnTop, &discordRpcEnabled };
        *toggles[row - 2] = !(*toggles[row - 2]);
        if (row == 2 && uiSfxEnabled) beep_click_sfx();
        if (row == 3 && !afkModeEnabled) idleTimer = 0.0f;
        if (row == 7) platform_apply_always_on_top(alwaysOnTop);
        appStateDirty = true;
    }
}

static void scrub_wave_at_x(int x, int fx, int fw) {
    float dur = lanControlRemote ? lanRemoteDuration : songDuration;
    if (dur <= 0.0f) return;
    float frac = (float)(x - (fx + 22)) / (float)(fw - 44);
    if (frac < 0.0f) frac = 0.0f; else if (frac > 1.0f) frac = 1.0f;
    jump_song_to_sec(frac * dur);
}

void ui_click_down(int x, int y, int button, bool doubleClick) {
    idleTimer = 0.0f;
    if (button != 0) return;
    pop_click_stars((float)x, (float)y);

    int fx, fy, fw, fh;
    get_frame_rect(&fx, &fy, &fw, &fh);
    float topBtnY = (float)(fy + 2);

    if (hit_circle(x, y, (float)(fx + 40), topBtnY, 28.0f)) {
        pressedButton = BTN_SETTINGS; beep_click_sfx(); nuke_open_overlays();
        popupView = (popupView == 2) ? 0 : 2;
        return;
    }
    if (hit_circle(x, y, (float)(fx + 104), topBtnY, 28.0f)) {
        pressedButton = BTN_LYRICS; beep_click_sfx(); nuke_open_overlays();
        if (popupView != 0) { popupView = 0; lyricsEnabled = true; }
        else lyricsEnabled = !lyricsEnabled;
        appStateDirty = true;
        return;
    }
    if (hit_circle(x, y, (float)(fx + 168), topBtnY, 28.0f)) {
        pressedButton = BTN_FILES; beep_click_sfx(); nuke_open_overlays();
        popupView = (popupView == 1) ? 0 : 1;
        if (popupView == 1) update_lil_preview();
        return;
    }
    if (hit_circle(x, y, (float)(fx + fw - 36), topBtnY, 30.0f)) {
        pressedButton = BTN_CLOSE; beep_click_sfx(); nuke_open_overlays();
        popupOpen = false;
        return;
    }

    if (g_lastfm_login_active) {
        beep_click_sfx();
        if (x >= fx + 150 && x <= fx + 370 && y >= fy + 64 && y <= fy + 258) open_lastfm_in_browser();
        else close_lastfm_qr_thing();
        return;
    }

    if (plPickerOpen) {
        int ww = 430, wh = 263;
        int wx = fx + (fw - ww) / 2, wy = fy + (fh - wh) / 2;
        if (hit_circle(x, y, (float)wx + (float)ww * 0.920f, (float)wy + (float)wh * 0.127f, 29.0f) ||
            x < wx || x > wx + ww || y < wy || y > wy + wh) {
            beep_click_sfx(); plPickerOpen = false; plNameModalMode = 0;
            return;
        }
        int botY = wy + 202;
        if (y >= botY && y <= wy + wh - 10) {
            beep_click_sfx();
            if (plNameModalMode == 3) { if (x >= wx + ww - 88) submit_playlist_name(); }
            else { plNameModalMode = 3; plNameEditBuf[0] = '\0'; }
            return;
        }
        int listY = wy + 81, rowH = 29;
        if (y >= listY && y < listY + 4 * rowH && plPickerCount > 0) {
            int idx = plPickerScroll + (y - listY) / rowH;
            if (idx >= 0 && idx < plPickerCount) {
                beep_click_sfx();
                bool added = flip_song_in_playlist(plPickerList[idx].path, plPickerTrackPath);
                plPickerCount = grab_all_playlists(plPickerList, MAX_MANAGED_PLAYLISTS);
                pop_lil_toast(added ? "added !" : "removed,,", 1.5f);
                if (inPlaylistView && strcasecmp(activePlaylistPath, plPickerList[idx].path) == 0) {
                    open_da_playlist(activePlaylistPath);
                }
            }
        }
        return;
    }

    if (plNameModalMode == 1 || plNameModalMode == 2 || deviceRenameTarget >= -1) {
        int ww = 410, wh = 251;
        int wx = fx + (fw - ww) / 2, wy = fy + (fh - wh) / 2;
        bool isDevRen = (deviceRenameTarget >= -1 && plNameModalMode == 0);
        if (hit_circle(x, y, (float)wx + (float)ww * 0.920f, (float)wy + (float)wh * 0.127f, 28.0f) ||
            x < wx || x > wx + ww || y < wy || y > wy + wh) {
            beep_click_sfx();
            if (isDevRen) deviceRenameTarget = -2;
            else plNameModalMode = 0;
            return;
        }
        if (y >= wy + 194 && y <= wy + wh - 10) {
            beep_click_sfx();
            if (isDevRen) submit_device_rename();
            else submit_playlist_name();
        }
        return;
    }

    if (popupView == 0) {
        int barY = fy + 40;
        if (y >= barY - 18 && y <= barY + 18 && x >= fx + 198 && x <= fx + 312) {
            beep_click_sfx();
            deviceMenuOpen = !deviceMenuOpen;
            if (!deviceMenuOpen) { devicePairTab = false; deviceRenameTarget = -2; }
            return;
        }

        if (deviceMenuOpen) {
            int mx = fx + 206, my = fy + 46, mw = (int)(144.0f * 1.50f), mh = (int)(194.0f * 1.50f);
            if (x >= mx && x <= mx + mw && y >= my && y <= my + mh) {
                if (y >= my + 16 && y <= my + 70) {
                    if (x >= mx + 118 && x <= mx + 162) nudge_volume(-0.10f);
                    else if (x >= mx + 163 && x <= mx + 210) nudge_volume(0.10f);
                    return;
                }
                int cX = mx + 10, cW = mw - 22;
                if (y >= my + 74 && y < my + 74 + LM_VOLBAR_H - 4) {
                    volBarDragging = true;
                    set_vol_from_slider_x(x, fx);
                    return;
                }
                int cTop = my + 74 + LM_VOLBAR_H;
                int cBot = my + mh - 12;

                if (!devicePairTab) {
                    if (pairedDeviceCount == 0) {
                        int midY = cTop + (cBot - cTop) / 2;
                        if (y >= cTop && y < midY) {
                            beep_click_sfx();
                            if (x >= cX + cW - 42 && y <= cTop + 36) {
                                deviceRenameTarget = -1;
                                copy_str_safe(deviceEditBuf, sizeof(deviceEditBuf), myDeviceName);
                            } else { pick_lan_device(-1); deviceMenuOpen = false; }
                        } else if (y >= midY && y <= cBot) {
                            beep_click_sfx(); devicePairTab = true; deviceRenameTarget = -2; deviceListScroll = 0;
                        }
                    } else {
                        int div1Y = cTop + 46, div2Y = cBot - 36, listTopY = div1Y + 4;
                        int rH = (div2Y - listTopY - 2) / 2;
                        if (rH < 38) rH = 38;
                        if (y >= cTop && y < div1Y) {
                            beep_click_sfx();
                            if (x >= cX + cW - 40) {
                                deviceRenameTarget = -1;
                                copy_str_safe(deviceEditBuf, sizeof(deviceEditBuf), myDeviceName);
                            } else { pick_lan_device(-1); deviceMenuOpen = false; }
                        } else if (y >= listTopY && y < div2Y) {
                            int slot = (y - listTopY) / rH, idx = deviceListScroll + slot;
                            if (slot >= 0 && slot < 2 && idx >= 0 && idx < pairedDeviceCount) {
                                beep_click_sfx();
                                if (x >= cX + cW - 26) kick_lan_device(idx);
                                else if (x >= cX + cW - 52) {
                                    deviceRenameTarget = idx;
                                    copy_str_safe(deviceEditBuf, sizeof(deviceEditBuf), pairedDevices[idx].name);
                                } else { pick_lan_device(idx); if (lanControlRemote) deviceMenuOpen = false; }
                            }
                        } else if (y >= div2Y && y <= cBot) {
                            beep_click_sfx();
                            if (pairedDeviceCount > 2 && x <= cX + 30) { if (deviceListScroll > 0) deviceListScroll--; }
                            else if (pairedDeviceCount > 2 && x >= cX + cW - 30) { if (deviceListScroll < pairedDeviceCount - 2) deviceListScroll++; }
                            else { devicePairTab = true; deviceRenameTarget = -2; deviceListScroll = 0; }
                        }
                    }
                } else {
                    int divY = cTop + 30;
                    if (y >= cTop && y <= divY) {
                        beep_click_sfx();
                        if (nearbyDeviceCount > 3 && x >= cX + cW - 52 && x <= cX + cW - 26) { if (deviceListScroll > 0) deviceListScroll--; }
                        else if (nearbyDeviceCount > 3 && x >= cX + cW - 25) { if (deviceListScroll < nearbyDeviceCount - 3) deviceListScroll++; }
                        else { devicePairTab = false; deviceListScroll = 0; }
                    } else if (y > divY && y <= cBot && nearbyDeviceCount > 0) {
                        int rH = (cBot - divY - 6) / 3;
                        if (rH > 0) {
                            int slot = (y - (divY + 4)) / rH, idx = deviceListScroll + slot;
                            if (slot >= 0 && slot < 3 && idx >= 0 && idx < nearbyDeviceCount) {
                                beep_click_sfx(); pair_nearby_homie(idx); devicePairTab = false; deviceListScroll = 0;
                            }
                        }
                    }
                }
                return;
            }
            deviceMenuOpen = false; devicePairTab = false; deviceRenameTarget = -2;
        }

        float botY = (float)(fy + fh - 6);
        if (hit_circle(x, y, (float)(fx + 260), botY - 2.0f, 60.0f)) { pressedButton = BTN_PLAY; beep_click_sfx(); flip_play_pause(); return; }
        if (hit_circle(x, y, (float)(fx + 140), botY, 40.0f))        { pressedButton = BTN_PREV; beep_click_sfx(); skip_prev_song();  return; }
        if (hit_circle(x, y, (float)(fx + 380), botY, 40.0f))        { pressedButton = BTN_NEXT; beep_click_sfx(); skip_next_song();  return; }

        if (y >= barY - 18 && y <= barY + 18) {
            if (x >= fx + 318 && x <= fx + 362) {
                beep_click_sfx();
                if (lanControlRemote) { lanRemoteRepeat = !lanRemoteRepeat; yeet_lan_cmd("REPEAT"); }
                else { repeatEnabled = !repeatEnabled; appStateDirty = true; }
                return;
            }
            if (x >= fx + 363 && x <= fx + 402) {
                beep_click_sfx();
                if (lanControlRemote) { lanRemoteShuffle = !lanRemoteShuffle; yeet_lan_cmd("SHUFFLE"); }
                else toggle_shuffle_shii(!shuffleEnabled);
                return;
            }
            if (x >= fx + 403 && x <= fx + 448) {
                beep_click_sfx();
                if (!lanControlRemote && currentTrackPath[0] != '\0') {
                    bool added = flip_song_fav(currentTrackPath);
                    if (added) pop_fav_toast(1.6f);
                    else pop_lil_toast("removed,, ugh,,", 1.5f);
                }
                return;
            }
            if (x >= fx + 449 && x <= fx + 494) {
                beep_click_sfx();
                if (!lanControlRemote && currentTrackPath[0] != '\0') open_playlist_picker(currentTrackPath, currentTrackTitle);
                else pop_lil_toast("play a local song first,,", 1.5f);
                return;
            }
        }

        int waveCy = fy + 306;
        if (x >= fx + 18 && x <= fx + fw - 18 && y >= waveCy - 26 && y <= waveCy + 26) {
            beep_click_sfx(); scrubbingWave = true; scrub_wave_at_x(x, fx, fw);
            return;
        }
    } else if (popupView == 1) {
        int hdrY = fy + 8, hdrH = 58;
        if (y >= hdrY && y <= hdrY + hdrH) {
            beep_click_sfx();
            if (x >= fx + 8 && x <= fx + 68) { searchTyping = false; popupView = 0; }
            else if (x >= fx + 69 && x <= fx + 260) { searchTyping = false; filesTabSlideX = -220.0f; switch_filezz_tab((filesTab + 3) % 4); }
            else if (x >= fx + 261 && x <= fx + 408) { searchTyping = false; filesTabSlideX = 220.0f; switch_filezz_tab((filesTab + 1) % 4); }
            else if (x >= fx + 409 && x <= fx + 458) cycle_sort_thingy();
            else if (x >= fx + 459 && x <= fx + fw - 8) searchTyping = !searchTyping;
            return;
        }
        if (plAddSongMode && x >= fx + 128 && x <= fx + 210 && y >= fy + 70 && y <= fy + 118) {
            beep_click_sfx(); plAddSongMode = false; switch_filezz_tab(1);
            return;
        }

        int listTop = files_list_top(fy);
        int visRows = files_vis_rows();
        int rowH = 38;
        if (x >= fx + 16 && x <= fx + 264 && y >= listTop && y < listTop + visRows * rowH) {
            int idx = scrollOffset + (y - listTop) / rowH;
            if (idx >= 0 && idx < fileCount) {
                beep_click_sfx();
                bool openNow = (doubleClick || selectedFile == idx);
                selectedFile = idx;
                update_lil_preview();
                if (openNow) open_selected_filezz_item(idx, "alrdy on the playlist");
            }
            return;
        }

        int px = fx + 292, py = fy + 108, covS = 156;
        if (filesTab == 1 && !inPlaylistView && x >= fx + fw - 58 && x <= fx + fw - 10 && y >= fy + 70 && y <= fy + 106) {
            beep_click_sfx(); plNameModalMode = 1; plNameEditBuf[0] = '\0';
            return;
        }
        if (inPlaylistView && x >= fx + fw - 58 && x <= fx + fw - 10 && y >= fy + 70 && y <= fy + 106) {
            beep_click_sfx(); plAddSongMode = true;
            copy_str_safe(plAddSongTargetPath, sizeof(plAddSongTargetPath), activePlaylistPath);
            chop_file_ext(just_the_filename(activePlaylistPath), plAddSongTargetName, sizeof(plAddSongTargetName));
            load_pl_add_cover(plAddSongTargetPath);
            switch_filezz_tab(0);
            pop_lil_toast("select song to add !", 1.6f);
            return;
        }

        bool selValid = (fileCount > 0 && selectedFile >= 0 && selectedFile < fileCount);
        bool selIsPlRow = (selValid && fileList[selectedFile].is_playlist);
        bool selIsTrack = (selValid && !fileList[selectedFile].is_dir && !fileList[selectedFile].is_playlist);

        if (selIsPlRow && !inPlaylistView && y >= py + covS + 38 && y <= py + covS + 94) {
            if (x >= px && x < px + 50) {
                beep_click_sfx();
                char imgPath[1024] = "";
                if (platform_pick_image_file(imgPath, sizeof(imgPath))) {
                    set_playlist_pic(fileList[selectedFile].fullPath, imgPath);
                    previewIdx = -1; update_lil_preview();
                    pop_lil_toast("updated cover,,", 1.5f);
                }
                return;
            }
            if (x >= px + 50 && x < px + 100) {
                beep_click_sfx(); plNameModalMode = 2;
                copy_str_safe(plEditTargetPath, sizeof(plEditTargetPath), fileList[selectedFile].fullPath);
                chop_file_ext(fileList[selectedFile].name, plNameEditBuf, sizeof(plNameEditBuf));
                return;
            }
            if (x >= px + 100 && x < px + 150) {
                beep_click_sfx(); plAddSongMode = true;
                copy_str_safe(plAddSongTargetPath, sizeof(plAddSongTargetPath), fileList[selectedFile].fullPath);
                chop_file_ext(fileList[selectedFile].name, plAddSongTargetName, sizeof(plAddSongTargetName));
                load_pl_add_cover(plAddSongTargetPath);
                switch_filezz_tab(0);
                pop_lil_toast("select song to add !", 1.6f);
                return;
            }
            if (x >= px + 150 && x <= px + 206) {
                beep_click_sfx();
                if (nuke_da_playlist(fileList[selectedFile].fullPath)) {
                    pop_lil_toast("deleted playlist,,,", 1.5f);
                    switch_filezz_tab(1);
                }
                return;
            }
        }

        if (x >= px + covS + 2 && x <= px + covS + 52) {
            if (y >= py + covS - 44 && y <= py + covS + 6) {
                if (selIsTrack) {
                    beep_click_sfx();
                    bool added = flip_song_fav(fileList[selectedFile].fullPath);
                    previewIsFav = added;
                    if (added) pop_fav_toast(1.6f);
                    else pop_lil_toast("removed,, ugh,,", 1.5f);
                    if (filesTab == 2 && !added) switch_filezz_tab(2);
                }
                return;
            }
            if (y >= py + covS - 84 && y < py + covS - 44) {
                if (selIsTrack) { beep_click_sfx(); open_playlist_picker(fileList[selectedFile].fullPath, previewTitle); }
                return;
            }
            if (inPlaylistView && y >= py + covS - 124 && y < py + covS - 84) {
                if (selIsTrack) {
                    beep_click_sfx();
                    yeet_song_from_playlist(activePlaylistPath, fileList[selectedFile].fullPath);
                    open_da_playlist(activePlaylistPath);
                    pop_lil_toast("removed from playlist!", 1.4f);
                }
                return;
            }
        }
        if (x >= px && x <= px + covS && y >= py && y <= py + covS) {
            if (selValid) { beep_click_sfx(); open_selected_filezz_item(selectedFile, "already on it lmao"); }
            return;
        }
        if (x >= fx + 286 && x <= fx + fw - 10 && y >= fy + 72 && y <= fy + 104) {
            beep_click_sfx();
            if (go_back_a_folder()) filesTabSlideX = -160.0f;
            return;
        }
    } else if (popupView == 2) {
        if (y >= fy + 8 && y <= fy + 66) { beep_click_sfx(); popupView = 0; return; }
        int startY = fy + 86, rowH = 48;
        if (x >= fx + 36 && x <= fx + fw - 38 && y >= startY && y < startY + CFG_SETTINGS_VIS * rowH) {
            int idx = settingsScroll + (y - startY) / rowH;
            if (idx >= 0 && idx < CFG_SETTINGS_COUNT) { settingsCursor = idx; poke_settings_row(idx); }
        }
    }
}

void ui_hover_move(int x, int y, bool leftDown) {
    (void)y;
    if (volBarDragging) {
        if (leftDown) {
            int dfx, dfy, dfw, dfh;
            get_frame_rect(&dfx, &dfy, &dfw, &dfh);
            set_vol_from_slider_x(x, dfx);
        } else volBarDragging = false;
    }
    if (scrubbingWave && leftDown && popupView == 0) {
        int fx, fy, fw, fh;
        get_frame_rect(&fx, &fy, &fw, &fh);
        scrub_wave_at_x(x, fx, fw);
    }
}

void ui_click_up(int x, int y, int button) {
    (void)x; (void)y;
    if (button == 0) { pressedButton = BTN_NONE; scrubbingWave = false; volBarDragging = false; }
}

void ui_scroll_wheel(int x, int y, int delta) {
    (void)x; (void)y;
    idleTimer = 0.0f;
    int step = (delta > 0) ? -1 : 1;
    if (plPickerOpen) {
        int maxSc = (plPickerCount > 4) ? (plPickerCount - 4) : 0;
        plPickerScroll += step;
        if (plPickerScroll < 0) plPickerScroll = 0;
        if (plPickerScroll > maxSc) plPickerScroll = maxSc;
        return;
    }
    if (popupView == 0) {
        if (deviceMenuOpen) { deviceListScroll += step; if (deviceListScroll < 0) deviceListScroll = 0; }
        else nudge_volume((delta > 0) ? 0.05f : -0.05f);
    } else if (popupView == 1) {
        int visRows = files_vis_rows();
        int maxSc = (fileCount > visRows) ? (fileCount - visRows) : 0;
        scrollOffset += step * 2;
        if (scrollOffset < 0) scrollOffset = 0;
        if (scrollOffset > maxSc) scrollOffset = maxSc;
    } else if (popupView == 2) {
        int maxSc = CFG_SETTINGS_COUNT - CFG_SETTINGS_VIS;
        settingsScroll += step;
        if (settingsScroll < 0) settingsScroll = 0;
        if (settingsScroll > maxSc) settingsScroll = maxSc;
        if (settingsCursor < settingsScroll) settingsCursor = settingsScroll;
        if (settingsCursor >= settingsScroll + CFG_SETTINGS_VIS) settingsCursor = settingsScroll + CFG_SETTINGS_VIS - 1;
    }
}

void ui_typed_char(uint32_t cp) {
    idleTimer = 0.0f;
    if (g_lastfm_login_active) return;
    if (plNameModalMode != 0) {
        if (cp == 8) { size_t l = strlen(plNameEditBuf); if (l > 0) plNameEditBuf[l - 1] = '\0'; }
        else if (cp == 13) submit_playlist_name();
        else if (cp == 27) plNameModalMode = 0;
        else if (cp >= 32 && cp <= 126 && !strchr("/\\:*?\"<>|", (int)cp)) {
            size_t l = strlen(plNameEditBuf);
            if (l + 1 < sizeof(plNameEditBuf) && l < 36) { plNameEditBuf[l] = (char)cp; plNameEditBuf[l + 1] = '\0'; }
        }
        return;
    }
    if (plPickerOpen) return;
    if (deviceRenameTarget >= -1) {
        if (cp == 8) { size_t l = strlen(deviceEditBuf); if (l > 0) deviceEditBuf[l - 1] = '\0'; }
        else if (cp == 13) submit_device_rename();
        else if (cp == 27) deviceRenameTarget = -2;
        else if (cp >= 32 && cp <= 126 && cp != '|') {
            size_t l = strlen(deviceEditBuf);
            if (l + 1 < sizeof(deviceEditBuf) && l < 24) { deviceEditBuf[l] = (char)cp; deviceEditBuf[l + 1] = '\0'; }
        }
        return;
    }
    if (popupView == 1 && searchTyping) {
        if (cp == 8) {
            size_t l = strlen(searchFilter);
            if (l > 0) { searchFilter[l - 1] = '\0'; filter_and_sort_filezz(); }
        } else if (cp == 13 || cp == 27) {
            searchTyping = false;
        } else if (cp >= 32 && cp <= 126) {
            size_t l = strlen(searchFilter);
            if (l + 1 < sizeof(searchFilter)) { searchFilter[l] = (char)cp; searchFilter[l + 1] = '\0'; filter_and_sort_filezz(); }
        }
        return;
    }

    char c = (cp < 128) ? (char)cp : 0;
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    if (popupView == 1 && (c == 'q' || c == 'e')) {
        beep_click_sfx();
        filesTabSlideX = (c == 'q') ? -220.0f : 220.0f;
        switch_filezz_tab((filesTab + ((c == 'q') ? 3 : 1)) % 4);
        return;
    }
    if (c == 'k')      { beep_click_sfx(); flip_play_pause(); }
    else if (c == 'j') { beep_click_sfx(); nudge_song_sec(-5.0f); }
    else if (c == 'l') { beep_click_sfx(); nudge_song_sec(5.0f); }
    else if (c == 'f') { beep_click_sfx(); popupOpen = true; popupView = (popupView == 1) ? 0 : 1; if (popupView == 1) update_lil_preview(); }
    else if (c == 's') { beep_click_sfx(); popupOpen = true; popupView = (popupView == 2) ? 0 : 2; }
    else if (c == 'x' || c == 'v') { beep_click_sfx(); lyricsEnabled = !lyricsEnabled; appStateDirty = true; }
    else if (c == 'r') {
        beep_click_sfx();
        if (lanControlRemote) { lanRemoteRepeat = !lanRemoteRepeat; yeet_lan_cmd("REPEAT"); }
        else { repeatEnabled = !repeatEnabled; appStateDirty = true; }
    } else if (c == 'h') {
        beep_click_sfx();
        if (lanControlRemote) { lanRemoteShuffle = !lanRemoteShuffle; yeet_lan_cmd("SHUFFLE"); }
        else toggle_shuffle_shii(!shuffleEnabled);
    }
}

void ui_pressed_key(int keyCode, bool shiftHeld) {
    idleTimer = 0.0f;
    if (g_lastfm_login_active) {
        if (keyCode == FR_KEY_ESC || keyCode == FR_KEY_BACKSPACE) { beep_click_sfx(); close_lastfm_qr_thing(); }
        else if (keyCode == FR_KEY_ENTER) { beep_click_sfx(); open_lastfm_in_browser(); }
        return;
    }
    if (keyCode == FR_KEY_ESC) {
        if (plNameModalMode != 0) plNameModalMode = 0;
        else if (plPickerOpen) plPickerOpen = false;
        else if (plAddSongMode) { plAddSongMode = false; switch_filezz_tab(1); }
        else if (deviceRenameTarget >= -1) deviceRenameTarget = -2;
        else if (searchTyping) searchTyping = false;
        else if (deviceMenuOpen) { if (devicePairTab) devicePairTab = false; else deviceMenuOpen = false; }
        else if (popupView != 0) popupView = 0;
        else popupOpen = false;
        return;
    }
    if (plNameModalMode != 0 || plPickerOpen || searchTyping || (deviceMenuOpen && deviceRenameTarget >= -1)) return;

    if (keyCode == FR_KEY_SPACE) { beep_click_sfx(); flip_play_pause(); return; }

    if (popupView == 0) {
        if (keyCode == FR_KEY_LEFT)       { beep_click_sfx(); if (shiftHeld) nudge_song_sec(-5.0f); else skip_prev_song(); }
        else if (keyCode == FR_KEY_RIGHT) { beep_click_sfx(); if (shiftHeld) nudge_song_sec(5.0f);  else skip_next_song(); }
        else if (keyCode == FR_KEY_UP)    nudge_volume(0.10f);
        else if (keyCode == FR_KEY_DOWN)  nudge_volume(-0.10f);
    } else if (popupView == 1) {
        int visRows = files_vis_rows();
        if (keyCode == FR_KEY_UP && fileCount > 0) {
            beep_click_sfx();
            if (selectedFile > 0) selectedFile--;
            if (selectedFile < scrollOffset) scrollOffset = selectedFile;
            update_lil_preview();
        } else if (keyCode == FR_KEY_DOWN && fileCount > 0) {
            beep_click_sfx();
            if (selectedFile + 1 < fileCount) selectedFile++;
            if (selectedFile >= scrollOffset + visRows) scrollOffset = selectedFile - visRows + 1;
            update_lil_preview();
        } else if (keyCode == FR_KEY_ENTER && fileCount > 0 && selectedFile >= 0 && selectedFile < fileCount) {
            beep_click_sfx();
            open_selected_filezz_item(selectedFile, "already on it lmao");
        } else if (keyCode == FR_KEY_BACKSPACE) {
            beep_click_sfx();
            if (searchFilter[0] != '\0') { searchFilter[0] = '\0'; filter_and_sort_filezz(); }
            else if (go_back_a_folder()) filesTabSlideX = -160.0f;
        } else if (keyCode == FR_KEY_TAB || keyCode == FR_KEY_RIGHT || keyCode == FR_KEY_LEFT) {
            beep_click_sfx();
            bool left = (keyCode == FR_KEY_LEFT);
            filesTabSlideX = left ? -220.0f : 220.0f;
            switch_filezz_tab((filesTab + (left ? 3 : 1)) % 4);
        }
    } else if (popupView == 2) {
        if (keyCode == FR_KEY_UP || keyCode == FR_KEY_DOWN) {
            beep_click_sfx();
            settingsCursor = (settingsCursor + ((keyCode == FR_KEY_UP) ? (CFG_SETTINGS_COUNT - 1) : 1)) % CFG_SETTINGS_COUNT;
            if (settingsCursor < settingsScroll) settingsScroll = settingsCursor;
            if (settingsCursor >= settingsScroll + CFG_SETTINGS_VIS) settingsScroll = settingsCursor - CFG_SETTINGS_VIS + 1;
        } else if (keyCode == FR_KEY_ENTER || keyCode == FR_KEY_LEFT || keyCode == FR_KEY_RIGHT) {
            poke_settings_row(settingsCursor);
        }
    }
}
