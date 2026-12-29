# What the app needs beside it on Windows, which has no Qt of its own: Qt's libraries, plugins and QML modules, the
# compiler's libraries, and Wintun. A list, because Qt's own tool for this runs only on Windows.
get_filename_component(_qt ${Qt6_DIR}/../../.. ABSOLUTE)

foreach(lib IN ITEMS Core Gui Network OpenGL Qml QmlMeta QmlModels QmlWorkerScript QmlCore Quick QuickControls2
                     QuickControls2Basic QuickControls2BasicStyleImpl QuickControls2Impl QuickDialogs2
                     QuickDialogs2QuickImpl QuickDialogs2Utils QuickLayouts QuickShapes QuickTemplates2 Svg Widgets
                     LabsFolderListModel)
  install(FILES ${_qt}/bin/Qt6${lib}.dll DESTINATION . COMPONENT app)
endforeach()
install(FILES ${_qt}/plugins/platforms/qwindows.dll DESTINATION plugins/platforms COMPONENT app)
install(FILES ${_qt}/plugins/imageformats/qsvg.dll ${_qt}/plugins/imageformats/qico.dll
        DESTINATION plugins/imageformats COMPONENT app)
install(FILES ${_qt}/plugins/iconengines/qsvgicon.dll DESTINATION plugins/iconengines COMPONENT app)
install(FILES ${_qt}/plugins/styles/qmodernwindowsstyle.dll DESTINATION plugins/styles COMPONENT app)
foreach(module IN ITEMS QtQml QtCore QtQuick/Controls/Basic QtQuick/Controls/impl QtQuick/Dialogs QtQuick/Layouts
                        QtQuick/Templates QtQuick/Window Qt/labs/folderlistmodel)
  get_filename_component(parent ${module} DIRECTORY)
  install(DIRECTORY ${_qt}/qml/${module} DESTINATION qml/${parent} COMPONENT app
          PATTERN "*.qmltypes" EXCLUDE PATTERN "*.debug" EXCLUDE PATTERN "designer" EXCLUDE PATTERN "XmlListModel" EXCLUDE)
endforeach()
# Only what lies in the folders themselves.
foreach(module IN ITEMS QtQuick QtQuick/Controls)
  file(GLOB files ${_qt}/qml/${module}/qmldir ${_qt}/qml/${module}/*.dll)
  install(FILES ${files} DESTINATION qml/${module} COMPONENT app)
endforeach()
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/qt.conf "[Paths]\nPrefix = .\nPlugins = plugins\nQmlImports = qml\n")
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/qt.conf DESTINATION . COMPONENT app)

# The compiler's libraries, which Qt uses as well.
foreach(lib IN ITEMS libc++.dll libunwind.dll)
  execute_process(COMMAND ${CMAKE_CXX_COMPILER} -print-file-name=${lib} OUTPUT_VARIABLE found OUTPUT_STRIP_TRAILING_WHITESPACE)
  if(NOT IS_ABSOLUTE "${found}" OR NOT EXISTS "${found}")
    get_filename_component(bin ${CMAKE_CXX_COMPILER} DIRECTORY)
    find_file(found_${lib} ${lib} PATHS ${bin} ${bin}/../${CMAKE_SYSTEM_PROCESSOR}-w64-mingw32/bin
              ${bin}/../x86_64-w64-mingw32/bin NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    set(found ${found_${lib}})
  endif()
  install(FILES ${found} DESTINATION . COMPONENT app)
endforeach()

# Wintun makes the VPN's network interface. Its signed library has a licence of its own and may only be passed on
# unchanged, so it is not in this repository.
set(ROOMMATE_WINTUN "" CACHE FILEPATH "wintun-0.14.1.zip, if it is not to be downloaded")
set(_wintun_sha256 07c256185d6ee3652e09fa55c0b673e2624b565e02c4b9091c79ca7d2f24ef51)
set(_wintun ${CMAKE_BINARY_DIR}/third_party/wintun)
if(NOT EXISTS ${_wintun}/wintun/LICENSE.txt)
  set(_zip ${ROOMMATE_WINTUN})
  if(NOT _zip)
    set(_zip ${CMAKE_BINARY_DIR}/third_party/wintun.zip)
    file(DOWNLOAD https://www.wintun.net/builds/wintun-0.14.1.zip ${_zip} EXPECTED_HASH SHA256=${_wintun_sha256})
  endif()
  file(SHA256 ${_zip} _sha256)
  if(NOT _sha256 STREQUAL _wintun_sha256)
    message(FATAL_ERROR "${_zip} is not wintun-0.14.1.zip")
  endif()
  file(ARCHIVE_EXTRACT INPUT ${_zip} DESTINATION ${_wintun})
endif()
if(CMAKE_SYSTEM_PROCESSOR STREQUAL "ARM64")
  set(_wintun_arch arm64)
else()
  set(_wintun_arch amd64)
endif()
install(FILES ${_wintun}/wintun/bin/${_wintun_arch}/wintun.dll DESTINATION . COMPONENT app)

# The licences of what is passed on.
install(FILES ${PROJECT_SOURCE_DIR}/LICENSE DESTINATION licences RENAME Roommate.txt COMPONENT app)
install(FILES ${_wintun}/wintun/LICENSE.txt DESTINATION licences RENAME Wintun.txt COMPONENT app)
install(DIRECTORY ${CMAKE_CURRENT_LIST_DIR}/licences/ DESTINATION licences COMPONENT app)

install(TARGETS roommate-app RUNTIME DESTINATION . COMPONENT app)
