# Copyright © 2026 Meari
# SPDX-License-Identifier: MIT
# 文档：VID-D11V-RGA
"""由参考脚本的输出生成 RGA3 写表库单测的向量数据头。

输入是参考脚本 `rga3_lib_ref.py` 的输出文件，取其中两节：

- 第 6 节：七份请求（J1～J7）的完整写表，每张 48 条，每行"偏移、标志、值、
  寄存器名"。偏移从 0x100 升序到 0x1BC。
- 第 7 节：以 J1 为底的 26 个核对用例，每行"说明 -> 原因短词 字段名"，通过的
  三例写"-> OK"。

输出是 `rga3_vectors_data.h`，内容只有数据，不含断言：七张写表与 26 个核对用例
的期望值。用例的请求写在 `rga3_build_test.c` 里，按同一顺序排列；本脚本不改写
说明文字，单测失败时照抄输入里的说法，便于与参考脚本的输出对照。

输入文件不属于本仓库，重新生成时用 `--input` 指向它；不写临时文件。

用法：

  python -I rga3_vectors_import.py --input <rga3_lib_ref.out.txt> \
      --output rga3_vectors_data.h

  --check 只比较生成的内容与输出文件是否相同：相同退出 0，不同退出 1。

依据：参考脚本的输出不是本项目的代码，生成的头文件里写明生成命令与输入文件的
SHA-256，重新生成后逐字节可比。
"""

import argparse
import hashlib
import os
import re
import sys

TABLE_COUNT = 7
ENTRY_COUNT = 48
VERDICT_COUNT = 26
CMD_REG_FIRST = 0x100
CMD_REG_STRIDE = 4

# 第 6 节的行：两个空格、偏移、标志、值、两个空格、寄存器名。
ENTRY_RE = re.compile(r'^  0x([0-9A-F]{3}) ([01]) 0x([0-9A-F]{8})  (\S+)\s*$')
# 第 7 节的行以"箭头、结果"结尾；说明里也可能有箭头（例如"1920 -> 240"），
# 因此从右边切一次。
VERDICT_SEP = ' -> '


def fail(message):
    sys.stderr.write('rga3_vectors_import: %s\n' % message)
    sys.exit(2)


def read_lines(path):
    with open(path, 'r', encoding='utf-8') as f:
        return f.read().splitlines()


def parse(lines):
    tables = []
    verdicts = []
    section = 0
    for line in lines:
        if line.startswith('== 6.'):
            section = 6
            continue
        if line.startswith('== 7.'):
            section = 7
            continue
        if line.startswith('== '):
            section = 0
            continue
        if section == 6:
            if line.startswith('-- '):
                tables.append({'name': line[3:].strip(), 'entries': []})
                continue
            if not line.strip():
                continue
            m = ENTRY_RE.match(line)
            if m is None:
                fail('第 6 节的行读不懂：%r' % line)
            tables[-1]['entries'].append(
                (int(m.group(1), 16), int(m.group(2)), int(m.group(3), 16),
                 m.group(4)))
        elif section == 7:
            if not line.strip():
                continue
            if VERDICT_SEP not in line:
                fail('第 7 节的行没有箭头：%r' % line)
            desc, result = line.rsplit(VERDICT_SEP, 1)
            desc = desc.strip()
            result = result.strip()
            if result == 'OK':
                verdicts.append((desc, 'ok', ''))
            else:
                parts = result.split()
                if len(parts) != 2:
                    fail('第 7 节的结果不是"短词 字段名"：%r' % line)
                verdicts.append((desc, parts[0], parts[1]))

    if len(tables) != TABLE_COUNT:
        fail('第 6 节的写表有 %d 张，期望 %d 张' % (len(tables), TABLE_COUNT))
    for t in tables:
        if len(t['entries']) != ENTRY_COUNT:
            fail('写表 %r 有 %d 条，期望 %d 条'
                 % (t['name'], len(t['entries']), ENTRY_COUNT))
        for i, (offset, flags, _value, _name) in enumerate(t['entries']):
            expect = CMD_REG_FIRST + i * CMD_REG_STRIDE
            if offset != expect:
                fail('写表 %r 的第 %d 条偏移是 0x%03X，期望 0x%03X'
                     % (t['name'], i, offset, expect))
    if len(verdicts) != VERDICT_COUNT:
        fail('第 7 节的用例有 %d 个，期望 %d 个'
             % (len(verdicts), VERDICT_COUNT))
    return tables, verdicts


def c_string(text):
    return '"' + text.replace('\\', '\\\\').replace('"', '\\"') + '"'


def emit(path, tables, verdicts, digest):
    out = []
    out.append('/*')
    out.append(' * Copyright © 2026 Meari')
    out.append(' * SPDX-License-Identifier: MIT')
    out.append(' */')
    out.append('')
    out.append('/*')
    out.append(' * RGA3 写表库单测的向量数据。由 rga3_vectors_import.py 生成，'
               '不手工修改。')
    out.append(' *')
    out.append(' * 生成命令（在 mesa 源树根运行；加 --check 只比较不写文件）：')
    out.append(' *   python -I src/rockchip/rga3/rga3_vectors_import.py \\')
    out.append(' *       --input rga3_lib_ref.out.txt \\')
    out.append(' *       --output src/rockchip/rga3/rga3_vectors_data.h')
    out.append(' *')
    out.append(' * 输入文件的 SHA-256：%s' % digest)
    out.append(' *')
    out.append(' * 两组数据的来源是参考脚本的第 6、7 节：七张完整写表（J1～J7）的')
    out.append(' * 每条偏移、标志与值，26 个核对用例的原因短词与字段名。求值不在这里')
    out.append(' * 进行，单测只比较。')
    out.append(' */')
    out.append('#pragma once')
    out.append('')
    out.append('#include <stdint.h>')
    out.append('')
    out.append('#define RGA3_VECTOR_TABLE_COUNT %du' % TABLE_COUNT)
    out.append('#define RGA3_VECTOR_ENTRY_COUNT %du' % ENTRY_COUNT)
    out.append('#define RGA3_VECTOR_VERDICT_COUNT %du' % VERDICT_COUNT)
    out.append('')
    out.append('/* 一条写表条目：寄存器偏移、地址标志、32 位取值。寄存器名只作')
    out.append(' * 注释，单测按偏移核对。 */')
    out.append('struct rga3_vector_entry {')
    out.append('   uint32_t offset;')
    out.append('   uint32_t flags;')
    out.append('   uint32_t value;')
    out.append('};')
    out.append('')
    out.append('struct rga3_vector_table {')
    out.append('   const char *name;')
    out.append('   struct rga3_vector_entry entries[RGA3_VECTOR_ENTRY_COUNT];')
    out.append('};')
    out.append('')
    out.append('static const struct rga3_vector_table')
    out.append('   rga3_vector_tables[RGA3_VECTOR_TABLE_COUNT] = {')
    for t in tables:
        out.append('   { .name = %s,' % c_string(t['name']))
        out.append('     .entries = {')
        for offset, flags, value, name in t['entries']:
            out.append('        { 0x%03Xu, %du, 0x%08Xu },   /* %s */'
                       % (offset, flags, value, name))
        out.append('     } },')
    out.append('};')
    out.append('')
    out.append('/* 一个核对用例：说明（与输入相同）、原因短词（通过与拒绝都用短词）、')
    out.append(' * 字段名（通过时为空串）。 */')
    out.append('struct rga3_vector_verdict {')
    out.append('   const char *name;')
    out.append('   const char *reason;')
    out.append('   const char *field;')
    out.append('};')
    out.append('')
    out.append('static const struct rga3_vector_verdict')
    out.append('   rga3_vector_verdicts[RGA3_VECTOR_VERDICT_COUNT] = {')
    for name, reason, field in verdicts:
        out.append('   { %s, %s, %s },' % (c_string(name), c_string(reason),
                                           c_string(field)))
    out.append('};')
    out.append('')
    return '\n'.join(out)


def main():
    parser = argparse.ArgumentParser(
        description='由参考脚本的输出生成 RGA3 写表库单测的向量数据头')
    parser.add_argument('--input', required=True, help='参考脚本的输出文件')
    parser.add_argument('--output', required=True, help='生成的头文件')
    parser.add_argument('--check', action='store_true',
                        help='只比较，不写文件')
    args = parser.parse_args()

    with open(args.input, 'rb') as f:
        digest = hashlib.sha256(f.read()).hexdigest()
    tables, verdicts = parse(read_lines(args.input))
    text = emit(args.input, tables, verdicts, digest)

    if args.check:
        if not os.path.isfile(args.output):
            sys.stderr.write('rga3_vectors_import: %s 不存在\n' % args.output)
            return 1
        with open(args.output, 'r', encoding='utf-8') as f:
            if f.read() != text:
                sys.stderr.write('rga3_vectors_import: %s 与生成的内容不同\n'
                                 % args.output)
                return 1
        print('rga3_vectors_import: %s 与生成的内容相同' % args.output)
        return 0

    with open(args.output, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)
    print('rga3_vectors_import: 写出 %s（%d 张写表、%d 个核对用例）'
          % (args.output, len(tables), len(verdicts)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
