#pragma once

#include <QDateTime>
#include <QSettings>
#include <QString>

// Beam: the screen streamed last from each server, and when. The start screen offers
// to continue with it, and the server card shows and opens that screen.
namespace BeamRecent
{
    inline QString key(const QString& uuid, const char* field)
    {
        return QString("beamrecent/%1/%2").arg(uuid, field);
    }

    inline void remember(const QString& uuid, int appId)
    {
        QSettings settings;
        settings.setValue(key(uuid, "appid"), appId);
        settings.setValue(key(uuid, "time"), QDateTime::currentSecsSinceEpoch());
    }

    // 0 when nothing was streamed from this server yet
    inline int appId(const QString& uuid)
    {
        return QSettings().value(key(uuid, "appid"), 0).toInt();
    }

    // Seconds since the epoch, 0 when never
    inline qint64 time(const QString& uuid)
    {
        return QSettings().value(key(uuid, "time"), 0).toLongLong();
    }
}
