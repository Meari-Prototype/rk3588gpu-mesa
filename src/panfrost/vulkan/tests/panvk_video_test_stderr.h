/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 视频主机单测的 stderr 改接：进程一开头把 fd 2 改接到一个临时文件，进程结束时
 * 把它整份回放到原来的 stderr。
 *
 * 为什么要改接：mesa 日志在 Windows 上同时写 stderr（src/util/log.c）。stderr 接的
 * 是 meson test 的管道时，读端一停，管道写满后写日志的线程就阻塞在 fprintf 里——
 * 视频队列的工作线程每帧写一行，写完才信号这一段的 X。单测按墙钟等 X 到点
 * （panvk_video_enc_exec_test.c 的 wait_segment，10 秒）、或对整段等待计时
 * （panvk_video_queue_test.c 的 test_fence_wait_limit），量到的就成了管道的停顿，
 * 而不是被测代码。改接到临时文件以后，写日志不再依赖外部读端；日志内容照旧进
 * meson 的日志，只是挪到进程结束时才出现。
 *
 * 用法：main 第一步调 video_test_stderr_begin()，打总结行之前调
 * video_test_stderr_replay()；中途 return 或 exit 由 atexit 回放。进程崩溃或
 * abort() 时 atexit 不跑，日志留在临时文件里：要看时单跑 exe。
 *
 * 与单测里的日志捕获（cap_begin/cap_end）可以嵌套：它们存下与恢复的是"当时的
 * fd 2"，改接后就是这个临时文件。
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

#ifndef PANVK_VIDEO_TEST_STDERR_H
#define PANVK_VIDEO_TEST_STDERR_H

#include <io.h>
#include <stdio.h>
#include <stdlib.h>

/* 改接前的 fd 2 的副本；-1 表示没有改接或已经回放过 */
static int video_test_stderr_saved = -1;
/* 改接期间 fd 2 写进的临时文件（二进制打开，改接期间不加 CR） */
static FILE *video_test_stderr_file;
/* 回放缓冲：64 KiB 一块 */
static char video_test_stderr_buf[65536];

/* 把 fd 2 接回原来的 stderr，再把临时文件整份写过去。可重入：已经回放过时直接
 * 返回（main 末尾显式调一次，atexit 再进来一次）。 */
static inline void
video_test_stderr_replay(void)
{
   size_t n;

   if (video_test_stderr_saved < 0)
      return;

   fflush(stderr);
   _dup2(video_test_stderr_saved, _fileno(stderr));
   _close(video_test_stderr_saved);
   video_test_stderr_saved = -1;

   if (video_test_stderr_file == NULL)
      return;

   rewind(video_test_stderr_file);
   while ((n = fread(video_test_stderr_buf, 1, sizeof(video_test_stderr_buf),
                     video_test_stderr_file)) > 0)
      fwrite(video_test_stderr_buf, 1, n, stderr);
   fflush(stderr);

   fclose(video_test_stderr_file);
   video_test_stderr_file = NULL;
}

/* 把 fd 2 改接到一个临时文件，并登记进程结束时回放。任何一步失败都按单测的
 * 写法打一行 FAIL 退出。 */
static inline void
video_test_stderr_begin(void)
{
   fflush(stderr);

   video_test_stderr_file = tmpfile();
   if (video_test_stderr_file == NULL) {
      printf("FAIL: stderr redirect setup\n");
      exit(1);
   }

   video_test_stderr_saved = _dup(_fileno(stderr));
   if (video_test_stderr_saved < 0) {
      printf("FAIL: stderr redirect setup\n");
      exit(1);
   }

   if (_dup2(_fileno(video_test_stderr_file), _fileno(stderr)) != 0) {
      _close(video_test_stderr_saved);
      video_test_stderr_saved = -1;
      printf("FAIL: stderr redirect setup\n");
      exit(1);
   }

   if (atexit(video_test_stderr_replay) != 0) {
      video_test_stderr_replay();
      printf("FAIL: stderr redirect setup\n");
      exit(1);
   }
}

#endif /* PANVK_VIDEO_TEST_STDERR_H */
