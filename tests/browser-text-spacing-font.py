# Makes the fonts of the text spacing tests in a directory: jp.ttf, tc.ttf (its comma, stop and colon in the middle of the em)
# and none.ttf (no half-width alternates).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
import sys
from fontTools.feaLib.builder import addOpenTypeFeaturesFromString
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
def box(l,b,r,t):
    pen=TTGlyphPen(None); pen.moveTo((l,b)); pen.lineTo((l,t)); pen.lineTo((r,t)); pen.lineTo((r,b)); pen.closePath(); return pen.glyph()
def make(path,kind):
    c=kind=='tc'
    G={'.notdef':(1000,100,0,900,700),'open':(1000,550,0,950,800),'open2':(1000,600,0,950,800),'close':(1000,50,-100,450,700),'comma':(1000,400,300,600,500) if c else (1000,50,-100,300,200),'stop':(1000,400,300,600,500) if c else (1000,50,-100,300,200),
       'dot':(1000,400,300,600,500),'colon':(1000,400,100,600,700),'semi':(1000,400,100,600,700),'kana':(1000,100,0,900,700),'kana2':(1000,150,0,850,700),'dash':(1000,100,300,900,400),'bang':(1000,400,0,600,700),'wide':(1000,0,0,0,0),
       'lq':(500,250,500,450,800),'rq':(500,50,500,250,800),'A':(700,50,0,650,700),'V':(700,50,0,650,700),'space':(300,0,0,0,0),
       'vopen':(1000,200,-100,950,300),'vclose':(1000,50,400,800,850),'vcomma':(1000,400,300,600,500) if c else (1000,700,600,950,850),'vdash':(1000,400,-50,600,750),'vcolon':(1000,100,300,900,400),'vsemi':(1000,100,300,900,400),'pbang':(300,100,0,200,700),'pcomma':(400,50,-100,300,200),'pkana':(800,50,0,750,700)}
    b=FontBuilder(1000,isTTF=True); b.setupGlyphOrder(list(G))
    b.setupCharacterMap({0x300c:'open',0x300e:'open2',0xff08:'open',0x300d:'close',0xff09:'close',0x3001:'comma',0x3002:'stop',0xff0c:'comma',0x30fb:'dot',0xff1a:'colon',0xff1b:'semi',0x3042:'kana',0x3044:'kana2',0x30fc:'dash',0xff01:'bang',0x3000:'wide',0x201c:'lq',0x201d:'rq',0x41:'A',0x56:'V',0x20:'space'})
    b.setupGlyf({n:box(*v[1:]) if v[1:]!=(0,0,0,0) else TTGlyphPen(None).glyph() for n,v in G.items()})
    b.setupHorizontalMetrics({n:(v[0],v[1]) for n,v in G.items()}); b.setupHorizontalHeader(ascent=880,descent=-120)
    b.setupVerticalHeader(ascent=500,descent=-500); b.setupVerticalMetrics({n:(1000,880-v[4]) for n,v in G.items()})
    b.setupNameTable({'familyName':kind,'styleName':'Regular'}); b.setupOS2(sTypoAscender=880,sTypoDescender=-120,usWinAscent=880,usWinDescent=120); b.setupPost()
    m='<-250 0 -500 0>'; vm='<0 250 0 -500>'
    halt='pos open <-500 0 -500 0>; pos open2 <-500 0 -500 0>; pos close <0 0 -500 0>; pos comma %s; pos stop %s; pos dot %s; pos colon %s; pos semi %s;'%((m,m,m,m,m) if c else ('<0 0 -500 0>','<0 0 -500 0>',m,m,m))
    vhal='pos vopen <0 500 0 -500>; pos vclose <0 0 0 -500>; pos vcomma %s; pos dot %s; pos vcolon %s; pos vsemi <0 250 0 -500>;'%((vm,)*3 if c else ('<0 0 0 -500>',vm,vm))
    fea='languagesystem DFLT dflt; languagesystem latn dflt; languagesystem kana dflt; languagesystem hani dflt;'
    fea+='feature vert { sub open by vopen; sub open2 by vopen; sub close by vclose; sub comma by vcomma; sub stop by vcomma; sub dash by vdash; sub colon by vcolon; sub semi by vsemi; } vert;'
    fea+='feature pwid { sub bang by pbang; sub comma by pcomma; sub kana by pkana; } pwid;'
    fea+='feature palt { pos open <-400 0 -400 0>; pos close <0 0 -400 0>; pos comma <0 0 -600 0>; pos kana <-50 0 -100 0>; } palt;'
    fea+='feature vpal { pos vopen <0 400 0 -400>; pos vclose <0 0 0 -400>; pos vcomma <0 0 0 -600>; pos kana <0 50 0 -100>; pos vdash <0 30 0 -80>; } vpal;'
    fea+='feature kern { pos A V -100; } kern;'
    if kind!='none': fea+='feature halt { %s } halt; feature vhal { %s } vhal;'%(halt,vhal)
    addOpenTypeFeaturesFromString(b.font,fea); b.save(path)
for k in ('jp','tc','none'): make(sys.argv[1]+'/'+k+'.ttf',k)
