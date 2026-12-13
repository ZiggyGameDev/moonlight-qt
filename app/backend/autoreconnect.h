#pragma once

// moonlight-fixed: keep reconnecting to the last PC.
//
// Every stream that starts "arms" auto-reconnect and remembers its PC and app. While armed,
// a stream that ends for any reason other than the user quitting it (laptop slept, Wi-Fi
// dropped, host restarted, ...) lands on ReconnectSegue.qml instead of the app grid, and that
// page keeps starting the stream again whenever the Moonlight window is focused and the PC
// answers. Quitting the stream on purpose (Ctrl+Alt+Shift+Q, Ctrl+Alt+Shift+E, the gamepad
// quit combo, closing the stream window, or Esc on the reconnect page) pauses it until the
// next stream starts. The state is saved, so a restarted Moonlight carries on reconnecting.

#include <QObject>
#include <QString>

class ComputerManager;
class NvComputer;
class NvApp;
class Session;

class AutoReconnect : public QObject
{
    Q_OBJECT

    Q_PROPERTY(bool armed READ armed NOTIFY armedChanged)
    Q_PROPERTY(QString computerName READ computerName NOTIFY targetChanged)
    Q_PROPERTY(QString appName READ appName NOTIFY targetChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(QString lastError READ lastError NOTIFY statusChanged)
    Q_PROPERTY(int attempts READ attempts NOTIFY statusChanged)

public:
    static AutoReconnect* get();

    bool armed() const { return m_Armed; }
    QString computerName() const { return m_ComputerName; }
    QString appName() const { return m_AppName; }
    QString status() const { return m_Status; }
    QString lastError() const { return m_LastError; }
    int attempts() const { return m_Attempts; }

    // A stream is now running (main thread): arm, and remember where it goes
    void streamStarted(NvComputer* computer, const NvApp& app);

    // The user quit on purpose: stop reconnecting until the next stream starts
    Q_INVOKABLE void pause(const QString& why);

    // A new reconnect round begins (the stream just ended, or Moonlight just started);
    // why is shown on the reconnect page
    Q_INVOKABLE void beginRound(const QString& why);

    // Called about once a second by ReconnectSegue while the window is focused.
    // Returns a Session ready to hand to StreamSegue, or null if it isn't time yet.
    Q_INVOKABLE Session* tryCreateSession(ComputerManager* manager);

    // A reconnect attempt failed with this message (shown on the reconnect page)
    Q_INVOKABLE void noteFailure(const QString& text);

signals:
    void armedChanged();
    void targetChanged();
    void statusChanged();

private:
    explicit AutoReconnect(QObject* parent = nullptr);
    void setStatus(const QString& status);
    void save();

    bool m_Armed = false;
    QString m_ComputerUuid;
    QString m_ComputerName;
    int m_AppId = 0;
    QString m_AppName;

    QString m_Status;
    QString m_LastError;
    int m_Attempts = 0;
    qint64 m_LastAttemptMs = 0;
};
