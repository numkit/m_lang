# `numkit/m_lang`

[![License: 0BSD](https://img.shields.io/badge/License-0BSD-blue.svg)](LICENSE)

MATLAB-compatible (`.m`) language frontend, compiler, bytecode VM, and runtime for NumKit. AOT/JIT code generation lives in the companion repository `numkit/m_codegen`.

## Targets

- `numkit_m_lang` (`numkit::m_lang`) — Lexer, parser, AST, bytecode compiler, stack VM, runtime context, debugger backend, and `ILanguageBackend` implementation.

## Architecture

`m_lang` is an independent L2 vertical slice depending only on L1 (`numkit_engine`) and L0 (`keel`, `numkit_value`, `numkit_sys`). It has zero dependencies on `codegen`, `nk_lang`, or `bundle`.

Internal DAG (`src/`):
- `common/` -> `{}`
- `frontend/` -> `common/`
- `compiler/` -> `common/`, `frontend/`
- `vm/` -> `common/`
- `runtime/` -> `common/`, `frontend/`, `compiler/`, `vm/`
- `lang/` -> `common/`, `frontend/`, `runtime/`

All sources and public headers strictly follow `keel` guidelines (zero STL / `std::`, zero raw integer or floating-point types, zero warnings).

## Build & Test

```bash
cmake -S . -B build -DNUMKIT_BUILD_TESTS=ON
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

## SAST Tools

[PVS-Studio](https://pvs-studio.com/en/pvs-studio/?utm_source=website&utm_medium=github&utm_campaign=open_source) — static analyzer for C, C++, C#, and Java code.
