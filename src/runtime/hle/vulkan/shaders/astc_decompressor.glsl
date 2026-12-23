// Each 64-lane workgroup handles one ASTC block. All lanes initialize
// the same block and call prepareAstcBlock(srgb). Synchronize the group
// with barrier() before calling astcDecodeTexel for each covered texel.
//
////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Please refer for the ASTC spec for all the details:
// https://www.khronos.org/registry/OpenGL/extensions/KHR/KHR_texture_compression_astc_hdr.txt
//
//
// Quick reminder of an ASTC block layout
// --------------------------------------
//
// Each ASTC block is 128 bits. From top to bottom (from bit 127 to bit 0), we have:
//    1. weight data (24 - 96 bits). Starts at bit 127 and grows down. (So it needs to be reversed)
//    2. extra CEM data. 0 bits if only 1 partition OR if CEM selector value in bits [24:23] is 00,
//       otherwise 2, 5 or 8 bits for 2, 3, or 4 partitions respectively.
//    3. color component selector (CCS) - 2 bits if dual plane is active, otherwise 0 bits.
//    4. Color endpoint data - variable length
//    5. CEM                 4 bits if single partition, else 6 bits.
//    6. partition seed     10 bits (13-22) - only if more than 1 partition
//    7. partition count     2 bits (11-12)
//    8. block mode         11 bits ( 0-10)
//
// Optimization ideas
// ------------------
//
//   1. Use a uniform buffer instead of static arrays to load the tables in AstcLookupTables.glsl
//   2. Investigate using SSBO or sampled image instead of storage image for the input.
//   3. Make decodeTrit() / decodeQuint() return a pair of values, since we always need at least 2
//   4. Look into which queue we use to run the shader, some GPUs may have a separate compute queue.
//
// Missing features
// ----------------
//
//   1. Make sure we cover all the cases where we should return the error color? See section C.2.24
//      Illegal Encodings for the full list.
//   2. Add support for 3D slices.
//   3. HDR endpoint modes and void extents are ported from Arm astcenc.

#include "astc_lookup_tables.glsl"

const uvec4 kErrorColor = uvec4(65535, 0, 65535, 65535);  // beautiful magenta, as per the spec

// Global variables ////////////////////////////////////////////////////////////////////////////////

uvec4 astcBlock;       // Full ASTC block data
uvec2 blockSize;       // Size of the ASTC block
bool astcHdr;          // HDR profile (SFLOAT formats): astcDecodeTexel returns FP16 bits.
bool decodeError;      // True if there's an error in the block.
bool voidExtent;       // True if void-extent block (all pixels are the same color)
bool dualPlane;        // True for dual plane blocks (a block with 2 sets of weights)
uvec2 weightGridSize;  // Width and height of the weight grid. Always <= blockSize.
uint numWeights;       // Number of weights
uvec3 weightEncoding;  // Number of trits (x), quints (y) and bits (z) to encode the weights.
uint weightDataSize;   // Size of the weight data in bits
uint numPartitions;    // Number of partitions (1-4)
uint partitionSeed;    // Determines which partition pattern we use (10 bits)

////////////////////////////////////////////////////////////////////////////////////////////////////

// Returns the number of bits needed to encode `numVals` values using a given encoding.
// encoding: number of trits (x), quints (y) and bits (z) used for the encoding.
uint getEncodingSize(uint numVals, uvec3 encoding) {
    // See section C.2.22.
    uvec2 tqBits = (numVals * encoding.xy * uvec2(8, 7) + uvec2(4, 2)) / uvec2(5, 3);
    return numVals * encoding.z + (tqBits.x + tqBits.y);
}

// This function sets all the global variables above
void astcDecoderInitialize(uvec4 blockData, uvec2 blockSize_, bool hdr) {
    astcBlock = blockData;
    blockSize = blockSize_;
    astcHdr = hdr;
    decodeError = false;

    voidExtent = (astcBlock[3] & 0x1FF) == 0x1FC;
    if (voidExtent) {
        // 2D void extent: reserved bits are 11; the FP16 flag needs the HDR profile.
        decodeError = (astcBlock[3] & (hdr ? 0xc00u : 0xe00u)) != 0xc00u;
        return;
    }

    const uint bits01 = bitfieldExtract(astcBlock[3], 0, 2);
    const uint bits23 = bitfieldExtract(astcBlock[3], 2, 2);
    const uint bit4 = bitfieldExtract(astcBlock[3], 4, 1);
    const uint bits56 = bitfieldExtract(astcBlock[3], 5, 2);
    const uint bits78 = bitfieldExtract(astcBlock[3], 7, 2);

    uint r;
    uint h = bitfieldExtract(astcBlock[3], 9, 1);
    dualPlane = bool(bitfieldExtract(astcBlock[3], 10, 1));

    // Refer to "Table C.2.8 - 2D Block Mode Layout"
    if (bits01 == 0) {
        r = bits23 << 1 | bit4;
        switch (bits78) {
            case 0:
                weightGridSize = uvec2(12, bits56 + 2);
                break;
            case 1:
                weightGridSize = uvec2(bits56 + 2, 12);
                break;
            case 2:
                weightGridSize = uvec2(bits56 + 6, bitfieldExtract(astcBlock[3], 9, 2) + 6);
                dualPlane = false;
                h = 0;
                break;
            case 3:
                if (bits56 == 0) {
                    weightGridSize = uvec2(6, 10);
                } else if (bits56 == 1) {
                    weightGridSize = uvec2(10, 6);
                } else {
                    decodeError = true;
                    return;
                }
        }
    } else {
        r = bits01 << 1 | bit4;
        switch (bits23) {
            case 0:
                weightGridSize = uvec2(bits78 + 4, bits56 + 2);
                break;
            case 1:
                weightGridSize = uvec2(bits78 + 8, bits56 + 2);
                break;
            case 2:
                weightGridSize = uvec2(bits56 + 2, bits78 + 8);
                break;
            case 3:
                if (bits78 >> 1 == 0) {
                    weightGridSize = uvec2(bits56 + 2, (bits78 & 1) + 6);
                } else {
                    weightGridSize = uvec2((bits78 & 1) + 2, bits56 + 2);
                }
        }
    }

    if (any(greaterThan(weightGridSize, blockSize))) {
        decodeError = true;
        return;
    }

    // weigths
    weightEncoding = kWeightEncodings[h << 3 | r];
    numWeights = (weightGridSize.x * weightGridSize.y) << int(dualPlane);
    weightDataSize = getEncodingSize(numWeights, weightEncoding);
    if (weightDataSize < 24 || weightDataSize > 96 || numWeights > 64) {
        decodeError = true;
        return;
    }

    numPartitions = bitfieldExtract(astcBlock[3], 11, 2) + 1;
    partitionSeed = bitfieldExtract(astcBlock[3], 13, 10);

    if (dualPlane && numPartitions == 4) {
        decodeError = true;
        return;
    }
}

// Extracts a range of bits from a uvec4, treating it as a single 128-bit field.
// offset: index of the first bit to extract (0-127).
// numBits: number of bits to extract. (0-32). If numBits is 0, this returns 0.
// Result is undefined if offset >= 128 or offset + numBits > 128
uint extractBits(uvec4 data, uint offset, uint numBits) {
    if (numBits == 0) return 0;

    const uint i = 3 - offset / 32;
    const uint j = 3 - (offset + numBits - 1) / 32;
    const uint start = offset & 31;
    if (i == j) {
        // All the bits to extract are located on the same component of the vector
        return bitfieldExtract(data[i], int(start), int(numBits));
    } else {
        uint numLowBits = 32 - start;
        uint lowBits = bitfieldExtract(data[i], int(start), int(numLowBits));
        uint highBits = bitfieldExtract(data[j], 0, int(numBits - numLowBits));
        return (highBits << numLowBits) | lowBits;
    }
}

// Returns the CEM, a number between 0 and 15 that determines how the endpoints are encoded.
// Also sets a couple of output parameters:
// - startOfExtraCem: bit position of the start of the extra CEM
// - totalEndpoints: number of endpoints in the block, for all partitions.
// - baseEndpointIndex: index of the first endpoint for this partition
// Refer to "Section C.2.11  Color Endpoint Mode" for decoding details
uint decodeCEM(uint partitionIndex, out uint startOfExtraCem, out uint totalEndpoints,
               out uint baseEndpointIndex) {
    if (numPartitions == 1) {
        startOfExtraCem = 128 - weightDataSize;
        const uint cem = bitfieldExtract(astcBlock[3], 13, 4);
        totalEndpoints = 2 * (cem >> 2) + 2;
        baseEndpointIndex = 0;
        return cem;
    } else {
        const uint cemSelector = bitfieldExtract(astcBlock[3], 23, 2);
        const uint baseCem = bitfieldExtract(astcBlock[3], 25, 4);

        if (cemSelector == 0) {
            // We're in the multi-partition, single CEM case
            startOfExtraCem = 128 - weightDataSize;
            const uint endpointsPerPartition = 2 * (baseCem >> 2) + 2;
            totalEndpoints = endpointsPerPartition * numPartitions;
            baseEndpointIndex = endpointsPerPartition * partitionIndex;
            return baseCem;
        } else {
            // Refer to "Figure C.4" for the details of the encoding here.

            // Size in bits of the extra CEM data, which is located right after the weight data.
            const uint sizeOfExtraCem = 3 * numPartitions - 4;
            startOfExtraCem = 128 - weightDataSize - sizeOfExtraCem;

            // Extract the extra CEM data
            const uint extraCem = extractBits(astcBlock, startOfExtraCem, sizeOfExtraCem);
            const uint fullCem = extraCem << 4 | baseCem;

            const uint mValue =
                bitfieldExtract(fullCem, int(2 * partitionIndex + numPartitions), 2);
            const uint cValues = bitfieldExtract(fullCem, 0, int(numPartitions));

            // TODO(gregschlom): investigate whether a couple of small lookup tables would be more
            // efficient here.
            totalEndpoints = 2 * (cemSelector * numPartitions + bitCount(cValues));
            baseEndpointIndex = 2 * (cemSelector * partitionIndex +
                                     bitCount(bitfieldExtract(cValues, 0, int(partitionIndex))));
            uint baseClass = cemSelector - 1 + bitfieldExtract(cValues, int(partitionIndex), 1);
            return baseClass << 2 | mValue;
        }
    }
}

// Decodes a single trit within a block of 5.
// offset: bit offset where the block of trits starts, within the 128 bits of data
// numBits: how many bits are used to encode the LSB (0-6)
// i: index of the trit within the block (0-4)
// See section "C.2.12  Integer Sequence Encoding"
uint decodeTrit(uvec4 data, uint offset, uint numBits, uint i) {
    const int inumBits = int(numBits);

    // In the largest encoding possible (1 trit + 6 bits), the block is 38 bits long (5 * 6 + 8).
    // Since this wouldn't fit in 32 bits, we extract the low bits for the trit index 0 separately,
    // this way we only need at most 4 * 6 + 8 = 32 bits, which fits perfectly.
    const uint block = extractBits(data, offset + numBits, 4 * numBits + 8);

    // Extract the 8 bits that encode the pack of 5 trits
    // TODO(gregschlom): Optimization idea: if numbits == 0, then packedTrits = block. Worth doing?
    const uint packedTrits = bitfieldExtract(block, 0, 2) |
                             bitfieldExtract(block, 1 * inumBits + 2, 2) << 2 |
                             bitfieldExtract(block, 2 * inumBits + 4, 1) << 4 |
                             bitfieldExtract(block, 3 * inumBits + 5, 2) << 5 |
                             bitfieldExtract(block, 4 * inumBits + 7, 1) << 7;

    // Extract the LSB
    uint lowBits;
    if (i == 0) {
        lowBits = extractBits(data, offset, numBits);
    } else {
        const int j = int(i) - 1;
        const ivec4 deltas = {2, 4, 5, 7};
        lowBits = bitfieldExtract(block, j * inumBits + deltas[j], inumBits);
    }

    // C.2.12: the escape pattern encodes two high trits of 2 and
    // moves the upper three bits into the low trit group.
    const bool escape = (packedTrits & 28u) == 28u;
    const uint low = escape ? (packedTrits & 3u) | ((packedTrits >> 3u) & 28u) : packedTrits & 31u;
    const uint high = packedTrits >> 5u;
    const uint pair = escape ? 10u : (high & 3u) == 3u ? 8u + (high >> 2u) : high;
    const uint decoded = kLowTrits[low] | (pair << 6u);
    return bitfieldExtract(decoded, 2 * int(i), 2) << numBits | lowBits;
}

// Decodes a single quint within a block of 3.
// offset: bit offset where the block of quint starts, within the 128 bits of data
// numBits: how many bits are used to encode the LSB (0-5)
// i: index of the quint within the block (0-2)
// See section "C.2.12  Integer Sequence Encoding"
uint decodeQuint(uvec4 data, uint offset, uint numBits, uint i) {
    const int inumBits = int(numBits);

    // Note that we don't have the same size issue as trits (see above), since the largest encoding
    // here is 1 quint and 5 bits, which is 3 * 5 + 7 = 22 bits long
    const uint block = extractBits(data, offset, 3 * numBits + 7);

    // Extract the 7 bits that encode the pack of 3 quints
    const uint packedQuints = bitfieldExtract(block, inumBits, 3) |
                              bitfieldExtract(block, 2 * inumBits + 3, 2) << 3 |
                              bitfieldExtract(block, 3 * inumBits + 5, 2) << 5;

    // Extract the LSB
    const ivec3 deltas = {0, 3, 5};
    const uint lowBits = bitfieldExtract(block, int(i) * inumBits + deltas[i], inumBits);

    // C.2.12: codes 5-7 signal a quint of 4. Pack the result
    // into three 3-bit fields for the extraction below. The all-4
    // pattern is 292 = (4 << 6) | (4 << 3) | 4.
    const uint code = packedQuints & 7u;
    const uint mid = (packedQuints >> 3u) & 3u;
    const uint high = packedQuints >> 5u;
    uint decoded = (high << 6u) | (mid << 3u) | code;
    if (code == 5u) decoded = (high << 6u) | (4u << 3u) | mid;
    if (code >= 6u) {
        if (high == 0u) decoded = code == 7u ? 292u : (mid << 6u) | (4u << 3u) | 4u;
        else if (high == 1u) decoded = (4u << 6u) | (code == 7u ? (4u << 3u) | mid : (mid << 3u) | 4u);
        else decoded = (4u << 6u) | (mid << 3u) | ((3u - high) << 1u) | (code & 1u);
    }
    return bitfieldExtract(decoded, 3 * int(i), 3) << numBits | lowBits;
}

uint decode1Weight(uvec4 weightData, uvec3 encoding, uint numWeights, uint index) {
    if (index >= numWeights) return 0;

    uint numBits = encoding.z;

    if (encoding.x == 1) {
        // 1 trit
        uint offset = (index / 5) * (5 * numBits + 8);
        uint w = decodeTrit(weightData, offset, numBits, index % 5);
        return kUnquantTritWeightMap[3 * ((1 << numBits) - 1) + w];
    } else if (encoding.y == 1) {
        // 1 quint
        uint offset = (index / 3) * (3 * numBits + 7);
        uint w = decodeQuint(weightData, offset, numBits, index % 3);
        return kUnquantQuintWeightMap[5 * ((1 << numBits) - 1) + w];
    } else {
        // only bits, no trits or quints. We can have between 1 and 6 bits.
        uint offset = index * numBits;
        uint w = extractBits(weightData, offset, numBits);

        // The first number in the table is the multiplication factor: 63 / (2^numBits - 1)
        // The second number is a shift factor to adjust when the previous result isn't an integer.
        const uvec2 kUnquantTable[] = {{63, 8}, {21, 8}, {9, 8}, {4, 2}, {2, 4}, {1, 8}};
        const uvec2 unquant = kUnquantTable[numBits - 1];
        w = w * unquant.x | w >> unquant.y;
        if (w > 32) w += 1;
        return w;
    }
}

// One workgroup owns one ASTC block. The grid has at most 64 weights
// including both planes. Boundary interpolation can refer to a neighbour
// outside the grid with zero coefficient.
shared uint grid[64];
uint gridWeight(uint index) {
    return index < numWeights ? grid[index] : 0u;
}

uint interpolateWeights(uint index, uint gridWidth, uint stride, uint offset, uvec2 fractionalPart) {
    uvec4 indices = stride * (uvec4(index) + uvec4(0, 1, gridWidth, gridWidth + 1)) + offset;
    uvec4 weights = uvec4(gridWeight(indices.x), gridWeight(indices.y),
                          gridWeight(indices.z), gridWeight(indices.w));

    uint w11 = (fractionalPart.x * fractionalPart.y + 8) >> 4;
    uvec4 factors = uvec4(16 - fractionalPart.x - fractionalPart.y + w11,  // w00
                          fractionalPart.x - w11,                          // w01
                          fractionalPart.y - w11,                          // w10
                          w11);                                            // w11

    return uint(dot(weights, factors) + 8) >> 4;  // this is what the spec calls "effective weight"
}

uvec2 decodeWeights(const uvec2 posInBlock) {
    // Refer to "C.2.18  Weight Infill to interpolate between 4 grid points"

    // TODO(gregschlom): The spec says: "since the block dimensions are constrained, these are
    // easily looked up in a table." - Is it worth doing?
    uvec2 scaleFactor = (1024 + blockSize / 2) / (blockSize - 1);

    uvec2 homogeneousCoords = posInBlock * scaleFactor;
    uvec2 gridCoords = (homogeneousCoords * (weightGridSize - 1) + 32) >> 6;
    uvec2 integralPart = gridCoords >> 4;
    uvec2 fractionalPart = gridCoords & 0xf;

    uint gridWidth = weightGridSize.x;
    uint v0 = integralPart.y * gridWidth + integralPart.x;

    uvec2 weights = uvec2(0);
    weights.x = interpolateWeights(v0, gridWidth,
                                   1 << int(dualPlane), 0, fractionalPart);
    if (dualPlane) {
        weights.y = interpolateWeights(v0, gridWidth, 2, 1,
                                       fractionalPart);
    }
    return weights;
}

uint hash52(uint p) {
    p ^= p >> 15;
    p -= p << 17;
    p += p << 7;
    p += p << 4;
    p ^= p >> 5;
    p += p << 16;
    p ^= p >> 7;
    p ^= p >> 3;
    p ^= p << 6;
    p ^= p >> 17;
    return p;
}

uint selectPartition(uint seed, uvec2 pos, uint numPartitions) {
    if (numPartitions == 1) {
        return 0;
    }
    if (blockSize.x * blockSize.y < 31) {
        pos <<= 1;
    }
    seed = 1024 * numPartitions + (seed - 1024);
    uint rnum = hash52(seed);
    // TODO(gregschlom): micro-optimization: could repetedly halve the bits to extract them in 6
    // calls to bitfieldExtract instead of 8.
    uvec4 seedA = uvec4(bitfieldExtract(rnum, 0, 4), bitfieldExtract(rnum, 4, 4),
                        bitfieldExtract(rnum, 8, 4), bitfieldExtract(rnum, 12, 4));
    uvec4 seedB = uvec4(bitfieldExtract(rnum, 16, 4), bitfieldExtract(rnum, 20, 4),
                        bitfieldExtract(rnum, 24, 4), bitfieldExtract(rnum, 28, 4));

    seedA = seedA * seedA;
    seedB = seedB * seedB;

    uvec2 shifts1 = uvec2((seed & 2) != 0 ? 4 : 5, numPartitions == 3 ? 6 : 5);
    uvec4 shifts2 = (seed & 1) != 0 ? shifts1.xyxy : shifts1.yxyx;

    seedA >>= shifts2;
    seedB >>= shifts2;

    // Note: this could be implemented as matrix multiplication, but we'd have to use floats and I'm
    // not sure if the values are always small enough to stay accurate.
    uvec4 result =
        uvec4(dot(seedA.xy, pos), dot(seedA.zw, pos), dot(seedB.xy, pos), dot(seedB.zw, pos)) +
        (uvec4(rnum) >> uvec4(14, 10, 6, 2));

    result &= uvec4(0x3F);

    if (numPartitions == 2) {
        result.zw = uvec2(0);
    } else if (numPartitions == 3) {
        result.w = 0;
    }

    // Return the index of the largest component in `result`
    if (all(greaterThanEqual(uvec3(result.x), result.yzw))) {
        return 0;
    } else if (all(greaterThanEqual(uvec2(result.y), result.zw))) {
        return 1;
    } else if (result.z >= result.w) {
        return 2;
    } else {
        return 3;
    }
}

uvec3 getEndpointEncoding(uint availableEndpointBits, uint numEndpoints, out uint actualSize) {
    // This implements the algorithm described in section "C.2.22  Data Size Determination"
    // TODO(gregschlom): This could be implemented with a lookup table instead. Or we could use a
    // binary search but not sure if worth it due to the extra cost of branching.
    for (uint i = 0; i < kColorEncodings.length(); ++i) {
        uvec3 encoding = kColorEncodings[i];
        actualSize = getEncodingSize(numEndpoints, encoding);
        if (actualSize <= availableEndpointBits) {
            return encoding;
        }
    }
    return uvec3(0);  // this should never happen
}

ivec4 blueContract(ivec4 v) { return ivec4((v.r + v.b) >> 1, (v.g + v.b) >> 1, v.ba); }

int sum(ivec3 v) { return v.x + v.y + v.z; }

void bitTransferSigned(inout ivec4 a, inout ivec4 b) {
    b >>= 1;
    b |= a & 0x80;
    a >>= 1;
    a &= 0x3f;
    // This is equivalent to: "if ((a & 0x20) != 0) a -= 0x40;" in the spec. It treats "a" as a
    // 6-bit signed integer, converting it from (0, 63) to (-32, 31)
    a = bitfieldExtract(a, 0, 6);
}

// Decodes the endpoints and writes them to ep0 and ep1.
// vA: even-numbered values in the spec (ie: v0, v2, v4 and v6)
// vB: odd-numbered values in the spec (ie: v1, v3, v5 and v7)
// mode: the CEM (color endpoint mode)
// HDR modes are decoded by decodeHdrEndpoints.
void decodeEndpoints(ivec4 vA, ivec4 vB, uint mode, out uvec4 ep0, out uvec4 ep1) {
    switch (mode) {
        case 0:  // LDR luminance only, direct
            ep0 = uvec4(vA.xxx, 255);
            ep1 = uvec4(vB.xxx, 255);
            return;

        case 1: {  // LDR luminance only, base + offset
            const int l0 = (vA.x >> 2) | (vB.x & 0xC0);
            const int l1 = min(l0 + (vB.x & 0x3F), 255);
            ep0 = uvec4(uvec3(l0), 255);
            ep1 = uvec4(uvec3(l1), 255);
            return;
        }

        case 4:  // LDR luminance + alpha, direct
            ep0 = vA.xxxy;
            ep1 = vB.xxxy;
            return;

        case 5:  // LDR luminance + alpha, base + offset
            bitTransferSigned(vB, vA);
            ep0 = clamp(vA.xxxy, 0, 255);
            ep1 = clamp(vA.xxxy + vB.xxxy, 0, 255);
            return;

        case 6:  // LDR RGB, base + scale
            ep1 = uvec4(vA.x, vB.x, vA.y, 255);
            ep0 = uvec4((ep1.rgb * vB.y) >> 8, 255);
            return;

        case 10:  //  LDR RGB, base + scale, plus alphas
            ep1 = uvec4(vA.x, vB.x, vA.y, vB.z);
            ep0 = uvec4((ep1.rgb * vB.y) >> 8, vA.z);
            return;

        case 8:  // LDR RGB, direct
            vA.a = 255;
            vB.a = 255;
        case 12:  // LDR RGBA, direct
            if (sum(vB.rgb) >= sum(vA.rgb)) {
                ep0 = vA;
                ep1 = vB;
            } else {
                ep0 = blueContract(vB);
                ep1 = blueContract(vA);
            }
            return;

        case 9:  // LDR RGB, base + offset
            // We will end up with vA.a = 255 and vB.a = 0 after calling bitTransferSigned(vB, vA)
            vA.a = 255;
            vB.a = -128;
        case 13:  // LDR RGBA, base + offset
            bitTransferSigned(vB, vA);
            if (sum(vB.rgb) >= 0) {
                ep0 = clamp(vA, 0, 255);
                ep1 = clamp(vA + vB, 0, 255);
            } else {
                ep0 = clamp(blueContract(vA + vB), 0, 255);
                ep1 = clamp(blueContract(vA), 0, 255);
            }
            return;

        default:
            // Unimplemented color encoding. (HDR)
            ep0 = uvec4(0);
            ep1 = uvec4(0);
    }
}

// HDR endpoint unpacking, ported from Arm astcenc Source/astcenc_color_unquantize.cpp.
// Results are 16-bit: 12-bit LNS values shifted left by 4; 0x7800 is LNS 1.0.
void hdrRgboUnpack(int v0, int v1, int v2, int v3, out uvec4 ep0, out uvec4 ep1) {
    int modeval = ((v0 & 0xC0) >> 6) | (((v1 & 0x80) >> 7) << 2) | (((v2 & 0x80) >> 7) << 3);
    int majcomp, mode;
    if ((modeval & 0xC) != 0xC) {
        majcomp = modeval >> 2;
        mode = modeval & 3;
    } else if (modeval != 0xF) {
        majcomp = modeval & 3;
        mode = 4;
    } else {
        majcomp = 0;
        mode = 5;
    }
    int red = v0 & 0x3F, green = v1 & 0x1F, blue = v2 & 0x1F, scale = v3 & 0x1F;
    int bit0 = (v1 >> 6) & 1, bit1 = (v1 >> 5) & 1, bit2 = (v2 >> 6) & 1, bit3 = (v2 >> 5) & 1;
    int bit4 = (v3 >> 7) & 1, bit5 = (v3 >> 6) & 1, bit6 = (v3 >> 5) & 1;
    int ohcomp = 1 << mode;
    if ((ohcomp & 0x30) != 0) green |= bit0 << 6;
    if ((ohcomp & 0x3A) != 0) green |= bit1 << 5;
    if ((ohcomp & 0x30) != 0) blue |= bit2 << 6;
    if ((ohcomp & 0x3A) != 0) blue |= bit3 << 5;
    if ((ohcomp & 0x3D) != 0) scale |= bit6 << 5;
    if ((ohcomp & 0x2D) != 0) scale |= bit5 << 6;
    if ((ohcomp & 0x04) != 0) scale |= bit4 << 7;
    if ((ohcomp & 0x3B) != 0) red |= bit4 << 6;
    if ((ohcomp & 0x04) != 0) red |= bit3 << 6;
    if ((ohcomp & 0x10) != 0) red |= bit5 << 7;
    if ((ohcomp & 0x0F) != 0) red |= bit2 << 7;
    if ((ohcomp & 0x05) != 0) red |= bit1 << 8;
    if ((ohcomp & 0x0A) != 0) red |= bit0 << 8;
    if ((ohcomp & 0x05) != 0) red |= bit0 << 9;
    if ((ohcomp & 0x02) != 0) red |= bit6 << 9;
    if ((ohcomp & 0x01) != 0) red |= bit3 << 10;
    if ((ohcomp & 0x02) != 0) red |= bit5 << 10;
    const int shamts[6] = int[6](1, 1, 2, 3, 4, 5);
    int shamt = shamts[mode];
    red <<= shamt;
    green <<= shamt;
    blue <<= shamt;
    scale <<= shamt;
    // Modes 0 to 4 store green and blue as differences from red.
    if (mode != 5) {
        green = red - green;
        blue = red - blue;
    }
    ivec3 c1 = ivec3(red, green, blue);
    if (majcomp == 1) c1 = c1.grb;
    else if (majcomp == 2) c1 = c1.bgr;
    ivec3 c0 = max(c1 - scale, 0);
    c1 = max(c1, 0);
    ep0 = uvec4(uvec3(c0) << 4, 0x7800u);
    ep1 = uvec4(uvec3(c1) << 4, 0x7800u);
}

void hdrRgbUnpack(int v0, int v1, int v2, int v3, int v4, int v5, out uvec4 ep0, out uvec4 ep1) {
    int modeval = ((v1 & 0x80) >> 7) | (((v2 & 0x80) >> 7) << 1) | (((v3 & 0x80) >> 7) << 2);
    int majcomp = ((v4 & 0x80) >> 7) | (((v5 & 0x80) >> 7) << 1);
    if (majcomp == 3) {
        ep0 = uvec4(v0 << 8, v2 << 8, (v4 & 0x7F) << 9, 0x7800);
        ep1 = uvec4(v1 << 8, v3 << 8, (v5 & 0x7F) << 9, 0x7800);
        return;
    }
    int a = v0 | ((v1 & 0x40) << 2);
    int b0 = v2 & 0x3f, b1 = v3 & 0x3f, c = v1 & 0x3f, d0 = v4 & 0x7f, d1 = v5 & 0x7f;
    const int dbitsTable[8] = int[8](7, 6, 7, 6, 5, 6, 5, 6);
    int dbits = dbitsTable[modeval];
    int bit0 = (v2 >> 6) & 1, bit1 = (v3 >> 6) & 1, bit2 = (v4 >> 6) & 1;
    int bit3 = (v5 >> 6) & 1, bit4 = (v4 >> 5) & 1, bit5 = (v5 >> 5) & 1;
    int ohmod = 1 << modeval;
    if ((ohmod & 0xA4) != 0) a |= bit0 << 9;
    if ((ohmod & 0x8) != 0) a |= bit2 << 9;
    if ((ohmod & 0x50) != 0) a |= bit4 << 9;
    if ((ohmod & 0x50) != 0) a |= bit5 << 10;
    if ((ohmod & 0xA0) != 0) a |= bit1 << 10;
    if ((ohmod & 0xC0) != 0) a |= bit2 << 11;
    if ((ohmod & 0x4) != 0) c |= bit1 << 6;
    if ((ohmod & 0xE8) != 0) c |= bit3 << 6;
    if ((ohmod & 0x20) != 0) c |= bit2 << 7;
    if ((ohmod & 0x5B) != 0) {
        b0 |= bit0 << 6;
        b1 |= bit1 << 6;
    }
    if ((ohmod & 0x12) != 0) {
        b0 |= bit2 << 7;
        b1 |= bit3 << 7;
    }
    if ((ohmod & 0xAF) != 0) {
        d0 |= bit4 << 5;
        d1 |= bit5 << 5;
    }
    if ((ohmod & 0x5) != 0) {
        d0 |= bit2 << 6;
        d1 |= bit3 << 6;
    }
    // Signed extraction sign-extends d0 and d1.
    d0 = bitfieldExtract(d0, 0, dbits);
    d1 = bitfieldExtract(d1, 0, dbits);
    int shamt = (modeval >> 1) ^ 3;
    a <<= shamt;
    b0 <<= shamt;
    b1 <<= shamt;
    c <<= shamt;
    d0 <<= shamt;
    d1 <<= shamt;
    ivec3 e0 = clamp(ivec3(a - c, a - b0 - c - d0, a - b1 - c - d1), 0, 4095);
    ivec3 e1 = clamp(ivec3(a, a - b0, a - b1), 0, 4095);
    if (majcomp == 1) {
        e0 = e0.grb;
        e1 = e1.grb;
    } else if (majcomp == 2) {
        e0 = e0.bgr;
        e1 = e1.bgr;
    }
    ep0 = uvec4(uvec3(e0) << 4, 0x7800u);
    ep1 = uvec4(uvec3(e1) << 4, 0x7800u);
}

void hdrAlphaUnpack(int v6, int v7, out uint a0, out uint a1) {
    int selector = ((v6 >> 7) & 1) | ((v7 >> 6) & 2);
    v6 &= 0x7F;
    v7 &= 0x7F;
    if (selector == 3) {
        v6 <<= 5;
        v7 <<= 5;
    } else {
        v6 |= (v7 << (selector + 1)) & 0x780;
        v7 &= 0x3f >> selector;
        v7 ^= 32 >> selector;
        v7 -= 32 >> selector;
        v6 <<= 4 - selector;
        v7 <<= 4 - selector;
        v7 = clamp(v7 + v6, 0, 0xFFF);
    }
    a0 = uint(v6) << 4;
    a1 = uint(v7) << 4;
}

// vA, vB as for decodeEndpoints; lns marks the channels holding LNS values.
void decodeHdrEndpoints(ivec4 vA, ivec4 vB, uint mode, out uvec4 ep0, out uvec4 ep1, out bvec4 lns) {
    lns = bvec4(true);
    switch (mode) {
        case 2u: {  // HDR luminance, large range
            int y0, y1;
            if (vB.x >= vA.x) {
                y0 = vA.x << 4;
                y1 = vB.x << 4;
            } else {
                y0 = (vB.x << 4) + 8;
                y1 = (vA.x << 4) - 8;
            }
            ep0 = uvec4(uvec3(y0 << 4), 0x7800u);
            ep1 = uvec4(uvec3(y1 << 4), 0x7800u);
            return;
        }
        case 3u: {  // HDR luminance, small range
            int y0, y1;
            if ((vA.x & 0x80) != 0) {
                y0 = ((vB.x & 0xE0) << 4) | ((vA.x & 0x7F) << 2);
                y1 = (vB.x & 0x1F) << 2;
            } else {
                y0 = ((vB.x & 0xF0) << 4) | ((vA.x & 0x7F) << 1);
                y1 = (vB.x & 0xF) << 1;
            }
            y1 = min(y1 + y0, 0xFFF);
            ep0 = uvec4(uvec3(y0 << 4), 0x7800u);
            ep1 = uvec4(uvec3(y1 << 4), 0x7800u);
            return;
        }
        case 7u:  // HDR RGB, base + scale
            hdrRgboUnpack(vA.x, vB.x, vA.y, vB.y, ep0, ep1);
            return;
        case 11u:  // HDR RGB, direct
            hdrRgbUnpack(vA.x, vB.x, vA.y, vB.y, vA.z, vB.z, ep0, ep1);
            return;
        case 14u:  // HDR RGB, direct, plus LDR alpha
            hdrRgbUnpack(vA.x, vB.x, vA.y, vB.y, vA.z, vB.z, ep0, ep1);
            ep0.a = uint(vA.w);
            ep1.a = uint(vB.w);
            lns.a = false;
            return;
        default:  // 15: HDR RGBA, direct
            hdrRgbUnpack(vA.x, vB.x, vA.y, vB.y, vA.z, vB.z, ep0, ep1);
            hdrAlphaUnpack(vA.w, vB.w, ep0.a, ep1.a);
            return;
    }
}

// ASTC's required float16 decode truncates UNORM16, rather than rounding a
// normalized float to nearest half. Arm astcenc unorm16_to_sf16 is the oracle.
uint unorm16ToHalf(uint value) {
    if (value == 65535u) return 0x3c00u;
    if (value < 4u) return value << 8u;
    uint lz = 15u - uint(findMSB(value));
    uint normalized = value << lz;
    return ((14u - lz) << 10u) | ((normalized >> 5u) & 0x3ffu);
}

uvec4 unorm16ToHalf4(uvec4 c) {
    return uvec4(unorm16ToHalf(c.x), unorm16ToHalf(c.y), unorm16ToHalf(c.z), unorm16ToHalf(c.w));
}

// Arm astcenc lns_to_sf16.
uint lnsToHalf(uint value) {
    uint mc = value & 0x7ffu;
    uint mt = mc < 512u ? mc * 3u : mc < 1536u ? mc * 4u - 512u : mc * 5u - 2048u;
    return min(((value >> 11u) << 10u) | (mt >> 3u), 0x7bffu);
}

// ASTC color unquantization. The low bit selects the complement.
// For each bit count, scale.x represents the binary expansion factor
// in quarters and scale.y is the digit multiplier. Keep two fractional
// bits until the final division by four. These coefficients reproduce
// all 378 trit and 310 quint entries of the original color tables.
uint unquantColor(uint ep, uint numBits, uvec2 scale) {
    uint digit = ep >> numBits;
    uint binary = (ep & ((1u << numBits) - 1u)) >> 1u;
    uint value = (binary * scale.x + digit * scale.y * 4u) >> 4u;
    return (ep & 1u) == 0u ? value : 255u - value;
}

uint decode1Endpoint(uvec4 data, uint startOffset, uint index, uvec3 encoding) {
    uint numBits = encoding.z;

    if (encoding.x == 1) {
        // 1 trit
        uint offset = (index / 5) * (5 * numBits + 8) + startOffset;
        uint ep = decodeTrit(data, offset, numBits, index % 5);
        const uvec2 scales[] = {{0, 204}, {1112, 93}, {528, 44}, {260, 22}, {129, 11}, {64, 5}};
        return unquantColor(ep, numBits, scales[numBits - 1u]);
    } else if (encoding.y == 1) {
        // 1 quint
        uint offset = (index / 3) * (3 * numBits + 7) + startOffset;
        uint ep = decodeQuint(data, offset, numBits, index % 3);
        const uvec2 scales[] = {{0, 113}, {1072, 54}, {520, 26}, {258, 13}, {128, 6}};
        return unquantColor(ep, numBits, scales[numBits - 1u]);
    } else {
        // only bits, no trits or quints. We can have between 1 and 8 bits.
        uint offset = index * numBits + startOffset;
        uint w = extractBits(data, offset, numBits);
        // The first number in the table is the multiplication factor. 255 / (2^numBits - 1)
        // The second number is a shift factor to adjust when the previous result isn't an integer.
        const uvec2 kUnquantTable[] = {{255, 8}, {85, 8}, {36, 1}, {17, 8},
                                       {8, 2},   {4, 4},  {2, 6},  {1, 8}};
        const uvec2 unquant = kUnquantTable[numBits - 1];
        return w * unquant.x | w >> unquant.y;
    }
}

// Creates a 128-bit mask with the lower n bits set to 1
uvec4 buildBitmask(uint bits) {
    ivec4 numBits = int(bits) - ivec4(96, 64, 32, 0);
    uvec4 mask = (uvec4(1) << clamp(numBits, ivec4(0), ivec4(31))) - 1;
    return mix(mask, uvec4(0xffffffffu), greaterThanEqual(uvec4(bits), uvec4(128, 96, 64, 32)));
}

struct Endpoints {
    uvec4 low;
    uvec4 high;
    bvec4 lns;
    uint secondChannel;
    bool valid;
};
shared Endpoints partitions[4];

Endpoints decodePartition(uint partitionIndex, bool srgb) {
    const Endpoints invalid = Endpoints(uvec4(0), uvec4(0), bvec4(false), 0u, false);
    uint startOfExtraCem = 0;
    uint totalEndpoints = 0;
    uint baseEndpointIndex = 0;
    uint cem = decodeCEM(partitionIndex, startOfExtraCem, totalEndpoints, baseEndpointIndex);

    const bool hdrEndpoints = cem == 2u || cem == 3u || cem == 7u || cem == 11u || cem == 14u || cem == 15u;
    if (hdrEndpoints && !astcHdr) {
        return invalid; // HDR endpoints in an LDR image are the error color.
    }

    // Per spec, we must return the error color if we require more than 18 color endpoints
    if (totalEndpoints > 18) {
        return invalid;
    }

    const uint endpointsStart = (numPartitions == 1) ? 17 : 29;
    const uint endpointsEnd = -2 * int(dualPlane) + startOfExtraCem;
    const uint availableEndpointBits = endpointsEnd - endpointsStart;

    uint actualEndpointBits;
    const uvec3 endpointEncoding =
        getEndpointEncoding(availableEndpointBits, totalEndpoints, actualEndpointBits);
    if (all(equal(endpointEncoding, uvec3(0))) || availableEndpointBits > 128u) return invalid;

    // Number of endpoints pairs in this partition. (Between 1 and 4)
    // This is the n field from "Table C.2.17 - Color Endpoint Modes" divided by two
    const uint numEndpointPairs = (cem >> 2) + 1;

    ivec4 vA = ivec4(0);  // holds what the spec calls v0, v2, v4 and v6
    ivec4 vB = ivec4(0);  // holds what the spec calls v1, v3, v5 and v7

    uvec4 epData = astcBlock & buildBitmask(endpointsStart + actualEndpointBits);

    for (uint i = 0; i < numEndpointPairs; ++i) {
        const uint epIdx = 2 * i + baseEndpointIndex;
        vA[i] = int(decode1Endpoint(epData, endpointsStart, epIdx, endpointEncoding));
        vB[i] = int(decode1Endpoint(epData, endpointsStart, epIdx + 1, endpointEncoding));
    }

    uvec4 ep0, ep1;
    bvec4 lns = bvec4(false);
    if (hdrEndpoints) decodeHdrEndpoints(vA, vB, cem, ep0, ep1, lns);
    else decodeEndpoints(vA, vB, cem, ep0, ep1);

    // Khronos Data Format ASTC Weight Application: interpolate expanded 16-bit
    // endpoints. sRGB uses (endpoint << 8) | 0x80, then takes the high byte.
    // Linear uses bit replication and decodes UNORM16 to FP16 (handled by caller).
    // HDR endpoints are already 16-bit LNS values.
    const uvec4 scale = mix(uvec4(257u), uvec4(1u), lns);
    ep0 = srgb ? ((ep0 << 8) | 0x80u) : ep0 * scale;
    ep1 = srgb ? ((ep1 << 8) | 0x80u) : ep1 * scale;
    uint channel = dualPlane ? extractBits(astcBlock, endpointsEnd, 2) : 0u;
    return Endpoints(ep0, ep1, lns, channel, true);
}

void prepareAstcBlock(bool srgb) {
    if (decodeError || voidExtent) return;
    uint lane = gl_LocalInvocationIndex;
    if (lane < numWeights) {
        uvec4 data = bitfieldReverse(astcBlock.wzyx) & buildBitmask(weightDataSize);
        grid[lane] = decode1Weight(data, weightEncoding, numWeights, lane);
    }
    if (lane < numPartitions) partitions[lane] = decodePartition(lane, srgb);
}

// Main function to decode the texel at a given position in the block. LDR
// profile: 16-bit values. HDR profile: FP16 bits, all-ones NaN for errors.
uvec4 astcDecodeTexel(const uvec2 posInBlock) {
    const uvec4 errorColor = astcHdr ? uvec4(0xffffu) : kErrorColor;
    if (decodeError) {
        return errorColor;
    }

    if (voidExtent) {
        // An extent must be all ones or have low < high on both axes.
        const uint lowS = extractBits(astcBlock, 12, 13), highS = extractBits(astcBlock, 25, 13);
        const uint lowT = extractBits(astcBlock, 38, 13), highT = extractBits(astcBlock, 51, 13);
        if ((lowS >= highS || lowT >= highT) && (lowS & highS & lowT & highT) != 0x1FFFu) {
            return errorColor;
        }
        uvec4 color = uvec4(bitfieldExtract(astcBlock[1], 0, 16), bitfieldExtract(astcBlock[1], 16, 16),
                            bitfieldExtract(astcBlock[0], 0, 16), bitfieldExtract(astcBlock[0], 16, 16));
        return !astcHdr || (astcBlock[3] & 0x200u) != 0u ? color : unorm16ToHalf4(color);
    }

    uint index = selectPartition(partitionSeed, posInBlock, numPartitions);
    Endpoints part = partitions[index];
    if (!part.valid) return errorColor;
    uvec2 weights = decodeWeights(posInBlock);
    uvec4 weightsPerChannel = uvec4(weights.x);
    if (dualPlane) weightsPerChannel[part.secondChannel] = weights.y;
    uvec4 ep0 = part.low, ep1 = part.high;
    bvec4 lns = part.lns;
    const uvec4 color = (ep0 * (64u - weightsPerChannel) + ep1 * weightsPerChannel + 32u) >> 6;
    if (!astcHdr) return color;
    return uvec4(lns.x ? lnsToHalf(color.x) : unorm16ToHalf(color.x),
                 lns.y ? lnsToHalf(color.y) : unorm16ToHalf(color.y),
                 lns.z ? lnsToHalf(color.z) : unorm16ToHalf(color.z),
                 lns.w ? lnsToHalf(color.w) : unorm16ToHalf(color.w));
}
