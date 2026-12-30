// SPDX-License-Identifier: GPL-3.0-or-later
// Vulkan compute block-linear -> linear texture deswizzle for GPU-placed pools (vka_deswz.comp).
// Included from vka_tex.c (g_tmu held on the replay thread).
// Large block-linear textures (>= 64 KiB) whose storage already lives in a placed Vulkan buffer
// (vka_addr) are deswizzled on the GPU directly into staging memory and copied into the VkImage,
// avoiding CPU memory bandwidth and cache thrashing. Tiny tail mips (< 4 KiB or width not a
// multiple of 4 bytes), sparse/unplaced pools, linear/video textures, and small textures stay on
// the ARM64 NEON CPU path. Gated by DM_VK_GPU_DESWZ (live, default 1).

// Compiled from dm/gfx/vk_android/vka_deswz.comp with:
//   glslangValidator -V --target-env vulkan1.1 -Os -g0 --vn deswz_spv -o deswz.tmp dm/gfx/vk_android/vka_deswz.comp
static const uint32_t deswz_spv[] = {
	0x07230203,0x00010300,0x0008000b,0x0000015c,0x00000000,0x00020011,0x00000001,0x0006000b,
	0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,0x00000000,0x00000001,
	0x0006000f,0x00000005,0x00000004,0x6e69616d,0x00000000,0x0000000b,0x00060010,0x00000004,
	0x00000011,0x00000040,0x00000001,0x00000001,0x00040047,0x0000000b,0x0000000b,0x0000001c,
	0x00030047,0x00000021,0x00000002,0x00050048,0x00000021,0x00000000,0x00000023,0x00000000,
	0x00050048,0x00000021,0x00000001,0x00000023,0x00000004,0x00050048,0x00000021,0x00000002,
	0x00000023,0x00000008,0x00050048,0x00000021,0x00000003,0x00000023,0x0000000c,0x00050048,
	0x00000021,0x00000004,0x00000023,0x00000010,0x00050048,0x00000021,0x00000005,0x00000023,
	0x00000014,0x00050048,0x00000021,0x00000006,0x00000023,0x00000018,0x00050048,0x00000021,
	0x00000007,0x00000023,0x0000001c,0x00050048,0x00000021,0x00000008,0x00000023,0x00000020,
	0x00050048,0x00000021,0x00000009,0x00000023,0x00000024,0x00050048,0x00000021,0x0000000a,
	0x00000023,0x00000028,0x00050048,0x00000021,0x0000000b,0x00000023,0x0000002c,0x00040047,
	0x000000ff,0x00000006,0x00000004,0x00030047,0x00000100,0x00000002,0x00040048,0x00000100,
	0x00000000,0x00000019,0x00050048,0x00000100,0x00000000,0x00000023,0x00000000,0x00030047,
	0x00000102,0x00000019,0x00040047,0x00000102,0x00000021,0x00000001,0x00040047,0x00000102,
	0x00000022,0x00000000,0x00040047,0x00000104,0x00000006,0x00000004,0x00030047,0x00000105,
	0x00000002,0x00040048,0x00000105,0x00000000,0x00000018,0x00050048,0x00000105,0x00000000,
	0x00000023,0x00000000,0x00030047,0x00000107,0x00000018,0x00040047,0x00000107,0x00000021,
	0x00000000,0x00040047,0x00000107,0x00000022,0x00000000,0x00040047,0x00000138,0x0000000b,
	0x00000019,0x00020013,0x00000002,0x00030021,0x00000003,0x00000002,0x00040015,0x00000006,
	0x00000020,0x00000000,0x00040017,0x00000009,0x00000006,0x00000003,0x00040020,0x0000000a,
	0x00000001,0x00000009,0x0004003b,0x0000000a,0x0000000b,0x00000001,0x0004002b,0x00000006,
	0x0000000c,0x00000000,0x00040020,0x0000000d,0x00000001,0x00000006,0x0004002b,0x00000006,
	0x00000012,0x0000001f,0x0004002b,0x00000006,0x00000016,0x00000005,0x0004002b,0x00000006,
	0x00000019,0x00000001,0x0004002b,0x00000006,0x0000001d,0x00000002,0x000e001e,0x00000021,
	0x00000006,0x00000006,0x00000006,0x00000006,0x00000006,0x00000006,0x00000006,0x00000006,
	0x00000006,0x00000006,0x00000006,0x00000006,0x00040020,0x00000022,0x00000009,0x00000021,
	0x0004003b,0x00000022,0x00000023,0x00000009,0x00040015,0x00000024,0x00000020,0x00000001,
	0x0004002b,0x00000024,0x00000025,0x00000004,0x00040020,0x00000026,0x00000009,0x00000006,
	0x00020014,0x00000029,0x0004002b,0x00000024,0x0000002e,0x00000009,0x0004002b,0x00000006,
	0x00000036,0x00000004,0x0004002b,0x00000006,0x0000003f,0x00000003,0x0004002b,0x00000006,
	0x00000057,0x00000006,0x0004002b,0x00000024,0x00000062,0x00000002,0x0004002b,0x00000024,
	0x0000006a,0x00000003,0x0004002b,0x00000024,0x00000074,0x0000000a,0x0004002b,0x00000024,
	0x0000007d,0x00000000,0x0004002b,0x00000024,0x0000008c,0x00000001,0x0004002b,0x00000024,
	0x00000094,0x0000000b,0x0004002b,0x00000024,0x0000009c,0x00000006,0x0004002b,0x00000024,
	0x000000a1,0x00000007,0x0004002b,0x00000006,0x000000b1,0x00000080,0x0004002b,0x00000024,
	0x000000d1,0x00000008,0x0004002b,0x00000006,0x000000de,0x00000007,0x0004002b,0x00000024,
	0x000000ec,0x00000005,0x0003001d,0x000000ff,0x00000006,0x0003001e,0x00000100,0x000000ff,
	0x00040020,0x00000101,0x0000000c,0x00000100,0x0004003b,0x00000101,0x00000102,0x0000000c,
	0x0003001d,0x00000104,0x00000006,0x0003001e,0x00000105,0x00000104,0x00040020,0x00000106,
	0x0000000c,0x00000105,0x0004003b,0x00000106,0x00000107,0x0000000c,0x00040020,0x00000109,
	0x0000000c,0x00000006,0x0004002b,0x00000006,0x00000137,0x00000040,0x0006002c,0x00000009,
	0x00000138,0x00000137,0x00000019,0x00000019,0x00050036,0x00000002,0x00000004,0x00000000,
	0x00000003,0x000200f8,0x00000005,0x000300f7,0x00000139,0x00000000,0x000300fb,0x0000000c,
	0x0000013a,0x000200f8,0x0000013a,0x00050041,0x0000000d,0x0000000e,0x0000000b,0x0000000c,
	0x0004003d,0x00000006,0x0000000f,0x0000000e,0x000500c7,0x00000006,0x00000013,0x0000000f,
	0x00000012,0x000500c2,0x00000006,0x00000017,0x0000000f,0x00000016,0x00050041,0x0000000d,
	0x0000001a,0x0000000b,0x00000019,0x0004003d,0x00000006,0x0000001b,0x0000001a,0x00050041,
	0x0000000d,0x0000001e,0x0000000b,0x0000001d,0x0004003d,0x00000006,0x0000001f,0x0000001e,
	0x00050041,0x00000026,0x00000027,0x00000023,0x00000025,0x0004003d,0x00000006,0x00000028,
	0x00000027,0x000500ae,0x00000029,0x0000002a,0x0000001f,0x00000028,0x000300f7,0x0000002c,
	0x00000000,0x000400fa,0x0000002a,0x0000002b,0x0000002c,0x000200f8,0x0000002b,0x000200f9,
	0x00000139,0x000200f8,0x0000002c,0x00050041,0x00000026,0x0000002f,0x00000023,0x0000002e,
	0x0004003d,0x00000006,0x00000030,0x0000002f,0x000500ab,0x00000029,0x00000031,0x00000030,
	0x0000000c,0x000300f7,0x00000033,0x00000000,0x000400fa,0x00000031,0x00000032,0x00000046,
	0x000200f8,0x00000032,0x000500c2,0x00000006,0x00000037,0x00000013,0x00000036,0x000500c4,
	0x00000006,0x00000038,0x00000037,0x00000019,0x000500c2,0x00000006,0x0000003a,0x00000013,
	0x0000001d,0x000500c7,0x00000006,0x0000003b,0x0000003a,0x00000019,0x000500c5,0x00000006,
	0x0000003c,0x00000038,0x0000003b,0x000500c2,0x00000006,0x00000040,0x00000013,0x0000003f,
	0x000500c7,0x00000006,0x00000041,0x00000040,0x00000019,0x000500c4,0x00000006,0x00000042,
	0x00000041,0x0000001d,0x000500c7,0x00000006,0x00000044,0x0000000f,0x0000003f,0x000500c5,
	0x00000006,0x00000045,0x00000042,0x00000044,0x000200f9,0x00000033,0x000200f8,0x00000046,
	0x000500c2,0x00000006,0x00000048,0x00000013,0x00000036,0x000500c4,0x00000006,0x00000049,
	0x00000048,0x00000019,0x000500c2,0x00000006,0x0000004b,0x00000013,0x00000019,0x000500c7,
	0x00000006,0x0000004c,0x0000004b,0x00000019,0x000500c5,0x00000006,0x0000004d,0x00000049,
	0x0000004c,0x000500c2,0x00000006,0x0000004f,0x00000013,0x0000001d,0x000500c7,0x00000006,
	0x00000050,0x0000004f,0x0000003f,0x000500c4,0x00000006,0x00000051,0x00000050,0x00000019,
	0x000500c7,0x00000006,0x00000053,0x0000000f,0x00000019,0x000500c5,0x00000006,0x00000054,
	0x00000051,0x00000053,0x000200f9,0x00000033,0x000200f8,0x00000033,0x000700f5,0x00000006,
	0x00000141,0x00000045,0x00000032,0x00000054,0x00000046,0x000700f5,0x00000006,0x0000013f,
	0x0000003c,0x00000032,0x0000004d,0x00000046,0x000500c4,0x00000006,0x00000058,0x00000017,
	0x00000057,0x000500c4,0x00000006,0x0000005a,0x0000013f,0x00000036,0x000500c5,0x00000006,
	0x0000005b,0x00000058,0x0000005a,0x000500c4,0x00000006,0x0000005e,0x0000001b,0x0000003f,
	0x000500c5,0x00000006,0x00000060,0x0000005e,0x00000141,0x00050041,0x00000026,0x00000063,
	0x00000023,0x00000062,0x0004003d,0x00000006,0x00000064,0x00000063,0x000500ae,0x00000029,
	0x00000065,0x0000005b,0x00000064,0x000400a8,0x00000029,0x00000066,0x00000065,0x000300f7,
	0x00000068,0x00000000,0x000400fa,0x00000066,0x00000067,0x00000068,0x000200f8,0x00000067,
	0x00050041,0x00000026,0x0000006b,0x00000023,0x0000006a,0x0004003d,0x00000006,0x0000006c,
	0x0000006b,0x000500ae,0x00000029,0x0000006d,0x00000060,0x0000006c,0x000200f9,0x00000068,
	0x000200f8,0x00000068,0x000700f5,0x00000029,0x0000006e,0x00000065,0x00000033,0x0000006d,
	0x00000067,0x000300f7,0x00000070,0x00000000,0x000400fa,0x0000006e,0x0000006f,0x00000070,
	0x000200f8,0x0000006f,0x000200f9,0x00000139,0x000200f8,0x00000070,0x00050041,0x00000026,
	0x00000075,0x00000023,0x00000074,0x0004003d,0x00000006,0x00000076,0x00000075,0x000500ab,
	0x00000029,0x00000077,0x00000076,0x0000000c,0x000600a9,0x00000006,0x0000007b,0x00000077,
	0x0000000c,0x0000001f,0x00050041,0x00000026,0x0000007e,0x00000023,0x0000007d,0x0004003d,
	0x00000006,0x0000007f,0x0000007e,0x000300f7,0x00000083,0x00000000,0x000400fa,0x00000077,
	0x00000082,0x00000088,0x000200f8,0x00000082,0x00050084,0x00000006,0x00000087,0x0000001f,
	0x00000076,0x000200f9,0x00000083,0x000200f8,0x00000088,0x000200f9,0x00000083,0x000200f8,
	0x00000083,0x000700f5,0x00000006,0x00000144,0x00000087,0x00000082,0x0000000c,0x00000088,
	0x00050080,0x00000006,0x0000008a,0x0000007f,0x00000144,0x00050041,0x00000026,0x0000008d,
	0x00000023,0x0000008c,0x0004003d,0x00000006,0x0000008e,0x0000008d,0x000300f7,0x00000092,
	0x00000000,0x000400fa,0x00000077,0x00000091,0x00000098,0x000200f8,0x00000091,0x00050041,
	0x00000026,0x00000095,0x00000023,0x00000094,0x0004003d,0x00000006,0x00000096,0x00000095,
	0x00050084,0x00000006,0x00000097,0x0000001f,0x00000096,0x000200f9,0x00000092,0x000200f8,
	0x00000098,0x000200f9,0x00000092,0x000200f8,0x00000092,0x000700f5,0x00000006,0x00000147,
	0x00000097,0x00000091,0x0000000c,0x00000098,0x00050080,0x00000006,0x0000009a,0x0000008e,
	0x00000147,0x00050041,0x00000026,0x0000009d,0x00000023,0x0000009c,0x0004003d,0x00000006,
	0x0000009e,0x0000009d,0x000500c4,0x00000006,0x0000009f,0x00000019,0x0000009e,0x00050041,
	0x00000026,0x000000a2,0x00000023,0x000000a1,0x0004003d,0x00000006,0x000000a3,0x000000a2,
	0x000500c4,0x00000006,0x000000a4,0x00000019,0x000000a3,0x00050041,0x00000026,0x000000a6,
	0x00000023,0x0000006a,0x0004003d,0x00000006,0x000000a7,0x000000a6,0x000500c4,0x00000006,
	0x000000a9,0x0000009f,0x0000003f,0x00050080,0x00000006,0x000000aa,0x000000a7,0x000000a9,
	0x00050082,0x00000006,0x000000ab,0x000000aa,0x00000019,0x00050080,0x00000006,0x000000ae,
	0x0000003f,0x0000009e,0x000500c2,0x00000006,0x000000af,0x000000ab,0x000000ae,0x00050080,
	0x00000006,0x000000b6,0x0000009e,0x000000a3,0x000500c4,0x00000006,0x000000b7,0x000000b1,
	0x000000b6,0x00050082,0x00000006,0x000000bb,0x000000a4,0x00000019,0x000500c7,0x00000006,
	0x000000bc,0x0000007b,0x000000bb,0x000500c4,0x00000006,0x000000bf,0x000000bc,0x0000009e,
	0x00050082,0x00000006,0x000000c2,0x0000009f,0x00000019,0x000500c7,0x00000006,0x000000c3,
	0x0000001b,0x000000c2,0x00050080,0x00000006,0x000000c4,0x000000bf,0x000000c3,0x000500c2,
	0x00000006,0x000000c9,0x0000007b,0x000000a3,0x00050084,0x00000006,0x000000cb,0x000000c9,
	0x000000af,0x000500c2,0x00000006,0x000000cf,0x0000001b,0x0000009e,0x00050080,0x00000006,
	0x000000d0,0x000000cb,0x000000cf,0x00050041,0x00000026,0x000000d2,0x00000023,0x000000d1,
	0x0004003d,0x00000006,0x000000d3,0x000000d2,0x00050084,0x00000006,0x000000d4,0x000000d0,
	0x000000d3,0x00050080,0x00000006,0x000000d6,0x000000d4,0x00000017,0x00050084,0x00000006,
	0x000000db,0x000000d6,0x000000b7,0x00050080,0x00000006,0x000000dc,0x0000008a,0x000000db,
	0x000500c4,0x00000006,0x000000df,0x000000c4,0x000000de,0x00050080,0x00000006,0x000000e0,
	0x000000dc,0x000000df,0x000500c4,0x00000006,0x000000e2,0x00000013,0x0000001d,0x00050080,
	0x00000006,0x000000e3,0x000000e0,0x000000e2,0x00050084,0x00000006,0x000000e9,0x0000007b,
	0x000000a7,0x00050080,0x00000006,0x000000eb,0x000000e9,0x00000060,0x00050041,0x00000026,
	0x000000ed,0x00000023,0x000000ec,0x0004003d,0x00000006,0x000000ee,0x000000ed,0x00050084,
	0x00000006,0x000000ef,0x000000eb,0x000000ee,0x00050080,0x00000006,0x000000f0,0x0000009a,
	0x000000ef,0x000500c2,0x00000006,0x000000f2,0x0000005b,0x0000001d,0x00050080,0x00000006,
	0x000000f3,0x000000f0,0x000000f2,0x00050082,0x00000006,0x000000f8,0x00000064,0x0000005b,
	0x000500c2,0x00000006,0x000000f9,0x000000f8,0x0000001d,0x0007000c,0x00000006,0x000000fa,
	0x00000001,0x00000026,0x00000036,0x000000f9,0x000500aa,0x00000029,0x000000fc,0x000000fa,
	0x00000036,0x000300f7,0x000000fe,0x00000000,0x000400fa,0x000000fc,0x000000fd,0x00000122,
	0x000200f8,0x000000fd,0x00060041,0x00000109,0x0000010a,0x00000107,0x0000007d,0x000000e3,
	0x0004003d,0x00000006,0x0000010b,0x0000010a,0x00060041,0x00000109,0x0000010c,0x00000102,
	0x0000007d,0x000000f3,0x0003003e,0x0000010c,0x0000010b,0x00050080,0x00000006,0x0000010e,
	0x000000f3,0x00000019,0x00050080,0x00000006,0x00000110,0x000000e3,0x00000019,0x00060041,
	0x00000109,0x00000111,0x00000107,0x0000007d,0x00000110,0x0004003d,0x00000006,0x00000112,
	0x00000111,0x00060041,0x00000109,0x00000113,0x00000102,0x0000007d,0x0000010e,0x0003003e,
	0x00000113,0x00000112,0x00050080,0x00000006,0x00000115,0x000000f3,0x0000001d,0x00050080,
	0x00000006,0x00000117,0x000000e3,0x0000001d,0x00060041,0x00000109,0x00000118,0x00000107,
	0x0000007d,0x00000117,0x0004003d,0x00000006,0x00000119,0x00000118,0x00060041,0x00000109,
	0x0000011a,0x00000102,0x0000007d,0x00000115,0x0003003e,0x0000011a,0x00000119,0x00050080,
	0x00000006,0x0000011c,0x000000f3,0x0000003f,0x00050080,0x00000006,0x0000011e,0x000000e3,
	0x0000003f,0x00060041,0x00000109,0x0000011f,0x00000107,0x0000007d,0x0000011e,0x0004003d,
	0x00000006,0x00000120,0x0000011f,0x00060041,0x00000109,0x00000121,0x00000102,0x0000007d,
	0x0000011c,0x0003003e,0x00000121,0x00000120,0x000200f9,0x000000fe,0x000200f8,0x00000122,
	0x000200f9,0x00000124,0x000200f8,0x00000124,0x000700f5,0x00000006,0x0000015b,0x0000000c,
	0x00000122,0x00000136,0x00000125,0x000500b0,0x00000029,0x0000012b,0x0000015b,0x000000fa,
	0x000400f6,0x00000126,0x00000125,0x00000000,0x000400fa,0x0000012b,0x00000125,0x00000126,
	0x000200f8,0x00000125,0x00050080,0x00000006,0x0000012e,0x000000f3,0x0000015b,0x00050080,
	0x00000006,0x00000131,0x000000e3,0x0000015b,0x00060041,0x00000109,0x00000132,0x00000107,
	0x0000007d,0x00000131,0x0004003d,0x00000006,0x00000133,0x00000132,0x00060041,0x00000109,
	0x00000134,0x00000102,0x0000007d,0x0000012e,0x0003003e,0x00000134,0x00000133,0x00050080,
	0x00000006,0x00000136,0x0000015b,0x0000008c,0x000200f9,0x00000124,0x000200f8,0x00000126,
	0x000200f9,0x000000fe,0x000200f8,0x000000fe,0x000200f9,0x00000139,0x000200f8,0x00000139,
	0x000100fd,0x00010038
};

enum { VKA_DESWZ_MIN_BYTES = 64u << 10, VKA_DESWZ_LV_MIN = 4096u, VKA_DESWZ_COPY_BATCH = 64 };

typedef struct {
    uint32_t src_word_off, dst_word_off;
    uint32_t row_bytes, rows, slices, pitch_words;
    uint32_t th, td, gobs_x, gob2;
    uint32_t layer_src_words, layer_dst_words;
} deswz_params;
_Static_assert(sizeof(deswz_params) == 48, "deswz_params must match vka_deswz.comp push constant layout");

static VkDescriptorSetLayout deswz_dsl;
static VkPipelineLayout deswz_layout;
static VkPipeline deswz_pipe;
static int deswz_tried, deswz_use_push;
static _Atomic uint64_t g_gpu_deswz_n, g_gpu_deswz_bytes;

static int deswz_pipeline(void) {
    if (deswz_pipe) return 1;
    if (deswz_tried) return 0;
    deswz_tried = 1;
    if (V.max_push < sizeof(deswz_params)) return 0;
    deswz_use_push = V.push_desc && vk.vkCmdPushDescriptorSetKHR != NULL;
    VkDescriptorSetLayoutBinding bindings[2] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
    };
    VkDescriptorSetLayoutCreateInfo dci = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .flags = deswz_use_push ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR : 0,
        .bindingCount = 2,
        .pBindings = bindings,
    };
    if (vk.vkCreateDescriptorSetLayout(V.dev, &dci, NULL, &deswz_dsl)) return 0;
    VkPushConstantRange push = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(deswz_params)};
    VkPipelineLayoutCreateInfo pli = {
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &deswz_dsl,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push,
    };
    if (vk.vkCreatePipelineLayout(V.dev, &pli, NULL, &deswz_layout)) return 0;
    VkShaderModule mod = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo smi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof deswz_spv, .pCode = deswz_spv};
    if (vk.vkCreateShaderModule(V.dev, &smi, NULL, &mod)) return 0;
    VkComputePipelineCreateInfo ci = {
        VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .layout = deswz_layout,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main"},
    };
    VkResult r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &deswz_pipe);
    vk.vkDestroyShaderModule(V.dev, mod, NULL);
    if (r) {
        deswz_pipe = VK_NULL_HANDLE;
        VRED_ONCE("cannot create compute deswizzle pipeline (%d): using CPU NEON path", r);
        return 0;
    }
    return 1;
}

static int vka_deswz_eligible(const vka_img *im, const tex_t *t, VkCommandBuffer cb) {
    if (!cb || !V.dev || !t || !t->mem || !t->L.size || !VKA_ENV("DM_VK_GPU_DESWZ", 1)) return 0;
    if (im->is_video || im->vpool || im->f.kind >= 3 || vka_nan_on() || vka_grid_enabled) return 0;
    const nvn_texdesc *d = &t->d;
    if (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) return 0;
    if (d->target == 5 || d->target == 6 || d->target == 10 || d->samples > 1) return 0;
    if (cb == vka_rp_cb() && vka_rp_is_open()) return 0;
    if (!(V.push_desc && vk.vkCmdPushDescriptorSetKHR) && cb != vka_rp_cb()) return 0;
    if (V.max_push < sizeof(deswz_params)) return 0;
    if (deswz_tried && !deswz_pipe) return 0;

    const vka_fmt *f = &im->f;
    int is3d = d->target == NVN_TEXTURE_TARGET_3D;
    uint32_t bx0 = (im->w + f->bw - 1) / f->bw, by0 = (im->h + f->bh - 1) / f->bh;
    uint32_t z0 = is3d ? (im->depth ? im->depth : 1) : 1;
    uint64_t pitch0 = (uint64_t)bx0 * f->bpb;
    if ((pitch0 & 3u) || pitch0 * by0 * z0 < VKA_DESWZ_LV_MIN) return 0;

    uint64_t total = 0;
    for (uint32_t lv = 0; lv < im->levels; lv++) {
        uint32_t w = im->w >> lv ? im->w >> lv : 1;
        uint32_t h = im->h >> lv ? im->h >> lv : 1;
        uint32_t z = is3d ? (im->depth >> lv ? im->depth >> lv : 1) : 1;
        total += (uint64_t)((w + f->bw - 1) / f->bw) * f->bpb * ((h + f->bh - 1) / f->bh) * z * im->layers;
    }
    if (total < VKA_DESWZ_MIN_BYTES) return 0;

    VkBuffer sb = VK_NULL_HANDLE; VkDeviceSize so = 0;
    if (!vka_addr((uintptr_t)t->mem, t->L.size, &sb, &so, NULL) || (so & 3u)) return 0;
    return 1;
}

typedef struct { VkBuffer buf; VkBufferImageCopy reg; } deswz_copy_t;

static void deswz_flush_copies(VkCommandBuffer cb, int *dispatched, deswz_copy_t *copies, uint32_t *ncopies, vka_img *im) {
    if (*dispatched) {
        VkMemoryBarrier mb = {
            VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
        };
        vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        *dispatched = 0;
    }
    for (uint32_t i = 0; i < *ncopies; ) {
        VkBufferImageCopy batch[VKA_DESWZ_COPY_BATCH];
        VkBuffer b = copies[i].buf;
        uint32_t n = 0;
        while (i < *ncopies && copies[i].buf == b && n < VKA_DESWZ_COPY_BATCH) batch[n++] = copies[i++].reg;
        vk.vkCmdCopyBufferToImage(cb, b, im->img, VK_IMAGE_LAYOUT_GENERAL, n, batch);
    }
    *ncopies = 0;
}

// GPU compute deswizzle for a placed block-linear texture: 1 = complete, -1 = partial, 0 = not taken (CPU fallback).
static int vka_deswz_upload(vka_img *im, const tex_t *t, VkCommandBuffer cb, uint64_t *nbytes) {
    if (!vka_deswz_eligible(im, t, cb)) return 0;
    if (!deswz_pipeline()) return 0;

    VkBuffer src_buf = VK_NULL_HANDLE; VkDeviceSize src_off = 0;
    if (!vka_addr((uintptr_t)t->mem, t->L.size, &src_buf, &src_off, NULL) || (src_off & 3u)) return 0;

    const nvn_texdesc *d = &t->d;
    const vka_fmt *f = &im->f;
    int is3d = d->target == NVN_TEXTURE_TARGET_3D;
    VkDeviceSize sb_align = V.sb_align > 4 ? V.sb_align : 4;
    VkDeviceSize sb_max = V.sb_range ? V.sb_range : (128ull << 20);
    if (sb_max > 0xFFFFFFFCull) sb_max = 0xFFFFFFFCull;
    uint32_t max_gx = V.props.limits.maxComputeWorkGroupCount[0];
    uint32_t max_gy = V.props.limits.maxComputeWorkGroupCount[1];
    uint32_t max_gz = V.props.limits.maxComputeWorkGroupCount[2];

    // Pre-flight check on level 0 before recording any commands or consuming scratch.
    {
        uint32_t rb0, rows0, slices0, bpb0; unsigned th0, td0; uint64_t base0;
        uint32_t bx0 = (im->w + f->bw - 1) / f->bw, by0 = (im->h + f->bh - 1) / f->bh;
        uint32_t z0 = is3d ? (im->depth ? im->depth : 1) : 1;
        size_t pitch0 = (size_t)bx0 * f->bpb, piece0 = pitch0 * by0 * z0;
        if (nvn_deswizzle_geom(d, im->base, 0, &rb0, &rows0, &slices0, &base0, &th0, &td0, &bpb0)) return 0;
        if (rb0 != pitch0 || rows0 != by0 || slices0 != z0 || (rb0 & 3u) || ((src_off + base0) & 3u)) return 0;
        uint32_t gobs_x0 = nvn_tex_level_gobs(d, im->base);
        if ((uint64_t)gobs_x0 * 64 < rb0) gobs_x0 = (rb0 + 63) >> 6;
        uint32_t bh0 = 1u << th0, bd0 = 1u << td0;
        uint32_t by_blk0 = (rows0 + (bh0 << 3) - 1) >> (3 + th0);
        uint32_t bz_blk0 = (slices0 + bd0 - 1) >> td0;
        uint64_t lv_src0 = (uint64_t)bz_blk0 * by_blk0 * gobs_x0 * (512ull << (th0 + td0));
        uint64_t sdelta0 = (src_off + base0) % sb_align;
        uint32_t gx0 = (((rb0 + 63) >> 6) + 1) >> 1;
        uint32_t gy0 = (rows0 + 7) >> 3;
        uint32_t gz0 = is3d ? slices0 : 1u;
        if (base0 + lv_src0 > t->L.size || sdelta0 + lv_src0 > sb_max || sb_align + piece0 > sb_max) return 0;
        if (!gx0 || !gy0 || !gz0 || gx0 > max_gx || gy0 > max_gy || gz0 > max_gz) return 0;
    }

    deswz_copy_t copies[VKA_DESWZ_COPY_BATCH];
    uint32_t ncopies = 0;
    int dispatched = 0, bound = 0, pre_bar = (cb == vka_rp_cb());
    uint64_t bytes = 0, batch_bytes = 0;

    for (uint32_t lv = 0; lv < im->levels; lv++) {
        uint32_t w = im->w >> lv ? im->w >> lv : 1;
        uint32_t h = im->h >> lv ? im->h >> lv : 1;
        uint32_t z = is3d ? (im->depth >> lv ? im->depth >> lv : 1) : 1;
        uint32_t bx = (w + f->bw - 1) / f->bw, by = (h + f->bh - 1) / f->bh;
        size_t pitch = (size_t)bx * f->bpb, piece = pitch * by * z;
        uint32_t tl = lv + im->base;

        uint32_t row_bytes = 0, rows = 0, slices = 0, bpb = 0;
        unsigned th = 0, td = 0;
        uint64_t base_lv = 0;
        int geom_ok = !nvn_deswizzle_geom(d, tl, 0, &row_bytes, &rows, &slices, &base_lv, &th, &td, &bpb) &&
                      row_bytes == pitch && rows == by && slices == z;
        uint32_t gobs_x = 0;
        uint64_t lv_src_bytes = 0, layer_stride = 0;
        if (geom_ok) {
            gobs_x = nvn_tex_level_gobs(d, tl);
            if ((uint64_t)gobs_x * 64 < row_bytes) gobs_x = (row_bytes + 63) >> 6;
            uint32_t bh = 1u << th, bd = 1u << td;
            uint32_t blocks_y = (rows + (bh << 3) - 1) >> (3 + th);
            uint32_t blocks_z = (slices + bd - 1) >> td;
            lv_src_bytes = (uint64_t)blocks_z * blocks_y * gobs_x * (512ull << (th + td));
            if (!is3d && im->layers > 1) {
                uint32_t rb1, r1, s1, b1; unsigned th1, td1; uint64_t base1 = 0;
                if (!nvn_deswizzle_geom(d, tl, 1, &rb1, &r1, &s1, &base1, &th1, &td1, &b1) && base1 >= base_lv)
                    layer_stride = base1 - base_lv;
                else
                    geom_ok = 0;
            }
        }

        for (uint32_t ly = 0; ly < im->layers; ) {
            uint32_t run = vur_layers(piece, im->layers - ly);
            if (!run) run = 1;
            uint64_t base0 = base_lv + (uint64_t)ly * layer_stride;

            // Clamp batched layer count so both SSBO bindings fit within maxStorageBufferRange and maxComputeWorkGroupCount[2].
            if (geom_ok && !is3d && run > 1) {
                if (run > max_gz) run = max_gz;
                while (run > 1) {
                    uint64_t sn = (uint64_t)(run - 1) * layer_stride + lv_src_bytes;
                    uint64_t sd = (src_off + base0) % sb_align;
                    if (sd + sn <= sb_max && sb_align + (uint64_t)run * piece <= sb_max) break;
                    run--;
                }
            }

            vka_span rs = {0};
            if (!vka_scratch(piece * run, 16, &rs)) {
                deswz_flush_copies(cb, &dispatched, copies, &ncopies, im);
                im->mip_pgen = 0;
                *nbytes = bytes;
                return bytes ? -1 : 0;
            }

            uint64_t run_bytes = (uint64_t)piece * run;
            uint64_t src_need = (!is3d && run > 1) ? ((uint64_t)(run - 1) * layer_stride + lv_src_bytes) : lv_src_bytes;
            VkDeviceSize src_abs = src_off + base0;
            VkDeviceSize src_delta = src_abs % sb_align;
            VkDeviceSize bind_src_off = src_abs - src_delta;
            VkDeviceSize bind_src_size = src_delta + src_need;

            VkDeviceSize dst_delta = rs.off % sb_align;
            VkDeviceSize bind_dst_off = rs.off - dst_delta;
            VkDeviceSize bind_dst_size = dst_delta + run_bytes;

            uint32_t gx = geom_ok ? ((((row_bytes + 63) >> 6) + 1) >> 1) : 0;
            uint32_t gy = geom_ok ? ((rows + 7) >> 3) : 0;
            uint32_t gz = is3d ? slices : run;

            int use_gpu = geom_ok &&
                          (row_bytes & 3u) == 0 &&
                          run_bytes >= VKA_DESWZ_LV_MIN &&
                          (src_abs & 3u) == 0 &&
                          (run == 1 || is3d || (layer_stride & 3u) == 0) &&
                          base0 + src_need <= t->L.size &&
                          bind_src_size <= sb_max &&
                          bind_dst_size <= sb_max &&
                          gx > 0 && gy > 0 && gz > 0 &&
                          gx <= max_gx && gy <= max_gy && gz <= max_gz;

            if (use_gpu) {
                VkDescriptorBufferInfo bi[2] = {
                    {src_buf, bind_src_off, bind_src_size},
                    {rs.buf,  bind_dst_off, bind_dst_size},
                };
                VkWriteDescriptorSet wr[2] = {
                    {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi[0]},
                    {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi[1]},
                };
                VkDescriptorSet set = VK_NULL_HANDLE;
                if (!deswz_use_push) {
                    set = vka_set_alloc(deswz_dsl);
                    if (!set) use_gpu = 0;
                }
                if (use_gpu) {
                    if (pre_bar) { vka_barrier(cb); pre_bar = 0; }
                    if (!bound) { vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, deswz_pipe); bound = 1; }
                    if (deswz_use_push) {
                        vk.vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_COMPUTE, deswz_layout, 0, 2, wr);
                    } else {
                        wr[0].dstSet = wr[1].dstSet = set;
                        vk.vkUpdateDescriptorSets(V.dev, 2, wr, 0, NULL);
                        vk.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, deswz_layout, 0, 1, &set, 0, NULL);
                    }
                    if (cb == vka_rp_cb()) vka_compute_push_invalidate();
                    deswz_params p = {
                        .src_word_off    = (uint32_t)(src_delta >> 2),
                        .dst_word_off    = (uint32_t)(dst_delta >> 2),
                        .row_bytes       = row_bytes,
                        .rows            = rows,
                        .slices          = gz,
                        .pitch_words     = (uint32_t)(pitch >> 2),
                        .th              = th,
                        .td              = td,
                        .gobs_x          = gobs_x,
                        .gob2            = nvn_gob_switch2 ? 1u : 0u,
                        .layer_src_words = (!is3d && run > 1) ? (uint32_t)(layer_stride >> 2) : 0u,
                        .layer_dst_words = (!is3d && run > 1) ? (uint32_t)(piece >> 2) : 0u,
                    };
                    vk.vkCmdPushConstants(cb, deswz_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
                    vk.vkCmdDispatch(cb, gx, gy, gz);
                    dispatched = 1;
                }
            }

            if (!use_gpu) {
                first_read();
                for (uint32_t at = 0; at < run; at++) {
                    if (nvn_deswizzle(d, tl, ly + at, t->mem, rs.ptr + (size_t)at * piece, pitch)) {
                        deswz_flush_copies(cb, &dispatched, copies, &ncopies, im);
                        VRED_ONCE("texture serial %llu format %#x target %d: no CPU deswizzle", (unsigned long long)t->serial, d->format, d->target);
                        im->mip_pgen = 0;
                        *nbytes = bytes;
                        return bytes ? -1 : 0;
                    }
                }
            }

            copies[ncopies++] = (deswz_copy_t){
                rs.buf,
                {rs.off, bx * f->bw, by * f->bh, {im->aspect, lv, ly, run}, {0, 0, 0}, {w, h, z}},
            };
            bytes += run_bytes;
            batch_bytes += run_bytes;
            ly += run;

            if (ncopies == VKA_DESWZ_COPY_BATCH || (vka_scr_up && batch_bytes >= (16u << 20))) {
                deswz_flush_copies(cb, &dispatched, copies, &ncopies, im);
                batch_bytes = 0;
                if (vka_scr_up && (lv + 1 < im->levels || ly < im->layers)) {
                    VkCommandBuffer ncb = vka_up_point(cb);
                    if (!ncb) { im->mip_pgen = 0; *nbytes = bytes; return -1; }
                    if (ncb != cb) { cb = ncb; bound = 0; pre_bar = (cb == vka_rp_cb()); }
                }
            }
        }
    }

    deswz_flush_copies(cb, &dispatched, copies, &ncopies, im);
    uint64_t k = atomic_fetch_add_explicit(&g_gpu_deswz_n, 1, memory_order_relaxed) + 1;
    atomic_fetch_add_explicit(&g_gpu_deswz_bytes, bytes, memory_order_relaxed);
    if (k <= 4) VLOGQ(tex, "texture serial %llu %ux%u format %#x: %llu bytes deswizzled on GPU (DM_VK_GPU_DESWZ)",
                      (unsigned long long)t->serial, im->w, im->h, d->format, (unsigned long long)bytes);
    *nbytes = bytes;
    return 1;
}
