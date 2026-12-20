/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：GL-ZINK-DXI

#ifndef STW_EXT_DXINTEROP_H
#define STW_EXT_DXINTEROP_H

/*
 * WGL_NV_DX_interop 与 WGL_NV_DX_interop2 的内部结构。
 *
 * 对外的 8 个入口由 wglext.h 声明，本头只写入口之间共用的结构、进程级状态
 * 与辅助函数。互操作设备与互操作对象都是本前端分配的结构，入口返回的句柄
 * 就是结构指针；结构头放魔数，用来认出别的设备或对象（ERROR_INVALID_DATA）。
 * 无效指针按规范属未定义行为，不做额外防护。
 *
 * 判定（访问方式、GL 类型与 D3D 资源的对应、错误码名）在
 * stw_dxinterop_rules.h 的纯函数里。
 */

#include <windows.h>
#include <unknwn.h>

#include <stdbool.h>

#include <GL/gl.h>

#include "stw_dxinterop_rules.h"

#ifdef __cplusplus
extern "C" {
#endif

#define STW_DXINTEROP_DEVICE_MAGIC 0x44584944u /* 'DXID' */
#define STW_DXINTEROP_OBJECT_MAGIC 0x4458494Fu /* 'DXIO' */

struct stw_dxinterop_device;

/* 一个已注册的 GL 对象与 D3D 资源的对应。链表挂在所属设备下。 */
struct stw_dxinterop_object {
   unsigned magic;
   struct stw_dxinterop_device *device;

   /* 注册时传入的 D3D 资源。规范指针（QueryInterface(IID_IUnknown) 的结果），
    * 已 AddRef，注销时 Release；共享句柄表用同一个指针作键。 */
   IUnknown *resource;

   struct stw_dxinterop_object *next;
};

/* 一台互操作设备。 */
struct stw_dxinterop_device {
   unsigned magic;
   enum stw_dxinterop_api api;

   /* 设备的 COM 引用。按 api 转回具体接口；已 AddRef，关设备时 Release。 */
   IUnknown *device;

   LUID luid;

   struct stw_dxinterop_object *objects;

   struct stw_dxinterop_device *next;
};

/* 拒绝的原因。同一原因只在第一次出现时写出，此后只计数：开发板测试串行
 * 进行，日志不能被同一条重复行占满。 */
enum stw_dxinterop_failure {
   STW_DXINTEROP_FAILURE_DEVICE_NULL = 0,
   STW_DXINTEROP_FAILURE_DEVICE_TYPE,
   STW_DXINTEROP_FAILURE_DEVICE_LUID,
   STW_DXINTEROP_FAILURE_DEVICE_LUID_MISMATCH,
   STW_DXINTEROP_FAILURE_DEVICE_HANDLE,
   STW_DXINTEROP_FAILURE_NO_CONTEXT,
   STW_DXINTEROP_FAILURE_RESOURCE_NULL,
   STW_DXINTEROP_FAILURE_NAME,
   STW_DXINTEROP_FAILURE_GL_TYPE,
   STW_DXINTEROP_FAILURE_ACCESS,
   STW_DXINTEROP_FAILURE_OBJECT_HANDLE,
   STW_DXINTEROP_FAILURE_OBJECT_DEVICE,
   STW_DXINTEROP_FAILURE_SHARE_RESOURCE_NULL,
   STW_DXINTEROP_FAILURE_SHARE_RESOURCE_IDENTITY,
   STW_DXINTEROP_FAILURE_SHARE_HANDLE_NULL,
   STW_DXINTEROP_FAILURE_SHARE_DUPLICATE,
   STW_DXINTEROP_FAILURE_SHARE_REGISTERED,
   STW_DXINTEROP_FAILURE_ALLOC,
   /* 五个 UNIMPLEMENTED_* 原因值为编号稳定保留：三条路线都已接上，本版没有代码
    * 产生它们；名称表里的文字是历史值，不表示现状。 */
   STW_DXINTEROP_FAILURE_UNIMPLEMENTED_REGISTER,
   STW_DXINTEROP_FAILURE_UNIMPLEMENTED_UNREGISTER,
   STW_DXINTEROP_FAILURE_UNIMPLEMENTED_ACCESS,
   STW_DXINTEROP_FAILURE_UNIMPLEMENTED_LOCK,
   STW_DXINTEROP_FAILURE_UNIMPLEMENTED_UNLOCK,
   STW_DXINTEROP_FAILURE_COUNT,
};

/* 本次失败是否要写出。第一次遇到该原因返回 true，此后返回 false 并只计数。 */
bool
stw_dxinterop_failure_first(enum stw_dxinterop_failure failure);

/* 原因的名字，用于关设备时报告被抑制的次数。 */
const char *
stw_dxinterop_failure_name(enum stw_dxinterop_failure failure);

/* 统计被抑制的次数并各写一行。关设备时调用。 */
void
stw_dxinterop_report_suppressed(void);

/* 进程级的设备表、共享句柄表与失败计数共用一把锁。锁不可重入。 */
void
stw_dxinterop_lock(void);

void
stw_dxinterop_unlock(void);

/* 句柄是否指向一台已登记的设备。调用者须持锁。 */
bool
stw_dxinterop_device_known_locked(const struct stw_dxinterop_device *dev);

/* 设备是否拥有该对象。调用者须持锁。 */
bool
stw_dxinterop_device_owns_object_locked(const struct stw_dxinterop_device *dev,
                                        const struct stw_dxinterop_object *object);

#ifdef __cplusplus
}
#endif

#endif /* STW_EXT_DXINTEROP_H */
