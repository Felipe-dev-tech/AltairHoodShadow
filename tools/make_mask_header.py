"""Gera src/mask_v3.h a partir de mask/mascara_oclusao_v3.png (512x512, 1 canal).
Generates src/mask_v3.h from mask/mascara_oclusao_v3.png (512x512, 1 channel).
Linha 0 do PNG = v=0 da textura do rosto; 255 = sem oclusao. / PNG row 0 = face texture v=0; 255 = no occlusion.
Uso / usage: python tools/make_mask_header.py"""
import os, sys, hashlib
here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, here)
from pngio import read_png

root = os.path.dirname(here)
src = os.path.join(root, 'mask', 'mascara_oclusao_v3.png')
dst = os.path.join(root, 'src', 'mask_v3.h')
w, h, c, rows = read_png(src)
assert (w, h, c) == (512, 512, 1), (w, h, c)
data = b''.join(bytes(r[:w]) for r in rows)
sha = hashlib.sha256(open(src, 'rb').read()).hexdigest()
with open(dst, 'w', newline='\n') as f:
    f.write('/* Gerado por tools/make_mask_header.py - NAO editar.\n')
    f.write(f' * Mascara v3 aprovada (mascara_oclusao_v3.png, sha256 {sha[:16]}), 512x512, 1 byte por texel,\n')
    f.write(' * linha 0 = v=0 da textura do rosto. 255 = sem oclusao. */\n')
    f.write('#define MASK_SIZE 512\n')
    f.write('static const unsigned char g_maskV3[MASK_SIZE * MASK_SIZE] = {\n')
    for i in range(0, len(data), 32):
        f.write(','.join(str(b) for b in data[i:i + 32]) + ',\n')
    f.write('};\n')
print(dst, len(data), 'bytes; min', min(data), 'max', max(data))
