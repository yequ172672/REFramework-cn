cmake_minimum_required(VERSION 3.20)

project(WardrobeAdapterBridgeTests LANGUAGES CXX)

get_filename_component(RE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

# Link the bridge implementation directly.  This deliberately does not link
# or load REFramework/dinput8, Lua, the game, or any native plugin host.
add_executable(wardrobe_adapter_tests
    main.cpp
    "${RE_ROOT}/src/WardrobeAdapterBridge.cpp"
)

target_include_directories(wardrobe_adapter_tests PRIVATE "${RE_ROOT}/src")
target_compile_features(wardrobe_adapter_tests PRIVATE cxx_std_20)

if(MSVC)
    set_property(TARGET wardrobe_adapter_tests PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(wardrobe_adapter_tests PRIVATE /W4 /EHsc)
endif()

enable_testing()
add_test(NAME wardrobe_adapter_bridge COMMAND wardrobe_adapter_tests)
