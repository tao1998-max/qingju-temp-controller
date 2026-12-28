from PIL import Image, ImageDraw, ImageFont, ImageFilter
import os, math
W,H=480,320
BG=(228,232,238);CARD=(232,236,242);SH=(180,188,200);LINE=(201,210,221)
BLUE=(59,130,246);ORANGE=(249,115,22);GREEN=(22,163,74);RED=(220,38,38)
TXT=(46,58,71);DIM=(122,135,148)
def F(sz,b=False):
 p="/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc" if b else "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"
 return ImageFont.truetype(p,sz,index=2)
def neu(img,box,r=20):
    x0,y0,x1,y1=box
    sh=Image.new("RGBA",(W,H),(0,0,0,0)); sd=ImageDraw.Draw(sh)
    sd.rounded_rectangle([x0+5,y0+5,x1+5,y1+5],r,fill=SH+(255,))
    sd.rounded_rectangle([x0-4,y0-4,x1-4,y1-4],r,fill=(255,255,255,255))
    img.paste(Image.alpha_composite(img.convert("RGBA"),sh.filter(ImageFilter.GaussianBlur(4))).convert("RGB"),(0,0))
    d=ImageDraw.Draw(img)
    d.rounded_rectangle(box,r,fill=CARD,outline=(255,255,255),width=1)
    return d
def nav(d,active):
    d.rounded_rectangle([12,268,468,312],22,fill=(214,220,230))
    for i,t in enumerate(["主页","曲线","参数","报警","设置"]):
        x=18+i*90
        if i==active: d.rounded_rectangle([x,274,x+84,306],16,fill=BLUE)
        d.text((x+24,281),t,font=F(15,True),fill=(255,255,255) if i==active else DIM)
def header(d,sub=""):
    d.text((16,10),"青桔温控",font=F(19,True),fill=TXT)
    if sub: d.text((112,15),sub,font=F(12),fill=DIM)
    d.ellipse([392,16,402,26],fill=ORANGE); d.text((408,10),"加热中",font=F(14),fill=ORANGE)

# HOME
img=Image.new("RGB",(W,H),BG); d=ImageDraw.Draw(img); header(d)
d=neu(img,[16,44,292,252])
d.text((32,60),"当前温度",font=F(14),fill=DIM)
d.text((32,92),"186.5",font=F(66,True),fill=TXT)
d.text((238,112),"°C",font=F(20,True),fill=BLUE)
d.rounded_rectangle([32,190,276,200],5,fill=LINE)
d.rounded_rectangle([32,190,32+244*0.93,200],5,fill=BLUE)
d.text((32,212),"设定 200.0°C · 还差 13.5°C",font=F(13),fill=DIM)
for i,(n,v,c) in enumerate([("设定温度","200.0°C",ORANGE),("输出功率","72%",BLUE)]):
    y=44+i*108
    d=neu(img,[308,y,464,y+96])
    d.text((324,y+14),n,font=F(14),fill=DIM)
    d.text((324,y+38),v,font=F(30,True),fill=c)
nav(d,0); home=img
# fault variant
img2=home.copy(); d=ImageDraw.Draw(img2)
d.rounded_rectangle([16,40,464,72],10,fill=(254,226,226),outline=RED)
d.text((28,47),"⚠ 采集模块离线 · 已自动关加热",font=F(15,True),fill=RED)
fault=img2
# TREND
img=Image.new("RGB",(W,H),BG); d=ImageDraw.Draw(img); header(d,"温度曲线")
d=neu(img,[16,44,464,252])
pts=[(36+i*4.2,225-150*(1-math.exp(-i/26))) for i in range(100)]
d.line([(36,92),(444,92)],fill=ORANGE,width=2)
d.line(pts,fill=BLUE,width=3)
d.text((368,66),"设定 200",font=F(12),fill=ORANGE)
nav(d,1); trend=img
# LIST pages
def listpage(sub,groups,active):
    img=Image.new("RGB",(W,H),BG); d=ImageDraw.Draw(img); header(d,sub)
    d=neu(img,[16,44,464,252])
    y=56
    for g,rows in groups:
        d.text((32,y),g,font=F(13,True),fill=BLUE); y+=24
        for n,v in rows:
            d.text((32,y),n,font=F(14),fill=TXT)
            d.text((392,y),v,font=F(14),fill=DIM)
            d.text((444,y),">",font=F(14),fill=DIM)
            y+=26
            d.line([32,y-4,448,y-4],fill=LINE)
        y+=4
    # scrollbar
    d.rounded_rectangle([452,60,456,150],2,fill=BLUE)
    nav(d,active); return img
param=listpage("参数设置",[("温度控制",[("设定温度","200.0 °C"),("报警上限","220.0 °C")]),
                            ("PID 参数",[("比例 P","18.0"),("积分 I","240 s")])],2)
comm=listpage("通讯设置",[("对外通讯 · 从站",[("从站地址","1"),("波特率","9600")]),
                           ("采集总线 · 主站",[("采集模块地址","2"),("温度寄存器","0x0000")])],4)
# ALARM
img=Image.new("RGB",(W,H),BG); d=ImageDraw.Draw(img); header(d,"报警状态")
d=neu(img,[16,44,464,252])
lines=[("传感器故障：否",GREEN),("上限报警：否（220 ℃）",TXT),("下限报警：否（5 ℃）",TXT),
       ("偏差报警：否（±15 ℃）",TXT),("— 故障记录 —",DIM),("[12分] 故障恢复",DIM)]
y=64
for t,c in lines:
    d.text((32,y),t,font=F(15),fill=c); y+=30
nav(d,3); alarm=img
pages={"home":home,"trend":trend,"param":param,"alarm":alarm,"comm":comm}
os.makedirs("docs",exist_ok=True)
for n,im in pages.items(): im.resize((960,640),Image.LANCZOS).save(f"docs/ui-preview-{n}.png")
home.resize((960,640),Image.LANCZOS).save("docs/ui-preview.png")
home.resize((960,640),Image.LANCZOS).save("docs/ui-preview-landscape-cn.png")
fault.resize((960,640),Image.LANCZOS).save("docs/ui-preview-fault.png")
sheet=Image.new("RGB",(960,960),BG)
for i,n in enumerate(["home","trend","param","alarm","comm"]):
    sheet.paste(pages[n],((i%2)*480,(i//2)*320))
sheet.resize((960,960),Image.LANCZOS).save("docs/ui-preview-all.png")
print("previews done")
