cmake_minimum_required(VERSION 3.12)

execute_process(COMMAND git log -1 --format=%h WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR} OUTPUT_VARIABLE GIT_HASH OUTPUT_STRIP_TRAILING_WHITESPACE)
message(STATUS "Git commit hash: ${GIT_HASH}")

set(CMAKE_GENERATOR_PLATFORM)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_INCLUDE_CURRENT_DIR ON)
set(CMAKE_INSTALL_PREFIX "${CMAKE_BINARY_DIR}/install")

set(COMPANY_NAME HomeCompa)
set(COPYRIGHT "(c) 2026 heimdallr")
set(PRODUCT_DESCRIPTION "useful utilities")
set(PRODUCT_ICON "${CMAKE_CURRENT_LIST_DIR}/src/home/resources/icons/main.ico")

if ("${QT_MAJOR_VERSION}" STREQUAL "")
	set(QT_MAJOR_VERSION 6)
endif()
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)
set(QT${QT_MAJOR_VERSION} "QT${QT_MAJOR_VERSION}")

set(EXT_ROOT ${CMAKE_SOURCE_DIR}/src/ext CACHE STRING "EXT_ROOT")
set(BUILDSCRIPTS_ROOT ${EXT_ROOT}/scripts CACHE STRING "BUILDSCRIPTS_ROOT")
set(FOUNDATION_ROOT ${EXT_ROOT}/foundation CACHE STRING "FOUNDATION_ROOT")

set_property(GLOBAL PROPERTY USE_FOLDERS ON)

set(MAJOR_PRODUCT_VERSION 2)
set(MINOR_PRODUCT_VERSION 7)
set(PATCH_PRODUCT_VERSION 4)

set(PRODUCT_VERSION ${MAJOR_PRODUCT_VERSION}.${MINOR_PRODUCT_VERSION}.${PATCH_PRODUCT_VERSION})
set(PRODUCT_VERSION_FULL ${PRODUCT_VERSION})

project(FLibraryTools VERSION ${PRODUCT_VERSION})

if(MSVC)
    set(PVS_CONFIG_PATH "${BUILDSCRIPTS_ROOT}/config/.pvsconfig")
endif()

if ("${CMAKE_BUILD_TYPE}" STREQUAL "")
	set(CMAKE_BUILD_TYPE Debug)
endif ()
set(CMAKE_CONFIGURATION_TYPES ${CMAKE_BUILD_TYPE})
message(STATUS "Build type: ${CMAKE_BUILD_TYPE}")

if (NOT DEFINED 7zip_BIN_DIR)
	if(${CMAKE_CXX_COMPILER_ID} STREQUAL GNU)
		set(7zip_BIN_DIR "/usr/lib/7zip" CACHE STRING "Path to 7zip binaries (required)")
	endif()
endif()
if ("${7zip_BIN_DIR}" STREQUAL "")
	message(FATAL_ERROR "7zip_BIN_DIR is not set. Please provide a value using -D7zip_BIN_DIR='Path/to/7zip/binaries'")
endif ()

include(${BUILDSCRIPTS_ROOT}/cmake/conan.cmake)
conan_install(
	${CMAKE_SOURCE_DIR}/src/home/script/conan
	${BUILDSCRIPTS_ROOT}/conan/profiles/${CONAN_PROFILE}_${CMAKE_BUILD_TYPE}
	)
set(CMAKE_TOOLCHAIN_FILE "${CMAKE_BINARY_DIR}/conan_toolchain.cmake")
include("${CMAKE_BINARY_DIR}/conan_toolchain.cmake")

if(MSVC)
    if (NOT ${CMAKE_CXX_FLAGS} STREQUAL "")
        string(REGEX REPLACE "/W3" " " CMAKE_C_FLAGS ${CMAKE_CXX_FLAGS})
        string(REGEX REPLACE "/W3" " " CMAKE_CXX_FLAGS ${CMAKE_CXX_FLAGS})
    endif()

	add_compile_options(
		/MP     # multi-processor compilation
		/W4		# warnings level 4
		/WX		# warning is error
		/we5038 # reorder
		/wd4250 # inherits via dominance
		/wd4251 # member (ala std::unique_ptr<some>) needs to have dll-interface to be used by clients of class 'some'
		/wd4275 # non dll-interface class 'ISome' used as base for dll-interface class 'Some'
		/wd4503	# decorated name length exceeded, name was truncated
		/bigobj # number of sections exceeded object file format limit
	)
else()
	SET(CMAKE_SKIP_BUILD_RPATH FALSE)
	SET(CMAKE_INSTALL_RPATH_USE_LINK_PATH FALSE)
	SET(CMAKE_INSTALL_RPATH lib)

	add_compile_options(
		-Wall
		-Wextra
		-Werror
		-pedantic
		-Wno-deprecated-declarations
		-Wno-missing-field-initializers
		-Wno-array-bounds
		-fPIC
	)
endif()

set(QtModules Core Gui Widgets Network Svg Core5Compat)
if(NOT WIN32)
        list(APPEND QtModules DBus WaylandClient)
endif()

set(QtPlugins
	QSvgIcon
	QGif QICNS QICO QJpeg QSvg QTga QTiff QWbmp QWebp
	QTlsBackendCertOnly
)
if(WIN32)
	list(APPEND QtPlugins
		QWindowsIntegration
		QModernWindowsStyle
		QSchannelBackend
	)
else()
	list(APPEND QtPlugins
		QWaylandIntegration QXcbIntegration
		QTlsBackendOpenSSL
		QNetworkManagerNetworkInformation QGlibNetworkInformation QConnManNetworkInformation
		QGtk3Theme QXdgDesktopPortalTheme
		QWaylandAdwaitaDecoration QWaylandBradientDecoration
		DrmEglServerBuffer QWaylandEglClientBuffer ShmServerBuffer
		QWaylandFullScreenShellV1Integration QWaylandIviShellIntegration QWaylandQtShellIntegration QWaylandWlShellIntegration QWaylandXdgShellIntegration
	)
endif()

find_package(Qt${QT_MAJOR_VERSION} REQUIRED COMPONENTS ${QtModules})
get_filename_component(QT_ROOT "${Qt${QT_MAJOR_VERSION}_DIR}/../../.." ABSOLUTE)

set(BIT7Z_AUTO_FORMAT ON CACHE BOOL "enable auto format support" FORCE)
set(BIT7Z_USE_NATIVE_STRING ON CACHE BOOL "enable native string" FORCE)
set(BIT7Z_USE_STD_BYTE ON CACHE BOOL "enable std::byte" FORCE)
set(BIT7Z_CUSTOM_7ZIP_PATH "${EXT_ROOT}/zip/7z/7-Zip" CACHE PATH "")
add_subdirectory(${EXT_ROOT}/zip/7z/bit7z)
option(USE_LIBXML2 ON)
add_subdirectory(${EXT_ROOT}/libmobi)
if(MSVC)
	set_property(TARGET bit7z PROPERTY FOLDER ThirdParty)
	set_property(TARGET mobi PROPERTY FOLDER ThirdParty)
	set_target_properties(mobi PROPERTIES COMPILE_OPTIONS /W0)	
endif()

include(${BUILDSCRIPTS_ROOT}/cmake/target.cmake)
include(${BUILDSCRIPTS_ROOT}/cmake/sdk.cmake)

find_package(plog REQUIRED)
find_package(Boost REQUIRED)
find_package(GTest REQUIRED)
find_package(XercesC REQUIRED)
find_package(ICU REQUIRED COMPONENTS uc i18n io)
find_package(libjxl REQUIRED)
find_package(cimg REQUIRED)
find_package(SQLite3 REQUIRED)
find_package(ZLIB REQUIRED)

CopyAndInstallICU()
CopyAndInstallQtModules(${QtModules})
CopyAndInstallQtPlugins(${QtPlugins})

include_directories(${CMAKE_CURRENT_LIST_DIR}/src/home)
include_directories(${CMAKE_CURRENT_LIST_DIR}/src/home/common)

include_directories(${FOUNDATION_ROOT})
include(${FOUNDATION_ROOT}/fnd/fnd.cmake)
include(${FOUNDATION_ROOT}/logging/logging.cmake)
include(${FOUNDATION_ROOT}/network/network.cmake)
include(${FOUNDATION_ROOT}/jxl/jxl.cmake)
include(${FOUNDATION_ROOT}/zip/zip.cmake)
include(${FOUNDATION_ROOT}/database/database.cmake)
include(${FOUNDATION_ROOT}/util/util.cmake)
include(${FOUNDATION_ROOT}/utilgui/utilgui.cmake)
include(${FOUNDATION_ROOT}/icu/icu.cmake)
include(${FOUNDATION_ROOT}/platform/platform.cmake)
include(${FOUNDATION_ROOT}/platformgui/platformgui.cmake)
include(${FOUNDATION_ROOT}/settings/settings.cmake)

add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/src/home/resources/locales)

file(WRITE "${CMAKE_BINARY_DIR}/var/7z" "${7zip_BIN_DIR}/")
file(WRITE "${CMAKE_BINARY_DIR}/var/version" ${PRODUCT_VERSION})
file(WRITE "${CMAKE_BINARY_DIR}/var/os" ${CMAKE_HOST_SYSTEM_NAME})

set(PLOG_SHARED_IMPORT PLOG_GLOBAL)
if(WIN32)
	set(PLOG_SHARED_IMPORT PLOG_IMPORT)
endif()
add_compile_definitions(${PLOG_SHARED_IMPORT})
add_compile_definitions(UNICODE _UNICODE NOMINMAX _USE_MATH_DEFINES)
add_compile_definitions(HYPODERMIC_OVERRIDE_CONSTRUCTOR_ARGUMENT_COUNT=32)
add_compile_definitions(ADDITIONAL_LOG_ENABLED)
include_directories("${EXT_ROOT}/Hypodermic")

include("src/ext/sqlite.cmake")
include("src/home/lib/lib.cmake")
include("src/home/tool/tool.cmake")

enable_testing()

if (DEFINED CPACK_GENERATOR)
	set(CPACK_PACKAGE_FILE_NAME "flitools-${CMAKE_PROJECT_VERSION}-${CMAKE_HOST_SYSTEM_NAME}")
	INCLUDE(CPack)
endif()
