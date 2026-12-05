#include "app_state.h"

#define STB_VORBIS_HEADER_ONLY
#include "../third_party/stb_vorbis.c"
#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#include "../third_party/miniaudio.h"
#undef STB_VORBIS_HEADER_ONLY
#include "../third_party/stb_vorbis.c"

#ifdef _WIN32
#include <objbase.h>
#endif

static ma_device gDevice;
static bool gDeviceReady = false;
static ma_mutex gAudioMutex;
static bool gAudioMutexReady = false;
static ma_thread gReinitThread;
static bool gReinitThreadStarted = false;
static volatile bool gReinitThreadRun = false;
static volatile bool gReinitInProgress = false;
static volatile bool gNeedAudioReinit = false;
static volatile uint32_t gAudioCallbackTicks = 0;
static uint32_t gLastSeenCallbackTicks = 0;
static float gAudioStallTimer = 0.0f;
static float gAudioReinitCooldown = 0.0f;

static ma_decoder* gTrackDec = NULL;
static uint64_t gTrackTotalFrames = 0;
static uint64_t gTrackCursorFrames = 0;
static int gTrackSampleRate = 44100;

static ma_decoder* gPauseDec = NULL;
static float gPauseBgmVol = 0.0f;

typedef struct {
    float* pcm;
    uint32_t frames;
} SfxClip;

typedef struct {
    const SfxClip* clip;
    uint32_t pos;
    float gain;
    bool active;
} SfxVoice;

#define MAX_SFX_VOICES 12
static SfxClip gSfxClick = { NULL, 0 };
static SfxClip gSfxVol = { NULL, 0 };
static SfxClip gSfxSquash = { NULL, 0 };
static SfxClip gSfxHi = { NULL, 0 };
static SfxClip gSfxGoodbye = { NULL, 0 };
static SfxVoice gVoices[MAX_SFX_VOICES];

static void load_sfx_clip(const char* rel, SfxClip* out) {
    char full[1280];
    snprintf(full, sizeof(full), "%s%cassets%c%s", appBaseDir, PATH_SEP, PATH_SEP, rel);
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 2, 44100);
    ma_uint64 frameCount = 0;
    void* pFrames = NULL;
    if (ma_decode_file(full, &cfg, &frameCount, &pFrames) == MA_SUCCESS && pFrames && frameCount > 0) {
        float* pcm = (float*)pFrames;
        ma_uint64 total = frameCount * 2;
        float peak = 0.0f;
        for (ma_uint64 i = 0; i < total; i++) {
            float a = fabsf(pcm[i]);
            if (a > peak) peak = a;
        }
        if (peak > 0.002f && peak < 0.85f) {
            float boost = 0.85f / peak;
            if (boost > 3.0f) boost = 3.0f;
            for (ma_uint64 i = 0; i < total; i++) {
                pcm[i] *= boost;
                if (pcm[i] > 0.95f) pcm[i] = 0.95f;
                else if (pcm[i] < -0.95f) pcm[i] = -0.95f;
            }
        }
        out->pcm = pcm;
        out->frames = (uint32_t)frameCount;
    }
}

static void free_sfx_clip(SfxClip* c) {
    if (c && c->pcm) {
        ma_free(c->pcm, NULL);
        c->pcm = NULL;
        c->frames = 0;
    }
}

static void fire_sfx_clip(const SfxClip* clip, float gain) {
    if (!uiSfxEnabled || !clip || !clip->pcm || clip->frames == 0 || !gAudioMutexReady) return;
    ma_mutex_lock(&gAudioMutex);
    int slot = 0;
    for (int i = 0; i < MAX_SFX_VOICES; i++) {
        if (!gVoices[i].active) { slot = i; break; }
    }
    gVoices[slot].clip = clip;
    gVoices[slot].pos = 0;
    gVoices[slot].gain = gain;
    gVoices[slot].active = true;
    ma_mutex_unlock(&gAudioMutex);
}

static void fire_device_switch_sfx(const SfxClip* clip, float gain) {
    if (!uiSfxEnabled || !clip || !clip->pcm || clip->frames == 0 || !gAudioMutexReady) return;
    ma_mutex_lock(&gAudioMutex);
    for (int i = 0; i < MAX_SFX_VOICES; i++) {
        if (gVoices[i].active && (gVoices[i].clip == &gSfxHi || gVoices[i].clip == &gSfxGoodbye)) {
            gVoices[i].active = false;
        }
    }
    int slot = 0;
    for (int i = 0; i < MAX_SFX_VOICES; i++) {
        if (!gVoices[i].active) { slot = i; break; }
    }
    gVoices[slot].clip = clip;
    gVoices[slot].pos = 0;
    gVoices[slot].gain = gain;
    gVoices[slot].active = true;
    ma_mutex_unlock(&gAudioMutex);
}

void beep_click_sfx(void)   { fire_sfx_clip(&gSfxClick, 0.50f); }
void beep_vol_sfx(void)     { fire_sfx_clip(&gSfxVol, 0.50f); }
void bonk_squash_sfx(void)  { fire_sfx_clip(&gSfxSquash, 0.60f); }
void beep_hi_sfx(void)      { fire_device_switch_sfx(&gSfxHi, 0.60f); }
void beep_goodbye_sfx(void) { fire_device_switch_sfx(&gSfxGoodbye, 0.60f); }

static void audio_data_callback(ma_device* pDevice, void* pOutput, const void* pInput, ma_uint32 frameCount) {
    (void)pDevice;
    (void)pInput;
    float* out = (float*)pOutput;
    memset(out, 0, frameCount * 2 * sizeof(float));
    if (!gAudioMutexReady) return;

    ma_mutex_lock(&gAudioMutex);
    gAudioCallbackTicks++;

    float volClamp = (volumeGain > 1.0f) ? 1.0f : ((volumeGain < 0.0f) ? 0.0f : volumeGain);

    if (gTrackDec && isPlaying && !isPaused) {
        float temp[2048 * 2];
        ma_uint32 remaining = frameCount;
        ma_uint32 outOff = 0;

        int loopGuard = 0;
        while (remaining > 0 && ++loopGuard < 16) {
            ma_uint32 want = (remaining > 1024) ? 1024 : remaining;
            ma_uint64 framesRead = 0;
            ma_result res = ma_decoder_read_pcm_frames(gTrackDec, temp, want, &framesRead);

            if (framesRead > 0) {
                float blockSec = (gTrackSampleRate > 0) ? ((float)gTrackCursorFrames / (float)gTrackSampleRate) : 0.0f;
                do_the_bpm_thingy(temp, (int)framesRead, gTrackSampleRate, blockSec);

                for (ma_uint64 f = 0; f < framesRead; f++) {
                    out[(outOff + f) * 2 + 0] += temp[f * 2 + 0] * volClamp;
                    out[(outOff + f) * 2 + 1] += temp[f * 2 + 1] * volClamp;
                }
                outOff += (ma_uint32)framesRead;
                remaining -= (ma_uint32)framesRead;
                gTrackCursorFrames += framesRead;
                if (gTrackSampleRate > 0) {
                    songTime = (float)gTrackCursorFrames / (float)gTrackSampleRate;
                }
            }

            if (res != MA_SUCCESS || framesRead < want) {
                if (repeatEnabled && gTrackTotalFrames > 0 &&
                    ma_decoder_seek_to_pcm_frame(gTrackDec, 0) == MA_SUCCESS) {
                    gTrackCursorFrames = 0;
                    songTime = 0.0f;
                    seamlessRepeatWrapped = true;
                    if (framesRead == 0) break;
                    continue;
                }
                isPlaying = false;
                trackFinished = true;
                break;
            }
        }
    }

    if (gPauseDec && gPauseBgmVol > 0.004f) {
        float ptmp[1024 * 2];
        ma_uint32 rem = frameCount;
        ma_uint32 off = 0;
        float pv = gPauseBgmVol * volClamp * 0.22f;
        int pGuard = 0;
        while (rem > 0 && ++pGuard < 8) {
            ma_uint32 want = (rem > 1024) ? 1024 : rem;
            ma_uint64 got = 0;
            ma_decoder_read_pcm_frames(gPauseDec, ptmp, want, &got);
            if (got > 0) {
                for (ma_uint64 i = 0; i < got * 2; i++) out[off * 2 + i] += ptmp[i] * pv;
                off += (ma_uint32)got;
                rem -= (ma_uint32)got;
            }
            if (got < want) {
                ma_decoder_seek_to_pcm_frame(gPauseDec, 0);
                if (got == 0) break;
            }
        }
    }

    for (int v = 0; v < MAX_SFX_VOICES; v++) {
        if (!gVoices[v].active || !gVoices[v].clip) continue;
        const SfxClip* cl = gVoices[v].clip;
        ma_uint32 avail = cl->frames - gVoices[v].pos;
        ma_uint32 take = (avail < frameCount) ? avail : frameCount;
        float g = gVoices[v].gain * volClamp;
        const float* src = cl->pcm + gVoices[v].pos * 2;
        for (ma_uint32 i = 0; i < take * 2; i++) out[i] += src[i] * g;
        gVoices[v].pos += take;
        if (gVoices[v].pos >= cl->frames) gVoices[v].active = false;
    }

    for (ma_uint32 i = 0; i < frameCount * 2; i++) {
        float s = out[i];
        if (s > 0.90f) s = 0.90f + tanhf((s - 0.90f) * 3.0f) * 0.09f;
        else if (s < -0.90f) s = -0.90f + tanhf((s + 0.90f) * 3.0f) * 0.09f;
        out[i] = s;
    }

    ma_mutex_unlock(&gAudioMutex);
}

static void scan_da_waveform(const char* filePath) {
    for (int i = 0; i < NUM_WAVE_SAMPLES; i++) fullSongWaveform[i] = 0.22f;
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 1, 11025);
    ma_decoder scan;
    if (ma_decoder_init_file(filePath, &cfg, &scan) != MA_SUCCESS) return;

    ma_uint64 total = 0;
    if (ma_decoder_get_length_in_pcm_frames(&scan, &total) != MA_SUCCESS || total == 0) {
        ma_decoder_uninit(&scan);
        return;
    }

    float buf[256];
    float maxPeak = 0.05f;
    for (int i = 0; i < NUM_WAVE_SAMPLES; i++) {
        ma_uint64 target = (total * (ma_uint64)i) / (ma_uint64)NUM_WAVE_SAMPLES;
        if (ma_decoder_seek_to_pcm_frame(&scan, target) == MA_SUCCESS) {
            ma_uint64 got = 0;
            ma_decoder_read_pcm_frames(&scan, buf, 256, &got);
            float peak = 0.0f;
            for (ma_uint64 k = 0; k < got; k++) {
                float a = fabsf(buf[k]);
                if (a > peak) peak = a;
            }
            fullSongWaveform[i] = peak;
            if (peak > maxPeak) maxPeak = peak;
        }
    }
    for (int i = 0; i < NUM_WAVE_SAMPLES; i++) {
        float v = fullSongWaveform[i] / maxPeak;
        fullSongWaveform[i] = (v < 0.12f) ? 0.12f : ((v > 1.0f) ? 1.0f : v);
    }
    ma_decoder_uninit(&scan);
}

static void load_song_visuals_n_stuff(const char* filePath, const char* fileName, TransitionDir dir) {
    copy_str_safe(currentTrackPath, sizeof(currentTrackPath), filePath);
    const char* base = (fileName && fileName[0]) ? fileName : just_the_filename(filePath);
    yoink_song_tags(filePath, base,
                    currentTrackTitle, sizeof(currentTrackTitle),
                    currentTrackArtist, sizeof(currentTrackArtist),
                    currentTrackAlbum, sizeof(currentTrackAlbum));
    refresh_the_3_covers(dir);
    scan_da_waveform(filePath);
    grab_lyrics_for_song(filePath, currentTrackTitle, currentTrackArtist, currentTrackAlbum, (int)songDuration);
}

static void audio_device_notification_cb(const ma_device_notification* pNotification) {
    if (!pNotification || gReinitInProgress) return;
    if (pNotification->type == ma_device_notification_type_stopped ||
        pNotification->type == ma_device_notification_type_rerouted ||
        pNotification->type == ma_device_notification_type_interruption_ended) {
        gNeedAudioReinit = true;
    }
}

static bool open_audio_device(void) {
    if (gDeviceReady) {
        ma_device_uninit(&gDevice);
        gDeviceReady = false;
    }
    ma_device_config dcfg = ma_device_config_init(ma_device_type_playback);
    dcfg.playback.format = ma_format_f32;
    dcfg.playback.channels = 2;
    dcfg.sampleRate = 44100;
    dcfg.dataCallback = audio_data_callback;
    dcfg.notificationCallback = audio_device_notification_cb;
    if (ma_device_init(NULL, &dcfg, &gDevice) != MA_SUCCESS) return false;
    if (ma_device_start(&gDevice) != MA_SUCCESS) {
        ma_device_uninit(&gDevice);
        return false;
    }
    gDeviceReady = true;
    gAudioStallTimer = 0.0f;
    gLastSeenCallbackTicks = gAudioCallbackTicks;
    return true;
}

void kick_audio_device_reinit(void) {
    gNeedAudioReinit = true;
    gAudioReinitCooldown = 0.0f;
}

static ma_thread_result MA_THREADCALL audio_reinit_worker(void* arg) {
    (void)arg;
#ifdef _WIN32
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
#endif
    while (gReinitThreadRun) {
        if (!gNeedAudioReinit) {
            platform_sleep_ms(40);
            continue;
        }
        gReinitInProgress = true;
        gNeedAudioReinit = false;
        for (int k = 0; k < 5 && gReinitThreadRun; k++) platform_sleep_ms(50);
        if (!gReinitThreadRun) break;
        bool ok = open_audio_device();
        gAudioStallTimer = 0.0f;
        gLastSeenCallbackTicks = gAudioCallbackTicks;
        gNeedAudioReinit = false;
        gReinitInProgress = false;
        if (ok && gReinitThreadRun) {
            for (int k = 0; k < 6 && gReinitThreadRun; k++) platform_sleep_ms(50);
            gNeedAudioReinit = false;
        } else if (!ok && gReinitThreadRun) {
            for (int k = 0; k < 24 && gReinitThreadRun; k++) platform_sleep_ms(50);
            if (gReinitThreadRun) gNeedAudioReinit = true;
        }
    }
#ifdef _WIN32
    CoUninitialize();
#endif
    return (ma_thread_result)0;
}

bool wake_up_audio_thingy(void) {
    if (ma_mutex_init(&gAudioMutex) != MA_SUCCESS) return false;
    gAudioMutexReady = true;
    memset(gVoices, 0, sizeof(gVoices));

    load_sfx_clip("sfx/click.wav", &gSfxClick);
    load_sfx_clip("sfx/vol.wav", &gSfxVol);
    load_sfx_clip("sfx/squash.wav", &gSfxSquash);
    load_sfx_clip("sfx/hi.wav", &gSfxHi);
    load_sfx_clip("sfx/goodbye.wav", &gSfxGoodbye);

    char pausePath[1280];
    snprintf(pausePath, sizeof(pausePath), "%s%cassets%csfx%cpause_bg.wav", appBaseDir, PATH_SEP, PATH_SEP, PATH_SEP);
    ma_decoder_config pcfg = ma_decoder_config_init(ma_format_f32, 2, 44100);
    ma_decoder* pDec = (ma_decoder*)calloc(1, sizeof(ma_decoder));
    if (pDec) {
        if (ma_decoder_init_file(pausePath, &pcfg, pDec) == MA_SUCCESS) gPauseDec = pDec;
        else free(pDec);
    }

    open_audio_device();
    gReinitThreadRun = true;
    if (ma_thread_create(&gReinitThread, ma_thread_priority_normal, 0, audio_reinit_worker, NULL, NULL) == MA_SUCCESS) {
        gReinitThreadStarted = true;
    }
    return true;
}

void kill_audio_thingy(void) {
    gReinitThreadRun = false;
    if (gReinitThreadStarted) {
        ma_thread_wait(&gReinitThread);
        gReinitThreadStarted = false;
    }
    shut_up_audio();
    if (gDeviceReady) {
        ma_device_uninit(&gDevice);
        gDeviceReady = false;
    }
    if (gPauseDec) {
        ma_decoder_uninit(gPauseDec);
        free(gPauseDec);
        gPauseDec = NULL;
    }
    free_sfx_clip(&gSfxClick);
    free_sfx_clip(&gSfxVol);
    free_sfx_clip(&gSfxSquash);
    free_sfx_clip(&gSfxHi);
    free_sfx_clip(&gSfxGoodbye);
    if (gAudioMutexReady) {
        ma_mutex_uninit(&gAudioMutex);
        gAudioMutexReady = false;
    }
}

void shut_up_audio(void) {
    if (!gAudioMutexReady) return;
    ma_mutex_lock(&gAudioMutex);
    isPlaying = false;
    isPaused = false;
    ma_decoder* oldDec = gTrackDec;
    gTrackDec = NULL;
    gTrackTotalFrames = 0;
    gTrackCursorFrames = 0;
    songTime = 0.0f;
    songDuration = 0.0f;
    ma_mutex_unlock(&gAudioMutex);
    if (oldDec) {
        ma_decoder_uninit(oldDec);
        free(oldDec);
    }
}

bool play_da_song_file_at(const char* filePath, TransitionDir dir, float startSec) {
    if (lanTxActive) { pop_lil_toast("transferring song...", 1.2f); return false; }
    if (!filePath || filePath[0] == '\0' || !gDeviceReady) return false;

    ma_decoder* newDec = (ma_decoder*)calloc(1, sizeof(ma_decoder));
    if (!newDec) return false;
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 2, 44100);
    if (ma_decoder_init_file(filePath, &cfg, newDec) != MA_SUCCESS) {
        free(newDec);
        return false;
    }

    ma_uint64 total = 0;
    ma_decoder_get_length_in_pcm_frames(newDec, &total);
    float dur = (total > 0) ? ((float)total / 44100.0f) : 0.0f;
    lanTxShowCover = false;

    ma_uint64 startFrame = 0;
    float clampedStart = 0.0f;
    if (startSec > 0.25f) {
        clampedStart = startSec;
        if (dur > 1.5f && clampedStart > dur - 0.5f) clampedStart = dur - 0.5f;
        if (clampedStart < 0.0f) clampedStart = 0.0f;
        ma_uint64 wantFrame = (ma_uint64)(clampedStart * 44100.0f);
        if (total > 0 && wantFrame >= total) wantFrame = total - 1;
        if (ma_decoder_seek_to_pcm_frame(newDec, wantFrame) == MA_SUCCESS) {
            startFrame = wantFrame;
        } else {
            clampedStart = 0.0f;
        }
    }

    ma_mutex_lock(&gAudioMutex);
    ma_decoder* oldDec = gTrackDec;
    gTrackDec = newDec;
    gTrackTotalFrames = (uint64_t)total;
    gTrackCursorFrames = (uint64_t)startFrame;
    gTrackSampleRate = 44100;
    songTime = clampedStart;
    songDuration = dur;
    isPlaying = true;
    isPaused = false;
    trackFinished = false;
    seamlessRepeatWrapped = false;
    reset_bpm_shit(true);
    if (clampedStart > 0.0f) nudge_beat_after_seek(clampedStart);
    ma_mutex_unlock(&gAudioMutex);

    if (oldDec) {
        ma_decoder_uninit(oldDec);
        free(oldDec);
    }

    load_song_visuals_n_stuff(filePath, NULL, dir);
    remember_recent_song(filePath);
    reset_lastfm_track_timer();
    tell_lastfm_im_listening();
    appStateDirty = true;
    return true;
}

bool play_da_song_file(const char* filePath, TransitionDir dir) {
    return play_da_song_file_at(filePath, dir, 0.0f);
}

void peek_song_preview(const char* filePath, const char* fileName) {
    if (!filePath || filePath[0] == '\0') return;
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 2, 44100);
    ma_decoder probe;
    if (ma_decoder_init_file(filePath, &cfg, &probe) == MA_SUCCESS) {
        ma_uint64 total = 0;
        if (ma_decoder_get_length_in_pcm_frames(&probe, &total) == MA_SUCCESS && total > 0) {
            songDuration = (float)total / 44100.0f;
        }
        ma_decoder_uninit(&probe);
    }
    load_song_visuals_n_stuff(filePath, fileName, TRANS_NONE);
}

void pause_or_unpause_song(bool paused) {
    if (!paused && lanTxActive) { pop_lil_toast("transferring song...", 1.2f); return; }
    if (!gAudioMutexReady) return;
    ma_mutex_lock(&gAudioMutex);
    if (isPlaying) isPaused = paused;
    ma_mutex_unlock(&gAudioMutex);
    appStateDirty = true;
}

void skip_song_to_sec(float targetSec) {
    if (!gAudioMutexReady) return;
    if (targetSec < 0.0f) targetSec = 0.0f;
    if (songDuration > 0.0f && targetSec > songDuration) targetSec = songDuration;

    ma_mutex_lock(&gAudioMutex);
    if (gTrackDec) {
        ma_uint64 targetFrame = (ma_uint64)(targetSec * (float)gTrackSampleRate);
        if (gTrackTotalFrames > 0 && targetFrame >= gTrackTotalFrames) targetFrame = gTrackTotalFrames - 1;
        if (ma_decoder_seek_to_pcm_frame(gTrackDec, targetFrame) == MA_SUCCESS) {
            gTrackCursorFrames = targetFrame;
            songTime = targetSec;
            nudge_beat_after_seek(targetSec);
        }
    }
    ma_mutex_unlock(&gAudioMutex);
    currentLrcIndex = -1;
    lyricScrollPos = -1.0f;
    appStateDirty = true;
}

void crank_da_volume(float vol) {
    if (vol < 0.0f) vol = 0.0f;
    if (vol > 1.0f) vol = 1.0f;
    volumeGain = vol;
    appStateDirty = true;
}

void tick_audio_thingy(float dt) {
    if (gAudioReinitCooldown > 0.0f) {
        gAudioReinitCooldown -= dt;
        if (gAudioReinitCooldown < 0.0f) gAudioReinitCooldown = 0.0f;
    }

    if (!gReinitInProgress) {
        uint32_t curTicks = gAudioCallbackTicks;
        if (curTicks != gLastSeenCallbackTicks) {
            gLastSeenCallbackTicks = curTicks;
            gAudioStallTimer = 0.0f;
        } else if (gDeviceReady) {
            gAudioStallTimer += dt;
            if (gAudioStallTimer >= 1.25f) {
                gAudioStallTimer = 0.0f;
                if (gAudioReinitCooldown <= 0.0f) {
                    gAudioReinitCooldown = 1.5f;
                    gNeedAudioReinit = true;
                }
            }
        } else if (gAudioReinitCooldown <= 0.0f) {
            gAudioReinitCooldown = 1.5f;
            gNeedAudioReinit = true;
        }
    }

    bool wantPauseBgm = !lanTxActive && pauseBgmEnabled && popupOpen && (!isPlaying || isPaused) && !lanControlRemote && !is_any_lan_peer_playing();
    gPauseBgmVol = step_toward_f(gPauseBgmVol, wantPauseBgm ? 1.0f : 0.0f, dt * (wantPauseBgm ? 1.4f : 2.4f));

    if (seamlessRepeatWrapped) {
        seamlessRepeatWrapped = false;
        currentLrcIndex = -1;
        lyricScrollPos = -1.0f;
        nudge_beat_after_seek(0.0f);
        reset_lastfm_track_timer();
        tell_lastfm_im_listening();
    }

    if (trackFinished) {
        trackFinished = false;
        int cur = (playingFileIdx >= 0 && playingFileIdx < playCount) ? playingFileIdx : 0;
        if (repeatEnabled && currentTrackPath[0] != '\0') {
            play_da_song_file(currentTrackPath, TRANS_NONE);
        } else {
            int nxt = next_song_idx(cur, 1);
            if (nxt >= 0) play_queue_idx(nxt, TRANS_NEXT);
        }
    }
}
