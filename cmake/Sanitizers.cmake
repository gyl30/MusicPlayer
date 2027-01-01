option(ENABLE_ASAN "Enable AddressSanitizer" OFF)
option(ENABLE_TSAN "Enable ThreadSanitizer" OFF)
option(ENABLE_UBSAN "Enable UndefinedBehaviorSanitizer" OFF)

if(NOT (ENABLE_ASAN OR ENABLE_TSAN OR ENABLE_UBSAN))
    return()
endif()
if(ENABLE_ASAN AND ENABLE_TSAN)
    message(FATAL_ERROR "AddressSanitizer 与 ThreadSanitizer 不能同时启用。")
endif()

if(MSVC)
    if(ENABLE_TSAN OR ENABLE_UBSAN)
        message(FATAL_ERROR "MSVC 配置不支持 ENABLE_TSAN/ENABLE_UBSAN，请使用 GCC 或 Clang。")
    endif()
    # MSVC 的 /RTC1 与 ASan 不兼容。
    string(REPLACE "/RTC1" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
    target_compile_options(musicplayer_options INTERFACE /fsanitize=address /Zi)
    target_link_options(musicplayer_options INTERFACE /INCREMENTAL:NO)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
    target_compile_options(musicplayer_options INTERFACE -fno-omit-frame-pointer -g)
    foreach(flag IN ITEMS
            "$<$<BOOL:${ENABLE_ASAN}>:-fsanitize=address>"
            "$<$<BOOL:${ENABLE_TSAN}>:-fsanitize=thread>"
            "$<$<BOOL:${ENABLE_UBSAN}>:-fsanitize=undefined>")
        target_compile_options(musicplayer_options INTERFACE "${flag}")
        target_link_options(musicplayer_options INTERFACE "${flag}")
    endforeach()
else()
    message(FATAL_ERROR "当前编译器未配置 sanitizer 参数。")
endif()
