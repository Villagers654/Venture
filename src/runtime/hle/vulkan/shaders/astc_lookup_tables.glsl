// Lookup tables for the ASTC decoder

// Number of trits, quints and bits that are used to encode the weights.
// Refer to "Table C.2.7 - Weight Range Encodings"
const uvec3 kWeightEncodings[] = {
    {0, 0, 0}, {0, 0, 0}, {0, 0, 1}, {1, 0, 0}, {0, 0, 2}, {0, 1, 0}, {1, 0, 1}, {0, 0, 3},
    {0, 0, 0}, {0, 0, 0}, {0, 1, 1}, {1, 0, 2}, {0, 0, 4}, {0, 1, 2}, {1, 0, 3}, {0, 0, 5},
};

// Number of trits, quints, and bits that we are used to encode the color endpoints, sorted from
// largest to smallest. This is the data from "Table C.2.16", but with the addition of encodings
// that use only bits.
const uvec3 kColorEncodings[] = {
    {0, 0, 8},  // 255
    {1, 0, 6},  // 191
    {0, 1, 5},  // 159
    {0, 0, 7},  // 127
    {1, 0, 5},  // 95
    {0, 1, 4},  // 79
    {0, 0, 6},  // 63
    {1, 0, 4},  // 47
    {0, 1, 3},  // 39
    {0, 0, 5},  // 31
    {1, 0, 3},  // 23
    {0, 1, 2},  // 19
    {0, 0, 4},  // 15
    {1, 0, 2},  // 11
    {0, 1, 1},  // 9
    {0, 0, 3},  // 7
    {1, 0, 1},  // 5
    // Fewer than 6 endpoint levels is an illegal encoding (as in Arm astcenc).
};

// Three low trits, packed into two bits each (ASTC C.2.12).
const uint kLowTrits[32] = {
    0, 1, 2, 32, 4, 5, 6, 33, 8, 9, 10, 34, 40, 41, 42, 34,
    16, 17, 18, 36, 20, 21, 22, 37, 24, 25, 26, 38, 40, 41, 42, 38,
};

// Array to unquantize weights encoded with the trit + bits encoding.
// Use `3 * (2^bits - 1) + trit` to find the index in this table.
const uint kUnquantTritWeightMap[45] = {
    0, 32, 64, 0,  64, 12, 52, 25, 39, 0,  64, 17, 47, 5,  59, 23, 41, 11, 53, 28, 36, 0,  64,
    8, 56, 16, 48, 24, 40, 2,  62, 11, 53, 19, 45, 27, 37, 5,  59, 13, 51, 22, 42, 30, 34,
};

// Array to unquantize weights encoded with the quint + bits encoding.
// Use `5 * (2^bits - 1) + quint` to find the index in this table.
const uint kUnquantQuintWeightMap[35] = {
    0,  16, 32, 48, 64, 0, 64, 7,  57, 14, 50, 21, 43, 28, 36, 0,  64, 16,
    48, 3,  61, 19, 45, 6, 58, 23, 41, 9,  55, 26, 38, 13, 51, 29, 35,
};
