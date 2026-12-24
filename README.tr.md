# BrowserDownloadsView

🇬🇧 [English](README.md) · 🇹🇷 Türkçe

**Chrome, Edge, Brave, Opera GX ve Firefox**'ta indirilen her dosyayı, bilgisayardaki tüm profiller ve kullanıcılar için gösterir; artık tarayıcı geçmişinde olmayan dosyalar da dahil. FiveM ve diğer oyunlarda manuel kontroller için SS aracı olarak da kullanılabilir.

**VirusTotal:** [0/70 - hiçbir antivirüs dosyayı zararlı bulmadı](https://www.virustotal.com/gui/file/fc2ff93fe71cad489787daea679efe389690c1bd0cc309533a36f1417f5c6d61)

Sıfırdan yazıldı: kendi SQLite dosya okuyucusu, kendi arayüzü (Direct2D), dış kütüphane yok.

## Özellikler
- Tüm profiller (Default, Profile N, Opera GX yan profilleri, Chrome anlık kopyaları, Firefox profilleri) ve tüm kullanıcılar (yönetici olarak çalışır)
- Tarayıcı açıkken de geçmişi okur
- **Zone.Identifier**: İndirilenler / Masaüstü'nde Windows'un "internetten indirildi" diye işaretlediği ama artık hiçbir tarayıcı geçmişinde olmayan dosyalar (geçmiş silinmiş)
- Veritabanında hâlâ duruyorsa silinmiş indirme kayıtlarını geri getirir
- Her dosyanın durumu (On disk / Deleted)
- Filtreler: Executables, Archives, Deleted, On disk, No history, Since logon + arama
- İpuçları: tam yol, URL zinciri, yönlendiren sayfa, tehlike türü
- Sağ tık: adı / yolu / URL'yi / web sayfasını kopyala, dosya konumunu aç. Sütun gizlemek için başlığa sağ tıkla

## Kısayollar
F5 yenile, Ctrl+F ara, Ctrl+C yolu kopyala, Enter ya da çift tık konumu aç.

## Derleme
- Linux (mingw-w64): `./build.sh`
- Visual Studio 2022: "x64 Native Tools Command Prompt" içinden `build.bat`

Windows 10 ve 11'de çalışır.

made by Nors
