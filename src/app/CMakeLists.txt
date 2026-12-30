juce_add_gui_app(northlight
    PRODUCT_NAME        "Northlight"
    COMPANY_NAME        "Leafshade"
    BUNDLE_ID           "org.northlightaudio.northlight"
    ICON_BIG            "${CMAKE_SOURCE_DIR}/assets/brand/northlight-icon-1024.png"
    ICON_SMALL          "${CMAKE_SOURCE_DIR}/assets/brand/northlight-icon-32.png"
    VERSION             "${PROJECT_VERSION}"
    NEEDS_CURL          FALSE
    NEEDS_WEB_BROWSER   FALSE
    # macOS asks the user before an app may record, and ends one that opens an input
    # without saying why.
    MICROPHONE_PERMISSION_ENABLED TRUE
    MICROPHONE_PERMISSION_TEXT "Northlight records from your audio interface or microphone.")

# Keep the app icon current. JUCE makes icon.ico from the PNGs only when CMake
# configures, so the PNGs re-run the configure; and the resource file includes
# icon.ico without the build knowing, so it is compiled again when that changes.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/assets/brand/northlight-icon-1024.png"
    "${CMAKE_SOURCE_DIR}/assets/brand/northlight-icon-32.png")
if(WIN32)
    get_target_property(northlight_generated_dir northlight JUCE_GENERATED_SOURCES_DIRECTORY)
    get_target_property(northlight_icon_file northlight JUCE_ICON_FILE)
    if(northlight_icon_file)
        set_source_files_properties("${northlight_generated_dir}/northlight_resources.rc"
            PROPERTIES OBJECT_DEPENDS "${northlight_icon_file}")
    endif()
endif()

# The project session and user settings as a library so the JUCE tests can drive
# a session without the window.
add_library(northlight_app_session STATIC
    CrashReports.h
    CrashReports.cpp
    InstanceLock.h
    InstanceLock.cpp
    UserSettings.h
    UserSettings.cpp
    ProjectSession.h
    Notices.h
    ProjectSession.cpp
    ProjectLoad.h
    ProjectLoad.cpp
    SampleFiles.h
    SampleFiles.cpp
    DemoSong.h
    DemoSong.cpp
    Bounce.h
    Bounce.cpp
    MidiFiles.h
    MidiFiles.cpp
    LaunchFlags.h
    AppMenus.h
    AppMenus.cpp
    SessionNotices.h
    SessionNotices.cpp)

target_include_directories(northlight_app_session PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(northlight_app_session PUBLIC
    northlight_options
    northlight_rt
    northlight_rt_checks
    northlight_core
    northlight_engine
    northlight_plugins
    northlight_hosting
    northlight_audio_device
    northlight_ui # AppMenus prints keys from the keyboard map (ui/Shortcuts.h)
    northlight_juce)
northlight_precompile(northlight_app_session JUCE)

# The scanner lives beside the app so the app finds it.
add_custom_command(TARGET northlight POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:northlight_plugin_scan> $<TARGET_FILE_DIR:northlight>)
add_dependencies(northlight northlight_plugin_scan)

# So do the assets: the token file (docs/design/tokens.json is the source), the
# bundled fonts, icons and renders under assets/, the licence and the notices. A
# target of its own that runs on every build (each copy only if the file differs),
# so a changed asset reaches the app even when no code changed and nothing relinks.
# In a macOS bundle they go in Contents/Resources: Contents/MacOS is for code only,
# and signing the bundle fails on anything else there (ui/AssetFolder.h finds them).
if(APPLE)
    set(northlight_asset_root "$<TARGET_BUNDLE_CONTENT_DIR:northlight>/Resources")
else()
    set(northlight_asset_root "$<TARGET_FILE_DIR:northlight>")
endif()
add_custom_target(northlight_assets ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory "${northlight_asset_root}/assets"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/docs/design/tokens.json" "${northlight_asset_root}/assets/tokens.json"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${CMAKE_SOURCE_DIR}/assets" "${northlight_asset_root}/assets"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/LICENSE" "${northlight_asset_root}/LICENSE.txt"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/THIRD_PARTY_NOTICES.md" "${northlight_asset_root}/THIRD_PARTY_NOTICES.md"
    COMMENT "Copying the app's assets"
    VERBATIM)
add_dependencies(northlight_assets northlight)

target_sources(northlight PRIVATE
    Main.cpp
    LaunchRun.h
    LaunchRun.cpp
    Benchmarks.h
    Benchmarks.cpp
    LoadDriver.h
    LoadDriver.cpp
    ExportController.h
    ExportController.cpp
    FileActions.h
    FileActions.cpp
    FirstRun.h
    FirstRun.cpp
    MainWindow.h
    MainWindow.cpp
    SystemSettingsWatcher.h
    SystemSettingsWatcher.cpp)

target_compile_definitions(northlight PRIVATE
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:northlight,JUCE_PRODUCT_NAME>")

target_link_libraries(northlight PRIVATE
    northlight_app_session
    northlight_ui
    northlight_version)
northlight_precompile(northlight JUCE)
