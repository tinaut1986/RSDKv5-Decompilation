#!/usr/bin/env python3
"""Draws the console shown in the game's Options > Controls (issue #39): a New Nintendo 3DS and the two PS Vita
models, in the palette and style of the game's own controller pictures. Every pixel comes from this script, none from the game's data.

  make-pad-art.py            # writes RSDKv5/RSDK/Dev/CTR/PadArt.inc (PadArt.cpp, GameInfo.c)
  make-pad-art.py --png DIR  # pad-3ds.png, pad-vita.png and pad-vita2.png, to look at

The palette is UI/Controllers.gif's; INDEX has each colour's place in it. Needs Pillow.
"""
import math
import os
import sys
from PIL import Image, ImageDraw, ImageChops
K,D,M,B,L,C,W=[tuple(int(h[i:i+2],16) for i in (0,2,4))+(255,) for h in ("000000","282028","484868","587090","80a0b0","98c0c8","f0f0f0")]
PK,RD,GR,BL=(240,128,136,255),(240,96,128,255),(96,192,192,255),(40,144,224,255)
FONT={'A':[".###.","#...#","#...#","#####","#...#","#...#"],'B':["####.","#...#","####.","#...#","#...#","####."],
'X':["#...#",".#.#.","..#..","..#..",".#.#.","#...#"],'Y':["#...#",".#.#.","..#..","..#..","..#..","..#.."]}
FONT3={'A':[".#.","#.#","###","#.#","#.#"],'B':["##.","#.#","##.","#.#","##."],'X':["#.#","#.#",".#.","#.#","#.#"],'Y':["#.#","#.#",".#.",".#.",".#."]}
class P:
    def __init__(s,w,h): s.i=Image.new("RGBA",(w,h)); s.d=ImageDraw.Draw(s.i)
    def rr(s,x,y,w,h,r,f): s.d.rounded_rectangle((x,y,x+w-1,y+h-1),r,fill=f)
    def r(s,x,y,w,h,f): s.d.rectangle((x,y,x+w-1,y+h-1),fill=f)
    def c(s,x,y,r,f): # disc of diameter 2r+1
        for yy in range(-r,r+1):
            for xx in range(-r,r+1):
                if xx*xx+yy*yy<=r*r+r*.8: s.i.putpixel((x+xx,y+yy),f)
    def arc(s,x,y,r,f,test):
        for yy in range(-r-1,r+2):
            for xx in range(-r-1,r+2):
                d=xx*xx+yy*yy
                if (r-1)**2+(r-1)*.8<d<=r*r+r*.8 and test(xx,yy): s.i.putpixel((x+xx,y+yy),f)
    def g(s,x,y,rows,f):
        for j,l in enumerate(rows):
            for i,ch in enumerate(l):
                if ch=='#': s.i.putpixel((x+i,y+j),f)
    def stick(s,x,y,r):
        s.c(x,y,r,K); s.c(x,y,r-1,D); s.arc(x,y,r-1,M,lambda a,b:b<-r//3); s.c(x,y,r-3,K); s.c(x,y,r-4,M)
        s.arc(x,y,r-4,B,lambda a,b:b<0 and abs(a)<r-4)
    def dpad(s,x,y,a,w,base=D,edge=K,hi=M,arrow=K):
        h=w//2
        s.r(x-a-1,y-h-1,2*a+3,w+2,edge); s.r(x-h-1,y-a-1,w+2,2*a+3,edge)
        s.r(x-a,y-h,2*a+1,w,base); s.r(x-h,y-a,w,2*a+1,base)
        s.r(x-h,y-a,w,1,hi); s.r(x-a,y-h,a-h,1,hi); s.r(x+h+1,y-h,a-h,1,hi)
        for dx,dy in((0,-1),(0,1),(-1,0),(1,0)):
            tx,ty=x+dx*(a-1),y+dy*(a-1); q=[(tx,ty)]
            for k in(-1,0,1): q.append((tx-dx+(k if dx==0 else 0),ty-dy+(k if dy==0 else 0)))
            for p in q: s.i.putpixel(p,arrow)
    def btn(s,x,y,ch,col=W,r=4):
        s.c(x,y,r,K); s.c(x,y,r-1 if r<4 else r,D); s.arc(x,y,r,K,lambda a,b:b>=r-1); s.arc(x,y,r,M,lambda a,b:b<=-r+1)
        f=FONT[ch] if r>4 else FONT3[ch]; s.g(x-len(f[0])//2,y-len(f)//2,f,col)
    def glare(s,x,y,w,h,bands,f):
        for yy in range(h):
            for xx in range(w):
                if any(a<=xx+yy<b for a,b in bands): s.i.putpixel((x+xx,y+yy),f)
    def edge(s,box,r,f,test):
        """one-pixel lit edge along the inside of a rounded rectangle"""
        x,y,w,h=box; a=Image.new("L",s.i.size); ImageDraw.Draw(a).rounded_rectangle((x,y,x+w-1,y+h-1),r,fill=255)
        b=Image.new("L",s.i.size); ImageDraw.Draw(b).rounded_rectangle((x+1,y+1,x+w-2,y+h-2),max(r-1,0),fill=255)
        m=ImageChops.subtract(a,b)
        for yy in range(y,y+h):
            for xx in range(x,x+w):
                if m.getpixel((xx,yy)) and test(xx-x,yy-y): s.i.putpixel((xx,yy),f)
    def shadow(s,n=3):
        o=Image.new("RGBA",(s.i.width+n,s.i.height+n)); m=s.i.getchannel("A")
        for k in range(1,n+1): o.paste(W,(k,k),m)
        o.paste(s.i,(0,0),m); return o
def line(points,x):
    """height at x of a line through the points"""
    for (x0,y0),(x1,y1) in zip(points,points[1:]):
        if x0<=x<=x1: return y0+(y1-y0)*(x-x0)/(x1-x0)
    return None
def joined(c1,c2,r):
    """the pixels of two discs (x, y, radius) and of a neck between them whose sides are arcs of radius r, tangent to both"""
    (x1,y1,r1),(x2,y2,r2)=c1,c2; dx,dy=x2-x1,y2-y1; n=math.hypot(dx,dy); dx/=n; dy/=n
    a=((r1+r)**2-(r2+r)**2+n*n)/(2*n); h=math.sqrt((r1+r)**2-a*a); out=set()
    for y in range(int(min(y1-r1,y2-r2))-1,int(max(y1+r1,y2+r2))+2):
        for x in range(int(min(x1-r1,x2-r2))-1,int(max(x1+r1,x2+r2))+2):
            u=(x-x1)*dx+(y-y1)*dy; v=abs((y-y1)*dx-(x-x1)*dy) # along the line of the centres, and away from it
            neck=0<=u<=n and v<=(h*u/a if u<a else h*(n-u)/(n-a)) and math.hypot(u-a,v-h)>=r
            if neck or math.hypot(x-x1,y-y1)<=r1 or math.hypot(x-x2,y-y2)<=r2: out.add((x,y))
    return out
def vita():
    """PS Vita (the first model): a black face in a silver frame, which shows as the shoulder buttons above and as the two
    strap loops below"""
    w,h=220,99; p=P(w,h)
    def inset(n):
        a=Image.new("L",(w,h)); ImageDraw.Draw(a).rounded_rectangle((n,1+n,w-1-n,h-1-n),46-n,fill=255); return a.load()
    out,rim,face,hole=inset(0),inset(1),inset(2),inset(3)
    top=[(0,13),(15,13),(24,12),(31,10),(35,6),(41,1)]; bot=[(0,86),(15,86),(33,89),(37,93),(42,99)]
    for y in range(h):
        for x in range(w):
            if not out[x,y]: continue
            mx=min(x,w-1-x); t,b=line(top,mx),line(bot,mx); f=K
            if rim[x,y]:
                f=B if y<60 else M
                if t is not None and y<t: f=L if rim[x,y-1] else C
                elif t is not None and y<t+1: f=K
                elif b is not None and y>b: f=None if hole[x,y] and y>b+2 and mx>17 else B
                elif b is not None and y>b-1: f=K
                elif face[x,y]: f=D
            if f: p.i.putpixel((x,y),f)
    p.r(42,2,w-84,1,M)
    # screen: black glass, picture area
    p.rr(41,8,138,79,2,K); p.r(43,10,134,75,D)
    p.glare(43,10,134,75,[(52,66),(104,130)],M)
    # the lighter wells: one round the D-pad / the shapes, joined to the stick's
    for x,sx in((22,27),(w-23,w-28)):
        well=joined((x,34,13.4),(sx,60,9.4),8)
        for i,j in well:
            for q in((i-1,j),(i+1,j),(i,j-1),(i,j+1)):
                if q not in well: p.i.putpixel(q,K)
        for q in well: p.i.putpixel(q,M)
        p.arc(x,34,13,B,lambda a,b:b<-7)
        p.c(sx,60,8,K); p.c(sx,60,7,B); p.c(sx,60,6,K); p.c(sx,60,5,D); p.arc(sx,60,5,M,lambda a,b:b<-1)
    # D-pad: four keys that meet at the middle
    x,y=22,34
    p.dpad(x,y,10,7,base=D,edge=K,hi=B,arrow=L)
    for k in range(-3,4):
        for q in((x+k,y+k),(x+k,y-k)): p.i.putpixel(q,K)
    # shapes
    x=w-23
    for dx,dy in((0,-9),(9,0),(0,9),(-9,0)): p.c(x+dx,y+dy,5,K); p.c(x+dx,y+dy,4,D); p.arc(x+dx,y+dy,4,B,lambda a,b:b<=-3)
    p.g(x-2,y-12,["..#..",".#.#.",".#.#.","#...#","#####"],GR); p.g(x+7,y-2,[".###.","#...#","#...#","#...#",".###."],RD)
    p.g(x-2,y+7,["#...#",".#.#.","..#..",".#.#.","#...#"],BL); p.g(x-11,y-2,["#####","#...#","#...#","#...#","#####"],PK)
    # camera, speakers, PS button, select and start
    p.c(186,20,2,K); p.i.putpixel((186,20),M)
    for x0 in(6,w-13):
        for i in range(6): p.i.putpixel((x0+i%3*3,62+i//3*3),K)
    p.rr(17,75,15,8,4,K); p.rr(18,76,13,6,3,D); p.r(21,76,7,1,M); p.r(23,78,3,2,B)
    for x in(184,196): p.rr(x,76,10,6,3,K); p.rr(x+1,77,8,4,2,D); p.r(x+3,77,4,1,M)
    return p.shadow()
def vita2():
    """PS Vita, second model (PCH-2000): black all over, white shoulder buttons, the front in three pieces, the sticks apart
    from the wells, round PS / SELECT / START. Same size as vita(); places measured on a photo"""
    w,h=220,99; p=P(w,h)
    def inset(n):
        a=Image.new("L",(w,h)); ImageDraw.Draw(a).rounded_rectangle((n,1+n,w-1-n,h-1-n),46-n,fill=255); return a.load()
    out,rim,face,deep=inset(0),inset(1),inset(2),inset(3)
    top=[(0,12),(14,11),(22,10),(27,9),(33,6),(37,3),(41,1)]; bot=[(0,87),(14,87),(22,87),(28,90),(33,93),(39,98),(41,99)]
    for y in range(h):
        for x in range(w):
            if not out[x,y]: continue
            mx=min(x,w-1-x); t,b=line(top,mx),line(bot,mx); f=K
            if rim[x,y]:
                f=D
                if t is not None and y<t: f=W if rim[x,y-1] else C
                elif t is not None and y<t+2: f=K if y<t+1 else M
                elif b is not None and b<=y<b+1: f=K
                elif b is not None and y>b: f=M
                elif not face[x,y]: f=L if y<44 else B if y<72 else M
                elif not deep[x,y]: f=B if y<44 else M
            if f: p.i.putpixel((x,y),f)
    # strap loops: a slanted slot each, with the picture's white shadow in it
    for x in range(22,35):
        c=88.8+(x-22)*.5
        for y in range(86,97):
            for q in(x,w-1-x):
                if abs(y-c)<=1.1 and 23<=x<=33: p.i.putpixel((q,y),W)
                elif abs(y-c)<=2.1: p.i.putpixel((q,y),K)
    # the middle piece, with its seam
    a=Image.new("L",(w,h)); ImageDraw.Draw(a).rounded_rectangle((37,2,w-38,h-3),6,outline=255)
    for y in range(h):
        for x in range(w):
            if a.getpixel((x,y)): p.i.putpixel((x,y),M)
    p.rr(43,10,134,76,1,K); p.r(44,11,132,73,D); p.glare(44,11,132,73,[(52,66),(104,130)],M)
    # wells of the D-pad and the shapes
    for x in(21,w-22):
        p.c(x,34,14,K); p.c(x,34,13,M); p.arc(x,34,13,B,lambda a,b:b>7)
    # sticks, on their own
    for x in(26,w-27):
        p.c(x,60,8,K); p.arc(x,60,8,M,lambda a,b:b>4); p.c(x,60,6,D); p.arc(x,60,6,L,lambda a,b:abs(b)<4); p.arc(x,60,6,M,lambda a,b:abs(b)>=4)
        p.arc(x,60,5,K,lambda a,b:True); p.c(x,60,4,D); p.arc(x,60,4,M,lambda a,b:b<-2)
    # D-pad: four keys that meet at the middle
    x,y=21,34
    p.dpad(x,y,10,7,base=D,edge=K,hi=B,arrow=L)
    for k in range(-3,4):
        for q in((x+k,y+k),(x+k,y-k)): p.i.putpixel(q,K)
    # shapes: grey on this model, coloured here as in the game's own pictures
    x=w-22
    for dx,dy in((0,-9),(9,0),(0,9),(-9,0)): p.c(x+dx,y+dy,5,K); p.c(x+dx,y+dy,4,D); p.arc(x+dx,y+dy,4,B,lambda a,b:b<=-3)
    p.g(x-2,y-12,["..#..",".#.#.",".#.#.","#...#","#####"],GR); p.g(x+7,y-2,[".###.","#...#","#...#","#...#",".###."],RD)
    p.g(x-2,y+7,["#...#",".#.#.","..#..",".#.#.","#...#"],BL); p.g(x-11,y-2,["#####","#...#","#...#","#...#","#####"],PK)
    # camera, speakers (a ring of holes), PS, SELECT and START: round
    p.arc(188,18,3,M,lambda a,b:True); p.c(188,18,1,K); p.i.putpixel((188,18),B)
    for x in(10,w-11):
        for dx,dy in((0,0),(0,-4),(0,4),(-3,-2),(3,-2),(-3,2),(3,2)): p.r(x+dx,60+dy,1,1,K)
    for x,r in((25,5),(189,4),(201,4)):
        p.c(x,78,r,K); p.arc(x,78,r,M,lambda a,b:True); p.arc(x,78,r,B,lambda a,b:b<0)
    p.r(24,77,3,2,B)
    p.r(187,78,5,1,B); p.r(199,78,5,1,B)
    return p.shadow()
XB,AR,BY,YG=(24,112,184,255),(232,40,88,255),(228,142,0,255),(64,112,40,255)
XH,AH,BH,YH=(48,160,240,255),(240,128,136,255),(240,216,0,255),(112,192,64,255)
# The Nintendo 3DS family, all at 0.85 pixels a millimetre and black, so that the pictures keep the consoles' sizes. The
# places are measured on photos. No taller than the menu's blue panel (112 lines).
FW,FH=139,108
def pad_stick(p,x,y,well,ring):
    """Circle Pad: a flat grey disc in a dark well"""
    p.c(x,y,well,K); p.c(x,y,well-1,D)
    if ring: p.arc(x,y,well-1,ring,lambda a,b:True)
    p.c(x,y,7,K); p.c(x,y,6,B); p.arc(x,y,6,L,lambda a,b:b<-2); p.arc(x,y,6,M,lambda a,b:b>2)
    for a,b in((4,5),(5,4)): # rounder than the disc's own rule: one more pixel before each straight side
        for sx in(-1,1): p.i.putpixel((x+sx*a,y-b),L); p.i.putpixel((x+sx*a,y+b),M)
def pad_cross(p,x,y,colour=None):
    p.dpad(x,y,8,5,base=colour or D,edge=K,hi=C if colour else M,arrow=colour or D)
    c=K if colour else B
    p.r(x,y-6,1,3,c); p.r(x,y+4,1,3,c); p.r(x-6,y,3,1,c); p.r(x+4,y,3,1,c)
def pad_buttons(p,x,y,kind):
    """X A B Y: coloured (New 3DS), or all of one colour and its light"""
    for i,(ch,dx,dy) in enumerate((('X',0,-7),('A',7,0),('B',0,7),('Y',-7,0))):
        f,h=((XB,XH),(AR,AH),(BY,BH),(YG,YH))[i] if kind=="colours" else kind
        p.c(x+dx,y+dy,4,K); p.c(x+dx,y+dy,3,f); p.arc(x+dx,y+dy,3,h,lambda a,b:b<=-3); p.g(x+dx-1,y+dy-2,FONT3[ch],W)
def small(p,x,y,r=2,name=0):
    p.c(x,y,r,K); p.c(x,y,r-1,D); p.r(x-(r-1)//2,y-r+1,r-(r+1)%2,1,B)
    if name: p.r(x+r+2,y,name,1,M)
def clam(w,base,hinge,screen,panel,lid,stick,cross,buttons,well=9,ring=None,kind=(M,B),cstick=None,smalls=(),row=None,home=None,split=None,
         silver=False,corner=6,bar=None,colour=None,frame=None,power=None,light=None,camera=None,mic=None,leds=()):
    """a folding model: the lower half, where the controls are, and the start of the lid, which fades out upwards (dithered:
    the picture has no half-transparent colours). Places count from the base's top left corner; lid: the upper screen's left,
    right and distance to the hinge. frame: the row where the panel around the screen closes, and its corners' radius. light
    (notifications), camera and a mic at a negative row are on the hinge, from its top"""
    p=P(FW-3,FH); t=FH-base; e=t-hinge
    if bar: # New 2DS XL: lid and base are two rounded slabs, with the hinge between them
        p.rr(0,-40,w,e+5+40,corner,K); p.rr(1,-40,w-2,e+4+40,corner-1,D)
        p.edge((1,-40,w-2,e+4+40),corner-1,M,lambda x,y:True)
    else: p.r(0,0,w,e+1,K); p.r(1,0,w-2,e,D); p.r(1,0,1,e,M); p.r(w-2,0,1,e,M)
    l,r,m=lid
    p.r(l-3,0,r-l+6,e-m+3,K); p.r(l,0,r-l,e-m,D); p.glare(l,0,r-l,e-m,[(18,30),(62,84)],M); p.r(l-3,e-m+3,r-l+6,1,M)
    p.rr(0,t,w,base,corner,K); p.rr(1,t+1,w-2,base-2,corner-1,D)
    if not bar: p.r(0,t,w,corner+2,K); p.r(1,t+1,w-2,corner+2,D); p.r(1,t+1,w-2,1,M)
    p.edge((1,t+1,w-2,base-2),corner-1,M,lambda x,y:(bar or y>corner) and y<base-14)
    x0,x1=bar or (0,w); h1,h2=(L,C) if silver else (M,B)
    p.r(x0,e,x1-x0,hinge+1,K); p.r(x0+1,e+1,x1-x0-2,hinge-1,D); p.r(x0+1,e+2,x1-x0-2,3,h1); p.r(x0+1,e+3,x1-x0-2,1,h2)
    for x in split: p.r(x,e+1,1,hinge-1,K)
    if panel:
        y,q=frame
        for x in panel: p.r(x,t+2,1,y-q-1,M)
        p.edge((panel[0],t+2,panel[1]-panel[0]+1,y-1),q,M,lambda x,y1:y1>=y-2-q)
    x,y,sw,sh=screen; y+=t
    p.rr(x-2,y-2,sw+4,sh+4,2,K); p.r(x,y,sw,sh,D); p.glare(x,y,sw,sh,[(28,37),(58,76)],M)
    pad_stick(p,stick[0],t+stick[1],well,ring); pad_cross(p,cross[0],t+cross[1],colour); pad_buttons(p,buttons[0],t+buttons[1],kind)
    if cstick: x,y=cstick; p.c(x,t+y,3,K); p.c(x,t+y,2,B); p.r(x-1,t+y-2,3,1,L)
    for q in smalls: small(p,q[0],t+q[1],*q[2:])
    if row: # SELECT, HOME, START: one strip under the screen
        x,y,rw=row; y+=t; p.r(x,y,rw,6,K); p.r(x+1,y+1,rw-2,4,D)
        for i in(1,2): p.r(x+rw*i//3,y,1,6,K)
        for i in range(3): c=x+rw*(2*i+1)//6; p.r(c-4,y+2,9,1,M); p.r(c-1,y+2,3,2,B) if i==1 else None
    if power: x,y=power; p.r(x-2,t+y-2,5,5,K); p.r(x-1,t+y-1,3,3,B); p.i.putpixel((x,t+y),D); p.r(x+4,t+y,8,1,M)
    if light: p.i.putpixel((light[0],e+light[1]),W)
    if camera: x,y=camera; p.c(x,e+y,2,K); p.i.putpixel((x,e+y),L)
    if mic: x,y=mic; p.r(x,(e-y if y<0 else t+y),*((1,2) if y<0 else (2,1)),K)
    for x,c in leds: p.r(x,t+base-3,1,2,c)
    if home: x,y=home; p.rr(x-5,t+y-2,11,6,2,K); p.rr(x-4,t+y-1,9,4,1,M); p.r(x,t+y,2,2,B)
    o=p.shadow(); bayer=(0,8,2,10,12,4,14,6,3,11,1,9,15,7,13,5)
    for y in range(27):
        for x in range(o.width):
            if bayer[y%4*4+x%4]+.5>=16*(y-1)/25: o.putpixel((x,y),(0,0,0,0))
    return o,(cross[0],t+cross[1],buttons[0],t+buttons[1])
def old3ds():
    return clam(114,57,9,(30,4,54,41),(26,88),(23,90,3),(13,16),(13,37),(100,18),well=10,ring=L,power=(92,50),row=(27,48,61),frame=(55,2),light=(110,5),mic=(81,55),
                split=(11,103),silver=True,corner=5)
def old3dsxl():
    return clam(133,70,11,(29,4,73,54),(26,106),(20,113,5),(13,17),(13,40),(119,22),well=10,ring=M,smalls=((113,62,3,8),),row=(32,61,69),frame=(67,4),light=(127,3),mic=(102,67),leds=((112,XH),(118,L)),
                split=(11,122),corner=8)
def new3ds():
    return clam(121,61,10,(30,5,60,45),(26,94),(20,101,6),(13,16),(13,37),(107,23),kind="colours",cstick=(99,9),
                smalls=((99,44,2,7),(99,51,2,7)),home=(60,55),split=(8,108),corner=8,frame=(59,4),light=(115,6),mic=(86,59),
                leds=((96,XH),(102,L),(108,BH)))
def new2dsxl():
    return clam(136,70,9,(32,9,73,55),None,(23,107,7),(14,18),(14,42),(122,29),kind=(GR,C),colour=GR,cstick=(115,14),
                smalls=((115,52,2,8),(115,60,2,8),(20,60,3)),split=(31,105),corner=11,bar=(18,119),camera=(68,5),mic=(80,-5),
                leds=((108,XH),(114,L),(120,BH)))
def old2ds():
    """one slab, whole: it is no taller than the panel. The black one with the blue edge: a thin line, cut where the corners
    are the L and R buttons, which ends at the bevel along the bottom"""
    w,h=122,FH; p=P(FW-3,FH)
    def slab(n,f): p.rr(n,n,w-2*n,h-2*n-20,19-n,f); p.rr(n,30,w-2*n,h-30-n,8-n,f)
    slab(0,K); slab(1,XB); slab(2,D)
    for y in range(2,20): # the corners' line without gaps between its steps
        for x in range(2,w-2):
            if p.i.getpixel((x,y))==D and K in(p.i.getpixel((x,y-1)),p.i.getpixel((x-1,y)),p.i.getpixel((x+1,y))): p.i.putpixel((x,y),XB)
    p.r(20,1,2,1,K); p.r(w-22,1,2,1,K); p.r(1,20,1,2,K); p.r(w-2,20,1,2,K)
    for y in range(h-6,h-1): # the bevel
        for x in range(w):
            if p.i.getpixel((x,y)) in(XB,D): p.i.putpixel((x,y),B if y==h-6 else M)
    p.rr(24,10,71,46,2,M); p.rr(25,11,69,44,2,K); p.r(27,13,65,40,D); p.glare(27,13,65,40,[(28,37),(56,72)],M)
    p.rr(34,57,55,41,1,K); p.r(35,58,53,39,D); p.glare(35,58,53,39,[(28,37),(56,72)],M)
    p.c(61,6,2,K); p.i.putpixel((61,6),B)
    for i in range(9): p.i.putpixel((11+i%3*2,14+i//3*2),K)
    p.rr(107,14,5,3,1,K)
    pad_stick(p,13,38,9,M); pad_cross(p,13,60); pad_buttons(p,107,38,(M,B))
    small(p,103,64,2,7); small(p,103,72,2,7); small(p,103,94,3); p.i.putpixel((109,88),B); p.i.putpixel((109,94),XH)
    p.i.putpixel((18,93),K); p.r(17,95,3,1,M) # microphone
    p.r(11,103,3,1,L); p.r(10,104,1,3,L); p.r(14,104,1,3,L); p.r(11,104,3,3,K) # headphones
    p.r(99,103,11,4,K); p.r(100,104,6,2,D); p.r(106,104,3,2,L) # the sleep switch
    p.rr(55,99,13,8,3,K); p.rr(56,100,11,6,2,D); p.r(58,100,7,1,B); p.r(60,102,3,2,L)
    return p.shadow(),(13,60,107,38)
INDEX={K:1,D:176,M:178,B:179,L:180,C:181,W:185,PK:197,RD:196,GR:216,BL:138,XB:214,AR:195,BY:202,YG:217,XH:165,AH:197,BH:190,YH:218}
def runs(im):
    """(count, palette index) pairs, row after row; 0 is transparent"""
    out=[]
    for y in range(im.height):
        for x in range(im.width):
            c=im.getpixel((x,y)); v=INDEX[c] if c[3] else 0
            if out and out[-1][1]==v and out[-1][0]<255: out[-1][0]+=1
            else: out.append([1,v])
    return [b for r in out for b in r]
def table(im,*more):
    """the size and the runs; more pictures of the same size are padArt2, padArt3..."""
    t="#define PAD_ART_W %d\n#define PAD_ART_H %d\n#ifdef PAD_ART_DATA\n"%im.size
    for n,m in enumerate((im,)+more):
        assert m.size==im.size
        b=runs(m); t+="static const unsigned char padArt%s[] = {\n"%(n+1 if n else "")
        for i in range(0,len(b),24): t+="    "+", ".join(map(str,b[i:i+24]))+",\n"
        t+="};\n"
    return t+"#endif\n"
DS=(("3ds",old3ds),("3dsxl",old3dsxl),("2ds",old2ds),("new3ds",new3ds),("new2dsxl",new2dsxl)) # PadArt.cpp's order
if __name__=="__main__":
    v,v2=vita(),vita2(); ds=[f() for n,f in DS]
    if len(sys.argv)>2 and sys.argv[1]=="--png":
        for n,i in [("vita",v),("vita2",v2)]+[(n,i) for (n,f),(i,c) in zip(DS,ds)]: i.save(sys.argv[2]+"/pad-"+n+".png")
    else:
        out=os.path.join(os.path.dirname(os.path.abspath(__file__)),"../../RSDKv5/RSDK/Dev/CTR/PadArt.inc")
        with open(out,"w",newline="\n") as f:
            f.write("// Generated by tools/pad-art/make-pad-art.py: (count, palette index) runs. Do not edit.\n#if PAD_ART_VITA\n"+table(v,v2)+"#else\n"+table(*[i for i,c in ds])
                    +"// the middle of the D-pad and of the face buttons (x, y, x, y) in each picture\n#define PAD_ART_CENTRES { "+", ".join("{ %d, %d, %d, %d }"%c for i,c in ds)+" }\n#endif\n")
