#include "updater.h"
#include "streaming/session.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QProcess>
#include <QStandardPaths>
#include <QSysInfo>
#include <QUuid>

#ifndef FIXED_BUILD
#define FIXED_BUILD 0
#endif

#ifndef FIXED_UPDATE_URL
#define FIXED_UPDATE_URL "https://github.com/ZiggyGameDev/moonlight-qt/releases/latest/download/latest.json"
#endif

static const int k_CheckIntervalMs = 30 * 60 * 1000;

static QString updateDir()
{
    QDir tmp(QStandardPaths::writableLocation(QStandardPaths::TempLocation));
    tmp.mkpath("moonlight-fixed-update");
    return tmp.filePath("moonlight-fixed-update");
}

static QString failedBuildFile()
{
    return QDir(updateDir()).filePath("failed-build.txt");
}

// Runs detached after Moonlight exits: back up the install, unpack the new build over it,
// put the backup back if that fails, start Moonlight again. Logs to %TEMP%. A build that
// fails is written to $FailedFile, so the restarted app doesn't try it again in a loop.
static const char* k_ApplyScript = R"PS(
param([string]$Zip, [string]$Dest, [int]$ProcId, [string]$Exe, [string]$Log, [string]$Build, [string]$FailedFile)
$ErrorActionPreference = 'Stop'
Start-Transcript -Path $Log -Append | Out-Null
try {
    try { Wait-Process -Id $ProcId -Timeout 60 } catch {}
    Start-Sleep -Milliseconds 500

    $stage = Join-Path $env:TEMP 'moonlight-fixed-update\stage'
    if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
    # Not Expand-Archive: a PowerShell 7 module path inherited from the parent breaks it
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::ExtractToDirectory($Zip, $stage)
    $src = $stage
    $top = @(Get-ChildItem $stage)
    if ($top.Count -eq 1 -and $top[0].PSIsContainer) { $src = $top[0].FullName }
    if (-not (Test-Path (Join-Path $src 'Moonlight.exe'))) { throw "Moonlight.exe is not in the update" }

    $backup = "$Dest.previous"
    robocopy $Dest $backup /MIR /NFL /NDL /NJH /NJS /NP | Out-Null

    $ok = $false
    for ($i = 0; $i -lt 15 -and -not $ok; $i++) {
        try {
            Copy-Item -Path (Join-Path $src '*') -Destination $Dest -Recurse -Force
            $ok = $true
        } catch {
            Write-Output "copy attempt $i failed: $_"
            Start-Sleep -Seconds 1
        }
    }
    if (-not $ok) {
        Write-Output 'update failed, restoring the previous build'
        Set-Content -Path $FailedFile -Value $Build
        robocopy $backup $Dest /MIR /NFL /NDL /NJH /NJS /NP | Out-Null
    } else {
        Write-Output "updated $Dest"
    }
    Remove-Item -Recurse -Force $stage -ErrorAction SilentlyContinue
    Remove-Item -Force $Zip -ErrorAction SilentlyContinue
} catch {
    Write-Output "update error: $_"
    Set-Content -Path $FailedFile -Value $Build
} finally {
    Start-Process -FilePath $Exe
    Stop-Transcript | Out-Null
}
)PS";

Updater::Updater(QObject* parent)
    : QObject(parent),
      m_Nam(new QNetworkAccessManager(this))
{
    m_Nam->setStrictTransportSecurityEnabled(true);
    m_Nam->setRedirectPolicy(QNetworkRequest::NoLessSafeRedirectPolicy);

    m_CheckTimer.setInterval(k_CheckIntervalMs);
    connect(&m_CheckTimer, &QTimer::timeout, this, &Updater::check);

    // Once an update is downloaded, apply it as soon as the stream (if any) has ended itself
    m_ApplyTimer.setInterval(5000);
    connect(&m_ApplyTimer, &QTimer::timeout, this, &Updater::tryApply);
}

std::atomic<bool> Updater::s_UpdateReady { false };
std::atomic<bool> Updater::s_StartupCheckDone { false };

void Updater::checkDone()
{
    m_Busy = false;
    s_StartupCheckDone = true;
}

qint64 Updater::currentBuild()
{
    return (qint64)FIXED_BUILD;
}

void Updater::start()
{
    qInfo() << "moonlight-fixed build" << currentBuild() << "update manifest" << FIXED_UPDATE_URL;
    if (!qEnvironmentVariableIsEmpty("MOONLIGHT_NO_UPDATE")) {
        qInfo() << "Updates disabled by MOONLIGHT_NO_UPDATE";
        s_StartupCheckDone = true;
        return;
    }
    if (currentBuild() == 0) {
        qInfo() << "Developer build (FIXED_BUILD=0): not checking for updates";
        s_StartupCheckDone = true;
        return;
    }
    m_CheckTimer.start();
    // Check right away: the reconnect page holds off streaming until this check is done
    QTimer::singleShot(0, this, &Updater::check);
}

bool Updater::installDirWritable() const
{
    QDir dir(QCoreApplication::applicationDirPath());
    QFile probe(dir.filePath(".write-test-" + QUuid::createUuid().toString(QUuid::Id128)));
    if (!probe.open(QIODevice::WriteOnly)) {
        return false;
    }
    probe.close();
    probe.remove();
    return true;
}

void Updater::check()
{
    if (m_Busy || m_ReadyBuild) {
        return;
    }
    m_Busy = true;
    QNetworkRequest req{QUrl(FIXED_UPDATE_URL)};
    req.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    QNetworkReply* reply = m_Nam->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply] { manifestFinished(reply); });
}

void Updater::manifestFinished(QNetworkReply* reply)
{
    reply->deleteLater();
    if (reply->error() != QNetworkReply::NoError) {
        qWarning() << "Update check failed:" << reply->errorString();
        checkDone();
        return;
    }

    QJsonObject manifest = QJsonDocument::fromJson(reply->readAll()).object();
    qint64 build = (qint64)manifest["build"].toDouble();
    QString version = manifest["version"].toString();
    if (build <= currentBuild()) {
        qInfo() << "Up to date (latest build" << build << ")";
        checkDone();
        return;
    }

    QFile failed(failedBuildFile());
    if (failed.open(QIODevice::ReadOnly) && failed.readAll().trimmed().toLongLong() == build) {
        qWarning() << "Build" << build << "failed to install before; waiting for a newer one."
                   << "See" << QDir(updateDir()).filePath("apply-update.log");
        checkDone();
        return;
    }

#ifdef Q_OS_WIN32
    QString arch = QSysInfo::buildCpuArchitecture() == "arm64" ? "arm64" : "x64";
    QJsonObject asset = manifest["windows"].toObject()[arch].toObject();
#else
    QJsonObject asset;
#endif
    QString url = asset["url"].toString();
    QString sha256 = asset["sha256"].toString().toLower();
    qint64 size = (qint64)asset["size"].toDouble();
    if (url.isEmpty() || sha256.size() != 64 || size <= 0) {
        qInfo() << "Build" << build << "has no download for this machine";
        checkDone();
        return;
    }

    qInfo() << "Update available: build" << build << version << "-" << manifest["notes"].toString();
    emit onUpdateAvailable(QString("%1 (build %2)").arg(version).arg(build),
                           "https://github.com/ZiggyGameDev/moonlight-qt/releases/latest");

    if (!installDirWritable()) {
        qInfo() << "Install folder isn't writable by this user, so not updating in place:"
                << QCoreApplication::applicationDirPath();
        checkDone();
        return;
    }

    QNetworkReply* dl = m_Nam->get(QNetworkRequest(QUrl(url)));
    connect(dl, &QNetworkReply::finished, this, [this, dl, sha256, size, build] {
        downloadFinished(dl, sha256, size, build);
    });
}

void Updater::downloadFinished(QNetworkReply* reply, QString sha256, qint64 size, qint64 build)
{
    reply->deleteLater();
    m_Busy = false;
    if (reply->error() != QNetworkReply::NoError) {
        qWarning() << "Update download failed:" << reply->errorString();
        checkDone();
        return;
    }
    QByteArray data = reply->readAll();
    QString actual = QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex();
    if (data.size() != size || actual != sha256) {
        qWarning() << "Update download doesn't match the manifest (size" << data.size() << "sha256" << actual << ")";
        checkDone();
        return;
    }

    QDir tmp(QStandardPaths::writableLocation(QStandardPaths::TempLocation));
    tmp.mkpath("moonlight-fixed-update");
    QString zipPath = tmp.filePath(QString("moonlight-fixed-update/moonlight-fixed-%1.zip").arg(build));
    QFile zip(zipPath);
    if (!zip.open(QIODevice::WriteOnly) || zip.write(data) != data.size()) {
        qWarning() << "Can't save the update to" << zipPath;
        checkDone();
        return;
    }
    zip.close();

    // moonlight-fixed: goes in right away; a running stream ends itself and reconnects after
    qInfo() << "UPDATE: build" << build << "downloaded; installing now (a running stream is restarted)";
    s_UpdateReady = true;
    m_ReadyBuild = build;
    m_ReadyZip = zipPath;
    m_CheckTimer.stop();
    m_ApplyTimer.start();
    tryApply();
}

void Updater::tryApply()
{
    if (!m_ReadyBuild || Session::get() != nullptr) {
        return;
    }
    m_ApplyTimer.stop();

    QDir tmp(QStandardPaths::writableLocation(QStandardPaths::TempLocation));
    QString scriptPath = tmp.filePath("moonlight-fixed-update/apply-update.ps1");
    QFile script(scriptPath);
    if (!script.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        qWarning() << "Can't write" << scriptPath;
        // Don't hold streams back for an update that can't go in
        s_UpdateReady = false;
        checkDone();
        return;
    }
    script.write(k_ApplyScript);
    script.close();

    QString dest = QDir::toNativeSeparators(QCoreApplication::applicationDirPath());
    QString exe = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
    QString log = QDir::toNativeSeparators(tmp.filePath("moonlight-fixed-update/apply-update.log"));
    QStringList args = {
        "-NoProfile", "-ExecutionPolicy", "Bypass", "-WindowStyle", "Hidden",
        "-File", QDir::toNativeSeparators(scriptPath),
        "-Zip", QDir::toNativeSeparators(m_ReadyZip),
        "-Dest", dest,
        "-ProcId", QString::number(QCoreApplication::applicationPid()),
        "-Exe", exe,
        "-Log", log,
        "-Build", QString::number(m_ReadyBuild),
        "-FailedFile", QDir::toNativeSeparators(failedBuildFile()),
    };
    if (!QProcess::startDetached("powershell.exe", args)) {
        qWarning() << "Couldn't start the update helper";
        // Don't hold streams back for an update that can't go in
        s_UpdateReady = false;
        checkDone();
        return;
    }
    qInfo() << "Restarting into build" << m_ReadyBuild;
    // We're on the updater thread; quit the app from the main thread
    QMetaObject::invokeMethod(QCoreApplication::instance(), &QCoreApplication::quit, Qt::QueuedConnection);
}
