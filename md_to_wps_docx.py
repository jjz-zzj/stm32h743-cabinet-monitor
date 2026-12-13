# -*- coding: utf-8 -*-
"""
将 Markdown 学习笔记转换为 WPS 原生精排版 .docx 文档：
- 支持 WPS 左侧“章节导航窗格”大纲跳转（Heading 1 / Heading 2）
- 首页内置原生 Word 书签超链接目录（点击即可跳转，无需手动更新域）
- 表格、代码块、引用提示框全套高颜值排版
"""

import re
import docx
from docx import Document
from docx.shared import Pt, Inches, RGBColor
from docx.enum.text import WD_ALIGN_PARAGRAPH
from docx.enum.table import WD_TABLE_ALIGNMENT
from docx.oxml import OxmlElement, parse_xml
from docx.oxml.ns import qn, nsdecls

MD_PATH = r"F:\Embedded_Workspace\03_H743_Cabinet_Monitor\江协科技STM32入门教程_全套核心知识笔记.md"
DOCX_PATH = r"F:\Embedded_Workspace\03_H743_Cabinet_Monitor\江协科技STM32入门教程_全套核心知识笔记.docx"

_bookmark_id_counter = 10

def add_bookmark(paragraph, bookmark_name):
    """给段落添加 Word 原生书签"""
    global _bookmark_id_counter
    bid = str(_bookmark_id_counter)
    _bookmark_id_counter += 1
    bm_start = OxmlElement('w:bookmarkStart')
    bm_start.set(qn('w:id'), bid)
    bm_start.set(qn('w:name'), bookmark_name)
    bm_end = OxmlElement('w:bookmarkEnd')
    bm_end.set(qn('w:id'), bid)
    p = paragraph._p
    p.insert(0, bm_start)
    p.append(bm_end)

def add_internal_hyperlink(paragraph, anchor_name, text, bold=False, color_hex="0369A1", size=10.5):
    """向段落插入可点击跳转的内部书签超链接"""
    hyperlink = OxmlElement('w:hyperlink')
    hyperlink.set(qn('w:anchor'), anchor_name)

    new_run = OxmlElement('w:r')
    rPr = OxmlElement('w:rPr')

    c = OxmlElement('w:color')
    c.set(qn('w:val'), color_hex)
    rPr.append(c)

    u = OxmlElement('w:u')
    u.set(qn('w:val'), 'single')
    rPr.append(u)

    if bold:
        b = OxmlElement('w:b')
        rPr.append(b)

    sz = OxmlElement('w:sz')
    sz.set(qn('w:val'), str(int(size * 2)))
    rPr.append(sz)

    rFonts = OxmlElement('w:rFonts')
    rFonts.set(qn('w:ascii'), 'Microsoft YaHei')
    rFonts.set(qn('w:eastAsia'), 'Microsoft YaHei')
    rPr.append(rFonts)

    new_run.append(rPr)
    t = OxmlElement('w:t')
    t.text = text
    new_run.append(t)

    hyperlink.append(new_run)
    paragraph._p.append(hyperlink)

def set_paragraph_shading(paragraph, fill_hex):
    pPr = paragraph._p.get_or_add_pPr()
    shd = parse_xml(f'<w:shd {nsdecls("w")} w:fill="{fill_hex}"/>')
    pPr.append(shd)

def set_paragraph_left_border(paragraph, color_hex="0284C7", sz="18"):
    pPr = paragraph._p.get_or_add_pPr()
    pBdr = parse_xml(
        f'<w:pBdr {nsdecls("w")}>'
        f'  <w:left w:val="single" w:sz="{sz}" w:space="8" w:color="{color_hex}"/>'
        f'</w:pBdr>'
    )
    pPr.append(pBdr)

def set_cell_shading(cell, fill_hex):
    tcPr = cell._tc.get_or_add_tcPr()
    shd = parse_xml(f'<w:shd {nsdecls("w")} w:fill="{fill_hex}"/>')
    tcPr.append(shd)

def add_formatted_runs(p, text, base_size=10.5, base_color=RGBColor(30, 41, 59)):
    """解析行内 **粗体** 和 `代码`"""
    # 清理 Markdown 数学公式符号 $...$ 为更易读的文本
    text = text.replace('$$', '')
    tokens = re.split(r'(\*\*.*?\*\*|`.*?`)', text)
    for tok in tokens:
        if not tok:
            continue
        if tok.startswith('**') and tok.endswith('**'):
            r = p.add_run(tok[2:-2])
            r.bold = True
            r.font.name = 'Microsoft YaHei'
            r._element.rPr.rFonts.set(qn('w:eastAsia'), 'Microsoft YaHei')
            r.font.size = Pt(base_size)
            r.font.color.rgb = RGBColor(15, 23, 42)
        elif tok.startswith('`') and tok.endswith('`'):
            r = p.add_run(tok[1:-1])
            r.font.name = 'Consolas'
            r._element.rPr.rFonts.set(qn('w:eastAsia'), 'Microsoft YaHei')
            r.font.size = Pt(base_size - 0.5)
            r.font.color.rgb = RGBColor(180, 35, 85)
        else:
            r = p.add_run(tok)
            r.font.name = 'Microsoft YaHei'
            r._element.rPr.rFonts.set(qn('w:eastAsia'), 'Microsoft YaHei')
            r.font.size = Pt(base_size)
            r.font.color.rgb = base_color

def main():
    with open(MD_PATH, 'r', encoding='utf-8') as f:
        lines = f.read().splitlines()

    doc = Document()

    # 页面边距设置
    for section in doc.sections:
        section.top_margin = Inches(0.75)
        section.bottom_margin = Inches(0.75)
        section.left_margin = Inches(0.8)
        section.right_margin = Inches(0.8)

    # 配置全局正文样式
    normal_style = doc.styles['Normal']
    normal_style.font.name = 'Microsoft YaHei'
    normal_style._element.rPr.rFonts.set(qn('w:eastAsia'), 'Microsoft YaHei')
    normal_style.font.size = Pt(10.5)
    normal_style.font.color.rgb = RGBColor(30, 41, 59)

    # 先扫描出所有一二级标题以构建可跳转目录
    headings = []
    anchor_map = {}
    idx = 0
    for line in lines:
        if line.startswith('## ') and '课程目录' not in line:
            title = re.sub(r'\s*\[⬆.*?\]\(.*?\)', '', line[3:]).strip()
            bid = f'bm_h_{idx}'
            idx += 1
            headings.append((1, title, bid))
            anchor_map[title] = bid
        elif line.startswith('### '):
            title = line[4:].strip()
            bid = f'bm_h_{idx}'
            idx += 1
            headings.append((2, title, bid))
            anchor_map[title] = bid

    # 1. 文档主标题
    title_p = doc.add_paragraph()
    title_p.alignment = WD_ALIGN_PARAGRAPH.CENTER
    title_p.paragraph_format.space_after = Pt(6)
    tr = title_p.add_run("江协科技《STM32入门教程-2023版》全套详细学习笔记")
    tr.bold = True
    tr.font.name = 'Microsoft YaHei'
    tr._element.rPr.rFonts.set(qn('w:eastAsia'), 'Microsoft YaHei')
    tr.font.size = Pt(18)
    tr.font.color.rgb = RGBColor(3, 105, 161)

    sub_p = doc.add_paragraph()
    sub_p.alignment = WD_ALIGN_PARAGRAPH.CENTER
    sub_p.paragraph_format.space_after = Pt(12)
    sr = sub_p.add_run("B站 BV1th411z7sn (50集全) · 硬件框图原理 + 标准库/HAL库对照 + 时序代码 + 面试避坑")
    sr.font.size = Pt(9.5)
    sr.font.color.rgb = RGBColor(100, 116, 139)

    # 2. 渲染可点击跳转目录（原生书签超链接）
    toc_h = doc.add_heading("📑 课程目录（按住 Ctrl + 点击任意标题即可跳转，或打开 WPS 左侧「章节导航」）", level=1)
    toc_h.runs[0].font.name = 'Microsoft YaHei'
    toc_h.runs[0]._element.rPr.rFonts.set(qn('w:eastAsia'), 'Microsoft YaHei')
    toc_h.runs[0].font.size = Pt(13)
    toc_h.runs[0].font.color.rgb = RGBColor(3, 105, 161)
    add_bookmark(toc_h, "bm_toc")

    for level, title, bid in headings:
        tp = doc.add_paragraph()
        tp.paragraph_format.space_before = Pt(1 if level == 2 else 3)
        tp.paragraph_format.space_after = Pt(1)
        tp.paragraph_format.left_indent = Inches(0.25 if level == 2 else 0.0)
        prefix = "▪ " if level == 2 else "▶ "
        r_pre = tp.add_run(prefix)
        r_pre.font.size = Pt(10 if level == 2 else 10.5)
        r_pre.font.color.rgb = RGBColor(100, 116, 139)
        add_internal_hyperlink(
            tp, bid, title,
            bold=(level == 1),
            color_hex=("0369A1" if level == 1 else "334155"),
            size=(10.5 if level == 1 else 9.8)
        )

    doc.add_page_break()

    # 3. 逐行解析 Markdown 正文并写入 docx
    i = 0
    in_toc_skip = False
    while i < len(lines):
        line = lines[i]

        # 跳过原 Markdown 顶部标题和原静态 TOC
        if i < 6 or line.startswith('<a id="toc">'):
            if line.startswith('<a id="toc">'):
                in_toc_skip = True
            i += 1
            continue
        if in_toc_skip:
            if line.startswith('<a id="part1">'):
                in_toc_skip = False
            else:
                i += 1
                continue

        # 忽略纯 HTML 锚点行和分割线
        if line.strip().startswith('<a id=') or line.strip() == '---':
            i += 1
            continue

        # 代码块 ```
        if line.strip().startswith('```'):
            code_lines = []
            i += 1
            while i < len(lines) and not lines[i].strip().startswith('```'):
                code_lines.append(lines[i])
                i += 1
            code_p = doc.add_paragraph()
            code_p.paragraph_format.space_before = Pt(4)
            code_p.paragraph_format.space_after = Pt(6)
            code_p.paragraph_format.left_indent = Inches(0.15)
            code_p.paragraph_format.right_indent = Inches(0.15)
            set_paragraph_shading(code_p, "F1F5F9")
            set_paragraph_left_border(code_p, "64748B", "12")
            cr = code_p.add_run('\n'.join(code_lines))
            cr.font.name = 'Consolas'
            cr._element.rPr.rFonts.set(qn('w:eastAsia'), 'Microsoft YaHei')
            cr.font.size = Pt(9)
            cr.font.color.rgb = RGBColor(15, 23, 42)
            i += 1
            continue

        # 表格 | ... |
        if line.strip().startswith('|'):
            table_lines = []
            while i < len(lines) and lines[i].strip().startswith('|'):
                table_lines.append(lines[i].strip())
                i += 1
            rows = []
            for tl in table_lines:
                # 跳过 | :--- | :--- | 分隔行
                if re.match(r'^\|[\s:\-\|]+\|$', tl):
                    continue
                cells = [c.strip() for c in tl.strip('|').split('|')]
                rows.append(cells)
            if rows:
                cols = max(len(r) for r in rows)
                tbl = doc.add_table(rows=len(rows), cols=cols)
                tbl.style = 'Table Grid'
                tbl.alignment = WD_TABLE_ALIGNMENT.CENTER
                for r_idx, r_data in enumerate(rows):
                    for c_idx in range(cols):
                        cell_txt = r_data[c_idx] if c_idx < len(r_data) else ""
                        cell_txt = cell_txt.replace('<br>', '\n')
                        cell = tbl.cell(r_idx, c_idx)
                        p = cell.paragraphs[0]
                        p.paragraph_format.space_before = Pt(2)
                        p.paragraph_format.space_after = Pt(2)
                        if r_idx == 0:
                            set_cell_shading(cell, "E0F2FE")
                            add_formatted_runs(p, f"**{cell_txt}**", base_size=9.5, base_color=RGBColor(3, 105, 161))
                        else:
                            add_formatted_runs(p, cell_txt, base_size=9.2)
            sp = doc.add_paragraph()
            sp.paragraph_format.space_before = Pt(0)
            sp.paragraph_format.space_after = Pt(4)
            continue

        # 一级大章标题 ##
        if line.startswith('## '):
            clean_t = re.sub(r'\s*\[⬆.*?\]\(.*?\)', '', line[3:]).strip()
            h = doc.add_heading(clean_t, level=1)
            h.paragraph_format.space_before = Pt(12)
            h.paragraph_format.space_after = Pt(4)
            h.runs[0].font.name = 'Microsoft YaHei'
            h.runs[0]._element.rPr.rFonts.set(qn('w:eastAsia'), 'Microsoft YaHei')
            h.runs[0].font.size = Pt(13.5)
            h.runs[0].font.color.rgb = RGBColor(3, 105, 161)
            if clean_t in anchor_map:
                add_bookmark(h, anchor_map[clean_t])
            r_sp = h.add_run("   ")
            add_internal_hyperlink(h, "bm_toc", "[返回目录]", bold=False, color_hex="64748B", size=9)
            i += 1
            continue

        # 二级小节标题 ###
        if line.startswith('### '):
            clean_t = line[4:].strip()
            h = doc.add_heading(clean_t, level=2)
            h.paragraph_format.space_before = Pt(8)
            h.paragraph_format.space_after = Pt(3)
            h.runs[0].font.name = 'Microsoft YaHei'
            h.runs[0]._element.rPr.rFonts.set(qn('w:eastAsia'), 'Microsoft YaHei')
            h.runs[0].font.size = Pt(11.5)
            h.runs[0].font.color.rgb = RGBColor(15, 23, 42)
            if clean_t in anchor_map:
                add_bookmark(h, anchor_map[clean_t])
            i += 1
            continue

        # 引用块 >
        if line.strip().startswith('>'):
            q_txt = line.strip().lstrip('>').strip()
            qp = doc.add_paragraph()
            qp.paragraph_format.space_before = Pt(3)
            qp.paragraph_format.space_after = Pt(4)
            qp.paragraph_format.left_indent = Inches(0.15)
            set_paragraph_shading(qp, "F0F9FF")
            set_paragraph_left_border(qp, "0284C7", "16")
            add_formatted_runs(qp, q_txt, base_size=9.8, base_color=RGBColor(12, 74, 110))
            i += 1
            continue

        # 数学块 $$ ... $$
        if line.strip().startswith('$$'):
            math_txt = line.strip().strip('$').strip()
            mp = doc.add_paragraph()
            mp.alignment = WD_ALIGN_PARAGRAPH.CENTER
            mp.paragraph_format.space_before = Pt(3)
            mp.paragraph_format.space_after = Pt(4)
            mr = mp.add_run(math_txt)
            mr.font.name = 'Cambria Math'
            mr.font.size = Pt(10.5)
            mr.font.color.rgb = RGBColor(3, 105, 161)
            i += 1
            continue

        # 普通列表或正文
        stripped = line.strip()
        if not stripped:
            i += 1
            continue

        # 判断缩进列表
        if re.match(r'^(\s*[-*]|\s*\d+\.)\s+', line):
            leading_spaces = len(line) - len(line.lstrip())
            p = doc.add_paragraph()
            p.paragraph_format.left_indent = Inches(0.2 + (0.2 if leading_spaces >= 2 else 0))
            p.paragraph_format.space_before = Pt(1.5)
            p.paragraph_format.space_after = Pt(2)
            clean_line = re.sub(r'^\s*[-*]\s+', '• ', line)
            add_formatted_runs(p, clean_line.strip(), base_size=10.2)
        else:
            p = doc.add_paragraph()
            p.paragraph_format.space_before = Pt(2)
            p.paragraph_format.space_after = Pt(3)
            add_formatted_runs(p, stripped, base_size=10.2)

        i += 1

    doc.save(DOCX_PATH)
    print(f"Successfully generated WPS DOCX: {DOCX_PATH}")

if __name__ == '__main__':
    main()
