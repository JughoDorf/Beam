#pragma once
#include "beamupdatefeed.h"
#include <QObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSaveFile>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <memory>

class AutoUpdateChecker : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool automatic READ automatic WRITE setAutomatic NOTIFY stateChanged)
    Q_PROPERTY(bool includePreview READ includePreview WRITE setIncludePreview NOTIFY stateChanged)
    Q_PROPERTY(bool automaticInstall READ automaticInstall WRITE setAutomaticInstall NOTIFY stateChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY stateChanged)
    Q_PROPERTY(bool available READ available NOTIFY stateChanged)
    Q_PROPERTY(bool ready READ ready NOTIFY stateChanged)
    Q_PROPERTY(QString newVersion READ newVersion NOTIFY stateChanged)
    Q_PROPERTY(QString status READ status NOTIFY stateChanged)
    Q_PROPERTY(double progress READ progress NOTIFY stateChanged)
    Q_PROPERTY(bool supported READ supported CONSTANT)
public:
    explicit AutoUpdateChecker(QObject* parent = nullptr);
    ~AutoUpdateChecker() override;
    bool supported() const;
    bool automatic() const;
    bool includePreview() const;
    bool automaticInstall() const;
    void setAutomatic(bool value);
    void setIncludePreview(bool value);
    void setAutomaticInstall(bool value);
    bool busy() const { return m_Reply != nullptr; }
    bool available() const { return !m_Release.version.isEmpty(); }
    bool ready() const { return !m_DownloadPath.isEmpty(); }
    QString newVersion() const { return m_Release.version; }
    QString status() const { return m_Status; }
    double progress() const { return m_Release.bytes ? double(m_Received) / m_Release.bytes : 0; }
    Q_INVOKABLE void start();
    Q_INVOKABLE void checkNow();
    Q_INVOKABLE void download();
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void showInstaller();
    Q_INVOKABLE void installDownloaded();
    Q_INVOKABLE void setSessionActive(bool active);
signals:
    void stateChanged();
protected:
    virtual QNetworkAccessManager* createNetworkManager();
    virtual QString installedServerVersion() const;
    virtual bool launchInstaller(const QString& path);
private:
    void check(bool manual);
    void clearTransfer();
    void message(const QString& text);
    bool verifyDownloaded();
    QNetworkAccessManager* m_Nam = nullptr;
    QNetworkReply* m_Reply = nullptr;
    QByteArray m_Feed;
    BeamUpdateRelease m_Release;
    QString m_Status, m_DownloadPath;
    qint64 m_Received = 0;
    bool m_SessionActive = false;
    QElapsedTimer m_LastAttempt, m_ProgressTimer;
    std::unique_ptr<QSaveFile> m_File;
    QCryptographicHash m_Hash {QCryptographicHash::Sha256};
};
