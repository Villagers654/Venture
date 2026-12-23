/* This file is part of the dynarmic project.
 * Copyright (c) 2018 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

namespace Dynarmic::FP {

class FPCR;
class FPSR;

template<typename FPT>
FPT FPRSqrtEstimate(FPT op, FPCR fpcr, FPSR& fpsr);

// The biased exponent parity and top seven fraction bits select a
// midpoint a/1024, up to an even power of two. Compute the nine-bit
// significand round(8192/sqrt(a)) without using host floating point.
constexpr unsigned RSqrtSignificand(unsigned index) {
    const unsigned a = (257 + 2 * (index & 127)) * (index < 128 ? 2 : 1);
    unsigned result = 256;
    while (a * (2 * result + 1) * (2 * result + 1) < (1u << 28))
        ++result;
    return result;
}

// Estimates at the base exponent for positive normals. The index uses the
// low biased-exponent bit followed by seven high fraction bits.
template<typename FPT>
const FPT* FPRSqrtEstimateTable();

}  // namespace Dynarmic::FP
