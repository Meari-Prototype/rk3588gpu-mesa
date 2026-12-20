/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * ShaderSM5_test.c -- 着色器模型 5.0 翻译链的单测入口。
 *
 * 本文件与 ShaderTGSI_test.c 共用 ShaderTestHarness.c 的假屏与整链：
 * D3D 字节码 → Shader_tgsi_translate → TGSI → tgsi_to_nir →
 * nir_validate_shader → panfrost v10 编译。
 *
 * 用例：
 *   1. 一条内联的 SM4 顶点着色器，证明抽出的整链能独立运行通过。
 *   2. 操作码表：把 SDK 头里 0 到表尾的每个操作码值各解析一遍，核对认识、
 *      第二部分的项双精度调试指令按类别回错、表外值回错、只记第一个原因。
 *   3. 解析到末尾：ShaderSM5_corpus.h 的每条语料逐条运行到 Shader_parse_opcode
 *      返回 false，核对游标停在末尾。解析原因为空的是干净解析；非空时必须
 *      是期望表里按计划非通过的那条语料，且原因写明不认识的指令。只解析，
 *      不翻译。
 *   4. 操作数与声明字段：按 WDK 头把操作数类型、资源维度、资源返回类型、
 *      UAV 标志的每个值各输入一遍（含未定义与保留值），再核 SM5 声明的
 *      专用字段与扩展操作码记号。
 *   5. 整链：每条语料起一个子进程运行整链，按期望表核对。中止时进程退出码 3，
 *      断言消息留在日志里。
 *   6. 程序类型放行：外壳与域着色器 4.0 回错，cs_4_0 与 cs_4_1 放行，cs 4.2 回错；
 *      解析失败的原因并进翻译器的失败原因，函数返回后仍可读。
 *   7. 位运算组：countbits、bfrev、firstbit_hi/lo/shi、ubfe、ibfe、
 *      bfi、swapc、uaddc、usubb 的常量折叠值，含位宽 0、偏移 ≥32、负数。
 *   8. 类型转换、rcp 与 msad：f16tof32、f32tof16 的位级结果
 *      （次正规、Inf、NaN、向零舍入）、rcp 的 0/负数/无穷、msad 的 4 组
 *      和与参考字节掩码；双精度与 abort、debug_break 逐条核回错原因带
 *      操作码名与编号。
 *   9. 计算阶段：dcl_thread_group 进 nir->info.workgroup_size；
 *      四个线程编号进 NIR 的系统值并从 panfrost 编过；sync 的 16 种标志
 *      组合逐条核屏障的执行范围、内存范围与内存类别；线程组上限与
 *      计算阶段非法输入回错。线程编号与 sync 用手写 token 流，理由见
 *      run_cs_tests 上方。
 *  10. 组内共享内存：原始与结构化声明、g# 的读、写、原子（带与
 *      不带返回值）、32 KiB 总量上限与槽位上限；核 NIR 的 load_shared、
 *      store_shared、shared_atomic、shared_atomic_swap、常量偏移与
 *      nir->info.shared_size，并从 panfrost 编过。
 *  11. 可读写资源的声明与读取：语料 ps_uav_read 的 ld_uav_typed、
 *      ps_uav_raw_read 的 ld_raw/ld_structured/bufinfo、vs_buffers 的缓冲
 *      采样视图 txf、vs_bufinfo 的缓冲 SRV bufinfo 换算；手写用例核步长 8
 *      与 yzwx 的取数字下标、glc 与计数标志，
 *      以及 VS 读 UAV、未声明与越界槽位、坏步长、类型不匹配、bufinfo 用在纹
 *      理 UAV 上的回错。
 *  12. 可读写资源的写入：语料 ps_uav_write、cs_rwtexture 的有类型
 *      写入，cs_raw_buffer 的原始写入，cs_thread_ids、cs_numthreads1024、
 *      cs_groupshared、cs_tgsm_32k 的结构化写入；核 NIR 的 image_store 条数、
 *      槽位、格式、维度、分量数与字下标，写掩码逐字拆分，以及写 t#、种类
 *      不符、掩码有空洞、有类型掩码不是 .xyzw 的回错。
 *  13. 原子与计数器：9 条 atomic_* 与 10 条带返回值的 imm_atomic_*
 *      在四种目标上的矩阵，imm_atomic_alloc/consume 的着色器缓冲槽、增减方向与
 *      返回值形状；核 NIR 的 image_atomic、ssbo_atomic、shared_atomic 与
 *      atomic_swap，cmpxchg 的比较值/写入值次序；原始与结构化地址换算、计数器
 *      槽位上限与坏输入回错。
 *  14. 原子与计数器的值级断言：fxc 语料的 cmp_exch 比较值/写入值、
 *      原始与结构化目标的地址常量、consume 的 UADD 立即数 ~0u。
 *  15. 细分因子与补丁变量：细分因子的上限与取 2 的幂按常量
 *      逐分量核；因子非常量时核 NIR 里的 fmin、fexp2/fceil/flog2 与 bcsel；
 *      外壳补丁输出、控制点输出数组、域输入的补丁变量与域坐标、屏障覆盖
 *      输出。用例直接建 TGSI 令牌，只核 NIR 落地。
 *  16. 外壳着色器的阶段：hs_5_0 放行；声明段、控制点、分叉与
 *      合并阶段折成一个 TGSI 外壳程序，控制点阶段之后与阶段收尾各一条屏障；
 *      没有控制点阶段时的隐式直通；分叉与合并的实例数（超过输出控制点个数时
 *      套循环）；控制点数 0～33、三个细分枚举的每个值与阶段实例数的回错边界；
 *      外壳不发 RET，阶段后的屏障过 tgsi_to_nir 后仍在。
 *  17. 域着色器：ds_5_0 放行；域坐标、按控制点编号读输入
 *      控制点（立即数与相对下标）、补丁常量、细分因子输入按与外壳同一张排
 *      列表落到 TESSOUTER/TESSINNER；域、划分方式（含 2 的幂）、输出拓扑与
 *      绕向换算成 TES_* 属性并逐值核 NIR 的 tess 信息；缺 dcl_tess_domain、
 *      三个枚举的边界、因子输入的形状与只属于外壳的项回错。
 *  18. 几何着色器 5.0：实例数进 GS_INVOCATIONS、vGSInstanceID
 *      落成 INVOCATIONID；dcl_stream 与三条发射、切断指令的流号进 EMIT 与
 *      ENDPRIM；语料三条走完 TGSI → tgsi_to_nir → poly 的几何着色器改写 →
 *      panfrost v10 编译；实例数与流号的回错边界；前端拒绝的判定函数
 *      （实例数大于 1、非 0 流）用同一批语料字节码核。
 *  19. 子程序：label、call、callc（两种测试条件）与嵌套调用
 *      翻成 BGNSUB/ENDSUB/CAL 后整链到 panfrost；子程序里写 r#、写 o#、
 *      子程序里的 RET；内联后没有 call 与子程序函数，NIR 过校验；递归与
 *      未定义标号回错。fxc 编不出 [call]，前端的标号修补对未定义标号有
 *      断言，所以这几条用手写的 D3D token 流与 TGSI 令牌。
 *  20. 外壳与域的整链：外壳经 poly_nir_lower_tcs 转为计算
 *      程序，域经 poly_nir_lower_tes 转为读缓冲的顶点程序，再进 panfrost
 *      编译；三种域 × 四种划分的因子落点核到 poly 改写后的参数缓冲槽，值
 *      逐位核（2 的幂划分与整数划分一样不改因子）；fxc 把同值因子合成带实例
 *      数的分叉阶段、按下标写的两份真实外壳，每个因子槽都核到 4.0；
 *      全部外壳与域语料并回普通通过。
 *  21. 按像素核值：与探针 -sm5 同形的三条语料整链到 NIR 后，把
 *      load_frag_coord 换成某个像素的整数坐标再折叠，核 msad 的逐分量值、
 *      [call] 分支的输出与 gather 的坐标、偏移；片元位置的像素中心按 TGSI
 *      属性两种取值 × 驱动 caps 三种组合逐个核差值。msad 另按 fxc 原样的
 *      形状（目的与参考值同寄存器）输入开发板上线程 0 的取值。
 *  22. 条件块标号：全部语料与手写的嵌套 if/else、retc、discard 翻出的
 *      TGSI 里，UIF 的标号指向同层 ELSE 或 ENDIF，ELSE 的标号指向同层
 *      ENDIF；else 或 endif 没有对应的 if 时回错。
 *  23. 计数器槽的紧排：一个着色器用 0、1、32、33 个追加或消耗计数器，核
 *      TGSI 里的着色器缓冲槽按程序次序从 0 起、映射表逐项（64 项，未用为
 *      UAV_COUNTER_SLOT_NONE）、同一个 u# 反复用同一个槽、超过 32 个时的
 *      回错文字（阶段、u#、上限）。手写 token 流。
 *  24. 细分因子与补丁常量占同一个输出寄存器：探针 tess_primid 的外壳（fxc 把
 *      补丁常量打包进因子寄存器空着的 .y）整链翻到 NIR 并进 panfrost，因子的
 *      TESSOUTER/TESSINNER 与补丁常量的 PATCH0 各是一个 TGSI 输出；补丁常量
 *      压到因子占的 .x、以及一笔写同时盖住两边的分量仍回错。
 *  25. 算术指令写深度输出：mov、div、dp3、四分量源的 add、mad_sat 写 oDepth，
 *      mul 写 oDepthLE、max 写 oDepthGE，整链到 NIR 后核 FRAG_RESULT_DEPTH 的
 *      折叠常量，且翻译不写 "shader translation failure" 行。手写 token 流。
 *
 * 期望表 expectations 是基线：语料逐个登记期望（通过 / 回错 / 中止）。语料
 * 的行为改变时，测试失败，须按新结果改表。
 * 文档：D11-SM5
 */

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <process.h>
#endif

#include "ShaderTestHarness.h"
#include "ShaderSM5_corpus.h"
#include "ShaderParse.h"
#include "ShaderTGSI_uav.h"
#include "ShaderTGSI.h"     /* 带签名的翻译入口 */
#include "ShaderIfaceCb.h"
#include "ComputeState.h"
#include "nir_xfb_info.h"   /* 多流 xfb_info 的字段判据 */
#include "tgsi/tgsi_ureg.h"

/* fxc /T vs_4_0 /E main，源码：
 *   float4 main(float4 pos : POSITION) : SV_POSITION
 *   {
 *       return float4(0.25, 0.5, 0.75, 1.0);
 *   }
 * 编译参数带 /Qstrip_reflect /Qstrip_debug。 */
static const unsigned vs4_const[] = {
   0x00010040, 0x0000000f, 0x04000067, 0x001020f2, 0x00000000,
   0x00000001, 0x08000036, 0x001020f2, 0x00000000, 0x00004002,
   0x3e800000, 0x3f000000, 0x3f400000, 0x3f800000, 0x0100003e,
};

/* 期望的结果类别。 */
enum corpus_expect {
   CORPUS_PASS,      /* 整链通过，出了非空二进制 */
   CORPUS_REJECT,    /* 翻译或 tgsi_to_nir 回错，进程正常退出 */
   CORPUS_ABORT,     /* 解析器或翻译器断言中止；match 是断言行里的原因 */
};

struct corpus_expectation {
   const char *name;
   enum corpus_expect expect;
   /* REJECT：回错原因里必须出现的子串。
    * ABORT：断言行里必须出现的子串，用来区分按计划中止与新的中止。 */
   const char *match;
   /* 现在为什么是这个结果；后续改动改表时替换。 */
   const char *why;
};

/* 语料基线，按文件名排序，共 77 条：76 条整链通过，1 条按计划回错。
 * 线程编号、线程组大小与 sync 的覆盖由本文件的手写 token 流做（理由见
 * run_cs_tests 上方）。
 * 另有与探针 -sm5 同一份 HLSL 或同一个算式的 3 条（bits_msad4_window、
 * call_probe_branch、sample_gather_po_c_pixel）。
 * 另有与 DXSDK 计算与细分示例同一种写法的 3 条：cs_40_groupshared（cs_4_0）、
 * hs_quad_patch_array 与 hs_tri_patch_yzw（补丁常量上的 dcl_indexrange）。
 * 另有算术指令写深度输出的 2 条：ps_depth_div（div oDepth）与 ps_depth_dot
 *（dp3_sat oDepth）。
 * 整链通过还要求翻译没有写 "shader translation failure" 行（run_corpus_child）。
 */
static const struct corpus_expectation expectations[] = {
   {"bits_bfe_bfi", CORPUS_PASS, NULL,
    "S14-49 翻译了 ubfe、bfi 与低 5 位的位宽/偏移"},
   {"bits_count_reverse", CORPUS_PASS, NULL,
    "S14-49 翻译了 countbits、firstbit_hi/lo/shi、bfrev"},
   {"bits_f16", CORPUS_PASS, NULL,
    "S14-50 翻译了 f16tof32 与 f32tof16"},
   {"bits_msad", CORPUS_PASS, NULL,
    "S14-50 翻译了 msad"},
   {"bits_msad4_window", CORPUS_PASS, NULL,
    "与探针 sm5_bits 同一个 msad4 算式；逐分量 msad 的值另由 "
    "run_pixel_value_tests 在像素 (0,0) 上核"},
   {"call_probe_branch", CORPUS_PASS, NULL,
    "与探针 sm5_call 同一份 HLSL；if 里写输出再 ret，值另由 "
    "run_pixel_value_tests 在两个像素上核"},
   {"call_sm4", CORPUS_PASS, NULL,
    "fxc 10.1 内联函数，字节码里没有 call；SM4 的函数与分支整链通过"},
   {"call_sm4_cond", CORPUS_PASS, NULL,
    "分支里的函数被内联，剩下 if 与两条等价流，整链通过"},
   {"call_sm5", CORPUS_PASS, NULL,
    "SM5 的两个函数被内联，if/else 整链通过"},
   {"cs_40_groupshared", CORPUS_PASS, NULL,
    "cs_4_0 与 cs_5_0 走同一条翻译路：结构化缓冲读、u0 结构化写、组共享内存与 "
    "sync_g_t；与 NBodyGravityCS11 的 CSMain 同一种写法"},
   {"cs_append_consume", CORPUS_PASS, NULL,
    "S14-57 把 imm_atomic_alloc/consume 翻成缓冲槽上的 ATOMUADD"},
   {"cs_atomics", CORPUS_PASS, NULL,
    "S14-57 把结构化与有类型 UAV 上的原子翻成图像原子"},
   {"cs_atomics_imm", CORPUS_PASS, NULL,
    "S14-57 的带返回值原子：原始、结构化与有类型目标上的 imm_atomic_*"},
   {"cs_atomics_plain", CORPUS_PASS, NULL,
    "S14-57 的原始与有符号目标上的不带返回值原子"},
   {"cs_groupshared", CORPUS_PASS, NULL,
    "S14-56 把写回结构化 UAV 的 store_structured 翻成缓冲图像写入"},
   {"cs_numthreads1024", CORPUS_PASS, NULL,
    "S14-56 把 store_structured u0.x 翻成一条 32 位字写入"},
   {"cs_raw_buffer", CORPUS_PASS, NULL,
    "S14-56 把 store_raw 翻成缓冲图像写入，写掩码 .x 一条"},
   {"cs_rwtexture", CORPUS_PASS, NULL,
    "S14-56 把 store_uav_typed 翻成一条整元素的图像写入"},
   {"cs_tgsm_32k", CORPUS_PASS, NULL,
    "S14-56 把写回结构化 UAV 的 store_structured 翻成缓冲图像写入"},
   {"cs_tgsm_atomics", CORPUS_PASS, NULL,
    "S14-57 的组内共享内存原子：atomic_* 与 imm_atomic_*"},
   {"cs_thread_ids", CORPUS_PASS, NULL,
    "S14-56 把 store_structured u0.xyzw 拆成四条 32 位字写入"},
   {"ds_isoline", CORPUS_PASS, NULL,
    "D11-SM5.T5 放行 ds_5_0：等值线域的两个因子输入落到 TESSOUTER.x/.y，"
    "整链过 poly 的改写与 panfrost 编译"},
   {"ds_quad", CORPUS_PASS, NULL,
    "D11-SM5.T5 的四条边因子与两个内部因子输入、域坐标、控制点读；整链过 poly 的改写与 panfrost 编译"},
   {"ds_tri", CORPUS_PASS, NULL,
    "D11-SM5.T5 的三角三条边因子与内部因子输入、域坐标、控制点读；整链过 poly 的改写与 panfrost 编译"},
   {"ds_tri_cp32", CORPUS_PASS, NULL,
    "D11-SM5.T5 的 32 个输入控制点、第 0 与第 31 个的按控制点读；整链过 poly 的改写与 panfrost 编译"},
   {"gs5_instance", CORPUS_PASS, NULL,
    "D11-SM5.T7 把实例数翻成 GS_INVOCATIONS、vGSInstanceID 翻成 INVOCATIONID；"
    "整链过 poly 的实例化改写与 panfrost 编译"},
   {"gs5_streams", CORPUS_PASS, NULL,
    "D11-SM5.T7 把两条 emit_stream 翻成带流号的 EMIT；流 0 与 1 都进"
    "active_stream_mask，poly 按多流拆分后 panfrost 编过"},
   {"gs5_tristream_restart", CORPUS_PASS, NULL,
    "D11-SM5.T7 把 cut_stream 翻成带流号的 ENDPRIM；三角带的动态拓扑编过"},
   {"gs5_uav_atomic_out", CORPUS_PASS, NULL,
    "D3D-GSSO-GS.T1 主 GS 把两条原子返回值写入转交区，rast 读回并送到输出"},
   {"hs_cp1", CORPUS_PASS, NULL,
    "D11-SM5.T4 翻完了细分因子输出；控制点阶段读常量下标的输入控制点，整链过 poly 的改写与 panfrost 编译"},
   {"hs_cp16", CORPUS_PASS, NULL,
    "D11-SM5.T4 翻完了 vForkInstanceID 与带下标的因子输出（dcl_indexrange 两个槽）；整链过 poly 的改写与 panfrost 编译"},
   {"hs_cp32", CORPUS_PASS, NULL,
    "D11-SM5.T4 翻完了 vForkInstanceID 与带下标的因子输出；32 个控制点；整链过 poly 的改写与 panfrost 编译"},
   {"hs_isoline_frac_even", CORPUS_PASS, NULL,
    "D11-SM5.T4 翻完了 vOutputControlPointID、vForkInstanceID 与等值线的两个因子；整链过 poly 的改写与 panfrost 编译"},
   {"hs_isoline_frac_odd", CORPUS_PASS, NULL,
    "D11-SM5.T4 的等值线因子与输入控制点读；整链过 poly 的改写与 panfrost 编译"},
   {"hs_isoline_integer", CORPUS_PASS, NULL,
    "没有控制点阶段，隐式直通加 D11-SM5.T4 的等值线因子输出；整链过 poly 的改写与 panfrost 编译"},
   {"hs_isoline_pow2", CORPUS_PASS, NULL,
    "没有控制点阶段，隐式直通加 D11-SM5.T4 的等值线因子输出；2 的幂划分按整数划分、不进属性；整链过 poly 的改写与 panfrost 编译"},
   {"hs_quad_frac_even", CORPUS_PASS, NULL,
    "D11-SM5.T4 翻完了四边形的四个边因子与 vOutputControlPointID；整链过 poly 的改写与 panfrost 编译"},
   {"hs_quad_frac_odd", CORPUS_PASS, NULL,
    "D11-SM5.T4 翻完了四边形的四个边因子与两个内部因子；整链过 poly 的改写与 panfrost 编译"},
   {"hs_quad_integer", CORPUS_PASS, NULL,
    "D11-SM5.T4 翻完了四边形的因子与 vOutputControlPointID；整链过 poly 的改写与 panfrost 编译"},
   {"hs_quad_patch_array", CORPUS_PASS, NULL,
    "补丁常量 .x 数组按分叉实例下标写：dcl_indexrange o6.x 7 盖到下一阶段才声明的 "
    "o7、o9、o11，写入处按槽补声明；整链过 poly 的改写与 panfrost 编译"},
   {"hs_quad_pow2", CORPUS_PASS, NULL,
    "没有控制点阶段，隐式直通加 D11-SM5.T4 的四边形因子输出；2 的幂划分按整数划分、不进属性；整链过 poly 的改写与 panfrost 编译"},
   {"hs_tri_frac_even", CORPUS_PASS, NULL,
    "D11-SM5.T4 翻完了三角的三个边因子与 vOutputControlPointID；整链过 poly 的改写与 panfrost 编译"},
   {"hs_tri_frac_odd", CORPUS_PASS, NULL,
    "D11-SM5.T4 翻完了三角的因子与 vPrim；整链过 poly 的改写与 panfrost 编译"},
   {"hs_tri_integer", CORPUS_PASS, NULL,
    "没有控制点阶段，隐式直通加 D11-SM5.T4 的三角因子输出与带下标的写；整链过 poly 的改写与 panfrost 编译"},
   {"hs_tri_maxtess", CORPUS_PASS, NULL,
    "没有控制点阶段，隐式直通加 D11-SM5.T4 的因子输出；dcl_hs_max_tessfactor 已进 TGSI 属性；整链过 poly 的改写与 panfrost 编译"},
   {"hs_tri_patch_yzw", CORPUS_PASS, NULL,
    "边因子占 o0.x..o2.x，补丁常量打包在 o0.yzw..o3.yzw 上按分叉实例下标写"
    "（dcl_indexrange o0.yzw 4），两种范围各自展开；整链过 poly 的改写与 panfrost 编译"},
   {"hs_tri_pow2", CORPUS_PASS, NULL,
    "没有控制点阶段，隐式直通加 D11-SM5.T4 的因子输出；2 的幂划分按整数划分、不进属性；整链过 poly 的改写与 panfrost 编译"},
   {"iface_array", CORPUS_PASS, NULL,
    "D11-SM5.T9 翻完了 fcall 的动态数组下标（字下标与分量在运行时算）与隐藏槽 14 的"
    "函数表分派；整链过 panfrost 编译"},
   {"iface_array_member", CORPUS_PASS, NULL,
    "D11-SM5.T9 的接口数组 + 类成员：this[r.x + 基址] 取指针、cb[this.x][this.y] "
    "读数据成员、类成员纹理取 this.z/.w；整链过 panfrost 编译"},
   {"iface_instance4", CORPUS_PASS, NULL,
    "D11-SM5.T9 的类实例 4 与 5：选择下标跨到第二个 vec4；整链过 panfrost 编译"},
   {"iface_member_cb", CORPUS_PASS, NULL,
    "D11-SM5.T9 的类数据成员：this.yxyy 之后 cb[r.y + 0][r.x + 0] 读常量缓冲；"
    "整链过 panfrost 编译"},
   {"iface_member_texture", CORPUS_PASS, NULL,
    "D11-SM5.T9 把 this 指针与类成员纹理的 t[reg + imm]、s[reg + imm] 翻成"
    "纹理与采样器偏移；整链过 panfrost 编译"},
   {"iface_select", CORPUS_PASS, NULL,
    "D11-SM5.T9 把函数体、函数表、接口声明与 fcall 的静态分派整链翻完，"
    "过 panfrost 编译"},
   {"ps_coverage", CORPUS_PASS, NULL,
    "S14-52 把 vCoverage 输入翻成 load_sample_mask_in"},
   {"ps_depth_div", CORPUS_PASS, NULL,
    "div oDepth, v1.z, v1.w：算术指令写深度输出，结果的 x 分量进 POSITION.z"},
   {"ps_depth_dot", CORPUS_PASS, NULL,
    "dp3_sat oDepth：点积读源的全部分量，饱和照原指令"},
   {"ps_depth_ge", CORPUS_PASS, NULL,
    "S14-52 把 oDepthGE 翻成 POSITION.z 加深度布局属性"},
   {"ps_depth_le", CORPUS_PASS, NULL,
    "S14-52 把 oDepthLE 翻成 POSITION.z 加深度布局属性"},
   {"ps_earlydepth", CORPUS_PASS, NULL,
    "S14-52 把 forceEarlyDepthStencil 翻成 FS_EARLY_DEPTH_STENCIL"},
   {"ps_eval_centroid_sample", CORPUS_PASS, NULL,
    "S14-52 翻译了 eval_centroid 与 eval_sample_index"},
   {"ps_eval_snapped", CORPUS_PASS, NULL,
    "S14-52 翻译了 eval_snapped（偏移按 1/16 像素换算）"},
   {"ps_eval_snapped_reg", CORPUS_PASS, NULL,
    "S14-52 的 eval_snapped 偏移来自寄存器时发 I2F 再乘 1/16"},
   {"ps_uav_write", CORPUS_PASS, NULL,
    "S14-56 把 store_uav_typed 翻成图像写入"},
   {"ps_uav_read", CORPUS_PASS, NULL,
    "S14-55 把有类型 UAV 的声明与 ld_uav_typed 翻成图像取出"},
   {"ps_uav_raw_read", CORPUS_PASS, NULL,
    "S14-55 把原始与结构化 UAV 的声明、ld_raw、ld_structured 与 bufinfo 翻成"
    "缓冲图像取出与 RESQ"},
   {"reject_double", CORPUS_REJECT,
    "double-precision opcode D3D11_SB_OPCODE_FTOD (202)",
    "S14-50 按操作码名与编号回错"},
   {"sample_buf_dims", CORPUS_PASS, NULL,
    "S14-51 翻译了有类型缓冲 SRV 的 bufinfo"},
   {"sample_deriv", CORPUS_PASS, NULL,
    "S14-51 翻译了粗、细两种导数"},
   {"sample_gather_cmp", CORPUS_PASS, NULL,
    "S14-51 翻译了 gather4_c（比较值与立即数偏移）"},
   {"sample_gather_components", CORPUS_PASS, NULL,
    "S14-51 的分量选择覆盖绿、蓝、透明三个通道"},
   {"sample_gather_offset", CORPUS_PASS, NULL,
    "gather4 的扩展记号已解析；翻译器本来就有 gather4 与立即数偏移"},
   {"sample_gather_po", CORPUS_PASS, NULL,
    "S14-51 翻译了 gather4_po 的寄存器偏移"},
   {"sample_gather_po_c", CORPUS_PASS, NULL,
    "S14-51 翻译了 gather4_po_c 的比较值与寄存器偏移"},
   {"sample_gather_po_c_pixel", CORPUS_PASS, NULL,
    "与探针 sm5_gather 同一份 HLSL；坐标与偏移另由 "
    "run_pixel_value_tests 在像素 (15,29) 上核"},
   {"sample_load_offset", CORPUS_PASS, NULL,
    "ld 的扩展记号已解析；翻译器本来就有 ld 与立即数偏移"},
   {"vs_buffers", CORPUS_PASS, NULL,
    "S14-55 把结构化与原始 SRV 声明成 R32_UINT 缓冲采样视图，VS 用 txf 取数"},
   {"vs_bufinfo", CORPUS_PASS, NULL,
    "S14-55 把原始与结构化 SRV 的 bufinfo 翻成缓冲 txs 加字节/结构数换算"},
};

#define NUM_EXPECTATIONS (sizeof(expectations) / sizeof(expectations[0]))

static const struct sm5_corpus_shader *
find_shader(const char *name)
{
   for (unsigned i = 0; i < SM5_CORPUS_COUNT; i++) {
      if (!strcmp(sm5_corpus[i].name, name))
         return &sm5_corpus[i];
   }
   return NULL;
}

static const struct corpus_expectation *
find_expectation(const char *name)
{
   for (unsigned i = 0; i < NUM_EXPECTATIONS; i++) {
      if (!strcmp(expectations[i].name, name))
         return &expectations[i];
   }
   return NULL;
}

/* 程序类型只在期望表里用来打印阶段，省得为计算阶段改公共基座。 */
static const char *
stage_of(const char *model)
{
   if (!strncmp(model, "ps_", 3)) return "PS";
   if (!strncmp(model, "vs_", 3)) return "VS";
   if (!strncmp(model, "gs_", 3)) return "GS";
   if (!strncmp(model, "cs_", 3)) return "CS";
   if (!strncmp(model, "hs_", 3)) return "HS";
   if (!strncmp(model, "ds_", 3)) return "DS";
   return "??";
}

/* -------------------------------------------------------------------------
 * 合成 token 流：只用于语料编不出的非法与边界情形（注释在每处写明）。
 * ------------------------------------------------------------------------- */

struct corpus_result {
   const char *kind;    /* pass / reject / abort / crash */
   char reason[512];
};

#define TEST_MAX_DWORDS 32

/* WDK 的 4 分量掩码按位移后的位给出：X = 0x10，Z = 0x40。解析结果原样存这两位。 */
#define TEST_MASK_XZ (D3D10_SB_OPERAND_4_COMPONENT_MASK_X | \
                      D3D10_SB_OPERAND_4_COMPONENT_MASK_Z)

struct test_stream {
   unsigned code[TEST_MAX_DWORDS];
   unsigned ndw;
};

static void
test_stream_init(struct test_stream *s, unsigned insn_dwords)
{
   memset(s, 0, sizeof(*s));
   s->code[0] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
      D3D10_SB_PIXEL_SHADER, 5, 0);
   s->code[1] = 2 + insn_dwords;
   s->ndw = 2 + insn_dwords;
}

static unsigned
test_insn_token(D3D10_SB_OPCODE_TYPE type, unsigned length)
{
   return ENCODE_D3D10_SB_OPCODE_TYPE(type) |
          ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(length);
}

/* 4 分量目的操作数，掩码模式，一维立即数下标。 */
static unsigned
test_dst_mask(D3D10_SB_OPERAND_TYPE type, unsigned mask)
{
   return ENCODE_D3D10_SB_OPERAND_TYPE(type) |
          ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
          ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
             D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
          ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask) |
          ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
          ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
             0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32);
}

/* 0 分量或 1 分量的目的操作数，一维立即数下标。 */
static unsigned
test_dst_plain(D3D10_SB_OPERAND_TYPE type, unsigned num_components)
{
   return ENCODE_D3D10_SB_OPERAND_TYPE(type) |
          ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(num_components) |
          ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
          ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
             0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32);
}

/* 4 分量源操作数，无 swizzle，一维立即数下标。 */
static unsigned
test_src_plain(D3D10_SB_OPERAND_TYPE type)
{
   return ENCODE_D3D10_SB_OPERAND_TYPE(type) |
          ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
          ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
             D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
          D3D10_SB_OPERAND_4_COMPONENT_NOSWIZZLE |
          ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
          ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
             0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32);
}

/* 组一条 mov dst, src 的流并解析；返回 Shader_parse_opcode 的结果。 */
static bool
parse_one_insn(struct test_stream *s, struct Shader_parser *parser,
               struct Shader_opcode *opcode)
{
   Shader_parse_init(parser, s->code);
   return Shader_parse_opcode(parser, opcode);
}

/* -------------------------------------------------------------------------
 * 操作数类型、分量选择、下标表示。
 * ------------------------------------------------------------------------- */

static void
run_operand_type_tests(void)
{
   struct Shader_parser parser;
   struct Shader_opcode opcode;
   struct test_stream s;

   /* 0 到表尾的每个操作数类型各当一次目的操作数；核类型、分量个数、选择
    * 方式、下标维度与表示、扩展位、最小精度。表尾是 41（模板参考值输出，
    * 只在 D3D12 版令牌头里定义）。 */
   for (unsigned type = 0;
        type <= DX11_SB_OPERAND_TYPE_OUTPUT_STENCIL_REF; type++) {
      test_stream_init(&s, 5);
      s.code[2] = test_insn_token(D3D10_SB_OPCODE_MOV, 5);
      s.code[3] = test_dst_mask((D3D10_SB_OPERAND_TYPE)type, TEST_MASK_XZ);
      s.code[4] = 0;
      s.code[5] = test_src_plain(D3D10_SB_OPERAND_TYPE_TEMP);
      s.code[6] = 0;

      CHECK(parse_one_insn(&s, &parser, &opcode), "operand type %u: parse failed", type);
      CHECK(!Shader_parse_error(&parser)[0], "operand type %u: error %s",
            type, Shader_parse_error(&parser));
      CHECK((unsigned)opcode.dst[0].base.type == type,
            "operand type %u: parsed as %u", type, (unsigned)opcode.dst[0].base.type);
      CHECK(opcode.dst[0].base.num_components == D3D10_SB_OPERAND_4_COMPONENT,
            "operand type %u: num_components %u", type,
            (unsigned)opcode.dst[0].base.num_components);
      CHECK(opcode.dst[0].base.selection_mode ==
            D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE,
            "operand type %u: selection mode %u", type,
            (unsigned)opcode.dst[0].base.selection_mode);
      CHECK(opcode.dst[0].base.index_dim == 1,
            "operand type %u: index_dim %u", type, opcode.dst[0].base.index_dim);
      CHECK(opcode.dst[0].base.index[0].index_rep ==
            D3D10_SB_OPERAND_INDEX_IMMEDIATE32,
            "operand type %u: index_rep %u", type,
            (unsigned)opcode.dst[0].base.index[0].index_rep);
      CHECK(opcode.dst[0].base.index[0].imm == 0,
            "operand type %u: index %u", type, opcode.dst[0].base.index[0].imm);
      CHECK(!opcode.dst[0].base.extended, "operand type %u: marked extended", type);
      CHECK(opcode.dst[0].base.min_precision ==
            D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT,
            "operand type %u: min_precision %u", type,
            (unsigned)opcode.dst[0].base.min_precision);
      CHECK(opcode.dst[0].mask == TEST_MASK_XZ, "operand type %u: mask 0x%x",
            type, opcode.dst[0].mask);
      Shader_opcode_free(&opcode);
   }

   /* 42 及以上本前端不支持（42 是 D3D12 头的 `INNER_COVERAGE`，未接），回错并写操作数类型。 */
   for (unsigned i = 0; i < 2; i++) {
      unsigned type = i ? 255 : 42;

      test_stream_init(&s, 5);
      s.code[2] = test_insn_token(D3D10_SB_OPCODE_MOV, 5);
      s.code[3] = test_dst_mask((D3D10_SB_OPERAND_TYPE)type, TEST_MASK_XZ);
      s.code[4] = 0;
      s.code[5] = test_src_plain(D3D10_SB_OPERAND_TYPE_TEMP);
      s.code[6] = 0;

      CHECK(parse_one_insn(&s, &parser, &opcode),
            "operand type %u: parse returned false", type);
      CHECK(strstr(Shader_parse_error(&parser), "unknown operand type") != NULL,
            "operand type %u: %s", type, Shader_parse_error(&parser));
      CHECK(opcode.unsupported, "operand type %u: not marked unsupported", type);
      Shader_opcode_free(&opcode);
   }

   /* 扩展操作数记号：目的操作数带最小精度，源操作数带取负。 */
   {
      test_stream_init(&s, 7);
      s.code[2] = test_insn_token(D3D10_SB_OPCODE_MOV, 7);
      s.code[3] = test_dst_mask(D3D10_SB_OPERAND_TYPE_TEMP, TEST_MASK_XZ) |
                  ENCODE_D3D10_SB_OPERAND_EXTENDED(true);
      s.code[4] = D3D10_SB_EXTENDED_OPERAND_MODIFIER |
                  ENCODE_D3D11_SB_OPERAND_MIN_PRECISION(
                     D3D11_SB_OPERAND_MIN_PRECISION_FLOAT_16);
      s.code[5] = 0;
      s.code[6] = test_src_plain(D3D10_SB_OPERAND_TYPE_TEMP) |
                  ENCODE_D3D10_SB_OPERAND_EXTENDED(true);
      s.code[7] = ENCODE_D3D10_SB_EXTENDED_OPERAND_MODIFIER(
                     D3D10_SB_OPERAND_MODIFIER_NEG);
      s.code[8] = 0;

      CHECK(parse_one_insn(&s, &parser, &opcode), "extended operand: parse failed");
      CHECK(!Shader_parse_error(&parser)[0], "extended operand: %s",
            Shader_parse_error(&parser));
      CHECK(opcode.dst[0].base.extended, "dst not marked extended");
      CHECK(opcode.dst[0].base.min_precision ==
            D3D11_SB_OPERAND_MIN_PRECISION_FLOAT_16,
            "dst min_precision %u", (unsigned)opcode.dst[0].base.min_precision);
      CHECK(opcode.src[0].base.extended, "src not marked extended");
      CHECK(opcode.src[0].modifier == D3D10_SB_OPERAND_MODIFIER_NEG,
            "src modifier %u", (unsigned)opcode.src[0].modifier);
      Shader_opcode_free(&opcode);
   }

   fprintf(stdout, "operand types: 0..%u parsed, 42 and 255 rejected\n",
           (unsigned)DX11_SB_OPERAND_TYPE_OUTPUT_STENCIL_REF);
}

static void
run_component_selection_tests(void)
{
   struct Shader_parser parser;
   struct Shader_opcode opcode;
   struct test_stream s;

   /* swizzle：wzxy。 */
   test_stream_init(&s, 5);
   s.code[2] = test_insn_token(D3D10_SB_OPCODE_MOV, 5);
   s.code[3] = test_dst_mask(D3D10_SB_OPERAND_TYPE_TEMP, 0xf);
   s.code[4] = 0;
   s.code[5] = ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
               ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                  D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(
                  D3D10_SB_4_COMPONENT_W, D3D10_SB_4_COMPONENT_Z,
                  D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y) |
               ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
               ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                  0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32);
   s.code[6] = 0;

   CHECK(parse_one_insn(&s, &parser, &opcode), "swizzle: parse failed");
   CHECK(opcode.src[0].swizzle[0] == D3D10_SB_4_COMPONENT_W &&
         opcode.src[0].swizzle[1] == D3D10_SB_4_COMPONENT_Z &&
         opcode.src[0].swizzle[2] == D3D10_SB_4_COMPONENT_X &&
         opcode.src[0].swizzle[3] == D3D10_SB_4_COMPONENT_Y,
         "swizzle: %u %u %u %u",
         (unsigned)opcode.src[0].swizzle[0], (unsigned)opcode.src[0].swizzle[1],
         (unsigned)opcode.src[0].swizzle[2], (unsigned)opcode.src[0].swizzle[3]);
   Shader_opcode_free(&opcode);

   /* 取一个分量：z 复制到四个分量。 */
   test_stream_init(&s, 5);
   s.code[2] = test_insn_token(D3D10_SB_OPCODE_MOV, 5);
   s.code[3] = test_dst_mask(D3D10_SB_OPERAND_TYPE_TEMP, 0xf);
   s.code[4] = 0;
   s.code[5] = ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
               ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                  D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(D3D10_SB_4_COMPONENT_Z) |
               ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
               ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                  0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32);
   s.code[6] = 0;

   CHECK(parse_one_insn(&s, &parser, &opcode), "select_1: parse failed");
   for (unsigned i = 0; i < 4; i++) {
      CHECK(opcode.src[0].swizzle[i] == D3D10_SB_4_COMPONENT_Z,
            "select_1 component %u: %u", i, (unsigned)opcode.src[0].swizzle[i]);
   }
   Shader_opcode_free(&opcode);

   /* 1 分量源：四个分量都取 x。 */
   test_stream_init(&s, 5);
   s.code[2] = test_insn_token(D3D10_SB_OPCODE_MOV, 5);
   s.code[3] = test_dst_mask(D3D10_SB_OPERAND_TYPE_TEMP, 0xf);
   s.code[4] = 0;
   s.code[5] = ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
               ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_1_COMPONENT) |
               ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
               ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                  0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32);
   s.code[6] = 0;

   CHECK(parse_one_insn(&s, &parser, &opcode), "1-component src: parse failed");
   for (unsigned i = 0; i < 4; i++) {
      CHECK(opcode.src[0].swizzle[i] == D3D10_SB_4_COMPONENT_X,
            "1-component src %u: %u", i, (unsigned)opcode.src[0].swizzle[i]);
   }
   Shader_opcode_free(&opcode);

   /* 4 分量立即数：掩码为 0，swizzle 取 xyzw，读 4 个 DWORD。 */
   test_stream_init(&s, 9);
   s.code[2] = test_insn_token(D3D10_SB_OPCODE_MOV, 9);
   s.code[3] = test_dst_mask(D3D10_SB_OPERAND_TYPE_TEMP, 0xf);
   s.code[4] = 0;
   s.code[5] = ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32) |
               ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                  D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
               ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D);
   s.code[6] = 0x3f800000;
   s.code[7] = 0x40000000;
   s.code[8] = 0x40400000;
   s.code[9] = 0x40800000;

   CHECK(parse_one_insn(&s, &parser, &opcode), "4-component immediate: parse failed");
   for (unsigned i = 0; i < 4; i++) {
      CHECK(opcode.src[0].swizzle[i] == (D3D10_SB_4_COMPONENT_NAME)i,
            "immediate swizzle %u: %u", i, (unsigned)opcode.src[0].swizzle[i]);
   }
   CHECK(opcode.src[0].imm[0].u32 == 0x3f800000,
         "immediate x 0x%08x", opcode.src[0].imm[0].u32);
   CHECK(opcode.src[0].imm[3].u32 == 0x40800000,
         "immediate w 0x%08x", opcode.src[0].imm[3].u32);
   Shader_opcode_free(&opcode);

   /* 0 分量目的与源：目的取 x 掩码，源取 xyzw。 */
   test_stream_init(&s, 5);
   s.code[2] = test_insn_token(D3D10_SB_OPCODE_MOV, 5);
   s.code[3] = test_dst_plain(D3D10_SB_OPERAND_TYPE_SAMPLER,
                              D3D10_SB_OPERAND_0_COMPONENT);
   s.code[4] = 0;
   s.code[5] = ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_SAMPLER) |
               ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_0_COMPONENT) |
               ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
               ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                  0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32);
   s.code[6] = 0;

   CHECK(parse_one_insn(&s, &parser, &opcode), "0-component: parse failed");
   CHECK(opcode.dst[0].mask == D3D10_SB_OPERAND_4_COMPONENT_MASK_X,
         "0-component dst mask 0x%x", opcode.dst[0].mask);
   for (unsigned i = 0; i < 4; i++) {
      CHECK(opcode.src[0].swizzle[i] == (D3D10_SB_4_COMPONENT_NAME)i,
            "0-component src swizzle %u: %u", i,
            (unsigned)opcode.src[0].swizzle[i]);
   }
   Shader_opcode_free(&opcode);

   fprintf(stdout, "component selection: mask, swizzle, select-1, 1- and 0-component, 4-component immediate\n");
}

static void
run_operand_index_tests(void)
{
   struct Shader_parser parser;
   struct Shader_opcode opcode;
   struct test_stream s;

   /* 纯相对下标：x0[t0.x + 3]。 */
   test_stream_init(&s, 6);
   s.code[2] = test_insn_token(D3D10_SB_OPCODE_MOV, 6);
   s.code[3] = test_dst_mask(D3D10_SB_OPERAND_TYPE_TEMP, 0xf);
   s.code[4] = 0;
   s.code[5] = ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
               ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                  D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(D3D10_SB_4_COMPONENT_X) |
               ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
               ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                  0, D3D10_SB_OPERAND_INDEX_RELATIVE);
   s.code[6] = ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
               ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                  D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(D3D10_SB_4_COMPONENT_X) |
               ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
               ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                  0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32);
   s.code[7] = 3;

   CHECK(parse_one_insn(&s, &parser, &opcode), "relative index: parse failed");
   CHECK(!Shader_parse_error(&parser)[0], "relative index: %s",
         Shader_parse_error(&parser));
   CHECK(opcode.src[0].base.index[0].index_rep ==
         D3D10_SB_OPERAND_INDEX_RELATIVE,
         "relative index: rep %u",
         (unsigned)opcode.src[0].base.index[0].index_rep);
   CHECK(opcode.src[0].base.index[0].imm == 0,
         "relative index: imm %u", opcode.src[0].base.index[0].imm);
   CHECK(opcode.src[0].base.index[0].rel.type == D3D10_SB_OPERAND_TYPE_TEMP,
         "relative index: type %u",
         (unsigned)opcode.src[0].base.index[0].rel.type);
   CHECK(opcode.src[0].base.index[0].rel.comp == D3D10_SB_4_COMPONENT_X,
         "relative index: comp %u",
         (unsigned)opcode.src[0].base.index[0].rel.comp);
   CHECK(opcode.src[0].base.index[0].rel.index[0].imm == 3,
         "relative index: rel imm %u",
         opcode.src[0].base.index[0].rel.index[0].imm);
   Shader_opcode_free(&opcode);

   /* 立即数加相对：x0[5 + t0.x]。 */
   test_stream_init(&s, 7);
   s.code[2] = test_insn_token(D3D10_SB_OPCODE_MOV, 7);
   s.code[3] = test_dst_mask(D3D10_SB_OPERAND_TYPE_TEMP, 0xf);
   s.code[4] = 0;
   s.code[5] = ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
               ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                  D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(D3D10_SB_4_COMPONENT_X) |
               ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
               ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                  0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE);
   s.code[6] = 5;
   s.code[7] = ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
               ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                  D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(D3D10_SB_4_COMPONENT_X) |
               ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
               ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                  0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32);
   s.code[8] = 2;

   CHECK(parse_one_insn(&s, &parser, &opcode),
         "immediate plus relative: parse failed");
   CHECK(!Shader_parse_error(&parser)[0], "immediate plus relative: %s",
         Shader_parse_error(&parser));
   CHECK(opcode.src[0].base.index[0].imm == 5,
         "immediate plus relative: imm %u", opcode.src[0].base.index[0].imm);
   CHECK(opcode.src[0].base.index[0].rel.index[0].imm == 2,
         "immediate plus relative: rel imm %u",
         opcode.src[0].base.index[0].rel.index[0].imm);
   Shader_opcode_free(&opcode);

   /* 64 位下标表示：没实现，回错并写表示编号。表示字段只有两位，枚举里的
    * IMMEDIATE64_PLUS_RELATIVE（4）按两位截断后与 0 同形，编不出，只测 1。 */
   for (unsigned rep = 1; rep <= 1; rep++) {
      test_stream_init(&s, 5);
      s.code[2] = test_insn_token(D3D10_SB_OPCODE_MOV, 5);
      s.code[3] = test_dst_mask(D3D10_SB_OPERAND_TYPE_TEMP, 0xf);
      s.code[4] = 0;
      s.code[5] = ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
                  ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
                  ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                     D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
                  ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(D3D10_SB_4_COMPONENT_X) |
                  ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
                  ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, rep);
      s.code[6] = 0;

      CHECK(parse_one_insn(&s, &parser, &opcode),
            "index representation %u: parse returned false", rep);
      CHECK(strstr(Shader_parse_error(&parser), "index representation") != NULL,
            "index representation %u: %s", rep, Shader_parse_error(&parser));
      CHECK(opcode.unsupported,
            "index representation %u: not marked unsupported", rep);
      Shader_opcode_free(&opcode);
   }

   fprintf(stdout, "operand index: immediate32, relative, immediate32+relative; 64-bit rejected\n");
}

/* -------------------------------------------------------------------------
 * 资源维度、资源返回类型、UAV 标志与 SM5 声明的专用字段。
 * ------------------------------------------------------------------------- */

/* 组一条只解析 l 条指令的流并取第一条。 */
static void
parse_only_stream(struct test_stream *s, struct Shader_parser *parser,
                  struct Shader_opcode *opcode)
{
   Shader_parse_init(parser, s->code);
   CHECK(Shader_parse_opcode(parser, opcode), "stream: parse failed");
}

static void
run_resource_tests(void)
{
   struct Shader_parser parser;
   struct Shader_opcode opcode;
   struct test_stream s;

   /* dcl_resource 的维度：1..12 认，0 未定义、13 以上保留，回错。 */
   for (unsigned dim = 0; dim <= 31; dim++) {
      test_stream_init(&s, 4);
      s.code[2] = test_insn_token(D3D10_SB_OPCODE_DCL_RESOURCE, 4) |
                  ENCODE_D3D10_SB_RESOURCE_DIMENSION(
                     (D3D10_SB_RESOURCE_DIMENSION)dim);
      s.code[3] = test_dst_plain(D3D10_SB_OPERAND_TYPE_RESOURCE,
                                 D3D10_SB_OPERAND_0_COMPONENT);
      s.code[4] = 0;
      s.code[5] = 0x00005555;

      parse_only_stream(&s, &parser, &opcode);
      if (dim >= D3D10_SB_RESOURCE_DIMENSION_BUFFER &&
          dim <= D3D11_SB_RESOURCE_DIMENSION_STRUCTURED_BUFFER) {
         CHECK(!Shader_parse_error(&parser)[0],
               "dimension %u: %s", dim, Shader_parse_error(&parser));
         CHECK((unsigned)opcode.specific.dcl_resource_dimension == dim,
               "dimension %u parsed as %u", dim,
               (unsigned)opcode.specific.dcl_resource_dimension);
         CHECK(!opcode.unsupported, "dimension %u marked unsupported", dim);
      } else {
         CHECK(strstr(Shader_parse_error(&parser), "resource dimension") != NULL,
               "dimension %u: %s", dim, Shader_parse_error(&parser));
         CHECK(opcode.unsupported, "dimension %u not marked unsupported", dim);
      }
      Shader_opcode_free(&opcode);
   }

   /* 资源返回类型：1-7 与 9 认，0、8、10-15 回错。 */
   for (unsigned value = 0; value <= 15; value++) {
      unsigned token = ENCODE_D3D10_SB_RESOURCE_RETURN_TYPE(value, 0) |
                       ENCODE_D3D10_SB_RESOURCE_RETURN_TYPE(value, 1) |
                       ENCODE_D3D10_SB_RESOURCE_RETURN_TYPE(value, 2) |
                       ENCODE_D3D10_SB_RESOURCE_RETURN_TYPE(value, 3);

      test_stream_init(&s, 4);
      s.code[2] = test_insn_token(D3D10_SB_OPCODE_DCL_RESOURCE, 4) |
                  ENCODE_D3D10_SB_RESOURCE_DIMENSION(
                     D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D);
      s.code[3] = test_dst_plain(D3D10_SB_OPERAND_TYPE_RESOURCE,
                                 D3D10_SB_OPERAND_0_COMPONENT);
      s.code[4] = 0;
      s.code[5] = token;

      parse_only_stream(&s, &parser, &opcode);
      if (value >= D3D10_SB_RETURN_TYPE_UNORM &&
          value <= D3D11_SB_RETURN_TYPE_DOUBLE) {
         CHECK(!Shader_parse_error(&parser)[0], "return type %u: %s",
               value, Shader_parse_error(&parser));
         CHECK((unsigned)opcode.dcl_resource_ret_type[0] == value &&
               (unsigned)opcode.dcl_resource_ret_type[3] == value,
               "return type %u parsed as %u/%u", value,
               (unsigned)opcode.dcl_resource_ret_type[0],
               (unsigned)opcode.dcl_resource_ret_type[3]);
      } else if (value == D3D11_SB_RETURN_TYPE_UNUSED) {
         CHECK(!Shader_parse_error(&parser)[0], "return type UNUSED: %s",
               Shader_parse_error(&parser));
         CHECK((unsigned)opcode.dcl_resource_ret_type[0] ==
               D3D11_SB_RETURN_TYPE_UNUSED,
               "return type UNUSED parsed as %u",
               (unsigned)opcode.dcl_resource_ret_type[0]);
      } else if (value == D3D11_SB_RETURN_TYPE_CONTINUED) {
         CHECK(strstr(Shader_parse_error(&parser), "CONTINUED") != NULL,
               "return type CONTINUED: %s", Shader_parse_error(&parser));
         CHECK(opcode.unsupported, "return type CONTINUED not marked unsupported");
      } else {
         CHECK(strstr(Shader_parse_error(&parser), "resource return type") != NULL,
               "return type %u: %s", value, Shader_parse_error(&parser));
         CHECK(opcode.unsupported, "return type %u not marked unsupported", value);
      }
      Shader_opcode_free(&opcode);
   }

   /* MIXED 在四个分量上都认。 */
   {
      unsigned mixed = ENCODE_D3D10_SB_RESOURCE_RETURN_TYPE(
                          D3D10_SB_RETURN_TYPE_MIXED, 0) |
                       ENCODE_D3D10_SB_RESOURCE_RETURN_TYPE(
                          D3D10_SB_RETURN_TYPE_FLOAT, 1) |
                       ENCODE_D3D10_SB_RESOURCE_RETURN_TYPE(
                          D3D11_SB_RETURN_TYPE_UNUSED, 2) |
                       ENCODE_D3D10_SB_RESOURCE_RETURN_TYPE(
                          D3D11_SB_RETURN_TYPE_UNUSED, 3);

      test_stream_init(&s, 4);
      s.code[2] = test_insn_token(D3D10_SB_OPCODE_DCL_RESOURCE, 4) |
                  ENCODE_D3D10_SB_RESOURCE_DIMENSION(
                     D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D);
      s.code[3] = test_dst_plain(D3D10_SB_OPERAND_TYPE_RESOURCE,
                                 D3D10_SB_OPERAND_0_COMPONENT);
      s.code[4] = 0;
      s.code[5] = mixed;

      parse_only_stream(&s, &parser, &opcode);
      CHECK(!Shader_parse_error(&parser)[0], "mixed return types: %s",
            Shader_parse_error(&parser));
      CHECK((unsigned)opcode.dcl_resource_ret_type[0] ==
            D3D10_SB_RETURN_TYPE_MIXED &&
            (unsigned)opcode.dcl_resource_ret_type[1] ==
            D3D10_SB_RETURN_TYPE_FLOAT &&
            (unsigned)opcode.dcl_resource_ret_type[2] ==
            D3D11_SB_RETURN_TYPE_UNUSED,
            "mixed return types: %u %u %u",
            (unsigned)opcode.dcl_resource_ret_type[0],
            (unsigned)opcode.dcl_resource_ret_type[1],
            (unsigned)opcode.dcl_resource_ret_type[2]);
      Shader_opcode_free(&opcode);
   }

   fprintf(stdout, "resource: dimensions 0..31, return types 0..15\n");
}

/* 组一条 UAV 声明并解析：有类型与结构化带一个尾部 DWORD（返回类型或步长），
 * 原始 UAV 没有尾部。 */
static void
parse_uav_decl(struct test_stream *s, struct Shader_parser *parser,
               struct Shader_opcode *opcode, D3D10_SB_OPCODE_TYPE type,
               unsigned dimension, unsigned flags, unsigned stride_or_types)
{
   bool has_trailing = type != DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_RAW;
   unsigned length = has_trailing ? 4 : 3;

   test_stream_init(s, length);
   s->code[2] = test_insn_token(type, length) |
                ENCODE_D3D10_SB_RESOURCE_DIMENSION(
                   (D3D10_SB_RESOURCE_DIMENSION)dimension) |
                flags;
   s->code[3] = test_dst_plain(D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW,
                               D3D10_SB_OPERAND_0_COMPONENT);
   s->code[4] = 0;
   s->code[5] = stride_or_types;

   parse_only_stream(s, parser, opcode);
}

static void
run_uav_flag_tests(void)
{
   struct Shader_parser parser;
   struct Shader_opcode opcode;
   struct test_stream s;

   /* 有类型 UAV 的四种标志组合：无、glc、保留的 [17]、保留的 [23]。 */
   {
      static const unsigned flags[] = {
         0,
         D3D11_SB_GLOBALLY_COHERENT_ACCESS,
         0x00020000u,
         0x00800000u,
      };

      for (unsigned i = 0; i < ARRAY_SIZE(flags); i++) {
         parse_uav_decl(&s, &parser, &opcode,
                        DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_TYPED,
                        D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D,
                        flags[i], 0x00005555);
         if (i == 0 || i == 1) {
            CHECK(!Shader_parse_error(&parser)[0], "uav typed flags 0x%x: %s",
                  flags[i], Shader_parse_error(&parser));
            CHECK(opcode.dcl_uav_glc == (i == 1 ? 1u : 0u),
                  "uav typed flags 0x%x: glc %u", flags[i],
                  opcode.dcl_uav_glc);
            CHECK(opcode.dcl_uav_counter == 0,
                  "uav typed flags 0x%x: counter %u", flags[i],
                  opcode.dcl_uav_counter);
            CHECK((unsigned)opcode.specific.dcl_resource_dimension ==
                  D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D,
                  "uav typed dimension %u",
                  (unsigned)opcode.specific.dcl_resource_dimension);
         } else {
            CHECK(strstr(Shader_parse_error(&parser), "reserved declaration flags") != NULL,
                  "uav typed flags 0x%x: %s", flags[i],
                  Shader_parse_error(&parser));
            CHECK(opcode.unsupported, "uav typed flags 0x%x not rejected", flags[i]);
         }
         Shader_opcode_free(&opcode);
      }
   }

   /* 原始 UAV：只有 glc 合法。 */
   {
      parse_uav_decl(&s, &parser, &opcode,
                     DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_RAW,
                     0, D3D11_SB_GLOBALLY_COHERENT_ACCESS, 0);
      CHECK(!Shader_parse_error(&parser)[0], "uav raw glc: %s",
            Shader_parse_error(&parser));
      CHECK(opcode.dcl_uav_glc == 1, "uav raw glc %u",
            opcode.dcl_uav_glc);
      Shader_opcode_free(&opcode);

      parse_uav_decl(&s, &parser, &opcode,
                     DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_RAW,
                     0, D3D11_SB_UAV_HAS_ORDER_PRESERVING_COUNTER, 0);
      CHECK(strstr(Shader_parse_error(&parser), "reserved declaration flags") != NULL,
            "uav raw counter: %s", Shader_parse_error(&parser));
      Shader_opcode_free(&opcode);
   }

   /* 结构化 UAV：glc 与计数标志的四种组合。 */
   {
      static const unsigned flags[] = {
         0,
         D3D11_SB_GLOBALLY_COHERENT_ACCESS,
         D3D11_SB_UAV_HAS_ORDER_PRESERVING_COUNTER,
         D3D11_SB_GLOBALLY_COHERENT_ACCESS |
            D3D11_SB_UAV_HAS_ORDER_PRESERVING_COUNTER,
      };

      for (unsigned i = 0; i < ARRAY_SIZE(flags); i++) {
         parse_uav_decl(&s, &parser, &opcode,
                        DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_STRUCTURED,
                        0, flags[i], 16);
         CHECK(!Shader_parse_error(&parser)[0], "uav structured flags 0x%x: %s",
               flags[i], Shader_parse_error(&parser));
         CHECK(opcode.dcl_uav_glc == ((i == 1 || i == 3) ? 1u : 0u),
               "uav structured flags 0x%x: glc %u", flags[i],
               opcode.dcl_uav_glc);
         CHECK(opcode.dcl_uav_counter == ((i >= 2) ? 1u : 0u),
               "uav structured flags 0x%x: counter %u", flags[i],
               opcode.dcl_uav_counter);
         CHECK(opcode.dcl_structured_stride == 16,
               "uav structured flags 0x%x: stride %u", flags[i],
               opcode.dcl_structured_stride);
         Shader_opcode_free(&opcode);
      }
   }

   fprintf(stdout, "uav flags: typed/raw/structured, glc and counter, reserved bits rejected\n");
}

static void
run_declaration_tests(void)
{
   struct Shader_parser parser;
   struct Shader_opcode opcode;
   struct test_stream s;
   static const unsigned global_bits[] = {
      D3D10_SB_GLOBAL_FLAG_REFACTORING_ALLOWED,
      D3D11_SB_GLOBAL_FLAG_ENABLE_DOUBLE_PRECISION_FLOAT_OPS,
      D3D11_SB_GLOBAL_FLAG_FORCE_EARLY_DEPTH_STENCIL,
      D3D11_SB_GLOBAL_FLAG_ENABLE_RAW_AND_STRUCTURED_BUFFERS,
      D3D11_1_SB_GLOBAL_FLAG_SKIP_OPTIMIZATION,
      D3D11_1_SB_GLOBAL_FLAG_ENABLE_MINIMUM_PRECISION,
      D3D11_1_SB_GLOBAL_FLAG_ENABLE_DOUBLE_EXTENSIONS,
      D3D11_1_SB_GLOBAL_FLAG_ENABLE_SHADER_EXTENSIONS,
   };

   /* dcl_thread_group：三个维度。语料 cs_thread_ids 用 8,4,2。 */
   test_stream_init(&s, 4);
   s.code[2] = test_insn_token(DX10_SM5_OPCODE_DCL_THREAD_GROUP, 4);
   s.code[3] = 8;
   s.code[4] = 4;
   s.code[5] = 2;
   parse_only_stream(&s, &parser, &opcode);
   CHECK(!Shader_parse_error(&parser)[0], "dcl_thread_group: %s",
         Shader_parse_error(&parser));
   CHECK(opcode.specific.dcl_thread_group.x == 8 &&
         opcode.specific.dcl_thread_group.y == 4 &&
         opcode.specific.dcl_thread_group.z == 2,
         "dcl_thread_group %u %u %u",
         opcode.specific.dcl_thread_group.x,
         opcode.specific.dcl_thread_group.y,
         opcode.specific.dcl_thread_group.z);
   Shader_opcode_free(&opcode);

   /* dcl_tgsm_raw：字节数。 */
   test_stream_init(&s, 4);
   s.code[2] = test_insn_token(DX10_SM5_OPCODE_DCL_TGSM_RAW, 4);
   s.code[3] = test_dst_plain(D3D11_SB_OPERAND_TYPE_THREAD_GROUP_SHARED_MEMORY,
                              D3D10_SB_OPERAND_0_COMPONENT);
   s.code[4] = 0;
   s.code[5] = 32768;
   parse_only_stream(&s, &parser, &opcode);
   CHECK(!Shader_parse_error(&parser)[0], "dcl_tgsm_raw: %s",
         Shader_parse_error(&parser));
   CHECK(opcode.specific.dcl_tgsm.byte_count == 32768,
         "dcl_tgsm_raw bytes %u", opcode.specific.dcl_tgsm.byte_count);
   Shader_opcode_free(&opcode);

   /* dcl_tgsm_structured：步长与个数，字节数是两者乘积。 */
   test_stream_init(&s, 5);
   s.code[2] = test_insn_token(DX10_SM5_OPCODE_DCL_TGSM_STRUCTURED, 5);
   s.code[3] = test_dst_plain(D3D11_SB_OPERAND_TYPE_THREAD_GROUP_SHARED_MEMORY,
                              D3D10_SB_OPERAND_0_COMPONENT);
   s.code[4] = 0;
   s.code[5] = 4;
   s.code[6] = 8192;
   parse_only_stream(&s, &parser, &opcode);
   CHECK(!Shader_parse_error(&parser)[0], "dcl_tgsm_structured: %s",
         Shader_parse_error(&parser));
   CHECK(opcode.specific.dcl_tgsm.structured_stride == 4 &&
         opcode.specific.dcl_tgsm.structured_count == 8192 &&
         opcode.specific.dcl_tgsm.byte_count == 32768,
         "dcl_tgsm_structured %u x %u = %u",
         opcode.specific.dcl_tgsm.structured_stride,
         opcode.specific.dcl_tgsm.structured_count,
         opcode.specific.dcl_tgsm.byte_count);
   Shader_opcode_free(&opcode);

   /* 乘积溢出回错。 */
   test_stream_init(&s, 5);
   s.code[2] = test_insn_token(DX10_SM5_OPCODE_DCL_TGSM_STRUCTURED, 5);
   s.code[3] = test_dst_plain(D3D11_SB_OPERAND_TYPE_THREAD_GROUP_SHARED_MEMORY,
                              D3D10_SB_OPERAND_0_COMPONENT);
   s.code[4] = 0;
   s.code[5] = 0x80000000u;
   s.code[6] = 2;
   parse_only_stream(&s, &parser, &opcode);
   CHECK(strstr(Shader_parse_error(&parser), "shared memory size overflows") != NULL,
         "tgsm overflow: %s", Shader_parse_error(&parser));
   Shader_opcode_free(&opcode);

   /* dcl_resource_raw / dcl_resource_structured。 */
   test_stream_init(&s, 3);
   s.code[2] = test_insn_token(DX10_SM5_OPCODE_DCL_RESOURCE_RAW, 3);
   s.code[3] = test_dst_plain(D3D10_SB_OPERAND_TYPE_RESOURCE,
                              D3D10_SB_OPERAND_0_COMPONENT);
   s.code[4] = 0;
   parse_only_stream(&s, &parser, &opcode);
   CHECK(!Shader_parse_error(&parser)[0], "dcl_resource_raw: %s",
         Shader_parse_error(&parser));
   Shader_opcode_free(&opcode);

   test_stream_init(&s, 4);
   s.code[2] = test_insn_token(DX10_SM5_OPCODE_DCL_RESOURCE_STRUCTURED, 4);
   s.code[3] = test_dst_plain(D3D10_SB_OPERAND_TYPE_RESOURCE,
                              D3D10_SB_OPERAND_0_COMPONENT);
   s.code[4] = 0;
   s.code[5] = 16;
   parse_only_stream(&s, &parser, &opcode);
   CHECK(!Shader_parse_error(&parser)[0], "dcl_resource_structured: %s",
         Shader_parse_error(&parser));
   CHECK(opcode.dcl_structured_stride == 16,
         "dcl_resource_structured stride %u",
         opcode.dcl_structured_stride);
   Shader_opcode_free(&opcode);

   /* dcl_globalFlags：每一位单独置一次；[23:19] 保留，置位回错。 */
   for (unsigned i = 0; i <= ARRAY_SIZE(global_bits); i++) {
      unsigned bit = i < ARRAY_SIZE(global_bits) ? global_bits[i] : 0x00080000u;

      test_stream_init(&s, 1);
      s.code[2] = test_insn_token(D3D10_SB_OPCODE_DCL_GLOBAL_FLAGS, 1) | bit;
      parse_only_stream(&s, &parser, &opcode);

      if (i == ARRAY_SIZE(global_bits)) {
         CHECK(strstr(Shader_parse_error(&parser), "reserved global flags") != NULL,
               "global flags reserved: %s", Shader_parse_error(&parser));
      } else {
         unsigned expected = 1u << (i);
         unsigned seen = opcode.specific.global_flags.refactoring_allowed << 0 |
                         opcode.specific.global_flags.enable_double_precision_float_ops << 1 |
                         opcode.specific.global_flags.force_early_depth_stencil << 2 |
                         opcode.specific.global_flags.enable_raw_and_structured_buffers << 3 |
                         opcode.specific.global_flags.skip_optimization << 4 |
                         opcode.specific.global_flags.enable_minimum_precision << 5 |
                         opcode.specific.global_flags.enable_double_extensions << 6 |
                         opcode.specific.global_flags.enable_shader_extensions << 7;

         CHECK(!Shader_parse_error(&parser)[0], "global flags 0x%x: %s",
               bit, Shader_parse_error(&parser));
         CHECK(seen == expected, "global flags 0x%x: 0x%x", bit, seen);
      }
      Shader_opcode_free(&opcode);
   }

   /* 线程编号四类与覆盖输入：dcl_input 的操作数类型。 */
   {
      static const unsigned operand_types[] = {
         D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID,
         D3D11_SB_OPERAND_TYPE_INPUT_THREAD_GROUP_ID,
         D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID_IN_GROUP,
         D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID_IN_GROUP_FLATTENED,
         D3D11_SB_OPERAND_TYPE_INPUT_COVERAGE_MASK,
      };

      for (unsigned i = 0; i < ARRAY_SIZE(operand_types); i++) {
         test_stream_init(&s, 2);
         s.code[2] = test_insn_token(D3D10_SB_OPCODE_DCL_INPUT, 2);
         s.code[3] = ENCODE_D3D10_SB_OPERAND_TYPE(operand_types[i]) |
                     ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                        D3D10_SB_OPERAND_4_COMPONENT) |
                     ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                        D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
                     ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(
                        D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
         parse_only_stream(&s, &parser, &opcode);
         CHECK(!Shader_parse_error(&parser)[0], "dcl_input type %u: %s",
               operand_types[i], Shader_parse_error(&parser));
         CHECK((unsigned)opcode.dst[0].base.type == operand_types[i],
               "dcl_input type %u parsed as %u", operand_types[i],
               (unsigned)opcode.dst[0].base.type);
         Shader_opcode_free(&opcode);
      }
   }

   /* 深度与覆盖输出：oDepthGE、oDepthLE、oMask。 */
   {
      static const unsigned operand_types[] = {
         D3D11_SB_OPERAND_TYPE_OUTPUT_DEPTH_GREATER_EQUAL,
         D3D11_SB_OPERAND_TYPE_OUTPUT_DEPTH_LESS_EQUAL,
         D3D10_SB_OPERAND_TYPE_OUTPUT_COVERAGE_MASK,
      };

      for (unsigned i = 0; i < ARRAY_SIZE(operand_types); i++) {
         test_stream_init(&s, 2);
         s.code[2] = test_insn_token(D3D10_SB_OPCODE_DCL_OUTPUT, 2);
         s.code[3] = ENCODE_D3D10_SB_OPERAND_TYPE(operand_types[i]) |
                     ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                        D3D10_SB_OPERAND_1_COMPONENT);
         parse_only_stream(&s, &parser, &opcode);
         CHECK(!Shader_parse_error(&parser)[0], "dcl_output type %u: %s",
               operand_types[i], Shader_parse_error(&parser));
         CHECK((unsigned)opcode.dst[0].base.type == operand_types[i],
               "dcl_output type %u parsed as %u", operand_types[i],
               (unsigned)opcode.dst[0].base.type);
         CHECK(opcode.dst[0].mask == D3D10_SB_OPERAND_4_COMPONENT_MASK_X,
               "dcl_output type %u mask 0x%x", operand_types[i],
               opcode.dst[0].mask);
         Shader_opcode_free(&opcode);
      }
   }

   fprintf(stdout, "declarations: thread group, tgsm raw/structured, resource raw/structured, global flags, thread ids, depth outputs\n");
}

/* 在语料里找第 occurrence 条指定操作码，交给调用方核对字段。 */
static bool
find_corpus_opcode(const unsigned *code, D3D10_SB_OPCODE_TYPE type,
                   unsigned occurrence, struct Shader_parser *parser,
                   struct Shader_opcode *opcode)
{
   unsigned seen = 0;

   Shader_parse_init(parser, code);
   while (Shader_parse_opcode(parser, opcode)) {
      if (opcode->type == type) {
         if (seen == occurrence)
            return true;
         ++seen;
      }
      Shader_opcode_free(opcode);
   }
   return false;
}

static void
run_corpus_field_tests(void)
{
   struct Shader_parser parser;
   struct Shader_opcode opcode;
   const struct sm5_corpus_shader *e;

   /* cs_thread_ids：dcl_uav_structured 步长 16，dcl_thread_group 8,4,2。 */
   e = find_shader("cs_thread_ids");
   CHECK(e != NULL, "cs_thread_ids missing from the corpus");
   if (e) {
      CHECK(find_corpus_opcode(e->code, DX10_SM5_OPCODE_DCL_THREAD_GROUP, 0,
                               &parser, &opcode),
            "cs_thread_ids: no dcl_thread_group");
      CHECK(opcode.specific.dcl_thread_group.x == 8 &&
            opcode.specific.dcl_thread_group.y == 4 &&
            opcode.specific.dcl_thread_group.z == 2,
            "cs_thread_ids: thread group %u %u %u",
            opcode.specific.dcl_thread_group.x,
            opcode.specific.dcl_thread_group.y,
            opcode.specific.dcl_thread_group.z);
      Shader_opcode_free(&opcode);

      CHECK(find_corpus_opcode(e->code,
                               DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_STRUCTURED,
                               0, &parser, &opcode),
            "cs_thread_ids: no dcl_uav_structured");
      CHECK(opcode.dcl_structured_stride == 16 &&
            opcode.dcl_uav_counter == 0 &&
            opcode.dcl_uav_glc == 0,
            "cs_thread_ids: uav stride %u counter %u glc %u",
            opcode.dcl_structured_stride,
            opcode.dcl_uav_counter, opcode.dcl_uav_glc);
      Shader_opcode_free(&opcode);
   }

   /* cs_append_consume：第三条结构化 UAV 带计数标志。 */
   e = find_shader("cs_append_consume");
   CHECK(e != NULL, "cs_append_consume missing from the corpus");
   if (e) {
      CHECK(find_corpus_opcode(e->code,
                               DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_STRUCTURED,
                               2, &parser, &opcode),
            "cs_append_consume: no third dcl_uav_structured");
      CHECK(opcode.dcl_uav_counter == 1 &&
            opcode.dcl_uav_glc == 0,
            "cs_append_consume: counter %u glc %u",
            opcode.dcl_uav_counter, opcode.dcl_uav_glc);
      Shader_opcode_free(&opcode);
   }

   /* cs_tgsm_32k：4 x 8192 = 32768 字节。 */
   e = find_shader("cs_tgsm_32k");
   CHECK(e != NULL, "cs_tgsm_32k missing from the corpus");
   if (e) {
      CHECK(find_corpus_opcode(e->code,
                               DX11_SM5_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_STRUCTURED,
                               0, &parser, &opcode),
            "cs_tgsm_32k: no dcl_tgsm_structured");
      CHECK(opcode.specific.dcl_tgsm.structured_stride == 4 &&
            opcode.specific.dcl_tgsm.structured_count == 8192 &&
            opcode.specific.dcl_tgsm.byte_count == 32768,
            "cs_tgsm_32k: %u x %u = %u",
            opcode.specific.dcl_tgsm.structured_stride,
            opcode.specific.dcl_tgsm.structured_count,
            opcode.specific.dcl_tgsm.byte_count);
      Shader_opcode_free(&opcode);
   }

   /* ps_coverage：dcl_input vCoverage。 */
   e = find_shader("ps_coverage");
   CHECK(e != NULL, "ps_coverage missing from the corpus");
   if (e) {
      CHECK(find_corpus_opcode(e->code, D3D10_SB_OPCODE_DCL_INPUT, 0,
                               &parser, &opcode),
            "ps_coverage: no dcl_input");
      CHECK((unsigned)opcode.dst[0].base.type ==
            D3D11_SB_OPERAND_TYPE_INPUT_COVERAGE_MASK,
            "ps_coverage: input type %u",
            (unsigned)opcode.dst[0].base.type);
      Shader_opcode_free(&opcode);
   }

   /* ps_depth_ge：dcl_output oDepthGE。 */
   e = find_shader("ps_depth_ge");
   CHECK(e != NULL, "ps_depth_ge missing from the corpus");
   if (e) {
      CHECK(find_corpus_opcode(e->code, D3D10_SB_OPCODE_DCL_OUTPUT, 0,
                               &parser, &opcode),
            "ps_depth_ge: no dcl_output");
      CHECK((unsigned)opcode.dst[0].base.type ==
            D3D11_SB_OPERAND_TYPE_OUTPUT_DEPTH_GREATER_EQUAL,
            "ps_depth_ge: output type %u",
            (unsigned)opcode.dst[0].base.type);
      Shader_opcode_free(&opcode);
   }

   /* ps_earlydepth：dcl_globalFlags 的 forceEarlyDepthStencil。 */
   e = find_shader("ps_earlydepth");
   CHECK(e != NULL, "ps_earlydepth missing from the corpus");
   if (e) {
      CHECK(find_corpus_opcode(e->code, D3D10_SB_OPCODE_DCL_GLOBAL_FLAGS, 0,
                               &parser, &opcode),
            "ps_earlydepth: no dcl_globalFlags");
      CHECK(opcode.specific.global_flags.force_early_depth_stencil == 1 &&
            opcode.specific.global_flags.refactoring_allowed == 1,
            "ps_earlydepth: flags early %u refactor %u",
            opcode.specific.global_flags.force_early_depth_stencil,
            opcode.specific.global_flags.refactoring_allowed);
      Shader_opcode_free(&opcode);
   }

   /* reject_double：dcl_globalFlags 同时开双精度与 11.1 双精度扩展。 */
   e = find_shader("reject_double");
   CHECK(e != NULL, "reject_double missing from the corpus");
   if (e) {
      CHECK(find_corpus_opcode(e->code, D3D10_SB_OPCODE_DCL_GLOBAL_FLAGS, 0,
                               &parser, &opcode),
            "reject_double: no dcl_globalFlags");
      CHECK(opcode.specific.global_flags.enable_double_precision_float_ops == 1 &&
            opcode.specific.global_flags.enable_double_extensions == 1,
            "reject_double: double %u extensions %u",
            opcode.specific.global_flags.enable_double_precision_float_ops,
            opcode.specific.global_flags.enable_double_extensions);
      Shader_opcode_free(&opcode);
   }

   fprintf(stdout, "corpus fields: thread group, uav counter, tgsm size, coverage, depth-ge, global flags\n");
}

/* customdata 按第二个 DWORD 的总长跳过，接口的四条指令在操作码记号 [31] 置位时
 * 从下一个 DWORD 读指令长度 [SDK: um/d3d11TokenizedProgramFormat.hpp]。
 * 这两种形状 fxc 在小着色器里不出，按 WDK 头的格式手写。 */
static unsigned
interface_operand_token(void);

static void
run_customdata_and_long_length_tests(void)
{
   static const D3D10_SB_CUSTOMDATA_CLASS skipped[] = {
      D3D10_SB_CUSTOMDATA_COMMENT,
      D3D10_SB_CUSTOMDATA_DEBUGINFO,
      D3D10_SB_CUSTOMDATA_OPAQUE,
      D3D11_SB_CUSTOMDATA_SHADER_MESSAGE,
      D3D11_SB_CUSTOMDATA_SHADER_CLIP_PLANE_CONSTANT_MAPPINGS_FOR_DX9,
   };
   struct Shader_parser parser;
   struct Shader_opcode opcode;
   unsigned long_code[2 + 4 + 130 + 1];
   unsigned n;

   /* 立即数常量缓冲之外的五类按长度跳过：不回错，下一条指令正常读到。 */
   for (unsigned i = 0; i < ARRAY_SIZE(skipped); i++) {
      unsigned code[] = {
         ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(D3D10_SB_PIXEL_SHADER, 5, 0),
         7,
         ENCODE_D3D10_SB_CUSTOMDATA_CLASS(skipped[i]),
         4,
         0x41414141u,
         0x42424242u,
         test_insn_token(D3D10_SB_OPCODE_RET, 1),
      };
      const struct tgsi_token *tokens;

      Shader_parse_init(&parser, code);
      CHECK(Shader_parse_opcode(&parser, &opcode),
            "customdata class %u: parser returned false", (unsigned)skipped[i]);
      CHECK(!opcode.unsupported && !Shader_parse_error(&parser)[0],
            "customdata class %u: rejected (%s)", (unsigned)skipped[i],
            Shader_parse_error(&parser));
      Shader_opcode_free(&opcode);
      CHECK(Shader_parse_opcode(&parser, &opcode) &&
               opcode.type == D3D10_SB_OPCODE_RET,
            "customdata class %u: next instruction is opcode %u, want ret",
            (unsigned)skipped[i], (unsigned)opcode.type);
      Shader_opcode_free(&opcode);

      tokens = test_translate(code, NULL, NULL);
      CHECK(tokens != NULL,
            "customdata class %u: translation failed (%s)", (unsigned)skipped[i],
            dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
      if (tokens)
         ureg_free_tokens(tokens);
   }

   /* 总长小于 2、越过程序末尾：回错写取值，游标到末尾。 */
   {
      const unsigned lengths[] = {1, 9};

      for (unsigned i = 0; i < ARRAY_SIZE(lengths); i++) {
         unsigned code[] = {
            ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(D3D10_SB_PIXEL_SHADER, 5, 0),
            5,
            ENCODE_D3D10_SB_CUSTOMDATA_CLASS(D3D11_SB_CUSTOMDATA_SHADER_MESSAGE),
            lengths[i],
            0,
         };
         char want[32];

         snprintf(want, sizeof want, "invalid length %u", lengths[i]);
         Shader_parse_init(&parser, code);
         CHECK(Shader_parse_opcode(&parser, &opcode),
               "customdata length %u: parser returned false", lengths[i]);
         CHECK(opcode.unsupported && strstr(Shader_parse_error(&parser), want),
               "customdata length %u: reason \"%s\"", lengths[i],
               Shader_parse_error(&parser));
         Shader_opcode_free(&opcode);
         CHECK(!Shader_parse_opcode(&parser, &opcode),
               "customdata length %u: parser did not stop at the end", lengths[i]);
      }
   }

   /* dcl_function_body 的长形式：[31] 置位，下一个 DWORD 是长度 3。 */
   {
      unsigned code[] = {
         ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(D3D10_SB_PIXEL_SHADER, 5, 0),
         5,
         ENCODE_D3D10_SB_OPCODE_TYPE(DX11_SM5_OPCODE_DCL_FUNCTION_BODY) |
            ENCODE_D3D10_SB_OPCODE_EXTENDED(1),
         3,
         5,
      };

      Shader_parse_init(&parser, code);
      CHECK(Shader_parse_opcode(&parser, &opcode) && !opcode.unsupported &&
               opcode.function_body_id == 5,
            "dcl_function_body long form: id %u (%s)", opcode.function_body_id,
            Shader_parse_error(&parser));
      Shader_opcode_free(&opcode);
   }

   /* dcl_function_table 的长形式，130 个函数体：7 位长度字段放不下。 */
   n = 0;
   long_code[n++] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
      D3D10_SB_PIXEL_SHADER, 5, 0);
   long_code[n++] = 2 + 4 + 130;
   long_code[n++] = ENCODE_D3D10_SB_OPCODE_TYPE(DX11_SM5_OPCODE_DCL_FUNCTION_TABLE) |
                    ENCODE_D3D10_SB_OPCODE_EXTENDED(1);
   long_code[n++] = 4 + 130;
   long_code[n++] = 3;     /* 函数表号 */
   long_code[n++] = 130;   /* 函数体个数 */
   for (unsigned i = 0; i < 130; i++)
      long_code[n++] = i;
   Shader_parse_init(&parser, long_code);
   CHECK(Shader_parse_opcode(&parser, &opcode) && !opcode.unsupported,
         "dcl_function_table long form: %s", Shader_parse_error(&parser));
   CHECK(opcode.function_table_id == 3 && opcode.function_table_count == 130 &&
            opcode.function_table_bodies &&
            opcode.function_table_bodies[0] == 0 &&
            opcode.function_table_bodies[129] == 129,
         "dcl_function_table long form: table %u with %u functions",
         opcode.function_table_id, opcode.function_table_count);
   Shader_opcode_free(&opcode);

   /* dcl_interface 的长形式，130 张函数表。 */
   n = 0;
   long_code[n++] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
      D3D10_SB_PIXEL_SHADER, 5, 0);
   long_code[n++] = 2 + 5 + 130;
   long_code[n++] = ENCODE_D3D10_SB_OPCODE_TYPE(DX11_SM5_OPCODE_DCL_INTERFACE) |
                    ENCODE_D3D10_SB_OPCODE_EXTENDED(1);
   long_code[n++] = 5 + 130;
   long_code[n++] = 1;     /* 接口号 */
   long_code[n++] = 130;   /* 期望的函数表长度 */
   long_code[n++] = ENCODE_D3D11_SB_INTERFACE_TABLE_LENGTH(130) |
                    ENCODE_D3D11_SB_INTERFACE_ARRAY_LENGTH(1);
   for (unsigned i = 0; i < 130; i++)
      long_code[n++] = 200 + i;
   Shader_parse_init(&parser, long_code);
   CHECK(Shader_parse_opcode(&parser, &opcode) && !opcode.unsupported,
         "dcl_interface long form: %s", Shader_parse_error(&parser));
   CHECK(opcode.interface_decl.num_tables == 130 && opcode.interface_decl.tables &&
            opcode.interface_decl.tables[129] == 329,
         "dcl_interface long form: %u tables", opcode.interface_decl.num_tables);
   Shader_opcode_free(&opcode);

   /* fcall 的长形式：长度 6，下标 1，接口操作数 fp0[2]。 */
   {
      unsigned code[] = {
         ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(D3D10_SB_PIXEL_SHADER, 5, 0),
         8,
         ENCODE_D3D10_SB_OPCODE_TYPE(DX11_SM5_OPCODE_INTERFACE_CALL) |
            ENCODE_D3D10_SB_OPCODE_EXTENDED(1),
         6,
         1,
         interface_operand_token(),
         0,
         2,
      };

      Shader_parse_init(&parser, code);
      CHECK(Shader_parse_opcode(&parser, &opcode) && !opcode.unsupported &&
               opcode.function_call_index == 1 &&
               opcode.src[0].base.index[1].imm == 2,
            "fcall long form: index %u array %u (%s)", opcode.function_call_index,
            opcode.src[0].base.index[1].imm, Shader_parse_error(&parser));
      Shader_opcode_free(&opcode);
   }

   /* 长形式的长度小于 2：回错。 */
   {
      unsigned code[] = {
         ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(D3D10_SB_PIXEL_SHADER, 5, 0),
         5,
         ENCODE_D3D10_SB_OPCODE_TYPE(DX11_SM5_OPCODE_DCL_FUNCTION_BODY) |
            ENCODE_D3D10_SB_OPCODE_EXTENDED(1),
         1,
         5,
      };

      Shader_parse_init(&parser, code);
      CHECK(Shader_parse_opcode(&parser, &opcode) && opcode.unsupported &&
               strstr(Shader_parse_error(&parser), "invalid instruction length 1"),
            "dcl_function_body long form with length 1: \"%s\"",
            Shader_parse_error(&parser));
      Shader_opcode_free(&opcode);
   }

   fprintf(stdout, "customdata skipped by length (%u classes); interface "
                   "opcodes read the long length form\n",
           (unsigned)ARRAY_SIZE(skipped));
}

static void
run_extended_token_tests(void)
{
   struct Shader_parser parser;
   struct Shader_opcode opcode;
   const struct sm5_corpus_shader *e;

   /* sample_load_offset：ld 带 3 个扩展记号（采样控制、资源维度、返回类型），
    * 立即数偏移是 (1, -1, 0)，2D 资源，四个分量都是 float。 */
   e = find_shader("sample_load_offset");
   CHECK(e != NULL, "sample_load_offset missing from the corpus");
   if (e) {
      CHECK(find_corpus_opcode(e->code, D3D10_SB_OPCODE_LD, 0,
                               &parser, &opcode),
            "sample_load_offset: no ld");
      CHECK(opcode.num_extended_opcodes == 3,
            "sample_load_offset: %u extended tokens", opcode.num_extended_opcodes);
      CHECK(opcode.imm_texel_offset.u == 1 &&
            opcode.imm_texel_offset.v == -1 &&
            opcode.imm_texel_offset.w == 0,
            "sample_load_offset: offset %d %d %d",
            opcode.imm_texel_offset.u, opcode.imm_texel_offset.v,
            opcode.imm_texel_offset.w);
      CHECK(opcode.has_ext_resource_dim &&
            opcode.ext_resource_dim == D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D,
            "sample_load_offset: dimension %u has %u",
            (unsigned)opcode.ext_resource_dim, opcode.has_ext_resource_dim);
      CHECK(opcode.has_ext_return_type &&
            opcode.dcl_resource_ret_type[0] == D3D10_SB_RETURN_TYPE_FLOAT &&
            opcode.dcl_resource_ret_type[3] == D3D10_SB_RETURN_TYPE_FLOAT,
            "sample_load_offset: return types %u %u",
            (unsigned)opcode.dcl_resource_ret_type[0],
            (unsigned)opcode.dcl_resource_ret_type[3]);
      Shader_opcode_free(&opcode);
   }

   /* sample_gather_offset：gather4 的扩展记号给出 (1, 0, 0) 偏移。 */
   e = find_shader("sample_gather_offset");
   CHECK(e != NULL, "sample_gather_offset missing from the corpus");
   if (e) {
      CHECK(find_corpus_opcode(e->code, D3D10_1_SB_OPCODE_GATHER4, 0,
                               &parser, &opcode),
            "sample_gather_offset: no gather4");
      CHECK(opcode.num_extended_opcodes == 3,
            "sample_gather_offset: %u extended tokens",
            opcode.num_extended_opcodes);
      CHECK(opcode.imm_texel_offset.u == 1 &&
            opcode.imm_texel_offset.v == 0 &&
            opcode.imm_texel_offset.w == 0,
            "sample_gather_offset: offset %d %d %d",
            opcode.imm_texel_offset.u, opcode.imm_texel_offset.v,
            opcode.imm_texel_offset.w);
      CHECK(opcode.ext_resource_dim == D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D,
            "sample_gather_offset: dimension %u",
            (unsigned)opcode.ext_resource_dim);
      Shader_opcode_free(&opcode);
   }

   /* sample_buf_dims：bufinfo 的资源维度是缓冲，四个分量都是 float。 */
   e = find_shader("sample_buf_dims");
   CHECK(e != NULL, "sample_buf_dims missing from the corpus");
   if (e) {
      CHECK(find_corpus_opcode(e->code, DX10_SM5_OPCODE_BUFINFO, 0,
                               &parser, &opcode),
            "sample_buf_dims: no bufinfo");
      CHECK(opcode.num_extended_opcodes == 2 &&
            opcode.ext_resource_dim == D3D10_SB_RESOURCE_DIMENSION_BUFFER &&
            opcode.dcl_resource_ret_type[0] == D3D10_SB_RETURN_TYPE_FLOAT,
            "sample_buf_dims: %u tokens, dimension %u, type %u",
            opcode.num_extended_opcodes, (unsigned)opcode.ext_resource_dim,
            (unsigned)opcode.dcl_resource_ret_type[0]);
      Shader_opcode_free(&opcode);
   }

   /* cs_raw_buffer：ld_raw 的资源维度是原始缓冲。 */
   e = find_shader("cs_raw_buffer");
   CHECK(e != NULL, "cs_raw_buffer missing from the corpus");
   if (e) {
      CHECK(find_corpus_opcode(e->code, DX10_SM5_OPCODE_LD_RAW, 0,
                               &parser, &opcode),
            "cs_raw_buffer: no ld_raw");
      CHECK(opcode.ext_resource_dim == D3D11_SB_RESOURCE_DIMENSION_RAW_BUFFER,
            "cs_raw_buffer: dimension %u",
            (unsigned)opcode.ext_resource_dim);
      Shader_opcode_free(&opcode);
   }

   /* vs_buffers：ld_structured 的资源维度是结构化缓冲，步长 16。 */
   e = find_shader("vs_buffers");
   CHECK(e != NULL, "vs_buffers missing from the corpus");
   if (e) {
      CHECK(find_corpus_opcode(e->code, DX10_SM5_OPCODE_LD_STRUCTURED, 0,
                               &parser, &opcode),
            "vs_buffers: no ld_structured");
      CHECK(opcode.ext_resource_dim ==
            D3D11_SB_RESOURCE_DIMENSION_STRUCTURED_BUFFER &&
            opcode.ext_structured_stride == 16,
            "vs_buffers: dimension %u stride %u",
            (unsigned)opcode.ext_resource_dim, opcode.ext_structured_stride);
      Shader_opcode_free(&opcode);
   }

   fprintf(stdout, "extended tokens: sample controls, resource dimension, return types\n");
}

/* -------------------------------------------------------------------------
 * 操作码全表。
 * ------------------------------------------------------------------------- */

#define TEST_OPCODE_INSN_DWORDS 13
#define TEST_OPCODE_STREAM_DWORDS (2 + TEST_OPCODE_INSN_DWORDS)

static void
parse_opcode_value(unsigned value, struct Shader_parser *parser,
                   struct Shader_opcode *opcode)
{
   unsigned code[TEST_OPCODE_STREAM_DWORDS];
   unsigned i;

   code[0] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(D3D10_SB_PIXEL_SHADER,
                                                              5, 0);
   if (value == D3D10_SB_OPCODE_CUSTOMDATA) {
      /* customdata 的长度字段被类号占用，单独按立即数常量缓冲的形状给。 */
      code[1] = 8;
      code[2] = ENCODE_D3D10_SB_CUSTOMDATA_CLASS(
         D3D10_SB_CUSTOMDATA_DCL_IMMEDIATE_CONSTANT_BUFFER);
      code[3] = 6;
      for (i = 4; i < 8; i++)
         code[i] = 0;
   } else {
      code[1] = TEST_OPCODE_STREAM_DWORDS;
      code[2] = ENCODE_D3D10_SB_OPCODE_TYPE(value) |
                ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(TEST_OPCODE_INSN_DWORDS);
      for (i = 3; i < TEST_OPCODE_STREAM_DWORDS; i++)
         code[i] = ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_SAMPLER);
   }

   Shader_parse_init(parser, code);
   CHECK(Shader_parse_opcode(parser, opcode),
         "opcode %u: parser returned false", value);
}

static bool
opcode_is_tile_feedback(unsigned value)
{
   return value >= DXWDDM1_3_SM5_OPCODE_GATHER4_FEEDBACK &&
          value <= DXWDDM1_3_SM5_OPCODE_CHECK_ACCESS_FULLY_MAPPED;
}

/* 第二部分的项。117-120 与 143-146 是几何着色器 5.0 的
 * 流与接口/子程序，206 是 GS 实例数。外壳的四个阶段标记与八个声明由
 * opcode_is_hull_decl 判定；几何着色器的三条流指令、流声明与实例数声明由
 * opcode_is_gs5 判定；接口与子程序由 opcode_is_interface 判定。 */
static bool
opcode_is_gs5(unsigned value)
{
   return value == DX11_SM5_OPCODE_EMIT_STREAM ||
          value == DX11_SM5_OPCODE_CUT_STREAM ||
          value == DX11_SM5_OPCODE_EMITTHENCUT_STREAM ||
          value == DX11_SM5_OPCODE_DCL_STREAM ||
          value == DX11_SM5_OPCODE_DCL_GS_INSTANCE_COUNT;
}

/* 接口与动态链接的四条。记号后面是裸 DWORD 字段，形状
 * 与 WDK 头 d3d11TokenizedProgramFormat.hpp 一致。 */
static bool
opcode_is_interface(unsigned value)
{
   return value == DX11_SM5_OPCODE_DCL_FUNCTION_BODY ||
          value == DX11_SM5_OPCODE_DCL_FUNCTION_TABLE ||
          value == DX11_SM5_OPCODE_DCL_INTERFACE ||
          value == DX11_SM5_OPCODE_INTERFACE_CALL;
}

/* 接口操作数：0 分量、两维立即数下标（接口号、数组下标）。 */
static unsigned
interface_operand_token(void)
{
   return ENCODE_D3D10_SB_OPERAND_TYPE(D3D11_SB_OPERAND_TYPE_INTERFACE) |
          ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
             D3D10_SB_OPERAND_0_COMPONENT) |
          ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
             D3D10_SB_OPERAND_INDEX_2D) |
          ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
             0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32) |
          ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
             1, D3D10_SB_OPERAND_INDEX_IMMEDIATE32);
}

/* 四条各按 WDK 头的形状拼一条指令，字段取互不相同的值，用来核解析。 */
static void
parse_interface_value(unsigned value, struct Shader_parser *parser,
                      struct Shader_opcode *opcode)
{
   unsigned code[TEST_OPCODE_STREAM_DWORDS];
   unsigned i = 2;

   memset(code, 0, sizeof code);
   code[0] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
      D3D10_SB_PIXEL_SHADER, 5, 0);
   code[1] = TEST_OPCODE_STREAM_DWORDS;

   switch (value) {
   case DX11_SM5_OPCODE_DCL_FUNCTION_BODY:
      code[i++] = test_insn_token(value, 2);
      code[i++] = 5;                        /* 函数体号 */
      break;
   case DX11_SM5_OPCODE_DCL_FUNCTION_TABLE:
      code[i++] = test_insn_token(value, 5);
      code[i++] = 3;                        /* 函数表号 */
      code[i++] = 2;                        /* 函数体个数 */
      code[i++] = 7;
      code[i++] = 9;
      break;
   case DX11_SM5_OPCODE_DCL_INTERFACE:
      code[i++] = test_insn_token(value, 6) |
                  ENCODE_D3D11_SB_INTERFACE_INDEXED_BIT(1);
      code[i++] = 1;                        /* 接口号 */
      code[i++] = 2;                        /* 期望的函数表长度 */
      code[i++] = ENCODE_D3D11_SB_INTERFACE_TABLE_LENGTH(2) |
                  ENCODE_D3D11_SB_INTERFACE_ARRAY_LENGTH(3);
      code[i++] = 4;
      code[i++] = 6;
      break;
   case DX11_SM5_OPCODE_INTERFACE_CALL:
      code[i++] = test_insn_token(value, 5);
      code[i++] = 1;                        /* 函数表内的下标 */
      code[i++] = interface_operand_token();
      code[i++] = 0;                        /* 接口号 */
      code[i++] = 2;                        /* 数组下标 */
      break;
   default:
      break;
   }

   Shader_parse_init(parser, code);
   CHECK(Shader_parse_opcode(parser, opcode),
         "interface opcode %u: parser returned false", value);
}

/* 外壳的阶段标记与声明，解析层读懂。 */
static bool
opcode_is_hull_decl(unsigned value)
{
   return (value >= DX11_SM5_OPCODE_HS_DECLS &&
           value <= DX11_SM5_OPCODE_HS_JOIN_PHASE) ||
          (value >= DX11_SM5_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT &&
           value <= DX11_SM5_OPCODE_DCL_HS_JOIN_PHASE_INSTANCE_COUNT);
}

/* 流号操作数的记号，定义在下面的几何着色器用例组里（两处都用）。 */
static unsigned
gs5_stream_operand_token(void);

/* 几何着色器的三条流指令与 dcl_stream 各带一个流号操作数
 * （类型 STREAM、0 分量、一维立即数下标），实例数声明在操作码记号后面跟一个
 * DWORD。各按最小形状解析一遍，字段由调用方核。 */
static void
parse_gs5_value(unsigned value, struct Shader_parser *parser,
                struct Shader_opcode *opcode)
{
   unsigned code[5] = {0};

   code[0] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
      D3D10_SB_GEOMETRY_SHADER, 5, 0);
   if (value == DX11_SM5_OPCODE_DCL_GS_INSTANCE_COUNT) {
      code[1] = 4;
      code[2] = ENCODE_D3D10_SB_OPCODE_TYPE(value) |
                ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(2);
      code[3] = 3;
   } else {
      code[1] = 5;
      code[2] = ENCODE_D3D10_SB_OPCODE_TYPE(value) |
                ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(3);
      code[3] = gs5_stream_operand_token();
      code[4] = 2;
   }

   Shader_parse_init(parser, code);
   CHECK(Shader_parse_opcode(parser, opcode),
         "opcode %u: parser returned false", value);
}

/* 外壳的阶段标记与声明各按最小的指令形状解析一遍：阶段标记只有操作码
 * 记号；控制点数、域、划分方式与输出拓扑的控制位在记号里；最大细分因子
 * 与两个阶段的实例数在记号后面各跟一个 DWORD。 */
static void
parse_hull_decl_value(unsigned value, struct Shader_parser *parser,
                      struct Shader_opcode *opcode)
{
   unsigned code[4] = {0};
   unsigned ndw;

   code[0] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
      D3D11_SB_HULL_SHADER, 5, 0);
   if (value == DX11_SM5_OPCODE_DCL_HS_MAX_TESSFACTOR ||
       value == DX11_SM5_OPCODE_DCL_HS_FORK_PHASE_INSTANCE_COUNT ||
       value == DX11_SM5_OPCODE_DCL_HS_JOIN_PHASE_INSTANCE_COUNT) {
      code[2] = ENCODE_D3D10_SB_OPCODE_TYPE(value) |
                ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(2);
      code[3] = 3;
      ndw = 4;
   } else {
      /* [16:11] 是控制点数（147、148）；[12:11] 是域（149）；[13:11] 是
       * 划分方式与输出拓扑（150、151）。都取 3，对四个声明都是合法值。 */
      code[2] = ENCODE_D3D10_SB_OPCODE_TYPE(value) |
                ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(1) |
                (3u << 11);
      ndw = 3;
   }
   code[1] = ndw;

   Shader_parse_init(parser, code);
   CHECK(Shader_parse_opcode(parser, opcode),
         "opcode %u: parser returned false", value);
}

static bool
opcode_is_debug(unsigned value)
{
   return value == DX11_SM5_OPCODE_ABORT ||
          value == DX11_SM5_OPCODE_DEBUG_BREAK;
}

static bool
opcode_is_reserved(unsigned value)
{
   return value == D3D10_SB_OPCODE_RESERVED0 ||
          value == D3D10_1_SB_OPCODE_RESERVED1 ||
          value == DX11_SM5_OPCODE_RESERVED0 ||
          value == DX11_1_SM5_OPCODE_RESERVED0 ||
          value == DXWDDM1_3_SM5_OPCODE_RESERVED0;
}

static void
run_opcode_table_tests(void)
{
   static const unsigned outside[] = {
      D3D10_SB_NUM_OPCODES, D3D10_SB_NUM_OPCODES + 1, 300, 2047,
   };
   struct Shader_parser parser;
   struct Shader_opcode opcode;
   unsigned recognized = 0, rejected = 0, feedback = 0, unknown = 0;

   /* 表尾由 SDK 头决定；改了头文件这里跟着报。 */
   CHECK(D3D10_SB_NUM_OPCODES == 236,
         "D3D10_SB_NUM_OPCODES = %u, expected 236", D3D10_SB_NUM_OPCODES);

   for (unsigned value = 0; value < D3D10_SB_NUM_OPCODES; value++) {
      const char *err;
      char number[24];

      parse_opcode_value(value, &parser, &opcode);
      err = Shader_parse_error(&parser);
      snprintf(number, sizeof number, "(%u)", value);

      if (opcode_is_tile_feedback(value)) {
         CHECK(strstr(err, "tiled-resource feedback") != NULL,
               "opcode %u: feedback reason missing: %s", value, err);
         CHECK(strstr(err, number) != NULL,
               "opcode %u: no opcode number in \"%s\"", value, err);
         ++feedback;
      } else if (opcode_is_reserved(value)) {
         CHECK(strstr(err, "reserved") != NULL,
               "opcode %u: reserved reason missing: %s", value, err);
         CHECK(strstr(err, number) != NULL,
               "opcode %u: no opcode number in \"%s\"", value, err);
         ++rejected;
      } else if (opcode_is_hull_decl(value)) {
         /* 外壳的阶段标记与声明按各自的形状解析，字段还要对。 */
         Shader_opcode_free(&opcode);
         parse_hull_decl_value(value, &parser, &opcode);
         err = Shader_parse_error(&parser);
         CHECK(!err[0], "opcode %u: parse error \"%s\"", value, err);
         CHECK((unsigned)opcode.type == value,
               "opcode %u: parsed as opcode %u", value,
               (unsigned)opcode.type);
         if (value == DX11_SM5_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT)
            CHECK(opcode.specific.dcl_input_control_point_count == 3,
                  "opcode %u: control point count %u, want 3", value,
                  opcode.specific.dcl_input_control_point_count);
         if (value == DX11_SM5_OPCODE_DCL_OUTPUT_CONTROL_POINT_COUNT)
            CHECK(opcode.specific.dcl_output_control_point_count == 3,
                  "opcode %u: control point count %u, want 3", value,
                  opcode.specific.dcl_output_control_point_count);
         if (value == DX11_SM5_OPCODE_DCL_TESS_DOMAIN)
            CHECK(opcode.specific.dcl_tess_domain ==
                     D3D11_SB_TESSELLATOR_DOMAIN_QUAD,
                  "opcode %u: domain %u, want quad", value,
                  opcode.specific.dcl_tess_domain);
         if (value == DX11_SM5_OPCODE_DCL_TESS_PARTITIONING)
            CHECK(opcode.specific.dcl_tess_partitioning ==
                     D3D11_SB_TESSELLATOR_PARTITIONING_FRACTIONAL_ODD,
                  "opcode %u: partitioning %u, want 3", value,
                  opcode.specific.dcl_tess_partitioning);
         if (value == DX11_SM5_OPCODE_DCL_TESS_OUTPUT_PRIMITIVE)
            CHECK(opcode.specific.dcl_tess_output_primitive ==
                     D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW,
                  "opcode %u: output primitive %u, want 3", value,
                  opcode.specific.dcl_tess_output_primitive);
         if (value == DX11_SM5_OPCODE_DCL_HS_MAX_TESSFACTOR)
            CHECK(opcode.specific.dcl_hs_max_tessfactor_bits == 3,
                  "opcode %u: max tessfactor bits %u, want 3", value,
                  opcode.specific.dcl_hs_max_tessfactor_bits);
         if (value == DX11_SM5_OPCODE_DCL_HS_FORK_PHASE_INSTANCE_COUNT ||
             value == DX11_SM5_OPCODE_DCL_HS_JOIN_PHASE_INSTANCE_COUNT)
            CHECK(opcode.specific.dcl_hs_phase_instance_count == 3,
                  "opcode %u: phase instance count %u, want 3", value,
                  opcode.specific.dcl_hs_phase_instance_count);
         ++recognized;
      } else if (opcode_is_gs5(value)) {
         /* 流与实例声明按各自的形状解析，字段还要对。 */
         Shader_opcode_free(&opcode);
         parse_gs5_value(value, &parser, &opcode);
         err = Shader_parse_error(&parser);
         CHECK(!err[0], "opcode %u: parse error \"%s\"", value, err);
         CHECK((unsigned)opcode.type == value,
               "opcode %u: parsed as opcode %u", value,
               (unsigned)opcode.type);
         if (value == DX11_SM5_OPCODE_DCL_GS_INSTANCE_COUNT) {
            CHECK(opcode.specific.dcl_gs_instance_count == 3,
                  "opcode %u: instance count %u, want 3", value,
                  opcode.specific.dcl_gs_instance_count);
         } else {
            CHECK(opcode.src[0].base.type == D3D11_SB_OPERAND_TYPE_STREAM &&
                  opcode.src[0].base.index_dim == 1 &&
                  opcode.src[0].base.index[0].imm == 2,
                  "opcode %u: stream operand type %u, %u index dimensions, "
                  "stream %u, want type 16, 1, 2", value,
                  (unsigned)opcode.src[0].base.type,
                  (unsigned)opcode.src[0].base.index_dim,
                  opcode.src[0].base.index[0].imm);
         }
         ++recognized;
      } else if (opcode_is_interface(value)) {
         /* 接口的四条按各自的形状解析，裸 DWORD 字段还要对。 */
         Shader_opcode_free(&opcode);
         parse_interface_value(value, &parser, &opcode);
         err = Shader_parse_error(&parser);
         CHECK(!err[0], "opcode %u: parse error \"%s\"", value, err);
         CHECK((unsigned)opcode.type == value,
               "opcode %u: parsed as opcode %u", value,
               (unsigned)opcode.type);
         if (value == DX11_SM5_OPCODE_DCL_FUNCTION_BODY)
            CHECK(opcode.function_body_id == 5,
                  "opcode %u: function body %u, want 5", value,
                  opcode.function_body_id);
         if (value == DX11_SM5_OPCODE_DCL_FUNCTION_TABLE)
            CHECK(opcode.function_table_id == 3 &&
                  opcode.function_table_count == 2 &&
                  opcode.function_table_bodies[0] == 7 &&
                  opcode.function_table_bodies[1] == 9,
                  "opcode %u: table %u count %u bodies %u/%u, want 3/2/7/9",
                  value, opcode.function_table_id,
                  opcode.function_table_count,
                  opcode.function_table_bodies[0],
                  opcode.function_table_bodies[1]);
         if (value == DX11_SM5_OPCODE_DCL_INTERFACE)
            CHECK(opcode.interface_decl.id == 1 &&
                  opcode.interface_decl.indexed == 1 &&
                  opcode.interface_decl.table_length == 2 &&
                  opcode.interface_decl.array_length == 3 &&
                  opcode.interface_decl.num_tables == 2 &&
                  opcode.interface_decl.tables[0] == 4 &&
                  opcode.interface_decl.tables[1] == 6,
                  "opcode %u: interface %u indexed %u table length %u array %u "
                  "num tables %u ids %u/%u", value, opcode.interface_decl.id,
                  opcode.interface_decl.indexed,
                  opcode.interface_decl.table_length,
                  opcode.interface_decl.array_length,
                  opcode.interface_decl.num_tables,
                  opcode.interface_decl.tables[0],
                  opcode.interface_decl.tables[1]);
         if (value == DX11_SM5_OPCODE_INTERFACE_CALL)
            CHECK(opcode.function_call_index == 1 &&
                  opcode.src[0].base.type == D3D11_SB_OPERAND_TYPE_INTERFACE &&
                  opcode.src[0].base.index_dim == 2 &&
                  opcode.src[0].base.index[0].imm == 0 &&
                  opcode.src[0].base.index[1].imm == 2,
                  "opcode %u: function %u type %u dims %u iface %u array %u, "
                  "want 1/19/2/0/2", value, opcode.function_call_index,
                  (unsigned)opcode.src[0].base.type,
                  (unsigned)opcode.src[0].base.index_dim,
                  opcode.src[0].base.index[0].imm,
                  opcode.src[0].base.index[1].imm);
         ++recognized;
      } else if (opcode_is_debug(value)) {
         CHECK(strstr(err, "debug opcodes") != NULL,
               "opcode %u: debug reason missing: %s", value, err);
         CHECK(strstr(err, number) != NULL,
               "opcode %u: no opcode number in \"%s\"", value, err);
         ++rejected;
      } else {
         CHECK(strstr(err, "unknown opcode") == NULL,
               "opcode %u: called unknown: %s", value, err);
         CHECK(strstr(err, "unsupported opcode") == NULL,
               "opcode %u: called unsupported: %s", value, err);
         CHECK(strstr(err, "missing from the table") == NULL,
               "opcode %u: called missing from the table: %s", value, err);
         CHECK((unsigned)opcode.type == value,
               "opcode %u: parsed as opcode %u", value, (unsigned)opcode.type);
         ++recognized;
      }

      Shader_opcode_free(&opcode);
   }

   /* 抽查几个名字与原因，防止整张表的行错位。外壳的分叉阶段标记按声明
    * 解析，核操作码下标。 */
   parse_hull_decl_value(DX11_SM5_OPCODE_HS_FORK_PHASE, &parser, &opcode);
   CHECK(!Shader_parse_error(&parser)[0],
         "hs fork phase: %s", Shader_parse_error(&parser));
   CHECK((unsigned)opcode.type == DX11_SM5_OPCODE_HS_FORK_PHASE,
         "hs fork phase: parsed as opcode %u", (unsigned)opcode.type);
   Shader_opcode_free(&opcode);
   /* 接口的四条由解析层读懂，字段在上面的全表循环里核过。 */
   parse_interface_value(DX11_SM5_OPCODE_INTERFACE_CALL, &parser, &opcode);
   CHECK(!Shader_parse_error(&parser)[0],
         "interface call: %s", Shader_parse_error(&parser));
   Shader_opcode_free(&opcode);
   parse_opcode_value(DX11_SM5_OPCODE_ABORT, &parser, &opcode);
   CHECK(strstr(Shader_parse_error(&parser),
                "D3D11_SB_OPCODE_ABORT (207)") != NULL,
         "abort reason: %s", Shader_parse_error(&parser));
   Shader_opcode_free(&opcode);
   parse_opcode_value(DX11_SM5_OPCODE_DCL_GS_INSTANCE_COUNT, &parser, &opcode);
   Shader_opcode_free(&opcode);
   /* 实例数声明由解析层读懂，个数在操作码记号后面的 DWORD。 */
   parse_gs5_value(DX11_SM5_OPCODE_DCL_GS_INSTANCE_COUNT, &parser, &opcode);
   CHECK(!Shader_parse_error(&parser)[0],
         "gs instance count: %s", Shader_parse_error(&parser));
   CHECK((unsigned)opcode.type == DX11_SM5_OPCODE_DCL_GS_INSTANCE_COUNT &&
         opcode.specific.dcl_gs_instance_count == 3,
         "gs instance count: opcode %u count %u, want 206/3",
         (unsigned)opcode.type, opcode.specific.dcl_gs_instance_count);
   Shader_opcode_free(&opcode);

   /* 双精度操作码在解析层不回错（回错在翻译层）：按真实的 1 目的 1 源
    * 形状解析 ftod，再按 1 目的 3 源解析 dfma。 */
   {
      struct test_stream s;

      test_stream_init(&s, 5);
      s.code[2] = test_insn_token(DX11_SM5_OPCODE_FTOD, 5);
      s.code[3] = test_dst_mask(D3D10_SB_OPERAND_TYPE_TEMP, TEST_MASK_XZ);
      s.code[4] = 0;
      s.code[5] = test_src_plain(D3D10_SB_OPERAND_TYPE_TEMP);
      s.code[6] = 0;

      CHECK(parse_one_insn(&s, &parser, &opcode), "ftod: parse failed");
      CHECK(!Shader_parse_error(&parser)[0], "ftod: %s", Shader_parse_error(&parser));
      Shader_opcode_free(&opcode);

      test_stream_init(&s, 9);
      s.code[2] = test_insn_token(DX11_1_SM5_OPCODE_DFMA, 9);
      s.code[3] = test_dst_mask(D3D10_SB_OPERAND_TYPE_TEMP, TEST_MASK_XZ);
      s.code[4] = 0;
      for (unsigned i = 5; i <= 10; i += 2) {
         s.code[i] = test_src_plain(D3D10_SB_OPERAND_TYPE_TEMP);
         s.code[i + 1] = 0;
      }

      CHECK(parse_one_insn(&s, &parser, &opcode), "dfma: parse failed");
      CHECK(!Shader_parse_error(&parser)[0], "dfma: %s", Shader_parse_error(&parser));
      Shader_opcode_free(&opcode);
   }

   for (unsigned i = 0; i < ARRAY_SIZE(outside); i++) {
      const char *err;
      char number[24];

      parse_opcode_value(outside[i], &parser, &opcode);
      err = Shader_parse_error(&parser);
      snprintf(number, sizeof number, "%u", outside[i]);
      CHECK(strstr(err, "unknown opcode") != NULL &&
            strstr(err, number) != NULL,
            "outside opcode %u: %s", outside[i], err);
      CHECK(opcode.unsupported, "outside opcode %u: not marked unsupported", outside[i]);
      ++unknown;
      Shader_opcode_free(&opcode);
   }

   /* 只记第一个原因：两条坏指令，原因还是第一条的。 */
   {
      unsigned code[6] = {
         ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(D3D10_SB_PIXEL_SHADER, 5, 0),
         6,
      };
      code[2] = ENCODE_D3D10_SB_OPCODE_TYPE(D3D10_SB_NUM_OPCODES) |
                ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(2);
      code[3] = 0;
      code[4] = ENCODE_D3D10_SB_OPCODE_TYPE(D3D10_SB_NUM_OPCODES + 1) |
                ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(2);
      code[5] = 0;

      Shader_parse_init(&parser, code);
      CHECK(Shader_parse_opcode(&parser, &opcode), "two bad opcodes: first parse failed");
      Shader_opcode_free(&opcode);
      CHECK(Shader_parse_opcode(&parser, &opcode), "two bad opcodes: second parse failed");
      Shader_opcode_free(&opcode);
      CHECK(strstr(Shader_parse_error(&parser), "unknown opcode 236") != NULL,
            "first reason was overwritten: %s", Shader_parse_error(&parser));
   }

   fprintf(stdout,
           "opcode table: %u values, %u recognized, %u rejected, %u feedback, %u outside\n",
           D3D10_SB_NUM_OPCODES, recognized, rejected, feedback, unknown);
}

/* -------------------------------------------------------------------------
 * 位运算组：常量输入核值。
 *
 * 语料是 fxc 编的（文件头第 5 条），但位宽 0、偏移 ≥32、多目的这类形状 fxc
 * 不一定会发；按格式手写，仍然用 WDK 的 ENCODE_* 宏拼 token。
 * 输出 o0 是 SV_Position，o1 是 VAR0；值在 tgsi_to_nir 之后取常量折叠的结果。
 * ------------------------------------------------------------------------- */

struct bits_prog {
   unsigned code[128];
   unsigned n;
   unsigned ins;
};

static void
bits_put(struct bits_prog *p, unsigned v)
{
   p->code[p->n++] = v;
}

static void
bits_i_begin(struct bits_prog *p, D3D10_SB_OPCODE_TYPE type)
{
   p->ins = p->n;
   bits_put(p, ENCODE_D3D10_SB_OPCODE_TYPE(type));
}

static void
bits_i_end(struct bits_prog *p)
{
   p->code[p->ins] |=
      ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(p->n - p->ins);
}

/* 目的操作数：4 分量、写全部、一维立即数下标。 */
static void
bits_dst(struct bits_prog *p, D3D10_SB_OPERAND_TYPE type, unsigned index)
{
   bits_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(type) |
               ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                  D3D10_SB_OPERAND_4_COMPONENT) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                  D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(
                  D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL) |
               ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                  D3D10_SB_OPERAND_INDEX_1D) |
               ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                  0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   bits_put(p, index);
}

/* 源操作数：4 分量立即数。 */
static void
bits_imm(struct bits_prog *p, const unsigned *v)
{
   bits_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(
                  D3D10_SB_OPERAND_TYPE_IMMEDIATE32) |
               ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                  D3D10_SB_OPERAND_4_COMPONENT) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                  D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
               ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                  D3D10_SB_OPERAND_INDEX_0D));
   bits_put(p, v[0]);
   bits_put(p, v[1]);
   bits_put(p, v[2]);
   bits_put(p, v[3]);
}

/* 一条 vs_5_0 程序：声明 o0 为 SV_Position（两个目的时 o1 为 VAR0），把指令
 * 写到 r0/r1，再搬到输出。所有源都是 4 分量立即数，imm 按源操作数顺序平铺。 */
static void
gen_bits_shader(struct bits_prog *p, D3D10_SB_OPCODE_TYPE type,
                unsigned num_dst, unsigned num_src, const unsigned *imm)
{
   p->n = 0;
   bits_put(p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                   D3D10_SB_VERTEX_SHADER, 5, 0));
   bits_put(p, 0);   /* 程序总长最后填 */

   bits_i_begin(p, D3D10_SB_OPCODE_DCL_TEMPS);
   bits_put(p, 2);
   bits_i_end(p);

   bits_i_begin(p, D3D10_SB_OPCODE_DCL_OUTPUT_SIV);
   bits_dst(p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0);
   bits_put(p, ENCODE_D3D10_SB_NAME(D3D10_SB_NAME_POSITION));
   bits_i_end(p);

   if (num_dst > 1) {
      bits_i_begin(p, D3D10_SB_OPCODE_DCL_OUTPUT);
      bits_dst(p, D3D10_SB_OPERAND_TYPE_OUTPUT, 1);
      bits_i_end(p);
   }

   bits_i_begin(p, type);
   for (unsigned i = 0; i < num_dst; i++)
      bits_dst(p, D3D10_SB_OPERAND_TYPE_TEMP, i);
   for (unsigned i = 0; i < num_src; i++)
      bits_imm(p, imm + i * 4);
   bits_i_end(p);

   for (unsigned i = 0; i < num_dst; i++) {
      bits_i_begin(p, D3D10_SB_OPCODE_MOV);
      bits_dst(p, D3D10_SB_OPERAND_TYPE_OUTPUT, i);
      bits_put(p, test_src_plain(D3D10_SB_OPERAND_TYPE_TEMP));
      bits_put(p, i);
      bits_i_end(p);
   }

   bits_i_begin(p, D3D10_SB_OPCODE_RET);
   bits_i_end(p);

   p->code[1] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_LENGTH(p->n);
}

/* 4 个分量填同一个值。 */
static void
fill4(unsigned *v, unsigned value)
{
   for (unsigned i = 0; i < 4; i++)
      v[i] = value;
}

/* 运行整链，核对 o0（必要时 o1）的折叠常量。 */
static void
check_bits_shader(const char *name, D3D10_SB_OPCODE_TYPE type,
                  unsigned num_src, const unsigned *imm,
                  const unsigned *want0, const unsigned *want1)
{
   static struct bits_prog p;
   struct chain_result r;

   gen_bits_shader(&p, type, want1 ? 2 : 1, num_src, imm);
   run_chain(name, p.code, &r);

   CHECK(!r.xlate_failed, "%s: translation failed (%s)", name,
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir_done && !r.nir_failed, "%s: tgsi_to_nir failed (%s)", name,
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.pan_done && r.pan_ok, "%s: panfrost compile failed", name);
   CHECK(r.pan.bytes > 0, "%s: empty binary", name);

   CHECK(r.out_const[0], "%s: o0 is not a folded constant", name);
   if (r.out_const[0]) {
      for (unsigned k = 0; k < 4; k++) {
         CHECK(r.out[0][k] == want0[k], "%s: o0.%c = 0x%08x, want 0x%08x",
               name, "xyzw"[k], r.out[0][k], want0[k]);
      }
   }

   if (want1) {
      CHECK(r.out_const[1], "%s: o1 is not a folded constant", name);
      if (r.out_const[1]) {
         for (unsigned k = 0; k < 4; k++) {
            CHECK(r.out[1][k] == want1[k], "%s: o1.%c = 0x%08x, want 0x%08x",
                  name, "xyzw"[k], r.out[1][k], want1[k]);
         }
      }
   }

   fprintf(stdout, "bits %s: o0=0x%08x%s\n", name, r.out[0][0],
           want1 ? " (+o1)" : "");
}

/* msad 按 fxc 编探针 sm5_bits 的原样形状：
 *   msad r1.xyzw, r1.xxxx, r3.xyzw, r5.xyzw
 * 参考值在 r1.x、按 .xxxx 读，目的又是 r1；源 r3 是 4 个窗口，累计 r5。
 * 取值是开发板上线程 0 的输入：参考 0x80000001，窗口由 0x0F0F0F0F 与
 * 0x25A5A5A4 拼成，累计 0。开发板实测：按 8 字节语义翻译时第 17 个字（m.y）得 0x7f，
 * WARP 得 0x32。四个分量应是 {127, 50, 51, 51}；逐分量写目的的实现会在
 * 写完 r1.x 之后读到改过的参考值。 */
static void
check_msad_fxc_shape(void)
{
   static const unsigned ref[4] = {0x80000001u, 0, 0, 0};
   static const unsigned win[4] = {0x0f0f0f0fu, 0xa40f0f0fu, 0xa5a40f0fu,
                                   0xa5a5a40fu};
   static const unsigned acc[4] = {0, 0, 0, 0};
   static const unsigned want[4] = {127, 50, 51, 51};
   static struct bits_prog p;
   static const struct {
      unsigned reg;
      const unsigned *value;
   } movs[3] = {{1, ref}, {3, win}, {5, acc}};
   struct chain_result r;

   p.n = 0;
   bits_put(&p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                   D3D10_SB_VERTEX_SHADER, 5, 0));
   bits_put(&p, 0);   /* 程序总长最后填 */

   bits_i_begin(&p, D3D10_SB_OPCODE_DCL_TEMPS);
   bits_put(&p, 6);
   bits_i_end(&p);

   bits_i_begin(&p, D3D10_SB_OPCODE_DCL_OUTPUT_SIV);
   bits_dst(&p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0);
   bits_put(&p, ENCODE_D3D10_SB_NAME(D3D10_SB_NAME_POSITION));
   bits_i_end(&p);

   for (unsigned i = 0; i < 3; i++) {
      bits_i_begin(&p, D3D10_SB_OPCODE_MOV);
      bits_dst(&p, D3D10_SB_OPERAND_TYPE_TEMP, movs[i].reg);
      bits_imm(&p, movs[i].value);
      bits_i_end(&p);
   }

   bits_i_begin(&p, DX11_1_SM5_OPCODE_MSAD);
   bits_dst(&p, D3D10_SB_OPERAND_TYPE_TEMP, 1);
   bits_put(&p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
                ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                   D3D10_SB_OPERAND_4_COMPONENT) |
                ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                   D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
                ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(
                   D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X,
                   D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X) |
                ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                   D3D10_SB_OPERAND_INDEX_1D) |
                ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                   0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   bits_put(&p, 1);
   bits_put(&p, test_src_plain(D3D10_SB_OPERAND_TYPE_TEMP));
   bits_put(&p, 3);
   bits_put(&p, test_src_plain(D3D10_SB_OPERAND_TYPE_TEMP));
   bits_put(&p, 5);
   bits_i_end(&p);

   bits_i_begin(&p, D3D10_SB_OPCODE_MOV);
   bits_dst(&p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0);
   bits_put(&p, test_src_plain(D3D10_SB_OPERAND_TYPE_TEMP));
   bits_put(&p, 1);
   bits_i_end(&p);

   bits_i_begin(&p, D3D10_SB_OPCODE_RET);
   bits_i_end(&p);
   p.code[1] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_LENGTH(p.n);

   run_chain("bits_msad_fxc_shape", p.code, &r);
   CHECK(!r.xlate_failed && r.nir_done && !r.nir_failed,
         "bits_msad_fxc_shape: chain failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.pan_done && r.pan_ok, "bits_msad_fxc_shape: panfrost compile failed");
   CHECK(r.out_const[0], "bits_msad_fxc_shape: o0 is not a folded constant");
   if (r.out_const[0]) {
      for (unsigned k = 0; k < 4; k++) {
         CHECK(r.out[0][k] == want[k], "bits_msad_fxc_shape: o0.%c = %u, want %u",
               "xyzw"[k], r.out[0][k], want[k]);
      }
   }
   fprintf(stdout, "bits bits_msad_fxc_shape: o0={%u,%u,%u,%u}\n", r.out[0][0],
           r.out[0][1], r.out[0][2], r.out[0][3]);
}

static void
run_bits_tests(void)
{
   unsigned imm[16], want0[4], want1[4];
   unsigned cases = 0;

   /* countbits：0xf0f00001 有 9 个 1。 */
   fill4(imm, 0xf0f00001u);
   fill4(want0, 9);
   check_bits_shader("bits_countbits", DX10_SM5_OPCODE_COUNTBITS, 1, imm,
                     want0, NULL);
   ++cases;

   /* bfrev：1 反过来是最高位。 */
   fill4(imm, 1);
   fill4(want0, 0x80000000u);
   check_bits_shader("bits_bfrev", DX10_SM5_OPCODE_BFREV, 1, imm,
                     want0, NULL);
   ++cases;

   /* firstbit_lo：从最低位数起，bit 8 是 8；没有 1 时是 -1。 */
   fill4(imm, 0x100);
   fill4(want0, 8);
   check_bits_shader("bits_firstbit_lo", DX10_SM5_OPCODE_FIRSTBIT_LO, 1, imm,
                     want0, NULL);
   fill4(imm, 0);
   fill4(want0, 0xffffffffu);
   check_bits_shader("bits_firstbit_lo_zero", DX10_SM5_OPCODE_FIRSTBIT_LO, 1,
                     imm, want0, NULL);
   cases += 2;

   /* firstbit_hi：D3D 从最高位数起，bit 8 → 31 - 8 = 23；没有 1 时是 -1。 */
   fill4(imm, 0x100);
   fill4(want0, 23);
   check_bits_shader("bits_firstbit_hi", DX10_SM5_OPCODE_FIRSTBIT_HI, 1, imm,
                     want0, NULL);
   fill4(imm, 0);
   fill4(want0, 0xffffffffu);
   check_bits_shader("bits_firstbit_hi_zero", DX10_SM5_OPCODE_FIRSTBIT_HI, 1,
                     imm, want0, NULL);
   cases += 2;

   /* firstbit_shi：负数从最高位找与符号位不同的位。0xfffffff0 最高的 0 是
    * bit 3 → 31 - 3 = 28；0x100 是正数 → 23；0 与 -1 全是同一位 → -1。 */
   fill4(imm, 0x100);
   fill4(want0, 23);
   check_bits_shader("bits_firstbit_shi_pos", DX10_SM5_OPCODE_FIRSTBIT_SHI, 1,
                     imm, want0, NULL);
   fill4(imm, 0xfffffff0u);
   fill4(want0, 28);
   check_bits_shader("bits_firstbit_shi_neg", DX10_SM5_OPCODE_FIRSTBIT_SHI, 1,
                     imm, want0, NULL);
   fill4(imm, 0xffffffffu);
   fill4(want0, 0xffffffffu);
   check_bits_shader("bits_firstbit_shi_all_ones", DX10_SM5_OPCODE_FIRSTBIT_SHI,
                     1, imm, want0, NULL);
   fill4(imm, 0);
   fill4(want0, 0xffffffffu);
   check_bits_shader("bits_firstbit_shi_zero", DX10_SM5_OPCODE_FIRSTBIT_SHI, 1,
                     imm, want0, NULL);
   cases += 4;

   /* ubfe：位宽 8、偏移 4，0xf0f0f0f0 的 bit 4..11 是 0x0f；
    * 位宽 0 给 0；偏移 33 只取低 5 位 = 1，位宽 4 取 0xffffffff 的 bit 1..4。 */
   fill4(imm, 8);
   fill4(imm + 4, 4);
   fill4(imm + 8, 0xf0f0f0f0u);
   fill4(want0, 0x0f);
   check_bits_shader("bits_ubfe", DX10_SM5_OPCODE_UBFE, 3, imm, want0, NULL);

   fill4(imm, 0);
   fill4(imm + 4, 4);
   fill4(imm + 8, 0xffffffffu);
   fill4(want0, 0);
   check_bits_shader("bits_ubfe_width0", DX10_SM5_OPCODE_UBFE, 3, imm,
                     want0, NULL);

   fill4(imm, 4);
   fill4(imm + 4, 33);
   fill4(imm + 8, 0xffffffffu);
   fill4(want0, 0x0f);
   check_bits_shader("bits_ubfe_offset33", DX10_SM5_OPCODE_UBFE, 3, imm,
                     want0, NULL);
   cases += 3;

   /* ibfe：0xffffff00 的 bit 8..15 是 0xff，按 8 位符号扩展到 -1；
    * 0x80000000 的 bit 28..31 是 0x8，符号扩展到 0xfffffff8；位宽 0 给 0。 */
   fill4(imm, 8);
   fill4(imm + 4, 8);
   fill4(imm + 8, 0xffffff00u);
   fill4(want0, 0xffffffffu);
   check_bits_shader("bits_ibfe_neg", DX10_SM5_OPCODE_IBFE, 3, imm,
                     want0, NULL);

   fill4(imm, 4);
   fill4(imm + 4, 28);
   fill4(imm + 8, 0x80000000u);
   fill4(want0, 0xfffffff8u);
   check_bits_shader("bits_ibfe_sign_bit", DX10_SM5_OPCODE_IBFE, 3, imm,
                     want0, NULL);

   fill4(imm, 0);
   fill4(imm + 4, 8);
   fill4(imm + 8, 0xffffffffu);
   fill4(want0, 0);
   check_bits_shader("bits_ibfe_width0", DX10_SM5_OPCODE_IBFE, 3, imm,
                     want0, NULL);
   cases += 3;

   /* bfi：位宽 8、偏移 4，把 0xab 插进 0x000000ff 得 0xabf；位宽 0 保留底值；
    * 偏移 33 只取低 5 位 = 1。 */
   fill4(imm, 8);
   fill4(imm + 4, 4);
   fill4(imm + 8, 0xab);
   fill4(imm + 12, 0xff);
   fill4(want0, 0xabf);
   check_bits_shader("bits_bfi", DX10_SM5_OPCODE_BFI, 4, imm, want0, NULL);

   fill4(imm, 0);
   fill4(imm + 4, 4);
   fill4(imm + 8, 0xab);
   fill4(imm + 12, 0xff);
   fill4(want0, 0xff);
   check_bits_shader("bits_bfi_width0", DX10_SM5_OPCODE_BFI, 4, imm,
                     want0, NULL);

   fill4(imm, 2);
   fill4(imm + 4, 33);
   fill4(imm + 8, 3);
   fill4(imm + 12, 0xfffffff0u);
   fill4(want0, 0xfffffff6u);
   check_bits_shader("bits_bfi_offset33", DX10_SM5_OPCODE_BFI, 4, imm,
                     want0, NULL);
   cases += 3;

   /* 位宽 + 偏移 ≥ 32（位宽 16、偏移 24）：D3D 定义为把 src 右移 24 位
    *（ibfe 算术、ubfe 逻辑），bfi 的掩码截在第 31 位
    *（D3D11 功能规范 22.11.2、22.11.6、22.11.11 的伪代码，脚本算出）：
    *   ibfe(16, 24, 0x80123456) = 0xffffff80；
    *   ubfe(16, 24, 0x80123456) = 0x80；
    *   bfi(16, 24, 0xab, 0x12345678) = 0xab345678。 */
   fill4(imm, 16);
   fill4(imm + 4, 24);
   fill4(imm + 8, 0x80123456u);
   fill4(want0, 0xffffff80u);
   check_bits_shader("bits_ibfe_past_bit31", DX10_SM5_OPCODE_IBFE, 3, imm,
                     want0, NULL);

   fill4(want0, 0x80u);
   check_bits_shader("bits_ubfe_past_bit31", DX10_SM5_OPCODE_UBFE, 3, imm,
                     want0, NULL);

   fill4(imm, 16);
   fill4(imm + 4, 24);
   fill4(imm + 8, 0xab);
   fill4(imm + 12, 0x12345678u);
   fill4(want0, 0xab345678u);
   check_bits_shader("bits_bfi_past_bit31", DX10_SM5_OPCODE_BFI, 4, imm,
                     want0, NULL);
   cases += 3;

   /* swapc：cond 非 0 交换两个目的，0 保持不变。 */
   fill4(imm, 1);
   fill4(imm + 4, 0x11111111u);
   fill4(imm + 8, 0x22222222u);
   fill4(want0, 0x22222222u);
   fill4(want1, 0x11111111u);
   check_bits_shader("bits_swapc_one", DX10_SM5_OPCODE_SWAPC, 3, imm,
                     want0, want1);

   fill4(imm, 0);
   fill4(imm + 4, 0x11111111u);
   fill4(imm + 8, 0x22222222u);
   fill4(want0, 0x11111111u);
   fill4(want1, 0x22222222u);
   check_bits_shader("bits_swapc_zero", DX10_SM5_OPCODE_SWAPC, 3, imm,
                     want0, want1);
   cases += 2;

   /* uaddc：进位是 0/1；0xffffffff + 1 与 0x80000000 + 0x80000000 都进位。 */
   fill4(imm, 0xffffffffu);
   fill4(imm + 4, 1);
   fill4(want0, 0);
   fill4(want1, 1);
   check_bits_shader("bits_uaddc_carry", DX11_SM5_OPCODE_UADDC, 2, imm,
                     want0, want1);

   fill4(imm, 5);
   fill4(imm + 4, 7);
   fill4(want0, 12);
   fill4(want1, 0);
   check_bits_shader("bits_uaddc_no_carry", DX11_SM5_OPCODE_UADDC, 2, imm,
                     want0, want1);

   fill4(imm, 0x80000000u);
   fill4(imm + 4, 0x80000000u);
   fill4(want0, 0);
   fill4(want1, 1);
   check_bits_shader("bits_uaddc_carry_msb", DX11_SM5_OPCODE_UADDC, 2, imm,
                     want0, want1);
   cases += 3;

   /* usubb：借位是 0/1；3 - 5 借位且差按模 2^32。 */
   fill4(imm, 3);
   fill4(imm + 4, 5);
   fill4(want0, 0xfffffffeu);
   fill4(want1, 1);
   check_bits_shader("bits_usubb_borrow", DX11_SM5_OPCODE_USUBB, 2, imm,
                     want0, want1);

   fill4(imm, 5);
   fill4(imm + 4, 3);
   fill4(want0, 2);
   fill4(want1, 0);
   check_bits_shader("bits_usubb_no_borrow", DX11_SM5_OPCODE_USUBB, 2, imm,
                     want0, want1);

   fill4(imm, 0);
   fill4(imm + 4, 0);
   fill4(want0, 0);
   fill4(want1, 0);
   check_bits_shader("bits_usubb_equal", DX11_SM5_OPCODE_USUBB, 2, imm,
                     want0, want1);
   cases += 3;

    /* f16tof32：源的半精度位 0x3c00 是 1.0，0xc000 是 -2.0；
     * 次正规 0x0001 是 2^-24，0x03ff 是 1023 × 2^-24；
     * 0x7c00 / 0xfc00 是 ±Inf，0x7e00 是 NaN；0x8000 是 -0；
     * 源的高位不参与（0xdead3c00 仍是 1.0）。 */
    fill4(imm, 0x3c00);
    fill4(want0, 0x3f800000u);
    check_bits_shader("bits_f16tof32_one", DX10_SM5_OPCODE_F16TOF32, 1, imm,
                      want0, NULL);

    fill4(imm, 0xc000);
    fill4(want0, 0xc0000000u);
    check_bits_shader("bits_f16tof32_neg", DX10_SM5_OPCODE_F16TOF32, 1, imm,
                      want0, NULL);

    fill4(imm, 0x0001);
    fill4(want0, 0x33800000u);
    check_bits_shader("bits_f16tof32_denorm_min", DX10_SM5_OPCODE_F16TOF32, 1,
                      imm, want0, NULL);

    fill4(imm, 0x03ff);
    fill4(want0, 0x387fc000u);
    check_bits_shader("bits_f16tof32_denorm_max", DX10_SM5_OPCODE_F16TOF32, 1,
                      imm, want0, NULL);

    fill4(imm, 0x7c00);
    fill4(want0, 0x7f800000u);
    check_bits_shader("bits_f16tof32_inf", DX10_SM5_OPCODE_F16TOF32, 1, imm,
                      want0, NULL);

    fill4(imm, 0xfc00);
    fill4(want0, 0xff800000u);
    check_bits_shader("bits_f16tof32_neg_inf", DX10_SM5_OPCODE_F16TOF32, 1,
                      imm, want0, NULL);

    fill4(imm, 0x7e00);
    fill4(want0, 0x7fc00000u);
    check_bits_shader("bits_f16tof32_nan", DX10_SM5_OPCODE_F16TOF32, 1, imm,
                      want0, NULL);

    fill4(imm, 0x8000);
    fill4(want0, 0x80000000u);
    check_bits_shader("bits_f16tof32_neg_zero", DX10_SM5_OPCODE_F16TOF32, 1,
                      imm, want0, NULL);

    fill4(imm, 0xdead3c00u);
    fill4(want0, 0x3f800000u);
    check_bits_shader("bits_f16tof32_high_bits", DX10_SM5_OPCODE_F16TOF32, 1,
                      imm, want0, NULL);
    cases += 9;

    /* f32tof16：向零舍入，结果只在低 16 位。
     * 1.0 给 0x3c00；1.0 + 3×2^-11 的尾数有 1.5 个半精度单位，截断给
     * 0x3c01（四舍五入会给 0x3c02）；-2.0 给 0xc000；±Inf 给 ±Inf；
     * NaN 给静默 NaN；2^16 超出 f16 范围给 +Inf；2^-24 冲刷成 +0；
     * -0.0 保留符号。 */
    fill4(imm, 0x3f800000u);
    fill4(want0, 0x3c00);
    check_bits_shader("bits_f32tof16_one", DX10_SM5_OPCODE_F32TOF16, 1, imm,
                      want0, NULL);

    fill4(imm, 0x3f803000u);
    fill4(want0, 0x3c01);
    check_bits_shader("bits_f32tof16_trunc", DX10_SM5_OPCODE_F32TOF16, 1, imm,
                      want0, NULL);

    fill4(imm, 0xc0000000u);
    fill4(want0, 0xc000);
    check_bits_shader("bits_f32tof16_neg", DX10_SM5_OPCODE_F32TOF16, 1, imm,
                      want0, NULL);

    fill4(imm, 0x7f800000u);
    fill4(want0, 0x7c00);
    check_bits_shader("bits_f32tof16_inf", DX10_SM5_OPCODE_F32TOF16, 1, imm,
                      want0, NULL);

    fill4(imm, 0xff800000u);
    fill4(want0, 0xfc00);
    check_bits_shader("bits_f32tof16_neg_inf", DX10_SM5_OPCODE_F32TOF16, 1,
                      imm, want0, NULL);

    fill4(imm, 0x7fc00000u);
    fill4(want0, 0x7e00);
    check_bits_shader("bits_f32tof16_nan", DX10_SM5_OPCODE_F32TOF16, 1, imm,
                      want0, NULL);

    fill4(imm, 0x47800000u);
    fill4(want0, 0x7c00);
    check_bits_shader("bits_f32tof16_overflow", DX10_SM5_OPCODE_F32TOF16, 1,
                      imm, want0, NULL);

    fill4(imm, 0x33800000u);
    fill4(want0, 0);
    check_bits_shader("bits_f32tof16_denorm_flush", DX10_SM5_OPCODE_F32TOF16,
                      1, imm, want0, NULL);

    fill4(imm, 0x80000000u);
    fill4(want0, 0x8000);
    check_bits_shader("bits_f32tof16_neg_zero", DX10_SM5_OPCODE_F32TOF16, 1,
                      imm, want0, NULL);
    cases += 9;

    /* rcp：0 给 +Inf，-2 给 -0.5，+Inf 给 +0，-0 给 -Inf。 */
    fill4(imm, 0);
    fill4(want0, 0x7f800000u);
    check_bits_shader("bits_rcp_zero", DX10_SM5_OPCODE_RCP, 1, imm, want0,
                      NULL);

    fill4(imm, 0xc0000000u);
    fill4(want0, 0xbf000000u);
    check_bits_shader("bits_rcp_negative", DX10_SM5_OPCODE_RCP, 1, imm, want0,
                      NULL);

    fill4(imm, 0x7f800000u);
    fill4(want0, 0);
    check_bits_shader("bits_rcp_inf", DX10_SM5_OPCODE_RCP, 1, imm, want0,
                      NULL);

    fill4(imm, 0x80000000u);
    fill4(want0, 0xff800000u);
    check_bits_shader("bits_rcp_neg_zero", DX10_SM5_OPCODE_RCP, 1, imm, want0,
                      NULL);
    cases += 4;

    /* msad 是逐分量运算：目的第 c 个分量只看三个源的第 c 个分量。
     * HLSL 文档的 msad4 示例（参考 0xA100B2C3、源 0xD7B0C372/0x4F57C2A3、
     * 累计 {1,2,3,4} 得 {153,6,92,113}）到了字节码里，fxc 已经把参考值复制到
     * 4 个分量、把 8 字节源拼成 4 个窗口 (lo >> 8c) | (hi << (32 - 8c))，
     * 所以 msad 的源 1 是下面 4 个窗口。参考字节 0 的那一项不计差，参考全 0
     * 时结果就是累计值；全 0xff 参考与全 0 源的最大差是 4×255。 */
    fill4(imm, 0xa100b2c3u);
    imm[4] = 0xd7b0c372u;
    imm[5] = 0xa3d7b0c3u;
    imm[6] = 0xc2a3d7b0u;
    imm[7] = 0x57c2a3d7u;
    imm[8] = 1;
    imm[9] = 2;
    imm[10] = 3;
    imm[11] = 4;
    want0[0] = 153;
    want0[1] = 6;
    want0[2] = 92;
    want0[3] = 113;
    check_bits_shader("bits_msad_doc_example", DX11_1_SM5_OPCODE_MSAD, 3, imm,
                      want0, NULL);

    fill4(imm, 0);
    fill4(imm + 4, 0xffffffffu);
    fill4(imm + 8, 0xffffffffu);
    imm[8] = 1;
    imm[9] = 2;
    imm[10] = 3;
    imm[11] = 4;
    want0[0] = 1;
    want0[1] = 2;
    want0[2] = 3;
    want0[3] = 4;
    check_bits_shader("bits_msad_masked", DX11_1_SM5_OPCODE_MSAD, 3, imm,
                      want0, NULL);

    fill4(imm, 0xffffffffu);
    fill4(imm + 4, 0);
    fill4(imm + 8, 0);
    fill4(want0, 1020);
    check_bits_shader("bits_msad_max_byte_diff", DX11_1_SM5_OPCODE_MSAD, 3,
                      imm, want0, NULL);

    /* 每个分量的参考值不同，各分量只差在自己的那个字节上（差 2），累计值
     * 也各不相同：只取参考值 .x 的实现在 y、z、w 上得不到 2。 */
    imm[0] = 0x00000001u;
    imm[1] = 0x00000100u;
    imm[2] = 0x00010000u;
    imm[3] = 0x01000000u;
    imm[4] = 0x00000003u;
    imm[5] = 0x00000300u;
    imm[6] = 0x00030000u;
    imm[7] = 0x03000000u;
    imm[8] = 10;
    imm[9] = 20;
    imm[10] = 30;
    imm[11] = 40;
    want0[0] = 12;
    want0[1] = 22;
    want0[2] = 32;
    want0[3] = 42;
    check_bits_shader("bits_msad_per_component", DX11_1_SM5_OPCODE_MSAD, 3,
                      imm, want0, NULL);
    cases += 4;

    check_msad_fxc_shape();
    ++cases;

   fprintf(stdout, "bits: %u constant-folded cases\n", cases);
}

/* -------------------------------------------------------------------------
 * 双精度与调试指令：逐条回错，原因含操作码名与编号。
 * 语料 reject_double 只走到第一条双精度指令，其余 18 条与 abort、
 * debug_break 用手写 token 流补；流里只有一条指令，操作数个数照解析表。
 * ------------------------------------------------------------------------- */
static void
run_reject_opcode_tests(void)
{
   static const struct {
      const char *name;
      D3D10_SB_OPCODE_TYPE type;
      unsigned num_src;
      unsigned number;
   } cases[] = {
      {"D3D11_SB_OPCODE_DADD", DX11_SM5_OPCODE_DADD, 2, 191},
      {"D3D11_SB_OPCODE_DMAX", DX11_SM5_OPCODE_DMAX, 2, 192},
      {"D3D11_SB_OPCODE_DMIN", DX11_SM5_OPCODE_DMIN, 2, 193},
      {"D3D11_SB_OPCODE_DMUL", DX11_SM5_OPCODE_DMUL, 2, 194},
      {"D3D11_SB_OPCODE_DEQ", DX11_SM5_OPCODE_DEQ, 2, 195},
      {"D3D11_SB_OPCODE_DGE", DX11_SM5_OPCODE_DGE, 2, 196},
      {"D3D11_SB_OPCODE_DLT", DX11_SM5_OPCODE_DLT, 2, 197},
      {"D3D11_SB_OPCODE_DNE", DX11_SM5_OPCODE_DNE, 2, 198},
      {"D3D11_SB_OPCODE_DMOV", DX11_SM5_OPCODE_DMOV, 1, 199},
      {"D3D11_SB_OPCODE_DMOVC", DX11_SM5_OPCODE_DMOVC, 3, 200},
      {"D3D11_SB_OPCODE_DTOF", DX11_SM5_OPCODE_DTOF, 1, 201},
      {"D3D11_SB_OPCODE_FTOD", DX11_SM5_OPCODE_FTOD, 1, 202},
      {"D3D11_1_SB_OPCODE_DDIV", DX11_1_SM5_OPCODE_DDIV, 2, 210},
      {"D3D11_1_SB_OPCODE_DFMA", DX11_1_SM5_OPCODE_DFMA, 3, 211},
      {"D3D11_1_SB_OPCODE_DRCP", DX11_1_SM5_OPCODE_DRCP, 1, 212},
      {"D3D11_1_SB_OPCODE_DTOI", DX11_1_SM5_OPCODE_DTOI, 1, 214},
      {"D3D11_1_SB_OPCODE_DTOU", DX11_1_SM5_OPCODE_DTOU, 1, 215},
      {"D3D11_1_SB_OPCODE_ITOD", DX11_1_SM5_OPCODE_ITOD, 1, 216},
      {"D3D11_1_SB_OPCODE_UTOD", DX11_1_SM5_OPCODE_UTOD, 1, 217},
   };
   struct chain_result r;
   struct bits_prog p;
   char number[16];

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      unsigned zero[4] = {0, 0, 0, 0};

      p.n = 0;
      bits_put(&p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                      D3D10_SB_PIXEL_SHADER, 5, 0));
      bits_put(&p, 0);   /* 程序总长最后填 */
      bits_i_begin(&p, cases[i].type);
      bits_dst(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0);
      for (unsigned s = 0; s < cases[i].num_src; s++)
         bits_imm(&p, zero);
      bits_i_end(&p);
      p.code[1] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_LENGTH(p.n);

      run_chain(cases[i].name, p.code, &r);
      snprintf(number, sizeof number, "(%u)", cases[i].number);
      CHECK(r.xlate_failed, "%s: translation did not fail", cases[i].name);
      CHECK(r.fail_reason && strstr(r.fail_reason, cases[i].name),
            "%s: reason \"%s\"", cases[i].name,
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.fail_reason && strstr(r.fail_reason, number),
            "%s: reason \"%s\"", cases[i].name,
            r.fail_reason ? r.fail_reason : "?");
      fprintf(stdout, "reject %s (%u): %s\n", cases[i].name, cases[i].number,
              r.fail_reason ? r.fail_reason : "?");
   }

   /* abort 与 debug_break 由解析层回错，原因同样含名字与编号。 */
   for (unsigned i = 0; i < 2; i++) {
      const char *name = i ? "D3D11_SB_OPCODE_DEBUG_BREAK"
                           : "D3D11_SB_OPCODE_ABORT";
      D3D10_SB_OPCODE_TYPE type = i ? DX11_SM5_OPCODE_DEBUG_BREAK
                                    : DX11_SM5_OPCODE_ABORT;
      unsigned code[3];

      code[0] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
         D3D10_SB_PIXEL_SHADER, 5, 0);
      code[1] = 3;
      code[2] = ENCODE_D3D10_SB_OPCODE_TYPE(type) |
                ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(1);

      run_chain(name, code, &r);
      snprintf(number, sizeof number, "(%u)", (unsigned)type);
      CHECK(r.xlate_failed, "%s: translation did not fail", name);
      CHECK(r.fail_reason && strstr(r.fail_reason, name),
            "%s: reason \"%s\"", name, r.fail_reason ? r.fail_reason : "?");
      CHECK(r.fail_reason && strstr(r.fail_reason, number),
            "%s: reason \"%s\"", name, r.fail_reason ? r.fail_reason : "?");
      fprintf(stdout, "reject %s: %s\n", name,
              r.fail_reason ? r.fail_reason : "?");
   }

   fprintf(stdout,
           "reject: %u double-precision opcodes and 2 debug opcodes rejected "
           "with name and number\n",
           (unsigned)(sizeof(cases) / sizeof(cases[0])));
}


/* -------------------------------------------------------------------------
 * 导数与采样变体。
 *
 * 导数与取样都不能常量折叠，所以核 NIR：导数 intrinsic 的名字、gather4 的
 * 分量与比较值、偏移是常量还是来自寄存器；再由 run_chain 确认 panfrost 编译
 * 成功。偏移有两种来源，都是 fxc 编出的语料：立即数走 gather4/ld 的扩展记号
 * （sample_gather_offset、sample_load_offset）；寄存器偏移取自 TEXCOORD 输入
 * （sample_gather_po、sample_gather_po_c，fxc 编成 gather4_po_indexable）。
 * 手写 token 流只补非法与边界情形（3D 目标、bufinfo 用在 2D 上）。
 * ------------------------------------------------------------------------- */

struct sample_probe {
   unsigned ddx, ddx_fine, ddy, ddy_fine;
   unsigned tg4, tg4_shadow, tg4_comparator;
   unsigned tg4_offset, tg4_offset_const;
   unsigned tg4_component_mask;
   unsigned txf, txf_buffer, txf_offset, txf_offset_const;
   unsigned txs_buffer;
   unsigned txs_buffer_slot[4];   /* 缓冲 txs 的 texture_index（采样视图槽） */
   /* 插值的三种位置与覆盖输入。 */
   unsigned interp_centroid, interp_sample, interp_offset;
   unsigned interp_sample_index1;     /* eval_sample_index 的采样号是 1 */
   unsigned interp_offset_const;      /* eval_snapped 的偏移折成了常量 */
   double interp_offset_x, interp_offset_y;
   unsigned sample_mask_loads;        /* load_sample_mask_in */
   unsigned depth_layout;             /* info.fs.depth_layout（GE/LE） */
   bool early_fragment_tests;         /* info.fs.early_fragment_tests */
   bool stencil_output;               /* 有 FRAG_RESULT_STENCIL 输出 */
   /* 组内共享内存的常量字节偏移，用来核原始与结构化的地址算法。 */
   unsigned tgsm_loads, tgsm_stores;
   unsigned tgsm_load_offset[2], tgsm_store_offset[2];
   /* 图像取数、写入与尺寸；槽位号、格式、维度与前几条的常量坐标。 */
   unsigned image_loads, image_stores, image_sizes;
   unsigned image_slot[8], image_format[8], image_dim[8];
   unsigned image_coord[8];        /* 常量坐标 .x；不是常量记 ~0u */
   unsigned image_size_slot[4];
   /* 写入的槽位、格式、维度、坐标分量数、写入值的分量数与常量值。
    * 写掩码拆成多条图像写入时每条只写一个 32 位字（num_components = 1）。 */
   unsigned image_store_slot[8], image_store_format[8], image_store_dim[8];
   unsigned image_store_coord[8][4];
   unsigned image_store_comps[8], image_store_value[8];
   /* 计算阶段线程编号的算式。 */
   unsigned imul_count, iadd_count, ishl_count;
   unsigned imul_group_842;   /* imul 的常量是线程组大小 (8,4,2) */
   unsigned ishl_by_3;        /* SV_GroupIndex 的 y * 宽（8 = 1 << 3） */
   unsigned ishl_by_5;        /* SV_GroupIndex 的 z * 宽 * 高（32 = 1 << 5） */
   unsigned ishl_by_4;        /* store_structured 的地址 index * stride（16） */
   unsigned txf_uint;              /* 缓冲 txf 的目的类型是 uint32 */
   unsigned txf_coord[8], txf_coord_count;
   /* bufinfo 的 SRV 分支先发 SVIEWINFO（txs），再按原始/结构化换算。
    * 按 token 顺序记下每条 SVIEWINFO 的采样视图槽与紧随其后的指令、立即数。 */
   unsigned sviewinfo;
   unsigned sviewinfo_slot[4];
   unsigned sviewinfo_next_op[4], sviewinfo_next_imm[4];
   /* 原子。图像、着色器缓冲与共享内存分开计数，swap 是 ATOMCAS 的
    * 落法。按 nir_atomic_op 计每种操作，前 4 条 swap 记比较值与写入值。
    * 计数器用 scan_counter_tgsi 从 TGSI 记槽位、增减量和返回值形状。 */
   unsigned image_atomics, image_atomic_swaps;
   unsigned ssbo_atomics, ssbo_atomic_swaps;
   unsigned shared_atomics, shared_atomic_swaps;
   unsigned atomic_op_count[18];
   unsigned atomic_swap_count;
   unsigned atomic_cmp[4], atomic_val[4];
   /* 前 4 条原子的地址常量。图像与着色器缓冲取 src[1]（缓冲图像的字
    * 下标），共享内存取 src[0]（字节偏移）。 */
   unsigned atomic_addr[4];
   unsigned counter_atomics;
   unsigned counter_slot[4], counter_delta[4], counter_after_uadd[4];
   /* consume 的 UADD 立即数（应为 ~0u）。 */
   unsigned counter_uadd_imm[4];
};

/* 取 SVIEWINFO 后的换算指令：原始缓冲是 UMUL 4，结构化是 UDIV stride/4。
 * 只核 NIR 的 txs 条数看不出换算有没有做，所以从 TGSI 记号里取。 */
static void
scan_bufinfo_tgsi(const struct tgsi_token *tokens, struct sample_probe *p)
{
   struct tgsi_parse_context ctx;
   unsigned imm[32][4], nimm = 0;
   unsigned pending = ~0u;

   if (tgsi_parse_init(&ctx, tokens) != TGSI_PARSE_OK)
      return;

   while (!tgsi_parse_end_of_tokens(&ctx)) {
      tgsi_parse_token(&ctx);

      if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_IMMEDIATE) {
         if (nimm < ARRAY_SIZE(imm)) {
            for (unsigned i = 0; i < 4; i++)
               imm[nimm][i] = ctx.FullToken.FullImmediate.u[i].Uint;
         }
         nimm++;
         continue;
      }
      if (ctx.FullToken.Token.Type != TGSI_TOKEN_TYPE_INSTRUCTION)
         continue;

      const struct tgsi_full_instruction *in = &ctx.FullToken.FullInstruction;

      if (pending < ARRAY_SIZE(p->sviewinfo_next_op)) {
         p->sviewinfo_next_op[pending] = in->Instruction.Opcode;
         /* 一元立即数并进同一个 vec4 块，取值要用源的 swizzle 选分量。 */
         if (in->Instruction.NumSrcRegs >= 2 &&
             in->Src[1].Register.File == TGSI_FILE_IMMEDIATE &&
             (unsigned)in->Src[1].Register.Index < nimm &&
             (unsigned)in->Src[1].Register.Index < ARRAY_SIZE(imm))
            p->sviewinfo_next_imm[pending] =
               imm[in->Src[1].Register.Index][in->Src[1].Register.SwizzleX];
      }
      pending = ~0u;

      if (in->Instruction.Opcode != TGSI_OPCODE_SVIEWINFO)
         continue;

      if (p->sviewinfo < ARRAY_SIZE(p->sviewinfo_slot)) {
         p->sviewinfo_slot[p->sviewinfo] =
            in->Instruction.NumSrcRegs >= 2 &&
            in->Src[1].Register.File == TGSI_FILE_SAMPLER_VIEW ?
            (unsigned)in->Src[1].Register.Index : ~0u;
      }
      pending = p->sviewinfo;
      p->sviewinfo++;
   }

   tgsi_parse_free(&ctx);
}

/* 计数器槽的落法从 TGSI 核：每条 ATOMUADD 的目标是 TGSI_FILE_BUFFER，源 1 是
 * 0、源 2 是 +1（alloc）或 -1（consume）。alloc 的下一条是 MOV 旧值；consume
 * 的下一条是 UADD 旧值 + (-1)，即返回新值。 */
static void
scan_counter_tgsi(const struct tgsi_token *tokens, struct sample_probe *p)
{
   struct tgsi_parse_context ctx;
   unsigned imm[32][4], nimm = 0;
   unsigned pending = ~0u;

   if (tgsi_parse_init(&ctx, tokens) != TGSI_PARSE_OK)
      return;

   while (!tgsi_parse_end_of_tokens(&ctx)) {
      tgsi_parse_token(&ctx);

      if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_IMMEDIATE) {
         if (nimm < ARRAY_SIZE(imm)) {
            for (unsigned i = 0; i < 4; i++)
               imm[nimm][i] = ctx.FullToken.FullImmediate.u[i].Uint;
         }
         nimm++;
         continue;
      }
      if (ctx.FullToken.Token.Type != TGSI_TOKEN_TYPE_INSTRUCTION)
         continue;

      const struct tgsi_full_instruction *in = &ctx.FullToken.FullInstruction;

      /* 给上一条 ATOMUADD 配对返回值的形状。 */
      if (pending != ~0u) {
         bool same_temp =
            in->Src[0].Register.File == TGSI_FILE_TEMPORARY &&
            in->Src[0].Register.Index == pending;

         if (same_temp && (in->Instruction.Opcode == TGSI_OPCODE_MOV ||
                           in->Instruction.Opcode == TGSI_OPCODE_UADD)) {
            unsigned i = p->counter_atomics - 1;

            if (i < ARRAY_SIZE(p->counter_after_uadd))
               p->counter_after_uadd[i] =
                  in->Instruction.Opcode == TGSI_OPCODE_UADD;
            /* consume 的新值由 UADD 减 1 得到，核立即数确实是 ~0u。 */
            if (i < ARRAY_SIZE(p->counter_uadd_imm) &&
                in->Instruction.NumSrcRegs >= 2 &&
                in->Src[1].Register.File == TGSI_FILE_IMMEDIATE &&
                (unsigned)in->Src[1].Register.Index < nimm &&
                (unsigned)in->Src[1].Register.Index < ARRAY_SIZE(imm))
               p->counter_uadd_imm[i] =
                  imm[in->Src[1].Register.Index][in->Src[1].Register.SwizzleX];
         }
         pending = ~0u;
      }

      if (in->Instruction.Opcode != TGSI_OPCODE_ATOMUADD ||
          in->Src[0].Register.File != TGSI_FILE_BUFFER)
         continue;

      unsigned i = p->counter_atomics++;

      if (i < ARRAY_SIZE(p->counter_slot)) {
         p->counter_slot[i] = in->Src[0].Register.Index;
         p->counter_delta[i] =
            in->Src[2].Register.File == TGSI_FILE_IMMEDIATE &&
            (unsigned)in->Src[2].Register.Index < nimm ?
            imm[in->Src[2].Register.Index][in->Src[2].Register.SwizzleX] : ~0u;
      }
      pending = in->Dst[0].Register.Index;
   }

   tgsi_parse_free(&ctx);
}

/* 只翻译并过 tgsi_to_nir，统计 NIR 里的操作与偏移来源；不运行 panfrost。 */
static void
probe_nir(const char *name, const unsigned *code, struct sample_probe *p)
{
   unsigned output_mapping[PIPE_MAX_SHADER_OUTPUTS];
   const struct tgsi_token *tokens;
   nir_shader *nir;

   memset(p, 0, sizeof *p);

   tokens = test_translate(code, output_mapping, NULL);
   CHECK(tokens != NULL, "%s: translation failed", name);
   if (!tokens)
      return;

   nir = tgsi_to_nir(tokens, &g_screen, false);
   CHECK(nir != NULL, "%s: tgsi_to_nir failed", name);
   if (!nir) {
      FREE((void *)tokens);
      return;
   }

   nir_validate_shader(nir, "S14-52 test: after tgsi_to_nir");
   scan_bufinfo_tgsi(tokens, p);
   scan_counter_tgsi(tokens, p);
   FREE((void *)tokens);

   p->depth_layout = nir->info.fs.depth_layout;
   p->early_fragment_tests = nir->info.fs.early_fragment_tests;
   nir_foreach_shader_out_variable(var, nir) {
      if (var->data.location == FRAG_RESULT_STENCIL)
         p->stencil_output = true;
   }

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            /* cs_thread_ids 的四类线程编号由系统值与 imul / iadd 算出，
             * 这里按 NIR 的操作数与常量核对算式。 */
            if (instr->type == nir_instr_type_alu) {
               nir_alu_instr *alu = nir_instr_as_alu(instr);

               switch (alu->op) {
               case nir_op_imul: {
                  unsigned c[4] = { ~0u, ~0u, ~0u, ~0u };
                  unsigned nc = 0;

                  if (nir_src_is_const(alu->src[1].src)) {
                     nc = nir_src_num_components(alu->src[1].src);
                     for (unsigned j = 0; j < nc && j < 4; j++)
                        c[j] = nir_src_comp_as_uint(alu->src[1].src, j);
                  } else if (nir_src_is_const(alu->src[0].src)) {
                     nc = nir_src_num_components(alu->src[0].src);
                     for (unsigned j = 0; j < nc && j < 4; j++)
                        c[j] = nir_src_comp_as_uint(alu->src[0].src, j);
                  }

                  p->imul_count++;
                  if (nc >= 3 && c[0] == 8 && c[1] == 4 && c[2] == 2)
                     p->imul_group_842++;
                  break;
               }
               case nir_op_iadd:
                  p->iadd_count++;
                  break;
               case nir_op_ishl: {
                  unsigned shift = ~0u;

                  if (nir_src_is_const(alu->src[1].src))
                     shift = nir_src_comp_as_uint(alu->src[1].src, 0);
                  p->ishl_count++;
                  if (shift == 3)
                     p->ishl_by_3++;
                  if (shift == 4)
                     p->ishl_by_4++;
                  if (shift == 5)
                     p->ishl_by_5++;
                  break;
               }
               default:
                  break;
               }
               continue;
            }

            if (instr->type == nir_instr_type_intrinsic) {
               nir_intrinsic_instr *intrin = nir_instr_as_intrinsic(instr);

               switch (intrin->intrinsic) {
               case nir_intrinsic_ddx: p->ddx++; break;
               case nir_intrinsic_ddx_fine: p->ddx_fine++; break;
               case nir_intrinsic_ddy: p->ddy++; break;
               case nir_intrinsic_ddy_fine: p->ddy_fine++; break;
               case nir_intrinsic_load_sample_mask_in:
                  p->sample_mask_loads++;
                  break;
               case nir_intrinsic_interp_deref_at_centroid:
                  p->interp_centroid++;
                  break;
               case nir_intrinsic_interp_deref_at_sample:
                  p->interp_sample++;
                  /* 语料 ps_eval_centroid_sample 的采样号是 1；核数值，不只核条数。 */
                  if (nir_src_comp_as_int(intrin->src[1], 0) == 1)
                     p->interp_sample_index1++;
                  break;
               case nir_intrinsic_interp_deref_at_offset: {
                  nir_src offset = intrin->src[1];

                  p->interp_offset++;
                  if (nir_src_is_const(offset)) {
                     p->interp_offset_const++;
                     p->interp_offset_x = nir_src_comp_as_float(offset, 0);
                     p->interp_offset_y = nir_src_comp_as_float(offset, 1);
                  }
                  break;
               }
               /* 共享内存的常量字节偏移。LOAD 的偏移是 src[0]，
                * STORE 的偏移是 src[1]（src[0] 是写入值）。 */
               case nir_intrinsic_load_shared:
                  if (p->tgsm_loads < ARRAY_SIZE(p->tgsm_load_offset) &&
                      nir_src_is_const(intrin->src[0]))
                     p->tgsm_load_offset[p->tgsm_loads] =
                        nir_intrinsic_base(intrin) +
                        nir_src_as_uint(intrin->src[0]);
                  p->tgsm_loads++;
                  break;
               case nir_intrinsic_store_shared:
                  if (p->tgsm_stores < ARRAY_SIZE(p->tgsm_store_offset) &&
                      nir_src_is_const(intrin->src[1]))
                     p->tgsm_store_offset[p->tgsm_stores] =
                        nir_intrinsic_base(intrin) +
                        nir_src_as_uint(intrin->src[1]);
                  p->tgsm_stores++;
                  break;
               /* 图像取数、写入与 RESQ 尺寸。槽位是换成下标形式后的
                * src[0]；坐标不是常量时记 ~0u。 */
               case nir_intrinsic_image_load:
                  if (p->image_loads < ARRAY_SIZE(p->image_slot)) {
                     unsigned i = p->image_loads;

                     p->image_slot[i] = nir_src_is_const(intrin->src[0]) ?
                        nir_src_as_uint(intrin->src[0]) : ~0u;
                     p->image_format[i] = nir_intrinsic_format(intrin);
                     p->image_dim[i] = nir_intrinsic_image_dim(intrin);
                     p->image_coord[i] = nir_src_is_const(intrin->src[1]) ?
                        nir_src_comp_as_uint(intrin->src[1], 0) : ~0u;
                  }
                  p->image_loads++;
                  break;
               case nir_intrinsic_image_store:
                  if (p->image_stores < ARRAY_SIZE(p->image_store_slot)) {
                     unsigned i = p->image_stores;
                     unsigned nc_coord = nir_src_num_components(intrin->src[1]);
                     unsigned nc_value = nir_src_num_components(intrin->src[3]);

                     p->image_store_slot[i] = nir_src_is_const(intrin->src[0]) ?
                        nir_src_as_uint(intrin->src[0]) : ~0u;
                     p->image_store_format[i] = nir_intrinsic_format(intrin);
                     p->image_store_dim[i] = nir_intrinsic_image_dim(intrin);
                     p->image_store_comps[i] = intrin->num_components;
                     for (unsigned c = 0; c < 4; c++)
                        p->image_store_coord[i][c] =
                           c < nc_coord && nir_src_is_const(intrin->src[1]) ?
                           nir_src_comp_as_uint(intrin->src[1], c) : ~0u;
                     p->image_store_value[i] =
                        nc_value && nir_src_is_const(intrin->src[3]) ?
                        nir_src_comp_as_uint(intrin->src[3], 0) : ~0u;
                  }
                  p->image_stores++;
                  break;
               case nir_intrinsic_image_size:
                  if (p->image_sizes < ARRAY_SIZE(p->image_size_slot))
                     p->image_size_slot[p->image_sizes] =
                        nir_src_is_const(intrin->src[0]) ?
                        nir_src_as_uint(intrin->src[0]) : ~0u;
                  p->image_sizes++;
                  break;
               /* 原子。swap 是 ATOMCAS（cmpxchg）的落法；记录按
                * nir_atomic_op 的计数与前 4 条 swap 的比较值、写入值。 */
               case nir_intrinsic_image_atomic:
               case nir_intrinsic_image_atomic_swap:
               case nir_intrinsic_ssbo_atomic:
               case nir_intrinsic_ssbo_atomic_swap:
               case nir_intrinsic_shared_atomic:
               case nir_intrinsic_shared_atomic_swap: {
                  nir_atomic_op op = nir_intrinsic_atomic_op(intrin);
                  bool is_image =
                     intrin->intrinsic == nir_intrinsic_image_atomic ||
                     intrin->intrinsic == nir_intrinsic_image_atomic_swap;
                  bool is_ssbo =
                     intrin->intrinsic == nir_intrinsic_ssbo_atomic ||
                     intrin->intrinsic == nir_intrinsic_ssbo_atomic_swap;
                  bool swap =
                     intrin->intrinsic == nir_intrinsic_image_atomic_swap ||
                     intrin->intrinsic == nir_intrinsic_ssbo_atomic_swap ||
                     intrin->intrinsic == nir_intrinsic_shared_atomic_swap;
                  unsigned atomic_idx = p->image_atomics + p->ssbo_atomics +
                                        p->shared_atomics;

                  /* 缓冲图像与 ssbo 的地址是 src[1]，共享内存是 src[0]。 */
                  if (atomic_idx < ARRAY_SIZE(p->atomic_addr)) {
                     unsigned addr_idx = is_image || is_ssbo ? 1 : 0;

                     p->atomic_addr[atomic_idx] =
                        nir_src_is_const(intrin->src[addr_idx]) ?
                        nir_src_comp_as_uint(intrin->src[addr_idx], 0) : ~0u;
                  }

                  if (is_image) {
                     p->image_atomics++;
                     p->image_atomic_swaps += swap;
                  } else if (is_ssbo) {
                     p->ssbo_atomics++;
                     p->ssbo_atomic_swaps += swap;
                  } else {
                     p->shared_atomics++;
                     p->shared_atomic_swaps += swap;
                  }
                  if ((unsigned)op < ARRAY_SIZE(p->atomic_op_count))
                     p->atomic_op_count[op]++;

                  if (swap) {
                     /* image_deref_atomic_swap 的 src[3]/src[4]、ssbo 的
                      * src[2]/src[3]、shared 的 src[1]/src[2] 分别是比较值与
                      * 写入值。 */
                     unsigned cmp_idx = is_image ? 3 : is_ssbo ? 2 : 1;
                     unsigned val_idx = is_image ? 4 : is_ssbo ? 3 : 2;
                     unsigned i = p->atomic_swap_count;

                     if (i < ARRAY_SIZE(p->atomic_cmp)) {
                        p->atomic_cmp[i] = nir_src_is_const(intrin->src[cmp_idx]) ?
                           nir_src_comp_as_uint(intrin->src[cmp_idx], 0) : ~0u;
                        p->atomic_val[i] = nir_src_is_const(intrin->src[val_idx]) ?
                           nir_src_comp_as_uint(intrin->src[val_idx], 0) : ~0u;
                     }
                     p->atomic_swap_count++;
                  }
                  break;
               }
               default: break;
               }
               continue;
            }
            if (instr->type != nir_instr_type_tex)
               continue;

            nir_tex_instr *tex = nir_instr_as_tex(instr);
            int offset = nir_tex_instr_src_index(tex, nir_tex_src_offset);

            switch (tex->op) {
            case nir_texop_tg4:
               p->tg4++;
               if (tex->is_shadow)
                  p->tg4_shadow++;
               if (nir_tex_instr_src_index(tex, nir_tex_src_comparator) >= 0)
                  p->tg4_comparator++;
               if (!tex->is_shadow && tex->component < 4)
                  p->tg4_component_mask |= 1u << tex->component;
               if (offset >= 0) {
                  p->tg4_offset++;
                  if (nir_src_is_const(tex->src[offset].src))
                     p->tg4_offset_const++;
               }
               break;
            case nir_texop_txf:
               p->txf++;
               if (tex->sampler_dim == GLSL_SAMPLER_DIM_BUF) {
                  int coord = nir_tex_instr_src_index(tex, nir_tex_src_coord);

                  p->txf_buffer++;
                  /* 缓冲采样视图的返回类型是 uint（R32_UINT 视图）。 */
                  if (tex->dest_type == nir_type_uint32)
                     p->txf_uint++;
                  if (p->txf_coord_count < ARRAY_SIZE(p->txf_coord)) {
                     p->txf_coord[p->txf_coord_count] =
                        coord >= 0 && nir_src_is_const(tex->src[coord].src) ?
                        nir_src_comp_as_uint(tex->src[coord].src, 0) : ~0u;
                     p->txf_coord_count++;
                  }
               }
               if (offset >= 0) {
                  p->txf_offset++;
                  if (nir_src_is_const(tex->src[offset].src))
                     p->txf_offset_const++;
               }
               break;
            case nir_texop_txs:
               if (tex->sampler_dim == GLSL_SAMPLER_DIM_BUF) {
                  if (p->txs_buffer < ARRAY_SIZE(p->txs_buffer_slot))
                     p->txs_buffer_slot[p->txs_buffer] = tex->texture_index;
                  p->txs_buffer++;
               }
               break;
            default:
               break;
            }
         }
      }
   }

   ralloc_free(nir);
}

/* 手写 token 流的拼装（回错边界用）。计数器槽的紧排要 33 个声明加 33 条
 * 追加，code 按最大的那种情形定长。 */
struct sample_prog {
   unsigned code[512];
   unsigned n;
   unsigned ins;
};

static void
sp_put(struct sample_prog *p, unsigned v)
{
   p->code[p->n++] = v;
}

static void
sp_i_begin(struct sample_prog *p, D3D10_SB_OPCODE_TYPE type)
{
   p->ins = p->n;
   sp_put(p, ENCODE_D3D10_SB_OPCODE_TYPE(type));
}

static void
sp_i_end(struct sample_prog *p)
{
   p->code[p->ins] |=
      ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(p->n - p->ins);
}

/* 目的操作数：4 分量掩码、一维立即数下标。 */
static void
sp_dst(struct sample_prog *p, D3D10_SB_OPERAND_TYPE type, unsigned index,
       unsigned mask)
{
   sp_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(type) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   sp_put(p, index);
}

/* 源操作数：4 分量 swizzle、一维立即数下标。 */
static void
sp_src(struct sample_prog *p, D3D10_SB_OPERAND_TYPE type, unsigned index,
       unsigned x, unsigned y, unsigned z, unsigned w)
{
   sp_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(type) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(x, y, z, w) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   sp_put(p, index);
}

/* 1 分量立即数（比较值）。 */
static void
sp_imm1(struct sample_prog *p, unsigned bits)
{
   sp_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_1_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D));
   sp_put(p, bits);
}

static void
sp_dcl_resource(struct sample_prog *p, unsigned dimension, unsigned index)
{
   sp_i_begin(p, D3D10_SB_OPCODE_DCL_RESOURCE);
   p->code[p->ins] |= ENCODE_D3D10_SB_RESOURCE_DIMENSION(dimension);
   sp_dst(p, D3D10_SB_OPERAND_TYPE_RESOURCE, index,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_put(p, ENCODE_D3D10_SB_RESOURCE_RETURN_TYPE(
                D3D10_SB_RETURN_TYPE_FLOAT, 0) |
             ENCODE_D3D10_SB_RESOURCE_RETURN_TYPE(
                D3D10_SB_RETURN_TYPE_FLOAT, 1) |
             ENCODE_D3D10_SB_RESOURCE_RETURN_TYPE(
                D3D10_SB_RETURN_TYPE_FLOAT, 2) |
             ENCODE_D3D10_SB_RESOURCE_RETURN_TYPE(
                D3D10_SB_RETURN_TYPE_FLOAT, 3));
   sp_i_end(p);
}

static void
sp_dcl_sampler(struct sample_prog *p, bool comparison)
{
   sp_i_begin(p, D3D10_SB_OPCODE_DCL_SAMPLER);
   p->code[p->ins] |= ENCODE_D3D10_SB_SAMPLER_MODE(
      comparison ? D3D10_SB_SAMPLER_MODE_COMPARISON
                 : D3D10_SB_SAMPLER_MODE_DEFAULT);
   sp_dst(p, D3D10_SB_OPERAND_TYPE_SAMPLER, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_i_end(p);
}

static void
sp_dcl_input_ps(struct sample_prog *p, unsigned index, unsigned mask)
{
   sp_i_begin(p, D3D10_SB_OPCODE_DCL_INPUT_PS);
   p->code[p->ins] |= ENCODE_D3D10_SB_INPUT_INTERPOLATION_MODE(
      D3D10_SB_INTERPOLATION_LINEAR);
   sp_dst(p, D3D10_SB_OPERAND_TYPE_INPUT, index, mask);
   sp_i_end(p);
}

static void
sp_dcl_output(struct sample_prog *p, unsigned index)
{
   sp_i_begin(p, D3D10_SB_OPCODE_DCL_OUTPUT);
   sp_dst(p, D3D10_SB_OPERAND_TYPE_OUTPUT, index,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_i_end(p);
}

static void
sp_dcl_temps(struct sample_prog *p, unsigned count)
{
   sp_i_begin(p, D3D10_SB_OPCODE_DCL_TEMPS);
   sp_put(p, count);
   sp_i_end(p);
}

static void
sp_finish(struct sample_prog *p)
{
   sp_i_begin(p, D3D10_SB_OPCODE_RET);
   sp_i_end(p);
   p->code[1] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_LENGTH(p->n);
}

/* ps_5_0：一条 bufinfo 加输出；用来核非缓冲 SRV 的回错原因。 */
static void
gen_bufinfo_on_texture(struct sample_prog *p)
{
   p->n = 0;
   sp_put(p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                D3D10_SB_PIXEL_SHADER, 5, 0));
   sp_put(p, 0);

   sp_dcl_resource(p, D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D, 0);
   sp_dcl_output(p, 0);
   sp_dcl_temps(p, 1);

   sp_i_begin(p, DX10_SM5_OPCODE_BUFINFO);
   sp_dst(p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_src(p, D3D10_SB_OPERAND_TYPE_RESOURCE, 0,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y,
          D3D10_SB_4_COMPONENT_Z, D3D10_SB_4_COMPONENT_W);
   sp_i_end(p);

   sp_i_begin(p, D3D10_SB_OPCODE_MOV);
   sp_dst(p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_src(p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y,
          D3D10_SB_4_COMPONENT_Z, D3D10_SB_4_COMPONENT_W);
   sp_i_end(p);

   sp_finish(p);
}

/* ps_5_0：gather4_c 对 3D 纹理。D3D 不允许，翻译层回错而不是发无效 TGSI。 */
static void
gen_gather_c_on_3d(struct sample_prog *p)
{
   p->n = 0;
   sp_put(p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                D3D10_SB_PIXEL_SHADER, 5, 0));
   sp_put(p, 0);

   sp_dcl_resource(p, D3D10_SB_RESOURCE_DIMENSION_TEXTURE3D, 0);
   sp_dcl_sampler(p, true);
   sp_dcl_input_ps(p, 0,
                   D3D10_SB_OPERAND_4_COMPONENT_MASK_X |
                   D3D10_SB_OPERAND_4_COMPONENT_MASK_Y |
                   D3D10_SB_OPERAND_4_COMPONENT_MASK_Z);
   sp_dcl_output(p, 0);
   sp_dcl_temps(p, 1);

   sp_i_begin(p, DX11_SM5_OPCODE_GATHER4_C);
   sp_dst(p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_src(p, D3D10_SB_OPERAND_TYPE_INPUT, 0,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y,
          D3D10_SB_4_COMPONENT_Z, D3D10_SB_4_COMPONENT_W);
   sp_src(p, D3D10_SB_OPERAND_TYPE_RESOURCE, 0,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y,
          D3D10_SB_4_COMPONENT_Z, D3D10_SB_4_COMPONENT_W);
   sp_src(p, D3D10_SB_OPERAND_TYPE_SAMPLER, 0,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y,
          D3D10_SB_4_COMPONENT_Z, D3D10_SB_4_COMPONENT_W);
   sp_imm1(p, 0x3f000000u);
   sp_i_end(p);

   sp_i_begin(p, D3D10_SB_OPCODE_MOV);
   sp_dst(p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_src(p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y,
          D3D10_SB_4_COMPONENT_Z, D3D10_SB_4_COMPONENT_W);
   sp_i_end(p);

   sp_finish(p);
}

/* 0 分量、0 维下标的目的操作数（oDepth、oDepthGE、oDepthLE）。 */
static void
sp_dst_0d(struct sample_prog *p, D3D10_SB_OPERAND_TYPE type, unsigned components)
{
   sp_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(type) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(components) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D));
}

static void
sp_dcl_output_depth(struct sample_prog *p, D3D10_SB_OPERAND_TYPE type)
{
   sp_i_begin(p, D3D10_SB_OPCODE_DCL_OUTPUT);
   sp_dst_0d(p, type, D3D10_SB_OPERAND_1_COMPONENT);
   sp_i_end(p);
}

/* ps_5_0：eval_centroid 的源 0 是临时寄存器。D3D 只允许它取输入寄存器，
 * 翻译层回错写操作码名。 */
static void
gen_eval_centroid_on_temp(struct sample_prog *p)
{
   p->n = 0;
   sp_put(p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                D3D10_SB_PIXEL_SHADER, 5, 0));
   sp_put(p, 0);

   sp_dcl_output(p, 0);
   sp_dcl_temps(p, 1);

   sp_i_begin(p, DX11_SM5_OPCODE_EVAL_CENTROID);
   sp_dst(p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_src(p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y,
          D3D10_SB_4_COMPONENT_Z, D3D10_SB_4_COMPONENT_W);
   sp_i_end(p);

   sp_finish(p);
}

/* ps_5_0：同时声明 oDepth 与 oDepthGE。D3D 规定三种深度输出互斥。 */
static void
gen_two_depth_outputs(struct sample_prog *p)
{
   p->n = 0;
   sp_put(p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                D3D10_SB_PIXEL_SHADER, 5, 0));
   sp_put(p, 0);

   sp_dcl_output_depth(p, D3D10_SB_OPERAND_TYPE_OUTPUT_DEPTH);
   sp_dcl_output_depth(p, D3D11_SB_OPERAND_TYPE_OUTPUT_DEPTH_GREATER_EQUAL);

   sp_finish(p);
}

/* ps_5_0：dcl_output oDepthGE 带 1 维下标（非法），后面一条合法的
 * add 写 oDepthGE。声明处回错后 sx->output_depth 没有输出寄存器，写操作数
 * 若照旧返回空寄存器，ureg_writemask 会断言中止进程。 */
static void
gen_indexed_depth_output(struct sample_prog *p)
{
   p->n = 0;
   sp_put(p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                D3D10_SB_PIXEL_SHADER, 5, 0));
   sp_put(p, 0);

   sp_dcl_output(p, 0);
   sp_dcl_temps(p, 1);

   /* 深度输出只允许 0 维；这里带 1 维立即数下标 0。 */
   sp_i_begin(p, D3D10_SB_OPCODE_DCL_OUTPUT);
   sp_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(
                D3D11_SB_OPERAND_TYPE_OUTPUT_DEPTH_GREATER_EQUAL) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                D3D10_SB_OPERAND_1_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   sp_put(p, 0);
   sp_i_end(p);

   sp_i_begin(p, D3D10_SB_OPCODE_ADD);
   sp_dst_0d(p, D3D11_SB_OPERAND_TYPE_OUTPUT_DEPTH_GREATER_EQUAL,
             D3D10_SB_OPERAND_1_COMPONENT);
   sp_src(p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X);
   sp_src(p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_4_COMPONENT_Y, D3D10_SB_4_COMPONENT_Y,
          D3D10_SB_4_COMPONENT_Y, D3D10_SB_4_COMPONENT_Y);
   sp_i_end(p);

   sp_finish(p);
}

/* ps_5_0：模板参考值输出 oStencilRef（SV_StencilRef）。操作数类型 41 只在
 * D3D12 版令牌头里定义；与颜色输出一起声明，各写一次。 */
static void
gen_stencil_ref(struct sample_prog *p)
{
   p->n = 0;
   sp_put(p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                D3D10_SB_PIXEL_SHADER, 5, 0));
   sp_put(p, 0);

   sp_dcl_output(p, 0);
   sp_i_begin(p, D3D10_SB_OPCODE_DCL_OUTPUT);
   sp_dst_0d(p, DX11_SB_OPERAND_TYPE_OUTPUT_STENCIL_REF,
             D3D10_SB_OPERAND_1_COMPONENT);
   sp_i_end(p);
   sp_dcl_temps(p, 1);

   /* mov r0.x, l(3.0)：模板参考值。 */
   sp_i_begin(p, D3D10_SB_OPCODE_MOV);
   sp_dst(p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   sp_imm1(p, 0x40400000u);
   sp_i_end(p);

   /* mov oStencilRef, r0.x */
   sp_i_begin(p, D3D10_SB_OPCODE_MOV);
   sp_dst_0d(p, DX11_SB_OPERAND_TYPE_OUTPUT_STENCIL_REF,
             D3D10_SB_OPERAND_1_COMPONENT);
   sp_src(p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X);
   sp_i_end(p);

   /* mov o0, r0.xxxx */
   sp_i_begin(p, D3D10_SB_OPCODE_MOV);
   sp_dst(p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_src(p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X);
   sp_i_end(p);

   sp_finish(p);
}

/* ps_5_0：写 oStencilRef 但没有 dcl_output。翻译回错写原因，不中止进程。 */
static void
gen_stencil_ref_undeclared(struct sample_prog *p)
{
   p->n = 0;
   sp_put(p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                D3D10_SB_PIXEL_SHADER, 5, 0));
   sp_put(p, 0);

   sp_dcl_output(p, 0);
   sp_dcl_temps(p, 1);

   sp_i_begin(p, D3D10_SB_OPCODE_MOV);
   sp_dst_0d(p, DX11_SB_OPERAND_TYPE_OUTPUT_STENCIL_REF,
             D3D10_SB_OPERAND_1_COMPONENT);
   sp_src(p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X);
   sp_i_end(p);

   sp_finish(p);
}

/* ps_5_0：dcl_output oStencilRef 带一维下标（非法）。声明处回错写原因。 */
static void
gen_indexed_stencil_ref(struct sample_prog *p)
{
   p->n = 0;
   sp_put(p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                D3D10_SB_PIXEL_SHADER, 5, 0));
   sp_put(p, 0);

   sp_dcl_output(p, 0);
   sp_i_begin(p, D3D10_SB_OPCODE_DCL_OUTPUT);
   sp_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(
                DX11_SB_OPERAND_TYPE_OUTPUT_STENCIL_REF) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                D3D10_SB_OPERAND_1_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   sp_put(p, 0);
   sp_i_end(p);

   sp_finish(p);
}

/* vs_5_0：非像素阶段声明 oStencilRef（非法）。翻译回错写阶段类型。 */
static void
gen_stencil_ref_vs(struct sample_prog *p)
{
   p->n = 0;
   sp_put(p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                D3D10_SB_VERTEX_SHADER, 5, 0));
   sp_put(p, 0);

   sp_i_begin(p, D3D10_SB_OPCODE_DCL_OUTPUT);
   sp_dst_0d(p, DX11_SB_OPERAND_TYPE_OUTPUT_STENCIL_REF,
             D3D10_SB_OPERAND_1_COMPONENT);
   sp_i_end(p);

   sp_finish(p);
}

/* hs_5_0：外壳阶段声明 oStencilRef（非法）。输出声明走外壳分支，回错写操作数
 * 类型。 */
static void
gen_stencil_ref_hs(struct sample_prog *p)
{
   p->n = 0;
   sp_put(p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                D3D11_SB_HULL_SHADER, 5, 0));
   sp_put(p, 0);

   sp_i_begin(p, D3D10_SB_OPCODE_DCL_OUTPUT);
   sp_dst_0d(p, DX11_SB_OPERAND_TYPE_OUTPUT_STENCIL_REF,
             D3D10_SB_OPERAND_1_COMPONENT);
   sp_i_end(p);

   sp_finish(p);
}

static void
run_sample_eval_tests(void)
{
   static struct sample_prog p;
   struct sample_probe probe;
   struct chain_result r;
   const struct sm5_corpus_shader *e;
   unsigned cases = 0;

   /* 粗细导数的 NIR 名字：coarse → nir_intrinsic_ddx/ddy，fine → *_fine。 */
   e = find_shader("sample_deriv");
   CHECK(e != NULL, "sample_deriv missing from the corpus");
   if (e) {
      probe_nir("sample_deriv", e->code, &probe);
      /* 假屏的 nir_options 带 scalarize_ddx，2 分量的导数各拆成两条 intrinsic。 */
      CHECK(probe.ddx_fine == 2 && probe.ddy == 2,
            "sample_deriv: ddx_fine=%u ddy=%u, want 2/2",
            probe.ddx_fine, probe.ddy);
      CHECK(probe.ddx == 0 && probe.ddy_fine == 0,
            "sample_deriv: ddx=%u ddy_fine=%u, want 0/0",
            probe.ddx, probe.ddy_fine);
      fprintf(stdout,
              "deriv sample_deriv: ddx=%u ddx_fine=%u ddy=%u ddy_fine=%u\n",
              probe.ddx, probe.ddx_fine, probe.ddy, probe.ddy_fine);
      ++cases;
   }

   /* sample_gather_cmp：两条 gather4_c，都有比较值；第一条带立即数偏移。 */
   e = find_shader("sample_gather_cmp");
   CHECK(e != NULL, "sample_gather_cmp missing from the corpus");
   if (e) {
      probe_nir("sample_gather_cmp", e->code, &probe);
      CHECK(probe.tg4 == 2, "sample_gather_cmp: tg4=%u, want 2", probe.tg4);
      CHECK(probe.tg4_shadow == 2 && probe.tg4_comparator == 2,
            "sample_gather_cmp: shadow=%u comparator=%u, want 2/2",
            probe.tg4_shadow, probe.tg4_comparator);
      CHECK(probe.tg4_offset == 1 && probe.tg4_offset_const == 1,
            "sample_gather_cmp: offsets=%u const=%u, want 1/1",
            probe.tg4_offset, probe.tg4_offset_const);
      fprintf(stdout,
              "gather sample_gather_cmp: tg4=%u shadow=%u comparator=%u "
              "offset=%u(const %u)\n",
              probe.tg4, probe.tg4_shadow, probe.tg4_comparator,
              probe.tg4_offset, probe.tg4_offset_const);
      ++cases;
   }

   /* sample_gather_offset / sample_load_offset：立即数偏移在 NIR 里应是常量。
    * 这两个文件以前只核了编译成功，这里把偏移来源也核上。 */
   e = find_shader("sample_gather_offset");
   CHECK(e != NULL, "sample_gather_offset missing from the corpus");
   if (e) {
      probe_nir("sample_gather_offset", e->code, &probe);
      CHECK(probe.tg4 == 1 && probe.tg4_offset == 1 &&
            probe.tg4_offset_const == 1,
            "sample_gather_offset: tg4=%u offset=%u const=%u, want 1/1/1",
            probe.tg4, probe.tg4_offset, probe.tg4_offset_const);
      CHECK(probe.tg4_component_mask == (1u << 0),
            "sample_gather_offset: component mask 0x%x, want 0x1",
            probe.tg4_component_mask);
      fprintf(stdout,
              "gather sample_gather_offset: tg4=%u offset=%u const=%u "
              "component mask=0x%x\n",
              probe.tg4, probe.tg4_offset, probe.tg4_offset_const,
              probe.tg4_component_mask);
      ++cases;
   }

   /* sample_gather_po：GatherRed 的偏移来自 TEXCOORD 输入，NIR 里是寄存器值。 */
   e = find_shader("sample_gather_po");
   CHECK(e != NULL, "sample_gather_po missing from the corpus");
   if (e) {
      probe_nir("sample_gather_po", e->code, &probe);
      CHECK(probe.tg4 == 1 && probe.tg4_offset == 1 &&
            probe.tg4_offset_const == 0,
            "sample_gather_po: tg4=%u offset=%u const=%u, want 1/1/0",
            probe.tg4, probe.tg4_offset, probe.tg4_offset_const);
      CHECK(probe.tg4_shadow == 0 && probe.tg4_comparator == 0,
            "sample_gather_po: shadow=%u comparator=%u, want 0/0",
            probe.tg4_shadow, probe.tg4_comparator);
      fprintf(stdout,
              "gather sample_gather_po: tg4=%u offset=%u(const %u) "
              "shadow=%u comparator=%u\n",
              probe.tg4, probe.tg4_offset, probe.tg4_offset_const,
              probe.tg4_shadow, probe.tg4_comparator);
      ++cases;
   }

   /* sample_gather_po_c：GatherCmp 的偏移来自 TEXCOORD 输入，另带比较值。 */
   e = find_shader("sample_gather_po_c");
   CHECK(e != NULL, "sample_gather_po_c missing from the corpus");
   if (e) {
      probe_nir("sample_gather_po_c", e->code, &probe);
      CHECK(probe.tg4 == 1 && probe.tg4_shadow == 1 &&
            probe.tg4_comparator == 1,
            "sample_gather_po_c: tg4=%u shadow=%u comparator=%u, want 1/1/1",
            probe.tg4, probe.tg4_shadow, probe.tg4_comparator);
      CHECK(probe.tg4_offset == 1 && probe.tg4_offset_const == 0,
            "sample_gather_po_c: offset=%u const=%u, want 1/0 (register)",
            probe.tg4_offset, probe.tg4_offset_const);
      fprintf(stdout,
              "gather sample_gather_po_c: tg4=%u shadow=%u comparator=%u "
              "offset=%u(const %u)\n",
              probe.tg4, probe.tg4_shadow, probe.tg4_comparator,
              probe.tg4_offset, probe.tg4_offset_const);
      ++cases;
   }

   e = find_shader("sample_load_offset");
   CHECK(e != NULL, "sample_load_offset missing from the corpus");
   if (e) {
      probe_nir("sample_load_offset", e->code, &probe);
      CHECK(probe.txf == 1 && probe.txf_offset == 1 &&
            probe.txf_offset_const == 1,
            "sample_load_offset: txf=%u offset=%u const=%u, want 1/1/1",
            probe.txf, probe.txf_offset, probe.txf_offset_const);
      fprintf(stdout,
              "load sample_load_offset: txf=%u offset=%u const=%u\n",
              probe.txf, probe.txf_offset, probe.txf_offset_const);
      ++cases;
   }

   /* sample_buf_dims：bufinfo 走缓冲采样视图的 txs（不是图像、不经过 RESQ），
    * ld 走 txf，都在缓冲维度上。 */
   e = find_shader("sample_buf_dims");
   CHECK(e != NULL, "sample_buf_dims missing from the corpus");
   if (e) {
      probe_nir("sample_buf_dims", e->code, &probe);
      CHECK(probe.txs_buffer == 1,
            "sample_buf_dims: buffer txs=%u, want 1", probe.txs_buffer);
      CHECK(probe.txf_buffer == 1,
            "sample_buf_dims: buffer txf=%u, want 1", probe.txf_buffer);
      fprintf(stdout, "bufinfo sample_buf_dims: txs(buffer)=%u txf(buffer)=%u\n",
              probe.txs_buffer, probe.txf_buffer);
      ++cases;
   }

   /* sample_gather_components：GatherGreen/Blue/Alpha 三次收集，NIR 的
    * component 分别是 1、2、3。语料在 sample_ 组，覆盖分量
    * 选择路径。 */
   e = find_shader("sample_gather_components");
   CHECK(e != NULL, "sample_gather_components missing from the corpus");
   if (e) {
      probe_nir("sample_gather_components", e->code, &probe);
      CHECK(probe.tg4 == 3, "sample_gather_components: tg4=%u, want 3",
            probe.tg4);
      CHECK(probe.tg4_shadow == 0,
            "sample_gather_components: shadow=%u, want 0",
            probe.tg4_shadow);
      CHECK(probe.tg4_component_mask == ((1u << 1) | (1u << 2) | (1u << 3)),
            "sample_gather_components: component mask 0x%x, want 0xe",
            probe.tg4_component_mask);
      fprintf(stdout, "gather sample_gather_components: tg4=%u component "
              "mask=0x%x\n", probe.tg4, probe.tg4_component_mask);
      run_chain(e->name, e->code, &r);
      CHECK(r.pan_done && r.pan_ok,
            "sample_gather_components: panfrost compile failed");
      ++cases;
   }

   /* ps_eval_centroid_sample：eval_centroid 与 eval_sample_index 各一条，
    * NIR 里是 interp_deref_at_centroid 与 interp_deref_at_sample。 */
   e = find_shader("ps_eval_centroid_sample");
   CHECK(e != NULL, "ps_eval_centroid_sample missing from the corpus");
   if (e) {
      probe_nir("ps_eval_centroid_sample", e->code, &probe);
      CHECK(probe.interp_centroid == 1 && probe.interp_sample == 1,
            "ps_eval_centroid_sample: centroid=%u sample=%u, want 1/1",
            probe.interp_centroid, probe.interp_sample);
      CHECK(probe.interp_sample_index1 == 1,
            "ps_eval_centroid_sample: sample index 1=%u, want 1",
            probe.interp_sample_index1);
      CHECK(probe.interp_offset == 0,
            "ps_eval_centroid_sample: offset=%u, want 0", probe.interp_offset);
      fprintf(stdout, "interp ps_eval_centroid_sample: centroid=%u sample=%u "
              "sample#1=%u\n",
              probe.interp_centroid, probe.interp_sample,
              probe.interp_sample_index1);
      run_chain(e->name, e->code, &r);
      CHECK(r.pan_done && r.pan_ok,
            "ps_eval_centroid_sample: panfrost compile failed");
      ++cases;
   }

   /* ps_eval_snapped：偏移 int2(1, -1) 换成 float2(1/16, -1/16)，1/16 像素
    * 的换算在 NIR 里是常量 0.0625 与 -0.0625。 */
   e = find_shader("ps_eval_snapped");
   CHECK(e != NULL, "ps_eval_snapped missing from the corpus");
   if (e) {
      probe_nir("ps_eval_snapped", e->code, &probe);
      CHECK(probe.interp_offset == 1, "ps_eval_snapped: offset=%u, want 1",
            probe.interp_offset);
      CHECK(probe.interp_offset_const == 1,
            "ps_eval_snapped: offset is not a constant");
      CHECK(probe.interp_offset_x == 0.0625 &&
            probe.interp_offset_y == -0.0625,
            "ps_eval_snapped: offset (%f, %f), want (0.0625, -0.0625)",
            probe.interp_offset_x, probe.interp_offset_y);
      fprintf(stdout, "interp ps_eval_snapped: offset=(%f, %f) const=%u\n",
              probe.interp_offset_x, probe.interp_offset_y,
              probe.interp_offset_const);
      run_chain(e->name, e->code, &r);
      CHECK(r.pan_done && r.pan_ok, "ps_eval_snapped: panfrost compile failed");
      ++cases;
   }

   /* ps_eval_snapped_reg：偏移来自 int2 输入，翻译层发 I2F 再乘 1/16，
    * NIR 里的偏移来自寄存器，不是常量。 */
   e = find_shader("ps_eval_snapped_reg");
   CHECK(e != NULL, "ps_eval_snapped_reg missing from the corpus");
   if (e) {
      probe_nir("ps_eval_snapped_reg", e->code, &probe);
      CHECK(probe.interp_offset == 1,
            "ps_eval_snapped_reg: offset=%u, want 1", probe.interp_offset);
      CHECK(probe.interp_offset_const == 0,
            "ps_eval_snapped_reg: offset folded to a constant");
      fprintf(stdout, "interp ps_eval_snapped_reg: offset=%u const=%u\n",
              probe.interp_offset, probe.interp_offset_const);
      run_chain(e->name, e->code, &r);
      CHECK(r.pan_done && r.pan_ok,
            "ps_eval_snapped_reg: panfrost compile failed");
      ++cases;
   }

   /* 回错边界：eval_centroid 的源 0 不是输入寄存器；oDepth 与 oDepthGE
    * 同时声明（D3D 规定互斥）。都是手写 token 流（语料编不出非法形式）。 */
   gen_eval_centroid_on_temp(&p);
   run_chain("eval_centroid_on_temp", p.code, &r);
   CHECK(r.xlate_failed, "eval_centroid_on_temp: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "EVAL_CENTROID"),
         "eval_centroid_on_temp: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.fail_reason && strstr(r.fail_reason, "declared pixel shader input"),
         "eval_centroid_on_temp: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject eval_centroid_on_temp: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   gen_two_depth_outputs(&p);
   run_chain("two_depth_outputs", p.code, &r);
   CHECK(r.xlate_failed, "two_depth_outputs: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "mutually exclusive"),
         "two_depth_outputs: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject two_depth_outputs: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* 深度输出的声明带下标：声明处回错，后面的写操作数也不能中止进程。 */
   gen_indexed_depth_output(&p);
   run_chain("indexed_depth_output", p.code, &r);
   CHECK(r.xlate_failed, "indexed_depth_output: translation did not fail");
   CHECK(r.fail_reason &&
         strstr(r.fail_reason, "depth output declared with index dimension"),
         "indexed_depth_output: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject indexed_depth_output: %s\n",
           r.fail_reason ? r.fail_reason : "?");
   cases += 3;

   /* ps_coverage：vCoverage 输入落成 load_sample_mask_in。 */
   e = find_shader("ps_coverage");
   CHECK(e != NULL, "ps_coverage missing from the corpus");
   if (e) {
      probe_nir("ps_coverage", e->code, &probe);
      CHECK(probe.sample_mask_loads >= 1,
            "ps_coverage: load_sample_mask_in=%u, want >= 1",
            probe.sample_mask_loads);
      fprintf(stdout, "coverage ps_coverage: load_sample_mask_in=%u\n",
              probe.sample_mask_loads);
      run_chain(e->name, e->code, &r);
      CHECK(r.pan_done && r.pan_ok, "ps_coverage: panfrost compile failed");
      ++cases;
   }

   /* ps_depth_ge：oDepthGE 的深度布局是 GREATER；ps_depth_le 的是 LESS。
    * ps_earlydepth 的 forceEarlyDepthStencil 落成 early_fragment_tests。 */
   e = find_shader("ps_depth_ge");
   CHECK(e != NULL, "ps_depth_ge missing from the corpus");
   if (e) {
      probe_nir("ps_depth_ge", e->code, &probe);
      CHECK(probe.depth_layout == FRAG_DEPTH_LAYOUT_GREATER,
            "ps_depth_ge: depth_layout=%u, want %u",
            probe.depth_layout, (unsigned)FRAG_DEPTH_LAYOUT_GREATER);
      fprintf(stdout, "depth ps_depth_ge: layout=%u\n", probe.depth_layout);
      run_chain(e->name, e->code, &r);
      CHECK(r.pan_done && r.pan_ok, "ps_depth_ge: panfrost compile failed");
      ++cases;
   }

   e = find_shader("ps_depth_le");
   CHECK(e != NULL, "ps_depth_le missing from the corpus");
   if (e) {
      probe_nir("ps_depth_le", e->code, &probe);
      CHECK(probe.depth_layout == FRAG_DEPTH_LAYOUT_LESS,
            "ps_depth_le: depth_layout=%u, want %u",
            probe.depth_layout, (unsigned)FRAG_DEPTH_LAYOUT_LESS);
      fprintf(stdout, "depth ps_depth_le: layout=%u\n", probe.depth_layout);
      run_chain(e->name, e->code, &r);
      CHECK(r.pan_done && r.pan_ok, "ps_depth_le: panfrost compile failed");
      ++cases;
   }

   e = find_shader("ps_earlydepth");
   CHECK(e != NULL, "ps_earlydepth missing from the corpus");
   if (e) {
      probe_nir("ps_earlydepth", e->code, &probe);
      CHECK(probe.early_fragment_tests,
            "ps_earlydepth: early_fragment_tests is not set");
      fprintf(stdout, "depth ps_earlydepth: early_fragment_tests=%u\n",
              probe.early_fragment_tests);
      run_chain(e->name, e->code, &r);
      CHECK(r.pan_done && r.pan_ok, "ps_earlydepth: panfrost compile failed");
      ++cases;
   }

   /* 模板参考值输出：oStencilRef 落成 FRAG_RESULT_STENCIL，panfrost 能编。
    * 语料里没有 ps_5_0 写 SV_StencilRef 的样本，用手写 token 流。 */
   gen_stencil_ref(&p);
   probe_nir("stencil_ref", p.code, &probe);
   CHECK(probe.stencil_output,
         "stencil_ref: no FRAG_RESULT_STENCIL output");
   fprintf(stdout, "stencil stencil_ref: FRAG_RESULT_STENCIL=%u\n",
           probe.stencil_output);
   run_chain("stencil_ref", p.code, &r);
   CHECK(r.pan_done && r.pan_ok, "stencil_ref: panfrost compile failed");
   ++cases;

   /* 回错边界：写 oStencilRef 没有声明、声明带下标。 */
   gen_stencil_ref_undeclared(&p);
   run_chain("stencil_ref_undeclared", p.code, &r);
   CHECK(r.xlate_failed, "stencil_ref_undeclared: translation did not fail");
   CHECK(r.fail_reason &&
         strstr(r.fail_reason, "without dcl_output oStencilRef"),
         "stencil_ref_undeclared: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject stencil_ref_undeclared: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   gen_indexed_stencil_ref(&p);
   run_chain("indexed_stencil_ref", p.code, &r);
   CHECK(r.xlate_failed, "indexed_stencil_ref: translation did not fail");
   CHECK(r.fail_reason &&
         strstr(r.fail_reason, "stencil reference output declared with index"),
         "indexed_stencil_ref: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject indexed_stencil_ref: %s\n",
           r.fail_reason ? r.fail_reason : "?");
   cases += 2;

   /* 非像素阶段声明 oStencilRef：顶点阶段回错写阶段类型，外壳阶段走输出
    * 声明分支回错写操作数类型。 */
   gen_stencil_ref_vs(&p);
   run_chain("stencil_ref_vs", p.code, &r);
   CHECK(r.xlate_failed, "stencil_ref_vs: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "declared in shader type"),
         "stencil_ref_vs: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject stencil_ref_vs: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   gen_stencil_ref_hs(&p);
   run_chain("stencil_ref_hs", p.code, &r);
   CHECK(r.xlate_failed, "stencil_ref_hs: translation did not fail");
   CHECK(r.fail_reason &&
         strstr(r.fail_reason,
                "hull shader output declaration with operand type 41"),
         "stencil_ref_hs: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject stencil_ref_hs: %s\n",
           r.fail_reason ? r.fail_reason : "?");
   cases += 2;

   /* 回错边界：bufinfo 用在 2D 纹理 SRV 上、gather4_c 用在 3D 纹理上，都回错
    * 写操作码名与资源（不 abort）。 */
   gen_bufinfo_on_texture(&p);
   run_chain("bufinfo_on_texture2d", p.code, &r);
   CHECK(r.xlate_failed, "bufinfo_on_texture2d: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "bufinfo"),
         "bufinfo_on_texture2d: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.fail_reason && strstr(r.fail_reason, "resource 0"),
         "bufinfo_on_texture2d: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject bufinfo_on_texture2d: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   gen_gather_c_on_3d(&p);
   run_chain("gather4_c_on_texture3d", p.code, &r);
   CHECK(r.xlate_failed, "gather4_c_on_texture3d: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "GATHER4_C"),
         "gather4_c_on_texture3d: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.fail_reason && strstr(r.fail_reason, "not supported"),
         "gather4_c_on_texture3d: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject gather4_c_on_texture3d: %s\n",
           r.fail_reason ? r.fail_reason : "?");
   cases += 2;

   fprintf(stdout, "sample-eval: %u NIR and panfrost cases\n", cases);
}

/* -------------------------------------------------------------------------
 * 算术指令写深度输出：值级用例。
 *
 * 深度输出（oDepth、oDepthGE、oDepthLE）是 1 分量的标量寄存器，任何算术指令
 * 都可以写它，写入的是运算结果的 x 分量。fxc 对 "return c.z / c.w;" 发
 * div oDepth, v1.z, v1.w，对 "return saturate(dot(a, b));" 发
 * dp3_sat oDepth, ...（语料 ps_depth_div、ps_depth_dot 即这两种形状）。
 * 这里的源都是立即数，整链到 NIR 后取 FRAG_RESULT_DEPTH 的折叠常量逐位核对，
 * 并核翻译没有写 "shader translation failure" 行：
 *   - mov：原有路径；
 *   - div：真实程序里常见的指令形状（return a / b;）；
 *   - dp3：点积读源的全部分量，只把源 0 换成 .x 会算成 1+1+1；
 *   - add 的源是四分量 l(1,2,3,4)：写 x 分量应取 1 + 10，取 .z 会得 31；
 *   - mad_sat：饱和照原指令，1.25 夹到 1.0；
 *   - oDepthLE、oDepthGE 与 oDepth 同路。
 * ------------------------------------------------------------------------- */

static void
sp_imm4u(struct sample_prog *p, unsigned x, unsigned y, unsigned z, unsigned w);

struct depth_src {
   bool vec4;          /* 真：四分量立即数；假：1 分量立即数，只用 v[0] */
   float v[4];
};

/* ps_5_0：dcl_output <深度输出>；<op>[_sat] <深度输出>, 源...；ret。 */
static void
gen_depth_write(struct sample_prog *p, D3D10_SB_OPERAND_TYPE out_type,
                D3D10_SB_OPCODE_TYPE op, bool saturate, unsigned nsrc,
                const struct depth_src *src)
{
   p->n = 0;
   sp_put(p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                D3D10_SB_PIXEL_SHADER, 5, 0));
   sp_put(p, 0);

   sp_dcl_output_depth(p, out_type);

   sp_i_begin(p, op);
   p->code[p->ins] |= ENCODE_D3D10_SB_INSTRUCTION_SATURATE(saturate);
   sp_dst_0d(p, out_type, D3D10_SB_OPERAND_1_COMPONENT);
   for (unsigned i = 0; i < nsrc; i++) {
      if (src[i].vec4)
         sp_imm4u(p, fui(src[i].v[0]), fui(src[i].v[1]), fui(src[i].v[2]),
                  fui(src[i].v[3]));
      else
         sp_imm1(p, fui(src[i].v[0]));
   }
   sp_i_end(p);

   sp_finish(p);
}

/* tgsi_to_nir 把 POSITION.z 落成 1 分量的 FRAG_RESULT_DEPTH 输出变量。 */
static bool
nir_depth_output_value(nir_shader *nir, unsigned *bits)
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_deref)
               continue;
            nir_variable *var = nir_intrinsic_get_var(intr, 0);
            if (!var || var->data.mode != nir_var_shader_out ||
                var->data.location != FRAG_RESULT_DEPTH)
               continue;
            if (!nir_src_is_const(intr->src[1]))
               return false;
            *bits = (unsigned)nir_src_comp_as_uint(intr->src[1], 0);
            return true;
         }
      }
   }
   return false;
}

static void
check_depth_write(const char *name, D3D10_SB_OPERAND_TYPE out_type,
                  D3D10_SB_OPCODE_TYPE op, bool saturate, unsigned nsrc,
                  const struct depth_src *src, float want)
{
   static struct sample_prog p;
   unsigned output_mapping[PIPE_MAX_SHADER_OUTPUTS];
   const struct tgsi_token *tokens;
   struct chain_result r;
   unsigned lines, bits = 0;
   nir_shader *nir;

   gen_depth_write(&p, out_type, op, saturate, nsrc, src);

   tokens = test_translate(p.code, output_mapping, NULL);
   lines = dx10_shader_failure_count();
   CHECK(tokens != NULL, "%s: translation failed (%s)", name,
         dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
   CHECK(lines == 0, "%s: translation logged %u shader translation failure "
         "line(s)", name, lines);
   if (!tokens)
      return;

   nir = tgsi_to_nir(tokens, &g_screen, false);
   FREE((void *)tokens);
   CHECK(nir != NULL, "%s: tgsi_to_nir failed", name);
   if (!nir)
      return;
   nir_validate_shader(nir, "depth write test: after tgsi_to_nir");

   const bool folded = nir_depth_output_value(nir, &bits);
   CHECK(folded, "%s: depth output is not a folded constant", name);
   if (folded)
      CHECK(bits == fui(want), "%s: depth = %g (0x%08x), want %g (0x%08x)",
            name, uif(bits), bits, want, fui(want));
   ralloc_free(nir);

   /* 后端也要收：整链到 panfrost 编译。 */
   run_chain(name, p.code, &r);
   CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
         "%s: panfrost compile failed", name);

   fprintf(stdout, "depth-write %s: %g\n", name, folded ? uif(bits) : -1.0f);
}

/* eval_snapped 的偏移截位、eval_* 的带下标输入与 gather4_po 的偏移截位。 */
static void
run_eval_offset_tests(void)
{
   struct sample_prog p;
   struct sample_probe probe;
   struct chain_result r;
   const struct sm5_corpus_shader *e;

   /* eval_snapped 的立即数偏移 (9, -9)：只取低 4 位并按有符号数解释，
    * 9 → -7、-9（0xfffffff7）→ 7，偏移是 (-7/16, 7/16)。改前直接除以 16。 */
   p.n = 0;
   sp_put(&p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                 D3D10_SB_PIXEL_SHADER, 5, 0));
   sp_put(&p, 0);
   sp_dcl_input_ps(&p, 0, D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_dcl_output(&p, 0);
   sp_i_begin(&p, DX11_SM5_OPCODE_EVAL_SNAPPED);
   sp_dst(&p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_src(&p, D3D10_SB_OPERAND_TYPE_INPUT, 0, D3D10_SB_4_COMPONENT_X,
          D3D10_SB_4_COMPONENT_Y, D3D10_SB_4_COMPONENT_Z,
          D3D10_SB_4_COMPONENT_W);
   sp_imm4u(&p, 9, 0xfffffff7u, 0, 0);
   sp_i_end(&p);
   sp_finish(&p);
   probe_nir("eval_snapped_wrap", p.code, &probe);
   CHECK(probe.interp_offset == 1 && probe.interp_offset_const == 1 &&
         probe.interp_offset_x == -0.4375 && probe.interp_offset_y == 0.4375,
         "eval_snapped_wrap: offset (%f, %f) const=%u, want (-0.4375, 0.4375)",
         probe.interp_offset_x, probe.interp_offset_y, probe.interp_offset_const);
   fprintf(stdout, "eval_snapped_wrap: offset=(%f, %f)\n", probe.interp_offset_x,
           probe.interp_offset_y);

   /* eval_centroid o0, v[r0.x + 0]，v0..v2 已声明：每个输入各插值一次再按
    * 下标选（tgsi_to_nir 的 INTERP 不收间接源）。改前带下标的输入回错。
    * r0.x 取自 cb0[0].x：下标是常量（例如未写过的 r0）时 tgsi_to_nir 的收尾
    * 优化会把选择折成一个输入，只剩一次插值。 */
   p.n = 0;
   sp_put(&p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                 D3D10_SB_PIXEL_SHADER, 5, 0));
   sp_put(&p, 0);
   sp_put(&p, ENCODE_D3D10_SB_OPCODE_TYPE(D3D10_SB_OPCODE_DCL_CONSTANT_BUFFER) |
              ENCODE_D3D10_SB_D3D10_SB_CONSTANT_BUFFER_ACCESS_PATTERN(
                 D3D10_SB_CONSTANT_BUFFER_IMMEDIATE_INDEXED) |
              ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(4));
   sp_put(&p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER) |
              ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                 D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
              D3D10_SB_OPERAND_4_COMPONENT_NOSWIZZLE |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_2D) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                 0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                 1, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   sp_put(&p, 0);                     /* cb0 */
   sp_put(&p, 1);                     /* 1 个 16 字节项 */
   for (unsigned k = 0; k < 3; k++)
      sp_dcl_input_ps(&p, k, D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   /* mov r0.x, cb0[0].x */
   sp_i_begin(&p, D3D10_SB_OPCODE_MOV);
   sp_dst(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0, D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   sp_put(&p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER) |
              ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                 D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(D3D10_SB_4_COMPONENT_X) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_2D) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                 0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                 1, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   sp_put(&p, 0);
   sp_put(&p, 0);
   sp_i_end(&p);
   sp_i_begin(&p, DX11_SM5_OPCODE_EVAL_CENTROID);
   sp_dst(&p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_put(&p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_INPUT) |
              ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                 D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
              D3D10_SB_OPERAND_4_COMPONENT_NOSWIZZLE |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                 0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE));
   sp_put(&p, 0);
   sp_put(&p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
              ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                 D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(D3D10_SB_4_COMPONENT_X) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                 0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   sp_put(&p, 0);
   sp_i_end(&p);
   sp_finish(&p);
   probe_nir("eval_centroid_indexed", p.code, &probe);
   CHECK(probe.interp_centroid == 3,
         "eval_centroid_indexed: %u centroid interpolations, want 3 (v0..v2)",
         probe.interp_centroid);
   run_chain("eval_centroid_indexed", p.code, &r);
   CHECK(!r.xlate_failed && r.pan_done && r.pan_ok,
         "eval_centroid_indexed: chain failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "eval_centroid_indexed: centroid=%u\n", probe.interp_centroid);

   /* gather4_po 的寄存器偏移只取低 6 位（IBFE(offset, 0, 6)）。 */
   e = find_shader("sample_gather_po");
   CHECK(e != NULL, "sample_gather_po missing from the corpus");
   if (e) {
      const struct tgsi_token *tokens = test_translate(e->code, NULL, NULL);
      struct tgsi_parse_context ctx;
      unsigned ibfe6 = 0;

      CHECK(tokens != NULL, "sample_gather_po: translation failed");
      if (tokens && tgsi_parse_init(&ctx, tokens) == TGSI_PARSE_OK) {
         while (!tgsi_parse_end_of_tokens(&ctx)) {
            tgsi_parse_token(&ctx);
            if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_INSTRUCTION &&
                ctx.FullToken.FullInstruction.Instruction.Opcode ==
                   TGSI_OPCODE_IBFE)
               ibfe6++;
         }
         tgsi_parse_free(&ctx);
      }
      CHECK(ibfe6 >= 1, "sample_gather_po: %u IBFE, want at least 1 (the 6-bit "
            "offset sign extension)", ibfe6);
      fprintf(stdout, "sample_gather_po: ibfe=%u\n", ibfe6);
      if (tokens)
         FREE((void *)tokens);
   }
}

static void
run_depth_write_tests(void)
{
   const struct depth_src mov[] = {{false, {0.25f}}};
   const struct depth_src div[] = {{false, {3.0f}}, {false, {2.0f}}};
   const struct depth_src dp3[] = {{true, {1.0f, 2.0f, 3.0f, 100.0f}},
                                   {true, {1.0f, 1.0f, 1.0f, 100.0f}}};
   const struct depth_src add4[] = {{true, {1.0f, 2.0f, 3.0f, 4.0f}},
                                    {true, {10.0f, 20.0f, 30.0f, 40.0f}}};
   const struct depth_src mad[] = {{false, {2.0f}}, {false, {0.75f}},
                                   {false, {-0.25f}}};
   const struct depth_src mul[] = {{false, {0.5f}}, {false, {0.5f}}};
   const struct depth_src max[] = {{false, {0.125f}}, {false, {0.375f}}};

   check_depth_write("mov_odepth", D3D10_SB_OPERAND_TYPE_OUTPUT_DEPTH,
                     D3D10_SB_OPCODE_MOV, false, 1, mov, 0.25f);
   check_depth_write("div_odepth", D3D10_SB_OPERAND_TYPE_OUTPUT_DEPTH,
                     D3D10_SB_OPCODE_DIV, false, 2, div, 1.5f);
   check_depth_write("dp3_odepth", D3D10_SB_OPERAND_TYPE_OUTPUT_DEPTH,
                     D3D10_SB_OPCODE_DP3, false, 2, dp3, 6.0f);
   check_depth_write("add_odepth_vec4", D3D10_SB_OPERAND_TYPE_OUTPUT_DEPTH,
                     D3D10_SB_OPCODE_ADD, false, 2, add4, 11.0f);
   check_depth_write("mad_sat_odepth", D3D10_SB_OPERAND_TYPE_OUTPUT_DEPTH,
                     D3D10_SB_OPCODE_MAD, true, 3, mad, 1.0f);
   check_depth_write("mul_odepth_le",
                     D3D11_SB_OPERAND_TYPE_OUTPUT_DEPTH_LESS_EQUAL,
                     D3D10_SB_OPCODE_MUL, false, 2, mul, 0.25f);
   check_depth_write("max_odepth_ge",
                     D3D11_SB_OPERAND_TYPE_OUTPUT_DEPTH_GREATER_EQUAL,
                     D3D10_SB_OPCODE_MAX, false, 2, max, 0.375f);

   fprintf(stdout, "depth-write: 7 cases\n");
}

/* -------------------------------------------------------------------------
 * 计算阶段：线程组声明、四个线程编号与 sync 的 16 种标志组合。
 * 组内共享内存的用例在下面 run_cs_tgsm_tests。
 *
 * 线程编号与 sync 用手写 token 流，理由如下（实测）：fxc 10.1 即使带 /Od，
 * 也会把"只读不用"的线程编号与没有副作用的 GroupMemoryBarrierWithGroupSync()
 * 整段删掉，cs_5_0 只剩 dcl_thread_group 与 ret。复现：`fxc /T cs_5_0 /E main
 * /Od /Qstrip_reflect /Qstrip_debug` 编 `[numthreads(1,1,1)]` 里
 * `if (tid.x == 0) GroupMemoryBarrierWithGroupSync();`，反汇编只剩
 * `dcl_thread_group 1, 1, 1` 与 `ret`。cs_* 语料都写
 * UAV 或 TGSM 才留得下这些指令，所以真实语料的整链覆盖用 UAV 与 TGSM 的
 * 用例；这里的手写流补组合与边界。
 * ------------------------------------------------------------------------- */

#define CS_MAX_DWORDS 64

struct cs_prog {
   unsigned code[CS_MAX_DWORDS];
   unsigned ndw;
};

static void
cs_put(struct cs_prog *p, unsigned v)
{
   if (p->ndw < CS_MAX_DWORDS)
      p->code[p->ndw++] = v;
}

static void
cs_begin(struct cs_prog *p)
{
   memset(p, 0, sizeof(*p));
   p->code[0] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
      D3D11_SB_COMPUTE_SHADER, 5, 0);
   p->ndw = 2;   /* code[1] 是总长，cs_end 回填 */
}

static void
cs_end(struct cs_prog *p)
{
   p->code[1] = p->ndw;
}

/* dcl_input vX[.mask]：0 维、4 分量、掩码模式。 */
static void
cs_dcl_input(struct cs_prog *p, D3D10_SB_OPERAND_TYPE type, unsigned mask)
{
   cs_put(p, test_insn_token(D3D10_SB_OPCODE_DCL_INPUT, 2));
   cs_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(type) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D));
}

static void
cs_dcl_temps(struct cs_prog *p, unsigned count)
{
   cs_put(p, test_insn_token(D3D10_SB_OPCODE_DCL_TEMPS, 2));
   cs_put(p, count);
}

static void
cs_dcl_thread_group(struct cs_prog *p, unsigned x, unsigned y, unsigned z)
{
   cs_put(p, test_insn_token(DX10_SM5_OPCODE_DCL_THREAD_GROUP, 4));
   cs_put(p, x);
   cs_put(p, y);
   cs_put(p, z);
}

/* sync 的四个标志位在操作码记号里，没有操作数。 */
static void
cs_sync(struct cs_prog *p, unsigned flags)
{
   cs_put(p, ENCODE_D3D10_SB_OPCODE_TYPE(DX10_SM5_OPCODE_SYNC) |
             ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(1) |
             ENCODE_D3D11_SB_SYNC_FLAGS(flags));
}

/* 0 维线程编号源操作数，四个分量都是同一个分量。 */
static unsigned
cs_id_src(unsigned type, unsigned comp)
{
   return ENCODE_D3D10_SB_OPERAND_TYPE(type) |
          ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
          ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
             D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
          ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(comp, comp, comp, comp) |
          ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D);
}

/* mov r<dst>.<mask>, v<id>.<comp> */
static void
cs_mov_id(struct cs_prog *p, unsigned dst_index, unsigned dst_mask,
          unsigned type, unsigned comp)
{
   cs_put(p, test_insn_token(D3D10_SB_OPCODE_MOV, 4));
   cs_put(p, test_dst_mask(D3D10_SB_OPERAND_TYPE_TEMP, dst_mask));
   cs_put(p, dst_index);
   cs_put(p, cs_id_src(type, comp));
}

/* or r<dst>.<comp>, r<a>.<ca>, r<b>.<cb> */
static void
cs_or_temps(struct cs_prog *p, unsigned dst_index, unsigned dst_comp,
            unsigned a_index, unsigned a_comp,
            unsigned b_index, unsigned b_comp)
{
   cs_put(p, test_insn_token(D3D10_SB_OPCODE_OR, 7));
   cs_put(p, test_dst_mask(D3D10_SB_OPERAND_TYPE_TEMP,
                           1u << (D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT +
                                  dst_comp)));
   cs_put(p, dst_index);
   cs_put(p, test_src_plain(D3D10_SB_OPERAND_TYPE_TEMP) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(a_comp, a_comp,
                                                        a_comp, a_comp));
   cs_put(p, a_index);
   cs_put(p, test_src_plain(D3D10_SB_OPERAND_TYPE_TEMP) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(b_comp, b_comp,
                                                        b_comp, b_comp));
   cs_put(p, b_index);
}

/* if_nz r<index>.<comp> ... endif：里面放一条屏障，防止整段被当死代码删掉。 */
static void
cs_if_nz(struct cs_prog *p, unsigned temp_index, unsigned comp)
{
   cs_put(p, test_insn_token(D3D10_SB_OPCODE_IF, 3) |
             ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(
                D3D10_SB_INSTRUCTION_TEST_NONZERO));
   cs_put(p, test_src_plain(D3D10_SB_OPERAND_TYPE_TEMP) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(comp, comp, comp, comp));
   cs_put(p, temp_index);
}

static void
cs_endif(struct cs_prog *p)
{
   cs_put(p, test_insn_token(D3D10_SB_OPCODE_ENDIF, 1));
}

static void
cs_ret(struct cs_prog *p)
{
   cs_put(p, test_insn_token(D3D10_SB_OPCODE_RET, 1));
}

/* 四个线程编号各读一次，值用来决定一个带屏障的分支。线程组 8x4x2。 */
static void
gen_cs_thread_ids(struct cs_prog *p)
{
   cs_begin(p);
   cs_dcl_input(p, D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID,
                D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   cs_dcl_input(p, D3D11_SB_OPERAND_TYPE_INPUT_THREAD_GROUP_ID,
                D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   cs_dcl_input(p, D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID_IN_GROUP,
                D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   cs_dcl_input(p, D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID_IN_GROUP_FLATTENED,
                D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   cs_dcl_temps(p, 2);
   cs_dcl_thread_group(p, 8, 4, 2);
   cs_mov_id(p, 0, D3D10_SB_OPERAND_4_COMPONENT_MASK_X,
             D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID, D3D10_SB_4_COMPONENT_X);
   cs_mov_id(p, 0, D3D10_SB_OPERAND_4_COMPONENT_MASK_Y,
             D3D11_SB_OPERAND_TYPE_INPUT_THREAD_GROUP_ID, D3D10_SB_4_COMPONENT_X);
   cs_mov_id(p, 0, D3D10_SB_OPERAND_4_COMPONENT_MASK_Z,
             D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID_IN_GROUP,
             D3D10_SB_4_COMPONENT_X);
   cs_mov_id(p, 0, D3D10_SB_OPERAND_4_COMPONENT_MASK_W,
             D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID_IN_GROUP_FLATTENED,
             D3D10_SB_4_COMPONENT_X);
   cs_or_temps(p, 1, D3D10_SB_4_COMPONENT_X,
               0, D3D10_SB_4_COMPONENT_X, 0, D3D10_SB_4_COMPONENT_Y);
   cs_or_temps(p, 1, D3D10_SB_4_COMPONENT_X,
               1, D3D10_SB_4_COMPONENT_X, 0, D3D10_SB_4_COMPONENT_Z);
   cs_or_temps(p, 1, D3D10_SB_4_COMPONENT_X,
               1, D3D10_SB_4_COMPONENT_X, 0, D3D10_SB_4_COMPONENT_W);
   cs_if_nz(p, 1, D3D10_SB_4_COMPONENT_X);
   cs_sync(p, D3D11_SB_SYNC_THREADS_IN_GROUP);
   cs_endif(p);
   cs_ret(p);
   cs_end(p);
}

/* 线程组 1024x1x1（与 cs_numthreads1024 的 dcl_thread_group 同值），
 * 读一次 vThreadID.x 并保住它。 */
static void
gen_cs_thread_group_1024(struct cs_prog *p)
{
   cs_begin(p);
   cs_dcl_input(p, D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID,
                D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   cs_dcl_temps(p, 1);
   cs_dcl_thread_group(p, 1024, 1, 1);
   cs_mov_id(p, 0, D3D10_SB_OPERAND_4_COMPONENT_MASK_X,
             D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID, D3D10_SB_4_COMPONENT_X);
   cs_if_nz(p, 0, D3D10_SB_4_COMPONENT_X);
   cs_sync(p, D3D11_SB_SYNC_THREADS_IN_GROUP);
   cs_endif(p);
   cs_ret(p);
   cs_end(p);
}

/* 只有一个 sync 的着色器，线程组 1x1x1。 */
static void
gen_cs_sync(struct cs_prog *p, unsigned flags)
{
   cs_begin(p);
   cs_dcl_thread_group(p, 1, 1, 1);
   if (flags)
      cs_sync(p, flags);
   cs_ret(p);
   cs_end(p);
}

/* ---- 组内共享内存 ----
 *
 * fxc 不会为"只写组内共享内存、结果没用"的程序留下指令，语料里的
 * cs_groupshared / cs_tgsm_32k 又都写结构化 UAV。为了在这里核到 g# 的读写
 * 与原子，这里合成 token 流；编码按 fxc 10.1 的反汇编抄：
 *   store_structured g0.x, vThreadIDInGroup.x, l(0), vThreadID.x
 *   imm_atomic_cmp_exch r0.x, g0, r0.xyxx, l(9), l(8)
 * 复现：`fxc /T cs_5_0 /E main /Qstrip_reflect /Qstrip_debug` 编一个读写
 * groupshared 数组并写 RWStructuredBuffer 的程序，再用 /Fc 看反汇编。 */

/* dcl_tgsm_raw g<slot>, <bytes> */
static void
cs_dcl_tgsm_raw(struct cs_prog *p, unsigned slot, unsigned bytes)
{
   cs_put(p, test_insn_token(DX10_SM5_OPCODE_DCL_TGSM_RAW, 4));
   cs_put(p, test_dst_plain(D3D11_SB_OPERAND_TYPE_THREAD_GROUP_SHARED_MEMORY,
                            D3D10_SB_OPERAND_0_COMPONENT));
   cs_put(p, slot);
   cs_put(p, bytes);
}

/* dcl_tgsm_structured g<slot>, <stride>, <count> */
static void
cs_dcl_tgsm_structured(struct cs_prog *p, unsigned slot, unsigned stride,
                       unsigned count)
{
   cs_put(p, test_insn_token(DX10_SM5_OPCODE_DCL_TGSM_STRUCTURED, 5));
   cs_put(p, test_dst_plain(D3D11_SB_OPERAND_TYPE_THREAD_GROUP_SHARED_MEMORY,
                            D3D10_SB_OPERAND_0_COMPONENT));
   cs_put(p, slot);
   cs_put(p, stride);
   cs_put(p, count);
}

/* 4 分量掩码模式的目的 g#，写掩码选结构里的 32 位字。 */
static void
cs_put_tgsm_dst(struct cs_prog *p, unsigned slot, unsigned mask)
{
   cs_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(
                 D3D11_SB_OPERAND_TYPE_THREAD_GROUP_SHARED_MEMORY) |
              ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                 D3D10_SB_OPERAND_4_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                 D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                 D3D10_SB_OPERAND_INDEX_1D) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                 0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   cs_put(p, slot);
}

/* 0 分量的目的 g#，原子用。 */
static void
cs_put_tgsm_dst0(struct cs_prog *p, unsigned slot)
{
   cs_put(p, test_dst_plain(D3D11_SB_OPERAND_TYPE_THREAD_GROUP_SHARED_MEMORY,
                            D3D10_SB_OPERAND_0_COMPONENT));
   cs_put(p, slot);
}

/* 4 分量 swizzle 模式的源 g#。 */
static void
cs_put_tgsm_src(struct cs_prog *p, unsigned slot,
                unsigned s0, unsigned s1, unsigned s2, unsigned s3)
{
   cs_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(
                 D3D11_SB_OPERAND_TYPE_THREAD_GROUP_SHARED_MEMORY) |
              ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                 D3D10_SB_OPERAND_4_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                 D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(s0, s1, s2, s3) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                 D3D10_SB_OPERAND_INDEX_1D) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                 0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   cs_put(p, slot);
}

static void
cs_put_imm1(struct cs_prog *p, unsigned v)
{
   cs_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32) |
              ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                 D3D10_SB_OPERAND_1_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                 D3D10_SB_OPERAND_INDEX_0D));
   cs_put(p, v);
}

static void
cs_put_imm4(struct cs_prog *p, unsigned x, unsigned y, unsigned z, unsigned w)
{
   cs_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32) |
              ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                 D3D10_SB_OPERAND_4_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                 D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                 D3D10_SB_OPERAND_INDEX_0D));
   cs_put(p, x);
   cs_put(p, y);
   cs_put(p, z);
   cs_put(p, w);
}

/* 原始 g#：写一个字节偏移，屏障，再读同一个偏移。 */
static void
gen_cs_tgsm_raw(struct cs_prog *p)
{
   cs_begin(p);
   cs_dcl_input(p, D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID_IN_GROUP,
                D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   cs_dcl_temps(p, 2);
   cs_dcl_thread_group(p, 4, 1, 1);
   cs_dcl_tgsm_raw(p, 0, 64);

   /* store_raw g0.x, l(4), vThreadIDInGroup.x */
   cs_put(p, test_insn_token(DX10_SM5_OPCODE_STORE_RAW, 6));
   cs_put_tgsm_dst(p, 0, D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   cs_put_imm1(p, 4);
   cs_put(p, cs_id_src(D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID_IN_GROUP,
                       D3D10_SB_4_COMPONENT_X));

   cs_sync(p, D3D11_SB_SYNC_THREADS_IN_GROUP |
              D3D11_SB_SYNC_THREAD_GROUP_SHARED_MEMORY);

   /* ld_raw r0.x, l(4), g0.xxxx */
   cs_put(p, test_insn_token(DX10_SM5_OPCODE_LD_RAW, 7));
   cs_put(p, test_dst_mask(D3D10_SB_OPERAND_TYPE_TEMP,
                           D3D10_SB_OPERAND_4_COMPONENT_MASK_X));
   cs_put(p, 0);
   cs_put_imm1(p, 4);
   cs_put_tgsm_src(p, 0, D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X,
                   D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X);

   cs_if_nz(p, 0, D3D10_SB_4_COMPONENT_X);
   cs_sync(p, D3D11_SB_SYNC_THREADS_IN_GROUP);
   cs_endif(p);
   cs_ret(p);
   cs_end(p);
}

/* 结构化 g#：步长 8、个数 4；写第 1 个元素字节偏移 4 处的字（g0.x，字节偏移
 * l(4)），用 g0.yyyy（字节偏移 0 起的第 1 个字）读回同一个字。store_structured
 * 的写掩码只能是 .x、.xy、.xyz、.xyzw（store-structured--sm5---asm- 的 Remarks），
 * g0.y 这种有空隙的掩码翻译回错。 */
static void
gen_cs_tgsm_structured(struct cs_prog *p)
{
   cs_begin(p);
   cs_dcl_input(p, D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID,
                D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   cs_dcl_temps(p, 2);
   cs_dcl_thread_group(p, 8, 1, 1);
   cs_dcl_tgsm_structured(p, 0, 8, 4);

   /* store_structured g0.x, l(1), l(4), vThreadID.x */
   cs_put(p, test_insn_token(DX10_SM5_OPCODE_STORE_STRUCTURED, 8));
   cs_put_tgsm_dst(p, 0, D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   cs_put_imm1(p, 1);
   cs_put_imm1(p, 4);
   cs_put(p, cs_id_src(D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID,
                       D3D10_SB_4_COMPONENT_X));

   cs_sync(p, D3D11_SB_SYNC_THREADS_IN_GROUP |
              D3D11_SB_SYNC_THREAD_GROUP_SHARED_MEMORY);

   /* ld_structured r0.x, l(1), l(0), g0.yyyy */
   cs_put(p, test_insn_token(DX10_SM5_OPCODE_LD_STRUCTURED, 9));
   cs_put(p, test_dst_mask(D3D10_SB_OPERAND_TYPE_TEMP,
                           D3D10_SB_OPERAND_4_COMPONENT_MASK_X));
   cs_put(p, 0);
   cs_put_imm1(p, 1);
   cs_put_imm1(p, 0);
   cs_put_tgsm_src(p, 0, D3D10_SB_4_COMPONENT_Y, D3D10_SB_4_COMPONENT_Y,
                   D3D10_SB_4_COMPONENT_Y, D3D10_SB_4_COMPONENT_Y);

   cs_if_nz(p, 0, D3D10_SB_4_COMPONENT_X);
   cs_sync(p, D3D11_SB_SYNC_THREADS_IN_GROUP);
   cs_endif(p);
   cs_ret(p);
   cs_end(p);
}

/* 两个原始声明：第二个的基址是第一个的字节数。写 g1 的 4、读 g1 的 8，
 * 字节地址应分别是 16 + 4 = 20 与 16 + 8 = 24。 */
static void
gen_cs_tgsm_two_decls(struct cs_prog *p)
{
   cs_begin(p);
   cs_dcl_input(p, D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID,
                D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   cs_dcl_temps(p, 2);
   cs_dcl_thread_group(p, 1, 1, 1);
   cs_dcl_tgsm_raw(p, 0, 16);
   cs_dcl_tgsm_raw(p, 1, 32);

   /* store_raw g1.x, l(4), vThreadID.x */
   cs_put(p, test_insn_token(DX10_SM5_OPCODE_STORE_RAW, 6));
   cs_put_tgsm_dst(p, 1, D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   cs_put_imm1(p, 4);
   cs_put(p, cs_id_src(D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID,
                       D3D10_SB_4_COMPONENT_X));

   /* ld_raw r0.x, l(8), g1.xxxx */
   cs_put(p, test_insn_token(DX10_SM5_OPCODE_LD_RAW, 7));
   cs_put(p, test_dst_mask(D3D10_SB_OPERAND_TYPE_TEMP,
                           D3D10_SB_OPERAND_4_COMPONENT_MASK_X));
   cs_put(p, 0);
   cs_put_imm1(p, 8);
   cs_put_tgsm_src(p, 1, D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X,
                   D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X);

   cs_if_nz(p, 0, D3D10_SB_4_COMPONENT_X);
   cs_sync(p, D3D11_SB_SYNC_THREADS_IN_GROUP);
   cs_endif(p);
   cs_ret(p);
   cs_end(p);
}

/* 原始 g# 上不带返回值的原子：atomic_umax g0, l(4), l(7)。 */
static void
gen_cs_tgsm_atomic_no_result(struct cs_prog *p)
{
   cs_begin(p);
   cs_dcl_thread_group(p, 1, 1, 1);
   cs_dcl_tgsm_raw(p, 0, 16);

   cs_put(p, test_insn_token(DX10_SM5_OPCODE_ATOMIC_UMAX, 7));
   cs_put_tgsm_dst0(p, 0);
   cs_put_imm1(p, 4);
   cs_put_imm1(p, 7);

   cs_ret(p);
   cs_end(p);
}

/* 结构化 g# 上带返回值的原子：imm_atomic_cmp_exch，比较值 9、写入值 8。 */
static void
gen_cs_tgsm_atomic_result(struct cs_prog *p)
{
   cs_begin(p);
   cs_dcl_temps(p, 1);
   cs_dcl_thread_group(p, 1, 1, 1);
   cs_dcl_tgsm_structured(p, 0, 4, 4);

   /* imm_atomic_cmp_exch r0.x, g0, l(1, 2, 0, 0), l(9), l(8) */
   cs_put(p, test_insn_token(DX10_SM5_OPCODE_IMM_ATOMIC_CMP_EXCH, 14));
   cs_put(p, test_dst_mask(D3D10_SB_OPERAND_TYPE_TEMP,
                           D3D10_SB_OPERAND_4_COMPONENT_MASK_X));
   cs_put(p, 0);
   cs_put_tgsm_dst0(p, 0);
   cs_put_imm4(p, 1, 2, 0, 0);
   cs_put_imm1(p, 9);
   cs_put_imm1(p, 8);

   cs_if_nz(p, 0, D3D10_SB_4_COMPONENT_X);
   cs_sync(p, D3D11_SB_SYNC_THREADS_IN_GROUP);
   cs_endif(p);
   cs_ret(p);
   cs_end(p);
}

/* CreateComputeShader 交 NIR 时 nir->info.shared_size 与 static_shared_mem
 * 都取 g# 声明的总长（翻译元数据的 tgsm_bytes，ComputeState.h 的纯逻辑），
 * panfrost 再拿它当 req_local_mem。harness 直调 pan_shader_compile，测不到这条
 * 接线；这里把同一份字节码翻成 NIR，按驱动同一函数填一遍状态再核。 */
static void
check_compute_nir_state(const char *name, const unsigned *code,
                        unsigned want_bytes)
{
   unsigned output_mapping[PIPE_MAX_SHADER_OUTPUTS];
   struct Shader_tgsi_info info;
   const struct tgsi_token *tokens =
      test_translate(code, output_mapping, &info);
   CHECK(tokens != NULL, "%s: translation failed for static_shared_mem check",
         name);
   if (!tokens)
      return;

   nir_shader *nir = tgsi_to_nir(tokens, &g_screen, false);
   FREE((void *)tokens);
   CHECK(nir != NULL, "%s: tgsi_to_nir failed for static_shared_mem check",
         name);
   if (!nir)
      return;

   CHECK(info.tgsm_bytes == want_bytes, "%s: tgsm_bytes=%u, want %u", name,
         info.tgsm_bytes, want_bytes);

   struct pipe_compute_state state = {0};
   ComputeNirState(nir, info.tgsm_bytes, &state);
   CHECK(state.ir_type == PIPE_SHADER_IR_NIR,
         "%s: ir_type=%u, want PIPE_SHADER_IR_NIR", name,
         (unsigned)state.ir_type);
   CHECK(state.static_shared_mem == nir->info.shared_size,
         "%s: static_shared_mem=%u, nir shared_size=%u", name,
         state.static_shared_mem, nir->info.shared_size);
   CHECK(state.static_shared_mem == want_bytes,
         "%s: static_shared_mem=%u, want %u (the declared g# bytes)", name,
         state.static_shared_mem, want_bytes);
   ralloc_free(nir);
}

static void
run_cs_tgsm_tests(void)
{
   struct cs_prog p;
   struct chain_result r;
   struct sample_probe probe;

   /* 原始 g#：load_shared 与 store_shared 各一条，偏移都应是 4；
    * shared_size 与 panfrost 的 wls_size 都按 32 KiB 上限写。 */
   gen_cs_tgsm_raw(&p);
   check_compute_nir_state("cs_tgsm_raw", p.code, 64);
   probe_nir("cs_tgsm_raw", p.code, &probe);
   CHECK(probe.tgsm_loads == 1 && probe.tgsm_stores == 1,
         "cs_tgsm_raw: NIR load_shared=%u store_shared=%u, want 1/1",
         probe.tgsm_loads, probe.tgsm_stores);
   CHECK(probe.tgsm_load_offset[0] == 4 && probe.tgsm_store_offset[0] == 4,
         "cs_tgsm_raw: offsets load=%u store=%u, want 4/4",
         probe.tgsm_load_offset[0], probe.tgsm_store_offset[0]);
   run_chain("cs_tgsm_raw", p.code, &r);
   CHECK(!r.xlate_failed, "cs_tgsm_raw: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir_done && !r.nir_failed, "cs_tgsm_raw: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir.load_shared == 1 && r.nir.store_shared == 1,
         "cs_tgsm_raw: load_shared=%u store_shared=%u, want 1/1",
         r.nir.load_shared, r.nir.store_shared);
   CHECK(r.nir.shared_size == 32768, "cs_tgsm_raw: shared_size=%u, want 32768",
         r.nir.shared_size);
   CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
         "cs_tgsm_raw: panfrost compile failed (bytes=%u)", r.pan.bytes);
   CHECK(r.pan.wls_size == 32768, "cs_tgsm_raw: wls_size=%u, want 32768",
         r.pan.wls_size);
   fprintf(stdout, "tgsm raw: bytes=64 load_shared=%u store_shared=%u "
                   "shared_size=%u wls=%u pan=%s bytes=%u\n",
           r.nir.load_shared, r.nir.store_shared, r.nir.shared_size,
           r.pan.wls_size, r.pan_ok ? "ok" : "FAIL", r.pan.bytes);

   /* 结构化 g#：步长 8、个数 4，写第 1 个元素的第 4 字节，再用 g0.yyyy 读回。
    * 写入的字节地址 = 1 * 8 + 4 = 12，读取 = 1 * 8 + 0 + 4（.y）= 12。 */
   gen_cs_tgsm_structured(&p);
   probe_nir("cs_tgsm_structured", p.code, &probe);
   CHECK(probe.tgsm_loads == 1 && probe.tgsm_stores == 1,
         "cs_tgsm_structured: NIR load_shared=%u store_shared=%u, want 1/1",
         probe.tgsm_loads, probe.tgsm_stores);
   CHECK(probe.tgsm_load_offset[0] == 12 && probe.tgsm_store_offset[0] == 12,
         "cs_tgsm_structured: offsets load=%u store=%u, want 12/12",
         probe.tgsm_load_offset[0], probe.tgsm_store_offset[0]);
   run_chain("cs_tgsm_structured", p.code, &r);
   CHECK(!r.xlate_failed, "cs_tgsm_structured: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir_done && !r.nir_failed,
         "cs_tgsm_structured: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir.load_shared == 1 && r.nir.store_shared == 1,
         "cs_tgsm_structured: load_shared=%u store_shared=%u, want 1/1",
         r.nir.load_shared, r.nir.store_shared);
   CHECK(r.nir.shared_size == 32768,
         "cs_tgsm_structured: shared_size=%u, want 32768", r.nir.shared_size);
   CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
         "cs_tgsm_structured: panfrost compile failed (bytes=%u)", r.pan.bytes);
   CHECK(r.pan.wls_size == 32768,
         "cs_tgsm_structured: wls_size=%u, want 32768", r.pan.wls_size);
   fprintf(stdout, "tgsm structured: stride=8 count=4 load_shared=%u "
                   "store_shared=%u shared_size=%u wls=%u pan=%s bytes=%u\n",
           r.nir.load_shared, r.nir.store_shared, r.nir.shared_size,
           r.pan.wls_size, r.pan_ok ? "ok" : "FAIL", r.pan.bytes);

   /* 两个声明：第二个的访问要加上第一个声明的字节数。 */
   gen_cs_tgsm_two_decls(&p);
   probe_nir("cs_tgsm_two_decls", p.code, &probe);
   CHECK(probe.tgsm_loads == 1 && probe.tgsm_stores == 1,
         "cs_tgsm_two_decls: NIR load_shared=%u store_shared=%u, want 1/1",
         probe.tgsm_loads, probe.tgsm_stores);
   CHECK(probe.tgsm_load_offset[0] == 24 && probe.tgsm_store_offset[0] == 20,
         "cs_tgsm_two_decls: offsets load=%u store=%u, want 24/20",
         probe.tgsm_load_offset[0], probe.tgsm_store_offset[0]);
   run_chain("cs_tgsm_two_decls", p.code, &r);
   CHECK(!r.xlate_failed, "cs_tgsm_two_decls: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir_done && !r.nir_failed, "cs_tgsm_two_decls: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
         "cs_tgsm_two_decls: panfrost compile failed (bytes=%u)", r.pan.bytes);
   CHECK(r.pan.wls_size == 32768,
         "cs_tgsm_two_decls: wls_size=%u, want 32768", r.pan.wls_size);
   fprintf(stdout, "tgsm two decls: base=16 load_offset=%u store_offset=%u "
                   "wls=%u pan=%s bytes=%u\n",
           probe.tgsm_load_offset[0], probe.tgsm_store_offset[0],
           r.pan.wls_size, r.pan_ok ? "ok" : "FAIL", r.pan.bytes);

   /* 不带返回值的原子。 */
   gen_cs_tgsm_atomic_no_result(&p);
   run_chain("cs_tgsm_atomic_no_result", p.code, &r);
   CHECK(!r.xlate_failed, "cs_tgsm_atomic_no_result: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir_done && !r.nir_failed,
         "cs_tgsm_atomic_no_result: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir.shared_atomic == 1 && r.nir.shared_atomic_swap == 0,
         "cs_tgsm_atomic_no_result: shared_atomic=%u swap=%u, want 1/0",
         r.nir.shared_atomic, r.nir.shared_atomic_swap);
   CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
         "cs_tgsm_atomic_no_result: panfrost compile failed (bytes=%u)",
         r.pan.bytes);
   CHECK(r.pan.wls_size == 32768,
         "cs_tgsm_atomic_no_result: wls_size=%u, want 32768", r.pan.wls_size);
   fprintf(stdout, "tgsm atomic: no result shared_atomic=%u shared_atomic_swap=%u "
                   "shared_size=%u wls=%u pan=%s bytes=%u\n",
           r.nir.shared_atomic, r.nir.shared_atomic_swap, r.nir.shared_size,
           r.pan.wls_size, r.pan_ok ? "ok" : "FAIL", r.pan.bytes);

   /* 带返回值的原子走 shared_atomic_swap。 */
   gen_cs_tgsm_atomic_result(&p);
   run_chain("cs_tgsm_atomic_result", p.code, &r);
   CHECK(!r.xlate_failed, "cs_tgsm_atomic_result: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir_done && !r.nir_failed,
         "cs_tgsm_atomic_result: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir.shared_atomic_swap == 1,
         "cs_tgsm_atomic_result: shared_atomic_swap=%u, want 1",
         r.nir.shared_atomic_swap);
   CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
         "cs_tgsm_atomic_result: panfrost compile failed (bytes=%u)",
         r.pan.bytes);
   CHECK(r.pan.wls_size == 32768,
         "cs_tgsm_atomic_result: wls_size=%u, want 32768", r.pan.wls_size);
   fprintf(stdout, "tgsm atomic: result shared_atomic=%u shared_atomic_swap=%u "
                   "shared_size=%u wls=%u pan=%s bytes=%u\n",
           r.nir.shared_atomic, r.nir.shared_atomic_swap, r.nir.shared_size,
           r.pan.wls_size, r.pan_ok ? "ok" : "FAIL", r.pan.bytes);

   /* 总量超 32 KiB：32768 + 8 字节，原因里写总量与上限。 */
   cs_begin(&p);
   cs_dcl_thread_group(&p, 1, 1, 1);
   cs_dcl_tgsm_raw(&p, 0, 32768);
   cs_dcl_tgsm_raw(&p, 1, 8);
   cs_ret(&p);
   cs_end(&p);
   run_chain("cs_tgsm_over_limit", p.code, &r);
   CHECK(r.xlate_failed, "cs_tgsm_over_limit: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "32776"),
         "cs_tgsm_over_limit: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   CHECK(r.fail_reason && strstr(r.fail_reason, "32768-byte limit"),
         "cs_tgsm_over_limit: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   CHECK(r.fail_reason && strstr(r.fail_reason, "DCL_TGSM_RAW (159)"),
         "cs_tgsm_over_limit: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject cs_tgsm_over_limit: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* 总量在 32 位里回绕的边界：4 + 0xfffffffc 会加成 0，必须按 64 位核。 */
   cs_begin(&p);
   cs_dcl_thread_group(&p, 1, 1, 1);
   cs_dcl_tgsm_raw(&p, 0, 4);
   cs_dcl_tgsm_raw(&p, 1, 0xfffffffcU);
   cs_ret(&p);
   cs_end(&p);
   run_chain("cs_tgsm_wrapping_total", p.code, &r);
   CHECK(r.xlate_failed, "cs_tgsm_wrapping_total: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "4294967296"),
         "cs_tgsm_wrapping_total: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.fail_reason && strstr(r.fail_reason, "32768-byte limit"),
         "cs_tgsm_wrapping_total: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject cs_tgsm_wrapping_total: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* g# 槽位超出翻译表。 */
   cs_begin(&p);
   cs_dcl_thread_group(&p, 1, 1, 1);
   cs_dcl_tgsm_raw(&p, 32, 4);
   cs_ret(&p);
   cs_end(&p);
   run_chain("cs_tgsm_slot_too_large", p.code, &r);
   CHECK(r.xlate_failed, "cs_tgsm_slot_too_large: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "g32"),
         "cs_tgsm_slot_too_large: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.fail_reason && strstr(r.fail_reason, "g0..g31"),
         "cs_tgsm_slot_too_large: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject cs_tgsm_slot_too_large: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* 结构化声明步长为 0：D3D 不允许，按回错处理。 */
   cs_begin(&p);
   cs_dcl_thread_group(&p, 1, 1, 1);
   cs_dcl_tgsm_structured(&p, 0, 0, 4);
   cs_ret(&p);
   cs_end(&p);
   run_chain("cs_tgsm_zero_stride", p.code, &r);
   CHECK(r.xlate_failed, "cs_tgsm_zero_stride: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "stride 0 and count 4"),
         "cs_tgsm_zero_stride: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject cs_tgsm_zero_stride: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* 没声明就读 g#：不能按偏移 0 处理。 */
   cs_begin(&p);
   cs_dcl_temps(&p, 1);
   cs_put(&p, test_insn_token(DX10_SM5_OPCODE_LD_RAW, 7));
   cs_put(&p, test_dst_mask(D3D10_SB_OPERAND_TYPE_TEMP,
                            D3D10_SB_OPERAND_4_COMPONENT_MASK_X));
   cs_put(&p, 0);
   cs_put_imm1(&p, 0);
   cs_put_tgsm_src(&p, 0, D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X,
                   D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X);
   cs_ret(&p);
   cs_end(&p);
   run_chain("cs_tgsm_undeclared", p.code, &r);
   CHECK(r.xlate_failed, "cs_tgsm_undeclared: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason,
                                 "before its dcl_tgsm_raw or dcl_tgsm_structured"),
         "cs_tgsm_undeclared: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject cs_tgsm_undeclared: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* 非计算阶段出现组内共享内存声明：回错写操作码编号与阶段。 */
   {
      struct test_stream s;

      test_stream_init(&s, 4);
      s.code[2] = test_insn_token(DX10_SM5_OPCODE_DCL_TGSM_RAW, 4);
      s.code[3] = test_dst_plain(
         D3D11_SB_OPERAND_TYPE_THREAD_GROUP_SHARED_MEMORY,
         D3D10_SB_OPERAND_0_COMPONENT);
      s.code[4] = 0;
      s.code[5] = 4;
      run_chain("ps_tgsm_reject", s.code, &r);
      CHECK(r.xlate_failed, "ps_tgsm_reject: translation did not fail");
      CHECK(r.fail_reason && strstr(r.fail_reason, "DCL_TGSM_RAW (159)"),
             "ps_tgsm_reject: reason \"%s\"",
             r.fail_reason ? r.fail_reason : "?");
      CHECK(r.fail_reason && strstr(r.fail_reason, "pixel"),
             "ps_tgsm_reject: reason \"%s\"",
             r.fail_reason ? r.fail_reason : "?");
      fprintf(stdout, "reject ps_tgsm_reject: %s\n",
              r.fail_reason ? r.fail_reason : "?");
   }

   /* 组内共享内存按声明总长申请：两个原始声明 16 + 32 = 48 字节，结构化
    * 8 x 4 = 32 字节；不是 4 的倍数的原始声明之后，下一个声明的起点按 4
    * 字节对齐（6 字节之后从 8 起，总长 16）。 */
   gen_cs_tgsm_two_decls(&p);
   check_compute_nir_state("cs_tgsm_two_decls", p.code, 48);
   gen_cs_tgsm_structured(&p);
   check_compute_nir_state("cs_tgsm_structured", p.code, 32);
   cs_begin(&p);
   cs_dcl_thread_group(&p, 1, 1, 1);
   cs_dcl_tgsm_raw(&p, 0, 6);
   cs_dcl_tgsm_raw(&p, 1, 8);
   cs_dcl_temps(&p, 1);
   /* ld_raw r0.x, l(0), g1.xxxx：g1 的起点是 8。 */
   cs_put(&p, test_insn_token(DX10_SM5_OPCODE_LD_RAW, 7));
   cs_put(&p, test_dst_mask(D3D10_SB_OPERAND_TYPE_TEMP,
                            D3D10_SB_OPERAND_4_COMPONENT_MASK_X));
   cs_put(&p, 0);
   cs_put_imm1(&p, 0);
   cs_put_tgsm_src(&p, 1, D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X,
                   D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X);
   /* 读出的值要有用处，否则 tgsi_to_nir 收尾时把没用的 load_shared 删掉，
    * 核不到偏移（同 gen_cs_tgsm_structured 的写法）。 */
   cs_if_nz(&p, 0, D3D10_SB_4_COMPONENT_X);
   cs_sync(&p, D3D11_SB_SYNC_THREADS_IN_GROUP);
   cs_endif(&p);
   cs_ret(&p);
   cs_end(&p);
   check_compute_nir_state("cs_tgsm_unaligned_decl", p.code, 16);
   probe_nir("cs_tgsm_unaligned_decl", p.code, &probe);
   CHECK(probe.tgsm_loads == 1 && probe.tgsm_load_offset[0] == 8,
         "cs_tgsm_unaligned_decl: load_shared=%u offset=%u, want 1/8",
         probe.tgsm_loads, probe.tgsm_load_offset[0]);

   /* 动态偏移夹在总长之内：ld_raw r0.x, vThreadIDInGroup.x, g0.xxxx 读
    * 64 字节声明的 g0，地址经一条 UMIN 夹到最后一个字（60）；立即数地址
    * 在翻译时夹，越界的 l(100) 变成 60，不发 UMIN。 */
   cs_begin(&p);
   cs_dcl_input(&p, D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID_IN_GROUP,
                D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   cs_dcl_temps(&p, 1);
   cs_dcl_thread_group(&p, 4, 1, 1);
   cs_dcl_tgsm_raw(&p, 0, 64);
   /* 操作码 1 + 目的 2 + 线程编号源 1（0 维下标）+ g0 源 2 = 6 个字。 */
   cs_put(&p, test_insn_token(DX10_SM5_OPCODE_LD_RAW, 6));
   cs_put(&p, test_dst_mask(D3D10_SB_OPERAND_TYPE_TEMP,
                            D3D10_SB_OPERAND_4_COMPONENT_MASK_X));
   cs_put(&p, 0);
   cs_put(&p, cs_id_src(D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID_IN_GROUP,
                        D3D10_SB_4_COMPONENT_X));
   cs_put_tgsm_src(&p, 0, D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X,
                   D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X);
   /* store_raw g0.x, l(100), r0.x */
   cs_put(&p, test_insn_token(DX10_SM5_OPCODE_STORE_RAW, 7));
   cs_put_tgsm_dst(&p, 0, D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   cs_put_imm1(&p, 100);
   cs_put(&p, test_src_plain(D3D10_SB_OPERAND_TYPE_TEMP));
   cs_put(&p, 0);
   cs_ret(&p);
   cs_end(&p);
   {
      const struct tgsi_token *tokens = test_translate(p.code, NULL, NULL);
      struct tgsi_parse_context ctx;
      unsigned umin_60 = 0, store_at_60 = 0;

      CHECK(tokens != NULL, "cs_tgsm_clamp: translation failed (%s)",
            dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
      if (tokens && tgsi_parse_init(&ctx, tokens) == TGSI_PARSE_OK) {
         while (!tgsi_parse_end_of_tokens(&ctx)) {
            const struct tgsi_full_instruction *in;

            tgsi_parse_token(&ctx);
            if (ctx.FullToken.Token.Type != TGSI_TOKEN_TYPE_INSTRUCTION)
               continue;
            in = &ctx.FullToken.FullInstruction;
            if (in->Instruction.Opcode == TGSI_OPCODE_UMIN &&
                in->Src[1].Register.File == TGSI_FILE_IMMEDIATE)
               umin_60++;
            if (in->Instruction.Opcode == TGSI_OPCODE_STORE &&
                in->Dst[0].Register.File == TGSI_FILE_MEMORY &&
                in->Src[0].Register.File == TGSI_FILE_IMMEDIATE)
               store_at_60++;
         }
         tgsi_parse_free(&ctx);
      }
      CHECK(umin_60 == 1, "cs_tgsm_clamp: %u UMIN with an immediate bound, "
            "want 1 (the dynamic load address)", umin_60);
      CHECK(store_at_60 == 1, "cs_tgsm_clamp: %u store(s) with an immediate "
            "address, want 1 (l(100) folded to 60)", store_at_60);
      if (tokens)
         FREE((void *)tokens);
   }
   probe_nir("cs_tgsm_clamp", p.code, &probe);
   CHECK(probe.tgsm_stores == 1 && probe.tgsm_store_offset[0] == 60,
         "cs_tgsm_clamp: store_shared=%u offset=%u, want 1/60",
         probe.tgsm_stores, probe.tgsm_store_offset[0]);
   run_chain("cs_tgsm_clamp", p.code, &r);
   CHECK(!r.xlate_failed && r.pan_done && r.pan_ok,
         "cs_tgsm_clamp: chain failed (%s)", r.fail_reason ? r.fail_reason : "?");

   fprintf(stdout, "tgsm: 5 chain cases (raw, structured, two declarations, "
                   "atomic without result, atomic with result), declared-size "
                   "and clamp cases, and 6 rejection cases\n");
}

/* -------------------------------------------------------------------------
 * 可读写资源的声明与读取。
 *
 * 读有类型、原始与结构化 UAV 的用例直接用 fxc 编出的语料；手写 token 流只补
 * 语料编不出的非法与边界情形：顶点阶段读 UAV（11_1 起放行）、外壳与域阶段读
 * UAV（仍回错）、未声明的槽位、槽位越界、结构步长不是 4 的倍数、资源类型与
 * 指令不匹配、bufinfo 用在纹理 UAV 上。另外两条手写用例把步长 8 与 yzwx 的
 * 取数字下标折成常量，核地址算法不是照 16 写死的。
 * ------------------------------------------------------------------------- */

/* 1 分量立即数源操作数用 sp_imm1；这里是 4 分量立即数（ld 的坐标）。 */
static void
sp_imm4u(struct sample_prog *p, unsigned x, unsigned y, unsigned z, unsigned w)
{
   sp_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(
                D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y,
                D3D10_SB_4_COMPONENT_Z, D3D10_SB_4_COMPONENT_W) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D));
   sp_put(p, x);
   sp_put(p, y);
   sp_put(p, z);
   sp_put(p, w);
}

static void
uav_prog_begin(struct sample_prog *p, D3D10_SB_TOKENIZED_PROGRAM_TYPE stage)
{
   p->n = 0;
   sp_put(p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(stage, 5, 0));
   sp_put(p, 0);
}

/* dcl_uav_typed_texture<dim> u<slot> (t0,t1,t2,t3)。 */
static void
uav_dcl_typed4(struct sample_prog *p, unsigned dimension, unsigned slot,
               D3D10_SB_RESOURCE_RETURN_TYPE t0,
               D3D10_SB_RESOURCE_RETURN_TYPE t1,
               D3D10_SB_RESOURCE_RETURN_TYPE t2,
               D3D10_SB_RESOURCE_RETURN_TYPE t3, bool glc)
{
   sp_i_begin(p, DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_TYPED);
   p->code[p->ins] |= ENCODE_D3D10_SB_RESOURCE_DIMENSION(dimension) |
                      ENCODE_D3D11_SB_ACCESS_COHERENCY_FLAGS(
                         glc ? D3D11_SB_GLOBALLY_COHERENT_ACCESS : 0);
   sp_dst(p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, slot,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_put(p, ENCODE_D3D10_SB_RESOURCE_RETURN_TYPE(t0, 0) |
             ENCODE_D3D10_SB_RESOURCE_RETURN_TYPE(t1, 1) |
             ENCODE_D3D10_SB_RESOURCE_RETURN_TYPE(t2, 2) |
             ENCODE_D3D10_SB_RESOURCE_RETURN_TYPE(t3, 3));
   sp_i_end(p);
}

/* dcl_uav_typed_texture<dim> u<slot> (ret,ret,ret,ret)。 */
static void
uav_dcl_typed(struct sample_prog *p, unsigned dimension, unsigned slot,
              D3D10_SB_RESOURCE_RETURN_TYPE ret, bool glc)
{
   uav_dcl_typed4(p, dimension, slot, ret, ret, ret, ret, glc);
}

static void
uav_dcl_raw(struct sample_prog *p, unsigned slot, bool glc)
{
   sp_i_begin(p, DX10_SM5_OPCODE_DCL_UAV_RAW);
   p->code[p->ins] |= ENCODE_D3D11_SB_ACCESS_COHERENCY_FLAGS(
      glc ? D3D11_SB_GLOBALLY_COHERENT_ACCESS : 0);
   sp_dst(p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, slot,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_i_end(p);
}

static void
uav_dcl_structured(struct sample_prog *p, unsigned slot, unsigned stride,
                   bool glc, bool counter)
{
   sp_i_begin(p, DX10_SM5_OPCODE_DCL_UAV_STRUCTURED);
   p->code[p->ins] |= ENCODE_D3D11_SB_ACCESS_COHERENCY_FLAGS(
                         glc ? D3D11_SB_GLOBALLY_COHERENT_ACCESS : 0) |
                      ENCODE_D3D11_SB_UAV_FLAGS(
                         counter ? D3D11_SB_UAV_HAS_ORDER_PRESERVING_COUNTER
                                 : 0);
   sp_dst(p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, slot,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_put(p, stride);
   sp_i_end(p);
}

static void
uav_dcl_resource_raw(struct sample_prog *p, unsigned slot)
{
   sp_i_begin(p, DX10_SM5_OPCODE_DCL_RESOURCE_RAW);
   sp_dst(p, D3D10_SB_OPERAND_TYPE_RESOURCE, slot,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_i_end(p);
}

static void
uav_dcl_resource_structured(struct sample_prog *p, unsigned slot,
                            unsigned stride)
{
   sp_i_begin(p, DX10_SM5_OPCODE_DCL_RESOURCE_STRUCTURED);
   sp_dst(p, D3D10_SB_OPERAND_TYPE_RESOURCE, slot,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_put(p, stride);
   sp_i_end(p);
}

/* ld_raw r0.<mask>, l(<byte_offset>), <type><slot>.<swizzle>。 */
static void
uav_ld_raw(struct sample_prog *p, D3D10_SB_OPERAND_TYPE mem_type, unsigned slot,
           unsigned byte_offset, unsigned sx, unsigned sy, unsigned sz,
           unsigned sw)
{
   sp_i_begin(p, DX10_SM5_OPCODE_LD_RAW);
   sp_dst(p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                D3D10_SB_OPERAND_1_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                D3D10_SB_OPERAND_INDEX_0D));
   sp_put(p, byte_offset);
   sp_src(p, mem_type, slot, sx, sy, sz, sw);
   sp_i_end(p);
}

/* ld_structured r0.<mask>, l(<index>), l(<byte_offset>), <type><slot>.xyzw。 */
static void
uav_ld_structured(struct sample_prog *p, D3D10_SB_OPERAND_TYPE mem_type,
                  unsigned slot, unsigned index, unsigned byte_offset)
{
   sp_i_begin(p, DX10_SM5_OPCODE_LD_STRUCTURED);
   sp_dst(p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                D3D10_SB_OPERAND_1_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                D3D10_SB_OPERAND_INDEX_0D));
   sp_put(p, index);
   sp_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                D3D10_SB_OPERAND_1_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                D3D10_SB_OPERAND_INDEX_0D));
   sp_put(p, byte_offset);
   sp_src(p, mem_type, slot, D3D10_SB_4_COMPONENT_X,
          D3D10_SB_4_COMPONENT_Y, D3D10_SB_4_COMPONENT_Z,
          D3D10_SB_4_COMPONENT_W);
   sp_i_end(p);
}

/* ld_uav_typed r0.xyzw, l(0,0,0,0), u<slot>.xyzw。 */
static void
uav_ld_typed(struct sample_prog *p, unsigned slot)
{
   sp_i_begin(p, DX11_SM5_OPCODE_LD_UAV_TYPED);
   sp_dst(p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_imm4u(p, 0, 0, 0, 0);
   sp_src(p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, slot,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y,
          D3D10_SB_4_COMPONENT_Z, D3D10_SB_4_COMPONENT_W);
   sp_i_end(p);
}

/* ld_uav_typed r0.<mask>, l(0,0,0,0), u<slot>.<swizzle>：fxc 把单分量的读
 * 结果放进 r0.y 时写成 ld_uav_typed r0.y, ..., u0.xxxx。 */
static void
uav_ld_typed_swz(struct sample_prog *p, unsigned slot, unsigned mask,
                 unsigned sx, unsigned sy, unsigned sz, unsigned sw)
{
   sp_i_begin(p, DX11_SM5_OPCODE_LD_UAV_TYPED);
   sp_dst(p, D3D10_SB_OPERAND_TYPE_TEMP, 0, mask);
   sp_imm4u(p, 0, 0, 0, 0);
   sp_src(p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, slot, sx, sy, sz,
          sw);
   sp_i_end(p);
}

/* store_raw <type><slot>.<mask>, l(<byte_offset>), l(1,2,3,4)。t# 与 u#
 * 都能拼，用来核只读的 SRV 被写时回错。 */
static void
uav_store_raw(struct sample_prog *p, D3D10_SB_OPERAND_TYPE mem_type,
              unsigned slot, unsigned mask, unsigned byte_offset)
{
   sp_i_begin(p, DX10_SM5_OPCODE_STORE_RAW);
   sp_dst(p, mem_type, slot, mask);
   sp_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                D3D10_SB_OPERAND_1_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                D3D10_SB_OPERAND_INDEX_0D));
   sp_put(p, byte_offset);
   sp_imm4u(p, 1, 2, 3, 4);
   sp_i_end(p);
}

/* store_structured <type><slot>.<mask>, l(<index>), l(<byte_offset>),
 * l(1,2,3,4)。 */
static void
uav_store_structured(struct sample_prog *p, D3D10_SB_OPERAND_TYPE mem_type,
                     unsigned slot, unsigned mask, unsigned index,
                     unsigned byte_offset)
{
   sp_i_begin(p, DX10_SM5_OPCODE_STORE_STRUCTURED);
   sp_dst(p, mem_type, slot, mask);
   sp_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                D3D10_SB_OPERAND_1_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                D3D10_SB_OPERAND_INDEX_0D));
   sp_put(p, index);
   sp_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                D3D10_SB_OPERAND_1_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                D3D10_SB_OPERAND_INDEX_0D));
   sp_put(p, byte_offset);
   sp_imm4u(p, 1, 2, 3, 4);
   sp_i_end(p);
}

/* store_uav_typed u<slot>.<mask>, l(x,y,z,w), l(1,2,3,4)。 */
static void
uav_store_typed(struct sample_prog *p, unsigned slot, unsigned mask,
                unsigned x, unsigned y, unsigned z, unsigned w)
{
   sp_i_begin(p, DX11_SM5_OPCODE_STORE_UAV_TYPED);
   sp_dst(p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, slot, mask);
   sp_imm4u(p, x, y, z, w);
   sp_imm4u(p, 1, 2, 3, 4);
   sp_i_end(p);
}

/* bufinfo r0.xyzw, u<slot>.xyzw */
static void
uav_bufinfo(struct sample_prog *p, unsigned slot)
{
   sp_i_begin(p, DX10_SM5_OPCODE_BUFINFO);
   sp_dst(p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_src(p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, slot,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y,
          D3D10_SB_4_COMPONENT_Z, D3D10_SB_4_COMPONENT_W);
   sp_i_end(p);
}

/* mov o0.xyzw, r0.xyzw */
static void
uav_output_temp(struct sample_prog *p)
{
   sp_i_begin(p, D3D10_SB_OPCODE_MOV);
   sp_dst(p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_src(p, D3D10_SB_OPERAND_TYPE_TEMP, 0, D3D10_SB_4_COMPONENT_X,
          D3D10_SB_4_COMPONENT_Y, D3D10_SB_4_COMPONENT_Z,
          D3D10_SB_4_COMPONENT_W);
   sp_i_end(p);
}

/* 声明指令的控制位域（编码与后面的 hs_dcl_shape 相同）：run_uav_tests 用它拼最小
 * 外壳与域的声明，让可读写资源的翻译走到读取指令。 */
static void
uav_dcl_shape(struct sample_prog *p, D3D10_SB_OPCODE_TYPE type, unsigned value)
{
   sp_i_begin(p, type);
   p->code[p->ins] |= value << 11;
   sp_i_end(p);
}

/* 没有操作数的声明（全局标志）。 */
static void
uav_dcl_insn0(struct sample_prog *p, D3D10_SB_OPCODE_TYPE type)
{
   sp_i_begin(p, type);
   sp_i_end(p);
}

/* ld_uav_typed 按 u# 的分量选择排读出的四元组（D3D11 功能规范 22.4.8：与 ld
 * 的 srcResource 同一规则）。输入：像素着色器，u0 是 float 的 2D 图，
 * ld_uav_typed r0.y, l(0,0,0,0), u0.xxxx，再 mov o0, r0。期望：LOAD 之后写
 * r0 的那条 MOV 写掩码只有 y，y 分量取 LOAD 结果的 x（不是 y，y 是 0）；整链
 * 经 tgsi_to_nir 与 panfrost v10 编译通过。 */
static void
run_uav_ld_typed_swizzle_test(void)
{
   struct sample_prog p;
   struct chain_result r;
   const struct tgsi_token *tokens;
   struct tgsi_parse_context ctx;
   bool after_load = false, seen = false;
   unsigned mov_mask = 0, mov_swz_y = ~0u;

   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_typed(&p, D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D, 0,
                 D3D10_SB_RETURN_TYPE_FLOAT, false);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_ld_typed_swz(&p, 0, D3D10_SB_OPERAND_4_COMPONENT_MASK_Y,
                    D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X,
                    D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X);
   uav_output_temp(&p);
   sp_finish(&p);

   tokens = test_translate(p.code, NULL, NULL);
   CHECK(tokens != NULL, "uav_ld_typed_swizzle: translation failed (%s)",
         dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
   if (tokens && tgsi_parse_init(&ctx, tokens) == TGSI_PARSE_OK) {
      while (!tgsi_parse_end_of_tokens(&ctx) && !seen) {
         const struct tgsi_full_instruction *in;

         tgsi_parse_token(&ctx);
         if (ctx.FullToken.Token.Type != TGSI_TOKEN_TYPE_INSTRUCTION)
            continue;
         in = &ctx.FullToken.FullInstruction;
         if (in->Instruction.Opcode == TGSI_OPCODE_LOAD) {
            after_load = true;
         } else if (after_load && in->Instruction.Opcode == TGSI_OPCODE_MOV) {
            mov_mask = in->Dst[0].Register.WriteMask;
            mov_swz_y = in->Src[0].Register.SwizzleY;
            seen = true;
         }
      }
      tgsi_parse_free(&ctx);
   }
   if (tokens)
      FREE((void *)tokens);
   CHECK(seen, "uav_ld_typed_swizzle: no MOV after the LOAD");
   CHECK(mov_mask == TGSI_WRITEMASK_Y,
         "uav_ld_typed_swizzle: MOV write mask 0x%x, want 0x%x (y)", mov_mask,
         TGSI_WRITEMASK_Y);
   CHECK(mov_swz_y == TGSI_SWIZZLE_X,
         "uav_ld_typed_swizzle: MOV y takes load component %u, want %u (x)",
         mov_swz_y, TGSI_SWIZZLE_X);

   run_chain("uav_ld_typed_swizzle", p.code, &r);
   CHECK(!r.xlate_failed && r.nir_done && !r.nir_failed && r.pan_done &&
         r.pan_ok,
         "uav_ld_typed_swizzle: chain failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "uav typed read swizzle: mov mask=0x%x y<-load.%c pan=%s\n",
           mov_mask, mov_swz_y < 4 ? "xyzw"[mov_swz_y] : '?',
           r.pan_ok ? "ok" : "FAIL");
}

/* dcl_input_ps_siv constant v<index>.<mask>, <name>。 */
static void
sp_dcl_input_ps_siv(struct sample_prog *p, unsigned index, unsigned mask,
                    D3D10_SB_NAME name)
{
   sp_i_begin(p, D3D10_SB_OPCODE_DCL_INPUT_PS_SIV);
   p->code[p->ins] |= ENCODE_D3D10_SB_INPUT_INTERPOLATION_MODE(
      D3D10_SB_INTERPOLATION_CONSTANT);
   sp_dst(p, D3D10_SB_OPERAND_TYPE_INPUT, index, mask);
   sp_put(p, ENCODE_D3D10_SB_NAME(name));
   sp_i_end(p);
}

/* 像素着色器的标量系统值输入放在 .x 以外的分量。输入：
 *   dcl_input_ps_siv constant v1.z, render_target_array_index
 *   dcl_input_ps_siv constant v2.w, viewport_array_index
 *   mov o0.x, v1.z   mov o0.y, v2.w
 * TGSI 的 LAYER 与 VIEWPORT_INDEX 输入只有 .x 有值。期望：两条 MOV 的源是
 * 对应输入，四个分量选择都是 x（原先是 z 与 w，读到的不是这个值）；整链经
 * tgsi_to_nir 与 panfrost v10 编译通过。 */
static void
run_ps_siv_scalar_tests(void)
{
   struct sample_prog p;
   struct chain_result r;
   const struct tgsi_token *tokens;
   struct tgsi_parse_context ctx;
   unsigned layer_in = ~0u, vp_in = ~0u;
   unsigned layer_swz = ~0u, vp_swz = ~0u;

   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   sp_dcl_input_ps_siv(&p, 1, D3D10_SB_OPERAND_4_COMPONENT_MASK_Z,
                       D3D10_SB_NAME_RENDER_TARGET_ARRAY_INDEX);
   sp_dcl_input_ps_siv(&p, 2, D3D10_SB_OPERAND_4_COMPONENT_MASK_W,
                       D3D10_SB_NAME_VIEWPORT_ARRAY_INDEX);
   sp_dcl_output(&p, 0);
   sp_i_begin(&p, D3D10_SB_OPCODE_MOV);
   sp_dst(&p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   sp_src(&p, D3D10_SB_OPERAND_TYPE_INPUT, 1, D3D10_SB_4_COMPONENT_Z,
          D3D10_SB_4_COMPONENT_Z, D3D10_SB_4_COMPONENT_Z,
          D3D10_SB_4_COMPONENT_Z);
   sp_i_end(&p);
   sp_i_begin(&p, D3D10_SB_OPCODE_MOV);
   sp_dst(&p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_Y);
   sp_src(&p, D3D10_SB_OPERAND_TYPE_INPUT, 2, D3D10_SB_4_COMPONENT_W,
          D3D10_SB_4_COMPONENT_W, D3D10_SB_4_COMPONENT_W,
          D3D10_SB_4_COMPONENT_W);
   sp_i_end(&p);
   sp_finish(&p);

   tokens = test_translate(p.code, NULL, NULL);
   CHECK(tokens != NULL, "ps_siv_scalar: translation failed (%s)",
         dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
   if (tokens && tgsi_parse_init(&ctx, tokens) == TGSI_PARSE_OK) {
      while (!tgsi_parse_end_of_tokens(&ctx)) {
         tgsi_parse_token(&ctx);
         if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_DECLARATION) {
            const struct tgsi_full_declaration *d =
               &ctx.FullToken.FullDeclaration;

            if (d->Declaration.File != TGSI_FILE_INPUT ||
                !d->Declaration.Semantic)
               continue;
            if (d->Semantic.Name == TGSI_SEMANTIC_LAYER)
               layer_in = d->Range.First;
            else if (d->Semantic.Name == TGSI_SEMANTIC_VIEWPORT_INDEX)
               vp_in = d->Range.First;
            continue;
         }
         if (ctx.FullToken.Token.Type != TGSI_TOKEN_TYPE_INSTRUCTION)
            continue;

         const struct tgsi_full_instruction *in =
            &ctx.FullToken.FullInstruction;
         const struct tgsi_src_register *s = &in->Src[0].Register;
         unsigned all;

         if (in->Instruction.Opcode != TGSI_OPCODE_MOV ||
             s->File != TGSI_FILE_INPUT)
            continue;
         /* 四个分量选择相同时记那一个，不同时记 ~0u - 1。 */
         all = s->SwizzleX == s->SwizzleY && s->SwizzleX == s->SwizzleZ &&
               s->SwizzleX == s->SwizzleW ? s->SwizzleX : ~0u - 1;
         if ((unsigned)s->Index == layer_in)
            layer_swz = all;
         else if ((unsigned)s->Index == vp_in)
            vp_swz = all;
      }
      tgsi_parse_free(&ctx);
   }
   if (tokens)
      FREE((void *)tokens);
   CHECK(layer_in != ~0u && vp_in != ~0u,
         "ps_siv_scalar: LAYER input %d, VIEWPORT_INDEX input %d",
         (int)layer_in, (int)vp_in);
   CHECK(layer_swz == TGSI_SWIZZLE_X,
         "ps_siv_scalar: v1.z (render target array index) reads swizzle %u, "
         "want %u (x)", layer_swz, TGSI_SWIZZLE_X);
   CHECK(vp_swz == TGSI_SWIZZLE_X,
         "ps_siv_scalar: v2.w (viewport array index) reads swizzle %u, "
         "want %u (x)", vp_swz, TGSI_SWIZZLE_X);

   run_chain("ps_siv_scalar", p.code, &r);
   CHECK(!r.xlate_failed && r.nir_done && !r.nir_failed && r.pan_done &&
         r.pan_ok,
         "ps_siv_scalar: chain failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "ps scalar system value inputs: layer.%c viewport.%c pan=%s\n",
           layer_swz < 4 ? "xyzw"[layer_swz] : '?',
           vp_swz < 4 ? "xyzw"[vp_swz] : '?', r.pan_ok ? "ok" : "FAIL");
}

/* 坏字节码与不支持的声明回错写原因，不停在断言上（断言会终止宿主进程）。
 *   1. 几何着色器 dcl_inputprimitive patch3（D3D11_SB_PRIMITIVE_3_CONTROL_POINT_
 *      PATCH = 10，SM5 允许，本翻译器不支持补丁输入）：回错，原因含
 *      "input primitive 10"。
 *   2. mov o0, cb0[r0.x + 70000]：相对下标的立即数部分超出 4096 个向量，回错，
 *      原因含 "70000"。
 *   3. resinfo_rcpFloat r0, l(0), t200：槽号越过 128 个资源，回错（原先另读
 *      resources[200]）。 */
static void
run_reject_bad_decl_tests(void)
{
   struct sample_prog p;
   struct chain_result r;

   uav_prog_begin(&p, D3D10_SB_GEOMETRY_SHADER);
   sp_i_begin(&p, D3D10_SB_OPCODE_DCL_GS_INPUT_PRIMITIVE);
   p.code[p.ins] |= ENCODE_D3D10_SB_GS_INPUT_PRIMITIVE(
      D3D11_SB_PRIMITIVE_3_CONTROL_POINT_PATCH);
   sp_i_end(&p);
   sp_i_begin(&p, D3D10_SB_OPCODE_DCL_GS_OUTPUT_PRIMITIVE_TOPOLOGY);
   p.code[p.ins] |= ENCODE_D3D10_SB_GS_OUTPUT_PRIMITIVE_TOPOLOGY(
      D3D10_SB_PRIMITIVE_TOPOLOGY_POINTLIST);
   sp_i_end(&p);
   sp_i_begin(&p, D3D10_SB_OPCODE_DCL_MAX_OUTPUT_VERTEX_COUNT);
   sp_put(&p, 1);
   sp_i_end(&p);
   sp_finish(&p);
   run_chain("gs_input_patch3", p.code, &r);
   CHECK(r.xlate_failed, "gs_input_patch3: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "input primitive 10"),
         "gs_input_patch3: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject gs_input_patch3: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   sp_i_begin(&p, D3D10_SB_OPCODE_DCL_CONSTANT_BUFFER);
   p.code[p.ins] |= ENCODE_D3D10_SB_D3D10_SB_CONSTANT_BUFFER_ACCESS_PATTERN(
      D3D10_SB_CONSTANT_BUFFER_DYNAMIC_INDEXED);
   sp_put(&p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(
                D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y,
                D3D10_SB_4_COMPONENT_Z, D3D10_SB_4_COMPONENT_W) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_2D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                1, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   sp_put(&p, 0);
   sp_put(&p, 4096);
   sp_i_end(&p);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   sp_i_begin(&p, D3D10_SB_OPCODE_MOV);
   sp_dst(&p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_put(&p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(
                D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y,
                D3D10_SB_4_COMPONENT_Z, D3D10_SB_4_COMPONENT_W) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_2D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                1, D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE));
   sp_put(&p, 0);
   sp_put(&p, 70000);
   sp_put(&p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(D3D10_SB_4_COMPONENT_X) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   sp_put(&p, 0);
   sp_i_end(&p);
   sp_finish(&p);
   run_chain("cb_relative_70000", p.code, &r);
   CHECK(r.xlate_failed, "cb_relative_70000: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "70000"),
         "cb_relative_70000: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject cb_relative_70000: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   sp_i_begin(&p, D3D10_SB_OPCODE_RESINFO);
   p.code[p.ins] |= ENCODE_D3D10_SB_RESINFO_INSTRUCTION_RETURN_TYPE(
      D3D10_SB_RESINFO_INSTRUCTION_RETURN_RCPFLOAT);
   sp_dst(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_imm1(&p, 0);
   sp_src(&p, D3D10_SB_OPERAND_TYPE_RESOURCE, 200, D3D10_SB_4_COMPONENT_X,
          D3D10_SB_4_COMPONENT_Y, D3D10_SB_4_COMPONENT_Z,
          D3D10_SB_4_COMPONENT_W);
   sp_i_end(&p);
   uav_output_temp(&p);
   sp_finish(&p);
   run_chain("resinfo_rcp_t200", p.code, &r);
   CHECK(r.xlate_failed, "resinfo_rcp_t200: translation did not fail");
   fprintf(stdout, "reject resinfo_rcp_t200: %s\n",
           r.fail_reason ? r.fail_reason : "?");
}

/* resinfo_rcpFloat 对 TextureCubeArray 取宽、高两个分量的倒数（立方体个数与
 * mip 数不取）。输入：像素着色器 dcl_resource_texturecubearray t0、
 * resinfo_rcpFloat r0.xyzw, l(0), t0.xyzw、mov o0, r0。期望：翻译成功，TGSI
 * 里 2 条 RCP；整链编过。原先维度表缺 CUBE_ARRAY，断言开着时终止进程，关掉时
 * 只取宽的倒数。 */
static void
run_resinfo_cube_array_test(void)
{
   struct sample_prog p;
   struct chain_result r;
   const struct tgsi_token *tokens;
   struct tgsi_parse_context ctx;
   unsigned rcps = 0;

   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   sp_dcl_resource(&p, D3D10_SB_RESOURCE_DIMENSION_TEXTURECUBEARRAY, 0);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   sp_i_begin(&p, D3D10_SB_OPCODE_RESINFO);
   p.code[p.ins] |= ENCODE_D3D10_SB_RESINFO_INSTRUCTION_RETURN_TYPE(
      D3D10_SB_RESINFO_INSTRUCTION_RETURN_RCPFLOAT);
   sp_dst(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_imm1(&p, 0);
   sp_src(&p, D3D10_SB_OPERAND_TYPE_RESOURCE, 0, D3D10_SB_4_COMPONENT_X,
          D3D10_SB_4_COMPONENT_Y, D3D10_SB_4_COMPONENT_Z,
          D3D10_SB_4_COMPONENT_W);
   sp_i_end(&p);
   uav_output_temp(&p);
   sp_finish(&p);

   tokens = test_translate(p.code, NULL, NULL);
   CHECK(tokens != NULL, "resinfo_rcp_cube_array: translation failed (%s)",
         dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
   if (tokens && tgsi_parse_init(&ctx, tokens) == TGSI_PARSE_OK) {
      while (!tgsi_parse_end_of_tokens(&ctx)) {
         tgsi_parse_token(&ctx);
         if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_INSTRUCTION &&
             ctx.FullToken.FullInstruction.Instruction.Opcode == TGSI_OPCODE_RCP)
            rcps++;
      }
      tgsi_parse_free(&ctx);
   }
   if (tokens)
      FREE((void *)tokens);
   CHECK(rcps == 2, "resinfo_rcp_cube_array: %u RCP, want 2", rcps);

   run_chain("resinfo_rcp_cube_array", p.code, &r);
   CHECK(!r.xlate_failed && r.nir_done && !r.nir_failed && r.pan_done &&
         r.pan_ok, "resinfo_rcp_cube_array: chain failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "resinfo rcpFloat cube array: rcp=%u pan=%s\n", rcps,
           r.pan_ok ? "ok" : "FAIL");
}

static void
run_uav_tests(void)
{
   const struct sm5_corpus_shader *s;
   struct sample_probe probe;
   struct sample_prog p;
   struct chain_result r;

   run_uav_ld_typed_swizzle_test();
   run_reject_bad_decl_tests();
   run_resinfo_cube_array_test();
   run_ps_siv_scalar_tests();

   /* 有类型 UAV：语料 ps_uav_read 读 u1 的一张 2D 图，一条 ld_uav_typed。 */
   s = find_shader("ps_uav_read");
   CHECK(s != NULL, "ps_uav_read: corpus entry not found");
   if (s) {
      probe_nir("ps_uav_read", s->code, &probe);
      CHECK(probe.image_loads == 1,
            "ps_uav_read: image_load=%u, want 1", probe.image_loads);
      CHECK(probe.image_slot[0] == 1,
            "ps_uav_read: image slot %u, want 1", probe.image_slot[0]);
      CHECK(probe.image_dim[0] == GLSL_SAMPLER_DIM_2D,
            "ps_uav_read: image dim %u, want 2D", probe.image_dim[0]);
      CHECK(probe.image_format[0] == PIPE_FORMAT_NONE,
            "ps_uav_read: image format %u, want NONE (%u)",
            probe.image_format[0], PIPE_FORMAT_NONE);
      run_chain("ps_uav_read", s->code, &r);
      CHECK(!r.xlate_failed, "ps_uav_read: translation failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.nir_done && !r.nir_failed, "ps_uav_read: tgsi_to_nir failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
            "ps_uav_read: panfrost compile failed (bytes=%u)", r.pan.bytes);
      fprintf(stdout, "uav typed read: image_load=%u slot=%u dim=%u format=%u "
                      "pan=%s bytes=%u\n",
              probe.image_loads, probe.image_slot[0], probe.image_dim[0],
              probe.image_format[0], r.pan_ok ? "ok" : "FAIL", r.pan.bytes);
   }

   /* 原始与结构化 UAV：语料 ps_uav_raw_read 一次 ld_raw（u1，字节 4）、一次
    * ld_structured（u2，步长 16、元素 1）与两条 bufinfo。每个分量各取一次
    * 32 位字，所以图像取数是 1 + 4 = 5 条，字下标是 1 与 4..7。 */
   s = find_shader("ps_uav_raw_read");
   CHECK(s != NULL, "ps_uav_raw_read: corpus entry not found");
   if (s) {
      probe_nir("ps_uav_raw_read", s->code, &probe);
      CHECK(probe.image_loads == 5, "ps_uav_raw_read: image_load=%u, want 5",
            probe.image_loads);
      CHECK(probe.image_sizes == 2, "ps_uav_raw_read: image_size=%u, want 2",
            probe.image_sizes);
      CHECK(probe.image_size_slot[0] == 2 && probe.image_size_slot[1] == 1,
            "ps_uav_raw_read: image_size slots %u/%u, want 2 and 1",
            probe.image_size_slot[0], probe.image_size_slot[1]);
      for (unsigned i = 0; i < probe.image_loads && i < 8; i++) {
         CHECK(probe.image_slot[i] == 1 || probe.image_slot[i] == 2,
               "ps_uav_raw_read: load %u slot %u, want 1 or 2", i,
               probe.image_slot[i]);
         CHECK(probe.image_format[i] == PIPE_FORMAT_R32_UINT,
               "ps_uav_raw_read: load %u format %u, want R32_UINT", i,
               probe.image_format[i]);
         CHECK(probe.image_dim[i] == GLSL_SAMPLER_DIM_BUF,
               "ps_uav_raw_read: load %u dim %u, want buffer", i,
               probe.image_dim[i]);
      }
      /* 地址算法：ld_raw 的字节 4 → 字 1；ld_structured 的元素 1、步长 16 →
       * 字 4..7。fxc 的时间顺序是 bufinfo u2、ld_raw、bufinfo u1、
       * ld_structured，所以取数顺序是 1,4,5,6,7。 */
      CHECK(probe.image_loads == 5 &&
            probe.image_coord[0] == 1 &&
            probe.image_coord[1] == 4 &&
            probe.image_coord[2] == 5 &&
            probe.image_coord[3] == 6 &&
            probe.image_coord[4] == 7,
            "ps_uav_raw_read: word indices %u,%u,%u,%u,%u, want 1,4,5,6,7",
            probe.image_coord[0], probe.image_coord[1], probe.image_coord[2],
            probe.image_coord[3], probe.image_coord[4]);
      run_chain("ps_uav_raw_read", s->code, &r);
      CHECK(!r.xlate_failed, "ps_uav_raw_read: translation failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.nir_done && !r.nir_failed,
            "ps_uav_raw_read: tgsi_to_nir failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
            "ps_uav_raw_read: panfrost compile failed (bytes=%u)", r.pan.bytes);
      fprintf(stdout, "uav raw read: image_load=%u image_size=%u slots=%u/%u "
                      "words=%u,%u,%u,%u,%u pan=%s bytes=%u\n",
              probe.image_loads, probe.image_sizes, probe.image_size_slot[0],
              probe.image_size_slot[1], probe.image_coord[0],
              probe.image_coord[1], probe.image_coord[2], probe.image_coord[3],
              probe.image_coord[4], r.pan_ok ? "ok" : "FAIL", r.pan.bytes);
   }

   /* 顶点阶段读原始与结构化 SRV：没有图像槽，只能走缓冲采样视图的 txf。
    * 结构化 float4 取四次、原始 uint 取一次，共 5 条，返回类型都是 uint。 */
   s = find_shader("vs_buffers");
   CHECK(s != NULL, "vs_buffers: corpus entry not found");
   if (s) {
      probe_nir("vs_buffers", s->code, &probe);
      CHECK(probe.image_loads == 0,
            "vs_buffers: image_load=%u, want 0 (vertex stage has no images)",
            probe.image_loads);
      CHECK(probe.txf_buffer == 5 && probe.txf_uint == 5,
            "vs_buffers: buffer txf=%u uint=%u, want 5/5", probe.txf_buffer,
            probe.txf_uint);
      run_chain("vs_buffers", s->code, &r);
      CHECK(!r.xlate_failed, "vs_buffers: translation failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.nir_done && !r.nir_failed, "vs_buffers: tgsi_to_nir failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
            "vs_buffers: panfrost compile failed (bytes=%u)", r.pan.bytes);
      fprintf(stdout, "vs buffers: buffer txf=%u uint=%u image_load=%u "
                      "pan=%s bytes=%u\n",
              probe.txf_buffer, probe.txf_uint, probe.image_loads,
              r.pan_ok ? "ok" : "FAIL", r.pan.bytes);
   }

   /* 缓冲 SRV 的 bufinfo：语料 vs_bufinfo 对原始 t0 与结构化 t1（步长 8）
    * 各取一次尺寸。NIR 是两条缓冲 txs（槽 0、1），TGSI 是 SVIEWINFO 后接
    * UMUL 4 与 UDIV 2，核换算没有被跳过。 */
   s = find_shader("vs_bufinfo");
   CHECK(s != NULL, "vs_bufinfo: corpus entry not found");
   if (s) {
      probe_nir("vs_bufinfo", s->code, &probe);
      CHECK(probe.txs_buffer == 2 && probe.txs_buffer_slot[0] == 0 &&
            probe.txs_buffer_slot[1] == 1,
            "vs_bufinfo: txs=%u slots=%u/%u, want 2 at 0/1",
            probe.txs_buffer, probe.txs_buffer_slot[0],
            probe.txs_buffer_slot[1]);
      CHECK(probe.sviewinfo == 2, "vs_bufinfo: SVIEWINFO=%u, want 2",
            probe.sviewinfo);
      for (unsigned i = 0; i < probe.sviewinfo && i < 4; i++) {
         unsigned is_raw = probe.sviewinfo_slot[i] == 0;
         unsigned want_op = is_raw ? TGSI_OPCODE_UMUL : TGSI_OPCODE_UDIV;
         unsigned want_imm = is_raw ? 4 : 2;

         CHECK(probe.sviewinfo_next_op[i] == want_op &&
               probe.sviewinfo_next_imm[i] == want_imm,
               "vs_bufinfo: slot %u next op %u imm %u, want %u/%u",
               probe.sviewinfo_slot[i], probe.sviewinfo_next_op[i],
               probe.sviewinfo_next_imm[i], want_op, want_imm);
      }
      run_chain("vs_bufinfo", s->code, &r);
      CHECK(!r.xlate_failed, "vs_bufinfo: translation failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.nir_done && !r.nir_failed, "vs_bufinfo: tgsi_to_nir failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
            "vs_bufinfo: panfrost compile failed (bytes=%u)", r.pan.bytes);
      fprintf(stdout, "vs bufinfo: txs=%u slots=%u/%u sviewinfo=%u next=%u/%u "
                      "imm=%u/%u pan=%s bytes=%u\n",
              probe.txs_buffer, probe.txs_buffer_slot[0],
              probe.txs_buffer_slot[1], probe.sviewinfo,
              probe.sviewinfo_next_op[0], probe.sviewinfo_next_op[1],
              probe.sviewinfo_next_imm[0], probe.sviewinfo_next_imm[1],
              r.pan_ok ? "ok" : "FAIL", r.pan.bytes);
   }

   /* 像素阶段的原始 SRV：t# 是缓冲采样视图，ld_raw 走 txf；字节 8 → 字 2。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_resource_raw(&p, 0);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_ld_raw(&p, D3D10_SB_OPERAND_TYPE_RESOURCE, 0, 8,
              D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X,
              D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X);
   uav_output_temp(&p);
   sp_finish(&p);
   probe_nir("ps_raw_srv_read", p.code, &probe);
   CHECK(probe.image_loads == 0, "ps_raw_srv_read: image_load=%u, want 0",
         probe.image_loads);
   CHECK(probe.txf_buffer == 1 && probe.txf_uint == 1 &&
         probe.txf_coord_count == 1 && probe.txf_coord[0] == 2,
         "ps_raw_srv_read: buffer txf=%u uint=%u word=%u, want 1/1/2",
         probe.txf_buffer, probe.txf_uint,
         probe.txf_coord_count ? probe.txf_coord[0] : ~0u);
   run_chain("ps_raw_srv_read", p.code, &r);
   CHECK(!r.xlate_failed, "ps_raw_srv_read: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
         "ps_raw_srv_read: panfrost compile failed (bytes=%u)", r.pan.bytes);
   fprintf(stdout, "ps raw SRV read: buffer txf=%u uint=%u word=%u pan=%s "
                   "bytes=%u\n",
           probe.txf_buffer, probe.txf_uint, probe.txf_coord[0],
           r.pan_ok ? "ok" : "FAIL", r.pan.bytes);

   /* 步长 8、元素 1：字下标 = (1*8 + 0)/4 + 分量 = 2..5。步长来自声明，
    * 不是照 16 写死的。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_structured(&p, 0, 8, false, false);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_ld_structured(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 0, 1, 0);
   uav_output_temp(&p);
   sp_finish(&p);
   probe_nir("uav_structured_stride8", p.code, &probe);
   CHECK(probe.image_loads == 4 && probe.image_coord[0] == 2 &&
         probe.image_coord[1] == 3 && probe.image_coord[2] == 4 &&
         probe.image_coord[3] == 5,
         "uav_structured_stride8: loads=%u words=%u,%u,%u,%u, want 2,3,4,5",
         probe.image_loads, probe.image_coord[0], probe.image_coord[1],
         probe.image_coord[2], probe.image_coord[3]);
   run_chain("uav_structured_stride8", p.code, &r);
   CHECK(!r.xlate_failed, "uav_structured_stride8: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
         "uav_structured_stride8: panfrost compile failed (bytes=%u)",
         r.pan.bytes);
   fprintf(stdout, "uav structured stride 8: words=%u,%u,%u,%u pan=%s "
                   "bytes=%u\n",
           probe.image_coord[0], probe.image_coord[1], probe.image_coord[2],
           probe.image_coord[3], r.pan_ok ? "ok" : "FAIL", r.pan.bytes);

   /* 原始 UAV 的 swizzle：ld_raw r0.xyzw, l(0), u0.yzwx 读字 1,2,3,0。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_raw(&p, 0, false);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_ld_raw(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 0, 0,
              D3D10_SB_4_COMPONENT_Y, D3D10_SB_4_COMPONENT_Z,
              D3D10_SB_4_COMPONENT_W, D3D10_SB_4_COMPONENT_X);
   uav_output_temp(&p);
   sp_finish(&p);
   probe_nir("uav_raw_swizzle", p.code, &probe);
   CHECK(probe.image_loads == 4 && probe.image_coord[0] == 1 &&
         probe.image_coord[1] == 2 && probe.image_coord[2] == 3 &&
         probe.image_coord[3] == 0,
         "uav_raw_swizzle: loads=%u words=%u,%u,%u,%u, want 1,2,3,0",
         probe.image_loads, probe.image_coord[0], probe.image_coord[1],
         probe.image_coord[2], probe.image_coord[3]);
   run_chain("uav_raw_swizzle", p.code, &r);
   CHECK(!r.xlate_failed, "uav_raw_swizzle: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
         "uav_raw_swizzle: panfrost compile failed (bytes=%u)", r.pan.bytes);
   fprintf(stdout, "uav raw swizzle yzwx: words=%u,%u,%u,%u pan=%s bytes=%u\n",
           probe.image_coord[0], probe.image_coord[1], probe.image_coord[2],
           probe.image_coord[3], r.pan_ok ? "ok" : "FAIL", r.pan.bytes);

   /* 三种写入的语料。ps_uav_write 写有类型 2D UAV：一条 store_uav_typed 是
    * 一条整元素的图像写入，坐标是 (0,1)。 */
   s = find_shader("ps_uav_write");
   CHECK(s != NULL, "ps_uav_write: corpus entry not found");
   if (s) {
      probe_nir("ps_uav_write", s->code, &probe);
      CHECK(probe.image_stores == 1,
            "ps_uav_write: image_store=%u, want 1", probe.image_stores);
      CHECK(probe.image_store_slot[0] == 1,
            "ps_uav_write: image_store slot %u, want 1",
            probe.image_store_slot[0]);
      /* 有类型写入不带格式，按视图的格式转换（ShaderTGSI_uav.h）。 */
      CHECK(probe.image_store_format[0] == PIPE_FORMAT_NONE,
            "ps_uav_write: format %u, want NONE",
            probe.image_store_format[0]);
      CHECK(probe.image_store_dim[0] == GLSL_SAMPLER_DIM_2D,
            "ps_uav_write: dim %u, want 2D", probe.image_store_dim[0]);
      CHECK(probe.image_store_comps[0] == 4,
            "ps_uav_write: stored components %u, want 4",
            probe.image_store_comps[0]);
      CHECK(probe.image_store_coord[0][0] == 0 &&
            probe.image_store_coord[0][1] == 1,
            "ps_uav_write: coord %u,%u, want 0,1",
            probe.image_store_coord[0][0], probe.image_store_coord[0][1]);
      run_chain("ps_uav_write", s->code, &r);
      CHECK(!r.xlate_failed, "ps_uav_write: translation failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
            "ps_uav_write: panfrost compile failed (bytes=%u)", r.pan.bytes);
      fprintf(stdout, "uav typed write: image_store=%u slot=%u dim=%u "
                      "format=%u coord=%u,%u pan=%s bytes=%u\n",
              probe.image_stores, probe.image_store_slot[0],
              probe.image_store_dim[0], probe.image_store_format[0],
              probe.image_store_coord[0][0], probe.image_store_coord[0][1],
              r.pan_ok ? "ok" : "FAIL", r.pan.bytes);
   }

   /* cs_rwtexture 写两张有类型 UAV：u1 是 2D float4，u2 是 3D uint；各一条
    * 图像写入，维度取自声明，格式都是 NONE（按视图的格式转换）。 */
   s = find_shader("cs_rwtexture");
   CHECK(s != NULL, "cs_rwtexture: corpus entry not found");
   if (s) {
      probe_nir("cs_rwtexture", s->code, &probe);
      CHECK(probe.image_stores == 2,
            "cs_rwtexture: image_store=%u, want 2", probe.image_stores);
      CHECK(probe.image_store_slot[0] == 1 && probe.image_store_slot[1] == 2,
            "cs_rwtexture: slots %u/%u, want 1/2",
            probe.image_store_slot[0], probe.image_store_slot[1]);
      CHECK(probe.image_store_format[0] == PIPE_FORMAT_NONE &&
            probe.image_store_format[1] == PIPE_FORMAT_NONE,
            "cs_rwtexture: formats %u/%u, want NONE/NONE",
            probe.image_store_format[0], probe.image_store_format[1]);
      CHECK(probe.image_store_dim[0] == GLSL_SAMPLER_DIM_2D &&
            probe.image_store_dim[1] == GLSL_SAMPLER_DIM_3D,
            "cs_rwtexture: dims %u/%u, want 2D/3D",
            probe.image_store_dim[0], probe.image_store_dim[1]);
      CHECK(probe.image_store_comps[0] == 4 && probe.image_store_comps[1] == 4,
            "cs_rwtexture: components %u/%u, want 4/4",
            probe.image_store_comps[0], probe.image_store_comps[1]);
      run_chain("cs_rwtexture", s->code, &r);
      CHECK(!r.xlate_failed, "cs_rwtexture: translation failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
            "cs_rwtexture: panfrost compile failed (bytes=%u)", r.pan.bytes);
      fprintf(stdout, "uav typed write 2d/3d: image_store=%u slots=%u/%u "
                      "formats=%u/%u dims=%u/%u pan=%s bytes=%u\n",
              probe.image_stores, probe.image_store_slot[0],
              probe.image_store_slot[1], probe.image_store_format[0],
              probe.image_store_format[1], probe.image_store_dim[0],
              probe.image_store_dim[1], r.pan_ok ? "ok" : "FAIL", r.pan.bytes);
   }

   /* cs_raw_buffer 写原始 UAV：store_raw u0.x 是一条 32 位字的图像写入，写掩码
    * .x 拆成 1 条。 */
   s = find_shader("cs_raw_buffer");
   CHECK(s != NULL, "cs_raw_buffer: corpus entry not found");
   if (s) {
      probe_nir("cs_raw_buffer", s->code, &probe);
      CHECK(probe.image_stores == 1,
            "cs_raw_buffer: image_store=%u, want 1", probe.image_stores);
      CHECK(probe.image_store_slot[0] == 0 &&
            probe.image_store_format[0] == PIPE_FORMAT_R32_UINT &&
            probe.image_store_dim[0] == GLSL_SAMPLER_DIM_BUF,
            "cs_raw_buffer: slot/format/dim %u/%u/%u, want 0/R32_UINT/BUF",
            probe.image_store_slot[0], probe.image_store_format[0],
            probe.image_store_dim[0]);
      CHECK(probe.image_store_comps[0] == 1,
            "cs_raw_buffer: stored components %u, want 1",
            probe.image_store_comps[0]);
      run_chain("cs_raw_buffer", s->code, &r);
      CHECK(!r.xlate_failed, "cs_raw_buffer: translation failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
            "cs_raw_buffer: panfrost compile failed (bytes=%u)", r.pan.bytes);
      fprintf(stdout, "uav raw write: image_store=%u slot=%u comps=%u pan=%s "
                      "bytes=%u\n",
              probe.image_stores, probe.image_store_slot[0],
              probe.image_store_comps[0], r.pan_ok ? "ok" : "FAIL",
              r.pan.bytes);
   }

   /* 写掩码 .xy 的原始写入：字节 8 起写两个字，字下标 2、3，值取源分量的
    * 前两个（l(1,2,3,4) → 1、2）。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_raw(&p, 0, false);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_store_raw(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 0,
                 D3D10_SB_OPERAND_4_COMPONENT_MASK_X |
                 D3D10_SB_OPERAND_4_COMPONENT_MASK_Y, 8);
   uav_output_temp(&p);
   sp_finish(&p);
   probe_nir("uav_raw_store_xy", p.code, &probe);
   CHECK(probe.image_stores == 2 && probe.image_store_comps[0] == 1 &&
         probe.image_store_comps[1] == 1,
         "uav_raw_store_xy: stores=%u comps=%u/%u, want 2 and 1/1",
         probe.image_stores, probe.image_store_comps[0],
         probe.image_store_comps[1]);
   CHECK(probe.image_store_coord[0][0] == 2 &&
         probe.image_store_coord[1][0] == 3,
         "uav_raw_store_xy: words %u/%u, want 2/3",
         probe.image_store_coord[0][0], probe.image_store_coord[1][0]);
   CHECK(probe.image_store_value[0] == 1 && probe.image_store_value[1] == 2,
         "uav_raw_store_xy: values %u/%u, want 1/2",
         probe.image_store_value[0], probe.image_store_value[1]);
   run_chain("uav_raw_store_xy", p.code, &r);
   CHECK(!r.xlate_failed, "uav_raw_store_xy: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
         "uav_raw_store_xy: panfrost compile failed (bytes=%u)", r.pan.bytes);
   fprintf(stdout, "uav raw store .xy: stores=%u words=%u/%u values=%u/%u "
                   "pan=%s bytes=%u\n",
           probe.image_stores, probe.image_store_coord[0][0],
           probe.image_store_coord[1][0], probe.image_store_value[0],
           probe.image_store_value[1], r.pan_ok ? "ok" : "FAIL", r.pan.bytes);

   /* 结构化写入的地址换算：步长 16、元素 1 → 字 4..7；四个分量逐字写。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_structured(&p, 0, 16, false, false);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_store_structured(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 0,
                        D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL, 1, 0);
   uav_output_temp(&p);
   sp_finish(&p);
   probe_nir("uav_struct_store_xyzw", p.code, &probe);
   CHECK(probe.image_stores == 4 &&
         probe.image_store_coord[0][0] == 4 &&
         probe.image_store_coord[1][0] == 5 &&
         probe.image_store_coord[2][0] == 6 &&
         probe.image_store_coord[3][0] == 7,
         "uav_struct_store_xyzw: stores=%u words=%u,%u,%u,%u, want 4,5,6,7",
         probe.image_stores, probe.image_store_coord[0][0],
         probe.image_store_coord[1][0], probe.image_store_coord[2][0],
         probe.image_store_coord[3][0]);
   CHECK(probe.image_store_value[0] == 1 && probe.image_store_value[1] == 2 &&
         probe.image_store_value[2] == 3 && probe.image_store_value[3] == 4,
         "uav_struct_store_xyzw: values %u,%u,%u,%u, want 1,2,3,4",
         probe.image_store_value[0], probe.image_store_value[1],
         probe.image_store_value[2], probe.image_store_value[3]);
   run_chain("uav_struct_store_xyzw", p.code, &r);
   CHECK(!r.xlate_failed, "uav_struct_store_xyzw: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
         "uav_struct_store_xyzw: panfrost compile failed (bytes=%u)",
         r.pan.bytes);
   fprintf(stdout, "uav struct store xyzw: stores=%u words=%u,%u,%u,%u pan=%s "
                   "bytes=%u\n",
           probe.image_stores, probe.image_store_coord[0][0],
           probe.image_store_coord[1][0], probe.image_store_coord[2][0],
           probe.image_store_coord[3][0], r.pan_ok ? "ok" : "FAIL",
           r.pan.bytes);

   /* 步长 8、元素 1、字节偏移 4、写掩码 .x：字下标 (8 + 4) / 4 = 3。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_structured(&p, 0, 8, false, false);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_store_structured(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 0,
                        D3D10_SB_OPERAND_4_COMPONENT_MASK_X, 1, 4);
   uav_output_temp(&p);
   sp_finish(&p);
   probe_nir("uav_struct_store_x", p.code, &probe);
   CHECK(probe.image_stores == 1 &&
         probe.image_store_coord[0][0] == 3 &&
         probe.image_store_value[0] == 1,
         "uav_struct_store_x: stores=%u word=%u value=%u, want 1/3/1",
         probe.image_stores, probe.image_store_coord[0][0],
         probe.image_store_value[0]);
   run_chain("uav_struct_store_x", p.code, &r);
   CHECK(!r.xlate_failed, "uav_struct_store_x: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
         "uav_struct_store_x: panfrost compile failed (bytes=%u)", r.pan.bytes);
   fprintf(stdout, "uav struct store .x: stores=%u word=%u value=%u pan=%s "
                   "bytes=%u\n",
           probe.image_stores, probe.image_store_coord[0][0],
           probe.image_store_value[0], r.pan_ok ? "ok" : "FAIL", r.pan.bytes);

   /* glc 与计数标志：声明带两个标志也能翻，读取正常。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_structured(&p, 0, 4, true, true);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_ld_structured(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 0, 0, 0);
   uav_output_temp(&p);
   sp_finish(&p);
   run_chain("uav_flags", p.code, &r);
   CHECK(!r.xlate_failed, "uav_flags: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
         "uav_flags: panfrost compile failed (bytes=%u)", r.pan.bytes);
   fprintf(stdout, "uav glc+counter declaration: pan=%s bytes=%u\n",
           r.pan_ok ? "ok" : "FAIL", r.pan.bytes);

   /* 带 glc 与计数标志的结构化 UAV 上写入：两个标志只记在声明里，写入正常
    * 翻；计数器语义由原子与计数器用例核。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_structured(&p, 0, 4, true, true);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_store_structured(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 0,
                        D3D10_SB_OPERAND_4_COMPONENT_MASK_X, 0, 0);
   uav_output_temp(&p);
   sp_finish(&p);
   run_chain("uav_flags_store", p.code, &r);
   CHECK(!r.xlate_failed, "uav_flags_store: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
         "uav_flags_store: panfrost compile failed (bytes=%u)", r.pan.bytes);
   fprintf(stdout, "uav glc+counter store: pan=%s bytes=%u\n",
           r.pan_ok ? "ok" : "FAIL", r.pan.bytes);

   /* 顶点阶段读有类型 UAV：11_1 起放开，翻成一条图像取数。顶点与几何阶段的
    * 图像槽由 panfrost 的着色器能力另行报告，翻译不再按阶段拒绝。取数结果
    * 写进 o0，避免 NIR 把没有用到的取数当死代码删掉。 */
   uav_prog_begin(&p, D3D10_SB_VERTEX_SHADER);
   uav_dcl_typed(&p, D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D, 0,
                 D3D10_SB_RETURN_TYPE_FLOAT, false);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_ld_typed(&p, 0);
   uav_output_temp(&p);
   sp_finish(&p);
   probe_nir("vs_uav_read", p.code, &probe);
   CHECK(probe.image_loads == 1 && probe.image_slot[0] == 0,
         "vs_uav_read: image_load=%u slot=%u, want 1 at 0",
         probe.image_loads, probe.image_loads ? probe.image_slot[0] : ~0u);
   CHECK(probe.image_format[0] == PIPE_FORMAT_NONE,
         "vs_uav_read: load format %u, want NONE", probe.image_format[0]);
   CHECK(probe.image_dim[0] == GLSL_SAMPLER_DIM_2D,
         "vs_uav_read: load dim %u, want 2D", probe.image_dim[0]);
   fprintf(stdout, "vertex UAV read: image_load=%u slot=%u format=%u dim=%u\n",
           probe.image_loads, probe.image_slot[0], probe.image_format[0],
           probe.image_dim[0]);

   /* 几何阶段读有类型 UAV：与顶点阶段同一套放行，翻成一条图像取数。点输入、
    * 点拓扑、最多 1 个顶点是最小可翻的声明；GS 在 EMIT 处才写输出，没有
    * EMIT 时取数会被当成死代码删掉。 */
   uav_prog_begin(&p, D3D10_SB_GEOMETRY_SHADER);
   sp_i_begin(&p, D3D10_SB_OPCODE_DCL_GS_INPUT_PRIMITIVE);
   p.code[p.ins] |= ENCODE_D3D10_SB_GS_INPUT_PRIMITIVE(D3D10_SB_PRIMITIVE_POINT);
   sp_i_end(&p);
   sp_i_begin(&p, D3D10_SB_OPCODE_DCL_GS_OUTPUT_PRIMITIVE_TOPOLOGY);
   p.code[p.ins] |= ENCODE_D3D10_SB_GS_OUTPUT_PRIMITIVE_TOPOLOGY(
      D3D10_SB_PRIMITIVE_TOPOLOGY_POINTLIST);
   sp_i_end(&p);
   sp_i_begin(&p, D3D10_SB_OPCODE_DCL_MAX_OUTPUT_VERTEX_COUNT);
   sp_put(&p, 1);
   sp_i_end(&p);
   uav_dcl_typed(&p, D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D, 0,
                 D3D10_SB_RETURN_TYPE_FLOAT, false);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_ld_typed(&p, 0);
   uav_output_temp(&p);
   sp_i_begin(&p, DX11_SM5_OPCODE_EMIT_STREAM);
   sp_put(&p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D11_SB_OPERAND_TYPE_STREAM) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_0_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   sp_put(&p, 0);
   sp_i_end(&p);
   sp_finish(&p);
   probe_nir("gs_uav_read", p.code, &probe);
   CHECK(probe.image_loads == 1 && probe.image_slot[0] == 0,
         "gs_uav_read: image_load=%u slot=%u, want 1 at 0",
         probe.image_loads, probe.image_loads ? probe.image_slot[0] : ~0u);
   CHECK(probe.image_format[0] == PIPE_FORMAT_NONE,
         "gs_uav_read: load format %u, want NONE", probe.image_format[0]);
   CHECK(probe.image_dim[0] == GLSL_SAMPLER_DIM_2D,
         "gs_uav_read: load dim %u, want 2D", probe.image_dim[0]);
   fprintf(stdout, "geometry UAV read: image_load=%u slot=%u format=%u dim=%u\n",
           probe.image_loads, probe.image_slot[0], probe.image_format[0],
           probe.image_dim[0]);

   /* 外壳与域阶段的图像槽与着色器缓冲槽：与顶点、几何阶段同一套放行（D3D11.1
    * 要求各阶段都有可读写资源），读翻成一条图像取数。绑定侧在 11_1 设备上由输出
    * 合并侧把同一批 u# 绑给这两个阶段。 */
   uav_prog_begin(&p, D3D11_SB_HULL_SHADER);
   uav_dcl_shape(&p, DX11_SM5_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT, 2);
   uav_dcl_shape(&p, DX11_SM5_OPCODE_DCL_OUTPUT_CONTROL_POINT_COUNT, 2);
   uav_dcl_shape(&p, DX11_SM5_OPCODE_DCL_TESS_DOMAIN,
                 D3D11_SB_TESSELLATOR_DOMAIN_TRI);
   uav_dcl_shape(&p, DX11_SM5_OPCODE_DCL_TESS_PARTITIONING,
                 D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER);
   uav_dcl_shape(&p, DX11_SM5_OPCODE_DCL_TESS_OUTPUT_PRIMITIVE,
                 D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
   uav_dcl_typed(&p, D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D, 0,
                 D3D10_SB_RETURN_TYPE_FLOAT, false);
   /* 读与输出写放在控制点阶段里：没有控制点阶段的外壳由翻译补隐式直通，
    * 直通在程序末尾按输出签名重写 o0，阶段外的写与它读的图像取数都成为死代码。 */
   sp_i_begin(&p, DX11_SM5_OPCODE_HS_CONTROL_POINT_PHASE);
   sp_i_end(&p);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_ld_typed(&p, 0);
   uav_output_temp(&p);
   sp_finish(&p);
   probe_nir("hs_uav_read", p.code, &probe);
   CHECK(probe.image_loads == 1 && probe.image_slot[0] == 0,
         "hs_uav_read: image_load=%u slot=%u, want 1 at 0",
         probe.image_loads, probe.image_loads ? probe.image_slot[0] : ~0u);
   CHECK(probe.image_format[0] == PIPE_FORMAT_NONE,
         "hs_uav_read: load format %u, want NONE", probe.image_format[0]);
   fprintf(stdout, "hull UAV read: image_load=%u slot=%u format=%u\n",
           probe.image_loads, probe.image_slot[0], probe.image_format[0]);

   uav_prog_begin(&p, D3D11_SB_DOMAIN_SHADER);
   uav_dcl_insn0(&p, D3D10_SB_OPCODE_DCL_GLOBAL_FLAGS);
   uav_dcl_shape(&p, DX11_SM5_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT, 3);
   uav_dcl_shape(&p, DX11_SM5_OPCODE_DCL_TESS_DOMAIN,
                 D3D11_SB_TESSELLATOR_DOMAIN_TRI);
   uav_dcl_shape(&p, DX11_SM5_OPCODE_DCL_TESS_PARTITIONING,
                 D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER);
   uav_dcl_shape(&p, DX11_SM5_OPCODE_DCL_TESS_OUTPUT_PRIMITIVE,
                 D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
   uav_dcl_typed(&p, D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D, 0,
                 D3D10_SB_RETURN_TYPE_FLOAT, false);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_ld_typed(&p, 0);
   uav_output_temp(&p);
   sp_finish(&p);
   probe_nir("ds_uav_read", p.code, &probe);
   CHECK(probe.image_loads == 1 && probe.image_slot[0] == 0,
         "ds_uav_read: image_load=%u slot=%u, want 1 at 0",
         probe.image_loads, probe.image_loads ? probe.image_slot[0] : ~0u);
   CHECK(probe.image_format[0] == PIPE_FORMAT_NONE,
         "ds_uav_read: load format %u, want NONE", probe.image_format[0]);
   fprintf(stdout, "domain UAV read: image_load=%u slot=%u format=%u\n",
           probe.image_loads, probe.image_slot[0], probe.image_format[0]);

   /* 读没声明的 u1。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_raw(&p, 0, false);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_ld_raw(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 1, 0,
              D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X,
              D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X);
   uav_output_temp(&p);
   sp_finish(&p);
   run_chain("uav_undeclared_slot", p.code, &r);
   CHECK(r.xlate_failed, "uav_undeclared_slot: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "u1 is not declared"),
         "uav_undeclared_slot: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject uav_undeclared_slot: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* u64 超出图像槽上限（PIPE_MAX_SHADER_IMAGES = 64）。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_raw(&p, 64, false);
   sp_finish(&p);
   run_chain("uav_slot_too_large", p.code, &r);
   CHECK(r.xlate_failed, "uav_slot_too_large: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "u64"),
         "uav_slot_too_large: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   CHECK(r.fail_reason && strstr(r.fail_reason, "64 image slots"),
         "uav_slot_too_large: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject uav_slot_too_large: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* 结构化 SRV 的步长 6：不是 4 的倍数，字节地址换不成字下标。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_resource_structured(&p, 0, 6);
   sp_finish(&p);
   run_chain("uav_struct_stride_bad", p.code, &r);
   CHECK(r.xlate_failed, "uav_struct_stride_bad: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "stride 6"),
         "uav_struct_stride_bad: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject uav_struct_stride_bad: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* ld_raw 读一个有类型缓冲 SRV（dcl_resource_buffer）：D3D 只允许 ld 取，
    * 这里回错而不是按字节读。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   sp_dcl_resource(&p, D3D10_SB_RESOURCE_DIMENSION_BUFFER, 0);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_ld_raw(&p, D3D10_SB_OPERAND_TYPE_RESOURCE, 0, 0,
              D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X,
              D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X);
   uav_output_temp(&p);
   sp_finish(&p);
   run_chain("uav_ld_raw_on_typed_srv", p.code, &r);
   CHECK(r.xlate_failed, "uav_ld_raw_on_typed_srv: translation did not fail");
   CHECK(r.fail_reason &&
         strstr(r.fail_reason, "not declared as a raw or structured buffer"),
         "uav_ld_raw_on_typed_srv: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject uav_ld_raw_on_typed_srv: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* ld_uav_typed 读原始 UAV：不是有类型图像。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_raw(&p, 0, false);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_ld_typed(&p, 0);
   uav_output_temp(&p);
   sp_finish(&p);
   run_chain("uav_ld_typed_on_raw", p.code, &r);
   CHECK(r.xlate_failed, "uav_ld_typed_on_raw: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "not a typed image"),
         "uav_ld_typed_on_raw: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject uav_ld_typed_on_raw: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* bufinfo 用在 2D 纹理 UAV 上：D3D 的 bufinfo 只收缓冲。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_typed(&p, D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D, 0,
                 D3D10_SB_RETURN_TYPE_FLOAT, false);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_bufinfo(&p, 0);
   uav_output_temp(&p);
   sp_finish(&p);
   run_chain("uav_bufinfo_on_texture", p.code, &r);
   CHECK(r.xlate_failed, "uav_bufinfo_on_texture: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "is not a buffer"),
         "uav_bufinfo_on_texture: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject uav_bufinfo_on_texture: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* 有类型 UAV 的四个返回类型不一致：D3D 不允许，fxc 也不会编出这种声明。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_typed4(&p, D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D, 0,
                  D3D10_SB_RETURN_TYPE_FLOAT, D3D10_SB_RETURN_TYPE_UINT,
                  D3D10_SB_RETURN_TYPE_FLOAT, D3D10_SB_RETURN_TYPE_FLOAT,
                  false);
   sp_finish(&p);
   run_chain("uav_ret_type_mismatch", p.code, &r);
   CHECK(r.xlate_failed, "uav_ret_type_mismatch: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "differs from component 0"),
         "uav_ret_type_mismatch: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject uav_ret_type_mismatch: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* ld_raw 读结构化的 SRV：声明的类型与指令不符。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_resource_structured(&p, 0, 8);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_ld_raw(&p, D3D10_SB_OPERAND_TYPE_RESOURCE, 0, 0,
              D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X,
              D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X);
   uav_output_temp(&p);
   sp_finish(&p);
   run_chain("uav_ld_raw_on_structured_srv", p.code, &r);
   CHECK(r.xlate_failed, "uav_ld_raw_on_structured_srv: did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "SRV was declared as structured"),
         "uav_ld_raw_on_structured_srv: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject uav_ld_raw_on_structured_srv: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* 写 t#：SRV 只读，回错写槽位。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_resource_raw(&p, 0);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_store_raw(&p, D3D10_SB_OPERAND_TYPE_RESOURCE, 0,
                 D3D10_SB_OPERAND_4_COMPONENT_MASK_X, 0);
   uav_output_temp(&p);
   sp_finish(&p);
   run_chain("uav_store_to_srv", p.code, &r);
   CHECK(r.xlate_failed, "uav_store_to_srv: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "read-only"),
         "uav_store_to_srv: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   CHECK(r.fail_reason && strstr(r.fail_reason, "t0"),
         "uav_store_to_srv: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject uav_store_to_srv: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* store_raw 写有类型 UAV：声明的种类与指令不符。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_typed(&p, D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D, 0,
                 D3D10_SB_RETURN_TYPE_FLOAT, false);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_store_raw(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 0,
                 D3D10_SB_OPERAND_4_COMPONENT_MASK_X, 0);
   uav_output_temp(&p);
   sp_finish(&p);
   run_chain("uav_store_raw_on_typed", p.code, &r);
   CHECK(r.xlate_failed, "uav_store_raw_on_typed: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "not a raw or structured buffer"),
         "uav_store_raw_on_typed: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject uav_store_raw_on_typed: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* store_structured 写原始 UAV：种类不符。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_raw(&p, 0, false);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_store_structured(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 0,
                        D3D10_SB_OPERAND_4_COMPONENT_MASK_X, 0, 0);
   uav_output_temp(&p);
   sp_finish(&p);
   run_chain("uav_struct_store_on_raw", p.code, &r);
   CHECK(r.xlate_failed, "uav_struct_store_on_raw: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "declared as raw"),
         "uav_struct_store_on_raw: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject uav_struct_store_on_raw: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* 写掩码 .y：D3D 只允许无空隙的 .x、.xy、.xyz、.xyzw。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_raw(&p, 0, false);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_store_raw(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 0,
                 D3D10_SB_OPERAND_4_COMPONENT_MASK_Y, 0);
   uav_output_temp(&p);
   sp_finish(&p);
   run_chain("uav_store_mask_gap", p.code, &r);
   CHECK(r.xlate_failed, "uav_store_mask_gap: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "write mask 0x2"),
         "uav_store_mask_gap: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject uav_store_mask_gap: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* store_uav_typed 的写掩码必须是 .xyzw。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_typed(&p, D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D, 0,
                 D3D10_SB_RETURN_TYPE_FLOAT, false);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_store_typed(&p, 0, D3D10_SB_OPERAND_4_COMPONENT_MASK_X, 0, 0, 0, 0);
   uav_output_temp(&p);
   sp_finish(&p);
   run_chain("uav_typed_store_mask", p.code, &r);
   CHECK(r.xlate_failed, "uav_typed_store_mask: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "must be .xyzw"),
         "uav_typed_store_mask: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject uav_typed_store_mask: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* store_uav_typed 写原始 UAV：不是有类型图像。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_raw(&p, 0, false);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_store_typed(&p, 0, D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL, 0, 0, 0, 0);
   uav_output_temp(&p);
   sp_finish(&p);
   run_chain("uav_typed_store_on_raw", p.code, &r);
   CHECK(r.xlate_failed, "uav_typed_store_on_raw: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "not a typed image"),
         "uav_typed_store_on_raw: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject uav_typed_store_on_raw: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* 写没声明的 u1。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   uav_dcl_raw(&p, 0, false);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 1);
   uav_store_raw(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 1,
                 D3D10_SB_OPERAND_4_COMPONENT_MASK_X, 0);
   uav_output_temp(&p);
   sp_finish(&p);
   run_chain("uav_store_undeclared", p.code, &r);
   CHECK(r.xlate_failed, "uav_store_undeclared: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "u1 is not declared"),
         "uav_store_undeclared: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject uav_store_undeclared: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   fprintf(stdout, "uav: 15 chain cases (two corpus reads, three corpus writes, "
                   "vertex raw/structured SRV read, pixel raw SRV read, stride 8, "
                   "yzwx swizzle, raw .xy, structured xyzw and .x, glc+counter "
                   "read and write), 2 stage probes (vertex and geometry typed "
                   "UAV reads) and 17 rejection cases\n");
}

/* -------------------------------------------------------------------------
 * 原子与追加/消耗计数器。
 *
 * 原子的每种操作（9 条 atomic_* 与 10 条带返回值的 imm_atomic_*，alloc/consume
 * 另算）× 每种目标（有类型图像、原始、结构化、TGSM）至少各一条。大部分组合用
 * fxc 语料 cs_atomics、cs_atomics_imm、cs_atomics_plain、cs_tgsm_atomics 的真实
 * 编码；HLSL 编不出的 6 个组合（原始目标与 TGSM 上的有符号 imin/imax）用手写
 * token 流补，TGSM 上的 atomic_cmp_store 被 fxc 折成 imm 形式，也用手写补。
 * 矩阵从解析出的操作码与目的操作数建，再与 NIR 的原子条数对账。
 * ------------------------------------------------------------------------- */

enum {
   ATOMIC_TARGET_TYPED,
   ATOMIC_TARGET_RAW,
   ATOMIC_TARGET_STRUCTURED,
   ATOMIC_TARGET_TGSM,
   ATOMIC_TARGET_COUNT,
};

static const char *const atomic_target_name[ATOMIC_TARGET_COUNT] = {
   "typed", "raw", "structured", "tgsm",
};

struct uav_atomic_op {
   D3D10_SB_OPCODE_TYPE op;
   bool imm;
   nir_atomic_op nir;
   const char *name;
};

/* 19 条不进计数器的原子操作码；alloc/consume 单独测。 */
static const struct uav_atomic_op uav_atomic_ops[] = {
   {DX10_SM5_OPCODE_ATOMIC_AND, false, nir_atomic_op_iand, "atomic_and"},
   {DX10_SM5_OPCODE_ATOMIC_OR, false, nir_atomic_op_ior, "atomic_or"},
   {DX10_SM5_OPCODE_ATOMIC_XOR, false, nir_atomic_op_ixor, "atomic_xor"},
   {DX10_SM5_OPCODE_ATOMIC_CMP_STORE, false, nir_atomic_op_cmpxchg,
    "atomic_cmp_store"},
   {DX10_SM5_OPCODE_ATOMIC_IADD, false, nir_atomic_op_iadd, "atomic_iadd"},
   {DX10_SM5_OPCODE_ATOMIC_IMAX, false, nir_atomic_op_imax, "atomic_imax"},
   {DX10_SM5_OPCODE_ATOMIC_IMIN, false, nir_atomic_op_imin, "atomic_imin"},
   {DX10_SM5_OPCODE_ATOMIC_UMAX, false, nir_atomic_op_umax, "atomic_umax"},
   {DX10_SM5_OPCODE_ATOMIC_UMIN, false, nir_atomic_op_umin, "atomic_umin"},
   {DX10_SM5_OPCODE_IMM_ATOMIC_IADD, true, nir_atomic_op_iadd, "imm_atomic_iadd"},
   {DX10_SM5_OPCODE_IMM_ATOMIC_AND, true, nir_atomic_op_iand, "imm_atomic_and"},
   {DX10_SM5_OPCODE_IMM_ATOMIC_OR, true, nir_atomic_op_ior, "imm_atomic_or"},
   {DX10_SM5_OPCODE_IMM_ATOMIC_XOR, true, nir_atomic_op_ixor, "imm_atomic_xor"},
   {DX10_SM5_OPCODE_IMM_ATOMIC_EXCH, true, nir_atomic_op_xchg,
    "imm_atomic_exch"},
   {DX10_SM5_OPCODE_IMM_ATOMIC_CMP_EXCH, true, nir_atomic_op_cmpxchg,
    "imm_atomic_cmp_exch"},
   {DX10_SM5_OPCODE_IMM_ATOMIC_IMAX, true, nir_atomic_op_imax,
    "imm_atomic_imax"},
   {DX10_SM5_OPCODE_IMM_ATOMIC_IMIN, true, nir_atomic_op_imin,
    "imm_atomic_imin"},
   {DX10_SM5_OPCODE_IMM_ATOMIC_UMAX, true, nir_atomic_op_umax,
    "imm_atomic_umax"},
   {DX10_SM5_OPCODE_IMM_ATOMIC_UMIN, true, nir_atomic_op_umin,
    "imm_atomic_umin"},
};

#define NUM_UAV_ATOMIC_OPS (sizeof(uav_atomic_ops) / sizeof(uav_atomic_ops[0]))

static unsigned
uav_atomic_op_index(D3D10_SB_OPCODE_TYPE op)
{
   for (unsigned i = 0; i < NUM_UAV_ATOMIC_OPS; i++) {
      if (uav_atomic_ops[i].op == op)
         return i;
   }
   return ~0u;
}

struct atomic_matrix {
   bool covered[NUM_UAV_ATOMIC_OPS][ATOMIC_TARGET_COUNT];
   unsigned atomics;
   unsigned counters;
   unsigned per_op[NUM_UAV_ATOMIC_OPS];
};

/* 从语料或手写 token 流解析出每条原子操作与目的目标。target_by_slot 给出每个
 * u# 槽声明的目标种类；g# 恒为 TGSM。 */
static void
scan_atomic_matrix(const unsigned *code, const unsigned *target_by_slot,
                   struct atomic_matrix *m)
{
   struct Shader_parser parser;
   struct Shader_opcode opcode;

   Shader_parse_init(&parser, code);
   while (Shader_parse_opcode(&parser, &opcode)) {
      bool alloc_or_consume =
         opcode.type == DX10_SM5_OPCODE_IMM_ATOMIC_ALLOC ||
         opcode.type == DX10_SM5_OPCODE_IMM_ATOMIC_CONSUME;
      unsigned index = uav_atomic_op_index(opcode.type);

      if (!alloc_or_consume && index == ~0u) {
         Shader_opcode_free(&opcode);
         continue;
      }

      if (alloc_or_consume) {
         m->counters++;
      } else {
         bool imm = opcode.num_dst == 2;
         const struct Shader_dst_operand *target = &opcode.dst[imm ? 1 : 0];
         unsigned kind;

         if (target->base.type ==
             D3D11_SB_OPERAND_TYPE_THREAD_GROUP_SHARED_MEMORY) {
            kind = ATOMIC_TARGET_TGSM;
         } else {
            unsigned slot = target->base.index_dim == 1 ?
               target->base.index[0].imm : 0;

            kind = slot < 8 ? target_by_slot[slot] : 0;
         }
         m->covered[index][kind] = true;
         m->per_op[index]++;
         m->atomics++;
      }
      Shader_opcode_free(&opcode);
   }
}

/* 手写 token 流：一条原子。HLSL 编不出的组合用它补矩阵。 */
static void
sp_dcl_thread_group(struct sample_prog *p, unsigned x, unsigned y, unsigned z)
{
   sp_i_begin(p, DX10_SM5_OPCODE_DCL_THREAD_GROUP);
   sp_put(p, x);
   sp_put(p, y);
   sp_put(p, z);
   sp_i_end(p);
}

static void
sp_dcl_tgsm_structured(struct sample_prog *p, unsigned slot, unsigned stride,
                       unsigned count)
{
   sp_i_begin(p, DX11_SM5_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_STRUCTURED);
   sp_put(p, test_dst_plain(D3D11_SB_OPERAND_TYPE_THREAD_GROUP_SHARED_MEMORY,
                            D3D10_SB_OPERAND_0_COMPONENT));
   sp_put(p, slot);
   sp_put(p, stride);
   sp_put(p, count);
   sp_i_end(p);
}

static void
gen_atomic_matrix_case(struct sample_prog *p, const struct uav_atomic_op *a,
                       unsigned target)
{
   D3D10_SB_OPERAND_TYPE mem_type =
      target == ATOMIC_TARGET_TGSM ?
      D3D11_SB_OPERAND_TYPE_THREAD_GROUP_SHARED_MEMORY
                                  : D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW;
   bool cmp = a->op == DX10_SM5_OPCODE_ATOMIC_CMP_STORE ||
              a->op == DX10_SM5_OPCODE_IMM_ATOMIC_CMP_EXCH;

   p->n = 0;
   sp_put(p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                D3D11_SB_COMPUTE_SHADER, 5, 0));
   sp_put(p, 0);
   sp_dcl_thread_group(p, 1, 1, 1);
   sp_dcl_temps(p, 1);

   switch (target) {
   case ATOMIC_TARGET_TYPED:
      uav_dcl_typed(p, D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D, 0,
                    D3D10_SB_RETURN_TYPE_UINT, false);
      break;
   case ATOMIC_TARGET_RAW:
      uav_dcl_raw(p, 0, false);
      break;
   case ATOMIC_TARGET_STRUCTURED:
      uav_dcl_structured(p, 0, 16, false, false);
      break;
   case ATOMIC_TARGET_TGSM:
      sp_dcl_tgsm_structured(p, 0, 16, 4);
      break;
   default:
      break;
   }

   sp_i_begin(p, a->op);
   if (a->imm)
      sp_dst(p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
             D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   if (target == ATOMIC_TARGET_TGSM) {
      sp_put(p, test_dst_plain(mem_type, D3D10_SB_OPERAND_0_COMPONENT));
      sp_put(p, 0);
   } else {
      sp_dst(p, mem_type, 0, D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   }

   switch (target) {
   case ATOMIC_TARGET_TYPED:
      sp_imm4u(p, 0, 0, 0, 0);
      break;
   case ATOMIC_TARGET_RAW:
      sp_imm1(p, 0);
      break;
   default:
      /* 结构化与 TGSM 的地址是 (元素下标, 元素内字节偏移, 0, 0)。 */
      sp_imm4u(p, 1, 4, 0, 0);
      break;
   }

   if (cmp) {
      sp_imm1(p, 9);   /* 比较值 */
      sp_imm1(p, 8);   /* 写入值 */
   } else {
      sp_imm1(p, 7);
   }
   sp_i_end(p);
   sp_finish(p);
}

static void
check_atomic_probe(const char *name, const struct atomic_matrix *m,
                   const struct sample_probe *probe)
{
   unsigned total = probe->image_atomics + probe->ssbo_atomics +
                    probe->shared_atomics;
   unsigned swaps = probe->image_atomic_swaps + probe->ssbo_atomic_swaps +
                    probe->shared_atomic_swaps;
   unsigned expected_swaps = 0;
   unsigned expected_nir[18] = {0};

   for (unsigned i = 0; i < NUM_UAV_ATOMIC_OPS; i++)
      expected_nir[uav_atomic_ops[i].nir] += m->per_op[i];
   expected_swaps = expected_nir[nir_atomic_op_cmpxchg];

   CHECK(total == m->atomics,
         "%s: NIR atomics %u, parsed %u", name, total, m->atomics);
   CHECK(swaps == expected_swaps,
         "%s: NIR atomic swaps %u, parsed cmpxchg %u", name, swaps,
         expected_swaps);
   for (unsigned i = 0; i < NUM_UAV_ATOMIC_OPS; i++) {
      CHECK(probe->atomic_op_count[uav_atomic_ops[i].nir] ==
            expected_nir[uav_atomic_ops[i].nir],
            "%s: %s NIR %u, parsed %u", name, uav_atomic_ops[i].name,
            probe->atomic_op_count[uav_atomic_ops[i].nir],
            expected_nir[uav_atomic_ops[i].nir]);
   }
}

/* null 目的操作数（0 分量、0 维下标），fxc 写作 null。 */
static void
sp_dst_null(struct sample_prog *p)
{
   sp_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_NULL) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                D3D10_SB_OPERAND_0_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D));
}

/* 第一个目的是 null 的 imm_atomic_* 与读指令。
 *   1. imm_atomic_exch null, u0(raw), l(0), l(7)：图像原子 1 条、xchg 1 条；
 *   2. imm_atomic_iadd null, u0(typed uint 2D), l(0,0,0,0), l(7)：图像原子
 *      1 条、iadd 1 条；
 *   3. imm_atomic_cmp_exch null, g0(structured 16x4), l(1,4,0,0), l(9), l(8)：
 *      共享内存原子 1 条，比较值/写入值 9/8；
 *   4. imm_atomic_consume null, u0(structured, counter)：计数器 ATOMUADD 1 条，
 *      增减量 -1，后面没有写回结果的 UADD；
 *   5. ld_raw null, l(0), u0(raw).xxxx 与 ld_uav_typed null, l(0,0,0,0),
 *      u1(typed uint 2D)：翻译成功，不发图像读。
 * 期望：都能翻译并过 panfrost；原子照做（原先 null 目的翻译失败，
 * 报 unsupported destination operand type 13）。 */
static void
run_uav_null_dst_tests(void)
{
   struct sample_probe probe;
   struct sample_prog p;
   struct chain_result r;

   /* 1. 原始 UAV 上的 exch。 */
   uav_prog_begin(&p, D3D11_SB_COMPUTE_SHADER);
   sp_dcl_thread_group(&p, 1, 1, 1);
   uav_dcl_raw(&p, 0, false);
   sp_i_begin(&p, DX10_SM5_OPCODE_IMM_ATOMIC_EXCH);
   sp_dst_null(&p);
   sp_dst(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_imm1(&p, 0);
   sp_imm1(&p, 7);
   sp_i_end(&p);
   sp_finish(&p);
   probe_nir("exch_null_raw", p.code, &probe);
   CHECK(probe.image_atomics == 1 &&
         probe.atomic_op_count[nir_atomic_op_xchg] == 1,
         "exch_null_raw: image atomics %u xchg %u, want 1/1",
         probe.image_atomics, probe.atomic_op_count[nir_atomic_op_xchg]);
   run_chain("exch_null_raw", p.code, &r);
   CHECK(!r.xlate_failed && r.pan_done && r.pan_ok,
         "exch_null_raw: chain failed (%s)",
         r.fail_reason ? r.fail_reason : "?");

   /* 2. 有类型 UAV 上的 iadd。 */
   uav_prog_begin(&p, D3D11_SB_COMPUTE_SHADER);
   sp_dcl_thread_group(&p, 1, 1, 1);
   uav_dcl_typed(&p, D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D, 0,
                 D3D10_SB_RETURN_TYPE_UINT, false);
   sp_i_begin(&p, DX10_SM5_OPCODE_IMM_ATOMIC_IADD);
   sp_dst_null(&p);
   sp_dst(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_imm4u(&p, 0, 0, 0, 0);
   sp_imm1(&p, 7);
   sp_i_end(&p);
   sp_finish(&p);
   probe_nir("iadd_null_typed", p.code, &probe);
   CHECK(probe.image_atomics == 1 &&
         probe.atomic_op_count[nir_atomic_op_iadd] == 1,
         "iadd_null_typed: image atomics %u iadd %u, want 1/1",
         probe.image_atomics, probe.atomic_op_count[nir_atomic_op_iadd]);
   run_chain("iadd_null_typed", p.code, &r);
   CHECK(!r.xlate_failed && r.pan_done && r.pan_ok,
         "iadd_null_typed: chain failed (%s)",
         r.fail_reason ? r.fail_reason : "?");

   /* 3. 组内共享内存上的 cmp_exch。 */
   uav_prog_begin(&p, D3D11_SB_COMPUTE_SHADER);
   sp_dcl_thread_group(&p, 1, 1, 1);
   sp_dcl_tgsm_structured(&p, 0, 16, 4);
   sp_i_begin(&p, DX10_SM5_OPCODE_IMM_ATOMIC_CMP_EXCH);
   sp_dst_null(&p);
   sp_put(&p, test_dst_plain(D3D11_SB_OPERAND_TYPE_THREAD_GROUP_SHARED_MEMORY,
                             D3D10_SB_OPERAND_0_COMPONENT));
   sp_put(&p, 0);
   sp_imm4u(&p, 1, 4, 0, 0);
   sp_imm1(&p, 9);
   sp_imm1(&p, 8);
   sp_i_end(&p);
   sp_finish(&p);
   probe_nir("cmp_exch_null_tgsm", p.code, &probe);
   CHECK(probe.shared_atomics == 1 && probe.shared_atomic_swaps == 1 &&
         probe.atomic_cmp[0] == 9 && probe.atomic_val[0] == 8,
         "cmp_exch_null_tgsm: shared %u swaps %u cmp/value %u/%u, want 1/1 9/8",
         probe.shared_atomics, probe.shared_atomic_swaps, probe.atomic_cmp[0],
         probe.atomic_val[0]);
   run_chain("cmp_exch_null_tgsm", p.code, &r);
   CHECK(!r.xlate_failed && r.pan_done && r.pan_ok,
         "cmp_exch_null_tgsm: chain failed (%s)",
         r.fail_reason ? r.fail_reason : "?");

   /* 4. 结构化 UAV 计数器上的 consume。 */
   uav_prog_begin(&p, D3D11_SB_COMPUTE_SHADER);
   sp_dcl_thread_group(&p, 1, 1, 1);
   uav_dcl_structured(&p, 0, 4, false, true);
   sp_i_begin(&p, DX10_SM5_OPCODE_IMM_ATOMIC_CONSUME);
   sp_dst_null(&p);
   sp_dst(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_i_end(&p);
   sp_finish(&p);
   probe_nir("consume_null", p.code, &probe);
   CHECK(probe.counter_atomics == 1 && probe.counter_delta[0] == ~0u &&
         probe.counter_after_uadd[0] == 0 && probe.ssbo_atomics == 1,
         "consume_null: counter atomics %u delta 0x%x uadd %u ssbo %u, "
         "want 1/0xffffffff/0/1", probe.counter_atomics,
         probe.counter_delta[0], probe.counter_after_uadd[0],
         probe.ssbo_atomics);
   run_chain("consume_null", p.code, &r);
   CHECK(!r.xlate_failed && r.pan_done && r.pan_ok,
         "consume_null: chain failed (%s)",
         r.fail_reason ? r.fail_reason : "?");

   /* 5. 目的是 null 的读：不发指令。 */
   uav_prog_begin(&p, D3D11_SB_COMPUTE_SHADER);
   sp_dcl_thread_group(&p, 1, 1, 1);
   uav_dcl_raw(&p, 0, false);
   uav_dcl_typed(&p, D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D, 1,
                 D3D10_SB_RETURN_TYPE_UINT, false);
   sp_i_begin(&p, DX10_SM5_OPCODE_LD_RAW);
   sp_dst_null(&p);
   sp_imm1(&p, 0);
   sp_src(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 0,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X);
   sp_i_end(&p);
   sp_i_begin(&p, DX11_SM5_OPCODE_LD_UAV_TYPED);
   sp_dst_null(&p);
   sp_imm4u(&p, 0, 0, 0, 0);
   sp_src(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 1,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y,
          D3D10_SB_4_COMPONENT_Z, D3D10_SB_4_COMPONENT_W);
   sp_i_end(&p);
   sp_finish(&p);
   probe_nir("ld_null", p.code, &probe);
   CHECK(probe.image_loads == 0, "ld_null: image loads %u, want 0",
         probe.image_loads);
   run_chain("ld_null", p.code, &r);
   CHECK(!r.xlate_failed, "ld_null: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");

   fprintf(stdout, "uav null destination: exch/iadd/cmp_exch/consume keep the "
                   "atomic, ld_raw/ld_uav_typed emit nothing\n");
}

static void
run_uav_atomic_tests(void)
{
   static const struct {
      const char *name;
      unsigned slot_target[8];
   } corpus[] = {
      /* cs_atomics：u0 结构化，u1 有类型 2D。 */
      {"cs_atomics", {ATOMIC_TARGET_STRUCTURED, ATOMIC_TARGET_TYPED}},
      /* cs_atomics_imm：u0 原始，u1 结构化 uint，u2 有类型 uint，
       * u3 结构化 int，u4 有类型 int，u5 只是结果缓冲。 */
      {"cs_atomics_imm", {ATOMIC_TARGET_RAW, ATOMIC_TARGET_STRUCTURED,
                          ATOMIC_TARGET_TYPED, ATOMIC_TARGET_STRUCTURED,
                          ATOMIC_TARGET_TYPED, ATOMIC_TARGET_STRUCTURED}},
      /* cs_atomics_plain：u0 原始，u1 结构化 int，u2 有类型 int。 */
      {"cs_atomics_plain", {ATOMIC_TARGET_RAW, ATOMIC_TARGET_STRUCTURED,
                            ATOMIC_TARGET_TYPED}},
      /* cs_tgsm_atomics：原子全在 g0/g1，u0 只是结果缓冲。 */
      {"cs_tgsm_atomics", {ATOMIC_TARGET_STRUCTURED}},
   };
   static const struct {
      D3D10_SB_OPCODE_TYPE op;
      unsigned target;
   } synthetic[] = {
      /* HLSL 的 RWByteAddressBuffer 没有有符号重载，TGSM 上的非 imm 有符号
       * 原子被 fxc 优化掉，这 6 个组合用手写 token 流补。 */
      {DX10_SM5_OPCODE_ATOMIC_IMIN, ATOMIC_TARGET_RAW},
      {DX10_SM5_OPCODE_ATOMIC_IMAX, ATOMIC_TARGET_RAW},
      {DX10_SM5_OPCODE_IMM_ATOMIC_IMIN, ATOMIC_TARGET_RAW},
      {DX10_SM5_OPCODE_IMM_ATOMIC_IMAX, ATOMIC_TARGET_RAW},
      {DX10_SM5_OPCODE_ATOMIC_IMIN, ATOMIC_TARGET_TGSM},
      {DX10_SM5_OPCODE_ATOMIC_IMAX, ATOMIC_TARGET_TGSM},
      /* fxc 把 g# 上的 compare-exchange 一律编成 imm_atomic_cmp_exch， */
      /* 不带返回值的 atomic_cmp_store 用 token 流补。 */
      {DX10_SM5_OPCODE_ATOMIC_CMP_STORE, ATOMIC_TARGET_TGSM},
      /* 结构化目标用 (元素 1, 偏移 4)、步长 16，地址应为 5；
       * 原始目标的地址应为 0。矩阵的覆盖不靠这一条，只核地址换算。 */
      {DX10_SM5_OPCODE_IMM_ATOMIC_IADD, ATOMIC_TARGET_STRUCTURED},
   };
   struct atomic_matrix matrix;
   struct sample_probe probe;
   struct sample_prog p;
   struct chain_result r;

   run_uav_null_dst_tests();
   memset(&matrix, 0, sizeof matrix);

   for (unsigned c = 0; c < ARRAY_SIZE(corpus); c++) {
      const struct sm5_corpus_shader *s = find_shader(corpus[c].name);
      struct atomic_matrix one;

      CHECK(s != NULL, "%s: corpus entry not found", corpus[c].name);
      if (!s)
         continue;

      memset(&one, 0, sizeof one);
      scan_atomic_matrix(s->code, corpus[c].slot_target, &one);
      CHECK(one.atomics > 0, "%s: no atomic instruction parsed", s->name);

      probe_nir(s->name, s->code, &probe);
      check_atomic_probe(s->name, &one, &probe);
      /* fxc 语料的 compare-exchange 取源值核对，不只数条数。
       * cs_atomics 的次序是结构化 8/9、有类型 3/4、有类型 9/10；
       * cs_atomics_imm 的第一条是原始缓冲 8/9。 */
      if (!strcmp(s->name, "cs_atomics")) {
         CHECK(probe.atomic_swap_count == 3,
               "cs_atomics: swaps %u, want 3", probe.atomic_swap_count);
         CHECK(probe.atomic_cmp[0] == 8 && probe.atomic_val[0] == 9,
               "cs_atomics structured cmp/value %u/%u, want 8/9",
               probe.atomic_cmp[0], probe.atomic_val[0]);
         CHECK(probe.atomic_cmp[1] == 3 && probe.atomic_val[1] == 4,
               "cs_atomics typed cmp/value %u/%u, want 3/4",
               probe.atomic_cmp[1], probe.atomic_val[1]);
      } else if (!strcmp(s->name, "cs_atomics_imm")) {
         CHECK(probe.atomic_cmp[0] == 8 && probe.atomic_val[0] == 9,
               "cs_atomics_imm raw cmp/value %u/%u, want 8/9",
               probe.atomic_cmp[0], probe.atomic_val[0]);
      }
      for (unsigned i = 0; i < NUM_UAV_ATOMIC_OPS; i++)
         matrix.per_op[i] += one.per_op[i];
      for (unsigned i = 0; i < NUM_UAV_ATOMIC_OPS; i++) {
         for (unsigned t = 0; t < ATOMIC_TARGET_COUNT; t++)
            matrix.covered[i][t] |= one.covered[i][t];
      }
      matrix.atomics += one.atomics;

      run_chain(s->name, s->code, &r);
      CHECK(!r.xlate_failed, "%s: translation failed (%s)", s->name,
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.nir_done && !r.nir_failed, "%s: tgsi_to_nir failed (%s)",
            s->name, r.fail_reason ? r.fail_reason : "?");
      CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
            "%s: panfrost compile failed (bytes=%u)", s->name, r.pan.bytes);
      fprintf(stdout, "atomic corpus %s: atomics=%u swaps=%u image=%u/%u "
                      "ssbo=%u/%u shared=%u/%u pan=%s bytes=%u\n",
              s->name, one.atomics,
              one.per_op[uav_atomic_op_index(
                 DX10_SM5_OPCODE_ATOMIC_CMP_STORE)] +
              one.per_op[uav_atomic_op_index(
                 DX10_SM5_OPCODE_IMM_ATOMIC_CMP_EXCH)],
              probe.image_atomics, probe.image_atomic_swaps,
              probe.ssbo_atomics, probe.ssbo_atomic_swaps,
              probe.shared_atomics, probe.shared_atomic_swaps,
              r.pan_ok ? "ok" : "FAIL", r.pan.bytes);
   }

   /* 手写组合：一条原子，核 NIR 的类型与操作，并核 cmpxchg 的比较值/写入值。 */
   for (unsigned c = 0; c < ARRAY_SIZE(synthetic); c++) {
      const struct uav_atomic_op *a =
         &uav_atomic_ops[uav_atomic_op_index(synthetic[c].op)];
      struct atomic_matrix one;
      unsigned slot_target[8] = {0};

      memset(&one, 0, sizeof one);
      slot_target[0] = synthetic[c].target;
      gen_atomic_matrix_case(&p, a, synthetic[c].target);
      scan_atomic_matrix(p.code, slot_target, &one);
      CHECK(one.atomics == 1, "%s/%s: parsed %u atomics", a->name,
            atomic_target_name[synthetic[c].target], one.atomics);

      probe_nir(a->name, p.code, &probe);
      CHECK(probe.image_atomics + probe.ssbo_atomics + probe.shared_atomics == 1,
            "%s/%s: NIR atomics %u, want 1", a->name,
            atomic_target_name[synthetic[c].target],
            probe.image_atomics + probe.ssbo_atomics + probe.shared_atomics);
      CHECK(probe.atomic_op_count[a->nir] == 1,
            "%s/%s: NIR op count %u, want 1", a->name,
            atomic_target_name[synthetic[c].target],
            probe.atomic_op_count[a->nir]);
      if (synthetic[c].target == ATOMIC_TARGET_TGSM)
         CHECK(probe.shared_atomics == 1,
               "%s/tgsm: shared atomics %u, want 1", a->name,
               probe.shared_atomics);
      else
         CHECK(probe.image_atomics == 1,
               "%s/u#: image atomics %u, want 1", a->name,
               probe.image_atomics);

      if (a->nir == nir_atomic_op_cmpxchg) {
         CHECK(probe.atomic_cmp[0] == 9 && probe.atomic_val[0] == 8,
               "%s: cmp/value %u/%u, want 9/8", a->name,
               probe.atomic_cmp[0], probe.atomic_val[0]);
      }

      /* 地址换算后的字下标。原始缓冲 0 字节偏移给 0；结构化步长 16、
       * 元素 1、偏移 4 给 (1 * 16 + 4) / 4 = 5。 */
      if (synthetic[c].target == ATOMIC_TARGET_RAW)
         CHECK(probe.atomic_addr[0] == 0,
               "%s/raw: address %u, want 0", a->name, probe.atomic_addr[0]);
      else if (synthetic[c].target == ATOMIC_TARGET_STRUCTURED)
         CHECK(probe.atomic_addr[0] == 5,
               "%s/structured: address %u, want 5", a->name, probe.atomic_addr[0]);
      matrix.covered[uav_atomic_op_index(a->op)][synthetic[c].target] = true;
   }

   /* 矩阵：19 条操作 × 4 种目标全部有至少一条。 */
   for (unsigned i = 0; i < NUM_UAV_ATOMIC_OPS; i++) {
      for (unsigned t = 0; t < ATOMIC_TARGET_COUNT; t++) {
         CHECK(matrix.covered[i][t], "atomic matrix: %s on %s missing",
               uav_atomic_ops[i].name, atomic_target_name[t]);
      }
   }

   /* 计数器：cs_append_consume 有 4 条 ATOMUADD；alloc 返回旧值（MOV），
    * consume 返回新值（UADD -1）；槽位是 u#，u0/u1/u2 分别是 0/1/2。 */
   {
      const struct sm5_corpus_shader *s = find_shader("cs_append_consume");

      CHECK(s != NULL, "cs_append_consume: corpus entry not found");
      if (s) {
         probe_nir(s->name, s->code, &probe);
         CHECK(probe.counter_atomics == 4,
               "cs_append_consume: counter atomics %u, want 4",
               probe.counter_atomics);
         CHECK(probe.counter_slot[0] == 0 && probe.counter_slot[1] == 1 &&
               probe.counter_slot[2] == 0 && probe.counter_slot[3] == 2,
               "cs_append_consume: slots %u/%u/%u/%u, want 0/1/0/2",
               probe.counter_slot[0], probe.counter_slot[1],
               probe.counter_slot[2], probe.counter_slot[3]);
         CHECK(probe.counter_delta[0] == 1 && probe.counter_delta[1] == ~0u &&
               probe.counter_delta[2] == 1 && probe.counter_delta[3] == 1,
               "cs_append_consume: deltas %u/%u/%u/%u, want +1/-1/+1/+1",
               probe.counter_delta[0], probe.counter_delta[1],
               probe.counter_delta[2], probe.counter_delta[3]);
         CHECK(probe.counter_after_uadd[0] == 0 &&
               probe.counter_after_uadd[1] == 1 &&
               probe.counter_after_uadd[2] == 0 &&
               probe.counter_after_uadd[3] == 0,
               "cs_append_consume: consume result shape %u",
               probe.counter_after_uadd[1]);
         CHECK(probe.counter_uadd_imm[1] == ~0u,
               "cs_append_consume: consume UADD immediate 0x%x, want 0xffffffff",
               probe.counter_uadd_imm[1]);
         CHECK(probe.ssbo_atomics == 4 &&
               probe.atomic_op_count[nir_atomic_op_iadd] == 4,
               "cs_append_consume: ssbo %u iadd %u, want 4/4",
               probe.ssbo_atomics, probe.atomic_op_count[nir_atomic_op_iadd]);
         run_chain(s->name, s->code, &r);
         CHECK(!r.xlate_failed, "cs_append_consume: translation failed (%s)",
               r.fail_reason ? r.fail_reason : "?");
         CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
               "cs_append_consume: panfrost compile failed (bytes=%u)",
               r.pan.bytes);
         fprintf(stdout, "counter corpus: atomics=%u slots=%u/%u/%u/%u "
                         "deltas=%u/%u/%u/%u consume_uadd=%u pan=%s bytes=%u\n",
                 probe.counter_atomics, probe.counter_slot[0],
                 probe.counter_slot[1], probe.counter_slot[2],
                 probe.counter_slot[3], probe.counter_delta[0],
                 probe.counter_delta[1], probe.counter_delta[2],
                 probe.counter_delta[3], probe.counter_after_uadd[1],
                 r.pan_ok ? "ok" : "FAIL", r.pan.bytes);
      }
   }

   /* 回错边界：计数器只收结构化 UAV；有类型原子只收 32 位整数；
    * 未声明、非 UAV 与 g# 上的计数器都回错。计数器槽的紧排与 32 个的上限
    * 另在 run_counter_slot_tests 里核。 */
   {
      /* 原始 UAV 上的 alloc。 */
      uav_prog_begin(&p, D3D11_SB_COMPUTE_SHADER);
      sp_dcl_thread_group(&p, 1, 1, 1);
      sp_dcl_temps(&p, 1);
      uav_dcl_raw(&p, 0, false);
      sp_i_begin(&p, DX10_SM5_OPCODE_IMM_ATOMIC_ALLOC);
      sp_dst(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
             D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
      sp_dst(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 0,
             D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
      sp_i_end(&p);
      sp_finish(&p);
      run_chain("atomic_alloc_on_raw", p.code, &r);
      CHECK(r.xlate_failed, "atomic_alloc_on_raw: translation did not fail");
      CHECK(r.fail_reason &&
            strstr(r.fail_reason, "need a structured UAV"),
            "atomic_alloc_on_raw: reason \"%s\"",
            r.fail_reason ? r.fail_reason : "?");
      fprintf(stdout, "reject atomic_alloc_on_raw: %s\n",
              r.fail_reason ? r.fail_reason : "?");

      /* 有类型 UAV 上的 consume。 */
      uav_prog_begin(&p, D3D11_SB_COMPUTE_SHADER);
      sp_dcl_thread_group(&p, 1, 1, 1);
      sp_dcl_temps(&p, 1);
      uav_dcl_typed(&p, D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D, 0,
                    D3D10_SB_RETURN_TYPE_UINT, false);
      sp_i_begin(&p, DX10_SM5_OPCODE_IMM_ATOMIC_CONSUME);
      sp_dst(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
             D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
      sp_dst(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 0,
             D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
      sp_i_end(&p);
      sp_finish(&p);
      run_chain("atomic_consume_on_typed", p.code, &r);
      CHECK(r.xlate_failed, "atomic_consume_on_typed: translation did not fail");
      CHECK(r.fail_reason &&
            strstr(r.fail_reason, "need a structured UAV"),
            "atomic_consume_on_typed: reason \"%s\"",
            r.fail_reason ? r.fail_reason : "?");
      fprintf(stdout, "reject atomic_consume_on_typed: %s\n",
              r.fail_reason ? r.fail_reason : "?");

      /* g# 上的 alloc：分派给计算阶段的原子路径，回错写明计数器属于 UAV。 */
      uav_prog_begin(&p, D3D11_SB_COMPUTE_SHADER);
      sp_dcl_thread_group(&p, 1, 1, 1);
      sp_dcl_temps(&p, 1);
      sp_dcl_tgsm_structured(&p, 0, 4, 4);
      sp_i_begin(&p, DX10_SM5_OPCODE_IMM_ATOMIC_ALLOC);
      sp_dst(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
             D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
      sp_put(&p, test_dst_plain(
                     D3D11_SB_OPERAND_TYPE_THREAD_GROUP_SHARED_MEMORY,
                     D3D10_SB_OPERAND_0_COMPONENT));
      sp_put(&p, 0);
      sp_i_end(&p);
      sp_finish(&p);
      run_chain("atomic_alloc_on_tgsm", p.code, &r);
      CHECK(r.xlate_failed, "atomic_alloc_on_tgsm: translation did not fail");
      CHECK(r.fail_reason &&
            strstr(r.fail_reason, "append/consume counters belong to a UAV"),
            "atomic_alloc_on_tgsm: reason \"%s\"",
            r.fail_reason ? r.fail_reason : "?");
      fprintf(stdout, "reject atomic_alloc_on_tgsm: %s\n",
              r.fail_reason ? r.fail_reason : "?");

      /* 有类型 FLOAT UAV 上做原子：不是 32 位整数格式。 */
      uav_prog_begin(&p, D3D11_SB_COMPUTE_SHADER);
      sp_dcl_thread_group(&p, 1, 1, 1);
      sp_dcl_temps(&p, 1);
      uav_dcl_typed(&p, D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D, 0,
                    D3D10_SB_RETURN_TYPE_FLOAT, false);
      sp_i_begin(&p, DX10_SM5_OPCODE_ATOMIC_IADD);
      sp_dst(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 0,
             D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
      sp_imm4u(&p, 0, 0, 0, 0);
      sp_imm1(&p, 1);
      sp_i_end(&p);
      sp_finish(&p);
      run_chain("atomic_on_float_uav", p.code, &r);
      CHECK(r.xlate_failed, "atomic_on_float_uav: translation did not fail");
      CHECK(r.fail_reason &&
            strstr(r.fail_reason, "not R32_UINT or R32_SINT"),
            "atomic_on_float_uav: reason \"%s\"",
            r.fail_reason ? r.fail_reason : "?");
      fprintf(stdout, "reject atomic_on_float_uav: %s\n",
              r.fail_reason ? r.fail_reason : "?");

      /* 没声明的 u1。 */
      uav_prog_begin(&p, D3D11_SB_COMPUTE_SHADER);
      sp_dcl_thread_group(&p, 1, 1, 1);
      sp_dcl_temps(&p, 1);
      uav_dcl_raw(&p, 0, false);
      sp_i_begin(&p, DX10_SM5_OPCODE_ATOMIC_UMAX);
      sp_dst(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 1,
             D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
      sp_imm1(&p, 0);
      sp_imm1(&p, 2);
      sp_i_end(&p);
      sp_finish(&p);
      run_chain("atomic_undeclared", p.code, &r);
      CHECK(r.xlate_failed, "atomic_undeclared: translation did not fail");
      CHECK(r.fail_reason && strstr(r.fail_reason, "u1 is not declared"),
            "atomic_undeclared: reason \"%s\"",
            r.fail_reason ? r.fail_reason : "?");
      fprintf(stdout, "reject atomic_undeclared: %s\n",
              r.fail_reason ? r.fail_reason : "?");

      /* 目的不是 UAV（资源）。 */
      uav_prog_begin(&p, D3D11_SB_COMPUTE_SHADER);
      sp_dcl_thread_group(&p, 1, 1, 1);
      sp_dcl_temps(&p, 1);
      uav_dcl_resource_raw(&p, 0);
      sp_i_begin(&p, DX10_SM5_OPCODE_ATOMIC_IADD);
      sp_dst(&p, D3D10_SB_OPERAND_TYPE_RESOURCE, 0,
             D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
      sp_imm1(&p, 0);
      sp_imm1(&p, 1);
      sp_i_end(&p);
      sp_finish(&p);
      run_chain("atomic_on_srv", p.code, &r);
      CHECK(r.xlate_failed, "atomic_on_srv: translation did not fail");
      CHECK(r.fail_reason && strstr(r.fail_reason, "is not a UAV"),
            "atomic_on_srv: reason \"%s\"",
            r.fail_reason ? r.fail_reason : "?");
      fprintf(stdout, "reject atomic_on_srv: %s\n",
              r.fail_reason ? r.fail_reason : "?");
   }

   fprintf(stdout, "uav atomics: 19 ops x typed/raw/structured/tgsm from 4 corpus "
                   "shaders plus 7 synthetic cells; counters 4 atomics; "
                   "6 rejection cases\n");
}

/* -------------------------------------------------------------------------
 * 计数器槽的紧排。
 *
 * 着色器缓冲槽只有 32 个，u# 有 64 个，翻译按程序次序给每个用到追加或消耗
 * 的 u# 分一个紧排的槽 0、1、2……，映射表（64 项，未用为
 * UAV_COUNTER_SLOT_NONE）随翻译结果交给着色器对象。这里用手写 token 流按
 * 0、1、32、33 个计数器各核一遍，另核次序与 u# 无关、同一个 u# 反复用同一个
 * 槽，以及 u63 与 u64 的边界。
 * ------------------------------------------------------------------------- */

/* 计算着色器：声明 n 个结构化 UAV（u0～u(n-1)，步长 4），再按 u# 次序各追加
 * 一次。n 最多 33。 */
static void
gen_counter_shader(struct sample_prog *p, unsigned n)
{
   uav_prog_begin(p, D3D11_SB_COMPUTE_SHADER);
   sp_dcl_thread_group(p, 1, 1, 1);
   sp_dcl_temps(p, 1);
   for (unsigned i = 0; i < n; i++)
      uav_dcl_structured(p, i, 4, false, true);
   for (unsigned i = 0; i < n; i++) {
      sp_i_begin(p, DX10_SM5_OPCODE_IMM_ATOMIC_ALLOC);
      sp_dst(p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
             D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
      sp_dst(p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, i,
             D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
      sp_i_end(p);
   }
   sp_finish(p);
}

/* 翻译一次，取计数器映射表与 TGSI 里每条 ATOMUADD 的着色器缓冲槽（按指令
 * 次序，最多记 cap 个）。tokens 在这里释放。返回翻译是否成功；失败时
 * *reason 是第一条原因，映射表不取（着色器无法创建，绑定侧用不到它）。 */
static bool
translate_counter_probe(const unsigned *code,
                        unsigned char map[UAV_COUNTER_MAP_SIZE],
                        unsigned *slots, unsigned *num_slots, unsigned cap,
                        const char **reason)
{
   unsigned output_mapping[PIPE_MAX_SHADER_OUTPUTS];
   const struct tgsi_token *tokens;
   struct tgsi_parse_context ctx;

   memset(map, 0xAA, UAV_COUNTER_MAP_SIZE);
   *num_slots = 0;
   *reason = NULL;

   struct Shader_tgsi_info info;

   tokens = test_translate(code, output_mapping, &info);
   if (!tokens) {
      *reason = dx10_shader_fatal_reason();
      return false;
   }

   memcpy(map, info.uav_counter_map, UAV_COUNTER_MAP_SIZE);

   if (tgsi_parse_init(&ctx, tokens) == TGSI_PARSE_OK) {
      while (!tgsi_parse_end_of_tokens(&ctx)) {
         const struct tgsi_full_instruction *in;

         tgsi_parse_token(&ctx);
         if (ctx.FullToken.Token.Type != TGSI_TOKEN_TYPE_INSTRUCTION)
            continue;
         in = &ctx.FullToken.FullInstruction;
         if (in->Instruction.Opcode != TGSI_OPCODE_ATOMUADD ||
             in->Src[0].Register.File != TGSI_FILE_BUFFER)
            continue;
         if (*num_slots < cap)
            slots[*num_slots] = in->Src[0].Register.Index;
         ++*num_slots;
      }
      tgsi_parse_free(&ctx);
   }

   FREE((void *)tokens);
   return true;
}

/* 映射表逐项核：want[u#] 是期望的槽号，未用为 UAV_COUNTER_SLOT_NONE。 */
static void
check_counter_map(const char *name, const unsigned char *map,
                  const unsigned char *want)
{
   for (unsigned u = 0; u < UAV_COUNTER_MAP_SIZE; u++)
      CHECK(map[u] == want[u], "%s: map[u%u] = 0x%02x, want 0x%02x",
            name, u, map[u], want[u]);
}

static void
run_counter_slot_tests(void)
{
   static const unsigned counts[] = {0, 1, 32};
   unsigned char map[UAV_COUNTER_MAP_SIZE];
   unsigned char want[UAV_COUNTER_MAP_SIZE];
   unsigned slots[40];
   unsigned num_slots;
   const char *reason;
   struct sample_prog p;

   /* 0、1、32 个：每个 u# 依次取到同号的槽，其余未用；TGSI 的 ATOMUADD
    * 落在 0、1、2……。 */
   for (unsigned c = 0; c < ARRAY_SIZE(counts); c++) {
      unsigned n = counts[c];
      char name[32];

      snprintf(name, sizeof name, "counters_%u", n);
      gen_counter_shader(&p, n);
      CHECK(translate_counter_probe(p.code, map, slots, &num_slots,
                                    ARRAY_SIZE(slots), &reason),
            "%s: translation failed (%s)", name, reason ? reason : "?");
      CHECK(num_slots == n, "%s: %u ATOMUADD, want %u", name, num_slots, n);
      for (unsigned i = 0; i < n && i < ARRAY_SIZE(slots); i++)
         CHECK(slots[i] == i, "%s: atomic %u on buffer slot %u, want %u",
               name, i, slots[i], i);
      memset(want, UAV_COUNTER_SLOT_NONE, sizeof want);
      for (unsigned u = 0; u < n; u++)
         want[u] = (unsigned char)u;
      check_counter_map(name, map, want);
      if (n)
         fprintf(stdout, "counter slots %s: atomics=%u slots=0..%u\n",
                 name, num_slots, n - 1);
      else
         fprintf(stdout, "counter slots %s: atomics=0 map all unused\n", name);
   }

   /* 次序与 u# 无关：u7、u2、u7 依次用，槽是 0、1、0；映射表只有两项。 */
   static const unsigned order[] = {7, 2, 7};

   uav_prog_begin(&p, D3D11_SB_COMPUTE_SHADER);
   sp_dcl_thread_group(&p, 1, 1, 1);
   sp_dcl_temps(&p, 1);
   uav_dcl_structured(&p, 2, 4, false, true);
   uav_dcl_structured(&p, 7, 4, false, true);
   for (unsigned i = 0; i < ARRAY_SIZE(order); i++) {
      sp_i_begin(&p, DX10_SM5_OPCODE_IMM_ATOMIC_ALLOC);
      sp_dst(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
             D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
      sp_dst(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, order[i],
             D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
      sp_i_end(&p);
   }
   sp_finish(&p);
   CHECK(translate_counter_probe(p.code, map, slots, &num_slots,
                                 ARRAY_SIZE(slots), &reason),
         "counters_order: translation failed (%s)", reason ? reason : "?");
   CHECK(num_slots == 3 && slots[0] == 0 && slots[1] == 1 && slots[2] == 0,
         "counters_order: %u ATOMUADD on slots %u/%u/%u, want 3 on 0/1/0",
         num_slots, slots[0], slots[1], slots[2]);
   memset(want, UAV_COUNTER_SLOT_NONE, sizeof want);
   want[7] = 0;
   want[2] = 1;
   check_counter_map("counters_order", map, want);
   fprintf(stdout, "counter slots counters_order: atomics=%u slots=%u/%u/%u\n",
           num_slots, num_slots > 0 ? slots[0] : ~0u,
           num_slots > 1 ? slots[1] : ~0u, num_slots > 2 ? slots[2] : ~0u);

   /* u63：11_1 的最后一个 u# 也能带计数器，取到紧排的槽 0。 */
   uav_prog_begin(&p, D3D11_SB_COMPUTE_SHADER);
   sp_dcl_thread_group(&p, 1, 1, 1);
   sp_dcl_temps(&p, 1);
   uav_dcl_structured(&p, 63, 4, false, true);
   sp_i_begin(&p, DX10_SM5_OPCODE_IMM_ATOMIC_ALLOC);
   sp_dst(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   sp_dst(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 63,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_i_end(&p);
   sp_finish(&p);
   CHECK(translate_counter_probe(p.code, map, slots, &num_slots,
                                 ARRAY_SIZE(slots), &reason),
         "counters_u63: translation failed (%s)", reason ? reason : "?");
   CHECK(num_slots == 1 && slots[0] == 0,
         "counters_u63: %u ATOMUADD on slot %u, want 1 on 0",
         num_slots, num_slots ? slots[0] : ~0u);
   memset(want, UAV_COUNTER_SLOT_NONE, sizeof want);
   want[63] = 0;
   check_counter_map("counters_u63", map, want);
   fprintf(stdout, "counter slots counters_u63: atomics=%u slot=%u map[63]=%u\n",
           num_slots, num_slots ? slots[0] : ~0u, map[63]);

   /* 33 个：第 33 个 u#（u32）无法创建着色器。原因写阶段、u# 与上限。 */
   gen_counter_shader(&p, 33);
   CHECK(!translate_counter_probe(p.code, map, slots, &num_slots,
                                  ARRAY_SIZE(slots), &reason),
         "counters_33: translation did not fail");
   CHECK(reason && strstr(reason, "u32") &&
         strstr(reason, "compute shader") &&
         strstr(reason, "more than 32") &&
         strstr(reason, "32 shader buffer slots"),
         "counters_33: reason \"%s\"", reason ? reason : "?");
   fprintf(stdout, "reject counters_33: %s\n", reason ? reason : "?");

   /* u64 超出 64 个图像槽：声明层就回错，与计数器槽的个数无关。 */
   uav_prog_begin(&p, D3D11_SB_COMPUTE_SHADER);
   sp_dcl_thread_group(&p, 1, 1, 1);
   sp_dcl_temps(&p, 1);
   uav_dcl_structured(&p, 0, 4, false, true);
   sp_i_begin(&p, DX10_SM5_OPCODE_IMM_ATOMIC_ALLOC);
   sp_dst(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   sp_dst(&p, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 64,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_i_end(&p);
   sp_finish(&p);
   CHECK(!translate_counter_probe(p.code, map, slots, &num_slots,
                                  ARRAY_SIZE(slots), &reason),
         "counters_u64: translation did not fail");
   CHECK(reason && strstr(reason, "u64") && strstr(reason, "64 image slots"),
         "counters_u64: reason \"%s\"", reason ? reason : "?");
   fprintf(stdout, "reject counters_u64: %s\n", reason ? reason : "?");

   fprintf(stdout, "counter slots: 0/1/32/33 counters, order 7,2,7, u63 and "
                   "u64 bounds\n");
}

/* -------------------------------------------------------------------------
 * 原始与结构化访问的公共实现：g#、u#、t# 共用一份地址换算、写掩码检查与原子
 * 源的取法，u# 在 globallycoherent 或图形阶段带 TGSI_MEMORY_COHERENT。
 * ------------------------------------------------------------------------- */

/* TGSI 里按操作码与访存寄存器文件数指令：count 是条数，coherent 是其中带
 * TGSI_MEMORY_COHERENT 的条数。image_index 不为 ~0u 时只数这个图像槽。
 * tokens 不释放。 */
struct mem_insn_count {
   unsigned count;
   unsigned coherent;
};

static struct mem_insn_count
count_mem_insns(const struct tgsi_token *tokens, unsigned opcode,
                unsigned file, unsigned image_index)
{
   struct mem_insn_count c = {0, 0};
   struct tgsi_parse_context ctx;

   if (!tokens || tgsi_parse_init(&ctx, tokens) != TGSI_PARSE_OK)
      return c;
   while (!tgsi_parse_end_of_tokens(&ctx)) {
      const struct tgsi_full_instruction *in;
      unsigned reg_file, reg_index;

      tgsi_parse_token(&ctx);
      if (ctx.FullToken.Token.Type != TGSI_TOKEN_TYPE_INSTRUCTION)
         continue;
      in = &ctx.FullToken.FullInstruction;
      if (in->Instruction.Opcode != opcode)
         continue;
      if (opcode == TGSI_OPCODE_STORE) {
         reg_file = in->Dst[0].Register.File;
         reg_index = in->Dst[0].Register.Index;
      } else {
         reg_file = in->Src[0].Register.File;
         reg_index = in->Src[0].Register.Index;
      }
      if (reg_file != file ||
          (image_index != ~0u && reg_index != image_index))
         continue;
      c.count++;
      if (in->Instruction.Memory &&
          (in->Memory.Qualifier & TGSI_MEMORY_COHERENT))
         c.coherent++;
   }
   tgsi_parse_free(&ctx);
   return c;
}

/* store_raw / store_structured 一条，地址与数据都是立即数。目的是 g# 或 u#。 */
static void
sp_store_mem(struct sample_prog *p, bool structured, D3D10_SB_OPERAND_TYPE type,
             unsigned slot, unsigned mask)
{
   sp_i_begin(p, structured ? DX10_SM5_OPCODE_STORE_STRUCTURED
                            : DX10_SM5_OPCODE_STORE_RAW);
   sp_dst(p, type, slot, mask);
   sp_imm1(p, structured ? 1 : 8);
   if (structured)
      sp_imm1(p, 4);
   sp_imm4u(p, 1, 2, 3, 4);
   sp_i_end(p);
}

static void
run_mem_access_tests(void)
{
   struct sample_prog p;
   struct chain_result r;
   const struct tgsi_token *tokens;
   struct mem_insn_count c;

   /* g# 的写掩码与 u# 同样核：.y 有空隙，回错写 g0 与掩码。改前 g# 不核。 */
   uav_prog_begin(&p, D3D11_SB_COMPUTE_SHADER);
   sp_dcl_thread_group(&p, 1, 1, 1);
   sp_dcl_temps(&p, 1);
   sp_dcl_tgsm_structured(&p, 0, 16, 4);
   sp_store_mem(&p, true, D3D11_SB_OPERAND_TYPE_THREAD_GROUP_SHARED_MEMORY, 0,
                D3D10_SB_OPERAND_4_COMPONENT_MASK_Y);
   sp_finish(&p);
   run_chain("tgsm_store_mask_gap", p.code, &r);
   CHECK(r.xlate_failed, "tgsm_store_mask_gap: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "on g0: write mask 0x2"),
         "tgsm_store_mask_gap: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject tgsm_store_mask_gap: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* 原始 g# 上按结构化指令访问：声明与指令的形状不符，回错。 */
   uav_prog_begin(&p, D3D11_SB_COMPUTE_SHADER);
   sp_dcl_thread_group(&p, 1, 1, 1);
   sp_dcl_temps(&p, 1);
   sp_i_begin(&p, DX11_SM5_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_RAW);
   sp_put(&p, test_dst_plain(D3D11_SB_OPERAND_TYPE_THREAD_GROUP_SHARED_MEMORY,
                             D3D10_SB_OPERAND_0_COMPONENT));
   sp_put(&p, 0);
   sp_put(&p, 64);
   sp_i_end(&p);
   sp_store_mem(&p, true, D3D11_SB_OPERAND_TYPE_THREAD_GROUP_SHARED_MEMORY, 0,
                D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   sp_finish(&p);
   run_chain("tgsm_raw_as_structured", p.code, &r);
   CHECK(r.xlate_failed, "tgsm_raw_as_structured: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "g# was declared as raw"),
         "tgsm_raw_as_structured: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject tgsm_raw_as_structured: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* 计算阶段：u0 声明 globallycoherent，u1 没有。u0 的写带
    * TGSI_MEMORY_COHERENT，u1 的不带；结构化 g# 的写进共享内存。 */
   uav_prog_begin(&p, D3D11_SB_COMPUTE_SHADER);
   sp_dcl_thread_group(&p, 1, 1, 1);
   sp_dcl_temps(&p, 1);
   uav_dcl_raw(&p, 0, true);
   uav_dcl_raw(&p, 1, false);
   sp_dcl_tgsm_structured(&p, 0, 16, 4);
   sp_store_mem(&p, false, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 0,
                D3D10_SB_OPERAND_4_COMPONENT_MASK_X |
                   D3D10_SB_OPERAND_4_COMPONENT_MASK_Y);
   sp_store_mem(&p, false, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 1,
                D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   sp_store_mem(&p, true, D3D11_SB_OPERAND_TYPE_THREAD_GROUP_SHARED_MEMORY, 0,
                D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_finish(&p);
   tokens = test_translate(p.code, NULL, NULL);
   CHECK(tokens != NULL, "cs_glc_stores: translation failed (%s)",
         dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
   c = count_mem_insns(tokens, TGSI_OPCODE_STORE, TGSI_FILE_IMAGE, 0);
   CHECK(c.count == 2 && c.coherent == 2,
         "cs_glc_stores: u0 stores %u, coherent %u, want 2/2", c.count, c.coherent);
   c = count_mem_insns(tokens, TGSI_OPCODE_STORE, TGSI_FILE_IMAGE, 1);
   CHECK(c.count == 1 && c.coherent == 0,
         "cs_glc_stores: u1 stores %u, coherent %u, want 1/0", c.count, c.coherent);
   c = count_mem_insns(tokens, TGSI_OPCODE_STORE, TGSI_FILE_MEMORY, ~0u);
   CHECK(c.count == 4 && c.coherent == 0,
         "cs_glc_stores: g0 stores %u, coherent %u, want 4/0", c.count, c.coherent);
   fprintf(stdout, "cs_glc_stores: u0 coherent, u1 plain, g0 4 stores\n");
   FREE((void *)tokens);
   run_chain("cs_glc_stores", p.code, &r);
   CHECK(!r.xlate_failed && r.nir_done && !r.nir_failed,
         "cs_glc_stores: chain failed (%s)", r.fail_reason ? r.fail_reason : "?");

   /* 像素阶段的 UAV 一律按 globally coherent：没有 glc 标志也带。 */
   uav_prog_begin(&p, D3D10_SB_PIXEL_SHADER);
   sp_dcl_temps(&p, 1);
   uav_dcl_raw(&p, 1, false);
   sp_store_mem(&p, false, D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW, 1,
                D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   sp_finish(&p);
   tokens = test_translate(p.code, NULL, NULL);
   CHECK(tokens != NULL, "ps_uav_coherent: translation failed (%s)",
         dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
   c = count_mem_insns(tokens, TGSI_OPCODE_STORE, TGSI_FILE_IMAGE, 1);
   CHECK(c.count == 1 && c.coherent == 1,
         "ps_uav_coherent: u1 stores %u, coherent %u, want 1/1", c.count,
         c.coherent);
   fprintf(stdout, "ps_uav_coherent: stores=%u coherent=%u\n", c.count,
           c.coherent);
   FREE((void *)tokens);
}

static const char *
scope_name(unsigned scope)
{
   switch (scope) {
   case SCOPE_NONE: return "none";
   case SCOPE_SUBGROUP: return "subgroup";
   case SCOPE_WORKGROUP: return "workgroup";
   case SCOPE_DEVICE: return "device";
   default: return "?";
   }
}

static void
run_cs_tests(void)
{
   static const unsigned sync_bit[4] = {
      D3D11_SB_SYNC_THREADS_IN_GROUP,
      D3D11_SB_SYNC_THREAD_GROUP_SHARED_MEMORY,
      D3D11_SB_SYNC_UNORDERED_ACCESS_VIEW_MEMORY_GROUP,
      D3D11_SB_SYNC_UNORDERED_ACCESS_VIEW_MEMORY_GLOBAL,
   };
   struct cs_prog p;
   struct chain_result r;
   struct sample_probe probe;
   const struct sm5_corpus_shader *s;

   /* 线程编号与线程组大小：四个编号都读一次，进 NIR 的系统值是
    * load_local_invocation_id（vThreadIDInGroup）与 load_workgroup_id
    * （vThreadGroupID）；另外两个由它们算出来。 */
   gen_cs_thread_ids(&p);
   run_chain("cs_thread_ids_stream", p.code, &r);
   CHECK(!r.xlate_failed, "cs_thread_ids_stream: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir_done && !r.nir_failed, "cs_thread_ids_stream: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir.workgroup_size[0] == 8 && r.nir.workgroup_size[1] == 4 &&
         r.nir.workgroup_size[2] == 2,
         "cs_thread_ids_stream: workgroup_size %ux%ux%u, want 8x4x2",
         r.nir.workgroup_size[0], r.nir.workgroup_size[1],
         r.nir.workgroup_size[2]);
   CHECK(!r.nir.workgroup_size_variable,
         "cs_thread_ids_stream: workgroup size became variable");
   CHECK(r.nir.local_invocation_id > 0,
         "cs_thread_ids_stream: no load_local_invocation_id in NIR");
   CHECK(r.nir.workgroup_id > 0,
         "cs_thread_ids_stream: no load_workgroup_id in NIR");
   CHECK(r.nir.barriers == 1 && r.nir.barrier_exec == 1,
         "cs_thread_ids_stream: barriers=%u exec=%u, want 1/1",
         r.nir.barriers, r.nir.barrier_exec);
   CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
         "cs_thread_ids_stream: panfrost compile failed (bytes=%u)", r.pan.bytes);
   fprintf(stdout, "cs-thread-ids: group=%ux%ux%u local_id=%u group_id=%u "
                   "barriers=%u pan=%s bytes=%u\n",
           r.nir.workgroup_size[0], r.nir.workgroup_size[1],
           r.nir.workgroup_size[2], r.nir.local_invocation_id,
           r.nir.workgroup_id, r.nir.barriers, r.pan_ok ? "ok" : "FAIL",
           r.pan.bytes);

   /* cs_thread_ids 的语料版本：四类线程编号的算式落在 NIR 的 imul / iadd 上。
    * SV_DispatchThreadID = SV_GroupID * (8,4,2) + SV_GroupThreadID，是一条
    * 向量 imul 加一条向量 iadd；SV_GroupIndex = x + y*8 + z*32，是两条标量
    * imul 与两条 iadd。store_structured u0.xyzw 的写掩码拆成 4 条图像写入，
    * 每条只写一个 32 位字。 */
   s = find_shader("cs_thread_ids");
   CHECK(s != NULL, "cs_thread_ids: corpus entry not found");
   if (s) {
      probe_nir("cs_thread_ids", s->code, &probe);
      CHECK(probe.imul_group_842 == 1,
            "cs_thread_ids: imul by (8,4,2) = %u, want 1",
            probe.imul_group_842);
      CHECK(probe.ishl_by_3 == 1 && probe.ishl_by_5 == 1,
            "cs_thread_ids: ishl by 3/5 = %u/%u, want 1/1 (y*8, z*32)",
            probe.ishl_by_3, probe.ishl_by_5);
      CHECK(probe.ishl_by_4 == 1,
            "cs_thread_ids: ishl by 4 = %u, want 1 (store index*16)",
            probe.ishl_by_4);
      CHECK(probe.iadd_count >= 4,
            "cs_thread_ids: iadd=%u, want at least 4 (dispatch id, flat index, "
            "store address)", probe.iadd_count);
      CHECK(probe.image_stores == 4,
            "cs_thread_ids: image_store=%u, want 4", probe.image_stores);
      for (unsigned i = 0; i < probe.image_stores && i < 8; i++) {
         CHECK(probe.image_store_slot[i] == 0,
               "cs_thread_ids: store %u slot %u, want 0", i,
               probe.image_store_slot[i]);
         CHECK(probe.image_store_format[i] == PIPE_FORMAT_R32_UINT,
               "cs_thread_ids: store %u format %u, want R32_UINT", i,
               probe.image_store_format[i]);
         CHECK(probe.image_store_dim[i] == GLSL_SAMPLER_DIM_BUF,
               "cs_thread_ids: store %u dim %u, want buffer", i,
               probe.image_store_dim[i]);
         CHECK(probe.image_store_comps[i] == 1,
               "cs_thread_ids: store %u components %u, want 1 (one word)", i,
               probe.image_store_comps[i]);
      }
      run_chain("cs_thread_ids", s->code, &r);
      CHECK(!r.xlate_failed, "cs_thread_ids: translation failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
            "cs_thread_ids: panfrost compile failed (bytes=%u)", r.pan.bytes);
      fprintf(stdout, "cs-thread-ids corpus: imul842=%u ishl3/5=%u/%u ishl4=%u "
                      "iadd=%u ishl=%u image_store=%u pan=%s bytes=%u\n",
              probe.imul_group_842, probe.ishl_by_3, probe.ishl_by_5,
              probe.ishl_by_4, probe.iadd_count, probe.ishl_count,
              probe.image_stores, r.pan_ok ? "ok" : "FAIL", r.pan.bytes);
   }

   /* 第一次读 vThreadID 与 vThreadIDInGroupFlattened 在 if 的一支里、块外
    * 再读：两个算式在程序顶层、第一条 UIF 之前发出，块外读到的是同一个
    * 已写过的寄存器（改前算式落在 if 里，块外读到没写过的寄存器）。 */
   cs_begin(&p);
   cs_dcl_input(&p, D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID,
                D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   cs_dcl_input(&p, D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID_IN_GROUP_FLATTENED,
                D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   cs_dcl_temps(&p, 2);
   cs_dcl_thread_group(&p, 8, 4, 2);
   cs_if_nz(&p, 0, D3D10_SB_4_COMPONENT_X);
   cs_mov_id(&p, 1, D3D10_SB_OPERAND_4_COMPONENT_MASK_X,
             D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID, D3D10_SB_4_COMPONENT_X);
   cs_mov_id(&p, 1, D3D10_SB_OPERAND_4_COMPONENT_MASK_Y,
             D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID_IN_GROUP_FLATTENED,
             D3D10_SB_4_COMPONENT_X);
   cs_endif(&p);
   cs_mov_id(&p, 1, D3D10_SB_OPERAND_4_COMPONENT_MASK_Z,
             D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID, D3D10_SB_4_COMPONENT_X);
   cs_mov_id(&p, 1, D3D10_SB_OPERAND_4_COMPONENT_MASK_W,
             D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID_IN_GROUP_FLATTENED,
             D3D10_SB_4_COMPONENT_X);
   cs_ret(&p);
   cs_end(&p);
   {
      const struct tgsi_token *tokens = test_translate(p.code, NULL, NULL);
      struct tgsi_parse_context ctx;
      unsigned n = 0, first_uif = ~0u, last_umul = ~0u, umuls = 0;

      CHECK(tokens != NULL, "cs_ids_in_branch: translation failed (%s)",
            dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
      if (tokens && tgsi_parse_init(&ctx, tokens) == TGSI_PARSE_OK) {
         while (!tgsi_parse_end_of_tokens(&ctx)) {
            unsigned op;

            tgsi_parse_token(&ctx);
            if (ctx.FullToken.Token.Type != TGSI_TOKEN_TYPE_INSTRUCTION)
               continue;
            op = ctx.FullToken.FullInstruction.Instruction.Opcode;
            if (op == TGSI_OPCODE_UIF && first_uif == ~0u)
               first_uif = n;
            if (op == TGSI_OPCODE_UMUL) {
               last_umul = n;
               umuls++;
            }
            n++;
         }
         tgsi_parse_free(&ctx);
      }
      /* vThreadID 一条向量 UMUL，vThreadIDInGroupFlattened 两条标量 UMUL。 */
      CHECK(umuls == 3, "cs_ids_in_branch: %u UMUL, want 3 (one per id formula "
            "term, emitted once)", umuls);
      CHECK(first_uif != ~0u && last_umul < first_uif,
            "cs_ids_in_branch: last UMUL at %u, first UIF at %u: the id formulas "
            "must precede the branch", last_umul, first_uif);
      fprintf(stdout, "cs_ids_in_branch: umul=%u last_umul=%u first_uif=%u\n",
              umuls, last_umul, first_uif);
      if (tokens)
         FREE((void *)tokens);
   }
   run_chain("cs_ids_in_branch", p.code, &r);
   CHECK(!r.xlate_failed && r.nir_done && !r.nir_failed,
         "cs_ids_in_branch: chain failed (%s)", r.fail_reason ? r.fail_reason : "?");

   /* 读 vThreadID 却没有 dcl_input：没有顶层算式可读，回错。 */
   cs_begin(&p);
   cs_dcl_temps(&p, 1);
   cs_dcl_thread_group(&p, 8, 1, 1);
   cs_mov_id(&p, 0, D3D10_SB_OPERAND_4_COMPONENT_MASK_X,
             D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID, D3D10_SB_4_COMPONENT_X);
   cs_ret(&p);
   cs_end(&p);
   run_chain("cs_id_undeclared", p.code, &r);
   CHECK(r.xlate_failed, "cs_id_undeclared: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "without dcl_input vThreadID"),
         "cs_id_undeclared: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject cs_id_undeclared: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* 1024x1x1：nir->info.workgroup_size 与 cs_numthreads1024 的声明同值。 */
   gen_cs_thread_group_1024(&p);
   run_chain("cs_thread_group_1024", p.code, &r);
   CHECK(!r.xlate_failed, "cs_thread_group_1024: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(!r.nir_failed, "cs_thread_group_1024: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir.workgroup_size[0] == 1024 && r.nir.workgroup_size[1] == 1 &&
         r.nir.workgroup_size[2] == 1,
         "cs_thread_group_1024: workgroup_size %ux%ux%u, want 1024x1x1",
         r.nir.workgroup_size[0], r.nir.workgroup_size[1],
         r.nir.workgroup_size[2]);
   CHECK(!r.nir.workgroup_size_variable,
         "cs_thread_group_1024: workgroup size became variable");
   CHECK(r.nir.local_invocation_id > 0,
         "cs_thread_group_1024: no load_local_invocation_id in NIR");
   CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
         "cs_thread_group_1024: panfrost compile failed (bytes=%u)", r.pan.bytes);
   fprintf(stdout, "cs-thread-group: group=%ux%ux%u local_id=%u pan=%s bytes=%u\n",
           r.nir.workgroup_size[0], r.nir.workgroup_size[1],
           r.nir.workgroup_size[2], r.nir.local_invocation_id,
           r.pan_ok ? "ok" : "FAIL", r.pan.bytes);

   /* cs_numthreads1024 的语料版本：workgroup_size 是 1024x1x1，store_structured
    * u0.x 拆成 1 条图像写入。 */
   s = find_shader("cs_numthreads1024");
   CHECK(s != NULL, "cs_numthreads1024: corpus entry not found");
   if (s) {
      probe_nir("cs_numthreads1024", s->code, &probe);
      run_chain("cs_numthreads1024", s->code, &r);
      CHECK(!r.xlate_failed, "cs_numthreads1024: translation failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.nir.workgroup_size[0] == 1024 && r.nir.workgroup_size[1] == 1 &&
            r.nir.workgroup_size[2] == 1,
            "cs_numthreads1024: workgroup_size %ux%ux%u, want 1024x1x1",
            r.nir.workgroup_size[0], r.nir.workgroup_size[1],
            r.nir.workgroup_size[2]);
      CHECK(probe.image_stores == 1 && probe.image_store_comps[0] == 1,
            "cs_numthreads1024: image_store=%u comps=%u, want 1/1",
            probe.image_stores, probe.image_store_comps[0]);
      CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
            "cs_numthreads1024: panfrost compile failed (bytes=%u)", r.pan.bytes);
      fprintf(stdout, "cs-numthreads1024 corpus: group=%ux%ux%u image_store=%u "
                      "comps=%u pan=%s bytes=%u\n",
              r.nir.workgroup_size[0], r.nir.workgroup_size[1],
              r.nir.workgroup_size[2], probe.image_stores,
              probe.image_store_comps[0], r.pan_ok ? "ok" : "FAIL", r.pan.bytes);
   }

   /* cs_groupshared 与 cs_tgsm_32k：g# 的写入走 store_shared，写回 u0 的是
    * 图像写入。语料整链通过后，两条路径都覆盖到了。 */
   {
      static const char *const names[2] = { "cs_groupshared", "cs_tgsm_32k" };

      for (unsigned i = 0; i < 2; i++) {
         s = find_shader(names[i]);
         CHECK(s != NULL, "%s: corpus entry not found", names[i]);
         if (!s)
            continue;
         probe_nir(names[i], s->code, &probe);
         CHECK(probe.tgsm_stores == 1 && probe.image_stores == 1,
               "%s: store_shared=%u image_store=%u, want 1/1", names[i],
               probe.tgsm_stores, probe.image_stores);
         run_chain(names[i], s->code, &r);
         CHECK(!r.xlate_failed, "%s: translation failed (%s)", names[i],
               r.fail_reason ? r.fail_reason : "?");
         CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
               "%s: panfrost compile failed (bytes=%u)", names[i], r.pan.bytes);
         fprintf(stdout, "%s: store_shared=%u image_store=%u shared=%u pan=%s "
                         "bytes=%u\n",
                 names[i], probe.tgsm_stores, probe.image_stores,
                 r.nir.shared_size, r.pan_ok ? "ok" : "FAIL", r.pan.bytes);
      }
   }

   /* sync 的 16 种标志组合。t、g、u、s 分别是 0x0800、0x1000、0x2000、0x4000。 */
   for (unsigned mask = 0; mask < 16; mask++) {
      const bool has_t = mask & 1, has_g = mask & 2;
      const bool has_u = mask & 4, has_s = mask & 8;
      const unsigned flags = (has_t ? sync_bit[0] : 0) |
                             (has_g ? sync_bit[1] : 0) |
                             (has_u ? sync_bit[2] : 0) |
                             (has_s ? sync_bit[3] : 0);
      const unsigned want_barriers = flags ? 1 : 0;
      /* 只有 _t 是线程组同步；_g 只是 g# 的内存栅栏，不带执行范围。 */
      const unsigned want_exec = has_t ? 1 : 0;
      const unsigned want_shared = has_g ? 1 : 0;
      const unsigned want_global = (has_u || has_s) ? 1 : 0;
      const unsigned want_scope = (has_u || has_s) ? SCOPE_DEVICE :
                                  has_g ? SCOPE_WORKGROUP : SCOPE_NONE;
      char name[32];

      snprintf(name, sizeof name, "cs_sync_%u%u%u%u", has_t, has_g, has_u, has_s);
      gen_cs_sync(&p, flags);
      run_chain(name, p.code, &r);

      CHECK(!r.xlate_failed, "%s: translation failed (%s)", name,
            r.fail_reason ? r.fail_reason : "?");
      CHECK(!r.nir_failed, "%s: tgsi_to_nir failed (%s)", name,
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.nir.barriers == want_barriers, "%s: barriers=%u, want %u",
            name, r.nir.barriers, want_barriers);
      CHECK(r.nir.barrier_exec == want_exec, "%s: exec barriers=%u, want %u",
            name, r.nir.barrier_exec, want_exec);
      CHECK(r.nir.barrier_shared == want_shared, "%s: shared barriers=%u, want %u",
            name, r.nir.barrier_shared, want_shared);
      CHECK(r.nir.barrier_global == want_global, "%s: global barriers=%u, want %u",
            name, r.nir.barrier_global, want_global);
      CHECK(r.nir.barrier_mem_scope == want_scope,
            "%s: memory scope %s, want %s", name,
            scope_name(r.nir.barrier_mem_scope), scope_name(want_scope));
      if (flags) {
         CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
               "%s: panfrost compile failed (bytes=%u)", name, r.pan.bytes);
      }
      fprintf(stdout, "sync 0x%04x t=%u g=%u u=%u s=%u -> barriers=%u exec=%u "
                      "shared=%u global=%u scope=%s pan=%s bytes=%u\n",
              flags, has_t, has_g, has_u, has_s, r.nir.barriers,
              r.nir.barrier_exec, r.nir.barrier_shared, r.nir.barrier_global,
              scope_name(r.nir.barrier_mem_scope),
              /* 没有标志位时 D3D 规定这条指令不起作用，程序里没有别的代码，
               * panfrost 编出 0 字节；不算失败。 */
              flags ? (r.pan_ok ? "ok" : "FAIL") :
                      (r.pan.bytes ? (r.pan_ok ? "ok" : "FAIL") : "empty"),
              r.pan.bytes);
   }

   /* 边界：线程组超过 D3D 的上限、读线程编号却没有声明线程组、
    * 计算阶段里出现别的输入操作数类型，都回错并写原因。 */
   cs_begin(&p);
   cs_dcl_thread_group(&p, 2048, 1, 1);
   cs_ret(&p);
   cs_end(&p);
   run_chain("cs_group_too_large", p.code, &r);
   CHECK(r.xlate_failed, "cs_group_too_large: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "2048 x 1 x 1"),
         "cs_group_too_large: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   CHECK(r.fail_reason && strstr(r.fail_reason, "1024"),
         "cs_group_too_large: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject cs_group_too_large: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   cs_begin(&p);
   cs_dcl_thread_group(&p, 8, 8, 32);   /* 每维都不超 1024，总数 2048 超了。 */
   cs_ret(&p);
   cs_end(&p);
   run_chain("cs_group_total_too_large", p.code, &r);
   CHECK(r.xlate_failed, "cs_group_total_too_large: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "8 x 8 x 32"),
         "cs_group_total_too_large: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject cs_group_total_too_large: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   cs_begin(&p);
   cs_dcl_input(&p, D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID,
                D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   cs_dcl_temps(&p, 1);
   cs_mov_id(&p, 0, D3D10_SB_OPERAND_4_COMPONENT_MASK_X,
             D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID, D3D10_SB_4_COMPONENT_X);
   cs_ret(&p);
   cs_end(&p);
   run_chain("cs_id_without_group", p.code, &r);
   CHECK(r.xlate_failed, "cs_id_without_group: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "read before dcl_thread_group"),
         "cs_id_without_group: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject cs_id_without_group: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   cs_begin(&p);
   cs_dcl_input(&p, D3D10_SB_OPERAND_TYPE_INPUT,
                D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   cs_dcl_thread_group(&p, 1, 1, 1);
   cs_ret(&p);
   cs_end(&p);
   run_chain("cs_bad_input_type", p.code, &r);
   CHECK(r.xlate_failed, "cs_bad_input_type: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "operand type 1"),
         "cs_bad_input_type: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject cs_bad_input_type: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* 线程编号的源操作数带下标：vw 原本断言，现在回错。要有 dcl_thread_group：
    * vThreadID 的算式在第一条非声明指令之前发，缺线程组大小时先在那里回错，
    * 走不到源操作数的下标检查。 */
   cs_begin(&p);
   cs_dcl_input(&p, D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID,
                D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   cs_dcl_thread_group(&p, 1, 1, 1);
   cs_dcl_temps(&p, 1);
   cs_put(&p, test_insn_token(D3D10_SB_OPCODE_MOV, 5));
   cs_put(&p, test_dst_mask(D3D10_SB_OPERAND_TYPE_TEMP,
                            D3D10_SB_OPERAND_4_COMPONENT_MASK_X));
   cs_put(&p, 0);
   cs_put(&p, ENCODE_D3D10_SB_OPERAND_TYPE(
                   D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID) |
                ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                   D3D10_SB_OPERAND_4_COMPONENT) |
                ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                   D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
                ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(
                   D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X,
                   D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X) |
                ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                   D3D10_SB_OPERAND_INDEX_1D) |
                ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                   0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   cs_put(&p, 0);
   cs_ret(&p);
   cs_end(&p);
   run_chain("cs_id_indexed", p.code, &r);
   CHECK(r.xlate_failed, "cs_id_indexed: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "index dimension 1"),
          "cs_id_indexed: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject cs_id_indexed: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* sync 与 dcl_thread_group 只在计算阶段放行：ps_5_0 带它们回错，
    * 原因写操作码编号与阶段，不中止进程。 */
   {
      struct test_stream s;

      test_stream_init(&s, 2);
      s.code[2] = ENCODE_D3D10_SB_OPCODE_TYPE(DX10_SM5_OPCODE_SYNC) |
                  ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(1) |
                  ENCODE_D3D11_SB_SYNC_FLAGS(
                     D3D11_SB_SYNC_THREADS_IN_GROUP);
      s.code[3] = test_insn_token(D3D10_SB_OPCODE_RET, 1);
      run_chain("ps_sync_reject", s.code, &r);
      CHECK(r.xlate_failed, "ps_sync_reject: translation did not fail");
      CHECK(r.fail_reason && strstr(r.fail_reason, "SYNC (190)"),
             "ps_sync_reject: reason \"%s\"",
             r.fail_reason ? r.fail_reason : "?");
      CHECK(r.fail_reason && strstr(r.fail_reason, "pixel"),
             "ps_sync_reject: reason \"%s\"",
             r.fail_reason ? r.fail_reason : "?");
      fprintf(stdout, "reject ps_sync_reject: %s\n",
              r.fail_reason ? r.fail_reason : "?");

      /* 图形阶段只允许 sync_uglobal：ps 与 vs 带它正常翻，NIR 里是设备范围、
       * 没有执行范围的内存屏障；带 _ugroup 时回错，原因写标志值。 */
      {
         static const D3D10_SB_TOKENIZED_PROGRAM_TYPE stages[2] = {
            D3D10_SB_PIXEL_SHADER, D3D10_SB_VERTEX_SHADER };

         for (unsigned i = 0; i < 2; i++) {
            const char *name = i ? "vs_sync_uglobal" : "ps_sync_uglobal";

            test_stream_init(&s, 2);
            s.code[0] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
               stages[i], 5, 0);
            s.code[2] = ENCODE_D3D10_SB_OPCODE_TYPE(DX10_SM5_OPCODE_SYNC) |
                        ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(1) |
                        ENCODE_D3D11_SB_SYNC_FLAGS(
                           D3D11_SB_SYNC_UNORDERED_ACCESS_VIEW_MEMORY_GLOBAL);
            s.code[3] = test_insn_token(D3D10_SB_OPCODE_RET, 1);
            run_chain(name, s.code, &r);
            CHECK(!r.xlate_failed, "%s: translation failed (%s)", name,
                  r.fail_reason ? r.fail_reason : "?");
            CHECK(r.nir.barriers == 1 && r.nir.barrier_exec == 0 &&
                  r.nir.barrier_global == 1 &&
                  r.nir.barrier_mem_scope == SCOPE_DEVICE,
                  "%s: barriers=%u exec=%u global=%u scope %s, want 1/0/1/device",
                  name, r.nir.barriers, r.nir.barrier_exec,
                  r.nir.barrier_global, scope_name(r.nir.barrier_mem_scope));
            fprintf(stdout, "%s: barriers=%u exec=%u scope=%s\n", name,
                    r.nir.barriers, r.nir.barrier_exec,
                    scope_name(r.nir.barrier_mem_scope));
         }

         test_stream_init(&s, 2);
         s.code[2] = ENCODE_D3D10_SB_OPCODE_TYPE(DX10_SM5_OPCODE_SYNC) |
                     ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(1) |
                     ENCODE_D3D11_SB_SYNC_FLAGS(
                        D3D11_SB_SYNC_UNORDERED_ACCESS_VIEW_MEMORY_GROUP);
         s.code[3] = test_insn_token(D3D10_SB_OPCODE_RET, 1);
         run_chain("ps_sync_ugroup_reject", s.code, &r);
         CHECK(r.xlate_failed, "ps_sync_ugroup_reject: translation did not fail");
         CHECK(r.fail_reason && strstr(r.fail_reason, "flags 0x2000") &&
               strstr(r.fail_reason, "pixel"),
               "ps_sync_ugroup_reject: reason \"%s\"",
               r.fail_reason ? r.fail_reason : "?");
         fprintf(stdout, "reject ps_sync_ugroup_reject: %s\n",
                 r.fail_reason ? r.fail_reason : "?");
      }

      test_stream_init(&s, 5);
      s.code[2] = test_insn_token(DX10_SM5_OPCODE_DCL_THREAD_GROUP, 4);
      s.code[3] = 1;
      s.code[4] = 1;
      s.code[5] = 1;
      s.code[6] = test_insn_token(D3D10_SB_OPCODE_RET, 1);
      run_chain("ps_thread_group_reject", s.code, &r);
      CHECK(r.xlate_failed, "ps_thread_group_reject: translation did not fail");
      CHECK(r.fail_reason && strstr(r.fail_reason, "DCL_THREAD_GROUP (155)"),
             "ps_thread_group_reject: reason \"%s\"",
             r.fail_reason ? r.fail_reason : "?");
      CHECK(r.fail_reason && strstr(r.fail_reason, "pixel"),
             "ps_thread_group_reject: reason \"%s\"",
             r.fail_reason ? r.fail_reason : "?");
      fprintf(stdout, "reject ps_thread_group_reject: %s\n",
              r.fail_reason ? r.fail_reason : "?");
   }

   fprintf(stdout, "compute stage: thread ids, 1024x1x1 group, 16 sync flag "
                   "combinations, 5 rejection cases\n");

   run_cs_tgsm_tests();
}

/* -------------------------------------------------------------------------
 * 语料解析到末尾：只解析，不翻译。
 *
 * 第二批语料里有几类操作码在解析层按计划回错（外壳、域、几何着色器的流与
 * 实例数、接口与子程序，见 ShaderParse.c 的 OP5R 条目）。因此判据分两种：
 * 解析原因为空的算干净解析；原因非空的必须是期望表里按计划非通过的那条，
 * 且原因写明不认识的指令。没登记的新解析错误照样失败。
 * ------------------------------------------------------------------------- */

static void
run_parse_only_tests(void)
{
   unsigned parsed = 0;
   unsigned planned = 0;

   for (unsigned i = 0; i < SM5_CORPUS_COUNT; i++) {
      const struct sm5_corpus_shader *e = &sm5_corpus[i];
      struct Shader_parser parser;
      struct Shader_opcode opcode;
      unsigned instructions = 0;
      const char *err;

      Shader_parse_init(&parser, e->code);
      CHECK(parser.header.size == e->ndw,
            "%s: header size %u, %u words", e->name, parser.header.size, e->ndw);

      while (Shader_parse_opcode(&parser, &opcode)) {
         ++instructions;
         Shader_opcode_free(&opcode);
      }

      err = Shader_parse_error(&parser);
      fprintf(stdout, "parse %s: %u instructions, error=\"%s\"\n",
              e->name, instructions, err);

      if (parser.curr != e->code + parser.header.size) {
         fprintf(stderr, "FAIL parse %s: stopped at word %u of %u, error \"%s\"\n",
                 e->name, (unsigned)(parser.curr - e->code),
                 parser.header.size, err);
         ++g_failures;
         continue;
      }

      if (!err[0]) {
         ++parsed;
         continue;
      }

      const struct corpus_expectation *want = find_expectation(e->name);

      if (!want || want->expect == CORPUS_PASS) {
         fprintf(stderr, "FAIL parse %s: unexpected error \"%s\"\n",
                 e->name, err);
         ++g_failures;
      } else if (!strstr(err, "unsupported opcode")) {
         fprintf(stderr, "FAIL parse %s: planned non-pass but the error does "
                 "not name the opcode: \"%s\"\n", e->name, err);
         ++g_failures;
      } else {
         ++planned;
      }
   }

   fprintf(stdout, "corpus parse to end: %u clean, %u planned parse reject "
           "of %u\n", parsed, planned, (unsigned)SM5_CORPUS_COUNT);
   CHECK(parsed + planned == SM5_CORPUS_COUNT,
         "only %u of %u corpus shaders parsed to the end", parsed + planned,
         (unsigned)SM5_CORPUS_COUNT);
}

/* -------------------------------------------------------------------------
 * 整链。
 * ------------------------------------------------------------------------- */

/* 子进程：运行一条语料，把分类与原因写成一行 CORPUS-RESULT。中止时这一行
 * 写不出来，断言消息留在日志里（main 已把 stderr 重定向过去）。 */
static int
run_corpus_child(const char *name, const char *log_path)
{
   const struct sm5_corpus_shader *e;
   struct chain_result r;
   const char *kind;
   const char *reason = "";
   char soft_reason[96];

   if (log_path) {
      (void)freopen(log_path, "w", stdout);
      (void)freopen(log_path, "a", stderr);
   }
   setvbuf(stdout, NULL, _IONBF, 0);

   e = find_shader(name);
   if (!e) {
      fprintf(stdout, "CORPUS-RESULT %s miss no such shader\n", name);
      return 0;
   }

   glsl_type_singleton_init_or_ref();
   init_screen();

   run_chain(e->name, e->code, &r);

   if (r.xlate_failed || r.nir_failed) {
      kind = "reject";
      reason = r.fail_reason ? r.fail_reason : "";
   } else if (r.xlate_failure_lines) {
      /* 翻译返回成功却按不支持处理过某条指令：开发板上这会写出
       * "shader translation failure" 行，不算通过。 */
      kind = "fail";
      snprintf(soft_reason, sizeof(soft_reason),
               "translation logged %u shader translation failure line(s)",
               r.xlate_failure_lines);
      reason = soft_reason;
   } else if (r.pan_done && r.pan_ok && r.pan.bytes > 0 && g_failures == 0) {
      kind = "pass";
   } else {
      kind = "fail";
      reason = r.fail_reason ? r.fail_reason : "chain stopped before panfrost";
   }
   fprintf(stdout, "CORPUS-RESULT %s %s %s\n", e->name, kind, reason);

   glsl_type_singleton_decref();
   return 0;
}

static void
read_log(const char *path, char *buf, size_t size)
{
   FILE *f = fopen(path, "rb");

   buf[0] = '\0';
   if (!f)
      return;
   size_t n = fread(buf, 1, size - 1, f);
   fclose(f);
   buf[n] = '\0';
}

/* 从子进程日志里取分类与原因。 */
static void
classify_log(const char *log, int exit_code, struct corpus_result *res)
{
   const char *p = strstr(log, "CORPUS-RESULT ");

   if (p) {
      const char *name = p + strlen("CORPUS-RESULT ");
      const char *kind = strchr(name, ' ');
      const char *reason = kind ? strchr(kind + 1, ' ') : NULL;

      if (kind && reason) {
         char kindbuf[16];
         size_t kn = (size_t)(reason - (kind + 1));
         size_t rn;
         const char *end;

         if (kn >= sizeof(kindbuf))
            kn = sizeof(kindbuf) - 1;
         memcpy(kindbuf, kind + 1, kn);
         kindbuf[kn] = '\0';

         reason++;
         end = strchr(reason, '\n');
         rn = end ? (size_t)(end - reason) : strlen(reason);
         if (rn >= sizeof(res->reason))
            rn = sizeof(res->reason) - 1;
         memcpy(res->reason, reason, rn);
         res->reason[rn] = '\0';

         res->kind = !strcmp(kindbuf, "pass") ? "pass" :
                     !strcmp(kindbuf, "passto_nir") ? "passto_nir" :
                     !strcmp(kindbuf, "reject") ? "reject" : "fail";
         return;
      }
   }

   p = strstr(log, "Assertion failed: ");
   if (p) {
      const char *end = strchr(p, '\n');
      size_t n = end ? (size_t)(end - p) : strlen(p);

      if (n >= sizeof(res->reason))
         n = sizeof(res->reason) - 1;
      snprintf(res->reason, sizeof(res->reason), "%.*s", (int)n, p);
      res->kind = "abort";
      return;
   }

   res->kind = "crash";
   snprintf(res->reason, sizeof(res->reason), "no result line (child exit %d)", exit_code);
}

/* ---- 细分因子与补丁变量在 tgsi_to_nir 的落地 ---- */

/* 外壳与域着色器在这里直接建 TGSI 令牌，
 * 绕过字节码翻译，只测 NIR 落地。ureg 的令牌归 ureg 所有，所以先
 * tgsi_to_nir 再销毁。 */
static nir_shader *
tess_tgsi_to_nir(struct ureg_program *ureg)
{
   const struct tgsi_token *tokens;
   nir_shader *nir;

   tokens = ureg_finalize(ureg);
   if (!tokens) {
      ureg_destroy(ureg);
      return NULL;
   }
   nir = tgsi_to_nir(tokens, &g_screen, false);
   ureg_destroy(ureg);
   return nir;
}

static unsigned
float_bits(float f)
{
   unsigned u;

   memcpy(&u, &f, sizeof(u));
   return u;
}

static nir_variable *
find_io_var(nir_shader *nir, nir_variable_mode mode, unsigned location)
{
   nir_foreach_variable_with_modes(var, nir, mode) {
      if (var->data.location == location)
         return var;
   }
   return NULL;
}

/* 直接落在该输出变量上的 store_deref：记下每个 store 的数组下标（没有数组
 * 下标时 -1）与存进去的常量位形（不是常量时 ~0u）。 */
static unsigned
collect_var_stores(nir_shader *nir, nir_variable *var, int *indices,
                   unsigned *bits, unsigned max)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic != nir_intrinsic_store_deref ||
                nir_intrinsic_get_var(intr, 0) != var)
               continue;
            if (count >= max)
               continue;

            nir_deref_instr *d = nir_src_as_deref(intr->src[0]);

            indices[count] = -1;
            for (nir_deref_instr *p = d; p; p = nir_deref_instr_parent(p)) {
               if (p->deref_type == nir_deref_type_array &&
                   nir_src_is_const(p->arr.index))
                  indices[count] = (int)nir_src_as_uint(p->arr.index);
            }

            if (!nir_src_is_const(intr->src[1]) ||
                intr->src[1].ssa->num_components != 1) {
               bits[count] = ~0u;
            } else {
               bits[count] = nir_src_comp_as_uint(intr->src[1], 0);
            }
            count++;
         }
      }
   }
   return count;
}

static unsigned
count_var_intrinsic(nir_shader *nir, nir_variable *var,
                    nir_intrinsic_op op)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic == op && nir_intrinsic_get_var(intr, 0) == var)
               count++;
         }
      }
   }
   return count;
}

static unsigned
count_alu_op(nir_shader *nir, nir_op op)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_alu &&
                nir_instr_as_alu(instr)->op == op)
               count++;
         }
      }
   }
   return count;
}

static unsigned
count_intrinsic(nir_shader *nir, nir_intrinsic_op op)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == op)
               count++;
         }
      }
   }
   return count;
}

/* 一个外壳着色器，写外因子或内因子；核变量形状、直接落地的分量值与上限、
 * 取 2 的幂。max_factor <= 0 表示不写 TCS_TESS_FACTOR_MAX 属性。 */
static void
check_tess_factor_values(const char *name, bool inner, bool pow2,
                         float max_factor, const float *values,
                         const float *want, unsigned ncomp)
{
   const unsigned mask = ncomp == 2 ? TGSI_WRITEMASK_XY :
                         ncomp == 1 ? TGSI_WRITEMASK_X :
                                      TGSI_WRITEMASK_XYZW;
   const enum tgsi_semantic semantic =
      inner ? TGSI_SEMANTIC_TESSINNER : TGSI_SEMANTIC_TESSOUTER;
   const unsigned location =
      inner ? VARYING_SLOT_TESS_LEVEL_INNER : VARYING_SLOT_TESS_LEVEL_OUTER;
   struct ureg_program *ureg = ureg_create(MESA_SHADER_TESS_CTRL);
   nir_shader *nir;
   nir_variable *var;
   int indices[4];
   unsigned bits[4];
   unsigned count;

   ureg_property(ureg, TGSI_PROPERTY_TCS_VERTICES_OUT, 2);
   if (max_factor > 0.0f) {
      ureg_property(ureg, TGSI_PROPERTY_TCS_TESS_FACTOR_MAX,
                    float_bits(max_factor));
   }
   if (pow2)
      ureg_property(ureg, TGSI_PROPERTY_TCS_TESS_FACTOR_ROUND_TO_POW2, 1);

   struct ureg_dst out =
      ureg_DECL_output_masked(ureg, semantic, 0, mask, 0, 1);

   ureg_MOV(ureg, ureg_writemask(out, mask),
            ureg_imm4f(ureg, values[0], values[1], values[2], values[3]));
   ureg_RET(ureg);

   nir = tess_tgsi_to_nir(ureg);
   CHECK(nir != NULL, "%s: tgsi_to_nir failed", name);
   if (!nir)
      return;
   nir_validate_shader(nir, "D11-SM5.T2 test: tess factor values");

   var = find_io_var(nir, nir_var_shader_out, location);
   CHECK(var != NULL, "%s: no output variable at location %u", name, location);
   if (var) {
      CHECK(glsl_type_is_array(var->type) &&
            glsl_get_length(var->type) == ncomp,
            "%s: output type is not a %u-element array", name, ncomp);
      CHECK(var->data.patch, "%s: tess factor output is not a patch variable",
            name);
      CHECK(var->data.compact, "%s: tess factor output is not compact", name);

      count = collect_var_stores(nir, var, indices, bits, 4);
      CHECK(count == ncomp, "%s: %u store(s) to the factor output, want %u",
            name, count, ncomp);
      for (unsigned i = 0; i < count && i < 4 && i < ncomp; i++) {
         CHECK(indices[i] == (int)i,
               "%s: store %u goes to array index %d, want %u",
               name, i, indices[i], i);
         CHECK(bits[i] == float_bits(want[i]),
               "%s: factor[%u] = 0x%08x, want 0x%08x", name, i, bits[i],
               float_bits(want[i]));
      }
   }

   CHECK(nir->info.tess.tcs_vertices_out == 2,
         "%s: tcs_vertices_out = %u, want 2", name,
         nir->info.tess.tcs_vertices_out);

   ralloc_free(nir);
}

/* 因子非常量时，上限与取 2 的幂要留在 NIR 里（不能被折叠掉）。因子取自
 * 外壳输入的第 0 个控制点，同时核控制点输入的数组声明。 */
static void
check_tess_factor_form(void)
{
   struct ureg_program *ureg = ureg_create(MESA_SHADER_TESS_CTRL);
   nir_shader *nir;
   nir_variable *in_var;
   nir_variable *out_var;
   int indices[4];
   unsigned bits[4];
   unsigned count;

   ureg_property(ureg, TGSI_PROPERTY_TCS_VERTICES_OUT, 2);
   ureg_property(ureg, TGSI_PROPERTY_TCS_TESS_FACTOR_MAX, float_bits(8.0f));
   ureg_property(ureg, TGSI_PROPERTY_TCS_TESS_FACTOR_ROUND_TO_POW2, 1);

   struct ureg_src in =
      ureg_DECL_input(ureg, TGSI_SEMANTIC_GENERIC, 0, 0, 1);
   struct ureg_dst out =
      ureg_DECL_output_masked(ureg, TGSI_SEMANTIC_TESSOUTER, 0,
                              TGSI_WRITEMASK_X, 0, 1);

   ureg_MOV(ureg, ureg_writemask(out, TGSI_WRITEMASK_X),
            ureg_scalar(ureg_src_dimension(in, 0), TGSI_SWIZZLE_X));
   ureg_RET(ureg);

   nir = tess_tgsi_to_nir(ureg);
   CHECK(nir != NULL, "tess_factor_form: tgsi_to_nir failed");
   if (!nir)
      return;
   nir_validate_shader(nir, "D11-SM5.T2 test: tess factor form");

   in_var = find_io_var(nir, nir_var_shader_in, VARYING_SLOT_VAR0);
   CHECK(in_var != NULL, "tess_factor_form: no control point input");
   if (in_var) {
      CHECK(glsl_type_is_array(in_var->type) &&
            glsl_get_length(in_var->type) == 32,
            "tess_factor_form: control point input is not a 32-element array");
      CHECK(!in_var->data.patch,
            "tess_factor_form: control point input marked as a patch variable");
      CHECK(count_var_intrinsic(nir, in_var, nir_intrinsic_load_deref) == 1,
            "tess_factor_form: %u control point load(s), want 1",
            count_var_intrinsic(nir, in_var, nir_intrinsic_load_deref));
   }

   out_var = find_io_var(nir, nir_var_shader_out,
                         VARYING_SLOT_TESS_LEVEL_OUTER);
   CHECK(out_var != NULL, "tess_factor_form: no tess factor output");
   if (out_var) {
      count = collect_var_stores(nir, out_var, indices, bits, 4);
      CHECK(count == 1, "tess_factor_form: %u factor store(s), want 1", count);
      CHECK(bits[0] == ~0u,
            "tess_factor_form: factor store was folded to a constant");
   }

   CHECK(count_alu_op(nir, nir_op_fmin) >= 1,
         "tess_factor_form: no fmin for the factor clamp");
   CHECK(count_alu_op(nir, nir_op_fmax) >= 1,
         "tess_factor_form: no fmax for the pow2 clamp");
   CHECK(count_alu_op(nir, nir_op_fexp2) == 1 &&
         count_alu_op(nir, nir_op_fceil) == 1 &&
         count_alu_op(nir, nir_op_flog2) == 1,
         "tess_factor_form: pow2 rounding is not exp2(ceil(log2(x)))");
   CHECK(count_alu_op(nir, nir_op_bcsel) >= 1,
         "tess_factor_form: non-positive factors are not forced to zero");

   ralloc_free(nir);
}

/* 外壳的控制点输出：NIR 变量是按输出控制点个数声明的数组，收尾时按调用号
 * 写自己那一份。 */
static void
check_tcs_control_point_output(void)
{
   struct ureg_program *ureg = ureg_create(MESA_SHADER_TESS_CTRL);
   nir_shader *nir;
   nir_variable *var;
   int indices[4];
   unsigned bits[4];
   unsigned count;

   ureg_property(ureg, TGSI_PROPERTY_TCS_VERTICES_OUT, 2);
   struct ureg_dst out =
      ureg_DECL_output_masked(ureg, TGSI_SEMANTIC_POSITION, 0,
                              TGSI_WRITEMASK_XYZW, 0, 1);
   ureg_MOV(ureg, out, ureg_imm4f(ureg, 1.0f, 2.0f, 3.0f, 4.0f));
   ureg_RET(ureg);

   nir = tess_tgsi_to_nir(ureg);
   CHECK(nir != NULL, "tcs_cp_output: tgsi_to_nir failed");
   if (!nir)
      return;
   nir_validate_shader(nir, "D11-SM5.T2 test: TCS control point output");

   var = find_io_var(nir, nir_var_shader_out, VARYING_SLOT_POS);
   CHECK(var != NULL, "tcs_cp_output: no position output");
   if (var) {
      CHECK(glsl_type_is_array(var->type) &&
            glsl_get_length(var->type) == 2,
            "tcs_cp_output: output is not a 2-element control point array");
      CHECK(!var->data.patch, "tcs_cp_output: control point output is a patch");

      count = collect_var_stores(nir, var, indices, bits, 4);
      CHECK(count == 1, "tcs_cp_output: %u store(s), want 1", count);
      /* 没有常量下标：变量下标是执行期算的调用号。 */
      CHECK(indices[0] == -1,
            "tcs_cp_output: store index is the constant %d, want the "
            "invocation id", indices[0]);
   }

   ralloc_free(nir);
}

/* 外壳的补丁常量输出直接落进输出变量，记进补丁输出的位图，且只写一次。 */
static void
check_patch_output(void)
{
   struct ureg_program *ureg = ureg_create(MESA_SHADER_TESS_CTRL);
   nir_shader *nir;
   nir_variable *var;
   int indices[4];
   unsigned bits[4];
   unsigned count;

   ureg_property(ureg, TGSI_PROPERTY_TCS_VERTICES_OUT, 2);
   struct ureg_dst out =
      ureg_DECL_output_masked(ureg, TGSI_SEMANTIC_PATCH, 3,
                              TGSI_WRITEMASK_XYZW, 0, 1);
   ureg_MOV(ureg, out, ureg_imm4f(ureg, 5.0f, 6.0f, 7.0f, 8.0f));
   ureg_RET(ureg);

   nir = tess_tgsi_to_nir(ureg);
   CHECK(nir != NULL, "patch_output: tgsi_to_nir failed");
   if (!nir)
      return;
   nir_validate_shader(nir, "D11-SM5.T2 test: patch output");

   var = find_io_var(nir, nir_var_shader_out, VARYING_SLOT_PATCH0 + 3);
   CHECK(var != NULL, "patch_output: no PATCH3 output");
   if (var) {
      CHECK(var->data.patch, "patch_output: PATCH3 is not a patch variable");
      CHECK(!var->data.compact,
            "patch_output: a vec4 patch constant must not be compact");
      CHECK(!glsl_type_is_array(var->type),
            "patch_output: a vec4 patch constant must not be an array");
      count = collect_var_stores(nir, var, indices, bits, 4);
      CHECK(count == 1, "patch_output: %u store(s), want 1", count);
   }
   CHECK(nir->info.patch_outputs_written & BITFIELD_BIT(3),
         "patch_output: PATCH3 missing from patch_outputs_written (0x%x)",
         nir->info.patch_outputs_written);

   ralloc_free(nir);
}

/* 域着色器读补丁常量、两个细分因子与域坐标：变量形状、打包还原与系统值。 */
static void
check_domain_inputs(void)
{
   struct ureg_program *ureg = ureg_create(MESA_SHADER_TESS_EVAL);
   nir_shader *nir;
   nir_variable *outer;
   nir_variable *inner;
   nir_variable *patch;
   struct ureg_dst out;

   ureg_property(ureg, TGSI_PROPERTY_TES_PRIM_MODE, MESA_PRIM_QUADS);
   ureg_property(ureg, TGSI_PROPERTY_TES_SPACING,
                 PIPE_TESS_SPACING_FRACTIONAL_ODD);
   ureg_property(ureg, TGSI_PROPERTY_TES_VERTEX_ORDER_CW, 1);
   ureg_property(ureg, TGSI_PROPERTY_TES_POINT_MODE, 1);

   struct ureg_src v_outer =
      ureg_DECL_input(ureg, TGSI_SEMANTIC_TESSOUTER, 0, 0, 1);
   struct ureg_src v_inner =
      ureg_DECL_input(ureg, TGSI_SEMANTIC_TESSINNER, 0, 0, 1);
   struct ureg_src v_patch =
      ureg_DECL_input(ureg, TGSI_SEMANTIC_PATCH, 3, 0, 1);
   struct ureg_src v_domain =
      ureg_DECL_system_value(ureg, TGSI_SEMANTIC_TESSCOORD, 0);

   out = ureg_DECL_output_masked(ureg, TGSI_SEMANTIC_POSITION, 0,
                                 TGSI_WRITEMASK_XYZW, 0, 1);
   struct ureg_dst tmp = ureg_DECL_temporary(ureg);

   /* 每个分量都读一次，避免死代码消除把没用的分量载入删掉。 */
   ureg_ADD(ureg, tmp, v_outer,
            ureg_swizzle(v_inner, TGSI_SWIZZLE_Y, TGSI_SWIZZLE_Y,
                         TGSI_SWIZZLE_X, TGSI_SWIZZLE_X));
   ureg_ADD(ureg, tmp, ureg_src(tmp), v_patch);
   ureg_ADD(ureg, tmp, ureg_src(tmp), ureg_scalar(v_domain, TGSI_SWIZZLE_X));
   ureg_MOV(ureg, out, ureg_src(tmp));
   ureg_RET(ureg);

   nir = tess_tgsi_to_nir(ureg);
   CHECK(nir != NULL, "domain_inputs: tgsi_to_nir failed");
   if (!nir)
      return;
   nir_validate_shader(nir, "D11-SM5.T2 test: domain inputs");

   outer = find_io_var(nir, nir_var_shader_in,
                       VARYING_SLOT_TESS_LEVEL_OUTER);
   inner = find_io_var(nir, nir_var_shader_in,
                       VARYING_SLOT_TESS_LEVEL_INNER);
   patch = find_io_var(nir, nir_var_shader_in, VARYING_SLOT_PATCH0 + 3);

   CHECK(outer && glsl_type_is_array(outer->type) &&
         glsl_get_length(outer->type) == 4 && outer->data.patch &&
         outer->data.compact,
         "domain_inputs: outer level input is not a compact float[4] patch");
   CHECK(inner && glsl_type_is_array(inner->type) &&
         glsl_get_length(inner->type) == 2 && inner->data.patch &&
         inner->data.compact,
         "domain_inputs: inner level input is not a compact float[2] patch");
   CHECK(patch && patch->data.patch && !patch->data.compact &&
         !glsl_type_is_array(patch->type),
         "domain_inputs: PATCH3 input is not a vec4 patch");
   if (outer)
      CHECK(count_var_intrinsic(nir, outer, nir_intrinsic_load_deref) == 4,
            "domain_inputs: %u outer level loads, want 4",
            count_var_intrinsic(nir, outer, nir_intrinsic_load_deref));
   if (inner)
      CHECK(count_var_intrinsic(nir, inner, nir_intrinsic_load_deref) == 2,
            "domain_inputs: %u inner level loads, want 2",
            count_var_intrinsic(nir, inner, nir_intrinsic_load_deref));
   if (patch)
      CHECK(count_var_intrinsic(nir, patch, nir_intrinsic_load_deref) == 1,
            "domain_inputs: %u patch constant loads, want 1",
            count_var_intrinsic(nir, patch, nir_intrinsic_load_deref));
   /* 只有补丁常量记进 patch_inputs_read；细分因子另占 VARYING_SLOT 与
    * inputs_read，不在这里。 */
   CHECK(nir->info.patch_inputs_read == BITFIELD_BIT(3),
         "domain_inputs: patch_inputs_read = 0x%x, want 0x8",
         nir->info.patch_inputs_read);
   CHECK(count_intrinsic(nir, nir_intrinsic_load_tess_coord) == 1,
         "domain_inputs: %u tess coord loads, want 1",
         count_intrinsic(nir, nir_intrinsic_load_tess_coord));

   CHECK(nir->info.tess._primitive_mode == TESS_PRIMITIVE_QUADS,
         "domain_inputs: primitive mode = %u, want QUADS",
         nir->info.tess._primitive_mode);
   CHECK(nir->info.tess.spacing == TESS_SPACING_FRACTIONAL_ODD,
         "domain_inputs: spacing = %u, want fractional odd",
         nir->info.tess.spacing);
   CHECK(!nir->info.tess.ccw, "domain_inputs: winding is not clockwise");
   CHECK(nir->info.tess.point_mode, "domain_inputs: point mode is not set");

   ralloc_free(nir);
}

/* 建一个只带域属性的最小域着色器：属性值原样送给 tgsi_to_nir。 */
static nir_shader *
make_tes_with_properties(unsigned prim_mode, unsigned spacing, unsigned cw,
                         unsigned point_mode)
{
   struct ureg_program *ureg = ureg_create(MESA_SHADER_TESS_EVAL);
   struct ureg_dst out;

   ureg_property(ureg, TGSI_PROPERTY_TES_PRIM_MODE, prim_mode);
   ureg_property(ureg, TGSI_PROPERTY_TES_SPACING, spacing);
   ureg_property(ureg, TGSI_PROPERTY_TES_VERTEX_ORDER_CW, cw);
   ureg_property(ureg, TGSI_PROPERTY_TES_POINT_MODE, point_mode);

   out = ureg_DECL_output_masked(ureg, TGSI_SEMANTIC_POSITION, 0,
                                 TGSI_WRITEMASK_XYZW, 0, 1);
   ureg_MOV(ureg, out, ureg_imm4f(ureg, 0.0f, 0.0f, 0.0f, 1.0f));
   ureg_RET(ureg);

   return tess_tgsi_to_nir(ureg);
}

/* 域的细分域、划分、绕向与点模式：每个值各输入一遍，非法的域值与划分号
 * 回错且原因里带取值。 */
static void
check_domain_properties(void)
{
   static const struct {
      unsigned value;
      enum tess_primitive_mode want;
      const char *name;
   } prims[] = {
      { MESA_PRIM_LINES, TESS_PRIMITIVE_ISOLINES, "isolines" },
      { MESA_PRIM_TRIANGLES, TESS_PRIMITIVE_TRIANGLES, "triangles" },
      { MESA_PRIM_QUADS, TESS_PRIMITIVE_QUADS, "quads" },
   };
   static const struct {
      unsigned value;
      enum gl_tess_spacing want;
      const char *name;
   } spacings[] = {
      { PIPE_TESS_SPACING_FRACTIONAL_ODD, TESS_SPACING_FRACTIONAL_ODD,
        "fractional odd" },
      { PIPE_TESS_SPACING_FRACTIONAL_EVEN, TESS_SPACING_FRACTIONAL_EVEN,
        "fractional even" },
      { PIPE_TESS_SPACING_EQUAL, TESS_SPACING_EQUAL, "equal" },
   };
   nir_shader *nir;

   for (unsigned i = 0; i < ARRAY_SIZE(prims); i++) {
      nir = make_tes_with_properties(prims[i].value,
                                     PIPE_TESS_SPACING_EQUAL, 0, 0);
      CHECK(nir != NULL, "domain_props: %s/%u failed (%s)", prims[i].name,
            prims[i].value, tgsi_to_nir_last_error());
      if (!nir)
         continue;
      CHECK(nir->info.tess._primitive_mode == prims[i].want,
            "domain_props: %s gave primitive mode %u, want %u", prims[i].name,
            nir->info.tess._primitive_mode, prims[i].want);
      ralloc_free(nir);
   }

   for (unsigned i = 0; i < ARRAY_SIZE(spacings); i++) {
      nir = make_tes_with_properties(MESA_PRIM_QUADS, spacings[i].value, 0, 0);
      CHECK(nir != NULL, "domain_props: spacing %s/%u failed (%s)",
            spacings[i].name, spacings[i].value, tgsi_to_nir_last_error());
      if (!nir)
         continue;
      CHECK(nir->info.tess.spacing == spacings[i].want,
            "domain_props: spacing %u gave %u, want %s (%u)",
            spacings[i].value, nir->info.tess.spacing, spacings[i].name,
            spacings[i].want);
      ralloc_free(nir);
   }

   for (unsigned cw = 0; cw < 2; cw++) {
      for (unsigned point_mode = 0; point_mode < 2; point_mode++) {
         nir = make_tes_with_properties(MESA_PRIM_QUADS,
                                        PIPE_TESS_SPACING_EQUAL, cw,
                                        point_mode);
         CHECK(nir != NULL, "domain_props: cw=%u point=%u failed (%s)", cw,
               point_mode, tgsi_to_nir_last_error());
         if (!nir)
            continue;
         CHECK(nir->info.tess.ccw == !cw,
               "domain_props: cw=%u gave ccw=%u", cw, nir->info.tess.ccw);
         CHECK(nir->info.tess.point_mode == point_mode,
               "domain_props: point_mode=%u gave %u", point_mode,
               nir->info.tess.point_mode);
         ralloc_free(nir);
      }
   }

   nir = make_tes_with_properties(MESA_PRIM_POINTS, PIPE_TESS_SPACING_EQUAL,
                                  0, 0);
   CHECK(nir == NULL, "domain_props: MESA_PRIM_POINTS was accepted");
   CHECK(tgsi_to_nir_last_error() &&
         strstr(tgsi_to_nir_last_error(), "invalid tessellation primitive 0"),
         "domain_props: reason '%s'", tgsi_to_nir_last_error());

   nir = make_tes_with_properties(MESA_PRIM_QUADS, 3, 0, 0);
   CHECK(nir == NULL, "domain_props: spacing 3 was accepted");
   CHECK(tgsi_to_nir_last_error() &&
         strstr(tgsi_to_nir_last_error(), "invalid tessellation spacing 3"),
         "domain_props: reason '%s'", tgsi_to_nir_last_error());
}

/* 补丁槽 0 与 VARYING_SLOT_MAX 同值：域着色器读 PATCH0 要放行，并记进
 * patch_inputs_read 的第 0 位。 */
static void
check_patch_input_zero(void)
{
   struct ureg_program *ureg = ureg_create(MESA_SHADER_TESS_EVAL);
   nir_shader *nir;
   nir_variable *var;
   struct ureg_src patch0;
   struct ureg_dst out;

   patch0 = ureg_DECL_input(ureg, TGSI_SEMANTIC_PATCH, 0, 0, 1);
   out = ureg_DECL_output_masked(ureg, TGSI_SEMANTIC_POSITION, 0,
                                 TGSI_WRITEMASK_XYZW, 0, 1);
   /* 属性表按 TGSI_PROPERTY_COUNT 全扫一遍，没写的域值是 0 且会被当成
    * 非法值；这里给一个合法的域。 */
   ureg_property(ureg, TGSI_PROPERTY_TES_PRIM_MODE, MESA_PRIM_QUADS);
   ureg_MOV(ureg, out, patch0);
   ureg_RET(ureg);

   nir = tess_tgsi_to_nir(ureg);
   CHECK(nir != NULL, "patch_input_zero: tgsi_to_nir failed (%s)",
         tgsi_to_nir_last_error());
   if (!nir)
      return;
   nir_validate_shader(nir, "D11-SM5.T2 test: patch input zero");

   var = find_io_var(nir, nir_var_shader_in, VARYING_SLOT_PATCH0);
   CHECK(var != NULL, "patch_input_zero: no PATCH0 input");
   if (var)
      CHECK(var->data.patch && !var->data.compact &&
            !glsl_type_is_array(var->type),
            "patch_input_zero: PATCH0 is not a vec4 patch input");
   CHECK(nir->info.patch_inputs_read == BITFIELD_BIT(0),
         "patch_input_zero: patch_inputs_read = 0x%x, want 0x1",
         nir->info.patch_inputs_read);

   ralloc_free(nir);
}

/* 外壳控制点阶段与补丁阶段之间的屏障要覆盖输出，否则补丁阶段看不到别的
 * 调用写的补丁数据。 */
static void
check_tcs_barrier(void)
{
   struct ureg_program *ureg = ureg_create(MESA_SHADER_TESS_CTRL);
   nir_shader *nir;
   bool found = false;

   ureg_property(ureg, TGSI_PROPERTY_TCS_VERTICES_OUT, 2);
   struct ureg_dst out =
      ureg_DECL_output_masked(ureg, TGSI_SEMANTIC_PATCH, 0,
                              TGSI_WRITEMASK_X, 0, 1);
   ureg_MOV(ureg, out, ureg_imm1f(ureg, 1.0f));
   ureg_BARRIER(ureg);
   ureg_RET(ureg);

   nir = tess_tgsi_to_nir(ureg);
   CHECK(nir != NULL, "tcs_barrier: tgsi_to_nir failed (%s)",
         tgsi_to_nir_last_error());
   if (!nir)
      return;
   nir_validate_shader(nir, "D11-SM5.T2 test: TCS barrier");

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic != nir_intrinsic_barrier)
               continue;
            if (nir_intrinsic_memory_modes(intr) & nir_var_shader_out)
               found = true;
         }
      }
   }
   CHECK(found, "tcs_barrier: the barrier does not cover shader outputs");

   ralloc_free(nir);
}

static void
run_tess_nir_tests(void)
{
   static const float outer_clamp_values[4] = {1.5f, 2.5f, 3.5f, 4.5f};
   static const float outer_clamp_want[4] = {1.5f, 2.5f, 3.5f, 4.0f};
   static const float pow2_values[4] = {0.5f, 2.5f, 0.0f, -1.0f};
   static const float pow2_want[4] = {1.0f, 4.0f, 0.0f, 0.0f};
   static const float pow2_max4_values[4] = {5.0f, 100.0f, 3.0f, 4.0f};
   static const float pow2_max4_want[4] = {4.0f, 4.0f, 4.0f, 4.0f};
   static const float max128_values[4] = {100.0f, 1.0f, 2.0f, 3.0f};
   static const float max128_want[4] = {64.0f, 1.0f, 2.0f, 3.0f};
   static const float inner_values[4] = {-1.0f, 9.5f, 0.0f, 0.0f};
   static const float inner_want[4] = {0.0f, 8.0f, 0.0f, 0.0f};

   /* 上限：dcl_hs_max_tessfactor 的浮点位形夹住因子。 */
   check_tess_factor_values("tess_outer_max", false, false, 4.0f,
                            outer_clamp_values, outer_clamp_want, 4);
   /* 取 2 的幂：正的向上取到 2 的幂，非正的归零。 */
   check_tess_factor_values("tess_outer_pow2", false, true, 0.0f,
                            pow2_values, pow2_want, 4);
   /* 先夹上限再取 2 的幂，取完再夹一次。 */
   check_tess_factor_values("tess_outer_pow2_max4", false, true, 4.0f,
                            pow2_max4_values, pow2_max4_want, 4);
   /* 上限越界（D3D 的范围是 1 到 64）时按 64。 */
   check_tess_factor_values("tess_outer_max_oor", false, false, 128.0f,
                            max128_values, max128_want, 4);
   check_tess_factor_values("tess_outer_max_low", false, false, 0.5f,
                            max128_values, max128_want, 4);
   /* 内因子只有两个分量。 */
   check_tess_factor_values("tess_inner_pow2", true, true, 8.0f,
                            inner_values, inner_want, 2);
   /* 夹上限保留 NaN：探针 tess_cull 四个补丁的第 0 条外边因子是 0、-1、NaN
    *（tess_nan() 的位形 0x7FC00000）与 4。开发板上 NaN 那个补丁读成 64
    *（RK_TESS_FACTORS=1："outer 64 4 4 0"），补丁没被裁掉；D3D11 与 poly 细分器
    * 都按 !(因子 > 0) 裁掉 NaN，所以 NaN 要原样落地。改前的 fmin(值, 64) 在常量
    * 折叠时同样得 64。 */
   {
      const unsigned nan_bits = 0x7FC00000u;
      float cull_values[4] = {0.0f, -1.0f, 0.0f, 4.0f};

      memcpy(&cull_values[2], &nan_bits, sizeof(float));
      check_tess_factor_values("tess_outer_nan", false, false, 0.0f,
                               cull_values, cull_values, 4);
   }

   check_tess_factor_form();
   check_tcs_control_point_output();
   check_patch_output();
   check_domain_inputs();
   check_domain_properties();
   check_patch_input_zero();
   check_tcs_barrier();

   fprintf(stdout, "tess NIR tests done\n");
}

static int
run_corpus_tests(void)
{
   static char log[65536];
   static char log_path[MAX_PATH];
   char exe[MAX_PATH];
   char temp_dir[MAX_PATH];
   unsigned passed = 0, rejected = 0, aborted = 0, unexpected = 0;

   if (!GetModuleFileNameA(NULL, exe, sizeof(exe))) {
      fprintf(stderr, "FAIL corpus: cannot get the test executable path\n");
      ++g_failures;
      return 1;
   }
   if (!GetTempPathA(sizeof(temp_dir), temp_dir)) {
      fprintf(stderr, "FAIL corpus: cannot get the temp directory\n");
      ++g_failures;
      return 1;
   }

   /* 期望表里多出来的名字也要拦住：语料改名或删掉时表必须跟着改。 */
   for (unsigned i = 0; i < NUM_EXPECTATIONS; i++) {
      if (!find_shader(expectations[i].name)) {
         fprintf(stderr, "FAIL corpus %s: expectation has no matching corpus file\n",
                 expectations[i].name);
         ++g_failures;
         ++unexpected;
      }
   }

   for (unsigned i = 0; i < SM5_CORPUS_COUNT; i++) {
      const struct sm5_corpus_shader *e = &sm5_corpus[i];
      const struct corpus_expectation *want = find_expectation(e->name);
      struct corpus_result got;
      intptr_t spawn_rc;

      snprintf(log_path, sizeof(log_path), "%ssm5corpus-%lu-%u.log", temp_dir,
               (unsigned long)GetCurrentProcessId(), i);
      DeleteFileA(log_path);

      spawn_rc = _spawnl(_P_WAIT, exe, exe, "--corpus", e->name, "--log", log_path,
                         (char *)NULL);
      read_log(log_path, log, sizeof(log));
      DeleteFileA(log_path);

      memset(&got, 0, sizeof(got));
      if (spawn_rc == -1) {
         got.kind = "crash";
         snprintf(got.reason, sizeof(got.reason), "spawn failed");
      } else {
         classify_log(log, (int)spawn_rc, &got);
      }

      fprintf(stdout, "corpus %s stage=%s model=%s -> %s: %s\n",
              e->name, stage_of(e->model), e->model, got.kind,
              got.reason[0] ? got.reason : "-");

      if (!want) {
         fprintf(stderr, "FAIL corpus %s (%s): no expectation in ShaderSM5_test.c\n",
                 e->name, e->model);
         ++g_failures;
         ++unexpected;
         continue;
      }

      switch (want->expect) {
      case CORPUS_PASS:
         if (strcmp(got.kind, "pass")) {
            fprintf(stderr, "FAIL corpus %s (%s): expected pass, got %s: %s\n",
                    e->name, e->model, got.kind, got.reason);
            ++g_failures;
            ++unexpected;
         } else {
            ++passed;
         }
         break;
      case CORPUS_REJECT:
         if (strcmp(got.kind, "reject")) {
            fprintf(stderr, "FAIL corpus %s (%s): expected reject, got %s: %s\n",
                    e->name, e->model, got.kind, got.reason);
            ++g_failures;
            ++unexpected;
         } else if (!strstr(got.reason, want->match)) {
            fprintf(stderr, "FAIL corpus %s (%s): reject reason does not contain \"%s\": %s\n",
                    e->name, e->model, want->match, got.reason);
            ++g_failures;
            ++unexpected;
         } else {
            ++rejected;
         }
         break;
      case CORPUS_ABORT:
         if (strcmp(got.kind, "abort")) {
            fprintf(stderr, "FAIL corpus %s (%s): expected abort at \"%s\", got %s: %s\n",
                    e->name, e->model, want->match, got.kind, got.reason);
            ++g_failures;
            ++unexpected;
         } else if (!strstr(got.reason, want->match)) {
            fprintf(stderr, "FAIL corpus %s (%s): unexpected abort: %s\n",
                    e->name, e->model, got.reason);
            ++g_failures;
            ++unexpected;
         } else {
            ++aborted;
         }
         break;
      }
   }

   fprintf(stdout, "corpus: %u passed, %u planned reject, "
           "%u planned abort, %u unexpected\n",
           passed, rejected, aborted, unexpected);
   return unexpected ? 1 : 0;
}

/* -------------------------------------------------------------------------
 * 程序类型放行：外壳 5.0 与域 5.0 放行（空程序按缺少必需声明回错），外壳
 * 4.0 与域 4.0 回错，cs_4_0 与 cs_4_1 放行、4.2 回错，都不走断言。语料已有
 * 外壳、域与计算着色器，这里仍用两个 DWORD 的空程序作程序类型边界输入。
 * ------------------------------------------------------------------------- */
static void
run_program_type_tests(void)
{
   static const unsigned hs_5_0[] = {
      ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(D3D11_SB_HULL_SHADER, 5, 0),
      2,
   };
   static const unsigned hs_4_0[] = {
      ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(D3D11_SB_HULL_SHADER, 4, 0),
      2,
   };
   static const unsigned ds_5_0[] = {
      ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(D3D11_SB_DOMAIN_SHADER, 5, 0),
      2,
   };
   static const unsigned ds_4_0[] = {
      ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(D3D11_SB_DOMAIN_SHADER, 4, 0),
      2,
   };
   static const unsigned cs_4_0[] = {
      ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(D3D11_SB_COMPUTE_SHADER, 4, 0),
      2,
   };
   static const unsigned cs_4_1[] = {
      ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(D3D11_SB_COMPUTE_SHADER, 4, 1),
      2,
   };
   static const unsigned cs_4_2[] = {
      ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(D3D11_SB_COMPUTE_SHADER, 4, 2),
      2,
   };
   struct chain_result r;

   /* 外壳 5.0 放行；空程序没有控制点阶段也没有输出控制点个数，
    * 翻译层回错写原因。 */
   run_chain("hs_5_0_empty", hs_5_0, &r);
   CHECK(r.xlate_failed, "hs_5_0: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "hull shader"),
         "hs_5_0: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   CHECK(r.fail_reason &&
         strstr(r.fail_reason, "dcl_output_control_point_count"),
         "hs_5_0: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");

   run_chain("hs_4_0_empty", hs_4_0, &r);
   CHECK(r.xlate_failed, "hs_4_0: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "hull shader 4.0"),
         "hs_4_0: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   CHECK(r.fail_reason && strstr(r.fail_reason, "5.0 only"),
         "hs_4_0: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");

   /* 域 5.0 放行；空程序没有 dcl_tess_domain，翻译层回错写
    * 原因（tgsi_to_nir 的 TES_PRIM_MODE 没有缺省值，缺了它整条会以
    * "invalid tessellation primitive 0" 失败）。 */
   run_chain("ds_5_0_empty", ds_5_0, &r);
   CHECK(r.xlate_failed, "ds_5_0: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "domain shader"),
         "ds_5_0: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   CHECK(r.fail_reason && strstr(r.fail_reason, "dcl_tess_domain"),
         "ds_5_0: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");

   run_chain("ds_4_0_empty", ds_4_0, &r);
   CHECK(r.xlate_failed, "ds_4_0: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "domain shader 4.0"),
         "ds_4_0: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   CHECK(r.fail_reason && strstr(r.fail_reason, "5.0 only"),
         "ds_4_0: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");

   /* cs_4_0 与 cs_4_1 放行（真实字节码见语料 cs_40_groupshared）；没有的
    * 版本 4.2 仍回错。 */
   run_chain("cs_4_0_empty", cs_4_0, &r);
   CHECK(!r.xlate_failed, "cs_4_0: translation failed: \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   run_chain("cs_4_1_empty", cs_4_1, &r);
   CHECK(!r.xlate_failed, "cs_4_1: translation failed: \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   run_chain("cs_4_2_empty", cs_4_2, &r);
   CHECK(r.xlate_failed, "cs_4_2: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "compute shader 4.2") &&
         strstr(r.fail_reason, "4.0, 4.1 and 5.0 only"),
         "cs_4_2: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");

   fprintf(stdout, "program types: hull and domain 5.0 and compute 4.0, 4.1 "
                   "and 5.0 allowed, hull and domain 4.0 and compute 4.2 "
                   "rejected with English reasons\n");
}

/* -------------------------------------------------------------------------
 * 外壳着色器：声明、控制点、分叉、合并四个阶段折成一个
 * TGSI 外壳程序；没有控制点阶段时的隐式直通；分叉与合并的实例数。
 *
 * 语料里的外壳着色器都写细分因子输出与补丁常量，翻译停在
 * 那一条的回错上；这里用手写的 token 流核这三件事。手写只用于形状，
 * 语料仍是 fxc 编出的真实字节码（见 run_corpus_tests）。
 * ------------------------------------------------------------------------- */

#define HS_TEST_MAX_DWORDS 96

/* scan_hull_tgsi 记下的指令条数上限：手写的外壳每个阶段几打到几十条。 */
#define HS_TEST_MAX_OPS 256

/* D3D 的 4 分量掩码是位移后的位（X = 0x10，全写 = 0xf0）。 */
#define HS_MASK_XYZW D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL
#define HS_MASK_X D3D10_SB_OPERAND_4_COMPONENT_MASK_X
#define HS_MASK_Y D3D10_SB_OPERAND_4_COMPONENT_MASK_Y

struct hs_stream {
   unsigned code[HS_TEST_MAX_DWORDS];
   unsigned ndw;
};

static void
hs_program_init(struct hs_stream *s, unsigned major)
{
   memset(s, 0, sizeof *s);
   s->code[0] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
      D3D11_SB_HULL_SHADER, major, 0);
   s->ndw = 2;
}

static void
hs_emit(struct hs_stream *s, unsigned token)
{
   assert(s->ndw < HS_TEST_MAX_DWORDS);
   if (s->ndw < HS_TEST_MAX_DWORDS)
      s->code[s->ndw++] = token;
}

static const unsigned *
hs_finalize(struct hs_stream *s)
{
   s->code[1] = s->ndw;
   return s->code;
}

/* 没有操作数的指令，包括阶段标记与 ret。 */
static void
hs_insn0(struct hs_stream *s, D3D10_SB_OPCODE_TYPE type)
{
   hs_emit(s, test_insn_token(type, 1));
}

/* 控制位域在操作码记号里的声明：控制点数、域、划分方式、输出拓扑。 */
static void
hs_dcl_shape(struct hs_stream *s, D3D10_SB_OPCODE_TYPE type, unsigned value)
{
   hs_emit(s, test_insn_token(type, 1) | (value << 11));
}

/* 操作码记号后面跟一个 DWORD 的声明：最大细分因子、阶段实例数。 */
static void
hs_dcl_dword(struct hs_stream *s, D3D10_SB_OPCODE_TYPE type, unsigned value)
{
   hs_emit(s, test_insn_token(type, 2));
   hs_emit(s, value);
}

/* dcl_input v[控制点数][寄存器].mask。 */
static void
hs_dcl_input_cp(struct hs_stream *s, D3D10_SB_OPERAND_TYPE type,
                unsigned cps, unsigned reg, unsigned mask)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_DCL_INPUT, 4));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(type) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_2D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                1, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, cps);
   hs_emit(s, reg);
}

/* dcl_input_siv v[控制点数][寄存器].mask, 系统值名字。 */
static void
hs_dcl_input_siv(struct hs_stream *s, unsigned cps, unsigned reg, unsigned mask,
                 D3D10_SB_NAME name)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_DCL_INPUT_SIV, 5));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_INPUT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_2D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                1, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, cps);
   hs_emit(s, reg);
   hs_emit(s, ENCODE_D3D10_SB_NAME(name));
}

/* dcl_output o[寄存器].mask（控制点输出）。 */
static void
hs_dcl_output_cp(struct hs_stream *s, D3D10_SB_OPERAND_TYPE type,
                 unsigned reg, unsigned mask)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_DCL_OUTPUT, 3));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(type) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, reg);
}

/* dcl_output_siv o[寄存器].mask, 系统值名字。 */
static void
hs_dcl_output_siv(struct hs_stream *s, unsigned reg, unsigned mask,
                  D3D10_SB_NAME name)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_DCL_OUTPUT_SIV, 4));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_OUTPUT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, reg);
   hs_emit(s, ENCODE_D3D10_SB_NAME(name));
}

/* mov o[输出控制点], v[输入控制点][寄存器]：控制点阶段的一次写。 */
static void
hs_mov_output_from_input(struct hs_stream *s, unsigned out_reg,
                         unsigned vertex, unsigned in_reg, unsigned mask)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_MOV, 6));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_OUTPUT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, out_reg);
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_INPUT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
             D3D10_SB_OPERAND_4_COMPONENT_NOSWIZZLE |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_2D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                1, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, vertex);
   hs_emit(s, in_reg);
}

/* 声明段：控制点数、域、划分方式、输出拓扑。 */
static void
hs_standard_decls(struct hs_stream *s, unsigned in_cps, unsigned out_cps)
{
   hs_insn0(s, DX11_SM5_OPCODE_HS_DECLS);
   hs_dcl_shape(s, DX11_SM5_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT, in_cps);
   hs_dcl_shape(s, DX11_SM5_OPCODE_DCL_OUTPUT_CONTROL_POINT_COUNT, out_cps);
   hs_dcl_shape(s, DX11_SM5_OPCODE_DCL_TESS_DOMAIN,
                D3D11_SB_TESSELLATOR_DOMAIN_TRI);
   hs_dcl_shape(s, DX11_SM5_OPCODE_DCL_TESS_PARTITIONING,
                D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER);
   hs_dcl_shape(s, DX11_SM5_OPCODE_DCL_TESS_OUTPUT_PRIMITIVE,
                D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
}

static void
hs_phase_instance_count(struct hs_stream *s, bool join, unsigned count)
{
   hs_dcl_dword(s, join ? DX11_SM5_OPCODE_DCL_HS_JOIN_PHASE_INSTANCE_COUNT :
                          DX11_SM5_OPCODE_DCL_HS_FORK_PHASE_INSTANCE_COUNT,
                count);
}

/* dcl_input 一个编号输入：0 分量、0 维下标（vOutputControlPointID、
 * vForkInstanceID、vJoinInstanceID、vPrim）。 */
static void
hs_dcl_input_id(struct hs_stream *s, D3D10_SB_OPERAND_TYPE type)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_DCL_INPUT, 2));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(type) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_0_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D));
}

/* dcl_indexrange o[寄存器].x count（外壳的细分因子或补丁常量输出范围）。 */
static void
hs_dcl_index_range(struct hs_stream *s, unsigned reg, unsigned count)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_DCL_INDEX_RANGE, 4));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_OUTPUT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_X) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, reg);
   hs_emit(s, count);
}

/* mov o[寄存器].mask, l(立即数)。写细分因子与补丁常量用。 */
static void
hs_mov_output_imm_bits(struct hs_stream *s, unsigned reg, unsigned mask,
                       unsigned bits)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_MOV, 8));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_OUTPUT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, reg);
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(D3D10_SB_4_COMPONENT_X) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D));
   /* 4 分量立即数按 D3D 的编码总是四个 DWORD，select-1 只用第一个。 */
   hs_emit(s, bits);
   hs_emit(s, bits);
   hs_emit(s, bits);
   hs_emit(s, bits);
}

static void
hs_mov_output_imm(struct hs_stream *s, unsigned reg, unsigned mask, float value)
{
   unsigned bits;

   memcpy(&bits, &value, sizeof(bits));
   hs_mov_output_imm_bits(s, reg, mask, bits);
}

/* mov o[r0.x + base].x, l(立即数)：细分因子的带下标写。 */
static void
hs_mov_indexed_output_imm(struct hs_stream *s, unsigned base, unsigned temp_reg,
                          float value)
{
   unsigned bits;

   memcpy(&bits, &value, sizeof(bits));
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_MOV, 10));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_OUTPUT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_X) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE));
   hs_emit(s, base);
   /* 相对下标：r[temp_reg].x */
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(D3D10_SB_4_COMPONENT_X) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, temp_reg);
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(D3D10_SB_4_COMPONENT_X) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D));
   hs_emit(s, bits);
   hs_emit(s, bits);
   hs_emit(s, bits);
   hs_emit(s, bits);
}

/* mov o[输出寄存器].mask, v[操作数类型][控制点][寄存器]：读输入控制点
 * （类型 25）或输出控制点（类型 26）。 */
static void
hs_mov_output_from_cp(struct hs_stream *s, unsigned out_reg, unsigned mask,
                      D3D10_SB_OPERAND_TYPE src_type, unsigned cp, unsigned reg)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_MOV, 6));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_OUTPUT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, out_reg);
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(src_type) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
             D3D10_SB_OPERAND_4_COMPONENT_NOSWIZZLE |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_2D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                1, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, cp);
   hs_emit(s, reg);
}

/* utof o[输出寄存器].mask, 编号操作数：fxc 把无符号编号写成浮点输出时用。 */
static void
hs_utof_output_from_id(struct hs_stream *s, unsigned out_reg, unsigned mask,
                       D3D10_SB_OPERAND_TYPE src_type)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_UTOF, 4));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_OUTPUT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, out_reg);
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(src_type) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                D3D10_SB_OPERAND_1_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(D3D10_SB_4_COMPONENT_X) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                D3D10_SB_OPERAND_INDEX_0D));
}

/* mov r[temp].x, 编号操作数。 */
static void
hs_mov_temp_from_id(struct hs_stream *s, unsigned temp_reg,
                    D3D10_SB_OPERAND_TYPE src_type)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_MOV, 4));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_X) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, temp_reg);
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(src_type) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                D3D10_SB_OPERAND_1_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(D3D10_SB_4_COMPONENT_X) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                D3D10_SB_OPERAND_INDEX_0D));
}

/* dcl_temps n。临时寄存器个数；阶段里的 if、loop 的计数与返回的测试值用它。 */
static void
hs_dcl_temps(struct hs_stream *s, unsigned count)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_DCL_TEMPS, 2));
   hs_emit(s, count);
}

/* mov r[temp].comp, l(立即数)：条件与返回的测试值。 */
static void
hs_mov_temp_imm_bits(struct hs_stream *s, unsigned temp_reg, unsigned mask,
                     unsigned bits)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_MOV, 8));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, temp_reg);
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(D3D10_SB_4_COMPONENT_X) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D));
   hs_emit(s, bits);
   hs_emit(s, bits);
   hs_emit(s, bits);
   hs_emit(s, bits);
}

static void
hs_mov_temp_imm(struct hs_stream *s, unsigned temp_reg, unsigned mask,
                float value)
{
   unsigned bits;

   memcpy(&bits, &value, sizeof(bits));
   hs_mov_temp_imm_bits(s, temp_reg, mask, bits);
}

/* if_nz r[temp].comp：一段条件块的开始，配 hs_endif。 */
static void
hs_if_nz(struct hs_stream *s, unsigned temp_reg)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_IF, 3) |
             ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(
                D3D10_SB_INSTRUCTION_TEST_NONZERO));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(D3D10_SB_4_COMPONENT_X) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, temp_reg);
}

static void
hs_endif(struct hs_stream *s)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_ENDIF, 1));
}

/* retc_nz r[temp].comp：条件返回。 */
static void
hs_retc_nz(struct hs_stream *s, unsigned temp_reg)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_RETC, 3) |
             ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(
                D3D10_SB_INSTRUCTION_TEST_NONZERO));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(D3D10_SB_4_COMPONENT_X) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, temp_reg);
}

/* loop 与 endloop：D3D 的循环层。SM5 的这两条指令没有操作数。 */
static void
hs_loop(struct hs_stream *s)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_LOOP, 1));
}

static void
hs_endloop(struct hs_stream *s)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_ENDLOOP, 1));
}

/* dcl_input vpc[寄存器].mask：合并阶段读前面阶段写出的补丁常量
 * （操作数类型 27）。 */
static void
hs_dcl_input_patch(struct hs_stream *s, unsigned reg, unsigned mask){
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_DCL_INPUT, 3));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(
                 D3D11_SB_OPERAND_TYPE_INPUT_PATCH_CONSTANT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, reg);
}

struct hs_tgsi_stats {
   unsigned input_decls;
   unsigned output_decls;
   unsigned barriers;
   unsigned uifs;
   unsigned loops;
   unsigned rets;
   unsigned brks;                 /* 阶段里跳出单趟循环的 BRK */
   unsigned dim_indirect_moves;   /* 源带控制点下标（按调用号）的 mov */
   unsigned passthrough_writemask; /* 最后一条直通 mov 的目的写掩码 */
   unsigned invocation_decls;     /* INVOCATIONID 系统值声明 */
   unsigned prim_id_decls;        /* PRIMID 系统值声明 */
   unsigned output_src_reads;     /* 读输出控制点的源（带维度下标） */
   /* 指令序列（按 TGSI 的次序）：核“endloop 之后紧跟跳出”这类相邻关系。 */
   unsigned ops[HS_TEST_MAX_OPS];
   unsigned num_ops;
};

static void
scan_hull_tgsi(const struct tgsi_token *tokens, struct hs_tgsi_stats *st)
{
   struct tgsi_parse_context ctx;

   memset(st, 0, sizeof *st);
   if (tgsi_parse_init(&ctx, tokens) != TGSI_PARSE_OK)
      return;
   while (!tgsi_parse_end_of_tokens(&ctx)) {
      tgsi_parse_token(&ctx);
      if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_DECLARATION) {
         const struct tgsi_full_declaration *d =
            &ctx.FullToken.FullDeclaration;

         if (d->Declaration.File == TGSI_FILE_INPUT)
            st->input_decls++;
         else if (d->Declaration.File == TGSI_FILE_OUTPUT)
            st->output_decls++;
         else if (d->Declaration.File == TGSI_FILE_SYSTEM_VALUE) {
            /* 编号输入落成的系统值。 */
            if (d->Semantic.Name == TGSI_SEMANTIC_INVOCATIONID)
               st->invocation_decls++;
            else if (d->Semantic.Name == TGSI_SEMANTIC_PRIMID)
               st->prim_id_decls++;
         }
      } else if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_INSTRUCTION) {
         const struct tgsi_full_instruction *in =
            &ctx.FullToken.FullInstruction;

         /* 指令序列（按 TGSI 的次序）：核"endloop 之后紧跟跳出"这类相邻关系。 */
         if (st->num_ops < ARRAY_SIZE(st->ops))
            st->ops[st->num_ops++] = in->Instruction.Opcode;

         /* 读输出控制点（vocp[cp][reg]）的源带维度
          * 下标。 */
         for (unsigned i = 0; i < in->Instruction.NumSrcRegs; i++) {
            if (in->Src[i].Register.File == TGSI_FILE_OUTPUT &&
                in->Src[i].Register.Dimension)
               st->output_src_reads++;
         }

         switch (in->Instruction.Opcode) {
         case TGSI_OPCODE_BARRIER:
            st->barriers++;
            break;
         case TGSI_OPCODE_UIF:
            st->uifs++;
            break;
         case TGSI_OPCODE_BGNLOOP:
            st->loops++;
            break;
         case TGSI_OPCODE_BRK:
            st->brks++;
            break;
         case TGSI_OPCODE_RET:
            st->rets++;
            break;
         case TGSI_OPCODE_MOV:
            for (unsigned i = 0; i < in->Instruction.NumSrcRegs; i++) {
               if (in->Src[i].Register.Dimension &&
                   in->Src[i].Dimension.Indirect) {
                  st->dim_indirect_moves++;
                  /* 直通 mov 的目的写掩码，签名的测试
                   * 核按签名交集搬的分量。 */
                  st->passthrough_writemask =
                     in->Dst[0].Register.WriteMask;
               }
            }
            break;
         default:
            break;
         }
      }
   }
   tgsi_parse_free(&ctx);
}

struct hs_result {
   bool xlate_failed;
   bool nir_failed;
   const char *fail_reason;
   struct hs_tgsi_stats tgsi;
   nir_shader *nir;           /* 调用者负责 ralloc_free */
   unsigned tcs_vertices_out;
   unsigned nir_barriers;
   unsigned invocation_loads;
};

/* 外壳整链翻译之后的公共部分（TGSI 扫描、tgsi_to_nir 与结果记录）：
 * 签名由字节码生成与用例自给签名的两种调用共用。 */
static void
run_hull_chain_tokens(const char *name, const struct tgsi_token *tokens,
                      struct hs_result *r)
{
   memset(r, 0, sizeof *r);

   if (!tokens) {
      r->xlate_failed = true;
      r->fail_reason = dx10_shader_fatal_reason();
      fprintf(stdout, "%s: translate FAILED (clean error): %s\n", name,
              r->fail_reason ? r->fail_reason : "?");
      return;
   }

   scan_hull_tgsi(tokens, &r->tgsi);

   r->nir = tgsi_to_nir(tokens, &g_screen, false);
   FREE((void *)tokens);
   if (!r->nir) {
      r->nir_failed = true;
      r->fail_reason = tgsi_to_nir_last_error();
      fprintf(stdout, "%s: tgsi_to_nir FAILED (clean error): %s\n", name,
              r->fail_reason ? r->fail_reason : "?");
      return;
   }
   nir_validate_shader(r->nir, "D11-SM5.T3 test: hull after tgsi_to_nir");

   r->tcs_vertices_out = r->nir->info.tess.tcs_vertices_out;
   r->invocation_loads =
      count_intrinsic(r->nir, nir_intrinsic_load_invocation_id);
   {
      struct nir_stats st;

      scan_nir(r->nir, &st);
      r->nir_barriers = st.barriers;
   }

   fprintf(stdout, "%s: hull tgsi in/out=%u/%u barriers=%u uif=%u loop=%u "
                   "ret=%u brk=%u dim_moves=%u -> nir vertices_out=%u "
                   "barriers=%u invocation_id=%u\n",
           name, r->tgsi.input_decls, r->tgsi.output_decls, r->tgsi.barriers,
           r->tgsi.uifs, r->tgsi.loops, r->tgsi.rets, r->tgsi.brks,
           r->tgsi.dim_indirect_moves,
           r->tcs_vertices_out, r->nir_barriers, r->invocation_loads);
}

/* 外壳的比较到 tgsi_to_nir 与它落成的 NIR；经 poly 编到 panfrost v10 的断言在
 * 本文件的各语料上由 compile_tcs_panfrost 另行做。 */
static void
run_hull_chain(const char *name, const unsigned *code, struct hs_result *r)
{
   /* 三段签名按字节码的声明生成（ShaderTestHarness.h 的
    * test_tess_signatures_from_code），与建入口一样走带签名的翻译入口。 */
   run_hull_chain_tokens(name, test_translate(code, NULL, NULL), r);
}

/* 一个控制点阶段加一个补丁阶段；want_join 选合并阶段。 */
static void
hs_build_phases(struct hs_stream *s, unsigned out_cps, unsigned instance_count,
                bool want_join)
{
   hs_program_init(s, 5);
   hs_standard_decls(s, 2, out_cps);
   hs_dcl_input_cp(s, D3D10_SB_OPERAND_TYPE_INPUT, 2, 0,
                   HS_MASK_XYZW);
   hs_dcl_output_cp(s, D3D10_SB_OPERAND_TYPE_OUTPUT, 0,
                    HS_MASK_XYZW);
   hs_insn0(s, DX11_SM5_OPCODE_HS_CONTROL_POINT_PHASE);
   hs_mov_output_from_input(s, 0, 0, 0,
                            HS_MASK_XYZW);
   hs_insn0(s, D3D10_SB_OPCODE_RET);
   hs_insn0(s, want_join ? DX11_SM5_OPCODE_HS_JOIN_PHASE :
                           DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(s, want_join, instance_count);
   hs_insn0(s, D3D10_SB_OPCODE_RET);
   hs_finalize(s);
}

/* 没有控制点阶段：输出控制点靠隐式直通。 */
static void
hs_build_passthrough(struct hs_stream *s, unsigned out_cps,
                     unsigned instance_count)
{
   hs_program_init(s, 5);
   hs_standard_decls(s, 2, out_cps);
   hs_dcl_input_siv(s, 2, 0, HS_MASK_XYZW, D3D10_SB_NAME_POSITION);
   /* 真实字节码里没有控制点阶段时连输出都不声明（输出控制点就是输入
    * 控制点），这里照原样：直通自己补输出声明。 */
   hs_insn0(s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(s, false, instance_count);
   hs_insn0(s, D3D10_SB_OPCODE_RET);
   hs_finalize(s);
}

static void
run_hs_phase_tests(void)
{
   struct hs_stream s;
   struct hs_result r;

   /* 控制点阶段 + 分叉阶段，实例数不超过输出控制点个数：一个条件块、
    * 没有循环，控制点阶段之后一条屏障、阶段收尾一条。 */
   hs_build_phases(&s, 4, 2, false);
   run_hull_chain("hs_cp_fork", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed, "hs_cp_fork: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "hs_cp_fork: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      CHECK(r.tcs_vertices_out == 4, "hs_cp_fork: tcs_vertices_out %u, want 4",
            r.tcs_vertices_out);
      CHECK(r.tgsi.uifs == 1, "hs_cp_fork: %u conditional(s), want 1",
            r.tgsi.uifs);
      CHECK(r.tgsi.loops == 0, "hs_cp_fork: %u loop(s), want 0", r.tgsi.loops);
      /* 外壳程序不发 RET：D3D 每个阶段以 ret 结束，原样发出会让
       * tgsi_to_nir 把补丁阶段与屏障一起删掉，NIR 里只剩控制点阶段。 */
      CHECK(r.tgsi.rets == 0, "hs_cp_fork: %u TGSI RET(s), want 0",
            r.tgsi.rets);
      CHECK(r.tgsi.barriers == 2,
            "hs_cp_fork: %u TGSI barrier(s), want 2 (after the control point "
            "phase and at the end of the patch phase)", r.tgsi.barriers);
      CHECK(r.nir_barriers >= 1,
            "hs_cp_fork: %u NIR barrier(s), want at least 1 (the patch phase "
            "must stay reachable)", r.nir_barriers);
      CHECK(r.tgsi.dim_indirect_moves == 0,
            "hs_cp_fork: %u implicit passthrough move(s), want 0",
            r.tgsi.dim_indirect_moves);
      CHECK(r.invocation_loads >= 1,
            "hs_cp_fork: %u invocation id load(s), want at least 1",
            r.invocation_loads);
      /* 这份语料也经 poly 编过 panfrost v10：外壳转为计算程序后，工作组宽度
       * 等于声明的输出控制点数（poly 把调用号落在组内线程号上，见
       * hull/design.md 的"整链"一节） */
      struct tess_pan_result tp;
      CHECK(compile_tcs_panfrost(r.nir, &tp),
            "hs_cp_fork: the hull program did not compile through poly and"
            " panfrost");
      CHECK(tp.prog.bytes > 0, "hs_cp_fork: empty panfrost binary");
      CHECK(tp.workgroup[0] == 4,
            "hs_cp_fork: workgroup.x %u, want 4 (the declared output control"
            " points)", tp.workgroup[0]);
      ralloc_free(r.nir);
   }

   /* 合并阶段：与分叉阶段同样折进同一个程序。 */
   hs_build_phases(&s, 4, 2, true);
   run_hull_chain("hs_cp_join", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed, "hs_cp_join: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "hs_cp_join: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      CHECK(r.tgsi.uifs == 1, "hs_cp_join: %u conditional(s), want 1",
            r.tgsi.uifs);
      CHECK(r.tgsi.loops == 0, "hs_cp_join: %u loop(s), want 0", r.tgsi.loops);
      CHECK(r.tgsi.barriers == 2, "hs_cp_join: %u barrier(s), want 2",
            r.tgsi.barriers);
      /* 合并阶段同样经 poly 编过 panfrost v10（同 hs_cp_fork 的判据） */
      struct tess_pan_result tp;
      CHECK(compile_tcs_panfrost(r.nir, &tp),
            "hs_cp_join: the hull program did not compile through poly and"
            " panfrost");
      CHECK(tp.prog.bytes > 0, "hs_cp_join: empty panfrost binary");
      CHECK(tp.workgroup[0] == 4,
            "hs_cp_join: workgroup.x %u, want 4 (the declared output control"
            " points)", tp.workgroup[0]);
      ralloc_free(r.nir);
   }

   /* 实例数大于输出控制点个数：一个调用运行多个实例，套一层循环。 */
   hs_build_phases(&s, 2, 5, false);
   run_hull_chain("hs_fork_instance_loop", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed, "hs_fork_instance_loop: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "hs_fork_instance_loop: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      CHECK(r.tgsi.loops == 1, "hs_fork_instance_loop: %u loop(s), want 1",
            r.tgsi.loops);
      CHECK(r.tgsi.uifs == 2,
            "hs_fork_instance_loop: %u conditional(s), want 2 (the instance "
            "range and the loop exit)", r.tgsi.uifs);
      ralloc_free(r.nir);
   }

   fprintf(stdout, "hull phases: fork and join folded with instance counts\n");
}

/* fxc /T hs_5_0 /E main /Qstrip_reflect /Qstrip_debug 编出的外壳，110 个字。
 * 源码：
 *
 *   cbuffer cb0 : register(b0) { float4 k; };
 *   struct CP { float4 pos : POSITION; };
 *   struct HC {
 *     float edge[3] : SV_TessFactor;
 *     float inner   : SV_InsideTessFactor;
 *     float extra   : TEXCOORD0;
 *   };
 *   HC hc(InputPatch<CP, 3> ip, uint pid : SV_PrimitiveID)
 *   {
 *     HC o;
 *     o.edge[0] = 1.0; o.edge[1] = 1.0; o.edge[2] = 1.0;
 *     o.inner = 1.0; o.extra = 0.0;
 *     [branch] if (k.x > 0.5) { o.extra = 2.0; return o; }
 *     o.edge[0] = k.y; o.edge[1] = k.z; o.edge[2] = k.w;
 *     o.inner = k.y + ip[0].pos.x; o.extra = 3.0;
 *     return o;
 *   }
 *   [domain("tri")][partitioning("integer")][outputtopology("triangle_cw")]
 *   [outputcontrolpoints(3)][patchconstantfunc("hc")]
 *   CP main(InputPatch<CP, 3> ip, uint i : SV_OutputControlPointID)
 *   { return ip[i]; }
 *
 * 两点与"提前返回发 retc"的预想不同：fxc 省掉了直通的控制点阶段（整个程序
 * 只有一个 hs_fork_phase），补丁常量函数里的提前 return 编成条件块里的
 * ret，不是 retc。 */
static const unsigned hs_retc[] = {
   0x00030050, 0x0000006e, 0x01000071, 0x01001893, 0x01001894, 0x01001095,
   0x01000896, 0x01001897, 0x0100086a, 0x04000059, 0x00208e46, 0x00000000,
   0x00000001, 0x01000073, 0x0400005f, 0x00219012, 0x00000003, 0x00000000,
   0x04000067, 0x00102012, 0x00000000, 0x00000011, 0x03000065, 0x00102022,
   0x00000000, 0x04000067, 0x00102012, 0x00000001, 0x00000012, 0x04000067,
   0x00102012, 0x00000002, 0x00000013, 0x04000067, 0x00102012, 0x00000003,
   0x00000014, 0x02000068, 0x00000001, 0x08000031, 0x00100012, 0x00000000,
   0x00004001, 0x3f000000, 0x0020800a, 0x00000000, 0x00000000, 0x0304001f,
   0x0010000a, 0x00000000, 0x05000036, 0x00102012, 0x00000000, 0x00004001,
   0x3f800000, 0x05000036, 0x00102012, 0x00000001, 0x00004001, 0x3f800000,
   0x05000036, 0x00102012, 0x00000002, 0x00004001, 0x3f800000, 0x05000036,
   0x00102012, 0x00000003, 0x00004001, 0x3f800000, 0x05000036, 0x00102022,
   0x00000000, 0x00004001, 0x40000000, 0x0100003e, 0x01000015, 0x09000000,
   0x00102012, 0x00000003, 0x0020801a, 0x00000000, 0x00000000, 0x0021900a,
   0x00000000, 0x00000000, 0x06000036, 0x00102012, 0x00000000, 0x0020801a,
   0x00000000, 0x00000000, 0x06000036, 0x00102012, 0x00000001, 0x0020802a,
   0x00000000, 0x00000000, 0x06000036, 0x00102012, 0x00000002, 0x0020803a,
   0x00000000, 0x00000000, 0x05000036, 0x00102022, 0x00000000, 0x00004001,
   0x40400000, 0x0100003e,
};

/* 控制点阶段加两个分叉阶段（实例数 1），第一个分叉阶段里 retc_nz。with_retc
 * 为假时是同一形状去掉 retc 的基准：两者的 NIR 屏障必须相同，说明返回后
 * 第二个分叉阶段不是死代码。 */
static void
hs_build_fork_retc(struct hs_stream *s, bool with_retc)
{
   hs_program_init(s, 5);
   hs_standard_decls(s, 3, 3);
   hs_dcl_input_cp(s, D3D10_SB_OPERAND_TYPE_INPUT, 3, 0, HS_MASK_XYZW);
   hs_dcl_output_cp(s, D3D10_SB_OPERAND_TYPE_OUTPUT, 0, HS_MASK_XYZW);
   hs_insn0(s, DX11_SM5_OPCODE_HS_CONTROL_POINT_PHASE);
   hs_mov_output_from_input(s, 0, 0, 0, HS_MASK_XYZW);
   hs_insn0(s, D3D10_SB_OPCODE_RET);

   /* 第一个分叉阶段：条件返回之后的那条补丁常量写不该执行。o0.x 是三角域的
    * 第一条边因子，o0.y 是补丁常量（与 fxc 打包进因子寄存器空分量的写法
    * 相同，见 hs_shared_output）。 */
   hs_insn0(s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(s, false, 1);
   hs_dcl_output_siv(s, 0, HS_MASK_X,
                     D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR);
   hs_dcl_output_cp(s, D3D10_SB_OPERAND_TYPE_OUTPUT, 0, HS_MASK_Y);
   hs_dcl_temps(s, 1);
   hs_mov_temp_imm(s, 0, HS_MASK_X, 1.0f);
   if (with_retc)
      hs_retc_nz(s, 0);
   hs_mov_output_imm(s, 0, HS_MASK_Y, 2.0f);
   hs_insn0(s, D3D10_SB_OPCODE_RET);

   /* 第二个分叉阶段：第一个阶段返回之后，这个阶段与它的屏障正常执行。 */
   hs_insn0(s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(s, false, 1);
   hs_mov_output_imm(s, 0, HS_MASK_Y, 3.0f);
   hs_insn0(s, D3D10_SB_OPCODE_RET);
   hs_finalize(s);
}

/* 分叉阶段里 loop 内 if_nz 里 ret，endloop 之后写补丁常量：返回要从 D3D 的
 * 循环里逐层跳出，直到阶段的单趟循环。 */
static void
hs_build_fork_ret_in_loop(struct hs_stream *s)
{
   hs_program_init(s, 5);
   hs_standard_decls(s, 3, 3);
   hs_insn0(s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(s, false, 1);
   hs_dcl_output_cp(s, D3D10_SB_OPERAND_TYPE_OUTPUT, 0, HS_MASK_Y);
   hs_dcl_temps(s, 1);
   hs_mov_temp_imm(s, 0, HS_MASK_X, 1.0f);
   hs_loop(s);
   hs_if_nz(s, 0);
   hs_insn0(s, D3D10_SB_OPCODE_RET);
   hs_endif(s);
   hs_endloop(s);
   hs_mov_output_imm(s, 0, HS_MASK_Y, 3.0f);
   hs_insn0(s, D3D10_SB_OPCODE_RET);
   hs_finalize(s);
}

/* 外壳阶段里的返回只结束本阶段的本实例（D3D11 功能规范第 11660～11662 行）：
 * 阶段体外面包一个单趟循环，ret 发成 BRK；D3D 的 loop、switch 里的返回先把
 * 返回标记写成非 0 再 BRK，每关掉一层带返回的结构就跟一条
 * UIF 返回标记、BRK、ENDIF，把跳出传到阶段的单趟循环。阶段收尾的那条 ret
 * （后面紧跟阶段标记或已到流末尾）不发 BRK：阶段体的收尾 BRK 跳的是同一个
 * 地方，预扫描也按这一条把它排除在阶段内返回之外。 */
static void
run_hs_phase_return_tests(void)
{
   struct hs_stream s;
   struct hs_result r, base;
   unsigned endloop = 0, i;

   /* 1. 两个分叉阶段，第一个里 retc_nz。TGSI 不发 RET；屏障仍是 3 条
    *    （控制点阶段之后、两个阶段收尾）；NIR 的屏障与去掉 retc 的同形状
    *    相同。 */
   hs_build_fork_retc(&s, false);
   run_hull_chain("hs_fork_retc_base", hs_finalize(&s), &base);
   CHECK(!base.xlate_failed && base.nir != NULL,
         "hs_fork_retc_base: chain failed (%s)",
         base.fail_reason ? base.fail_reason : "?");
   CHECK(base.tgsi.loops == 0,
         "hs_fork_retc_base: %u loop(s), want 0 (no early return, no phase "
         "loop)", base.tgsi.loops);
   CHECK(base.tgsi.brks == 0, "hs_fork_retc_base: %u BRK, want 0",
         base.tgsi.brks);

   hs_build_fork_retc(&s, true);
   run_hull_chain("hs_fork_retc", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed, "hs_fork_retc: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "hs_fork_retc: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      CHECK(r.tgsi.rets == 0, "hs_fork_retc: %u TGSI RET(s), want 0",
            r.tgsi.rets);
      CHECK(r.tgsi.barriers == 3,
            "hs_fork_retc: %u TGSI barrier(s), want 3 (after the control "
            "point phase and at the end of each fork phase)", r.tgsi.barriers);
      CHECK(r.tgsi.loops == 3,
            "hs_fork_retc: %u loop(s), want 3 (one single-trip loop per "
            "phase)", r.tgsi.loops);
      CHECK(r.tgsi.uifs == 3,
            "hs_fork_retc: %u conditional(s), want 3 (two phase ranges and "
            "the retc)", r.tgsi.uifs);
      CHECK(r.nir_barriers == base.nir_barriers,
            "hs_fork_retc: %u NIR barrier(s), want %u like the same shader "
            "without the retc (the second fork phase must stay reachable)",
            r.nir_barriers, base.nir_barriers);
      ralloc_free(r.nir);
   }
   if (base.nir)
      ralloc_free(base.nir);

   /* 2. fxc 编出的补丁常量函数：条件块里的 ret 发成一条 BRK，阶段体一个单趟
    *    循环。 */
   run_hull_chain("hs_fork_ret_in_if", hs_retc, &r);
   CHECK(!r.xlate_failed, "hs_fork_ret_in_if: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "hs_fork_ret_in_if: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      CHECK(r.tgsi.rets == 0, "hs_fork_ret_in_if: %u TGSI RET(s), want 0",
            r.tgsi.rets);
      CHECK(r.tgsi.loops == 1,
            "hs_fork_ret_in_if: %u loop(s), want 1 (the fork phase body)",
            r.tgsi.loops);
      CHECK(r.tgsi.brks == 2,
            "hs_fork_ret_in_if: %u BRK, want 2 (the ret inside the "
            "conditional and the end of the phase body)", r.tgsi.brks);
      ralloc_free(r.nir);
   }

   /* 3. D3D 的 loop 里的 ret：endloop 之后紧跟 UIF、BRK、ENDIF，跳出传到
    *    阶段的单趟循环。 */
   hs_build_fork_ret_in_loop(&s);
   run_hull_chain("hs_fork_ret_in_loop", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed, "hs_fork_ret_in_loop: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "hs_fork_ret_in_loop: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      CHECK(r.tgsi.rets == 0, "hs_fork_ret_in_loop: %u TGSI RET(s), want 0",
            r.tgsi.rets);
      CHECK(r.tgsi.loops == 2,
            "hs_fork_ret_in_loop: %u loop(s), want 2 (the D3D loop and the "
            "fork phase body)", r.tgsi.loops);
      CHECK(r.tgsi.brks == 3,
            "hs_fork_ret_in_loop: %u BRK, want 3 (the ret inside the D3D "
            "loop, the break that carries it out of the loop, and the end of "
            "the phase body)", r.tgsi.brks);
      /* 第一个 endloop 是 D3D 的那个：紧跟 UIF、BRK、ENDIF。 */
      for (i = 0; i < r.tgsi.num_ops; i++) {
         if (r.tgsi.ops[i] == TGSI_OPCODE_ENDLOOP) {
            endloop = i + 1;
            break;
         }
      }
      {
         unsigned after0 = 0, after1 = 0, after2 = 0;

         if (endloop < r.tgsi.num_ops)
            after0 = r.tgsi.ops[endloop];
         if (endloop + 1 < r.tgsi.num_ops)
            after1 = r.tgsi.ops[endloop + 1];
         if (endloop + 2 < r.tgsi.num_ops)
            after2 = r.tgsi.ops[endloop + 2];
         CHECK(endloop != 0 && endloop + 2 < r.tgsi.num_ops &&
               after0 == TGSI_OPCODE_UIF && after1 == TGSI_OPCODE_BRK &&
               after2 == TGSI_OPCODE_ENDIF,
               "hs_fork_ret_in_loop: after the D3D loop's ENDLOOP (at %u of "
               "%u instructions) the TGSI has %u/%u/%u, want UIF/BRK/ENDIF",
               endloop, r.tgsi.num_ops, after0, after1, after2);
      }
      ralloc_free(r.nir);
   }

   /* 4. 子程序里的返回不变：run_hs_subroutine_tests 的 shader 的阶段以 ret
    *    结束、后面紧跟阶段标记或 label，不算阶段内的返回，子程序里的 RET
    *    照发（那里核 sub_rets）。 */

   /* 5. 没有阶段内返回的外壳与改动前逐条相同：run_hs_phase_tests 的
    *    hs_cp_fork、hs_cp_fork 的 hs_fork_instance_loop 仍分别核 loops 为 0
    *    与 1，语料的语料行不变（run_corpus_tests）。 */

   fprintf(stdout, "hull phase returns: retc, ret in a conditional, ret inside "
                   "a loop\n");
}

static const struct tgsi_token *
translate_tess_io(const unsigned *code,
                  const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *io);
static void
run_hull_chain_io(const char *name, const unsigned *code,
                  const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *io,
                  struct hs_result *r);

static void
run_hs_passthrough_tests(void)
{
   struct hs_stream s;
   struct hs_result r;
   const struct tgsi_token *tokens;

   /* 没有控制点阶段：按 DDI 输入、输出签名（SV_Position）把输入控制点搬到
    * 输出控制点的同一下标。实例数 4 超过输出控制点 2，另有循环。直通在补丁
    * 阶段之前发，后跟一条屏障，补丁阶段收尾另有一条。 */
   D3D11_1DDIARG_SIGNATURE_ENTRY2 pos_in, pos_out;
   D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES pos_sig;

   memset(&pos_in, 0, sizeof pos_in);
   pos_in.SystemValue = D3D10_SB_NAME_POSITION;
   pos_in.Register = 0;
   pos_in.Mask = TGSI_WRITEMASK_XYZW;
   pos_out = pos_in;
   memset(&pos_sig, 0, sizeof pos_sig);
   pos_sig.pInputSignature = &pos_in;
   pos_sig.NumInputSignatureEntries = 1;
   pos_sig.pOutputSignature = &pos_out;
   pos_sig.NumOutputSignatureEntries = 1;

   hs_build_passthrough(&s, 2, 4);
   run_hull_chain_io("hs_implicit_passthrough", hs_finalize(&s), &pos_sig, &r);
   CHECK(!r.xlate_failed, "hs_implicit_passthrough: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "hs_implicit_passthrough: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      nir_variable *in_var =
         find_io_var(r.nir, nir_var_shader_in, VARYING_SLOT_POS);
      nir_variable *out_var =
         find_io_var(r.nir, nir_var_shader_out, VARYING_SLOT_POS);

      CHECK(r.tgsi.dim_indirect_moves == 1,
            "hs_implicit_passthrough: %u passthrough move(s), want 1",
            r.tgsi.dim_indirect_moves);
      CHECK(r.tgsi.loops == 1,
            "hs_implicit_passthrough: %u loop(s), want 1 (4 instances over 2 "
            "control points)", r.tgsi.loops);
      CHECK(r.tgsi.barriers == 2,
            "hs_implicit_passthrough: %u barrier(s), want 2 (after the "
            "passthrough and at the end of the patch phase)",
            r.tgsi.barriers);
      CHECK(in_var != NULL, "hs_implicit_passthrough: no position input");
      CHECK(out_var != NULL, "hs_implicit_passthrough: no position output");
      if (out_var) {
         CHECK(glsl_type_is_array(out_var->type) &&
               glsl_get_length(out_var->type) == 2,
               "hs_implicit_passthrough: output is not a 2-element control "
               "point array");
         CHECK(count_var_intrinsic(r.nir, out_var,
                                   nir_intrinsic_store_deref) == 1,
               "hs_implicit_passthrough: output is not stored once");
      }
      ralloc_free(r.nir);
   }

   /* 有控制点阶段时不补直通。 */
   hs_build_phases(&s, 4, 2, false);
   run_hull_chain("hs_no_passthrough", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed, "hs_no_passthrough: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "hs_no_passthrough: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      CHECK(r.tgsi.dim_indirect_moves == 0,
            "hs_no_passthrough: %u passthrough move(s), want 0",
            r.tgsi.dim_indirect_moves);
      ralloc_free(r.nir);
   }

   /* 签名按字节码生成：没有控制点阶段、也没有 vocp 的声明，输出段为空，
    * 没有要搬的条目，不补直通（不带签名时翻译回错，见
    * run_tess_signature_tests 的 tess_no_signature）。 */
   hs_build_passthrough(&s, 2, 4);
   run_hull_chain("hs_passthrough_no_sig", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed, "hs_passthrough_no_sig: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.tgsi.dim_indirect_moves == 0 && r.tgsi.barriers == 1,
         "hs_passthrough_no_sig: %u move(s), %u barrier(s), want 0/1",
         r.tgsi.dim_indirect_moves, r.tgsi.barriers);
   if (r.nir)
      ralloc_free(r.nir);

   /* 输入 2 个、输出 3 个控制点：直通搬不出第三个控制点，回错写两个数。 */
   hs_program_init(&s, 5);
   hs_standard_decls(&s, 2, 3);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(&s, false, 1);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_hull_chain_io("hs_passthrough_count_mismatch", hs_finalize(&s), &pos_sig,
                      &r);
   CHECK(r.xlate_failed, "hs_passthrough_count_mismatch: did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "input control points (2)") &&
         strstr(r.fail_reason, "output control points (3)"),
         "hs_passthrough_count_mismatch: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject hs_passthrough_count_mismatch: %s\n",
           r.fail_reason ? r.fail_reason : "?");

   /* 补丁阶段读输出控制点（vocp），没有控制点阶段：直通在补丁阶段之前发，
    * 输出控制点已声明，读得到。改前直通在末尾，读 vocp 一律回错。 */
   hs_program_init(&s, 5);
   hs_standard_decls(&s, 2, 2);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(&s, false, 1);
   hs_dcl_output_cp(&s, D3D10_SB_OPERAND_TYPE_OUTPUT, 4, HS_MASK_XYZW);
   hs_mov_output_from_cp(&s, 4, HS_MASK_XYZW,
                         D3D11_SB_OPERAND_TYPE_OUTPUT_CONTROL_POINT, 1, 0);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_hull_chain_io("hs_patch_reads_passthrough", hs_finalize(&s), &pos_sig,
                      &r);
   CHECK(!r.xlate_failed, "hs_patch_reads_passthrough: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.tgsi.dim_indirect_moves == 1,
         "hs_patch_reads_passthrough: %u passthrough move(s), want 1",
         r.tgsi.dim_indirect_moves);
   if (r.nir)
      ralloc_free(r.nir);

   /* 0 个输出控制点（规范 22.3.19 允许）：不补直通，补丁阶段正常翻。 */
   hs_program_init(&s, 5);
   hs_standard_decls(&s, 3, 0);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(&s, false, 3);
   hs_dcl_output_siv(&s, 0, HS_MASK_X,
                     D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR);
   hs_mov_output_imm(&s, 0, HS_MASK_X, 1.0f);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   tokens = translate_tess_io(hs_finalize(&s), &pos_sig);
   CHECK(tokens != NULL, "hs_zero_output_cps: translation failed (%s)",
         dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
   fprintf(stdout, "hs_zero_output_cps: translated=%u\n", tokens != NULL);
   if (tokens)
      FREE((void *)tokens);

   fprintf(stdout, "hull passthrough: implicit control point copy without a "
                   "control point phase\n");
}

/* 回错的边界：控制点数、阶段实例数、三个枚举、还没翻的项。 */
static void
run_hs_reject_tests(void)
{
   struct hs_stream s;
   struct hs_result r;

   /* 输入控制点数 0～33：0 与 33 超出 1～32，其余逐值能翻。 */
   for (unsigned count = 0; count <= 33; count++) {
      char name[64];

      hs_program_init(&s, 5);
      hs_insn0(&s, DX11_SM5_OPCODE_HS_DECLS);
      hs_dcl_shape(&s, DX11_SM5_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT, count);
      hs_dcl_shape(&s, DX11_SM5_OPCODE_DCL_OUTPUT_CONTROL_POINT_COUNT, 2);
      hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
      hs_phase_instance_count(&s, false, 1);
      hs_insn0(&s, D3D10_SB_OPCODE_RET);
      snprintf(name, sizeof name, "hs_input_cp_count_%u", count);
      run_hull_chain(name, hs_finalize(&s), &r);
      if (count == 0 || count > 32) {
         CHECK(r.xlate_failed, "%s: did not fail", name);
         CHECK(r.fail_reason && strstr(r.fail_reason, "must be 1..32"),
               "%s: reason \"%s\"", name, r.fail_reason ? r.fail_reason : "?");
      } else {
         CHECK(!r.xlate_failed, "%s: translation failed (%s)", name,
               r.fail_reason ? r.fail_reason : "?");
         CHECK(r.nir != NULL, "%s: tgsi_to_nir failed (%s)", name,
               r.fail_reason ? r.fail_reason : "?");
      }
      if (r.nir)
         ralloc_free(r.nir);
   }

   /* 输出控制点数 0 与 33：0 合法（规范 22.3.19，外壳可以不输出控制点），
    * 翻译正常；33 超出 0～32 回错。0 个输出控制点的 NIR 由驱动一侧放行，
    * 这里只核翻译。 */
   for (unsigned i = 0; i < 2; i++) {
      unsigned count = i ? 33 : 0;
      char name[64];
      const struct tgsi_token *tokens;

      hs_program_init(&s, 5);
      hs_insn0(&s, DX11_SM5_OPCODE_HS_DECLS);
      hs_dcl_shape(&s, DX11_SM5_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT, 2);
      hs_dcl_shape(&s, DX11_SM5_OPCODE_DCL_OUTPUT_CONTROL_POINT_COUNT, count);
      hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
      hs_phase_instance_count(&s, false, 1);
      hs_insn0(&s, D3D10_SB_OPCODE_RET);
      snprintf(name, sizeof name, "hs_output_cp_count_%u", count);
      tokens = test_translate(hs_finalize(&s), NULL, NULL);
      if (count == 0) {
         CHECK(tokens != NULL, "%s: translation failed (%s)", name,
               dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
      } else {
         CHECK(tokens == NULL, "%s: did not fail", name);
         CHECK(dx10_shader_fatal_reason() &&
               strstr(dx10_shader_fatal_reason(), "must be 0..32"),
               "%s: reason \"%s\"", name,
               dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
      }
      if (tokens)
         FREE((void *)tokens);
   }

   /* 阶段实例数 0 与 33。 */
   for (unsigned i = 0; i < 2; i++) {
      unsigned count = i ? 33 : 0;
      char name[64];

      hs_build_phases(&s, 2, count, false);
      snprintf(name, sizeof name, "hs_instance_count_%u", count);
      run_hull_chain(name, hs_finalize(&s), &r);
      CHECK(r.xlate_failed, "%s: did not fail", name);
      CHECK(r.fail_reason && strstr(r.fail_reason, "must be 1..32"),
            "%s: reason \"%s\"", name, r.fail_reason ? r.fail_reason : "?");
   }

   /* 实例数声明在输出控制点个数之前：算不出实例怎么分。这个程序没有控制点阶段，
    * 第一个补丁阶段之前要补隐式直通，直通要的输出控制点个数也还没声明，翻译在
    * 进补丁阶段时就停（ShaderTGSI_hs.c 的 HS_FORK_PHASE 分支），原因写的是同一件
    * 事：输出控制点个数要先声明。 */
   hs_program_init(&s, 5);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(&s, false, 2);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_hull_chain("hs_instance_before_output_count", hs_finalize(&s), &r);
   CHECK(r.xlate_failed, "hs_instance_before_output_count: did not fail");
   CHECK(r.fail_reason &&
            strstr(r.fail_reason,
                   "must declare dcl_output_control_point_count before"),
         "hs_instance_before_output_count: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* 阶段标记与实例数声明之间夹一个注释类 customdata 块（按 WDK 头的格式手写）：
    * 块不是指令，不提前按 1 个实例打开阶段，实例数声明仍是阶段的第一条。 */
   hs_program_init(&s, 5);
   hs_standard_decls(&s, 2, 2);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_emit(&s, ENCODE_D3D10_SB_CUSTOMDATA_CLASS(D3D10_SB_CUSTOMDATA_COMMENT));
   hs_emit(&s, 3);
   hs_emit(&s, 0x6d6d6f63u);
   hs_phase_instance_count(&s, false, 2);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_hull_chain("hs_comment_before_instance_count", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed,
         "hs_comment_before_instance_count: failed, reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* 实例数声明不在阶段的头上。 */
   hs_program_init(&s, 5);
   hs_standard_decls(&s, 2, 2);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   hs_phase_instance_count(&s, false, 2);
   run_hull_chain("hs_instance_count_late", hs_finalize(&s), &r);
   CHECK(r.xlate_failed, "hs_instance_count_late: did not fail");
   CHECK(r.fail_reason &&
         strstr(r.fail_reason, "first instruction of a fork or join phase"),
         "hs_instance_count_late: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* 合并阶段的实例数声明写进了分叉阶段。 */
   hs_program_init(&s, 5);
   hs_standard_decls(&s, 2, 2);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(&s, true, 2);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_hull_chain("hs_join_count_in_fork", hs_finalize(&s), &r);
   CHECK(r.xlate_failed, "hs_join_count_in_fork: did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "inside a fork phase"),
         "hs_join_count_in_fork: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   /* 原因的两个阶段名不能写反：被声明的是合并，所在的是分叉。 */
   CHECK(r.fail_reason &&
         strstr(r.fail_reason, "join phase instance count declared inside a "
                               "fork phase"),
         "hs_join_count_in_fork: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* 三个枚举的每个值，含 UNDEFINED。域 0～3，划分方式与输出拓扑 0～7。 */
   for (unsigned value = 0; value <= 3; value++) {
      char name[64];

      hs_program_init(&s, 5);
      hs_insn0(&s, DX11_SM5_OPCODE_HS_DECLS);
      hs_dcl_shape(&s, DX11_SM5_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT, 2);
      hs_dcl_shape(&s, DX11_SM5_OPCODE_DCL_OUTPUT_CONTROL_POINT_COUNT, 2);
      hs_dcl_shape(&s, DX11_SM5_OPCODE_DCL_TESS_DOMAIN, value);
      hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
      hs_phase_instance_count(&s, false, 1);
      hs_insn0(&s, D3D10_SB_OPCODE_RET);
      snprintf(name, sizeof name, "hs_tess_domain_%u", value);
      run_hull_chain(name, hs_finalize(&s), &r);
      if (value == 0) {
         CHECK(r.xlate_failed, "%s: did not fail", name);
         CHECK(r.fail_reason && strstr(r.fail_reason, "must be 1..3"),
               "%s: reason \"%s\"", name, r.fail_reason ? r.fail_reason : "?");
      } else {
         CHECK(!r.xlate_failed, "%s: translation failed (%s)", name,
               r.fail_reason ? r.fail_reason : "?");
      }
      if (r.nir)
         ralloc_free(r.nir);
   }

   for (unsigned i = 0; i < 2; i++) {
      D3D10_SB_OPCODE_TYPE type =
         i ? DX11_SM5_OPCODE_DCL_TESS_PARTITIONING :
             DX11_SM5_OPCODE_DCL_TESS_OUTPUT_PRIMITIVE;
      const char *what = i ? "partitioning" : "output_primitive";

      for (unsigned value = 0; value <= 7; value++) {
         char name[64];

         hs_program_init(&s, 5);
         hs_insn0(&s, DX11_SM5_OPCODE_HS_DECLS);
         hs_dcl_shape(&s, DX11_SM5_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT, 2);
         hs_dcl_shape(&s, DX11_SM5_OPCODE_DCL_OUTPUT_CONTROL_POINT_COUNT, 2);
         hs_dcl_shape(&s, DX11_SM5_OPCODE_DCL_TESS_DOMAIN,
                      D3D11_SB_TESSELLATOR_DOMAIN_TRI);
         hs_dcl_shape(&s, type, value);
         hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
         hs_phase_instance_count(&s, false, 1);
         hs_insn0(&s, D3D10_SB_OPCODE_RET);
         snprintf(name, sizeof name, "hs_tess_%s_%u", what, value);
         run_hull_chain(name, hs_finalize(&s), &r);
         if (value == 0 || value > 4) {
            CHECK(r.xlate_failed, "%s: did not fail", name);
            CHECK(r.fail_reason && strstr(r.fail_reason, "must be 1..4"),
                  "%s: reason \"%s\"", name,
                  r.fail_reason ? r.fail_reason : "?");
         } else {
            CHECK(!r.xlate_failed, "%s: translation failed (%s)", name,
                  r.fail_reason ? r.fail_reason : "?");
         }
         if (r.nir)
            ralloc_free(r.nir);
      }
   }

   /* 2 的幂划分不发 TCS_TESS_FACTOR_ROUND_TO_POW2：D3D11 细分器把 2 的幂划分当作
    * 整数划分（Microsoft 参考细分器 tessellator.cpp："pow2 or integer, round to
    * next int (hw doesn't care about pow2 distinction)"），外壳不改因子。开发板
    * 缺省模式下按 2 的幂取整时 tess_domain_so 的 tri/pow2/fac-distinct 出 246 条、
    * 参照 WARP 是 135 条（与整数划分相同）。 */
   hs_program_init(&s, 5);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_DECLS);
   hs_dcl_shape(&s, DX11_SM5_OPCODE_DCL_OUTPUT_CONTROL_POINT_COUNT, 2);
   hs_dcl_shape(&s, DX11_SM5_OPCODE_DCL_TESS_PARTITIONING,
                D3D11_SB_TESSELLATOR_PARTITIONING_POW2);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(&s, false, 1);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   {
      const struct tgsi_token *tokens;
      struct tgsi_parse_context ctx;
      unsigned pow2 = 0;

      tokens = test_translate(hs_finalize(&s), NULL, NULL);
      CHECK(tokens != NULL, "hs_pow2_property: translation failed (%s)",
            dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
      if (tokens) {
         if (tgsi_parse_init(&ctx, tokens) == TGSI_PARSE_OK) {
            while (!tgsi_parse_end_of_tokens(&ctx)) {
               tgsi_parse_token(&ctx);
               if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_PROPERTY &&
                   ctx.FullToken.FullProperty.Property.PropertyName ==
                      TGSI_PROPERTY_TCS_TESS_FACTOR_ROUND_TO_POW2)
                  pow2 = ctx.FullToken.FullProperty.u[0].Data;
            }
            tgsi_parse_free(&ctx);
         }
         FREE((void *)tokens);
      }
      CHECK(pow2 == 0, "hs_pow2_property: TCS_TESS_FACTOR_ROUND_TO_POW2 = %u, "
            "want 0 (D3D11 treats pow2 partitioning as integer)", pow2);
   }

   /* 细分因子写法的回错：细分因子写在控制点阶段、写掩码不是 .x、
    * dcl_indexrange 的 .x 同时盖到细分因子与补丁常量上。 */
   hs_program_init(&s, 5);
   hs_standard_decls(&s, 2, 2);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_CONTROL_POINT_PHASE);
   hs_dcl_output_siv(&s, 0, D3D10_SB_OPERAND_4_COMPONENT_MASK_X,
                     D3D11_SB_NAME_FINAL_TRI_INSIDE_TESSFACTOR);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_hull_chain("hs_factor_in_cp_phase", hs_finalize(&s), &r);
   CHECK(r.xlate_failed, "hs_factor_in_cp_phase: did not fail");
   CHECK(r.fail_reason &&
         strstr(r.fail_reason, "outside a fork or join phase"),
         "hs_factor_in_cp_phase: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   hs_program_init(&s, 5);
   hs_standard_decls(&s, 2, 2);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(&s, false, 1);
   hs_dcl_output_siv(&s, 0, D3D10_SB_OPERAND_4_COMPONENT_MASK_X |
                             D3D10_SB_OPERAND_4_COMPONENT_MASK_Y,
                     D3D11_SB_NAME_FINAL_TRI_INSIDE_TESSFACTOR);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_hull_chain("hs_factor_mask_xy", hs_finalize(&s), &r);
   CHECK(r.xlate_failed, "hs_factor_mask_xy: did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "factors are scalar"),
         "hs_factor_mask_xy: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* .x 同时盖到细分因子 o0 与补丁常量 o1 的范围：补丁常量映射表按分量
    * 落点，带下标的写逐个寄存器展开，各落到自己的输出（与 dxbc-spirv 的
    * handleDclIndexRange 按分量分派相同），不再回错。 */
   hs_program_init(&s, 5);
   hs_standard_decls(&s, 2, 2);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(&s, false, 1);
   hs_dcl_output_siv(&s, 0, D3D10_SB_OPERAND_4_COMPONENT_MASK_X,
                     D3D11_SB_NAME_FINAL_TRI_INSIDE_TESSFACTOR);
   hs_dcl_output_cp(&s, D3D10_SB_OPERAND_TYPE_OUTPUT, 1, HS_MASK_X);
   hs_dcl_index_range(&s, 0, 2);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_hull_chain("hs_index_range_mixed", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed, "hs_index_range_mixed: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir)
      ralloc_free(r.nir);

   hs_program_init(&s, 4);
   hs_finalize(&s);
   run_hull_chain("hs_4_0", hs_finalize(&s), &r);
   CHECK(r.xlate_failed, "hs_4_0: did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "5.0 only"),
         "hs_4_0: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");

   fprintf(stdout, "hull rejects: control point counts, phase instances, "
                   "the three tessellation enums, factor placement and "
                   "index ranges\n");
}

/* -------------------------------------------------------------------------
 * 细分因子输出的排列表。按 D3D 的系统值名字逐个声明并写一个
 * 与寄存器号绑定的常量，核 NIR 的 tess_level_outer/inner 分量。表与
 * rk3588gpu-win/docs/d3d11/sm5/hull/design.md 的"细分因子的排列"一节一致。
 * ------------------------------------------------------------------------- */

struct hs_factor_entry {
   unsigned reg;                  /* D3D 输出寄存器号（o#.x） */
   D3D10_SB_NAME name;            /* D3D 的细分因子系统值名字 */
   bool inner;                    /* 落到 TESSINNER 还是 TESSOUTER */
   unsigned component;            /* TESSINNER/TESSOUTER 的哪一位（0～3） */
};

struct hs_factor_case {
   const char *name;
   unsigned domain;
   const struct hs_factor_entry *entries;
   unsigned nr_entries;
   unsigned nr_outer;
   unsigned nr_inner;
};

static float
hs_factor_value(const struct hs_factor_entry *e)
{
   /* 内部因子从 10 起、外部因子从 1 起：换位会被值对不上发现。两个范围
    * 都在 D3D 的上限 64 以内，避免被 tgsi_to_nir 的 TESS_FACTOR_MAX 夹掉。 */
   return e->inner ? 10.0f + (float)e->reg : (float)e->reg + 1.0f;
}

static bool
hs_factor_stored(const int *indices, const unsigned *bits, unsigned count,
                 const struct hs_factor_entry *e)
{
   unsigned i;

   for (i = 0; i < count; i++) {
      if (indices[i] == (int)e->component &&
          bits[i] == float_bits(hs_factor_value(e)))
         return true;
   }
   return false;
}

/* 声明段按给定的域与划分方式。因子表与域无关，但按真实字节码给对域；
 * 划分方式决定 tgsi_to_nir 给因子加的夹取与取整。 */
static void
hs_decls_with_shape(struct hs_stream *s, unsigned in_cps, unsigned out_cps,
                    unsigned domain, unsigned partitioning)
{
   hs_insn0(s, DX11_SM5_OPCODE_HS_DECLS);
   hs_dcl_shape(s, DX11_SM5_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT, in_cps);
   hs_dcl_shape(s, DX11_SM5_OPCODE_DCL_OUTPUT_CONTROL_POINT_COUNT, out_cps);
   hs_dcl_shape(s, DX11_SM5_OPCODE_DCL_TESS_DOMAIN, domain);
   hs_dcl_shape(s, DX11_SM5_OPCODE_DCL_TESS_PARTITIONING, partitioning);
   hs_dcl_shape(s, DX11_SM5_OPCODE_DCL_TESS_OUTPUT_PRIMITIVE,
                D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
}

static void
hs_decls_with_domain(struct hs_stream *s, unsigned in_cps, unsigned out_cps,
                     unsigned domain)
{
   hs_decls_with_shape(s, in_cps, out_cps, domain,
                       D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER);
}

static void
hs_build_factor_table_part(struct hs_stream *s,
                           const struct hs_factor_case *c,
                           unsigned partitioning)
{
   unsigned i;

   hs_program_init(s, 5);
   hs_decls_with_shape(s, 2, 4, c->domain, partitioning);
   hs_insn0(s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(s, false, 1);
   for (i = 0; i < c->nr_entries; i++)
      hs_dcl_output_siv(s, c->entries[i].reg, HS_MASK_X, c->entries[i].name);
   for (i = 0; i < c->nr_entries; i++)
      hs_mov_output_imm(s, c->entries[i].reg, HS_MASK_X,
                        hs_factor_value(&c->entries[i]));
   hs_insn0(s, D3D10_SB_OPCODE_RET);
   hs_finalize(s);
}

/* 声明段按给定的域。因子表与域无关，但按真实字节码给对域。 */
static void
hs_build_factor_table(struct hs_stream *s, const struct hs_factor_case *c)
{
   unsigned i;

   hs_program_init(s, 5);
   hs_decls_with_domain(s, 2, 4, c->domain);
   hs_insn0(s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(s, false, 1);
   for (i = 0; i < c->nr_entries; i++)
      hs_dcl_output_siv(s, c->entries[i].reg, HS_MASK_X,
                        c->entries[i].name);
   for (i = 0; i < c->nr_entries; i++)
      hs_mov_output_imm(s, c->entries[i].reg, HS_MASK_X,
                        hs_factor_value(&c->entries[i]));
   hs_insn0(s, D3D10_SB_OPCODE_RET);
   hs_finalize(s);
}

static void
run_hs_factor_table_tests(void)
{
   static const struct hs_factor_entry tri[] = {
      {0, D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR, false, 0},
      {1, D3D11_SB_NAME_FINAL_TRI_V_EQ_0_EDGE_TESSFACTOR, false, 1},
      {2, D3D11_SB_NAME_FINAL_TRI_W_EQ_0_EDGE_TESSFACTOR, false, 2},
      {3, D3D11_SB_NAME_FINAL_TRI_INSIDE_TESSFACTOR,      true,  0},
   };
   static const struct hs_factor_entry quad[] = {
      {0, D3D11_SB_NAME_FINAL_QUAD_U_EQ_0_EDGE_TESSFACTOR, false, 0},
      {1, D3D11_SB_NAME_FINAL_QUAD_V_EQ_0_EDGE_TESSFACTOR, false, 1},
      {2, D3D11_SB_NAME_FINAL_QUAD_U_EQ_1_EDGE_TESSFACTOR, false, 2},
      {3, D3D11_SB_NAME_FINAL_QUAD_V_EQ_1_EDGE_TESSFACTOR, false, 3},
      {4, D3D11_SB_NAME_FINAL_QUAD_U_INSIDE_TESSFACTOR,    true,  0},
      {5, D3D11_SB_NAME_FINAL_QUAD_V_INSIDE_TESSFACTOR,    true,  1},
   };
   static const struct hs_factor_entry isoline[] = {
      {0, D3D11_SB_NAME_FINAL_LINE_DENSITY_TESSFACTOR, false, 0},
      {1, D3D11_SB_NAME_FINAL_LINE_DETAIL_TESSFACTOR,  false, 1},
   };
   static const struct hs_factor_case cases[] = {
      {"hs_factor_table_tri", D3D11_SB_TESSELLATOR_DOMAIN_TRI,
       tri, ARRAY_SIZE(tri), 3, 1},
      {"hs_factor_table_quad", D3D11_SB_TESSELLATOR_DOMAIN_QUAD,
       quad, ARRAY_SIZE(quad), 4, 2},
      {"hs_factor_table_isoline", D3D11_SB_TESSELLATOR_DOMAIN_ISOLINE,
       isoline, ARRAY_SIZE(isoline), 2, 0},
   };
   struct hs_stream s;
   struct hs_result r;
   unsigned c;

   for (c = 0; c < ARRAY_SIZE(cases); c++) {
      const struct hs_factor_case *k = &cases[c];

      hs_build_factor_table(&s, k);
      run_hull_chain(k->name, hs_finalize(&s), &r);
      CHECK(!r.xlate_failed, "%s: translation failed (%s)", k->name,
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.nir != NULL, "%s: tgsi_to_nir failed (%s)", k->name,
            r.fail_reason ? r.fail_reason : "?");
      if (!r.nir)
         continue;

      {
         nir_variable *outer = find_io_var(r.nir, nir_var_shader_out,
                                           VARYING_SLOT_TESS_LEVEL_OUTER);
         nir_variable *inner = find_io_var(r.nir, nir_var_shader_out,
                                           VARYING_SLOT_TESS_LEVEL_INNER);
         int indices[8];
         unsigned bits[8];
         unsigned i, count;

         if (k->nr_outer) {
            CHECK(outer != NULL, "%s: no tess_level_outer output", k->name);
            if (outer) {
               /* tgsi_to_nir 把 TESSOUTER 固定声明成四个分量、TESSINNER 固定
                * 两个（与域无关），实际写几个分量由 store 数核。 */
               CHECK(glsl_type_is_array(outer->type) &&
                     glsl_get_length(outer->type) == 4,
                     "%s: outer level output is not a 4-element array",
                     k->name);
               count = collect_var_stores(r.nir, outer, indices, bits,
                                          ARRAY_SIZE(indices));
               CHECK(count == k->nr_outer,
                     "%s: %u outer level stores, want %u", k->name, count,
                     k->nr_outer);
               for (i = 0; i < k->nr_entries; i++) {
                  if (k->entries[i].inner)
                     continue;
                  CHECK(hs_factor_stored(indices, bits, count,
                                         &k->entries[i]),
                        "%s: D3D o%u (%u) is not stored to "
                        "tess_level_outer[%u] with value %f", k->name,
                        k->entries[i].reg, (unsigned)k->entries[i].name,
                        k->entries[i].component,
                        hs_factor_value(&k->entries[i]));
               }
            }
         }

         if (k->nr_inner) {
            CHECK(inner != NULL, "%s: no tess_level_inner output", k->name);
            if (inner) {
               CHECK(glsl_type_is_array(inner->type) &&
                     glsl_get_length(inner->type) == 2,
                     "%s: inner level output is not a 2-element array",
                     k->name);
               count = collect_var_stores(r.nir, inner, indices, bits,
                                          ARRAY_SIZE(indices));
               CHECK(count == k->nr_inner,
                     "%s: %u inner level stores, want %u", k->name, count,
                     k->nr_inner);
               for (i = 0; i < k->nr_entries; i++) {
                  if (!k->entries[i].inner)
                     continue;
                  CHECK(hs_factor_stored(indices, bits, count,
                                         &k->entries[i]),
                        "%s: D3D o%u (%u) is not stored to "
                        "tess_level_inner[%u] with value %f", k->name,
                        k->entries[i].reg, (unsigned)k->entries[i].name,
                        k->entries[i].component,
                        hs_factor_value(&k->entries[i]));
               }
            }
         }

         ralloc_free(r.nir);
      }
   }

   fprintf(stdout, "hull factor table: tri, quad and isoline factors land in "
                   "the documented NIR components\n");
}

/* -------------------------------------------------------------------------
 * 细分因子经 src/poly 改写后的落点。
 *
 * 上一条用例核的是 tgsi_to_nir 落成的 tess_level_outer/inner 分量。这里再
 * 核一步：poly_nir_lower_tcs 把外壳转为计算程序时，因子写进 tess 参数缓冲
 * 的固定槽（src/poly/geometry.h 的 poly_tcs_out_offs_el：outer 0～3、
 * inner 4～5，以 float 为单位）。同一个程序也进 panfrost 编译，证明整条
 * 链——D3D 字节码、TGSI、NIR、poly 改写、Valhall 二进制——都在。
 * ------------------------------------------------------------------------- */

/* 域 × 划分方式的十二个组合。四档都核原样的常量值：2 的幂划分与整数划分一样不改
 * 因子（D3D11 细分器把 2 的幂当作整数划分，见 ShaderTGSI_hs.c 的
 * hs_dcl_tess_shape）。用例的因子（hs_factor_value）有 3、5、10 这类不是 2 的幂的
 * 值，外壳若再按 2 的幂取整会被这里发现。 */
static const struct {
   const char *tag;
   unsigned partitioning;
} hs_poly_partitions[] = {
   {"integer", D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER},
   {"pow2", D3D11_SB_TESSELLATOR_PARTITIONING_POW2},
   {"frac_odd", D3D11_SB_TESSELLATOR_PARTITIONING_FRACTIONAL_ODD},
   {"frac_even", D3D11_SB_TESSELLATOR_PARTITIONING_FRACTIONAL_EVEN},
};

/* 追 mov；fmin(值, 上限) 是 tgsi_to_nir 给每个因子加的夹取，两边都是常量
 * 时取小的那个。追不出来返回 false。 */
static bool
hs_poly_value_bits(nir_scalar sc, unsigned *bits)
{
   nir_load_const_instr *lc;
   nir_alu_instr *alu;

   sc = nir_scalar_chase_movs(sc);
   lc = nir_scalar_as_load_const(sc);
   if (lc) {
      *bits = lc->value[0].u32;
      return true;
   }

   alu = nir_scalar_as_alu(sc);
   if (alu && alu->op == nir_op_fmin) {
      unsigned a, b;

      if (hs_poly_value_bits(
             nir_get_scalar(alu->src[0].src.ssa, alu->src[0].swizzle[0]), &a) &&
          hs_poly_value_bits(
             nir_get_scalar(alu->src[1].src.ssa, alu->src[1].swizzle[0]), &b)) {
         float fa, fb, m;

         memcpy(&fa, &a, sizeof fa);
         memcpy(&fb, &b, sizeof fb);
         m = MIN2(fa, fb);
         memcpy(bits, &m, sizeof m);
         return true;
      }
   }
   return false;
}

/* poly 改写后的外壳：按槽收因子写。槽号取自地址里的常量偏移，见
 * ShaderTestHarness.c 的 tess_factor_slot。 */
static void
hs_poly_check_factor_stores(const char *name, nir_shader *low,
                            const struct hs_factor_case *k)
{
   unsigned stores[6] = {0};
   unsigned bits[6] = {0};
   bool have_bits[6] = {0};

   nir_foreach_function_impl(impl, low) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            nir_intrinsic_instr *intr;
            unsigned slot;

            if (instr->type != nir_instr_type_intrinsic)
               continue;
            intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_global ||
                intr->src[0].ssa->bit_size != 32)
               continue;
            if (!tess_factor_slot(intr->src[1].ssa, &slot))
               continue;

            stores[slot]++;
            {
               unsigned b;

               if (hs_poly_value_bits(nir_get_scalar(intr->src[0].ssa, 0), &b)) {
                  bits[slot] = b;
                  have_bits[slot] = true;
               }
            }
         }
      }
   }

   for (unsigned i = 0; i < k->nr_entries; i++) {
      const struct hs_factor_entry *e = &k->entries[i];
      unsigned slot = e->inner ? 4 + e->component : e->component;

      CHECK(stores[slot] == 1,
            "%s: D3D o%u (system value %u) lands in poly factor slot %u %u "
            "time(s), want exactly 1", name, e->reg, (unsigned)e->name, slot,
            stores[slot]);
      if (stores[slot] == 1) {
         float want = hs_factor_value(e);

         CHECK(have_bits[slot],
               "%s: poly factor slot %u does not hold a constant", name, slot);
         if (have_bits[slot])
            CHECK(bits[slot] == float_bits(want),
                  "%s: poly factor slot %u holds 0x%08x, want %f", name, slot,
                  bits[slot], want);
      }
   }

   /* 没声明的槽不该有写。 */
   for (unsigned slot = 0; slot < 6; slot++) {
      bool expected = false;

      for (unsigned i = 0; i < k->nr_entries; i++)
         if ((k->entries[i].inner ? 4 + k->entries[i].component :
                                    k->entries[i].component) == slot)
            expected = true;
      CHECK(expected || stores[slot] == 0,
            "%s: poly factor slot %u written but no D3D factor maps to it",
            name, slot);
   }
}

static void
run_hs_poly_factor_tests(void)
{
   static const struct hs_factor_entry tri[] = {
      {0, D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR, false, 0},
      {1, D3D11_SB_NAME_FINAL_TRI_V_EQ_0_EDGE_TESSFACTOR, false, 1},
      {2, D3D11_SB_NAME_FINAL_TRI_W_EQ_0_EDGE_TESSFACTOR, false, 2},
      {3, D3D11_SB_NAME_FINAL_TRI_INSIDE_TESSFACTOR,      true,  0},
   };
   static const struct hs_factor_entry quad[] = {
      {0, D3D11_SB_NAME_FINAL_QUAD_U_EQ_0_EDGE_TESSFACTOR, false, 0},
      {1, D3D11_SB_NAME_FINAL_QUAD_V_EQ_0_EDGE_TESSFACTOR, false, 1},
      {2, D3D11_SB_NAME_FINAL_QUAD_U_EQ_1_EDGE_TESSFACTOR, false, 2},
      {3, D3D11_SB_NAME_FINAL_QUAD_V_EQ_1_EDGE_TESSFACTOR, false, 3},
      {4, D3D11_SB_NAME_FINAL_QUAD_U_INSIDE_TESSFACTOR,    true,  0},
      {5, D3D11_SB_NAME_FINAL_QUAD_V_INSIDE_TESSFACTOR,    true,  1},
   };
   static const struct hs_factor_entry isoline[] = {
      {0, D3D11_SB_NAME_FINAL_LINE_DENSITY_TESSFACTOR, false, 0},
      {1, D3D11_SB_NAME_FINAL_LINE_DETAIL_TESSFACTOR,  false, 1},
   };
   static const struct hs_factor_case cases[] = {
      {"hs_poly_factor_tri", D3D11_SB_TESSELLATOR_DOMAIN_TRI, tri,
       ARRAY_SIZE(tri), 3, 1},
      {"hs_poly_factor_quad", D3D11_SB_TESSELLATOR_DOMAIN_QUAD, quad,
       ARRAY_SIZE(quad), 4, 2},
      {"hs_poly_factor_isoline", D3D11_SB_TESSELLATOR_DOMAIN_ISOLINE,
       isoline, ARRAY_SIZE(isoline), 2, 0},
   };
   struct hs_stream s;
   unsigned c, p, compiled = 0;

   for (c = 0; c < ARRAY_SIZE(cases); c++) {
      for (p = 0; p < ARRAY_SIZE(hs_poly_partitions); p++) {
         const struct hs_factor_case *k = &cases[c];
         struct hs_result r;
         struct tess_pan_result t;
         char name[96];
         nir_shader *low;

         snprintf(name, sizeof name, "%s_%s", k->name, hs_poly_partitions[p].tag);
         hs_build_factor_table_part(&s, k, hs_poly_partitions[p].partitioning);
         run_hull_chain(name, hs_finalize(&s), &r);
         CHECK(!r.xlate_failed, "%s: translation failed (%s)", name,
               r.fail_reason ? r.fail_reason : "?");
         CHECK(r.nir != NULL, "%s: tgsi_to_nir failed (%s)", name,
               r.fail_reason ? r.fail_reason : "?");
         if (!r.nir)
            continue;

         low = nir_shader_clone(NULL, r.nir);
         tess_lower_tcs(low);
         nir_validate_shader(low, "D11-SM5.T6 test: hull after poly");
         hs_poly_check_factor_stores(name, low, k);
         ralloc_free(low);

         CHECK(compile_tcs_panfrost(r.nir, &t),
               "%s: the hull program did not compile through poly and panfrost",
               name);
         CHECK(t.prog.bytes > 0, "%s: empty panfrost binary for the hull program",
               name);
         CHECK(t.workgroup[0] == 4, "%s: workgroup.x %u, want 4 (the declared "
               "output control points)", name, t.workgroup[0]);
         compiled++;
         ralloc_free(r.nir);
      }
   }

   CHECK(compiled == ARRAY_SIZE(cases) * ARRAY_SIZE(hs_poly_partitions),
         "hull poly factor table: only %u of %u programs compiled", compiled,
         (unsigned)(ARRAY_SIZE(cases) * ARRAY_SIZE(hs_poly_partitions)));
   fprintf(stdout, "hull poly factor table: 3 domains x 4 partitionings land in "
                   "the documented poly slots and compile through panfrost\n");
}

/* 补丁常量输出：补丁阶段里的普通 dcl_output 落成 TGSI_SEMANTIC_PATCH，逐
 * 分量写合成一个 vec4 输出。 */
static void
run_hs_patch_output_tests(void)
{
   struct hs_stream s;
   struct hs_result r;
   nir_variable *var;
   int indices[8];
   unsigned bits[8];
   unsigned count;

   hs_program_init(&s, 5);
   hs_standard_decls(&s, 2, 2);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(&s, false, 1);
   hs_dcl_output_cp(&s, D3D10_SB_OPERAND_TYPE_OUTPUT, 4, HS_MASK_X);
   hs_mov_output_imm(&s, 4, HS_MASK_X, 3.0f);
   hs_dcl_output_cp(&s, D3D10_SB_OPERAND_TYPE_OUTPUT, 4, HS_MASK_Y);
   hs_mov_output_imm(&s, 4, HS_MASK_Y, 4.0f);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_hull_chain("hs_patch_output", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed, "hs_patch_output: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "hs_patch_output: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (!r.nir)
      return;

   var = find_io_var(r.nir, nir_var_shader_out, VARYING_SLOT_PATCH0 + 4);
   CHECK(var != NULL, "hs_patch_output: no PATCH4 output");
   if (var) {
      CHECK(var->data.patch, "hs_patch_output: PATCH4 is not a patch variable");
      CHECK(!var->data.compact, "hs_patch_output: PATCH4 is compact");
      CHECK(!glsl_type_is_array(var->type),
            "hs_patch_output: PATCH4 is an array");
      count = collect_var_stores(r.nir, var, indices, bits,
                                 ARRAY_SIZE(indices));
      CHECK(count == 2, "hs_patch_output: %u store(s), want 2", count);
      /* 补丁常量写的是输出寄存器的载入，不是立即数，所以不核位形；两个
       * 分量各写一次由 store 数与 patch_outputs_written 的位核。 */
      CHECK(r.nir->info.patch_outputs_written & BITFIELD_BIT(4),
            "hs_patch_output: PATCH4 missing from patch_outputs_written (0x%x)",
            r.nir->info.patch_outputs_written);
   }

   ralloc_free(r.nir);
   fprintf(stdout, "hull patch outputs: component writes merge into one "
                   "PATCH output\n");
}

/* 带下标的输出写：dcl_indexrange 覆盖两个因子输出，o[r0.x + 0] 展开成两条
 * 逐槽条件写，因子还是落进 TESSOUTER 的前两位。 */
static void
run_hs_indexed_output_tests(void)
{
   struct hs_stream s;
   struct hs_result r;
   nir_variable *outer;
   int indices[8];
   unsigned bits[8];
   unsigned count;

   hs_program_init(&s, 5);
   hs_standard_decls(&s, 2, 4);
   hs_dcl_input_cp(&s, D3D10_SB_OPERAND_TYPE_INPUT, 2, 0, HS_MASK_XYZW);
   hs_dcl_output_cp(&s, D3D10_SB_OPERAND_TYPE_OUTPUT, 0, HS_MASK_XYZW);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_CONTROL_POINT_PHASE);
   hs_mov_output_from_input(&s, 0, 0, 0, HS_MASK_XYZW);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(&s, false, 2);
   hs_dcl_input_id(&s, D3D11_SB_OPERAND_TYPE_INPUT_FORK_INSTANCE_ID);
   hs_dcl_input_cp(&s, D3D11_SB_OPERAND_TYPE_INPUT_CONTROL_POINT, 2, 0,
                   HS_MASK_X);
   hs_dcl_output_siv(&s, 0, HS_MASK_X,
                     D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR);
   hs_dcl_output_siv(&s, 1, HS_MASK_X,
                     D3D11_SB_NAME_FINAL_TRI_V_EQ_0_EDGE_TESSFACTOR);
   hs_dcl_dword(&s, D3D10_SB_OPCODE_DCL_TEMPS, 1);
   hs_dcl_index_range(&s, 0, 2);
   hs_mov_temp_from_id(&s, 0, D3D11_SB_OPERAND_TYPE_INPUT_FORK_INSTANCE_ID);
   hs_mov_indexed_output_imm(&s, 0, 0, 5.0f);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_hull_chain("hs_indexed_output", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed, "hs_indexed_output: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "hs_indexed_output: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   /* 补丁阶段自己的条件块一条，两个因子槽各一条。 */
   CHECK(r.tgsi.uifs == 3, "hs_indexed_output: %u conditional(s), want 3",
         r.tgsi.uifs);
   CHECK(r.tgsi.output_src_reads == 0,
         "hs_indexed_output: %u output source read(s), want 0",
         r.tgsi.output_src_reads);
   if (r.nir) {
      outer = find_io_var(r.nir, nir_var_shader_out,
                          VARYING_SLOT_TESS_LEVEL_OUTER);
      CHECK(outer != NULL, "hs_indexed_output: no tess_level_outer output");
      if (outer) {
         count = collect_var_stores(r.nir, outer, indices, bits,
                                    ARRAY_SIZE(indices));
         CHECK(count == 2, "hs_indexed_output: %u outer level store(s), want 2",
               count);
      }
      ralloc_free(r.nir);
   }

   fprintf(stdout, "hull indexed output writes: one indexed store expands to "
                   "one conditional write per factor slot\n");
}

/* 探针 tess_primid 的外壳，fxc  按 /T hs_5_0 /E pid_hs
 * /Qstrip_reflect /Qstrip_debug 编出，65 个字（开发板上同一份源码经
 * d3dcompiler 编出的也是 65 个字）。源码：
 *
 *   struct HullConst {
 *     float outer[3] : SV_TessFactor;        // o0.x o1.x o2.x
 *     float inner[1] : SV_InsideTessFactor;  // o3.x
 *     float hspid    : TEXCOORD0;            // o0.y
 *   };
 *   [domain("tri")][partitioning("integer")][outputtopology("triangle_cw")]
 *   [outputcontrolpoints(3)][patchconstantfunc("pid_hc")]
 *
 * 补丁常量 hspid 被 fxc 打包进因子寄存器 o0 空着的 .y，声明段因此是
 * dcl_output_siv o0.x 之后的 dcl_output o0.y（另有一条 dcl_indexrange o0.x 3）。
 * 不放进制式语料（ShaderSM5_corpus.h）是因为语料源码不在 mesa 树里。
 */
static const unsigned hs_shared_output[] = {
    0x00030050, 0x00000041, 0x01000071, 0x01001893, 0x01001894,
    0x01001095, 0x01000896, 0x01001897, 0x0100086a, 0x01000073,
    0x02000099, 0x00000003, 0x0200005f, 0x00017000, 0x04000067,
    0x00102012, 0x00000000, 0x00000011, 0x04000067, 0x00102012,
    0x00000001, 0x00000012, 0x04000067, 0x00102012, 0x00000002,
    0x00000013, 0x02000068, 0x00000001, 0x0400005b, 0x00102012,
    0x00000000, 0x00000003, 0x04000036, 0x00100012, 0x00000000,
    0x0001700a, 0x06000036, 0x00902012, 0x0010000a, 0x00000000,
    0x00004001, 0x40800000, 0x0100003e, 0x01000073, 0x04000067,
    0x00102012, 0x00000003, 0x00000014, 0x05000036, 0x00102012,
    0x00000003, 0x00004001, 0x40800000, 0x0100003e, 0x01000073,
    0x0200005f, 0x0000b000, 0x03000065, 0x00102022, 0x00000000,
    0x04000056, 0x00102022, 0x00000000, 0x0000b001, 0x0100003e,
};

/* 细分因子与补丁常量占同一个输出寄存器的不同分量。D3D11 允许这样写，fxc 会把
 * 补丁常量打包到因子寄存器空着的分量上（见 hs_shared_output 上方的源码），两个
 * 用途因此各得一个 TGSI 输出：因子落 TESSOUTER/TESSINNER，补丁常量落
 * TGSI_SEMANTIC_PATCH。开发板上 tess_primid 的 CreateHullShader 曾报
 * 0x8007000e（同一输出"既是因子又是补丁常量"），走的就是这条声明。
 *
 * 两条负向：补丁常量声明到因子占的 .x 上仍然拒；一笔写同时盖住 .x 与补丁常量的
 * 分量也拒——一个目的落不到两个 TGSI 输出。 */
static void
run_hs_shared_output_tests(void)
{
   struct hs_stream s;
   struct hs_result r;
   nir_variable *outer, *patch0;
   int indices[16];
   unsigned bits[16];
   unsigned count;

   /* 真实字节码：因子 o0.x 与补丁常量 o0.y 共存，整链翻到 NIR 并进 panfrost。 */
   run_hull_chain("hs_shared_output", hs_shared_output, &r);
   CHECK(!r.xlate_failed, "hs_shared_output: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "hs_shared_output: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   /* 三个输出：TESSOUTER（三条边因子）、TESSINNER（内部因子）、PATCH0（补丁
    * 常量 o0 的那一份）。 */
   CHECK(r.tgsi.output_decls == 3,
         "hs_shared_output: %u TGSI output declaration(s), want 3",
         r.tgsi.output_decls);
   if (r.nir) {
      struct tess_pan_result tp;

      outer = find_io_var(r.nir, nir_var_shader_out,
                          VARYING_SLOT_TESS_LEVEL_OUTER);
      CHECK(outer != NULL, "hs_shared_output: no tess_level_outer output");
      if (outer) {
         count = collect_var_stores(r.nir, outer, indices, bits,
                                    ARRAY_SIZE(indices));
         CHECK(count >= 3, "hs_shared_output: %u outer level store(s), want at "
                           "least 3", count);
      }
      patch0 = find_io_var(r.nir, nir_var_shader_out, VARYING_SLOT_PATCH0);
      CHECK(patch0 != NULL,
            "hs_shared_output: no PATCH0 output for the patch constant on the "
            "factor register");
      if (patch0) {
         count = collect_var_stores(r.nir, patch0, indices, bits,
                                    ARRAY_SIZE(indices));
         CHECK(count == 1, "hs_shared_output: %u patch constant store(s), want "
                           "1", count);
      }
      CHECK(compile_tcs_panfrost(r.nir, &tp),
            "hs_shared_output: the hull program did not compile through poly "
            "and panfrost");
      CHECK(tp.prog.bytes > 0, "hs_shared_output: empty panfrost binary");
      ralloc_free(r.nir);
   }

   /* 负向一：补丁常量声明到因子占的 .x。 */
   hs_program_init(&s, 5);
   hs_standard_decls(&s, 2, 3);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(&s, false, 1);
   hs_dcl_output_siv(&s, 0, HS_MASK_X,
                     D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR);
   hs_dcl_output_cp(&s, D3D10_SB_OPERAND_TYPE_OUTPUT, 0, HS_MASK_X);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_hull_chain("hs_shared_output_same_component", hs_finalize(&s), &r);
   CHECK(r.xlate_failed,
         "hs_shared_output_same_component: did not fail");
   CHECK(r.fail_reason &&
            strstr(r.fail_reason, "in the same component"),
         "hs_shared_output_same_component: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir)
      ralloc_free(r.nir);

   /* 一笔写同时盖住 .x 的因子与 .y 的补丁常量：按补丁常量映射表逐分量
    * 落点，因子与补丁常量各存一次。 */
   hs_program_init(&s, 5);
   hs_standard_decls(&s, 2, 3);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(&s, false, 1);
   hs_dcl_output_siv(&s, 0, HS_MASK_X,
                     D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR);
   hs_dcl_output_cp(&s, D3D10_SB_OPERAND_TYPE_OUTPUT, 0, HS_MASK_Y);
   hs_mov_output_imm(&s, 0, HS_MASK_X | HS_MASK_Y, 5.0f);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_hull_chain("hs_shared_output_spanning_write", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed,
         "hs_shared_output_spanning_write: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      nir_variable *outer =
         find_io_var(r.nir, nir_var_shader_out, VARYING_SLOT_TESS_LEVEL_OUTER);
      nir_variable *patch0 =
         find_io_var(r.nir, nir_var_shader_out, VARYING_SLOT_PATCH0);
      int idx[8];
      unsigned bits[8];

      CHECK(outer && collect_var_stores(r.nir, outer, idx, bits, 8) >= 1,
            "hs_shared_output_spanning_write: no TESSOUTER store");
      CHECK(patch0 && collect_var_stores(r.nir, patch0, idx, bits, 8) == 1,
            "hs_shared_output_spanning_write: want one PATCH0 store");
      ralloc_free(r.nir);
   }

   fprintf(stdout, "hull shared outputs: a tessellation factor on o#.x and a "
                   "patch constant on o#.y of the same register become two "
                   "TGSI outputs\n");
}

/* 探针 tess_inst 与 tess_indirect 的外壳（fl11probe.c 的 HLSL_TESS_HS_INSTQ），
 * fxc  按 /T hs_5_0 /E instq_hs /Qstrip_reflect /Qstrip_debug 编出，
 * 78 个字。补丁常量函数给四边形的 4 个外边因子与 2 个内部因子都赋 4.0f，fxc 把
 * 它们合成两个带实例数的分叉阶段：
 *
 *   hs_fork_phase
 *   dcl_hs_fork_phase_instance_count 4
 *   dcl_indexrange o0.x 4
 *   mov r0.x, vForkInstanceID.x
 *   mov o[r0.x + 0].x, l(4.000000)
 *   hs_fork_phase
 *   dcl_hs_fork_phase_instance_count 2
 *   dcl_indexrange o4.x 2
 *   mov r0.x, vForkInstanceID.x
 *   mov o[r0.x + 4].x, l(4.000000)
 */
static const unsigned hs_instq_factors[] = {
    0x00030050, 0x0000004e, 0x01000071, 0x01002093, 0x01002094,
    0x01001895, 0x01000896, 0x01001897, 0x0100086a, 0x01000073,
    0x02000099, 0x00000004, 0x0200005f, 0x00017000, 0x04000067,
    0x00102012, 0x00000000, 0x0000000b, 0x04000067, 0x00102012,
    0x00000001, 0x0000000c, 0x04000067, 0x00102012, 0x00000002,
    0x0000000d, 0x04000067, 0x00102012, 0x00000003, 0x0000000e,
    0x02000068, 0x00000001, 0x0400005b, 0x00102012, 0x00000000,
    0x00000004, 0x04000036, 0x00100012, 0x00000000, 0x0001700a,
    0x06000036, 0x00902012, 0x0010000a, 0x00000000, 0x00004001,
    0x40800000, 0x0100003e, 0x01000073, 0x02000099, 0x00000002,
    0x0200005f, 0x00017000, 0x04000067, 0x00102012, 0x00000004,
    0x0000000f, 0x04000067, 0x00102012, 0x00000005, 0x00000010,
    0x02000068, 0x00000001, 0x0400005b, 0x00102012, 0x00000004,
    0x00000002, 0x04000036, 0x00100012, 0x00000000, 0x0001700a,
    0x07000036, 0x00d02012, 0x00000004, 0x0010000a, 0x00000000,
    0x00004001, 0x40800000, 0x0100003e,
};

/* 同一份字节码，两条带下标的因子写从 mov（4.1 指令）换成 5.0 的 rcp，源从
 * l(4.0) 换成 l(0.25)：rcp o[r0.x + 0].x, l(0.25) 与 rcp o[r0.x + 4].x, l(0.25)。
 * 结果仍是 4.0。5.0 指令与 4.1 指令走同一个分派入口与指令收尾，带下标的写
 * 要在这条指令之后展开，不能拖到下一条指令或下一个阶段。 */
static const unsigned hs_instq_factors_rcp[] = {
    0x00030050, 0x0000004e, 0x01000071, 0x01002093, 0x01002094,
    0x01001895, 0x01000896, 0x01001897, 0x0100086a, 0x01000073,
    0x02000099, 0x00000004, 0x0200005f, 0x00017000, 0x04000067,
    0x00102012, 0x00000000, 0x0000000b, 0x04000067, 0x00102012,
    0x00000001, 0x0000000c, 0x04000067, 0x00102012, 0x00000002,
    0x0000000d, 0x04000067, 0x00102012, 0x00000003, 0x0000000e,
    0x02000068, 0x00000001, 0x0400005b, 0x00102012, 0x00000000,
    0x00000004, 0x04000036, 0x00100012, 0x00000000, 0x0001700a,
    0x06000081, 0x00902012, 0x0010000a, 0x00000000, 0x00004001,
    0x3e800000, 0x0100003e, 0x01000073, 0x02000099, 0x00000002,
    0x0200005f, 0x00017000, 0x04000067, 0x00102012, 0x00000004,
    0x0000000f, 0x04000067, 0x00102012, 0x00000005, 0x00000010,
    0x02000068, 0x00000001, 0x0400005b, 0x00102012, 0x00000004,
    0x00000002, 0x04000036, 0x00100012, 0x00000000, 0x0001700a,
    0x07000081, 0x00d02012, 0x00000004, 0x0010000a, 0x00000000,
    0x00004001, 0x3e800000, 0x0100003e,
};

/* 带下标写的因子值。所有因子都是同一个常量时，fxc 把逐个因子的写合成带实例数的
 * 分叉阶段，按 vForkInstanceID 写 o[r0.x + 基址].x（tess_primid 的
 * hs_shared_output、tess_inst 与 tess_indirect 的 hs_instq_factors）。开发板上这
 * 三项每个补丁只有 outer[0] 与 inner[0] 是 4（RK_TESS_FACTORS=1："outer 4 64 64 0
 * inner 4 0"、"outer 4 64 64 64 inner 4 64"），流输出记录比参照多（2592 对 432、
 * 1023 对 576）。前端把这种写展开成逐槽的条件写，目标槽落在 outer/inner 的
 * .y/.z/.w 上时，源要取临时寄存器的 .x。
 *
 * 两份字节码走完翻译、tgsi_to_nir 与 poly 改写，核每个声明的因子槽至少有一条写、
 * 每条写存的都是 4.0（0x40800000），没声明的槽没有写。 */
static void
run_hs_fork_instance_factor_tests(void)
{
   static const struct {
      const char *name;
      const unsigned *code;
      unsigned slots; /* 声明的因子槽：位 0～3 是 outer[0～3]，位 4～5 是 inner[0～1] */
   } cases[] = {
      /* 三角域：outer 0～2、inner 0 */
      {"hs_fork_factor_primid", hs_shared_output, 0x17u},
      /* 四边形域：outer 0～3、inner 0～1 */
      {"hs_fork_factor_instq", hs_instq_factors, 0x3fu},
      /* 同上，带下标的写是 5.0 的 rcp */
      {"hs_fork_factor_instq_rcp", hs_instq_factors_rcp, 0x3fu},
   };
   const unsigned want = 0x40800000u;

   for (unsigned c = 0; c < ARRAY_SIZE(cases); c++) {
      const char *name = cases[c].name;
      unsigned stores[6] = {0};
      unsigned wrong[6] = {0};
      unsigned got[6] = {0};
      struct hs_result r;
      nir_shader *low;

      run_hull_chain(name, cases[c].code, &r);
      CHECK(!r.xlate_failed, "%s: translation failed (%s)", name,
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.nir != NULL, "%s: tgsi_to_nir failed (%s)", name,
            r.fail_reason ? r.fail_reason : "?");
      if (!r.nir)
         continue;

      low = nir_shader_clone(NULL, r.nir);
      tess_lower_tcs(low);
      /* 后端按标量编译（bifrost 把 ALU 拆成标量）：先拆成标量再折叠，每个槽
       * 存的就是后端实际算出的那一个分量。不拆时，向量里没写过的分量会让整条
       * 向量折不成常量，连本来是 4 的槽也追不出值。 */
      for (unsigned i = 0; i < 2; i++) {
         nir_lower_alu_to_scalar(low, NULL, NULL);
         nir_opt_copy_prop(low);
         nir_opt_constant_folding(low);
         nir_opt_algebraic(low);
         nir_opt_dce(low);
      }
      nir_validate_shader(low, "hull fork instance factors after poly");

      nir_foreach_function_impl(impl, low) {
         nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
               nir_intrinsic_instr *intr;
               unsigned slot, b;

               if (instr->type != nir_instr_type_intrinsic)
                  continue;
               intr = nir_instr_as_intrinsic(instr);
               if (intr->intrinsic != nir_intrinsic_store_global ||
                   intr->src[0].ssa->bit_size != 32)
                  continue;
               if (!tess_factor_slot(intr->src[1].ssa, &slot))
                  continue;

               stores[slot]++;
               if (hs_poly_value_bits(nir_get_scalar(intr->src[0].ssa, 0), &b)) {
                  got[slot] = b;
                  if (b != want)
                     wrong[slot]++;
               } else {
                  got[slot] = ~0u;
                  wrong[slot]++;
               }
            }
         }
      }

      for (unsigned slot = 0; slot < 6; slot++) {
         const bool declared = (cases[c].slots >> slot) & 1;

         if (declared) {
            CHECK(stores[slot] >= 1,
                  "%s: poly factor slot %u has no store", name, slot);
            CHECK(wrong[slot] == 0,
                  "%s: poly factor slot %u: %u of %u store(s) do not hold "
                  "4.0 (last 0x%08x, ~0 = not a constant)", name, slot,
                  wrong[slot], stores[slot], got[slot]);
         } else {
            CHECK(stores[slot] == 0,
                  "%s: poly factor slot %u written but not declared", name,
                  slot);
         }
      }

      ralloc_free(low);
      ralloc_free(r.nir);
   }

   fprintf(stdout, "hull fork instance factors: every factor slot written "
                   "through vForkInstanceID holds 4.0 after poly\n");
}

/* 四个编号输入：vOutputControlPointID、vForkInstanceID、vJoinInstanceID、
 * vPrim。值分别写进四个因子，整链到 NIR。 */
static void
run_hs_input_id_tests(void)
{
   struct hs_stream s;
   struct hs_result r;
   nir_variable *outer;
   int indices[8];
   unsigned bits[8];
   unsigned count;

   hs_program_init(&s, 5);
   hs_standard_decls(&s, 2, 4);
   hs_dcl_input_cp(&s, D3D10_SB_OPERAND_TYPE_INPUT, 2, 0, HS_MASK_XYZW);
   hs_dcl_output_cp(&s, D3D10_SB_OPERAND_TYPE_OUTPUT, 0, HS_MASK_XYZW);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_CONTROL_POINT_PHASE);
   hs_dcl_input_id(&s, D3D11_SB_OPERAND_TYPE_OUTPUT_CONTROL_POINT_ID);
   hs_mov_output_from_input(&s, 0, 0, 0, HS_MASK_XYZW);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);

   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(&s, false, 2);
   hs_dcl_input_id(&s, D3D11_SB_OPERAND_TYPE_INPUT_FORK_INSTANCE_ID);
   hs_dcl_input_id(&s, D3D10_SB_OPERAND_TYPE_INPUT_PRIMITIVEID);
   hs_dcl_output_siv(&s, 0, HS_MASK_X,
                     D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR);
   hs_dcl_output_siv(&s, 1, HS_MASK_X,
                     D3D11_SB_NAME_FINAL_TRI_V_EQ_0_EDGE_TESSFACTOR);
   hs_utof_output_from_id(&s, 0, HS_MASK_X,
                          D3D10_SB_OPERAND_TYPE_INPUT_PRIMITIVEID);
   hs_utof_output_from_id(&s, 1, HS_MASK_X,
                          D3D11_SB_OPERAND_TYPE_INPUT_FORK_INSTANCE_ID);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);

   hs_insn0(&s, DX11_SM5_OPCODE_HS_JOIN_PHASE);
   hs_phase_instance_count(&s, true, 1);
   hs_dcl_input_id(&s, D3D11_SB_OPERAND_TYPE_INPUT_JOIN_INSTANCE_ID);
   hs_dcl_output_siv(&s, 2, HS_MASK_X,
                     D3D11_SB_NAME_FINAL_TRI_W_EQ_0_EDGE_TESSFACTOR);
   hs_dcl_output_siv(&s, 3, HS_MASK_X,
                     D3D11_SB_NAME_FINAL_TRI_INSIDE_TESSFACTOR);
   hs_utof_output_from_id(&s, 2, HS_MASK_X,
                          D3D11_SB_OPERAND_TYPE_INPUT_JOIN_INSTANCE_ID);
   hs_mov_output_imm(&s, 3, HS_MASK_X, 1.0f);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);

   run_hull_chain("hs_input_ids", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed, "hs_input_ids: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "hs_input_ids: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.tgsi.invocation_decls == 1,
         "hs_input_ids: %u INVOCATIONID declaration(s), want 1",
         r.tgsi.invocation_decls);
   CHECK(r.tgsi.prim_id_decls == 1,
         "hs_input_ids: %u PRIMID declaration(s), want 1",
         r.tgsi.prim_id_decls);
   if (r.nir) {
      CHECK(r.invocation_loads >= 1,
            "hs_input_ids: %u invocation id load(s), want at least 1",
            r.invocation_loads);
      outer = find_io_var(r.nir, nir_var_shader_out,
                          VARYING_SLOT_TESS_LEVEL_OUTER);
      CHECK(outer != NULL, "hs_input_ids: no tess_level_outer output");
      if (outer) {
         count = collect_var_stores(r.nir, outer, indices, bits,
                                    ARRAY_SIZE(indices));
         CHECK(count == 3, "hs_input_ids: %u outer level store(s), want 3",
               count);
      }
      ralloc_free(r.nir);
   }

   fprintf(stdout, "hull input ids: output control point id, fork and join "
                   "instance ids and vPrim are translated\n");
}

/* mov o[输出寄存器].mask, vpc[寄存器].mask（补丁常量输入）。 */
static void
hs_mov_output_from_patch(struct hs_stream *s, unsigned out_reg, unsigned mask,
                         unsigned reg)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_MOV, 5));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_OUTPUT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, out_reg);
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(
                 D3D11_SB_OPERAND_TYPE_INPUT_PATCH_CONSTANT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(D3D10_SB_4_COMPONENT_X) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, reg);
}

/* 输入控制点与输出控制点的读取：类型 25 的读走与输入寄存器相同的路；
 * 类型 26 的读翻成带控制点下标的 TGSI 输出源。 */
static void
run_hs_control_point_read_tests(void)
{
   struct hs_stream s;
   struct hs_result r;
   struct hs_tgsi_stats st;
   const struct tgsi_token *tokens;

   /* 控制点阶段读 v[控制点][寄存器]（类型 0），分叉阶段读 vicp（类型 25）。 */
   hs_program_init(&s, 5);
   hs_standard_decls(&s, 2, 2);
   hs_dcl_input_cp(&s, D3D10_SB_OPERAND_TYPE_INPUT, 2, 0, HS_MASK_XYZW);
   hs_dcl_output_cp(&s, D3D10_SB_OPERAND_TYPE_OUTPUT, 0, HS_MASK_XYZW);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_CONTROL_POINT_PHASE);
   hs_mov_output_from_input(&s, 0, 0, 0, HS_MASK_XYZW);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(&s, false, 1);
   hs_dcl_input_cp(&s, D3D11_SB_OPERAND_TYPE_INPUT_CONTROL_POINT, 2, 0,
                   HS_MASK_X);
   hs_dcl_output_siv(&s, 0, HS_MASK_X,
                     D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR);
   hs_mov_output_from_cp(&s, 0, HS_MASK_X,
                         D3D11_SB_OPERAND_TYPE_INPUT_CONTROL_POINT, 1, 0);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_hull_chain("hs_input_control_point", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed, "hs_input_control_point: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "hs_input_control_point: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir)
      ralloc_free(r.nir);

   /* 输出控制点（类型 26）：翻成带控制点下标的 TGSI 输出源。整链（读落成
    * 外壳输出缓冲的读、读的槽与写的槽一致）见下一条用例
    * run_hs_output_cp_read_tests。这里只核 TGSI 的形状。 */
   hs_program_init(&s, 5);
   hs_standard_decls(&s, 2, 2);
   hs_dcl_input_cp(&s, D3D10_SB_OPERAND_TYPE_INPUT, 2, 0, HS_MASK_XYZW);
   hs_dcl_output_cp(&s, D3D10_SB_OPERAND_TYPE_OUTPUT, 0, HS_MASK_XYZW);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_CONTROL_POINT_PHASE);
   hs_mov_output_from_input(&s, 0, 0, 0, HS_MASK_XYZW);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(&s, false, 1);
   hs_dcl_input_cp(&s, D3D11_SB_OPERAND_TYPE_OUTPUT_CONTROL_POINT, 2, 0,
                   HS_MASK_X);
   hs_dcl_output_siv(&s, 0, HS_MASK_X,
                     D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR);
   hs_mov_output_from_cp(&s, 0, HS_MASK_X,
                         D3D11_SB_OPERAND_TYPE_OUTPUT_CONTROL_POINT, 0, 0);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   tokens = test_translate(hs_finalize(&s), NULL, NULL);
   CHECK(tokens != NULL, "hs_output_control_point: translation failed (%s)",
         dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
   if (tokens) {
      scan_hull_tgsi(tokens, &st);
      CHECK(st.output_src_reads == 1,
            "hs_output_control_point: %u output source read(s), want 1",
            st.output_src_reads);
      FREE((void *)tokens);
   }

   fprintf(stdout, "hull control point reads: input control points and output "
                   "control points as sources\n");
}

/* -------------------------------------------------------------------------
 * 外壳按控制点读输出（vocp[控制点][寄存器]）：控制点阶段写 o0，分叉阶段读
 * vocp[cp][0] 算三角域的第一条外边因子。整链走 tgsi_to_nir、poly 的改写与
 * panfrost v10 编译；另核两件事：
 *   - 控制点输出的写排在按控制点读之前（写改在写出处落进输出变量，不再
 *     收尾统一存，否则读的是缓冲里还没有写过的位置）；
 *   - 读算出来的地址与写落在同一个槽上：cp = 0 时两者相等，cp = 1 时正好
 *     差一个控制点（4 个 float 的逐顶点输出）。
 * ------------------------------------------------------------------------- */

/* 输出变量上第一条 store_deref 与第一条 load_deref 在遍历顺序里的位置（各
 * 记一次，没有时 ~0u）。 */
static void
output_var_touch_order(nir_shader *nir, nir_variable *var,
                       unsigned *first_store, unsigned *first_load)
{
   unsigned n = 0;

   *first_store = *first_load = ~0u;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            nir_intrinsic_instr *intr;

            n++;
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_deref &&
                intr->intrinsic != nir_intrinsic_load_deref)
               continue;
            if (nir_intrinsic_get_var(intr, 0) != var)
               continue;

            if (intr->intrinsic == nir_intrinsic_store_deref) {
               if (*first_store == ~0u)
                  *first_store = n;
            } else if (*first_load == ~0u) {
               *first_load = n;
            }
         }
      }
   }
}

/* 改写后程序里写、读 tess 参数缓冲的地址槽（以 float 计）。 */
#define TEST_TESS_MAX_SLOTS 8

static void
collect_tess_buffer_slots(nir_shader *nir, int64_t stores[], unsigned *nr_store,
                          int64_t loads[], unsigned *nr_load)
{
   *nr_store = *nr_load = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            nir_intrinsic_instr *intr;

            if (instr->type != nir_instr_type_intrinsic)
               continue;

            intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic == nir_intrinsic_store_global) {
               if (*nr_store < TEST_TESS_MAX_SLOTS)
                  stores[(*nr_store)++] =
                     tess_addr_const_el(intr->src[1].ssa);
            } else if (intr->intrinsic == nir_intrinsic_load_global) {
               if (*nr_load < TEST_TESS_MAX_SLOTS)
                  loads[(*nr_load)++] = tess_addr_const_el(intr->src[0].ssa);
            }
         }
      }
   }
}

static void
run_hs_output_cp_read_case(unsigned read_cp, unsigned in_cps, unsigned out_cps)
{
   struct hs_stream s;
   struct hs_result r;
   nir_variable *out_var;
   unsigned first_store, first_load;
   char name[64];

   if (in_cps == out_cps)
      snprintf(name, sizeof name, "hs_output_cp_read_cp%u", read_cp);
   else
      snprintf(name, sizeof name, "hs_output_cp_read_in%u_out%u_cp%u", in_cps,
               out_cps, read_cp);

   hs_program_init(&s, 5);
   hs_standard_decls(&s, in_cps, out_cps);
   hs_dcl_input_cp(&s, D3D10_SB_OPERAND_TYPE_INPUT, in_cps, 0, HS_MASK_XYZW);
   hs_dcl_output_cp(&s, D3D10_SB_OPERAND_TYPE_OUTPUT, 0, HS_MASK_XYZW);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_CONTROL_POINT_PHASE);
   hs_mov_output_from_input(&s, 0, 0, 0, HS_MASK_XYZW);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(&s, false, 1);
   /* 读 vocp[read_cp][0]：声明按 [控制点个数][寄存器]。vocp 是控制点阶段写出
    * 的输出控制点（HLSL 的 OutputPatch），控制点个数等于
    * dcl_output_control_point_count，可以与输入控制点数不同。 */
   hs_dcl_input_cp(&s, D3D11_SB_OPERAND_TYPE_OUTPUT_CONTROL_POINT, out_cps, 0,
                   HS_MASK_X);
   hs_dcl_output_siv(&s, 0, HS_MASK_X,
                     D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR);
   hs_mov_output_from_cp(&s, 0, HS_MASK_X,
                         D3D11_SB_OPERAND_TYPE_OUTPUT_CONTROL_POINT, read_cp, 0);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);

   run_hull_chain(name, hs_finalize(&s), &r);
   CHECK(!r.xlate_failed, "%s: translation failed (%s)", name,
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "%s: tgsi_to_nir failed (%s)", name,
         r.fail_reason ? r.fail_reason : "?");
   if (!r.nir)
      return;

   /* 翻译层：读翻成带控制点下标的 TGSI 输出源，落成输出变量数组上的一层
    * 下标（不是回错、也不是补丁级的读）。 */
   out_var = find_io_var(r.nir, nir_var_shader_out, VARYING_SLOT_VAR0);
   CHECK(out_var != NULL, "%s: no control point output variable", name);
   if (out_var) {
      CHECK(glsl_type_is_array(out_var->type) &&
            glsl_get_length(out_var->type) == out_cps,
            "%s: control point output is not a %u-element array", name,
            out_cps);
      CHECK(count_var_intrinsic(r.nir, out_var, nir_intrinsic_load_deref) == 1,
            "%s: %u output variable load(s), want 1 (the vocp read)", name,
            count_var_intrinsic(r.nir, out_var, nir_intrinsic_load_deref));
      CHECK(count_var_intrinsic(r.nir, out_var, nir_intrinsic_store_deref) == 1,
            "%s: %u output variable store(s), want 1 (the control point phase)",
            name,
            count_var_intrinsic(r.nir, out_var, nir_intrinsic_store_deref));

      /* 写的槽与读的槽：写不带常量控制点下标（每个调用写自己那一份），
       * 读带常量 read_cp。 */
      {
         int indices[4];
         unsigned bits[4];
         unsigned nr = collect_var_stores(r.nir, out_var, indices, bits,
                                          ARRAY_SIZE(indices));

         CHECK(nr == 1 && indices[0] == -1,
               "%s: the control point output store has %d constant control"
               " point index, want -1 (the invocation id)", name,
               nr ? indices[0] : -2);
      }

      /* 写排在读之前：写改在控制点阶段写出处落进输出变量，收尾不再另存。 */
      output_var_touch_order(r.nir, out_var, &first_store, &first_load);
      CHECK(first_store != ~0u && first_load != ~0u && first_store < first_load,
            "%s: the control point output store (%u) does not precede the vocp"
            " read (%u)", name, first_store, first_load);
   }

   /* 改写后：读与控制点输出的写落在同一个槽。每补丁开头 6 个 float 是因子，
    * 本程序没有补丁常量、逐顶点输出只有 o0 一个 vec4，所以写落在第 6 个
    * float，读第 read_cp 个控制点落在第 6 + 4 × read_cp 个（poly/geometry.h
    * 的 poly_tcs_out_offs_el）。 */
   {
      nir_shader *low = nir_shader_clone(NULL, r.nir);
      int64_t stores[TEST_TESS_MAX_SLOTS], loads[TEST_TESS_MAX_SLOTS];
      unsigned nr_store, nr_load;

      tess_lower_tcs(low);
      nir_validate_shader(low, "hull after poly lowering");
      collect_tess_buffer_slots(low, stores, &nr_store, loads, &nr_load);

      CHECK(nr_store == 2, "%s: %u store_global, want 2 (1 factor + 1 control"
                           " point output)", name, nr_store);
      CHECK(nr_load == 1, "%s: %u load_global, want 1 (the vocp read)", name,
            nr_load);

      bool store_factor = false, store_cp = false;
      for (unsigned i = 0; i < nr_store; i++) {
         store_factor |= stores[i] == 0;
         store_cp |= stores[i] == 6;
      }
      CHECK(store_factor, "%s: no store lands in the outer factor slot 0", name);
      CHECK(store_cp, "%s: no store lands in the per-vertex slot 6", name);

      if (nr_load == 1) {
         const int64_t want = 6 + 4 * (int64_t)read_cp;

         CHECK(loads[0] == want,
               "%s: the vocp read lands in per-patch float %" PRIi64
               ", want %" PRIi64 " (the control point output's slot 6 plus"
               " one control point per step)", name, loads[0], want);
      }
      ralloc_free(low);
   }

   /* 整链编过 panfrost v10：外壳转为计算程序，工作组宽度 = 声明的输出控制
    * 点数。 */
   {
      struct tess_pan_result tp;

      CHECK(compile_tcs_panfrost(r.nir, &tp),
            "%s: the hull program did not compile through poly and panfrost",
            name);
      CHECK(tp.prog.bytes > 0, "%s: empty panfrost binary", name);
   }

   fprintf(stdout, "%s: vocp read compiles, store and load share per-patch"
                   " float %d\n", name, 6 + 4 * (int)read_cp);
   ralloc_free(r.nir);
}

static void
run_hs_output_cp_read_tests(void)
{
   /* 0 是写自己那一份（读的槽与写的槽相同），1 跨一个控制点（差一个
    * vec4 的逐顶点输出）。 */
   run_hs_output_cp_read_case(0, 2, 2);
   run_hs_output_cp_read_case(1, 2, 2);
   /* 输入 2 个控制点、输出 3 个：vocp 声明为 [3]，读最后一个输出控制点，
    * 落在第 6 + 4 × 2 = 14 个 float。 */
   run_hs_output_cp_read_case(2, 2, 3);

   /* 同样的输入 2、输出 3，vocp 却声明为 [2]（输入控制点数）：回错，原因写
    * 输出控制点数 3。 */
   {
      struct hs_stream s;
      const struct tgsi_token *tokens;
      const char *reason;

      hs_program_init(&s, 5);
      hs_standard_decls(&s, 2, 3);
      hs_dcl_input_cp(&s, D3D10_SB_OPERAND_TYPE_INPUT, 2, 0, HS_MASK_XYZW);
      hs_dcl_output_cp(&s, D3D10_SB_OPERAND_TYPE_OUTPUT, 0, HS_MASK_XYZW);
      hs_insn0(&s, DX11_SM5_OPCODE_HS_CONTROL_POINT_PHASE);
      hs_mov_output_from_input(&s, 0, 0, 0, HS_MASK_XYZW);
      hs_insn0(&s, D3D10_SB_OPCODE_RET);
      hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
      hs_phase_instance_count(&s, false, 1);
      hs_dcl_input_cp(&s, D3D11_SB_OPERAND_TYPE_OUTPUT_CONTROL_POINT, 2, 0,
                      HS_MASK_X);
      hs_dcl_output_siv(&s, 0, HS_MASK_X,
                        D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR);
      hs_mov_output_from_cp(&s, 0, HS_MASK_X,
                            D3D11_SB_OPERAND_TYPE_OUTPUT_CONTROL_POINT, 0, 0);
      hs_insn0(&s, D3D10_SB_OPCODE_RET);
      tokens = test_translate(hs_finalize(&s), NULL, NULL);
      reason = dx10_shader_fatal_reason();
      CHECK(tokens == NULL, "hs_vocp_count_is_input_count: did not fail");
      CHECK(reason && strstr(reason, "dcl_output_control_point_count says 3"),
            "hs_vocp_count_is_input_count: reason \"%s\"",
            reason ? reason : "?");
      if (tokens)
         FREE((void *)tokens);
      fprintf(stdout, "reject hs_vocp_count_is_input_count: %s\n",
              reason ? reason : "?");
   }
}

/* 补丁常量输入：合并阶段读分叉阶段写出的补丁输出。 */
static void
run_hs_patch_input_tests(void)
{
   struct hs_stream s;
   struct hs_result r;
   nir_variable *patch_in;

   hs_program_init(&s, 5);
   hs_standard_decls(&s, 2, 2);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(&s, false, 1);
   hs_dcl_output_cp(&s, D3D10_SB_OPERAND_TYPE_OUTPUT, 4, HS_MASK_X);
   hs_mov_output_imm(&s, 4, HS_MASK_X, 7.0f);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_JOIN_PHASE);
   hs_phase_instance_count(&s, true, 1);
   hs_dcl_input_patch(&s, 4, HS_MASK_X);
   hs_dcl_output_siv(&s, 0, HS_MASK_X,
                     D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR);
   hs_mov_output_from_patch(&s, 0, HS_MASK_X, 4);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_hull_chain("hs_patch_input", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed, "hs_patch_input: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "hs_patch_input: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      patch_in = find_io_var(r.nir, nir_var_shader_out, VARYING_SLOT_PATCH0 + 4);
      CHECK(patch_in != NULL, "hs_patch_input: no PATCH4 output to read back");
      if (patch_in)
         CHECK(count_var_intrinsic(r.nir, patch_in,
                                   nir_intrinsic_load_deref) == 1,
               "hs_patch_input: the patch constant is not read back once");
      ralloc_free(r.nir);
   }

   fprintf(stdout, "hull patch input: a join phase reads a patch output "
                   "written by an earlier fork phase\n");
}

/* 外壳的细分声明进自己的 NIR：真实管线的 ds_5_0 只声明域，划分方式与输出
 * 拓扑只在外壳里声明，下游从外壳的 TCS NIR 取这两项。语料里"线"与"顺时针
 * 三角形"两种输出拓扑各有一条（hs_isoline_frac_odd、hs_tri_frac_odd），
 * 其余两条用 fxc 编出的字节码补：
 *
 * fxc /T hs_5_0 /E main，编译参数带 /Qstrip_reflect /Qstrip_debug。源码的
 * 外壳属性与体是：hs_quad_point 为 [domain("quad")]、[partitioning(
 * "fractional_odd")]、[outputtopology("point")]、[outputcontrolpoints(4)]，
 * 补丁常量函数写四条边因子 1.5/2.5/3.5/4.5 与两个内部因子 5.5/6.5，控制点
 * 阶段直通 patch[id].pos；hs_tri_ccw 为 [domain("tri")]、[partitioning(
 * "fractional_even")]、[outputtopology("triangle_ccw")]、[outputcontrolpoints(
 * 3)]，补丁常量函数写三条边因子 2/4/6 与内部因子 8，控制点阶段直通
 * patch[id].pos。 */
static const unsigned hs_quad_point[] = {
    0x00030050, 0x00000062, 0x01000071, 0x01002093, 0x01002094,
    0x01001895, 0x01001896, 0x01000897, 0x0100086a, 0x00001835,
    0x00000012, 0x40b00000, 0x3fc00000, 0x00000000, 0x00000000,
    0x40d00000, 0x40200000, 0x00000000, 0x00000000, 0x00000000,
    0x40600000, 0x00000000, 0x00000000, 0x00000000, 0x40900000,
    0x00000000, 0x00000000, 0x01000073, 0x02000099, 0x00000004,
    0x0200005f, 0x00017000, 0x04000067, 0x00102012, 0x00000000,
    0x0000000b, 0x04000067, 0x00102012, 0x00000001, 0x0000000c,
    0x04000067, 0x00102012, 0x00000002, 0x0000000d, 0x04000067,
    0x00102012, 0x00000003, 0x0000000e, 0x02000068, 0x00000001,
    0x0400005b, 0x00102012, 0x00000000, 0x00000004, 0x04000036,
    0x00100012, 0x00000000, 0x0001700a, 0x07000036, 0x00902012,
    0x0010000a, 0x00000000, 0x0090901a, 0x0010000a, 0x00000000,
    0x0100003e, 0x01000073, 0x02000099, 0x00000002, 0x0200005f,
    0x00017000, 0x04000067, 0x00102012, 0x00000004, 0x0000000f,
    0x04000067, 0x00102012, 0x00000005, 0x00000010, 0x02000068,
    0x00000001, 0x0400005b, 0x00102012, 0x00000004, 0x00000002,
    0x04000036, 0x00100012, 0x00000000, 0x0001700a, 0x08000036,
    0x00d02012, 0x00000004, 0x0010000a, 0x00000000, 0x0090900a,
    0x0010000a, 0x00000000, 0x0100003e,
};

static const unsigned hs_tri_ccw[] = {
    0x00030050, 0x00000045, 0x01000071, 0x01001893, 0x01001894,
    0x01001095, 0x01002096, 0x01002097, 0x0100086a, 0x00001835,
    0x0000000e, 0x41000000, 0x40000000, 0x00000000, 0x00000000,
    0x00000000, 0x40800000, 0x00000000, 0x00000000, 0x00000000,
    0x40c00000, 0x00000000, 0x00000000, 0x01000073, 0x02000099,
    0x00000003, 0x0200005f, 0x00017000, 0x04000067, 0x00102012,
    0x00000000, 0x00000011, 0x04000067, 0x00102012, 0x00000001,
    0x00000012, 0x04000067, 0x00102012, 0x00000002, 0x00000013,
    0x02000068, 0x00000001, 0x0400005b, 0x00102012, 0x00000000,
    0x00000003, 0x04000036, 0x00100012, 0x00000000, 0x0001700a,
    0x07000036, 0x00902012, 0x0010000a, 0x00000000, 0x0090901a,
    0x0010000a, 0x00000000, 0x0100003e, 0x01000073, 0x04000067,
    0x00102012, 0x00000003, 0x00000014, 0x05000036, 0x00102012,
    0x00000003, 0x00004001, 0x41000000, 0x0100003e,
};

/* 外壳声明的四项在 TCS NIR 里的落点：分数划分两种、输出拓扑点/线/顺时针/
 * 逆时针各一。输出控制点个数同时核一遍，确认写 info.tess 的这几个字段不会
 * 盖掉外壳自己的 tcs_vertices_out。 */
static void
run_hs_tess_property_tests(void)
{
   static const struct {
      const char *corpus_name;   /* 有语料时用 fxc 编出的那一条，否则为 NULL */
      const char *name;
      const unsigned *code;
      unsigned cp_count;
      enum tess_primitive_mode prim;
      enum gl_tess_spacing spacing;
      bool ccw;
      bool point;
   } cases[] = {
      {NULL, "hs_quad_point", hs_quad_point, 4, TESS_PRIMITIVE_QUADS,
       TESS_SPACING_FRACTIONAL_ODD, false, true},
      {"hs_isoline_frac_odd", "hs_isoline_line", NULL, 2,
       TESS_PRIMITIVE_ISOLINES, TESS_SPACING_FRACTIONAL_ODD, false, false},
      {"hs_tri_frac_odd", "hs_tri_cw", NULL, 3, TESS_PRIMITIVE_TRIANGLES,
       TESS_SPACING_FRACTIONAL_ODD, false, false},
      {NULL, "hs_tri_ccw", hs_tri_ccw, 3, TESS_PRIMITIVE_TRIANGLES,
       TESS_SPACING_FRACTIONAL_EVEN, true, false},
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(cases); i++) {
      const struct sm5_corpus_shader *e = NULL;
      const unsigned *code = cases[i].code;
      struct hs_result r;

      if (cases[i].corpus_name) {
         e = find_shader(cases[i].corpus_name);
         CHECK(e != NULL, "%s: corpus shader %s is missing", cases[i].name,
               cases[i].corpus_name);
         if (!e)
            continue;
         code = e->code;
      }

      run_hull_chain(cases[i].name, code, &r);
      CHECK(!r.xlate_failed, "%s: translation failed (%s)", cases[i].name,
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.nir != NULL, "%s: tgsi_to_nir failed (%s)", cases[i].name,
            r.fail_reason ? r.fail_reason : "?");
      if (!r.nir)
         continue;

      CHECK(r.nir->info.tess._primitive_mode == cases[i].prim,
            "%s: NIR primitive mode %u, want %u", cases[i].name,
            (unsigned)r.nir->info.tess._primitive_mode,
            (unsigned)cases[i].prim);
      CHECK(r.nir->info.tess.spacing == cases[i].spacing,
            "%s: NIR spacing %u, want %u", cases[i].name,
            (unsigned)r.nir->info.tess.spacing,
            (unsigned)cases[i].spacing);
      CHECK(r.nir->info.tess.ccw == cases[i].ccw,
            "%s: NIR ccw %u, want %u", cases[i].name,
            (unsigned)r.nir->info.tess.ccw, (unsigned)cases[i].ccw);
      CHECK(r.nir->info.tess.point_mode == cases[i].point,
            "%s: NIR point_mode %u, want %u", cases[i].name,
            (unsigned)r.nir->info.tess.point_mode, (unsigned)cases[i].point);
      CHECK(r.nir->info.tess.tcs_vertices_out == cases[i].cp_count,
            "%s: tcs_vertices_out %u, want %u", cases[i].name,
            r.nir->info.tess.tcs_vertices_out, cases[i].cp_count);
      ralloc_free(r.nir);
   }

   fprintf(stdout, "hull tess properties: fractional partitioning and the "
                   "point, line, triangle cw and triangle ccw output "
                   "topologies land in the TCS NIR\n");
}

/* label 与 call：操作数是标号寄存器 l#（0 分量、一维立即数下标）。 */
static void
hs_label_insn(struct hs_stream *s, D3D10_SB_OPCODE_TYPE type, unsigned label)
{
   hs_emit(s, test_insn_token(type, 3));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_LABEL) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_0_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, label);
}

/* 外壳的子程序。fxc 把子程序体排在最后一个阶段的 ret 之后。
 * 输入：控制点阶段 mov o0, v[0][0]、ret；分叉阶段（实例 1）声明第一条外边
 * 因子 o0.x、call l0、ret；子程序 l0：mov o0.x, vicp[1][0].x、ret；子程序
 * l1：ret。
 * 期望：翻译成功；TGSI 里子程序内（BGNSUB 与 ENDSUB 之间）有 RET（子程序
 * 中途的 ret 原先在外壳里被丢掉）；整链（tgsi_to_nir、poly 改写与
 * panfrost v10 编译）通过：子程序排在仍打开的分叉阶段之后，tgsi_to_nir
 * 在 ENDSUB 处回到主程序，阶段的收尾与屏障仍在主程序里。 */
static void
run_hs_subroutine_tests(void)
{
   struct hs_stream s;
   struct hs_result r;
   const struct tgsi_token *tokens;
   struct tgsi_parse_context ctx;
   unsigned sub_rets = 0, bgnsub = 0, barriers = 0;
   bool in_sub = false;

   hs_program_init(&s, 5);
   hs_standard_decls(&s, 2, 2);
   hs_dcl_input_cp(&s, D3D10_SB_OPERAND_TYPE_INPUT, 2, 0, HS_MASK_XYZW);
   hs_dcl_output_cp(&s, D3D10_SB_OPERAND_TYPE_OUTPUT, 0, HS_MASK_XYZW);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_CONTROL_POINT_PHASE);
   hs_mov_output_from_input(&s, 0, 0, 0, HS_MASK_XYZW);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(&s, false, 1);
   hs_dcl_input_cp(&s, D3D11_SB_OPERAND_TYPE_INPUT_CONTROL_POINT, 2, 0,
                   HS_MASK_X);
   hs_dcl_output_siv(&s, 0, HS_MASK_X,
                     D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR);
   hs_label_insn(&s, D3D10_SB_OPCODE_CALL, 0);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   hs_label_insn(&s, D3D10_SB_OPCODE_LABEL, 0);
   hs_mov_output_from_cp(&s, 0, HS_MASK_X,
                         D3D11_SB_OPERAND_TYPE_INPUT_CONTROL_POINT, 1, 0);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   hs_label_insn(&s, D3D10_SB_OPCODE_LABEL, 1);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   hs_finalize(&s);

   tokens = test_translate(s.code, NULL, NULL);
   CHECK(tokens != NULL, "hs_subroutine: translation failed (%s)",
         dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
   if (tokens && tgsi_parse_init(&ctx, tokens) == TGSI_PARSE_OK) {
      while (!tgsi_parse_end_of_tokens(&ctx)) {
         unsigned op;

         tgsi_parse_token(&ctx);
         if (ctx.FullToken.Token.Type != TGSI_TOKEN_TYPE_INSTRUCTION)
            continue;
         op = ctx.FullToken.FullInstruction.Instruction.Opcode;
         if (op == TGSI_OPCODE_BGNSUB) {
            in_sub = true;
            bgnsub++;
         } else if (op == TGSI_OPCODE_ENDSUB) {
            in_sub = false;
         } else if (op == TGSI_OPCODE_RET && in_sub) {
            sub_rets++;
         } else if (op == TGSI_OPCODE_BARRIER && !in_sub) {
            barriers++;
         }
      }
      tgsi_parse_free(&ctx);
   }
   if (tokens)
      FREE((void *)tokens);
   CHECK(bgnsub == 2, "hs_subroutine: %u BGNSUB, want 2", bgnsub);
   CHECK(sub_rets >= 1, "hs_subroutine: %u RET inside subroutines, want >= 1",
         sub_rets);
   CHECK(barriers >= 1, "hs_subroutine: %u BARRIER outside subroutines, "
         "want >= 1", barriers);

   run_hull_chain("hs_subroutine", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed && r.nir != NULL,
         "hs_subroutine: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir_barriers >= 1, "hs_subroutine: %u NIR barriers, want >= 1",
         r.nir_barriers);
   if (r.nir) {
      struct tess_pan_result tp;

      CHECK(compile_tcs_panfrost(r.nir, &tp) && tp.ok,
            "hs_subroutine: panfrost compile failed");
      fprintf(stdout, "hull subroutine: bgnsub=%u sub_rets=%u barriers=%u "
                      "nir_barriers=%u pan=%s\n", bgnsub, sub_rets, barriers,
              r.nir_barriers, tp.ok ? "ok" : "FAIL");
      ralloc_free(r.nir);
   }
}

static void
run_hs_tests(void)
{
   run_hs_subroutine_tests();
   run_hs_phase_tests();
   run_hs_phase_return_tests();
   run_hs_passthrough_tests();
   run_hs_reject_tests();
   run_hs_factor_table_tests();
   run_hs_poly_factor_tests();
   run_hs_patch_output_tests();
   run_hs_indexed_output_tests();
   run_hs_shared_output_tests();
   run_hs_fork_instance_factor_tests();
   run_hs_input_id_tests();
   run_hs_control_point_read_tests();
   run_hs_output_cp_read_tests();
   run_hs_patch_input_tests();
   run_hs_tess_property_tests();
}

/* -------------------------------------------------------------------------
 * 域着色器：ds_5_0 放行；SV_DomainLocation；按控制点编号读
 * 输入控制点；补丁常量输入；细分因子输入按与外壳同一张排列表落到
 * TESSOUTER/TESSINNER；域、划分方式（含 2 的幂）、输出拓扑与绕向换算成
 * TES_* 属性。
 *
 * 语料里四条 ds_* 是 fxc 编出的真实字节码（见 run_corpus_tests）。它们只
 * 声明域这一项（划分方式与输出拓扑写在 hull 里），所以划分方式与输出拓扑的
 * 逐值换算、补丁常量输入、带相对下标的控制点读用手写的 token 流补；手写的
 * 操作数形状照 fxc 的 ds_5_0（vDomain 是 0 维下标、按控制点读是两维）。
 * ------------------------------------------------------------------------- */

/* 域坐标的声明掩码：fxc 对三角域出 .xyz，四边形域出 .xy。 */
#define DS_MASK_XYZ (D3D10_SB_OPERAND_4_COMPONENT_MASK_X | \
                     D3D10_SB_OPERAND_4_COMPONENT_MASK_Y | \
                     D3D10_SB_OPERAND_4_COMPONENT_MASK_Z)

static void
ds_program_init(struct hs_stream *s, unsigned major)
{
   memset(s, 0, sizeof *s);
   s->code[0] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
      D3D11_SB_DOMAIN_SHADER, major, 0);
   s->ndw = 2;
}

/* 声明段：输入控制点数与三个细分枚举。真实 fxc 的 ds_5_0 只声明域这一项，
 * 四项都声明是 D3D 允许的完整形状。 */
static void
ds_decls(struct hs_stream *s, unsigned cps, unsigned domain,
         unsigned partitioning, unsigned output_primitive)
{
   hs_insn0(s, D3D10_SB_OPCODE_DCL_GLOBAL_FLAGS);
   hs_dcl_shape(s, DX11_SM5_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT, cps);
   hs_dcl_shape(s, DX11_SM5_OPCODE_DCL_TESS_DOMAIN, domain);
   hs_dcl_shape(s, DX11_SM5_OPCODE_DCL_TESS_PARTITIONING, partitioning);
   hs_dcl_shape(s, DX11_SM5_OPCODE_DCL_TESS_OUTPUT_PRIMITIVE,
                output_primitive);
}

/* dcl_input vDomain.<掩码>：域坐标（操作数类型 28，0 维下标）。 */
static void
ds_dcl_input_domain(struct hs_stream *s, unsigned mask)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_DCL_INPUT, 2));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(
                 D3D11_SB_OPERAND_TYPE_INPUT_DOMAIN_POINT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D));
}

/* dcl_input_siv vpc[寄存器].x, 因子系统值：域读一个细分因子。 */
static void
ds_dcl_input_factor(struct hs_stream *s, unsigned reg, unsigned mask,
                    D3D10_SB_NAME name)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_DCL_INPUT_SIV, 4));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(
                 D3D11_SB_OPERAND_TYPE_INPUT_PATCH_CONSTANT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, reg);
   hs_emit(s, ENCODE_D3D10_SB_NAME(name));
}

/* mov o[寄存器].mask, vpc[补丁寄存器]：读一个补丁常量或细分因子输入。 */
static void
ds_mov_out_patch(struct hs_stream *s, unsigned out_reg, unsigned mask,
                 unsigned patch_reg)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_MOV, 5));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_OUTPUT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, out_reg);
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(
                 D3D11_SB_OPERAND_TYPE_INPUT_PATCH_CONSTANT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
             D3D10_SB_OPERAND_4_COMPONENT_NOSWIZZLE |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, patch_reg);
}

/* add o[寄存器].mask, v[控制点][寄存器], vDomain：控制点与域坐标一起用，
 * 与 fxc 的插值写法同形。 */
static void
ds_add_out_cp_domain(struct hs_stream *s, unsigned out_reg, unsigned mask,
                     unsigned cp, unsigned cp_reg)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_ADD, 7));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_OUTPUT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, out_reg);
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(
                 D3D11_SB_OPERAND_TYPE_INPUT_CONTROL_POINT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
             D3D10_SB_OPERAND_4_COMPONENT_NOSWIZZLE |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_2D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                1, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, cp);
   hs_emit(s, cp_reg);
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(
                 D3D11_SB_OPERAND_TYPE_INPUT_DOMAIN_POINT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
             D3D10_SB_OPERAND_4_COMPONENT_NOSWIZZLE |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D));
}

/* mov o[寄存器].mask, v[r[temp].x + 基址][寄存器]：控制点下标来自寄存器。
 * 域里读第 i 个控制点时 fxc 出这种形状。 */
static void
ds_mov_out_cp_relative(struct hs_stream *s, unsigned out_reg, unsigned mask,
                       unsigned base, unsigned temp_reg, unsigned cp_reg)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_MOV, 8));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_OUTPUT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, out_reg);
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(
                 D3D11_SB_OPERAND_TYPE_INPUT_CONTROL_POINT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
             D3D10_SB_OPERAND_4_COMPONENT_NOSWIZZLE |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_2D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                1, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, base);
   /* 相对下标：r[temp_reg].x */
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(
                D3D10_SB_4_COMPONENT_X) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, temp_reg);
   hs_emit(s, cp_reg);
}

/* 一条 min o[寄存器].mask, l(立即数)：把控制点内容换成常量，读域的输入时
 * 不关心值，只关心形状。 */
static void
ds_mov_out_imm(struct hs_stream *s, unsigned out_reg, unsigned mask, float value)
{
   hs_mov_output_imm(s, out_reg, mask, value);
}

struct ds_tgsi_stats {
   unsigned input_decls;
   unsigned output_decls;
   unsigned patch_input_decls;
   unsigned tess_coord_decls;
   unsigned outer_inputs;
   unsigned inner_inputs;
   unsigned rets;
   /* 四个 TES 属性与两个外壳属性：~0u 表示没发。 */
   unsigned prim_mode;
   unsigned spacing;
   unsigned order_cw;
   unsigned point_mode;
   unsigned tcs_round_pow2;
   unsigned tcs_factor_max;
};

#define DS_PROP_UNSET (~0u)

static void
scan_ds_tgsi(const struct tgsi_token *tokens, struct ds_tgsi_stats *st)
{
   struct tgsi_parse_context ctx;

   memset(st, 0, sizeof *st);
   st->prim_mode = DS_PROP_UNSET;
   st->spacing = DS_PROP_UNSET;
   st->order_cw = DS_PROP_UNSET;
   st->point_mode = DS_PROP_UNSET;
   st->tcs_round_pow2 = DS_PROP_UNSET;
   st->tcs_factor_max = DS_PROP_UNSET;

   if (tgsi_parse_init(&ctx, tokens) != TGSI_PARSE_OK)
      return;
   while (!tgsi_parse_end_of_tokens(&ctx)) {
      tgsi_parse_token(&ctx);
      if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_DECLARATION) {
         const struct tgsi_full_declaration *d = &ctx.FullToken.FullDeclaration;

         if (d->Declaration.File == TGSI_FILE_INPUT) {
            st->input_decls++;
            if (d->Semantic.Name == TGSI_SEMANTIC_PATCH)
               st->patch_input_decls++;
            else if (d->Semantic.Name == TGSI_SEMANTIC_TESSOUTER)
               st->outer_inputs = d->Range.First;
            else if (d->Semantic.Name == TGSI_SEMANTIC_TESSINNER)
               st->inner_inputs = d->Range.First;
         } else if (d->Declaration.File == TGSI_FILE_SYSTEM_VALUE) {
            /* 域坐标是系统值（TESSCOORD），不是普通输入寄存器。 */
            if (d->Semantic.Name == TGSI_SEMANTIC_TESSCOORD)
               st->tess_coord_decls++;
         } else if (d->Declaration.File == TGSI_FILE_OUTPUT) {
            st->output_decls++;
         }
      } else if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_PROPERTY) {
         const struct tgsi_full_property *p = &ctx.FullToken.FullProperty;

         switch (p->Property.PropertyName) {
         case TGSI_PROPERTY_TES_PRIM_MODE:
            st->prim_mode = p->u[0].Data;
            break;
         case TGSI_PROPERTY_TES_SPACING:
            st->spacing = p->u[0].Data;
            break;
         case TGSI_PROPERTY_TES_VERTEX_ORDER_CW:
            st->order_cw = p->u[0].Data;
            break;
         case TGSI_PROPERTY_TES_POINT_MODE:
            st->point_mode = p->u[0].Data;
            break;
         case TGSI_PROPERTY_TCS_TESS_FACTOR_ROUND_TO_POW2:
            st->tcs_round_pow2 = p->u[0].Data;
            break;
         case TGSI_PROPERTY_TCS_TESS_FACTOR_MAX:
            st->tcs_factor_max = p->u[0].Data;
            break;
         default:
            break;
         }
      } else if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_INSTRUCTION) {
         if (ctx.FullToken.FullInstruction.Instruction.Opcode == TGSI_OPCODE_RET)
            st->rets++;
      }
   }
   tgsi_parse_free(&ctx);
}

/* 域读细分因子时落到的分量：按 TESSOUTER/TESSINNER 输入的下标与源 swizzle
 * 逐条数。因子输入不是连着的一段输出，值对不对只能在 TGSI 这一层看。 */
struct ds_factor_reads {
   unsigned outer[4];
   unsigned inner[4];
};

static void
scan_ds_factor_reads(const struct tgsi_token *tokens,
                     struct ds_factor_reads *reads)
{
   struct tgsi_parse_context ctx;
   unsigned outer_index = DS_PROP_UNSET, inner_index = DS_PROP_UNSET;

   memset(reads, 0, sizeof *reads);
   if (tgsi_parse_init(&ctx, tokens) != TGSI_PARSE_OK)
      return;
   while (!tgsi_parse_end_of_tokens(&ctx)) {
      tgsi_parse_token(&ctx);
      if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_DECLARATION) {
         const struct tgsi_full_declaration *d = &ctx.FullToken.FullDeclaration;

         if (d->Declaration.File != TGSI_FILE_INPUT)
            continue;
         if (d->Semantic.Name == TGSI_SEMANTIC_TESSOUTER)
            outer_index = d->Range.First;
         else if (d->Semantic.Name == TGSI_SEMANTIC_TESSINNER)
            inner_index = d->Range.First;
      } else if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_INSTRUCTION) {
         const struct tgsi_full_instruction *in =
            &ctx.FullToken.FullInstruction;

         if (in->Instruction.Opcode != TGSI_OPCODE_MOV ||
             in->Instruction.NumSrcRegs != 1)
            continue;
         if (in->Src[0].Register.File != TGSI_FILE_INPUT)
            continue;
         if (in->Src[0].Register.Index == outer_index)
            reads->outer[in->Src[0].Register.SwizzleX]++;
         else if (in->Src[0].Register.Index == inner_index)
            reads->inner[in->Src[0].Register.SwizzleX]++;
      }
   }
   tgsi_parse_free(&ctx);
}

struct ds_result {
   bool xlate_failed;
   bool nir_failed;
   const char *fail_reason;
   struct ds_tgsi_stats tgsi;
   nir_shader *nir;           /* 调用者负责 ralloc_free */
};

/* 域整链翻译之后的公共部分：与外壳一样供签名由字节码生成与用例自给签名的
 * 两种调用共用。 */
static void
run_domain_chain_tokens(const char *name, const struct tgsi_token *tokens,
                        struct ds_result *r)
{
   memset(r, 0, sizeof *r);

   if (!tokens) {
      r->xlate_failed = true;
      r->fail_reason = dx10_shader_fatal_reason();
      fprintf(stdout, "%s: translate FAILED (clean error): %s\n", name,
              r->fail_reason ? r->fail_reason : "?");
      return;
   }

   scan_ds_tgsi(tokens, &r->tgsi);

   r->nir = tgsi_to_nir(tokens, &g_screen, false);
   FREE((void *)tokens);
   if (!r->nir) {
      r->nir_failed = true;
      r->fail_reason = tgsi_to_nir_last_error();
      fprintf(stdout, "%s: tgsi_to_nir FAILED (clean error): %s\n", name,
              r->fail_reason ? r->fail_reason : "?");
      return;
   }
   nir_validate_shader(r->nir, "D11-SM5.T5 test: domain after tgsi_to_nir");

   fprintf(stdout, "%s: domain tgsi in/out=%u/%u patch=%u coord=%u ret=%u "
                   "prim=%d spacing=%d cw=%d point=%d -> nir prim=%u "
                   "spacing=%u ccw=%u point=%u\n",
           name, r->tgsi.input_decls, r->tgsi.output_decls,
           r->tgsi.patch_input_decls, r->tgsi.tess_coord_decls,
           r->tgsi.rets, (int)r->tgsi.prim_mode, (int)r->tgsi.spacing,
           (int)r->tgsi.order_cw, (int)r->tgsi.point_mode,
           (unsigned)r->nir->info.tess._primitive_mode,
           (unsigned)r->nir->info.tess.spacing,
           (unsigned)!r->nir->info.tess.ccw,
           (unsigned)r->nir->info.tess.point_mode);
}

/* 域的比较到 tgsi_to_nir 与它落成的 NIR；经 poly 编到 panfrost v10 的断言由
 * compile_tes_panfrost 另行做（形态与槽落点见驱动侧的 pan_tess_compile 单测）。 */
static void
run_domain_chain(const char *name, const unsigned *code, struct ds_result *r)
{
   /* 三段签名按字节码的声明生成，与外壳的 run_hull_chain 相同。 */
   run_domain_chain_tokens(name, test_translate(code, NULL, NULL), r);
}

/* 最小的域程序：声明段加一个 SV_Position 输出。 */
static void
ds_build_minimal(struct hs_stream *s, unsigned domain, unsigned partitioning,
                 unsigned output_primitive)
{
   ds_program_init(s, 5);
   ds_decls(s, 3, domain, partitioning, output_primitive);
   hs_dcl_output_siv(s, 0, HS_MASK_XYZW, D3D10_SB_NAME_POSITION);
   ds_mov_out_imm(s, 0, HS_MASK_XYZW, 0.5f);
   hs_insn0(s, D3D10_SB_OPCODE_RET);
   hs_finalize(s);
}

/* 三个细分声明的逐值换算：域、划分方式（含 2 的幂）、输出拓扑（含绕向）。 */
static void
run_ds_shape_tests(void)
{
   static const struct {
      unsigned domain;
      unsigned prim_mode;
      unsigned nir_prim;
   } domains[] = {
      {D3D11_SB_TESSELLATOR_DOMAIN_ISOLINE, MESA_PRIM_LINES,
       TESS_PRIMITIVE_ISOLINES},
      {D3D11_SB_TESSELLATOR_DOMAIN_TRI, MESA_PRIM_TRIANGLES,
       TESS_PRIMITIVE_TRIANGLES},
      {D3D11_SB_TESSELLATOR_DOMAIN_QUAD, MESA_PRIM_QUADS,
       TESS_PRIMITIVE_QUADS},
   };
   static const struct {
      unsigned partitioning;
      unsigned spacing;
      unsigned nir_spacing;
   } partitions[] = {
      {D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER, PIPE_TESS_SPACING_EQUAL,
       TESS_SPACING_EQUAL},
      /* 2 的幂：外壳把因子取到 2 的幂，域按等值间隔。 */
      {D3D11_SB_TESSELLATOR_PARTITIONING_POW2, PIPE_TESS_SPACING_EQUAL,
       TESS_SPACING_EQUAL},
      {D3D11_SB_TESSELLATOR_PARTITIONING_FRACTIONAL_ODD,
       PIPE_TESS_SPACING_FRACTIONAL_ODD, TESS_SPACING_FRACTIONAL_ODD},
      {D3D11_SB_TESSELLATOR_PARTITIONING_FRACTIONAL_EVEN,
       PIPE_TESS_SPACING_FRACTIONAL_EVEN, TESS_SPACING_FRACTIONAL_EVEN},
   };
   struct hs_stream s;
   struct ds_result r;
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(domains); i++) {
      char name[64];

      ds_build_minimal(&s, domains[i].domain,
                       D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER,
                       D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
      snprintf(name, sizeof name, "ds_domain_%u", domains[i].domain);
      run_domain_chain(name, hs_finalize(&s), &r);
      CHECK(!r.xlate_failed, "%s: translation failed (%s)", name,
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.nir != NULL, "%s: tgsi_to_nir failed (%s)", name,
            r.fail_reason ? r.fail_reason : "?");
      if (!r.nir)
         continue;
      CHECK(r.tgsi.prim_mode == domains[i].prim_mode,
            "%s: TES_PRIM_MODE %d, want %u", name, (int)r.tgsi.prim_mode,
            domains[i].prim_mode);
      CHECK((unsigned)r.nir->info.tess._primitive_mode == domains[i].nir_prim,
            "%s: NIR primitive mode %u, want %u", name,
            (unsigned)r.nir->info.tess._primitive_mode, domains[i].nir_prim);
      CHECK(r.tgsi.spacing == PIPE_TESS_SPACING_EQUAL,
            "%s: TES_SPACING %d, want equal", name, (int)r.tgsi.spacing);
      CHECK(r.tgsi.order_cw == 1, "%s: TES_VERTEX_ORDER_CW %d, want 1", name,
            (int)r.tgsi.order_cw);
      CHECK(r.tgsi.point_mode == DS_PROP_UNSET,
            "%s: TES_POINT_MODE emitted for a triangle output", name);
      /* 域程序不发 2 的幂外壳属性：那是外壳写因子时用的。 */
      CHECK(r.tgsi.tcs_round_pow2 == DS_PROP_UNSET,
            "%s: the domain program must not set TCS_TESS_FACTOR_ROUND_TO_POW2",
            name);
      ralloc_free(r.nir);
   }

   for (i = 0; i < ARRAY_SIZE(partitions); i++) {
      char name[64];

      ds_build_minimal(&s, D3D11_SB_TESSELLATOR_DOMAIN_TRI,
                       partitions[i].partitioning,
                       D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
      snprintf(name, sizeof name, "ds_partitioning_%u",
               partitions[i].partitioning);
      run_domain_chain(name, hs_finalize(&s), &r);
      CHECK(!r.xlate_failed, "%s: translation failed (%s)", name,
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.nir != NULL, "%s: tgsi_to_nir failed (%s)", name,
            r.fail_reason ? r.fail_reason : "?");
      if (!r.nir)
         continue;
      CHECK(r.tgsi.spacing == partitions[i].spacing,
            "%s: TES_SPACING %d, want %u", name, (int)r.tgsi.spacing,
            partitions[i].spacing);
      CHECK((unsigned)r.nir->info.tess.spacing == partitions[i].nir_spacing,
            "%s: NIR spacing %u, want %u", name,
            (unsigned)r.nir->info.tess.spacing, partitions[i].nir_spacing);
      CHECK(r.tgsi.tcs_round_pow2 == DS_PROP_UNSET,
            "%s: the domain program must not round factors to powers of two "
            "(the hull does that)", name);
      ralloc_free(r.nir);
   }

   /* 输出拓扑：点、线、三角顺时针、三角逆时针。2（线）没有对应属性。 */
   {
      static const struct {
         unsigned primitive;
         unsigned point_mode;
         unsigned order_cw;
         unsigned nir_point;
         unsigned nir_ccw;
      } outputs[] = {
         /* 点与线不发绕向属性，NIR 的 ccw 保持缺省值 1；顺时针是
          * TES_VERTEX_ORDER_CW = 1，落成 ccw = 0；逆时针反过来。 */
         {D3D11_SB_TESSELLATOR_OUTPUT_POINT, 1, DS_PROP_UNSET, 1, 1},
         {D3D11_SB_TESSELLATOR_OUTPUT_LINE, DS_PROP_UNSET, DS_PROP_UNSET, 0, 1},
         {D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW, DS_PROP_UNSET, 1, 0, 0},
         {D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CCW, DS_PROP_UNSET, 0, 0, 1},
      };

      for (i = 0; i < ARRAY_SIZE(outputs); i++) {
         char name[64];

         ds_build_minimal(&s, D3D11_SB_TESSELLATOR_DOMAIN_QUAD,
                          D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER,
                          outputs[i].primitive);
         snprintf(name, sizeof name, "ds_output_primitive_%u",
                  outputs[i].primitive);
         run_domain_chain(name, hs_finalize(&s), &r);
         CHECK(!r.xlate_failed, "%s: translation failed (%s)", name,
               r.fail_reason ? r.fail_reason : "?");
         CHECK(r.nir != NULL, "%s: tgsi_to_nir failed (%s)", name,
               r.fail_reason ? r.fail_reason : "?");
         if (!r.nir)
            continue;
         CHECK(r.tgsi.point_mode == outputs[i].point_mode,
               "%s: TES_POINT_MODE %d, want %d", name,
               (int)r.tgsi.point_mode, (int)outputs[i].point_mode);
         CHECK(r.tgsi.order_cw == outputs[i].order_cw,
               "%s: TES_VERTEX_ORDER_CW %d, want %d", name,
               (int)r.tgsi.order_cw, (int)outputs[i].order_cw);
         CHECK((unsigned)r.nir->info.tess.point_mode == outputs[i].nir_point,
               "%s: NIR point_mode %u, want %u", name,
               (unsigned)r.nir->info.tess.point_mode, outputs[i].nir_point);
         /* NIR 的 ccw = !TES_VERTEX_ORDER_CW；没声明时按缺省（顺时针）。 */
         CHECK((unsigned)r.nir->info.tess.ccw == outputs[i].nir_ccw,
               "%s: NIR ccw %u, want %u", name,
               (unsigned)r.nir->info.tess.ccw, outputs[i].nir_ccw);
         ralloc_free(r.nir);
      }
   }

   /* 没声明划分方式与输出拓扑（真实 fxc 的 ds_5_0 就是这样）：间隔按 D3D
    * 的缺省（整数 → 等值），输出拓扑两个属性都不发。 */
   ds_program_init(&s, 5);
   hs_insn0(&s, D3D10_SB_OPCODE_DCL_GLOBAL_FLAGS);
   hs_dcl_shape(&s, DX11_SM5_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT, 3);
   hs_dcl_shape(&s, DX11_SM5_OPCODE_DCL_TESS_DOMAIN,
                D3D11_SB_TESSELLATOR_DOMAIN_TRI);
   hs_dcl_output_siv(&s, 0, HS_MASK_XYZW, D3D10_SB_NAME_POSITION);
   ds_mov_out_imm(&s, 0, HS_MASK_XYZW, 1.0f);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_domain_chain("ds_only_domain_declared", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed, "ds_only_domain_declared: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "ds_only_domain_declared: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      CHECK(r.tgsi.prim_mode == MESA_PRIM_TRIANGLES,
            "ds_only_domain_declared: TES_PRIM_MODE %d, want triangles",
            (int)r.tgsi.prim_mode);
      CHECK(r.tgsi.spacing == PIPE_TESS_SPACING_EQUAL,
            "ds_only_domain_declared: TES_SPACING %d, want equal (the D3D "
            "default is integer)", (int)r.tgsi.spacing);
      CHECK(r.tgsi.point_mode == DS_PROP_UNSET &&
            r.tgsi.order_cw == DS_PROP_UNSET,
            "ds_only_domain_declared: output topology properties emitted "
            "without a declaration");
      ralloc_free(r.nir);
   }

   /* 真实 fxc 的 ds_5_0（只声明域这一项）：域这一路的行为不变，仍按 D3D 的
    * 缺省发等值间隔，输出拓扑两项不声明。 */
   {
      const struct sm5_corpus_shader *e = find_shader("ds_quad");

      CHECK(e != NULL, "ds_quad: corpus shader is missing");
      if (e) {
         run_domain_chain("ds_quad_domain_only", e->code, &r);
         CHECK(!r.xlate_failed, "ds_quad_domain_only: translation failed (%s)",
               r.fail_reason ? r.fail_reason : "?");
         CHECK(r.nir != NULL, "ds_quad_domain_only: tgsi_to_nir failed (%s)",
               r.fail_reason ? r.fail_reason : "?");
         if (r.nir) {
            CHECK(r.nir->info.tess._primitive_mode == TESS_PRIMITIVE_QUADS,
                  "ds_quad_domain_only: NIR primitive mode %u, want quads",
                  (unsigned)r.nir->info.tess._primitive_mode);
            CHECK(r.nir->info.tess.spacing == TESS_SPACING_EQUAL,
                  "ds_quad_domain_only: NIR spacing %u, want equal",
                  (unsigned)r.nir->info.tess.spacing);
            /* 域没声明输出拓扑：TES 一路仍按 tgsi_to_nir 的 ccw = !value
             * 把缺省的 0 读成逆时针，与改动前相同。 */
            CHECK(r.nir->info.tess.ccw && !r.nir->info.tess.point_mode,
                  "ds_quad_domain_only: NIR ccw %u / point_mode %u, want the "
                  "unchanged defaults",
                  (unsigned)r.nir->info.tess.ccw,
                  (unsigned)r.nir->info.tess.point_mode);
            ralloc_free(r.nir);
         }
      }
   }

   fprintf(stdout, "domain shape: three domains, four partitionings and four "
                   "output topologies turned into TES_* properties\n");
}

/* 域的输入：域坐标、按控制点编号读输入控制点（含相对下标）、补丁常量、
 * 细分因子的排列表。 */
static void
run_ds_input_tests(void)
{
   struct hs_stream s;
   struct ds_result r;

   /* 域坐标与控制点一起用，输出 SV_Position；真实 fxc 的形状。 */
   ds_program_init(&s, 5);
   ds_decls(&s, 3, D3D11_SB_TESSELLATOR_DOMAIN_TRI,
            D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER,
            D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
   ds_dcl_input_domain(&s, DS_MASK_XYZ);
   hs_dcl_input_cp(&s, D3D11_SB_OPERAND_TYPE_INPUT_CONTROL_POINT, 3, 0,
                   HS_MASK_XYZW);
   hs_dcl_output_siv(&s, 0, HS_MASK_XYZW, D3D10_SB_NAME_POSITION);
   ds_add_out_cp_domain(&s, 0, HS_MASK_XYZW, 1, 0);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_domain_chain("ds_domain_coord", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed, "ds_domain_coord: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "ds_domain_coord: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      nir_variable *in_var =
         find_io_var(r.nir, nir_var_shader_in, VARYING_SLOT_VAR0);
      nir_variable *out_var =
         find_io_var(r.nir, nir_var_shader_out, VARYING_SLOT_POS);

      CHECK(r.tgsi.tess_coord_decls == 1,
            "ds_domain_coord: %u TESSCOORD declaration(s), want 1",
            r.tgsi.tess_coord_decls);
      /* 域着色器不发 RET：tgsi_to_nir 的输出存储在指令流之后，ret 会让它们
       * 变成死代码。 */
      CHECK(r.tgsi.rets == 0, "ds_domain_coord: %u TGSI RET(s), want 0",
            r.tgsi.rets);
      CHECK(count_intrinsic(r.nir, nir_intrinsic_load_tess_coord) >= 1,
            "ds_domain_coord: no load_tess_coord");
      CHECK(in_var != NULL, "ds_domain_coord: no control point input");
      if (in_var) {
         /* 域与外壳的输入控制点在 NIR 里是控制点数组。 */
         CHECK(glsl_type_is_array(in_var->type),
               "ds_domain_coord: the control point input is not an array");
      }
      CHECK(out_var != NULL, "ds_domain_coord: no position output");
      if (out_var)
         CHECK(count_var_intrinsic(r.nir, out_var,
                                   nir_intrinsic_store_deref) == 1,
               "ds_domain_coord: the position output is not stored once");
      ralloc_free(r.nir);
   }

   /* 补丁常量输入：普通的 dcl_input vpc0，与细分因子分开声明。 */
   ds_program_init(&s, 5);
   ds_decls(&s, 3, D3D11_SB_TESSELLATOR_DOMAIN_TRI,
            D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER,
            D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
   hs_dcl_input_patch(&s, 0, HS_MASK_XYZW);
   hs_dcl_output_cp(&s, D3D10_SB_OPERAND_TYPE_OUTPUT, 1,
                    HS_MASK_X | HS_MASK_Y);
   ds_mov_out_patch(&s, 1, HS_MASK_X | HS_MASK_Y, 0);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_domain_chain("ds_patch_input", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed, "ds_patch_input: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "ds_patch_input: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      nir_variable *patch_in =
         find_io_var(r.nir, nir_var_shader_in, VARYING_SLOT_PATCH0 + 0);
      nir_variable *out_var =
         find_io_var(r.nir, nir_var_shader_out, VARYING_SLOT_VAR1);

      CHECK(r.tgsi.patch_input_decls == 1,
            "ds_patch_input: %u patch input declaration(s), want 1",
            r.tgsi.patch_input_decls);
      CHECK(patch_in != NULL, "ds_patch_input: no PATCH0 input");
      if (patch_in) {
         CHECK(patch_in->data.patch,
               "ds_patch_input: the patch constant is not patch-level");
         CHECK(count_var_intrinsic(r.nir, patch_in,
                                   nir_intrinsic_load_deref) == 1,
               "ds_patch_input: the patch constant is not read once");
      }
      CHECK(out_var != NULL, "ds_patch_input: no o1 output");
      if (out_var)
         CHECK(count_var_intrinsic(r.nir, out_var,
                                   nir_intrinsic_store_deref) == 1,
               "ds_patch_input: o1 is not stored once");
      ralloc_free(r.nir);
   }

   /* 按控制点编号读第 31 个控制点（32 个控制点的补丁）。 */
   ds_program_init(&s, 5);
   ds_decls(&s, 32, D3D11_SB_TESSELLATOR_DOMAIN_TRI,
            D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER,
            D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
   hs_dcl_input_cp(&s, D3D11_SB_OPERAND_TYPE_INPUT_CONTROL_POINT, 32, 0,
                   HS_MASK_XYZW);
   hs_dcl_output_siv(&s, 0, HS_MASK_XYZW, D3D10_SB_NAME_POSITION);
   hs_mov_output_from_cp(&s, 0, HS_MASK_XYZW,
                        D3D11_SB_OPERAND_TYPE_INPUT_CONTROL_POINT, 31, 0);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_domain_chain("ds_control_point_31", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed, "ds_control_point_31: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "ds_control_point_31: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      CHECK(r.tgsi.input_decls == 1,
            "ds_control_point_31: %u input declaration(s), want 1",
            r.tgsi.input_decls);
      CHECK(r.nir->info.inputs_read & (1ull << VARYING_SLOT_VAR0),
            "ds_control_point_31: the control point input is not read");
      ralloc_free(r.nir);
   }

   /* 控制点下标来自寄存器：v[r0.x + 0][0]。 */
   ds_program_init(&s, 5);
   ds_decls(&s, 4, D3D11_SB_TESSELLATOR_DOMAIN_QUAD,
            D3D11_SB_TESSELLATOR_PARTITIONING_FRACTIONAL_ODD,
            D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
   hs_dcl_dword(&s, D3D10_SB_OPCODE_DCL_TEMPS, 1);
   hs_dcl_input_cp(&s, D3D11_SB_OPERAND_TYPE_INPUT_CONTROL_POINT, 4, 0,
                   HS_MASK_XYZW);
   hs_dcl_output_siv(&s, 0, HS_MASK_XYZW, D3D10_SB_NAME_POSITION);
   ds_mov_out_cp_relative(&s, 0, HS_MASK_XYZW, 0, 0, 0);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_domain_chain("ds_control_point_relative", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed, "ds_control_point_relative: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "ds_control_point_relative: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      CHECK(r.nir->info.inputs_read & (1ull << VARYING_SLOT_VAR0),
            "ds_control_point_relative: the control point input is not read");
      ralloc_free(r.nir);
   }

   /* 细分因子输入的排列表：三种域 × 各自的因子，读进不同的输出。表与
    * rk3588gpu-win/docs/d3d11/sm5/hull/design.md 的"细分因子的排列"一节、外壳写因子用的
    * 表是同一张。 */
   {
      static const struct hs_factor_entry tri[] = {
         {0, D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR, false, 0},
         {1, D3D11_SB_NAME_FINAL_TRI_V_EQ_0_EDGE_TESSFACTOR, false, 1},
         {2, D3D11_SB_NAME_FINAL_TRI_W_EQ_0_EDGE_TESSFACTOR, false, 2},
         {3, D3D11_SB_NAME_FINAL_TRI_INSIDE_TESSFACTOR,      true,  0},
      };
      static const struct hs_factor_entry quad[] = {
         {0, D3D11_SB_NAME_FINAL_QUAD_U_EQ_0_EDGE_TESSFACTOR, false, 0},
         {1, D3D11_SB_NAME_FINAL_QUAD_V_EQ_0_EDGE_TESSFACTOR, false, 1},
         {2, D3D11_SB_NAME_FINAL_QUAD_U_EQ_1_EDGE_TESSFACTOR, false, 2},
         {3, D3D11_SB_NAME_FINAL_QUAD_V_EQ_1_EDGE_TESSFACTOR, false, 3},
         {4, D3D11_SB_NAME_FINAL_QUAD_U_INSIDE_TESSFACTOR,    true,  0},
         {5, D3D11_SB_NAME_FINAL_QUAD_V_INSIDE_TESSFACTOR,    true,  1},
      };
      static const struct hs_factor_entry line[] = {
         {0, D3D11_SB_NAME_FINAL_LINE_DENSITY_TESSFACTOR, false, 0},
         {1, D3D11_SB_NAME_FINAL_LINE_DETAIL_TESSFACTOR,  false, 1},
      };
      static const struct hs_factor_case cases[] = {
         {"ds_factor_table_tri", D3D11_SB_TESSELLATOR_DOMAIN_TRI, tri,
          ARRAY_SIZE(tri), 3, 1},
         {"ds_factor_table_quad", D3D11_SB_TESSELLATOR_DOMAIN_QUAD, quad,
          ARRAY_SIZE(quad), 4, 2},
         {"ds_factor_table_isoline", D3D11_SB_TESSELLATOR_DOMAIN_ISOLINE,
          line, ARRAY_SIZE(line), 2, 0},
      };
      unsigned c;

      for (c = 0; c < ARRAY_SIZE(cases); c++) {
         const struct hs_factor_case *fc = &cases[c];
         const struct tgsi_token *tokens;
         struct ds_factor_reads reads;
         unsigned i, comp, total_outer = 0, total_inner = 0;

         ds_program_init(&s, 5);
         ds_decls(&s, 3, fc->domain,
                  D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER,
                  D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
         for (i = 0; i < fc->nr_entries; i++)
            ds_dcl_input_factor(&s, fc->entries[i].reg, HS_MASK_X,
                                fc->entries[i].name);
         for (i = 0; i < fc->nr_entries; i++) {
            hs_dcl_output_cp(&s, D3D10_SB_OPERAND_TYPE_OUTPUT, i, HS_MASK_X);
            ds_mov_out_patch(&s, i, HS_MASK_X, fc->entries[i].reg);
         }
         hs_insn0(&s, D3D10_SB_OPCODE_RET);

         tokens = test_translate(hs_finalize(&s), NULL, NULL);
         CHECK(tokens != NULL, "%s: translation failed (%s)", fc->name,
               dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
         if (!tokens)
            continue;

         scan_ds_factor_reads(tokens, &reads);
         for (i = 0; i < fc->nr_entries; i++) {
            const unsigned *counts =
               fc->entries[i].inner ? reads.inner : reads.outer;

            CHECK(counts[fc->entries[i].component] == 1,
                  "%s: factor o%u (system value %u) reads %s.%c %u time(s), "
                  "want exactly 1", fc->name, fc->entries[i].reg,
                  (unsigned)fc->entries[i].name,
                  fc->entries[i].inner ? "TESSINNER" : "TESSOUTER",
                  'x' + fc->entries[i].component,
                  counts[fc->entries[i].component]);
         }
         for (comp = 0; comp < 4; comp++) {
            total_outer += reads.outer[comp];
            total_inner += reads.inner[comp];
         }
         CHECK(total_outer == fc->nr_outer,
               "%s: %u reads of TESSOUTER, want %u", fc->name, total_outer,
               fc->nr_outer);
         CHECK(total_inner == fc->nr_inner,
               "%s: %u reads of TESSINNER, want %u", fc->name, total_inner,
               fc->nr_inner);
         FREE((void *)tokens);
      }
   }

   fprintf(stdout, "domain input: domain coordinate, control point reads "
                   "(immediate and relative), patch constants and the "
                   "tessellation factor table\n");
}

/* -------------------------------------------------------------------------
 * 域侧的因子输入经 src/poly 改写后的落点。
 *
 * 上一条用例核到 TGSI 的源寄存器（TESSOUTER/TESSINNER 的哪一位）。这里再
 * 核一步：poly_nir_lower_tes 把域转为读缓冲的顶点程序时，因子从 tess 参数
 * 缓冲的固定槽取（0～3 是 outer、4～5 是 inner，见 src/poly/geometry.h 的
 * poly_tcs_out_offs_el）。程序也进 panfrost 编译。
 * ------------------------------------------------------------------------- */

/* 值追到 poly 改写后的载入。因子输入在 tgsi_to_nir 里是先拼成向量再取
 * 分量，所以允许经过一层 vec；能追出来的槽必须唯一。 */
static bool
ds_poly_scalar_slot(nir_scalar sc, unsigned depth, unsigned *slot)
{
   nir_alu_instr *alu;
   nir_intrinsic_instr *intr;

   sc = nir_scalar_chase_movs(sc);

   if (nir_scalar_is_intrinsic(sc)) {
      intr = nir_scalar_as_intrinsic(sc);
      if (intr->intrinsic == nir_intrinsic_load_global_constant ||
          intr->intrinsic == nir_intrinsic_load_global)
         return tess_factor_slot(intr->src[0].ssa, slot);
      return false;
   }

   alu = nir_scalar_as_alu(sc);
   if (!alu || depth >= 3)
      return false;

   if (alu->op == nir_op_vec2 || alu->op == nir_op_vec3 ||
       alu->op == nir_op_vec4) {
      unsigned found = 0, cand_slot = 0;

      for (unsigned i = 0; i < nir_op_infos[alu->op].num_inputs; i++) {
         unsigned s;

         if (ds_poly_scalar_slot(
                nir_get_scalar(alu->src[i].src.ssa, alu->src[i].swizzle[0]),
                depth + 1, &s)) {
            if (found && s != cand_slot)
               return false;
            cand_slot = s;
            found++;
         }
      }
      if (found) {
         *slot = cand_slot;
         return true;
      }
   }
   return false;
}

static bool
ds_poly_value_slot(nir_def *def, unsigned *slot)
{
   return ds_poly_scalar_slot(nir_get_scalar(def, 0), 0, slot);
}

static void
run_ds_poly_factor_tests(void)
{
   static const struct hs_factor_entry tri[] = {
      {0, D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR, false, 0},
      {1, D3D11_SB_NAME_FINAL_TRI_V_EQ_0_EDGE_TESSFACTOR, false, 1},
      {2, D3D11_SB_NAME_FINAL_TRI_W_EQ_0_EDGE_TESSFACTOR, false, 2},
      {3, D3D11_SB_NAME_FINAL_TRI_INSIDE_TESSFACTOR,      true,  0},
   };
   static const struct hs_factor_entry quad[] = {
      {0, D3D11_SB_NAME_FINAL_QUAD_U_EQ_0_EDGE_TESSFACTOR, false, 0},
      {1, D3D11_SB_NAME_FINAL_QUAD_V_EQ_0_EDGE_TESSFACTOR, false, 1},
      {2, D3D11_SB_NAME_FINAL_QUAD_U_EQ_1_EDGE_TESSFACTOR, false, 2},
      {3, D3D11_SB_NAME_FINAL_QUAD_V_EQ_1_EDGE_TESSFACTOR, false, 3},
      {4, D3D11_SB_NAME_FINAL_QUAD_U_INSIDE_TESSFACTOR,    true,  0},
      {5, D3D11_SB_NAME_FINAL_QUAD_V_INSIDE_TESSFACTOR,    true,  1},
   };
   static const struct hs_factor_entry isoline[] = {
      {0, D3D11_SB_NAME_FINAL_LINE_DENSITY_TESSFACTOR, false, 0},
      {1, D3D11_SB_NAME_FINAL_LINE_DETAIL_TESSFACTOR,  false, 1},
   };
   static const struct hs_factor_case cases[] = {
      {"ds_poly_factor_tri", D3D11_SB_TESSELLATOR_DOMAIN_TRI, tri,
       ARRAY_SIZE(tri), 3, 1},
      {"ds_poly_factor_quad", D3D11_SB_TESSELLATOR_DOMAIN_QUAD, quad,
       ARRAY_SIZE(quad), 4, 2},
      {"ds_poly_factor_isoline", D3D11_SB_TESSELLATOR_DOMAIN_ISOLINE,
       isoline, ARRAY_SIZE(isoline), 2, 0},
   };
   static const struct {
      const char *tag;
      unsigned partitioning;
   } partitions[] = {
      {"integer", D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER},
      {"pow2", D3D11_SB_TESSELLATOR_PARTITIONING_POW2},
      {"frac_odd", D3D11_SB_TESSELLATOR_PARTITIONING_FRACTIONAL_ODD},
      {"frac_even", D3D11_SB_TESSELLATOR_PARTITIONING_FRACTIONAL_EVEN},
   };
   struct hs_stream s;
   unsigned c, p, compiled = 0;

   for (c = 0; c < ARRAY_SIZE(cases); c++) {
      for (p = 0; p < ARRAY_SIZE(partitions); p++) {
         const struct hs_factor_case *k = &cases[c];
         struct ds_result r;
         struct tess_pan_result t;
         char name[96];
         nir_shader *low;
         unsigned seen = 0;

         snprintf(name, sizeof name, "%s_%s", k->name, partitions[p].tag);

         ds_program_init(&s, 5);
         ds_decls(&s, 3, k->domain, partitions[p].partitioning,
                  D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
         for (unsigned i = 0; i < k->nr_entries; i++)
            ds_dcl_input_factor(&s, k->entries[i].reg, HS_MASK_X,
                                k->entries[i].name);
         for (unsigned i = 0; i < k->nr_entries; i++) {
            hs_dcl_output_cp(&s, D3D10_SB_OPERAND_TYPE_OUTPUT, i, HS_MASK_X);
            ds_mov_out_patch(&s, i, HS_MASK_X, k->entries[i].reg);
         }
         /* 真实的域着色器一定写 SV_Position。panfrost 编顶点程序时没有位置
          * 输出会编出空程序，所以这里照真实形状写一个。 */
         hs_dcl_output_siv(&s, k->nr_entries, HS_MASK_XYZW,
                           D3D10_SB_NAME_POSITION);
         ds_mov_out_imm(&s, k->nr_entries, HS_MASK_XYZW, 0.5f);
         hs_insn0(&s, D3D10_SB_OPCODE_RET);

         run_domain_chain(name, hs_finalize(&s), &r);
         CHECK(!r.xlate_failed, "%s: translation failed (%s)", name,
               r.fail_reason ? r.fail_reason : "?");
         CHECK(r.nir != NULL, "%s: tgsi_to_nir failed (%s)", name,
               r.fail_reason ? r.fail_reason : "?");
         if (!r.nir)
            continue;

         low = nir_shader_clone(NULL, r.nir);
         tess_lower_tes(low);
         nir_validate_shader(low, "D11-SM5.T6 test: domain after poly");

         nir_foreach_function_impl(impl, low) {
            nir_foreach_block(block, impl) {
               nir_foreach_instr(instr, block) {
                  nir_intrinsic_instr *intr;
                  unsigned loc, out, slot, want;

                  if (instr->type != nir_instr_type_intrinsic)
                     continue;
                  intr = nir_instr_as_intrinsic(instr);
                  if (intr->intrinsic != nir_intrinsic_store_output)
                     continue;
                  loc = nir_intrinsic_io_semantics(intr).location;
                  if (loc < VARYING_SLOT_VAR0)
                     continue;
                  out = loc - VARYING_SLOT_VAR0;
                  if (out >= k->nr_entries)
                     continue;

                  /* 每条因子各写一个输出寄存器，输出 i 读的是 o[i] */
                  want = k->entries[out].inner ? 4 + k->entries[out].component :
                                                 k->entries[out].component;
                  if (!ds_poly_value_slot(intr->src[0].ssa, &slot)) {
                     CHECK(false, "%s: output o%u does not read a poly factor "
                           "slot", name, out);
                     continue;
                  }
                  CHECK(slot == want,
                        "%s: output o%u reads poly factor slot %u, want %u",
                        name, out, slot, want);
                  seen++;
               }
            }
         }
         CHECK(seen == k->nr_entries,
               "%s: %u output stores read a poly factor slot, want %u", name,
               seen, k->nr_entries);
         ralloc_free(low);

         CHECK(compile_tes_panfrost(r.nir, &t),
               "%s: the domain program did not compile through poly and "
               "panfrost", name);
         CHECK(t.prog.bytes > 0,
               "%s: empty panfrost binary for the domain program", name);
         compiled++;
         ralloc_free(r.nir);
      }
   }

   CHECK(compiled == ARRAY_SIZE(cases) * ARRAY_SIZE(partitions),
         "domain poly factor table: only %u of %u programs compiled", compiled,
         (unsigned)(ARRAY_SIZE(cases) * ARRAY_SIZE(partitions)));
   fprintf(stdout, "domain poly factor table: 3 domains x 4 partitionings read "
                   "the documented poly slots and compile through panfrost\n");
}

/* 回错：域的必需声明、四个枚举的每个值与保留值、因子输入的形状、只属于
 * 外壳的项。 */
static void
run_ds_reject_tests(void)
{
   struct hs_stream s;
   struct ds_result r;

   /* 没有 dcl_tess_domain：tgsi_to_nir 的 TES_PRIM_MODE 没有缺省值。 */
   ds_program_init(&s, 5);
   hs_insn0(&s, D3D10_SB_OPCODE_DCL_GLOBAL_FLAGS);
   hs_dcl_shape(&s, DX11_SM5_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT, 3);
   hs_dcl_output_siv(&s, 0, HS_MASK_XYZW, D3D10_SB_NAME_POSITION);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_domain_chain("ds_no_domain", hs_finalize(&s), &r);
   CHECK(r.xlate_failed, "ds_no_domain: did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "dcl_tess_domain"),
         "ds_no_domain: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");

   /* 域 0：UNDEFINED。域字段只有两位，4 编不进记号（会落成 0），所以这里
    * 只有 0；划分方式与输出拓扑是三位，下面的 5～7 是真正的保留值。 */
   {
      static const unsigned bad[] = {0};
      unsigned i;

      for (i = 0; i < ARRAY_SIZE(bad); i++) {
         char name[64];

         ds_build_minimal(&s, bad[i],
                          D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER,
                          D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
         snprintf(name, sizeof name, "ds_domain_bad_%u", bad[i]);
         run_domain_chain(name, hs_finalize(&s), &r);
         CHECK(r.xlate_failed, "%s: did not fail", name);
         CHECK(r.fail_reason && strstr(r.fail_reason, "must be 1..3"),
               "%s: reason \"%s\"", name,
               r.fail_reason ? r.fail_reason : "?");
      }
   }

   /* 划分方式与输出拓扑的 0 与 5～7。 */
   {
      static const unsigned bad[] = {0, 5, 6, 7};
      unsigned i, k;

      for (k = 0; k < 2; k++) {
         D3D10_SB_OPCODE_TYPE type =
            k ? DX11_SM5_OPCODE_DCL_TESS_OUTPUT_PRIMITIVE :
                DX11_SM5_OPCODE_DCL_TESS_PARTITIONING;
         const char *what = k ? "output_primitive" : "partitioning";

         for (i = 0; i < ARRAY_SIZE(bad); i++) {
            char name[64];

            ds_program_init(&s, 5);
            hs_insn0(&s, D3D10_SB_OPCODE_DCL_GLOBAL_FLAGS);
            hs_dcl_shape(&s, DX11_SM5_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT, 3);
            hs_dcl_shape(&s, DX11_SM5_OPCODE_DCL_TESS_DOMAIN,
                         D3D11_SB_TESSELLATOR_DOMAIN_TRI);
            hs_dcl_shape(&s, type, bad[i]);
            hs_dcl_output_siv(&s, 0, HS_MASK_XYZW, D3D10_SB_NAME_POSITION);
            hs_insn0(&s, D3D10_SB_OPCODE_RET);
            snprintf(name, sizeof name, "ds_tess_%s_%u", what, bad[i]);
            run_domain_chain(name, hs_finalize(&s), &r);
            CHECK(r.xlate_failed, "%s: did not fail", name);
            CHECK(r.fail_reason && strstr(r.fail_reason, "must be 1..4"),
                  "%s: reason \"%s\"", name,
                  r.fail_reason ? r.fail_reason : "?");
         }
      }
   }

   /* 细分因子输入带了不是因子的系统值。 */
   ds_program_init(&s, 5);
   ds_decls(&s, 3, D3D11_SB_TESSELLATOR_DOMAIN_TRI,
            D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER,
            D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
   ds_dcl_input_factor(&s, 0, HS_MASK_X, D3D10_SB_NAME_POSITION);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_domain_chain("ds_factor_not_factor", hs_finalize(&s), &r);
   CHECK(r.xlate_failed, "ds_factor_not_factor: did not fail");
   CHECK(r.fail_reason &&
         strstr(r.fail_reason, "is not a tessellation factor"),
         "ds_factor_not_factor: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* 因子输入的写掩码不是 .x。 */
   ds_program_init(&s, 5);
   ds_decls(&s, 3, D3D11_SB_TESSELLATOR_DOMAIN_TRI,
            D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER,
            D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
   ds_dcl_input_factor(&s, 0, HS_MASK_X | HS_MASK_Y,
                       D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_domain_chain("ds_factor_mask_xy", hs_finalize(&s), &r);
   CHECK(r.xlate_failed, "ds_factor_mask_xy: did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "factors are scalar"),
         "ds_factor_mask_xy: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* 同一个 vpc 寄存器声明两次。 */
   ds_program_init(&s, 5);
   ds_decls(&s, 3, D3D11_SB_TESSELLATOR_DOMAIN_TRI,
            D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER,
            D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
   ds_dcl_input_factor(&s, 0, HS_MASK_X,
                       D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR);
   ds_dcl_input_factor(&s, 0, HS_MASK_X,
                       D3D11_SB_NAME_FINAL_TRI_V_EQ_0_EDGE_TESSFACTOR);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_domain_chain("ds_factor_declared_twice", hs_finalize(&s), &r);
   CHECK(r.xlate_failed, "ds_factor_declared_twice: did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "declared twice"),
         "ds_factor_declared_twice: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* 同一个 vpc 先声明成因子、再声明成补丁常量：反方向也要回错，不能静默
    * 忽略第二次声明（rk3588gpu-win/docs/d3d11/sm5/domain/design.md 的约束）。 */
   ds_program_init(&s, 5);
   ds_decls(&s, 3, D3D11_SB_TESSELLATOR_DOMAIN_TRI,
            D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER,
            D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
   ds_dcl_input_factor(&s, 0, HS_MASK_X,
                       D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR);
   hs_dcl_input_patch(&s, 0, HS_MASK_X);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_domain_chain("ds_patch_declared_after_factor", hs_finalize(&s), &r);
   CHECK(r.xlate_failed, "ds_patch_declared_after_factor: did not fail");
   /* 原因写两次声明各是什么（ShaderTGSI_hs.c 的 hs_pc_set）：先是边的细分因子，
    * 再是补丁常量。 */
   CHECK(r.fail_reason && strstr(r.fail_reason, "declared twice") &&
         strstr(r.fail_reason, "first as an edge tessellation factor") &&
         strstr(r.fail_reason, "then as a patch constant"),
         "ds_patch_declared_after_factor: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* 补丁常量读没有先声明。 */
   ds_program_init(&s, 5);
   ds_decls(&s, 3, D3D11_SB_TESSELLATOR_DOMAIN_TRI,
            D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER,
            D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
   hs_dcl_output_cp(&s, D3D10_SB_OPERAND_TYPE_OUTPUT, 1, HS_MASK_X);
   ds_mov_out_patch(&s, 1, HS_MASK_X, 5);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_domain_chain("ds_patch_read_without_dcl", hs_finalize(&s), &r);
   CHECK(r.xlate_failed, "ds_patch_read_without_dcl: did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "read without dcl_input vpc5"),
         "ds_patch_read_without_dcl: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* 控制点数与 dcl_input_control_point_count 不一致。 */
   ds_program_init(&s, 5);
   ds_decls(&s, 3, D3D11_SB_TESSELLATOR_DOMAIN_TRI,
            D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER,
            D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
   hs_dcl_input_cp(&s, D3D11_SB_OPERAND_TYPE_INPUT_CONTROL_POINT, 4, 0,
                   HS_MASK_XYZW);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_domain_chain("ds_cp_count_mismatch", hs_finalize(&s), &r);
   CHECK(r.xlate_failed, "ds_cp_count_mismatch: did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason,
                                "dcl_input_control_point_count says 3"),
         "ds_cp_count_mismatch: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* vDomain 带下标。 */
   ds_program_init(&s, 5);
   ds_decls(&s, 3, D3D11_SB_TESSELLATOR_DOMAIN_TRI,
            D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER,
            D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
   hs_emit(&s, test_insn_token(D3D10_SB_OPCODE_DCL_INPUT, 3));
   hs_emit(&s, ENCODE_D3D10_SB_OPERAND_TYPE(
                 D3D11_SB_OPERAND_TYPE_INPUT_DOMAIN_POINT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(DS_MASK_XYZ) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(&s, 0);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_domain_chain("ds_domain_coord_with_index", hs_finalize(&s), &r);
   CHECK(r.xlate_failed, "ds_domain_coord_with_index: did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "takes no index"),
         "ds_domain_coord_with_index: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* 域里出现只属于外壳的项：阶段标记、输出控制点数、最大因子、
    * vOutputControlPointID。 */
   {
      static const struct {
         const char *name;
         unsigned opcode;
         const char *match;
      } hull_only[] = {
         {"ds_control_point_phase", DX11_SM5_OPCODE_HS_CONTROL_POINT_PHASE,
          "only the hull stage allows it"},
         {"ds_output_cp_count", DX11_SM5_OPCODE_DCL_OUTPUT_CONTROL_POINT_COUNT,
          "only the hull stage allows it"},
         {"ds_max_tessfactor", DX11_SM5_OPCODE_DCL_HS_MAX_TESSFACTOR,
          "only the hull stage allows it"},
      };
      unsigned i;

      for (i = 0; i < ARRAY_SIZE(hull_only); i++) {
         ds_program_init(&s, 5);
         ds_decls(&s, 3, D3D11_SB_TESSELLATOR_DOMAIN_TRI,
                  D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER,
                  D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
         if (hull_only[i].opcode == DX11_SM5_OPCODE_DCL_HS_MAX_TESSFACTOR)
            hs_dcl_dword(&s, (D3D10_SB_OPCODE_TYPE)hull_only[i].opcode,
                         0x42800000);   /* 64.0f */
         else
            hs_insn0(&s, (D3D10_SB_OPCODE_TYPE)hull_only[i].opcode);
         hs_insn0(&s, D3D10_SB_OPCODE_RET);
         run_domain_chain(hull_only[i].name, hs_finalize(&s), &r);
         CHECK(r.xlate_failed, "%s: did not fail", hull_only[i].name);
         CHECK(r.fail_reason && strstr(r.fail_reason, hull_only[i].match),
               "%s: reason \"%s\"", hull_only[i].name,
               r.fail_reason ? r.fail_reason : "?");
      }
   }

   ds_program_init(&s, 5);
   ds_decls(&s, 3, D3D11_SB_TESSELLATOR_DOMAIN_TRI,
            D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER,
            D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
   hs_dcl_input_id(&s, D3D11_SB_OPERAND_TYPE_OUTPUT_CONTROL_POINT_ID);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_domain_chain("ds_output_cp_id", hs_finalize(&s), &r);
   CHECK(r.xlate_failed, "ds_output_cp_id: did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "only the hull stage allows it"),
         "ds_output_cp_id: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* 外壳在声明段（不在补丁阶段）声明 vpc 因子输入：vpc 只在补丁阶段有，
    * 回错。合并阶段读因子见 run_hs_join_factor_tests。 */
   hs_program_init(&s, 5);
   hs_standard_decls(&s, 2, 2);
   ds_dcl_input_factor(&s, 0, HS_MASK_X,
                       D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_domain_chain("hs_factor_input", hs_finalize(&s), &r);
   CHECK(r.xlate_failed, "hs_factor_input: did not fail");
   CHECK(r.fail_reason &&
         strstr(r.fail_reason, "outside a fork or join phase"),
         "hs_factor_input: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   fprintf(stdout, "domain rejects: missing domain, the tessellation enum "
                   "bounds, factor input shapes and hull-only declarations\n");
}

/* fxc /T ds_5_0 /E main /Qstrip_reflect /Qstrip_debug 编出的域，69 个字。
 * 源码：
 *
 *   cbuffer cb0 : register(b0) { float4 k; };
 *   struct CP { float4 pos : POSITION; };
 *   struct HC { float edge[3] : SV_TessFactor;
 *               float inner   : SV_InsideTessFactor; };
 *   struct DO { float4 pos : SV_Position; };
 *   [domain("tri")]
 *   DO main(HC hc, float3 uvw : SV_DomainLocation, const OutputPatch<CP, 3> p)
 *   {
 *     DO o;
 *     o.pos = float4(uvw, 1.0);
 *     [branch] if (k.x > 0.5) { return o; }
 *     o.pos = p[0].pos * uvw.x + p[1].pos * uvw.y + p[2].pos * uvw.z;
 *     return o;
 *   }
 *
 * 条件块里的 return 编成 if_nz 里的 ret；程序末尾另有一条 ret。 */
static const unsigned ds_ret[] = {
   0x00040050, 0x00000045, 0x01001893, 0x01001095, 0x0100086a, 0x04000059,
   0x00208e46, 0x00000000, 0x00000001, 0x0200005f, 0x0001c072, 0x0400005f,
   0x002190f2, 0x00000003, 0x00000000, 0x04000067, 0x001020f2, 0x00000000,
   0x00000001, 0x02000068, 0x00000001, 0x08000031, 0x00100012, 0x00000000,
   0x00004001, 0x3f000000, 0x0020800a, 0x00000000, 0x00000000, 0x0304001f,
   0x0010000a, 0x00000000, 0x04000036, 0x00102072, 0x00000000, 0x0001c246,
   0x05000036, 0x00102082, 0x00000000, 0x00004001, 0x3f800000, 0x0100003e,
   0x01000015, 0x07000038, 0x001000f2, 0x00000000, 0x0001c556, 0x00219e46,
   0x00000001, 0x00000000, 0x09000032, 0x001000f2, 0x00000000, 0x00219e46,
   0x00000000, 0x00000000, 0x0001c006, 0x00100e46, 0x00000000, 0x09000032,
   0x001020f2, 0x00000000, 0x00219e46, 0x00000002, 0x00000000, 0x0001caa6,
   0x00100e46, 0x00000000, 0x0100003e,
};

/* 域只有一个程序：条件块（if、loop、switch）里的 ret 结束整个着色器，发
 * RET（tgsi_to_nir 在每个主程序 RET 之前存输出）；程序末尾深度为 0 的那条
 * ret 不发。改动前条件块里的 ret 被整个丢掉，提前返回失效，后面的指令照样
 * 改写输出。 */
static void
run_ds_ret_tests(void)
{
   const struct tgsi_token *tokens;
   struct tgsi_parse_context ctx;
   struct ds_result r;
   unsigned rets = 0, rets_in_if = 0, uif_depth = 0;

   tokens = test_translate(ds_ret, NULL, NULL);
   CHECK(tokens != NULL, "ds_ret_in_if: translation failed (%s)",
         dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
   if (tokens && tgsi_parse_init(&ctx, tokens) == TGSI_PARSE_OK) {
      while (!tgsi_parse_end_of_tokens(&ctx)) {
         unsigned op;

         tgsi_parse_token(&ctx);
         if (ctx.FullToken.Token.Type != TGSI_TOKEN_TYPE_INSTRUCTION)
            continue;
         op = ctx.FullToken.FullInstruction.Instruction.Opcode;
         if (op == TGSI_OPCODE_UIF) {
            uif_depth++;
         } else if (op == TGSI_OPCODE_ENDIF) {
            if (uif_depth)
               uif_depth--;
         } else if (op == TGSI_OPCODE_RET) {
            rets++;
            if (uif_depth)
               rets_in_if++;
         }
      }
      tgsi_parse_free(&ctx);
   }
   if (tokens)
      FREE((void *)tokens);
   CHECK(rets == 1, "ds_ret_in_if: %u TGSI RET(s), want 1 (the ret in the "
         "conditional)", rets);
   CHECK(rets_in_if == 1, "ds_ret_in_if: %u RET(s) inside a conditional, "
         "want 1", rets_in_if);

   run_domain_chain("ds_ret_in_if", ds_ret, &r);
   CHECK(!r.xlate_failed, "ds_ret_in_if: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "ds_ret_in_if: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir)
      ralloc_free(r.nir);

   fprintf(stdout, "domain ret: the ret in the conditional ends the shader\n");
}

static void
run_ds_tests(void)
{
   run_ds_shape_tests();
   run_ds_input_tests();
   run_ds_poly_factor_tests();
   run_ds_reject_tests();
   run_ds_ret_tests();
}

/* 顶点与域着色器写两个下标：SV_ViewportArrayIndex 与 SV_RenderTargetArrayIndex
 * 落成 TGSI 的 VIEWPORT_INDEX / LAYER，tgsi_to_nir 之后是 VARYING_SLOT_VIEWPORT /
 * VARYING_SLOT_LAYER 输出（int）。域另走带 DDI 签名的翻译入口，核签名里带这两个
 * 系统值时同样翻得出；再经 poly 编过 panfrost v10（域改写成硬件顶点程序）。 */
static void run_domain_chain_io(
   const char *name, const unsigned *code,
   const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *io, struct ds_result *r);

/* 一条字节码翻到 NIR（外壳与域的签名按字节码生成）：失败时回 NULL 并给出
 * 原因。 */
static nir_shader *
translate_code_to_nir(const unsigned *code, const char **reason)
{
   const struct tgsi_token *tokens = test_translate(code, NULL, NULL);

   if (!tokens) {
      *reason = dx10_shader_fatal_reason();
      return NULL;
   }

   nir_shader *nir = tgsi_to_nir(tokens, &g_screen, false);
   FREE((void *)tokens);
   if (!nir)
      *reason = tgsi_to_nir_last_error();
   return nir;
}

static void
run_layer_viewport_tests(void)
{
   struct hs_stream s;
   struct ds_result dr;

   /* 顶点着色器：o0 位置，o1.x 渲染目标下标，o2.x 视口下标。 */
   memset(&s, 0, sizeof s);
   s.code[0] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
      D3D10_SB_VERTEX_SHADER, 5, 0);
   s.ndw = 2;
   hs_dcl_output_siv(&s, 0, HS_MASK_XYZW, D3D10_SB_NAME_POSITION);
   hs_dcl_output_siv(&s, 1, HS_MASK_X,
                     D3D10_SB_NAME_RENDER_TARGET_ARRAY_INDEX);
   hs_dcl_output_siv(&s, 2, HS_MASK_X, D3D10_SB_NAME_VIEWPORT_ARRAY_INDEX);
   hs_mov_output_imm_bits(&s, 0, HS_MASK_XYZW, 0x3f000000);   /* 0.5f */
   hs_mov_output_imm_bits(&s, 1, HS_MASK_X, 1);
   hs_mov_output_imm_bits(&s, 2, HS_MASK_X, 2);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   {
      const char *reason = NULL;
      nir_shader *vs = translate_code_to_nir(hs_finalize(&s), &reason);

      CHECK(vs != NULL, "vs_layer_viewport: translation failed (%s)",
            reason ? reason : "?");
      if (vs) {
         struct pan_result pr;

         CHECK(find_io_var(vs, nir_var_shader_out, VARYING_SLOT_LAYER) != NULL,
               "vs_layer_viewport: no SV_RenderTargetArrayIndex output");
         CHECK(find_io_var(vs, nir_var_shader_out,
                           VARYING_SLOT_VIEWPORT) != NULL,
               "vs_layer_viewport: no SV_ViewportArrayIndex output");
         CHECK(compile_panfrost(vs, &pr, NULL, NULL) && pr.bytes > 0,
               "vs_layer_viewport: panfrost compile failed");
         ralloc_free(vs);
      }
   }

   /* 域着色器：同一组输出，签名按字节码的声明生成。 */
   ds_program_init(&s, 5);
   ds_decls(&s, 3, D3D11_SB_TESSELLATOR_DOMAIN_TRI,
            D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER,
            D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
   hs_dcl_output_siv(&s, 0, HS_MASK_XYZW, D3D10_SB_NAME_POSITION);
   hs_dcl_output_siv(&s, 1, HS_MASK_X,
                     D3D10_SB_NAME_RENDER_TARGET_ARRAY_INDEX);
   hs_dcl_output_siv(&s, 2, HS_MASK_X, D3D10_SB_NAME_VIEWPORT_ARRAY_INDEX);
   ds_mov_out_imm(&s, 0, HS_MASK_XYZW, 0.5f);
   hs_mov_output_imm_bits(&s, 1, HS_MASK_X, 1);
   hs_mov_output_imm_bits(&s, 2, HS_MASK_X, 2);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_domain_chain("ds_layer_viewport", hs_finalize(&s), &dr);
   CHECK(!dr.xlate_failed, "ds_layer_viewport: translation failed (%s)",
         dr.fail_reason ? dr.fail_reason : "?");
   CHECK(dr.nir != NULL, "ds_layer_viewport: tgsi_to_nir failed (%s)",
         dr.fail_reason ? dr.fail_reason : "?");
   if (dr.nir) {
      struct tess_pan_result tp;

      CHECK(find_io_var(dr.nir, nir_var_shader_out, VARYING_SLOT_LAYER) != NULL,
            "ds_layer_viewport: no SV_RenderTargetArrayIndex output");
      CHECK(find_io_var(dr.nir, nir_var_shader_out, VARYING_SLOT_VIEWPORT) != NULL,
            "ds_layer_viewport: no SV_ViewportArrayIndex output");
      CHECK(compile_tes_panfrost(dr.nir, &tp),
            "ds_layer_viewport: panfrost compile failed");
      ralloc_free(dr.nir);
   }

   /* 带 DDI 签名的域：输出签名里带这两个系统值，翻译入口走
    * Shader_tgsi_translate_tess。 */
   {
      D3D11_1DDIARG_SIGNATURE_ENTRY2 out_entries[3];
      D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES sig;

      memset(out_entries, 0, sizeof out_entries);
      out_entries[0].SystemValue = D3D10_SB_NAME_POSITION;
      out_entries[0].Register = 0;
      out_entries[0].Mask = TGSI_WRITEMASK_XYZW;
      out_entries[1].SystemValue = D3D10_SB_NAME_RENDER_TARGET_ARRAY_INDEX;
      out_entries[1].Register = 1;
      out_entries[1].Mask = TGSI_WRITEMASK_X;
      out_entries[2].SystemValue = D3D10_SB_NAME_VIEWPORT_ARRAY_INDEX;
      out_entries[2].Register = 2;
      out_entries[2].Mask = TGSI_WRITEMASK_X;
      memset(&sig, 0, sizeof sig);
      sig.pOutputSignature = out_entries;
      sig.NumOutputSignatureEntries = ARRAY_SIZE(out_entries);

      ds_program_init(&s, 5);
      ds_decls(&s, 3, D3D11_SB_TESSELLATOR_DOMAIN_TRI,
               D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER,
               D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
      hs_dcl_output_siv(&s, 0, HS_MASK_XYZW, D3D10_SB_NAME_POSITION);
      hs_dcl_output_siv(&s, 1, HS_MASK_X,
                        D3D10_SB_NAME_RENDER_TARGET_ARRAY_INDEX);
      hs_dcl_output_siv(&s, 2, HS_MASK_X, D3D10_SB_NAME_VIEWPORT_ARRAY_INDEX);
      ds_mov_out_imm(&s, 0, HS_MASK_XYZW, 0.5f);
      hs_mov_output_imm_bits(&s, 1, HS_MASK_X, 1);
      hs_mov_output_imm_bits(&s, 2, HS_MASK_X, 2);
      hs_insn0(&s, D3D10_SB_OPCODE_RET);
      run_domain_chain_io("ds_layer_viewport_sig", hs_finalize(&s), &sig, &dr);
      CHECK(!dr.xlate_failed,
            "ds_layer_viewport_sig: translation failed (%s)",
            dr.fail_reason ? dr.fail_reason : "?");
      CHECK(dr.nir != NULL, "ds_layer_viewport_sig: tgsi_to_nir failed (%s)",
            dr.fail_reason ? dr.fail_reason : "?");
      if (dr.nir) {
         CHECK(find_io_var(dr.nir, nir_var_shader_out,
                           VARYING_SLOT_LAYER) != NULL,
               "ds_layer_viewport_sig: no SV_RenderTargetArrayIndex output");
         CHECK(find_io_var(dr.nir, nir_var_shader_out,
                           VARYING_SLOT_VIEWPORT) != NULL,
               "ds_layer_viewport_sig: no SV_ViewportArrayIndex output");
         ralloc_free(dr.nir);
      }
   }

   fprintf(stdout, "layer/viewport: vertex and domain shaders write"
                   " SV_RenderTargetArrayIndex and SV_ViewportArrayIndex\n");
}

/* -------------------------------------------------------------------------
 * 签名进翻译：外壳与域的创建入口把 DDI 的三段签名
 *（D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES）传给翻译入口
 * Shader_tgsi_translate_tess。普通控制点输入与输出在字节码里没有系统值
 * 名字（fxc 只写 dcl_input v[..][..]、dcl_output o..），按签名的输入、输出
 * 两段配对语义与分量；隐式直通按输出签名补语义、按输出条目的掩码搬分量。
 * 外壳与域不带签名翻译时回错。下面的用例自给输入、输出两段（造出字节码
 * 推不出的形状，例如 fxc 裁掉了全部输入声明的直通外壳），补丁常量段仍按
 * 字节码生成（run_hull_chain_io / run_domain_chain_io）；用例要自给补丁常量段
 * 时用 run_hull_chain_sig。
 *
 * 条目按（系统值名字、寄存器、掩码）给。掩码的编码与 TGSI 的写掩码相同
 *（SDK 头 d3d10umddi.h：4 个低位依次是 xyzw），WDK 头
 * d3d11TokenizedProgramFormat.hpp 的 D3D10_SB_NAME 给系统值名字。
 * ------------------------------------------------------------------------- */

/* DDI 签名条目的测试形状：名字、寄存器与掩码。 */
struct tess_sig_entry {
   D3D10_SB_NAME system_value;
   unsigned reg;
   unsigned mask;
};

static void
tess_sig_fill(D3D11_1DDIARG_SIGNATURE_ENTRY2 *entries, unsigned num,
              const struct tess_sig_entry *src)
{
   memset(entries, 0, num * sizeof *entries);
   for (unsigned i = 0; i < num; i++) {
      entries[i].SystemValue = src[i].system_value;
      entries[i].Register = src[i].reg;
      entries[i].Mask = (BYTE)src[i].mask;
      entries[i].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
      entries[i].MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
   }
}

/* 用例自给三段签名的整链：翻译走 Shader_tgsi_translate_tess，其余与
 * run_hull_chain 同一套检查。声明段的输入控制点数是建入口记到着色器对象的
 * 取值，单测不经过建入口，这里不要（绘制前检查的判定单测在
 * TessShaderPolicy_test.cpp）。 */
static void
run_hull_chain_sig(const char *name, const unsigned *code,
                   const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *sig,
                   struct hs_result *r)
{
   const struct tgsi_token *tokens =
      Shader_tgsi_translate_tess(code, NULL, sig, NULL);

   run_hull_chain_tokens(name, tokens, r);
}

/* 输入、输出两段取 io，补丁常量段按字节码的声明生成。 */
static const struct tgsi_token *
translate_tess_io(const unsigned *code,
                  const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *io)
{
   static struct test_tess_signatures gen;
   D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES sig;

   test_tess_signatures_from_code(code, &gen);
   sig = gen.sig;
   sig.pInputSignature = io->pInputSignature;
   sig.NumInputSignatureEntries = io->NumInputSignatureEntries;
   sig.pOutputSignature = io->pOutputSignature;
   sig.NumOutputSignatureEntries = io->NumOutputSignatureEntries;
   return Shader_tgsi_translate_tess(code, NULL, &sig, NULL);
}

static void
run_hull_chain_io(const char *name, const unsigned *code,
                  const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *io,
                  struct hs_result *r)
{
   run_hull_chain_tokens(name, translate_tess_io(code, io), r);
}

static void
run_domain_chain_io(const char *name, const unsigned *code,
                    const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *io,
                    struct ds_result *r)
{
   run_domain_chain_tokens(name, translate_tess_io(code, io), r);
}

/* 没有控制点阶段、输入控制点不带系统值名字：真实字节码的形状。 */
static void
hs_build_passthrough_plain(struct hs_stream *s, unsigned out_cps,
                           unsigned instance_count)
{
   hs_program_init(s, 5);
   hs_standard_decls(s, 2, out_cps);
   hs_dcl_input_cp(s, D3D10_SB_OPERAND_TYPE_INPUT, 2, 0, HS_MASK_XYZW);
   hs_insn0(s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(s, false, instance_count);
   hs_insn0(s, D3D10_SB_OPCODE_RET);
   hs_finalize(s);
}

/* fxc 优化掉的纯直通外壳：没有控制点阶段，补丁常量函数又不读输入补丁，
 * 字节码里一条输入声明都不剩（探针 tess_domain_so 一组外壳的形状）。 */
static void
hs_build_passthrough_bare(struct hs_stream *s, unsigned out_cps,
                          unsigned instance_count)
{
   /* 隐式直通要求输入、输出控制点数相等（dxbc-spirv 的
    * emitHsControlPointPhasePassthrough 同样先核两数）。 */
   hs_program_init(s, 5);
   hs_standard_decls(s, out_cps, out_cps);
   hs_insn0(s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(s, false, instance_count);
   hs_insn0(s, D3D10_SB_OPCODE_RET);
   hs_finalize(s);
}

/* fxc 按探针 opt_clip_tess_cp 的 HLSL 编出的外壳与域：
 * SV_ClipDistance0 排在位置与两个普通 varying 之后（D3D 寄存器 3），控制点
 * 经外壳传给域，域插值后写出。寄存器号非 0：外壳与域的距离输入、外壳的控制点
 * 输出都按寄存器号落在 GENERIC[3]。 */
static const unsigned vprt7_hs_cp[] = {
   0x00030050, 0x00000036, 0x01000071, 0x01001893, 0x01001894, 0x01001095,
   0x01000896, 0x01001897, 0x0100086a, 0x01000073, 0x02000099, 0x00000003,
   0x0200005f, 0x00017000, 0x04000067, 0x00102012, 0x00000000, 0x00000011,
   0x04000067, 0x00102012, 0x00000001, 0x00000012, 0x04000067, 0x00102012,
   0x00000002, 0x00000013, 0x02000068, 0x00000001, 0x0400005b, 0x00102012,
   0x00000000, 0x00000003, 0x04000036, 0x00100012, 0x00000000, 0x0001700a,
   0x06000036, 0x00902012, 0x0010000a, 0x00000000, 0x00004001, 0x3f800000,
   0x0100003e, 0x01000073, 0x04000067, 0x00102012, 0x00000003, 0x00000014,
   0x05000036, 0x00102012, 0x00000003, 0x00004001, 0x3f800000, 0x0100003e,
};

static const unsigned vprt7_ds_cp[] = {
   0x00040050, 0x00000067, 0x01001893, 0x01001095, 0x0100086a, 0x0200005f,
   0x0001c072, 0x0400005f, 0x00219072, 0x00000003, 0x00000000, 0x0400005f,
   0x002190f2, 0x00000003, 0x00000003, 0x04000067, 0x001020f2, 0x00000000,
   0x00000001, 0x03000065, 0x001020f2, 0x00000001, 0x03000065, 0x001020f2,
   0x00000002, 0x04000067, 0x001020f2, 0x00000003, 0x00000002, 0x02000068,
   0x00000001, 0x07000038, 0x00100072, 0x00000000, 0x0001c556, 0x00219246,
   0x00000001, 0x00000000, 0x09000032, 0x00100072, 0x00000000, 0x00219246,
   0x00000000, 0x00000000, 0x0001c006, 0x00100246, 0x00000000, 0x09000032,
   0x00102072, 0x00000000, 0x00219246, 0x00000002, 0x00000000, 0x0001caa6,
   0x00100246, 0x00000000, 0x05000036, 0x00102082, 0x00000000, 0x00004001,
   0x3f800000, 0x08000036, 0x001020f2, 0x00000001, 0x00004002, 0x3e808081,
   0x3f008081, 0x3f40c0c1, 0x3f800000, 0x08000036, 0x001020f2, 0x00000002,
   0x00004002, 0x3f48c8c9, 0x3e20a0a1, 0x3ec8c8c9, 0x3f800000, 0x07000038,
   0x001000f2, 0x00000000, 0x0001c556, 0x00219e46, 0x00000001, 0x00000003,
   0x09000032, 0x001000f2, 0x00000000, 0x00219e46, 0x00000000, 0x00000003,
   0x0001c006, 0x00100e46, 0x00000000, 0x09000032, 0x001020f2, 0x00000003,
   0x00219e46, 0x00000002, 0x00000003, 0x0001caa6, 0x00100e46, 0x00000000,
   0x0100003e,
};

/* -------------------------------------------------------------------------
 * 补丁常量映射表：外壳补丁阶段的 o#、合并阶段与域的 vpc# 按（寄存器, 分量）
 * 查一张表，数据只取自 DDI 补丁常量签名；字节码的声明只与表核对。
 * ------------------------------------------------------------------------- */

/* TGSI 里按文件数指令的源：opcode 的第 0 个源在 file 里的条数。 */
static unsigned
count_insn_src_file(const struct tgsi_token *tokens, unsigned opcode,
                    unsigned file)
{
   struct tgsi_parse_context ctx;
   unsigned n = 0;

   if (!tokens || tgsi_parse_init(&ctx, tokens) != TGSI_PARSE_OK)
      return 0;
   while (!tgsi_parse_end_of_tokens(&ctx)) {
      const struct tgsi_full_instruction *in;

      tgsi_parse_token(&ctx);
      if (ctx.FullToken.Token.Type != TGSI_TOKEN_TYPE_INSTRUCTION)
         continue;
      in = &ctx.FullToken.FullInstruction;
      for (unsigned i = 0; i < in->Instruction.NumSrcRegs; i++) {
         if (in->Instruction.Opcode == opcode && in->Src[i].Register.File == file) {
            n++;
            break;
         }
      }
   }
   tgsi_parse_free(&ctx);
   return n;
}

/* TGSI 里是否声明了语义为 semantic、下标为 index 的输出。 */
static bool
tgsi_has_output_decl(const struct tgsi_token *tokens, unsigned semantic,
                     unsigned index)
{
   struct tgsi_parse_context ctx;
   bool found = false;

   if (!tokens || tgsi_parse_init(&ctx, tokens) != TGSI_PARSE_OK)
      return false;
   while (!tgsi_parse_end_of_tokens(&ctx)) {
      const struct tgsi_full_declaration *d;

      tgsi_parse_token(&ctx);
      if (ctx.FullToken.Token.Type != TGSI_TOKEN_TYPE_DECLARATION)
         continue;
      d = &ctx.FullToken.FullDeclaration;
      if (d->Declaration.File == TGSI_FILE_OUTPUT && d->Declaration.Semantic &&
          d->Semantic.Name == semantic && d->Semantic.Index == index)
         found = true;
   }
   tgsi_parse_free(&ctx);
   return found;
}

/* dcl_indexrange vpc<reg>.<mask>, <count> */
static void
hs_dcl_patch_index_range(struct hs_stream *s, unsigned reg, unsigned mask,
                         unsigned count)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_DCL_INDEX_RANGE, 4));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(
                 D3D11_SB_OPERAND_TYPE_INPUT_PATCH_CONSTANT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, reg);
   hs_emit(s, count);
}

/* mov o<out_reg>.xyzw, vpc[r<temp_reg>.x + base] */
static void
ds_mov_out_patch_indexed(struct hs_stream *s, unsigned out_reg, unsigned base,
                         unsigned temp_reg)
{
   hs_emit(s, test_insn_token(D3D10_SB_OPCODE_MOV, 7));
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_OUTPUT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(
                D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, out_reg);
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(
                 D3D11_SB_OPERAND_TYPE_INPUT_PATCH_CONSTANT) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
             D3D10_SB_OPERAND_4_COMPONENT_NOSWIZZLE |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE));
   hs_emit(s, base);
   hs_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(D3D10_SB_4_COMPONENT_X) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   hs_emit(s, temp_reg);
}

static void
run_patch_constant_map_tests(void)
{
   struct hs_stream s;
   struct hs_result r;
   struct ds_result dr;
   const struct tgsi_token *tokens;
   D3D11_1DDIARG_SIGNATURE_ENTRY2 pc_entries[6];
   D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES sig;
   unsigned n;

   /* 合并阶段读分叉阶段写的边因子（dcl_input_siv vpc0.x），算内部因子写进
    * o3.x。改前外壳里的因子输入一律回错（规范 10.9 节：合并阶段的 vpc 与分叉
    * 阶段的 o# 共用寄存器空间，因子也在这里）。读的是 TESSOUTER 输出。 */
   hs_program_init(&s, 5);
   hs_standard_decls(&s, 3, 3);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(&s, false, 1);
   hs_dcl_output_siv(&s, 0, HS_MASK_X,
                     D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR);
   hs_mov_output_imm(&s, 0, HS_MASK_X, 4.0f);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_JOIN_PHASE);
   hs_phase_instance_count(&s, true, 1);
   ds_dcl_input_factor(&s, 0, HS_MASK_X,
                       D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR);
   hs_dcl_output_siv(&s, 3, HS_MASK_X, D3D11_SB_NAME_FINAL_TRI_INSIDE_TESSFACTOR);
   hs_mov_output_from_patch(&s, 3, HS_MASK_X, 0);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   tokens = test_translate(hs_finalize(&s), NULL, NULL);
   CHECK(tokens != NULL, "hs_join_reads_factor: translation failed (%s)",
         dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
   n = count_insn_src_file(tokens, TGSI_OPCODE_MOV, TGSI_FILE_OUTPUT);
   CHECK(n >= 1, "hs_join_reads_factor: %u MOV from an output, want at least 1 "
         "(the join phase reads TESSOUTER)", n);
   fprintf(stdout, "hs_join_reads_factor: MOV from output=%u\n", n);
   if (tokens)
      FREE((void *)tokens);

   /* 域：vpc[r0.x + 0] 读四个补丁常量寄存器（dcl_indexrange vpc0.xyzw 4）：
    * 按范围逐个寄存器比较下标，每个寄存器 4 个分量各一条 UCMP。改前带下标
    * 的 vpc 读一律回错。 */
   ds_program_init(&s, 5);
   ds_decls(&s, 3, D3D11_SB_TESSELLATOR_DOMAIN_TRI,
            D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER,
            D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
   for (unsigned reg = 0; reg < 4; reg++)
      hs_dcl_input_patch(&s, reg, HS_MASK_XYZW);
   hs_dcl_patch_index_range(&s, 0, D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL, 4);
   hs_dcl_output_siv(&s, 0, HS_MASK_XYZW, D3D10_SB_NAME_POSITION);
   hs_dcl_temps(&s, 1);
   ds_mov_out_patch_indexed(&s, 0, 0, 0);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   tokens = test_translate(hs_finalize(&s), NULL, NULL);
   CHECK(tokens != NULL, "ds_patch_indexed_read: translation failed (%s)",
         dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
   n = count_insn_src_file(tokens, TGSI_OPCODE_UCMP, TGSI_FILE_INPUT);
   CHECK(n == 16, "ds_patch_indexed_read: %u UCMP from a patch input, want 16 "
         "(4 registers x 4 components)", n);
   fprintf(stdout, "ds_patch_indexed_read: UCMP=%u\n", n);
   if (tokens)
      FREE((void *)tokens);
   run_domain_chain("ds_patch_indexed_read", hs_finalize(&s), &dr);
   CHECK(!dr.xlate_failed && dr.nir != NULL,
         "ds_patch_indexed_read: chain failed (%s)",
         dr.fail_reason ? dr.fail_reason : "?");
   if (dr.nir)
      ralloc_free(dr.nir);

   /* 带补丁常量签名：签名列出 o0..o3 的四个三角形因子与 o4.x、o5.x 两个补丁
    * 常量；分叉阶段只声明 o4.x，范围 o4.x 2 盖到 o5。o5 在签名里，带下标的
    * 写落到 PATCH5（表的数据来自签名，不靠字节码声明）。 */
   {
      static const struct tess_sig_entry pc_src[] = {
         {D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR, 0, TGSI_WRITEMASK_X},
         {D3D11_SB_NAME_FINAL_TRI_V_EQ_0_EDGE_TESSFACTOR, 1, TGSI_WRITEMASK_X},
         {D3D11_SB_NAME_FINAL_TRI_W_EQ_0_EDGE_TESSFACTOR, 2, TGSI_WRITEMASK_X},
         {D3D11_SB_NAME_FINAL_TRI_INSIDE_TESSFACTOR, 3, TGSI_WRITEMASK_X},
         {D3D10_SB_NAME_UNDEFINED, 4, TGSI_WRITEMASK_X},
         {D3D10_SB_NAME_UNDEFINED, 5, TGSI_WRITEMASK_X},
      };

      memset(&sig, 0, sizeof sig);
      tess_sig_fill(pc_entries, ARRAY_SIZE(pc_src), pc_src);
      sig.pPatchConstantSignature = pc_entries;
      sig.NumPatchConstantSignatureEntries = ARRAY_SIZE(pc_src);
   }
   hs_program_init(&s, 5);
   hs_standard_decls(&s, 3, 3);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(&s, false, 1);
   hs_dcl_temps(&s, 1);
   hs_dcl_output_cp(&s, D3D10_SB_OPERAND_TYPE_OUTPUT, 4, HS_MASK_X);
   hs_dcl_index_range(&s, 4, 2);
   hs_mov_indexed_output_imm(&s, 4, 0, 2.0f);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   tokens = Shader_tgsi_translate_tess(hs_finalize(&s), NULL, &sig, NULL);
   CHECK(tokens != NULL, "hs_pc_signature_range: translation failed (%s)",
         dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
   CHECK(tgsi_has_output_decl(tokens, TGSI_SEMANTIC_PATCH, 4) &&
         tgsi_has_output_decl(tokens, TGSI_SEMANTIC_PATCH, 5),
         "hs_pc_signature_range: PATCH4 and PATCH5 outputs are not both declared");
   if (tokens)
      FREE((void *)tokens);
   run_hull_chain_sig("hs_pc_signature_range", hs_finalize(&s), &sig, &r);
   CHECK(!r.xlate_failed && r.nir != NULL,
         "hs_pc_signature_range: chain failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir)
      ralloc_free(r.nir);

   /* 声明的分量不在签名里：签名是接口的全部，回错写寄存器与分量。 */
   hs_program_init(&s, 5);
   hs_standard_decls(&s, 3, 3);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(&s, false, 1);
   hs_dcl_output_cp(&s, D3D10_SB_OPERAND_TYPE_OUTPUT, 4, HS_MASK_X | HS_MASK_Y);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   run_hull_chain_sig("hs_pc_not_in_signature", hs_finalize(&s), &sig, &r);
   CHECK(r.xlate_failed, "hs_pc_not_in_signature: did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "o4.y") &&
         strstr(r.fail_reason, "the patch constant signature has nothing"),
         "hs_pc_not_in_signature: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");
   fprintf(stdout, "reject hs_pc_not_in_signature: %s\n",
           r.fail_reason ? r.fail_reason : "?");
   if (r.nir)
      ralloc_free(r.nir);

   /* 范围盖到签名里没有的寄存器：表只取签名，范围不往表里添。同一份程序
    * 交按字节码生成的签名（只有 o4.x）：o5 不在接口上，带下标的写跳过它，
    * 不声明 PATCH5。程序与 hs_pc_signature_range 相同。 */
   hs_program_init(&s, 5);
   hs_standard_decls(&s, 3, 3);
   hs_insn0(&s, DX11_SM5_OPCODE_HS_FORK_PHASE);
   hs_phase_instance_count(&s, false, 1);
   hs_dcl_temps(&s, 1);
   hs_dcl_output_cp(&s, D3D10_SB_OPERAND_TYPE_OUTPUT, 4, HS_MASK_X);
   hs_dcl_index_range(&s, 4, 2);
   hs_mov_indexed_output_imm(&s, 4, 0, 2.0f);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   tokens = test_translate(hs_finalize(&s), NULL, NULL);
   CHECK(tokens != NULL, "hs_pc_range_beyond_signature: translation failed (%s)",
         dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
   CHECK(tgsi_has_output_decl(tokens, TGSI_SEMANTIC_PATCH, 4) &&
         !tgsi_has_output_decl(tokens, TGSI_SEMANTIC_PATCH, 5),
         "hs_pc_range_beyond_signature: want PATCH4 declared and PATCH5 not "
         "(o5 is not in the patch constant signature)");
   if (tokens)
      FREE((void *)tokens);

   /* 补丁常量段为空（条数 0）而域声明了 vpc0.x 的因子：表是空的，回错写出
    * 这一段的条数。输入、输出两段与生成的相同，只把补丁常量段清空。 */
   ds_program_init(&s, 5);
   ds_decls(&s, 3, D3D11_SB_TESSELLATOR_DOMAIN_TRI,
            D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER,
            D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
   ds_dcl_input_factor(&s, 0, HS_MASK_X,
                       D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR);
   hs_dcl_output_siv(&s, 0, HS_MASK_XYZW, D3D10_SB_NAME_POSITION);
   ds_mov_out_patch(&s, 0, HS_MASK_XYZW, 0);
   hs_insn0(&s, D3D10_SB_OPCODE_RET);
   {
      static struct test_tess_signatures gen;

      test_tess_signatures_from_code(hs_finalize(&s), &gen);
      CHECK(gen.sig.NumPatchConstantSignatureEntries == 1,
            "ds_pc_empty_section: generated %u patch constant entries, want 1",
            gen.sig.NumPatchConstantSignatureEntries);
      sig = gen.sig;
      sig.NumPatchConstantSignatureEntries = 0;
      run_domain_chain_tokens("ds_pc_empty_section",
                              Shader_tgsi_translate_tess(hs_finalize(&s), NULL,
                                                         &sig, NULL),
                              &dr);
      CHECK(dr.xlate_failed, "ds_pc_empty_section: did not fail");
      CHECK(dr.fail_reason && strstr(dr.fail_reason, "vpc0.x") &&
            strstr(dr.fail_reason, "has nothing there (0 entries"),
            "ds_pc_empty_section: reason \"%s\"",
            dr.fail_reason ? dr.fail_reason : "?");
      fprintf(stdout, "reject ds_pc_empty_section: %s\n",
              dr.fail_reason ? dr.fail_reason : "?");
      if (dr.nir)
         ralloc_free(dr.nir);

      /* 条数不为 0、条目指针为空：坏输入，回错写条数。 */
      sig = gen.sig;
      sig.pPatchConstantSignature = NULL;
      tokens = Shader_tgsi_translate_tess(hs_finalize(&s), NULL, &sig, NULL);
      CHECK(tokens == NULL, "ds_pc_null_entries: did not fail");
      CHECK(dx10_shader_fatal_reason() &&
            strstr(dx10_shader_fatal_reason(),
                   "patch constant signature has 1 entries but no entry "
                   "pointer"),
            "ds_pc_null_entries: reason \"%s\"",
            dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
      if (tokens)
         FREE((void *)tokens);
   }

   /* 生成的签名与 fxc 的补丁常量签名一致：hs_shared_output 是 fxc 编出的
    * 真实外壳（源码见它上方的注释），补丁常量签名是 o0.x～o2.x 的
    * SV_TessFactor、o3.x 的 SV_InsideTessFactor 与 o0.y 的 TEXCOORD0，共 5 条；
    * 输入只有 vForkInstanceID 与 vPrim 两个编号（不进签名），输入、输出两段
    * 为空。 */
   {
      static const struct tess_sig_entry want[] = {
         {D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR, 0, TGSI_WRITEMASK_X},
         {D3D11_SB_NAME_FINAL_TRI_V_EQ_0_EDGE_TESSFACTOR, 1, TGSI_WRITEMASK_X},
         {D3D11_SB_NAME_FINAL_TRI_W_EQ_0_EDGE_TESSFACTOR, 2, TGSI_WRITEMASK_X},
         {D3D11_SB_NAME_FINAL_TRI_INSIDE_TESSFACTOR, 3, TGSI_WRITEMASK_X},
         {D3D10_SB_NAME_UNDEFINED, 0, TGSI_WRITEMASK_Y},
      };
      static struct test_tess_signatures gen;

      test_tess_signatures_from_code(hs_shared_output, &gen);
      CHECK(gen.sig.NumInputSignatureEntries == 0 &&
            gen.sig.NumOutputSignatureEntries == 0 &&
            gen.sig.NumPatchConstantSignatureEntries == ARRAY_SIZE(want),
            "tess_sig_generated_fxc: %u/%u/%u entries, want 0/0/%u",
            gen.sig.NumInputSignatureEntries, gen.sig.NumOutputSignatureEntries,
            gen.sig.NumPatchConstantSignatureEntries,
            (unsigned)ARRAY_SIZE(want));
      for (unsigned i = 0; i < ARRAY_SIZE(want); i++) {
         bool found = false;

         for (unsigned e = 0; e < gen.sig.NumPatchConstantSignatureEntries; e++) {
            const D3D11_1DDIARG_SIGNATURE_ENTRY2 *g = &gen.patch[e];

            if (g->SystemValue == want[i].system_value &&
                g->Register == want[i].reg && g->Mask == want[i].mask)
               found = true;
         }
         CHECK(found, "tess_sig_generated_fxc: no patch constant entry "
               "(system value %u, o%u, mask 0x%x)",
               (unsigned)want[i].system_value, want[i].reg, want[i].mask);
      }
   }

   fprintf(stdout, "patch constant map: join reads a factor, indexed vpc read, "
                   "signature-driven range, range beyond the signature, "
                   "rejections for an undeclared component and an empty "
                   "section\n");
}

static void
run_tess_signature_tests(void)
{
   struct hs_stream s;
   struct hs_result r;
   struct ds_result dr;
   D3D11_1DDIARG_SIGNATURE_ENTRY2 in_entries[4];
   D3D11_1DDIARG_SIGNATURE_ENTRY2 out_entries[4];
   D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES sig;

   /* 不带签名翻译外壳与域：接口只取 DDI 三段签名，不按字节码的声明另推，
    * 翻译回错并写阶段与类型值。两个不带签名的入口（Shader_tgsi_translate 与
    * signatures 为 NULL 的 Shader_tgsi_translate_tess）都核。 */
   hs_build_passthrough_plain(&s, 2, 4);
   for (unsigned i = 0; i < 2; i++) {
      const struct tgsi_token *tokens =
         i ? Shader_tgsi_translate_tess(hs_finalize(&s), NULL, NULL, NULL)
           : Shader_tgsi_translate(hs_finalize(&s), NULL);
      const char *why = dx10_shader_fatal_reason();

      CHECK(tokens == NULL, "tess_no_signature hull #%u: did not fail", i);
      CHECK(why && strstr(why, "hull shader (type 3)") &&
            strstr(why, "without the DDI tessellation I/O signatures"),
            "tess_no_signature hull #%u: reason \"%s\"", i, why ? why : "?");
      if (tokens)
         FREE((void *)tokens);
   }
   ds_build_minimal(&s, D3D11_SB_TESSELLATOR_DOMAIN_TRI,
                    D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER,
                    D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
   {
      const struct tgsi_token *tokens =
         Shader_tgsi_translate(hs_finalize(&s), NULL);
      const char *why = dx10_shader_fatal_reason();

      CHECK(tokens == NULL, "tess_no_signature domain: did not fail");
      CHECK(why && strstr(why, "domain shader (type 4)") &&
            strstr(why, "without the DDI tessellation I/O signatures"),
            "tess_no_signature domain: reason \"%s\"", why ? why : "?");
      fprintf(stdout, "reject tess_no_signature: %s\n", why ? why : "?");
      if (tokens)
         FREE((void *)tokens);
   }

   /* 签名按字节码生成：普通控制点输入的条目是 UNDEFINED，保持 GENERIC。 */
   hs_build_passthrough_plain(&s, 2, 4);
   run_hull_chain("hs_sig_generated_generic", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed, "hs_sig_generated_generic: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      CHECK(find_io_var(r.nir, nir_var_shader_in, VARYING_SLOT_VAR0) != NULL,
            "hs_sig_generated_generic: no GENERIC[0] input");
      CHECK(find_io_var(r.nir, nir_var_shader_in, VARYING_SLOT_POS) == NULL,
            "hs_sig_generated_generic: an UNDEFINED entry became POSITION");
      ralloc_free(r.nir);
   }

   /* 输入、输出两段都给 SV_Position：普通控制点输入与隐式直通补的输出
    * 都落成 POSITION，整四个分量搬。 */
   hs_build_passthrough_plain(&s, 2, 4);
   {
      static const struct tess_sig_entry in_src[] = {
         {D3D10_SB_NAME_POSITION, 0, TGSI_WRITEMASK_XYZW},
      };
      static const struct tess_sig_entry out_src[] = {
         {D3D10_SB_NAME_POSITION, 0, TGSI_WRITEMASK_XYZW},
      };

      memset(&sig, 0, sizeof sig);
      tess_sig_fill(in_entries, ARRAY_SIZE(in_src), in_src);
      tess_sig_fill(out_entries, ARRAY_SIZE(out_src), out_src);
      sig.pInputSignature = in_entries;
      sig.NumInputSignatureEntries = ARRAY_SIZE(in_src);
      sig.pOutputSignature = out_entries;
      sig.NumOutputSignatureEntries = ARRAY_SIZE(out_src);
   }
   run_hull_chain_io("hs_sig_passthrough_position", hs_finalize(&s), &sig, &r);
   CHECK(!r.xlate_failed,
         "hs_sig_passthrough_position: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL,
         "hs_sig_passthrough_position: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      CHECK(find_io_var(r.nir, nir_var_shader_in, VARYING_SLOT_POS) != NULL,
            "hs_sig_passthrough_position: no POSITION input");
      CHECK(find_io_var(r.nir, nir_var_shader_out, VARYING_SLOT_POS) != NULL,
            "hs_sig_passthrough_position: no POSITION output");
      CHECK(find_io_var(r.nir, nir_var_shader_in, VARYING_SLOT_VAR0) == NULL,
            "hs_sig_passthrough_position: input stayed GENERIC");
      CHECK(r.tgsi.dim_indirect_moves == 1,
            "hs_sig_passthrough_position: %u passthrough move(s), want 1",
            r.tgsi.dim_indirect_moves);
      CHECK(r.tgsi.passthrough_writemask == TGSI_WRITEMASK_XYZW,
            "hs_sig_passthrough_position: move writemask 0x%x, want 0xf",
            r.tgsi.passthrough_writemask);
      ralloc_free(r.nir);
   }

   /* 分量按输出签名条目的掩码搬：输入 .x、输出 .xy → 搬 .xy（dxbc-spirv
    * 按输出条目搬，输入里没有的分量随上一级的输出）。 */
   hs_build_passthrough_plain(&s, 2, 4);
   {
      static const struct tess_sig_entry in_src[] = {
         {D3D10_SB_NAME_POSITION, 0, TGSI_WRITEMASK_X},
      };
      static const struct tess_sig_entry out_src[] = {
         {D3D10_SB_NAME_POSITION, 0, TGSI_WRITEMASK_X | TGSI_WRITEMASK_Y},
      };

      memset(&sig, 0, sizeof sig);
      tess_sig_fill(in_entries, ARRAY_SIZE(in_src), in_src);
      tess_sig_fill(out_entries, ARRAY_SIZE(out_src), out_src);
      sig.pInputSignature = in_entries;
      sig.NumInputSignatureEntries = ARRAY_SIZE(in_src);
      sig.pOutputSignature = out_entries;
      sig.NumOutputSignatureEntries = ARRAY_SIZE(out_src);
   }
   run_hull_chain_io("hs_sig_passthrough_mask", hs_finalize(&s), &sig, &r);
   CHECK(!r.xlate_failed, "hs_sig_passthrough_mask: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "hs_sig_passthrough_mask: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      CHECK(r.tgsi.dim_indirect_moves == 1,
            "hs_sig_passthrough_mask: %u passthrough move(s), want 1",
            r.tgsi.dim_indirect_moves);
      CHECK(r.tgsi.passthrough_writemask == (TGSI_WRITEMASK_X | TGSI_WRITEMASK_Y),
            "hs_sig_passthrough_mask: move writemask 0x%x, want 0x3 "
            "(the output signature entry's mask, as dxbc-spirv copies it)",
            r.tgsi.passthrough_writemask);
      ralloc_free(r.nir);
   }

   /* 输出签名没有这一寄存器：域读不到，直通不搬。 */
   hs_build_passthrough_plain(&s, 2, 4);
   {
      static const struct tess_sig_entry in_src[] = {
         {D3D10_SB_NAME_POSITION, 0, TGSI_WRITEMASK_XYZW},
      };
      static const struct tess_sig_entry out_src[] = {
         {D3D10_SB_NAME_POSITION, 1, TGSI_WRITEMASK_XYZW},
      };

      memset(&sig, 0, sizeof sig);
      tess_sig_fill(in_entries, ARRAY_SIZE(in_src), in_src);
      tess_sig_fill(out_entries, ARRAY_SIZE(out_src), out_src);
      sig.pInputSignature = in_entries;
      sig.NumInputSignatureEntries = ARRAY_SIZE(in_src);
      sig.pOutputSignature = out_entries;
      sig.NumOutputSignatureEntries = ARRAY_SIZE(out_src);
   }
   run_hull_chain_io("hs_sig_passthrough_no_out", hs_finalize(&s), &sig, &r);
   CHECK(!r.xlate_failed,
         "hs_sig_passthrough_no_out: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "hs_sig_passthrough_no_out: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      /* 输出签名里的 1 号寄存器输入没声明：直通按输出签名补搬（寄存器 0
       * 不在输出签名里，它自己不搬——下面的写法只核总数）。 */
      CHECK(r.tgsi.dim_indirect_moves == 1,
            "hs_sig_passthrough_no_out: %u passthrough move(s), want 1 "
            "(register 0 stays unmoved, the signature's register 1 gets the "
            "signature-driven move)",
            r.tgsi.dim_indirect_moves);
      ralloc_free(r.nir);
   }

   /* 签名条目是 UNDEFINED：普通控制点，保持 GENERIC。 */
   hs_build_passthrough_plain(&s, 2, 4);
   {
      static const struct tess_sig_entry in_src[] = {
         {D3D10_SB_NAME_UNDEFINED, 0, TGSI_WRITEMASK_XYZW},
      };
      static const struct tess_sig_entry out_src[] = {
         {D3D10_SB_NAME_UNDEFINED, 0, TGSI_WRITEMASK_XYZW},
      };

      memset(&sig, 0, sizeof sig);
      tess_sig_fill(in_entries, ARRAY_SIZE(in_src), in_src);
      tess_sig_fill(out_entries, ARRAY_SIZE(out_src), out_src);
      sig.pInputSignature = in_entries;
      sig.NumInputSignatureEntries = ARRAY_SIZE(in_src);
      sig.pOutputSignature = out_entries;
      sig.NumOutputSignatureEntries = ARRAY_SIZE(out_src);
   }
   run_hull_chain_io("hs_sig_undefined_entry", hs_finalize(&s), &sig, &r);
   CHECK(!r.xlate_failed, "hs_sig_undefined_entry: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      CHECK(find_io_var(r.nir, nir_var_shader_in, VARYING_SLOT_VAR0) != NULL,
            "hs_sig_undefined_entry: no GENERIC[0] input");
      ralloc_free(r.nir);
   }

   /* 有控制点阶段：控制点输出 o0 在代码里没有名字，按输出签名落成
    * POSITION；输入同样按输入签名落成 POSITION。 */
   hs_build_phases(&s, 4, 2, false);
   {
      static const struct tess_sig_entry in_src[] = {
         {D3D10_SB_NAME_POSITION, 0, TGSI_WRITEMASK_XYZW},
      };
      static const struct tess_sig_entry out_src[] = {
         {D3D10_SB_NAME_POSITION, 0, TGSI_WRITEMASK_XYZW},
      };

      memset(&sig, 0, sizeof sig);
      tess_sig_fill(in_entries, ARRAY_SIZE(in_src), in_src);
      tess_sig_fill(out_entries, ARRAY_SIZE(out_src), out_src);
      sig.pInputSignature = in_entries;
      sig.NumInputSignatureEntries = ARRAY_SIZE(in_src);
      sig.pOutputSignature = out_entries;
      sig.NumOutputSignatureEntries = ARRAY_SIZE(out_src);
   }
   run_hull_chain_io("hs_sig_cp_output", hs_finalize(&s), &sig, &r);
   CHECK(!r.xlate_failed, "hs_sig_cp_output: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "hs_sig_cp_output: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      CHECK(find_io_var(r.nir, nir_var_shader_out, VARYING_SLOT_POS) != NULL,
            "hs_sig_cp_output: no POSITION control point output");
      CHECK(find_io_var(r.nir, nir_var_shader_in, VARYING_SLOT_POS) != NULL,
            "hs_sig_cp_output: no POSITION control point input");
      ralloc_free(r.nir);
   }

   /* 域的控制点输入按签名配对：dcl_input v[3][0] 落成 POSITION。 */
   {
      static const struct tess_sig_entry in_src[] = {
         {D3D10_SB_NAME_POSITION, 0, TGSI_WRITEMASK_XYZW},
      };

      ds_program_init(&s, 5);
      ds_decls(&s, 3, D3D11_SB_TESSELLATOR_DOMAIN_TRI,
               D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER,
               D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW);
      ds_dcl_input_domain(&s, DS_MASK_XYZ);
      hs_dcl_input_cp(&s, D3D11_SB_OPERAND_TYPE_INPUT_CONTROL_POINT, 3, 0,
                      HS_MASK_XYZW);
      hs_dcl_output_siv(&s, 0, HS_MASK_XYZW, D3D10_SB_NAME_POSITION);
      ds_add_out_cp_domain(&s, 0, HS_MASK_XYZW, 1, 0);
      hs_insn0(&s, D3D10_SB_OPCODE_RET);

      memset(&sig, 0, sizeof sig);
      tess_sig_fill(in_entries, ARRAY_SIZE(in_src), in_src);
      sig.pInputSignature = in_entries;
      sig.NumInputSignatureEntries = ARRAY_SIZE(in_src);
   }
   run_domain_chain_io("ds_sig_cp_input", hs_finalize(&s), &sig, &dr);
   CHECK(!dr.xlate_failed, "ds_sig_cp_input: translation failed (%s)",
         dr.fail_reason ? dr.fail_reason : "?");
   CHECK(dr.nir != NULL, "ds_sig_cp_input: tgsi_to_nir failed (%s)",
         dr.fail_reason ? dr.fail_reason : "?");
   if (dr.nir) {
      CHECK(find_io_var(dr.nir, nir_var_shader_in, VARYING_SLOT_POS) != NULL,
            "ds_sig_cp_input: no POSITION control point input");
      CHECK(find_io_var(dr.nir, nir_var_shader_in, VARYING_SLOT_VAR0) == NULL,
            "ds_sig_cp_input: the control point input stayed GENERIC");
      ralloc_free(dr.nir);
   }

   /* ---- 字节码一条输入声明都不剩的纯直通外壳（探针 tess_domain_so 的形状）
    * ---- 开发板实测：这类外壳的 hull 输出步长是 24 字节（六个细分因子，一份
    * 控制点区都没有；tessellation draw #1 一行的 tcs stride 24），域读控制点
    * 落进补丁常量区，tess_primid 的逐实例字读到下一补丁的因子 4.0f
    * （0x40800000），tess_idx 的控制点和字读到 0x00000080。驱动按输出签名
    * 补直通后，输出控制点区回到 D3D 的形状：{POSITION} 是 72 字节
    * （6 个因子字 + 3 个控制点 × 1 输出 × 4 字）。 */
   hs_build_passthrough_bare(&s, 3, 1);
   {
      static const struct tess_sig_entry in_src[] = {
         {D3D10_SB_NAME_POSITION, 0, TGSI_WRITEMASK_XYZW},
      };
      static const struct tess_sig_entry out_src[] = {
         {D3D10_SB_NAME_POSITION, 0, TGSI_WRITEMASK_XYZW},
      };

      memset(&sig, 0, sizeof sig);
      tess_sig_fill(in_entries, ARRAY_SIZE(in_src), in_src);
      tess_sig_fill(out_entries, ARRAY_SIZE(out_src), out_src);
      sig.pInputSignature = in_entries;
      sig.NumInputSignatureEntries = ARRAY_SIZE(in_src);
      sig.pOutputSignature = out_entries;
      sig.NumOutputSignatureEntries = ARRAY_SIZE(out_src);
   }
   run_hull_chain_io("hs_sig_bare_position", hs_finalize(&s), &sig, &r);
   CHECK(!r.xlate_failed, "hs_sig_bare_position: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL, "hs_sig_bare_position: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      uint64_t per_vtx = poly_tcs_per_vertex_outputs(r.nir);
      unsigned stride = poly_tcs_output_stride(r.nir);

      CHECK(find_io_var(r.nir, nir_var_shader_in, VARYING_SLOT_POS) != NULL,
            "hs_sig_bare_position: no POSITION control point input declared "
            "from the output signature");
      CHECK(find_io_var(r.nir, nir_var_shader_out, VARYING_SLOT_POS) != NULL,
            "hs_sig_bare_position: no POSITION control point output");
      CHECK(r.tgsi.dim_indirect_moves == 1,
            "hs_sig_bare_position: %u passthrough move(s), want 1",
            r.tgsi.dim_indirect_moves);
      CHECK(r.tgsi.passthrough_writemask == TGSI_WRITEMASK_XYZW,
            "hs_sig_bare_position: move writemask 0x%x, want 0xf",
            r.tgsi.passthrough_writemask);
      CHECK(per_vtx == VARYING_BIT_POS,
            "hs_sig_bare_position: per-vertex output mask 0x%llx, want "
            "POSITION only", (unsigned long long)per_vtx);
      CHECK(stride == 72,
            "hs_sig_bare_position: hull output stride %u bytes, want 72 "
            "(6 factor words + 3 control points x 1 output x 4 words)",
            stride);
      ralloc_free(r.nir);
   }

   /* 两个输出条目（SV_Position + 无名控制点，tess_primid 的形状：逐实例值
    * 经控制点送域）：两个都补声明、两个都搬。开发板实测：这一类外壳的
    * 逐实例字读到 4.0f。 */
   hs_build_passthrough_bare(&s, 3, 1);
   {
      static const struct tess_sig_entry in_src[] = {
         {D3D10_SB_NAME_POSITION, 0, TGSI_WRITEMASK_XYZW},
         {D3D10_SB_NAME_UNDEFINED, 1, TGSI_WRITEMASK_X},
      };
      static const struct tess_sig_entry out_src[] = {
         {D3D10_SB_NAME_POSITION, 0, TGSI_WRITEMASK_XYZW},
         {D3D10_SB_NAME_UNDEFINED, 1, TGSI_WRITEMASK_X},
      };

      memset(&sig, 0, sizeof sig);
      tess_sig_fill(in_entries, ARRAY_SIZE(in_src), in_src);
      tess_sig_fill(out_entries, ARRAY_SIZE(out_src), out_src);
      sig.pInputSignature = in_entries;
      sig.NumInputSignatureEntries = ARRAY_SIZE(in_src);
      sig.pOutputSignature = out_entries;
      sig.NumOutputSignatureEntries = ARRAY_SIZE(out_src);
   }
   run_hull_chain_io("hs_sig_bare_two_outputs", hs_finalize(&s), &sig, &r);
   CHECK(!r.xlate_failed, "hs_sig_bare_two_outputs: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir != NULL,
         "hs_sig_bare_two_outputs: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      uint64_t per_vtx = poly_tcs_per_vertex_outputs(r.nir);
      unsigned stride = poly_tcs_output_stride(r.nir);

      CHECK(find_io_var(r.nir, nir_var_shader_in, VARYING_SLOT_VAR1) != NULL,
            "hs_sig_bare_two_outputs: no GENERIC[1] control point input for "
            "the second signature entry (GENERIC index follows the D3D "
            "register, the domain reads the same slot)");
      CHECK(r.tgsi.dim_indirect_moves == 2,
            "hs_sig_bare_two_outputs: %u passthrough move(s), want 2",
            r.tgsi.dim_indirect_moves);
      CHECK(per_vtx == (VARYING_BIT_POS | BITFIELD64_BIT(VARYING_SLOT_VAR1)),
            "hs_sig_bare_two_outputs: per-vertex output mask 0x%llx, want "
            "POSITION and VAR1", (unsigned long long)per_vtx);
      CHECK(stride == 120,
            "hs_sig_bare_two_outputs: hull output stride %u bytes, want 120 "
            "(6 factor words + 3 control points x 2 outputs x 4 words)",
            stride);
      ralloc_free(r.nir);
   }

   /* 分量取输出条目的掩码：输出 .xy、输入 .x → 搬 .xy。 */
   hs_build_passthrough_bare(&s, 3, 1);
   {
      static const struct tess_sig_entry in_src[] = {
         {D3D10_SB_NAME_POSITION, 0, TGSI_WRITEMASK_X},
      };
      static const struct tess_sig_entry out_src[] = {
         {D3D10_SB_NAME_POSITION, 0, TGSI_WRITEMASK_X | TGSI_WRITEMASK_Y},
      };

      memset(&sig, 0, sizeof sig);
      tess_sig_fill(in_entries, ARRAY_SIZE(in_src), in_src);
      tess_sig_fill(out_entries, ARRAY_SIZE(out_src), out_src);
      sig.pInputSignature = in_entries;
      sig.NumInputSignatureEntries = ARRAY_SIZE(in_src);
      sig.pOutputSignature = out_entries;
      sig.NumOutputSignatureEntries = ARRAY_SIZE(out_src);
   }
   run_hull_chain_io("hs_sig_bare_mask", hs_finalize(&s), &sig, &r);
   CHECK(!r.xlate_failed, "hs_sig_bare_mask: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      CHECK(r.tgsi.dim_indirect_moves == 1,
            "hs_sig_bare_mask: %u passthrough move(s), want 1",
            r.tgsi.dim_indirect_moves);
      CHECK(r.tgsi.passthrough_writemask == (TGSI_WRITEMASK_X | TGSI_WRITEMASK_Y),
            "hs_sig_bare_mask: move writemask 0x%x, want 0x3 (the output "
            "signature entry's mask)", r.tgsi.passthrough_writemask);
      ralloc_free(r.nir);
   }

   /* 输出签名为空（fxc 把输出控制点也裁掉的极端形状）：没有可搬的集合，
    * 维持无输出的原行为。 */
   hs_build_passthrough_bare(&s, 2, 1);
   {
      memset(&sig, 0, sizeof sig);
   }
   run_hull_chain_io("hs_sig_bare_no_entries", hs_finalize(&s), &sig, &r);
   CHECK(!r.xlate_failed, "hs_sig_bare_no_entries: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      CHECK(r.tgsi.dim_indirect_moves == 0,
            "hs_sig_bare_no_entries: %u passthrough move(s), want 0 "
            "(the output signature has no entries)",
            r.tgsi.dim_indirect_moves);
      ralloc_free(r.nir);
   }

   /* 签名按字节码生成的纯直通外壳：字节码一条输入、输出声明都没有，生成的
    * 三段都为空，拿不到输出集合——不补声明、不搬。 */
   hs_build_passthrough_bare(&s, 3, 1);
   run_hull_chain("hs_sig_bare_generated", hs_finalize(&s), &r);
   CHECK(!r.xlate_failed, "hs_sig_bare_generated: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   if (r.nir) {
      CHECK(r.tgsi.dim_indirect_moves == 0,
            "hs_sig_bare_generated: %u passthrough move(s), want 0 (no "
            "signature entries, no declared inputs)",
            r.tgsi.dim_indirect_moves);
      CHECK(find_io_var(r.nir, nir_var_shader_out, VARYING_SLOT_POS) == NULL,
            "hs_sig_bare_generated: an output appeared without an output signature entry");
      ralloc_free(r.nir);
   }

   /* 非零寄存器的裁剪距离（fxc 编出的真实字节码）：阶段
    * 之间按寄存器号对接（功能规范 4.4.3.2 节）。外壳读上游另写的 GENERIC[3]，
    * 隐式直通按寄存器把它搬到 GENERIC[3] 控制点输出，不建 CLIPDIST；域读
    * GENERIC[3]，输出一侧正常写合并编号的 CLIP_DIST0 与另写份 GENERIC[3]。 */
   {
      static const struct tess_sig_entry clip_in[] = {
         {D3D10_SB_NAME_CLIP_DISTANCE, 3, TGSI_WRITEMASK_XYZW},
      };
      static const struct tess_sig_entry clip_out[] = {
         {D3D10_SB_NAME_CLIP_DISTANCE, 3, TGSI_WRITEMASK_XYZW},
      };

      memset(&sig, 0, sizeof sig);
      tess_sig_fill(in_entries, ARRAY_SIZE(clip_in), clip_in);
      tess_sig_fill(out_entries, ARRAY_SIZE(clip_out), clip_out);
      sig.pInputSignature = in_entries;
      sig.NumInputSignatureEntries = ARRAY_SIZE(clip_in);
      sig.pOutputSignature = out_entries;
      sig.NumOutputSignatureEntries = ARRAY_SIZE(clip_out);

      run_hull_chain_io("hs_sig_clipdist_reg3", vprt7_hs_cp, &sig, &r);
      CHECK(!r.xlate_failed, "hs_sig_clipdist_reg3: translation failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.nir != NULL, "hs_sig_clipdist_reg3: tgsi_to_nir failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      if (r.nir) {
         CHECK(find_io_var(r.nir, nir_var_shader_in, VARYING_SLOT_VAR0 + 3) != NULL,
               "hs_sig_clipdist_reg3: no GENERIC[3] control point input (the "
               "register-3 clip distance is read by register number)");
         CHECK(find_io_var(r.nir, nir_var_shader_in, VARYING_SLOT_CLIP_DIST0) == NULL &&
               find_io_var(r.nir, nir_var_shader_in, VARYING_SLOT_CLIP_DIST1) == NULL,
               "hs_sig_clipdist_reg3: a CLIP_DIST control point input is declared");
         CHECK(find_io_var(r.nir, nir_var_shader_out, VARYING_SLOT_VAR0 + 3) != NULL,
               "hs_sig_clipdist_reg3: no GENERIC[3] control point output");
         CHECK(find_io_var(r.nir, nir_var_shader_out, VARYING_SLOT_CLIP_DIST0) == NULL &&
               find_io_var(r.nir, nir_var_shader_out, VARYING_SLOT_CLIP_DIST1) == NULL,
               "hs_sig_clipdist_reg3: a CLIP_DIST control point output is declared");
         ralloc_free(r.nir);
      }

      run_domain_chain_io("ds_sig_clipdist_reg3", vprt7_ds_cp, &sig, &dr);
      CHECK(!dr.xlate_failed, "ds_sig_clipdist_reg3: translation failed (%s)",
            dr.fail_reason ? dr.fail_reason : "?");
      CHECK(dr.nir != NULL, "ds_sig_clipdist_reg3: tgsi_to_nir failed (%s)",
            dr.fail_reason ? dr.fail_reason : "?");
      if (dr.nir) {
         CHECK(find_io_var(dr.nir, nir_var_shader_in, VARYING_SLOT_VAR0 + 3) != NULL,
               "ds_sig_clipdist_reg3: no GENERIC[3] control point input");
         CHECK(find_io_var(dr.nir, nir_var_shader_in, VARYING_SLOT_CLIP_DIST0) == NULL &&
               find_io_var(dr.nir, nir_var_shader_in, VARYING_SLOT_CLIP_DIST1) == NULL,
               "ds_sig_clipdist_reg3: a CLIP_DIST control point input is declared");
         CHECK(find_io_var(dr.nir, nir_var_shader_out, VARYING_SLOT_CLIP_DIST0) != NULL,
               "ds_sig_clipdist_reg3: no CLIP_DIST0 output");
         CHECK(find_io_var(dr.nir, nir_var_shader_out, VARYING_SLOT_CLIP_DIST1) == NULL,
               "ds_sig_clipdist_reg3: the clip output landed on CLIP_DIST1");
         CHECK(find_io_var(dr.nir, nir_var_shader_out, VARYING_SLOT_VAR0 + 3) != NULL,
               "ds_sig_clipdist_reg3: no GENERIC[3] mirror of the clip register");
         ralloc_free(dr.nir);
      }
   }

   fprintf(stdout, "tess signatures: hull and domain control point inputs, "
                   "outputs and the implicit passthrough pair per the DDI "
                   "signature; without signatures the translation fails\n");
}

/* -------------------------------------------------------------------------
 * 几何着色器 5.0：实例数、vGSInstanceID、dcl_stream 与三条
 * 发射、切断指令；整链过 poly 的几何着色器改写与 panfrost v10 的离线编译。
 *
 * 语料三条是 fxc 编出的真实字节码，核它们翻出来的 TGSI 与 NIR。多流的
 * 输出声明（每个流各写一份 dcl_stream 与 dcl_output）与 vGSInstanceID 的
 * 读取形状由语料覆盖；回错边界与 emitthancut_stream 手写 token 流，理由与
 * 外壳的用例相同（语料编不出非法形状）。
 *
 * 实例数记在着色器上，绘制侧按 32 核；多流的执行在 panfrost 一侧接上（按流
 * 写各自的流输出缓冲、各流分别截断、索引布局的流号位、RasterizedStream 选
 * 光栅化的流）。实例数随翻译元数据交给前端，这里直接核元数据。
 * ------------------------------------------------------------------------- */

#define GS5_TEST_MAX_DWORDS 64

/* D3D 的 4 分量掩码是位移后的位（X = 0x10，全写 = 0xf0）。 */
#define GS5_MASK_XYZW D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL

struct gs5_stream {
   unsigned code[GS5_TEST_MAX_DWORDS];
   unsigned ndw;
};

static void
gs5_program_init(struct gs5_stream *s)
{
   memset(s, 0, sizeof *s);
   s->code[0] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
      D3D10_SB_GEOMETRY_SHADER, 5, 0);
   s->ndw = 2;
}

static void
gs5_emit(struct gs5_stream *s, unsigned token)
{
   assert(s->ndw < GS5_TEST_MAX_DWORDS);
   if (s->ndw < GS5_TEST_MAX_DWORDS)
      s->code[s->ndw++] = token;
}

static const unsigned *
gs5_finalize(struct gs5_stream *s)
{
   s->code[1] = s->ndw;
   return s->code;
}

/* 操作码记号后面跟一个 DWORD：dcl_gs_instance_count、dcl_maxout。 */
static void
gs5_dcl_dword(struct gs5_stream *s, D3D10_SB_OPCODE_TYPE type, unsigned value)
{
   gs5_emit(s, test_insn_token(type, 2));
   gs5_emit(s, value);
}

/* 流号操作数：类型 STREAM、0 分量、一维立即数下标。与 fxc 的编码相同
 *（gs5_streams 的 dcl_stream m0 是 0x00110000 后跟流号）。 */
static unsigned
gs5_stream_operand_token(void)
{
   return ENCODE_D3D10_SB_OPERAND_TYPE(D3D11_SB_OPERAND_TYPE_STREAM) |
          ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_0_COMPONENT) |
          ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
          ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
             0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32);
}

/* dcl_stream m<流号> 与 emit_stream / cut_stream / emitthencut_stream m<流号>。 */
static void
gs5_stream_insn(struct gs5_stream *s, D3D10_SB_OPCODE_TYPE type, unsigned stream)
{
   gs5_emit(s, test_insn_token(type, 3));
   gs5_emit(s, gs5_stream_operand_token());
   gs5_emit(s, stream);
}

static void
gs5_dcl_stream(struct gs5_stream *s, unsigned stream)
{
   gs5_stream_insn(s, DX11_SM5_OPCODE_DCL_STREAM, stream);
}

/* dcl_output_siv o[寄存器].mask, 系统值名字。 */
static void
gs5_dcl_output_siv(struct gs5_stream *s, unsigned reg, unsigned mask,
                   D3D10_SB_NAME name)
{
   gs5_emit(s, test_insn_token(D3D10_SB_OPCODE_DCL_OUTPUT_SIV, 4));
   gs5_emit(s, test_dst_mask(D3D10_SB_OPERAND_TYPE_OUTPUT, mask));
   gs5_emit(s, reg);
   gs5_emit(s, ENCODE_D3D10_SB_NAME(name));
}

/* dcl_input vGSInstanceID：操作数类型 37、0 分量、0 维下标（fxc 的编码）。 */
static void
gs5_dcl_instance_id(struct gs5_stream *s)
{
   gs5_emit(s, test_insn_token(D3D10_SB_OPCODE_DCL_INPUT, 2));
   gs5_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(
                  D3D11_SB_OPERAND_TYPE_INPUT_GS_INSTANCE_ID) |
               ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                  D3D10_SB_OPERAND_0_COMPONENT) |
               ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                  D3D10_SB_OPERAND_INDEX_0D));
}

/* mov o[寄存器].xyzw, vGSInstanceID.x */
static void
gs5_mov_output_from_instance_id(struct gs5_stream *s, unsigned reg)
{
   gs5_emit(s, test_insn_token(D3D10_SB_OPCODE_MOV, 4));
   gs5_emit(s, test_dst_mask(D3D10_SB_OPERAND_TYPE_OUTPUT, GS5_MASK_XYZW));
   gs5_emit(s, reg);
   gs5_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(
                  D3D11_SB_OPERAND_TYPE_INPUT_GS_INSTANCE_ID) |
               ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                  D3D10_SB_OPERAND_1_COMPONENT) |
               ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                  D3D10_SB_OPERAND_INDEX_0D));
}

/* 点输入、点拓扑、一个位置输出、最多 1 个顶点：最小可翻的几何着色器。 */
static void
gs5_standard_decls(struct gs5_stream *s)
{
   gs5_emit(s, test_insn_token(D3D10_SB_OPCODE_DCL_GS_INPUT_PRIMITIVE, 1) |
               ENCODE_D3D10_SB_GS_INPUT_PRIMITIVE(D3D10_SB_PRIMITIVE_POINT));
   gs5_emit(s, test_insn_token(
                  D3D10_SB_OPCODE_DCL_GS_OUTPUT_PRIMITIVE_TOPOLOGY, 1) |
               ENCODE_D3D10_SB_GS_OUTPUT_PRIMITIVE_TOPOLOGY(
                  D3D10_SB_PRIMITIVE_TOPOLOGY_POINTLIST));
   gs5_dcl_output_siv(s, 0, GS5_MASK_XYZW, D3D10_SB_NAME_POSITION);
   gs5_dcl_dword(s, D3D10_SB_OPCODE_DCL_MAX_OUTPUT_VERTEX_COUNT, 1);
}

/* mov o[寄存器].xyzw, l(0, 0, 0, 1)：让程序真的写一个输出。手写用例不写输出
 * 时，poly 给光栅化那一侧的程序没有输出可搬，panfrost 编出空程序，报的是用例
 * 自身的问题，不是翻译的问题。 */
static void
gs5_mov_output_constant(struct gs5_stream *s, unsigned reg)
{
   gs5_emit(s, test_insn_token(D3D10_SB_OPCODE_MOV, 8));
   gs5_emit(s, test_dst_mask(D3D10_SB_OPERAND_TYPE_OUTPUT, GS5_MASK_XYZW));
   gs5_emit(s, reg);
   gs5_emit(s, ENCODE_D3D10_SB_OPERAND_TYPE(
                  D3D10_SB_OPERAND_TYPE_IMMEDIATE32) |
               ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                  D3D10_SB_OPERAND_4_COMPONENT) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                  D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
               D3D10_SB_OPERAND_4_COMPONENT_NOSWIZZLE);
   gs5_emit(s, 0);
   gs5_emit(s, 0);
   gs5_emit(s, 0);
   gs5_emit(s, 0x3f800000);
}

/* TGSI 一侧：EMIT 与 ENDPRIM 的条数，以及 GS_INVOCATIONS 属性。流号在 NIR
 * 里核（TGSI 的流号是立即数寄存器，取值要跟着立即数声明走）。 */
struct gs5_tgsi_stats {
   unsigned emits;
   unsigned cuts;
   unsigned invocations;   /* 0 = 没有 GS_INVOCATIONS 属性 */
};

static void
scan_gs5_tgsi(const struct tgsi_token *tokens, struct gs5_tgsi_stats *st)
{
   struct tgsi_parse_context ctx;

   memset(st, 0, sizeof *st);
   if (tgsi_parse_init(&ctx, tokens) != TGSI_PARSE_OK)
      return;
   while (!tgsi_parse_end_of_tokens(&ctx)) {
      tgsi_parse_token(&ctx);
      if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_PROPERTY) {
         const struct tgsi_full_property *p = &ctx.FullToken.FullProperty;

         if (p->Property.PropertyName == TGSI_PROPERTY_GS_INVOCATIONS)
            st->invocations = p->u[0].Data;
      } else if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_INSTRUCTION) {
         switch (ctx.FullToken.FullInstruction.Instruction.Opcode) {
         case TGSI_OPCODE_EMIT:
            st->emits++;
            break;
         case TGSI_OPCODE_ENDPRIM:
            st->cuts++;
            break;
         default:
            break;
         }
      }
   }
   tgsi_parse_free(&ctx);
}

#define GS5_MAX_STREAMS 4

struct gs5_result {
   bool xlate_failed;
   bool nir_failed;
   const char *fail_reason;
   struct gs5_tgsi_stats tgsi;
   nir_shader *nir;                 /* 调用者负责 ralloc_free */
   unsigned invocations;
   unsigned active_stream_mask;
   unsigned emits[GS5_MAX_STREAMS];  /* 按 nir_intrinsic_stream_id 分 */
   unsigned cuts[GS5_MAX_STREAMS];
   unsigned bad_stream;              /* 流号不在 0～3 的条数（不该出现） */
   unsigned instance_id_loads;
   struct gs_pan_result pan;
   bool pan_done;
};

static void
scan_gs5_nir(nir_shader *nir, struct gs5_result *r)
{
   r->invocations = nir->info.gs.invocations;
   r->active_stream_mask = nir->info.gs.active_stream_mask;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            switch (intr->intrinsic) {
            case nir_intrinsic_emit_vertex:
            case nir_intrinsic_end_primitive: {
               const unsigned stream = nir_intrinsic_stream_id(intr);

               if (stream >= GS5_MAX_STREAMS) {
                  r->bad_stream++;
                  break;
               }
               if (intr->intrinsic == nir_intrinsic_emit_vertex)
                  r->emits[stream]++;
               else
                  r->cuts[stream]++;
               break;
            }
            case nir_intrinsic_load_invocation_id:
               r->instance_id_loads++;
               break;
            default:
               break;
            }
         }
      }
   }
}

/* 整链：字节码 → TGSI → tgsi_to_nir → poly 的几何着色器改写（经
 * compile_gs_panfrost，与驱动同一条链：panfrost_gs_prepare_nir →
 * panfrost_gs_lower_nir → poly_nir_lower_gs → panfrost v10 编译）。
 *
 * 不走基座的 run_chain：它为 SM4 的几何着色器核"流号必须是 0"，多流的语料
 * 在那里会被记成 bad_stream。本次要的正是非 0 流。 */
static void
run_gs5_chain(const char *name, const unsigned *code, struct gs5_result *r)
{
   const struct tgsi_token *tokens;

   memset(r, 0, sizeof *r);

   tokens = test_translate(code, NULL, NULL);
   if (!tokens) {
      r->xlate_failed = true;
      r->fail_reason = dx10_shader_fatal_reason();
      fprintf(stdout, "%s: translate FAILED (clean error): %s\n", name,
              r->fail_reason ? r->fail_reason : "?");
      return;
   }

   scan_gs5_tgsi(tokens, &r->tgsi);

   r->nir = tgsi_to_nir(tokens, &g_screen, false);
   FREE((void *)tokens);
   if (!r->nir) {
      r->nir_failed = true;
      r->fail_reason = tgsi_to_nir_last_error();
      fprintf(stdout, "%s: tgsi_to_nir FAILED (clean error): %s\n", name,
              r->fail_reason ? r->fail_reason : "?");
      return;
   }
   nir_validate_shader(r->nir, "D11-SM5.T7 test: GS5 after tgsi_to_nir");
   scan_gs5_nir(r->nir, r);

   compile_gs_panfrost(r->nir, &r->pan);
   r->pan_done = true;

   {
      char progs[192];

      format_gs_programs(&r->pan, progs, sizeof progs);
      fprintf(stdout, "%s: gs5 tgsi emits=%u cuts=%u invocations=%u -> nir "
                      "invocations=%u streams=0x%x instance_id=%u "
                      "emits=%u/%u/%u/%u cuts=%u/%u/%u/%u -> poly shape=%s "
                      "multistream=%d ->%s pan_gs=%s%s%s\n",
              name, r->tgsi.emits, r->tgsi.cuts, r->tgsi.invocations,
              r->invocations, r->active_stream_mask, r->instance_id_loads,
              r->emits[0], r->emits[1], r->emits[2], r->emits[3],
              r->cuts[0], r->cuts[1], r->cuts[2], r->cuts[3],
              panfrost_gs_shape_name(r->pan.info.shape),
              r->pan.info.multistream ? 1 : 0, progs,
              r->pan.ok ? "ok" : "FAIL",
              r->pan.bad ? " unsupported intrinsic: " : "",
              r->pan.bad ? r->pan.bad : "");
   }
}

/* 语料四条：实例数与实例编号、两个流的发射、三角形流的切断、原子返回值转交。 */
static void
run_gs5_corpus_tests(void)
{
   const struct sm5_corpus_shader *e;
   struct gs5_result r;

   e = find_shader("gs5_instance");
   CHECK(e != NULL, "gs5_instance: no such corpus file");
   if (e) {
      run_gs5_chain(e->name, e->code, &r);
      CHECK(!r.xlate_failed && !r.nir_failed, "gs5_instance: chain failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.tgsi.invocations == 4,
            "gs5_instance: TGSI GS_INVOCATIONS = %u, want 4", r.tgsi.invocations);
      CHECK(r.invocations == 4, "gs5_instance: NIR invocations = %u, want 4",
            r.invocations);
      CHECK(r.instance_id_loads >= 1,
            "gs5_instance: %u invocation id loads, want at least 1",
            r.instance_id_loads);
      CHECK(r.tgsi.emits == 1 && r.emits[0] == 1,
            "gs5_instance: TGSI emits = %u, NIR stream 0 emits = %u, want 1/1",
            r.tgsi.emits, r.emits[0]);
      CHECK(r.active_stream_mask == 0x1,
            "gs5_instance: active_stream_mask = 0x%x, want 0x1",
            r.active_stream_mask);
      /* 4 个实例 × 1 个顶点：poly 把实例展开成 4 个顶点。 */
      CHECK(r.pan.info.max_indices >= 4,
            "gs5_instance: poly max_indices = %u, want at least 4 (4 instances)",
            r.pan.info.max_indices);
      CHECK(r.pan.ok, "gs5_instance: panfrost compile failed");
      if (r.nir)
         ralloc_free(r.nir);
   }

   e = find_shader("gs5_streams");
   CHECK(e != NULL, "gs5_streams: no such corpus file");
   if (e) {
      run_gs5_chain(e->name, e->code, &r);
      CHECK(!r.xlate_failed && !r.nir_failed, "gs5_streams: chain failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.tgsi.emits == 2,
            "gs5_streams: TGSI emits = %u, want 2", r.tgsi.emits);
      CHECK(r.emits[0] == 1 && r.emits[1] == 1,
            "gs5_streams: NIR emits on stream 0/1 = %u/%u, want 1/1",
            r.emits[0], r.emits[1]);
      CHECK(r.active_stream_mask == 0x3,
            "gs5_streams: active_stream_mask = 0x%x, want 0x3",
            r.active_stream_mask);
      /* poly 把非 0 的流报给驱动：多流的标志位就是除了 0 号流以外的位。 */
      CHECK(r.pan.info.multistream != 0,
            "gs5_streams: poly multistream = 0, want the stream 1 bit");
      CHECK(r.pan.ok, "gs5_streams: panfrost compile failed");
      if (r.nir)
         ralloc_free(r.nir);
   }

   e = find_shader("gs5_tristream_restart");
   CHECK(e != NULL, "gs5_tristream_restart: no such corpus file");
   if (e) {
      run_gs5_chain(e->name, e->code, &r);
      CHECK(!r.xlate_failed && !r.nir_failed,
            "gs5_tristream_restart: chain failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.emits[0] == 2 && r.cuts[0] == 1,
            "gs5_tristream_restart: NIR emits/cuts on stream 0 = %u/%u, want 2/1",
            r.emits[0], r.cuts[0]);
      CHECK(r.active_stream_mask == 0x1,
            "gs5_tristream_restart: active_stream_mask = 0x%x, want 0x1",
            r.active_stream_mask);
      /* 循环里的发射与重开：拓扑定不下来，poly 走动态索引形状。 */
      CHECK(r.pan.info.shape == POLY_GS_SHAPE_DYNAMIC_INDEXED,
            "gs5_tristream_restart: poly shape = %s, want dynamic-indexed",
            panfrost_gs_shape_name(r.pan.info.shape));
      CHECK(r.pan.ok, "gs5_tristream_restart: panfrost compile failed");
      if (r.nir)
         ralloc_free(r.nir);
   }

   e = find_shader("gs5_uav_atomic_out");
   CHECK(e != NULL, "gs5_uav_atomic_out: no such corpus file");
   if (e) {
      run_gs5_chain(e->name, e->code, &r);
      fprintf(stdout, "gs5_uav_atomic_out: atomic_words=%u main_atomics/stores=%u/%u "
                      "rast_writes=%u/%u value_outputs=%u load_global=%u\n",
              r.pan.info.atomic_result_words, r.pan.main_atomics,
              r.pan.main_atomic_stores, r.pan.rast_external_writes,
              r.pan.rast_store_global, r.pan.rast_value_outputs,
              r.pan.rast_load_global);
      CHECK(!r.xlate_failed && !r.nir_failed,
            "gs5_uav_atomic_out: chain failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.pan_done && r.pan.ok,
            "gs5_uav_atomic_out: panfrost compile failed");
      CHECK(r.pan.info.atomic_result_words == 2,
            "gs5_uav_atomic_out: atomic_result_words = %u, want 2",
            r.pan.info.atomic_result_words);
      CHECK(r.pan.main_atomics == 2 && r.pan.main_atomic_stores == 2,
            "gs5_uav_atomic_out: main atomics/result stores = %u/%u, want 2/2",
            r.pan.main_atomics, r.pan.main_atomic_stores);
      CHECK(r.pan.rast_external_writes == 0 && r.pan.rast_store_global == 0,
            "gs5_uav_atomic_out: rast external writes/store_global = %u/%u, want 0/0",
            r.pan.rast_external_writes, r.pan.rast_store_global);
      CHECK(r.pan.rast_value_outputs == 2,
            "gs5_uav_atomic_out: non-position store_output = %u, want 2",
            r.pan.rast_value_outputs);
      CHECK(r.pan.rast_load_global == 2,
            "gs5_uav_atomic_out: rast atomic-result load_global = %u, want 2",
            r.pan.rast_load_global);
      if (r.nir)
         ralloc_free(r.nir);
   }

   fprintf(stdout, "gs5 corpus: instance 4 with SV_GSInstanceID, two streams, "
                   "triangle stream restart, atomic return forwarding\n");
}

/* 回错边界与 emitthancut_stream：手写 token 流。 */
static void
run_gs5_reject_tests(void)
{
   struct gs5_stream s;
   struct gs5_result r;

   /* 实例数 0 与 33 是坏输入（D3D 的合法范围 1～32）。 */
   gs5_program_init(&s);
   gs5_standard_decls(&s);
   gs5_dcl_dword(&s, DX11_SM5_OPCODE_DCL_GS_INSTANCE_COUNT, 0);
   run_gs5_chain("gs5_instance_0", gs5_finalize(&s), &r);
   CHECK(r.xlate_failed, "gs5_instance_0: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "dcl_gs_instance_count") &&
         strstr(r.fail_reason, "must be 1..32"),
         "gs5_instance_0: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");

   gs5_program_init(&s);
   gs5_standard_decls(&s);
   gs5_dcl_dword(&s, DX11_SM5_OPCODE_DCL_GS_INSTANCE_COUNT, 33);
   run_gs5_chain("gs5_instance_33", gs5_finalize(&s), &r);
   CHECK(r.xlate_failed, "gs5_instance_33: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "count 33"),
         "gs5_instance_33: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");

   /* 实例数 1 是合法声明，翻成属性 1；同时核"声明 vGSInstanceID 并读它"的
    * 正向路径落成 load_invocation_id。 */
   gs5_program_init(&s);
   gs5_standard_decls(&s);
   gs5_dcl_dword(&s, DX11_SM5_OPCODE_DCL_GS_INSTANCE_COUNT, 1);
   gs5_dcl_instance_id(&s);
   gs5_mov_output_from_instance_id(&s, 0);
   gs5_stream_insn(&s, DX11_SM5_OPCODE_EMIT_STREAM, 0);
   run_gs5_chain("gs5_instance_1", gs5_finalize(&s), &r);
   CHECK(!r.xlate_failed && !r.nir_failed,
         "gs5_instance_1: chain failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.tgsi.invocations == 1,
         "gs5_instance_1: TGSI GS_INVOCATIONS = %u, want 1", r.tgsi.invocations);
   CHECK(r.instance_id_loads >= 1,
         "gs5_instance_1: %u invocation id loads, want at least 1",
         r.instance_id_loads);
   CHECK(r.pan.ok, "gs5_instance_1: panfrost compile failed");
   if (r.nir)
      ralloc_free(r.nir);

   /* 实例数的整个合法范围 1～32：每个值都落成 GS_INVOCATIONS 属性。 */
   for (unsigned n = 1; n <= 32; n++) {
      const struct tgsi_token *tokens;
      struct gs5_tgsi_stats st;

      gs5_program_init(&s);
      gs5_standard_decls(&s);
      gs5_dcl_dword(&s, DX11_SM5_OPCODE_DCL_GS_INSTANCE_COUNT, n);
      gs5_mov_output_constant(&s, 0);
      gs5_stream_insn(&s, DX11_SM5_OPCODE_EMIT_STREAM, 0);
      tokens = test_translate(gs5_finalize(&s), NULL, NULL);
      CHECK(tokens != NULL, "gs5_instance_%u: translation failed (%s)", n,
            dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
      if (!tokens)
         continue;
      scan_gs5_tgsi(tokens, &st);
      CHECK(st.invocations == n,
            "gs5_instance_%u: TGSI GS_INVOCATIONS = %u, want %u", n,
            st.invocations, n);
      FREE((void *)tokens);
   }

   /* 实例数 2 与 32 的整链（1 与 4 已在别处核）：实例数
    * 落到 NIR 属性，poly 把每实例的输出展开（点输出 1 个顶点 × n 个实例，
    * max_indices 随实例数放大），panfrost 编过。 */
   {
      static const unsigned chain_counts[] = {2u, 32u};

      for (unsigned i = 0;
           i < sizeof(chain_counts) / sizeof(chain_counts[0]); ++i) {
         const unsigned n = chain_counts[i];
         char name[32];

         snprintf(name, sizeof name, "gs5_instance_chain_%u", n);
         gs5_program_init(&s);
         gs5_standard_decls(&s);
         gs5_dcl_dword(&s, DX11_SM5_OPCODE_DCL_GS_INSTANCE_COUNT, n);
         gs5_mov_output_constant(&s, 0);
         gs5_stream_insn(&s, DX11_SM5_OPCODE_EMIT_STREAM, 0);
         run_gs5_chain(name, gs5_finalize(&s), &r);
         CHECK(!r.xlate_failed && !r.nir_failed,
               "%s: chain failed (%s)", name,
               r.fail_reason ? r.fail_reason : "?");
         CHECK(r.tgsi.invocations == n && r.invocations == n,
               "%s: TGSI/NIR invocations = %u/%u, want %u/%u", name,
               r.tgsi.invocations, r.invocations, n, n);
         CHECK(r.pan.info.max_indices >= n,
               "%s: poly max_indices = %u, want at least %u (%u instances "
               "x 1 vertex)",
               name, r.pan.info.max_indices, n, n);
         CHECK(r.pan.ok, "%s: panfrost compile failed", name);
         if (r.nir)
            ralloc_free(r.nir);
      }
   }

   /* 流号 4 不存在（D3D 与 GL 都只有 0～3）。 */
   gs5_program_init(&s);
   gs5_standard_decls(&s);
   gs5_stream_insn(&s, DX11_SM5_OPCODE_EMIT_STREAM, 4);
   run_gs5_chain("gs5_stream_4", gs5_finalize(&s), &r);
   CHECK(r.xlate_failed, "gs5_stream_4: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "stream 4") &&
         strstr(r.fail_reason, "does not exist"),
         "gs5_stream_4: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");

   /* 0～3 号流的 EMIT 与 ENDPRIM：NIR 的 stream_id 与 active_stream_mask
    * 按流号落位；整条链过 panfrost 编译。流 1～3 的
    * 程序带 poly 的多流标志（rast 只留 RasterizedStream 的顶点），流 0 的
    * 程序不带——见下面的布局等值用例。 */
   for (unsigned stream = 0; stream < 4; stream++) {
      char name[32];

      snprintf(name, sizeof name, "gs5_stream_%u", stream);
      gs5_program_init(&s);
      gs5_standard_decls(&s);
      gs5_dcl_stream(&s, stream);
      gs5_mov_output_constant(&s, 0);
      gs5_stream_insn(&s, DX11_SM5_OPCODE_EMIT_STREAM, stream);
      gs5_stream_insn(&s, DX11_SM5_OPCODE_CUT_STREAM, stream);
      run_gs5_chain(name, gs5_finalize(&s), &r);
      CHECK(!r.xlate_failed && !r.nir_failed, "%s: chain failed (%s)", name,
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.emits[stream] == 1 && r.cuts[stream] == 1,
            "%s: NIR emits/cuts on stream %u = %u/%u, want 1/1", name, stream,
            r.emits[stream], r.cuts[stream]);
      CHECK(r.active_stream_mask == (1u << stream),
            "%s: active_stream_mask = 0x%x, want 0x%x", name,
            r.active_stream_mask, 1u << stream);
      CHECK(r.pan.ok, "%s: panfrost compile failed%s%s", name,
            r.pan.bad ? " unsupported intrinsic: " : "",
            r.pan.bad ? r.pan.bad : "");
      CHECK(r.pan.info.multistream == (stream ? true : false),
            "%s: poly multistream = %d, want %d", name,
            r.pan.info.multistream ? 1 : 0, stream ? 1 : 0);
      if (r.nir)
         ralloc_free(r.nir);
   }

   /* 操作数不是流号：拿临时寄存器当流号，回错写操作数类型。 */
   gs5_program_init(&s);
   gs5_standard_decls(&s);
   gs5_emit(&s, test_insn_token(DX11_SM5_OPCODE_CUT_STREAM, 3));
   gs5_emit(&s, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
               ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                  D3D10_SB_OPERAND_4_COMPONENT) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                  D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
               D3D10_SB_OPERAND_4_COMPONENT_NOSWIZZLE |
               ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                  D3D10_SB_OPERAND_INDEX_1D) |
               ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                  0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   gs5_emit(&s, 0);
   run_gs5_chain("gs5_stream_bad_operand", gs5_finalize(&s), &r);
   CHECK(r.xlate_failed, "gs5_stream_bad_operand: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "want a stream number"),
         "gs5_stream_bad_operand: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* 读 vGSInstanceID 但没声明：回错写原因，不中止。 */
   gs5_program_init(&s);
   gs5_standard_decls(&s);
   gs5_mov_output_from_instance_id(&s, 0);
   gs5_stream_insn(&s, DX11_SM5_OPCODE_EMIT_STREAM, 0);
   run_gs5_chain("gs5_instance_id_without_dcl", gs5_finalize(&s), &r);
   CHECK(r.xlate_failed, "gs5_instance_id_without_dcl: did not fail");
   CHECK(r.fail_reason &&
         strstr(r.fail_reason, "without dcl_input vGSInstanceID"),
         "gs5_instance_id_without_dcl: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* vPrim 与 vGSInstanceID 带 1 维下标：坏字节码回错写原因，不断言。 */
   {
      static const unsigned types[2] = {
         D3D10_SB_OPERAND_TYPE_INPUT_PRIMITIVEID,
         D3D11_SB_OPERAND_TYPE_INPUT_GS_INSTANCE_ID,
      };

      for (unsigned t = 0; t < ARRAY_SIZE(types); t++) {
         char name[48];

         snprintf(name, sizeof name, "gs5_indexed_input_%u", types[t]);
         gs5_program_init(&s);
         gs5_standard_decls(&s);
         gs5_emit(&s, test_insn_token(D3D10_SB_OPCODE_DCL_INPUT, 3));
         gs5_emit(&s, ENCODE_D3D10_SB_OPERAND_TYPE(types[t]) |
                     ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                        D3D10_SB_OPERAND_0_COMPONENT) |
                     ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                        D3D10_SB_OPERAND_INDEX_1D) |
                     ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                        0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
         gs5_emit(&s, 0);
         gs5_stream_insn(&s, DX11_SM5_OPCODE_EMIT_STREAM, 0);
         run_gs5_chain(name, gs5_finalize(&s), &r);
         CHECK(r.xlate_failed, "%s: did not fail", name);
         CHECK(r.fail_reason && strstr(r.fail_reason, "takes no index"),
               "%s: reason \"%s\"", name,
               r.fail_reason ? r.fail_reason : "?");
      }
   }

   /* emitthancut_stream：一条指令发一个顶点再切断，流号 2。 */
   gs5_program_init(&s);
   gs5_standard_decls(&s);
   gs5_dcl_stream(&s, 2);
   gs5_mov_output_constant(&s, 0);
   gs5_stream_insn(&s, DX11_SM5_OPCODE_EMITTHENCUT_STREAM, 2);
   run_gs5_chain("gs5_emitthancut_stream_2", gs5_finalize(&s), &r);
   CHECK(!r.xlate_failed && !r.nir_failed,
         "gs5_emitthancut_stream_2: chain failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.tgsi.emits == 1 && r.tgsi.cuts == 1,
         "gs5_emitthancut_stream_2: TGSI emits/cuts = %u/%u, want 1/1",
         r.tgsi.emits, r.tgsi.cuts);
   CHECK(r.emits[2] == 1 && r.cuts[2] == 1,
         "gs5_emitthancut_stream_2: NIR emits/cuts on stream 2 = %u/%u, want 1/1",
         r.emits[2], r.cuts[2]);
   CHECK(r.active_stream_mask == 0x4,
         "gs5_emitthancut_stream_2: active_stream_mask = 0x%x, want 0x4",
         r.active_stream_mask);
   CHECK(r.pan.ok, "gs5_emitthancut_stream_2: panfrost compile failed");
   if (r.nir)
      ralloc_free(r.nir);

   fprintf(stdout, "gs5 rejects: instance count 0/33, instance chains 2/32, "
                   "stream 4, non-stream operand, vGSInstanceID without its "
                   "declaration\n");
}

/* 建着色器入口（Shader_tgsi_translate_info）交出的 TGSI 里的实例数：
 * GS_INVOCATIONS 属性，没有声明时为 0。语料是 fxc 编出的真实字节码，手写流
 * 补"实例数 1 加非 0 流"与长度字段读不通两种形状。 */
static unsigned
gs5_info_instance_count(const char *name, const unsigned *code, bool *ok)
{
   struct Shader_tgsi_info info;
   struct gs5_tgsi_stats st;
   const struct tgsi_token *tokens;

   memset(&st, 0, sizeof st);
   tokens = test_translate(code, NULL, &info);
   *ok = tokens != NULL;
   if (!tokens) {
      fprintf(stdout, "%s: translate failed (%s)\n", name,
              dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
   } else {
      scan_gs5_tgsi(tokens, &st);
      ureg_free_tokens(tokens);
   }
   return st.invocations;
}

static void
run_gs5_frontend_tests(void)
{
   const struct sm5_corpus_shader *e;
   struct gs5_stream s;
   unsigned instance_count;
   bool ok;

   e = find_shader("gs5_instance");
   if (e) {
      instance_count = gs5_info_instance_count("gs5_fe gs5_instance", e->code,
                                               &ok);
      CHECK(ok && instance_count == 4,
            "gs5_fe gs5_instance: translated %d, instance count %u, want 4 "
            "(GS_INVOCATIONS)", ok, instance_count);
   }

   e = find_shader("gs5_streams");
   if (e) {
      instance_count = gs5_info_instance_count("gs5_fe gs5_streams", e->code,
                                               &ok);
      CHECK(ok && instance_count == 0,
            "gs5_fe gs5_streams: translated %d, instance count %u, want 0 "
            "(no declaration)", ok, instance_count);
   }

   e = find_shader("gs5_tristream_restart");
   if (e) {
      instance_count = gs5_info_instance_count("gs5_fe gs5_tristream_restart",
                                               e->code, &ok);
      CHECK(ok && instance_count == 0,
            "gs5_fe gs5_tristream_restart: translated %d, instance %u, want 0",
            ok, instance_count);
   }

   /* 实例数 1 的声明与非 0 号流的显式发射都放行。 */
   gs5_program_init(&s);
   gs5_standard_decls(&s);
   gs5_dcl_dword(&s, DX11_SM5_OPCODE_DCL_GS_INSTANCE_COUNT, 1);
   gs5_dcl_stream(&s, 2);
   gs5_stream_insn(&s, DX11_SM5_OPCODE_EMIT_STREAM, 2);
   gs5_stream_insn(&s, DX11_SM5_OPCODE_CUT_STREAM, 2);
   instance_count = gs5_info_instance_count("gs5_fe instance 1 stream 2",
                                            gs5_finalize(&s), &ok);
   CHECK(ok && instance_count == 1,
         "gs5_fe instance 1 stream 2: translated %d, instance %u, want 1",
         ok, instance_count);

   /* 长度字段读不通：翻译回错，没有 TGSI，实例数记 0。 */
   gs5_program_init(&s);
   gs5_standard_decls(&s);
   gs5_dcl_dword(&s, DX11_SM5_OPCODE_DCL_GS_INSTANCE_COUNT, 3);
   gs5_finalize(&s);
   s.code[1] = s.ndw + 4;   /* 总长比实际指令多 */
   instance_count = gs5_info_instance_count("gs5_fe truncated", s.code, &ok);
   CHECK(!ok && instance_count == 0,
         "gs5_fe truncated: translated %d, instance %u, want a failure and 0",
         ok, instance_count);

   fprintf(stdout, "gs5 frontend: the entry point translation carries the "
                   "instance count as GS_INVOCATIONS (streams pass through; "
                   "the translator checks their range)\n");
}

/* 只有流 0 的几何着色器：显式流 0 与隐式流 0 翻出的程序应当逐字段相同，
 * poly 的索引布局不因流号改变。两条独立证据：
 *   1. 显式流 0（dcl_stream m0 + emit_stream m0 / cut_stream m0）与隐式流 0
 *     （emit / endprim）翻出的程序逐字段相同；
 *   2. 语料（实例 4、三角形条带重开）的形状与断言一致——在上面的语料用例
 *      里核。
 * 布局的取值：点输出 1 顶点/图元，索引值 = 调用号 × pot(顶点数) + 条带内序号；
 * 只有流 0 时 stream_multiplier = pot(1) = 1，流号位不占位。 */
static void
run_gs5_layout_tests(void)
{
   struct gs5_stream s;
   struct gs5_result impl, expl;

   /* 隐式流 0：EMIT / CUT（无 _STREAM 后缀，改动前的旧形状）。 */
   gs5_program_init(&s);
   gs5_standard_decls(&s);
   gs5_mov_output_constant(&s, 0);
   gs5_emit(&s, test_insn_token(D3D10_SB_OPCODE_EMIT, 1));
   gs5_emit(&s, test_insn_token(D3D10_SB_OPCODE_CUT, 1));
   run_gs5_chain("gs5_layout_implicit_stream0", gs5_finalize(&s), &impl);

   /* 显式流 0：dcl_stream m0、emit_stream m0、cut_stream m0。 */
   gs5_program_init(&s);
   gs5_standard_decls(&s);
   gs5_dcl_stream(&s, 0);
   gs5_mov_output_constant(&s, 0);
   gs5_stream_insn(&s, DX11_SM5_OPCODE_EMIT_STREAM, 0);
   gs5_stream_insn(&s, DX11_SM5_OPCODE_CUT_STREAM, 0);
   run_gs5_chain("gs5_layout_explicit_stream0", gs5_finalize(&s), &expl);

   CHECK(!impl.xlate_failed && !impl.nir_failed && !expl.xlate_failed &&
            !expl.nir_failed,
         "gs5_layout: chain failed (implicit %s, explicit %s)",
         impl.fail_reason ? impl.fail_reason : "?",
         expl.fail_reason ? expl.fail_reason : "?");
   CHECK(impl.active_stream_mask == 0x1 && expl.active_stream_mask == 0x1,
         "gs5_layout: active_stream_mask implicit 0x%x explicit 0x%x, want 0x1",
         impl.active_stream_mask, expl.active_stream_mask);
   CHECK(impl.pan.info.shape == expl.pan.info.shape &&
            impl.pan.info.mode == expl.pan.info.mode &&
            impl.pan.info.max_indices == expl.pan.info.max_indices &&
            impl.pan.info.count_words == expl.pan.info.count_words &&
            impl.pan.info.prefix_sum == expl.pan.info.prefix_sum &&
            impl.pan.info.multistream == expl.pan.info.multistream &&
            impl.pan.info.multistream == false,
         "gs5_layout: implicit stream 0 (shape %s mode %s max_indices %u "
         "count_words %u prefix_sum %d multistream %d) != explicit (shape %s "
         "mode %s max_indices %u count_words %u prefix_sum %d multistream %d)",
         panfrost_gs_shape_name(impl.pan.info.shape),
         u_prim_name(impl.pan.info.mode), impl.pan.info.max_indices,
         impl.pan.info.count_words, impl.pan.info.prefix_sum,
         impl.pan.info.multistream ? 1 : 0,
         panfrost_gs_shape_name(expl.pan.info.shape),
         u_prim_name(expl.pan.info.mode), expl.pan.info.max_indices,
         expl.pan.info.count_words, expl.pan.info.prefix_sum,
         expl.pan.info.multistream ? 1 : 0);
   CHECK(impl.pan.ok && expl.pan.ok, "gs5_layout: panfrost compile failed");

   /* 两条流的程序：stream_multiplier = pot(2) = 2，流号占索引的低位——rast
    * 按它拆流号与调用号。多流标志置位，程序照样过 panfrost 编译。 */
   struct gs5_result two;

   gs5_program_init(&s);
   gs5_standard_decls(&s);
   gs5_dcl_stream(&s, 0);
   gs5_dcl_stream(&s, 1);
   gs5_mov_output_constant(&s, 0);
   gs5_stream_insn(&s, DX11_SM5_OPCODE_EMIT_STREAM, 0);
   gs5_stream_insn(&s, DX11_SM5_OPCODE_EMIT_STREAM, 1);
   run_gs5_chain("gs5_layout_two_streams", gs5_finalize(&s), &two);
   CHECK(!two.xlate_failed && !two.nir_failed, "gs5_layout_two_streams: "
         "chain failed (%s)", two.fail_reason ? two.fail_reason : "?");
   CHECK(two.active_stream_mask == 0x3,
         "gs5_layout_two_streams: active_stream_mask = 0x%x, want 0x3",
         two.active_stream_mask);
   CHECK(two.pan.info.multistream != 0,
         "gs5_layout_two_streams: poly multistream = 0, want set");
   CHECK(two.pan.ok, "gs5_layout_two_streams: panfrost compile failed%s%s",
         two.pan.bad ? " unsupported intrinsic: " : "",
         two.pan.bad ? two.pan.bad : "");

   fprintf(stdout, "gs5 layout: stream-0-only unchanged (implicit == "
                   "explicit, max_indices %u), two streams keep the stream "
                   "bits in the low index bits\n",
           impl.pan.info.max_indices);
}

/* 带流号的流输出声明 → xfb_info（pan_gs.h 的 panfrost_xfb_from_decl，顶点、几何与域的
 * 声明同一份转换）。多流的声明按流把缓冲归位，不同流写同一个输出放行、同一流内
 * 重复分量仍拒。 */
static void
run_gs_multistream_xfb_tests(void)
{
   struct pipe_stream_output_info so;
   nir_shader *nir;
   const struct tgsi_token *tokens;

   /* 语料：两条流的发射（gs5_streams），输出是 o0（POSITION，逐流写同一份）。 */
   const struct sm5_corpus_shader *e = find_shader("gs5_streams");
   CHECK(e != NULL, "gs_xfb_streams: no such corpus file");
   if (!e)
      return;

   /* 1. 全是流 0 的声明：走 VS 的转换，buffer_to_stream 全 0、streams_written
    *    只有流 0——与改动前逐值相同。 */
   memset(&so, 0, sizeof so);
   so.num_outputs = 1;
   so.output[0].register_index = 0;   /* o0，vec4 */
   so.output[0].num_components = 4;
   so.stride[0] = 4;
   tokens = test_translate(e->code, NULL, NULL);
   CHECK(tokens != NULL, "gs_xfb_streams: translate failed");
   nir = tokens ? tgsi_to_nir(tokens, &g_screen, false) : NULL;
   CHECK(nir != NULL, "gs_xfb_streams: tgsi_to_nir failed");
   if (nir) {
      CHECK(panfrost_xfb_from_decl(nir, &so) && nir->xfb_info,
            "gs_xfb_streams: the stream-0 declaration did not convert");
      if (nir->xfb_info) {
         const struct nir_xfb_info *x = nir->xfb_info;

         CHECK(x->buffer_to_stream[0] == 0 && x->streams_written == 0x1,
               "gs_xfb_streams: buffer_to_stream[0] = %u streams_written "
               "0x%x, want 0 / 0x1 (stream 0 only, unchanged)",
               x->buffer_to_stream[0], x->streams_written);
      }
      ralloc_free(nir);
   }
   if (tokens)
      FREE((void *)tokens);

   /* 2. 多流的声明：流 0 → 缓冲 0，流 1 → 缓冲 1；同一个输出（o0 的 xyzw）
    *    两条流各写一份。 */
   memset(&so, 0, sizeof so);
   so.num_outputs = 2;
   so.output[0].register_index = 0;
   so.output[0].num_components = 4;
   so.output[0].output_buffer = 0;
   so.output[0].stream = 0;
   so.output[1].register_index = 0;
   so.output[1].num_components = 4;
   so.output[1].output_buffer = 1;
   so.output[1].stream = 1;
   so.output[1].dst_offset = 0;
   so.stride[0] = 4;
   so.stride[1] = 4;
   tokens = test_translate(e->code, NULL, NULL);
   CHECK(tokens != NULL, "gs_xfb_multistream: translate failed");
   nir = tokens ? tgsi_to_nir(tokens, &g_screen, false) : NULL;
   CHECK(nir != NULL, "gs_xfb_multistream: tgsi_to_nir failed");
   if (nir) {
      CHECK(panfrost_xfb_from_decl(nir, &so) && nir->xfb_info,
            "gs_xfb_multistream: the multi-stream declaration did not "
            "convert");
      if (nir->xfb_info) {
         const struct nir_xfb_info *x = nir->xfb_info;

         CHECK(x->output_count == 2 &&
                  x->buffers_written == (BITFIELD_BIT(0) | BITFIELD_BIT(1)) &&
                  x->streams_written == (BITFIELD_BIT(0) | BITFIELD_BIT(1)),
               "gs_xfb_multistream: outputs %u buffers 0x%x streams 0x%x, "
               "want 2 / 0x3 / 0x3",
               x->output_count, x->buffers_written, x->streams_written);
         CHECK(x->buffer_to_stream[0] == 0 && x->buffer_to_stream[1] == 1,
               "gs_xfb_multistream: buffer_to_stream = %u/%u, want 0/1",
               x->buffer_to_stream[0], x->buffer_to_stream[1]);
         CHECK(x->buffers[0].stride == 16 && x->buffers[1].stride == 16,
               "gs_xfb_multistream: strides %u/%u B, want 16/16",
               x->buffers[0].stride, x->buffers[1].stride);
      }

      /* 3. 同一条流内重复分量：拒（与 VS 的转换同一规则）。 */
      struct pipe_stream_output_info dup = so;
      dup.output[1].stream = 0;
      nir_shader *nir2 = tgsi_to_nir(tokens, &g_screen, false);
      CHECK(nir2 != NULL, "gs_xfb_dup: tgsi_to_nir failed");
      if (nir2) {
         CHECK(!panfrost_xfb_from_decl(nir2, &dup) && !nir2->xfb_info,
               "gs_xfb_dup: the same component streamed twice in one stream "
               "must be rejected");
         ralloc_free(nir2);
      }

      /* 4. 同一个缓冲收两条流：拒（D3D 的运行时规则，GsStreamPolicy.h 先拒，
       *    这里核转换的防御）。 */
      struct pipe_stream_output_info shared = so;
      shared.output[1].output_buffer = 0;
      nir_shader *nir3 = tgsi_to_nir(tokens, &g_screen, false);
      CHECK(nir3 != NULL, "gs_xfb_shared: tgsi_to_nir failed");
      if (nir3) {
         CHECK(!panfrost_xfb_from_decl(nir3, &shared) && !nir3->xfb_info,
               "gs_xfb_shared: a buffer fed by two streams must be rejected");
         ralloc_free(nir3);
      }

      ralloc_free(nir);
   }
   if (tokens)
      FREE((void *)tokens);

   fprintf(stdout, "gs_xfb: stream-0 declarations unchanged, multi-stream "
                   "declarations map buffers to their streams (per-stream "
                   "component reuse allowed)\n");
}

static void
run_gs5_tests(void)
{
   run_gs5_corpus_tests();
   run_gs5_reject_tests();
   run_gs5_frontend_tests();
   run_gs5_layout_tests();
   run_gs_multistream_xfb_tests();
}

/* -------------------------------------------------------------------------
 * 19. 子程序：BGNSUB、ENDSUB、CAL 与子程序里的 RET。
 *
 * 本机的 fxc 不支持 [call]（warning X3554），语料里的 call_* 只有内联等价
 * 流，所以 call、callc、label 用手写的 D3D token 流核，运行的还是运行时真会
 * 送进驱动的那套编码。未定义标号到不了这里：前端把 CAL 的标号对到 BGNSUB
 * 时，循环末尾有 ASSERT(j < sx.num_labels)，所以那一条直接建 TGSI 令牌。
 * 递归可以用字节码表达（标号都存在），走前端。
 * ------------------------------------------------------------------------- */

struct sub_prog {
   unsigned code[64];
   unsigned n;
};

static void
sub_put(struct sub_prog *p, unsigned dw)
{
   CHECK(p->n < ARRAY_SIZE(p->code), "sub program is too long");
   if (p->n < ARRAY_SIZE(p->code))
      p->code[p->n++] = dw;
}

static void
sub_begin(struct sub_prog *p, D3D10_SB_TOKENIZED_PROGRAM_TYPE type)
{
   memset(p, 0, sizeof(*p));
   sub_put(p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(type, 4, 0));
   sub_put(p, 0);   /* 总长，sub_finish 回填 */
}

static void
sub_finish(struct sub_prog *p)
{
   p->code[1] = p->n;
}

static void
sub_dcl_temps(struct sub_prog *p, unsigned count)
{
   sub_put(p, test_insn_token(D3D10_SB_OPCODE_DCL_TEMPS, 2));
   sub_put(p, count);
}

/* dcl_output_siv o<reg>.xyzw, SV_Position */
static void
sub_dcl_output_siv(struct sub_prog *p, unsigned reg)
{
   sub_put(p, test_insn_token(D3D10_SB_OPCODE_DCL_OUTPUT_SIV, 4));
   sub_put(p, test_dst_mask(D3D10_SB_OPERAND_TYPE_OUTPUT,
                            D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL));
   sub_put(p, reg);
   sub_put(p, D3D10_SB_NAME_POSITION);
}

/* dcl_output o<reg>.xyzw：像素着色器的颜色输出。 */
static void
sub_dcl_output(struct sub_prog *p, unsigned reg)
{
   sub_put(p, test_insn_token(D3D10_SB_OPCODE_DCL_OUTPUT, 3));
   sub_put(p, test_dst_mask(D3D10_SB_OPERAND_TYPE_OUTPUT,
                            D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL));
   sub_put(p, reg);
}

static unsigned
sub_label_operand(void)
{
   return test_dst_plain(D3D10_SB_OPERAND_TYPE_LABEL,
                         D3D10_SB_OPERAND_0_COMPONENT);
}

/* label l<n>：0 分量、一维立即数下标，下标里是标号。 */
static void
sub_label(struct sub_prog *p, unsigned label)
{
   sub_put(p, test_insn_token(D3D10_SB_OPCODE_LABEL, 3));
   sub_put(p, sub_label_operand());
   sub_put(p, label);
}

static void
sub_call(struct sub_prog *p, unsigned label)
{
   sub_put(p, test_insn_token(D3D10_SB_OPCODE_CALL, 3));
   sub_put(p, sub_label_operand());
   sub_put(p, label);
}

/* callc l<n>, r1.x：两种测试条件（等于 0 / 不等于 0）。 */
static void
sub_callc(struct sub_prog *p, unsigned label, bool test_zero)
{
   sub_put(p, test_insn_token(D3D10_SB_OPCODE_CALLC, 5) |
              ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(
                 test_zero ? D3D10_SB_INSTRUCTION_TEST_ZERO :
                             D3D10_SB_INSTRUCTION_TEST_NONZERO));
   sub_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
              ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                 D3D10_SB_OPERAND_1_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                 D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(
                 D3D10_SB_4_COMPONENT_X) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                 D3D10_SB_OPERAND_INDEX_1D) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                 0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   sub_put(p, 1);   /* r1.x */
   sub_put(p, sub_label_operand());
   sub_put(p, label);
}

/* mov <type><reg>.xyzw, l(v0, v1, v2, v3) */
static void
sub_mov_imm(struct sub_prog *p, D3D10_SB_OPERAND_TYPE type, unsigned reg,
            float v0, float v1, float v2, float v3)
{
   const float v[4] = {v0, v1, v2, v3};

   sub_put(p, test_insn_token(D3D10_SB_OPCODE_MOV, 8));
   sub_put(p, test_dst_mask(type, D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL));
   sub_put(p, reg);
   sub_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(
                 D3D10_SB_OPERAND_TYPE_IMMEDIATE32) |
              ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                 D3D10_SB_OPERAND_4_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                 D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                 D3D10_SB_OPERAND_INDEX_0D));
   for (unsigned i = 0; i < 4; i++)
      sub_put(p, float_bits(v[i]));
}

/* mov <dst>, r<src> */
static void
sub_mov_reg(struct sub_prog *p, D3D10_SB_OPERAND_TYPE dst_type, unsigned dst,
            unsigned src)
{
   sub_put(p, test_insn_token(D3D10_SB_OPCODE_MOV, 5));
   sub_put(p, test_dst_mask(dst_type, D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL));
   sub_put(p, dst);
   sub_put(p, test_src_plain(D3D10_SB_OPERAND_TYPE_TEMP));
   sub_put(p, src);
}

static void
sub_ret(struct sub_prog *p)
{
   sub_put(p, test_insn_token(D3D10_SB_OPCODE_RET, 1));
}

/* 数 TGSI 里的某条指令。 */
static unsigned
sub_count_tgsi(const struct tgsi_token *tokens, unsigned opcode)
{
   struct tgsi_parse_context parser;
   unsigned count = 0;
   ASSERTED int ret = tgsi_parse_init(&parser, tokens);

   assert(ret == TGSI_PARSE_OK);
   while (!tgsi_parse_end_of_tokens(&parser)) {
      tgsi_parse_token(&parser);
      if (parser.FullToken.Token.Type == TGSI_TOKEN_TYPE_INSTRUCTION &&
          parser.FullToken.FullInstruction.Instruction.Opcode == opcode)
         count++;
   }
   tgsi_parse_free(&parser);
   return count;
}

struct sub_result {
   bool xlate_failed, nir_failed;
   const char *fail_reason;
   unsigned tgsi_cals, tgsi_bgnsubs, tgsi_endsubs, tgsi_rets;
   nir_shader *nir;
   unsigned nir_calls, nir_functions;
   int out_location;
   unsigned out[4];
   bool out_const;
   bool pan_ok;
};

static void
run_sub_chain(const char *name, const unsigned *code, struct sub_result *r)
{
   const struct tgsi_token *tokens;
   struct pan_result pan;
   unsigned type = DECODE_D3D10_SB_TOKENIZED_PROGRAM_TYPE(code[0]);

   memset(r, 0, sizeof(*r));
   r->out_location = type == D3D10_SB_PIXEL_SHADER ? (int)FRAG_RESULT_DATA0 :
                                                     (int)VARYING_SLOT_POS;

   tokens = test_translate(code, NULL, NULL);
   if (!tokens) {
      r->xlate_failed = true;
      r->fail_reason = dx10_shader_fatal_reason();
      fprintf(stdout, "%s: translate FAILED (clean error): %s\n", name,
              r->fail_reason ? r->fail_reason : "?");
      return;
   }

   r->tgsi_cals = sub_count_tgsi(tokens, TGSI_OPCODE_CAL);
   r->tgsi_bgnsubs = sub_count_tgsi(tokens, TGSI_OPCODE_BGNSUB);
   r->tgsi_endsubs = sub_count_tgsi(tokens, TGSI_OPCODE_ENDSUB);
   r->tgsi_rets = sub_count_tgsi(tokens, TGSI_OPCODE_RET);

   r->nir = tgsi_to_nir(tokens, &g_screen, false);
   FREE((void *)tokens);
   if (!r->nir) {
      r->nir_failed = true;
      r->fail_reason = tgsi_to_nir_last_error();
      fprintf(stdout, "%s: tgsi_to_nir FAILED (clean error): %s\n", name,
              r->fail_reason ? r->fail_reason : "?");
      return;
   }

   /* 内联后的 NIR 必须过校验：校验失败会直接中止进程，所以这行本身是
    * 一条判据。 */
   nir_validate_shader(r->nir, "D11-SM5.T8 test: subroutines after tgsi_to_nir");

   nir_foreach_function(func, r->nir)
      r->nir_functions++;
   nir_foreach_function_impl(impl, r->nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_call)
               r->nir_calls++;
         }
      }
   }

   /* 输出的折叠值要在 panfrost 的 I/O 改写之前取（compile_panfrost 会改
    * nir）。 */
   r->out_const = nir_output_value(r->nir, r->out_location, r->out);

   r->pan_ok = compile_panfrost(r->nir, &pan, NULL, NULL);
   fprintf(stdout, "%s: tgsi cal/bgnsub/endsub/ret=%u/%u/%u/%u -> nir "
                   "functions=%u calls=%u pan=%s\n",
           name, r->tgsi_cals, r->tgsi_bgnsubs, r->tgsi_endsubs,
           r->tgsi_rets, r->nir_functions, r->nir_calls,
           r->pan_ok ? "ok" : "FAILED");
}

/* 输出（VS 的 SV_Position、PS 的 o0）折叠后的值，逐分量核。 */
static void
check_sub_output(const char *name, struct sub_result *r, const float want[4])
{
   if (!r->nir)
      return;

   CHECK(r->out_const, "%s: the output is not a folded constant", name);
   if (!r->out_const)
      return;
   for (unsigned i = 0; i < 4; i++) {
      CHECK(r->out[i] == float_bits(want[i]),
            "%s: o0.%c bits = 0x%08x, want 0x%08x", name, "xyzw"[i],
            r->out[i], float_bits(want[i]));
   }
}

static void
run_subroutine_tests(void)
{
   struct sub_prog p;
   struct sub_result r;

   /* 1. call：主程序体调用一个子程序，子程序把 r0 写成 (1,2,3,4)；
    *     主程序体再把它搬到 o0。 */
   {
      static const float want[4] = {1, 2, 3, 4};

      sub_begin(&p, D3D10_SB_VERTEX_SHADER);
      sub_dcl_temps(&p, 2);
      sub_dcl_output_siv(&p, 0);
      sub_call(&p, 0);
      sub_mov_reg(&p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0, 0);
      sub_ret(&p);
      sub_label(&p, 0);
      sub_mov_imm(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0, 1, 2, 3, 4);
      sub_ret(&p);
      sub_finish(&p);

      run_sub_chain("sub_call", p.code, &r);
      CHECK(!r.xlate_failed, "sub_call: translation failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.nir != NULL, "sub_call: tgsi_to_nir failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.tgsi_cals == 1 && r.tgsi_bgnsubs == 1 &&
            r.tgsi_endsubs == 1 && r.tgsi_rets == 2,
            "sub_call: TGSI cal/bgnsub/endsub/ret = %u/%u/%u/%u, want 1/1/1/2",
            r.tgsi_cals, r.tgsi_bgnsubs, r.tgsi_endsubs, r.tgsi_rets);
      /* 调用处内联后既没有 call，也没有子程序函数。 */
      CHECK(r.nir_calls == 0, "sub_call: %u NIR call(s) left, want 0",
            r.nir_calls);
      CHECK(r.nir_functions == 1,
            "sub_call: %u NIR function(s) left, want 1", r.nir_functions);
      check_sub_output("sub_call", &r, want);
      CHECK(r.pan_ok, "sub_call: panfrost compile failed");
      ralloc_free(r.nir);
   }

   /* 2. 嵌套调用：主程序体调 l0，l0 先写 r1 再调 l1，l1 改写 r1，回到 l0
    *    后把 r1 搬到 r0。结果必须是 l1 写的值，证明嵌套调用的次序。 */
   {
      static const float want[4] = {9, 10, 11, 12};

      sub_begin(&p, D3D10_SB_VERTEX_SHADER);
      sub_dcl_temps(&p, 2);
      sub_dcl_output_siv(&p, 0);
      sub_call(&p, 0);
      sub_mov_reg(&p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0, 0);
      sub_ret(&p);
      sub_label(&p, 0);
      sub_mov_imm(&p, D3D10_SB_OPERAND_TYPE_TEMP, 1, 5, 6, 7, 8);
      sub_call(&p, 1);
      sub_mov_reg(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0, 1);
      sub_ret(&p);
      sub_label(&p, 1);
      sub_mov_imm(&p, D3D10_SB_OPERAND_TYPE_TEMP, 1, 9, 10, 11, 12);
      sub_ret(&p);
      sub_finish(&p);

      run_sub_chain("sub_call_nested", p.code, &r);
      CHECK(!r.xlate_failed && r.nir != NULL,
            "sub_call_nested: chain failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.tgsi_cals == 2 && r.tgsi_bgnsubs == 2,
            "sub_call_nested: TGSI cal/bgnsub = %u/%u, want 2/2",
            r.tgsi_cals, r.tgsi_bgnsubs);
      CHECK(r.nir_calls == 0 && r.nir_functions == 1,
            "sub_call_nested: %u call(s) and %u function(s) left, want 0/1",
            r.nir_calls, r.nir_functions);
      check_sub_output("sub_call_nested", &r, want);
      CHECK(r.pan_ok, "sub_call_nested: panfrost compile failed");
      ralloc_free(r.nir);
   }

   /* 3. callc 的两个测试条件。r1 = 0：(a) 测等于 0 时调用，(b) 测不等于 0
    *    时不调用。先写 r0 的初值，两条路的结果因此可区分。 */
   {
      static const float called[4] = {10, 20, 30, 40};
      static const float not_called[4] = {1, 2, 3, 4};

      /* (a) callc l0, r1.x，测等于 0：调用。 */
      sub_begin(&p, D3D10_SB_VERTEX_SHADER);
      sub_dcl_temps(&p, 2);
      sub_dcl_output_siv(&p, 0);
      sub_mov_imm(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0, 1, 2, 3, 4);
      sub_mov_imm(&p, D3D10_SB_OPERAND_TYPE_TEMP, 1, 0, 0, 0, 0);
      sub_callc(&p, 0, true);
      sub_mov_reg(&p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0, 0);
      sub_ret(&p);
      sub_label(&p, 0);
      sub_mov_imm(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0, 10, 20, 30, 40);
      sub_ret(&p);
      sub_finish(&p);

      run_sub_chain("sub_callc_zero", p.code, &r);
      CHECK(!r.xlate_failed && r.nir != NULL,
            "sub_callc_zero: chain failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.tgsi_cals == 1, "sub_callc_zero: %u CAL(s), want 1",
            r.tgsi_cals);
      check_sub_output("sub_callc_zero", &r, called);
      CHECK(r.pan_ok, "sub_callc_zero: panfrost compile failed");
      ralloc_free(r.nir);

      /* (b) callc l0, r1.x，测不等于 0：r1.x = 0，不调用。 */
      sub_begin(&p, D3D10_SB_VERTEX_SHADER);
      sub_dcl_temps(&p, 2);
      sub_dcl_output_siv(&p, 0);
      sub_mov_imm(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0, 1, 2, 3, 4);
      sub_mov_imm(&p, D3D10_SB_OPERAND_TYPE_TEMP, 1, 0, 0, 0, 0);
      sub_callc(&p, 0, false);
      sub_mov_reg(&p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0, 0);
      sub_ret(&p);
      sub_label(&p, 0);
      sub_mov_imm(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0, 10, 20, 30, 40);
      sub_ret(&p);
      sub_finish(&p);

      run_sub_chain("sub_callc_nonzero", p.code, &r);
      CHECK(!r.xlate_failed && r.nir != NULL,
            "sub_callc_nonzero: chain failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.tgsi_cals == 1, "sub_callc_nonzero: %u CAL(s), want 1",
            r.tgsi_cals);
      check_sub_output("sub_callc_nonzero", &r, not_called);
      CHECK(r.pan_ok, "sub_callc_nonzero: panfrost compile failed");
      ralloc_free(r.nir);
   }

   /* 4. 子程序直接写输出寄存器 o0：主程序体只写 r0 再调用。输出寄存器在
    *    子程序模式下是着色器级变量，收尾的输出存要看到子程序写的那份。 */
   {
      static const float want[4] = {1, 2, 3, 4};

      sub_begin(&p, D3D10_SB_VERTEX_SHADER);
      sub_dcl_temps(&p, 1);
      sub_dcl_output_siv(&p, 0);
      sub_mov_imm(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0, 1, 2, 3, 4);
      sub_call(&p, 0);
      sub_ret(&p);
      sub_label(&p, 0);
      sub_mov_reg(&p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0, 0);
      sub_ret(&p);
      sub_finish(&p);

      run_sub_chain("sub_output_write", p.code, &r);
      CHECK(!r.xlate_failed && r.nir != NULL,
            "sub_output_write: chain failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      check_sub_output("sub_output_write", &r, want);
      CHECK(r.pan_ok, "sub_output_write: panfrost compile failed");
      ralloc_free(r.nir);
   }

   /* 5. 像素着色器：主程序体先写 r0，子程序改写它，主程序体再搬到 o0。
    *    像素的输出语义（颜色槽）与顶点不同，走一遍同样的路径。 */
   {
      static const float want[4] = {0.25f, 0.5f, 0.75f, 1.0f};

      sub_begin(&p, D3D10_SB_PIXEL_SHADER);
      sub_dcl_temps(&p, 1);
      sub_dcl_output(&p, 0);
      sub_mov_imm(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0, 1, 1, 1, 1);
      sub_call(&p, 0);
      sub_mov_reg(&p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0, 0);
      sub_ret(&p);
      sub_label(&p, 0);
      sub_mov_imm(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0, 0.25f, 0.5f, 0.75f, 1.0f);
      sub_ret(&p);
      sub_finish(&p);

      run_sub_chain("sub_call_ps", p.code, &r);
      CHECK(!r.xlate_failed && r.nir != NULL,
            "sub_call_ps: chain failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.tgsi_cals == 1 && r.tgsi_bgnsubs == 1,
            "sub_call_ps: TGSI cal/bgnsub = %u/%u, want 1/1",
            r.tgsi_cals, r.tgsi_bgnsubs);
      CHECK(r.nir_calls == 0 && r.nir_functions == 1,
            "sub_call_ps: %u call(s) and %u function(s) left, want 0/1",
            r.nir_calls, r.nir_functions);
      check_sub_output("sub_call_ps", &r, want);
      CHECK(r.pan_ok, "sub_call_ps: panfrost compile failed");
      ralloc_free(r.nir);
   }

   /* 6. 递归：l0 调 l1、l1 调 l0。D3D 不允许递归，回错写标号，不中止。 */
   sub_begin(&p, D3D10_SB_VERTEX_SHADER);
   sub_dcl_temps(&p, 1);
   sub_dcl_output_siv(&p, 0);
   sub_call(&p, 0);
   sub_mov_reg(&p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0, 0);
   sub_ret(&p);
   sub_label(&p, 0);
   sub_call(&p, 1);
   sub_ret(&p);
   sub_label(&p, 1);
   sub_call(&p, 0);
   sub_ret(&p);
   sub_finish(&p);

   run_sub_chain("sub_recursive", p.code, &r);
   CHECK(!r.xlate_failed, "sub_recursive: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir_failed, "sub_recursive: tgsi_to_nir did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "recursive") &&
         strstr(r.fail_reason, "label"),
         "sub_recursive: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");

   fprintf(stdout, "subroutines: call (VS and PS), nested call, callc (== 0 "
                   "and != 0), output write in a subroutine inlined; recursion "
                   "rejected\n");
}

/* 未定义标号：CAL 的目标没有 BGNSUB。前端的 ureg_fixup_label 循环对未定义
 * 标号有 ASSERT，字节码到不了这里，所以直接建 TGSI 令牌（理由写在
 * rk3588gpu-win/docs/d3d11/sm5/subroutines/testing.md）。 */
static void
run_subroutine_undefined_label_test(void)
{
   struct ureg_program *ureg;
   const struct tgsi_token *tokens;
   struct ureg_dst out;
   unsigned label_token = 0;
   nir_shader *nir;

   ureg = ureg_create(MESA_SHADER_FRAGMENT);
   out = ureg_DECL_output(ureg, TGSI_SEMANTIC_COLOR, 0);
   ureg_MOV(ureg, out, ureg_imm4f(ureg, 0.0f, 0.0f, 0.0f, 1.0f));
   /* 标号不修补：CAL 的 Label 停在 0，而这条流里没有 BGNSUB。 */
   ureg_CAL(ureg, &label_token);
   ureg_RET(ureg);

   tokens = ureg_finalize(ureg);
   CHECK(tokens != NULL, "sub_undefined_label: ureg_finalize failed");
   if (!tokens) {
      ureg_destroy(ureg);
      return;
   }

   nir = tgsi_to_nir(tokens, &g_screen, false);
   ureg_destroy(ureg);

   CHECK(nir == NULL, "sub_undefined_label: tgsi_to_nir did not fail");
   if (nir)
      ralloc_free(nir);
   CHECK(tgsi_to_nir_last_error() &&
         strstr(tgsi_to_nir_last_error(), "undefined label") &&
         strstr(tgsi_to_nir_last_error(), "label 0"),
         "sub_undefined_label: reason \"%s\"",
         tgsi_to_nir_last_error() ? tgsi_to_nir_last_error() : "?");

   fprintf(stdout, "subroutines: a CAL without a BGNSUB is rejected: %s\n",
           tgsi_to_nir_last_error() ? tgsi_to_nir_last_error() : "?");
}

static void
run_subroutine_all_tests(void)
{
   run_subroutine_tests();
   run_subroutine_undefined_label_test();
}

/* -------------------------------------------------------------------------
 * 解析失败的原因并进翻译器的失败原因：表外操作码的名字（这里是编号）与阶段
 * 要出现在最终原因里，而且函数返回后仍然可读。
 * ------------------------------------------------------------------------- */
static void
run_parse_error_reason_tests(void)
{
   static const unsigned unknown_opcode[] = {
      ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(D3D10_SB_PIXEL_SHADER, 5, 0),
      5,
      ENCODE_D3D10_SB_OPCODE_TYPE(D3D10_SB_NUM_OPCODES) |
         ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(3),
      0,
      0,
   };
   static const unsigned named_reject[] = {
      ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(D3D10_SB_PIXEL_SHADER, 5, 0),
      3,
      ENCODE_D3D10_SB_OPCODE_TYPE(DX11_SM5_OPCODE_ABORT) |
         ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(1),
   };
   struct chain_result r;

   run_chain("unknown_opcode", unknown_opcode, &r);
   CHECK(r.xlate_failed, "unknown opcode: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "unknown opcode 236"),
         "unknown opcode: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   CHECK(r.fail_reason && strstr(r.fail_reason, "ps_5_0"),
         "unknown opcode: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");

   run_chain("named_reject", named_reject, &r);
   CHECK(r.xlate_failed, "named reject: translation did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "D3D11_SB_OPCODE_ABORT"),
         "named reject: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");
   CHECK(r.fail_reason && strstr(r.fail_reason, "(207)"),
         "named reject: reason \"%s\"", r.fail_reason ? r.fail_reason : "?");

   fprintf(stdout, "parse error reason: merged into the translation reason\n");
}

/* -------------------------------------------------------------------------
 * 输出与 vPrim 的三处回错（ShaderTGSI.c 的 translate_operand、
 * translate_src_operand）：语料编不出这些形状——fxc 不会写没声明的输出，
 * 也不会读没声明的 vPrim——用手写流核。
 * ------------------------------------------------------------------------- */
static void
run_operand_reject_tests(void)
{
   struct test_stream s;
   struct chain_result r;
   unsigned n;

   /* ps_5_0 { dcl_temps 1; mov o0.xyzw, r0.xyzw; ret }：o0 没声明。 */
   memset(&s, 0, sizeof s);
   n = 0;
   s.code[n++] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
      D3D10_SB_PIXEL_SHADER, 5, 0);
   s.code[n++] = 0;
   s.code[n++] = test_insn_token(D3D10_SB_OPCODE_DCL_TEMPS, 2);
   s.code[n++] = 1;
   s.code[n++] = test_insn_token(D3D10_SB_OPCODE_MOV, 5);
   s.code[n++] = test_dst_mask(D3D10_SB_OPERAND_TYPE_OUTPUT,
                               D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   s.code[n++] = 0;
   s.code[n++] = test_src_plain(D3D10_SB_OPERAND_TYPE_TEMP);
   s.code[n++] = 0;
   s.code[n++] = test_insn_token(D3D10_SB_OPCODE_RET, 1);
   s.code[1] = n;
   run_chain("op_output_without_dcl", s.code, &r);
   CHECK(r.xlate_failed, "output without dcl: translation did not fail");
   CHECK(r.fail_reason &&
         strstr(r.fail_reason, "output register o[0] written without a "
                               "dcl_output for component mask 0xf"),
         "output without dcl: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* ps_5_0 { dcl_temps 1; mov o3[r0.x + 0].xyzw, r0.xyzw; ret }：o3 没声明，
    * 写的是立即数加相对的带下标输出。 */
   memset(&s, 0, sizeof s);
   n = 0;
   s.code[n++] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
      D3D10_SB_PIXEL_SHADER, 5, 0);
   s.code[n++] = 0;
   s.code[n++] = test_insn_token(D3D10_SB_OPCODE_DCL_TEMPS, 2);
   s.code[n++] = 1;
   s.code[n++] = test_insn_token(D3D10_SB_OPCODE_MOV, 7);
   s.code[n++] = ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_OUTPUT) |
      ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
      ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
         D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
      ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(
         D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL) |
      ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
      ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
         0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE);
   s.code[n++] = 3;
   s.code[n++] = ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
      ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
      ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
         D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
      ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(D3D10_SB_4_COMPONENT_X) |
      ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
      ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
         0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32);
   s.code[n++] = 0;
   s.code[n++] = test_src_plain(D3D10_SB_OPERAND_TYPE_TEMP);
   s.code[n++] = 0;
   s.code[n++] = test_insn_token(D3D10_SB_OPCODE_RET, 1);
   s.code[1] = n;
   run_chain("op_output_index_without_dcl", s.code, &r);
   CHECK(r.xlate_failed, "indexed output without dcl: translation did not fail");
   CHECK(r.fail_reason &&
         strstr(r.fail_reason, "output register o[3] written with an index "
                               "without a dcl_output"),
         "indexed output without dcl: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* vs_5_0 { dcl_output o0.xyzw; mov o0.xyzw, vPrim; ret }：vPrim 没声明。 */
   memset(&s, 0, sizeof s);
   n = 0;
   s.code[n++] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
      D3D10_SB_VERTEX_SHADER, 5, 0);
   s.code[n++] = 0;
   s.code[n++] = test_insn_token(D3D10_SB_OPCODE_DCL_OUTPUT, 3);
   s.code[n++] = test_dst_mask(D3D10_SB_OPERAND_TYPE_OUTPUT,
                               D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   s.code[n++] = 0;
   s.code[n++] = test_insn_token(D3D10_SB_OPCODE_MOV, 4);
   s.code[n++] = test_dst_mask(D3D10_SB_OPERAND_TYPE_OUTPUT,
                               D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   s.code[n++] = 0;
   s.code[n++] = ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                    D3D10_SB_OPERAND_1_COMPONENT) |
                 ENCODE_D3D10_SB_OPERAND_TYPE(
                    D3D10_SB_OPERAND_TYPE_INPUT_PRIMITIVEID) |
                 ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                    D3D10_SB_OPERAND_INDEX_0D);
   s.code[n++] = test_insn_token(D3D10_SB_OPCODE_RET, 1);
   s.code[1] = n;
   run_chain("op_vprim_without_dcl", s.code, &r);
   CHECK(r.xlate_failed, "vPrim without dcl: translation did not fail");
   CHECK(r.fail_reason &&
         strstr(r.fail_reason, "vPrim read without dcl_input vPrim"),
         "vPrim without dcl: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   fprintf(stdout, "operand rejects: undeclared output, indexed output and "
                   "vPrim\n");
}

/* -------------------------------------------------------------------------
 * 20. 接口与动态链接
 *
 * 语料里的三条 iface_* 是 fxc 编出的真实字节码，覆盖静态与动态数组下标、
 * 函数表分派、this 指针与类成员纹理。离线测试没有绑定常量缓冲，而选择下标
 * 与 this 指针都在隐藏槽 14 里，所以这里给 load_ubo 换上已知值、折叠控制流，
 * 再核输出。布局见 rk3588gpu-win/docs/d3d11/sm5/interfaces/design.md。
 *
 * 回错边界（未定义的接口、越界的表内下标与 this 下标、重复声明）用手写的
 * D3D token 流，运行的还是运行时真会送进驱动的那套编码。
 * ------------------------------------------------------------------------- */

#define IFACE_TEST_MAX_DWORDS 128

struct iface_prog {
   unsigned code[IFACE_TEST_MAX_DWORDS];
   unsigned n;
};

static void
iface_put(struct iface_prog *p, unsigned dw)
{
   CHECK(p->n < ARRAY_SIZE(p->code), "interface program is too long");
   if (p->n < ARRAY_SIZE(p->code))
      p->code[p->n++] = dw;
}

static void
iface_begin(struct iface_prog *p)
{
   memset(p, 0, sizeof(*p));
   iface_put(p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                   D3D10_SB_PIXEL_SHADER, 5, 0));
   iface_put(p, 0);   /* 总长，iface_finish 回填 */
}

static const unsigned *
iface_finish(struct iface_prog *p)
{
   p->code[1] = p->n;
   return p->code;
}

/* dcl_function_body fb<id>：记号后面一个裸 DWORD。 */
static void
iface_dcl_body(struct iface_prog *p, unsigned id)
{
   iface_put(p, test_insn_token(DX11_SM5_OPCODE_DCL_FUNCTION_BODY, 2));
   iface_put(p, id);
}

/* dcl_function_table ft<id> = {fb...}：表号、个数、逐个函数体号。 */
static void
iface_dcl_table(struct iface_prog *p, unsigned id,
                const unsigned *bodies, unsigned count)
{
   iface_put(p, test_insn_token(DX11_SM5_OPCODE_DCL_FUNCTION_TABLE,
                                3 + count));
   iface_put(p, id);
   iface_put(p, count);
   for (unsigned i = 0; i < count; i++)
      iface_put(p, bodies[i]);
}

/* dcl_interface fp<id>[array][tables] = {ft...}。 */
static void
iface_dcl_interface(struct iface_prog *p, unsigned id, unsigned array_length,
                    unsigned table_length, bool indexed,
                    const unsigned *tables, unsigned count)
{
   iface_put(p, test_insn_token(DX11_SM5_OPCODE_DCL_INTERFACE, 4 + count) |
               ENCODE_D3D11_SB_INTERFACE_INDEXED_BIT(indexed ? 1 : 0));
   iface_put(p, id);
   iface_put(p, table_length);
   iface_put(p, ENCODE_D3D11_SB_INTERFACE_TABLE_LENGTH(table_length) |
               ENCODE_D3D11_SB_INTERFACE_ARRAY_LENGTH(array_length));
   for (unsigned i = 0; i < count; i++)
      iface_put(p, tables[i]);
}

/* fcall fp<id>[<array>][<function>]，数组下标是立即数：5 个 DWORD。 */
static void
iface_fcall(struct iface_prog *p, unsigned iface_id, unsigned function,
            unsigned array_index)
{
   iface_put(p, test_insn_token(DX11_SM5_OPCODE_INTERFACE_CALL, 5));
   iface_put(p, function);
   iface_put(p, interface_operand_token());
   iface_put(p, iface_id);
   iface_put(p, array_index);
}

/* fcall fp<id>[r<temp>[0].x][<function>]：数组下标来自寄存器。相对操作数是
 * 带一维立即数下标的临时寄存器，所以指令里还有它的下标 DWORD。 */
static void
iface_fcall_relative(struct iface_prog *p, unsigned iface_id,
                     unsigned function, unsigned temp)
{
   iface_put(p, test_insn_token(DX11_SM5_OPCODE_INTERFACE_CALL, 6));
   iface_put(p, function);
   iface_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D11_SB_OPERAND_TYPE_INTERFACE) |
               ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                  D3D10_SB_OPERAND_0_COMPONENT) |
               ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                  D3D10_SB_OPERAND_INDEX_2D) |
               ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                  0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32) |
               ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                  1, D3D10_SB_OPERAND_INDEX_RELATIVE));
   iface_put(p, iface_id);
   iface_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
               ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                  D3D10_SB_OPERAND_4_COMPONENT) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                  D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(
                  D3D10_SB_4_COMPONENT_X) |
               ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                  D3D10_SB_OPERAND_INDEX_1D) |
               ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                  0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   iface_put(p, temp);
}

/* mov r<dst>.xy, this[<index>].zwzz：取第 index 个类实例的指针数据。 */
static void
iface_this_mov(struct iface_prog *p, unsigned dst, unsigned index)
{
   iface_put(p, test_insn_token(D3D10_SB_OPCODE_MOV, 5));
   iface_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
               ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                  D3D10_SB_OPERAND_4_COMPONENT) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                  D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(
                  D3D10_SB_OPERAND_4_COMPONENT_MASK_X |
                  D3D10_SB_OPERAND_4_COMPONENT_MASK_Y) |
               ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                  D3D10_SB_OPERAND_INDEX_1D) |
               ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                  0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   iface_put(p, dst);
   iface_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(
                    D3D11_SB_OPERAND_TYPE_THIS_POINTER) |
               ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                  D3D10_SB_OPERAND_0_COMPONENT) |
               ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                  D3D10_SB_OPERAND_INDEX_1D) |
               ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                  0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   iface_put(p, index);
}

/* mov o0.xyzw, r<src>。 */
static void
iface_mov_output(struct iface_prog *p, unsigned src)
{
   iface_put(p, test_insn_token(D3D10_SB_OPCODE_MOV, 5));
   iface_put(p, test_dst_mask(D3D10_SB_OPERAND_TYPE_OUTPUT,
                              D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL));
   iface_put(p, 0);
   iface_put(p, test_src_plain(D3D10_SB_OPERAND_TYPE_TEMP));
   iface_put(p, src);
}

static void
iface_dcl_output(struct iface_prog *p)
{
   iface_put(p, test_insn_token(D3D10_SB_OPCODE_DCL_OUTPUT, 3));
   iface_put(p, test_dst_mask(D3D10_SB_OPERAND_TYPE_OUTPUT,
                              D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL));
   iface_put(p, 0);
}

static void
iface_dcl_temps(struct iface_prog *p, unsigned count)
{
   iface_put(p, test_insn_token(D3D10_SB_OPCODE_DCL_TEMPS, 2));
   iface_put(p, count);
}

static void
iface_ret(struct iface_prog *p)
{
   iface_put(p, test_insn_token(D3D10_SB_OPCODE_RET, 1));
}

/* label fb<id>：函数体的起点。 */
static void
iface_label(struct iface_prog *p, unsigned id)
{
   iface_put(p, test_insn_token(D3D10_SB_OPCODE_LABEL, 3));
   iface_put(p, test_dst_plain(D3D10_SB_OPERAND_TYPE_LABEL,
                               D3D10_SB_OPERAND_0_COMPONENT));
   iface_put(p, id);
}

/* 一条 mov r<dst>.xy, 立即数：函数体的可辨认结果。 */
static void
iface_body_constant(struct iface_prog *p, unsigned dst,
                    unsigned x, unsigned y)
{
   iface_put(p, test_insn_token(D3D10_SB_OPCODE_MOV, 8));
   iface_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
               ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                  D3D10_SB_OPERAND_4_COMPONENT) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                  D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(
                  D3D10_SB_OPERAND_4_COMPONENT_MASK_X |
                  D3D10_SB_OPERAND_4_COMPONENT_MASK_Y) |
               ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                  D3D10_SB_OPERAND_INDEX_1D) |
               ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                  0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   iface_put(p, dst);
   iface_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(
                    D3D10_SB_OPERAND_TYPE_IMMEDIATE32) |
               ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                  D3D10_SB_OPERAND_4_COMPONENT) |
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                  D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
               D3D10_SB_OPERAND_4_COMPONENT_NOSWIZZLE |
               ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                  D3D10_SB_OPERAND_INDEX_0D));
   iface_put(p, x);
   iface_put(p, y);
   iface_put(p, 0);
   iface_put(p, 0);
}

/* 隐藏常量缓冲的一个 vec4：离线测试给 load_ubo 的取值。 */
struct iface_uniform {
   unsigned ubo;
   unsigned offset;   /* 字节 */
   unsigned value[4];
};

/* 换掉的载入：ubo 号与字节偏移。测试按它核对 this 的字段解释与运行时槽号：
 * 换得掉说明翻译算出的 (ubo, offset) 与期望的一对相同。 */
#define IFACE_MAX_MATCHED 16
struct iface_matched {
   unsigned ubo;
   unsigned offset;
};

/* 把 load_ubo 换成已知常量。只换常量下标与常量字节偏移的载入；返回换掉的
 * 条数，并逐条记下 (ubo, offset)。 */
static unsigned
iface_replace_ubos(nir_shader *nir, const struct iface_uniform *values,
                   unsigned n, struct iface_matched *matched,
                   unsigned *num_matched)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_builder b = nir_builder_at(nir_before_cf_list(&impl->body));
   unsigned replaced = 0;
   nir_foreach_block(block, impl) {
      nir_foreach_instr_safe(instr, block) {
         nir_intrinsic_instr *intr;
         unsigned ubo, offset;
         nir_const_value v[4];

         if (instr->type != nir_instr_type_intrinsic)
            continue;
         intr = nir_instr_as_intrinsic(instr);
         if (intr->intrinsic != nir_intrinsic_load_ubo ||
             !nir_src_is_const(intr->src[0]) ||
             !nir_src_is_const(intr->src[1]))
            continue;
         ubo = nir_src_as_uint(intr->src[0]);
         offset = nir_src_as_uint(intr->src[1]);

         for (unsigned i = 0; i < n; i++) {
            nir_def *repl;

            if (values[i].ubo != ubo || values[i].offset != offset)
               continue;
            if (*num_matched < IFACE_MAX_MATCHED) {
               matched[*num_matched].ubo = ubo;
               matched[*num_matched].offset = offset;
               (*num_matched)++;
            }
            memset(v, 0, sizeof v);
            for (unsigned c = 0; c < 4; c++)
               v[c].u32 = values[i].value[c];

            b.cursor = nir_before_instr(instr);
            repl = nir_build_imm(&b, MAX2(intr->def.num_components, 4),
                                32, v);
            nir_def_rewrite_uses(&intr->def, repl);
            nir_instr_remove(instr);
            ++replaced;
            break;
         }
      }
   }
   return replaced;
}

/* TGSI 的临时寄存器在第一次写之前是 undefined；折叠要有确定的取值，把每个
 * undefined 换成 0。取不到的通道只出现在本就不该读的分量上（D3D 也是
 * undefined），输出值的折叠只依赖被写过的分量。 */
static void
iface_zero_undefs(nir_shader *nir)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_builder b = nir_builder_at(nir_before_cf_list(&impl->body));

   nir_foreach_block(block, impl) {
      nir_foreach_instr_safe(instr, block) {
         nir_undef_instr *undef;
         nir_def *zero;

         if (instr->type != nir_instr_type_undef)
            continue;
         undef = nir_instr_as_undef(instr);
         b.cursor = nir_before_instr(instr);
         zero = nir_imm_zero(&b, undef->def.num_components,
                             undef->def.bit_size);
         nir_def_rewrite_uses(&undef->def, zero);
         nir_instr_remove(instr);
      }
   }
}

/* 常量替换之后折叠控制流：比较、if、在某个分支里的存与 phi 都折掉，输出
 * 只剩一个常量存。 */
static void
iface_fold_control_flow(nir_shader *nir)
{
   /* 固定运行几轮：有的优化把 if 改写成 bcsel 之后不再报进度，下一轮的常量
    * 折叠才把它折平。轮数固定，不动点由最后一轮的常量折叠与 DCE 保证。 */
   for (unsigned i = 0; i < 8; i++) {
      iface_zero_undefs(nir);
      nir_opt_remove_phis(nir);
      nir_opt_dead_cf(nir);
      nir_opt_dce(nir);
      nir_opt_constant_folding(nir);
      nir_opt_dce(nir);
   }
}

struct iface_chain {
   bool xlate_failed;
   bool nir_failed;
   bool pan_ok;
   const char *fail_reason;
   unsigned tgsi_cal, tgsi_bgnsub, tgsi_endsub, tgsi_uif;
   unsigned nir_functions, nir_calls;
   unsigned nir_tex;
   /* 折叠前：取数指令带不带纹理/采样器偏移源（接口成员纹理是相对下标，
    * 前端落成偏移）。 */
   bool tex_had_offsets;
   /* 折叠后：常量折叠会把常量偏移并进下标，于是下标就是运行时的槽号。 */
   unsigned texture_index, sampler_index;
   bool out_const;
   unsigned out[4];
   unsigned replaced_ubos;
   unsigned num_matched;
   struct iface_matched matched[IFACE_MAX_MATCHED];
   nir_shader *nir;
};

/* 某个 (ubo, offset) 的载入换掉过。 */
static bool
iface_matched_pair(const struct iface_chain *r, unsigned ubo, unsigned offset)
{
   for (unsigned i = 0; i < r->num_matched; i++) {
      if (r->matched[i].ubo == ubo && r->matched[i].offset == offset)
         return true;
   }
   return false;
}

static void
run_iface_chain(const char *name, const unsigned *code,
                const struct iface_uniform *values, unsigned nvalues,
                struct iface_chain *r)
{
   const struct tgsi_token *tokens;
   struct pan_result pan;

   memset(r, 0, sizeof(*r));

   tokens = test_translate(code, NULL, NULL);
   if (!tokens) {
      r->xlate_failed = true;
      r->fail_reason = dx10_shader_fatal_reason();
      fprintf(stdout, "%s: translate FAILED (clean error): %s\n", name,
              r->fail_reason ? r->fail_reason : "?");
      return;
   }

   r->tgsi_cal = sub_count_tgsi(tokens, TGSI_OPCODE_CAL);
   r->tgsi_bgnsub = sub_count_tgsi(tokens, TGSI_OPCODE_BGNSUB);
   r->tgsi_endsub = sub_count_tgsi(tokens, TGSI_OPCODE_ENDSUB);
   r->tgsi_uif = sub_count_tgsi(tokens, TGSI_OPCODE_UIF);

   r->nir = tgsi_to_nir(tokens, &g_screen, false);
   FREE((void *)tokens);
   if (!r->nir) {
      r->nir_failed = true;
      r->fail_reason = tgsi_to_nir_last_error();
      fprintf(stdout, "%s: tgsi_to_nir FAILED (clean error): %s\n", name,
              r->fail_reason ? r->fail_reason : "?");
      return;
   }
   nir_validate_shader(r->nir, "D11-SM5.T9 test: interfaces after tgsi_to_nir");

   nir_foreach_function(func, r->nir)
      r->nir_functions++;
   nir_foreach_function_impl(impl, r->nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_call)
               r->nir_calls++;
         }
      }
   }

   /* 类成员纹理：折叠前核纹理与采样器的偏移源（接口成员纹理是相对下标，
    * 前端落成 nir_tex_src_texture_offset / sampler_offset）。常量折叠会把
    * 常量偏移并进 texture_index / sampler_index，折叠后再核那两个下标就是
    * 运行时槽号。 */
   nir_foreach_function_impl(impl, r->nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            nir_tex_instr *tex;

            if (instr->type != nir_instr_type_tex)
               continue;
            tex = nir_instr_as_tex(instr);
            if (nir_tex_instr_src_index(tex, nir_tex_src_texture_offset) >= 0 &&
                nir_tex_instr_src_index(tex, nir_tex_src_sampler_offset) >= 0)
               r->tex_had_offsets = true;
         }
      }
   }

   /* 取值与折叠要交替运行到不动点：先用 cb0 的值折出数组下标，隐藏槽里选择
    * 字的下标才成为常量，再换那一次载入。 */
   r->replaced_ubos = 0;
   for (;;) {
      unsigned n = iface_replace_ubos(r->nir, values, nvalues, r->matched,
                                      &r->num_matched);

      if (!n)
         break;
      r->replaced_ubos += n;
      iface_fold_control_flow(r->nir);
   }
   iface_fold_control_flow(r->nir);
   nir_validate_shader(r->nir,
                       "D11-SM5.T9 test: interfaces after uniform folding");

   nir_foreach_function_impl(impl, r->nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            nir_tex_instr *tex;

            if (instr->type != nir_instr_type_tex)
               continue;
            tex = nir_instr_as_tex(instr);
            r->nir_tex++;
            r->texture_index = tex->texture_index;
            r->sampler_index = tex->sampler_index;
         }
      }
   }

   r->out_const = nir_output_value(r->nir, (int)FRAG_RESULT_DATA0, r->out);
   r->pan_ok = compile_panfrost(r->nir, &pan, NULL, NULL);
   fprintf(stdout, "%s: tgsi cal/bgnsub/endsub/uif=%u/%u/%u/%u -> nir "
                   "functions=%u calls=%u tex=%u ubos=%u out=%s pan=%s\n",
           name, r->tgsi_cal, r->tgsi_bgnsub, r->tgsi_endsub, r->tgsi_uif,
           r->nir_functions, r->nir_calls, r->nir_tex, r->replaced_ubos,
           r->out_const ? "const" : "-", r->pan_ok ? "ok" : "FAILED");
}

/* 解析层：三条语料的声明字段与 fxc 的反汇编逐个对。真实输入。 */
static void
run_iface_parse_tests(void)
{
   struct Shader_parser parser;
   struct Shader_opcode opcode;
   const struct sm5_corpus_shader *e;

   e = find_shader("iface_select");
   CHECK(e != NULL, "iface_select missing from the corpus");
   if (e) {
      CHECK(find_corpus_opcode(e->code, DX11_SM5_OPCODE_DCL_FUNCTION_BODY, 1,
                               &parser, &opcode),
            "iface_select: no second dcl_function_body");
      CHECK(opcode.function_body_id == 1,
            "iface_select: second function body %u, want 1",
            opcode.function_body_id);
      Shader_opcode_free(&opcode);

      CHECK(find_corpus_opcode(e->code, DX11_SM5_OPCODE_DCL_FUNCTION_TABLE, 1,
                               &parser, &opcode),
            "iface_select: no second dcl_function_table");
      CHECK(opcode.function_table_id == 1 &&
            opcode.function_table_count == 1 &&
            opcode.function_table_bodies[0] == 1,
            "iface_select: table %u count %u body %u, want 1/1/1",
            opcode.function_table_id, opcode.function_table_count,
            opcode.function_table_bodies[0]);
      Shader_opcode_free(&opcode);

      CHECK(find_corpus_opcode(e->code, DX11_SM5_OPCODE_DCL_INTERFACE, 0,
                               &parser, &opcode),
            "iface_select: no dcl_interface");
      CHECK(opcode.interface_decl.id == 0 &&
            opcode.interface_decl.indexed == 0 &&
            opcode.interface_decl.table_length == 2 &&
            opcode.interface_decl.array_length == 1 &&
            opcode.interface_decl.num_tables == 2 &&
            opcode.interface_decl.tables[0] == 0 &&
            opcode.interface_decl.tables[1] == 1,
            "iface_select: interface %u indexed %u tables %u array %u "
            "num %u ids %u/%u, want 0/0/2/1/2/0/1",
            opcode.interface_decl.id, opcode.interface_decl.indexed,
            opcode.interface_decl.table_length,
            opcode.interface_decl.array_length,
            opcode.interface_decl.num_tables,
            opcode.interface_decl.tables[0],
            opcode.interface_decl.tables[1]);
      Shader_opcode_free(&opcode);

      CHECK(find_corpus_opcode(e->code, DX11_SM5_OPCODE_INTERFACE_CALL, 0,
                               &parser, &opcode),
            "iface_select: no fcall");
      CHECK(opcode.function_call_index == 0 &&
            opcode.src[0].base.index_dim == 2 &&
            opcode.src[0].base.index[0].imm == 0 &&
            opcode.src[0].base.index[1].index_rep ==
               D3D10_SB_OPERAND_INDEX_IMMEDIATE32 &&
            opcode.src[0].base.index[1].imm == 0,
            "iface_select: fcall %u interface %u array rep %u imm %u",
            opcode.function_call_index, opcode.src[0].base.index[0].imm,
            (unsigned)opcode.src[0].base.index[1].index_rep,
            opcode.src[0].base.index[1].imm);
      Shader_opcode_free(&opcode);
   }

   /* iface_array：数组长度 2、动态下标（fcall 的第二个下标维是相对寄存器）。 */
   e = find_shader("iface_array");
   CHECK(e != NULL, "iface_array missing from the corpus");
   if (e) {
      CHECK(find_corpus_opcode(e->code, DX11_SM5_OPCODE_DCL_INTERFACE, 0,
                               &parser, &opcode),
            "iface_array: no dcl_interface");
      CHECK(opcode.interface_decl.indexed == 1 &&
            opcode.interface_decl.array_length == 2,
            "iface_array: indexed %u array %u, want 1/2",
            opcode.interface_decl.indexed,
            opcode.interface_decl.array_length);
      Shader_opcode_free(&opcode);

      CHECK(find_corpus_opcode(e->code, DX11_SM5_OPCODE_INTERFACE_CALL, 0,
                               &parser, &opcode),
            "iface_array: no fcall");
      CHECK(opcode.src[0].base.index[1].index_rep ==
               D3D10_SB_OPERAND_INDEX_RELATIVE,
            "iface_array: array index representation %u, want relative",
            (unsigned)opcode.src[0].base.index[1].index_rep);
      Shader_opcode_free(&opcode);
   }

   /* iface_member_texture：一条取数指令带资源维度与返回类型的扩展记号；
    * 类成员纹理没有 dcl_resource。 */
   e = find_shader("iface_member_texture");
   CHECK(e != NULL, "iface_member_texture missing from the corpus");
   if (e) {
      struct Shader_parser p2;
      struct Shader_opcode op2;
      bool has_resource_decl = false;

      Shader_parse_init(&p2, e->code);
      while (Shader_parse_opcode(&p2, &op2)) {
         if (op2.type == D3D10_SB_OPCODE_DCL_RESOURCE)
            has_resource_decl = true;
         Shader_opcode_free(&op2);
      }
      CHECK(!has_resource_decl,
            "iface_member_texture: the corpus has a dcl_resource after all");

      CHECK(find_corpus_opcode(e->code, D3D10_SB_OPCODE_SAMPLE, 0,
                               &parser, &opcode),
            "iface_member_texture: no sample");
      CHECK(opcode.has_ext_resource_dim &&
            opcode.ext_resource_dim == D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D &&
            opcode.has_ext_return_type,
            "iface_member_texture: sample dimension %u (present %d), return "
            "type present %d", (unsigned)opcode.ext_resource_dim,
            opcode.has_ext_resource_dim, opcode.has_ext_return_type);
      CHECK(opcode.src[1].base.type == D3D10_SB_OPERAND_TYPE_RESOURCE &&
            opcode.src[1].base.index_dim == 1 &&
            opcode.src[1].base.index[0].index_rep ==
               D3D10_SB_OPERAND_INDEX_RELATIVE,
            "iface_member_texture: resource operand type %u dims %u index "
            "representation %u, want type 7, 1, 2",
            (unsigned)opcode.src[1].base.type,
            (unsigned)opcode.src[1].base.index_dim,
            (unsigned)opcode.src[1].base.index[0].index_rep);
      Shader_opcode_free(&opcode);
   }

   /* iface_member_cb：fb0 里 fxc 编出 this[0].yxyy，随后
    * cb[r1.y + 0][r1.x + 0]。this 的下标是立即数 0；cb 的两个下标维都是
    * 相对，index[0] 取 r1.y（槽号）、index[1] 取 r1.x（向量偏移）。 */
   e = find_shader("iface_member_cb");
   CHECK(e != NULL, "iface_member_cb missing from the corpus");
   if (e) {
      CHECK(find_corpus_opcode(e->code, D3D10_SB_OPCODE_MOV, 1,
                               &parser, &opcode),
            "iface_member_cb: no this move");
      CHECK(opcode.src[0].base.type == D3D11_SB_OPERAND_TYPE_THIS_POINTER &&
            opcode.src[0].base.index_dim == 1 &&
            opcode.src[0].base.index[0].index_rep ==
               D3D10_SB_OPERAND_INDEX_IMMEDIATE32 &&
            opcode.src[0].base.index[0].imm == 0,
            "iface_member_cb: this type %u dims %u rep %u imm %u, "
            "want this/1/immediate/0",
            (unsigned)opcode.src[0].base.type,
            opcode.src[0].base.index_dim,
            (unsigned)opcode.src[0].base.index[0].index_rep,
            opcode.src[0].base.index[0].imm);
      Shader_opcode_free(&opcode);

      CHECK(find_corpus_opcode(e->code, D3D10_SB_OPCODE_ADD, 0,
                               &parser, &opcode),
            "iface_member_cb: no cb add");
      CHECK(opcode.src[0].base.type == D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER &&
            opcode.src[0].base.index_dim == 2 &&
            opcode.src[0].base.index[0].index_rep ==
               D3D10_SB_OPERAND_INDEX_RELATIVE &&
            opcode.src[0].base.index[0].rel.comp == D3D10_SB_4_COMPONENT_Y &&
            opcode.src[0].base.index[1].index_rep ==
               D3D10_SB_OPERAND_INDEX_RELATIVE &&
            opcode.src[0].base.index[1].rel.comp == D3D10_SB_4_COMPONENT_X,
            "iface_member_cb: cb type %u dims %u rep %u/%u comp %u/%u, "
            "want cb/2/relative/relative/y/x",
            (unsigned)opcode.src[0].base.type,
            opcode.src[0].base.index_dim,
            (unsigned)opcode.src[0].base.index[0].index_rep,
            (unsigned)opcode.src[0].base.index[1].index_rep,
            (unsigned)opcode.src[0].base.index[0].rel.comp,
            (unsigned)opcode.src[0].base.index[1].rel.comp);
      Shader_opcode_free(&opcode);
   }

   /* iface_array_member：子程序体里的 this[r0.x + 0] 是相对下标，
    * fcall 的数组下标维（index[1]）也是相对。 */
   e = find_shader("iface_array_member");
   CHECK(e != NULL, "iface_array_member missing from the corpus");
   if (e) {
      CHECK(find_corpus_opcode(e->code, D3D10_SB_OPCODE_MOV, 4,
                               &parser, &opcode),
            "iface_array_member: no this move");
      CHECK(opcode.src[0].base.type == D3D11_SB_OPERAND_TYPE_THIS_POINTER &&
            opcode.src[0].base.index_dim == 1 &&
            opcode.src[0].base.index[0].index_rep ==
               D3D10_SB_OPERAND_INDEX_RELATIVE &&
            opcode.src[0].base.index[0].imm == 0 &&
            opcode.src[0].base.index[0].rel.comp == D3D10_SB_4_COMPONENT_X,
            "iface_array_member: this type %u dims %u rep %u imm %u comp %u, "
            "want this/1/relative/0/x",
            (unsigned)opcode.src[0].base.type,
            opcode.src[0].base.index_dim,
            (unsigned)opcode.src[0].base.index[0].index_rep,
            opcode.src[0].base.index[0].imm,
            (unsigned)opcode.src[0].base.index[0].rel.comp);
      Shader_opcode_free(&opcode);

      CHECK(find_corpus_opcode(e->code, DX11_SM5_OPCODE_INTERFACE_CALL, 0,
                               &parser, &opcode),
            "iface_array_member: no fcall");
      CHECK(opcode.src[0].base.index_dim == 2 &&
            opcode.src[0].base.index[0].imm == 0 &&
            opcode.src[0].base.index[1].index_rep ==
               D3D10_SB_OPERAND_INDEX_RELATIVE &&
            opcode.src[0].base.index[1].rel.comp == D3D10_SB_4_COMPONENT_X,
            "iface_array_member: fcall dims %u table %u array rep %u comp %u",
            opcode.src[0].base.index_dim,
            opcode.src[0].base.index[0].imm,
            (unsigned)opcode.src[0].base.index[1].index_rep,
            (unsigned)opcode.src[0].base.index[1].rel.comp);
      Shader_opcode_free(&opcode);
   }

   /* iface_instance4：两次 fcall 的数组下标是立即数 4 与 5，跨到第二个
    * 选择字。 */
   e = find_shader("iface_instance4");
   CHECK(e != NULL, "iface_instance4 missing from the corpus");
   if (e) {
      static const unsigned want[] = {4, 5};

      for (unsigned i = 0; i < ARRAY_SIZE(want); i++) {
         CHECK(find_corpus_opcode(e->code, DX11_SM5_OPCODE_INTERFACE_CALL, i,
                                  &parser, &opcode),
               "iface_instance4: no fcall %u", i);
         CHECK(opcode.src[0].base.index_dim == 2 &&
               opcode.src[0].base.index[0].index_rep ==
                  D3D10_SB_OPERAND_INDEX_IMMEDIATE32 &&
               opcode.src[0].base.index[0].imm == 0 &&
               opcode.src[0].base.index[1].index_rep ==
                  D3D10_SB_OPERAND_INDEX_IMMEDIATE32 &&
               opcode.src[0].base.index[1].imm == want[i],
               "iface_instance4: fcall %u dims %u table rep %u imm %u array "
               "rep %u imm %u, want 2/0/immediate/0/immediate/%u",
               i, opcode.src[0].base.index_dim,
               (unsigned)opcode.src[0].base.index[0].index_rep,
               opcode.src[0].base.index[0].imm,
               (unsigned)opcode.src[0].base.index[1].index_rep,
               opcode.src[0].base.index[1].imm, want[i]);
         Shader_opcode_free(&opcode);
      }
   }

   fprintf(stdout, "iface parse: declarations, dynamic array index, member "
                   "texture operand, this/cb pointers, fcall indices\n");
}

/* 整链：三条语料，给隐藏槽与 cb0 填上已知值，核分派结果。 */
static void
run_iface_corpus_tests(void)
{
   const struct sm5_corpus_shader *e;
   struct iface_chain r;

   /* 1. iface_select：静态下标，两个类实现 r0.xy 分别写 (0,1) 与 (1,0)。
    * 选择 0 → 第一个函数表 → (0,1,0,1)；选择 1 → (1,0,0,1)。 */
   e = find_shader("iface_select");
   if (e) {
      static const struct iface_uniform zero[] = {
         {14, 0, {0, 0, 0, 0}},
      };
      static const struct iface_uniform one[] = {
         {14, 0, {1, 0, 0, 0}},
      };

      run_iface_chain("iface_select#0", e->code, zero, 1, &r);
      CHECK(!r.xlate_failed && !r.nir_failed,
            "iface_select#0: chain failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.tgsi_cal == 2 && r.tgsi_uif == 2 && r.tgsi_bgnsub == 2 &&
            r.tgsi_endsub == 2,
            "iface_select#0: TGSI cal/uif/bgnsub/endsub = %u/%u/%u/%u, "
            "want 2/2/2/2", r.tgsi_cal, r.tgsi_uif, r.tgsi_bgnsub,
            r.tgsi_endsub);
      CHECK(r.nir_calls == 0 && r.nir_functions == 1,
            "iface_select#0: NIR functions %u calls %u, want 1/0",
            r.nir_functions, r.nir_calls);
      CHECK(r.replaced_ubos == 1, "iface_select#0: replaced %u UBO loads, "
            "want 1", r.replaced_ubos);
      CHECK(r.out_const, "iface_select#0: the output is not a constant");
      if (r.out_const) {
         CHECK(r.out[0] == float_bits(0.0f) && r.out[1] == float_bits(1.0f) &&
               r.out[2] == float_bits(0.0f) && r.out[3] == float_bits(1.0f),
               "iface_select#0: o0 = %08x %08x %08x %08x, want 0/1/0/1",
               r.out[0], r.out[1], r.out[2], r.out[3]);
      }
      CHECK(r.pan_ok, "iface_select#0: panfrost compile failed");

      run_iface_chain("iface_select#1", e->code, one, 1, &r);
      CHECK(r.out_const, "iface_select#1: the output is not a constant");
      if (r.out_const) {
         CHECK(r.out[0] == float_bits(1.0f) && r.out[1] == float_bits(0.0f) &&
               r.out[2] == float_bits(0.0f) && r.out[3] == float_bits(1.0f),
               "iface_select#1: o0 = %08x %08x %08x %08x, want 1/0/0/1",
               r.out[0], r.out[1], r.out[2], r.out[3]);
      }
      CHECK(r.pan_ok, "iface_select#1: panfrost compile failed");
   }

   /* 2. iface_array：数组下标取自 cb0[0].x，两个类实例的选择下标同一字里的
    * .x 与 .y。g_index = 0 → 实例 0 → 选择 0；g_index = 1 → 实例 1 → 选择 1。
    * 这条是动态下标的用例：字下标（>>2）与分量（&3）都在运行时算。 */
   e = find_shader("iface_array");
   if (e) {
      static const struct iface_uniform index0[] = {
         {14, 0, {0, 1, 0, 0}},
         {0, 0, {0, 0, 0, 0}},
      };
      static const struct iface_uniform index1[] = {
         {14, 0, {0, 1, 0, 0}},
         {0, 0, {1, 0, 0, 0}},
      };

      run_iface_chain("iface_array[0]", e->code, index0, 2, &r);
      CHECK(!r.xlate_failed && !r.nir_failed,
            "iface_array[0]: chain failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.tgsi_cal == 2 && r.tgsi_uif == 2,
            "iface_array[0]: TGSI cal/uif = %u/%u, want 2/2",
            r.tgsi_cal, r.tgsi_uif);
      CHECK(r.replaced_ubos == 2, "iface_array[0]: replaced %u UBO loads, "
            "want 2", r.replaced_ubos);
      CHECK(r.out_const, "iface_array[0]: the output is not a constant");
      if (r.out_const) {
         CHECK(r.out[0] == float_bits(0.0f) && r.out[1] == float_bits(1.0f),
               "iface_array[0]: o0.xy = %08x %08x, want 0/1",
               r.out[0], r.out[1]);
      }
      CHECK(r.pan_ok, "iface_array[0]: panfrost compile failed");

      run_iface_chain("iface_array[1]", e->code, index1, 2, &r);
      CHECK(r.out_const, "iface_array[1]: the output is not a constant");
      if (r.out_const) {
         CHECK(r.out[0] == float_bits(1.0f) && r.out[1] == float_bits(0.0f),
               "iface_array[1]: o0.xy = %08x %08x, want 1/0",
               r.out[0], r.out[1]);
      }
      CHECK(r.pan_ok, "iface_array[1]: panfrost compile failed");
   }

   /* 3. iface_member_texture：第一个实现（FlatImpl）不取数，第二个实现
    * （TexImpl）用 this 指针的 .z 与 .w 取类成员纹理与采样器。指针数据取
    * uCBID = 0、uCBOffset = 3（向量下标）、uBaseTex = 5、uBaseSamp = 2；
    * 这条不用常量缓冲，前两个字段只占位。 */
   e = find_shader("iface_member_texture");
   if (e) {
      static const struct iface_uniform flat[] = {
         {14, 0, {0, 0, 0, 0}},
         {14, 16, {0, 3, 5, 2}},
      };
      static const struct iface_uniform tex[] = {
         {14, 0, {1, 0, 0, 0}},
         {14, 16, {0, 3, 5, 2}},
      };

      run_iface_chain("iface_member_texture#flat", e->code, flat, 2, &r);
      CHECK(!r.xlate_failed && !r.nir_failed,
            "iface_member_texture#flat: chain failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.tgsi_cal == 2 && r.tgsi_uif == 2 && r.tgsi_bgnsub == 2 &&
            r.tgsi_endsub == 2,
            "iface_member_texture#flat: TGSI cal/uif/bgnsub/endsub = "
            "%u/%u/%u/%u, want 2/2/2/2", r.tgsi_cal, r.tgsi_uif,
            r.tgsi_bgnsub, r.tgsi_endsub);
      CHECK(r.nir_tex == 0,
            "iface_member_texture#flat: %u texture instructions, want 0",
            r.nir_tex);
      CHECK(r.pan_ok, "iface_member_texture#flat: panfrost compile failed");

      run_iface_chain("iface_member_texture#tex", e->code, tex, 2, &r);
      CHECK(r.nir_tex == 1,
            "iface_member_texture#tex: %u texture instructions, want 1",
            r.nir_tex);
      /* 相对下标落成偏移源；常量折叠再把它并进下标，于是下标就是 this 指针
       * 数据给的运行时槽号：.z 是纹理、.w 是采样器。 */
      CHECK(r.tex_had_offsets,
            "iface_member_texture#tex: the texture has no offsets");
      CHECK(r.texture_index == 5 && r.sampler_index == 2,
            "iface_member_texture#tex: texture/sampler slot %u/%u, want 5/2",
            r.texture_index, r.sampler_index);
      CHECK(r.pan_ok, "iface_member_texture#tex: panfrost compile failed");
   }

   fprintf(stdout, "iface corpus: static and dynamic dispatch, this pointer, "
                   "member texture offsets\n");
}

/* 类数据成员（cb[this.x][this.y]）、接口数组 + 类成员（this[r.x + 基址]）与
 * 类实例号大于 3（选择下标跨到第二个 vec4）。三条都是 fxc 编出的真实字节码。
 *
 * 判据里的 UBO 替换次数证明 this 的字段解释与动态槽号：成员常量缓冲的载入
 * 只有按 (uCBID, uCBOffset * 16) 换得掉，读错一个字段就换不掉，次数会少。 */
static void
run_iface_member_tests(void)
{
   const struct sm5_corpus_shader *e;
   struct iface_chain r;

   /* 1. iface_member_cb：两个实现各有一个 float4 成员。fxc 编出
    * this[0].yxyy 与 cb[r.y + 0][r.x + 0]，即 this.x 是常量缓冲槽、
    * this.y 是向量偏移。指针数据取 uCBID = 3、uCBOffset = 2（向量），
    * cb3[2] = (1,2,3,4)。第一个函数表（选择 0）返回 2 * v，第二个返回 v。
    *
    * 两个函数体都读常量缓冲，所以两次运行都换掉 4 个载入：选择下标、两个
    * 函数体各自的 this、被选中的那个 cb3[2]。 */
   e = find_shader("iface_member_cb");
   CHECK(e != NULL, "iface_member_cb missing from the corpus");
   if (e) {
      static const struct iface_uniform a[] = {
         {14, 0, {0, 0, 0, 0}},           /* 选择 0：类 A */
         {14, 16, {3, 2, 0, 0}},          /* uCBID = 3、uCBOffset = 2 */
         {3, 32, {0x3f800000, 0x40000000, 0x40400000, 0x40800000}},
      };
      static const struct iface_uniform b[] = {
         {14, 0, {1, 0, 0, 0}},           /* 选择 1：类 B */
         {14, 16, {3, 2, 0, 0}},
         {3, 32, {0x3f800000, 0x40000000, 0x40400000, 0x40800000}},
      };

      run_iface_chain("iface_member_cb#a", e->code, a, 3, &r);
      CHECK(!r.xlate_failed && !r.nir_failed,
            "iface_member_cb#a: chain failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.tgsi_cal == 2 && r.tgsi_uif == 2 && r.tgsi_bgnsub == 2 &&
            r.tgsi_endsub == 2,
            "iface_member_cb#a: TGSI cal/uif/bgnsub/endsub = %u/%u/%u/%u, "
            "want 2/2/2/2", r.tgsi_cal, r.tgsi_uif, r.tgsi_bgnsub,
            r.tgsi_endsub);
      CHECK(r.nir_tex == 0,
            "iface_member_cb#a: %u texture instructions, want 0", r.nir_tex);
      CHECK(iface_matched_pair(&r, 3, 32),
            "iface_member_cb#a: cb3[2] (ubo 3, byte offset 32) was not "
            "replaced: this.x must be uCBID and this.y the vector offset");
      CHECK(r.out_const, "iface_member_cb#a: the output is not a constant");
      if (r.out_const) {
         CHECK(r.out[0] == float_bits(2.0f) && r.out[1] == float_bits(4.0f) &&
               r.out[2] == float_bits(6.0f) && r.out[3] == float_bits(8.0f),
               "iface_member_cb#a: o0 = %08x %08x %08x %08x, want 2/4/6/8",
               r.out[0], r.out[1], r.out[2], r.out[3]);
      }
      CHECK(r.pan_ok, "iface_member_cb#a: panfrost compile failed");

      run_iface_chain("iface_member_cb#b", e->code, b, 3, &r);
      CHECK(iface_matched_pair(&r, 3, 32),
            "iface_member_cb#b: cb3[2] was not replaced");
      CHECK(r.out_const, "iface_member_cb#b: the output is not a constant");
      if (r.out_const) {
         CHECK(r.out[0] == float_bits(1.0f) && r.out[1] == float_bits(2.0f) &&
               r.out[2] == float_bits(3.0f) && r.out[3] == float_bits(4.0f),
               "iface_member_cb#b: o0 = %08x %08x %08x %08x, want 1/2/3/4",
               r.out[0], r.out[1], r.out[2], r.out[3]);
      }
      CHECK(r.pan_ok, "iface_member_cb#b: panfrost compile failed");
   }

   /* 2. iface_array_member：接口数组两个元素，下标取自 cb0[0].x；
    * 函数体里 this[r0.x + 0] 取该实例的指针，类 B 读数据成员
    * cb[this.x][this.y]，类 A 取类成员纹理。实例 0 的指针在 vec4[2]、
    * 实例 1 在 vec4[3]（N = 2）。 */
   e = find_shader("iface_array_member");
   CHECK(e != NULL, "iface_array_member missing from the corpus");
   if (e) {
      /* 选择下标字：实例 0 是 .x、实例 1 是 .y。ga 取 0（第一个函数表，
       * 类 B，读数据成员）；gt 取 1（第二个函数表，类 A，取类成员纹理）。 */
      static const struct iface_uniform cb0[] = {
         {0, 0, {0, 0, 0, 0}},            /* g_i = 0 → 实例 0 */
         {14, 0, {0, 0, 0, 0}},           /* 选择 0：读数据成员 */
         {14, 32, {4, 1, 0, 0}},          /* 实例 0：uCBID = 4、偏移 1 */
         {4, 16, {0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000}},
      };
      static const struct iface_uniform cb1[] = {
         {0, 0, {1, 0, 0, 0}},            /* g_i = 1 → 实例 1 */
         {14, 0, {0, 0, 0, 0}},
         {14, 48, {5, 2, 0, 0}},          /* 实例 1：uCBID = 5、偏移 2 */
         {5, 32, {0x40000000, 0x40000000, 0x40000000, 0x40000000}},
      };
      static const struct iface_uniform tex0[] = {
         {0, 0, {0, 0, 0, 0}},
         {14, 0, {1, 0, 0, 0}},           /* 选择 1：取类成员纹理 */
         {14, 32, {0, 0, 7, 3}},          /* 实例 0：uBaseTex = 7、uBaseSamp = 3 */
      };

      /* g_i = 0、选择 0：this[0] 在 vec4[2]，常量缓冲是 cb4[1]。五个载入被
       * 换掉：g_i、选择、两个函数体各自的 this、数据成员的那次。 */
      run_iface_chain("iface_array_member#cb0", e->code, cb0, 4, &r);
      CHECK(!r.xlate_failed && !r.nir_failed,
            "iface_array_member#cb0: chain failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(iface_matched_pair(&r, 4, 16),
            "iface_array_member#cb0: cb4[1] (ubo 4, byte offset 16) was not "
            "replaced: this[0] must carry uCBID = 4 and uCBOffset = 1");
      CHECK(r.nir_tex == 0,
            "iface_array_member#cb0: %u texture instructions, want 0",
            r.nir_tex);
      CHECK(r.pan_ok, "iface_array_member#cb0: panfrost compile failed");

      /* g_i = 1、选择 0：this[1] 在 vec4[3]，常量缓冲是 cb5[2]。 */
      run_iface_chain("iface_array_member#cb1", e->code, cb1, 4, &r);
      CHECK(iface_matched_pair(&r, 5, 32),
            "iface_array_member#cb1: cb5[2] (ubo 5, byte offset 32) was not "
            "replaced: this[1] must carry uCBID = 5 and uCBOffset = 2");
      CHECK(r.nir_tex == 0,
            "iface_array_member#cb1: %u texture instructions, want 0",
            r.nir_tex);
      CHECK(r.pan_ok, "iface_array_member#cb1: panfrost compile failed");

      /* g_i = 0、选择 1：取类成员纹理，this[0] 的 .z 与 .w 是纹理与采样器槽。
       * 数据成员那一支被折叠掉，所以只换掉 4 个载入。 */
      run_iface_chain("iface_array_member#tex0", e->code, tex0, 3, &r);
      CHECK(r.nir_tex == 1,
            "iface_array_member#tex0: %u texture instructions, want 1",
            r.nir_tex);
      CHECK(r.texture_index == 7 && r.sampler_index == 3,
            "iface_array_member#tex0: texture/sampler slot %u/%u, want 7/3",
            r.texture_index, r.sampler_index);
      CHECK(r.pan_ok, "iface_array_member#tex0: panfrost compile failed");
   }

   /* 3. iface_instance4：六个类实例，两次调用在实例 4 与 5，选择下标是
    * vec4[1] 的 .x 与 .y。选择全 0 → 两个函数体的第一项（(0,1) 与 (0,1)）；
    * 全 1 → 第二项（(1,0) 与 (1,0)）；输出是两者之和加 (0,0,0,1)。 */
   e = find_shader("iface_instance4");
   CHECK(e != NULL, "iface_instance4 missing from the corpus");
   if (e) {
      static const struct iface_uniform zero[] = {
         {14, 16, {0, 0, 0, 0}},
      };
      static const struct iface_uniform one[] = {
         {14, 16, {1, 1, 0, 0}},
      };

      run_iface_chain("iface_instance4#0", e->code, zero, 1, &r);
      CHECK(!r.xlate_failed && !r.nir_failed,
            "iface_instance4#0: chain failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.tgsi_cal == 4 && r.tgsi_uif == 4,
            "iface_instance4#0: TGSI cal/uif = %u/%u, want 4/4 (two calls, "
            "two function tables each)", r.tgsi_cal, r.tgsi_uif);
      CHECK(r.replaced_ubos == 1,
            "iface_instance4#0: replaced %u UBO loads, want 1",
            r.replaced_ubos);
      CHECK(r.out_const, "iface_instance4#0: the output is not a constant");
      if (r.out_const) {
         CHECK(r.out[0] == float_bits(0.0f) && r.out[1] == float_bits(2.0f) &&
               r.out[2] == float_bits(0.0f) && r.out[3] == float_bits(2.0f),
               "iface_instance4#0: o0 = %08x %08x %08x %08x, want 0/2/0/2",
               r.out[0], r.out[1], r.out[2], r.out[3]);
      }
      CHECK(r.pan_ok, "iface_instance4#0: panfrost compile failed");

      run_iface_chain("iface_instance4#1", e->code, one, 1, &r);
      CHECK(r.out_const, "iface_instance4#1: the output is not a constant");
      if (r.out_const) {
         CHECK(r.out[0] == float_bits(2.0f) && r.out[1] == float_bits(0.0f) &&
               r.out[2] == float_bits(0.0f) && r.out[3] == float_bits(2.0f),
               "iface_instance4#1: o0 = %08x %08x %08x %08x, want 2/0/0/2",
               r.out[0], r.out[1], r.out[2], r.out[3]);
      }
      CHECK(r.pan_ok, "iface_instance4#1: panfrost compile failed");
   }

   fprintf(stdout, "iface members: class data member through this, interface "
                   "array with relative this, instance 4 and 5\n");
}

/* 回错边界：手写 token 流。 */
static void
run_iface_reject_tests(void)
{
   static const unsigned table0[] = {0};
   struct iface_prog p;
   struct iface_chain r;

   /* 表内下标越界：表里只有一个函数体，fcall 要第 1 项。 */
   iface_begin(&p);
   iface_dcl_body(&p, 0);
   iface_dcl_table(&p, 0, table0, 1);
   iface_dcl_interface(&p, 0, 1, 1, false, table0, 1);
   iface_dcl_output(&p);
   iface_dcl_temps(&p, 1);
   iface_fcall(&p, 0, 1, 0);
   iface_mov_output(&p, 0);
   iface_ret(&p);
   iface_label(&p, 0);
   iface_body_constant(&p, 0, 0x3f800000, 0x3f800000);
   iface_ret(&p);
   run_iface_chain("iface_fcall_out_of_range", iface_finish(&p), NULL, 0, &r);
   CHECK(r.xlate_failed, "iface_fcall_out_of_range: did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "function index 1") &&
         strstr(r.fail_reason, "out of range"),
         "iface_fcall_out_of_range: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* 未声明的接口。 */
   iface_begin(&p);
   iface_dcl_output(&p);
   iface_dcl_temps(&p, 1);
   iface_fcall(&p, 0, 0, 0);
   iface_ret(&p);
   run_iface_chain("iface_fcall_undeclared", iface_finish(&p), NULL, 0, &r);
   CHECK(r.xlate_failed, "iface_fcall_undeclared: did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "fp0") &&
         strstr(r.fail_reason, "not declared"),
         "iface_fcall_undeclared: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* 接口声明了但没有函数表。 */
   iface_begin(&p);
   iface_dcl_output(&p);
   iface_dcl_temps(&p, 1);
   iface_dcl_interface(&p, 0, 1, 0, false, NULL, 0);
   iface_fcall(&p, 0, 0, 0);
   iface_ret(&p);
   run_iface_chain("iface_no_table", iface_finish(&p), NULL, 0, &r);
   CHECK(r.xlate_failed, "iface_no_table: did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "no function table"),
         "iface_no_table: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* 函数体号重复。 */
   iface_begin(&p);
   iface_dcl_body(&p, 0);
   iface_dcl_body(&p, 0);
   iface_dcl_output(&p);
   iface_ret(&p);
   run_iface_chain("iface_duplicate_body", iface_finish(&p), NULL, 0, &r);
   CHECK(r.xlate_failed, "iface_duplicate_body: did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "function body 0") &&
         strstr(r.fail_reason, "more than once"),
         "iface_duplicate_body: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* this[1] 越界：接口只有一个类实例。 */
   iface_begin(&p);
   iface_dcl_output(&p);
   iface_dcl_temps(&p, 1);
   iface_dcl_interface(&p, 0, 1, 1, false, table0, 1);
   iface_this_mov(&p, 0, 1);
   iface_mov_output(&p, 0);
   iface_ret(&p);
   run_iface_chain("iface_this_out_of_range", iface_finish(&p), NULL, 0, &r);
   CHECK(r.xlate_failed, "iface_this_out_of_range: did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "this[1]") &&
         strstr(r.fail_reason, "out of range"),
         "iface_this_out_of_range: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* 动态数组下标加单张函数表的正例：选择 0 时调用唯一的函数体。 */
   iface_begin(&p);
   iface_dcl_body(&p, 0);
   iface_dcl_table(&p, 0, table0, 1);
   iface_dcl_interface(&p, 0, 4, 1, true, table0, 1);
   iface_dcl_output(&p);
   iface_dcl_temps(&p, 2);
   iface_fcall_relative(&p, 0, 0, 0);
   iface_mov_output(&p, 0);
   iface_ret(&p);
   iface_label(&p, 0);
   iface_body_constant(&p, 0, 0x3f000000, 0x3f400000);
   iface_ret(&p);
   {
      static const struct iface_uniform sel[] = {
         {14, 0, {0, 0, 0, 0}},
      };
      run_iface_chain("iface_fcall_relative", iface_finish(&p), sel, 1, &r);
      CHECK(!r.xlate_failed && !r.nir_failed,
            "iface_fcall_relative: chain failed (%s)",
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.tgsi_cal == 1 && r.tgsi_uif == 1,
            "iface_fcall_relative: TGSI cal/uif = %u/%u, want 1/1",
            r.tgsi_cal, r.tgsi_uif);
      CHECK(r.out_const, "iface_fcall_relative: the output is not a constant");
      if (r.out_const) {
         CHECK(r.out[0] == float_bits(0.5f) && r.out[1] == float_bits(0.75f),
               "iface_fcall_relative: o0.xy = %08x %08x, want 0.5/0.75",
               r.out[0], r.out[1]);
      }
   }

   /* 函数表列出了没有 dcl_function_body 的函数体。 */
   iface_begin(&p);
   {
      static const unsigned missing[] = {5};

      iface_dcl_table(&p, 0, missing, 1);
   }
   iface_dcl_output(&p);
   iface_ret(&p);
   run_iface_chain("iface_table_undeclared_body", iface_finish(&p), NULL, 0, &r);
   CHECK(r.xlate_failed, "iface_table_undeclared_body: did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "function table 0") &&
         strstr(r.fail_reason, "function body 5") &&
         strstr(r.fail_reason, "not declared"),
         "iface_table_undeclared_body: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* 函数体声明了、函数表也列了，但没有 label。 */
   iface_begin(&p);
   iface_dcl_body(&p, 0);
   iface_dcl_table(&p, 0, table0, 1);
   iface_dcl_interface(&p, 0, 1, 1, false, table0, 1);
   iface_dcl_output(&p);
   iface_dcl_temps(&p, 1);
   iface_fcall(&p, 0, 0, 0);
   iface_mov_output(&p, 0);
   iface_ret(&p);
   run_iface_chain("iface_body_without_label", iface_finish(&p), NULL, 0, &r);
   CHECK(r.xlate_failed, "iface_body_without_label: did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "fcall site 0") &&
         strstr(r.fail_reason, "function table 0") &&
         strstr(r.fail_reason, "function body 0") &&
         strstr(r.fail_reason, "no label"),
         "iface_body_without_label: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* fcall 的数组下标超出这个接口的数组长度（总数够也不行：fp0[5] 在总数为
    * 8 的着色器里会读到别的接口的实例）。 */
   iface_begin(&p);
   iface_dcl_body(&p, 0);
   iface_dcl_table(&p, 0, table0, 1);
   iface_dcl_interface(&p, 0, 2, 1, false, table0, 1);
   iface_dcl_output(&p);
   iface_dcl_temps(&p, 1);
   iface_fcall(&p, 0, 0, 5);
   iface_mov_output(&p, 0);
   iface_ret(&p);
   iface_label(&p, 0);
   iface_body_constant(&p, 0, 0x3f800000, 0x3f800000);
   iface_ret(&p);
   run_iface_chain("iface_call_array_index", iface_finish(&p), NULL, 0, &r);
   CHECK(r.xlate_failed, "iface_call_array_index: did not fail");
   CHECK(r.fail_reason && strstr(r.fail_reason, "interface 0") &&
         strstr(r.fail_reason, "2 class instances") &&
         strstr(r.fail_reason, "index 5"),
         "iface_call_array_index: reason \"%s\"",
         r.fail_reason ? r.fail_reason : "?");

   /* dcl_interface 的 TableLength 与列出的函数表个数不一致：解析层回错。 */
   {
      struct Shader_parser parser;
      struct Shader_opcode opcode;
      const char *err;

      iface_begin(&p);
      iface_put(&p, test_insn_token(DX11_SM5_OPCODE_DCL_INTERFACE, 5));
      iface_put(&p, 0);                /* 接口号 */
      iface_put(&p, 2);                /* 期望的函数表长度 */
      iface_put(&p, ENCODE_D3D11_SB_INTERFACE_TABLE_LENGTH(2) |
                    ENCODE_D3D11_SB_INTERFACE_ARRAY_LENGTH(1));
      iface_put(&p, 0);                /* 只列一张表 */
      Shader_parse_init(&parser, iface_finish(&p));
      CHECK(Shader_parse_opcode(&parser, &opcode),
            "iface_bad_table_length: parser returned false");
      err = Shader_parse_error(&parser);
      CHECK(strstr(err, "declares TableLength 2") &&
            strstr(err, "lists 1 function tables"),
            "iface_bad_table_length: reason \"%s\"", err);
      Shader_opcode_free(&opcode);
   }

   /* SAMPLE_POS / SAMPLE_INFO 的采样视图带相对下标：tgsi_to_nir 把采样数查询
    * 落成带 texture_offset 的 texture_samples（panfrost 按动态槽号读逐槽表），
    * 不再回错。 */
   {
      static const char *const names[2] = {
         "iface_sample_pos_indirect", "iface_sample_info_indirect",
      };
      static const enum tgsi_opcode ops[2] = {
         TGSI_OPCODE_SAMPLE_POS, TGSI_OPCODE_SAMPLE_INFO,
      };

      for (unsigned k = 0; k < 2; k++) {
         struct ureg_program *ureg = ureg_create(MESA_SHADER_FRAGMENT);
         struct ureg_dst addr = ureg_DECL_temporary(ureg);
         struct ureg_dst dst = ureg_DECL_temporary(ureg);
         /* 多重采样视图：非多重采样视图的采样数在翻译时就是 1，不发查询。 */
         struct ureg_src sview = ureg_DECL_sampler_view(
            ureg, 0, TGSI_TEXTURE_2D_MSAA, TGSI_RETURN_TYPE_FLOAT,
            TGSI_RETURN_TYPE_FLOAT, TGSI_RETURN_TYPE_FLOAT,
            TGSI_RETURN_TYPE_FLOAT);
         struct ureg_src srcs[2];
         nir_shader *nir;
         const char *why;

         /* 下标取自常量缓冲：常量下标会被 tgsi_to_nir 的收尾优化折成固定槽，
          * 落不成 texture_offset。 */
         ureg_MOV(ureg, addr, ureg_DECL_constant(ureg, 0));
         srcs[0] = ureg_src_indirect(sview,
                                     ureg_scalar(ureg_src(addr), TGSI_SWIZZLE_X));
         srcs[1] = ureg_imm1u(ureg, 0);
         ureg_insn(ureg, ops[k], &dst, 1, srcs, 2, 0);
         /* 结果写到输出，否则收尾优化把没用的查询删掉。 */
         ureg_MOV(ureg, ureg_DECL_output(ureg, TGSI_SEMANTIC_COLOR, 0),
                  ureg_src(dst));
         ureg_END(ureg);

         nir = tess_tgsi_to_nir(ureg);
         why = tgsi_to_nir_last_error();
         CHECK(nir != NULL, "%s: tgsi_to_nir failed: %s", names[k],
               why ? why : "(null)");
         if (!nir)
            continue;

         unsigned samples_with_offset = 0;
         nir_foreach_function_impl(impl, nir) {
            nir_foreach_block(block, impl) {
               nir_foreach_instr(instr, block) {
                  if (instr->type != nir_instr_type_tex)
                     continue;
                  nir_tex_instr *tex = nir_instr_as_tex(instr);
                  if (tex->op == nir_texop_texture_samples &&
                      nir_tex_instr_src_index(tex,
                                              nir_tex_src_texture_offset) >= 0)
                     samples_with_offset++;
               }
            }
         }
         CHECK(samples_with_offset == 1,
               "%s: %u texture_samples with a texture offset, want 1",
               names[k], samples_with_offset);
         ralloc_free(nir);
      }
   }

   fprintf(stdout, "iface rejects: function index, undeclared interface, no "
                   "function table, duplicate body, this out of range, "
                   "undeclared/unlabeled body, array index, TableLength; "
                   "SAMPLE_POS/SAMPLE_INFO indirect accepted\n");
}

/* 槽 14 的 DDI 装填。这里直接调 ShaderIfaceCbPack（纯函数，
 * 声明在 ShaderIfaceCb.h），核布局的每个字段与三类原因的文本。翻译一侧的用例
 * 在 run_iface_corpus_tests；两者合起来覆盖"DDI 给的数据 → 槽 14 → NIR 读到"。
 *
 * 输入按 D3D11DDIARG_POINTERDATA 的位宽取 0 与上界：uCBID 4 位取 15、
 * uCBOffset 12 位取 4080（对齐）与 0x0FF7（不对齐）、uBaseTex 7 位取 127、
 * uBaseSamp 4 位取 15；类实例数取 0、1、N、N+1。上界的来历是 WDK 头的位域
 * （rk3588gpu-win/docs/d3d11/sm5/interfaces/design.md 的"绑定"一节）。 */
static void
run_iface_ddi_tests(void)
{
   /* N=2048 时 2N 个 vec4 是 64 KiB；放静态区，不占栈。 */
   static uint32_t words[8 * 2048];
   static D3D11DDIARG_POINTERDATA pd_big[2049];
   static UINT sel_big[2049];
   char reason[SHADER_IFACE_CB_REASON_MAX];
   D3D11DDIARG_POINTERDATA pd[3];
   UINT sel[3];
   unsigned mask;

   /* N=1、四个字段全 0：选择下标 0、指针数据全 0。 */
   memset(pd, 0, sizeof pd);
   sel[0] = 0;
   mask = ShaderIfaceCbPack(1, 1, sel, pd, words, reason, sizeof reason);
   CHECK(mask == 0 && reason[0] == '\0', "iface_ddi zero: mask=%u reason=%s",
         mask, reason);
   CHECK(words[0] == 0, "iface_ddi zero: selection word %u", words[0]);
   CHECK(words[4] == 0 && words[5] == 0 && words[6] == 0 && words[7] == 0,
         "iface_ddi zero: this = %u/%u/%u/%u", words[4], words[5], words[6],
         words[7]);

   /* N=1、四个字段取上界：uCBID=15 落在应用槽 0..13 之外，uCBOffset=4080
    * 对齐到第 255 个向量。.y/.z/.w 必须依次是 255/127/15，互换会失败。 */
   memset(pd, 0, sizeof pd);
   pd[0].uCBID = 15;
   pd[0].uCBOffset = 4080;
   pd[0].uBaseTex = 127;
   pd[0].uBaseSamp = 15;
   sel[0] = 1;
   mask = ShaderIfaceCbPack(1, 1, sel, pd, words, reason, sizeof reason);
   CHECK(mask == SHADER_IFACE_CB_CBID_OUT_OF_RANGE,
         "iface_ddi max: mask=%u reason=%s", mask, reason);
   CHECK(words[0] == 1, "iface_ddi max: selection word %u", words[0]);
   CHECK(words[4] == 15 && words[5] == 255 && words[6] == 127 &&
         words[7] == 15, "iface_ddi max: this = %u/%u/%u/%u", words[4],
         words[5], words[6], words[7]);
   CHECK(strstr(reason, "uCBID=15") && strstr(reason, "0..13") &&
         strstr(reason, "class instance 0"),
         "iface_ddi max: reason %s", reason);

   /* 不对齐的 uCBOffset：0x0FF7 = 4087 字节，截断到第 255 个向量。 */
   memset(pd, 0, sizeof pd);
   pd[0].uCBOffset = 0x0FF7;
   mask = ShaderIfaceCbPack(1, 1, sel, pd, words, reason, sizeof reason);
   CHECK(mask == SHADER_IFACE_CB_OFFSET_UNALIGNED,
         "iface_ddi unaligned: mask=%u reason=%s", mask, reason);
   CHECK(words[5] == 255, "iface_ddi unaligned: vector %u", words[5]);
   CHECK(strstr(reason, "uCBOffset=4087") &&
         strstr(reason, "not a multiple of 16") &&
         strstr(reason, "truncating to vector 255"),
         "iface_ddi unaligned: reason %s", reason);

   /* 两个异常同时出现：原因按发生顺序串起来。 */
   pd[0].uCBID = 14;
   mask = ShaderIfaceCbPack(1, 1, sel, pd, words, reason, sizeof reason);
   CHECK(mask == (SHADER_IFACE_CB_OFFSET_UNALIGNED |
                  SHADER_IFACE_CB_CBID_OUT_OF_RANGE),
         "iface_ddi two: mask=%u reason=%s", mask, reason);
   CHECK(strstr(reason, "; ") && strstr(reason, "uCBID=14") &&
         strstr(reason, "uCBOffset=4087"),
         "iface_ddi two: reason %s", reason);

   /* 类实例数 0：缓冲全 0，没有原因。 */
   memset(pd, 0, sizeof pd);
   pd[0].uCBID = 9;
   mask = ShaderIfaceCbPack(1, 0, NULL, NULL, words, reason, sizeof reason);
   CHECK(mask == 0 && reason[0] == '\0', "iface_ddi n=0: mask=%u reason=%s",
         mask, reason);
   CHECK(words[0] == 0 && words[4] == 0 && words[5] == 0 && words[6] == 0 &&
         words[7] == 0, "iface_ddi n=0: words not cleared");

   /* N=2、两个实例：选择下标是 words[0]、words[1]，this 在 vec4[2]、vec4[3]。 */
   memset(pd, 0, sizeof pd);
   pd[0].uCBID = 1; pd[0].uCBOffset = 16; pd[0].uBaseTex = 2; pd[0].uBaseSamp = 3;
   pd[1].uCBID = 4; pd[1].uCBOffset = 32; pd[1].uBaseTex = 5; pd[1].uBaseSamp = 6;
   sel[0] = 0; sel[1] = 1;
   mask = ShaderIfaceCbPack(2, 2, sel, pd, words, reason, sizeof reason);
   CHECK(mask == 0, "iface_ddi n2: mask=%u reason=%s", mask, reason);
   CHECK(words[0] == 0 && words[1] == 1,
         "iface_ddi n2: selection %u/%u", words[0], words[1]);
   CHECK(words[8] == 1 && words[9] == 1 && words[10] == 2 && words[11] == 3,
         "iface_ddi n2: this[0] = %u/%u/%u/%u", words[8], words[9], words[10],
         words[11]);
   CHECK(words[12] == 4 && words[13] == 2 && words[14] == 5 && words[15] == 6,
         "iface_ddi n2: this[1] = %u/%u/%u/%u", words[12], words[13],
         words[14], words[15]);

   /* N=2、类实例数 N+1：只写前 2 个，第 3 个的选择字保持 0（它不属于布局，
    * 写进去会落进 vec4[0] 的第三个分量），原因写收到的个数与声明的个数。 */
   pd[2].uCBID = 10; pd[2].uCBOffset = 160;
   pd[2].uBaseTex = 11; pd[2].uBaseSamp = 12;
   sel[2] = 5;
   mask = ShaderIfaceCbPack(2, 3, sel, pd, words, reason, sizeof reason);
   CHECK(mask == SHADER_IFACE_CB_INSTANCES_CLAMPED,
         "iface_ddi n+1: mask=%u reason=%s", mask, reason);
   CHECK(words[2] == 0, "iface_ddi n+1: selection word 2 = %u", words[2]);
   CHECK(words[8] == 1 && words[12] == 4,
         "iface_ddi n+1: existing this overwritten");
   CHECK(strstr(reason, "class instances=3") &&
         strstr(reason, "exceed the 2 declared by the shader") &&
         strstr(reason, "only the first 2"),
         "iface_ddi n+1: reason %s", reason);

   /* N=2048（类实例上限）：实例 0 的选择字与 this 在末尾，只有一个实例时
    * 最后一个 vec4（实例 2047 的 this）全 0。 */
   memset(pd, 0, sizeof pd);
   pd[0].uCBID = 2; pd[0].uCBOffset = 48; pd[0].uBaseTex = 4; pd[0].uBaseSamp = 5;
   sel[0] = 7;
   mask = ShaderIfaceCbPack(2048, 1, sel, pd, words, reason, sizeof reason);
   CHECK(mask == 0, "iface_ddi n2048: mask=%u reason=%s", mask, reason);
   CHECK(words[0] == 7, "iface_ddi n2048: selection %u", words[0]);
   CHECK(words[8192] == 2 && words[8193] == 3 && words[8194] == 4 &&
         words[8195] == 5, "iface_ddi n2048: this[0] = %u/%u/%u/%u",
         words[8192], words[8193], words[8194], words[8195]);
   CHECK(words[16380] == 0 && words[16381] == 0 && words[16382] == 0 &&
         words[16383] == 0, "iface_ddi n2048: last vec4 not all zero");

   /* N=2048、类实例数 2048：最后一个实例的选择字在 words[2047]，它的 this 在
    * vec4[4095]（缓冲的最后 16 字节）。 */
   memset(pd_big, 0, sizeof pd_big);
   memset(sel_big, 0, sizeof sel_big);
   for (unsigned i = 0; i < 2048; i++)
      sel_big[i] = i;
   pd_big[0].uCBID = 5; pd_big[0].uCBOffset = 16;
   pd_big[2047].uCBID = 1; pd_big[2047].uCBOffset = 32;
   pd_big[2047].uBaseTex = 2; pd_big[2047].uBaseSamp = 3;
   mask = ShaderIfaceCbPack(2048, 2048, sel_big, pd_big, words, reason,
                            sizeof reason);
   CHECK(mask == 0, "iface_ddi n2048 fill: mask=%u reason=%s", mask, reason);
   CHECK(words[2047] == 2047, "iface_ddi n2048 fill: selection[2047] = %u",
         words[2047]);
   CHECK(words[16380] == 1 && words[16381] == 2 && words[16382] == 2 &&
         words[16383] == 3, "iface_ddi n2048 fill: this[2047] = %u/%u/%u/%u",
         words[16380], words[16381], words[16382], words[16383]);

   /* N=2048、类实例数 2049（N+1）：只写前 2048 个；第 2049 个的选择字保持 0
    * （words[2048] 不属于布局），实例 0 的指针数据（words[8192]）不变。 */
   sel_big[2048] = 9;
   mask = ShaderIfaceCbPack(2048, 2049, sel_big, pd_big, words, reason,
                            sizeof reason);
   CHECK(mask == SHADER_IFACE_CB_INSTANCES_CLAMPED,
         "iface_ddi n2048+1: mask=%u reason=%s", mask, reason);
   CHECK(words[2048] == 0, "iface_ddi n2048+1: word 2048 = %u", words[2048]);
   CHECK(words[8192] == 5, "iface_ddi n2048+1: vec4[2048].x = %u", words[8192]);
   CHECK(strstr(reason, "class instances=2049") &&
         strstr(reason, "exceed the 2048 declared by the shader") &&
         strstr(reason, "only the first 2048"),
         "iface_ddi n2048+1: reason %s", reason);

   fprintf(stdout, "iface ddi: N 1/2/2048, instances 0/1/N/N+1, field maxima, "
                   "three reason texts\n");
}

/* 调用点按 fcall 计：接口有 8 张函数表时，600 条 fcall 是 600 个调用点（改前
 * 按 fcall 数 × 函数表数记成 4800 条，超过 4096 回错）；4097 条 fcall 超过
 * SDK 的 D3D11_SHADER_MAX_INTERFACE_CALL_SITES，回错写 fcall 序号与函数表个数。
 * 程序比 iface_prog 的定长缓冲长，这里用自己的缓冲。 */
#define IFACE_CALL_TEST_DWORDS 24576

static unsigned iface_call_code[IFACE_CALL_TEST_DWORDS];

static const unsigned *
gen_iface_many_calls(unsigned num_tables, unsigned num_fcalls)
{
   unsigned n = 0;

#define PUT(v) do { if (n < IFACE_CALL_TEST_DWORDS) iface_call_code[n++] = (v); } while (0)
   PUT(ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(D3D10_SB_PIXEL_SHADER,
                                                       5, 0));
   PUT(0);
   PUT(test_insn_token(DX11_SM5_OPCODE_DCL_FUNCTION_BODY, 2));
   PUT(0);
   for (unsigned t = 0; t < num_tables; t++) {
      PUT(test_insn_token(DX11_SM5_OPCODE_DCL_FUNCTION_TABLE, 4));
      PUT(t);
      PUT(1);
      PUT(0);
   }
   PUT(test_insn_token(DX11_SM5_OPCODE_DCL_INTERFACE, 4 + num_tables) |
       ENCODE_D3D11_SB_INTERFACE_INDEXED_BIT(0));
   PUT(0);
   PUT(num_tables);
   PUT(ENCODE_D3D11_SB_INTERFACE_TABLE_LENGTH(num_tables) |
       ENCODE_D3D11_SB_INTERFACE_ARRAY_LENGTH(1));
   for (unsigned t = 0; t < num_tables; t++)
      PUT(t);
   for (unsigned c = 0; c < num_fcalls; c++) {
      PUT(test_insn_token(DX11_SM5_OPCODE_INTERFACE_CALL, 5));
      PUT(0);
      PUT(interface_operand_token());
      PUT(0);
      PUT(0);
   }
   PUT(test_insn_token(D3D10_SB_OPCODE_RET, 1));
   PUT(test_insn_token(D3D10_SB_OPCODE_LABEL, 3));
   PUT(test_dst_plain(D3D10_SB_OPERAND_TYPE_LABEL, D3D10_SB_OPERAND_0_COMPONENT));
   PUT(0);
   PUT(test_insn_token(D3D10_SB_OPCODE_RET, 1));
#undef PUT
   CHECK(n < IFACE_CALL_TEST_DWORDS, "interface call-site program is too long");
   iface_call_code[1] = n;
   return iface_call_code;
}

static void
run_iface_call_site_tests(void)
{
   const struct tgsi_token *tokens;
   const char *reason;

   tokens = test_translate(gen_iface_many_calls(8, 600), NULL, NULL);
   CHECK(tokens != NULL, "iface_600_calls_8_tables: translation failed (%s)",
         dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
   fprintf(stdout, "iface_600_calls_8_tables: translated=%u\n", tokens != NULL);
   if (tokens)
      FREE((void *)tokens);

   tokens = test_translate(gen_iface_many_calls(1, 4097), NULL, NULL);
   reason = dx10_shader_fatal_reason();
   CHECK(tokens == NULL, "iface_4097_calls: translation did not fail");
   CHECK(reason && strstr(reason, "fcall 4096 on interface 0 (1 function tables)") &&
         strstr(reason, "more than 4096 interface call sites"),
         "iface_4097_calls: reason \"%s\"", reason ? reason : "?");
   fprintf(stdout, "reject iface_4097_calls: %s\n", reason ? reason : "?");
   if (tokens)
      FREE((void *)tokens);
}

/* -------------------------------------------------------------------------
 * 接口成员纹理上的 gather4。
 *
 * 成员纹理在字节码里没有 dcl_resource，目标与返回类型由翻译资源操作数时按
 * 指令的两个扩展记号（资源维度、返回类型）登记。gather4 的翻译若在翻译源
 * 操作数之前取资源类型，此刻槽上还是 0（TGSI_TEXTURE_BUFFER），gather4_c 与
 * gather4_po 都会以 "texture target 0 ... is not supported" 失败。两条用例用
 * 手写 token 流，资源操作数是 t0[rN.x + 0]。
 *
 * gather4_c 核翻译成功、采样视图声明的目标是 2D、比较一条的指令目标是
 * SHADOW2D，tgsi_to_nir 之后有一条 is_shadow 的 tg4。
 * gather4_po 核翻译成功、TexOffsets 一项来自临时寄存器，写它的 IBFE 取低
 * 6 位。
 * ------------------------------------------------------------------------- */

/* 资源操作数 t0[r<rel>.x + 0]：一维相对下标，相对寄存器是"取一个分量"的
 * 4 分量临时寄存器。只有相对下标时解析器把基址记 0。 */
static void
sp_src_resource_relative(struct sample_prog *p, unsigned rel_temp)
{
   sp_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_RESOURCE) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                D3D10_SB_OPERAND_0_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_RELATIVE));
   sp_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
             ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                D3D10_SB_OPERAND_4_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
             ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(
                D3D10_SB_4_COMPONENT_X) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   sp_put(p, rel_temp);
}

/* 采样指令的两个扩展记号：资源维度与四个分量的返回类型。第一个记号的
 * [31] 置位表示后面还有一个（WDK 头的 D3D10_SB_OPERAND_DOUBLE_EXTENDED）。 */
static void
sp_i_ext_resource(struct sample_prog *p, unsigned dimension)
{
   p->code[p->ins] |= ENCODE_D3D10_SB_OPCODE_EXTENDED(1);
   sp_put(p, ENCODE_D3D10_SB_EXTENDED_OPCODE_TYPE(
                D3D11_SB_EXTENDED_OPCODE_RESOURCE_DIM) |
             ENCODE_D3D10_SB_OPERAND_DOUBLE_EXTENDED(1) |
             ENCODE_D3D11_SB_EXTENDED_RESOURCE_DIMENSION(dimension));
   sp_put(p, ENCODE_D3D10_SB_EXTENDED_OPCODE_TYPE(
                D3D11_SB_EXTENDED_OPCODE_RESOURCE_RETURN_TYPE) |
             ENCODE_D3D11_SB_EXTENDED_RESOURCE_RETURN_TYPE(
                D3D10_SB_RETURN_TYPE_FLOAT, 0) |
             ENCODE_D3D11_SB_EXTENDED_RESOURCE_RETURN_TYPE(
                D3D10_SB_RETURN_TYPE_FLOAT, 1) |
             ENCODE_D3D11_SB_EXTENDED_RESOURCE_RETURN_TYPE(
                D3D10_SB_RETURN_TYPE_FLOAT, 2) |
             ENCODE_D3D11_SB_EXTENDED_RESOURCE_RETURN_TYPE(
                D3D10_SB_RETURN_TYPE_FLOAT, 3));
}

static void
run_iface_gather_tests(void)
{
   struct sample_prog p;
   const struct tgsi_token *tokens;
   struct tgsi_parse_context ctx;
   const char *reason;
   unsigned views, view_target, sample_c, inst_target;
   unsigned gather_target, num_offsets;
   unsigned offset_file, offset_index;
   unsigned ibfe_index = ~0u, ibfe_width = ~0u;
   unsigned tg4, tg4_shadow;
   nir_shader *nir;

   /* gather4_c r0, v0, t0[r1.x + 0], s0, l(0.5)：2D 成员纹理，四个分量的
    * 返回类型都是 float。改前翻译回错，原因含 "texture target 0"。 */
   p.n = 0;
   sp_put(&p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                D3D10_SB_PIXEL_SHADER, 5, 0));
   sp_put(&p, 0);
   sp_dcl_input_ps(&p, 0, D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_dcl_sampler(&p, true);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 2);

   sp_i_begin(&p, DX11_SM5_OPCODE_GATHER4_C);
   sp_i_ext_resource(&p, D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D);
   sp_dst(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_src(&p, D3D10_SB_OPERAND_TYPE_INPUT, 0,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y,
          D3D10_SB_4_COMPONENT_Z, D3D10_SB_4_COMPONENT_W);
   sp_src_resource_relative(&p, 1);
   sp_src(&p, D3D10_SB_OPERAND_TYPE_SAMPLER, 0,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y,
          D3D10_SB_4_COMPONENT_Z, D3D10_SB_4_COMPONENT_W);
   sp_imm1(&p, 0x3f000000u);
   sp_i_end(&p);

   sp_i_begin(&p, D3D10_SB_OPCODE_MOV);
   sp_dst(&p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_src(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y,
          D3D10_SB_4_COMPONENT_Z, D3D10_SB_4_COMPONENT_W);
   sp_i_end(&p);
   sp_finish(&p);

   views = view_target = sample_c = 0;
   inst_target = ~0u;
   tokens = test_translate(p.code, NULL, NULL);
   reason = dx10_shader_fatal_reason();
   CHECK(tokens != NULL, "iface_gather4_c: translation failed (%s)",
         reason ? reason : "?");
   if (tokens && tgsi_parse_init(&ctx, tokens) == TGSI_PARSE_OK) {
      while (!tgsi_parse_end_of_tokens(&ctx)) {
         tgsi_parse_token(&ctx);
         if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_DECLARATION) {
            const struct tgsi_full_declaration *d =
               &ctx.FullToken.FullDeclaration;

            if (d->Declaration.File == TGSI_FILE_SAMPLER_VIEW) {
               views++;
               view_target = d->SamplerView.Resource;
            }
            continue;
         }
         if (ctx.FullToken.Token.Type != TGSI_TOKEN_TYPE_INSTRUCTION)
            continue;
         if (ctx.FullToken.FullInstruction.Instruction.Opcode ==
             TGSI_OPCODE_SAMPLE_C) {
            sample_c++;
            inst_target = ctx.FullToken.FullInstruction.Texture.Texture;
         }
      }
      tgsi_parse_free(&ctx);
   }
   CHECK(views == 1 && view_target == TGSI_TEXTURE_2D,
         "iface_gather4_c: %u sampler views, target %u, want 1/target 2",
         views, view_target);
   CHECK(sample_c == 1 && inst_target == TGSI_TEXTURE_SHADOW2D,
         "iface_gather4_c: %u SAMPLE_C, instruction target %u, want "
         "1/SHADOW2D", sample_c, inst_target);

   tg4 = tg4_shadow = 0;
   if (tokens) {
      nir = tgsi_to_nir(tokens, &g_screen, false);
      FREE((void *)tokens);
      CHECK(nir != NULL, "iface_gather4_c: tgsi_to_nir failed (%s)",
            tgsi_to_nir_last_error() ? tgsi_to_nir_last_error() : "?");
      if (nir) {
         nir_foreach_block(block, nir_shader_get_entrypoint(nir)) {
            nir_foreach_instr(instr, block) {
               nir_tex_instr *tex;

               if (instr->type != nir_instr_type_tex)
                  continue;
               tex = nir_instr_as_tex(instr);
               if (tex->op != nir_texop_tg4)
                  continue;
               tg4++;
               if (tex->is_shadow)
                  tg4_shadow++;
            }
         }
         CHECK(tg4 == 1 && tg4_shadow == 1,
               "iface_gather4_c: %u tg4, %u shadow, want 1/1", tg4,
               tg4_shadow);
         ralloc_free(nir);
      }
   }
   fprintf(stdout, "iface_gather4_c: views=%u target=%u sample_c=%u "
                   "instr_target=%u tg4=%u shadow=%u\n",
           views, view_target, sample_c, inst_target, tg4, tg4_shadow);

   /* gather4_po r0, v0, r1.xyxx, t0[r2.x + 0], s0：偏移来自临时寄存器，
    * 先用 mov r1.xy, v1.xy 把偏移搬进 r1。 */
   p.n = 0;
   sp_put(&p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                D3D10_SB_PIXEL_SHADER, 5, 0));
   sp_put(&p, 0);
   sp_dcl_input_ps(&p, 0, D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_dcl_input_ps(&p, 1, D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_dcl_sampler(&p, false);
   sp_dcl_output(&p, 0);
   sp_dcl_temps(&p, 3);

   sp_i_begin(&p, D3D10_SB_OPCODE_MOV);
   sp_dst(&p, D3D10_SB_OPERAND_TYPE_TEMP, 1,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_X |
          D3D10_SB_OPERAND_4_COMPONENT_MASK_Y);
   sp_src(&p, D3D10_SB_OPERAND_TYPE_INPUT, 1,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X);
   sp_i_end(&p);

   sp_i_begin(&p, DX11_SM5_OPCODE_GATHER4_PO);
   sp_i_ext_resource(&p, D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D);
   sp_dst(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_src(&p, D3D10_SB_OPERAND_TYPE_INPUT, 0,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y,
          D3D10_SB_4_COMPONENT_Z, D3D10_SB_4_COMPONENT_W);
   sp_src(&p, D3D10_SB_OPERAND_TYPE_TEMP, 1,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X);
   sp_src_resource_relative(&p, 2);
   sp_src(&p, D3D10_SB_OPERAND_TYPE_SAMPLER, 0,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y,
          D3D10_SB_4_COMPONENT_Z, D3D10_SB_4_COMPONENT_W);
   sp_i_end(&p);

   sp_i_begin(&p, D3D10_SB_OPCODE_MOV);
   sp_dst(&p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_src(&p, D3D10_SB_OPERAND_TYPE_TEMP, 0,
          D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y,
          D3D10_SB_4_COMPONENT_Z, D3D10_SB_4_COMPONENT_W);
   sp_i_end(&p);
   sp_finish(&p);

   gather_target = ~0u;
   num_offsets = 0;
   offset_file = ~0u;
   offset_index = 0;
   views = view_target = 0;
   tokens = test_translate(p.code, NULL, NULL);
   reason = dx10_shader_fatal_reason();
   CHECK(tokens != NULL, "iface_gather4_po: translation failed (%s)",
         reason ? reason : "?");
   if (tokens && tgsi_parse_init(&ctx, tokens) == TGSI_PARSE_OK) {
      unsigned imm[32][4], nimm = 0;

      while (!tgsi_parse_end_of_tokens(&ctx)) {
         tgsi_parse_token(&ctx);
         if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_IMMEDIATE) {
            if (nimm < ARRAY_SIZE(imm)) {
               for (unsigned i = 0; i < 4; i++)
                  imm[nimm][i] = ctx.FullToken.FullImmediate.u[i].Uint;
            }
            nimm++;
            continue;
         }
         if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_DECLARATION) {
            const struct tgsi_full_declaration *d =
               &ctx.FullToken.FullDeclaration;

            if (d->Declaration.File == TGSI_FILE_SAMPLER_VIEW) {
               views++;
               view_target = d->SamplerView.Resource;
            }
            continue;
         }
         if (ctx.FullToken.Token.Type != TGSI_TOKEN_TYPE_INSTRUCTION)
            continue;
         const struct tgsi_full_instruction *in =
            &ctx.FullToken.FullInstruction;

         /* 偏移只取低 6 位：IBFE(offset, 0, 6)。记下目的寄存器与宽度取值。 */
         if (in->Instruction.Opcode == TGSI_OPCODE_IBFE &&
             in->Dst[0].Register.File == TGSI_FILE_TEMPORARY &&
             in->Src[2].Register.File == TGSI_FILE_IMMEDIATE &&
             (unsigned)in->Src[2].Register.Index < nimm &&
             (unsigned)in->Src[2].Register.Index < ARRAY_SIZE(imm)) {
            ibfe_index = (unsigned)in->Dst[0].Register.Index;
            ibfe_width = imm[in->Src[2].Register.Index]
                            [in->Src[2].Register.SwizzleX];
         }
         if (in->Instruction.Opcode == TGSI_OPCODE_GATHER4) {
            gather_target = in->Texture.Texture;
            num_offsets = in->Texture.NumOffsets;
            if (num_offsets >= 1) {
               offset_file = in->TexOffsets[0].File;
               offset_index = (unsigned)in->TexOffsets[0].Index;
            }
         }
      }
      tgsi_parse_free(&ctx);
   }
   /* 非比较形式的取数目标由采样视图声明给，指令目标仍是 UNKNOWN（与 4.x 的
    * 取数同一约定）。 */
   CHECK(views == 1 && view_target == TGSI_TEXTURE_2D &&
         gather_target == TGSI_TEXTURE_UNKNOWN && num_offsets == 1,
         "iface_gather4_po: %u sampler views, target %u, GATHER4 target %u "
         "with %u offsets, want 1/target 2/UNKNOWN/1", views, view_target,
         gather_target, num_offsets);
   CHECK(offset_file == TGSI_FILE_TEMPORARY && ibfe_index == offset_index,
         "iface_gather4_po: offset file %u, IBFE dest %u, offset index %u, "
         "want a temporary written by the IBFE", offset_file, ibfe_index,
         offset_index);
   CHECK(ibfe_width == 6,
         "iface_gather4_po: IBFE width %u, want 6", ibfe_width);
   if (tokens)
      FREE((void *)tokens);
   fprintf(stdout, "iface_gather4_po: views=%u view_target=%u target=%u "
                   "offsets=%u file=%u index=%u ibfe_width=%u\n",
           views, view_target, gather_target, num_offsets, offset_file,
           offset_index, ibfe_width);
}

static void
run_interface_tests(void)
{
   run_iface_parse_tests();
   run_iface_corpus_tests();
   run_iface_member_tests();
   run_iface_reject_tests();
   run_iface_ddi_tests();
}

/* -------------------------------------------------------------------------
 * 条件块的 TGSI 标号：每条 IF/UIF 的标号指向同层的 ELSE 或 ENDIF，每条 ELSE
 * 的标号指向同层的 ENDIF（指令号）。tgsi_to_nir 不读这些标号；软件屏的
 * tgsi_exec 在没有分量走这一支时跳到标号，标号是 0 就跳回指令 0，条件栈
 * 越压越深直到断言，探针 -swdll 的 sm5_call 因此中止。
 * 核两类输入：全部语料（fxc 编的真实字节码，含外壳、接口两处另发的 UIF），
 * 以及手写的 SM4 嵌套 if/else 加 retc、discard。
 * ------------------------------------------------------------------------- */

/* 核一份 TGSI 的条件块标号，返回核过的条件块个数；不符时记失败。 */
static unsigned
check_if_labels(const char *name, const struct tgsi_token *tokens)
{
   struct tgsi_parse_context parser;
   struct {
      unsigned insn;    /* 打开这一层（或这一层 ELSE）的指令号 */
      unsigned label;   /* 它的标号；没有标号时是 0 */
   } open[D3D10_COMMONSHADER_FLOWCONTROL_NESTING_LIMIT + 8];
   unsigned depth = 0, insn = 0, blocks = 0;
   ASSERTED int ret = tgsi_parse_init(&parser, tokens);

   assert(ret == TGSI_PARSE_OK);
   while (!tgsi_parse_end_of_tokens(&parser)) {
      const struct tgsi_full_instruction *in;
      unsigned label;

      tgsi_parse_token(&parser);
      if (parser.FullToken.Token.Type != TGSI_TOKEN_TYPE_INSTRUCTION)
         continue;
      in = &parser.FullToken.FullInstruction;
      label = in->Instruction.Label ? in->Label.Label : 0;

      switch (in->Instruction.Opcode) {
      case TGSI_OPCODE_IF:
      case TGSI_OPCODE_UIF:
         CHECK(depth < ARRAY_SIZE(open), "%s: if nesting too deep", name);
         if (depth < ARRAY_SIZE(open)) {
            open[depth].insn = insn;
            open[depth].label = label;
            depth++;
         }
         break;
      case TGSI_OPCODE_ELSE:
         CHECK(depth > 0, "%s: ELSE %u without IF", name, insn);
         if (depth > 0) {
            CHECK(open[depth - 1].label == insn,
                  "%s: IF %u jumps to %u, want its ELSE %u", name,
                  open[depth - 1].insn, open[depth - 1].label, insn);
            open[depth - 1].insn = insn;
            open[depth - 1].label = label;
         }
         break;
      case TGSI_OPCODE_ENDIF:
         CHECK(depth > 0, "%s: ENDIF %u without IF", name, insn);
         if (depth > 0) {
            depth--;
            CHECK(open[depth].label == insn,
                  "%s: IF/ELSE %u jumps to %u, want its ENDIF %u", name,
                  open[depth].insn, open[depth].label, insn);
            blocks++;
         }
         break;
      default:
         break;
      }
      insn++;
   }
   tgsi_parse_free(&parser);
   CHECK(depth == 0, "%s: %u IF left open", name, depth);
   return blocks;
}

/* if_nz / if_z / retc_nz / discard_nz，条件是 r1.x。 */
static void
sub_cond(struct sub_prog *p, D3D10_SB_OPCODE_TYPE type, bool test_zero)
{
   sub_put(p, test_insn_token(type, 3) |
              ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(
                 test_zero ? D3D10_SB_INSTRUCTION_TEST_ZERO :
                             D3D10_SB_INSTRUCTION_TEST_NONZERO));
   sub_put(p, ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
              ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(
                 D3D10_SB_OPERAND_1_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(
                 D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(
                 D3D10_SB_4_COMPONENT_X) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(
                 D3D10_SB_OPERAND_INDEX_1D) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(
                 0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   sub_put(p, 1);   /* r1.x */
}

static void
run_if_label_tests(void)
{
   static struct sub_prog p;
   unsigned output_mapping[PIPE_MAX_SHADER_OUTPUTS];
   unsigned corpus_blocks = 0, corpus_files = 0;
   struct chain_result r;
   const struct tgsi_token *tokens;

   for (unsigned i = 0; i < SM5_CORPUS_COUNT; i++) {
      tokens = test_translate(sm5_corpus[i].code, output_mapping, NULL);
      if (!tokens)
         continue;   /* 按计划回错的语料（reject_double） */
      corpus_blocks += check_if_labels(sm5_corpus[i].name, tokens);
      corpus_files++;
      FREE((void *)tokens);
   }
   CHECK(corpus_blocks > 0, "if labels: corpus has no conditional block");

   /* ps_4_0：
    *   if_nz r1.x
    *     if_z r1.x  mov o0, ...  else  retc_nz r1.x  endif
    *   else
    *     discard_nz r1.x
    *   endif
    *   mov o0, ...  ret
    * 外层 if/else、内层 if/else、retc 与 discard 各自展开的 UIF/ENDIF，
    * 共 4 个条件块。 */
   sub_begin(&p, D3D10_SB_PIXEL_SHADER);
   sub_dcl_output(&p, 0);
   sub_dcl_temps(&p, 2);
   sub_mov_imm(&p, D3D10_SB_OPERAND_TYPE_TEMP, 1, 1.0f, 0.0f, 0.0f, 0.0f);
   sub_cond(&p, D3D10_SB_OPCODE_IF, false);
   sub_cond(&p, D3D10_SB_OPCODE_IF, true);
   sub_mov_imm(&p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0, 1.0f, 0.0f, 0.0f, 1.0f);
   sub_put(&p, test_insn_token(D3D10_SB_OPCODE_ELSE, 1));
   sub_cond(&p, D3D10_SB_OPCODE_RETC, false);
   sub_put(&p, test_insn_token(D3D10_SB_OPCODE_ENDIF, 1));
   sub_put(&p, test_insn_token(D3D10_SB_OPCODE_ELSE, 1));
   sub_cond(&p, D3D10_SB_OPCODE_DISCARD, false);
   sub_put(&p, test_insn_token(D3D10_SB_OPCODE_ENDIF, 1));
   sub_mov_imm(&p, D3D10_SB_OPERAND_TYPE_OUTPUT, 0, 0.0f, 1.0f, 0.0f, 1.0f);
   sub_ret(&p);
   sub_finish(&p);

   tokens = test_translate(p.code, output_mapping, NULL);
   CHECK(tokens != NULL, "if labels: nested if/else program did not translate");
   if (tokens) {
      unsigned blocks = check_if_labels("if_else_nested", tokens);
      CHECK(blocks == 4, "if_else_nested: %u conditional blocks, want 4", blocks);
      FREE((void *)tokens);
   }
   /* 标号不改变 tgsi_to_nir 与 panfrost 的结果，整链正常通过。 */
   run_chain("if_else_nested", p.code, &r);
   CHECK(r.nir_done && !r.nir_failed && r.pan_done && r.pan_ok,
         "if_else_nested: chain failed (%s)", r.fail_reason ? r.fail_reason : "?");

   /* 只有 else 或 endif、没有 if 的流回错，不断言。 */
   sub_begin(&p, D3D10_SB_PIXEL_SHADER);
   sub_dcl_output(&p, 0);
   sub_put(&p, test_insn_token(D3D10_SB_OPCODE_ENDIF, 1));
   sub_ret(&p);
   sub_finish(&p);
   run_chain("endif_without_if", p.code, &r);
   CHECK(r.xlate_failed && r.fail_reason &&
         strstr(r.fail_reason, "endif without a matching if"),
         "endif_without_if: want a translation error, got %s",
         r.fail_reason ? r.fail_reason : "no error");

   fprintf(stdout, "if labels: %u corpus files, %u conditional blocks\n",
           corpus_files, corpus_blocks);
}

/* -------------------------------------------------------------------------
 * 按像素核值：与探针 -sm5 同形的语料（fxc 编的真实字节码）整链到 NIR，把
 * load_frag_coord 换成某个像素的位置、折叠常量，再读输出值或纹理指令的源。
 *
 * panfrost v6 及以后原生给的片元位置是整数像素坐标：像素 (x, y) 给 (x, y)。
 * D3D 的 SV_Position 是像素中心 (x + 0.5, y + 0.5)，差的 0.5 由 tgsi_to_nir
 * 补（假屏的像素中心 caps 与 panfrost v10 相同）。所以这里换进去的是整数
 * 坐标，期望值按像素中心算。
 * 开发板实测（不补 0.5 时）：sm5_call 在像素 (0,0) 第 0 通道得 0、WARP 得 1；
 * sm5_gather 在像素 (15,29) 收集到的 2x2 全是 0、WARP 有一个 1。
 * ------------------------------------------------------------------------- */

/* 把每条 load_frag_coord 换成 (x, y, 0.5, 1)，再折叠控制流与常量。返回换掉的
 * 条数。 */
static unsigned
pixel_substitute(nir_shader *nir, float x, float y)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_builder b = nir_builder_at(nir_before_cf_list(&impl->body));
   unsigned replaced = 0;

   nir_foreach_block(block, impl) {
      nir_foreach_instr_safe(instr, block) {
         nir_intrinsic_instr *intr;

         if (instr->type != nir_instr_type_intrinsic)
            continue;
         intr = nir_instr_as_intrinsic(instr);
         if (intr->intrinsic != nir_intrinsic_load_frag_coord)
            continue;
         b.cursor = nir_before_instr(instr);
         nir_def_replace(&intr->def, nir_imm_vec4(&b, x, y, 0.5f, 1.0f));
         ++replaced;
      }
   }
   iface_fold_control_flow(nir);
   return replaced;
}

/* 语料整链到 NIR（不进 panfrost），再换成像素 (x, y)。失败时记失败并返回
 * NULL。 */
static nir_shader *
corpus_nir_at_pixel(const char *name, float x, float y)
{
   const struct sm5_corpus_shader *e = find_shader(name);
   unsigned output_mapping[PIPE_MAX_SHADER_OUTPUTS];
   const struct tgsi_token *tokens;
   nir_shader *nir;

   CHECK(e != NULL, "%s: corpus file is missing", name);
   if (!e)
      return NULL;
   tokens = test_translate(e->code, output_mapping, NULL);
   CHECK(tokens != NULL, "%s: translation failed", name);
   if (!tokens)
      return NULL;
   nir = tgsi_to_nir(tokens, &g_screen, false);
   FREE((void *)tokens);
   CHECK(nir != NULL, "%s: tgsi_to_nir failed (%s)", name,
         tgsi_to_nir_last_error() ? tgsi_to_nir_last_error() : "?");
   if (!nir)
      return NULL;
   CHECK(pixel_substitute(nir, x, y) > 0, "%s: no load_frag_coord", name);
   return nir;
}

/* 像素 (x, y) 上 FRAG_RESULT_DATA0 的折叠值与期望逐位比。 */
static void
check_pixel_output(const char *name, float x, float y, const unsigned want[4])
{
   nir_shader *nir = corpus_nir_at_pixel(name, x, y);
   unsigned out[4] = {0, 0, 0, 0};
   bool folded;

   if (!nir)
      return;
   folded = nir_output_value(nir, FRAG_RESULT_DATA0, out);
   CHECK(folded, "%s at (%g,%g): output is not a folded constant", name, x, y);
   if (folded) {
      for (unsigned k = 0; k < 4; k++) {
         CHECK(out[k] == want[k], "%s at (%g,%g): o0.%c = 0x%08x, want 0x%08x",
               name, x, y, "xyzw"[k], out[k], want[k]);
      }
   }
   fprintf(stdout, "pixel %s at (%g,%g): o0={0x%08x,0x%08x,0x%08x,0x%08x}\n",
           name, x, y, out[0], out[1], out[2], out[3]);
   ralloc_free(nir);
}

/* 像素 (x, y) 上唯一一条 tg4 的坐标、偏移与比较值。 */
static void
check_pixel_gather(const char *name, float x, float y, float want_u,
                   float want_v, int want_offx, int want_offy)
{
   nir_shader *nir = corpus_nir_at_pixel(name, x, y);
   nir_tex_instr *tg4 = NULL;
   unsigned num_tg4 = 0;

   if (!nir)
      return;
   nir_foreach_block(block, nir_shader_get_entrypoint(nir)) {
      nir_foreach_instr(instr, block) {
         if (instr->type == nir_instr_type_tex &&
             nir_instr_as_tex(instr)->op == nir_texop_tg4) {
            tg4 = nir_instr_as_tex(instr);
            ++num_tg4;
         }
      }
   }
   CHECK(num_tg4 == 1, "%s at (%g,%g): %u tg4, want 1", name, x, y, num_tg4);
   if (tg4) {
      int coord = nir_tex_instr_src_index(tg4, nir_tex_src_coord);
      int offset = nir_tex_instr_src_index(tg4, nir_tex_src_offset);
      int cmp = nir_tex_instr_src_index(tg4, nir_tex_src_comparator);

      CHECK(tg4->is_shadow && cmp >= 0, "%s: tg4 has no comparator", name);
      CHECK(coord >= 0 && nir_src_is_const(tg4->src[coord].src),
            "%s at (%g,%g): coordinate is not a folded constant", name, x, y);
      /* 常量折叠把全 0 的偏移源整个删掉，这时偏移就是 (0, 0)。 */
      CHECK(offset >= 0 ? nir_src_is_const(tg4->src[offset].src) :
                          want_offx == 0 && want_offy == 0,
            "%s at (%g,%g): offset is not a folded constant", name, x, y);
      if (coord >= 0 && nir_src_is_const(tg4->src[coord].src)) {
         float u = nir_src_comp_as_float(tg4->src[coord].src, 0);
         float v = nir_src_comp_as_float(tg4->src[coord].src, 1);
         CHECK(u == want_u && v == want_v,
               "%s at (%g,%g): coordinate (%g,%g), want (%g,%g)", name, x, y,
               u, v, want_u, want_v);
         fprintf(stdout, "pixel %s at (%g,%g): coord=(%g,%g)\n", name, x, y,
                 u, v);
      }
      if (offset >= 0 && nir_src_is_const(tg4->src[offset].src)) {
         int ox = (int)nir_src_comp_as_int(tg4->src[offset].src, 0);
         int oy = (int)nir_src_comp_as_int(tg4->src[offset].src, 1);
         CHECK(ox == want_offx && oy == want_offy,
               "%s at (%g,%g): offset (%d,%d), want (%d,%d)", name, x, y, ox,
               oy, want_offx, want_offy);
      }
      if (cmp >= 0 && nir_src_is_const(tg4->src[cmp].src)) {
         CHECK(nir_src_comp_as_float(tg4->src[cmp].src, 0) == 2000.5f,
               "%s: comparator is not 2000.5", name);
      }
   }
   ralloc_free(nir);
}

/* 片元位置的像素中心：TGSI 属性的两种取值 × 驱动 caps 的三种组合。程序是
 * MOV OUT[0], IN[0]（POSITION），换进去的整数位置是 (3, 5)。D3D10 前端只写
 * HALF_INTEGER；INTEGER 是 D3D9 前端在驱动给整数中心时写的。 */
static void
check_pixel_center_caps(void)
{
   static const struct {
      unsigned center;          /* TGSI_FS_COORD_PIXEL_CENTER_* */
      bool cap_integer, cap_half_integer;
      float adj;                /* .xy 应加上的差 */
   } cases[] = {
      {TGSI_FS_COORD_PIXEL_CENTER_HALF_INTEGER, true, false, 0.5f},
      {TGSI_FS_COORD_PIXEL_CENTER_HALF_INTEGER, false, true, 0.0f},
      {TGSI_FS_COORD_PIXEL_CENTER_HALF_INTEGER, true, true, 0.0f},
      {TGSI_FS_COORD_PIXEL_CENTER_INTEGER, true, false, 0.0f},
      {TGSI_FS_COORD_PIXEL_CENTER_INTEGER, false, true, -0.5f},
      {TGSI_FS_COORD_PIXEL_CENTER_INTEGER, true, true, 0.0f},
   };
   struct pipe_caps *caps = (struct pipe_caps *)&g_screen.caps;
   const bool saved_integer = caps->fs_coord_pixel_center_integer;
   const bool saved_half = caps->fs_coord_pixel_center_half_integer;

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      struct ureg_program *ureg = ureg_create(MESA_SHADER_FRAGMENT);
      struct ureg_src pos;
      nir_shader *nir;
      unsigned out[4], want[4];

      caps->fs_coord_pixel_center_integer = cases[i].cap_integer;
      caps->fs_coord_pixel_center_half_integer = cases[i].cap_half_integer;

      ureg_property(ureg, TGSI_PROPERTY_FS_COORD_PIXEL_CENTER,
                    cases[i].center);
      pos = ureg_DECL_fs_input(ureg, TGSI_SEMANTIC_POSITION, 0,
                               TGSI_INTERPOLATE_LINEAR);
      ureg_MOV(ureg, ureg_DECL_output(ureg, TGSI_SEMANTIC_COLOR, 0), pos);
      ureg_END(ureg);
      nir = tess_tgsi_to_nir(ureg);
      CHECK(nir != NULL, "pixel_center case %u: tgsi_to_nir failed", i);
      if (!nir)
         continue;
      pixel_substitute(nir, 3.0f, 5.0f);

      want[0] = float_bits(3.0f + cases[i].adj);
      want[1] = float_bits(5.0f + cases[i].adj);
      want[2] = float_bits(0.5f);
      want[3] = float_bits(1.0f);
      CHECK(nir_output_value(nir, FRAG_RESULT_DATA0, out),
            "pixel_center case %u: output is not a folded constant", i);
      for (unsigned k = 0; k < 4; k++) {
         CHECK(out[k] == want[k],
               "pixel_center case %u (center %u, caps int %d half %d): "
               "o0.%c = 0x%08x, want 0x%08x", i, cases[i].center,
               cases[i].cap_integer, cases[i].cap_half_integer, "xyzw"[k],
               out[k], want[k]);
      }
      ralloc_free(nir);
   }

   caps->fs_coord_pixel_center_integer = saved_integer;
   caps->fs_coord_pixel_center_half_integer = saved_half;
   fprintf(stdout, "pixel_center: %u cases\n", (unsigned)ARRAY_SIZE(cases));
}

/* 像素着色器的标量输出（oDepth、oMask、oStencilRef）在 tgsi_to_nir 之后存进
 * 输出变量的值（折叠成常量之后的第 0 个分量）。没有这个输出或不是常量时
 * 返回 false。 */
static bool
nir_scalar_output_value(nir_shader *nir, int location, unsigned *value)
{
   for (unsigned i = 0; i < 2; i++) {
      nir_opt_copy_prop(nir);
      nir_opt_constant_folding(nir);
      nir_opt_algebraic(nir);
      nir_opt_dce(nir);
   }
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            nir_intrinsic_instr *intr;
            nir_variable *var;

            if (instr->type != nir_instr_type_intrinsic)
               continue;
            intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_deref)
               continue;
            var = nir_intrinsic_get_var(intr, 0);
            if (!var || var->data.mode != nir_var_shader_out ||
                var->data.location != location)
               continue;
            if (!nir_src_is_const(intr->src[1]))
               return false;
            *value = (unsigned)nir_src_comp_as_uint(intr->src[1], 0);
            return true;
         }
      }
   }
   return false;
}

/* 一条指令写一个标量输出的像素着色器：dcl_output <标量>；dcl_temps 1；
 * <指令> <标量>, <源>。源由 emit_src 写进流。 */
static void
gen_scalar_output(struct sample_prog *p, D3D10_SB_OPERAND_TYPE out_type,
                  D3D10_SB_OPCODE_TYPE opcode, const unsigned *src_imm4)
{
   p->n = 0;
   sp_put(p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                D3D10_SB_PIXEL_SHADER, 5, 0));
   sp_put(p, 0);
   sp_i_begin(p, D3D10_SB_OPCODE_DCL_OUTPUT);
   sp_dst_0d(p, out_type, D3D10_SB_OPERAND_1_COMPONENT);
   sp_i_end(p);
   sp_dcl_temps(p, 1);
   sp_i_begin(p, opcode);
   sp_dst_0d(p, out_type, D3D10_SB_OPERAND_1_COMPONENT);
   sp_imm4u(p, src_imm4[0], src_imm4[1], src_imm4[2], src_imm4[3]);
   sp_i_end(p);
   sp_finish(p);
}

/* 标量输出的落点只有一处（目的写进临时寄存器的 .x，指令收尾时搬到输出），
 * 不走缺省分支的指令（4.x 的 sqrt、ftou 专门分支，5.0 分派的 countbits）
 * 写这三种输出都得到运算结果的 x 分量。四分量立即数源的 y、z、w 取与 x 不同
 * 的值：落点若读错分量，结果就不等于期望值。 */
static void
run_scalar_output_tests(void)
{
   static const struct {
      const char *name;
      D3D10_SB_OPERAND_TYPE out_type;
      D3D10_SB_OPCODE_TYPE opcode;
      unsigned src[4];
      int location;
      unsigned want;
   } cases[] = {
      /* sqrt oDepth, l(4, 9, 16, 25)：2.0 */
      {"scalar_depth_sqrt", D3D10_SB_OPERAND_TYPE_OUTPUT_DEPTH,
       D3D10_SB_OPCODE_SQRT,
       {0x40800000u, 0x41100000u, 0x41800000u, 0x41c80000u},
       FRAG_RESULT_DEPTH, 0x40000000u},
      /* ftou oStencilRef, l(3.5, 7.5, 9.5, 11.5)：3 */
      {"scalar_stencil_ftou", (D3D10_SB_OPERAND_TYPE)DX11_SB_OPERAND_TYPE_OUTPUT_STENCIL_REF,
       D3D10_SB_OPCODE_FTOU,
       {0x40600000u, 0x40f00000u, 0x41180000u, 0x41380000u},
       FRAG_RESULT_STENCIL, 3u},
      /* countbits oStencilRef, l(7, 1, 0, 255)（5.0 分派）：3 */
      {"scalar_stencil_countbits",
       (D3D10_SB_OPERAND_TYPE)DX11_SB_OPERAND_TYPE_OUTPUT_STENCIL_REF,
       DX10_SM5_OPCODE_COUNTBITS, {7u, 1u, 0u, 255u}, FRAG_RESULT_STENCIL, 3u},
      /* ftoi oMask, l(5.0, 1.0, 2.0, 3.0)：5 */
      {"scalar_mask_ftoi", D3D10_SB_OPERAND_TYPE_OUTPUT_COVERAGE_MASK,
       D3D10_SB_OPCODE_FTOI,
       {0x40a00000u, 0x3f800000u, 0x40000000u, 0x40400000u},
       FRAG_RESULT_SAMPLE_MASK, 5u},
   };
   struct sample_prog p;

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const struct tgsi_token *tokens;
      nir_shader *nir;
      unsigned value = ~0u;

      gen_scalar_output(&p, cases[i].out_type, cases[i].opcode, cases[i].src);
      tokens = test_translate(p.code, NULL, NULL);
      CHECK(tokens != NULL, "%s: translation failed (%s)", cases[i].name,
            dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
      if (!tokens)
         continue;
      nir = tgsi_to_nir(tokens, &g_screen, false);
      FREE((void *)tokens);
      CHECK(nir != NULL, "%s: tgsi_to_nir failed", cases[i].name);
      if (!nir)
         continue;
      CHECK(nir_scalar_output_value(nir, cases[i].location, &value) &&
               value == cases[i].want,
            "%s: output %d = 0x%08x, want 0x%08x", cases[i].name,
            cases[i].location, value, cases[i].want);
      ralloc_free(nir);
   }

   fprintf(stdout, "scalar outputs: %u instructions outside the default "
                   "branch write oDepth, oMask and oStencilRef\n",
           (unsigned)ARRAY_SIZE(cases));
}

/* 字节码给出的寄存器号在发布构建里按声明数核对：超出时回错写寄存器类型、
 * 下标与上限，不越界读写翻译表。 */
static void
run_register_bound_tests(void)
{
   static const unsigned zero4[4] = {0, 0, 0, 0};
   struct sample_prog p;
   const struct tgsi_token *tokens;
   const char *reason;

   /* dcl_temps 1；mov r1.x, l(0)：r1 不在声明之内。 */
   p.n = 0;
   sp_put(&p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                 D3D10_SB_PIXEL_SHADER, 5, 0));
   sp_put(&p, 0);
   sp_dcl_temps(&p, 1);
   sp_i_begin(&p, D3D10_SB_OPCODE_MOV);
   sp_dst(&p, D3D10_SB_OPERAND_TYPE_TEMP, 1,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_X);
   sp_imm4u(&p, zero4[0], zero4[1], zero4[2], zero4[3]);
   sp_i_end(&p);
   sp_finish(&p);
   tokens = test_translate(p.code, NULL, NULL);
   reason = dx10_shader_fatal_reason();
   CHECK(!tokens && reason && strstr(reason, "temp register 1 is out of range"),
         "temp r1 beyond dcl_temps 1: \"%s\"", reason ? reason : "?");
   if (tokens)
      ureg_free_tokens(tokens);

   /* mov o40, l(0)：输出寄存器号超过 outputs[] 的 32 项。 */
   p.n = 0;
   sp_put(&p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                 D3D10_SB_VERTEX_SHADER, 5, 0));
   sp_put(&p, 0);
   sp_i_begin(&p, D3D10_SB_OPCODE_MOV);
   sp_dst(&p, D3D10_SB_OPERAND_TYPE_OUTPUT, 40,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_imm4u(&p, zero4[0], zero4[1], zero4[2], zero4[3]);
   sp_i_end(&p);
   sp_finish(&p);
   tokens = test_translate(p.code, NULL, NULL);
   reason = dx10_shader_fatal_reason();
   CHECK(!tokens && reason &&
            strstr(reason, "output register 40 is out of range"),
         "output o40: \"%s\"", reason ? reason : "?");
   if (tokens)
      ureg_free_tokens(tokens);

   /* dcl_temps 4096 之后再 dcl_temps 1：累加超过 temps 表的容量。 */
   p.n = 0;
   sp_put(&p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                 D3D10_SB_PIXEL_SHADER, 5, 0));
   sp_put(&p, 0);
   sp_dcl_temps(&p, 4096);
   sp_dcl_temps(&p, 1);
   sp_finish(&p);
   tokens = test_translate(p.code, NULL, NULL);
   reason = dx10_shader_fatal_reason();
   CHECK(!tokens && reason &&
            strstr(reason, "dcl_temps 1 after 4096 temps already declared"),
         "dcl_temps overflow: \"%s\"", reason ? reason : "?");
   if (tokens)
      ureg_free_tokens(tokens);

   /* dcl_input v40：输入寄存器号超过 inputs[] 的 32 项。 */
   p.n = 0;
   sp_put(&p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
                 D3D10_SB_VERTEX_SHADER, 5, 0));
   sp_put(&p, 0);
   sp_i_begin(&p, D3D10_SB_OPCODE_DCL_INPUT);
   sp_dst(&p, D3D10_SB_OPERAND_TYPE_INPUT, 40,
          D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
   sp_i_end(&p);
   sp_finish(&p);
   tokens = test_translate(p.code, NULL, NULL);
   reason = dx10_shader_fatal_reason();
   CHECK(!tokens && reason && strstr(reason, "input register 40 is out of range"),
         "dcl_input v40: \"%s\"", reason ? reason : "?");
   if (tokens)
      ureg_free_tokens(tokens);

   fprintf(stdout, "register bounds: temp, output, dcl_temps total and input "
                   "indices are checked with a reason\n");
}

static void
run_pixel_value_tests(void)
{
   /* sm5_call：像素 (0,0) 走 if 支，(40,0) 走 if 之后那支。x 分量是
    * SV_Position.x * 2：像素中心 0.5 给 1，40.5 给 81。 */
   static const unsigned call_left[4] = {0x3f800000u, 0x3f800000u, 0, 0x3f800000u};
   static const unsigned call_right[4] = {0x42a20000u, 0x40000000u, 0, 0x3f800000u};
   /* sm5_bits 的 msad4：t = 0 与 t = 1 两个线程的四个分量（探针的
    * sm5_bits_expect 按同一算式在 CPU 上算）。 */
   static const unsigned msad_t0[4] = {127, 50, 51, 51};
   static const unsigned msad_t1[4] = {148, 81, 231, 381};

   check_pixel_output("call_probe_branch", 0.0f, 0.0f, call_left);
   check_pixel_output("call_probe_branch", 40.0f, 0.0f, call_right);
   check_pixel_output("bits_msad4_window", 0.0f, 0.0f, msad_t0);
   check_pixel_output("bits_msad4_window", 1.0f, 0.0f, msad_t1);
   /* sm5_gather：坐标在纹素中心 (x + 0.5) / 64，偏移是 (x & 1, y & 1)。 */
   check_pixel_gather("sample_gather_po_c_pixel", 15.0f, 29.0f,
                      15.5f / 64.0f, 29.5f / 64.0f, 1, 1);
   check_pixel_gather("sample_gather_po_c_pixel", 0.0f, 0.0f,
                      0.5f / 64.0f, 0.5f / 64.0f, 0, 0);
   check_pixel_center_caps();
}

int
main(int argc, char **argv)
{
   static const unsigned want[4] = {0x3e800000, 0x3f000000, 0x3f400000, 0x3f800000};
   struct chain_result r;

   /* 不弹 WER / abort 对话框：assert 失败直接退出码 3 */
   _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
   SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
   setvbuf(stdout, NULL, _IONBF, 0);

   if (argc >= 3 && !strcmp(argv[1], "--corpus")) {
      const char *log_path = NULL;
      if (argc >= 5 && !strcmp(argv[3], "--log"))
         log_path = argv[4];
      return run_corpus_child(argv[2], log_path);
   }

   glsl_type_singleton_init_or_ref();
   init_screen();

   run_chain("sm4_vs_const", vs4_const, &r);
   run_program_type_tests();
   run_hs_tests();
   run_ds_tests();
   run_layer_viewport_tests();
   run_tess_signature_tests();
   run_patch_constant_map_tests();
   run_gs5_tests();
   run_subroutine_all_tests();
   run_interface_tests();
   run_iface_call_site_tests();
   run_iface_gather_tests();
   run_operand_reject_tests();
   run_parse_error_reason_tests();

   CHECK(!r.xlate_failed, "sm4_vs_const: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir_done && !r.nir_failed, "sm4_vs_const: tgsi_to_nir failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.pan_done && r.pan_ok, "sm4_vs_const: panfrost compile failed");
   CHECK(r.pan.bytes > 0, "sm4_vs_const: empty binary");
   CHECK(r.pan.sysvals_unknown == 0, "sm4_vs_const: %u unknown sysval(s) of %u",
         r.pan.sysvals_unknown, r.pan.sysvals);
   CHECK(r.out_const[0], "sm4_vs_const: SV_Position is not a folded constant");
   if (r.out_const[0]) {
      for (unsigned i = 0; i < 4; i++) {
         CHECK(r.out[0][i] == want[i], "sm4_vs_const: o0.%c = 0x%08x, want 0x%08x",
               "xyzw"[i], r.out[0][i], want[i]);
      }
   }

   run_opcode_table_tests();
   run_parse_only_tests();
   run_operand_type_tests();
   run_component_selection_tests();
   run_operand_index_tests();
   run_resource_tests();
   run_uav_flag_tests();
   run_declaration_tests();
   run_corpus_field_tests();
   run_extended_token_tests();
   run_customdata_and_long_length_tests();
   run_bits_tests();
   run_reject_opcode_tests();
   run_sample_eval_tests();
   run_eval_offset_tests();
   run_depth_write_tests();
   run_scalar_output_tests();
   run_register_bound_tests();
   run_cs_tests();
   run_uav_tests();
   run_uav_atomic_tests();
   run_counter_slot_tests();
   run_mem_access_tests();
   run_tess_nir_tests();
   run_pixel_value_tests();
   run_if_label_tests();
   run_corpus_tests();

   glsl_type_singleton_decref();

   fprintf(stdout, "%s: %u failure(s)\n", g_failures ? "FAILED" : "PASSED", g_failures);
   return g_failures ? 1 : 0;
}

