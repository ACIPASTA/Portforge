# Changelog / Değişiklik günlüğü

All notable changes are listed here, following
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and
[Semantic Versioning](https://semver.org/). Every version has an English and a
Turkish part with the same entries; the release notes are generated from them
(`scripts/generate_release_notes.py`).

Önemli değişiklikler burada listelenir. Her sürümün aynı maddeleri içeren
İngilizce ve Türkçe bölümleri vardır; sürüm notları bunlardan üretilir.

## [1.0.2] - 2026-12-25

### English

#### Fixed

- Windows: PHP also finds its settings when the folder of PortForge contains
  letters outside the system's character set, such as a Cyrillic user name on an
  English Windows. Until now it ran without php.ini and without extensions.
- Requests that wait for a free PHP process are served in the order they came.
  On a busy site some were overtaken again and again and ended with error 503.
- macOS and Linux: a new setting is no longer refused because the web server's own
  port seemed to be in use. That could happen when a PHP process started just then.

### Türkçe

#### Düzeltildi

- Windows: PortForge'un klasör adında sistemin karakter kümesinde olmayan harfler
  varsa (örneğin İngilizce Windows'ta Türkçe "ğ" ya da Kiril harfli bir kullanıcı
  adı) PHP ayarlarını yine bulur. Eskiden php.ini ve eklentiler olmadan çalışıyordu.
- Boş bir PHP süreci bekleyen istekler geliş sırasıyla yanıtlanır. Eskiden yoğun
  bir sitede bazıları sürekli geride kalıp 503 hatasıyla sonuçlanabiliyordu.
- macOS ve Linux: yeni bir ayar, web sunucusunun kendi portu kullanımda göründüğü
  için artık reddedilmez. O sırada bir PHP süreci başlıyorsa bu olabiliyordu.

## [1.0.1] - 2026-12-25

### English

#### Fixed

- Windows: the database is closed properly before you sign out or shut down.
  Until now Windows ended it first, and it had to recover at the next start.
- macOS: PHP and Java programs also end when PortForge itself crashes or is
  killed, as they already did on Windows and Linux.
- macOS: checking whether PHP is ready no longer counts as one of the requests
  after which a PHP process is replaced.
- Linux and macOS: programs started at the same moment can no longer keep each
  other's pipes and ports open.
- macOS: every thread gets a stack of 2 MB, as much as large requests may need.

#### Changed

- Building with Visual Studio: all needed Windows headers are included directly,
  and MbedTLS uses the same C runtime as PortForge.

### Türkçe

#### Düzeltildi

- Windows: oturumu veya bilgisayarı kapattığınızda veritabanı önce düzgün biçimde
  kapatılır. Eskiden Windows onu PortForge'dan önce sonlandırıyordu ve sonraki
  açılışta kurtarma gerekiyordu.
- macOS: PortForge'un kendisi çökerse veya zorla kapatılırsa PHP ve Java
  programları da kapanır; Windows ve Linux'ta zaten böyleydi.
- macOS: PHP'nin hazır olup olmadığının denetlenmesi, bir PHP sürecinin
  yenilenmeden önce yanıtladığı isteklerden sayılmaz.
- Linux ve macOS: aynı anda başlatılan programlar artık birbirlerinin veri
  kanallarını ve portlarını açık tutamaz.
- macOS: her iş parçacığı, büyük isteklerin gerektirebileceği 2 MB'lık yığın
  belleği alır.

#### Değişti

- Visual Studio ile derleme: gereken tüm Windows başlık dosyaları doğrudan
  eklenir ve MbedTLS, PortForge ile aynı C çalışma zamanını kullanır.

## [1.0.0] - 2026-12-24

### English

#### Added

- Web server written from scratch in C11: HTTP/1.1 with keep-alive, chunked
  bodies, ranges, ETags, gzip and HTTPS with automatic certificates for local
  domains or your own certificates for public ones.
- PHP through supervised FastCGI processes, one CGI process per request, or an
  external server such as php-fpm. A crashing script never takes the web server
  down.
- Java applications with automatic ports, health checks and clean shutdown, and
  a proxy for any other development server.
- Static sites with directory listings, fallback pages for single-page apps and
  live reload.
- Supervision of MariaDB or MySQL: clean shutdown, repair after power failures,
  read-only rescue mode, rebuild from a backup that keeps the damaged data, and
  scheduled backups.
- Watchdog with memory and time limits, growing pauses between restarts and a
  history of crashes with their reports.
- Port check that names the program that occupies a port and offers a free one.
- Control panel in English and Turkish with light and dark theme: services,
  sites, database browser and SQL console, recovery, HTTP inspector, logs,
  configuration editor and settings.
- Configuration files that are checked before they are saved, written
  atomically and rolled back when a service does not start with them.
- Virtual hosts with wildcards, and a hosts file manager that only touches its
  own block and saves a copy first.
- Windows installer with optional download of PHP, MariaDB and Java, portable
  edition, tray icon and Windows service; packages for Debian and Ubuntu, and
  archives for Linux and macOS.

#### Security

- Everything listens on 127.0.0.1 until you change it, and every site has its
  own switch for the network.
- The panel uses HttpOnly and SameSite sessions, CSRF tokens and host name
  checks, and refuses to be reachable from the network without a password.
- Strict request parsing, path resolution and limits protect against request
  smuggling, header injection, directory traversal and slow clients.

### Türkçe

#### Eklendi

- C11 ile sıfırdan yazılmış web sunucusu: kalıcı bağlantılar, parçalı gövdeler,
  aralık istekleri, ETag ve gzip destekli HTTP/1.1; yerel alan adları için
  otomatik, genel alan adları için kendi sertifikalarınızla HTTPS.
- Gözetim altındaki FastCGI süreçleriyle, istek başına bir CGI süreciyle veya
  php-fpm gibi harici bir sunucuyla PHP. Çöken bir betik web sunucusunu asla
  durdurmaz.
- Otomatik port atama, sağlık denetimi ve düzgün kapatma ile Java uygulamaları;
  diğer tüm geliştirme sunucuları için vekil sunucu (proxy).
- Klasör listeleme, tek sayfalı uygulamalar için yedek sayfa ve canlı yenileme
  destekli statik siteler.
- MariaDB veya MySQL gözetimi: düzgün kapatma, elektrik kesintisi sonrası onarım,
  salt okunur kurtarma kipi, hasarlı veriyi saklayarak yedekten yeniden kurma ve
  zamanlanmış yedekler.
- Bellek ve süre sınırları, giderek uzayan yeniden başlatma aralıkları ve
  raporlarıyla birlikte çökme geçmişi tutan gözcü.
- Portu kullanan programı adıyla gösteren ve boş bir port öneren port denetimi.
- Açık ve koyu temalı, İngilizce ve Türkçe kontrol paneli: hizmetler, siteler,
  veritabanı tarayıcısı ve SQL konsolu, kurtarma, HTTP izleyicisi, günlükler,
  yapılandırma düzenleyicisi ve ayarlar.
- Kaydedilmeden önce denetlenen, bölünmez biçimde yazılan ve bir hizmet onlarla
  başlamazsa geri alınan yapılandırma dosyaları.
- Joker karakterli sanal sunucular ve yalnızca kendi bölümünü değiştiren, önce
  kopya alan hosts dosyası yöneticisi.
- PHP, MariaDB ve Java'yı isteğe bağlı indiren Windows kurulum programı,
  taşınabilir sürüm, bildirim alanı simgesi ve Windows hizmeti; Debian ve Ubuntu
  paketi ile Linux ve macOS arşivleri.

#### Güvenlik

- Siz değiştirene kadar her şey yalnızca 127.0.0.1 adresini dinler; ağ erişimi
  her site için ayrı ayrı açılır.
- Panel HttpOnly ve SameSite oturumları, CSRF belirteçleri ve sunucu adı denetimi
  kullanır; parola belirlenmeden ağdan erişime açılmaz.
- Katı istek çözümleme, yol denetimi ve sınırlar; istek kaçakçılığına, başlık
  enjeksiyonuna, dizin dışına çıkmaya ve yavaş istemcilere karşı korur.

[1.0.2]: ../../releases/tag/v1.0.2
[1.0.1]: ../../releases/tag/v1.0.1
[1.0.0]: ../../releases/tag/v1.0.0
