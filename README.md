# PortForge

[English (Default) | [Türkçe](README.tr.md)]

[![CI](../../actions/workflows/ci.yml/badge.svg)](../../actions/workflows/ci.yml)
[![Release](../../actions/workflows/release.yml/badge.svg)](../../actions/workflows/release.yml)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
![C11](https://img.shields.io/badge/C-11-informational.svg)
![Windows, Linux, macOS](https://img.shields.io/badge/platform-Windows%20%7C%20Linux%20%7C%20macOS-lightgrey.svg)

PortForge runs PHP, Java and static sites on your computer and looks after a
MariaDB or MySQL database for them. It is a small native program written from
scratch in C11, with its own web server, FastCGI client, process supervisor and
control panel. When a PHP process, a Java application or the database crashes,
PortForge restarts it, repairs what it can and tells you what happened.

- **One program, no installation needed.** The core is a single file of about
  1 MB that needs nothing but the operating system. Everything it stores is in
  one folder.
- **Private by default.** Sites and panel listen on `127.0.0.1` until you
  decide otherwise, and then only the sites you pick are visible.
- **A database that survives accidents.** Crash recovery, a read-only rescue
  mode, automatic backups and a rebuild that never deletes the damaged files.
- **Mistakes in a configuration do not take anything down.** Files are checked
  first, saved atomically and rolled back when a service does not start.
- **Control panel in English and Turkish**, light and dark.

## Contents

- [How it compares](#how-it-compares)
- [Installation](#installation): [Windows](#windows), [Linux](#linux), [macOS](#macos), [from source](#from-source)
- [Quick start](#quick-start)
- [Control panel](#control-panel)
- [Domains and HTTPS](#domains-and-https)
- [Open sites to your network](#open-sites-to-your-network)
- [Configuration](#configuration) and [command line](#command-line)
- [When something breaks](#when-something-breaks)
- [Architecture](#architecture) and [security model](#security-model)
- [Troubleshooting](#troubleshooting)
- [Development](#development)

## How it compares

|  | PortForge | XAMPP |
| --- | --- | --- |
| Web server | its own, HTTP/1.1 and HTTPS | Apache httpd |
| PHP | FastCGI processes, supervised | Apache module or CGI |
| Java | runs your JAR files, or forwards to any port | Tomcat (Windows) |
| Database | MariaDB or MySQL, supervised | MariaDB |
| After a crash | restarts by itself, keeps a report | you restart it |
| Damaged database | rescue mode and guided rebuild | manual repair |
| Configuration mistakes | refused, or rolled back | service does not start |
| Certificates for local domains | created automatically | created by hand |
| Port already in use | names the program, moves with one click | names the program (Windows) |
| Reachable from the network | off, then per site | depends on the Apache configuration |
| `.htaccess`, Apache modules | **no** | yes |
| Database management | tables, SQL console, backups | phpMyAdmin |
| Perl, FTP and mail server | **no** | yes, depending on the system |

If your project depends on `.htaccess` rules or Apache modules, XAMPP fits
better. Most frameworks only need "send everything that is not a file to
`index.php`", which is one setting in PortForge.

PortForge is meant for development and small private servers. It speaks HTTP/1.1
and does not offer HTTP/2, load balancing or a cache.

## Installation

Download the file for your system from the [latest release](../../releases/latest).
`SHA256SUMS.txt` there has the checksums.

### Windows

Windows 10 (version 1809 or later) or 11, 64-bit.

**Installer**

1. Run `PortForge-vX.Y.Z-windows-x64-setup.exe`. The programs are not
   code-signed, so SmartScreen may warn you. Compare the checksum
   (`Get-FileHash .\PortForge-*.exe`), then choose *More info*, *Run anyway*.
2. Choose *Install for me only* (no administrator rights) or *for all users*.
3. Choose the components. *Standard* also downloads PHP and MariaDB from their
   publishers and verifies them, *Everything* adds a Java runtime, and *Only
   PortForge* downloads nothing.
4. Choose the tasks: a desktop shortcut, starting with Windows and, if you
   install for all users, a Windows service and a firewall rule for private
   networks. All system changes are off until you tick them.
5. Finish. The control panel opens in your browser.

PHP and MariaDB need the
[Microsoft Visual C++ Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe).
Most computers already have it; the installer tells you if yours does not.

Uninstalling asks what to do with your sites and databases and keeps them unless
you tick the box to delete them.

**Portable**

1. Unpack `PortForge-vX.Y.Z-windows-x64-portable.zip` where you like, for
   example on a USB drive.
2. Unpack PHP and MariaDB into its `runtimes` folder; `runtimes\README.txt`
   says which downloads fit.
3. Start `portforge-tray.exe`. All data stays in this folder.

### Linux

**Debian and Ubuntu** (x64, Ubuntu 22.04 or Debian 12 and later)

```sh
sudo apt install ./PortForge-vX.Y.Z-linux-x64.deb
```

`php-cgi` and `mariadb-server` are recommended packages, so `apt` installs them
too (`--no-install-recommends` leaves them out). Debian and Ubuntu start their own
MariaDB on port 3306. PortForge runs a separate one with its own data, so turn
the other one off, or give PortForge another port in *Settings*:

```sh
sudo systemctl disable --now mariadb
```

**Other distributions** (x64, glibc 2.35 or later)

```sh
tar xzf PortForge-vX.Y.Z-linux-x64.tar.gz
cd PortForge-vX.Y.Z-linux-x64
./install.sh
```

Without root this installs into `~/.local`, with `sudo` into `/usr/local`. Get
`php-cgi`, MariaDB and Java from your distribution; PortForge finds them in the
`PATH`.

Start it with `portforge`, or with every sign-in:

```sh
systemctl --user enable --now portforge    # .deb package
./install.sh --service                     # archive
```

### macOS

Apple silicon (`macos-arm64`) or Intel (`macos-x64`):

```sh
tar xzf PortForge-vX.Y.Z-macos-arm64.tar.gz
cd PortForge-vX.Y.Z-macos-arm64
./install.sh
```

The program is not notarized by Apple. If macOS refuses to run a file you
downloaded with a browser, compare its checksum with `shasum -a 256` and then
remove the download mark: `xattr -d com.apple.quarantine bin/portforge`.

PHP and MariaDB come from [Homebrew](https://brew.sh): `brew install php mariadb`.
`./install.sh --service` starts PortForge whenever you sign in.

### From source

You need CMake 3.20 or later and a C11 compiler: MSVC 2022, MinGW-w64, GCC or
Clang. CMake downloads Mbed TLS, the only library, and verifies its checksum.

Clone this repository, then in its folder:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

The program is `build/portforge` (with Visual Studio
`build\Release\portforge.exe`). On Linux and macOS `installer/unix/install.sh`
installs it from there. `make`, `make test` and `make asan` are shortcuts.

| Option | Default | Meaning |
| --- | --- | --- |
| `PF_ENABLE_TLS` | `ON` | HTTPS; without it nothing is downloaded |
| `PF_BUILD_TESTS` | `ON` | the test programs |
| `PF_BUILD_TRAY` | `ON` | the Windows tray icon |
| `PF_WERROR` | `OFF` | warnings are errors |
| `PF_SANITIZE` | `OFF` | AddressSanitizer and UndefinedBehaviorSanitizer |
| `PF_MBEDTLS_SOURCE_DIR` | | an unpacked Mbed TLS, for building offline |

## Quick start

1. **Start PortForge** from the Start menu, with the tray icon or with
   `portforge` in a terminal, and open <http://127.0.0.1:8088>.
2. **Add a site.** *Sites*, *Add site*, name `shop`, domain `shop.localhost`,
   runs with *PHP*. PortForge creates the folder `sites/shop` with a first page.
3. **Open it** at <http://shop.localhost:8080> or, encrypted, at
   <https://shop.localhost:8443>. Browsers know that names ending in
   `.localhost` mean this computer.
4. **Start the database** on the *Overview* page. The first start takes a little
   longer because PortForge sets it up. Under *Settings* it can start every time.
5. **Create a database for the site.** In *Database*, open the query console,
   tick *Allow changes* and run these one after the other:

   ```sql
   CREATE DATABASE shop;
   CREATE USER 'shop'@'localhost' IDENTIFIED BY 'choose-a-password';
   GRANT ALL ON shop.* TO 'shop'@'localhost';
   ```

   ```php
   $db = new PDO('mysql:host=127.0.0.1;port=3306;dbname=shop;charset=utf8mb4', 'shop', 'choose-a-password');
   ```

**Laravel, Symfony, WordPress and others:** set the folder to the one that
contains `index.php` (often `public`) and *Fallback page* to `/index.php`.
**Single-page apps:** use the fallback page `/index.html`.

**Java:** choose *Java*, enter the JAR file and, if your framework needs it, the
argument `--server.port={port}`. PortForge picks a free port, passes it as `PORT`
and for `{port}`, waits until the application answers and restarts it if it
crashes or hangs.

**Node.js, Python and everything else:** choose *Proxy* and enter the address of
your development server, such as `http://127.0.0.1:5173`.

**Live reload:** for static sites, *Live reload* refreshes the browser whenever a
file changes.

## Control panel

| View | What it is for |
| --- | --- |
| **Overview** | Services with start, stop and restart; processor, memory, connections and requests; ports and who occupies them; the hosts file |
| **Sites** | Folders, domains, certificates and who may see each site |
| **Database** | Browse tables, run SQL (read-only unless you allow changes), see its health |
| **Recovery** | Condition of the database, backups, restore, rescue mode, rebuild and the history of every crash with its report |
| **Inspector** | Every HTTP request with headers and duration; logs of PortForge, PHP, Java and the database, by severity |
| **Configuration** | Edit `portforge.ini`, `php.ini` and `my.ini` with checks while you type, earlier versions and rollback |
| **Settings** | Network access, ports, runtimes, limits, the panel's password |

The panel is for this computer. To use it from another device in your network,
set a password, then set its address to `0.0.0.0` in *Settings*. From outside it
is only reachable over HTTPS.

## Domains and HTTPS

| Domain | What to do |
| --- | --- |
| `shop.localhost` | nothing, browsers resolve it |
| `shop.test`, `project.local` | *Overview*, *Update hosts file* |
| `*.shop.test` | covers all subdomains in PortForge; the hosts file has no wildcards, so also list the ones you need |
| `www.example.com` | point its DNS record to your computer, forward the port in your router and set your own certificate |

PortForge changes only its own marked block in the hosts file and saves a copy
in `backups` first. Public domains are never entered there.

Local domains get a self-signed certificate that PortForge creates and renews by
itself. The connection is encrypted, but browsers show a warning first because no
public authority signed it; for development you can simply continue. If the
warning gets in the way, let your system trust the site's file
`data/certs/local-….crt`, on your own computer only.

PortForge uses ports 8080 and 8443 because 80 and 443 are often taken or
reserved. On Windows you can simply change them in *Settings*. On Linux, allow it
first: `sudo sysctl net.ipv4.ip_unprivileged_port_start=80`. macOS reserves the
ports below 1024 for the administrator, so keep the defaults there.

## Open sites to your network

1. *Sites*: turn on *Network* for the sites others may see. All others answer
   only this computer.
2. *Settings*: choose *The network*. The page lists your addresses.
3. Allow PortForge in your firewall. On Windows the installer can add the rule.

Other devices reach a site by its name. If they cannot resolve it, set
`default_site` to the site that should answer to the plain address, for example
`http://192.168.1.20:8080`.

If your router forwards the port, the whole internet can reach these sites.
Read the [security model](#security-model) first.

## Configuration

Everything lives in one folder:

| System | Folder |
| --- | --- |
| Windows | `%LOCALAPPDATA%\PortForge` |
| Windows service | `%ProgramData%\PortForge` |
| Linux | `~/.local/share/portforge` |
| macOS | `~/Library/Application Support/PortForge` |
| Portable | the folder of the program |

`--home FOLDER` or the variable `PORTFORGE_HOME` choose another one.

```text
config/     portforge.ini, php.ini, my.ini and their earlier versions
sites/      your sites
data/       database, certificates, database accounts
backups/    database backups, copies of the hosts file
logs/       logs and crash reports
runtimes/   PHP, MariaDB and Java, if you put them here
```

`config/portforge.ini` is a plain text file; the panel and an editor can both
change it, and saved changes are applied at once. All settings with their
defaults are in [`portforge.ini.example`](config/portforge.ini.example):

```ini
[server]
mode = local
http_port = 8080

[site:shop]
domains = shop.localhost, shop.test
root = sites/shop/public
runtime = php
fallback = /index.php
```

PortForge looks for PHP, MariaDB and Java in the setting, then in `runtimes` in
its home folder, then in `runtimes` next to the program and finally in the
system's `PATH` (for Java, `JAVA_HOME` first).

## Command line

```text
portforge                          start (Ctrl+C stops everything cleanly)
portforge status                   what is running
portforge open                     open the control panel
portforge start|stop|restart NAME  NAME is http, php, java, database or all
portforge shutdown                 stop the running PortForge
portforge check                    validate the configuration
portforge hosts show|apply|remove  local domains in the hosts file
portforge service install          run as a Windows service (administrator)
portforge service uninstall
```

## When something breaks

| What happens | What PortForge does |
| --- | --- |
| A PHP process crashes | The request gets an error page, the others continue, a new process starts |
| A script runs too long | Its process is stopped, the client gets a 504 |
| A program uses too much memory | It is restarted and the limit is noted in the history |
| A service crashes again and again | Restarts with growing pauses, then stops trying and tells you |
| The computer loses power | At the next start PortForge clears stale lock files, repairs damaged Aria tables and system logs, and lets InnoDB recover |
| PortForge itself crashes | The database keeps running and is taken over again at the next start |
| The database does not start any more | See below |

**If the database is damaged**, open *Recovery*:

1. Turn on *Rescue mode*, level 1. The database starts read-only and skips
   damaged parts. Only go up to level 2 or 3 if it does not start.
2. *Back up now*.
3. *Rebuild from this* next to the backup. PortForge creates a new data folder
   and imports the backup. The damaged folder is kept next to it as
   `data/mariadb.damaged-…`, so nothing is lost if the backup is incomplete.

Database user accounts are not part of backups; create them again after a
rebuild. Automatic backups run every 24 hours, and the last 7 are kept. They are on
the same disk, so copy important ones elsewhere.

## Architecture

```mermaid
flowchart LR
  Browser -->|HTTP, HTTPS| Core
  You -->|127.0.0.1:8088| Panel
  subgraph PortForge
    Core[Web server and virtual hosts]
    Panel[Control panel]
    Dog[Supervisor]
    Panel --> Dog
  end
  Core -->|files| Static[Static sites]
  Core -->|FastCGI| PHP[PHP processes]
  Core -->|HTTP| Java[Java applications, other servers]
  Dog -.->|starts, checks, restarts| PHP
  Dog -.-> Java
  Dog -.-> DB[(MariaDB or MySQL)]
  PHP --> DB
  Java --> DB
```

One thread waits for all idle connections, a fixed number of workers answers
requests, and all queues and buffers have limits. PHP, Java and the database are
separate processes: if one of them crashes, the others and PortForge do not. More
in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Security model

- **Local by default.** Nothing listens on the network until you choose it, and
  each site has its own switch.
- **Panel.** Checks the host name of every request against DNS rebinding, uses
  `HttpOnly` and `SameSite=Strict` sessions with a CSRF token and slows down
  password guessing. Without a password, everybody who uses this computer can
  open it, so set one on a shared computer.
- **Requests.** Strict HTTP parsing against request smuggling and header
  injection; limits for headers, bodies, connections and time.
- **Files.** Paths are resolved before they are used, links that lead out of the
  site are refused, and hidden files (`.env`, `.git`), editor backups, SQL dumps
  and private keys are not delivered.
- **Database.** Listens on `127.0.0.1` with random passwords; the panel reads
  with a read-only account.

PortForge does not protect you from your own code: PHP and Java programs run with
your rights and can read your files. Do not run code you do not trust, and put
an established web server in front of PortForge if a site is public.
[SECURITY.md](SECURITY.md) has the details and explains how to report a
vulnerability.

## Troubleshooting

**The port is already in use.** *Overview*, *Ports* names the program and offers
a free port. On Windows, port 80 often belongs to IIS or another web server.

**PHP or the database says "a DLL is missing".** Install the
[Visual C++ Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe).

**"Not installed" next to PHP or the database.** PortForge did not find it. Unpack
it into `runtimes/php` or `runtimes/mariadb`, or set the path in *Settings*. PHP
has to contain `php-cgi`, not only `php`.

**My domain opens a different page or "No site uses this domain".** The name has to be listed
for the site under *Domains* and in the hosts file. Some browsers search for
names without a dot; type `http://` in front.

**`.htaccess` has no effect.** PortForge does not read it. For the usual rewrite
to `index.php`, set *Fallback page* to `/index.php`.

**A PHP extension is missing.** Add it under *Configuration*, `php.ini`, for example
`extension=imagick`. On Linux it comes as a package such as `php-imagick`.

**Uploads fail.** Raise `max_body_mb` in `portforge.ini` and
`upload_max_filesize` and `post_max_size` in `php.ini`.

**MySQL does not start on Ubuntu.** Ubuntu confines its `mysqld` with AppArmor to
`/var/lib/mysql`. Use the package `mariadb-server`, which is not restricted that
way.

**PortForge does not start.** Run `portforge check`, then `portforge` in a
terminal. The log is `logs/portforge.log` in the home folder.

**I forgot the panel's password.** Stop PortForge, delete the line
`password_hash` in `config/portforge.ini` and start it again.

## Development

```text
src/        core/ http server   bridges/ php, java, proxy   supervisor/   db/
            net/ config, sites   admin/ panel's API   debug/ logs   pal/ systems   tray/
panel/      HTML, CSS and JavaScript, built into the program
tests/      unit, protocol, fuzz and crash tests
installer/  Windows and Unix packages
scripts/    checks, packaging, release notes
```

The tests start real servers and processes and simulate crashes, broken
databases and malicious requests. See [CONTRIBUTING.md](CONTRIBUTING.md) and the
[changelog](CHANGELOG.md).

## License

[MIT](LICENSE). Notices of included software are in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
