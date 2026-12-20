/*
 * SPDX-License-Identifier: MIT
 */

/* SPV_EXT_long_vector 的前端单测：长向量类型的解析、逐分量 ALU 的循环降低、
 * 长向量常量与特化常量、组合的构造、提取与重排、GLSL.std.450 的逐分量运算
 * 与两个结果的 ModfStruct、Frexp，OpBitcast、两个结果的 OpIAddCarry、
 * OpSelect，点积、OpAll、OpAny、Length 的归约，逐分量的子组操作（含有两个
 * 值操作数的 Intel 子组移位，及其在 nir_lower_subgroups 里的降低）与以
 * 长向量为参数和返回值的函数调用，以长向量为参数的 DebugPrintf 与
 * DebugPrintf 参数在 printf 缓冲里的布局（起点 4 字节对齐、三分量补齐、
 * 布尔扩宽），以及长向量写回带 Volatile 的目的地时拆出的写入所带的访问
 * 限定。
 *
 * ALU 用例的输入用标量常量：先逐分量写进 Function 存储类的长向量变量，再整体
 * 读出，使这些用例只依赖类型、访问链、整体读写与逐分量 ALU。常量用例直接把
 * 长向量常量存进存储缓冲。
 * 数值用例在 get_nir 之后反复运行一组化简，直到不再变化，再读写回存储缓冲的
 * 常量值，与期望逐个比较。
 * 文档：UMC-CC-SM6
 */

#include "helpers.h"
#include "util/u_printf.h"

#include <map>
#include <string>
#include <vector>

class LongVector : public spirv_test {
protected:
   LongVector()
   {
      spirv_caps.LongVectorEXT = true;
      /* VK_EXT_shader_long_vector 要求 maxVectorComponents 不小于 1024。 */
      spirv_options.max_vector_components = 1024;
      spirv_options.debug.func = log_cb;
      spirv_options.debug.private_data = this;
      /* 化简要把逐分量循环完全展开，长度 8 以内的循环需要允许展开。 */
      nir_options.max_unroll_iterations = 32;
   }

   static void log_cb(void *data, enum nir_spirv_debug_level level,
                      size_t, const char *message)
   {
      if (level == NIR_SPIRV_DEBUG_LEVEL_ERROR)
         static_cast<LongVector *>(data)->errors += message;
   }

   /* 先把长向量变量的整体复制拆成逐元素的读写（nir_split_var_copies 把数组
    * 的整体复制改写为通配下标，nir_lower_var_copies 再展开成逐元素的
    * load/store），再反复运行五个化简，直到不再变化。
    */
   void optimize()
   {
      NIR_PASS(_, shader, nir_split_var_copies);
      NIR_PASS(_, shader, nir_lower_var_copies);
      bool progress;
      do {
         progress = false;
         NIR_PASS(progress, shader, nir_lower_vars_to_ssa);
         NIR_PASS(progress, shader, nir_opt_loop_unroll);
         NIR_PASS(progress, shader, nir_opt_constant_folding);
         NIR_PASS(progress, shader, nir_opt_copy_prop);
         NIR_PASS(progress, shader, nir_opt_dce);
      } while (progress);
   }

   /* 收集写进存储缓冲的值：键是数组下标，值是写入的 32 位常量。
    * 下标或值不是常量时记为测试失败。
    */
   std::map<unsigned, uint32_t> ssbo_stores()
   {
      std::map<unsigned, uint32_t> out;
      nir_function_impl *impl = nir_shader_get_entrypoint(shader);
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intrin = nir_instr_as_intrinsic(instr);
            if (intrin->intrinsic != nir_intrinsic_store_deref)
               continue;
            nir_deref_instr *deref = nir_src_as_deref(intrin->src[0]);
            if (!nir_deref_mode_is(deref, nir_var_mem_ssbo))
               continue;
            EXPECT_EQ(deref->deref_type, nir_deref_type_array);
            EXPECT_TRUE(nir_src_is_const(deref->arr.index));
            EXPECT_TRUE(nir_src_is_const(intrin->src[1]));
            if (deref->deref_type != nir_deref_type_array ||
                !nir_src_is_const(deref->arr.index) ||
                !nir_src_is_const(intrin->src[1]))
               continue;
            out[nir_src_as_uint(deref->arr.index)] =
               nir_src_as_uint(intrin->src[1]);
         }
      }
      return out;
   }

   void expect_stores(const std::vector<uint32_t> &expected)
   {
      std::map<unsigned, uint32_t> stores = ssbo_stores();
      ASSERT_EQ(stores.size(), expected.size());
      for (unsigned i = 0; i < expected.size(); i++) {
         ASSERT_EQ(stores.count(i), 1u) << "component " << i;
         EXPECT_EQ(stores[i], expected[i]) << "component " << i;
      }
   }

   /* 入口函数顶层的循环（本文件的码流没有分支，循环都在顶层）。 */
   std::vector<nir_loop *> top_level_loops()
   {
      std::vector<nir_loop *> loops;
      nir_function_impl *impl = nir_shader_get_entrypoint(shader);
      foreach_list_typed(nir_cf_node, node, node, &impl->body) {
         if (node->type == nir_cf_node_loop)
            loops.push_back(nir_cf_node_as_loop(node));
      }
      return loops;
   }

   static bool loop_has_alu(nir_loop *loop, nir_op op)
   {
      nir_foreach_block_in_cf_node(block, &loop->cf_node) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_alu &&
                nir_instr_as_alu(instr)->op == op)
               return true;
         }
      }
      return false;
   }

   unsigned max_def_components()
   {
      unsigned max = 0;
      nir_function_impl *impl = nir_shader_get_entrypoint(shader);
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            nir_def *def = nir_instr_def(instr);
            if (def && def->num_components > max)
               max = def->num_components;
         }
      }
      return max;
   }

   nir_alu_instr *find_alu(nir_op op)
   {
      nir_function_impl *impl = nir_shader_get_entrypoint(shader);
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_alu &&
                nir_instr_as_alu(instr)->op == op)
               return nir_instr_as_alu(instr);
         }
      }
      return NULL;
   }

   /* 收集写进存储缓冲的值：键是（结构成员号，数组下标），值是写入的 32 位常量。
    * 用于存储缓冲有多个长向量成员的码流；下标或值不是常量时记为测试失败。
    */
   std::map<std::pair<unsigned, unsigned>, uint32_t> ssbo_member_stores()
   {
      std::map<std::pair<unsigned, unsigned>, uint32_t> out;
      nir_function_impl *impl = nir_shader_get_entrypoint(shader);
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intrin = nir_instr_as_intrinsic(instr);
            if (intrin->intrinsic != nir_intrinsic_store_deref)
               continue;
            nir_deref_instr *deref = nir_src_as_deref(intrin->src[0]);
            if (!nir_deref_mode_is(deref, nir_var_mem_ssbo))
               continue;
            EXPECT_EQ(deref->deref_type, nir_deref_type_array);
            EXPECT_TRUE(nir_src_is_const(intrin->src[1]));
            if (deref->deref_type != nir_deref_type_array ||
                !nir_src_is_const(deref->arr.index) ||
                !nir_src_is_const(intrin->src[1]))
               continue;
            nir_deref_instr *parent = nir_deref_instr_parent(deref);
            EXPECT_EQ(parent->deref_type, nir_deref_type_struct);
            if (parent->deref_type != nir_deref_type_struct)
               continue;
            out[std::make_pair(parent->strct.index,
                               (unsigned)nir_src_as_uint(deref->arr.index))] =
               nir_src_as_uint(intrin->src[1]);
         }
      }
      return out;
   }

   void expect_member_stores(unsigned member,
                             const std::vector<uint32_t> &expected)
   {
      std::map<std::pair<unsigned, unsigned>, uint32_t> stores =
         ssbo_member_stores();
      for (unsigned i = 0; i < expected.size(); i++) {
         auto key = std::make_pair(member, i);
         ASSERT_EQ(stores.count(key), 1u)
            << "member " << member << " component " << i;
         EXPECT_EQ(stores[key], expected[i])
            << "member " << member << " component " << i;
      }
   }

   /* 长向量常量每物化一次，就把每个分量的立即数写进一个 Function 存储类的
    * 临时数组，即对 function_temp 变量做一次以 load_const 为值的
    * store_deref。返回这类写入的条数（未化简的 NIR）。
    */
   unsigned const_stores_to_temps()
   {
      unsigned n = 0;
      nir_function_impl *impl = nir_shader_get_entrypoint(shader);
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intrin = nir_instr_as_intrinsic(instr);
            if (intrin->intrinsic != nir_intrinsic_store_deref)
               continue;
            nir_deref_instr *deref = nir_src_as_deref(intrin->src[0]);
            if (nir_deref_mode_is(deref, nir_var_function_temp) &&
                nir_src_is_const(intrin->src[1]))
               n++;
         }
      }
      return n;
   }

   /* 写进存储缓冲结构成员 member（标量成员）的值。要求恰有一条这样的写入，
    * 且值是常量；否则记为测试失败并返回 0。
    */
   uint32_t ssbo_scalar_member_store(unsigned member)
   {
      unsigned n = 0;
      uint32_t value = 0;
      nir_function_impl *impl = nir_shader_get_entrypoint(shader);
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intrin = nir_instr_as_intrinsic(instr);
            if (intrin->intrinsic != nir_intrinsic_store_deref)
               continue;
            nir_deref_instr *deref = nir_src_as_deref(intrin->src[0]);
            if (!nir_deref_mode_is(deref, nir_var_mem_ssbo) ||
                deref->deref_type != nir_deref_type_struct ||
                deref->strct.index != member)
               continue;
            n++;
            EXPECT_TRUE(nir_src_is_const(intrin->src[1]));
            if (nir_src_is_const(intrin->src[1]))
               value = nir_src_as_uint(intrin->src[1]);
         }
      }
      EXPECT_EQ(n, 1u) << "member " << member;
      return value;
   }

   /* 对 function_temp 数组变量以非常量下标读取（load_deref 的地址是下标
    * 不为常量的数组 deref）的条数。
    */
   unsigned indirect_temp_array_loads()
   {
      unsigned n = 0;
      nir_function_impl *impl = nir_shader_get_entrypoint(shader);
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intrin = nir_instr_as_intrinsic(instr);
            if (intrin->intrinsic != nir_intrinsic_load_deref)
               continue;
            nir_deref_instr *deref = nir_src_as_deref(intrin->src[0]);
            if (nir_deref_mode_is(deref, nir_var_function_temp) &&
                deref->deref_type == nir_deref_type_array &&
                !nir_src_is_const(deref->arr.index))
               n++;
         }
      }
      return n;
   }

   /* 入口函数里 function_temp 变量的个数。 */
   unsigned temp_var_count()
   {
      unsigned n = 0;
      nir_function_impl *impl = nir_shader_get_entrypoint(shader);
      nir_foreach_function_temp_variable(var, impl)
         n++;
      return n;
   }

   std::string errors;
};

/* 八分量 float：out[k] = in[k] * 2 + 1，in[k] = k * 0.5 - 1（k = 0..7），
 * 期望值是 out[k] 的单精度位模式。
 */
static const std::vector<uint32_t> expect_a = {
   0xbf800000, 0x00000000, 0x3f800000, 0x40000000,
   0x40400000, 0x40800000, 0x40a00000, 0x40c00000,
};

/* 八分量 float 的码流，第一、二两个用例共用。 */
/*
 ; Extra arguments for spirv-as --target-env vulkan1.3

                   OpCapability Shader
                   OpCapability LongVectorEXT
                   OpExtension "SPV_EXT_long_vector"
                   OpMemoryModel Logical GLSL450
                   OpEntryPoint GLCompute %main "main" %buf
                   OpExecutionMode %main LocalSize 1 1 1
                   OpMemberDecorate %Block 0 Offset 0
                   OpDecorate %Block Block
                   OpDecorate %buf DescriptorSet 0
                   OpDecorate %buf Binding 0
           %void = OpTypeVoid
             %fn = OpTypeFunction %void
          %float = OpTypeFloat 32
           %uint = OpTypeInt 32 0
            %int = OpTypeInt 32 1
            %v8f = OpTypeVector %float 8
          %Block = OpTypeStruct %v8f
         %ptr_sb = OpTypePointer StorageBuffer %Block
      %ptr_sb_v8 = OpTypePointer StorageBuffer %v8f
      %ptr_fn_v8 = OpTypePointer Function %v8f
       %ptr_fn_f = OpTypePointer Function %float
            %buf = OpVariable %ptr_sb StorageBuffer
          %int_0 = OpConstant %int 0
          %int_1 = OpConstant %int 1
          %int_2 = OpConstant %int 2
          %int_3 = OpConstant %int 3
          %int_4 = OpConstant %int 4
          %int_5 = OpConstant %int 5
          %int_6 = OpConstant %int 6
          %int_7 = OpConstant %int 7
           %in_0 = OpConstant %float -1.0
           %in_1 = OpConstant %float -0.5
           %in_2 = OpConstant %float 0.0
           %in_3 = OpConstant %float 0.5
           %in_4 = OpConstant %float 1.0
           %in_5 = OpConstant %float 1.5
           %in_6 = OpConstant %float 2.0
           %in_7 = OpConstant %float 2.5
            %f_2 = OpConstant %float 2
            %f_1 = OpConstant %float 1
           %main = OpFunction %void None %fn
          %entry = OpLabel
            %vin = OpVariable %ptr_fn_v8 Function
           %vtwo = OpVariable %ptr_fn_v8 Function
           %vone = OpVariable %ptr_fn_v8 Function
          %pin_0 = OpAccessChain %ptr_fn_f %vin %int_0
                   OpStore %pin_0 %in_0
         %ptwo_0 = OpAccessChain %ptr_fn_f %vtwo %int_0
                   OpStore %ptwo_0 %f_2
         %pone_0 = OpAccessChain %ptr_fn_f %vone %int_0
                   OpStore %pone_0 %f_1
          %pin_1 = OpAccessChain %ptr_fn_f %vin %int_1
                   OpStore %pin_1 %in_1
         %ptwo_1 = OpAccessChain %ptr_fn_f %vtwo %int_1
                   OpStore %ptwo_1 %f_2
         %pone_1 = OpAccessChain %ptr_fn_f %vone %int_1
                   OpStore %pone_1 %f_1
          %pin_2 = OpAccessChain %ptr_fn_f %vin %int_2
                   OpStore %pin_2 %in_2
         %ptwo_2 = OpAccessChain %ptr_fn_f %vtwo %int_2
                   OpStore %ptwo_2 %f_2
         %pone_2 = OpAccessChain %ptr_fn_f %vone %int_2
                   OpStore %pone_2 %f_1
          %pin_3 = OpAccessChain %ptr_fn_f %vin %int_3
                   OpStore %pin_3 %in_3
         %ptwo_3 = OpAccessChain %ptr_fn_f %vtwo %int_3
                   OpStore %ptwo_3 %f_2
         %pone_3 = OpAccessChain %ptr_fn_f %vone %int_3
                   OpStore %pone_3 %f_1
          %pin_4 = OpAccessChain %ptr_fn_f %vin %int_4
                   OpStore %pin_4 %in_4
         %ptwo_4 = OpAccessChain %ptr_fn_f %vtwo %int_4
                   OpStore %ptwo_4 %f_2
         %pone_4 = OpAccessChain %ptr_fn_f %vone %int_4
                   OpStore %pone_4 %f_1
          %pin_5 = OpAccessChain %ptr_fn_f %vin %int_5
                   OpStore %pin_5 %in_5
         %ptwo_5 = OpAccessChain %ptr_fn_f %vtwo %int_5
                   OpStore %ptwo_5 %f_2
         %pone_5 = OpAccessChain %ptr_fn_f %vone %int_5
                   OpStore %pone_5 %f_1
          %pin_6 = OpAccessChain %ptr_fn_f %vin %int_6
                   OpStore %pin_6 %in_6
         %ptwo_6 = OpAccessChain %ptr_fn_f %vtwo %int_6
                   OpStore %ptwo_6 %f_2
         %pone_6 = OpAccessChain %ptr_fn_f %vone %int_6
                   OpStore %pone_6 %f_1
          %pin_7 = OpAccessChain %ptr_fn_f %vin %int_7
                   OpStore %pin_7 %in_7
         %ptwo_7 = OpAccessChain %ptr_fn_f %vtwo %int_7
                   OpStore %ptwo_7 %f_2
         %pone_7 = OpAccessChain %ptr_fn_f %vone %int_7
                   OpStore %pone_7 %f_1
              %x = OpLoad %v8f %vin
            %two = OpLoad %v8f %vtwo
            %one = OpLoad %v8f %vone
              %m = OpFMul %v8f %x %two
              %r = OpFAdd %v8f %m %one
              %p = OpAccessChain %ptr_sb_v8 %buf %int_0
                   OpStore %p %r
                   OpReturn
                   OpFunctionEnd
 */
static const uint32_t words_a[] = {
   0x07230203, 0x00010600, 0x00070000, 0x00000042, 0x00000000, 0x00020011,
   0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
   0x676e6f6c, 0x6365765f, 0x00726f74, 0x0003000e, 0x00000000, 0x00000001,
   0x0006000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
   0x00060010, 0x00000001, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
   0x00050048, 0x00000003, 0x00000000, 0x00000023, 0x00000000, 0x00030047,
   0x00000003, 0x00000002, 0x00040047, 0x00000002, 0x00000022, 0x00000000,
   0x00040047, 0x00000002, 0x00000021, 0x00000000, 0x00020013, 0x00000004,
   0x00030021, 0x00000005, 0x00000004, 0x00030016, 0x00000006, 0x00000020,
   0x00040015, 0x00000007, 0x00000020, 0x00000000, 0x00040015, 0x00000008,
   0x00000020, 0x00000001, 0x00040017, 0x00000009, 0x00000006, 0x00000008,
   0x0003001e, 0x00000003, 0x00000009, 0x00040020, 0x0000000a, 0x0000000c,
   0x00000003, 0x00040020, 0x0000000b, 0x0000000c, 0x00000009, 0x00040020,
   0x0000000c, 0x00000007, 0x00000009, 0x00040020, 0x0000000d, 0x00000007,
   0x00000006, 0x0004003b, 0x0000000a, 0x00000002, 0x0000000c, 0x0004002b,
   0x00000008, 0x0000000e, 0x00000000, 0x0004002b, 0x00000008, 0x0000000f,
   0x00000001, 0x0004002b, 0x00000008, 0x00000010, 0x00000002, 0x0004002b,
   0x00000008, 0x00000011, 0x00000003, 0x0004002b, 0x00000008, 0x00000012,
   0x00000004, 0x0004002b, 0x00000008, 0x00000013, 0x00000005, 0x0004002b,
   0x00000008, 0x00000014, 0x00000006, 0x0004002b, 0x00000008, 0x00000015,
   0x00000007, 0x0004002b, 0x00000006, 0x00000016, 0xbf800000, 0x0004002b,
   0x00000006, 0x00000017, 0xbf000000, 0x0004002b, 0x00000006, 0x00000018,
   0x00000000, 0x0004002b, 0x00000006, 0x00000019, 0x3f000000, 0x0004002b,
   0x00000006, 0x0000001a, 0x3f800000, 0x0004002b, 0x00000006, 0x0000001b,
   0x3fc00000, 0x0004002b, 0x00000006, 0x0000001c, 0x40000000, 0x0004002b,
   0x00000006, 0x0000001d, 0x40200000, 0x0004002b, 0x00000006, 0x0000001e,
   0x40000000, 0x0004002b, 0x00000006, 0x0000001f, 0x3f800000, 0x00050036,
   0x00000004, 0x00000001, 0x00000000, 0x00000005, 0x000200f8, 0x00000020,
   0x0004003b, 0x0000000c, 0x00000021, 0x00000007, 0x0004003b, 0x0000000c,
   0x00000022, 0x00000007, 0x0004003b, 0x0000000c, 0x00000023, 0x00000007,
   0x00050041, 0x0000000d, 0x00000024, 0x00000021, 0x0000000e, 0x0003003e,
   0x00000024, 0x00000016, 0x00050041, 0x0000000d, 0x00000025, 0x00000022,
   0x0000000e, 0x0003003e, 0x00000025, 0x0000001e, 0x00050041, 0x0000000d,
   0x00000026, 0x00000023, 0x0000000e, 0x0003003e, 0x00000026, 0x0000001f,
   0x00050041, 0x0000000d, 0x00000027, 0x00000021, 0x0000000f, 0x0003003e,
   0x00000027, 0x00000017, 0x00050041, 0x0000000d, 0x00000028, 0x00000022,
   0x0000000f, 0x0003003e, 0x00000028, 0x0000001e, 0x00050041, 0x0000000d,
   0x00000029, 0x00000023, 0x0000000f, 0x0003003e, 0x00000029, 0x0000001f,
   0x00050041, 0x0000000d, 0x0000002a, 0x00000021, 0x00000010, 0x0003003e,
   0x0000002a, 0x00000018, 0x00050041, 0x0000000d, 0x0000002b, 0x00000022,
   0x00000010, 0x0003003e, 0x0000002b, 0x0000001e, 0x00050041, 0x0000000d,
   0x0000002c, 0x00000023, 0x00000010, 0x0003003e, 0x0000002c, 0x0000001f,
   0x00050041, 0x0000000d, 0x0000002d, 0x00000021, 0x00000011, 0x0003003e,
   0x0000002d, 0x00000019, 0x00050041, 0x0000000d, 0x0000002e, 0x00000022,
   0x00000011, 0x0003003e, 0x0000002e, 0x0000001e, 0x00050041, 0x0000000d,
   0x0000002f, 0x00000023, 0x00000011, 0x0003003e, 0x0000002f, 0x0000001f,
   0x00050041, 0x0000000d, 0x00000030, 0x00000021, 0x00000012, 0x0003003e,
   0x00000030, 0x0000001a, 0x00050041, 0x0000000d, 0x00000031, 0x00000022,
   0x00000012, 0x0003003e, 0x00000031, 0x0000001e, 0x00050041, 0x0000000d,
   0x00000032, 0x00000023, 0x00000012, 0x0003003e, 0x00000032, 0x0000001f,
   0x00050041, 0x0000000d, 0x00000033, 0x00000021, 0x00000013, 0x0003003e,
   0x00000033, 0x0000001b, 0x00050041, 0x0000000d, 0x00000034, 0x00000022,
   0x00000013, 0x0003003e, 0x00000034, 0x0000001e, 0x00050041, 0x0000000d,
   0x00000035, 0x00000023, 0x00000013, 0x0003003e, 0x00000035, 0x0000001f,
   0x00050041, 0x0000000d, 0x00000036, 0x00000021, 0x00000014, 0x0003003e,
   0x00000036, 0x0000001c, 0x00050041, 0x0000000d, 0x00000037, 0x00000022,
   0x00000014, 0x0003003e, 0x00000037, 0x0000001e, 0x00050041, 0x0000000d,
   0x00000038, 0x00000023, 0x00000014, 0x0003003e, 0x00000038, 0x0000001f,
   0x00050041, 0x0000000d, 0x00000039, 0x00000021, 0x00000015, 0x0003003e,
   0x00000039, 0x0000001d, 0x00050041, 0x0000000d, 0x0000003a, 0x00000022,
   0x00000015, 0x0003003e, 0x0000003a, 0x0000001e, 0x00050041, 0x0000000d,
   0x0000003b, 0x00000023, 0x00000015, 0x0003003e, 0x0000003b, 0x0000001f,
   0x0004003d, 0x00000009, 0x0000003c, 0x00000021, 0x0004003d, 0x00000009,
   0x0000003d, 0x00000022, 0x0004003d, 0x00000009, 0x0000003e, 0x00000023,
   0x00050085, 0x00000009, 0x0000003f, 0x0000003c, 0x0000003d, 0x00050081,
   0x00000009, 0x00000040, 0x0000003f, 0x0000003e, 0x00050041, 0x0000000b,
   0x00000041, 0x00000002, 0x0000000e, 0x0003003e, 0x00000041, 0x00000040,
   0x000100fd, 0x00010038,
};

TEST_F(LongVector, vec8_fmul_fadd_values)
{
   get_nir(sizeof(words_a) / sizeof(words_a[0]), words_a);
   ASSERT_NE(shader, nullptr) << errors;

   optimize();
   expect_stores(expect_a);
}

TEST_F(LongVector, vec8_fmul_fadd_loops)
{
   /* 与上一个用例同一码流，不化简。 */
   get_nir(sizeof(words_a) / sizeof(words_a[0]), words_a);
   ASSERT_NE(shader, nullptr) << errors;

   /* 每条逐分量指令各包一个循环；循环合并不在前端里做。 */
   std::vector<nir_loop *> loops = top_level_loops();
   ASSERT_EQ(loops.size(), 2u);
   EXPECT_TRUE(loop_has_alu(loops[0], nir_op_fmul));
   EXPECT_FALSE(loop_has_alu(loops[0], nir_op_fadd));
   EXPECT_TRUE(loop_has_alu(loops[1], nir_op_fadd));
   EXPECT_FALSE(loop_has_alu(loops[1], nir_op_fmul));

   /* 八分量的值是数组变量，不是 NIR 向量。 */
   EXPECT_LE(max_def_components(), 4u);
}

/* 五分量 uint：out[k] = (in[k] << 3) ^ 0x55，in[k] = 0x10 * (k + 1)（k = 0..4）。 */
TEST_F(LongVector, vec5_shl_xor_values)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
              %uint = OpTypeInt 32 0
               %v5u = OpTypeVector %uint 5
             %Block = OpTypeStruct %v5u
            %ptr_sb = OpTypePointer StorageBuffer %Block
         %ptr_sb_v5 = OpTypePointer StorageBuffer %v5u
         %ptr_fn_v5 = OpTypePointer Function %v5u
          %ptr_fn_u = OpTypePointer Function %uint
               %buf = OpVariable %ptr_sb StorageBuffer
            %uint_0 = OpConstant %uint 0
            %uint_1 = OpConstant %uint 1
            %uint_2 = OpConstant %uint 2
            %uint_3 = OpConstant %uint 3
            %uint_4 = OpConstant %uint 4
              %in_0 = OpConstant %uint 16
              %in_1 = OpConstant %uint 32
              %in_2 = OpConstant %uint 48
              %in_3 = OpConstant %uint 64
              %in_4 = OpConstant %uint 80
              %sh_3 = OpConstant %uint 3
              %x_55 = OpConstant %uint 85
              %main = OpFunction %void None %fn
             %entry = OpLabel
               %vin = OpVariable %ptr_fn_v5 Function
               %vsh = OpVariable %ptr_fn_v5 Function
               %vxm = OpVariable %ptr_fn_v5 Function
             %pin_0 = OpAccessChain %ptr_fn_u %vin %uint_0
                      OpStore %pin_0 %in_0
             %psh_0 = OpAccessChain %ptr_fn_u %vsh %uint_0
                      OpStore %psh_0 %sh_3
             %pxm_0 = OpAccessChain %ptr_fn_u %vxm %uint_0
                      OpStore %pxm_0 %x_55
             %pin_1 = OpAccessChain %ptr_fn_u %vin %uint_1
                      OpStore %pin_1 %in_1
             %psh_1 = OpAccessChain %ptr_fn_u %vsh %uint_1
                      OpStore %psh_1 %sh_3
             %pxm_1 = OpAccessChain %ptr_fn_u %vxm %uint_1
                      OpStore %pxm_1 %x_55
             %pin_2 = OpAccessChain %ptr_fn_u %vin %uint_2
                      OpStore %pin_2 %in_2
             %psh_2 = OpAccessChain %ptr_fn_u %vsh %uint_2
                      OpStore %psh_2 %sh_3
             %pxm_2 = OpAccessChain %ptr_fn_u %vxm %uint_2
                      OpStore %pxm_2 %x_55
             %pin_3 = OpAccessChain %ptr_fn_u %vin %uint_3
                      OpStore %pin_3 %in_3
             %psh_3 = OpAccessChain %ptr_fn_u %vsh %uint_3
                      OpStore %psh_3 %sh_3
             %pxm_3 = OpAccessChain %ptr_fn_u %vxm %uint_3
                      OpStore %pxm_3 %x_55
             %pin_4 = OpAccessChain %ptr_fn_u %vin %uint_4
                      OpStore %pin_4 %in_4
             %psh_4 = OpAccessChain %ptr_fn_u %vsh %uint_4
                      OpStore %psh_4 %sh_3
             %pxm_4 = OpAccessChain %ptr_fn_u %vxm %uint_4
                      OpStore %pxm_4 %x_55
                 %x = OpLoad %v5u %vin
                %sh = OpLoad %v5u %vsh
                %xm = OpLoad %v5u %vxm
                 %s = OpShiftLeftLogical %v5u %x %sh
                 %r = OpBitwiseXor %v5u %s %xm
                 %p = OpAccessChain %ptr_sb_v5 %buf %uint_0
                      OpStore %p %r
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000031, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
      0x00060010, 0x00000001, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000003, 0x00000000, 0x00000023, 0x00000000, 0x00030047,
      0x00000003, 0x00000002, 0x00040047, 0x00000002, 0x00000022, 0x00000000,
      0x00040047, 0x00000002, 0x00000021, 0x00000000, 0x00020013, 0x00000004,
      0x00030021, 0x00000005, 0x00000004, 0x00040015, 0x00000006, 0x00000020,
      0x00000000, 0x00040017, 0x00000007, 0x00000006, 0x00000005, 0x0003001e,
      0x00000003, 0x00000007, 0x00040020, 0x00000008, 0x0000000c, 0x00000003,
      0x00040020, 0x00000009, 0x0000000c, 0x00000007, 0x00040020, 0x0000000a,
      0x00000007, 0x00000007, 0x00040020, 0x0000000b, 0x00000007, 0x00000006,
      0x0004003b, 0x00000008, 0x00000002, 0x0000000c, 0x0004002b, 0x00000006,
      0x0000000c, 0x00000000, 0x0004002b, 0x00000006, 0x0000000d, 0x00000001,
      0x0004002b, 0x00000006, 0x0000000e, 0x00000002, 0x0004002b, 0x00000006,
      0x0000000f, 0x00000003, 0x0004002b, 0x00000006, 0x00000010, 0x00000004,
      0x0004002b, 0x00000006, 0x00000011, 0x00000010, 0x0004002b, 0x00000006,
      0x00000012, 0x00000020, 0x0004002b, 0x00000006, 0x00000013, 0x00000030,
      0x0004002b, 0x00000006, 0x00000014, 0x00000040, 0x0004002b, 0x00000006,
      0x00000015, 0x00000050, 0x0004002b, 0x00000006, 0x00000016, 0x00000003,
      0x0004002b, 0x00000006, 0x00000017, 0x00000055, 0x00050036, 0x00000004,
      0x00000001, 0x00000000, 0x00000005, 0x000200f8, 0x00000018, 0x0004003b,
      0x0000000a, 0x00000019, 0x00000007, 0x0004003b, 0x0000000a, 0x0000001a,
      0x00000007, 0x0004003b, 0x0000000a, 0x0000001b, 0x00000007, 0x00050041,
      0x0000000b, 0x0000001c, 0x00000019, 0x0000000c, 0x0003003e, 0x0000001c,
      0x00000011, 0x00050041, 0x0000000b, 0x0000001d, 0x0000001a, 0x0000000c,
      0x0003003e, 0x0000001d, 0x00000016, 0x00050041, 0x0000000b, 0x0000001e,
      0x0000001b, 0x0000000c, 0x0003003e, 0x0000001e, 0x00000017, 0x00050041,
      0x0000000b, 0x0000001f, 0x00000019, 0x0000000d, 0x0003003e, 0x0000001f,
      0x00000012, 0x00050041, 0x0000000b, 0x00000020, 0x0000001a, 0x0000000d,
      0x0003003e, 0x00000020, 0x00000016, 0x00050041, 0x0000000b, 0x00000021,
      0x0000001b, 0x0000000d, 0x0003003e, 0x00000021, 0x00000017, 0x00050041,
      0x0000000b, 0x00000022, 0x00000019, 0x0000000e, 0x0003003e, 0x00000022,
      0x00000013, 0x00050041, 0x0000000b, 0x00000023, 0x0000001a, 0x0000000e,
      0x0003003e, 0x00000023, 0x00000016, 0x00050041, 0x0000000b, 0x00000024,
      0x0000001b, 0x0000000e, 0x0003003e, 0x00000024, 0x00000017, 0x00050041,
      0x0000000b, 0x00000025, 0x00000019, 0x0000000f, 0x0003003e, 0x00000025,
      0x00000014, 0x00050041, 0x0000000b, 0x00000026, 0x0000001a, 0x0000000f,
      0x0003003e, 0x00000026, 0x00000016, 0x00050041, 0x0000000b, 0x00000027,
      0x0000001b, 0x0000000f, 0x0003003e, 0x00000027, 0x00000017, 0x00050041,
      0x0000000b, 0x00000028, 0x00000019, 0x00000010, 0x0003003e, 0x00000028,
      0x00000015, 0x00050041, 0x0000000b, 0x00000029, 0x0000001a, 0x00000010,
      0x0003003e, 0x00000029, 0x00000016, 0x00050041, 0x0000000b, 0x0000002a,
      0x0000001b, 0x00000010, 0x0003003e, 0x0000002a, 0x00000017, 0x0004003d,
      0x00000007, 0x0000002b, 0x00000019, 0x0004003d, 0x00000007, 0x0000002c,
      0x0000001a, 0x0004003d, 0x00000007, 0x0000002d, 0x0000001b, 0x000500c4,
      0x00000007, 0x0000002e, 0x0000002b, 0x0000002c, 0x000500c6, 0x00000007,
      0x0000002f, 0x0000002e, 0x0000002d, 0x00050041, 0x00000009, 0x00000030,
      0x00000002, 0x0000000c, 0x0003003e, 0x00000030, 0x0000002f, 0x000100fd,
      0x00010038,
   };

   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   optimize();
   expect_stores({ 0x000000d5, 0x00000155, 0x000001d5, 0x00000255,
                   0x000002d5 });
}

/* OpTypeVectorIdEXT 用常量给出分量数，其余与八分量 float 的用例相同。 */
TEST_F(LongVector, vector_id_ext_values)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
             %float = OpTypeFloat 32
              %uint = OpTypeInt 32 0
               %int = OpTypeInt 32 1
                %c8 = OpConstant %uint 8
               %v8f = OpTypeVectorIdEXT %float %c8
             %Block = OpTypeStruct %v8f
            %ptr_sb = OpTypePointer StorageBuffer %Block
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8f
         %ptr_fn_v8 = OpTypePointer Function %v8f
          %ptr_fn_f = OpTypePointer Function %float
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
             %int_1 = OpConstant %int 1
             %int_2 = OpConstant %int 2
             %int_3 = OpConstant %int 3
             %int_4 = OpConstant %int 4
             %int_5 = OpConstant %int 5
             %int_6 = OpConstant %int 6
             %int_7 = OpConstant %int 7
              %in_0 = OpConstant %float -1.0
              %in_1 = OpConstant %float -0.5
              %in_2 = OpConstant %float 0.0
              %in_3 = OpConstant %float 0.5
              %in_4 = OpConstant %float 1.0
              %in_5 = OpConstant %float 1.5
              %in_6 = OpConstant %float 2.0
              %in_7 = OpConstant %float 2.5
               %f_2 = OpConstant %float 2
               %f_1 = OpConstant %float 1
              %main = OpFunction %void None %fn
             %entry = OpLabel
               %vin = OpVariable %ptr_fn_v8 Function
              %vtwo = OpVariable %ptr_fn_v8 Function
              %vone = OpVariable %ptr_fn_v8 Function
             %pin_0 = OpAccessChain %ptr_fn_f %vin %int_0
                      OpStore %pin_0 %in_0
            %ptwo_0 = OpAccessChain %ptr_fn_f %vtwo %int_0
                      OpStore %ptwo_0 %f_2
            %pone_0 = OpAccessChain %ptr_fn_f %vone %int_0
                      OpStore %pone_0 %f_1
             %pin_1 = OpAccessChain %ptr_fn_f %vin %int_1
                      OpStore %pin_1 %in_1
            %ptwo_1 = OpAccessChain %ptr_fn_f %vtwo %int_1
                      OpStore %ptwo_1 %f_2
            %pone_1 = OpAccessChain %ptr_fn_f %vone %int_1
                      OpStore %pone_1 %f_1
             %pin_2 = OpAccessChain %ptr_fn_f %vin %int_2
                      OpStore %pin_2 %in_2
            %ptwo_2 = OpAccessChain %ptr_fn_f %vtwo %int_2
                      OpStore %ptwo_2 %f_2
            %pone_2 = OpAccessChain %ptr_fn_f %vone %int_2
                      OpStore %pone_2 %f_1
             %pin_3 = OpAccessChain %ptr_fn_f %vin %int_3
                      OpStore %pin_3 %in_3
            %ptwo_3 = OpAccessChain %ptr_fn_f %vtwo %int_3
                      OpStore %ptwo_3 %f_2
            %pone_3 = OpAccessChain %ptr_fn_f %vone %int_3
                      OpStore %pone_3 %f_1
             %pin_4 = OpAccessChain %ptr_fn_f %vin %int_4
                      OpStore %pin_4 %in_4
            %ptwo_4 = OpAccessChain %ptr_fn_f %vtwo %int_4
                      OpStore %ptwo_4 %f_2
            %pone_4 = OpAccessChain %ptr_fn_f %vone %int_4
                      OpStore %pone_4 %f_1
             %pin_5 = OpAccessChain %ptr_fn_f %vin %int_5
                      OpStore %pin_5 %in_5
            %ptwo_5 = OpAccessChain %ptr_fn_f %vtwo %int_5
                      OpStore %ptwo_5 %f_2
            %pone_5 = OpAccessChain %ptr_fn_f %vone %int_5
                      OpStore %pone_5 %f_1
             %pin_6 = OpAccessChain %ptr_fn_f %vin %int_6
                      OpStore %pin_6 %in_6
            %ptwo_6 = OpAccessChain %ptr_fn_f %vtwo %int_6
                      OpStore %ptwo_6 %f_2
            %pone_6 = OpAccessChain %ptr_fn_f %vone %int_6
                      OpStore %pone_6 %f_1
             %pin_7 = OpAccessChain %ptr_fn_f %vin %int_7
                      OpStore %pin_7 %in_7
            %ptwo_7 = OpAccessChain %ptr_fn_f %vtwo %int_7
                      OpStore %ptwo_7 %f_2
            %pone_7 = OpAccessChain %ptr_fn_f %vone %int_7
                      OpStore %pone_7 %f_1
                 %x = OpLoad %v8f %vin
               %two = OpLoad %v8f %vtwo
               %one = OpLoad %v8f %vone
                 %m = OpFMul %v8f %x %two
                 %r = OpFAdd %v8f %m %one
                 %p = OpAccessChain %ptr_sb_v8 %buf %int_0
                      OpStore %p %r
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000043, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
      0x00060010, 0x00000001, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000003, 0x00000000, 0x00000023, 0x00000000, 0x00030047,
      0x00000003, 0x00000002, 0x00040047, 0x00000002, 0x00000022, 0x00000000,
      0x00040047, 0x00000002, 0x00000021, 0x00000000, 0x00020013, 0x00000004,
      0x00030021, 0x00000005, 0x00000004, 0x00030016, 0x00000006, 0x00000020,
      0x00040015, 0x00000007, 0x00000020, 0x00000000, 0x00040015, 0x00000008,
      0x00000020, 0x00000001, 0x0004002b, 0x00000007, 0x00000009, 0x00000008,
      0x000414a8, 0x0000000a, 0x00000006, 0x00000009, 0x0003001e, 0x00000003,
      0x0000000a, 0x00040020, 0x0000000b, 0x0000000c, 0x00000003, 0x00040020,
      0x0000000c, 0x0000000c, 0x0000000a, 0x00040020, 0x0000000d, 0x00000007,
      0x0000000a, 0x00040020, 0x0000000e, 0x00000007, 0x00000006, 0x0004003b,
      0x0000000b, 0x00000002, 0x0000000c, 0x0004002b, 0x00000008, 0x0000000f,
      0x00000000, 0x0004002b, 0x00000008, 0x00000010, 0x00000001, 0x0004002b,
      0x00000008, 0x00000011, 0x00000002, 0x0004002b, 0x00000008, 0x00000012,
      0x00000003, 0x0004002b, 0x00000008, 0x00000013, 0x00000004, 0x0004002b,
      0x00000008, 0x00000014, 0x00000005, 0x0004002b, 0x00000008, 0x00000015,
      0x00000006, 0x0004002b, 0x00000008, 0x00000016, 0x00000007, 0x0004002b,
      0x00000006, 0x00000017, 0xbf800000, 0x0004002b, 0x00000006, 0x00000018,
      0xbf000000, 0x0004002b, 0x00000006, 0x00000019, 0x00000000, 0x0004002b,
      0x00000006, 0x0000001a, 0x3f000000, 0x0004002b, 0x00000006, 0x0000001b,
      0x3f800000, 0x0004002b, 0x00000006, 0x0000001c, 0x3fc00000, 0x0004002b,
      0x00000006, 0x0000001d, 0x40000000, 0x0004002b, 0x00000006, 0x0000001e,
      0x40200000, 0x0004002b, 0x00000006, 0x0000001f, 0x40000000, 0x0004002b,
      0x00000006, 0x00000020, 0x3f800000, 0x00050036, 0x00000004, 0x00000001,
      0x00000000, 0x00000005, 0x000200f8, 0x00000021, 0x0004003b, 0x0000000d,
      0x00000022, 0x00000007, 0x0004003b, 0x0000000d, 0x00000023, 0x00000007,
      0x0004003b, 0x0000000d, 0x00000024, 0x00000007, 0x00050041, 0x0000000e,
      0x00000025, 0x00000022, 0x0000000f, 0x0003003e, 0x00000025, 0x00000017,
      0x00050041, 0x0000000e, 0x00000026, 0x00000023, 0x0000000f, 0x0003003e,
      0x00000026, 0x0000001f, 0x00050041, 0x0000000e, 0x00000027, 0x00000024,
      0x0000000f, 0x0003003e, 0x00000027, 0x00000020, 0x00050041, 0x0000000e,
      0x00000028, 0x00000022, 0x00000010, 0x0003003e, 0x00000028, 0x00000018,
      0x00050041, 0x0000000e, 0x00000029, 0x00000023, 0x00000010, 0x0003003e,
      0x00000029, 0x0000001f, 0x00050041, 0x0000000e, 0x0000002a, 0x00000024,
      0x00000010, 0x0003003e, 0x0000002a, 0x00000020, 0x00050041, 0x0000000e,
      0x0000002b, 0x00000022, 0x00000011, 0x0003003e, 0x0000002b, 0x00000019,
      0x00050041, 0x0000000e, 0x0000002c, 0x00000023, 0x00000011, 0x0003003e,
      0x0000002c, 0x0000001f, 0x00050041, 0x0000000e, 0x0000002d, 0x00000024,
      0x00000011, 0x0003003e, 0x0000002d, 0x00000020, 0x00050041, 0x0000000e,
      0x0000002e, 0x00000022, 0x00000012, 0x0003003e, 0x0000002e, 0x0000001a,
      0x00050041, 0x0000000e, 0x0000002f, 0x00000023, 0x00000012, 0x0003003e,
      0x0000002f, 0x0000001f, 0x00050041, 0x0000000e, 0x00000030, 0x00000024,
      0x00000012, 0x0003003e, 0x00000030, 0x00000020, 0x00050041, 0x0000000e,
      0x00000031, 0x00000022, 0x00000013, 0x0003003e, 0x00000031, 0x0000001b,
      0x00050041, 0x0000000e, 0x00000032, 0x00000023, 0x00000013, 0x0003003e,
      0x00000032, 0x0000001f, 0x00050041, 0x0000000e, 0x00000033, 0x00000024,
      0x00000013, 0x0003003e, 0x00000033, 0x00000020, 0x00050041, 0x0000000e,
      0x00000034, 0x00000022, 0x00000014, 0x0003003e, 0x00000034, 0x0000001c,
      0x00050041, 0x0000000e, 0x00000035, 0x00000023, 0x00000014, 0x0003003e,
      0x00000035, 0x0000001f, 0x00050041, 0x0000000e, 0x00000036, 0x00000024,
      0x00000014, 0x0003003e, 0x00000036, 0x00000020, 0x00050041, 0x0000000e,
      0x00000037, 0x00000022, 0x00000015, 0x0003003e, 0x00000037, 0x0000001d,
      0x00050041, 0x0000000e, 0x00000038, 0x00000023, 0x00000015, 0x0003003e,
      0x00000038, 0x0000001f, 0x00050041, 0x0000000e, 0x00000039, 0x00000024,
      0x00000015, 0x0003003e, 0x00000039, 0x00000020, 0x00050041, 0x0000000e,
      0x0000003a, 0x00000022, 0x00000016, 0x0003003e, 0x0000003a, 0x0000001e,
      0x00050041, 0x0000000e, 0x0000003b, 0x00000023, 0x00000016, 0x0003003e,
      0x0000003b, 0x0000001f, 0x00050041, 0x0000000e, 0x0000003c, 0x00000024,
      0x00000016, 0x0003003e, 0x0000003c, 0x00000020, 0x0004003d, 0x0000000a,
      0x0000003d, 0x00000022, 0x0004003d, 0x0000000a, 0x0000003e, 0x00000023,
      0x0004003d, 0x0000000a, 0x0000003f, 0x00000024, 0x00050085, 0x0000000a,
      0x00000040, 0x0000003d, 0x0000003e, 0x00050081, 0x0000000a, 0x00000041,
      0x00000040, 0x0000003f, 0x00050041, 0x0000000c, 0x00000042, 0x00000002,
      0x0000000f, 0x0003003e, 0x00000042, 0x00000041, 0x000100fd, 0x00010038,
   };

   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   optimize();
   expect_stores(expect_a);
}

/* 一分量向量按标量处理：没有循环，fadd 的结果只有一个分量。 */
TEST_F(LongVector, vec1_is_scalar)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpMemberDecorate %Block 1 Offset 4
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
             %float = OpTypeFloat 32
               %v1f = OpTypeVector %float 1
               %int = OpTypeInt 32 1
             %Block = OpTypeStruct %v1f %v1f
            %ptr_sb = OpTypePointer StorageBuffer %Block
         %ptr_sb_v1 = OpTypePointer StorageBuffer %v1f
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
             %int_1 = OpConstant %int 1
               %f_1 = OpConstant %float 1
               %one = OpConstantComposite %v1f %f_1
              %main = OpFunction %void None %fn
             %entry = OpLabel
                %p0 = OpAccessChain %ptr_sb_v1 %buf %int_0
                 %x = OpLoad %v1f %p0
                 %r = OpFAdd %v1f %x %one
                %p1 = OpAccessChain %ptr_sb_v1 %buf %int_1
                      OpStore %p1 %r
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000014, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
      0x00060010, 0x00000001, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000003, 0x00000000, 0x00000023, 0x00000000, 0x00050048,
      0x00000003, 0x00000001, 0x00000023, 0x00000004, 0x00030047, 0x00000003,
      0x00000002, 0x00040047, 0x00000002, 0x00000022, 0x00000000, 0x00040047,
      0x00000002, 0x00000021, 0x00000000, 0x00020013, 0x00000004, 0x00030021,
      0x00000005, 0x00000004, 0x00030016, 0x00000006, 0x00000020, 0x00040017,
      0x00000007, 0x00000006, 0x00000001, 0x00040015, 0x00000008, 0x00000020,
      0x00000001, 0x0004001e, 0x00000003, 0x00000007, 0x00000007, 0x00040020,
      0x00000009, 0x0000000c, 0x00000003, 0x00040020, 0x0000000a, 0x0000000c,
      0x00000007, 0x0004003b, 0x00000009, 0x00000002, 0x0000000c, 0x0004002b,
      0x00000008, 0x0000000b, 0x00000000, 0x0004002b, 0x00000008, 0x0000000c,
      0x00000001, 0x0004002b, 0x00000006, 0x0000000d, 0x3f800000, 0x0004002c,
      0x00000007, 0x0000000e, 0x0000000d, 0x00050036, 0x00000004, 0x00000001,
      0x00000000, 0x00000005, 0x000200f8, 0x0000000f, 0x00050041, 0x0000000a,
      0x00000010, 0x00000002, 0x0000000b, 0x0004003d, 0x00000007, 0x00000011,
      0x00000010, 0x00050081, 0x00000007, 0x00000012, 0x00000011, 0x0000000e,
      0x00050041, 0x0000000a, 0x00000013, 0x00000002, 0x0000000c, 0x0003003e,
      0x00000013, 0x00000012, 0x000100fd, 0x00010038,
   };

   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   EXPECT_TRUE(top_level_loops().empty());
   nir_alu_instr *fadd = find_alu(nir_op_fadd);
   ASSERT_NE(fadd, nullptr);
   EXPECT_EQ(fadd->def.num_components, 1u);
   EXPECT_TRUE(exec_list_is_empty(&nir_shader_get_entrypoint(shader)->locals));
}

/* 分量数超过 max_vector_components 时前端失败，并写出两个数值。 */
TEST_F(LongVector, vec1025_exceeds_max)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main"
                      OpExecutionMode %main LocalSize 1 1 1
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
             %float = OpTypeFloat 32
            %v1025f = OpTypeVector %float 1025
          %ptr_fn_v = OpTypePointer Function %v1025f
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %v = OpVariable %ptr_fn_v Function
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000009, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0003000e, 0x00000000, 0x00000001,
      0x0005000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00060010,
      0x00000001, 0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00020013,
      0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000004,
      0x00000020, 0x00040017, 0x00000005, 0x00000004, 0x00000401, 0x00040020,
      0x00000006, 0x00000007, 0x00000005, 0x00050036, 0x00000002, 0x00000001,
      0x00000000, 0x00000003, 0x000200f8, 0x00000007, 0x0004003b, 0x00000006,
      0x00000008, 0x00000007, 0x000100fd, 0x00010038,
   };

   get_nir(sizeof(words) / sizeof(words[0]), words);
   EXPECT_EQ(shader, nullptr);
   EXPECT_NE(errors.find("exceeds the target maximum 1024"), std::string::npos)
      << errors;
}

/* 第一个用例的码流去掉 OpCapability LongVectorEXT：八分量向量不合法。 */
TEST_F(LongVector, vec8_without_capability)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
             %float = OpTypeFloat 32
              %uint = OpTypeInt 32 0
               %int = OpTypeInt 32 1
               %v8f = OpTypeVector %float 8
             %Block = OpTypeStruct %v8f
            %ptr_sb = OpTypePointer StorageBuffer %Block
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8f
         %ptr_fn_v8 = OpTypePointer Function %v8f
          %ptr_fn_f = OpTypePointer Function %float
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
             %int_1 = OpConstant %int 1
             %int_2 = OpConstant %int 2
             %int_3 = OpConstant %int 3
             %int_4 = OpConstant %int 4
             %int_5 = OpConstant %int 5
             %int_6 = OpConstant %int 6
             %int_7 = OpConstant %int 7
              %in_0 = OpConstant %float -1.0
              %in_1 = OpConstant %float -0.5
              %in_2 = OpConstant %float 0.0
              %in_3 = OpConstant %float 0.5
              %in_4 = OpConstant %float 1.0
              %in_5 = OpConstant %float 1.5
              %in_6 = OpConstant %float 2.0
              %in_7 = OpConstant %float 2.5
               %f_2 = OpConstant %float 2
               %f_1 = OpConstant %float 1
              %main = OpFunction %void None %fn
             %entry = OpLabel
               %vin = OpVariable %ptr_fn_v8 Function
              %vtwo = OpVariable %ptr_fn_v8 Function
              %vone = OpVariable %ptr_fn_v8 Function
             %pin_0 = OpAccessChain %ptr_fn_f %vin %int_0
                      OpStore %pin_0 %in_0
            %ptwo_0 = OpAccessChain %ptr_fn_f %vtwo %int_0
                      OpStore %ptwo_0 %f_2
            %pone_0 = OpAccessChain %ptr_fn_f %vone %int_0
                      OpStore %pone_0 %f_1
             %pin_1 = OpAccessChain %ptr_fn_f %vin %int_1
                      OpStore %pin_1 %in_1
            %ptwo_1 = OpAccessChain %ptr_fn_f %vtwo %int_1
                      OpStore %ptwo_1 %f_2
            %pone_1 = OpAccessChain %ptr_fn_f %vone %int_1
                      OpStore %pone_1 %f_1
             %pin_2 = OpAccessChain %ptr_fn_f %vin %int_2
                      OpStore %pin_2 %in_2
            %ptwo_2 = OpAccessChain %ptr_fn_f %vtwo %int_2
                      OpStore %ptwo_2 %f_2
            %pone_2 = OpAccessChain %ptr_fn_f %vone %int_2
                      OpStore %pone_2 %f_1
             %pin_3 = OpAccessChain %ptr_fn_f %vin %int_3
                      OpStore %pin_3 %in_3
            %ptwo_3 = OpAccessChain %ptr_fn_f %vtwo %int_3
                      OpStore %ptwo_3 %f_2
            %pone_3 = OpAccessChain %ptr_fn_f %vone %int_3
                      OpStore %pone_3 %f_1
             %pin_4 = OpAccessChain %ptr_fn_f %vin %int_4
                      OpStore %pin_4 %in_4
            %ptwo_4 = OpAccessChain %ptr_fn_f %vtwo %int_4
                      OpStore %ptwo_4 %f_2
            %pone_4 = OpAccessChain %ptr_fn_f %vone %int_4
                      OpStore %pone_4 %f_1
             %pin_5 = OpAccessChain %ptr_fn_f %vin %int_5
                      OpStore %pin_5 %in_5
            %ptwo_5 = OpAccessChain %ptr_fn_f %vtwo %int_5
                      OpStore %ptwo_5 %f_2
            %pone_5 = OpAccessChain %ptr_fn_f %vone %int_5
                      OpStore %pone_5 %f_1
             %pin_6 = OpAccessChain %ptr_fn_f %vin %int_6
                      OpStore %pin_6 %in_6
            %ptwo_6 = OpAccessChain %ptr_fn_f %vtwo %int_6
                      OpStore %ptwo_6 %f_2
            %pone_6 = OpAccessChain %ptr_fn_f %vone %int_6
                      OpStore %pone_6 %f_1
             %pin_7 = OpAccessChain %ptr_fn_f %vin %int_7
                      OpStore %pin_7 %in_7
            %ptwo_7 = OpAccessChain %ptr_fn_f %vtwo %int_7
                      OpStore %ptwo_7 %f_2
            %pone_7 = OpAccessChain %ptr_fn_f %vone %int_7
                      OpStore %pone_7 %f_1
                 %x = OpLoad %v8f %vin
               %two = OpLoad %v8f %vtwo
               %one = OpLoad %v8f %vone
                 %m = OpFMul %v8f %x %two
                 %r = OpFAdd %v8f %m %one
                 %p = OpAccessChain %ptr_sb_v8 %buf %int_0
                      OpStore %p %r
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000042, 0x00000000, 0x00020011,
      0x00000001, 0x0006000a, 0x5f565053, 0x5f545845, 0x676e6f6c, 0x6365765f,
      0x00726f74, 0x0003000e, 0x00000000, 0x00000001, 0x0006000f, 0x00000005,
      0x00000001, 0x6e69616d, 0x00000000, 0x00000002, 0x00060010, 0x00000001,
      0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00050048, 0x00000003,
      0x00000000, 0x00000023, 0x00000000, 0x00030047, 0x00000003, 0x00000002,
      0x00040047, 0x00000002, 0x00000022, 0x00000000, 0x00040047, 0x00000002,
      0x00000021, 0x00000000, 0x00020013, 0x00000004, 0x00030021, 0x00000005,
      0x00000004, 0x00030016, 0x00000006, 0x00000020, 0x00040015, 0x00000007,
      0x00000020, 0x00000000, 0x00040015, 0x00000008, 0x00000020, 0x00000001,
      0x00040017, 0x00000009, 0x00000006, 0x00000008, 0x0003001e, 0x00000003,
      0x00000009, 0x00040020, 0x0000000a, 0x0000000c, 0x00000003, 0x00040020,
      0x0000000b, 0x0000000c, 0x00000009, 0x00040020, 0x0000000c, 0x00000007,
      0x00000009, 0x00040020, 0x0000000d, 0x00000007, 0x00000006, 0x0004003b,
      0x0000000a, 0x00000002, 0x0000000c, 0x0004002b, 0x00000008, 0x0000000e,
      0x00000000, 0x0004002b, 0x00000008, 0x0000000f, 0x00000001, 0x0004002b,
      0x00000008, 0x00000010, 0x00000002, 0x0004002b, 0x00000008, 0x00000011,
      0x00000003, 0x0004002b, 0x00000008, 0x00000012, 0x00000004, 0x0004002b,
      0x00000008, 0x00000013, 0x00000005, 0x0004002b, 0x00000008, 0x00000014,
      0x00000006, 0x0004002b, 0x00000008, 0x00000015, 0x00000007, 0x0004002b,
      0x00000006, 0x00000016, 0xbf800000, 0x0004002b, 0x00000006, 0x00000017,
      0xbf000000, 0x0004002b, 0x00000006, 0x00000018, 0x00000000, 0x0004002b,
      0x00000006, 0x00000019, 0x3f000000, 0x0004002b, 0x00000006, 0x0000001a,
      0x3f800000, 0x0004002b, 0x00000006, 0x0000001b, 0x3fc00000, 0x0004002b,
      0x00000006, 0x0000001c, 0x40000000, 0x0004002b, 0x00000006, 0x0000001d,
      0x40200000, 0x0004002b, 0x00000006, 0x0000001e, 0x40000000, 0x0004002b,
      0x00000006, 0x0000001f, 0x3f800000, 0x00050036, 0x00000004, 0x00000001,
      0x00000000, 0x00000005, 0x000200f8, 0x00000020, 0x0004003b, 0x0000000c,
      0x00000021, 0x00000007, 0x0004003b, 0x0000000c, 0x00000022, 0x00000007,
      0x0004003b, 0x0000000c, 0x00000023, 0x00000007, 0x00050041, 0x0000000d,
      0x00000024, 0x00000021, 0x0000000e, 0x0003003e, 0x00000024, 0x00000016,
      0x00050041, 0x0000000d, 0x00000025, 0x00000022, 0x0000000e, 0x0003003e,
      0x00000025, 0x0000001e, 0x00050041, 0x0000000d, 0x00000026, 0x00000023,
      0x0000000e, 0x0003003e, 0x00000026, 0x0000001f, 0x00050041, 0x0000000d,
      0x00000027, 0x00000021, 0x0000000f, 0x0003003e, 0x00000027, 0x00000017,
      0x00050041, 0x0000000d, 0x00000028, 0x00000022, 0x0000000f, 0x0003003e,
      0x00000028, 0x0000001e, 0x00050041, 0x0000000d, 0x00000029, 0x00000023,
      0x0000000f, 0x0003003e, 0x00000029, 0x0000001f, 0x00050041, 0x0000000d,
      0x0000002a, 0x00000021, 0x00000010, 0x0003003e, 0x0000002a, 0x00000018,
      0x00050041, 0x0000000d, 0x0000002b, 0x00000022, 0x00000010, 0x0003003e,
      0x0000002b, 0x0000001e, 0x00050041, 0x0000000d, 0x0000002c, 0x00000023,
      0x00000010, 0x0003003e, 0x0000002c, 0x0000001f, 0x00050041, 0x0000000d,
      0x0000002d, 0x00000021, 0x00000011, 0x0003003e, 0x0000002d, 0x00000019,
      0x00050041, 0x0000000d, 0x0000002e, 0x00000022, 0x00000011, 0x0003003e,
      0x0000002e, 0x0000001e, 0x00050041, 0x0000000d, 0x0000002f, 0x00000023,
      0x00000011, 0x0003003e, 0x0000002f, 0x0000001f, 0x00050041, 0x0000000d,
      0x00000030, 0x00000021, 0x00000012, 0x0003003e, 0x00000030, 0x0000001a,
      0x00050041, 0x0000000d, 0x00000031, 0x00000022, 0x00000012, 0x0003003e,
      0x00000031, 0x0000001e, 0x00050041, 0x0000000d, 0x00000032, 0x00000023,
      0x00000012, 0x0003003e, 0x00000032, 0x0000001f, 0x00050041, 0x0000000d,
      0x00000033, 0x00000021, 0x00000013, 0x0003003e, 0x00000033, 0x0000001b,
      0x00050041, 0x0000000d, 0x00000034, 0x00000022, 0x00000013, 0x0003003e,
      0x00000034, 0x0000001e, 0x00050041, 0x0000000d, 0x00000035, 0x00000023,
      0x00000013, 0x0003003e, 0x00000035, 0x0000001f, 0x00050041, 0x0000000d,
      0x00000036, 0x00000021, 0x00000014, 0x0003003e, 0x00000036, 0x0000001c,
      0x00050041, 0x0000000d, 0x00000037, 0x00000022, 0x00000014, 0x0003003e,
      0x00000037, 0x0000001e, 0x00050041, 0x0000000d, 0x00000038, 0x00000023,
      0x00000014, 0x0003003e, 0x00000038, 0x0000001f, 0x00050041, 0x0000000d,
      0x00000039, 0x00000021, 0x00000015, 0x0003003e, 0x00000039, 0x0000001d,
      0x00050041, 0x0000000d, 0x0000003a, 0x00000022, 0x00000015, 0x0003003e,
      0x0000003a, 0x0000001e, 0x00050041, 0x0000000d, 0x0000003b, 0x00000023,
      0x00000015, 0x0003003e, 0x0000003b, 0x0000001f, 0x0004003d, 0x00000009,
      0x0000003c, 0x00000021, 0x0004003d, 0x00000009, 0x0000003d, 0x00000022,
      0x0004003d, 0x00000009, 0x0000003e, 0x00000023, 0x00050085, 0x00000009,
      0x0000003f, 0x0000003c, 0x0000003d, 0x00050081, 0x00000009, 0x00000040,
      0x0000003f, 0x0000003e, 0x00050041, 0x0000000b, 0x00000041, 0x00000002,
      0x0000000e, 0x0003003e, 0x00000041, 0x00000040, 0x000100fd, 0x00010038,
   };

   get_nir(sizeof(words) / sizeof(words[0]), words);
   EXPECT_EQ(shader, nullptr);
   EXPECT_NE(errors.find("Invalid component count for vector type"),
             std::string::npos)
      << errors;
}

/* 不用长向量的四分量着色器：生成的 NIR 与移植长向量之前逐字相同。
 * 期望文本取自移植前的前端（同一码流、同一组选项）。
 */
TEST_F(LongVector, vec4_unchanged)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpMemberDecorate %Block 1 Offset 16
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
             %float = OpTypeFloat 32
               %v4f = OpTypeVector %float 4
               %int = OpTypeInt 32 1
             %Block = OpTypeStruct %v4f %v4f
            %ptr_sb = OpTypePointer StorageBuffer %Block
         %ptr_sb_v4 = OpTypePointer StorageBuffer %v4f
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
             %int_1 = OpConstant %int 1
               %f_2 = OpConstant %float 2
               %f_1 = OpConstant %float 1
               %two = OpConstantComposite %v4f %f_2 %f_2 %f_2 %f_2
               %one = OpConstantComposite %v4f %f_1 %f_1 %f_1 %f_1
              %main = OpFunction %void None %fn
             %entry = OpLabel
                %p0 = OpAccessChain %ptr_sb_v4 %buf %int_0
                 %x = OpLoad %v4f %p0
                 %m = OpFMul %v4f %x %two
                 %r = OpFAdd %v4f %m %one
                %p1 = OpAccessChain %ptr_sb_v4 %buf %int_1
                      OpStore %p1 %r
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000017, 0x00000000, 0x00020011,
      0x00000001, 0x0003000e, 0x00000000, 0x00000001, 0x0006000f, 0x00000005,
      0x00000001, 0x6e69616d, 0x00000000, 0x00000002, 0x00060010, 0x00000001,
      0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00050048, 0x00000003,
      0x00000000, 0x00000023, 0x00000000, 0x00050048, 0x00000003, 0x00000001,
      0x00000023, 0x00000010, 0x00030047, 0x00000003, 0x00000002, 0x00040047,
      0x00000002, 0x00000022, 0x00000000, 0x00040047, 0x00000002, 0x00000021,
      0x00000000, 0x00020013, 0x00000004, 0x00030021, 0x00000005, 0x00000004,
      0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006,
      0x00000004, 0x00040015, 0x00000008, 0x00000020, 0x00000001, 0x0004001e,
      0x00000003, 0x00000007, 0x00000007, 0x00040020, 0x00000009, 0x0000000c,
      0x00000003, 0x00040020, 0x0000000a, 0x0000000c, 0x00000007, 0x0004003b,
      0x00000009, 0x00000002, 0x0000000c, 0x0004002b, 0x00000008, 0x0000000b,
      0x00000000, 0x0004002b, 0x00000008, 0x0000000c, 0x00000001, 0x0004002b,
      0x00000006, 0x0000000d, 0x40000000, 0x0004002b, 0x00000006, 0x0000000e,
      0x3f800000, 0x0007002c, 0x00000007, 0x0000000f, 0x0000000d, 0x0000000d,
      0x0000000d, 0x0000000d, 0x0007002c, 0x00000007, 0x00000010, 0x0000000e,
      0x0000000e, 0x0000000e, 0x0000000e, 0x00050036, 0x00000004, 0x00000001,
      0x00000000, 0x00000005, 0x000200f8, 0x00000011, 0x00050041, 0x0000000a,
      0x00000012, 0x00000002, 0x0000000b, 0x0004003d, 0x00000007, 0x00000013,
      0x00000012, 0x00050085, 0x00000007, 0x00000014, 0x00000013, 0x0000000f,
      0x00050081, 0x00000007, 0x00000015, 0x00000014, 0x00000010, 0x00050041,
      0x0000000a, 0x00000016, 0x00000002, 0x0000000c, 0x0003003e, 0x00000016,
      0x00000015, 0x000100fd, 0x00010038,
   };

   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   EXPECT_TRUE(top_level_loops().empty());

   static const char expected[] = R"NIR(shader: MESA_SHADER_COMPUTE
source_blake3: {0x9a14e049, 0xc50ae16f, 0x5f535eb7, 0xfd46a939, 0x2a68c254, 0x98be27f5, 0x1236d83e, 0xc60e8428}
workgroup_size: 1, 1, 1
num_ssbos: 1
max_subgroup_size: 128
min_subgroup_size: 1
decl_var ssbo INTERP_MODE_NONE restrict block #0 (~0, 0, 0)
decl_function main () (entrypoint)

impl main {
    block b0:   // preds:
    32     %0 = load_const (0x00000000 = 0.000000)
    32x2   %1 = @vulkan_resource_index (%0 (0x0)) (desc_set=0, binding=0, desc_type=SSBO)
    32x2   %2 = @load_vulkan_descriptor (%1) (desc_type=SSBO)
    32x2   %3 = deref_cast (block *)%2 (ssbo block)  (ptr_stride=0, align_mul=0, align_offset=0)
    32x2   %4 = deref_struct &%3->field0 (ssbo vec4)  // &((block *)%2)->field0
    32x4   %5 = @load_deref (%4) (access=none)
    32x4   %6 = load_const (0x40000000, 0x40000000, 0x40000000, 0x40000000) = (2.000000, 2.000000, 2.000000, 2.000000)
    32x4   %7 = fmul %5, %6 (2.000000, 2.000000, 2.000000, 2.000000)
    32x4   %8 = load_const (0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000) = (1.000000, 1.000000, 1.000000, 1.000000)
    32x4   %9 = fadd %7, %8 (1.000000, 1.000000, 1.000000, 1.000000)
    32    %10 = load_const (0x00000000 = 0.000000)
    32x2  %11 = @vulkan_resource_index (%10 (0x0)) (desc_set=0, binding=0, desc_type=SSBO)
    32x2  %12 = @load_vulkan_descriptor (%11) (desc_type=SSBO)
    32x2  %13 = deref_cast (block *)%12 (ssbo block)  (ptr_stride=0, align_mul=0, align_offset=0)
    32x2  %14 = deref_struct &%13->field1 (ssbo vec4)  // &((block *)%12)->field1
                @store_deref (%14, %9) (wrmask=xyzw, access=none)
                return
                // succs: b1
    block b1:
}

)NIR";
   char *actual = nir_shader_as_str(shader, NULL);
   EXPECT_STREQ(actual, expected);
   ralloc_free(actual);
}

/* 长向量常量的物化（vtn_ssa_value 取 OpConstantComposite 一类的值时，
 * 把常量逐分量写进一个临时数组）。下面四个用例的存储缓冲都是两个八分量
 * 成员（偏移 0 与 32），常量直接存进缓冲，不经过 ALU。
 */

/* 第一、二个用例共用的常量 c[k] = k * 0.5 - 1（k = 0..7）；下面的 expect_lv_const
 * 是它的八个单精度位模式。
 */
static const std::vector<uint32_t> expect_lv_const = {
   0xbf800000, 0xbf000000, 0x00000000, 0x3f000000,
   0x3f800000, 0x3fc00000, 0x40000000, 0x40200000,
};

/* 同一块里两次使用同一个八分量常量：只物化一次，第二次复用同一个临时数组。 */
TEST_F(LongVector, const_composite_cached_in_block)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpMemberDecorate %Block 1 Offset 32
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
                 %e = OpTypeFloat 32
                %v8 = OpTypeVector %e 8
             %Block = OpTypeStruct %v8 %v8
            %ptr_sb = OpTypePointer StorageBuffer %Block
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
             %int_1 = OpConstant %int 1
              %in_0 = OpConstant %e -1.0
              %in_1 = OpConstant %e -0.5
              %in_2 = OpConstant %e 0.0
              %in_3 = OpConstant %e 0.5
              %in_4 = OpConstant %e 1.0
              %in_5 = OpConstant %e 1.5
              %in_6 = OpConstant %e 2.0
              %in_7 = OpConstant %e 2.5
                 %c = OpConstantComposite %v8 %in_0 %in_1 %in_2 %in_3 %in_4 %in_5 %in_6 %in_7
              %main = OpFunction %void None %fn
             %entry = OpLabel
                %p0 = OpAccessChain %ptr_sb_v8 %buf %int_0
                      OpStore %p0 %c
                %p1 = OpAccessChain %ptr_sb_v8 %buf %int_1
                      OpStore %p1 %c
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000019, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
      0x00060010, 0x00000001, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000003, 0x00000000, 0x00000023, 0x00000000, 0x00050048,
      0x00000003, 0x00000001, 0x00000023, 0x00000020, 0x00030047, 0x00000003,
      0x00000002, 0x00040047, 0x00000002, 0x00000022, 0x00000000, 0x00040047,
      0x00000002, 0x00000021, 0x00000000, 0x00020013, 0x00000004, 0x00030021,
      0x00000005, 0x00000004, 0x00040015, 0x00000006, 0x00000020, 0x00000001,
      0x00030016, 0x00000007, 0x00000020, 0x00040017, 0x00000008, 0x00000007,
      0x00000008, 0x0004001e, 0x00000003, 0x00000008, 0x00000008, 0x00040020,
      0x00000009, 0x0000000c, 0x00000003, 0x00040020, 0x0000000a, 0x0000000c,
      0x00000008, 0x0004003b, 0x00000009, 0x00000002, 0x0000000c, 0x0004002b,
      0x00000006, 0x0000000b, 0x00000000, 0x0004002b, 0x00000006, 0x0000000c,
      0x00000001, 0x0004002b, 0x00000007, 0x0000000d, 0xbf800000, 0x0004002b,
      0x00000007, 0x0000000e, 0xbf000000, 0x0004002b, 0x00000007, 0x0000000f,
      0x00000000, 0x0004002b, 0x00000007, 0x00000010, 0x3f000000, 0x0004002b,
      0x00000007, 0x00000011, 0x3f800000, 0x0004002b, 0x00000007, 0x00000012,
      0x3fc00000, 0x0004002b, 0x00000007, 0x00000013, 0x40000000, 0x0004002b,
      0x00000007, 0x00000014, 0x40200000, 0x000b002c, 0x00000008, 0x00000015,
      0x0000000d, 0x0000000e, 0x0000000f, 0x00000010, 0x00000011, 0x00000012,
      0x00000013, 0x00000014, 0x00050036, 0x00000004, 0x00000001, 0x00000000,
      0x00000005, 0x000200f8, 0x00000016, 0x00050041, 0x0000000a, 0x00000017,
      0x00000002, 0x0000000b, 0x0003003e, 0x00000017, 0x00000015, 0x00050041,
      0x0000000a, 0x00000018, 0x00000002, 0x0000000c, 0x0003003e, 0x00000018,
      0x00000015, 0x000100fd, 0x00010038,
   };
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   /* 一次物化：一个临时数组、八条常量写入。 */
   EXPECT_EQ(temp_var_count(), 1u);
   EXPECT_EQ(const_stores_to_temps(), 8u);

   optimize();
   expect_member_stores(0, expect_lv_const);
   expect_member_stores(1, expect_lv_const);
}

/* 同一常量在两个块里各用一次：缓存在每块开始时清空，每块各物化一次，
 * 物化不跨控制流。
 */
TEST_F(LongVector, const_composite_per_block)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpMemberDecorate %Block 1 Offset 32
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
                 %e = OpTypeFloat 32
                %v8 = OpTypeVector %e 8
             %Block = OpTypeStruct %v8 %v8
            %ptr_sb = OpTypePointer StorageBuffer %Block
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
             %int_1 = OpConstant %int 1
              %in_0 = OpConstant %e -1.0
              %in_1 = OpConstant %e -0.5
              %in_2 = OpConstant %e 0.0
              %in_3 = OpConstant %e 0.5
              %in_4 = OpConstant %e 1.0
              %in_5 = OpConstant %e 1.5
              %in_6 = OpConstant %e 2.0
              %in_7 = OpConstant %e 2.5
                 %c = OpConstantComposite %v8 %in_0 %in_1 %in_2 %in_3 %in_4 %in_5 %in_6 %in_7
              %main = OpFunction %void None %fn
             %entry = OpLabel
                %p0 = OpAccessChain %ptr_sb_v8 %buf %int_0
                      OpStore %p0 %c
                      OpBranch %next
              %next = OpLabel
                %p1 = OpAccessChain %ptr_sb_v8 %buf %int_1
                      OpStore %p1 %c
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x0000001a, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
      0x00060010, 0x00000001, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000003, 0x00000000, 0x00000023, 0x00000000, 0x00050048,
      0x00000003, 0x00000001, 0x00000023, 0x00000020, 0x00030047, 0x00000003,
      0x00000002, 0x00040047, 0x00000002, 0x00000022, 0x00000000, 0x00040047,
      0x00000002, 0x00000021, 0x00000000, 0x00020013, 0x00000004, 0x00030021,
      0x00000005, 0x00000004, 0x00040015, 0x00000006, 0x00000020, 0x00000001,
      0x00030016, 0x00000007, 0x00000020, 0x00040017, 0x00000008, 0x00000007,
      0x00000008, 0x0004001e, 0x00000003, 0x00000008, 0x00000008, 0x00040020,
      0x00000009, 0x0000000c, 0x00000003, 0x00040020, 0x0000000a, 0x0000000c,
      0x00000008, 0x0004003b, 0x00000009, 0x00000002, 0x0000000c, 0x0004002b,
      0x00000006, 0x0000000b, 0x00000000, 0x0004002b, 0x00000006, 0x0000000c,
      0x00000001, 0x0004002b, 0x00000007, 0x0000000d, 0xbf800000, 0x0004002b,
      0x00000007, 0x0000000e, 0xbf000000, 0x0004002b, 0x00000007, 0x0000000f,
      0x00000000, 0x0004002b, 0x00000007, 0x00000010, 0x3f000000, 0x0004002b,
      0x00000007, 0x00000011, 0x3f800000, 0x0004002b, 0x00000007, 0x00000012,
      0x3fc00000, 0x0004002b, 0x00000007, 0x00000013, 0x40000000, 0x0004002b,
      0x00000007, 0x00000014, 0x40200000, 0x000b002c, 0x00000008, 0x00000015,
      0x0000000d, 0x0000000e, 0x0000000f, 0x00000010, 0x00000011, 0x00000012,
      0x00000013, 0x00000014, 0x00050036, 0x00000004, 0x00000001, 0x00000000,
      0x00000005, 0x000200f8, 0x00000016, 0x00050041, 0x0000000a, 0x00000017,
      0x00000002, 0x0000000b, 0x0003003e, 0x00000017, 0x00000015, 0x000200f9,
      0x00000018, 0x000200f8, 0x00000018, 0x00050041, 0x0000000a, 0x00000019,
      0x00000002, 0x0000000c, 0x0003003e, 0x00000019, 0x00000015, 0x000100fd,
      0x00010038,
   };
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   EXPECT_EQ(temp_var_count(), 2u);
   EXPECT_EQ(const_stores_to_temps(), 16u);

   optimize();
   expect_member_stores(0, expect_lv_const);
   expect_member_stores(1, expect_lv_const);
}

/* 八分量 OpConstantNull：化简后写回八个 0。 */
TEST_F(LongVector, const_null_values)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpMemberDecorate %Block 1 Offset 32
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
                 %e = OpTypeFloat 32
                %v8 = OpTypeVector %e 8
             %Block = OpTypeStruct %v8 %v8
            %ptr_sb = OpTypePointer StorageBuffer %Block
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
             %int_1 = OpConstant %int 1
                 %z = OpConstantNull %v8
              %main = OpFunction %void None %fn
             %entry = OpLabel
                %p0 = OpAccessChain %ptr_sb_v8 %buf %int_0
                      OpStore %p0 %z
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000010, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
      0x00060010, 0x00000001, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000003, 0x00000000, 0x00000023, 0x00000000, 0x00050048,
      0x00000003, 0x00000001, 0x00000023, 0x00000020, 0x00030047, 0x00000003,
      0x00000002, 0x00040047, 0x00000002, 0x00000022, 0x00000000, 0x00040047,
      0x00000002, 0x00000021, 0x00000000, 0x00020013, 0x00000004, 0x00030021,
      0x00000005, 0x00000004, 0x00040015, 0x00000006, 0x00000020, 0x00000001,
      0x00030016, 0x00000007, 0x00000020, 0x00040017, 0x00000008, 0x00000007,
      0x00000008, 0x0004001e, 0x00000003, 0x00000008, 0x00000008, 0x00040020,
      0x00000009, 0x0000000c, 0x00000003, 0x00040020, 0x0000000a, 0x0000000c,
      0x00000008, 0x0004003b, 0x00000009, 0x00000002, 0x0000000c, 0x0004002b,
      0x00000006, 0x0000000b, 0x00000000, 0x0004002b, 0x00000006, 0x0000000c,
      0x00000001, 0x0003002e, 0x00000008, 0x0000000d, 0x00050036, 0x00000004,
      0x00000001, 0x00000000, 0x00000005, 0x000200f8, 0x0000000e, 0x00050041,
      0x0000000a, 0x0000000f, 0x00000002, 0x0000000b, 0x0003003e, 0x0000000f,
      0x0000000d, 0x000100fd, 0x00010038,
   };
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   optimize();
   expect_member_stores(0, std::vector<uint32_t>(8, 0x00000000));
}

/* 八分量 OpSpecConstantComposite：分量 0 是 SpecId 0 的特化常量（模块里的
 * 缺省值 0，特化为 3），分量 k（k = 1..7）是字面量 k。成员 1 另存
 * OpSpecConstantOp IAdd 加 0x100 的结果，覆盖长向量的逐分量常量求值。
 * 期望值由生成码流的脚本算出。
 */
TEST_F(LongVector, spec_constant_composite_values)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpDecorate %sc0 SpecId 0
                      OpMemberDecorate %Block 0 Offset 0
                      OpMemberDecorate %Block 1 Offset 32
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
                 %e = OpTypeInt 32 0
                %v8 = OpTypeVector %e 8
             %Block = OpTypeStruct %v8 %v8
            %ptr_sb = OpTypePointer StorageBuffer %Block
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
             %int_1 = OpConstant %int 1
               %sc0 = OpSpecConstant %e 0
               %u_1 = OpConstant %e 1
               %u_2 = OpConstant %e 2
               %u_3 = OpConstant %e 3
               %u_4 = OpConstant %e 4
               %u_5 = OpConstant %e 5
               %u_6 = OpConstant %e 6
               %u_7 = OpConstant %e 7
             %u_100 = OpConstant %e 256
                 %s = OpSpecConstantComposite %v8 %sc0 %u_1 %u_2 %u_3 %u_4 %u_5 %u_6 %u_7
                 %h = OpConstantComposite %v8 %u_100 %u_100 %u_100 %u_100 %u_100 %u_100 %u_100 %u_100
                 %t = OpSpecConstantOp %v8 IAdd %s %h
              %main = OpFunction %void None %fn
             %entry = OpLabel
                %p0 = OpAccessChain %ptr_sb_v8 %buf %int_0
                      OpStore %p0 %s
                %p1 = OpAccessChain %ptr_sb_v8 %buf %int_1
                      OpStore %p1 %t
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x0000001c, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
      0x00060010, 0x00000001, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00040047, 0x00000003, 0x00000001, 0x00000000, 0x00050048, 0x00000004,
      0x00000000, 0x00000023, 0x00000000, 0x00050048, 0x00000004, 0x00000001,
      0x00000023, 0x00000020, 0x00030047, 0x00000004, 0x00000002, 0x00040047,
      0x00000002, 0x00000022, 0x00000000, 0x00040047, 0x00000002, 0x00000021,
      0x00000000, 0x00020013, 0x00000005, 0x00030021, 0x00000006, 0x00000005,
      0x00040015, 0x00000007, 0x00000020, 0x00000001, 0x00040015, 0x00000008,
      0x00000020, 0x00000000, 0x00040017, 0x00000009, 0x00000008, 0x00000008,
      0x0004001e, 0x00000004, 0x00000009, 0x00000009, 0x00040020, 0x0000000a,
      0x0000000c, 0x00000004, 0x00040020, 0x0000000b, 0x0000000c, 0x00000009,
      0x0004003b, 0x0000000a, 0x00000002, 0x0000000c, 0x0004002b, 0x00000007,
      0x0000000c, 0x00000000, 0x0004002b, 0x00000007, 0x0000000d, 0x00000001,
      0x00040032, 0x00000008, 0x00000003, 0x00000000, 0x0004002b, 0x00000008,
      0x0000000e, 0x00000001, 0x0004002b, 0x00000008, 0x0000000f, 0x00000002,
      0x0004002b, 0x00000008, 0x00000010, 0x00000003, 0x0004002b, 0x00000008,
      0x00000011, 0x00000004, 0x0004002b, 0x00000008, 0x00000012, 0x00000005,
      0x0004002b, 0x00000008, 0x00000013, 0x00000006, 0x0004002b, 0x00000008,
      0x00000014, 0x00000007, 0x0004002b, 0x00000008, 0x00000015, 0x00000100,
      0x000b0033, 0x00000009, 0x00000016, 0x00000003, 0x0000000e, 0x0000000f,
      0x00000010, 0x00000011, 0x00000012, 0x00000013, 0x00000014, 0x000b002c,
      0x00000009, 0x00000017, 0x00000015, 0x00000015, 0x00000015, 0x00000015,
      0x00000015, 0x00000015, 0x00000015, 0x00000015, 0x00060034, 0x00000009,
      0x00000018, 0x00000080, 0x00000016, 0x00000017, 0x00050036, 0x00000005,
      0x00000001, 0x00000000, 0x00000006, 0x000200f8, 0x00000019, 0x00050041,
      0x0000000b, 0x0000001a, 0x00000002, 0x0000000c, 0x0003003e, 0x0000001a,
      0x00000016, 0x00050041, 0x0000000b, 0x0000001b, 0x00000002, 0x0000000d,
      0x0003003e, 0x0000001b, 0x00000018, 0x000100fd, 0x00010038,
   };
   nir_spirv_specialization spec = {};
   spec.id = 0;
   spec.value = nir_const_value_for_uint(3, 32);
   shader = spirv_to_nir(words, sizeof(words) / sizeof(words[0]), &spec, 1,
                         MESA_SHADER_COMPUTE, "main", &spirv_options,
                         &nir_options);
   ASSERT_NE(shader, nullptr) << errors;

   optimize();
   expect_member_stores(0, {
      0x00000003, 0x00000001, 0x00000002, 0x00000003,
      0x00000004, 0x00000005, 0x00000006, 0x00000007,
   });
   expect_member_stores(1, {
      0x00000103, 0x00000101, 0x00000102, 0x00000103,
      0x00000104, 0x00000105, 0x00000106, 0x00000107,
   });
}

/* 组合用例的码流共用一个存储缓冲：成员 0 是八分量 float，成员 1 是 float，
 * 成员 2 是 uint（动态下标的输入）。输入是标量常量 in[k] = k * 0.5 - 1
 * （k = 0..7，八个值见 expect_a_in）；期望值由这条输入与各用例的算式得到。
 */
static const std::vector<uint32_t> expect_a_in = {
   0xbf800000, 0xbf000000, 0x00000000, 0x3f000000,
   0x3f800000, 0x3fc00000, 0x40000000, 0x40200000,
};

/* 由八个标量 OpCompositeConstruct 八分量向量：写回成员 0，与 expect_a_in 逐分相同。 */
TEST_F(LongVector, composite_construct_scalars)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpMemberDecorate %Block 1 Offset 32
                      OpMemberDecorate %Block 2 Offset 36
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
              %uint = OpTypeInt 32 0
             %float = OpTypeFloat 32
                %v8 = OpTypeVector %float 8
             %Block = OpTypeStruct %v8 %float %uint
            %ptr_sb = OpTypePointer StorageBuffer %Block
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8
          %ptr_sb_f = OpTypePointer StorageBuffer %float
          %ptr_sb_u = OpTypePointer StorageBuffer %uint
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
             %int_1 = OpConstant %int 1
             %int_2 = OpConstant %int 2
              %in_0 = OpConstant %float -1.0
              %in_1 = OpConstant %float -0.5
              %in_2 = OpConstant %float 0.0
              %in_3 = OpConstant %float 0.5
              %in_4 = OpConstant %float 1.0
              %in_5 = OpConstant %float 1.5
              %in_6 = OpConstant %float 2.0
              %in_7 = OpConstant %float 2.5
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %v = OpCompositeConstruct %v8 %in_0 %in_1 %in_2 %in_3 %in_4 %in_5 %in_6 %in_7
                %p0 = OpAccessChain %ptr_sb_v8 %buf %int_0
                      OpStore %p0 %v
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x0000001c, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
      0x00060010, 0x00000001, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000003, 0x00000000, 0x00000023, 0x00000000, 0x00050048,
      0x00000003, 0x00000001, 0x00000023, 0x00000020, 0x00050048, 0x00000003,
      0x00000002, 0x00000023, 0x00000024, 0x00030047, 0x00000003, 0x00000002,
      0x00040047, 0x00000002, 0x00000022, 0x00000000, 0x00040047, 0x00000002,
      0x00000021, 0x00000000, 0x00020013, 0x00000004, 0x00030021, 0x00000005,
      0x00000004, 0x00040015, 0x00000006, 0x00000020, 0x00000001, 0x00040015,
      0x00000007, 0x00000020, 0x00000000, 0x00030016, 0x00000008, 0x00000020,
      0x00040017, 0x00000009, 0x00000008, 0x00000008, 0x0005001e, 0x00000003,
      0x00000009, 0x00000008, 0x00000007, 0x00040020, 0x0000000a, 0x0000000c,
      0x00000003, 0x00040020, 0x0000000b, 0x0000000c, 0x00000009, 0x00040020,
      0x0000000c, 0x0000000c, 0x00000008, 0x00040020, 0x0000000d, 0x0000000c,
      0x00000007, 0x0004003b, 0x0000000a, 0x00000002, 0x0000000c, 0x0004002b,
      0x00000006, 0x0000000e, 0x00000000, 0x0004002b, 0x00000006, 0x0000000f,
      0x00000001, 0x0004002b, 0x00000006, 0x00000010, 0x00000002, 0x0004002b,
      0x00000008, 0x00000011, 0xbf800000, 0x0004002b, 0x00000008, 0x00000012,
      0xbf000000, 0x0004002b, 0x00000008, 0x00000013, 0x00000000, 0x0004002b,
      0x00000008, 0x00000014, 0x3f000000, 0x0004002b, 0x00000008, 0x00000015,
      0x3f800000, 0x0004002b, 0x00000008, 0x00000016, 0x3fc00000, 0x0004002b,
      0x00000008, 0x00000017, 0x40000000, 0x0004002b, 0x00000008, 0x00000018,
      0x40200000, 0x00050036, 0x00000004, 0x00000001, 0x00000000, 0x00000005,
      0x000200f8, 0x00000019, 0x000b0050, 0x00000009, 0x0000001a, 0x00000011,
      0x00000012, 0x00000013, 0x00000014, 0x00000015, 0x00000016, 0x00000017,
      0x00000018, 0x00050041, 0x0000000b, 0x0000001b, 0x00000002, 0x0000000e,
      0x0003003e, 0x0000001b, 0x0000001a, 0x000100fd, 0x00010038,
   };
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   /* 结果是数组变量，不生成八分量的 NIR 向量。 */
   EXPECT_LE(max_def_components(), 4u);

   optimize();
   expect_member_stores(0, expect_a_in);
}

/* 由两个四分量向量拼成八分量向量：写回成员 0，与 expect_a_in 逐分相同。 */
TEST_F(LongVector, composite_construct_vec4s)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpMemberDecorate %Block 1 Offset 32
                      OpMemberDecorate %Block 2 Offset 36
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
              %uint = OpTypeInt 32 0
             %float = OpTypeFloat 32
                %v8 = OpTypeVector %float 8
                %v4 = OpTypeVector %float 4
             %Block = OpTypeStruct %v8 %float %uint
            %ptr_sb = OpTypePointer StorageBuffer %Block
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8
          %ptr_sb_f = OpTypePointer StorageBuffer %float
          %ptr_sb_u = OpTypePointer StorageBuffer %uint
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
             %int_1 = OpConstant %int 1
             %int_2 = OpConstant %int 2
              %in_0 = OpConstant %float -1.0
              %in_1 = OpConstant %float -0.5
              %in_2 = OpConstant %float 0.0
              %in_3 = OpConstant %float 0.5
              %in_4 = OpConstant %float 1.0
              %in_5 = OpConstant %float 1.5
              %in_6 = OpConstant %float 2.0
              %in_7 = OpConstant %float 2.5
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %a = OpCompositeConstruct %v4 %in_0 %in_1 %in_2 %in_3
                 %b = OpCompositeConstruct %v4 %in_4 %in_5 %in_6 %in_7
                 %v = OpCompositeConstruct %v8 %a %b
                %p0 = OpAccessChain %ptr_sb_v8 %buf %int_0
                      OpStore %p0 %v
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x0000001f, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
      0x00060010, 0x00000001, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000003, 0x00000000, 0x00000023, 0x00000000, 0x00050048,
      0x00000003, 0x00000001, 0x00000023, 0x00000020, 0x00050048, 0x00000003,
      0x00000002, 0x00000023, 0x00000024, 0x00030047, 0x00000003, 0x00000002,
      0x00040047, 0x00000002, 0x00000022, 0x00000000, 0x00040047, 0x00000002,
      0x00000021, 0x00000000, 0x00020013, 0x00000004, 0x00030021, 0x00000005,
      0x00000004, 0x00040015, 0x00000006, 0x00000020, 0x00000001, 0x00040015,
      0x00000007, 0x00000020, 0x00000000, 0x00030016, 0x00000008, 0x00000020,
      0x00040017, 0x00000009, 0x00000008, 0x00000008, 0x00040017, 0x0000000a,
      0x00000008, 0x00000004, 0x0005001e, 0x00000003, 0x00000009, 0x00000008,
      0x00000007, 0x00040020, 0x0000000b, 0x0000000c, 0x00000003, 0x00040020,
      0x0000000c, 0x0000000c, 0x00000009, 0x00040020, 0x0000000d, 0x0000000c,
      0x00000008, 0x00040020, 0x0000000e, 0x0000000c, 0x00000007, 0x0004003b,
      0x0000000b, 0x00000002, 0x0000000c, 0x0004002b, 0x00000006, 0x0000000f,
      0x00000000, 0x0004002b, 0x00000006, 0x00000010, 0x00000001, 0x0004002b,
      0x00000006, 0x00000011, 0x00000002, 0x0004002b, 0x00000008, 0x00000012,
      0xbf800000, 0x0004002b, 0x00000008, 0x00000013, 0xbf000000, 0x0004002b,
      0x00000008, 0x00000014, 0x00000000, 0x0004002b, 0x00000008, 0x00000015,
      0x3f000000, 0x0004002b, 0x00000008, 0x00000016, 0x3f800000, 0x0004002b,
      0x00000008, 0x00000017, 0x3fc00000, 0x0004002b, 0x00000008, 0x00000018,
      0x40000000, 0x0004002b, 0x00000008, 0x00000019, 0x40200000, 0x00050036,
      0x00000004, 0x00000001, 0x00000000, 0x00000005, 0x000200f8, 0x0000001a,
      0x00070050, 0x0000000a, 0x0000001b, 0x00000012, 0x00000013, 0x00000014,
      0x00000015, 0x00070050, 0x0000000a, 0x0000001c, 0x00000016, 0x00000017,
      0x00000018, 0x00000019, 0x00050050, 0x00000009, 0x0000001d, 0x0000001b,
      0x0000001c, 0x00050041, 0x0000000c, 0x0000001e, 0x00000002, 0x0000000f,
      0x0003003e, 0x0000001e, 0x0000001d, 0x000100fd, 0x00010038,
   };
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   /* 结果是数组变量，不生成八分量的 NIR 向量。 */
   EXPECT_LE(max_def_components(), 4u);

   optimize();
   expect_member_stores(0, expect_a_in);
}

/* OpCompositeExtract 取八分量向量的第 5 个分量：in[5] = 1.5。 */
TEST_F(LongVector, composite_extract)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpMemberDecorate %Block 1 Offset 32
                      OpMemberDecorate %Block 2 Offset 36
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
              %uint = OpTypeInt 32 0
             %float = OpTypeFloat 32
                %v8 = OpTypeVector %float 8
             %Block = OpTypeStruct %v8 %float %uint
            %ptr_sb = OpTypePointer StorageBuffer %Block
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8
          %ptr_sb_f = OpTypePointer StorageBuffer %float
          %ptr_sb_u = OpTypePointer StorageBuffer %uint
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
             %int_1 = OpConstant %int 1
             %int_2 = OpConstant %int 2
              %in_0 = OpConstant %float -1.0
              %in_1 = OpConstant %float -0.5
              %in_2 = OpConstant %float 0.0
              %in_3 = OpConstant %float 0.5
              %in_4 = OpConstant %float 1.0
              %in_5 = OpConstant %float 1.5
              %in_6 = OpConstant %float 2.0
              %in_7 = OpConstant %float 2.5
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %v = OpCompositeConstruct %v8 %in_0 %in_1 %in_2 %in_3 %in_4 %in_5 %in_6 %in_7
                 %x = OpCompositeExtract %float %v 5
                %p1 = OpAccessChain %ptr_sb_f %buf %int_1
                      OpStore %p1 %x
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x0000001d, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
      0x00060010, 0x00000001, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000003, 0x00000000, 0x00000023, 0x00000000, 0x00050048,
      0x00000003, 0x00000001, 0x00000023, 0x00000020, 0x00050048, 0x00000003,
      0x00000002, 0x00000023, 0x00000024, 0x00030047, 0x00000003, 0x00000002,
      0x00040047, 0x00000002, 0x00000022, 0x00000000, 0x00040047, 0x00000002,
      0x00000021, 0x00000000, 0x00020013, 0x00000004, 0x00030021, 0x00000005,
      0x00000004, 0x00040015, 0x00000006, 0x00000020, 0x00000001, 0x00040015,
      0x00000007, 0x00000020, 0x00000000, 0x00030016, 0x00000008, 0x00000020,
      0x00040017, 0x00000009, 0x00000008, 0x00000008, 0x0005001e, 0x00000003,
      0x00000009, 0x00000008, 0x00000007, 0x00040020, 0x0000000a, 0x0000000c,
      0x00000003, 0x00040020, 0x0000000b, 0x0000000c, 0x00000009, 0x00040020,
      0x0000000c, 0x0000000c, 0x00000008, 0x00040020, 0x0000000d, 0x0000000c,
      0x00000007, 0x0004003b, 0x0000000a, 0x00000002, 0x0000000c, 0x0004002b,
      0x00000006, 0x0000000e, 0x00000000, 0x0004002b, 0x00000006, 0x0000000f,
      0x00000001, 0x0004002b, 0x00000006, 0x00000010, 0x00000002, 0x0004002b,
      0x00000008, 0x00000011, 0xbf800000, 0x0004002b, 0x00000008, 0x00000012,
      0xbf000000, 0x0004002b, 0x00000008, 0x00000013, 0x00000000, 0x0004002b,
      0x00000008, 0x00000014, 0x3f000000, 0x0004002b, 0x00000008, 0x00000015,
      0x3f800000, 0x0004002b, 0x00000008, 0x00000016, 0x3fc00000, 0x0004002b,
      0x00000008, 0x00000017, 0x40000000, 0x0004002b, 0x00000008, 0x00000018,
      0x40200000, 0x00050036, 0x00000004, 0x00000001, 0x00000000, 0x00000005,
      0x000200f8, 0x00000019, 0x000b0050, 0x00000009, 0x0000001a, 0x00000011,
      0x00000012, 0x00000013, 0x00000014, 0x00000015, 0x00000016, 0x00000017,
      0x00000018, 0x00050051, 0x00000008, 0x0000001b, 0x0000001a, 0x00000005,
      0x00050041, 0x0000000c, 0x0000001c, 0x00000002, 0x0000000f, 0x0003003e,
      0x0000001c, 0x0000001b, 0x000100fd, 0x00010038,
   };
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   optimize();
   EXPECT_EQ(ssbo_scalar_member_store(1), 0x3fc00000u);
}

/* OpVectorExtractDynamic 的下标从存储缓冲读入：长向量是数组变量，
 * 取分量是以非常量下标读数组（未化简的 NIR）。
 */
TEST_F(LongVector, vector_extract_dynamic)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpMemberDecorate %Block 1 Offset 32
                      OpMemberDecorate %Block 2 Offset 36
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
              %uint = OpTypeInt 32 0
             %float = OpTypeFloat 32
                %v8 = OpTypeVector %float 8
             %Block = OpTypeStruct %v8 %float %uint
            %ptr_sb = OpTypePointer StorageBuffer %Block
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8
          %ptr_sb_f = OpTypePointer StorageBuffer %float
          %ptr_sb_u = OpTypePointer StorageBuffer %uint
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
             %int_1 = OpConstant %int 1
             %int_2 = OpConstant %int 2
              %in_0 = OpConstant %float -1.0
              %in_1 = OpConstant %float -0.5
              %in_2 = OpConstant %float 0.0
              %in_3 = OpConstant %float 0.5
              %in_4 = OpConstant %float 1.0
              %in_5 = OpConstant %float 1.5
              %in_6 = OpConstant %float 2.0
              %in_7 = OpConstant %float 2.5
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %v = OpCompositeConstruct %v8 %in_0 %in_1 %in_2 %in_3 %in_4 %in_5 %in_6 %in_7
                %pi = OpAccessChain %ptr_sb_u %buf %int_2
                 %i = OpLoad %uint %pi
                 %x = OpVectorExtractDynamic %float %v %i
                %p1 = OpAccessChain %ptr_sb_f %buf %int_1
                      OpStore %p1 %x
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x0000001f, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
      0x00060010, 0x00000001, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000003, 0x00000000, 0x00000023, 0x00000000, 0x00050048,
      0x00000003, 0x00000001, 0x00000023, 0x00000020, 0x00050048, 0x00000003,
      0x00000002, 0x00000023, 0x00000024, 0x00030047, 0x00000003, 0x00000002,
      0x00040047, 0x00000002, 0x00000022, 0x00000000, 0x00040047, 0x00000002,
      0x00000021, 0x00000000, 0x00020013, 0x00000004, 0x00030021, 0x00000005,
      0x00000004, 0x00040015, 0x00000006, 0x00000020, 0x00000001, 0x00040015,
      0x00000007, 0x00000020, 0x00000000, 0x00030016, 0x00000008, 0x00000020,
      0x00040017, 0x00000009, 0x00000008, 0x00000008, 0x0005001e, 0x00000003,
      0x00000009, 0x00000008, 0x00000007, 0x00040020, 0x0000000a, 0x0000000c,
      0x00000003, 0x00040020, 0x0000000b, 0x0000000c, 0x00000009, 0x00040020,
      0x0000000c, 0x0000000c, 0x00000008, 0x00040020, 0x0000000d, 0x0000000c,
      0x00000007, 0x0004003b, 0x0000000a, 0x00000002, 0x0000000c, 0x0004002b,
      0x00000006, 0x0000000e, 0x00000000, 0x0004002b, 0x00000006, 0x0000000f,
      0x00000001, 0x0004002b, 0x00000006, 0x00000010, 0x00000002, 0x0004002b,
      0x00000008, 0x00000011, 0xbf800000, 0x0004002b, 0x00000008, 0x00000012,
      0xbf000000, 0x0004002b, 0x00000008, 0x00000013, 0x00000000, 0x0004002b,
      0x00000008, 0x00000014, 0x3f000000, 0x0004002b, 0x00000008, 0x00000015,
      0x3f800000, 0x0004002b, 0x00000008, 0x00000016, 0x3fc00000, 0x0004002b,
      0x00000008, 0x00000017, 0x40000000, 0x0004002b, 0x00000008, 0x00000018,
      0x40200000, 0x00050036, 0x00000004, 0x00000001, 0x00000000, 0x00000005,
      0x000200f8, 0x00000019, 0x000b0050, 0x00000009, 0x0000001a, 0x00000011,
      0x00000012, 0x00000013, 0x00000014, 0x00000015, 0x00000016, 0x00000017,
      0x00000018, 0x00050041, 0x0000000d, 0x0000001b, 0x00000002, 0x00000010,
      0x0004003d, 0x00000007, 0x0000001c, 0x0000001b, 0x0005004d, 0x00000008,
      0x0000001d, 0x0000001a, 0x0000001c, 0x00050041, 0x0000000c, 0x0000001e,
      0x00000002, 0x0000000f, 0x0003003e, 0x0000001e, 0x0000001d, 0x000100fd,
      0x00010038,
   };
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   EXPECT_GE(indirect_temp_array_loads(), 1u);
}

/* OpVectorShuffle 取 7 6 5 4 3 2 1 0：写回成员 0，expect_a_in 逐分倒序。 */
TEST_F(LongVector, vector_shuffle_reverse)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpMemberDecorate %Block 1 Offset 32
                      OpMemberDecorate %Block 2 Offset 36
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
              %uint = OpTypeInt 32 0
             %float = OpTypeFloat 32
                %v8 = OpTypeVector %float 8
             %Block = OpTypeStruct %v8 %float %uint
            %ptr_sb = OpTypePointer StorageBuffer %Block
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8
          %ptr_sb_f = OpTypePointer StorageBuffer %float
          %ptr_sb_u = OpTypePointer StorageBuffer %uint
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
             %int_1 = OpConstant %int 1
             %int_2 = OpConstant %int 2
              %in_0 = OpConstant %float -1.0
              %in_1 = OpConstant %float -0.5
              %in_2 = OpConstant %float 0.0
              %in_3 = OpConstant %float 0.5
              %in_4 = OpConstant %float 1.0
              %in_5 = OpConstant %float 1.5
              %in_6 = OpConstant %float 2.0
              %in_7 = OpConstant %float 2.5
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %s = OpCompositeConstruct %v8 %in_0 %in_1 %in_2 %in_3 %in_4 %in_5 %in_6 %in_7
                 %v = OpVectorShuffle %v8 %s %s 7 6 5 4 3 2 1 0
                %p0 = OpAccessChain %ptr_sb_v8 %buf %int_0
                      OpStore %p0 %v
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x0000001d, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
      0x00060010, 0x00000001, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000003, 0x00000000, 0x00000023, 0x00000000, 0x00050048,
      0x00000003, 0x00000001, 0x00000023, 0x00000020, 0x00050048, 0x00000003,
      0x00000002, 0x00000023, 0x00000024, 0x00030047, 0x00000003, 0x00000002,
      0x00040047, 0x00000002, 0x00000022, 0x00000000, 0x00040047, 0x00000002,
      0x00000021, 0x00000000, 0x00020013, 0x00000004, 0x00030021, 0x00000005,
      0x00000004, 0x00040015, 0x00000006, 0x00000020, 0x00000001, 0x00040015,
      0x00000007, 0x00000020, 0x00000000, 0x00030016, 0x00000008, 0x00000020,
      0x00040017, 0x00000009, 0x00000008, 0x00000008, 0x0005001e, 0x00000003,
      0x00000009, 0x00000008, 0x00000007, 0x00040020, 0x0000000a, 0x0000000c,
      0x00000003, 0x00040020, 0x0000000b, 0x0000000c, 0x00000009, 0x00040020,
      0x0000000c, 0x0000000c, 0x00000008, 0x00040020, 0x0000000d, 0x0000000c,
      0x00000007, 0x0004003b, 0x0000000a, 0x00000002, 0x0000000c, 0x0004002b,
      0x00000006, 0x0000000e, 0x00000000, 0x0004002b, 0x00000006, 0x0000000f,
      0x00000001, 0x0004002b, 0x00000006, 0x00000010, 0x00000002, 0x0004002b,
      0x00000008, 0x00000011, 0xbf800000, 0x0004002b, 0x00000008, 0x00000012,
      0xbf000000, 0x0004002b, 0x00000008, 0x00000013, 0x00000000, 0x0004002b,
      0x00000008, 0x00000014, 0x3f000000, 0x0004002b, 0x00000008, 0x00000015,
      0x3f800000, 0x0004002b, 0x00000008, 0x00000016, 0x3fc00000, 0x0004002b,
      0x00000008, 0x00000017, 0x40000000, 0x0004002b, 0x00000008, 0x00000018,
      0x40200000, 0x00050036, 0x00000004, 0x00000001, 0x00000000, 0x00000005,
      0x000200f8, 0x00000019, 0x000b0050, 0x00000009, 0x0000001a, 0x00000011,
      0x00000012, 0x00000013, 0x00000014, 0x00000015, 0x00000016, 0x00000017,
      0x00000018, 0x000d004f, 0x00000009, 0x0000001b, 0x0000001a, 0x0000001a,
      0x00000007, 0x00000006, 0x00000005, 0x00000004, 0x00000003, 0x00000002,
      0x00000001, 0x00000000, 0x00050041, 0x0000000b, 0x0000001c, 0x00000002,
      0x0000000e, 0x0003003e, 0x0000001c, 0x0000001b, 0x000100fd, 0x00010038,
   };
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   optimize();
   expect_member_stores(0, {
      0x40200000, 0x40000000, 0x3fc00000, 0x3f800000,
      0x3f000000, 0x00000000, 0xbf000000, 0xbf800000,
   });
}

/* 一分量向量的 OpCompositeConstruct 只有一个成分：SPV_EXT_long_vector
 * 去掉了"至少两个成分"的限制，前端不失败。再取出分量 0：in[3] = 0.5。
 */
TEST_F(LongVector, composite_construct_vec1)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpMemberDecorate %Block 1 Offset 32
                      OpMemberDecorate %Block 2 Offset 36
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
              %uint = OpTypeInt 32 0
             %float = OpTypeFloat 32
                %v8 = OpTypeVector %float 8
                %v1 = OpTypeVector %float 1
             %Block = OpTypeStruct %v8 %float %uint
            %ptr_sb = OpTypePointer StorageBuffer %Block
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8
          %ptr_sb_f = OpTypePointer StorageBuffer %float
          %ptr_sb_u = OpTypePointer StorageBuffer %uint
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
             %int_1 = OpConstant %int 1
             %int_2 = OpConstant %int 2
              %in_0 = OpConstant %float -1.0
              %in_1 = OpConstant %float -0.5
              %in_2 = OpConstant %float 0.0
              %in_3 = OpConstant %float 0.5
              %in_4 = OpConstant %float 1.0
              %in_5 = OpConstant %float 1.5
              %in_6 = OpConstant %float 2.0
              %in_7 = OpConstant %float 2.5
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %w = OpCompositeConstruct %v1 %in_3
                 %x = OpCompositeExtract %float %w 0
                %p1 = OpAccessChain %ptr_sb_f %buf %int_1
                      OpStore %p1 %x
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x0000001e, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
      0x00060010, 0x00000001, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000003, 0x00000000, 0x00000023, 0x00000000, 0x00050048,
      0x00000003, 0x00000001, 0x00000023, 0x00000020, 0x00050048, 0x00000003,
      0x00000002, 0x00000023, 0x00000024, 0x00030047, 0x00000003, 0x00000002,
      0x00040047, 0x00000002, 0x00000022, 0x00000000, 0x00040047, 0x00000002,
      0x00000021, 0x00000000, 0x00020013, 0x00000004, 0x00030021, 0x00000005,
      0x00000004, 0x00040015, 0x00000006, 0x00000020, 0x00000001, 0x00040015,
      0x00000007, 0x00000020, 0x00000000, 0x00030016, 0x00000008, 0x00000020,
      0x00040017, 0x00000009, 0x00000008, 0x00000008, 0x00040017, 0x0000000a,
      0x00000008, 0x00000001, 0x0005001e, 0x00000003, 0x00000009, 0x00000008,
      0x00000007, 0x00040020, 0x0000000b, 0x0000000c, 0x00000003, 0x00040020,
      0x0000000c, 0x0000000c, 0x00000009, 0x00040020, 0x0000000d, 0x0000000c,
      0x00000008, 0x00040020, 0x0000000e, 0x0000000c, 0x00000007, 0x0004003b,
      0x0000000b, 0x00000002, 0x0000000c, 0x0004002b, 0x00000006, 0x0000000f,
      0x00000000, 0x0004002b, 0x00000006, 0x00000010, 0x00000001, 0x0004002b,
      0x00000006, 0x00000011, 0x00000002, 0x0004002b, 0x00000008, 0x00000012,
      0xbf800000, 0x0004002b, 0x00000008, 0x00000013, 0xbf000000, 0x0004002b,
      0x00000008, 0x00000014, 0x00000000, 0x0004002b, 0x00000008, 0x00000015,
      0x3f000000, 0x0004002b, 0x00000008, 0x00000016, 0x3f800000, 0x0004002b,
      0x00000008, 0x00000017, 0x3fc00000, 0x0004002b, 0x00000008, 0x00000018,
      0x40000000, 0x0004002b, 0x00000008, 0x00000019, 0x40200000, 0x00050036,
      0x00000004, 0x00000001, 0x00000000, 0x00000005, 0x000200f8, 0x0000001a,
      0x00040050, 0x0000000a, 0x0000001b, 0x00000015, 0x00050051, 0x00000008,
      0x0000001c, 0x0000001b, 0x00000000, 0x00050041, 0x0000000d, 0x0000001d,
      0x00000002, 0x00000010, 0x0003003e, 0x0000001d, 0x0000001c, 0x000100fd,
      0x00010038,
   };
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   optimize();
   EXPECT_EQ(ssbo_scalar_member_store(1), 0x3f000000u);
}

/* GLSL.std.450 用例的输入是标量常量，先由 OpCompositeConstruct 拼成长向量，
 * 再交给扩展指令；期望值由生成码流的脚本算出。
 *
 * FMix(a, b, t)：a[k] = k，b[k] = 16 - k，t 的八个分量都是 0.25，
 * 结果 a * 0.75 + b * 0.25 = 4 + 0.5k（k = 0..7，结果 4.0～7.5，逐分写回）。
 */
TEST_F(LongVector, glsl450_fmix)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
              %glsl = OpExtInstImport "GLSL.std.450"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
             %float = OpTypeFloat 32
                %v8 = OpTypeVector %float 8
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8
             %Block = OpTypeStruct %v8
            %ptr_sb = OpTypePointer StorageBuffer %Block
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
               %a_0 = OpConstant %float 0.0
               %a_1 = OpConstant %float 1.0
               %a_2 = OpConstant %float 2.0
               %a_3 = OpConstant %float 3.0
               %a_4 = OpConstant %float 4.0
               %a_5 = OpConstant %float 5.0
               %a_6 = OpConstant %float 6.0
               %a_7 = OpConstant %float 7.0
               %b_0 = OpConstant %float 16.0
               %b_1 = OpConstant %float 15.0
               %b_2 = OpConstant %float 14.0
               %b_3 = OpConstant %float 13.0
               %b_4 = OpConstant %float 12.0
               %b_5 = OpConstant %float 11.0
               %b_6 = OpConstant %float 10.0
               %b_7 = OpConstant %float 9.0
                 %t = OpConstant %float 0.25
              %main = OpFunction %void None %fn
             %entry = OpLabel
                %va = OpCompositeConstruct %v8 %a_0 %a_1 %a_2 %a_3 %a_4 %a_5 %a_6 %a_7
                %vb = OpCompositeConstruct %v8 %b_0 %b_1 %b_2 %b_3 %b_4 %b_5 %b_6 %b_7
                %vt = OpCompositeConstruct %v8 %t %t %t %t %t %t %t %t
                 %r = OpExtInst %v8 %glsl FMix %va %vb %vt
                %p0 = OpAccessChain %ptr_sb_v8 %buf %int_0
                      OpStore %p0 %r
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000024, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0006000b, 0x00000001, 0x4c534c47,
      0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000002, 0x6e69616d, 0x00000000, 0x00000003,
      0x00060010, 0x00000002, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000004, 0x00000000, 0x00000023, 0x00000000, 0x00030047,
      0x00000004, 0x00000002, 0x00040047, 0x00000003, 0x00000022, 0x00000000,
      0x00040047, 0x00000003, 0x00000021, 0x00000000, 0x00020013, 0x00000005,
      0x00030021, 0x00000006, 0x00000005, 0x00040015, 0x00000007, 0x00000020,
      0x00000001, 0x00030016, 0x00000008, 0x00000020, 0x00040017, 0x00000009,
      0x00000008, 0x00000008, 0x00040020, 0x0000000a, 0x0000000c, 0x00000009,
      0x0003001e, 0x00000004, 0x00000009, 0x00040020, 0x0000000b, 0x0000000c,
      0x00000004, 0x0004003b, 0x0000000b, 0x00000003, 0x0000000c, 0x0004002b,
      0x00000007, 0x0000000c, 0x00000000, 0x0004002b, 0x00000008, 0x0000000d,
      0x00000000, 0x0004002b, 0x00000008, 0x0000000e, 0x3f800000, 0x0004002b,
      0x00000008, 0x0000000f, 0x40000000, 0x0004002b, 0x00000008, 0x00000010,
      0x40400000, 0x0004002b, 0x00000008, 0x00000011, 0x40800000, 0x0004002b,
      0x00000008, 0x00000012, 0x40a00000, 0x0004002b, 0x00000008, 0x00000013,
      0x40c00000, 0x0004002b, 0x00000008, 0x00000014, 0x40e00000, 0x0004002b,
      0x00000008, 0x00000015, 0x41800000, 0x0004002b, 0x00000008, 0x00000016,
      0x41700000, 0x0004002b, 0x00000008, 0x00000017, 0x41600000, 0x0004002b,
      0x00000008, 0x00000018, 0x41500000, 0x0004002b, 0x00000008, 0x00000019,
      0x41400000, 0x0004002b, 0x00000008, 0x0000001a, 0x41300000, 0x0004002b,
      0x00000008, 0x0000001b, 0x41200000, 0x0004002b, 0x00000008, 0x0000001c,
      0x41100000, 0x0004002b, 0x00000008, 0x0000001d, 0x3e800000, 0x00050036,
      0x00000005, 0x00000002, 0x00000000, 0x00000006, 0x000200f8, 0x0000001e,
      0x000b0050, 0x00000009, 0x0000001f, 0x0000000d, 0x0000000e, 0x0000000f,
      0x00000010, 0x00000011, 0x00000012, 0x00000013, 0x00000014, 0x000b0050,
      0x00000009, 0x00000020, 0x00000015, 0x00000016, 0x00000017, 0x00000018,
      0x00000019, 0x0000001a, 0x0000001b, 0x0000001c, 0x000b0050, 0x00000009,
      0x00000021, 0x0000001d, 0x0000001d, 0x0000001d, 0x0000001d, 0x0000001d,
      0x0000001d, 0x0000001d, 0x0000001d, 0x0008000c, 0x00000009, 0x00000022,
      0x00000001, 0x0000002e, 0x0000001f, 0x00000020, 0x00000021, 0x00050041,
      0x0000000a, 0x00000023, 0x00000003, 0x0000000c, 0x0003003e, 0x00000023,
      0x00000022, 0x000100fd, 0x00010038,
   };
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   optimize();
   expect_member_stores(0, {
      0x40800000, 0x40900000, 0x40a00000, 0x40b00000,
      0x40c00000, 0x40d00000, 0x40e00000, 0x40f00000,
   });
}

/* FAbs：输入是 in[k] = k * 0.5 - 1（k = 0..7），写回各分量的绝对值。 */
TEST_F(LongVector, glsl450_fabs)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
              %glsl = OpExtInstImport "GLSL.std.450"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
             %float = OpTypeFloat 32
                %v8 = OpTypeVector %float 8
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8
             %Block = OpTypeStruct %v8
            %ptr_sb = OpTypePointer StorageBuffer %Block
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
              %in_0 = OpConstant %float -1.0
              %in_1 = OpConstant %float -0.5
              %in_2 = OpConstant %float 0.0
              %in_3 = OpConstant %float 0.5
              %in_4 = OpConstant %float 1.0
              %in_5 = OpConstant %float 1.5
              %in_6 = OpConstant %float 2.0
              %in_7 = OpConstant %float 2.5
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %v = OpCompositeConstruct %v8 %in_0 %in_1 %in_2 %in_3 %in_4 %in_5 %in_6 %in_7
                 %r = OpExtInst %v8 %glsl FAbs %v
                %p0 = OpAccessChain %ptr_sb_v8 %buf %int_0
                      OpStore %p0 %r
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000019, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0006000b, 0x00000001, 0x4c534c47,
      0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000002, 0x6e69616d, 0x00000000, 0x00000003,
      0x00060010, 0x00000002, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000004, 0x00000000, 0x00000023, 0x00000000, 0x00030047,
      0x00000004, 0x00000002, 0x00040047, 0x00000003, 0x00000022, 0x00000000,
      0x00040047, 0x00000003, 0x00000021, 0x00000000, 0x00020013, 0x00000005,
      0x00030021, 0x00000006, 0x00000005, 0x00040015, 0x00000007, 0x00000020,
      0x00000001, 0x00030016, 0x00000008, 0x00000020, 0x00040017, 0x00000009,
      0x00000008, 0x00000008, 0x00040020, 0x0000000a, 0x0000000c, 0x00000009,
      0x0003001e, 0x00000004, 0x00000009, 0x00040020, 0x0000000b, 0x0000000c,
      0x00000004, 0x0004003b, 0x0000000b, 0x00000003, 0x0000000c, 0x0004002b,
      0x00000007, 0x0000000c, 0x00000000, 0x0004002b, 0x00000008, 0x0000000d,
      0xbf800000, 0x0004002b, 0x00000008, 0x0000000e, 0xbf000000, 0x0004002b,
      0x00000008, 0x0000000f, 0x00000000, 0x0004002b, 0x00000008, 0x00000010,
      0x3f000000, 0x0004002b, 0x00000008, 0x00000011, 0x3f800000, 0x0004002b,
      0x00000008, 0x00000012, 0x3fc00000, 0x0004002b, 0x00000008, 0x00000013,
      0x40000000, 0x0004002b, 0x00000008, 0x00000014, 0x40200000, 0x00050036,
      0x00000005, 0x00000002, 0x00000000, 0x00000006, 0x000200f8, 0x00000015,
      0x000b0050, 0x00000009, 0x00000016, 0x0000000d, 0x0000000e, 0x0000000f,
      0x00000010, 0x00000011, 0x00000012, 0x00000013, 0x00000014, 0x0006000c,
      0x00000009, 0x00000017, 0x00000001, 0x00000004, 0x00000016, 0x00050041,
      0x0000000a, 0x00000018, 0x00000003, 0x0000000c, 0x0003003e, 0x00000018,
      0x00000017, 0x000100fd, 0x00010038,
   };
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   optimize();
   expect_member_stores(0, {
      0x3f800000, 0x3f000000, 0x00000000, 0x3f000000,
      0x3f800000, 0x3fc00000, 0x40000000, 0x40200000,
   });
}

/* ModfStruct：结果结构的两个成员都是长向量。输入 k + 0.25，成员 0 写回
 * 小数部分（全为 0.25），成员 1 写回整数部分 k。
 */
TEST_F(LongVector, glsl450_modf_struct)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
              %glsl = OpExtInstImport "GLSL.std.450"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpMemberDecorate %Block 1 Offset 32
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
             %float = OpTypeFloat 32
                %v8 = OpTypeVector %float 8
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8
               %Res = OpTypeStruct %v8 %v8
             %Block = OpTypeStruct %v8 %v8
            %ptr_sb = OpTypePointer StorageBuffer %Block
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
             %int_1 = OpConstant %int 1
              %in_0 = OpConstant %float 0.25
              %in_1 = OpConstant %float 1.25
              %in_2 = OpConstant %float 2.25
              %in_3 = OpConstant %float 3.25
              %in_4 = OpConstant %float 4.25
              %in_5 = OpConstant %float 5.25
              %in_6 = OpConstant %float 6.25
              %in_7 = OpConstant %float 7.25
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %v = OpCompositeConstruct %v8 %in_0 %in_1 %in_2 %in_3 %in_4 %in_5 %in_6 %in_7
                 %r = OpExtInst %Res %glsl ModfStruct %v
              %frac = OpCompositeExtract %v8 %r 0
             %whole = OpCompositeExtract %v8 %r 1
                %p0 = OpAccessChain %ptr_sb_v8 %buf %int_0
                      OpStore %p0 %frac
                %p1 = OpAccessChain %ptr_sb_v8 %buf %int_1
                      OpStore %p1 %whole
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x0000001e, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0006000b, 0x00000001, 0x4c534c47,
      0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000002, 0x6e69616d, 0x00000000, 0x00000003,
      0x00060010, 0x00000002, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000004, 0x00000000, 0x00000023, 0x00000000, 0x00050048,
      0x00000004, 0x00000001, 0x00000023, 0x00000020, 0x00030047, 0x00000004,
      0x00000002, 0x00040047, 0x00000003, 0x00000022, 0x00000000, 0x00040047,
      0x00000003, 0x00000021, 0x00000000, 0x00020013, 0x00000005, 0x00030021,
      0x00000006, 0x00000005, 0x00040015, 0x00000007, 0x00000020, 0x00000001,
      0x00030016, 0x00000008, 0x00000020, 0x00040017, 0x00000009, 0x00000008,
      0x00000008, 0x00040020, 0x0000000a, 0x0000000c, 0x00000009, 0x0004001e,
      0x0000000b, 0x00000009, 0x00000009, 0x0004001e, 0x00000004, 0x00000009,
      0x00000009, 0x00040020, 0x0000000c, 0x0000000c, 0x00000004, 0x0004003b,
      0x0000000c, 0x00000003, 0x0000000c, 0x0004002b, 0x00000007, 0x0000000d,
      0x00000000, 0x0004002b, 0x00000007, 0x0000000e, 0x00000001, 0x0004002b,
      0x00000008, 0x0000000f, 0x3e800000, 0x0004002b, 0x00000008, 0x00000010,
      0x3fa00000, 0x0004002b, 0x00000008, 0x00000011, 0x40100000, 0x0004002b,
      0x00000008, 0x00000012, 0x40500000, 0x0004002b, 0x00000008, 0x00000013,
      0x40880000, 0x0004002b, 0x00000008, 0x00000014, 0x40a80000, 0x0004002b,
      0x00000008, 0x00000015, 0x40c80000, 0x0004002b, 0x00000008, 0x00000016,
      0x40e80000, 0x00050036, 0x00000005, 0x00000002, 0x00000000, 0x00000006,
      0x000200f8, 0x00000017, 0x000b0050, 0x00000009, 0x00000018, 0x0000000f,
      0x00000010, 0x00000011, 0x00000012, 0x00000013, 0x00000014, 0x00000015,
      0x00000016, 0x0006000c, 0x0000000b, 0x00000019, 0x00000001, 0x00000024,
      0x00000018, 0x00050051, 0x00000009, 0x0000001a, 0x00000019, 0x00000000,
      0x00050051, 0x00000009, 0x0000001b, 0x00000019, 0x00000001, 0x00050041,
      0x0000000a, 0x0000001c, 0x00000003, 0x0000000d, 0x0003003e, 0x0000001c,
      0x0000001a, 0x00050041, 0x0000000a, 0x0000001d, 0x00000003, 0x0000000e,
      0x0003003e, 0x0000001d, 0x0000001b, 0x000100fd, 0x00010038,
   };
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   optimize();
   expect_member_stores(0, std::vector<uint32_t>(8, 0x3e800000));
   expect_member_stores(1, {
      0x00000000, 0x3f800000, 0x40000000, 0x40400000,
      0x40800000, 0x40a00000, 0x40c00000, 0x40e00000,
   });
}

/* Frexp 带指针的写法，五分量：指数逐分量写进指针指向的长向量变量。
 * 输入都是 8.0 = 0.5 * 2^4，尾数全为 0.5，指数全为 4。
 */
TEST_F(LongVector, glsl450_frexp)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
              %glsl = OpExtInstImport "GLSL.std.450"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpMemberDecorate %Block 1 Offset 32
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
             %float = OpTypeFloat 32
                %v5 = OpTypeVector %float 5
               %v5i = OpTypeVector %int 5
         %ptr_sb_v5 = OpTypePointer StorageBuffer %v5
        %ptr_sb_v5i = OpTypePointer StorageBuffer %v5i
        %ptr_fn_v5i = OpTypePointer Function %v5i
             %Block = OpTypeStruct %v5 %v5i
            %ptr_sb = OpTypePointer StorageBuffer %Block
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
             %int_1 = OpConstant %int 1
             %eight = OpConstant %float 8.0
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %e = OpVariable %ptr_fn_v5i Function
                 %v = OpCompositeConstruct %v5 %eight %eight %eight %eight %eight
               %sig = OpExtInst %v5 %glsl Frexp %v %e
               %exp = OpLoad %v5i %e
                %p0 = OpAccessChain %ptr_sb_v5 %buf %int_0
                      OpStore %p0 %sig
                %p1 = OpAccessChain %ptr_sb_v5i %buf %int_1
                      OpStore %p1 %exp
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000019, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0006000b, 0x00000001, 0x4c534c47,
      0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000002, 0x6e69616d, 0x00000000, 0x00000003,
      0x00060010, 0x00000002, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000004, 0x00000000, 0x00000023, 0x00000000, 0x00050048,
      0x00000004, 0x00000001, 0x00000023, 0x00000020, 0x00030047, 0x00000004,
      0x00000002, 0x00040047, 0x00000003, 0x00000022, 0x00000000, 0x00040047,
      0x00000003, 0x00000021, 0x00000000, 0x00020013, 0x00000005, 0x00030021,
      0x00000006, 0x00000005, 0x00040015, 0x00000007, 0x00000020, 0x00000001,
      0x00030016, 0x00000008, 0x00000020, 0x00040017, 0x00000009, 0x00000008,
      0x00000005, 0x00040017, 0x0000000a, 0x00000007, 0x00000005, 0x00040020,
      0x0000000b, 0x0000000c, 0x00000009, 0x00040020, 0x0000000c, 0x0000000c,
      0x0000000a, 0x00040020, 0x0000000d, 0x00000007, 0x0000000a, 0x0004001e,
      0x00000004, 0x00000009, 0x0000000a, 0x00040020, 0x0000000e, 0x0000000c,
      0x00000004, 0x0004003b, 0x0000000e, 0x00000003, 0x0000000c, 0x0004002b,
      0x00000007, 0x0000000f, 0x00000000, 0x0004002b, 0x00000007, 0x00000010,
      0x00000001, 0x0004002b, 0x00000008, 0x00000011, 0x41000000, 0x00050036,
      0x00000005, 0x00000002, 0x00000000, 0x00000006, 0x000200f8, 0x00000012,
      0x0004003b, 0x0000000d, 0x00000013, 0x00000007, 0x00080050, 0x00000009,
      0x00000014, 0x00000011, 0x00000011, 0x00000011, 0x00000011, 0x00000011,
      0x0007000c, 0x00000009, 0x00000015, 0x00000001, 0x00000033, 0x00000014,
      0x00000013, 0x0004003d, 0x0000000a, 0x00000016, 0x00000013, 0x00050041,
      0x0000000b, 0x00000017, 0x00000003, 0x0000000f, 0x0003003e, 0x00000017,
      0x00000015, 0x00050041, 0x0000000c, 0x00000018, 0x00000003, 0x00000010,
      0x0003003e, 0x00000018, 0x00000016, 0x000100fd, 0x00010038,
   };
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   optimize();
   expect_member_stores(0, std::vector<uint32_t>(5, 0x3f000000));
   expect_member_stores(1, std::vector<uint32_t>(5, 4));
}

/* 跨分量的运算（点积、OpAll、OpAny、Length）由归约循环逐分量累加，不套
 * 逐分量的循环。输入同样是标量常量拼成的长向量，期望值由生成码流的脚本
 * 算出。
 *
 * OpDot：a[k] = k + 1，b[k] = 8 - k（k = 0..7），点积 1×8 + 2×7 + … + 8×1 =
 * 120.0。
 */
TEST_F(LongVector, dot_values)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
              %uint = OpTypeInt 32 0
             %float = OpTypeFloat 32
              %bool = OpTypeBool
                %v8 = OpTypeVector %float 8
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8
          %ptr_sb_f = OpTypePointer StorageBuffer %float
             %Block = OpTypeStruct %float
            %ptr_sb = OpTypePointer StorageBuffer %Block
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
               %a_0 = OpConstant %float 1.0
               %a_1 = OpConstant %float 2.0
               %a_2 = OpConstant %float 3.0
               %a_3 = OpConstant %float 4.0
               %a_4 = OpConstant %float 5.0
               %a_5 = OpConstant %float 6.0
               %a_6 = OpConstant %float 7.0
               %a_7 = OpConstant %float 8.0
               %b_0 = OpConstant %float 8.0
               %b_1 = OpConstant %float 7.0
               %b_2 = OpConstant %float 6.0
               %b_3 = OpConstant %float 5.0
               %b_4 = OpConstant %float 4.0
               %b_5 = OpConstant %float 3.0
               %b_6 = OpConstant %float 2.0
               %b_7 = OpConstant %float 1.0
              %main = OpFunction %void None %fn
             %entry = OpLabel
                %va = OpCompositeConstruct %v8 %a_0 %a_1 %a_2 %a_3 %a_4 %a_5 %a_6 %a_7
                %vb = OpCompositeConstruct %v8 %b_0 %b_1 %b_2 %b_3 %b_4 %b_5 %b_6 %b_7
                 %r = OpDot %float %va %vb
                %p0 = OpAccessChain %ptr_sb_f %buf %int_0
                      OpStore %p0 %r
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000024, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
      0x00060010, 0x00000001, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000003, 0x00000000, 0x00000023, 0x00000000, 0x00030047,
      0x00000003, 0x00000002, 0x00040047, 0x00000002, 0x00000022, 0x00000000,
      0x00040047, 0x00000002, 0x00000021, 0x00000000, 0x00020013, 0x00000004,
      0x00030021, 0x00000005, 0x00000004, 0x00040015, 0x00000006, 0x00000020,
      0x00000001, 0x00040015, 0x00000007, 0x00000020, 0x00000000, 0x00030016,
      0x00000008, 0x00000020, 0x00020014, 0x00000009, 0x00040017, 0x0000000a,
      0x00000008, 0x00000008, 0x00040020, 0x0000000b, 0x0000000c, 0x0000000a,
      0x00040020, 0x0000000c, 0x0000000c, 0x00000008, 0x0003001e, 0x00000003,
      0x00000008, 0x00040020, 0x0000000d, 0x0000000c, 0x00000003, 0x0004003b,
      0x0000000d, 0x00000002, 0x0000000c, 0x0004002b, 0x00000006, 0x0000000e,
      0x00000000, 0x0004002b, 0x00000008, 0x0000000f, 0x3f800000, 0x0004002b,
      0x00000008, 0x00000010, 0x40000000, 0x0004002b, 0x00000008, 0x00000011,
      0x40400000, 0x0004002b, 0x00000008, 0x00000012, 0x40800000, 0x0004002b,
      0x00000008, 0x00000013, 0x40a00000, 0x0004002b, 0x00000008, 0x00000014,
      0x40c00000, 0x0004002b, 0x00000008, 0x00000015, 0x40e00000, 0x0004002b,
      0x00000008, 0x00000016, 0x41000000, 0x0004002b, 0x00000008, 0x00000017,
      0x41000000, 0x0004002b, 0x00000008, 0x00000018, 0x40e00000, 0x0004002b,
      0x00000008, 0x00000019, 0x40c00000, 0x0004002b, 0x00000008, 0x0000001a,
      0x40a00000, 0x0004002b, 0x00000008, 0x0000001b, 0x40800000, 0x0004002b,
      0x00000008, 0x0000001c, 0x40400000, 0x0004002b, 0x00000008, 0x0000001d,
      0x40000000, 0x0004002b, 0x00000008, 0x0000001e, 0x3f800000, 0x00050036,
      0x00000004, 0x00000001, 0x00000000, 0x00000005, 0x000200f8, 0x0000001f,
      0x000b0050, 0x0000000a, 0x00000020, 0x0000000f, 0x00000010, 0x00000011,
      0x00000012, 0x00000013, 0x00000014, 0x00000015, 0x00000016, 0x000b0050,
      0x0000000a, 0x00000021, 0x00000017, 0x00000018, 0x00000019, 0x0000001a,
      0x0000001b, 0x0000001c, 0x0000001d, 0x0000001e, 0x00050094, 0x00000008,
      0x00000022, 0x00000020, 0x00000021, 0x00050041, 0x0000000c, 0x00000023,
      0x00000002, 0x0000000e, 0x0003003e, 0x00000023, 0x00000022, 0x000100fd,
      0x00010038,
   };
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   optimize();
   EXPECT_EQ(ssbo_scalar_member_store(0), 0x42f00000u);
}

/* GLSL.std.450 Length：八个分量都是 1.0，结果是 √8 舍入到单精度。 */
TEST_F(LongVector, glsl450_length)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
              %glsl = OpExtInstImport "GLSL.std.450"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
             %float = OpTypeFloat 32
                %v8 = OpTypeVector %float 8
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8
          %ptr_sb_f = OpTypePointer StorageBuffer %float
             %Block = OpTypeStruct %float
            %ptr_sb = OpTypePointer StorageBuffer %Block
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
               %one = OpConstant %float 1.0
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %v = OpCompositeConstruct %v8 %one %one %one %one %one %one %one %one
                 %r = OpExtInst %float %glsl Length %v
                %p0 = OpAccessChain %ptr_sb_f %buf %int_0
                      OpStore %p0 %r
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000013, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0006000b, 0x00000001, 0x4c534c47,
      0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000002, 0x6e69616d, 0x00000000, 0x00000003,
      0x00060010, 0x00000002, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000004, 0x00000000, 0x00000023, 0x00000000, 0x00030047,
      0x00000004, 0x00000002, 0x00040047, 0x00000003, 0x00000022, 0x00000000,
      0x00040047, 0x00000003, 0x00000021, 0x00000000, 0x00020013, 0x00000005,
      0x00030021, 0x00000006, 0x00000005, 0x00040015, 0x00000007, 0x00000020,
      0x00000001, 0x00030016, 0x00000008, 0x00000020, 0x00040017, 0x00000009,
      0x00000008, 0x00000008, 0x00040020, 0x0000000a, 0x0000000c, 0x00000009,
      0x00040020, 0x0000000b, 0x0000000c, 0x00000008, 0x0003001e, 0x00000004,
      0x00000008, 0x00040020, 0x0000000c, 0x0000000c, 0x00000004, 0x0004003b,
      0x0000000c, 0x00000003, 0x0000000c, 0x0004002b, 0x00000007, 0x0000000d,
      0x00000000, 0x0004002b, 0x00000008, 0x0000000e, 0x3f800000, 0x00050036,
      0x00000005, 0x00000002, 0x00000000, 0x00000006, 0x000200f8, 0x0000000f,
      0x000b0050, 0x00000009, 0x00000010, 0x0000000e, 0x0000000e, 0x0000000e,
      0x0000000e, 0x0000000e, 0x0000000e, 0x0000000e, 0x0000000e, 0x0006000c,
      0x00000008, 0x00000011, 0x00000001, 0x00000042, 0x00000010, 0x00050041,
      0x0000000b, 0x00000012, 0x00000003, 0x0000000d, 0x0003003e, 0x00000012,
      0x00000011, 0x000100fd, 0x00010038,
   };
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   optimize();
   EXPECT_EQ(ssbo_scalar_member_store(0), 0x403504f3u);
}

/* OpBitcast 八分量 float 到 uint：两边位宽相同，逐分量复制位模式，
 * 写回成员 0，位模式与 expect_a_in 逐分相同。
 */
TEST_F(LongVector, bitcast_values)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
              %uint = OpTypeInt 32 0
             %float = OpTypeFloat 32
              %bool = OpTypeBool
                %v8 = OpTypeVector %float 8
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8
               %v8u = OpTypeVector %uint 8
        %ptr_sb_v8u = OpTypePointer StorageBuffer %v8u
             %Block = OpTypeStruct %v8u
            %ptr_sb = OpTypePointer StorageBuffer %Block
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
              %in_0 = OpConstant %float -1.0
              %in_1 = OpConstant %float -0.5
              %in_2 = OpConstant %float 0.0
              %in_3 = OpConstant %float 0.5
              %in_4 = OpConstant %float 1.0
              %in_5 = OpConstant %float 1.5
              %in_6 = OpConstant %float 2.0
              %in_7 = OpConstant %float 2.5
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %v = OpCompositeConstruct %v8 %in_0 %in_1 %in_2 %in_3 %in_4 %in_5 %in_6 %in_7
                 %r = OpBitcast %v8u %v
                %p0 = OpAccessChain %ptr_sb_v8u %buf %int_0
                      OpStore %p0 %r
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x0000001c, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
      0x00060010, 0x00000001, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000003, 0x00000000, 0x00000023, 0x00000000, 0x00030047,
      0x00000003, 0x00000002, 0x00040047, 0x00000002, 0x00000022, 0x00000000,
      0x00040047, 0x00000002, 0x00000021, 0x00000000, 0x00020013, 0x00000004,
      0x00030021, 0x00000005, 0x00000004, 0x00040015, 0x00000006, 0x00000020,
      0x00000001, 0x00040015, 0x00000007, 0x00000020, 0x00000000, 0x00030016,
      0x00000008, 0x00000020, 0x00020014, 0x00000009, 0x00040017, 0x0000000a,
      0x00000008, 0x00000008, 0x00040020, 0x0000000b, 0x0000000c, 0x0000000a,
      0x00040017, 0x0000000c, 0x00000007, 0x00000008, 0x00040020, 0x0000000d,
      0x0000000c, 0x0000000c, 0x0003001e, 0x00000003, 0x0000000c, 0x00040020,
      0x0000000e, 0x0000000c, 0x00000003, 0x0004003b, 0x0000000e, 0x00000002,
      0x0000000c, 0x0004002b, 0x00000006, 0x0000000f, 0x00000000, 0x0004002b,
      0x00000008, 0x00000010, 0xbf800000, 0x0004002b, 0x00000008, 0x00000011,
      0xbf000000, 0x0004002b, 0x00000008, 0x00000012, 0x00000000, 0x0004002b,
      0x00000008, 0x00000013, 0x3f000000, 0x0004002b, 0x00000008, 0x00000014,
      0x3f800000, 0x0004002b, 0x00000008, 0x00000015, 0x3fc00000, 0x0004002b,
      0x00000008, 0x00000016, 0x40000000, 0x0004002b, 0x00000008, 0x00000017,
      0x40200000, 0x00050036, 0x00000004, 0x00000001, 0x00000000, 0x00000005,
      0x000200f8, 0x00000018, 0x000b0050, 0x0000000a, 0x00000019, 0x00000010,
      0x00000011, 0x00000012, 0x00000013, 0x00000014, 0x00000015, 0x00000016,
      0x00000017, 0x0004007c, 0x0000000c, 0x0000001a, 0x00000019, 0x00050041,
      0x0000000d, 0x0000001b, 0x00000002, 0x0000000f, 0x0003003e, 0x0000001b,
      0x0000001a, 0x000100fd, 0x00010038,
   };
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   optimize();
   expect_member_stores(0, expect_a_in);
}

/* 六分量 bool，v[k] = (k != 3)：OpAll 为假、OpAny 为真（k = 0..5）。
 * 两个结果各经标量 OpSelect 变成 uint 1 或 0 写回。
 */
TEST_F(LongVector, all_any_values)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpMemberDecorate %Block 1 Offset 4
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
              %uint = OpTypeInt 32 0
             %float = OpTypeFloat 32
              %bool = OpTypeBool
               %v6b = OpTypeVector %bool 6
          %ptr_sb_u = OpTypePointer StorageBuffer %uint
             %Block = OpTypeStruct %uint %uint
            %ptr_sb = OpTypePointer StorageBuffer %Block
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
             %int_1 = OpConstant %int 1
              %true = OpConstantTrue %bool
             %false = OpConstantFalse %bool
                %u0 = OpConstant %uint 0
                %u1 = OpConstant %uint 1
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %v = OpCompositeConstruct %v6b %true %true %true %false %true %true
               %all = OpAll %bool %v
               %any = OpAny %bool %v
             %all_u = OpSelect %uint %all %u1 %u0
             %any_u = OpSelect %uint %any %u1 %u0
                %p0 = OpAccessChain %ptr_sb_u %buf %int_0
                      OpStore %p0 %all_u
                %p1 = OpAccessChain %ptr_sb_u %buf %int_1
                      OpStore %p1 %any_u
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x0000001b, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
      0x00060010, 0x00000001, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000003, 0x00000000, 0x00000023, 0x00000000, 0x00050048,
      0x00000003, 0x00000001, 0x00000023, 0x00000004, 0x00030047, 0x00000003,
      0x00000002, 0x00040047, 0x00000002, 0x00000022, 0x00000000, 0x00040047,
      0x00000002, 0x00000021, 0x00000000, 0x00020013, 0x00000004, 0x00030021,
      0x00000005, 0x00000004, 0x00040015, 0x00000006, 0x00000020, 0x00000001,
      0x00040015, 0x00000007, 0x00000020, 0x00000000, 0x00030016, 0x00000008,
      0x00000020, 0x00020014, 0x00000009, 0x00040017, 0x0000000a, 0x00000009,
      0x00000006, 0x00040020, 0x0000000b, 0x0000000c, 0x00000007, 0x0004001e,
      0x00000003, 0x00000007, 0x00000007, 0x00040020, 0x0000000c, 0x0000000c,
      0x00000003, 0x0004003b, 0x0000000c, 0x00000002, 0x0000000c, 0x0004002b,
      0x00000006, 0x0000000d, 0x00000000, 0x0004002b, 0x00000006, 0x0000000e,
      0x00000001, 0x00030029, 0x00000009, 0x0000000f, 0x0003002a, 0x00000009,
      0x00000010, 0x0004002b, 0x00000007, 0x00000011, 0x00000000, 0x0004002b,
      0x00000007, 0x00000012, 0x00000001, 0x00050036, 0x00000004, 0x00000001,
      0x00000000, 0x00000005, 0x000200f8, 0x00000013, 0x00090050, 0x0000000a,
      0x00000014, 0x0000000f, 0x0000000f, 0x0000000f, 0x00000010, 0x0000000f,
      0x0000000f, 0x0004009b, 0x00000009, 0x00000015, 0x00000014, 0x0004009a,
      0x00000009, 0x00000016, 0x00000014, 0x000600a9, 0x00000007, 0x00000017,
      0x00000015, 0x00000012, 0x00000011, 0x000600a9, 0x00000007, 0x00000018,
      0x00000016, 0x00000012, 0x00000011, 0x00050041, 0x0000000b, 0x00000019,
      0x00000002, 0x0000000d, 0x0003003e, 0x00000019, 0x00000017, 0x00050041,
      0x0000000b, 0x0000001a, 0x00000002, 0x0000000e, 0x0003003e, 0x0000001a,
      0x00000018, 0x000100fd, 0x00010038,
   };
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   optimize();
   EXPECT_EQ(ssbo_scalar_member_store(0), 0u);
   EXPECT_EQ(ssbo_scalar_member_store(1), 1u);
}

/* OpSelect 八分量：条件 c[k] = (k != 3) 是长向量，真取 1.0，假取 0.0，
 * 第 3 个分量为 0.0，其余为 1.0。
 */
TEST_F(LongVector, select_values)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
              %uint = OpTypeInt 32 0
             %float = OpTypeFloat 32
              %bool = OpTypeBool
                %v8 = OpTypeVector %float 8
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8
               %v8b = OpTypeVector %bool 8
             %Block = OpTypeStruct %v8
            %ptr_sb = OpTypePointer StorageBuffer %Block
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
              %true = OpConstantTrue %bool
             %false = OpConstantFalse %bool
               %one = OpConstant %float 1.0
              %zero = OpConstant %float 0.0
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %c = OpCompositeConstruct %v8b %true %true %true %false %true %true %true %true
                 %t = OpCompositeConstruct %v8 %one %one %one %one %one %one %one %one
                 %f = OpCompositeConstruct %v8 %zero %zero %zero %zero %zero %zero %zero %zero
                 %r = OpSelect %v8 %c %t %f
                %p0 = OpAccessChain %ptr_sb_v8 %buf %int_0
                      OpStore %p0 %r
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000019, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
      0x00060010, 0x00000001, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000003, 0x00000000, 0x00000023, 0x00000000, 0x00030047,
      0x00000003, 0x00000002, 0x00040047, 0x00000002, 0x00000022, 0x00000000,
      0x00040047, 0x00000002, 0x00000021, 0x00000000, 0x00020013, 0x00000004,
      0x00030021, 0x00000005, 0x00000004, 0x00040015, 0x00000006, 0x00000020,
      0x00000001, 0x00040015, 0x00000007, 0x00000020, 0x00000000, 0x00030016,
      0x00000008, 0x00000020, 0x00020014, 0x00000009, 0x00040017, 0x0000000a,
      0x00000008, 0x00000008, 0x00040020, 0x0000000b, 0x0000000c, 0x0000000a,
      0x00040017, 0x0000000c, 0x00000009, 0x00000008, 0x0003001e, 0x00000003,
      0x0000000a, 0x00040020, 0x0000000d, 0x0000000c, 0x00000003, 0x0004003b,
      0x0000000d, 0x00000002, 0x0000000c, 0x0004002b, 0x00000006, 0x0000000e,
      0x00000000, 0x00030029, 0x00000009, 0x0000000f, 0x0003002a, 0x00000009,
      0x00000010, 0x0004002b, 0x00000008, 0x00000011, 0x3f800000, 0x0004002b,
      0x00000008, 0x00000012, 0x00000000, 0x00050036, 0x00000004, 0x00000001,
      0x00000000, 0x00000005, 0x000200f8, 0x00000013, 0x000b0050, 0x0000000c,
      0x00000014, 0x0000000f, 0x0000000f, 0x0000000f, 0x00000010, 0x0000000f,
      0x0000000f, 0x0000000f, 0x0000000f, 0x000b0050, 0x0000000a, 0x00000015,
      0x00000011, 0x00000011, 0x00000011, 0x00000011, 0x00000011, 0x00000011,
      0x00000011, 0x00000011, 0x000b0050, 0x0000000a, 0x00000016, 0x00000012,
      0x00000012, 0x00000012, 0x00000012, 0x00000012, 0x00000012, 0x00000012,
      0x00000012, 0x000600a9, 0x0000000a, 0x00000017, 0x00000014, 0x00000015,
      0x00000016, 0x00050041, 0x0000000b, 0x00000018, 0x00000002, 0x0000000e,
      0x0003003e, 0x00000018, 0x00000017, 0x000100fd, 0x00010038,
   };
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   optimize();
   expect_member_stores(0, {
      0x3f800000, 0x3f800000, 0x3f800000, 0x00000000,
      0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000,
   });
}

/* OpIAddCarry 五分量：0xffffffff + 1，结果结构的两个成员都是长向量，
 * 和全为 0，进位全为 1。
 */
TEST_F(LongVector, iadd_carry_values)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpMemberDecorate %Block 1 Offset 32
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
              %uint = OpTypeInt 32 0
             %float = OpTypeFloat 32
              %bool = OpTypeBool
               %v5u = OpTypeVector %uint 5
        %ptr_sb_v5u = OpTypePointer StorageBuffer %v5u
               %Res = OpTypeStruct %v5u %v5u
             %Block = OpTypeStruct %v5u %v5u
            %ptr_sb = OpTypePointer StorageBuffer %Block
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
             %int_1 = OpConstant %int 1
              %umax = OpConstant %uint 4294967295
                %u1 = OpConstant %uint 1
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %a = OpCompositeConstruct %v5u %umax %umax %umax %umax %umax
                 %b = OpCompositeConstruct %v5u %u1 %u1 %u1 %u1 %u1
                 %r = OpIAddCarry %Res %a %b
               %sum = OpCompositeExtract %v5u %r 0
             %carry = OpCompositeExtract %v5u %r 1
                %p0 = OpAccessChain %ptr_sb_v5u %buf %int_0
                      OpStore %p0 %sum
                %p1 = OpAccessChain %ptr_sb_v5u %buf %int_1
                      OpStore %p1 %carry
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x0000001a, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
      0x00060010, 0x00000001, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000003, 0x00000000, 0x00000023, 0x00000000, 0x00050048,
      0x00000003, 0x00000001, 0x00000023, 0x00000020, 0x00030047, 0x00000003,
      0x00000002, 0x00040047, 0x00000002, 0x00000022, 0x00000000, 0x00040047,
      0x00000002, 0x00000021, 0x00000000, 0x00020013, 0x00000004, 0x00030021,
      0x00000005, 0x00000004, 0x00040015, 0x00000006, 0x00000020, 0x00000001,
      0x00040015, 0x00000007, 0x00000020, 0x00000000, 0x00030016, 0x00000008,
      0x00000020, 0x00020014, 0x00000009, 0x00040017, 0x0000000a, 0x00000007,
      0x00000005, 0x00040020, 0x0000000b, 0x0000000c, 0x0000000a, 0x0004001e,
      0x0000000c, 0x0000000a, 0x0000000a, 0x0004001e, 0x00000003, 0x0000000a,
      0x0000000a, 0x00040020, 0x0000000d, 0x0000000c, 0x00000003, 0x0004003b,
      0x0000000d, 0x00000002, 0x0000000c, 0x0004002b, 0x00000006, 0x0000000e,
      0x00000000, 0x0004002b, 0x00000006, 0x0000000f, 0x00000001, 0x0004002b,
      0x00000007, 0x00000010, 0xffffffff, 0x0004002b, 0x00000007, 0x00000011,
      0x00000001, 0x00050036, 0x00000004, 0x00000001, 0x00000000, 0x00000005,
      0x000200f8, 0x00000012, 0x00080050, 0x0000000a, 0x00000013, 0x00000010,
      0x00000010, 0x00000010, 0x00000010, 0x00000010, 0x00080050, 0x0000000a,
      0x00000014, 0x00000011, 0x00000011, 0x00000011, 0x00000011, 0x00000011,
      0x00050095, 0x0000000c, 0x00000015, 0x00000013, 0x00000014, 0x00050051,
      0x0000000a, 0x00000016, 0x00000015, 0x00000000, 0x00050051, 0x0000000a,
      0x00000017, 0x00000015, 0x00000001, 0x00050041, 0x0000000b, 0x00000018,
      0x00000002, 0x0000000e, 0x0003003e, 0x00000018, 0x00000016, 0x00050041,
      0x0000000b, 0x00000019, 0x00000002, 0x0000000f, 0x0003003e, 0x00000019,
      0x00000017, 0x000100fd, 0x00010038,
   };
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   optimize();
   expect_member_stores(0, std::vector<uint32_t>(5, 0));
   expect_member_stores(1, std::vector<uint32_t>(5, 1));
}

/* 十六分量 f16 乘 2：in[k] = k - 8（k = 0..15），存储缓冲直接存 f16，写回的是
 * 16 位位模式。码流声明 Float16 与
 * StorageBuffer16BitAccess，选项里同样打开这两项能力。
 */
TEST_F(LongVector, f16_vec16_fmul_values)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability Float16
                      OpCapability StorageBuffer16BitAccess
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
              %uint = OpTypeInt 32 0
             %float = OpTypeFloat 32
              %bool = OpTypeBool
              %half = OpTypeFloat 16
              %v16h = OpTypeVector %half 16
       %ptr_sb_v16h = OpTypePointer StorageBuffer %v16h
             %Block = OpTypeStruct %v16h
            %ptr_sb = OpTypePointer StorageBuffer %Block
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
              %in_0 = OpConstant %half -8.0
              %in_1 = OpConstant %half -7.0
              %in_2 = OpConstant %half -6.0
              %in_3 = OpConstant %half -5.0
              %in_4 = OpConstant %half -4.0
              %in_5 = OpConstant %half -3.0
              %in_6 = OpConstant %half -2.0
              %in_7 = OpConstant %half -1.0
              %in_8 = OpConstant %half 0.0
              %in_9 = OpConstant %half 1.0
             %in_10 = OpConstant %half 2.0
             %in_11 = OpConstant %half 3.0
             %in_12 = OpConstant %half 4.0
             %in_13 = OpConstant %half 5.0
             %in_14 = OpConstant %half 6.0
             %in_15 = OpConstant %half 7.0
               %two = OpConstant %half 2.0
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %v = OpCompositeConstruct %v16h %in_0 %in_1 %in_2 %in_3 %in_4 %in_5 %in_6 %in_7 %in_8 %in_9 %in_10 %in_11 %in_12 %in_13 %in_14 %in_15
                %vt = OpCompositeConstruct %v16h %two %two %two %two %two %two %two %two %two %two %two %two %two %two %two %two
                 %r = OpFMul %v16h %v %vt
                %p0 = OpAccessChain %ptr_sb_v16h %buf %int_0
                      OpStore %p0 %r
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000025, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00000009, 0x00020011, 0x00001151, 0x00020011,
      0x00001531, 0x0006000a, 0x5f565053, 0x5f545845, 0x676e6f6c, 0x6365765f,
      0x00726f74, 0x0003000e, 0x00000000, 0x00000001, 0x0006000f, 0x00000005,
      0x00000001, 0x6e69616d, 0x00000000, 0x00000002, 0x00060010, 0x00000001,
      0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00050048, 0x00000003,
      0x00000000, 0x00000023, 0x00000000, 0x00030047, 0x00000003, 0x00000002,
      0x00040047, 0x00000002, 0x00000022, 0x00000000, 0x00040047, 0x00000002,
      0x00000021, 0x00000000, 0x00020013, 0x00000004, 0x00030021, 0x00000005,
      0x00000004, 0x00040015, 0x00000006, 0x00000020, 0x00000001, 0x00040015,
      0x00000007, 0x00000020, 0x00000000, 0x00030016, 0x00000008, 0x00000020,
      0x00020014, 0x00000009, 0x00030016, 0x0000000a, 0x00000010, 0x00040017,
      0x0000000b, 0x0000000a, 0x00000010, 0x00040020, 0x0000000c, 0x0000000c,
      0x0000000b, 0x0003001e, 0x00000003, 0x0000000b, 0x00040020, 0x0000000d,
      0x0000000c, 0x00000003, 0x0004003b, 0x0000000d, 0x00000002, 0x0000000c,
      0x0004002b, 0x00000006, 0x0000000e, 0x00000000, 0x0004002b, 0x0000000a,
      0x0000000f, 0x0000c800, 0x0004002b, 0x0000000a, 0x00000010, 0x0000c700,
      0x0004002b, 0x0000000a, 0x00000011, 0x0000c600, 0x0004002b, 0x0000000a,
      0x00000012, 0x0000c500, 0x0004002b, 0x0000000a, 0x00000013, 0x0000c400,
      0x0004002b, 0x0000000a, 0x00000014, 0x0000c200, 0x0004002b, 0x0000000a,
      0x00000015, 0x0000c000, 0x0004002b, 0x0000000a, 0x00000016, 0x0000bc00,
      0x0004002b, 0x0000000a, 0x00000017, 0x00000000, 0x0004002b, 0x0000000a,
      0x00000018, 0x00003c00, 0x0004002b, 0x0000000a, 0x00000019, 0x00004000,
      0x0004002b, 0x0000000a, 0x0000001a, 0x00004200, 0x0004002b, 0x0000000a,
      0x0000001b, 0x00004400, 0x0004002b, 0x0000000a, 0x0000001c, 0x00004500,
      0x0004002b, 0x0000000a, 0x0000001d, 0x00004600, 0x0004002b, 0x0000000a,
      0x0000001e, 0x00004700, 0x0004002b, 0x0000000a, 0x0000001f, 0x00004000,
      0x00050036, 0x00000004, 0x00000001, 0x00000000, 0x00000005, 0x000200f8,
      0x00000020, 0x00130050, 0x0000000b, 0x00000021, 0x0000000f, 0x00000010,
      0x00000011, 0x00000012, 0x00000013, 0x00000014, 0x00000015, 0x00000016,
      0x00000017, 0x00000018, 0x00000019, 0x0000001a, 0x0000001b, 0x0000001c,
      0x0000001d, 0x0000001e, 0x00130050, 0x0000000b, 0x00000022, 0x0000001f,
      0x0000001f, 0x0000001f, 0x0000001f, 0x0000001f, 0x0000001f, 0x0000001f,
      0x0000001f, 0x0000001f, 0x0000001f, 0x0000001f, 0x0000001f, 0x0000001f,
      0x0000001f, 0x0000001f, 0x0000001f, 0x00050085, 0x0000000b, 0x00000023,
      0x00000021, 0x00000022, 0x00050041, 0x0000000c, 0x00000024, 0x00000002,
      0x0000000e, 0x0003003e, 0x00000024, 0x00000023, 0x000100fd, 0x00010038,
   };
   spirv_caps.Float16 = true;
   spirv_caps.StorageBuffer16BitAccess = true;
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   optimize();
   expect_member_stores(0, {
      0xcc00, 0xcb00, 0xca00, 0xc900, 0xc800, 0xc600, 0xc400, 0xc000,
      0x0000, 0x4000, 0x4400, 0x4600, 0x4800, 0x4900, 0x4a00, 0x4b00,
   });
}

/* 子组操作与函数调用。子组用例检查未化简的 NIR：子组指令对长向量逐分量
 * 执行，因此每个分量一条标量的子组指令，放在按分量下标迭代的循环里；入口
 * 函数里没有超过 4 个分量的 NIR 向量。输入都是 in[k] = k * 0.5 - 1（k = 0..7）
 * 经 OpCompositeConstruct 拼成的八分量长向量。
 */

/* 返回入口函数顶层循环里第一条 op 指令；没有时返回 NULL。 */
static nir_intrinsic_instr *
intrinsic_in_loops(const std::vector<nir_loop *> &loops, nir_intrinsic_op op)
{
   for (nir_loop *loop : loops) {
      nir_foreach_block_in_cf_node(block, &loop->cf_node) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == op)
               return nir_instr_as_intrinsic(instr);
         }
      }
   }
   return NULL;
}

/* 八分量 OpGroupNonUniformFAdd（Reduce）：循环体里是一条标量的 reduce，
 * 归约运算为 fadd；整个入口函数只有这一条 reduce。
 */
TEST_F(LongVector, subgroup_fadd_reduce_loop)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability GroupNonUniform
                      OpCapability GroupNonUniformArithmetic
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
              %uint = OpTypeInt 32 0
             %float = OpTypeFloat 32
                %v8 = OpTypeVector %float 8
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8
             %Block = OpTypeStruct %v8
            %ptr_sb = OpTypePointer StorageBuffer %Block
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
              %in_0 = OpConstant %float -1.0
              %in_1 = OpConstant %float -0.5
              %in_2 = OpConstant %float 0.0
              %in_3 = OpConstant %float 0.5
              %in_4 = OpConstant %float 1.0
              %in_5 = OpConstant %float 1.5
              %in_6 = OpConstant %float 2.0
              %in_7 = OpConstant %float 2.5
          %subgroup = OpConstant %uint 3
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %x = OpCompositeConstruct %v8 %in_0 %in_1 %in_2 %in_3 %in_4 %in_5 %in_6 %in_7
                 %r = OpGroupNonUniformFAdd %v8 %subgroup Reduce %x
                 %p = OpAccessChain %ptr_sb_v8 %buf %int_0
                      OpStore %p %r
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x0000001a, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x0000003d, 0x00020011, 0x0000003f, 0x00020011,
      0x00001531, 0x0006000a, 0x5f565053, 0x5f545845, 0x676e6f6c, 0x6365765f,
      0x00726f74, 0x0003000e, 0x00000000, 0x00000001, 0x0006000f, 0x00000005,
      0x00000001, 0x6e69616d, 0x00000000, 0x00000002, 0x00060010, 0x00000001,
      0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00050048, 0x00000003,
      0x00000000, 0x00000023, 0x00000000, 0x00030047, 0x00000003, 0x00000002,
      0x00040047, 0x00000002, 0x00000022, 0x00000000, 0x00040047, 0x00000002,
      0x00000021, 0x00000000, 0x00020013, 0x00000004, 0x00030021, 0x00000005,
      0x00000004, 0x00040015, 0x00000006, 0x00000020, 0x00000001, 0x00040015,
      0x00000007, 0x00000020, 0x00000000, 0x00030016, 0x00000008, 0x00000020,
      0x00040017, 0x00000009, 0x00000008, 0x00000008, 0x00040020, 0x0000000a,
      0x0000000c, 0x00000009, 0x0003001e, 0x00000003, 0x00000009, 0x00040020,
      0x0000000b, 0x0000000c, 0x00000003, 0x0004003b, 0x0000000b, 0x00000002,
      0x0000000c, 0x0004002b, 0x00000006, 0x0000000c, 0x00000000, 0x0004002b,
      0x00000008, 0x0000000d, 0xbf800000, 0x0004002b, 0x00000008, 0x0000000e,
      0xbf000000, 0x0004002b, 0x00000008, 0x0000000f, 0x00000000, 0x0004002b,
      0x00000008, 0x00000010, 0x3f000000, 0x0004002b, 0x00000008, 0x00000011,
      0x3f800000, 0x0004002b, 0x00000008, 0x00000012, 0x3fc00000, 0x0004002b,
      0x00000008, 0x00000013, 0x40000000, 0x0004002b, 0x00000008, 0x00000014,
      0x40200000, 0x0004002b, 0x00000007, 0x00000015, 0x00000003, 0x00050036,
      0x00000004, 0x00000001, 0x00000000, 0x00000005, 0x000200f8, 0x00000016,
      0x000b0050, 0x00000009, 0x00000017, 0x0000000d, 0x0000000e, 0x0000000f,
      0x00000010, 0x00000011, 0x00000012, 0x00000013, 0x00000014, 0x0006015e,
      0x00000009, 0x00000018, 0x00000015, 0x00000000, 0x00000017, 0x00050041,
      0x0000000a, 0x00000019, 0x00000002, 0x0000000c, 0x0003003e, 0x00000019,
      0x00000018, 0x000100fd, 0x00010038,
   };
   spirv_caps.GroupNonUniform = true;
   spirv_caps.GroupNonUniformArithmetic = true;
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   nir_intrinsic_instr *intrin =
      intrinsic_in_loops(top_level_loops(), nir_intrinsic_reduce);
   ASSERT_NE(intrin, nullptr);
   EXPECT_EQ(intrin->def.num_components, 1u);
   EXPECT_EQ(nir_intrinsic_reduction_op(intrin), nir_op_fadd);
   EXPECT_EQ(find_intrinsic(nir_intrinsic_reduce, 1), nullptr);
   EXPECT_LE(max_def_components(), 4u);
}

/* 八分量 OpGroupNonUniformBroadcastFirst：循环体里是一条标量的
 * read_first_invocation；整个入口函数只有这一条。
 */
TEST_F(LongVector, subgroup_broadcast_first_loop)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability GroupNonUniform
                      OpCapability GroupNonUniformBallot
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
              %uint = OpTypeInt 32 0
             %float = OpTypeFloat 32
                %v8 = OpTypeVector %float 8
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8
             %Block = OpTypeStruct %v8
            %ptr_sb = OpTypePointer StorageBuffer %Block
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
              %in_0 = OpConstant %float -1.0
              %in_1 = OpConstant %float -0.5
              %in_2 = OpConstant %float 0.0
              %in_3 = OpConstant %float 0.5
              %in_4 = OpConstant %float 1.0
              %in_5 = OpConstant %float 1.5
              %in_6 = OpConstant %float 2.0
              %in_7 = OpConstant %float 2.5
          %subgroup = OpConstant %uint 3
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %x = OpCompositeConstruct %v8 %in_0 %in_1 %in_2 %in_3 %in_4 %in_5 %in_6 %in_7
                 %r = OpGroupNonUniformBroadcastFirst %v8 %subgroup %x
                 %p = OpAccessChain %ptr_sb_v8 %buf %int_0
                      OpStore %p %r
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x0000001a, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x0000003d, 0x00020011, 0x00000040, 0x00020011,
      0x00001531, 0x0006000a, 0x5f565053, 0x5f545845, 0x676e6f6c, 0x6365765f,
      0x00726f74, 0x0003000e, 0x00000000, 0x00000001, 0x0006000f, 0x00000005,
      0x00000001, 0x6e69616d, 0x00000000, 0x00000002, 0x00060010, 0x00000001,
      0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00050048, 0x00000003,
      0x00000000, 0x00000023, 0x00000000, 0x00030047, 0x00000003, 0x00000002,
      0x00040047, 0x00000002, 0x00000022, 0x00000000, 0x00040047, 0x00000002,
      0x00000021, 0x00000000, 0x00020013, 0x00000004, 0x00030021, 0x00000005,
      0x00000004, 0x00040015, 0x00000006, 0x00000020, 0x00000001, 0x00040015,
      0x00000007, 0x00000020, 0x00000000, 0x00030016, 0x00000008, 0x00000020,
      0x00040017, 0x00000009, 0x00000008, 0x00000008, 0x00040020, 0x0000000a,
      0x0000000c, 0x00000009, 0x0003001e, 0x00000003, 0x00000009, 0x00040020,
      0x0000000b, 0x0000000c, 0x00000003, 0x0004003b, 0x0000000b, 0x00000002,
      0x0000000c, 0x0004002b, 0x00000006, 0x0000000c, 0x00000000, 0x0004002b,
      0x00000008, 0x0000000d, 0xbf800000, 0x0004002b, 0x00000008, 0x0000000e,
      0xbf000000, 0x0004002b, 0x00000008, 0x0000000f, 0x00000000, 0x0004002b,
      0x00000008, 0x00000010, 0x3f000000, 0x0004002b, 0x00000008, 0x00000011,
      0x3f800000, 0x0004002b, 0x00000008, 0x00000012, 0x3fc00000, 0x0004002b,
      0x00000008, 0x00000013, 0x40000000, 0x0004002b, 0x00000008, 0x00000014,
      0x40200000, 0x0004002b, 0x00000007, 0x00000015, 0x00000003, 0x00050036,
      0x00000004, 0x00000001, 0x00000000, 0x00000005, 0x000200f8, 0x00000016,
      0x000b0050, 0x00000009, 0x00000017, 0x0000000d, 0x0000000e, 0x0000000f,
      0x00000010, 0x00000011, 0x00000012, 0x00000013, 0x00000014, 0x00050152,
      0x00000009, 0x00000018, 0x00000015, 0x00000017, 0x00050041, 0x0000000a,
      0x00000019, 0x00000002, 0x0000000c, 0x0003003e, 0x00000019, 0x00000018,
      0x000100fd, 0x00010038,
   };
   spirv_caps.GroupNonUniform = true;
   spirv_caps.GroupNonUniformBallot = true;
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   nir_intrinsic_instr *intrin = intrinsic_in_loops(
      top_level_loops(), nir_intrinsic_read_first_invocation);
   ASSERT_NE(intrin, nullptr);
   EXPECT_EQ(intrin->def.num_components, 1u);
   EXPECT_EQ(find_intrinsic(nir_intrinsic_read_first_invocation, 1),
             nullptr);
   EXPECT_LE(max_def_components(), 4u);
}

/* SPV_INTEL_subgroups 的子组移位（OpSubgroupShuffleUpINTEL 与
 * OpSubgroupShuffleDownINTEL）有两个值操作数和一个移位量，前端发
 * shuffle_up_intel 或 shuffle_down_intel：第 0、1 号源是两个值，第 2 号源是
 * 移位量；拆成两次 shuffle 加 bcsel 的工作在 nir_lower_subgroups 里做。
 * 长向量对两个值操作数取同一个分量，每个分量一条标量指令，放在按分量下标
 * 迭代的循环里。码流的两个值操作数是 a[k] = k 与 b[k] = 100 + k（八分量或
 * 四分量的 32 位无符号整数），移位量是常量 1。
 */

/* 检查一条 Intel 子组移位：结果与两个值源是 num_components 个分量的 32 位
 * 值，第 2 号源是 32 位常量 1。
 */
static void
expect_intel_shuffle(nir_intrinsic_instr *intrin, unsigned num_components)
{
   EXPECT_EQ(intrin->def.num_components, num_components);
   EXPECT_EQ(intrin->def.bit_size, 32u);
   for (unsigned s = 0; s < 2; s++) {
      EXPECT_EQ(intrin->src[s].ssa->num_components, num_components)
         << "src " << s;
      EXPECT_EQ(intrin->src[s].ssa->bit_size, 32u) << "src " << s;
   }
   EXPECT_EQ(intrin->src[2].ssa->num_components, 1u);
   EXPECT_EQ(intrin->src[2].ssa->bit_size, 32u);
   ASSERT_TRUE(nir_src_is_const(intrin->src[2]));
   EXPECT_EQ(nir_src_as_uint(intrin->src[2]), 1u);
}

/* 八分量 OpSubgroupShuffleUpINTEL：入口函数顶层恰一个循环，循环体里恰一条
 * 标量的 shuffle_up_intel；整个入口函数只有这一条。
 */
TEST_F(LongVector, subgroup_shuffle_up_intel_loop)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability SubgroupShuffleINTEL
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpExtension "SPV_INTEL_subgroups"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
                 %void = OpTypeVoid
                   %fn = OpTypeFunction %void
                  %int = OpTypeInt 32 1
                 %uint = OpTypeInt 32 0
                   %vN = OpTypeVector %uint 8
            %ptr_sb_vN = OpTypePointer StorageBuffer %vN
                %Block = OpTypeStruct %vN
               %ptr_sb = OpTypePointer StorageBuffer %Block
                  %buf = OpVariable %ptr_sb StorageBuffer
                %int_0 = OpConstant %int 0
               %uint_1 = OpConstant %uint 1
                 %a_0 = OpConstant %uint 0
                 %a_1 = OpConstant %uint 1
                 %a_2 = OpConstant %uint 2
                 %a_3 = OpConstant %uint 3
                 %a_4 = OpConstant %uint 4
                 %a_5 = OpConstant %uint 5
                 %a_6 = OpConstant %uint 6
                 %a_7 = OpConstant %uint 7
                 %b_0 = OpConstant %uint 100
                 %b_1 = OpConstant %uint 101
                 %b_2 = OpConstant %uint 102
                 %b_3 = OpConstant %uint 103
                 %b_4 = OpConstant %uint 104
                 %b_5 = OpConstant %uint 105
                 %b_6 = OpConstant %uint 106
                 %b_7 = OpConstant %uint 107
                 %main = OpFunction %void None %fn
                %entry = OpLabel
                 %x = OpCompositeConstruct %vN %a_0 %a_1 %a_2 %a_3 %a_4 %a_5 %a_6 %a_7
                 %y = OpCompositeConstruct %vN %b_0 %b_1 %b_2 %b_3 %b_4 %b_5 %b_6 %b_7
                 %r = OpSubgroupShuffleUpINTEL %vN %x %y %uint_1
                 %p = OpAccessChain %ptr_sb_vN %buf %int_0
                      OpStore %p %r
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000022, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x000015c0, 0x00020011, 0x00001531, 0x0006000a,
      0x5f565053, 0x5f545845, 0x676e6f6c, 0x6365765f, 0x00726f74, 0x0006000a,
      0x5f565053, 0x45544e49, 0x75735f4c, 0x6f726762, 0x00737075, 0x0003000e,
      0x00000000, 0x00000001, 0x0006000f, 0x00000005, 0x00000001, 0x6e69616d,
      0x00000000, 0x00000002, 0x00060010, 0x00000001, 0x00000011, 0x00000001,
      0x00000001, 0x00000001, 0x00050048, 0x00000003, 0x00000000, 0x00000023,
      0x00000000, 0x00030047, 0x00000003, 0x00000002, 0x00040047, 0x00000002,
      0x00000022, 0x00000000, 0x00040047, 0x00000002, 0x00000021, 0x00000000,
      0x00020013, 0x00000004, 0x00030021, 0x00000005, 0x00000004, 0x00040015,
      0x00000006, 0x00000020, 0x00000001, 0x00040015, 0x00000007, 0x00000020,
      0x00000000, 0x00040017, 0x00000008, 0x00000007, 0x00000008, 0x00040020,
      0x00000009, 0x0000000c, 0x00000008, 0x0003001e, 0x00000003, 0x00000008,
      0x00040020, 0x0000000a, 0x0000000c, 0x00000003, 0x0004003b, 0x0000000a,
      0x00000002, 0x0000000c, 0x0004002b, 0x00000006, 0x0000000b, 0x00000000,
      0x0004002b, 0x00000007, 0x0000000c, 0x00000001, 0x0004002b, 0x00000007,
      0x0000000d, 0x00000000, 0x0004002b, 0x00000007, 0x0000000e, 0x00000001,
      0x0004002b, 0x00000007, 0x0000000f, 0x00000002, 0x0004002b, 0x00000007,
      0x00000010, 0x00000003, 0x0004002b, 0x00000007, 0x00000011, 0x00000004,
      0x0004002b, 0x00000007, 0x00000012, 0x00000005, 0x0004002b, 0x00000007,
      0x00000013, 0x00000006, 0x0004002b, 0x00000007, 0x00000014, 0x00000007,
      0x0004002b, 0x00000007, 0x00000015, 0x00000064, 0x0004002b, 0x00000007,
      0x00000016, 0x00000065, 0x0004002b, 0x00000007, 0x00000017, 0x00000066,
      0x0004002b, 0x00000007, 0x00000018, 0x00000067, 0x0004002b, 0x00000007,
      0x00000019, 0x00000068, 0x0004002b, 0x00000007, 0x0000001a, 0x00000069,
      0x0004002b, 0x00000007, 0x0000001b, 0x0000006a, 0x0004002b, 0x00000007,
      0x0000001c, 0x0000006b, 0x00050036, 0x00000004, 0x00000001, 0x00000000,
      0x00000005, 0x000200f8, 0x0000001d, 0x000b0050, 0x00000008, 0x0000001e,
      0x0000000d, 0x0000000e, 0x0000000f, 0x00000010, 0x00000011, 0x00000012,
      0x00000013, 0x00000014, 0x000b0050, 0x00000008, 0x0000001f, 0x00000015,
      0x00000016, 0x00000017, 0x00000018, 0x00000019, 0x0000001a, 0x0000001b,
      0x0000001c, 0x000615c5, 0x00000008, 0x00000020, 0x0000001e, 0x0000001f,
      0x0000000c, 0x00050041, 0x00000009, 0x00000021, 0x00000002, 0x0000000b,
      0x0003003e, 0x00000021, 0x00000020, 0x000100fd, 0x00010038,
   };
   spirv_caps.SubgroupShuffleINTEL = true;
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   std::vector<nir_loop *> loops = top_level_loops();
   ASSERT_EQ(loops.size(), 1u);
   nir_intrinsic_instr *intrin =
      intrinsic_in_loops(loops, nir_intrinsic_shuffle_up_intel);
   ASSERT_NE(intrin, nullptr);
   expect_intel_shuffle(intrin, 1);
   EXPECT_EQ(find_intrinsic(nir_intrinsic_shuffle_up_intel, 1), nullptr);
   EXPECT_EQ(find_intrinsic(nir_intrinsic_shuffle), nullptr);
   EXPECT_LE(max_def_components(), 4u);
}

/* 八分量 OpSubgroupShuffleDownINTEL：与上一例相同，指令为
 * shuffle_down_intel。
 */
TEST_F(LongVector, subgroup_shuffle_down_intel_loop)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability SubgroupShuffleINTEL
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpExtension "SPV_INTEL_subgroups"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
                 %void = OpTypeVoid
                   %fn = OpTypeFunction %void
                  %int = OpTypeInt 32 1
                 %uint = OpTypeInt 32 0
                   %vN = OpTypeVector %uint 8
            %ptr_sb_vN = OpTypePointer StorageBuffer %vN
                %Block = OpTypeStruct %vN
               %ptr_sb = OpTypePointer StorageBuffer %Block
                  %buf = OpVariable %ptr_sb StorageBuffer
                %int_0 = OpConstant %int 0
               %uint_1 = OpConstant %uint 1
                 %a_0 = OpConstant %uint 0
                 %a_1 = OpConstant %uint 1
                 %a_2 = OpConstant %uint 2
                 %a_3 = OpConstant %uint 3
                 %a_4 = OpConstant %uint 4
                 %a_5 = OpConstant %uint 5
                 %a_6 = OpConstant %uint 6
                 %a_7 = OpConstant %uint 7
                 %b_0 = OpConstant %uint 100
                 %b_1 = OpConstant %uint 101
                 %b_2 = OpConstant %uint 102
                 %b_3 = OpConstant %uint 103
                 %b_4 = OpConstant %uint 104
                 %b_5 = OpConstant %uint 105
                 %b_6 = OpConstant %uint 106
                 %b_7 = OpConstant %uint 107
                 %main = OpFunction %void None %fn
                %entry = OpLabel
                 %x = OpCompositeConstruct %vN %a_0 %a_1 %a_2 %a_3 %a_4 %a_5 %a_6 %a_7
                 %y = OpCompositeConstruct %vN %b_0 %b_1 %b_2 %b_3 %b_4 %b_5 %b_6 %b_7
                 %r = OpSubgroupShuffleDownINTEL %vN %x %y %uint_1
                 %p = OpAccessChain %ptr_sb_vN %buf %int_0
                      OpStore %p %r
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000022, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x000015c0, 0x00020011, 0x00001531, 0x0006000a,
      0x5f565053, 0x5f545845, 0x676e6f6c, 0x6365765f, 0x00726f74, 0x0006000a,
      0x5f565053, 0x45544e49, 0x75735f4c, 0x6f726762, 0x00737075, 0x0003000e,
      0x00000000, 0x00000001, 0x0006000f, 0x00000005, 0x00000001, 0x6e69616d,
      0x00000000, 0x00000002, 0x00060010, 0x00000001, 0x00000011, 0x00000001,
      0x00000001, 0x00000001, 0x00050048, 0x00000003, 0x00000000, 0x00000023,
      0x00000000, 0x00030047, 0x00000003, 0x00000002, 0x00040047, 0x00000002,
      0x00000022, 0x00000000, 0x00040047, 0x00000002, 0x00000021, 0x00000000,
      0x00020013, 0x00000004, 0x00030021, 0x00000005, 0x00000004, 0x00040015,
      0x00000006, 0x00000020, 0x00000001, 0x00040015, 0x00000007, 0x00000020,
      0x00000000, 0x00040017, 0x00000008, 0x00000007, 0x00000008, 0x00040020,
      0x00000009, 0x0000000c, 0x00000008, 0x0003001e, 0x00000003, 0x00000008,
      0x00040020, 0x0000000a, 0x0000000c, 0x00000003, 0x0004003b, 0x0000000a,
      0x00000002, 0x0000000c, 0x0004002b, 0x00000006, 0x0000000b, 0x00000000,
      0x0004002b, 0x00000007, 0x0000000c, 0x00000001, 0x0004002b, 0x00000007,
      0x0000000d, 0x00000000, 0x0004002b, 0x00000007, 0x0000000e, 0x00000001,
      0x0004002b, 0x00000007, 0x0000000f, 0x00000002, 0x0004002b, 0x00000007,
      0x00000010, 0x00000003, 0x0004002b, 0x00000007, 0x00000011, 0x00000004,
      0x0004002b, 0x00000007, 0x00000012, 0x00000005, 0x0004002b, 0x00000007,
      0x00000013, 0x00000006, 0x0004002b, 0x00000007, 0x00000014, 0x00000007,
      0x0004002b, 0x00000007, 0x00000015, 0x00000064, 0x0004002b, 0x00000007,
      0x00000016, 0x00000065, 0x0004002b, 0x00000007, 0x00000017, 0x00000066,
      0x0004002b, 0x00000007, 0x00000018, 0x00000067, 0x0004002b, 0x00000007,
      0x00000019, 0x00000068, 0x0004002b, 0x00000007, 0x0000001a, 0x00000069,
      0x0004002b, 0x00000007, 0x0000001b, 0x0000006a, 0x0004002b, 0x00000007,
      0x0000001c, 0x0000006b, 0x00050036, 0x00000004, 0x00000001, 0x00000000,
      0x00000005, 0x000200f8, 0x0000001d, 0x000b0050, 0x00000008, 0x0000001e,
      0x0000000d, 0x0000000e, 0x0000000f, 0x00000010, 0x00000011, 0x00000012,
      0x00000013, 0x00000014, 0x000b0050, 0x00000008, 0x0000001f, 0x00000015,
      0x00000016, 0x00000017, 0x00000018, 0x00000019, 0x0000001a, 0x0000001b,
      0x0000001c, 0x000615c4, 0x00000008, 0x00000020, 0x0000001e, 0x0000001f,
      0x0000000c, 0x00050041, 0x00000009, 0x00000021, 0x00000002, 0x0000000b,
      0x0003003e, 0x00000021, 0x00000020, 0x000100fd, 0x00010038,
   };
   spirv_caps.SubgroupShuffleINTEL = true;
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   std::vector<nir_loop *> loops = top_level_loops();
   ASSERT_EQ(loops.size(), 1u);
   nir_intrinsic_instr *intrin =
      intrinsic_in_loops(loops, nir_intrinsic_shuffle_down_intel);
   ASSERT_NE(intrin, nullptr);
   expect_intel_shuffle(intrin, 1);
   EXPECT_EQ(find_intrinsic(nir_intrinsic_shuffle_down_intel, 1), nullptr);
   EXPECT_EQ(find_intrinsic(nir_intrinsic_shuffle), nullptr);
   EXPECT_LE(max_def_components(), 4u);
}

/* 第一个值操作数是八分量长向量，第二个是 ArrayStride 4 的八元素 uint 数组。
 * 码流能通过 spirv-val。长向量在 NIR 里的类型就是步长 4 的八元素 uint 数组，
 * 两个操作数的 glsl 类型相同，前端的类型断言放过；随后因第二个操作数不是长向量
 * 而失败。
 */
TEST_F(LongVector, subgroup_shuffle_up_intel_array_src1)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability SubgroupShuffleINTEL
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpExtension "SPV_INTEL_subgroups"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
                      OpDecorate %arr ArrayStride 4
                 %void = OpTypeVoid
                   %fn = OpTypeFunction %void
                  %int = OpTypeInt 32 1
                 %uint = OpTypeInt 32 0
                   %vN = OpTypeVector %uint 8
            %ptr_sb_vN = OpTypePointer StorageBuffer %vN
                %Block = OpTypeStruct %vN
               %ptr_sb = OpTypePointer StorageBuffer %Block
                  %buf = OpVariable %ptr_sb StorageBuffer
                %int_0 = OpConstant %int 0
               %uint_1 = OpConstant %uint 1
               %uint_8 = OpConstant %uint 8
                  %arr = OpTypeArray %uint %uint_8
                 %a_0 = OpConstant %uint 0
                 %a_1 = OpConstant %uint 1
                 %a_2 = OpConstant %uint 2
                 %a_3 = OpConstant %uint 3
                 %a_4 = OpConstant %uint 4
                 %a_5 = OpConstant %uint 5
                 %a_6 = OpConstant %uint 6
                 %a_7 = OpConstant %uint 7
                 %b_0 = OpConstant %uint 100
                 %b_1 = OpConstant %uint 101
                 %b_2 = OpConstant %uint 102
                 %b_3 = OpConstant %uint 103
                 %b_4 = OpConstant %uint 104
                 %b_5 = OpConstant %uint 105
                 %b_6 = OpConstant %uint 106
                 %b_7 = OpConstant %uint 107
                 %main = OpFunction %void None %fn
                %entry = OpLabel
                 %x = OpCompositeConstruct %vN %a_0 %a_1 %a_2 %a_3 %a_4 %a_5 %a_6 %a_7
                 %z = OpCompositeConstruct %arr %b_0 %b_1 %b_2 %b_3 %b_4 %b_5 %b_6 %b_7
                 %r = OpSubgroupShuffleUpINTEL %vN %x %z %uint_1
                 %p = OpAccessChain %ptr_sb_vN %buf %int_0
                      OpStore %p %r
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000024, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x000015c0, 0x00020011, 0x00001531, 0x0006000a,
      0x5f565053, 0x5f545845, 0x676e6f6c, 0x6365765f, 0x00726f74, 0x0006000a,
      0x5f565053, 0x45544e49, 0x75735f4c, 0x6f726762, 0x00737075, 0x0003000e,
      0x00000000, 0x00000001, 0x0006000f, 0x00000005, 0x00000001, 0x6e69616d,
      0x00000000, 0x00000002, 0x00060010, 0x00000001, 0x00000011, 0x00000001,
      0x00000001, 0x00000001, 0x00050048, 0x00000003, 0x00000000, 0x00000023,
      0x00000000, 0x00030047, 0x00000003, 0x00000002, 0x00040047, 0x00000002,
      0x00000022, 0x00000000, 0x00040047, 0x00000002, 0x00000021, 0x00000000,
      0x00040047, 0x00000004, 0x00000006, 0x00000004, 0x00020013, 0x00000005,
      0x00030021, 0x00000006, 0x00000005, 0x00040015, 0x00000007, 0x00000020,
      0x00000001, 0x00040015, 0x00000008, 0x00000020, 0x00000000, 0x00040017,
      0x00000009, 0x00000008, 0x00000008, 0x00040020, 0x0000000a, 0x0000000c,
      0x00000009, 0x0003001e, 0x00000003, 0x00000009, 0x00040020, 0x0000000b,
      0x0000000c, 0x00000003, 0x0004003b, 0x0000000b, 0x00000002, 0x0000000c,
      0x0004002b, 0x00000007, 0x0000000c, 0x00000000, 0x0004002b, 0x00000008,
      0x0000000d, 0x00000001, 0x0004002b, 0x00000008, 0x0000000e, 0x00000008,
      0x0004001c, 0x00000004, 0x00000008, 0x0000000e, 0x0004002b, 0x00000008,
      0x0000000f, 0x00000000, 0x0004002b, 0x00000008, 0x00000010, 0x00000001,
      0x0004002b, 0x00000008, 0x00000011, 0x00000002, 0x0004002b, 0x00000008,
      0x00000012, 0x00000003, 0x0004002b, 0x00000008, 0x00000013, 0x00000004,
      0x0004002b, 0x00000008, 0x00000014, 0x00000005, 0x0004002b, 0x00000008,
      0x00000015, 0x00000006, 0x0004002b, 0x00000008, 0x00000016, 0x00000007,
      0x0004002b, 0x00000008, 0x00000017, 0x00000064, 0x0004002b, 0x00000008,
      0x00000018, 0x00000065, 0x0004002b, 0x00000008, 0x00000019, 0x00000066,
      0x0004002b, 0x00000008, 0x0000001a, 0x00000067, 0x0004002b, 0x00000008,
      0x0000001b, 0x00000068, 0x0004002b, 0x00000008, 0x0000001c, 0x00000069,
      0x0004002b, 0x00000008, 0x0000001d, 0x0000006a, 0x0004002b, 0x00000008,
      0x0000001e, 0x0000006b, 0x00050036, 0x00000005, 0x00000001, 0x00000000,
      0x00000006, 0x000200f8, 0x0000001f, 0x000b0050, 0x00000009, 0x00000020,
      0x0000000f, 0x00000010, 0x00000011, 0x00000012, 0x00000013, 0x00000014,
      0x00000015, 0x00000016, 0x000b0050, 0x00000004, 0x00000021, 0x00000017,
      0x00000018, 0x00000019, 0x0000001a, 0x0000001b, 0x0000001c, 0x0000001d,
      0x0000001e, 0x000615c5, 0x00000009, 0x00000022, 0x00000020, 0x00000021,
      0x0000000d, 0x00050041, 0x0000000a, 0x00000023, 0x00000002, 0x0000000c,
      0x0003003e, 0x00000023, 0x00000022, 0x000100fd, 0x00010038,
   };
   spirv_caps.SubgroupShuffleINTEL = true;
   get_nir(sizeof(words) / sizeof(words[0]), words);
   EXPECT_EQ(shader, nullptr);
   EXPECT_NE(errors.find("Long-vector subgroup ops currently require all "
                         "vector operands to be long vectors"),
             std::string::npos)
      << errors;
}

/* 四分量（不是长向量）OpSubgroupShuffleUpINTEL：没有循环，恰一条四分量的
 * shuffle_up_intel。再按 Mali 后端（bifrost_preprocess_nir）的选项运行
 * nir_lower_subgroups：shuffle_up_intel 降成两次 shuffle 加 bcsel，降出的
 * shuffle 在同一趟里再按 lower_shuffle 降掉，之后既没有 shuffle_*_intel，
 * 也没有 shuffle。选项里不设 Valhall 的过滤回调，所有 shuffle 都正常降。
 */
TEST_F(LongVector, subgroup_shuffle_up_intel_vec4_lowered)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability SubgroupShuffleINTEL
                      OpExtension "SPV_INTEL_subgroups"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
                 %void = OpTypeVoid
                   %fn = OpTypeFunction %void
                  %int = OpTypeInt 32 1
                 %uint = OpTypeInt 32 0
                   %vN = OpTypeVector %uint 4
            %ptr_sb_vN = OpTypePointer StorageBuffer %vN
                %Block = OpTypeStruct %vN
               %ptr_sb = OpTypePointer StorageBuffer %Block
                  %buf = OpVariable %ptr_sb StorageBuffer
                %int_0 = OpConstant %int 0
               %uint_1 = OpConstant %uint 1
                 %a_0 = OpConstant %uint 0
                 %a_1 = OpConstant %uint 1
                 %a_2 = OpConstant %uint 2
                 %a_3 = OpConstant %uint 3
                 %b_0 = OpConstant %uint 100
                 %b_1 = OpConstant %uint 101
                 %b_2 = OpConstant %uint 102
                 %b_3 = OpConstant %uint 103
                 %main = OpFunction %void None %fn
                %entry = OpLabel
                 %x = OpCompositeConstruct %vN %a_0 %a_1 %a_2 %a_3
                 %y = OpCompositeConstruct %vN %b_0 %b_1 %b_2 %b_3
                 %r = OpSubgroupShuffleUpINTEL %vN %x %y %uint_1
                 %p = OpAccessChain %ptr_sb_vN %buf %int_0
                      OpStore %p %r
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x0000001a, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x000015c0, 0x0006000a, 0x5f565053, 0x45544e49,
      0x75735f4c, 0x6f726762, 0x00737075, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
      0x00060010, 0x00000001, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000003, 0x00000000, 0x00000023, 0x00000000, 0x00030047,
      0x00000003, 0x00000002, 0x00040047, 0x00000002, 0x00000022, 0x00000000,
      0x00040047, 0x00000002, 0x00000021, 0x00000000, 0x00020013, 0x00000004,
      0x00030021, 0x00000005, 0x00000004, 0x00040015, 0x00000006, 0x00000020,
      0x00000001, 0x00040015, 0x00000007, 0x00000020, 0x00000000, 0x00040017,
      0x00000008, 0x00000007, 0x00000004, 0x00040020, 0x00000009, 0x0000000c,
      0x00000008, 0x0003001e, 0x00000003, 0x00000008, 0x00040020, 0x0000000a,
      0x0000000c, 0x00000003, 0x0004003b, 0x0000000a, 0x00000002, 0x0000000c,
      0x0004002b, 0x00000006, 0x0000000b, 0x00000000, 0x0004002b, 0x00000007,
      0x0000000c, 0x00000001, 0x0004002b, 0x00000007, 0x0000000d, 0x00000000,
      0x0004002b, 0x00000007, 0x0000000e, 0x00000001, 0x0004002b, 0x00000007,
      0x0000000f, 0x00000002, 0x0004002b, 0x00000007, 0x00000010, 0x00000003,
      0x0004002b, 0x00000007, 0x00000011, 0x00000064, 0x0004002b, 0x00000007,
      0x00000012, 0x00000065, 0x0004002b, 0x00000007, 0x00000013, 0x00000066,
      0x0004002b, 0x00000007, 0x00000014, 0x00000067, 0x00050036, 0x00000004,
      0x00000001, 0x00000000, 0x00000005, 0x000200f8, 0x00000015, 0x00070050,
      0x00000008, 0x00000016, 0x0000000d, 0x0000000e, 0x0000000f, 0x00000010,
      0x00070050, 0x00000008, 0x00000017, 0x00000011, 0x00000012, 0x00000013,
      0x00000014, 0x000615c5, 0x00000008, 0x00000018, 0x00000016, 0x00000017,
      0x0000000c, 0x00050041, 0x00000009, 0x00000019, 0x00000002, 0x0000000b,
      0x0003003e, 0x00000019, 0x00000018, 0x000100fd, 0x00010038,
   };
   spirv_caps.SubgroupShuffleINTEL = true;
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   EXPECT_TRUE(top_level_loops().empty());
   nir_intrinsic_instr *intrin =
      find_intrinsic(nir_intrinsic_shuffle_up_intel);
   ASSERT_NE(intrin, nullptr);
   expect_intel_shuffle(intrin, 4);
   EXPECT_EQ(find_intrinsic(nir_intrinsic_shuffle_up_intel, 1), nullptr);

   nir_lower_subgroups_options options = {};
   options.subgroup_size = 16;
   options.ballot_bit_size = 32;
   options.ballot_components = 1;
   options.lower_to_scalar = true;
   options.lower_vote_feq = true;
   options.lower_vote_ieq = true;
   options.lower_vote_bool_eq = true;
   options.lower_first_invocation_to_ballot = true;
   options.lower_read_first_invocation = true;
   options.lower_subgroup_masks = true;
   options.lower_relative_shuffle = true;
   options.lower_shuffle = true;
   options.lower_quad = true;
   options.lower_quad_broadcast_dynamic = true;
   options.lower_quad_vote = true;
   options.lower_elect = true;
   options.lower_rotate_to_shuffle = true;
   options.lower_rotate_clustered_to_shuffle = true;
   options.lower_inverse_ballot = true;
   options.lower_reduce = true;
   options.lower_boolean_reduce = true;
   options.lower_boolean_shuffle = true;
   bool progress = false;
   NIR_PASS(progress, shader, nir_lower_subgroups, &options);
   EXPECT_TRUE(progress);
   EXPECT_EQ(find_intrinsic(nir_intrinsic_shuffle_up_intel), nullptr);
   EXPECT_EQ(find_intrinsic(nir_intrinsic_shuffle_down_intel), nullptr);
   EXPECT_EQ(find_intrinsic(nir_intrinsic_shuffle), nullptr);
}

/* 函数以八分量为参数与返回值，返回 x * 2 + 1，主函数以 in[k] = k * 0.5 - 1
 * （k = 0..7）调用。长向量参数按分量逐个传：调用指令有 1 个返回值地址参数加
 * 8 个标量参数。按 Vulkan 运行时的次序内联（先降低局部变量的初值与 return，
 * 再内联、删去入口以外的函数），化简后写回 out[k] = in[k] * 2 + 1（见 expect_a）。
 */
TEST_F(LongVector, function_call_values)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %buf
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %Block 0 Offset 0
                      OpDecorate %Block Block
                      OpDecorate %buf DescriptorSet 0
                      OpDecorate %buf Binding 0
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
              %uint = OpTypeInt 32 0
             %float = OpTypeFloat 32
                %v8 = OpTypeVector %float 8
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8
             %fn_v8 = OpTypeFunction %v8 %v8
             %Block = OpTypeStruct %v8
            %ptr_sb = OpTypePointer StorageBuffer %Block
               %buf = OpVariable %ptr_sb StorageBuffer
             %int_0 = OpConstant %int 0
              %in_0 = OpConstant %float -1.0
              %in_1 = OpConstant %float -0.5
              %in_2 = OpConstant %float 0.0
              %in_3 = OpConstant %float 0.5
              %in_4 = OpConstant %float 1.0
              %in_5 = OpConstant %float 1.5
              %in_6 = OpConstant %float 2.0
              %in_7 = OpConstant %float 2.5
               %f_2 = OpConstant %float 2.0
               %f_1 = OpConstant %float 1.0
               %two = OpConstantComposite %v8 %f_2 %f_2 %f_2 %f_2 %f_2 %f_2 %f_2 %f_2
               %one = OpConstantComposite %v8 %f_1 %f_1 %f_1 %f_1 %f_1 %f_1 %f_1 %f_1
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %x = OpCompositeConstruct %v8 %in_0 %in_1 %in_2 %in_3 %in_4 %in_5 %in_6 %in_7
                 %r = OpFunctionCall %v8 %f %x
                 %p = OpAccessChain %ptr_sb_v8 %buf %int_0
                      OpStore %p %r
                      OpReturn
                      OpFunctionEnd
                 %f = OpFunction %v8 None %fn_v8
               %arg = OpFunctionParameter %v8
            %fentry = OpLabel
                 %m = OpFMul %v8 %arg %two
                 %s = OpFAdd %v8 %m %one
                      OpReturnValue %s
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000023, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0003000e, 0x00000000, 0x00000001,
      0x0006000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
      0x00060010, 0x00000001, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
      0x00050048, 0x00000003, 0x00000000, 0x00000023, 0x00000000, 0x00030047,
      0x00000003, 0x00000002, 0x00040047, 0x00000002, 0x00000022, 0x00000000,
      0x00040047, 0x00000002, 0x00000021, 0x00000000, 0x00020013, 0x00000004,
      0x00030021, 0x00000005, 0x00000004, 0x00040015, 0x00000006, 0x00000020,
      0x00000001, 0x00040015, 0x00000007, 0x00000020, 0x00000000, 0x00030016,
      0x00000008, 0x00000020, 0x00040017, 0x00000009, 0x00000008, 0x00000008,
      0x00040020, 0x0000000a, 0x0000000c, 0x00000009, 0x00040021, 0x0000000b,
      0x00000009, 0x00000009, 0x0003001e, 0x00000003, 0x00000009, 0x00040020,
      0x0000000c, 0x0000000c, 0x00000003, 0x0004003b, 0x0000000c, 0x00000002,
      0x0000000c, 0x0004002b, 0x00000006, 0x0000000d, 0x00000000, 0x0004002b,
      0x00000008, 0x0000000e, 0xbf800000, 0x0004002b, 0x00000008, 0x0000000f,
      0xbf000000, 0x0004002b, 0x00000008, 0x00000010, 0x00000000, 0x0004002b,
      0x00000008, 0x00000011, 0x3f000000, 0x0004002b, 0x00000008, 0x00000012,
      0x3f800000, 0x0004002b, 0x00000008, 0x00000013, 0x3fc00000, 0x0004002b,
      0x00000008, 0x00000014, 0x40000000, 0x0004002b, 0x00000008, 0x00000015,
      0x40200000, 0x0004002b, 0x00000008, 0x00000016, 0x40000000, 0x0004002b,
      0x00000008, 0x00000017, 0x3f800000, 0x000b002c, 0x00000009, 0x00000018,
      0x00000016, 0x00000016, 0x00000016, 0x00000016, 0x00000016, 0x00000016,
      0x00000016, 0x00000016, 0x000b002c, 0x00000009, 0x00000019, 0x00000017,
      0x00000017, 0x00000017, 0x00000017, 0x00000017, 0x00000017, 0x00000017,
      0x00000017, 0x00050036, 0x00000004, 0x00000001, 0x00000000, 0x00000005,
      0x000200f8, 0x0000001a, 0x000b0050, 0x00000009, 0x0000001b, 0x0000000e,
      0x0000000f, 0x00000010, 0x00000011, 0x00000012, 0x00000013, 0x00000014,
      0x00000015, 0x00050039, 0x00000009, 0x0000001c, 0x0000001d, 0x0000001b,
      0x00050041, 0x0000000a, 0x0000001e, 0x00000002, 0x0000000d, 0x0003003e,
      0x0000001e, 0x0000001c, 0x000100fd, 0x00010038, 0x00050036, 0x00000009,
      0x0000001d, 0x00000000, 0x0000000b, 0x00030037, 0x00000009, 0x0000001f,
      0x000200f8, 0x00000020, 0x00050085, 0x00000009, 0x00000021, 0x0000001f,
      0x00000018, 0x00050081, 0x00000009, 0x00000022, 0x00000021, 0x00000019,
      0x000200fe, 0x00000022, 0x00010038,
   };
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   nir_call_instr *call = NULL;
   nir_foreach_block(block, nir_shader_get_entrypoint(shader)) {
      nir_foreach_instr(instr, block) {
         if (instr->type == nir_instr_type_call)
            call = nir_instr_as_call(instr);
      }
   }
   ASSERT_NE(call, nullptr);
   EXPECT_EQ(call->num_params, 9u);

   NIR_PASS(_, shader, nir_lower_variable_initializers,
            nir_var_function_temp);
   NIR_PASS(_, shader, nir_lower_returns);
   NIR_PASS(_, shader, nir_inline_functions);
   nir_remove_non_entrypoints(shader);
   optimize();
   expect_stores(expect_a);
}

/* DebugPrintf 的参数是八分量 float 长向量（in[k] = k * 0.5 - 1，k = 0..7）。
 * 格式字符串只有一个参数，参数结构的这一项是 8 个元素的数组，尺寸 32 字节；
 * nir_lower_printf 按元素逐个写进 printf 缓冲：化简后缓冲上有 9 条写入，
 * 第 1 条是格式字符串的编号 1，其后 8 条依次是 8 个分量。
 */
TEST_F(LongVector, debug_printf_vec8)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpExtension "SPV_KHR_non_semantic_info"
               %dbg = OpExtInstImport "NonSemantic.DebugPrintf"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main"
                      OpExecutionMode %main LocalSize 1 1 1
               %fmt = OpString "%v8f"
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
             %float = OpTypeFloat 32
                %v8 = OpTypeVector %float 8
              %in_0 = OpConstant %float -1.0
              %in_1 = OpConstant %float -0.5
              %in_2 = OpConstant %float 0.0
              %in_3 = OpConstant %float 0.5
              %in_4 = OpConstant %float 1.0
              %in_5 = OpConstant %float 1.5
              %in_6 = OpConstant %float 2.0
              %in_7 = OpConstant %float 2.5
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %x = OpCompositeConstruct %v8 %in_0 %in_1 %in_2 %in_3 %in_4 %in_5 %in_6 %in_7
                 %r = OpExtInst %void %dbg 1 %fmt %x
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000013, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0008000a, 0x5f565053, 0x5f52484b,
      0x5f6e6f6e, 0x616d6573, 0x6369746e, 0x666e695f, 0x0000006f, 0x0008000b,
      0x00000001, 0x536e6f4e, 0x6e616d65, 0x2e636974, 0x75626544, 0x69725067,
      0x0066746e, 0x0003000e, 0x00000000, 0x00000001, 0x0005000f, 0x00000005,
      0x00000002, 0x6e69616d, 0x00000000, 0x00060010, 0x00000002, 0x00000011,
      0x00000001, 0x00000001, 0x00000001, 0x00040007, 0x00000003, 0x66387625,
      0x00000000, 0x00020013, 0x00000004, 0x00030021, 0x00000005, 0x00000004,
      0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006,
      0x00000008, 0x0004002b, 0x00000006, 0x00000008, 0xbf800000, 0x0004002b,
      0x00000006, 0x00000009, 0xbf000000, 0x0004002b, 0x00000006, 0x0000000a,
      0x00000000, 0x0004002b, 0x00000006, 0x0000000b, 0x3f000000, 0x0004002b,
      0x00000006, 0x0000000c, 0x3f800000, 0x0004002b, 0x00000006, 0x0000000d,
      0x3fc00000, 0x0004002b, 0x00000006, 0x0000000e, 0x40000000, 0x0004002b,
      0x00000006, 0x0000000f, 0x40200000, 0x00050036, 0x00000004, 0x00000002,
      0x00000000, 0x00000005, 0x000200f8, 0x00000010, 0x000b0050, 0x00000007,
      0x00000011, 0x00000008, 0x00000009, 0x0000000a, 0x0000000b, 0x0000000c,
      0x0000000d, 0x0000000e, 0x0000000f, 0x0007000c, 0x00000004, 0x00000012,
      0x00000001, 0x00000001, 0x00000003, 0x00000011, 0x000100fd, 0x00010038,
   };
   spirv_options.printf = true;
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   ASSERT_EQ(shader->printf_info_count, 1u);
   EXPECT_EQ(shader->printf_info[0].num_args, 1u);
   EXPECT_EQ(shader->printf_info[0].arg_sizes[0], 32u);

   nir_intrinsic_instr *pf = find_intrinsic(nir_intrinsic_printf);
   ASSERT_NE(pf, nullptr);
   nir_deref_instr *args = nir_src_as_deref(pf->src[0]);
   ASSERT_NE(args, nullptr);
   ASSERT_EQ(glsl_get_length(args->type), 1u);
   const glsl_type *field = glsl_get_struct_field(args->type, 0);
   ASSERT_TRUE(glsl_type_is_array(field));
   EXPECT_EQ(glsl_get_length(field), 8u);
   EXPECT_EQ(glsl_get_bit_size(glsl_get_array_element(field)), 32u);

   nir_lower_printf_options opts = {};
   opts.max_buffer_size = 1024;
   NIR_PASS(_, shader, nir_lower_printf, &opts);
   EXPECT_EQ(find_intrinsic(nir_intrinsic_printf), nullptr);
   optimize();

   std::vector<uint32_t> values;
   nir_foreach_block(block, nir_shader_get_entrypoint(shader)) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;
         nir_intrinsic_instr *intrin = nir_instr_as_intrinsic(instr);
         if (intrin->intrinsic != nir_intrinsic_store_deref)
            continue;
         nir_deref_instr *deref = nir_src_as_deref(intrin->src[0]);
         if (!nir_deref_mode_is(deref, nir_var_mem_global))
            continue;
         EXPECT_EQ(intrin->src[1].ssa->num_components, 1u);
         EXPECT_EQ(intrin->src[1].ssa->bit_size, 32u);
         EXPECT_TRUE(nir_src_is_const(intrin->src[1]));
         if (nir_src_is_const(intrin->src[1]))
            values.push_back(nir_src_as_uint(intrin->src[1]));
      }
   }
   ASSERT_EQ(values.size(), 9u);
   EXPECT_EQ(values[0], 1u);
   for (unsigned k = 0; k < 8; k++)
      EXPECT_EQ(values[k + 1], expect_a_in[k]) << "component " << k;
}

/* printf 缓冲上的一条写入。offset 是相对本条记录起点的字节偏移：记录起点
 * 是 4 字节的格式字符串编号，参数区从偏移 4 开始。
 */
struct printf_store {
   unsigned offset;
   unsigned bit_size;
   unsigned num_components;
   const nir_src *value;
};

/* 按指令次序收集 nir_lower_printf 写进 printf 缓冲的写入。写入地址是
 * deref_cast(deref_array(缓冲, 下标))，下标是记录起点（atomic 的结果，
 * 不是常量），或记录起点加一个常量，这个常量就是记录内的偏移。
 */
static std::vector<printf_store>
printf_buffer_stores(nir_shader *shader)
{
   std::vector<printf_store> out;
   nir_foreach_block(block, nir_shader_get_entrypoint(shader)) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;
         nir_intrinsic_instr *intrin = nir_instr_as_intrinsic(instr);
         if (intrin->intrinsic != nir_intrinsic_store_deref)
            continue;
         nir_deref_instr *deref = nir_src_as_deref(intrin->src[0]);
         if (!nir_deref_mode_is(deref, nir_var_mem_global))
            continue;
         nir_deref_instr *parent = nir_deref_instr_parent(deref);
         if (parent == NULL || parent->deref_type != nir_deref_type_array) {
            ADD_FAILURE() << "printf store address is not buffer[index]";
            continue;
         }
         unsigned offset = 0;
         nir_alu_instr *alu = nir_src_as_alu(parent->arr.index);
         if (alu != NULL && alu->op == nir_op_iadd) {
            bool found = false;
            for (unsigned s = 0; s < 2; s++) {
               if (nir_src_is_const(alu->src[s].src)) {
                  offset = nir_src_comp_as_uint(alu->src[s].src,
                                                alu->src[s].swizzle[0]);
                  found = true;
               }
            }
            EXPECT_TRUE(found) << "printf store offset is not constant";
         }
         out.push_back({offset, intrin->src[1].ssa->bit_size,
                        intrin->src[1].ssa->num_components, &intrin->src[1]});
      }
   }
   return out;
}

/* nir_lower_printf 用 atomic 加在缓冲头部计数器上的预留量：格式字符串
 * 编号 4 字节加对齐后的参数区。找不到时返回 -1。
 */
static int64_t
printf_reserved_size(nir_shader *shader)
{
   nir_foreach_block(block, nir_shader_get_entrypoint(shader)) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;
         nir_intrinsic_instr *intrin = nir_instr_as_intrinsic(instr);
         if (intrin->intrinsic == nir_intrinsic_deref_atomic &&
             nir_src_is_const(intrin->src[1]))
            return nir_src_as_uint(intrin->src[1]);
      }
   }
   return -1;
}

static void
expect_printf_scalar_store(const printf_store &s, unsigned offset,
                           unsigned bit_size, uint64_t value, unsigned index)
{
   EXPECT_EQ(s.offset, offset) << "store " << index;
   EXPECT_EQ(s.bit_size, bit_size) << "store " << index;
   EXPECT_EQ(s.num_components, 1u) << "store " << index;
   EXPECT_TRUE(nir_src_is_const(*s.value)) << "store " << index;
   if (nir_src_is_const(*s.value))
      EXPECT_EQ(nir_src_as_uint(*s.value), value) << "store " << index;
}

/* 参数布局的期望由脚本按"每个参数起点 4 字节对齐、数组元素紧排、三分量按
 * 四分量预留、布尔按 32 位"算出，与 u_printf_impl 的读法相同：每读完一个
 * 参数把读位置加 arg_sizes 再按 4 对齐，向量与数组参数的元素步长是
 * arg_sizes 除以分量数（三分量按四分量）。
 */

/* 八分量 8 位长向量后面跟一个 32 位标量（"%v8hhu %u"）。arg_sizes 为
 * {8, 4}；参数区内长向量各元素在 0～7，标量在 8；预留 4 + 12 = 16 字节。
 */
TEST_F(LongVector, debug_printf_u8vec8_then_scalar)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability Int8
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpExtension "SPV_KHR_non_semantic_info"
               %dbg = OpExtInstImport "NonSemantic.DebugPrintf"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main"
                      OpExecutionMode %main LocalSize 1 1 1
               %fmt = OpString "%v8hhu %u"
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
             %uchar = OpTypeInt 8 0
              %uint = OpTypeInt 32 0
                %v8 = OpTypeVector %uchar 8
              %in_0 = OpConstant %uchar 1
              %in_1 = OpConstant %uchar 2
              %in_2 = OpConstant %uchar 3
              %in_3 = OpConstant %uchar 4
              %in_4 = OpConstant %uchar 5
              %in_5 = OpConstant %uchar 6
              %in_6 = OpConstant %uchar 7
              %in_7 = OpConstant %uchar 8
              %tail = OpConstant %uint 0x12345678
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %x = OpCompositeConstruct %v8 %in_0 %in_1 %in_2 %in_3 %in_4 %in_5 %in_6 %in_7
                 %r = OpExtInst %void %dbg 1 %fmt %x %tail
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000015, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00000027, 0x00020011, 0x00001531, 0x0006000a,
      0x5f565053, 0x5f545845, 0x676e6f6c, 0x6365765f, 0x00726f74, 0x0008000a,
      0x5f565053, 0x5f52484b, 0x5f6e6f6e, 0x616d6573, 0x6369746e, 0x666e695f,
      0x0000006f, 0x0008000b, 0x00000001, 0x536e6f4e, 0x6e616d65, 0x2e636974,
      0x75626544, 0x69725067, 0x0066746e, 0x0003000e, 0x00000000, 0x00000001,
      0x0005000f, 0x00000005, 0x00000002, 0x6e69616d, 0x00000000, 0x00060010,
      0x00000002, 0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00050007,
      0x00000003, 0x68387625, 0x25207568, 0x00000075, 0x00020013, 0x00000004,
      0x00030021, 0x00000005, 0x00000004, 0x00040015, 0x00000006, 0x00000008,
      0x00000000, 0x00040015, 0x00000007, 0x00000020, 0x00000000, 0x00040017,
      0x00000008, 0x00000006, 0x00000008, 0x0004002b, 0x00000006, 0x00000009,
      0x00000001, 0x0004002b, 0x00000006, 0x0000000a, 0x00000002, 0x0004002b,
      0x00000006, 0x0000000b, 0x00000003, 0x0004002b, 0x00000006, 0x0000000c,
      0x00000004, 0x0004002b, 0x00000006, 0x0000000d, 0x00000005, 0x0004002b,
      0x00000006, 0x0000000e, 0x00000006, 0x0004002b, 0x00000006, 0x0000000f,
      0x00000007, 0x0004002b, 0x00000006, 0x00000010, 0x00000008, 0x0004002b,
      0x00000007, 0x00000011, 0x12345678, 0x00050036, 0x00000004, 0x00000002,
      0x00000000, 0x00000005, 0x000200f8, 0x00000012, 0x000b0050, 0x00000008,
      0x00000013, 0x00000009, 0x0000000a, 0x0000000b, 0x0000000c, 0x0000000d,
      0x0000000e, 0x0000000f, 0x00000010, 0x0008000c, 0x00000004, 0x00000014,
      0x00000001, 0x00000001, 0x00000003, 0x00000013, 0x00000011, 0x000100fd,
      0x00010038,
   };
   spirv_options.printf = true;
   spirv_caps.Int8 = true;
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   ASSERT_EQ(shader->printf_info_count, 1u);
   const u_printf_info *info = &shader->printf_info[0];
   ASSERT_EQ(info->num_args, 2u);
   EXPECT_EQ(info->arg_sizes[0], 8u);
   EXPECT_EQ(info->arg_sizes[1], 4u);

   nir_lower_printf_options opts = {};
   opts.max_buffer_size = 1024;
   NIR_PASS(_, shader, nir_lower_printf, &opts);
   EXPECT_EQ(find_intrinsic(nir_intrinsic_printf), nullptr);
   optimize();

   EXPECT_EQ(printf_reserved_size(shader), 16);
   std::vector<printf_store> stores = printf_buffer_stores(shader);
   ASSERT_EQ(stores.size(), 10u);
   expect_printf_scalar_store(stores[0], 0, 32, 1, 0);
   for (unsigned e = 0; e < 8; e++)
      expect_printf_scalar_store(stores[1 + e], 4 + e, 8, e + 1, 1 + e);
   expect_printf_scalar_store(stores[9], 4 + 8, 32, 0x12345678, 9);
}

/* 五分量 16 位长向量后面跟一个 32 位标量（"%v5hu %u"）。arg_sizes 为
 * {10, 4}；参数区内长向量各元素在 0、2、4、6、8，标量在 12（10 按 4
 * 对齐）；预留 4 + 16 = 20 字节。
 */
TEST_F(LongVector, debug_printf_u16vec5_then_scalar)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability Int16
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpExtension "SPV_KHR_non_semantic_info"
               %dbg = OpExtInstImport "NonSemantic.DebugPrintf"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main"
                      OpExecutionMode %main LocalSize 1 1 1
               %fmt = OpString "%v5hu %u"
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
            %ushort = OpTypeInt 16 0
              %uint = OpTypeInt 32 0
                %v5 = OpTypeVector %ushort 5
              %in_0 = OpConstant %ushort 0x1001
              %in_1 = OpConstant %ushort 0x1002
              %in_2 = OpConstant %ushort 0x1003
              %in_3 = OpConstant %ushort 0x1004
              %in_4 = OpConstant %ushort 0x1005
              %tail = OpConstant %uint 0x12345678
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %x = OpCompositeConstruct %v5 %in_0 %in_1 %in_2 %in_3 %in_4
                 %r = OpExtInst %void %dbg 1 %fmt %x %tail
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000012, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00000016, 0x00020011, 0x00001531, 0x0006000a,
      0x5f565053, 0x5f545845, 0x676e6f6c, 0x6365765f, 0x00726f74, 0x0008000a,
      0x5f565053, 0x5f52484b, 0x5f6e6f6e, 0x616d6573, 0x6369746e, 0x666e695f,
      0x0000006f, 0x0008000b, 0x00000001, 0x536e6f4e, 0x6e616d65, 0x2e636974,
      0x75626544, 0x69725067, 0x0066746e, 0x0003000e, 0x00000000, 0x00000001,
      0x0005000f, 0x00000005, 0x00000002, 0x6e69616d, 0x00000000, 0x00060010,
      0x00000002, 0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00050007,
      0x00000003, 0x68357625, 0x75252075, 0x00000000, 0x00020013, 0x00000004,
      0x00030021, 0x00000005, 0x00000004, 0x00040015, 0x00000006, 0x00000010,
      0x00000000, 0x00040015, 0x00000007, 0x00000020, 0x00000000, 0x00040017,
      0x00000008, 0x00000006, 0x00000005, 0x0004002b, 0x00000006, 0x00000009,
      0x00001001, 0x0004002b, 0x00000006, 0x0000000a, 0x00001002, 0x0004002b,
      0x00000006, 0x0000000b, 0x00001003, 0x0004002b, 0x00000006, 0x0000000c,
      0x00001004, 0x0004002b, 0x00000006, 0x0000000d, 0x00001005, 0x0004002b,
      0x00000007, 0x0000000e, 0x12345678, 0x00050036, 0x00000004, 0x00000002,
      0x00000000, 0x00000005, 0x000200f8, 0x0000000f, 0x00080050, 0x00000008,
      0x00000010, 0x00000009, 0x0000000a, 0x0000000b, 0x0000000c, 0x0000000d,
      0x0008000c, 0x00000004, 0x00000011, 0x00000001, 0x00000001, 0x00000003,
      0x00000010, 0x0000000e, 0x000100fd, 0x00010038,
   };
   spirv_options.printf = true;
   spirv_caps.Int16 = true;
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   ASSERT_EQ(shader->printf_info_count, 1u);
   const u_printf_info *info = &shader->printf_info[0];
   ASSERT_EQ(info->num_args, 2u);
   EXPECT_EQ(info->arg_sizes[0], 10u);
   EXPECT_EQ(info->arg_sizes[1], 4u);

   nir_lower_printf_options opts = {};
   opts.max_buffer_size = 1024;
   NIR_PASS(_, shader, nir_lower_printf, &opts);
   EXPECT_EQ(find_intrinsic(nir_intrinsic_printf), nullptr);
   optimize();

   EXPECT_EQ(printf_reserved_size(shader), 20);
   std::vector<printf_store> stores = printf_buffer_stores(shader);
   ASSERT_EQ(stores.size(), 7u);
   expect_printf_scalar_store(stores[0], 0, 32, 1, 0);
   for (unsigned e = 0; e < 5; e++)
      expect_printf_scalar_store(stores[1 + e], 4 + 2 * e, 16, 0x1001 + e,
                                 1 + e);
   expect_printf_scalar_store(stores[6], 4 + 12, 32, 0x12345678, 6);
}

/* 三分量 32 位普通向量（"%v3u"）。u_printf_impl 按四分量的步长读 vec3，
 * arg_sizes 为 {16}；三个分量一次写在参数区偏移 0，预留 4 + 16 = 20 字节。
 */
TEST_F(LongVector, debug_printf_uvec3_padded)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpExtension "SPV_KHR_non_semantic_info"
               %dbg = OpExtInstImport "NonSemantic.DebugPrintf"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main"
                      OpExecutionMode %main LocalSize 1 1 1
               %fmt = OpString "%v3u"
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
              %uint = OpTypeInt 32 0
                %v3 = OpTypeVector %uint 3
              %in_0 = OpConstant %uint 11
              %in_1 = OpConstant %uint 22
              %in_2 = OpConstant %uint 33
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %x = OpCompositeConstruct %v3 %in_0 %in_1 %in_2
                 %r = OpExtInst %void %dbg 1 %fmt %x
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x0000000e, 0x00000000, 0x00020011,
      0x00000001, 0x0008000a, 0x5f565053, 0x5f52484b, 0x5f6e6f6e, 0x616d6573,
      0x6369746e, 0x666e695f, 0x0000006f, 0x0008000b, 0x00000001, 0x536e6f4e,
      0x6e616d65, 0x2e636974, 0x75626544, 0x69725067, 0x0066746e, 0x0003000e,
      0x00000000, 0x00000001, 0x0005000f, 0x00000005, 0x00000002, 0x6e69616d,
      0x00000000, 0x00060010, 0x00000002, 0x00000011, 0x00000001, 0x00000001,
      0x00000001, 0x00040007, 0x00000003, 0x75337625, 0x00000000, 0x00020013,
      0x00000004, 0x00030021, 0x00000005, 0x00000004, 0x00040015, 0x00000006,
      0x00000020, 0x00000000, 0x00040017, 0x00000007, 0x00000006, 0x00000003,
      0x0004002b, 0x00000006, 0x00000008, 0x0000000b, 0x0004002b, 0x00000006,
      0x00000009, 0x00000016, 0x0004002b, 0x00000006, 0x0000000a, 0x00000021,
      0x00050036, 0x00000004, 0x00000002, 0x00000000, 0x00000005, 0x000200f8,
      0x0000000b, 0x00060050, 0x00000007, 0x0000000c, 0x00000008, 0x00000009,
      0x0000000a, 0x0007000c, 0x00000004, 0x0000000d, 0x00000001, 0x00000001,
      0x00000003, 0x0000000c, 0x000100fd, 0x00010038,
   };
   spirv_options.printf = true;
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   ASSERT_EQ(shader->printf_info_count, 1u);
   const u_printf_info *info = &shader->printf_info[0];
   ASSERT_EQ(info->num_args, 1u);
   EXPECT_EQ(info->arg_sizes[0], 16u);

   nir_lower_printf_options opts = {};
   opts.max_buffer_size = 1024;
   NIR_PASS(_, shader, nir_lower_printf, &opts);
   EXPECT_EQ(find_intrinsic(nir_intrinsic_printf), nullptr);
   optimize();

   EXPECT_EQ(printf_reserved_size(shader), 20);
   std::vector<printf_store> stores = printf_buffer_stores(shader);
   ASSERT_EQ(stores.size(), 2u);
   expect_printf_scalar_store(stores[0], 0, 32, 1, 0);
   EXPECT_EQ(stores[1].offset, 4u);
   EXPECT_EQ(stores[1].bit_size, 32u);
   ASSERT_EQ(stores[1].num_components, 3u);
   ASSERT_TRUE(nir_src_is_const(*stores[1].value));
   static const uint64_t expect_v3[3] = { 11, 22, 33 };
   for (unsigned c = 0; c < 3; c++)
      EXPECT_EQ(nir_src_comp_as_uint(*stores[1].value, c), expect_v3[c])
         << "component " << c;
}

/* 布尔标量后面跟一个 32 位标量（"%u %u"）。参数结构里布尔参数是布尔字段，
 * 写进缓冲时扩成 32 位整数 1：arg_sizes 为 {4, 4}；参数区内布尔在 0、
 * 标量在 4；预留 4 + 8 = 12 字节。
 */
TEST_F(LongVector, debug_printf_bool_widened)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpExtension "SPV_KHR_non_semantic_info"
               %dbg = OpExtInstImport "NonSemantic.DebugPrintf"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main"
                      OpExecutionMode %main LocalSize 1 1 1
               %fmt = OpString "%u %u"
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
              %bool = OpTypeBool
              %uint = OpTypeInt 32 0
              %true = OpConstantTrue %bool
              %tail = OpConstant %uint 0x12345678
              %main = OpFunction %void None %fn
             %entry = OpLabel
                 %r = OpExtInst %void %dbg 1 %fmt %true %tail
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x0000000c, 0x00000000, 0x00020011,
      0x00000001, 0x0008000a, 0x5f565053, 0x5f52484b, 0x5f6e6f6e, 0x616d6573,
      0x6369746e, 0x666e695f, 0x0000006f, 0x0008000b, 0x00000001, 0x536e6f4e,
      0x6e616d65, 0x2e636974, 0x75626544, 0x69725067, 0x0066746e, 0x0003000e,
      0x00000000, 0x00000001, 0x0005000f, 0x00000005, 0x00000002, 0x6e69616d,
      0x00000000, 0x00060010, 0x00000002, 0x00000011, 0x00000001, 0x00000001,
      0x00000001, 0x00040007, 0x00000003, 0x25207525, 0x00000075, 0x00020013,
      0x00000004, 0x00030021, 0x00000005, 0x00000004, 0x00020014, 0x00000006,
      0x00040015, 0x00000007, 0x00000020, 0x00000000, 0x00030029, 0x00000006,
      0x00000008, 0x0004002b, 0x00000007, 0x00000009, 0x12345678, 0x00050036,
      0x00000004, 0x00000002, 0x00000000, 0x00000005, 0x000200f8, 0x0000000a,
      0x0008000c, 0x00000004, 0x0000000b, 0x00000001, 0x00000001, 0x00000003,
      0x00000008, 0x00000009, 0x000100fd, 0x00010038,
   };
   spirv_options.printf = true;
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   ASSERT_EQ(shader->printf_info_count, 1u);
   const u_printf_info *info = &shader->printf_info[0];
   ASSERT_EQ(info->num_args, 2u);
   EXPECT_EQ(info->arg_sizes[0], 4u);
   EXPECT_EQ(info->arg_sizes[1], 4u);

   nir_lower_printf_options opts = {};
   opts.max_buffer_size = 1024;
   NIR_PASS(_, shader, nir_lower_printf, &opts);
   EXPECT_EQ(find_intrinsic(nir_intrinsic_printf), nullptr);
   optimize();

   EXPECT_EQ(printf_reserved_size(shader), 12);
   std::vector<printf_store> stores = printf_buffer_stores(shader);
   ASSERT_EQ(stores.size(), 3u);
   expect_printf_scalar_store(stores[0], 0, 32, 1, 0);
   expect_printf_scalar_store(stores[1], 4 + 0, 32, 1, 1);
   expect_printf_scalar_store(stores[2], 4 + 4, 32, 0x12345678, 2);
}

/* 从成员带 NonWritable 的存储缓冲读出八分量长向量，带 Volatile 写进另一个
 * 存储缓冲。前端把长向量的写回生成整体的 copy_deref：目的地的访问限定是
 * ACCESS_VOLATILE，源是局部变量，访问限定为 0；读出同样是整体的
 * copy_deref，源的访问限定含 ACCESS_NON_WRITEABLE。nir_split_var_copies
 * 与 nir_lower_var_copies 之后，每条拆出的 store_deref 带目的地的访问限定：
 * 写进存储缓冲的 8 条都含 ACCESS_VOLATILE，写进局部变量的都不含
 * ACCESS_NON_WRITEABLE；从存储缓冲读出的 load_deref 含 ACCESS_NON_WRITEABLE。
 */
TEST_F(LongVector, volatile_store_access)
{
   /*
    ; Extra arguments for spirv-as --target-env vulkan1.3

                      OpCapability Shader
                      OpCapability LongVectorEXT
                      OpExtension "SPV_EXT_long_vector"
                      OpMemoryModel Logical GLSL450
                      OpEntryPoint GLCompute %main "main" %src %dst
                      OpExecutionMode %main LocalSize 1 1 1
                      OpMemberDecorate %SrcBlock 0 Offset 0
                      OpMemberDecorate %SrcBlock 0 NonWritable
                      OpDecorate %SrcBlock Block
                      OpMemberDecorate %DstBlock 0 Offset 0
                      OpDecorate %DstBlock Block
                      OpDecorate %src DescriptorSet 0
                      OpDecorate %src Binding 0
                      OpDecorate %dst DescriptorSet 0
                      OpDecorate %dst Binding 1
              %void = OpTypeVoid
                %fn = OpTypeFunction %void
               %int = OpTypeInt 32 1
             %float = OpTypeFloat 32
                %v8 = OpTypeVector %float 8
         %ptr_sb_v8 = OpTypePointer StorageBuffer %v8
          %SrcBlock = OpTypeStruct %v8
          %DstBlock = OpTypeStruct %v8
           %ptr_src = OpTypePointer StorageBuffer %SrcBlock
           %ptr_dst = OpTypePointer StorageBuffer %DstBlock
               %src = OpVariable %ptr_src StorageBuffer
               %dst = OpVariable %ptr_dst StorageBuffer
             %int_0 = OpConstant %int 0
              %main = OpFunction %void None %fn
             %entry = OpLabel
                %ps = OpAccessChain %ptr_sb_v8 %src %int_0
                %pd = OpAccessChain %ptr_sb_v8 %dst %int_0
                 %x = OpLoad %v8 %ps
                      OpStore %pd %x Volatile
                      OpReturn
                      OpFunctionEnd
    */
   static const uint32_t words[] = {
      0x07230203, 0x00010600, 0x00070000, 0x00000013, 0x00000000, 0x00020011,
      0x00000001, 0x00020011, 0x00001531, 0x0006000a, 0x5f565053, 0x5f545845,
      0x676e6f6c, 0x6365765f, 0x00726f74, 0x0003000e, 0x00000000, 0x00000001,
      0x0007000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
      0x00000003, 0x00060010, 0x00000001, 0x00000011, 0x00000001, 0x00000001,
      0x00000001, 0x00050048, 0x00000004, 0x00000000, 0x00000023, 0x00000000,
      0x00040048, 0x00000004, 0x00000000, 0x00000018, 0x00030047, 0x00000004,
      0x00000002, 0x00050048, 0x00000005, 0x00000000, 0x00000023, 0x00000000,
      0x00030047, 0x00000005, 0x00000002, 0x00040047, 0x00000002, 0x00000022,
      0x00000000, 0x00040047, 0x00000002, 0x00000021, 0x00000000, 0x00040047,
      0x00000003, 0x00000022, 0x00000000, 0x00040047, 0x00000003, 0x00000021,
      0x00000001, 0x00020013, 0x00000006, 0x00030021, 0x00000007, 0x00000006,
      0x00040015, 0x00000008, 0x00000020, 0x00000001, 0x00030016, 0x00000009,
      0x00000020, 0x00040017, 0x0000000a, 0x00000009, 0x00000008, 0x00040020,
      0x0000000b, 0x0000000c, 0x0000000a, 0x0003001e, 0x00000004, 0x0000000a,
      0x0003001e, 0x00000005, 0x0000000a, 0x00040020, 0x0000000c, 0x0000000c,
      0x00000004, 0x00040020, 0x0000000d, 0x0000000c, 0x00000005, 0x0004003b,
      0x0000000c, 0x00000002, 0x0000000c, 0x0004003b, 0x0000000d, 0x00000003,
      0x0000000c, 0x0004002b, 0x00000008, 0x0000000e, 0x00000000, 0x00050036,
      0x00000006, 0x00000001, 0x00000000, 0x00000007, 0x000200f8, 0x0000000f,
      0x00050041, 0x0000000b, 0x00000010, 0x00000002, 0x0000000e, 0x00050041,
      0x0000000b, 0x00000011, 0x00000003, 0x0000000e, 0x0004003d, 0x0000000a,
      0x00000012, 0x00000010, 0x0004003e, 0x00000011, 0x00000012, 0x00000001,
      0x000100fd, 0x00010038,
   };
   get_nir(sizeof(words) / sizeof(words[0]), words);
   ASSERT_NE(shader, nullptr) << errors;

   unsigned volatile_copies = 0;
   nir_foreach_block(block, nir_shader_get_entrypoint(shader)) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;
         nir_intrinsic_instr *intrin = nir_instr_as_intrinsic(instr);
         if (intrin->intrinsic != nir_intrinsic_copy_deref)
            continue;
         nir_deref_instr *dst = nir_src_as_deref(intrin->src[0]);
         if (!nir_deref_mode_is(dst, nir_var_mem_ssbo))
            continue;
         EXPECT_TRUE(nir_intrinsic_dst_access(intrin) & ACCESS_VOLATILE);
         EXPECT_EQ(nir_intrinsic_src_access(intrin), 0u);
         volatile_copies++;
      }
   }
   EXPECT_EQ(volatile_copies, 1u);

   NIR_PASS(_, shader, nir_split_var_copies);
   NIR_PASS(_, shader, nir_lower_var_copies);
   EXPECT_EQ(find_intrinsic(nir_intrinsic_copy_deref), nullptr);

   unsigned ssbo_stores = 0, temp_stores = 0, ssbo_loads = 0;
   nir_foreach_block(block, nir_shader_get_entrypoint(shader)) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;
         nir_intrinsic_instr *intrin = nir_instr_as_intrinsic(instr);
         if (intrin->intrinsic == nir_intrinsic_store_deref) {
            nir_deref_instr *deref = nir_src_as_deref(intrin->src[0]);
            enum gl_access_qualifier access = nir_intrinsic_access(intrin);
            if (nir_deref_mode_is(deref, nir_var_mem_ssbo)) {
               EXPECT_TRUE(access & ACCESS_VOLATILE) << "ssbo store " << ssbo_stores;
               EXPECT_FALSE(access & ACCESS_NON_WRITEABLE);
               ssbo_stores++;
            } else if (nir_deref_mode_is(deref, nir_var_function_temp)) {
               EXPECT_FALSE(access & ACCESS_NON_WRITEABLE) << "temp store " << temp_stores;
               temp_stores++;
            }
         } else if (intrin->intrinsic == nir_intrinsic_load_deref) {
            nir_deref_instr *deref = nir_src_as_deref(intrin->src[0]);
            if (nir_deref_mode_is(deref, nir_var_mem_ssbo)) {
               enum gl_access_qualifier access = nir_intrinsic_access(intrin);
               EXPECT_TRUE(access & ACCESS_NON_WRITEABLE) << "ssbo load " << ssbo_loads;
               EXPECT_FALSE(access & ACCESS_VOLATILE);
               ssbo_loads++;
            }
         }
      }
   }
   EXPECT_EQ(ssbo_stores, 8u);
   EXPECT_EQ(temp_stores, 8u);
   EXPECT_EQ(ssbo_loads, 8u);
}
