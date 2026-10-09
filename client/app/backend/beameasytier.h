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
signals:
  void changed();
  void activeChanged();
private:
  QVariantMap m_State;
  QTimer m_Timer;
  bool m_Busy = false;
  QString m_Error;
};
