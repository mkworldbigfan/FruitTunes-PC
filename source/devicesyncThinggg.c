#include "app_state.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET SockFd;
#define INVALID_SOCK INVALID_SOCKET
#define CLOSE_SOCK(s) closesocket(s)
static CRITICAL_SECTION gLanLock;
static HANDLE gLanThread = NULL;
static HANDLE gUploadThread = NULL;
static HANDLE gDownloadThread = NULL;
static bool gWsaReady = false;
#define strcasecmp _stricmp
#else
#include <pthread.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <strings.h>
typedef int SockFd;
#define INVALID_SOCK (-1)
#define CLOSE_SOCK(s) close(s)
static pthread_mutex_t gLanLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t gLanThread;
static pthread_t gUploadThread;
static pthread_t gDownloadThread;
static bool gLanThreadStarted = false;
static bool gUploadThreadStarted = false;
static bool gDownloadThreadStarted = false;
#endif

#define LAN_DISC_PORT     41234
#define LAN_CTRL_PORT     41235
#define LAN_CMD_Q_LEN     32
#define LAN_COV_CHUNKS    32
#define LAN_COV_CHUNK_SZ  256
#define LAN_COV_HDR_SZ    26
#define LAN_TX_BUF_SZ     16384

FrImage lanCoverImg = { 0, 0, NULL };
FrImage lanCoverBlurImg = { 0, 0, NULL };
bool hasLanCoverImg = false;

volatile bool lanTxActive = false;
volatile bool lanTxIsUpload = false;
volatile float lanTxProgress = 0.0f;
bool lanTxShowCover = false;
FrImage lanTxCoverImg = { 0, 0, NULL };
FrImage lanTxCoverBlurImg = { 0, 0, NULL };
bool hasLanTxCoverImg = false;
char lanTxTitle[128] = "";
char lanTxArtist[128] = "";
char lanTxAlbum[128] = "";

typedef struct {
    bool playing;
    bool paused;
    float curTime;
    float duration;
    float volume;
    bool repeat;
    bool shuffle;
    float bpm;
    uint32_t covRev;
    uint8_t visFlags;
    char title[256];
    char artist[256];
    char album[256];
    char fileName[128];
} LanSnapshot;

typedef struct {
    char id[16];
    char ip[40];
    int port;
    char cmd[256];
} OutCmd;

static volatile bool gLanRun = false;
static int myCtrlPort = LAN_CTRL_PORT;
static LanSnapshot localSnap;
static LanSnapshot remoteSnap;
static char lanRemoteFile[128] = "";
static bool remoteSnapDirty = false;
static uint64_t localOverrideUntilMs = 0;

static uint16_t localCover565[64 * 64];
static uint32_t localCoverCachedRev = 0;

static uint32_t remoteCovRev = 0;
static uint32_t fetchedCovRev = 0;
static uint16_t downloadedCov565[64 * 64];
static uint16_t rxCovBuf[64 * 64];
static uint16_t txCovTmp[64 * 64];
static uint32_t rxCovRev = 0;
static uint32_t rxCovMask = 0;
static int rxCovBatch = 0;
static uint64_t nextCovReqMs = 0;
static volatile bool downloadedCovReady = false;
static volatile bool clearLanCoverRequested = false;
static volatile bool forceStatePush = false;

static volatile bool gUploadBusy = false;
static volatile bool gDownloadBusy = false;
static volatile bool gDownloadCancel = false;
static volatile bool pendingTxCovReady = false;
static uint16_t pendingTxCov565[64 * 64];
static float lanTxHoldTimer = 0.0f;
static volatile bool lanTxDoneNotice = false;
static volatile bool lanTxAutoPlayPending = false;
static char lanTxSavedLabel[96] = "";
static char lanTxSavedDir[1088] = "";
static char lanTxSavedFile[160] = "";
static char lanTxSavedFullPath[1280] = "";
static char gLastMatchedFile[128] = "";
static char gLastMatchedTitle[96] = "";

static OutCmd outCmdQ[LAN_CMD_Q_LEN];
static int outCmdHead = 0, outCmdTail = 0;
static char inCmdQ[LAN_CMD_Q_LEN][256];
static int inCmdHead = 0, inCmdTail = 0;

static void lan_lock(void) {
#ifdef _WIN32
    EnterCriticalSection(&gLanLock);
#else
    pthread_mutex_lock(&gLanLock);
#endif
}

static void lan_unlock(void) {
#ifdef _WIN32
    LeaveCriticalSection(&gLanLock);
#else
    pthread_mutex_unlock(&gLanLock);
#endif
}

static void set_nonblock_sock(SockFd s) {
#ifdef _WIN32
    u_long mode = 1;
    ioctlsocket(s, FIONBIO, &mode);
#else
    int flags = fcntl(s, F_GETFL, 0);
    if (flags >= 0) fcntl(s, F_SETFL, flags | O_NONBLOCK);
#endif
    int bufSize = LAN_TX_BUF_SZ;
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char*)&bufSize, sizeof(bufSize));
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, (const char*)&bufSize, sizeof(bufSize));
    int noDelay = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&noDelay, sizeof(noDelay));
}

static int split_pipe_fields(char* buf, char** outFields, int maxFields) {
    int n = 0;
    char* p = buf;
    while (n < maxFields) {
        outFields[n++] = p;
        char* b = strchr(p, '|');
        if (!b) break;
        *b = '\0';
        p = b + 1;
    }
    return n;
}

static const char* dev_type_str(FrDeviceType t) {
    if (t == DEV_TYPE_3DS) return "3DS";
    if (t == DEV_TYPE_PC) return "PC";
    if (t == DEV_TYPE_WII) return "WII";
    return "PHONE";
}

static FrDeviceType parse_dev_type(const char* s) {
    if (!s) return DEV_TYPE_PC;
    if (strcasecmp(s, "3DS") == 0) return DEV_TYPE_3DS;
    if (strcasecmp(s, "WII") == 0) return DEV_TYPE_WII;
    if (strcasecmp(s, "PHONE") == 0) return DEV_TYPE_PHONE;
    return DEV_TYPE_PC;
}

static void clean_pipe_str(const char* src, char* dst, size_t dstSize) {
    if (!dst || dstSize == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t j = 0;
    for (size_t i = 0; src[i] != '\0' && j + 1 < dstSize; i++) {
        char c = src[i];
        if (c == '|' || c == '\r' || c == '\n') c = ' ';
        dst[j++] = c;
    }
    dst[j] = '\0';
}

static void save_self_dev_cfg(void) {
    char p[1152];
    glue_dir_path(p, sizeof(p), appDataDir, "device.cfg");
    FILE* f = fopen(p, "w");
    if (!f) return;
    fprintf(f, "id=%s\nname=%s\n", myDeviceId, myDeviceName);
    fclose(f);
}

static void load_self_dev_cfg(void) {
    myDeviceId[0] = '\0';
    copy_str_safe(myDeviceName, sizeof(myDeviceName), "my PC");
#ifdef _WIN32
    char host[64] = "";
    DWORD hlen = sizeof(host);
    if (GetComputerNameA(host, &hlen) && host[0] != '\0') copy_str_safe(myDeviceName, sizeof(myDeviceName), host);
#else
    char host[64] = "";
    if (gethostname(host, sizeof(host) - 1) == 0 && host[0] != '\0') {
        host[sizeof(host) - 1] = '\0';
        copy_str_safe(myDeviceName, sizeof(myDeviceName), host);
    }
#endif

    char p[1152];
    glue_dir_path(p, sizeof(p), appDataDir, "device.cfg");
    FILE* f = fopen(p, "r");
    if (f) {
        char line[128];
        while (fgets(line, sizeof(line), f)) {
            char* nl = strpbrk(line, "\r\n");
            if (nl) *nl = '\0';
            if (strncmp(line, "id=", 3) == 0 && line[3] != '\0') {
                copy_str_safe(myDeviceId, sizeof(myDeviceId), line + 3);
            } else if (strncmp(line, "name=", 5) == 0 && line[5] != '\0') {
                clean_pipe_str(line + 5, myDeviceName, sizeof(myDeviceName));
            }
        }
        fclose(f);
    }
    if (myDeviceId[0] == '\0') {
        uint32_t r1 = (uint32_t)rand() ^ (uint32_t)(platform_get_time_ms() & 0xFFFFFFFFu);
        uint32_t r2 = (uint32_t)rand() ^ (r1 * 2654435761u);
        snprintf(myDeviceId, sizeof(myDeviceId), "%04X%04X", (unsigned)(r1 & 0xFFFFu), (unsigned)(r2 & 0xFFFFu));
        save_self_dev_cfg();
    }
}

static void save_paired_locked(void) {
    char p[1152];
    glue_dir_path(p, sizeof(p), appDataDir, "devices.cfg");
    FILE* f = fopen(p, "w");
    if (!f) return;
    for (int i = 0; i < pairedDeviceCount; i++) {
        char cleanName[40];
        clean_pipe_str(pairedDevices[i].name, cleanName, sizeof(cleanName));
        int pt = (pairedDevices[i].port > 0) ? pairedDevices[i].port : LAN_CTRL_PORT;
        fprintf(f, "%s|%s|%s|%s|%d|%d\n",
                pairedDevices[i].id, dev_type_str(pairedDevices[i].type),
                cleanName, pairedDevices[i].ip, pairedDevices[i].customName ? 1 : 0, pt);
    }
    fclose(f);
}

static void load_paired_devices(void) {
    pairedDeviceCount = 0;
    char p[1152];
    glue_dir_path(p, sizeof(p), appDataDir, "devices.cfg");
    FILE* f = fopen(p, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f) && pairedDeviceCount < MAX_PAIRED_DEVICES) {
        char* nl = strpbrk(line, "\r\n");
        if (nl) *nl = '\0';
        char* flds[6];
        int n = split_pipe_fields(line, flds, 6);
        if (n < 4 || flds[0][0] == '\0') continue;
        FrDevice* d = &pairedDevices[pairedDeviceCount++];
        memset(d, 0, sizeof(*d));
        copy_str_safe(d->id, sizeof(d->id), flds[0]);
        d->type = parse_dev_type(flds[1]);
        copy_str_safe(d->name, sizeof(d->name), flds[2]);
        copy_str_safe(d->ip, sizeof(d->ip), flds[3]);
        d->customName = (n >= 5) ? (atoi(flds[4]) != 0) : true;
        d->port = (n >= 6 && atoi(flds[5]) > 0) ? atoi(flds[5]) : LAN_CTRL_PORT;
    }
    fclose(f);
}

static int find_dev_by_id(const FrDevice* arr, int count, const char* id) {
    for (int i = 0; i < count; i++) {
        if (strcmp(arr[i].id, id) == 0) return i;
    }
    return -1;
}

static void remove_nearby_locked(const char* id) {
    int idx = find_dev_by_id(nearbyDevices, nearbyDeviceCount, id);
    if (idx < 0) return;
    for (int i = idx; i + 1 < nearbyDeviceCount; i++) nearbyDevices[i] = nearbyDevices[i + 1];
    nearbyDeviceCount--;
}

static int upsert_paired_locked(const char* id, FrDeviceType type, const char* name, const char* ip, int port, bool markOnline, uint64_t nowMs) {
    if (!id || id[0] == '\0' || strcmp(id, myDeviceId) == 0) return -1;
    if (port <= 0) port = LAN_CTRL_PORT;
    int idx = find_dev_by_id(pairedDevices, pairedDeviceCount, id);
    bool changed = false;
    if (idx < 0) {
        if (pairedDeviceCount >= MAX_PAIRED_DEVICES) return -1;
        idx = pairedDeviceCount++;
        memset(&pairedDevices[idx], 0, sizeof(FrDevice));
        copy_str_safe(pairedDevices[idx].id, sizeof(pairedDevices[idx].id), id);
        pairedDevices[idx].type = type;
        copy_str_safe(pairedDevices[idx].name, sizeof(pairedDevices[idx].name), (name && name[0]) ? name : dev_type_str(type));
        pairedDevices[idx].port = port;
        changed = true;
    } else {
        pairedDevices[idx].type = type;
        if (pairedDevices[idx].port != port) { pairedDevices[idx].port = port; changed = true; }
        if (!pairedDevices[idx].customName && name && name[0] && strcmp(pairedDevices[idx].name, name) != 0) {
            copy_str_safe(pairedDevices[idx].name, sizeof(pairedDevices[idx].name), name);
            changed = true;
        }
    }
    if (ip && ip[0] && strcmp(pairedDevices[idx].ip, ip) != 0) {
        copy_str_safe(pairedDevices[idx].ip, sizeof(pairedDevices[idx].ip), ip);
        changed = true;
    }
    if (markOnline) {
        pairedDevices[idx].online = true;
        pairedDevices[idx].lastSeenMs = nowMs;
    }
    remove_nearby_locked(id);
    if (changed) save_paired_locked();
    return idx;
}

static void bake_state_packet(char* out, size_t outSz, bool forUdp) {
    LanSnapshot s;
    lan_lock();
    s = localSnap;
    lan_unlock();

    char t[160], a[160], al[160], fn[96];
    clean_pipe_str(s.title, t, forUdp ? 96 : sizeof(t));
    clean_pipe_str(s.artist, a, forUdp ? 80 : sizeof(a));
    clean_pipe_str(s.album, al, forUdp ? 80 : sizeof(al));
    clean_pipe_str(s.fileName, fn, sizeof(fn));

    if (forUdp) {
        snprintf(out, outSz, "FRTN_STATE|%s|%d|%d|%.2f|%.2f|%.2f|%d|%d|%.1f|%s|%s|%s|%u|%s|%u",
                 myDeviceId, s.playing ? 1 : 0, s.paused ? 1 : 0, s.curTime, s.duration,
                 s.volume, s.repeat ? 1 : 0, s.shuffle ? 1 : 0, s.bpm, t, a, al, (unsigned)s.covRev, fn, (unsigned)s.visFlags);
    } else {
        snprintf(out, outSz, "STATE|%d|%d|%.2f|%.2f|%.2f|%d|%d|%.1f|%s|%s|%s|%u|%s|%u\n",
                 s.playing ? 1 : 0, s.paused ? 1 : 0, s.curTime, s.duration,
                 s.volume, s.repeat ? 1 : 0, s.shuffle ? 1 : 0, s.bpm, t, a, al, (unsigned)s.covRev, fn, (unsigned)s.visFlags);
    }
}

static void parse_state_fields(const char* payload, uint64_t nowMs) {
    char copy[768];
    copy_str_safe(copy, sizeof(copy), payload);
    char* nl = strpbrk(copy, "\r\n");
    if (nl) *nl = '\0';

    char* f[14];
    int n = split_pipe_fields(copy, f, 14);
    if (n < 11) return;

    lan_lock();
    remoteSnap.playing  = (atoi(f[0]) != 0);
    remoteSnap.paused   = (atoi(f[1]) != 0);
    remoteSnap.curTime  = (float)atof(f[2]);
    remoteSnap.duration = (float)atof(f[3]);
    remoteSnap.volume   = (float)atof(f[4]);
    remoteSnap.repeat   = (atoi(f[5]) != 0);
    remoteSnap.shuffle  = (atoi(f[6]) != 0);
    remoteSnap.bpm      = (float)atof(f[7]);
    copy_str_safe(remoteSnap.title, sizeof(remoteSnap.title), f[8]);
    copy_str_safe(remoteSnap.artist, sizeof(remoteSnap.artist), f[9]);
    copy_str_safe(remoteSnap.album, sizeof(remoteSnap.album), f[10]);
    if (n >= 12) {
        remoteSnap.covRev = (uint32_t)strtoul(f[11], NULL, 10);
        remoteCovRev = remoteSnap.covRev;
    }
    if (n >= 13) copy_str_safe(remoteSnap.fileName, sizeof(remoteSnap.fileName), f[12]);
    else remoteSnap.fileName[0] = '\0';
    remoteSnap.visFlags = (n >= 14) ? (uint8_t)atoi(f[13]) : 0;
    lanPeerPlaying = remoteSnap.playing;
    lanPeerPaused = remoteSnap.paused;
    if (activeRemoteIdx >= 0 && activeRemoteIdx < pairedDeviceCount) {
        pairedDevices[activeRemoteIdx].online = true;
        pairedDevices[activeRemoteIdx].playing = remoteSnap.playing;
        pairedDevices[activeRemoteIdx].paused = remoteSnap.paused;
        pairedDevices[activeRemoteIdx].lastSeenMs = nowMs;
    }
    remoteSnapDirty = true;
    lan_unlock();
}

static bool send_exact_stream(SockFd s, const void* data, size_t len, int timeoutMs) {
    const uint8_t* ptr = (const uint8_t*)data;
    size_t sent = 0;
    uint64_t lastOk = platform_get_time_ms();
    while (sent < len && gLanRun) {
        int n = send(s, (const char*)(ptr + sent), (int)(len - sent), 0);
        if (n > 0) {
            sent += (size_t)n;
            lastOk = platform_get_time_ms();
            continue;
        }
#ifdef _WIN32
        int err = WSAGetLastError();
        if (n == 0 || (err != WSAEWOULDBLOCK && err != WSAENOBUFS)) return false;
#else
        if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) return false;
#endif
        if ((int)(platform_get_time_ms() - lastOk) >= timeoutMs) return false;
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(s, &wfds);
        struct timeval tv = { 0, 100000 };
        select((int)s + 1, NULL, &wfds, NULL, &tv);
    }
    return (sent == len);
}

static bool recv_exact_stream(SockFd s, void* dst, size_t len, int timeoutMs, const volatile bool* cancelFlag) {
    uint8_t* ptr = (uint8_t*)dst;
    size_t got = 0;
    uint64_t lastOk = platform_get_time_ms();
    while (got < len && gLanRun && (!cancelFlag || !*cancelFlag)) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(s, &rfds);
        struct timeval tv = { 0, 100000 };
        int sel = select((int)s + 1, &rfds, NULL, NULL, &tv);
        if (sel > 0) {
            int n = recv(s, (char*)(ptr + got), (int)(len - got), 0);
            if (n > 0) {
                got += (size_t)n;
                lastOk = platform_get_time_ms();
                continue;
            }
            if (n == 0) return false;
        }
        if ((int)(platform_get_time_ms() - lastOk) >= timeoutMs) return false;
    }
    return (got == len);
}

static bool recv_line_stream(SockFd s, char* out, size_t outSz, int timeoutMs, const volatile bool* cancelFlag) {
    if (!out || outSz < 2) return false;
    size_t got = 0;
    out[0] = '\0';
    uint64_t dl = platform_get_time_ms() + (uint64_t)timeoutMs;
    while (got + 1 < outSz && platform_get_time_ms() < dl && gLanRun && (!cancelFlag || !*cancelFlag)) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(s, &rfds);
        struct timeval tv = { 0, 80000 };
        if (select((int)s + 1, &rfds, NULL, NULL, &tv) > 0) {
            int n = recv(s, out + got, 1, 0);
            if (n == 1) {
                if (out[got] == '\n') { out[got] = '\0'; break; }
                if (out[got] != '\r') got++;
                out[got] = '\0';
            } else if (n == 0) return false;
        }
    }
    return (got > 0);
}

static void send_all_timeout(SockFd s, const void* data, size_t len, int timeoutMs) {
    (void)send_exact_stream(s, data, len, timeoutMs);
}

static void send_ident_reply(SockFd cs) {
    char cleanN[40];
    lan_lock();
    clean_pipe_str(myDeviceName, cleanN, sizeof(cleanN));
    lan_unlock();
    char reply[128];
    snprintf(reply, sizeof(reply), "IDENT|%s|PC|%s|%d\n", myDeviceId, cleanN, myCtrlPort);
    send_all_timeout(cs, reply, strlen(reply), 450);
}

typedef struct {
    SockFd cs;
    char songPath[1280];
    uint16_t cov565[64 * 64];
    bool hasCov;
    uint64_t offset;
} SongUploadJob;

typedef struct {
    char srcId[16];
    char ip[40];
    int port;
    char reqFile[128];
    char reqTitle[128];
    bool hasPreCover;
    uint16_t preCover565[64 * 64];
} SongDownloadJob;

static void sanitize_tx_filename(const char* raw, char* out, size_t outSz) {
    if (!out || outSz == 0) return;
    const char* base = (raw && raw[0]) ? just_the_filename(raw) : "";
    size_t d = 0;
    for (size_t i = 0; base[i] != '\0' && d + 1 < outSz; i++) {
        unsigned char ch = (unsigned char)base[i];
        if (ch < 32 || ch == '<' || ch == '>' || ch == ':' || ch == '"' ||
            ch == '/' || ch == '\\' || ch == '|' || ch == '?' || ch == '*') {
            out[d++] = '_';
        } else {
            out[d++] = (char)ch;
        }
    }
    while (d > 0 && (out[d - 1] == ' ' || out[d - 1] == '.')) d--;
    out[d] = '\0';
    size_t lead = 0;
    while (out[lead] == ' ' || out[lead] == '.') lead++;
    if (lead > 0) memmove(out, out + lead, strlen(out + lead) + 1);
    if (out[0] == '\0' || strcmp(out, "..") == 0) copy_str_safe(out, outSz, "track.mp3");
}

static void run_song_upload_job(SongUploadJob* job) {
    FILE* f = (job->songPath[0] != '\0') ? fopen(job->songPath, "rb") : NULL;
    uint64_t fsize = 0;
    if (f) {
        if (fseek(f, 0, SEEK_END) == 0) {
            long sz = ftell(f);
            if (sz > 0) fsize = (uint64_t)sz;
            fseek(f, 0, SEEK_SET);
        }
    }
    if (!f || fsize == 0 || job->offset >= fsize) {
        if (f) fclose(f);
        send_exact_stream(job->cs, "ERR\n", 4, 500);
        CLOSE_SOCK(job->cs);
        gUploadBusy = false;
        free(job);
        return;
    }

    if (job->offset > 0) fseek(f, (long)job->offset, SEEK_SET);

    char safeName[160];
    sanitize_tx_filename(just_the_filename(job->songPath), safeName, sizeof(safeName));
    clean_pipe_str(safeName, safeName, sizeof(safeName));

    char txT[128] = "", txA[128] = "", txB[128] = "";
    yoink_song_tags(job->songPath, safeName, txT, sizeof(txT), txA, sizeof(txA), txB, sizeof(txB));
    clean_pipe_str(txT, txT, sizeof(txT));
    clean_pipe_str(txA, txA, sizeof(txA));
    clean_pipe_str(txB, txB, sizeof(txB));
    copy_str_safe(lanTxTitle, sizeof(lanTxTitle), txT);
    copy_str_safe(lanTxArtist, sizeof(lanTxArtist), txA);
    copy_str_safe(lanTxAlbum, sizeof(lanTxAlbum), txB);

    if (!job->hasCov) {
        job->hasCov = crunch_song_cover_for_lan(job->songPath, job->cov565);
    }
    if (job->hasCov) {
        lan_lock();
        memcpy(pendingTxCov565, job->cov565, sizeof(pendingTxCov565));
        pendingTxCovReady = true;
        lan_unlock();
    }

    lanTxIsUpload = true;
    lanTxProgress = (float)((double)job->offset / (double)fsize);
    lanTxHoldTimer = 0.0f;
    lanTxShowCover = true;
    lanTxActive = true;

    int sendCov = (job->offset == 0 && job->hasCov) ? 1 : 0;
    char hdr[640];
    snprintf(hdr, sizeof(hdr), "SONG|%llu|%d|%s|%s|%s|%s\n", (unsigned long long)fsize, sendCov, safeName, txT, txA, txB);
    bool ok = send_exact_stream(job->cs, hdr, strlen(hdr), 4000);
    if (ok && sendCov) {
        ok = send_exact_stream(job->cs, job->cov565, sizeof(job->cov565), 4000);
    }

    uint8_t* buf = (uint8_t*)malloc(8192);
    uint64_t sent = job->offset;
    if (ok && buf) {
        while (sent < fsize && gLanRun) {
            size_t rd = fread(buf, 1, 8192, f);
            if (rd == 0) { ok = false; break; }
            if (!send_exact_stream(job->cs, buf, rd, 15000)) { ok = false; break; }
            sent += rd;
            lanTxProgress = (float)((double)sent / (double)fsize);
            platform_sleep_ms(1);
        }
    }
    free(buf);
    fclose(f);
    if (ok && sent == fsize) {
#ifdef _WIN32
        shutdown(job->cs, SD_SEND);
#else
        shutdown(job->cs, SHUT_WR);
#endif
        uint64_t drainDl = platform_get_time_ms() + 1500;
        char drainBuf[64];
        while (platform_get_time_ms() < drainDl && gLanRun) {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(job->cs, &rfds);
            struct timeval tv = { 0, 100000 };
            if (select((int)job->cs + 1, &rfds, NULL, NULL, &tv) > 0) {
                int r = recv(job->cs, drainBuf, sizeof(drainBuf), 0);
                if (r <= 0) break;
            }
        }
    }
    CLOSE_SOCK(job->cs);

    if (ok && sent == fsize) {
        lanTxProgress = 1.0f;
        lanTxHoldTimer = 0.45f;
    } else {
        lanTxActive = false;
        lanTxShowCover = false;
    }
    gUploadBusy = false;
    free(job);
}

#ifdef _WIN32
static DWORD WINAPI song_upload_thread_proc(LPVOID arg) { run_song_upload_job((SongUploadJob*)arg); return 0; }
#else
static void* song_upload_thread_proc(void* arg) { run_song_upload_job((SongUploadJob*)arg); return NULL; }
#endif

static SockFd tcp_connect_nb(const char* ip, int port);

static void run_song_download_job(SongDownloadJob* job) {
    lan_lock();
    pendingTxCovReady = false;
    if (job->hasPreCover) {
        memcpy(pendingTxCov565, job->preCover565, sizeof(pendingTxCov565));
        pendingTxCovReady = true;
    }
    lan_unlock();
    hasLanTxCoverImg = false;

    lanTxIsUpload = false;
    lanTxProgress = 0.0f;
    lanTxHoldTimer = 0.0f;
    copy_str_safe(lanTxTitle, sizeof(lanTxTitle), (job->reqTitle[0]) ? job->reqTitle : job->reqFile);
    lanTxArtist[0] = '\0';
    lanTxAlbum[0] = '\0';
    lanTxShowCover = true;
    lanTxActive = true;

    uint64_t fsize = 0;
    uint64_t got = 0;
    char safeName[160] = "";
    char finalPath[1280] = "", partPath[1280] = "";
    bool ok = false;
    uint8_t* buf = (uint8_t*)malloc(8192);

    for (int attempt = 0; attempt < 6 && buf && gLanRun && !gDownloadCancel; attempt++) {
        if (attempt > 0) {
            for (int w = 0; w < 30 && gLanRun && !gDownloadCancel; w++) platform_sleep_ms(50);
            if (!gLanRun || gDownloadCancel) break;
        }

        SockFd s = tcp_connect_nb(job->ip, job->port);
        if (s == INVALID_SOCK) continue;

        char cmd[320], cFile[128], cTitle[128];
        clean_pipe_str(job->reqFile, cFile, sizeof(cFile));
        clean_pipe_str(job->reqTitle, cTitle, sizeof(cTitle));
        snprintf(cmd, sizeof(cmd), "GET_SONG|%s|%s|%llu\n", cFile, cTitle, (unsigned long long)got);
        if (!send_exact_stream(s, cmd, strlen(cmd), 2500)) {
            CLOSE_SOCK(s);
            continue;
        }

        char hdr[640];
        if (!recv_line_stream(s, hdr, sizeof(hdr), 6000, &gDownloadCancel) || strncmp(hdr, "SONG|", 5) != 0) {
            CLOSE_SOCK(s);
            if (strncmp(hdr, "ERR", 3) == 0) break;
            continue;
        }

        char* f[6];
        int fn = split_pipe_fields(hdr + 5, f, 6);
        if (fn < 2) { CLOSE_SOCK(s); break; }
        uint64_t totalSz = (uint64_t)strtoull(f[0], NULL, 10);
        int hasCovInline = (fn >= 3) ? atoi(f[1]) : 0;
        const char* rawName = (fn >= 3) ? f[2] : f[1];
        if (fsize != 0 && totalSz != fsize) {
            CLOSE_SOCK(s);
            remove(partPath);
            got = 0;
            fsize = 0;
            finalPath[0] = '\0';
            partPath[0] = '\0';
            continue;
        }
        if (fn >= 4 && f[3][0] != '\0') copy_str_safe(lanTxTitle, sizeof(lanTxTitle), f[3]);
        else if (rawName && rawName[0] != '\0') copy_str_safe(lanTxTitle, sizeof(lanTxTitle), rawName);
        if (fn >= 5 && f[4][0] != '\0') copy_str_safe(lanTxArtist, sizeof(lanTxArtist), f[4]);
        if (fn >= 6 && f[5][0] != '\0') copy_str_safe(lanTxAlbum, sizeof(lanTxAlbum), f[5]);
        if (totalSz == 0 || totalSz > (256ULL * 1024ULL * 1024ULL)) { CLOSE_SOCK(s); break; }

        if (hasCovInline) {
            uint16_t cov565[64 * 64];
            if (!recv_exact_stream(s, cov565, sizeof(cov565), 4000, &gDownloadCancel)) {
                CLOSE_SOCK(s);
                continue;
            }
            lan_lock();
            memcpy(pendingTxCov565, cov565, sizeof(pendingTxCov565));
            pendingTxCovReady = true;
            lan_unlock();
        }

        if (fsize == 0) {
            fsize = totalSz;
            sanitize_tx_filename(rawName, safeName, sizeof(safeName));
            char rxDir[1088];
            get_received_songs_dir(rxDir, sizeof(rxDir));
            glue_dir_path(finalPath, sizeof(finalPath), rxDir, safeName);
            snprintf(partPath, sizeof(partPath), "%s.part", finalPath);
        }

        FILE* out = fopen(partPath, (got > 0) ? "ab" : "wb");
        if (!out) { CLOSE_SOCK(s); break; }

        bool stepOk = true;
        while (got < fsize && gLanRun && !gDownloadCancel) {
            uint64_t rem = fsize - got;
            size_t chunk = (rem > 8192) ? 8192 : (size_t)rem;
            if (!recv_exact_stream(s, buf, chunk, 15000, &gDownloadCancel)) { stepOk = false; break; }
            if (fwrite(buf, 1, chunk, out) != chunk) { stepOk = false; break; }
            got += chunk;
            lanTxProgress = (float)((double)got / (double)fsize);
        }
        fclose(out);
        CLOSE_SOCK(s);

        if (stepOk && got == fsize) {
            ok = true;
            break;
        }
    }

    free(buf);

    if (ok && got == fsize && finalPath[0] != '\0') {
        bool moved = false;
#ifdef _WIN32
        moved = (MoveFileExA(partPath, finalPath, MOVEFILE_REPLACE_EXISTING) != 0);
#else
        remove(finalPath);
        moved = (rename(partPath, finalPath) == 0);
#endif
        if (moved) {
            char rxDir[1088];
            get_received_songs_dir(rxDir, sizeof(rxDir));
            copy_str_safe(lanTxSavedDir, sizeof(lanTxSavedDir), rxDir);
            copy_str_safe(lanTxSavedFile, sizeof(lanTxSavedFile), safeName);
            copy_str_safe(lanTxSavedFullPath, sizeof(lanTxSavedFullPath), finalPath);
            snprintf(lanTxSavedLabel, sizeof(lanTxSavedLabel), "saved: %.50s", safeName);
            lanTxProgress = 1.0f;
            lanTxHoldTimer = 0.0f;
            lanTxAutoPlayPending = true;
            lanTxDoneNotice = true;
        } else {
            remove(partPath);
            lanTxActive = false;
            lanTxShowCover = false;
        }
    } else {
        if (partPath[0] != '\0') remove(partPath);
        lanTxActive = false;
        lanTxShowCover = false;
    }
    gDownloadBusy = false;
    free(job);
}

#ifdef _WIN32
static DWORD WINAPI song_download_thread_proc(LPVOID arg) { run_song_download_job((SongDownloadJob*)arg); return 0; }
#else
static void* song_download_thread_proc(void* arg) { run_song_download_job((SongDownloadJob*)arg); return NULL; }
#endif

static void start_lan_song_pull(const char* srcId, const char* ip, int port, const char* reqFile, const char* reqTitle, const uint16_t* optCover565) {
    if (!ip || ip[0] == '\0') return;
    if ((reqFile == NULL || reqFile[0] == '\0') && (reqTitle == NULL || reqTitle[0] == '\0')) return;
    if (gDownloadBusy) {
        if (strcmp(gLastMatchedFile, reqFile ? reqFile : "") == 0 &&
            strcmp(gLastMatchedTitle, reqTitle ? reqTitle : "") == 0) return;
        gDownloadCancel = true;
#ifdef _WIN32
        if (gDownloadThread) { WaitForSingleObject(gDownloadThread, 1500); CloseHandle(gDownloadThread); gDownloadThread = NULL; }
#else
        if (gDownloadThreadStarted) { pthread_join(gDownloadThread, NULL); gDownloadThreadStarted = false; }
#endif
        gDownloadCancel = false;
    } else {
#ifdef _WIN32
        if (gDownloadThread) { CloseHandle(gDownloadThread); gDownloadThread = NULL; }
#else
        if (gDownloadThreadStarted) { pthread_join(gDownloadThread, NULL); gDownloadThreadStarted = false; }
#endif
    }

    SongDownloadJob* job = (SongDownloadJob*)calloc(1, sizeof(SongDownloadJob));
    if (!job) return;
    copy_str_safe(job->srcId, sizeof(job->srcId), srcId ? srcId : "");
    copy_str_safe(job->ip, sizeof(job->ip), ip);
    job->port = (port > 0) ? port : LAN_CTRL_PORT;
    copy_str_safe(job->reqFile, sizeof(job->reqFile), reqFile ? reqFile : "");
    copy_str_safe(job->reqTitle, sizeof(job->reqTitle), reqTitle ? reqTitle : "");
    if (optCover565) {
        memcpy(job->preCover565, optCover565, sizeof(job->preCover565));
        job->hasPreCover = true;
    }
    copy_str_safe(gLastMatchedFile, sizeof(gLastMatchedFile), job->reqFile);
    copy_str_safe(gLastMatchedTitle, sizeof(gLastMatchedTitle), job->reqTitle);
    gDownloadBusy = true;

#ifdef _WIN32
    gDownloadThread = CreateThread(NULL, 0, song_download_thread_proc, job, 0, NULL);
    if (!gDownloadThread) { gDownloadBusy = false; free(job); }
#else
    if (pthread_create(&gDownloadThread, NULL, song_download_thread_proc, job) == 0) gDownloadThreadStarted = true;
    else { gDownloadBusy = false; free(job); }
#endif
}

static void queue_lan_song_pull_by_id(const char* srcId, const char* reqFile, const char* reqTitle) {
    if (!srcId || srcId[0] == '\0') return;
    char ip[40] = "";
    int port = LAN_CTRL_PORT;
    lan_lock();
    int pIdx = find_dev_by_id(pairedDevices, pairedDeviceCount, srcId);
    if (pIdx >= 0 && pairedDevices[pIdx].online) {
        copy_str_safe(ip, sizeof(ip), pairedDevices[pIdx].ip);
        port = (pairedDevices[pIdx].port > 0) ? pairedDevices[pIdx].port : LAN_CTRL_PORT;
    }
    lan_unlock();
    if (ip[0] != '\0') start_lan_song_pull(srcId, ip, port, reqFile, reqTitle, NULL);
}

static void udp_send_raw_ip(SockFd udpSock, const char* ip, const void* data, int len) {
    if (udpSock == INVALID_SOCK || !ip || ip[0] == '\0' || !data || len <= 0) return;
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(LAN_DISC_PORT);
    dst.sin_addr.s_addr = inet_addr(ip);
    if (dst.sin_addr.s_addr != INADDR_NONE) {
        sendto(udpSock, (const char*)data, len, 0, (struct sockaddr*)&dst, sizeof(dst));
    }
}

static void udp_send_str_ip(SockFd udpSock, const char* ip, const char* pkt) {
    if (pkt && pkt[0] != '\0') udp_send_raw_ip(udpSock, ip, pkt, (int)strlen(pkt));
}

static void udp_send_cover_chunks(SockFd udpSock, const char* ip, uint32_t missingMask) {
    if (udpSock == INVALID_SOCK || !ip || ip[0] == '\0' || missingMask == 0) return;
    lan_lock();
    uint32_t curRev = localSnap.covRev;
    if (curRev != 0) memcpy(txCovTmp, localCover565, sizeof(txCovTmp));
    lan_unlock();
    if (curRev == 0) return;

    const uint8_t* rawBytes = (const uint8_t*)txCovTmp;
    uint8_t pkt[LAN_COV_HDR_SZ + LAN_COV_CHUNK_SZ];
    int sentCount = 0;
    for (int idx = 0; idx < LAN_COV_CHUNKS && sentCount < 2; idx++) {
        if (!(missingMask & (1u << idx))) continue;
        pkt[0] = 'F'; pkt[1] = 'R'; pkt[2] = 'C'; pkt[3] = 'V';
        memset(pkt + 4, 0, 16);
        copy_str_safe((char*)(pkt + 4), 16, myDeviceId);
        pkt[20] = (uint8_t)(curRev & 0xFF);
        pkt[21] = (uint8_t)((curRev >> 8) & 0xFF);
        pkt[22] = (uint8_t)((curRev >> 16) & 0xFF);
        pkt[23] = (uint8_t)((curRev >> 24) & 0xFF);
        pkt[24] = (uint8_t)idx;
        pkt[25] = (uint8_t)LAN_COV_CHUNKS;
        memcpy(pkt + LAN_COV_HDR_SZ, rawBytes + idx * LAN_COV_CHUNK_SZ, LAN_COV_CHUNK_SZ);
        udp_send_raw_ip(udpSock, ip, pkt, (int)sizeof(pkt));
        sentCount++;
        if (sentCount < 2) platform_sleep_ms(3);
    }
}

static void udp_send_to_all_paired(SockFd udpSock, const char* pkt) {
    if (udpSock == INVALID_SOCK || !pkt || pkt[0] == '\0') return;
    char savedIps[MAX_PAIRED_DEVICES][40];
    int savedCnt = 0;
    lan_lock();
    for (int i = 0; i < pairedDeviceCount; i++) {
        if (pairedDevices[i].ip[0] != '\0') copy_str_safe(savedIps[savedCnt++], 40, pairedDevices[i].ip);
    }
    lan_unlock();
    for (int i = 0; i < savedCnt; i++) udp_send_str_ip(udpSock, savedIps[i], pkt);
}

static void shout_beacon_everywhere(SockFd udpSock, const char* pkt) {
    if (udpSock == INVALID_SOCK || !pkt || pkt[0] == '\0') return;
    int pktLen = (int)strlen(pkt);
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(LAN_DISC_PORT);
    dst.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    sendto(udpSock, pkt, pktLen, 0, (struct sockaddr*)&dst, sizeof(dst));

#ifdef _WIN32
    INTERFACE_INFO ifaces[24];
    DWORD bytesRet = 0;
    if (WSAIoctl(udpSock, SIO_GET_INTERFACE_LIST, NULL, 0, ifaces, sizeof(ifaces), &bytesRet, NULL, NULL) == 0) {
        int cnt = (int)(bytesRet / sizeof(INTERFACE_INFO));
        for (int i = 0; i < cnt; i++) {
            u_long fl = ifaces[i].iiFlags;
            if (!(fl & IFF_UP) || (fl & IFF_LOOPBACK)) continue;
            uint32_t ip = ifaces[i].iiAddress.AddressIn.sin_addr.s_addr;
            uint32_t mask = ifaces[i].iiNetmask.AddressIn.sin_addr.s_addr;
            if (ip == 0 || ip == htonl(INADDR_LOOPBACK)) continue;
            uint32_t ipHost = ntohl(ip);
            if (lanLocalIp[0] == '\0' || ((ipHost >> 24) == 192 && ((ipHost >> 16) & 0xFF) == 168)) {
                struct in_addr ia; ia.s_addr = ip;
                const char* s = inet_ntoa(ia);
                if (s) copy_str_safe(lanLocalIp, sizeof(lanLocalIp), s);
            }
            dst.sin_addr.s_addr = (mask != 0) ? ((ip & mask) | (~mask)) : htonl(INADDR_BROADCAST);
            sendto(udpSock, pkt, pktLen, 0, (struct sockaddr*)&dst, sizeof(dst));
        }
    }
#else
    struct ifaddrs* ifa = NULL;
    if (getifaddrs(&ifa) == 0 && ifa) {
        for (struct ifaddrs* cur = ifa; cur != NULL; cur = cur->ifa_next) {
            if (!cur->ifa_addr || cur->ifa_addr->sa_family != AF_INET) continue;
            if (!(cur->ifa_flags & IFF_UP) || (cur->ifa_flags & IFF_LOOPBACK)) continue;
            uint32_t ip = ((struct sockaddr_in*)cur->ifa_addr)->sin_addr.s_addr;
            uint32_t mask = cur->ifa_netmask ? ((struct sockaddr_in*)cur->ifa_netmask)->sin_addr.s_addr : 0;
            uint32_t ipHost = ntohl(ip);
            if (lanLocalIp[0] == '\0' || ((ipHost >> 24) == 192 && ((ipHost >> 16) & 0xFF) == 168)) {
                struct in_addr ia; ia.s_addr = ip;
                const char* s = inet_ntoa(ia);
                if (s) copy_str_safe(lanLocalIp, sizeof(lanLocalIp), s);
            }
            dst.sin_addr.s_addr = (mask != 0) ? ((ip & mask) | (~mask)) : htonl(INADDR_BROADCAST);
            sendto(udpSock, pkt, pktLen, 0, (struct sockaddr*)&dst, sizeof(dst));
        }
        freeifaddrs(ifa);
    }
#endif
    udp_send_to_all_paired(udpSock, pkt);
}

static SockFd tcp_connect_nb(const char* ip, int port) {
    if (!ip || ip[0] == '\0') return INVALID_SOCK;
    if (port <= 0) port = LAN_CTRL_PORT;
    SockFd s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == INVALID_SOCK) return INVALID_SOCK;

    set_nonblock_sock(s);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = inet_addr(ip);
    if (addr.sin_addr.s_addr == INADDR_NONE) { CLOSE_SOCK(s); return INVALID_SOCK; }

    if (connect(s, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(s, &wfds);
        struct timeval tv = { 0, 450000 };
        int soErr = 0;
        socklen_t len = sizeof(soErr);
        if (select((int)s + 1, NULL, &wfds, NULL, &tv) <= 0 ||
            getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&soErr, &len) != 0 || soErr != 0) {
            CLOSE_SOCK(s);
            return INVALID_SOCK;
        }
    }
    return s;
}

static bool tcp_talk_to_peer(const char* ip, int port, const char* cmdLine, char* respBuf, size_t respSz) {
    SockFd s = tcp_connect_nb(ip, port);
    if (s == INVALID_SOCK) return false;

    char sendBuf[280];
    snprintf(sendBuf, sizeof(sendBuf), "%s\n", cmdLine);
    send_all_timeout(s, sendBuf, strlen(sendBuf), 450);

    size_t got = 0;
    respBuf[0] = '\0';
    uint64_t dl = platform_get_time_ms() + 550;
    while (got + 1 < respSz && platform_get_time_ms() < dl) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(s, &rfds);
        struct timeval tv = { 0, 80000 };
        if (select((int)s + 1, &rfds, NULL, NULL, &tv) > 0) {
            int n = recv(s, respBuf + got, (int)(respSz - 1 - got), 0);
            if (n > 0) {
                got += (size_t)n;
                respBuf[got] = '\0';
                if (strchr(respBuf, '\n') != NULL) break;
            } else if (n == 0) break;
        }
    }
    CLOSE_SOCK(s);
    return (got > 0);
}

static void push_in_cmd(const char* cmd) {
    lan_lock();
    int next = (inCmdTail + 1) % LAN_CMD_Q_LEN;
    if (next != inCmdHead) {
        copy_str_safe(inCmdQ[inCmdTail], sizeof(inCmdQ[0]), cmd);
        inCmdTail = next;
    }
    lan_unlock();
}

static void push_out_cmd(const char* id, const char* ip, int port, const char* cmd) {
    if (!ip || ip[0] == '\0' || !cmd || cmd[0] == '\0') return;
    if (port <= 0) port = LAN_CTRL_PORT;
    lan_lock();
    int next = (outCmdTail + 1) % LAN_CMD_Q_LEN;
    if (next != outCmdHead) {
        copy_str_safe(outCmdQ[outCmdTail].id, sizeof(outCmdQ[0].id), id ? id : "");
        copy_str_safe(outCmdQ[outCmdTail].ip, sizeof(outCmdQ[0].ip), ip);
        outCmdQ[outCmdTail].port = port;
        copy_str_safe(outCmdQ[outCmdTail].cmd, sizeof(outCmdQ[0].cmd), cmd);
        outCmdTail = next;
    }
    lan_unlock();
}

static void bake_beacon_pkt(char* pkt, size_t pktSz) {
    LanSnapshot s;
    char cleanName[40];
    lan_lock();
    s = localSnap;
    clean_pipe_str(myDeviceName, cleanName, sizeof(cleanName));
    lan_unlock();

    char tClean[96];
    clean_pipe_str(s.title, tClean, sizeof(tClean));
    snprintf(pkt, pktSz, "FRTN_PAIR|%s|PC|%s|%d|%d|%d|%s",
             myDeviceId, cleanName, myCtrlPort, s.playing ? 1 : 0, s.paused ? 1 : 0, tClean);
}

static void handle_pair_payload(const char* payload, const char* ipStr, uint64_t now) {
    char copy[160];
    copy_str_safe(copy, sizeof(copy), payload);
    char* f[4];
    int fn = split_pipe_fields(copy, f, 4);
    if (fn >= 3 && ipStr) {
        int pt = (fn >= 4 && atoi(f[3]) > 0) ? atoi(f[3]) : LAN_CTRL_PORT;
        lan_lock();
        upsert_paired_locked(f[0], parse_dev_type(f[1]), f[2], ipStr, pt, true, now);
        lan_unlock();
    }
}

static void handle_udp_packet(const uint8_t* rxRaw, int rxLen, const char* ipStr, SockFd udpSock, struct sockaddr_in* src, uint64_t now) {
    if (!ipStr || !rxRaw || rxLen <= 0) return;

    if (rxLen == LAN_COV_HDR_SZ + LAN_COV_CHUNK_SZ && memcmp(rxRaw, "FRCV", 4) == 0) {
        char senderId[16];
        memcpy(senderId, rxRaw + 4, 15);
        senderId[15] = '\0';
        if (strcmp(senderId, myDeviceId) == 0) return;

        uint32_t rev = (uint32_t)rxRaw[20] | ((uint32_t)rxRaw[21] << 8) |
                       ((uint32_t)rxRaw[22] << 16) | ((uint32_t)rxRaw[23] << 24);
        uint8_t idx = rxRaw[24], tot = rxRaw[25];
        if (tot != LAN_COV_CHUNKS || idx >= LAN_COV_CHUNKS || rev == 0) return;

        bool matchActive = false;
        lan_lock();
        int pIdx = find_dev_by_id(pairedDevices, pairedDeviceCount, senderId);
        if (pIdx >= 0) {
            pairedDevices[pIdx].online = true;
            pairedDevices[pIdx].lastSeenMs = now;
            if (lanControlRemote && activeRemoteIdx == pIdx) matchActive = true;
        }
        lan_unlock();
        if (!matchActive) return;

        if (rxCovRev != rev) { rxCovRev = rev; rxCovMask = 0; rxCovBatch = 0; }
        memcpy(((uint8_t*)rxCovBuf) + (size_t)idx * LAN_COV_CHUNK_SZ, rxRaw + LAN_COV_HDR_SZ, LAN_COV_CHUNK_SZ);
        rxCovMask |= (1u << idx);
        rxCovBatch++;

        if (rxCovMask == 0xFFFFFFFFu) {
            lan_lock();
            memcpy(downloadedCov565, rxCovBuf, sizeof(rxCovBuf));
            remoteCovRev = rev;
            fetchedCovRev = rev;
            downloadedCovReady = true;
            lan_unlock();
            rxCovBatch = 0;
        } else if (rxCovBatch >= 2) {
            rxCovBatch = 0;
            nextCovReqMs = now;
        }
        return;
    }

    const char* rx = (const char*)rxRaw;

    if (strncmp(rx, "FRTN_STATE|", 11) == 0) {
        const char* bar = strchr(rx + 11, '|');
        if (!bar) return;
        char senderId[16];
        size_t idLen = (size_t)(bar - (rx + 11));
        if (idLen == 0 || idLen >= sizeof(senderId)) return;
        memcpy(senderId, rx + 11, idLen);
        senderId[idLen] = '\0';
        if (strcmp(senderId, myDeviceId) == 0) return;

        int stPlay = 0, stPaus = 1;
        sscanf(bar + 1, "%d|%d", &stPlay, &stPaus);

        bool matchActive = false;
        lan_lock();
        int pIdx = find_dev_by_id(pairedDevices, pairedDeviceCount, senderId);
        if (pIdx >= 0) {
            bool ipChanged = (strcmp(pairedDevices[pIdx].ip, ipStr) != 0);
            if (ipChanged) copy_str_safe(pairedDevices[pIdx].ip, sizeof(pairedDevices[pIdx].ip), ipStr);
            pairedDevices[pIdx].online = true;
            pairedDevices[pIdx].playing = (stPlay != 0);
            pairedDevices[pIdx].paused = (stPaus != 0);
            pairedDevices[pIdx].lastSeenMs = now;
            if (ipChanged) save_paired_locked();
            if (lanControlRemote && activeRemoteIdx == pIdx) matchActive = true;
        }
        lan_unlock();
        if (matchActive) parse_state_fields(bar + 1, now);
        return;
    }

    if (strncmp(rx, "FRTN_CMD|", 9) == 0) {
        const char* bar = strchr(rx + 9, '|');
        if (!bar) return;
        char targetId[16];
        size_t idLen = (size_t)(bar - (rx + 9));
        if (idLen == 0 || idLen >= sizeof(targetId)) return;
        memcpy(targetId, rx + 9, idLen);
        targetId[idLen] = '\0';
        if (strcmp(targetId, myDeviceId) == 0) {
            const char* cmd = bar + 1;
            if (strncmp(cmd, "PAIR|", 5) == 0) {
                handle_pair_payload(cmd + 5, ipStr, now);
            } else if (strncmp(cmd, "COVREQ|", 7) == 0) {
                char* end1 = NULL;
                (void)strtoul(cmd + 7, &end1, 10);
                uint32_t reqMask = (end1 && *end1 == '|') ? (uint32_t)strtoul(end1 + 1, NULL, 16) : 0xFFFFFFFFu;
                udp_send_cover_chunks(udpSock, ipStr, reqMask);
            } else if (strcmp(cmd, "STATUS") == 0) {
                char spkt[512];
                bake_state_packet(spkt, sizeof(spkt), true);
                udp_send_str_ip(udpSock, ipStr, spkt);
            } else if (cmd[0] != '\0') {
                push_in_cmd(cmd);
                forceStatePush = true;
            }
        }
        return;
    }

    if (strncmp(rx, "FRTN_PAIR|", 10) != 0) return;
    char copy[320];
    copy_str_safe(copy, sizeof(copy), rx + 10);
    char* nl = strpbrk(copy, "\r\n");
    if (nl) *nl = '\0';

    char* f[7];
    if (split_pipe_fields(copy, f, 7) < 6) return;
    const char* id = f[0];
    if (strcmp(id, myDeviceId) == 0) return;

    FrDeviceType dtype = parse_dev_type(f[1]);
    const char* dname = f[2];
    int dport = (atoi(f[3]) > 0) ? atoi(f[3]) : LAN_CTRL_PORT;
    bool dplay = (atoi(f[4]) != 0);
    bool dpaus = (atoi(f[5]) != 0);

    bool sendReply = false;
    lan_lock();
    int pIdx = find_dev_by_id(pairedDevices, pairedDeviceCount, id);
    if (pIdx >= 0) {
        if (!pairedDevices[pIdx].online) sendReply = true;
        pairedDevices[pIdx].type = dtype;
        if (!pairedDevices[pIdx].customName && dname[0]) copy_str_safe(pairedDevices[pIdx].name, sizeof(pairedDevices[pIdx].name), dname);
        bool changed = (strcmp(pairedDevices[pIdx].ip, ipStr) != 0 || pairedDevices[pIdx].port != dport);
        copy_str_safe(pairedDevices[pIdx].ip, sizeof(pairedDevices[pIdx].ip), ipStr);
        pairedDevices[pIdx].port = dport;
        pairedDevices[pIdx].online = true;
        pairedDevices[pIdx].playing = dplay;
        pairedDevices[pIdx].paused = dpaus;
        pairedDevices[pIdx].lastSeenMs = now;
        if (changed) save_paired_locked();
        if (activeRemoteIdx == pIdx) { lanPeerPlaying = dplay; lanPeerPaused = dpaus; }
    } else {
        int nIdx = find_dev_by_id(nearbyDevices, nearbyDeviceCount, id);
        if (nIdx < 0 && nearbyDeviceCount < MAX_NEARBY_DEVICES) {
            nIdx = nearbyDeviceCount++;
            memset(&nearbyDevices[nIdx], 0, sizeof(FrDevice));
            sendReply = true;
        }
        if (nIdx >= 0) {
            copy_str_safe(nearbyDevices[nIdx].id, sizeof(nearbyDevices[nIdx].id), id);
            nearbyDevices[nIdx].type = dtype;
            copy_str_safe(nearbyDevices[nIdx].name, sizeof(nearbyDevices[nIdx].name), dname[0] ? dname : dev_type_str(dtype));
            copy_str_safe(nearbyDevices[nIdx].ip, sizeof(nearbyDevices[nIdx].ip), ipStr);
            nearbyDevices[nIdx].port = dport;
            nearbyDevices[nIdx].online = true;
            nearbyDevices[nIdx].playing = dplay;
            nearbyDevices[nIdx].paused = dpaus;
            nearbyDevices[nIdx].lastSeenMs = now;
        }
    }
    lan_unlock();

    if (sendReply && udpSock != INVALID_SOCK && src) {
        char replyPkt[256];
        bake_beacon_pkt(replyPkt, sizeof(replyPkt));
        struct sockaddr_in dst = *src;
        dst.sin_port = htons(LAN_DISC_PORT);
        sendto(udpSock, replyPkt, (int)strlen(replyPkt), 0, (struct sockaddr*)&dst, sizeof(dst));
    }
}

static void lan_worker_loop(void) {
    SockFd udpSock = INVALID_SOCK;
    SockFd tcpListen = INVALID_SOCK;
    uint64_t lastBeacon = 0, lastStateUdp = 0;
    bool prevSentPlay = false, prevSentPause = true, prevSentRep = false, prevSentShuf = false;
    float prevSentVol = -1.0f, prevSentTime = -1.0f;
    uint32_t prevSentCov = 0;
    uint8_t prevSentVis = 0;
    char prevSentTitle[64] = "";

    while (gLanRun) {
        if (udpSock == INVALID_SOCK) {
            udpSock = socket(AF_INET, SOCK_DGRAM, 0);
            if (udpSock != INVALID_SOCK) {
                int one = 1;
                setsockopt(udpSock, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof(one));
                setsockopt(udpSock, SOL_SOCKET, SO_BROADCAST, (const char*)&one, sizeof(one));
                set_nonblock_sock(udpSock);
                struct sockaddr_in baddr;
                memset(&baddr, 0, sizeof(baddr));
                baddr.sin_family = AF_INET;
                baddr.sin_port = htons(LAN_DISC_PORT);
                baddr.sin_addr.s_addr = htonl(INADDR_ANY);
                if (bind(udpSock, (struct sockaddr*)&baddr, sizeof(baddr)) != 0) {
                    CLOSE_SOCK(udpSock);
                    udpSock = INVALID_SOCK;
                }
            }
        }

        if (tcpListen == INVALID_SOCK) {
            for (int tryPort = LAN_CTRL_PORT; tryPort < LAN_CTRL_PORT + 32; tryPort++) {
                SockFd s = socket(AF_INET, SOCK_STREAM, 0);
                if (s == INVALID_SOCK) break;
#ifdef _WIN32
                int excl = 1;
                setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&excl, sizeof(excl));
#else
                int one = 1;
                setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#endif
                set_nonblock_sock(s);
                struct sockaddr_in laddr;
                memset(&laddr, 0, sizeof(laddr));
                laddr.sin_family = AF_INET;
                laddr.sin_port = htons((uint16_t)tryPort);
                laddr.sin_addr.s_addr = htonl(INADDR_ANY);
                if (bind(s, (struct sockaddr*)&laddr, sizeof(laddr)) == 0 && listen(s, 4) == 0) {
                    tcpListen = s;
                    myCtrlPort = tryPort;
                    break;
                }
                CLOSE_SOCK(s);
            }
        }

        uint64_t now = platform_get_time_ms();

        if (udpSock != INVALID_SOCK && now - lastBeacon >= 3000) {
            lastBeacon = now;
            char pkt[256];
            bake_beacon_pkt(pkt, sizeof(pkt));
            shout_beacon_everywhere(udpSock, pkt);
        }

        if (udpSock != INVALID_SOCK && pairedDeviceCount > 0) {
            bool stateDirty = forceStatePush;
            bool isActivelyPlaying = false;
            lan_lock();
            isActivelyPlaying = (localSnap.playing && !localSnap.paused);
            float expectedTime = prevSentTime + ((prevSentPlay && !prevSentPause && lastStateUdp > 0) ? ((float)(now - lastStateUdp) / 1000.0f) : 0.0f);
            bool seekJumped = (prevSentTime >= 0.0f && fabsf(localSnap.curTime - expectedTime) > 0.75f);
            if (localSnap.playing != prevSentPlay || localSnap.paused != prevSentPause ||
                localSnap.repeat != prevSentRep || localSnap.shuffle != prevSentShuf ||
                fabsf(localSnap.volume - prevSentVol) > 0.01f ||
                localSnap.covRev != prevSentCov ||
                localSnap.visFlags != prevSentVis ||
                seekJumped ||
                strncmp(localSnap.title, prevSentTitle, sizeof(prevSentTitle) - 1) != 0) {
                stateDirty = true;
            }
            lan_unlock();

            uint64_t periodicMs = isActivelyPlaying ? 1000 : 2500;
            if ((stateDirty && now - lastStateUdp >= 120) || (now - lastStateUdp >= periodicMs)) {
                lastStateUdp = now;
                forceStatePush = false;
                lan_lock();
                prevSentPlay = localSnap.playing;
                prevSentPause = localSnap.paused;
                prevSentRep = localSnap.repeat;
                prevSentShuf = localSnap.shuffle;
                prevSentVol = localSnap.volume;
                prevSentTime = localSnap.curTime;
                prevSentCov = localSnap.covRev;
                prevSentVis = localSnap.visFlags;
                copy_str_safe(prevSentTitle, sizeof(prevSentTitle), localSnap.title);
                lan_unlock();
                char spkt[512];
                bake_state_packet(spkt, sizeof(spkt), true);
                udp_send_to_all_paired(udpSock, spkt);
            }
        }

        if (udpSock != INVALID_SOCK) {
            for (int r = 0; r < 48; r++) {
                uint8_t rx[768];
                struct sockaddr_in src;
                socklen_t slen = sizeof(src);
                int n = recvfrom(udpSock, (char*)rx, (int)sizeof(rx) - 1, 0, (struct sockaddr*)&src, &slen);
                if (n <= 0) break;
                rx[n] = '\0';
                handle_udp_packet(rx, n, inet_ntoa(src.sin_addr), udpSock, &src, now);
            }
        }

        now = platform_get_time_ms();
        lan_lock();
        for (int i = 0; i < pairedDeviceCount; i++) {
            if (pairedDevices[i].online && now > pairedDevices[i].lastSeenMs && (now - pairedDevices[i].lastSeenMs > 18000)) {
                pairedDevices[i].online = false;
                pairedDevices[i].playing = false;
                pairedDevices[i].paused = true;
            }
        }
        for (int i = 0; i < nearbyDeviceCount; ) {
            if (now > nearbyDevices[i].lastSeenMs && (now - nearbyDevices[i].lastSeenMs > 15000)) {
                for (int k = i; k + 1 < nearbyDeviceCount; k++) nearbyDevices[k] = nearbyDevices[k + 1];
                nearbyDeviceCount--;
            } else i++;
        }
        lan_unlock();

        if (tcpListen != INVALID_SOCK) {
            struct sockaddr_in caddr;
            socklen_t clen = sizeof(caddr);
            SockFd cs = accept(tcpListen, (struct sockaddr*)&caddr, &clen);
            if (cs != INVALID_SOCK) {
                set_nonblock_sock(cs);
                const char* cIp = inet_ntoa(caddr.sin_addr);
                char req[320];
                size_t got = 0;
                req[0] = '\0';
                uint64_t dl = platform_get_time_ms() + 300;
                while (got + 1 < sizeof(req) && platform_get_time_ms() < dl) {
                    int n = recv(cs, req + got, (int)(sizeof(req) - 1 - got), 0);
                    if (n > 0) {
                        got += (size_t)n;
                        req[got] = '\0';
                        if (strchr(req, '\n') != NULL) break;
                    } else if (n == 0) break;
                    else platform_sleep_ms(4);
                }
                char* nl = strpbrk(req, "\r\n");
                if (nl) *nl = '\0';

                bool keepSocketOpen = false;
                if (strncmp(req, "GET_SONG|", 9) == 0) {
                    if (gUploadBusy) {
                        send_exact_stream(cs, "BUSY\n", 5, 400);
                    } else {
                        char gCopy[320];
                        copy_str_safe(gCopy, sizeof(gCopy), req + 9);
                        char* gf[3];
                        int gfn = split_pipe_fields(gCopy, gf, 3);
                        const char* reqF = (gfn >= 1) ? gf[0] : "";
                        const char* reqT = (gfn >= 2) ? gf[1] : "";
                        uint64_t reqOff = (gfn >= 3) ? (uint64_t)strtoull(gf[2], NULL, 10) : 0;
                        SongUploadJob* ujob = (SongUploadJob*)calloc(1, sizeof(SongUploadJob));
                        if (ujob) {
                            ujob->cs = cs;
                            ujob->offset = reqOff;
                            find_song_path_for_lan(reqF, reqT, ujob->songPath, sizeof(ujob->songPath));
                            lan_lock();
                            if (currentTrackPath[0] != '\0' && strcasecmp(ujob->songPath, currentTrackPath) == 0 && localSnap.covRev != 0) {
                                ujob->hasCov = true;
                                memcpy(ujob->cov565, localCover565, sizeof(ujob->cov565));
                            } else {
                                ujob->hasCov = false;
                            }
                            lan_unlock();
                            gUploadBusy = true;
#ifdef _WIN32
                            if (gUploadThread) { WaitForSingleObject(gUploadThread, 1000); CloseHandle(gUploadThread); gUploadThread = NULL; }
                            gUploadThread = CreateThread(NULL, 0, song_upload_thread_proc, ujob, 0, NULL);
                            if (gUploadThread) keepSocketOpen = true;
#else
                            if (gUploadThreadStarted) { pthread_join(gUploadThread, NULL); gUploadThreadStarted = false; }
                            if (pthread_create(&gUploadThread, NULL, song_upload_thread_proc, ujob) == 0) { gUploadThreadStarted = true; keepSocketOpen = true; }
#endif
                            if (!keepSocketOpen) {
                                gUploadBusy = false;
                                free(ujob);
                            }
                        }
                    }
                } else if (strcmp(req, "COVER") == 0) {
                    uint16_t covCopy[64 * 64];
                    lan_lock();
                    memcpy(covCopy, localCover565, sizeof(covCopy));
                    lan_unlock();
                    send_all_timeout(cs, covCopy, sizeof(covCopy), 1200);
                } else if (strcmp(req, "IDENT") == 0) {
                    send_ident_reply(cs);
                } else if (strncmp(req, "PAIR|", 5) == 0) {
                    handle_pair_payload(req + 5, cIp, now);
                    send_ident_reply(cs);
                } else {
                    if (req[0] != '\0' && strcmp(req, "STATUS") != 0) {
                        push_in_cmd(req);
                        platform_sleep_ms(30);
                    }
                    char reply[768];
                    bake_state_packet(reply, sizeof(reply), false);
                    send_all_timeout(cs, reply, strlen(reply), 450);
                }
                if (!keepSocketOpen) CLOSE_SOCK(cs);
            }
        }

        char activeId[16] = "", activeIp[40] = "";
        uint32_t wantRev = 0, curFetchedRev = 0;
        for (int burst = 0; burst < 8; burst++) {
            OutCmd pending;
            memset(&pending, 0, sizeof(pending));
            lan_lock();
            if (outCmdHead != outCmdTail) {
                pending = outCmdQ[outCmdHead];
                outCmdHead = (outCmdHead + 1) % LAN_CMD_Q_LEN;
            }
            lan_unlock();
            if (pending.cmd[0] == '\0' || pending.ip[0] == '\0') break;

            bool usedTcp = false;
            if (strncmp(pending.cmd, "PAIR|", 5) == 0 || pending.id[0] == '\0' || udpSock == INVALID_SOCK) {
                char resp[768];
                usedTcp = true;
                if (tcp_talk_to_peer(pending.ip, pending.port, pending.cmd, resp, sizeof(resp))) {
                    if (strncmp(resp, "STATE|", 6) == 0) parse_state_fields(resp + 6, platform_get_time_ms());
                } else if (udpSock != INVALID_SOCK && pending.id[0] != '\0') {
                    char ucmd[320];
                    snprintf(ucmd, sizeof(ucmd), "FRTN_CMD|%s|%s", pending.id, pending.cmd);
                    udp_send_str_ip(udpSock, pending.ip, ucmd);
                }
            } else {
                char ucmd[320];
                snprintf(ucmd, sizeof(ucmd), "FRTN_CMD|%s|%s", pending.id, pending.cmd);
                udp_send_str_ip(udpSock, pending.ip, ucmd);
            }
            if (usedTcp) break;
        }

        lan_lock();
        if (lanControlRemote && activeRemoteIdx >= 0 && activeRemoteIdx < pairedDeviceCount && pairedDevices[activeRemoteIdx].online) {
            copy_str_safe(activeId, sizeof(activeId), pairedDevices[activeRemoteIdx].id);
            copy_str_safe(activeIp, sizeof(activeIp), pairedDevices[activeRemoteIdx].ip);
        }
        wantRev = remoteCovRev;
        curFetchedRev = fetchedCovRev;
        lan_unlock();

        if (!lanTxActive && udpSock != INVALID_SOCK && lanControlRemote && activeIp[0] != '\0' && activeId[0] != '\0' && wantRev != 0 && wantRev != curFetchedRev) {
            if (rxCovRev != wantRev || (curFetchedRev == 0 && rxCovMask == 0xFFFFFFFFu)) {
                rxCovRev = wantRev; rxCovMask = 0; rxCovBatch = 0; nextCovReqMs = 0;
            }
            uint32_t missing = ~rxCovMask;
            if (missing != 0 && now >= nextCovReqMs) {
                char creq[96];
                snprintf(creq, sizeof(creq), "FRTN_CMD|%s|COVREQ|%u|%08X", activeId, (unsigned)wantRev, (unsigned)missing);
                udp_send_str_ip(udpSock, activeIp, creq);
                rxCovBatch = 0;
                nextCovReqMs = now + 200;
            }
        }

        platform_sleep_ms(25);
    }

    if (udpSock != INVALID_SOCK) CLOSE_SOCK(udpSock);
    if (tcpListen != INVALID_SOCK) CLOSE_SOCK(tcpListen);
}

#ifdef _WIN32
static DWORD WINAPI lan_thread_proc(LPVOID arg) { (void)arg; lan_worker_loop(); return 0; }
#else
static void* lan_thread_proc(void* arg) { (void)arg; lan_worker_loop(); return NULL; }
#endif

void start_lan_thingy(void) {
    memset(&localSnap, 0, sizeof(localSnap));
    memset(&remoteSnap, 0, sizeof(remoteSnap));
    memset(localCover565, 0, sizeof(localCover565));

    load_self_dev_cfg();
    load_paired_devices();

#ifdef _WIN32
    InitializeCriticalSection(&gLanLock);
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) gWsaReady = true;
    gLanRun = true;
    gLanThread = CreateThread(NULL, 0, lan_thread_proc, NULL, 0, NULL);
#else
    gLanRun = true;
    if (pthread_create(&gLanThread, NULL, lan_thread_proc, NULL) == 0) gLanThreadStarted = true;
#endif
}

void kill_lan_thingy(void) {
    gLanRun = false;
    gDownloadCancel = true;
#ifdef _WIN32
    if (gUploadThread) {
        WaitForSingleObject(gUploadThread, 2000);
        CloseHandle(gUploadThread);
        gUploadThread = NULL;
    }
    if (gDownloadThread) {
        WaitForSingleObject(gDownloadThread, 2000);
        CloseHandle(gDownloadThread);
        gDownloadThread = NULL;
    }
    if (gLanThread) {
        WaitForSingleObject(gLanThread, 1500);
        CloseHandle(gLanThread);
        gLanThread = NULL;
    }
    fr_image_free(&lanTxCoverImg);
    fr_image_free(&lanTxCoverBlurImg);
    hasLanTxCoverImg = false;
    if (gWsaReady) { WSACleanup(); gWsaReady = false; }
    DeleteCriticalSection(&gLanLock);
#else
    if (gUploadThreadStarted) { pthread_join(gUploadThread, NULL); gUploadThreadStarted = false; }
    if (gDownloadThreadStarted) { pthread_join(gDownloadThread, NULL); gDownloadThreadStarted = false; }
    if (gLanThreadStarted) {
        pthread_join(gLanThread, NULL);
        gLanThreadStarted = false;
    }
    fr_image_free(&lanTxCoverImg);
    fr_image_free(&lanTxCoverBlurImg);
    hasLanTxCoverImg = false;
#endif
}

void yeet_lan_cmd(const char* cmd) {
    if (!cmd || cmd[0] == '\0') return;
    char id[16] = "", ip[40] = "";
    int port = LAN_CTRL_PORT;
    lan_lock();
    if (activeRemoteIdx >= 0 && activeRemoteIdx < pairedDeviceCount) {
        copy_str_safe(id, sizeof(id), pairedDevices[activeRemoteIdx].id);
        copy_str_safe(ip, sizeof(ip), pairedDevices[activeRemoteIdx].ip);
        port = (pairedDevices[activeRemoteIdx].port > 0) ? pairedDevices[activeRemoteIdx].port : LAN_CTRL_PORT;
    }
    lan_unlock();
    if (ip[0] != '\0') push_out_cmd(id, ip, port, cmd);
}

void send_lan_remote_play(const char* fileName, const char* title) {
    if (!lanControlRemote) return;
    char cFile[128] = "", cTitle[96] = "", cmd[280];
    clean_pipe_str(just_the_filename(fileName ? fileName : ""), cFile, sizeof(cFile));
    clean_pipe_str((title && title[0]) ? title : cFile, cTitle, sizeof(cTitle));
    snprintf(cmd, sizeof(cmd), "PLAY_REMOTE|%s|%s|%s", cFile, cTitle, myDeviceId);
    yeet_lan_cmd(cmd);
}

//devices sync thingg
static void follow_paired_device_by_id(const char* targetId) {
    if (!targetId || targetId[0] == '\0' || strcmp(targetId, myDeviceId) == 0) return;
    char stId[16] = "", stIp[40] = "";
    int stPort = LAN_CTRL_PORT;
    lan_lock();
    int pIdx = find_dev_by_id(pairedDevices, pairedDeviceCount, targetId);
    if (pIdx >= 0 && pairedDevices[pIdx].online) {
        bool changed = (!lanControlRemote || activeRemoteIdx != pIdx);
        activeRemoteIdx = pIdx;
        lanControlRemote = true;
        lanActiveRemoteType = pairedDevices[pIdx].type;
        lanPeerPlaying = pairedDevices[pIdx].playing;
        lanPeerPaused = pairedDevices[pIdx].paused;
        if (changed) {
            fetchedCovRev = 0;
            remoteCovRev = 0;
            clearLanCoverRequested = true;
        }
        copy_str_safe(stId, sizeof(stId), pairedDevices[pIdx].id);
        copy_str_safe(stIp, sizeof(stIp), pairedDevices[pIdx].ip);
        stPort = (pairedDevices[pIdx].port > 0) ? pairedDevices[pIdx].port : LAN_CTRL_PORT;
    }
    lan_unlock();
    if (stIp[0] != '\0') push_out_cmd(stId, stIp, stPort, "STATUS");
}

static void notify_bystanders_follow(const char* oldDomId, const char* newDomId) {
    if (!newDomId || newDomId[0] == '\0') return;
    char ids[MAX_PAIRED_DEVICES][16];
    char ips[MAX_PAIRED_DEVICES][40];
    int ports[MAX_PAIRED_DEVICES];
    int cnt = 0;
    lan_lock();
    for (int i = 0; i < pairedDeviceCount; i++) {
        if (!pairedDevices[i].online || pairedDevices[i].ip[0] == '\0') continue;
        if (oldDomId && oldDomId[0] != '\0' && strcmp(pairedDevices[i].id, oldDomId) == 0) continue;
        if (strcmp(pairedDevices[i].id, newDomId) == 0) continue;
        copy_str_safe(ids[cnt], sizeof(ids[cnt]), pairedDevices[i].id);
        copy_str_safe(ips[cnt], sizeof(ips[cnt]), pairedDevices[i].ip);
        ports[cnt] = (pairedDevices[i].port > 0) ? pairedDevices[i].port : LAN_CTRL_PORT;
        cnt++;
    }
    lan_unlock();
    if (cnt == 0) return;
    char fcmd[48];
    snprintf(fcmd, sizeof(fcmd), "FOLLOW|%s", newDomId);
    for (int i = 0; i < cnt; i++) push_out_cmd(ids[i], ips[i], ports[i], fcmd);
}

void pick_lan_device(int pairedIdx) {
    if (pairedIdx < 0) {
        char prevId[16] = "", prevIp[40] = "", remFile[128] = "", remTitle[256] = "";
        float remTime = 0.0f;
        int prevPort = LAN_CTRL_PORT;
        bool wasRemote = false;
        bool hasPreCov = false;
        uint16_t preCov565[64 * 64];
        lan_lock();
        if (lanControlRemote && activeRemoteIdx >= 0 && activeRemoteIdx < pairedDeviceCount) {
            wasRemote = true;
            copy_str_safe(prevId, sizeof(prevId), pairedDevices[activeRemoteIdx].id);
            copy_str_safe(prevIp, sizeof(prevIp), pairedDevices[activeRemoteIdx].ip);
            prevPort = (pairedDevices[activeRemoteIdx].port > 0) ? pairedDevices[activeRemoteIdx].port : LAN_CTRL_PORT;
            copy_str_safe(remFile, sizeof(remFile), lanRemoteFile);
            copy_str_safe(remTitle, sizeof(remTitle), lanRemoteTitle);
            remTime = lanRemoteTime;
            if (fetchedCovRev != 0) {
                memcpy(preCov565, rxCovBuf, sizeof(preCov565));
                hasPreCov = true;
            }
        }
        activeRemoteIdx = -1;
        lanControlRemote = false;
        localOverrideUntilMs = platform_get_time_ms() + 6000;
        lan_unlock();

        if (wasRemote) {
            bool needSyncFromPeer = (remFile[0] == '\0' && remTitle[0] == '\0');
            if (prevIp[0] != '\0') {
                char ycmd[64];
                snprintf(ycmd, sizeof(ycmd), needSyncFromPeer ? "YIELD|%s|SYNC" : "YIELD|%s", myDeviceId);
                push_out_cmd(prevId, prevIp, prevPort, ycmd);
            }
            notify_bystanders_follow(prevId, myDeviceId);
            beep_hi_sfx();
            if (!needSyncFromPeer) {
                if (hunt_and_play_song(remFile, remTitle, remTime)) {
                    forceStatePush = true;
                    pop_lil_toast("synced: this PC", 1.6f);
                    return;
                }
                if (prevIp[0] != '\0') {
                    start_lan_song_pull(prevId, prevIp, prevPort, remFile, remTitle, hasPreCov ? preCov565 : NULL);
                }
            }
        }
        pop_lil_toast("activv: this PC", 1.4f);
        return;
    }

    char prevId[16] = "", prevIp[40] = "";
    int prevPort = LAN_CTRL_PORT;
    char targetId[16] = "", targetIp[40] = "", targetName[40] = "";
    char handoffFile[128] = "", handoffTitle[96] = "";
    float handoffPos = 0.0f;
    bool wasRemote = false, alreadyActive = false, hasHandoff = false, isOnline = false;
    int targetPort = LAN_CTRL_PORT;

    lan_lock();
    if (lanControlRemote && activeRemoteIdx >= 0 && activeRemoteIdx < pairedDeviceCount) {
        wasRemote = true;
        alreadyActive = (activeRemoteIdx == pairedIdx);
        copy_str_safe(prevId, sizeof(prevId), pairedDevices[activeRemoteIdx].id);
        copy_str_safe(prevIp, sizeof(prevIp), pairedDevices[activeRemoteIdx].ip);
        prevPort = (pairedDevices[activeRemoteIdx].port > 0) ? pairedDevices[activeRemoteIdx].port : LAN_CTRL_PORT;
    }
    if (!wasRemote && currentTrackPath[0] != '\0' && (isPlaying || currentTrackTitle[0] != '\0')) {
        clean_pipe_str(just_the_filename(currentTrackPath), handoffFile, sizeof(handoffFile));
        clean_pipe_str(currentTrackTitle, handoffTitle, sizeof(handoffTitle));
        handoffPos = songTime;
        hasHandoff = (handoffFile[0] != '\0' || handoffTitle[0] != '\0');
    } else if (wasRemote && (lanRemoteFile[0] != '\0' || lanRemoteTitle[0] != '\0')) {
        clean_pipe_str(lanRemoteFile, handoffFile, sizeof(handoffFile));
        clean_pipe_str(lanRemoteTitle, handoffTitle, sizeof(handoffTitle));
        handoffPos = lanRemoteTime;
        hasHandoff = true;
    }
    if (pairedIdx < pairedDeviceCount) {
        isOnline = pairedDevices[pairedIdx].online;
        copy_str_safe(targetId, sizeof(targetId), pairedDevices[pairedIdx].id);
        copy_str_safe(targetIp, sizeof(targetIp), pairedDevices[pairedIdx].ip);
        copy_str_safe(targetName, sizeof(targetName), pairedDevices[pairedIdx].name);
        targetPort = (pairedDevices[pairedIdx].port > 0) ? pairedDevices[pairedIdx].port : LAN_CTRL_PORT;
        if (isOnline && !alreadyActive) {
            activeRemoteIdx = pairedIdx;
            lanControlRemote = true;
            lanActiveRemoteType = pairedDevices[pairedIdx].type;
            lanPeerPlaying = pairedDevices[pairedIdx].playing;
            lanPeerPaused = pairedDevices[pairedIdx].paused;
            fetchedCovRev = 0;
            remoteCovRev = 0;
            clearLanCoverRequested = true;
        }
    }
    lan_unlock();

    if (!isOnline) { pop_lil_toast("sleeping,,", 1.8f); return; }
    if (alreadyActive) {
        char msg[64];
        snprintf(msg, sizeof(msg), "connectedd: %s!", targetName);
        pop_lil_toast(msg, 1.6f);
        return;
    }

    if (!wasRemote) {
        if (isPlaying && !isPaused) pause_or_unpause_song(true);
        beep_goodbye_sfx();
    } else if (prevIp[0] != '\0') {
        char ycmd[48];
        snprintf(ycmd, sizeof(ycmd), "YIELD|%s", targetId);
        push_out_cmd(prevId, prevIp, prevPort, ycmd);
    }

    if (hasHandoff) {
        char hcmd[280];
        const char* srcId = wasRemote ? prevId : myDeviceId;
        snprintf(hcmd, sizeof(hcmd), "HANDOFF|%s|%.2f|%s|%s", handoffFile, handoffPos, handoffTitle, srcId);
        push_out_cmd(targetId, targetIp, targetPort, hcmd);
    } else {
        push_out_cmd(targetId, targetIp, targetPort, "TAKEOVER");
    }
    notify_bystanders_follow(wasRemote ? prevId : myDeviceId, targetId);
    char msg[64];
    snprintf(msg, sizeof(msg), "connectedd: %s!", targetName);
    pop_lil_toast(msg, 1.8f);
}

void pair_nearby_homie(int nearbyIdx) {
    FrDevice d;
    bool ok = false;
    lan_lock();
    if (nearbyIdx >= 0 && nearbyIdx < nearbyDeviceCount) {
        d = nearbyDevices[nearbyIdx];
        upsert_paired_locked(d.id, d.type, d.name, d.ip, d.port, true, platform_get_time_ms());
        ok = true;
    }
    lan_unlock();
    if (!ok) return;

    char cleanN[40];
    clean_pipe_str(myDeviceName, cleanN, sizeof(cleanN));
    char cmd[96];
    snprintf(cmd, sizeof(cmd), "PAIR|%s|PC|%s|%d", myDeviceId, cleanN, myCtrlPort);
    push_out_cmd(d.id, d.ip, d.port, cmd);

    char msg[64];
    snprintf(msg, sizeof(msg), "paired: %s!", d.name);
    pop_lil_toast(msg, 1.8f);
}

void kick_lan_device(int pairedIdx) {
    lan_lock();
    if (pairedIdx >= 0 && pairedIdx < pairedDeviceCount) {
        if (activeRemoteIdx == pairedIdx) { activeRemoteIdx = -1; lanControlRemote = false; }
        else if (activeRemoteIdx > pairedIdx) activeRemoteIdx--;
        for (int i = pairedIdx; i + 1 < pairedDeviceCount; i++) pairedDevices[i] = pairedDevices[i + 1];
        pairedDeviceCount--;
        save_paired_locked();
    }
    lan_unlock();
    pop_lil_toast("device deleted!", 1.5f);
}

void rename_lan_device(int pairedIdx, const char* newName) {
    if (!newName || newName[0] == '\0') return;
    lan_lock();
    if (pairedIdx >= 0 && pairedIdx < pairedDeviceCount) {
        clean_pipe_str(newName, pairedDevices[pairedIdx].name, sizeof(pairedDevices[pairedIdx].name));
        pairedDevices[pairedIdx].customName = true;
        save_paired_locked();
    }
    lan_unlock();
    pop_lil_toast("renamed!!", 1.4f);
}

void rename_my_pc(const char* newName) {
    if (!newName || newName[0] == '\0') return;
    lan_lock();
    clean_pipe_str(newName, myDeviceName, sizeof(myDeviceName));
    save_self_dev_cfg();
    lan_unlock();
    pop_lil_toast("saved name!", 1.4f);
}

void dibs_local_playback(void) {
    char pauseId[16] = "", pauseIp[40] = "";
    int pausePort = LAN_CTRL_PORT;
    lan_lock();
    localOverrideUntilMs = platform_get_time_ms() + 6000;
    if (lanControlRemote && activeRemoteIdx >= 0 && activeRemoteIdx < pairedDeviceCount) {
        copy_str_safe(pauseId, sizeof(pauseId), pairedDevices[activeRemoteIdx].id);
        copy_str_safe(pauseIp, sizeof(pauseIp), pairedDevices[activeRemoteIdx].ip);
        pausePort = pairedDevices[activeRemoteIdx].port;
    }
    lanControlRemote = false;
    activeRemoteIdx = -1;
    lan_unlock();
    if (pauseIp[0] != '\0') push_out_cmd(pauseId, pauseIp, pausePort, "PAUSE_LOCAL");
}

bool is_any_lan_peer_playing(void) {
    if (lanControlRemote && lanPeerPlaying && !lanPeerPaused) return true;
    bool any = false;
    lan_lock();
    for (int i = 0; i < pairedDeviceCount; i++) {
        if (pairedDevices[i].online && pairedDevices[i].playing && !pairedDevices[i].paused) {
            any = true;
            break;
        }
    }
    lan_unlock();
    return any;
}

void tick_lan_thingy(float dt) {
    static bool wasRemoteLrc = false;
    static char lastRemoteLrcKey[384] = "";

    if (clearLanCoverRequested) {
        clearLanCoverRequested = false;
        hasLanCoverImg = false;
    }

    if (pendingTxCovReady) {
        uint16_t cov565[64 * 64];
        lan_lock();
        memcpy(cov565, pendingTxCov565, sizeof(cov565));
        pendingTxCovReady = false;
        lan_unlock();

        uint32_t* px = (uint32_t*)malloc(64 * 64 * sizeof(uint32_t));
        if (px) {
            for (int i = 0; i < 64 * 64; i++) {
                uint16_t p = cov565[i];
                uint8_t r = (uint8_t)(((p >> 11) & 0x1F) * 255 / 31);
                uint8_t g = (uint8_t)(((p >> 5) & 0x3F) * 255 / 63);
                uint8_t b = (uint8_t)((p & 0x1F) * 255 / 31);
                px[i] = fr_pack_premul(r, g, b, 255);
            }
            fr_image_free(&lanTxCoverImg);
            lanTxCoverImg.w = 64;
            lanTxCoverImg.h = 64;
            lanTxCoverImg.pixels = px;
            hasLanTxCoverImg = true;
            fr_image_free(&lanTxCoverBlurImg);
            if (!lanTxIsUpload) blur_da_cover(&lanTxCoverBlurImg, &lanTxCoverImg, 256, 192);
        }
    }

    if (lanTxActive && isPlaying && !isPaused) {
        pause_or_unpause_song(true);
    }

    if (lanTxDoneNotice) {
        lanTxDoneNotice = false;
        lanTxHoldTimer = 0.0f;
        lanTxActive = false;
        lanTxShowCover = false;
        hasLanTxCoverImg = false;
        fr_image_free(&lanTxCoverImg);
        fr_image_free(&lanTxCoverBlurImg);
        pop_lil_toast(lanTxSavedLabel, 1.8f);
        if (lanTxAutoPlayPending) {
            lanTxAutoPlayPending = false;
            if (lanTxSavedDir[0] != '\0' && lanTxSavedFile[0] != '\0') {
                searchFilter[0] = '\0';
                filesTab = 0;
                open_da_folder(lanTxSavedDir);
                bool playedFromList = false;
                for (int i = 0; i < fileCount; i++) {
                    if (!fileList[i].is_dir && !fileList[i].is_playlist &&
                        strcasecmp(fileList[i].name, lanTxSavedFile) == 0) {
                        play_from_da_list(i);
                        playedFromList = true;
                        break;
                    }
                }
                if (!playedFromList && lanTxSavedFullPath[0] != '\0') {
                    play_da_song_file(lanTxSavedFullPath, TRANS_NONE);
                }
            } else if (lanTxSavedFullPath[0] != '\0') {
                play_da_song_file(lanTxSavedFullPath, TRANS_NONE);
            }
        }
    }
    if (lanTxActive && lanTxHoldTimer > 0.0f) {
        lanTxHoldTimer -= dt;
        if (lanTxHoldTimer <= 0.0f) {
            lanTxHoldTimer = 0.0f;
            lanTxActive = false;
            lanTxShowCover = false;
            hasLanTxCoverImg = false;
            fr_image_free(&lanTxCoverImg);
            fr_image_free(&lanTxCoverBlurImg);
        }
    }
    if (!lanTxActive && !lanTxShowCover) fr_image_free(&lanTxCoverBlurImg);

    if (downloadedCovReady) {
        uint16_t cov565[64 * 64];
        lan_lock();
        memcpy(cov565, downloadedCov565, sizeof(cov565));
        downloadedCovReady = false;
        lan_unlock();

        uint32_t* px = (uint32_t*)malloc(64 * 64 * sizeof(uint32_t));
        if (px) {
            uint64_t sumR = 0, sumG = 0, sumB = 0;
            for (int i = 0; i < 64 * 64; i++) {
                uint16_t p = cov565[i];
                uint8_t r = (uint8_t)(((p >> 11) & 0x1F) * 255 / 31);
                uint8_t g = (uint8_t)(((p >> 5) & 0x3F) * 255 / 63);
                uint8_t b = (uint8_t)((p & 0x1F) * 255 / 31);
                sumR += r; sumG += g; sumB += b;
                px[i] = fr_pack_premul(r, g, b, 255);
            }
            lanCoverAvgR = (uint8_t)(sumR / (64 * 64));
            lanCoverAvgG = (uint8_t)(sumG / (64 * 64));
            lanCoverAvgB = (uint8_t)(sumB / (64 * 64));
            fr_image_free(&lanCoverImg);
            lanCoverImg.w = 64; lanCoverImg.h = 64; lanCoverImg.pixels = px;
            blur_da_cover(&lanCoverBlurImg, &lanCoverImg, 256, 192);
            hasLanCoverImg = true;
        }
    }

    if (localCoverCachedRev != coverRevision) {
        uint16_t tmp[64 * 64];
        crunch_cover_for_lan(tmp);
        lan_lock();
        memcpy(localCover565, tmp, sizeof(tmp));
        localCoverCachedRev = coverRevision;
        lan_unlock();
    }

    lan_lock();
    localSnap.playing  = isPlaying;
    localSnap.paused   = isPaused;
    localSnap.curTime  = songTime;
    localSnap.duration = songDuration;
    localSnap.volume   = volumeGain;
    localSnap.repeat   = repeatEnabled;
    localSnap.shuffle  = shuffleEnabled;
    localSnap.bpm      = detectedBPM;
    localSnap.covRev   = coverRevision;
    localSnap.visFlags = lanLocalVisFlags;
    copy_str_safe(localSnap.title, sizeof(localSnap.title), currentTrackTitle);
    copy_str_safe(localSnap.artist, sizeof(localSnap.artist), currentTrackArtist);
    copy_str_safe(localSnap.album, sizeof(localSnap.album), currentTrackAlbum);
    copy_str_safe(localSnap.fileName, sizeof(localSnap.fileName), currentTrackPath[0] ? just_the_filename(currentTrackPath) : "");

    if (remoteSnapDirty) {
        remoteSnapDirty = false;
        copy_str_safe(lanRemoteTitle, sizeof(lanRemoteTitle), remoteSnap.title);
        copy_str_safe(lanRemoteArtist, sizeof(lanRemoteArtist), remoteSnap.artist);
        copy_str_safe(lanRemoteAlbum, sizeof(lanRemoteAlbum), remoteSnap.album);
        copy_str_safe(lanRemoteFile, sizeof(lanRemoteFile), remoteSnap.fileName);
        lanRemoteTime = remoteSnap.curTime;
        lanRemoteDuration = remoteSnap.duration;
        lanRemoteVolume = remoteSnap.volume;
        lanRemoteRepeat = remoteSnap.repeat;
        lanRemoteShuffle = remoteSnap.shuffle;
        lanRemoteBpm = remoteSnap.bpm;
        lanRemoteVisFlags = remoteSnap.visFlags;
    }

    char cmdBuf[LAN_CMD_Q_LEN][256];
    int cmdCnt = 0;
    while (inCmdHead != inCmdTail && cmdCnt < LAN_CMD_Q_LEN) {
        copy_str_safe(cmdBuf[cmdCnt++], sizeof(cmdBuf[0]), inCmdQ[inCmdHead]);
        inCmdHead = (inCmdHead + 1) % LAN_CMD_Q_LEN;
    }

    char autoStatusId[16] = "", autoStatusIp[40] = "";
    int autoStatusPort = LAN_CTRL_PORT;
    uint64_t now = platform_get_time_ms();
    if (lanControlRemote) {
        if (activeRemoteIdx < 0 || activeRemoteIdx >= pairedDeviceCount || !pairedDevices[activeRemoteIdx].online) {
            lanControlRemote = false;
            activeRemoteIdx = -1;
        }
    } else if ((!isPlaying || isPaused) && now > localOverrideUntilMs) {
        for (int i = 0; i < pairedDeviceCount; i++) {
            if (pairedDevices[i].online && pairedDevices[i].playing && !pairedDevices[i].paused) {
                activeRemoteIdx = i;
                lanControlRemote = true;
                lanActiveRemoteType = pairedDevices[i].type;
                lanPeerPlaying = true;
                lanPeerPaused = false;
                fetchedCovRev = 0;
                remoteCovRev = 0;
                clearLanCoverRequested = true;
                copy_str_safe(autoStatusId, sizeof(autoStatusId), pairedDevices[i].id);
                copy_str_safe(autoStatusIp, sizeof(autoStatusIp), pairedDevices[i].ip);
                autoStatusPort = (pairedDevices[i].port > 0) ? pairedDevices[i].port : LAN_CTRL_PORT;
                break;
            }
        }
    }
    lan_unlock();

    if (autoStatusIp[0] != '\0') push_out_cmd(autoStatusId, autoStatusIp, autoStatusPort, "STATUS");

    if (lanControlRemote && lanPeerPlaying && !lanPeerPaused) {
        lanRemoteTime += dt;
        if (lanRemoteDuration > 0.0f && lanRemoteTime > lanRemoteDuration) lanRemoteTime = lanRemoteDuration;
    }

    for (int i = 0; i < cmdCnt; i++) {
        forceStatePush = true;
        const char* cmd = cmdBuf[i];
        if (strcmp(cmd, "PLAYPAUSE") == 0) {
            if (isPlaying) {
                pause_or_unpause_song(!isPaused);
                if (!isPaused) { lanControlRemote = false; activeRemoteIdx = -1; localOverrideUntilMs = now + 5000; }
            } else if (playCount > 0) {
                int idx = (playingFileIdx >= 0 && playingFileIdx < playCount) ? playingFileIdx : 0;
                lanControlRemote = false; activeRemoteIdx = -1; localOverrideUntilMs = now + 5000;
                play_queue_idx(idx, TRANS_NONE);
            }
        } else if (strncmp(cmd, "PLAY_REMOTE|", 12) == 0) {
            if (lanControlRemote) continue;
            char rCopy[280];
            copy_str_safe(rCopy, sizeof(rCopy), cmd + 12);
            char* rf[3];
            int rfn = split_pipe_fields(rCopy, rf, 3);
            const char* rFile = (rfn >= 1) ? rf[0] : "";
            const char* rTitle = (rfn >= 2) ? rf[1] : "";
            const char* rSrcId = (rfn >= 3) ? rf[2] : "";
            if (!hunt_and_play_song(rFile, rTitle, 0.0f) && rSrcId[0] != '\0') {
                if (isPlaying && !isPaused) pause_or_unpause_song(true);
                queue_lan_song_pull_by_id(rSrcId, rFile, rTitle);
            }
        } else if (strncmp(cmd, "HANDOFF|", 8) == 0 || strncmp(cmd, "HANDOFF_SYNC|", 13) == 0) {
            bool isSilentSync = (strncmp(cmd, "HANDOFF_SYNC|", 13) == 0);
            if (isSilentSync && lanControlRemote) continue;
            lanControlRemote = false; activeRemoteIdx = -1; localOverrideUntilMs = now + 6000;
            if (!isSilentSync) beep_hi_sfx();
            char hCopy[280];
            copy_str_safe(hCopy, sizeof(hCopy), cmd + (isSilentSync ? 13 : 8));
            char* hf[4];
            int hfn = split_pipe_fields(hCopy, hf, 4);
            const char* hFile = (hfn >= 1) ? hf[0] : "";
            float hPos = (hfn >= 2) ? (float)atof(hf[1]) : 0.0f;
            const char* hTitle = (hfn >= 3) ? hf[2] : "";
            const char* hSrcId = (hfn >= 4) ? hf[3] : "";
            if (hunt_and_play_song(hFile, hTitle, hPos)) {
                pop_lil_toast("syncd song !!", 1.6f);
            } else {
                if (hSrcId[0] != '\0') {
                    if (isPlaying && !isPaused) pause_or_unpause_song(true);
                    queue_lan_song_pull_by_id(hSrcId, hFile, hTitle);
                } else if (!isSilentSync) {
                    if (isPlaying && isPaused) pause_or_unpause_song(false);
                    else if (!isPlaying && playCount > 0) {
                        int idx = (playingFileIdx >= 0 && playingFileIdx < playCount) ? playingFileIdx : 0;
                        play_queue_idx(idx, TRANS_NONE);
                    }
                }
            }
        } else if (strcmp(cmd, "TAKEOVER") == 0) {
            lanControlRemote = false; activeRemoteIdx = -1; localOverrideUntilMs = now + 6000;
            beep_hi_sfx();
            if (isPlaying && isPaused) pause_or_unpause_song(false);
            else if (!isPlaying && playCount > 0) {
                int idx = (playingFileIdx >= 0 && playingFileIdx < playCount) ? playingFileIdx : 0;
                play_queue_idx(idx, TRANS_NONE);
            }
        } else if (strcmp(cmd, "YIELD") == 0 || strncmp(cmd, "YIELD|", 6) == 0) {
            float yieldPos = songTime;
            char yFile[128] = "", yTitle[96] = "";
            if (currentTrackPath[0] != '\0' && (isPlaying || currentTrackTitle[0] != '\0')) {
                clean_pipe_str(just_the_filename(currentTrackPath), yFile, sizeof(yFile));
                clean_pipe_str(currentTrackTitle, yTitle, sizeof(yTitle));
            }
            if (isPlaying && !isPaused) pause_or_unpause_song(true);
            localOverrideUntilMs = 0;
            beep_goodbye_sfx();
            if (cmd[5] == '|' && cmd[6] != '\0') {
                char yCopy[64];
                copy_str_safe(yCopy, sizeof(yCopy), cmd + 6);
                char* yf[2];
                int yfn = split_pipe_fields(yCopy, yf, 2);
                const char* newDomId = yf[0];
                bool wantSync = (yfn >= 2 && strcmp(yf[1], "SYNC") == 0);
                if (wantSync && newDomId[0] != '\0' && (yFile[0] != '\0' || yTitle[0] != '\0')) {
                    char sId[16] = "", sIp[40] = "";
                    int sPort = LAN_CTRL_PORT;
                    lan_lock();
                    int pIdx = find_dev_by_id(pairedDevices, pairedDeviceCount, newDomId);
                    if (pIdx >= 0 && pairedDevices[pIdx].online) {
                        copy_str_safe(sId, sizeof(sId), pairedDevices[pIdx].id);
                        copy_str_safe(sIp, sizeof(sIp), pairedDevices[pIdx].ip);
                        sPort = (pairedDevices[pIdx].port > 0) ? pairedDevices[pIdx].port : LAN_CTRL_PORT;
                    }
                    lan_unlock();
                    if (sIp[0] != '\0') {
                        char scmd[280];
                        snprintf(scmd, sizeof(scmd), "HANDOFF_SYNC|%s|%.2f|%s|%s", yFile, yieldPos, yTitle, myDeviceId);
                        push_out_cmd(sId, sIp, sPort, scmd);
                    }
                }
                follow_paired_device_by_id(newDomId);
            }
        } else if (strncmp(cmd, "FOLLOW|", 7) == 0) {
            if (cmd[7] != '\0' && (lanControlRemote || !isPlaying || isPaused)) {
                follow_paired_device_by_id(cmd + 7);
            }
        } else if (strcmp(cmd, "PAUSE_LOCAL") == 0) {
            if (isPlaying && !isPaused) pause_or_unpause_song(true);
        } else if (strcmp(cmd, "NEXT") == 0) {
            int cur = (playingFileIdx >= 0 && playingFileIdx < playCount) ? playingFileIdx : 0;
            int nxt = next_song_idx(cur, 1);
            if (nxt >= 0) play_queue_idx(nxt, TRANS_NEXT);
        } else if (strcmp(cmd, "PREV") == 0) {
            if (isPlaying && songTime > 3.0f) skip_song_to_sec(0.0f);
            else {
                int cur = (playingFileIdx >= 0 && playingFileIdx < playCount) ? playingFileIdx : 0;
                int prv = next_song_idx(cur, -1);
                if (prv >= 0) play_queue_idx(prv, TRANS_PREV);
            }
        } else if (strncmp(cmd, "SEEK|", 5) == 0) {
            if (isPlaying) skip_song_to_sec((float)atof(cmd + 5));
        } else if (strncmp(cmd, "VOL|", 4) == 0) {
            crank_da_volume((float)atof(cmd + 4));
        } else if (strcmp(cmd, "REPEAT") == 0) {
            repeatEnabled = !repeatEnabled;
            appStateDirty = true;
        } else if (strcmp(cmd, "SHUFFLE") == 0) {
            toggle_shuffle_shii(!shuffleEnabled);
        }
    }

    if (lanControlRemote) {
        wasRemoteLrc = true;
        char curKey[384];
        snprintf(curKey, sizeof(curKey), "%s|%s", lanRemoteTitle, lanRemoteArtist);
        if (lanRemoteTitle[0] != '\0' && strcmp(curKey, lastRemoteLrcKey) != 0) {
            copy_str_safe(lastRemoteLrcKey, sizeof(lastRemoteLrcKey), curKey);
            grab_remote_lyrics(lanRemoteTitle, lanRemoteArtist, lanRemoteAlbum, (int)(lanRemoteDuration + 0.5f));
        }
    } else if (wasRemoteLrc) {
        wasRemoteLrc = false;
        lastRemoteLrcKey[0] = '\0';
        lanRemoteVisFlags = 0;
        if (currentTrackPath[0] != '\0') {
            grab_lyrics_for_song(currentTrackPath, currentTrackTitle, currentTrackArtist, currentTrackAlbum, (int)(songDuration + 0.5f));
        }
    }
}
