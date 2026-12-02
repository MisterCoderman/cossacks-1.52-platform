#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""gp_replace.py — замена одного кадра картинки в GP (GPAK) «Казаков 1.5x».

Использование:
  python gp_replace.py IN.GP PIC FRAME EDITED.BMP OUT.GP [--pal AGEW_1.PAL]

PIC и FRAME — как их печатает gpview: pic095_f01.bmp -> PIC=95, FRAME=1.
EDITED.BMP — отредактированный кадр, ОБЯЗАТЕЛЬНО тот же размер (8/24/32-битный BMP).
--pal — палитра игры (agew_1.pal); сопоставляет цвета правленого BMP с индексами.
  Для 8-битного BMP без неё берутся индексы из палитры самого BMP.

Особые цвета в EDITED.BMP:
  пурпурный (255,0,255) = «оставить исходный пиксель кадра без изменения».
Индекс 0 палитры при сопоставлении не используется (в движке он прозрачный).

Скрипт после записи сам перечитывает OUT.GP, декодирует ВСЕ кадры и сверяет их
с IN.GP (заменённый кадр — с EDITED.BMP). При любой ошибке файл удаляется.
"""
import struct, sys, os

GP_HDR = 23
MAGENTA = (255, 0, 255)

def rd16(b,o): return struct.unpack_from('<H', b, o)[0]
def rd32(b,o): return struct.unpack_from('<I', b, o)[0]
def rds32(b,o): return struct.unpack_from('<i', b, o)[0]

# ---------------- палитра: с диска как есть, без регенерации ----------------
def load_pal(path):
    d = open(path, 'rb').read()
    if len(d) < 768: raise SystemExit('палитра слишком мала: ' + path)
    pal = [(d[i*3], d[i*3+1], d[i*3+2]) for i in range(256)]
    return pal

# ---------------- чтение BMP (8/24/32 бит, без сжатия) ----------------
def read_bmp(path):
    d = open(path, 'rb').read()
    if d[:2] != b'BM': raise SystemExit('не BMP: ' + path)
    off = rd32(d, 10); dib = rd32(d, 14)
    w = rds32(d, 18); h = rds32(d, 22)
    bpp = rd16(d, 28); comp = rd32(d, 30)
    if comp != 0: raise SystemExit('сжатый BMP не поддерживается: ' + path)
    if bpp not in (8, 24, 32): raise SystemExit('bpp=%d не поддерживается (нужен 8/24/32)' % bpp)
    stride = ((bpp * w + 31) // 32) * 4
    bh = abs(h)
    bmp_pal = None
    if bpp == 8:
        poff = 14 + dib
        bmp_pal = []
        for i in range(256):
            j = poff + 4*i
            bmp_pal.append((d[j+2], d[j+1], d[j]) if j+4 <= len(d) else (0,0,0))
    rows = [None]*bh
    for ry in range(bh):
        y = bh-1-ry if h > 0 else ry          # BMP хранит строки снизу вверх
        p = off + ry*stride
        if bpp == 8:
            r = d[p:p+w]; rows[y] = r + b'\x00'*(w-len(r))
        else:
            step = bpp // 8                       # в файле порядок B,G,R — разворачиваем в R,G,B
            rows[y] = [ (d[p+step*x+2], d[p+step*x+1], d[p+step*x]) for x in range(w) ]
    return w, bh, rows, bmp_pal

# ---------------- разбор GPAK ----------------
class Fr: pass

def parse_gp(data):
    if data[:4] != b'GPAK': raise SystemExit('не GPAK-файл')
    npics = rd16(data, 4)
    vocOfs = rds32(data, 8)
    table_end = 14 + npics*4
    offs = [rds32(data, 14+4*n) for n in range(npics)]
    pics = []
    for n in range(npics):
        b0 = offs[n]; b1 = offs[n+1] if n+1 < npics else len(data)
        if not (table_end <= b0 < len(data)) or b1 <= b0 or b1 > len(data):
            pics.append(None); continue
        frames = []; ok = True; P = b0
        while True:
            if P + GP_HDR > b1: break
            fr = Fr()
            fr.off = P; fr.next = rds32(data, P)
            fr.dx = rd16(data, P+4); fr.dy = rd16(data, P+6)
            fr.lx = rd16(data, P+8); fr.ly = rd16(data, P+10)
            if not (0 < fr.lx <= 8192 and 0 < fr.ly <= 8192): ok = False; break
            fr.optx = data[P+16]; fr.opt = fr.optx & 63
            fr.cdata = rds32(data, P+17)
            fr.nlines = rd16(data, P+21)
            fr.cdofs = (fr.cdata & 16383) + (16384 if fr.optx & 64 else 0) + (32768 if fr.optx & 128 else 0)
            frames.append(fr)
            if fr.next == -1: break
            Pn = b0 + fr.next
            if Pn <= P or Pn + GP_HDR > b1: ok = False; break
            P = Pn
        pics.append((b0, b1, frames, ok))
    return npics, vocOfs, table_end, offs, pics

# ---------------- распаковщики (порт из gpview.cpp) ----------------
def std_unpack(src, ulen, voc):
    dest = bytearray(); si = 0; rem = ulen
    while rem > 0:
        if si >= len(src): return None
        flags = src[si]; si += 1
        for bit in range(7, -1, -1):
            if rem <= 0: break
            if flags & (1 << bit):
                if si + 2 > len(src): return None
                tok = src[si] | (src[si+1] << 8); si += 2
                ln = (tok >> 12) + 3; off = tok & 0xFFF
                if off + ln > len(voc): return None
                if ln > rem: ln = rem
                dest += voc[off:off+ln]; rem -= ln
            else:
                if si >= len(src): return None
                dest.append(src[si]); si += 1; rem -= 1
    return bytes(dest)

def nat_unpack(src, ulen):
    cnt = ulen >> 2
    if len(src) < cnt: return None
    out = bytearray()
    for i in range(cnt):
        v = src[i]; out += bytes((v & 3, (v >> 2) & 3, (v >> 4) & 3, (v >> 6) & 3))
    return bytes(out)

def grey_unpack(src, ulen):
    cnt = (ulen >> 1) >> 1
    if len(src) < cnt: return None
    out = bytearray()
    for i in range(cnt):
        v = src[i]; out.append((v & 0xF) << 1); out.append((v >> 4) << 1)
    return bytes(out)

def lz_unpack(src, ulen):
    dest = bytearray(); si = 0; rem = ulen
    while rem > 0:
        if si >= len(src): return None
        flags = src[si]; si += 1
        for bit in range(8):
            if rem <= 0: break
            if flags & (1 << bit):
                if si + 2 > len(src): return None
                ref = src[si] | (src[si+1] << 8); si += 2
                ln = (ref >> 13) + 3; off = ref & 0x1FFF
                spos = len(dest) - off - 1
                if spos < 0: return None
                for _ in range(ln):
                    if rem <= 0: break
                    dest.append(dest[spos]); spos += 1; rem -= 1
            else:
                if si >= len(src): return None
                dest.append(src[si]); si += 1; rem -= 1
    return bytes(dest)

def decode_frame(data, fr, block_end, voc):
    if fr.cdofs < GP_HDR: return None
    src = data[fr.off + fr.cdofs : block_end]
    ulen = fr.cdata >> 14; opt = fr.opt
    if opt == 0:  return std_unpack(src, ulen, voc) if ulen > 0 else None
    if opt == 1:  return nat_unpack(src, ulen)
    if opt == 38: return grey_unpack(src, ulen)
    if opt in (42, 43, 44): return lz_unpack(src, ulen) if ulen > 0 else None
    if opt == 5:  return None                 # тень: данных нет
    return src                                 # 2,3,4,6,7,39,41 — сырой поток

# ---------------- маска (порт GP_ShowMaskedPict) ----------------
def mask_positions(data, fr):
    pos = []; m = fr.off + GP_HDR; mend = fr.off + fr.cdofs
    nl = fr.nlines if 0 < fr.nlines <= fr.ly else fr.ly
    for line in range(nl):
        if m >= mend: return None
        c = data[m]; m += 1
        if c == 0: continue
        xpos = 0
        if c & 0x80:
            sp = 16 if c & 0x40 else 0; px = 16 if c & 0x20 else 0
            for _ in range(c & 31):
                if m >= mend: return None
                seg = data[m]; m += 1
                xpos += (seg & 0xF) | sp
                draw = (seg >> 4) | px
                pos.extend((xpos + k, line) for k in range(draw)); xpos += draw
        else:
            for _ in range(c):
                if m + 2 > mend: return None
                xpos += data[m]; draw = data[m+1]; m += 2
                pos.extend((xpos + k, line) for k in range(draw)); xpos += draw
    return pos

def render_frame(vals, pos, lx, ly):
    pix = bytearray(lx * ly)
    for (x, y), v in zip(pos, vals):
        if 0 <= x < lx and 0 <= y < ly: pix[y * lx + x] = v
    return bytes(pix)

# ---------------- запись нового кадра: opt=0, только литералы ----------------
def std_pack_literals(vals):
    out = bytearray(); i = 0; n = len(vals)
    while i < n:
        chunk = min(8, n - i)
        out.append(0); out += bytes(vals[i:i+chunk]); i += chunk
    return bytes(out)

# ---------------- запись BMP для наглядной проверки ----------------
def write_bmp(path, lx, ly, pix, pal):
    stride = (lx + 3) & ~3
    fp = open(path, 'wb')
    fp.write(struct.pack('<2sIHHI', b'BM', 14 + 40 + 1024 + stride*ly, 0, 0, 14 + 40 + 1024))
    fp.write(struct.pack('<IiiHHIIiiII', 40, lx, ly, 1, 8, 0, stride*ly, 0, 0, 256, 256))
    for i in range(256):
        c = pal[i] if pal else (i, i, i)
        fp.write(bytes((c[2], c[1], c[0], 0)))
    row = bytearray(stride)
    for y in range(ly-1, -1, -1):
        row[:lx] = pix[y*lx:(y+1)*lx]; fp.write(bytes(row))
    fp.close()

# ---------------- проверка: перечитать и сравнить ----------------
def render_all(data, npics, vocOfs, pics):
    voc = data[vocOfs:] if 0 < vocOfs < len(data) else data
    res = []
    for pic in pics:
        if pic is None: res.append(None); continue
        b0, b1, frames, ok = pic
        if not ok: res.append(None); continue
        rr = []
        for i, fr in enumerate(frames):
            be = frames[i+1].off if i + 1 < len(frames) else b1
            vals = decode_frame(data, fr, be, voc)
            pos = mask_positions(data, fr)
            rr.append(None if vals is None or pos is None
                      else render_frame(vals, pos, fr.lx, fr.ly))
        res.append(rr)
    return res

def main():
    a = sys.argv[1:]
    pal_path = None
    if '--pal' in a:
        i = a.index('--pal'); pal_path = a[i+1]; del a[i:i+2]
    if len(a) != 5:
        print(__doc__); sys.exit(1)
    ingp, pic_no, frame_no, bmp_path, outgp = a[0], int(a[1]), int(a[2]), a[3], a[4]

    data = open(ingp, 'rb').read()
    npics, vocOfs, table_end, offs, pics = parse_gp(data)
    print('GPAK: картинок %d, voc@%d' % (npics, vocOfs))
    if pic_no >= npics or pics[pic_no] is None: raise SystemExit('картинка %d не разобралась' % pic_no)
    b0, b1, frames, ok = pics[pic_no]
    if not ok: raise SystemExit('цепочка кадров картинки %d битая — замена невозможна' % pic_no)
    if frame_no >= len(frames): raise SystemExit('в картинке %d только %d кадров' % (pic_no, len(frames)))
    fr = frames[frame_no]
    next_off = frames[frame_no+1].off if frame_no + 1 < len(frames) else b1
    print('цель: pic%d fr%d %dx%d dx=%d dy=%d opt=%d ulen=%d cdofs=%d'
          % (pic_no, frame_no, fr.lx, fr.ly, fr.dx, fr.dy, fr.opt, fr.cdata >> 14, fr.cdofs))
    if fr.cdofs < GP_HDR: raise SystemExit('BADLAYOUT кадра')

    pos = mask_positions(data, fr)
    if pos is None: raise SystemExit('маска кадра битая')
    n = len(pos)
    if n == 0: raise SystemExit('маска не рисует ни одного пикселя — менять нечего')
    if n >= (1 << 17): raise SystemExit('слишком много пикселей: %d' % n)
    print('нарисованных пикселей в кадре: %d, строк маски: %d' % (n, fr.nlines))

    # исходные значения кадра — для пурпурных пикселей («оставить как есть»)
    voc = data[vocOfs:] if 0 < vocOfs < len(data) else data
    orig_vals = decode_frame(data, fr, next_off, voc)
    orig_by_pos = None
    if orig_vals is not None and len(orig_vals) >= len(pos):
        orig_by_pos = dict(zip(pos, orig_vals))

    w, bh, rows, bmp_pal = read_bmp(bmp_path)
    if w != fr.lx or bh != fr.ly:
        raise SystemExit('размер BMP %dx%d не совпадает с кадром %dx%d — правьте без изменения размера'
                         % (w, bh, fr.lx, fr.ly))
    pal = load_pal(pal_path) if pal_path else None
    if pal is None:
        if bmp_pal is None: raise SystemExit('для 24-битного BMP нужен --pal')
        pal = list(bmp_pal)
        print('внимание: --pal не задан, индексы берутся из палитры BMP')

    cmap = {}
    for i in range(1, 256):                    # индекс 0 (прозрачный) не используем
        cmap.setdefault(pal[i], i)
    def map_rgb(rgb):
        v = cmap.get(rgb)
        if v is None:
            bd = None; best = 1
            for i in range(1, 256):
                c = pal[i]
                d2 = (c[0]-rgb[0])**2 + (c[1]-rgb[1])**2 + (c[2]-rgb[2])**2
                if bd is None or d2 < bd: bd, best = d2, i
            cmap[rgb] = best; v = best
        return v
    vals = []; kept = 0
    for (x, y) in pos:
        v = rows[y][x]
        rgb = v if isinstance(v, tuple) else bmp_pal[v]
        if rgb == MAGENTA:
            if orig_by_pos is None:
                raise SystemExit('пурпурный пиксель (%d,%d), но исходный кадр не декодирован' % (x, y))
            vals.append(orig_by_pos.get((x, y), 0)); kept += 1
        else:
            vals.append(map_rgb(rgb))
    if kept: print('пикселей «оставить как есть» (пурпур): %d' % kept)

    mask = data[fr.off + GP_HDR : fr.off + fr.cdofs]
    cdofs = fr.cdofs
    bits = 128 if cdofs >= 32768 else (64 if cdofs >= 16384 else 0)
    assert bits == 0 or cdofs - bits == cdofs & 16383
    hdr = bytearray(data[fr.off : fr.off + GP_HDR])
    hdr[16] = bits                                   # opt = 0
    struct.pack_into('<i', hdr, 17, (len(vals) << 14) | (cdofs & 16383))
    newdata = std_pack_literals(vals)
    new_region = bytes(hdr) + mask + newdata
    old_len = next_off - fr.off

    if len(new_region) <= old_len:                   # правка на месте — безопаснее всего
        out = bytearray(data)
        out[fr.off : fr.off + old_len] = new_region + b'\x00' * (old_len - len(new_region))
        mode = 'на месте'
    else:                                            # кадр вырос — пересборка файла
        if vocOfs <= 0 or vocOfs < table_end:
            raise SystemExit('кадр вырос, но пересборка невозможна (Voc перекрывает таблицу)')
        for i in range(npics - 1):
            if offs[i] >= offs[i+1]: raise SystemExit('таблица не монотонна — пересборка отменена')
        blocks = []
        for k in range(npics):
            pk = pics[k]
            if pk is None: raise SystemExit('картинка %d не разобралась — пересборка отменена' % k)
            kb0, kb1, kf, kok = pk
            if not kok or k == pic_no:
                if not kok: blocks.append(data[kb0:kb1]); continue
                regs = []
                for i, f2 in enumerate(kf):
                    nbe = kf[i+1].off if i + 1 < len(kf) else kb1
                    if i == frame_no: regs.append(bytearray(new_region))
                    else: regs.append(bytearray(data[f2.off:nbe]))
                blk = bytearray()
                for i, r in enumerate(regs):
                    struct.pack_into('<i', r, 0, (len(blk) + len(r)) if i + 1 < len(regs) else -1)
                    blk += r
                blocks.append(bytes(blk))
            else:
                blocks.append(data[kb0:kb1])
        body = bytearray(); newoffs = []
        for blk in blocks:
            newoffs.append(table_end + len(body)); body += blk
        out = bytearray(data[:table_end])
        struct.pack_into('<i', out, 8, table_end + len(body))
        for k, o in enumerate(newoffs): struct.pack_into('<I', out, 14 + 4*k, o)
        out += body + data[vocOfs:]
        mode = 'пересборка'
    open(outgp, 'wb').write(bytes(out))
    print('записано: %s (%s), кадр %d -> %d байт (было %d)'
          % (outgp, mode, frame_no, len(new_region), old_len))

    # ---- самопроверка ----
    n2, v2, t2, o2, p2 = parse_gp(bytes(out))
    ro = render_all(data, npics, vocOfs, pics)
    rn = render_all(bytes(out), n2, v2, p2)
    bad = 0; checked = 0
    for k in range(npics):
        if (ro[k] is None) != (rn[k] is None):
            bad += 1; print('  ПОТЕРЯНА КАРТИНКА pic%d (была: %s)' % (k, 'OK' if ro[k] else 'None'))
            continue
        if ro[k] is None: continue
        if len(ro[k]) != len(rn[k]):
            bad += 1; print('  ЧИСЛО КАДРОВ pic%d: было %d, стало %d' % (k, len(ro[k]), len(rn[k])))
            continue
        for j in range(len(ro[k])):
            if k == pic_no and j == frame_no:
                intend = render_frame(vals, pos, fr.lx, fr.ly)
                good = (rn[k][j] == intend)
            else:
                good = (ro[k][j] == rn[k][j])
            checked += 1
            if not good:
                bad += 1; print('  НЕСОВПАДЕНИЕ: pic%d fr%d' % (k, j))
    print('проверка: кадров %d, несовпадений %d — %s' % (checked, bad, 'OK' if bad == 0 else 'ОШИБКА'))
    if bad: os.remove(outgp); raise SystemExit('вывод удалён')
    if pic_no < len(p2) and p2[pic_no]:
        pf = p2[pic_no][2][frame_no]
        write_bmp(os.path.splitext(outgp)[0] + '_check.bmp', pf.lx, pf.ly,
                  rn[pic_no][frame_no], pal)
        print('контрольный кадр: %s' % (os.path.splitext(outgp)[0] + '_check.bmp'))

if __name__ == '__main__':
    main()
