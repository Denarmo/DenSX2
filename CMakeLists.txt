cmake_minimum_required(VERSION 3.15)

# macOS deployment target needs to be set before 'project' to work
if(APPLE AND NOT TARGET_IOS)
	set(CMAKE_OSX_DEPLOYMENT_TARGET "10.15" CACHE STRING "Minimum OS X deployment version")
endif()

project(Play)

include(GNUInstallDirs)

set(CMAKE_MODULE_PATH
	${CMAKE_CURRENT_SOURCE_DIR}/deps/Dependencies/cmake-modules
	${CMAKE_MODULE_PATH}
)
include(Header)

set(BUILD_PLAY ON CACHE BOOL "Build Play! Emulator")
set(BUILD_PSFPLAYER OFF CACHE BOOL "Build PsfPlayer")
set(BUILD_TESTS ON CACHE BOOL "Build Tests")
set(USE_AOT_CACHE OFF CACHE BOOL "Use AOT block cache")
set(BUILD_AOT_CACHE OFF CACHE BOOL "Build AOT block cache (for PsfPlayer only)")
set(BUILD_LIBRETRO_CORE OFF CACHE BOOL "Build Libretro Core")
option(DENSX2_ENABLE_LTO "Enable Link-Time Optimization (ThinLTO on Clang/NDK)" OFF)
option(DENSX2_PGO_GENERATE "Enable PGO instrumentation generation" OFF)
set(DENSX2_PGO_USE "" CACHE FILEPATH "Path to merged PGO profile data")

if(DENSX2_ENABLE_LTO)
	if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC")
		add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-flto=thin>)
		add_link_options(-flto=thin)
	elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
		add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-flto=auto>)
		add_link_options(-flto=auto)
	elseif(MSVC)
		add_compile_options($<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:/GL>)
		add_link_options($<$<CONFIG:Release>:/LTCG>)
	endif()
endif()

if(DENSX2_PGO_GENERATE)
	if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
		add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-fprofile-instr-generate>)
		add_link_options(-fprofile-instr-generate)
	elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
		add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-fprofile-generate>)
		add_link_options(-fprofile-generate)
	endif()
elseif(NOT "${DENSX2_PGO_USE}" STREQUAL "")
	if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
		add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-fprofile-instr-use=${DENSX2_PGO_USE}> $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-profile-instr-out-of-date> $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-profile-instr-unprofiled>)
		add_link_options(-fprofile-instr-use=${DENSX2_PGO_USE})
	elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
		add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-fprofile-use=${DENSX2_PGO_USE}>)
		add_link_options(-fprofile-use=${DENSX2_PGO_USE})
	endif()
endif()

set(PROJECT_NAME "Play!")
set(PROJECT_Version 0.30)

if(BUILD_TESTS)
	enable_testing()
endif()

find_package(Git)
if(GIT_FOUND AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.git")
	execute_process(COMMAND ${GIT_EXECUTABLE} describe --always --match "[0-9]*"
		WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
		RESULT_VARIABLE GIT_DESCRIBE_RESULT
		OUTPUT_VARIABLE GIT_TAG
		OUTPUT_STRIP_TRAILING_WHITESPACE
	)
	if(GIT_DESCRIBE_RESULT EQUAL 0)
		message("Building for ${GIT_TAG}.")
		set(PROJECT_Version ${GIT_TAG})
	else()
		message("Warning: Failed to obtain Git tag.")
	endif()
else()
	message("Warning: Not a git repo or git not found.")
endif()

add_definitions(-DPLAY_VERSION="${PROJECT_Version}")
set(PROJECT_LIBS)

include(PrecompiledHeader)

if(BUILD_LIBRETRO_CORE)
	if(NOT MSVC)
		add_compile_options($<$<NOT:$<COMPILE_LANGUAGE:Swift>>:-fPIC>)
	endif()
	if(NOT BUILD_PLAY)
		# The core shares PlayCore only with itself, so it can drop the app's JNI glue.
		add_definitions(-DPLAY_LIBRETRO_CORE)
	endif()
	add_subdirectory(Source/ui_libretro)
	add_subdirectory(tools/VmBench)
endif()

if(BUILD_PLAY)
	if(TARGET_PLATFORM_UNIX OR TARGET_PLATFORM_MACOS OR TARGET_PLATFORM_WIN32 OR USE_QT)
		add_subdirectory(Source/ui_qt/)
		add_subdirectory(tools/ElfView)
		add_subdirectory(tools/DiscChecker)
	endif(TARGET_PLATFORM_UNIX OR TARGET_PLATFORM_MACOS OR TARGET_PLATFORM_WIN32 OR USE_QT)

	if(NOT USE_QT)
		if(TARGET_PLATFORM_IOS)
			add_subdirectory(Source/ui_ios/)
		endif(TARGET_PLATFORM_IOS)

		if(TARGET_PLATFORM_ANDROID)
			add_subdirectory(Source/ui_android/)
		endif(TARGET_PLATFORM_ANDROID)

		if(TARGET_PLATFORM_JS)
			add_subdirectory(Source/ui_js)
		endif(TARGET_PLATFORM_JS)
	endif()
endif(BUILD_PLAY)

if(BUILD_TESTS)
	add_subdirectory(tools/AutoTest/)
	add_subdirectory(tools/GsAreaTest/)
	add_subdirectory(tools/McServTest/)
	add_subdirectory(tools/SpuTest/)
	add_subdirectory(tools/VuTest/)
	add_subdirectory(deps/Framework/build_cmake/Tests)
endif()

add_subdirectory(tools/NamcoSys147NANDTools)

if(BUILD_PSFPLAYER)
	add_subdirectory(tools/PsfPlayer)
endif(BUILD_PSFPLAYER)
