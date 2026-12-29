// Times one or more builds of bench.c (README.md). Runs in JavaScriptCore's jsc and in Node:
//
//   jsc --useJIT=0 tools/bench/run.js -- build-wasm/tools/bench/epi_bench.wasm [OTHER.wasm ...]
//   node tools/bench/run.js build-wasm/tools/bench/epi_bench.wasm [OTHER.wasm ...]

const inNode = typeof process !== 'undefined' && !!process.versions && !!process.versions.node;
const files = inNode ? process.argv.slice(2) : Array.from(globalThis.arguments || []);
const read = inNode ? (path) => require('fs').readFileSync(path) : (path) => readFile(path, 'binary');
const now = inNode ? () => performance.now() / 1000 : () => preciseTime();
const log = inNode ? console.log : print;

const REPEATS = 3;
const IMAGES = [['muted', 40], ['saturated', 220]];
const STAGES = ['resample', 'colour', 'undithered', 'grey'];

function load(path) {
    const module = new WebAssembly.Module(read(path));
    // Emscripten can import a few system functions, which the benchmarks never call.
    const imports = {};
    for (const { module: from, name } of WebAssembly.Module.imports(module)) {
        (imports[from] ||= {})[name] = () => 0;
    }
    const e = new WebAssembly.Instance(module, imports).exports;
    if (e._initialize) e._initialize();
    return { path, e };
}

if (files.length === 0) throw new Error('usage: run.js BENCH.wasm [OTHER.wasm ...]');
const builds = files.map(load);

log('Seconds per megapixel (of the source for resample), the best of ' + REPEATS);
log(['image'.padEnd(10), ...STAGES.map((s) => s.padStart(10)), '  colour hash  build'].join(' '));
for (const [image, spread] of IMAGES) {
    for (const b of builds) {
        b.best = {};
        b.e.bench_prepare(spread);
    }
    // One build after the other within a repeat, so that a busy machine slows them all alike.
    for (let i = 0; i < REPEATS; i++) {
        for (const b of builds) {
            for (const stage of STAGES) {
                const start = now();
                const rows = b.e['bench_' + stage]();
                const seconds = now() - start;
                if (rows <= 0) throw new Error(`${b.path}: ${stage} failed`);
                b.best[stage] = Math.min(b.best[stage] ?? Infinity, seconds);
                if (stage === 'colour') b.hash = (b.e.bench_hash() >>> 0).toString(16).padStart(8, '0');
            }
        }
    }
    for (const b of builds) {
        const mp = (s) => (s === 'resample' ? b.e.bench_source_pixels() : b.e.bench_pixels()) / 1e6;
        const cells = STAGES.map((s) => (b.best[s] / mp(s)).toFixed(2).padStart(10));
        log([image.padEnd(10), ...cells, `  ${b.hash}   `, b.path].join(' '));
    }
}
