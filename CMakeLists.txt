cmake_minimum_required(VERSION 3.23)
project(imvideo VERSION 0.3.0 LANGUAGES C CXX)

option(IMVIDEO_BUILD_TESTS "Build imvideo tests" OFF)

find_package(ffmpeg 9 CONFIG QUIET)
if(ffmpeg_FOUND)
    set(media_libs ffmpeg::avformat ffmpeg::avcodec ffmpeg::avutil ffmpeg::avfilter ffmpeg::swscale ffmpeg::swresample)
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat>=63 libavcodec>=63 libavutil>=61
                      libavfilter>=12 libswscale>=10 libswresample>=7)
    set(media_libs PkgConfig::FFMPEG)
endif()
find_package(Threads REQUIRED)
find_package(OpenGL REQUIRED)

add_library(imvideo
    src/player.cpp
    src/renderer.cpp
    src/playback/scheduler.cpp
    src/media/input.cpp
    src/media/audio.cpp
    src/media/video.cpp
)
add_library(imvideo::imvideo ALIAS imvideo)
target_compile_features(imvideo PUBLIC cxx_std_17)
target_include_directories(imvideo
    PUBLIC include
    PRIVATE src
)
target_link_libraries(imvideo
    PRIVATE
        ${media_libs}
        Threads::Threads
        OpenGL::GL
)
if(WIN32)
    target_link_libraries(imvideo PRIVATE ws2_32)
endif()
set_target_properties(imvideo PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
include(GNUInstallDirs)
install(TARGETS imvideo
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

if(IMVIDEO_BUILD_TESTS)
    enable_testing()
    find_package(Catch2 3.16 REQUIRED)
    include(Catch)

    add_executable(imvideo_unit_tests
        tests/unit/audio_buffer_test.cpp
        tests/unit/frame_test.cpp
        tests/unit/packet_queue_test.cpp
        tests/unit/playback_clock_test.cpp
        tests/unit/player_control_test.cpp
    )
    target_include_directories(imvideo_unit_tests PRIVATE src)
    target_link_libraries(imvideo_unit_tests PRIVATE imvideo::imvideo Catch2::Catch2WithMain ${media_libs})
    catch_discover_tests(imvideo_unit_tests
        TEST_PREFIX "unit: "
        PROPERTIES LABELS unit TIMEOUT 10
    )

    add_executable(imvideo_component_tests
        tests/component/audio_pipeline_test.cpp
        tests/component/player_component_test.cpp
    )
    target_include_directories(imvideo_component_tests PRIVATE src)
    target_link_libraries(imvideo_component_tests PRIVATE imvideo::imvideo Catch2::Catch2WithMain ${media_libs})
    target_compile_definitions(imvideo_component_tests PRIVATE
        IMVIDEO_TEST_DELAYED="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/delayed.mkv"
        IMVIDEO_TEST_GAP="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/gap.mkv"
        IMVIDEO_TEST_IMAGE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/frame.xbm"
        IMVIDEO_TEST_CLIP="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/clip.mkv"
        IMVIDEO_TEST_OFFSET="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/offset.ts"
        IMVIDEO_TEST_WIDE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/wide.mkv"
        IMVIDEO_TEST_ROTATED="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/rotated.mkv")
    if(WIN32)
        target_link_libraries(imvideo_component_tests PRIVATE ws2_32)
    endif()
    option(IMVIDEO_TEST_EGL "Exercise texture uploads with an EGL pbuffer" OFF)
    if(IMVIDEO_TEST_EGL)
        find_package(OpenGL REQUIRED COMPONENTS OpenGL EGL)
        target_sources(imvideo_component_tests PRIVATE tests/component/renderer_test.cpp)
        target_link_libraries(imvideo_component_tests PRIVATE OpenGL::EGL OpenGL::GL)
    endif()
    catch_discover_tests(imvideo_component_tests
        TEST_PREFIX "component: "
        PROPERTIES LABELS component TIMEOUT 10
    )
endif()
