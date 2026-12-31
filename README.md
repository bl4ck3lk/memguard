# memguard

memguard watches the memory used by coding agent jobs on macOS. It runs as the
logged-in user. When a limit is exceeded, it sends `SIGKILL` to the selected job.
**A stop can lose unsaved work or leave files unfinished.** Preview the selection
before installing.

## Try it without stopping anything

Use a Mac with the Xcode Command Line Tools. From this directory, run

```sh
cc -O2 -o memguard memguard.c
./memguard --list
./memguard --dry-run --job 10 --mac 70 --every 100 --for 60
```

`--list` prints the current total and each job's process names, IDs and memory
use. A dry run prints the members of each job it would stop. Both modes leave
processes running. Run a typical workload during the preview. A live run uses
the same selection rules on fresh samples. The processes can change between
samples.

## Choose limits for this Mac

The example uses 10 and 70. Memory values labeled GB are multiples of 1,024³ bytes.

- **Job limit** (`--job`, default 10). Set it above the largest job you want to
  finish. memguard sums the physical footprints of the processes in each job.
  It stops the largest job above this limit first.
- **Mac limit** (`--mac`, default 70). Check `--list` during normal use. Allow
  room above that total for legitimate work. The estimate counts internal and
  wired memory plus compressed pages at their original size. It can exceed
  installed RAM. The threshold is fixed across Macs. A value of 70 may trigger
  too late on a small Mac or during normal use on a large one.
- **Minimum job size** (`--least`, default 2). If the Mac limit is exceeded,
  memguard can stop the largest job at or above this size, even if another
  program caused the increase. It waits two seconds between these stops.

Each direct command of a recognized agent starts a job. Its children share the
job. A nested agent stays out of the job and its own commands start separate
jobs. A known job member stays in its job after its parent exits, even if
the member still has a terminal. For background processes without a terminal,
memguard can also use inherited environment variable names. It retries failed
reads on the next scan. When it excludes a marked app in a common system or
Applications path, that exclusion extends to the app's helpers. A recognized
agent still starts its own jobs.

Recognition depends on process names, ancestry and environment markers.
A shared name or an inherited variable can cause a false match. Short-lived
parents can disappear between scans. Check the list on your system. To narrow
the defaults, pass comma-separated names such as `--agents claude,codex` and
`--marks CLAUDECODE,CODEX_THREAD_ID`. The default lists are in `memguard.c`.

## Install for your account

After previewing, pass your job and Mac limits to the installer, in that order.
Use your normal account. The installer builds the binary in `~/.local/bin`
and creates a LaunchAgent with your absolute paths. It refuses to overwrite
an existing installation.

```sh
sh install.sh 10 70
```

The guard starts at the next login. To start it now and check the log, run

```sh
launchctl bootstrap "gui/$(id -u)" "$HOME/Library/LaunchAgents/local.memguard.plist"
tail "$HOME/Library/Logs/memguard.log"
```

The LaunchAgent samples every 100 ms. A manual run defaults to 200 ms.
`--every` takes whole milliseconds, at least 20. Use `--for` to limit run time
in seconds and `--quiet` to suppress notifications. Without `--list` or
`--dry-run`, the binary runs **live**. An incomplete option stops startup.

`--log FILE` appends to a file instead of standard output. Stop records include
the reason, up to three process names and IDs, and the largest process's working
folder when available. They omit command lines and environment values. Check
paths before sharing logs. A failed scan skips that sample. A stop is reported
as complete only after a signal succeeds and a new scan finds no job members.

If a command ends with signal 9 or exit code 137, check the log for a matching
time and process. Reduce the workload before retrying a job stopped by memguard.

## Remove or change limits

If the service is running, unload it first. Then remove the installed files.
To change limits, install again with the new values. The log stays in place.

```sh
launchctl bootout "gui/$(id -u)/local.memguard"
rm "$HOME/Library/LaunchAgents/local.memguard.plist" "$HOME/.local/bin/memguard"
```

## Test

`sh tests/check.sh` checks job selection and failure reporting with simulated
processes and signals. It also tests command-line validation, small memory
allocations and installation in a temporary home. It leaves the running service
alone.

## License

[MIT](LICENSE).
