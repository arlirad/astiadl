# The host test includes the real loader headers, so it needs the kernel and
# libc trees of an integration checkout.  A standalone astiadl clone has no
# siblings: skip the test instead of failing the configure.
set(ASTIA_DL_INTEGRATION_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." CACHE PATH
        "Integration tree root providing the kernel/ and libc/ headers")

if (NOT EXISTS "${ASTIA_DL_INTEGRATION_ROOT}/kernel/include/astia/api/aio.h" OR
    NOT EXISTS "${ASTIA_DL_INTEGRATION_ROOT}/libc/include/astia/api/aio.h")
    message(STATUS "Skipping astia_dl_ring_fork: no kernel/libc headers under ${ASTIA_DL_INTEGRATION_ROOT}")
    return()
endif ()

add_executable(ld_ring_fork_test ring_fork_test.c ../ring.c)
target_compile_definitions(ld_ring_fork_test PRIVATE LD_RING_TEST)
target_include_directories(ld_ring_fork_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${ASTIA_DL_INTEGRATION_ROOT}/kernel/include
        ${ASTIA_DL_INTEGRATION_ROOT}/kernel/include/arch/${ASTIA_DL_ARCH}
        ${ASTIA_DL_INTEGRATION_ROOT}/libc/include
        ${ASTIA_DL_INTEGRATION_ROOT}/libc/include/arch/${ASTIA_DL_ARCH})
add_test(NAME astia_dl_ring_fork COMMAND ld_ring_fork_test)
