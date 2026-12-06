#!/usr/bin/env python3
# X に貼る「できること・できないこと」の画像（1600x900 PNG、3 枚）を作る（2026-10-11）。
#   python3 scripts/make_cards.py [出力先のフォルダ]   -> sgnano_card_1.png .. sgnano_card_3.png
# 800x450pt の PDF を 2 倍（144dpi）でラスタライズする。見た目は make_card.py（2026-09-26 の 1 枚）に合わせる。
# 【決まり】項目は実機で確かめた事実か、実測の値だけ。見込み・予定・推測は書かない（出どころは CLAUDE.md と docs/notes/）。
import os, sys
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
M    = 30.0
GAP  = 22.0
COLW = (W - M * 2 - GAP) / 2
DATE = '2026-10-11 時点'

BG    = colors.HexColor('#101725')
PANEL = colors.HexColor('#182133')
FG    = colors.HexColor('#e8edf5')
DIM   = colors.HexColor('#93a3bd')
GREEN = colors.HexColor('#4ec97a')
AMBER = colors.HexColor('#f2b23c')
BLUE  = colors.HexColor('#5aa9f0')

def st(size, font='JP', color=FG, lead=None):
    return ParagraphStyle('s', fontName=font, fontSize=size, leading=lead or size * 1.38, textColor=color)

# (見出し, [できる], [できない・制限])。項目は文字列か (本文, 補足)
CARDS = [
    ('映像・音', [
        ('アナログRGB出力 640×480・32768色', 'R-2R ラダーの D/A（各色5bit）。RP2350B の PIO と DMA で出力'),
        ('31kHz / 24kHz / 15kHz のタイミング12種', 'すべて実機のモニタで表示を確認'),
        ('画面モード7種', 'RGB555・256色・16色のフレームバッファ、テキスト、320×240の面'),
        ('フレームバッファ 600KB × 4ページ', 'PSRAM 8MB に置く。表示ページと書き込みページを別に選べる'),
        ('320×240の面2枚 + オブジェクト128個', '1ラインに32個まで乱れずに表示'),
        ('テキスト 80×30字・PC-98の16色', '反転・点滅・下線・取り消し線・太字・回転・倍角'),
        ('2コアで交互に描画、取りこぼし0', 'underrun=0 / fifo_stall=0 で連続表示'),
        ('マウスカーソル、モニタの EDID 読み出し', ''),
        ('PT8211 のウェーブテーブル音源', '基板に6個（1チップ=1音）。6個とも発音を確認'),
        ('オーディオCDを読んで 44.1kHz で再生', 'USB の DVD ドライブから。4分間の連続再生で途切れ0'),
        ('ステレオ入力を 96kHz で取り込んで鳴らす', '内蔵の ADC（GP40/41）'),
    ], [
        ('音源は既定のビルドで4音', 'モニタの DDC 用に PIO を1つ使うため（基板の配線を直せば6音）'),
        ('15kHz ではテキスト入りの画面を出せない', '320幅・256幅の面だけ'),
        ('RGB555 の画面には 320×240 の面を重ねられない', '256色・16色の画面なら重なる'),
        ('31kHz で画面モード5↔6を切り替えると', 'モニタが数秒消える（表示を作り直すため）'),
        ('ADC 入力は波形の下半分が切れる', '入力にバイアスが無い（回路で直す）'),
        ('読んだ EDID で解像度を選ぶのはまだ', '表示するだけ'),
        ('起動直後に表示の作り直しが1〜2回起きることがある', 'USB 機器の認識と重なったとき。自動で戻る'),
    ]),
    ('USB・ストレージ・ネットワーク', [
        ('USB キーボード（NKRO）・マウス', ''),
        ('ゲームパッド', 'Switch Pro / DualShock 3 / F310'),
        ('USB ハブ3段', '設定の上限はハブ4台・機器8台'),
        ('USB メモリ・HDD・USB-FDD・LS-120・DVD', ''),
        ('FAT12/16/32・exFAT・NTFS を読み書き', '作る・置き換える・消す・名前の変更・フォルダの作成'),
        ('ISO9660（データCD）を読む', 'MBR / GPT の区画も（区画ごとにドライブ文字）'),
        ('読み 約880KB/s、書き 約500KB/s', 'FAT のファイル。コピーは約340KB/s'),
        ('ドライブの素性（型番・シリアル・4Kセクタか）', 'USB-SATA の HDD は ATA の IDENTIFY も'),
        ('USB の LAN アダプタ（RTL8153）', 'lwIP で DHCP・ping・TCP'),
        ('NTP で時刻合わせ', ''),
    ], [
        ('ext4 は読めない', '区画は見えるが「未対応」と出す'),
        ('2TB を超える位置は扱えない', 'READ(10)/WRITE(10) だけ'),
        ('NTFS は Windows がきれいに終わったときだけ書く', '高速スタートアップのあとは書かない（意図した動き）'),
        ('NTFS の圧縮・属性リスト・MFT の拡張は未対応', ''),
        ('名前の変更は同じフォルダの中だけ', '別のフォルダへは写して消す'),
        ('LS-120 はハブの先では安定しない', '本体に直結すれば読み書きできる'),
        ('LAN の受信は約26KB/s', 'TCP の上はエコーと NTP だけ'),
        ('無線 LAN は無い', ''),
        ('機器の多いつなぎ方で USB ホストの作り直しが起きる', 'HDD や機器が多いとき。自動で戻る'),
    ]),
    ('ファイラー・Ruby・土台', [
        ('PC-98 の FD 風のファイラー', '2列の一覧・コピー・削除・新規作成・媒体の取り出し'),
        ('PNG 画像・テキスト・バイナリの表示', 'テキストは UTF-8 / Shift_JIS を自動判別'),
        ('テキストエディタ（1MB まで）', 'ローマ字 → ひらがな・カタカナの入力'),
        ('音楽CDのトラック一覧と再生、時計、EDID・USB の表示', ''),
        ('Ruby（mruby/c 4.0）を本体だけで実行', 'ソース .rb をその場でコンパイル。.mrb も書き出せる'),
        ('Ruby からファイル・フォルダの読み書き', 'File / Dir / IO（FAT・exFAT・NTFS）'),
        ('Ruby から画面に点・線・矩形', '640×480 の RGB555。描いている間も表示は乱れない'),
        ('CPU 302.4MHz・2コア、PSRAM 8MB、フラッシュ 16MB', 'RP2350B（WeAct Studio Core Board）'),
        ('ホスト試験22本、SRAM の配置をビルドのたびに検査', 'C + PIO、pico-sdk 2.2.0'),
    ], [
        ('漢字への変換は無い', 'かなまで'),
        ('Ruby からキー入力・音・320×240 の面は使えない', '画面モードは 0〜2 だけ'),
        ('Ruby の整数は32ビット、ensure は使えない', '処理系（mruby/c）の制限'),
        ('画面を表示中の Ruby は2〜3.5倍遅い', '表示の乱れを防ぐため。640×480 のマンデルブロで102秒'),
        ('SRAM の空きは約4.8KB', 'テスト用アプリの実行時'),
        ('クロックを378MHzにすると起動しない', 'この個体。302.4MHz で動かしている'),
        ('まれにファームが起動しない', 'リセット直後に数十回に1回。書き込み直しで戻る。原因は調査中'),
    ]),
]


def draw(c, idx, title, works, limits):
    c.setFillColor(BG); c.rect(0, 0, W, H, stroke=0, fill=1)
    for i, col in enumerate(['#e03c3c', '#3ce06a', '#3c7ce0']):
        c.setFillColor(colors.HexColor(col))
        c.rect(W / 3 * i, H - 4, W / 3, 4, stroke=0, fill=1)
    yt = H - M - 22
    c.setFillColor(FG); c.setFont('JPB', 28)
    c.drawString(M, yt, 'sgnano')
    tw = c.stringWidth('sgnano', 'JPB', 28)
    c.setFillColor(BLUE); c.setFont('JPB', 15)
    c.drawString(M + tw + 14, yt + 4, title)
    c.setFillColor(DIM); c.setFont('JP', 9)
    c.drawString(M + tw + 14, yt - 10, 'RP2350B 1個で作るビデオコンソール ― できること・できないこと（実機で確かめた事実だけ）')
    c.setFillColor(DIM); c.setFont('JP', 9.5)
    c.drawRightString(W - M, yt + 4, '%s（%d/%d）' % (DATE, idx, len(CARDS)))

    cols = [('できる（実機で確認）', GREEN, works), ('できない・制限（確認済み）', AMBER, limits)]
    PAD_T, PAD_B = 28.0, 8.0

    def layout(items, size):
        out, hh = [], 0.0
        for it in items:
            head, sub = it if isinstance(it, tuple) else (it, '')
            a = Paragraph(head, st(size, 'JPB')); _, h1 = a.wrapOn(c, COLW - 14, 300)
            b, h2 = None, 0.0
            if sub:
                b = Paragraph(sub, st(size - 1.6, 'JP', DIM, lead=(size - 1.6) * 1.3)); _, h2 = b.wrapOn(c, COLW - 14, 300)
            out.append((a, h1, b, h2)); hh += h1 + h2 + 5
        return out, hh

    ptop = yt - 24
    avail = ptop - (M + 4) - PAD_T - PAD_B
    size = 10.4
    while True:                                             # 入るまで字を小さくする
        laid = [layout(items, size) for _, _, items in cols]
        if max(hh for _, hh in laid) <= avail or size < 8.0: break
        size -= 0.2
    panel_h = max(hh for _, hh in laid) + PAD_T + PAD_B
    pbot = ptop - panel_h

    for ci, (ctitle, accent, _) in enumerate(cols):
        x = M + ci * (COLW + GAP)
        c.setFillColor(PANEL); c.roundRect(x - 10, pbot, COLW + 20, panel_h, 8, stroke=0, fill=1)
        c.setFillColor(accent); c.rect(x - 10, pbot, 3.5, panel_h, stroke=0, fill=1)
        c.setFont('JPB', 12); c.drawString(x + 2, ptop - 19, ctitle)
        yy = ptop - PAD_T - 2
        for a, h1, b, h2 in laid[ci][0]:
            a.drawOn(c, x + 14, yy - h1)
            c.setFillColor(accent); c.circle(x + 6, yy - size * 0.55, 2.1, stroke=0, fill=1)
            if b is not None: b.drawOn(c, x + 14, yy - h1 - h2)
            yy -= h1 + h2 + 5
    c.setFillColor(DIM); c.setFont('JP', 8)
    c.drawString(M, 12, 'pico-sdk 2.2.0 / C + PIO / mruby/c 4.0.0 / clk_sys 302.4MHz')


if __name__ == '__main__':
    outdir = sys.argv[1] if len(sys.argv) > 1 else 'docs'
    for i, (title, works, limits) in enumerate(CARDS, 1):
        out = os.path.join(outdir, 'sgnano_card_%d.png' % i)
        tmp = out + '.pdf'
        c = rl_canvas.Canvas(tmp, pagesize=(W, H))
        draw(c, i, title, works, limits)
        c.showPage(); c.save()
        d = pymupdf.open(tmp)
        d[0].get_pixmap(dpi=144).save(out)
        d.close(); os.remove(tmp)
        print('wrote', out, os.path.getsize(out) // 1024, 'KB')
