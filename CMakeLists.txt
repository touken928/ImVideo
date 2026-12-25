cmake_minimum_required(VERSION 3.23)
project(imvideo VERSION 0.3.0 LANGUAGES CXX)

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

add_library(imvideo
    src/player.cpp
    src/playback/scheduler.cpp
    src/media/input.cpp
    src/media/audio.cpp
    src/media/video.cpp
)
add_library(imvideo::imvideo ALIAS imvideo)
target_compile_features(imvideo PUBLIC cxx_std_17)
target_compile_options(imvideo PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-fno-exceptions>)
target_include_directories(imvideo
    PUBLIC include
    PRIVATE src
)
target_link_libraries(imvideo
    PRIVATE
        ${media_libs}
        Threads::Threads
)
if(WIN32)
    target_link_libraries(imvideo PRIVATE ws2_32)
endif()
set_target_properties(imvideo PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
include(GNUInstallDirs)
install(TARGETS imvideo)
install(DIRECTORY include/ TYPE INCLUDE)

if(IMVIDEO_BUILD_TESTS)
    enable_testing()
    find_package(doctest REQUIRED)
    include(doctest)

    add_executable(imvideo_internal_tests
        tests/main.cpp
        tests/internal/audio_buffer_test.cpp
        tests/internal/audio_pipeline_test.cpp
        tests/internal/clock_test.cpp
        tests/internal/packet_queue_test.cpp
    )
    target_include_directories(imvideo_internal_tests PRIVATE src)
    target_link_libraries(imvideo_internal_tests PRIVATE imvideo::imvideo doctest::doctest ${media_libs})
    doctest_discover_tests(imvideo_internal_tests
        TEST_PREFIX "internal: "
        PROPERTIES LABELS internal TIMEOUT 10
    )

    add_executable(imvideo_player_tests
        tests/main.cpp
        tests/player/control_test.cpp
        tests/player/lifecycle_test.cpp
        tests/player/playback_test.cpp
        tests/player/audio_test.cpp
    )
    target_link_libraries(imvideo_player_tests PRIVATE imvideo::imvideo doctest::doctest)
    target_compile_definitions(imvideo_player_tests PRIVATE
        IMVIDEO_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
    )
    if(WIN32)
        target_link_libraries(imvideo_player_tests PRIVATE ws2_32)
    endif()
    doctest_discover_tests(imvideo_player_tests
        TEST_PREFIX "player: "
        PROPERTIES LABELS player TIMEOUT 10
    )
endif()
