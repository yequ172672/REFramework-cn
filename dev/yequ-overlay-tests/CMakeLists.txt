cmake_minimum_required(VERSION 3.20)

project(YequOverlayNativeTests LANGUAGES C CXX)

get_filename_component(RE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

set(MINHOOK_SOURCES
    "${RE_ROOT}/dependencies/minhook/src/buffer.c"
    "${RE_ROOT}/dependencies/minhook/src/hde/hde32.c"
    "${RE_ROOT}/dependencies/minhook/src/hde/hde64.c"
    "${RE_ROOT}/dependencies/minhook/src/hook.c"
    "${RE_ROOT}/dependencies/minhook/src/trampoline.c"
)

add_executable(yequ_overlay_tests
    main.cpp
    "${RE_ROOT}/src/mods/YequModOverlay.cpp"
    ${MINHOOK_SOURCES}
)

target_include_directories(yequ_overlay_tests PRIVATE
    "${RE_ROOT}/src"
    "${RE_ROOT}/shared"
    "${RE_ROOT}/dependencies/nlohmann"
    "${RE_ROOT}/dependencies/minhook/include"
    "${RE_ROOT}/dependencies/minhook/src/hde"
    "${RE_ROOT}/dependencies/spdlog/include"
)

target_compile_features(yequ_overlay_tests PRIVATE cxx_std_23)
target_compile_definitions(yequ_overlay_tests PRIVATE _WIN32_WINNT=0x0A00)
target_link_libraries(yequ_overlay_tests PRIVATE bcrypt)

if(MSVC)
    set_property(TARGET yequ_overlay_tests PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(yequ_overlay_tests PRIVATE /W4 /EHsc /bigobj)
endif()

enable_testing()
add_test(NAME yequ_overlay_native COMMAND yequ_overlay_tests)
