// Copyright 2022 Red Hat.
// SPDX-License-Identifier: MIT

use std::ops::Rem;

pub fn gcd<T>(mut a: T, mut b: T) -> T
where
    T: Copy + Default + PartialEq,
    T: Rem<Output = T>,
{
    let mut c = a % b;
    while c != T::default() {
        a = b;
        b = c;
        c = a % b;
    }

    b
}

#[test]
fn gcd_test() {
    assert_eq!(gcd(5, 15), 5);
    assert_eq!(gcd(7, 15), 1);
    assert_eq!(gcd(60, 45), 15);
}

// 一次派发要切成多次提交时，各维每次提交的工作组数。
//
// 用途：Windows 上一个提交在 GPU 上连续执行超过系统的超时检测时间（缺省 2 s），而节点上
// 这段时间没有别的完成时，系统复位节点并把上下文置成错误态。派发的线程数超过
// max_threads 时按返回的步长切开，每段一个提交，段与段之间有完成上报。
//
// 规则：
//   - 每段线程数（工作组数 × threads_per_group）不超过 max_threads；一个工作组的线程数
//     已经超过上限时每段一个工作组。
//   - 从最高维起收缩，低维尽量保持整行：同一段里的工作组在内存里相邻。
//   - 不超过上限、或 max_threads 为 0（不限）时原样返回 hw_max，调用方的循环与不切时相同。
// grid 以工作组计；hw_max 是硬件每维的工作组数上限，各项不小于 1。
pub fn launch_grid_steps(
    grid: [usize; 3],
    threads_per_group: usize,
    hw_max: [usize; 3],
    max_threads: usize,
) -> [usize; 3] {
    let mut steps = hw_max;
    if max_threads == 0 {
        return steps;
    }

    // 低于 dims 的各维在一段里的工作组数
    let groups_below = |steps: &[usize; 3], dims: usize| -> u128 {
        (0..dims)
            .map(|i| grid[i].min(steps[i]).max(1) as u128)
            .product()
    };

    let threads_per_group = threads_per_group.max(1);
    if groups_below(&steps, 3) * threads_per_group as u128 <= max_threads as u128 {
        return steps;
    }

    let budget = (max_threads / threads_per_group).max(1);
    for i in (0..3).rev() {
        let below = groups_below(&steps, i);
        if below >= budget as u128 {
            steps[i] = 1;
        } else {
            steps[i] = (budget / below as usize).clamp(1, hw_max[i]);
            break;
        }
    }

    steps
}

// 按 launch_grid_steps 的步长，一次派发切成的提交数
pub fn launch_grid_pieces(grid: [usize; 3], steps: [usize; 3]) -> usize {
    (0..3).map(|i| grid[i].div_ceil(steps[i])).product()
}

#[cfg(test)]
mod launch_grid_steps_test {
    use super::*;

    const HW_MAX: [usize; 3] = [65535; 3];
    const MAX_THREADS: usize = 1 << 24;

    // 一段的线程数上界
    fn piece_threads(grid: [usize; 3], steps: [usize; 3], threads_per_group: usize) -> usize {
        (0..3).map(|i| grid[i].min(steps[i])).product::<usize>() * threads_per_group
    }

    // 开发板实测：16383×16384 的 r8g8b8a8_unorm 图像（1,073,741,824 字节），工作组 1×1024，
    // 即 16383×16×1 个工作组、268,419,072 个线程。一次提交时这个作业在 GPU 上 2 s 没有
    // 完成，被系统复位。
    #[test]
    fn board_16383x16384_local_1x1024() {
        let grid = [16383, 16, 1];
        let steps = launch_grid_steps(grid, 1024, HW_MAX, MAX_THREADS);

        assert_eq!(steps, [65535, 1, 1]);
        assert_eq!(launch_grid_pieces(grid, steps), 16);
        assert_eq!(piece_threads(grid, steps, 1024), 16_776_192);
    }

    // 开发板实测：同一轮里 8191×16384 与 16383×8192（各约 1.34 亿线程）一次提交用了
    // 1.80 s 与 1.84 s，离超时不到 0.2 s，也要切开。
    #[test]
    fn board_half_size_is_split() {
        let grid = [8191, 16, 1];
        let steps = launch_grid_steps(grid, 1024, HW_MAX, MAX_THREADS);
        assert_eq!(steps, [65535, 2, 1]);
        assert_eq!(launch_grid_pieces(grid, steps), 8);
        assert!(piece_threads(grid, steps, 1024) <= MAX_THREADS);

        let grid = [16383, 8, 1];
        let steps = launch_grid_steps(grid, 1024, HW_MAX, MAX_THREADS);
        assert_eq!(steps, [65535, 1, 1]);
        assert_eq!(launch_grid_pieces(grid, steps), 8);
    }

    // 开发板实测：16384×16383 的图像、工作组 1024×1（16×16383×1 个工作组），线程数同样
    // 超过上限。
    #[test]
    fn board_16384x16383_local_1024x1() {
        let grid = [16, 16383, 1];
        let steps = launch_grid_steps(grid, 1024, HW_MAX, MAX_THREADS);

        assert_eq!(steps, [65535, 1024, 1]);
        assert_eq!(launch_grid_pieces(grid, steps), 16);
        assert_eq!(piece_threads(grid, steps, 1024), MAX_THREADS);
    }

    // 不超过上限的派发步长不变：4096×4096 个线程恰好等于上限。
    #[test]
    fn at_or_below_limit_is_unchanged() {
        assert_eq!(launch_grid_steps([4096, 4096, 1], 1, HW_MAX, MAX_THREADS), HW_MAX);
        assert_eq!(launch_grid_steps([4, 4096, 1], 1024, HW_MAX, MAX_THREADS), HW_MAX);
        assert_eq!(launch_grid_steps([1, 1, 1], 1, HW_MAX, MAX_THREADS), HW_MAX);
        // 超过硬件每维上限、线程数不超过上限：仍只按硬件上限切
        assert_eq!(launch_grid_steps([70000, 1, 1], 1, HW_MAX, MAX_THREADS), HW_MAX);
        assert_eq!(launch_grid_pieces([70000, 1, 1], HW_MAX), 2);
    }

    // 上限为 0 表示不限
    #[test]
    fn zero_limit_disables_the_split() {
        assert_eq!(launch_grid_steps([16383, 16, 1], 1024, HW_MAX, 0), HW_MAX);
    }

    // 最低维一行就超过上限时，行内也切开
    #[test]
    fn a_single_row_is_split() {
        let grid = [65535, 65535, 1];
        let steps = launch_grid_steps(grid, 1024, HW_MAX, MAX_THREADS);
        assert_eq!(steps, [16384, 1, 1]);
        assert_eq!(launch_grid_pieces(grid, steps), 4 * 65535);
    }

    // 一个工作组的线程数已超过上限：每段一个工作组；三维都参与
    #[test]
    fn degenerate_inputs() {
        assert_eq!(launch_grid_steps([4, 4, 4], 1024, HW_MAX, 512), [1, 1, 1]);
        assert_eq!(launch_grid_steps([4, 4, 4], 0, HW_MAX, 32), [65535, 65535, 2]);
        assert_eq!(launch_grid_steps([4, 4, 4], 1, HW_MAX, 8), [65535, 2, 1]);
        // 空派发不切，调用方的循环一次也不执行
        assert_eq!(launch_grid_pieces([0, 16, 1], HW_MAX), 0);
    }
}

pub struct SetBitIndices<T> {
    val: T,
}

impl<T> SetBitIndices<T> {
    pub fn from_msb(val: T) -> Self {
        Self { val }
    }
}

impl Iterator for SetBitIndices<u32> {
    type Item = u32;

    fn next(&mut self) -> Option<Self::Item> {
        if self.val == 0 {
            None
        } else {
            let pos = u32::BITS - self.val.leading_zeros() - 1;
            self.val ^= 1 << pos;
            Some(pos)
        }
    }
}

impl ExactSizeIterator for SetBitIndices<u32> {
    fn len(&self) -> usize {
        self.val.count_ones() as usize
    }
}
