#!/usr/bin/env python3
"""更新界面翻译表 assets/i18n/<语言代码>.json(中文原文 → 译文，"@name" 是语言自己的名字)。

一个文件就是一种语言，程序自动列进「设置 → 常规 → 语言」，不用改代码。
用 Qt 的 lupdate 从 src/ 里找出所有 tr("…") 文字(相邻的字符串字面量会拼好、转义会解开，
跟程序运行时 tr() 拿到的原文一样)，合进翻译表：新出现的加进去、值留空(界面上显示中文)，
源码里已经没有的删掉，已经翻好的不动。最后列出还没翻的条数。

    tools/i18n.py                   更新所有翻译表
    tools/i18n.py --missing en      只列出 en 还没翻的原文，不改文件
    tools/i18n.py --new ja 日本語    新建一种语言(全部留空，之后逐条填)
"""
import json
import os
import subprocess
import sys
import tempfile
import glob
import xml.etree.ElementTree as ET

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FOLDER = os.path.join(ROOT, 'assets', 'i18n')
NAME_KEY = '@name'


def find_lupdate():
    for path in ('/opt/velix-qt/bin/lupdate6', '/opt/velix-qt/bin/lupdate'):
        if os.path.exists(path):
            return path
    return 'lupdate'


def sources():
    with tempfile.TemporaryDirectory() as tmp:
        ts = os.path.join(tmp, 'velix.ts')
        subprocess.run([find_lupdate(), os.path.join(ROOT, 'src'), '-ts', ts, '-silent'],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        found = []
        for node in ET.parse(ts).getroot().iter('source'):
            # 控制字符(比如末尾的 \r)lupdate 写成 <byte value="xd"/>，要拼回去
            text = node.text or ''
            for child in node:
                if child.tag == 'byte':
                    text += chr(int(child.get('value').lstrip('x'), 16))
                text += child.tail or ''
            if text and text not in found:
                found.append(text)
        return found


def update(path, texts, name=None):
    try:
        with open(path, encoding='utf-8') as f:
            table = json.load(f)
    except FileNotFoundError:
        table = {}
    merged = {NAME_KEY: name or table.get(NAME_KEY, '')}
    merged.update({t: table.get(t, '') for t in sorted(texts)})
    with open(path, 'w', encoding='utf-8') as f:
        json.dump(merged, f, ensure_ascii=False, indent=1)
        f.write('\n')
    missing = sum(1 for t in texts if not merged[t])
    print(f'{os.path.basename(path)}：{len(texts)} 条，没翻的 {missing} 条')


def main():
    texts = sources()
    args = sys.argv[1:]
    if args[:1] == ['--missing']:
        with open(os.path.join(FOLDER, args[1] + '.json'), encoding='utf-8') as f:
            table = json.load(f)
        for text in texts:
            if not table.get(text):
                print(json.dumps(text, ensure_ascii=False))
        return
    if args[:1] == ['--new']:
        update(os.path.join(FOLDER, args[1] + '.json'), texts, args[2])
        return
    for path in sorted(glob.glob(os.path.join(FOLDER, '*.json'))):
        update(path, texts)


if __name__ == '__main__':
    main()
