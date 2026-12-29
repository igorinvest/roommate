#include "tray_icon.hpp"

#include <QIcon>

#include "vpn_service.hpp"

TrayIcon::TrayIcon(VpnService& vpn, QObject* parent) : QObject(parent), vpn_(vpn) {
  status_ = menu_.addAction(QString());
  status_->setEnabled(false);
  toggle_ = menu_.addAction(QString());
  connect(toggle_, &QAction::triggered, &vpn_, &VpnService::toggle);
  menu_.addSeparator();
  connect(menu_.addAction(tr("Open Roommate")), &QAction::triggered, this, &TrayIcon::openRequested);
  connect(menu_.addAction(tr("Quit Roommate")), &QAction::triggered, this, &TrayIcon::quitRequested);
  icon_.setContextMenu(&menu_);
  connect(&icon_, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
    if (reason == QSystemTrayIcon::Trigger) {
      emit openRequested();
    }
  });
  connect(&vpn_, &VpnService::stateChanged, this, &TrayIcon::update);
  update();
  icon_.show();
}

void TrayIcon::update() {
  const auto phase = vpn_.phase();
  const auto words = VpnService::phaseWords(phase);
  status_->setText(words);
  toggle_->setText(vpn_.isOn() ? tr("Disconnect") : tr("Connect"));
  toggle_->setVisible(vpn_.isOn() || phase == "disconnected");
  icon_.setIcon(QIcon(phase == "connected" ? ":/qt/qml/Roommate/icons/connected.svg"
                                           : ":/qt/qml/Roommate/icons/disconnected.svg"));
  icon_.setToolTip("Roommate: " + words);
}
