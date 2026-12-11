cmake_minimum_required(VERSION 3.16)
set(QT_NO_CREATE_QML_LINT_TARGETS ON CACHE INTERNAL "")
project(TeleLoc VERSION 1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_compile_options(-g1 -fno-limit-debug-info)
endif()

find_package(Qt6 REQUIRED COMPONENTS
    Core
    Gui
    Qml
    Quick
    QuickControls2
    Network
    Multimedia
)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

# --- OPUS ---
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_CUSTOM_MODES ON CACHE BOOL "" FORCE)

if(WIN32 AND MINGW)
    set(OPUS_X86_MAY_HAVE_AVX2 OFF CACHE BOOL "Disable AVX2 for MinGW compatibility" FORCE)
    set(OPUS_X86_PRESUME_AVX2 OFF CACHE BOOL "Disable AVX2 for MinGW compatibility" FORCE)
endif()

add_subdirectory(opus)

if(WIN32 AND MINGW)
    target_compile_definitions(opus PRIVATE DISABLE_AVX2 OPUS_DISABLE_INTRINSICS)
    target_compile_options(opus PRIVATE -mno-avx2 -mstackrealign)
    add_compile_options(-mstackrealign)
endif()

# --- ОБЩИЕ ИСХОДНИКИ ЯДРА ---
set(CORE_SOURCES
    core/networkengine.h
    core/networkengine.cpp
    core/audioengine.h
    core/audioengine.cpp
)

# --- ПЛАТФОРМЕННЫЕ ИСХОДНИКИ ---
if(ANDROID)
    set(OBOE_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
    set(OBOE_ENABLE_EXAMPLES OFF CACHE BOOL "" FORCE)
    add_subdirectory(oboe)

    set(PLATFORM_SOURCES
        platform/android/main_android.cpp
        platform/android/networkengine_android.cpp
        platform/android/audioengine_android.cpp
    )
    set(PLATFORM_MAIN_QML qml/android/Main.qml)
else()
    set(PLATFORM_SOURCES
        platform/desktop/main_desktop.cpp
        platform/desktop/networkengine_desktop.cpp
        platform/desktop/audioengine_desktop.cpp
    )
    set(PLATFORM_MAIN_QML qml/desktop/Main.qml)
endif()

qt_add_executable(appTeleLoc
    ${CORE_SOURCES}
    ${PLATFORM_SOURCES}
)

set_target_properties(appTeleLoc PROPERTIES
    QT_QML_LINT_ARGUMENTS "--quiet"
)

# Чтобы Main.qml всегда грузился как qrc:/qt/qml/TeleLoc/Main.qml независимо от папки
set_source_files_properties(${PLATFORM_MAIN_QML} PROPERTIES
    QT_RESOURCE_ALIAS Main.qml
)
set_source_files_properties(
    qml/common/CallScreenPopup.qml
    qml/common/SpinButton.qml
    qml/common/GreenSpinBox.qml
    PROPERTIES QT_RESOURCE_ALIAS ""
)

qt_add_qml_module(appTeleLoc
    URI TeleLoc
    VERSION 1.0
    RESOURCE_PREFIX /qt/qml
    QML_FILES
        ${PLATFORM_MAIN_QML}
        qml/common/CallScreenPopup.qml
        qml/common/SpinButton.qml
        qml/common/GreenSpinBox.qml
    RESOURCES
        ringtone.ogg
        ringback.ogg
        busy.ogg
        icon/dacha0.png
        icon/Back.svg
        icon/Lan.svg
        icon/Hotspot.svg
        icon/WifiDirect.svg
        icon/Bluetooth.svg
        qtquickcontrols2.conf
)

target_include_directories(appTeleLoc PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/core
    ${CMAKE_CURRENT_SOURCE_DIR}/opus/include
)

target_link_libraries(appTeleLoc PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::Network
    Qt6::Multimedia
    opus
)

if(ANDROID)
    target_include_directories(appTeleLoc PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/oboe/include)
    target_link_libraries(appTeleLoc PRIVATE oboe)
    set_property(TARGET appTeleLoc PROPERTY
        QT_ANDROID_PACKAGE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/android"
    )
endif()

if(WIN32)
    target_compile_definitions(appTeleLoc PRIVATE WIN32)
endif()
