#pragma once

#include <QLocalServer>
#include <QObject>
#include <QString>

// Keeps one app per user. A second start, such as from an import link in a browser, hands its link to the first one
// and ends.
class SingleInstance : public QObject {
  Q_OBJECT

public:
  explicit SingleInstance(QObject* parent = nullptr);

  // False when another one runs; it has the link then.
  bool start(const QString& link);

signals:
  // Another start: show the window, and the link if there is one.
  void started(const QString& link);

private:
  void take();

  QString name_;
  QLocalServer server_;
};
