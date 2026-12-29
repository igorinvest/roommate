# The installer for Windows, made with NSIS (https://nsis.sourceforge.io). It is not signed.
set(CPACK_GENERATOR NSIS64)
set(CPACK_COMPONENTS_ALL app)
set(CPACK_MONOLITHIC_INSTALL ON)
set(CPACK_PACKAGE_NAME Roommate)
set(CPACK_PACKAGE_VENDOR "Roommate VPN")
# Roommate does not track a version. It is always 1.
set(CPACK_PACKAGE_VERSION 1)
set(CPACK_PACKAGE_FILE_NAME roommate-app-${CMAKE_SYSTEM_PROCESSOR})
set(CPACK_PACKAGE_INSTALL_DIRECTORY Roommate)
set(CPACK_PACKAGE_INSTALL_REGISTRY_KEY Roommate)
set(CPACK_PACKAGE_EXECUTABLES Roommate Roommate)
set(CPACK_RESOURCE_FILE_LICENSE ${PROJECT_SOURCE_DIR}/LICENSE)
set(CPACK_STRIP_FILES ON)
set(CPACK_NSIS_DISPLAY_NAME Roommate)
set(CPACK_NSIS_PACKAGE_NAME Roommate)
set(CPACK_NSIS_INSTALLED_ICON_NAME Roommate.exe)
set(CPACK_NSIS_MUI_ICON "${PROJECT_SOURCE_DIR}/apps/Roommate Qt/windows/roommate-app.ico")
set(CPACK_NSIS_MUI_UNIICON ${CPACK_NSIS_MUI_ICON})
set(CPACK_NSIS_MANIFEST_DPI_AWARE ON)

# An older version may be running: its files cannot be replaced then.
set(CPACK_NSIS_EXTRA_PREINSTALL_COMMANDS [[
  nsExec::Exec 'taskkill /F /IM Roommate.exe'
  Pop $0
  IfFileExists '$INSTDIR\\roommate-service.exe' 0 +3
  nsExec::Exec '\"$INSTDIR\\roommate-service.exe\" stop'
  Pop $0
]])
# The app opens import links.
set(CPACK_NSIS_EXTRA_INSTALL_COMMANDS [[
  nsExec::ExecToLog '\"$INSTDIR\\roommate-service.exe\" install'
  Pop $0
  StrCmp $0 0 +2
  MessageBox MB_OK|MB_ICONEXCLAMATION 'The Roommate service could not be started. Roommate has to be in the Program Files folder.' /SD IDOK
  WriteRegStr HKLM 'Software\\Classes\\roommate' '' 'URL:Roommate'
  WriteRegStr HKLM 'Software\\Classes\\roommate' 'URL Protocol' ''
  WriteRegStr HKLM 'Software\\Classes\\roommate\\shell\\open\\command' '' '\"$INSTDIR\\Roommate.exe\" -- \"%1\"'
]])
set(CPACK_NSIS_EXTRA_UNINSTALL_COMMANDS [[
  nsExec::Exec 'taskkill /F /IM Roommate.exe'
  Pop $0
  nsExec::ExecToLog '\"$INSTDIR\\roommate-service.exe\" uninstall'
  Pop $0
  DeleteRegKey HKLM 'Software\\Classes\\roommate'
]])
include(CPack)
