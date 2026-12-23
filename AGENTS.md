# Instructions for tree-sitter-lamb

## Version

**Every change raises the version**, in the commit that makes the change. This holds for
`grammar.js`, `src/`, the tests and the bindings alike.

- Raise the last number by one: `0.1.0` becomes `0.1.1`. One commit, one step.
- The number stands in four files, which always agree: `package.json`, `Cargo.toml`,
  `pyproject.toml` and `Makefile` (`VERSION`).
- `sync-grammar.sh` of the Zed extension commits everything and pushes, so raise the
  version before you run it.
- The extension pins a revision of this grammar, so its version goes up too.
