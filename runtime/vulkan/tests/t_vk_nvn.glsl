#version 450
// The shaders of t_vk_nvn.c, one per define, laid out as the shader library's ABI (dmsh_abi_vk.h). Hand-written: no game code
#extension GL_ARB_shader_viewport_layer_array : enable
#ifdef MS       // the whole target at z 0.5, as a mesh shader of two triangles
#extension GL_EXT_mesh_shader : require
layout(constant_id = 0) const bool GL_DEPTH = false;
layout(local_size_x = 4) in;
layout(triangles, max_vertices = 4, max_primitives = 2) out;
out gl_MeshPerVertexEXT { vec4 gl_Position; } gl_MeshVerticesEXT[];
layout(location = 0) out vec4 uv[];
void main() {
    uint i = gl_LocalInvocationIndex; vec2 k = vec2(i & 1, i >> 1); vec4 p = vec4(k * 2 - 1, 0.5, 1);
    SetMeshOutputsEXT(4, 2);
    if (GL_DEPTH) p.z = p.z * 0.5 + p.w * 0.5;
    gl_MeshVerticesEXT[i].gl_Position = p; uv[i] = vec4(k, 0, 1);
    if (i < 2) gl_PrimitiveTriangleIndicesEXT[i] = uvec3(i, 1 + 2 * i, 2);
}
#endif
#ifdef MSL      // the whole target in 30 triangles by 32 lanes that work as one, as a game's do: a vertex a lane, by its lane number; its triangle's place by a ballot; x from another lane
#extension GL_EXT_mesh_shader : require
#extension GL_KHR_shader_subgroup_ballot : require
#extension GL_KHR_shader_subgroup_shuffle : require
#extension GL_KHR_shader_subgroup_arithmetic : require
layout(constant_id = 0) const bool GL_DEPTH = false;
layout(local_size_x = 32) in;
layout(triangles, max_vertices = 32, max_primitives = 30) out;
out gl_MeshPerVertexEXT { vec4 gl_Position; } gl_MeshVerticesEXT[];
layout(location = 0) out vec4 uv[];
void main() {
    uint i = gl_SubgroupInvocationID, c = i & 15, o = 31 - i;
    vec2 k = vec2(subgroupShuffle(float(o & 15) / 15, o), i >> 4); bool on = c != 15; uvec4 all = subgroupBallot(on);
    uint n = bitCount(all.x), at = bitCount(all.x & gl_SubgroupLtMask.x); vec4 p = vec4(k * 2 - 1, 0.5, gl_LocalInvocationIndex < 32 ? 1 : 0);   // (a translated shader always has the index)
    SetMeshOutputsEXT(32, n);
#ifdef FLOW
    p.x = p.x * 0.5 - 0.5;
#endif
    if (GL_DEPTH) p.z = p.z * 0.5 + p.w * 0.5;
    gl_MeshVerticesEXT[i].gl_Position = p; uv[i] = vec4(k, 0, 1);
#ifdef FLOW     // the left half only (what the shader before left there covers everything): lanes that leave a loop one after another, take one side of a branch, and return early: each sees only the lanes that are with it
    uint seen = 0, half_ = 0;
    for (uint t = 0; ; t++) { seen += bitCount(subgroupBallot(true).x); if (t == (i & 3)) break; }
    if (c < 8) { half_ = subgroupAdd(c); } else half_ = subgroupMax(i) + 25;
    if (!on) return;
    uint with = subgroupAdd(1u);
    all = subgroupBallot(true); at = bitCount(all.x & gl_SubgroupLtMask.x);
    if (seen != 32 * ((i & 3) + 1) - 4 * (i & 3) * ((i & 3) + 1) || half_ != 56 || with != 30) gl_MeshVerticesEXT[i].gl_Position = vec4(0);
#endif
    if (on) gl_PrimitiveTriangleIndicesEXT[at] = i < 16 ? uvec3(c, c + 1, c + 16) : uvec3(c + 1, c + 17, c + 16);
}
#endif
#ifdef MSU      // a pixel a workgroup, for draws that share their shader: the draw's place in its uniform buffer, the workgroup's in its storage buffer; TASK: its number from a task
#extension GL_EXT_mesh_shader : require
layout(constant_id = 0) const bool GL_DEPTH = false;
layout(local_size_x = 32) in;
layout(triangles, max_vertices = 4, max_primitives = 2) out;
layout(set = 0, binding = 0, std140) uniform U { vec4 at; } u;
layout(set = 0, binding = 1, std430) readonly buffer B { vec4 right[]; } b;
#ifdef TASK
taskPayloadSharedEXT uint pl[1];
#define FIRST pl[0]
#else
#define FIRST 0u
#endif
out gl_MeshPerVertexEXT { vec4 gl_Position; } gl_MeshVerticesEXT[];
void main() {
    uint i = gl_LocalInvocationIndex; SetMeshOutputsEXT(4, 2);
    vec4 p = vec4((u.at.xy + vec2(b.right[FIRST + gl_WorkGroupID.x].x, 0) + vec2(i & 1, i >> 1)) / 8 - 1, 0.5, 1);
    if (GL_DEPTH) p.z = p.z * 0.5 + p.w * 0.5;
    if (i < 4) gl_MeshVerticesEXT[i].gl_Position = p;
    if (i < 2) gl_PrimitiveTriangleIndicesEXT[i] = uvec3(i, 1 + 2 * i, 2);
}
#endif
#ifdef TSU      // a task workgroup asks for as many mesh workgroups as its uniform buffer says
#extension GL_EXT_mesh_shader : require
layout(local_size_x = 32) in;
layout(set = 0, binding = 64, std140) uniform U { uvec4 n; } u;
taskPayloadSharedEXT uint pl[1];
void main() { pl[0] = gl_WorkGroupID.x * 2; EmitMeshTasksEXT(u.n.x, 1, 1); }
#endif
#ifdef MS3      // a pixel a workgroup of a mesh draw in three dimensions: x and z across, y and the draw's number down, split from the flat number with the driver's c0; TASK: split by a task
#extension GL_EXT_mesh_shader : require
layout(local_size_x = 32) in;
struct P3 { uvec3 g; uint draw; };
#ifdef MESH3
layout(constant_id = 0) const bool GL_DEPTH = false;
layout(triangles, max_vertices = 4, max_primitives = 2) out;
layout(set = 0, binding = 0, std140) uniform U { vec4 w[160]; } c0;
out gl_MeshPerVertexEXT { vec4 gl_Position; } gl_MeshVerticesEXT[];
#else
layout(set = 0, binding = 64, std140) uniform U { vec4 w[160]; } c0;
#endif
#ifdef TASK
taskPayloadSharedEXT uint pl[4];
#endif
P3 split() { uvec4 n = floatBitsToUint(c0.w[142]); uint i = gl_WorkGroupID.x; return P3(uvec3(i % n.x, i / n.x % n.y, i / n.x / n.y), floatBitsToUint(c0.w[100].z)); }
void main() {
#ifdef MESH3
    uint i = gl_LocalInvocationIndex; SetMeshOutputsEXT(4, 2);
#ifdef TASK
    P3 q = P3(uvec3(pl[0], pl[1], pl[2]), pl[3]);
#else
    P3 q = split();
#endif
    vec4 p = vec4((vec2(q.g.x + 4 * q.g.z, q.g.y + 4 * q.draw) + vec2(i & 1, i >> 1)) / 8 - 1, 0.5, 1);
    if (GL_DEPTH) p.z = p.z * 0.5 + p.w * 0.5;
    if (i < 4) gl_MeshVerticesEXT[i].gl_Position = p;
    if (i < 2) gl_PrimitiveTriangleIndicesEXT[i] = uvec3(i, 1 + 2 * i, 2);
#else
    P3 q = split(); pl[0] = q.g.x; pl[1] = q.g.y; pl[2] = q.g.z; pl[3] = q.draw; EmitMeshTasksEXT(1, 1, 1);
#endif
}
#endif
#ifdef VS       // a rectangle (or any primitive) from the uniform rectangle; vertex i is corner (i & 1, i >> 1), or a vertex buffer position with ATTR
#ifdef BARE    // no point size, as a translated shader that writes none
out gl_PerVertex { vec4 gl_Position; };
#endif
layout(set = 0, binding = 0, std140) uniform U { vec4 rect, z; } u;
layout(constant_id = 0) const bool GL_DEPTH = false;
#ifdef UINTS
layout(location = 0) in uvec4 a;
#elif defined ATTR
layout(location = 0) in vec4 a;
#endif
#ifdef VSROWS    // the corners come from elements 20000 to 20003 of a buffer texture, read as rows
layout(set = 0, binding = 1) uniform sampler2D t0;
#endif
layout(location = 0) out vec4 uv;
#ifdef CORNER   // values of each vertex's own, and depths that make the perspective count
layout(location = 1) out vec4 own;
#endif
void main() {
#ifdef WORDS
    vec2 k = vec2(floatBitsToInt(a.xy));   // integers in an input declared float, as every translated shader reads them
#elif defined UINTS
    vec2 k = uintBitsToFloat(a.xy);   // a float's bits through an input declared uint, as an input that is only moved is translated
#elif defined ATTR
    vec2 k = a.xy;
#elif defined VSROWS
    int x = 20000 + gl_VertexIndex; vec2 k = texelFetch(t0, ivec2(x & 0x3FFF, int(uint(x) >> 14)), 0).xy;
#else
    vec2 k = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1 & 1);
#endif
    gl_Position = vec4(u.rect.xy + u.rect.zw * k, u.z.x, 1); uv = vec4(k, 0, 1);
#ifndef BARE
    gl_PointSize = u.z.y > 0 ? u.z.y : 1;
#endif
#ifdef CORNER
    own = vec4(10 + gl_VertexIndex, (gl_VertexIndex * 7 + 3) % 5 + 0.25, 0, 1); gl_Position *= 1 + 0.5 * gl_VertexIndex;
#endif
    if (GL_DEPTH) gl_Position.z = gl_Position.z * 0.5 + gl_Position.w * 0.5;
#ifdef VPORT
    gl_ViewportIndex = gl_InstanceIndex;
#endif
}
#endif
#ifdef FS       // constant colours: output i is c[i] (T: vec4 / uvec4 / ivec4), the first one c[C0]
#ifndef C0
#define C0 0
#endif
layout(set = 0, binding = 256, std140) uniform C { T c[8]; } u;
layout(location = 0) out T o0;
#ifdef DUAL
layout(location = 0, index = 1) out T o1;
#elif defined TWO
layout(location = 1) out T o1;
#endif
void main() {
    o0 = u.c[C0];
#if defined DUAL || defined TWO
    o1 = u.c[1];
#endif
}
#endif
#ifdef FSPS     // 1 left of the pixel's middle: 0 everywhere run once per pixel, 1 at some samples run once per sample
layout(location = 0) out vec4 o0;
void main() { o0 = vec4(fract(gl_FragCoord.x) < 0.45 ? 1 : 0); }
#endif
#ifdef FSALPHA  // c[0], with the alpha test as the translator writes it: the function a constant, the reference the support buffer's first word
layout(constant_id = 1) const uint F = 0;
layout(set = 0, binding = 256, std140) uniform C { vec4 c[8]; } u;
layout(set = 0, binding = 257, std140) uniform S { uvec4 w[8]; } s;
layout(location = 0) out vec4 o0;
void main() {
    float a = u.c[0].a, r = uintBitsToFloat(s.w[0].x); bool ok = F == 0 || F == 8 || F == 2 && a < r || F == 3 && a == r || F == 4 && a <= r || F == 5 && a > r || F == 6 && a != r || F == 7 && a >= r;
    if (!ok) discard; o0 = u.c[0];
}
#endif
#ifdef TE       // no control shader: patch p of four columns. Every vertex lies on the bottom line but those inside the patch (z.x = 0) or on the edge v = 1 without its ends (z.x = 1), which lie on the top
layout(quads, equal_spacing, cw) in;
layout(set = 0, binding = 128, std140) uniform U { vec4 rect, z; } u;
void main() {
    vec2 c = gl_TessCoord.xy; bool x = c.x > 0 && c.x < 1, up = u.z.x > 0 ? x && c.y == 1 : x && c.y > 0 && c.y < 1;
    gl_Position = vec4(u.rect.xy + u.rect.zw * vec2(float(gl_PrimitiveID) + c.x, up ? 1 : 0), 0.5, 1);
}
#endif
#ifdef FSTEX    // the texture of slot 0 at uv
layout(set = 0, binding = 256) uniform sampler2D t0;
layout(location = 0) noperspective in vec4 uv;   // screen-linear, for the group samesize; no other group's vertices have a w but 1
#ifdef WORDS     // as words, for a texture of integers
layout(location = 0) out uvec4 o0;
void main() { o0 = floatBitsToUint(texture(t0, uv.xy)) | uvec4(0u); }   // (whole-number arithmetic on it, as vka_spv_int_uses looks for)
#else
layout(location = 0) out vec4 o0;
void main() { o0 = texture(t0, uv.xy); }
#endif
#endif
#ifdef CS       // texel (x, y) of level c.x, layer / slice c.y of the texture of slot 0, as bits: word 4 * (y * c.z + x); the first c.z columns and rows only, as one
                // invocation reads them all: two whole 3072 x 3072 textures were not finished after 2 s on an Adreno 740 and ended as a GPU hang
layout(local_size_x = 1) in;
layout(set = 0, binding = 0, std430) buffer B { uvec4 v[]; } b;
layout(set = 0, binding = 1, std140) uniform C { ivec4 c; } u;
layout(set = 0, binding = 2) uniform S t0;
#ifndef SIZE
#define SIZE textureSize(t0, u.c.x).xy
#endif
void main() {
    ivec2 n = min(SIZE, ivec2(u.c.z));
    for (int y = 0; y < n.y; y++) for (int x = 0; x < n.x; x++) b.v[y * u.c.z + x] = BITS(FETCH);
}
#endif
#ifdef CSFIRST  // workgroup 0 resets the counter to 100, every workgroup adds one and marks its own word (c.xyz: the workgroups)
layout(local_size_x = 1) in;
layout(set = 0, binding = 0, std430) buffer B { uint count, v[]; } b;
layout(set = 0, binding = 1, std140) uniform C { uvec4 c; } u;
void main() {
    if (gl_WorkGroupID.x + 64u * gl_WorkGroupID.y + 4096u * gl_WorkGroupID.z == 0u) b.count = 100u;
    atomicAdd(b.count, 1u); atomicAdd(b.v[gl_WorkGroupID.x + u.c.x * (gl_WorkGroupID.y + u.c.y * gl_WorkGroupID.z)], 1u);
}
#endif
#ifdef CSROWS   // 64 elements of a buffer texture, c.y + i * c.x each, as the translator reads one it cannot tell from a 1D texture
layout(local_size_x = 1) in;
layout(set = 0, binding = 0, std430) buffer B { uvec4 v[]; } b;
layout(set = 0, binding = 1, std140) uniform C { ivec4 c; } u;
layout(set = 0, binding = 2) uniform sampler2D t0;
void main() { for (int i = 0; i < 64; i++) { int x = u.c.y + i * u.c.x; b.v[i] = floatBitsToUint(texelFetch(t0, ivec2(x & 0x3FFF, int(uint(x) >> 14)), 0)); } }
#endif
#ifdef CSIMAGE  // every texel of image slot 1 becomes twice itself plus its column
layout(local_size_x = 1) in;
layout(set = 0, binding = 0, std430) buffer B { uvec4 v[]; } b;
layout(set = 0, binding = 1, std140) uniform C { ivec4 c; } u;
layout(set = 0, binding = 2, rgba32f) uniform image2D i0;
void main() { ivec2 n = imageSize(i0); for (int y = 0; y < n.y; y++) for (int x = 0; x < n.x; x++) imageStore(i0, ivec2(x, y), imageLoad(i0, ivec2(x, y)) * 2 + float(x)); b.v[0] = uvec4(n, u.c.x, 1); }
#endif
#ifdef CSSAMP   // the texture of slot 0 sampled at 16 coordinates c[i].xyz with compare / level c[i].w
layout(local_size_x = 1) in;
layout(set = 0, binding = 0, std430) buffer B { vec4 v[]; } b;
layout(set = 0, binding = 1, std140) uniform C { vec4 c[16]; } u;
layout(set = 0, binding = 2) uniform sampler2D t0;
void main() { for (int i = 0; i < 16; i++) b.v[i] = textureLod(t0, u.c[i].xy, u.c[i].w); }
#endif
#ifdef CSPOOL   // the width of the texture whose pool ID stands in the storage buffer: a handle the host cannot see
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_EXT_samplerless_texture_functions : require
layout(local_size_x = 1) in;
layout(set = 0, binding = 0, std430) buffer B { uvec4 v[]; } b;
layout(set = 1, binding = 0) uniform texture2D pool[];
void main() { b.v[0] = uvec4(textureSize(pool[b.v[1].x], 0), 0, 0); }
#endif
#ifdef CSPLIST  // 16 texels of the list (buffer texture) whose pool ID is v[1].x, from texel v[1].y on, as the translator reads one
#extension GL_EXT_samplerless_texture_functions : require
layout(local_size_x = 1) in;
layout(set = 0, binding = 0, std430) buffer B { uvec4 v[]; } b;
layout(set = 1, binding = 0) uniform utexture2D pool[1 << 20];
void main() { for (int i = 0; i < 16; i++) { uint x = b.v[1].y + uint(i); b.v[2 + i] = texelFetch(pool[b.v[1].x], ivec2(x & 0x3FFFu, x >> 14u), 0); } b.v[0] = uvec4(textureSize(pool[b.v[1].x], 0), 0, 0); }
#endif
#ifdef CSROW    // a word a workgroup: MUL times the read buffer's, plus c.x, plus what the shader may see of z (0 and 1); for jobs of several shaders between two barriers
layout(local_size_x = 1) in;
layout(set = 0, binding = 0, std430) buffer B { uint v[]; } b;
layout(set = 0, binding = 1, std140) uniform C { ivec4 c; } u;
layout(set = 0, binding = 2, std430) readonly buffer A { uint v[]; } a;
void main() { uint i = gl_WorkGroupID.x + gl_WorkGroupID.y * gl_NumWorkGroups.x; b.v[i] = a.v[i] * MUL + uint(u.c.x) + gl_WorkGroupID.z * 1000u + gl_NumWorkGroups.z * 100000u; }
#endif
