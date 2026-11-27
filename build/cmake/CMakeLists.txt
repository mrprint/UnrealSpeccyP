cmake_minimum_required (VERSION 3.5)

set(CMAKE_CONFIGURATION_TYPES "Debug;Release" CACHE STRING "" FORCE)

option(USE_WX_WIDGETS "wxWidgets + OpenAL + OpenGL version" OFF)
option(USE_SYS_LIBS "use system libraries (wxWidgets/minizip/tinyxml2) instead of bundled ones - Linux packaging only, default keeps existing bundled behavior" OFF)
option(USE_SDL "SDL version" ON)
option(USE_SDL2 "SDL2 version" OFF)
option(USE_SDL2_DESKTOP "SDL2 + desktop OpenGL + Dear ImGui version (new platform)" OFF)
option(USE_HAIKU "Haiku version" OFF)
option(USE_BENCHMARK "benchmark mode (console)" OFF)
option(USE_LIBRARY "library mode" OFF)
option(USE_WEB "use web sources (SDL or iOS versions)" ON)
#The sdl2_desktop version is built to run on Windows 7 and later: the one build for all of them.
#Other versions are left as they are unless asked (-DWINDOWS_TARGET_WIN7=ON).
if(USE_SDL2_DESKTOP)
option(WINDOWS_TARGET_WIN7 "target Windows 7 (minimum OS version)" ON)
else(USE_SDL2_DESKTOP)
option(WINDOWS_TARGET_WIN7 "target Windows 7 (minimum OS version)" OFF)
endif(USE_SDL2_DESKTOP)

project (USP)

set(PROJECT unreal_speccy_portable)

if("${CMAKE_SYSTEM_NAME}" STREQUAL "iOS")
set(APPLE_IOS 1)
elseif("${CMAKE_SYSTEM_NAME}" STREQUAL "Android")
set(ANDROID 1)
elseif("${CMAKE_SYSTEM_NAME}" STREQUAL "WindowsStore")
set(UWP 1)
endif()

#Force static CRT (/MT) here, before any add_subdirectory() calls
#(OpenAL Soft/wxWidgets/SDL2 submodules below) - they must inherit the
#already-patched CMAKE_*_FLAGS_* or they configure themselves with the
#default /MD, causing a static/dynamic CRT mismatch (LNK2038 and a
#cascade of LNK2005 duplicate-symbol errors between msvcprt.lib and the
#static CRT libs used by the rest of the project).
if(MSVC)
if(NOT USE_WX_WIDGETS)
add_definitions(-DWIN32_LEAN_AND_MEAN -DVC_EXTRALEAN -DNOCOLOR)
endif(NOT USE_WX_WIDGETS)
add_definitions("/wd4244 /wd4996 /wd4800 /wd4267")
if(NOT UWP)
set(variables CMAKE_C_FLAGS_DEBUG CMAKE_C_FLAGS_RELEASE CMAKE_CXX_FLAGS_DEBUG CMAKE_CXX_FLAGS_RELEASE)
foreach(variable ${variables})
	if(${variable} MATCHES "/MD")
    	string(REGEX REPLACE "/MD" "/MT" ${variable} "${${variable}}")
	endif()
endforeach()
endif(NOT UWP)

#Windows 7 target: the minimum OS version, for the API declarations of the headers.
#Must be set here, before any add_subdirectory() calls (SDL2, wxWidgets, OpenAL Soft),
#so that all the bundled dependencies get the same target. It only hides declarations:
#what the program really imports is checked by build/win/check_win7_imports.py.
if(WINDOWS_TARGET_WIN7)
add_definitions(-D_WIN32_WINNT=0x0601 -DNTDDI_VERSION=0x06010000)
if(NOT USE_SDL2_DESKTOP)
	message(WARNING "WINDOWS_TARGET_WIN7 is on for a platform other than sdl2_desktop: the Windows 7 supportedOS manifest block lives in platform/sdl2_desktop/sdl2_desktop.manifest, so this build's exe gets the shared build/win/style.manifest without it (only the compile-time API target is set here).")
endif(NOT USE_SDL2_DESKTOP)
endif(WINDOWS_TARGET_WIN7)
endif(MSVC)

#core
file(GLOB SRCCXX_ROOT "../../*.cpp")
file(GLOB SRCH_ROOT "../../*.h")
file(GLOB SRCCXX_Z80 "../../z80/*.cpp")
file(GLOB SRCH_Z80 "../../z80/*.h")
file(GLOB SRCCXX_TOOLS "../../tools/*.cpp")
file(GLOB SRCH_TOOLS "../../tools/*.h")
file(GLOB SRCCXX_SNAPSHOT "../../snapshot/*.cpp")
file(GLOB SRCH_SNAPSHOT "../../snapshot/*.h")
file(GLOB SRCCXX_DEVICES "../../devices/*.cpp")
file(GLOB SRCH_DEVICES "../../devices/*.h")
file(GLOB SRCCXX_DEVICES_FDD "../../devices/fdd/*.cpp")
file(GLOB SRCH_DEVICES_FDD "../../devices/fdd/*.h")
file(GLOB SRCCXX_DEVICES_INPUT "../../devices/input/*.cpp")
file(GLOB SRCH_DEVICES_INPUT "../../devices/input/*.h")
file(GLOB SRCCXX_DEVICES_SOUND "../../devices/sound/*.cpp")
file(GLOB SRCH_DEVICES_SOUND "../../devices/sound/*.h")
list(APPEND SRCCXX ${SRCCXX_ROOT} ${SRCCXX_Z80} ${SRCCXX_TOOLS} ${SRCCXX_SNAPSHOT} ${SRCCXX_DEVICES} ${SRCCXX_DEVICES_FDD} ${SRCCXX_DEVICES_INPUT} ${SRCCXX_DEVICES_SOUND})
list(APPEND SRCH ${SRCH_ROOT} ${SRCH_Z80} ${SRCH_TOOLS} ${SRCH_SNAPSHOT} ${SRCH_DEVICES} ${SRCH_DEVICES_FDD} ${SRCH_DEVICES_INPUT} ${SRCH_DEVICES_SOUND})

source_group("" FILES ${SRCCXX_ROOT} ${SRCH_ROOT})
source_group("z80" FILES ${SRCCXX_Z80} ${SRCH_Z80})
source_group("tools" FILES ${SRCCXX_TOOLS} ${SRCH_TOOLS})
source_group("snapshot" FILES ${SRCCXX_SNAPSHOT} ${SRCH_SNAPSHOT})
source_group("devices" FILES ${SRCCXX_DEVICES} ${SRCH_DEVICES})
source_group("devices\\fdd" FILES ${SRCCXX_DEVICES_FDD} ${SRCH_DEVICES_FDD})
source_group("devices\\input" FILES ${SRCCXX_DEVICES_INPUT} ${SRCH_DEVICES_INPUT})
source_group("devices\\sound" FILES ${SRCCXX_DEVICES_SOUND} ${SRCH_DEVICES_SOUND})

#3rdparty libs

if(NOT APPLE_IOS AND NOT ANDROID AND (USE_SDL OR USE_SDL2 OR USE_HAIKU) AND USE_WEB AND NOT EMSCRIPTEN)
find_package(CURL REQUIRED)
if(CURL_FOUND)
	include_directories(${CURL_INCLUDE_DIRS})
	list(APPEND THIRDPARTY_LIBRARIES ${CURL_LIBRARIES})
	add_definitions(-DUSE_CURL)
endif(CURL_FOUND)
endif()

if(NOT APPLE_IOS)
find_package(ZLIB)
endif(NOT APPLE_IOS)
if(ZLIB_FOUND)
	include_directories(${ZLIB_INCLUDE_DIRS})
	list(APPEND THIRDPARTY_LIBRARIES ${ZLIB_LIBRARIES})
	add_definitions(-DUSE_FILE32API)
else(ZLIB_FOUND)
if(NOT EMSCRIPTEN)
	file(GLOB SRCC_ZLIB "../../3rdparty/zlib/*.c")
	file(GLOB SRCH_ZLIB "../../3rdparty/zlib/*.h")
	list(APPEND SRCC ${SRCC_ZLIB})
	list(APPEND SRCH ${SRCH_ZLIB})
	source_group("3rdparty\\zlib" FILES ${SRCC_ZLIB} ${SRCH_ZLIB})
	include_directories("../../3rdparty/zlib")
endif(NOT EMSCRIPTEN)
endif(ZLIB_FOUND)

if(USE_WX_WIDGETS)
if(NOT APPLE_IOS)
find_package(PNG)
endif(NOT APPLE_IOS)
if(PNG_FOUND)
	include_directories(${PNG_INCLUDE_DIRS})
	list(APPEND THIRDPARTY_LIBRARIES ${PNG_LIBRARIES})
else(PNG_FOUND)
	file(GLOB SRCC_LIBPNG "../../3rdparty/libpng/*.c")
	file(GLOB SRCH_LIBPNG "../../3rdparty/libpng/*.h")
	list(APPEND SRCC ${SRCC_LIBPNG})
	list(APPEND SRCH ${SRCH_LIBPNG})
	source_group("3rdparty\\libpng" FILES ${SRCC_LIBPNG} ${SRCH_LIBPNG})
	include_directories("../../3rdparty/libpng")
endif(PNG_FOUND)
endif(USE_WX_WIDGETS)

if(USE_SYS_LIBS AND UNIX AND NOT APPLE)
	# Linux packaging (e.g. .deb) prefers system libs over vendored sources.
	include(FindPkgConfig)
	if(PKG_CONFIG_FOUND)
		pkg_check_modules(MINIZIP QUIET minizip)
	endif()
	if(MINIZIP_FOUND)
		include_directories(${MINIZIP_INCLUDE_DIRS})
		link_directories(${MINIZIP_LIBRARY_DIRS})
		list(APPEND THIRDPARTY_LIBRARIES ${MINIZIP_LIBRARIES})
	else()
		find_library(MINIZIP_LIB NAMES minizip PATH_SUFFIXES x86_64-linux-gnu aarch64-linux-gnu)
		find_path(MINIZIP_INCLUDE_DIR NAMES unzip.h PATH_SUFFIXES minizip)
		if(MINIZIP_LIB AND MINIZIP_INCLUDE_DIR)
			include_directories(${MINIZIP_INCLUDE_DIR})
			list(APPEND THIRDPARTY_LIBRARIES ${MINIZIP_LIB})
		else()
			message(FATAL_ERROR "USE_SYS_LIBS=ON: system minizip not found (install libminizip-dev), or set USE_SYS_LIBS=OFF to use the bundled copy")
		endif()
	endif()

	# Debian/Ubuntu's libtinyxml2-dev does not ship a CMake config file
	# (only headers + tinyxml2.pc) - CONFIG mode would fail here, so go
	# through pkg-config first, same as minizip above.
	if(PKG_CONFIG_FOUND)
		pkg_check_modules(TINYXML2 QUIET tinyxml2)
	endif()
	if(TINYXML2_FOUND)
		include_directories(${TINYXML2_INCLUDE_DIRS})
		link_directories(${TINYXML2_LIBRARY_DIRS})
		list(APPEND THIRDPARTY_LIBRARIES ${TINYXML2_LIBRARIES})
	else()
		find_library(TINYXML2_LIB NAMES tinyxml2 PATH_SUFFIXES x86_64-linux-gnu aarch64-linux-gnu)
		find_path(TINYXML2_INCLUDE_DIR NAMES tinyxml2.h)
		if(TINYXML2_LIB AND TINYXML2_INCLUDE_DIR)
			include_directories(${TINYXML2_INCLUDE_DIR})
			list(APPEND THIRDPARTY_LIBRARIES ${TINYXML2_LIB})
		else()
			message(FATAL_ERROR "USE_SYS_LIBS=ON: system tinyxml2 not found (install libtinyxml2-dev), or set USE_SYS_LIBS=OFF to use the bundled copy")
		endif()
	endif()
else()
	file(GLOB SRCC_MINIZIP "../../3rdparty/minizip/*.c")
	file(GLOB SRCH_MINIZIP "../../3rdparty/minizip/*.h")
	list(APPEND SRCC ${SRCC_MINIZIP})
	list(APPEND SRCH ${SRCH_MINIZIP})
	source_group("3rdparty\\minizip" FILES ${SRCC_MINIZIP} ${SRCH_MINIZIP})
	include_directories("../../3rdparty/minizip")

	file(GLOB SRCCXX_TINYXML2 "../../3rdparty/tinyxml2/*.cpp")
	file(GLOB SRCH_TINYXML2 "../../3rdparty/tinyxml2/*.h")
	list(APPEND SRCCXX ${SRCCXX_TINYXML2})
	list(APPEND SRCH ${SRCH_TINYXML2})
	source_group("3rdparty\\tinyxml2" FILES ${SRCCXX_TINYXML2} ${SRCH_TINYXML2})
	include_directories("../../3rdparty/tinyxml2")
endif()

if(USE_WEB)
file(GLOB SRCH_JSON "../../3rdparty/json/*.hpp")
list(APPEND SRCH ${SRCH_JSON})
source_group("3rdparty\\json" FILES ${SRCH_JSON})
include_directories("../../3rdparty/json")
endif()

#platform
file(GLOB SRCCXX_PLATFORM "../../platform/*.cpp")
file(GLOB SRCH_PLATFORM "../../platform/*.h")
list(APPEND SRCCXX ${SRCCXX_PLATFORM})
list(APPEND SRCH ${SRCH_PLATFORM})
source_group("platform" FILES ${SRCCXX_PLATFORM} ${SRCH_PLATFORM})

if(USE_WX_WIDGETS OR APPLE_IOS)

#Open AL
if(WIN32 AND USE_WX_WIDGETS)
	#Build OpenAL Soft from source (bundled submodule) as a static library,
	#matching wxWidgets/GLEW/SDL2 all being statically linked for this
	#variant - the official kcat/openal-soft "-bin" release is DLL-only,
	#there is no prebuilt static download.
	set(LIBTYPE "STATIC" CACHE STRING "" FORCE)
	set(ALSOFT_DLOPEN OFF CACHE BOOL "" FORCE)
	set(ALSOFT_UTILS OFF CACHE BOOL "" FORCE)
	set(ALSOFT_EXAMPLES OFF CACHE BOOL "" FORCE)
	set(ALSOFT_TESTS OFF CACHE BOOL "" FORCE)
	#Size trimming: HRTF data (3D headphone positioning) and legacy EAX are
	#both unused by this emulator's simple mono/stereo output, but
	#ALSOFT_EMBED_HRTF_DATA defaults ON and bakes .mhr HRTF tables straight
	#into the static lib ("increases library footprint" per its own
	#description), and ALSOFT_EAX defaults ON specifically on Windows.
	set(ALSOFT_EMBED_HRTF_DATA OFF CACHE BOOL "" FORCE)
	set(ALSOFT_EAX OFF CACHE BOOL "" FORCE)
	#DirectSound is redundant with WASAPI (available since Vista, and this
	#project already targets Windows 7+) - disabling it also drops the
	#dsound.lib dependency below.
	set(ALSOFT_BACKEND_DSOUND OFF CACHE BOOL "" FORCE)
	set(ALSOFT_INSTALL OFF CACHE BOOL "" FORCE)
	set(ALSOFT_INSTALL_CONFIG OFF CACHE BOOL "" FORCE)
	set(ALSOFT_INSTALL_HRTF_DATA OFF CACHE BOOL "" FORCE)
	set(ALSOFT_INSTALL_AMBDEC_PRESETS OFF CACHE BOOL "" FORCE)
	set(ALSOFT_INSTALL_EXAMPLES OFF CACHE BOOL "" FORCE)
	set(ALSOFT_INSTALL_UTILS OFF CACHE BOOL "" FORCE)
	add_subdirectory("../../3rdparty/openal-soft" "openal-soft")
	include_directories("../../3rdparty/openal-soft/include")
	#al.h/alc.h decorate every symbol with __declspec(dllimport) unless
	#told the library is static - same idea as SDL_STATIC_LIB above.
	add_definitions(-DAL_LIBTYPE_STATIC -DALC_LIBTYPE_STATIC)
	if(TARGET OpenAL::OpenAL)
		list(APPEND THIRDPARTY_LIBRARIES OpenAL::OpenAL)
	else()
		list(APPEND THIRDPARTY_LIBRARIES OpenAL)
	endif()
else()
	find_package(OpenAL REQUIRED)
	include_directories("${OPENAL_INCLUDE_DIR}")
	list(APPEND THIRDPARTY_LIBRARIES ${OPENAL_LIBRARY})
endif(WIN32 AND USE_WX_WIDGETS)
file(GLOB SRCCXX_PLATFORM_OPENAL "../../platform/oal/*.cpp")
list(APPEND SRCCXX ${SRCCXX_PLATFORM_OPENAL})
source_group("platform\\oal" FILES ${SRCCXX_PLATFORM_OPENAL})

endif(USE_WX_WIDGETS OR APPLE_IOS)

if(NOT ANDROID AND (USE_SDL OR USE_SDL2 OR APPLE_IOS OR USE_HAIKU))

file(GLOB SRCCXX_UI "../../ui/*.cpp")
file(GLOB SRCH_UI "../../ui/*.h")
list(APPEND SRCCXX ${SRCCXX_UI})
list(APPEND SRCH ${SRCH_UI})
source_group("ui" FILES ${SRCCXX_UI} ${SRCH_UI})

file(GLOB SRCCXX_PLATFORM_CUSTOM_UI "../../platform/custom_ui/*.cpp")
file(GLOB SRCH_PLATFORM_CUSTOM_UI "../../platform/custom_ui/*.h")
list(APPEND SRCCXX ${SRCCXX_PLATFORM_CUSTOM_UI})
list(APPEND SRCH ${SRCH_PLATFORM_CUSTOM_UI})
source_group("platform\\custom_ui" FILES ${SRCCXX_PLATFORM_CUSTOM_UI} ${SRCH_PLATFORM_CUSTOM_UI})

if(USE_WEB)
file(GLOB SRCCXX_PLATFORM_WEB "../../platform/web/*.cpp")
file(GLOB SRCH_PLATFORM_WEB "../../platform/web/*.h")
list(APPEND SRCCXX ${SRCCXX_PLATFORM_WEB})
list(APPEND SRCH ${SRCH_PLATFORM_WEB})
source_group("platform\\web" FILES ${SRCCXX_PLATFORM_WEB} ${SRCH_PLATFORM_WEB})
if(NOT MSVC)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -std=gnu++11")
endif(NOT MSVC)
endif(USE_WEB)

endif(NOT ANDROID AND (USE_SDL OR USE_SDL2 OR APPLE_IOS OR USE_HAIKU))

if(USE_SDL2 OR APPLE_IOS OR ANDROID)

file(GLOB SRCCXX_PLATFORM_GLES2 "../../platform/gles2/*.cpp")
file(GLOB SRCH_PLATFORM_GLES2 "../../platform/gles2/*.h")
list(APPEND SRCCXX ${SRCCXX_PLATFORM_GLES2})
list(APPEND SRCH ${SRCH_PLATFORM_GLES2})
source_group("platform\\gles2" FILES ${SRCCXX_PLATFORM_GLES2} ${SRCH_PLATFORM_GLES2})

endif(USE_SDL2 OR APPLE_IOS OR ANDROID)

macro(add_platform_io_stuff)
if(WIN32)
file(GLOB SRCCXX_PLATFORM_WINDOWS "../../platform/win/*.cpp")
file(GLOB SRCH_PLATFORM_WINDOWS "../../platform/win/*.h")
list(APPEND SRCCXX ${SRCCXX_PLATFORM_WINDOWS})
list(APPEND SRCH ${SRCH_PLATFORM_WINDOWS})
source_group("platform\\windows" FILES ${SRCCXX_PLATFORM_WINDOWS} ${SRCH_PLATFORM_WINDOWS})
add_definitions(-D_WINAPI)
elseif(UNIX OR NINTENDO_SWITCH)
file(GLOB SRCCXX_PLATFORM_LINUX "../../platform/linux/*.cpp")
file(GLOB SRCH_PLATFORM_LINUX "../../platform/linux/*.h")
list(APPEND SRCCXX ${SRCCXX_PLATFORM_LINUX})
list(APPEND SRCH ${SRCH_PLATFORM_LINUX})
source_group("platform\\linux" FILES ${SRCCXX_PLATFORM_LINUX} ${SRCH_PLATFORM_LINUX})
add_definitions(-D_POSIX)
endif(WIN32)
endmacro()

if(APPLE_IOS)

set(PROJECT UnrealSpeccyPortable)

find_library(OPENGLES_FRAMEWORK OpenGLES)
find_library(COREGRAPHICS_FRAMEWORK CoreGraphics)
find_library(UIKIT_FRAMEWORK UIKit)
find_library(GLKIT_FRAMEWORK GLKit)

file(GLOB SRCCXX_PLATFORM_IOS "../../platform/ios/*.cpp")
file(GLOB SRCMM_PLATFORM_IOS "../../platform/ios/*.mm")
file(GLOB SRCH_PLATFORM_IOS "../../platform/ios/*.h")
list(APPEND SRCCXX ${SRCCXX_PLATFORM_IOS})
list(APPEND SRCMM ${SRCMM_PLATFORM_IOS})
list(APPEND SRCH ${SRCH_PLATFORM_IOS})
source_group("platform\\ios" FILES ${SRCCXX_PLATFORM_IOS} ${SRCMM_PLATFORM_IOS} ${SRCH_PLATFORM_IOS})

file(GLOB SRCCXX_PLATFORM_TOUCH_UI "../../platform/touch_ui/*.cpp")
file(GLOB SRCH_PLATFORM_TOUCH_UI "../../platform/touch_ui/*.h")
list(APPEND SRCCXX ${SRCCXX_PLATFORM_TOUCH_UI})
list(APPEND SRCH ${SRCH_PLATFORM_TOUCH_UI})
source_group("platform\\touch_ui" FILES ${SRCCXX_PLATFORM_TOUCH_UI} ${SRCH_PLATFORM_TOUCH_UI})

add_definitions(-DUSE_WEB -DUSE_CONFIG -DUSE_ZIP -DUSE_OAL -D_IOS -DUSE_GLES2 -DUSE_TUI -DUSE_UI -DUI_REAL_ALPHA)

add_platform_io_stuff()

file(GLOB COPY_RESOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../ios/Resources/*)
source_group("Resources" FILES ${COPY_RESOURCES})

file(GLOB COPY_IMAGES ${CMAKE_CURRENT_SOURCE_DIR}/../ios/Images/*)
source_group("Images" FILES ${COPY_IMAGES})

file(GLOB COPY_RES_ROM ${CMAKE_CURRENT_SOURCE_DIR}/../../res/rom/*)
source_group("Resources\\rom" FILES ${COPY_RES_ROM})

file(GLOB COPY_RES_FONT ${CMAKE_CURRENT_SOURCE_DIR}/../../res/font/*)
source_group("Resources\\font" FILES ${COPY_RES_FONT})

list(APPEND SRCRES ${COPY_RESOURCES} ${COPY_IMAGES} ${COPY_RES_ROM} ${COPY_RES_FONT})

add_executable(${PROJECT} ${SRCCXX} ${SRCMM} ${SRCC} ${SRCH} ${SRCRES})
target_link_libraries(${PROJECT} ${OPENAL_LIBRARY} ${OPENGLES_FRAMEWORK} ${COREGRAPHICS_FRAMEWORK} ${UIKIT_FRAMEWORK} ${GLKIT_FRAMEWORK})
set_property(TARGET ${PROJECT} PROPERTY MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/../ios/UnrealSpeccyPortable-Info.plist")
set_target_properties(${PROJECT} PROPERTIES XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "iPhone/iPad")
set_target_properties(${PROJECT} PROPERTIES XCODE_ATTRIBUTE_COMBINE_HIDPI_IMAGES "NO")

foreach(_file ${COPY_RESOURCES})
set_source_files_properties(${_file} PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
endforeach(_file)

foreach(_file ${COPY_IMAGES})
set_source_files_properties(${_file} PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
endforeach(_file)

foreach(_file ${COPY_RES_ROM})
set_source_files_properties(${_file} PROPERTIES MACOSX_PACKAGE_LOCATION "res/rom")
endforeach(_file)

foreach(_file ${COPY_RES_FONT})
set_source_files_properties(${_file} PROPERTIES MACOSX_PACKAGE_LOCATION "res/font")
endforeach(_file)

elseif(ANDROID)

set(PROJECT usp)

find_package (oboe REQUIRED CONFIG)

file(GLOB SRCCXX_PLATFORM_ANDROID "../../platform/android/*.cpp")
file(GLOB SRCH_PLATFORM_ANDROID "../../platform/android/*.h")
list(APPEND SRCCXX ${SRCCXX_PLATFORM_ANDROID})
list(APPEND SRCH ${SRCH_PLATFORM_ANDROID})
source_group("platform\\android" FILES ${SRCCXX_PLATFORM_ANDROID} ${SRCH_PLATFORM_ANDROID})

file(GLOB SRCCXX_PLATFORM_TOUCH_UI "../../platform/touch_ui/*.cpp")
file(GLOB SRCH_PLATFORM_TOUCH_UI "../../platform/touch_ui/*.h")
list(APPEND SRCCXX ${SRCCXX_PLATFORM_TOUCH_UI})
list(APPEND SRCH ${SRCH_PLATFORM_TOUCH_UI})
source_group("platform\\touch_ui" FILES ${SRCCXX_PLATFORM_TOUCH_UI} ${SRCH_PLATFORM_TOUCH_UI})

add_definitions(-DUSE_EXTERN_RESOURCES -DUSE_CONFIG -DUSE_ZIP -D_ANDROID -DUSE_GLES2 -DUSE_TUI)

add_platform_io_stuff()

add_library(${PROJECT} SHARED ${SRCCXX} ${SRCC} ${SRCH})
target_link_libraries(${PROJECT} GLESv2 oboe::oboe)

elseif(USE_WX_WIDGETS)

#platform/wxwidgets uses std::optional and structured bindings (C++17).
#Scoped to this branch only, so other variants (SDL/SDL2/Android/...) keep
#their current compiler defaults untouched.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(APPLE)
add_definitions(-D_MAC)
elseif(UNIX)
add_definitions(-D_LINUX)
endif(APPLE)

#wxWidgets

set(wxUSE_DOC_VIEW_ARCHITECTURE 0)
set(wxUSE_HELP 0)
set(wxUSE_MS_HTML_HELP 0)
set(wxUSE_HTML 0)
set(wxUSE_WXHTML_HELP 0)
set(wxUSE_XRC 0)
set(wxUSE_XML 0)
set(wxUSE_AUI 0)
set(wxUSE_PROPGRID 0)
set(wxUSE_RIBBON 0)
set(wxUSE_STC 0)
set(wxUSE_CONSTRAINTS 0)
set(wxUSE_LOGGUI 0)
set(wxUSE_LOGWINDOW 0)
set(wxUSE_LOG_DIALOG 0)
set(wxUSE_MDI 0)
set(wxUSE_MDI_ARCHITECTURE 0)
set(wxUSE_MEDIACTRL 0)
set(wxUSE_RICHTEXT 0)
set(wxUSE_POSTSCRIPT 0)
set(wxUSE_AFM_FOR_POSTSCRIPT 0)
set(wxUSE_PRINTING_ARCHITECTURE 0)
set(wxUSE_SVG 0)
set(wxUSE_WEBVIEW OFF)

set(wxUSE_GIF 0)
set(wxUSE_PCX 0)
set(wxUSE_TGA 0)
set(wxUSE_IFF 0)
set(wxUSE_PNM 0)
set(wxUSE_XPM 0)
set(wxUSE_ICO_CUR 0)
set(wxUSE_ARTPROVIDER_TANGO 0)
set(wxUSE_DRAGIMAGE 0)
set(wxUSE_REGEX OFF)
set(wxUSE_ZLIB OFF)
set(wxUSE_EXPAT OFF)
set(wxUSE_LIBJPEG OFF)
set(wxUSE_LIBPNG OFF)
set(wxUSE_LIBTIFF OFF)
set(wxUSE_LIBWEBP OFF)
set(wxUSE_NANOSVG OFF)

set(wxUSE_URL 0)
set(wxUSE_PROTOCOL 0)
set(wxUSE_SOCKETS 0)
set(wxUSE_FS_INET 0)
set(wxUSE_WEBREQUEST 0)
set(wxUSE_DEBUGREPORT 0)
set(wxBUILD_SHARED 0)
set(wxBUILD_USE_STATIC_RUNTIME 1)
set(wxBUILD_INSTALL 0)
set(wxBUILD_STRIPPED_RELEASE 1)

if(USE_SYS_LIBS AND UNIX AND NOT APPLE)
	# Linux packaging: link against the distro's wxWidgets instead of building
	# the bundled submodule from source (much faster .deb/.rpm builds).
	find_package(wxWidgets 3.2 REQUIRED COMPONENTS core base adv aui gl)
	include(${wxWidgets_USE_FILE})
	set(WX_TARGETS ${wxWidgets_LIBRARIES})
else()
	add_subdirectory("../../3rdparty/wxWidgets" "wxWidgets")
	set(WX_TARGETS wx::core wx::base wx::adv wx::gl)
endif()

file(GLOB SRCCXX_PLATFORM_WX_WIDGETS "../../platform/wxwidgets/*.cpp")
file(GLOB SRCH_PLATFORM_WX_WIDGETS "../../platform/wxwidgets/*.h")
list(APPEND SRCCXX ${SRCCXX_PLATFORM_WX_WIDGETS})
list(APPEND SRCH ${SRCH_PLATFORM_WX_WIDGETS})
source_group("platform\\wxwidgets" FILES ${SRCCXX_PLATFORM_WX_WIDGETS} ${SRCH_PLATFORM_WX_WIDGETS})

IF(WIN32)
add_definitions(-DWX_RES)
if("${CMAKE_SIZEOF_VOID_P}" STREQUAL "8")
add_definitions(-DWX_CPU_AMD64)
else()
add_definitions(-DWX_CPU_X86)
endif()
SET(SRCRES "../win/unreal_speccy_portable.rc")
source_group("platform\\win\\res" FILES ${SRCRES})
ENDIF(WIN32)

#SDL2, used for gamepad support in the wx build (not for rendering/video).
#On Windows the official SDL2-devel-VC.zip is DLL-only (SDL2.lib is just an
#import lib for SDL2.dll - there is no prebuilt SDL2-static.lib, that's an
#SDL3-ism). For real static linking we build SDL2 from source (bundled
#submodule), same as wxWidgets/OpenAL Soft above, and use the CMake targets
#it exports (SDL2::SDL2-static / SDL2::SDL2main), which already carry the
#Windows system libs they need (winmm/imm32/version/setupapi/...) as
#transitive link dependencies - no manual -lwinmm-style list required.
#On Linux, libsdl2-dev ships a discoverable find_package() config as before.
if(WIN32 AND USE_WX_WIDGETS)
	set(SDL_SHARED OFF CACHE BOOL "" FORCE)
	set(SDL_STATIC ON CACHE BOOL "" FORCE)
	set(SDL_TEST OFF CACHE BOOL "" FORCE)
	set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
	#Size trimming: this project only uses SDL2 for gamepad/joystick input
	#(see comment above) - video/render/audio subsystems, and the D3D/GL
	#context-creation code that comes with them, are dead weight here.
	#UNVERIFIED: if the SDL2 build or gamepad init breaks with these off,
	#drop this block first and report back.
	set(SDL_VIDEO OFF CACHE BOOL "" FORCE)
	set(SDL_RENDER OFF CACHE BOOL "" FORCE)
	set(SDL_AUDIO OFF CACHE BOOL "" FORCE)
	set(SDL_SENSOR OFF CACHE BOOL "" FORCE)
	set(SDL_POWER OFF CACHE BOOL "" FORCE)
	set(SDL_JOYSTICK ON CACHE BOOL "" FORCE)
	set(SDL_HAPTIC ON CACHE BOOL "" FORCE)
	add_subdirectory("../../3rdparty/SDL2" "SDL2")
	list(APPEND THIRDPARTY_LIBRARIES SDL2::SDL2main SDL2::SDL2-static)
else()
	find_package(SDL2 REQUIRED)
	include_directories(${SDL2_INCLUDE_DIRS})
	list(APPEND THIRDPARTY_LIBRARIES ${SDL2_LIBRARIES})
endif(WIN32 AND USE_WX_WIDGETS)
add_definitions(-DUSE_SDL2_GAMEPAD)

#GLEW - not previously wired into the build; required by platform/gl.
#On Windows GLEW ships without a CMake config, and FindGLEW.cmake's internal
#cache variable names for the library path vary between CMake versions, so
#we build the imported target by hand from the paths passed explicitly via
#-DGLEW_INCLUDE_DIR / -DGLEW_LIBRARY (same approach as SDL2 above / ANGLE in
#the SDL2 job). On Linux the stock CMake FindGLEW module picks up
#libglew-dev out of the box.
if(WIN32)
add_definitions(-DGLEW_STATIC)
if(NOT GLEW_INCLUDE_DIR OR NOT GLEW_LIBRARY)
message(FATAL_ERROR "USE_WX_WIDGETS on Windows requires -DGLEW_INCLUDE_DIR and -DGLEW_LIBRARY (see windows-wx CI job / dobuild.bat)")
endif(NOT GLEW_INCLUDE_DIR OR NOT GLEW_LIBRARY)
include_directories(${GLEW_INCLUDE_DIR})
if(NOT TARGET GLEW::GLEW)
add_library(GLEW::GLEW UNKNOWN IMPORTED)
set_target_properties(GLEW::GLEW PROPERTIES
	IMPORTED_LOCATION "${GLEW_LIBRARY}"
	INTERFACE_INCLUDE_DIRECTORIES "${GLEW_INCLUDE_DIR}")
endif(NOT TARGET GLEW::GLEW)
list(APPEND THIRDPARTY_LIBRARIES GLEW::GLEW)
else(WIN32)
find_package(GLEW REQUIRED)
include_directories(${GLEW_INCLUDE_DIRS})
if(TARGET GLEW::GLEW)
	list(APPEND THIRDPARTY_LIBRARIES GLEW::GLEW)
else()
	list(APPEND THIRDPARTY_LIBRARIES ${GLEW_LIBRARIES})
endif()
endif(WIN32)

#Open GL
find_package(OpenGL REQUIRED)
if(NOT WIN32)
include_directories("${OPENGL_INCLUDE_DIR}")
endif(NOT WIN32)
file(GLOB SRCCXX_PLATFORM_OPENGL "../../platform/gl/*.cpp")
list(APPEND SRCCXX ${SRCCXX_PLATFORM_OPENGL})
source_group("platform\\gl" FILES ${SRCCXX_PLATFORM_OPENGL})

add_executable(${PROJECT} WIN32 ${SRCCXX} ${SRCC} ${SRCH} ${SRCRES})
target_link_libraries(${PROJECT} ${WX_TARGETS})
target_link_libraries(${PROJECT} ${OPENGL_LIBRARIES})

#Linux needs GLX and X11 alongside wxWidgets/OpenGL
if(UNIX AND NOT APPLE)
	find_package(X11 REQUIRED)
	find_package(OpenGL COMPONENTS OpenGL GLX)
	if(TARGET OpenGL::GLX)
		target_link_libraries(${PROJECT} OpenGL::GLX)
	endif()
	target_link_libraries(${PROJECT} ${X11_LIBRARIES})
endif()

#OpenAL Soft (built from source, WASAPI backend) needs avrt.lib (MMCSS
#thread priority) and ksuser.lib on Windows. DirectSound backend is
#disabled above (redundant with WASAPI), so dsound.lib isn't needed.
#/OPT:REF,ICF trims unreferenced code and folds identical COMDATs - safe
#size win on a fully-static binary, no functional effect either way.
if(WIN32)
	set(CMAKE_EXE_LINKER_FLAGS_DEBUG "${CMAKE_EXE_LINKER_FLAGS_DEBUG} avrt.lib ksuser.lib")
	set(CMAKE_EXE_LINKER_FLAGS_RELEASE "${CMAKE_EXE_LINKER_FLAGS_RELEASE} avrt.lib ksuser.lib /OPT:REF /OPT:ICF")
endif()

elseif(USE_HAIKU)

#Haiku
file(GLOB SRCCXX_PLATFORM_HAIKU "../../platform/haiku/*.cpp")
add_definitions(-DAPP_SIGNATURE="application/x-vnd.unreal-speccy-portable" -DUSE_HAIKU -DUSE_PNG -DUSE_UI -DUSE_CONFIG -DUSE_ZIP)
if(USE_WEB)
add_definitions(-DUSE_WEB)
endif(USE_WEB)
list(APPEND SRCCXX ${SRCCXX_PLATFORM_HAIKU})
source_group("platform\\haiku" FILES ${SRCCXX_PLATFORM_HAIKU})

add_platform_io_stuff()

add_executable(${PROJECT} WIN32 ${SRCCXX} ${SRCC} ${SRCH})
target_link_libraries(${PROJECT} -lbe -lmedia -ldevice -lgame -ltracker -llocalestub -lpng)

elseif(USE_SDL)

#SDL
find_package(SDL REQUIRED)
include_directories("${SDL_INCLUDE_DIR}")
file(GLOB SRCCXX_PLATFORM_SDL "../../platform/sdl/*.cpp")
add_definitions(-DUSE_SDL -DSDL_USE_JOYSTICK -DSDL_KEYS_COMMON -DUSE_CONFIG -DUSE_ZIP)
if(USE_WEB)
add_definitions(-DUSE_WEB)
endif(USE_WEB)
list(APPEND SRCCXX ${SRCCXX_PLATFORM_SDL})
source_group("platform\\sdl" FILES ${SRCCXX_PLATFORM_SDL})

add_platform_io_stuff()

add_executable(${PROJECT} WIN32 ${SRCCXX} ${SRCC} ${SRCH})
target_link_libraries(${PROJECT} ${SDL_LIBRARY})

elseif(USE_SDL2)

#SDL2
if(NINTENDO_SWITCH)
find_package(SDL2 REQUIRED)
find_package(OpenGL REQUIRED)
list(APPEND THIRDPARTY_LIBRARIES SDL2::SDL2 OpenGL::EGL GLESv2 CURL::libcurl)
file(GLOB SRCCXX_PLATFORM_SWITCH "../../platform/switch/*.cpp")
list(APPEND SRCCXX ${SRCCXX_PLATFORM_SWITCH})
source_group("platform\\switch" FILES ${SRCCXX_PLATFORM_SWITCH})
add_definitions(-D_SWITCH -DSDL_USE_FIXED_WINDOW -DSDL_PROFILE_FOLDER="sdmc:/switch/.usp/")
else(NINTENDO_SWITCH)
if(NOT EMSCRIPTEN AND NOT WIN32)
find_package(SDL2 REQUIRED)
endif(NOT EMSCRIPTEN AND NOT WIN32)
list(APPEND THIRDPARTY_LIBRARIES ${SDL2_LIBRARIES})
endif(NINTENDO_SWITCH)

if(UWP)
find_package(SDL2 REQUIRED)
find_package(unofficial-angle REQUIRED)
list(APPEND THIRDPARTY_LIBRARIES SDL2::SDL2 unofficial::angle::libEGL unofficial::angle::libANGLE unofficial::angle::libGLESv2 CURL::libcurl)
file(GLOB SRCCXX_PLATFORM_UWP "../uwp/*")
file(GLOB ASSETS_PLATFORM_UWP "../uwp/assets/*")
file(GLOB RES_ROM_PLATFORM_UWP "../../res/rom/*")
file(GLOB RES_FONT_PLATFORM_UWP "../../res/font/*")
list(APPEND SRCCXX ${SRCCXX_PLATFORM_UWP} ${ASSETS_PLATFORM_UWP} ${RES_ROM_PLATFORM_UWP} ${RES_FONT_PLATFORM_UWP})
set_property(SOURCE ${ASSETS_PLATFORM_UWP} PROPERTY VS_DEPLOYMENT_CONTENT 1)
set_property(SOURCE ${ASSETS_PLATFORM_UWP} PROPERTY VS_DEPLOYMENT_LOCATION "assets")
set_property(SOURCE ${RES_ROM_PLATFORM_UWP} PROPERTY VS_DEPLOYMENT_CONTENT 1)
set_property(SOURCE ${RES_ROM_PLATFORM_UWP} PROPERTY VS_DEPLOYMENT_LOCATION "res/rom")
set_property(SOURCE ${RES_FONT_PLATFORM_UWP} PROPERTY VS_DEPLOYMENT_CONTENT 1)
set_property(SOURCE ${RES_FONT_PLATFORM_UWP} PROPERTY VS_DEPLOYMENT_LOCATION "res/font")
set_source_files_properties(../uwp/SDL_winrt_main_NonXAML.cpp PROPERTIES COMPILE_FLAGS /ZW)
set(CMAKE_EXE_LINKER_FLAGS_DEBUG "${CMAKE_EXE_LINKER_FLAGS_DEBUG} /nodefaultlib:vccorlibd /nodefaultlib:msvcrtd vccorlibd.lib msvcrtd.lib")
set(CMAKE_EXE_LINKER_FLAGS_RELEASE "${CMAKE_EXE_LINKER_FLAGS_RELEASE} /nodefaultlib:vccorlib /nodefaultlib:msvcrt vccorlib.lib msvcrt.lib")
source_group("platform\\uwp" FILES ${SRCCXX_PLATFORM_UWP})
source_group("platform\\uwp\\assets" FILES ${ASSETS_PLATFORM_UWP})
source_group("platform\\uwp\\res\\rom" FILES ${RES_ROM_PLATFORM_UWP})
source_group("platform\\uwp\\res\\font" FILES ${RES_FONT_PLATFORM_UWP})
add_definitions(-D_UWP -DSDL_USE_PREF_PATH)
set(DEPLOY_LIB_PATH "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}")
file(GLOB LIB_PLATFORM_UWP "${DEPLOY_LIB_PATH}/bin/*.dll")
file(GLOB LIB_DBG_PLATFORM_UWP "${DEPLOY_LIB_PATH}/debug/bin/*.dll")
list(APPEND SRCCXX ${LIB_PLATFORM_UWP} ${LIB_DBG_PLATFORM_UWP})
set_property(SOURCE ${LIB_PLATFORM_UWP} PROPERTY VS_DEPLOYMENT_CONTENT $<NOT:$<CONFIG:Debug>>)
set_property(SOURCE ${LIB_PLATFORM_UWP} PROPERTY VS_DEPLOYMENT_LOCATION ".")
set_property(SOURCE ${LIB_DBG_PLATFORM_UWP} PROPERTY VS_DEPLOYMENT_CONTENT $<CONFIG:Debug>)
set_property(SOURCE ${LIB_DBG_PLATFORM_UWP} PROPERTY VS_DEPLOYMENT_LOCATION ".")
source_group("platform\\uwp\\lib" FILES ${LIB_PLATFORM_UWP})
source_group("platform\\uwp\\lib\\dbg" FILES ${LIB_DBG_PLATFORM_UWP})
endif(UWP)

if(WIN32)
set(OPENGLES2_INCLUDE_DIR "${ANGLE_INCLUDE_DIR}")
add_definitions(-DGL_GLEXT_PROTOTYPES)
list(APPEND THIRDPARTY_LIBRARIES ${ANGLE_LIBRARY})
if(MINGW)
set(SDL2_LINK_FLAGS "-s -static-libgcc -Wl,-Bstatic -lstdc++ -lpthread")
endif(MINGW)
if(NOT UWP)
SET(SRCRES "../win/unreal_speccy_portable.rc")
source_group("platform\\win\\res" FILES ${SRCRES})
endif(NOT UWP)
endif(WIN32)

if(UNIX)
add_definitions(-D_LINUX)
set(CMAKE_MODULE_PATH ${PROJECT_SOURCE_DIR})
if(NOT EMSCRIPTEN)
find_package(OpenGLES2 REQUIRED)
list(APPEND THIRDPARTY_LIBRARIES ${OPENGLES2_LIBRARIES})
endif(NOT EMSCRIPTEN)
endif(UNIX)

if(NOT EMSCRIPTEN AND NOT UWP AND NOT NINTENDO_SWITCH)
include_directories("${OPENGLES2_INCLUDE_DIR}")
include_directories("${SDL2_INCLUDE_DIRS}")
endif(NOT EMSCRIPTEN AND NOT UWP AND NOT NINTENDO_SWITCH)
file(GLOB SRCCXX_PLATFORM_SDL2 "../../platform/sdl2/*.cpp")
list(APPEND SRCCXX ${SRCCXX_PLATFORM_SDL2})
source_group("platform\\sdl2" FILES ${SRCCXX_PLATFORM_SDL2})

add_definitions(-DUSE_SDL2 -DSDL_USE_JOYSTICK -DSDL_USE_MOUSE -DUSE_CONFIG -DUSE_ZIP -DUSE_GLES2 -DUSE_UI -DUI_REAL_ALPHA)
if(USE_WEB AND NOT EMSCRIPTEN)
add_definitions(-DUSE_WEB)
endif(USE_WEB AND NOT EMSCRIPTEN)

if(EMSCRIPTEN)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -sUSE_SDL=2 -sUSE_ZLIB=1")
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -sUSE_ZLIB=1")
add_definitions(-DSDL_NO_MAIN -DUSE_EMSCRIPTEN -DSDL_PROFILE_FOLDER="/cache/")
file(GLOB SRCCXX_PLATFORM_EMSCRIPTEN "../../platform/emscripten/*.cpp")
list(APPEND SRCCXX ${SRCCXX_PLATFORM_EMSCRIPTEN})
source_group("platform\\emscripten" FILES ${SRCCXX_PLATFORM_EMSCRIPTEN})
set(CMAKE_EXECUTABLE_SUFFIX ".html")
set(EMSCRIPTEN_LINK_FLAGS "--preload-file ../../../res/@res/ -sUSE_SDL=2 -sUSE_ZLIB=1 -sALLOW_MEMORY_GROWTH=1 -sEXPORTED_RUNTIME_METHODS=ccall,cwrap -lidbfs.js")
set(CMAKE_EXE_LINKER_FLAGS ${CMAKE_EXE_LINKER_FLAGS} ${EMSCRIPTEN_LINK_FLAGS})
endif(EMSCRIPTEN)

add_platform_io_stuff()

if(APPLE)

set(PROJECT UnrealSpeccyPortable)
add_definitions(-D_MAC)

file(GLOB SRCCXX_PLATFORM_MAC "../../platform/mac/*.cpp")
list(APPEND SRCCXX ${SRCCXX_PLATFORM_MAC})
source_group("platform\\mac" FILES ${SRCCXX_PLATFORM_MAC})

file(GLOB COPY_RESOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../mac/*.icns)
source_group("Resources" FILES ${COPY_RESOURCES})

file(GLOB COPY_RES_ROM ${CMAKE_CURRENT_SOURCE_DIR}/../../res/rom/*)
source_group("Resources\\rom" FILES ${COPY_RES_ROM})

file(GLOB COPY_RES_FONT ${CMAKE_CURRENT_SOURCE_DIR}/../../res/font/*)
source_group("Resources\\font" FILES ${COPY_RES_FONT})

list(APPEND SRCRES ${COPY_RESOURCES} ${COPY_RES_ROM} ${COPY_RES_FONT})

endif(APPLE)

add_executable(${PROJECT} WIN32 MACOSX_BUNDLE ${SRCCXX} ${SRCC} ${SRCH} ${SRCRES})
target_link_libraries(${PROJECT} ${SDL2_LINK_FLAGS})

if(APPLE)

set_property(TARGET ${PROJECT} PROPERTY MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/../mac/UnrealSpeccyPortable-Info.plist")

foreach(_file ${COPY_RESOURCES})
set_source_files_properties(${_file} PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
endforeach(_file)

foreach(_file ${COPY_RES_ROM})
set_source_files_properties(${_file} PROPERTIES MACOSX_PACKAGE_LOCATION "Resources/res/rom")
endforeach(_file)

foreach(_file ${COPY_RES_FONT})
set_source_files_properties(${_file} PROPERTIES MACOSX_PACKAGE_LOCATION "Resources/res/font")
endforeach(_file)

endif(APPLE)

elseif(USE_SDL2_DESKTOP)

#SDL2 + desktop OpenGL + Dear ImGui ("sdl2_desktop").
#Not to be confused with USE_SDL2 above (GLES2, aimed at Windows/ANGLE,
#UWP, Emscripten): this is a new platform for classic desktop Linux/
#Windows/macOS, reusing platform/gl (the same desktop GL renderer
#USE_WX_WIDGETS uses - gigascreen/scanlines/PAL effects) for
#video, and platform/sdl2/sdl2_{keys,mouse,joystick,audio}.cpp as-is for
#input/audio. Everything (event polling, emulator tick, video+UI render)
#runs on a single thread (bar the tiny OS-theme poller on Linux, see
#ThemeWatcher in sdl2_desktop_imgui.cpp) - see platform/sdl2_desktop/*.cpp.

if(WIN32 AND USE_SDL2_DESKTOP)
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
    add_subdirectory("../../3rdparty/SDL2" "SDL2")
    list(APPEND THIRDPARTY_LIBRARIES SDL2::SDL2main SDL2::SDL2-static)
else()
    find_package(SDL2 REQUIRED)
    include_directories(${SDL2_INCLUDE_DIRS})
    list(APPEND THIRDPARTY_LIBRARIES ${SDL2_LIBRARIES})
endif(WIN32 AND USE_SDL2_DESKTOP)

if(APPLE)
add_definitions(-D_MAC)
elseif(UNIX)
add_definitions(-D_LINUX)
elseif(WIN32)
add_definitions(-D_WINAPI)
endif()

#Same icon resource platform/wxwidgets' Windows build embeds (see
#platform/sdl2_desktop/sdl2_desktop_video.cpp's InitVideo(), which pulls it
#back out via ExtractIconExA() for the window/system-menu/taskbar icon).
#The icon stays shared in build/win, but this platform embeds it through its
#own .rc: the manifest that goes with it declares Windows 7 as the minimum OS
#(WINDOWS_TARGET_WIN7 above), which is this platform's business, not the other
#Windows platforms'. Hence platform/sdl2_desktop/sdl2_desktop.rc +
#platform/sdl2_desktop/sdl2_desktop.manifest instead of the shared
#build/win/unreal_speccy_portable.rc + build/win/style.manifest.
IF(WIN32)
SET(SRCRES "../../platform/sdl2_desktop/sdl2_desktop.rc")
source_group("platform\\sdl2_desktop" FILES ${SRCRES})
ENDIF(WIN32)

#GLEW + desktop OpenGL - same pattern as USE_WX_WIDGETS above.
if(WIN32)
add_definitions(-DGLEW_STATIC)
if(NOT GLEW_INCLUDE_DIR OR NOT GLEW_LIBRARY)
message(FATAL_ERROR "USE_SDL2_DESKTOP on Windows requires -DGLEW_INCLUDE_DIR and -DGLEW_LIBRARY (see the USE_WX_WIDGETS Windows job for the pattern)")
endif(NOT GLEW_INCLUDE_DIR OR NOT GLEW_LIBRARY)
include_directories(${GLEW_INCLUDE_DIR})
if(NOT TARGET GLEW::GLEW)
add_library(GLEW::GLEW UNKNOWN IMPORTED)
set_target_properties(GLEW::GLEW PROPERTIES
	IMPORTED_LOCATION "${GLEW_LIBRARY}"
	INTERFACE_INCLUDE_DIRECTORIES "${GLEW_INCLUDE_DIR}")
endif(NOT TARGET GLEW::GLEW)
list(APPEND THIRDPARTY_LIBRARIES GLEW::GLEW)
else(WIN32)
find_package(GLEW REQUIRED)
include_directories(${GLEW_INCLUDE_DIRS})
if(TARGET GLEW::GLEW)
list(APPEND THIRDPARTY_LIBRARIES GLEW::GLEW)
else()
list(APPEND THIRDPARTY_LIBRARIES ${GLEW_LIBRARIES})
endif()
endif(WIN32)

find_package(OpenGL REQUIRED)
if(NOT WIN32)
include_directories("${OPENGL_INCLUDE_DIR}")
endif(NOT WIN32)
list(APPEND THIRDPARTY_LIBRARIES ${OPENGL_LIBRARIES})

file(GLOB SRCCXX_PLATFORM_OPENGL "../../platform/gl/*.cpp")
list(APPEND SRCCXX ${SRCCXX_PLATFORM_OPENGL})
source_group("platform\\gl" FILES ${SRCCXX_PLATFORM_OPENGL})

#Dear ImGui (bundled submodule, see .gitmodules) + its official SDL2/OpenGL3
#backends - no custom RenderInterface/SystemInterface needed.
file(GLOB SRCCXX_IMGUI "../../3rdparty/imgui/*.cpp")
file(GLOB SRCH_IMGUI "../../3rdparty/imgui/*.h")
list(APPEND SRCCXX ${SRCCXX_IMGUI})
list(APPEND SRCH ${SRCH_IMGUI})
source_group("platform\\imgui" FILES ${SRCCXX_IMGUI} ${SRCH_IMGUI})
include_directories("../../3rdparty/imgui")
include_directories("../../3rdparty/imgui/backends")

set(SRCCXX_IMGUI_BACKENDS
	"../../3rdparty/imgui/backends/imgui_impl_sdl2.cpp"
	"../../3rdparty/imgui/backends/imgui_impl_opengl3.cpp")
set(SRCH_IMGUI_BACKENDS
	"../../3rdparty/imgui/backends/imgui_impl_sdl2.h"
	"../../3rdparty/imgui/backends/imgui_impl_opengl3.h")
list(APPEND SRCCXX ${SRCCXX_IMGUI_BACKENDS})
list(APPEND SRCH ${SRCH_IMGUI_BACKENDS})
source_group("platform\\imgui\\backends" FILES ${SRCCXX_IMGUI_BACKENDS} ${SRCH_IMGUI_BACKENDS})

#This platform's own files (main loop, video, ImGui menu/glue).
file(GLOB SRCCXX_PLATFORM_SDL2_DESKTOP "../../platform/sdl2_desktop/*.cpp")
list(APPEND SRCCXX ${SRCCXX_PLATFORM_SDL2_DESKTOP})
source_group("platform\\sdl2_desktop" FILES ${SRCCXX_PLATFORM_SDL2_DESKTOP})

#Reused as-is from platform/sdl2/: keyboard, mouse, gamepad, audio.
#Deliberately NOT globbing the whole directory - sdl2.cpp/sdl2_video.cpp/
#sdl2_imgui.cpp there are the GLES2 platform's own main/video/ImGui files,
#replaced here by platform/sdl2_desktop/'s versions.
#Reused as-is from platform/sdl2/: mouse (Kempston grab) and audio.
#sdl2_keys.cpp and sdl2_joystick.cpp are NOT reused - see
#platform/sdl2_desktop/sdl2_desktop_keys.cpp and sdl2_desktop_gamepad.*'s
#file comments for why (different, incompatible shortcut/gamepad schemes
#from the wx GUI this platform reproduces).
set(SRCCXX_PLATFORM_SDL2_REUSED
	"../../platform/sdl2/sdl2_mouse.cpp"
	"../../platform/sdl2/sdl2_audio.cpp")
list(APPEND SRCCXX ${SRCCXX_PLATFORM_SDL2_REUSED})
source_group("platform\\sdl2" FILES ${SRCCXX_PLATFORM_SDL2_REUSED})

add_definitions(-DUSE_SDL2 -DUSE_SDL2_DESKTOP -DSDL_USE_JOYSTICK -DSDL_USE_MOUSE -DUSE_CONFIG -DUSE_ZIP -DUSE_GL)

add_platform_io_stuff()

add_executable(${PROJECT} WIN32 ${SRCCXX} ${SRCC} ${SRCH} ${SRCRES})
set_target_properties(${PROJECT} PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)

#Windows: every path in this program is UTF-8, and Windows 7 has no UTF-8 code page for the
#narrow C runtime functions - see platform/sdl2_desktop/sdl2_desktop_winutf8.h. The emulation
#core and the third-party sources stay as they are: fopen()/fopen_s() are redirected for the
#whole target by a force-included header, CreateDirectoryA() (the MkDir() of platform/win) in
#that one file by another.
if(WIN32)
	set(USP_WINUTF8_H "${CMAKE_CURRENT_SOURCE_DIR}/../../platform/sdl2_desktop/sdl2_desktop_winutf8.h")
	set(USP_WINUTF8_MKDIR_H "${CMAKE_CURRENT_SOURCE_DIR}/../../platform/sdl2_desktop/sdl2_desktop_winutf8_mkdir.h")
	if(MSVC)
		target_compile_options(${PROJECT} PRIVATE "/FI${USP_WINUTF8_H}")
		set_source_files_properties("../../platform/win/io_select_win.cpp" PROPERTIES COMPILE_OPTIONS "/FI${USP_WINUTF8_MKDIR_H}")
	else()
		target_compile_options(${PROJECT} PRIVATE -include "${USP_WINUTF8_H}")
		set_source_files_properties("../../platform/win/io_select_win.cpp" PROPERTIES COMPILE_OPTIONS "-include;${USP_WINUTF8_MKDIR_H}")
	endif(MSVC)
endif(WIN32)

#Platform-owned data: the localization files (res/lang/*.xml - see
#sdl2_desktop_i18n.h) and the ImGui UI's TTF (res/font/Roboto-Regular.ttf -
#see LoadFont() in sdl2_desktop_imgui.cpp) are specific to this platform's
#ImGui UI, so unlike res/rom they do NOT live in the shared top-level res/
#tree (other platforms - iOS, Android, UWP, the wx GUI - don't read them at
#runtime and shouldn't ship them). Their tracked source locations are
#platform/sdl2_desktop/lang/ and platform/sdl2_desktop/font/.
#
#This copies them into res/lang/ and res/font/ next to the *built binary* -
#the TARGET_FILE_DIR of this target, its own output directory - rather than
#anywhere under the shared source tree. That's a deliberate difference
#from res/rom, which does sit in the shared top-level res/ and is found via
#a plain cwd-relative "res/rom": an earlier version of this put res/lang
#too, and that broke in practice, twice - once as a packaged wx/plain-SDL2
#build silently bundling a leftover res/lang from an earlier sdl2_desktop
#package built from the same checkout, and once as a plain (non-package)
#build/cmake/dobuild.bat wx still finding res/lang sitting in the repo
#root afterwards, left over from a plain dobuild.bat run before it -
#because nothing about a wx build ever has a reason to clean up a
#directory that conceptually belongs to a completely different platform.
#Keeping res/lang entirely inside *this* target's own build output
#directory makes both failure modes structurally impossible rather than
#something to keep patching at whichever new spot it turns up: there is
#no shared location left for it to leak through, under any build
#invocation, packaged or not. sdl2_desktop_i18n.cpp resolves the matching
#runtime path itself, via SDL_GetBasePath() (the directory the running
#binary actually lives in) rather than assuming cwd - see its own comment.
add_custom_target(sdl2_desktop_resources ALL
	COMMAND ${CMAKE_COMMAND} -E copy_directory
		"${CMAKE_CURRENT_SOURCE_DIR}/../../platform/sdl2_desktop/lang"
		"$<TARGET_FILE_DIR:${PROJECT}>/res/lang"
	COMMAND ${CMAKE_COMMAND} -E copy_directory
		"${CMAKE_CURRENT_SOURCE_DIR}/../../platform/sdl2_desktop/font"
		"$<TARGET_FILE_DIR:${PROJECT}>/res/font"
	COMMENT "Copying sdl2_desktop localization and font files next to the built binary")
#No add_dependencies(${PROJECT} sdl2_desktop_resources) here, deliberately: the
#$<TARGET_FILE_DIR:${PROJECT}> generator expression above already makes
#sdl2_desktop_resources implicitly depend on ${PROJECT} (CMake needs to know
#where ${PROJECT} will end up before it can evaluate that path), so
#adding the reverse edge as well would be a cycle - confirmed the hard
#way: CMake's Generate step fails outright ("strongly connected
#component") rather than quietly picking one order. The implicit edge
#alone is sufficient and actually gives the ordering this needs for free:
#since sdl2_desktop_resources is ALL, a plain `cmake --build .` builds it
#regardless, and because it depends on ${PROJECT}, it always runs after
#${PROJECT} is fully linked - there's no real ordering requirement in the
#other direction to lose (these are static XML files, nothing ${PROJECT}
#itself needs present to compile or link).

#Packaged (CPack/MSI, and the Linux/Fedora sdl2_desktop packages) go
#through install() instead of the build output directory above - sourced
#the same way, straight from platform/sdl2_desktop/lang/ and
#platform/sdl2_desktop/font/, so none of them
#depend on (or touch) the shared res/ install() a few hundred lines down
#at all, which is what makes that one safe to leave as a plain,
#unmodified install(DIRECTORY "../../res" ...): there is nothing
#res/lang-shaped for it, or any of the *other* platforms' own packaging
#scripts (Linux .deb/.rpm for wx and plain SDL2, Flatpak, the Emscripten
#--preload-file) to ever pick up by accident, packaged or not, any
#platform - none of them see res/lang because it never exists anywhere
#under the shared source tree in the first place, not because each of
#them was individually taught to skip it. Windows-only here, matching
#that shared install() block's own WIN32 gating; the Linux/Fedora
#sdl2_desktop packages have their own equivalent install line in their
#own debian/rules and .spec files (build/install/linux-sdl2-desktop,
#build/install/fedora-sdl2-desktop) since dh/rpmbuild don't go through
#this CMakeLists.txt's own install() at all. Nintendo Switch's ROMFS
#needs its own separate link for the same reason too (see ROMFS_DIR
#below). The Flatpak manifest does NOT need one: it builds -DUSE_SDL2=ON
#(the plain GLES2/touch-UI platform), not -DUSE_SDL2_DESKTOP - a
#different codebase that never reads res/lang at all, so there is
#nothing for it to package here regardless of what ends up in res/. That
#looks like it might itself be an oversight - worth checking with
#whoever owns that manifest whether it's meant to package this platform
#instead - but is not something to guess about and change unprompted.
if(WIN32)
install(DIRECTORY "../../platform/sdl2_desktop/lang" DESTINATION "res")
install(DIRECTORY "../../platform/sdl2_desktop/font" DESTINATION "res")
endif(WIN32)

#GCC < 9 ships std::filesystem in a separate library instead of libstdc++ proper.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 9)
target_link_libraries(${PROJECT} stdc++fs)
endif()

if(UNIX AND NOT APPLE)
find_package(Threads REQUIRED) #std::thread (ThemeWatcher in sdl2_desktop_imgui.cpp); needs -pthread before glibc 2.34
target_link_libraries(${PROJECT} Threads::Threads)
find_package(X11 REQUIRED)
find_package(OpenGL COMPONENTS OpenGL GLX)
if(TARGET OpenGL::GLX)
target_link_libraries(${PROJECT} OpenGL::GLX)
endif()
target_link_libraries(${PROJECT} ${X11_LIBRARIES})
endif()

if(NINTENDO_SWITCH)
set(ROMFS_DIR ${CMAKE_BINARY_DIR}/romfs)
file(MAKE_DIRECTORY ${ROMFS_DIR}/res)

if(CMAKE_VERSION VERSION_LESS 3.14)
	message(FATAL_ERROR "Nintendo Switch build requires CMake >= 3.14 (file(CREATE_LINK) is used for the ROMFS res/ links); found ${CMAKE_VERSION}.")
endif()

#SYMBOLIC alone isn't portable enough to rely on unguarded - see
#COPY_ON_ERROR/RESULT on both loops below:
# - Creating an actual OS symlink needs a filesystem that supports them
#   and (on Windows specifically) either Developer Mode (10 1703+/11) or
#   an elevated/Administrator process - devkitPro's Switch toolchain is
#   commonly run on Windows via MSYS2 without either, so this is a live
#   risk here, not a theoretical one. This is a different thing from
#   git's own core.symlinks setting: nothing here is a symlink *tracked
#   in the repository* (res/ is real files, not a checked-in symlink), so
#   core.symlinks itself doesn't control this call - but a machine
#   configured with core.symlinks=false usually has that setting *because*
#   it can't create OS symlinks at all, which is precisely the same
#   underlying limitation that would make file(CREATE_LINK) fail here.
# - Network shares and some removable/exotic filesystems (FAT32, exFAT,
#   certain SMB configurations) don't support symlinks regardless of OS
#   or privilege.
#COPY_ON_ERROR is CMake's own sanctioned answer to both: fall back to a
#real recursive copy - functionally equivalent for ROMFS packaging's
#purposes (nx_create_nro just needs the files to exist under
#ROMFS_DIR/res, symlink or not) - if a plain symlink can't be made.
#RESULT is captured only so a fallback is visible in the configure log
#instead of silently changing behaviour with no trace.

#res/rom, and anything else that ever joins the shared
#top-level res/ tree - linked individually, one per subdirectory, rather
#than the whole res/ folder in one link. That's deliberate, not just
#more verbose for no reason: res/lang and res/font (below) are *different*
#origins (platform/sdl2_desktop/lang/ and platform/sdl2_desktop/font/, not
#the shared res/ tree at all - see the sdl2_desktop_resources custom target above for why), and creating a nested
#ROMFS_DIR/res/lang path underneath a single link of the *whole* res/
#folder would silently write through that link into the real, shared
#res/ directory instead of ROMFS_DIR - exactly the kind of accidental
#leak into the shared source tree the rest of this file now goes out of
#its way to rule out everywhere else.
file(GLOB _res_subdirs "${CMAKE_CURRENT_SOURCE_DIR}/../../res/*")
foreach(_res_subdir ${_res_subdirs})
	if(IS_DIRECTORY "${_res_subdir}")
		get_filename_component(_res_subdir_name "${_res_subdir}" NAME)
		if(_res_subdir_name STREQUAL "font")
			continue() # res/font is only shared for spxtrm4f.fnt (the ui/ bitmap font); this platform's TTF comes from its own folder below
		endif()
		file(CREATE_LINK "${_res_subdir}" "${ROMFS_DIR}/res/${_res_subdir_name}" SYMBOLIC COPY_ON_ERROR RESULT _res_link_result)
		if(NOT _res_link_result EQUAL 0)
			message(STATUS "romfs/res/${_res_subdir_name}: couldn't create a symlink (${_res_link_result}), copied instead")
		endif()
	endif()
endforeach()

#res/font: the ImGui UI's TTF lives in the platform folder, not in the shared
#res/ tree (see the sdl2_desktop_resources custom target above), so it is
#linked here straight from platform/sdl2_desktop/font/.
file(CREATE_LINK "${CMAKE_CURRENT_SOURCE_DIR}/../../platform/sdl2_desktop/font" "${ROMFS_DIR}/res/font" SYMBOLIC COPY_ON_ERROR RESULT _font_link_result)
if(NOT _font_link_result EQUAL 0)
	message(STATUS "romfs/res/font: couldn't create a symlink (${_font_link_result}), copied instead")
endif()

#res/lang: sourced straight from platform/sdl2_desktop/lang/, same as the
#Windows install() and the Flatpak manifest - never through the shared
#res/ tree above, for the same reason. Unlike a POST_BUILD/custom-target
#copy, file(CREATE_LINK)/its COPY_ON_ERROR fallback both run once, at
#configure time - a live symlink still reflects later edits to
#platform/sdl2_desktop/lang/ with no rebuild needed, but the fallback
#copy doesn't; re-run cmake configure (not just --build) after editing
#translations if RESULT below reported a fallback.
file(CREATE_LINK "${CMAKE_CURRENT_SOURCE_DIR}/../../platform/sdl2_desktop/lang" "${ROMFS_DIR}/res/lang" SYMBOLIC COPY_ON_ERROR RESULT _lang_link_result)
if(NOT _lang_link_result EQUAL 0)
	message(STATUS "romfs/res/lang: couldn't create a symlink (${_lang_link_result}), copied instead")
endif()

nx_generate_nacp(usp.nacp
    NAME "Unreal Speccy Portable"
    AUTHOR "djdron"
    VERSION "0.0.90"
)
nx_create_nro(${PROJECT}
    NACP usp.nacp
    ICON ${CMAKE_CURRENT_SOURCE_DIR}/../install/switch/unreal_speccy_portable.jpg
    ROMFS ${ROMFS_DIR}
)
endif(NINTENDO_SWITCH)

elseif(USE_BENCHMARK)

#benchmark mode (console)
file(GLOB SRCCXX_PLATFORM_BENCHMARK "../../platform/benchmark/*.cpp")
add_definitions(-DUSE_BENCHMARK)
list(APPEND SRCCXX ${SRCCXX_PLATFORM_BENCHMARK})
source_group("platform\\benchmark" FILES ${SRCCXX_PLATFORM_BENCHMARK})

add_platform_io_stuff()

add_executable(${PROJECT} ${SRCCXX} ${SRCC} ${SRCH})

elseif(USE_LIBRARY)

#library mode
file(GLOB SRCCXX_PLATFORM_LIBRARY "../../platform/library/*.cpp")
add_definitions(-DUSE_LIBRARY)
list(APPEND SRCCXX ${SRCCXX_PLATFORM_LIBRARY})
source_group("platform\\library" FILES ${SRCCXX_PLATFORM_LIBRARY})

add_platform_io_stuff()

add_library(${PROJECT} SHARED ${SRCCXX} ${SRCC} ${SRCH})

endif(APPLE_IOS)

target_link_libraries(${PROJECT} ${THIRDPARTY_LIBRARIES})

if(HAIKU)
add_custom_target(Resources ALL
	DEPENDS ${PROJECT}
	SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../../platform/haiku/resources.rdef)
add_custom_command(TARGET Resources
	COMMAND rc -o resources.rsrc ${CMAKE_CURRENT_SOURCE_DIR}/../../platform/haiku/resources.rdef
	COMMENT "${P} Compiling resource file."
	VERBATIM)
add_custom_command(TARGET Resources
	COMMAND xres -o ${PROJECT} resources.rsrc
	COMMENT "${P} Adding compiled resources to '${PROJECT}' executable."
	VERBATIM)
add_custom_command(TARGET Resources
	COMMAND mimeset --all ${PROJECT}
	COMMENT "${P} Updating MIME types for '${PROJECT}' executable."
	VERBATIM)
endif(HAIKU)

if(MSVC AND NOT UWP)
set_target_properties(${PROJECT} PROPERTIES LINK_FLAGS "/MANIFEST:NO /LARGEADDRESSAWARE")
endif(MSVC AND NOT UWP)

if(WIN32 AND (USE_WX_WIDGETS OR USE_SDL2 OR USE_SDL2_DESKTOP))
install(TARGETS ${PROJECT} RUNTIME DESTINATION ".")
set(CPACK_PACKAGE_EXECUTABLES ${PROJECT} "Unreal Speccy Portable")
foreach(_lib ${THIRDPARTY_LIBRARIES})
	string(REPLACE "\\" "/" _lib2 ${_lib})
	string(REPLACE ".lib" ".dll" _dll ${_lib2})
	file(GLOB _dll_exist ${_dll})
	list(APPEND THIRDPARTY_LIBRARIES_INSTALL ${_dll_exist})
endforeach(_lib)
install(FILES ${THIRDPARTY_LIBRARIES_INSTALL} DESTINATION ".")
#Shared by three platforms (see the if() this whole block is under).
#Nothing res/lang- or res/font/Roboto-shaped can ever end up under the
#shared top-level res/ any more (see the sdl2_desktop_resources custom
#target above for why, and what changed), so this needs no special-casing
#for it - a plain, unmodified directory install. Shared res/font still
#holds spxtrm4f.fnt, the bitmap font ui/ uses - but ui/ is compiled only
#for the platforms that actually have it (see the ui/ glob near the top of
#this file), and USE_SDL2_DESKTOP is not one of them: its UI is the ImGui
#one in platform/sdl2_desktop/, which reads nothing but the TTF that the
#install()/sdl2_desktop_resources target above put in res/font. So this
#platform's installer gets the shared res/ without res/font at all, and
#the other two keep shipping it exactly as before.
if(USE_SDL2_DESKTOP)
install(DIRECTORY "../../res" DESTINATION "." PATTERN "font" EXCLUDE)
else()
install(DIRECTORY "../../res" DESTINATION ".")
endif(USE_SDL2_DESKTOP)
set(CPACK_PACKAGE_NAME "Unreal Speccy Portable")
set(CPACK_PACKAGE_VENDOR djdron)
set(CPACK_PACKAGE_VERSION "0.0.90")
set(CPACK_PACKAGE_ICON "${CMAKE_CURRENT_SOURCE_DIR}/../../build/win/unreal_speccy_portable.ico")
set(CPACK_WIX_PRODUCT_ICON ${CPACK_PACKAGE_ICON})
set(CPACK_PACKAGE_INSTALL_DIRECTORY "Unreal Speccy Portable")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "ZX Spectrum emulator")
set(CPACK_PACKAGE_FILE_NAME "unreal-speccy-portable_win32")
if(USE_WX_WIDGETS)
set(CPACK_PACKAGE_FILE_NAME "${CPACK_PACKAGE_FILE_NAME}_wxwidgets_openal")
elseif(USE_SDL2)
set(CPACK_PACKAGE_FILE_NAME "${CPACK_PACKAGE_FILE_NAME}_sdl2_gles2_angle_curl")
elseif(USE_SDL2_DESKTOP)
set(CPACK_PACKAGE_FILE_NAME "${CPACK_PACKAGE_FILE_NAME}_sdl2_desktop_imgui")
endif()
set(CPACK_GENERATOR WIX)
set(CPACK_WIX_UPGRADE_GUID "039D5BD5-4261-4D6F-9291-F38BD84EF706")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/../../gpl-3.0.rtf")
include(CPack)
endif(WIN32 AND (USE_WX_WIDGETS OR USE_SDL2 OR USE_SDL2_DESKTOP))
