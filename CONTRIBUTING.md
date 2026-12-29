# Contributing

Bug reports and patches are welcome. For anything that adds a feature, open an
issue first: hum is meant to stay small enough to read in an evening.

## Building and testing

    make            # needs libmpv, libcurl, pkg-config
    make check      # also tmux and python3

The tests drive the real program in tmux against a stand-in for YouTube in
`tests/server.py`. They never touch the network. For memory bugs:

    make clean
    make check CFLAGS='-std=c99 -g -O1 -fsanitize=address,undefined'

## Where things are

- `hum.c` is the program, top to bottom: files, API, page parsing, jobs, views,
  queue, mpv, commands, drawing, input
- `json.c` is the JSON reader
- `config.def.h` holds the defaults; `config.h` is your own copy

Every feature is a command in the `cmds` table. Keys, `:` and `hum -c` all run
commands, so a new feature is one function and one line there. Only the main
thread touches state: slow work goes in a job, and `finish` applies its result.

## Style

C99, tabs, the return type on its own line, comments that say why. No new
dependencies. A bug fix comes with a check in `tests/run.sh` that fails
without it.

## Releasing

Set `VERSION` in the Makefile, add a section to `CHANGELOG.md`, commit, then

    git tag v0.2.0 && git push origin v0.2.0

The release workflow tests the tarball and publishes it with its checksum.
