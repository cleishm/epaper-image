# epi_bench.wasm: the speed benchmark (README.md). Emscripten only.
add_executable(epi_bench bench.c)
target_link_libraries(epi_bench PRIVATE epaper_image::epaper_image)
target_compile_options(epi_bench PRIVATE -Wall -Wextra)
target_link_options(epi_bench PRIVATE -sSTANDALONE_WASM=1 --no-entry)
set_target_properties(epi_bench PROPERTIES
    SUFFIX ".wasm"
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
)
