cmake_minimum_required(VERSION 3.16)
project(sdr_transceiver LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

set(THIRD_PARTY_DIR ${PROJECT_SOURCE_DIR}/thirdparty)
set(SRC_DIR         ${PROJECT_SOURCE_DIR}/src)
set(INCLUDE_DIR     ${PROJECT_SOURCE_DIR}/include)
set(LIB_DIR         ${PROJECT_SOURCE_DIR}/lib)

# ---- Обязательные зависимости (UI) ----------------------------------------
find_package(SDL2 REQUIRED)
find_package(OpenGL REQUIRED)
include_directories(${SDL2_INCLUDE_DIRS})

# ---- Опциональные зависимости (подключаются на следующих этапах) ----------
find_package(SoapySDR QUIET)
if(SoapySDR_FOUND)
    message(STATUS "SoapySDR найден — PlutoIO будет доступен (этап 4)")
else()
    message(STATUS "SoapySDR не найден — сборка без поддержки Pluto (ок для этапа 1)")
endif()

find_library(FFTW3_LIB fftw3)
if(FFTW3_LIB)
    message(STATUS "FFTW3 найден: ${FFTW3_LIB}")
else()
    message(STATUS "FFTW3 не найден — нужен для OFDM (этап 2)")
endif()

# ---- ImGui (статическая библиотека) ---------------------------------------
add_library(imgui STATIC
    ${THIRD_PARTY_DIR}/imgui/imgui.cpp
    ${THIRD_PARTY_DIR}/imgui/imgui_draw.cpp
    ${THIRD_PARTY_DIR}/imgui/imgui_demo.cpp
    ${THIRD_PARTY_DIR}/imgui/imgui_tables.cpp
    ${THIRD_PARTY_DIR}/imgui/imgui_widgets.cpp
    ${THIRD_PARTY_DIR}/imgui/backends/imgui_impl_sdl2.cpp
    ${THIRD_PARTY_DIR}/imgui/backends/imgui_impl_sdlrenderer2.cpp
)
target_include_directories(imgui PUBLIC
    ${THIRD_PARTY_DIR}/imgui
    ${SDL2_INCLUDE_DIRS}
)
target_compile_options(imgui PRIVATE -fPIC)

# ---- ImPlot (нужен для спектрограммы на этапе 3) ---------------------------
# Пин implot v1.0 может конфликтовать с ImGui 1.92. Если сборка implot падает,
# сконфигурируйте с -DWITH_IMPLOT=OFF, чтобы запустить этап 1, и вернёмся к
# спектрограмме (возможно с обновлением сабмодуля implot) на этапе 3.
option(WITH_IMPLOT "Build and link ImPlot" ON)
if(WITH_IMPLOT)
    add_library(implot STATIC
        ${THIRD_PARTY_DIR}/implot/implot.cpp
        ${THIRD_PARTY_DIR}/implot/implot_demo.cpp
        ${THIRD_PARTY_DIR}/implot/implot_items.cpp
    )
    target_include_directories(implot PUBLIC ${THIRD_PARTY_DIR}/implot)
    target_link_libraries(implot PRIVATE imgui)
    target_compile_options(implot PRIVATE -fPIC)
endif()

# ---- Исходники приложения + DSP-библиотека (lib/) --------------------------
file(GLOB_RECURSE APP_SOURCES CONFIGURE_DEPENDS ${SRC_DIR}/*.cpp)
file(GLOB_RECURSE LIB_SOURCES CONFIGURE_DEPENDS ${LIB_DIR}/*.cpp)

add_executable(sdr ${APP_SOURCES} ${LIB_SOURCES})
set_target_properties(sdr PROPERTIES OUTPUT_NAME chat) # бинарник называется chat
target_include_directories(sdr PRIVATE ${INCLUDE_DIR} ${LIB_DIR})
target_link_libraries(sdr PRIVATE
    imgui
    ${SDL2_LIBRARIES}
    OpenGL::GL
)

if(WITH_IMPLOT)
    target_compile_definitions(sdr PRIVATE SDR_HAVE_IMPLOT=1)
    target_link_libraries(sdr PRIVATE implot)
endif()

# OpenMP (используется в портируемом OFDM-демодуляторе) — опционально.
find_package(OpenMP QUIET)
if(OpenMP_CXX_FOUND)
    target_link_libraries(sdr PRIVATE OpenMP::OpenMP_CXX)
endif()

if(SoapySDR_FOUND)
    target_compile_definitions(sdr PRIVATE SDR_HAVE_SOAPY=1)
    target_link_libraries(sdr PRIVATE ${SoapySDR_LIBRARIES})
    target_include_directories(sdr PRIVATE ${SoapySDR_INCLUDE_DIRS})
endif()

if(FFTW3_LIB)
    target_compile_definitions(sdr PRIVATE SDR_HAVE_FFTW=1)
    target_link_libraries(sdr PRIVATE ${FFTW3_LIB})
endif()

# Копируем конфиг рядом с бинарником, чтобы запуск из build/ находил его.
file(COPY ${PROJECT_SOURCE_DIR}/config DESTINATION ${CMAKE_BINARY_DIR})

# ---- Диагностический инструмент: spectrum_probe ---------------------------
# Минимальное приложение: настройки SDR + только спектр (линия + водопад).
# Требует ImPlot. Полезно проверить, что Pluto принимает в принципе.
if(WITH_IMPLOT)
    add_executable(spectrum_probe
        tools/spectrum_probe/main.cpp
        ${SRC_DIR}/transport/pluto_io.cpp
        ${SRC_DIR}/core/runtime_config.cpp
        ${SRC_DIR}/core/ini.cpp
        ${PROJECT_SOURCE_DIR}/lib/dsp/fft.cpp
    )
    set_target_properties(spectrum_probe PROPERTIES OUTPUT_NAME spectrum) # бинарник: spectrum
    target_include_directories(spectrum_probe PRIVATE ${INCLUDE_DIR} ${PROJECT_SOURCE_DIR}/lib)
    target_compile_definitions(spectrum_probe PRIVATE SDR_HAVE_IMPLOT=1)
    target_link_libraries(spectrum_probe PRIVATE imgui implot ${SDL2_LIBRARIES})
    if(SoapySDR_FOUND)
        target_compile_definitions(spectrum_probe PRIVATE SDR_HAVE_SOAPY=1)
        target_link_libraries(spectrum_probe PRIVATE ${SoapySDR_LIBRARIES})
        target_include_directories(spectrum_probe PRIVATE ${SoapySDR_INCLUDE_DIRS})
    endif()
    if(OpenMP_CXX_FOUND)
        target_link_libraries(spectrum_probe PRIVATE OpenMP::OpenMP_CXX)
    endif()
endif()

# ---- Приложение: FM-радиоприёмник (fm_radio) -----------------------------
# Приём WBFM-вещания + воспроизведение звука (SDL_audio). Спектр RF — ImPlot.
if(WITH_IMPLOT)
    add_executable(fm_radio
        tools/fm_radio/main.cpp
        ${SRC_DIR}/transport/pluto_io.cpp
        ${SRC_DIR}/core/runtime_config.cpp
        ${SRC_DIR}/core/ini.cpp
        ${PROJECT_SOURCE_DIR}/lib/dsp/fft.cpp
        ${PROJECT_SOURCE_DIR}/lib/rds/rds.cpp
    )
    set_target_properties(fm_radio PROPERTIES OUTPUT_NAME fm) # бинарник: fm
    target_include_directories(fm_radio PRIVATE ${INCLUDE_DIR} ${PROJECT_SOURCE_DIR}/lib)
    target_compile_definitions(fm_radio PRIVATE SDR_HAVE_IMPLOT=1)
    target_link_libraries(fm_radio PRIVATE imgui implot ${SDL2_LIBRARIES})
    if(SoapySDR_FOUND)
        target_compile_definitions(fm_radio PRIVATE SDR_HAVE_SOAPY=1)
        target_link_libraries(fm_radio PRIVATE ${SoapySDR_LIBRARIES})
        target_include_directories(fm_radio PRIVATE ${SoapySDR_INCLUDE_DIRS})
    endif()
    if(OpenMP_CXX_FOUND)
        target_link_libraries(fm_radio PRIVATE OpenMP::OpenMP_CXX)
    endif()
endif()

# ---- Приложение: Джаммер (jammer) ----------------------------------------
# Генератор помех (шум/тон/свип/много тонов) для УЧЕБНОГО стенда. ImPlot — спектр.
if(WITH_IMPLOT)
    add_executable(jammer
        tools/jammer/main.cpp
        ${SRC_DIR}/transport/pluto_io.cpp
        ${SRC_DIR}/core/runtime_config.cpp
        ${SRC_DIR}/core/ini.cpp
        ${PROJECT_SOURCE_DIR}/lib/dsp/fft.cpp
    )
    target_include_directories(jammer PRIVATE ${INCLUDE_DIR} ${PROJECT_SOURCE_DIR}/lib)
    target_compile_definitions(jammer PRIVATE SDR_HAVE_IMPLOT=1)
    target_link_libraries(jammer PRIVATE imgui implot ${SDL2_LIBRARIES})
    if(SoapySDR_FOUND)
        target_compile_definitions(jammer PRIVATE SDR_HAVE_SOAPY=1)
        target_link_libraries(jammer PRIVATE ${SoapySDR_LIBRARIES})
        target_include_directories(jammer PRIVATE ${SoapySDR_INCLUDE_DIRS})
    endif()
    if(OpenMP_CXX_FOUND)
        target_link_libraries(jammer PRIVATE OpenMP::OpenMP_CXX)
    endif()
endif()

# ---- Офлайн RDS-декодер (rds_decode) -------------------------------------
# Консольный инструмент: читает fm_capture.iq и декодирует RDS. Без GUI/SDR.
add_executable(rds_decode
    tools/rds_decode/main.cpp
    ${PROJECT_SOURCE_DIR}/lib/dsp/fft.cpp
)
target_include_directories(rds_decode PRIVATE ${INCLUDE_DIR} ${PROJECT_SOURCE_DIR}/lib)
