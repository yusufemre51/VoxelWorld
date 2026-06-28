cmake_minimum_required(VERSION 3.20)

project(VoxelWorld LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)

set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    glfw
    URL https://github.com/glfw/glfw/archive/refs/tags/3.3.10.zip
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)

FetchContent_Declare(
    glm
    URL https://github.com/g-truc/glm/archive/refs/tags/0.9.9.8.zip
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)

FetchContent_MakeAvailable(glfw glm)

find_package(OpenGL REQUIRED)

add_library(glad STATIC
    external/glad/src/glad.c
)
target_include_directories(glad PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/external/glad/include
)

add_library(voxelworld_core STATIC
    src/Core.cpp
    src/Survival.cpp
    src/MiniaudioImpl.cpp
)
target_include_directories(voxelworld_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/external/miniaudio
)
target_link_libraries(voxelworld_core PUBLIC glm::glm)
target_compile_definitions(voxelworld_core PUBLIC GLM_FORCE_SILENT_WARNINGS)

set(VOXELWORLD_SOURCES
    src/main.cpp
    src/Graphics.cpp
    src/StbImage.cpp
)

if(WIN32)
    list(APPEND VOXELWORLD_SOURCES src/platform/windows/VoxelWorld.rc)
endif()

add_executable(VoxelWorld ${VOXELWORLD_SOURCES})
target_include_directories(VoxelWorld PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/external/stb
)
target_link_libraries(VoxelWorld PRIVATE
    voxelworld_core
    glad
    glfw
    OpenGL::GL
)

file(GLOB_RECURSE VOXELWORLD_SHADER_FILES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.frag"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.glsl"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.vert"
)
file(GLOB_RECURSE VOXELWORLD_TEXTURE_FILES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/textures/*"
)
file(GLOB_RECURSE VOXELWORLD_AUDIO_FILES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/audio/*"
)
set(VOXELWORLD_RUNTIME_RESOURCE_FILES
    ${VOXELWORLD_SHADER_FILES}
    ${VOXELWORLD_TEXTURE_FILES}
    ${VOXELWORLD_AUDIO_FILES}
)

function(voxelworld_attach_runtime_resources target_name)
    set(stamp_file "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/${target_name}_runtime_resources_$<CONFIG>.stamp")
    add_custom_command(
        OUTPUT "${stamp_file}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${target_name}>"
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${target_name}>/assets"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
            "$<TARGET_FILE_DIR:${target_name}>/shaders"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/textures"
            "$<TARGET_FILE_DIR:${target_name}>/assets/textures"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/audio"
            "$<TARGET_FILE_DIR:${target_name}>/assets/audio"
        COMMAND ${CMAKE_COMMAND} -E touch "${stamp_file}"
        DEPENDS ${VOXELWORLD_RUNTIME_RESOURCE_FILES}
        COMMENT "Copying runtime resources for ${target_name}"
        VERBATIM
    )
    add_custom_target(${target_name}RuntimeResources DEPENDS "${stamp_file}")
    add_dependencies(${target_name} ${target_name}RuntimeResources)
endfunction()

voxelworld_attach_runtime_resources(VoxelWorld)

if(MSVC)
    target_compile_options(voxelworld_core PRIVATE /utf-8 /W4)
    target_compile_options(VoxelWorld PRIVATE /utf-8 /W4)
else()
    target_compile_options(voxelworld_core PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(VoxelWorld PRIVATE -Wall -Wextra -Wpedantic)
endif()