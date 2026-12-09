cmake_minimum_required(VERSION 3.27)
project(Ptolemy LANGUAGES C CXX RC)

if(NOT MSVC OR NOT CMAKE_GENERATOR MATCHES "^Visual Studio")
  message(FATAL_ERROR "Build with the Visual Studio generator and MSVC.")
endif()

include(ExternalProject)
set(jpeg_source "${CMAKE_CURRENT_BINARY_DIR}/jpeg-source")
set(jpeg_build "${CMAKE_CURRENT_BINARY_DIR}/jpeg-build")
file(MAKE_DIRECTORY "${jpeg_source}/src" "${jpeg_build}")
ExternalProject_Add(jpeg_dependency
  URL https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/3.2.1/libjpeg-turbo-3.2.1.tar.gz
  URL_HASH SHA256=c27ad72a68da151177929aa969ae773a2da5ac2af9ce946079314fdac8cece7f
  TLS_VERIFY TRUE
  SOURCE_DIR "${jpeg_source}"
  BINARY_DIR "${jpeg_build}"
  CMAKE_ARGS -DENABLE_SHARED=OFF -DWITH_JPEG8=ON -DWITH_TURBOJPEG=OFF -DWITH_TOOLS=OFF
  BUILD_COMMAND "${CMAKE_COMMAND}" --build <BINARY_DIR> --config $<CONFIG> --target jpeg-static
  BUILD_BYPRODUCTS "${jpeg_build}/$<CONFIG>/jpeg-static.lib"
  INSTALL_COMMAND ""
)
add_library(jpeg_static STATIC IMPORTED)
set_target_properties(jpeg_static PROPERTIES
  INTERFACE_INCLUDE_DIRECTORIES "${jpeg_source}/src;${jpeg_build}"
)
foreach(config Debug Release MinSizeRel RelWithDebInfo)
  string(TOUPPER "${config}" upper)
  set_property(TARGET jpeg_static PROPERTY IMPORTED_LOCATION_${upper} "${jpeg_build}/${config}/jpeg-static.lib")
endforeach()
add_dependencies(jpeg_static jpeg_dependency)

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_compile_options(/W4 "$<$<COMPILE_LANGUAGE:CXX>:/permissive->")
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)

add_library(wallpaper STATIC jpeg_stream.c wallpaper.cpp)
target_compile_features(wallpaper PUBLIC cxx_std_20)
target_link_libraries(wallpaper PRIVATE jpeg_static)

add_executable(Ptolemy WIN32 windows.cpp app.rc)
target_link_libraries(Ptolemy PRIVATE wallpaper gdi32 ole32 shell32 user32 uuid)
target_link_options(Ptolemy PRIVATE /MANIFEST:NO)

add_executable(PtolemyDryRun dry_run.cpp)
target_link_libraries(PtolemyDryRun PRIVATE wallpaper ole32 psapi)

include(CTest)
if(BUILD_TESTING)
  add_executable(WallpaperTests tests.cpp)
  target_link_libraries(WallpaperTests PRIVATE wallpaper ole32)
  add_test(NAME WallpaperTests COMMAND WallpaperTests)
endif()

