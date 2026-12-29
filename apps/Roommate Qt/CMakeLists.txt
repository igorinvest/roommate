# The app for Linux and Windows: Qt Quick, without special rights. The tunnel is in the service (apps/roommate-service).
find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2 Svg Widgets)
qt_standard_project_setup(REQUIRES 6.8)

qt_add_executable(roommate-app
  main.cpp
  vpn_service.cpp vpn_service.hpp
  service_list.cpp service_list.hpp
  single_instance.cpp single_instance.hpp
  tray_icon.cpp tray_icon.hpp
  service_socket.hpp service_socket_$<IF:$<BOOL:${ROOMMATE_WINDOWS}>,windows,linux>.cpp
)
set_source_files_properties(qml/Theme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
qt_add_qml_module(roommate-app
  URI Roommate
  VERSION 1.0
  # Finds plugins to link into a static Qt; ours is the system's.
  NO_IMPORT_SCAN
  QML_FILES
    qml/Main.qml
    qml/Theme.qml
    qml/HomePage.qml
    qml/ImportPage.qml
    qml/SettingsPage.qml
    qml/ConnectionTab.qml
    qml/TrafficTab.qml
    qml/ServersTab.qml
    qml/ServerChoice.qml
    qml/DiagnosticsTab.qml
    qml/AskingNote.qml
    qml/AppButton.qml
    qml/Card.qml
    qml/ChoiceRow.qml
    qml/ConnectSwitch.qml
    qml/FootNote.qml
    qml/InputField.qml
    qml/ProblemText.qml
    qml/Spinner.qml
    qml/SwitchRow.qml
    qml/Toggle.qml
  RESOURCES
    icons/connected.svg
    icons/disconnected.svg
    icons/roommate-app.svg
)
target_link_libraries(roommate-app PRIVATE
  Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::Svg Qt6::Widgets roommate::options)
if(ROOMMATE_WINDOWS)
  target_sources(roommate-app PRIVATE windows/roommate-app.rc)
  target_include_directories(roommate-app PRIVATE ${PROJECT_SOURCE_DIR}/apps/roommate-service)  # for the name of its pipe
  set_target_properties(roommate-app PROPERTIES OUTPUT_NAME Roommate WIN32_EXECUTABLE ON)
  target_link_libraries(roommate-app PRIVATE shell32)
  include(windows/deploy.cmake)
else()
  install(TARGETS roommate-app RUNTIME DESTINATION bin COMPONENT app)
endif()
