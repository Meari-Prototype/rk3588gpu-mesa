/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 开发板存下的全部 35 个 Godot SPIR-V 的清单，
 * 与开发板实测的 Godot SPIR-V 一一对应。 */
// 文档：VK-RAST-CLIP
#pragma once

#include "godot_034ee823_spv.h"
#include "godot_084b938b_spv.h"
#include "godot_0ccfd6f7_spv.h"
#include "godot_102cd42b_spv.h"
#include "godot_2036b37d_spv.h"
#include "godot_24834608_spv.h"
#include "godot_29ec828a_spv.h"
#include "godot_389d58ea_spv.h"
#include "godot_3d033c05_spv.h"
#include "godot_42442891_spv.h"
#include "godot_45e4442f_spv.h"
#include "godot_4a96649c_spv.h"
#include "godot_54f978b3_spv.h"
#include "godot_5c59be94_spv.h"
#include "godot_5e61d1d1_spv.h"
#include "godot_5f51de2d_spv.h"
#include "godot_7764459a_spv.h"
#include "godot_7d2875d8_spv.h"
#include "godot_7f0e0bb5_spv.h"
#include "godot_8104a0fc_spv.h"
#include "godot_9e1b6f26_spv.h"
#include "godot_a1bc07de_spv.h"
#include "godot_a92d7c7c_spv.h"
#include "godot_ad01e31f_spv.h"
#include "godot_b58c3801_spv.h"
#include "godot_b9eafb74_spv.h"
#include "godot_c238f7b5_spv.h"
#include "godot_cae7ae56_spv.h"
#include "godot_d0b0af01_spv.h"
#include "godot_d7771a74_spv.h"
#include "godot_dc6e51bf_spv.h"
#include "godot_dccc63bc_spv.h"
#include "godot_ecc1031f_spv.h"
#include "godot_ee80a930_spv.h"
#include "godot_fe824f6a_spv.h"

static const struct godot_spv_entry {
   const char *blake3;
   const char *stage;
   const uint32_t *words;
   unsigned word_count;
} godot_spv_entries[] = {
   {"0x034ee823b831ba06237959f9faedff4297cf57a0c63e788263d58434232b6ddb", "comp", godot_034ee823_spv, GODOT_034EE823_SPV_WORDS},
   {"0x084b938b38183921f6e357e6c1c0e77ec71a9185e7ed80dabdff9ce04a7f7932", "comp", godot_084b938b_spv, GODOT_084B938B_SPV_WORDS},
   {"0x0ccfd6f751d1678354eb3736b1e53a22b6a9388eb2451702c80e5fef779e1597", "comp", godot_0ccfd6f7_spv, GODOT_0CCFD6F7_SPV_WORDS},
   {"0x102cd42b2ff96e305190ff986f05ef464c744d300b78ea18e635cd2efe03901e", "comp", godot_102cd42b_spv, GODOT_102CD42B_SPV_WORDS},
   {"0x2036b37d9c769713c1d56d9a1cda908cd2ced2961f6c3081890af437e2dd40c2", "comp", godot_2036b37d_spv, GODOT_2036B37D_SPV_WORDS},
   {"0x248346086983354d27950a9427b906d8997f9182875a24a8bb14387357d84e3d", "comp", godot_24834608_spv, GODOT_24834608_SPV_WORDS},
   {"0x29ec828ae8a2c35fe9d23d4b51705defa916184b88a79f60001f14d0141b8b29", "comp", godot_29ec828a_spv, GODOT_29EC828A_SPV_WORDS},
   {"0x389d58ea4a681494c5795b71db6b6cba45cbcf528958756ae49c6e5d36d8b070", "comp", godot_389d58ea_spv, GODOT_389D58EA_SPV_WORDS},
   {"0x3d033c05eb06e0b21d7c54f99fb95166c74554e1665f20b9f59f3db8694a7921", "comp", godot_3d033c05_spv, GODOT_3D033C05_SPV_WORDS},
   {"0x424428911b1285554fa23c5f6526c988578be54e93bcfeb9bfefa445b7eafee8", "comp", godot_42442891_spv, GODOT_42442891_SPV_WORDS},
   {"0x45e4442f2d3fbd09910910ec771456918ba58bb7b3dabd4215fb1c73abf4ea6f", "comp", godot_45e4442f_spv, GODOT_45E4442F_SPV_WORDS},
   {"0x4a96649c8fa9656e830581a816fce0fbc60ca024019dbb039f95cb85b93864fd", "comp", godot_4a96649c_spv, GODOT_4A96649C_SPV_WORDS},
   {"0x54f978b3a374519df48218ad44e50e37d0ae0c43131b93f85923980ba69a4eb9", "comp", godot_54f978b3_spv, GODOT_54F978B3_SPV_WORDS},
   {"0x5c59be94dbd162f35844fad0932f35566efe8f93676262364e725fa750938cfb", "comp", godot_5c59be94_spv, GODOT_5C59BE94_SPV_WORDS},
   {"0x5e61d1d191b856052fcf68a11461ffb869acb9778037f5d908a6cd0704a733b7", "comp", godot_5e61d1d1_spv, GODOT_5E61D1D1_SPV_WORDS},
   {"0x5f51de2d1cd35b0bc887a9c0d474c06cd0bb222456c1c9e2a4744a4b8fde021f", "comp", godot_5f51de2d_spv, GODOT_5F51DE2D_SPV_WORDS},
   {"0x7764459a90e55af510f411b129e80a1a25e0278cb099e9c903282a72e7748cef", "comp", godot_7764459a_spv, GODOT_7764459A_SPV_WORDS},
   {"0x7d2875d8a3ee96fbe66aa09ade67aaf2f75960c1a75e9fe1cbdf598f0cf5c5df", "comp", godot_7d2875d8_spv, GODOT_7D2875D8_SPV_WORDS},
   {"0x7f0e0bb5e2d288109cf38c14e270710d7d2cc34737c4c27826c62d839eb851dd", "comp", godot_7f0e0bb5_spv, GODOT_7F0E0BB5_SPV_WORDS},
   {"0x8104a0fcd8cc91501a1e62b2672504ff5b7517f8590aea9e5dd7d79d8ed94b06", "comp", godot_8104a0fc_spv, GODOT_8104A0FC_SPV_WORDS},
   {"0x9e1b6f26b2c307b7aa60a0b37e3dea81540fe6ec30cb1a5b7038d54b19a4925b", "frag", godot_9e1b6f26_spv, GODOT_9E1B6F26_SPV_WORDS},
   {"0xa1bc07de5fec2febeb7e473ff11b9483daf3c215a9bf75beca21cba0706e2f4b", "comp", godot_a1bc07de_spv, GODOT_A1BC07DE_SPV_WORDS},
   {"0xa92d7c7c380a8d51a14a470d8fa909c11da29f439a5ecf60a1c196cdf234c3bd", "comp", godot_a92d7c7c_spv, GODOT_A92D7C7C_SPV_WORDS},
   {"0xad01e31f835f7180c781837406cbc53c1aaa5a52f25ee822b93da6e8bbce1a33", "comp", godot_ad01e31f_spv, GODOT_AD01E31F_SPV_WORDS},
   {"0xb58c3801bdf0c3f4c6ca968df3657a2088e54baa0b2a5d6d349340bf94dda607", "comp", godot_b58c3801_spv, GODOT_B58C3801_SPV_WORDS},
   {"0xb9eafb74043caf53c167b74d9df5062972d106373636b119c9a0f646dac3b2c1", "comp", godot_b9eafb74_spv, GODOT_B9EAFB74_SPV_WORDS},
   {"0xc238f7b5c19850727a8ccd99f7218432393fbd96cc47277a8452b0f9aea2b940", "comp", godot_c238f7b5_spv, GODOT_C238F7B5_SPV_WORDS},
   {"0xcae7ae56be90a1f50d5b920302a58ed1a040da6b03c62f20056871d70090f309", "vert", godot_cae7ae56_spv, GODOT_CAE7AE56_SPV_WORDS},
   {"0xd0b0af01df0542a7f2545b829bde1d047a377132391bfc13f431c2a5bfcee2e6", "comp", godot_d0b0af01_spv, GODOT_D0B0AF01_SPV_WORDS},
   {"0xd7771a74a2c32f64893df1c065fd56b5c757774351ee209fa67b08b1e5bc544d", "comp", godot_d7771a74_spv, GODOT_D7771A74_SPV_WORDS},
   {"0xdc6e51bfa322fa021cca84c52d06e289dd141b421b08a6344b8905ec53f5efd2", "comp", godot_dc6e51bf_spv, GODOT_DC6E51BF_SPV_WORDS},
   {"0xdccc63bca7d3cd8a8007350245014ab8d9edc77e810851663b11138993439c0a", "comp", godot_dccc63bc_spv, GODOT_DCCC63BC_SPV_WORDS},
   {"0xecc1031f89a71cbe0b16537f6c894c1997d975fda90f6f9d52fe3be5545d2e19", "comp", godot_ecc1031f_spv, GODOT_ECC1031F_SPV_WORDS},
   {"0xee80a9306e397d708e66ec3066a9c60384b6d8c1c12bc839190e4cdb99d9aebe", "comp", godot_ee80a930_spv, GODOT_EE80A930_SPV_WORDS},
   {"0xfe824f6a32e7f6d6910357974e2b4a64730413b899323a25e15a6e72684169f2", "comp", godot_fe824f6a_spv, GODOT_FE824F6A_SPV_WORDS},
};
