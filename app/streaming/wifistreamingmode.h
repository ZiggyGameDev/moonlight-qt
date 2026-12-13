#pragma once

// moonlight-fixed: while a stream runs, ask Windows to stop background Wi-Fi scans and put
// the Wi-Fi adapter in media streaming mode (the desktop version of the low-latency Wi-Fi
// lock Moonlight V+ takes on Android). Background scans park the radio off-channel for
// tens to hundreds of ms at a time, which shows up as regular stalls in both directions.
// Windows undoes both settings when our WLAN handle closes (or the process dies), so this
// can never leave the laptop's Wi-Fi in a changed state. No-op without Wi-Fi / off Windows.

class WifiStreamingMode
{
public:
    WifiStreamingMode();
    ~WifiStreamingMode();

private:
    void* m_Handle = nullptr;
};
