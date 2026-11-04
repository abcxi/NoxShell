cmake_minimum_required(VERSION 3.25)

if(CMAKE_HOST_APPLE AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "14.0" CACHE STRING "Minimum supported macOS version")
endif()

project(NoxShell VERSION 0.2.92 LANGUAGES CXX)

if(APPLE)
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 20)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
    set(NOXSHELL_MAC_SOURCES
        src/ui/MacTitleBarControls.h
        src/ui/MacTitleBarControls.mm
        src/ui/MacTerminalInput.h
        src/ui/MacTerminalInput.mm
        src/ui/TerminalInputSourceScope.h
    )
    set(NOXSHELL_APP_ICON "${CMAKE_CURRENT_SOURCE_DIR}/assets/NoxShell.icns")
    set_source_files_properties("${NOXSHELL_APP_ICON}" PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    set_source_files_properties(src/ui/MacTitleBarControls.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
endif()

if(WIN32)
    set(NOXSHELL_WINDOWS_SOURCES assets/NoxShell.rc)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTORCC ON)

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Network Sql Svg Widgets)
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(LIBSSH2 QUIET IMPORTED_TARGET libssh2)
endif()

if(TARGET PkgConfig::LIBSSH2)
    set(NOXSHELL_LIBSSH2_TARGET PkgConfig::LIBSSH2)
else()
    find_package(libssh2 CONFIG REQUIRED)
    set(NOXSHELL_LIBSSH2_TARGET libssh2::libssh2)
endif()

qt_standard_project_setup()

set(NOXSHELL_CORE_SOURCES
    src/core/LocalHost.cpp
    src/core/LocalHost.h
    src/core/SshSessionLocal.cpp
    src/core/TcpLatencyProbe.cpp
    src/core/TcpLatencyProbe.h
    src/core/LocalAgentProcess.cpp
    src/core/LocalAgentProcess.h
    src/core/AgentMcpStdio.cpp
    src/core/AgentMcpStdio.h
    src/core/AppSettings.cpp
    src/core/ProxyTunnel.cpp
    src/core/AppSettings.h
    src/core/ServerTools.cpp
    src/core/ServerTools.h
    src/core/AppLogger.cpp
    src/core/AppLogger.h
    src/core/CredentialStore.cpp
    src/core/CredentialStore.h
    src/core/DirectorySizeCommand.cpp
    src/core/DirectorySizeCommand.h
    src/core/FileTransferTask.h
    src/core/Libssh2Worker.cpp
    src/core/Libssh2Worker.h
    src/core/LinuxMetrics.cpp
    src/core/LinuxMetrics.h
    src/core/MetricHistory.cpp
    src/core/MetricHistory.h
    src/core/MetricsCollectionPolicy.h
    src/core/MonitoringData.h
    src/core/RemoteFileEntry.h
    src/core/SafeRemoval.h
    src/core/RemoteDirectoryFallback.cpp
    src/core/RemoteDirectoryFallback.h
    src/core/RdpLauncher.cpp
    src/core/RdpLauncher.h
    src/core/ServerProfile.h
    src/core/ServerRepository.cpp
    src/core/ServerRepository.h
    src/core/SavedCredential.h
    src/core/SavedCredentialManager.cpp
    src/core/SavedCredentialManager.h
    src/core/SshSession.cpp
    src/core/SshSession.h
)
if(APPLE)
    list(APPEND NOXSHELL_CORE_SOURCES src/core/LocalCredentialVault.cpp src/core/LocalCredentialVault.h)
endif()

qt_add_executable(NoxShell
    src/main.cpp
    resources.qrc
    ${NOXSHELL_APP_ICON}
    ${NOXSHELL_WINDOWS_SOURCES}
    ${NOXSHELL_CORE_SOURCES}
    src/ui/AppTheme.cpp
    src/ui/AppTheme.h
    src/ui/CommandHistoryPanel.cpp
    src/ui/CommandHistoryPanel.h
    src/ui/CredentialInput.cpp
    src/ui/CredentialInput.h
    src/ui/FilePanel.cpp
    src/ui/FilePanel.h
    src/ui/RemotePathEdit.cpp
    src/ui/RemotePathEdit.h
    src/ui/FilePermissionDialog.cpp
    src/ui/FilePermissionDialog.h
    src/ui/HostSidebar.cpp
    src/ui/HostSidebar.h
    src/ui/MainWindow.cpp
    src/ui/MainWindow.h
    src/ui/Application.cpp
    src/ui/Application.h
    ${NOXSHELL_MAC_SOURCES}
    src/ui/MetricCard.cpp
    src/ui/MetricCard.h
    src/ui/RemoteFileEditor.cpp
    src/ui/RemoteFileEditor.h
    src/ui/RdpDialog.cpp
    src/ui/RdpDialog.h
    src/ui/SearchMarkerScrollBar.cpp
    src/ui/SearchMarkerScrollBar.h
    src/ui/ServerDialog.cpp
    src/ui/ServerDialog.h
    src/ui/CredentialChoice.cpp
    src/ui/CredentialChoice.h
    src/ui/CredentialManagerPanel.cpp
    src/ui/CredentialManagerPanel.h
    src/ui/SystemDetailPanel.cpp
    src/ui/SystemDetailPanel.h
    src/ui/NetworkRateChart.cpp
    src/ui/NetworkRateChart.h
    src/ui/TerminalPanel.cpp
    src/ui/TerminalPanel.h
    src/ui/ServerToolsDialog.cpp
    src/ui/ServerToolsDialog.h
    src/ui/SoftwareInstallDialog.cpp
    src/ui/SoftwareInstallDialog.h
    src/ui/AgentPanel.cpp
    src/ui/AgentPanel.h
    src/ui/SettingsPage.cpp
    src/ui/SettingsPage.h
    src/ui/TerminalSettingsDialog.cpp
    src/ui/TerminalSettingsDialog.h
    src/ui/TerminalWorkspace.cpp
    src/ui/TerminalWorkspace.h
    src/ui/TerminalView.cpp
    src/ui/TerminalView.h
    src/ui/TransferQueuePanel.cpp
    src/ui/TransferQueuePanel.h
    src/ui/VtTerminalModel.cpp
    src/ui/VtTerminalModel.h
)

target_link_libraries(NoxShell PRIVATE Qt6::Core Qt6::Gui Qt6::Network Qt6::Sql Qt6::Svg Qt6::Widgets ${NOXSHELL_LIBSSH2_TARGET})
target_compile_definitions(NoxShell PRIVATE NOXSHELL_APP_VERSION="${PROJECT_VERSION}")
if(UNIX AND NOT APPLE)
    target_link_libraries(NoxShell PRIVATE util)
endif()
if(WIN32)
    target_link_libraries(NoxShell PRIVATE Advapi32 Ws2_32)
endif()
if(APPLE)
    target_link_libraries(NoxShell PRIVATE OpenSSL::Crypto "-framework Cocoa" "-framework Security" "-framework Carbon")
endif()

include(CTest)
option(NOXSHELL_BUILD_AUTH_INTEGRATION_TESTS "Build local SSH authentication regression tests" OFF)
if(BUILD_TESTING)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    if(APPLE)
        set(NOXSHELL_VAULT_SOURCES src/core/LocalCredentialVault.cpp src/core/CredentialStore.cpp src/core/CredentialStore.h)
        foreach(build A B)
            qt_add_executable(NoxShellVaultProbe${build} tests/LocalVaultProbe.cpp ${NOXSHELL_VAULT_SOURCES})
            target_compile_definitions(NoxShellVaultProbe${build} PRIVATE NOXSHELL_VAULT_BUILD="${build}")
            target_link_libraries(NoxShellVaultProbe${build} PRIVATE Qt6::Core OpenSSL::Crypto "-framework Security" "-framework CoreFoundation")
        endforeach()
        qt_add_executable(NoxShellLocalVaultTest tests/LocalVaultTest.cpp ${NOXSHELL_VAULT_SOURCES})
        target_link_libraries(NoxShellLocalVaultTest PRIVATE Qt6::Core Qt6::Test OpenSSL::Crypto "-framework Security" "-framework CoreFoundation")
        add_dependencies(NoxShellLocalVaultTest NoxShellVaultProbeA NoxShellVaultProbeB)
        add_test(NAME local_credential_vault COMMAND NoxShellLocalVaultTest -v1)
        set_tests_properties(local_credential_vault PROPERTIES TIMEOUT 60)
    endif()
    if(NOXSHELL_BUILD_AUTH_INTEGRATION_TESTS)
        qt_add_executable(NoxShellAuthIntegrationTest
            tests/AuthIntegrationTest.cpp
            src/core/AppSettings.cpp
    src/core/ProxyTunnel.cpp src/core/AppSettings.h
            src/core/Libssh2Worker.cpp src/core/Libssh2Worker.h
            src/core/DirectorySizeCommand.cpp src/core/DirectorySizeCommand.h
            src/core/RemoteDirectoryFallback.cpp src/core/RemoteDirectoryFallback.h
        )
        target_link_libraries(NoxShellAuthIntegrationTest PRIVATE Qt6::Core Qt6::Gui Qt6::Network Qt6::Test ${NOXSHELL_LIBSSH2_TARGET})
        if(WIN32)
            target_link_libraries(NoxShellAuthIntegrationTest PRIVATE Ws2_32)
        endif()
        add_test(NAME auth_integration COMMAND NoxShellAuthIntegrationTest -v1)
        set_tests_properties(auth_integration PROPERTIES TIMEOUT 120)
    endif()
    if(UNIX AND NOT APPLE)
        link_libraries(util)
    endif()
    qt_add_executable(NoxShellSmokeTest
        tests/SmokeTest.cpp
        resources.qrc
        ${NOXSHELL_CORE_SOURCES}
        src/ui/AppTheme.cpp
        src/ui/AppTheme.h
        src/ui/CommandHistoryPanel.cpp
        src/ui/CommandHistoryPanel.h
        src/ui/CredentialInput.cpp
        src/ui/CredentialInput.h
        src/ui/FilePanel.cpp
        src/ui/FilePanel.h
        src/ui/RemotePathEdit.cpp
        src/ui/RemotePathEdit.h
        src/ui/FilePermissionDialog.cpp
        src/ui/FilePermissionDialog.h
        src/ui/HostSidebar.cpp
        src/ui/HostSidebar.h
        src/ui/MainWindow.cpp
        src/ui/MainWindow.h
        src/ui/Application.cpp
        src/ui/Application.h
        ${NOXSHELL_MAC_SOURCES}
        src/ui/MetricCard.cpp
        src/ui/MetricCard.h
        src/ui/RemoteFileEditor.cpp
        src/ui/RemoteFileEditor.h
        src/ui/RdpDialog.cpp
        src/ui/RdpDialog.h
        src/ui/SearchMarkerScrollBar.cpp
        src/ui/SearchMarkerScrollBar.h
        src/ui/ServerDialog.cpp
        src/ui/ServerDialog.h
        src/ui/CredentialChoice.cpp
        src/ui/CredentialChoice.h
        src/ui/CredentialManagerPanel.cpp
        src/ui/CredentialManagerPanel.h
        src/ui/SystemDetailPanel.cpp
        src/ui/SystemDetailPanel.h
        src/ui/NetworkRateChart.cpp
        src/ui/NetworkRateChart.h
        src/ui/TerminalPanel.cpp
        src/ui/TerminalPanel.h
        src/ui/ServerToolsDialog.cpp
        src/ui/ServerToolsDialog.h
        src/ui/SoftwareInstallDialog.cpp
        src/ui/SoftwareInstallDialog.h
        src/ui/AgentPanel.cpp
    src/ui/AgentPanel.h
    src/ui/SettingsPage.cpp
    src/ui/SettingsPage.h
    src/ui/TerminalSettingsDialog.cpp
        src/ui/TerminalSettingsDialog.h
        src/ui/TerminalWorkspace.cpp
        src/ui/TerminalWorkspace.h
        src/ui/TerminalView.cpp
        src/ui/TerminalView.h
        src/ui/TransferQueuePanel.cpp
        src/ui/TransferQueuePanel.h
        src/ui/VtTerminalModel.cpp
        src/ui/VtTerminalModel.h
    )
    target_link_libraries(NoxShellSmokeTest PRIVATE Qt6::Core Qt6::Gui Qt6::Network Qt6::Sql Qt6::Widgets Qt6::Test ${NOXSHELL_LIBSSH2_TARGET})
    target_compile_definitions(NoxShellSmokeTest PRIVATE NOXSHELL_APP_VERSION="${PROJECT_VERSION}")
    if(WIN32)
        target_link_libraries(NoxShellSmokeTest PRIVATE Advapi32 Ws2_32)
        set_target_properties(NoxShellSmokeTest PROPERTIES WIN32_EXECUTABLE FALSE)
    endif()
    if(APPLE)
        target_sources(NoxShellSmokeTest PRIVATE tests/MacLifecycleProbe.mm)
        target_link_libraries(NoxShellSmokeTest PRIVATE OpenSSL::Crypto "-framework Cocoa" "-framework Security" "-framework Carbon")
    endif()
    add_test(NAME ui_smoke COMMAND NoxShellSmokeTest -v1)
    find_package(Python3 3.8 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND AND UNIX)
        add_test(NAME server_tools_helper COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/ServerToolsTest.py")
        add_test(NAME software_packages_helper COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/SoftwarePackagesTest.py")
        set_tests_properties(software_packages_helper PROPERTIES TIMEOUT 20)
        add_test(NAME agent_command_helper COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/AgentCommandTest.py")
        set_tests_properties(agent_command_helper PROPERTIES TIMEOUT 15)
    endif()
    set_tests_properties(ui_smoke PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

if(APPLE)
    set_target_properties(NoxShell PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_BUNDLE_NAME "玄壳"
        MACOSX_BUNDLE_ICON_FILE "NoxShell.icns"
        MACOSX_BUNDLE_GUI_IDENTIFIER "com.noxshell.ops"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
        MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
        MACOSX_BUNDLE_COPYRIGHT "Copyright © 2026 NoxShell"
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/cmake/NoxShellInfo.plist.in"
    )
endif()

install(TARGETS NoxShell
    BUNDLE DESTINATION .
    RUNTIME DESTINATION bin
)
install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
    "${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md"
    DESTINATION .
)

if(NOT APPLE)
    qt_generate_deploy_app_script(
        TARGET NoxShell
        OUTPUT_SCRIPT NOXSHELL_DEPLOY_SCRIPT
        NO_TRANSLATIONS
        NO_UNSUPPORTED_PLATFORM_ERROR
    )
    install(SCRIPT "${NOXSHELL_DEPLOY_SCRIPT}")
endif()

set(CPACK_PACKAGE_NAME "NoxShell")
set(CPACK_PACKAGE_VENDOR "NoxShell")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "玄壳 SSH 与 Windows 远程桌面管理应用")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "NoxShell")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
set(CPACK_MONOLITHIC_INSTALL ON)
if(APPLE)
    set(CPACK_GENERATOR "DragNDrop")
elseif(WIN32)
    set(CPACK_GENERATOR "NSIS;ZIP")
    set(CPACK_PACKAGE_FILE_NAME "NoxShell-v${PROJECT_VERSION}-Windows-x64")
    set(CPACK_PACKAGE_EXECUTABLES "NoxShell" "玄壳")
    set(CPACK_CREATE_DESKTOP_LINKS "NoxShell")
    set(CPACK_NSIS_EXECUTABLES_DIRECTORY "bin")
    set(CPACK_NSIS_DISPLAY_NAME "玄壳 (NoxShell)")
    set(CPACK_NSIS_PACKAGE_NAME "玄壳 (NoxShell)")
    set(CPACK_NSIS_INSTALLED_ICON_NAME "bin\\\\NoxShell.exe")
    set(CPACK_NSIS_MUI_ICON "${CMAKE_CURRENT_SOURCE_DIR}/assets/NoxShell.ico")
    set(CPACK_NSIS_MUI_UNIICON "${CMAKE_CURRENT_SOURCE_DIR}/assets/NoxShell.ico")
    set(CPACK_NSIS_MUI_FINISHPAGE_RUN "bin\\\\NoxShell.exe")
    set(CPACK_NSIS_ENABLE_UNINSTALL_BEFORE_INSTALL ON)
    set(CPACK_NSIS_MANIFEST_DPI_AWARE ON)
    set(CPACK_NSIS_IGNORE_LICENSE_PAGE OFF)
    set(CPACK_NSIS_COMPRESSOR "/SOLID lzma")
    set(CPACK_NSIS_BRANDING_TEXT "玄壳 · NoxShell")
    set(CPACK_NSIS_UNINSTALL_NAME "卸载玄壳")
else()
    set(CPACK_GENERATOR "TGZ")
endif()
include(CPack)
