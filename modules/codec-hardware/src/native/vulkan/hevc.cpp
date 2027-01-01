// What a sequence of H.265 says of itself, read bit by bit.
module;
#include <vulkan/vulkan_core.h>
module openhal.codec.hevc;

import std;

namespace openhal::codec::hevc {

namespace {

struct Wrong { std::string what; };

class Bits {
public:
    // Without the bytes that keep a unit from looking like a start code. Of a long one the beginning is enough.
    Bits(std::span<const std::byte> unit, std::size_t most) {
        bytes_.reserve(std::min(unit.size(), most));
        int zeroes = 0;
        for (std::size_t i = 2; i < unit.size() && bytes_.size() < most; ++i) {
            const auto b = std::to_integer<std::uint8_t>(unit[i]);
            if (zeroes >= 2 && b == 3) { zeroes = 0; continue; }
            zeroes = b == 0 ? zeroes + 1 : 0;
            bytes_.push_back(b);
        }
    }
    std::uint32_t u(int n) {
        std::uint32_t v = 0;
        for (; n > 0; --n, ++at_) {
            if (at_ >= bytes_.size() * 8) throw Wrong{"it ends too early"};
            v = v << 1 | (bytes_[at_ / 8] >> (7 - at_ % 8) & 1u);
        }
        return v;
    }
    bool flag() { return u(1) != 0; }
    // At most `most`, which bounds whatever is done so many times.
    std::uint32_t ue(std::uint32_t most = 0xfffffffe) {
        int zeroes = 0;
        while (!flag()) if (++zeroes > 31) throw Wrong{"a number has no end"};
        const auto v = (1u << zeroes) - 1 + u(zeroes);
        if (v > most) throw Wrong{std::format("{} where {} is the most", v, most)};
        return v;
    }
    int se(int least, int most) {
        const auto v = ue();
        const auto s = (v & 1) != 0 ? static_cast<std::int64_t>(v / 2) + 1 : -static_cast<std::int64_t>(v / 2);
        if (s < least || s > most) throw Wrong{std::format("{} is not from {} to {}", s, least, most)};
        return static_cast<int>(s);
    }
    std::size_t at() const { return at_; }

private:
    std::vector<std::uint8_t> bytes_;
    std::size_t               at_ { 0 };
};

void leveled(Bits& b, StdVideoH265ProfileTierLevel& out, std::uint32_t sub) {
    b.u(2);
    out.flags.general_tier_flag   = b.flag();
    out.general_profile_idc       = static_cast<StdVideoH265ProfileIdc>(b.u(5));
    b.u(32);
    out.flags.general_progressive_source_flag    = b.flag();
    out.flags.general_interlaced_source_flag     = b.flag();
    out.flags.general_non_packed_constraint_flag = b.flag();
    out.flags.general_frame_only_constraint_flag = b.flag();
    b.u(32), b.u(12);
    constexpr std::array kLevels{30, 60, 63, 90, 93, 120, 123, 150, 153, 156, 180, 183, 186};
    const auto level = static_cast<int>(b.u(8));
    out.general_level_idc = static_cast<StdVideoH265LevelIdc>(std::min<std::ptrdiff_t>(std::ranges::lower_bound(kLevels, level) - kLevels.begin(), 12));
    std::array<std::pair<bool, bool>, 7> there {};
    for (std::uint32_t i = 0; i < sub; ++i) there[i].first = b.flag(), there[i].second = b.flag();
    if (sub > 0) b.u(static_cast<int>((8 - sub) * 2));
    for (std::uint32_t i = 0; i < sub; ++i) {
        if (there[i].first) b.u(32), b.u(32), b.u(24);
        if (there[i].second) b.u(8);
    }
}

void kept(Bits& b, StdVideoH265DecPicBufMgr& out, std::uint32_t sub, bool each) {
    for (std::uint32_t i = each ? 0 : sub; i <= sub; ++i) {
        out.max_dec_pic_buffering_minus1[i] = static_cast<std::uint8_t>(b.ue(15));
        out.max_num_reorder_pics[i]         = static_cast<std::uint8_t>(b.ue(15));
        out.max_latency_increase_plus1[i]   = b.ue();
    }
    for (std::uint32_t i = 0; !each && i < sub; ++i) {
        out.max_dec_pic_buffering_minus1[i] = out.max_dec_pic_buffering_minus1[sub];
        out.max_num_reorder_pics[i]         = out.max_num_reorder_pics[sub];
        out.max_latency_increase_plus1[i]   = out.max_latency_increase_plus1[sub];
    }
}

// 7.3.4, and the lists a sequence has where it says none (7.4.5).
void scaled(Bits& b, StdVideoH265ScalingLists& out, int chroma) {
    constexpr std::array<std::uint8_t, 64> kIntra{16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 16, 17, 16, 17, 18, 17, 18, 18, 17, 18, 21, 19, 20, 21, 20, 19, 21, 24, 22, 22, 24,
                                                  24, 22, 22, 24, 25, 25, 27, 30, 27, 25, 25, 29, 31, 35, 35, 31, 29, 36, 41, 44, 41, 36, 47, 54, 54, 47, 65, 70, 65, 88, 88, 115};
    constexpr std::array<std::uint8_t, 64> kInter{16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 17, 17, 17, 17, 18, 18, 18, 18, 18, 18, 20, 20, 20, 20, 20, 20, 20, 24, 24, 24, 24,
                                                  24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 28, 28, 28, 28, 28, 28, 33, 33, 33, 33, 33, 41, 41, 41, 41, 54, 54, 54, 71, 71, 91};
    std::array<std::array<std::array<std::uint8_t, 64>, 6>, 4> lists {};
    std::array<std::array<std::uint8_t, 6>, 4>                 first {};
    for (int size = 0; size < 4; ++size) {
        const int count = size == 0 ? 16 : 64, step = size == 3 ? 3 : 1;
        for (int i = 0; i < 6; i += step) {
            auto& list = lists[size][i];
            if (!b.flag()) {
                const auto back = static_cast<int>(b.ue(static_cast<std::uint32_t>(i / step))) * step;
                if (back != 0) list = lists[size][i - back], first[size][i] = first[size][i - back];
                else if (first[size][i] = 16; size == 0) list.fill(16);
                else list = i < 3 ? kIntra : kInter;
                continue;
            }
            int next = 8;
            if (size > 1) next = b.se(-7, 247) + 8, first[size][i] = static_cast<std::uint8_t>(next);
            for (int k = 0; k < count; ++k) next = (next + b.se(-128, 127) + 256) % 256, list[k] = static_cast<std::uint8_t>(next);
        }
    }
    if (chroma == 3) for (const int i : {1, 2, 4, 5}) lists[3][i] = lists[2][i], first[3][i] = first[2][i];
    for (int i = 0; i < 6; ++i) {
        std::ranges::copy_n(lists[0][i].begin(), 16, out.ScalingList4x4[i]);
        std::ranges::copy(lists[1][i], out.ScalingList8x8[i]);
        std::ranges::copy(lists[2][i], out.ScalingList16x16[i]);
        out.ScalingListDCCoef16x16[i] = first[2][i];
    }
    for (int i = 0; i < 2; ++i) std::ranges::copy(lists[3][i * 3], out.ScalingList32x32[i]), out.ScalingListDCCoef32x32[i] = first[3][i * 3];
}

// 7.3.7: the set of number `index`; of a slice's own `index` is how many the sequence has.
Set near(Bits& b, StdVideoH265ShortTermRefPicSet& w, std::uint32_t index, std::span<const Set> before, bool own, std::uint8_t* predicted) {
    Set out;
    const auto count = [](const Set& s, bool negative) { return static_cast<std::uint8_t>(std::ranges::count_if(s.near, [&](const Near& n) { return (n.delta < 0) == negative; })); };
    if (index != 0 && b.flag()) {
        w.flags.inter_ref_pic_set_prediction_flag = 1;
        if (own) w.delta_idx_minus1 = b.ue(index - 1);
        const auto& from = before[index - 1 - w.delta_idx_minus1];
        if (predicted) *predicted = static_cast<std::uint8_t>(from.near.size());
        w.flags.delta_rps_sign = b.flag();
        w.abs_delta_rps_minus1 = static_cast<std::uint16_t>(b.ue(0x7fff));
        const int by = (w.flags.delta_rps_sign != 0 ? -1 : 1) * (w.abs_delta_rps_minus1 + 1);
        std::vector<Near> all;
        for (std::size_t j = 0; j <= from.near.size(); ++j) {
            const bool used = b.flag(), takes = used || b.flag();
            w.used_by_curr_pic_flag = static_cast<std::uint16_t>(w.used_by_curr_pic_flag | used << j);
            w.use_delta_flag        = static_cast<std::uint16_t>(w.use_delta_flag | takes << j);
            const int delta = (j < from.near.size() ? from.near[j].delta : 0) + by;
            if (takes && delta != 0) all.push_back({delta, used});
        }
        std::ranges::sort(all, [](const Near& x, const Near& y) { return (x.delta < 0) != (y.delta < 0) ? x.delta < 0 : std::abs(x.delta) < std::abs(y.delta); });
        out.near = std::move(all);
    } else {
        const auto negative = b.ue(16), positive = b.ue(16 - negative);
        for (const auto& [n, sign] : {std::pair{negative, -1}, std::pair{positive, 1}}) {
            int delta = 0;
            for (std::uint32_t i = 0; i < n; ++i) {
                delta += sign * (static_cast<int>(b.ue(0x7fff)) + 1);
                out.near.push_back({delta, b.flag()});
            }
        }
    }
    if (out.near.size() > 16) throw Wrong{"it refers to too many pictures"};
    w.num_negative_pics = count(out, true);
    w.num_positive_pics = count(out, false);
    for (std::size_t i = 0, last = 0; i < out.near.size(); ++i) {
        const bool negative = out.near[i].delta < 0;
        const auto k        = negative ? i : i - w.num_negative_pics;
        const auto far      = static_cast<std::size_t>(std::abs(out.near[i].delta));
        (negative ? w.delta_poc_s0_minus1 : w.delta_poc_s1_minus1)[k] = static_cast<std::uint16_t>(far - (k == 0 ? 0 : last) - 1);
        auto& used = negative ? w.used_by_curr_pic_s0_flag : w.used_by_curr_pic_s1_flag;
        used = static_cast<std::uint16_t>(used | out.near[i].used << k);
        last = far;
    }
    return out;
}

// E.2.2, of which nothing is kept: how much a decoder may be given at a time is not its to ask here.
void paced(Bits& b, bool common, std::uint32_t sub) {
    bool unit = false, picture = false, parts = false;
    if (common) {
        unit = b.flag(), picture = b.flag();
        if (unit || picture) {
            parts = b.flag();
            if (parts) b.u(19);
            b.u(8);
            if (parts) b.u(4);
            b.u(15);
        }
    }
    for (std::uint32_t i = 0; i <= sub; ++i) {
        const bool general = b.flag(), within = general || b.flag();
        bool low = false;
        if (within) b.ue(2047);
        else low = b.flag();
        const auto count = low ? 1 : b.ue(31) + 1;
        for (int k = 0; k < unit + picture; ++k)
            for (std::uint32_t c = 0; c < count; ++c) b.ue(), b.ue(), parts ? void((b.ue(), b.ue())) : void(), b.flag();
    }
}

void shown(Bits& b, Sequence& s) {
    auto& v = s.shown;
    auto& f = v.flags;
    if ((f.aspect_ratio_info_present_flag = b.flag())) {
        v.aspect_ratio_idc = static_cast<StdVideoH265AspectRatioIdc>(b.u(8));
        if (v.aspect_ratio_idc == STD_VIDEO_H265_ASPECT_RATIO_IDC_EXTENDED_SAR) v.sar_width = static_cast<std::uint16_t>(b.u(16)), v.sar_height = static_cast<std::uint16_t>(b.u(16));
    }
    if ((f.overscan_info_present_flag = b.flag())) f.overscan_appropriate_flag = b.flag();
    v.video_format = 5, v.colour_primaries = v.transfer_characteristics = v.matrix_coeffs = 2;
    if ((f.video_signal_type_present_flag = b.flag())) {
        v.video_format = static_cast<std::uint8_t>(b.u(3));
        s.wide = f.video_full_range_flag = b.flag();
        if ((f.colour_description_present_flag = b.flag())) {
            v.colour_primaries = static_cast<std::uint8_t>(b.u(8)), v.transfer_characteristics = static_cast<std::uint8_t>(b.u(8));
            s.matrix = v.matrix_coeffs = static_cast<std::uint8_t>(b.u(8));
        }
    }
    if ((f.chroma_loc_info_present_flag = b.flag())) v.chroma_sample_loc_type_top_field = static_cast<std::uint8_t>(b.ue(5)), v.chroma_sample_loc_type_bottom_field = static_cast<std::uint8_t>(b.ue(5));
    f.neutral_chroma_indication_flag = b.flag(), f.field_seq_flag = b.flag(), f.frame_field_info_present_flag = b.flag();
    if ((f.default_display_window_flag = b.flag())) for (int i = 0; i < 4; ++i) b.ue();
    if ((f.vui_timing_info_present_flag = b.flag())) {
        v.vui_num_units_in_tick = b.u(32), v.vui_time_scale = b.u(32);
        if ((f.vui_poc_proportional_to_timing_flag = b.flag())) v.vui_num_ticks_poc_diff_one_minus1 = b.ue();
        if (b.flag()) paced(b, true, s.set.sps_max_sub_layers_minus1);
    }
    if ((f.bitstream_restriction_flag = b.flag())) {
        f.tiles_fixed_structure_flag = b.flag(), f.motion_vectors_over_pic_boundaries_flag = b.flag(), f.restricted_ref_pic_lists_flag = b.flag();
        v.min_spatial_segmentation_idc = static_cast<std::uint16_t>(b.ue(4095));
        v.max_bytes_per_pic_denom = static_cast<std::uint8_t>(b.ue(16)), v.max_bits_per_min_cu_denom = static_cast<std::uint8_t>(b.ue(16));
        v.log2_max_mv_length_horizontal = static_cast<std::uint8_t>(b.ue(15)), v.log2_max_mv_length_vertical = static_cast<std::uint8_t>(b.ue(15));
    }
}

template <class F>
auto reading(std::string_view what, F&& f) -> Read<decltype(f())> {
    try {
        return f();
    } catch (const Wrong& w) {
        return std::unexpected(std::format("{} is not one: {}", what, w.what));
    }
}

constexpr std::size_t kParameters = 65536, kSlice = 512;

}  // namespace

Read<std::unique_ptr<Video>> video(std::span<const std::byte> unit) {
    return reading("a video's parameter set", [&] {
        Bits b{unit, kParameters};
        auto out = std::make_unique<Video>();
        auto& v  = out->set;
        v.vps_video_parameter_set_id = static_cast<std::uint8_t>(b.u(4));
        b.u(8);
        v.vps_max_sub_layers_minus1 = static_cast<std::uint8_t>(b.u(3));
        if (v.vps_max_sub_layers_minus1 > 6) throw Wrong{"it has too many layers"};
        v.flags.vps_temporal_id_nesting_flag = b.flag();
        b.u(16);
        leveled(b, out->level, v.vps_max_sub_layers_minus1);
        v.flags.vps_sub_layer_ordering_info_present_flag = b.flag();
        kept(b, out->kept, v.vps_max_sub_layers_minus1, v.flags.vps_sub_layer_ordering_info_present_flag != 0);
        v.pDecPicBufMgr = &out->kept, v.pProfileTierLevel = &out->level;
        return out;
    });
}

Read<std::unique_ptr<Sequence>> sequence(std::span<const std::byte> unit) {
    return reading("a sequence's parameter set", [&] {
        Bits b{unit, kParameters};
        auto out = std::make_unique<Sequence>();
        auto& s  = out->set;
        auto& f  = s.flags;
        const auto small = [&](std::uint32_t most) { return static_cast<std::uint8_t>(b.ue(most)); };
        s.sps_video_parameter_set_id = static_cast<std::uint8_t>(b.u(4));
        s.sps_max_sub_layers_minus1  = static_cast<std::uint8_t>(b.u(3));
        if (s.sps_max_sub_layers_minus1 > 6) throw Wrong{"it has too many layers"};
        f.sps_temporal_id_nesting_flag = b.flag();
        leveled(b, out->level, s.sps_max_sub_layers_minus1);
        s.sps_seq_parameter_set_id = small(15);
        s.chroma_format_idc        = static_cast<StdVideoH265ChromaFormatIdc>(b.ue(3));
        if (s.chroma_format_idc == STD_VIDEO_H265_CHROMA_FORMAT_IDC_444) f.separate_colour_plane_flag = b.flag();
        s.pic_width_in_luma_samples = b.ue(16384), s.pic_height_in_luma_samples = b.ue(16384);
        if ((f.conformance_window_flag = b.flag())) s.conf_win_left_offset = b.ue(16384), s.conf_win_right_offset = b.ue(16384), s.conf_win_top_offset = b.ue(16384), s.conf_win_bottom_offset = b.ue(16384);
        const std::uint32_t across = s.chroma_format_idc == 1 || s.chroma_format_idc == 2 ? 2 : 1, down = s.chroma_format_idc == 1 ? 2 : 1;
        out->left = s.conf_win_left_offset * across, out->top = s.conf_win_top_offset * down;
        const auto lost_x = (s.conf_win_left_offset + s.conf_win_right_offset) * across, lost_y = (s.conf_win_top_offset + s.conf_win_bottom_offset) * down;
        if (lost_x >= s.pic_width_in_luma_samples || lost_y >= s.pic_height_in_luma_samples) throw Wrong{"nothing of it is seen"};
        out->width = s.pic_width_in_luma_samples - lost_x, out->height = s.pic_height_in_luma_samples - lost_y;
        s.bit_depth_luma_minus8 = small(8), s.bit_depth_chroma_minus8 = small(8);
        s.log2_max_pic_order_cnt_lsb_minus4 = small(12);
        f.sps_sub_layer_ordering_info_present_flag = b.flag();
        kept(b, out->kept, s.sps_max_sub_layers_minus1, f.sps_sub_layer_ordering_info_present_flag != 0);
        s.log2_min_luma_coding_block_size_minus3 = small(3), s.log2_diff_max_min_luma_coding_block_size = small(3);
        s.log2_min_luma_transform_block_size_minus2 = small(3), s.log2_diff_max_min_luma_transform_block_size = small(3);
        const auto least = 8u << s.log2_min_luma_coding_block_size_minus3;
        if (s.pic_width_in_luma_samples == 0 || s.pic_height_in_luma_samples == 0 || s.pic_width_in_luma_samples % least != 0 || s.pic_height_in_luma_samples % least != 0) throw Wrong{"its size is none"};
        s.max_transform_hierarchy_depth_inter = small(4), s.max_transform_hierarchy_depth_intra = small(4);
        if ((f.scaling_list_enabled_flag = b.flag()) && (f.sps_scaling_list_data_present_flag = b.flag())) scaled(b, out->scaling, s.chroma_format_idc), s.pScalingLists = &out->scaling;
        f.amp_enabled_flag = b.flag(), f.sample_adaptive_offset_enabled_flag = b.flag();
        if ((f.pcm_enabled_flag = b.flag())) {
            s.pcm_sample_bit_depth_luma_minus1 = static_cast<std::uint8_t>(b.u(4)), s.pcm_sample_bit_depth_chroma_minus1 = static_cast<std::uint8_t>(b.u(4));
            s.log2_min_pcm_luma_coding_block_size_minus3 = small(2), s.log2_diff_max_min_pcm_luma_coding_block_size = small(2);
            f.pcm_loop_filter_disabled_flag = b.flag();
        }
        s.num_short_term_ref_pic_sets = small(64);
        for (std::uint32_t i = 0; i < s.num_short_term_ref_pic_sets; ++i) out->sets.push_back(near(b, out->written[i], i, out->sets, false, nullptr));
        s.pShortTermRefPicSet = out->written.data();
        if ((f.long_term_ref_pics_present_flag = b.flag())) {
            s.num_long_term_ref_pics_sps = small(32);
            for (std::uint32_t i = 0; i < s.num_long_term_ref_pics_sps; ++i) {
                out->far.lt_ref_pic_poc_lsb_sps[i] = b.u(s.log2_max_pic_order_cnt_lsb_minus4 + 4);
                out->far.used_by_curr_pic_lt_sps_flag |= static_cast<std::uint32_t>(b.flag()) << i;
            }
            s.pLongTermRefPicsSps = &out->far;
        }
        f.sps_temporal_mvp_enabled_flag = b.flag(), f.strong_intra_smoothing_enabled_flag = b.flag();
        if ((f.vui_parameters_present_flag = b.flag())) shown(b, *out), s.pSequenceParameterSetVui = &out->shown;
        if ((f.sps_extension_present_flag = b.flag())) {
            f.sps_range_extension_flag = b.flag();
            if (b.u(7) != 0) throw Wrong{"it has an extension that is not known here"};
            if (f.sps_range_extension_flag != 0) {
                f.transform_skip_rotation_enabled_flag = b.flag(), f.transform_skip_context_enabled_flag = b.flag(), f.implicit_rdpcm_enabled_flag = b.flag();
                f.explicit_rdpcm_enabled_flag = b.flag(), f.extended_precision_processing_flag = b.flag(), f.intra_smoothing_disabled_flag = b.flag();
                f.high_precision_offsets_enabled_flag = b.flag(), f.persistent_rice_adaptation_enabled_flag = b.flag(), f.cabac_bypass_alignment_enabled_flag = b.flag();
            }
        }
        s.pProfileTierLevel = &out->level, s.pDecPicBufMgr = &out->kept;
        return out;
    });
}

Read<std::unique_ptr<Pictures>> pictures(std::span<const std::byte> unit, const Known& known) {
    return reading("the pictures' parameter set", [&] {
        Bits b{unit, kParameters};
        auto out = std::make_unique<Pictures>();
        auto& p  = out->set;
        auto& f  = p.flags;
        const auto small = [&](std::uint32_t most) { return static_cast<std::uint8_t>(b.ue(most)); };
        const auto shift = [&](int least, int most) { return static_cast<std::int8_t>(b.se(least, most)); };
        p.pps_pic_parameter_set_id = small(63), p.pps_seq_parameter_set_id = small(15);
        const auto of = known.sequences.find(p.pps_seq_parameter_set_id);
        if (of == known.sequences.end()) throw Wrong{"its sequence is not known"};
        const auto& s = of->second->set;
        p.sps_video_parameter_set_id = s.sps_video_parameter_set_id;
        f.dependent_slice_segments_enabled_flag = b.flag(), f.output_flag_present_flag = b.flag();
        p.num_extra_slice_header_bits = static_cast<std::uint8_t>(b.u(3));
        f.sign_data_hiding_enabled_flag = b.flag(), f.cabac_init_present_flag = b.flag();
        p.num_ref_idx_l0_default_active_minus1 = small(14), p.num_ref_idx_l1_default_active_minus1 = small(14);
        p.init_qp_minus26 = shift(-26 - 6 * s.bit_depth_luma_minus8, 25);
        f.constrained_intra_pred_flag = b.flag(), f.transform_skip_enabled_flag = b.flag();
        if ((f.cu_qp_delta_enabled_flag = b.flag())) p.diff_cu_qp_delta_depth = small(3);
        p.pps_cb_qp_offset = shift(-12, 12), p.pps_cr_qp_offset = shift(-12, 12);
        f.pps_slice_chroma_qp_offsets_present_flag = b.flag(), f.weighted_pred_flag = b.flag(), f.weighted_bipred_flag = b.flag();
        f.transquant_bypass_enabled_flag = b.flag(), f.tiles_enabled_flag = b.flag(), f.entropy_coding_sync_enabled_flag = b.flag();
        if (f.tiles_enabled_flag != 0) {
            p.num_tile_columns_minus1 = small(18), p.num_tile_rows_minus1 = small(20);
            if (!(f.uniform_spacing_flag = b.flag())) {
                for (std::uint32_t i = 0; i < p.num_tile_columns_minus1; ++i) p.column_width_minus1[i] = static_cast<std::uint16_t>(b.ue(2047));
                for (std::uint32_t i = 0; i < p.num_tile_rows_minus1; ++i) p.row_height_minus1[i] = static_cast<std::uint16_t>(b.ue(2047));
            }
            f.loop_filter_across_tiles_enabled_flag = b.flag();
        }
        f.pps_loop_filter_across_slices_enabled_flag = b.flag();
        if ((f.deblocking_filter_control_present_flag = b.flag())) {
            f.deblocking_filter_override_enabled_flag = b.flag();
            if (!(f.pps_deblocking_filter_disabled_flag = b.flag())) p.pps_beta_offset_div2 = shift(-6, 6), p.pps_tc_offset_div2 = shift(-6, 6);
        }
        if ((f.pps_scaling_list_data_present_flag = b.flag())) scaled(b, out->scaling, s.chroma_format_idc), p.pScalingLists = &out->scaling;
        f.lists_modification_present_flag = b.flag();
        p.log2_parallel_merge_level_minus2 = small(4);
        f.slice_segment_header_extension_present_flag = b.flag();
        if ((f.pps_extension_present_flag = b.flag())) {
            f.pps_range_extension_flag = b.flag();
            if (b.u(7) != 0) throw Wrong{"it has an extension that is not known here"};
            if (f.pps_range_extension_flag != 0) {
                if (f.transform_skip_enabled_flag != 0) p.log2_max_transform_skip_block_size_minus2 = small(3);
                f.cross_component_prediction_enabled_flag = b.flag();
                if ((f.chroma_qp_offset_list_enabled_flag = b.flag())) {
                    p.diff_cu_chroma_qp_offset_depth = small(3), p.chroma_qp_offset_list_len_minus1 = small(5);
                    for (std::uint32_t i = 0; i <= p.chroma_qp_offset_list_len_minus1; ++i) p.cb_qp_offset_list[i] = shift(-12, 12), p.cr_qp_offset_list[i] = shift(-12, 12);
                }
                p.log2_sao_offset_scale_luma = small(6), p.log2_sao_offset_scale_chroma = small(6);
            }
        }
        return out;
    });
}

Read<Slice> slice(std::span<const std::byte> unit, const Known& known) {
    return reading("a slice", [&] {
        if (unit.size() < 3) throw Wrong{"it is too short"};
        Bits b{unit, kSlice};
        Slice out;
        out.unit  = std::to_integer<std::uint8_t>(unit[0]) >> 1 & 63;
        out.whole = out.unit >= 16 && out.unit <= 23, out.idr = out.unit == 19 || out.unit == 20;
        out.first = b.flag();
        if (out.whole) b.flag();
        out.pictures = static_cast<std::uint8_t>(b.ue(63));
        if (!out.first) return out;                // what follows is as the first one of the picture says
        const auto of = known.pictures.find(out.pictures);
        if (of == known.pictures.end()) throw Wrong{"its parameters are not known"};
        const auto& p = of->second->set;
        const auto in = known.sequences.find(p.pps_seq_parameter_set_id);
        if (in == known.sequences.end()) throw Wrong{"its sequence is not known"};
        const auto& s = in->second->set;
        b.u(p.num_extra_slice_header_bits);
        b.ue(2);
        if (p.flags.output_flag_present_flag != 0) b.flag();
        if (s.flags.separate_colour_plane_flag != 0) b.u(2);
        if (out.idr) return out;
        const int low = s.log2_max_pic_order_cnt_lsb_minus4 + 4;
        out.low = b.u(low);
        out.listed = b.flag();
        const auto& sets = in->second->sets;
        if (!out.listed) {
            const auto from = b.at();
            StdVideoH265ShortTermRefPicSet written {};
            out.set  = near(b, written, static_cast<std::uint32_t>(sets.size()), sets, true, &out.predicted);
            out.bits = static_cast<std::uint16_t>(b.at() - from);
        } else {
            const auto index = sets.size() > 1 ? b.u(std::bit_width(sets.size() - 1)) : 0;
            if (index >= sets.size()) throw Wrong{"it names no set of its sequence"};
            out.set = sets[index];
        }
        if (s.flags.long_term_ref_pics_present_flag != 0) {
            const auto listed = s.num_long_term_ref_pics_sps > 0 ? b.ue(s.num_long_term_ref_pics_sps) : 0;
            const auto all    = listed + b.ue(16);
            if (all > 16) throw Wrong{"it refers to too many pictures"};
            std::uint32_t cycle = 0;
            for (std::uint32_t i = 0; i < all; ++i) {
                Slice::Far far {};
                if (i < listed) {
                    const auto index = s.num_long_term_ref_pics_sps > 1 ? b.u(std::bit_width(s.num_long_term_ref_pics_sps - 1u)) : 0;
                    if (index >= s.num_long_term_ref_pics_sps) throw Wrong{"it names no picture of its sequence"};
                    far.low = in->second->far.lt_ref_pic_poc_lsb_sps[index], far.used = (in->second->far.used_by_curr_pic_lt_sps_flag >> index & 1) != 0;
                } else far.low = b.u(low), far.used = b.flag();
                if (i == 0 || i == listed) cycle = 0;
                if (b.flag()) cycle += b.ue(1u << 20), far.cycle = cycle;
                out.far.push_back(far);
            }
        }
        return out;
    });
}

}  // namespace openhal::codec::hevc
