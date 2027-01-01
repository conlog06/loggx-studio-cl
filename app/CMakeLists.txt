find_package(Qt6 6.4 REQUIRED COMPONENTS Core Gui Qml Quick QuickControls2 Multimedia Network)
set(CMAKE_AUTOMOC ON)

qt_add_executable(loggx-studio
  src/main.cpp
  src/AppController.cpp src/AppController.h
  src/Items.cpp src/Items.h
  src/Workers.cpp src/Workers.h
  src/MediaCache.cpp src/MediaCache.h
  src/TitleRenderer.cpp src/TitleRenderer.h src/Stickers.cpp src/Stickers.h
  src/GpuGl.h
  src/IconItem.cpp src/IconItem.h
  src/AppControllerMusic.cpp
  src/AppControllerTools.cpp
  src/AppControllerAudioTools.cpp
  src/AppControllerText.cpp
  src/AppControllerExtras.cpp
  src/AppControllerCapture.cpp
  src/AppControllerCreative.cpp src/Speech.cpp src/Speech.h
  src/VideoRecorder.cpp src/VideoRecorder.h
  src/CrashReport.cpp src/CrashReport.h
  src/LiveStreamer.cpp src/LiveStreamer.h
  src/LiveStudio.cpp src/LiveStudio.h src/LiveEngine.cpp src/LiveEngine.h src/LiveScene.cpp src/LiveScene.h src/LiveAudio.cpp src/LiveAudio.h src/LiveDesktopAudio.cpp src/LiveChat.cpp src/LiveChat.h src/LivePreview.cpp src/LivePreview.h
  src/ModelManager.cpp src/ModelManager.h
  src/DjController.cpp src/DjController.h
  src/DjLibraryImport.cpp
  src/DjSources.cpp
  src/Updater.cpp src/Updater.h src/Bridge.cpp src/Bridge.h
  src/DjMidi.cpp src/DjMidi.h src/DjPads.cpp src/AppControllerPlugins.cpp src/AppControllerTemplates.cpp
  src/DjWaveItem.cpp src/DjWaveItem.h
  src/DjVideo.cpp src/DjVideo.h
  src/DjVideoMix.cpp src/DjVideoMix.h
  src/MicRecorder.cpp src/MicRecorder.h
  src/MidiInput.cpp src/MidiInput.h
)

qt_add_resources(loggx-studio "qml"
  PREFIX "/"
  FILES
    qml/Main.qml
    qml/EditPage.qml
    qml/TextPanel.qml
    qml/TourOverlay.qml
    qml/MediaPage.qml
    qml/ExportPage.qml
    qml/Inspector.qml
    qml/ValueSlider.qml
    qml/ColorPage.qml
    qml/MusicPage.qml
    qml/MixerStrip.qml
    qml/Section.qml
    qml/StartPage.qml
    qml/LicenseDialog.qml
    qml/IconButton.qml
    qml/Divider.qml
    qml/LiveKeyboard.qml
    qml/ProjectFormatForm.qml
    qml/ProjectSettingsDialog.qml
    qml/FileDropArea.qml
    qml/ConverterDialog.qml
    qml/PreviewBar.qml
    qml/DjPage.qml
    qml/LivePage.qml
    qml/DjDeck.qml
    qml/Knob.qml
    qml/TimelineMenu.qml
    qml/SettingsDialog.qml
    qml/LogoMark.qml
    qml/LoggXStyle/Button.qml
    qml/LoggXStyle/CheckBox.qml
    qml/LoggXStyle/ComboBox.qml
    qml/LoggXStyle/Dialog.qml
    qml/LoggXStyle/ItemDelegate.qml
    qml/LoggXStyle/Label.qml
    qml/LoggXStyle/Menu.qml
    qml/LoggXStyle/MenuItem.qml
    qml/LoggXStyle/MenuSeparator.qml
    qml/LoggXStyle/Popup.qml
    qml/LoggXStyle/ProgressBar.qml
    qml/LoggXStyle/ScrollBar.qml
    qml/LoggXStyle/Slider.qml
    qml/LoggXStyle/SpinBox.qml
    qml/LoggXStyle/Switch.qml
    qml/LoggXStyle/TabBar.qml
    qml/LoggXStyle/TabButton.qml
    qml/LoggXStyle/TextArea.qml
    qml/LoggXStyle/TextField.qml
    qml/LoggXStyle/Theme.qml
    qml/LoggXStyle/ToolButton.qml
    qml/LoggXStyle/ToolTip.qml
    qml/LoggXStyle/qmldir
)
# KI-Modell zum Hochskalieren (Real-ESRGAN, BSD-3) steckt im Programm
qt_add_resources(loggx-studio "models" PREFIX "/models" BASE resources/models FILES resources/models/realesr-general-x4v3.onnx resources/models/LICENSE-Real-ESRGAN.txt)
qt_add_resources(loggx-studio "icons"
  PREFIX "/"
  FILES resources/loggx-256.png
)

if(WIN32)
  configure_file(resources/loggx.rc.in ${CMAKE_CURRENT_BINARY_DIR}/loggx.rc @ONLY)
  target_sources(loggx-studio PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/loggx.rc)
endif()

# MIDI-Keyboards (optional): RtMidi über sein CMake-Paket (vcpkg), pkg-config
# (Linux/macOS) oder direkt gesucht
add_library(loggx_rtmidi INTERFACE)
set(LOGGX_HAVE_RTMIDI OFF)
find_package(RtMidi CONFIG QUIET)
if(NOT TARGET RtMidi::rtmidi AND PkgConfig_FOUND AND NOT WIN32)
  pkg_check_modules(LOGGX_RTMIDI IMPORTED_TARGET rtmidi)
endif()
if(TARGET RtMidi::rtmidi)
  target_link_libraries(loggx_rtmidi INTERFACE RtMidi::rtmidi)
  set(LOGGX_HAVE_RTMIDI ON)
elseif(TARGET PkgConfig::LOGGX_RTMIDI)
  target_link_libraries(loggx_rtmidi INTERFACE PkgConfig::LOGGX_RTMIDI)
  set(LOGGX_HAVE_RTMIDI ON)
else()
  find_path(LOGGX_RTMIDI_INCLUDE RtMidi.h PATH_SUFFIXES rtmidi)
  find_library(LOGGX_RTMIDI_LIB NAMES rtmidi)
  if(LOGGX_RTMIDI_INCLUDE AND LOGGX_RTMIDI_LIB)
    target_include_directories(loggx_rtmidi INTERFACE ${LOGGX_RTMIDI_INCLUDE})
    target_link_libraries(loggx_rtmidi INTERFACE ${LOGGX_RTMIDI_LIB})
    if(WIN32)
      target_link_libraries(loggx_rtmidi INTERFACE winmm)
    endif()
    set(LOGGX_HAVE_RTMIDI ON)
  endif()
endif()
if(LOGGX_HAVE_RTMIDI)
  target_compile_definitions(loggx_rtmidi INTERFACE LOGGX_WITH_RTMIDI)
  message(STATUS "LoggX: MIDI-Keyboards aktiv (RtMidi)")
else()
  message(STATUS "LoggX: RtMidi nicht gefunden - ohne MIDI-Keyboards")
endif()
target_compile_definitions(loggx_rtmidi INTERFACE LOGGX_LICENSE_PUBKEY="${LOGGX_LICENSE_PUBKEY}")

target_link_libraries(loggx-studio PRIVATE loggx_rtmidi
  loggx_engine
  Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::Multimedia Qt6::Network)

set_target_properties(loggx-studio PROPERTIES
  WIN32_EXECUTABLE ON
  MACOSX_BUNDLE ON
  MACOSX_BUNDLE_BUNDLE_NAME "LXStudio"
  MACOSX_BUNDLE_GUI_IDENTIFIER "de.loggx.studio"
  MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
  MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/resources/Info.plist.in"
  OUTPUT_NAME "LoggX Studio")
if(APPLE)
  # App-Symbol und ONNX Runtime ins Bundle
  target_sources(loggx-studio PRIVATE resources/loggx.icns)
  set_source_files_properties(resources/loggx.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
endif()
if(WIN32)   # Sprachausgabe (Windows.Media.SpeechSynthesis)
  target_link_libraries(loggx-studio PRIVATE windowsapp ole32 user32)
endif()
set(LOGGX_BUILD_NUMBER "0" CACHE STRING "Build-Nummer (CI), für Updates")
target_compile_definitions(loggx-studio PRIVATE LOGGX_VERSION="${PROJECT_VERSION}" LOGGX_BUILD=${LOGGX_BUILD_NUMBER})

if(LOGGX_BUILD_TESTS)
  qt_add_executable(test_app
    ../tests/test_app.cpp ../tests/crash_trace.cpp
    src/AppController.cpp src/AppController.h
    src/Workers.cpp src/Workers.h
    src/MediaCache.cpp src/MediaCache.h
    src/TitleRenderer.cpp src/TitleRenderer.h src/Stickers.cpp src/Stickers.h
    src/GpuGl.h
    src/AppControllerMusic.cpp
    src/AppControllerTools.cpp
    src/AppControllerAudioTools.cpp
    src/AppControllerText.cpp
    src/AppControllerExtras.cpp
    src/AppControllerCapture.cpp
    src/AppControllerCreative.cpp src/Speech.cpp src/Speech.h
    src/VideoRecorder.cpp src/VideoRecorder.h
    src/CrashReport.cpp src/CrashReport.h
    src/LiveStreamer.cpp src/LiveStreamer.h
    src/LiveStudio.cpp src/LiveStudio.h src/LiveEngine.cpp src/LiveEngine.h src/LiveScene.cpp src/LiveScene.h src/LiveAudio.cpp src/LiveAudio.h src/LiveDesktopAudio.cpp src/LiveChat.cpp src/LiveChat.h
    src/DjVideoMix.cpp src/DjVideoMix.h
    src/ModelManager.cpp src/ModelManager.h
    src/DjController.cpp src/DjController.h
    src/DjLibraryImport.cpp
    src/DjSources.cpp
    src/Updater.cpp src/Updater.h src/Bridge.cpp src/Bridge.h
    src/DjMidi.cpp src/DjMidi.h src/DjPads.cpp src/AppControllerPlugins.cpp src/AppControllerTemplates.cpp
    src/MicRecorder.cpp src/MicRecorder.h
    src/MidiInput.cpp src/MidiInput.h)
  target_include_directories(test_app PRIVATE src ../tests)
  target_link_libraries(test_app PRIVATE loggx_engine loggx_rtmidi Qt6::Core Qt6::Gui Qt6::Multimedia Qt6::Network)
  if(WIN32)
    target_link_libraries(test_app PRIVATE windowsapp ole32 user32 dbghelp)
    target_link_options(test_app PRIVATE /DEBUG)   # Namen im Absturzbericht
  endif()
  qt_add_resources(test_app "models" PREFIX "/models" BASE resources/models FILES resources/models/realesr-general-x4v3.onnx resources/models/LICENSE-Real-ESRGAN.txt)
  target_compile_definitions(test_app PRIVATE LOGGX_TEST_PLUGDIR="${CMAKE_BINARY_DIR}/testplugins")
  add_dependencies(test_app lx_test_clap lx_test_vst3)
  add_test(NAME app COMMAND test_app)
endif()

# Kommandozeilen-Export mit Titeln (Schrift über Qt, ohne Fenster)
qt_add_executable(loggx-render-qt ../tools/loggx_render.cpp src/TitleRenderer.cpp src/TitleRenderer.h src/Stickers.cpp src/Stickers.h)
target_compile_definitions(loggx-render-qt PRIVATE LOGGX_WITH_QT_TITLES)
target_include_directories(loggx-render-qt PRIVATE src)
target_link_libraries(loggx-render-qt PRIVATE loggx_engine Qt6::Gui)
set_target_properties(loggx-render-qt PROPERTIES OUTPUT_NAME loggx-render RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# Windows: DLLs der ONNX Runtime neben die Programme (siehe oberste CMakeLists)
if(WIN32 AND LOGGX_HAVE_ONNX AND LOGGX_ORT_DLLS)
  foreach(t loggx-studio test_app)
    if(TARGET ${t})
      add_custom_command(TARGET ${t} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${LOGGX_ORT_DLLS} $<TARGET_FILE_DIR:${t}>)
    endif()
  endforeach()
endif()

# ---- Grafikkarte: Qt RHI (Metal / Direct3D 12+11 / Vulkan / OpenGL) ab Qt 6.6,
# sonst der einfache OpenGL-Weg (GpuGl.cpp, nur Farbe/Unschärfe/Transformation)
find_package(Qt6 QUIET COMPONENTS ShaderTools GuiPrivate)
set(LOGGX_GPU_TARGETS loggx-studio)
if(TARGET test_app)
  list(APPEND LOGGX_GPU_TARGETS test_app)
endif()
if(Qt6_VERSION VERSION_GREATER_EQUAL 6.6 AND TARGET Qt6::ShaderTools)
  message(STATUS "LoggX: Grafikkarte über Qt RHI (Metal/Direct3D/Vulkan)")
  set(LOGGX_SHADERS shaders/quad.vert shaders/prep.frag shaders/down.frag shaders/blur.frag shaders/up.frag
      shaders/combine.frag shaders/post.frag shaders/comp.frag shaders/trans.frag)
  foreach(t ${LOGGX_GPU_TARGETS})
    target_sources(${t} PRIVATE src/GpuRhi.cpp)
    target_link_libraries(${t} PRIVATE Qt6::GuiPrivate)
    qt_add_shaders(${t} "lx_shaders_${t}" PREFIX "/shaders" BASE shaders GLSL "330,300es" HLSL 50 MSL 12 FILES ${LOGGX_SHADERS})
  endforeach()
else()
  message(STATUS "LoggX: Grafikkarte über OpenGL (Qt < 6.6 oder ohne ShaderTools)")
  foreach(t ${LOGGX_GPU_TARGETS})
    target_sources(${t} PRIVATE src/GpuGl.cpp)
  endforeach()
endif()
