# Security

## Reporting a vulnerability

Please do not open a public issue. Use **Security, Report a vulnerability** on
this repository's GitHub page; only the maintainers can read such a report.

Describe the version, the operating system, what an attacker can do and how to
reproduce it. You will get an answer as soon as a maintainer has read it, and
credit in the changelog if you want it. Security fixes are made for the latest
release.

*Türkçe bildirimler de memnuniyetle kabul edilir.*

## What PortForge protects against

PortForge is a development environment and a small private server. These
attackers are taken into account:

- **A website you visit** that tries to reach the panel or your sites through
  your browser.
- **A device in your network**, when you open sites to the network.
- **A visitor** who sends malformed, malicious or endless requests.
- **Another user of the same computer**, if you set a panel password.

### Network

- Sites and panel listen on `127.0.0.1` by default. In network mode, sites
  without `network = on` answer other devices with 403.
- Unknown host names are refused (421), which also stops DNS rebinding.
- The panel is reachable from another device only if its address was changed, a
  password is set, the connection is HTTPS and the device is in a private
  network.
- MariaDB and PHP processes listen on `127.0.0.1` only. A Java application decides
  for itself where it listens; PortForge asks Spring Boot applications to use
  `127.0.0.1`.

### Control panel

- Sessions are random 256-bit values in `HttpOnly`, `SameSite=Strict` cookies.
  Every change needs the session's CSRF token in the `X-CSRF-Token` header, and
  requests from other origins are refused.
- Passwords are stored as PBKDF2-HMAC-SHA-256 with 210,000 rounds and a random
  salt. After five wrong attempts, further ones have to wait.
- **Without a password, every program and every user on this computer can open
  the panel**, which means changing sites, running SQL and starting programs.
  That is convenient on a computer only you use. Set a password on any other.
- A strict content security policy allows only the panel's own files. The panel
  inserts all data as text, never as HTML.
- The command line and the tray icon use a random token in
  `run/control.token` that only your account can read.

### Requests

- `Content-Length` together with `Transfer-Encoding`, repeated or signed
  lengths, folded headers, bare line feeds and invalid characters are refused,
  so no two parsers can disagree about where a request ends.
- Header values never contain line breaks, in either direction, including those
  that PHP and Java programs send.
- Defaults: 32 KB and 100 header lines, 10 s for the head, 15 s of silence and
  1 KB/s at least for the body, 64 MB per body, 256 connections per address.
- `Proxy` request headers do not reach scripts (httpoxy), and `X-Forwarded-*`
  headers from outside are replaced.

### Files

- Paths are decoded once, normalized and resolved. The result must lie in the
  site's folder, also when links are involved.
- `..`, encoded separators, zero bytes, device names, short names and alternate
  data streams of Windows are refused.
- Hidden files such as `.env` and `.git`, editor backups, SQL dumps and private
  keys are not delivered.
- PHP is only called for files that exist, so `picture.jpg/x.php` runs nothing.

### Database

- Accounts get random passwords, stored in files that only your account can read.
- The panel browses tables with an account that can only read. Changing data
  needs a separate choice for each query.

### Supply chain

- Mbed TLS is the only library. Its version and SHA-256 are fixed.
- The Windows installer downloads PHP, MariaDB and Java over HTTPS and refuses
  files whose SHA-256 differs from the one written in the installer.
- Release files come from the public workflow in this repository, with a list of
  checksums. They are not code-signed.

## What it does not protect against

- **Your own programs.** PHP and Java run with your rights (or those of the
  Windows service). PortForge isolates crashes, not malicious code.
- **Everybody with your account.** They can read the same files as PortForge.
- **Denial of service by many computers.** There are limits per address and in
  total, but no protection against large attacks.

For a site that is open to the internet, put an established web server or
proxy in front, keep PHP and MariaDB up to date and use separate database
accounts for every site.
