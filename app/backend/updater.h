#pragma once

// moonlight-fixed: self-update from the fork's GitHub releases, the same way stream-thing
// does. Each release carries a `latest.json`, and GitHub's
// `releases/latest/download/latest.json` always answers with the newest one:
//
//   { "build": 202612121900, "version": "6.2.0", "notes": "...",
//     "windows": { "x64": { "url": "...", "sha256": "...", "size": 123 } } }
//
// `build` is compared with the FIXED_BUILD this binary was built with. A newer build for
// this machine is downloaded, checked against its sha256 and size, and applied when no
// stream is running: a small PowerShell helper waits for Moonlight to exit, unpacks the zip
// over the install folder and starts it again. That needs a folder this user can write
// (the per-user install, %LOCALAPPDATA%\Programs\MoonlightFixed); anywhere else the update is
// only logged.
//
// Checks run at startup and every 30 minutes. Set MOONLIGHT_NO_UPDATE=1 to turn it off.

#include <QObject>
#include <QNetworkAccessManager>
#include <QString>
#include <QTimer>

#include <atomic>

class Updater : public QObject
{
    Q_OBJECT
public:
    explicit Updater(QObject* parent = nullptr);

    void start();

    static qint64 currentBuild();

    // moonlight-fixed: a verified update is downloaded and waiting to go in. A running stream
    // ends itself when it sees this (Session::exec), auto-reconnect waits, and the app restarts
    // into the new build; the restarted app carries on reconnecting.
    static bool updateReady() { return s_UpdateReady.load(); }

    // moonlight-fixed: the update check made at startup has finished (or updates are off).
    // The reconnect page waits for it so a newer build goes in before streaming starts.
    static bool startupCheckDone() { return s_StartupCheckDone.load(); }

    // moonlight-fixed: "Moonlight Modded build N, released d MMM yyyy HH:mm" for the main page
    static QString buildInfo();

signals:
    // Same shape as AutoUpdateChecker::onUpdateAvailable, for the existing toolbar button
    void onUpdateAvailable(QString newVersion, QString url);

    // moonlight-fixed: what the update is doing, for the overlay in main.qml. Empty text = no
    // update in progress; percent < 0 = no progress to show (installing).
    void statusChanged(QString text, int percent);

private slots:
    void check();
    void tryApply();

private:
    void manifestFinished(QNetworkReply* reply);
    void downloadFinished(QNetworkReply* reply, QString sha256, qint64 size, qint64 build);
    bool installDirWritable() const;
    void checkDone();

    static std::atomic<bool> s_UpdateReady;
    static std::atomic<bool> s_StartupCheckDone;

    QNetworkAccessManager* m_Nam;
    QTimer m_CheckTimer;
    QTimer m_ApplyTimer;
    bool m_Busy = false;
    qint64 m_ReadyBuild = 0;
    QString m_ReadyZip;
};
