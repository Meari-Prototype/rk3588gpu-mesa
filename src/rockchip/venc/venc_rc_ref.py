# Copyright (c) 2026 Meari
# SPDX-License-Identifier: MIT
# 文档：VID-ENC-RC
"""码率控制的整数参考模型：按厂商库 MPP 的码率模型算出 venc_rc_test.c 里各组的期望值。

本模型与 venc_rc.c 分开独立写出，公式按模块文档
rk3588gpu-win/docs/video/encode/rate-control/design.md 的整数规则；常量与判定次序取自 MPP 的
mpp/codec/rc/rc_model_v2.c 与 mpp/hal/rkenc/h264e/hal_h264e_vepu580.c。

只用 Python 的整数：C 的截断除法用 cdiv，右移只作用在非负数上（shr 用 assert
守住），因此同一个公式在 Python 与 C 里得到同一个值。

函数与 venc_rc_test.c 各组的对应：

- check_config：test_config 的拒绝码、字段名与取值。
- default_bps：test_default_bps 的缺省码率（每像素每帧 1/8 位）。
- init_state：test_init 的状态初值。
- reinit_state：test_reinit 的改码率重建（只保留 NextIRatio）。
- alloc_bits、next_i_ratio、first_qp：test_steps 的目标位数、I 帧附加修正与首帧 QP。
- ratio_cbr、ratio_vbr：test_ratios 的两种修正量。
- reenc_ratio_cbr、reenc_ratio_vbr、reencode：test_reencode 的超标重编判定与 QP 重算。
- frame_start、frame_end：test_frame_start 的决定与 test_frame_end 的状态。
- hw_params：test_hw_params 的码率段取值。
- hw_params_h265：test_hw_params_h265 的 HEVC 码率段取值。
- model_bits、run_seq：test_sequences 的内容模型与 60 帧序列。

运行：python -I venc_rc_ref.py

直接运行时只做自检：C 除法的截断、首帧 QP 的查表、码率窗口与 MPP 的窗口逐步等价、
HEVC 码率段与 H.264 的四处取值差异。通过时输出一行 selftest ok，退出码 0；不通过时
assert 报错，退出码非 0。带 --hw-h265 时打印 test_hw_params_h265 各行的期望值后退出。
要算其他组的期望值时，在另一个脚本里 import 本文件，调用上面的函数并打印结果。
本文件不参与构建。
"""
import sys

# ---------------------------------------------------------------- 常量
MODE_CBR, MODE_PEAK_VBR, MODE_UNC_VBR, MODE_CQP, MODE_LOW_DELAY_VBR = 0, 1, 2, 3, 4
FRAME_I, FRAME_P = 0, 1
QP_AUTO = -1

STAT_MAX = 1024
STATS_TIME = 3
GOP_MAX = 500
IP_RATIO = 160
IP_RATIO_ALL_I = 16
MAX_I_PROP = 30 * 16          # MPP 的 I 帧比例上限 max_i_bit_prop 为 30，按 1/16 计故乘 16
BPS_MIN = 1000
BPS_MAX = 800000000
DIM_MAX = 8192
QP_DELTA_IP_MAX = 7
BUFFER_MS_MAX = 60000
FRAME_BITS_MAX = 1 << 36
BLOCKS_MAX = 1024
FPS_DEN_MAX = 65535

OK, REJ_INPUT, REJ_MODE, REJ_MODE_UNSUPPORTED, REJ_BITRATE, REJ_PEAK, REJ_FPS, \
    REJ_QP, REJ_QP_DELTA, REJ_BUFFER, REJ_SIZE, REJ_TYPE, REJ_ORDER, REJ_BITS, \
    REJ_GEOMETRY = range(15)

MAX_I_DELTA_QP = [
    640, 640, 640, 640, 640, 640, 640, 640, 640, 640, 640, 640, 640, 640,
    576, 576, 512, 512, 448, 448, 384, 384, 320, 320, 320, 256, 256, 256,
    192, 192, 192, 192, 192, 128, 128, 128, 128, 128, 128, 64, 64, 64,
    64, 64, 64, 0, 0, 0, 0, 0, 0,
]
assert len(MAX_I_DELTA_QP) == 51

TAB_LNX = [
    -1216, -972, -830, -729, -651, -587, -533, -486,
    -445, -408, -374, -344, -316, -290, -265, -243,
    -221, -201, -182, -164, -147, -131, -115, -100,
    -86, -72, -59, -46, -34, -22, -11, 0,
    10, 21, 31, 41, 50, 60, 69, 78,
    86, 95, 87, 103, 111, 119, 127, 134,
    142, 149, 156, 163, 170, 177, 183, 190,
    196, 202, 208, 214, 220, 226, 232, 237,
]
assert len(TAB_LNX) == 64

FIRST_MB_NUM = [0, 200, 700, 1200, 2000, 4000, 8000, 16000, 20000]
FIRST_TAB_BIT = [3780, 3570, 3150, 2940, 2730, 3780, 2100, 1680, 2100]
QSCALE2QP = [
    15, 15, 15, 15, 15, 16, 18, 20, 21, 22, 23, 24,
    25, 25, 26, 27, 28, 28, 29, 29, 30, 30, 30, 31,
    31, 32, 32, 33, 33, 33, 34, 34, 34, 34, 35, 35,
    35, 36, 36, 36, 36, 36, 37, 37, 37, 37, 38, 38,
    38, 38, 38, 39, 39, 39, 39, 39, 39, 40, 40, 40,
    40, 41, 41, 41, 41, 41, 41, 41, 42, 42, 42, 42,
    42, 42, 42, 42, 43, 43, 43, 43, 43, 43, 43, 43,
    44, 44, 44, 44, 44, 44, 44, 44, 45, 45, 45, 45,
]
assert len(QSCALE2QP) == 96

INT64_MAX = (1 << 63) - 1


def cdiv(a, b):
    """C 的整数除法：向零截断。"""
    assert b != 0
    q = abs(a) // abs(b)
    return q if (a >= 0) == (b > 0) else -q


def shr(a, n):
    assert a >= 0, "right shift of a negative value"
    return a >> n


def clip(v, lo, hi):
    if v < lo:
        return lo
    if v > hi:
        return hi
    return v


def chk64(v):
    assert -INT64_MAX - 1 <= v <= INT64_MAX, v
    return v


# ---------------------------------------------------------------- 配置
def default_cfg(**kw):
    c = dict(Mode=MODE_CBR, TargetBps=2000000, PeakBps=0, FpsNum=30, FpsDen=1,
             GopLen=60, QpInit=QP_AUTO, QpMinI=10, QpMaxI=51, QpMinP=10,
             QpMaxP=51, QpDeltaIp=2, BufferMs=0, Width=1920, Height=1080)
    c.update(kw)
    return c


def check_config(c):
    """返回 (code, field, value)。判定次序与 venc_rc.c 的配置检查相同。"""
    m = c['Mode']
    if m > 6:
        return (REJ_MODE, 'mode', m)
    if m in (5, 6):
        return (REJ_MODE_UNSUPPORTED, 'mode', m)
    if m != MODE_CQP:
        t = c['TargetBps']
        if t < BPS_MIN or t > BPS_MAX:
            return (REJ_BITRATE, 'target_bps', t)
        if m in (MODE_PEAK_VBR, MODE_LOW_DELAY_VBR):
            p = c['PeakBps']
            if p < t or p > BPS_MAX:
                return (REJ_PEAK, 'peak_bps', p)
        if c['FpsNum'] == 0:
            return (REJ_FPS, 'fps_num', 0)
        if c['FpsDen'] == 0:
            return (REJ_FPS, 'fps_den', 0)
        if c['FpsDen'] > FPS_DEN_MAX:
            return (REJ_FPS, 'fps_den', c['FpsDen'])
        if c['FpsNum'] < c['FpsDen']:
            return (REJ_FPS, 'fps_num', c['FpsNum'])
        if c['FpsNum'] * STATS_TIME // c['FpsDen'] > STAT_MAX:
            return (REJ_FPS, 'fps_num', c['FpsNum'])
    qi = c['QpInit']
    if qi < -1 or qi > 51:
        return (REJ_QP, 'qp_init', qi & 0xFFFFFFFF)
    if c['QpMaxI'] > 51:
        return (REJ_QP, 'qp_max_i', c['QpMaxI'])
    if c['QpMinI'] > c['QpMaxI']:
        return (REJ_QP, 'qp_min_i', c['QpMinI'])
    if c['QpMaxP'] > 51:
        return (REJ_QP, 'qp_max_p', c['QpMaxP'])
    if c['QpMinP'] > c['QpMaxP']:
        return (REJ_QP, 'qp_min_p', c['QpMinP'])
    if c['QpDeltaIp'] > QP_DELTA_IP_MAX:
        return (REJ_QP_DELTA, 'qp_delta_ip', c['QpDeltaIp'])
    if m == MODE_LOW_DELAY_VBR:
        b = c['BufferMs']
        if b == 0 or b > BUFFER_MS_MAX:
            return (REJ_BUFFER, 'buffer_ms', b)
        cap = c['PeakBps'] * b // 1000
        bpf = c['PeakBps'] * c['FpsDen'] // c['FpsNum']
        if cap < bpf:
            return (REJ_BUFFER, 'buffer_ms', b)
    if c['Width'] == 0 or c['Width'] > DIM_MAX:
        return (REJ_SIZE, 'width', c['Width'])
    if c['Height'] == 0 or c['Height'] > DIM_MAX:
        return (REJ_SIZE, 'height', c['Height'])
    return (OK, None, 0)


def default_bps(w, h, num, den):
    """缺省的目标码率：每像素每帧 1/8 位，截到 BPS_MIN～BPS_MAX；推不出返回 0。

    系数照 MPP 的编码工具未给码率时的取法
    （mpp/utils/mpi_enc_utils.c 的 bps_target = width * height / 8 * fps），
    但先乘后除、只截断一次，分数帧率按精确值换算。对应 test_default_bps。
    """
    if w == 0 or h == 0 or num == 0 or den == 0 or w > DIM_MAX or h > DIM_MAX \
            or den > FPS_DEN_MAX:
        return 0
    return clip(w * h * num // (8 * den), BPS_MIN, BPS_MAX)


# ---------------------------------------------------------------- 状态
def init_state(c):
    code = check_config(c)
    assert code[0] == OK, code
    s = {}
    m = c['Mode']
    s['Mode'] = m
    s['QpMinI'], s['QpMaxI'] = c['QpMinI'], c['QpMaxI']
    s['QpMinP'], s['QpMaxP'] = c['QpMinP'], c['QpMaxP']
    s['QpDeltaIp'] = c['QpDeltaIp']
    s['Mbs16'] = ((c['Width'] + 15) // 16) * ((c['Height'] + 15) // 16)
    s['FrameCount'] = 0
    s['MeanQp'] = 0
    s['LastQp'] = 0
    if m == MODE_CQP:
        s['QpInit'] = 26 if c['QpInit'] == QP_AUTO else c['QpInit']
        for k in ('GopLen', 'IpRatio', 'StatLen', 'AllocBps', 'MeanBps', 'PeakBps',
                  'GopBits', 'BitPerFrame', 'WatlThrd', 'WatlBase', 'FrameCap',
                  'WatlCommit', 'StatWatl', 'InsBps', 'LastInsBps',
                  'PreTargetBits', 'PreRealBits', 'CurScaleQp', 'PreIQp', 'PrePQp',
                  'NextIRatio', 'QpPenalty', 'StatPos', 'IPos', 'PPos', 'StatSum',
                  'ISum', 'PSum'):
            s[k] = 0
        s['FirstFrame'] = 0
        s['LastFrameType'] = FRAME_P
        s['IBits'] = [0, 0]
        s['PBits'] = [0] * 5
        s['StatBits'] = [0] * STAT_MAX
        return s
    s['QpInit'] = c['QpInit']
    g = c['GopLen']
    ipr = IP_RATIO
    if g == 0:
        g = GOP_MAX
    elif g == 1:
        g = GOP_MAX
        ipr = IP_RATIO_ALL_I
    elif g > GOP_MAX:
        g = GOP_MAX
    s['GopLen'] = g
    s['IpRatio'] = ipr
    s['StatLen'] = c['FpsNum'] * STATS_TIME // c['FpsDen']
    t = c['TargetBps']
    if m == MODE_CBR:
        peak = t
        alloc = t
    elif m == MODE_UNC_VBR:
        peak = t * 17 // 16
        alloc = peak
    else:
        peak = c['PeakBps']
        alloc = peak
    s['AllocBps'] = alloc
    s['MeanBps'] = t
    s['PeakBps'] = peak
    s['GopBits'] = chk64(g * alloc * c['FpsDen'] // c['FpsNum'])
    s['BitPerFrame'] = alloc * c['FpsDen'] // c['FpsNum']
    s['WatlThrd'] = 3 * alloc
    s['WatlBase'] = shr(3 * alloc, 3)
    s['FrameCap'] = (c['PeakBps'] * c['BufferMs'] // 1000) if m == MODE_LOW_DELAY_VBR else 0
    s['WatlCommit'] = s['WatlBase']
    s['StatWatl'] = s['WatlBase']
    s['InsBps'] = 0
    s['LastInsBps'] = 0
    s['PreTargetBits'] = 0
    s['PreRealBits'] = 0
    s['CurScaleQp'] = 0
    s['PreIQp'] = 0
    s['PrePQp'] = 0
    s['NextIRatio'] = 0
    s['QpPenalty'] = 0
    s['FirstFrame'] = 1
    s['LastFrameType'] = FRAME_P
    pbit = s['GopBits'] * 16 // (ipr + 16 * (g - 1))
    ibit = pbit * ipr // 16
    s['PBits'] = [pbit] * 5
    s['PSum'] = 5 * pbit
    s['IBits'] = [ibit] * 2
    s['ISum'] = 2 * ibit
    stat = [0] * STAT_MAX
    n = s['StatLen']
    for i in range(n):
        stat[i] = pbit
    i = 0
    while i < n:
        stat[i] = ibit
        i += g
    s['StatBits'] = stat
    s['StatSum'] = sum(stat[:n])
    s['StatPos'] = 0
    s['IPos'] = 0
    s['PPos'] = 0
    return s


def reinit_state(c, old):
    """改码率时重建：照 MPP 的 rc_model_v2_init，按新配置重写状态，只保留 NextIRatio。"""
    s = init_state(c)
    s['NextIRatio'] = old['NextIRatio']
    return s


def copy_state(s):
    d = dict(s)
    d['IBits'] = list(s['IBits'])
    d['PBits'] = list(s['PBits'])
    d['StatBits'] = list(s['StatBits'])
    return d


# ---------------------------------------------------------------- 单步函数
def i_scale_of(s):
    return 80 * s['ISum'] // (2 * max(s['PSum'], 1))


def alloc_bits(s, ft):
    g = s['GopLen']
    isc = i_scale_of(s)
    if ft == FRAME_I:
        isc = clip(isc, 16, 16000)
        total = chk64(s['GopBits'] * isc)
    else:
        isc = clip(isc, 16, MAX_I_PROP)
        total = chk64(s['GopBits'] * 16)
    a = total // (isc + 16 * (g - 1))
    cap = s['FrameCap']
    if cap > 0 and a > cap:
        a = cap - shr(cap, 4)
    return a


def next_i_ratio(s):
    g = s['GopLen']
    alloc = s['GopBits'] * MAX_I_PROP // (MAX_I_PROP + 16 * (g - 1))
    alloc = max(alloc, 1)
    nr = s['NextIRatio']
    pre = s['PreRealBits']
    if pre > alloc or nr != 0:
        r = cdiv((pre - alloc) * 256, alloc)
        r = clip(r, -256, 256)
        r = nr + r
        if r >= 0:
            lim = MAX_I_DELTA_QP[clip(s['PreIQp'], 0, 50)]
            if r > lim:
                r = lim
        else:
            r = 0
        nr = r
    return nr


def first_qp(target, mbs):
    if target <= 0:
        return 26
    cnt = 0
    for i in range(8):
        if FIRST_MB_NUM[i] > mbs:
            break
        cnt += 1
    idx = cdiv(mbs * FIRST_TAB_BIT[cnt] - 350, target)
    idx = clip(idx, 4, 95)
    return QSCALE2QP[idx]


def ratio_cbr(s):
    tb = s['MeanBps']
    ins = s['InsBps']
    pre_ins = s['LastInsBps']
    pt = max(s['PreTargetBits'], 1)
    pr = s['PreRealBits']
    if pt > pr:
        bd = cdiv(52 * (pr - pt), pt)
    else:
        bd = cdiv(64 * (pr - pt), pt)
    i1 = clip((ins * 32) // tb, 0, 63)
    i2 = clip((pre_ins * 32) // tb, 0, 63)
    insr = TAB_LNX[i1] - TAB_LNX[i2]
    if ins > pre_ins and tb - pre_ins < shr(tb, 4):
        insr = 6 * insr
    elif ins < pre_ins and pre_ins - tb < shr(tb, 4):
        insr = 4 * insr
    else:
        insr = 0
    bd = clip(bd, -128, 256)
    insr = clip(insr, -128, 256)
    bps = cdiv((ins - tb) * 3, shr(tb, 4))
    wl = cdiv(4 * (s['StatWatl'] - s['WatlBase']) * 3, s['WatlBase'])
    bps = clip(bps, -32, 32)
    wl = clip(wl, -16, 32)
    return bd + insr + bps + wl


def ratio_vbr(s):
    tb = s['MeanBps']
    mx = s['PeakBps']
    ins = s['InsBps']
    pre_ins = s['LastInsBps']
    pt = max(s['PreTargetBits'], 1)
    pr = s['PreRealBits']
    if pt > pr:
        bd = cdiv(32 * (pr - pt), pt)
    else:
        bd = cdiv(64 * (pr - pt), pt)
    d5 = shr(mx, 5)
    i1 = clip(ins // d5, 0, 63)
    i2 = clip(pre_ins // d5, 0, 63)
    insr = TAB_LNX[i1] - TAB_LNX[i2]
    if ins > tb and ins > pre_ins:
        insr = 6 * insr
    elif ins <= pre_ins and tb > pre_ins:
        insr = 3 * insr
    else:
        insr = 0
    bd = clip(bd, -128, 256)
    insr = clip(insr, -128, 256)
    bps = cdiv(3 * (ins - tb), shr(mx, 4))
    bps = clip(bps, -16, 32)
    if i_scale_of(s) > 640:
        bd = clip(bd, -16, 32)
        insr = clip(insr, -16, 32)
    return bd + insr + bps


def reenc_ratio_cbr(s, target, real, ft):
    """重编时的固定码率修正量（1/64 QP），对应 MPP 的 reenc_calc_cbr_ratio。"""
    tb = s['MeanBps']
    pre_ins = s['StatSum'] // STATS_TIME
    pos = s['StatPos']
    ins = (s['StatSum'] - s['StatBits'][pos] + real) // STATS_TIME
    bpf = s['BitPerFrame']
    preset_watl = clip(s['WatlCommit'] + target - bpf, 0, s['WatlThrd'] - bpf)
    wl_val = preset_watl + real - target
    if wl_val > s['WatlThrd']:
        wl_val = s['WatlThrd'] - bpf
    if wl_val < 0:
        wl_val = 0
    if target > real:
        bd = cdiv(32 * (real - target), max(real, 1))
    else:
        bd = cdiv(32 * (real - target), max(target, 1))
    i1 = clip((ins * 32) // tb, 0, 63)
    i2 = clip((pre_ins * 32) // tb, 0, 63)
    insr = TAB_LNX[i1] - TAB_LNX[i2]
    if pre_ins < ins and tb != pre_ins:
        insr = clip(6 * insr, -192, 256)
    elif ft == FRAME_I:
        insr = clip(3 * insr, -192, 256)
    else:
        insr = 0
    bd = clip(bd, -128, 256)
    bps = clip(cdiv(96 * (ins - tb), tb), -32, 32)
    wl = clip(cdiv(32 * (wl_val - s['WatlBase']), s['WatlBase']), -32, 32)
    return bd + insr + bps + wl


def reenc_ratio_vbr(s, target, real):
    """重编时的可变码率修正量（1/64 QP），对应 MPP 的 reenc_calc_vbr_ratio 与
    reenc_calc_super_frm_ratio。"""
    cap = s['FrameCap']
    if cap > 0 and real >= cap:
        step = cdiv(4 * (real - cap), max(target, 1))
        return clip(160 * step, 128, 640)
    tb = s['MeanBps']
    mx = s['PeakBps']
    pre_ins = s['StatSum'] // STATS_TIME
    pos = s['StatPos']
    ins = (s['StatSum'] - s['StatBits'][pos] + real) // STATS_TIME
    if target <= real:
        bd = cdiv(32 * (real - target), max(target, 1))
    else:
        bd = cdiv(32 * (real - target), max(real, 1))
    d5 = shr(mx, 5)
    i1 = clip(ins // d5, 0, 63)
    i2 = clip(pre_ins // d5, 0, 63)
    if pre_ins < ins and tb < ins:
        insr = clip(6 * (TAB_LNX[i1] - TAB_LNX[i2]), -192, 256)
    else:
        insr = 0
    bd = clip(bd, -128, 256)
    bps = clip(cdiv(96 * (ins - tb), tb), -32, 32)
    return bd + insr + bps


def reencode(s, f, frame_bits):
    """核对单帧是否超标需要重编，并在需要时就地更新 f 的 Qp、Ratio、CurScaleQp。
    返回 (code, need_reencode)。"""
    if f['FrameIndex'] != s['FrameCount']:
        return (REJ_ORDER, 0)
    if f['FrameType'] not in (FRAME_I, FRAME_P):
        return (REJ_TYPE, 0)
    if frame_bits < 0 or frame_bits > FRAME_BITS_MAX:
        return (REJ_BITS, 0)
    if s['Mode'] == MODE_CQP or f['RcEnable'] == 0:
        return (OK, 0)
    real = frame_bits
    target = f['TargetBits']
    ft = f['FrameType']
    bit_thr = (3 * target) // 2 if ft == FRAME_I else 3 * target
    pre_ins = s['StatSum'] // STATS_TIME
    pos = s['StatPos']
    ins = (s['StatSum'] - s['StatBits'][pos] + real) // STATS_TIME
    cap = s['FrameCap']
    need = 0
    if cap > 0 and real >= cap:
        need = 1
    elif real > bit_thr:
        if s['Mode'] == MODE_CBR:
            tb = s['MeanBps']
            if ins - pre_ins > tb // 20 and (ins > tb + tb // 10 or ins < tb - tb // 10):
                need = 1
        else:
            mx = s['PeakBps']
            if ins > mx - shr(mx, 3) and ins - pre_ins > mx // 20:
                need = 1
    if not need:
        return (OK, 0)
    if s['Mode'] == MODE_CBR:
        rr = reenc_ratio_cbr(s, target, real, ft)
    else:
        rr = reenc_ratio_vbr(s, target, real)
    qmin = s['QpMinI'] if ft == FRAME_I else s['QpMinP']
    qmax = s['QpMaxI'] if ft == FRAME_I else s['QpMaxP']
    qmin64, qmax64 = qmin * 64, qmax * 64
    if s['FirstFrame'] == 1 and ft == FRAME_I:
        cur = clip(f['CurScaleQp'] + rr, qmin64, qmax64)
        start = clip(shr(cur, 6) - s['QpDeltaIp'], qmin, qmax)
    elif ft == FRAME_I:
        qs = clip(s['CurScaleQp'] + rr, qmin64, qmax64)
        t = shr(qs + f['NextIRatio'], 6)
        pi = s['PreIQp']
        if t >= 35 and pi <= 33:
            start = shr(pi * 307 + t * 717, 10)
        else:
            start = shr(pi + t, 1)
        start = clip(start, qmin, qmax)
        cur = f['CurScaleQp']
    else:
        cur = clip(s['CurScaleQp'] + rr, qmin64, qmax64)
        start = clip(shr(cur, 6), qmin, qmax)
    start = clip(start + f['Penalty'], qmin, qmax)
    if start <= f['Qp']:
        thr = cap if (cap > 0 and real >= cap) else bit_thr
        add = 3 if real > thr * 2 else (2 if real > (thr * 3) // 2 else 1)
        start = clip(f['Qp'] + add, qmin, qmax)
    if start <= f['Qp']:
        return (OK, 0)
    f['Qp'] = start
    f['Ratio'] = rr
    f['CurScaleQp'] = cur
    return (OK, 1)


# ---------------------------------------------------------------- 帧
def frame_start(s, ft):
    """返回 Frame 字典（不改 s）。"""
    out = dict(FrameType=ft, FrameIndex=s['FrameCount'], TargetBits=0, InsBps=0,
               Ratio=0, NextIRatio=0, CurScaleQp=0, Penalty=0, RcEnable=0)
    if ft == FRAME_I:
        qmin, qmax = s['QpMinI'], s['QpMaxI']
    else:
        qmin, qmax = s['QpMinP'], s['QpMaxP']
    if s['Mode'] == MODE_CQP:
        q = s['QpInit']
        if ft == FRAME_I:
            q = max(q - s['QpDeltaIp'], 0)
        out.update(Qp=q, QpMin=q, QpMax=q)
        return out
    out['RcEnable'] = 1
    nir = s['NextIRatio']
    if s['LastFrameType'] == FRAME_I:
        nir = next_i_ratio(s)
    ratio = 0
    if s['FirstFrame'] == 0:
        if s['Mode'] == MODE_CBR:
            ratio = ratio_cbr(s)
        else:
            ratio = ratio_vbr(s)
    target = alloc_bits(s, ft)
    pos = s['StatPos']
    ins = (s['StatSum'] - s['StatBits'][pos] + target) // STATS_TIME
    if s['FirstFrame'] == 1 and ft == FRAME_I:
        if s['QpInit'] >= 0:
            qt = s['QpInit']
        else:
            qt = first_qp(target, s['Mbs16'])
        start = qt
        cur = (qt + s['QpDeltaIp']) * 64
        cur = clip(cur, qmin * 64, qmax * 64)
    else:
        qs = s['CurScaleQp'] + ratio
        if ft == FRAME_I:
            qs = clip(qs, qmin * 64, qmax * 64)
            t = shr(qs + nir, 6)
            pi = s['PreIQp']
            if t >= 35 and pi <= 33:
                start = shr(pi * 307 + t * 717, 10)
            else:
                start = shr(pi + t, 1)
            if s['QpDeltaIp'] != 0:
                start -= min(s['QpDeltaIp'], 7)
            start = clip(start, qmin, qmax)
            cur = qs
        else:
            qs = clip(qs, qmin * 64, qmax * 64)
            cur = qs
            start = shr(qs, 6)
            start = clip(start, qmin, qmax)
        start = clip(start, qmin, 51)
    pen = s['QpPenalty']
    start = clip(start + pen, qmin, qmax)
    out.update(Qp=start, QpMin=qmin, QpMax=qmax, TargetBits=target, InsBps=ins,
               Ratio=ratio, NextIRatio=nir, CurScaleQp=cur, Penalty=pen)
    return out


def frame_end(s, f, frame_bits, qp_sum, qp_blocks):
    """改 s；返回 code。"""
    if f['FrameIndex'] != s['FrameCount']:
        return REJ_ORDER
    if frame_bits > FRAME_BITS_MAX:
        return REJ_BITS
    s['MeanQp'] = (qp_sum // qp_blocks) if qp_blocks else 0
    s['LastQp'] = f['Qp']
    if s['Mode'] != MODE_CQP:
        real = frame_bits
        cur = f['CurScaleQp']
        if f['FrameType'] == FRAME_I:
            s['PreIQp'] = shr(cur, 6)
        else:
            s['PrePQp'] = shr(cur, 6)
        s['CurScaleQp'] = cur
        s['NextIRatio'] = f['NextIRatio']
        s['LastFrameType'] = f['FrameType']
        s['LastInsBps'] = f['InsBps']
        s['FirstFrame'] = 0
        pos = s['StatPos']
        s['StatSum'] += real - s['StatBits'][pos]
        s['StatBits'][pos] = real
        s['StatPos'] = (pos + 1) % s['StatLen']
        s['InsBps'] = s['StatSum'] // STATS_TIME
        bpf = s['BitPerFrame']
        if s['WatlCommit'] + real > s['WatlThrd']:
            s['WatlCommit'] = s['WatlThrd'] - bpf
        else:
            s['WatlCommit'] = s['WatlCommit'] + real - bpf
        if s['WatlCommit'] < 0:
            s['WatlCommit'] = 0
        s['StatWatl'] = clip(s['WatlCommit'], 0, s['WatlThrd'] - bpf)
        if f['FrameType'] == FRAME_I:
            p = s['IPos']
            s['ISum'] += real - s['IBits'][p]
            s['IBits'][p] = real
            s['IPos'] = (p + 1) % 2
        else:
            p = s['PPos']
            s['PSum'] += real - s['PBits'][p]
            s['PBits'][p] = real
            s['PPos'] = (p + 1) % 5
        s['PreTargetBits'] = f['TargetBits']
        s['PreRealBits'] = real
        pen = 0
        cap = s['FrameCap']
        if cap > 0 and real > cap:
            if real > 2 * cap:
                pen = 3
            elif real > cap * 3 // 2:
                pen = 2
            else:
                pen = 1
        s['QpPenalty'] = pen
    s['FrameCount'] = (s['FrameCount'] + 1) & 0xFFFFFFFF
    return OK


# ---------------------------------------------------------------- 硬件码率段
ADJ0_RC = 0x002083FE
ADJ1_RC = 0x00008000
ADJ1_H265 = 0x00000000
QP_ROW_RANGE = 2


def u32(v):
    return v & 0xFFFFFFFF


def hw_params(f, bw, bh):
    q, qmin, qmax = f['Qp'], f['QpMin'], f['QpMax']
    if f['RcEnable'] == 0:
        return dict(PicQp=q, Rc=0, RcQp=(q << 20) | (q << 26), RcTarget=0,
                    Adj=[0, 0], Bias=[0] * 9, RoiQpMin=q, RoiQpMax=q)
    mul16 = (f['TargetBits'] * 16) // (bw * bh)
    if mul16 >= 0x100000:
        mul16 = 0x50000
    mbt = shr(mul16 * bw, 4)
    pos = 5 * mbt // 16
    neg = -pos
    bias = [u32(4 * neg), u32(neg), u32(pos), u32(4 * pos)] + [0x7FFFFFFF] * 5
    return dict(PicQp=q, Rc=u32(1 | (1 << 1) | (bw << 12)),
                RcQp=u32((QP_ROW_RANGE << 16) | (qmax << 20) | (qmin << 26)),
                RcTarget=mul16, Adj=[ADJ0_RC, ADJ1_RC], Bias=bias,
                RoiQpMin=qmin, RoiQpMax=qmax)


def hw_params_h265(f, bw, bh):
    """HEVC 的码率段：块是 64×64 的 CTU，bw、bh 是一行与一列的 CTU 数。

    与 hw_params 的四处取值差异（MPP 的 vepu580_h265_set_rc_regs）：aq_mode 写 1、
    偏差阈值第 0、3 项是 2 倍、qp_adj8 写 0（0x1004 整个为 0）、每块的块数取 CTU
    列数。固定 QP 一支与 H.264 逐位相同，直接复用 hw_params。"""
    if f['RcEnable'] == 0:
        return hw_params(f, bw, bh)
    q, qmin, qmax = f['Qp'], f['QpMin'], f['QpMax']
    mul16 = (f['TargetBits'] * 16) // (bw * bh)
    if mul16 >= 0x100000:
        mul16 = 0x50000
    ctu = shr(mul16 * bw, 4)
    pos = 5 * ctu // 16
    neg = -pos
    bias = [u32(2 * neg), u32(neg), u32(pos), u32(2 * pos)] + [0x7FFFFFFF] * 5
    return dict(PicQp=q, Rc=u32(1 | (1 << 1) | (1 << 2) | (bw << 12)),
                RcQp=u32((QP_ROW_RANGE << 16) | (qmax << 20) | (qmin << 26)),
                RcTarget=mul16, Adj=[ADJ0_RC, ADJ1_H265], Bias=bias,
                RoiQpMin=qmin, RoiQpMax=qmax)


def print_hw(name, h):
    """按 CHECK_HW 的字段次序打印一行的期望值，十六进制可直接抄进单测。"""
    bias = ' '.join('0x%08X' % v for v in h['Bias'])
    print('%s: PicQp 0x%08X Rc 0x%08X RcQp 0x%08X RcTarget 0x%08X '
          'Adj0 0x%08X Adj1 0x%08X Bias %s RoiMin 0x%08X RoiMax 0x%08X'
          % (name, h['PicQp'], h['Rc'], h['RcQp'], h['RcTarget'],
             h['Adj'][0], h['Adj'][1], bias, h['RoiQpMin'], h['RoiQpMax']))


def hw265_rows():
    """test_hw_params_h265 逐行核对的决定与 CTU 数：缺省配置 60 帧序列的第 0、1
    帧的目标位数（CTU 30×17）与 4×4 CTU 的截断前后两行。"""
    frames = [
        dict(Qp=31, QpMin=10, QpMax=51, RcEnable=1, TargetBits=579710),
        dict(Qp=31, QpMin=10, QpMax=51, RcEnable=1, TargetBits=60491),
        dict(Qp=20, QpMin=0, QpMax=51, RcEnable=1, TargetBits=1048575),
        dict(Qp=20, QpMin=0, QpMax=51, RcEnable=1, TargetBits=1048576),
    ]
    blocks = [(30, 17), (30, 17), (4, 4), (4, 4)]
    return [(f, bw, bh, hw_params_h265(f, bw, bh))
            for f, (bw, bh) in zip(frames, blocks)]


# ---------------------------------------------------------------- 内容模型
POW6 = [256, 287, 323, 362, 406, 456]


def model_bits(qp, ft, cplx):
    """单测里的内容模型：e = 51 - qp；P = (C * POW6[e%6]) << (e/6) >> 8，I 帧再乘 5。"""
    e = 51 - qp
    v = (cplx * POW6[e % 6]) << (e // 6)
    v >>= 8
    if ft == FRAME_I:
        v *= 5
    return v


def frame_type_of(i, gop):
    if gop == 0:
        return FRAME_I if i == 0 else FRAME_P
    return FRAME_I if i % gop == 0 else FRAME_P


def run_seq(cfg, n, cplx_of):
    s = init_state(cfg)
    rows = []
    mbs = s['Mbs16']
    for i in range(n):
        ft = frame_type_of(i, cfg['GopLen'])
        f = frame_start(s, ft)
        bits = model_bits(f['Qp'], ft, cplx_of(i))
        code = frame_end(s, f, bits, f['Qp'] * mbs, mbs)
        assert code == OK
        rows.append((i, ft, f['Qp'], f['TargetBits'], bits))
    return s, rows


# ---------------------------------------------------------------- 自检
def selftest():
    assert cdiv(-7, 2) == -3 and cdiv(7, -2) == -3 and cdiv(-8, 2) == -4
    # default_bps：test_default_bps 的各行期望值（分数帧率、上下限、推不出）
    assert default_bps(1920, 1080, 30, 1) == 7776000
    assert default_bps(1280, 720, 30, 1) == 3456000
    assert default_bps(3840, 2160, 60, 1) == 62208000
    assert default_bps(1920, 1080, 30000, 1001) == 7768231
    assert default_bps(640, 480, 30000, 1001) == 1150849
    assert default_bps(16, 16, 1, 1) == BPS_MIN
    assert default_bps(8192, 8192, 120, 1) == BPS_MAX
    assert default_bps(0, 1080, 30, 1) == 0 and default_bps(8193, 1080, 30, 1) == 0
    assert default_bps(1920, 1080, 30, 65536) == 0
    # first_qp：1080p 8160 宏块，cnt = 7（0,200,...,8000 都不大于 8160）
    assert first_qp(579710, 8160) == QSCALE2QP[clip((8160 * 1680 - 350) // 579710, 4, 95)]
    # 窗口等价：与 MPP 的 MppDataV2 预置加更新逐步比较
    import random
    rnd = random.Random(1)
    size = 7
    v = [rnd.randrange(1000) for _ in range(size)]
    mpp = dict(val=list(v), size=size, pos_r=size, pos_pw=0, pos_w=0, ahead=0, sum=sum(v))
    ring = list(v)
    rs = sum(v)
    rp = 0
    for _ in range(50):
        t = rnd.randrange(1000)
        r = rnd.randrange(1000)
        # MPP 的预置：先写入本帧的目标位数
        if mpp['pos_r'] == size:
            mpp['pos_r'] -= 1
            mpp['sum'] -= mpp['val'][mpp['pos_pw']]
        mpp['val'][mpp['pos_pw']] = t
        mpp['sum'] += t
        mpp['pos_pw'] = (mpp['pos_pw'] + 1) % size
        mpp['pos_r'] += 1
        mpp['ahead'] += 1
        preset_sum = mpp['sum']
        assert preset_sum == rs - ring[rp] + t
        # MPP 的更新（ahead 非 0）：以实际位数覆盖预置的一格
        mpp['sum'] += r - mpp['val'][mpp['pos_w']]
        mpp['val'][mpp['pos_w']] = r
        mpp['pos_w'] = (mpp['pos_w'] + 1) % size
        mpp['ahead'] -= 1
        rs += r - ring[rp]
        ring[rp] = r
        rp = (rp + 1) % size
        assert rs == mpp['sum'] and ring == mpp['val']
    # HEVC 码率段：固定 QP 一支与 H.264 逐位相同；码率开时与 H.264 的差异各核一条
    # （aq_mode、偏差阈值第 0、3 项的倍数、qp_adj8、rc 的块数字段）。 hw265_rows 的
    # 四行是 venc_rc_test.c 提交的期望表，这里整行重算一遍防止漂移。
    f_cqp = dict(Qp=30, QpMin=30, QpMax=30, RcEnable=0, TargetBits=0)
    assert hw_params_h265(f_cqp, 30, 17) == hw_params(f_cqp, 30, 17)
    f = dict(Qp=31, QpMin=10, QpMax=51, RcEnable=1, TargetBits=579710)
    h265 = hw_params_h265(f, 30, 17)
    h264 = hw_params(f, 30, 17)
    assert h265['Rc'] == u32(1 | (1 << 1) | (1 << 2) | (30 << 12))
    assert h264['Rc'] == u32(1 | (1 << 1) | (30 << 12))
    assert h265['Adj'][1] == 0 and h264['Adj'][1] == 0x00008000
    neg = -(5 * shr(((f['TargetBits'] * 16) // (30 * 17)) * 30, 4) // 16)
    assert h265['Bias'][0] == u32(2 * neg) and h264['Bias'][0] == u32(4 * neg)
    for f, bw, bh, h in hw265_rows():
        assert h == hw_params_h265(f, bw, bh), (f, bw, bh, h)
    # 开发板实测 d3d12probe 1920x1080 4Mbps 30fps GOP60 第 0 帧 IDR 超标重编自检：
    # H.264 1,467,872 字节（11,742,976 位）与 HEVC 1,161,145 字节（9,289,160 位）
    # 均触发重编，PicQp 分别从 24 升至 33（修正量 576）与 32（修正量 544）。
    for real_bytes, want_ratio, want_qp, want_cur in (
        (1467872, 576, 33, 2240),
        (1161145, 544, 32, 2208),
    ):
        c4 = default_cfg(Mode=MODE_CBR, TargetBps=4000000, GopLen=60, Width=1920, Height=1080)
        s4 = init_state(c4)
        f4 = frame_start(s4, FRAME_I)
        assert f4['Qp'] == 24 and f4['TargetBits'] == 1159420 and f4['CurScaleQp'] == 1664
        code, need = reencode(s4, f4, real_bytes * 8)
        assert code == OK and need == 1
        assert f4['Ratio'] == want_ratio and f4['Qp'] == want_qp and f4['CurScaleQp'] == want_cur
    print('selftest ok')


if __name__ == '__main__':
    if '--hw-h265' in sys.argv[1:]:
        f_cqp = dict(Qp=30, QpMin=30, QpMax=30, RcEnable=0, TargetBits=0)
        print_hw('cqp_q30_30x17', hw_params_h265(f_cqp, 30, 17))
        for i, (f, bw, bh, h) in enumerate(hw265_rows()):
            print_hw('row%d_%dx%d' % (i, bw, bh), h)
    else:
        selftest()
