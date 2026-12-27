"""Draws the console pages' metal - console/web/metal/*.jpg - from noise: no game art.

    python teslatech/tools/plates.py [OUT]      (needs numpy and Pillow; only after changing a page's layout)

Each page has its own plate, 960x540 drawn at twice that, with the wells its panels sit in (app.js,
console.css). The same numbers give the same metal every time.
"""
import os, sys, numpy as np
from PIL import Image, ImageFilter, ImageDraw
out=sys.argv[1] if len(sys.argv)>1 else os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),'console','web','metal'); W,H=960,540; r=np.random.default_rng(7)
def noise(cell,w=W,h=H):
    s=r.random((h//cell+3,w//cell+3))*255
    return np.asarray(Image.fromarray(s.astype('uint8')).resize((w,h),Image.BICUBIC),float)/255
def fbm(c): return sum(noise(max(1,c>>i))*.5**i for i in range(5))/1.94
# brushed diagonally: noise stretched, then turned
g=Image.fromarray((r.random((260,1500))*255).astype('uint8')).resize((1500,1300),Image.BICUBIC)
g=g.filter(ImageFilter.GaussianBlur(.8)).rotate(32,Image.BICUBIC).crop((270,380,270+W,380+H))
brush=np.asarray(g,float)/255-.5
big=fbm(220)-.5; mid=fbm(40)-.5
y,x=np.mgrid[0:H,0:W]
L=66+big*62+mid*24+brush*26+(r.random((H,W))-.5)*7-16*(y/H)
rgb=np.stack([L*.93,L*1.06,L*.80],-1)
# rust and bare metal, eaten in from the corners
d=np.minimum.reduce([np.hypot(x-cx,(y-cy)*1.15) for cx,cy in((0,0),(W,0),(W,H))])
k=np.clip((1-d/190)*1.25+(fbm(34)-.5)*2.2-.25,0,1)[...,None]
rust=np.stack([L*1.45,L*.78,L*.42],-1); rgb=rgb*(1-k)+rust*k
b=np.clip((1-d/95)+(fbm(12)-.5)*3-.75,0,1)[...,None]; rgb=rgb*(1-b*.7)+np.stack([L*1.7]*3,-1)*b*.7
im=Image.fromarray(np.clip(rgb,0,255).astype('uint8')); dr=ImageDraw.Draw(im)
# hazard strip, worn
hz=Image.new('RGB',(W,12)); h=ImageDraw.Draw(hz)
for i in range(-20,W,40): h.polygon([(i,12),(i+12,0),(i+32,0),(i+20,12)],fill=(196,190,84))
a=np.asarray(hz,float); a=np.where(a.sum(-1,keepdims=True)<9,(34,52,36),a)*(.62+.6*fbm(18)[:12,:,None])
im.paste(Image.fromarray(np.clip(a,0,255).astype('uint8')),(0,0)); dr.line((0,12,W,12),fill=(16,20,14)); dr.line((0,13,W,13),fill=(118,126,98))
def well(x0,y0,x1,y1):
    dr.rectangle((x0-2,y0-2,x1+2,y1+2),fill=(24,29,20)); dr.line((x0-2,y1+2,x1+2,y1+2),fill=(116,124,96)); dr.line((x1+2,y0-2,x1+2,y1+2),fill=(116,124,96))
    dr.rectangle((x0,y0,x1,y1),fill=(0,0,0))
def display(x0,y0,x1,y1,c):            # a well with its right corners cut, c along each side
    p=lambda g:[(x0-g,y0-g),(x1-c+g*.4,y0-g),(x1+g,y0+c-g*.4),(x1+g,y1-c+g*.4),(x1-c+g*.4,y1+g),(x0-g,y1+g)]
    k=4; big=im.crop((x0-8,y0-8,x1+9,y1+9)).resize(((x1-x0+17)*k,(y1-y0+17)*k),Image.BICUBIC); b=ImageDraw.Draw(big)
    q=lambda g:[((x-x0+8.5)*k,(y-y0+8.5)*k) for x,y in p(g)]
    b.polygon(q(2.5),fill=(24,29,20)); o=q(2); b.line(o[1:],fill=(116,124,96),width=k); b.line(o[1:3],fill=(78,86,64),width=k); b.polygon(q(.5),fill=(0,0,0))
    im.paste(big.resize((x1-x0+17,y1-y0+17),Image.LANCZOS),(x0-8,y0-8))
def bolt(cx,cy):
    dr.ellipse((cx-5,cy-5,cx+5,cy+5),fill=(20,24,17)); dr.ellipse((cx-4,cy-4,cx+3,cy+3),fill=(104,112,88)); dr.line((cx-3,cy+1,cx+2,cy-2),fill=(30,35,25))
def seam(yy):
    dr.line((0,yy,W,yy),fill=(18,22,15)); dr.line((0,yy+1,W,yy+1),fill=(112,120,94))
def pipe(x0,y0,y1):
    dr.rectangle((x0-2,y0,x0+13,y1),fill=(14,17,12))
    for i in range(11):
        v=int(34+92*max(0,1-abs(i-3)/5)); dr.line((x0+i,y0,x0+i,y1),fill=(int(v*.86),v,int(v*.8)))
    for yy in range(y0+26,y1-10,58):
        dr.rectangle((x0-3,yy,x0+14,yy+9),fill=(58,68,50)); dr.line((x0-3,yy,x0+14,yy),fill=(140,150,120)); dr.line((x0-3,yy+9,x0+14,yy+9),fill=(16,20,13))
metal=im
def screen(name,cut):
    global im,dr
    im=metal.copy(); dr=ImageDraw.Draw(im); cut(); im.resize((1920,1080),Image.BICUBIC).save(out+'/'+name,quality=90,subsampling=0)
def setup():
    well(290,0,670,25)
    well(566,38,680,64); well(684,38,798,64); well(566,62,936,398); dr.rectangle((566,56,680,66),fill=0); dr.rectangle((684,56,798,66),fill=0)
    for p in((14,40),(550,40),(550,404),(14,404),(948,40),(948,404)): bolt(*p)
    for yy in(414,): dr.line((0,yy,W,yy),fill=(18,22,15)); dr.line((0,yy+1,W,yy+1),fill=(112,120,94))
def games():
    well(290,0,670,25); well(18,40,200,398); display(232,40,748,298,44); well(232,312,748,398); well(764,38,942,408)
    pipe(210,34,413)
    for p in((8,34),(8,405),(953,32),(953,408)): bolt(*p)
    seam(414)
def pods():
    well(290,0,670,25)
    for i in range(4): display(18+236*i,38,234+236*i,164,16)
    for i in range(5): well(18+116*i,180,130+116*i,206)
    well(18,204,706,400)
    for i in range(5): dr.rectangle((18+116*i,198,130+116*i,208),fill=0)
    for p in((8,30),(952,30),(8,405),(953,405),(716,190),(716,392)): bolt(*p)
    seam(414)
def settings():
    well(290,0,670,25)
    for i in range(4): well(18+116*i,38,130+116*i,64)
    well(18,62,690,400)
    for i in range(4): dr.rectangle((18+116*i,56,130+116*i,66),fill=0)
    pipe(702,34,413); well(726,40,942,398)
    for p in((8,30),(952,30),(8,405),(953,405)): bolt(*p)
    seam(414)
def match():
    well(290,0,670,25)
    for i in range(2): well(18+116*i,38,130+116*i,64)
    well(18,62,690,400)
    for i in range(2): dr.rectangle((18+116*i,56,130+116*i,66),fill=0)
    pipe(702,34,413); well(726,40,942,398)
    for p in((8,30),(952,30),(8,405),(953,405)): bolt(*p)
    seam(414)
def results():
    well(290,0,670,25); well(18,38,690,400); pipe(702,34,413); well(726,36,942,364)
    for p in((8,30),(952,30),(8,405),(953,405)): bolt(*p)
    seam(414)
for n,f in(('setup',setup),('games',games),('match',match),('results',results),('pods',pods),('settings',settings)): screen(n+'.jpg',f)
