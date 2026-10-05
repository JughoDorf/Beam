#include "backend/beamhostidentity.h"
#include <QCoreApplication>
#include <cstdlib>
#include <iostream>

static void require(bool value) { if (!value) std::abort(); }
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const auto mac = QByteArray::fromHex("aabbccddee02");
    const NvAddress lan("192.168.100.50", 49000), vpn("100.64.0.10", 49000);
    require(beamSameHost(mac, mac, {lan}, {lan}));
    require(beamSameHost(mac, mac, {vpn}, {vpn, lan}));
    require(!beamSameHost(mac, QByteArray::fromHex("aabbccddee04"), {lan}, {lan}));
    require(!beamSameHost(mac, mac, {lan}, {NvAddress("192.168.100.51", 49000)}));
    require(!beamSameHost(mac, mac, {lan}, {NvAddress("192.168.100.50", 49100)}));
    require(!beamSameHost(QByteArray(), QByteArray(), {lan}, {lan}));
    require(!beamSameHost(QByteArray(6, '\0'), QByteArray(6, '\0'), {lan}, {lan}));
    require(!beamSameHost(QByteArray(6, '\xff'), QByteArray(6, '\xff'), {lan}, {lan}));
    require(!beamSameHost(QByteArray::fromHex("abbccddee002"), QByteArray::fromHex("abbccddee002"), {lan}, {lan}));
    require(!beamSameHost(mac, mac, {NvAddress()}, {lan}));
    require(!beamSameHost(mac, mac, {}, {lan}));
    std::cout << "PASS: 11 hardware/endpoint identity cases\n";
}
