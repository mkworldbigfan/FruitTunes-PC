#include "app_state.h"
#include <ctype.h>

#ifdef _WIN32
#include <windows.h>
static CRITICAL_SECTION gLrcLock;
static HANDLE gLrcThread = NULL;
#define strcasecmp _stricmp
#else
#include <pthread.h>
static pthread_mutex_t gLrcLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t gLrcThread;
static bool gLrcThreadStarted = false;
#endif

typedef struct {
    char songPath[1024];
    char title[256];
    char artist[256];
    char album[256];
    int durationSec;
    uint32_t gen;
} LrcJob;

static volatile bool gLrcRun = false;
static volatile bool gHasJob = false;
static volatile bool gDownloadedReady = false;
static volatile uint32_t gTrackGen = 0;
static LrcJob gPendingJob;
static char gDownloadedPath[1024] = "";

static void lrc_lock(void) {
#ifdef _WIN32
    EnterCriticalSection(&gLrcLock);
#else
    pthread_mutex_lock(&gLrcLock);
#endif
}

static void lrc_unlock(void) {
#ifdef _WIN32
    LeaveCriticalSection(&gLrcLock);
#else
    pthread_mutex_unlock(&gLrcLock);
#endif
}

static void make_lrc_path(const char* songPath, char* out, size_t outSz) {
    copy_str_safe(out, outSz, songPath);
    char* dot = strrchr(out, '.');
    const char* sl = find_last_slash(out);
    if (dot && (!sl || dot > sl)) *dot = '\0';
    size_t len = strlen(out);
    if (len + 5 <= outSz) memcpy(out + len, ".lrc", 5);
}

static int cmp_lrc_lines(const void* a, const void* b) {
    const LrcLine* la = (const LrcLine*)a;
    const LrcLine* lb = (const LrcLine*)b;
    return (la->timestamp < lb->timestamp) ? -1 : ((la->timestamp > lb->timestamp) ? 1 : 0);
}

static bool parse_da_lrc(const char* lrcPath) {
    FILE* f = fopen(lrcPath, "r");
    if (!f) return false;
    lrcLineCount = 0;
    currentLrcIndex = -1;
    lyricScrollPos = -1.0f;

    char line[512];
    while (fgets(line, sizeof(line), f) && lrcLineCount < MAX_LRC_LINES) {
        char* nl = strpbrk(line, "\r\n");
        if (nl) *nl = '\0';
        char* p = line;
        if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) p += 3;

        float stamps[8];
        int sc = 0;
        while (*p == '[' && sc < 8) {
            int mm = 0, ss = 0, frac = 0, consumed = 0;
            if (sscanf(p, "[%d:%d.%d]%n", &mm, &ss, &frac, &consumed) >= 3 && consumed > 0) {
                float fracSec = (frac >= 100) ? ((float)frac / 1000.0f) : ((float)frac / 100.0f);
                stamps[sc++] = (float)(mm * 60 + ss) + fracSec;
                p += consumed;
            } else if (sscanf(p, "[%d:%d]%n", &mm, &ss, &consumed) >= 2 && consumed > 0) {
                stamps[sc++] = (float)(mm * 60 + ss);
                p += consumed;
            } else {
                break;
            }
        }
        if (sc == 0) continue;
        while (*p == ' ') p++;
        char clean[256];
        nuke_weird_utf8_chars(p, clean, sizeof(clean));
        for (int i = 0; i < sc && lrcLineCount < MAX_LRC_LINES; i++) {
            lrcLines[lrcLineCount].timestamp = stamps[i];
            copy_str_safe(lrcLines[lrcLineCount].text, sizeof(lrcLines[0].text), clean);
            lrcLineCount++;
        }
    }
    fclose(f);
    if (lrcLineCount > 1) qsort(lrcLines, (size_t)lrcLineCount, sizeof(LrcLine), cmp_lrc_lines);
    return (lrcLineCount > 0);
}

static void clean_song_title_for_search(const char* src, char* dst, size_t dstSz) {
    if (!src || !dst || dstSz == 0) return;
    const char* p = src;
    while (isdigit((unsigned char)*p)) p++;
    if (p > src && (*p == '.' || *p == '-' || *p == ' ')) {
        while (*p == '.' || *p == '-' || *p == ' ') p++;
    } else {
        p = src;
    }
    size_t d = 0;
    int paren = 0, brack = 0;
    while (*p && d + 1 < dstSz) {
        if (*p == '(') { paren++; p++; continue; }
        if (*p == ')' && paren > 0) { paren--; p++; continue; }
        if (*p == '[') { brack++; p++; continue; }
        if (*p == ']' && brack > 0) { brack--; p++; continue; }
        if (paren == 0 && brack == 0) dst[d++] = *p;
        p++;
    }
    dst[d] = '\0';
    while (d > 0 && dst[d - 1] == ' ') dst[--d] = '\0';
    if (dst[0] == '\0') copy_str_safe(dst, dstSz, src);
}

static char* decode_json_str(const char* p, const char** outEnd) {
    if (!p || *p != '"') return NULL;
    p++;
    size_t cap = 4096, len = 0;
    char* out = (char*)malloc(cap);
    if (!out) return NULL;
    while (*p && *p != '"') {
        if (len + 4 >= cap) {
            cap *= 2;
            char* nb = (char*)realloc(out, cap);
            if (!nb) { free(out); return NULL; }
            out = nb;
        }
        if (*p == '\\' && p[1] != '\0') {
            p++;
            if (*p == 'n') out[len++] = '\n';
            else if (*p == 'r') out[len++] = '\r';
            else if (*p == 't') out[len++] = '\t';
            else out[len++] = *p;
            p++;
        } else {
            out[len++] = *p++;
        }
    }
    if (*p == '"') p++;
    out[len] = '\0';
    if (outEnd) *outEnd = p;
    return out;
}

static char* yoink_best_synced_lrc(const char* json, int targetDurSec) {
    if (!json) return NULL;
    const char* key = "\"syncedLyrics\"";
    size_t keyLen = strlen(key);
    const char* scan = json;
    char* fallback = NULL;

    while ((scan = strstr(scan, key)) != NULL) {
        const char* p = scan + keyLen;
        while (*p == ' ' || *p == ':') p++;
        if (*p != '"') { scan = p; continue; }
        const char* endP = p;
        char* cand = decode_json_str(p, &endP);
        if (!cand || strlen(cand) < 10) {
            free(cand);
            scan = endP;
            continue;
        }
        if (targetDurSec > 0) {
            const char* objStart = scan;
            while (objStart > json && *objStart != '{') objStart--;
            const char* objEnd = strchr(endP, '}');
            const char* durP = strstr(objStart, "\"duration\"");
            if (durP && (!objEnd || durP < objEnd)) {
                durP += 10;
                while (*durP == ' ' || *durP == ':') durP++;
                float d = (float)atof(durP);
                if (d > 0.0f && fabsf(d - (float)targetDurSec) <= 6.0f) {
                    free(fallback);
                    return cand;
                }
            }
        }
        if (!fallback) fallback = cand;
        else free(cand);
        scan = endP;
    }
    return fallback;
}

static char* fetch_lrclib_stuff(const char* url, int targetDurSec, uint32_t jobGen) {
    int st = 0;
    size_t bodyLen = 0;
    char* body = platform_http_get_status(url, &st, &bodyLen);
    char* lrcTxt = NULL;
    if (body && st == 200 && bodyLen > 10 && jobGen == gTrackGen) {
        lrcTxt = yoink_best_synced_lrc(body, targetDurSec);
    }
    free(body);
    return lrcTxt;
}

static bool is_placeholder_artist(const char* s) {
    return (!s || s[0] == '\0' ||
            strcasecmp(s, "Unknown Artist") == 0 ||
            strcasecmp(s, "who is this") == 0 ||
            strcasecmp(s, "3DS Music Library") == 0);
}

static bool is_placeholder_album(const char* s) {
    return (!s || s[0] == '\0' ||
            strcasecmp(s, "Unknown Album") == 0 ||
            strcasecmp(s, "who is that album") == 0 ||
            strcasecmp(s, "Audio Collection") == 0);
}

static uint64_t fnv64_ci(const char* s) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; s && s[i] != '\0'; i++) {
        unsigned char c = (unsigned char)tolower((unsigned char)s[i]);
        h ^= (uint64_t)c;
        h *= 1099511628211ULL;
    }
    return h;
}

static void run_lyrics_worker(void) {
    while (gLrcRun) {
        LrcJob job;
        bool got = false;
        lrc_lock();
        if (gHasJob) {
            job = gPendingJob;
            gHasJob = false;
            got = true;
        }
        lrc_unlock();

        if (!got) {
            platform_sleep_ms(120);
            continue;
        }

        char cleanT[256];
        clean_song_title_for_search(job.title, cleanT, sizeof(cleanT));

        char eTitle[384], eArtist[384], eAlbum[384];
        url_encode_stuff(cleanT, eTitle, sizeof(eTitle));

        bool hasArtist = !is_placeholder_artist(job.artist);
        bool hasAlbum  = !is_placeholder_album(job.album);
        if (hasArtist) url_encode_stuff(job.artist, eArtist, sizeof(eArtist));
        if (hasAlbum)  url_encode_stuff(job.album, eAlbum, sizeof(eAlbum));

        char url[1536];
        char* lrcTxt = NULL;

        if (hasArtist && hasAlbum && job.durationSec > 0 && job.gen == gTrackGen) {
            snprintf(url, sizeof(url), "%s/api/get?artist_name=%s&track_name=%s&album_name=%s&duration=%d",
                     LRCLIB_API_BASE, eArtist, eTitle, eAlbum, job.durationSec);
            lrcTxt = fetch_lrclib_stuff(url, job.durationSec, job.gen);
        }
        if (!lrcTxt && hasArtist && job.gen == gTrackGen) {
            snprintf(url, sizeof(url), "%s/api/search?artist_name=%s&track_name=%s",
                     LRCLIB_API_BASE, eArtist, eTitle);
            lrcTxt = fetch_lrclib_stuff(url, job.durationSec, job.gen);
        }
        if (!lrcTxt && job.gen == gTrackGen) {
            if (hasArtist) snprintf(url, sizeof(url), "%s/api/search?q=%s%%20%s", LRCLIB_API_BASE, eArtist, eTitle);
            else snprintf(url, sizeof(url), "%s/api/search?track_name=%s", LRCLIB_API_BASE, eTitle);
            lrcTxt = fetch_lrclib_stuff(url, job.durationSec, job.gen);
        }

        if (lrcTxt && strlen(lrcTxt) > 10 && job.gen == gTrackGen) {
            char lrcPath[1024];
            make_lrc_path(job.songPath, lrcPath, sizeof(lrcPath));
            FILE* f = fopen(lrcPath, "wb");
            if (f) {
                fwrite(lrcTxt, 1, strlen(lrcTxt), f);
                fclose(f);
                lrc_lock();
                if (job.gen == gTrackGen) {
                    copy_str_safe(gDownloadedPath, sizeof(gDownloadedPath), lrcPath);
                    gDownloadedReady = true;
                }
                lrc_unlock();
            }
        }
        free(lrcTxt);
    }
}

#ifdef _WIN32
static DWORD WINAPI lrc_thread_proc(LPVOID arg) { (void)arg; run_lyrics_worker(); return 0; }
#else
static void* lrc_thread_proc(void* arg) { (void)arg; run_lyrics_worker(); return NULL; }
#endif

void start_lyrics_thingy(void) {
#ifdef _WIN32
    InitializeCriticalSection(&gLrcLock);
    gLrcRun = true;
    gLrcThread = CreateThread(NULL, 0, lrc_thread_proc, NULL, 0, NULL);
#else
    gLrcRun = true;
    if (pthread_create(&gLrcThread, NULL, lrc_thread_proc, NULL) == 0) gLrcThreadStarted = true;
#endif
}

void kill_lyrics_thingy(void) {
    gLrcRun = false;
#ifdef _WIN32
    if (gLrcThread) {
        WaitForSingleObject(gLrcThread, 1500);
        CloseHandle(gLrcThread);
        gLrcThread = NULL;
    }
    DeleteCriticalSection(&gLrcLock);
#else
    if (gLrcThreadStarted) {
        pthread_join(gLrcThread, NULL);
        gLrcThreadStarted = false;
    }
#endif
}

void grab_lyrics_for_song(const char* songPath, const char* title, const char* artist, const char* album, int durSec) {
    lrcLineCount = 0;
    currentLrcIndex = -1;
    lyricScrollPos = -1.0f;
    gTrackGen++;

    if (!songPath || songPath[0] == '\0') return;
    char lrcPath[1024];
    make_lrc_path(songPath, lrcPath, sizeof(lrcPath));
    if (parse_da_lrc(lrcPath)) return;

    if (!title || title[0] == '\0') return;
    lrc_lock();
    copy_str_safe(gPendingJob.songPath, sizeof(gPendingJob.songPath), songPath);
    copy_str_safe(gPendingJob.title, sizeof(gPendingJob.title), title);
    copy_str_safe(gPendingJob.artist, sizeof(gPendingJob.artist), artist ? artist : "");
    copy_str_safe(gPendingJob.album, sizeof(gPendingJob.album), album ? album : "");
    gPendingJob.durationSec = durSec;
    gPendingJob.gen = gTrackGen;
    gHasJob = true;
    gDownloadedReady = false;
    lrc_unlock();
}

void grab_remote_lyrics(const char* title, const char* artist, const char* album, int durSec) {
    if (!title || title[0] == '\0') {
        lrcLineCount = 0;
        currentLrcIndex = -1;
        lyricScrollPos = -1.0f;
        gTrackGen++;
        return;
    }
    char dirPath[1152];
    platform_ensure_dir(appDataDir);
    glue_dir_path(dirPath, sizeof(dirPath), appDataDir, "remote_lrc");
    platform_ensure_dir(dirPath);

    char key[520];
    snprintf(key, sizeof(key), "%s|%s", title, is_placeholder_artist(artist) ? "" : artist);
    uint64_t h = fnv64_ci(key);
    char cacheFile[64], cachePath[1280];
    snprintf(cacheFile, sizeof(cacheFile), "%016llx.lrc", (unsigned long long)h);
    glue_dir_path(cachePath, sizeof(cachePath), dirPath, cacheFile);

    grab_lyrics_for_song(cachePath, title, artist, album, durSec);
}

void tick_lyrics_thingy(float dt) {
    char reloadPath[1024] = "";
    lrc_lock();
    if (gDownloadedReady) {
        gDownloadedReady = false;
        copy_str_safe(reloadPath, sizeof(reloadPath), gDownloadedPath);
    }
    lrc_unlock();

    if (reloadPath[0] != '\0') parse_da_lrc(reloadPath);

    bool effPlaying = lanControlRemote ? lanPeerPlaying : isPlaying;
    float effTime = lanControlRemote ? lanRemoteTime : songTime;

    if (lrcLineCount > 0 && effPlaying) {
        int oldIdx = currentLrcIndex;
        int foundIdx = -1;
        for (int i = 0; i < lrcLineCount; i++) {
            if (effTime >= lrcLines[i].timestamp) foundIdx = i;
            else break;
        }
        currentLrcIndex = foundIdx;
        if (currentLrcIndex != oldIdx && currentLrcIndex >= 0) {
            if (lyricScrollPos < 0.0f || oldIdx < 0 || abs(currentLrcIndex - oldIdx) > 2) {
                lyricScrollPos = (float)currentLrcIndex;
            }
        }
    }
    if (currentLrcIndex >= 0 && lyricScrollPos >= 0.0f) {
        float target = (float)currentLrcIndex;
        float diff = target - lyricScrollPos;
        if (fabsf(diff) < 0.002f) lyricScrollPos = target;
        else lyricScrollPos += diff * (1.0f - expf(-dt * 9.0f));
    }

    bool hasActiveLrc = (lyricsEnabled && effPlaying && lrcLineCount > 0 && currentLrcIndex >= 0 && lrcLines[currentLrcIndex].text[0] != '\0');
    lyricsViewMix = step_toward_f(lyricsViewMix, hasActiveLrc ? 1.0f : 0.0f, dt * 4.8f);
}
