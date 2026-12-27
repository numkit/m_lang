# `numkit/m_lang`

[![License: 0BSD](https://img.shields.io/badge/License-0BSD-blue.svg)](LICENSE)

MATLAB-compatible (`.m`) language frontend, compiler, bytecode VM, runtime, and pure-`keel` C++20 AOT/JIT codegen backend for NumKit.

## Targets

- `numkit_m_lang` (`numkit::m_lang`) — Lexer, parser, AST, bytecode compiler, stack VM, runtime context, debugger backend, and `ILanguageBackend` implementation.
- `numkit_m_lang_codegen` (`numkit::m_lang_codegen`) — Type/shape inference, monomorphization, typed lowering IR, pure-`keel` C++20 emitter, JIT driver, and `IAotLanguageBackend` registration (`NUMKIT_M_LANG_BUILD_CODEGEN=ON`).

## Architecture

`m_lang` is an independent L2 vertical slice depending only on L1 (`numkit_engine`, optionally `numkit_codegen_core`) and L0 (`keel`, `numkit_value`, `numkit_sys`). It has zero dependencies on `nk_lang` or `bundle`.

Internal DAG (`src/`):
- `common/` -> `{}`
- `frontend/` -> `common/`
- `compiler/` -> `common/`, `frontend/`
- `vm/` -> `common/`
- `runtime/` -> `common/`, `frontend/`, `compiler/`, `vm/`
- `lang/` -> `common/`, `frontend/`, `runtime/`
- `codegen/` -> `{}` (public API + `numkit_codegen_core`)

All sources and public headers strictly follow `keel` guidelines (zero STL / `std::`, zero raw integer or floating-point types, zero warnings).

## Build & Test

```bash
cmake -S . -B build -DNUMKIT_BUILD_TESTS=ON -DNUMKIT_M_LANG_BUILD_CODEGEN=ON
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

To build the biquad codegen benchmark:

```bash
cmake -S . -B build -DNUMKIT_BUILD_BENCHMARKS=ON -DNUMKIT_M_LANG_BUILD_CODEGEN=ON
cmake --build build --config Release --target biquad_codegen_bench
```
