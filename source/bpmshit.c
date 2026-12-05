#include "app_state.h"

#define MAX_PENDING_BEATS 64
#define OSF_LEN           1024

static float pendingBeatTimes[MAX_PENDING_BEATS];
static volatile int beatQueueHead = 0;
static volatile int beatQueueTail = 0;
static float beatLpMid = 0.0f;
static float beatPrevMid = 0.0f;
static float beatAvgEnergy = 0.015f;
static float lastDetectedBeatTime = -1.0f;
static float nextVisualBeatTime = 0.0f;
static bool visualBeatLocked = false;
static bool visualPhaseLocked = false;
static int visualOffbeatStreak = 0;
static bool beatSideToggle = false;
static float osfBuf[OSF_LEN];
static int osfWriteIdx = 0;
static int osfCount = 0;
static int osfFramesSinceCalc = 0;
static float bpmLastCand = 120.0f;
static int bpmCandVotes = 0;

void reset_bpm_shit(bool resetBpm) {
    beatQueueHead = 0;
    beatQueueTail = 0;
    beatLpBass = 0.0f;
    beatLpMid = 0.0f;
    beatPrevBass = 0.0f;
    beatPrevMid = 0.0f;
    beatAvgEnergy = 0.015f;
    lastDetectedBeatTime = -1.0f;
    nextVisualBeatTime = 0.0f;
    visualBeatLocked = false;
    visualPhaseLocked = false;
    visualOffbeatStreak = 0;
    beatSideToggle = false;
    osfWriteIdx = 0;
    osfCount = 0;
    osfFramesSinceCalc = 0;
    bpmLastCand = 120.0f;
    bpmCandVotes = 0;
    if (resetBpm) {
        detectedBPM = 120.0f;
    }
}

void nudge_beat_after_seek(float sec) {
    lastDetectedBeatTime = sec;
    nextVisualBeatTime = sec;
    visualPhaseLocked = false;
}

void do_the_bpm_thingy(const float* stereoPcm, int frames, int sampleRate, float blockStartSec) {
    if (!stereoPcm || frames <= 0 || sampleRate <= 0) return;

    const int step = 256;
    for (int offset = 0; offset < frames; offset += step) {
        int chunk = frames - offset;
        if (chunk > step) chunk = step;
        float bassSum = 0.0f;
        float midSum = 0.0f;
        for (int i = 0; i < chunk; i++) {
            float s = (stereoPcm[(offset + i) * 2] + stereoPcm[(offset + i) * 2 + 1]) * 0.5f;
            beatLpBass += 0.045f * (s - beatLpBass);
            beatLpMid += 0.22f * (s - beatLpMid);
            float mid = beatLpMid - beatLpBass;
            bassSum += beatLpBass * beatLpBass;
            midSum += mid * mid;
        }
        float bassE = sqrtf(bassSum / (float)chunk);
        float midE = sqrtf(midSum / (float)chunk);
        float diffBass = (bassE > beatPrevBass) ? (bassE - beatPrevBass) : 0.0f;
        float diffMid  = (midE  > beatPrevMid)  ? (midE  - beatPrevMid)  : 0.0f;
        beatPrevBass = bassE;
        beatPrevMid = midE;

        float onset = diffBass * 1.65f + diffMid * 0.65f;
        beatAvgEnergy = beatAvgEnergy * 0.94f + onset * 0.06f;

        osfBuf[osfWriteIdx] = onset;
        osfWriteIdx = (osfWriteIdx + 1) % OSF_LEN;
        if (osfCount < OSF_LEN) osfCount++;
        osfFramesSinceCalc++;

        float t = blockStartSec + ((float)offset / (float)sampleRate);
        float minGap = (detectedBPM > 40.0f) ? (30.0f / detectedBPM) : 0.24f;
        if (minGap < 0.22f) minGap = 0.22f;

        if (onset > beatAvgEnergy * 1.85f && onset > 0.018f && (t - lastDetectedBeatTime) >= minGap) {
            lastDetectedBeatTime = t;
            int nextTail = (beatQueueTail + 1) % MAX_PENDING_BEATS;
            if (nextTail != beatQueueHead) {
                pendingBeatTimes[beatQueueTail] = t;
                beatQueueTail = nextTail;
            }
        }

        if (osfCount >= 320 && osfFramesSinceCalc >= 140) {
            osfFramesSinceCalc = 0;
            float osfRate = (float)sampleRate / (float)step;
            int minLag = (int)(osfRate * 60.0f / 185.0f);
            int maxLag = (int)(osfRate * 60.0f / 72.0f);
            if (minLag < 8) minLag = 8;
            if (maxLag > osfCount / 2) maxLag = osfCount / 2;

            float bestScore = 0.0f;
            int bestLag = 0;
            for (int lag = minLag; lag <= maxLag; lag++) {
                float acc = 0.0f;
                int samples = osfCount - lag;
                if (samples > 240) samples = 240;
                for (int k = 0; k < samples; k++) {
                    int idxA = (osfWriteIdx - 1 - k + OSF_LEN) % OSF_LEN;
                    int idxB = (osfWriteIdx - 1 - k - lag + OSF_LEN) % OSF_LEN;
                    acc += osfBuf[idxA] * osfBuf[idxB];
                }
                if (acc > bestScore) {
                    bestScore = acc;
                    bestLag = lag;
                }
            }
            if (bestLag > 0 && bestScore > 0.002f) {
                float cand = (osfRate * 60.0f) / (float)bestLag;
                while (cand < 78.0f) cand *= 2.0f;
                while (cand > 175.0f) cand *= 0.5f;
                if (fabsf(cand - bpmLastCand) < 4.5f) {
                    bpmCandVotes++;
                    if (bpmCandVotes >= 2) {
                        detectedBPM = detectedBPM * 0.55f + cand * 0.45f;
                    }
                } else {
                    bpmLastCand = cand;
                    bpmCandVotes = 1;
                }
            }
        }
    }
}

bool tick_beat_bop_thingy(float songSec, bool* outSideToggle) {
    float beatPeriod = (detectedBPM > 40.0f) ? (60.0f / detectedBPM) : 0.5f;
    while (beatQueueHead != beatQueueTail) {
        float bt = pendingBeatTimes[beatQueueHead];
        if (bt > songSec) break;
        beatQueueHead = (beatQueueHead + 1) % MAX_PENDING_BEATS;
        if (!visualPhaseLocked) {
            nextVisualBeatTime = bt;
            visualBeatLocked = true;
            visualPhaseLocked = true;
            visualOffbeatStreak = 0;
        } else {
            float err = bt - nextVisualBeatTime;
            while (err > beatPeriod * 0.5f) err -= beatPeriod;
            while (err < -beatPeriod * 0.5f) err += beatPeriod;
            float aerr = fabsf(err);
            if (aerr < beatPeriod * 0.25f) {
                nextVisualBeatTime += err * 0.30f;
                visualOffbeatStreak = 0;
            } else if (aerr < beatPeriod * 0.42f) {
                nextVisualBeatTime += err * 0.15f;
                visualOffbeatStreak++;
            } else {
                visualOffbeatStreak++;
            }
            if (visualOffbeatStreak >= 3) {
                nextVisualBeatTime = bt;
                visualOffbeatStreak = 0;
            }
        }
    }
    if (!visualBeatLocked && songSec >= 0.40f) {
        nextVisualBeatTime = songSec;
        visualBeatLocked = true;
    }
    if (visualBeatLocked && songSec >= nextVisualBeatTime) {
        if ((songSec - nextVisualBeatTime) > beatPeriod * 2.0f) nextVisualBeatTime = songSec + beatPeriod;
        else nextVisualBeatTime += beatPeriod;
        beatSideToggle = !beatSideToggle;
        if (outSideToggle) *outSideToggle = beatSideToggle;
        return true;
    }
    return false;
}
