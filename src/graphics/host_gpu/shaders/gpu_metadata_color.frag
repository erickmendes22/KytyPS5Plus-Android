#version 450
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require
layout(location=0) out vec4 output_color;
layout(buffer_reference,std430,buffer_reference_align=16) readonly buffer Result { uvec4 groups; vec4 color; };
layout(push_constant,std430) uniform Params {
    uint64_t metadata; uint64_t result;
    uint words; uint width; uint height; uint mask;
    vec4 colors[6];
} p;
void main() { output_color=Result(p.result).color; }
