# AGENTS.md

`luban-os/ohal` implements [openhal](https://github.com/openlifa/openhal) for the systems there are: its providers of devices, and a
machine's devices ([README.md](README.md), [docs/architecture.md](docs/architecture.md)).

- **Dependencies**: the standard library, mcpp-index's libraries, `openlifa.openhal`, mvulkan's protocol and base (by git
  and commit until they are released); never xlings, Luban or xdesk (`tools/lint.sh`, layers).
- **System headers** only in a provider's binding (`*/src/native`), one unit per system chosen by its
  manifest; no preprocessor branch elsewhere.
- **One package for one kind of device**, beneath `modules/`, with a `README.md` of at most 50 lines (`tools/lint.sh`,
  layout). What differs by system is a directory beneath its `src/native/`, never a package.
- **Tests** are mcpplibs.mtest programs (`tests/unit`, `modules/*/tests`) with `clause{"ID"}` over `tests/ledgers/`.
- **Privacy**: nothing identifies a person (`tools/lint.sh`).
- Every change is a pull request, in English, without attribution lines; CI passes on Linux (x86_64, aarch64), macOS and Windows.
