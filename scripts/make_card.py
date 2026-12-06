#!/usr/bin/env python3
# X に貼る紹介画像（1600x900 PNG）を作る。
#   python3 scripts/make_card.py [出力先.png]
# 800x450pt の PDF を作って 2倍（144dpi）でラスタライズする。
# フォントは docs/fonts/ の Noto（SIL OFL 1.1）。scripts/fetch_fonts.sh で取得する。
import os, sys, io
from reportlab.pdfgen import canvas as rl_canvas
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.pdfbase.pdfmetrics import registerFontFamily
from reportlab.lib import colors
from reportlab.lib.styles import ParagraphStyle
from reportlab.platypus import Paragraph
import pymupdf

HERE = os.path.dirname(os.path.abspath(__file__))
FONTDIR = os.path.join(HERE, '..', 'docs', 'fonts')
pdfmetrics.registerFont(TTFont('JP',  os.path.join(FONTDIR, 'NotoSansJP-Regular.ttf')))
pdfmetrics.registerFont(TTFont('JPB', os.path.join(FONTDIR, 'NotoSansJP-Bold.ttf')))
registerFontFamily('JP', normal='JP', bold='JPB', italic='JP', boldItalic='JPB')

W, H = 800.0, 450.0
M    = 34.0                      # 余白
GAP  = 22.0
COLW = (W - M * 2 - GAP) / 2

BG      = colors.HexColor('#101725')
PANEL   = colors.HexColor('#182133')
FG      = colors.HexColor('#e8edf5')
DIM     = colors.HexColor('#93a3bd')
GREEN   = colors.HexColor('#4ec97a')
AMBER   = colors.HexColor('#f2b23c')
BLUE    = colors.HexColor('#5aa9f0')

def st(size, font='JP', color=FG, lead=None):
    return ParagraphStyle('s', fontName=font, fontSize=size,
                          leading=lead or size * 1.45, textColor=color)

# 項目はすべて実機で確認できた事実のみ。誇張・見込みは書かない。
WORKS = [
    'アナログRGB出力　640×480 / 60Hz、32768色',
    '画面モード4種（32768色・256色・16色・背景のみ）',
    '320×240の重ね合わせ面（2面、スクロール・反転つき）',
    'オブジェクト128個（1ラインあたり32個まで）',
    'テキスト表示　80×30字（58,424文字のフォント内蔵）',
    'PT8211のウェーブテーブル音源（実装は2音、最大8音の設計）',
    'USBキーボード（NKRO）とマウス',
    'ゲームパッド（Switch Pro / DualShock 3 / 汎用HID）',
    'USBハブ3段・機器7台の同時接続',
    'USBメモリ / フロッピー / DVDドライブ の読み出し',
    'FAT12・FAT16・FAT32・ISO9660（長いファイル名も）',
    'オーディオCDを読んで44.1kHzで再生',
]
STUCK = [
    ('SRAMの残りが3.1KB',
     '次に何か足すには、まず何かを削るところから'),
    ('USBの読み出しが64KB/s止まり',
     'CDの等速に2.8倍足りない。先に貯めてから鳴らしている'),
    ('32768色の画面とオブジェクトの同時使用',
     '表示だけでメモリ帯域の大半を使うため両立しない'),
    ('32768色の画面で描画コアの片方が止まる',
     '他の画面モードでは起きない。調査中'),
    ('パッドの振動を入れると入力が止まる',
     '電源まわりを疑っている。未確認'),
    ('ファイルの書き込みは未実装',
     '読むところまで'),
    ('起動時にUSBの認識が一発で通らないことがある',
     '自力で作り直して復帰する。起動が数秒遅れる'),
    ('クロックを378MHzに上げると起動しない',
     'いまは302.4MHzで動かしている'),
]

def draw(path_pdf):
    c = rl_canvas.Canvas(path_pdf, pagesize=(W, H))
    c.setFillColor(BG); c.rect(0, 0, W, H, stroke=0, fill=1)
    # 上端の色帯（RGB出力のつもり）
    for i, col in enumerate(['#e03c3c', '#3ce06a', '#3c7ce0']):
        c.setFillColor(colors.HexColor(col))
        c.rect(W / 3 * i, H - 4, W / 3, 4, stroke=0, fill=1)

    # ---- 見出し ----
    yt = H - M - 26
    c.setFillColor(FG); c.setFont('JPB', 33)
    c.drawString(M, yt, 'sgnano')
    tw = c.stringWidth('sgnano', 'JPB', 33)
    c.setFillColor(BLUE); c.setFont('JP', 13)
    c.drawString(M + tw + 16, yt + 6, 'RP2350B 1個で作るビデオコンソール')
    c.setFillColor(DIM); c.setFont('JP', 10)
    c.drawString(M + tw + 16, yt - 9, '映像・音・USB入力・ストレージを1つのマイコンで動かす（D/A変換だけ外付け）')
    c.setFillColor(DIM); c.setFont('JP', 9.5)
    c.drawRightString(W - M, yt + 6, '2026-09-26 時点')

    cols = [('動いている（実機で確認済み）', GREEN, WORKS),
            ('詰まっている', AMBER, STUCK)]
    PAD_T, PAD_B = 32.0, 12.0

    # ---- 測る（描かずに高さだけ求める）----
    def layout(items):
        out, hh = [], 0.0
        for it in items:
            if isinstance(it, tuple):
                head, sub = it
                a = Paragraph(head, st(10.6, 'JPB'));  _, h1 = a.wrapOn(c, COLW - 16, 300)
                b = Paragraph(sub, st(9.2, 'JP', DIM, lead=12)); _, h2 = b.wrapOn(c, COLW - 16, 300)
                out.append((a, h1, b, h2)); hh += h1 + h2 + 8
            else:
                a = Paragraph(it, st(10.6)); _, h1 = a.wrapOn(c, COLW - 16, 300)
                out.append((a, h1, None, 0)); hh += h1 + 6
        return out, hh

    laid = [layout(items) for _, _, items in cols]
    panel_h = max(hh for _, hh in laid) + PAD_T + PAD_B
    ptop = yt - 30
    pbot = ptop - panel_h
    if pbot < M + 16:                       # はみ出したら下端に合わせる
        pbot = M + 16; panel_h = ptop - pbot

    # ---- 描く ----
    for ci, (title, accent, _) in enumerate(cols):
        x = M + ci * (COLW + GAP)
        c.setFillColor(PANEL)
        c.roundRect(x - 12, pbot, COLW + 24, panel_h, 8, stroke=0, fill=1)
        c.setFillColor(accent)
        c.rect(x - 12, pbot, 3.5, panel_h, stroke=0, fill=1)
        c.setFillColor(accent); c.setFont('JPB', 12.5)
        c.drawString(x + 2, ptop - 21, title)

        yy = ptop - PAD_T - 4
        for a, h1, b, h2 in laid[ci][0]:
            a.drawOn(c, x + 16, yy - h1)
            c.setFillColor(accent); c.circle(x + 7, yy - 6.0, 2.3, stroke=0, fill=1)
            if b is None:
                yy -= h1 + 6
            else:
                b.drawOn(c, x + 16, yy - h1 - h2)
                yy -= h1 + h2 + 8

    c.setFillColor(DIM); c.setFont('JP', 8.6)
    c.drawString(M, M - 14, 'pico-sdk 2.2.0 / C + PIO / clk_sys 302.4MHz')
    c.showPage(); c.save()


if __name__ == '__main__':
    out = sys.argv[1] if len(sys.argv) > 1 else 'docs/sgnano_card.png'
    tmp = out + '.pdf'
    draw(tmp)
    d = pymupdf.open(tmp)
    d[0].get_pixmap(dpi=144).save(out)      # 800x450pt x 2 = 1600x900 px
    d.close(); os.remove(tmp)
    print('wrote', out, os.path.getsize(out) // 1024, 'KB')
