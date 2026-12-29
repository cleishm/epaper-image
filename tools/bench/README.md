# Benchmark

This measures the library's speed as WebAssembly, including without a JIT. Some
browsers run WebAssembly without a JIT, as Safari does under some conditions.
A colour frame then takes tens of times longer, and the time follows the number
of WebAssembly operations run. A profile of a native build, or a run with a JIT,
can rank changes wrongly.

Build the module with Emscripten:

```sh
emcmake cmake -B build-wasm -DCMAKE_BUILD_TYPE=Release -DEPAPER_IMAGE_BUILD_BENCH=ON
cmake --build build-wasm --target epi_bench
```

Run it in `jsc`, the shell of Safari's engine, with the JIT off:

```sh
jsc --useJIT=0 tools/bench/run.js -- build-wasm/tools/bench/epi_bench.wasm
```

On Ubuntu, `jsc` is in the package `libjavascriptcoregtk-bin`. Without
`--useJIT=0` it runs with the JIT, as `node tools/bench/run.js ...` does.

To compare two versions, build each one and pass both modules. The runs alternate,
so other load on the machine affects both. A different colour hash means that the
output changed. `colour` less `undithered` is the dither's share of the time.

Times are for small synthetic images. Use them to compare builds, not to predict a
frame's time: that also depends on the image.

A module that uses WebAssembly SIMD does not load in `jsc` 2.52 with the JIT off, so
don't build the library with `-msimd128` for browsers that may have no JIT.
