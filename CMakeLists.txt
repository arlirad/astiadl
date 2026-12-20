cmake_minimum_required(VERSION 3.20)

# ld.astia.so: the userspace ELF interpreter.  Built freestanding: it cannot
# depend on the libc it is meant to load.
project(astia_dl LANGUAGES C ASM)

# The entry stub and relocation encoding are per-architecture; the ELF and
# dynamic-section core is shared.
set(ASTIA_DL_ARCH "x86_64" CACHE STRING "Interpreter architecture")

add_library(ld_astia SHARED
        error.c
        ld.c
        ring.c
        aio_wait.c
        mode.c
        symcount.c
        ${CMAKE_CURRENT_SOURCE_DIR}/arch/${ASTIA_DL_ARCH}/start.S
        ${CMAKE_CURRENT_SOURCE_DIR}/arch/${ASTIA_DL_ARCH}/resolve.S)

target_include_directories(ld_astia PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/arch/${ASTIA_DL_ARCH}
        ${CMAKE_CURRENT_SOURCE_DIR}/../kernel/include
        ${CMAKE_CURRENT_SOURCE_DIR}/../libc/include
        ${CMAKE_CURRENT_SOURCE_DIR}/../libc/include/arch/${ASTIA_DL_ARCH})

if (ASTIA_DL_ARCH STREQUAL "aarch64")
    set(_astia_dl_arch_flags -mno-outline-atomics -mstrict-align)
elseif (ASTIA_DL_ARCH STREQUAL "i686")
    set(_astia_dl_arch_flags -mstackrealign)
elseif (ASTIA_DL_ARCH STREQUAL "armv7")
    set(_astia_dl_arch_flags -march=armv7-a -marm -mfloat-abi=soft)
    # ARMv7-A has no hardware integer divide on every profile, so clang emits
    # the EABI helpers (__aeabi_idiv and friends): link the arm-none-eabi
    # libgcc that provides them.  This is a static helper, not a runtime
    # dependency on the libc the loader loads.
    find_program(_astia_dl_arm_gcc NAMES arm-none-eabi-gcc)
    if (_astia_dl_arm_gcc)
        execute_process(
                COMMAND ${_astia_dl_arm_gcc} -print-libgcc-file-name
                OUTPUT_VARIABLE _astia_dl_arm_libgcc
                OUTPUT_STRIP_TRAILING_WHITESPACE
                ERROR_QUIET)
        if (_astia_dl_arm_libgcc AND EXISTS "${_astia_dl_arm_libgcc}")
            get_filename_component(_astia_dl_arm_libgcc_dir
                    "${_astia_dl_arm_libgcc}" DIRECTORY)
            target_link_libraries(ld_astia PRIVATE
                    "-L${_astia_dl_arm_libgcc_dir}" gcc)
        endif ()
    endif ()
elseif (ASTIA_DL_ARCH STREQUAL "ppc64")
    # No FP/vector state is saved for userspace yet, so keep the interpreter
    # off AltiVec/VSX even though the CPU supports it.
    set(_astia_dl_arch_flags
            -mcpu=power8 -mabi=elfv2 -mbig-endian -mno-altivec -mno-vsx)
elseif (ASTIA_DL_ARCH STREQUAL "ppc32")
    # 32-bit big-endian PowerPC (SysV ABI).  No FP/vector state is saved for
    # userspace, so keep the interpreter off AltiVec/VSX.
    set(_astia_dl_arch_flags -m32 -mbig-endian -mno-altivec -mno-vsx)
elseif (ASTIA_DL_ARCH STREQUAL "mips64")
    set(_astia_dl_arch_flags -mabi=64 -march=mips64r2 -mbig-endian)
    # The linker emits no dynamic relocations for local GOT slots, so the
    # interpreter relocates its own GOT at startup: reserve REL32 entries,
    # retarget them at the slots that need the bias, and apply DT_REL in
    # start.S (see arch/mips64/patch_got.py).
    target_sources(ld_astia PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/arch/mips64/got_reloc_slots.S)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_custom_command(TARGET ld_astia POST_BUILD
            COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_CURRENT_SOURCE_DIR}/arch/mips64/patch_got.py
                    $<TARGET_FILE:ld_astia>
            COMMENT "Retargeting reserved REL32 entries at the GOT")
else ()
    set(_astia_dl_arch_flags -mno-red-zone)
endif ()

target_compile_options(ld_astia PRIVATE
        -ffreestanding -fno-stack-protector -fno-plt -fno-builtin
        -fno-asynchronous-unwind-tables ${_astia_dl_arch_flags}
        -Wall -Wextra)

if (ASTIA_DL_ARCH STREQUAL "ppc64")
    target_link_options(ld_astia PRIVATE -fuse-ld=lld)
elseif (ASTIA_DL_ARCH STREQUAL "ppc32")
    # The bare-metal powerpc-unknown-elf driver delegates linking to the host
    # GCC; the Linux triple makes clang invoke ld.lld directly (ELF32 PPC).
    target_link_options(ld_astia PRIVATE -fuse-ld=lld -target powerpc-linux-gnu)
endif ()

target_link_options(ld_astia PRIVATE
        -nostdlib
        -Wl,-e,ld_start
        -Wl,--hash-style=sysv
        -Wl,-Bsymbolic
        -Wl,-z,now)

set_target_properties(ld_astia PROPERTIES
        OUTPUT_NAME "ld.astia"
        PREFIX ""
        SUFFIX ".so")

option(ASTIA_DL_BUILD_TESTS "Build host-side loader tests" OFF)

if (ASTIA_DL_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif ()
