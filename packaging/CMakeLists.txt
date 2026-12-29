if(ROOMMATE_WINDOWS AND TARGET roommate-app)
  include(app/windows.cmake)
endif()
if(NOT ROOMMATE_LINUX)
  return()
endif()

set(_pkg ${CMAKE_CURRENT_SOURCE_DIR})
set(CPACK_DEB_COMPONENT_INSTALL ON)
set(CPACK_COMPONENTS_ALL)

if(ROOMMATE_BUILD_SERVER)
  install(PROGRAMS ${_pkg}/lib/net-setup ${_pkg}/lib/net-teardown DESTINATION lib/roommated COMPONENT server)
  install(FILES ${_pkg}/systemd/roommated.service ${_pkg}/systemd/roommated-catalog.service
                ${_pkg}/systemd/roommated-catalog.timer ${_pkg}/systemd/roommated-certificate.service
                ${_pkg}/systemd/roommated-certificate.timer DESTINATION lib/systemd/system COMPONENT server)
  install(FILES ${_pkg}/lib/90-roommated.conf DESTINATION lib/sysctl.d COMPONENT server)
  install(FILES ${_pkg}/lib/modules-roommated.conf DESTINATION lib/modules-load.d RENAME roommated.conf COMPONENT server)
  install(FILES ${_pkg}/lib/sysusers-roommated.conf DESTINATION lib/sysusers.d RENAME roommated.conf COMPONENT server)
  list(APPEND CPACK_COMPONENTS_ALL server)
endif()
if(TARGET roommate)
  list(APPEND CPACK_COMPONENTS_ALL client)
endif()
if(TARGET roommate-app)
  set(_app ${_pkg}/app)
  install(FILES ${_app}/roommate-app.service DESTINATION lib/systemd/system COMPONENT app)
  install(FILES ${_app}/org.roommate.vpn.policy DESTINATION share/polkit-1/actions COMPONENT app)
  install(FILES ${_app}/roommate-app.desktop DESTINATION share/applications COMPONENT app)
  install(FILES "${PROJECT_SOURCE_DIR}/apps/Roommate Qt/icons/roommate-app.svg"
          DESTINATION share/icons/hicolor/scalable/apps COMPONENT app)
  list(APPEND CPACK_COMPONENTS_ALL app)
endif()

set(CPACK_GENERATOR DEB)
set(CPACK_PACKAGE_NAME roommate)
# Debian packages must have a version. Roommate does not track one: it is always 1.
set(CPACK_PACKAGE_VERSION 1)
set(CPACK_PACKAGE_VENDOR "Roommate VPN")
set(CPACK_PACKAGING_INSTALL_PREFIX /usr)
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "Roommate VPN <roommate@invalid>")
set(CPACK_DEBIAN_PACKAGE_SECTION net)
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
if(CMAKE_CROSSCOMPILING AND CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
  set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE amd64)
elseif(CMAKE_CROSSCOMPILING AND CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64")
  set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE arm64)
endif()
set(_deb_arch ${CPACK_DEBIAN_PACKAGE_ARCHITECTURE})
if(NOT _deb_arch)
  execute_process(COMMAND dpkg --print-architecture OUTPUT_VARIABLE _deb_arch OUTPUT_STRIP_TRAILING_WHITESPACE)
endif()
set(CPACK_DEBIAN_SERVER_FILE_NAME roommate-server_${_deb_arch}.deb)
set(CPACK_DEBIAN_CLIENT_FILE_NAME roommate-client_${_deb_arch}.deb)
set(CPACK_DEBIAN_APP_FILE_NAME roommate-app_${_deb_arch}.deb)
set(CPACK_STRIP_FILES ON)
set(CPACK_DEBIAN_PACKAGE_CONTROL_STRICT_PERMISSION ON)

set(CPACK_DEBIAN_SERVER_PACKAGE_NAME roommate-server)
set(CPACK_DEBIAN_SERVER_PACKAGE_DEPENDS "nftables, systemd, iproute2, kmod, procps")
set(CPACK_DEBIAN_SERVER_PACKAGE_CONTROL_EXTRA
  ${_pkg}/debian/postinst ${_pkg}/debian/prerm ${_pkg}/debian/postrm)
set(CPACK_COMPONENT_SERVER_DESCRIPTION "Roommate VPN server\nSelf-hosted VPN server that looks like ordinary HTTPS to a real website.")

set(CPACK_DEBIAN_CLIENT_PACKAGE_NAME roommate-client)
set(CPACK_COMPONENT_CLIENT_DESCRIPTION "Roommate VPN client\nCommand-line client for a Roommate VPN server.")

set(CPACK_DEBIAN_APP_PACKAGE_NAME roommate-app)
# The Qt modules that are loaded while the app runs, which the search for libraries does not find.
string(JOIN ", " CPACK_DEBIAN_APP_PACKAGE_DEPENDS
  systemd polkitd qt6-svg-plugins qml6-module-qtquick qml6-module-qtquick-controls qml6-module-qtquick-dialogs
  qml6-module-qtquick-layouts qml6-module-qtquick-templates qml6-module-qtquick-window qml6-module-qtqml-workerscript
  qml6-module-qtcore)
set(CPACK_DEBIAN_APP_PACKAGE_RECOMMENDS "qt6-wayland")
set(CPACK_DEBIAN_APP_PACKAGE_CONTROL_EXTRA ${_pkg}/app/postinst ${_pkg}/app/prerm ${_pkg}/app/postrm)
set(CPACK_COMPONENT_APP_DESCRIPTION "Roommate VPN app\nConnects this computer to a Roommate VPN server.")

include(CPack)
