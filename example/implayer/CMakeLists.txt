cmake_minimum_required(VERSION 3.23)
project(implayer LANGUAGES CXX)

find_package(imvideo CONFIG REQUIRED)
find_package(SDL3 CONFIG REQUIRED)
find_package(imgui CONFIG REQUIRED)

set(IMGUI_BACKEND_PATHS)
foreach(IMGUI_CONFIGURATION RELEASE DEBUG RELWITHDEBINFO MINSIZEREL)
    if(DEFINED imgui_PACKAGE_FOLDER_${IMGUI_CONFIGURATION})
        list(APPEND IMGUI_BACKEND_PATHS "${imgui_PACKAGE_FOLDER_${IMGUI_CONFIGURATION}}/res/bindings")
    endif()
endforeach()
find_file(IMGUI_IMPL_SDL3_SOURCE imgui_impl_sdl3.cpp PATHS ${IMGUI_BACKEND_PATHS} NO_DEFAULT_PATH REQUIRED)
find_file(IMGUI_IMPL_SDLRENDERER3_SOURCE imgui_impl_sdlrenderer3.cpp PATHS ${IMGUI_BACKEND_PATHS} NO_DEFAULT_PATH REQUIRED)

add_executable(implayer
    src/main.cpp
    ${IMGUI_IMPL_SDL3_SOURCE}
    ${IMGUI_IMPL_SDLRENDERER3_SOURCE}
)
target_compile_features(implayer PRIVATE cxx_std_17)
target_include_directories(implayer PRIVATE ${IMGUI_BACKEND_PATHS})
target_link_libraries(implayer PRIVATE imvideo::imvideo SDL3::SDL3 imgui::imgui)
