# Marvel vs. Capcom 2 for PS Vita (unofficial port of the iOS game,
# README.md). Needs the soft-float VitaSDK (vitasdk-softfp): iOS armv7 passes
# floats in core registers too.
#   cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
#   cmake --build build
cmake_minimum_required(VERSION 3.16)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Please define VITASDK to point to the vitasdk-softfp SDK")
  endif()
endif()

project(mvc2 C ASM)
include("${VITASDK}/share/vita.cmake" REQUIRED)

set(VITA_APP_NAME "Marvel vs. Capcom 2")
set(VITA_TITLEID  "MVSC00001")
set(VITA_VERSION  "01.40")

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -std=gnu11 -g -Wall -fsigned-char -fno-fast-math")
set(CMAKE_C_FLAGS_RELEASE "-O2 -DNDEBUG")

# vita.cmake splits the packing arguments on spaces: the build directory must
# not contain any, and sce_sys is packed from a copy inside it.
if(CMAKE_BINARY_DIR MATCHES " ")
  message(FATAL_ERROR "The build directory must not contain spaces: ${CMAKE_BINARY_DIR}")
endif()
# (copied when CMake configures, which a change in sce_sys triggers again)
file(GLOB_RECURSE SCE_SYS_FILES ${CMAKE_CURRENT_SOURCE_DIR}/sce_sys/*)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${SCE_SYS_FILES})
file(COPY sce_sys DESTINATION ${CMAKE_BINARY_DIR})
set(SYS ${CMAKE_BINARY_DIR}/sce_sys)
# the setup menu's PS Vita picture too: vita-pack-vpk takes paths without spaces
configure_file(art/setup_vita.png ${CMAKE_BINARY_DIR}/setup/vita.png COPYONLY)

# 365 MiB of main memory instead of 256 (budget in src/main.c)
if(NOT VITA_MKSFOEX_FLAGS MATCHES "ATTRIBUTE2=12")
  set(VITA_MKSFOEX_FLAGS "${VITA_MKSFOEX_FLAGS} -d ATTRIBUTE2=12" CACHE STRING "vita-mksfoex flags" FORCE)
endif()

# the import table and the HLE classes: one stub per symbol MarvelCap2Us
# imports and per HLE method, from every .def file (tools/gen_imports.py)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
# re/imports.txt: made from MarvelCap2Us by tools/imports.py
set(RE ${CMAKE_CURRENT_SOURCE_DIR}/re)
file(GLOB_RECURSE DEF_FILES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.def)
list(SORT DEF_FILES)
add_custom_command(
  OUTPUT ${CMAKE_BINARY_DIR}/imports_gen.c ${CMAKE_BINARY_DIR}/imports_gen.S
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_imports.py
          ${RE}/imports.txt ${CMAKE_BINARY_DIR}/imports_gen.c ${CMAKE_BINARY_DIR}/imports_gen.S ${DEF_FILES}
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_imports.py ${DEF_FILES} ${RE}/imports.txt
  COMMENT "Generating the import table and the HLE classes")

# the HLE modules: every .c / .S under these folders
file(GLOB_RECURSE HLE_SOURCES CONFIGURE_DEPENDS
  ${CMAKE_CURRENT_SOURCE_DIR}/src/sys/*.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/objc/*.c ${CMAKE_CURRENT_SOURCE_DIR}/src/objc/*.S
  ${CMAKE_CURRENT_SOURCE_DIR}/src/foundation/*.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/uikit/*.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/cg/*.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/gl/*.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/audio/*.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/img/*.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/fs/*.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/services/*.c)
list(SORT HLE_SOURCES)

add_executable(${PROJECT_NAME}
  src/main.c
  src/macho.c
  src/ipa.c
  src/imports.c
  src/abi.S
  src/platform/log.c
  src/platform/gfx.c
  src/platform/font.c
  src/platform/input.c
  ${HLE_SOURCES}
  ${CMAKE_BINARY_DIR}/imports_gen.c
  ${CMAKE_BINARY_DIR}/imports_gen.S
)

# the log's "built <date> <time>" (src/main.c) is the build's: main.c is
# compiled again every build, after the stamp file is touched
add_custom_target(touch_build_stamp ALL
  COMMAND ${CMAKE_COMMAND} -E touch ${CMAKE_BINARY_DIR}/build_stamp.txt
  BYPRODUCTS ${CMAKE_BINARY_DIR}/build_stamp.txt)
set_source_files_properties(src/main.c PROPERTIES OBJECT_DEPENDS ${CMAKE_BINARY_DIR}/build_stamp.txt)
add_dependencies(${PROJECT_NAME} touch_build_stamp)

# stb_image, dr_mp3 and VitaRender (PS Vita SceGxm / OpenGL ES 2.0 runtime)
target_include_directories(${PROJECT_NAME} PRIVATE src src/platform src/objc third_party)
set_source_files_properties(src/platform/gfx.c PROPERTIES COMPILE_FLAGS "-Wno-unused-function")
set_source_files_properties(${CMAKE_BINARY_DIR}/imports_gen.c PROPERTIES COMPILE_FLAGS "-Wno-unused-function -O1")

if(NOT VITARENDER_DIR)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../Vitarender-public/CMakeLists.txt")
    set(_vren_default "${CMAKE_CURRENT_SOURCE_DIR}/../Vitarender-public")
  else()
    set(_vren_default "${CMAKE_CURRENT_SOURCE_DIR}/../Vitarender")
  endif()
  set(VITARENDER_DIR "${_vren_default}" CACHE PATH "Path to VitaRender")
endif()
option(VITARENDER_DEV_TOOLS "Enable Dev Tools tab in overlay (AI perf recorder, GPU overrides)" OFF)
add_subdirectory("${VITARENDER_DIR}" "${CMAKE_BINARY_DIR}/VitaRender")

target_link_options(${PROJECT_NAME} PRIVATE -Wl,--gc-sections)
target_link_libraries(${PROJECT_NAME}
  VitaRender
  SceKernelDmacMgr_stub SceAppMgr_stub
  kubridge_stub_weak SceVshBridge_stub
  z m
  SceDisplay_stub SceCtrl_stub SceTouch_stub SceAudio_stub SceGxm_stub ScePower_stub
  SceAppUtil_stub SceCommonDialog_stub ScePvf_stub SceSysmodule_stub SceIofilemgr_stub
  SceNet_stub SceNetCtl_stub
)
vren_enable_input_intercept(${PROJECT_NAME})
# the online versus compares it between the two consoles (services/mvc2_lobby.c)
target_compile_definitions(${PROJECT_NAME} PRIVATE MVC2_VERSION="${VITA_VERSION}")
# the online versus' lobby server when conf.ini names none (services/netplay.c; host[:port])
set(MVC2_LOBBY "1.1.1.1:25668" CACHE STRING "default lobby server of the online versus (override with -DMVC2_LOBBY=host:port)")
target_compile_definitions(${PROJECT_NAME} PRIVATE MVC2_LOBBY_DEFAULT="${MVC2_LOBBY}")

# kubridge memory blocks need an unsafe eboot: users enable "unsafe homebrew"
vita_create_self(eboot.bin ${PROJECT_NAME} UNSAFE)

vita_create_vpk(${PROJECT_NAME}.vpk ${VITA_TITLEID} eboot.bin
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE ${SYS}/icon0.png sce_sys/icon0.png
  FILE ${SYS}/pic0.png sce_sys/pic0.png
  FILE ${SYS}/livearea/contents/bg.png sce_sys/livearea/contents/bg.png
  FILE ${SYS}/livearea/contents/startup.png sce_sys/livearea/contents/startup.png
  FILE ${SYS}/livearea/contents/template.xml sce_sys/livearea/contents/template.xml
  # the setup menu's PS Vita diagram, the port's own drawing
  FILE ${CMAKE_BINARY_DIR}/setup/vita.png setup/vita.png
  # No game data and no libshacccg.suprx here: owners copy their own game.
)
