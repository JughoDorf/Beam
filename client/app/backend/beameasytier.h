#pragma once
#include <QObject>
#include <QTimer>
#include <QVariantMap>
class BeamEasyTier : public QObject {
  Q_OBJECT
  Q_PROPERTY(QVariantMap state READ state NOTIFY changed)
  // Status files are polled only while the EasyTier window shows them.
  Q_PROPERTY(bool active READ active WRITE setActive NOTIFY activeChanged)
public:
  explicit BeamEasyTier(QObject *parent = nullptr);
  ~BeamEasyTier();
  QVariantMap state() const { return m_State; }
  bool active() const { return m_Timer.isActive(); }
  void setActive(bool active);
  Q_INVOKABLE void importInvitation(QString invitation);
  Q_INVOKABLE void start();
  Q_INVOKABLE void stop();
  Q_INVOKABLE void checkNodes();
  Q_INVOKABLE void refresh();
  /// Whether the text is a Beam ID ("482 913 557", optionally ":port") rather than an address.
  Q_INVOKABLE bool isBeamId(const QString &text) const;
  /// Same canonical ID as the status, including an optional non-default port.
  Q_INVOKABLE QString canonicalId(const QString &text) const;
  /// Joins the EasyTier network of a Beam ID: common nodes, Windows confirmation, then
  /// state.server_connected once the host is reachable at state.address.
  Q_INVOKABLE void connectId(const QString &text);
  /// The Beam ID remembered for a host address, or an empty string.
  Q_INVOKABLE QString idForAddress(const QString &address) const;
  /// Resolves a remembered ID locally for list filtering; does not start a network.
  Q_INVOKABLE QString addressForId(const QString &text) const;
signals:
  void changed();
  void activeChanged();
private:
  QVariantMap m_State;
  QTimer m_Timer;
  bool m_Busy = false;
  QString m_Error;
};
