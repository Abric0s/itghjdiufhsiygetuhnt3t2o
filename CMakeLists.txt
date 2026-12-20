cmake_minimum_required(VERSION 3.16...3.30)

# Два режима сборки:
#  1) по умолчанию — на базе obs-plugintemplate (Windows, macOS, Linux; именно так собирает GitHub Actions);
#  2) -DLASER_EYES_STANDALONE=ON — «простая» сборка под Linux против системного libobs-dev.
option(LASER_EYES_STANDALONE "Build against system libobs without obs-plugintemplate (Linux only)" OFF)

if(LASER_EYES_STANDALONE)
  project(laser-eyes VERSION 2.1.0 LANGUAGES C CXX)

  if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    # Без оптимизации нейросеть-детектор работает в разы медленнее
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
  endif()

  find_package(libobs REQUIRED)

  set(PLUGIN_VERSION "${PROJECT_VERSION}")
  set(LE_TARGET laser-eyes)
  add_library(${LE_TARGET} MODULE)
  target_link_libraries(${LE_TARGET} PRIVATE OBS::libobs)
  set_target_properties(${LE_TARGET} PROPERTIES PREFIX "" C_STANDARD 11)
else()
  if(CMAKE_VERSION VERSION_LESS 3.28)
    message(FATAL_ERROR "Для этой сборки нужен CMake 3.28 или новее (сейчас ${CMAKE_VERSION}).")
  endif()

  include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

  project(${_name} VERSION ${_version})

  # Предупреждения компилятора показываем, но не считаем ошибкой сборки
  set(CMAKE_COMPILE_WARNING_AS_ERROR OFF)

  option(ENABLE_FRONTEND_API "Use obs-frontend-api for UI functionality" OFF)
  option(ENABLE_QT "Use Qt functionality" OFF)

  include(compilerconfig)
  include(defaults)
  include(helpers)

  set(LE_TARGET ${CMAKE_PROJECT_NAME})
  add_library(${LE_TARGET} MODULE)

  find_package(libobs REQUIRED)
  target_link_libraries(${LE_TARGET} PRIVATE OBS::libobs)
endif()

# --- детектор лиц (libfacedetection / YuNet, BSD) ---
set(LE_FD_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libfacedetection")

add_library(le_facedetect STATIC
  "${LE_FD_DIR}/facedetectcnn.cpp"
  "${LE_FD_DIR}/facedetectcnn-model.cpp"
  "${LE_FD_DIR}/facedetectcnn-data.cpp")
target_include_directories(le_facedetect PUBLIC "${LE_FD_DIR}")
set_target_properties(le_facedetect PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  CXX_STANDARD 14
  CXX_STANDARD_REQUIRED ON)

# Сторонний код: без SIMD (работает на любом процессоре), без предупреждений
if(MSVC)
  target_compile_options(le_facedetect PRIVATE /w /permissive)
else()
  target_compile_options(le_facedetect PRIVATE -w)
endif()

# --- сам плагин ---
find_package(Threads REQUIRED)

target_sources(${LE_TARGET} PRIVATE
  src/plugin-main.c
  src/laser-eyes-filter.c
  src/thunder.c
  src/thunder-engine.cpp
  src/face-tracker.cpp)

target_include_directories(${LE_TARGET} PRIVATE src)
target_link_libraries(${LE_TARGET} PRIVATE le_facedetect Threads::Threads)
target_compile_definitions(${LE_TARGET} PRIVATE LASER_EYES_VERSION="${PLUGIN_VERSION}")

if(NOT WIN32)
  target_link_libraries(${LE_TARGET} PRIVATE m)
endif()

if(LASER_EYES_STANDALONE)
  # Структура для OBS: <plugins>/laser-eyes/{bin/64bit,data}
  install(TARGETS ${LE_TARGET}
    LIBRARY DESTINATION laser-eyes/bin/64bit
    RUNTIME DESTINATION laser-eyes/bin/64bit)
  install(DIRECTORY data/ DESTINATION laser-eyes/data)
else()
  set_target_properties_plugin(${LE_TARGET} PROPERTIES OUTPUT_NAME ${_name})
endif()
