#include "../../app/backend/beameasytier.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUuid>
#include <QDir>
#include <QThread>
#include <cstdlib>
#include <iostream>
#ifdef Q_OS_WIN
#include "../../../common/easytier/runtime_windows.h"
#endif
static void check(bool okay, const char *description) {
  if (!okay) { std::cerr << "FAIL: " << description << '\n'; std::exit(1); }
  std::cout << "PASS: " << description << '\n';
}
static QString invitation(const QJsonObject &object) {
  return "beam-easytier:v1:" + QJsonDocument(object).toJson(QJsonDocument::Compact).toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
}
static QByteArray contents(const QString &path) { QFile file(path); file.open(QFile::ReadOnly); return file.readAll(); }
int main(int argc, char **argv) {
  QCoreApplication app(argc, argv);
  QCoreApplication::setOrganizationName("Beam-EasyTier-Tests");
  QCoreApplication::setApplicationName(QUuid::createUuid().toString(QUuid::Id128));
  QStandardPaths::setTestModeEnabled(true);
  QTemporaryDir portable;
  check(portable.isValid(), "Private portable test directory exists");
  QSettings::setDefaultFormat(QSettings::IniFormat);
  QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, portable.path());
  const QString profile = QFileInfo(QSettings().fileName()).absolutePath() + "/beam-easytier/profile";
  const QJsonObject valid {{"version", 1}, {"network", "beam-" + QString(32, 'a')}, {"secret", QString(64, 'b')},
                          {"subnet", "10.213.91.0"}, {"port", 49000}, {"peers", "udp://node.example:11010"}, {"direct_only", true}};
  {
    BeamEasyTier backend;
    check(!backend.state().value("configured").toBool(), "Fresh portable client has no VPN profile");
    check(!backend.active(), "Status files are not polled while the EasyTier window is closed");
    backend.importInvitation(invitation(valid));
    check(backend.state().value("configured").toBool() && backend.state().value("address") == "10.213.91.1:49000",
          "Invitation imports the real server address");
    const auto original = contents(profile);
    backend.checkNodes();
    check(!backend.state().value("error").toString().isEmpty() && contents(profile) == original &&
          !backend.state().value("running").toBool(), "Missing probe module cannot replace the shared invitation pool or start a VPN");
    check(original.contains("server=0") && original.contains("listen=0") && original.contains("direct_only=1"),
          "Client uses a separate RPC port, dynamic UDP listener and server relay policy");
    for (const auto &field : {QString("version"), QString("port"), QString("peers"), QString("secret")}) {
      auto bad = valid;
      if (field == "version") bad[field] = 1.5;
      else if (field == "port") bad[field] = 49000.5;
      else if (field == "peers") bad[field] = "udp://node:11010\nsecret=bad";
      else bad[field] = "bad";
      backend.importInvitation(invitation(bad));
      check(!backend.state().value("error").toString().isEmpty() && contents(profile) == original,
            "Invalid invitation leaves the prior private network untouched");
    }
    backend.importInvitation("beam-easytier:v1:%invalid");
    check(contents(profile) == original, "Invalid base64 cannot replace the profile");
    check(!backend.state().contains("secret") && !backend.state().contains("network"), "QML state excludes the VPN key");
    backend.importInvitation(invitation(valid));
    auto multiple = valid; multiple["peers"] = "tcp://first.example:11010 udp://backup.example:11010";
    backend.importInvitation(invitation(multiple));
    check(contents(profile).contains("peers=tcp://first.example:11010 udp://backup.example:11010"),
          "Multiple common nodes are imported unchanged and keep the existing v1 schema");
    backend.importInvitation(invitation(valid));
    // Simulate helper-owned status only. No adapter, process, UAC or real profile.
#ifdef Q_OS_WIN
    {
      const auto root = QFileInfo(profile).absolutePath();
      beam::easytier::Handle lock(CreateFileW((root + "/host.lock").toStdWString().c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, 0, nullptr));
      check(lock.value != INVALID_HANDLE_VALUE, "Status fixture holds the helper lock");
      auto status = [&](QByteArray rows) {
        QFile file(root + "/status.json"); check(file.open(QFile::WriteOnly), "Status fixture opens");
        file.write("{\"ready\":true,\"peers\":" + rows + "}"); file.close(); backend.refresh();
      };
      status(R"([{"ipv4":"10.213.91.1","cost":"p2p","lat_ms":"14.5","tunnel_proto":"tcp","loss_rate":"0.3%"},{"ipv4":"10.5.6.7","cost":"p2p","lat_ms":"1","tunnel_proto":"udp","loss_rate":"0.0%"}])");
      check(backend.state().value("tcp_only").toBool() && backend.state().value("probe_loss").toString() == "0.3%" && backend.state().value("ping").toString() == "14.5", "Diagnostics describe the server route, not a bootstrap peer");
      status(R"([{"ipv4":"10.213.91.1","cost":"p2p","lat_ms":"12","tunnel_proto":"udp,tcp","loss_rate":"0.0%"}])");
      check(!backend.state().value("tcp_only").toBool() && backend.state().value("route").toString().contains("UDP/TCP"), "Multiple available tunnel protocols do not claim a single active transport");
      status(R"([{"ipv4":"10.213.91.1","cost":"unknown","tunnel_proto":"udp"}])");
      check(!backend.state().value("server_connected").toBool() && !backend.state().value("direct").toBool(), "Unknown route cost cannot masquerade as a connected relay or P2P");
      status("[]");
      check(!backend.state().contains("transport") && !backend.state().contains("probe_loss") && !backend.state().value("server_connected").toBool(), "Lost server route clears stale transport and loss");
      {
        QFile file(root + "/status.json"); check(file.open(QFile::WriteOnly), "Status fixture opens");
        file.write(R"({"ready":true,"peers":[{"ipv4":"10.213.91.1","cost":"p2p","lat_ms":"9","tunnel_proto":"udp","loss_rate":"0.0%"}]})");
      }
      check(!backend.state().contains("ping"), "Closed window keeps the last status without reading the files");
      backend.setActive(true);
      check(backend.active() && backend.state().value("ping").toString() == "9", "Opening the EasyTier window reads the status at once");
      {
        QFile file(root + "/network-info.json"); check(file.open(QFile::WriteOnly), "Node diagnostics fixture opens");
        file.write(R"({"config":"must-not-escape","hostname":"private-name","stun_info":{"public_ip":["8.8.8.8","8.8.8.8","2001:4860:4860::8888","127.0.0.1","invalid",42]}})"); file.close();
        backend.refresh();
        check(backend.state().value("external_ips").toStringList() == QStringList({"8.8.8.8", "2001:4860:4860::8888"}) &&
              !backend.state().contains("config") && !backend.state().contains("hostname"),
              "Only valid unique external IP observations enter UI state, never private node fields");
        std::filesystem::last_write_time(std::filesystem::path((root + "/network-info.json").toStdWString()),
          std::filesystem::file_time_type::clock::now() - std::chrono::seconds(70));
        backend.refresh();
        check(!backend.state().contains("external_ips") && backend.state().value("server_connected").toBool(),
              "Expired IP observations disappear without affecting the server route");
        check(file.open(QFile::WriteOnly), "Malformed diagnostics fixture opens"); file.write("not JSON"); file.close();
        backend.refresh();
        check(backend.state().value("external_ips").toStringList().isEmpty() && backend.state().value("server_connected").toBool(),
              "Invalid optional diagnostics do not interrupt a working route");
      }
      QElapsedTimer ticks; ticks.start();
      int changes = 0;
      auto counter = QObject::connect(&backend, &BeamEasyTier::changed, [&] { ++changes; });
      status(R"([{"ipv4":"10.213.91.1","cost":"p2p","lat_ms":"7","tunnel_proto":"udp","loss_rate":"0.0%"}])");
      changes = 0;
      {
        QFile file(root + "/status.json"); check(file.open(QFile::WriteOnly), "Status fixture opens");
        file.write(R"({"ready":true,"peers":[{"ipv4":"10.213.91.1","cost":"p2p","lat_ms":"5","tunnel_proto":"udp","loss_rate":"0.0%"}]})");
      }
      while (!changes && ticks.elapsed() < 5000) { app.processEvents(); QThread::msleep(10); }
      check(changes && backend.state().value("ping").toString() == "5", "The open window follows status changes every two seconds");
      backend.setActive(false);
      check(!backend.active(), "Closing the EasyTier window stops status polling");
      const auto stale = std::filesystem::path((root + "/status.json").toStdWString());
      std::filesystem::last_write_time(stale, std::filesystem::file_time_type::clock::now() - std::chrono::seconds(20));
      backend.setActive(true);
      check(!backend.state().value("ready").toBool() && !backend.state().value("server_connected").toBool() && !backend.state().value("direct").toBool() && !backend.state().contains("ping"), "Reopening clears stale P2P route and latency until helper status is fresh");
      check(beam::easytier::status_observed(std::filesystem::path(root.toStdWString())), "The open interface requests fresh helper status");
      const auto closedState = backend.state();
      backend.setActive(false);
      {
        QFile file(root + "/status.json"); check(file.open(QFile::WriteOnly), "Status fixture opens");
        file.write(R"({"ready":true,"peers":[]})");
      }
      changes = 0; ticks.restart();
      while (ticks.elapsed() < 2500) { app.processEvents(); QThread::msleep(10); }
      check(!changes && backend.state() == closedState, "No status reads after the window closed");
      QObject::disconnect(counter);
    }
    // Beam ID: typed IDs are recognised, addresses are not; nothing starts without the module.
    for (const auto &id : {"482 913 557", "482-913-557", " 482913557 ", "482913557:47000"})
      check(backend.isBeamId(id), "A typed Beam ID is recognised");
    for (const auto &address : {"192.168.1.10", "10.200.122.1:49000", "beam.local", "48291355", "082 913 557", "482913557:80"})
      check(!backend.isBeamId(address), "Addresses and malformed IDs are not taken for a Beam ID");
    check(backend.idForAddress("10.200.122.1").isEmpty(), "No Beam ID is remembered before connecting");
    check(backend.canonicalId(" 482-913-557:49000 ") == "482 913 557" &&
          backend.canonicalId("482913557:47000") == "482 913 557:47000" && backend.canonicalId("bad").isEmpty(),
          "Default-port and differently grouped IDs match the canonical network status");
    const auto before = contents(profile);
    backend.connectId("482 913 557");
    check(backend.state().value("error").toString().contains("Beam Connect") && !backend.state().value("busy").toBool() &&
          contents(profile) == before && backend.idForAddress("10.200.122.1").isEmpty(),
          "Without the module an ID connection explains it and changes nothing");
    {
      beam::easytier::Profile shared; shared.id = "482913557"; shared.server = false; shared.listen = 0; shared.rpc = 18888;
      shared.peers = "tcp://node.example:11010";
      beam::easytier::derive_identity(shared);
      QFile file(profile); check(file.open(QFile::WriteOnly), "ID profile fixture opens");
      file.write(QByteArray::fromStdString(beam::easytier::serialize(shared))); file.close();
      backend.refresh();
      check(backend.state().value("id") == "482 913 557" && backend.state().value("address") == "10.200.122.1:49000",
            "An ID profile shows the ID and the host address derived from it");
      check(!backend.state().contains("secret") && !backend.state().contains("network"), "QML state of an ID network excludes the key");
    }
    {
      QSettings settings; settings.beginGroup("beamIds"); settings.setValue("10.200.122.1", "482 913 557");
    }
    check(backend.idForAddress("10.200.122.1") == "482 913 557" && backend.idForAddress("10.200.122.2").isEmpty(),
          "An offline card finds the remembered ID of its own address only");
#endif
    backend.start();
    QElapsedTimer wait; wait.start();
    while (backend.state().value("busy").toBool() && wait.elapsed() < 5000) { app.processEvents(); QThread::msleep(10); }
    check(!backend.state().value("running").toBool() && !backend.state().value("busy").toBool() && !backend.state().value("error").toString().isEmpty(),
          "Missing optional module returns an error without starting a network");
  }
  // Regression: registry-backed QSettings::fileName() must never become a disk directory.
  QSettings::setDefaultFormat(QSettings::NativeFormat);
  const auto nativeRoot = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
  {
    BeamEasyTier backend; backend.importInvitation(invitation(valid));
    check(contents(nativeRoot + "/beam-easytier/profile").contains("server=0"), "Installed client stores the profile in user AppLocalData, never Program Files or a registry-key path");
  }
  check(nativeRoot.contains("qttest"), "Native test cleanup is restricted to Qt test storage");
  QDir(nativeRoot).removeRecursively();
  return 0;
}
