# sMon — Hafif Masaüstü Kaynak Monitörü (Linux & Windows)

**sMon**, sıfır alt-işlem (`fork`/`popen`/`CreateProcess` yok) kullanan, son derece düşük kaynak tüketimli canlı sistem kaynak widget'ıdır:
- **Linux (X11 / Cinnamon):** Saf **C + GTK3 + Cairo/Pango** (`/proc`, `/sys`, NVML).
- **Windows (10 / 11 x64):** Saf **C/C++ + Win32 + Direct2D/DirectWrite/WIC** (harici DLL bağımlılığı olmayan tek çalıştırılabilir dosya `smon.exe`).

<p align="center">
  <img src="assets/screenshot.png" alt="sMon Masaüstü Widget Önizlemesi (Obsidian Slate)" width="340" />
</p>

## Özellikler

- **Ultra Düşük Kaynak Tüketimi:** Doğrudan işletim sistemi API'lerini (`NtQuerySystemInformation`, `PDH`, `GlobalMemoryStatusEx`, `GetIfTable2`, `/proc`, `/sys`) okuyarak çalışır, sabit boyutlu ring buffer kullanır, gizliyken polling zamanlayıcısını tamamen durdurur.
- **Masaüstü Widget Davranışı:** Pencere çerçevesiz, görev çubuğundan ve `Alt+Tab`'dan gizli, şeffaf/cam efektli, Per-Monitor v2 DPI ölçeklemeli ve varsayılan olarak normal pencerelerin altında (`keep_below` / `HWND_BOTTOM`) çalışır. Tek-örnek (single-instance) kilidi ile birden fazla kopyanın açılmasını önler.
- **Canlı Pro Görselleştirme:**
  - **CPU:** Toplam % (eşik renkli), 60 adımlı gradyanlı sparkline grafik, ortalama frekans & sıcaklık (desteklenen donanımlarda), çekirdek başına mini barlar.
  - **GPU:** Alt-işlem başlatmadan NVIDIA (`nvml.dll` / `libnvidia-ml.so.1` dinamik yükleme), Windows DXGI 1.4 (`IDXGIAdapter3`) + 3D Engine PDH ve Linux AMD/Intel DRM sysfs desteği; GPU kullanımı (%), 60 adımlı sparkline, VRAM doluluk çubuğu ve (NVML/sysfs üzerinde) sıcaklık, çekirdek saati (MHz), güç tüketimi (W) ve fan hızı (%).
  - **Memory:** 270° dairesel halka gösterge (Used + Cached katmanları), canlı sparkline, kullanılan / önbellek / kullanılabilir GiB değerleri.
  - **Swap / Pagefile:** Kompakt kullanım çubuğu ve canlı sparkline.
  - **Disk:** Çift çizgili canlı Okuma/Yazma hızı grafiği + bağlı disk bölümlerinin / sürücülerin doluluk çubukları.
  - **Network:** Otomatik aktif arayüz seçimi, çift çizgili canlı `↓` / `↑` hız grafiği (`Byte/sn` veya `Bit/sn` seçilebilir) ve oturum toplamları.
- **5 Yerleşik Tema:** Obsidian Slate, Nord, Gruvbox Dark, Dracula, Light Glass.
- **Etkileşim & Tepsi Menüsü:** Sürükle-bırak konumlandırma, Pozisyon Kilidi, Tıklama Geçirgen (Click-Through) modu, Her Zaman Üstte geçişi, **Kartlar** alt menüsü ve **Ayarlar...** penceresi üzerinden görünür kart seçimi, Opaklık (%50–%100), Yenileme Hızı (0.5s–5s), Ağ Birimi (`Byte/sn (B/s)` veya `Bit/sn (bps)`) ve Başlangıçta Çalıştır (Linux `~/.config/autostart/smon.desktop`, Windows `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`). Windows'ta Explorer yeniden başlatılsa bile bildirim alanı (tray) simgesi otomatik olarak geri yüklenir.

## Temalar

| Obsidian Slate | Nord | Gruvbox Dark | Dracula | Light Glass |
| :---: | :---: | :---: | :---: | :---: |
| ![Obsidian Slate](assets/screenshot.png) | ![Nord](assets/theme-nord.png) | ![Gruvbox Dark](assets/theme-gruvbox.png) | ![Dracula](assets/theme-dracula.png) | ![Light Glass](assets/theme-light.png) |

## Derleme ve Kurulum

### Windows (10 / 11 x64)

Hazır kurulum paketi ve taşınabilir sürüm üretmek için MinGW-w64 (`gcc`, `g++`, `windres`) ve kurulum sihirbazı için Inno Setup 6 (`ISCC.exe`) gereklidir:

```powershell
pwsh -ExecutionPolicy Bypass -File .\windows\build.ps1
```

Yalnızca `smon.exe` ve taşınabilir ZIP arşivini üretmek için:

```powershell
pwsh -ExecutionPolicy Bypass -File .\windows\build.ps1 -SkipInstaller
```

Üretilen çıktılar:
- `build-win\smon.exe` — Harici DLL bağımlılığı olmayan tek parça Windows uygulaması
- `dist\sMon-Setup-1.0.0-win64.exe` — Türkçe/İngilizce Inno Setup 6 kurulum sihirbazı (Başlat Menüsü, isteğe bağlı Masaüstü kısayolu, Başlangıçta Çalıştır ve kaldırıcı dahil)
- `dist\sMon-1.0.0-win64-portable.zip` — Kurulumsuz taşınabilir arşiv

### Linux (Debian / Ubuntu / Linux Mint)

Gerekli geliştirme paketleri:
```bash
sudo apt install build-essential pkg-config libgtk-3-dev libcairo2-dev libpango1.0-dev libx11-dev
```

Derleme ve kurulum:
```bash
make
make install   # ~/.local/bin/smon ve ~/.local/share/applications/smon.desktop kurar
```

Çalıştırma:
```bash
~/.local/bin/smon &
```

## CLI Seçenekleri

- `smon --version` (`-v`) — Sürümü yazdırır
- `smon --help` (`-h`) — Yardım metnini yazdırır
- `smon --check-metrics` — Canlı metrik özetini terminale yazdırır
- `smon --render-preview out.png [--theme obsidian|nord|gruvbox|dracula|light]` — Masaüstü önizleme PNG'si üretir
- `smon --config /yol/config.ini` — Özel yapılandırma dosyası kullanır

> **Not (Windows PowerShell):** `smon.exe` bir masaüstü GUI uygulaması (`-mwindows`) olarak derlendiği için PowerShell'de CLI çıktısını senkron görmek amacıyla komutu `| Out-String` ile yönlendirebilirsiniz (örn. `.\build-win\smon.exe --check-metrics | Out-String`).

## Yapılandırma (`config.ini`)

- **Windows:** `%APPDATA%\sMon\config.ini`
- **Linux:** `~/.config/smon/config.ini`

Widget üzerinden yaptığınız değişiklikler (konum, görünür kartlar, tema, opaklık, yenileme hızı, ağ birimi, kilit/click-through/always-on-top) otomatik olarak kaydedilir. Kart görünürlükleri (`show_cpu`, `show_gpu`, `show_mem`, `show_swap`, `show_disk`, `show_net`) ve isteğe bağlı `width`, `net_iface` (örn. `Ethernet`, `Wi-Fi`, `enp9s0` veya `auto`), `net_unit` (`bytes` veya `bits`) ve `max_mounts` değerleri yapılandırma dosyasından da düzenlenebilir.

## Proje Yapısı

- `src/` — Ortak yapılandırma/tema katmanı ve Linux (GTK3/Cairo) uygulaması
- `src/win/` — Yerel Windows backend'i (Win32 katmanlı pencere, sistem tepsisi, ayarlar penceresi, Direct2D/DirectWrite/WIC çizim motoru, PDH/NT/DXGI/NVML metrikleri, manifest ve kaynaklar)
- `windows/` — Windows derleme betiği (`build.ps1`), Inno Setup 6 kurulum tanımı (`smon.iss`) ve simge üreticisi (`generate_icon.py`)
- `assets/` — Uygulama ekran görüntüleri ve çoklu çözünürlüklü Windows simgesi (`smon.ico`)
