# VoxelWorld

VoxelWorld, Bilgisayar Grafikleri dersi final projesi kapsamında C++ ve OpenGL kullanılarak geliştirilmiş, Minecraft benzeri etkileşimli bir 3B voxel dünya uygulamasıdır.

**Proje konusu:** Minecraft Benzeri Voxel Dünya

## Proje Hakkında

Projede prosedürel olarak oluşturulan blok tabanlı bir dünya bulunmaktadır. Oyuncu dünyada hareket edebilir, blokları kırıp yerleştirebilir, düşen eşyaları toplayabilir, envanterini kullanabilir ve çeşitli araçlar üretebilir.

Projede ayrıca hayvanlar, yiyecekler, crafting sistemi, can, açlık, oksijen, su altı hareketi ve ses efektleri bulunmaktadır.

## Temel Özellikler

- Prosedürel olarak oluşturulan 3B voxel dünya
- Chunk tabanlı dünya oluşturma ve yükleme sistemi
- WASD ve fare ile birinci şahıs kamera kontrolü
- Blok kırma ve yerleştirme
- Blok ve eşya texture atlasları
- Yönlü ambient ve diffuse ışıklandırma
- Gerçek zamanlı renderlama
- Çarpışma, yerçekimi ve zıplama
- Su, yüzme ve oksijen sistemi
- Hotbar ve 36 slotlu envanter
- Eşya sürükleme, birleştirme ve stack sistemi
- Crafting sistemi
- Kazma, balta ve kılıçlar
- Araç dayanıklılığı
- Koyun, inek ve tavuklar
- Hayvan hasarı, geri savrulma ve loot sistemi
- Can, açlık ve yiyecek sistemi
- Türkçe eşya adları ve arayüz metinleri
- Ses efektleri

## Kullanılan Teknolojiler

| Teknoloji | Kullanım amacı |
|---|---|
| C++17 | Ana programlama dili |
| OpenGL 3.3 Core | Gerçek zamanlı 3B grafik işlemleri |
| GLFW | Pencere, klavye ve fare girişleri |
| GLAD | OpenGL fonksiyonlarının yüklenmesi |
| GLM | Vektör ve matris işlemleri |
| stb_image | Texture dosyalarının yüklenmesi |
| miniaudio | Ses efektlerinin oynatılması |
| CMake | Projenin yapılandırılması ve derlenmesi |

## Grafik Özellikleri

Projede model, view ve projection matrisleri kullanılarak 3B dönüşümler gerçekleştirilmiştir.

Uygulanan temel grafik özellikleri:

- Translation, rotation ve scaling dönüşümleri
- VAO, VBO ve EBO kullanımı
- Vertex ve fragment shader programları
- Texture atlas ve UV koordinatları
- Ambient ve diffuse ışıklandırma
- Alpha blending
- Şeffaf su ve cam çizimi
- Bitkiler için alpha cutout
- Sis efekti
- Su altı renk ve görüş efekti
- Depth testing ve back-face culling

## Gereksinimler

Projeyi derlemek için aşağıdaki araçlar gereklidir:

- Windows 10 veya Windows 11
- OpenGL 3.3 destekleyen ekran kartı ve güncel sürücüler
- CMake 3.20 veya daha yeni bir sürüm
- C++17 destekleyen bir derleyici
- Visual Studio 2022
- Visual Studio **Desktop development with C++** bileşeni

GLAD, stb_image ve miniaudio proje içerisinde bulunmaktadır.

GLFW ve GLM, CMake yapılandırması sırasında indirildiği için ilk yapılandırmada internet bağlantısı gerekebilir.

## Kurulum ve Derleme

### 1. Depoyu klonlayın

```powershell
git clone <GITHUB_REPO_URL>
cd VoxelWorld
```

`<GITHUB_REPO_URL>` bölümünü projenin GitHub adresiyle değiştirin.

### 2. Projeyi yapılandırın

```powershell
cmake -S . -B build
```

### 3. Release sürümünü derleyin

```powershell
cmake --build build --config Release
```

## Çalıştırma

Visual Studio CMake jeneratörü kullanıldığında çalıştırılabilir dosya genellikle şu konumda oluşur:

```text
build\Release\VoxelWorld.exe
```

Oyunu çalıştırmak için:

```powershell
.\build\Release\VoxelWorld.exe
```

Kullanılan CMake jeneratörüne göre çalıştırılabilir dosyanın konumu değişebilir.

Shader, texture ve ses dosyaları derleme sırasında çalıştırılabilir dosyanın yanındaki gerekli klasörlere otomatik olarak kopyalanır.

## Kontroller

| Tuş / Fare | İşlev |
|---|---|
| `W` | İleri hareket |
| `S` | Geri hareket |
| `A` | Sola hareket |
| `D` | Sağa hareket |
| Fare hareketi | Kamera yönünü değiştirme |
| `Space` | Zıplama veya suda yükselme |
| `Left Shift` | Koşma |
| Sol fare tuşu | Blok kırma veya hayvana saldırma |
| Sağ fare tuşu | Blok yerleştirme, yemek yeme veya çalışma masasını açma |
| `E` | Envanteri açma veya kapatma |
| `1` – `9` | Hotbar slotu seçme |
| Fare tekerleği | Hotbar seçimini değiştirme |
| `Q` | Seçili eşyadan bir tane yere atma |
| `R` | Başlangıç konumuna dönme |
| `Escape` | Envanteri kapatma veya fareyi serbest bırakma |

### Envanter Kontrolleri

- Sol fare tuşuyla eşyalar sürüklenebilir.
- Aynı tür eşyalar birleştirilebilir.
- Farklı türdeki eşyaların yerleri değiştirilebilir.
- Sağ fare tuşuyla stack bölünebilir.
- Crafting sonucu envantere veya hotbar'a taşınabilir.

## Crafting

Projede 10 temel crafting tarifi bulunmaktadır:

1. Kütük → Tahta x4
2. Tahta + Tahta dikey → Çubuk x4
3. Tahta x4 2x2 → Çalışma Masası x1
4. 3 Tahta üst sıra + 2 Çubuk orta dikey → Tahta Kazma
5. 3 Taş üst sıra + 2 Çubuk orta dikey → Taş Kazma
6. 3 Tahta balta şekli + 2 Çubuk → Tahta Balta
7. 3 Taş balta şekli + 2 Çubuk → Taş Balta
8. 2 Tahta dikey + 1 Çubuk altta → Tahta Kılıç
9. 2 Taş dikey + 1 Çubuk altta → Taş Kılıç
10. 3 Buğday yatay → Ekmek x1

## Hayvanlar ve Loot Sistemi

Dünyada üç farklı hayvan türü bulunmaktadır:

- Koyun
- İnek
- Tavuk

Hayvanlara vurulduğunda kırmızı hasar efekti gösterilir ve hayvan saldırı yönünün tersine doğru savrulur.

Hayvanların düşürebildiği eşyalar:

- Koyun: Çiğ koyun eti ve yün
- İnek: Çiğ sığır eti
- Tavuk: Çiğ tavuk eti ve tüy

Düşen eşyalar oyuncu tarafından toplanarak envantere eklenebilir.

## Proje Yapısı

```text
VoxelWorld/
├── assets/             Texture, ses ve uygulama ikonu
├── external/           Projede kullanılan yerel üçüncü taraf kütüphaneler
├── include/            C++ başlık dosyaları
├── licenses/           Üçüncü taraf lisans metinleri
├── shaders/            OpenGL shader dosyaları
├── src/                Uygulama kaynak kodları
├── CMakeLists.txt      CMake yapılandırması
└── THIRD_PARTY_NOTICES.txt
```

## Lisans ve Üçüncü Taraf Bileşenler

Projede GLFW, GLM, GLAD, stb_image, miniaudio ve izin verilen bazı texture kaynakları kullanılmıştır.

Üçüncü taraf bileşenlere ait lisans ve bildirimler şu dosyalarda bulunmaktadır:

```text
THIRD_PARTY_NOTICES.txt
licenses/
```

Bu dosyalar, kullanılan üçüncü taraf kaynakların lisans bilgilerini içermektedir.
