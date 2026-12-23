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
def ds3():
    """New Nintendo 3DS, black, from the front. No taller than the menu's blue panel (112 lines)"""
    w=114; p=P(w,108)
    # lid
    p.rr(0,0,w,52,4,K); p.rr(1,1,w-2,50,3,D)
    p.edge((1,1,w-2,50),3,B,lambda x,y:y==0); p.edge((1,1,w-2,50),3,M,lambda x,y:2<y<44)
    p.rr(20,6,74,42,2,K); p.r(22,8,70,38,D); p.glare(22,8,70,38,[(28,37),(56,72)],M)
    p.r(20,48,74,1,M)
    p.c(56,3,1,K); p.i.putpixel((56,3),B); p.i.putpixel((60,3),K)
    for x in(10,w-11):
        for dx,dy in((0,-4),(0,-2),(-4,0),(-2,0),(0,0),(2,0),(4,0),(0,2),(0,4)): p.i.putpixel((x+dx,19+dy),K)
    p.r(0,30,1,8,M); p.r(w-1,30,1,8,M)
    # hinge: one bar across, split at both ends
    p.r(1,50,w-2,7,K); p.r(2,51,w-4,5,D); p.r(2,51,w-4,1,M); p.r(10,51,1,5,K); p.r(w-11,51,1,5,K); p.r(w-9,53,2,1,B)
    # base
    p.rr(0,56,w,52,5,K); p.r(0,56,w,6,K); p.rr(1,57,w-2,50,4,D); p.r(1,57,w-2,5,D)
    p.edge((1,57,w-2,50),4,M,lambda x,y:5<y<41 and x in(0,111)); p.r(1,57,w-2,1,B)
    p.rr(26,59,61,41,2,K); p.r(28,61,57,37,D); p.glare(28,61,57,37,[(24,31),(50,63)],M)
    # Circle Pad: a flat grey disc in a dark well
    x,y=14,67
    p.c(x,y,9,K); p.c(x,y,8,D); p.c(x,y,7,K); p.c(x,y,6,B); p.arc(x,y,6,L,lambda a,b:b<-2); p.arc(x,y,6,M,lambda a,b:b>2)
    for a,b in((4,5),(5,4)): # rounder than the disc's own rule: one more pixel before each straight side
        for sx in(-1,1):
            p.i.putpixel((x+sx*a,y-b),L); p.i.putpixel((x+sx*a,y+b),M)
    y=88
    p.dpad(x,y,9,5,base=D,edge=K,hi=M,arrow=D)
    p.r(x,y-7,1,3,B); p.r(x,y+5,1,3,B); p.r(x-7,y,3,1,B); p.r(x+5,y,3,1,B)
    # C-stick, face buttons, START / SELECT, HOME
    p.c(92,63,3,K); p.c(92,63,2,B); p.r(91,61,3,1,L)
    x,y=100,77
    for ch,dx,dy,f,h in(('X',0,-7,XB,XH),('A',7,0,AR,AH),('B',0,7,BY,BH),('Y',-7,0,YG,YH)):
        p.c(x+dx,y+dy,4,K); p.c(x+dx,y+dy,3,f); p.arc(x+dx,y+dy,3,h,lambda a,b:b<=-3)
        p.g(x+dx-1,y+dy-2,FONT3[ch],W)
    for yy in(94,100): p.c(93,yy,2,K); p.c(93,yy,1,D); p.i.putpixel((93,yy-1),B); p.r(97,yy,7,1,M)
    p.rr(52,101,10,5,1,K); p.r(53,102,8,3,M); p.r(55,103,4,1,B)
    return p.shadow()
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
if __name__=="__main__":
    v,v2,d=vita(),vita2(),ds3()
    if len(sys.argv)>2 and sys.argv[1]=="--png":
        for n,i in(("vita",v),("vita2",v2),("3ds",d)): i.save(sys.argv[2]+"/pad-"+n+".png")
    else:
        out=os.path.join(os.path.dirname(os.path.abspath(__file__)),"../../RSDKv5/RSDK/Dev/CTR/PadArt.inc")
        with open(out,"w",newline="\n") as f:
            f.write("// Generated by tools/pad-art/make-pad-art.py: (count, palette index) runs. Do not edit.\n#if PAD_ART_VITA\n"+table(v,v2)+"#else\n"+table(d)+"#endif\n")
