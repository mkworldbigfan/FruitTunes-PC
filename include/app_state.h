#ifndef APP_STATE_H
#define APP_STATE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <strings.h>
#endif
#include <math.h>
#include "qrcodegen.h"

#ifdef _WIN32
#define PATH_SEP '\\'
#else
#define PATH_SEP '/'
#endif

#define MAX_FILES             3000
#define MAX_FAVS              3000
#define MAX_RECENT_SONGS      32
#define MAX_LRC_LINES         512
#define NUM_WAVE_SAMPLES      220
#define MAX_TOUCH_STARS       48
#define CFG_SETTINGS_COUNT    10
#define CFG_SETTINGS_VIS      6
#define MAX_PAIRED_DEVICES    16
#define MAX_NEARBY_DEVICES    16
#define MAX_MANAGED_PLAYLISTS 64
#define POPUP_W               620
#define POPUP_H               516
#define POPUP_WIN_W           837
#define POPUP_WIN_H           697
#define LRCLIB_API_BASE       "https://lrclib.net"
#define LASTFM_WORKER_BASE    "http://mycoollyricsapi.kirb2109.workers.dev"

typedef enum {
    DEV_TYPE_3DS = 0,
    DEV_TYPE_PC = 1,
    DEV_TYPE_WII = 2,
    DEV_TYPE_PHONE = 3
} FrDeviceType;

typedef struct {
    char id[16];
    FrDeviceType type;
    char name[40];
    char ip[40];
    int port;
    bool online;
    bool playing;
    bool paused;
    bool customName;
    uint64_t lastSeenMs;
} FrDevice;

typedef struct {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
} FrColor;

static inline FrColor fr_rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    FrColor c = { r, g, b, a };
    return c;
}

static inline float step_toward_f(float cur, float target, float maxDelta) {
    if (cur < target) {
        cur += maxDelta;
        return (cur > target) ? target : cur;
    }
    if (cur > target) {
        cur -= maxDelta;
        return (cur < target) ? target : cur;
    }
    return cur;
}

static inline float smoothstep01(float t) {
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    return t * t * (3.0f - 2.0f * t);
}

typedef struct {
    int w;
    int h;
    uint32_t* pixels;
} FrImage;

typedef struct {
    int w;
    int h;
    uint32_t* pixels;
    int clipX0;
    int clipY0;
    int clipX1;
    int clipY1;
} FrCanvas;

typedef struct {
    char name[256];
    char fullPath[1024];
    char title[256];
    char artist[256];
    char album[256];
    bool is_dir;
    bool is_playlist;
    bool meta_loaded;
} FileEntry;

typedef struct {
    float timestamp;
    char text[256];
} LrcLine;

typedef enum {
    TRANS_NONE,
    TRANS_NEXT,
    TRANS_PREV
} TransitionDir;

typedef struct {
    FrImage gustinaIdle[2];
    FrImage gustinaNothing[2];
    FrImage gustinaBopLeft[3];
    FrImage gustinaBopRight[3];
    FrImage agustina3ds[2];
    FrImage agustinaFalling;
    FrImage agustinaGrab[2];

    FrImage popupFrame[2];
    FrImage popupTail[2];
    FrImage lilMenu[2];
    FrImage closeBtn[2];
    FrImage filesBtn[2];
    FrImage lyricsBtn[2];
    FrImage settingsBtn[2];
    FrImage playBtn[2];
    FrImage pausedBtn[2];
    FrImage prevBtn[2];
    FrImage nextBtn[2];

    FrImage font[2];
    FrImage bgTile;
    FrImage iconSong[2];
    FrImage iconArtist[2];
    FrImage iconAlbum[2];
    FrImage iconVolume[2];
    FrImage iconRepeat[2];
    FrImage iconShuffle[2];
    FrImage iconFav[2];
    FrImage iconNotFav[2];
    FrImage iconFolder[2];
    FrImage iconCursor[2];
    FrImage iconSearch[2];
    FrImage iconNameUp[2];
    FrImage iconNameDown[2];
    FrImage iconBracketUp[2];
    FrImage iconBracketDown[2];
    FrImage iconStar[2];
    FrImage icon3ds[2];
    FrImage iconPc[2];
    FrImage iconWii[2];
    FrImage iconPhone[2];
    FrImage iconPair[2];
    FrImage iconLastfm[2];
    FrImage iconPlaylist[2];
    FrImage iconRename[2];
    FrImage iconDelete[2];
    FrImage iconAddSong[2];
    FrImage iconChangePhoto[2];
    FrImage iconCreate[2];
    FrImage iconLock[2];
    FrImage iconUnlock[2];
    FrImage placeholderAlbum;
    FrImage iconWindow[2];
    FrImage iconNotif[2];
    FrImage iconFavNotif[2];
    FrImage iconQ[2];
    FrImage iconE[2];
    FrImage iconLeft[2];
    FrImage iconRight[2];
    FrImage iconBack[2];
    FrImage iconSave[2];
    FrImage iconPlaylistAdding[2];
    FrImage iconDone[2];
    FrImage iconOn[2];
    FrImage iconOff[2];
    FrImage iconOpenFolder[2];
    FrImage iconSpotlight[2];
    FrImage iconAfkMode[2];
    FrImage iconBgm[2];
    FrImage iconCoverFrame[2];
    FrImage iconDevice[2];
    FrImage iconCheck[2];
    FrImage iconWavebar[2];
} Assets;

typedef struct {
    char name[128];
    char path[1024];
    char imagePath[1024];
    int trackCount;
} PlaylistInfo;

// paths or someh
extern char appBaseDir[1024];
extern char appDataDir[1024];
extern char musicRootDir[1024];
extern char currentDir[1024];
extern char activePlaylistPath[1024];

extern Assets gAssets;
void draw_back_icon_pc(float cx, float cy, float targetPx, FrColor col);
extern FrCanvas agustinaCanvas;
extern FrCanvas popupCanvas;

// screeeen
extern int screenW;
extern int screenH;
extern int workLeft;
extern int workTop;
extern int workRight;
extern int workBottom;

// agustina things
extern float agustinaX;
extern float agustinaY;
extern float agustinaVy;
extern bool agustinaPointerDown;
extern bool agustinaAirborne;
extern int agustinaSizePreset;

extern bool popupOpen;
extern float popupAnim;
extern int popupScreenX;
extern int popupScreenY;
extern int popupWindowW;
extern int popupWindowH;
extern int popupView;
extern int global10FpsFrame;

// audio and some settingss
extern volatile bool isPlaying;
extern volatile bool isPaused;
extern volatile bool trackFinished;
extern volatile bool seamlessRepeatWrapped;
extern char currentTrackPath[1024];
extern char currentTrackTitle[256];
extern char currentTrackArtist[256];
extern char currentTrackAlbum[256];
extern volatile float songTime;
extern float songDuration;
extern float volumeGain;
extern float detectedBPM;
extern float beatLpBass;
extern float beatPrevBass;
extern bool repeatEnabled;
extern bool shuffleEnabled;
extern bool lyricsEnabled;
extern bool lightEventEnabled;
extern bool uiSfxEnabled;
extern bool afkModeEnabled;
extern bool pauseBgmEnabled;
extern bool touchStarsEnabled;
extern bool alwaysOnTop;
extern bool discordRpcEnabled;

// covers thing!
extern float fullSongWaveform[NUM_WAVE_SAMPLES];
extern FrImage currentCover;
extern FrImage currentCoverBlur;
extern FrImage prevCover;
extern FrImage nextCover;
extern FrImage oldCover;
extern bool hasPrevCover;
extern bool hasNextCover;
extern bool hasOldCover;
extern TransitionDir coverTransDir;
extern float coverTransProgress;
extern float lyricsViewMix;
extern uint8_t currentCoverAvgR;
extern uint8_t currentCoverAvgG;
extern uint8_t currentCoverAvgB;

extern FrImage previewCover;
extern int previewIdx;
extern char previewTitle[256];
extern char previewArtist[256];
extern char previewAlbum[256];
extern bool previewIsFav;
extern bool previewHasPlCover;

extern LrcLine lrcLines[MAX_LRC_LINES];
extern int lrcLineCount;
extern int currentLrcIndex;
extern float lyricScrollPos;

// files or something
extern FileEntry* allFileList;
extern int allFileCount;
extern FileEntry* fileList;
extern int fileCount;
extern FileEntry* playList;
extern int playCount;
extern int playingFileIdx;
extern int selectedFile;
extern int scrollOffset;
extern int filesTab;
extern int fileSortMode;
extern bool inPlaylistView;
extern char searchFilter[64];
extern bool searchTyping;
extern int deviceRenameTarget;
extern float savedResumePos;

// lastfm stuff
extern char lastfm_username[64];
extern bool lastfm_has_session;
extern bool g_lastfm_login_active;

// lan thing
extern char myDeviceId[16];
extern char myDeviceName[40];
extern FrDevice pairedDevices[MAX_PAIRED_DEVICES];
extern int pairedDeviceCount;
extern FrDevice nearbyDevices[MAX_NEARBY_DEVICES];
extern int nearbyDeviceCount;
extern int activeRemoteIdx;

extern volatile bool lanPeerPlaying;
extern volatile bool lanPeerPaused;
extern volatile bool lanControlRemote;
extern FrDeviceType lanActiveRemoteType;
extern char lanLocalIp[40];
extern char lanRemoteTitle[256];
extern char lanRemoteArtist[256];
extern char lanRemoteAlbum[256];
extern float lanRemoteTime;
extern float lanRemoteDuration;
extern float lanRemoteVolume;
extern bool lanRemoteRepeat;
extern bool lanRemoteShuffle;
extern float lanRemoteBpm;
extern uint8_t lanLocalVisFlags;
extern uint8_t lanRemoteVisFlags;
extern uint32_t coverRevision;
extern FrImage lanCoverImg;
extern FrImage lanCoverBlurImg;
extern bool hasLanCoverImg;
extern uint8_t lanCoverAvgR;
extern uint8_t lanCoverAvgG;
extern uint8_t lanCoverAvgB;
extern volatile bool lanTxActive;
extern volatile bool lanTxIsUpload;
extern volatile float lanTxProgress;
extern bool lanTxShowCover;
extern FrImage lanTxCoverImg;
extern FrImage lanTxCoverBlurImg;
extern bool hasLanTxCoverImg;
extern char lanTxTitle[128];
extern char lanTxArtist[128];
extern char lanTxAlbum[128];

extern bool appRunning;
extern bool appStateDirty;

// fuente de letras genial
void copy_str_safe(char* dst, size_t dstSz, const char* src);
const char* find_last_slash(const char* path);
void url_encode_stuff(const char* src, char* dst, size_t dstSz);
void fr_canvas_init(FrCanvas* c, int w, int h);
void fr_canvas_free(FrCanvas* c);
void fr_canvas_clear(FrCanvas* c, uint32_t premulColor);
void fr_canvas_set_clip(FrCanvas* c, int x0, int y0, int x1, int y1);
void fr_canvas_reset_clip(FrCanvas* c);
void stretch_canvas_to_buf(uint32_t* dst, int dstW, int dstH, const FrCanvas* src);
void fr_image_free(FrImage* img);
void fr_image_clone(FrImage* dst, const FrImage* src);
uint32_t fr_pack_premul(uint8_t r, uint8_t g, uint8_t b, uint8_t a);
int rounded_row_inset(int ly, int h, int r);
void draw_rect(FrCanvas* c, int x, int y, int w, int h, FrColor col);
void draw_round_box(FrCanvas* c, int x, int y, int w, int h, int radius, FrColor col);
void draw_round_pic(FrCanvas* c, const FrImage* img, int x, int y, int w, int h, int radius, float alpha);
void draw_blurry_pan_pic(FrCanvas* c, const FrImage* img, int x, int y, int w, int h, int radius, float panX, float panY, float zoom);
void draw_blurry_pan_pic_alpha(FrCanvas* c, const FrImage* img, int x, int y, int w, int h, int radius, float panX, float panY, float zoom, float alpha);
void draw_scrollin_bg(FrCanvas* c, const FrImage* tile, int x, int y, int w, int h, int radius, float offX, float offY);
void slap_pic(FrCanvas* c, const FrImage* img, float dx, float dy, float scaleX, float scaleY, bool flipX, float alpha, const FrColor* tint, float tintMix);
void slap_pic_centered(FrCanvas* c, const FrImage* img, float cx, float cy, float scaleX, float scaleY, bool flipX, float alpha, const FrColor* tint, float tintMix);
void spin_and_slap_pic(FrCanvas* c, const FrImage* img, float cx, float cy, float scale, float angleRad, float alpha);
void draw_tilted_cover(FrCanvas* c, const FrImage* img, float x0, float y0, float x1, float y1, float y2, float y3, float alpha, bool drawShadow);
void draw_tilted_cover_progress(FrCanvas* c, const FrImage* img, float x0, float y0, float x1, float y1, float y2, float y3, float alpha, bool drawShadow, float colorFrac);

bool has_extension(const char* fn, const char* ext);
void nuke_weird_utf8_chars(const char* src, char* dst, size_t dstSize);
void chop_file_ext(const char* src, char* dst, size_t dstSize);
float how_wide_is_text(float scale, const char* str);
void draw_da_font(FrCanvas* c, float x, float y, float scale, FrColor col, const char* str);
void draw_da_font_centered(FrCanvas* c, float cx, float y, float scale, FrColor col, const char* str);
void draw_scrollin_text(FrCanvas* c, float x, float y, float maxW, float scale, FrColor col, const char* str, float elapsed);
float how_tall_is_lyric(float maxW, float scale, const char* text);
void draw_wrapped_lyric_lines(FrCanvas* c, float cx, float cy, float maxW, float scale, FrColor col, const char* text);

// covers
bool yoink_pic_file(const char* path, FrImage* out);
bool yoink_pic_mem(const uint8_t* data, int len, FrImage* out);
void bake_vinyl_placeholder(FrImage* out, int size, uint8_t r, uint8_t g, uint8_t b);
void blur_da_cover(FrImage* out, const FrImage* src, int dstW, int dstH);
bool load_all_the_stuff(void);
void nuke_all_the_stuff(void);
bool grab_song_cover(const char* filePath, FrImage* out, uint8_t accentR, uint8_t accentG, uint8_t accentB);
void refresh_the_3_covers(TransitionDir dir);
void crunch_cover_for_lan(uint16_t* outPixels);
bool crunch_song_cover_for_lan(const char* filePath, uint16_t* outPixels);

// bpmmmmmm
void reset_bpm_shit(bool resetBpm);
void nudge_beat_after_seek(float sec);
void do_the_bpm_thingy(const float* stereoPcm, int frames, int sampleRate, float blockStartSec);
bool tick_beat_bop_thingy(float songSec, bool* outSideToggle);

// motor de audio? creo
bool wake_up_audio_thingy(void);
void kill_audio_thingy(void);
bool play_da_song_file(const char* filePath, TransitionDir dir);
bool play_da_song_file_at(const char* filePath, TransitionDir dir, float startSec);
void peek_song_preview(const char* filePath, const char* fileName);
void shut_up_audio(void);
void pause_or_unpause_song(bool paused);
void skip_song_to_sec(float targetSec);
void crank_da_volume(float vol);
void tick_audio_thingy(float dt);
void kick_audio_device_reinit(void);
void beep_click_sfx(void);
void beep_vol_sfx(void);
void bonk_squash_sfx(void);
void beep_hi_sfx(void);
void beep_goodbye_sfx(void);

// files
void glue_dir_path(char* out, size_t outSz, const char* dir, const char* name);
const char* just_the_filename(const char* name);
void yoink_song_tags(const char* filePath, const char* fileName,
                     char* outTitle, size_t titleSz,
                     char* outArtist, size_t artistSz,
                     char* outAlbum, size_t albumSz);
void init_filezz(void);
void bring_back_last_song(void);
void free_filezz(void);
void save_ur_stuff(void);
void load_ur_stuff(void);
void open_da_folder(const char* path);
void switch_filezz_tab(int tab);
void filter_and_sort_filezz(void);
void cycle_sort_thingy(void);
void toggle_shuffle_shii(bool enable);
bool is_song_a_fav(const char* fullPath);
bool flip_song_fav(const char* fullPath);
void remember_recent_song(const char* fullPath);
void open_da_playlist(const char* m3uPath);
int grab_all_playlists(PlaylistInfo* out, int maxOut);
bool set_playlist_pic(const char* m3uPath, const char* imgPath);
bool make_new_playlist(const char* name, char* outPath, size_t outSz);
bool rename_da_playlist(const char* oldPath, const char* newName, char* outNewPath, size_t outSz);
bool nuke_da_playlist(const char* m3uPath);
bool is_song_in_playlist(const char* m3uPath, const char* trackFullPath);
bool shove_song_in_playlist(const char* m3uPath, const char* trackFullPath);
bool yeet_song_from_playlist(const char* m3uPath, const char* trackFullPath);
bool flip_song_in_playlist(const char* m3uPath, const char* trackFullPath);
bool go_back_a_folder(void);
void play_from_da_list(int browserIdx);
void play_queue_idx(int idx, TransitionDir dir);
bool hunt_and_play_song(const char* targetFileName, const char* targetTitle, float seekSec);
bool find_song_path_for_lan(const char* targetFileName, const char* targetTitle, char* outFullPath, size_t outSz);
void get_received_songs_dir(char* outDir, size_t outSz);
int next_song_idx(int fromIdx, int step);
void update_lil_preview(void);
void catch_dropped_filezz(const char** paths, int count);

// hola chico como estas que haces aqui
void start_lyrics_thingy(void);
void kill_lyrics_thingy(void);
void grab_lyrics_for_song(const char* songPath, const char* title, const char* artist, const char* album, int durSec);
void grab_remote_lyrics(const char* title, const char* artist, const char* album, int durSec);
void tick_lyrics_thingy(float dt);

// ULTIMO EFE EME
void wake_up_lastfm(void);
void kill_lastfm(void);
void open_lastfm_qr_thing(void);
void close_lastfm_qr_thing(void);
void open_lastfm_in_browser(void);
void tick_lastfm_stuff(float dt);
void reset_lastfm_track_timer(void);
void tell_lastfm_im_listening(void);
void snitch_song_to_lastfm(void);
void draw_lastfm_login_box(int fx, int fy, int fw, int fh);

// sync
void start_lan_thingy(void);
void kill_lan_thingy(void);
void tick_lan_thingy(float dt);
void yeet_lan_cmd(const char* cmd);
void send_lan_remote_play(const char* fileName, const char* title);
void pick_lan_device(int pairedIdx);
void pair_nearby_homie(int nearbyIdx);
void kick_lan_device(int pairedIdx);
void rename_lan_device(int pairedIdx, const char* newName);
void rename_my_pc(const char* newName);
void dibs_local_playback(void);
bool is_any_lan_peer_playing(void);

// mi mejor amiga agustina
void setup_ui_stuff(void);
void ui_set_agustina_size(int preset);
void cleanup_ui_stuff(void);
void tick_ui_stuff(float dt);
void do_media_key_cmd(int cmd);
void draw_agustina_canvas(void);
void draw_popup_thing(void);
void poke_agustina_down(int screenX, int screenY, int button, bool shiftHeld);
void drag_agustina_around(int screenX, int screenY);
void let_go_of_agustina(int screenX, int screenY, int button, bool shiftHeld);
void ui_click_down(int x, int y, int button, bool doubleClick);
void ui_hover_move(int x, int y, bool leftDown);
void ui_click_up(int x, int y, int button);
void ui_scroll_wheel(int x, int y, int delta);
void ui_typed_char(uint32_t cp);
void ui_pressed_key(int keyCode, bool shiftHeld);
void pop_click_stars(float x, float y);
void squish_agustina(void);
void pop_lil_toast(const char* msg, float dur);

void smtc_init(void* hwnd);
void smtc_tick(void);
void smtc_shutdown(void);

void wake_up_discord_rpc(void);
void kill_discord_rpc(void);
void tick_discord_rpc(float dt);

uint64_t platform_get_time_ms(void);
void platform_sleep_ms(int ms);
void platform_get_exe_dir(char* out, size_t outSz);
void platform_get_default_music_dir(char* out, size_t outSz);
void platform_ensure_dir(const char* path);
bool platform_pick_folder(const char* initialDir, char* out, size_t outSz);
bool platform_pick_image_file(char* out, size_t outSz);
char* platform_http_get_status(const char* url, int* outStatus, size_t* outLen);
void platform_open_url(const char* url);
void platform_update_work_area(void);
void platform_apply_always_on_top(bool onTop);
void platform_open_context_menu(int screenX, int screenY);
int platform_run_loop(void);

#define FR_KEY_ESC       1
#define FR_KEY_SPACE     2
#define FR_KEY_ENTER     3
#define FR_KEY_BACKSPACE 4
#define FR_KEY_TAB       5
#define FR_KEY_LEFT      6
#define FR_KEY_RIGHT     7
#define FR_KEY_UP        8
#define FR_KEY_DOWN      9

#endif
