#pragma once
// HEVC (H.265) parameter-set, short-term RPS, scaling-list, and weighted
// prediction table parsers for VA-API decoding.

#include "vaapi/va_bitreader.h"

#include <va/va.h>
#include <va/va_dec_hevc.h>

#include <array>
#include <cstdint>
#include <span>
#include <string>

namespace brovideo::vaapi::hevc {

uint32_t ceil_log2(uint32_t x) noexcept;

void init_default_iq(VAIQMatrixBufferHEVC& iq) noexcept;
void skip_scaling_list_data(BitReader& r) noexcept;
void skip_profile_tier_level(BitReader& r, bool profile_present, uint32_t max_sub_layers_minus1) noexcept;

struct StRps {
    uint32_t num_negative_pics = 0;
    uint32_t num_positive_pics = 0;
    int32_t delta_poc_s0[16]{};
    bool used_s0[16]{};
    int32_t delta_poc_s1[16]{};
    bool used_s1[16]{};
};

struct Sps {
    bool valid = false, separate_colour_plane_flag = false, scaling_list_enabled_flag = false, amp_enabled_flag = false;
    bool sample_adaptive_offset_enabled_flag = false, pcm_enabled_flag = false, pcm_loop_filter_disabled_flag = false;
    bool long_term_ref_pics_present_flag = false, sps_temporal_mvp_enabled_flag = false,
         strong_intra_smoothing_enabled_flag = false;
    uint32_t vps_id = 0, max_sub_layers_minus1 = 0, sps_id = 0, chroma_format_idc = 1;
    uint32_t pic_width_in_luma_samples = 0, pic_height_in_luma_samples = 0;
    uint32_t vis_x = 0, vis_y = 0, vis_w = 0, vis_h = 0;
    uint32_t bit_depth_luma_minus8 = 0, bit_depth_chroma_minus8 = 0, log2_max_pic_order_cnt_lsb_minus4 = 0;
    uint32_t sps_max_dec_pic_buffering_minus1 = 1, sps_max_num_reorder_pics = 0;
    uint32_t log2_min_luma_coding_block_size_minus3 = 0, log2_diff_max_min_luma_coding_block_size = 0;
    uint32_t log2_min_luma_transform_block_size_minus2 = 0, log2_diff_max_min_luma_transform_block_size = 0;
    uint32_t max_transform_hierarchy_depth_inter = 0, max_transform_hierarchy_depth_intra = 0;
    uint32_t pcm_sample_bit_depth_luma_minus1 = 0, pcm_sample_bit_depth_chroma_minus1 = 0;
    uint32_t log2_min_pcm_luma_coding_block_size_minus3 = 0, log2_diff_max_min_pcm_luma_coding_block_size = 0;
    uint32_t num_short_term_ref_pic_sets = 0, num_long_term_ref_pics_sps = 0;
    std::array<StRps, 65> st_rps{};
    uint32_t lt_ref_pic_poc_lsb_sps[32]{};
    bool used_by_curr_pic_lt_sps_flag[32]{};
};

struct Pps {
    bool valid = false, dependent_slice_segments_enabled_flag = false, output_flag_present_flag = false;
    bool sign_data_hiding_enabled_flag = false, cabac_init_present_flag = false, constrained_intra_pred_flag = false;
    bool transform_skip_enabled_flag = false, cu_qp_delta_enabled_flag = false,
         pps_slice_chroma_qp_offsets_present_flag = false;
    bool weighted_pred_flag = false, weighted_bipred_flag = false, transquant_bypass_enabled_flag = false;
    bool tiles_enabled_flag = false, entropy_coding_sync_enabled_flag = false, uniform_spacing_flag = true;
    bool loop_filter_across_tiles_enabled_flag = true, pps_loop_filter_across_slices_enabled_flag = false;
    bool deblocking_filter_control_present_flag = false, deblocking_filter_override_enabled_flag = false;
    bool pps_deblocking_filter_disabled_flag = false, lists_modification_present_flag = false;
    bool slice_segment_header_extension_present_flag = false;
    uint32_t pps_id = 0, sps_id = 0, num_extra_slice_header_bits = 0, diff_cu_qp_delta_depth = 0;
    uint32_t num_ref_idx_l0_default_active_minus1 = 0, num_ref_idx_l1_default_active_minus1 = 0;
    uint32_t num_tile_columns_minus1 = 0, num_tile_rows_minus1 = 0, log2_parallel_merge_level_minus2 = 0;
    int32_t init_qp_minus26 = 0, pps_cb_qp_offset = 0, pps_cr_qp_offset = 0, pps_beta_offset_div2 = 0,
            pps_tc_offset_div2 = 0;
    uint16_t column_width_minus1[19]{};
    uint16_t row_height_minus1[21]{};
};

bool parse_st_rps(BitReader& r, uint32_t idx, uint32_t num_sps_rps, const StRps* sps_rps, StRps& out) noexcept;
bool parse_sps(std::span<const uint8_t> body, std::array<Sps, 16>& sps_table, std::string* err);
bool parse_pps(std::span<const uint8_t> body, const std::array<Sps, 16>& sps_table, std::array<Pps, 64>& pps_table,
               std::string* err);
void parse_pred_weight_table(BitReader& r, const Sps& sps, uint32_t slice_type, uint32_t num_l0, uint32_t num_l1,
                             VASliceParameterBufferHEVC& sp) noexcept;

}  // namespace brovideo::vaapi::hevc
