#ifdef _WIN32
// WinHTTP and Winsock must precede windows.h, which Qt headers may pull in.
#include "../../../common/easytier/nodes_windows.h"
#include "../../../common/easytier/module_location.h"
#endif
#include "beameasytier.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QSettings>
#include <QStandardPaths>
#include <QThreadPool>
#include <QPointer>
#include <QHostAddress>
#ifdef _WIN32
namespace et = beam::easytier;
static et::fs::path directory() {
  // Native Windows QSettings uses a registry key, not a filesystem path.
  const QSettings settings;
  const QString location = settings.format() == QSettings::IniFormat ?
      QFileInfo(settings.fileName()).absolutePath() : QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
  return et::fs::path(location.toStdWString()) / "beam-easytier";
}
// The client's own module, else the one the Beam server installed next to it
// (Program Files\Beam\Client and Program Files\Beam\Server). Empty when neither exists.
static et::fs::path module() {
  const auto path = et::resolve_module(et::executable_directory(), true);
  return et::fs::is_regular_file(path / "beam-easytier-host.exe") ? path : et::fs::path {};
}
// Helpers before 0.1.3 cannot read an ID profile and would fail to start.
static bool idSupported(const et::fs::path &folder) {
  return et::module_supports_id(folder);
}
#endif
static const char *const kIdGroup = "beamIds";
BeamEasyTier::BeamEasyTier(QObject *parent): QObject(parent) {
  connect(&m_Timer, &QTimer::timeout, this, &BeamEasyTier::refresh);
  m_Timer.setInterval(2000); refresh();
}
void BeamEasyTier::setActive(bool active) {
  if (active == m_Timer.isActive()) return;
  // Nobody sees the status otherwise: no registry/file reads on other pages or during a stream.
  if (active) { m_Timer.start(); refresh(); } else m_Timer.stop();
  emit activeChanged();
}
BeamEasyTier::~BeamEasyTier() {
#ifdef _WIN32
  try { et::stop(directory()); et::stop(et::node_check_directory(directory())); } catch (...) {}
#endif
}
void BeamEasyTier::refresh() {
  QVariantMap state {{"supported", false}, {"running", false}, {"installed", false}, {"configured", false}, {"busy", m_Busy}, {"error", m_Error}};
#ifdef _WIN32
  try {
    state["supported"] = true;
    state["installed"] = !module().empty();
    state["running"] = et::active(directory());
    if (active() && state["running"].toBool()) et::request_status(directory());
    state["configured"] = et::fs::is_regular_file(directory() / "profile");
    state["node_check"] = QJsonDocument::fromJson(QByteArray::fromStdString(et::node_check_result(directory()))).object().toVariantMap();
    if (state["configured"].toBool()) {
      const auto profile = et::parse(et::read(directory() / "profile", 4096));
      state["address"] = QString::fromStdString(et::address(profile));
      if (!profile.id.empty()) state["id"] = QString::fromStdString(et::format_id(profile.id, profile.port));
    }
    const auto json = QJsonDocument::fromJson(QByteArray::fromStdString(et::read(directory() / "status.json"))).object();
    if (state["running"].toBool()) {
      try {
        if (active() && et::recent_write(directory() / "network-info.json", std::chrono::seconds(60))) {
          const auto node = QJsonDocument::fromJson(QByteArray::fromStdString(et::read(directory() / "network-info.json", 65536))).object();
          QStringList addresses;
          for (const auto &value : node.value("stun_info").toObject().value("public_ip").toArray()) {
            QHostAddress ip(value.toString());
            if (!ip.isNull() && ip.isGlobal() && !addresses.contains(ip.toString()) && addresses.size() < 8)
              addresses.append(ip.toString());
          }
          state["external_ips"] = addresses;
        }
      } catch (...) { /* Optional IP diagnostics must not hide a working route. */ }
      state["ready"] = json.value("ready").toBool() &&
        (!active() || et::recent_write(directory() / "status.json", std::chrono::seconds(10)));
      state["peer_routes"] = json.value("peers").toVariant();
      const auto target = state.value("address").toString().section(':', 0, 0);
      state["route"] = tr("Ожидаем сервер");
      state["server_connected"] = false;
      state["direct"] = false;
      for (const auto &peer : json.value("peers").toArray()) {
        if (!state["ready"].toBool()) break;
        const auto row = peer.toObject();
        if (row.value("ipv4").toString() != target) continue;
        const auto cost = row.value("cost").toString();
        bool hopCount = false;
        const auto hops = cost.toInt(&hopCount);
        if (cost != "Local" && cost != "p2p" && (!hopCount || hops < 2)) continue;
        state["server_connected"] = cost != "Local";
        state["direct"] = cost == "p2p";
        state["route"] = cost == "p2p" ? tr("Прямое P2P") : cost == "Local" ? tr("На этом компьютере") : tr("Через ретранслятор");
        state["ping"] = row.value("lat_ms").toString();
        state["transport"] = row.value("tunnel_proto").toString();
        if (cost == "p2p") {
          const auto protocol = state["transport"].toString();
          if (protocol.contains("udp", Qt::CaseInsensitive) && protocol.contains("tcp", Qt::CaseInsensitive)) state["route"] = tr("Прямое P2P · UDP/TCP");
          else if (protocol.contains("udp", Qt::CaseInsensitive)) state["route"] = tr("Прямое P2P · UDP");
          else if (protocol.contains("tcp", Qt::CaseInsensitive)) state["route"] = tr("Прямое P2P · TCP");
        }
        // This is EasyTier's tunnel probe loss, not lost video frames.
        state["probe_loss"] = row.value("loss_rate").toString();
        state["tcp_only"] = cost == "p2p" &&
            state["transport"].toString().contains("tcp", Qt::CaseInsensitive) &&
            !state["transport"].toString().contains("udp", Qt::CaseInsensitive);
      }
    } else if (m_Error.isEmpty() && json.contains("error")) state["error"] = tr("Beam Connect остановился. Проверьте права администратора и доступность виртуального адаптера.");
  } catch (...) { state["error"] = tr("Не удалось прочитать настройки Beam Connect"); }
#endif
  if (state != m_State) { m_State = state; emit changed(); }
}
void BeamEasyTier::importInvitation(QString invitation) {
#ifdef _WIN32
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
  } catch (...) { m_Error = tr("Приглашение недействительно либо Beam Connect ещё подключён. Отключите сеть и скопируйте приглашение заново."); }
#else
  Q_UNUSED(invitation);
#endif
  refresh();
}
void BeamEasyTier::start() {
#ifdef _WIN32
  if (m_Busy || et::node_check_busy(directory())) return;
  m_Busy = true; m_Error.clear(); refresh();
  QPointer<BeamEasyTier> self(this);
  const auto path = directory();
  const auto folder = module();
  QThreadPool::globalInstance()->start([self, path, folder] {
    QString error;
    try { et::parse(et::read(path / "profile", 4096)); et::launch(folder, path, true); }
    catch (...) { error = tr("Не удалось запустить Beam Connect. Проверьте установку модуля и подтвердите запрос Windows."); }
    if (self) QMetaObject::invokeMethod(self, [self, error] { if (self) { self->m_Busy = false; self->m_Error = error; self->refresh(); } }, Qt::QueuedConnection);
  });
#endif
}
bool BeamEasyTier::isBeamId(const QString &text) const {
#ifdef _WIN32
  std::string digits; int port = 0;
  return text.size() < 64 && beam::easytier::parse_id(text.toStdString(), digits, port);
#else
  Q_UNUSED(text); return false;
#endif
}
QString BeamEasyTier::canonicalId(const QString &text) const {
#ifdef _WIN32
  std::string digits; int port = 0;
  if (text.size() < 64 && et::parse_id(text.toStdString(), digits, port))
    return QString::fromStdString(et::format_id(digits, port));
#else
  Q_UNUSED(text);
#endif
  return {};
}
QString BeamEasyTier::idForAddress(const QString &address) const {
  if (address.isEmpty()) return {};
  QSettings settings;
  settings.beginGroup(kIdGroup);
  return settings.value(address).toString();
}
QString BeamEasyTier::addressForId(const QString &text) const {
  const auto id = canonicalId(text);
  if (id.isEmpty()) return {};
  QSettings settings; settings.beginGroup(kIdGroup);
  for (const auto &address : settings.childKeys())
    if (canonicalId(settings.value(address).toString()) == id) return address;
  return {};
}
void BeamEasyTier::connectId(const QString &text) {
#ifdef _WIN32
  std::string digits; int port = 0;
  if (m_Busy || text.size() >= 64 || !et::parse_id(text.toStdString(), digits, port)) return;
  const auto folder = module();
  if (folder.empty() || !idSupported(folder)) {
    m_Error = folder.empty() ? tr("Для подключения по ID нужен модуль Beam Connect: установите клиент Beam с компонентом «Подключение по ID».")
                             : tr("Для подключения по ID обновите модуль Beam Connect до версии 0.1.3 или новее.");
    refresh(); return;
  }
  et::Profile p; p.id = digits; p.port = port; p.server = false; p.listen = 0; p.rpc = 18888;
  try { et::derive_identity(p); } catch (...) { return; }
  m_Busy = true; m_Error.clear(); refresh();
  QPointer<BeamEasyTier> self(this);
  const auto path = directory();
  const auto host = QString::fromStdString(et::address(p)).section(':', 0, 0);
  const auto id = QString::fromStdString(et::format_id(digits, port));
  QThreadPool::globalInstance()->start([self, path, folder, p, host, id]() mutable {
    QString error;
    try {
      // The host keeps every reachable node of the same candidate list: the site catalog
      // first, then the built-in nodes. Unreachable ones are retried by EasyTier itself.
      try { p.peers = et::node_candidates(et::download_node_catalog(path / "node-catalog.txt")); } catch (...) { p.peers = et::fallback_nodes(); }
      bool same = false;
      if (et::active(path)) {
        try { same = et::same_client_connection(et::parse(et::read(path / "profile", 4096)), p); } catch (...) {}
        if (!same) {
          // Another network of this client: one EasyTier network at a time.
          et::stop(path);
          for (int i = 0; i < 80 && et::active(path); ++i) Sleep(100);
          if (et::active(path)) throw std::runtime_error("EasyTier is still running");
        }
      }
      if (!same) {
        et::private_directory(path); et::write(path / "profile", et::serialize(p));
        std::error_code ignored; et::fs::remove(path / "status.json", ignored);
        et::launch(folder, path, true);
      }
    } catch (...) { error = tr("Не удалось подключить сеть по ID. Подтвердите запрос Windows и повторите."); }
    if (self) QMetaObject::invokeMethod(self, [self, error, host, id] {
      if (!self) return;
      if (error.isEmpty()) {
        // Remember the ID so an offline card can reconnect without typing it again.
        QSettings settings; settings.beginGroup(kIdGroup); settings.setValue(host, id);
      }
      self->m_Busy = false; self->m_Error = error; self->refresh();
    }, Qt::QueuedConnection);
  });
#else
  Q_UNUSED(text);
#endif
}
void BeamEasyTier::checkNodes() {
#ifdef _WIN32
  if (m_Busy) return;
  try {
    const auto profile = et::parse(et::read(directory() / "profile", 4096));
    // Check exactly the server's invitation; never replace the common pool.
    et::launch_node_check(module(), directory(), profile.peers);
    m_Error.clear();
  } catch (...) { m_Error = tr("Отключите сеть и установите обновлённый модуль Beam Connect для проверки узлов."); }
#endif
  refresh();
}
void BeamEasyTier::stop() {
#ifdef _WIN32
  try { et::stop(directory()); et::stop(et::node_check_directory(directory())); m_Error.clear(); } catch (...) { m_Error = tr("Не удалось отключить EasyTier"); }
#endif
  refresh();
}
