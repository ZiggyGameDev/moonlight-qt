#pragma once

#include <QObject>
#include <QNetworkAccessManager>
#include <QVector>

class AutoUpdateChecker : public QObject
{
    Q_OBJECT

    // moonlight-fixed: update overlay and version line (main.qml)
    Q_PROPERTY(QString updateStatus READ updateStatus NOTIFY updateStatusChanged)
    Q_PROPERTY(int updateProgress READ updateProgress NOTIFY updateStatusChanged)
    Q_PROPERTY(QString buildInfo READ buildInfo CONSTANT)

public:
    QString updateStatus() const { return m_UpdateStatus; }
    int updateProgress() const { return m_UpdateProgress; }
    QString buildInfo() const;

    explicit AutoUpdateChecker(QObject *parent = nullptr);

    Q_INVOKABLE void start();

signals:
    void onUpdateAvailable(QString newVersion, QString url);
    void updateStatusChanged();

private slots:
    void handleUpdateCheckRequestFinished(QNetworkReply* reply);

private:
    void parseStringToVersionQuad(QString& string, QVector<int>& version);

    int compareVersion(QVector<int>& version1, QVector<int>& version2);

    QString getPlatform();

    QVector<int> m_CurrentVersionQuad;
    QNetworkAccessManager* m_Nam;
    QString m_UpdateStatus;
    int m_UpdateProgress = 0;
};
