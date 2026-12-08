#!/bin/bash
# Transform feedback captures as compute (nvn_spv.c spv_tf_compute, nr_tfc.c): the capture variant of vertex shaders from glslang made into compute shaders, both
#   valid SPIR-V (spirv-val, Vulkan 1.1 and, through the variant of a SPIR-V 1.0 module, Vulkan 1.0), the entry point GLCompute with no Input / Output left but the
#   invocation id; formats it does not decode refused (the vertex route then); then t_tf_compute_vk runs both routes on a Vulkan driver (lavapipe) over the vertex
#   formats it decodes and compares the captured bytes. Needs glslangValidator, spirv-val, spirv-dis (PATH, or TOOLS=<dir>) and Vulkan headers (VULKAN_INC, default
#   the system's):   bash t_tf_compute.sh      (from Windows: wsl -e bash -lc 'VULKAN_INC=/mnt/c/VulkanSDK/<version>/Include bash dm/gfx/tests/t_tf_compute.sh')
set -u
T=${TOOLS:+$TOOLS/}; D=$(mktemp -d -p "${TMPBASE:-/tmp}"); cd "$(dirname "$0")"
cc -O1 -Wall -Wextra -Wno-unused-parameter -I../nvn -o "$D/t" t_tf_compute.c ../nvn/nvn_spv.c || exit 1
cc -O1 -Wall -Wno-unused-parameter -I../nvn ${VULKAN_INC:+-I$VULKAN_INC} -o "$D/tvk" t_tf_compute_vk.c ../nvn/nvn_spv.c ${VULKAN_LIB:--l:libvulkan.so.1} || exit 1
checks=0; fails=0
check() { checks=$((checks + 1)); if eval "$1"; then echo "✓ $2"; else echo "✗ $2"; fails=$((fails + 1)); fi; }
vs() {   # $1 name, $2 input type, $3 extra: four inputs at 0-3 copied to four vec4-sized outputs
cat > "$D/$1.vert" <<EOF
#version 450
layout(location = 0) in $2 a0; layout(location = 1) in $2 a1; layout(location = 2) in $2 a2; layout(location = 3) in $2 a3;
layout(location = 0) out $2 o0; layout(location = 1) out $2 o1; layout(location = 2) out $2 o2; layout(location = 3) out $2 o3;
void main() { o0 = a0; o1 = a1; o2 = a2; o3 = a3 $3; gl_Position = vec4(1.0); }
EOF
"${T}glslangValidator" -V --target-env "${ENV:-vulkan1.1}" -o "$D/$1.spv" "$D/$1.vert" > /dev/null || { echo "✗ $1 does not compile"; fails=$((fails + 1)); }
}
vs vs_f vec4 ""; vs vs_u uvec4 "+ uvec4(gl_VertexIndex, gl_InstanceIndex, 0u, 0u)"; vs vs_i ivec4 ""
cat > "$D/vs_n.vert" <<'EOF'
#version 450
layout(location = 0) in float a0; layout(location = 1) in vec2 a1; layout(location = 2) in vec3 a2; layout(location = 3) in vec4 a3;
layout(location = 0) out vec4 o0; layout(location = 1) out vec4 o1; layout(location = 2) out vec4 o2; layout(location = 3) out vec4 o3;
void main() { o0 = vec4(a0, 0.0, 0.0, 0.0); o1 = vec4(a1, 0.0, 0.0); o2 = vec4(a2, 0.0); o3 = a3; gl_Position = a3; }
EOF
"${T}glslangValidator" -V --target-env vulkan1.1 -o "$D/vs_n.spv" "$D/vs_n.vert" > /dev/null || { echo "✗ vs_n does not compile"; fails=$((fails + 1)); }
ENV=vulkan1.0 vs vs_f10 vec4 ""
"$D/t" "$D/vs_f.spv" "$D/f.tf.spv" "$D/f.c.spv" "0,4;1,4;2,4;3,4" "0:37:0:20:0,1:38:4:20:0,2:20:9:20:0,3:15:0:0:0:zero"; rc=$?
check '[ $rc = 0 ] && "${T}spirv-val" --target-env vulkan1.1 "$D/f.c.spv"' "a capture of four float inputs (one unbound) as compute: made and valid"
check '"${T}spirv-dis" "$D/f.c.spv" | grep -q "OpEntryPoint GLCompute %main \"main\" %gl_GlobalInvocationID$" && "${T}spirv-dis" "$D/f.c.spv" | grep -q "LocalSize 64 1 1" && ! "${T}spirv-dis" "$D/f.c.spv" | grep -q "OpTypePointer Output"' \
      "GLCompute 64 x 1 x 1, the invocation id its only interface (SPIR-V 1.3), no Output storage left"
check '! "${T}spirv-dis" "$D/f.c.spv" | grep -qE "BuiltIn (Position|VertexIndex)|Location"' "no vertex built-ins or locations left"
"$D/t" "$D/vs_f10.spv" "$D/f10.tf.spv" "$D/f10.c.spv" "0,4;1,4;2,4;3,4" "0:106:0:48:0,1:97:12:48:0,2:91:20:48:0,3:41:28:48:1:inst"; rc=$?
check '[ $rc = 0 ] && "${T}spirv-val" --target-env vulkan1.0 "$D/f10.c.spv"' "from SPIR-V 1.0 (a Vulkan 1.0 GPU: storage buffers as Uniform + BufferBlock): valid, two streams, half floats (the GLSL.std.450 import)"
"$D/t" "$D/vs_f.spv" "$D/x.tf.spv" "$D/x.c.spv" "0,4;1,4;2,4;3,4" "0:44:0:20:0"; rc=$?
check '[ $rc = 3 ]' "a format it does not decode (B8G8R8A8) is refused: the vertex route keeps that capture"
"$D/t" "$D/vs_f.spv" "$D/x.tf.spv" "$D/x.c.spv" "0,4;1,4;2,4;3,4" "0:37:0:20:4"; rc=$?
check '[ $rc = 3 ]' "a stream slot past 3 is refused"
VK_ICD_FILENAMES=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json} "$D/tvk" "$D/vs_f.spv" "$D/vs_u.spv" "$D/vs_i.spv" "$D/vs_n.spv"; rc=$?
check '[ $rc = 0 ]' "both routes capture the same bytes on the Vulkan driver"
echo "$checks checks, $fails failed"; rm -rf "$D"; [ $fails = 0 ]
