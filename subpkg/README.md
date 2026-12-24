# subpkg

The official package manager for the **SUB** programming language (`sub-lang`), written in SUB itself.

`subpkg` manages project manifests (`sub.json`), lockfiles with SHA-256 integrity (`sub.lock`), SemVer dependency resolution, local/global `.sub_pkgs/sb/` package installation, and project lifecycle commands (`new`, `init`, `add`, `remove`, `install`, `update`, `run`, `build`, `test`, `check`, `clean`).

## Requirements

- SUB toolchain (`sub`, `subc`, `subi` v1.0.12+) installed on `PATH` (see [sub-lang](https://lang.subhobhai943.xyz))
- `git` (only required when installing `github:` or `git+https://` dependencies)

## Quick Start

Run directly with `subi`:

```bash
subi subpkg.sb --help
```

Or install system-wide via `make install`:

```bash
sudo make install
subpkg --help
```

## Usage

### Create a new project

```bash
subpkg new my-app
cd my-app
subpkg run
subpkg test
subpkg build
```

### Initialize an existing directory

```bash
subpkg init
```

### Add & manage dependencies

Packages are installed into `.sub_pkgs/sb/` (or `$SUB_HOME/sb/` / `~/.sub_pkgs/sb/` with `-g` / `--global`), which `sub`, `subc`, and `subi` resolve automatically on `import "<name>"`.

```bash
# Local .sb module or package directory
subpkg add ./libs/mylib.sb
subpkg add ../my-pkg

# GitHub repository (optional @tag or @branch)
subpkg add github:user/repo
subpkg add github:user/repo@v1.0.0

# Direct HTTPS .sb file (verified via OpenSSL TLS)
subpkg add https://example.com/libs/utils.sb

# Registry package with SemVer constraint
subpkg add json-parser@^1.0.0

# Development dependency
subpkg add test-helpers --dev

# Global installation
subpkg add -g github:user/repo
```

### Other commands

| Command | Description |
|---|---|
| `subpkg install [--frozen-lockfile\|--prod]` (`i`) | Install all dependencies from `sub.json` and update `sub.lock` (or fail on mismatch with `--frozen-lockfile`) |
| `subpkg remove <name>` (`rm`) | Uninstall a package and remove it from `sub.json` / `sub.lock` |
| `subpkg update [name]` | Re-resolve and update installed packages safely (stages before replacing) |
| `subpkg verify` | Verify installed packages against SHA-256 integrity hashes in `sub.lock` |
| `subpkg outdated [--json]` | Compare locked registry package versions against wanted and latest versions |
| `subpkg tree [--prod] [--depth n]` | Display the resolved dependency tree |
| `subpkg search [query]` | Search packages in the configured registry |
| `subpkg list [--json]` (`ls`) | Show declared dependencies, lockfile versions, and installed packages |
| `subpkg info <name>` | Inspect an installed package |
| `subpkg run [script\|-- args]` | Run `main` entrypoint or a named script in `sub.json` (forwards flags including `--help`) |
| `subpkg build [--native\|--via-c\|--target <t>]` | Compile `main` using `subc` |
| `subpkg test [pattern]` | Run `.sb` test files in `tests/` (with optional substring filter) |
| `subpkg check` | Run `sub --check` across project sources |
| `subpkg clean [--all]` | Remove `build/` and stale staging entries (plus `.sub_pkgs/` with `--all`) |

## Registry Configuration

Set `SUBPKG_REGISTRY` to a local `registry.json` path or an `https://` URL (defaults to `~/.sub_pkgs/registry.json` if present):

```json
{
  "packages": {
    "greeter": {
      "versions": {
        "1.0.0": { "source": "https://example.com/greeter-1.0.0.sb" },
        "1.2.3": { "source": "github:user/greeter@v1.2.3" }
      }
    }
  }
}
```

## Running Tests

```bash
make test
# or
subi tests/subpkg_test.sb
```
