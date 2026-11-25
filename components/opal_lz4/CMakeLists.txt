idf_component_register(SRCS "lz4.c" INCLUDE_DIRS ".")

# Only safe decompression is referenced by the firmware. Function-section GC
# drops compression APIs; lz4hc.c is used exclusively by the offline converter.
target_compile_definitions(${COMPONENT_LIB} PRIVATE LZ4_FORCE_MEMORY_ACCESS=0)
