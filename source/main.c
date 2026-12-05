#include "app_state.h"
#include <time.h>

char appBaseDir[1024] = ".";
char appDataDir[1024] = ".";
char musicRootDir[1024] = ".";
char currentDir[1024] = ".";
char activePlaylistPath[1024] = "";

Assets gAssets;
FrCanvas agustinaCanvas = { 0 };
FrCanvas popupCanvas = { 0 };

int screenW = 1920;
int screenH = 1080;
int workLeft = 0;
int workTop = 0;
int workRight = 1920;
int workBottom = 1040;

float agustinaX = 0.0f;
float agustinaY = 0.0f;
float agustinaVy = 0.0f;
bool agustinaPointerDown = false;
bool agustinaAirborne = false;
int agustinaSizePreset = 1;

bool popupOpen = false;
float popupAnim = 0.0f;
int popupScreenX = 0;
int popupScreenY = 0;
int popupWindowW = POPUP_WIN_W;
int popupWindowH = POPUP_WIN_H;
int popupView = 0;
int global10FpsFrame = 0;

volatile bool isPlaying = false;
volatile bool isPaused = false;
volatile bool trackFinished = false;
volatile bool seamlessRepeatWrapped = false;
char currentTrackPath[1024] = "";
char currentTrackTitle[256] = "Unknown Song";
char currentTrackArtist[256] = "Unknown Artist";
char currentTrackAlbum[256] = "Unknown Album";
volatile float songTime = 0.0f;
float songDuration = 0.0f;
float volumeGain = 1.0f;
float detectedBPM = 120.0f;
float beatLpBass = 0.0f;
float beatPrevBass = 0.0f;
bool repeatEnabled = false;
bool shuffleEnabled = false;
bool lyricsEnabled = true;
bool lightEventEnabled = true;
bool uiSfxEnabled = true;
bool afkModeEnabled = true;
bool pauseBgmEnabled = true;
bool touchStarsEnabled = true;
bool alwaysOnTop = true;
bool discordRpcEnabled = true;

float fullSongWaveform[NUM_WAVE_SAMPLES];
FrImage currentCover = { 0 };
FrImage currentCoverBlur = { 0 };
FrImage prevCover = { 0 };
FrImage nextCover = { 0 };
FrImage oldCover = { 0 };
bool hasPrevCover = false;
bool hasNextCover = false;
bool hasOldCover = false;
TransitionDir coverTransDir = TRANS_NONE;
float coverTransProgress = 1.0f;
float lyricsViewMix = 0.0f;
uint8_t currentCoverAvgR = 255;
uint8_t currentCoverAvgG = 60;
uint8_t currentCoverAvgB = 180;

FrImage previewCover = { 0 };
int previewIdx = -1;
char previewTitle[256] = "-";
char previewArtist[256] = "-";
char previewAlbum[256] = "-";
bool previewIsFav = false;
bool previewHasPlCover = false;

LrcLine lrcLines[MAX_LRC_LINES];
int lrcLineCount = 0;
int currentLrcIndex = -1;
float lyricScrollPos = -1.0f;

FileEntry* allFileList = NULL;
int allFileCount = 0;
FileEntry* fileList = NULL;
int fileCount = 0;
FileEntry* playList = NULL;
int playCount = 0;
int playingFileIdx = -1;
int selectedFile = 0;
int scrollOffset = 0;
int filesTab = 0;
int fileSortMode = 0;
bool inPlaylistView = false;
char searchFilter[64] = "";
bool searchTyping = false;
int deviceRenameTarget = -2;
float savedResumePos = 0.0f;

char myDeviceId[16] = "";
char myDeviceName[40] = "my PC";
FrDevice pairedDevices[MAX_PAIRED_DEVICES];
int pairedDeviceCount = 0;
FrDevice nearbyDevices[MAX_NEARBY_DEVICES];
int nearbyDeviceCount = 0;
int activeRemoteIdx = -1;

volatile bool lanPeerPlaying = false;
volatile bool lanPeerPaused = true;
volatile bool lanControlRemote = false;
FrDeviceType lanActiveRemoteType = DEV_TYPE_3DS;
char lanLocalIp[40] = "";
char lanRemoteTitle[256] = "";
char lanRemoteArtist[256] = "";
char lanRemoteAlbum[256] = "";
float lanRemoteTime = 0.0f;
float lanRemoteDuration = 0.0f;
float lanRemoteVolume = 1.0f;
bool lanRemoteRepeat = false;
bool lanRemoteShuffle = false;
float lanRemoteBpm = 120.0f;
uint8_t lanLocalVisFlags = 0;
uint8_t lanRemoteVisFlags = 0;
uint8_t lanCoverAvgR = 90;
uint8_t lanCoverAvgG = 90;
uint8_t lanCoverAvgB = 110;
uint32_t coverRevision = 1;

bool appRunning = true;
bool appStateDirty = false;

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    srand((unsigned int)time(NULL));
    for (int i = 0; i < NUM_WAVE_SAMPLES; i++) fullSongWaveform[i] = 0.22f;

    platform_get_exe_dir(appBaseDir, sizeof(appBaseDir));
    glue_dir_path(appDataDir, sizeof(appDataDir), appBaseDir, "data");

    if (!load_all_the_stuff()) {
        return 1;
    }

    init_filezz();
    wake_up_audio_thingy();
    start_lyrics_thingy();
    wake_up_lastfm();
    wake_up_discord_rpc();
    bring_back_last_song();
    start_lan_thingy();
    setup_ui_stuff();

    int rc = platform_run_loop();

    kill_lan_thingy();
    kill_discord_rpc();
    kill_lastfm();
    kill_lyrics_thingy();
    kill_audio_thingy();
    free_filezz();
    cleanup_ui_stuff();
    nuke_all_the_stuff();
    fr_canvas_free(&agustinaCanvas);
    fr_canvas_free(&popupCanvas);
    return rc;
}
