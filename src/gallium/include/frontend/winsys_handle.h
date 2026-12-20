
#ifndef _WINSYS_HANDLE_H_
#define _WINSYS_HANDLE_H_

#ifdef _WIN32
typedef void *HANDLE;
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* 全局共享句柄。Linux 上是 GEM flink 名；Windows 上是 D3DKMT 的 32 位全局共享
 * 句柄（D3D10 的 D3D10_RESOURCE_MISC_SHARED 与 D3D9Ex 的 pSharedHandle 给出这一
 * 种），跨进程有效、不是文件描述符，值放在 ->handle。 */
#define WINSYS_HANDLE_TYPE_SHARED 0
#define WINSYS_HANDLE_TYPE_KMS    1
#define WINSYS_HANDLE_TYPE_FD     2
/* Win32 handles serve the same purpose as FD, just on Windows, so alias the value */
#define WINSYS_HANDLE_TYPE_WIN32_HANDLE WINSYS_HANDLE_TYPE_FD
#define WINSYS_HANDLE_TYPE_SHMID   3
#define WINSYS_HANDLE_TYPE_D3D12_RES 4
#define WINSYS_HANDLE_TYPE_WIN32_NAME 5
#define WINSYS_HANDLE_TYPE_UNBACKED 5
/* WDDM 的 D3DKMT 分配句柄，只用于导入。不与 FD 共用取值：句柄是 32 位的
 * D3DKMT_HANDLE，放在 ->handle；分配大小放在 ->size；归属信息放在
 * ->wddm_owned 与 ->wddm_hrt_resource。只有 panfrost 的 resource_from_handle
 * （d3d10umd 的共享资源路径）生成和使用它。只在 _WIN32 下定义，非 Windows 的
 * 头文件（以及下面的结构布局）与上游逐字节相同。 */
#ifdef _WIN32
#define WINSYS_HANDLE_TYPE_WDDM_ALLOCATION 6
/* D3D11 纹理的两种共享句柄，只用于导入，只有 zink 的内存对象导入使用：
 * 7 是 NT 句柄（IDXGIResource1::CreateSharedHandle 取得，持有一个引用，导入方
 * 关掉自己打开的那一份），8 是全局共享句柄（IDXGIResource::GetSharedHandle
 * 取得，32 位值，不持引用、不能关闭）。两者都只用于把 D3D11 纹理交给一张
 * 图像，缓冲没有对应的句柄类型。只在 _WIN32 下定义，非 Windows 的头文件与
 * 下面的结构布局与上游逐字节相同。 */
#define WINSYS_HANDLE_TYPE_D3D11_TEXTURE 7
#define WINSYS_HANDLE_TYPE_D3D11_TEXTURE_KMT 8
/* WDDM 共享资源的描述块（定义见 src/panfrost/lib/kmod/pan_wddm_shared_desc.h），
 * 这里只用指针。 */
struct pan_wddm_shared_desc;
#endif

/**
 * For use with pipe_screen::{resource_from_handle|resource_get_handle}.
 */
struct winsys_handle
{
   /**
    * Input for resource_from_handle, valid values are
    * WINSYS_HANDLE_TYPE_SHARED or WINSYS_HANDLE_TYPE_FD.
    * Input to resource_get_handle,
    * to select handle for kms, flink, or prime.
    */
   unsigned type;
   /**
    * Input for resource_get_handle, allows to export the offset
    * of a specific layer of an array texture.
    */
   unsigned layer;
   /**
    * Input for resource_get_handle, allows to export of a specific plane of a
    * texture.
    */
   unsigned plane;
   /**
    * Input to resource_from_handle.
    * Output for resource_get_handle.
    */
#ifdef _WIN32
   HANDLE handle;
#else
   unsigned handle;
#endif
   /**
    * Row stride
    * Input to texture_from_handle.
    * Output for texture_from_handle.
    */
   unsigned stride;
   /**
    * Array layer stride
    * Input to texture_from_handle.
    * Output for texture_from_handle.
    */
   unsigned array_stride;
   /**
    * 3D slice stride
    * Input to texture_from_handle.
    * Output for texture_from_handle.
    */
   unsigned image_stride;
   /**
    * Input to texture_from_handle.
    * Output for texture_from_handle.
    */
   unsigned offset;

   /**
    * Input to resource_from_handle.
    * Output from resource_get_handle.
    */
   uint64_t format;

   /**
    * Input to resource_from_handle.
    * Output from resource_get_handle.
    */
   uint64_t modifier;

   union
   {
      /**
       * Input to resource_from_handle.
       * Output for resource_get_handle.
       */
      void *com_obj;

      /**
       * String name for an object.
       * Input to resource_from_handle.
       */
      const void *name;
   };

   /**
    * Total size of the object.
    * Output for resource_get_handle.
    * resource_from_handle 的输入（WINSYS_HANDLE_TYPE_WDDM_ALLOCATION）：
    * 分配大小，单位字节，等于行距乘以行数。
    */
   uint64_t size;

#ifdef _WIN32
   /* 只在 resource_from_handle 的输入为 WINSYS_HANDLE_TYPE_WDDM_ALLOCATION 时有意义。
    * wddm_owned 为 1：分配由调用方自己经 pfnAllocateCb 建立，hResource 为
    * wddm_hrt_resource（建立方，最后一次释放时按资源调用 Deallocate2）；为 0：
    * 分配由运行时打开（打开方，最后一次释放时只调用 Unlock2）。 */
   unsigned wddm_owned;
   void *wddm_hrt_resource;

   /* 只对以 WINSYS_HANDLE_TYPE_WDDM_ALLOCATION 传给 resource_from_handle 的
    * 借用导入（wddm_owned = 0）有意义：1 = 该分配只能放在扫描段，kmod 的驻留
    * 管理因此给它固定的 1 s 宽限期。打开方从分配的私有数据（UmdPolicy.h 的
    * AllocPrivScanoutOnly）算出这一位，没有这份信息时传 0。 */
   unsigned wddm_scanout_only;

   /* 非空 = D3D 用户态驱动按描述块（src/panfrost/lib/kmod/pan_wddm_shared_desc.h
    * 的 struct pan_wddm_shared_desc，已过它的核对）打开一份共享资源。导入方用两个
    * 前端共用的布局函数（pan_wddm_shared_layout）重算布局，把 ->stride（描述块的
    * 行距）当作显式行距、按 strict 口径落位（AFBC 也按这个行距，不按宽度重算），
    * 再用 pan_wddm_shared_layout_check 把描述块与重算的布局逐项核对。指针只在
    * resource_from_handle 调用期间读。空 = 布局只看 ->stride（其余各条路径）。 */
   const struct pan_wddm_shared_desc *wddm_shared_desc;
#endif
};

#ifdef __cplusplus
}
#endif

#endif /* _WINSYS_HANDLE_H_ */
