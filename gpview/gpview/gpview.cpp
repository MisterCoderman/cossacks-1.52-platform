// gpview.cpp — консольный декодер GP (GPAK) и RLC для Cossacks 1.5x
//
// Логика портирована дословно из исходников движка (src/MainExe/):
//   GP_Draw.h            — GP_Header (23 байта), GP_GlobalHeader (таблица с +14)
//   GP_Draw.cpp::ShowGP  — UnpackLen = CData>>14; CDOffs = (CData&16383)
//                          + (Options&64 ? 16384:0) + (Options&128 ? 32768:0);
//                          при Opt==43 → UnpackLen += 262144, Opt==44 → += 524288.
//                          Цепочка кадров: NextPict — смещение ОТ ПЕРВОГО кадра
//                          картинки (lpGP), -1 = конец.
//   StdUnpack            — LZSS: флаги MSB-first; бит=1 → токен 2 байта:
//                          len=(tok>>12)+3, смещение 12 бит в словарь Voc;
//                          бит=0 → литеральный байт.
//   NatUnpack            — байт → 4 индекса 0..3 (младшие биты первыми).
//   GreyUnpack           — Len>>=1, затем count=Len>>1: ulen/4 исходных байт
//                          → ulen/2 выходных (по 2 нибла <<1 на байт).
//   LZUnpack             — LZSS: флаги LSB-first; бит=1 → ref 2 байта:
//                          len=(ref>>13)+3, off=ref&0x1FFF, источник = выход,
//                          srcPos = di - off - 1; бит=0 → литеральный байт.
//   GP_ShowMaskedPict (C-фолбэк) — маска строк: байт на строку; 0 = пустая;
//                          m&0x80: nsegs=m&31, spaceMask=(m&0x40)?16:0,
//                          pixMask=(m&0x20)?16:0; сегмент — 1 байт:
//                          skip=(seg&0xF)|spaceMask, draw=(seg>>4)|pixMask;
//                          иначе nsegs=m, сегмент — 2 байта (skip, draw).
//                          Число строк маски = Pic->NLines.
//   Ddini.cpp::LoadPalette — PAL = 768 сырых байт (R,G,B по индексу);
//                          для agew_1.pal движок дополнительно генерирует
//                          12 цветов в индексах 0xB0..0xBB и перезаписывает
//                          файл, поэтому генерацию повторяем в памяти.
//
// Раскладка кадра: [23 байта заголовка][маска: 23..cdofs][сжатые данные: cdofs..]
// Оракул: OK = маска израсходовала ровно produced байт распакованного буфера
// (ulen для Std/LZ, 4*(ulen/4) для Nat, ulen/2 для Grey).
//
// Сборка: MSVC:  cl /O2 gpview.cpp   (или g++ -O2 -std=c++17 -o gpview.exe gpview.cpp)
// Запуск:
//   gpview.exe RANDOM_MAP.GP out            // декодировать в папку out
//   gpview.exe RANDOM_MAP.GP out --pal X    // палитра явно
//   gpview.exe RANDOM_MAP.GP -l             // только отчёт
//   gpview.exe RANDOM_MAP.GP -d 58:0        // hexdump кадра 0 картинки 58
//   gpview.exe FONT.RLC out                 // standalone RLC

#define _CRT_SECURE_NO_WARNINGS
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
typedef std::wstring pathstr;
#else
#include <sys/stat.h>
typedef std::string pathstr;
#endif

typedef uint8_t byte;

static byte g_bg = 0x75;   // индекс фона панели — подберём точно, см. ниже


static inline uint16_t rd16(const byte* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t rd32(const byte* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline int32_t rds32(const byte* p) { return (int32_t)rd32(p); }

// ---------- имена файлов и пути ----------
#ifdef _WIN32
static pathstr mkname(const pathstr& dir, const wchar_t* fmt, int a)
{
    wchar_t buf[512]; swprintf(buf, 512, fmt, a);
    return dir + L"\\" + buf;
}
static pathstr mkname2(const pathstr& dir, const wchar_t* fmt, int a, int b)
{
    wchar_t buf[512]; swprintf(buf, 512, fmt, a, b);
    return dir + L"\\" + buf;
}
#else
static pathstr mkname(const pathstr& dir, const char* fmt, int a)
{
    char buf[512]; snprintf(buf, sizeof buf, fmt, a);
    return dir + "/" + buf;
}
static pathstr mkname2(const pathstr& dir, const char* fmt, int a, int b)
{
    char buf[512]; snprintf(buf, sizeof buf, fmt, a, b);
    return dir + "/" + buf;
}
#endif

// ---------- файловый ввод-вывод (wchar_t-пути на Windows) ----------
static bool readFile(const pathstr& path, std::vector<byte>& f)
{
#ifdef _WIN32
    FILE* fp = _wfopen(path.c_str(), L"rb");
#else
    FILE* fp = fopen(path.c_str(), "rb");
#endif
    if (!fp) return false;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    f.resize((size_t)sz);
    bool ok = (sz == 0) || fread(f.data(), 1, (size_t)sz, fp) == (size_t)sz;
    fclose(fp);
    return ok;
}

static bool writeBIN(const pathstr& path, const byte* data, size_t n)
{
    if (!n) return false;
#ifdef _WIN32
    FILE* fp = _wfopen(path.c_str(), L"wb");
#else
    FILE* fp = fopen(path.c_str(), "wb");
#endif
    if (!fp) return false;
    bool ok = fwrite(data, 1, n, fp) == n;
    fclose(fp);
    return ok;
}

#ifdef _WIN32
#define PS(x) L##x                 // узкий литерал -> wchar_t на Windows
#else
#define PS(x) x
#endif

static pathstr fromNarrow(const char* s)   // узкая строка -> pathstr (UTF-8 -> wide на Windows)
{
#ifdef _WIN32
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    pathstr r((size_t)(n > 0 ? n - 1 : 0), 0);
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s, -1, &r[0], n);
    return r;
#else
    return pathstr(s);
#endif
}

// ---------- таблицы срезов (fog.cpp::LoadFog: читаются из GRD-файлов) ----------
static byte T_fog[8192 + 1024];
static byte T_Bright[8192], T_wfog[8192], T_yfog[8192], T_rfog[8192], T_Opt1[8192];
static byte T_GraySet[256];
static bool haveTables = false;
static pathstr palDir;                       // каталог данных, где найдена палитра
static const byte* g_enc = nullptr;          // одномерный энкодер (не нужен для 38/39)
static const byte* g_grey = nullptr;         // GRD-база: new = g_grey[v*256 + old]


static bool loadGRD(const pathstr& dir, const char* name, byte* dst, size_t n)
{
    std::vector<byte> f;
    if (!readFile(dir + PS("/") + fromNarrow(name), f) || f.size() < n) return false;
    memcpy(dst, f.data(), n);
    return true;
}

static void loadTables(const pathstr& dir)
{
    bool okFog = loadGRD(dir, "0/agew_1d.grd", T_fog + 1024, 8192) ||
        loadGRD(dir, "2/agew_1d.grd", T_fog + 1024, 8192);
    bool okBr = loadGRD(dir, "0/agew_1br.grd", T_Bright, 8192) ||
        loadGRD(dir, "2/agew_1br.grd", T_Bright, 8192);
    loadGRD(dir, "0/agew_1w.grd", T_wfog, 8192) || loadGRD(dir, "2/agew_1w.grd", T_wfog, 8192);
    loadGRD(dir, "0/agew_1r.grd", T_yfog, 8192) || loadGRD(dir, "2/agew_1r.grd", T_yfog, 8192);
    loadGRD(dir, "0/orange.grd", T_Opt1, 8192) || loadGRD(dir, "2/orange.grd", T_Opt1, 8192);
    loadGRD(dir, "ageb.grd", T_rfog, 8192);
    loadGRD(dir, "agew_1gc.pal", T_GraySet, 256);
    if (okFog) {                              // порт memcpy из LoadFog: fog[0..1023] = срез 0
        memcpy(T_fog + 0, T_fog + 1024, 256);
        memcpy(T_fog + 256, T_fog + 1024, 256);
        memcpy(T_fog + 512, T_fog + 1024, 256);
        memcpy(T_fog + 768, T_fog + 1024, 256);

        printf("fog LUT[0..31]:");
        for (int i = 0; i < 32; ++i) printf(" %d", T_fog[1024 + i]);
        printf("\n");
    }
    haveTables = okFog && okBr;
    printf("tables: %s\n", haveTables ? "fog/Bright loaded from GRD" : "GRD not found (indices as-is)");
}

// ---------- палитра (Ddini.cpp::LoadPalette) ----------
// PAL-файл: 768 сырых байт, R,G,B по очереди на каждый индекс.
// Для agew_1.pal движок пересоздаёт 12 цветов в 0xB0..0xBB (вода/поле карты)
// и пишет файл обратно; мы читаем файл и повторяем генерацию в памяти.
static byte PalR[256], PalG[256], PalB[256];

static void initGreyPalette()
{
    for (int i = 0; i < 256; ++i) {
        PalR[i] = PalG[i] = PalB[i] = (byte)(i ? i : 255); // 0 = фон = белый
    }
}

static void applyAgew1Special()   // порт ветки "agew_1.pal" из LoadPalette
{
    int C0 = 65;
    for (int i = 0; i < 12; i++) {
        int gray = 0;
        if (i > 2) gray = (i - 2) * 2;
        if (i > 7) gray += (i - 7) * 8;
        if (i > 9) gray += (i - 10) * 10;
        if (i > 10) gray += 50;
        gray = gray * 6 / 3;
        int rr = 0 * C0 / 150 + gray * 8 / 2;
        int gg = 80 * C0 / 150 + gray * 6 / 2;
        int bb = 132 * C0 / 150 + gray * 4 / 2;
        if (rr > 255) rr = 255;
        if (gg > 255) gg = 255;
        if (bb > 255) bb = 255;
        if (i < 5) {
            rr -= (rr * (5 - i)) / 6;
            gg -= (gg * (5 - i)) / 6;
            bb -= (bb * (5 - i)) / 6;
        }
        if (i < 3) {
            rr -= (rr * (3 - i)) / 4;
            gg -= (gg * (3 - i)) / 4;
            bb -= (bb * (3 - i)) / 4;
        }
        if (i < 2) {
            rr -= (rr * (2 - i)) / 3;
            gg -= (gg * (2 - i)) / 3;
            bb -= (bb * (2 - i)) / 3;
        }
        PalR[0xB0 + i] = (byte)rr;
        PalG[0xB0 + i] = (byte)gg;
        PalB[0xB0 + i] = (byte)bb;
        C0 += 5;
    }
}

static bool loadPAL(const pathstr& file)
{
    std::vector<byte> f;
    if (!readFile(file, f) || f.size() < 768) return false;
    {
        size_t p = file.find_last_of(PS("/\\"));
        palDir = (p == pathstr::npos) ? pathstr(PS(".")) : file.substr(0, p);
    }
    for (int i = 0; i < 256; ++i) {
        PalR[i] = f[(size_t)i * 3 + 0];
        PalG[i] = f[(size_t)i * 3 + 1];
        PalB[i] = f[(size_t)i * 3 + 2];
    }
    PalR[0] = PalG[0] = PalB[0] = 255;           // индекс 0 = фон (прозрачность даёт маска)
    return true;                                  // файл уже содержит финальные 0xB0..0xBB

}



// автопоиск палитры рядом с GP-файлом: движок грузит "0\\agew_1.pal" / "2\\agew_1.pal"
static bool tryLoadPalNear(const pathstr& dir)
{
    static const char* cands[] = {
        "0/AGEW_1.PAL", "2/AGEW_1.PAL", "AGEW_1.PAL", "0/agew_1.pal", "2/agew_1.pal", "agew_1.pal"
    };
    for (const char* c : cands)
        if (loadPAL(dir + PS("/") + fromNarrow(c))) { palDir = dir; return true; }
    return false;
}

// ---------- запись BMP (8-бит) ----------
#pragma pack(push, 1)
struct BMPFH { uint16_t type; uint32_t size; uint16_t r1, r2; uint32_t off; };
struct BMPIH {
    uint32_t sz; int32_t w, h; uint16_t planes, bpp;
    uint32_t comp, imgsize; int32_t xppm, yppm, clrused, clrimp;
};
#pragma pack(pop)

static bool writeBMP(const pathstr& path, int Lx, int Ly, const std::vector<byte>& pix)
{
    int stride = (Lx + 3) & ~3;
    uint32_t dataOff = 14 + 40 + 256 * 4;
    uint32_t fileSize = dataOff + (uint32_t)stride * (uint32_t)Ly;
#ifdef _WIN32
    FILE* fp = _wfopen(path.c_str(), L"wb");
#else
    FILE* fp = fopen(path.c_str(), "wb");
#endif
    if (!fp) return false;
    BMPFH fh = { 0x4D42, fileSize, 0, 0, dataOff };
    BMPIH ih = { 40, Lx, Ly, 1, 8, 0, (uint32_t)(stride * Ly), 0, 0, 256, 256 };
    fwrite(&fh, sizeof fh, 1, fp);
    fwrite(&ih, sizeof ih, 1, fp);
    for (int i = 0; i < 256; ++i) {
        byte r = PalR[i], g = PalG[i], b = PalB[i];
        if (i == 0) { r = PalR[g_bg]; g = PalG[g_bg]; b = PalB[g_bg]; }  // прозрачный = фон панели
        byte c[4] = { b, g, r, 0 };                // BMP: BGRx
        fwrite(c, 4, 1, fp);
    }
    std::vector<byte> row((size_t)stride, 0);
    for (int y = Ly - 1; y >= 0; --y) {          // BMP хранит строки снизу вверх
        memcpy(row.data(), &pix[(size_t)y * Lx], (size_t)Lx);
        fwrite(row.data(), 1, (size_t)stride, fp);
    }
    fclose(fp);
    return true;
}

// ---------- StdUnpack: LZSS со статическим словарём Voc ----------
// Порт асма: флаги MSB-first; бит=1 → 2-байтовый токен:
//   len = (tok>>12)+3, off = tok&0xFFF, источник = Voc+off;
// бит=0 → литеральный байт. Выход ровно Len байт.
static bool StdUnpack(const byte* Src, size_t sn, byte* Dest, int Len, const byte* Voc, size_t vocSize)
{
    if (Len <= 0) return true;
    size_t si = 0;
    int di = 0, remaining = Len;
    while (remaining > 0) {
        if (si >= sn) return false;
        byte flags = Src[si++];
        for (int bit = 7; bit >= 0 && remaining > 0; --bit) {
            if (flags & (1 << bit)) {
                if (si + 2 > sn) return false;
                unsigned tok = Src[si] | (Src[si + 1] << 8); si += 2;
                int len = (tok >> 12) + 3;
                size_t off = tok & 0xFFF;
                if (off + (size_t)len > vocSize) return false;
                if (len > remaining) len = remaining;   // движок пишет в запас кэша
                memcpy(Dest + di, Voc + off, (size_t)len);
                di += len; remaining -= len;
            }
            else {
                if (si >= sn) return false;
                Dest[di++] = Src[si++];
                remaining--;
            }
        }
    }
    return true;
}

// ---------- NatUnpack: байт → 4 индекса (2 бита на пиксель) ----------
static bool NatUnpack(const byte* Src, size_t sn, byte* Dest, int Len)
{
    int cnt = Len >> 2;
    if (sn < (size_t)cnt) return false;
    for (int i = 0; i < cnt; ++i) {
        byte v = Src[i];
        Dest[i * 4 + 0] = v & 0x03;
        Dest[i * 4 + 1] = (v >> 2) & 0x03;
        Dest[i * 4 + 2] = (v >> 4) & 0x03;
        Dest[i * 4 + 3] = (v >> 6) & 0x03;
    }
    return true;
}

// ---------- GreyUnpack: ulen/4 исходных байт → ulen/2 выходных ----------
// Порт дословный: Len >>= 1 (в C), затем shr ecx,1 (в асме) — итого
// count = ulen/4 итераций по 2 байта. Подтверждено прогоном (SHORT 1-2 — добивка).
static bool GreyUnpack(const byte* Src, size_t sn, byte* Dest, int Len)
{
    int count = (Len >> 1) >> 1;
    if (sn < (size_t)count) return false;
    for (int i = 0; i < count; ++i) {
        byte v = Src[i];
        Dest[i * 2 + 0] = (v & 0x0F) << 1;
        Dest[i * 2 + 1] = (v >> 4) << 1;
    }
    return true;
}

// ---------- LZUnpack: LZSS с back-references в выход ----------
// Порт асма: флаги LSB-first; бит=1 → ref 2 байта:
//   len = (ref>>13)+3, off = ref&0x1FFF, srcPos = di - off - 1;
// бит=0 → литеральный байт. Выход ровно Len байт.
static bool LZUnpack(const byte* Src, size_t sn, byte* Dest, int Len)
{
    size_t si = 0;
    int di = 0, remaining = Len;
    while (remaining > 0) {
        if (si >= sn) return false;
        byte flags = Src[si++];
        for (int bit = 0; bit < 8 && remaining > 0; ++bit) {
            if (flags & (1 << bit)) {
                if (si + 2 > sn) return false;
                unsigned ref = Src[si] | (Src[si + 1] << 8); si += 2;
                int matchLen = (ref >> 13) + 3;
                int offset = ref & 0x1FFF;
                int srcPos = di - offset - 1;
                if (srcPos < 0) return false;
                for (int j = 0; j < matchLen && remaining > 0; ++j) {
                    Dest[di++] = Dest[srcPos + j];   // перекрытие — побайтно, как rep movsb
                    remaining--;
                }
            }
            else {
                if (si >= sn) return false;
                Dest[di++] = Src[si++];
                remaining--;
            }
        }
    }
    return true;
}

// ---------- отрисовка кадра по маске (порт C-фолбэка GP_ShowMaskedPict) ----------
// maskEnd — реальная граница маски: [F+23, F+cdofs).
// cd == nullptr → режим тени: форма рисуется серым, данные не расходуются.
static bool drawMaskedFrame(const byte* F, const byte* cd, const byte* cdEnd,
    const byte* maskEnd,
    int Lx, int NLines, byte* dest, int W, int H, int ox, int oy,
    size_t* consumed)
{
    const byte* mask = F + 23;
    const byte* cp = cd;
    bool ok = true;

    for (int line = 0; line < NLines; ++line) {
        if (mask >= maskEnd) return false;
        byte m = *mask++;
        if (m == 0) continue;
        int xpos = 0;

        auto put = [&](int draw) {
            for (int p = 0; p < draw; ++p) {
                int px = ox + xpos;
                int py = oy + line;
                if (cd) {
                    if (cp < cdEnd) {
                        byte v = *cp;
                        if (g_grey) {
                            if (v != 0) {
                                int px2 = px, py2 = py;
                                if (px2 >= 0 && px2 < W && py2 >= 0 && py2 < H) {
                                    byte d = dest[(size_t)py2 * W + px2];
                                    if (d != 0)                     // затемнять есть что
                                        dest[(size_t)py2 * W + px2] = g_grey[(size_t)v * 256 + d];
                                }
                            }
                        }
                        else if (v != 0) {                          // 0 = прозрачный
                            if (px >= 0 && px < W && py >= 0 && py < H)
                                dest[(size_t)py * W + px] = v;
                        }
                    }
                    else ok = false;
                }
                if (cd) cp++;
                xpos++;
            }
            };

        if (m & 0x80) {
            int spaceMask = (m & 0x40) ? 16 : 0;
            int pixMask = (m & 0x20) ? 16 : 0;
            int nsegs = m & 31;
            for (int s = 0; s < nsegs; ++s) {
                if (mask >= maskEnd) return false;
                byte seg = *mask++;
                xpos += (seg & 0xF) | spaceMask;
                put((seg >> 4) | pixMask);
            }
        }
        else {
            int nsegs = m;
            for (int s = 0; s < nsegs; ++s) {
                if (mask + 2 > maskEnd) return false;
                int skip = mask[0];
                int draw = mask[1];
                mask += 2;
                xpos += skip;
                put(draw);
            }
        }
    }
    *consumed = cd ? (size_t)(cp - cd) : 0;
    return ok;
}

// ---------- диагностика ----------
static void hexdump(const byte* p, size_t n, size_t base)
{
    for (size_t i = 0; i < n; i += 16) {
        printf("%08lX  ", (unsigned long)(base + i));
        for (int k = 0; k < 16; ++k) {
            if (i + (size_t)k < n) printf("%02X ", p[i + k]); else printf("   ");
            if (k == 7) printf(" ");
        }
        printf(" |");
        for (int k = 0; k < 16 && i + (size_t)k < n; ++k) {
            byte c = p[i + k];
            printf("%c", (c >= 32 && c < 127) ? c : '.');
        }
        printf("|\n");
    }
}

// ---------- режим GPAK ----------
struct Options {
    pathstr outDir = PS("out");
    bool listOnly = false;
    bool fogMode = false;            // применять энкодер T_fog (режимы 2/3/4/6/7/38/39)
    int dumpPic = -1, dumpFrame = -1;
    pathstr palFile;
    pathstr grdDir;
};


static const long GP_HDR = 23;
#define MAX_UNPACK_LEN (1 << 26)

static int runGP(const std::vector<byte>& f, const Options& o)
{
    if (f.size() < 14 || memcmp(f.data(), "GPAK", 4) != 0) {
        fprintf(stderr, "not a GPAK file\n");
        return 1;
    }
    int nPics = rd16(&f[4]);
    long vocOfs = rds32(&f[8]);
    const byte* voc = f.data();
    size_t vocSize = f.size();
    if (vocOfs > 0 && (size_t)vocOfs < f.size()) {
        voc = f.data() + vocOfs;
        vocSize = f.size() - (size_t)vocOfs;
    }
    printf("GPAK, pictures: %d, Voc @ %ld (%u bytes)\n", nPics, vocOfs, rd16(&f[12]));

    if (!o.listOnly) {
#ifdef _WIN32
        _wmkdir(o.outDir.c_str());
#else
        mkdir(o.outDir.c_str(), 0777);
#endif
    }

    int okF = 0, partF = 0, badF = 0, totF = 0;

    for (int n = 0; n < nPics; ++n) {
        long b0 = rds32(&f[14 + (size_t)n * 4]);
        long b1 = (n + 1 < nPics) ? rds32(&f[14 + (size_t)(n + 1) * 4]) : (long)f.size();
        if (b0 < 14 || b0 >= (long)f.size() || b1 <= b0 || b1 >(long)f.size()) {
            printf("pic %3d: bad offset %ld\n", n, b0);
            continue;
        }

        if (!o.listOnly)
            writeBIN(mkname(o.outDir, L"pic%03d.bin", n), f.data() + b0, (size_t)(b1 - b0));

        // ---- обход цепочки кадров: NextPict относительно НАЧАЛА картинки ----
        struct FrameInfo { long off; int dx, dy, Lx, Ly; };
        std::vector<FrameInfo> frs;
        long P = b0;
        for (int guard = 0; guard < 1024; ++guard) {
            if (P + GP_HDR > b1) break;
            int32_t np = rds32(&f[P]);
            int dx = rd16(&f[P + 4]), dy = rd16(&f[P + 6]);
            int Lx = rd16(&f[P + 8]), Ly = rd16(&f[P + 10]);
            if (Lx <= 0 || Lx > 8192 || Ly <= 0 || Ly > 8192) {
                printf("pic %3d: suspicious header @ %ld (next=%d %dx%d)\n", n, P, np, Lx, Ly);
                break;
            }
            frs.push_back({ P, dx, dy, Lx, Ly });
            if (np == -1) break;
            long Pn = b0 + (long)np;
            if (Pn <= P || Pn + GP_HDR > b1) {
                printf("pic %3d: broken chain (next=%d -> %ld)\n", n, np, Pn);
                break;
            }
            P = Pn;
        }
        if (frs.empty()) { badF++; continue; }

        // ---- bounding box, как GetLx/GetLy ----
        int x0 = 32767, y0 = 32767, x1 = -32768, y1 = -32768;
        for (auto& fr : frs) {
            if (fr.dx < x0) x0 = fr.dx;
            if (fr.dy < y0) y0 = fr.dy;
            if (fr.dx + fr.Lx > x1) x1 = fr.dx + fr.Lx;
            if (fr.dy + fr.Ly > y1) y1 = fr.dy + fr.Ly;
        }
        int W = x1 - x0, H = y1 - y0;
        if (W <= 0 || H <= 0) { badF++; continue; }
        printf("pic %3d  %dx%d at (%d,%d)  frames: %u\n", n, W, H, x0, y0, (unsigned)frs.size());

        std::vector<byte> canvas((size_t)W * H, 0);

        for (size_t fi = 0; fi < frs.size(); ++fi) {
            const FrameInfo& fr = frs[fi];
            const byte* F = f.data() + fr.off;
            ++totF;

            int32_t CData = rds32(&F[17]);
            byte optx = F[16];
            int opt = optx & 63;
            g_enc = nullptr;
            g_grey = (opt == 38 || opt == 39) && haveTables ? T_fog + 1024 : nullptr;
            int NLines = rd16(&F[21]);
            if (NLines <= 0 || NLines > fr.Ly) NLines = fr.Ly;

            int ulen = CData >> 14;
            int cdofs = CData & 16383;
            if (optx & 64) cdofs += 16384;
            if (optx & 128) cdofs += 32768;
            if (opt == 43) ulen += 262144;
            if (opt == 44) ulen += 262144 * 2;

            long nextOff = (fi + 1 < frs.size()) ? frs[fi + 1].off : b1;
            long srcLen = nextOff - (fr.off + (long)cdofs);
            const byte* maskEnd = F + (cdofs >= GP_HDR ? cdofs : GP_HDR);

            const char* st = "";
            std::vector<byte> buf;
            const byte* cd = nullptr;
            const byte* cdEnd = nullptr;
            const byte* src = F + cdofs;
            bool unpackOk = true;
            long produced = -1;

            if (cdofs < GP_HDR || srcLen < 0) {
                st = "BADLAYOUT";
                unpackOk = false;
            }
            else {
                switch (opt) {
                case 0:   // standart packing
                    produced = ulen;
                    if (ulen <= 0 || ulen > MAX_UNPACK_LEN) { unpackOk = false; st = "BADLEN"; }
                    else {
                        buf.assign((size_t)ulen, 0);
                        unpackOk = StdUnpack(src, (size_t)srcLen, buf.data(), ulen, voc, vocSize);
                    }
                    cd = buf.data(); cdEnd = buf.data() + buf.size();
                    break;
                case 1:   // national mask
                    produced = 4L * (ulen >> 2);
                    if (ulen <= 0 || ulen > MAX_UNPACK_LEN) { unpackOk = false; st = "BADLEN"; }
                    else {
                        buf.assign((size_t)produced, 0);
                        unpackOk = NatUnpack(src, (size_t)srcLen, buf.data(), ulen);
                    }
                    cd = buf.data(); cdEnd = buf.data() + buf.size();
                    break;
                case 38:  // grey
                    produced = 2L * ((ulen >> 1) >> 1);
                    if (ulen <= 0 || ulen > MAX_UNPACK_LEN) { unpackOk = false; st = "BADLEN"; }
                    else {
                        buf.assign((size_t)produced, 0);
                        unpackOk = GreyUnpack(src, (size_t)srcLen, buf.data(), ulen);
                    }
                    cd = buf.data(); cdEnd = buf.data() + buf.size();
                    break;
                case 42: case 43: case 44: // LZ
                    produced = ulen;
                    if (ulen <= 0 || ulen > MAX_UNPACK_LEN) { unpackOk = false; st = "BADLEN"; }
                    else {
                        buf.assign((size_t)ulen, 0);
                        unpackOk = LZUnpack(src, (size_t)srcLen, buf.data(), ulen);
                    }
                    cd = buf.data(); cdEnd = buf.data() + buf.size();
                    break;
                case 5:   // shadow: только форма
                    cd = nullptr; cdEnd = nullptr;
                    break;
                default:  // 2,3,4,6,7,39,41 — сырой поток
                    cd = src; cdEnd = src + srcLen;
                    break;
                }
            }

            size_t used = 0;
            if (unpackOk || cd || opt == 5)
                unpackOk = drawMaskedFrame(F, cd, cdEnd, maskEnd, fr.Lx, NLines,
                    canvas.data(), W, H, fr.dx - x0, fr.dy - y0, &used) && unpackOk;

            if (opt == 5) st = "SHADOW";
            else if (!unpackOk) st = (st[0] ? st : "FAIL");
            else if (produced < 0) { static char tmp[32]; snprintf(tmp, sizeof tmp, "RAW(%u)", (unsigned)used); st = tmp; }
            else if (used == (size_t)produced) st = "OK";
            else if (used < (size_t)produced) {
                static char tmp[32]; snprintf(tmp, sizeof tmp, "SHORT %d", (int)(produced - (long)used)); st = tmp;
            }
            else {
                static char tmp[32]; snprintf(tmp, sizeof tmp, "OVR %d", (int)((long)used - produced)); st = tmp;
            }

            printf("  fr %2u  %4dx%-4d dx=%-4d dy=%-4d mode=%-2d ulen=%-6d cdofs=%-5d used=%-6u %s\n",
                (unsigned)fi, fr.Lx, fr.Ly, fr.dx, fr.dy, opt, ulen, cdofs, (unsigned)used, st);

            if (st[0] == 'O') okF++; else if (st[0] == 'S' || st[0] == 'R') partF++; else badF++;

            if (o.dumpPic == n && o.dumpFrame == (int)fi)
                hexdump(F, (size_t)(nextOff - fr.off > 256 ? 256 : (nextOff - fr.off)), (size_t)fr.off);

            if (!o.listOnly) {
                std::vector<byte> fpix((size_t)fr.Lx * fr.Ly, 0);
                size_t u2 = 0;
                drawMaskedFrame(F, cd, cdEnd, maskEnd, fr.Lx, NLines,
                    fpix.data(), fr.Lx, fr.Ly, 0, 0, &u2);
                writeBMP(mkname2(o.outDir, L"pic%03d_f%02d.bmp", n, (int)fi), fr.Lx, fr.Ly, fpix);
            }
        }

        if (!o.listOnly)
            writeBMP(mkname(o.outDir, L"pic%03d.bmp", n), W, H, canvas);
    }

    printf("frames: OK=%d SHORT/RAW=%d FAIL/other=%d (total %d)\n", okF, partF, badF, totF);
    return okF > 0 ? 0 : 1;
}

// ---------- standalone RLC ----------
static bool decodeRLC(const byte* p, size_t n, int Lx, int Ly,
    std::vector<byte>& pix, size_t& consumed)
{
    const byte* end = p + n;
    const byte* p0 = p;
    pix.assign((size_t)Lx * Ly, 0);
    for (int y = 0; y < Ly; ++y) {
        if (p >= end) return false;
        int nsegs = *p++;
        int xpos = 0;
        byte* row = &pix[(size_t)y * Lx];
        for (int s = 0; s < nsegs; ++s) {
            if (p + 2 > end) return false;
            int skip = p[0];
            int draw = p[1];
            p += 2;
            xpos += skip;
            if (xpos + draw > Lx || p + draw > end) return false;
            memcpy(row + xpos, p, (size_t)draw);
            p += draw;
            xpos += draw;
        }
    }
    consumed = (size_t)(p - p0);
    return true;
}

static int runRLC(const std::vector<byte>& f, const Options& o)
{
    if (f.size() < 8) { fprintf(stderr, "file too small\n"); return 1; }
    int cnt = (int)rd32(&f[4]) & 0xFFFF;
    printf("RLC: sign=%08X, sprites: %d\n", rd32(&f[0]), cnt);
    if (8 + (size_t)cnt * 4 > f.size()) { fprintf(stderr, "offset table overflow\n"); return 1; }
    if (!o.listOnly) {
#ifdef _WIN32
        _wmkdir(o.outDir.c_str());
#else
        mkdir(o.outDir.c_str(), 0777);
#endif
    }
    int okF = 0, badF = 0;
    for (int i = 0; i < cnt; ++i) {
        long s0 = (long)rd32(&f[8 + (size_t)i * 4]);
        long s1 = (i + 1 < cnt) ? (long)rd32(&f[8 + (size_t)(i + 1) * 4]) : (long)f.size();
        if (s0 < 8 || s0 >= (long)f.size() || s1 <= s0) {
            printf("spr %3d: bad bounds (%ld..%ld)\n", i, s0, s1);
            badF++; continue;
        }
        int Lx = rd16(&f[s0]);
        int Ly = rd16(&f[s0 + 2]);
        long dlen = s1 - s0;
        std::vector<byte> pix; size_t consumed = 0;
        bool ok = Lx > 0 && Lx <= 8192 && Ly > 0 && Ly <= 8192 && dlen > 4 &&
            decodeRLC(f.data() + s0 + 4, (size_t)(dlen - 4), Lx, Ly, pix, consumed) &&
            consumed == (size_t)(dlen - 4);
        if (ok) {
            printf("spr %3d  %4dx%-4d  ofs=%-6ld len=%-6ld  OK\n", i, Lx, Ly, s0, dlen);
            okF++;
            if (!o.listOnly)
                writeBMP(mkname(o.outDir, L"spr%03d.bmp", i), Lx, Ly, pix);
        }
        else {
            printf("spr %3d  %4dx%-4d  ofs=%-6ld len=%-6ld  FAIL\n", i, Lx, Ly, s0, dlen);
            badF++;
        }
    }
    printf("sprites: OK=%d FAIL=%d\n", okF, badF);
    return okF > 0 ? 0 : 1;
}

// ---------- точка входа: wchar_t-пути через CommandLineToArgvW ----------
static std::string toNarrow(const pathstr& p)
{
#ifdef _WIN32
    int n = WideCharToMultiByte(CP_ACP, 0, p.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string r((size_t)(n > 0 ? n - 1 : 0), 0);
    if (n > 0) WideCharToMultiByte(CP_ACP, 0, p.c_str(), -1, r.data(), n, nullptr, nullptr);
    return r;
#else
    return p;
#endif
}

static int realMain(int argc, const std::vector<pathstr>& args)
{
    if (argc < 2) {
        printf("Usage:\n"
            "  gpview.exe file.gp [outdir] [-l] [-d pic:frame] [--pal file.pal] [--grd dir] [--fog]\n"
            "  gpview.exe file.rlc [outdir] [--pal file.pal] [--grd dir] [--fog]\n"
            "  -l        report only, no BMP output\n"
            "  -d p:f    hexdump of frame f of picture p\n"
            "  --pal     palette file (default: auto-search near the .gp)\n"
            "  --grd     directory with 0/ and 2/ GRD tables (default: palette dir)\n"
            "  --fog     apply fog encoder (T_fog) to modes 2/3/4/6/7/38/39 - for terrain,\n"
            "            NOT needed for interface GP\n");
        return 1;
    }
    Options o;
    pathstr inPath = args[1];
    int dumpArg = -1, palArg = -1, grdArg = -1;
    for (int i = 2; i < argc; ++i) {
        std::string a = toNarrow(args[i]);
        if (a == "-l") o.listOnly = true;
        else if (a.rfind("-d", 0) == 0) dumpArg = i;
        else if (a == "--pal") palArg = i;
        else if (a == "--grd") grdArg = i;
        else if (a == "--fog") o.fogMode = true;
        else if (dumpArg == i - 1) sscanf(a.c_str(), "%d:%d", &o.dumpPic, &o.dumpFrame);
        else if (palArg == i - 1) o.palFile = args[i];
        else if (grdArg == i - 1) {
            pathstr d = args[i];
            while (!d.empty() && (d.back() == L'/' || d.back() == L'\\')) d.pop_back(); // убрать хвостовой слэш
            o.grdDir = d;
        }
        else o.outDir = args[i];
    }



    // ---- палитра: явный --pal, иначе автопоиск рядом с входным файлом ----
    bool palOk = false;
    if (!o.palFile.empty()) {
        palOk = loadPAL(o.palFile);
        if (!palOk) fprintf(stderr, "cannot load palette: %s\n", toNarrow(o.palFile).c_str());
    }
    else {
        // каталог входного файла и его родитель (INTERFACE -> ru)
        size_t pos = inPath.find_last_of(PS("/\\"));
        pathstr dir = (pos == pathstr::npos) ? pathstr(L".") : inPath.substr(0, pos);
        palOk = tryLoadPalNear(dir);
        if (!palOk && pos != pathstr::npos) {
            size_t p2 = dir.find_last_of(PS("/\\"));
            if (p2 != pathstr::npos) palOk = tryLoadPalNear(dir.substr(0, p2));
        }
    }
    printf("palette: %s\n", palOk ? "loaded" : "NOT FOUND (grayscale fallback)");
    if (!o.grdDir.empty()) loadTables(o.grdDir);   // таблицы из каталога, заданного --grd
    else if (palOk) loadTables(palDir);            // старое поведение: от каталога палитры


    std::vector<byte> f;
    if (!readFile(inPath, f)) {
        fprintf(stderr, "cannot open: %s\n", toNarrow(inPath).c_str());
        return 1;
    }

    if (f.size() >= 4 && memcmp(f.data(), "GPAK", 4) == 0)
        return runGP(f, o);
    if (f.size() >= 8) {
        int cnt = (int)rd32(&f[4]) & 0xFFFF;
        if (cnt > 0 && cnt < 65536 && 8 + (size_t)cnt * 4 <= f.size()) {
            long s0 = (long)rd32(&f[8]);
            if (s0 >= 8 && s0 < (long)f.size())
                return runRLC(f, o);
        }
    }
    fprintf(stderr, "unrecognized format (neither GPAK nor RLC)\n");
    return 1;
}

#ifdef _WIN32
int main()
{
    int argc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!wargv) return 1;
    std::vector<pathstr> args;
    for (int i = 0; i < argc; ++i) args.push_back(wargv[i]);
    LocalFree(wargv);
    return realMain((int)args.size(), args);
}
#else
int main(int argc, char** argv)
{
    std::vector<pathstr> args;
    for (int i = 0; i < argc; ++i) args.push_back(argv[i]);
    return realMain(argc, args);
}
#endif
