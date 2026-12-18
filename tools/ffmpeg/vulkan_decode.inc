    /* Venture only samples or downloads decoder output. Format features
     * alone do not imply support for STORAGE or ALIAS on a given video
     * profile (e.g. NVIDIA Main 10). Keep the usages queried by the decoder
     * and allow sampling individual planes of the multi-planar image. */
    const int decode_target = hwctx->tiling == VK_IMAGE_TILING_OPTIMAL &&
                              (hwctx->usage & VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR) &&
                              ff_vk_find_struct(hwctx->create_pnext, VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR);
    if (decode_target) {
        hwctx->usage &= VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR |
                        VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR |
                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                        VK_IMAGE_USAGE_SAMPLED_BIT;
        hwctx->img_flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    }
