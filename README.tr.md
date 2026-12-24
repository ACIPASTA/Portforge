# PortForge

[[English (Default)](README.md) | Türkçe]

[![CI](../../actions/workflows/ci.yml/badge.svg)](../../actions/workflows/ci.yml)
[![Sürüm](../../actions/workflows/release.yml/badge.svg)](../../actions/workflows/release.yml)
[![Lisans: MIT](https://img.shields.io/badge/lisans-MIT-blue.svg)](LICENSE)
![C11](https://img.shields.io/badge/C-11-informational.svg)
![Windows, Linux, macOS](https://img.shields.io/badge/platform-Windows%20%7C%20Linux%20%7C%20macOS-lightgrey.svg)

PortForge, bilgisayarınızda PHP, Java ve statik siteler çalıştırır, bu sitelerin
kullandığı MariaDB veya MySQL veritabanını da gözetir. C11 ile sıfırdan yazılmış
küçük bir yerel programdır; web sunucusu, FastCGI istemcisi, süreç gözetimi ve
kontrol paneli kendisine aittir. Bir PHP süreci, bir Java uygulaması ya da
veritabanı çöktüğünde PortForge onu yeniden başlatır, onarabildiğini onarır ve
size ne olduğunu söyler.

- **Tek program, kurulum şart değil.** Çekirdek, işletim sisteminden başka
  hiçbir şeye ihtiyaç duymayan yaklaşık 1 MB'lık tek bir dosyadır. Sakladığı her
  şey tek bir klasördedir.
- **Varsayılan olarak size özel.** Siz aksini seçene kadar siteler ve panel
  yalnızca `127.0.0.1` adresini dinler. Ağa açtığınızda da yalnızca seçtiğiniz
  siteler görünür.
- **Kazaları atlatan bir veritabanı.** Çökme sonrası kurtarma, salt okunur
  kurtarma kipi, otomatik yedekler ve hasarlı dosyaları asla silmeyen yeniden
  kurma.
- **Yapılandırma hataları hiçbir şeyi durdurmaz.** Dosyalar önce denetlenir,
  bölünmez biçimde kaydedilir ve bir hizmet açılmazsa geri alınır.
- **Türkçe ve İngilizce kontrol paneli**, açık ve koyu tema ile.

## İçindekiler

- [Karşılaştırma](#karşılaştırma)
- [Kurulum](#kurulum): [Windows](#windows), [Linux](#linux), [macOS](#macos), [kaynak koddan](#kaynak-koddan)
- [Hızlı başlangıç](#hızlı-başlangıç)
- [Kontrol paneli](#kontrol-paneli)
- [Alan adları ve HTTPS](#alan-adları-ve-https)
- [Siteleri ağınıza açma](#siteleri-ağınıza-açma)
- [Yapılandırma](#yapılandırma) ve [komut satırı](#komut-satırı)
- [Bir şeyler bozulduğunda](#bir-şeyler-bozulduğunda)
- [Mimari](#mimari) ve [güvenlik modeli](#güvenlik-modeli)
- [Sorun giderme](#sorun-giderme)
- [Geliştirme](#geliştirme)

## Karşılaştırma

|  | PortForge | XAMPP |
| --- | --- | --- |
| Web sunucusu | kendi sunucusu, HTTP/1.1 ve HTTPS | Apache httpd |
| PHP | gözetim altında FastCGI süreçleri | Apache modülü veya CGI |
| Java | JAR dosyalarınızı çalıştırır ya da istediğiniz porta yönlendirir | Tomcat (Windows) |
| Veritabanı | MariaDB veya MySQL, gözetim altında | MariaDB |
| Çökmeden sonra | kendiliğinden yeniden başlar, rapor saklar | siz yeniden başlatırsınız |
| Hasarlı veritabanı | kurtarma kipi ve adım adım yeniden kurma | elle onarım |
| Yapılandırma hataları | reddedilir ya da geri alınır | hizmet açılmaz |
| Yerel alan adları için sertifika | otomatik oluşturulur | elle oluşturulur |
| Kullanımdaki port | programı gösterir, tek tıkla taşır | programı gösterir (Windows) |
| Ağdan erişim | kapalı, sonra site bazında | Apache yapılandırmasına bağlı |
| `.htaccess`, Apache modülleri | **yok** | var |
| Veritabanı yönetimi | tablolar, SQL konsolu, yedekler | phpMyAdmin |
| Perl, FTP ve posta sunucusu | **yok** | var, sisteme göre değişir |

Projeniz `.htaccess` kurallarına veya Apache modüllerine dayanıyorsa XAMPP daha
uygundur. Çoğu framework ise yalnızca "dosya olmayan her şeyi `index.php`'ye
gönder" kuralına ihtiyaç duyar; bu, PortForge'da tek bir ayardır.

PortForge geliştirme ortamları ve küçük özel sunucular için tasarlandı.
HTTP/1.1 konuşur; HTTP/2, yük dengeleme ve önbellek sunmaz.

## Kurulum

Sisteminize uygun dosyayı [son sürümden](../../releases/latest) indirin. Sağlama
değerleri oradaki `SHA256SUMS.txt` dosyasındadır.

### Windows

64 bit Windows 10 (1809 veya sonrası) ya da Windows 11.

**Kurulum programı**

1. `PortForge-vX.Y.Z-windows-x64-setup.exe` dosyasını çalıştırın. Programlar kod
   imzası taşımadığından SmartScreen uyarabilir. Sağlama değerini
   karşılaştırın (`Get-FileHash .\PortForge-*.exe`), ardından *Ek bilgi* ve
   *Yine de çalıştır* seçeneklerini kullanın.
2. *Yalnızca benim için kur* (yönetici hakkı gerekmez) veya *tüm kullanıcılar
   için* seçeneğini belirleyin.
3. Bileşenleri seçin. *Standart*, PHP ve MariaDB'yi de yayıncılarından indirip
   doğrular; *Her şey* buna bir Java çalışma ortamı ekler; *Yalnızca PortForge*
   hiçbir şey indirmez.
4. Görevleri seçin: masaüstü kısayolu, oturum açılışında başlatma ve tüm
   kullanıcılar için kuruyorsanız Windows hizmeti ile özel ağlar için güvenlik
   duvarı kuralı. Sistemde değişiklik yapan görevler siz işaretleyene kadar
   kapalıdır.
5. Kurulumu bitirin. Kontrol paneli tarayıcınızda açılır.

PHP ve MariaDB,
[Microsoft Visual C++ Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe)
paketini gerektirir. Çoğu bilgisayarda zaten kuruludur; yoksa kurulum programı
size bildirir.

Kaldırma sırasında sitelerinize ve veritabanlarınıza ne olacağı sorulur. Silme
kutusunu işaretlemediğiniz sürece hepsi yerinde kalır.

**Taşınabilir sürüm**

1. `PortForge-vX.Y.Z-windows-x64-portable.zip` dosyasını istediğiniz yere, örneğin
   bir USB belleğe açın.
2. PHP ve MariaDB'yi içindeki `runtimes` klasörüne açın. Hangi dosyaların uygun
   olduğu `runtimes\README.txt` dosyasında yazar.
3. `portforge-tray.exe` programını başlatın. Tüm veriler bu klasörde kalır.

### Linux

**Debian ve Ubuntu** (x64, Ubuntu 22.04 veya Debian 12 ve sonrası)

```sh
sudo apt install ./PortForge-vX.Y.Z-linux-x64.deb
```

`php-cgi` ve `mariadb-server` önerilen paketlerdir, bu yüzden `apt` onları da kurar
(`--no-install-recommends` ile dışarıda bırakabilirsiniz). Debian ve Ubuntu kendi
MariaDB sunucusunu 3306 portunda başlatır. PortForge ise kendi verileriyle ayrı bir
sunucu çalıştırır. Bu yüzden diğerini kapatın ya da *Ayarlar* bölümünden PortForge'a
başka bir port verin:

```sh
sudo systemctl disable --now mariadb
```

**Diğer dağıtımlar** (x64, glibc 2.35 veya sonrası)

```sh
tar xzf PortForge-vX.Y.Z-linux-x64.tar.gz
cd PortForge-vX.Y.Z-linux-x64
./install.sh
```

Komut root olmadan `~/.local`, `sudo` ile `/usr/local` içine kurar. `php-cgi`,
MariaDB ve Java'yı dağıtımınızdan kurun; PortForge onları `PATH` üzerinden bulur.

`portforge` komutuyla ya da her oturum açılışında kendiliğinden başlatın:

```sh
systemctl --user enable --now portforge    # .deb paketi
./install.sh --service                     # arşiv
```

### macOS

Apple silicon (`macos-arm64`) veya Intel (`macos-x64`):

```sh
tar xzf PortForge-vX.Y.Z-macos-arm64.tar.gz
cd PortForge-vX.Y.Z-macos-arm64
./install.sh
```

Program Apple tarafından onaylanmamıştır (notarization). macOS, tarayıcıyla
indirdiğiniz dosyayı çalıştırmayı reddederse sağlama değerini `shasum -a 256` ile
karşılaştırın, ardından indirme işaretini kaldırın:
`xattr -d com.apple.quarantine bin/portforge`.

PHP ve MariaDB'yi [Homebrew](https://brew.sh) ile kurun: `brew install php mariadb`.
`./install.sh --service` PortForge'u her oturum açılışında başlatır.

### Kaynak koddan

CMake 3.20 veya sonrası ile bir C11 derleyicisi gerekir: MSVC 2022, MinGW-w64, GCC
ya da Clang. CMake, tek kitaplık olan Mbed TLS'i indirir ve sağlama değerini
doğrular.

Bu depoyu klonlayın, ardından klasöründe şunları çalıştırın:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

Program `build/portforge` dosyasıdır (Visual Studio ile
`build\Release\portforge.exe`). Linux ve macOS'ta `installer/unix/install.sh`
programı buradan kurar. `make`, `make test` ve `make asan` kısayollardır.

| Seçenek | Varsayılan | Anlamı |
| --- | --- | --- |
| `PF_ENABLE_TLS` | `ON` | HTTPS; kapalıyken hiçbir şey indirilmez |
| `PF_BUILD_TESTS` | `ON` | test programları |
| `PF_BUILD_TRAY` | `ON` | Windows bildirim alanı simgesi |
| `PF_WERROR` | `OFF` | uyarılar hata sayılır |
| `PF_SANITIZE` | `OFF` | AddressSanitizer ve UndefinedBehaviorSanitizer |
| `PF_MBEDTLS_SOURCE_DIR` | | çevrimdışı derleme için açılmış Mbed TLS klasörü |

## Hızlı başlangıç

1. **PortForge'u başlatın:** Başlat menüsünden, bildirim alanı simgesinden ya da
   terminalde `portforge` yazarak. Ardından <http://127.0.0.1:8088> adresini açın.
2. **Site ekleyin.** *Siteler*, *Site ekle*: ad `magaza`, alan adı
   `magaza.localhost`, çalışma ortamı *PHP*. PortForge `sites/magaza` klasörünü
   ilk sayfasıyla birlikte oluşturur.
3. **Siteyi açın:** <http://magaza.localhost:8080> ya da şifreli olarak
   <https://magaza.localhost:8443>. Tarayıcılar `.localhost` ile biten adların bu
   bilgisayar olduğunu bilir.
4. **Veritabanını başlatın.** Düğmesi *Genel bakış* sayfasındadır. İlk açılış,
   PortForge veritabanını kurduğu için biraz daha uzun sürer. *Ayarlar*
   bölümünden her seferinde kendiliğinden başlamasını sağlayabilirsiniz.
5. **Site için veritabanı oluşturun.** *Veritabanı* sayfasında sorgu konsolunu
   açın, *Değişikliğe izin ver* kutusunu işaretleyin ve şunları sırayla çalıştırın:

   ```sql
   CREATE DATABASE magaza;
   CREATE USER 'magaza'@'localhost' IDENTIFIED BY 'bir-parola-secin';
   GRANT ALL ON magaza.* TO 'magaza'@'localhost';
   ```

   ```php
   $db = new PDO('mysql:host=127.0.0.1;port=3306;dbname=magaza;charset=utf8mb4', 'magaza', 'bir-parola-secin');
   ```

**Laravel, Symfony, WordPress ve benzerleri:** klasör olarak `index.php` dosyasının
bulunduğu yeri (çoğunlukla `public`), *Yedek sayfa* olarak `/index.php` belirtin.
**Tek sayfalı uygulamalar:** yedek sayfa olarak `/index.html` kullanın.

**Java:** *Java* seçin, JAR dosyasını ve framework'ünüz gerektiriyorsa
`--server.port={port}` parametresini girin. PortForge boş bir port seçer; bunu
`PORT` değişkeniyle ve `{port}` yerine yazarak iletir, uygulama yanıt verene kadar
bekler, uygulama çöker ya da yanıt vermez hâle gelirse yeniden başlatır.

**Node.js, Python ve diğer her şey:** *Vekil sunucu* seçin ve geliştirme
sunucunuzun adresini girin, örneğin `http://127.0.0.1:5173`.

**Canlı yenileme:** statik sitelerde *Canlı yenileme* açıkken bir dosya
değiştiğinde tarayıcı sayfayı yeniler.

## Kontrol paneli

| Sayfa | Ne işe yarar |
| --- | --- |
| **Genel bakış** | Hizmetleri başlatma, durdurma, yeniden başlatma; işlemci, bellek, bağlantı ve istekler; portlar ve onları kullanan programlar; hosts dosyası |
| **Siteler** | Klasörler, alan adları, sertifikalar ve her siteyi kimin görebileceği |
| **Veritabanı** | Tablolara göz atma, SQL çalıştırma (siz izin verene kadar salt okunur), veritabanının sağlığı |
| **Kurtarma** | Veritabanının durumu, yedekler, geri yükleme, kurtarma kipi, yeniden kurma ve raporlarıyla birlikte tüm çökmelerin geçmişi |
| **İzleyici** | Başlıkları ve süresiyle her HTTP isteği; PortForge, PHP, Java ve veritabanı günlükleri, önem derecesine göre |
| **Yapılandırma** | `portforge.ini`, `php.ini` ve `my.ini` dosyalarını yazarken denetleyerek düzenleme, önceki sürümler ve geri dönüş |
| **Ayarlar** | Ağ erişimi, portlar, çalışma ortamları, sınırlar ve panel parolası |

Panel bu bilgisayar içindir. Ağınızdaki başka bir cihazdan kullanmak için bir parola
belirleyin, sonra *Ayarlar* bölümünde adresini `0.0.0.0` yapın. Dışarıdan yalnızca
HTTPS ile erişilebilir.

## Alan adları ve HTTPS

| Alan adı | Yapmanız gereken |
| --- | --- |
| `magaza.localhost` | hiçbir şey, tarayıcılar bu adı tanır |
| `magaza.test`, `proje.local` | *Genel bakış*, *Hosts dosyasını güncelle* |
| `*.magaza.test` | PortForge'da tüm alt alan adlarını kapsar; hosts dosyası joker karakter bilmediği için gerekenleri ayrıca yazın |
| `www.example.com` | DNS kaydını bilgisayarınıza yönlendirin, yönlendiricinizde portu açın ve kendi sertifikanızı belirtin |

PortForge, hosts dosyasında yalnızca kendi işaretli bölümünü değiştirir ve önce
`backups` klasörüne bir kopya kaydeder. Genel alan adları oraya asla yazılmaz.

Yerel alan adları, PortForge'un kendisinin oluşturup yenilediği, kendinden imzalı
bir sertifika alır. Bağlantı şifrelidir, ancak sertifikayı genel bir otorite
imzalamadığı için tarayıcılar önce uyarır; geliştirme sırasında devam
edebilirsiniz. Uyarı sizi engelliyorsa, yalnızca kendi bilgisayarınızda olmak
üzere, sitenin `data/certs/local-….crt` dosyasını sisteminizin güvenilen
sertifikalarına ekleyin.

80 ve 443 portları çoğu zaman dolu ya da korumalı olduğundan PortForge 8080 ve 8443
portlarını kullanır. Windows'ta bunları *Ayarlar* bölümünden değiştirmeniz yeter.
Linux'ta önce izin verin: `sudo sysctl net.ipv4.ip_unprivileged_port_start=80`.
macOS 1024'ün altındaki portları yöneticiye ayırır, bu yüzden orada varsayılanları
kullanın.

## Siteleri ağınıza açma

1. *Siteler*: başkalarının görebileceği sitelerde *Ağ* seçeneğini açın. Diğerleri
   yalnızca bu bilgisayara yanıt verir.
2. *Ayarlar*: *Ağ* seçeneğini işaretleyin. Sayfa adreslerinizi listeler.
3. Güvenlik duvarında PortForge'a izin verin. Windows'ta kuralı kurulum programı
   ekleyebilir.

Diğer cihazlar bir siteye adıyla ulaşır. Adı çözemiyorlarsa, doğrudan adrese
(örneğin `http://192.168.1.20:8080`) yanıt vermesini istediğiniz siteyi
`default_site` ayarına yazın.

Yönlendiriciniz portu dışarıya açıyorsa bu sitelere tüm internet ulaşabilir. Önce
[güvenlik modelini](#güvenlik-modeli) okuyun.

## Yapılandırma

Her şey tek bir klasördedir:

| Sistem | Klasör |
| --- | --- |
| Windows | `%LOCALAPPDATA%\PortForge` |
| Windows hizmeti | `%ProgramData%\PortForge` |
| Linux | `~/.local/share/portforge` |
| macOS | `~/Library/Application Support/PortForge` |
| Taşınabilir | programın bulunduğu klasör |

`--home KLASÖR` parametresi veya `PORTFORGE_HOME` değişkeni başka bir klasör seçer.

```text
config/     portforge.ini, php.ini, my.ini ve önceki sürümleri
sites/      siteleriniz
data/       veritabanı, sertifikalar, veritabanı hesapları
backups/    veritabanı yedekleri, hosts dosyasının kopyaları
logs/       günlükler ve çökme raporları
runtimes/   buraya koyarsanız PHP, MariaDB ve Java
```

`config/portforge.ini` düz bir metin dosyasıdır; panelden de bir düzenleyiciyle de
değiştirebilirsiniz, kaydedilen değişiklikler hemen uygulanır. Tüm ayarlar ve
varsayılan değerleri [`portforge.ini.example`](config/portforge.ini.example)
dosyasındadır:

```ini
[server]
mode = local
http_port = 8080

[site:magaza]
domains = magaza.localhost, magaza.test
root = sites/magaza/public
runtime = php
fallback = /index.php
```

PortForge; PHP, MariaDB ve Java'yı önce ayarda, sonra ana klasöründeki `runtimes`
içinde, ardından programın yanındaki `runtimes` klasöründe, son olarak da sistemin
`PATH` değişkeninde arar (Java için önce `JAVA_HOME`).

## Komut satırı

```text
portforge                          başlatır (Ctrl+C her şeyi düzgünce kapatır)
portforge status                   nelerin çalıştığını gösterir
portforge open                     kontrol panelini açar
portforge start|stop|restart AD    AD: http, php, java, database veya all
portforge shutdown                 çalışan PortForge'u kapatır
portforge check                    yapılandırmayı denetler
portforge hosts show|apply|remove  hosts dosyasındaki yerel alan adları
portforge service install          Windows hizmeti olarak kurar (yönetici)
portforge service uninstall
```

## Bir şeyler bozulduğunda

| Ne olur | PortForge ne yapar |
| --- | --- |
| Bir PHP süreci çöker | O istek bir hata sayfası alır, diğerleri sürer, yeni bir süreç başlar |
| Bir betik çok uzun çalışır | Süreci durdurulur, istemci 504 yanıtı alır |
| Bir program çok fazla bellek kullanır | Yeniden başlatılır, sınırın aşıldığı geçmişe yazılır |
| Bir hizmet üst üste çöker | Giderek uzayan aralıklarla yeniden başlatır, sonra denemeyi bırakıp size bildirir |
| Elektrik kesilir | Sonraki açılışta eski kilit dosyalarını temizler, hasarlı Aria tablolarını ve sistem günlüklerini onarır, InnoDB'nin kendini kurtarmasını sağlar |
| PortForge'un kendisi çöker | Veritabanı çalışmayı sürdürür ve sonraki açılışta yeniden devralınır |
| Veritabanı artık hiç açılmaz | Aşağıya bakın |

**Veritabanı hasar gördüyse** *Kurtarma* sayfasını açın:

1. *Kurtarma kipi*ni düzey 1 ile açın. Veritabanı salt okunur başlar ve hasarlı
   bölümleri atlar. Düzey 2 veya 3'e yalnızca veritabanı açılmazsa geçin.
2. *Şimdi yedekle* düğmesine basın.
3. Yedeğin yanındaki *Bundan yeniden kur* seçeneğini kullanın. PortForge yeni bir
   veri klasörü oluşturur ve yedeği içine yükler. Hasarlı klasör, yanında
   `data/mariadb.damaged-…` adıyla saklanır; yedek eksik çıksa bile hiçbir şey
   kaybolmaz.

Veritabanı kullanıcı hesapları yedeklere dahil değildir; yeniden kurduktan sonra
onları tekrar oluşturun. Her 24 saatte bir otomatik yedek alınır ve son 7 yedek
saklanır. Yedekler aynı disktedir, bu yüzden önemli olanları başka bir yere de
kopyalayın.

## Mimari

```mermaid
flowchart LR
  Browser[Tarayıcı] -->|HTTP, HTTPS| Core
  You[Siz] -->|127.0.0.1:8088| Panel
  subgraph PortForge
    Core[Web sunucusu ve sanal sunucular]
    Panel[Kontrol paneli]
    Dog[Gözcü]
    Panel --> Dog
  end
  Core -->|dosyalar| Static[Statik siteler]
  Core -->|FastCGI| PHP[PHP süreçleri]
  Core -->|HTTP| Java[Java uygulamaları, diğer sunucular]
  Dog -.->|başlatır, denetler, yeniden başlatır| PHP
  Dog -.-> Java
  Dog -.-> DB[(MariaDB veya MySQL)]
  PHP --> DB
  Java --> DB
```

Boştaki tüm bağlantıları tek bir iş parçacığı bekler, istekleri belirli sayıda iş
parçacığı yanıtlar; bütün kuyrukların ve arabelleklerin sınırı vardır. PHP, Java ve
veritabanı ayrı süreçlerdir: biri çöktüğünde diğerleri ve PortForge çalışmayı
sürdürür. Ayrıntılar: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) (İngilizce).

## Güvenlik modeli

- **Varsayılan olarak yerel.** Siz seçene kadar hiçbir şey ağı dinlemez ve her
  sitenin kendi anahtarı vardır.
- **Panel.** DNS rebinding saldırılarına karşı her isteğin sunucu adını denetler,
  CSRF belirteçli `HttpOnly` ve `SameSite=Strict` oturumlar kullanır, parola
  denemelerini yavaşlatır. Parola yoksa bu bilgisayarı kullanan herkes paneli
  açabilir; ortak kullanılan bir bilgisayarda mutlaka parola belirleyin.
- **İstekler.** İstek kaçakçılığına ve başlık enjeksiyonuna karşı katı HTTP
  çözümleme; başlık, gövde, bağlantı ve süre sınırları.
- **Dosyalar.** Yollar kullanılmadan önce çözümlenir, site dışına çıkan bağlantılar
  reddedilir; gizli dosyalar (`.env`, `.git`), düzenleyici yedekleri, SQL dökümleri
  ve özel anahtarlar sunulmaz.
- **Veritabanı.** Rastgele parolalarla yalnızca `127.0.0.1` adresini dinler; panel
  salt okunur bir hesapla okur.

PortForge sizi kendi kodunuzdan korumaz: PHP ve Java programları sizin
haklarınızla çalışır ve dosyalarınızı okuyabilir. Güvenmediğiniz kodu çalıştırmayın;
bir site herkese açıksa PortForge'un önüne yerleşik bir web sunucusu koyun.
Ayrıntılar ve güvenlik açığı bildirme yolu [SECURITY.md](SECURITY.md) dosyasındadır
(İngilizce).

## Sorun giderme

**Port zaten kullanımda.** *Genel bakış* sayfasındaki *Portlar* bölümü programı adıyla
gösterir ve boş bir port önerir. Windows'ta 80 portu çoğunlukla IIS'e veya başka bir
web sunucusuna aittir.

**PHP veya veritabanı "bir DLL eksik" diyor.**
[Visual C++ Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe)
paketini kurun.

**PHP'nin veya veritabanının yanında "Kurulu değil" yazıyor.** PortForge onu bulamadı.
`runtimes/php` ya da `runtimes/mariadb` klasörüne açın veya *Ayarlar* bölümünde
yolunu belirtin. PHP klasöründe yalnızca `php` değil, `php-cgi` de bulunmalıdır.

**Alan adım başka bir sayfa ya da "No site uses this domain" hatası gösteriyor.** Ad,
hem sitenin *Alan adları* bölümünde hem de hosts dosyasında yer almalıdır. Bazı
tarayıcılar noktasız adları arama sayar; başına `http://` yazın.

**`.htaccess` etki etmiyor.** PortForge bu dosyayı okumaz. Sık kullanılan
`index.php`'ye yönlendirme için *Yedek sayfa* ayarını `/index.php` yapın.

**Bir PHP eklentisi eksik.** *Yapılandırma* sayfasında `php.ini` dosyasına ekleyin,
örneğin `extension=imagick`. Linux'ta eklentiler `php-imagick` gibi paketlerle gelir.

**Dosya yüklenemiyor.** `portforge.ini` içinde `max_body_mb`, `php.ini` içinde
`upload_max_filesize` ve `post_max_size` değerlerini yükseltin.

**MySQL, Ubuntu'da açılmıyor.** Ubuntu, `mysqld` programını AppArmor ile
`/var/lib/mysql` klasörüyle sınırlar. Böyle bir kısıtlaması olmayan `mariadb-server`
paketini kullanın.

**Türkçe karakterler bozuk görünüyor.** Dosyalarınızı UTF-8 olarak kaydedin ve
veritabanı bağlantısında `charset=utf8mb4` kullanın.

**PortForge açılmıyor.** Terminalde önce `portforge check`, sonra `portforge`
çalıştırın. Günlük, ana klasördeki `logs/portforge.log` dosyasıdır.

**Panel parolasını unuttum.** PortForge'u kapatın, `config/portforge.ini` içindeki
`password_hash` satırını silin ve yeniden başlatın.

## Geliştirme

```text
src/        core/ HTTP sunucusu   bridges/ PHP, Java, vekil sunucu   supervisor/   db/
            net/ yapılandırma, siteler   admin/ panelin API'si   debug/ günlükler   pal/ sistemler   tray/
panel/      programın içine gömülen HTML, CSS ve JavaScript
tests/      birim, protokol, fuzz ve çökme testleri
installer/  Windows ve Unix paketleri
scripts/    denetimler, paketleme, sürüm notları
```

Testler gerçek sunucular ve süreçler başlatır; çökmeleri, bozuk veritabanlarını ve
kötü niyetli istekleri canlandırır. Bkz. [CONTRIBUTING.md](CONTRIBUTING.md)
(İngilizce) ve [değişiklik günlüğü](CHANGELOG.md).

## Lisans

[MIT](LICENSE). Kullanılan yazılımların bildirimleri
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) dosyasındadır.
