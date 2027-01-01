include(CheckCXXCompilerFlag)
include(CheckCXXSourceCompiles)
include(CheckLinkerFlag)
include(CMakePushCheckState)

option(ENABLE_ZERO_CALL_USED_REGS "Clear used general-purpose registers on return in optimized builds" OFF)
set(optimized "$<CONFIG:Release,RelWithDebInfo,MinSizeRel>")

if(ENABLE_ZERO_CALL_USED_REGS)
    check_cxx_compiler_flag("-fzero-call-used-regs=used-gpr" MUSICPLAYER_HAS_ZERO_CALL_USED_REGS)
    if(NOT MUSICPLAYER_HAS_ZERO_CALL_USED_REGS)
        message(FATAL_ERROR "当前编译器不支持 -fzero-call-used-regs=used-gpr")
    endif()
    target_compile_options(musicplayer_options INTERFACE "$<${optimized}:-fzero-call-used-regs=used-gpr>")
endif()

if(MSVC)
    target_compile_options(musicplayer_options INTERFACE /GS /guard:cf)
    target_link_options(musicplayer_options INTERFACE /DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA /guard:cf)
    return()
elseif(NOT CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
    return()
endif()

function(musicplayer_try_flags)
    foreach(flag IN LISTS ARGN)
        string(MAKE_C_IDENTIFIER "MUSICPLAYER_HAS_${flag}" key)
        check_cxx_compiler_flag("${flag}" "${key}")
        if(${key})
            target_compile_options(musicplayer_options INTERFACE "${flag}")
        endif()
    endforeach()
endfunction()

musicplayer_try_flags(-fstack-clash-protection -fstack-protector-strong -fstrict-flex-arrays=3)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    musicplayer_try_flags(-fzero-init-padding-bits=all)
endif()
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    musicplayer_try_flags(-fcf-protection=full)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    musicplayer_try_flags(-mbranch-protection=standard)
endif()

target_compile_options(musicplayer_options INTERFACE
    "$<${optimized}:-fno-delete-null-pointer-checks;-fno-strict-overflow;-fno-strict-aliasing>")
check_cxx_compiler_flag(-ftrivial-auto-var-init=zero MUSICPLAYER_HAS_AUTO_VAR_INIT)
if(MUSICPLAYER_HAS_AUTO_VAR_INIT)
    target_compile_options(musicplayer_options INTERFACE "$<${optimized}:-ftrivial-auto-var-init=zero>")
endif()

check_cxx_source_compiles([=[
    #include <version>
    #ifndef __GLIBCXX__
    #error not libstdc++
    #endif
    int main() {}
]=] MUSICPLAYER_USES_LIBSTDCXX)
if(MUSICPLAYER_USES_LIBSTDCXX)
    target_compile_definitions(musicplayer_options INTERFACE _GLIBCXX_ASSERTIONS)
else()
    check_cxx_source_compiles([=[
        #include <version>
        #if !defined(_LIBCPP_HARDENING_MODE_FAST) || _LIBCPP_HARDENING_MODE != _LIBCPP_HARDENING_MODE_NONE
        #error unsupported or already hardened
        #endif
        int main() {}
    ]=] MUSICPLAYER_CAN_ENABLE_LIBCXX_FAST)
    if(MUSICPLAYER_CAN_ENABLE_LIBCXX_FAST)
        target_compile_definitions(musicplayer_options INTERFACE _LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST)
    endif()
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    foreach(level IN ITEMS 3 2)
        cmake_push_check_state(RESET)
        set(CMAKE_REQUIRED_FLAGS "-O2 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=${level}")
        check_cxx_source_compiles("
            #include <features.h>
            static_assert(__USE_FORTIFY_LEVEL == ${level});
            int main() {}
        " MUSICPLAYER_HAS_FORTIFY_${level})
        cmake_pop_check_state()
        if(MUSICPLAYER_HAS_FORTIFY_${level})
            target_compile_options(musicplayer_options INTERFACE
                "$<${optimized}:-U_FORTIFY_SOURCE;-D_FORTIFY_SOURCE=${level}>")
            break()
        endif()
    endforeach()

    target_compile_options(musicplayer_options INTERFACE -fPIE)
    target_link_options(musicplayer_options INTERFACE
        -pie -Wl,-z,noexecstack -Wl,-z,relro -Wl,-z,now -Wl,--as-needed -Wl,-z,nodlopen)
    check_linker_flag(CXX "-Wl,--no-copy-dt-needed-entries" MUSICPLAYER_HAS_NO_COPY_DT_NEEDED)
    if(MUSICPLAYER_HAS_NO_COPY_DT_NEEDED)
        target_link_options(musicplayer_options INTERFACE -Wl,--no-copy-dt-needed-entries)
    endif()
endif()
