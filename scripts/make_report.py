#!/usr/bin/env python3
# sgnano 進捗レポート（PDF）を作る。
#   python3 scripts/make_report.py [出力先.pdf]
# 日本語フォントは WSL 経由で Windows の Meiryo / MS Gothic を使う。
import sys, os
from reportlab.lib.pagesizes import A4
from reportlab.lib.units import mm
from reportlab.lib import colors
from reportlab.lib.styles import ParagraphStyle
from reportlab.lib.enums import TA_LEFT
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.platypus import (BaseDocTemplate, PageTemplate, Frame, Paragraph,
                                Spacer, Table, TableStyle, KeepTogether, PageBreak)

# フォントは Noto（SIL Open Font License 1.1）。再配布できるよう docs/fonts/ に同梱する。
# 元は Google Fonts の可変フォントで、scripts/fetch_fonts.sh が静的インスタンスに変換する。
from reportlab.pdfbase.pdfmetrics import registerFontFamily
FONTDIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'docs', 'fonts')
pdfmetrics.registerFont(TTFont('JP',  os.path.join(FONTDIR, 'NotoSansJP-Regular.ttf')))
pdfmetrics.registerFont(TTFont('JPB', os.path.join(FONTDIR, 'NotoSansJP-Bold.ttf')))
pdfmetrics.registerFont(TTFont('JPM', os.path.join(FONTDIR, 'NotoSansMono-Regular.ttf')))
registerFontFamily('JP', normal='JP', bold='JPB', italic='JP', boldItalic='JPB')

ACCENT  = colors.HexColor('#1f4e79')
ACCENT2 = colors.HexColor('#2e75b6')
LIGHT   = colors.HexColor('#dce6f1')
LIGHT2  = colors.HexColor('#f2f6fb')
WARN    = colors.HexColor('#c00000')
OKC     = colors.HexColor('#2e7d32')

def S(name, **kw):
    base = dict(fontName='JP', fontSize=9, leading=13.5, alignment=TA_LEFT, bulletFontName='JP',
                textColor=colors.HexColor('#202020'))
    base.update(kw)
    return ParagraphStyle(name, **base)

st_title  = S('t',  fontName='JPB', fontSize=22, leading=30, textColor=ACCENT)
st_sub    = S('s',  fontSize=11, leading=17, textColor=colors.HexColor('#555555'))
st_h1     = S('h1', fontName='JPB', fontSize=14.5, leading=20, textColor=colors.white,
              backColor=ACCENT, borderPadding=(5, 6, 5, 6), spaceBefore=13, spaceAfter=7)
st_h2     = S('h2', fontName='JPB', fontSize=11.5, leading=16, textColor=ACCENT,
              spaceBefore=9, spaceAfter=4)
st_h3     = S('h3', fontName='JPB', fontSize=10, leading=14.5, textColor=colors.HexColor('#333333'),
              spaceBefore=6, spaceAfter=3)
st_body   = S('b',  spaceAfter=4)
st_bullet = S('li', leftIndent=11, bulletIndent=2, spaceAfter=2.5)
st_cell   = S('c',  fontSize=8, leading=11.5)
st_cellb  = S('cb', fontName='JPB', fontSize=8, leading=11.5)
st_cellh  = S('ch', fontName='JPB', fontSize=8, leading=11.5, textColor=colors.white)
st_mono   = S('m',  fontName='JPM', fontSize=7.6, leading=10.8,
              backColor=colors.HexColor('#f5f5f5'), borderPadding=(4, 5, 4, 5),
              borderColor=colors.HexColor('#dddddd'), borderWidth=0.5, spaceAfter=5)
st_note   = S('n',  fontSize=8.3, leading=12.5, textColor=colors.HexColor('#444444'),
              leftIndent=7, borderColor=ACCENT2, borderWidth=0, spaceAfter=4)

story = []
def H1(t): story.append(Paragraph(t, st_h1))
def H2(t): story.append(Paragraph(t, st_h2))
def H3(t): story.append(Paragraph(t, st_h3))
def P(t, style=None): story.append(Paragraph(t, style or st_body))
def LI(t): story.append(Paragraph(t, st_bullet, bulletText='•'))
def SP(h=4): story.append(Spacer(1, h))
def MONO(t):  # 【注意】Noto Sans Mono に日本語グリフは無い。MONO には ASCII だけを渡すこと
    story.append(Paragraph(t.replace('\n', '<br/>'), st_mono))

def TBL(header, rows, widths, align=None, zebra=True):
    data = [[Paragraph(h, st_cellh) for h in header]]
    for r in rows:
        data.append([Paragraph(str(c), st_cell) for c in r])
    t = Table(data, colWidths=[w * mm for w in widths], repeatRows=1, hAlign='LEFT')
    cmds = [('BACKGROUND', (0, 0), (-1, 0), ACCENT2),
            ('VALIGN', (0, 0), (-1, -1), 'TOP'),
            ('GRID', (0, 0), (-1, -1), 0.4, colors.HexColor('#bbbbbb')),
            ('LEFTPADDING', (0, 0), (-1, -1), 4),
            ('RIGHTPADDING', (0, 0), (-1, -1), 4),
            ('TOPPADDING', (0, 0), (-1, -1), 3),
            ('BOTTOMPADDING', (0, 0), (-1, -1), 3)]
    if zebra:
        for i in range(1, len(data)):
            if i % 2 == 0:
                cmds.append(('BACKGROUND', (0, i), (-1, i), LIGHT2))
    if align:
        for col, a in align.items():
            cmds.append(('ALIGN', (col, 1), (col, -1), a))
    t.setStyle(TableStyle(cmds))
    story.append(t)
    SP(6)

def BOX(title, text, color=ACCENT2):
    inner = [[Paragraph('<b>%s</b>' % title, S('bt', fontName='JPB', fontSize=9, leading=13,
                                               textColor=color))],
             [Paragraph(text, S('bx', fontSize=8.6, leading=12.8))]]
    t = Table(inner, colWidths=[176 * mm], hAlign='LEFT')
    t.setStyle(TableStyle([
        ('BACKGROUND', (0, 0), (-1, -1), colors.HexColor('#fbfcfe')),
        ('BOX', (0, 0), (-1, -1), 0.6, color),
        ('LINEBEFORE', (0, 0), (0, -1), 2.5, color),
        ('LEFTPADDING', (0, 0), (-1, -1), 7),
        ('RIGHTPADDING', (0, 0), (-1, -1), 6),
        ('TOPPADDING', (0, 0), (-1, -1), 4),
        ('BOTTOMPADDING', (0, 0), (-1, -1), 4),
    ]))
    story.append(t)
    SP(6)

# ============================== 表紙 ==============================
SP(14)
P('sgnano 進捗レポート', st_title)
P('RP2350B 単体で映像・音源・USB 入力・ストレージを賄うビデオコンソール', st_sub)
P('2026年9月26日時点 / 第6段階（USB ホスト）まで完了', st_sub)
SP(8)

TBL(['項目', '内容'], [
    ['対象', 'WeAct Studio RP2350B Core Board（RP2350 rev2、Cortex-M33 x2、SRAM 520KB、フラッシュ 16MB、PSRAM 8MB）'],
    ['開発環境', 'pico-sdk 2.2.0（rp2350-arm-s）、C + PIO、CMake + Ninja、TinyUSB ホスト'],
    ['動作クロック', 'clk_sys 302.4MHz（コア電圧 1.30V、VCO 1512MHz ÷5）'],
    ['規模', 'ソース 19,967 行（映像 11,724 / USB入力 6,011 / 音源 1,035 / PSRAM 204）、コミット 143、タグ 25'],
    ['検証環境', '書き込み・ログ取得・キー操作をすべて開発機から直接実行（OpenOCD + デバッグプローブ、UART 921600）'],
], [26, 150])

BOX('このレポートの目的',
    'これまでに実装し<b>実機で確認できた機能</b>、<b>原理的にできないこと</b>、'
    'そして<b>資源の使用状況</b>を1か所にまとめ、今後どこを伸ばすかを判断できるようにする。'
    '数値はすべて実機での実測値で、推定値には明示する。'
    '<br/><br/><b>最重要の所見: SRAM の残りが 3.1 KB しかない。</b>'
    'これ以降の機能追加は、ほぼ必ず何かを削るか PSRAM へ移す判断とセットになる。', WARN)

# ============================== 1. 全体像 ==============================
H1('1. システムの全体像')

P('映像・音源は PIO + DMA で自走させ、CPU は割り込みで最小限の処理だけを行う。'
  'core0 がアプリ・USB・割り込みを、core1 が描画の半分を担当する。')

TBL(['サブシステム', '実現方式', '担当資源', '状態'], [
    ['アナログ RGB 出力', '640x480@60Hz、R-2Rラダー DAC 15bit（RGB各5bit）。PIO で自走、DMA のアドレス表でライン切替',
     'PIO0 SM0/SM1、DMA 2ch、GP1–GP17', '完成'],
    ['フレームバッファ', 'PSRAM 上に 4形式（RGB555 / CLUT8 / CLUT4 / NONE）。ラインバッファ32本のリングへ先読みコピー',
     'PSRAM、DMA 2ch', '完成'],
    ['2コア描画', '表示ライン2本を「ペア」とし、core0 が偶数ペア・core1 が奇数ペアを生成',
     'core0 + core1', '完成'],
    ['ローレゾ面', '320x240 を縦横2倍表示。BG 2面（64x64タイル、反転つき）+ オブジェクト128個',
     'SRAM 182KB', '完成'],
    ['テキスト面', '80x30 文字（8x16セル）。EmbFont16 ROM（57,404文字）、PC-98 16色',
     'フラッシュ末尾4MB、SRAM 47KB', '完成'],
    ['PT8211 音源', '1チップ=1ボイス（最大8）。32サンプルのウェーブテーブル + 44.1kHz ストリーミング',
     'PIO1/PIO2、DMA 1ch/ボイス、GP18–GP41', '完成'],
    ['USB ホスト', 'キーボード / マウス / ゲームパッド / マスストレージ / 光学ドライブ / フロッピー',
     'ネイティブ USB、ホスト EP 15本', '完成'],
    ['ファイルシステム', 'FAT12 / FAT16 / FAT32（読み出し、長いファイル名対応）、ISO9660、CD-DA',
     '―', '読み出しのみ'],
], [26, 78, 44, 16])

# ============================== 2. できること ==============================
H1('2. できること（すべて実機で確認済み）')

H2('2.1 映像')
TBL(['機能', '内容', '確認日'], [
    ['アナログ RGB 640x480@60Hz', '水平 31.461kHz / 垂直 59.92Hz。ドットクロック 25.2MHz（clk_sys の整数12分周）。'
     'HTOTAL=801 として標準タイミングに寄せてある', '2026-09-21'],
    ['フレームバッファ 4形式', 'RGB555（32768色）/ CLUT8（256色）/ CLUT4（16色）/ NONE（背景色のみ）。'
     '実行中に <font face="JPM">v</font> キーで切替可能', '2026-09-23'],
    ['2コア描画パイプライン', 'ペア単位で両コアが並行生成。1ペア（表示4ライン）の予算 127µs に対し'
     '最も重い RGB555 で 57µs', '2026-09-24'],
    ['ローレゾ BG 2面', '320x240、64x64タイル（512x512画素、端で折り返し）、タイルごとに横反転・縦反転・'
     'パレット64本から選択', '2026-09-24'],
    ['オブジェクト（スプライト）', 'OAM 128個。幅8/16/32/64、高さ1..256、優先度3段、反転、パレット指定。'
     '合成順は OBJ(2)→BG0→OBJ(1)→BG1→OBJ(0)', '2026-09-24'],
    ['テキスト面', '80x30、半角/全角/半角カナ、全角の左右分割、PC-98 16色、文字色・背景色の個別透過。'
     'グラフィックとの重畳', '2026-09-23'],
    ['実機自己検証', '最適化実装と素朴実装を実機で全240ライン突き合わせ。<b>76,800画素すべて一致</b>（27ms）',
     '2026-09-24'],
], [30, 118, 18])

H2('2.2 音源（PT8211）')
TBL(['機能', '内容'], [
    ['ウェーブテーブル発音', '6波形（正弦・三角・鋸・矩形・パルス25%・オルガン）x 32段階の音量を起動時に事前計算し、'
     'DMA の読み出しアドレスを差し替えるだけで切り替える。再生中に CPU が波形を書かない'],
    ['音程', 'PIO の分周でサンプルレートを変えて決める（PIO クロック = 64 x サンプルレート）'],
    ['多ボイス', '1チップ = 1ボイス、最大8ボイス。既定2。各ボイスが PIO の1 SM と DMA 1ch を使う'],
    ['44.1kHz ストリーミング再生', 'リング（2048フレーム = 46ms）へ CPU が先を埋める方式。DMA は止めない。'
     '<b>オーディオ CD を30秒間 underruns=0 で再生できた</b>'],
    ['映像との同時動作', 'NONE + オブジェクト128個 + 発音2ボイスで underrun=0 / fifo_stall 増分0 / 音もクリーン'],
], [34, 142])

H2('2.3 USB ホスト')
TBL(['機器', '対応内容', '実測'], [
    ['キーボード', 'ブートプロトコル + <b>NKRO</b>（120ビットのビットマップ）。US/JIS 両配列。'
     '自前のキーリピート。LED（Num/Caps/Scroll）制御', '11キー同時押しまで確認'],
    ['マウス', 'ブート3バイト / レポート記述子を解析してホイール対応。ボタン・移動量・ホイール',
     '毎秒60〜100レポート'],
    ['ゲームパッド', '<b>Nintendo Switch Pro</b>（ハンドシェイク実装）、<b>DualShock 3</b>（有効化コマンド実装）、'
     '汎用 HID パッド（記述子を解析）', 'Switch 125件/s、DS3 100件/s'],
    ['ハブ', '最大3段（<font face="JPM">CFG_TUH_HUB=3</font>）、機器8台（同 DEVICE_MAX=8）',
     '7台 + ハブ3段で同時動作'],
    ['USB メモリ', 'マスストレージ（BOT）。容量取得・セクタ読み出し・MBR 解析', '同時2台、480MB / 1914MB'],
    ['USB フロッピー', 'UFI / CBI（独自クラスドライバ）。TinyUSB は非対応のサブクラス', 'TEAC FD-05PUB、FAT12 読み出し'],
    ['USB 光学ドライブ', 'ATAPI（MMC-5）/ BOT。ISO9660、CD の TOC、CD-DA の生セクタ読み出し',
     'HL-DT-ST DVDRAM GT50N'],
], [22, 112, 42])

H2('2.4 ファイルシステム・メディア')
TBL(['対象', '読めるもの', '検証に使った媒体'], [
    ['FAT12', 'BPB、固定ルートディレクトリ（224項目）、8.3名、長いファイル名', 'フロッピー 1.44MB（2847クラスタ）'],
    ['FAT16', 'BPB、固定ルートディレクトリ（512項目）', 'USB メモリ 480MB（61,403クラスタ）'],
    ['FAT32', 'BPB、クラスタチェーンを辿るルートディレクトリ', 'USB メモリ 1914MB（487,952クラスタ）'],
    ['MBR / スーパーフロッピー', 'パーティション表、またはセクタ0が直接ブートセクタ（先頭のジャンプ命令で判別）', '両方'],
    ['長いファイル名（LFN）', 'UTF-16LE を UCS へ。フォント ROM が Unicode 索引なのでそのまま表示できる', '日本語名のフォルダ'],
    ['ISO9660', '基本ボリューム記述子、ルートディレクトリ、複数セクタにまたがる一覧', 'CD-ROM（37項目すべて）'],
    ['CD-DA（オーディオ CD）', 'TOC（トラック位置・音声/データの別）、READ CD による生セクタ 2352 バイト', '6トラック 44:40 の CD'],
], [32, 96, 48])

# ============================== 3. できないこと ==============================
story.append(PageBreak())
H1('3. できないこと・原理的な制約')

P('ここに挙げるものは「まだ作っていない」ではなく、<b>資源や上限に当たっていて、'
  '今の構成のままでは越えられない</b>もの。回避策があるものは併記する。')

H2('3.1 オーディオ CD の等速ストリーミング（最も分かりやすい上限）')
TBL(['必要', '実力', '差'], [
    ['176.4 KB/s（2352 B x 75 セクタ/秒）', '<b>61〜63 KB/s</b>（実測。理論上限 64 KB/s）', '<b>約2.8倍 不足</b>'],
], [55, 65, 40])
P('原因は TinyUSB の RP2040/RP2350 ホストドライバにある。'
  '<b>バルク転送を「インタラプトエンドポイント」のハードウェアで実装している</b>ため、'
  'シングルバッファかつ 1 USB フレーム（1ms）に 1 パケット（64 バイト）しか転送できない。', st_body)
P('根拠は次の2か所（コメントは TinyUSB 本体のもの）。'
  '上は「ホストの EP0 以外は常にシングルバッファ」、下は「バルクもインタラプト EP を割り当てる」。', st_body)
MONO('/* rp2040_usb.c */\n'
     'bool const force_single = (!is_host &amp;&amp; !tu_edpt_dir(ep-&gt;ep_addr)) ||\n'
     '                          (is_host &amp;&amp; tu_edpt_number(ep-&gt;ep_addr) != 0);\n'
     '\n'
     '/* hcd_rp2040.c */\n'
     '// Note: even though datasheet name these "Interrupt" endpoints. These are actually\n'
     '// "Asynchronous" endpoints and can be used for other type such as: Bulk')
BOX('検証の経過（まとめ読みでは解決しない）',
    '1セクタずつ読むと 19〜20 セクタ/秒（47 KB/s）。'
    '16セクタまとめ読み（37,632 バイト）にして 26〜27 セクタ/秒（61〜63 KB/s）まで上がったが、そこで頭打ち。'
    '<b>まとめ読みで取り戻せるのはコマンド往復のぶんだけ</b>で、1フレーム1パケットという制約は動かない。'
    '<br/><b>採用した回避策:</b> PSRAM に先へ貯めてから鳴らす。30秒ぶん（5.3MB）を約83秒かけて読み、'
    'その後 <font face="JPM">underruns=0</font> で完全に再生できた。')

H2('3.2 描画の帯域')
TBL(['やりたいこと', '可否', '理由 / 実測'], [
    ['RGB555 フレームバッファ + ローレゾ面', '<font color="#c00000">不可</font>',
     '仕様として非対応。RGB555 の表示コピーだけで PSRAM 帯域とフレーム時間の約85%を使う'],
    ['CLUT8 + オブジェクト多数', '<font color="#c00000">8個程度まで</font>',
     '1ラインに24〜32個で pair_max 150µs（予算127µs）。fifo_stall が大量に出る'],
    ['CLUT4 + オブジェクト32個', '<font color="#b8860b">ぎりぎり</font>', 'pair_max 126〜129µs。予算 127µs'],
    ['NONE + オブジェクト128個', '<font color="#2e7d32">可</font>',
     'pair_max 116/115µs、fifo_stall=0。<b>ローレゾ面を使うならこれが本命の構成</b>'],
    ['全画面を毎フレーム塗り替える', '<font color="#c00000">不可</font>',
     'CPU が PSRAM へ書けるのは 1フレームあたり約60KB（アプリ時間 1.47ms x 61.4MB/s）'],
    ['clk_sys 378MHz', '<font color="#c00000">起動不能</font>',
     'この個体では起動しない（2026-09-21）。フラッシュ分周・電圧・VCO はいずれも原因でないと切り分け済み'],
], [46, 20, 110])

H2('3.3 USB の台数・枠')
P('ホストのエンドポイント枠は <b>EP0 以外に15本</b>。種別によらず1本ずつ消費するので、'
  'USB メモリのように IN + OUT を持つ機器は2本使う。')
TBL(['構成', '必要な枠', '可否'], [
    ['ハブ2段 + キーボード + マウス + パッド2台 + USBメモリ2台', '13〜15本', '<font color="#2e7d32">可</font>'],
    ['上記 + USBメモリを3台に', '15本（ちょうど上限）', '<font color="#b8860b">可（余裕なし）</font>'],
    ['上記 + USBメモリを4台に', '17本', '<font color="#c00000">不可</font>'],
], [92, 34, 50])
P('使わない割り込み OUT を開かない対策（<font face="JPM">SGNANO_SKIP_UNUSED_INT_OUT</font>）を入れてあり、'
  'パッド2台ぶんで2本を節約している。', st_note)

H2('3.4 未実装（作れば可能なもの）')
TBL(['項目', '状況'], [
    ['FAT の書き込み', '読み出しのみ。CD のリッピングを USB メモリへ保存するには必要'],
    ['ディレクトリを辿る', 'ルートディレクトリの一覧のみ。サブディレクトリへの移動は未実装'],
    ['Joliet 拡張', '実装済みだが<b>検証していない</b>（日本語名の CD が手元にない）'],
    ['DualShock 3 の振動', '出力レポートは届くが、モーターを回すと入力が止まる。'
     '<b>電流不足（ブラウンアウト）の疑い</b>。セルフパワー環境での再確認が必要'],
    ['USB メモリの MSC 経由の書き込み', 'TinyUSB の MSC は書き込みも持つが未使用'],
], [34, 142])

# ============================== 4. リソース ==============================
story.append(PageBreak())
H1('4. 資源の使用状況')

H2('4.1 SRAM — 残り 3.1 KB（最大の制約）')
BOX('ここが今いちばん厳しい',
    'RP2350 の SRAM は 512KB + スクラッチ 4KB x2。<b>プログラム全体を SRAM で実行する</b>'
    '（<font face="JPM">copy_to_ram</font>）構成なので、コードも SRAM を食う。'
    'これはフラッシュ上のコードが PSRAM の表示コピーと QMI を奪い合い、表示が乱れたための措置で、外せない。'
    '<br/><b>現在 520,572 / 524,288 バイト使用（99.4%）、残り 3,204 バイト。</b>', WARN)

TBL(['領域', 'サイズ', '配置', '備考'], [
    ['.ram_vector_table', '272 B', '0x20000000', '割り込みベクタ'],
    ['.text', '<b>123,252 B</b>（120 KB）', '0x20000110', 'プログラム本体。フラッシュから起動時にコピー'],
    ['.data', '<b>33,304 B</b>（32.5 KB）', '0x2001e288', '初期値つきデータ'],
    ['.bss', '<b>355,196 B</b>（347 KB）', '0x20028000', '下の内訳を参照'],
    ['.heap', '2,048 B', '0x2007eb7c', '実質未使用'],
    ['<b>空き</b>', '<b>3,204 B</b>', '～0x20080000', '<font color="#c00000">残りはこれだけ</font>'],
    ['SCRATCH_X', '4,096 B', '0x20080000', 'core1 スタック（描画専用で浅い）'],
    ['SCRATCH_Y', '4,096 B', '0x20081000', 'core0 スタック（USB ホストが深いため 2KB→4KB に拡大）'],
], [34, 36, 28, 78])

H3('大きい確保の内訳')
TBL(['変数', 'サイズ', '用途', '削れるか'], [
    ['lr_pattern',    '128 KB', 'ローレゾのパターン RAM（64バイト単位で2048個）', '仕様変更が要る'],
    ['vga_ring',      '40 KB',  'ラインバッファ32本（1本 1280 B）', '不可（先行28ラインが必要）'],
    ['glyph',         '37.5 KB','テキスト面のグリフ展開先（80x30 x 16 B）', '不可（フラッシュ直読は表示を乱す）'],
    ['lr_map',        '32 KB',  'ローレゾの BG マップ 2面（64x64 タイル x 2）', '1面にすれば16KB'],
    ['precomp',       '24 KB',  '音源の事前計算テーブル（6波形 x 32段階 x 32サンプル）', '波形数・段階数で調整可'],
    ['lr_palette',    '16 KB',  'ローレゾのパレット 64本 x 128色', 'レイヤ単位化すれば大幅減'],
    ['test_tone_buf', '8 KB',   '音源の試験音（<font face="JPM">A</font> キー専用）', '<b>削れる</b>'],
    ['stream_buf',    '8 KB',   'PT8211 ストリーミングのリング（2048フレーム）', '縮めると途切れやすくなる'],
    ['cap_buf',       '8 KB',   '音源の出力ピン自己診断（<font face="JPM">C</font> キー専用）', '<b>削れる</b>（32KB→8KB に縮小済み）'],
    ['lr_work',       '7.9 KB', 'ローレゾの作業領域（コアごと + 自己検証用）', '自己検証用を削れば減る'],
    ['vram_ch / vram_at','4.7 KB x2','テキスト VRAM（文字・属性、各 80x30 x 2 B）', '不可'],
    ['ring',          '4 KB',   'TinyUSB のログ（RAM 環状バッファ）', '<b>削れる</b>（16KB→4KB に縮小済み）'],
    ['ufi_data',      '2.3 KB', '光学ドライブの転送バッファ（CD-DA の生セクタ 2352 B に合わせてある）', '不可'],
    ['line_table',    '2.05 KB','表示用 DMA のアドレス表（525 ライン）', '不可'],
], [26, 18, 92, 40])

H2('4.2 フラッシュ 16MB — 大幅に余っている')
TBL(['領域', 'サイズ', '内容'], [
    ['プログラム', '約 201 KB', '.text と .data の複製（起動時に SRAM へコピー）+ .rodata'],
    ['うち .rodata', '48 KB', 'ローレゾ用の 8x8 フォント 3種（<font face="JPM">__in_flash</font> 指定で SRAM を消費しない）'],
    ['フォント ROM', '4 MB', 'EmbFont16Uni（57,404文字、ROM の形式 v2.0）。フラッシュ末尾 0x10C00000。SWD の書き込みでは消えない'],
    ['<b>空き</b>', '<b>約 11.8 MB</b>', '<font color="#2e7d32">十分にある。データはここへ置ける</font>'],
], [30, 26, 120])

H2('4.3 PSRAM 8MB')
TBL(['用途', 'サイズ', '備考'], [
    ['フレームバッファ', '最大 600 KB', 'RGB555 で 640x480x2。CLUT8 は 300KB、CLUT4 は 150KB、NONE は 0'],
    ['CD 音声の先読み', '7.05 MB', '1MB オフセット以降に 3000 セクタ（40秒ぶん）'],
    ['性能', '―', 'DMA 読み出し 55 MB/s（分周2 = 151.2MHz、定格133MHz超）。'
     'CPU 書き込みはアプリ時間で 61.4 MB/s'],
], [30, 26, 120])
P('<b>注意:</b> PSRAM は QMI をフラッシュと共有する。640x480 のフレームバッファを表示していると'
  '帯域の大半を使うため、CD の先読みと両立しない。このため<b>既定の映像モードを '
  '<font face="JPM">VGA_MODE_NONE</font> にしてある</b>。', st_note)

H2('4.4 ハードウェア資源')
TBL(['資源', '使用', '空き', '内訳'], [
    ['PIO SM', '4 / 12', '8',
     'PIO0: HSYNC + RGB（2）。PIO1: 音源ボイス0–3（既定2）。PIO2: 音源ボイス4–7（未使用）'],
    ['DMA ch', '6 / 16', '10',
     '映像 4（data / ctrl / copy0 / copy1）+ 音源 2（1ch/ボイス）。8ボイスでも 13ch'],
    ['USB ホスト EP', '最大14 / 15', '1',
     '7台 + ハブ3段で14本を実測。EP0 は別枠'],
    ['GPIO', '44 / 48', '4',
     'GP0 = PSRAM CS（使用禁止）、GP1–17 = 映像、GP18–41 = PT8211 x8、GP44/45 = UART。'
     '<b>空きは GP42/43/46/47 のみ</b>'],
    ['CPU コア', '2 / 2', '0', 'core0 = アプリ・USB・割り込み・偶数ペア描画、core1 = 奇数ペア描画'],
], [26, 20, 14, 116])

# ============================== 5. 性能 ==============================
story.append(PageBreak())
H1('5. 性能の実測値')

H2('5.1 描画の予算と実績')
P('表示ライン2本を「ペア」とし、1ペア（= 表示4ライン分の時間）の予算は <b>約127µs</b>。'
  '下表は <font face="JPM">pair_max</font>（core0 / core1 の最大値）。', st_body)
TBL(['フレームバッファ形式', 'ローレゾなし', 'BG 1面', 'BG 2面', 'BG2面 + OBJ 32個', '判定'], [
    ['RGB555（32768色）', '56 / 57 µs', '—', '—', '—', 'ローレゾ非対応'],
    ['CLUT8（256色）', '51 / 54 µs', '83 / 85 µs', '92 / 94 µs', '150 / 151 µs', '<font color="#c00000">OBJ は8個程度まで</font>'],
    ['CLUT4（16色）', '34 / 37 µs', '72 / 75 µs', '81 / 83 µs', '126 / 129 µs', '<font color="#b8860b">ぎりぎり</font>'],
    ['<b>NONE（背景色）</b>', '24 / 27 µs', '63 / 66 µs', '73 / 75 µs', '<b>116 / 115 µs</b>',
     '<font color="#2e7d32">OBJ 128個まで可</font>'],
], [32, 22, 22, 22, 28, 50])

H3('オブジェクトのコストは「個数」ではなく「実際に塗る画素数」')
TBL(['場面', '1ラインのOBJ数', 'init', 'bg', 'obj', 'out', 'lr_max'], [
    ['OBJ なし', '0', '2', '12', '1', '18–21', '29–33 µs'],
    ['散らばった OBJ', '32', '14–18', '12–25', '16–47', '18–19', '56–96 µs'],
    ['全部重なる OBJ', '128', '21', '12', '<b>41</b>', '19', '92 µs'],
], [36, 24, 16, 16, 18, 18, 24])
BOX('この数字の読み方',
    '<b>128個が全部重なると 41µs で済むのに、32個が散らばると 42µs かかる。</b>'
    '「確定済みなら塗らない」飛ばしが3段階（4画素単位 / 8画素単位 / ライン単位）で効いているため。'
    '<br/>1画素あたり<b>約12サイクル</b>。非整列の LDR/STR が2アクセスになること、'
    '画素配列とパレット配列の2本を読み書きすること、2コアが同時に SRAM を叩くことが効いている。'
    '<b>この構造ではこれが下限に近く、個別最適化で2倍は取れない。</b>'
    '<br/>実力を一言でいえば「<b>320画素幅で約5重の重ね塗り</b>」。', OKC)

H2('5.2 PSRAM')
TBL(['条件', '速度', '1フレームに扱える量'], [
    ['DMA 読み出し（表示コピー）', '55 MB/s', 'RGB555 1ライン 23.2µs（ライン周期の73%）'],
    ['CPU 書き込み（VBLANK のみ、取得DMAあり）', '56 MB/s', '約 30 KB'],
    ['<b>CPU 書き込み（アプリ時間、取得DMAなし）</b>', '<b>61.4 MB/s</b>', '<b>約 60 KB</b>'],
    ['NONE モード（取得DMAが一切動かない）', '56 MB/s', '表示期間中でも全速。256KB を 4.7ms で書けた'],
], [62, 28, 86])
P('アプリが表示資源を書き換えられる「アプリ時間」の窓は<b>約1.47ms（表示ライン453〜500）</b>。'
  'この中に表示資源の書き換え・グリフ展開・PSRAM 書き込みをすべて収める。', st_note)

H2('5.3 USB')
TBL(['項目', '実測', '備考'], [
    ['バルク転送（マスストレージ）', '<b>61–63 KB/s</b>', '理論上限 64 KB/s。1フレーム1パケット（64B/ms）'],
    ['キーボード', '8 B / 1ms、NKRO で11キー同時', 'Full Speed、ブート + レポートの2インタフェース'],
    ['マウス', '毎秒 60–100 レポート', 'Low Speed、bInterval 10ms'],
    ['Switch Pro コントローラ', '毎秒 125 レポート', 'ハンドシェイク後。40秒間で再列挙0'],
    ['DualShock 3', '毎秒 100 レポート', '有効化コマンド後'],
    ['同時接続の実績', '機器7台 + ハブ3段', 'EP 14 / 15 本'],
], [40, 44, 92])

H2('5.4 映像・音源・USB の同時動作')
MONO('[run] NONE  : 31.461 kHz line, 59.925 Hz frame (frames=11087)\n'
     '      underrun=0 fifo_stall=0 min_ready=25 pair_max=55/58us recover=0\n'
     '[cd]  75 sectors/s played, 44099 frames/s (want 44100), underruns 0')
P('CD 音声の 44.1kHz 再生・USB の列挙・キー入力・ローレゾ描画をすべて同時に動かしても、'
  '映像のカウンタは <font face="JPM">underrun=0 / fifo_stall=0 / recover=0</font> のまま。'
  '<b>サブシステム間の干渉は実測で出ていない。</b>', st_body)

# ============================== 6. 既知の問題 ==============================
H1('6. 既知の問題・未解決')
TBL(['事象', '状況', '影響', '次の一手'], [
    ['RGB555 で core1 が描画しない', 'この日の作業中に観測。<font face="JPM">pair_max=0/0</font>、'
     '<font face="JPM">core1_idle=1</font> のまま。NONE では再現しない', '<font color="#c00000">中</font>：RGB555 が使えない',
     'core1 が WFE から戻らないのか、ハードフォルトかを切り分ける'],
    ['DS3 の振動', 'モーターを回した瞬間に入力が止まる。LED だけなら影響なし',
     '<font color="#b8860b">小</font>', 'セルフパワー環境で強さを小さい順に上げ、どこで止まるか見る'],
    ['F310（ロジクール）が動かない', '制御転送はすべて通るのに割り込み IN が永久に NAK。'
     '直結でも同じ。同じ個体が同じ日の朝は 665 件流れていた', '<font color="#b8860b">小</font>：機器側',
     'PC につないで確かめる'],
    ['Joliet 拡張が未検証', '実装済み。日本語名の CD が手元にない', '<font color="#b8860b">小</font>', '媒体待ち'],
    ['USB の列挙が一発で通らないことがある', 'バスパワーのハブ2段で約55%。'
     '自動で作り直して<b>最終的には必ず成功</b>する（実測 11/11）', '<font color="#b8860b">小</font>：起動が数秒遅れる',
     'セルフパワーのハブを使う'],
], [34, 66, 26, 50])

P('<b>解決済みだが記録しておく価値のあるもの:</b>', st_body)
LI('<b>TinyUSB のハブ記述子のバグ</b> — <font face="JPM">wValue</font> に記述子の種別（0x29）を入れていない。'
   '厳密なハブが STALL して列挙できない。リンカの <font face="JPM">--wrap</font> で回避（SDK は無改変）。'
   '一度「相性が悪い」と諦めたドックが、これで完全に動くようになった。')
LI('<b>TinyUSB の epx 最大パケットサイズの使い回し</b> — EP0 のサイズが違う機器が混在すると、'
   '列挙後の制御転送が壊れる。同じく <font face="JPM">--wrap</font> で回避。')
LI('<b>表示用 DMA の「1ライン分の先行」</b> — 一度失うと自力で戻らない。'
   'アプリ時間の期限を 488 ライン（498より前）に置いて、強制開始でも両コアが同時に着手しないようにした。')
LI('<b>PIO のライン同期の自己復帰</b> — <font face="JPM">wait 1 irq 4</font> の直前に '
   '<font face="JPM">irq clear 4</font> を入れ、ずれたら次のラインの先頭で取り直す。代償は1ラインが黒くなるだけ。')

# ============================== 7. エンハンス検討 ==============================
story.append(PageBreak())
H1('7. 今後のエンハンスの検討材料')

H2('7.1 描画性能を上げる')
TBL(['案', '効果の見込み', '必要な資源 / 代償', '評価'], [
    ['<b>(C) パレット番号を画素ごとに持たない</b><br/>面ごと・オブジェクトごとに固定し、'
     '出力への変換時に解決する',
     '合成の読み書きが半分になり、<b>1画素 12 → 6 サイクル程度</b>。'
     'CLUT8 でもオブジェクトを増やせる',
     '<b>仕様変更</b>（「64本x128色を画素単位で選べる」を「レイヤ単位で選ぶ」に緩める）。'
     '<font face="JPM">lr_palette</font> 16KB も縮む',
     '<font color="#2e7d32"><b>本命</b></font>'],
    ['(B) タイル単位の全透過 / 全不透明の印',
     '全体の1割程度。透過の多いフォントタイルで効く',
     'パターン RAM に印のビット配列（2048ビット = 256 B）',
     '<font color="#b8860b">小さい</font>'],
    ['表示解像度やレイヤ構成の見直し',
     '大きいが、作り直しに近い',
     '—',
     '<font color="#888888">保留</font>'],
    ['clk_sys を上げる（378MHz）',
     '25%',
     'この個体では起動しない。限界の確認から必要',
     '<font color="#c00000">要検証</font>'],
], [40, 44, 56, 22])
BOX('前提: 急ぐ必要はない',
    '<font face="JPM">VGA_MODE_NONE</font> ならオブジェクト128個が完全にクリーンに動く。'
    '640x480 のフレームバッファを下に敷く必要がない場面が多いので、実用上の制約は小さい。'
    '<b>CLUT8 と併用したくなったときに (C) を検討すればよい。</b>')

H2('7.2 USB の転送を速くする')
P('CD の等速ストリーミング、USB メモリへの書き出し、大きなファイルの読み込みは、'
  'すべて 64 KB/s の壁に当たる。破るには TinyUSB のホストドライバに手を入れるしかない。', st_body)
TBL(['案', '見込み', 'リスク'], [
    ['epx（制御転送用 EP）をバルクに流用する',
     'epx はダブルバッファで SIE_CTRL 起動、フレーム同期がない。<b>数百 KB/s は出るはず</b>',
     '<font color="#c00000">高</font>：制御転送と共用なので競合する。'
     '毎秒の生死確認・ハブのポート監視・列挙と排他にする必要がある'],
    ['インタラプト EP をダブルバッファにする',
     '<b>128 KB/s</b>（2パケット/フレーム）。それでも CD の等速には届かない',
     '<font color="#b8860b">中</font>：TinyUSB が <font face="JPM">force_single</font> で禁じている。'
     'ハードウェアが対応しているかの確認から'],
    ['貯めてから再生する（採用済み）', '0 KB/s の改善だが、<b>実用上は問題を解消している</b>',
     '<font color="#2e7d32">低</font>：待ち時間が再生時間の約2.8倍'],
], [42, 60, 74])

H2('7.3 機能を足す')
TBL(['項目', '価値', '必要な資源', '難度'], [
    ['FAT の書き込み', 'CD のリッピングを USB メモリへ保存できる。'
     '<b>「CD を入れて USB メモリに吸い出す」が完結する</b>', 'FAT テーブルの更新とクラスタ確保。SRAM はほぼ不要',
     '<font color="#b8860b">中</font>'],
    ['ディレクトリを辿る', 'ファイラとして使える', 'パスのスタック（数百バイト）', '<font color="#2e7d32">低</font>'],
    ['MP3 / WAV などの再生', 'ストリーミング再生の土台はできている（44.1kHz、リング方式）',
     'デコーダの SRAM。<b>MP3 は数十 KB 必要で、いまの残り 3.1KB では入らない</b>',
     '<font color="#c00000">高</font>（SRAM の捻出が前提）'],
    ['複数ボイスのミキシング', '現在は1ボイス = 1チップ。ソフトミキサで和音を1チップに乗せられる',
     'CPU 時間。44.1kHz x ボイス数', '<font color="#b8860b">中</font>'],
    ['ゲームパッドの追加対応', 'XInput（Xbox）系など', 'EP 1本 + 数百バイト', '<font color="#2e7d32">低</font>'],
    ['ネットワーク', '複合ドックに Realtek の USB LAN（<font face="JPM">0BDA:8153</font>）が載っている',
     '<b>TCP/IP スタックで数十 KB</b>。いまの SRAM では不可能',
     '<font color="#c00000">高</font>'],
], [32, 62, 56, 26])

H2('7.4 SRAM をどこから捻出するか（優先順）')
P('<b>残り 3,204 バイト。</b>これ以上の機能追加は、ほぼ必ずここから始まる。', st_body)
TBL(['順', '対象', '取れる量', '失うもの'], [
    ['1', '<font face="JPM">test_tone_buf</font> を消す', '8 KB',
     '音源の試験音（<font face="JPM">A</font> キー）。形式の切り分けが終わっているので影響は小さい'],
    ['2', '<font face="JPM">cap_buf</font> を消す', '8 KB',
     '音源の出力ピン自己診断（<font face="JPM">C</font> キー）。同上'],
    ['3', 'TinyUSB の RAM ログを切る', '4 KB',
     '列挙が失敗したときの原因追跡。<font face="JPM">-DSGNANO_USB_LOG_RAM=OFF</font> でいつでも戻せる'],
    ['4', 'ローレゾのパレットをレイヤ単位に', '約 16 KB',
     '画素ごとのパレット選択（7.1 の (C) と同じ変更。<b>速度も上がるので一石二鳥</b>）'],
    ['5', 'ローレゾの BG を1面にする', '16 KB', '多重スクロール'],
    ['6', 'ローレゾのパターン RAM を 64KB に', '64 KB', 'タイル 2048個 → 1024個'],
    ['7', '音源の事前計算テーブルを減らす', '最大 20 KB', '波形数か音量段階数'],
], [8, 52, 22, 94])
BOX('合計すると',
    '1〜3（診断機能を落とすだけ）で <b>20 KB</b>、4 を足して <b>36 KB</b>、'
    '6 まで踏み込めば <b>100 KB</b> 前後まで取れる。'
    '<b>MP3 デコーダやネットワークを載せるなら 6 まで必要。</b>')

H2('7.5 優先順位の提案')
TBL(['順', '内容', '理由'], [
    ['1', 'RGB555 で core1 が止まる件の調査',
     '<b>唯一の「動いていたものが動かない」項目</b>。放置すると他の調査の妨げになる'],
    ['2', 'FAT の書き込み',
     'CD の読み出しまで完成しているので、<b>ここが繋がると一つの用途が完結する</b>。SRAM をほとんど食わない'],
    ['3', 'ローレゾのパレットをレイヤ単位に（7.1 の (C)）',
     '速度と SRAM の両方が改善する。ただし<b>仕様変更なので、使い方が固まってから</b>'],
    ['4', 'ディレクトリを辿る / ファイラ',
     '低コストで体感の価値が大きい'],
    ['5', 'USB の高速化（epx 流用）',
     '効果は大きいが、いま困っているのは CD の等速だけで、貯める方式で回避できている'],
], [8, 58, 110])

# ============================== 8. 方法論 ==============================
H1('8. 開発で確立した切り分けの手順')
P('USB とアナログ回路では、実装より<b>切り分けの順番</b>で時間が決まった。'
  '何度も同じ誤りを繰り返した結果、次の順序に落ち着いている。', st_body)
TBL(['順', 'やること', '根拠になった実例'], [
    ['1', '<b>まず機材を替える</b>（ハブ・ケーブル・機器）。とくにハブ',
     '「ハブ経由ではパッドが動かない」は誤りで、原因はハブの品質だった。'
     '安価なハブではキーボードは通るのにパッドだけ通らない、という選択的な失敗をする'],
    ['2', '<b>別のホスト（PC）で試す</b>',
     'マウスのホイールが取れない → PC でも反応せず<b>個体の故障</b>と確定。'
     'フロッピードライブも Windows でフォーマットできず故障と確定'],
    ['3', '<b>自分が足した対処を疑う</b>',
     '1日に4回、自分が入れた「対策」が原因だった。'
     'とくに割り込み EP の張り直しは「止まる機器」専用の劇薬で、正常な機器に当てると逆に黙る'],
    ['4', '<b>観測の仕方を疑う</b>',
     '「エンドポイントは8本まで」は自分の診断コードの <font face="JPM">i &lt; 8</font> が原因で、実際は15本。'
     '「起動バナーに no keyboard と出る」のは列挙が1秒かかるだけだった'],
    ['5', 'そのあとでドライバやシリコンを疑う',
     'TinyUSB のバグ2件はこの段階で見つけた。いずれもログを出せば1手で分かった'],
], [8, 52, 116])

H3('測り方の工夫')
LI('<b>条件は1つずつ動かす。</b>「直結なら動く」と結論したとき、実はキーボードも同時に外れていて変数が2つ動いていた。')
LI('<b>同じ割り込みの中で読む。</b>別々の <font face="JPM">printf</font> で読んだ値を比べてはいけない'
   '（出力の間に数ms 経つ）。これで「制御chが先行している」と誤読し、見当違いの対策をした。')
LI('<b>累積の最大値を持たせ、更新したときだけ出す。</b>人の操作を待つ計測では、'
   '記録の窓を広げるより状態を残すほうが確実。NKRO の同時押し数はこれで一度で取れた。')
LI('<b>実機の前にホストで検証する。</b>ローレゾの合成、PT8211 のビット列、'
   'VGA のライン同期、描画スケジューラは、すべて Python の参照モデルか'
   'ホストコンパイルで先に突き合わせている（<font face="JPM">scripts/test_*.py</font>）。')
LI('<b>部位ごとに消費電流の違う動作を投げ分ける。</b>フロッピーで、ヘッド送り（小電流、成功）と'
   'スピンドル（大電流、無音）を分けたことで故障箇所が特定できた。')

H2('8.1 設計上の決まりごと')
LI('<b>待ちには必ず上限を設ける。</b>取得 DMA 0.4ms、core1 の停止確認 2ms、'
   'USB のデータ段 3秒、TX FIFO 10万回。超えたらカウンタを増やして先へ進む。')
LI('<b>SDK は触らない。</b>TinyUSB の不具合はリンカの <font face="JPM">--wrap</font> で回避する。'
   '本家で直ったら <font face="JPM">--wrap</font> を外すだけで戻せる。')
LI('<b>割り込みハンドラと描画関数は SRAM に置き、フラッシュ上の関数を呼ばない。</b>'
   '<font face="JPM">objdump</font> で飛び先を確認している。')
LI('<b>ログの固定文字列は ASCII。</b>機器から読んだ文字列だけ UTF-8 で出す'
   '（<font face="JPM">-DSGNANO_LOG_UTF8=OFF</font> でエスケープ表記に戻せる）。')

# ============================== 付録 ==============================
H1('付録. 主な操作キー')
P('UART コンソール（921600 baud）と USB キーボードのどちらからでも同じ処理へ流れる。', st_body)
TBL(['分類', 'キー', '機能'], [
    ['映像', 'v / V', 'フレームバッファ形式を巡回 / 表示経路を作り直す'],
    ['', 'B / t / T', '背景色を巡回 / テキスト面のオンオフ / テキスト面を全面に敷く'],
    ['ローレゾ', 'l / b / f / F', '面のオンオフ / BG の巡回 / フォント巡回 / フォント一覧'],
    ['', 'o / O / c', 'オブジェクト数を巡回 / 負荷試験 / 実機自己検証'],
    ['音源', '0–9 / d / e', '自動メロディ・手動発音 / 減衰試験'],
    ['', 'm / M / i / A / y', 'ミュート / 解除 / 形式切替 / 試験音 / 試験音を止める'],
    ['USB', 'U / R / u', '状態を出す / ホストを作り直す / TinyUSB のログを吐く'],
    ['', 'Z / z / Q / G', '割り込み EP の張り直し（自動 / 1回）/ 制御転送の生死確認 / GET_REPORT'],
    ['ストレージ', '# / $ / %', 'セクタ0を読む / 状態 / FAT を開く（押すたびに次のドライブ）'],
    ['', '" / ] / \\', 'フロッピーの FAT / ISO9660 / CD の TOC'],
    ['', '! / \' / `', '音声セクタを読む / <b>トラック1を30秒再生</b> / 再生を止める'],
    ['診断', '& / W / D', '機器の素性を出す / ウォッチドッグ試験 / アプリ時間の期限を変える'],
], [18, 26, 132])

SP(10)
P('本書のフォントは Noto Sans JP / Noto Sans Mono（SIL Open Font License 1.1）。'
  '<font face="JPM">docs/fonts/</font> に同梱しており、本書ごと再配布できる。', st_note)

# ============================== 出力 ==============================
def deco(canv, doc):
    canv.saveState()
    canv.setFillColor(ACCENT)
    canv.rect(0, A4[1] - 12 * mm, A4[0], 12 * mm, stroke=0, fill=1)
    canv.setFillColor(colors.white)
    canv.setFont('JP', 8)
    canv.drawString(17 * mm, A4[1] - 8.3 * mm, 'sgnano 進捗レポート')
    canv.drawRightString(A4[0] - 17 * mm, A4[1] - 8.3 * mm, '2026-09-26')
    canv.setFillColor(colors.HexColor('#888888'))
    canv.setFont('JP', 8)
    canv.drawCentredString(A4[0] / 2, 10 * mm, str(doc.page))
    canv.setStrokeColor(LIGHT)
    canv.line(17 * mm, 14 * mm, A4[0] - 17 * mm, 14 * mm)
    canv.restoreState()

out = sys.argv[1] if len(sys.argv) > 1 else 'docs/sgnano_report_2026-09-26.pdf'
doc = BaseDocTemplate(out, pagesize=A4,
                      leftMargin=17 * mm, rightMargin=17 * mm,
                      topMargin=17 * mm, bottomMargin=17 * mm,
                      title='sgnano 進捗レポート', author='sgnano')
frame = Frame(17 * mm, 17 * mm, A4[0] - 34 * mm, A4[1] - 34 * mm, id='f')
doc.addPageTemplates([PageTemplate(id='p', frames=[frame], onPage=deco)])
doc.build(story)
print('wrote', out, os.path.getsize(out) // 1024, 'KB')
