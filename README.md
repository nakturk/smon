# sMon — Hafif Linux Masaüstü Kaynak Monitörü

**sMon**, Linux (X11 / Cinnamon) masaüstü için saf **C + GTK3 + Cairo/Pango** ile yazılmış, sıfır alt-işlem (`fork`/`popen` yok) kullanan, son derece düşük kaynak tüketimli canlı sistem kaynak widget'ıdır.

<p align="center">
  <img src="assets/screenshot.png" alt="sMon Masaüstü Widget Önizlemesi (Obsidian Slate)" width="340" />
</p>

## Özellikler

- **Ultra Düşük Kaynak Tüketimi:** Doğrudan `/proc` ve `/sys` okuyarak çalışır, sabit boyutlu ring buffer kullanır, gizliyken polling zamanlayıcısını tamamen durdurur.
- **Masaüstü Widget Davranışı:** Pencere çerçevesiz, görev çubuğundan ve `Alt+Tab`'dan gizli, tüm çalışma alanlarında sabit (`stick`) ve varsayılan olarak normal pencerelerin altında (`keep_below`) çalışır.
- **Canlı Pro Görselleştirme:**
  - **CPU:** Toplam % (eşik renkli), 60 adımlı gradyanlı sparkline grafik, ortalama frekans & `hwmon` sıcaklığı, çekirdek başına mini barlar.
  - **GPU:** Alt-işlem başlatmadan NVIDIA (`libnvidia-ml.so.1` NVML `dlopen`) ve AMD/Intel DRM sysfs desteği; GPU kullanımı (%), 60 adımlı sparkline, VRAM doluluk çubuğu, sıcaklık, çekirdek saati (MHz), güç tüketimi (W) ve fan hızı (%).
  - **Memory:** 270° dairesel halka gösterge (Used + Cached katmanları), canlı sparkline, kullanılan / önbellek / kullanılabilir GiB değerleri.
  - **Swap:** Kompakt kullanım çubuğu ve canlı sparkline.
  - **Disk:** Çift çizgili canlı Okuma/Yazma hızı grafiği + bağlı disk bölümlerinin doluluk çubukları.
  - **Network:** Otomatik aktif arayüz seçimi, çift çizgili canlı `↓` / `↑` hız grafiği ve oturum toplamları.
- **5 Yerleşik Tema:** Obsidian Slate, Nord, Gruvbox Dark, Dracula, Light Glass.
- **Etkileşim & Tepsi Menüsü:** Sürükle-bırak konumlandırma, Pozisyon Kilidi, Tıklama Geçirgen (Click-Through) modu, Her Zaman Üstte geçişi, **Kartlar** alt menüsü ve **Ayarlar...** penceresi üzerinden görünür kart seçimi, Opaklık (%50–%100), Yenileme Hızı (0.5s–5s) ve Başlangıçta Çalıştır (`~/.config/autostart/smon.desktop`).

## Temalar

| Obsidian Slate | Nord | Gruvbox Dark | Dracula | Light Glass |
| :---: | :---: | :---: | :---: | :---: |
| ![Obsidian Slate](assets/screenshot.png) | ![Nord](assets/theme-nord.png) | ![Gruvbox Dark](assets/theme-gruvbox.png) | ![Dracula](assets/theme-dracula.png) | ![Light Glass](assets/theme-light.png) |

## Derleme ve Kurulum

Gerekli geliştirme paketleri (Debian/Ubuntu/Linux Mint):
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

- `./smon --version` — Sürümü yazdırır
- `./smon --check-metrics` — Canlı metrik özetini terminale yazdırır
- `./smon --render-preview out.png [--theme obsidian|nord|gruvbox|dracula|light]` — Masaüstü önizleme PNG'si üretir
- `./smon --config /yol/config.ini` — Özel yapılandırma dosyası kullanır

## Yapılandırma (`~/.config/smon/config.ini`)

Widget üzerinden yaptığınız değişiklikler (konum, görünür kartlar, tema, opaklık, yenileme hızı, kilit/click-through/always-on-top) otomatik olarak kaydedilir. Kart görünürlükleri (`show_cpu`, `show_gpu`, `show_mem`, `show_swap`, `show_disk`, `show_net`) ve isteğe bağlı `width`, `net_iface` (örn. `enp9s0` veya `auto`) ve `max_mounts` değerleri yapılandırma dosyasından da düzenlenebilir.
