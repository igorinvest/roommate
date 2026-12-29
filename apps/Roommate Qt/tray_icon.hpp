#pragma once

#include <QMenu>
#include <QObject>
#include <QSystemTrayIcon>

class VpnService;

// The icon in the panel, with the switch in its menu. Some desktops have no place for it (GNOME without an extension):
// the app must work without.
class TrayIcon : public QObject {
  Q_OBJECT

public:
  explicit TrayIcon(VpnService& vpn, QObject* parent = nullptr);

  bool visible() const { return QSystemTrayIcon::isSystemTrayAvailable() && icon_.isVisible(); }

signals:
  void openRequested();
  void quitRequested();

private:
  void update();

  VpnService& vpn_;
  QMenu menu_;
  QAction* status_;
  QAction* toggle_;
  QSystemTrayIcon icon_;
};
