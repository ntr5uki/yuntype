cmake_minimum_required(VERSION 3.16)
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" YUNTYPE_VERSION LIMIT_COUNT 1)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS VERSION)
project(fcitx5-yuntype VERSION "${YUNTYPE_VERSION}" LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
include(GNUInstallDirs)

find_package(Threads REQUIRED)
find_package(Fcitx5Core 5.0 REQUIRED)
find_package(Fcitx5Module REQUIRED COMPONENTS Clipboard)
find_package(Fcitx5Config 5.0 REQUIRED)
find_package(Fcitx5Utils 5.0 REQUIRED)

# The packager may override the version for a local test build.
if(NOT DEFINED VERSION)
    set(VERSION "${PROJECT_VERSION}")
endif()

add_library(yuntype_core STATIC core/llm_client.cpp)
target_include_directories(yuntype_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/core")
target_link_libraries(yuntype_core PUBLIC Threads::Threads)

# The module and integration tests use the same compiled addon.
add_library(yuntype_addon OBJECT src/yuntype.cpp)
target_include_directories(yuntype_addon PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(yuntype_addon PRIVATE FCITX5_YUNTYPE_VERSION="${VERSION}")
target_link_libraries(yuntype_addon PUBLIC
    yuntype_core Fcitx5::Core Fcitx5::Module::Clipboard Fcitx5::Config Fcitx5::Utils
)
add_library(yuntype MODULE)
target_link_libraries(yuntype PRIVATE yuntype_addon)

if(NOT DEFINED FCITX_INSTALL_PKGDATADIR)
    set(FCITX_INSTALL_PKGDATADIR "${CMAKE_INSTALL_DATADIR}/fcitx5")
endif()
string(REGEX MATCH "^[0-9]+\\.[0-9]+" _fcitx_minor "${Fcitx5Core_VERSION}")
set(FCITX_CORE_DEP "${_fcitx_minor}.0")
configure_file(conf/yuntype.conf.in "${CMAKE_CURRENT_BINARY_DIR}/yuntype.conf" @ONLY)
configure_file(settings/fcitx5-yuntype-config "${CMAKE_CURRENT_BINARY_DIR}/fcitx5-yuntype-config" @ONLY)

install(TARGETS yuntype LIBRARY DESTINATION "${FCITX_INSTALL_ADDONDIR}")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/yuntype.conf" DESTINATION "${FCITX_INSTALL_PKGDATADIR}/addon")
install(PROGRAMS "${CMAKE_CURRENT_BINARY_DIR}/fcitx5-yuntype-config" DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(FILES data/sentence-prompt.txt DESTINATION "${CMAKE_INSTALL_DATADIR}/fcitx5-yuntype")
install(FILES settings/org.fcitx.Fcitx5.YunType.Config.desktop DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")

option(BUILD_TESTING "Build unit and integration tests" OFF)
if(BUILD_TESTING)
    enable_testing()
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_executable(test_core test/test_core.cpp)
    target_link_libraries(test_core PRIVATE yuntype_core)
    add_test(NAME test_core COMMAND test_core)

    add_executable(test_yuntype test/test_yuntype.cpp)
    target_link_libraries(test_yuntype PRIVATE yuntype_addon)
    add_test(NAME test_yuntype COMMAND test_yuntype)
    add_test(NAME test_local_input_method COMMAND test_yuntype --local-ime)
    set_tests_properties(test_local_input_method PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME test_settings COMMAND "${Python3_EXECUTABLE}"
             "${CMAKE_CURRENT_BINARY_DIR}/fcitx5-yuntype-config" --self-test)
endif()
