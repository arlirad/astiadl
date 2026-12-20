add_executable(ld_ring_fork_test ring_fork_test.c ../ring.c)
target_compile_definitions(ld_ring_fork_test PRIVATE LD_RING_TEST)
target_include_directories(ld_ring_fork_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../../kernel/include
        ${CMAKE_CURRENT_SOURCE_DIR}/../../kernel/include/arch/${ASTIA_DL_ARCH}
        ${CMAKE_CURRENT_SOURCE_DIR}/../../libc/include
        ${CMAKE_CURRENT_SOURCE_DIR}/../../libc/include/arch/${ASTIA_DL_ARCH})
add_test(NAME astia_dl_ring_fork COMMAND ld_ring_fork_test)
