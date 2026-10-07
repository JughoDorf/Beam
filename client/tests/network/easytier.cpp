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
