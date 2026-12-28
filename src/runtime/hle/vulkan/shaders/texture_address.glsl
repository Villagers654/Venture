// Only Venture-owned upload buffers use this layout. The decoder and BC7
// encoder share the complete push range, so an upload binds no descriptors.
#extension GL_EXT_buffer_reference : require
#ifdef ASTC_INPUT
layout(buffer_reference, std430, buffer_reference_align=16) readonly buffer Source { uvec4 blocks[]; };
#else
layout(buffer_reference, std430, buffer_reference_align=4) readonly buffer Source { uint words[]; };
#endif
layout(buffer_reference, std430, buffer_reference_align=4) writeonly buffer Destination { uint words[]; };

// AddressPush in texture.cpp. Input starts at the first updated block. Rows
// retain the complete compressed mip's pitch, including on a clipped edge.
layout(push_constant, std430) uniform Params {
    uint width, height, format, rowBlocks, footprint, outputModeOrLayer;
#ifdef BC7_OUTPUT
    layout(offset=32) Source inputData;
#else
    layout(offset=24) Source inputData;
#endif
    Destination outputData;
} p;
#define src p.inputData
#define dst p.outputData
