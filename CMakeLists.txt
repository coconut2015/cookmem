CMAKE_MINIMUM_REQUIRED (VERSION 3.14)

# The version number is defined in include/cookmem/version.h.  Editing that
# file re-runs CMake.
set (COOKMEM_VERSION_HEADER "${CMAKE_CURRENT_SOURCE_DIR}/include/cookmem/version.h")
file (READ "${COOKMEM_VERSION_HEADER}" COOKMEM_VERSION_HEADER_TEXT)
foreach (part MAJOR MINOR PATCH)
	if (NOT COOKMEM_VERSION_HEADER_TEXT MATCHES "#define COOKMEM_VERSION_${part} +([0-9]+)")
		message (FATAL_ERROR "COOKMEM_VERSION_${part} is not defined in ${COOKMEM_VERSION_HEADER}")
	endif ()
	set (COOKMEM_VERSION_${part} "${CMAKE_MATCH_1}")
endforeach ()
set_property (DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${COOKMEM_VERSION_HEADER}")

project (CookMem
	VERSION ${COOKMEM_VERSION_MAJOR}.${COOKMEM_VERSION_MINOR}.${COOKMEM_VERSION_PATCH}
	LANGUAGES CXX
)

# Must use GNUInstallDirs to install libraries into correct
# locations on all platforms.
include(GNUInstallDirs)

# CookMem is the top-level project when it is built by itself, rather than
# added to another project with add_subdirectory () or FetchContent.
if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
	set (COOKMEM_IS_TOP_LEVEL ON)
else ()
	set (COOKMEM_IS_TOP_LEVEL OFF)
endif ()

option (COOKMEM_BUILD_TESTS
	"Build the CookMem tests, examples and performance tests."
	${COOKMEM_IS_TOP_LEVEL})
option (COOKMEM_INSTALL
	"Generate the install rules for the CookMem headers and package files."
	${COOKMEM_IS_TOP_LEVEL})

# -- cookmem::cookmem --------------------------------------------------------
# CookMem is header-only.  Linking cookmem::cookmem adds the include
# directory and requires C++11.
add_library (cookmem INTERFACE)
add_library (cookmem::cookmem ALIAS cookmem)
target_include_directories (cookmem INTERFACE
	$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
	$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_compile_features (cookmem INTERFACE cxx_std_11)

# -- install -----------------------------------------------------------------
# Installs the headers and a package config, so that other projects can use
# find_package (cookmem).
if (COOKMEM_INSTALL)
	include (CMakePackageConfigHelpers)

	set (COOKMEM_CMAKE_INSTALL_DIR "${CMAKE_INSTALL_DATADIR}/cookmem/cmake")

	install (TARGETS cookmem EXPORT cookmemTargets)
	install (DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
	install (EXPORT cookmemTargets
		NAMESPACE cookmem::
		DESTINATION "${COOKMEM_CMAKE_INSTALL_DIR}")

	configure_package_config_file (
		"${CMAKE_CURRENT_SOURCE_DIR}/cmake/cookmemConfig.cmake.in"
		"${CMAKE_CURRENT_BINARY_DIR}/cookmemConfig.cmake"
		INSTALL_DESTINATION "${COOKMEM_CMAKE_INSTALL_DIR}")
	# Releases with the same major version are compatible.  The headers do
	# not depend on the architecture of the project that installed them.
	write_basic_package_version_file (
		"${CMAKE_CURRENT_BINARY_DIR}/cookmemConfigVersion.cmake"
		VERSION ${PROJECT_VERSION}
		COMPATIBILITY SameMajorVersion
		ARCH_INDEPENDENT)
	install (FILES
		"${CMAKE_CURRENT_BINARY_DIR}/cookmemConfig.cmake"
		"${CMAKE_CURRENT_BINARY_DIR}/cookmemConfigVersion.cmake"
		DESTINATION "${COOKMEM_CMAKE_INSTALL_DIR}")
endif ()

# Everything below builds the CookMem tests, examples, performance tests and
# documentation, which projects that use CookMem do not need.
if (NOT COOKMEM_BUILD_TESTS)
	return ()
endif ()

set( CMAKE_CXX_STANDARD 11 )
enable_testing()

add_custom_target(ctest COMMAND ${CMAKE_CTEST_COMMAND})

set(CMAKE_MODULE_PATH ${PROJECT_SOURCE_DIR})

if (MSVC)
	set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} /Zi")
else (MSVC)
	set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -g -Wall")
endif (MSVC)

if (UNIX)
	if(COVERAGE)
		include(CodeCoverage)
		APPEND_COVERAGE_COMPILER_FLAGS()
		# The test_coverage target is defined at the end of this file, after
		# the targets it depends on.
	endif(COVERAGE)
endif (UNIX)

if (VCPROFILER)
	# /PROFILE makes the executables usable with the Visual Studio profiling
	# tools.
	set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} /PROFILE")
endif (VCPROFILER)

#
# On ubuntu install doxygen and graphviz
#
if (BUILD_DOC)
	# check if Doxygen is installed
	find_package(Doxygen)
	if (DOXYGEN_FOUND)
		# set input and output files
		set(DOXYGEN_IN ${CMAKE_CURRENT_SOURCE_DIR}/doxygen/Doxyfile.in)
		set(DOXYGEN_OUT ${CMAKE_CURRENT_BINARY_DIR}/Doxyfile)

		# request to configure the file
		configure_file(${DOXYGEN_IN} ${DOXYGEN_OUT} @ONLY)
		message("Doxygen build started")

		# note the option ALL which allows to build the docs together with the application
		add_custom_target( doc_doxygen ALL
			COMMAND ${DOXYGEN_EXECUTABLE} ${DOXYGEN_OUT}
			WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
			COMMENT "Generating API documentation with Doxygen"
			VERBATIM )
	else (DOXYGEN_FOUND)
		message("Doxygen need to be installed to generate the doxygen documentation")
	endif (DOXYGEN_FOUND)
endif (BUILD_DOC)

include_directories(include/)

# Debug builds define COOKMEM_DEBUG so that the internal assertions
# (COOKMEM_ASSERT) are checked.  Release builds are free of assertions.
add_compile_definitions ($<$<CONFIG:Debug>:COOKMEM_DEBUG=1>)

# -- tests -------------------------------------------------------------------

# .. test_circularlist
add_executable(test_circularlist
	tests/test_circularlist.cpp)

add_test(NAME test_circularlist
	COMMAND test_circularlist)

# .. test_validate
add_executable(test_validate
	tests/test_validate.cpp)

add_test(NAME test_validate
	COMMAND test_validate)

# .. test_rbtree
add_executable(test_rbtree
	tests/test_rbtree.cpp)

add_test(NAME test_rbtree
	COMMAND test_rbtree)

# .. test_avltree
add_executable(test_avltree
	tests/test_avltree.cpp)

add_test(NAME test_avltree
	COMMAND test_avltree)
# Sizes are unsigned, so printGraph () must not print a negative one.  The
# node names must be quoted, or GraphViz splits those with letters.
set_tests_properties(test_avltree PROPERTIES
	FAIL_REGULAR_EXPRESSION "label = -;[0-9a-f] (--|\\[|}|\"|[0-9a-f])")

# .. test_cookmem
add_executable(test_cookmem_01
	tests/test_cookmem_01.cpp)

add_test(NAME test_cookmem_01
	COMMAND test_cookmem_01)

add_executable(test_statslogger
	tests/test_statslogger.cpp)

add_test(NAME test_statslogger
	COMMAND test_statslogger)

add_executable(test_allocator
	tests/test_allocator.cpp)

add_test(NAME test_allocator
	COMMAND test_allocator)

add_executable(test_cookmem_02
	tests/test_cookmem_02.cpp)

add_test(NAME test_cookmem_02
	COMMAND test_cookmem_02)

add_executable(test_cookmem_03
	tests/test_cookmem_03.cpp)

add_test(NAME test_cookmem_03
	COMMAND test_cookmem_03)

add_executable(test_cookmem_04
	tests/test_cookmem_04.cpp)

add_test(NAME test_cookmem_04
	COMMAND test_cookmem_04)

add_executable(test_cookmem_segments
	tests/test_cookmem_segments.cpp)

add_test(NAME test_cookmem_segments
	COMMAND test_cookmem_segments)

add_executable(test_cookmem_error_01
	tests/test_cookmem_error_01.cpp)

add_test(NAME test_cookmem_error_01
	COMMAND test_cookmem_error_01)

# .. test_resize_segment
add_executable(test_resize_segment
	tests/test_resize_segment.cpp)

add_test(NAME test_resize_segment
	COMMAND test_resize_segment)

# .. test_fixedarena
add_executable(test_fixedarena
	tests/test_fixedarena.cpp)

add_test(NAME test_fixedarena
	COMMAND test_fixedarena)

# .. test_cachedarena
add_executable(test_cachedarena
	tests/test_cachedarena.cpp)

add_test(NAME test_cachedarena
	COMMAND test_cachedarena)

# .. test_generalcontext_nomemory
find_package(Threads REQUIRED)
add_executable(test_generalcontext_nomemory
	tests/test_generalcontext_nomemory.cpp)
target_link_libraries(test_generalcontext_nomemory Threads::Threads)
add_test(NAME test_generalcontext_nomemory
	COMMAND test_generalcontext_nomemory)

# .. test_generalcontext_fork
add_executable(test_generalcontext_fork
	tests/test_generalcontext_fork.cpp)
target_link_libraries(test_generalcontext_fork Threads::Threads)
if (COVERAGE)
	target_compile_definitions(test_generalcontext_fork PRIVATE COOKMEM_TEST_COVERAGE=1)
endif ()
add_test(NAME test_generalcontext_fork
	COMMAND test_generalcontext_fork)
if (APPLE)
	# With the other policy for mutexes, "fairshare".
	add_test(NAME test_generalcontext_fork_fairshare
		COMMAND test_generalcontext_fork)
	set_tests_properties(test_generalcontext_fork_fairshare PROPERTIES
		ENVIRONMENT "PTHREAD_MUTEX_DEFAULT_POLICY=1")
endif ()

# .. test_generalcontext_fork_library
if (UNIX)
	add_library(test_generalcontext_fork_module SHARED
		tests/test_generalcontext_fork_library.cpp)
	target_compile_definitions(test_generalcontext_fork_module PRIVATE COOKMEM_TEST_LIBRARY=1)
	add_executable(test_generalcontext_fork_library
		tests/test_generalcontext_fork_library.cpp)
	set_target_properties(test_generalcontext_fork_module test_generalcontext_fork_library PROPERTIES
		CXX_VISIBILITY_PRESET hidden
		VISIBILITY_INLINES_HIDDEN ON)
	target_link_libraries(test_generalcontext_fork_module Threads::Threads)
	target_link_libraries(test_generalcontext_fork_library test_generalcontext_fork_module Threads::Threads)
	add_test(NAME test_generalcontext_fork_library
		COMMAND test_generalcontext_fork_library)
endif ()

# .. test_generalcontext
add_executable(test_generalcontext
	tests/test_generalcontext.cpp)
target_link_libraries(test_generalcontext Threads::Threads)
add_test(NAME test_generalcontext
	COMMAND test_generalcontext)

# .. test_generallogger
add_executable(test_generallogger
	tests/test_generallogger.cpp)
target_link_libraries(test_generallogger Threads::Threads)
add_test(NAME test_generallogger
	COMMAND test_generallogger)

# .. test_mmaparena
add_executable(test_mmaparena
	tests/test_mmaparena.cpp)

add_test(NAME test_mmaparena
	COMMAND test_mmaparena)

# .. test_cookmem_aligned
add_executable(test_cookmem_aligned
	tests/test_cookmem_aligned.cpp)

add_test(NAME test_cookmem_aligned
	COMMAND test_cookmem_aligned)

# .. test_create
add_executable(test_create
	tests/test_create.cpp)

add_test(NAME test_create
	COMMAND test_create)

# .. test_destroy_no_rtti: create () and destroy () with RTTI turned off.
add_executable(test_destroy_no_rtti
	tests/test_destroy_no_rtti.cpp)
if (MSVC)
	target_compile_options(test_destroy_no_rtti PRIVATE /GR-)
else ()
	target_compile_options(test_destroy_no_rtti PRIVATE -fno-rtti)
endif ()

add_test(NAME test_destroy_no_rtti
	COMMAND test_destroy_no_rtti)

# With the Microsoft ABI, destroy () of a polymorphic type must not compile
# without RTTI.  The test builds this target and looks for the error message.
if (MSVC)
	add_executable(test_destroy_no_rtti_error EXCLUDE_FROM_ALL
		tests/test_destroy_no_rtti.cpp)
	target_compile_options(test_destroy_no_rtti_error PRIVATE /GR-)
	target_compile_definitions(test_destroy_no_rtti_error PRIVATE
		COOKMEM_TEST_POLYMORPHIC=1)

	add_test(NAME test_destroy_no_rtti_error
		COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR}
			--target test_destroy_no_rtti_error --config $<CONFIG>)
	set_tests_properties(test_destroy_no_rtti_error PROPERTIES
		PASS_REGULAR_EXPRESSION "error[^\n]*of a polymorphic type needs RTTI")
endif ()

# .. test_warnings: the headers must compile without warnings, with every
# warning enabled and treated as an error.
add_executable(test_warnings
	tests/test_warnings.cpp)
target_link_libraries(test_warnings Threads::Threads)
if (MSVC)
	target_compile_options(test_warnings PRIVATE /W4 /WX)
else ()
	target_compile_options(test_warnings PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Werror)
endif ()

add_test(NAME test_warnings
	COMMAND test_warnings)

# .. test_include: cookmem.h does not affect the code after it.
add_executable(test_include
	tests/test_include.cpp)

add_test(NAME test_include
	COMMAND test_include)

# .. test_include_sdk: the same after a Windows header that sets WINAPI_FAMILY.
if (MSVC)
	add_executable(test_include_sdk
		tests/test_include_sdk.cpp)

	add_test(NAME test_include_sdk
		COMMAND test_include_sdk)
endif ()

# .. test_cookmem_walk
add_executable(test_cookmem_walk
	tests/test_cookmem_walk.cpp)

add_test(NAME test_cookmem_walk
	COMMAND test_cookmem_walk)

# .. test_releaseall
add_executable(test_releaseall
	tests/test_releaseall.cpp)

add_test(NAME test_releaseall
	COMMAND test_releaseall)

# .. test_find_escapes: the helper of the debugging skill
add_executable(test_find_escapes
	tests/test_find_escapes.cpp)

add_test(NAME test_find_escapes
	COMMAND test_find_escapes)

# .. test_memresource, which needs C++17 for std::pmr
add_executable(test_memresource
	tests/test_memresource.cpp)
set_target_properties(test_memresource PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)

add_test(NAME test_memresource
	COMMAND test_memresource)

# .. test_version
add_executable(test_version
	tests/test_version.cpp)
# Check that the version CMake read from version.h matches the header.
target_compile_definitions(test_version PRIVATE
	COOKMEM_CMAKE_PROJECT_VERSION="${PROJECT_VERSION}")

add_test(NAME test_version
	COMMAND test_version)

# -- performance tests -------------------------------------------------------
# Until I figure out how to replace malloc / free on Windows and macOS, these
# tests can only be done on Linux.  They are skipped in code coverage builds,
# since they are not part of the coverage report and only take time.
if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT COVERAGE)
	add_executable(perf_cookmem_1
		performances/perf_cookmem_1.cpp)
	add_test(NAME perf_cookmem_1
		COMMAND perf_cookmem_1)

	add_executable(perf_cookmem_2
		performances/perf_cookmem_2.cpp)
	add_test(NAME perf_cookmem_2
		COMMAND perf_cookmem_2)

	add_executable(perf_cookmem_3
		performances/perf_cookmem_3.cpp)
	add_test(NAME perf_cookmem_3
		COMMAND perf_cookmem_3)

	add_executable(perf_cookmem_4
		performances/perf_cookmem_4.cpp)
	add_test(NAME perf_cookmem_4
		COMMAND perf_cookmem_4)

	add_executable(perf_cookmem_5
		performances/perf_cookmem_5.cpp)
	add_test(NAME perf_cookmem_5
		COMMAND perf_cookmem_5)

	add_executable(perf_cookmem_6
		performances/perf_cookmem_6.cpp)
	add_test(NAME perf_cookmem_6
		COMMAND perf_cookmem_6)

	add_executable(perf_cookmem_7
		performances/perf_cookmem_7.cpp)
	add_test(NAME perf_cookmem_7
		COMMAND perf_cookmem_7)

	add_executable(perf_cookmem_8
		performances/perf_cookmem_8.cpp)
	add_test(NAME perf_cookmem_8
		COMMAND perf_cookmem_8)

	add_executable(perf_cookmem_9
		performances/perf_cookmem_9.cpp)
	add_test(NAME perf_cookmem_9
		COMMAND perf_cookmem_9)

	add_executable(perf_cookmem_10
		performances/perf_cookmem_10.cpp)
	add_test(NAME perf_cookmem_10
		COMMAND perf_cookmem_10)

	add_executable(perf_cookmem_11
		performances/perf_cookmem_11.cpp)
	add_test(NAME perf_cookmem_11
		COMMAND perf_cookmem_11)

	add_executable(perf_cookmem_12
		performances/perf_cookmem_12.cpp)
	add_test(NAME perf_cookmem_12
		COMMAND perf_cookmem_12)

	# The performance tests compile dlmalloc.c, which is third-party code,
	# so its warnings are turned off.
	foreach (perf_test RANGE 1 12)
		target_compile_options (perf_cookmem_${perf_test} PRIVATE -w)
	endforeach ()
endif (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT COVERAGE)

# -- examples -------------------------------------------------------
add_executable(example_FixedArena
	examples/example_FixedArena.cpp)
add_test(NAME example_FixedArena
	COMMAND example_FixedArena)

add_executable(example_SimpleMemContext
	examples/example_SimpleMemContext.cpp)
add_test(NAME example_SimpleMemContext
	COMMAND example_SimpleMemContext)

add_executable(example_CachedArena
	examples/example_CachedArena.cpp)
add_test(NAME example_CachedArena
	COMMAND example_CachedArena)

add_executable(example_child
	examples/example_child.cpp)
add_test(NAME example_child
	COMMAND example_child)

add_executable(example_create
	examples/example_create.cpp)
add_test(NAME example_create
	COMMAND example_create)

add_executable(example_getSize
	examples/example_getSize.cpp)
add_test(NAME example_getSize
	COMMAND example_getSize)

add_executable(example_leaks
	examples/example_leaks.cpp)
add_test(NAME example_leaks
	COMMAND example_leaks)

add_executable(example_MemResource
	examples/example_MemResource.cpp)
set_target_properties(example_MemResource PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME example_MemResource
	COMMAND example_MemResource)

add_executable(example_footprintLimit
	examples/example_footprintLimit.cpp)
add_test(NAME example_footprintLimit
	COMMAND example_footprintLimit)

add_executable(example_StatsLogger
	examples/example_StatsLogger.cpp)
add_test(NAME example_StatsLogger
	COMMAND example_StatsLogger)

add_executable(example_boundcheck
	examples/example_boundcheck.cpp)
add_test(NAME example_boundcheck
	COMMAND example_boundcheck)

add_executable(example_Allocator
	examples/example_Allocator.cpp)
add_test(NAME example_Allocator
	COMMAND example_Allocator)

add_executable(example_AllocatorThreadLocal
	examples/example_AllocatorThreadLocal.cpp)
find_package(Threads REQUIRED)
target_link_libraries(example_AllocatorThreadLocal Threads::Threads)
add_test(NAME example_AllocatorThreadLocal
	COMMAND example_AllocatorThreadLocal)

add_executable(example_GeneralMemContext
	examples/example_GeneralMemContext.cpp)
target_link_libraries(example_GeneralMemContext Threads::Threads)
add_test(NAME example_GeneralMemContext
	COMMAND example_GeneralMemContext)

# .. test_replace_new, also with C++17 for the functions with an alignment
# Sanitizers replace new and delete themselves.
set (COOKMEM_ALL_FLAGS "${CMAKE_CXX_FLAGS}")
foreach (config ${CMAKE_BUILD_TYPE} ${CMAKE_CONFIGURATION_TYPES})
	string (TOUPPER "${config}" config)
	set (COOKMEM_ALL_FLAGS "${COOKMEM_ALL_FLAGS} ${CMAKE_CXX_FLAGS_${config}}")
endforeach ()
if (NOT "${COOKMEM_ALL_FLAGS}" MATCHES "[-/]fsanitize")
	add_executable(test_replace_new
		tests/test_replace_new.cpp
		examples/replace_new.cpp)
	target_link_libraries(test_replace_new Threads::Threads)
	add_test(NAME test_replace_new
		COMMAND test_replace_new)

	add_executable(test_replace_new_17
		tests/test_replace_new.cpp
		examples/replace_new.cpp)
	set_target_properties(test_replace_new_17 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
	target_link_libraries(test_replace_new_17 Threads::Threads)
	add_test(NAME test_replace_new_17
		COMMAND test_replace_new_17)
endif ()

# -- code coverage -----------------------------------------------------------
# test_coverage builds the test and example executables, runs the tests once
# with ctest and generates the report.
if (UNIX AND COVERAGE)
	get_property (COOKMEM_TARGETS DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
	set (COOKMEM_COVERAGE_DEPENDENCIES)
	foreach (target ${COOKMEM_TARGETS})
		get_target_property (target_type ${target} TYPE)
		get_target_property (target_excluded ${target} EXCLUDE_FROM_ALL)
		if (target_type STREQUAL "EXECUTABLE" AND NOT target_excluded)
			list (APPEND COOKMEM_COVERAGE_DEPENDENCIES ${target})
		endif ()
	endforeach ()

	setup_target_for_coverage_lcov (
		NAME test_coverage
		EXECUTABLE ctest
		DEPENDENCIES ${COOKMEM_COVERAGE_DEPENDENCIES}
		# The performance tests are not built in coverage builds, and lcov
		# reports an exclude pattern that matches nothing as an error.
		EXCLUDE "/usr/*" "tests/*" "examples/*"
	)
endif ()
