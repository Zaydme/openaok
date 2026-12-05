cmake_minimum_required(VERSION 3.20)
project(OpenAoK VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Choose the type of build." FORCE)
endif()

# Homebrew installs outside the default search roots on Apple Silicon
# (/opt/homebrew) and is not searched at all by Apple's own CMake, so make the
# active prefix explicit before any find_package().
if(APPLE)
    find_program(BREW_EXECUTABLE brew)
    if(BREW_EXECUTABLE)
        execute_process(COMMAND "${BREW_EXECUTABLE}" --prefix
            OUTPUT_VARIABLE HOMEBREW_PREFIX
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET)
        if(HOMEBREW_PREFIX AND IS_DIRECTORY "${HOMEBREW_PREFIX}")
            list(APPEND CMAKE_PREFIX_PATH "${HOMEBREW_PREFIX}")
        endif()
    endif()
endif()

# Enable Link Time Optimization (LTO) where the toolchain actually supports it.
include(CheckIPOSupported)
check_ipo_supported(RESULT IPO_SUPPORTED OUTPUT IPO_ERROR)
if(IPO_SUPPORTED)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION TRUE)
else()
    message(STATUS "LTO disabled: ${IPO_ERROR}")
endif()

# Strict warnings, as errors, and full optimisation.
if(MSVC)
    add_compile_options(/W4 /WX /O2)
else()
    add_compile_options(-Wall -Wextra -Wpedantic -Werror -O3)
    # Components are built with designated initializers, the fields left out
    # keeping their defaults; GCC warns about every field left out. It also
    # notes an ABI change of GCC 10 that touches nothing here.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        add_compile_options(-Wno-missing-field-initializers -Wno-psabi)
        add_link_options(-Wno-psabi)
    endif()
    # Newer Clang (Emscripten's) has the same warning for designated
    # initializers; an older one would take the option itself for an error.
    include(CheckCXXCompilerFlag)
    check_cxx_compiler_flag(-Wmissing-designated-field-initializers OPENAOK_HAS_DESIGNATED_WARNING)
    if(OPENAOK_HAS_DESIGNATED_WARNING)
        add_compile_options(-Wno-missing-designated-field-initializers)
    endif()
endif()

# Vendored libraries (third_party/: EnTT 3.12.2 and others) are SYSTEM
# includes, so -Werror applies only to the engine's own code.

# Find SDL2 core. Emscripten (web/README.md) brings SDL2 and FreeType as ports,
# switched on by flags instead of found.
if(NOT EMSCRIPTEN)
    find_package(SDL2 REQUIRED)
    # FreeType renders the original's own fonts the way GDI did: hinted, one bit
    # per pixel. It ships with every Linux desktop and with Homebrew.
    find_package(Freetype REQUIRED)
endif()

file(GLOB_RECURSE SOURCES "src/*.cpp")
file(GLOB_RECURSE HEADERS "src/*.h" "src/*.hpp")

add_executable(OpenAoK ${SOURCES} ${HEADERS})

target_include_directories(OpenAoK PRIVATE src)

# Vendored single-header libraries (nlohmann/json, stb_image) are SYSTEM
# includes: they are not ours to keep warning-clean.
target_include_directories(OpenAoK SYSTEM PRIVATE third_party)



# SDL2's imported targets where its CMake package provides them; otherwise the
# variables an older FindSDL2 module sets.
if(EMSCRIPTEN)
    target_compile_options(OpenAoK PRIVATE -sUSE_SDL=2 -sUSE_FREETYPE=1)
    target_link_options(OpenAoK PRIVATE -sUSE_SDL=2 -sUSE_FREETYPE=1
        -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=512MB -sMAXIMUM_MEMORY=2GB
        -sASYNCIFY -sFORCE_FILESYSTEM=1 -lidbfs.js -lnodefs.js -lwebsocket.js)
elseif(TARGET SDL2::SDL2)
    target_link_libraries(OpenAoK PRIVATE SDL2::SDL2)
    # SDL2main is a no-op shim on Linux but wires up the real entry point on
    # macOS and Windows; link it whenever the package ships it.
    if(TARGET SDL2::SDL2main)
        target_link_libraries(OpenAoK PRIVATE SDL2::SDL2main)
    endif()
else()
    target_link_libraries(OpenAoK PRIVATE ${SDL2_LIBRARIES})
endif()
# The sources include SDL as <SDL2/...>: the directory above SDL's headers,
# which the package lists beside them.
if(SDL2_INCLUDE_DIRS AND NOT EMSCRIPTEN)
    target_include_directories(OpenAoK SYSTEM PRIVATE ${SDL2_INCLUDE_DIRS})
endif()

if(NOT EMSCRIPTEN)
    target_link_libraries(OpenAoK PRIVATE Freetype::Freetype)
endif()

# Windows: the sockets library, and the C and C++ runtimes linked in so the
# executable needs only SDL2.dll beside it.
if(WIN32)
    target_link_libraries(OpenAoK PRIVATE ws2_32)
    if(MINGW)
        target_link_options(OpenAoK PRIVATE -static-libgcc -static-libstdc++ -static)
    endif()
endif()

# Nintendo Switch homebrew, with devkitPro's toolchain (switch/README.md): the
# executable packed into an .nro with its name, version and icon.
if(NINTENDO_SWITCH)
    # The Switch's SDL headers are in include/SDL2, included as <SDL2/...>.
    target_include_directories(OpenAoK SYSTEM PRIVATE "${DEVKITPRO}/portlibs/switch/include")
    nx_generate_nacp(OpenAoK.nacp
        NAME "OpenAoK"
        AUTHOR "Zaydme8 and the OpenAoK contributors"
        VERSION "${PROJECT_VERSION}")
    nx_create_nro(OpenAoK
        NACP OpenAoK.nacp
        ICON "${CMAKE_CURRENT_SOURCE_DIR}/switch/icon.jpg")

    # The test agent (switch/agent.py): runs the game on the console from a
    # computer.
    add_executable(OpenAoKAgent switch/agent/agent.cpp)
    nx_generate_nacp(OpenAoKAgent.nacp
        NAME "OpenAoK test agent"
        AUTHOR "Zaydme8 and the OpenAoK contributors"
        VERSION "${PROJECT_VERSION}")
    nx_create_nro(OpenAoKAgent
        NACP OpenAoKAgent.nacp
        ICON "${CMAKE_CURRENT_SOURCE_DIR}/switch/icon.jpg")
endif()
