#pragma once

#include "identitymanager.h"
#include "nvapp.h"
#include "nvaddress.h"

#include <Limelight.h>

#include <QUrl>
#include <QNetworkAccessManager>
#include <QNetworkReply>

class NvComputer;

class NvDisplayMode
{
public:
    bool operator==(const NvDisplayMode& other) const
    {
        return width == other.width &&
                height == other.height &&
                refreshRate == other.refreshRate;
    }

    int width;
    int height;
    int refreshRate;
};
Q_DECLARE_TYPEINFO(NvDisplayMode, Q_PRIMITIVE_TYPE);

// Beam: stream size (and frame rate, bitrate in Kbps) for a screen
struct BeamStreamSize
{
    int width;
    int height;
    int fps;
    int bitrate;
};

class GfeHttpResponseException : public std::exception
{
public:
    GfeHttpResponseException(int statusCode, QString message) :
        m_StatusCode(statusCode),
        m_StatusMessage(message.toUtf8())
    {

    }

    const char* what() const throw()
    {
        return m_StatusMessage.constData();
    }

    const char* getStatusMessage() const
    {
        return m_StatusMessage.constData();
    }

    int getStatusCode() const
    {
        return m_StatusCode;
    }

    QString toQString() const
    {
        return QString::fromUtf8(m_StatusMessage) + " (Error " + QString::number(m_StatusCode) + ")";
    }

private:
    int m_StatusCode;
    QByteArray m_StatusMessage;
};

class QtNetworkReplyException : public std::exception
{
public:
    QtNetworkReplyException(QNetworkReply::NetworkError error, QString errorText) :
        m_Error(error),
        m_ErrorText(errorText.toUtf8())
    {

    }

    const char* what() const throw()
    {
        return m_ErrorText.constData();
    }

    const char* getErrorText() const
    {
        return m_ErrorText.constData();
    }

    QNetworkReply::NetworkError getError() const
    {
        return m_Error;
    }

    QString toQString() const
    {
        return QString::fromUtf8(m_ErrorText) + " (Error " + QString::number(m_Error) + ")";
    }

private:
    QNetworkReply::NetworkError m_Error;
    QByteArray m_ErrorText;
};

class NvHTTP : public QObject
{
    Q_OBJECT

public:
    enum NvLogLevel {
        NVLL_NONE,
        NVLL_ERROR,
        NVLL_VERBOSE
    };

    explicit NvHTTP(NvAddress address, uint16_t httpsPort, QSslCertificate serverCert, bool useTrueUid, QNetworkAccessManager* nam = nullptr);

    explicit NvHTTP(NvComputer* computer, QNetworkAccessManager* nam = nullptr);

    static
    int
    getCurrentGame(QString serverInfo);

    QString
    getServerInfo(NvLogLevel logLevel, bool fastFail = false);

    static
    void
    verifyResponseStatus(QString xml);

    static
    QString
    getXmlString(QString xml,
                 QString tagName);

    static
    QByteArray
    getXmlStringFromHex(QString xml,
                        QString tagName);

    // Beam: with postBody, a POST with that body (text/plain, UTF-8) instead of a GET
    QString
    openConnectionToString(QUrl baseUrl,
                           QString command,
                           QString arguments,
                           int timeoutMs,
                           NvLogLevel logLevel = NvLogLevel::NVLL_VERBOSE,
                           const QByteArray* postBody = nullptr);

    void setServerCert(QSslCertificate serverCert);

    // Beam login: accept whatever certificate the server presents and remember it.
    // The login handshake then proves that this certificate belongs to the server.
    void setTrustOnFirstUse(bool enable);
    QSslCertificate lastPeerCert();
    void setAddress(NvAddress address);
    void setHttpsPort(uint16_t port);
    void setTrueUid(bool useTrueUid);

    NvAddress address();

    QSslCertificate serverCert();

    uint16_t httpPort();

    uint16_t httpsPort();

    static
    QVector<int>
    parseQuad(QString quad);

    void
    quitApp();

    void
    startApp(QString verb,
             bool isGfe,
             int appId,
             PSTREAM_CONFIGURATION streamConfig,
             bool sops,
             bool localAudio,
             int gamepadMask,
             bool persistGameControllersOnDisconnect,
             QString& rtspSessionUrl,
             bool viewOnly = false,
             bool unstableNetwork = false);

    // Beam: switch the captured display during a stream (appId from the app list).
    // With a size, the stream changes to it in the same session; returns its first
    // frame number, or -1 if the size did not change (older servers).
    // virtualMode is the mode of the virtual screen, when that is the target.
    int
    beamSwitchDisplay(int appId, const BeamStreamSize* size = nullptr, const BeamStreamSize* virtualMode = nullptr);

    // Beam: turn control on or off for this client's streams
    void
    beamSetViewOnly(bool viewOnly);

    // Beam: ask the server to forget this device (log out)
    void
    beamLogout();

    // Beam: the server's clipboard text (shared clipboard, during a stream with control).
    // Returns false when the server's clipboard holds no text; sequence changes with
    // every change of the server's clipboard.
    bool
    beamGetClipboard(QString& text, quint32& sequence);

    // Beam: put text on the server's clipboard; returns its new sequence number
    quint32
    beamSetClipboard(const QString& text);

    // Beam: a JPEG picture of what a screen of the server shows now (appId 0: the
    // user's main screen), for the server card. Throws when there is none.
    QByteArray
    beamGetSnapshot(int appId);

    QVector<NvApp>
    getAppList();

    QImage
    getBoxArt(int appId);

    static
    QVector<NvDisplayMode>
    getDisplayModeList(QString serverInfo);

    QUrl m_BaseUrlHttp;
    QUrl m_BaseUrlHttps;
private:
    void
    handleSslErrors(QNetworkReply* reply, const QList<QSslError>& errors);

    QNetworkReply*
    openConnection(QUrl baseUrl,
                   QString command,
                   QString arguments,
                   int timeoutMs,
                   NvLogLevel logLevel,
                   const QByteArray* postBody = nullptr);

    NvAddress m_Address;
    QNetworkAccessManager* m_Nam;
    QSslCertificate m_ServerCert;
    bool m_UseTrueUid;
    bool m_TrustOnFirstUse = false;
    QSslCertificate m_LastPeerCert;
};
