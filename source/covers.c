#include "app_state.h"

#define STB_IMAGE_IMPLEMENTATION
#include "../third_party/stb_image.h"

static bool pack_rgba_pic(const uint8_t* raw, int w, int h, FrImage* out) {
    if (!raw || w <= 0 || h <= 0 || !out) return false;
    uint32_t* np = (uint32_t*)malloc((size_t)w * (size_t)h * sizeof(uint32_t));
    if (!np) return false;
    for (int i = 0; i < w * h; i++) {
        np[i] = fr_pack_premul(raw[i * 4 + 0], raw[i * 4 + 1], raw[i * 4 + 2], raw[i * 4 + 3]);
    }
    fr_image_free(out);
    out->w = w;
    out->h = h;
    out->pixels = np;
    return true;
}

bool yoink_pic_file(const char* path, FrImage* out) {
    if (!path || !out) return false;
    int w = 0, h = 0, ch = 0;
    uint8_t* raw = stbi_load(path, &w, &h, &ch, 4);
    if (!raw) return false;
    bool ok = pack_rgba_pic(raw, w, h, out);
    stbi_image_free(raw);
    return ok;
}

bool yoink_pic_mem(const uint8_t* data, int len, FrImage* out) {
    if (!data || len <= 0 || !out) return false;
    int w = 0, h = 0, ch = 0;
    uint8_t* raw = stbi_load_from_memory(data, len, &w, &h, &ch, 4);
    if (!raw) return false;
    bool ok = pack_rgba_pic(raw, w, h, out);
    stbi_image_free(raw);
    return ok;
}

static inline uint8_t clamp_u8_f(float v) {
    if (v <= 0.0f) return 0;
    if (v >= 255.0f) return 255;
    return (uint8_t)v;
}

void bake_vinyl_placeholder(FrImage* out, int size, uint8_t r, uint8_t g, uint8_t b) {
    (void)r; (void)g; (void)b;
    if (!out || size <= 0) return;
    if (gAssets.placeholderAlbum.pixels && gAssets.placeholderAlbum.w > 0 && gAssets.placeholderAlbum.h > 0) {
        int sw = gAssets.placeholderAlbum.w, sh = gAssets.placeholderAlbum.h;
        uint32_t* np = (uint32_t*)malloc((size_t)size * (size_t)size * sizeof(uint32_t));
        if (!np) return;
        for (int y = 0; y < size; y++) {
            int sy = (y * sh) / size;
            if (sy >= sh) sy = sh - 1;
            for (int x = 0; x < size; x++) {
                int sx = (x * sw) / size;
                if (sx >= sw) sx = sw - 1;
                np[y * size + x] = gAssets.placeholderAlbum.pixels[sy * sw + sx];
            }
        }
        fr_image_free(out);
        out->w = size;
        out->h = size;
        out->pixels = np;
        return;
    }
    uint32_t* np = (uint32_t*)malloc((size_t)size * (size_t)size * sizeof(uint32_t));
    if (!np) return;
    uint32_t fill = fr_pack_premul(34, 36, 42, 255);
    for (int i = 0; i < size * size; i++) np[i] = fill;
    fr_image_free(out);
    out->w = size;
    out->h = size;
    out->pixels = np;
}

void blur_da_cover(FrImage* out, const FrImage* src, int dstW, int dstH) {
    if (!out || dstW <= 0 || dstH <= 0) return;
    uint32_t* np = (uint32_t*)malloc((size_t)dstW * (size_t)dstH * sizeof(uint32_t));
    if (!np) return;

    if (!src || !src->pixels || src->w <= 0 || src->h <= 0) {
        uint32_t fill = fr_pack_premul(52, 46, 56, 255);
        for (int i = 0; i < dstW * dstH; i++) np[i] = fill;
        fr_image_free(out);
        out->w = dstW; out->h = dstH; out->pixels = np;
        return;
    }

    const int bw = 96, bh = 72, rad = 4;
    size_t bsz = (size_t)(bw * bh);
    float* mem = (float*)malloc(bsz * 6 * sizeof(float));
    if (!mem) { free(np); return; }
    float *r = mem, *g = mem + bsz, *b = mem + bsz * 2;
    float *tr = mem + bsz * 3, *tg = mem + bsz * 4, *tb = mem + bsz * 5;

    for (int y = 0; y < bh; y++) {
        int sy = (y * src->h) / bh;
        if (sy >= src->h) sy = src->h - 1;
        for (int x = 0; x < bw; x++) {
            int sx = (x * src->w) / bw;
            if (sx >= src->w) sx = src->w - 1;
            uint32_t p = src->pixels[sy * src->w + sx];
            r[y * bw + x] = (float)((p >> 16) & 0xFF);
            g[y * bw + x] = (float)((p >> 8) & 0xFF);
            b[y * bw + x] = (float)(p & 0xFF);
        }
    }

    for (int pass = 0; pass < 2; pass++) {
        for (int y = 0; y < bh; y++) {
            for (int x = 0; x < bw; x++) {
                float sr = 0, sg = 0, sb = 0;
                int cnt = 0;
                for (int k = -rad; k <= rad; k++) {
                    int nx = (x + k < 0) ? 0 : ((x + k >= bw) ? (bw - 1) : (x + k));
                    sr += r[y * bw + nx]; sg += g[y * bw + nx]; sb += b[y * bw + nx];
                    cnt++;
                }
                tr[y * bw + x] = sr / (float)cnt;
                tg[y * bw + x] = sg / (float)cnt;
                tb[y * bw + x] = sb / (float)cnt;
            }
        }
        for (int y = 0; y < bh; y++) {
            for (int x = 0; x < bw; x++) {
                float sr = 0, sg = 0, sb = 0;
                int cnt = 0;
                for (int k = -rad; k <= rad; k++) {
                    int ny = (y + k < 0) ? 0 : ((y + k >= bh) ? (bh - 1) : (y + k));
                    sr += tr[ny * bw + x]; sg += tg[ny * bw + x]; sb += tb[ny * bw + x];
                    cnt++;
                }
                r[y * bw + x] = sr / (float)cnt;
                g[y * bw + x] = sg / (float)cnt;
                b[y * bw + x] = sb / (float)cnt;
            }
        }
    }

    for (int y = 0; y < dstH; y++) {
        float fy = ((float)y + 0.5f) * (float)(bh - 1) / (float)dstH;
        int y0 = (int)fy, y1 = (y0 + 1 < bh) ? (y0 + 1) : y0;
        float wy = fy - (float)y0;
        for (int x = 0; x < dstW; x++) {
            float fx = ((float)x + 0.5f) * (float)(bw - 1) / (float)dstW;
            int x0 = (int)fx, x1 = (x0 + 1 < bw) ? (x0 + 1) : x0;
            float wx = fx - (float)x0;

            float vr = ((r[y0 * bw + x0] * (1.0f - wx) + r[y0 * bw + x1] * wx) * (1.0f - wy) +
                        (r[y1 * bw + x0] * (1.0f - wx) + r[y1 * bw + x1] * wx) * wy) * 0.72f + 10.0f;
            float vg = ((g[y0 * bw + x0] * (1.0f - wx) + g[y0 * bw + x1] * wx) * (1.0f - wy) +
                        (g[y1 * bw + x0] * (1.0f - wx) + g[y1 * bw + x1] * wx) * wy) * 0.72f + 10.0f;
            float vb = ((b[y0 * bw + x0] * (1.0f - wx) + b[y0 * bw + x1] * wx) * (1.0f - wy) +
                        (b[y1 * bw + x0] * (1.0f - wx) + b[y1 * bw + x1] * wx) * wy) * 0.72f + 12.0f;

            np[y * dstW + x] = fr_pack_premul(clamp_u8_f(vr), clamp_u8_f(vg), clamp_u8_f(vb), 255);
        }
    }
    free(mem);
    fr_image_free(out);
    out->w = dstW;
    out->h = dstH;
    out->pixels = np;
}

static void calc_cover_avg_rgb(const FrImage* img, uint8_t* outR, uint8_t* outG, uint8_t* outB) {
    if (!img || !img->pixels || img->w <= 0 || img->h <= 0) return;
    uint64_t sr = 0, sg = 0, sb = 0, cnt = 0;
    int stepY = (img->h >= 64) ? 4 : 1;
    int stepX = (img->w >= 64) ? 4 : 1;
    for (int y = 0; y < img->h; y += stepY) {
        const uint32_t* row = img->pixels + y * img->w;
        for (int x = 0; x < img->w; x += stepX) {
            uint32_t p = row[x];
            sr += (p >> 16) & 0xFF;
            sg += (p >> 8) & 0xFF;
            sb += p & 0xFF;
            cnt++;
        }
    }
    if (cnt > 0) {
        if (outR) *outR = (uint8_t)(sr / cnt);
        if (outG) *outG = (uint8_t)(sg / cnt);
        if (outB) *outB = (uint8_t)(sb / cnt);
    }
}

static void load_asset_rel(const char* rel, FrImage* out) {
    char full[1408];
    snprintf(full, sizeof(full), "%s%cassets%c%s", appBaseDir, PATH_SEP, PATH_SEP, rel);
    yoink_pic_file(full, out);
}

bool load_all_the_stuff(void) {
    memset(&gAssets, 0, sizeof(gAssets));

    static const struct { const char* rel; size_t off; } singlePics[] = {
        { "gustina/gustinaIdle1.png",     offsetof(Assets, gustinaIdle[0]) },
        { "gustina/gustinaIdle2.png",     offsetof(Assets, gustinaIdle[1]) },
        { "gustina/gustinaNothing1.png",  offsetof(Assets, gustinaNothing[0]) },
        { "gustina/gustinaNothing2.png",  offsetof(Assets, gustinaNothing[1]) },
        { "gustina/gustinaBopLeft1.png",  offsetof(Assets, gustinaBopLeft[0]) },
        { "gustina/gustinaBopLeft2.png",  offsetof(Assets, gustinaBopLeft[1]) },
        { "gustina/gustinaBopLeft3.png",  offsetof(Assets, gustinaBopLeft[2]) },
        { "gustina/gustinaBopRight1.png", offsetof(Assets, gustinaBopRight[0]) },
        { "gustina/gustinaBopRight2.png", offsetof(Assets, gustinaBopRight[1]) },
        { "gustina/gustinaBopRight3.png", offsetof(Assets, gustinaBopRight[2]) },
        { "gustina/agustina3ds1.png",     offsetof(Assets, agustina3ds[0]) },
        { "gustina/agustina3ds2.png",     offsetof(Assets, agustina3ds[1]) },
        { "gustina/agustinaFalling.png",  offsetof(Assets, agustinaFalling) },
        { "gustina/agustinaGrab1.png",    offsetof(Assets, agustinaGrab[0]) },
        { "gustina/agustinaGrab2.png",    offsetof(Assets, agustinaGrab[1]) },
        { "ui/popupframe1.png",           offsetof(Assets, popupFrame[0]) },
        { "ui/popupframe2.png",           offsetof(Assets, popupFrame[1]) },
        { "ui/popuptail1.png",            offsetof(Assets, popupTail[0]) },
        { "ui/popuptail2.png",            offsetof(Assets, popupTail[1]) },
        { "ui/lilmenu1.png",              offsetof(Assets, lilMenu[0]) },
        { "ui/lilmenu2.png",              offsetof(Assets, lilMenu[1]) },
        { "ui/closePC.png",               offsetof(Assets, closeBtn[0]) },
        { "ui/closePCpressed.png",        offsetof(Assets, closeBtn[1]) },
        { "ui/filesPC.png",               offsetof(Assets, filesBtn[0]) },
        { "ui/filesPCpressed.png",        offsetof(Assets, filesBtn[1]) },
        { "ui/lyricsPC.png",              offsetof(Assets, lyricsBtn[0]) },
        { "ui/lyricsPCpressed.png",       offsetof(Assets, lyricsBtn[1]) },
        { "ui/settingsPC.png",            offsetof(Assets, settingsBtn[0]) },
        { "ui/settingsPCpressed.png",     offsetof(Assets, settingsBtn[1]) },
        { "ui/play.png",                  offsetof(Assets, playBtn[0]) },
        { "ui/playPressed.png",           offsetof(Assets, playBtn[1]) },
        { "ui/paused.png",                offsetof(Assets, pausedBtn[0]) },
        { "ui/pausedPressed.png",         offsetof(Assets, pausedBtn[1]) },
        { "ui/previous1.png",             offsetof(Assets, prevBtn[0]) },
        { "ui/previousPressed.png",       offsetof(Assets, prevBtn[1]) },
        { "ui/next.png",                  offsetof(Assets, nextBtn[0]) },
        { "ui/nextPressed.png",           offsetof(Assets, nextBtn[1]) },
        { "font/font1.png",               offsetof(Assets, font[0]) },
        { "font/font2.png",               offsetof(Assets, font[1]) },
        { "icons/bg.png",                 offsetof(Assets, bgTile) },
        { "icons/placeholderAlbum.png",   offsetof(Assets, placeholderAlbum) }
    };

    static const struct { const char* stem; size_t off; } iconPairs[] = {
        { "song",        offsetof(Assets, iconSong) },
        { "artist",      offsetof(Assets, iconArtist) },
        { "album",       offsetof(Assets, iconAlbum) },
        { "volume",      offsetof(Assets, iconVolume) },
        { "repeat",      offsetof(Assets, iconRepeat) },
        { "suffle",      offsetof(Assets, iconShuffle) },
        { "fav",         offsetof(Assets, iconFav) },
        { "notFav",      offsetof(Assets, iconNotFav) },
        { "folder",      offsetof(Assets, iconFolder) },
        { "cursor",      offsetof(Assets, iconCursor) },
        { "search",      offsetof(Assets, iconSearch) },
        { "nameup",      offsetof(Assets, iconNameUp) },
        { "namedown",    offsetof(Assets, iconNameDown) },
        { "bracketup",   offsetof(Assets, iconBracketUp) },
        { "bracketdown", offsetof(Assets, iconBracketDown) },
        { "star",        offsetof(Assets, iconStar) },
        { "3ds",         offsetof(Assets, icon3ds) },
        { "pc",          offsetof(Assets, iconPc) },
        { "wii",         offsetof(Assets, iconWii) },
        { "phone",       offsetof(Assets, iconPhone) },
        { "pair",        offsetof(Assets, iconPair) },
        { "lastfm",      offsetof(Assets, iconLastfm) },
        { "playlist",    offsetof(Assets, iconPlaylist) },
        { "rename",      offsetof(Assets, iconRename) },
        { "delete",      offsetof(Assets, iconDelete) },
        { "addSong",     offsetof(Assets, iconAddSong) },
        { "changePhoto",    offsetof(Assets, iconChangePhoto) },
        { "create",         offsetof(Assets, iconCreate) },
        { "lock",           offsetof(Assets, iconLock) },
        { "unlock",         offsetof(Assets, iconUnlock) },
        { "window",         offsetof(Assets, iconWindow) },
        { "notif",          offsetof(Assets, iconNotif) },
        { "favNotif",       offsetof(Assets, iconFavNotif) },
        { "Q",              offsetof(Assets, iconQ) },
        { "E",              offsetof(Assets, iconE) },
        { "left",           offsetof(Assets, iconLeft) },
        { "right",          offsetof(Assets, iconRight) },
        { "back",           offsetof(Assets, iconBack) },
        { "save",           offsetof(Assets, iconSave) },
        { "playlistAdding", offsetof(Assets, iconPlaylistAdding) },
        { "done",           offsetof(Assets, iconDone) },
        { "on",             offsetof(Assets, iconOn) },
        { "off",            offsetof(Assets, iconOff) },
        { "openfolder",     offsetof(Assets, iconOpenFolder) },
        { "spotlight",      offsetof(Assets, iconSpotlight) },
        { "afkmode",        offsetof(Assets, iconAfkMode) },
        { "bgm",            offsetof(Assets, iconBgm) },
        { "coverFrame",     offsetof(Assets, iconCoverFrame) },
        { "device",         offsetof(Assets, iconDevice) },
        { "check",          offsetof(Assets, iconCheck) },
        { "wavebar",        offsetof(Assets, iconWavebar) }
    };

    uint8_t* base = (uint8_t*)&gAssets;
    for (size_t i = 0; i < sizeof(singlePics) / sizeof(singlePics[0]); i++) {
        load_asset_rel(singlePics[i].rel, (FrImage*)(base + singlePics[i].off));
    }
    for (size_t i = 0; i < sizeof(iconPairs) / sizeof(iconPairs[0]); i++) {
        FrImage* pair = (FrImage*)(base + iconPairs[i].off);
        char rel[64];
        snprintf(rel, sizeof(rel), "icons%c%s1.png", PATH_SEP, iconPairs[i].stem);
        load_asset_rel(rel, &pair[0]);
        snprintf(rel, sizeof(rel), "icons%c%s2.png", PATH_SEP, iconPairs[i].stem);
        load_asset_rel(rel, &pair[1]);
    }

    bake_vinyl_placeholder(&currentCover, 192, 255, 60, 180);
    calc_cover_avg_rgb(&currentCover, &currentCoverAvgR, &currentCoverAvgG, &currentCoverAvgB);
    blur_da_cover(&currentCoverBlur, &currentCover, 256, 192);
    bake_vinyl_placeholder(&previewCover, 140, 255, 60, 180);
    return (gAssets.gustinaIdle[0].pixels != NULL);
}

void nuke_all_the_stuff(void) {
    FrImage* imgs = (FrImage*)&gAssets;
    size_t cnt = sizeof(Assets) / sizeof(FrImage);
    for (size_t i = 0; i < cnt; i++) fr_image_free(&imgs[i]);
    fr_image_free(&currentCover);
    fr_image_free(&currentCoverBlur);
    fr_image_free(&prevCover);
    fr_image_free(&nextCover);
    fr_image_free(&oldCover);
    fr_image_free(&previewCover);
    fr_image_free(&lanCoverImg);
    fr_image_free(&lanCoverBlurImg);
    hasLanCoverImg = false;
}

static uint32_t read_be32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint32_t read_syncsafe32(const uint8_t* p) {
    return ((uint32_t)(p[0] & 0x7F) << 21) | ((uint32_t)(p[1] & 0x7F) << 14) |
           ((uint32_t)(p[2] & 0x7F) << 7) | (uint32_t)(p[3] & 0x7F);
}

static bool yoink_id3_apic(FILE* f, FrImage* out) {
    uint8_t hdr[10];
    fseek(f, 0, SEEK_SET);
    if (fread(hdr, 1, 10, f) != 10 || memcmp(hdr, "ID3", 3) != 0) return false;

    int ver = hdr[3];
    uint32_t tagSize = read_syncsafe32(hdr + 6);
    if (tagSize > 16 * 1024 * 1024) tagSize = 16 * 1024 * 1024;

    uint32_t pos = 0;
    while (pos + 10 < tagSize) {
        uint8_t fhdr[10];
        if (fread(fhdr, 1, 10, f) != 10 || fhdr[0] == 0) break;
        uint32_t fsize = (ver >= 4) ? read_syncsafe32(fhdr + 4) : read_be32(fhdr + 4);
        pos += 10;
        if (fsize == 0 || pos + fsize > tagSize) break;

        if (memcmp(fhdr, "APIC", 4) == 0 && fsize < 8 * 1024 * 1024) {
            uint8_t* buf = (uint8_t*)malloc(fsize);
            if (!buf) return false;
            if (fread(buf, 1, fsize, f) != fsize) { free(buf); return false; }
            uint8_t enc = buf[0];
            uint32_t p = 1;
            while (p < fsize && buf[p] != 0) p++;
            p++;
            if (p < fsize) p++;
            if (enc == 1 || enc == 2) {
                while (p + 1 < fsize && !(buf[p] == 0 && buf[p + 1] == 0)) p += 2;
                p += 2;
            } else {
                while (p < fsize && buf[p] != 0) p++;
                p++;
            }
            bool ok = (p < fsize) ? yoink_pic_mem(buf + p, (int)(fsize - p), out) : false;
            free(buf);
            return ok;
        }
        fseek(f, (long)fsize, SEEK_CUR);
        pos += fsize;
    }
    return false;
}

static bool yoink_flac_pic(FILE* f, FrImage* out) {
    uint8_t sig[4];
    fseek(f, 0, SEEK_SET);
    if (fread(sig, 1, 4, f) != 4 || memcmp(sig, "fLaC", 4) != 0) return false;

    for (int iter = 0; iter < 32; iter++) {
        uint8_t bh[4];
        if (fread(bh, 1, 4, f) != 4) break;
        bool isLast = (bh[0] & 0x80) != 0;
        int type = bh[0] & 0x7F;
        uint32_t len = ((uint32_t)bh[1] << 16) | ((uint32_t)bh[2] << 8) | (uint32_t)bh[3];
        if (type == 6 && len > 32 && len < 8 * 1024 * 1024) {
            uint8_t* buf = (uint8_t*)malloc(len);
            if (!buf) return false;
            if (fread(buf, 1, len, f) != len) { free(buf); return false; }
            uint32_t p = 4;
            if (p + 4 <= len) p += 4 + read_be32(buf + p);
            if (p + 4 <= len) p += 4 + read_be32(buf + p) + 16;
            bool ok = false;
            if (p + 4 <= len) {
                uint32_t dataLen = read_be32(buf + p);
                p += 4;
                if (p + dataLen <= len) ok = yoink_pic_mem(buf + p, (int)dataLen, out);
            }
            free(buf);
            if (ok) return true;
        } else {
            fseek(f, (long)len, SEEK_CUR);
        }
        if (isLast) break;
    }
    return false;
}

bool grab_song_cover(const char* filePath, FrImage* out, uint8_t accentR, uint8_t accentG, uint8_t accentB) {
    if (!filePath || !out) return false;

    FILE* f = fopen(filePath, "rb");
    if (f) {
        bool ok = false;
        if (has_extension(filePath, ".mp3")) ok = yoink_id3_apic(f, out);
        else if (has_extension(filePath, ".flac")) ok = yoink_flac_pic(f, out);
        fclose(f);
        if (ok) return true;
    }

    char dirBuf[1024];
    copy_str_safe(dirBuf, sizeof(dirBuf), filePath);
    char* slash = (char*)find_last_slash(dirBuf);
    if (slash) {
        *slash = '\0';
        static const char* const names[] = { "cover.jpg", "cover.png", "folder.jpg", "folder.png", "front.jpg", "front.png" };
        for (int i = 0; i < 6; i++) {
            char cand[1152];
            glue_dir_path(cand, sizeof(cand), dirBuf, names[i]);
            if (yoink_pic_file(cand, out)) return true;
        }
    }

    bake_vinyl_placeholder(out, 192, accentR, accentG, accentB);
    return false;
}

void refresh_the_3_covers(TransitionDir dir) {
    if (dir != TRANS_NONE && currentCover.pixels) {
        fr_image_clone(&oldCover, &currentCover);
        hasOldCover = (oldCover.pixels != NULL);
        coverTransDir = dir;
        coverTransProgress = 0.0f;
    } else {
        coverTransDir = TRANS_NONE;
        coverTransProgress = 1.0f;
    }

    if (currentTrackPath[0] != '\0') {
        grab_song_cover(currentTrackPath, &currentCover, 255, 60, 180);
        calc_cover_avg_rgb(&currentCover, &currentCoverAvgR, &currentCoverAvgG, &currentCoverAvgB);
        blur_da_cover(&currentCoverBlur, &currentCover, 256, 192);
        coverRevision++;
    }

    hasPrevCover = false;
    hasNextCover = false;
    if (playCount > 1 && playingFileIdx >= 0 && playingFileIdx < playCount) {
        int pIdx = next_song_idx(playingFileIdx, -1);
        int nIdx = next_song_idx(playingFileIdx, 1);
        if (pIdx >= 0 && pIdx != playingFileIdx) {
            grab_song_cover(playList[pIdx].fullPath, &prevCover, 255, 120, 0);
            hasPrevCover = (prevCover.pixels != NULL);
        }
        if (nIdx >= 0 && nIdx != playingFileIdx) {
            grab_song_cover(playList[nIdx].fullPath, &nextCover, 0, 220, 255);
            hasNextCover = (nextCover.pixels != NULL);
        }
    }
}

void crunch_cover_for_lan(uint16_t* outPixels) {
    if (!outPixels) return;
    if (!currentCover.pixels || currentCover.w <= 0 || currentCover.h <= 0) {
        memset(outPixels, 0, 64 * 64 * sizeof(uint16_t));
        return;
    }
    for (int y = 0; y < 64; y++) {
        int sy = (y * currentCover.h) / 64;
        for (int x = 0; x < 64; x++) {
            int sx = (x * currentCover.w) / 64;
            uint32_t p = currentCover.pixels[sy * currentCover.w + sx];
            uint16_t r = (uint16_t)((p >> 19) & 0x1F);
            uint16_t g = (uint16_t)((p >> 10) & 0x3F);
            uint16_t b = (uint16_t)((p >> 3) & 0x1F);
            outPixels[y * 64 + x] = (uint16_t)((r << 11) | (g << 5) | b);
        }
    }
}

bool crunch_song_cover_for_lan(const char* filePath, uint16_t* outPixels) {
    if (!outPixels || !filePath || filePath[0] == '\0') return false;
    if (currentTrackPath[0] != '\0' && strcasecmp(filePath, currentTrackPath) == 0 &&
        currentCover.pixels && currentCover.w > 0 && currentCover.h > 0) {
        crunch_cover_for_lan(outPixels);
        return true;
    }
    FrImage tmp = { 0, 0, NULL };
    if (!grab_song_cover(filePath, &tmp, 120, 120, 120) || !tmp.pixels || tmp.w <= 0 || tmp.h <= 0) {
        fr_image_free(&tmp);
        return false;
    }
    for (int y = 0; y < 64; y++) {
        int sy = (y * tmp.h) / 64;
        for (int x = 0; x < 64; x++) {
            int sx = (x * tmp.w) / 64;
            uint32_t p = tmp.pixels[sy * tmp.w + sx];
            uint16_t r = (uint16_t)((p >> 19) & 0x1F);
            uint16_t g = (uint16_t)((p >> 10) & 0x3F);
            uint16_t b = (uint16_t)((p >> 3) & 0x1F);
            outPixels[y * 64 + x] = (uint16_t)((r << 11) | (g << 5) | b);
        }
    }
    fr_image_free(&tmp);
    return true;
}
