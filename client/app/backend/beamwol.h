#pragma once
#include <QByteArray>
/** Build the standard magic packet only from a complete unicast MAC. */
inline QByteArray beamWakePacket(const QByteArray& mac)
{
    if (mac.size() != 6 || mac == QByteArray(6, char(0)) || (uchar(mac[0]) & 1)) return {};
    QByteArray result(6, char(0xff));
    for (int i = 0; i < 16; i++) result.append(mac);
    return result;
}
inline bool beamWakeSent(qint64 bytes) { return bytes == 102; }
