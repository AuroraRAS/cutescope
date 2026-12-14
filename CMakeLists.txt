cmake_minimum_required(VERSION 3.19)
project(cutescope LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Widgets)
find_package(Qt6 6.5 QUIET COMPONENTS Test)
find_package(PkgConfig REQUIRED)

pkg_check_modules(UDEV REQUIRED IMPORTED_TARGET libudev)
pkg_check_modules(AVCODEC REQUIRED IMPORTED_TARGET libavcodec)
pkg_check_modules(SWSCALE REQUIRED IMPORTED_TARGET libswscale)
pkg_check_modules(AVUTIL REQUIRED IMPORTED_TARGET libavutil)

find_path(GMIC_INCLUDE_DIR gmic.h REQUIRED)
find_library(GMIC_LIBRARY gmic REQUIRED)

qt_standard_project_setup()

add_library(cutescope_core STATIC
    camerainfo.h
    cameramonitor.cpp
    cameramonitor.h
    formatdialog.cpp
    formatdialog.h
    formatdialog.ui
    imageprocessor.cpp
    imageprocessor.h
    mainwindow.cpp
    mainwindow.h
    mainwindow.ui
    microscopeview.cpp
    microscopeview.h
    rawframe.h
    v4l2camera.cpp
    v4l2camera.h
)

target_include_directories(cutescope_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${GMIC_INCLUDE_DIR}
)

target_link_libraries(cutescope_core
    PUBLIC
        Qt::Core
        Qt::Gui
        Qt::Widgets
        PkgConfig::UDEV
        PkgConfig::AVCODEC
        PkgConfig::SWSCALE
        PkgConfig::AVUTIL
        ${GMIC_LIBRARY}
)

qt_add_executable(cutescope
    WIN32 MACOSX_BUNDLE
    main.cpp
)

target_link_libraries(cutescope
    PRIVATE
        cutescope_core
)

if(Qt6Test_FOUND)
    enable_testing()
    qt_add_executable(cutescope_tests
        tests/test_cutescope.cpp
    )
    target_link_libraries(cutescope_tests
        PRIVATE
            cutescope_core
            Qt::Test
    )
    add_test(NAME CuteScopeTests COMMAND cutescope_tests)
    set_tests_properties(CuteScopeTests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    )
endif()

install(TARGETS cutescope
    BUNDLE DESTINATION .
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)

qt_generate_deploy_app_script(
    TARGET cutescope
    OUTPUT_SCRIPT deploy_script
    NO_UNSUPPORTED_PLATFORM_ERROR
)
install(SCRIPT ${deploy_script})
