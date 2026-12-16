// HEVC (H.265) SPS, PPS, short-term RPS, scaling-list, and weighted prediction
// table parsers for VA-API decoding.
#include "vaapi/va_dec_hevc_parse.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace brovideo::vaapi::hevc {
namespace {

// HEVC Table 7-5 & 7-6 default 8x8/16x16/32x32 scaling lists.
constexpr uint8_t kDefaultHevc8x8Intra[64] = {
    16, 16, 16, 16, 17, 18, 21, 24, 16, 16, 16, 16, 17, 19, 22, 25, 16, 16, 17, 18, 20, 22,
    25, 29, 16, 16, 18, 21, 24, 27, 31, 36, 17, 17, 20, 24, 30, 35, 41, 47, 18, 19, 22, 27,
    35, 44, 54, 65, 21, 22, 25, 31, 41, 54, 70, 88, 24, 25, 29, 36, 47, 65, 88, 115};

constexpr uint8_t kDefaultHevc8x8Inter[64] = {
    16, 16, 16, 16, 17, 18, 20, 24, 16, 16, 16, 17, 18, 20, 24, 25, 16, 16, 17, 18, 20, 24,
    25, 28, 16, 17, 18, 20, 24, 25, 28, 33, 17, 18, 20, 24, 25, 28, 33, 41, 18, 20, 24, 25,
    28, 33, 41, 54, 20, 24, 25, 28, 33, 41, 54, 71, 24, 25, 28, 33, 41, 54, 71, 91};

// Per HEVC spec 7.4.8, abs_delta_rps_minus1 and delta_poc_s0/s1_minus1 are in [0, 2^15 - 1].
constexpr uint32_t kMaxRpsDeltaMinus1 = 32767u;

bool in_int32_range(int64_t v) noexcept {
    return v >= std::numeric_limits<int32_t>::min() && v <= std::numeric_limits<int32_t>::max();
}

}  // namespace

uint32_t ceil_log2(uint32_t x) noexcept {
    if (x <= 1) return 0;
    uint32_t b = 0;
    --x;
    while (x > 0) {
        x >>= 1;
        ++b;
    }
    return b;
}

void init_default_iq(VAIQMatrixBufferHEVC& iq) noexcept {
    std::memset(iq.ScalingList4x4, 16, sizeof(iq.ScalingList4x4));
    for (int i = 0; i < 6; ++i) {
        const uint8_t* src = (i < 3) ? kDefaultHevc8x8Intra : kDefaultHevc8x8Inter;
        std::memcpy(iq.ScalingList8x8[i], src, 64);
        std::memcpy(iq.ScalingList16x16[i], src, 64);
        iq.ScalingListDC16x16[i] = 16;
    }
    std::memcpy(iq.ScalingList32x32[0], kDefaultHevc8x8Intra, 64);
    std::memcpy(iq.ScalingList32x32[1], kDefaultHevc8x8Inter, 64);
    iq.ScalingListDC32x32[0] = 16;
    iq.ScalingListDC32x32[1] = 16;
}

void skip_scaling_list_data(BitReader& r) noexcept {
    for (int size_id = 0; size_id < 4 && r.ok(); ++size_id) {
        const int num_matrices = (size_id == 3) ? 2 : 6;
        for (int matrix_id = 0; matrix_id < num_matrices && r.ok(); ++matrix_id) {
            if (!r.flag()) {
                r.ue();  // scaling_list_pred_matrix_id_delta
            } else {
                const int coef_num = std::min(64, 1 << (4 + (size_id << 1)));
                if (size_id > 1) r.se();  // scaling_list_dc_coef_minus8
                for (int i = 0; i < coef_num && r.ok(); ++i) r.se();
            }
        }
    }
}

void skip_profile_tier_level(BitReader& r, bool profile_present, uint32_t max_sub_layers_minus1) noexcept {
    if (profile_present) {
        r.u(32);  // space(2)+tier(1)+profile(5)+compat(24)
        r.u(32);  // compat(8)+constraint(24)
        r.u(24);  // constraint(24)
    }
    r.u(8);  // general_level_idc
    bool sub_profile[8]{}, sub_level[8]{};
    const uint32_t sub_layers = std::min<uint32_t>(max_sub_layers_minus1, 6u);
    for (uint32_t i = 0; i < sub_layers; ++i) {
        sub_profile[i] = r.flag();
        sub_level[i] = r.flag();
    }
    if (sub_layers > 0) {
        for (uint32_t i = sub_layers; i < 8; ++i) r.u(2);
    }
    for (uint32_t i = 0; i < sub_layers; ++i) {
        if (sub_profile[i]) {
            r.u(32);
            r.u(32);
            r.u(24);
        }
        if (sub_level[i]) r.u(8);
    }
}

bool parse_st_rps(BitReader& r, uint32_t idx, uint32_t num_sps_rps, const StRps* sps_rps, StRps& out) noexcept {
    out = StRps{};
    bool inter_pred = false;
    if (idx != 0) inter_pred = r.flag();
    if (inter_pred) {
        uint32_t delta_idx_minus1 = 0;
        if (idx == num_sps_rps) delta_idx_minus1 = r.ue();
        if (!r.ok() || delta_idx_minus1 >= idx || idx - delta_idx_minus1 - 1 >= num_sps_rps) return false;
        const StRps& ref = sps_rps[idx - delta_idx_minus1 - 1];
        const int64_t sign = r.flag() ? 1 : 0;
        const uint32_t abs_minus1 = r.ue();
        if (!r.ok() || abs_minus1 > kMaxRpsDeltaMinus1) return false;
        const int64_t delta_rps = (1 - 2 * sign) * (int64_t(abs_minus1) + 1);
        const uint32_t num_delta = ref.num_negative_pics + ref.num_positive_pics;
        if (num_delta > 16) return false;
        bool used[17]{};
        bool use_delta[17]{};
        for (uint32_t j = 0; j <= num_delta; ++j) {
            used[j] = r.flag();
            use_delta[j] = used[j] ? true : r.flag();
        }
        if (!r.ok()) return false;

        uint32_t i = 0;
        for (int j = int(ref.num_positive_pics) - 1; j >= 0; --j) {
            const int64_t d_poc = int64_t(ref.delta_poc_s1[j]) + delta_rps;
            if (!in_int32_range(d_poc)) return false;
            if (d_poc < 0 && use_delta[ref.num_negative_pics + uint32_t(j)]) {
                if (i >= 16) return false;
                out.delta_poc_s0[i] = int32_t(d_poc);
                out.used_s0[i] = used[ref.num_negative_pics + uint32_t(j)];
                ++i;
            }
        }
        if (delta_rps < 0 && use_delta[num_delta]) {
            if (i >= 16) return false;
            out.delta_poc_s0[i] = int32_t(delta_rps);
            out.used_s0[i] = used[num_delta];
            ++i;
        }
        for (uint32_t j = 0; j < ref.num_negative_pics; ++j) {
            const int64_t d_poc = int64_t(ref.delta_poc_s0[j]) + delta_rps;
            if (!in_int32_range(d_poc)) return false;
            if (d_poc < 0 && use_delta[j]) {
                if (i >= 16) return false;
                out.delta_poc_s0[i] = int32_t(d_poc);
                out.used_s0[i] = used[j];
                ++i;
            }
        }
        out.num_negative_pics = i;

        i = 0;
        for (int j = int(ref.num_negative_pics) - 1; j >= 0; --j) {
            const int64_t d_poc = int64_t(ref.delta_poc_s0[j]) + delta_rps;
            if (!in_int32_range(d_poc)) return false;
            if (d_poc > 0 && use_delta[j]) {
                if (i >= 16) return false;
                out.delta_poc_s1[i] = int32_t(d_poc);
                out.used_s1[i] = used[j];
                ++i;
            }
        }
        if (delta_rps > 0 && use_delta[num_delta]) {
            if (i >= 16) return false;
            out.delta_poc_s1[i] = int32_t(delta_rps);
            out.used_s1[i] = used[num_delta];
            ++i;
        }
        for (uint32_t j = 0; j < ref.num_positive_pics; ++j) {
            const int64_t d_poc = int64_t(ref.delta_poc_s1[j]) + delta_rps;
            if (!in_int32_range(d_poc)) return false;
            if (d_poc > 0 && use_delta[ref.num_negative_pics + j]) {
                if (i >= 16) return false;
                out.delta_poc_s1[i] = int32_t(d_poc);
                out.used_s1[i] = used[ref.num_negative_pics + j];
                ++i;
            }
        }
        out.num_positive_pics = i;
        return r.ok() && (out.num_negative_pics + out.num_positive_pics <= 16);
    }

    out.num_negative_pics = r.ue();
    out.num_positive_pics = r.ue();
    if (!r.ok() || out.num_negative_pics > 16 || out.num_positive_pics > 16 ||
        out.num_negative_pics + out.num_positive_pics > 16) {
        return false;
    }
    int64_t prev = 0;
    for (uint32_t i = 0; i < out.num_negative_pics; ++i) {
        const uint32_t delta_minus1 = r.ue();
        if (!r.ok() || delta_minus1 > kMaxRpsDeltaMinus1) return false;
        prev -= int64_t(delta_minus1) + 1;
        if (!in_int32_range(prev)) return false;
        out.delta_poc_s0[i] = int32_t(prev);
        out.used_s0[i] = r.flag();
    }
    prev = 0;
    for (uint32_t i = 0; i < out.num_positive_pics; ++i) {
        const uint32_t delta_minus1 = r.ue();
        if (!r.ok() || delta_minus1 > kMaxRpsDeltaMinus1) return false;
        prev += int64_t(delta_minus1) + 1;
        if (!in_int32_range(prev)) return false;
        out.delta_poc_s1[i] = int32_t(prev);
        out.used_s1[i] = r.flag();
    }
    return r.ok();
}

bool parse_sps(std::span<const uint8_t> body, std::array<Sps, 16>& sps_table, std::string* err) {
    BitReader r(body, true);
    Sps s{};
    s.vps_id = r.u(4);
    s.max_sub_layers_minus1 = r.u(3);
    if (!r.ok() || s.max_sub_layers_minus1 > 6) return false;
    r.flag();  // sps_temporal_id_nesting_flag
    skip_profile_tier_level(r, true, s.max_sub_layers_minus1);
    s.sps_id = r.ue();
    if (!r.ok() || s.sps_id >= 16) {
        if (err) *err = "HEVC SPS id out of range";
        return false;
    }
    s.chroma_format_idc = r.ue();
    if (s.chroma_format_idc > 3) {
        if (err) *err = "HEVC chroma_format_idc out of range";
        return false;
    }
    if (s.chroma_format_idc == 3) s.separate_colour_plane_flag = r.flag();
    s.pic_width_in_luma_samples = r.ue();
    s.pic_height_in_luma_samples = r.ue();
    if (s.pic_width_in_luma_samples == 0 || s.pic_height_in_luma_samples == 0 ||
        s.pic_width_in_luma_samples > 16384 || s.pic_height_in_luma_samples > 16384) {
        if (err) *err = "invalid HEVC picture dimensions";
        return false;
    }
    uint32_t conf_l = 0, conf_r = 0, conf_t = 0, conf_b = 0;
    if (r.flag()) {
        conf_l = r.ue();
        conf_r = r.ue();
        conf_t = r.ue();
        conf_b = r.ue();
    }
    const uint64_t sub_w = (s.chroma_format_idc == 1 || s.chroma_format_idc == 2) ? 2u : 1u;
    const uint64_t sub_h = (s.chroma_format_idc == 1) ? 2u : 1u;
    const uint64_t vis_x = uint64_t(conf_l) * sub_w;
    const uint64_t vis_y = uint64_t(conf_t) * sub_h;
    const uint64_t cx = (uint64_t(conf_l) + uint64_t(conf_r)) * sub_w;
    const uint64_t cy = (uint64_t(conf_t) + uint64_t(conf_b)) * sub_h;
    if (cx >= s.pic_width_in_luma_samples || cy >= s.pic_height_in_luma_samples ||
        vis_x >= s.pic_width_in_luma_samples || vis_y >= s.pic_height_in_luma_samples) {
        if (err) *err = "invalid HEVC conformance window";
        return false;
    }
    s.vis_x = uint32_t(vis_x);
    s.vis_y = uint32_t(vis_y);
    s.vis_w = uint32_t(s.pic_width_in_luma_samples - cx);
    s.vis_h = uint32_t(s.pic_height_in_luma_samples - cy);

    s.bit_depth_luma_minus8 = r.ue();
    s.bit_depth_chroma_minus8 = r.ue();
    if (s.bit_depth_luma_minus8 > 8 || s.bit_depth_chroma_minus8 > 8) return false;
    s.log2_max_pic_order_cnt_lsb_minus4 = r.ue();
    if (s.log2_max_pic_order_cnt_lsb_minus4 > 12) return false;
    const bool sub_layer_order = r.flag();
    for (uint32_t i = sub_layer_order ? 0 : s.max_sub_layers_minus1; i <= s.max_sub_layers_minus1; ++i) {
        s.sps_max_dec_pic_buffering_minus1 = r.ue();
        s.sps_max_num_reorder_pics = r.ue();
        r.ue();  // sps_max_latency_increase_plus1
    }
    s.log2_min_luma_coding_block_size_minus3 = r.ue();
    s.log2_diff_max_min_luma_coding_block_size = r.ue();
    if (s.log2_min_luma_coding_block_size_minus3 > 3 || s.log2_diff_max_min_luma_coding_block_size > 3 ||
        s.log2_min_luma_coding_block_size_minus3 + 3 + s.log2_diff_max_min_luma_coding_block_size > 6) {
        if (err) *err = "invalid HEVC CTB size";
        return false;
    }
    s.log2_min_luma_transform_block_size_minus2 = r.ue();
    s.log2_diff_max_min_luma_transform_block_size = r.ue();
    s.max_transform_hierarchy_depth_inter = r.ue();
    s.max_transform_hierarchy_depth_intra = r.ue();
    s.scaling_list_enabled_flag = r.flag();
    if (s.scaling_list_enabled_flag && r.flag()) skip_scaling_list_data(r);
    s.amp_enabled_flag = r.flag();
    s.sample_adaptive_offset_enabled_flag = r.flag();
    s.pcm_enabled_flag = r.flag();
    if (s.pcm_enabled_flag) {
        s.pcm_sample_bit_depth_luma_minus1 = r.u(4);
        s.pcm_sample_bit_depth_chroma_minus1 = r.u(4);
        s.log2_min_pcm_luma_coding_block_size_minus3 = r.ue();
        s.log2_diff_max_min_pcm_luma_coding_block_size = r.ue();
        s.pcm_loop_filter_disabled_flag = r.flag();
    }
    s.num_short_term_ref_pic_sets = r.ue();
    if (!r.ok() || s.num_short_term_ref_pic_sets > 64) return false;
    for (uint32_t i = 0; i < s.num_short_term_ref_pic_sets; ++i) {
        if (!parse_st_rps(r, i, s.num_short_term_ref_pic_sets, s.st_rps.data(), s.st_rps[i])) {
            if (err) *err = "invalid HEVC SPS short-term RPS";
            return false;
        }
    }
    s.long_term_ref_pics_present_flag = r.flag();
    if (s.long_term_ref_pics_present_flag) {
        s.num_long_term_ref_pics_sps = r.ue();
        if (!r.ok() || s.num_long_term_ref_pics_sps > 32) return false;
        for (uint32_t i = 0; i < s.num_long_term_ref_pics_sps; ++i) {
            s.lt_ref_pic_poc_lsb_sps[i] = r.u(s.log2_max_pic_order_cnt_lsb_minus4 + 4);
            s.used_by_curr_pic_lt_sps_flag[i] = r.flag();
        }
    }
    s.sps_temporal_mvp_enabled_flag = r.flag();
    s.strong_intra_smoothing_enabled_flag = r.flag();
    if (!r.ok()) {
        if (err) *err = "truncated HEVC SPS";
        return false;
    }
    s.valid = true;
    sps_table[s.sps_id] = s;
    return true;
}

bool parse_pps(std::span<const uint8_t> body, const std::array<Sps, 16>& sps_table, std::array<Pps, 64>& pps_table,
               std::string* err) {
    BitReader r(body, true);
    Pps p{};
    p.pps_id = r.ue();
    p.sps_id = r.ue();
    if (!r.ok() || p.pps_id >= 64 || p.sps_id >= 16 || !sps_table[p.sps_id].valid) {
        if (err) *err = "HEVC PPS references invalid SPS";
        return false;
    }
    const Sps& sps = sps_table[p.sps_id];
    p.dependent_slice_segments_enabled_flag = r.flag();
    p.output_flag_present_flag = r.flag();
    p.num_extra_slice_header_bits = r.u(3);
    p.sign_data_hiding_enabled_flag = r.flag();
    p.cabac_init_present_flag = r.flag();
    p.num_ref_idx_l0_default_active_minus1 = r.ue();
    p.num_ref_idx_l1_default_active_minus1 = r.ue();
    if (p.num_ref_idx_l0_default_active_minus1 > 14 || p.num_ref_idx_l1_default_active_minus1 > 14) return false;
    p.init_qp_minus26 = r.se();
    p.constrained_intra_pred_flag = r.flag();
    p.transform_skip_enabled_flag = r.flag();
    p.cu_qp_delta_enabled_flag = r.flag();
    if (p.cu_qp_delta_enabled_flag) p.diff_cu_qp_delta_depth = r.ue();
    p.pps_cb_qp_offset = r.se();
    p.pps_cr_qp_offset = r.se();
    p.pps_slice_chroma_qp_offsets_present_flag = r.flag();
    p.weighted_pred_flag = r.flag();
    p.weighted_bipred_flag = r.flag();
    p.transquant_bypass_enabled_flag = r.flag();
    p.tiles_enabled_flag = r.flag();
    p.entropy_coding_sync_enabled_flag = r.flag();
    if (p.tiles_enabled_flag) {
        p.num_tile_columns_minus1 = r.ue();
        p.num_tile_rows_minus1 = r.ue();
        if (p.num_tile_columns_minus1 >= 19 || p.num_tile_rows_minus1 >= 21) return false;
        p.uniform_spacing_flag = r.flag();
        const uint32_t ctb_log2 =
            sps.log2_min_luma_coding_block_size_minus3 + 3 + sps.log2_diff_max_min_luma_coding_block_size;
        const uint32_t ctb_size = 1u << ctb_log2;
        const uint32_t pic_w_ctbs = (sps.pic_width_in_luma_samples + ctb_size - 1) / ctb_size;
        const uint32_t pic_h_ctbs = (sps.pic_height_in_luma_samples + ctb_size - 1) / ctb_size;
        if (!p.uniform_spacing_flag) {
            uint64_t sum_w = 0, sum_h = 0;
            for (uint32_t i = 0; i < p.num_tile_columns_minus1; ++i) {
                const uint32_t cw = r.ue();
                if (!r.ok() || cw >= pic_w_ctbs || sum_w + cw + 1 >= pic_w_ctbs) return false;
                p.column_width_minus1[i] = uint16_t(cw);
                sum_w += uint64_t(cw) + 1;
            }
            p.column_width_minus1[p.num_tile_columns_minus1] = uint16_t(pic_w_ctbs - sum_w - 1);
            for (uint32_t i = 0; i < p.num_tile_rows_minus1; ++i) {
                const uint32_t rh = r.ue();
                if (!r.ok() || rh >= pic_h_ctbs || sum_h + rh + 1 >= pic_h_ctbs) return false;
                p.row_height_minus1[i] = uint16_t(rh);
                sum_h += uint64_t(rh) + 1;
            }
            p.row_height_minus1[p.num_tile_rows_minus1] = uint16_t(pic_h_ctbs - sum_h - 1);
        } else {
            const uint32_t cols = p.num_tile_columns_minus1 + 1;
            const uint32_t rows = p.num_tile_rows_minus1 + 1;
            for (uint32_t i = 0; i < cols; ++i) {
                const uint32_t w = ((i + 1) * pic_w_ctbs) / cols - (i * pic_w_ctbs) / cols;
                p.column_width_minus1[i] = uint16_t(w > 0 ? w - 1 : 0);
            }
            for (uint32_t i = 0; i < rows; ++i) {
                const uint32_t h = ((i + 1) * pic_h_ctbs) / rows - (i * pic_h_ctbs) / rows;
                p.row_height_minus1[i] = uint16_t(h > 0 ? h - 1 : 0);
            }
        }
        p.loop_filter_across_tiles_enabled_flag = r.flag();
    }
    p.pps_loop_filter_across_slices_enabled_flag = r.flag();
    p.deblocking_filter_control_present_flag = r.flag();
    if (p.deblocking_filter_control_present_flag) {
        p.deblocking_filter_override_enabled_flag = r.flag();
        p.pps_deblocking_filter_disabled_flag = r.flag();
        if (!p.pps_deblocking_filter_disabled_flag) {
            p.pps_beta_offset_div2 = r.se();
            p.pps_tc_offset_div2 = r.se();
        }
    }
    if (r.flag()) skip_scaling_list_data(r);  // pps_scaling_list_data_present_flag
    p.lists_modification_present_flag = r.flag();
    p.log2_parallel_merge_level_minus2 = r.ue();
    p.slice_segment_header_extension_present_flag = r.flag();
    if (!r.ok()) {
        if (err) *err = "truncated HEVC PPS";
        return false;
    }
    p.valid = true;
    pps_table[p.pps_id] = p;
    return true;
}

void parse_pred_weight_table(BitReader& r, const Sps& sps, uint32_t slice_type, uint32_t num_l0, uint32_t num_l1,
                             VASliceParameterBufferHEVC& sp) noexcept {
    const uint32_t luma_denom = r.ue();
    sp.luma_log2_weight_denom = uint8_t(std::min<uint32_t>(luma_denom, 7u));
    const bool chroma = (sps.chroma_format_idc != 0);
    if (chroma) sp.delta_chroma_log2_weight_denom = int8_t(std::clamp<int32_t>(r.se(), -7, 7));
    const int chroma_log2 = std::clamp(int(sp.luma_log2_weight_denom) + int(sp.delta_chroma_log2_weight_denom), 0, 7);

    bool luma_w_l0[15]{}, chroma_w_l0[15]{};
    const uint32_t max_l0 = std::min<uint32_t>(num_l0, 14u);
    for (uint32_t i = 0; i <= max_l0; ++i) luma_w_l0[i] = r.flag();
    if (chroma) {
        for (uint32_t i = 0; i <= max_l0; ++i) chroma_w_l0[i] = r.flag();
    }
    for (uint32_t i = 0; i <= max_l0; ++i) {
        if (luma_w_l0[i]) {
            sp.delta_luma_weight_l0[i] = int8_t(std::clamp<int32_t>(r.se(), -128, 127));
            sp.luma_offset_l0[i] = int8_t(std::clamp<int32_t>(r.se(), -128, 127));
        }
        if (chroma_w_l0[i]) {
            for (int j = 0; j < 2; ++j) {
                sp.delta_chroma_weight_l0[i][j] = int8_t(std::clamp<int32_t>(r.se(), -128, 127));
                const int64_t delta_off = r.se();
                const int64_t w = (int64_t(1) << chroma_log2) + sp.delta_chroma_weight_l0[i][j];
                const int64_t off = std::clamp<int64_t>(128 + delta_off - ((128 * w) >> chroma_log2), -128, 127);
                sp.ChromaOffsetL0[i][j] = int8_t(off);
            }
        }
    }
    if (slice_type == 0) {
        bool luma_w_l1[15]{}, chroma_w_l1[15]{};
        const uint32_t max_l1 = std::min<uint32_t>(num_l1, 14u);
        for (uint32_t i = 0; i <= max_l1; ++i) luma_w_l1[i] = r.flag();
        if (chroma) {
            for (uint32_t i = 0; i <= max_l1; ++i) chroma_w_l1[i] = r.flag();
        }
        for (uint32_t i = 0; i <= max_l1; ++i) {
            if (luma_w_l1[i]) {
                sp.delta_luma_weight_l1[i] = int8_t(std::clamp<int32_t>(r.se(), -128, 127));
                sp.luma_offset_l1[i] = int8_t(std::clamp<int32_t>(r.se(), -128, 127));
            }
            if (chroma_w_l1[i]) {
                for (int j = 0; j < 2; ++j) {
                    sp.delta_chroma_weight_l1[i][j] = int8_t(std::clamp<int32_t>(r.se(), -128, 127));
                    const int64_t delta_off = r.se();
                    const int64_t w = (int64_t(1) << chroma_log2) + sp.delta_chroma_weight_l1[i][j];
                    const int64_t off = std::clamp<int64_t>(128 + delta_off - ((128 * w) >> chroma_log2), -128, 127);
                    sp.ChromaOffsetL1[i][j] = int8_t(off);
                }
            }
        }
    }
}

}  // namespace brovideo::vaapi::hevc
