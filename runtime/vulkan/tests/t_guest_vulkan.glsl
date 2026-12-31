// Shaders of t_guest_vulkan.c
//// tri vert
#version 450
layout(location=0) in vec2 pos; layout(location=1) in vec2 uv; layout(location=0) out vec2 v;
layout(set=0,binding=0) uniform U { vec4 tint[2]; vec4 move; } u;
void main() { v = uv; gl_Position = vec4(pos + u.move.xy, 0.5, 1); }
//// tex frag
#version 450
layout(location=0) in vec2 v; layout(location=0) out vec4 o;
layout(set=0,binding=0) uniform U { vec4 tint[2]; vec4 move; } u; layout(set=0,binding=1) uniform sampler2D t;
layout(push_constant) uniform P { int i; } p;
void main() { o = texture(t, v) * u.tint[p.i]; }
//// two frag
#version 450
layout(location=0) in vec2 v; layout(location=0) out vec4 a; layout(location=1) out vec4 b;
void main() { a = vec4(0, 0, 1, 1); b = vec4(0.5, 0.25, 0, 1); }
//// fill comp
#version 450
layout(local_size_x=4) in; layout(set=0,binding=2) buffer B { uint w[]; } b;
void main() { b.w[gl_GlobalInvocationID.x] = gl_GlobalInvocationID.x * 3u + 7u; }
//// late frag
#version 450
layout(constant_id=0) const uint run = 0; layout(location=0) in vec2 v; layout(location=0) out vec4 o;
void main() { o = vec4(run == 0u ? 1 : 0, 0, 1, 1); }
//// later comp
#version 450
layout(constant_id=0) const uint run = 0; layout(local_size_x=4) in; layout(set=0,binding=2) buffer B { uint w[]; } b;
void main() { b.w[gl_GlobalInvocationID.x] = run; }
