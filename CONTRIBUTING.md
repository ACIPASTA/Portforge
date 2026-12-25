# Contributing

Bug reports, ideas and changes are welcome, in English or Turkish. Please report
security problems as described in [SECURITY.md](SECURITY.md).

## Reporting a bug

Say what you did, what you expected and what happened, with the PortForge
version, your system and the versions of PHP, MariaDB or Java. Helpful files are
`logs/portforge.log` and the report from *Recovery*, *Watchdog history*. Remove
private data from them first.

## Building and testing

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DPF_WERROR=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

`make asan` runs everything with AddressSanitizer and UndefinedBehaviorSanitizer.
The test programs can also be started directly, with a part of a test's name to
run only those:

```sh
build/tests/unit
build/tests/app_test "crash"
```

Two groups need real programs and are skipped without them:

| Variable | Value |
| --- | --- |
| `PF_TEST_PHP_CGI` | path to `php-cgi` |
| `PF_TEST_MARIADB_DIR` | folder of a MariaDB installation |

On Windows, `python scripts/fetch_runtimes.py --into runtimes php mariadb`
downloads both.

A test that runs for more than three minutes counts as hanging and ends the
program; `PF_TEST_SECONDS` sets another limit. On GitHub the workflows start
their steps through `scripts/ci.py`, which shows the reason of a failure on the
overview page of the run.

Before you open a pull request:

```sh
python3 scripts/check_hygiene.py    # secrets, personal data, unsafe functions
python3 scripts/check_panel.py      # translations and panel rules
python3 tests/scripts_test.py       # packaging and release scripts
```

`check_hygiene.py --deny "Your Name"` also looks for texts of your own.

## Code

- C11, warnings are errors in CI. Four spaces, up to about 130 characters.
- Everything public starts with `pf_`. Strings are UTF-8 and paths use `/`, also
  on Windows; only `src/pal` talks to the operating system.
- Use `pf_copy`, `pf_fmt` and `pf_buf` for text. They know the size of the target
  and report when something does not fit. `strcpy`, `strcat` and `sprintf` are not
  allowed.
- Every wait has a time limit, and every queue and buffer has a size limit.
- Data from outside, which includes PHP, Java and files, is checked where it
  enters.
- Every bug fix comes with a test that fails without it.
- No new libraries without discussing it first.

## Control panel

Plain HTML, CSS and JavaScript modules without build tools. Insert data as text,
never with `innerHTML`. Every text has an entry in `panel/lang/en.json` and
`panel/lang/tr.json`.

## Documentation and changelog

`README.md` and `README.tr.md` say the same, so change both. If you only speak one
of the languages, say so in the pull request and somebody will help. New entries
in `CHANGELOG.md` go into both language parts.

## Releases

1. Set the version in `VERSION` and add its entry to `CHANGELOG.md`.
2. Push a tag such as `v1.2.0`.

The release workflow builds, tests and packs everything, writes the notes from the
changelog and publishes the release. It stops if the tag, `VERSION` and the
changelog do not agree.
