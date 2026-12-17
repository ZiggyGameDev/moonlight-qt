#include "updater.h"
#include "streaming/session.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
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
# moonlight-fixed: a small window so the user sees the update going in, not a silent restart
$form = $null
try {
    Add-Type -AssemblyName System.Windows.Forms, System.Drawing
    $form = New-Object System.Windows.Forms.Form
    $form.Text = 'Moonlight Modded'
    $form.Size = New-Object System.Drawing.Size(460, 150)
    $form.StartPosition = 'CenterScreen'
    $form.FormBorderStyle = 'FixedDialog'
    $form.MaximizeBox = $false; $form.MinimizeBox = $false; $form.TopMost = $true
    $label = New-Object System.Windows.Forms.Label
    $label.Text = "Installing Moonlight Modded build $Build...`r`nIt restarts by itself when done."
    $label.Font = New-Object System.Drawing.Font('Segoe UI', 11)
    $label.SetBounds(20, 15, 410, 50)
    $bar = New-Object System.Windows.Forms.ProgressBar
    $bar.Style = 'Marquee'; $bar.MarqueeAnimationSpeed = 30
    $bar.SetBounds(20, 70, 405, 20)
    $form.Controls.Add($label); $form.Controls.Add($bar)
    $form.Show()
    [System.Windows.Forms.Application]::DoEvents()
} catch { $form = $null }
function Pump { if ($form) { [System.Windows.Forms.Application]::DoEvents() } }
# Only one update helper at a time (two Moonlight windows can each start one)
$mutex = New-Object System.Threading.Mutex($false, 'Local\MoonlightFixedUpdate')
$haveMutex = $false
$failed = $false
try {
    try { $haveMutex = $mutex.WaitOne(180000) } catch [System.Threading.AbandonedMutexException] { $haveMutex = $true }
    if (-not $haveMutex) { throw "another update helper is still running" }
    Write-Output "$(Get-Date -Format s) installing build $Build into $Dest"

    # Never put an older build over a newer one (a second helper may run after the first)
    $marker = Join-Path $Dest 'fixed-build.txt'
    if ((Test-Path $marker) -and ([int64]((Get-Content $marker -Raw).Trim()) -ge [int64]$Build)) {
        Write-Output "build $((Get-Content $marker -Raw).Trim()) is already installed; nothing to do"
        return
    }

    # Wait for every Moonlight running from this folder to exit (not just the one that started
    # us), then close any that are left: they'd keep the files locked
    try { Wait-Process -Id $ProcId -Timeout 30 } catch {}
    $deadline = (Get-Date).AddSeconds(30)
    while ($true) {
        $running = @(Get-Process -Name Moonlight -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($Dest, [StringComparison]::OrdinalIgnoreCase) })
        if ($running.Count -eq 0) { break }
        if ((Get-Date) -gt $deadline) {
            Write-Output "closing Moonlight still running from $Dest (pid $($running.Id -join ', '))"
            $running | Stop-Process -Force -ErrorAction SilentlyContinue
            Start-Sleep -Seconds 2
            break
        }
        Pump; Start-Sleep -Milliseconds 500
    }
    Pump; Start-Sleep -Milliseconds 500

    $stage = Join-Path $env:TEMP "moonlight-fixed-update\stage-$Build"
    if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
    # Not Expand-Archive: a PowerShell 7 module path inherited from the parent breaks it
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    Pump
    [IO.Compression.ZipFile]::ExtractToDirectory($Zip, $stage)
    Pump
    $src = $stage
    $top = @(Get-ChildItem $stage)
    if ($top.Count -eq 1 -and $top[0].PSIsContainer) { $src = $top[0].FullName }
    if (-not (Test-Path (Join-Path $src 'Moonlight.exe'))) { throw "Moonlight.exe is not in the update" }

    $backup = "$Dest.previous"
    robocopy $Dest $backup /MIR /NFL /NDL /NJH /NJS /NP | Out-Null
    Pump

    $ok = $false
    for ($i = 0; $i -lt 20 -and -not $ok; $i++) {
        try {
            Copy-Item -Path (Join-Path $src '*') -Destination $Dest -Recurse -Force
            $ok = $true
        } catch {
            Write-Output "copy attempt $i failed: $_"
            Get-Process -Name Moonlight -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($Dest, [StringComparison]::OrdinalIgnoreCase) } | Stop-Process -Force -ErrorAction SilentlyContinue
            Start-Sleep -Seconds 1
        }
    }
    if (-not $ok) {
        Write-Output 'update failed, restoring the previous build'
        $failed = $true
        robocopy $backup $Dest /MIR /NFL /NDL /NJH /NJS /NP | Out-Null
    } else {
        Set-Content -Path $marker -Value $Build
        Write-Output "updated $Dest to build $Build"
        Remove-Item -Force $FailedFile -ErrorAction SilentlyContinue
    }
    Remove-Item -Recurse -Force $stage -ErrorAction SilentlyContinue
    Remove-Item -Force $Zip -ErrorAction SilentlyContinue
} catch {
    Write-Output "update error: $_"
    $failed = $true
} finally {
    if ($failed) {
        # "<build> <tries>": the app gives a build 3 tries before waiting for a newer one
        $tries = 1
        if (Test-Path $FailedFile) {
            $prev = (Get-Content $FailedFile -Raw).Trim() -split '\s+'
            if ($prev[0] -eq $Build -and $prev.Count -gt 1) { $tries = [int]$prev[1] + 1 }
        }
        Set-Content -Path $FailedFile -Value "$Build $tries"
    }
    if ($haveMutex) { $mutex.ReleaseMutex() }
    if ($form) { $form.Close(); $form.Dispose() }
    # Start Moonlight unless one is already running from this folder
    if (-not @(Get-Process -Name Moonlight -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($Dest, [StringComparison]::OrdinalIgnoreCase) }).Count) {
        Start-Process -FilePath $Exe
    }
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

static QString buildTimeText(qint64 build)
{
    // Build numbers are the build time, yyyyMMddHHmm
    QDateTime when = QDateTime::fromString(QString::number(build), "yyyyMMddHHmm");
    return when.isValid() ? when.toString("d MMM yyyy HH:mm") : QString();
}

QString Updater::buildInfo()
{
    qint64 build = currentBuild();
    if (build == 0) {
        return QObject::tr("Moonlight Modded developer build (%1)").arg(VERSION_STR);
    }
    return QObject::tr("Moonlight Modded build %1, released %2").arg(build).arg(buildTimeText(build));
}

void Updater::start()
{
    qInfo() << "moonlight-fixed build" << currentBuild() << "update manifest" << FIXED_UPDATE_URL;

    // moonlight-fixed: the update helper's log lives in this machine's %TEMP%; copy what the
    // last run wrote into our log (which is shipped to the host) so failures can be read there
    {
        QString logPath = QDir(updateDir()).filePath("apply-update.log");
        QFile helperLog(logPath);
        if (helperLog.exists() && helperLog.open(QIODevice::ReadOnly)) {
            QStringList lines = QString::fromUtf8(helperLog.readAll()).split('\n');
            helperLog.close();
            int first = qMax(0, (int)lines.size() - 60);
            for (int i = first; i < lines.size(); i++) {
                QString line = lines[i].trimmed();
                // Skip the transcript's ***** banner lines
                if (!line.isEmpty() && !line.startsWith("*****")) {
                    qInfo().noquote() << "UPDATE-HELPER:" << line;
                }
            }
            QFile::remove(logPath + ".old");
            QFile::rename(logPath, logPath + ".old");
        }
    }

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

    // "<build> <tries>" (older helpers wrote just "<build>", meaning one failed try)
    QFile failed(failedBuildFile());
    QStringList failedParts = failed.open(QIODevice::ReadOnly)
            ? QString::fromUtf8(failed.readAll()).simplified().split(' ', Qt::SkipEmptyParts)
            : QStringList();
    int failedTries = failedParts.size() > 1 ? failedParts[1].toInt() : 1;
    if (!failedParts.isEmpty() && failedParts[0].toLongLong() == build && failedTries >= 3) {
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

    emit statusChanged(tr("Downloading build %1 (released %2)...").arg(build).arg(buildTimeText(build)), 0);

    QNetworkReply* dl = m_Nam->get(QNetworkRequest(QUrl(url)));
    connect(dl, &QNetworkReply::downloadProgress, this, [this, build, size](qint64 received, qint64 total) {
        if (total <= 0) {
            total = size;
        }
        emit statusChanged(tr("Downloading build %1 (released %2)...").arg(build).arg(buildTimeText(build)),
                           total > 0 ? (int)qBound((qint64)0, received * 100 / total, (qint64)100) : 0);
    });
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
        emit statusChanged(QString(), 0);
        checkDone();
        return;
    }
    QByteArray data = reply->readAll();
    QString actual = QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex();
    if (data.size() != size || actual != sha256) {
        qWarning() << "Update download doesn't match the manifest (size" << data.size() << "sha256" << actual << ")";
        emit statusChanged(QString(), 0);
        checkDone();
        return;
    }

    QDir tmp(QStandardPaths::writableLocation(QStandardPaths::TempLocation));
    tmp.mkpath("moonlight-fixed-update");
    QString zipPath = tmp.filePath(QString("moonlight-fixed-update/moonlight-fixed-%1.zip").arg(build));
    QFile zip(zipPath);
    if (!zip.open(QIODevice::WriteOnly) || zip.write(data) != data.size()) {
        qWarning() << "Can't save the update to" << zipPath;
        emit statusChanged(QString(), 0);
        checkDone();
        return;
    }
    zip.close();

    // moonlight-fixed: goes in right away; a running stream ends itself and reconnects after
    qInfo() << "UPDATE: build" << build << "downloaded; installing now (a running stream is restarted)";
    s_UpdateReady = true;
    m_ReadyBuild = build;
    m_ReadyZip = zipPath;
    emit statusChanged(tr("Installing build %1. Moonlight Modded restarts by itself in a moment...").arg(build), -1);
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
        emit statusChanged(QString(), 0);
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
        emit statusChanged(QString(), 0);
        checkDone();
        return;
    }
    qInfo() << "Restarting into build" << m_ReadyBuild;
    // We're on the updater thread; quit the app from the main thread. Leave the "Installing"
    // screen up for a moment first so it can be read; the helper shows its own window next.
    QTimer::singleShot(1500, this, [] {
        QMetaObject::invokeMethod(QCoreApplication::instance(), &QCoreApplication::quit, Qt::QueuedConnection);
    });
}
