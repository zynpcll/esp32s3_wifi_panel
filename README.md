# ESP32-S3 Wi-Fi Panel — 16x2 LCD + Joystick

Kendi ağını kurmak ve denetlemek için el terminali: çevredeki 2.4 GHz ağlarını listeler,
kanal/sinyal/şifreleme bilgisini gösterir, kendi erişim noktanı açar, kendi ağına bağlanıp
sinyal gücünü ölçer.

> **Kapsam notu:** Bu proje yalnızca **dinleme ve ölçüm** yapar. Deauth/jamming, el sıkışma
> (handshake) yakalama, sözlük saldırısı, sahte portal (evil twin) veya başka ağlara şifre
> deneme gibi işlevler bilinçli olarak **yoktur**. Cihazın yayın yaptığı tek an, senin
> başlattığın kendi SoftAP modudur.

---

## 1. Malzeme listesi

| Adet | Parça | Not |
|-----:|-------|-----|
| 1 | ESP32-S3 DevKitC-1 (veya eşdeğeri) | 2.4 GHz Wi-Fi, BLE 5 |
| 1 | 16x2 karakter LCD + **I2C backpack (PCF8574)** | 4 telli bağlantı, en pratik seçenek |
| 1 | **KY-023 analog joystick modülü** | 2 potansiyometre + basma anahtarı, 5 pin |
| 1 | 10k potansiyometre | Çoğu backpack'te zaten üzerinde var (kontrast) |
| — | Jumper kablo, breadboard | |

**Alternatif:** I2C backpack yerine ST7789/ILI9341 TFT kullanacaksan kodun sadece
`lcdLine()` ve `render*()` fonksiyonlarını değiştirmen yeterli; mantık aynı kalır.

---

## 2. Bağlantı şeması

### 2.1 LCD (I2C backpack)

| LCD pini | ESP32-S3 pini | Açıklama |
|----------|---------------|----------|
| `VCC` | `3V3` | Backlight 5 V istiyorsa `5V` (VBUS) da olur, sinyal seviyesi 3.3 V kalmalı |
| `GND` | `GND` | Ortak toprak |
| `SDA` | **GPIO 8** | I2C veri |
| `SCL` | **GPIO 9** | I2C saat |

```
ESP32-S3                LCD backpack
 3V3  ────────────────  VCC
 GND  ────────────────  GND
 GPIO8 ───────────────  SDA
 GPIO9 ───────────────  SCL
```

### 2.2 Joystick — 2 eksen + basma (KY-023)

Kullanılan parça: **KY-023 tipi analog joystick** (5 pin: `GND`, `+5V`, `VRx`, `VRy`, `SW`).
İçinde iki potansiyometre ve bir anahtar var; **harici direnç gerekmez**, ama eksenler
ADC pinlerine bağlanmalıdır.

| Joystick pini | ESP32-S3 | Açıklama |
|---------------|----------|----------|
| `GND` | `GND` | Ortak toprak |
| `+5V` / `VCC` | **`3V3`** | **3.3 V ver.** 5 V verirsen ADC kırpılır, yarısı ölü bölge olur |
| `VRx` | **GPIO 4** | Yatay eksen — `ADC1_CH3` |
| `VRy` | **GPIO 5** | Dikey eksen — `ADC1_CH4` |
| `SW` | **GPIO 7** | Çubuğa basma; `INPUT_PULLUP`, basınca GND |

```
ESP32-S3                Joystick (KY-023)
 3V3   ───────────────   +5V / VCC
 GND   ───────────────   GND
 GPIO4 ───────────────   VRx
 GPIO5 ───────────────   VRy
 GPIO7 ───────────────   SW
```

**Neden ADC1?** ESP32-S3'te Wi-Fi açıkken ADC2 okumaları güvenilmez. Kartındaki
ADC1 pinleri: `3, 4, 5, 6, 7, 8, 9, 10` → 8/9 LCD'de, 3 strapping (JTAG) pininde;
geriye 4, 5, 6, 7, 10 kalır. Eksenler **4 ve 5**'e, basma **7**'ye verildi; `6` ve `10`
yedek olarak boşta.

> `11, 12, 13, 15, 17, 18` sadece **dijital** giriş olarak kullanılabilir (hepsi ADC2'de).
> Buton/SW için sorun değil ama eksenler için uygun değil.

**Eksen ters gelirse:** dosyanın başındaki `JOY_X_INVERT` / `JOY_Y_INVERT` değerini `1` yap,
başka değişiklik gerekmez.

**Kalibrasyon:** `joy.begin()` açılışta 32 örnek alıp merkez noktayı kendi ölçer
(modülden modüle 1800–2200 arası kayar) — elle ayar yok. Ölü bölge `JOY_THRESHOLD = 700`,
yani merkezden ~%17 sapmadan önce hareket sayılmaz (titremeyi engeller).

**Test:** seri portta `[joy] merkez x=2043 y=2049` satırını görmelisin. Çubuk merkezdeyken
0'a yakın, sonuna kadar itince ±2000 civarı değer okunur.

### 2.3 Kaçınılacak pinler (ESP32-S3)

| Pin | Neden |
|-----|-------|
| GPIO 0, 3, 45, 46 | Strapping pinleri — boot modunu bozabilir |
| GPIO 19, 20 | Native USB (D-/D+) |
| GPIO 26–32 | Bazı modüllerde dahili flash |
| GPIO 33–37 | Octal PSRAM'li modüllerde kullanılıyor |

Bu projede kullanılan **4, 5, 7, 8, 9** pinleri DevKitC-1'de boştur.

---

## 3. Kodu yükleme — adım adım

### 3.1 Arduino IDE'yi kur
[arduino.cc/en/software](https://www.arduino.cc/en/software) → **Arduino IDE 2.x** (Windows, 64 bit).
Kurulumu varsayılan ayarlarla bitir, IDE'yi aç.

### 3.2 ESP32 kart paketini ekle (tek seferlik)
1. **File → Preferences**
2. **Additional boards manager URLs** alanına şunu yapıştır:
   ```
   https://espressif.github.io/arduino-esp32/package_esp32_index.json
   ```
   (Alan doluysa sonuna `,` koyup ekle.)
3. **Tools → Board → Boards Manager** → arama: `esp32`
4. **esp32 by Espressif Systems** → **Install** (3.x sürümü).
   ~1–2 GB indirir, birkaç dakika sürer. Bitmeden pencereyi kapatma.

### 3.3 LCD kütüphanesini kur (tek seferlik)
**Sketch → Include Library → Manage Libraries** → arama: `LiquidCrystal I2C`
→ **LiquidCrystal I2C by Frank de Brabander** → **Install**.

> Kütüphanede `lcd.init()` yoksa (`begin()` istiyorsa) kodda tek satır değişir:
> `setup()` içindeki `lcd.init();` → `lcd.begin();`

**BLE Radar için ikinci kütüphane: NimBLE-Arduino (h2zero).** ESP32 çekirdeği **4.0.0** ile
NimBLE-Arduino'nun (2.5.1 dahil) yayımlanmış hiçbir sürümü henuz derlenmiyor — çekirdeğin
BLE yapısı değişti, kütüphane desteği henüz yayımlanmadı ([uyumuluk tablosu](https://yuvalbloch.com/wild-west/esp32-table)).
Bu yüzden kodda `ENABLE_BLE_RADAR` varsayılan olarak **0**: BLE Radar menüde "kapali" görünür,
diğer 10 özellik sorunsuz derlenir.

- **Core 4.0.0'da BLE Radar istiyorsan:** NimBLE-Arduino'nun core-4 uyumlu bir sürümü
  Library Manager'da çıkana kadar bekle; çıkınca güncelle ve `ENABLE_BLE_RADAR`'ı `1` yap.
- **Hemen istiyorsan:** Boards Manager → esp32 → sürüm **3.3.x** seçip yeniden kur
  (4.0.0 yerine) → Library Manager'dan **NimBLE-Arduino 2.5.1** kur → `ENABLE_BLE_RADAR 1`.
  Bu birleşim test edilmiş ve çalışıyor.

### 3.4 Dosyayı aç
- Klasör **`esp32s3_wifi_panel`**, içinde **`esp32s3_wifi_panel.ino`** olmalı.
  **Arduino, .ino dosyasının adıyla birebir aynı klasör ister**; farklıysa açılışta
  "move to sketch folder?" diye sorar → **OK** de, IDE kendisi taşır.
- **File → Open** → `esp32s3_wifi_panel.ino`
- Dosya açılınca editörde 4 sekme görünür (ana sketch + başlıklar). Tek dosya, sorun yok.

### 3.5 Kabloyu tak ve portu seç
DevKitC-1'de **iki USB girişi** vardır:

| Giriş | Etiket | Ne zaman |
|-------|--------|----------|
| USB-UART köprüsü | `UART` / `COM` | **İlk denemede bunu kullan** — en uyumlu |
| Yerleşik USB | `USB` / `OTG` | UART çalışmazsa |

1. Kabloyu **UART** girişine tak. (Kablo **veri kablosu** olmalı; sadece şarj eden kablo
   portu hiç göstermez — en sık hata bu.)
2. Windows: **Aygıt Yöneticisi → Bağlantı Noktaları (COM ve LPT)**
   → `Silicon Labs CP210x (COM5)` veya `USB-SERIAL CH340 (COM4)` benzeri bir satır görmelisin.
3. **Tools → Port** → o COM numarasını seç.

Port hiç görünmüyorsa sürücü eksik:
- CP210x → [silabs.com CP210x VCP driver](https://www.silabs.com/developers/usb-to-uart-bridge-vcp-drivers)
- CH340/CH343 → [wch.cn](https://www.wch-ic.com/downloads/category/61.html)

### 3.6 Kart ayarları

> **"Board" Tools menüsünde yok!** Arduino IDE 2.3.x'te Board ve Port seçimi menüden kaldırıldı;
> pencerenin **üstündeki**, `✓` ve `→` ikonlarının hemen sağındaki açılır kutuda. Kutu
> `Select Board` diyorsa hiç kart seçilmemiş; tıkla → **Select other board and port…** →
> arama kutusuna `ESP32S3` yaz → **ESP32S3 Dev Module** → alttaki listeden COM portunu seç → **OK**.
> (Pencere daraltılmışsa seçici daralıp kaybolur; pencereyi büyüt.)
>
> Tools menüsünde `PSRAM`, `USB CDC On Boot`, `Upload Mode` gibi **ESP32-S3'e özel** satırlar
> görünüyorsa kart paketi kurulu ve bir S3 kartı zaten seçili demektir — eksik olan sadece porttur.

| Ayar | Değer |
|------|-------|
| **Board** | `ESP32S3 Dev Module` |
| **Port** | 3.5'te bulduğun COM |
| **USB CDC On Boot** | `UART` girişi → **Disabled** · `USB` girişi → **Enabled** |
| **CPU Frequency** | `240MHz (WiFi)` |
| **Flash Mode** | `QIO 80MHz` |
| **Flash Size** | `8MB (64Mb)` — modül N16 ise `16MB` |
| **Partition Scheme** | `Huge APP (3MB No OTA/1MB SPIFFS)` — **v3 için ŞART** (BLE Radar Bluetooth yığını ekler, varsayılan 4MB bölüm sığmaz) |
| **PSRAM** | `Disabled` (R8/R2 varyantıysa `OPI PSRAM`) |
| **Upload Speed** | `921600` — hata verirse `460800` |
| **Upload Mode** | `UART0 / Hardware CDC` |

> **USB CDC On Boot** yanlışsa kod çalışır ama **Seri Monitör'de hiçbir şey görmezsin** —
> `[boot] hazir` satırı gelmiyorsa ilk buraya bak.

### 3.7 Yükle
1. Önce **✓ Verify** (derleme): çıktıda `Sketch uses 9xx xxx bytes` görürsen derleme tamam.
2. Sonra **→ Upload**.
3. Konsolda sırayla şunları görürsün:
   ```
   Connecting........_____
   Chip is ESP32-S3 (QFN56) (revision v0.2)
   Writing at 0x00010000... (100 %)
   Hash of data verified.
   Hard resetting via RTS pin...
   ```
   Bu son satır **başarılı** demektir; kart kendini resetler ve kod çalışmaya başlar.

**Takılırsan (`Connecting...` sonsuza kadar sürerse veya `Failed to connect`):**
1. Karttaki **BOOT** tuşuna bas ve **basılı tut**.
2. **RST** (veya EN) tuşuna bir kez bas-bırak.
3. **BOOT**'u bırak.
4. Tekrar **Upload**. (Bu, kartı yükleme moduna zorlar.)

### 3.8 İlk açılış kontrolü
- **LCD:** ~1.5 sn `ESP32-S3 Panel` / `Wi-Fi + LCD` → sonra menü (`> Aglari Tara`).
- **Seri Monitör:** `Tools → Serial Monitor`, hız **115200**. Beklenen çıktı:
  ```
  [boot] hazir
  [joy] merkez x=2043 y=2049
  ```
  `merkez` değerleri 1800–2200 aralığında olmalı. 0 veya 4095'e yakınsa joystick kablosu
  (VRx/VRy) veya 3V3 beslemesi kontrol edilmeli.
- USB'yi çekip 5 V adaptör/powerbank ile de çalıştırabilirsin; kod her açılışta kendini kurar.

### 3.9 Kendi ağ bilgilerini gir
Dosyanın başındaki bloğu doldur, **kaydet (Ctrl+S)** ve **tekrar Upload** et:

```cpp
static const char* MY_SSID = "EvWifi";        // "Sinyal Olcer" bunu kullanır
static const char* MY_PASS = "sifrem1234";
static const char* AP_SSID = "ESP32-S3-Panel"; // kendi yayınlayacağın ağ
static const char* AP_PASS = "panel12345";     // en az 8 karakter
```

Boş bırakırsan kod yine çalışır; sadece `Sinyal Olcer` ekranı "MY_SSID bos" uyarısı verir.

### PlatformIO (alternatif)
`platformio.ini`:

```ini
[env:esp32-s3-devkitc-1]
platform  = espressif32
board     = esp32-s3-devkitc-1
framework = arduino
monitor_speed = 115200
lib_deps  = marcoschwartz/LiquidCrystal_I2C@^1.1.4
```

Dosyayı `src/main.cpp` olarak koy, `pio run -t upload` ile yükle.

### Kodu kendine uyarlama
Dosyanın başındaki üç blok:

```cpp
static const char* MY_SSID = "";   // "Sinyal Olcer" için kendi ağın
static const char* MY_PASS = "";
static const char* AP_SSID = "ESP32-S3-Panel";   // kendi yayınlayacağın ağ
static const char* AP_PASS = "panel12345";       // en az 8 karakter
```

---

## 4. Kullanım

| Ekran | Ne yapar |
|-------|----------|
| **Aglari Tara** | 2.4 GHz tarama; sinyale göre güçlüden zayıfa sıralı liste |
| **Kendi AP Modu** | | **Kendi AP Modu** | Kendi ağını yayınlar: **ESP32-S3-Panel**, şifre **panel12345** · Web Panel: http://192.168.4.1 |

| **Sinyal Olcer** | `MY_SSID` ağına bağlanır, RSSI + 16 çubuklu seviye göstergesi (canlı) |
| **Guvenlik Rapor** | 5 sayfalık denetim: açık/WEP, WPA2/WPA3, gizli ağ, varsayılan isim, ikiz SSID, en iyi kanal |
| **Kanal Doktoru** | Kanal yükü analizi — hangi kanala geçmen gerektiğini söyler |
| **Hava Trafigi** | Pasif paket sayacı: kanal kanal hava trafiği (saniye başına çerçeve) |
| **BLE Radar** | Pasif Bluetooth duyuru dinleme: çevredeki cihaz sayısı + en güçlü sinyal |
| **Hayalet AP** | Gördüğü her ağı kalıcı hafızaya yazar; yeni gelen / kaybolan ağları raporlar |
| **Matrix Modu** | Eğlence: LCD'de hex yağmuru (tamamen süs — Matrix severlere) |
| **Kullanim** | Joystick hatırlatması |
| **Cihaz Bilgisi** | Boş RAM + yonga sıcaklığı + MAC adresi |

### Joystick mantığı

| Hareket | Sonuç |
|---------|-------|
| Çubuğu **yukarı / aşağı** it | listede gezin (basılı tutarsan 220 ms'de bir tekrarlar) |
| Çubuğu **sağa** it | seç / sayfa ilerlet |
| Çubuğu **sola** it | geri |
| Çubuğa **bas** (SW) | seç / sayfa ilerlet |

Menüde ve tarama listesinde yukarı/aşağı kaydırma **basılı tutunca hızlanır**; uzun listede
tek tek itmek zorunda kalmazsın.

**Bilgi/uyarı ekranları** ("Once tarama yap", "Baglanti yok", "BLE Radar kapali" gibi):
çubuğu **sola** yatırana kadar ekranda kalır; sağa/yukarı/aşağı hareketler mesajı kapatmaz.
5 saniye dokunulmazsa ekran kendiliğinden kapanır.

Ağ detayında 4 sayfa vardır: **SSID** (32 karaktere kadar, iki satıra bölünür) →
**kanal + RSSI + şifreleme** → **BSSID** (MAC) → **üretici**: MAC'in ilk 3 baytından
(OUI) üretici okunur — Espressif, Raspberry Pi, Xiaomi, Google, Realtek. Tabloda
olmayan marka için ham OUI yazar.

### Guvenlik Raporu — 5 sayfalık denetim

Sağa it / çubuğa bas ile sayfalar ilerler:

1. **Toplam** ağ sayısı (başlıkta kilit simgesi)
2. **Açık / WEP** sayısı → `Risk var!` / `Risk yok` (WEP ~2001'de kırıldı, "şifreli" sayılmaz)
3. **WPA2 / WPA3** dağılımı + **gizli (hidden) ağ** sayısı
4. **Varsayılan isimli ağlar** (`TP-LINK_`, `HUAWEI-`, `DIRECT-`, `AndroidAP`, `Tenda_`,
   `ZTE_` — fabrika ismini bırakan sahipler ayarlarını da genelde değiştirmemiş olur) +
   **ikiz SSID**: aynı isim, farklı MAC — mesh olabilir, ama sahte yayın da olabilir;
   böyle bir ağa bağlanmadan önce BSSID'yi (detay sayfa 3) modemininkiyle karşılaştır
5. **En iyi kanal** önerisi + 1/6/11 yükleri (modemin kanalını değiştirirken kullan)

### Hava Trafigi — pasif dinleme sayacı

Kanal 1→13 arasında gezerek saniyede duyulan **çerçeve** (paket) sayısını gösterir ve en
yoğun kanalı işaretler. Yukarı/aşağı iterek belirli bir kanalda kilitlenebilirsin.
**Sadece dinler:** hiçbir paket göndermez, ağa bağlanmaz, yayın bozmaz — telefonundaki
Wi-Fi analyzer uygulamalarıyla aynı yasal, pasif ölçüm.

### Web Panel — telefondan canlı panel (Flipper tarzı)

`Kendi AP Modu` açıkken telefonunla `ESP32-S3-Panel` ağına bağlan (şifre `panel12345`),
tarayıcıdan **http://192.168.4.1** adresini aç: son taramanın tablosu gelir. Yeşil satır =
şifreli, kırmızı satır = açık/WEP (risk). Panel **yalnızca kendi AP ağında** yayınlanır,
internete çıkmaz, başka ağa açılmaz.

### BLE Radar — pasif Bluetooth dinleme

BLE duyurularını (advertisement) pasifçe dinler: çevrede kaç cihaz var, en güçlü sinyal
kimde (kulaklık, akıllı saat, TV kumandası, araç...). `setActiveScan(false)` — yani pasif
tarama: sadece cihazların **kendi yayınladığı** paketleri toplar. Hiçbir cihaza bağlanmaz,
sorgu göndermez, çiftleme (pairing) yok.

> BLE Radar **NimBLE-Arduino** kütüphanesini kullanır (ESP32 çekirdeğinin Bluedroid BLE'si
> değil) — daha hafiftir ve her kurulumda bulunur.

### Hayalet AP — ortama gelen/giden ağ izleyici

Her taramadan sonra gördüğü BSSID'leri (MAC) kalıcı hafızaya (NVS) yazar. Sonraki
taramalarda farkı raporlar:

- **Yeni:** daha önce hiç görmediği bir AP belirdi → evine yeni bir cihaz girdi ya da
  sahte bir yayın başladı (Guvenlik Raporu'nun "Ikiz" sayfasıyla birleştir)
- **Kayıp:** alışıldık bir AP duyulmuyor → modem taşındı/kapandı
- İlk tarama "hafıza oluşturma" turudur (`Hafiza olustu` yazar), ikinci taramadan itibaren
  anlamlıdır. Hafıza kartın flash'ında kalır; elektrik kesilse de unutmaz (en fazla 40 AP).

Bu, "ortamın normalini öğren, sapmayı işaretle" mantığıdır — tamamen savunma odaklıdır.

---

## 5. Ekran görüntüsü akışı

```
 Menü                 Tarama               Detay (sayfa 2)
> Aglari Tara         1.EvWifi             Kanal: 6
  Kendi AP Modu      >2.Kafe_Guest        -47dBm WPA2
```

---

## 6. Sorun giderme

| Belirti | Çözüm |
|---------|-------|
| Ekran boş, arka ışık yanıyor | Kontrast potunu çevir; I2C adresi yanlış olabilir |
| Hiç yazı yok, ışık da yok | VCC/GND ters veya 3V3 yetersiz; 5V dene |
| `lcd.init()` hata veriyor | Kütüphane farklı → `lcd.begin()` kullan |
| `LiquidCrystal I2C claims to run on avr architecture` uyarısı | Zararsız — kütüphane ESP32'de de sorunsuz çalışır, derleme başarıyla biter; yoksay |
| Cihaz bulunamıyor / upload hatası | BOOT tuşuna basılı tut, RESET'e bas, bırak |
| Port listede yok | Kablo veri kablosu mu? USB-UART sürücüsü (CP210x / CH340) kurulu mu? |
| `NO PORTS DISCOVERED` | Kart takılı değil, kablo şarj kablosu, ya da sürücü yok → Aygıt Yöneticisi'ne bak |
| Board seçicide `ESP32S3` çıkmıyor | Boards Manager'da `esp32` **kurulu değil** (ya da kurulum yarım kaldı). Kur, sonra IDE'yi kapat-aç |
| `NO BOARDS FOUND` ama esp32 kurulu görünüyor | IDE 2.x board index'i yüklenmemiş → Boards Manager'ı bir kez aç, olmazsa IDE'yi yeniden başlat |
| `Failed to connect to ESP32-S3` | BOOT+RST kombinasyonu (bölüm 3.7) veya Upload Speed'i 460800'e düşür |
| Yükleme bitti ama Seri Monitör boş | `USB CDC On Boot` yanlış: UART portu → Disabled, USB portu → Enabled |
| Menü kendi kendine dönüyor | Joystick merkezi kaymış; açılışta çubuğa dokunma, gerekirse `JOY_THRESHOLD` → 900 |
| Tarama boş dönüyor | 5 GHz ağlar görünmez (S3 sadece 2.4 GHz); anten yakınında dene |
| Joystick ters çalışıyor | `JOY_X_INVERT` / `JOY_Y_INVERT` değerini `1` yap |
| Menü kendi kendine kayıyor | Merkez kalibrasyonu bozulmuş: açılışta çubuğa dokunma; ya da `JOY_THRESHOLD` değerini 900'e çıkar |
| Joystick hiç tepki vermiyor | `+5V` bacağına 3V3 verdiğinden emin ol; VRx/VRy yer değiştirmiş olabilir |
| Basma (SW) çalışmıyor | `SW` → `GPIO7`, diğer bacak `GND` olmalı |
| Hava Trafigi hep 0 pak/s | Çok sakin RF ortamı olabilir; birkaç sn bekle ya da telefonun Wi-Fi'sini aç-kapa |
| Uretici ekranı `OUI XX:XX:XX` gösteriyor | Üretici tablosunda olmayan marka — normal, ham kimlik yazılıyor |
| `BLEDevice.h: No such file or directory` | ESP32 core **4.0.0** Bluedroid BLE kütüphanesini kaldırdı; kod NimBLE kullanır |
| `'struct ble_npl_event' has no member named 'event'` | NimBLE-Arduino ↔ core 4.0.0 uyumsuzluğu. Hızlı çözüm: kodda `ENABLE_BLE_RADAR` → `0`. BLE isteniyorsa: core'u 3.3.x'e düşür + NimBLE-Arduino 2.5.1 kur |
| `Sketch too big` / derleme taşması | Partition Scheme → `Huge APP (3MB No OTA/1MB SPIFFS)` (bölüm 3.6) — BLE Radar bunu gerektirir |
| BLE Radar 0 cihaz | Ortam sakin olabilir; telefon Bluetooth'unu aç-kapa, TV kumandası/kulaklık yaklaştır |
| Web panel açılmıyor | Telefon ESP32 ağına bağlı mı? Adres tam olarak `http://192.168.4.1` mi (https DEĞİL)? |
| Hayalet AP hep "Yeni" gösteriyor | İlk tarama hafıza oluşturma turu; 2-3 taramadan sonra oturur |

I2C adresini doğrulamak için `setup()` içine geçici tarayıcı ekle:

```cpp
for (uint8_t a = 1; a < 127; ++a) {
  Wire.beginTransmission(a);
  if (Wire.endTransmission() == 0) Serial.printf("I2C: 0x%02X\n", a);
}
```

---

## 7. Sınırlar

- **Sadece 2.4 GHz.** ESP32-S3 5 GHz bandını göremez; 5 GHz analizi için ayrı donanım gerekir.
- **Pasif dinleme.** Tarama beacon/probe yanıtlarını dinler; Hava Trafigi çerçeve sayar;
  BLE Radar duyuru toplar. Hiçbiri paket GÖNDERMEZ — enjeksiyon/jamming/bağlanma yok.
- **Web Panel yalnızca kendi AP ağında.** 192.168.4.1 dışında yayınlanmaz, internete açılmaz.
- **RSSI ~ ±5 dBm** oynar; ölçümü sabit tutmak için cihazı hareket ettirme ve
  `WiFi.setSleep(false)` açık kalsın (kodda açık).
- **Yasal:** Yalnızca sahibi olduğun veya yazılı izin aldığın ağlarda kullan. Başkasının
  ağına yönelik müdahale birçok ülkede suçtur.

---

## 8. Repo ve lisans

- Depo adı önerisi: `esp32s3-wifi-panel`. Kod tek dosyadır: `esp32s3_wifi_panel.ino`.
- Lisans: **MIT** — LICENSE dosyasındaki copyright satırını kendi adınla değiştirebilirsin.
- Katkı kuralı: cihaz pasif kalır. Deauth, jamming, sahte portal gibi müdahale ekleyen
  değişiklikler kabul edilmez.
