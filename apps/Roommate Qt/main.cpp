#include <QApplication>
#include <QCommandLineParser>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>

#include "service_socket.hpp"
#include "single_instance.hpp"
#include "tray_icon.hpp"
#include "vpn_service.hpp"

namespace {

bool isImportLink(const QString& text) { return text.startsWith("roommate://"); }

void showWindow(QQuickWindow& window) {
  window.show();
  window.raise();
  window.requestActivate();
}

}

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  QApplication::setApplicationName("roommate-app");
  QApplication::setApplicationDisplayName("Roommate");
  QApplication::setDesktopFileName("roommate-app");
  QApplication::setWindowIcon(QIcon(":/qt/qml/Roommate/icons/roommate-app.svg"));
  // Closing the window keeps the icon in the panel, if there is one.
  QApplication::setQuitOnLastWindowClosed(false);
  QQuickStyle::setStyle("Basic");

  QCommandLineParser arguments;
  arguments.addHelpOption();
  arguments.addPositionalArgument("link", "An import link (roommate://import/…).", "[link]");
  const QCommandLineOption socketOption("socket", "Where the service listens.", "name", defaultServiceSocket());
  arguments.addOption(socketOption);
  arguments.process(app);
  const auto given = arguments.positionalArguments().value(0);
  const auto link = isImportLink(given) ? given : QString();

  SingleInstance instance;
  if (!instance.start(link)) {
    return 0;
  }

  VpnService vpn(arguments.value(socketOption));
  vpn.setOfferedLink(link);
  TrayIcon tray(vpn);

  QQmlApplicationEngine engine;
  engine.setInitialProperties({{"vpn", QVariant::fromValue(&vpn)}});
  QObject::connect(
      &engine, &QQmlApplicationEngine::objectCreationFailed, &app, [] { QCoreApplication::exit(1); },
      Qt::QueuedConnection);
  engine.loadFromModule("Roommate", "Main");
  auto* window = engine.rootObjects().isEmpty() ? nullptr : qobject_cast<QQuickWindow*>(engine.rootObjects().first());
  if (window == nullptr) {
    return 1;
  }

  QObject::connect(&instance, &SingleInstance::started, window, [&vpn, window](const QString& opened) {
    if (isImportLink(opened)) {
      vpn.setOfferedLink(opened);
    }
    showWindow(*window);
  });
  QObject::connect(&tray, &TrayIcon::openRequested, window, [window] { showWindow(*window); });
  QObject::connect(&tray, &TrayIcon::quitRequested, &app, &QCoreApplication::quit);
  QObject::connect(window, &QQuickWindow::visibleChanged, &app, [&tray](bool visible) {
    if (!visible && !tray.visible()) {
      QCoreApplication::quit();
    }
  });
  return QApplication::exec();
}
