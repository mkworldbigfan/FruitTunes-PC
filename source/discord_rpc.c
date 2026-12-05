#include "app_state.h"
#include <ctype.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <fcntl.h>
#include <errno.h>
#endif

#define DISCORD_CLIENT_ID "1578186389038698536"
#define RPC_ART_CACHE_MAX 64
#define RPC_ART_RETRY_MS 60000

typedef struct {
    bool enabled;
    bool active;
    bool playing;
    bool paused;
    bool isRemote;
    char title[256];
    char artist[256];
    char album[256];
    char deviceName[40];
    float curTime;
    float duration;
    uint32_t seq;
} RpcSnapshot;

typedef struct {
    char key[320];
    char url[384];
    uint64_t cachedAtMs;
} RpcArtEntry;

static RpcArtEntry gArtCache[RPC_ART_CACHE_MAX];
static int gArtCacheCount = 0;
static int gArtCacheNext = 0;

static RpcSnapshot gSharedSnap;
static volatile bool gRpcRun = false;
static bool gRpcLockReady = false;
static float gRpcPollAccum = 0.0f;
static uint32_t gRpcSeqCounter = 1;
static void rpc_log_error_response(const char* json, size_t len);

#ifdef _WIN32
static CRITICAL_SECTION gRpcLock;
static HANDLE gRpcThread = NULL;
static HANDLE gIpcHandle = INVALID_HANDLE_VALUE;
#else
static pthread_mutex_t gRpcLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t gRpcThread;
static bool gRpcThreadStarted = false;
static int gIpcFd = -1;
#endif

static void rpc_lock(void) {
    if (!gRpcLockReady) return;
#ifdef _WIN32
    EnterCriticalSection(&gRpcLock);
#else
    pthread_mutex_lock(&gRpcLock);
#endif
}

static void rpc_unlock(void) {
    if (!gRpcLockReady) return;
#ifdef _WIN32
    LeaveCriticalSection(&gRpcLock);
#else
    pthread_mutex_unlock(&gRpcLock);
#endif
}

static int64_t get_unix_time_ms(void) {
#ifdef _WIN32
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
    if (t < 116444736000000000ULL) return 0;
    return (int64_t)((t - 116444736000000000ULL) / 10000ULL);
#else
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
#endif
}

static uint32_t get_self_pid(void) {
#ifdef _WIN32
    return (uint32_t)GetCurrentProcessId();
#else
    return (uint32_t)getpid();
#endif
}

static bool rpc_ipc_connected(void) {
#ifdef _WIN32
    return (gIpcHandle != INVALID_HANDLE_VALUE);
#else
    return (gIpcFd >= 0);
#endif
}

static void rpc_ipc_close(void) {
#ifdef _WIN32
    if (gIpcHandle != INVALID_HANDLE_VALUE) {
        CloseHandle(gIpcHandle);
        gIpcHandle = INVALID_HANDLE_VALUE;
    }
#else
    if (gIpcFd >= 0) {
        close(gIpcFd);
        gIpcFd = -1;
    }
#endif
}

static bool rpc_ipc_write_all(const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    size_t sent = 0;
    while (sent < len) {
#ifdef _WIN32
        DWORD wr = 0;
        if (!WriteFile(gIpcHandle, p + sent, (DWORD)(len - sent), &wr, NULL) || wr == 0) {
            return false;
        }
        sent += (size_t)wr;
#else
        ssize_t wr = send(gIpcFd, p + sent, len - sent, MSG_NOSIGNAL);
        if (wr <= 0) return false;
        sent += (size_t)wr;
#endif
    }
    return true;
}

static bool rpc_ipc_read_all(void* data, size_t len) {
    uint8_t* p = (uint8_t*)data;
    size_t got = 0;
    while (got < len) {
#ifdef _WIN32
        DWORD rd = 0;
        if (!ReadFile(gIpcHandle, p + got, (DWORD)(len - got), &rd, NULL) || rd == 0) {
            return false;
        }
        got += (size_t)rd;
#else
        ssize_t rd = recv(gIpcFd, p + got, len - got, 0);
        if (rd <= 0) return false;
        got += (size_t)rd;
#endif
    }
    return true;
}

static bool rpc_ipc_send_frame(uint32_t opcode, const char* json) {
    if (!rpc_ipc_connected() || !json) return false;
    uint32_t len = (uint32_t)strlen(json);
    uint8_t hdr[8];
    hdr[0] = (uint8_t)(opcode & 0xFFu);
    hdr[1] = (uint8_t)((opcode >> 8) & 0xFFu);
    hdr[2] = (uint8_t)((opcode >> 16) & 0xFFu);
    hdr[3] = (uint8_t)((opcode >> 24) & 0xFFu);
    hdr[4] = (uint8_t)(len & 0xFFu);
    hdr[5] = (uint8_t)((len >> 8) & 0xFFu);
    hdr[6] = (uint8_t)((len >> 16) & 0xFFu);
    hdr[7] = (uint8_t)((len >> 24) & 0xFFu);
    if (!rpc_ipc_write_all(hdr, 8) || (len > 0 && !rpc_ipc_write_all(json, len))) {
        rpc_ipc_close();
        return false;
    }
    return true;
}

static void rpc_ipc_drain(void) {
    if (!rpc_ipc_connected()) return;
    for (int iter = 0; iter < 8; iter++) {
#ifdef _WIN32
        DWORD avail = 0;
        if (!PeekNamedPipe(gIpcHandle, NULL, 0, NULL, &avail, NULL)) {
            rpc_ipc_close();
            return;
        }
        if (avail < 8) return;
#else
        uint8_t peekBuf[8];
        ssize_t pk = recv(gIpcFd, peekBuf, 8, MSG_PEEK | MSG_DONTWAIT);
        if (pk == 0) { rpc_ipc_close(); return; }
        if (pk < 8) {
            if (pk < 0 && errno != EAGAIN && errno != EWOULDBLOCK) rpc_ipc_close();
            return;
        }
#endif
        uint8_t hdr[8];
        if (!rpc_ipc_read_all(hdr, 8)) { rpc_ipc_close(); return; }
        uint32_t op = (uint32_t)hdr[0] | ((uint32_t)hdr[1] << 8) | ((uint32_t)hdr[2] << 16) | ((uint32_t)hdr[3] << 24);
        uint32_t len = (uint32_t)hdr[4] | ((uint32_t)hdr[5] << 8) | ((uint32_t)hdr[6] << 16) | ((uint32_t)hdr[7] << 24);
        if (len > 65536) { rpc_ipc_close(); return; }
        char* body = (char*)malloc((size_t)len + 1);
        if (!body) { rpc_ipc_close(); return; }
        if (len > 0 && !rpc_ipc_read_all(body, len)) {
            free(body);
            rpc_ipc_close();
            return;
        }
        body[len] = '\0';
        if (op == 2) {
            free(body);
            rpc_ipc_close();
            return;
        } else if (op == 3) {
            rpc_ipc_send_frame(4, body);
        } else if (op == 1) {
            rpc_log_error_response(body, len);
        }
        free(body);
    }
}

static bool rpc_ipc_connect(void) {
    if (rpc_ipc_connected()) return true;
#ifdef _WIN32
    for (int i = 0; i < 10; i++) {
        char pipeName[64];
        snprintf(pipeName, sizeof(pipeName), "\\\\.\\pipe\\discord-ipc-%d", i);
        HANDLE h = CreateFileA(pipeName, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD mode = PIPE_READMODE_BYTE;
            SetNamedPipeHandleState(h, &mode, NULL, NULL);
            gIpcHandle = h;
            break;
        }
    }
#else
    const char* bases[4];
    bases[0] = getenv("XDG_RUNTIME_DIR");
    bases[1] = getenv("TMPDIR");
    bases[2] = getenv("TMP");
    bases[3] = "/tmp";
    for (int b = 0; b < 4 && gIpcFd < 0; b++) {
        if (!bases[b] || !bases[b][0]) continue;
        for (int i = 0; i < 10 && gIpcFd < 0; i++) {
            int fd = socket(AF_UNIX, SOCK_STREAM, 0);
            if (fd < 0) continue;
            struct sockaddr_un addr;
            memset(&addr, 0, sizeof(addr));
            addr.sun_family = AF_UNIX;
            snprintf(addr.sun_path, sizeof(addr.sun_path), "%s/discord-ipc-%d", bases[b], i);
            if (connect(fd, (struct sockaddr*)&addr, sizeof(addr)) == 0) {
                gIpcFd = fd;
            } else {
                close(fd);
            }
        }
    }
#endif
    if (!rpc_ipc_connected()) return false;

    char hs[128];
    snprintf(hs, sizeof(hs), "{\"v\":1,\"client_id\":\"%s\"}", DISCORD_CLIENT_ID);
    if (!rpc_ipc_send_frame(0, hs)) return false;

    for (int w = 0; w < 20 && gRpcRun && rpc_ipc_connected(); w++) {
        platform_sleep_ms(25);
        rpc_ipc_drain();
    }
    return rpc_ipc_connected();
}

static void json_escape_clamp(const char* src, char* dst, size_t dstSz, size_t maxRawBytes, bool minTwo) {
    if (!dst || dstSz == 0) return;
    char clean[256];
    copy_str_safe(clean, sizeof(clean), src ? src : "");
    size_t cl = strlen(clean);
    if (cl > maxRawBytes) {
        cl = maxRawBytes;
        while (cl > 0 && ((unsigned char)clean[cl] & 0xC0) == 0x80) cl--;
        clean[cl] = '\0';
    }
    if (minTwo && cl == 1 && cl + 2 < sizeof(clean)) {
        clean[1] = ' ';
        clean[2] = '\0';
    }
    size_t o = 0;
    for (size_t i = 0; clean[i] != '\0' && o + 2 < dstSz; i++) {
        unsigned char c = (unsigned char)clean[i];
        if (c == '"' || c == '\\') {
            if (o + 3 >= dstSz) break;
            dst[o++] = '\\';
            dst[o++] = (char)c;
        } else if (c < 0x20) {
            dst[o++] = ' ';
        } else {
            dst[o++] = (char)c;
        }
    }
    dst[o] = '\0';
}

static bool is_unknown_tag(const char* s, const char* unknownWord) {
    if (!s || s[0] == '\0') return true;
    if (strcmp(s, "-") == 0) return true;
    if (unknownWord && strcmp(s, unknownWord) == 0) return true;
    return false;
}

static const char* rpc_json_skip_string(const char* p, const char* end) {
    if (p >= end || *p != '"') return NULL;
    for (p++; p < end; p++) {
        if (*p == '\\') {
            if (++p >= end) return NULL;
        } else if (*p == '"') {
            return p + 1;
        }
    }
    return NULL;
}

static const char* rpc_json_skip_value(const char* p, const char* end) {
    if (p >= end) return NULL;
    if (*p == '"') return rpc_json_skip_string(p, end);
    if (*p == '{' || *p == '[') {
        int depth = 0;
        for (; p < end; p++) {
            if (*p == '"') {
                const char* after = rpc_json_skip_string(p, end);
                if (!after) return NULL;
                p = after - 1;
            } else if (*p == '{' || *p == '[') {
                depth++;
            } else if (*p == '}' || *p == ']') {
                if (--depth == 0) return p + 1;
            }
        }
        return NULL;
    }
    while (p < end && *p != ',' && *p != '}' && *p != ']' && !isspace((unsigned char)*p)) p++;
    return p;
}

static const char* rpc_json_object_member(const char* object, const char* objectEnd, const char* name) {
    while (object < objectEnd && isspace((unsigned char)*object)) object++;
    if (object >= objectEnd || *object != '{') return NULL;
    const char* p = object + 1;
    size_t nameLen = strlen(name);
    while (p < objectEnd) {
        while (p < objectEnd && (isspace((unsigned char)*p) || *p == ',')) p++;
        if (p >= objectEnd || *p == '}') return NULL;
        const char* keyEnd = rpc_json_skip_string(p, objectEnd);
        if (!keyEnd) return NULL;
        bool matches = (size_t)(keyEnd - p) == nameLen + 2 && memcmp(p + 1, name, nameLen) == 0;
        p = keyEnd;
        while (p < objectEnd && isspace((unsigned char)*p)) p++;
        if (p >= objectEnd || *p++ != ':') return NULL;
        while (p < objectEnd && isspace((unsigned char)*p)) p++;
        const char* value = p;
        const char* valueEnd = rpc_json_skip_value(value, objectEnd);
        if (!valueEnd) return NULL;
        if (matches) return value;
        p = valueEnd;
    }
    return NULL;
}

static bool rpc_json_append_utf8(char* out, size_t outSz, size_t* length, unsigned int cp) {
    unsigned char bytes[4];
    size_t count;
    if (cp <= 0x7F) {
        bytes[0] = (unsigned char)cp;
        count = 1;
    } else if (cp <= 0x7FF) {
        bytes[0] = (unsigned char)(0xC0 | (cp >> 6));
        bytes[1] = (unsigned char)(0x80 | (cp & 0x3F));
        count = 2;
    } else if (cp <= 0xFFFF) {
        bytes[0] = (unsigned char)(0xE0 | (cp >> 12));
        bytes[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        bytes[2] = (unsigned char)(0x80 | (cp & 0x3F));
        count = 3;
    } else if (cp <= 0x10FFFF) {
        bytes[0] = (unsigned char)(0xF0 | (cp >> 18));
        bytes[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
        bytes[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        bytes[3] = (unsigned char)(0x80 | (cp & 0x3F));
        count = 4;
    } else {
        return false;
    }
    if (*length + count >= outSz) return false;
    memcpy(out + *length, bytes, count);
    *length += count;
    return true;
}

static bool rpc_json_get_string(const char* object, const char* objectEnd, const char* name,
                                char* out, size_t outSz) {
    const char* value = rpc_json_object_member(object, objectEnd, name);
    if (!value || value >= objectEnd || *value != '"' || !out || outSz == 0) return false;
    size_t length = 0;
    const char* p = value + 1;
    while (p < objectEnd && *p != '"') {
        if (*p != '\\') {
            if ((unsigned char)*p < 0x20 || length + 1 >= outSz) return false;
            out[length++] = *p++;
            continue;
        }
        p++;
        if (p >= objectEnd) return false;
        char escaped = *p++;
        if (escaped == '"' || escaped == '\\' || escaped == '/') {
            if (length + 1 >= outSz) return false;
            out[length++] = escaped;
        } else if (escaped == 'n' || escaped == 'r' || escaped == 't' ||
                   escaped == 'b' || escaped == 'f') {
            if (length + 1 >= outSz) return false;
            out[length++] = (escaped == 'n') ? '\n' : ((escaped == 'r') ? '\r' :
                              ((escaped == 't') ? '\t' : ((escaped == 'b') ? '\b' : '\f')));
        } else if (escaped == 'u') {
            if (objectEnd - p < 4) return false;
            unsigned int cp = 0;
            for (int i = 0; i < 4; i++) {
                char c = p[i];
                int digit = (c >= '0' && c <= '9') ? c - '0' :
                            ((c >= 'a' && c <= 'f') ? c - 'a' + 10 :
                             ((c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1));
                if (digit < 0) return false;
                cp = (cp << 4) | (unsigned int)digit;
            }
            p += 4;
            if (cp >= 0xD800 && cp <= 0xDBFF && objectEnd - p >= 6 && p[0] == '\\' && p[1] == 'u') {
                unsigned int low = 0;
                bool validLow = true;
                for (int i = 0; i < 4; i++) {
                    char c = p[i + 2];
                    int digit = (c >= '0' && c <= '9') ? c - '0' :
                                ((c >= 'a' && c <= 'f') ? c - 'a' + 10 :
                                 ((c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1));
                    if (digit < 0) { validLow = false; break; }
                    low = (low << 4) | (unsigned int)digit;
                }
                if (validLow && low >= 0xDC00 && low <= 0xDFFF) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    p += 6;
                } else {
                    cp = 0xFFFD;
                }
            } else if (cp >= 0xD800 && cp <= 0xDFFF) {
                cp = 0xFFFD;
            }
            if (!rpc_json_append_utf8(out, outSz, &length, cp)) return false;
        } else {
            return false;
        }
    }
    if (p >= objectEnd || *p != '"') return false;
    out[length] = '\0';
    return true;
}

static void rpc_log_error_response(const char* json, size_t len) {
    const char* end = json + len;
    char event[32], command[64] = "command", message[256] = "";
    if (!rpc_json_get_string(json, end, "evt", event, sizeof(event)) ||
        strcmp(event, "ERROR") != 0) return;

    rpc_json_get_string(json, end, "cmd", command, sizeof(command));
    const char* data = rpc_json_object_member(json, end, "data");
    const char* dataEnd = data ? rpc_json_skip_value(data, end) : NULL;
    if (data && *data == '{' && dataEnd) {
        rpc_json_get_string(data, dataEnd, "message", message, sizeof(message));
    }
    if (message[0] != '\0') {
        fprintf(stderr, "FruitTunes: Discord RPC rejected %s: %s\n", command, message);
    } else {
        fprintf(stderr, "FruitTunes: Discord RPC rejected %s\n", command);
    }
}

static void normalize_art_match(const char* src, char* out, size_t outSz) {
    size_t length = 0;
    bool pendingSpace = false;
    if (outSz == 0) return;
    for (const unsigned char* p = (const unsigned char*)src; p && *p && length + 1 < outSz; p++) {
        unsigned char c = *p;
        if (c >= 0x80 || isalnum(c)) {
            if (pendingSpace && length > 0 && length + 2 < outSz) out[length++] = ' ';
            pendingSpace = false;
            out[length++] = (c < 0x80) ? (char)tolower(c) : (char)c;
        } else {
            pendingSpace = true;
        }
    }
    out[length] = '\0';
}

static bool itunes_result_matches(const char* object, const char* objectEnd,
                                  const char* artist, const char* track) {
    char resultArtist[256], resultTrack[256];
    char normalizedArtist[512], normalizedTrack[512];
    char expectedArtist[512], expectedTrack[512];
    if (!rpc_json_get_string(object, objectEnd, "artistName", resultArtist, sizeof(resultArtist)) ||
        !rpc_json_get_string(object, objectEnd, "trackName", resultTrack, sizeof(resultTrack))) return false;
    normalize_art_match(resultArtist, normalizedArtist, sizeof(normalizedArtist));
    normalize_art_match(resultTrack, normalizedTrack, sizeof(normalizedTrack));
    normalize_art_match(artist, expectedArtist, sizeof(expectedArtist));
    normalize_art_match(track, expectedTrack, sizeof(expectedTrack));
    return expectedArtist[0] && expectedTrack[0] &&
           strcmp(expectedArtist, normalizedArtist) == 0 &&
           strcmp(expectedTrack, normalizedTrack) == 0;
}

static bool extract_itunes_artwork(const char* object, const char* objectEnd, char* out, size_t outSz) {
    char raw[384];
    if (!rpc_json_get_string(object, objectEnd, "artworkUrl100", raw, sizeof(raw)) &&
        !rpc_json_get_string(object, objectEnd, "artworkUrl60", raw, sizeof(raw))) return false;
    if (strncmp(raw, "https://", 8) != 0) return false;

    const char* sizePos = strstr(raw, "100x100bb");
    if (!sizePos) sizePos = strstr(raw, "60x60bb");
    if (sizePos) {
        size_t prefixLen = (size_t)(sizePos - raw);
        const char* suffix = sizePos + ((sizePos[0] == '1') ? 9 : 7);
        snprintf(out, outSz, "%.*s512x512bb%s", (int)prefixLen, raw, suffix);
    } else {
        copy_str_safe(out, outSz, raw);
    }
    return out[0] != '\0';
}

static bool extract_matching_itunes_art(const char* json, const char* artist,
                                        const char* track, char* outUrl, size_t outSz) {
    if (!json || !outUrl || outSz == 0) return false;
    const char* end = json + strlen(json);
    const char* results = rpc_json_object_member(json, end, "results");
    if (!results || *results != '[') return false;
    const char* p = results + 1;
    while (p < end) {
        while (p < end && (isspace((unsigned char)*p) || *p == ',')) p++;
        if (p >= end || *p == ']') break;
        const char* objectEnd = rpc_json_skip_value(p, end);
        if (!objectEnd) return false;
        if (*p == '{') {
            if (itunes_result_matches(p, objectEnd, artist, track) &&
                extract_itunes_artwork(p, objectEnd, outUrl, outSz)) return true;
        }
        p = objectEnd;
    }
    return false;
}

static bool query_itunes_art(const char* queryTerm, const char* artist, const char* track,
                             char* outUrl, size_t outSz) {
    if (!queryTerm || queryTerm[0] == '\0') return false;
    char enc[512];
    url_encode_stuff(queryTerm, enc, sizeof(enc));
    char url[768];
    snprintf(url, sizeof(url), "https://itunes.apple.com/search?term=%s&entity=song&limit=25", enc);
    int status = 0;
    size_t len = 0;
    char* body = platform_http_get_status(url, &status, &len);
    bool ok = false;
    if (body) {
        if (status == 200 && len > 0) {
            ok = extract_matching_itunes_art(body, artist, track, outUrl, outSz);
        }
        free(body);
    }
    return ok;
}

static bool extract_json_https_url_key(const char* json, const char* key, char* out, size_t outSz) {
    if (!json || !key || !out || outSz == 0) return false;
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char* p = strstr(json, pat);
    while (p) {
        p = strchr(p + strlen(pat), ':');
        if (!p) return false;
        p++;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '"') {
            p++;
            char raw[384];
            size_t i = 0;
            while (*p && *p != '"' && i + 1 < sizeof(raw)) {
                if (*p == '\\' && p[1] == '/') {
                    raw[i++] = '/';
                    p += 2;
                } else {
                    raw[i++] = *p++;
                }
            }
            raw[i] = '\0';
            if (strncmp(raw, "https://", 8) == 0 && !strstr(raw, "2a96cbd8b46e442fc41c2b86b821562f")) {
                copy_str_safe(out, outSz, raw);
                return true;
            }
        }
        p = strstr(p, pat);
    }
    return false;
}

static bool extract_lastfm_image_url(const char* json, char* out, size_t outSz) {
    if (!json || !out || outSz == 0) return false;
    static const char* const sizes[4] = { "\"size\":\"mega\"", "\"size\":\"extralarge\"", "\"size\":\"large\"", "\"size\":\"medium\"" };
    for (int s = 0; s < 4; s++) {
        const char* pos = strstr(json, sizes[s]);
        if (pos) {
            const char* back = (pos - json > 260) ? (pos - 260) : json;
            const char* txt = NULL;
            const char* scan = back;
            while ((scan = strstr(scan, "\"#text\"")) != NULL && scan < pos) {
                txt = scan;
                scan += 7;
            }
            if (txt && extract_json_https_url_key(txt, "#text", out, outSz)) return true;
        }
    }
    return extract_json_https_url_key(json, "image", out, outSz) ||
           extract_json_https_url_key(json, "cover", out, outSz) ||
           extract_json_https_url_key(json, "#text", out, outSz);
}

static void load_lfm_api_key(char* out, size_t outSz) {
    if (!out || outSz == 0) return;
    out[0] = '\0';
    char p[1152];
    glue_dir_path(p, sizeof(p), appDataDir, "lastfm.cfg");
    FILE* f = fopen(p, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (strncmp(line, "apikey=", 7) == 0 && line[7] != '\0') {
            copy_str_safe(out, outSz, line + 7);
            break;
        }
    }
    fclose(f);
}

static bool query_lastfm_art(const char* artist, const char* track, char* outUrl, size_t outSz) {
    char encArtist[384], encTrack[384];
    url_encode_stuff(artist ? artist : "", encArtist, sizeof(encArtist));
    url_encode_stuff(track ? track : "", encTrack, sizeof(encTrack));

    char apiKey[128];
    load_lfm_api_key(apiKey, sizeof(apiKey));
    if (apiKey[0] != '\0' && artist && artist[0] != '\0' && track && track[0] != '\0') {
        char encKey[256];
        url_encode_stuff(apiKey, encKey, sizeof(encKey));
        char url[1280];
        snprintf(url, sizeof(url),
                 "https://ws.audioscrobbler.com/2.0/?method=track.getinfo&api_key=%s&artist=%s&track=%s&format=json",
                 encKey, encArtist, encTrack);
        int st = 0; size_t bl = 0;
        char* body = platform_http_get_status(url, &st, &bl);
        if (body) {
            bool ok = (st == 200 && bl > 0 && extract_lastfm_image_url(body, outUrl, outSz));
            free(body);
            if (ok) return true;
        }
    }

    char wUrl[1024];
    snprintf(wUrl, sizeof(wUrl), "%s/lastfm/album?artist=%s&track=%s",
             LASTFM_WORKER_BASE, encArtist, encTrack);
    int st = 0; size_t bl = 0;
    char* body = platform_http_get_status(wUrl, &st, &bl);
    if (body) {
        bool ok = (st == 200 && bl > 0 && extract_lastfm_image_url(body, outUrl, outSz));
        free(body);
        if (ok) return true;
    }
    return false;
}

static bool find_art_cache(const char* key, char* outUrl, size_t outSz) {
    for (int i = 0; i < gArtCacheCount; i++) {
        if (strcmp(gArtCache[i].key, key) == 0) {
            if (strcmp(gArtCache[i].url, "placeholder") == 0 &&
                platform_get_time_ms() - gArtCache[i].cachedAtMs >= RPC_ART_RETRY_MS) {
                return false;
            }
            copy_str_safe(outUrl, outSz, gArtCache[i].url);
            return true;
        }
    }
    return false;
}

static void store_art_cache(const char* key, const char* url) {
    for (int i = 0; i < gArtCacheCount; i++) {
        if (strcmp(gArtCache[i].key, key) == 0) {
            copy_str_safe(gArtCache[i].url, sizeof(gArtCache[i].url), url);
            gArtCache[i].cachedAtMs = platform_get_time_ms();
            return;
        }
    }

    int slot = gArtCacheNext;
    gArtCacheNext = (gArtCacheNext + 1) % RPC_ART_CACHE_MAX;
    if (gArtCacheCount < RPC_ART_CACHE_MAX) gArtCacheCount++;
    copy_str_safe(gArtCache[slot].key, sizeof(gArtCache[slot].key), key);
    copy_str_safe(gArtCache[slot].url, sizeof(gArtCache[slot].url), url);
    gArtCache[slot].cachedAtMs = platform_get_time_ms();
}

static void resolve_cover_url(const RpcSnapshot* snap, char* outUrl, size_t outSz) {
    char key[320];
    snprintf(key, sizeof(key), "%s|%s|%s", snap->artist, snap->album, snap->title);
    if (find_art_cache(key, outUrl, outSz)) return;

    char found[384] = "";
    bool hasArtist = !is_unknown_tag(snap->artist, "Unknown Artist");
    bool hasTitle = !is_unknown_tag(snap->title, "Unknown Song");

    if (hasArtist && hasTitle) {
        char q[320];
        snprintf(q, sizeof(q), "%s %s", snap->artist, snap->title);
        query_itunes_art(q, snap->artist, snap->title, found, sizeof(found));
    }
    if (found[0] == '\0' && hasArtist && hasTitle) {
        query_lastfm_art(snap->artist, snap->title, found, sizeof(found));
    }
    if (found[0] == '\0') copy_str_safe(found, sizeof(found), "placeholder");
    store_art_cache(key, found);
    copy_str_safe(outUrl, outSz, found);
}

static bool send_clear_activity(uint32_t nonce) {
    char payload[256];
    snprintf(payload, sizeof(payload),
             "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":%u,\"activity\":null},\"nonce\":\"frtn-%u\"}",
             get_self_pid(), nonce);
    return rpc_ipc_send_frame(1, payload);
}

static bool send_song_activity(const RpcSnapshot* snap, const char* coverImg, uint32_t nonce, int64_t* outStartMs) {
    char detailsEsc[256];
    char stateRaw[256];
    char stateEsc[256];
    char largeTextEsc[256];
    char imgEsc[512];

    const char* titleUse = (!is_unknown_tag(snap->title, "Unknown Song")) ? snap->title : "Fruit-Tunes!";
    bool hasArtist = !is_unknown_tag(snap->artist, "Unknown Artist");
    bool hasAlbum = !is_unknown_tag(snap->album, "Unknown Album");

    if (snap->isRemote) {
        if (hasArtist) {
            snprintf(stateRaw, sizeof(stateRaw), snap->paused ? "%s - on %s (paused)" : "%s - on %s",
                     snap->artist, snap->deviceName);
        } else {
            snprintf(stateRaw, sizeof(stateRaw), snap->paused ? "on %s (paused)" : "on %s", snap->deviceName);
        }
    } else {
        if (hasArtist) {
            snprintf(stateRaw, sizeof(stateRaw), snap->paused ? "%s (paused)" : "%s", snap->artist);
        } else {
            copy_str_safe(stateRaw, sizeof(stateRaw), snap->paused ? "paused" : "Fruit-Tunes!");
        }
    }

    const char* albumUse = hasAlbum ? snap->album : (snap->isRemote ? snap->deviceName : "Fruit-Tunes!");
    const char* imgUse = (coverImg && coverImg[0] != '\0') ? coverImg : "placeholder";

    json_escape_clamp(titleUse, detailsEsc, sizeof(detailsEsc), 120, true);
    json_escape_clamp(stateRaw, stateEsc, sizeof(stateEsc), 120, true);
    json_escape_clamp(albumUse, largeTextEsc, sizeof(largeTextEsc), 120, true);
    json_escape_clamp(imgUse, imgEsc, sizeof(imgEsc), 255, false);

    char tsBuf[128] = "";
    int64_t startMs = 0;
    if (!snap->paused && snap->duration > 1.0f) {
        int64_t nowMs = get_unix_time_ms();
        float cur = snap->curTime;
        if (cur < 0.0f) cur = 0.0f;
        if (cur > snap->duration) cur = snap->duration;
        startMs = nowMs - (int64_t)(cur * 1000.0);
        int64_t endMs = startMs + (int64_t)(snap->duration * 1000.0);
        snprintf(tsBuf, sizeof(tsBuf), ",\"timestamps\":{\"start\":%lld,\"end\":%lld}",
                 (long long)startMs, (long long)endMs);
    }
    if (outStartMs) *outStartMs = startMs;

    char payload[1792];
    snprintf(payload, sizeof(payload),
             "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":%u,\"activity\":{"
             "\"type\":2,\"details\":\"%s\",\"state\":\"%s\"%s,"
             "\"assets\":{\"large_image\":\"%s\",\"large_text\":\"%s\"}"
             "}},\"nonce\":\"frtn-%u\"}",
             get_self_pid(), detailsEsc, stateEsc, tsBuf, imgEsc, largeTextEsc, nonce);
    return rpc_ipc_send_frame(1, payload);
}

static void rpc_worker_loop(void) {
    uint32_t nonce = 1;
    uint64_t lastReconnectMs = 0;
    uint64_t lastSendMs = 0;
    bool hasSentActivity = false;
    bool lastSentActive = false;
    bool lastSentPaused = false;
    bool lastSentRemote = false;
    char lastSentKey[360] = "";
    char lastSentImg[384] = "";
    int64_t lastSentStartMs = 0;
    float lastSentDur = 0.0f;

    while (gRpcRun) {
        RpcSnapshot snap;
        rpc_lock();
        snap = gSharedSnap;
        rpc_unlock();

        if (!snap.enabled) {
            if (rpc_ipc_connected()) {
                if (hasSentActivity) {
                    send_clear_activity(nonce++);
                    hasSentActivity = false;
                }
                rpc_ipc_close();
            }
            lastSentKey[0] = '\0';
            lastSentImg[0] = '\0';
            lastSentActive = false;
            platform_sleep_ms(200);
            continue;
        }

        uint64_t nowMonotonic = platform_get_time_ms();
        if (!rpc_ipc_connected()) {
            if (nowMonotonic - lastReconnectMs >= 4000) {
                lastReconnectMs = nowMonotonic;
                if (rpc_ipc_connect()) {
                    hasSentActivity = false;
                    lastSentKey[0] = '\0';
                    lastSentImg[0] = '\0';
                    lastSentActive = false;
                }
            }
            platform_sleep_ms(200);
            continue;
        }

        rpc_ipc_drain();
        if (!rpc_ipc_connected()) {
            platform_sleep_ms(200);
            continue;
        }

        if (!snap.active) {
            if (hasSentActivity) {
                if (send_clear_activity(nonce++)) {
                    hasSentActivity = false;
                    lastSentActive = false;
                    lastSentKey[0] = '\0';
                    lastSentImg[0] = '\0';
                }
            }
            platform_sleep_ms(200);
            continue;
        }

        char trackKey[360];
        snprintf(trackKey, sizeof(trackKey), "%d|%s|%s|%s|%s",
                 snap.isRemote ? 1 : 0, snap.deviceName, snap.artist, snap.album, snap.title);

        char artKey[320];
        snprintf(artKey, sizeof(artKey), "%s|%s|%s", snap.artist, snap.album, snap.title);
        char coverUrl[384] = "placeholder";
        bool artCached = find_art_cache(artKey, coverUrl, sizeof(coverUrl));

        int64_t curStartMs = 0;
        if (!snap.paused && snap.duration > 1.0f) {
            curStartMs = get_unix_time_ms() - (int64_t)(snap.curTime * 1000.0);
        }
        int64_t drift = curStartMs - lastSentStartMs;
        if (drift < 0) drift = -drift;

        bool trackChanged = (!lastSentActive || strcmp(trackKey, lastSentKey) != 0);
        bool stateChanged = (snap.paused != lastSentPaused || snap.isRemote != lastSentRemote);
        bool imgChanged = (strcmp(coverUrl, lastSentImg) != 0);
        bool timeShifted = (!snap.paused && snap.duration > 1.0f && (drift > 2500 || fabsf(snap.duration - lastSentDur) > 1.5f));

        if (trackChanged || stateChanged || imgChanged || (timeShifted && nowMonotonic - lastSendMs >= 650)) {
            int64_t sentStart = 0;
            if (send_song_activity(&snap, coverUrl, nonce++, &sentStart)) {
                hasSentActivity = true;
                lastSentActive = true;
                lastSentPaused = snap.paused;
                lastSentRemote = snap.isRemote;
                copy_str_safe(lastSentKey, sizeof(lastSentKey), trackKey);
                copy_str_safe(lastSentImg, sizeof(lastSentImg), coverUrl);
                lastSentStartMs = sentStart;
                lastSentDur = snap.duration;
                lastSendMs = nowMonotonic;
            }
        }

        if (!artCached && gRpcRun && rpc_ipc_connected()) {
            char resolved[384] = "placeholder";
            resolve_cover_url(&snap, resolved, sizeof(resolved));
            if (strcmp(resolved, lastSentImg) != 0 && gRpcRun && rpc_ipc_connected()) {
                RpcSnapshot fresh;
                rpc_lock();
                fresh = gSharedSnap;
                rpc_unlock();
                if (fresh.enabled && fresh.active) {
                    char freshArtKey[320];
                    snprintf(freshArtKey, sizeof(freshArtKey), "%s|%s|%s", fresh.artist, fresh.album, fresh.title);
                    if (strcmp(freshArtKey, artKey) == 0) {
                        int64_t sentStart = 0;
                        if (send_song_activity(&fresh, resolved, nonce++, &sentStart)) {
                            copy_str_safe(lastSentImg, sizeof(lastSentImg), resolved);
                            lastSentStartMs = sentStart;
                            lastSentDur = fresh.duration;
                            lastSendMs = platform_get_time_ms();
                        }
                    }
                }
            }
        }

        platform_sleep_ms(180);
    }

    if (rpc_ipc_connected()) {
        if (hasSentActivity) send_clear_activity(nonce++);
        rpc_ipc_close();
    }
}

#ifdef _WIN32
static DWORD WINAPI rpc_thread_proc(LPVOID arg) {
    (void)arg;
    rpc_worker_loop();
    return 0;
}
#else
static void* rpc_thread_proc(void* arg) {
    (void)arg;
    rpc_worker_loop();
    return NULL;
}
#endif

void wake_up_discord_rpc(void) {
    memset(&gSharedSnap, 0, sizeof(gSharedSnap));
    gRpcRun = true;
    gRpcPollAccum = 0.0f;
#ifdef _WIN32
    if (!gRpcLockReady) {
        InitializeCriticalSection(&gRpcLock);
        gRpcLockReady = true;
    }
    gRpcThread = CreateThread(NULL, 0, rpc_thread_proc, NULL, 0, NULL);
#else
    gRpcLockReady = true;
    if (pthread_create(&gRpcThread, NULL, rpc_thread_proc, NULL) == 0) gRpcThreadStarted = true;
#endif
}

void kill_discord_rpc(void) {
    gRpcRun = false;
#ifdef _WIN32
    if (gRpcThread) {
        WaitForSingleObject(gRpcThread, 2500);
        CloseHandle(gRpcThread);
        gRpcThread = NULL;
    }
    if (gRpcLockReady) {
        DeleteCriticalSection(&gRpcLock);
        gRpcLockReady = false;
    }
#else
    if (gRpcThreadStarted) {
        pthread_join(gRpcThread, NULL);
        gRpcThreadStarted = false;
    }
#endif
}

void tick_discord_rpc(float dt) {
    gRpcPollAccum += dt;
    if (gRpcPollAccum < 0.20f) return;
    gRpcPollAccum = 0.0f;

    RpcSnapshot snap;
    memset(&snap, 0, sizeof(snap));
    snap.enabled = discordRpcEnabled;

    if (discordRpcEnabled) {
        if (lanControlRemote && lanPeerPlaying) {
            snap.active = true;
            snap.playing = true;
            snap.paused = lanPeerPaused;
            snap.isRemote = true;
            copy_str_safe(snap.title, sizeof(snap.title), lanRemoteTitle);
            copy_str_safe(snap.artist, sizeof(snap.artist), lanRemoteArtist);
            copy_str_safe(snap.album, sizeof(snap.album), lanRemoteAlbum);
            const char* rName = (activeRemoteIdx >= 0 && activeRemoteIdx < pairedDeviceCount)
                              ? pairedDevices[activeRemoteIdx].name : "Nintendo 3DS";
            copy_str_safe(snap.deviceName, sizeof(snap.deviceName), rName);
            snap.curTime = lanRemoteTime;
            snap.duration = lanRemoteDuration;
        } else if (isPlaying) {
            snap.active = true;
            snap.playing = true;
            snap.paused = isPaused;
            snap.isRemote = false;
            copy_str_safe(snap.title, sizeof(snap.title), currentTrackTitle);
            copy_str_safe(snap.artist, sizeof(snap.artist), currentTrackArtist);
            copy_str_safe(snap.album, sizeof(snap.album), currentTrackAlbum);
            copy_str_safe(snap.deviceName, sizeof(snap.deviceName), myDeviceName);
            snap.curTime = songTime;
            snap.duration = songDuration;
        }
    }
    snap.seq = ++gRpcSeqCounter;

    rpc_lock();
    gSharedSnap = snap;
    rpc_unlock();
}
