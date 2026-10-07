#pragma once
#include <QObject>
#include <QTimer>
#include <QVariantMap>
class BeamEasyTier : public QObject {
  Q_OBJECT
  Q_PROPERTY(QVariantMap state READ state NOTIFY changed)
public:
  explicit BeamEasyTier(QObject *parent = nullptr);
  ~BeamEasyTier();
  QVariantMap state() const { return m_State; }
  Q_INVOKABLE void importInvitation(QString invitation);
  Q_INVOKABLE void start();
  Q_INVOKABLE void stop();
  Q_INVOKABLE void checkNodes();
  Q_INVOKABLE void refresh();
signals:
  void changed();
private:
  QVariantMap m_State;
  QTimer m_Timer;
  bool m_Busy = false;
  QString m_Error;
};
