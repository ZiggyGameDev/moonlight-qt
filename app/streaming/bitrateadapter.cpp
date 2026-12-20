#include "bitrateadapter.h"

#include <Limelight.h>
#include "SDL_compat.h"

#include <QtGlobal>

// Fraction of frames lost in one second that cuts the bitrate at once
#define HEAVY_LOSS_PCT 10
// Fraction that trims it if it lasts a few seconds
#define MODERATE_LOSS_PCT 3
#define MODERATE_LOSS_SECONDS 2
// Seconds without any lost frame before probing back up. Was 10: most of our cuts come from a
// single ~1 s Wi-Fi blackout, after which climbing back from a 0.7 cut took over a minute.
#define CLEAN_SECONDS_BEFORE_PROBE 5
// No two changes closer than this, so the host's rate control can settle
#define MIN_SECONDS_BETWEEN_CHANGES 2
// Ignore seconds with almost no frames (still screen at low fps, a stall)
#define MIN_FRAMES_FOR_DECISION 10

void BitrateAdapter::reset(int negotiatedKbps)
{
    QMutexLocker lock(&m_Lock);

    m_Enabled = qEnvironmentVariableIntValue("MOONLIGHT_FIXED_ABR") != 0 ||
                !qEnvironmentVariableIsSet("MOONLIGHT_FIXED_ABR");
    m_HostRefused = false;
    m_MaxKbps = negotiatedKbps;
    m_MinKbps = qMin(negotiatedKbps, qMax(2000, negotiatedKbps / 4));
    m_CurrentKbps = negotiatedKbps;
    m_ModerateLossSeconds = 0;
    m_CleanSeconds = 0;
    m_SecondsSinceChange = 0;

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "ABR: %s, %d kbps (range %d-%d)",
                m_Enabled ? "on" : "off (MOONLIGHT_FIXED_ABR=0)",
                m_CurrentKbps, m_MinKbps, m_MaxKbps);
}

void BitrateAdapter::onSecond(unsigned int receivedFrames, unsigned int networkDroppedFrames)
{
    QMutexLocker lock(&m_Lock);

    if (!m_Enabled || m_HostRefused || m_MaxKbps <= 0) {
        return;
    }

    m_SecondsSinceChange++;

    unsigned int total = receivedFrames + networkDroppedFrames;
    if (total < MIN_FRAMES_FOR_DECISION) {
        return;
    }

    unsigned int lossPct = networkDroppedFrames * 100 / total;

    if (networkDroppedFrames == 0) {
        m_CleanSeconds++;
        m_ModerateLossSeconds = 0;
    }
    else {
        m_CleanSeconds = 0;
        if (lossPct >= MODERATE_LOSS_PCT) {
            m_ModerateLossSeconds++;
        }
        else {
            m_ModerateLossSeconds = 0;
        }
    }

    if (m_SecondsSinceChange < MIN_SECONDS_BETWEEN_CHANGES) {
        return;
    }

    if (lossPct >= HEAVY_LOSS_PCT && m_CurrentKbps > m_MinKbps) {
        apply(m_CurrentKbps * 7 / 10, "heavy loss", receivedFrames, networkDroppedFrames);
    }
    else if (m_ModerateLossSeconds >= MODERATE_LOSS_SECONDS && m_CurrentKbps > m_MinKbps) {
        apply(m_CurrentKbps * 85 / 100, "sustained loss", receivedFrames, networkDroppedFrames);
    }
    else if (m_CleanSeconds >= CLEAN_SECONDS_BEFORE_PROBE && m_CurrentKbps < m_MaxKbps) {
        apply(m_CurrentKbps * 110 / 100, "clean network", receivedFrames, networkDroppedFrames);
    }
}

void BitrateAdapter::apply(int newKbps, const char* why, unsigned int rx, unsigned int drop)
{
    newKbps = qBound(m_MinKbps, newKbps, m_MaxKbps);
    if (newKbps == m_CurrentKbps) {
        return;
    }

    int err = LiSendStreamBitrate(newKbps);
    if (err == -2) {
        // Old/GFE host or no encrypted control stream: stop trying for this connection.
        // (A stock Sunshine accepts the message and ignores it; only the host's BITRATE: line
        // confirms a change, hence "asked" in our log line.)
        m_HostRefused = true;
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "ABR: host doesn't take bitrate changes; off for this stream");
        return;
    }
    else if (err != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "ABR: sending bitrate change failed: %d", err);
        return;
    }

    // incident.py parses this line
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "ABR: asked host %d -> %d kbps (%s: netdrop %u of %u frames)",
                m_CurrentKbps, newKbps, why, drop, rx + drop);

    m_CurrentKbps = newKbps;
    m_SecondsSinceChange = 0;
    m_CleanSeconds = 0;
    m_ModerateLossSeconds = 0;
}
