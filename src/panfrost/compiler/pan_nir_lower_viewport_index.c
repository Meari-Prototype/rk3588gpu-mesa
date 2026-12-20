/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 多视口：视口变换按视口号取参数，片元阶段按视口号判该视口的裁剪框。
 *
 * Mali 没有视口结构。编译器在后处理（bifrost_postprocess_nir）里用
 * nir_lower_viewport_transform 把位置输出改成屏幕坐标，读 load_viewport_scale 与
 * load_viewport_offset 两条系统值，驱动把它们降成 0 号视口的一组值。程序写了视口号
 * （VARYING_SLOT_VIEWPORT）时每个图元的视口可以不同，驱动在内存里放一张视口数组，
 * 这两条读改成按视口号从数组取一条记录。D3D11 功能规范 15.8.1 与 Vulkan 规范都只
 * 规定越界的视口号如何处理，不限制着色器怎样算出视口号
 * [参考: ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm]。
 *
 * 次序由编译器保证，不在降低时补救：后处理在视口变换之前调
 * pan_nir_order_position_after_viewport_index，把位置与视口号两项输出都改成"临时
 * 变量 + 程序末尾一次写"，视口号的写排在位置的写之前。视口变换插在位置的写之前，
 * 于是视口号的值在任何控制流、任何算法（含内存读、纹理）下都先于两条视口读算好。
 * 位置的写排在最后与 nir_move_output_stores_to_end 的做法相同
 * [参考: src/compiler/nir/nir_move_output_stores_to_end.c]。视口变换之后的两步
 * （pan_nir_lower_noperspective_vs 挪动输出写、pan_nir_lower_store_component 重拼
 * 输出写的源）会让视口号写的源变成排在两条读之后的 mov；降低时顺着 mov 取到之前
 * 算好的值（见 lower_viewport_load）。
 *
 * 数组的地址与活动条数怎样读取由驱动决定（Vulkan 驱动是推常量，gallium 驱动是系统值
 * UBO），以回调传入；记录的格式、越界规则与读取的写法只在本文件。
 */
// 文档：VK-RAST-VPORT、UMC-CC-COMP

#include "pan_nir.h"
#include "util/log.h"
#include "util/u_atomic.h"

/* 是不是写 slot 这一项输出的 store_output */
static bool
store_is_slot(const nir_intrinsic_instr *intr, gl_varying_slot slot)
{
   return intr->intrinsic == nir_intrinsic_store_output &&
          nir_intrinsic_io_semantics(intr).location == slot;
}

/* 一条输出写的形态认得：值是 32 位、不占 16 位 varying、槽内偏移（第 offset_src 个源）
 * 是常量 0。位置写可以有多个分量；其余输出写还要求是一个分量、从分量 0。不分视图
 * 写槽内偏移是第二个源，按视图的写是第三个源。 */
static bool
store_form_known(const nir_intrinsic_instr *intr, unsigned offset_src, bool pos)
{
   return nir_src_is_const(intr->src[offset_src]) &&
          nir_src_as_uint(intr->src[offset_src]) == 0 &&
          intr->src[0].ssa->bit_size == 32 &&
          !nir_intrinsic_io_semantics(intr).high_16bits &&
          (pos || (nir_intrinsic_component(intr) == 0 &&
                   intr->src[0].ssa->num_components == 1));
}

/* 一个顶点程序里位置与视口号两项输出的写。形态不认识的写也计数，另记一位。 */
struct order_state {
   unsigned pos_stores;
   unsigned vp_stores;
   bool pos_unsupported;
   bool vp_unsupported;
   bool vp_all_zero;
   nir_intrinsic_instr *pos_template;
   nir_intrinsic_instr *vp_template;
};

static void
order_gather(nir_function_impl *impl, struct order_state *st)
{
   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;

         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
         const bool pos = store_is_slot(intr, VARYING_SLOT_POS);
         const bool vp = store_is_slot(intr, VARYING_SLOT_VIEWPORT);

         if (!pos && !vp)
            continue;

         const bool known = store_form_known(intr, 1, pos);

         if (pos) {
            st->pos_stores++;
            st->pos_template = intr;
            st->pos_unsupported |= !known;
            continue;
         }

         st->vp_stores++;
         st->vp_template = intr;
         st->vp_unsupported |= !known;

         if (!known) {
            st->vp_all_zero = false;
            continue;
         }

         nir_scalar s =
            nir_scalar_chase_movs(nir_get_scalar(intr->src[0].ssa, 0));
         if (!nir_scalar_is_const(s) || nir_scalar_as_uint(s) != 0)
            st->vp_all_zero = false;
      }
   }
}

/* 把一条位置写改写为写临时变量。分量不从 0、或只写几个分量时，按分量号放进四分量的
 * 向量，写掩码随之移位；其余分量不写。 */
static void
pos_store_to_var(nir_builder *b, nir_intrinsic_instr *intr, nir_variable *var)
{
   const unsigned comp = nir_intrinsic_component(intr);
   const unsigned n = intr->src[0].ssa->num_components;
   nir_def *chans[4];

   b->cursor = nir_before_instr(&intr->instr);

   for (unsigned i = 0; i < 4; i++) {
      if (i >= comp && i < comp + n)
         chans[i] = nir_channel(b, intr->src[0].ssa, i - comp);
      else
         chans[i] = nir_undef(b, 1, 32);
   }

   nir_store_var(b, var, nir_vec(b, chans, 4),
                 (nir_intrinsic_write_mask(intr) << comp) & 0xf);
   nir_instr_remove(&intr->instr);
}

bool
pan_nir_order_position_after_viewport_index(nir_shader *nir)
{
   if (nir->info.stage != MESA_SHADER_VERTEX ||
       !(nir->info.outputs_written & VARYING_BIT_VIEWPORT))
      return false;

   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   struct order_state st = { .vp_all_zero = true };

   order_gather(impl, &st);

   /* 没写位置的程序（例如只做流输出）没有视口变换；视口号恒为 0 时两条视口读与
    * 0 号视口的系统值等价，降低一步不做（pan_nir_lower_viewport_index 也不改它），
    * 次序无关，NIR 不动。 */
   if (st.pos_stores == 0 || st.vp_stores == 0 || st.vp_all_zero)
      return false;

   if (st.pos_unsupported || st.vp_unsupported) {
      static uint32_t log_cnt;
      const uint32_t n = p_atomic_inc_return(&log_cnt);

      if (n <= 8 || (n % 64) == 0)
         mesa_loge("pan: vertex shader %s writes the position or the viewport "
                   "index with a non-zero slot offset, a 16-bit value or a "
                   "vector viewport index; output order is not changed and the "
                   "viewport index lowering will reject it (#%u)",
                   nir->info.name ? nir->info.name : "(unnamed)", n);
      return false;
   }

   const nir_alu_type pos_type = nir_intrinsic_src_type(st.pos_template);
   const nir_alu_type vp_type = nir_intrinsic_src_type(st.vp_template);
   const nir_io_semantics pos_sem = nir_intrinsic_io_semantics(st.pos_template);
   const nir_io_semantics vp_sem = nir_intrinsic_io_semantics(st.vp_template);
   const unsigned pos_base = nir_intrinsic_base(st.pos_template);
   const unsigned vp_base = nir_intrinsic_base(st.vp_template);
   unsigned pos_mask = 0;

   nir_variable *pos_var =
      nir_local_variable_create(impl, glsl_vec4_type(), "pan_position_out");
   nir_variable *vp_var =
      nir_local_variable_create(impl, glsl_uint_type(), "pan_viewport_index_out");

   nir_builder b = nir_builder_create(impl);

   /* 没有走到视口号写的路径按 0 号视口：规范只说值未定义，取 0 与不写视口号的程序
    * 一致。 */
   b.cursor = nir_before_impl(impl);
   nir_store_var(&b, vp_var, nir_imm_int(&b, 0), 0x1);

   nir_foreach_block(block, impl) {
      nir_foreach_instr_safe(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;

         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

         if (store_is_slot(intr, VARYING_SLOT_POS)) {
            pos_mask |= (nir_intrinsic_write_mask(intr)
                         << nir_intrinsic_component(intr)) & 0xf;
            pos_store_to_var(&b, intr, pos_var);
         } else if (store_is_slot(intr, VARYING_SLOT_VIEWPORT)) {
            b.cursor = nir_before_instr(instr);
            nir_store_var(&b, vp_var, intr->src[0].ssa, 0x1);
            nir_instr_remove(instr);
         }
      }
   }

   /* 末尾先写视口号、再写位置。视口变换插在位置的写之前，读到的视口号就是这条写的
    * 源值。 */
   b.cursor = nir_after_impl(impl);
   nir_store_output(&b, nir_load_var(&b, vp_var), nir_imm_int(&b, 0),
                    .base = vp_base, .component = 0, .write_mask = 0x1,
                    .src_type = vp_type, .io_semantics = vp_sem);
   nir_store_output(&b, nir_load_var(&b, pos_var), nir_imm_int(&b, 0),
                    .base = pos_base, .component = 0,
                    .write_mask = pos_mask,
                    .src_type = pos_type, .io_semantics = pos_sem);

   nir_progress(true, impl, nir_metadata_control_flow);

   /* 两个临时变量化成 SSA 值（分支里的写在汇合处成为 phi），不留 deref 给后端 */
   nir_lower_vars_to_ssa(nir);
   nir_remove_dead_variables(nir, nir_var_function_temp, NULL);
   return true;
}

/* def 是否在 use 之前算好：同块看指令次序，跨块看支配关系 */
static bool
def_dominates_instr(nir_def *def, nir_instr *use)
{
   nir_instr *def_instr = nir_def_instr(def);

   if (def_instr->block != use->block)
      return nir_block_dominates(def_instr->block, use->block);

   for (nir_instr *it = nir_instr_prev(use); it != NULL; it = nir_instr_prev(it)) {
      if (it == def_instr)
         return true;
   }

   return false;
}

nir_def *
pan_nir_viewport_array_index(nir_builder *b, nir_def *index, nir_def *count)
{
   return nir_bcsel(b, nir_ult(b, index, count), index, nir_imm_int(b, 0));
}

struct lower_vs_state {
   const struct pan_nir_viewport_array *array;
   nir_def *index;
   bool order_broken;
};

static bool
lower_viewport_load(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   struct lower_vs_state *st = data;
   unsigned half;

   switch (intr->intrinsic) {
   case nir_intrinsic_load_viewport_scale:
      half = PAN_NIR_VIEWPORT_RECORD_SCALE;
      break;
   case nir_intrinsic_load_viewport_offset:
      half = PAN_NIR_VIEWPORT_RECORD_OFFSET;
      break;
   default:
      return false;
   }

   b->cursor = nir_before_instr(&intr->instr);

   /* 视口号的值已经排在两条读之前算好，但写视口号的那条 store_output 的源可能是排在
    * 读之后的一条 mov：后处理在视口变换之后还有两步改动输出的写——
    * pan_nir_lower_noperspective_vs 把位置之前的输出写都挪到位置的写之后，
    * pan_nir_lower_store_component 在每条输出写之前把源重拼成一个向量（单分量时是
    * 一条 mov）。降低之前的 nir_opt_copy_prop（gallium 驱动在系统值降低开头调）只能
    * 消掉源是标量的 mov；源取向量的一个分量时（gallium 几何链 rast 段从顶点输出缓冲
    * 按四分量读回视口号）mov 留下。mov 不改
    * 值，顺着 mov 取到它的来源，在读之前取同一个分量。 */
   if (!def_dominates_instr(st->index, &intr->instr)) {
      nir_scalar s = nir_scalar_chase_movs(nir_get_scalar(st->index, 0));

      /* 来源本身也在读之后：后处理排好的次序被打乱了，这是编译器的缺陷 */
      if (!def_dominates_instr(s.def, &intr->instr)) {
         st->order_broken = true;
         return false;
      }

      /* 新取的分量排在第一条读之前，同一程序里的第二条读直接用它 */
      st->index = nir_channel(b, s.def, s.comp);
   }

   nir_def *array = st->array->load_addr(b, st->array->data);
   nir_def *count = st->array->load_count(b, st->array->data);
   nir_def *index = pan_nir_viewport_array_index(b, st->index, count);

   /* 地址 = 数组 + 下标 × 记录长度 + 半条在记录里的偏移 */
   nir_def *offset = nir_iadd_imm(
      b, nir_imul_imm(b, index, PAN_NIR_VIEWPORT_RECORD_SIZE), half);
   nir_def *addr = nir_iadd(b, array, nir_u2u64(b, offset));

   /* 一个半条 16 字节，一次读四个分量、取前三个。数组按 16 字节对齐分配，两个半条的
    * 地址都按 16 字节对齐：对齐量写 16、对齐偏移写 0（半条偏移不能写进 align_offset，
    * 它必须小于对齐量）。 */
   nir_def *rec = nir_load_global(b, 4, 32, addr, .align_mul = 16,
                                  .align_offset = 0);

   nir_def_replace(&intr->def,
                   nir_trim_vector(b, rec, intr->def.num_components));
   return true;
}

/* ---- 多视图渲染：按视图取视口号 ----------------------------------------------
 *
 * nir_lower_multiview 把顶点着色器的函数体包进按视图的循环，每个视图各写一份输出
 * （store_per_view_output，第二个源是视图号）。每个视图可以写不同的视口号（D3D12 的
 * 视图实例化按视口表逐视图给出），于是每条位置的写要用"同一个视图写下的视口号"取
 * 视口记录，不能像不分视图的程序那样全程序只认一个值。不分视图的那一段不认按视图的
 * 写：这种程序在它看来没有视口号写，各视图的位置都按 0 号视口的系统值变换。
 *
 * 驱动经 array->per_view 要求按视图。pan_nir_lower_viewport_index 收集到按视图的视
 * 口号写、且不是全部写常量 0 时走下面的一段（lower_viewport_index_per_view），其余
 * 情形与不分视图的程序同一条路。做法：
 *   - 收集每个视图的视口号写，取它写的值；
 *   - 每条视口读顺着使用找到以它为输入的那条位置写，按那条写的视图号取视口号；
 *   - 把视口号的值取到这条读之前，再交给两个段共用的 lower_viewport_load 取记录。
 *
 * 输出转临时变量之后，位置的拷贝与视口号的拷贝都在程序末尾的同一个块里，位置的
 * 在前；视口号是从函数内的临时数组读出来的一条 load_deref，排在视口读之后。临时
 * 数组只在循环体里写过，循环这时已经结束，这个块里读之前也没有再写，所以在视口读
 * 之前照它的 deref 链再读一次就是同一个值。
 *
 * 分不出某条视口读属于哪个视图的位置写、或那个视图的视口号取不到读之前时，这条读
 * 不改（驱动把它降成 0 号视口的系统值），与不分视图的程序次序不对时的处理相同。
 */

/* nir_lower_multiview 的视图掩码是 32 位，视图号最多到 31。 */
#define PAN_NIR_MAX_VIEWS 32u

/* 每个视图写下的视口号 */
struct per_view_state {
   unsigned count; /* 按视图的视口号写的条数 */
   bool unsupported; /* 有形态不认识的写 */
   bool all_zero; /* 每一条写的都是常量 0 */
   nir_def *index[PAN_NIR_MAX_VIEWS]; /* 各视图写的视口号；没写的视图为空 */
};

static void
gather_per_view(nir_function_impl *impl, struct per_view_state *st)
{
   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;

         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

         if (intr->intrinsic != nir_intrinsic_store_per_view_output ||
             nir_intrinsic_io_semantics(intr).location != VARYING_SLOT_VIEWPORT)
            continue;

         st->count++;

         /* 视图号（第二个源）是小于上限的常量；值的形态与不分视图的视口号写相同，槽内
          * 偏移在第三个源。 */
         const bool known =
            nir_src_is_const(intr->src[1]) &&
            nir_src_as_uint(intr->src[1]) < PAN_NIR_MAX_VIEWS &&
            store_form_known(intr, 2, false);

         if (!known) {
            st->unsupported = true;
            continue;
         }

         st->index[nir_src_as_uint(intr->src[1])] = intr->src[0].ssa;

         nir_scalar s =
            nir_scalar_chase_movs(nir_get_scalar(intr->src[0].ssa, 0));
         if (!nir_scalar_is_const(s) || nir_scalar_as_uint(s) != 0)
            st->all_zero = false;
      }
   }
}

/* 一条视口读往下游走到哪里 */
enum viewport_load_reach {
   VIEWPORT_LOAD_DEAD,  /* 走不到位置的写：没有使用者，或下游都是没人用的运算 */
   VIEWPORT_LOAD_STORE, /* 只传入给一条位置的写 */
   VIEWPORT_LOAD_OTHER, /* 传入给别的指令，或同时传入给两条位置的写 */
};

/* 顺着使用往下找一条视口读传入给的位置写。视口读的值只经过视口变换的运算（乘、加、
 * 倒数、夹取与重拼向量，都是 ALU）到达位置的写，走到写位置的 store_output 或
 * store_per_view_output 就是它。走到别的指令（分支、phi、内存读），或一条读同时传入给
 * 两条位置的写时，分不出它属于哪一条写，报 VIEWPORT_LOAD_OTHER。 */
static enum viewport_load_reach
follow_viewport_load(nir_intrinsic_instr *load,
                     nir_intrinsic_instr **store_out)
{
   /* 视口变换很短；队列放满按分不出处理 */
   nir_def *queue[64];
   unsigned count = 0;
   nir_intrinsic_instr *store = NULL;

   queue[count++] = &load->def;

   for (unsigned head = 0; head < count; head++) {
      nir_foreach_use_including_if(use, queue[head]) {
         nir_instr *instr;

         if (nir_src_is_if(use))
            return VIEWPORT_LOAD_OTHER;

         instr = nir_src_parent_instr(use);

         switch (instr->type) {
         case nir_instr_type_alu: {
            /* 向量运算的每个分量各用一次输入，同一个值会见到多次：只入队一次 */
            nir_def *def = &nir_instr_as_alu(instr)->def;
            bool seen = false;

            for (unsigned i = 0; i < count; i++)
               seen |= queue[i] == def;

            if (seen)
               break;

            if (count == ARRAY_SIZE(queue))
               return VIEWPORT_LOAD_OTHER;
            queue[count++] = def;
            break;
         }

         case nir_instr_type_intrinsic: {
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if ((intr->intrinsic != nir_intrinsic_store_output &&
                 intr->intrinsic != nir_intrinsic_store_per_view_output) ||
                nir_intrinsic_io_semantics(intr).location != VARYING_SLOT_POS ||
                use != &intr->src[0])
               return VIEWPORT_LOAD_OTHER;

            if (store != NULL && store != intr)
               return VIEWPORT_LOAD_OTHER;
            store = intr;
            break;
         }

         default:
            return VIEWPORT_LOAD_OTHER;
         }
      }
   }

   *store_out = store;
   return store != NULL ? VIEWPORT_LOAD_STORE : VIEWPORT_LOAD_DEAD;
}

/* 照着 deref 链再建一条同样的链：变量、常量下标的数组元素、结构成员。链里有别的
 * 形态、下标不是常量时返回空，调用方按取不到视口号处理。建链的指令插在 b 的游标处。 */
static nir_deref_instr *
rebuild_deref(nir_builder *b, const nir_deref_instr *deref)
{
   nir_deref_instr *parent = NULL;

   if (deref->deref_type != nir_deref_type_var) {
      /* 上一层无法创建时这一层没有可接的父节点，一并交回空 */
      parent = rebuild_deref(b, nir_deref_instr_parent(deref));
      if (parent == NULL)
         return NULL;
   }

   switch (deref->deref_type) {
   case nir_deref_type_var:
      return nir_build_deref_var(b, deref->var);
   case nir_deref_type_array:
      /* 下标用立即数：那条链的下标是一条常量指令，位置可以排在游标之后。不是常量时
       * 不能取第 0 个元素顶替。 */
      if (!nir_src_is_const(deref->arr.index))
         return NULL;
      return nir_build_deref_array_imm(b, parent,
                                       nir_src_as_uint(deref->arr.index));
   case nir_deref_type_struct:
      return nir_build_deref_struct(b, parent, deref->strct.index);
   default:
      return NULL;
   }
}

/* 块里 stop 之前有没有往变量 var 写 */
static bool
block_writes_variable_before(const nir_block *block, const nir_instr *stop,
                             const nir_variable *var)
{
   nir_foreach_instr(instr, block) {
      if (instr == stop)
         break;

      if (instr->type != nir_instr_type_intrinsic)
         continue;

      nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

      if (intr->intrinsic != nir_intrinsic_store_deref &&
          intr->intrinsic != nir_intrinsic_copy_deref)
         continue;

      if (nir_deref_instr_get_variable(nir_src_as_deref(intr->src[0])) == var)
         return true;
   }

   return false;
}

/* 在 use 之前取到视口号 index 的值，结果插在 b 的游标处。取不到时返回空。 */
static nir_def *
viewport_index_before(nir_builder *b, nir_def *index, nir_instr *use)
{
   if (def_dominates_instr(index, use))
      return index;

   /* 写视口号的 store 的源可以是排在后面的一条 mov（后处理在视口变换之后重拼了
    * 输出的源）mov 不改值，顺着 mov 取到它的来源 */
   nir_scalar s = nir_scalar_chase_movs(nir_get_scalar(index, 0));

   if (def_dominates_instr(s.def, use))
      return nir_channel(b, s.def, s.comp);

   /* 来源是与 use 同一个块里对临时变量的一次读取，且块里读之前没有往这个变量写过：
    * 在游标处照它的 deref 链再读一次 */
   nir_instr *read = nir_def_instr(s.def);

   if (read->type != nir_instr_type_intrinsic || read->block != use->block)
      return NULL;

   nir_intrinsic_instr *load = nir_instr_as_intrinsic(read);

   if (load->intrinsic != nir_intrinsic_load_deref)
      return NULL;

   nir_deref_instr *deref = nir_src_as_deref(load->src[0]);
   nir_variable *var = nir_deref_instr_get_variable(deref);

   if (var == NULL ||
       (var->data.mode & (nir_var_function_temp | nir_var_shader_temp)) == 0 ||
       block_writes_variable_before(use->block, read, var))
      return NULL;

   /* 链上的每条指令都与读取在同一个块 */
   for (const nir_deref_instr *d = deref; d != NULL;
        d = nir_deref_instr_parent(d)) {
      if (d->instr.block != read->block)
         return NULL;
   }

   nir_deref_instr *chain = rebuild_deref(b, deref);

   return chain != NULL ? nir_load_deref(b, chain) : NULL;
}

struct per_view_lower_state {
   const struct pan_nir_viewport_array *array;
   struct per_view_state *per_view;
   bool order_broken;
};

static bool
lower_viewport_load_per_view(nir_builder *b, nir_intrinsic_instr *intr,
                             void *data)
{
   struct per_view_lower_state *st = data;
   nir_intrinsic_instr *store;
   nir_def **slot;
   struct lower_vs_state one = { .array = st->array };

   if (intr->intrinsic != nir_intrinsic_load_viewport_scale &&
       intr->intrinsic != nir_intrinsic_load_viewport_offset)
      return false;

   switch (follow_viewport_load(intr, &store)) {
   case VIEWPORT_LOAD_DEAD:
      return false;
   case VIEWPORT_LOAD_STORE:
      break;
   case VIEWPORT_LOAD_OTHER:
      st->order_broken = true;
      return false;
   }

   /* 这条读按它传入给的位置写所属的视图取视口号 */
   if (store->intrinsic != nir_intrinsic_store_per_view_output ||
       !nir_src_is_const(store->src[1]) ||
       nir_src_as_uint(store->src[1]) >= PAN_NIR_MAX_VIEWS) {
      st->order_broken = true;
      return false;
   }

   slot = &st->per_view->index[nir_src_as_uint(store->src[1])];

   if (*slot == NULL) {
      st->order_broken = true;
      return false;
   }

   b->cursor = nir_before_instr(&intr->instr);
   one.index = viewport_index_before(b, *slot, &intr->instr);

   if (one.index == NULL) {
      st->order_broken = true;
      return false;
   }

   /* 取到的值排在这条读之前，同一视图的第二条读直接用它 */
   *slot = one.index;

   return lower_viewport_load(b, intr, &one);
}

/* 按视图的那一段。pan_nir_lower_viewport_index 在驱动要求按视图（array->per_view）且
 * 收集到不是常量 0 的按视图的视口号写时调到这里；impl 与 per_view 是入口已经取到的。 */
static bool
lower_viewport_index_per_view(nir_shader *nir,
                              const struct pan_nir_viewport_array *array,
                              nir_function_impl *impl,
                              struct per_view_state *per_view)
{
   const char *name = nir->info.name ? nir->info.name : "(unnamed)";
   struct order_state vp = { .vp_all_zero = true };

   order_gather(impl, &vp);

   /* 只认全是按视图的写：与不分视图的写混在一起、有形态不认识的写时，位置写所属的
    * 视图取不到视口号。 */
   if (vp.vp_stores != 0 || per_view->unsupported) {
      static uint32_t log_cnt;
      const uint32_t n = p_atomic_inc_return(&log_cnt);

      if (n <= 8 || (n % 64) == 0)
         mesa_loge("pan: vertex shader %s writes the viewport index for %u "
                   "view(s) in an unsupported form (%u store(s) not per view, "
                   "%u unknown); all primitives use viewport 0 (#%u)",
                   name, per_view->count, vp.vp_stores,
                   (unsigned)per_view->unsupported, n);
      return false;
   }

   nir_metadata_require(impl, nir_metadata_dominance);

   struct per_view_lower_state st = {
      .array = array,
      .per_view = per_view,
   };

   const bool progress = nir_shader_intrinsics_pass(
      nir, lower_viewport_load_per_view, nir_metadata_control_flow, &st);

   if (st.order_broken) {
      static uint32_t log_cnt;
      const uint32_t n = p_atomic_inc_return(&log_cnt);

      if (n <= 8 || (n % 64) == 0)
         mesa_loge("pan: vertex shader %s: a viewport scale/offset load does "
                   "not reach exactly one per-view position store with its "
                   "viewport index available before the load; that load keeps "
                   "viewport 0 (#%u)",
                   name, n);
   }

   return progress;
}

bool
pan_nir_lower_viewport_index(nir_shader *nir,
                             const struct pan_nir_viewport_array *array)
{
   if (nir->info.stage != MESA_SHADER_VERTEX ||
       !(nir->info.outputs_written & VARYING_BIT_VIEWPORT))
      return false;

   nir_function_impl *impl = nir_shader_get_entrypoint(nir);

   /* 驱动要求按视图（array->per_view），且程序里有按视图的视口号写、不是全部写常量 0
    * 时走按视图的那一段。其余情形与不分视图的程序同一条路：全部写常量 0 时读 0 号
    * 视口的系统值等价。 */
   if (array->per_view) {
      struct per_view_state per_view = { .all_zero = true };

      gather_per_view(impl, &per_view);

      if (per_view.count != 0 && !per_view.all_zero)
         return lower_viewport_index_per_view(nir, array, impl, &per_view);
   }

   const char *name = nir->info.name ? nir->info.name : "(unnamed)";
   struct order_state vp = { .vp_all_zero = true };

   order_gather(impl, &vp);

   /* 没有视口号写（写被当作死代码删掉），或全部写常量 0：与直接读 0 号视口的系统值
    * 等价，不走数组，普通绘制不多出全局读 */
   if (vp.vp_stores == 0 || vp.vp_all_zero)
      return false;

   if (vp.vp_stores != 1 || vp.vp_unsupported) {
      static uint32_t log_cnt;
      const uint32_t n = p_atomic_inc_return(&log_cnt);

      if (n <= 8 || (n % 64) == 0)
         mesa_loge("pan: vertex shader %s has %u viewport index stores "
                   "(unsupported form %u) after output ordering, expected one "
                   "32-bit scalar store; all primitives use viewport 0 (#%u)",
                   name, vp.vp_stores, (unsigned)vp.vp_unsupported, n);
      return false;
   }

   nir_def *index = vp.vp_template->src[0].ssa;

   nir_metadata_require(impl, nir_metadata_dominance);

   struct lower_vs_state st = {
      .array = array,
      .index = index,
   };

   const bool progress = nir_shader_intrinsics_pass(
      nir, lower_viewport_load, nir_metadata_control_flow, &st);

   if (st.order_broken) {
      static uint32_t log_cnt;
      const uint32_t n = p_atomic_inc_return(&log_cnt);

      if (n <= 8 || (n % 64) == 0)
         mesa_loge("pan: vertex shader %s: a viewport scale/offset load is not "
                   "dominated by the viewport index (compiler output order "
                   "broken); that load keeps viewport 0 (#%u)",
                   name, n);
   }

   return progress;
}

bool
pan_nir_lower_fs_viewport_scissor(nir_shader *nir,
                                  const struct pan_nir_viewport_scissor *scissor)
{
   if (nir->info.stage != MESA_SHADER_FRAGMENT)
      return false;

   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_builder b = nir_builder_create(impl);

   b.cursor = nir_before_impl(impl);

   nir_def *index = scissor->load_index(&b, scissor->data);
   nir_def *count = scissor->load_count(&b, scissor->data);
   nir_def *array = scissor->load_addr(&b, scissor->data);

   nir->info.inputs_read |= VARYING_BIT_VIEWPORT;

   /* 条数为 0 时整段跳过：驱动只在这次绘制要按视口判框时写非 0，其余绘制不丢弃
    * 任何片元 */
   nir_push_if(&b, nir_ine_imm(&b, count, 0));
   {
      /* 越界的视口号按 0 号，与顶点阶段取视口参数是同一条规则 */
      nir_def *idx = pan_nir_viewport_array_index(&b, index, count);
      nir_def *box_addr = nir_iadd(
         &b, array,
         nir_u2u64(&b, nir_imul_imm(&b, idx, PAN_NIR_VIEWPORT_SCISSOR_RECORD_SIZE)));

      /* 一条记录 16 字节、按 16 字节对齐分配，四个分量一次读完 */
      nir_def *box = nir_load_global(&b, 4, 32, box_addr, .align_mul = 16,
                                     .align_offset = 0);

      /* 片元的像素坐标（整数，原点左上）。不用 load_frag_coord：它带像素中心的半个
       * 像素。框是闭区间，像素坐标与之直接比较。 */
      nir_def *pixel = nir_load_pixel_coord(&b);
      nir_def *x = nir_u2u32(&b, nir_channel(&b, pixel, 0));
      nir_def *y = nir_u2u32(&b, nir_channel(&b, pixel, 1));

      nir_def *outside = nir_ior(
         &b,
         nir_ior(&b, nir_ult(&b, x, nir_channel(&b, box, 0)),
                 nir_ult(&b, nir_channel(&b, box, 2), x)),
         nir_ior(&b, nir_ult(&b, y, nir_channel(&b, box, 1)),
                 nir_ult(&b, nir_channel(&b, box, 3), y)));

      nir_discard_if(&b, outside);
   }
   nir_pop_if(&b, NULL);

   /* 后端按这一位决定是否走"片元可能被丢弃"的那条路（提前深度测试等），这里插进来
    * 丢弃要自己置上 */
   nir->info.fs.uses_discard = true;

   return nir_progress(true, impl, nir_metadata_none);
}

/* 深度输出的一条写是不是认得的形态：槽内偏移是常量 0、一个 32 位浮点分量、不占 16 位
 * varying。按样本写深度（写掩码不是第 0 位）、16 位的写与按视图的写不认。 */
static bool
depth_store_form_known(const nir_intrinsic_instr *intr)
{
   return nir_src_is_const(intr->src[1]) &&
          nir_src_as_uint(intr->src[1]) == 0 &&
          nir_intrinsic_component(intr) == 0 &&
          nir_intrinsic_write_mask(intr) == 0x1 &&
          !nir_intrinsic_io_semantics(intr).high_16bits &&
          intr->src[0].ssa->num_components == 1 &&
          intr->src[0].ssa->bit_size == 32;
}

bool
pan_nir_lower_fs_viewport_depth_clamp(
   nir_shader *nir, const struct pan_nir_viewport_depth_clamp *clamp)
{
   if (nir->info.stage != MESA_SHADER_FRAGMENT)
      return false;

   /* 提前片元测试打开时后端把片元写深度整条丢掉（pan_nir_lower_fs_outputs_widen），
    * 夹了或丢了都没有用：这一段不做，深度仍由硬件按并集判。 */
   if (nir->info.fs.early_fragment_tests)
      return false;

   const bool writes_depth =
      nir->info.outputs_written & BITFIELD64_BIT(FRAG_RESULT_DEPTH);

   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_builder b = nir_builder_create(impl);

   /* 第一遍：认形态。有一条不认识就整段不做、整个程序原样返回，深度仍由硬件按并集判：
    * 那时既不能改写那条写（改写了它就不经过那一道），也不能补一条读临时变量的深度输出
    * （那个变量没有值）。扫完再改写，不留改了一半的形态。 */
   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;

         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

         if (intr->intrinsic != nir_intrinsic_store_output ||
             nir_intrinsic_io_semantics(intr).location != FRAG_RESULT_DEPTH)
            continue;

         if (depth_store_form_known(intr))
            continue;

         static uint32_t log_cnt;
         const uint32_t n = p_atomic_inc_return(&log_cnt);
         const char *name = nir->info.name ? nir->info.name : "(unnamed)";

         if (n <= 8 || (n % 64) == 0)
            mesa_loge("pan: fragment shader %s: a depth output store is not a "
                      "single 32-bit component at offset 0 (per-sample, "
                      "packed or 16-bit depth writes are unsupported); depth "
                      "keeps the range of all viewports (#%u)",
                      name, n);

         return false;
      }
   }

   /* 第二遍：程序自己的每条深度写都写进一个临时变量，末尾判一次再写输出：沿分支的每条
    * 写都要经过那一遍，而它要读数组，只能做一次、放在末尾。 */
   nir_variable *depth_var =
      nir_local_variable_create(impl, glsl_float_type(), "fs_viewport_depth_tmp");

   nir_foreach_block_safe(block, impl) {
      nir_foreach_instr_safe(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;

         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

         if (intr->intrinsic != nir_intrinsic_store_output ||
             nir_intrinsic_io_semantics(intr).location != FRAG_RESULT_DEPTH)
            continue;

         b.cursor = nir_before_instr(instr);
         nir_store_var(&b, depth_var, intr->src[0].ssa, 0x1);
         nir_instr_remove(instr);
      }
   }

   /* 四项各读一次：视口号、数组地址、活动视口个数、模式字。读在入口块之前，调用的
    * 绘制没写这几个 sysval 时条数是 0，下面整段跳过 */
   b.cursor = nir_before_impl(impl);
   nir_def *index = clamp->load_index(&b, clamp->data);
   nir_def *count = clamp->load_count(&b, clamp->data);
   nir_def *array = clamp->load_addr(&b, clamp->data);
   nir_def *mode = clamp->load_mode(&b, clamp->data);

   b.cursor = nir_after_impl(impl);

   /* 没写深度的程序：底值是插值深度，未夹时的结果与不写深度相同 */
   if (!writes_depth) {
      nir_def *coord = nir_load_frag_coord(&b);

      nir_store_var(&b, depth_var, nir_channel(&b, coord, 2), 0x1);
   }

   nir_push_if(&b, nir_ine_imm(&b, count, 0));
   {
      /* 越界的视口号按 0 号视口，与取视口变换参数、取裁剪框是同一条规则 */
      nir_def *idx = pan_nir_viewport_array_index(&b, index, count);
      nir_def *range_addr = nir_iadd(
         &b, array,
         nir_u2u64(&b, nir_imul_imm(&b, idx, PAN_NIR_VIEWPORT_DEPTH_RECORD_SIZE)));

      /* 一条记录两个 32 位浮点：所属视口深度范围的低端与高端。规范按
       * z_min = min(n,f)、z_max = max(n,f) 取，倒置的范围这里已经换过来 */
      nir_def *range =
         nir_load_global(&b, 2, 32, range_addr, .align_mul = 8, .align_offset = 0);
      nir_def *depth = nir_load_var(&b, depth_var);

      /* 两个方向按模式字走：为 0 时把深度夹进本视口的范围（深度夹取），非 0 时把范围
       * 之外的片元丢弃（深度裁剪，硬件只按全部视口的并集裁）。共用这一段读到的数组项
       * 与视口号。比较都写成"小于"，NaN 两边都不成立：夹取时落回范围，裁剪时留着，
       * 与硬件那侧对 NaN 的取法一致。 */
      nir_push_if(&b, nir_ine_imm(&b, mode, 0));
      {
         nir_discard_if(&b, nir_ior(&b, nir_flt(&b, depth, nir_channel(&b, range, 0)),
                                    nir_flt(&b, nir_channel(&b, range, 1), depth)));
      }
      nir_push_else(&b, NULL);
      {
         /* 先夹上界再夹下界：NaN 也落回范围里 */
         nir_def *clamped = nir_fmax(
            &b, nir_fmin(&b, depth, nir_channel(&b, range, 1)),
            nir_channel(&b, range, 0));

         nir_store_var(&b, depth_var, clamped, 0x1);
      }
      nir_pop_if(&b, NULL);
   }
   nir_pop_if(&b, NULL);

   nir_store_output(&b, nir_load_var(&b, depth_var), nir_imm_int(&b, 0),
                    .src_type = nir_type_float32,
                    .io_semantics.location = FRAG_RESULT_DEPTH);

   nir->info.outputs_written |= BITFIELD64_BIT(FRAG_RESULT_DEPTH);

   /* 裁剪一侧插入的丢弃要自己置上：后端按这一位决定是否走"片元可能被丢弃"的那条路 */
   nir->info.fs.uses_discard = true;

   if (!writes_depth)
      BITSET_SET(nir->info.system_values_read, SYSTEM_VALUE_FRAG_COORD);

   return nir_progress(true, impl, nir_metadata_none);
}
