cmake_minimum_required(VERSION 3.22)
project(MiniDB VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
option(MINIDB_BUILD_GUI "Build the Qt 6 desktop GUI" ON)

add_library(minidb_core src/storage.cpp src/sql.cpp src/persistence.cpp src/minidb.cpp)
target_include_directories(minidb_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
if(MSVC)
  target_compile_options(minidb_core PRIVATE /W4 /permissive-)
else()
  target_compile_options(minidb_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(minidb_cli apps/cli/main.cpp)
target_link_libraries(minidb_cli PRIVATE minidb_core)
if(WIN32)
  target_link_libraries(minidb_cli PRIVATE shell32)
endif()

if(MINIDB_BUILD_GUI)
  find_package(Qt6 QUIET COMPONENTS Widgets)
  if(Qt6_FOUND)
    qt_standard_project_setup()
    qt_add_executable(minidb_gui apps/gui/main.cpp)
    target_link_libraries(minidb_gui PRIVATE minidb_core Qt6::Widgets)
    set_target_properties(minidb_gui PROPERTIES WIN32_EXECUTABLE TRUE)
  else()
    message(WARNING "Qt6 Widgets was not found. minidb_gui source is provided but will not be built.")
  endif()
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(minidb_tests
    tests/unit/test_main.cpp
    tests/integration/test_engine.cpp
  )
  target_include_directories(minidb_tests PRIVATE tests)
  target_link_libraries(minidb_tests PRIVATE minidb_core)
  add_test(NAME minidb_tests COMMAND minidb_tests)
  add_executable(minidb_review_tests tests/review/regression.cpp)
  target_link_libraries(minidb_review_tests PRIVATE minidb_core)
  add_test(NAME minidb_review_tests COMMAND minidb_review_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/review/data)
  find_package(Python3 QUIET COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    add_test(NAME minidb_cli_review COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/review/cli_regression.py $<TARGET_FILE:minidb_cli>)
  endif()
  if(TARGET minidb_gui)
    qt_add_executable(minidb_gui_review tests/review/gui_regression.cpp)
    target_link_libraries(minidb_gui_review PRIVATE minidb_core Qt6::Widgets)
    add_test(NAME minidb_gui_review COMMAND minidb_gui_review ${CMAKE_CURRENT_SOURCE_DIR}/tests/review/data/gui)
    set_tests_properties(minidb_gui_review PROPERTIES
      ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::Core>/../plugins"
      ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
      TIMEOUT 60)
  endif()
  if(MINGW)
    get_filename_component(MINIDB_COMPILER_BIN "${CMAKE_CXX_COMPILER}" DIRECTORY)
    set_property(TEST minidb_tests minidb_review_tests APPEND PROPERTY
      ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${MINIDB_COMPILER_BIN}")
    if(Python3_Interpreter_FOUND)
      set_property(TEST minidb_cli_review APPEND PROPERTY
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${MINIDB_COMPILER_BIN}")
    endif()
    if(TARGET minidb_gui_review)
      set_property(TEST minidb_gui_review APPEND PROPERTY
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${MINIDB_COMPILER_BIN}")
    endif()
  endif()
endif()
