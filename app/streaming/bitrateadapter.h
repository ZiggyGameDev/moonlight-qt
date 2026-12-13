#pragma once

// moonlight-fixed: adaptive bitrate. Fed once a second with the same numbers as the [stats]
// log line, it lowers the stream bitrate when frames are being lost on the network and
// creeps back up when the network has been clean for a while. Changes are sent to the host
// with LiSendStreamBitrate() (0x5506), which only our Sunshine fork (and Foundation
// Sunshine) understand; the host never goes above the bitrate negotiated at launch.
//
// Rules are a frame-loss version of Moonlight V+'s Android controller: a burst of loss cuts
// hard, sustained moderate loss trims, a clean stretch probes up 10 % at a time.
// Set MOONLIGHT_FIXED_ABR=0 to turn it off.

#include <QMutex>

class BitrateAdapter
{
public:
    // A new connection started at this bitrate (the host's ceiling for this connection)
    void reset(int negotiatedKbps);

    // One second of video stats
    void onSecond(unsigned int receivedFrames, unsigned int networkDroppedFrames);

private:
    void apply(int newKbps, const char* why, unsigned int rx, unsigned int drop);

    QMutex m_Lock;
    bool m_Enabled = false;
    bool m_HostRefused = false;
    int m_MaxKbps = 0;
    int m_MinKbps = 0;
    int m_CurrentKbps = 0;
    int m_ModerateLossSeconds = 0;
    int m_CleanSeconds = 0;
    int m_SecondsSinceChange = 0;
};
