/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 开关与放行的对外接口（模块文档 rk3588gpu-win/docs/d3d12/loading/policy/）。
 *
 * 判定的口径（判定次序、开关、拒绝名单的来源串）都在模块文档；D3D12 缺省
 * 打开，判定逻辑本体
 * 在 d3d12_policy.cpp，经 win32_umd_common 的纯逻辑头 UmdDeny.h、UmdSwitch.h
 * （只包含、不修改），
 * 本头文件只列 C 接口：
 * - d3d12_policy_decide：纯判定。输入"已读出的开关与名单原文"，输出结果，不
 *   做系统调用，供单测覆盖全部判定次序组合。
 * - d3d12_policy_gate：放行门。读环境变量与文件、判定、按 reference.md 的行
 *   格式记日志，返回是否放行。OpenAdapter12 在参数校验之后调用它。
 * 这两个头是 C++ 头（命名空间 d3d10umd_policy），判定逻辑只写一份，所以
 * 实现在一个 C++ 文件里、经这里的 extern "C" 接口给 C 的调用方与单测用。
 *
 * 文档：D12-LOAD-POL
 */

#ifndef D3D12_POLICY_H
#define D3D12_POLICY_H

#ifdef __cplusplus
extern "C" {
#endif

/* GetFileAttributesA 取不到属性（文件或目录不存在）时的返回值，与目录属性位。
 * 值取自 winnt.h 的同名常量，这里自持一份，头文件不引 windows.h（单测在电脑上
 * 单独编译）。 */
#define D3D12_POLICY_FILEATTR_INVALID 0xFFFFFFFFul
#define D3D12_POLICY_FILEATTR_DIRECTORY 0x00000010ul

/* 旧打开文件 rk_d3d12_on.txt 的固定路径。D3D12 已缺省打开，这个文件不再改变
 * 结论，只在存在时写一行说明（README"D3D12 开关"表）。 */
#define D3D12_POLICY_ON_FILE_PATH "C:\\rock5t\\rk_d3d12_on.txt"

/* 两处关闭文件：固定路径，以及 DLL 同目录的那一份（文件名，路径由放行门拼）。
 * 文件存在且不是目录即为关闭开关打开。 */
#define D3D12_POLICY_OFF_FILE_PATH "C:\\rock5t\\rk_d3d12_off.txt"
#define D3D12_POLICY_OFF_FILE_NAME "rk_d3d12_off.txt"

/* DLL 同目录那一处关闭文件写进原因串的路径。判定是纯函数，拿不到模块路径，
 * 用这个固定的写法。 */
#define D3D12_POLICY_OFF_DLL_LABEL "file <dll dir>\\rk_d3d12_off.txt"

/* 一次判定的输入：调用方（放行门或单测）已读出的开关与名单原文。文本没有时
 * 给 NULL；attrs 是 GetFileAttributesA 的返回值原样。末尾三项是缺省打开之后的
 * 判定输入，加在末尾以保持已有的位置初始化写法不变。 */
struct d3d12_policy_input {
   const char *process;         /* 本进程 exe 的文件名（basename） */
   const char *rk_d3d12;        /* 环境变量 RK_D3D12 的原文；没设给 NULL */
   unsigned long on_file_attrs; /* 旧打开文件 rk_d3d12_on.txt 的属性原样 */
   int kill_on;                 /* 总开关已开（D3D 用户态驱动的三处来源已读完） */
   const char *kill_where;      /* 总开关触发的那一处："env RK_UMD_OFF=1" 或 "file <路径>" */
   const char *deny_env;        /* RK_UMD_DENY 的原文 */
   const char *deny_file;       /* DLL 同目录 rk_umd_deny.txt 的原文 */
   const char *legacy_env;      /* RK_UMD_ALLOW 的原文（旧名单，只认 ! 条目） */
   const char *legacy_file;     /* DLL 同目录 rk_umd_allow.txt 的原文（旧名单） */
   unsigned long off_file_attrs; /* C:\rock5t\rk_d3d12_off.txt 的属性原样 */
   unsigned long off_dll_attrs;  /* DLL 同目录 rk_d3d12_off.txt 的属性原样 */
   const char *deny_table;       /* 驱动内建拒绝名单表的原文（空表给 ""） */
};

/* 判定结论。detail 是日志括号里的细节串：
 * - ACCEPT："d3d12 on: default"（D3D12 已缺省打开）；
 * - REFUSE_SWITCH：触发总开关的那一处（输入的 kill_where）；
 * - REFUSE_D3D12_OFF：命中的关闭来源："env RK_D3D12=0"、
 *   "file C:\rock5t\rk_d3d12_off.txt" 或 D3D12_POLICY_OFF_DLL_LABEL；
 * - REFUSE_DENYLIST：命中的来源串：驱动内建名单表为 "table"，共享四路与 D3D
 *   用户态驱动相同："env" / "file" / "legacy-env" / "legacy-file"
 *   （UmdDeny.h 的 DenySourceName）。 */
enum d3d12_policy_verdict {
   D3D12_POLICY_ACCEPT = 0,
   D3D12_POLICY_REFUSE_SWITCH,
   D3D12_POLICY_REFUSE_D3D12_OFF,
   D3D12_POLICY_REFUSE_DENYLIST,
};

struct d3d12_policy_result {
   enum d3d12_policy_verdict verdict;
   const char *detail;
};

/* 纯判定（README"判定次序"表的次序）：总开关 → D3D12 关闭开关 → 驱动内建名单
 * 表 → 共享拒绝名单四路 → 放行。不做系统调用、不读模块状态；名单的语法与四路
 * 先后归 UmdDeny.h 的 ScanList 与 EvaluateDeny。in->process 为 NULL 时按空名
 * 处理（只拦 `*` 与 `!*`）。 */
void
d3d12_policy_decide(const struct d3d12_policy_input *in,
                    struct d3d12_policy_result *out);

/* 放行门（每次 OpenAdapter12 重读，进程内不缓存结果）：读本进程名、RK_D3D12、
 * 三处关闭文件、旧打开文件、总开关三处、名单四路与驱动内建名单表，判定并按
 * reference.md 的行格式记日志（ACCEPT / REFUSE 各行每个原因只写第一次，名单
 * 文件行每个进程只报一次）。
 * 返回非 0 = 放行；拒绝时 OpenAdapter12 返回 E_FAIL，不访问回调表。 */
int
d3d12_policy_gate(void);

/* 以下一项只供单测（模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md），驱动
 * 代码不使用。 */

/* 单测的输入钩子：设了输入之后，放行门不读环境变量与文件（名单文件的那行
 * "denylist file …" 也随之不写——它是读文件一面的行），直接用这份输入判定与
 * 记日志；传 NULL 恢复读真实开关。只存指针，调用期间内容须保持有效；测试是
 * 单线程的，不加锁。 */
void
d3d12_policy_set_test_input(const struct d3d12_policy_input *in);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_POLICY_H */
