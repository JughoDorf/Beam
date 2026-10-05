#pragma once

#include "nvaddress.h"
#include <QByteArray>
#include <QVector>

// Reinstallation changes the server UUID and certificate. Match only hardware
// plus a local/manual endpoint; a shared public IP or name is insufficient.
inline bool beamSameHost(const QByteArray& firstMac, const QByteArray& secondMac,
                         const QVector<NvAddress>& first, const QVector<NvAddress>& second)
{
    if (firstMac.size() != 6 || firstMac != secondMac ||
        firstMac == QByteArray(6, '\0') || (static_cast<unsigned char>(firstMac[0]) & 1)) return false;
    for (const auto& a : first) {
        if (a.isNull()) continue;
        for (const auto& b : second) if (!b.isNull() && a == b) return true;
    }
    return false;
}
