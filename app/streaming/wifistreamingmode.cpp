#include "wifistreamingmode.h"

#include <QtGlobal>

#include "SDL_compat.h"

#ifdef Q_OS_WIN32
#include <windows.h>
#include <wlanapi.h>

#pragma comment(lib, "wlanapi.lib")
#endif

WifiStreamingMode::WifiStreamingMode()
{
#ifdef Q_OS_WIN32
    if (qEnvironmentVariableIsSet("MOONLIGHT_FIXED_WIFI_MODE") &&
            qEnvironmentVariableIntValue("MOONLIGHT_FIXED_WIFI_MODE") == 0) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "WIFI: streaming mode off (MOONLIGHT_FIXED_WIFI_MODE=0)");
        return;
    }

    HANDLE handle = nullptr;
    DWORD negotiatedVersion = 0;
    DWORD err = WlanOpenHandle(2, nullptr, &negotiatedVersion, &handle);
    if (err != ERROR_SUCCESS) {
        // No WLAN service: wired-only machine
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "WIFI: no WLAN service (%lu)", err);
        return;
    }

    PWLAN_INTERFACE_INFO_LIST interfaces = nullptr;
    err = WlanEnumInterfaces(handle, nullptr, &interfaces);
    if (err != ERROR_SUCCESS) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "WIFI: WlanEnumInterfaces() failed: %lu", err);
        WlanCloseHandle(handle, nullptr);
        return;
    }

    int connected = 0;
    for (DWORD i = 0; i < interfaces->dwNumberOfItems; i++) {
        const WLAN_INTERFACE_INFO& info = interfaces->InterfaceInfo[i];
        if (info.isState != wlan_interface_state_connected) {
            continue;
        }
        connected++;

        BOOL off = FALSE;
        BOOL on = TRUE;
        DWORD scanErr = WlanSetInterface(handle, &info.InterfaceGuid, wlan_intf_opcode_background_scan_enabled,
                                         sizeof(off), &off, nullptr);
        DWORD streamErr = WlanSetInterface(handle, &info.InterfaceGuid, wlan_intf_opcode_media_streaming_mode,
                                           sizeof(on), &on, nullptr);

        // incident.py shows WIFI: lines
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "WIFI: %ls: background scans %s, media streaming mode %s",
                    info.strInterfaceDescription,
                    scanErr == ERROR_SUCCESS ? "off" : "unchanged (error)",
                    streamErr == ERROR_SUCCESS ? "on" : "unchanged (error)");
        if (scanErr != ERROR_SUCCESS || streamErr != ERROR_SUCCESS) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "WIFI: WlanSetInterface() errors: scan=%lu streaming=%lu",
                        scanErr, streamErr);
        }
    }

    WlanFreeMemory(interfaces);

    if (connected == 0) {
        // Wired stream: nothing to do
        WlanCloseHandle(handle, nullptr);
        return;
    }

    m_Handle = handle;
#endif
}

WifiStreamingMode::~WifiStreamingMode()
{
#ifdef Q_OS_WIN32
    if (m_Handle != nullptr) {
        // Closing the handle restores background scans and normal mode
        WlanCloseHandle((HANDLE)m_Handle, nullptr);
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "WIFI: back to normal Wi-Fi mode");
    }
#endif
}
