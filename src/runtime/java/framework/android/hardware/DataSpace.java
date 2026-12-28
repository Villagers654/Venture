/*
 * Copyright 2021 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

// Adapted from AOSP android-16.0.0_r1, core/java/android/hardware/DataSpace.java.
// SDK 36 constants and bit fields, without framework-only annotations.
package android.hardware;

/** Packed color standard, transfer function and range used by Android images. */
public final class DataSpace {
  private DataSpace() {}

  private static final int STANDARD_MASK = 63 << 16;
  public static final int STANDARD_UNSPECIFIED = 0 << 16;
  public static final int STANDARD_BT709 = 1 << 16;
  public static final int STANDARD_BT601_625 = 2 << 16;
  public static final int STANDARD_BT601_625_UNADJUSTED = 3 << 16;
  public static final int STANDARD_BT601_525 = 4 << 16;
  public static final int STANDARD_BT601_525_UNADJUSTED = 5 << 16;
  public static final int STANDARD_BT2020 = 6 << 16;
  public static final int STANDARD_BT2020_CONSTANT_LUMINANCE = 7 << 16;
  public static final int STANDARD_BT470M = 8 << 16;
  public static final int STANDARD_FILM = 9 << 16;
  public static final int STANDARD_DCI_P3 = 10 << 16;
  public static final int STANDARD_ADOBE_RGB = 11 << 16;

  private static final int TRANSFER_MASK = 31 << 22;
  public static final int TRANSFER_UNSPECIFIED = 0 << 22;
  public static final int TRANSFER_LINEAR = 1 << 22;
  public static final int TRANSFER_SRGB = 2 << 22;
  public static final int TRANSFER_SMPTE_170M = 3 << 22;
  public static final int TRANSFER_GAMMA2_2 = 4 << 22;
  public static final int TRANSFER_GAMMA2_6 = 5 << 22;
  public static final int TRANSFER_GAMMA2_8 = 6 << 22;
  public static final int TRANSFER_ST2084 = 7 << 22;
  public static final int TRANSFER_HLG = 8 << 22;

  private static final int RANGE_MASK = 7 << 27;
  public static final int RANGE_UNSPECIFIED = 0 << 27;
  public static final int RANGE_FULL = 1 << 27;
  public static final int RANGE_LIMITED = 2 << 27;
  public static final int RANGE_EXTENDED = 3 << 27;

  public static final int DATASPACE_DEPTH = 4096;
  public static final int DATASPACE_DYNAMIC_DEPTH = 4098;
  public static final int DATASPACE_HEIF = 4100;
  public static final int DATASPACE_JPEG_R = 4101;
  public static final int DATASPACE_HEIF_ULTRAHDR = 4102;
  public static final int DATASPACE_UNKNOWN = 0;
  public static final int DATASPACE_SCRGB_LINEAR = 406913024;
  public static final int DATASPACE_SRGB = 142671872;
  public static final int DATASPACE_SCRGB = 411107328;
  public static final int DATASPACE_DISPLAY_P3 = 143261696;
  public static final int DATASPACE_BT2020_HLG = 168165376;
  public static final int DATASPACE_BT2020_PQ = 163971072;
  public static final int DATASPACE_ADOBE_RGB = 151715840;
  public static final int DATASPACE_JFIF = 146931712;
  public static final int DATASPACE_BT601_625 = 281149440;
  public static final int DATASPACE_BT601_525 = 281280512;
  public static final int DATASPACE_BT2020 = 147193856;
  public static final int DATASPACE_DISPLAY_BT2020 = 142999552;
  public static final int DATASPACE_BT709 = 281083904;
  public static final int DATASPACE_DCI_P3 = 155844608;
  public static final int DATASPACE_SRGB_LINEAR = 138477568;

  public static int pack(int standard, int transfer, int range) {
    if (getStandard(standard) != standard) throw new IllegalArgumentException("Invalid standard " + standard);
    if (getTransfer(transfer) != transfer) throw new IllegalArgumentException("Invalid transfer " + transfer);
    if (getRange(range) != range) throw new IllegalArgumentException("Invalid range " + range);
    return standard | transfer | range;
  }

  public static int getStandard(int dataSpace) { return dataSpace & STANDARD_MASK; }
  public static int getTransfer(int dataSpace) { return dataSpace & TRANSFER_MASK; }
  public static int getRange(int dataSpace) { return dataSpace & RANGE_MASK; }
}
