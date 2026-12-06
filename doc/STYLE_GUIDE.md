# Capy Documentation Style Guide

Write like a warm, direct C++ mentor explaining a library to a colleague. Assume they know C++20 basics (RAII, templates, move semantics, lambdas) without knowing coroutine internals.

## Voice and structure

- Lead with why a feature exists and show working code early, before diving into mechanics.
- Vary sentence rhythm naturally. Keep explanations concrete and active rather than stiff or formulaic.
- Use standard C++ terminology: error, error code, task, executor, execution context, stop token, stream, I/O awaitable. Avoid invented terms such as contingency or await-returns.
- Never use em dashes or double dashes in prose - use a single dash (` - `) instead. Never include local workstation paths.

## Code examples and blocks

- Full tutorials and multi-line runnable examples live in compiled files under `test/doc/` or `example/`, included with `include::example$...[tag=...]`.
- Short 2-5 line call-shape or syntax illustrations may be written inline in `[source,cpp]` blocks.
- Tag non-compiling sketches with `role=pseudocode` and foreign-library snippets with `role=external`.
- Tag literal program output listings with `role=output` and ASCII diagrams with `role=figure`.

## Links and AsciiDoc

- Link library APIs with `cpp:symbol[]` (using `namespace capy = boost::capy;` in example code), while freely showing call shapes and return types inline when teaching.
- Escape C++ attributes inside backticks as `` `\[[...]]` `` so Asciidoctor renders them literally instead of registering an inline anchor.
