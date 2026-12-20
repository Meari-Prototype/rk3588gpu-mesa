# Copyright © 2026 Meari
# SPDX-License-Identifier: MIT
#
# 文档：D12-PVK-API
#
# 内部接口头的覆盖检查：panvk_d3d12.h 声明的每个内部入口（函数名以
# panvk_d3d12_internal_ 开头），要么装进 d3d12_panvk_api_test.c 与
# d3d12_panvk_api_test.cpp 两份 api 结构的初始化（两份用例因此在编译与链接期
# 核对它的签名与符号），要么列在下面的 NOT_IN_API 里并写明原因。头文件加了入口而
# 两处都没登记、名单里的名字已经装进 api 结构或已不在头文件里，本检查都失败。
# 这样"哪些入口没有装进 api 结构"只在这一处维护，文档与注释不另抄名单与个数。
#
# 用法：python -I d3d12_panvk_api_coverage.py <panvk_d3d12.h> <api_test.c>
#       <api_test.cpp>
# 末行 RESULT PASS，退出码非 0 表示失败。输出用英文。

import re
import sys

# 没有装进 api 结构的内部入口与原因。原因要说明为什么不能或不该取它的地址核对。
NOT_IN_API = {
    'panvk_d3d12_internal_queue_group_for_test':
        'static inline in the header: taking its address gives each test a '
        'local copy, so there is no external symbol for the link check',
}

NAME = re.compile(r'\bpanvk_d3d12_internal_\w+\b')
CALL = re.compile(r'\b(panvk_d3d12_internal_\w+)\s*\(')
# 文件作用域的声明或定义：一行从列 0 开始，可以带 static inline 与返回类型，
# 名字可以在返回类型的下一行（本头的常见写法），也可以与返回类型同行。
COLUMN0_DECL = re.compile(
    r'^(?:[A-Za-z_][\w \t\*]*?[ \t\*])?(panvk_d3d12_internal_\w+)\s*\(',
    re.MULTILINE)


def strip_comments_and_preprocessor(text):
    """去掉 /* */ 与 // 注释（保留换行，行号不变）、字符串字面量的内容与预处理行。"""
    out = []
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        if text.startswith('/*', i):
            end = text.find('*/', i + 2)
            end = n if end < 0 else end + 2
            out.append(re.sub(r'[^\n]', ' ', text[i:end]))
            i = end
        elif text.startswith('//', i):
            end = text.find('\n', i)
            end = n if end < 0 else end
            out.append(' ' * (end - i))
            i = end
        elif c == '"':
            j = i + 1
            while j < n and text[j] != '"':
                j += 2 if text[j] == '\\' else 1
            out.append('""' + ' ' * max(0, j - i - 1))
            i = j + 1
        else:
            out.append(c)
            i += 1
    lines = ''.join(out).split('\n')
    lines = ['' if l.lstrip().startswith('#') else l for l in lines]
    return '\n'.join(lines)


def header_entries(path):
    """返回 (入口集合, 失败信息列表)。两种独立的找法互相核对。"""
    with open(path, encoding='utf-8') as f:
        code = strip_comments_and_preprocessor(f.read())
    # extern "C" { ... } 只包住声明，不算一层作用域。
    code = re.sub(r'extern\s+""\s*\{', ' ', code)

    # 找法一：按花括号深度，文件作用域（深度 0）上 名字( 出现的地方是声明或
    # 定义；深度大于 0 的是 inline 函数体里的调用或结构里的成员。
    depth0 = []
    nested = []
    depth = 0
    for m in re.finditer(r'[{}]|\bpanvk_d3d12_internal_\w+\s*\(', code):
        tok = m.group(0)
        if tok == '{':
            depth += 1
        elif tok == '}':
            depth = max(0, depth - 1)
        else:
            name = CALL.match(tok).group(1)
            (depth0 if depth == 0 else nested).append(name)

    # 找法二：从列 0 开始的声明行（返回类型可在同一行或上一行）。
    column0 = COLUMN0_DECL.findall(code)

    problems = []
    if not depth0:
        problems.append(f'no panvk_d3d12_internal_ entry found in {path}')
    dups = sorted({n for n in depth0 if depth0.count(n) > 1})
    for name in dups:
        problems.append(f'{name} is declared more than once in {path}')
    if sorted(set(depth0)) != sorted(set(column0)) or \
       len(depth0) != len(column0):
        only_a = sorted(set(depth0) - set(column0))
        only_b = sorted(set(column0) - set(depth0))
        problems.append(
            f'self-check: file-scope parse found {len(depth0)} entries, '
            f'column-0 parse found {len(column0)}; only in the first: '
            f'{only_a}, only in the second: {only_b}')
    # 文件作用域之外的 名字( 只能是调用：必须调的是头文件里声明过的入口。
    for name in sorted(set(nested) - set(depth0)):
        problems.append(f'self-check: {name}( appears inside a body or '
                        f'struct but is not declared in {path}')
    return set(depth0), len(nested), problems


def api_entries(path):
    """api 结构初始化里取了地址的内部入口：从 "} api = {" 到其后的 "};"。"""
    with open(path, encoding='utf-8') as f:
        text = strip_comments_and_preprocessor(f.read())
    start = text.find('} api = {')
    if start < 0:
        return None
    end = text.find('};', start)
    if end < 0:
        return None
    return set(NAME.findall(text[start:end]))


def main(argv):
    if len(argv) != 4:
        print('usage: d3d12_panvk_api_coverage.py <panvk_d3d12.h> '
              '<api_test.c> <api_test.cpp>')
        return 2
    header, calls, problems = header_entries(argv[1])
    failures = 0
    for p in problems:
        print(f'FAIL {p}')
        failures += 1
    for name in sorted(set(NOT_IN_API) - header):
        print(f'FAIL {name} is listed in NOT_IN_API but not declared in '
              f'{argv[1]}')
        failures += 1
    for path in argv[2:]:
        api = api_entries(path)
        if api is None:
            print(f'FAIL {path}: no "}} api = {{ ... }};" initializer found')
            failures += 1
            continue
        for name in sorted(header - api - set(NOT_IN_API)):
            print(f'FAIL {path}: {name} is declared in the header but is '
                  f'neither in the api struct nor in NOT_IN_API')
            failures += 1
        for name in sorted(api & set(NOT_IN_API)):
            print(f'FAIL {path}: {name} is in the api struct; remove it from '
                  f'NOT_IN_API')
            failures += 1
        for name in sorted(api - header):
            print(f'FAIL {path}: {name} is in the api struct but not declared '
                  f'in the header')
            failures += 1
        print(f'  ok   {path}: {len(api & header)} entries in the api struct')
    print(f'  info header entries: {len(header)} (calls inside inline bodies: '
          f'{calls}), not in the api struct: {len(NOT_IN_API)}')
    for name in sorted(NOT_IN_API):
        print(f'  info not in api: {name} ({NOT_IN_API[name]})')
    print('RESULT PASS' if failures == 0 else f'RESULT FAIL ({failures})')
    return 0 if failures == 0 else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv))
