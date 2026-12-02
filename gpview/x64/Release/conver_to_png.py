import os
import numpy as np
from PIL import Image

src_dir = r"E:\galaxy_group\Projects\Sources\Design\cossacks-1.52-platform\gpview\x64\Release\out\en"
out_dir = r"E:\galaxy_group\Projects\Sources\Design\cossacks-1.52-platform\gpview\x64\Release\out\bin_to_png"
os.makedirs(out_dir, exist_ok=True)

# Маппинг файлов на их реальные размеры (ширина, высота)
# Эти размеры взяты из вашей первой попытки конвертации, они наиболее вероятны
file_sizes = {
    "pic021.bin": (19, 145),
    "pic022.bin": (13, 145),
    "pic023.bin": (19, 145),
    "pic024.bin": (22, 157),
    "pic095.bin": (22, 43)
}

targets = ["pic021.bin", "pic022.bin", "pic023.bin", "pic024.bin", "pic095.bin"]

for name in targets:
    path = os.path.join(src_dir, name)
    if not os.path.isfile(path):
        print(f"Файл не найден: {path}")
        continue

    with open(path, "rb") as f:
        data = f.read()

    w, h = file_sizes[name]
    expected_pixels = w * h
    
    # Пропускаем первые 8 байт (маркер FF FF FF FF 00 00 00 00), берем пиксели следом
    # Проверяем, хватает ли данных
    if len(data) < 8 + expected_pixels:
        print(f"{name}: Недостаточно данных для размера {w}x{h}. Файл слишком мал.")
        continue

    pixels = np.frombuffer(data[8:8 + expected_pixels], dtype=np.uint8).reshape(h, w)
    
    # Создаем изображение в режиме палитры
    img = Image.fromarray(pixels, mode='P')
    
    # Попытка найти палитру в конце файла (стандартные 768 байт для 256 цветов)
    # Если в файле нет палитры, картинка будет черно-белой или искаженной
    if len(data) >= 8 + expected_pixels + 768:
        pal_data = data[-(768):]
        palette = np.frombuffer(pal_data, dtype=np.uint8)
        # PIL ожидает палитру в формате [R, G, B, R, G, B...] длиной 768
        img.putpalette(palette.tolist())
        print(f"{name}: Конвертировано ({w}x{h}), палитра применена.")
    else:
        print(f"{name}: Конвертировано ({w}x{h}), но палитра не найдена в файле. Изображение будет в оттенках серого.")

    output_path = os.path.join(out_dir, f"{os.path.splitext(name)}.png")
    img.save(output_path)
    print(f"  -> Сохранено: {output_path}")

print("\nГотово!")
