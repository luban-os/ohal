# AGENTS.md

`luban-os/ohal` is Luban OS's openhal providers (README.md). Design: xlings'
`.agents/docs/2026-12-11-ecosystem-unified-design.md` (supplement three) and
`2026-12-13-openhal-device-model-design.md`.

- **Dependencies**: the standard library, mcpp-index's libraries, `openlifa.openhal` and base (by git
  and branch until base is released); never xlings, Luban or xdesk (`tools/lint.sh`, layers).
- **System headers** only in a provider's binding (`*/src/native`), one unit per system chosen by its
  manifest; no preprocessor branch elsewhere.
- **One package for one kind of device**, beneath `modules/`, with a `README.md` of at most 50 lines (`tools/lint.sh`,
  layout). What differs by system is a directory beneath its `src/native/`, never a package.
- **Tests** are mcpplibs.mtest programs (`tests/unit`, `modules/*/tests`) with `clause{"ID"}` over `tests/ledgers/`.
- **Privacy**: nothing identifies a person (`tools/lint.sh`).
- Commits: `<type>(<scope>): <description>`; CI passes on Linux (x86_64, aarch64), macOS and Windows.
