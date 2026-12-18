            /* Venture, 2026-12-18. A hardware pixel format alone cannot
             * identify a reusable AV1 session. Retire references against
             * their original pool before the next coded video sequence
             * changes the dimensions or surface layout. Identical headers
             * at ordinary key frames keep their session and references. */
            if (avctx->hwaccel) {
                const AV1RawSequenceHeader *prev = s->raw_seq;
                const AV1RawSequenceHeader *next = &obu->obu.sequence_header;
                if (!prev || prev->max_frame_width_minus_1 != next->max_frame_width_minus_1 ||
                    prev->max_frame_height_minus_1 != next->max_frame_height_minus_1 ||
                    prev->film_grain_params_present != next->film_grain_params_present ||
                    get_sw_pixel_format(avctx, prev) != get_sw_pixel_format(avctx, next)) {
                    for (int i = 0; i < FF_ARRAY_ELEMS(s->ref); i++)
                        av1_frame_unref(&s->ref[i]);
                    av1_frame_unref(&s->cur_frame);
                    ff_hwaccel_uninit(avctx);
                    avctx->pix_fmt = AV_PIX_FMT_NONE;
                }
            }
