#include "beameasytier.h"
#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QSettings>
#include <QStandardPaths>
#include <QThreadPool>
#include <QPointer>
#ifdef Q_OS_WIN
#include "../../../common/easytier/nodes_launch_windows.h"
namespace et = beam::easytier;
static et::fs::path directory() {
  // Native Windows QSettings uses a registry key, not a filesystem path.
  const QSettings settings;
  const QString location = settings.format() == QSettings::IniFormat ?
      QFileInfo(settings.fileName()).absolutePath() : QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
  return et::fs::path(location.toStdWString()) / "beam-easytier";
}
#endif
BeamEasyTier::BeamEasyTier(QObject *parent): QObject(parent) {
  connect(&m_Timer, &QTimer::timeout, this, &BeamEasyTier::refresh);
  m_Timer.setInterval(2000); refresh();
}
void BeamEasyTier::setActive(bool active) {
  if (active == m_Timer.isActive()) return;
  // Nobody sees the status otherwise: no registry/file reads on other pages or during a stream.
  if (active) { refresh(); m_Timer.start(); } else m_Timer.stop();
  emit activeChanged();
}
BeamEasyTier::~BeamEasyTier() {
#ifdef Q_OS_WIN
  try { et::stop(directory()); et::stop(et::node_check_directory(directory())); } catch (...) {}
#endif
}
void BeamEasyTier::refresh() {
  QVariantMap state {{"supported", false}, {"running", false}, {"installed", false}, {"configured", false}, {"busy", m_Busy}, {"error", m_Error}};
#ifdef Q_OS_WIN
  try {
    state["supported"] = true;
    state["installed"] = et::fs::is_regular_file(et::executable_directory() / "easytier/beam-easytier-host.exe");
    state["running"] = et::active(directory());
    state["configured"] = et::fs::is_regular_file(directory() / "profile");
    state["node_check"] = QJsonDocument::fromJson(QByteArray::fromStdString(et::node_check_result(directory()))).object().toVariantMap();
    if (state["configured"].toBool()) state["address"] = QString::fromStdString(et::address(et::parse(et::read(directory() / "profile", 4096))));
    const auto json = QJsonDocument::fromJson(QByteArray::fromStdString(et::read(directory() / "status.json"))).object();
    if (state["running"].toBool()) {
      state["ready"] = json.value("ready").toBool();
      state["peer_routes"] = json.value("peers").toVariant();
      const auto target = state.value("address").toString().section(':', 0, 0);
      state["route"] = tr("Ожидаем сервер");
      state["server_connected"] = false;
      for (const auto &peer : json.value("peers").toArray()) {
        const auto row = peer.toObject();
        if (row.value("ipv4").toString() != target) continue;
        const auto cost = row.value("cost").toString();
        state["server_connected"] = cost != "Local";
        state["route"] = cost == "p2p" ? tr("Прямое P2P") : cost == "Local" ? tr("На этом компьютере") : tr("Через ретранслятор");
        state["ping"] = row.value("lat_ms").toString();
        state["transport"] = row.value("tunnel_proto").toString();
        // This is EasyTier's tunnel probe loss, not lost video frames.
        state["probe_loss"] = row.value("loss_rate").toString();
        state["tcp_only"] = cost == "p2p" &&
            state["transport"].toString().contains("tcp", Qt::CaseInsensitive) &&
            !state["transport"].toString().contains("udp", Qt::CaseInsensitive);
      }
    } else if (m_Error.isEmpty() && json.contains("error")) state["error"] = tr("EasyTier остановился. Проверьте права администратора и доступность виртуального адаптера.");
  } catch (...) { state["error"] = tr("Не удалось прочитать настройки EasyTier"); }
#endif
  if (state != m_State) { m_State = state; emit changed(); }
}
void BeamEasyTier::importInvitation(QString invitation) {
#ifdef Q_OS_WIN
  try {
    if (m_Busy || et::active(directory()) || et::node_check_busy(directory())) throw std::runtime_error("Disconnect before import");
    const QString prefix = "beam-easytier:v1:";
    invitation = invitation.trimmed();
    if (!invitation.startsWith(prefix) || invitation.size() > 4096) throw std::runtime_error("Invalid invitation");
    const auto decoded = QByteArray::fromBase64Encoding(invitation.mid(prefix.size()).toLatin1(), QByteArray::Base64UrlEncoding | QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded) throw std::runtime_error("Invalid encoding");
    const auto json = QJsonDocument::fromJson(decoded.decoded).object();
    if (json.size() != 7 || json.value("version").toDouble() != 1 || !json.value("direct_only").isBool()) throw std::runtime_error("Unsupported invitation");
    et::Profile p;
    p.network = json.value("network").toString().toStdString(); p.secret = json.value("secret").toString().toStdString();
    p.subnet = json.value("subnet").toString().toStdString(); p.peers = json.value("peers").toString().toStdString();
    p.port = json.value("port").toInt(0); p.direct_only = json.value("direct_only").toBool();
    p.server = false; p.listen = 0; p.rpc = 18888;
    if (json.value("port").toDouble() != p.port || et::peers(p.peers).empty()) throw std::runtime_error("Invalid invitation endpoint");
    et::validate(p); et::private_directory(directory()); et::write(directory() / "profile", et::serialize(p));
    std::error_code ignored; et::fs::remove(directory() / "status.json", ignored);
    m_Error.clear();
  } catch (...) { m_Error = tr("Приглашение недействительно либо EasyTier ещё подключён. Отключите сеть и скопируйте приглашение заново."); }
#else
  Q_UNUSED(invitation);
#endif
  refresh();
}
void BeamEasyTier::start() {
#ifdef Q_OS_WIN
  if (m_Busy || et::node_check_busy(directory())) return;
  m_Busy = true; m_Error.clear(); refresh();
  QPointer<BeamEasyTier> self(this);
  const auto path = directory();
  QThreadPool::globalInstance()->start([self, path] {
    QString error;
    try { et::parse(et::read(path / "profile", 4096)); et::launch(et::executable_directory() / "easytier", path, true); }
    catch (...) { error = tr("Не удалось запустить EasyTier. Проверьте установку модуля и подтвердите запрос Windows."); }
    if (self) QMetaObject::invokeMethod(self, [self, error] { if (self) { self->m_Busy = false; self->m_Error = error; self->refresh(); } }, Qt::QueuedConnection);
  });
#endif
}
void BeamEasyTier::checkNodes() {
#ifdef Q_OS_WIN
  if (m_Busy) return;
  try {
    const auto profile = et::parse(et::read(directory() / "profile", 4096));
    // Check exactly the server's invitation; never replace the common pool.
    et::launch_node_check(et::executable_directory() / "easytier", directory(), profile.peers);
    m_Error.clear();
  } catch (...) { m_Error = tr("Отключите сеть и установите обновлённый модуль Beam EasyTier для проверки узлов."); }
#endif
  refresh();
}
void BeamEasyTier::stop() {
#ifdef Q_OS_WIN
  try { et::stop(directory()); et::stop(et::node_check_directory(directory())); m_Error.clear(); } catch (...) { m_Error = tr("Не удалось отключить EasyTier"); }
#endif
  refresh();
}
