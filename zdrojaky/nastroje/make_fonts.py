# Vyrobi fonts.h: jednobitove fonty vc. ceske diakritiky
import sys
from PIL import Image,ImageDraw,ImageFont
F=sys.argv[1]
TXT=''.join(chr(c) for c in range(32,127))+'°–áčďéěíňóřšťúůýžÁČĎÉĚÍŇÓŘŠŤÚŮÝŽ'
SETS=[('F_S',17,TXT),('F_M',24,TXT),('F_L',58,'0123456789-–,.°C '),('F_XL',122,'0123456789:-')]
print('// Vygenerovano nastroje/make_fonts.py\n#pragma once\n#include <stdint.h>\nstruct Glyph{uint16_t cp;uint32_t off;uint8_t w,h;int8_t x,y;uint8_t adv;};\nstruct Font{const Glyph*g;uint16_t n;const uint8_t*b;uint8_t cap;};')
for name,sz,chars in SETS:
    f=ImageFont.truetype(F,sz);asc,_=f.getmetrics();data=[];gl=[]
    for ch in sorted(set(chars)):
        im=Image.new('1',(sz*2,sz*2),0);d=ImageDraw.Draw(im);d.fontmode='1'
        d.text((sz//2,sz//4),ch,font=f,fill=1);bb=im.getbbox();adv=round(f.getlength(ch))
        if not bb: gl.append((ord(ch),len(data),0,0,0,0,adv));continue
        g=im.crop(bb);off=len(data);data+=g.tobytes()
        gl.append((ord(ch),off,g.width,g.height,bb[0]-sz//2,bb[1]-sz//4-asc,adv))
    cap=-min(g[5] for g in gl if g[0]==ord('0'))
    print(f'static const uint8_t {name}_b[]={{{",".join(map(str,data))}}};')
    print(f'static const Glyph {name}_g[]={{'+','.join('{%d,%d,%d,%d,%d,%d,%d}'%g for g in gl)+'};')
    print(f'static const Font {name}={{{name}_g,{len(gl)},{name}_b,{cap}}};')
