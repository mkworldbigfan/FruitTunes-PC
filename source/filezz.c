//you have seen a bkc before...

#include "app_state.h"
#include <ctype.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <windows.h> //I DONT CAREEEEE
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
#else
#include <dirent.h>
#include <strings.h>
#endif

static char* favPaths[MAX_FAVS];
static int favCount = 0;
static char recentPaths[MAX_RECENT_SONGS][1024];
static int recentCount = 0;
static char savedResumeSong[256] = "";
static char savedResumeDir[1024] = "";

static bool is_audio_file(const char* name) {
    return has_extension(name, ".mp3") || has_extension(name, ".wav") ||
           has_extension(name, ".flac") || has_extension(name, ".ogg");
}

static bool is_playlist_file(const char* name) {
    return has_extension(name, ".m3u") || has_extension(name, ".m3u8");
}

void glue_dir_path(char* out, size_t outSz, const char* dir, const char* name) {
    if (!out || outSz == 0) return;
    if (!name) { out[0] = '\0'; return; }
    if (name[0] == '/' || (isalpha((unsigned char)name[0]) && name[1] == ':') || !dir || dir[0] == '\0') {
        copy_str_safe(out, outSz, name);
        return;
    }
    size_t dl = strlen(dir);
    bool hasSlash = (dl > 0 && (dir[dl - 1] == '/' || dir[dl - 1] == '\\'));
    copy_str_safe(out, outSz, dir);
    size_t pos = strlen(out);
    if (!hasSlash && pos + 1 < outSz) out[pos++] = PATH_SEP;
    if (pos < outSz) copy_str_safe(out + pos, outSz - pos, name);
}

const char* just_the_filename(const char* name) {
    if (!name) return "";
    const char* s = find_last_slash(name);
    return s ? (s + 1) : name;
}

typedef bool (*DirWalkCb)(const char* name, bool isDir, void* ud);

static void walk_dir_entries(const char* dir, DirWalkCb cb, void* ud) {
    if (!dir || dir[0] == '\0' || !cb) return;
#ifdef _WIN32
    char pattern[1152];
    glue_dir_path(pattern, sizeof(pattern), dir, "*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
            bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (!cb(fd.cFileName, isDir, ud)) break;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
#else
    DIR* d = opendir(dir);
    if (d) {
        struct dirent* ent;
        while ((ent = readdir(d)) != NULL) {
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
            char fp[1152];
            glue_dir_path(fp, sizeof(fp), dir, ent->d_name);
            struct stat st;
            if (stat(fp, &st) != 0) continue;
            if (!cb(ent->d_name, S_ISDIR(st.st_mode), ud)) break;
        }
        closedir(d);
    }
#endif
}

static void decode_id3_text(const uint8_t* data, uint32_t len, char* out, size_t outSz) {
    if (!data || len == 0 || !out || outSz == 0) return;
    uint8_t enc = data[0];
    char tmp[512];
    size_t d = 0;
    if (enc == 0 || enc == 3) {
        for (uint32_t i = 1; i < len && d + 1 < sizeof(tmp); i++) {
            if (data[i] == 0) break;
            tmp[d++] = (char)data[i];
        }
    } else if (enc == 1 || enc == 2) {
        uint32_t p = 1;
        bool be = (enc == 2);
        if (enc == 1 && len >= 3) {
            if (data[1] == 0xFE && data[2] == 0xFF) { be = true; p = 3; }
            else if (data[1] == 0xFF && data[2] == 0xFE) { be = false; p = 3; }
        }
        for (; p + 1 < len && d + 1 < sizeof(tmp); p += 2) {
            uint16_t ch = be ? (((uint16_t)data[p] << 8) | data[p + 1]) : (((uint16_t)data[p + 1] << 8) | data[p]);
            if (ch == 0) break;
            if (ch < 0x80) {
                tmp[d++] = (char)ch;
            } else if (ch < 0x800 && d + 2 < sizeof(tmp)) {
                tmp[d++] = (char)(0xC0 | (ch >> 6));
                tmp[d++] = (char)(0x80 | (ch & 0x3F));
            }
        }
    }
    tmp[d] = '\0';
    nuke_weird_utf8_chars(tmp, out, outSz);
}

static void read_mp3_tags(FILE* f, char* title, size_t tSz, char* artist, size_t aSz, char* album, size_t alSz) {
    uint8_t hdr[10];
    fseek(f, 0, SEEK_SET);
    if (fread(hdr, 1, 10, f) != 10 || memcmp(hdr, "ID3", 3) != 0) return;
    int ver = hdr[3];
    uint32_t tagSize = ((uint32_t)(hdr[6] & 0x7F) << 21) | ((uint32_t)(hdr[7] & 0x7F) << 14) |
                       ((uint32_t)(hdr[8] & 0x7F) << 7) | (uint32_t)(hdr[9] & 0x7F);
    if (tagSize > 4 * 1024 * 1024) tagSize = 4 * 1024 * 1024;
    uint32_t pos = 0;
    while (pos + 10 < tagSize) {
        uint8_t fh[10];
        if (fread(fh, 1, 10, f) != 10 || fh[0] == 0) break;
        uint32_t fsz = (ver >= 4)
            ? (((uint32_t)(fh[4] & 0x7F) << 21) | ((uint32_t)(fh[5] & 0x7F) << 14) |
               ((uint32_t)(fh[6] & 0x7F) << 7) | (uint32_t)(fh[7] & 0x7F))
            : (((uint32_t)fh[4] << 24) | ((uint32_t)fh[5] << 16) |
               ((uint32_t)fh[6] << 8) | (uint32_t)fh[7]);
        pos += 10;
        if (fsz == 0 || pos + fsz > tagSize) break;
        bool want = (memcmp(fh, "TIT2", 4) == 0 || memcmp(fh, "TPE1", 4) == 0 || memcmp(fh, "TALB", 4) == 0);
        if (want && fsz < 4096) {
            uint8_t* buf = (uint8_t*)malloc(fsz);
            if (buf) {
                if (fread(buf, 1, fsz, f) == fsz) {
                    if (memcmp(fh, "TIT2", 4) == 0) decode_id3_text(buf, fsz, title, tSz);
                    else if (memcmp(fh, "TPE1", 4) == 0) decode_id3_text(buf, fsz, artist, aSz);
                    else if (memcmp(fh, "TALB", 4) == 0) decode_id3_text(buf, fsz, album, alSz);
                }
                free(buf);
            }
        } else {
            fseek(f, (long)fsz, SEEK_CUR);
        }
        pos += fsz;
    }
}

static uint32_t read_le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void read_flac_tags(FILE* f, char* title, size_t tSz, char* artist, size_t aSz, char* album, size_t alSz) {
    uint8_t sig[4];
    fseek(f, 0, SEEK_SET);
    if (fread(sig, 1, 4, f) != 4 || memcmp(sig, "fLaC", 4) != 0) return;
    for (int it = 0; it < 24; it++) {
        uint8_t bh[4];
        if (fread(bh, 1, 4, f) != 4) break;
        bool last = (bh[0] & 0x80) != 0;
        int type = bh[0] & 0x7F;
        uint32_t len = ((uint32_t)bh[1] << 16) | ((uint32_t)bh[2] << 8) | bh[3];
        if (type == 4 && len > 8 && len < 262144) {
            uint8_t* buf = (uint8_t*)malloc(len);
            if (buf && fread(buf, 1, len, f) == len) {
                uint32_t p = 0;
                if (p + 4 <= len) p += 4 + read_le32(buf + p);
                if (p + 4 <= len) {
                    uint32_t cnt = read_le32(buf + p);
                    p += 4;
                    for (uint32_t k = 0; k < cnt && p + 4 <= len; k++) {
                        uint32_t clen = read_le32(buf + p);
                        p += 4;
                        if (p + clen > len) break;
                        char kv[512];
                        uint32_t cp = (clen < sizeof(kv) - 1) ? clen : (sizeof(kv) - 1);
                        memcpy(kv, buf + p, cp);
                        kv[cp] = '\0';
                        if (strncasecmp(kv, "TITLE=", 6) == 0) nuke_weird_utf8_chars(kv + 6, title, tSz);
                        else if (strncasecmp(kv, "ARTIST=", 7) == 0) nuke_weird_utf8_chars(kv + 7, artist, aSz);
                        else if (strncasecmp(kv, "ALBUM=", 6) == 0) nuke_weird_utf8_chars(kv + 6, album, alSz);
                        p += clen;
                    }
                }
            }
            free(buf);
            break;
        }
        fseek(f, (long)len, SEEK_CUR);
        if (last) break;
    }
}

void yoink_song_tags(const char* filePath, const char* fileName,
                     char* outTitle, size_t titleSz,
                     char* outArtist, size_t artistSz,
                     char* outAlbum, size_t albumSz) {
    if (outTitle && titleSz) outTitle[0] = '\0';
    if (outArtist && artistSz) outArtist[0] = '\0';
    if (outAlbum && albumSz) outAlbum[0] = '\0';

    FILE* f = fopen(filePath, "rb");
    if (f) {
        if (has_extension(filePath, ".mp3")) read_mp3_tags(f, outTitle, titleSz, outArtist, artistSz, outAlbum, albumSz);
        else if (has_extension(filePath, ".flac")) read_flac_tags(f, outTitle, titleSz, outArtist, artistSz, outAlbum, albumSz);
        fclose(f);
    }

    if (outTitle && outTitle[0] == '\0') chop_file_ext(fileName, outTitle, titleSz);
    if (outArtist && outArtist[0] == '\0') copy_str_safe(outArtist, artistSz, "who is this");
    if (outAlbum && outAlbum[0] == '\0') copy_str_safe(outAlbum, albumSz, "who is that album");
}

static void load_favs_file(void) {
    for (int i = 0; i < favCount; i++) { free(favPaths[i]); favPaths[i] = NULL; }
    favCount = 0;
    char p[1152];
    glue_dir_path(p, sizeof(p), appDataDir, "favs.m3u8");
    FILE* f = fopen(p, "r");
    if (!f) return;
    char line[1024];
    while (fgets(line, sizeof(line), f) && favCount < MAX_FAVS) {
        char* nl = strpbrk(line, "\r\n");
        if (nl) *nl = '\0';
        if (line[0] == '\0' || line[0] == '#') continue;
        favPaths[favCount++] = strdup(line);
    }
    fclose(f);
}

static void save_favs_file(void) {
    char p[1152];
    glue_dir_path(p, sizeof(p), appDataDir, "favs.m3u8");
    FILE* f = fopen(p, "w");
    if (!f) return;
    fprintf(f, "#EXTM3U\n");
    for (int i = 0; i < favCount; i++) fprintf(f, "%s\n", favPaths[i]);
    fclose(f);
}

static void load_recent_file(void) {
    recentCount = 0;
    char p[1152];
    glue_dir_path(p, sizeof(p), appDataDir, "recent.txt");
    FILE* f = fopen(p, "r");
    if (!f) return;
    char line[1024];
    while (fgets(line, sizeof(line), f) && recentCount < MAX_RECENT_SONGS) {
        char* nl = strpbrk(line, "\r\n");
        if (nl) *nl = '\0';
        if (line[0] == '\0') continue;
        copy_str_safe(recentPaths[recentCount++], sizeof(recentPaths[0]), line);
    }
    fclose(f);
}

static void save_recent_file(void) {
    char p[1152];
    glue_dir_path(p, sizeof(p), appDataDir, "recent.txt");
    FILE* f = fopen(p, "w");
    if (!f) return;
    for (int i = 0; i < recentCount; i++) fprintf(f, "%s\n", recentPaths[i]);
    fclose(f);
}

bool is_song_a_fav(const char* fullPath) {
    if (!fullPath) return false;
    for (int i = 0; i < favCount; i++) {
        if (strcasecmp(favPaths[i], fullPath) == 0) return true;
    }
    return false;
}

bool flip_song_fav(const char* fullPath) {
    if (!fullPath || fullPath[0] == '\0') return false;
    for (int i = 0; i < favCount; i++) {
        if (strcasecmp(favPaths[i], fullPath) == 0) {
            free(favPaths[i]);
            for (int k = i; k + 1 < favCount; k++) favPaths[k] = favPaths[k + 1];
            favCount--;
            save_favs_file();
            return false;
        }
    }
    if (favCount < MAX_FAVS) {
        favPaths[favCount++] = strdup(fullPath);
        save_favs_file();
        return true;
    }
    return false;
}

void remember_recent_song(const char* fullPath) {
    if (!fullPath || fullPath[0] == '\0') return;
    int found = -1;
    for (int i = 0; i < recentCount; i++) {
        if (strcasecmp(recentPaths[i], fullPath) == 0) { found = i; break; }
    }
    int shiftFrom = (found >= 0) ? found : ((recentCount < MAX_RECENT_SONGS) ? recentCount : (MAX_RECENT_SONGS - 1));
    for (int i = shiftFrom; i > 0; i--) memcpy(recentPaths[i], recentPaths[i - 1], sizeof(recentPaths[0]));
    copy_str_safe(recentPaths[0], sizeof(recentPaths[0]), fullPath);
    if (found < 0 && recentCount < MAX_RECENT_SONGS) recentCount++;
    save_recent_file();
}

void save_ur_stuff(void) {
    char p[1152];
    glue_dir_path(p, sizeof(p), appDataDir, "state.cfg");
    FILE* f = fopen(p, "w");
    if (!f) return;

    char dirBuf[1024];
    copy_str_safe(dirBuf, sizeof(dirBuf), currentDir);
    const char* songName = "";
    float savePos = 0.0f;
    if (playingFileIdx >= 0 && playingFileIdx < playCount && !playList[playingFileIdx].is_dir) {
        songName = playList[playingFileIdx].name;
        savePos = (songTime > 0.0f) ? songTime : 0.0f;
        if (playList[playingFileIdx].fullPath[0] != '\0') {
            copy_str_safe(dirBuf, sizeof(dirBuf), playList[playingFileIdx].fullPath);
            char* sl = (char*)find_last_slash(dirBuf);
            if (sl && sl > dirBuf) *sl = '\0';
        }
    } else if (selectedFile >= 0 && selectedFile < fileCount && !fileList[selectedFile].is_dir && !fileList[selectedFile].is_playlist) {
        songName = fileList[selectedFile].name;
    }

    fprintf(f, "musicRoot=%s\ndir=%s\nsong=%s\npos=%.2f\nvolume=%.3f\n"
               "repeat=%d\nshuffle=%d\nsort=%d\ntab=%d\nlyrics=%d\n"
               "lightEvent=%d\nsfx=%d\nafkMode=%d\npauseBgm=%d\ntouchStars=%d\nalwaysOnTop=%d\ndiscordRpc=%d\nagustinaX=%.1f\nagustinaSize=%d\n",
            musicRootDir, dirBuf, songName, savePos, volumeGain,
            repeatEnabled ? 1 : 0, shuffleEnabled ? 1 : 0, fileSortMode, filesTab,
            lyricsEnabled ? 1 : 0, lightEventEnabled ? 1 : 0, uiSfxEnabled ? 1 : 0,
            afkModeEnabled ? 1 : 0, pauseBgmEnabled ? 1 : 0, touchStarsEnabled ? 1 : 0,
            alwaysOnTop ? 1 : 0, discordRpcEnabled ? 1 : 0, agustinaX, agustinaSizePreset);
    fclose(f);
    appStateDirty = false;
}

void load_ur_stuff(void) {
    savedResumePos = 0.0f;
    savedResumeSong[0] = '\0';
    savedResumeDir[0] = '\0';
    char p[1152];
    glue_dir_path(p, sizeof(p), appDataDir, "state.cfg");
    FILE* f = fopen(p, "r");
    if (!f) return;
    char line[1280];
    while (fgets(line, sizeof(line), f)) {
        char* nl = strpbrk(line, "\r\n");
        if (nl) *nl = '\0';
        if (strncmp(line, "musicRoot=", 10) == 0 && line[10] != '\0') {
            copy_str_safe(musicRootDir, sizeof(musicRootDir), line + 10);
        } else if (strncmp(line, "dir=", 4) == 0 && line[4] != '\0') {
            copy_str_safe(savedResumeDir, sizeof(savedResumeDir), line + 4);
        } else if (strncmp(line, "song=", 5) == 0 && line[5] != '\0') {
            copy_str_safe(savedResumeSong, sizeof(savedResumeSong), line + 5);
        } else if (strncmp(line, "pos=", 4) == 0) {
            float pos = (float)atof(line + 4);
            if (pos >= 0.0f) savedResumePos = pos;
        } else if (strncmp(line, "volume=", 7) == 0) {
            volumeGain = (float)atof(line + 7);
            if (volumeGain < 0.0f) volumeGain = 0.0f;
            if (volumeGain > 1.0f) volumeGain = 1.0f;
        } else if (strncmp(line, "repeat=", 7) == 0) {
            repeatEnabled = (atoi(line + 7) != 0);
        } else if (strncmp(line, "shuffle=", 8) == 0) {
            shuffleEnabled = (atoi(line + 8) != 0);
            if (shuffleEnabled) fileSortMode = 4;
        } else if (strncmp(line, "sort=", 5) == 0) {
            int sm = atoi(line + 5);
            if (sm >= 0 && sm <= 4) fileSortMode = sm;
        } else if (strncmp(line, "tab=", 4) == 0) {
            int tb = atoi(line + 4);
            if (tb >= 0 && tb <= 3) filesTab = tb;
        } else if (strncmp(line, "lyrics=", 7) == 0) {
            lyricsEnabled = (atoi(line + 7) != 0);
        } else if (strncmp(line, "lightEvent=", 11) == 0) {
            lightEventEnabled = (atoi(line + 11) != 0);
        } else if (strncmp(line, "sfx=", 4) == 0) {
            uiSfxEnabled = (atoi(line + 4) != 0);
        } else if (strncmp(line, "afkMode=", 8) == 0) {
            afkModeEnabled = (atoi(line + 8) != 0);
        } else if (strncmp(line, "pauseBgm=", 9) == 0) {
            pauseBgmEnabled = (atoi(line + 9) != 0);
        } else if (strncmp(line, "touchStars=", 11) == 0) {
            touchStarsEnabled = (atoi(line + 11) != 0);
        } else if (strncmp(line, "alwaysOnTop=", 12) == 0) {
            alwaysOnTop = (atoi(line + 12) != 0);
        } else if (strncmp(line, "discordRpc=", 11) == 0) {
            discordRpcEnabled = (atoi(line + 11) != 0);
        } else if (strncmp(line, "agustinaX=", 10) == 0) {
            agustinaX = (float)atof(line + 10);
        } else if (strncmp(line, "agustinaSize=", 13) == 0) {
            int size = atoi(line + 13);
            if (size >= 0 && size <= 2) agustinaSizePreset = size;
        }
    }
    fclose(f);
}

static bool ci_contains(const char* hay, const char* needle) {
    if (!needle || needle[0] == '\0') return true;
    if (!hay) return false;
    size_t nl = strlen(needle);
    for (const char* p = hay; *p; p++) {
        if (strncasecmp(p, needle, nl) == 0) return true;
    }
    return false;
}

static uint32_t sortSalt = 0x51A7F321;

static uint32_t fnv1a_str(const char* s) {
    uint32_t h = 2166136261u ^ sortSalt;
    while (*s) {
        h ^= (uint8_t)tolower((unsigned char)*s++);
        h *= 16777619u;
    }
    return h;
}

static int cmp_entries(const void* va, const void* vb) {
    const FileEntry* a = (const FileEntry*)va;
    const FileEntry* b = (const FileEntry*)vb;
    if (strcmp(a->name, "..") == 0) return -1;
    if (strcmp(b->name, "..") == 0) return 1;
    if (a->is_dir != b->is_dir) return a->is_dir ? -1 : 1;
    if (a->is_playlist != b->is_playlist) return a->is_playlist ? -1 : 1;

    if (fileSortMode == 0) return strcasecmp(a->name, b->name);
    if (fileSortMode == 1) return strcasecmp(b->name, a->name);
    if (fileSortMode == 2) {
        int c = strcasecmp(a->artist[0] ? a->artist : a->name, b->artist[0] ? b->artist : b->name);
        return (c != 0) ? c : strcasecmp(a->name, b->name);
    }
    if (fileSortMode == 3) {
        int c = strcasecmp(a->album[0] ? a->album : a->name, b->album[0] ? b->album : b->name);
        return (c != 0) ? c : strcasecmp(a->name, b->name);
    }
    uint32_t ha = fnv1a_str(a->fullPath);
    uint32_t hb = fnv1a_str(b->fullPath);
    return (ha < hb) ? -1 : ((ha > hb) ? 1 : 0);
}

static void sync_queue_from_visible(void) {
    playCount = 0;
    playingFileIdx = -1;
    for (int i = 0; i < fileCount && playCount < MAX_FILES; i++) {
        if (!fileList[i].is_dir && !fileList[i].is_playlist) {
            playList[playCount] = fileList[i];
            if (currentTrackPath[0] != '\0' && strcasecmp(playList[playCount].fullPath, currentTrackPath) == 0) {
                playingFileIdx = playCount;
            }
            playCount++;
        }
    }
}

void filter_and_sort_filezz(void) {
    fileCount = 0;
    for (int i = 0; i < allFileCount && fileCount < MAX_FILES; i++) {
        if (allFileList[i].is_dir && strcmp(allFileList[i].name, "..") == 0) {
            fileList[fileCount++] = allFileList[i];
            continue;
        }
        if (searchFilter[0] == '\0' || ci_contains(allFileList[i].name, searchFilter) ||
            ci_contains(allFileList[i].title, searchFilter) || ci_contains(allFileList[i].artist, searchFilter)) {
            fileList[fileCount++] = allFileList[i];
        }
    }

    if ((fileSortMode == 2 || fileSortMode == 3) && fileCount <= 600) {
        for (int i = 0; i < fileCount; i++) {
            if (!fileList[i].is_dir && !fileList[i].is_playlist && !fileList[i].meta_loaded) {
                yoink_song_tags(fileList[i].fullPath, fileList[i].name,
                                fileList[i].title, sizeof(fileList[i].title),
                                fileList[i].artist, sizeof(fileList[i].artist),
                                fileList[i].album, sizeof(fileList[i].album));
                fileList[i].meta_loaded = true;
            }
        }
    }

    if (fileCount > 1 && filesTab != 3) qsort(fileList, (size_t)fileCount, sizeof(FileEntry), cmp_entries);
    if (selectedFile >= fileCount) selectedFile = (fileCount > 0) ? (fileCount - 1) : 0;
    if (selectedFile < 0) selectedFile = 0;
    if (scrollOffset > selectedFile) scrollOffset = selectedFile;
    previewIdx = -1;
    update_lil_preview();
}

static bool cb_load_dir_entry(const char* name, bool isDir, void* ud) {
    const char* dir = (const char*)ud;
    if (allFileCount >= MAX_FILES) return false;
    bool isPl = !isDir && is_playlist_file(name);
    bool isAud = !isDir && is_audio_file(name);
    if (!isDir && !isPl && !isAud) return true;

    FileEntry* e = &allFileList[allFileCount++];
    memset(e, 0, sizeof(*e));
    copy_str_safe(e->name, sizeof(e->name), name);
    glue_dir_path(e->fullPath, sizeof(e->fullPath), dir, name);
    e->is_dir = isDir;
    e->is_playlist = isPl;
    return true;
}

void open_da_folder(const char* path) {
    allFileCount = 0;
    inPlaylistView = false;
    activePlaylistPath[0] = '\0';
    copy_str_safe(currentDir, sizeof(currentDir), path);

    if (strcasecmp(currentDir, musicRootDir) != 0) {
        FileEntry* up = &allFileList[allFileCount++];
        memset(up, 0, sizeof(*up));
        copy_str_safe(up->name, sizeof(up->name), "..");
        up->is_dir = true;
    }

    walk_dir_entries(currentDir, cb_load_dir_entry, currentDir);

    selectedFile = 0;
    scrollOffset = 0;
    filter_and_sort_filezz();
    appStateDirty = true;
}

static void resolve_pl_line_abs(const char* m3uPath, const char* line, char* out, size_t outSz) {
    char baseDir[1024];
    copy_str_safe(baseDir, sizeof(baseDir), m3uPath);
    char* sl = (char*)find_last_slash(baseDir);
    if (sl) *sl = '\0';
    glue_dir_path(out, outSz, baseDir, line);
}

static void inspect_playlist_file(const char* m3uPath, char* outImg, size_t imgSz, int* outCount) {
    if (outImg && imgSz > 0) outImg[0] = '\0';
    if (outCount) *outCount = 0;
    FILE* pf = fopen(m3uPath, "r");
    if (!pf) return;
    char line[1024];
    while (fgets(line, sizeof(line), pf)) {
        char* nl = strpbrk(line, "\r\n");
        if (nl) *nl = '\0';
        if (strncmp(line, "#EXTIMG:", 8) == 0 && line[8] != '\0') {
            if (outImg && imgSz > 0) copy_str_safe(outImg, imgSz, line + 8);
        } else if (line[0] != '\0' && line[0] != '#') {
            if (outCount) (*outCount)++;
        }
    }
    fclose(pf);
}

void open_da_playlist(const char* m3uPath) {
    allFileCount = 0;
    inPlaylistView = true;
    copy_str_safe(activePlaylistPath, sizeof(activePlaylistPath), m3uPath);

    FILE* f = fopen(m3uPath, "r");
    if (f) {
        char line[1024];
        while (fgets(line, sizeof(line), f) && allFileCount < MAX_FILES) {
            char* nl = strpbrk(line, "\r\n");
            if (nl) *nl = '\0';
            if (line[0] == '\0' || line[0] == '#') continue;
            FileEntry* e = &allFileList[allFileCount++];
            memset(e, 0, sizeof(*e));
            resolve_pl_line_abs(m3uPath, line, e->fullPath, sizeof(e->fullPath));
            copy_str_safe(e->name, sizeof(e->name), just_the_filename(e->fullPath));
        }
        fclose(f);
    }
    selectedFile = 0;
    scrollOffset = 0;
    filter_and_sort_filezz();
    appStateDirty = true;
}

static bool cb_scan_playlist_entry(const char* name, bool isDir, void* ud) {
    const char* dir = (const char*)ud;
    if (allFileCount >= MAX_FILES) return false;
    if (!isDir && is_playlist_file(name)) {
        FileEntry* e = &allFileList[allFileCount++];
        memset(e, 0, sizeof(*e));
        copy_str_safe(e->name, sizeof(e->name), name);
        glue_dir_path(e->fullPath, sizeof(e->fullPath), dir, name);
        e->is_playlist = true;
    }
    return true;
}

void switch_filezz_tab(int tab) {
    filesTab = tab & 3;
    inPlaylistView = false;
    activePlaylistPath[0] = '\0';

    if (filesTab == 0) {
        open_da_folder(currentDir[0] ? currentDir : musicRootDir);
        return;
    }
    allFileCount = 0;
    if (filesTab == 1) {
        walk_dir_entries(musicRootDir, cb_scan_playlist_entry, musicRootDir);
        char plDir[1152];
        glue_dir_path(plDir, sizeof(plDir), appDataDir, "playlists");
        walk_dir_entries(plDir, cb_scan_playlist_entry, plDir);
    } else {
        int count = (filesTab == 2) ? favCount : recentCount;
        for (int i = 0; i < count && allFileCount < MAX_FILES; i++) {
            const char* p = (filesTab == 2) ? favPaths[i] : recentPaths[i];
            FileEntry* e = &allFileList[allFileCount++];
            memset(e, 0, sizeof(*e));
            copy_str_safe(e->fullPath, sizeof(e->fullPath), p);
            copy_str_safe(e->name, sizeof(e->name), just_the_filename(p));
        }
    }
    selectedFile = 0;
    scrollOffset = 0;
    filter_and_sort_filezz();
    appStateDirty = true;
}

void toggle_shuffle_shii(bool enable) {
    shuffleEnabled = enable;
    if (enable) {
        sortSalt = (uint32_t)(platform_get_time_ms() ^ 0xA51F9321u);
        fileSortMode = 4;
    } else if (fileSortMode == 4) {
        fileSortMode = 0;
    }
    filter_and_sort_filezz();
    sync_queue_from_visible();
    appStateDirty = true;
}

void cycle_sort_thingy(void) {
    int nextMode = (fileSortMode + 1) % 5;
    if (nextMode == 4) {
        toggle_shuffle_shii(true);
        pop_lil_toast("sort: shuffle", 1.4f);
    } else {
        shuffleEnabled = false;
        fileSortMode = nextMode;
        filter_and_sort_filezz();
        sync_queue_from_visible();
        static const char* const names[4] = { "sort: name a-z", "sort: name z-a", "sort: artist", "sort: album" };
        pop_lil_toast(names[fileSortMode], 1.4f);
        appStateDirty = true;
    }
}

bool go_back_a_folder(void) {
    if (inPlaylistView) {
        switch_filezz_tab(filesTab);
        return true;
    }
    if (filesTab != 0 || strcasecmp(currentDir, musicRootDir) == 0) return false;

    char tmp[1024];
    copy_str_safe(tmp, sizeof(tmp), currentDir);
    size_t l = strlen(tmp);
    while (l > 1 && (tmp[l - 1] == '/' || tmp[l - 1] == '\\')) tmp[--l] = '\0';
    char* sl = (char*)find_last_slash(tmp);
    if (!sl || sl == tmp) return false;
    *sl = '\0';
    open_da_folder(tmp);
    return true;
}

void play_from_da_list(int browserIdx) {
    if (browserIdx < 0 || browserIdx >= fileCount) return;
    if (fileList[browserIdx].is_dir || fileList[browserIdx].is_playlist) return;

    savedResumePos = 0.0f;
    dibs_local_playback();
    const char* targetPath = fileList[browserIdx].fullPath;
    playCount = 0;
    playingFileIdx = 0;
    for (int i = 0; i < fileCount && playCount < MAX_FILES; i++) {
        if (!fileList[i].is_dir && !fileList[i].is_playlist) {
            playList[playCount] = fileList[i];
            if (strcasecmp(playList[playCount].fullPath, targetPath) == 0) playingFileIdx = playCount;
            playCount++;
        }
    }
    if (playCount > 0) play_da_song_file(playList[playingFileIdx].fullPath, TRANS_NEXT);
}

void play_queue_idx(int idx, TransitionDir dir) {
    if (playCount <= 0 || idx < 0 || idx >= playCount) return;
    playingFileIdx = idx;
    play_da_song_file(playList[idx].fullPath, dir);
}

typedef struct {
    const char* targetBase;
    const char* targetStem;
    const char* targetTitle;
    const char* curDir;
    int depth;
    int bestScore;
    int visited;
    char bestDir[1024];
    char bestFile[256];
    char (*subDirs)[256];
    int subCnt;
    int subCap;
} TrackMatchCtx;

static void normalize_match_str(const char* src, char* dst, size_t dstSz) {
    if (!dst || dstSz == 0) return;
    dst[0] = '\0';
    if (!src) return;
    const char* p = src;
    while (*p == ' ' || *p == '\t') p++;
    const char* q = p;
    while (isdigit((unsigned char)*q)) q++;
    if (q > p && (*q == '.' || *q == '-' || *q == '_' || *q == ' ' || *q == ')')) {
        while (*q == '.' || *q == '-' || *q == '_' || *q == ' ' || *q == ')') q++;
        if (*q != '\0') p = q;
    }
    size_t d = 0;
    bool prevSpace = true;
    for (; *p != '\0' && d + 1 < dstSz; p++) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c)) {
            dst[d++] = (char)tolower(c);
            prevSpace = false;
        } else if (!prevSpace) {
            dst[d++] = ' ';
            prevSpace = true;
        }
    }
    while (d > 0 && dst[d - 1] == ' ') d--;
    dst[d] = '\0';
}

static bool str_contains_sub(const char* hay, const char* needle) {
    if (!hay || !needle || strlen(needle) < 4) return false;
    return (strstr(hay, needle) != NULL);
}

static int score_song_name_match_ex(const char* entryName, const char* entryTitle,
                                    const char* targetBase, const char* targetStem, const char* targetTitle) {
    const char* base = just_the_filename(entryName);
    if (!base || base[0] == '\0') return 0;
    if (targetBase && targetBase[0] != '\0' && strcasecmp(base, targetBase) == 0) return 5;
    char stem[256];
    chop_file_ext(base, stem, sizeof(stem));
    if (targetStem && targetStem[0] != '\0' && strcasecmp(stem, targetStem) == 0) return 4;
    if (entryTitle && entryTitle[0] != '\0' && targetTitle && targetTitle[0] != '\0' &&
        strcasecmp(entryTitle, targetTitle) == 0) return 4;
    if (targetTitle && targetTitle[0] != '\0' && strcasecmp(stem, targetTitle) == 0) return 3;

    char nStem[256], nTStem[256], nTTitle[256], nETitle[256];
    normalize_match_str(stem, nStem, sizeof(nStem));
    normalize_match_str(targetStem, nTStem, sizeof(nTStem));
    normalize_match_str(targetTitle, nTTitle, sizeof(nTTitle));
    normalize_match_str(entryTitle, nETitle, sizeof(nETitle));

    if (nStem[0] != '\0' && nTStem[0] != '\0' && strcmp(nStem, nTStem) == 0) return 3;
    if (nETitle[0] != '\0' && nTTitle[0] != '\0' && strcmp(nETitle, nTTitle) == 0) return 3;
    if (nStem[0] != '\0' && nTTitle[0] != '\0' && strcmp(nStem, nTTitle) == 0) return 3;
    if (nTTitle[0] != '\0' && (str_contains_sub(nStem, nTTitle) || str_contains_sub(nTTitle, nStem))) return 2;
    if (nTStem[0] != '\0' && (str_contains_sub(nStem, nTStem) || str_contains_sub(nTStem, nStem))) return 2;
    return 0;
}

static bool cb_hunt_entry(const char* name, bool isDir, void* ud) {
    TrackMatchCtx* ctx = (TrackMatchCtx*)ud;
    if (ctx->visited >= 50000 || ctx->bestScore >= 5) return false;
    ctx->visited++;
    if (isDir) {
        if (ctx->depth < 6 && ctx->subCnt < 512) {
            if (ctx->subCnt >= ctx->subCap) {
                int newCap = (ctx->subCap == 0) ? 32 : (ctx->subCap * 2);
                if (newCap > 512) newCap = 512;
                char (*nb)[256] = (char (*)[256])realloc(ctx->subDirs, (size_t)newCap * sizeof(*nb));
                if (nb) { ctx->subDirs = nb; ctx->subCap = newCap; }
            }
            if (ctx->subCnt < ctx->subCap) {
                copy_str_safe(ctx->subDirs[ctx->subCnt++], sizeof(ctx->subDirs[0]), name);
            }
        }
    } else if (is_audio_file(name)) {
        int sc = score_song_name_match_ex(name, NULL, ctx->targetBase, ctx->targetStem, ctx->targetTitle);
        if (sc > ctx->bestScore) {
            ctx->bestScore = sc;
            copy_str_safe(ctx->bestDir, sizeof(ctx->bestDir), ctx->curDir);
            copy_str_safe(ctx->bestFile, sizeof(ctx->bestFile), name);
            if (sc >= 5) return false;
        }
    }
    return true;
}

static void hunt_dir_recursive(const char* dirPath, int depth, TrackMatchCtx* ctx) {
    if (depth > 6 || ctx->bestScore >= 5 || ctx->visited >= 50000) return;

    ctx->curDir = dirPath;
    ctx->depth = depth;
    ctx->subDirs = NULL;
    ctx->subCnt = 0;
    ctx->subCap = 0;
    walk_dir_entries(dirPath, cb_hunt_entry, ctx);

    char (*localSubs)[256] = ctx->subDirs;
    int nSubs = ctx->subCnt;
    ctx->subDirs = NULL;
    ctx->subCnt = 0;
    ctx->subCap = 0;

    for (int i = 0; i < nSubs && ctx->bestScore < 5 && ctx->visited < 50000; i++) {
        char childDir[1152];
        glue_dir_path(childDir, sizeof(childDir), dirPath, localSubs[i]);
        hunt_dir_recursive(childDir, depth + 1, ctx);
    }
    free(localSubs);
}

static void split_parent_dir(const char* fullPath, char* outDir, size_t outSz) {
    if (!outDir || outSz == 0) return;
    outDir[0] = '\0';
    if (!fullPath || fullPath[0] == '\0') return;
    const char* sl = find_last_slash(fullPath);
    if (!sl || sl <= fullPath) return;
    size_t len = (size_t)(sl - fullPath);
    if (len >= outSz) len = outSz - 1;
    memcpy(outDir, fullPath, len);
    outDir[len] = '\0';
}

static bool play_and_seek_queue(int idx, float seekSec) {
    if (playCount <= 0 || idx < 0 || idx >= playCount) return false;
    playingFileIdx = idx;
    if (isPlaying && currentTrackPath[0] != '\0' && strcasecmp(currentTrackPath, playList[idx].fullPath) == 0) {
        if (seekSec > 0.25f) skip_song_to_sec(seekSec);
        else skip_song_to_sec(0.0f);
        pause_or_unpause_song(false);
        return true;
    }
    return play_da_song_file_at(playList[idx].fullPath, TRANS_NONE, seekSec);
}

void get_received_songs_dir(char* outDir, size_t outSz) {
    if (!outDir || outSz == 0) return;
    const char* base = (musicRootDir[0] != '\0') ? musicRootDir : ".";
    copy_str_safe(outDir, outSz, base);
    platform_ensure_dir(outDir);
}

static bool search_song_match(const char* targetFileName, const char* targetTitle, bool allowQueue, bool allowLists,
                              int* outQueueIdx, char* outDir, size_t outDirSz, char* outFile, size_t outFileSz) {
    const char* tBase = (targetFileName && targetFileName[0]) ? just_the_filename(targetFileName) : "";
    char tStem[256] = "";
    if (tBase[0] != '\0') chop_file_ext(tBase, tStem, sizeof(tStem));
    const char* tTitle = (targetTitle && targetTitle[0]) ? targetTitle : "";
    if (tBase[0] == '\0' && tTitle[0] == '\0') return false;

    int bestPlIdx = -1, bestPlScore = 0;
    if (allowQueue) {
        for (int i = 0; i < playCount; i++) {
            if (playList[i].is_dir || playList[i].is_playlist) continue;
            int sc = score_song_name_match_ex(playList[i].name, playList[i].title, tBase, tStem, tTitle);
            if (sc > bestPlScore) {
                bestPlScore = sc;
                bestPlIdx = i;
                if (sc >= 5) break;
            }
        }
        if (bestPlIdx >= 0 && bestPlScore >= 3) {
            *outQueueIdx = bestPlIdx;
            return true;
        }
    }

    TrackMatchCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.targetBase = tBase;
    ctx.targetStem = tStem;
    ctx.targetTitle = tTitle;

    if (allowLists) {
        for (int i = 0; i < recentCount && ctx.bestScore < 5; i++) {
            int sc = score_song_name_match_ex(recentPaths[i], NULL, tBase, tStem, tTitle);
            if (sc > ctx.bestScore) {
                struct stat st;
                if (stat(recentPaths[i], &st) == 0 && !S_ISDIR(st.st_mode)) {
                    ctx.bestScore = sc;
                    split_parent_dir(recentPaths[i], ctx.bestDir, sizeof(ctx.bestDir));
                    copy_str_safe(ctx.bestFile, sizeof(ctx.bestFile), just_the_filename(recentPaths[i]));
                }
            }
        }
        for (int i = 0; i < favCount && ctx.bestScore < 5; i++) {
            int sc = score_song_name_match_ex(favPaths[i], NULL, tBase, tStem, tTitle);
            if (sc > ctx.bestScore) {
                struct stat st;
                if (stat(favPaths[i], &st) == 0 && !S_ISDIR(st.st_mode)) {
                    ctx.bestScore = sc;
                    split_parent_dir(favPaths[i], ctx.bestDir, sizeof(ctx.bestDir));
                    copy_str_safe(ctx.bestFile, sizeof(ctx.bestFile), just_the_filename(favPaths[i]));
                }
            }
        }
    }

    if (ctx.bestScore < 5 && currentDir[0] != '\0' && strcasecmp(currentDir, musicRootDir) != 0) {
        hunt_dir_recursive(currentDir, 0, &ctx);
    }
    if (ctx.bestScore < 5 && musicRootDir[0] != '\0') {
        hunt_dir_recursive(musicRootDir, 0, &ctx);
    }
    if (ctx.bestScore <= 0 || ctx.bestFile[0] == '\0') {
        if (allowQueue && bestPlIdx >= 0) {
            *outQueueIdx = bestPlIdx;
            return true;
        }
        return false;
    }

    *outQueueIdx = -1;
    copy_str_safe(outDir, outDirSz, ctx.bestDir);
    copy_str_safe(outFile, outFileSz, ctx.bestFile);
    return true;
}

bool find_song_path_for_lan(const char* targetFileName, const char* targetTitle, char* outFullPath, size_t outSz) {
    if (!outFullPath || outSz == 0) return false;
    outFullPath[0] = '\0';
    const char* tBase = (targetFileName && targetFileName[0]) ? just_the_filename(targetFileName) : "";
    char tStem[256] = "";
    if (tBase[0] != '\0') chop_file_ext(tBase, tStem, sizeof(tStem));
    const char* tTitle = (targetTitle && targetTitle[0]) ? targetTitle : "";

    if (currentTrackPath[0] != '\0') {
        int curSc = score_song_name_match_ex(currentTrackPath, currentTrackTitle, tBase, tStem, tTitle);
        if (curSc >= 4) {
            struct stat st;
            if (stat(currentTrackPath, &st) == 0 && !S_ISDIR(st.st_mode)) {
                copy_str_safe(outFullPath, outSz, currentTrackPath);
                return true;
            }
        }
    }

    int bestFIdx = -1, bestFSc = 0;
    for (int i = 0; i < fileCount; i++) {
        if (fileList[i].is_dir || fileList[i].is_playlist) continue;
        int sc = score_song_name_match_ex(fileList[i].name, fileList[i].title, tBase, tStem, tTitle);
        if (sc > bestFSc) {
            bestFSc = sc;
            bestFIdx = i;
            if (sc >= 5) break;
        }
    }
    if (bestFIdx >= 0 && bestFSc >= 3) {
        struct stat st;
        if (stat(fileList[bestFIdx].fullPath, &st) == 0 && !S_ISDIR(st.st_mode)) {
            copy_str_safe(outFullPath, outSz, fileList[bestFIdx].fullPath);
            return true;
        }
    }

    int qIdx = -1;
    char dirBuf[1024] = "", fileBuf[256] = "";
    if (!search_song_match(targetFileName, targetTitle, true, true, &qIdx, dirBuf, sizeof(dirBuf), fileBuf, sizeof(fileBuf))) {
        return false;
    }
    if (qIdx >= 0 && qIdx < playCount) {
        copy_str_safe(outFullPath, outSz, playList[qIdx].fullPath);
        return (outFullPath[0] != '\0');
    }
    glue_dir_path(outFullPath, outSz, dirBuf, fileBuf);
    return (outFullPath[0] != '\0');
}

bool hunt_and_play_song(const char* targetFileName, const char* targetTitle, float seekSec) {
    const char* tBase = (targetFileName && targetFileName[0]) ? just_the_filename(targetFileName) : "";
    char tStem[256] = "";
    if (tBase[0] != '\0') chop_file_ext(tBase, tStem, sizeof(tStem));
    const char* tTitle = (targetTitle && targetTitle[0]) ? targetTitle : "";
    if (tBase[0] == '\0' && tTitle[0] == '\0') return false;

    if (currentTrackPath[0] != '\0') {
        int curSc = score_song_name_match_ex(currentTrackPath, currentTrackTitle, tBase, tStem, tTitle);
        if (curSc >= 4) {
            if (isPlaying) {
                skip_song_to_sec((seekSec > 0.25f) ? seekSec : 0.0f);
                pause_or_unpause_song(false);
                return true;
            }
            if (play_da_song_file_at(currentTrackPath, TRANS_NONE, seekSec)) return true;
        }
    }

    int qIdx = -1;
    char bestDir[1024] = "", bestFile[256] = "";
    if (!search_song_match(targetFileName, targetTitle, true, true, &qIdx, bestDir, sizeof(bestDir), bestFile, sizeof(bestFile))) {
        return false;
    }
    if (qIdx >= 0) return play_and_seek_queue(qIdx, seekSec);

    searchFilter[0] = '\0';
    filesTab = 0;
    if (bestDir[0] != '\0') {
        open_da_folder(bestDir);
        sync_queue_from_visible();
        for (int i = 0; i < playCount; i++) {
            if (!playList[i].is_dir && !playList[i].is_playlist && strcasecmp(playList[i].name, bestFile) == 0) {
                return play_and_seek_queue(i, seekSec);
            }
        }
    }
    char fullMatch[1280];
    glue_dir_path(fullMatch, sizeof(fullMatch), bestDir, bestFile);
    return play_da_song_file_at(fullMatch, TRANS_NONE, seekSec);
}

int next_song_idx(int fromIdx, int step) {
    if (playCount <= 0) return -1;
    if (playCount == 1) return 0;
    int nxt = (fromIdx + step) % playCount;
    return (nxt < 0) ? (nxt + playCount) : nxt;
}

void update_lil_preview(void) {
    if (fileCount <= 0 || selectedFile < 0 || selectedFile >= fileCount) {
        previewIdx = -1;
        previewIsFav = false;
        copy_str_safe(previewTitle, sizeof(previewTitle), "a lot of nothing");
        copy_str_safe(previewArtist, sizeof(previewArtist), "-");
        copy_str_safe(previewAlbum, sizeof(previewAlbum), "create a playlist");
        bake_vinyl_placeholder(&previewCover, 140, 255, 60, 180);
        return;
    }
    if (selectedFile == previewIdx) return;
    previewIdx = selectedFile;
    FileEntry* e = &fileList[selectedFile];
    if (e->is_dir) {
        previewIsFav = false;
        copy_str_safe(previewTitle, sizeof(previewTitle), e->name);
        copy_str_safe(previewArtist, sizeof(previewArtist), "folder");
        copy_str_safe(previewAlbum, sizeof(previewAlbum), "click to open");
        bake_vinyl_placeholder(&previewCover, 140, 255, 120, 0);
    } else if (e->is_playlist) {
        previewIsFav = false;
        previewHasPlCover = false;
        chop_file_ext(e->name, previewTitle, sizeof(previewTitle));
        char imgPath[1024] = "";
        int tCnt = 0;
        inspect_playlist_file(e->fullPath, imgPath, sizeof(imgPath), &tCnt);
        snprintf(previewArtist, sizeof(previewArtist), "%d tracks", tCnt);
        copy_str_safe(previewAlbum, sizeof(previewAlbum), "playlist");
        if (imgPath[0] != '\0' && yoink_pic_file(imgPath, &previewCover)) previewHasPlCover = true;
        else bake_vinyl_placeholder(&previewCover, 140, 0, 220, 255);
    } else {
        previewHasPlCover = false;
        previewIsFav = is_song_a_fav(e->fullPath);
        if (!e->meta_loaded) {
            yoink_song_tags(e->fullPath, e->name,
                            e->title, sizeof(e->title),
                            e->artist, sizeof(e->artist),
                            e->album, sizeof(e->album));
            e->meta_loaded = true;
        }
        copy_str_safe(previewTitle, sizeof(previewTitle), e->title);
        copy_str_safe(previewArtist, sizeof(previewArtist), e->artist);
        copy_str_safe(previewAlbum, sizeof(previewAlbum), e->album);
        grab_song_cover(e->fullPath, &previewCover, 255, 60, 180);
    }
}

void catch_dropped_filezz(const char** paths, int count) {
    if (!paths || count <= 0) return;
    struct stat st;
    if (count == 1 && stat(paths[0], &st) == 0 && S_ISDIR(st.st_mode)) {
        copy_str_safe(musicRootDir, sizeof(musicRootDir), paths[0]);
        filesTab = 0;
        open_da_folder(musicRootDir);
        sync_queue_from_visible();
        popupOpen = true;
        popupView = 1;
        appStateDirty = true;
        pop_lil_toast("foldr loaded !!", 1.8f);
        return;
    }

    int playedIdx = -1;
    for (int i = 0; i < count; i++) {
        if (!is_audio_file(paths[i])) continue;
        if (playCount < MAX_FILES) {
            FileEntry* e = &playList[playCount];
            memset(e, 0, sizeof(*e));
            copy_str_safe(e->fullPath, sizeof(e->fullPath), paths[i]);
            copy_str_safe(e->name, sizeof(e->name), just_the_filename(paths[i]));
            if (playedIdx < 0) playedIdx = playCount;
            playCount++;
        }
    }
    if (playedIdx >= 0) {
        savedResumePos = 0.0f;
        dibs_local_playback();
        play_queue_idx(playedIdx, TRANS_NEXT);
        popupOpen = true;
        popupView = 0;
        pop_lil_toast("droppd playinnn !", 1.6f);
    }
}

void init_filezz(void) {
    allFileList = (FileEntry*)calloc(MAX_FILES, sizeof(FileEntry));
    fileList = (FileEntry*)calloc(MAX_FILES, sizeof(FileEntry));
    playList = (FileEntry*)calloc(MAX_FILES, sizeof(FileEntry));

    platform_ensure_dir(appDataDir);
    char plDir[1152];
    glue_dir_path(plDir, sizeof(plDir), appDataDir, "playlists");
    platform_ensure_dir(plDir);

    platform_get_default_music_dir(musicRootDir, sizeof(musicRootDir));
    load_ur_stuff();
    load_favs_file();
    load_recent_file();

    struct stat st;
    if (savedResumeDir[0] != '\0' && strcmp(savedResumeDir, ".") != 0 &&
        stat(savedResumeDir, &st) == 0 && S_ISDIR(st.st_mode)) {
        copy_str_safe(currentDir, sizeof(currentDir), savedResumeDir);
    } else {
        copy_str_safe(currentDir, sizeof(currentDir), musicRootDir);
    }

    if (filesTab != 0) switch_filezz_tab(filesTab);
    else open_da_folder(currentDir);
    sync_queue_from_visible();
    appStateDirty = false;
}

void bring_back_last_song(void) {
    if (playCount <= 0) return;

    int matchIdx = -1;
    if (savedResumeSong[0] != '\0') {
        for (int i = 0; i < playCount; i++) {
            if (strcasecmp(playList[i].name, savedResumeSong) == 0) { matchIdx = i; break; }
        }
    }

    if (matchIdx >= 0) {
        playingFileIdx = matchIdx;
        for (int i = 0; i < fileCount; i++) {
            if (!fileList[i].is_dir && !fileList[i].is_playlist &&
                strcasecmp(fileList[i].name, savedResumeSong) == 0) {
                selectedFile = i;
                if (selectedFile >= 8) scrollOffset = selectedFile - 7;
                break;
            }
        }
        peek_song_preview(playList[playingFileIdx].fullPath, playList[playingFileIdx].name);
        if (savedResumePos > 0.0f) {
            if (songDuration > 1.0f && savedResumePos > songDuration - 0.5f) savedResumePos = songDuration - 0.5f;
            songTime = savedResumePos;
        }
    } else {
        playingFileIdx = 0;
        savedResumePos = 0.0f;
        peek_song_preview(playList[0].fullPath, playList[0].name);
    }
    appStateDirty = false;
}

void free_filezz(void) {
    save_ur_stuff();
    for (int i = 0; i < favCount; i++) { free(favPaths[i]); favPaths[i] = NULL; }
    favCount = 0;
    free(allFileList); allFileList = NULL;
    free(fileList);    fileList = NULL;
    free(playList);    playList = NULL;
}

static void clean_pl_filename(const char* raw, char* out, size_t outSz) {
    if (!out || outSz == 0) return;
    size_t j = 0;
    if (raw) {
        for (size_t i = 0; raw[i] != '\0' && j + 1 < outSz; i++) {
            char c = raw[i];
            if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
                c == '"' || c == '<' || c == '>' || c == '|' || (unsigned char)c < 32) {
                continue;
            }
            out[j++] = c;
        }
    }
    while (j > 0 && (out[j - 1] == ' ' || out[j - 1] == '.')) j--;
    out[j] = '\0';
}

static bool rewrite_da_playlist(const char* m3uPath, const char* newImgPath, bool updateImg,
                                const char* addTrack, const char* removeTrack, bool* outChanged) {
    if (outChanged) *outChanged = false;
    if (!m3uPath || m3uPath[0] == '\0') return false;

    char curImg[1024] = "";
    char (*tracks)[1024] = (char (*)[1024])calloc(MAX_FILES, 1024);
    if (!tracks) return false;
    int tCnt = 0;

    FILE* f = fopen(m3uPath, "r");
    if (f) {
        char line[1024];
        while (fgets(line, sizeof(line), f)) {
            char* nl = strpbrk(line, "\r\n");
            if (nl) *nl = '\0';
            if (line[0] == '\0') continue;
            if (strncmp(line, "#EXTIMG:", 8) == 0) {
                copy_str_safe(curImg, sizeof(curImg), line + 8);
                continue;
            }
            if (line[0] == '#') continue;
            char resolved[1024];
            resolve_pl_line_abs(m3uPath, line, resolved, sizeof(resolved));
            if (removeTrack && removeTrack[0] != '\0' && strcasecmp(resolved, removeTrack) == 0) {
                if (outChanged) *outChanged = true;
                continue;
            }
            if (tCnt < MAX_FILES) copy_str_safe(tracks[tCnt++], 1024, resolved);
        }
        fclose(f);
    }

    if (updateImg) {
        copy_str_safe(curImg, sizeof(curImg), newImgPath ? newImgPath : "");
        if (outChanged) *outChanged = true;
    }
    if (addTrack && addTrack[0] != '\0') {
        bool exists = false;
        for (int i = 0; i < tCnt; i++) {
            if (strcasecmp(tracks[i], addTrack) == 0) { exists = true; break; }
        }
        if (!exists && tCnt < MAX_FILES) {
            copy_str_safe(tracks[tCnt++], 1024, addTrack);
            if (outChanged) *outChanged = true;
        }
    }

    FILE* wf = fopen(m3uPath, "w");
    if (!wf) { free(tracks); return false; }
    fprintf(wf, "#EXTM3U\n");
    if (curImg[0] != '\0') fprintf(wf, "#EXTIMG:%s\n", curImg);
    for (int i = 0; i < tCnt; i++) fprintf(wf, "%s\n", tracks[i]);
    fclose(wf);
    free(tracks);
    return true;
}

bool set_playlist_pic(const char* m3uPath, const char* imgPath) {
    return rewrite_da_playlist(m3uPath, imgPath, true, NULL, NULL, NULL);
}

bool make_new_playlist(const char* name, char* outPath, size_t outSz) {
    char clean[120];
    clean_pl_filename(name, clean, sizeof(clean));
    if (clean[0] == '\0') return false;

    char plDir[1152];
    glue_dir_path(plDir, sizeof(plDir), appDataDir, "playlists");
    platform_ensure_dir(appDataDir);
    platform_ensure_dir(plDir);

    char full[1408];
    snprintf(full, sizeof(full), "%s%c%s.m3u8", plDir, PATH_SEP, clean);
    struct stat st;
    if (stat(full, &st) == 0) {
        for (int n = 2; n < 99; n++) {
            snprintf(full, sizeof(full), "%s%c%s %d.m3u8", plDir, PATH_SEP, clean, n);
            if (stat(full, &st) != 0) break;
        }
    }
    FILE* f = fopen(full, "w");
    if (!f) return false;
    fprintf(f, "#EXTM3U\n");
    fclose(f);
    if (outPath && outSz > 0) copy_str_safe(outPath, outSz, full);
    return true;
}

bool rename_da_playlist(const char* oldPath, const char* newName, char* outNewPath, size_t outSz) {
    if (!oldPath || oldPath[0] == '\0') return false;
    char clean[120];
    clean_pl_filename(newName, clean, sizeof(clean));
    if (clean[0] == '\0') return false;

    char dirBuf[1024];
    copy_str_safe(dirBuf, sizeof(dirBuf), oldPath);
    char* sl = (char*)find_last_slash(dirBuf);
    if (!sl) return false;
    *sl = '\0';

    char newPath[1280];
    snprintf(newPath, sizeof(newPath), "%s%c%s.m3u8", dirBuf, PATH_SEP, clean);
    if (strcasecmp(oldPath, newPath) != 0 && rename(oldPath, newPath) != 0) return false;
    if (outNewPath && outSz > 0) copy_str_safe(outNewPath, outSz, newPath);
    return true;
}

bool nuke_da_playlist(const char* m3uPath) {
    if (!m3uPath || m3uPath[0] == '\0') return false;
    return (remove(m3uPath) == 0);
}

bool is_song_in_playlist(const char* m3uPath, const char* trackFullPath) {
    if (!m3uPath || !trackFullPath || m3uPath[0] == '\0' || trackFullPath[0] == '\0') return false;
    FILE* f = fopen(m3uPath, "r");
    if (!f) return false;
    char line[1024];
    bool found = false;
    while (fgets(line, sizeof(line), f)) {
        char* nl = strpbrk(line, "\r\n");
        if (nl) *nl = '\0';
        if (line[0] == '\0' || line[0] == '#') continue;
        char resolved[1024];
        resolve_pl_line_abs(m3uPath, line, resolved, sizeof(resolved));
        if (strcasecmp(resolved, trackFullPath) == 0) { found = true; break; }
    }
    fclose(f);
    return found;
}

bool shove_song_in_playlist(const char* m3uPath, const char* trackFullPath) {
    bool ch = false;
    rewrite_da_playlist(m3uPath, NULL, false, trackFullPath, NULL, &ch);
    return ch;
}

bool yeet_song_from_playlist(const char* m3uPath, const char* trackFullPath) {
    bool ch = false;
    rewrite_da_playlist(m3uPath, NULL, false, NULL, trackFullPath, &ch);
    return ch;
}

bool flip_song_in_playlist(const char* m3uPath, const char* trackFullPath) {
    if (is_song_in_playlist(m3uPath, trackFullPath)) {
        yeet_song_from_playlist(m3uPath, trackFullPath);
        return false;
    }
    shove_song_in_playlist(m3uPath, trackFullPath);
    return true;
}

typedef struct {
    const char* dir;
    PlaylistInfo* out;
    int maxOut;
    int* ioCount;
} PlCollectCtx;

static bool cb_collect_pl_info(const char* name, bool isDir, void* ud) {
    PlCollectCtx* c = (PlCollectCtx*)ud;
    if (*c->ioCount >= c->maxOut) return false;
    if (isDir || !is_playlist_file(name)) return true;

    char fp[1024];
    glue_dir_path(fp, sizeof(fp), c->dir, name);
    for (int i = 0; i < *c->ioCount; i++) {
        if (strcasecmp(c->out[i].path, fp) == 0) return true;
    }

    PlaylistInfo* pi = &c->out[(*c->ioCount)++];
    memset(pi, 0, sizeof(*pi));
    chop_file_ext(name, pi->name, sizeof(pi->name));
    copy_str_safe(pi->path, sizeof(pi->path), fp);
    inspect_playlist_file(fp, pi->imagePath, sizeof(pi->imagePath), &pi->trackCount);
    return true;
}

int grab_all_playlists(PlaylistInfo* out, int maxOut) {
    if (!out || maxOut <= 0) return 0;
    int cnt = 0;
    char plDir[1152];
    glue_dir_path(plDir, sizeof(plDir), appDataDir, "playlists");
    PlCollectCtx c1 = { plDir, out, maxOut, &cnt };
    walk_dir_entries(plDir, cb_collect_pl_info, &c1);
    PlCollectCtx c2 = { musicRootDir, out, maxOut, &cnt };
    walk_dir_entries(musicRootDir, cb_collect_pl_info, &c2);
    return cnt;
}
