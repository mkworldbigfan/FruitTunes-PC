#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <initguid.h>
#include <windows.h>
#include <objbase.h>
#include <roapi.h>
#include <winstring.h>
#include <windows.foundation.h>
#include <windows.media.h>
#include <windows.storage.streams.h>
#include <systemmediatransportcontrolsinterop.h>
#include "app_state.h"

typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControls ISmtc;
typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControls2 ISmtc2;
typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControlsDisplayUpdater IUpd;
typedef __x_ABI_CWindows_CMedia_CIMusicDisplayProperties IMusic;
typedef __x_ABI_CWindows_CMedia_CIMusicDisplayProperties2 IMusic2;
typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControlsTimelineProperties ITimeline;
typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControlsButtonPressedEventArgs IBtnArgs;
typedef __x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStream IRandStream;
typedef __x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStreamReference IStreamRef;
typedef __x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStreamReferenceStatics IStreamRefStatics;

#define HANDLER_IID IID___FITypedEventHandler_2_Windows__CMedia__CSystemMediaTransportControls_Windows__CMedia__CSystemMediaTransportControlsButtonPressedEventArgs
typedef __FITypedEventHandler_2_Windows__CMedia__CSystemMediaTransportControls_Windows__CMedia__CSystemMediaTransportControlsButtonPressedEventArgs IBtnHandler;
typedef __FITypedEventHandler_2_Windows__CMedia__CSystemMediaTransportControls_Windows__CMedia__CSystemMediaTransportControlsButtonPressedEventArgsVtbl IBtnHandlerVtbl;

#define REL(p) do { if (p) { IUnknown_Release((IUnknown*)(p)); (p) = NULL; } } while (0)

static const GUID kIidAgile = { 0x94ea2b94, 0xe9cc, 0x49e0, { 0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90 } };

static ISmtc* gSmtc = NULL;
static ISmtc2* gSmtc2 = NULL;
static bool gRoInit = false;
static EventRegistrationToken gBtnToken;
static volatile LONG gPending = -1;

static char gLastTitle[256], gLastArtist[256], gLastAlbum[256];
static const void* gLastCoverPtr = NULL;
static int gLastCoverW = 0;
static uint32_t gLastCoverRev = 0;
static int gLastStatus = -1;
static bool gHaveMeta = false;
static float gLastDur = -1.0f;
static float gLastPos = 0.0f;
static ULONGLONG gLastPosTick = 0;

typedef struct { const IBtnHandlerVtbl* lpVtbl; } BtnHandler;

static HRESULT STDMETHODCALLTYPE bh_qi(IBtnHandler* This, REFIID riid, void** out) {
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &HANDLER_IID) || IsEqualGUID(riid, &kIidAgile)) {
        *out = This;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE bh_addref(IBtnHandler* This) { (void)This; return 2; }
static ULONG STDMETHODCALLTYPE bh_release(IBtnHandler* This) { (void)This; return 1; }
static HRESULT STDMETHODCALLTYPE bh_invoke(IBtnHandler* This, ISmtc* sender, IBtnArgs* args) {
    (void)This; (void)sender;
    __x_ABI_CWindows_CMedia_CSystemMediaTransportControlsButton b;
    if (FAILED(__x_ABI_CWindows_CMedia_CISystemMediaTransportControlsButtonPressedEventArgs_get_Button(args, &b))) return S_OK;
    LONG cmd = -1;
    switch (b) {
        case SystemMediaTransportControlsButton_Play:     cmd = 0; break;
        case SystemMediaTransportControlsButton_Pause:    cmd = 1; break;
        case SystemMediaTransportControlsButton_Stop:     cmd = 1; break;
        case SystemMediaTransportControlsButton_Next:     cmd = 2; break;
        case SystemMediaTransportControlsButton_Previous: cmd = 3; break;
        default: break;
    }
    if (cmd >= 0) InterlockedExchange(&gPending, cmd);
    return S_OK;
}

static const IBtnHandlerVtbl kBtnVtbl = { bh_qi, bh_addref, bh_release, bh_invoke };
static BtnHandler gBtnHandler = { &kBtnVtbl };

//holy shit! its a lot of helpers!
static HSTRING mk_hstr(const WCHAR* s) {
    HSTRING h = NULL;
    WindowsCreateString(s, (UINT32)wcslen(s), &h);
    return h;
}

static HSTRING mk_hstr_utf8(const char* s) {
    WCHAR buf[600];
    int n = MultiByteToWideChar(CP_UTF8, 0, s ? s : "", -1, buf, 600);
    if (n <= 0) { buf[0] = 0; }
    HSTRING h = NULL;
    WindowsCreateString(buf, (UINT32)wcslen(buf), &h);
    return h;
}

static void put_u16(uint8_t* p, unsigned v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static void put_u32(uint8_t* p, unsigned v) {
    put_u16(p, v & 0xFFFF);
    put_u16(p + 2, (v >> 16) & 0xFFFF);
}

static HGLOBAL build_cover_bmp_hglobal(const FrImage* im, size_t* outSize) {
    if (outSize) *outSize = 0;
    if (!im || !im->pixels || im->w <= 0 || im->h <= 0) return NULL;
    int step = 1;
    int big = (im->w > im->h) ? im->w : im->h;
    if (big > 600) step = (big + 599) / 600;
    int ow = im->w / step, oh = im->h / step;
    if (ow <= 0 || oh <= 0) return NULL;
    int rowBytes = (ow * 3 + 3) & ~3;
    size_t imgBytes = (size_t)rowBytes * (size_t)oh;
    size_t totalBytes = 54 + imgBytes;

    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, totalBytes);
    if (!hMem) return NULL;
    uint8_t* dst = (uint8_t*)GlobalLock(hMem);
    if (!dst) { GlobalFree(hMem); return NULL; }
    memset(dst, 0, totalBytes);

    dst[0] = 'B'; dst[1] = 'M';
    put_u32(dst + 2, (unsigned)totalBytes);
    put_u32(dst + 10, 54);
    put_u32(dst + 14, 40);
    put_u32(dst + 18, (unsigned)ow);
    put_u32(dst + 22, (unsigned)oh);
    put_u16(dst + 26, 1);
    put_u16(dst + 28, 24);
    put_u32(dst + 34, (unsigned)imgBytes);
    put_u32(dst + 38, 2835);
    put_u32(dst + 42, 2835);

    uint8_t* out = dst + 54;
    for (int y = oh - 1; y >= 0; y--) {
        for (int x = 0; x < ow; x++) {
            uint32_t p = im->pixels[(y * step) * im->w + (x * step)];
            out[x * 3 + 0] = (uint8_t)(p & 0xFF);
            out[x * 3 + 1] = (uint8_t)((p >> 8) & 0xFF);
            out[x * 3 + 2] = (uint8_t)((p >> 16) & 0xFF);
        }
        out += rowBytes;
    }

    GlobalUnlock(hMem);
    if (outSize) *outSize = totalBytes;
    return hMem;
}

static void set_thumbnail(IUpd* upd, const FrImage* cover) {
    typedef HRESULT (WINAPI *CreateRasOverStreamFn)(IStream*, int, REFIID, void**);
    static CreateRasOverStreamFn fnCreateRas = NULL;
    static bool shcoreTried = false;
    if (!shcoreTried) {
        shcoreTried = true;
        HMODULE shc = LoadLibraryA("shcore.dll");
        if (shc) {
            fnCreateRas = (CreateRasOverStreamFn)(void*)GetProcAddress(shc, "CreateRandomAccessStreamOverStream");
        }
    }
    if (!fnCreateRas) return;

    size_t bmpBytes = 0;
    HGLOBAL hMem = build_cover_bmp_hglobal(cover, &bmpBytes);
    if (!hMem) return;

    IStream* pStream = NULL;
    if (FAILED(CreateStreamOnHGlobal(hMem, TRUE, &pStream)) || !pStream) {
        GlobalFree(hMem);
        return;
    }
    ULARGE_INTEGER uli;
    uli.QuadPart = (ULONGLONG)bmpBytes;
    IStream_SetSize(pStream, uli);

    IRandStream* ras = NULL;
    HRESULT hr = fnCreateRas(pStream, 0, &IID___x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStream, (void**)&ras);
    REL(pStream);
    if (FAILED(hr) || !ras) return;

    HSTRING hCls = mk_hstr(RuntimeClass_Windows_Storage_Streams_RandomAccessStreamReference);
    IStreamRefStatics* st = NULL;
    hr = RoGetActivationFactory(hCls, &IID___x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStreamReferenceStatics, (void**)&st);
    WindowsDeleteString(hCls);
    if (SUCCEEDED(hr) && st) {
        IStreamRef* ref = NULL;
        if (SUCCEEDED(__x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStreamReferenceStatics_CreateFromStream(st, ras, &ref)) && ref) {
            __x_ABI_CWindows_CMedia_CISystemMediaTransportControlsDisplayUpdater_put_Thumbnail(upd, ref);
            REL(ref);
        }
        REL(st);
    }
    REL(ras);
}

static void push_metadata(const char* title, const char* artist, const char* album, const FrImage* cover) {
    IUpd* upd = NULL;
    if (FAILED(__x_ABI_CWindows_CMedia_CISystemMediaTransportControls_get_DisplayUpdater(gSmtc, &upd)) || !upd) return;
    __x_ABI_CWindows_CMedia_CISystemMediaTransportControlsDisplayUpdater_put_Type(upd, MediaPlaybackType_Music);
    IMusic* mp = NULL;
    if (SUCCEEDED(__x_ABI_CWindows_CMedia_CISystemMediaTransportControlsDisplayUpdater_get_MusicProperties(upd, &mp)) && mp) {
        HSTRING t = mk_hstr_utf8(title);
        HSTRING a = mk_hstr_utf8(artist);
        HSTRING b = mk_hstr_utf8(album);
        __x_ABI_CWindows_CMedia_CIMusicDisplayProperties_put_Title(mp, t);
        __x_ABI_CWindows_CMedia_CIMusicDisplayProperties_put_Artist(mp, a);
        __x_ABI_CWindows_CMedia_CIMusicDisplayProperties_put_AlbumArtist(mp, a);
        IMusic2* mp2 = NULL;
        if (SUCCEEDED(IUnknown_QueryInterface((IUnknown*)mp, &IID___x_ABI_CWindows_CMedia_CIMusicDisplayProperties2, (void**)&mp2)) && mp2) {
            __x_ABI_CWindows_CMedia_CIMusicDisplayProperties2_put_AlbumTitle(mp2, b);
            REL(mp2);
        }
        WindowsDeleteString(t);
        WindowsDeleteString(a);
        WindowsDeleteString(b);
        REL(mp);
    }
    if (cover && cover->pixels) set_thumbnail(upd, cover);
    __x_ABI_CWindows_CMedia_CISystemMediaTransportControlsDisplayUpdater_Update(upd);
    REL(upd);
}

static void push_timeline(float pos, float dur) {
    if (!gSmtc2 || dur <= 0.0f) return;
    HSTRING h = mk_hstr(L"Windows.Media.SystemMediaTransportControlsTimelineProperties");
    IInspectable* insp = NULL;
    HRESULT hr = RoActivateInstance(h, &insp);
    WindowsDeleteString(h);
    if (FAILED(hr) || !insp) return;
    ITimeline* tl = NULL;
    if (SUCCEEDED(IUnknown_QueryInterface((IUnknown*)insp, &IID___x_ABI_CWindows_CMedia_CISystemMediaTransportControlsTimelineProperties, (void**)&tl)) && tl) {
        __x_ABI_CWindows_CFoundation_CTimeSpan zero, end, p;
        zero.Duration = 0;
        end.Duration = (INT64)((double)dur * 10000000.0);
        if (pos < 0.0f) pos = 0.0f;
        if (pos > dur) pos = dur;
        p.Duration = (INT64)((double)pos * 10000000.0);
        __x_ABI_CWindows_CMedia_CISystemMediaTransportControlsTimelineProperties_put_StartTime(tl, zero);
        __x_ABI_CWindows_CMedia_CISystemMediaTransportControlsTimelineProperties_put_MinSeekTime(tl, zero);
        __x_ABI_CWindows_CMedia_CISystemMediaTransportControlsTimelineProperties_put_EndTime(tl, end);
        __x_ABI_CWindows_CMedia_CISystemMediaTransportControlsTimelineProperties_put_MaxSeekTime(tl, end);
        __x_ABI_CWindows_CMedia_CISystemMediaTransportControlsTimelineProperties_put_Position(tl, p);
        __x_ABI_CWindows_CMedia_CISystemMediaTransportControls2_UpdateTimelineProperties(gSmtc2, tl);
        REL(tl);
    }
    IUnknown_Release((IUnknown*)insp);
}

void smtc_init(void* hwndPtr) {
    HWND hwnd = (HWND)hwndPtr;
    if (!hwnd || gSmtc) return;
    if (!gRoInit) {
        HRESULT hrRo = RoInitialize(RO_INIT_SINGLETHREADED);
        if (SUCCEEDED(hrRo)) gRoInit = true;
    }
    HSTRING cls = mk_hstr(L"Windows.Media.SystemMediaTransportControls");
    ISystemMediaTransportControlsInterop* interop = NULL;
    HRESULT hr = RoGetActivationFactory(cls, &IID_ISystemMediaTransportControlsInterop, (void**)&interop);
    WindowsDeleteString(cls);
    if (FAILED(hr) || !interop) return;
    ISmtc* s = NULL;
    hr = interop->lpVtbl->GetForWindow(interop, hwnd, &IID___x_ABI_CWindows_CMedia_CISystemMediaTransportControls, (void**)&s);
    REL(interop);
    if (FAILED(hr) || !s) return;
    gSmtc = s;
    IUnknown_QueryInterface((IUnknown*)gSmtc, &IID___x_ABI_CWindows_CMedia_CISystemMediaTransportControls2, (void**)&gSmtc2);

    __x_ABI_CWindows_CMedia_CISystemMediaTransportControls_put_IsEnabled(gSmtc, TRUE);
    __x_ABI_CWindows_CMedia_CISystemMediaTransportControls_put_IsPlayEnabled(gSmtc, TRUE);
    __x_ABI_CWindows_CMedia_CISystemMediaTransportControls_put_IsPauseEnabled(gSmtc, TRUE);
    __x_ABI_CWindows_CMedia_CISystemMediaTransportControls_put_IsNextEnabled(gSmtc, TRUE);
    __x_ABI_CWindows_CMedia_CISystemMediaTransportControls_put_IsPreviousEnabled(gSmtc, TRUE);
    __x_ABI_CWindows_CMedia_CISystemMediaTransportControls_put_IsStopEnabled(gSmtc, FALSE);
    __x_ABI_CWindows_CMedia_CISystemMediaTransportControls_add_ButtonPressed(gSmtc, (IBtnHandler*)&gBtnHandler, &gBtnToken);
}

void smtc_tick(void) {
    if (!gSmtc) return;

    LONG cmd = InterlockedExchange(&gPending, -1);
    if (cmd >= 0) do_media_key_cmd((int)cmd);

    bool rem = lanControlRemote;
    const char* title = rem ? lanRemoteTitle : currentTrackTitle;
    const char* artist = rem ? lanRemoteArtist : currentTrackArtist;
    const char* album = rem ? lanRemoteAlbum : currentTrackAlbum;
    const FrImage* cover = (rem && hasLanCoverImg) ? &lanCoverImg : &currentCover;

    bool hasTrack = rem ? true : (isPlaying || currentTrackPath[0] != '\0');
    bool playing = rem ? (lanPeerPlaying && !lanPeerPaused) : (isPlaying && !isPaused);
    float pos = rem ? lanRemoteTime : songTime;
    float dur = rem ? lanRemoteDuration : songDuration;

    int status = !hasTrack ? (int)MediaPlaybackStatus_Closed
               : (playing ? (int)MediaPlaybackStatus_Playing : (int)MediaPlaybackStatus_Paused);

    bool metaChanged = !gHaveMeta
        || strcmp(gLastTitle, title) != 0 || strcmp(gLastArtist, artist) != 0 || strcmp(gLastAlbum, album) != 0
        || gLastCoverPtr != (const void*)cover->pixels || gLastCoverW != cover->w || gLastCoverRev != coverRevision;

    if (metaChanged && hasTrack) {
        push_metadata(title, artist, album, cover);
        copy_str_safe(gLastTitle, sizeof(gLastTitle), title);
        copy_str_safe(gLastArtist, sizeof(gLastArtist), artist);
        copy_str_safe(gLastAlbum, sizeof(gLastAlbum), album);
        gLastCoverPtr = (const void*)cover->pixels;
        gLastCoverW = cover->w;
        gLastCoverRev = coverRevision;
        gHaveMeta = true;
        gLastDur = -1.0f;
    }

    bool statusChanged = (status != gLastStatus);
    if (statusChanged) {
        __x_ABI_CWindows_CMedia_CISystemMediaTransportControls_put_PlaybackStatus(gSmtc, (__x_ABI_CWindows_CMedia_CMediaPlaybackStatus)status);
        gLastStatus = status;
    }

    if (hasTrack && dur > 0.0f) {
        ULONGLONG now = GetTickCount64();
        float expected = gLastPos + (playing ? (float)(now - gLastPosTick) / 1000.0f : 0.0f);
        bool jumped = fabsf(pos - expected) > 1.5f;
        if (statusChanged || metaChanged || jumped || fabsf(dur - gLastDur) > 0.5f) {
            push_timeline(pos, dur);
            gLastPos = pos;
            gLastPosTick = now;
            gLastDur = dur;
        }
    }
}

void smtc_shutdown(void) {
    if (gSmtc) {
        __x_ABI_CWindows_CMedia_CISystemMediaTransportControls_remove_ButtonPressed(gSmtc, gBtnToken);
        __x_ABI_CWindows_CMedia_CISystemMediaTransportControls_put_PlaybackStatus(gSmtc, MediaPlaybackStatus_Closed);
        REL(gSmtc2);
        REL(gSmtc);
    }
    if (gRoInit) {
        RoUninitialize();
        gRoInit = false;
    }
}
