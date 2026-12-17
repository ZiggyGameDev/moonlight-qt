#include "autoreconnect.h"

#include "backend/computermanager.h"
#include "backend/nvapp.h"
#include "backend/nvcomputer.h"
#include "backend/updater.h"
#include "streaming/session.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QReadLocker>
#include <QSettings>

#define SER_GROUP "fixed_autoreconnect"
#define SER_ARMED "armed"
#define SER_UUID "uuid"
#define SER_PCNAME "pcname"
#define SER_APPID "appid"
#define SER_APPNAME "appname"

// Minimum time between starting two attempts. A failed attempt also spends its own
// connection timeouts (2-5 s while the host is unreachable), so this mostly matters for
// attempts the host refuses quickly.
#define MIN_ATTEMPT_SPACING_MS 1000

AutoReconnect* AutoReconnect::get()
{
    static AutoReconnect* s_Instance = new AutoReconnect();
    return s_Instance;
}

AutoReconnect::AutoReconnect(QObject* parent)
    : QObject(parent)
{
    QSettings settings;
    settings.beginGroup(SER_GROUP);
    m_ComputerUuid = settings.value(SER_UUID).toString();
    m_ComputerName = settings.value(SER_PCNAME).toString();
    m_AppId = settings.value(SER_APPID, 0).toInt();
    m_AppName = settings.value(SER_APPNAME).toString();
    m_Armed = settings.value(SER_ARMED, false).toBool() && !m_ComputerUuid.isEmpty();
    settings.endGroup();
}

void AutoReconnect::save()
{
    QSettings settings;
    settings.beginGroup(SER_GROUP);
    settings.setValue(SER_ARMED, m_Armed);
    settings.setValue(SER_UUID, m_ComputerUuid);
    settings.setValue(SER_PCNAME, m_ComputerName);
    settings.setValue(SER_APPID, m_AppId);
    settings.setValue(SER_APPNAME, m_AppName);
    settings.endGroup();
}

void AutoReconnect::setStatus(const QString& status)
{
    if (m_Status != status) {
        m_Status = status;
        emit statusChanged();
    }
}

void AutoReconnect::streamStarted(NvComputer* computer, const NvApp& app)
{
    {
        QReadLocker lock(&computer->lock);
        m_ComputerUuid = computer->uuid;
        m_ComputerName = computer->name;
    }
    m_AppId = app.id;
    m_AppName = app.name;

    bool wasArmed = m_Armed;
    m_Armed = true;
    m_Attempts = 0;
    m_LastError.clear();
    save();

    qInfo() << "AUTO-RECONNECT: armed for" << m_ComputerName << "/" << m_AppName;

    emit targetChanged();
    emit statusChanged();
    if (!wasArmed) {
        emit armedChanged();
    }
}

void AutoReconnect::pause(const QString& why)
{
    if (!m_Armed) {
        return;
    }

    m_Armed = false;
    save();

    qInfo() << "AUTO-RECONNECT: paused (" << why << "); resumes with the next stream";

    emit armedChanged();
}

void AutoReconnect::beginRound(const QString& why)
{
    m_Attempts = 0;
    m_LastError = why.trimmed();
    m_LastAttemptMs = 0;
    setStatus(tr("Waiting for %1...").arg(m_ComputerName));
    emit statusChanged();

    qInfo() << "AUTO-RECONNECT: reconnecting to" << m_ComputerName << "(" << QString(m_LastError).replace('\n', ' ') << ")";
}

void AutoReconnect::noteFailure(const QString& text)
{
    QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) {
        trimmed = tr("The stream ended.");
    }

    m_LastError = trimmed;
    emit statusChanged();

    qInfo() << "AUTO-RECONNECT: attempt" << m_Attempts << "failed:" << QString(trimmed).replace('\n', ' ');
}

Session* AutoReconnect::tryCreateSession(ComputerManager* manager)
{
    if (!m_Armed || manager == nullptr) {
        return nullptr;
    }

    // An update is going in: Moonlight is about to restart (and will carry on reconnecting)
    if (Updater::updateReady()) {
        setStatus(tr("Installing a Moonlight update..."));
        return nullptr;
    }

    // Let the startup update check finish first (up to 30 s), so a newer build goes in
    // before we stream instead of interrupting the stream later
    static QElapsedTimer s_SinceStart;
    if (!s_SinceStart.isValid()) {
        s_SinceStart.start();
    }
    if (!Updater::startupCheckDone() && s_SinceStart.elapsed() < 30000) {
        setStatus(tr("Checking for Moonlight updates..."));
        return nullptr;
    }

    // The previous session is still being torn down; starting now would block the UI
    if (Session::get() != nullptr) {
        setStatus(tr("Closing the old stream..."));
        return nullptr;
    }

    qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_LastAttemptMs != 0 && now - m_LastAttemptMs < MIN_ATTEMPT_SPACING_MS) {
        return nullptr;
    }

    NvComputer* computer = nullptr;
    for (NvComputer* c : manager->getComputers()) {
        QReadLocker lock(&c->lock);
        if (c->uuid == m_ComputerUuid) {
            computer = c;
            break;
        }
    }

    if (computer == nullptr) {
        setStatus(tr("%1 isn't in the PC list anymore.").arg(m_ComputerName));
        return nullptr;
    }

    NvApp app;
    {
        QReadLocker lock(&computer->lock);

        if (computer->state != NvComputer::CS_ONLINE) {
            setStatus(tr("Waiting for %1 to answer...").arg(computer->name));
            return nullptr;
        }

        if (computer->pairState != NvComputer::PS_PAIRED) {
            setStatus(tr("%1 is not paired.").arg(computer->name));
            return nullptr;
        }

        // Resume whatever is running on the host; otherwise start the app we were streaming
        int wantedId = computer->currentGameId != 0 ? computer->currentGameId : m_AppId;
        for (const NvApp& a : computer->appList) {
            if (a.id == wantedId) {
                app = a;
                break;
            }
        }

        if (app.id == 0) {
            setStatus(tr("Loading the app list from %1...").arg(computer->name));
            return nullptr;
        }
    }

    m_LastAttemptMs = now;
    m_Attempts++;
    setStatus(tr("Connecting to %1 (attempt %2)...").arg(m_ComputerName).arg(m_Attempts));
    emit statusChanged();

    qInfo() << "AUTO-RECONNECT: attempt" << m_Attempts << "->" << m_ComputerName << "/" << app.name;

    return new Session(computer, app);
}
