# Architecture

PortForge is one process with two web servers, one for your sites and one for the
control panel, and a supervisor for the programs behind them. It is written in
C11; Mbed TLS is the only library.

## Modules

| Folder | Task |
| --- | --- |
| `src/pal` | Everything that differs between systems: sockets, threads, processes, files. One header, two implementations (Windows, POSIX). No other folder calls the operating system, except the Windows service and the tray icon. |
| `src/core` | HTTP parser and server, static files, TLS, gzip, thread pool, INI and JSON, paths, hashes |
| `src/bridges` | FastCGI and CGI client with the PHP process pool, reverse proxy, Java applications |
| `src/supervisor` | State machine for services, crash reports, port checks |
| `src/db` | MariaDB and MySQL: setup, start and stop, recovery, backups, inspector |
| `src/net` | Configuration, versions and rollback, hosts file |
| `src/debug` | Log writer, log tail |
| `src/admin` | Application, virtual hosts, panel API, sessions, client for the command line |
| `src/tray` | Windows tray icon |
| `panel` | HTML, CSS, JavaScript and translations; `cmake/EmbedPanel.cmake` turns them into C data |

Lower folders never include higher ones. Everything except `main.c`, the service and
the tray is one static library, which the tests link as well.

## A request

```mermaid
sequenceDiagram
  participant C as Client
  participant P as Poll thread
  participant W as Worker
  participant S as PHP process
  C->>P: connect
  P->>P: wait until data arrives
  P->>W: hand over readable connection
  W->>W: parse, choose site, check path
  W->>S: FastCGI request
  S-->>W: output, errors
  W-->>C: response
  W->>P: give back for keep-alive
```

- One thread holds all waiting connections. A worker is only busy while a request
  is really being handled, so idle or slow clients do not use up workers.
- The queue between them is limited. When it is full, new requests get a 503
  instead of waiting forever.
- Sockets never block. Every read and write has a deadline: 10 s for the complete
  head, 15 s of silence and at least 1 KB/s for a body, 30 s for a stuck write.
- The parser accepts only what the standard clearly allows. A request with an
  unclear end is refused and its connection closed.

The panel uses a second instance of the same server with its own workers. It
stays usable when all workers of the sites are busy.

## PHP

PortForge starts `php-cgi` processes, each on its own local port, and speaks
FastCGI with them.

- Each process handles one request at a time. The pool decides who is free.
  Requests that have to wait are served in the order they came.
- After `max_requests` a process ends by itself and is replaced; this is not
  counted as a crash.
- If a process dies before it has received the request, another one gets it. If it
  dies later, the client gets a 502, because repeating the request could do
  something twice.
- After `request_timeout` seconds the process is ended and the client gets a 504.
- Errors PHP writes to its error output end up in the log with the address of the
  request.

## Services

Each supervised program goes through the same states:

```mermaid
stateDiagram-v2
  [*] --> stopped
  stopped --> starting: start
  starting --> running: healthy
  starting --> backoff: timeout or crash
  running --> backoff: crash, hang, memory limit
  backoff --> starting: pause is over
  backoff --> failed: too many failures
  running --> stopping: stop
  stopping --> stopped
  failed --> starting: start
```

The pause grows from 0.5 to 30 seconds. After 8 failures in a row (3 for the
database) PortForge gives up until you start the service again. Each failure is
written to `logs/crashes` with exit code, limits, configuration context and the last lines
of output; `history.jsonl` keeps the overview across restarts.

PHP and Java belong to PortForge: they are in a job object on Windows and in their
own process groups with a parent-death signal on Linux, so nothing is left over if
PortForge is killed. **The database is different.** Ending it by force could
damage data, so it is started detached, never killed, and a new PortForge finds it
again through its process file.

## Database recovery

At every start:

1. Is a server already running on this data folder? Then it is taken over.
2. A marker file shows whether the last shutdown was clean. If not, stale process and
   socket files are removed.
3. If the server does not start, its error log is examined. Damaged Aria system
   tables or logs are repaired with `aria_chk` and the start is repeated.
4. If that does not help, the panel offers the rescue mode, which is
   `innodb_force_recovery` 1 to 3 with `read_only`. Higher levels can destroy data
   and are not offered.
5. *Rebuild* moves the data folder aside, creates a new one and imports a backup. If
   the import fails, the old folder comes back.

Restoring a backup first makes a safety backup and returns to it on failure.

## Configuration

`config/portforge.ini` is parsed strictly: unknown keys, invalid values and
conflicts are reported with their line. Saving works like this:

1. Check the new text. For `my.ini`, the database server checks it too.
2. Keep the current file in `config/history`.
3. Write a temporary file, flush it and rename it over the old one. After a power
   failure there is either the old or the new file, never half of one.
4. Apply it. If a service does not start with it, bring back the previous file.

Requests work on a snapshot of the configuration. A change creates a new snapshot;
the old one is freed after its last request.

## Control panel

The panel is made of plain JavaScript modules without a framework or build
step. Its files are part of the program, with an ETag for each. It polls a small
status document while it is visible and pauses in background tabs.

The API speaks JSON. `GET` never changes anything; every `POST` needs a session, a
CSRF token and `application/json`. The command line uses the same API with the token in
`run/control.token`.

Error messages in the API are English. The panel translates them with patterns in
`panel/lang/tr.json`, so messages with variable parts work as well.

## Tests

| Program | Tests |
| --- | --- |
| `unit` | Parsers, paths, configuration, hashes, recovery decisions |
| `fuzz` | Random and mutated input for every parser that reads foreign data |
| `server_test` | A real server: protocol, smuggling, slow clients, limits, TLS |
| `app_test` | The complete application with substitutes for PHP, Java and MariaDB that crash, hang or leak on demand, and with the real programs if available |
| `scripts_test.py` | Packaging, release notes and the hygiene check |

`app_test` also kills PortForge itself to test how the database is taken over.
