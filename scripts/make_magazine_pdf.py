#!/usr/bin/env python3
"""特集の記事（docs/review/*.md）を、往年のパソコン雑誌の誌面風の PDF にする（2026-11-21）。

    python3 scripts/make_magazine_pdf.py <記事.md> <出力.pdf> --serif <明朝の TrueType> [--cover <画像>]

- A4、本文は明朝の 2 段組。各ページ（"## " の見出し）の頭に紺の帯の大見出し、上に柱と赤い罫線、下に外側のノンブル。
- 表紙は題（"# "）・リード（最初の引用）・表紙の画像。
- "```" の文字の図は、紺地に白の「画面写真」として画像に描く（2 段組の中では等幅の日本語の字体が使えず、桁がずれるため）。
- 明朝は reportlab が読める TrueType が要る（Noto Serif JP の TrueType 版など。CFF の .otf / .ttc は読めない）。
  ゴシックは docs/fonts の NotoSansJP、画面写真の等幅は Noto Sans Mono CJK JP（PIL で描く）。
"""
import argparse, os, re, sys, tempfile
from reportlab.lib import colors
from reportlab.lib.enums import TA_JUSTIFY, TA_LEFT, TA_CENTER
from reportlab.lib.pagesizes import A4
from reportlab.lib.styles import ParagraphStyle
from reportlab.lib.units import mm
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.platypus import (BaseDocTemplate, Frame, PageTemplate, Paragraph, Spacer, Table, TableStyle,
                                Image, KeepTogether, FrameBreak, NextPageTemplate, PageBreak, CondPageBreak)
from PIL import Image as PILImage, ImageDraw, ImageFont

# ---- 禁則処理: 行末に来てはいけない文字（「（『【 など、reportlab の CANNOT_END_LINE）を次の行へ送る ----
# reportlab の CJK の折り返し（字体の混ざる段落は cjkFragSplit、1 つの字体の段落は textsplit の dumbSplit）は
# 行頭禁則（はみ出した 1 文字のぶら下げ）だけを見て、行末禁則を見ない。行末禁則の文字は次の行へ送り、
# 次の行の頭が行頭禁則の文字なら 2 文字までぶら下げる（はみ出した文字のほかにも行頭に出ていた）。
# reportlab は書き替えず、関数のソースに 1 段を足して読み込み直す（2026-11-21）。
def _kinsoku_patch():
    import inspect, textwrap
    import reportlab.platypus.paragraph as P
    from reportlab.lib.textsplit import ALL_CANNOT_END, ALL_CANNOT_START
    src = inspect.getsource(P.cjkFragSplit)
    key = '            lines.append(makeCJKParaLine(U[lineStartPos:i],maxWidth,widthUsed,extraSpace,lineBreak,calcBounds))'
    if key not in src: return False
    add = ('            while i - 1 > lineStartPos + 1 and U[i - 1] in _CANNOT_END:\n'
           '                i -= 1\n'
           '                extraSpace += U[i].width\n'
           '            _h = 0\n'
           '            while _h < 2 and i < nU and U[i] in _CANNOT_START and i - lineStartPos > 1:\n'
           '                extraSpace -= U[i].width; i += 1; _h += 1\n')
    src = src.replace(key, add + key, 1)
    ns = dict(P.__dict__); ns['_CANNOT_END'] = ALL_CANNOT_END; ns['_CANNOT_START'] = ALL_CANNOT_START
    exec(compile(src, P.__file__, 'exec'), ns)
    P.cjkFragSplit = ns['cjkFragSplit']
    # 1 つの字体だけの段落は reportlab.lib.textsplit の dumbSplit が折り返す。こちらにも同じ 1 段を足す
    import reportlab.lib.textsplit as TS
    src = inspect.getsource(TS.dumbSplit)
    key = '            lines.append([extraSpace, word[lineStartPos:i].strip()])'
    if key not in src: return False
    add = ('            while i - 1 > lineStartPos + 1 and word[i - 1] in _CANNOT_END:\n'
           '                i -= 1\n'
           '                extraSpace += widths[i]\n'
           '            _h = 0\n'
           '            while _h < 2 and i < len(word) and word[i] in _CANNOT_START and i - lineStartPos > 1:\n'
           '                extraSpace -= widths[i]; i += 1; _h += 1\n')
    ns = dict(TS.__dict__); ns['_CANNOT_END'] = ALL_CANNOT_END; ns['_CANNOT_START'] = ALL_CANNOT_START
    exec(compile(src.replace(key, add + key, 1), TS.__file__, 'exec'), ns)
    TS.dumbSplit = ns['dumbSplit']
    return True
KINSOKU = _kinsoku_patch()

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FONTS = os.path.join(ROOT, 'docs', 'fonts')
NAVY = colors.HexColor('#16285c'); RED = colors.HexColor('#c8102e'); INK = colors.HexColor('#1a1a1a')
PAPER_TINT = colors.HexColor('#f1efe8'); RULE = colors.HexColor('#8a8a8a')
W, H = A4; MX = 15 * mm; MTOP = 20 * mm; MBOT = 17 * mm; GAP = 6 * mm
COLW = (W - 2 * MX - GAP) / 2

def fonts(serif):
    pdfmetrics.registerFont(TTFont('M', serif))
    pdfmetrics.registerFont(TTFont('G', os.path.join(FONTS, 'NotoSansJP-Regular.ttf')))
    pdfmetrics.registerFont(TTFont('GB', os.path.join(FONTS, 'NotoSansJP-Bold.ttf')))

S = {}
def styles():
    S['body'] = ParagraphStyle('body', fontName='M', fontSize=8.6, leading=14.6, alignment=TA_JUSTIFY, textColor=INK,
                               firstLineIndent=8.6, spaceAfter=3, wordWrap='CJK')
    S['li'] = ParagraphStyle('li', parent=S['body'], firstLineIndent=0, leftIndent=9, bulletIndent=0, spaceAfter=1.5)
    S['h3'] = ParagraphStyle('h3', fontName='GB', fontSize=10, leading=14, textColor=NAVY, spaceBefore=7, spaceAfter=4,
                             borderPadding=(0, 0, 1, 5), leftIndent=6, borderColor=RED, wordWrap='CJK')
    S['cap'] = ParagraphStyle('cap', fontName='G', fontSize=6.8, leading=9.6, textColor=colors.HexColor('#444444'),
                              spaceBefore=2, spaceAfter=8, wordWrap='CJK')
    S['box'] = ParagraphStyle('box', fontName='G', fontSize=7.4, leading=11, textColor=INK, wordWrap='CJK')
    S['cell'] = ParagraphStyle('cell', fontName='G', fontSize=6.8, leading=9, textColor=INK, wordWrap='CJK')
    S['cellh'] = ParagraphStyle('cellh', parent=S['cell'], fontName='GB', textColor=colors.white)
    S['title'] = ParagraphStyle('title', fontName='GB', fontSize=27, leading=34, textColor=NAVY, wordWrap='CJK')
    S['kicker'] = ParagraphStyle('kicker', fontName='GB', fontSize=11, leading=15, textColor=RED)
    S['sub'] = ParagraphStyle('sub', fontName='GB', fontSize=13, leading=18, textColor=INK, wordWrap='CJK')
    S['lead'] = ParagraphStyle('lead', fontName='M', fontSize=10.5, leading=17, textColor=INK, wordWrap='CJK')
    S['sech'] = ParagraphStyle('sech', fontName='GB', fontSize=15, leading=20, textColor=colors.white, wordWrap='CJK')

def inline(t):
    t = t.replace('&', '&amp;').replace('<', '&lt;').replace('>', '&gt;')
    # 2 つの目は色を分けたラベルにする（拾い読みしやすく）
    t = t.replace('**パソコンとして使う人の目**', '<font name="GB" color="#c8102e">◆パソコンとして使う人の目</font>')
    t = t.replace('**計算機として使う人の目**', '<font name="GB" color="#16285c">◆計算機として使う人の目</font>')
    t = re.sub(r'\*\*(.+?)\*\*', r'<font name="GB">\1</font>', t)
    t = re.sub(r'`([^`]+)`', r'<font name="G" color="#16285c">\1</font>', t)
    t = re.sub(r'\[([^\]]+)\]\(([^)]+)\)', r'\1', t)
    t = re.sub(r'(?<![\w*])\*([^*]+)\*(?![\w*])', r'\1', t)
    return t

# ---- 文字の図を「画面写真」にする ----
MONO = '/usr/share/fonts/opentype/noto/NotoSansMono-CJK-JP-Regular.otf'
def mono_font(px):
    for p, idx in ((MONO, 0), ('/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc', 0)):
        if os.path.exists(p):
            try: return ImageFont.truetype(p, px, index=idx)
            except Exception: pass
    return ImageFont.load_default()
def screen_image(lines, tmpdir, n):
    import unicodedata
    cw, ch = 9, 18; px = 15
    f = mono_font(px)
    cols = max(sum(2 if unicodedata.east_asian_width(c) in 'WF' else 1 for c in l) for l in lines) if lines else 10
    im = PILImage.new('RGB', (cols * cw + 24, len(lines) * ch + 24), (12, 20, 70))
    d = ImageDraw.Draw(im)
    for r, l in enumerate(lines):
        x = 12
        for c in l:
            w = 2 if unicodedata.east_asian_width(c) in 'WF' else 1
            d.text((x, 12 + r * ch), c, font=f, fill=(235, 238, 245))
            x += w * cw
    p = os.path.join(tmpdir, 'screen_%02d.png' % n); im.save(p)
    return p

class FitImage(Image):
    """段の下に入りきらないとき、残りの高さが 6 割以上なら縮めてその場に収める（丸ごと次の段へ送ると下が空く）。2026-11-21"""
    def wrap(self, availW, availH):
        w, h = self._fw, self._fh
        if h > availH >= h * 0.6:
            k = availH / h; self.drawWidth, self.drawHeight = w * k, h * k
        else:
            self.drawWidth, self.drawHeight = w, h
        return self.drawWidth, self.drawHeight

def pic(path, width, maxh=90 * mm):
    im = PILImage.open(path); w, h = im.size
    hh = width * h / w
    if hh > maxh: width = width * maxh / hh; hh = maxh   # 縦に長いものは段の高さに収める
    f = FitImage(path, width=width, height=hh); f._fw, f._fh = width, hh
    return f

def col_widths(rows, n):
    """列の幅を中身で決める（2026-11-22: 字数の比で分けていて、短い列が 1 字ずつ縦に折れた）。
    1 行に収まる幅（自然の幅）が公平な取り分より小さい列はその幅に、残りを長い列で自然の幅の比に分ける。
    どの列も、折れない語（英数字の続き・1 字）より狭くしない"""
    from reportlab.pdfbase.pdfmetrics import stringWidth
    fs, pad = S['cell'].fontSize, 7
    def plain(c): return re.sub(r'[`*]', '', c)
    nat = [max(stringWidth(plain(r[i]), 'G', fs) if i < len(r) else 0 for r in rows) + pad for i in range(n)]
    low = [max(max((stringWidth(w, 'G', fs) for w in re.findall(r'[!-~]+|.', plain(r[i]))), default=0) if i < len(r) else 0 for r in rows) + pad for i in range(n)]
    if sum(nat) <= COLW: return [w * COLW / sum(nat) for w in nat]
    cw = [None] * n; left = COLW
    while True:
        rest = [i for i in range(n) if cw[i] is None]
        fair = left / len(rest)
        fixed = [i for i in rest if nat[i] <= fair]
        if not fixed or len(fixed) == len(rest): break
        for i in fixed: cw[i] = nat[i]; left -= nat[i]
    rest = [i for i in range(n) if cw[i] is None]
    tot = sum(nat[i] for i in rest)
    for i in rest: cw[i] = max(low[i], left * nat[i] / tot)
    k = COLW / sum(cw)                     # 下限で広げた分を全体で詰める
    return [w * k for w in cw]

def table(rows):
    hdr = [Paragraph(inline(c), S['cellh']) for c in rows[0]]
    body = [[Paragraph(inline(c), S['cell']) for c in r] for r in rows[1:]]
    n = len(rows[0])
    cws = col_widths(rows, n)
    t = Table([hdr] + body, colWidths=cws, repeatRows=1)
    t.setStyle(TableStyle([('BACKGROUND', (0, 0), (-1, 0), NAVY), ('ROWBACKGROUNDS', (0, 1), (-1, -1), [colors.white, PAPER_TINT]),
                           ('LINEBELOW', (0, -1), (-1, -1), 0.6, NAVY), ('VALIGN', (0, 0), (-1, -1), 'TOP'),
                           ('LEFTPADDING', (0, 0), (-1, -1), 3), ('RIGHTPADDING', (0, 0), (-1, -1), 3),
                           ('TOPPADDING', (0, 0), (-1, -1), 2), ('BOTTOMPADDING', (0, 0), (-1, -1), 2)]))
    return t

def boxed(paras, width, bg=PAPER_TINT, border=NAVY, title=None):
    if title is not None:
        st = ParagraphStyle('bt', fontName='GB', fontSize=8, leading=11, textColor=colors.white, wordWrap='CJK')
        t = Table([[Paragraph(title, st)], [paras]], colWidths=[width])
        t.setStyle(TableStyle([('BACKGROUND', (0, 0), (-1, 0), NAVY), ('BACKGROUND', (0, 1), (-1, -1), bg),
                               ('BOX', (0, 0), (-1, -1), 0.8, border), ('LEFTPADDING', (0, 0), (-1, -1), 6), ('RIGHTPADDING', (0, 0), (-1, -1), 6),
                               ('TOPPADDING', (0, 0), (-1, -1), 4), ('BOTTOMPADDING', (0, 0), (-1, -1), 5)]))
        return t
    t = Table([[paras]], colWidths=[width])
    t.setStyle(TableStyle([('BACKGROUND', (0, 0), (-1, -1), bg), ('BOX', (0, 0), (-1, -1), 0.8, border),
                           ('LEFTPADDING', (0, 0), (-1, -1), 6), ('RIGHTPADDING', (0, 0), (-1, -1), 6),
                           ('TOPPADDING', (0, 0), (-1, -1), 5), ('BOTTOMPADDING', (0, 0), (-1, -1), 5)]))
    return t

def sec_band(text):
    t = Table([[Paragraph(inline(text), S['sech'])]], colWidths=[W - 2 * MX], rowHeights=[13 * mm])
    t.setStyle(TableStyle([('BACKGROUND', (0, 0), (-1, -1), NAVY), ('LINEBELOW', (0, 0), (-1, -1), 2.2, RED),
                           ('VALIGN', (0, 0), (-1, -1), 'MIDDLE'), ('LEFTPADDING', (0, 0), (-1, -1), 8)]))
    return t

def col_band(text):
    """段の幅の見出しの帯。「　――　」があれば、見出しと副題の 2 行に分ける（2026-11-21: 「――」が行頭禁則のぶら下がりで帯の外へ出て見切れた）"""
    st = ParagraphStyle('cb', fontName='GB', fontSize=11, leading=14.5, textColor=colors.white, wordWrap='CJK')
    st2 = ParagraphStyle('cb2', fontName='GB', fontSize=8.6, leading=11.5, textColor=colors.HexColor('#d8deef'), wordWrap='CJK')
    head, sep, sub = text.partition('　――　')
    cell = [Paragraph(inline(head), st)] + ([Paragraph(inline(sub), st2)] if sep else [])
    t = Table([[cell]], colWidths=[COLW])
    t.setStyle(TableStyle([('BACKGROUND', (0, 0), (-1, -1), NAVY), ('LINEBELOW', (0, 0), (-1, -1), 2, RED),
                           ('VALIGN', (0, 0), (-1, -1), 'MIDDLE'), ('LEFTPADDING', (0, 0), (-1, -1), 6),
                           ('TOPPADDING', (0, 0), (-1, -1), 5), ('BOTTOMPADDING', (0, 0), (-1, -1), 5)]))
    return t

def pdf_pages(src):
    """誌面のページを指す書き方を PDF 用に直す（記事の中身は変えない。2026-11-22: 第 1・2 号を第 3 号の組みに合わせる）。
    見出しの「p.N　」を外し「扉　――　」は「はじめに　――　」に、「本特集の構成」の表はページの列を外し、
    本文の「p.N」はその節の名前にする"""
    names = {}
    def head(m):
        n, t = m.group(1), m.group(2)
        if t.startswith('扉　――　'): t = 'はじめに　――　' + t[len('扉　――　'):]
        names[n] = t.split('　――　')[0]
        return '## ' + t
    src = re.sub(r'^## p\.(\d+)　(.*)$', head, src, flags=re.M)
    out = []; drop_col = False
    for l in src.split('\n'):
        if l.startswith('|'):
            cells = l.strip().strip('|').split('|')
            if cells[0].strip() == 'ページ': drop_col = True
            if drop_col and len(cells) > 1: l = '|' + '|'.join(cells[1:]) + '|'
        else: drop_col = False
        if not l.startswith('#'):
            l = re.sub(r'p\.(\d+)', lambda m: names.get(m.group(1), m.group(0)), l)
        out.append(l)
    return '\n'.join(out)

def build(md, out, serif, cover, head=None, foot=None):
    fonts(serif); styles()
    src = open(md, encoding='utf-8').read()
    src = re.sub(r'<!--.*?-->', '', src, flags=re.S)
    src = pdf_pages(src)
    base = os.path.dirname(os.path.abspath(md))
    tmp = tempfile.mkdtemp()
    lines = src.split('\n')
    title = next((l[2:] for l in lines if l.startswith('# ')), 'sgnano')
    kicker, _, rest = title.partition('　――　') if '　――　' in title else ('', '', title)
    kicker, _, main = kicker.partition('　') if '　' in kicker else (kicker, '', '')
    story = []
    # ---- 表紙 ----
    lead = []; i = 0
    while i < len(lines) and not lines[i].startswith('## '):
        if lines[i].startswith('> ') and not lead:
            while i < len(lines) and lines[i].startswith('>'):
                lead.append(lines[i][1:].strip()); i += 1
            continue
        i += 1
    story += [Spacer(1, 6 * mm), Paragraph('特集　' + inline(kicker.replace('特集', '').strip()), S['kicker']), Spacer(1, 3 * mm),
              Paragraph(inline(main or kicker), S['title']), Spacer(1, 4 * mm), Paragraph(inline(rest), S['sub']), Spacer(1, 6 * mm)]
    if cover: story += [pic(cover, W - 2 * MX), Spacer(1, 6 * mm)]
    story += [Paragraph('<br/>'.join(inline(x) for x in lead if x), S['lead'])]
    # ---- 本文: "## " ごとの区切り。最初の写真か画面写真は、帯の下に紙面の幅で大きく載せる ----
    secs = []; cur = None
    for l in lines[i:]:
        if l.startswith('## '): cur = [l]; secs.append(cur)
        elif cur is not None: cur.append(l)
    templates = []; FULL = W - 2 * MX
    def visual_of(sec):
        """最初の画像（とその直後の説明）か ``` の図を取り出す。返り値: (flowables, 高さ, 残りの行)"""
        for k, l in enumerate(sec):
            m = re.match(r'!\[([^\]]*)\]\(([^)]+)\)', l)
            if m:
                pth = os.path.normpath(os.path.join(base, m.group(2)))
                if not os.path.exists(pth): continue
                cap = None; j = k + 1
                while j < len(sec) and not sec[j].strip(): j += 1
                if j < len(sec) and re.match(r'^\*[^*].*\*$', sec[j].strip()): cap = sec[j].strip()
                rest = sec[:k] + sec[(j + 1) if cap else (k + 1):]
                return pth, cap, rest
            if l.startswith('```'):
                j = k + 1; code = []
                while j < len(sec) and not sec[j].startswith('```'): code.append(sec[j].rstrip()); j += 1
                pth = screen_image(code, tmp, len(os.listdir(tmp)))
                cap = None; m2 = j + 1
                while m2 < len(sec) and not sec[m2].strip(): m2 += 1
                if m2 < len(sec) and re.match(r'^\*[^*].*\*$', sec[m2].strip()): cap = sec[m2].strip()
                rest = sec[:k] + sec[(m2 + 1) if cap else (j + 1):]
                return pth, cap, rest
        return None, None, sec
    def body_flow(sec_lines):
        para = []; in_code = False; code = []; quote = []; tbl = []; out = []
        def flush_para():
            if para: out.append(Paragraph(inline(' '.join(para)), S['body'])); para.clear()
        def flush_quote():
            if quote:
                title = None; body = list(quote)
                if re.match(r'^\*\*[^*]+\*\*$', body[0]):   # 1 行目が太字だけなら囲みの題の帯にする
                    title = inline(body[0][2:-2]); body = body[1:]
                ps = [Paragraph(inline(q), S['box']) for q in body if q]   # 囲みは 1 行ずつ（項目・文の切れ目を見せる）
                if not ps: ps = [Paragraph(' ', S['box'])]
                out.append(Spacer(1, 3)); out.append(KeepTogether([boxed(ps, COLW, title=title)])); out.append(Spacer(1, 7)); quote.clear()   # 題だけが段の下に残らない
        def flush_tbl():
            if tbl:
                rows = [[c.strip() for c in r.strip().strip('|').split('|')] for r in tbl if not re.match(r'^\|[-:| ]+\|$', r.strip())]
                out.append(Spacer(1, 3)); out.append(table(rows)); out.append(Spacer(1, 3)); tbl.clear()
        for l in sec_lines:
            if in_code:
                if l.startswith('```'):
                    out.append(Spacer(1, 3)); out.append(pic(screen_image(code, tmp, len(os.listdir(tmp))), COLW)); code.clear(); in_code = False
                else: code.append(l.rstrip())
                continue
            if l.startswith('```'): flush_para(); flush_quote(); flush_tbl(); in_code = True; continue
            if l.startswith('|'): flush_para(); flush_quote(); tbl.append(l); continue
            else: flush_tbl()
            if l.startswith('>'): flush_para(); quote.append(l[1:].strip()); continue
            else: flush_quote()
            if l.strip() == '---' or l.startswith('# '): flush_para(); continue
            if l.startswith('### '): flush_para(); out.append(Paragraph('<font color="#c8102e">■</font> ' + inline(l[4:]), S['h3'])); continue
            m = re.match(r'!\[([^\]]*)\]\(([^)]+)\)', l)
            if m:
                flush_para(); pth = os.path.normpath(os.path.join(base, m.group(2)))
                if os.path.exists(pth): out += [Spacer(1, 3), pic(pth, COLW)]
                continue
            if re.match(r'^\*[^*].*\*$', l.strip()): flush_para(); out.append(Paragraph('▲' + inline(l.strip()), S['cap'])); continue
            if l.startswith('- '): flush_para(); out.append(Paragraph(inline(l[2:]).replace('◆', ''), S['li'], bulletText='■')); continue
            if not l.strip(): flush_para(); continue
            para.append(l.strip())
        flush_para(); flush_quote(); flush_tbl()
        return out
    # 見出しごとに頁を改めず、2 段組で続けて流す（2026-11-21: 頁を改めると右の段が丸ごと空いた）。見出しは段の幅の帯
    story += [NextPageTemplate('cont'), PageBreak()]
    for n, sec in enumerate(secs):
        # 見出しは帯と本文 2 行が入れば置く（45mm だと段の下が空きがちだった。2026-11-21）
        story += [CondPageBreak(22 * mm), Spacer(1, 7 if n else 0), col_band(sec[0][3:]), Spacer(1, 6)]
        story += body_flow(sec[1:])

    doc = BaseDocTemplate(out, pagesize=A4, title=title, author='sgnano magazine (Claude, AI agent)')
    def chrome(c, doc, cover=False):
        c.saveState()
        n = doc.page
        if not cover:
            c.setFillColor(NAVY); c.setFont('GB', 7.5)
            c.drawString(MX, H - 11 * mm, 'MONTHLY sgnano MAGAZINE')
            c.setFont('G', 7.5); c.setFillColor(INK)
            c.drawRightString(W - MX, H - 11 * mm, '特集　' + (kicker.replace('特集', '').strip() or '') + '　' + (head or main or ''))
            c.setStrokeColor(RED); c.setLineWidth(1.6); c.line(MX, H - 13 * mm, W - MX, H - 13 * mm)
            c.setStrokeColor(RULE); c.setLineWidth(0.3); c.line(MX, MBOT - 5 * mm, W - MX, MBOT - 5 * mm)
            c.setFont('GB', 9); c.setFillColor(NAVY)
            (c.drawRightString if n % 2 else c.drawString)((W - MX) if n % 2 else MX, MBOT - 10 * mm, str(n))
            c.setFont('G', 6.5); c.setFillColor(RULE)
            (c.drawString if n % 2 else c.drawRightString)(MX if n % 2 else (W - MX), MBOT - 10 * mm, foot or 'sgnano Alpha-2 Release Technology Preview 2026.11')
        else:
            c.setFillColor(NAVY); c.rect(0, H - 24 * mm, W, 24 * mm, fill=1, stroke=0)
            c.setFillColor(RED); c.rect(0, H - 25.5 * mm, W, 1.5 * mm, fill=1, stroke=0)
            c.setFillColor(colors.white); c.setFont('GB', 22); c.drawString(MX, H - 15 * mm, 'MONTHLY sgnano')
            c.setFont('G', 8); c.drawRightString(W - MX, H - 15 * mm, 'THE PERSONAL COMPUTER ON ONE RP2350B')
        c.restoreState()

    body_h = H - MTOP - MBOT
    cover_f = Frame(MX, MBOT, W - 2 * MX, H - 30 * mm - MBOT, id='cv', showBoundary=0)
    cont_frames = [Frame(MX, MBOT, COLW, body_h, id='d1', leftPadding=0, rightPadding=0),
                   Frame(MX + COLW + GAP, MBOT, COLW, body_h, id='d2', leftPadding=0, rightPadding=0)]
    tops = {}
    def colrule(c, doc):
        chrome(c, doc); c.saveState(); c.setStrokeColor(RULE); c.setLineWidth(0.3)
        c.line(MX + COLW + GAP / 2, MBOT, MX + COLW + GAP / 2, H - MTOP - 2); c.restoreState()
    tpls = [PageTemplate('cover', [cover_f], onPage=lambda c, d: chrome(c, d, True)), PageTemplate('cont', cont_frames, onPage=colrule)]
    for name, top_h in templates:
        tops[name] = top_h
        fr = [Frame(MX, H - MTOP - top_h, W - 2 * MX, top_h, id=name + 't', leftPadding=0, rightPadding=0, topPadding=0, bottomPadding=0),
              Frame(MX, MBOT, COLW, body_h - top_h, id=name + 'a', leftPadding=0, rightPadding=0),
              Frame(MX + COLW + GAP, MBOT, COLW, body_h - top_h, id=name + 'b', leftPadding=0, rightPadding=0)]
        tpls.append(PageTemplate(name, fr, onPage=colrule, autoNextPageTemplate='cont'))
    doc.addPageTemplates(tpls)
    doc.build(story)
    return doc.page

if __name__ == '__main__':
    ap = argparse.ArgumentParser(); ap.add_argument('md'); ap.add_argument('out')
    ap.add_argument('--serif', required=True); ap.add_argument('--cover'); ap.add_argument('--head'); ap.add_argument('--foot')
    a = ap.parse_args()
    n = build(a.md, a.out, a.serif, a.cover, a.head, a.foot)
    print('wrote %s (%d pages, kinsoku %s)' % (a.out, n, 'on' if KINSOKU else 'OFF'))
