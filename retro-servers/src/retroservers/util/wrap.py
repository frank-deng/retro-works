"""按中文排版习惯（避头尾）做等宽折行。

- 宽度按显示列算：东亚宽字符（W/F/A）2 列，其余 1 列
- 行首禁则（避头）：句读、闭括号、闭引号等不能出现在行首
- 行尾禁则（避尾）：开括号、开引号、货币符号等不能出现在行尾
- 连续 ASCII 非空格串（英文单词、数字、URL）视为不可断单元
- 单个不可断单元超过宽度时只能硬切（如超长 URL）
"""

import unicodedata

NO_LINE_START=set('，。、；：？！）〕］｝〉》」』】〗”’…—～·％‰℃°,.;:?!)]}>')
NO_LINE_END=set('（〔［｛〈《「『【〖“‘([{<￥$')


def char_width(ch):
    if unicodedata.east_asian_width(ch) in ('W','F','A'):
        return 2
    return 1


def display_width(text):
    return sum(char_width(ch) for ch in text)


def _is_ascii_graph(ch):
    return 0x21<=ord(ch)<=0x7e


def _units(line):
    """把一行拆成原子：ASCII 连续非空串整体一个，其它逐字符，空格标成 None。"""
    units=[]
    i=0
    n=len(line)
    while i<n:
        ch=line[i]
        if ch in ' \t':
            units.append(None)
            i+=1
            continue
        if _is_ascii_graph(ch):
            j=i
            while j<n and _is_ascii_graph(line[j]):
                j+=1
            units.append(line[i:j])
            i=j
        else:
            units.append(ch)
            i+=1
    return units


def _must_join(prev,cur):
    return cur[0] in NO_LINE_START or prev[-1] in NO_LINE_END


def _clusters(line):
    """按避头尾规则把原子黏成不可断簇，返回 [(text, space_before)]。"""
    clusters=[]
    pending_space=False
    for unit in _units(line):
        if unit is None:
            pending_space=True
            continue
        if clusters and _must_join(clusters[-1][0],unit):
            clusters[-1][0]+=unit
        else:
            clusters.append([unit,pending_space])
        pending_space=False
    return clusters


def _hard_split(text,width):
    out=[]
    cur=''
    curw=0
    for ch in text:
        cw=char_width(ch)
        if cur and curw+cw>width:
            out.append(cur)
            cur=''
            curw=0
        cur+=ch
        curw+=cw
    if cur:
        out.append(cur)
    return out


def wrap_line(line,width):
    if width<=0 or display_width(line)<=width:
        return line
    lines=[]
    cur=''
    curw=0
    for text,space_before in _clusters(line):
        w=display_width(text)
        if cur and curw+(1 if space_before else 0)+w>width:
            lines.append(cur)
            cur=''
            curw=0
        if not cur and w>width:
            pieces=_hard_split(text,width)
            lines.extend(pieces[:-1])
            cur=pieces[-1]
            curw=display_width(cur)
            continue
        if cur and space_before:
            cur+=' '
            curw+=1
        cur+=text
        curw+=w
    if cur:
        lines.append(cur)
    return '\n'.join(lines)


def wrap_text(text,width=76):
    """把 text 的每一行折到 width 列以内；width<=0 原样返回。"""
    if width<=0:
        return text
    return '\n'.join(wrap_line(line,width) for line in text.split('\n'))
